/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 共享堆与资源的创建一侧（d3d12_shared.c）的单测（meson test，套件 d3d12，名称
 * 按被测模块的文档号；框架约定见模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 入口经 d3d12_ddi_area_memory 装进设备核心表之后调用，与运行时走同一条路：设备
 * 用假后端与假运行时的核心层分配回调建出，pfnAllocateCb 的入参被记录一份，用例
 * 按记录核对资源级私有数据。被测与模块文档
 * docs/d3d12/sharing/shared-resources/design.md 的创建一侧逐条对应：
 *
 *   1. 只建堆与提交缓冲：资源级私有数据长度 56 + 144 字节，头部全 0，描述块的堆
 *      字段与资源字段等于描述；开发板实测的共享堆描述原样输入
 *      （ByteSize=262144、Alignment=65536、MemoryPool=0、CPUPageProperty=0、
 *      Flags=0x26；资源 ResourceType=1 Width=262144 Flags=0x90 Layout=1）。
 *   2. 提交纹理的 0x51 一条：256×256 R8G8B8A8 的 RT 先按普通掩码查询，交回 AFBC
 *      时再按 DISPLAYABLE_AFBC 查询一次；头部有效（行距 Wb×64=1024、修饰符
 *      0x51）、描述块置跨 API 位、建图像走显式修饰符路线。
 *   3. 256×256 R8G8B8A8 的 UAV：PanVK 交回 u-interleaved 与"布局逐项相同"时头部
 *      全 0、跨 API 位置上；描述块记 WSI 行距 1024（16x16 交错块的内部行距
 *      16384 除以 16），把记下的行距传回共用布局函数得到与创建侧逐字段相同的布局；
 *      "布局不同"时跨 API 位为 0 并写一行第一处不同；后端交回真实内部行距 16384
 *      时建成核对通过（16384 / 16 = 1024）。
 *   4. 7 级 mip 的线性纹理：头部有效且 MipLevels=7，跨 API 位置上；建成后的
 *      核对按整幅口径通过（层距里含全部 mip，计划的合计与它同一求法）。
 *   5. 深度模板纹理（开发板 -share 的深度纹理形状）按同一组建图参数重建：运行时
 *      的堆与驱动自建的堆建出的深度纹理掩码与参数相同，前者只多一次查询；描述块
 *      记布局类别 4 与查询交回的修饰符、平面数、整幅大小，与脚本的字节逐字节
 *      相同。四种格式、4 采样、无类型格式、一维与两个未定取值各有用例。
 *   6. 建成后的核对不符（假后端交回的行距、AFBC 类别或整幅大小与计划不同）：
 *      资源与堆不拆——堆对象的共享记录标成不可按布局打开（d3d12_heap_shared
 *      返回空），资源照建，原因行写出计划值与实际值、同一原因只写一次；开发板
 *      实测的一例按探针参数原样输入。
 *   7. 交换链缓冲：前 56 字节与可显示计划的 RKG_SURF_PRIV 逐字节相同，之后接
 *      描述块；描述块的堆与资源字段取开发板实测的交换链描述（堆 Flags=0x36、
 *      ByteSize=327680，资源 256×256 格式 28、Flags=0x11、Layout=1）。
 *   8. 不算计划的调用：放置资源（堆描述为空）、驱动自建的堆（运行时堆资源句柄
 *      为空）与内嵌堆的资源级私有数据为 0 字节。
 *   9. 分配级的 RKG_ALLOC_PRIV2、私有标志与分配大小不因共享描述改变：每次建出
 *      的分配逐字段核对。
 *  10. 一条建得成的提交纹理（64×64 线性）：显式修饰符路线、建成后的核对通过、
 *      拆资源与拆堆的分配计数配平。
 *  11. 计划算不出（布局函数不认修饰符、图像查询失败）：描述块只写堆一段、不置
 *      HAS_RESOURCE，资源照建、建图像走普通掩码；多层（6 层）与单层单 mip 的
 *      256×256 按整幅口径核对通过。
 *  12. 打开只建堆（开发板实测的共享堆）：memory_open 收到 RKG_ALLOC_PRIV2.Size
 *      与 no_mmap，整块 VkBuffer 一次；打开的堆不映射、销毁只放内存对象。
 *  13. 打开提交缓冲：缓冲在偏移 0、地址等于堆地址、宽度取描述块。
 *  14. 打开的拒绝：每条原因只写第一次、返回 E_OUTOFMEMORY、失败无残留。
 *  15. 打开深度模板：创建方的类别 4 描述块按同一组建图参数重建（路线名
 *      D3D12 rebuild），四种格式、多重采样与无类型格式各打开一次；建成后的
 *      修饰符与整幅大小各与描述块不等一次时拒绝、图像已拆；带资源而类别不是 4 的
 *      深度模板描述块（不是本驱动写的）按形状拒绝。
 *  16. 纹理按计划里的布局路线建图像；只有头部的来源要求 shared_layout_match，
 *      不符时写原因拒绝。打开 Vulkan 导出的分配时写一次本进程 D3D12Core.dll 的
 *      路径与版本（在表内、不在表内、没有装载三种）；运行时只按堆打开、没交资源
 *      私有内存时写一次形态不符的原因行，打开仍然成功。
 *  17. 跨适配器堆（资源级私有数据 0 字节，分配私有数据是内核驱动的
 *      RKG_STD_ALLOC_PRIV，开发板实测 65536 字节、GDI 子类型 7）：打开成 CPU 可见
 *      的线性缓冲堆；放置的面包屑缓冲有地址、立即写入的查找表命中；可映射；带
 *      资源私有内存时建覆盖整个堆的缓冲；标准分配私有数据改坏时写字段拒绝。
 *  18. 行主序描述的五行（开发板实测的 16×16 与 100×50、17×3 R8、256×256 BC1、
 *      带 pRowMajorLayout {256,4096} 的 16×16）：计划、建图与建成后核对取同一个
 *      函数交出的行距与片距，核对通过、描述块可打开；开发板上放在缓冲堆里的那一
 *      例不再写"计划行距为 0"的行，也不把缓冲的记录标成不可打开。
 *
 * 输入说明：堆与资源描述按开发板上实际收到的值原样输入（开发板实测，见第 1 与
 * 第 7 条）；其余边界值自行设想。布局的期望值由两个前端共用的
 * pan_wddm_shared_layout 按同一组属性算出，不手工推演。
 * 文档：D12-SHR-RES
 */

#include "d3d12_adapter.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_displayable.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_heap.h"
#include "d3d12_heap_rules.h"
#include "d3d12_layout_rules.h"
#include "d3d12_log.h"
#include "d3d12_present_rules.h"
#include "d3d12_resource.h"
#include "d3d12_shared.h"
#include "d3d12_shared_rules.h"
#include "d3d12_video_res.h"

#include "../lib/pan_format.h"
#include "../lib/pan_wddm_shared_layout.h"
#include "../lib/kmod/pan_wddm_rt_version.h"

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                     \
   } while (0)

/* ---- 日志收集器 ------------------------------------------------------------ */

static char sink_buf[128 * 1024];
static size_t sink_len;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
}

static void
sink_reset(void)
{
   sink_len = 0;
   sink_buf[0] = '\0';
   d3d12_log_reset_for_test();
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int n = 0;

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += strlen(sub);
   }
   return n;
}

/* buffer 的前 size 个字节是不是全 0。打开方的拒绝之后用它核对运行时给的堆私有
 * 内存已被入口清成零值（之后的拆除调用不拿未初始化的字段去拆）。 */
static int
memory_all_zero(const void *data, size_t size)
{
   const unsigned char *bytes = (const unsigned char *)data;
   size_t i;

   for (i = 0; i < size; i++) {
      if (bytes[i] != 0)
         return 0;
   }
   return 1;
}

/* ---- 设备与表 -------------------------------------------------------------- */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static struct d3d12_ddi_tables tables;

static UINT baseline_allocations;

/* 运行时给的堆与资源私有内存。堆对象多了一份共享值，资源对象带布局计划，两者都
 * 给足并核对够用。 */
static uint64_t heap_mem[96];
static uint64_t resource_mem[96];

static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = &dev_mem;
   return hDevice;
}

static void
create_device(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter;
   struct d3d12_device_live_counts live;

   d3d12_fake_rt_init(&rt);
   d3d12_fake_backend_install();
   d3d12_log_set_sink(sink_collect, NULL);

   memset(&dev_mem, 0, sizeof(dev_mem));
   memset(&hAdapter, 0, sizeof(hAdapter));
   hAdapter.pDrvPrivate = (void *)0x55667788;

   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = &rt;
   /* 开发板实测的 Interface 与 Version（模块文档 loading/device/）。 */
   args.Interface = 0x000C0050;
   args.Version = 0x006E0000;
   args.pKTCallbacks = &rt.kt_cbs;
   args.hDrvDevice.pDrvPrivate = &dev_mem;
   args.p12UMCallbacks_0062 = &rt.um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   if (FAILED(d3d12_device_create(hAdapter, &args))) {
      fprintf(stderr, "FAIL: cannot create the test device\n");
      fails++;
   }
   d3d12_device_live_objects(&dev_mem, &live);
   baseline_allocations = live.allocations;
}

static void
destroy_device(void)
{
   D3D12DDI_HDEVICE hDevice = make_device();

   d3d12_device_destroy(hDevice);
}

static void
setup_table(void)
{
   struct d3d12_ddi_tables table_list;

   memset(&core_table, 0, sizeof(core_table));
   memset(&table_list, 0, sizeof(table_list));
   table_list.device_core = &core_table;
   d3d12_ddi_area_memory(&table_list);
   tables = table_list;
}

/* ---- pfnAllocateCb 的记录包装 -------------------------------------------- */

/* 假运行时在成功路径上改写入参里的几项，用例要核对的是驱动交下的原值，因此在调
 * 假运行时之前把入参抄一份。资源级私有数据 200 字节，缓冲开 256。 */
#define REC_PRIVATE_MAX 256

struct recorded_allocate {
   int called;
   HANDLE resource;
   UINT private_size;
   unsigned char private_data[REC_PRIVATE_MAX];
   UINT num_allocations;
   UINT info_private_size;
   D3D12DDI_ALLOCATION_INFO_0022 info;
   unsigned char info_private_data[REC_PRIVATE_MAX];
};

static struct recorded_allocate rec_alloc;
static PFND3D12DDI_ALLOCATE_CB_0022 real_allocate_cb;

static HRESULT APIENTRY CALLBACK
record_allocate_cb(D3D12DDI_HRTDEVICE hRTDevice, D3D12DDICB_ALLOCATE_0022 *args)
{
   memset(&rec_alloc, 0, sizeof(rec_alloc));
   rec_alloc.called = 1;
   if (args != NULL) {
      rec_alloc.resource = args->hResource;
      rec_alloc.private_size = args->PrivateDriverDataSize;
      if (args->pPrivateDriverData != NULL &&
          rec_alloc.private_size <= sizeof(rec_alloc.private_data))
         memcpy(rec_alloc.private_data, args->pPrivateDriverData,
                rec_alloc.private_size);
      rec_alloc.num_allocations = args->NumAllocations;
      if (args->NumAllocations > 0 && args->pAllocationInfo != NULL) {
         rec_alloc.info = args->pAllocationInfo[0];
         rec_alloc.info.pPrivateDriverData = NULL;
         rec_alloc.info_private_size =
            args->pAllocationInfo[0].PrivateDriverDataSize;
         if (args->pAllocationInfo[0].pPrivateDriverData != NULL &&
             rec_alloc.info_private_size <=
                sizeof(rec_alloc.info_private_data))
            memcpy(rec_alloc.info_private_data,
                   args->pAllocationInfo[0].pPrivateDriverData,
                   rec_alloc.info_private_size);
      }
   }
   return real_allocate_cb(hRTDevice, args);
}

static void
install_allocate_recorder(void)
{
   real_allocate_cb = dev_mem.um_callbacks.pfnAllocateCb;
   dev_mem.um_callbacks.pfnAllocateCb = record_allocate_cb;
}

/* ---- 描述与调用辅助 -------------------------------------------------------- */

#define TEST_RT_RESOURCE 0x40000741u
#define TEST_HALLOCATION 0x40000740u
#define TEST_QAI(payload, flags)                                              \
   ((1ull << 40) | ((unsigned long long)(payload) << 32) |                     \
    (unsigned long long)(flags))
#define TEST_QAI_AFBC_ALLOWED TEST_QAI(168u, 0xFu)

static const D3D12DDI_CLEAR_VALUES board_clear_values = {
   .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
   .Color = { 1.0f, 2.0f, 3.0f, 4.0f },
};

/* 开发板实测的共享堆与缓冲描述（事实第 1 条的 args 行）：堆
 * "ByteSize=262144 Alignment=65536 MemoryPool=0 CPUPageProperty=0 Flags=0x26"，
 * 资源 "ResourceType=1 Width=262144 Flags=0x90 Layout=1"。 */
static void
board_shared_heap_desc(D3D12DDIARG_CREATEHEAP_0001 *desc)
{
   memset(desc, 0, sizeof(*desc));
   desc->ByteSize = 262144;
   desc->Alignment = 65536;
   desc->MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   desc->CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   desc->Flags = (D3D12DDI_HEAP_FLAGS)0x26;
   desc->CreationNodeMask = 1;
   desc->VisibleNodeMask = 1;
}

static void
board_shared_buffer_desc(D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   memset(desc, 0, sizeof(*desc));
   desc->ResourceType = D3D12DDI_RT_BUFFER;
   desc->Width = 262144;
   desc->Height = 1;
   desc->DepthOrArraySize = 1;
   desc->MipLevels = 1;
   desc->Format = DXGI_FORMAT_UNKNOWN;
   desc->SampleDesc.Count = 1;
   desc->Layout = D3D12DDI_TL_ROW_MAJOR;
   desc->Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x90;
}

/* 提交纹理的堆与资源描述：尺寸、格式、mip 与标志取调用方的，其余取开发板同一
 * 形状（对齐 65536、L0、CPU 不可访问）。 */
static D3D12DDIARG_CREATEHEAP_0001
texture_heap(uint64_t size, unsigned flags)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ByteSize = size;
   desc.Alignment = 65536;
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   desc.Flags = (D3D12DDI_HEAP_FLAGS)flags;
   desc.CreationNodeMask = 1;
   desc.VisibleNodeMask = 1;
   return desc;
}

static D3D12DDIARG_CREATERESOURCE_0109
texture_desc(unsigned width, unsigned height, unsigned format, unsigned mips,
             DXGI_FORMAT dxgi, unsigned flags)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = width;
   desc.Height = height;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = (UINT16)mips;
   desc.Format = dxgi;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)flags;
   return desc;
}

/* 开发板实测的交换链缓冲描述（模块文档 present/displayable/）：
 * 堆 "Flags=0x36 ByteSize=327680"，资源 "ResourceType=3 256×256 Format=28
 * Flags=0x11 Layout=1"，Flags 含 PRIMARY（0x10）。 */
static void
board_swapchain_desc(D3D12DDIARG_CREATEHEAP_0001 *heap,
                     D3D12DDIARG_CREATERESOURCE_0109 *res)
{
   memset(heap, 0, sizeof(*heap));
   heap->ByteSize = 327680;
   heap->Alignment = 65536;
   heap->MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   heap->CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap->Flags = (D3D12DDI_HEAP_FLAGS)0x36;
   heap->CreationNodeMask = 1;
   heap->VisibleNodeMask = 1;

   memset(res, 0, sizeof(*res));
   res->ResourceType = D3D12DDI_RT_TEXTURE2D;
   res->Width = 256;
   res->Height = 256;
   res->DepthOrArraySize = 1;
   res->MipLevels = 1;
   res->Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   res->SampleDesc.Count = 1;
   res->Layout = D3D12DDI_TL_ROW_MAJOR;
   res->Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x11;
}

static void
prepare_records(void)
{
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_core_alloc_hr(&rt, S_OK);
   d3d12_fake_rt_set_core_deallocate_hr(&rt, S_OK);
   d3d12_fake_backend_fail_memory_import(S_OK);
   d3d12_fake_backend_fail_image_create(S_OK);
   d3d12_displayable_set_test_afbc_qai(true, TEST_QAI_AFBC_ALLOWED);
   memset(&rec_alloc, 0, sizeof(rec_alloc));
   sink_reset();
}

static void
prepare(void)
{
   prepare_records();
   memset(heap_mem, 0, sizeof(heap_mem));
   memset(resource_mem, 0, sizeof(resource_mem));
}

static HRESULT
create_heap_and_resource(const D3D12DDIARG_CREATEHEAP_0001 *heap_desc,
                         D3D12DDI_HRTRESOURCE hRTResource,
                         const D3D12DDIARG_CREATERESOURCE_0109 *resource_desc,
                         void *heap_private, void *resource_private)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_private;
   hRTHeap.handle = hRTResource.handle;
   hResource.pDrvPrivate = resource_private;

   return core_table.pfnCreateHeapAndResource(
      make_device(), heap_desc, hHeap, hRTHeap, resource_desc,
      &board_clear_values, session, hResource);
}

static void
destroy_heap_and_resource(void *heap_private, void *resource_private)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_private;
   hResource.pDrvPrivate = resource_private;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 一条分配的核心层私有数据按建堆入口的口径核对：魔数、版本 2、Size 是取整后的
 * 大小、Alignment 0、保留字段 0；私有标志由调用方给。 */
static void
check_priv2(unsigned expected_flags, uint64_t expected_size)
{
   RKG_ALLOC_PRIV2 priv;

   CHECK(rec_alloc.info_private_size == (UINT)sizeof(RKG_ALLOC_PRIV2));
   if (rec_alloc.info_private_size != sizeof(RKG_ALLOC_PRIV2))
      return;
   memcpy(&priv, rec_alloc.info_private_data, sizeof(priv));
   CHECK(priv.Base.Magic == RKG_ALLOC_PRIV_MAGIC);
   CHECK(priv.Base.Version == RKG_ALLOC_PRIV_VERSION_2);
   CHECK(priv.Base.Flags == (uint16_t)expected_flags);
   CHECK(priv.Base.BoFlags == 0);
   CHECK(priv.Base.ExclusiveVmSeq == 0);
   CHECK(priv.Base.Label == 0);
   CHECK(priv.Size == expected_size);
   CHECK(priv.Alignment == 0);
   CHECK(priv.Reserved == 0);
}

/* 记录里的资源级私有数据：头部 56 字节与描述块 144 字节。 */
static const struct pan_wddm_shared_head *
recorded_head(void)
{
   return (const struct pan_wddm_shared_head *)rec_alloc.private_data;
}

static const struct pan_wddm_shared_desc *
recorded_desc(void)
{
   return (const struct pan_wddm_shared_desc *)(rec_alloc.private_data +
                                                PAN_WDDM_SHARED_HEAD_BYTES);
}

/* 描述块过打开方的逐字段核对（与另一个进程打开时同一份规则）。 */
static void
check_desc_valid(uint64_t alloc_size)
{
   const char *field = NULL;
   const char *reason = NULL;
   uint64_t value = 0;
   int ok = pan_wddm_shared_desc_check(recorded_desc(),
                                       sizeof(struct pan_wddm_shared_desc),
                                       alloc_size, &field, &value, &reason);

   if (!ok)
      fprintf(stderr, "desc check: %s=%llu (%s)\n",
              field != NULL ? field : "(null)", (unsigned long long)value,
              reason != NULL ? reason : "(null)");
   CHECK(ok == 1);
}

/* 分配计数回到建设备时的值。 */
static void
check_allocations(void)
{
   struct d3d12_device_live_counts live;

   d3d12_device_live_objects(&dev_mem, &live);
   CHECK(live.allocations == baseline_allocations);
}

/* 一次 `image:*` 调用里名为 name 的第 nth 条记录；没有时回 NULL。 */
static const struct d3d12_fake_backend_image_call *
image_call(const char *name, unsigned nth)
{
   int i;

   for (i = 0; i < d3d12_fake_backend_image_call_count(); i++) {
      const struct d3d12_fake_backend_image_call *rec =
         d3d12_fake_backend_image_call(i);

      if (rec != NULL && strcmp(rec->name, name) == 0) {
         if (nth == 0)
            return rec;
         nth--;
      }
   }
   return NULL;
}

static unsigned
image_call_count(const char *name)
{
   int i;
   unsigned n = 0;

   for (i = 0; i < d3d12_fake_backend_image_call_count(); i++) {
      const struct d3d12_fake_backend_image_call *rec =
         d3d12_fake_backend_image_call(i);

      if (rec != NULL && strcmp(rec->name, name) == 0)
         n++;
   }
   return n;
}

/* 一次建纹理里有没有任何一次查询或建立用显式修饰符掩码（0x40）。不能用的形状
 * 既不查也不建这一条路线；能用的形状建图像按它建。 */
static int
image_calls_use_explicit_mask(void)
{
   int i;

   for (i = 0; i < d3d12_fake_backend_image_call_count(); i++) {
      const struct d3d12_fake_backend_image_call *rec =
         d3d12_fake_backend_image_call(i);

      if (rec != NULL &&
          rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER)
         return 1;
   }
   return 0;
}

/* ---- 用例 ------------------------------------------------------------------ */

/* 1. 只建堆：开发板实测的共享堆描述原样输入。 */
static void
case_plan_heap_only(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   prepare();
   board_shared_heap_desc(&heap_desc);
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, NULL, heap_mem, NULL);
   CHECK(hr == S_OK);
   CHECK(rec_alloc.called == 1);
   CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   CHECK(rec_alloc.resource == (HANDLE)TEST_RT_RESOURCE);
   CHECK(rec_alloc.num_allocations == 1);

   CHECK(recorded_head()->magic == 0u);
   CHECK(recorded_head()->modifier == 0u);

   CHECK(recorded_desc()->magic == PAN_WDDM_SHARED_DESC_MAGIC);
   CHECK(recorded_desc()->version == PAN_WDDM_SHARED_DESC_VERSION);
   CHECK(recorded_desc()->size == sizeof(struct pan_wddm_shared_desc));
   CHECK(recorded_desc()->flags == 0u);
   CHECK(recorded_desc()->heap_byte_size == 262144u);
   CHECK(recorded_desc()->heap_alignment == 65536u);
   CHECK(recorded_desc()->heap_memory_pool == PAN_WDDM_SHARED_MEMORY_POOL_L0);
   CHECK(recorded_desc()->heap_cpu_page_property ==
         PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE);
   CHECK(recorded_desc()->heap_flags == 0x26u);

   check_priv2(RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE, 262144u);

   destroy_heap_and_resource(heap_mem, NULL);
   check_allocations();
}

/* 2. 提交缓冲：开发板实测的 262144 字节缓冲。 */
static void
case_plan_buffer(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 res_desc;
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   prepare();
   board_shared_heap_desc(&heap_desc);
   board_shared_buffer_desc(&res_desc);
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   CHECK(recorded_head()->magic == 0u);
   CHECK(recorded_desc()->flags == PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE);
   CHECK(recorded_desc()->resource_type == PAN_WDDM_SHARED_RT_BUFFER);
   CHECK(recorded_desc()->width == 262144u);
   CHECK(recorded_desc()->buffer_byte_size == 262144u);
   CHECK(recorded_desc()->version == PAN_WDDM_SHARED_DESC_VERSION);
   /* 缓冲的绑定位：四个槽位加资源标志换出的 SHADER_RESOURCE（0x8）与
    * UNORDERED_ACCESS（0x100），一位不差。 */
   CHECK(recorded_desc()->bind_flags == 0x11Fu);
   CHECK(recorded_desc()->height == 1u);
   CHECK(recorded_desc()->depth_or_array_size == 1u);
   CHECK(recorded_desc()->mip_levels == 1u);
   CHECK(recorded_desc()->sample_count == 1u);
   CHECK(recorded_desc()->layout == PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR);
   CHECK(recorded_desc()->resource_flags == 0x90u);
   CHECK(recorded_desc()->heap_byte_size == 262144u);
   CHECK(recorded_desc()->heap_flags == 0x26u);
   check_desc_valid(262144u);
   check_priv2(RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE, 262144u);

   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();
}

/* 3a. 8 字节像素的 AFBC 0x51：64×64 R16G16B16A16_FLOAT。描述块的行距取与 PanVK
 *     导出同一个函数（pan_wddm_shared_wsi_row_pitch），按超级块列数 × 16 × 每像素
 *     字节数是 4 × 16 × 8 = 512（脚本算出："W=64 bpp=8: panvk=512"），不是超级块
 *     列数 × 64 的 256。 */
static void
case_plan_texture_afbc_8byte_pitch(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0x2);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(64, 64, 0, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, 0x10);
   struct pan_image_layout layout;
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   memset(&layout, 0, sizeof(layout));
   CHECK(pan_wddm_shared_layout(10, PIPE_FORMAT_R16G16B16A16_FLOAT,
                                MALI_TEXTURE_DIMENSION_2D, 64, 64, 1, 1,
                                PAN_WDDM_SHARED_MOD_AFBC_0X51, 0, &layout));

   prepare();
   d3d12_fake_backend_set_image_query_result(layout.data_size_B, 4096,
                                             D3D12_IMAGE_LAYOUT_AFBC, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_AFBC_0X51,
                                             true);
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK((recorded_desc()->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) != 0);
   CHECK(recorded_desc()->modifier == PAN_WDDM_SHARED_MOD_AFBC_0X51);
   CHECK(recorded_desc()->layout_class == PAN_WDDM_SHARED_LAYOUT_AFBC);
   CHECK(recorded_desc()->row_pitch == 512u);
   CHECK(recorded_desc()->row_pitch ==
         pan_wddm_shared_wsi_row_pitch(10, PIPE_FORMAT_R16G16B16A16_FLOAT,
                                       PAN_WDDM_SHARED_MOD_AFBC_0X51, &layout,
                                       0));
   /* 内核只按 AFBC 建七种 32 位像素格式：头部全 0，由描述块承担。 */
   CHECK(recorded_head()->magic == 0u);
   check_desc_valid(65536u);
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();
}

