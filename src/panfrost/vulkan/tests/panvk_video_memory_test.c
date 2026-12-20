/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频内存的 32 位地址单测（panvk_video_device.c 与 panvk_device_memory.c 的释放
 * 路径）。
 *
 * 内核入口换成假入口（panvk_video_device_ops，与 D3D12 视频资源单测换后端表的
 * 写法同一思路）：单测只编驱动的那份映射流程，不另写一套。设备用离线设备
 * （panvk_offline.h），它与真实逻辑设备共用同一套对象初始化；内核设备、VM 与
 * 64 位地址的解映射换成假入口，释放路径按 PanVK 的 vkFreeMemory 原样走。
 *
 * 输入取开发板的取值：节点映射与一次 0xE08 VIDEO_STATE 用物理设备单测里那一套
 * 开发板实测值（VDPU381=1、VDPU981=2、VEPU580=3，五个节点，视频已启用）。
 *
 * 用例：
 *   1. 同一块内存连要两次只映射一次，第二次带偏移；交到内核的分配句柄、字节数
 *      与分页队列原样核对。
 *   2. 映射失败两次、第三次成功：失败不缓存，原因行只写第一次。
 *   3. 映射结果为 0 按失败处理、不缓存，下一次重试成功。
 *   4. 地址加偏移越过 4 GiB 回失败，原因行写出地址与偏移；不越界时返回和。
 *   5. 没映射过的内存释放不调解映射，仍然放 BO。
 *   6. 映射过的内存释放：解映射恰好一次，地址与字节数同映射时，次序在放 BO 之前。
 *   7. 两个线程同时要同一块内存的地址：假 map32 只被调一次，两个地址相同。
 *   8. 设备对象：就绪位全 0 时不建；全部格式报出时建出，事实拷入、三个回调装上；
 *      拆设备先解映射再放 BO 最后拆命令缓冲；没映射过时拆设备不调内核。
 */

/* panvk_video.h 的设备级视频对象定义（实现段的开关，与 panvk_video_device.c 相同） */
// 文档：VID-VKV-DEC、VID-VKV-ENC
#define PANVK_VIDEO_DEVICE_IMPL 1

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <io.h>
#include <windows.h>

#include "genxml/gen_macros.h"

#include "panvk_device.h"
#include "panvk_device_memory.h"
#include "panvk_entrypoints.h"
#include "panvk_offline.h"
#include "panvk_video.h"
#include "panvk_video_rules.h"

#include "kmod/pan_kmod.h"

#include "util/simple_mtx.h"
#include "util/sparse_array.h"
#include "util/u_atomic.h"

static struct panvk_offline *offline;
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

/* ------------------------------------------------------------------ */
/* 假的内核入口：记下每一步与收到的参数                                  */
/* ------------------------------------------------------------------ */

#define MAX_STEPS 32
#define STEP_NAME_LEN 32

static char steps[MAX_STEPS][STEP_NAME_LEN];
static uint32_t steps_count;

static void
step_record(const char *name)
{
   const uint32_t i = p_atomic_inc_return(&steps_count) - 1;

   if (i < MAX_STEPS)
      snprintf(steps[i], STEP_NAME_LEN, "%s", name);
}

static void
steps_reset(void)
{
   steps_count = 0;
}

static int
step_index(const char *name)
{
   const uint32_t n = p_atomic_read(&steps_count);

   for (uint32_t i = 0; i < n && i < MAX_STEPS; i++) {
      if (strcmp(steps[i], name) == 0)
         return (int)i;
   }

   return -1;
}

static unsigned
step_count(const char *name)
{
   unsigned n = 0;
   const uint32_t count = p_atomic_read(&steps_count);

   for (uint32_t i = 0; i < count && i < MAX_STEPS; i++) {
      if (strcmp(steps[i], name) == 0)
         n++;
   }

   return n;
}

static uint32_t fake_map32_calls;
static uint32_t fake_unmap_calls;
static uint32_t fake_cmdbuf_create_calls;
static uint32_t fake_cmdbuf_destroy_calls;

