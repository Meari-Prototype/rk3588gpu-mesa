/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 建设备途中失败时的返回值的 PC 单测（meson test，仅 x64 host）。用真的
 * pan_wddm_kmod.c / pan_wddm_kmod_submit.c（链 libpankmod_lib），传输层换成
 * 下面这张假表；PanVK 一侧的判定取自 panvk_device_init.h（只含内联函数与常量）。
 *
 * 开发板上的两件事：
 *   - 一致性测试让应用的分配回调逐次失败。轮到 pan_wddm_kmod_dev 这一次分配
 *     失败时，标准错误有 "failed to allocate a pan_wddm_kmod_dev object" 与
 *     "cannot create WDDM kmod device for adapter 000000000000b7d4"，本驱动把
 *     这个适配器跳过并返回 VK_SUCCESS 与 0 个设备，加载器返回
 *     VK_ERROR_INITIALIZATION_FAILED [开发板实测]。
 *   - 同一进程保有 2 台逻辑设备之后再逐台建 32 台，建到进程里第 26 台时
 *     Escape(TILER_HEAP_CREATE) 的内层状态是 0xC000009A
 *     （STATUS_INSUFFICIENT_RESOURCES），vkCreateDevice 返回
 *     VK_ERROR_INITIALIZATION_FAILED [开发板实测]。
 *   - 同一条一致性测试用例里，轮到 0xa00000 字节的驱动内部 BO 的
 *     pan_wddm_kmod_bo 对象（248 字节）这一次分配失败时，标准错误先有
 *     "failed to allocate a pan_wddm_kmod_bo object (248 bytes from the device
 *     allocator)"，下一行却是 "panvk: out of device memory: driver-internal BO
 *     needs 0xa00000 bytes (align 0x0): pan_kmod_bo_alloc returned NULL (the
 *     kmod backend line above has the OS status); GPU VA used 0x120600 of
 *     0xfe000000 [0x202000000, 0x300000000), largest free block 0xfde00000"
 *     [开发板实测]：没有调用内核，没有 OS 状态，GPU 内存也没有不足。
 *
 * 覆盖：
 *   1. 建 tiler 堆的内层状态与通道返回值各取内存不足、设备移除、拒绝访问与
 *      其它失败，核对 kmod 的返回值，再核对 PanVK 换成的 VkResult。
 *   2. 分配器按 PanVK 的约定（失败时把 errno 置成 -ENOMEM）在第 1、2、3 次分配
 *      失败：建 kmod 设备、建 VM、建 BO 各自返回空指针，返回时 errno 仍是
 *      -ENOMEM，已建的分页队列与分配都已销毁，分配器里没有留下的对象。
 *   3. 枚举回调对物理设备初始化结果的处理；建设备内部步骤的 VkResult 的处理。
 *   4. tiler 堆初始块数与每进程内核对象地址预留区：按内核驱动的分配规则重放
 *      逐台建设备，初始 5 块时在第 26 台失败（与开发板相同），现用的初始块数
 *      装得下 34 台。
 *   5. 建 BO 失败的原因：主机分配失败、内核返回失败、内核没有给句柄、后端不
 *      支持的参数各一遍，核对 kmod 交出的原因，再核对 PanVK 据此得出的计数
 *      种类、VkResult 与原因行的全文。
 *
 * 只输出文本，不建窗口，不访问开发板。末行 RESULT PASS，退出码非 0 表示失败。
 * 文档：UMC-KMOD-DEV
 */

#include "pan_kmod.h"
#include "pan_wddm_kmod.h"
#include "pan_wddm_kmod_priv.h"
#include "pan_wddm_xport.h"

#include "vulkan/panvk_device_init.h"
#include "vulkan/panvk_va_budget.h"

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned fails;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                \
         fails++;                                                              \
      }                                                                        \
   } while (0)