/* 3. 提交纹理的 0x51 一条：PanVK 按普通掩码交回 AFBC 的 256×256 R8G8B8A8 RT。 */
static void
case_plan_texture_afbc_0x51(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(327680, 0x20);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(256, 256, 0x51, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x1);
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   prepare();
   d3d12_fake_backend_set_image_query_result(266240, 4096,
                                             D3D12_IMAGE_LAYOUT_AFBC, 1);
   d3d12_fake_backend_set_image_query_layout(
      PAN_WDDM_SHARED_MOD_AFBC_0X51, true);
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   /* 计划选了 0x51 而建出的不是 AFBC（假后端交回的子资源没有 AFBC 头部）：
    * 建成后核对不符不挡资源创建——资源照建，堆对象的共享记录标成不可按布局
    * 打开，已交下的私有数据仍可核。 */
   CHECK(hr == S_OK);
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) == NULL);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));

   CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   /* 头部：线性或 AFBC 0x51 的二维、单 mip、单层表面。 */
   CHECK(recorded_head()->magic == PAN_WDDM_SHARED_HEAD_MAGIC);
   CHECK(recorded_head()->version == PAN_WDDM_SHARED_HEAD_VERSION);
   CHECK(recorded_head()->width == 256u);
   CHECK(recorded_head()->height == 256u);
   CHECK(recorded_head()->pitch == 1024u); /* Wb × 64 = 16 × 64 */
   CHECK(recorded_head()->format == DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(recorded_head()->bind_flags == PAN_WDDM_SHARED_BIND_RENDER_TARGET);
   CHECK(recorded_head()->misc_flags == PAN_WDDM_SHARED_MISC_SHARED);
   CHECK(recorded_head()->mip_levels == 1u);
   CHECK(recorded_head()->array_size == 1u);
   CHECK(recorded_head()->sample_count == 1u);
   CHECK(recorded_head()->modifier == PAN_WDDM_SHARED_MOD_AFBC_0X51);

   CHECK(recorded_desc()->flags ==
         (PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
          PAN_WDDM_SHARED_DESC_F_HEAD_VALID |
          PAN_WDDM_SHARED_DESC_F_CROSS_API));
   CHECK(recorded_desc()->modifier == PAN_WDDM_SHARED_MOD_AFBC_0X51);
   CHECK(recorded_desc()->layout_class == PAN_WDDM_SHARED_LAYOUT_AFBC);
   CHECK(recorded_desc()->row_pitch == 1024u);
   CHECK(recorded_desc()->image_size == 266240u);
   CHECK(recorded_desc()->plane_count == 1u);
   CHECK(recorded_desc()->heap_byte_size == 327680u);
   CHECK(recorded_desc()->resource_flags == 0x1u);
   check_desc_valid(327680u);

   /* 两次计划查询（普通掩码与可显示 AFBC），一次建立查询；建立走显式修饰符。 */
   CHECK(image_call_count("image:query") == 3u);
   CHECK(image_call("image:query", 1)->layout_mask ==
         D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC);
   CHECK(image_call("image:create", 0) != NULL);
   CHECK(image_call("image:create", 0)->layout_mask ==
         D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER);
   CHECK(image_call("image:create", 0)->modifier ==
         PAN_WDDM_SHARED_MOD_AFBC_0X51);
   /* 核对不符不拆图像：资源与堆都留在。 */
   CHECK(image_call("image:destroy", 0) == NULL);

   check_priv2(RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE, 327680u);
   CHECK(sink_contains("AFBC header size"));
   CHECK(sink_contains("marked not openable"));
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();
}

/* 4. u-interleaved 的 UAV：布局与共用函数逐项相同，跨 API 位置上；描述块记 WSI
 *    行距。 */
static void
case_plan_texture_u_interleaved(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(262144, 0x2);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(256, 256, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x80);
   struct pan_image_layout layout;
   struct pan_image_layout imported = { 0 };
   uint64_t internal_pitch;
   uint64_t expected_pitch;
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   prepare();
   d3d12_fake_backend_set_image_query_result(
      262144, 4096, D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 1);
   d3d12_fake_backend_set_image_query_layout(
      PAN_WDDM_SHARED_MOD_U_INTERLEAVED, true);
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   CHECK(pan_wddm_shared_layout(
            10, PIPE_FORMAT_R8G8B8A8_UNORM, MALI_TEXTURE_DIMENSION_2D, 256, 256,
            1, 1, PAN_WDDM_SHARED_MOD_U_INTERLEAVED, 0, &layout));
   internal_pitch = layout.slices[0].tiled_or_linear.row_stride_B;
   /* 描述块与 AFBC 同一口径记 WSI 行距：16x16 交错块的内部行距除以一块的元素
    * 行数。256 宽的 R8G8B8A8 是 16384 / 16 = 1024。 */
   expected_pitch = internal_pitch / 16;
   CHECK(internal_pitch == 16384u);
   CHECK(expected_pitch == 1024u);

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   /* 假后端交回的内部行距是 256，换回 WSI 是 256 / 16 = 16，与计划的 1024
    * 不同：建成后的核对不符——资源照建，堆对象的共享记录标成不可按布局打开；
    * 已交下的描述块按写出的内容核。 */
   CHECK(hr == S_OK);
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) == NULL);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   CHECK(recorded_head()->magic == 0u);
   CHECK(recorded_head()->modifier == 0u);
   CHECK(recorded_desc()->flags ==
         (PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
          PAN_WDDM_SHARED_DESC_F_CROSS_API));
   CHECK(recorded_desc()->modifier == PAN_WDDM_SHARED_MOD_U_INTERLEAVED);
   CHECK(recorded_desc()->layout_class ==
         PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED);
   CHECK(recorded_desc()->row_pitch == expected_pitch);
   CHECK(recorded_desc()->image_size == 262144u);
   CHECK(recorded_desc()->plane_count == 1u);
   check_desc_valid(262144u);
   CHECK(sink_contains("row pitch"));
   CHECK(sink_contains("marked not openable"));
   CHECK(image_call("image:destroy", 0) == NULL);

   /* 把记下的行距按同一修饰符、同一尺寸传回共用布局函数：导入侧
    * （pan_resource.c 的 WDDM 分支按 wddm_shared_layout 标记调用它）算出内部
    * 16384 行距与 262144 总长，与创建侧逐字段相同。 */
   CHECK(pan_wddm_shared_layout(
            10, PIPE_FORMAT_R8G8B8A8_UNORM, MALI_TEXTURE_DIMENSION_2D, 256, 256,
            1, 1, PAN_WDDM_SHARED_MOD_U_INTERLEAVED,
            (uint32_t)recorded_desc()->row_pitch, &imported));
   CHECK(imported.slices[0].offset_B == layout.slices[0].offset_B);
   CHECK(imported.slices[0].size_B == layout.slices[0].size_B);
   CHECK(imported.slices[0].tiled_or_linear.row_stride_B == internal_pitch);
   CHECK(imported.slices[0].tiled_or_linear.surface_stride_B ==
         layout.slices[0].tiled_or_linear.surface_stride_B);
   CHECK(imported.data_size_B == layout.data_size_B);
   CHECK(imported.data_size_B == 262144u);
   CHECK(imported.array_stride_B == layout.array_stride_B);

   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();
}

/* 5. 同一张 UAV 纹理而布局不同：跨 API 位为 0，第一处不同只写一行。 */
static void
case_plan_texture_layout_differs(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(262144, 0x2);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(256, 256, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x80);
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   prepare();
   d3d12_fake_backend_set_image_query_result(
      262144, 4096, D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 1);
   d3d12_fake_backend_set_image_query_layout(
      PAN_WDDM_SHARED_MOD_U_INTERLEAVED, false);
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   /* 跨 API 位为 0 时建成核对仍走：假后端的行距（256 / 16 = 16）与计划的
    * 1024 不同，共享记录标成不可按布局打开，资源照建。 */
   CHECK(hr == S_OK);
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) == NULL);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   CHECK(recorded_desc()->flags == PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE);
   CHECK(sink_count("the image layout differs") == 1);
   CHECK(sink_contains("data size"));
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();
}

static struct d3d12_device_backend tuned_backend;
static uint64_t tuned_plane_size[2];
static uint32_t tuned_plane_row_pitch[2];
static uint64_t tuned_plane_array_pitch[2];

/* 建成后核对用的后端回答：按平面交回各自的起点（平面 0 为 0，之后的平面接在上一
 * 平面之后）、大小与行距。假后端对所有平面交回同一份子资源；多 mip、多层、
 * 深度模板、u-interleaved 与 MSAA 的用例换成这里的真实回答。层距（一个层含
 * 全部 mip 的字节数）默认取平面的合计大小；多 mip、多层或要注入不符的用例
 * 另给 tuned_plane_array_pitch。 */
static HRESULT
tuned_image_subresource(struct d3d12_device *dev, void *image, unsigned plane,
                        unsigned mip_level, unsigned array_layer,
                        struct d3d12_texture_subresource_info *out_info)
{
   (void)dev;
   (void)mip_level;
   (void)array_layer;
   if (image == NULL || out_info == NULL || plane > 1)
      return E_FAIL;
   *out_info = (struct d3d12_texture_subresource_info){
      .offset = plane == 0 ? 0u : tuned_plane_size[0],
      .size = tuned_plane_size[plane],
      .row_pitch = tuned_plane_row_pitch[plane],
      .depth_pitch = tuned_plane_size[plane],
      .array_pitch = tuned_plane_array_pitch[plane] != 0
                        ? tuned_plane_array_pitch[plane]
                        : tuned_plane_size[plane],
      .afbc_header_offset = 0,
      .afbc_header_size = 0,
   };
   return S_OK;
}

/* 计划一侧的失败注入：只让第一次图像查询失败（共享计划那一次），之后转交假
 * 后端——建纹理自己还要再查，资源照建。 */
static unsigned tuned_query_fail_left;
static HRESULT (*tuned_query_real)(struct d3d12_device *dev,
                                   const struct d3d12_image_params *params,
                                   struct d3d12_texture_info *out_info);

static HRESULT
tuned_image_query_fails(struct d3d12_device *dev,
                        const struct d3d12_image_params *params,
                        struct d3d12_texture_info *out_info)
{
   if (tuned_query_fail_left != 0) {
      tuned_query_fail_left--;
      return E_FAIL;
   }
   return tuned_query_real(dev, params, out_info);
}

static void
install_tuned_backend(void)
{
   tuned_backend = *d3d12_fake_backend_table();
   tuned_backend.image_subresource = tuned_image_subresource;
   dev_mem.backend = &tuned_backend;
}

/* 6. 7 级 mip 的线性提交纹理：计划的整幅大小含全部 7 级 mip（层距 349568 按
 *    4 KiB 对齐得 352256，与计划同一求法），建成后的核对按整幅口径通过。 */
static void
case_plan_texture_mips(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(458752, 0x2);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(256, 256, 0, 7, DXGI_FORMAT_R8G8B8A8_UNORM, 0x10);
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   prepare();
   d3d12_fake_backend_set_image_query_result(352256, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR, true);
   /* 建成图像的子资源回答按真实后端的口径给：mip 0 的行距 1024、一层含全部
    * 7 级 mip 的层距 349568（按 4 KiB 对齐得 352256，与计划的整幅大小同一
    * 求法，核对按整幅口径过）。 */
   memset(tuned_plane_size, 0, sizeof(tuned_plane_size));
   memset(tuned_plane_row_pitch, 0, sizeof(tuned_plane_row_pitch));
   memset(tuned_plane_array_pitch, 0, sizeof(tuned_plane_array_pitch));
   tuned_plane_size[0] = 262144u;
   tuned_plane_row_pitch[0] = 1024u;
   tuned_plane_array_pitch[0] = 349568u;
   install_tuned_backend();
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) != NULL);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   CHECK(recorded_head()->magic == PAN_WDDM_SHARED_HEAD_MAGIC);
   CHECK(recorded_head()->mip_levels == 7u);
   CHECK(recorded_head()->pitch == 1024u);
   CHECK(recorded_head()->modifier == PAN_WDDM_SHARED_MOD_LINEAR);
   CHECK(recorded_desc()->mip_levels == 7u);
   CHECK(recorded_desc()->row_pitch == 1024u);
   CHECK(recorded_desc()->image_size == 352256u);
   CHECK(recorded_desc()->flags ==
         (PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
          PAN_WDDM_SHARED_DESC_F_HEAD_VALID |
          PAN_WDDM_SHARED_DESC_F_CROSS_API));
   check_desc_valid(458752u);
   CHECK(image_call("image:destroy", 0) == NULL);
   destroy_heap_and_resource(heap_mem, resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* 期望的字节由脚本 ds_expect.py 按 PanVK 的修饰符模型与描述块的字段排布算出，
 * 不手工推演：D32_FLOAT 64×64 一例的整块 152 字节、四种
 * 格式的描述块 bytes[44:96]（资源类型到布局类别），以及 4 采样 D32S8 一例的
 * bytes[16:96]。输入取开发板实测的堆与资源（堆 "ByteSize=65536 Alignment=65536
 * Flags=0xa6"、资源 64×64 Flags=0x12），修饰符取假后端给深度模板的 AFBC 16x16
 * SPARSE。 */
static const unsigned char ds_block_d32_float[152] = {
   0x53, 0x32, 0x31, 0x44, 0x03, 0x00, 0x98, 0x00, 0x01, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0xa6, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
   0x28, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00,
   0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x12, 0x00, 0x00, 0x00,
   0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x41, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x01, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x48, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

/* 四种格式的 bytes[44:96]，次序是 D32_FLOAT、D16_UNORM、D24_UNORM_S8_UINT、
 * D32_FLOAT_S8X24_UINT（后两种是两平面，平面数 2）。 */
static const unsigned char ds_desc_res[4][52] = {
   { 0x03, 0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00,
     0x40, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
     0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
     0x12, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
     0x00, 0x00, 0x00, 0x00 },
   { 0x03, 0x00, 0x00, 0x00, 0x37, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00,
     0x40, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
     0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
     0x12, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
     0x00, 0x00, 0x00, 0x00 },
   { 0x03, 0x00, 0x00, 0x00, 0x2d, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00,
     0x40, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
     0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
     0x12, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
     0x00, 0x00, 0x00, 0x00 },
   { 0x03, 0x00, 0x00, 0x00, 0x14, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00,
     0x40, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
     0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
     0x12, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
     0x00, 0x00, 0x00, 0x00 },
};

/* 4 采样 D32_FLOAT_S8X24_UINT 的 bytes[16:96]（堆 ByteSize=131072、
 * Flags=0x20；资源 Flags=0x2、SampleDesc.Count=4；两平面）。 */
static const unsigned char ds_block_d32s8_4x[80] = {
   0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x20, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x14, 0x00, 0x00, 0x00,
   0x40, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
   0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

/* 记录里的描述块首字节（208 字节资源级私有数据的后 152 字节）。 */
static const unsigned char *
recorded_block(void)
{
   return (const unsigned char *)rec_alloc.private_data +
          PAN_WDDM_SHARED_HEAD_BYTES;
}

/* 描述块的两种核对：公共核对按类别 4 的专门原因拒绝（不是 D3D12 用户态驱动就
 * 打不开这类块），D3D12 核对收下（创建方写完自核用的是后者）。 */
static void
check_rebuild_desc_rules(uint64_t alloc_size)
{
   const char *field = NULL;
   const char *reason = NULL;
   uint64_t value = 0;

   CHECK(pan_wddm_shared_desc_check(recorded_desc(),
                                    sizeof(struct pan_wddm_shared_desc),
                                    alloc_size, &field, &value, &reason) == 0);
   CHECK(field != NULL && strcmp(field, "layout_class") == 0);
   CHECK(value == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
   CHECK(reason != NULL);
   field = NULL;
   reason = NULL;
   value = 0;
   CHECK(pan_wddm_shared_desc_check_d3d12(
            recorded_desc(), sizeof(struct pan_wddm_shared_desc), alloc_size,
            &field, &value, &reason) == 1);
}

/* 这一次建纹理里每一次查询交回的修饰符是不是 modifier。 */
static int
ds_query_modifiers_are(uint64_t modifier)
{
   const struct d3d12_fake_backend_image_call *rec;
   int i;
   int n = 0;

   for (i = 0; i < d3d12_fake_backend_image_call_count(); i++) {
      rec = d3d12_fake_backend_image_call(i);
      if (rec == NULL || strcmp(rec->name, "image:query") != 0)
         continue;
      if (rec->out_modifier != modifier)
         return 0;
      n++;
   }
   return n != 0;
}

/* 7. 深度模板纹理（开发板 -share 的四种深度格式与两平面 D32S8，堆
 *    "ByteSize=65536 Alignment=65536 Flags=0xa6"、资源 64×64 Flags=0x12）按同一组
 *    建图参数重建：计划按普通掩码查询一次，把查询交回的修饰符、平面数与整幅大小
 *    记进描述块（布局类别 4）。所以：
 *      - 运行时的堆（hRTHeap 非空，算共享计划）建出的深度纹理比驱动自建的堆
 *        （hRTHeap 为空，不算计划）只多一次查询（计划那次）；建立都是 1 次、布局
 *        掩码相同且是 D3D12_IMAGE_LAYOUT_MASK_ALL，查询交回的修饰符都是假后端给
 *        深度模板的 AFBC 16x16 SPARSE；
 *      - 计划不问显式修饰符，建图像也不走那条路线；
 *      - 运行时的堆上：资源级私有数据 208 字节、头部 56 字节全 0、描述块与脚本的
 *        字节逐字节相同，堆对象有可按布局打开的共享记录（类别 4、explicit_route
 *        假），建成后三项对得上、日志里没有深度模板不共享的行；
 *      - 驱动自建的堆上没有资源级私有数据、没有共享记录。 */
struct ds_create_calls {
   unsigned queries;
   unsigned creates;
   uint32_t create_mask;
   /* 建图像那一次的参数，用来核对运行时的堆与驱动自建的堆逐项相同。 */
   struct d3d12_fake_backend_image_call create;
};

/* 两次建图像的参数是否逐项相同：不比较内存对象、偏移、句柄与地址（两次建在
 * 两块不同的堆内存上），只比交给后端的建图像参数。 */
static int
same_create_params(const struct d3d12_fake_backend_image_call *a,
                   const struct d3d12_fake_backend_image_call *b)
{
   return a->type == b->type && a->format == b->format &&
          a->width == b->width && a->height == b->height &&
          a->depth_or_layers == b->depth_or_layers &&
          a->mip_levels == b->mip_levels &&
          a->sample_count == b->sample_count && a->usage == b->usage &&
          a->create_flags == b->create_flags &&
          a->layout_mask == b->layout_mask &&
          a->castable_format_count == b->castable_format_count;
}

static void
create_depth_stencil(DXGI_FORMAT dxgi, bool runtime_heap, unsigned planes,
                     const unsigned char *res_bytes52,
                     const unsigned char *whole152, struct ds_create_calls *out)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0xa6);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(64, 64, 0, 1, dxgi, 0x12);
   const struct d3d12_heap_shared *shared;
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   prepare();
   /* 带模板的两种格式在 v10 上拆两平面（PanVK 的 get_plane_count）。 */
   if (planes != 1)
      d3d12_fake_backend_set_image_query_result(
         D3D12_FAKE_BACKEND_IMAGE_SIZE, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
         D3D12_IMAGE_LAYOUT_LINEAR, planes);
   memset(&hrt, 0, sizeof(hrt));
   if (runtime_heap)
      hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   memset(out, 0, sizeof(*out));
   out->queries = image_call_count("image:query");
   out->creates = image_call_count("image:create");
   CHECK(out->creates == 1u);
   if (image_call("image:create", 0) != NULL) {
      out->create_mask = image_call("image:create", 0)->layout_mask;
      out->create = *image_call("image:create", 0);
   }
   CHECK(out->create_mask == D3D12_IMAGE_LAYOUT_MASK_ALL);
   CHECK(ds_query_modifiers_are(D3D12_FAKE_BACKEND_IMAGE_MODIFIER_DS));
   CHECK(d3d12_fake_backend_explicit_call_count() == 0);
   CHECK(!image_calls_use_explicit_mask());
   CHECK(!sink_contains("a depth-stencil texture is not shared by layout"));

   shared = d3d12_heap_shared((const struct d3d12_heap *)heap_mem);
   if (!runtime_heap) {
      /* 驱动自建的堆：不算计划，没有资源级私有数据，也没有共享记录。 */
      CHECK(rec_alloc.private_size == 0u);
      CHECK(shared == NULL);
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations();
      return;
   }

   CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   CHECK(memory_all_zero(rec_alloc.private_data, PAN_WDDM_SHARED_HEAD_BYTES));
   CHECK(recorded_desc()->flags == PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE);
   CHECK(recorded_desc()->layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
   CHECK(recorded_desc()->plane_count == planes);
   CHECK(recorded_desc()->modifier == D3D12_FAKE_BACKEND_IMAGE_MODIFIER_DS);
   CHECK(recorded_desc()->image_size == D3D12_FAKE_BACKEND_IMAGE_SIZE);
   CHECK(recorded_desc()->row_pitch == 0u);
   CHECK(recorded_desc()->slice_pitch == 0u);
   CHECK(recorded_desc()->plane1_offset == 0u);
   CHECK(memcmp(recorded_block() + 44, res_bytes52, 52) == 0);
   if (whole152 != NULL)
      CHECK(memcmp(recorded_block(), whole152, 152) == 0);
   check_rebuild_desc_rules(65536u);
   CHECK(shared != NULL);
   if (shared != NULL) {
      CHECK(shared->has_resource);
      CHECK(shared->layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
      CHECK(!shared->explicit_route);
      CHECK(!shared->representable);
      CHECK(shared->modifier == D3D12_FAKE_BACKEND_IMAGE_MODIFIER_DS);
      CHECK(shared->plane_count == planes);
      CHECK(shared->image_size == D3D12_FAKE_BACKEND_IMAGE_SIZE);
   }
   /* 建成后的核对按同一组三项比，三项都与计划相等：图像不拆、记录不变。 */
   CHECK(image_call("image:destroy", 0) == NULL);
   CHECK(!sink_contains("the shared plan records"));

   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();
}

static void
check_plan_depth_stencil(DXGI_FORMAT dxgi, unsigned planes, unsigned index)
{
   struct ds_create_calls shared;
   struct ds_create_calls not_shared;

   create_depth_stencil(dxgi, false, planes, ds_desc_res[index], NULL,
                        &not_shared);
   create_depth_stencil(dxgi, true, planes, ds_desc_res[index],
                        dxgi == DXGI_FORMAT_D32_FLOAT ? ds_block_d32_float
                                                      : NULL,
                        &shared);
   /* 运行时的堆只多一次查询（计划那次）：建图像的参数逐项相同，建立的次数也相同。 */
   CHECK(not_shared.queries == 1u);
   CHECK(shared.queries == not_shared.queries + 1u);
   CHECK(shared.creates == not_shared.creates && shared.creates == 1u);
   CHECK(shared.create_mask == not_shared.create_mask);
   CHECK(same_create_params(&shared.create, &not_shared.create));
}

static void
case_plan_texture_depth_stencil(void)
{
   check_plan_depth_stencil(DXGI_FORMAT_D32_FLOAT, 1, 0);
   check_plan_depth_stencil(DXGI_FORMAT_D16_UNORM, 1, 1);
   check_plan_depth_stencil(DXGI_FORMAT_D24_UNORM_S8_UINT, 2, 2);
   check_plan_depth_stencil(DXGI_FORMAT_D32_FLOAT_S8X24_UINT, 2, 3);
}

/* 7b. 一维、三维与多采样纹理：可共享布局表只表达二维单采样颜色布局，显式修饰符
 *     路线也只收二维单采样，这三种形状与深度模板一样按布局类别 4 记（同一组建图
 *     参数重建）。输入一例取一维 64×1 D32_FLOAT、Flags=0x12，另加三维
 *     32×32×4 与 64×64 4 采样两张 R8G8B8A8、Flags=0x2。每一种：
 *       - 运行时的堆比驱动自建的堆只多一次查询（计划那次），建图像参数逐项相同；
 *       - 描述块置 HAS_RESOURCE、布局类别 4，头部 56 字节全 0，资源类型、层数与
 *         采样数取资源描述，三个布局字段为 0；
 *       - 不问显式修饰符，描述块过 D3D12 核对，堆上有可按布局打开的共享记录；
 *       - 日志里没有"只按二维纹理共享"那一行。 */
static void
case_plan_texture_rebuild_shapes(void)
{
   static const struct {
      const char *name;
      D3D12DDI_RESOURCE_TYPE type;
      unsigned width;
      unsigned height;
      unsigned depth_or_array_size;
      unsigned samples;
      DXGI_FORMAT dxgi;
      unsigned flags;
   } shapes[] = {
      { "1D 64x1 D32_FLOAT", D3D12DDI_RT_TEXTURE1D, 64u, 1u, 1u, 1u,
        DXGI_FORMAT_D32_FLOAT, 0x12u },
      { "3D 32x32x4 R8G8B8A8_UNORM", D3D12DDI_RT_TEXTURE3D, 32u, 32u, 4u, 1u,
        DXGI_FORMAT_R8G8B8A8_UNORM, 0x1u },
      { "2D 64x64 4x R8G8B8A8_UNORM", D3D12DDI_RT_TEXTURE2D, 64u, 64u, 1u, 4u,
        DXGI_FORMAT_R8G8B8A8_UNORM, 0x1u },
   };
   unsigned i;

   for (i = 0; i < sizeof(shapes) / sizeof(shapes[0]); i++) {
      D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0xa6);
      D3D12DDIARG_CREATERESOURCE_0109 res_desc = texture_desc(
         shapes[i].width, shapes[i].height, 0, 1, shapes[i].dxgi,
         shapes[i].flags);
      struct d3d12_fake_backend_image_call private_create;
      unsigned queries_private;
      D3D12DDI_HRTRESOURCE hrt;
      HRESULT hr;

      res_desc.ResourceType = shapes[i].type;
      res_desc.DepthOrArraySize = (UINT16)shapes[i].depth_or_array_size;
      res_desc.SampleDesc.Count = shapes[i].samples;
      memset(&private_create, 0, sizeof(private_create));

      /* 驱动自建的堆：不算计划，只有建纹理那一次查询。 */
      prepare();
      memset(&hrt, 0, sizeof(hrt));
      hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                    resource_mem);
      CHECK(hr == S_OK);
      CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
      queries_private = image_call_count("image:query");
      CHECK(queries_private == 1u);
      if (image_call("image:create", 0) != NULL)
         private_create = *image_call("image:create", 0);
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations();

      /* 运行时的堆：计划按普通掩码查询一次，描述块记类别 4 的三项。 */
      prepare();
      memset(&hrt, 0, sizeof(hrt));
      hrt.handle = (void *)TEST_RT_RESOURCE;
      hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                    resource_mem);
      if (hr != S_OK)
         fprintf(stderr, "case 7b: %s returned 0x%08x\n", shapes[i].name,
                 (unsigned)hr);
      CHECK(hr == S_OK);
      CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
      CHECK(image_call_count("image:query") == queries_private + 1u);
      CHECK(image_call_count("image:create") == 1u);
      CHECK(image_call("image:create", 0) != NULL &&
            same_create_params(image_call("image:create", 0), &private_create));
      CHECK(d3d12_fake_backend_explicit_call_count() == 0);
      CHECK(!image_calls_use_explicit_mask());

      CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
      CHECK(memory_all_zero(rec_alloc.private_data, PAN_WDDM_SHARED_HEAD_BYTES));
      CHECK(recorded_desc()->flags == PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE);
      CHECK(recorded_desc()->resource_type == (unsigned)shapes[i].type);
      CHECK(recorded_desc()->width == shapes[i].width);
      CHECK(recorded_desc()->height == shapes[i].height);
      CHECK(recorded_desc()->depth_or_array_size ==
            shapes[i].depth_or_array_size);
      CHECK(recorded_desc()->sample_count == shapes[i].samples);
      CHECK(recorded_desc()->layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
      CHECK(recorded_desc()->modifier != PAN_WDDM_SHARED_MOD_LINEAR);
      CHECK(recorded_desc()->image_size == D3D12_FAKE_BACKEND_IMAGE_SIZE);
      CHECK(recorded_desc()->row_pitch == 0u);
      CHECK(recorded_desc()->slice_pitch == 0u);
      CHECK(recorded_desc()->plane1_offset == 0u);
      check_rebuild_desc_rules(65536u);
      CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) != NULL);
      CHECK(!sink_contains("only as a 2D texture"));
      CHECK(!sink_contains("the shared plan does not use an explicit modifier"));
      /* 建成后的核对三项相等：图像不拆、记录不变。 */
      CHECK(image_call("image:destroy", 0) == NULL);
      CHECK(!sink_contains("the shared plan records"));

      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations();
   }
}