/* 前 fake_map32_fail_calls 次映射失败；fake_map32_va 非 0 时按这个值交回。 */
static int fake_map32_fail_calls;
static uint64_t fake_map32_va;
static bool fake_map32_returns_zero;

static uint32_t last_map32_handle;
static uint64_t last_map32_bytes;
static uint32_t last_map32_paging_queue;
static uint64_t last_unmap_va;
static uint64_t last_unmap_bytes;

static int
fake_cmdbuf_create(struct pan_kmod_dev *dev,
                   struct pan_wddm_kmod_video_cmdbuf *out)
{
   (void)dev;

   step_record("cmdbuf:create");
   p_atomic_inc_return(&fake_cmdbuf_create_calls);

   memset(out, 0, sizeof(*out));
   out->paging_queue = 7;
   out->sync_object = 8;
   out->size = 65536;

   return 0;
}

static void
fake_cmdbuf_destroy(struct pan_kmod_dev *dev,
                    struct pan_wddm_kmod_video_cmdbuf *cmdbuf)
{
   (void)dev;
   (void)cmdbuf;

   step_record("cmdbuf:destroy");
   p_atomic_inc_return(&fake_cmdbuf_destroy_calls);
}

static int
fake_map32(struct pan_kmod_dev *dev,
           const struct pan_wddm_kmod_video_cmdbuf *cmdbuf,
           uint32_t alloc_handle, uint64_t size_in_bytes, uint64_t *out_va)
{
   (void)dev;

   step_record("video:map32");

   const uint32_t n = p_atomic_inc_return(&fake_map32_calls);

   last_map32_handle = alloc_handle;
   last_map32_bytes = size_in_bytes;
   last_map32_paging_queue = cmdbuf->paging_queue;

   if (fake_map32_fail_calls > 0) {
      fake_map32_fail_calls--;
      return -1;
   }

   if (fake_map32_returns_zero)
      *out_va = 0;
   else
      *out_va = fake_map32_va != 0 ? fake_map32_va : 0x10000000ull;

   (void)n;

   return 0;
}

static void
fake_unmap(struct pan_kmod_dev *dev, uint64_t gpu_va, uint64_t size_in_bytes,
           uint32_t paging_queue)
{
   (void)dev;
   (void)paging_queue;

   step_record("video:unmap");
   p_atomic_inc_return(&fake_unmap_calls);

   last_unmap_va = gpu_va;
   last_unmap_bytes = size_in_bytes;
}

/* 释放 BO 与解 64 位地址经假的 pan_kmod 后端：前者在 pan_kmod_bo_put 的最后一步，
 * 后者是 vkFreeMemory 里 3D 一侧的解映射。两者的步序都用来看"解 32 位映射在放
 * BO 之前"。 */
static void
fake_bo_free(struct pan_kmod_bo *bo)
{
   (void)bo;

   step_record("memory:free");
}

static int
fake_vm_bind(struct pan_kmod_vm *vm, enum pan_kmod_vm_op_mode mode,
             struct pan_kmod_vm_op *ops, uint32_t op_count)
{
   (void)vm;
   (void)mode;
   (void)ops;
   (void)op_count;

   step_record("vm:bind");

   return 0;
}

static const struct pan_kmod_ops fake_kmod_ops = {
   .bo_free = fake_bo_free,
   .vm_bind = fake_vm_bind,
};

static const struct panvk_video_device_ops fake_video_ops = {
   .cmdbuf_create = fake_cmdbuf_create,
   .cmdbuf_destroy = fake_cmdbuf_destroy,
   .map32 = fake_map32,
   .unmap = fake_unmap,
};

static struct pan_kmod_dev fake_kmod;
static struct pan_kmod_vm fake_vm;

/* 开发板读到的一套视频事实（与 panvk_video_physical_test 的 board_facts 相同）：
 * VDPU381 在节点 1、VDPU981 在节点 2、VEPU580 在节点 3，四个专利开关都开，
 * 0xE08 回版本 2、5 个节点、视频已启用。 */