/* 开发板上见过或 SDK 给出的状态码 [SDK: shared/ntstatus.h] */
#define NT_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009AL) /* 开发板实测 */
#define NT_NO_MEMORY              ((NTSTATUS)0xC0000017L)
#define NT_NO_VIDEO_MEMORY        ((NTSTATUS)0xC01E0100L)
#define NT_DEVICE_REMOVED         ((NTSTATUS)0xC00002B6L)
#define NT_ACCESS_DENIED          ((NTSTATUS)0xC0000022L)
#define NT_UNSUCCESSFUL           ((NTSTATUS)0xC0000001L)
#define NT_INVALID_PARAMETER      ((NTSTATUS)0xC000000DL)

/* 开发板上本驱动适配器的 LUID 00000000:0000B7D4 [开发板实测] */
#define BOARD_LUID 0x000000000000B7D4ull

/* ---- 假传输表 ----------------------------------------------------------- */

static struct {
   /* 建 tiler 堆这一条 Escape 的通道返回值与信封里的内层状态 */
   NTSTATUS heap_nt;
   int32_t heap_status;

   unsigned pq_creates, pq_destroys;
   unsigned alloc_creates, alloc_destroys;

   /* 建分配的返回值；alloc_no_handle 为 true 时返回成功但不给句柄 */
   NTSTATUS alloc_nt;
   bool alloc_no_handle;
} fake;

static UINT64 paging_mem;

static NTSTATUS
fake_escape(void *ctx, D3DKMT_ESCAPE *args, uint64_t hcontext)
{
   rkgpu_esc_hdr *h = args->pPrivateDriverData;

   (void)ctx;
   (void)hcontext;

   if (h->code == RKGPU_ESC_PANTHOR_TILER_HEAP_CREATE) {
      struct rkgpu_panthor_tiler_heap_create thc;

      if (fake.heap_nt != 0)
         return fake.heap_nt;
      h->status = fake.heap_status;
      if (fake.heap_status != 0)
         return 0;

      /* 成功：回填三个出参，取值是开发板上第一个堆的地址 [开发板实测:
       * heap ctx 0x200000、首块 0x600000] */
      memcpy(&thc, (uint8_t *)h + RKGPU_ESC_ARGS_OFFSET, sizeof(thc));
      thc.handle = 7;
      thc.tiler_heap_ctx_gpu_va = 0x200000;
      thc.first_heap_chunk_gpu_va = 0x600000;
      memcpy((uint8_t *)h + RKGPU_ESC_ARGS_OFFSET, &thc, sizeof(thc));
      return 0;
   }

   return 0;   /* DEV_QUERY 等：缓冲全 0 = 内层状态 0 = 成功 */
}

static NTSTATUS
fake_create_pq(void *ctx, D3DKMT_CREATEPAGINGQUEUE *args)
{
   (void)ctx;
   fake.pq_creates++;
   args->hPagingQueue = 0x51;
   args->hSyncObject = 0x52;
   args->FenceValueCPUVirtualAddress = &paging_mem;
   return 0;
}

static NTSTATUS
fake_destroy_pq(void *ctx, D3DDDI_DESTROYPAGINGQUEUE *args)
{
   (void)ctx;
   (void)args;
   fake.pq_destroys++;
   return 0;
}

static NTSTATUS
fake_create_allocation2(void *ctx, D3DKMT_CREATEALLOCATION *args)
{
   (void)ctx;
   fake.alloc_creates++;
   if (fake.alloc_nt != 0)
      return fake.alloc_nt;
   if (fake.alloc_no_handle)
      return 0;
   for (UINT i = 0; i < args->NumAllocations; i++)
      args->pAllocationInfo2[i].hAllocation = 0x9100 + fake.alloc_creates;
   return 0;
}

static NTSTATUS
fake_destroy_allocation2(void *ctx, D3DKMT_DESTROYALLOCATION2 *args,
                         uint64_t h_rt_resource)
{
   (void)ctx;
   (void)args;
   (void)h_rt_resource;
   fake.alloc_destroys++;
   return 0;
}

static struct pan_wddm_xport xp;

static void
xp_fill(void)
{
   memset(&xp, 0, sizeof(xp));
   xp.escape = fake_escape;
   xp.create_paging_queue = fake_create_pq;
   xp.destroy_paging_queue = fake_destroy_pq;
   xp.create_allocation2 = fake_create_allocation2;
   xp.destroy_allocation2 = fake_destroy_allocation2;
}