/* 7b'. 行主序的一维与三维颜色纹理：运行时把分配信息回答的布局填进建立入口的描述，
 *      这两种纹理到达时就是 ROW_MAJOR、不带行主序布局表。输入取开发板实测的建立
 *      入口入参（堆 ByteSize=65536 Flags=0xa6；ResourceType=2 Width=256 Flags=0x10
 *      Layout=1，ResourceType=4 Width=32 Flags=0x10 Layout=1，后者 32×32×4），格式取
 *      探针的 R8G8B8A8_UNORM。运行时填回的 ROW_MAJOR 不是应用显式要的行主序：
 *       - 写布局类别 4，描述块记下 ROW_MAJOR，过 D3D12 核对；
 *       - 建图像与计划那次查询都按提交纹理的三类全允许掩码（与普通描述同一组）；
 *       - 不问显式修饰符；
 *     对照：二维纹理带 pRowMajorLayout 走行主序路线，不写类别 4。 */
static void
case_plan_texture_row_major_rebuild(void)
{
   static const struct {
      const char *name;
      D3D12DDI_RESOURCE_TYPE type;
      unsigned width;
      unsigned height;
      unsigned depth;
   } shapes[] = {
      { "1D 256 row-major", D3D12DDI_RT_TEXTURE1D, 256u, 1u, 1u },
      { "3D 32x32x4 row-major", D3D12DDI_RT_TEXTURE3D, 32u, 32u, 4u },
   };
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0xa6);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc;
   struct d3d12_fake_backend_image_call private_create;
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;
   unsigned i;

   for (i = 0; i < sizeof(shapes) / sizeof(shapes[0]); i++) {
      res_desc = texture_desc(shapes[i].width, shapes[i].height, 0, 1,
                              DXGI_FORMAT_R8G8B8A8_UNORM, 0x10u);
      res_desc.ResourceType = shapes[i].type;
      res_desc.DepthOrArraySize = (UINT16)shapes[i].depth;
      res_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
      memset(&private_create, 0, sizeof(private_create));

      prepare();
      memset(&hrt, 0, sizeof(hrt));
      hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                    resource_mem);
      CHECK(hr == S_OK);
      if (image_call("image:create", 0) != NULL)
         private_create = *image_call("image:create", 0);
      CHECK(private_create.layout_mask == D3D12_IMAGE_LAYOUT_MASK_ALL);
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations();

      prepare();
      memset(&hrt, 0, sizeof(hrt));
      hrt.handle = (void *)TEST_RT_RESOURCE;
      hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                    resource_mem);
      if (hr != S_OK)
         fprintf(stderr, "case 7b': %s returned 0x%08x\n", shapes[i].name,
                 (unsigned)hr);
      CHECK(hr == S_OK);
      CHECK(image_call("image:create", 0) != NULL &&
            same_create_params(image_call("image:create", 0), &private_create));
      CHECK(image_call("image:query", 0) != NULL &&
            image_call("image:query", 0)->layout_mask ==
               D3D12_IMAGE_LAYOUT_MASK_ALL);
      CHECK(d3d12_fake_backend_explicit_call_count() == 0);
      CHECK(memory_all_zero(rec_alloc.private_data, PAN_WDDM_SHARED_HEAD_BYTES));
      CHECK(recorded_desc()->flags == PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE);
      CHECK(recorded_desc()->resource_type == (unsigned)shapes[i].type);
      CHECK(recorded_desc()->depth_or_array_size == shapes[i].depth);
      CHECK(recorded_desc()->layout ==
            PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR);
      CHECK(recorded_desc()->layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
      check_rebuild_desc_rules(65536u);
      CHECK(!sink_contains("the shared plan records"));
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations();
   }

   /* 对照：应用显式要的二维行主序描述（带布局表）走行主序路线，描述块不是
    * 类别 4。后端按显式线性修饰符交回行距 256、片距 16384，与描述一致。 */
   {
      D3D12DDIARG_ROW_MAJOR_RESOURCE_LAYOUT layout = {256, 16384};

      res_desc = texture_desc(64, 64, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x10u);
      res_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
      res_desc.pRowMajorLayout = &layout;
      prepare();
      d3d12_fake_backend_set_image_query_result(16384, 4096,
                                               D3D12_IMAGE_LAYOUT_LINEAR, 1);
      d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR,
                                               true);
      memset(tuned_plane_size, 0, sizeof(tuned_plane_size));
      memset(tuned_plane_row_pitch, 0, sizeof(tuned_plane_row_pitch));
      memset(tuned_plane_array_pitch, 0, sizeof(tuned_plane_array_pitch));
      tuned_plane_size[0] = 16384u;
      tuned_plane_row_pitch[0] = 256u;
      tuned_plane_array_pitch[0] = 16384u;
      install_tuned_backend();
      memset(&hrt, 0, sizeof(hrt));
      hrt.handle = (void *)TEST_RT_RESOURCE;
      hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                    resource_mem);
      CHECK(hr == S_OK);
      CHECK(recorded_desc()->layout_class !=
            PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations();
   }
}

/* 7c. 无类型深度格式：格式 39、44、19、53（R32、R24G8、R16、R32G8X24 的
 *     TYPELESS）与四种有类型格式一样记类别 4，格式记原值；计划那次查询与建图那次
 *     查询的参数都带 D3D12_IMAGE_CREATE_MUTABLE_FORMAT，可转换格式个数等于格式族
 *     成员数。 */
static void
check_typeless_depth_stencil(DXGI_FORMAT dxgi, unsigned planes)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0xa6);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(64, 64, 0, 1, dxgi, 0x12);
   struct d3d12_format_family_info family;
   const struct d3d12_fake_backend_image_call *plan_query;
   const struct d3d12_fake_backend_image_call *built_query;
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   memset(&family, 0, sizeof(family));
   d3d12_format_family(dxgi, &family);
   CHECK(family.member_count != 0);

   prepare();
   if (planes != 1)
      d3d12_fake_backend_set_image_query_result(
         D3D12_FAKE_BACKEND_IMAGE_SIZE, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
         D3D12_IMAGE_LAYOUT_LINEAR, planes);
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   CHECK(d3d12_format_typeless(dxgi));
   CHECK(recorded_desc()->layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
   CHECK(recorded_desc()->format == (unsigned)dxgi);
   CHECK(recorded_desc()->plane_count == planes);
   check_rebuild_desc_rules(65536u);

   /* 计划那次查询（第 1 条）与建图那次查询（第 2 条）：同一组建图参数。 */
   plan_query = image_call("image:query", 0);
   built_query = image_call("image:query", 1);
   CHECK(plan_query != NULL && built_query != NULL);
   if (plan_query != NULL && built_query != NULL) {
      CHECK((plan_query->create_flags & D3D12_IMAGE_CREATE_MUTABLE_FORMAT) != 0);
      CHECK((built_query->create_flags & D3D12_IMAGE_CREATE_MUTABLE_FORMAT) != 0);
      CHECK(plan_query->castable_format_count == family.member_count);
      CHECK(built_query->castable_format_count == family.member_count);
   }

   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();
}

static void
case_plan_texture_depth_stencil_typeless(void)
{
   check_typeless_depth_stencil(DXGI_FORMAT_R32_TYPELESS, 1);
   check_typeless_depth_stencil(DXGI_FORMAT_R24G8_TYPELESS, 2);
   check_typeless_depth_stencil(DXGI_FORMAT_R16_TYPELESS, 1);
   check_typeless_depth_stencil(DXGI_FORMAT_R32G8X24_TYPELESS, 2);
}

/* 7d. 两个"未定"取值：InitialBarrierLayout 取 D3D12DDI_BARRIER_LAYOUT_UNDEFINED
 *     （0xffffffff）时描述块与不设时逐字节相同（类别 4 的路线不读这一项）；Format
 *     取 DXGI_FORMAT_UNKNOWN（0）时格式没有资源格式，计划写一行原因、描述块只写
 *     堆一段，不出现类别 4 的描述块。 */
static void
case_plan_texture_depth_stencil_undefined(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0xa6);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(64, 64, 0, 1, DXGI_FORMAT_D32_FLOAT, 0x12);
   D3D12DDIARG_CREATERESOURCE_0109 unknown_desc =
      texture_desc(64, 64, 0, 1, DXGI_FORMAT_UNKNOWN, 0x12);
   unsigned char first[PAN_WDDM_SHARED_PRIV_BYTES];
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   /* 不设 InitialBarrierLayout 建一次，记下整份资源级私有数据。 */
   prepare();
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;
   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   memcpy(first, rec_alloc.private_data, sizeof(first));
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();

   /* 设为 D3D12DDI_BARRIER_LAYOUT_UNDEFINED 再建一次：逐字节相同。 */
   prepare();
   res_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   hrt.handle = (void *)TEST_RT_RESOURCE;
   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   CHECK(memcmp(first, rec_alloc.private_data, sizeof(first)) == 0);
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();

   /* 格式取 DXGI_FORMAT_UNKNOWN（未定取值）：格式没有资源格式，计划不记资源，
    * 描述块只写堆一段，不出现类别 4。资源本身照建并回 S_OK——建资源入口不按格式
    * 能力核 Format 0，这一条与共享描述无关：计划的深度模板分支在查询之前就返回，
    * 建立的路径与不算计划时相同。 */
   prepare();
   hrt.handle = (void *)TEST_RT_RESOURCE;
   hr = create_heap_and_resource(&heap_desc, hrt, &unknown_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   CHECK((recorded_desc()->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) == 0);
   CHECK(recorded_desc()->layout_class != PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
   CHECK(sink_count("has a resource format") == 1);
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();
}

/* 7e. 建成后的核对不符（类别 4）：直接调 d3d12_shared_verify_image，记录取第 7 组
 *     D32_FLOAT 一例堆上的共享记录，建图那一次的查询回答三项逐项相等时记录不变；
 *     修饰符、平面数、整幅大小各改一项时记录的 has_resource 清 0、回 S_OK、写一行
 *     （同一原因只写第一次），资源照建。 */
static void
case_plan_verify_rebuild_mismatch(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0xa6);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(64, 64, 0, 1, DXGI_FORMAT_D32_FLOAT, 0x12);
   struct d3d12_texture_info built;
   const struct d3d12_heap_shared *shared;
   D3D12DDI_HRTRESOURCE hrt;
   unsigned k;
   HRESULT hr;

   for (k = 0; k < 4; k++) {
      prepare();
      memset(&hrt, 0, sizeof(hrt));
      hrt.handle = (void *)TEST_RT_RESOURCE;
      hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                    resource_mem);
      CHECK(hr == S_OK);
      shared = d3d12_heap_shared((const struct d3d12_heap *)heap_mem);
      CHECK(shared != NULL);
      if (shared == NULL)
         return;
      /* 建图那一次查询交回的三项与记录相等；按 k 依次改动一项。 */
      memset(&built, 0, sizeof(built));
      built.size = shared->image_size;
      built.plane_count = shared->plane_count;
      built.modifier = shared->modifier;
      if (k == 1)
         built.modifier = 0x0810000000000001ull;
      if (k == 2)
         built.plane_count = 2u;
      if (k == 3)
         built.size = 61440u;

      hr = d3d12_shared_verify_image(&dev_mem, (void *)0x1234, &res_desc, true,
                                     shared, &built);
      CHECK(hr == S_OK);
      if (k == 0) {
         CHECK(shared->has_resource);
         CHECK(!sink_contains("the shared plan records"));
      } else {
         CHECK(!shared->has_resource);
         CHECK(sink_count("the shared plan records") == 1);
         CHECK(sink_contains("marked not openable"));
      }
      CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations();
   }
}

/* 8. 建成后的核对不符：128×128 线性纹理的计划行距 512，假后端交回 256。
 *    资源照建、堆对象的共享记录标成不可按布局打开、原因行写出两值。 */
static void
case_plan_verify_mismatch(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0x2);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(128, 128, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x10);
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   prepare();
   d3d12_fake_backend_set_image_query_result(65536, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR, true);
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) == NULL);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   CHECK(recorded_desc()->row_pitch == 512u);
   CHECK(sink_contains("row pitch"));
   CHECK(sink_contains("512"));
   CHECK(sink_contains("256"));
   CHECK(sink_contains("marked not openable"));
   CHECK(image_call("image:destroy", 0) == NULL);
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();
}

/* 9. 一条建得成的提交纹理：64×64 线性（计划行距 256 与假后端相同；整幅口径
 * 下假后端的子资源偏移 256 加层距 8192 按 4 KiB 对齐等于计划的 8448）。 */
static void
case_plan_texture_created(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0x2);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(64, 64, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x10);
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   prepare();
   d3d12_fake_backend_set_image_query_result(8448, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR, true);
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(recorded_desc()->flags ==
         (PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
          PAN_WDDM_SHARED_DESC_F_CROSS_API));
   CHECK(recorded_desc()->row_pitch == 256u);
   CHECK(recorded_desc()->image_size == 8448u);
   CHECK(image_call("image:create", 0) != NULL);
   CHECK(image_call("image:create", 0)->layout_mask ==
         D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER);
   CHECK(image_call("image:create", 0)->modifier ==
         PAN_WDDM_SHARED_MOD_LINEAR);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));

   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();
}

/* 10. 交换链缓冲：前 56 字节与可显示计划的表面描述逐字节相同，之后接描述块。 */
static void
case_plan_swapchain(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 res_desc;
   struct d3d12_displayable_plan plan;
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   prepare();
   board_swapchain_desc(&heap_desc, &res_desc);
   d3d12_displayable_set_test_mode("primary");
   d3d12_fake_backend_set_image_query_result(266240, 4096,
                                             D3D12_IMAGE_LAYOUT_AFBC, 1);
   d3d12_fake_backend_set_image_query_layout(
      PAN_WDDM_SHARED_MOD_AFBC_0X51, true);
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   plan = d3d12_displayable_plan(&heap_desc, &res_desc,
                                 D3D12_DISPLAYABLE_MODE_PRIMARY);
   CHECK(plan.displayable == 1);

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   /* 假后端的行距 256 与计划的行距 1024 不同：可显示资源的核对不符，资源与堆
    * 都拆掉，私有数据仍可核。 */
   CHECK(hr == E_FAIL);
   CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   /* 前 56 字节与计划逐字节相同。 */
   CHECK(memcmp(recorded_head(), &plan.surface, sizeof(plan.surface)) == 0);

   CHECK(recorded_desc()->flags ==
         (PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
          PAN_WDDM_SHARED_DESC_F_HEAD_VALID |
          PAN_WDDM_SHARED_DESC_F_CROSS_API));
   CHECK(recorded_desc()->heap_flags == 0x36u);
   CHECK(recorded_desc()->heap_byte_size == 327680u);
   CHECK(recorded_desc()->resource_type == PAN_WDDM_SHARED_RT_TEXTURE2D);
   CHECK(recorded_desc()->width == 256u);
   CHECK(recorded_desc()->height == 256u);
   CHECK(recorded_desc()->format == DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(recorded_desc()->layout == PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR);
   CHECK(recorded_desc()->resource_flags == 0x11u);
   CHECK(recorded_desc()->modifier == PAN_WDDM_SHARED_MOD_AFBC_0X51);
   CHECK(recorded_desc()->row_pitch == 1024u);
   CHECK(recorded_desc()->image_size == 266240u);
   CHECK(recorded_desc()->layout_class == PAN_WDDM_SHARED_LAYOUT_AFBC);
   check_desc_valid(327680u);
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();
}

/* 11. 不算计划的调用：放置资源、驱动自建的堆。 */
static void
case_plan_inactive(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 res_desc;
   D3D12DDI_HRTRESOURCE hrt;
   struct d3d12_shared_plan plan;
   HRESULT hr;

   prepare();
   board_shared_heap_desc(&heap_desc);
   board_shared_buffer_desc(&res_desc);
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   /* 放置资源：堆描述为空。 */
   memset(&plan, 0xff, sizeof(plan));
   CHECK(d3d12_shared_plan_create(&dev_mem, NULL, hrt, &res_desc, &plan) ==
         S_OK);
   CHECK(plan.active == false);

   /* 驱动自建的堆：运行时堆资源句柄为空。 */
   memset(&plan, 0xff, sizeof(plan));
   memset(&hrt, 0, sizeof(hrt));
   CHECK(d3d12_shared_plan_create(&dev_mem, &heap_desc, hrt, &res_desc,
                                  &plan) == S_OK);
   CHECK(plan.active == false);

   /* 同一条建堆入口：运行时堆资源句柄为空时不带资源级私有数据。 */
   hrt.handle = NULL;
   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(rec_alloc.private_size == 0u);
   check_priv2(RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE, 262144u);
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();
}

/* 12. 内嵌堆：不算计划的调用之一，资源级私有数据为 0 字节。 */
static void
case_plan_embedded_heap(void)
{
   D3D12DDI_HHEAP hHeap;
   void *map = NULL;
   HRESULT hr;

   prepare();
   /* 驱动按设计把内嵌堆的整块映射清零；不开可写映射时假后端交回只读哨兵。 */
   d3d12_fake_backend_set_writable_mapping(1);
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_mem;

   hr = d3d12_heap_create_embedded(make_device(), hHeap, 65536,
                                   "pfnCreateHeapAndResource", "test heap",
                                   heap_mem, false, &map);
   CHECK(hr == S_OK);
   CHECK(map != NULL);
   /* 内嵌堆（描述符堆、根签名一类的 GPU 内存）不带资源级私有数据。 */
   CHECK(rec_alloc.called == 1);
   CHECK(rec_alloc.private_size == 0u);
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) == NULL);
   d3d12_heap_destroy_embedded(make_device(), hHeap);
   check_allocations();
}

/* 13. u-interleaved 建成成功：后端交回交错块的内部 tile 行距 16384，计划记 WSI
 *     1024（16384 / 16）。 */
static void
case_plan_texture_u_interleaved_ok(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(262144, 0x2);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(256, 256, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x80);
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   prepare();
   d3d12_fake_backend_set_image_query_result(
      262144, 4096, D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 1);
   d3d12_fake_backend_set_image_query_layout(
      PAN_WDDM_SHARED_MOD_U_INTERLEAVED, true);
   /* 256×256 R8G8B8A8 的真实值：内部 tile 行距 16384、总长 262144。 */
   tuned_plane_size[0] = 262144u;
   tuned_plane_row_pitch[0] = 16384u;
   install_tuned_backend();
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   CHECK(recorded_desc()->row_pitch == 1024u);
   CHECK(recorded_desc()->image_size == 262144u);
   CHECK(recorded_desc()->layout_class ==
         PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED);
   CHECK(recorded_desc()->flags ==
         (PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
          PAN_WDDM_SHARED_DESC_F_CROSS_API));
   check_desc_valid(262144u);
   /* 建成核对通过：图像不拆、资源对象在。 */
   CHECK(image_call("image:destroy", 0) == NULL);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));

   destroy_heap_and_resource(heap_mem, resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* 14. 4 采样 D32S8：与单采样一样按同一组建图参数重建（堆 Flags=0x20、资源
 *     Flags=0x2、SampleDesc.Count=4，假后端拆两平面）：描述块带资源、布局类别 4，
 *     bytes[16:96] 与 "D32S8 4x" 一行逐字节相同，资源照建。 */
static void
case_plan_texture_depth_stencil_msaa(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(131072, 0x20);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(64, 64, 0, 1, DXGI_FORMAT_D32_FLOAT_S8X24_UINT, 0x2);
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   res_desc.SampleDesc.Count = 4;

   prepare();
   d3d12_fake_backend_set_image_query_result(
      D3D12_FAKE_BACKEND_IMAGE_SIZE, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
      D3D12_IMAGE_LAYOUT_LINEAR, 2);
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   CHECK(recorded_desc()->flags == PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE);
   CHECK(recorded_desc()->sample_count == 4u);
   CHECK(recorded_desc()->resource_flags == 2u);
   CHECK(recorded_desc()->heap_flags == 0x20u);
   CHECK(recorded_desc()->plane_count == 2u);
   CHECK(recorded_desc()->layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
   CHECK(memcmp(recorded_block() + 16, ds_block_d32s8_4x, 80) == 0);
   check_rebuild_desc_rules(131072u);
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) != NULL);
   CHECK(!sink_contains("a depth-stencil texture is not shared by layout"));
   CHECK(image_call("image:destroy", 0) == NULL);

   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();
}

/* 27. 开发板实测的一例（-input 的目标纹理形状）：16×16 R32G32_UINT 渲染目标。
 *     计划的 4096 是后端按整幅内存要求交回的大小（子资源的自然字节 2048 加
 *     4 KiB 页尾对齐）；开发板那版把它和 mip 0 的 2048 直接比才拒的。这里注入
 *     仍不符的回答：假后端把整幅层距交成 8192，同一口径重算得 8192 ≠ 4096——
 *     这一次是真不符：描述块记为不可打开、资源照建、原因行一次。 */
static void
case_plan_verify_board_mismatch(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0x20);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(16, 16, 0, 1, DXGI_FORMAT_R32G32_UINT, 0x1);
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   prepare();
   d3d12_fake_backend_set_image_query_result(4096, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR, true);
   memset(tuned_plane_size, 0, sizeof(tuned_plane_size));
   memset(tuned_plane_row_pitch, 0, sizeof(tuned_plane_row_pitch));
   memset(tuned_plane_array_pitch, 0, sizeof(tuned_plane_array_pitch));
   /* 开发板实测的子资源：mip 0 起点 0、大小 2048、行距 128（16×8 字节）；层距
    * 注入与计划对不上的 8192（真后端的 2048 对齐后等于计划，核对通过的
    * 一类由其余用例覆盖）。 */
   tuned_plane_size[0] = 2048u;
   tuned_plane_row_pitch[0] = 128u;
   tuned_plane_array_pitch[0] = 8192u;
   install_tuned_backend();
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) == NULL);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   CHECK((recorded_desc()->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) != 0);
   CHECK(recorded_desc()->image_size == 4096u);
   CHECK(sink_count("the built image occupies") == 1);
   CHECK(sink_contains("8192"));
   CHECK(sink_contains("4096"));
   CHECK(sink_contains("marked not openable"));
   CHECK(image_call("image:destroy", 0) == NULL);
   destroy_heap_and_resource(heap_mem, resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* 28. 6 层的二维数组：计划的整幅大小 = 层距 × 6 再对齐（16×16 R8G8B8A8 的
 *     层距 1024，6 层共 6144，对齐到 8192），建成核对按同一求法通过。 */
static void
case_plan_texture_layers(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0x2);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(16, 16, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x10);
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   res_desc.DepthOrArraySize = 6;

   prepare();
   d3d12_fake_backend_set_image_query_result(8192, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR, true);
   memset(tuned_plane_size, 0, sizeof(tuned_plane_size));
   memset(tuned_plane_row_pitch, 0, sizeof(tuned_plane_row_pitch));
   memset(tuned_plane_array_pitch, 0, sizeof(tuned_plane_array_pitch));
   tuned_plane_size[0] = 1024u;
   tuned_plane_row_pitch[0] = 64u;
   tuned_plane_array_pitch[0] = 1024u;
   install_tuned_backend();
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) != NULL);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   CHECK(recorded_desc()->image_size == 8192u);
   CHECK(recorded_desc()->depth_or_array_size == 6u);
   CHECK(image_call("image:destroy", 0) == NULL);
   destroy_heap_and_resource(heap_mem, resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* 29. 单层单 mip 的 256×256：计划的整幅大小与建成图像按同一求法重算的一致，
 *     核对通过、描述块可打开（跨 API 位置上）。 */
static void
case_plan_texture_256x256(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(262144, 0x2);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(256, 256, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x10);
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   prepare();
   d3d12_fake_backend_set_image_query_result(262144, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR, true);
   memset(tuned_plane_size, 0, sizeof(tuned_plane_size));
   memset(tuned_plane_row_pitch, 0, sizeof(tuned_plane_row_pitch));
   memset(tuned_plane_array_pitch, 0, sizeof(tuned_plane_array_pitch));
   tuned_plane_size[0] = 262144u;
   tuned_plane_row_pitch[0] = 1024u;
   tuned_plane_array_pitch[0] = 262144u;
   install_tuned_backend();
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) != NULL);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   CHECK(recorded_desc()->image_size == 262144u);
   CHECK(recorded_desc()->flags ==
         (PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
          PAN_WDDM_SHARED_DESC_F_HEAD_VALID |
          PAN_WDDM_SHARED_DESC_F_CROSS_API));
   /* 与起点相同：计划判能用，建图像发出显式修饰符掩码的查询，并按它建立。 */
   CHECK(image_calls_use_explicit_mask());
   CHECK(image_call("image:create", 0) != NULL);
   CHECK(image_call("image:create", 0)->layout_mask ==
         D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER);
   CHECK(image_call("image:create", 0)->modifier ==
         PAN_WDDM_SHARED_MOD_LINEAR);
   CHECK(image_call("image:destroy", 0) == NULL);
   destroy_heap_and_resource(heap_mem, resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* 29b. 开发板实测的提交纹理：运行时交来的隐含堆 Flags=0xa6（带
 *      D3D12DDI_HEAP_FLAG_0115_IMPLICIT 0x80）、ByteSize=327680，资源 256×256
 *      R8G8B8A8_UNORM、Flags=0x11。描述块原样记下 0xa6，并通过建方自己的开方
 *      核对，跨 API 位置上（三位都置）。 */
static void
case_plan_texture_board_implicit_heap(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(327680, 0xa6);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(256, 256, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x11);
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   prepare();
   d3d12_fake_backend_set_image_query_result(262144, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR, true);
   memset(tuned_plane_size, 0, sizeof(tuned_plane_size));
   memset(tuned_plane_row_pitch, 0, sizeof(tuned_plane_row_pitch));
   memset(tuned_plane_array_pitch, 0, sizeof(tuned_plane_array_pitch));
   tuned_plane_size[0] = 262144u;
   tuned_plane_row_pitch[0] = 1024u;
   tuned_plane_array_pitch[0] = 262144u;
   install_tuned_backend();
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) != NULL);
   CHECK(recorded_desc()->heap_flags == 0xa6u);
   CHECK(recorded_desc()->heap_byte_size == 327680u);
   CHECK(recorded_desc()->resource_flags == 0x11u);
   CHECK(recorded_desc()->flags ==
         (PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
          PAN_WDDM_SHARED_DESC_F_HEAD_VALID |
          PAN_WDDM_SHARED_DESC_F_CROSS_API));
   check_desc_valid(327680u);
   destroy_heap_and_resource(heap_mem, resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* 30. 计划算不出的一例：后端交回的修饰符两个前端共用的布局函数不认，也不是线性
 *     或 ARM 修饰符（表外修饰符改写的布局类别 4 自核同样不收）——描述块只写堆
 *     一段（不置 HAS_RESOURCE），资源按普通掩码照建。 */
static void
case_plan_texture_plan_fails(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0x2);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(64, 64, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x10);
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   prepare();
   d3d12_fake_backend_set_image_query_result(8448, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   /* 不是线性、u-interleaved 或 AFBC 的修饰符：布局函数拒绝这一条，计划算不出。 */
   d3d12_fake_backend_set_image_query_layout(0xDEAD000000000000ull, true);
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   /* 描述块不带资源（打开方按"描述块不带资源"拒绝）；堆对象的共享记录也是空。 */
   CHECK(recorded_desc()->magic == PAN_WDDM_SHARED_DESC_MAGIC);
   CHECK((recorded_desc()->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) == 0);
   CHECK(recorded_desc()->heap_byte_size == 65536u);
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) == NULL);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   /* 普通掩码建图像（不走显式修饰符路线），图像不拆。 */
   CHECK(image_call("image:create", 0) != NULL);
   CHECK(image_call("image:create", 0)->layout_mask !=
         D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER);
   CHECK(image_call("image:destroy", 0) == NULL);
   CHECK(sink_count("the shared description carries no resource") == 1);
   CHECK(sink_contains("is not linear or an ARM modifier"));
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();
}