static struct panvk_video_facts
board_facts(void)
{
   struct panvk_video_facts facts;

   memset(&facts, 0, sizeof(facts));
   facts.node_ordinal[VCORE_C_UNIT_VDPU381 - 1] = 1;
   facts.node_ordinal[VCORE_C_UNIT_VDPU981 - 1] = 2;
   facts.node_ordinal[VCORE_C_UNIT_VEPU580 - 1] = 3;
   facts.nodes_read = 1;
   facts.nodes_queried = 3;
   for (unsigned i = 0; i < PANVK_VIDEO_SWITCH_COUNT; i++) {
      facts.sw[i].kind = PANVK_VIDEO_SWITCH_ON;
      facts.sw[i].value = 1;
   }
   facts.e08_ok = 1;
   facts.e08_size = 104;
   facts.e08_version = 2;
   facts.e08_nodes = 5;
   facts.e08_video_enable = 1;
   facts.e08_running = 1;
   facts.e08_backfill = 104;
   facts.env_on = 1;
   facts.env_known = 1;

   return facts;
}

static void
fake_kmod_init(void)
{
   memset(&fake_kmod, 0, sizeof(fake_kmod));
   memset(&fake_vm, 0, sizeof(fake_vm));

   simple_mtx_init(&fake_kmod.handle_to_bo.lock, mtx_plain);
   util_sparse_array_init(&fake_kmod.handle_to_bo.array,
                          sizeof(struct pan_kmod_bo *), 512);
   fake_kmod.ops = &fake_kmod_ops;

   fake_vm.dev = &fake_kmod;
   /* AUTO_VA：vkFreeMemory 不再走驱动自己的地址堆（这里没有堆） */
   fake_vm.flags = PAN_KMOD_VM_FLAG_AUTO_VA;
}

/* 一块假内存：内存对象由运行时的 vk_device_memory_create 建出（与驱动的
 * vkAllocateMemory 同一个入口），BO 的句柄与字节数是单测给的。 */
static struct panvk_device_memory *
memory_create(struct pan_kmod_bo *bo, uint32_t handle, uint64_t size)
{
   const VkMemoryAllocateInfo info = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = size,
      .memoryTypeIndex = 0,
   };

   struct panvk_device_memory *mem =
      vk_device_memory_create(&offline->dev.vk, &info, NULL, sizeof(*mem));

   if (mem == NULL) {
      printf("FAIL: vk_device_memory_create returned NULL\n");
      failures++;
      return NULL;
   }

   memset(bo, 0, sizeof(*bo));
   bo->refcnt = 1;
   bo->handle = handle;
   bo->size = size;
   bo->dev = &fake_kmod;

   mem->bo = bo;

   return mem;
}

/* 让离线设备成为"有视频对象"的设备：视频对象、kmod 设备与 VM 都换成假的。 */
static void
video_attach(struct panvk_video_device *video)
{
   offline->dev.kmod.dev = &fake_kmod;
   offline->dev.kmod.vm = &fake_vm;
   offline->dev.video = video;
}

static void
fake_video_init(struct panvk_video_device *video)
{
   memset(video, 0, sizeof(*video));
   video->device = &offline->dev;
   video->kmod = &fake_kmod;
   video->ops = &fake_video_ops;
   simple_mtx_init(&video->cmdbuf.lock, mtx_plain);
}

static void
stats_reset(void)
{
   steps_reset();
   fake_map32_calls = 0;
   fake_unmap_calls = 0;
   fake_cmdbuf_create_calls = 0;
   fake_cmdbuf_destroy_calls = 0;
   fake_map32_fail_calls = 0;
   fake_map32_va = 0;
   fake_map32_returns_zero = false;
}

/* ------------------------------------------------------------------ */
/* 日志抓取：把 fd 2 换到临时文件，结束时读回                            */
/* ------------------------------------------------------------------ */

static FILE *cap_file;
static int cap_saved_fd = -1;
static char cap_buf[16384];

