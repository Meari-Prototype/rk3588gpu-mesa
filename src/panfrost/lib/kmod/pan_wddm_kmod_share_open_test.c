/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 共享资源按 NT 句柄打开（pan_wddm_kmod.c 的
 * pan_wddm_kmod_bo_import_shared_nt_handle）的 PC 单测（meson test，仅 x64 host）。
 * 用真的 pan_wddm_kmod.c / pan_kmod.c（链 libpankmod_lib），传输层换成下面这张
 * 假表：Query / Open / DestroyAllocation2 / Unlock2 都记收到的参数、按用例回值，
 * Escape 什么都不做（DEV_QUERY 的 buf 全 0 = status 0 = 成功）。
 *
 * 覆盖：
 *   1. 开发板原文两份——D3D 用户态驱动建共享纹理时的两级私有数据，原样输入：
 *      a) dwm 建 1920x1080 主表面：CreateResource ... 1920x1080x1 MiscFlags=0x0
 *         BindFlags=0xa8 MipLevels=1 ArraySize=1 samples=1 +
 *         CreateSharedResource #1: 1920x1080 pitch 7680 size 8294400
 *      b) dwm 打开别的进程建的 1024x832 纹理：OpenResource #1: opened 1024x832
 *         pitch 4096 + 建侧 CreateSharedResource #1: 1024x832 pitch 4096 size 3407872
 *   2. 分配级私有数据只从总缓冲回来（逐分配缓冲回 0 字节）——退回路径
 *   3. 大小不符两组：调用方给的尺寸与 RKG_ALLOC_PRIV2.Size 不符；表面描述的
 *      Pitch × Height 超过 Size
 *   4. 版本不符两组：RKG_SURF_PRIV.Version、RKG_ALLOC_PRIV2.Base.Version
 *   5. 句柄为空
 *   6. 传输没有打开入口（回调传输的形态，两项 NULL）
 *   7. Query 失败 / Open 失败 / Open 回了 0 号分配句柄 / 分配个数不是 1
 *   8. 同一分配在同一进程导入两次：第二次的打开多余，关掉它、复用已有 BO；
 *      打开档导入入口（pan_kmod_bo_import_wddm_opened）按锁内是否新建交回
 *      created，只有新建的一方把打开的三个句柄记到 BO 上
 *   9. 开发板原文三：vkinterop 在会话 0 用 D3D11 建的 256x256 共享纹理（带键控
 *      互斥），D3D 运行时私有数据非 0。假 Open 按 dxgkrnl 的做法核对三块缓冲
 *      的长度，给少了回开发板的 0xC000000D；运行时私有数据为 0 的资源（kmtsmoke
 *      建的那种）照样能开；运行时私有数据长得离谱时不打开
 *  10. 分配级私有数据的三种回法：oi 指进总缓冲、oi 为空只写总缓冲、oi 指到
 *      总缓冲以外（不读它）；总缓冲也没写够时按失败处理并关句柄
 *  11. 开发板原文四：WSI 建的 1920x1061 交换链纹理，请求字节数 8148480 不是整页。
 *      BO 的大小按 4 KiB 取整成 8151040（KMD 建的分配就是这么大）；导入后被
 *      Vulkan 侧拒绝时只放 BO：关一次打开句柄，不访问 GPU 地址（不映射、不释放、
 *      不预留）
 *  12. 带键控互斥的资源：Open 另外回的 hKeyedMutex 与
 *      hSyncObject 在最后一次放 BO 时各关一次，句柄原样（开发板 vkinterop 的
 *      0x400014C0 / 0x40001500）；关的顺序是键控互斥 → 同步对象 → 资源。
 *      不带键控互斥的资源两者为 0，不调这两个入口；打开成功后失败（尺寸不符）
 *      与"同一分配开两次"的多余打开也一样关掉；关不掉时只记一次、不重试。
 *  13.：NT 导入档照旧拒多 mip（7 级）与多层（4 层）——
 *      Vulkan、OpenCL 按 NT 句柄导入只收单 mip、单层，拒绝写原因、关掉这次
 *      打开。
 *  14.：D3D 打开档（pan_wddm_kmod_shared_priv_check_d3d_open）
 *      与 NT 档同一份规则、另一种调用口径——13a / 13b 同批输入（7 mip、4 层、
 *      7x4）在这一档放行；上限 15 mip / 2048 层恰好取满收、越界拒；开发板 dwm
 *      的 1 mip、1 层原样仍收；魔数、版本、采样数、行距不对齐（非 64 的倍数）、
 *      非线性、长度不足逐项拒。
 *  15. 运行时私有数据的比对（用例 31）：D3D12 自建的提交缓冲（样本库 buffer 的原文
 *      与描述块，头部全 0）按 NT 句柄导入后，打包与内核交回的原文逐双字比，记本
 *      进程的结论：同族版本原文相同记 EQUAL（比 39 个）；改一个要比的双字记
 *      DIFFERENT（偏移与两边的值）；描述块带 VK_EXPORT、原文 104 字节不比；已有
 *      结论时不改；核实版本照样记 EQUAL；不同族版本不记。导入结果与句柄关闭次数
 *      不变。版本一律注入，组末恢复并清掉结论。
 *
 * 每次失败都要求：本次打开得到的资源句柄被关掉（不泄漏），且不按句柄表销毁
 * 分配（D3D 侧的分配一个字节都不动）。
 * 文档：UMC-KMOD-DEV
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/macros.h"   /* MIN2 */

#include "pan_kmod.h"
#include "pan_wddm_xport.h"
#include "pan_wddm_kmod.h"
#include "rk3588gpu_wddm.h"   /* RKG_SURF_PRIV / RKG_ALLOC_PRIV2：-I driver/ */
/* 资源级私有数据 56 字节之后是描述块（只读包含，打包函数给用例造
 * 一份与 D3D12 建的一样的私有数据） */
#include "pan_wddm_shared_desc.h"
/* 运行时私有数据的比对（第 15 项）：样本库的原文与描述块、系统运行时版本的注入
 * 与本进程的比对结论 */
#include "pan_wddm_rt_priv_samples.h"
#include "pan_wddm_rt_version.h"

/* D3D 打开档的资源级私有数据核对（pan_wddm_kmod.c，D3D-RES-SHR
 * 的头不在本次文件范围，声明自写，同 pan_wddm_kmod_bo_import_shared_nt_handle
 * 在 pan_wddm_xport.h 的处境） */
bool pan_wddm_kmod_shared_priv_check_d3d_open(const RKG_SURF_PRIV *surf,
                                              uint32_t surf_size);

/* 句柄用不可能撞上真句柄的固定值：断言只比这几个字面量 */
#define FAKE_NT_HANDLE   ((void *)(uintptr_t)0x0000000012345678ull)
#define FAKE_HALLOC_A    0x4d20u   /* 开发板创建侧的分配句柄形状（hAllocation=0x40002c40） */
#define FAKE_HRESOURCE   0x3a10u

/* DXGI_FORMAT_B8G8R8A8_UNORM：开发板建主表面与 dwm 打开纹理都是这个格式
 */
#define FAKE_DXGI_FORMAT_BGRA8_UNORM  87u

/* dxgkrnl 拒绝入参时的返回码，开发板原值 */
#define FAKE_STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)

/* 带键控互斥的资源打开时内核回的两个句柄，开发板 vkinterop 的原值
 *   open out: hResource=0x40001540 hAllocation=0x40001580
 *             hKeyedMutex=0x400014C0 hSyncObject=0x40001500 */
#define FAKE_BOARD_HKEYEDMUTEX 0x400014C0u
#define FAKE_BOARD_HSYNCOBJECT 0x40001500u

/* 分配级私有数据的回法：真内核用哪种开发板没打出来，三种都要能开 */
enum fake_alloc_ret {
   FAKE_ALLOC_RET_OI_INTO_TOTAL = 0,  /* oi 指进总缓冲，长度 48 */
   FAKE_ALLOC_RET_TOTAL_ONLY,         /* oi 留空，只写总缓冲 */
   FAKE_ALLOC_RET_OI_OUTSIDE,         /* oi 指到总缓冲以外（不该读） */
};

/* oi 指到总缓冲以外时指的那块：内容全 0，读了就会按魔数不符失败 */
static RKG_ALLOC_PRIV2 fake_outside_alloc;

static struct {
   /* 可编程的调用结果 */
   NTSTATUS query_nt, open_nt;
   uint32_t num_allocations;
   uint32_t total_priv_size, res_priv_size, runtime_priv_size;
   uint32_t total_written;     /* Open 写回总缓冲的字节数；0 = 按 total_priv_size */
   bool keyed_mutex;           /* 资源带键控互斥：Open 回两个句柄 */
   D3DKMT_HANDLE h_resource;
   D3DKMT_HANDLE h_allocation;
   /* 回程内容：打开时填进调用方的缓冲 */
   RKG_SURF_PRIV surf;
   RKG_ALLOC_PRIV2 alloc;
   enum fake_alloc_ret alloc_ret;
   /* 运行时私有数据的原文：不为空时 Open 原样拷它（最多 runtime_priv_size 字节），
    * 为空时照旧填 0xA5 */
   const void *runtime_priv;
   uint32_t runtime_priv_len;

   /* 记录 */
   unsigned query_calls, open_calls, destroy_calls, unlock_calls;
   unsigned va_calls;          /* Map / Free / Reserve 三个 GPU 地址入口的调用次数 */
   HANDLE query_handle, open_handle;
   D3DKMT_HANDLE destroy_resource;
   D3DKMT_HANDLE destroy_alloc;
   UINT destroy_count;
   uint64_t destroy_rt;
   /* 键控互斥与同步对象的销毁：回值可编程，记句柄与顺序
    * （'K' 键控互斥、'S' 同步对象、'R' 资源） */
   NTSTATUS keyed_destroy_nt, sync_destroy_nt;
   unsigned keyed_destroy_calls, sync_destroy_calls;
   D3DKMT_HANDLE destroyed_keyed, destroyed_sync;
   char order[16];
   unsigned order_len;
   /* Open 收到的入参 */
   UINT open_num_allocations;
   UINT open_rt_size, open_res_size, open_total_size, open_keyed_size;
   bool open_rt_ptr, open_res_ptr, open_total_ptr, open_keyed_ptr;
   const void *open_oi_ptr;
   UINT open_oi_size;
   D3DKMT_HANDLE open_oi_halloc;