/* ---- 分配器：与 PanVK 的 panvk_kmod_zalloc 同一约定 ------------------------ */

static struct {
   unsigned calls;    /* 已经要过几次 */
   unsigned fail_at;  /* 第几次失败（从 1 数），0 = 不失败 */
   int live;          /* 还没释放的对象数 */
   size_t fail_size;  /* 失败的那一次要的字节数 */
} ta;

static void *
test_zalloc(const struct pan_kmod_allocator *a, size_t size, bool transient)
{
   (void)a;
   (void)transient;

   if (++ta.calls == ta.fail_at) {
      /* PanVK 的分配器在 VkAllocationCallbacks 返回空指针时这样置 errno */
      errno = -ENOMEM;
      ta.fail_size = size;
      return NULL;
   }

   ta.live++;
   return calloc(1, size);
}

static void
test_free(const struct pan_kmod_allocator *a, void *ptr)
{
   (void)a;
   if (ptr)
      ta.live--;
   free(ptr);
}

static const struct pan_kmod_allocator test_allocator = {
   .zalloc = test_zalloc,
   .free = test_free,
};

static struct pan_kmod_dev *
make_dev(void)
{
   return pan_wddm_kmod_dev_create_with_xport(&xp, NULL, 0, 0, BOARD_LUID, 0,
                                              &test_allocator);
}

/* ---- 1. 建 tiler 堆的返回值 ---------------------------------------------- */

static int
heap_create(struct pan_kmod_dev *dev, NTSTATUS nt, NTSTATUS status,
            struct pan_wddm_tiler_heap_info *info)
{
   /* 建参取 PanVK 现用的值 */
   const struct pan_wddm_tiler_heap_params thp = {
      .chunk_size = PANVK_CSF_TILER_CHUNK_SIZE,
      .initial_chunks = PANVK_CSF_TILER_INITIAL_CHUNKS,
      .max_chunks = PANVK_CSF_TILER_MAX_CHUNKS,
      .target_in_flight = 65535,
   };

   fake.heap_nt = nt;
   fake.heap_status = (int32_t)status;
   memset(info, 0, sizeof(*info));
   return pan_wddm_kmod_tiler_heap_create(dev, &thp, info);
}

static void
test_tiler_heap_status(void)
{
   struct pan_wddm_tiler_heap_info info;
   struct pan_kmod_dev *dev;
   int ret;

   memset(&ta, 0, sizeof(ta));
   dev = make_dev();
   CHECK(dev != NULL);
   if (!dev)
      return;

   /* 开发板实测：内层状态 0xC000009A */
   ret = heap_create(dev, 0, NT_INSUFFICIENT_RESOURCES, &info);
   CHECK(ret == -ENOMEM);
   CHECK(panvk_kmod_ret_to_result(ret) == VK_ERROR_OUT_OF_DEVICE_MEMORY);

   /* 内存不足的另外两个状态码，内层状态与通道返回值各一遍 */
   CHECK(heap_create(dev, 0, NT_NO_MEMORY, &info) == -ENOMEM);
   CHECK(heap_create(dev, 0, NT_NO_VIDEO_MEMORY, &info) == -ENOMEM);
   CHECK(heap_create(dev, NT_INSUFFICIENT_RESOURCES, 0, &info) == -ENOMEM);
   CHECK(heap_create(dev, NT_NO_MEMORY, 0, &info) == -ENOMEM);

   /* 其它失败不算内存不足 */
   ret = heap_create(dev, 0, NT_INVALID_PARAMETER, &info);
   CHECK(ret == -1);
   CHECK(panvk_kmod_ret_to_result(ret) == VK_ERROR_INITIALIZATION_FAILED);
   ret = heap_create(dev, NT_UNSUCCESSFUL, 0, &info);
   CHECK(ret == -1);

   ret = heap_create(dev, 0, NT_ACCESS_DENIED, &info);
   CHECK(ret == -EACCES);
   CHECK(panvk_kmod_ret_to_result(ret) == VK_ERROR_INITIALIZATION_FAILED);

   /* 成功：三个出参原样带回 */
   ret = heap_create(dev, 0, 0, &info);
   CHECK(ret == 0);
   CHECK(panvk_kmod_ret_to_result(ret) == VK_SUCCESS);
   CHECK(info.handle == 7 && info.tiler_heap_ctx_gpu_va == 0x200000 &&
         info.first_heap_chunk_gpu_va == 0x600000);

   /* 设备移除放在最后：之后这个设备的调用都按已移除处理 */
   ret = heap_create(dev, NT_DEVICE_REMOVED, 0, &info);
   CHECK(ret == -ENODEV);
   CHECK(panvk_kmod_ret_to_result(ret) == VK_ERROR_DEVICE_LOST);

   pan_kmod_dev_destroy(dev);
   CHECK(ta.live == 0);
}