static void
cap_begin(void)
{
   fflush(stderr);
   cap_saved_fd = _dup(_fileno(stderr));
   cap_file = tmpfile();
   if (cap_file == NULL || cap_saved_fd < 0) {
      printf("log capture setup failed\n");
      exit(1);
   }
   _dup2(_fileno(cap_file), _fileno(stderr));
}

static const char *
cap_end(void)
{
   fflush(stderr);
   _dup2(cap_saved_fd, _fileno(stderr));
   _close(cap_saved_fd);
   cap_saved_fd = -1;

   fseek(cap_file, 0, SEEK_SET);
   const size_t n = fread(cap_buf, 1, sizeof(cap_buf) - 1, cap_file);
   cap_buf[n] = 0;
   fclose(cap_file);
   cap_file = NULL;

   return cap_buf;
}

static unsigned
count_of(const char *hay, const char *needle)
{
   unsigned n = 0;

   for (const char *p = strstr(hay, needle); p != NULL;
        p = strstr(p + 1, needle))
      n++;

   return n;
}

/* ------------------------------------------------------------------ */
/* 用例                                                                */
/* ------------------------------------------------------------------ */

/* 1. 同一块内存连要两次只映射一次；第二次带偏移，地址是映射起点加偏移。 */
static void
test_map_once(void)
{
   struct panvk_device_memory *mem;
   struct pan_kmod_bo bo;

   stats_reset();
   mem = memory_create(&bo, 0x40000001, 0x200000);
   if (mem == NULL)
      return;

   const uint64_t va1 = panvk_video_memory_map32(&offline->dev, mem, 0);
   CHECK(va1 == 0x10000000, "first address 0x%" PRIx64, va1);

   const uint64_t va2 =
      panvk_video_memory_map32(&offline->dev, mem, 0x1000);
   CHECK(va2 == 0x10001000, "offset address 0x%" PRIx64, va2);

   CHECK(fake_map32_calls == 1, "map32 called %u times", fake_map32_calls);
   CHECK(last_map32_handle == 0x40000001, "handle 0x%08x",
         last_map32_handle);
   CHECK(last_map32_bytes == 0x200000, "bytes %" PRIu64, last_map32_bytes);
   CHECK(last_map32_paging_queue == 7, "paging queue %u",
         last_map32_paging_queue);
   CHECK(step_count("video:map32") == 1, "map step %u",
         step_count("video:map32"));

   CHECK(panvk_video_memory_map32(&offline->dev, mem, 0x1ff000) ==
            0x101ff000,
         "last address in range");

   /* 释放：解映射一次 */
   panvk_FreeMemory(panvk_device_to_handle(&offline->dev),
                    panvk_device_memory_to_handle(mem), NULL);
   CHECK(fake_unmap_calls == 1, "unmap called %u times", fake_unmap_calls);
}

/* 2. 映射失败两次、第三次成功：失败不缓存，原因行只写第一次。 */
static void
test_map_fails_then_succeeds(void)
{
   struct panvk_device_memory *mem;
   struct pan_kmod_bo bo;

   stats_reset();
   mem = memory_create(&bo, 0x40000002, 0x100000);
   if (mem == NULL)
      return;

   fake_map32_fail_calls = 2;

   cap_begin();
   CHECK(panvk_video_memory_map32(&offline->dev, mem, 0) == 0,
         "first call fails");
   CHECK(panvk_video_memory_map32(&offline->dev, mem, 0) == 0,
         "second call fails");
   const uint64_t va = panvk_video_memory_map32(&offline->dev, mem, 0);
   const char *log = cap_end();

   CHECK(va == 0x10000000, "third call maps, got 0x%" PRIx64, va);
   CHECK(fake_map32_calls == 3, "map32 called %u times", fake_map32_calls);
   CHECK(count_of(log, "failed to map below 4 GiB") == 1,
         "failure line written %u times",
         count_of(log, "failed to map below 4 GiB"));

   panvk_FreeMemory(panvk_device_to_handle(&offline->dev),
                    panvk_device_memory_to_handle(mem), NULL);
}