   /* 全局句柄与按名字两条打开路径的记录 */
   unsigned global_query_calls, global_open_calls, name_open_calls;
   uint32_t global_query_handle, global_open_handle;
   UINT global_query_device, global_open_device;
   UINT global_open_rt_size, global_open_res_size, global_open_total_size;
   bool global_open_rt_ptr, global_open_res_ptr, global_open_total_ptr;
   UINT global_open_oi_size, global_open_total_written;
   /* 按名字：名字打不开时的返回码、收到的名字与访问位、回给调用方的 NT 句柄 */
   NTSTATUS name_open_nt;
   uint32_t name_desired_access;
   const uint16_t *name_given;
   void *name_handle;
   /* 资源级私有数据 56 字节之后的字节（描述块）；长度超过 56 时 Open 拷它 */
   uint8_t res_extra[PAN_WDDM_SHARED_PRIV_MAX];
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
   fake.destroy_calls++;
   fake.destroy_resource = args->hResource;
   fake.destroy_count = args->AllocationCount;
   fake.destroy_alloc = (args->phAllocationList && args->AllocationCount)
                           ? args->phAllocationList[0] : 0;
   fake.destroy_rt = h_rt_resource;
   if (fake.order_len < sizeof(fake.order))
      fake.order[fake.order_len++] = 'R';
   return 0;
}

/* 键控互斥与同步对象的销毁入口 */
static NTSTATUS
fake_destroy_keyed_mutex(void *ctx, D3DKMT_DESTROYKEYEDMUTEX *args)
{
   (void)ctx;
   fake.keyed_destroy_calls++;
   fake.destroyed_keyed = args->hKeyedMutex;
   if (fake.order_len < sizeof(fake.order))
      fake.order[fake.order_len++] = 'K';
   return fake.keyed_destroy_nt;
}