/* 31. 计划算不出的另一例：后端的图像查询直接回失败——描述块同样只写堆一段，
 *     资源照建。 */
static void
case_plan_texture_query_fails(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0x2);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(64, 64, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x10);
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   prepare();
   install_tuned_backend();
   tuned_query_real = tuned_backend.image_query;
   tuned_query_fail_left = 1;
   tuned_backend.image_query = tuned_image_query_fails;
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   CHECK(recorded_desc()->magic == PAN_WDDM_SHARED_DESC_MAGIC);
   CHECK((recorded_desc()->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) == 0);
   CHECK(recorded_desc()->heap_byte_size == 65536u);
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) == NULL);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   CHECK(image_call("image:create", 0) != NULL);
   CHECK(image_call("image:create", 0)->layout_mask !=
         D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER);
   CHECK(image_call("image:destroy", 0) == NULL);
   CHECK(sink_count("the image query failed") == 1);
   CHECK(sink_count("the shared description carries no resource") == 1);
   destroy_heap_and_resource(heap_mem, resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* ---- 显式修饰符的判定（计划先问后端那一节） -------------------------------- */

/* 一个显式修饰符不能用的形状（开发板实测的四种原因）：建成功、描述块不带资源、
 * 堆对象的共享记录为空、没有显式修饰符掩码的查询与建立、原因行一次。
 * modifier 非 0 时换上查询交回的修饰符；0 表示按格式取缺省值。 */
static void
check_explicit_unusable(D3D12DDI_RESOURCE_TYPE type, unsigned width,
                        unsigned height, unsigned depth_or_layers,
                        DXGI_FORMAT dxgi, unsigned flags, unsigned samples,
                        unsigned heap_flags, uint64_t modifier,
                        const char *reason)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, heap_flags);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(width, height, 0, 1, dxgi, flags);
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   res_desc.ResourceType = type;
   res_desc.DepthOrArraySize = depth_or_layers;
   res_desc.SampleDesc.Count = samples;

   prepare();
   if (modifier != 0)
      d3d12_fake_backend_set_image_query_layout(modifier, true);
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) == NULL);
   CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   CHECK(recorded_desc()->magic == PAN_WDDM_SHARED_DESC_MAGIC);
   CHECK((recorded_desc()->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) == 0);
   CHECK(!image_calls_use_explicit_mask());
   /* 计划那一次查询与建立那一次查询都在普通掩码上。 */
   CHECK(image_call("image:query", 0) != NULL);
   CHECK(image_call("image:query", 0)->layout_mask !=
         D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER);
   CHECK(sink_count(reason) == 1);
   CHECK(sink_contains("the shared plan does not use an explicit modifier"));

   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();
}

/* 32. 二维单采样颜色纹理仍用不了显式修饰符的原因：AFBC 带存储用途。修饰符不在
 *     可共享布局表内的不在这一组：它写布局类别 4，不发显式修饰符一问（见第 18e
 *     组）；一维、三维与多采样同样走布局类别 4（见第 7b 组）。 */
static void
case_plan_texture_explicit_unusable(void)
{
   check_explicit_unusable(D3D12DDI_RT_TEXTURE2D, 64, 64, 1,
                           DXGI_FORMAT_R8G8B8A8_UNORM, 0x80, 1, 0x2,
                           PAN_WDDM_SHARED_MOD_AFBC_0X51,
                           "a storage image cannot use AFBC");
}

/* 33. 同一形状连建两次：原因行仍只有一次（同一原因只写第一次）。形状取第 32 组
 *     的存储用途 AFBC 0x51。 */
static void
case_plan_texture_explicit_reason_once(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0x2);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(64, 64, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x80);
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;
   int i;

   prepare();
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_AFBC_0X51,
                                             true);
   for (i = 0; i < 2; i++) {
      memset(heap_mem, 0, sizeof(heap_mem));
      memset(resource_mem, 0, sizeof(resource_mem));
      rec_alloc.called = 0;
      memset(&hrt, 0, sizeof(hrt));
      hrt.handle = (void *)TEST_RT_RESOURCE;

      hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                    resource_mem);
      CHECK(hr == S_OK);
      CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
      CHECK((recorded_desc()->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) == 0);
      CHECK(!image_calls_use_explicit_mask());
      destroy_heap_and_resource(heap_mem, resource_mem);
   }
   CHECK(sink_count("a storage image cannot use AFBC") == 1);
   check_allocations();
}

/* 34. 判定为能用的四种形状：二维数组、立方、9 级 mip 与 BC1 压缩格式。期望按
 *     PanVK 的条件定（回执列出依据）：数组与 mip 是线性、单采样、二维，显式
 *     修饰符只是列表装法，层距与 mip 不受限；立方与 BC1 由 PanVK 选出 AFBC 与
 *     16x16 交错，两条资格都不收多平面与块文本视图兼容位之外的限制，形状可建。
 *     这里只核计划一侧：描述块带资源、发出显式修饰符掩码的查询与建立，建成后
 *     的核对结果不在这里判。 */
static void
case_plan_texture_explicit_usable_shapes(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(256, 256, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x1);
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   /* 二维数组 256×256×4（渲染目标：RT/DS 堆）。 */
   prepare();
   heap_desc = texture_heap(65536, 0x20);
   res_desc.DepthOrArraySize = 4;
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR, true);
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;
   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK((recorded_desc()->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) != 0);
   CHECK(image_calls_use_explicit_mask());
   CHECK(d3d12_fake_backend_explicit_call(0) != NULL);
   CHECK(d3d12_fake_backend_explicit_call(0)->usable);
   destroy_heap_and_resource(heap_mem, resource_mem);

   /* 立方 256×256×6：PanVK 的普通掩码交回 AFBC（假后端按格式给 0x92）。0x92 不在
    * 可共享布局表内：不问显式修饰符，描述块写布局类别 4（D3D12 打开方按同一组
    * 参数重建，见第 18e 组），建图像仍走普通掩码，不发 0x40。 */
   prepare();
   heap_desc = texture_heap(65536, 0x20);
   res_desc.DepthOrArraySize = 6;
   res_desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x1;
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;
   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK((recorded_desc()->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) != 0);
   CHECK(recorded_desc()->layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
   CHECK(recorded_desc()->modifier == D3D12_FAKE_BACKEND_IMAGE_MODIFIER);
   CHECK(sink_contains("not in the shareable layout table; the shared "
                       "description uses the D3D12 rebuild layout"));
   CHECK(!image_calls_use_explicit_mask());
   CHECK(d3d12_fake_backend_explicit_call(0) == NULL);
   destroy_heap_and_resource(heap_mem, resource_mem);

   /* 9 级 mip 的线性纹理（只供着色器读：非 RT/DS 堆）。 */
   prepare();
   heap_desc = texture_heap(65536, 0x2);
   res_desc = texture_desc(256, 256, 0, 9, DXGI_FORMAT_R8G8B8A8_UNORM, 0x10);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR, true);
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;
   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK((recorded_desc()->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) != 0);
   CHECK(image_calls_use_explicit_mask());
   CHECK(d3d12_fake_backend_explicit_call(0) != NULL);
   CHECK(d3d12_fake_backend_explicit_call(0)->usable);
   destroy_heap_and_resource(heap_mem, resource_mem);

   /* BC1_UNORM 256×256：PanVK 交回 16x16 交错（假后端对压缩格式的缺省）。 */
   prepare();
   heap_desc = texture_heap(65536, 0x2);
   res_desc = texture_desc(256, 256, 0, 1, DXGI_FORMAT_BC1_UNORM, 0x10);
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;
   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK((recorded_desc()->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) != 0);
   CHECK(image_calls_use_explicit_mask());
   CHECK(d3d12_fake_backend_explicit_call(0) != NULL);
   CHECK(d3d12_fake_backend_explicit_call(0)->usable);
   destroy_heap_and_resource(heap_mem, resource_mem);

   check_allocations();
}

/* 35. 判定为能用但显式修饰符的查询失败：退回普通布局，资源照建，共享记录标成
 *     不可按布局打开，关键行写出 HRESULT 且只有一次。 */
static void
case_plan_texture_explicit_query_fails(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(262144, 0x2);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(256, 256, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x10);
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   prepare();
   d3d12_fake_backend_set_image_query_result(262144, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR, true);
   /* 只让显式修饰符掩码那一次查询失败（真正的显式修饰符查询，计划那一次正常）。 */
   d3d12_fake_backend_fail_image_query_mask(
      D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER, (long)E_FAIL);
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   /* 描述块已在建分配时交出，带资源；本驱动这一份记录标成不可按布局打开，
    * 建成后的核对因此不再进行。 */
   CHECK((recorded_desc()->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) != 0);
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) == NULL);
   /* 显式修饰符的查询一次、退回后普通掩码的查询一次、建立走普通掩码。 */
   CHECK(image_call_count("image:query") >= 2u);
   CHECK(image_call("image:query", 0)->layout_mask !=
         D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER);
   CHECK(image_call("image:create", 0) != NULL);
   CHECK(image_call("image:create", 0)->layout_mask !=
         D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER);
   CHECK(sink_count("the explicit-modifier query failed") == 1);
   CHECK(sink_contains("0x80004005"));
   CHECK(image_call("image:destroy", 0) == NULL);
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();
}

/* ---- 行主序描述的行距与片距（开发板第二次运行的那一行） --------------------- */

/* 一条带 ROW_MAJOR 的描述：计划、建图与建成后核对都调同一个求行距与片距的函数。
 * 查询交回的整幅大小取 image_size，建成图像的子资源按 tuned 的后端回答给出 mip 0
 * 的行距与片距（与计划同一个函数交出的值），因此核对通过、堆对象的共享记录仍可
 * 按布局打开、描述块过打开方的核对。layout 为空的是运行时按分配信息回答填回的
 * ROW_MAJOR：它按普通描述选布局，记录里只填行距，片距为 0。 */
static void
check_row_major_texture(unsigned width, unsigned height, DXGI_FORMAT dxgi,
                        unsigned flags,
                        const D3D12DDIARG_ROW_MAJOR_RESOURCE_LAYOUT *layout,
                        uint64_t image_size, uint64_t row_pitch,
                        uint64_t slice_pitch, uint64_t heap_size)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(heap_size, 0x2);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(width, height, 0, 1, dxgi, flags);
   D3D12DDI_HRTRESOURCE hrt;
   const struct d3d12_heap_shared *shared;
   HRESULT hr;

   res_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   res_desc.pRowMajorLayout = layout;

   prepare();
   d3d12_fake_backend_set_image_query_result(image_size, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR, true);
   memset(tuned_plane_size, 0, sizeof(tuned_plane_size));
   memset(tuned_plane_row_pitch, 0, sizeof(tuned_plane_row_pitch));
   memset(tuned_plane_array_pitch, 0, sizeof(tuned_plane_array_pitch));
   tuned_plane_size[0] = slice_pitch; /* 建出图像的片距（也是子资源的深度跨度） */
   tuned_plane_row_pitch[0] = (uint32_t)row_pitch;
   /* 一层含 mip 0 的字节数取查询交回的整幅大小：核对的整幅口径按它重算。 */
   tuned_plane_array_pitch[0] = image_size;
   install_tuned_backend();
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;

   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   CHECK((recorded_desc()->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) != 0);
   CHECK(recorded_desc()->row_pitch == row_pitch);
   CHECK(recorded_desc()->image_size == image_size);
   shared = d3d12_heap_shared((const struct d3d12_heap *)heap_mem);
   CHECK(shared != NULL);
   if (shared != NULL) {
      CHECK(shared->row_pitch == row_pitch);
      /* 片距只在应用显式交了布局表时记；运行时填回 ROW_MAJOR 的描述按普通描述
       * 建，记录里这一项为 0。 */
      CHECK(shared->slice_pitch == (layout != NULL ? slice_pitch : 0));
   }
   check_desc_valid(heap_size);
   /* 建成后核对通过：不写计划值与实际值不符的行，图像不拆。 */
   CHECK(!sink_contains("the shared plan asks"));
   CHECK(image_call("image:destroy", 0) == NULL);
   /* 带布局表时走显式线性（行距取 RowPitch）。不带布局表的 ROW_MAJOR 是运行时
    * 按分配信息回答填回的，计划按查询交回的线性修饰符把它记成显式修饰符路线，
    * 建图因此同样是显式修饰符。 */
   CHECK(image_call("image:create", 0) != NULL);
   CHECK(image_call("image:create", 0)->layout_mask ==
         D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER);

   destroy_heap_and_resource(heap_mem, resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* 36. 带 ROW_MAJOR 的五种输入。前四种不带布局表：描述里的 `ROW_MAJOR` 是运行时
 *     按分配信息回答填回的（第 1 种是开发板上收到的那一份描述：16×16
 *     R8G8B8A8、ResourceType=3、Width=16、Flags=0x10、Layout=1），按普通描述选
 *     布局，记录只填行距。行距是一行的字节数按 64 向上对齐、片距是行距 × 块行数：
 *     16×16 64/1024、100×50 448/22400、17×3 R8 64/192、256×256 BC1 512/32768；
 *     第五种是应用显式要的行主序，给了
 *     pRowMajorLayout {256,4096} 的 16×16 取 256/4096。 */
static void
case_plan_texture_row_major(void)
{
   /* 16×16 R8G8B8A8（开发板实测）：行距 64、片距 1024，整幅按 4 KiB 页尾
    * 对齐得 4096。 */
   check_row_major_texture(16, 16, DXGI_FORMAT_R8G8B8A8_UNORM, 0x10, NULL, 4096,
                           64, 1024, 65536);
   /* 100×50 R8G8B8A8：一行 400 按 64 对齐得 448，50 行是 22400（对齐 4 KiB
    * 得 24576）。 */
   check_row_major_texture(100, 50, DXGI_FORMAT_R8G8B8A8_UNORM, 0x10, NULL,
                           24576, 448, 22400, 65536);
   /* 17×3 R8：一行 17 按 64 对齐得 64，3 行是 192（对齐 4 KiB 得 4096）。 */
   check_row_major_texture(17, 3, DXGI_FORMAT_R8_UNORM, 0x10, NULL, 4096, 64,
                           192, 65536);
   /* 256×256 BC1：64 个 8 字节块是 512，64 个块行是 32768（已对齐 4 KiB）。 */
   check_row_major_texture(256, 256, DXGI_FORMAT_BC1_UNORM, 0x10, NULL, 32768,
                           512, 32768, 65536);
   /* 16×16 R8G8B8A8，运行时交了 pRowMajorLayout {RowPitch=256,
    * SlicePitch=4096}：建图与计划都取 256，片距 256 × 16 = 4096。 */
   {
      D3D12DDIARG_ROW_MAJOR_RESOURCE_LAYOUT layout = {
         .RowPitch = 256,
         .SlicePitch = 4096,
      };

      check_row_major_texture(16, 16, DXGI_FORMAT_R8G8B8A8_UNORM, 0x10,
                              &layout, 4096, 256, 4096, 65536);
   }
}

/* 37. 开发板上放在缓冲堆里的行主序纹理：共享堆与 65536 字节的跨适配器缓冲在同
 *     一次调用里建（堆 Flags=0x2e、CPUPageProperty=2，缓冲 Width=65536、
 *     Flags=0x90、Layout=1），之后把 16×16 R8G8B8A8 的行主序纹理放在这个堆里
 *     （堆描述为空）。堆上的共享记录描述的是缓冲（行距与片距为 0），不是这个
 *     纹理；核对不能拿它比，也不能把它标成不可打开。这一例不写计划行距
 *     为 0 的行，也不把缓冲的记录标成不可打开。 */
static void
case_plan_texture_row_major_placed(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 buffer_desc;
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(16, 16, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x10);
   D3D12DDI_HRTRESOURCE hrt;
   uint64_t placed_mem[96];
   HRESULT hr;

   prepare();
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = 65536;
   heap_desc.Alignment = 65536;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
   heap_desc.Flags = (D3D12DDI_HEAP_FLAGS)0x2e;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&buffer_desc, 0, sizeof(buffer_desc));
   buffer_desc.ResourceType = D3D12DDI_RT_BUFFER;
   buffer_desc.Width = 65536;
   buffer_desc.Height = 1;
   buffer_desc.DepthOrArraySize = 1;
   buffer_desc.MipLevels = 1;
   buffer_desc.Format = DXGI_FORMAT_UNKNOWN;
   buffer_desc.SampleDesc.Count = 1;
   buffer_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   buffer_desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x90;

   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;
   hr = create_heap_and_resource(&heap_desc, hrt, &buffer_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) != NULL);

   /* 放置同一个堆里的行主序纹理：堆描述为空，运行时堆资源句柄为空。 */
   sink_reset();
   res_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   memset(&placed_mem, 0, sizeof(placed_mem));
   memset(&hrt, 0, sizeof(hrt));
   hr = create_heap_and_resource(NULL, hrt, &res_desc, heap_mem, placed_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)placed_mem));
   /* 缓冲的记录仍是可按布局打开的，且不写计划值与实际值不符的行。 */
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) != NULL);
   CHECK(!sink_contains("the shared plan asks"));
   /* 先只拆放置的纹理，再拆缓冲与堆。 */
   destroy_heap_and_resource(NULL, placed_mem);
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();
}

/* 38. 开发板 -ebar 的 aliased_discard_compute：运行时的 CreateHeap 把堆与覆盖整个
 *     堆的缓冲在同一次调用里建（堆 ByteSize=65536、Flags=0x26、CPUPageProperty=0，
 *     缓冲 Width=65536、Flags=0x90、Layout=1），之后把 64×64、1 mip、单采样的
 *     D32_FLOAT 深度纹理（Flags=0x12、Layout=0）放在偏移 0（堆描述为空）。堆上的
 *     共享记录描述的是缓冲：它的修饰符为 0（与线性同值），但后端没有对这张深度
 *     纹理回答过"能否用显式修饰符"。纹理必须按普通掩码查询与建立，不发显式修饰符
 *     查询，不写"显式修饰符查询失败"的退回行，也不问后端（放置纹理没有自己的
 *     计划）；缓冲的记录保持可按布局打开。限制：缓冲记录的修饰符为 0 时若发显
 *     式修饰符查询，PanVK 会写 image query rejected 并失败；这一例按普通掩码查
 *     询与建立。 */
static void
case_plan_texture_depth_placed_in_buffer_heap(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 buffer_desc;
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(64, 64, 0, 1, DXGI_FORMAT_D32_FLOAT, 0x12);
   D3D12DDI_HRTRESOURCE hrt;
   uint64_t placed_mem[96];
   HRESULT hr;

   prepare();
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = 65536;
   heap_desc.Alignment = 65536;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = (D3D12DDI_HEAP_FLAGS)0x26;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&buffer_desc, 0, sizeof(buffer_desc));
   buffer_desc.ResourceType = D3D12DDI_RT_BUFFER;
   buffer_desc.Width = 65536;
   buffer_desc.Height = 1;
   buffer_desc.DepthOrArraySize = 1;
   buffer_desc.MipLevels = 1;
   buffer_desc.Format = DXGI_FORMAT_UNKNOWN;
   buffer_desc.SampleDesc.Count = 1;
   buffer_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   buffer_desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x90;

   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;
   hr = create_heap_and_resource(&heap_desc, hrt, &buffer_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) != NULL);

   /* 放置同一个堆里的深度纹理：堆描述为空，运行时堆资源句柄为空。 */
   sink_reset();
   memset(&placed_mem, 0, sizeof(placed_mem));
   memset(&hrt, 0, sizeof(hrt));
   hr = create_heap_and_resource(NULL, hrt, &res_desc, heap_mem, placed_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)placed_mem));
   /* 显式修饰符掩码的查询与建立都是 0 次，后端的"能否用"也没有被问。 */
   CHECK(!image_calls_use_explicit_mask());
   CHECK(d3d12_fake_backend_explicit_call_count() == 0);
   CHECK(image_call("image:query", 0) != NULL &&
         image_call("image:create", 0) != NULL &&
         image_call("image:create", 0)->layout_mask ==
            image_call("image:query", 0)->layout_mask);
   CHECK(!sink_contains("the explicit-modifier query failed"));
   /* 缓冲的记录不因放置的纹理而标成不可打开。 */
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) != NULL);
   destroy_heap_and_resource(NULL, placed_mem);
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();
}

/* 从第 first 条起的 `image:*` 调用里有没有用显式修饰符掩码（0x40）的。 */
static int
image_calls_use_explicit_mask_from(int first)
{
   int i;

   for (i = first; i < d3d12_fake_backend_image_call_count(); i++) {
      const struct d3d12_fake_backend_image_call *rec =
         d3d12_fake_backend_image_call(i);

      if (rec != NULL &&
          rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER)
         return 1;
   }
   return 0;
}

/* 39. 堆与 256×256 RGBA8 纹理同一次调用建（第 13 例的纹理：Flags=0x80，16x16
 *     交错，建成核对通过；堆 262144 字节、Flags=0x22，即
 *     NON_RT_DS_TEXTURES | RT_DS_TEXTURES，后面放置的渲染目标才收），后端答过"能用显式
 *     修饰符"，记录的 explicit_route 为真，纹理按显式修饰符建。之后在同一个堆里
 *     放置两张形状（类型、格式、宽高、层数、级数）与记录相同的纹理：一张 Flags
 *     不同（0x81），一张采样数不同（4 重采样，Flags=0x81）。共享记录不记 SampleDesc
 *     与 Flags，后端也没有对这两张回答过，
 *     它们只能按普通掩码查询与建立：显式修饰符掩码的调用为 0 次，后端的"能否用"
 *     不再被问，记录保持可按布局打开，不写计划值与实际值不符的行。限制：记录若按形状认作"就是这个资源"，两张都会按记录的修饰符发显式修饰符查询。 */
static void
case_plan_texture_same_shape_placed(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(262144, 0x22);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(256, 256, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x80);
   D3D12DDIARG_CREATERESOURCE_0109 placed_desc[2];
   D3D12DDI_HRTRESOURCE hrt;
   uint64_t placed_mem[96];
   unsigned k;
   HRESULT hr;

   prepare();
   d3d12_fake_backend_set_image_query_result(
      262144, 4096, D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 1);
   d3d12_fake_backend_set_image_query_layout(
      PAN_WDDM_SHARED_MOD_U_INTERLEAVED, true);
   /* 256×256 R8G8B8A8 的真实值：内部 tile 行距 16384、总长 262144；前面用例
    * 留下的层距等先清零。 */
   memset(tuned_plane_size, 0, sizeof(tuned_plane_size));
   memset(tuned_plane_row_pitch, 0, sizeof(tuned_plane_row_pitch));
   memset(tuned_plane_array_pitch, 0, sizeof(tuned_plane_array_pitch));
   tuned_plane_size[0] = 262144u;
   tuned_plane_row_pitch[0] = 16384u;
   install_tuned_backend();
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;
   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   /* 与堆一起建的那张走显式修饰符路线（前提成立，后面两张的对比才有意义）。 */
   CHECK(image_calls_use_explicit_mask());
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) != NULL);
   if (d3d12_heap_shared((const struct d3d12_heap *)heap_mem) == NULL) {
      destroy_heap_and_resource(heap_mem, resource_mem);
      dev_mem.backend = d3d12_fake_backend_table();
      return;
   }
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem)->explicit_route);

   placed_desc[0] = res_desc;
   placed_desc[0].Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x81;
   placed_desc[1] = res_desc;
   placed_desc[1].Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x81;
   placed_desc[1].SampleDesc.Count = 4;

   for (k = 0; k < 2; k++) {
      const int explicit_before = d3d12_fake_backend_explicit_call_count();
      const int calls_before = d3d12_fake_backend_image_call_count();

      sink_reset();
      memset(&placed_mem, 0, sizeof(placed_mem));
      memset(&hrt, 0, sizeof(hrt));
      hr = create_heap_and_resource(NULL, hrt, &placed_desc[k], heap_mem,
                                    placed_mem);
      CHECK(hr == S_OK);
      CHECK(d3d12_resource_is_created((struct d3d12_resource *)placed_mem));
      CHECK(d3d12_fake_backend_image_call_count() > calls_before);
      CHECK(!image_calls_use_explicit_mask_from(calls_before));
      CHECK(d3d12_fake_backend_explicit_call_count() == explicit_before);
      CHECK(!sink_contains("the explicit-modifier query failed"));
      CHECK(!sink_contains("the shared plan asks"));
      /* 记录仍是与堆一起建的那张的，可按布局打开。 */
      CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) != NULL);
      destroy_heap_and_resource(NULL, placed_mem);
   }

   destroy_heap_and_resource(heap_mem, resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* ---- 打开方 ---------------------------------------------------------------- */

/* 打开的实参取开发板实测的两个相邻句柄（hAllocation=0x40000740、
 * hResource=0x40000741，docs/d3d12/memory/heaps/testing.md）。拿到的分配在另一个
 * 进程里是新的句柄，单测只按这两个值核对前端原样转交。 */
#define TEST_OPEN_HALLOCATION 0x40000740u
#define TEST_OPEN_HKM 0x40000741u
/* 运行时为这次打开给的堆资源句柄（hRTHeap）：运行时私有内存里的一个对象，单测
 * 取一个非空的值，只核对堆销毁时原样交回 pfnDeallocateCb。 */
#define TEST_OPEN_HRT ((HANDLE)(uintptr_t)0x5a5a0740u)

static unsigned char open_priv[PAN_WDDM_SHARED_PRIV_BYTES];
static RKG_ALLOC_PRIV2 open_alloc_priv;
static uint64_t open_heap_mem[96];
static uint64_t open_resource_mem[96];

/* 把创建方算出的资源级私有数据与分配私有数据取成一次打开的两级私有数据（描述块
 * 原样，另一进程的打开方读到的就是它）。堆与资源描述取开发板实测的形状。 */
static void
build_open_priv(const D3D12DDIARG_CREATEHEAP_0001 *heap_desc,
                const D3D12DDIARG_CREATERESOURCE_0109 *resource_desc)
{
   struct d3d12_shared_plan plan;
   D3D12DDI_HRTRESOURCE hrt;

   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)TEST_RT_RESOURCE;
   memset(&plan, 0, sizeof(plan));
   CHECK(d3d12_shared_plan_create(&dev_mem, heap_desc, hrt, resource_desc,
                                  &plan) == S_OK);
   CHECK(plan.active);
   memcpy(open_priv, plan.priv, sizeof(open_priv));
   d3d12_heap_alloc_priv2(heap_desc, &open_alloc_priv);
}