/* ---- 2. 分配器逐次失败 ---------------------------------------------------- */

/* 依次建 kmod 设备、VM、BO，再按相反的顺序销毁。返回建成了几步 */
static unsigned
create_chain(void)
{
   struct pan_kmod_dev *dev;
   struct pan_kmod_vm *vm;
   struct pan_kmod_bo *bo;
   unsigned steps = 0;

   errno = 0;
   dev = make_dev();
   if (!dev)
      return steps;
   steps++;

   vm = pan_kmod_vm_create(dev, PAN_KMOD_VM_FLAG_AUTO_VA, 0, 0);
   if (vm) {
      steps++;

      bo = pan_kmod_bo_alloc(dev, vm, 4096, PAN_KMOD_BO_FLAG_NO_MMAP);
      if (bo) {
         steps++;
         pan_kmod_bo_put(bo);
      }
      pan_kmod_vm_destroy(vm);
   }

   pan_kmod_dev_destroy(dev);
   return steps;
}

static void
test_alloc_failures(void)
{
   /* 不失败：三步都成，三次分配，全部释放 */
   memset(&ta, 0, sizeof(ta));
   memset(&fake, 0, sizeof(fake));
   CHECK(create_chain() == 3);
   CHECK(ta.calls == 3);
   CHECK(ta.live == 0);
   CHECK(fake.pq_creates == 1 && fake.pq_destroys == 1);
   CHECK(fake.alloc_creates == 1 && fake.alloc_destroys == 1);

   /* 第 i 次分配失败：前 i - 1 步建成，第 i 步返回空指针 */
   for (unsigned i = 1; i <= 3; i++) {
      memset(&ta, 0, sizeof(ta));
      memset(&fake, 0, sizeof(fake));
      ta.fail_at = i;

      const unsigned steps = create_chain();

      CHECK(steps == i - 1);
      /* errno 在失败的那一步之后没有被日志改掉。后面销毁用的假表不动 errno */
      CHECK(errno == -ENOMEM);
      CHECK(ta.live == 0);
      CHECK(fake.pq_creates == fake.pq_destroys);
      CHECK(fake.alloc_creates == fake.alloc_destroys);
      /* 分配失败的那一步不应当已经建了内核对象 */
      CHECK(fake.pq_creates == (i > 2 ? 1u : 0u));
      CHECK(fake.alloc_creates == 0);
      printf("alloc failure #%u: steps=%u live=%d errno=%d\n", i, steps,
             ta.live, errno);
   }
   errno = 0;
}

/* ---- 3. PanVK 的两张判定表 ------------------------------------------------ */