/* 3. 映射结果为 0 按失败处理、不缓存；下一次重试成功。 */
static void
test_va_zero(void)
{
   struct panvk_device_memory *mem;
   struct pan_kmod_bo bo;

   stats_reset();
   mem = memory_create(&bo, 0x40000003, 0x100000);
   if (mem == NULL)
      return;

   fake_map32_returns_zero = true;

   cap_begin();
   CHECK(panvk_video_memory_map32(&offline->dev, mem, 0) == 0,
         "address 0 is a failure");
   const char *log = cap_end();
   CHECK(mem->video.mapped == false, "address 0 is not cached");
   CHECK(count_of(log, "mapped to video address 0") == 1,
         "zero-address line %u", count_of(log, "mapped to video address 0"));

   fake_map32_returns_zero = false;
   const uint64_t va = panvk_video_memory_map32(&offline->dev, mem, 0);
   CHECK(va == 0x10000000, "retry maps, got 0x%" PRIx64, va);
   CHECK(fake_map32_calls == 2, "map32 called %u times", fake_map32_calls);

   panvk_FreeMemory(panvk_device_to_handle(&offline->dev),
                    panvk_device_memory_to_handle(mem), NULL);
}

/* 4. 地址加偏移越过 4 GiB 回失败，日志写出地址与偏移；不越界时返回和。 */
static void
test_offset_past_4gib(void)
{
   struct panvk_device_memory *mem;
   struct pan_kmod_bo bo;

   stats_reset();
   mem = memory_create(&bo, 0x40000004, 0x200000);
   if (mem == NULL)
      return;

   fake_map32_va = 0xfff00000ull;

   cap_begin();
   CHECK(panvk_video_memory_map32(&offline->dev, mem, 0x100000) == 0,
         "address plus offset past 4 GiB fails");
   const char *log = cap_end();

   CHECK(count_of(log, "past 4 GiB") == 1, "range line %u",
         count_of(log, "past 4 GiB"));
   CHECK(count_of(log, "0xfff00000") == 1, "base in the line");
   CHECK(count_of(log, "offset 0x100000") == 1, "offset in the line");

   const uint64_t va =
      panvk_video_memory_map32(&offline->dev, mem, 0x80000);
   CHECK(va == 0xfff80000ull, "in-range address 0x%" PRIx64, va);

   panvk_FreeMemory(panvk_device_to_handle(&offline->dev),
                    panvk_device_memory_to_handle(mem), NULL);
}

/* 5. 没映射过的内存释放不调解映射，仍然放 BO。 */
static void
test_free_without_mapping(void)
{
   struct panvk_device_memory *mem;
   struct pan_kmod_bo bo;

   stats_reset();
   mem = memory_create(&bo, 0x40000005, 0x100000);
   if (mem == NULL)
      return;

   panvk_FreeMemory(panvk_device_to_handle(&offline->dev),
                    panvk_device_memory_to_handle(mem), NULL);

   CHECK(fake_unmap_calls == 0, "unmap called %u times", fake_unmap_calls);
   CHECK(step_count("video:unmap") == 0, "unmap step %u",
         step_count("video:unmap"));
   CHECK(step_count("memory:free") == 1, "bo freed %u times",
         step_count("memory:free"));
}

/* 6. 映射过的内存释放：解映射恰好一次、地址与字节数同映射时，次序在放 BO 之前。 */
static void
test_free_mapped_order(void)
{
   struct panvk_device_memory *mem;
   struct pan_kmod_bo bo;
   uint64_t va;

   stats_reset();
   mem = memory_create(&bo, 0x40000006, 0x200000);
   if (mem == NULL)
      return;

   va = panvk_video_memory_map32(&offline->dev, mem, 0);
   CHECK(va == 0x10000000, "mapped at 0x%" PRIx64, va);

   panvk_FreeMemory(panvk_device_to_handle(&offline->dev),
                    panvk_device_memory_to_handle(mem), NULL);

   CHECK(fake_unmap_calls == 1, "unmap called %u times", fake_unmap_calls);
   CHECK(last_unmap_va == 0x10000000, "unmap address 0x%" PRIx64,
         last_unmap_va);
   CHECK(last_unmap_bytes == 0x200000, "unmap bytes %" PRIu64,
         last_unmap_bytes);

   CHECK(step_index("video:unmap") >= 0 && step_index("memory:free") >= 0,
         "unmap step %d, bo free step %d", step_index("video:unmap"),
         step_index("memory:free"));
   CHECK(step_index("video:unmap") < step_index("memory:free"),
         "unmap must come before the BO is released");
}