/* 一次 pfnOpenHeapAndResource：两级私有数据、分配句柄、内核资源句柄、分配个数与
 * 受保护会话都由调用方给；heap_memory 或 resource_memory 为空时对应对象为空。 */
static HRESULT
open_heap_and_resource(const void *resource_priv, size_t resource_priv_size,
                       const void *allocation_priv, size_t allocation_priv_size,
                       D3DKMT_HANDLE h_allocation, D3DKMT_HANDLE h_km,
                       unsigned num_allocations,
                       D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session,
                       void *heap_memory, void *resource_memory)
{
   D3DDDI_OPENALLOCATIONINFO info;
   D3D12DDIARG_OPENHEAP_0003 desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;
   D3D12DDI_HRTRESOURCE hRTHeap;

   memset(&info, 0, sizeof(info));
   info.hAllocation = h_allocation;
   info.pPrivateDriverData = (const void *)allocation_priv;
   info.PrivateDriverDataSize = (UINT)allocation_priv_size;

   memset(&desc, 0, sizeof(desc));
   desc.NumAllocations = num_allocations;
   desc.pOpenAllocationInfo = &info;
   desc.hKMResource.handle = h_km;
   desc.pPrivateDriverData = (void *)resource_priv;
   desc.PrivateDriverDataSize = (UINT)resource_priv_size;
   desc.InitialResourceState = (D3D12DDI_RESOURCE_STATES)0;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_memory;
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = resource_memory;
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   hRTHeap.handle = TEST_OPEN_HRT;
   return core_table.pfnOpenHeapAndResource(make_device(), &desc, hHeap,
                                            hRTHeap, session, hResource);
}

/* 打开的堆销毁之后：核心层只收到一次 pfnDeallocateCb，只给打开时运行时给的堆资源
 * 句柄、句柄表为空，运行时收下（两项都给时回 E_INVALIDARG）；没有 pfnAllocateCb。 */
static void
check_open_closed(void)
{
   const struct d3d12_fake_rt_allocation *dealloc;

   CHECK(d3d12_fake_rt_allocation_count(&rt) == 1);
   dealloc = d3d12_fake_rt_allocation(&rt, 0);
   CHECK(dealloc != NULL && strcmp(dealloc->name, "pfnDeallocateCb") == 0);
   CHECK(dealloc != NULL && dealloc->hr == S_OK);
   CHECK(dealloc != NULL && dealloc->reject_reason == NULL);
   CHECK(dealloc != NULL && dealloc->resource == TEST_OPEN_HRT);
   CHECK(dealloc != NULL && dealloc->num_allocations == 0);
   CHECK(dealloc != NULL && dealloc->allocation == 0);
}

static D3D12DDI_HPROTECTEDRESOURCESESSION_0030
no_session(void)
{
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;

   memset(&session, 0, sizeof(session));
   return session;
}

/* 一次打开的拒绝之后：运行时给的堆私有内存为零值，堆对象没有建出。哨兵在调用
 * 之前由用例用 0xCD 填满，驱动漏清时这里会失败。 */
#define CHECK_OPEN_MEM_ZERO()                                                  \
   do {                                                                        \
      CHECK(memory_all_zero(open_heap_mem, d3d12_heap_private_size()));        \
      CHECK(!d3d12_heap_is_created((struct d3d12_heap *)open_heap_mem));       \
   } while (0)

static unsigned
memory_call_count(const char *name)
{
   int i;
   unsigned n = 0;

   for (i = 0; i < d3d12_fake_backend_memory_call_count(); i++) {
      const struct d3d12_fake_backend_memory_call *rec =
         d3d12_fake_backend_memory_call(i);

      if (rec != NULL && strcmp(rec->name, name) == 0)
         n++;
   }
   return n;
}

static const struct d3d12_fake_backend_memory_call *
memory_call(const char *name, unsigned nth)
{
   int i;

   for (i = 0; i < d3d12_fake_backend_memory_call_count(); i++) {
      const struct d3d12_fake_backend_memory_call *rec =
         d3d12_fake_backend_memory_call(i);

      if (rec != NULL && strcmp(rec->name, name) == 0) {
         if (nth == 0)
            return rec;
         nth--;
      }
   }
   return NULL;
}

/* 15. 打开只建堆（开发板实测的 262144 字节共享堆）：借来的分配经 memory_open
 *     打开，整块 VkBuffer 建一次并登记；销毁放掉内存对象，再按 hRTHeap 调一次
 *     pfnDeallocateCb 关本进程的这次打开。 */
static void
case_open_heap_only(void)
{
   D3D12DDIARG_OPENHEAP_0003 calc_args;
   D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes;
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session = no_session();
   D3D12DDI_HHEAP hHeap;
   struct d3d12_heap *heap;
   void *map = NULL;
   HRESULT hr;

   prepare();
   board_shared_heap_desc(&heap_desc);
   build_open_priv(&heap_desc, NULL);

   memset(&calc_args, 0, sizeof(calc_args));
   calc_args.NumAllocations = 1;
   sizes = core_table.pfnCalcPrivateOpenedHeapAndResourceSizes(
      make_device(), &calc_args, session);
   CHECK(sizes.Heap == (SIZE_T)d3d12_heap_private_size());
   CHECK(sizes.Resource == (SIZE_T)d3d12_resource_private_size());

   memset(open_heap_mem, 0, sizeof(open_heap_mem));
   hr = open_heap_and_resource(
      open_priv, sizeof(open_priv), &open_alloc_priv, sizeof(open_alloc_priv),
      TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1, session, open_heap_mem, NULL);
   CHECK(hr == S_OK);

   heap = (struct d3d12_heap *)open_heap_mem;
   CHECK(d3d12_heap_is_created(heap));
   CHECK(d3d12_heap_is_opened(heap));
   CHECK(d3d12_heap_byte_size(heap) == 262144u);
   CHECK(d3d12_heap_allocation(heap) == TEST_OPEN_HALLOCATION);
   CHECK(d3d12_heap_shared(heap) == NULL);
   CHECK(d3d12_heap_backend_buffer(heap) != NULL);

   /* memory_open 收到的是 RKG_ALLOC_PRIV2.Size、对齐 65536、DEVICE_LOCAL，私有
    * 标志带 NO_CPU_VISIBLE，因此不给 CPU 映射。 */
   CHECK(memory_call_count("memory:open") == 1);
   CHECK(memory_call("memory:open", 0)->h_allocation == TEST_OPEN_HALLOCATION);
   CHECK(memory_call("memory:open", 0)->size == 262144u);
   CHECK(memory_call("memory:open", 0)->alignment == 65536u);
   CHECK(memory_call("memory:open", 0)->vk_memory_properties ==
         D3D12_HEAP_VK_MEMORY_DEVICE_LOCAL);
   CHECK(memory_call("memory:open", 0)->no_mmap == true);
   CHECK(memory_call_count("buffer:create") == 1);
   CHECK(memory_call("buffer:create", 0)->offset == 0u);
   CHECK(memory_call("buffer:create", 0)->size == 262144u);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);

   /* 打开的堆按记下的 CPUPageProperty 走现有判定：NOT_AVAILABLE 拒绝映射。 */
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = open_heap_mem;
   CHECK(core_table.pfnMapHeap(make_device(), hHeap, &map) == E_INVALIDARG);
   CHECK(sink_contains("CPUPageProperty"));

   /* 销毁：放内存对象，再关本进程的这次打开（创建方的分配不拆，不计入分配
    * 计数）。 */
   destroy_heap_and_resource(open_heap_mem, NULL);
   CHECK(memory_call_count("memory:free") == 1);
   check_open_closed();
   check_allocations();
}

/* 16. 打开提交缓冲（开发板实测的 262144 字节缓冲）：缓冲在偏移 0 上，地址等于堆
 *     地址，宽度取描述块。 */
static void
case_open_buffer(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 res_desc;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session = no_session();
   struct d3d12_resource *resource;
   struct d3d12_heap *heap;
   const struct d3d12_fake_backend_owner_call *owner;
   uint64_t buffer_offset = 1;
   void *buffer;
   HRESULT hr;

   prepare();
   board_shared_heap_desc(&heap_desc);
   board_shared_buffer_desc(&res_desc);
   build_open_priv(&heap_desc, &res_desc);

   memset(open_heap_mem, 0, sizeof(open_heap_mem));
   memset(open_resource_mem, 0, sizeof(open_resource_mem));
   hr = open_heap_and_resource(
      open_priv, sizeof(open_priv), &open_alloc_priv, sizeof(open_alloc_priv),
      TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1, session, open_heap_mem,
      open_resource_mem);
   CHECK(hr == S_OK);

   heap = (struct d3d12_heap *)open_heap_mem;
   resource = (struct d3d12_resource *)open_resource_mem;
   CHECK(d3d12_heap_is_opened(heap));
   CHECK(d3d12_resource_is_created(resource));
   CHECK(d3d12_resource_offset(resource) == 0u);
   CHECK(d3d12_resource_size(resource) == 262144u);
   CHECK(d3d12_resource_address(resource) == d3d12_heap_address(heap));
   CHECK(d3d12_resource_allocation(resource) == TEST_OPEN_HALLOCATION);
   CHECK(d3d12_resource_desc(resource)->Width == 262144u);
   CHECK(memory_call_count("memory:open") == 1);
   CHECK(memory_call_count("buffer:create") == 1);

   buffer = d3d12_resource_backend_buffer(resource, &buffer_offset);
   CHECK(buffer != NULL && buffer == d3d12_heap_backend_buffer(heap));
   CHECK(buffer_offset == 0u);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);

   /* 打开出的缓冲按提交资源处理：堆的这块分配的属主先由建堆入口设成堆句柄，缓冲
    * 打开之后改为这条打开出的资源的驱动句柄。 */
   CHECK(d3d12_fake_backend_owner_call_count() == 2);
   owner = d3d12_fake_backend_owner_call(1);
   CHECK(owner != NULL && owner->memory == d3d12_heap_memory(heap));
   CHECK(owner != NULL && owner->owner == (uint64_t)(uintptr_t)resource);

   destroy_heap_and_resource(open_heap_mem, open_resource_mem);
   CHECK(memory_call_count("memory:free") == 1);
   check_open_closed();
   check_allocations();

   /* 65536 字节的提交缓冲：同样在偏移 0 上，地址等于堆地址。 */
   {
      D3D12DDIARG_CREATEHEAP_0001 heap_65536 = texture_heap(65536, 0x26);
      D3D12DDIARG_CREATERESOURCE_0109 res_65536;

      board_shared_buffer_desc(&res_65536);
      res_65536.Width = 65536;
      prepare();
      build_open_priv(&heap_65536, &res_65536);
      memset(open_heap_mem, 0, sizeof(open_heap_mem));
      memset(open_resource_mem, 0, sizeof(open_resource_mem));
      hr = open_heap_and_resource(
         open_priv, sizeof(open_priv), &open_alloc_priv,
         sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1,
         no_session(), open_heap_mem, open_resource_mem);
      CHECK(hr == S_OK);
      heap = (struct d3d12_heap *)open_heap_mem;
      resource = (struct d3d12_resource *)open_resource_mem;
      CHECK(d3d12_resource_offset(resource) == 0u);
      CHECK(d3d12_resource_size(resource) == 65536u);
      CHECK(d3d12_resource_address(resource) == d3d12_heap_address(heap));
      destroy_heap_and_resource(open_heap_mem, open_resource_mem);
      CHECK(memory_call_count("memory:free") == 1);
      check_open_closed();
      check_allocations();
   }
}

/* PanVK 导出 256 KiB 非专用设备本地内存时写的资源级私有数据：头部 56 字节全 0；
 * 描述块的堆字段 ByteSize=262144、Alignment=65536、L0、NOT_AVAILABLE；
 * with_buffer 为真时 heap_flags=0x26 并带一块覆盖整个堆的缓冲（Width=262144、
 * Flags=0x90、ROW_MAJOR，与运行时建 ID3D12Heap 时连带的缓冲同一组字段），为假时
 * 是只有堆的描述块（heap_flags=0）。flags 带 PanVK 的 VK_EXPORT，reserved 为 0，
 * 缓冲的 buffer_byte_size 记 262144。分配私有数据取开发板实测的 alloc_flags=0x0、
 * alloc_size=262144。 */
static void
build_panvk_export_priv(bool with_buffer)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(262144, 0x26);
   struct pan_wddm_shared_desc desc;

   memset(&desc, 0, sizeof(desc));
   desc.magic = PAN_WDDM_SHARED_DESC_MAGIC;
   desc.version = PAN_WDDM_SHARED_DESC_VERSION;
   desc.size = (uint16_t)sizeof(desc);
   desc.heap_byte_size = 262144;
   desc.heap_alignment = 65536;
   desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   desc.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
   desc.flags = PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   if (with_buffer) {
      desc.flags |= PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE;
      desc.heap_flags = 0x26u;
      desc.resource_type = PAN_WDDM_SHARED_RT_BUFFER;
      desc.width = 262144;
      desc.buffer_byte_size = 262144;
      desc.height = 1;
      desc.depth_or_array_size = 1;
      desc.mip_levels = 1;
      desc.sample_count = 1;
      desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;
      desc.resource_flags = 0x90u;
   }
   CHECK(pan_wddm_shared_priv_pack(NULL, &desc, open_priv, sizeof(open_priv)));
   d3d12_heap_alloc_priv2(&heap_desc, &open_alloc_priv);
   open_alloc_priv.Base.Flags = 0;
}

/* 16b. 打开 PanVK 导出的堆（OpenSharedHandle(ID3D12Heap)）：运行时给了资源私有
 *      内存。带覆盖整个堆的缓冲时堆与缓冲都在偏移 0 上建出；只有堆的旧写法按
 *      "描述块不带资源"拒绝，回 E_OUTOFMEMORY 并写一次原因（开发板实测的拒绝行）。 */
static void
case_open_panvk_export(void)
{
   struct d3d12_resource *resource;
   struct d3d12_heap *heap;
   HRESULT hr;
   int i;

   prepare();
   build_panvk_export_priv(true);
   memset(open_heap_mem, 0, sizeof(open_heap_mem));
   memset(open_resource_mem, 0, sizeof(open_resource_mem));
   hr = open_heap_and_resource(
      open_priv, sizeof(open_priv), &open_alloc_priv, sizeof(open_alloc_priv),
      TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1, no_session(), open_heap_mem,
      open_resource_mem);
   CHECK(hr == S_OK);
   heap = (struct d3d12_heap *)open_heap_mem;
   resource = (struct d3d12_resource *)open_resource_mem;
   CHECK(d3d12_heap_is_opened(heap));
   CHECK(d3d12_heap_byte_size(heap) == 262144u);
   CHECK(d3d12_heap_backend_buffer(heap) != NULL);
   CHECK(d3d12_resource_is_created(resource));
   CHECK(d3d12_resource_offset(resource) == 0u);
   CHECK(d3d12_resource_size(resource) == 262144u);
   CHECK(d3d12_resource_address(resource) == d3d12_heap_address(heap));
   /* 分配私有标志不带 NO_CPU_VISIBLE：PanVK 导出的设备本地内存照建 CPU 映射。 */
   CHECK(memory_call_count("memory:open") == 1);
   CHECK(memory_call("memory:open", 0)->no_mmap == false);
   CHECK(!sink_contains("opened heap rejected"));
   destroy_heap_and_resource(open_heap_mem, open_resource_mem);
   CHECK(memory_call_count("memory:free") == 1);
   check_allocations();

   prepare();
   build_panvk_export_priv(false);
   for (i = 0; i < 2; i++) {
      memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
      CHECK(open_heap_and_resource(
               open_priv, sizeof(open_priv), &open_alloc_priv,
               sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM,
               1, no_session(), open_heap_mem, open_resource_mem) ==
            E_OUTOFMEMORY);
      CHECK_OPEN_MEM_ZERO();
   }
   CHECK(sink_count("the open gave resource private memory but the description "
                    "block carries no resource") == 1);
   CHECK(memory_call_count("memory:open") == 0);
   check_allocations();
}

/* 16c. 打开 Vulkan 导出的分配时核本进程的运行时：第一次写一行装载的
 *      D3D12Core.dll（路径、版本、在不在版本表内）；运行时没交资源私有内存（按
 *      堆打开、不带资源）时写一次原因行，带两边的取值与运行时版本，打开仍然成功。
 *      版本取开发板 System32\D3D12Core.dll 的 10.0.26100.9457（核实）、驱动包里的
 *      Agility 运行时 1.620.2.0（表外）、修订号加 1 的 10.0.26100.9458（同族未
 *      核实）与"没有装载"四种。 */
static void
case_open_panvk_export_runtime(void)
{
   static const struct pan_wddm_rt_version board = {
      .found = true, .ms = 0x000A0000u, .ls = 0x65F424F1u,
      .path = "C:\\Windows\\System32\\D3D12Core.dll",
   };
   static const struct pan_wddm_rt_version agility = {
      .found = true, .ms = 0x0001026Cu, .ls = 0x00020000u,
      .path = "C:\\rock5t\\D3D12\\D3D12Core.dll",
   };
   static const struct pan_wddm_rt_version same_family = {
      .found = true, .ms = 0x000A0000u, .ls = 0x65F424F2u,
      .path = "C:\\Windows\\System32\\D3D12Core.dll",
   };
   static const struct pan_wddm_rt_version not_loaded = {
      .found = false, .failed_step = "GetModuleHandleW", .error = 126,
   };
   static const char mismatch[] =
      "description resource_type=1, runtime hResource=NULL: the description "
      "block is a heap with a buffer over it exported by Vulkan, the runtime "
      "opened a heap without the buffer; runtime private data format may "
      "differ (D3D12Core 10.0.26100.9457)";
   int i;

   pan_wddm_rt_version_set_for_test(PAN_WDDM_RT_VERSION_LOADED, &board);

   /* 运行时交了资源私有内存：只写版本行 */
   prepare();
   build_panvk_export_priv(true);
   memset(open_heap_mem, 0, sizeof(open_heap_mem));
   memset(open_resource_mem, 0, sizeof(open_resource_mem));
   CHECK(open_heap_and_resource(
            open_priv, sizeof(open_priv), &open_alloc_priv,
            sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1,
            no_session(), open_heap_mem, open_resource_mem) == S_OK);
   CHECK(sink_count("memory exported by Vulkan is opened by D3D12Core.dll "
                    "\"C:\\Windows\\System32\\D3D12Core.dll\" 10.0.26100.9457 "
                    "(ms=0x000a0000 ls=0x65f424f1), in the verified table of "
                    "the runtime private data format: ARM64X "
                    "10.0.26100.9457") == 1);
   CHECK(!sink_contains("runtime hResource=NULL"));
   destroy_heap_and_resource(open_heap_mem, open_resource_mem);
   check_allocations();

   /* 运行时只按堆打开、不交资源：两次打开都成功，原因行与版本行各一次 */
   prepare();
   build_panvk_export_priv(true);
   for (i = 0; i < 2; i++) {
      memset(open_heap_mem, 0, sizeof(open_heap_mem));
      CHECK(open_heap_and_resource(
               open_priv, sizeof(open_priv), &open_alloc_priv,
               sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1,
               no_session(), open_heap_mem, NULL) == S_OK);
      CHECK(d3d12_heap_is_opened((struct d3d12_heap *)open_heap_mem));
      destroy_heap_and_resource(open_heap_mem, NULL);
   }
   CHECK(sink_count(mismatch) == 1);
   CHECK(sink_count("memory exported by Vulkan is opened by D3D12Core.dll") ==
         1);
   check_allocations();

   /* Agility 运行时：版本不在表内 */
   pan_wddm_rt_version_set_for_test(PAN_WDDM_RT_VERSION_LOADED, &agility);
   prepare();
   build_panvk_export_priv(true);
   memset(open_heap_mem, 0, sizeof(open_heap_mem));
   memset(open_resource_mem, 0, sizeof(open_resource_mem));
   CHECK(open_heap_and_resource(
            open_priv, sizeof(open_priv), &open_alloc_priv,
            sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1,
            no_session(), open_heap_mem, open_resource_mem) == S_OK);
   CHECK(sink_count("\"C:\\rock5t\\D3D12\\D3D12Core.dll\" 1.620.2.0 "
                    "(ms=0x0001026c ls=0x00020000), not in the verified "
                    "table") == 1);
   CHECK(!sink_contains("same family"));
   destroy_heap_and_resource(open_heap_mem, open_resource_mem);

   /* 同族未核实的修订号（开发板版本的修订号加 1）：仍写"不在表内"，另接同族的
    * 那一行；打开照样成功 */
   pan_wddm_rt_version_set_for_test(PAN_WDDM_RT_VERSION_LOADED, &same_family);
   prepare();
   build_panvk_export_priv(true);
   memset(open_heap_mem, 0, sizeof(open_heap_mem));
   memset(open_resource_mem, 0, sizeof(open_resource_mem));
   CHECK(open_heap_and_resource(
            open_priv, sizeof(open_priv), &open_alloc_priv,
            sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1,
            no_session(), open_heap_mem, open_resource_mem) == S_OK);
   CHECK(sink_count("10.0.26100.9458 (ms=0x000a0000 ls=0x65f424f2), not in the "
                    "verified table of the runtime private data format, same "
                    "family as ARM64X 10.0.26100.9457 (only the revision "
                    "differs)") == 1);
   destroy_heap_and_resource(open_heap_mem, open_resource_mem);

   /* 没有装载 D3D12Core.dll：写读不到的那一步 */
   pan_wddm_rt_version_set_for_test(PAN_WDDM_RT_VERSION_LOADED, &not_loaded);
   prepare();
   build_panvk_export_priv(true);
   memset(open_heap_mem, 0, sizeof(open_heap_mem));
   memset(open_resource_mem, 0, sizeof(open_resource_mem));
   CHECK(open_heap_and_resource(
            open_priv, sizeof(open_priv), &open_alloc_priv,
            sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1,
            no_session(), open_heap_mem, open_resource_mem) == S_OK);
   CHECK(sink_count("cannot be read (GetModuleHandleW failed, error=126)") ==
         1);
   destroy_heap_and_resource(open_heap_mem, open_resource_mem);
   check_allocations();

   pan_wddm_rt_version_set_for_test(PAN_WDDM_RT_VERSION_LOADED, NULL);
}

/* 17. 打开的拒绝：每条原因只写第一次，返回一律 E_OUTOFMEMORY，失败之后堆对象
 *     为零值、分配计数不变。 */
static void
case_open_rejections(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session = no_session();
   struct pan_wddm_shared_desc *desc;
   int i;

   prepare();
   board_shared_heap_desc(&heap_desc);
   build_open_priv(&heap_desc, NULL);

   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   session.pDrvPrivate = (void *)0x1;
   for (i = 0; i < 2; i++)
      CHECK(open_heap_and_resource(
               open_priv, sizeof(open_priv), &open_alloc_priv,
               sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM,
               1, session, open_heap_mem, NULL) == E_OUTOFMEMORY);
   CHECK(sink_count("the protected resource session") == 1);
   CHECK_OPEN_MEM_ZERO();

   for (i = 0; i < 2; i++)
      CHECK(open_heap_and_resource(
               open_priv, sizeof(open_priv), &open_alloc_priv,
               sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM,
               1, no_session(), NULL, NULL) == E_OUTOFMEMORY);
   CHECK(sink_count("the open heap private memory is NULL") == 1);

   /* NumAllocations 为 0 与 2 是同一原因（一次打开只有一条分配）。 */
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   for (i = 0; i < 2; i++)
      CHECK(open_heap_and_resource(
               open_priv, sizeof(open_priv), &open_alloc_priv,
               sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM,
               i == 0 ? 0u : 2u, no_session(), open_heap_mem, NULL) ==
            E_OUTOFMEMORY);
   CHECK(sink_count("an opened heap carries exactly one allocation") == 1);
   CHECK_OPEN_MEM_ZERO();

   /* 资源级私有数据为空与长度 55 是同一原因。 */
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   CHECK(open_heap_and_resource(
            NULL, 0, &open_alloc_priv, sizeof(open_alloc_priv),
            TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1, no_session(),
            open_heap_mem, NULL) == E_OUTOFMEMORY);
   CHECK(open_heap_and_resource(
            open_priv, 55, &open_alloc_priv, sizeof(open_alloc_priv),
            TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1, no_session(),
            open_heap_mem, NULL) == E_OUTOFMEMORY);
   CHECK(sink_count("the resource private data is shorter than the 56-byte "
                    "head") == 1);
   CHECK_OPEN_MEM_ZERO();

   /* 分配级私有数据长度 47（RKG_ALLOC_PRIV2 是 48 字节）。 */
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   CHECK(open_heap_and_resource(
            open_priv, sizeof(open_priv), &open_alloc_priv, 47,
            TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1, no_session(),
            open_heap_mem, NULL) == E_OUTOFMEMORY);
   CHECK(sink_count("the allocation private data is shorter than 48 bytes") ==
         1);
   CHECK_OPEN_MEM_ZERO();

   /* 描述块的魔数与堆大小两个字段各拒绝一次。 */
   desc = (struct pan_wddm_shared_desc *)(open_priv +
                                           PAN_WDDM_SHARED_HEAD_BYTES);
   desc->magic = 0;
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   CHECK(open_heap_and_resource(
            open_priv, sizeof(open_priv), &open_alloc_priv,
            sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1,
            no_session(), open_heap_mem, NULL) == E_OUTOFMEMORY);
   CHECK(sink_count("is not the D3D12 shared description block") == 1);
   CHECK_OPEN_MEM_ZERO();
   desc->magic = PAN_WDDM_SHARED_DESC_MAGIC;
   desc->heap_byte_size = 0x100000u;
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   CHECK(open_heap_and_resource(
            open_priv, sizeof(open_priv), &open_alloc_priv,
            sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1,
            no_session(), open_heap_mem, NULL) == E_OUTOFMEMORY);
   CHECK(sink_count("is larger than the allocation") == 1);
   CHECK_OPEN_MEM_ZERO();
   desc->heap_byte_size = 262144u;

   /* memory_open 失败注入：没有残留（堆未建出、没有放内存对象、没有分配回调）。 */
   d3d12_fake_backend_fail_memory_open(E_FAIL);
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   for (i = 0; i < 2; i++)
      CHECK(open_heap_and_resource(
               open_priv, sizeof(open_priv), &open_alloc_priv,
               sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM,
               1, no_session(), open_heap_mem, NULL) == E_OUTOFMEMORY);
   CHECK(sink_count("opening the borrowed allocation") == 1);
   CHECK(memory_call_count("memory:free") == 0);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);
   CHECK_OPEN_MEM_ZERO();
   d3d12_fake_backend_fail_memory_open(S_OK);
   check_allocations();
}

/* ---- 打开的纹理 ------------------------------------------------------------ */

/* 打开纹理用例的后端：包住假后端，抄下 image_create 与 image_query 交下的建图像
 * 参数（假后端的调用记录不记行距、平面偏移与层距，打开方的核对只能从这里看），
 * 子资源布局按用例给的表或两个前端共用的布局函数算出的布局回答。 */