static void
test_panvk_tables(void)
{
   /* 开发板实测的那一次：kmod 设备的分配失败，物理设备初始化的结果是
    * VK_ERROR_OUT_OF_HOST_MEMORY，枚举必须整次失败而不是跳过适配器 */
   CHECK(panvk_enum_adapter_action(VK_ERROR_OUT_OF_HOST_MEMORY) ==
         PANVK_ENUM_ADAPTER_ABORT_OOM);
   CHECK(panvk_enum_adapter_action(VK_SUCCESS) == PANVK_ENUM_ADAPTER_ADD);
   /* 适配器用不了的几种结果仍然跳过，不让同机其它驱动的设备跟着不可见 */
   CHECK(panvk_enum_adapter_action(VK_ERROR_INCOMPATIBLE_DRIVER) ==
         PANVK_ENUM_ADAPTER_SKIP);
   CHECK(panvk_enum_adapter_action(VK_ERROR_INITIALIZATION_FAILED) ==
         PANVK_ENUM_ADAPTER_SKIP);
   CHECK(panvk_enum_adapter_action(VK_ERROR_DEVICE_LOST) ==
         PANVK_ENUM_ADAPTER_SKIP);
   CHECK(panvk_enum_adapter_action(VK_ERROR_OUT_OF_DEVICE_MEMORY) ==
         PANVK_ENUM_ADAPTER_SKIP);

   /* 内部步骤的 VkResult：内存不足与设备丢失原样返回 */
   CHECK(panvk_create_step_result(VK_SUCCESS) == VK_SUCCESS);
   CHECK(panvk_create_step_result(VK_ERROR_OUT_OF_HOST_MEMORY) ==
         VK_ERROR_OUT_OF_HOST_MEMORY);
   CHECK(panvk_create_step_result(VK_ERROR_OUT_OF_DEVICE_MEMORY) ==
         VK_ERROR_OUT_OF_DEVICE_MEMORY);
   CHECK(panvk_create_step_result(VK_ERROR_DEVICE_LOST) == VK_ERROR_DEVICE_LOST);
   CHECK(panvk_create_step_result(VK_TIMEOUT) == VK_ERROR_INITIALIZATION_FAILED);
   CHECK(panvk_create_step_result(VK_ERROR_UNKNOWN) ==
         VK_ERROR_INITIALIZATION_FAILED);
}

/* ---- 4. 每进程内核对象地址预留区装得下几台逻辑设备 -------------------------- */

/* 内核驱动给每个进程的预留区：256 MiB，按 4 KiB 页记账；大于等于 2 MiB 的对象
 * 按 2 MiB 对齐，其余按 4 KiB [参考: driver/render.h 的 RKG_RESV_SIZE；
 * driver/vm.c 的 RkgKvaAlign]。分配取地址最低的空位 [推断]。 */
#define RESV_PAGES    ((256u << 20) / 4096u)
#define PAGES_2M      ((2u << 20) / 4096u)

static uint8_t resv_used[RESV_PAGES];

static bool
resv_take(uint32_t bytes)
{
   const uint32_t pages = (bytes + 4095u) / 4096u;
   const uint32_t align = bytes >= (2u << 20) ? PAGES_2M : 1u;

   for (uint32_t start = 0; start + pages <= RESV_PAGES; start += align) {
      uint32_t n = 0;

      while (n < pages && !resv_used[start + n])
         n++;
      if (n == pages) {
         memset(&resv_used[start], 1, pages);
         return true;
      }
   }
   return false;
}

/* 一台逻辑设备（一个 GPU 队列）在预留区里的内核对象，按建立顺序
 * [参考: driver/heap.c 的 RkgHeapCreate；driver/group.c 建组时的 RkgKboCreate]：
 * tiler 堆的初始块；组的同步对象一页（8 条队列 x 16 字节）；三条命令环各
 * 64 KiB（PanVK 建组时填的环长）。 */
static bool
resv_take_device(uint32_t initial_chunks)
{
   for (uint32_t i = 0; i < initial_chunks; i++) {
      if (!resv_take(PANVK_CSF_TILER_CHUNK_SIZE))
         return false;
   }
   if (!resv_take(8u * 16u))
      return false;
   for (unsigned i = 0; i < 3; i++) {
      if (!resv_take(64u * 1024u))
         return false;
   }
   return true;
}