/* 7. 两个线程同时要同一块内存的地址：只映射一次，两个地址相同。 */
struct map_thread_arg {
   struct panvk_device_memory *mem;
   uint64_t va;
};

static DWORD WINAPI
map_thread(LPVOID param)
{
   struct map_thread_arg *arg = param;

   arg->va = panvk_video_memory_map32(&offline->dev, arg->mem, 0);

   return 0;
}

static void
test_two_threads(void)
{
   struct panvk_device_memory *mem;
   struct pan_kmod_bo bo;
   struct map_thread_arg a1, a2;
   HANDLE t1, t2;

   stats_reset();
   mem = memory_create(&bo, 0x40000008, 0x100000);
   if (mem == NULL)
      return;

   a1.mem = mem;
   a1.va = 0;
   a2 = a1;

   t1 = CreateThread(NULL, 0, map_thread, &a1, 0, NULL);
   t2 = CreateThread(NULL, 0, map_thread, &a2, 0, NULL);

   CHECK(t1 != NULL && t2 != NULL, "CreateThread failed");

   if (t1 != NULL && t2 != NULL) {
      WaitForSingleObject(t1, INFINITE);
      WaitForSingleObject(t2, INFINITE);
      CloseHandle(t1);
      CloseHandle(t2);
   }

   CHECK(a1.va == 0x10000000 && a2.va == 0x10000000,
         "thread addresses 0x%" PRIx64 " and 0x%" PRIx64, a1.va, a2.va);
   CHECK(fake_map32_calls == 1, "map32 called %u times", fake_map32_calls);

   panvk_FreeMemory(panvk_device_to_handle(&offline->dev),
                    panvk_device_memory_to_handle(mem), NULL);
}

/* 8. 设备对象：就绪位全 0 时不建；全部格式报出时建出，事实拷入、三个回调装上；
 *    拆设备先解映射再放 BO 最后拆命令缓冲；没映射过时拆设备不调内核。 */