static struct d3d12_device_backend open_backend;
static struct d3d12_image_params open_create_params;
static struct d3d12_image_params open_query_params;
static unsigned open_create_count;
static unsigned open_query_count;
static struct pan_image_layout open_sub_layout;
static bool open_sub_from_layout;
static uint64_t open_sub_row_pitch[2];
static uint64_t open_sub_size[2];
static uint64_t open_sub_offset[2];
static uint64_t open_sub_array_pitch[2];

static void
open_records_reset(void)
{
   memset(&open_create_params, 0, sizeof(open_create_params));
   memset(&open_query_params, 0, sizeof(open_query_params));
   open_create_count = 0u;
   open_query_count = 0u;
   open_sub_from_layout = false;
   memset(open_sub_row_pitch, 0, sizeof(open_sub_row_pitch));
   memset(open_sub_size, 0, sizeof(open_sub_size));
   memset(open_sub_offset, 0, sizeof(open_sub_offset));
   memset(open_sub_array_pitch, 0, sizeof(open_sub_array_pitch));
}

static HRESULT
open_image_create(struct d3d12_device *dev,
                  const struct d3d12_image_params *params, void *memory,
                  uint64_t offset, void **out_image, uint64_t *out_address)
{
   open_create_params = *params;
   open_create_count++;
   return d3d12_fake_backend_table()->image_create(dev, params, memory, offset,
                                                   out_image, out_address);
}

static HRESULT
open_image_query(struct d3d12_device *dev,
                 const struct d3d12_image_params *params,
                 struct d3d12_texture_info *out_info)
{
   open_query_params = *params;
   open_query_count++;
   return d3d12_fake_backend_table()->image_query(dev, params, out_info);
}

static HRESULT
open_image_subresource(struct d3d12_device *dev, void *image, unsigned plane,
                       unsigned mip_level, unsigned array_layer,
                       struct d3d12_texture_subresource_info *out_info)
{
   (void)dev;
   (void)image;
   if (open_sub_from_layout) {
      const struct pan_image_slice_layout *slice =
         &open_sub_layout.slices[mip_level];

      *out_info = (struct d3d12_texture_subresource_info){
         .offset = slice->offset_B +
                   (uint64_t)array_layer * open_sub_layout.array_stride_B,
         .size = slice->size_B,
         .row_pitch = slice->tiled_or_linear.row_stride_B,
         .depth_pitch = slice->tiled_or_linear.surface_stride_B,
         .array_pitch = open_sub_layout.array_stride_B,
      };
      return S_OK;
   }
   if (plane > 1)
      return E_FAIL;
   *out_info = (struct d3d12_texture_subresource_info){
      .offset = open_sub_offset[plane] +
                (uint64_t)array_layer * open_sub_array_pitch[plane],
      .size = open_sub_size[plane],
      .row_pitch = open_sub_row_pitch[plane],
      .depth_pitch = open_sub_size[plane],
      .array_pitch = open_sub_array_pitch[plane],
   };
   return S_OK;
}

static void
install_open_backend(void)
{
   open_backend = *d3d12_fake_backend_table();
   open_backend.image_create = open_image_create;
   open_backend.image_query = open_image_query;
   open_backend.image_subresource = open_image_subresource;
   dev_mem.backend = &open_backend;
}

/* 打开方用例读创建方写进 open_priv 的描述块：build_open_priv 只算计划、不建
 * 堆，所以 pfnAllocateCb 的记录里没有它。 */
static const struct pan_wddm_shared_desc *
open_priv_desc(void)
{
   return (const struct pan_wddm_shared_desc *)(open_priv +
                                                PAN_WDDM_SHARED_HEAD_BYTES);
}

/* 只有头部的来源：分配私有数据只给大小，其余按合格 RKG_ALLOC_PRIV2 写。 */
static void
open_alloc_priv_size(uint64_t size)
{
   memset(&open_alloc_priv, 0, sizeof(open_alloc_priv));
   open_alloc_priv.Base.Magic = RKG_ALLOC_PRIV_MAGIC;
   open_alloc_priv.Base.Version = RKG_ALLOC_PRIV_VERSION_2;
   open_alloc_priv.Size = size;
   open_alloc_priv.Alignment = 0;
}

/* 按 56 字节头部打开：堆与资源私有内存由调用方给，哨兵由用例先填。 */
static HRESULT
open_head_texture(const struct pan_wddm_shared_head *head, uint64_t alloc_size,
                  void *resource_memory)
{
   open_alloc_priv_size(alloc_size);
   return open_heap_and_resource(head, sizeof(*head), &open_alloc_priv,
                                 sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION,
                                 TEST_OPEN_HKM, 1, no_session(), open_heap_mem,
                                 resource_memory);
}

/* 64 KiB 取整：分配大小按内核的 4 KiB 页取整，这里取到 64 KiB 便于对齐断言。 */
static uint64_t
round_64k(uint64_t size)
{
   return (size + 65535ull) & ~65535ull;
}

/* 开发板实测的 dwm 共享面头部：1920×1080 B8G8R8A8、行距 7680、BindFlags=0xa8、
 * MiscFlags=0x2、线性（docs/d3d-umd/resources/shared-resources/platform.md）。 */
static void
dwm_shared_head(struct pan_wddm_shared_head *head)
{
   memset(head, 0, sizeof(*head));
   head->magic = PAN_WDDM_SHARED_HEAD_MAGIC;
   head->version = PAN_WDDM_SHARED_HEAD_VERSION;
   head->width = 1920;
   head->height = 1080;
   head->pitch = 7680;
   head->format = 87;
   head->bind_flags =
      PAN_WDDM_SHARED_BIND_SHADER_RESOURCE | PAN_WDDM_SHARED_BIND_RENDER_TARGET |
      PAN_WDDM_SHARED_BIND_PRESENT;
   head->misc_flags = PAN_WDDM_SHARED_MISC_SHARED;
   head->mip_levels = 1;
   head->array_size = 1;
   head->sample_count = 1;
   head->modifier = PAN_WDDM_SHARED_MOD_LINEAR;
}

/* 打开时交给后端的建图像参数与创建方计划那次查询的参数逐项相同（同一组建图参数，
 * 见 d3d12_texture_open_params 的类别 4 一支）。列表里第一条 image:query 是创建方
 * 计划那次（build_open_priv 先于 install_open_backend 运行）；只比交给后端的参数，
 * 不比内存对象、偏移与句柄。 */
static int
same_params_as_plan_query(const struct d3d12_image_params *params)
{
   const struct d3d12_fake_backend_image_call *rec;
   int i;

   for (i = 0; i < d3d12_fake_backend_image_call_count(); i++) {
      rec = d3d12_fake_backend_image_call(i);
      if (rec == NULL || strcmp(rec->name, "image:query") != 0)
         continue;
      return rec->type == params->type && rec->format == params->format &&
             rec->width == params->width && rec->height == params->height &&
             rec->depth_or_layers == params->depth_or_layers &&
             rec->mip_levels == params->mip_levels &&
             rec->sample_count == params->sample_count &&
             rec->usage == params->usage &&
             rec->create_flags == params->create_flags &&
             rec->layout_mask == params->layout_mask &&
             rec->castable_format_count == params->castable_format_count;
   }
   return 0;
}

/* 18. 打开深度模板（64×64，开发板 -share 的深度纹理描述：堆 Flags=0xa6、资源
 *     Flags=0x12，四种格式 D32_FLOAT、D16_UNORM、D24_UNORM_S8_UINT 与
 *     D32_FLOAT_S8X24_UINT，后两种两平面）：创建方写出布局类别 4 的描述块，打开方按
 *     同一组建图参数重建（路线名 D3D12 rebuild）。所以打开那次建图像的掩码是
 *     普通掩码 D3D12_IMAGE_LAYOUT_MASK_ALL，交给后端的格式、宽高、级数、采样、用途与
 *     建立标志与创建方计划那次查询逐项相同，建成后的修饰符、平面数与整幅大小与描述块
 *     相等。 */