static NTSTATUS
fake_destroy_sync_object(void *ctx, D3DKMT_DESTROYSYNCHRONIZATIONOBJECT *args)
{
   (void)ctx;
   fake.sync_destroy_calls++;
   fake.destroyed_sync = args->hSyncObject;
   if (fake.order_len < sizeof(fake.order))
      fake.order[fake.order_len++] = 'S';
   return fake.sync_destroy_nt;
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
fake_query_resource_info(void *ctx, D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE *args)
{
   (void)ctx;
   fake.query_calls++;
   fake.query_handle = args->hNtHandle;
   if (fake.query_nt != 0)
      return fake.query_nt;
   /* pPrivateRuntimeData 为空时 PrivateRuntimeDataSize 回要多大
    * [SDK: d3dkmthk.h] */
   if (!args->pPrivateRuntimeData)
      args->PrivateRuntimeDataSize = fake.runtime_priv_size;
   args->NumAllocations = fake.num_allocations;
   args->TotalPrivateDriverDataSize = fake.total_priv_size;
   args->ResourcePrivateDriverDataSize = fake.res_priv_size;
   return 0;
}

/*
 * 假 Open 演 dxgkrnl 的一侧：先核对入参，再把三块私有数据拷回、回填句柄。
 * 核对规则：分配个数必须与资源相同，三块缓冲（运行时、资源级、总缓冲）都不能
 * 比资源存的短，给了长度就要给指针 [推断：与 SDK 对三块缓冲的说明一致，
 * d3dkmthk.h]。不过就回开发板的 0xC000000D，什么都不写——开发板 KMD
 * 也没收到 OpenAllocation。
 */

/* 资源级私有数据的回程：前 56 字节是 fake.surf，之后是 res_extra（描述块）。
 * 长度比 56 短时只拷存着的那么多 */
static void
fake_copy_res_priv(void *dst)
{
   if (fake.res_priv_size == 0)
      return;
   memcpy(dst, &fake.surf,
          MIN2(fake.res_priv_size, (uint32_t)sizeof(RKG_SURF_PRIV)));
   if (fake.res_priv_size > sizeof(RKG_SURF_PRIV))
      memcpy((uint8_t *)dst + sizeof(RKG_SURF_PRIV), fake.res_extra,
             MIN2(fake.res_priv_size - (uint32_t)sizeof(RKG_SURF_PRIV),
                  (uint32_t)sizeof(fake.res_extra)));
}

static NTSTATUS
fake_open_resource(void *ctx, D3DKMT_OPENRESOURCEFROMNTHANDLE *args)
{
   D3DDDI_OPENALLOCATIONINFO2 *oi = args->pOpenAllocationInfo2;
   uint32_t written;

   (void)ctx;
   fake.open_calls++;
   fake.open_handle = args->hNtHandle;
   fake.open_num_allocations = args->NumAllocations;
   fake.open_rt_size = args->PrivateRuntimeDataSize;
   fake.open_rt_ptr = args->pPrivateRuntimeData != NULL;
   fake.open_res_size = args->ResourcePrivateDriverDataSize;
   fake.open_res_ptr = args->pResourcePrivateDriverData != NULL;
   fake.open_total_size = args->TotalPrivateDriverDataBufferSize;
   fake.open_total_ptr = args->pTotalPrivateDriverDataBuffer != NULL;
   fake.open_keyed_size = args->KeyedMutexPrivateRuntimeDataSize;
   fake.open_keyed_ptr = args->pKeyedMutexPrivateRuntimeData != NULL;
   if (oi) {
      fake.open_oi_ptr = oi->pPrivateDriverData;
      fake.open_oi_size = oi->PrivateDriverDataSize;
      fake.open_oi_halloc = oi->hAllocation;
   }
   if (fake.open_nt != 0)
      return fake.open_nt;

   if (!oi || args->NumAllocations != fake.num_allocations ||
       args->PrivateRuntimeDataSize < fake.runtime_priv_size ||
       args->ResourcePrivateDriverDataSize < fake.res_priv_size ||
       args->TotalPrivateDriverDataBufferSize < fake.total_priv_size ||
       (args->PrivateRuntimeDataSize && !args->pPrivateRuntimeData) ||
       (args->ResourcePrivateDriverDataSize && !args->pResourcePrivateDriverData) ||
       (args->TotalPrivateDriverDataBufferSize && !args->pTotalPrivateDriverDataBuffer) ||
       (args->KeyedMutexPrivateRuntimeDataSize && !args->pKeyedMutexPrivateRuntimeData))
      return FAKE_STATUS_INVALID_PARAMETER;

   /* 运行时私有数据：用例给了原文时原样拷（第 15 项的比对），否则内容本测试
    * 不看，填个图样表示写过 */
   if (fake.runtime_priv_size && fake.runtime_priv != NULL) {
      memset(args->pPrivateRuntimeData, 0, fake.runtime_priv_size);
      memcpy(args->pPrivateRuntimeData, fake.runtime_priv,
             MIN2(fake.runtime_priv_len, fake.runtime_priv_size));
   } else if (fake.runtime_priv_size) {
      memset(args->pPrivateRuntimeData, 0xA5, fake.runtime_priv_size);
   }

   /* 资源级：RKG_SURF_PRIV 原样拷回（资源级比结构短时只拷存着的那么多） */
   fake_copy_res_priv(args->pResourcePrivateDriverData);

   /* 总缓冲：各分配的私有数据依次放，单分配就在开头；出参写实际长度 */
   written = fake.total_written ? fake.total_written : fake.total_priv_size;
   memcpy(args->pTotalPrivateDriverDataBuffer, &fake.alloc,
          MIN2(written, (uint32_t)sizeof(RKG_ALLOC_PRIV2)));
   args->TotalPrivateDriverDataBufferSize = written;

   /* oi 的回填由内核做，本测试演这一侧 */
   switch (fake.alloc_ret) {
   case FAKE_ALLOC_RET_OI_INTO_TOTAL:
      oi->pPrivateDriverData = args->pTotalPrivateDriverDataBuffer;
      oi->PrivateDriverDataSize = written;
      break;
   case FAKE_ALLOC_RET_TOTAL_ONLY:
      oi->pPrivateDriverData = NULL;
      oi->PrivateDriverDataSize = 0;
      break;
   case FAKE_ALLOC_RET_OI_OUTSIDE:
      oi->pPrivateDriverData = &fake_outside_alloc;
      oi->PrivateDriverDataSize = (UINT)sizeof(fake_outside_alloc);
      break;
   }
   oi->hAllocation = fake.h_allocation;
   args->hResource = fake.h_resource;
   if (fake.keyed_mutex) {
      args->hKeyedMutex = FAKE_BOARD_HKEYEDMUTEX;
      args->hSyncObject = FAKE_BOARD_HSYNCOBJECT;
   }
   return 0;
}

/* 全局句柄的查询与打开。演 dxgkrnl 的一侧，规则与上面的 NT 打开相同 */
static NTSTATUS
fake_query_resource_info_global(void *ctx,
                                struct pan_wddm_global_resource_info *args)
{
   (void)ctx;
   fake.global_query_calls++;
   fake.global_query_handle = args->hglobal_share;
   fake.global_query_device = args->hdevice;
   if (fake.query_nt != 0)
      return fake.query_nt;
   args->runtime_priv_size = fake.runtime_priv_size;
   args->total_priv_size = fake.total_priv_size;
   args->res_priv_size = fake.res_priv_size;
   args->num_allocations = fake.num_allocations;
   return 0;
}

static NTSTATUS
fake_open_resource2(void *ctx, struct pan_wddm_global_open_args *args)
{
   D3DDDI_OPENALLOCATIONINFO2 *oi = args->alloc_info;
   uint32_t written;

   (void)ctx;
   fake.global_open_calls++;
   fake.global_open_handle = args->hglobal_share;
   fake.global_open_device = args->hdevice;
   fake.global_open_rt_size = args->runtime_priv_size;
   fake.global_open_rt_ptr = args->runtime_priv != NULL;
   fake.global_open_res_size = args->res_priv_size;
   fake.global_open_res_ptr = args->res_priv != NULL;
   fake.global_open_total_size = args->total_priv_size;
   fake.global_open_total_ptr = args->total_priv != NULL;
   if (oi)
      fake.global_open_oi_size = oi->PrivateDriverDataSize;
   if (fake.open_nt != 0)
      return fake.open_nt;

   if (!oi || args->runtime_priv_size < fake.runtime_priv_size ||
       args->res_priv_size < fake.res_priv_size ||
       args->total_priv_size < fake.total_priv_size ||
       (args->runtime_priv_size && !args->runtime_priv) ||
       (args->res_priv_size && !args->res_priv) ||
       (args->total_priv_size && !args->total_priv))
      return FAKE_STATUS_INVALID_PARAMETER;

   if (fake.runtime_priv_size)
      memset(args->runtime_priv, 0xA5, fake.runtime_priv_size);
   fake_copy_res_priv(args->res_priv);

   written = fake.total_written ? fake.total_written : fake.total_priv_size;
   memcpy(args->total_priv, &fake.alloc,
          MIN2(written, (uint32_t)sizeof(RKG_ALLOC_PRIV2)));
   args->total_priv_size = written;
   fake.global_open_total_written = written;

   switch (fake.alloc_ret) {
   case FAKE_ALLOC_RET_OI_INTO_TOTAL:
      oi->pPrivateDriverData = args->total_priv;
      oi->PrivateDriverDataSize = written;
      break;
   case FAKE_ALLOC_RET_TOTAL_ONLY:
      oi->pPrivateDriverData = NULL;
      oi->PrivateDriverDataSize = 0;
      break;
   case FAKE_ALLOC_RET_OI_OUTSIDE:
      oi->pPrivateDriverData = &fake_outside_alloc;
      oi->PrivateDriverDataSize = (UINT)sizeof(fake_outside_alloc);
      break;
   }
   oi->hAllocation = fake.h_allocation;
   args->h_resource = fake.h_resource;
   /* 全局句柄的结构没有键控互斥的两个出参：这里什么都不回，调用方拿到的两个
    * 句柄应为 0 */
   return 0;
}

/* 按名字取 NT 句柄。名字与访问位记下来供用例核对；成功时回给调用方
 * 一个之前建好的真句柄，函数返回后由调用方 CloseHandle，用例用
 * GetHandleInformation 看它是否已经无效 */
static NTSTATUS
fake_open_nt_handle_from_name(void *ctx, struct pan_wddm_open_nt_name_args *args)
{
   (void)ctx;
   fake.name_open_calls++;
   fake.name_desired_access = args->desired_access;
   fake.name_given = args->name;
   if (fake.name_open_nt != 0)
      return fake.name_open_nt;
   args->nt_handle = fake.name_handle;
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
   xp.query_resource_info_from_nt_handle = fake_query_resource_info;
   xp.open_resource_from_nt_handle = fake_open_resource;
   xp.query_resource_info = fake_query_resource_info_global;
   xp.open_resource2 = fake_open_resource2;
   xp.open_nt_handle_from_name = fake_open_nt_handle_from_name;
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

/*
 * 开发板原文 A：dwm 建 1920x1080 主表面时的两级私有数据。
 * 资源级取值来自
 *   CreateResource present/primary #1: DXGI_FORMAT_B8G8R8A8_UNORM 1920x1080x1
 *   MiscFlags=0x0 BindFlags=0xa8 MipLevels=1 ArraySize=1 samples=1
 * 分配级尺寸来自
 *   CreateSharedResource #1: 1920x1080 pitch 7680 size 8294400
 * 两级里没在开发板打出来的字段按建侧的约定填（Flags/BoFlags/Label/Alignment
 * 都是 0 或"不独占"那一档）：。
 */
static void
fake_board_create_dwm(void)
{
   memset(&fake.surf, 0, sizeof(fake.surf));
   fake.surf.Magic = RKG_SURF_PRIV_MAGIC;
   fake.surf.Version = RKG_SURF_PRIV_VERSION;
   fake.surf.Flags = 0;
   fake.surf.Width = 1920;
   fake.surf.Height = 1080;
   fake.surf.Pitch = 7680;
   fake.surf.Format = FAKE_DXGI_FORMAT_BGRA8_UNORM;
   fake.surf.BindFlags = 0xa8;
   fake.surf.MiscFlags = 0;
   fake.surf.MipLevels = 1;
   fake.surf.ArraySize = 1;
   fake.surf.SampleCount = 1;
   fake.surf.Reserved = 0;
   fake.surf.Modifier = 0;

   memset(&fake.alloc, 0, sizeof(fake.alloc));
   fake.alloc.Base.Magic = RKG_ALLOC_PRIV_MAGIC;
   fake.alloc.Base.Version = (uint16_t)RKG_ALLOC_PRIV_VERSION_2;
   fake.alloc.Base.Flags = 0;
   fake.alloc.Base.BoFlags = 0;
   fake.alloc.Base.ExclusiveVmSeq = 0;
   fake.alloc.Base.Label = 0;
   fake.alloc.Size = 8294400;
   fake.alloc.Alignment = 0;
   fake.alloc.Reserved = 0;

   fake.h_allocation = FAKE_HALLOC_A;
}

/*
 * 开发板原文 B：dwm 打开别的进程建的 1024x832 纹理。
 * 打开侧
 *   OpenResource #1: opened 1024x832 pitch 4096
 * 建侧同尺寸同尺寸的分配
 *   CreateSharedResource #1: 1024x832 pitch 4096 size 3407872
 */
static void
fake_board_open_dwm(void)
{
   fake_board_create_dwm();
   fake.surf.Width = 1024;
   fake.surf.Height = 832;
   fake.surf.Pitch = 4096;
   fake.alloc.Size = 3407872;
   fake.h_allocation = FAKE_HALLOC_A + 4;
}

/*
 * 开发板原文 C：vkinterop 在会话 0 用 D3D11（功能等级 10_1）建的共享纹理，
 * 256x256 B8G8R8A8_UNORM，misc 为 SHARED_NTHANDLE|SHARED_KEYEDMUTEX
 * 内核侧：256x256 pitch 1024 size 0x40000，resource priv 56 bytes，
 * allocation private 48 bytes
 * D3D 用户态驱动侧：CreateSharedResource #1: 256x256 pitch 1024 size 262144
 * D3D 运行时私有数据的长度开发板没打出来（改前的失败日志不含它）；这里取 256
 * 作设想值，只要求非 0。BindFlags/MiscFlags 开发板也没打出来，按 0 填，核对不看它们。
 */
#define FAKE_BOARD_VKINTEROP_RUNTIME_PRIV  256u

static void
fake_board_vkinterop(void)
{
   fake_board_create_dwm();
   fake.surf.Width = 256;
   fake.surf.Height = 256;
   fake.surf.Pitch = 1024;
   fake.surf.BindFlags = 0;
   fake.alloc.Size = 0x40000;
   fake.res_priv_size = 56;
   fake.total_priv_size = 48;
   fake.runtime_priv_size = FAKE_BOARD_VKINTEROP_RUNTIME_PRIV;
   fake.keyed_mutex = true;
   fake.h_allocation = FAKE_HALLOC_A + 8;
}

/*
 * 开发板原文四：WSI 在会话 1 用 D3D11 建的交换链纹理，1920x1061 B8G8R8A8_UNORM，
 * 不带键控互斥。Vulkan 侧导入的成功行
 *   imported 1920x1061 pitch 7680 size 8148480 format 87 (...; query out:
 *   NumAllocations=1 PrivateRuntimeDataSize=104 ResourcePrivateDriverDataSize=56
 *   TotalPrivateDriverDataSize=48; ...)
 * 内核侧建的分配
 *   size 7c6000 (asked 7c5600) ... 1920x1061 dxgi fmt 87 ... pitch 7680
 */
static void
fake_board_wsi_1061(void)
{
   fake_board_create_dwm();
   fake.surf.Width = 1920;
   fake.surf.Height = 1061;
   fake.surf.Pitch = 7680;
   fake.surf.BindFlags = 0;
   fake.alloc.Size = 8148480;
   fake.res_priv_size = 56;
   fake.total_priv_size = 48;
   fake.runtime_priv_size = 104;
   fake.keyed_mutex = false;
   fake.h_allocation = FAKE_HALLOC_A + 12;
}

/*
 *事实第 1、2、7 条的 KMT 全局句柄打开。全局句柄 0x400000c2、分配个数
 * 1、资源级私有数据 56 字节、总缓冲 48 字节、运行时私有数据 104 字节；头部
 * format=87 width=256 height=256 pitch=1024 bind=0x28 misc=0x2 mips=1 array=1
 * samples=1 modifier=0x0，分配级 size=262144、align=0
。
 */
#define FAKE_BOARD_HGLOBAL 0x400000c2u

static void
fake_board_kmt_import(void)
{
   fake_board_create_dwm();
   fake.surf.Width = 256;
   fake.surf.Height = 256;
   fake.surf.Pitch = 1024;
   fake.surf.BindFlags = 0x28;
   fake.surf.MiscFlags = 0x2;
   fake.alloc.Size = 262144;
   fake.res_priv_size = 56;
   fake.total_priv_size = 48;
   fake.runtime_priv_size = 104;
   fake.keyed_mutex = false;
   fake.h_allocation = FAKE_HALLOC_A + 16;
}

/* 把当前 fake.surf 的字段写成有效头部，与 desc 一起打包成资源级私有
 * 数据（200 字节）。头部写回 fake.surf（模拟 Open 回填的原文），描述块放进
 * res_extra；长度按 PAN_WDDM_SHARED_PRIV_BYTES。 */
static void
fake_pack_desc(const struct pan_wddm_shared_desc *desc)
{
   struct pan_wddm_shared_head sh;
   uint8_t buf[PAN_WDDM_SHARED_PRIV_MAX];

   memset(&sh, 0, sizeof(sh));
   sh.magic = PAN_WDDM_SHARED_HEAD_MAGIC;
   sh.version = PAN_WDDM_SHARED_HEAD_VERSION;
   sh.width = fake.surf.Width;
   sh.height = fake.surf.Height;
   sh.pitch = fake.surf.Pitch;
   sh.format = fake.surf.Format;
   sh.bind_flags = fake.surf.BindFlags;
   sh.misc_flags = fake.surf.MiscFlags;
   sh.mip_levels = fake.surf.MipLevels;
   sh.array_size = fake.surf.ArraySize;
   sh.sample_count = fake.surf.SampleCount;
   sh.modifier = fake.surf.Modifier;
   pan_wddm_shared_priv_pack(&sh, desc, buf, sizeof(buf));
   memcpy(&fake.surf, buf, sizeof(fake.surf));
   memcpy(fake.res_extra, buf + PAN_WDDM_SHARED_HEAD_BYTES,
          PAN_WDDM_SHARED_PRIV_BYTES - PAN_WDDM_SHARED_HEAD_BYTES);
   fake.res_priv_size = PAN_WDDM_SHARED_PRIV_BYTES;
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
   fake.alloc_ret = FAKE_ALLOC_RET_OI_INTO_TOTAL;
   fake_board_create_dwm();
   xp_fill();
}

/* D3D12 自建的共享对象（第 15 项）：头部 56 字节全 0（D3D12 建的堆与提交缓冲），
 * 之后是 D3D12 用户态驱动写的描述块；分配级 Size 取描述块的堆大小
 * （pan_wddm_shared_desc_check 按它核）；运行时私有数据取给定的原文 */
static void
fake_d3d12_created(const struct pan_wddm_shared_desc *desc, const uint32_t *rt,
                   uint32_t rt_bytes)
{
   fake_reset();
   fake_board_kmt_import();
   memset(&fake.surf, 0, sizeof(fake.surf));
   memset(fake.res_extra, 0, sizeof(fake.res_extra));
   memcpy(fake.res_extra, desc, sizeof(*desc));
   fake.res_priv_size = PAN_WDDM_SHARED_PRIV_BYTES;
   fake.alloc.Size = desc->heap_byte_size;
   fake.runtime_priv = rt;
   fake.runtime_priv_len = rt_bytes;
   fake.runtime_priv_size = rt_bytes;
}

int
main(void)
{
   struct pan_kmod_dev *dev;
   struct pan_wddm_shared_surf surf;
   struct pan_kmod_bo *bo, *bo2;
   unsigned n;

   fake_reset();
   dev = pan_wddm_kmod_dev_create_with_xport(&xp, NULL, 0, 0, 0, 0,
                                             &test_allocator);
   CHECK(dev != NULL);
   if (!dev) {
      printf("pan_wddm_kmod_share_open_test: FAIL (no device)\n");
      return 1;
   }

   /* ---- 1a. 开发板原文：dwm 建 1920x1080 主表面 ---- */
   fake_reset();
   memset(&surf, 0, sizeof(surf));
   bo = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, &surf);
   CHECK(bo != NULL);
   CHECK(fake.query_calls == 1 && fake.query_handle == FAKE_NT_HANDLE);
   CHECK(fake.open_calls == 1 && fake.open_handle == FAKE_NT_HANDLE);
   if (bo) {
      CHECK(bo->handle == FAKE_HALLOC_A);
      CHECK(bo->size == 8294400);
      CHECK((bo->flags & PAN_KMOD_BO_FLAG_IMPORTED) != 0);
      CHECK(p_atomic_read(&bo->refcnt) == 1);
   }
   CHECK(surf.width == 1920 && surf.height == 1080);
   CHECK(surf.pitch == 7680);                    /* 行距取自私有数据，不按宽度重算 */
   CHECK(surf.format == FAKE_DXGI_FORMAT_BGRA8_UNORM);
   CHECK(surf.bind_flags == 0xa8 && surf.misc_flags == 0);
   CHECK(surf.size == 8294400 && surf.modifier == 0);
   /* Open 的入参：分配个数与三块缓冲都按 Query 报的给；运行时私有数据为 0 时
    * 指针也为空；oi 全 0；键控互斥的初始数据不给 */
   CHECK(fake.open_num_allocations == 1);
   CHECK(fake.open_rt_size == 0 && !fake.open_rt_ptr);
   CHECK(fake.open_res_size == sizeof(RKG_SURF_PRIV) && fake.open_res_ptr);
   CHECK(fake.open_total_size == sizeof(RKG_ALLOC_PRIV2) && fake.open_total_ptr);
   CHECK(fake.open_oi_ptr == NULL && fake.open_oi_size == 0 &&
         fake.open_oi_halloc == 0);
   CHECK(fake.open_keyed_size == 0 && !fake.open_keyed_ptr);

   /* 最后一次放：只关这次的打开句柄（按资源、句柄表为空），不按句柄表销毁 */
   pan_kmod_bo_put(bo);
   CHECK(fake.destroy_calls == 1);               /* 关柄一次 */
   CHECK(fake.destroy_resource == FAKE_HRESOURCE);
   CHECK(fake.destroy_count == 0 && fake.destroy_alloc == 0);
   CHECK(fake.destroy_rt == (uint64_t)FAKE_HRESOURCE);

   /* ---- 1b. 开发板原文：dwm 打开 1024x832 纹理 ---- */
   fake_reset();
   fake_board_open_dwm();
   memset(&surf, 0, sizeof(surf));
   bo = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 3407872, &surf);
   CHECK(bo != NULL);
   if (bo)
      CHECK(bo->size == 3407872);
   CHECK(surf.width == 1024 && surf.height == 832 && surf.pitch == 4096);
   n = fake.destroy_calls;
   pan_kmod_bo_put(bo);
   CHECK(fake.destroy_calls == n + 1 && fake.destroy_resource == FAKE_HRESOURCE);

   /* ---- 2. 分配级私有数据只从总缓冲回来（oi 留空） ---- */
   fake_reset();
   fake.alloc_ret = FAKE_ALLOC_RET_TOTAL_ONLY;
   bo = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL);
   CHECK(bo != NULL);                            /* out_surf 可以不给 */
   if (bo)
      CHECK(bo->size == 8294400);
   pan_kmod_bo_put(bo);

   /* ---- 3a. 大小不符：调用方给的尺寸与 RKG_ALLOC_PRIV2.Size 不一致 ---- */
   fake_reset();
   CHECK(!pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 8192, NULL));
   CHECK(fake.open_calls == 1);
   CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);

   /* ---- 3b. 大小不符：Pitch × Height 超过分配尺寸 ---- */
   fake_reset();
   fake.alloc.Size = 4096;                       /* 1920x1080 pitch 7680 装不下 */
   CHECK(!pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL));
   CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);

   /* ---- 4a. 版本不符：RKG_SURF_PRIV.Version ---- */
   fake_reset();
   fake.surf.Version = 2;
   CHECK(!pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL));
   CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);

   /* ---- 4b. 版本不符：RKG_ALLOC_PRIV2.Base.Version ---- */
   fake_reset();
   fake.alloc.Base.Version = 1;
   CHECK(!pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL));
   CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);

   /* ---- 4c. 魔数不符（没回填私有数据的形态：两级都是 0） ---- */
   fake_reset();
   memset(&fake.surf, 0, sizeof(fake.surf));
   memset(&fake.alloc, 0, sizeof(fake.alloc));
   CHECK(!pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL));
   CHECK(fake.destroy_calls == 1);

   /* ---- 5. 句柄为空：连 Query 都不该发 ---- */
   fake_reset();
   CHECK(!pan_wddm_kmod_bo_import_shared_nt_handle(dev, NULL, 0, NULL));
   CHECK(fake.query_calls == 0 && fake.open_calls == 0 && fake.destroy_calls == 0);

   /* ---- 6. 传输没有打开入口（回调传输的形态） ---- */
   fake_reset();
   xp.query_resource_info_from_nt_handle = NULL;
   xp.open_resource_from_nt_handle = NULL;
   CHECK(!pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL));
   CHECK(fake.query_calls == 0 && fake.destroy_calls == 0);
   xp_fill();

   /* ---- 7a. Query 失败 ---- */
   fake_reset();
   fake.query_nt = (NTSTATUS)0xC000000DL;        /* 开发板带映射让出的原值形状 */
   CHECK(!pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL));
   CHECK(fake.query_calls == 1 && fake.open_calls == 0 && fake.destroy_calls == 0);

   /* ---- 7b. Open 失败：没有句柄要关 ---- */
   fake_reset();
   fake.open_nt = (NTSTATUS)0xC0000023L;
   CHECK(!pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL));
   CHECK(fake.open_calls == 1 && fake.destroy_calls == 0);

   /* ---- 7b'. Open 回开发板的 0xC000000D：同样没有句柄要关 ---- */
   fake_reset();
   fake.open_nt = FAKE_STATUS_INVALID_PARAMETER;
   CHECK(!pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL));
   CHECK(fake.open_calls == 1 && fake.destroy_calls == 0);

   /* ---- 7c. Open 回了 0 号分配句柄：按失败处理，关掉这次的打开 ---- */
   fake_reset();
   fake.h_allocation = 0;
   CHECK(!pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL));
   CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);

   /* ---- 7d. 分配个数不是 1：不打开 ---- */
   fake_reset();
   fake.num_allocations = 2;
   CHECK(!pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL));
   CHECK(fake.open_calls == 0 && fake.destroy_calls == 0);

   /* ---- 8. 同一分配导入两次：第二次的打开多余，关掉它、复用已有 BO ---- */
   fake_reset();
   bo = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL);
   CHECK(bo != NULL);
   CHECK(fake.destroy_calls == 0);
   bo2 = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL);
   CHECK(bo2 == bo);
   if (bo)
      CHECK(p_atomic_read(&bo->refcnt) == 2);
   CHECK(fake.open_calls == 2);
   CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
   pan_kmod_bo_put(bo2);
   CHECK(fake.destroy_calls == 1);               /* 还有一次引用：不动 */
   pan_kmod_bo_put(bo);
   CHECK(fake.destroy_calls == 2);               /* 最后一次放：关打开句柄 */

   /* ---- 8b. 打开档导入的"是否新建"在句柄表的锁内决定：第一次 created 为真，
    * BO 记下这次打开的三个句柄（开发板 vkinterop 的键控互斥与同步对象原值）；
    * 第二次 created 为假、回同一 BO，导入本身不关任何句柄（第二次打开的三个
    * 句柄归调用方关）；最后一次放只按第一次的三个句柄依次关 ---- */
   fake_reset();
   {
      bool created = false;

      bo = pan_kmod_bo_import_wddm_opened(dev, FAKE_HALLOC_A, 0x40000,
                                          FAKE_HRESOURCE, FAKE_BOARD_HKEYEDMUTEX,
                                          FAKE_BOARD_HSYNCOBJECT, &created);
      CHECK(bo != NULL && created);
      bo2 = pan_kmod_bo_import_wddm_opened(dev, FAKE_HALLOC_A, 0x40000,
                                           FAKE_HRESOURCE + 0x40u,
                                           FAKE_BOARD_HKEYEDMUTEX + 0x40u,
                                           FAKE_BOARD_HSYNCOBJECT + 0x40u,
                                           &created);
      CHECK(bo2 == bo && !created);
      if (bo)
         CHECK(p_atomic_read(&bo->refcnt) == 2);
      CHECK(fake.destroy_calls == 0 && fake.keyed_destroy_calls == 0 &&
            fake.sync_destroy_calls == 0);
      pan_kmod_bo_put(bo2);
      CHECK(fake.destroy_calls == 0 && fake.keyed_destroy_calls == 0);
      pan_kmod_bo_put(bo);
      CHECK(fake.keyed_destroy_calls == 1 &&
            fake.destroyed_keyed == FAKE_BOARD_HKEYEDMUTEX);
      CHECK(fake.sync_destroy_calls == 1 &&
            fake.destroyed_sync == FAKE_BOARD_HSYNCOBJECT);
      CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
      CHECK(fake.order_len == 3 && memcmp(fake.order, "KSR", 3) == 0);
   }

   /* ---- 9a. 开发板原文三：vkinterop 的 256x256 共享纹理，运行时私有数据非 0 ----
    * 假 Open 要求运行时私有数据缓冲不短于 Query 报的长度；改前恒传 0 字节，
    * 在这里会回 0xC000000D，与开发板相同 */
   fake_reset();
   fake_board_vkinterop();
   memset(&surf, 0, sizeof(surf));
   bo = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, &surf);
   CHECK(bo != NULL);
   CHECK(fake.open_rt_size == FAKE_BOARD_VKINTEROP_RUNTIME_PRIV && fake.open_rt_ptr);
   CHECK(fake.open_res_size == 56 && fake.open_total_size == 48);
   CHECK(fake.open_keyed_size == 0 && !fake.open_keyed_ptr);
   if (bo) {
      CHECK(bo->handle == FAKE_HALLOC_A + 8);
      CHECK(bo->size == 0x40000);
   }
   CHECK(surf.width == 256 && surf.height == 256 && surf.pitch == 1024);
   CHECK(surf.size == 262144 && surf.format == FAKE_DXGI_FORMAT_BGRA8_UNORM);
   n = fake.destroy_calls;
   pan_kmod_bo_put(bo);
   CHECK(fake.destroy_calls == n + 1 && fake.destroy_resource == FAKE_HRESOURCE);
   /* 带键控互斥的资源，放 BO 时两个句柄各关一次（开发板原值），
    * 顺序是键控互斥 → 同步对象 → 资源 */
   CHECK(fake.keyed_destroy_calls == 1 &&
         fake.destroyed_keyed == FAKE_BOARD_HKEYEDMUTEX);
   CHECK(fake.sync_destroy_calls == 1 &&
         fake.destroyed_sync == FAKE_BOARD_HSYNCOBJECT);
   CHECK(fake.order_len == 3 && memcmp(fake.order, "KSR", 3) == 0);

   /* ---- 9b. 同一纹理，调用方按 Vulkan 的内存需求给了尺寸 ---- */
   fake_reset();
   fake_board_vkinterop();
   bo = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 262144, NULL);
   CHECK(bo != NULL);
   pan_kmod_bo_put(bo);

   /* ---- 9c. 运行时私有数据为 0（kmtsmoke 经 D3DKMT 直接建的资源就是这样，
    *      开发板 Query 回 total_priv=48 ）：
    *      指针空、长度 0 照样能开 ---- */
   fake_reset();
   fake_board_vkinterop();
   fake.runtime_priv_size = 0;
   bo = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL);
   CHECK(bo != NULL);
   CHECK(fake.open_rt_size == 0 && !fake.open_rt_ptr);
   pan_kmod_bo_put(bo);

   /* ---- 9d. 运行时私有数据长得离谱：不打开 ---- */
   fake_reset();
   fake_board_vkinterop();
   fake.runtime_priv_size = 65536u + 1u;
   CHECK(!pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL));
   CHECK(fake.query_calls == 1 && fake.open_calls == 0 && fake.destroy_calls == 0);

   /* 运行时私有数据正好在上限上：能开 */
   fake_reset();
   fake_board_vkinterop();
   fake.runtime_priv_size = 65536u;
   bo = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL);
   CHECK(bo != NULL);
   CHECK(fake.open_rt_size == 65536u);
   pan_kmod_bo_put(bo);

   /* ---- 10a. oi 指到总缓冲以外：不读它，改读总缓冲 ---- */
   fake_reset();
   fake.alloc_ret = FAKE_ALLOC_RET_OI_OUTSIDE;
   bo = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL);
   CHECK(bo != NULL);
   if (bo)
      CHECK(bo->size == 8294400);
   pan_kmod_bo_put(bo);

   /* ---- 10b. oi 留空、总缓冲只写了 16 字节：没有 RKG_ALLOC_PRIV2，关句柄 ---- */
   fake_reset();
   fake.alloc_ret = FAKE_ALLOC_RET_TOTAL_ONLY;
   fake.total_written = 16;
   CHECK(!pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL));
   CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);

   /* ---- 10c. 内核报写入长度超过缓冲：按缓冲长度截，照样能开 ---- */
   fake_reset();
   fake.alloc_ret = FAKE_ALLOC_RET_TOTAL_ONLY;
   fake.total_written = 4096;
   bo = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL);
   CHECK(bo != NULL);
   pan_kmod_bo_put(bo);

   /* ---- 11. 开发板原文四：1920x1061 交换链纹理 ----
    * BO 按页取整，表面描述里的 size 仍是请求字节数（日志里打的就是它） */
   fake_reset();
   fake_board_wsi_1061();
   memset(&surf, 0, sizeof(surf));
   bo = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, &surf);
   CHECK(bo != NULL);
   if (bo) {
      CHECK(bo->handle == FAKE_HALLOC_A + 12);
      CHECK(bo->size == 0x7C6000);              /* 8151040 */
   }
   CHECK(surf.width == 1920 && surf.height == 1061 && surf.pitch == 7680);
   CHECK(surf.size == 8148480 && surf.format == FAKE_DXGI_FORMAT_BGRA8_UNORM);
   CHECK(fake.open_rt_size == 104 && fake.open_res_size == 56 &&
         fake.open_total_size == 48);
   /* Vulkan 侧拒绝时（panvk_AllocateMemory 的 err_put_bo）只放 BO：关一次
    * 打开句柄，句柄表为空；全程不调 GPU 地址的入口 */
   pan_kmod_bo_put(bo);
   CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
   CHECK(fake.destroy_count == 0 && fake.destroy_alloc == 0);
   CHECK(fake.va_calls == 0);
   /* 开发板原文四不带键控互斥（hKeyedMutex=0x0 hSyncObject=0x0
）：两个销毁入口都不调 */
   CHECK(fake.keyed_destroy_calls == 0 && fake.sync_destroy_calls == 0);

   /* 调用方给的尺寸仍按请求字节数核对：给按页取整后的数不算"同一张纹理" */
   fake_reset();
   fake_board_wsi_1061();
   CHECK(!pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0x7C6000,
                                                   NULL));
   CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
   fake_reset();
   fake_board_wsi_1061();
   bo = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 8148480, NULL);
   CHECK(bo != NULL);
   pan_kmod_bo_put(bo);

   /* ---- 12a. 打开成功之后的失败：键控互斥与同步对象也要关掉 ----
    * 尺寸不符走 err，两个句柄各关一次，顺序同正常放 BO */
   fake_reset();
   fake_board_vkinterop();
   CHECK(!pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 8192, NULL));
   CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
   CHECK(fake.keyed_destroy_calls == 1 &&
         fake.destroyed_keyed == FAKE_BOARD_HKEYEDMUTEX);
   CHECK(fake.sync_destroy_calls == 1 &&
         fake.destroyed_sync == FAKE_BOARD_HSYNCOBJECT);
   CHECK(fake.order_len == 3 && memcmp(fake.order, "KSR", 3) == 0);

   /* ---- 12b. 关不掉：只记一次原因、不重试，同步对象与资源正常关 ---- */
   fake_reset();
   fake_board_vkinterop();
   fake.keyed_destroy_nt = FAKE_STATUS_INVALID_PARAMETER;   /* 开发板同款失败码形状 */
   bo = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL);
   CHECK(bo != NULL);
   pan_kmod_bo_put(bo);
   CHECK(fake.keyed_destroy_calls == 1);          /* 调过一次，不重试 */
   CHECK(fake.sync_destroy_calls == 1 &&
         fake.destroyed_sync == FAKE_BOARD_HSYNCOBJECT);
   CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);

   /* ---- 12c. 同一带键控互斥的纹理开两次：多余那次打开的三个句柄
    * 立即关掉；最后一次放只关第一次打开的那组 ---- */
   fake_reset();
   fake_board_vkinterop();
   bo = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL);
   CHECK(bo != NULL);
   bo2 = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL);
   CHECK(bo2 == bo);
   CHECK(fake.keyed_destroy_calls == 1 && fake.sync_destroy_calls == 1);
   CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
   CHECK(fake.order_len == 3 && memcmp(fake.order, "KSR", 3) == 0);
   pan_kmod_bo_put(bo2);
   CHECK(fake.keyed_destroy_calls == 1 && fake.destroy_calls == 1);
   pan_kmod_bo_put(bo);
   CHECK(fake.keyed_destroy_calls == 2 && fake.sync_destroy_calls == 2);
   CHECK(fake.destroy_calls == 2);
   CHECK(fake.order_len == 6 && memcmp(fake.order, "KSRKSR", 6) == 0);

   /* 已是整页的不变：1920x1080 主表面仍是 8294400 */
   fake_reset();
   bo = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL);
   CHECK(bo != NULL);
   if (bo)
      CHECK(bo->size == 8294400);
   pan_kmod_bo_put(bo);

   /* ---- 13a. NT 导入档拒多 mip：探针 -sharex 的 sharex_mips 形状（7 mip），
    *      按 NT 句柄导入（Vulkan、OpenCL 的路）必须照旧拒绝并写原因 ---- */
   fake_reset();
   fake.surf.MipLevels = 7;
   bo = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL);
   CHECK(bo == NULL);
   CHECK(fake.open_calls == 1 && fake.destroy_calls == 1);   /* 关掉这次打开 */
   CHECK(fake.order_len == 1 && fake.order[0] == 'R');

   /* ---- 13b. NT 导入档拒多层：sharex_array 的形状（4 层） ---- */
   fake_reset();
   fake.surf.ArraySize = 4;
   bo = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL);
   CHECK(bo == NULL);
   CHECK(fake.open_calls == 1 && fake.destroy_calls == 1);

   /* ---- 14. D3D 打开档（pan_wddm_kmod_shared_priv_check_d3d_open）：同一份
    *      规则的另一种调用口径，多 mip、多层在这里放行。不走传输，直接调。
    *      与 13a / 13b 同一批输入：NT 档拒、D3D 档收——两种口径都传入一遍。 ---- */
   {
      /* 探针 -sharex 的三个扩展形状：7 mip、4 层、7x4。私有数据按建侧新约定：
       * Pitch 写第 0 级行距（64 B 的倍数），其余字段照 dwm 的开发板原文 */
      const struct {
         uint32_t mips, array;
      } multi_cases[] = { { 7, 1 }, { 1, 4 }, { 7, 4 } };

      for (unsigned i = 0; i < ARRAY_SIZE(multi_cases); i++) {
         fake_reset();
         fake.surf.MipLevels = multi_cases[i].mips;
         fake.surf.ArraySize = multi_cases[i].array;
         fake.surf.Pitch = 64;   /* 多 mip 隐式布局的第 0 级行距：64 B 对齐即可 */
         CHECK(pan_wddm_kmod_shared_priv_check_d3d_open(&fake.surf,
                                                        sizeof(fake.surf)));
      }

      /* 上限恰好取满与越界：15 / 2048 收，16 / 2049 拒（与前端
       * UmdPolicy.h SharedAllocShapeOk 同源的上限） */
      fake_reset();
      fake.surf.MipLevels = 15;
      fake.surf.ArraySize = 2048;
      fake.surf.Pitch = 64;
      CHECK(pan_wddm_kmod_shared_priv_check_d3d_open(&fake.surf,
                                                     sizeof(fake.surf)));
      fake.surf.MipLevels = 16;
      CHECK(!pan_wddm_kmod_shared_priv_check_d3d_open(&fake.surf,
                                                      sizeof(fake.surf)));
      fake.surf.MipLevels = 15;
      fake.surf.ArraySize = 2049;
      CHECK(!pan_wddm_kmod_shared_priv_check_d3d_open(&fake.surf,
                                                      sizeof(fake.surf)));

      /* 开发板原样仍收：dwm 建的 1920x1080 共享面（1 mip、1 层、pitch 7680）。
       * 逐字段坏了都要拒：魔数、版本、采样数、行距不对齐、非线性 */
      fake_reset();
      CHECK(pan_wddm_kmod_shared_priv_check_d3d_open(&fake.surf,
                                                     sizeof(fake.surf)));
      fake.surf.Magic = 0x12345678u;
      CHECK(!pan_wddm_kmod_shared_priv_check_d3d_open(&fake.surf,
                                                      sizeof(fake.surf)));
      fake_reset();
      fake.surf.Version = 2;
      CHECK(!pan_wddm_kmod_shared_priv_check_d3d_open(&fake.surf,
                                                      sizeof(fake.surf)));
      fake_reset();
      fake.surf.SampleCount = 2;
      CHECK(!pan_wddm_kmod_shared_priv_check_d3d_open(&fake.surf,
                                                      sizeof(fake.surf)));
      fake_reset();
      fake.surf.Pitch = 100;   /* 不是 64 的倍数 */
      CHECK(!pan_wddm_kmod_shared_priv_check_d3d_open(&fake.surf,
                                                      sizeof(fake.surf)));
      fake_reset();
      fake.surf.Modifier = 0x0800000000000001ull;   /* 非线性 */
      CHECK(!pan_wddm_kmod_shared_priv_check_d3d_open(&fake.surf,
                                                      sizeof(fake.surf)));

      /* 长度不足同样拒 */
      fake_reset();
      CHECK(!pan_wddm_kmod_shared_priv_check_d3d_open(&fake.surf,
                                                      (uint32_t)sizeof(fake.surf) - 1));
   }

   /* ---- 15. 全局句柄：的读数（NumAllocations=1、资源级
    *      56、总缓冲 48、运行时 104、256x256 pitch 1024 size 262144），按 VK
    *      导入档打开；BO 归属为打开档，最后一次放关资源句柄 ---- */
   fake_reset();
   fake_board_kmt_import();
   {
      const struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_GLOBAL_HANDLE,
         .global_handle = FAKE_BOARD_HGLOBAL,
      };
      struct pan_wddm_shared_import import;

      bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                          WDDM_SHARED_PRIV_VK_IMPORT, &import);
      CHECK(bo != NULL);
      CHECK(fake.global_query_calls == 1 &&
            fake.global_query_handle == FAKE_BOARD_HGLOBAL);
      CHECK(fake.global_open_calls == 1 &&
            fake.global_open_handle == FAKE_BOARD_HGLOBAL);
      CHECK(fake.global_open_rt_size == 104 && fake.global_open_rt_ptr);
      CHECK(fake.global_open_res_size == 56 && fake.global_open_res_ptr);
      CHECK(fake.global_open_total_size == 48 && fake.global_open_total_ptr);
      CHECK(import.bo == bo);
      CHECK(import.head_valid);
      CHECK(import.res_priv_size == 56 && import.alloc_priv_size == 48);
      CHECK(import.h_keyed_mutex == 0 && import.h_sync_object == 0);
      CHECK(import.surf.width == 256 && import.surf.height == 256);
      CHECK(import.surf.pitch == 1024 && import.surf.size == 262144);
      CHECK(import.surf.format == FAKE_DXGI_FORMAT_BGRA8_UNORM);
      CHECK(import.surf.bind_flags == 0x28 && import.surf.misc_flags == 0x2);
      CHECK(fake.keyed_destroy_calls == 0 && fake.sync_destroy_calls == 0);
      n = fake.destroy_calls;
      pan_kmod_bo_put(bo);
      CHECK(fake.destroy_calls == n + 1 && fake.destroy_resource == FAKE_HRESOURCE);
      CHECK(fake.destroy_count == 0 && fake.destroy_alloc == 0);
      CHECK(fake.destroy_rt == (uint64_t)FAKE_HRESOURCE);
   }

   /* 16. 全局句柄的同一分配导入两次：第二次的打开多余，关掉它、复用已有 BO */
   fake_reset();
   fake_board_kmt_import();
   {
      const struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_GLOBAL_HANDLE,
         .global_handle = FAKE_BOARD_HGLOBAL,
      };

      bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                          WDDM_SHARED_PRIV_VK_IMPORT, NULL);
      CHECK(bo != NULL);
      bo2 = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                           WDDM_SHARED_PRIV_VK_IMPORT, NULL);
      CHECK(bo2 == bo);
      CHECK(fake.global_open_calls == 2);
      CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
      pan_kmod_bo_put(bo2);
      CHECK(fake.destroy_calls == 1);
      pan_kmod_bo_put(bo);
      CHECK(fake.destroy_calls == 2);
   }

   /* 17. 头部 56 字节全 0、长度 56 + 描述块（200 字节，D3D12 堆的形状）：
    *      VK 导入档放行并交回全文，描述块的字节原样 */
   fake_reset();
   fake_board_kmt_import();
   {
      struct pan_wddm_shared_desc desc = {
         .magic = PAN_WDDM_SHARED_DESC_MAGIC,
         .version = PAN_WDDM_SHARED_DESC_VERSION,
         .size = sizeof(struct pan_wddm_shared_desc),
         .flags = 0,   /* 只建堆，不带资源描述 */
         .heap_byte_size = 262144,
         .heap_alignment = 65536,
         .heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0,
         .heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE,
         .heap_flags = PAN_WDDM_SHARED_HEAP_FLAGS_KNOWN,
      };
      const struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_GLOBAL_HANDLE,
         .global_handle = FAKE_BOARD_HGLOBAL,
      };
      struct pan_wddm_shared_import import;
      uint8_t res_priv_buf[PAN_WDDM_SHARED_PRIV_MAX];

      fake.res_priv_size = PAN_WDDM_SHARED_PRIV_BYTES;   /* 200 */
      memset(&fake.surf, 0, sizeof(fake.surf));
      /* 打包成头部全 0 + 描述块 144 字节；假 Open 回的是"头部之后"的那一段，
       * 所以只取描述块放进 res_extra */
      pan_wddm_shared_priv_pack(NULL, &desc, res_priv_buf, sizeof(res_priv_buf));
      memcpy(fake.res_extra, res_priv_buf + PAN_WDDM_SHARED_HEAD_BYTES,
             PAN_WDDM_SHARED_PRIV_BYTES - PAN_WDDM_SHARED_HEAD_BYTES);

      bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                          WDDM_SHARED_PRIV_VK_IMPORT, &import);
      CHECK(bo != NULL);
      CHECK(!import.head_valid);
      CHECK(import.res_priv_size == PAN_WDDM_SHARED_PRIV_BYTES);
      CHECK(import.surf.size == 262144);
      CHECK(import.surf.width == 0 && import.surf.pitch == 0 &&
            import.surf.modifier == 0);
      /* 前 56 字节全 0，描述块 144 字节原样交回 */
      for (unsigned i = 0; i < PAN_WDDM_SHARED_HEAD_BYTES; i++)
         CHECK(import.res_priv[i] == 0);
      CHECK(memcmp(import.res_priv + PAN_WDDM_SHARED_HEAD_BYTES, fake.res_extra,
                   PAN_WDDM_SHARED_PRIV_BYTES - PAN_WDDM_SHARED_HEAD_BYTES) == 0);
      pan_kmod_bo_put(bo);
      CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
   }

   /* 18. 同一份全 0 头部 + 描述块的私有数据走 的 NT 导入档（旧的包装）：
    *      行为不变，照旧按魔数拒绝并关掉这次打开 */
   fake_reset();
   fake_board_kmt_import();
   fake.res_priv_size = PAN_WDDM_SHARED_PRIV_BYTES;
   memset(&fake.surf, 0, sizeof(fake.surf));
   memset(fake.res_extra, 0, sizeof(fake.res_extra));
   CHECK(!pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, NULL));
   CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);

   /* 19. 头部魔数错、Modifier 非 0：VK 导入档也拒绝（非全 0 又无效），
    *      原因行带字段名与取值 */
   fake_reset();
   fake.surf.Magic = 0x12345678u;
   fake.surf.Modifier = RKG_SURF_MOD_AFBC;
   {
      const struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_NT_HANDLE,
         .nt_handle = FAKE_NT_HANDLE,
      };

      bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                          WDDM_SHARED_PRIV_VK_IMPORT, NULL);
      CHECK(bo == NULL);
      CHECK(fake.open_calls == 1);
      CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
   }

   /* 20. 按名字：名字打不开时只写原因，不调后面的入口 */
   fake_reset();
   fake.name_open_nt = (NTSTATUS)0xC0000034L;   /* STATUS_OBJECT_NAME_NOT_FOUND */
   {
      const uint16_t *name = (const uint16_t *)L"Local\\pan_wddm_kmod_test";
      const struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_NAME,
         .name = name,
      };

      CHECK(!pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                            WDDM_SHARED_PRIV_VK_IMPORT, NULL));
      CHECK(fake.name_open_calls == 1);
      CHECK(fake.query_calls == 0 && fake.open_calls == 0 &&
            fake.destroy_calls == 0);
      CHECK(fake.name_desired_access == 0x10000000u);   /* GENERIC_ALL */
      CHECK(fake.name_given != NULL &&
            wcscmp((const wchar_t *)fake.name_given,
                   L"Local\\pan_wddm_kmod_test") == 0);
   }

   /* 21. 按名字取到 NT 句柄、随后的打开失败：这次得到的 NT 句柄被关掉一次 */
   {
      HANDLE h = CreateEventW(NULL, FALSE, FALSE, NULL);
      DWORD info;

      CHECK(h != NULL);
      CHECK(GetHandleInformation(h, &info) != 0);
      fake_reset();
      fake.name_handle = h;
      fake.query_nt = FAKE_STATUS_INVALID_PARAMETER;
      {
         const struct pan_wddm_shared_src src = {
            .type = PAN_WDDM_SHARED_SRC_NAME,
            .name = (const uint16_t *)L"Local\\pan_wddm_kmod_test",
         };

         CHECK(!pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                               WDDM_SHARED_PRIV_VK_IMPORT,
                                               NULL));
      }
      CHECK(fake.name_open_calls == 1 && fake.query_calls == 1);
      CHECK(fake.open_calls == 0 && fake.destroy_calls == 0);
      /* 句柄已被关掉：再查它应当无效 */
      CHECK(GetHandleInformation(h, &info) == 0);
   }

   /* 22. 按名字取到 NT 句柄、打开成功：BO 建成，NT 句柄同样被关掉 */
   {
      HANDLE h = CreateEventW(NULL, FALSE, FALSE, NULL);
      DWORD info;

      CHECK(h != NULL);
      fake_reset();
      fake_board_kmt_import();
      fake.name_handle = h;
      {
         const struct pan_wddm_shared_src src = {
            .type = PAN_WDDM_SHARED_SRC_NAME,
            .name = (const uint16_t *)L"Local\\pan_wddm_kmod_test",
         };
         struct pan_wddm_shared_import import;

         bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                             WDDM_SHARED_PRIV_VK_IMPORT,
                                             &import);
         CHECK(bo != NULL);
         CHECK(import.surf.size == 262144);
      }
      CHECK(fake.name_open_calls == 1 && fake.query_calls == 1 &&
            fake.open_calls == 1);
      CHECK(GetHandleInformation(h, &info) == 0);
      pan_kmod_bo_put(bo);
      CHECK(fake.destroy_calls == 1);
   }

   /* 23. 传输没有全局句柄与按名字的入口（回调传输的形态）：拒绝，不调任何入口 */
   fake_reset();
   xp.query_resource_info = NULL;
   xp.open_resource2 = NULL;
   {
      const struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_GLOBAL_HANDLE,
         .global_handle = FAKE_BOARD_HGLOBAL,
      };

      CHECK(!pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                            WDDM_SHARED_PRIV_VK_IMPORT, NULL));
      CHECK(fake.global_query_calls == 0 && fake.global_open_calls == 0);
   }
   xp_fill();
   fake_reset();
   xp.open_nt_handle_from_name = NULL;
   {
      const struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_NAME,
         .name = (const uint16_t *)L"Local\\pan_wddm_kmod_test",
      };

      CHECK(!pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                            WDDM_SHARED_PRIV_VK_IMPORT, NULL));
      CHECK(fake.name_open_calls == 0 && fake.query_calls == 0);
   }
   xp_fill();

   /* 24. 来源为空、类型未知、全局句柄为 0、名字为空：都拒绝并写原因 */
   fake_reset();
   CHECK(!pan_wddm_kmod_bo_import_shared(dev, NULL, 0,
                                         WDDM_SHARED_PRIV_VK_IMPORT, NULL));
   {
      struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_GLOBAL_HANDLE,
         .global_handle = 0,
      };

      CHECK(!pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                            WDDM_SHARED_PRIV_VK_IMPORT, NULL));
      src.type = PAN_WDDM_SHARED_SRC_NAME;
      src.name = NULL;
      CHECK(!pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                            WDDM_SHARED_PRIV_VK_IMPORT, NULL));
      src.type = (enum pan_wddm_shared_src_type)99;
      CHECK(!pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                            WDDM_SHARED_PRIV_VK_IMPORT, NULL));
   }
   CHECK(fake.query_calls == 0 && fake.global_query_calls == 0 &&
         fake.name_open_calls == 0);

   /* 25. 全局句柄：调用方给的尺寸与 RKG_ALLOC_PRIV2.Size 不符时拒绝、关这次打开；
    *      正好相等时照旧放行（按请求字节数比，不按页取整的数比） */
   fake_reset();
   fake_board_kmt_import();
   {
      const struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_GLOBAL_HANDLE,
         .global_handle = FAKE_BOARD_HGLOBAL,
      };

      CHECK(!pan_wddm_kmod_bo_import_shared(dev, &src, 8192,
                                            WDDM_SHARED_PRIV_VK_IMPORT, NULL));
      CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
   }
   fake_reset();
   fake_board_kmt_import();
   {
      const struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_GLOBAL_HANDLE,
         .global_handle = FAKE_BOARD_HGLOBAL,
      };

      bo = pan_wddm_kmod_bo_import_shared(dev, &src, 262144,
                                          WDDM_SHARED_PRIV_VK_IMPORT, NULL);
      CHECK(bo != NULL);
      pan_kmod_bo_put(bo);
   }

   /* 26. 带键控互斥的资源经新入口导入：两个句柄交回、导入时不关；显式
    *      pan_wddm_kmod_bo_close_keyed_mutex 各关一次，之后的最后一次放只关资源 */
   fake_reset();
   fake_board_vkinterop();
   {
      const struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_NT_HANDLE,
         .nt_handle = FAKE_NT_HANDLE,
      };
      struct pan_wddm_shared_import import;

      bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                          WDDM_SHARED_PRIV_NT_IMPORT, &import);
      CHECK(bo != NULL);
      CHECK(import.h_keyed_mutex == FAKE_BOARD_HKEYEDMUTEX);
      CHECK(import.h_sync_object == FAKE_BOARD_HSYNCOBJECT);
      CHECK(fake.keyed_destroy_calls == 0 && fake.sync_destroy_calls == 0);
      CHECK(fake.destroy_calls == 0);

      pan_wddm_kmod_bo_close_keyed_mutex(dev, bo);
      CHECK(fake.keyed_destroy_calls == 1 &&
            fake.destroyed_keyed == FAKE_BOARD_HKEYEDMUTEX);
      CHECK(fake.sync_destroy_calls == 1 &&
            fake.destroyed_sync == FAKE_BOARD_HSYNCOBJECT);
      CHECK(fake.order_len == 2 && memcmp(fake.order, "KS", 2) == 0);

      pan_kmod_bo_put(bo);
      CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
      CHECK(fake.keyed_destroy_calls == 1 && fake.sync_destroy_calls == 1);
      CHECK(fake.order_len == 3 && memcmp(fake.order, "KSR", 3) == 0);
   }

   /* 27. 旧的包装与新的 NT 入口结果一致：同一份开发板原文、同一组句柄与顺序 */
   fake_reset();
   fake_board_vkinterop();
   bo = pan_wddm_kmod_bo_import_shared_nt_handle(dev, FAKE_NT_HANDLE, 0, &surf);
   CHECK(bo != NULL);
   CHECK(surf.width == 256 && surf.height == 256 && surf.pitch == 1024);
   pan_kmod_bo_put(bo);
   CHECK(fake.order_len == 3 && memcmp(fake.order, "KSR", 3) == 0);

   /* 28. VK 导入档带合格描述块：头部按 D3D12 一侧 AFBC 0x51 的写法（Modifier=0x51、
    *      MipLevels=7），头部字段一个都不核，布局由描述块承担；头部原样交回，
    *      不被改写 */
   fake_reset();
   fake_board_kmt_import();
   {
      struct pan_wddm_shared_desc desc = {
         .magic = PAN_WDDM_SHARED_DESC_MAGIC,
         .version = PAN_WDDM_SHARED_DESC_VERSION,
         .size = sizeof(struct pan_wddm_shared_desc),
         .flags = 0,   /* 只建堆，不带资源描述 */
         .heap_byte_size = 262144,
         .heap_alignment = 65536,
         .heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0,
         .heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE,
         .heap_flags = PAN_WDDM_SHARED_HEAP_FLAGS_KNOWN,
      };
      const struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_NT_HANDLE,
         .nt_handle = FAKE_NT_HANDLE,
      };
      struct pan_wddm_shared_import import;
      RKG_SURF_PRIV head;

      head = fake.surf;
      head.MipLevels = 7;                    /* 多 mip：NT 导入档拒，描述块档放行 */
      head.ArraySize = 1;
      head.Pitch = 1024;
      head.Modifier = RKG_SURF_MOD_AFBC;     /* AFBC 0x51：NT 导入档拒 */

      fake.surf = head;
      fake_pack_desc(&desc);

      bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                          WDDM_SHARED_PRIV_VK_IMPORT, &import);
      CHECK(bo != NULL);
      CHECK(import.head_valid);
      CHECK(import.res_priv_size == PAN_WDDM_SHARED_PRIV_BYTES);
      CHECK(import.surf.modifier == RKG_SURF_MOD_AFBC);
      CHECK(import.surf.width == 256 && import.surf.height == 256);
      /* 头部字段原样交回，没有被改写 */
      CHECK(memcmp(import.res_priv, &head, sizeof(head)) == 0);
      pan_kmod_bo_put(bo);
      CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
   }

   /* 29. VK 导入档、头部有效但没有描述块：D3D11 用户态驱动建的共享纹理可以有
    *      多级 mip 与多层（开发板实测 256×256、7 级 mip），这些放行；单采样、
    *      行距 256 对齐与线性照旧核。原因行带字段名与取值。 */
   fake_reset();
   fake_board_kmt_import();
   fake.surf.MipLevels = 7;                    /* 的头部形状 */
   fake.surf.ArraySize = 1;
   fake.surf.Format = 28;                      /* DXGI_FORMAT_R8G8B8A8_UNORM */
   fake.alloc.Size = 352256;
   {
      const struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_NT_HANDLE,
         .nt_handle = FAKE_NT_HANDLE,
      };
      struct pan_wddm_shared_import import;

      bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                          WDDM_SHARED_PRIV_VK_IMPORT, &import);
      CHECK(bo != NULL);
      CHECK(import.head_valid);
      CHECK(import.res_priv_size == sizeof(RKG_SURF_PRIV));
      /* 头部原样交回：MipLevels=7、ArraySize=1 都在里面 */
      CHECK(memcmp(import.res_priv, &fake.surf, sizeof(fake.surf)) == 0);
      pan_kmod_bo_put(bo);
      CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
   }

   /* 29b. 多层（ArraySize=4）同样放行 */
   fake_reset();
   fake_board_kmt_import();
   fake.surf.ArraySize = 4;
   {
      const struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_NT_HANDLE,
         .nt_handle = FAKE_NT_HANDLE,
      };

      bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                          WDDM_SHARED_PRIV_VK_IMPORT, NULL);
      CHECK(bo != NULL);
      pan_kmod_bo_put(bo);
      CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
   }

   /* 29c. 多采样：拒，原因带 SampleCount */
   fake_reset();
   fake_board_kmt_import();
   fake.surf.SampleCount = 4;
   {
      const struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_NT_HANDLE,
         .nt_handle = FAKE_NT_HANDLE,
      };

      CHECK(!pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                            WDDM_SHARED_PRIV_VK_IMPORT, NULL));
      CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
   }

   /* 29d. 非线性：拒，原因带 Modifier 与取值 */
   fake_reset();
   fake_board_kmt_import();
   fake.surf.Modifier = RKG_SURF_MOD_AFBC;
   {
      const struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_NT_HANDLE,
         .nt_handle = FAKE_NT_HANDLE,
      };

      CHECK(!pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                            WDDM_SHARED_PRIV_VK_IMPORT, NULL));
      CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
   }

   /* 29e. 行距不是 256 的倍数：拒，原因带 Pitch */
   fake_reset();
   fake_board_kmt_import();
   fake.surf.Pitch = 320;
   {
      const struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_NT_HANDLE,
         .nt_handle = FAKE_NT_HANDLE,
      };

      CHECK(!pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                            WDDM_SHARED_PRIV_VK_IMPORT, NULL));
      CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
   }

   /* 30. Pitch 不是 256 的倍数（320）带合格描述块：放行（头部字段不核） */
   fake_reset();
   fake_board_kmt_import();
   {
      struct pan_wddm_shared_desc desc = {
         .magic = PAN_WDDM_SHARED_DESC_MAGIC,
         .version = PAN_WDDM_SHARED_DESC_VERSION,
         .size = sizeof(struct pan_wddm_shared_desc),
         .flags = 0,
         .heap_byte_size = 262144,
         .heap_alignment = 65536,
         .heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0,
         .heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE,
         .heap_flags = PAN_WDDM_SHARED_HEAP_FLAGS_KNOWN,
      };
      const struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_NT_HANDLE,
         .nt_handle = FAKE_NT_HANDLE,
      };
      struct pan_wddm_shared_import import;

      fake.surf.Pitch = 320;   /* 不是 256 的倍数：NT 导入档拒 */
      fake_pack_desc(&desc);
      bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                          WDDM_SHARED_PRIV_VK_IMPORT, &import);
      CHECK(bo != NULL);
      CHECK(import.head_valid);
      CHECK(import.surf.pitch == 320);
      pan_kmod_bo_put(bo);
      CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
   }

   /* 31. 运行时私有数据的比对（覆盖第 15 项）：D3D12 自建的提交缓冲（样本库的
    *      buffer：头部 56 字节全 0、描述块不带 VK_EXPORT、运行时私有数据 280 字节）
    *      按 NT 句柄导入成功之后，打包与运行时交回的原文逐双字比，第一次可比的比对
    *      定下本进程的结论。版本一律注入，组末恢复按文件读并清掉结论 */
   {
      static const struct pan_wddm_rt_version same_family = {
         .found = true, .ms = 0x000A0000u, .ls = 0x65F424F2u,
         .path = "C:\\Windows\\System32\\D3D12Core.dll",
      };
      static const struct pan_wddm_rt_version verified = {
         .found = true, .ms = 0x000A0000u, .ls = 0x65F424F1u,
         .path = "C:\\Windows\\System32\\D3D12Core.dll",
      };
      static const struct pan_wddm_rt_version other_build = {
         .found = true, .ms = 0x000A0000u, .ls = 0x66580001u,
         .path = "C:\\Windows\\System32\\D3D12Core.dll",
      };
      const struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_NT_HANDLE,
         .nt_handle = FAKE_NT_HANDLE,
      };
      const struct pan_wddm_rt_sample *s = NULL;
      struct pan_wddm_shared_desc desc;
      struct pan_wddm_rt_family_note note;
      uint32_t rt[PAN_WDDM_RT_PRIV_DWORDS];
      const uint32_t width = 0xB0u + PAN_WDDM_RT_RES_OFF_WIDTH;

      for (size_t i = 0; i < PAN_WDDM_RT_SAMPLE_COUNT; i++) {
         if (strcmp(pan_wddm_rt_samples[i].object, "buffer") == 0) {
            s = &pan_wddm_rt_samples[i];
            break;
         }
      }
      CHECK(s != NULL);
      if (s != NULL) {
         s->desc(&desc);

         /* a. 同族版本，原文与样本相同：导入照常，结论 EQUAL、比了 39 个 */
         pan_wddm_rt_version_set_for_test(PAN_WDDM_RT_VERSION_SYSTEM, &same_family);
         pan_wddm_rt_family_reset_for_test();
         fake_d3d12_created(&desc, s->dwords, PAN_WDDM_RT_PRIV_BYTES);
         bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                             WDDM_SHARED_PRIV_VK_IMPORT, NULL);
         CHECK(bo != NULL);
         CHECK(fake.open_calls == 1 && fake.open_rt_size == PAN_WDDM_RT_PRIV_BYTES);
         note = pan_wddm_rt_family_get();
         CHECK(note.verdict == PAN_WDDM_RT_FAMILY_EQUAL);
         CHECK(note.compared == 39);
         CHECK(note.ms == same_family.ms && note.ls == same_family.ls);
         CHECK(strcmp(note.object, "buffer") == 0);
         if (bo)
            pan_kmod_bo_put(bo);
         CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
         CHECK(fake.destroy_count == 0);

         /* b. 改一个要比的双字（资源块 Width）：结论 DIFFERENT，偏移与两边的值对 */
         memcpy(rt, s->dwords, sizeof(rt));
         rt[width / 4u] += 1u;
         pan_wddm_rt_family_reset_for_test();
         fake_d3d12_created(&desc, rt, sizeof(rt));
         bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                             WDDM_SHARED_PRIV_VK_IMPORT, NULL);
         CHECK(bo != NULL);
         note = pan_wddm_rt_family_get();
         CHECK(note.verdict == PAN_WDDM_RT_FAMILY_DIFFERENT);
         CHECK(note.bad_off == width && note.mine == s->dwords[width / 4u] &&
               note.theirs == s->dwords[width / 4u] + 1u);
         if (bo)
            pan_kmod_bo_put(bo);
         CHECK(fake.destroy_calls == 1);

         /* c. 描述块带 VK_EXPORT（Vulkan 导出的，不是 D3D12 自建）、运行时私有
          *    数据 104 字节：不比，仍为 PENDING */
         pan_wddm_rt_family_reset_for_test();
         {
            struct pan_wddm_shared_desc vk = desc;

            vk.flags |= PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
            fake_d3d12_created(&vk, s->dwords, PAN_WDDM_RT_PRIV_BYTES);
            bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                                WDDM_SHARED_PRIV_VK_IMPORT, NULL);
            CHECK(bo != NULL);
            CHECK(pan_wddm_rt_family_get().verdict == PAN_WDDM_RT_FAMILY_PENDING);
            if (bo)
               pan_kmod_bo_put(bo);
         }
         fake_d3d12_created(&desc, s->dwords, 104);
         bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                             WDDM_SHARED_PRIV_VK_IMPORT, NULL);
         CHECK(bo != NULL);
         CHECK(fake.open_rt_size == 104);
         CHECK(pan_wddm_rt_family_get().verdict == PAN_WDDM_RT_FAMILY_PENDING);
         if (bo)
            pan_kmod_bo_put(bo);

         /* d. 已有结论（EQUAL）时再导入一份不同的：结论不变（先到先得） */
         fake_d3d12_created(&desc, s->dwords, PAN_WDDM_RT_PRIV_BYTES);
         bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                             WDDM_SHARED_PRIV_VK_IMPORT, NULL);
         CHECK(bo != NULL);
         if (bo)
            pan_kmod_bo_put(bo);
         CHECK(pan_wddm_rt_family_get().verdict == PAN_WDDM_RT_FAMILY_EQUAL);
         fake_d3d12_created(&desc, rt, sizeof(rt));
         bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                             WDDM_SHARED_PRIV_VK_IMPORT, NULL);
         CHECK(bo != NULL);
         if (bo)
            pan_kmod_bo_put(bo);
         note = pan_wddm_rt_family_get();
         CHECK(note.verdict == PAN_WDDM_RT_FAMILY_EQUAL && note.bad_off == 0);

         /* e. 核实版本：照样比对、记 EQUAL（活数据上的正对照） */
         pan_wddm_rt_version_set_for_test(PAN_WDDM_RT_VERSION_SYSTEM, &verified);
         pan_wddm_rt_family_reset_for_test();
         fake_d3d12_created(&desc, s->dwords, PAN_WDDM_RT_PRIV_BYTES);
         bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                             WDDM_SHARED_PRIV_VK_IMPORT, NULL);
         CHECK(bo != NULL);
         note = pan_wddm_rt_family_get();
         CHECK(note.verdict == PAN_WDDM_RT_FAMILY_EQUAL && note.compared == 39);
         CHECK(note.ls == verified.ls);
         if (bo)
            pan_kmod_bo_put(bo);

         /* f. 不同族版本（10.0.26200.1）：不记结论 */
         pan_wddm_rt_version_set_for_test(PAN_WDDM_RT_VERSION_SYSTEM,
                                          &other_build);
         pan_wddm_rt_family_reset_for_test();
         fake_d3d12_created(&desc, s->dwords, PAN_WDDM_RT_PRIV_BYTES);
         bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                             WDDM_SHARED_PRIV_VK_IMPORT, NULL);
         CHECK(bo != NULL);
         CHECK(pan_wddm_rt_family_get().verdict == PAN_WDDM_RT_FAMILY_PENDING);
         if (bo)
            pan_kmod_bo_put(bo);
         CHECK(fake.destroy_calls == 1);
      }
      pan_wddm_rt_version_set_for_test(PAN_WDDM_RT_VERSION_SYSTEM, NULL);
      pan_wddm_rt_family_reset_for_test();
   }

   pan_kmod_dev_destroy(dev);

   printf("pan_wddm_kmod_share_open_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