/* 逐台建设备直到失败，返回建成的台数 */
static unsigned
resv_max_devices(uint32_t initial_chunks)
{
   unsigned n = 0;

   memset(resv_used, 0, sizeof(resv_used));
   /* 进程的堆池：128 个堆上下文、每个 64 字节，建第一个堆时分
    * [参考: driver/heap.c 的 RkgHeapPoolCreate；堆上下文的步长本板 64 字节] */
   if (!resv_take(128u * 64u))
      return 0;
   while (n < 128 && resv_take_device(initial_chunks))
      n++;
   return n;
}

static void
test_tiler_heap_budget(void)
{
   /* 开发板实测：初始 5 块时，进程里第 26 台逻辑设备建堆失败 */
   const unsigned with_5 = resv_max_devices(5);
   /* 一致性测试同时保有的台数：用例开始前进程里已有 2 台，用例再建 32 台
    * [开发板实测: "Creating 32 VkDevice objects"，此前的逻辑设备 1、2 仍在] */
   const unsigned needed = 2 + 32;
   const unsigned now = resv_max_devices(PANVK_CSF_TILER_INITIAL_CHUNKS);

   printf("reservation model: %u devices with 5 initial chunks, %u with %u\n",
          with_5, now, (unsigned)PANVK_CSF_TILER_INITIAL_CHUNKS);
   CHECK(with_5 == 25);
   CHECK(now >= needed);
   /* 初始块数不能是 0，也不能超过上限（内核驱动拒绝这两种） */
   CHECK(PANVK_CSF_TILER_INITIAL_CHUNKS >= 1 &&
         PANVK_CSF_TILER_INITIAL_CHUNKS <= PANVK_CSF_TILER_MAX_CHUNKS);
}

/* ---- 5. 建 BO 失败的原因 --------------------------------------------------- */

/* 开发板实测：驱动内部 BO 的字节数、出错时刻逻辑设备的 VA 堆状态。
 * pan_wddm_kmod_bo 对象的大小不写死：开发板实测是 248 字节，之后结构增删成员时
 * 大小随之变化，32 位与 64 位也不同。这里要核的是"原因里写出了这次主机分配要的
 * 对象大小"，期望值取测试分配器看到的那一次请求的字节数（ta.fail_size），
 * 并核它等于 pan_wddm_kmod_bo_object_size()（本构建的结构大小）。 */
#define BOARD_BO_SIZE       0xa00000ull
static const struct panvk_va_stats board_va = {
   .start = 0x202000000ull,
   .size = 0xfe000000ull,
   .used = 0x120600ull,
   .largest_free = 0xfde00000ull,
};

/* 调用前把 *why 填成与任何原因都不同的值，证明结果是这一次调用写的 */
static struct pan_kmod_bo *
bo_alloc_why(struct pan_kmod_dev *dev, struct pan_kmod_vm *vm, uint64_t size,
             uint32_t flags, struct pan_kmod_alloc_failure *why)
{
   memset(why, 0xa5, sizeof(*why));
   return pan_kmod_bo_alloc_why(dev, vm, size, flags, why);
}