static void
test_device_object(void)
{
   struct panvk_video_device *video;
   struct panvk_device_memory *mem;
   struct pan_kmod_bo bo;
   uint64_t va;
   VkResult result;

   offline->pdev.video = board_facts();
   offline->dev.kmod.dev = &fake_kmod;
   offline->dev.kmod.vm = &fake_vm;
   offline->dev.video = NULL;

   /* 就绪位全 0：不建对象。 */
   result = panvk_video_device_create(&offline->dev, 0);
   CHECK(result == VK_SUCCESS, "create with no ready format returned 0x%x",
         (unsigned)result);
   CHECK(offline->dev.video == NULL, "no video object without a format");

   /* 全部格式报出：建出，事实与回调都在。 */
   result = panvk_video_device_create(&offline->dev,
                                      PANVK_VIDEO_CODECS_ALL);
   CHECK(result == VK_SUCCESS, "create returned 0x%x", (unsigned)result);

   video = offline->dev.video;
   CHECK(video != NULL, "video object built");
   CHECK(video != NULL && video->device == &offline->dev,
         "video object points at the device");
   CHECK(video != NULL && video->kmod == &fake_kmod, "video object has the kmod device");
   CHECK(video != NULL && video->facts.node_ordinal[VCORE_C_UNIT_VDPU381 - 1] == 1,
         "facts copied into the object");
   CHECK(video != NULL && video->log.line != NULL && video->log.slot != NULL &&
            video->log.lost != NULL,
         "log callbacks installed");
   CHECK(video != NULL && video->log.ctx == video &&
            video->log.lost_ctx == &offline->dev,
         "log contexts installed");

   /* 换成假入口，映射一次再拆设备：内存先释放（应用的责任），拆设备时命令缓冲
    * 在解映射与放 BO 之后。 */
   stats_reset();
   if (video != NULL) {
      video->ops = &fake_video_ops;

      mem = memory_create(&bo, 0x40000009, 0x100000);
      if (mem == NULL)
         return;
      va = panvk_video_memory_map32(&offline->dev, mem, 0);
      CHECK(va == 0x10000000, "mapped at 0x%" PRIx64, va);
      panvk_FreeMemory(panvk_device_to_handle(&offline->dev),
                       panvk_device_memory_to_handle(mem), NULL);

      panvk_video_device_destroy(&offline->dev);

      CHECK(step_index("cmdbuf:destroy") >= 0 &&
               step_index("video:unmap") >= 0 &&
               step_index("memory:free") >= 0,
            "teardown steps: cmdbuf %d, unmap %d, bo free %d",
            step_index("cmdbuf:destroy"), step_index("video:unmap"),
            step_index("memory:free"));
      CHECK(step_index("cmdbuf:destroy") > step_index("memory:free"),
            "the command buffer goes after the BO is released");
      CHECK(step_index("memory:free") > step_index("video:unmap"),
            "the BO goes after the video mapping is released");
      CHECK(fake_cmdbuf_destroy_calls == 1, "cmdbuf destroyed %u times",
            fake_cmdbuf_destroy_calls);
      CHECK(offline->dev.video == NULL, "video object cleared");
   }

   /* 没映射过就拆设备：命令缓冲根本没建，不调内核。 */
   stats_reset();
   result = panvk_video_device_create(&offline->dev, PANVK_VIDEO_CODECS_ALL);
   CHECK(result == VK_SUCCESS, "second create returned 0x%x", (unsigned)result);

   if (offline->dev.video != NULL) {
      panvk_video_device_destroy(&offline->dev);
      CHECK(fake_cmdbuf_create_calls == 0, "cmdbuf created %u times",
            fake_cmdbuf_create_calls);
      CHECK(fake_cmdbuf_destroy_calls == 0, "cmdbuf destroyed %u times",
            fake_cmdbuf_destroy_calls);
   }

   /* 没有对象时再拆一次什么都不做。 */
   panvk_video_device_destroy(&offline->dev);
}

int
main(void)
{
   char err[256] = "";

   glsl_type_singleton_init_or_ref();

   offline = malloc(sizeof(*offline));
   if (offline == NULL ||
       !panvk_per_arch(offline_init)(offline, PANVK_OFFLINE_BOARD_GPU_ID,
                                     PANVK_OFFLINE_BOARD_GPU_VARIANT,
                                     PANVK_OFFLINE_BOARD_SHADER_PRESENT, err,
                                     sizeof(err))) {
      fprintf(stderr, "offline_init failed: %s\n", err);
      free(offline);
      glsl_type_singleton_decref();
      return 1;
   }

   fake_kmod_init();

   /* 每个用例之前装上假视频对象；设备对象的用例自己建。 */
   static struct panvk_video_device video;

   fake_video_init(&video);
   video_attach(&video);

   test_map_once();
   test_map_fails_then_succeeds();
   test_va_zero();
   test_offset_past_4gib();
   test_free_without_mapping();
   test_free_mapped_order();
   test_two_threads();

   /* 前面几个用例共用同一台"有视频对象"的设备。它的对象是栈上的假对象，不能用
    * panvk_video_device_destroy 释放；只把命令缓冲解掉、摘掉设备上的指针。 */
   if (video.cmdbuf.created) {
      fake_cmdbuf_destroy(&fake_kmod, &video.cmdbuf.cmdbuf);
      video.cmdbuf.created = false;
   }
   simple_mtx_destroy(&video.cmdbuf.lock);
   offline->dev.video = NULL;

   test_device_object();

   free(offline);
   glsl_type_singleton_decref();

   if (failures == 0)
      printf("panvk_video_memory: all checks passed\n");
   else
      printf("panvk_video_memory: %d check(s) failed\n", failures);

   return failures ? 1 : 0;
}