static void
check_open_depth_stencil(DXGI_FORMAT dxgi, unsigned planes)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0xa6);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(64, 64, 0, 1, dxgi, 0x12);
   struct d3d12_resource *resource;
   struct d3d12_heap *heap;
   HRESULT hr;

   prepare();
   dev_mem.backend = d3d12_fake_backend_table();
   /* 带模板的两种格式在 v10 上拆两平面（PanVK 的 get_plane_count）。 */
   if (planes != 1)
      d3d12_fake_backend_set_image_query_result(
         D3D12_FAKE_BACKEND_IMAGE_SIZE, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
         D3D12_FAKE_BACKEND_IMAGE_LAYOUT, planes);
   build_open_priv(&heap_desc, &res_desc);
   CHECK((open_priv_desc()->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) != 0);
   CHECK(open_priv_desc()->layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
   CHECK(open_priv_desc()->plane_count == planes);

   open_records_reset();
   install_open_backend();
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
   hr = open_heap_and_resource(open_priv, sizeof(open_priv), &open_alloc_priv,
                               sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION,
                               TEST_OPEN_HKM, 1, no_session(), open_heap_mem,
                               open_resource_mem);
   CHECK(hr == S_OK);
   CHECK(open_create_count == 1u);
   CHECK(open_query_count == 1u);
   CHECK(open_create_params.layout_mask == D3D12_IMAGE_LAYOUT_MASK_ALL);
   CHECK(same_params_as_plan_query(&open_create_params));

   heap = (struct d3d12_heap *)open_heap_mem;
   resource = (struct d3d12_resource *)open_resource_mem;
   CHECK(d3d12_heap_is_opened(heap));
   CHECK(d3d12_resource_is_created(resource));
   CHECK(resource->texture.opened);
   CHECK(resource->texture.from_desc);
   CHECK(resource->texture.plane_count == planes);
   CHECK(resource->desc.Format == dxgi);
   CHECK(resource->desc.Width == 64u && resource->desc.Height == 64u);
   CHECK(resource->desc.SampleDesc.Count == 1u);
   CHECK(d3d12_resource_size(resource) == D3D12_FAKE_BACKEND_IMAGE_SIZE);
   CHECK(sink_count("route=D3D12 rebuild") == 1);
   CHECK(!sink_contains("the built image has modifier"));
   CHECK(!sink_contains("a depth-stencil description block is not the D3D12 "
                        "rebuild layout"));

   destroy_heap_and_resource(open_heap_mem, open_resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* 18b. 多重采样：第 14 组的描述（堆 131072、Flags=0x20，64×64 4 采样
 *      D32_FLOAT_S8X24_UINT、Flags=0x2、两平面）。打开成功，采样数 4。 */
static void
case_open_depth_stencil_msaa(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(131072, 0x20);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(64, 64, 0, 1, DXGI_FORMAT_D32_FLOAT_S8X24_UINT, 0x2);
   struct d3d12_resource *resource;
   HRESULT hr;

   res_desc.SampleDesc.Count = 4;

   prepare();
   dev_mem.backend = d3d12_fake_backend_table();
   d3d12_fake_backend_set_image_query_result(
      D3D12_FAKE_BACKEND_IMAGE_SIZE, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
      D3D12_FAKE_BACKEND_IMAGE_LAYOUT, 2);
   build_open_priv(&heap_desc, &res_desc);
   CHECK(open_priv_desc()->layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
   CHECK(open_priv_desc()->sample_count == 4u);
   CHECK(open_priv_desc()->plane_count == 2u);

   open_records_reset();
   install_open_backend();
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
   hr = open_heap_and_resource(open_priv, sizeof(open_priv), &open_alloc_priv,
                               sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION,
                               TEST_OPEN_HKM, 1, no_session(), open_heap_mem,
                               open_resource_mem);
   CHECK(hr == S_OK);
   CHECK(open_create_params.layout_mask == D3D12_IMAGE_LAYOUT_MASK_ALL);
   CHECK(open_create_params.sample_count == 4u);
   CHECK(same_params_as_plan_query(&open_create_params));
   resource = (struct d3d12_resource *)open_resource_mem;
   CHECK(resource->texture.opened);
   CHECK(resource->texture.sample_count == 4u);
   CHECK(resource->texture.plane_count == 2u);
   CHECK(sink_count("route=D3D12 rebuild") == 1);

   destroy_heap_and_resource(open_heap_mem, open_resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* 18d. 一维、三维与多采样：创建方写类别 4，打开方按同一组建图参数重建（路线名
 *      D3D12 rebuild）。三例取第 7b 组的形状（一维 64×1 D32_FLOAT、三维 32×32×4 与
 *      64×64 4 采样两张 R8G8B8A8），每一例核对：建图像掩码是普通掩码、交给后端的
 *      参数与创建方计划那次查询逐项相同、资源类型与采样数取描述块、路线名写出。 */
static void
check_open_rebuild_shape(D3D12DDI_RESOURCE_TYPE type, unsigned width,
                         unsigned height, unsigned depth_or_array_size,
                         unsigned samples, DXGI_FORMAT dxgi, unsigned flags,
                         D3D12DDI_TEXTURE_LAYOUT layout)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0xa6);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(width, height, 0, 1, dxgi, flags);
   /* 这几例都没有 pRowMajorLayout：描述里的 ROW_MAJOR 是运行时按分配信息回答
    * 填回的，按普通掩码建；其余形状同样是普通掩码。 */
   const uint32_t mask = D3D12_IMAGE_LAYOUT_MASK_ALL;
   struct d3d12_resource *resource;
   HRESULT hr;

   res_desc.ResourceType = type;
   res_desc.DepthOrArraySize = (UINT16)depth_or_array_size;
   res_desc.SampleDesc.Count = samples;
   res_desc.Layout = layout;

   prepare();
   dev_mem.backend = d3d12_fake_backend_table();
   build_open_priv(&heap_desc, &res_desc);
   CHECK((open_priv_desc()->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) != 0);
   CHECK(open_priv_desc()->layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
   CHECK(open_priv_desc()->resource_type == (unsigned)type);
   CHECK(open_priv_desc()->sample_count == samples);

   open_records_reset();
   install_open_backend();
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
   hr = open_heap_and_resource(open_priv, sizeof(open_priv), &open_alloc_priv,
                               sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION,
                               TEST_OPEN_HKM, 1, no_session(), open_heap_mem,
                               open_resource_mem);
   CHECK(hr == S_OK);
   CHECK(open_create_count == 1u);
   CHECK(open_query_count == 1u);
   CHECK(open_create_params.type == (uint32_t)type);
   CHECK(open_create_params.layout_mask == mask);
   CHECK(open_create_params.sample_count == samples);
   CHECK(same_params_as_plan_query(&open_create_params));

   resource = (struct d3d12_resource *)open_resource_mem;
   CHECK(d3d12_resource_is_created(resource));
   CHECK(resource->texture.opened);
   CHECK(resource->texture.from_desc);
   CHECK(resource->desc.ResourceType == type);
   CHECK(resource->desc.Width == width && resource->desc.Height == height);
   CHECK(resource->desc.DepthOrArraySize == depth_or_array_size);
   CHECK(resource->desc.SampleDesc.Count == samples);
   CHECK(resource->desc.Layout == layout);
   CHECK(resource->texture.sample_count == samples);
   CHECK(sink_count("route=D3D12 rebuild") == 1);
   CHECK(!sink_contains("only a D3D12 rebuild description block opens a 1D or "
                        "3D texture"));
   CHECK(!sink_contains("the built image has modifier"));

   destroy_heap_and_resource(open_heap_mem, open_resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

static void
case_open_rebuild_shapes(void)
{
   check_open_rebuild_shape(D3D12DDI_RT_TEXTURE1D, 64u, 1u, 1u, 1u,
                            DXGI_FORMAT_D32_FLOAT, 0x12u, D3D12DDI_TL_UNDEFINED);
   check_open_rebuild_shape(D3D12DDI_RT_TEXTURE3D, 32u, 32u, 4u, 1u,
                            DXGI_FORMAT_R8G8B8A8_UNORM, 0x1u,
                            D3D12DDI_TL_UNDEFINED);
   check_open_rebuild_shape(D3D12DDI_RT_TEXTURE2D, 64u, 64u, 1u, 4u,
                            DXGI_FORMAT_R8G8B8A8_UNORM, 0x1u,
                            D3D12DDI_TL_UNDEFINED);
   /* 开发板实测的行主序一维与三维（Flags=0x10 Layout=1，一维宽 256、三维
    * 32×32×4）：描述块记 ROW_MAJOR，打开方按普通掩码重建（与创建方同一组）。 */
   check_open_rebuild_shape(D3D12DDI_RT_TEXTURE1D, 256u, 1u, 1u, 1u,
                            DXGI_FORMAT_R8G8B8A8_UNORM, 0x10u,
                            D3D12DDI_TL_ROW_MAJOR);
   check_open_rebuild_shape(D3D12DDI_RT_TEXTURE3D, 32u, 32u, 4u, 1u,
                            DXGI_FORMAT_R8G8B8A8_UNORM, 0x10u,
                            D3D12DDI_TL_ROW_MAJOR);
}

/* 18e. 二维单采样颜色纹理、PanVK 选了可共享布局表外的修饰符：输入取开发板
 *      D12-SHR-RES:share-ds 的 share_tex_fmt r8——堆 ByteSize=65536
 *      Flags=0xa6，资源 ResourceType=3 64x64 R8_UNORM Flags=0x10 Layout=1（运行时按
 *      分配信息回答填回的 ROW_MAJOR，不带 pRowMajorLayout），PanVK 建成 AFBC、
 *      size=8192、alignment=4096、修饰符 0x0800000000000041（R8 不做 YTR 的 16x16
 *      SPARSE），布局与共用布局函数不同。计划不问显式修饰符（问显式修饰符会被按“不在可共享布局表内”拒绝）；描述块带资源，子进程打开成功：
 *        - 创建方写类别 4：带资源、头部全 0、修饰符与整幅大小取查询、三个布局字段
 *          为 0、记下 ROW_MAJOR，跨 API 位不置；过 D3D12 核对，公共核对按类别 4 拒绝；
 *        - 不问显式修饰符，建图像参数与驱动自建的堆上逐项相同，建成后三项对得上；
 *        - 打开方按同一组参数重建（路线 D3D12 rebuild），打开成功。 */
static void
case_open_off_table_rebuild(void)
{
   const uint64_t modifier = 0x0800000000000041ull;
   const uint64_t size = 8192u;
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0xa6);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(64, 64, 0, 1, DXGI_FORMAT_R8_UNORM, 0x10);
   struct d3d12_fake_backend_image_call private_create;
   const struct d3d12_heap_shared *shared;
   struct d3d12_resource *resource;
   D3D12DDI_HRTRESOURCE hrt;
   HRESULT hr;

   res_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   memset(&private_create, 0, sizeof(private_create));

   /* 驱动自建的堆：不算计划，只有建纹理那一次查询。 */
   prepare();
   d3d12_fake_backend_set_image_query_result(size, 4096u,
                                             D3D12_IMAGE_LAYOUT_AFBC, 1u);
   d3d12_fake_backend_set_image_query_layout(modifier, false);
   memset(&hrt, 0, sizeof(hrt));
   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(image_call_count("image:query") == 1u);
   if (image_call("image:create", 0) != NULL)
      private_create = *image_call("image:create", 0);
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();

   /* 运行时的堆：计划按普通掩码查询一次，描述块记类别 4。 */
   prepare();
   d3d12_fake_backend_set_image_query_result(size, 4096u,
                                             D3D12_IMAGE_LAYOUT_AFBC, 1u);
   d3d12_fake_backend_set_image_query_layout(modifier, false);
   hrt.handle = (void *)TEST_RT_RESOURCE;
   hr = create_heap_and_resource(&heap_desc, hrt, &res_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_resource_is_created((struct d3d12_resource *)resource_mem));
   CHECK(image_call_count("image:query") == 2u);
   CHECK(image_call_count("image:create") == 1u);
   CHECK(image_call("image:create", 0) != NULL &&
         same_create_params(image_call("image:create", 0), &private_create));
   CHECK(image_call("image:create", 0) != NULL &&
         image_call("image:create", 0)->layout_mask ==
            D3D12_IMAGE_LAYOUT_MASK_ALL);
   CHECK(d3d12_fake_backend_explicit_call_count() == 0);
   CHECK(!image_calls_use_explicit_mask());

   CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   CHECK(memory_all_zero(rec_alloc.private_data, PAN_WDDM_SHARED_HEAD_BYTES));
   CHECK(recorded_desc()->flags == PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE);
   CHECK(recorded_desc()->resource_type == PAN_WDDM_SHARED_RT_TEXTURE2D);
   CHECK(recorded_desc()->format == (unsigned)DXGI_FORMAT_R8_UNORM);
   CHECK(recorded_desc()->width == 64u && recorded_desc()->height == 64u);
   CHECK(recorded_desc()->layout == PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR);
   CHECK(recorded_desc()->layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
   CHECK(recorded_desc()->modifier == modifier);
   CHECK(recorded_desc()->plane_count == 1u);
   CHECK(recorded_desc()->image_size == size);
   CHECK(recorded_desc()->row_pitch == 0u);
   CHECK(recorded_desc()->slice_pitch == 0u);
   CHECK(recorded_desc()->plane1_offset == 0u);
   check_rebuild_desc_rules(65536u);
   shared = d3d12_heap_shared((const struct d3d12_heap *)heap_mem);
   CHECK(shared != NULL);
   if (shared != NULL) {
      CHECK(shared->has_resource);
      CHECK(shared->layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
      CHECK(!shared->explicit_route);
      CHECK(shared->modifier == modifier);
      CHECK(shared->image_size == size);
   }
   CHECK(sink_count("modifier 0x0800000000000041 is not in the shareable "
                    "layout table; the shared description uses the D3D12 "
                    "rebuild layout") == 1);
   CHECK(!sink_contains("the shared plan does not use an explicit modifier"));
   CHECK(!sink_contains("carries no resource"));
   /* 建成后的核对三项相等：图像不拆、记录不变。 */
   CHECK(image_call("image:destroy", 0) == NULL);
   CHECK(!sink_contains("the shared plan records"));
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations();

   /* 打开方：按创建方写的描述块打开，按同一组参数重建。 */
   prepare();
   d3d12_fake_backend_set_image_query_result(size, 4096u,
                                             D3D12_IMAGE_LAYOUT_AFBC, 1u);
   d3d12_fake_backend_set_image_query_layout(modifier, false);
   dev_mem.backend = d3d12_fake_backend_table();
   build_open_priv(&heap_desc, &res_desc);
   CHECK((open_priv_desc()->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) != 0);
   CHECK(open_priv_desc()->layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);

   open_records_reset();
   install_open_backend();
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
   hr = open_heap_and_resource(open_priv, sizeof(open_priv), &open_alloc_priv,
                               sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION,
                               TEST_OPEN_HKM, 1, no_session(), open_heap_mem,
                               open_resource_mem);
   CHECK(hr == S_OK);
   CHECK(open_create_count == 1u);
   CHECK(open_query_count == 1u);
   CHECK(open_create_params.layout_mask == D3D12_IMAGE_LAYOUT_MASK_ALL);
   CHECK(same_params_as_plan_query(&open_create_params));
   resource = (struct d3d12_resource *)open_resource_mem;
   CHECK(d3d12_resource_is_created(resource));
   CHECK(resource->texture.opened);
   CHECK(resource->texture.from_desc);
   CHECK(resource->desc.Format == DXGI_FORMAT_R8_UNORM);
   CHECK(resource->desc.Layout == D3D12DDI_TL_ROW_MAJOR);
   CHECK(sink_count("route=D3D12 rebuild") == 1);
   CHECK(!sink_contains("the built image has modifier"));
   CHECK(!sink_contains("carries no resource"));

   destroy_heap_and_resource(open_heap_mem, open_resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* 18c. 无类型格式 R32_TYPELESS（格式 39）：打开成功，建图参数带 MUTABLE_FORMAT 与
 *      族内四个可转换格式（与创建方计划那次查询同一组参数）。 */
static void
case_open_depth_stencil_typeless(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0xa6);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(64, 64, 0, 1, DXGI_FORMAT_R32_TYPELESS, 0x12);
   struct d3d12_resource *resource;
   HRESULT hr;

   prepare();
   dev_mem.backend = d3d12_fake_backend_table();
   build_open_priv(&heap_desc, &res_desc);
   CHECK(open_priv_desc()->layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
   CHECK(open_priv_desc()->format == 39u);

   open_records_reset();
   install_open_backend();
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
   hr = open_heap_and_resource(open_priv, sizeof(open_priv), &open_alloc_priv,
                               sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION,
                               TEST_OPEN_HKM, 1, no_session(), open_heap_mem,
                               open_resource_mem);
   CHECK(hr == S_OK);
   CHECK((open_create_params.create_flags & D3D12_IMAGE_CREATE_MUTABLE_FORMAT) !=
         0);
   /* 可转换格式表与创建方计划那次查询是同一张（条数由格式族给出，见上面的
    * same_params_as_plan_query）。 */
   CHECK(open_create_params.castable_formats != NULL);
   CHECK(open_create_params.castable_format_count != 0u);
   CHECK(same_params_as_plan_query(&open_create_params));
   resource = (struct d3d12_resource *)open_resource_mem;
   CHECK(resource->texture.opened);
   CHECK(resource->desc.Format == DXGI_FORMAT_R32_TYPELESS);
   CHECK(sink_count("route=D3D12 rebuild") == 1);

   destroy_heap_and_resource(open_heap_mem, open_resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* 18d. 建成后的三项与描述块不等：修饰符与整幅大小各一例。每次回 E_OUTOFMEMORY，
 *      堆的私有内存为零值、堆对象没有建出，图像已拆，拒绝行写一次（打开两次），
 *      字段是第一处不等的那一项。大小一例的 61440 小于分配，先过"不超过分配"一判。
 *      拒绝行的"只写一次"键是 open texture rebuild layout（键不进日志行），行里能数
 *      的是原因短语，这里数它。 */
static void
check_open_depth_stencil_mismatch(bool wrong_modifier)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0xa6);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(64, 64, 0, 1, DXGI_FORMAT_D32_FLOAT, 0x12);
   char field_line[64];
   int i;

   prepare();
   dev_mem.backend = d3d12_fake_backend_table();
   build_open_priv(&heap_desc, &res_desc);
   if (wrong_modifier) {
      d3d12_fake_backend_set_image_query_layout(0x0810000000000001ull, true);
      snprintf(field_line, sizeof(field_line), "modifier=%llu",
               (unsigned long long)0x0810000000000001ull);
   } else {
      d3d12_fake_backend_set_image_query_result(61440, 4096,
                                                D3D12_FAKE_BACKEND_IMAGE_LAYOUT,
                                                1);
      snprintf(field_line, sizeof(field_line), "image_size=61440");
   }

   open_records_reset();
   install_open_backend();
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
   for (i = 0; i < 2; i++) {
      CHECK(open_heap_and_resource(
               open_priv, sizeof(open_priv), &open_alloc_priv,
               sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1,
               no_session(), open_heap_mem,
               open_resource_mem) == E_OUTOFMEMORY);
      CHECK_OPEN_MEM_ZERO();
   }
   CHECK(sink_count("the built image has modifier") == 1);
   CHECK(sink_contains(field_line));
   CHECK(sink_contains("route=D3D12 rebuild"));
   /* 建成之后才发现不符：图像建过一次，拆一次。 */
   CHECK(open_create_count == 2u);
   CHECK(image_call("image:destroy", 0) != NULL);

   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

static void
case_open_depth_stencil_rejections(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0x2);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(64, 64, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x10);
   int i;

   check_open_depth_stencil_mismatch(true);
   check_open_depth_stencil_mismatch(false);

   /* 第 18 组第二段：一份颜色纹理的描述块把资源标志改为 0x12（不是本驱动写的深度
    * 模板描述块）：打开计划按"不是类别 4 的深度模板描述块"拒绝，回 E_OUTOFMEMORY，
    * 原因只写一次。 */
   prepare();
   dev_mem.backend = d3d12_fake_backend_table();
   d3d12_fake_backend_set_image_query_result(16384, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR, true);
   build_open_priv(&heap_desc, &res_desc);
   CHECK((open_priv_desc()->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) != 0);
   ((struct pan_wddm_shared_desc *)(open_priv + PAN_WDDM_SHARED_HEAD_BYTES))
      ->resource_flags = 0x12u;
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
   for (i = 0; i < 2; i++)
      CHECK(open_heap_and_resource(
               open_priv, sizeof(open_priv), &open_alloc_priv,
               sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1,
               no_session(), open_heap_mem,
               open_resource_mem) == E_OUTOFMEMORY);
   CHECK(sink_count("a depth-stencil description block is not the D3D12 rebuild "
                    "layout") == 1);
   CHECK(sink_contains("resource_flags=18"));
   CHECK_OPEN_MEM_ZERO();
   check_allocations();
}

static void
case_open_depth_stencil_shape(void)
{
   check_open_depth_stencil(DXGI_FORMAT_D32_FLOAT, 1);
   check_open_depth_stencil(DXGI_FORMAT_D16_UNORM, 1);
   check_open_depth_stencil(DXGI_FORMAT_D24_UNORM_S8_UINT, 2);
   check_open_depth_stencil(DXGI_FORMAT_D32_FLOAT_S8X24_UINT, 2);
   case_open_depth_stencil_msaa();
   case_open_rebuild_shapes();
   case_open_depth_stencil_typeless();
   case_open_depth_stencil_rejections();
}

/* 20. 打开描述块来源的纹理：创建方算出的描述块原样打开，按描述块的修饰符
 *     与行距建图像。64×64 R8G8B8A8 是线性、单 mip、单层，走显式线性路线。 */
static void
case_open_texture_from_desc(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0x2);
   D3D12DDIARG_CREATERESOURCE_0109 res_desc =
      texture_desc(64, 64, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x10);
   struct d3d12_resource *resource;
   struct d3d12_heap *heap;
   const struct d3d12_fake_backend_owner_call *owner;
   HRESULT hr;

   /* 假后端交回的大小取共用布局函数对这一形状算出的 16384（64 行 × 256）：
    * 打开方按共用纯函数核描述块记的总长与本进程的布局相同。 */
   prepare();
   dev_mem.backend = d3d12_fake_backend_table();
   d3d12_fake_backend_set_image_query_result(16384, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR, true);
   build_open_priv(&heap_desc, &res_desc);
   open_records_reset();
   install_open_backend();
   open_sub_row_pitch[0] = 256;
   open_sub_size[0] = 16384;

   hr = open_heap_and_resource(
      open_priv, sizeof(open_priv), &open_alloc_priv, sizeof(open_alloc_priv),
      TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1, no_session(), open_heap_mem,
      open_resource_mem);
   CHECK(hr == S_OK);
   CHECK(open_create_count == 1u);
   CHECK(open_query_count == 1u);
   CHECK(open_create_params.type == D3D12DDI_RT_TEXTURE2D);
   CHECK(open_create_params.layout_mask ==
         D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER);
   CHECK(open_create_params.modifier == PAN_WDDM_SHARED_MOD_LINEAR);
   CHECK(open_create_params.row_pitch == 256u);
   CHECK(open_create_params.mip_levels == 1u);
   CHECK(open_create_params.depth_or_layers == 1u);

   heap = (struct d3d12_heap *)open_heap_mem;
   resource = (struct d3d12_resource *)open_resource_mem;
   CHECK(d3d12_heap_is_opened(heap));
   CHECK(d3d12_resource_is_created(resource));
   CHECK(resource->texture.opened);
   CHECK(resource->texture.from_desc);
   CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_LINEAR);
   CHECK(d3d12_resource_offset(resource) == 0u);
   CHECK(d3d12_resource_address(resource) == d3d12_heap_address(heap));
   CHECK(d3d12_resource_size(resource) == 16384u);
   CHECK(resource->desc.Width == 64u);

   /* 打开出的纹理按提交资源处理：堆的这块分配的属主先由建堆入口设成堆句柄，纹理
    * 打开之后改为这条打开出的资源的驱动句柄。 */
   CHECK(d3d12_fake_backend_owner_call_count() == 2);
   owner = d3d12_fake_backend_owner_call(1);
   CHECK(owner != NULL && owner->memory == d3d12_heap_memory(heap));
   CHECK(owner != NULL && owner->owner == (uint64_t)(uintptr_t)resource);

   destroy_heap_and_resource(open_heap_mem, open_resource_mem);
   CHECK(memory_call_count("memory:free") == 1);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();

   /* 描述块记的总长比本进程的布局小 4096（12288 对 16384）：拒绝，原因写
    * image_size 两侧的值。限制：打开方若取“两者中较大的一个”作资源大小，这一块会被
    * 收下、差异被掩盖。 */
   {
      struct pan_wddm_shared_desc *desc =
         (struct pan_wddm_shared_desc *)(open_priv + PAN_WDDM_SHARED_HEAD_BYTES);
      int i;

      sink_reset();
      build_open_priv(&heap_desc, &res_desc);
      desc->image_size = 16384u - 4096u;
      open_records_reset();
      install_open_backend();
      open_sub_row_pitch[0] = 256;
      open_sub_size[0] = 16384;
      memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
      memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
      for (i = 0; i < 2; i++)
         CHECK(open_heap_and_resource(
                  open_priv, sizeof(open_priv), &open_alloc_priv,
                  sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM,
                  1, no_session(), open_heap_mem,
                  open_resource_mem) == E_OUTOFMEMORY);
      CHECK(sink_count("image_size=12288 (the shared private data records "
                       "12288, the layout this process builds has 16384") == 1);
      CHECK_OPEN_MEM_ZERO();
      dev_mem.backend = d3d12_fake_backend_table();
      check_allocations();
   }

   /* 描述块记的总长比本进程的布局小不到 4 KiB（16320 对 16384，例如写者记的是
    * 不按页取整的总长）：按 4 KiB 取整后相同，打开成功；资源大小取查询交回的
    * 实际要求 16384。限制：资源大小若取描述块的 16320，小于图像的实际要求。 */
   {
      struct pan_wddm_shared_desc *desc =
         (struct pan_wddm_shared_desc *)(open_priv + PAN_WDDM_SHARED_HEAD_BYTES);

      sink_reset();
      build_open_priv(&heap_desc, &res_desc);
      desc->image_size = 16384u - 64u;
      open_records_reset();
      install_open_backend();
      open_sub_row_pitch[0] = 256;
      open_sub_size[0] = 16384;
      hr = open_heap_and_resource(
         open_priv, sizeof(open_priv), &open_alloc_priv,
         sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1,
         no_session(), open_heap_mem, open_resource_mem);
      CHECK(hr == S_OK);
      resource = (struct d3d12_resource *)open_resource_mem;
      CHECK(d3d12_resource_size(resource) == 16384u);
      destroy_heap_and_resource(open_heap_mem, open_resource_mem);
      dev_mem.backend = d3d12_fake_backend_table();
      check_allocations();
   }
}

/* 21. 打开只有头部的来源（开发板实测的 dwm 共享面）：1920×1080 B8G8R8A8、行距
 *     7680、BindFlags=0xa8，建出线性纹理，资源标志按反向换算加同时访问（0x19）。 */
static void
case_open_texture_dwm_head(void)
{
   struct pan_wddm_shared_head head;
   struct d3d12_resource *resource;
   uint64_t alloc_size = round_64k((uint64_t)7680 * 1080);
   HRESULT hr;

   prepare();
   dev_mem.backend = d3d12_fake_backend_table();
   d3d12_fake_backend_set_image_query_result((uint64_t)7680 * 1080, 65536,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR, true);
   open_records_reset();
   install_open_backend();
   open_sub_row_pitch[0] = 7680;
   open_sub_size[0] = (uint64_t)7680 * 1080;
   dwm_shared_head(&head);

   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
   hr = open_head_texture(&head, alloc_size, open_resource_mem);
   CHECK(hr == S_OK);
   CHECK(open_create_params.layout_mask ==
         D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER);
   CHECK(open_create_params.modifier == PAN_WDDM_SHARED_MOD_LINEAR);
   CHECK(open_create_params.row_pitch == 7680u);
   CHECK(open_create_params.width == 1920u);
   CHECK(open_create_params.height == 1080u);
   CHECK(open_create_params.format == PIPE_FORMAT_B8G8R8A8_UNORM);

   resource = (struct d3d12_resource *)open_resource_mem;
   CHECK(resource->texture.opened);
   CHECK(!resource->texture.from_desc);
   CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_LINEAR);
   CHECK(resource->desc.Flags ==
         (D3D12DDI_RESOURCE_FLAGS_0003)(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
          D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE |
          D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS));
   CHECK(d3d12_resource_size(resource) == alloc_size);
   CHECK(d3d12_resource_address(resource) ==
         d3d12_heap_address((struct d3d12_heap *)open_heap_mem));

   destroy_heap_and_resource(open_heap_mem, open_resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* 22. 打开 AFBC 0x51 的头部（1366×768、行距 5504 = Wb × 64）：按可显示 AFBC
 *     掩码建，建成后的行距与头部一致。 */
static void
case_open_texture_afbc_head(void)
{
   struct pan_wddm_shared_head head;
   RKG_SURF_AFBC_SIZE afbc;
   struct d3d12_resource *resource;
   uint64_t alloc_size;
   HRESULT hr;

   RkgSurfAfbcSize(1366, 768, &afbc);
   alloc_size = round_64k(afbc.Total);
   prepare();
   dev_mem.backend = d3d12_fake_backend_table();
   d3d12_fake_backend_set_image_query_result(afbc.Total, 4096,
                                             D3D12_IMAGE_LAYOUT_AFBC, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_AFBC_0X51, true);
   open_records_reset();
   install_open_backend();
   open_sub_row_pitch[0] = afbc.Pitch;
   open_sub_size[0] = afbc.Total;

   memset(&head, 0, sizeof(head));
   head.magic = PAN_WDDM_SHARED_HEAD_MAGIC;
   head.version = PAN_WDDM_SHARED_HEAD_VERSION;
   head.width = 1366;
   head.height = 768;
   head.pitch = (uint32_t)afbc.Pitch;
   head.format = 87;
   head.bind_flags =
      PAN_WDDM_SHARED_BIND_SHADER_RESOURCE | PAN_WDDM_SHARED_BIND_RENDER_TARGET;
   head.misc_flags = PAN_WDDM_SHARED_MISC_SHARED;
   head.mip_levels = 1;
   head.array_size = 1;
   head.sample_count = 1;
   head.modifier = PAN_WDDM_SHARED_MOD_AFBC_0X51;

   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
   hr = open_head_texture(&head, alloc_size, open_resource_mem);
   CHECK(hr == S_OK);
   CHECK(open_create_params.layout_mask ==
         D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC);
   CHECK(open_create_params.modifier == 0u);
   CHECK(open_create_params.row_pitch == 0u);
   CHECK(open_query_params.layout_mask ==
         D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC);

   resource = (struct d3d12_resource *)open_resource_mem;
   CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_AFBC);
   CHECK(!resource->texture.from_desc);
   CHECK(d3d12_resource_size(resource) == alloc_size);

   destroy_heap_and_resource(open_heap_mem, open_resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* 23. 打开 7 级 mip、4 层线性的头部（与共用布局函数的单测同尺寸）：隐式线性
 *     路线，各级偏移与共用布局函数算出的相同。 */
static void
case_open_texture_mips_layers(void)
{
   struct pan_wddm_shared_head head;
   struct d3d12_resource *resource;
   D3D12DDI_HRESOURCE hResource;
   uint64_t alloc_size;
   unsigned mip;
   HRESULT hr;

   CHECK(pan_wddm_shared_layout(
            10, PIPE_FORMAT_R8G8B8A8_UNORM, MALI_TEXTURE_DIMENSION_2D, 64, 64,
            4, 7, PAN_WDDM_SHARED_MOD_LINEAR, 0, &open_sub_layout));
   alloc_size = round_64k(open_sub_layout.data_size_B);
   prepare();
   dev_mem.backend = d3d12_fake_backend_table();
   d3d12_fake_backend_set_image_query_result(open_sub_layout.data_size_B, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR, true);
   open_records_reset();
   install_open_backend();
   open_sub_from_layout = true; /* open_sub_layout 由本用例在 reset 之前算好 */

   memset(&head, 0, sizeof(head));
   head.magic = PAN_WDDM_SHARED_HEAD_MAGIC;
   head.version = PAN_WDDM_SHARED_HEAD_VERSION;
   head.width = 64;
   head.height = 64;
   head.pitch = 256;
   head.format = 28;
   head.bind_flags = PAN_WDDM_SHARED_BIND_SHADER_RESOURCE;
   head.misc_flags = PAN_WDDM_SHARED_MISC_SHARED;
   head.mip_levels = 7;
   head.array_size = 4;
   head.sample_count = 1;
   head.modifier = PAN_WDDM_SHARED_MOD_LINEAR;

   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
   hr = open_head_texture(&head, alloc_size, open_resource_mem);
   CHECK(hr == S_OK);
   CHECK(open_create_params.layout_mask ==
         D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER);
   CHECK(open_create_params.modifier == PAN_WDDM_SHARED_MOD_LINEAR);
   CHECK(open_create_params.row_pitch == 0u);
   CHECK(open_create_params.mip_levels == 7u);
   CHECK(open_create_params.depth_or_layers == 4u);

   resource = (struct d3d12_resource *)open_resource_mem;
   CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_LINEAR);
   CHECK(resource->texture.subresource_count == 7u * 4u);
   CHECK(open_sub_layout.slices[0].tiled_or_linear.row_stride_B == 256u);

   /* 逐级核对前端交出的偏移与行距等于共用布局函数的那一份（第 0 层）。 */
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = open_resource_mem;
   for (mip = 0; mip < 7; mip++) {
      D3D12DDI_SUBRESOURCE_INFO info;

      core_table.pfnCheckSubresourceInfo(make_device(), hResource, mip, &info);
      CHECK(info.Offset == open_sub_layout.slices[mip].offset_B);
      CHECK(info.RowStride ==
            open_sub_layout.slices[mip].tiled_or_linear.row_stride_B);
   }
   /* 第 1 层的 mip 0：偏移是层距。 */
   {
      D3D12DDI_SUBRESOURCE_INFO info;

      core_table.pfnCheckSubresourceInfo(make_device(), hResource, 7, &info);
      CHECK(info.Offset == open_sub_layout.array_stride_B);
   }

   destroy_heap_and_resource(open_heap_mem, open_resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* 24. 打开 NV12 与 P010 的头部：行距与色度起点取创建方记下的值（vfmt 与内核的
 *     同一公式），D3D 用户态驱动的两种 BindFlags（带与不带 BIND_DECODER）各一次
 *     （P010 带解码器时另有紧凑区，打开方只建两个平面）。expect_flags 是打开后的
 *     资源标志（d3d12_shared_resource_flags 按绑定位逐位换回，另加同时访问）；
 *     打开的堆是整块分配（64 KiB 取整），资源在偏移 0 处——编码输入判定按这块
 *     映射算两个平面能否直读。 */
static void
open_video_head_check(uint32_t format, uint32_t bind_flags, uint32_t pitch,
                      uint32_t width, uint32_t height, unsigned expect_flags)
{
   struct pan_wddm_shared_head head;
   RKG_SURF_YUV_LAYOUT yuv;
   struct d3d12_resource *resource;
   uint64_t image_size;
   uint64_t alloc_size;
   HRESULT hr;

   RkgSurfYuvLayout(format, width, height, pitch, bind_flags, &yuv);
   image_size = yuv.ChromaOffset + (uint64_t)pitch * (yuv.AlignedHeight / 2u);
   alloc_size = round_64k(yuv.Total);
   prepare();
   dev_mem.backend = d3d12_fake_backend_table();
   d3d12_fake_backend_set_image_query_result(image_size, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 2);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR, true);
   open_records_reset();
   install_open_backend();
   open_sub_row_pitch[0] = pitch;
   open_sub_row_pitch[1] = pitch;
   open_sub_offset[0] = 0;
   open_sub_offset[1] = yuv.ChromaOffset;
   open_sub_size[0] = (uint64_t)pitch * height;
   open_sub_size[1] = (uint64_t)pitch * (height / 2u);

   memset(&head, 0, sizeof(head));
   head.magic = PAN_WDDM_SHARED_HEAD_MAGIC;
   head.version = PAN_WDDM_SHARED_HEAD_VERSION;
   head.width = width;
   head.height = height;
   head.pitch = pitch;
   head.format = format;
   head.bind_flags = bind_flags;
   head.misc_flags = PAN_WDDM_SHARED_MISC_SHARED;
   head.mip_levels = 1;
   head.array_size = 1;
   head.sample_count = 1;
   head.modifier = PAN_WDDM_SHARED_MOD_LINEAR;

   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
   hr = open_head_texture(&head, alloc_size, open_resource_mem);
   CHECK(hr == S_OK);
   CHECK(open_create_params.layout_mask == D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR);
   CHECK(open_create_params.row_pitch == pitch);
   CHECK(open_create_params.plane_count == 2u);
   CHECK(open_create_params.plane_offset[0] == 0u);
   CHECK(open_create_params.plane_offset[1] == yuv.ChromaOffset);
   CHECK(open_create_params.array_pitch == 0u);

   resource = (struct d3d12_resource *)open_resource_mem;
   CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_LINEAR);
   CHECK(resource->texture.plane_count == 2u);
   CHECK(resource->desc.Flags == (D3D12DDI_RESOURCE_FLAGS_0003)expect_flags);
   CHECK(d3d12_resource_offset(resource) == 0u);
   CHECK(d3d12_heap_byte_size(d3d12_resource_heap(resource)) == alloc_size);

   /* 解码、编码与视频处理取到的视频布局就是创建方记下的那一份：行距、色度起点与
    * 色度起点前的整行数（对齐高度），单层层距为 0，总大小是资源大小。 */
   {
      struct d3d12_video_res_layout vl;

      memset(&vl, 0, sizeof(vl));
      CHECK(d3d12_video_res_layout_get(resource, &vl));
      CHECK(vl.format == (DXGI_FORMAT)format);
      CHECK(vl.width == width && vl.height == height && vl.layers == 1u);
      CHECK(vl.kind == D3D12_VIDEO_RES_KIND_PLAIN);
      CHECK(vl.row_pitch == pitch);
      CHECK(vl.plane_offset[0] == 0u);
      CHECK(vl.plane_offset[1] == yuv.ChromaOffset);
      CHECK(vl.aligned_height == yuv.ChromaOffset / pitch);
      CHECK(vl.aligned_height >= height);
      CHECK(vl.array_stride == 0u);
      CHECK(vl.slice_size == resource->size);
      CHECK(vl.total_size == resource->size);
   }

   destroy_heap_and_resource(open_heap_mem, open_resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* 24b. 按记下的行距与色度起点填视频布局（d3d12_video_res_layout_recorded）：开发板
 *      投屏输入的 NV12 1920×1080（行距 2048、色度起点 2048×1080、3317760 字节）
 *      收下；行距 0、色度起点落在亮度有效行里、色度越出层、多层没有层距、单平面
 *      格式带色度起点、不是视频格式各拒一次。 */
static void
case_video_layout_recorded(void)
{
   struct d3d12_video_res_layout vl;

   memset(&vl, 0, sizeof(vl));
   CHECK(d3d12_video_res_layout_recorded(DXGI_FORMAT_NV12, 1920u, 1080u, 1u,
                                         2048u, 2048u * 1080u, 0u, 3317760u,
                                         &vl));
   CHECK(vl.row_pitch == 2048u && vl.aligned_height == 1080u);
   CHECK(vl.plane_offset[1] == 2048u * 1080u);
   CHECK(vl.slice_size == 3317760u && vl.array_stride == 0u);
   CHECK(vl.total_size == 3317760u);

   /* 两层：层大小与层距取记下的层距。 */
   CHECK(d3d12_video_res_layout_recorded(DXGI_FORMAT_NV12, 1920u, 1080u, 2u,
                                         2048u, 2048u * 1080u, 3317760u,
                                         2u * 3317760u, &vl));
   CHECK(vl.slice_size == 3317760u && vl.array_stride == 3317760u);
   CHECK(vl.total_size == 2u * 3317760u);

   CHECK(!d3d12_video_res_layout_recorded(DXGI_FORMAT_NV12, 1920u, 1080u, 1u,
                                          0u, 2048u * 1080u, 0u, 3317760u,
                                          &vl));
   CHECK(!d3d12_video_res_layout_recorded(DXGI_FORMAT_NV12, 1920u, 1080u, 1u,
                                          2048u, 2048u * 1079u, 0u, 3317760u,
                                          &vl));
   CHECK(!d3d12_video_res_layout_recorded(DXGI_FORMAT_NV12, 1920u, 1080u, 1u,
                                          2048u, 2048u * 1080u, 0u,
                                          3317760u - 1u, &vl));
   CHECK(!d3d12_video_res_layout_recorded(DXGI_FORMAT_NV12, 1920u, 1080u, 2u,
                                          2048u, 2048u * 1080u, 0u,
                                          2u * 3317760u, &vl));
   CHECK(!d3d12_video_res_layout_recorded(DXGI_FORMAT_YUY2, 1920u, 1080u, 1u,
                                          3840u, 4096u, 0u, 3840u * 1080u,
                                          &vl));
   CHECK(d3d12_video_res_layout_recorded(DXGI_FORMAT_YUY2, 1920u, 1080u, 1u,
                                         3840u, 0u, 0u, 3840u * 1080u, &vl));
   CHECK(vl.aligned_height == 1080u && vl.plane_offset[1] == 0u);
   CHECK(!d3d12_video_res_layout_recorded(DXGI_FORMAT_R8G8B8A8_UNORM, 1920u,
                                          1080u, 1u, 7680u, 0u, 0u,
                                          7680u * 1080u, &vl));
}

static void
case_open_texture_video_head(void)
{
   const unsigned rt_srv =
      (unsigned)(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                 D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE |
                 D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS);

   /* NV12 1920×1080 的行距 2048 = align(1920 × 1, 256)（由脚本按 vfmt 公式算出）。 */
   open_video_head_check(DXGI_FORMAT_NV12, 0xa8u, 2048u, 1920u, 1080u, rt_srv);
   open_video_head_check(DXGI_FORMAT_NV12, 0x2a8u, 2048u, 1920u, 1080u, rt_srv);
   /* P010 的行距 3840 = align(1920 × 2, 256)。 */
   open_video_head_check(DXGI_FORMAT_P010, 0xa8u, 3840u, 1920u, 1080u, rt_srv);
   open_video_head_check(DXGI_FORMAT_P010, 0x2a8u, 3840u, 1920u, 1080u, rt_srv);
   /* 硬件编码 MFT 的 D3D11 输入拷贝面：上游前端 encode.cpp 在 D3D11 设备上另建的
    * NV12 只带 BIND_SHADER_RESOURCE（MiscFlags 为 SHARED | SHARED_NTHANDLE），
    * 开发板实测 1920×1080、行距 2048。打开后同样走视频线性一路、取记下的布局；
    * 资源标志只有着色器资源与同时访问。 */
   open_video_head_check(DXGI_FORMAT_NV12, PAN_WDDM_SHARED_BIND_SHADER_RESOURCE,
                         2048u, 1920u, 1080u,
                         (unsigned)(D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE |
                                    D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS));
}

/* 25. 打开描述块来源的三张纹理：创建方单测建出的 0x51、u-interleaved 与 7 级 mip
 *     线性，修饰符与大小与描述块相同。 */
static void
case_open_texture_desc_three(void)
{
   /* 0x51 的 AFBC 头部：256×256、行距 Wb × 64 = 1024。 */
   {
      D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(327680, 0x20);
      D3D12DDIARG_CREATERESOURCE_0109 res_desc =
         texture_desc(256, 256, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x1);
      struct d3d12_resource *resource;
      HRESULT hr;

      prepare();
      dev_mem.backend = d3d12_fake_backend_table();
      d3d12_fake_backend_set_image_query_result(266240, 4096,
                                                D3D12_IMAGE_LAYOUT_AFBC, 1);
      d3d12_fake_backend_set_image_query_layout(
         PAN_WDDM_SHARED_MOD_AFBC_0X51, true);
      build_open_priv(&heap_desc, &res_desc);
      CHECK(open_priv_desc()->modifier == PAN_WDDM_SHARED_MOD_AFBC_0X51);
      CHECK(open_priv_desc()->row_pitch == 1024u);
      CHECK(open_priv_desc()->image_size == 266240u);
      open_records_reset();
      install_open_backend();
      open_sub_row_pitch[0] = 1024;
      open_sub_size[0] = 266240;
      memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
      memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
      hr = open_heap_and_resource(
         open_priv, sizeof(open_priv), &open_alloc_priv,
         sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1,
         no_session(), open_heap_mem, open_resource_mem);
      CHECK(hr == S_OK);
      CHECK(open_create_params.layout_mask ==
            D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC);
      resource = (struct d3d12_resource *)open_resource_mem;
      CHECK(resource->texture.opened && resource->texture.from_desc);
      CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_AFBC);
      CHECK(d3d12_resource_size(resource) == 266240u);
      destroy_heap_and_resource(open_heap_mem, open_resource_mem);
      dev_mem.backend = d3d12_fake_backend_table();
      check_allocations();
   }

   /* u-interleaved：256×256、描述块的 WSI 行距 1024（内部 16384 / 16）。 */
   {
      D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(262144, 0x2);
      D3D12DDIARG_CREATERESOURCE_0109 res_desc =
         texture_desc(256, 256, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x80);
      struct d3d12_resource *resource;
      HRESULT hr;

      prepare();
      dev_mem.backend = d3d12_fake_backend_table();
      d3d12_fake_backend_set_image_query_result(
         262144, 4096, D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 1);
      d3d12_fake_backend_set_image_query_layout(
         PAN_WDDM_SHARED_MOD_U_INTERLEAVED, true);
      build_open_priv(&heap_desc, &res_desc);
      CHECK(open_priv_desc()->modifier == PAN_WDDM_SHARED_MOD_U_INTERLEAVED);
      CHECK(open_priv_desc()->row_pitch == 1024u);
      open_records_reset();
      install_open_backend();
      /* 建成后的子资源交内部 tile 行距 16384，打开方除以 16 得 1024。 */
      open_sub_row_pitch[0] = 16384;
      open_sub_size[0] = 262144;
      memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
      memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
      hr = open_heap_and_resource(
         open_priv, sizeof(open_priv), &open_alloc_priv,
         sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1,
         no_session(), open_heap_mem, open_resource_mem);
      CHECK(hr == S_OK);
      CHECK(open_create_params.layout_mask ==
            D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER);
      CHECK(open_create_params.modifier == PAN_WDDM_SHARED_MOD_U_INTERLEAVED);
      CHECK(open_create_params.row_pitch == 0u);
      resource = (struct d3d12_resource *)open_resource_mem;
      CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_U_INTERLEAVED);
      CHECK(d3d12_resource_size(resource) == 262144u);
      destroy_heap_and_resource(open_heap_mem, open_resource_mem);
      dev_mem.backend = d3d12_fake_backend_table();
      check_allocations();
   }

   /* 7 级 mip 线性：256×256、mip 0 行距 1024。 */
   {
      D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(458752, 0x2);
      D3D12DDIARG_CREATERESOURCE_0109 res_desc =
         texture_desc(256, 256, 0, 7, DXGI_FORMAT_R8G8B8A8_UNORM, 0x10);
      struct d3d12_resource *resource;
      HRESULT hr;

      prepare();
      dev_mem.backend = d3d12_fake_backend_table();
      d3d12_fake_backend_set_image_query_result(349504, 4096,
                                                D3D12_IMAGE_LAYOUT_LINEAR, 1);
      d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR,
                                                true);
      build_open_priv(&heap_desc, &res_desc);
      CHECK(open_priv_desc()->mip_levels == 7u);
      CHECK(open_priv_desc()->row_pitch == 1024u);
      open_records_reset();
      install_open_backend();
      open_sub_row_pitch[0] = 1024;
      open_sub_size[0] = 349504;
      memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
      memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
      hr = open_heap_and_resource(
         open_priv, sizeof(open_priv), &open_alloc_priv,
         sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1,
         no_session(), open_heap_mem, open_resource_mem);
      CHECK(hr == S_OK);
      CHECK(open_create_params.layout_mask ==
            D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER);
      CHECK(open_create_params.modifier == PAN_WDDM_SHARED_MOD_LINEAR);
      CHECK(open_create_params.row_pitch == 0u);
      CHECK(open_create_params.mip_levels == 7u);
      resource = (struct d3d12_resource *)open_resource_mem;
      CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_LINEAR);
      CHECK(d3d12_resource_size(resource) == 349504u);
      destroy_heap_and_resource(open_heap_mem, open_resource_mem);
      dev_mem.backend = d3d12_fake_backend_table();
      check_allocations();
   }
}

/* PanVK 导出的 AFBC 0x51 纹理写的资源级私有数据：头部 56 字节全 0；描述块的
 * 标志 0xb（HAS_RESOURCE | CROSS_API | VK_EXPORT，开发板实测 desc_flags=0xb），
 * 堆照 PanVK 导出的写法（L0、NOT_AVAILABLE、三类资源都允许、对齐 65536、大小
 * alloc_size），资源 R8G8B8A8_UNORM，布局一段取两个前端共用的布局函数对同一组
 * 属性算出的值（PanVK 导出时按它自己的图像布局写，两者相同才置 CROSS_API）。
 * 分配私有数据取开发板实测的 alloc_flags=0x0、alloc_size。 */
static void
build_vk_afbc_export_priv(unsigned width, unsigned height, unsigned mips,
                          unsigned layers, uint64_t alloc_size,
                          struct pan_wddm_shared_layout_facts *out_facts)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(alloc_size, 0x26);
   struct pan_wddm_shared_desc desc;

   CHECK(pan_wddm_shared_layout_recompute(
      10, PIPE_FORMAT_R8G8B8A8_UNORM, MALI_TEXTURE_DIMENSION_2D, width, height,
      layers, mips, PAN_WDDM_SHARED_MOD_AFBC_0X51, 1, 0, out_facts));
   memset(&desc, 0, sizeof(desc));
   desc.magic = PAN_WDDM_SHARED_DESC_MAGIC;
   desc.version = PAN_WDDM_SHARED_DESC_VERSION;
   desc.size = (uint16_t)sizeof(desc);
   desc.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                PAN_WDDM_SHARED_DESC_F_CROSS_API |
                PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   desc.heap_byte_size = alloc_size;
   desc.heap_alignment = 65536;
   desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   desc.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
   desc.heap_flags = PAN_WDDM_SHARED_HEAP_FLAGS_ALLOW_ALL;
   desc.resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D;
   desc.format = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.width = width;
   desc.height = height;
   desc.depth_or_array_size = layers;
   desc.mip_levels = mips;
   desc.sample_count = 1;
   desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
   desc.resource_flags = 0;
   desc.plane_count = 1;
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_AFBC;
   desc.modifier = out_facts->modifier;
   desc.image_size = out_facts->image_size;
   desc.row_pitch = out_facts->row_pitch;
   desc.slice_pitch = out_facts->slice_pitch;
   CHECK(desc.flags == 0xbu);
   CHECK(pan_wddm_shared_priv_pack(NULL, &desc, open_priv, sizeof(open_priv)));
   d3d12_heap_alloc_priv2(&heap_desc, &open_alloc_priv);
   open_alloc_priv.Base.Flags = 0;
   open_alloc_priv.Size = alloc_size;
}

/* 打开一份 Vulkan 导出的 AFBC 纹理，期望按显式修饰符路线建出：修饰符是描述块
 * 记下的 0x0800000000000051，级数与层数取资源描述，不交行距。 */
static void
check_open_vk_afbc(unsigned width, unsigned height, unsigned mips,
                   unsigned layers, uint64_t alloc_size)
{
   struct pan_wddm_shared_layout_facts facts;
   struct d3d12_resource *resource;
   HRESULT hr;

   CHECK(pan_wddm_shared_layout(10, PIPE_FORMAT_R8G8B8A8_UNORM,
                                MALI_TEXTURE_DIMENSION_2D, width, height,
                                layers, mips, PAN_WDDM_SHARED_MOD_AFBC_0X51, 0,
                                &open_sub_layout));
   prepare();
   build_vk_afbc_export_priv(width, height, mips, layers, alloc_size, &facts);
   /* 开发板实测的分配大小装得下这份布局。 */
   CHECK(facts.image_size <= alloc_size);
   CHECK(facts.image_size == open_sub_layout.data_size_B);
   dev_mem.backend = d3d12_fake_backend_table();
   d3d12_fake_backend_set_image_query_result(facts.image_size, 4096,
                                             D3D12_IMAGE_LAYOUT_AFBC, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_AFBC_0X51,
                                             true);
   open_records_reset();
   install_open_backend();
   open_sub_from_layout = true; /* open_sub_layout 在上面按同一组属性算好 */

   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
   hr = open_heap_and_resource(
      open_priv, sizeof(open_priv), &open_alloc_priv, sizeof(open_alloc_priv),
      TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1, no_session(), open_heap_mem,
      open_resource_mem);
   CHECK(hr == S_OK);
   CHECK(open_create_count == 1u);
   CHECK(open_create_params.layout_mask ==
         D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER);
   CHECK(open_create_params.modifier == 0x0800000000000051ull);
   CHECK(open_create_params.row_pitch == 0u);
   CHECK(open_create_params.mip_levels == mips);
   CHECK(open_create_params.depth_or_layers == layers);
   CHECK(open_query_params.layout_mask ==
         D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER);
   CHECK(!sink_contains("opened texture rejected"));

   resource = (struct d3d12_resource *)open_resource_mem;
   CHECK(resource->texture.opened && resource->texture.from_desc);
   CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_AFBC);
   CHECK(resource->texture.subresource_count == mips * layers);
   CHECK(d3d12_resource_size(resource) == facts.image_size);
   destroy_heap_and_resource(open_heap_mem, open_resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* 25b. 打开 Vulkan 导出的多级与多层 AFBC 纹理（开发板实测 vkinterop -ext d3d12 的
 *      x_d3d12_mips_layers 两项：256×256 7 级 alloc_size=360448；64×64 4 层
 *      alloc_size=69632）。这两份描述块按可显示 AFBC 路线建时，PanVK 以"a
 *      displayable image has 1 mip level"与"... 1 array layer"拒绝，打开入口回
 *      0x8007000e。后端建图失败（PanVK 回 0x80004005）时，入口仍回 E_OUTOFMEMORY，
 *      原因行写出路线、修饰符、级数、层数与 32 位的 HRESULT。 */
static void
case_open_texture_vk_afbc_mips_layers(void)
{
   struct pan_wddm_shared_layout_facts facts;
   int i;

   check_open_vk_afbc(256, 256, 7, 1, 360448ull);
   check_open_vk_afbc(64, 64, 1, 4, 69632ull);

   prepare();
   build_vk_afbc_export_priv(256, 256, 7, 1, 360448ull, &facts);
   dev_mem.backend = d3d12_fake_backend_table();
   d3d12_fake_backend_set_image_query_result(facts.image_size, 4096,
                                             D3D12_IMAGE_LAYOUT_AFBC, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_AFBC_0X51,
                                             true);
   d3d12_fake_backend_fail_image_create((long)0x80004005);
   for (i = 0; i < 2; i++) {
      memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
      memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
      CHECK(open_heap_and_resource(
               open_priv, sizeof(open_priv), &open_alloc_priv,
               sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM, 1,
               no_session(), open_heap_mem,
               open_resource_mem) == E_OUTOFMEMORY);
      CHECK_OPEN_MEM_ZERO();
   }
   CHECK(sink_count("route=AFBC explicit modifier modifier=0x0800000000000051 "
                    "mips=7 layers=1: image_create=2147500037 (the backend "
                    "could not create the image on the borrowed allocation: "
                    "HRESULT 0x80004005)") == 1);
   CHECK(!sink_contains("18446744071562084357"));
   d3d12_fake_backend_fail_image_create(S_OK);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* 26. 打开纹理的拒绝：每条原因只写第一次、返回 E_OUTOFMEMORY、失败之后堆的
 *     私有内存为零值、没有残留。 */
static void
case_open_texture_rejections(void)
{
   struct pan_wddm_shared_head head;
   uint64_t alloc_size = round_64k((uint64_t)7680 * 1080);
   int i;

   /* 头部来源、布局与共用函数不同：写第一处不同并拒绝。 */
   prepare();
   dev_mem.backend = d3d12_fake_backend_table();
   d3d12_fake_backend_set_image_query_result((uint64_t)7680 * 1080, 65536,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR,
                                             false);
   open_records_reset();
   install_open_backend();
   open_sub_row_pitch[0] = 7680;
   dwm_shared_head(&head);
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
   for (i = 0; i < 2; i++)
      CHECK(open_head_texture(&head, alloc_size, open_resource_mem) ==
            E_OUTOFMEMORY);
   CHECK(sink_count("data size") == 1);
   CHECK_OPEN_MEM_ZERO();

   /* 建成之后的图像大小超过分配：7 级 mip 的头部不核总大小，查询交回的大小
    * 超过分配时由打开方拒绝。 */
   prepare();
   dev_mem.backend = d3d12_fake_backend_table();
   d3d12_fake_backend_set_image_query_result(200000, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR, true);
   open_records_reset();
   install_open_backend();
   open_sub_row_pitch[0] = 256;
   memset(&head, 0, sizeof(head));
   head.magic = PAN_WDDM_SHARED_HEAD_MAGIC;
   head.version = PAN_WDDM_SHARED_HEAD_VERSION;
   head.width = 64;
   head.height = 64;
   head.pitch = 256;
   head.format = 28;
   head.bind_flags = PAN_WDDM_SHARED_BIND_SHADER_RESOURCE;
   head.misc_flags = PAN_WDDM_SHARED_MISC_SHARED;
   head.mip_levels = 7;
   head.array_size = 1;
   head.sample_count = 1;
   head.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
   for (i = 0; i < 2; i++)
      CHECK(open_head_texture(&head, 8192, open_resource_mem) ==
            E_OUTOFMEMORY);
   CHECK(sink_count("the built image takes") == 1);
   CHECK(image_call("image:destroy", 0) != NULL);
   CHECK_OPEN_MEM_ZERO();
   /* 堆已打开、纹理失败：刚打开的堆拆掉（两次各放一次内存对象），这次打开没交给
    * 堆对象，仍归运行时，不调 pfnDeallocateCb。 */
   CHECK(memory_call_count("memory:free") == 2);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);

   /* 描述块的行距小于一行像素：64×64 R8G8B8A8 的行距 64 小于 256。 */
   {
      D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0x2);
      D3D12DDIARG_CREATERESOURCE_0109 res_desc =
         texture_desc(64, 64, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x10);
      struct pan_wddm_shared_desc *desc;

      prepare();
      dev_mem.backend = d3d12_fake_backend_table();
      d3d12_fake_backend_set_image_query_result(8448, 4096,
                                                D3D12_IMAGE_LAYOUT_LINEAR, 1);
      d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR,
                                                true);
      build_open_priv(&heap_desc, &res_desc);
      desc = (struct pan_wddm_shared_desc *)(open_priv +
                                             PAN_WDDM_SHARED_HEAD_BYTES);
      desc->row_pitch = 64;
      open_records_reset();
      install_open_backend();
      memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
      memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
      for (i = 0; i < 2; i++)
         CHECK(open_heap_and_resource(
                  open_priv, sizeof(open_priv), &open_alloc_priv,
                  sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION,
                  TEST_OPEN_HKM, 1, no_session(), open_heap_mem,
                  open_resource_mem) == E_OUTOFMEMORY);
      CHECK(sink_count("smaller than one row of pixels") == 1);
      CHECK_OPEN_MEM_ZERO();
   }

   /* 建成图像的修饰符不等于计划：头部来源的计划是线性，后端交回 0x92。 */
   prepare();
   dev_mem.backend = d3d12_fake_backend_table();
   d3d12_fake_backend_set_image_query_result((uint64_t)7680 * 1080, 65536,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   d3d12_fake_backend_set_image_query_layout(0x0800000000000092ull, true);
   open_records_reset();
   install_open_backend();
   open_sub_row_pitch[0] = 7680;
   dwm_shared_head(&head);
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
   for (i = 0; i < 2; i++)
      CHECK(open_head_texture(&head, alloc_size, open_resource_mem) ==
            E_OUTOFMEMORY);
   CHECK(sink_count("Modifier=0 (the shared private data records 0, the "
                    "layout this process builds has 576460752303423634: "
                    "differs from the modifier of the layout this process "
                    "uses)") == 1);
   CHECK_OPEN_MEM_ZERO();

   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations();
}

/* 19. 只建堆的描述块而运行时给了资源私有内存：两边不一致，拒绝。 */
static void
case_open_texture_and_head(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = texture_heap(65536, 0x2);
   int i;

   prepare();
   dev_mem.backend = d3d12_fake_backend_table();
   build_open_priv(&heap_desc, NULL);
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
   for (i = 0; i < 2; i++)
      CHECK(open_heap_and_resource(
               open_priv, PAN_WDDM_SHARED_PRIV_BYTES, &open_alloc_priv,
               sizeof(open_alloc_priv), TEST_OPEN_HALLOCATION, TEST_OPEN_HKM,
               1, no_session(), open_heap_mem, open_resource_mem) ==
            E_OUTOFMEMORY);
   CHECK(sink_count("the description block carries no resource") == 1);
   CHECK_OPEN_MEM_ZERO();
   check_allocations();
}

/* 内核驱动在标准分配查询里写给 bytes 字节跨适配器堆的 88 字节（driver/stdalloc.h
 * 的 RkgStdPlan 与 RkgStdFillPriv，内核驱动用同一份）：开发板实测 bytes=65536，
 * dxgkrnl 交给内核驱动的是 GDI 子类型 7、65536×1、格式 0。 */
static RKG_STD_ALLOC_PRIV
xa_heap_priv(uint32_t bytes)
{
   RKG_STD_IN in;
   RKG_STD_PLAN p;
   RKG_STD_ALLOC_PRIV s;

   memset(&in, 0, sizeof(in));
   in.StdType = RKG_STD_TYPE_GDI;
   in.Width = bytes;
   in.Height = 1u;
   in.Format = 0u;
   in.GdiType = RKG_STD_GDI_XA;
   memset(&s, 0, sizeof(s));
   CHECK(RkgStdPlan(&in, &p) == 1 && p.Result == RKG_STD_OK);
   RkgStdFillPriv(&in, &p, &s);
   return s;
}

static RKG_STD_ALLOC_PRIV
board_xa_heap_priv(void)
{
   return xa_heap_priv(65536u);
}

/* 跨适配器堆（OpenExistingHeapFromAddress 与运行时的自动面包屑缓冲）：资源级私有
 * 数据 0 字节，打开成 65536 字节、CPU 可见的线性缓冲堆；运行时随后在上面放置的
 * 缓冲有 GPU 地址，立即写入经地址查找表找得到它；可以映射；销毁只放内存对象。
 * 带资源私有内存打开时建一块覆盖整个堆的缓冲。 */
static void
case_open_xa_heap(void)
{
   RKG_STD_ALLOC_PRIV std = board_xa_heap_priv();
   D3D12DDIARG_CREATERESOURCE_0109 placed;
   D3D12DDI_HRTRESOURCE hrt;
   D3D12DDI_HHEAP hHeap;
   struct d3d12_heap *heap;
   struct d3d12_resource *resource;
   void *buffer = NULL;
   uint64_t offset = 0;
   uint64_t size = 0;
   void *map = NULL;
   HRESULT hr;

   /* 只建堆（hResource 为空）。 */
   prepare();
   dev_mem.backend = d3d12_fake_backend_table();
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   hr = open_heap_and_resource(NULL, 0, &std, sizeof(std),
                               TEST_OPEN_HALLOCATION, 0, 1, no_session(),
                               open_heap_mem, NULL);
   CHECK(hr == S_OK);
   heap = (struct d3d12_heap *)open_heap_mem;
   CHECK(d3d12_heap_is_created(heap));
   CHECK(d3d12_heap_is_opened(heap));
   CHECK(d3d12_heap_byte_size(heap) == 65536u);
   CHECK(d3d12_heap_allocation(heap) == TEST_OPEN_HALLOCATION);
   CHECK(d3d12_heap_desc(heap)->CPUPageProperty ==
         D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK);
   CHECK(d3d12_heap_desc(heap)->MemoryPool == D3D12DDI_MEMORY_POOL_L0);
   CHECK((unsigned)d3d12_heap_desc(heap)->Flags ==
         (unsigned)D3D12DDI_HEAP_FLAG_BUFFERS);
   CHECK(sink_contains("source=cross-adapter heap"));
   CHECK(sink_contains("allocation private flags=0x0004 no CPU mapping=no") ||
         !d3d12_log_verbose_enabled());

   /* memory_open：大小 65536、对齐 65536、CPU 可见三位，建 CPU 映射。 */
   CHECK(memory_call_count("memory:open") == 1);
   CHECK(memory_call("memory:open", 0)->h_allocation == TEST_OPEN_HALLOCATION);
   CHECK(memory_call("memory:open", 0)->size == 65536u);
   CHECK(memory_call("memory:open", 0)->alignment == 65536u);
   CHECK(memory_call("memory:open", 0)->vk_memory_properties ==
         (D3D12_HEAP_VK_MEMORY_DEVICE_LOCAL | D3D12_HEAP_VK_MEMORY_HOST_VISIBLE |
          D3D12_HEAP_VK_MEMORY_HOST_COHERENT));
   CHECK(memory_call("memory:open", 0)->no_mmap == false);
   CHECK(memory_call_count("buffer:create") == 1);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);

   /* 运行时放在这块堆上的面包屑缓冲（4096 字节，偏移 0；缓冲按 64 KiB 取整，
    * 65536 字节的堆只放得下偏移 0 的一块）：地址 = 堆地址，立即写入的目的地址
    * 经查找表命中堆的整块 VkBuffer。偏移 65536 放不下，按放置规则拒绝。 */
   board_shared_buffer_desc(&placed);
   placed.Width = 4096;
   placed.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)
      D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER;
   placed.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 65536;
   memset(&hrt, 0, sizeof(hrt));
   memset(resource_mem, 0, sizeof(resource_mem));
   CHECK(create_heap_and_resource(NULL, hrt, &placed, open_heap_mem,
                                  resource_mem) == E_INVALIDARG);
   placed.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 0;
   memset(resource_mem, 0, sizeof(resource_mem));
   CHECK(create_heap_and_resource(NULL, hrt, &placed, open_heap_mem,
                                  resource_mem) == S_OK);
   resource = (struct d3d12_resource *)resource_mem;
   CHECK(d3d12_resource_is_created(resource));
   CHECK(d3d12_resource_address(resource) == d3d12_heap_address(heap));
   CHECK(d3d12_va_map_lookup(&dev_mem.va_map,
                             d3d12_resource_address(resource) + 8u, &buffer,
                             &offset, &size) != 0);
   CHECK(buffer == d3d12_heap_backend_buffer(heap));
   CHECK(offset == 8u);

   /* WRITE_BACK 的堆可以映射。 */
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = open_heap_mem;
   CHECK(core_table.pfnMapHeap(make_device(), hHeap, &map) == S_OK);
   CHECK(map != NULL);
   core_table.pfnUnmapHeap(make_device(), hHeap);

   destroy_heap_and_resource(NULL, resource_mem);
   destroy_heap_and_resource(open_heap_mem, NULL);
   CHECK(memory_call_count("memory:free") == 1);
   check_open_closed();
   check_allocations();

   /* 带资源私有内存：偏移 0 上一块 65536 字节、带 CROSS_ADAPTER 的缓冲。 */
   prepare();
   dev_mem.backend = d3d12_fake_backend_table();
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
   hr = open_heap_and_resource(NULL, 0, &std, sizeof(std),
                               TEST_OPEN_HALLOCATION, 0, 1, no_session(),
                               open_heap_mem, open_resource_mem);
   CHECK(hr == S_OK);
   heap = (struct d3d12_heap *)open_heap_mem;
   resource = (struct d3d12_resource *)open_resource_mem;
   CHECK(d3d12_resource_is_created(resource));
   CHECK(d3d12_resource_offset(resource) == 0u);
   CHECK(d3d12_resource_size(resource) == 65536u);
   CHECK(d3d12_resource_desc(resource)->Width == 65536u);
   CHECK((unsigned)d3d12_resource_desc(resource)->Flags ==
         (unsigned)D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER);
   CHECK(d3d12_resource_address(resource) == d3d12_heap_address(heap));
   destroy_heap_and_resource(open_heap_mem, open_resource_mem);
   CHECK(memory_call_count("memory:free") == 1);
   check_allocations();

   /* 带资源私有内存、堆只有 4096 字节（页的整数倍，不是 64 KiB 的整数倍）：覆盖
    * 缓冲的大小等于堆的大小，不按缓冲的 64 KiB 取整，放得下。 */
   prepare();
   dev_mem.backend = d3d12_fake_backend_table();
   std = xa_heap_priv(4096u);
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   memset(open_resource_mem, 0xCD, sizeof(open_resource_mem));
   hr = open_heap_and_resource(NULL, 0, &std, sizeof(std),
                               TEST_OPEN_HALLOCATION, 0, 1, no_session(),
                               open_heap_mem, open_resource_mem);
   CHECK(hr == S_OK);
   heap = (struct d3d12_heap *)open_heap_mem;
   resource = (struct d3d12_resource *)open_resource_mem;
   CHECK(d3d12_heap_byte_size(heap) == 4096u);
   CHECK(memory_call("memory:open", 0)->size == 4096u);
   CHECK(d3d12_resource_is_created(resource));
   CHECK(d3d12_resource_offset(resource) == 0u);
   CHECK(d3d12_resource_size(resource) == 4096u);
   CHECK(d3d12_resource_desc(resource)->Width == 4096u);
   CHECK(d3d12_resource_address(resource) == d3d12_heap_address(heap));
   CHECK(!sink_contains("does not fit heap"));
   destroy_heap_and_resource(open_heap_mem, open_resource_mem);
   CHECK(memory_call_count("memory:free") == 1);
   check_allocations();
   std = board_xa_heap_priv();

   /* 标准分配私有数据被改坏（高 2）：拒绝写字段与取值、分配私有数据长度与魔数，
    * 堆私有内存为零值。 */
   prepare();
   dev_mem.backend = d3d12_fake_backend_table();
   std.Height = 2u;
   memset(open_heap_mem, 0xCD, sizeof(open_heap_mem));
   CHECK(open_heap_and_resource(NULL, 0, &std, sizeof(std),
                                TEST_OPEN_HALLOCATION, 0, 1, no_session(),
                                open_heap_mem, NULL) == E_OUTOFMEMORY);
   CHECK(sink_contains("RKG_STD_ALLOC_PRIV.Height=2"));
   CHECK(sink_contains("allocation PrivateDriverDataSize=88 magic=0x414b4752"));
   CHECK_OPEN_MEM_ZERO();
   CHECK(memory_call_count("memory:open") == 0);
   check_allocations();
}

int
main(void)
{
   create_device();
   setup_table();
   install_allocate_recorder();

   CHECK(d3d12_heap_private_size() <= sizeof(heap_mem));
   CHECK(d3d12_resource_private_size() <= sizeof(resource_mem));

   case_plan_heap_only();
   case_plan_buffer();
   case_plan_texture_afbc_0x51();
   case_plan_texture_afbc_8byte_pitch();
   case_plan_texture_u_interleaved();
   case_plan_texture_layout_differs();
   case_plan_texture_mips();
   case_plan_texture_depth_stencil();
   case_plan_texture_rebuild_shapes();
   case_plan_texture_row_major_rebuild();
   case_plan_texture_depth_stencil_typeless();
   case_plan_texture_depth_stencil_undefined();
   case_plan_verify_mismatch();
   case_plan_texture_created();
   case_plan_swapchain();
   case_plan_inactive();
   case_plan_embedded_heap();
   case_plan_texture_u_interleaved_ok();
   case_plan_texture_depth_stencil_msaa();
   case_plan_verify_rebuild_mismatch();
   case_plan_verify_board_mismatch();
   case_plan_texture_layers();
   case_plan_texture_256x256();
   case_plan_texture_board_implicit_heap();
   case_plan_texture_plan_fails();
   case_plan_texture_query_fails();
   case_plan_texture_explicit_unusable();
   case_plan_texture_explicit_reason_once();
   case_plan_texture_explicit_usable_shapes();
   case_plan_texture_explicit_query_fails();
   case_plan_texture_row_major();
   case_plan_texture_row_major_placed();
   case_plan_texture_depth_placed_in_buffer_heap();
   case_plan_texture_same_shape_placed();
   case_open_heap_only();
   case_open_buffer();
   case_open_panvk_export();
   case_open_panvk_export_runtime();
   case_open_rejections();
   case_open_depth_stencil_shape();
   case_open_off_table_rebuild();
   case_open_texture_and_head();
   case_open_texture_from_desc();
   case_open_texture_dwm_head();
   case_open_texture_afbc_head();
   case_open_texture_mips_layers();
   case_open_texture_video_head();
   case_video_layout_recorded();
   case_open_texture_desc_three();
   case_open_texture_vk_afbc_mips_layers();
   case_open_texture_rejections();
   case_open_xa_heap();

   check_allocations();
   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0"));
   CHECK(d3d12_device_live_count() == 0);

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_shared_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