static void
test_bo_alloc_failure_reason(void)
{
   struct pan_kmod_alloc_failure why;
   struct pan_kmod_dev *dev;
   struct pan_kmod_vm *vm;
   struct pan_kmod_bo *bo;
   char line[512];
   char expect[512];

   memset(&ta, 0, sizeof(ta));
   memset(&fake, 0, sizeof(fake));
   dev = make_dev();
   vm = dev ? pan_kmod_vm_create(dev, PAN_KMOD_VM_FLAG_AUTO_VA, 0, 0) : NULL;
   CHECK(dev != NULL && vm != NULL);
   if (!dev || !vm)
      return;

   const int live_before = ta.live;

   /* 主机分配失败（开发板实测的那一次）：下一次分配就是 pan_wddm_kmod_bo */
   ta.fail_at = ta.calls + 1;
   errno = 0;
   bo = bo_alloc_why(dev, vm, BOARD_BO_SIZE, 0, &why);
   CHECK(bo == NULL);
   CHECK(why.reason == PAN_KMOD_ALLOC_FAIL_HOST_MEMORY);
   CHECK(why.what != NULL && !strcmp(why.what, "pan_wddm_kmod_bo"));
   CHECK(why.host_size == ta.fail_size);
   /* 请求的是整个 pan_wddm_kmod_bo，比内嵌在开头的 pan_kmod_bo 大 */
   CHECK(ta.fail_size > sizeof(struct pan_kmod_bo));
   CHECK(ta.fail_size == pan_wddm_kmod_bo_object_size());
   /* 没有调用内核 */
   CHECK(fake.alloc_creates == 0);
   CHECK(ta.live == live_before);
   /* 返回值不变：VK_ERROR_OUT_OF_HOST_MEMORY，现在取自原因而不是 errno */
   CHECK(panvk_bo_alloc_fail_result(&why) == VK_ERROR_OUT_OF_HOST_MEMORY);
   CHECK(panvk_bo_alloc_fail_kind(&why) == PANVK_ALLOC_FAIL_BO_ALLOC_HOST);
   panvk_format_bo_alloc_failure(line, sizeof(line), "driver-internal BO",
                                 BOARD_BO_SIZE, &why, &board_va);
   printf("host: %s\n", line);
   snprintf(expect, sizeof(expect),
            "panvk: out of host memory: driver-internal BO needs 0xa00000 "
            "bytes of GPU memory, but the host allocator returned NULL "
            "for the %llu-byte pan_wddm_kmod_bo object that "
            "pan_kmod_bo_alloc needs; first bo_alloc_host failure on this "
            "device, later ones are counted",
            (unsigned long long)ta.fail_size);
   CHECK(!strcmp(line, expect));
   /* 开发板上错的两处文字都不再出现 */
   CHECK(strstr(line, "out of device memory") == NULL);
   CHECK(strstr(line, "OS status") == NULL);
   ta.fail_at = 0;
   errno = 0;

   /* 内核返回 STATUS_NO_MEMORY：设备内存不足，带 OS 状态 */
   fake.alloc_nt = NT_NO_MEMORY;
   bo = bo_alloc_why(dev, vm, BOARD_BO_SIZE, 0, &why);
   CHECK(bo == NULL);
   CHECK(why.reason == PAN_KMOD_ALLOC_FAIL_OS_STATUS);
   CHECK(why.what != NULL && !strcmp(why.what, "D3DKMTCreateAllocation2"));
   CHECK(why.os_status == 0xC0000017u);
   CHECK(fake.alloc_creates == 1);
   /* 已分到的 pan_wddm_kmod_bo 对象还给了分配器 */
   CHECK(ta.live == live_before);
   CHECK(panvk_bo_alloc_fail_result(&why) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
   CHECK(panvk_bo_alloc_fail_kind(&why) == PANVK_ALLOC_FAIL_BO_ALLOC);
   panvk_format_bo_alloc_failure(line, sizeof(line), "driver-internal BO",
                                 BOARD_BO_SIZE, &why, &board_va);
   printf("kernel: %s\n", line);
   CHECK(!strcmp(line,
                 "panvk: out of device memory: driver-internal BO needs "
                 "0xa00000 bytes (align 0x0): pan_kmod_bo_alloc failed: "
                 "D3DKMTCreateAllocation2 returned OS status 0xC0000017; GPU VA "
                 "used 0x120600 of 0xfe000000 [0x202000000, 0x300000000), "
                 "largest free block 0xfde00000; first bo_alloc failure on this "
                 "device, later ones are counted"));
   CHECK(strstr(line, "host") == NULL);
   fake.alloc_nt = 0;

   /* 内核返回成功但没有给句柄：仍是内核一侧的失败，状态 0 */
   fake.alloc_no_handle = true;
   bo = bo_alloc_why(dev, vm, 4096, 0, &why);
   CHECK(bo == NULL);
   CHECK(why.reason == PAN_KMOD_ALLOC_FAIL_OS_STATUS && why.os_status == 0);
   CHECK(panvk_bo_alloc_fail_result(&why) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
   CHECK(ta.live == live_before);
   fake.alloc_no_handle = false;

   /* 后端不支持的参数：不调用内核，也不向分配器要对象 */
   const unsigned creates = fake.alloc_creates;
   const unsigned calls = ta.calls;

   bo = bo_alloc_why(dev, vm, 4096, PAN_KMOD_BO_FLAG_ALLOC_ON_FAULT, &why);
   CHECK(bo == NULL);
   CHECK(why.reason == PAN_KMOD_ALLOC_FAIL_UNSUPPORTED);
   CHECK(why.what != NULL &&
         !strcmp(why.what, "PAN_KMOD_BO_FLAG_ALLOC_ON_FAULT"));
   bo = bo_alloc_why(dev, vm, 0, 0, &why);
   CHECK(bo == NULL);
   CHECK(why.reason == PAN_KMOD_ALLOC_FAIL_UNSUPPORTED);
   CHECK(fake.alloc_creates == creates && ta.calls == calls);
   CHECK(panvk_bo_alloc_fail_result(&why) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
   CHECK(panvk_bo_alloc_fail_kind(&why) == PANVK_ALLOC_FAIL_BO_ALLOC);
   panvk_format_bo_alloc_failure(line, sizeof(line), "pool", 0, &why,
                                 &board_va);
   CHECK(strstr(line, "pan_kmod_bo_alloc refused the request: the kmod backend "
                      "does not support a zero-sized BO;") != NULL);

   /* 成功：原因全 0；不要原因的旧入口正常 */
   bo = bo_alloc_why(dev, vm, BOARD_BO_SIZE, 0, &why);
   CHECK(bo != NULL);
   CHECK(why.reason == PAN_KMOD_ALLOC_FAIL_UNKNOWN && why.what == NULL &&
         why.host_size == 0 && why.os_status == 0);
   pan_kmod_bo_put(bo);
   CHECK(pan_kmod_bo_alloc_why(dev, vm, 0, 0, NULL) == NULL);
   bo = pan_kmod_bo_alloc(dev, vm, 4096, 0);
   CHECK(bo != NULL);
   pan_kmod_bo_put(bo);

   pan_kmod_vm_destroy(vm);
   pan_kmod_dev_destroy(dev);
   CHECK(ta.live == 0);
   CHECK(fake.alloc_creates == fake.alloc_destroys + 2);
}

/* 建出来的设备把 BO 同步交给内核走：Windows 上没有用户态缓存操作，建设备时按
 * util_has_cache_ops() 置 PAN_KMOD_DEV_FLAG_MMAP_SYNC_THROUGH_KERNEL，于是
 * pan_kmod_queue_bo_map_sync 只排队（不读 CTR_EL0、不执行 DC CVAC/DC CIVAC），排到的
 * 操作由 wddm_flush_bo_map_syncs 经 Escape 0xE12 请内核做。这里用真后端建一台设备，
 * 核对那个标志与 pan_kmod_can_sync_bo_map_from_userland 的结论。 */
static void
test_mmap_sync_goes_to_the_kernel(void)
{
   struct pan_kmod_dev *dev;

   memset(&ta, 0, sizeof(ta));
   memset(&fake, 0, sizeof(fake));
   dev = make_dev();
   CHECK(dev != NULL);
   if (!dev)
      return;

   if (!util_has_cache_ops()) {
      CHECK((dev->flags & PAN_KMOD_DEV_FLAG_MMAP_SYNC_THROUGH_KERNEL) != 0);
      CHECK(!pan_kmod_can_sync_bo_map_from_userland(dev));
   } else {
      /* 允许用户态维护的平台（Linux 来宾档）保持调用方给的标志，用户态那一支照旧 */
      CHECK((dev->flags & PAN_KMOD_DEV_FLAG_MMAP_SYNC_THROUGH_KERNEL) == 0);
   }

   pan_kmod_dev_destroy(dev);
   CHECK(ta.live == 0);
}

int
main(void)
{
   xp_fill();

   test_tiler_heap_status();
   test_alloc_failures();
   test_panvk_tables();
   test_tiler_heap_budget();
   test_bo_alloc_failure_reason();
   test_mmap_sync_goes_to_the_kernel();

   printf("RESULT %s (%u checks failed)\n", fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
