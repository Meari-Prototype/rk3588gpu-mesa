/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频编码队列的主机单测（panvk_video_queue.c 的编码一侧）。
 *
 * 队列对象解码与编码共用一个（种类由建队列时应用的族号换算），两条路径的差别只有
 * 两处：上下文组的角色表（编码的主上下文与影子上下文都在 VEPU580 的节点上）与一帧
 * 写表提交的字节数（编码 16408 字节、解码 3088 字节）。本文件按这两处核对，其余
 * （五步提交、工作线程、拆除次序）在 panvk_video_queue_test 里核。
 *
 * 内核入口换成假入口：队列的内核一层用 panvk_video_device_queue_ops 换掉，写表提交
 * 用 panvk_video_queue_test_submit_hook 换掉（它取代 kmod 的一层连分页点一并，单测
 * 没有进程 VM）。设备用离线设备（panvk_offline.h）；节点映射取开发板实测
 * VDPU381=1、VDPU981=2、VEPU580=3。
 *
 * 设备分派表上另装两组东西：
 *   · 内部 GPU 队列的计数替身。panvk_video_gpu.c 建内部队列、录内部命令、提交与等
 *     完成时只经设备分派表的那些入口（vkCreateCommandPool、vkCmdCopyBuffer2、
 *     vkQueueSubmit2 等，见该文件对 device->vk.dispatch_table 的每一处取值）。任何
 *     一项被调用即说明这一段走进了内部 GPU 队列，用例 2 与用例 3 按同一个计数断言
 *     零次。
 *   · 查询池的假显存池。结果状态查询的池子从设备的两条显存池分配，单测没有内核，
 *     池子的 BO 换成常驻映射（写法与 panvk_video_query_test 相同）：用例 3 用一条真
 *     的 VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR 池子核对查询复位有可观察的效果。
 *
 * 用例（六条对应）：
 *   1. 编码队列建立：两个上下文都在 VEPU580 的节点（节点序 3、单元 3），解码角色
 *      一个也不建；同一设备上建解码队列时角色表不变（三个角色，VDPU381 与
 *      VDPU981 的节点）。VEPU580 没有节点时建编码队列返回 VK_ERROR_INITIALIZATION_
 *      FAILED 并写一行。
 *   2. 一段里执行过一帧编码：次序是执行 → 信号 X；内部 GPU 队列上没有提交（分派表
 *      上的替身一次也没被调用）。这一段不解释命令缓冲里的记录：执行被整体换成了
 *      假入口，记录的解释在用例 3 里走真入口核对。
 *   3. 一段只有屏障与查询复位：两条命令缓冲各含一条屏障与一条查询复位，执行走真
 *      入口 panvk_video_worker_execute。屏障落在执行一侧的 default 分支、查询复位走
 *      按架构的复位入口（两条查询回到不可用），写表提交与内部 GPU 队列都是 0 次，
 *      一段仍然只信号 X 一次。
 *   4. 带字节数的提交收 16408 字节：内核入口收到的 table_bytes 是 16408；解码一侧
 *      经 panvk_video_worker_submit 仍是 3088。
 *   5. 非工作线程调编码一侧的提交：回 -EINVAL，写一行。
 *   6. 拆除时有 2 段排队（设备丢失）：两段 X 按序信号，不挂。
 *
 * 只输出文本，不建窗口，不碰开发板。
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

#define PANVK_VIDEO_DEVICE_IMPL 1

#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <io.h>

#include "genxml/gen_macros.h"

#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_mempool.h"
#include "panvk_offline.h"
#include "panvk_video.h"
#include "panvk_video_cmd.h"
#include "panvk_video_queue.h"

#include "kmod/pan_kmod.h"
#include "kmod/pan_wddm_fence.h"
#include "kmod/pan_wddm_kmod_video_core.h"

#include "util/list.h"
#include "util/macros.h"
#include "util/os_time.h"
#include "util/u_atomic.h"

#include "c11/threads.h"

#include "vk_command_buffer.h"
#include "vk_device.h"
#include "vk_object.h"
#include "vk_queue.h"
#include "vk_sync.h"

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

/* 开发板打印过的上下文句柄形态（kmtsmoke 的 0x40000300）。 */
#define FAKE_VCONTEXT 0x40000300ull

/* 编码一帧的写表提交私有数据长度（RKG_VID_SUB_ENC_PRIV：写表 16400 字节加 8 字节
 * 用户序号）。解码的私有数据长度是 3088 字节（RKG_VID_SUB_PRIV_SIZE）。 */
#define ENC_TABLE_BYTES ((uint32_t)RKG_VID_SUB_ENC_PRIV_SIZE)
#define DEC_TABLE_BYTES ((uint32_t)RKG_VID_SUB_PRIV_SIZE)

/* ------------------------------------------------------------------ */
/* 调用记录                                                            */
/* ------------------------------------------------------------------ */

#define MAX_STEPS 256
#define STEP_NAME_LEN 56

static struct {
   mtx_t lock;
   char line[MAX_STEPS][STEP_NAME_LEN];
   uint32_t count;
} steps;

static void
steps_init(void)
{
   mtx_init(&steps.lock, mtx_plain);
   steps.count = 0;
}

static void
steps_reset(void)
{
   mtx_lock(&steps.lock);
   steps.count = 0;
   mtx_unlock(&steps.lock);
}

static void
step_record(const char *format, ...)
{
   char line[STEP_NAME_LEN];

   va_list ap;
   va_start(ap, format);
   vsnprintf(line, sizeof(line), format, ap);
   va_end(ap);

   mtx_lock(&steps.lock);
   const uint32_t i = steps.count;
   if (i < MAX_STEPS)
      snprintf(steps.line[i], STEP_NAME_LEN, "%s", line);
   steps.count++;
   mtx_unlock(&steps.lock);
}

/* 记录的步数（含超出上限的）。 */
static uint32_t
steps_total(void)
{
   mtx_lock(&steps.lock);
   const uint32_t n = steps.count;
   mtx_unlock(&steps.lock);
   return n;
}

/* 第一条以 prefix 开头的步骤的下标；没有时回 -1。 */
static int
step_index_prefix(const char *prefix)
{
   mtx_lock(&steps.lock);
   const uint32_t n = steps.count < MAX_STEPS ? steps.count : MAX_STEPS;
   int found = -1;

   for (uint32_t i = 0; i < n; i++) {
      if (strncmp(steps.line[i], prefix, strlen(prefix)) == 0) {
         found = (int)i;
         break;
      }
   }

   mtx_unlock(&steps.lock);
   return found;
}

static unsigned
step_count_prefix(const char *prefix)
{
   mtx_lock(&steps.lock);
   const uint32_t n = steps.count < MAX_STEPS ? steps.count : MAX_STEPS;
   unsigned found = 0;

   for (uint32_t i = 0; i < n; i++) {
      if (strncmp(steps.line[i], prefix, strlen(prefix)) == 0)
         found++;
   }

   mtx_unlock(&steps.lock);
   return found;
}

/* 第一条以 prefix 开头的步骤的文本；没有时回空串。失败信息里写出来，读日志的人
 * 不必再猜是哪一项进来了。 */
static const char *
step_name_prefix(const char *prefix)
{
   static char line[STEP_NAME_LEN];

   mtx_lock(&steps.lock);
   line[0] = 0;
   for (uint32_t i = 0; i < steps.count && i < MAX_STEPS; i++) {
      if (strncmp(steps.line[i], prefix, strlen(prefix)) == 0) {
         snprintf(line, sizeof(line), "%s", steps.line[i]);
         break;
      }
   }
   mtx_unlock(&steps.lock);

   return line;
}

/* ------------------------------------------------------------------ */
/* 日志捕获（"拒绝要写一行"的用例）                                    */
/* ------------------------------------------------------------------ */

static int cap_saved_fd = -1;
static FILE *cap_file;
static char cap_buf[8192];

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
   size_t n;

   fflush(stderr);
   _dup2(cap_saved_fd, _fileno(stderr));
   _close(cap_saved_fd);
   cap_saved_fd = -1;

   fseek(cap_file, 0, SEEK_SET);
   n = fread(cap_buf, 1, sizeof(cap_buf) - 1, cap_file);
   cap_buf[n] = 0;
   fclose(cap_file);
   cap_file = NULL;
   return cap_buf;
}

/* 子串 needle 在 hay 中出现的次数 */
static unsigned
count_of(const char *hay, const char *needle)
{
   unsigned found = 0;

   for (const char *p = hay; (p = strstr(p, needle)) != NULL; p += strlen(needle))
      found++;

   return found;
}

/* ------------------------------------------------------------------ */
/* 假栅栏                                                              */
/* ------------------------------------------------------------------ */

/* 一条假监视栅栏：cpu_va 指向本结构里的计数，假 CPU 信号写它、pan_wddm_fence_read
 * 读它。 */
struct fake_fence {
   uint64_t value;
   struct pan_wddm_fence fence;
};

static struct fake_fence fake_p;
static struct fake_fence fake_x;
static struct fake_fence fake_app;
static struct fake_fence fake_ctx_fence[PANVK_VIDEO_ROLE_COUNT];

static void
fake_fence_init(struct fake_fence *f, uint32_t handle)
{
   memset(f, 0, sizeof(*f));
   f->value = 0;
   f->fence.handle = handle;
   f->fence.cpu_va = (volatile uint64_t *)&f->value;
   f->fence.gpu_va = 0;
}

/* ------------------------------------------------------------------ */
/* 查询池的假显存池                                                    */
/* ------------------------------------------------------------------ */

/* 结果状态查询的池子从设备的两条显存池分配（报告从 rw、可用标志从 rw_nc）。单测
 * 没有内核，这里给每条池子预置一块 16 KiB 的常驻映射：报告在 WB 映射里、可用标志
 * 在非缓存映射里，写后的 flush 与读前的失效因此走 panvk_priv_mem 的原样路径，分配
 * 走 panvk_pool 的原样路径（写法与 panvk_video_query_test 相同）。引用计数永不归零，
 * 单测不拆设备的显存池，BO 的销毁路径不在这里走。 */
#define FAKE_BO_SIZE 16384u

static void
fake_bo_free(struct pan_kmod_bo *bo)
{
   (void)bo;
}

static int
fake_flush_bo_map_syncs(struct pan_kmod_dev *dev)
{
   (void)dev;

   return 0;
}

static int
fake_vm_bind(struct pan_kmod_vm *vm, enum pan_kmod_vm_op_mode mode,
             struct pan_kmod_vm_op *ops, uint32_t op_count)
{
   (void)vm;
   (void)mode;
   (void)ops;
   (void)op_count;

   return 0;
}

static const struct pan_kmod_ops fake_kmod_ops = {
   .bo_free = fake_bo_free,
   .flush_bo_map_syncs = fake_flush_bo_map_syncs,
   .vm_bind = fake_vm_bind,
};

static struct pan_kmod_vm fake_vm;
static struct pan_kmod_bo fake_bo_rw;
static struct pan_kmod_bo fake_bo_nc;
static struct panvk_priv_bo fake_priv_rw;
static struct panvk_priv_bo fake_priv_nc;
static uint8_t fake_rw_bytes[FAKE_BO_SIZE];
static uint8_t fake_nc_bytes[FAKE_BO_SIZE];
static struct panvk_bo_pool fake_bo_pool_rw;
static struct panvk_bo_pool fake_bo_pool_nc;

static void
fake_bo_init(struct pan_kmod_bo *bo, uint8_t *bytes, uint32_t flags)
{
   memset(bo, 0, sizeof(*bo));
   bo->refcnt = 1000;
   bo->size = FAKE_BO_SIZE;
   bo->flags = flags;
   bo->dev = &offline->kmod_dev;
   memset(bytes, 0, FAKE_BO_SIZE);
}

static void
fake_priv_bo_init(struct panvk_priv_bo *priv, struct pan_kmod_bo *bo,
                  uint8_t *bytes, uint64_t dev_addr)
{
   memset(priv, 0, sizeof(*priv));
   priv->refcnt = 1;
   priv->dev = &offline->dev;
   priv->bo = bo;
   priv->addr.host = bytes;
   priv->addr.dev = dev_addr;
   list_inithead(&priv->node);
}

/* 离线设备的显存池换成假 BO 池。每次 env_init 都重来一遍：offline_init 把设备整个
 * 清零，池子的状态随之前一次一起丢掉。 */
static void
env_init_query_pools(void)
{
   const struct panvk_pool_properties rw_props = {
      .create_flags = PAN_KMOD_BO_FLAG_WB_MMAP,
      .slab_size = FAKE_BO_SIZE,
      .label = "test query rw memory",
      .owns_bos = false,
      .needs_locking = true,
      .prealloc = false,
   };
   const struct panvk_pool_properties nc_props = {
      .create_flags = PAN_KMOD_BO_FLAG_GPU_UNCACHED,
      .slab_size = FAKE_BO_SIZE,
      .label = "test query uncached memory",
      .owns_bos = false,
      .needs_locking = true,
      .prealloc = false,
   };

   memset(&fake_vm, 0, sizeof(fake_vm));
   fake_vm.dev = &offline->kmod_dev;
   fake_vm.flags = PAN_KMOD_VM_FLAG_AUTO_VA;
   fake_vm.pgsize_bitmap = PAN_PGSIZE_4K;

   /* 池子按这两项决定写后 flush 与读前失效，物理设备上报的可用 BO 标志要含它们 */
   offline->kmod_dev.props.supported_bo_flags =
      PAN_KMOD_BO_FLAG_WB_MMAP | PAN_KMOD_BO_FLAG_GPU_UNCACHED;
   offline->kmod_dev.ops = &fake_kmod_ops;
   offline->dev.kmod.dev = &offline->kmod_dev;
   offline->dev.kmod.vm = &fake_vm;

   fake_bo_init(&fake_bo_rw, fake_rw_bytes, PAN_KMOD_BO_FLAG_WB_MMAP);
   fake_bo_init(&fake_bo_nc, fake_nc_bytes, PAN_KMOD_BO_FLAG_GPU_UNCACHED);
   fake_priv_bo_init(&fake_priv_rw, &fake_bo_rw, fake_rw_bytes, 0x10000000ull);
   fake_priv_bo_init(&fake_priv_nc, &fake_bo_nc, fake_nc_bytes, 0x10004000ull);

   panvk_bo_pool_init(&fake_bo_pool_rw);
   panvk_bo_pool_init(&fake_bo_pool_nc);
   list_addtail(&fake_priv_rw.node, &fake_bo_pool_rw.free_bos);
   list_addtail(&fake_priv_nc.node, &fake_bo_pool_nc.free_bos);

   panvk_pool_init(&offline->dev.mempools.rw, &offline->dev, &fake_bo_pool_rw,
                   NULL, &rw_props);
   panvk_pool_init(&offline->dev.mempools.rw_nc, &offline->dev,
                   &fake_bo_pool_nc, NULL, &nc_props);
}

/* ------------------------------------------------------------------ */
/* 假入口的开关与计数                                                  */
/* ------------------------------------------------------------------ */

static struct {
   /* 下一次分片把 P 发出去（模拟 GPU 执行完主上下文上的信号包） */
   bool p_publish_enabled;
   /* 待发的 P 值（GPU 信号 P 时记下，分片时写进栅栏） */
   uint64_t p_publish;
   /* 假分片等待的睡眠（微秒）；真实的分片是 100 毫秒，单测缩短 */
   uint32_t slice_sleep_us;
} fake;

static struct {
   uint32_t ctx_create_calls;
   uint32_t ctx_destroy_calls;
   uint32_t fence_create_calls;
   uint32_t fence_destroy_calls;
   uint32_t app_wait_calls;
   uint32_t app_signal_calls;
   uint32_t p_signal_calls;
   uint32_t slice_calls;
   uint32_t exec_calls;
   uint32_t ctx_node[PANVK_VIDEO_ROLE_COUNT];
   uint32_t ctx_unit[PANVK_VIDEO_ROLE_COUNT];
   uint32_t p_values[128];
   uint32_t p_value_count;
   uint32_t x_values[128];
   uint32_t x_value_count;
   /* 写表提交的假入口收到的参数 */
   uint32_t submit_calls;
   uint32_t submit_bytes;
   uint32_t submit_frame;
   uint32_t submit_slot;
   enum panvk_video_role submit_role;
   /* 设备分派表上内部 GPU 队列的替身被调用的次数（任何一项都算一次） */
   uint32_t internal_gpu_calls;
   /* 一段里走真入口解释记录：panvk_video_worker_execute 的调用次数与返回 */
   uint32_t records_runs;
   int records_ret;
} stats;

static void
stats_reset(void)
{
   memset(&stats, 0, sizeof(stats));
   stats.submit_role = PANVK_VIDEO_ROLE_COUNT;
}

/* ------------------------------------------------------------------ */
/* 内部 GPU 队列的计数替身                                             */
/* ------------------------------------------------------------------ */

/* panvk_video_gpu.c 建内部队列、录内部命令、提交与等完成时只经设备分派表的这些
 * 入口（见该文件对 device->vk.dispatch_table 的每一处取值）。本文件把它们换成计数
 * 替身：任何一项被调用即说明这一段走进了内部 GPU 队列，用例按计数断言零次。
 *
 * 替身返回 VK_ERROR_INITIALIZATION_FAILED 并交出空对象：万一被调用，内部队列就地
 * 收场，用例仍在计数那一项上报失败，而不是带着空句柄继续往下走。 */
static void
internal_gpu_entry(const char *name)
{
   stats.internal_gpu_calls++;
   step_record("internal-gpu:%s", name);
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_create_buffer(VkDevice device, const VkBufferCreateInfo *info,
                    const VkAllocationCallbacks *alloc, VkBuffer *out_buffer)
{
   (void)device;
   (void)info;
   (void)alloc;

   internal_gpu_entry("vkCreateBuffer");
   if (out_buffer != NULL)
      *out_buffer = VK_NULL_HANDLE;

   return VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR void VKAPI_CALL
count_get_buffer_memory_requirements(VkDevice device, VkBuffer buffer,
                                     VkMemoryRequirements *out)
{
   (void)device;
   (void)buffer;

   internal_gpu_entry("vkGetBufferMemoryRequirements");
   if (out != NULL)
      memset(out, 0, sizeof(*out));
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_allocate_memory(VkDevice device, const VkMemoryAllocateInfo *info,
                      const VkAllocationCallbacks *alloc,
                      VkDeviceMemory *out_memory)
{
   (void)device;
   (void)info;
   (void)alloc;

   internal_gpu_entry("vkAllocateMemory");
   if (out_memory != NULL)
      *out_memory = VK_NULL_HANDLE;

   return VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_bind_buffer_memory2(VkDevice device, uint32_t count,
                          const VkBindBufferMemoryInfo *binds)
{
   (void)device;
   (void)count;
   (void)binds;

   internal_gpu_entry("vkBindBufferMemory2");

   return VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_map_memory(VkDevice device, VkDeviceMemory memory, VkDeviceSize offset,
                 VkDeviceSize size, VkMemoryMapFlags flags, void **out_ptr)
{
   (void)device;
   (void)memory;
   (void)offset;
   (void)size;
   (void)flags;

   internal_gpu_entry("vkMapMemory");
   if (out_ptr != NULL)
      *out_ptr = NULL;

   return VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR void VKAPI_CALL
count_unmap_memory(VkDevice device, VkDeviceMemory memory)
{
   (void)device;
   (void)memory;

   internal_gpu_entry("vkUnmapMemory");
}

static VKAPI_ATTR void VKAPI_CALL
count_free_memory(VkDevice device, VkDeviceMemory memory,
                  const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)memory;
   (void)alloc;

   internal_gpu_entry("vkFreeMemory");
}

static VKAPI_ATTR void VKAPI_CALL
count_destroy_buffer(VkDevice device, VkBuffer buffer,
                     const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)buffer;
   (void)alloc;

   internal_gpu_entry("vkDestroyBuffer");
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_create_semaphore(VkDevice device, const VkSemaphoreCreateInfo *info,
                       const VkAllocationCallbacks *alloc,
                       VkSemaphore *out_semaphore)
{
   (void)device;
   (void)info;
   (void)alloc;

   internal_gpu_entry("vkCreateSemaphore");
   if (out_semaphore != NULL)
      *out_semaphore = VK_NULL_HANDLE;

   return VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR void VKAPI_CALL
count_destroy_semaphore(VkDevice device, VkSemaphore semaphore,
                        const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)semaphore;
   (void)alloc;

   internal_gpu_entry("vkDestroySemaphore");
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_create_command_pool(VkDevice device, const VkCommandPoolCreateInfo *info,
                          const VkAllocationCallbacks *alloc,
                          VkCommandPool *out_pool)
{
   (void)device;
   (void)info;
   (void)alloc;

   internal_gpu_entry("vkCreateCommandPool");
   if (out_pool != NULL)
      *out_pool = VK_NULL_HANDLE;

   return VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR void VKAPI_CALL
count_destroy_command_pool(VkDevice device, VkCommandPool pool,
                           const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)pool;
   (void)alloc;

   internal_gpu_entry("vkDestroyCommandPool");
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_allocate_command_buffers(VkDevice device,
                               const VkCommandBufferAllocateInfo *info,
                               VkCommandBuffer *out_cmdbufs)
{
   (void)device;
   (void)info;

   internal_gpu_entry("vkAllocateCommandBuffers");
   if (out_cmdbufs != NULL)
      *out_cmdbufs = VK_NULL_HANDLE;

   return VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_begin_command_buffer(VkCommandBuffer cmdbuf,
                           const VkCommandBufferBeginInfo *info)
{
   (void)cmdbuf;
   (void)info;

   internal_gpu_entry("vkBeginCommandBuffer");

   return VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_end_command_buffer(VkCommandBuffer cmdbuf)
{
   (void)cmdbuf;

   internal_gpu_entry("vkEndCommandBuffer");

   return VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_reset_command_buffer(VkCommandBuffer cmdbuf, VkCommandBufferResetFlags flags)
{
   (void)cmdbuf;
   (void)flags;

   internal_gpu_entry("vkResetCommandBuffer");

   return VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR void VKAPI_CALL
count_cmd_copy_buffer2(VkCommandBuffer cmdbuf,
                       const VkCopyBufferInfo2 *copy_info)
{
   (void)cmdbuf;
   (void)copy_info;

   internal_gpu_entry("vkCmdCopyBuffer2");
}

static VKAPI_ATTR void VKAPI_CALL
count_cmd_pipeline_barrier2(VkCommandBuffer cmdbuf,
                            const VkDependencyInfo *dependency_info)
{
   (void)cmdbuf;
   (void)dependency_info;

   internal_gpu_entry("vkCmdPipelineBarrier2");
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_queue_submit2(VkQueue queue, uint32_t count,
                    const VkSubmitInfo2 *submits, VkFence fence)
{
   (void)queue;
   (void)count;
   (void)submits;
   (void)fence;

   internal_gpu_entry("vkQueueSubmit2");

   return VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_wait_semaphores(VkDevice device, const VkSemaphoreWaitInfo *info,
                      uint64_t timeout)
{
   (void)device;
   (void)info;
   (void)timeout;

   internal_gpu_entry("vkWaitSemaphores");

   return VK_ERROR_INITIALIZATION_FAILED;
}

static void
internal_gpu_stubs_install(struct panvk_device *dev)
{
   struct vk_device_dispatch_table *disp = &dev->vk.dispatch_table;

   disp->CreateBuffer = count_create_buffer;
   disp->GetBufferMemoryRequirements = count_get_buffer_memory_requirements;
   disp->AllocateMemory = count_allocate_memory;
   disp->BindBufferMemory2 = count_bind_buffer_memory2;
   disp->MapMemory = count_map_memory;
   disp->UnmapMemory = count_unmap_memory;
   disp->FreeMemory = count_free_memory;
   disp->DestroyBuffer = count_destroy_buffer;
   disp->CreateSemaphore = count_create_semaphore;
   disp->DestroySemaphore = count_destroy_semaphore;
   disp->CreateCommandPool = count_create_command_pool;
   disp->DestroyCommandPool = count_destroy_command_pool;
   disp->AllocateCommandBuffers = count_allocate_command_buffers;
   disp->BeginCommandBuffer = count_begin_command_buffer;
   disp->EndCommandBuffer = count_end_command_buffer;
   disp->ResetCommandBuffer = count_reset_command_buffer;
   disp->CmdCopyBuffer2 = count_cmd_copy_buffer2;
   disp->CmdPipelineBarrier2 = count_cmd_pipeline_barrier2;
   disp->QueueSubmit2 = count_queue_submit2;
   disp->WaitSemaphores = count_wait_semaphores;
}

/* ------------------------------------------------------------------ */
/* 假入口                                                              */
/* ------------------------------------------------------------------ */

static int
fake_ctx_create(struct pan_kmod_dev *dev, uint32_t node_ordinal, uint32_t unit,
                struct pan_wddm_kmod_video_core_ctx *ctx,
                const struct pan_wddm_kmod_video_core_log *log)
{
   (void)log;

   const uint32_t call = ++stats.ctx_create_calls;

   stats.ctx_node[call - 1] = node_ordinal;
   stats.ctx_unit[call - 1] = unit;

   step_record("ctx-create:node=%u:unit=%u", node_ordinal, unit);

   fake_ctx_fence[call - 1].fence.handle = 0xa0 + call;

   *ctx = (struct pan_wddm_kmod_video_core_ctx){
      .dev = dev,
      .hcontext = FAKE_VCONTEXT + call,
      .cmdbuf = {
         .paging_queue = 0x11,
         .sync_object = 0x12,
         .allocation = 0x13,
         .size = 4096,
         .gpu_va = 0x1000 + call,
      },
      .fence = fake_ctx_fence[call - 1].fence,
      .fence_value = 0,
   };

   return 0;
}

static void
fake_ctx_destroy(struct pan_wddm_kmod_video_core_ctx *ctx)
{
   stats.ctx_destroy_calls++;

   step_record("ctx-destroy:gpu_va=0x%" PRIx64, ctx->cmdbuf.gpu_va);
}

static int
fake_fence_create(struct pan_kmod_dev *dev, uint64_t initial_value,
                  struct pan_wddm_fence *out)
{
   (void)dev;
   (void)initial_value;

   const uint32_t call = ++stats.fence_create_calls;

   step_record("fence-create:%u", call);

   /* 第一次是 P，第二次是 X，第三次是 A（队列按这个次序建三条组栅栏） */
   *out = call == 1 ? fake_p.fence
                    : (call == 2 ? fake_x.fence : fake_app.fence);
   out->handle = call == 1 ? 0xb0 : (call == 2 ? 0xb1 : 0xb2);

   return 0;
}

static int32_t
fake_fence_destroy(struct pan_kmod_dev *dev, const struct pan_wddm_fence *fence)
{
   (void)dev;

   stats.fence_destroy_calls++;

   step_record("fence-destroy:%s",
               fence->cpu_va == (const volatile uint64_t *)&fake_p.value
                  ? "P"
                  : (fence->cpu_va == (const volatile uint64_t *)&fake_x.value
                        ? "X" : "A"));

   return 0;
}

static int
fake_fence_cpu_signal(struct pan_kmod_dev *dev,
                      const struct pan_wddm_fence *fence, uint64_t value)
{
   (void)dev;

   if (fence->cpu_va == (const volatile uint64_t *)&fake_x.value) {
      step_record("X-cpu-signal:%" PRIu64, value);

      /* 先记下这次信号，再发布栅栏值：p_atomic_set 是 release 存、主机侧的
       * p_atomic_read 是 acquire 读，主机看到值之后读 x_values[] 才一定读得到
       * 这一项，否则"X 恰好一次"的断言会偶发误报。 */
      if (stats.x_value_count < ARRAY_SIZE(stats.x_values))
         stats.x_values[stats.x_value_count++] = (uint32_t)value;

      p_atomic_set(&fake_x.value, value);
   } else {
      step_record("P-cpu-signal:%" PRIu64, value);
      p_atomic_set(&fake_p.value, value);
   }

   return 0;
}

/* CPU 等本上下文已提交的最高值（拆队列的第 3 步）：假栅栏即时到点，记一行后返回 0。 */
static int
fake_fence_cpu_wait(struct pan_kmod_dev *dev, const struct pan_wddm_fence *fence,
                    uint64_t point, const struct pan_wddm_kmod_video_core_log *log,
                    const char *where)
{
   (void)dev;
   (void)fence;
   (void)log;
   (void)where;

   step_record("ctx-cpu-wait:%" PRIu64, point);

   return 0;
}

/* 假的分片等待。真实的一层每片等 100 毫秒；这里睡一小段（用例给的微秒数），并在
 * 开启时把待发的 P 值写进栅栏：等于模拟 GPU 执行完主上下文上那份信号包。 */
static uint64_t slice_last_point;

static int
fake_fence_cpu_wait_slice(struct pan_kmod_dev *dev,
                          const struct pan_wddm_fence *fence, uint64_t point,
                          uint64_t abs_timeout_ns)
{
   (void)dev;
   (void)abs_timeout_ns;

   stats.slice_calls++;

   /* 同一个点只在第一次分片记一行：P 一直不到的用例会反复进来 */
   if (point != slice_last_point) {
      slice_last_point = point;
      step_record("P-wait-slice:%" PRIu64, point);
   }

   if (fake.p_publish_enabled && fake.p_publish != 0 &&
       fence->cpu_va == (const volatile uint64_t *)&fake_p.value)
      p_atomic_set(&fake_p.value, fake.p_publish);

   const struct timespec ts = { 0, (long)fake.slice_sleep_us * 1000l };

   thrd_sleep(&ts, NULL);

   return pan_wddm_fence_read(fence) >= point ? 0 : -ETIMEDOUT;
}

static int
fake_fence_gpu_signal(struct pan_kmod_dev *dev, uint64_t hcontext,
                      const struct pan_wddm_fence *fence, uint64_t value)
{
   (void)dev;

   if (fence->cpu_va == (const volatile uint64_t *)&fake_app.value) {
      /* 本段的应用信号 A（第 ⑤ 步之后）：主上下文走到就把它写进栅栏，工作线程信号
       * X 之后等的就是它 */
      step_record("gpu-signal-A:%" PRIu64 ":%" PRIx64, value, hcontext);
      p_atomic_set(&fake_app.value, value);
      return 0;
   }

   step_record("gpu-signal-P:%" PRIu64 ":%" PRIx64, value, hcontext);

   if (fence->cpu_va == (const volatile uint64_t *)&fake_p.value) {
      stats.p_signal_calls++;
      if (stats.p_value_count < ARRAY_SIZE(stats.p_values))
         stats.p_values[stats.p_value_count++] = (uint32_t)value;
      /* 待发值留给分片等待：主上下文上的信号包要等应用等待满足才执行 */
      fake.p_publish = value;
   }

   return 0;
}

static int
fake_fence_gpu_wait(struct pan_kmod_dev *dev, uint64_t hcontext, uint32_t count,
                    const struct pan_wddm_fence *fences, const uint64_t *values)
{
   (void)dev;

   step_record("gpu-wait-X:%" PRIu64 ":%" PRIx64, count != 0 ? values[0] : 0,
               hcontext);

   return 0;
}

static VkResult
fake_app_gpu_wait(uint64_t hcontext, uint32_t count,
                  const struct vk_sync_wait *waits)
{
   (void)waits;

   step_record("app-wait:%u:%" PRIx64, count, hcontext);

   stats.app_wait_calls++;

   return VK_SUCCESS;
}

static VkResult
fake_app_gpu_signal(uint64_t hcontext, const struct vk_sync_signal *signal)
{
   (void)signal;

   stats.app_signal_calls++;

   step_record("app-signal:%" PRIx64, hcontext);

   return VK_SUCCESS;
}

/* 假入口取代写表提交的 kmod 一层：记下角色与字节数，回成功与一个递增的栅栏值。 */
static enum pan_wddm_kmod_video_core_outcome
fake_submit(struct panvk_video_queue *queue, enum panvk_video_role role,
            const void *table, uint32_t table_bytes, uint32_t frame,
            uint32_t slot, const char *tag, uint64_t *out_fence)
{
   (void)queue;
   (void)table;
   (void)tag;

   const uint32_t call = ++stats.submit_calls;

   stats.submit_role = role;
   stats.submit_bytes = table_bytes;
   stats.submit_frame = frame;
   stats.submit_slot = slot;

   step_record("submit:role=%s:bytes=%u:frame=%u:slot=%u",
               panvk_video_role_name(role), table_bytes, frame, slot);

   *out_fence = call;

   return PAN_WDDM_VIDEO_CORE_OK;
}

/* 一段的任务。两种队列走不同的提交入口（编码一侧带字节数，解码一侧按单元取），
 * 用例用 push_submit 选。第一次执行只记一行，不碰内部 GPU 队列。 */
static bool task_should_submit;
static uint32_t task_frames;

/* 只看记录的一段（用例 3）：本函数直接调队列的真执行入口，记录由驱动按链表解释。
 * 队列的 task_execute 仍是本函数（不换成真的），因此这一段仍走五步提交、由工作线程
 * 等 P 之后执行、X 由工作线程信号一次。 */
static bool task_should_run_records;

static int
fake_task_execute(struct panvk_video_queue *queue,
                  const struct panvk_video_task *task)
{
   stats.exec_calls++;

   step_record("exec:segment=%u", task->segment);

   if (task_should_run_records) {
      const int ret = panvk_video_worker_execute(queue, task);

      stats.records_runs++;
      stats.records_ret = ret;
      step_record("records:ret=%d", ret);
   }

   if (task_should_submit) {
      uint64_t fence_value = 0;
      int ret;

      if (queue->kind == PANVK_VIDEO_QUEUE_KIND_ENCODE) {
         /* 编码一帧：表的字节数由调用方给 16408 */
         static char enc_table[ENC_TABLE_BYTES];

         ret = panvk_video_worker_submit_bytes(
            queue, PANVK_VIDEO_ROLE_SHADOW_ENC, enc_table, ENC_TABLE_BYTES,
            task_frames + 1u, 2u, "H264", &fence_value);
      } else {
         /* 解码一帧：走按单元取长度的入口（3088 字节） */
         static char dec_table[DEC_TABLE_BYTES];

         ret = panvk_video_worker_submit(
            queue, PANVK_VIDEO_ROLE_SHADOW_MAIN,
            (const RKG_VID_SUB_PRIV *)dec_table, task_frames + 1u, 2u, "H264",
            &fence_value);
      }

      task_frames++;

      if (ret == 0)
         step_record("frame-fence:%" PRIu64, fence_value);
   }

   return 0;
}

static const struct panvk_video_device_queue_ops fake_queue_ops = {
   .ctx_create = fake_ctx_create,
   .ctx_destroy = fake_ctx_destroy,
   .fence_create = fake_fence_create,
   .fence_destroy = fake_fence_destroy,
   .fence_cpu_signal = fake_fence_cpu_signal,
   .fence_cpu_wait = fake_fence_cpu_wait,
   .fence_cpu_wait_slice = fake_fence_cpu_wait_slice,
   .fence_gpu_signal = fake_fence_gpu_signal,
   .fence_gpu_wait = fake_fence_gpu_wait,
   .app_gpu_wait = fake_app_gpu_wait,
   .app_gpu_signal = fake_app_gpu_signal,
   .task_execute = fake_task_execute,
};

/* ------------------------------------------------------------------ */
/* 环境                                                                */
/* ------------------------------------------------------------------ */

static struct pan_kmod_dev fake_kmod;
static struct panvk_video_device fake_video;

/* 开发板读到的一套视频事实（与 panvk_video_memory_test 的 board_facts 相同）：
 * VDPU381 在节点 1、VDPU981 在节点 2、VEPU580 在节点 3。 */
static struct panvk_video_facts
board_facts(void)
{
   struct panvk_video_facts facts;

   memset(&facts, 0, sizeof(facts));
   facts.node_ordinal[VCORE_C_UNIT_VDPU381 - 1] = 1;
   facts.node_ordinal[VCORE_C_UNIT_VDPU981 - 1] = 2;
   facts.node_ordinal[VCORE_C_UNIT_VEPU580 - 1] = 3;
   facts.nodes_read = 1;

   return facts;
}

/* 没有编码核节点的设备（编码族因此不报）：VDPU381=1、VDPU981=2、VEPU580 没有节点。 */
static struct panvk_video_facts
board_facts_without_enc(void)
{
   struct panvk_video_facts facts;

   memset(&facts, 0, sizeof(facts));
   facts.node_ordinal[VCORE_C_UNIT_VDPU381 - 1] = 1;
   facts.node_ordinal[VCORE_C_UNIT_VDPU981 - 1] = 2;
   facts.nodes_read = 1;

   return facts;
}

/* 离线设备 + 假视频对象。每个用例都从头建一次：上一个用例可能把设备置成丢失过。 */
static void
env_init(struct panvk_video_facts facts)
{
   char err[256];

   if (!panvk_per_arch(offline_init)(offline, PANVK_OFFLINE_BOARD_GPU_ID,
                                     PANVK_OFFLINE_BOARD_GPU_VARIANT,
                                     PANVK_OFFLINE_BOARD_SHADER_PRESENT, err,
                                     sizeof(err))) {
      printf("FAIL: offline_init: %s\n", err);
      failures++;
      return;
   }

   memset(&fake_kmod, 0, sizeof(fake_kmod));
   memset(&fake_video, 0, sizeof(fake_video));

   fake_video.device = &offline->dev;
   fake_video.kmod = &fake_kmod;
   fake_video.facts = facts;
   fake_video.queue_ops = &fake_queue_ops;
   offline->dev.video = &fake_video;

   /* vk_queue_init 把队列接到设备的队列链表上；离线设备没有走过 vk_device_init，
    * 这里补上运行时会做的那一步。 */
   list_inithead(&offline->dev.vk.queues);

   /* 查询池的假显存池，以及内部 GPU 队列在设备分派表上的计数替身（见文件头） */
   env_init_query_pools();
   internal_gpu_stubs_install(&offline->dev);

   /* 查询池的写入按队列的设备架构分派（panvk_video_queue_arch 取视频对象的内核
    * 设备的 GPU 号）：假视频对象用离线设备的同一个 GPU 号。 */
   fake_kmod.props.gpu_id = offline->kmod_dev.props.gpu_id;

   stats_reset();
   steps_reset();
   slice_last_point = 0;
   task_should_submit = false;
   task_should_run_records = false;
   task_frames = 0;

   memset(&fake, 0, sizeof(fake));
   fake.slice_sleep_us = 1000;

   fake_fence_init(&fake_p, 0xb0);
   fake_fence_init(&fake_x, 0xb1);
   fake_fence_init(&fake_app, 0xb2);

   for (uint32_t i = 0; i < PANVK_VIDEO_ROLE_COUNT; i++)
      fake_fence_init(&fake_ctx_fence[i], 0xa0 + i);
}

/* 建一条视频队列。应用给的族号按种类给：离线设备没有族表，族号即种类编号，与
 * 生产侧按族表换算的结果相同（panvk_queue_family_kind 的同一支）。 */
static struct panvk_video_queue *
queue_new(enum panvk_video_queue_kind kind)
{
   const float priority = 1.0f;

   const VkDeviceQueueCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = kind == PANVK_VIDEO_QUEUE_KIND_ENCODE
                             ? PANVK_QUEUE_FAMILY_VIDEO_ENCODE
                             : PANVK_QUEUE_FAMILY_VIDEO_DECODE,
      .queueCount = 1,
      .pQueuePriorities = &priority,
   };

   struct vk_queue *vk_queue = NULL;
   VkResult result =
      panvk_video_queue_create(&offline->dev, &info, 0, &vk_queue);

   if (result != VK_SUCCESS) {
      printf("FAIL: panvk_video_queue_create: %d\n", (int)result);
      failures++;
      return NULL;
   }

   return container_of(vk_queue, struct panvk_video_queue, vk);
}

/* 等一个假栅栏的值到点。返回 false 表示超时。 */
static bool
wait_fence_at_least(struct fake_fence *f, uint64_t target, uint32_t timeout_ms)
{
   const uint64_t limit =
      (uint64_t)os_time_get_nano() + (uint64_t)timeout_ms * 1000000ull;

   while ((uint64_t)os_time_get_nano() < limit) {
      if (p_atomic_read(&f->value) >= target)
         return true;

      const struct timespec ts = { 0, 1000000l };

      thrd_sleep(&ts, NULL);
   }

   return p_atomic_read(&f->value) >= target;
}

/* 等一个条件成立。返回 false 表示超时。 */
static bool
wait_until(bool (*pred)(void), uint32_t timeout_ms)
{
   const uint64_t limit =
      (uint64_t)os_time_get_nano() + (uint64_t)timeout_ms * 1000000ull;

   while ((uint64_t)os_time_get_nano() < limit) {
      if (pred())
         return true;

      const struct timespec ts = { 0, 1000000l };

      thrd_sleep(&ts, NULL);
   }

   return pred();
}

/* 一次提交的零件。命令缓冲指针只作占位：队列只拷指针数组，假任务入口不解引用。
 * 用例 3 用的是真记录（见下面"视频命令缓冲的记录与查询池"一节），不用这里的占位。 */
static char dummy_cmdbuf_a;

static struct vk_command_buffer *
dummy_cmdbuf_ptr(char *storage)
{
   return (struct vk_command_buffer *)(void *)storage;
}

/* 一个命令缓冲、没有信号、没有等待的提交。 */
static VkResult
submit_one_cmdbuf(struct panvk_video_queue *queue, char *storage)
{
   struct vk_queue_submit submit;
   struct vk_command_buffer *cmdbufs[1] = { dummy_cmdbuf_ptr(storage) };

   memset(&submit, 0, sizeof(submit));
   submit.command_buffers = cmdbufs;
   submit.command_buffer_count = 1;

   return panvk_video_queue_submit(&queue->vk, &submit);
}

/* ------------------------------------------------------------------ */
/* 视频命令缓冲的记录与查询池                                          */
/* ------------------------------------------------------------------ */

/* 用例 3 的两条命令缓冲，记录只有屏障与查询复位两种。记录按 panvk_video_cmd.h 的
 * 载荷布局建出，与 panvk_video_cmd.c 的分配同一形状（头加定长载荷，按 8 字节对齐）；
 * 本文件用 calloc 申请——执行一侧只按链表读记录，不看命令池。 */
static struct panvk_video_cmd_buffer record_cmd_a;
static struct panvk_video_cmd_buffer record_cmd_b;

static struct panvk_video_cmd_record *
record_add(struct panvk_video_cmd_buffer *cmd, uint32_t kind,
           uint32_t payload_size)
{
   const uint32_t size = (payload_size + 7u) & ~7u;
   struct panvk_video_cmd_record *record = calloc(1, sizeof(*record) + size);

   if (record == NULL) {
      printf("FAIL: no host memory for a record of kind %u\n", kind);
      failures++;
      exit(1);
   }

   record->kind = kind;
   record->payload_size = size;

   if (cmd->records.tail != NULL)
      cmd->records.tail->next = record;
   else
      cmd->records.head = record;
   cmd->records.tail = record;
   cmd->records.count++;

   return record;
}

/* 清空一条命令缓冲的记录并置上视频的一份 ops：执行一侧按 ops 认视频命令缓冲，
 * 不是视频的一份原样跳过。 */
static void
record_cmd_prepare(struct panvk_video_cmd_buffer *cmd)
{
   struct panvk_video_cmd_record *record = cmd->records.head;

   while (record != NULL) {
      struct panvk_video_cmd_record *next = record->next;

      free(record);
      record = next;
   }

   memset(cmd, 0, sizeof(*cmd));
   cmd->vk.ops = &panvk_video_cmd_buffer_ops;
}

/* 一条屏障：载荷的三个计数是应用给的依赖项个数；屏障本身只留作按序的占位，执行时
 * 不做事（落在 panvk_video_worker_run_cmd_buffer 的 default 分支）。 */
static void
record_barrier(struct panvk_video_cmd_buffer *cmd)
{
   struct panvk_video_cmd_barrier *barrier = panvk_video_cmd_record_payload(
      record_add(cmd, PANVK_VIDEO_CMD_BARRIER,
                 sizeof(struct panvk_video_cmd_barrier)));

   barrier->dependency_flags = 0;
   barrier->memory_count = 0;
   barrier->buffer_count = 0;
   barrier->image_count = 0;
}

/* 一条查询复位：执行时清请求范围的可用标志（报告不动，不可用的查询不读报告）。 */
static void
record_reset_query(struct panvk_video_cmd_buffer *cmd, VkQueryPool pool,
                   uint32_t first_query, uint32_t query_count)
{
   struct panvk_video_cmd_reset_query *reset = panvk_video_cmd_record_payload(
      record_add(cmd, PANVK_VIDEO_CMD_RESET_QUERY,
                 sizeof(struct panvk_video_cmd_reset_query)));

   reset->pool = pool;
   reset->first_query = first_query;
   reset->query_count = query_count;
}

static VkDevice
device_handle(void)
{
   return panvk_device_to_handle(&offline->dev);
}

/* 结果状态查询的写入入口（实现在 panvk_vX_query_pool.c）：队列一侧 panvk_video_queue.c
 * 也是自己再声明原型再按架构分派。本文件只用到写入的那一个，因此不包含
 * panvk_query_pool.h——它带进 csf/panvk_cmd_buffer.h，其中几个未用函数在 -W2 下报
 * 警告，而主机单测用不到那些代码。 */
int
panvk_per_arch(query_video_store)(VkQueryPool pool, uint32_t query,
                                  int32_t status);

/* 一条结果状态查询的池子：真池，报告与可用标志从设备的显存池分配（池子的 BO 由
 * env_init_query_pools 给的常驻映射提供）。 */
static VkQueryPool
query_pool_new(uint32_t query_count)
{
   const VkQueryPoolCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .queryType = VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR,
      .queryCount = query_count,
   };
   VkQueryPool pool = VK_NULL_HANDLE;
   const VkResult result =
      panvk_per_arch(CreateQueryPool)(device_handle(), &info, NULL, &pool);

   CHECK(result == VK_SUCCESS, "CreateQueryPool(count %u) returns %d",
         query_count, (int)result);

   return pool;
}

static void
query_pool_destroy(VkQueryPool pool)
{
   panvk_per_arch(DestroyQueryPool)(device_handle(), pool, NULL);
}

/* 读一条结果状态查询：返回 VK_SUCCESS 表示可用（*out_status 是结局），
 * VK_NOT_READY 表示不可用（*out_status 不动）。 */
static VkResult
query_pool_status(VkQueryPool pool, uint32_t query, int32_t *out_status)
{
   uint32_t value = 0;
   const VkResult result = panvk_per_arch(GetQueryPoolResults)(
      device_handle(), pool, query, 1, sizeof(value), &value, 0,
      VK_QUERY_RESULT_WITH_STATUS_BIT_KHR);

   if (out_status != NULL && result == VK_SUCCESS)
      *out_status = (int32_t)value;

   return result;
}

/* ------------------------------------------------------------------ */
/* 用例 1：编码队列的两个上下文都在 VEPU580，解码的角色表不变          */
/* ------------------------------------------------------------------ */

static void
test_encode_contexts(void)
{
   env_init(board_facts());

   struct panvk_video_queue *queue = queue_new(PANVK_VIDEO_QUEUE_KIND_ENCODE);

   if (queue == NULL)
      return;

   /* 编码的角色表：主上下文与影子都在 VEPU580（开发板实测节点序 3、单元 3） */
   CHECK(queue->kind == PANVK_VIDEO_QUEUE_KIND_ENCODE, "queue kind is %u, want %u",
         (unsigned)queue->kind, (unsigned)PANVK_VIDEO_QUEUE_KIND_ENCODE);
   CHECK(queue->ctxs.count == 2, "the encode plan has %u roles, want 2",
         queue->ctxs.count);
   CHECK(queue->ctxs.created == 2, "%u encode contexts are created, want 2",
         queue->ctxs.created);
   CHECK(queue->ctxs.slot[PANVK_VIDEO_ROLE_MAIN].created,
         "the encode main context is not created");
   CHECK(queue->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_ENC].created,
         "the encode shadow context is not created");
   CHECK(queue->ctxs.slot[PANVK_VIDEO_ROLE_MAIN].unit ==
            (uint32_t)VCORE_C_UNIT_VEPU580,
         "the encode main context is on unit %u, want %u",
         queue->ctxs.slot[PANVK_VIDEO_ROLE_MAIN].unit,
         (uint32_t)VCORE_C_UNIT_VEPU580);
   CHECK(queue->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_ENC].unit ==
            (uint32_t)VCORE_C_UNIT_VEPU580,
         "the encode shadow context is on unit %u, want %u",
         queue->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_ENC].unit,
         (uint32_t)VCORE_C_UNIT_VEPU580);
   CHECK(queue->ctxs.slot[PANVK_VIDEO_ROLE_MAIN].node_ordinal == 3,
         "the encode main context is on node %u, want 3",
         queue->ctxs.slot[PANVK_VIDEO_ROLE_MAIN].node_ordinal);
   CHECK(queue->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_ENC].node_ordinal == 3,
         "the encode shadow context is on node %u, want 3",
         queue->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_ENC].node_ordinal);

   /* 解码的角色一个也不在这条队列上 */
   CHECK(!queue->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_MAIN].created,
         "SHADOW_MAIN is created on an encode queue");
   CHECK(!queue->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_AUX].created,
         "SHADOW_AUX is created on an encode queue");

   /* 内核一层收到的两次建上下文都是节点 3、单元 3 */
   CHECK(stats.ctx_create_calls == 2, "context creates are %u, want 2",
         stats.ctx_create_calls);
   for (uint32_t i = 0; i < 2; i++) {
      CHECK(stats.ctx_node[i] == 3, "context %u is on node %u, want 3", i + 1,
            stats.ctx_node[i]);
      CHECK(stats.ctx_unit[i] == (uint32_t)VCORE_C_UNIT_VEPU580,
            "context %u is on unit %u, want %u", i + 1, stats.ctx_unit[i],
            (uint32_t)VCORE_C_UNIT_VEPU580);
   }

   /* 两条组栅栏都建出，拆时先拆栅栏（X 再 P）、再逆序拆两个上下文 */
   CHECK(stats.fence_create_calls == 3, "fence creates are %u, want 3",
         stats.fence_create_calls);

   panvk_video_queue_destroy(&queue->vk);

   CHECK(stats.fence_destroy_calls == 3, "fence destroys are %u, want 3",
         stats.fence_destroy_calls);
   CHECK(stats.ctx_destroy_calls == 2, "context destroys are %u, want 2",
         stats.ctx_destroy_calls);

   const int fence_gone = step_index_prefix("fence-destroy:X");
   const int ctx_gone = step_index_prefix("ctx-destroy:");

   CHECK(fence_gone >= 0 && ctx_gone >= 0 && fence_gone < ctx_gone,
         "the fences are not destroyed before the contexts (fence %d, context "
         "%d)", fence_gone, ctx_gone);

   /* 同一套开发板节点上建解码队列：角色表与当前实现相同（三个角色，两条单元） */
   env_init(board_facts());

   struct panvk_video_queue *dec = queue_new(PANVK_VIDEO_QUEUE_KIND_DECODE);

   if (dec == NULL)
      return;

   CHECK(dec->kind == PANVK_VIDEO_QUEUE_KIND_DECODE, "queue kind is %u, want %u",
         (unsigned)dec->kind, (unsigned)PANVK_VIDEO_QUEUE_KIND_DECODE);
   CHECK(dec->ctxs.count == 3, "the decode plan has %u roles, want 3",
         dec->ctxs.count);
   CHECK(dec->ctxs.slot[PANVK_VIDEO_ROLE_MAIN].unit ==
               (uint32_t)VCORE_C_UNIT_VDPU381 &&
            dec->ctxs.slot[PANVK_VIDEO_ROLE_MAIN].node_ordinal == 1,
         "the decode main context is on node %u unit %u, want node 1 unit %u",
         dec->ctxs.slot[PANVK_VIDEO_ROLE_MAIN].node_ordinal,
         dec->ctxs.slot[PANVK_VIDEO_ROLE_MAIN].unit,
         (uint32_t)VCORE_C_UNIT_VDPU381);
   CHECK(dec->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_MAIN].unit ==
               (uint32_t)VCORE_C_UNIT_VDPU381 &&
            dec->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_MAIN].node_ordinal == 1,
         "the decode main shadow is on node %u unit %u, want node 1 unit %u",
         dec->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_MAIN].node_ordinal,
         dec->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_MAIN].unit,
         (uint32_t)VCORE_C_UNIT_VDPU381);
   CHECK(dec->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_AUX].unit ==
               (uint32_t)VCORE_C_UNIT_VDPU981 &&
            dec->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_AUX].node_ordinal == 2,
         "the decode aux shadow is on node %u unit %u, want node 2 unit %u",
         dec->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_AUX].node_ordinal,
         dec->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_AUX].unit,
         (uint32_t)VCORE_C_UNIT_VDPU981);
   CHECK(!dec->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_ENC].created,
         "SHADOW_ENC is created on a decode queue");

   panvk_video_queue_destroy(&dec->vk);

   /* 没有 VEPU580 的节点：建编码队列返回 VK_ERROR_INITIALIZATION_FAILED 并写一行 */
   env_init(board_facts_without_enc());
   steps_reset();

   const float priority = 1.0f;
   const VkDeviceQueueCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = PANVK_QUEUE_FAMILY_VIDEO_ENCODE,
      .queueCount = 1,
      .pQueuePriorities = &priority,
   };
   struct vk_queue *vk_queue = NULL;

   cap_begin();
   const VkResult no_node =
      panvk_video_queue_create(&offline->dev, &info, 0, &vk_queue);
   const char *log = cap_end();

   CHECK(no_node == VK_ERROR_INITIALIZATION_FAILED,
         "creating an encode queue without the VEPU580 node returned %d, want "
         "%d", (int)no_node, (int)VK_ERROR_INITIALIZATION_FAILED);
   CHECK(vk_queue == NULL, "a queue was handed out although creation failed");
   /* 只按子串核对，不锁死整句：解码一侧从头到尾的日志做过一次语义不变的措辞调整
    * （"this role is not in the queue's plan" 改成 "... the %s queue's plan"、
    * "the VDPU381 node is absent (node ordinal %u, unit %u)" 改成 "cannot build the
    * %s queue's context group: unit %u has no node (node ordinal 0)"），指名单元与
    * 缺席节点这一点没有变。 */
   CHECK(strstr(log, "unit 3 has no node") != NULL,
         "the line does not name unit 3 and the absent node: %s", log);
   CHECK(stats.ctx_create_calls == 0,
         "%u contexts were created although the main node is absent",
         stats.ctx_create_calls);
}

/* ------------------------------------------------------------------ */
/* 用例 2：一段里执行过一帧编码                                        */
/* ------------------------------------------------------------------ */

static void
test_encode_segment(void)
{
   env_init(board_facts());

   struct panvk_video_queue *queue = queue_new(PANVK_VIDEO_QUEUE_KIND_ENCODE);

   if (queue == NULL)
      return;

   steps_reset();
   stats_reset();

   task_should_submit = true;
   fake.p_publish_enabled = true;

   const VkResult result = submit_one_cmdbuf(queue, &dummy_cmdbuf_a);

   CHECK(result == VK_SUCCESS, "submit returned %d", (int)result);
   CHECK(wait_fence_at_least(&fake_x, 1, 3000),
         "X did not reach 1 (X=%" PRIu64 ")", p_atomic_read(&fake_x.value));

   /* 次序：执行 → 信号 X */
   const int exec = step_index_prefix("exec:");
   const int x_done = step_index_prefix("X-cpu-signal:");

   CHECK(exec >= 0, "the segment did not run");
   CHECK(x_done >= 0, "X was not signalled");
   CHECK(exec < x_done, "the X signal (step %d) comes before the run (step %d)",
         x_done, exec);
   CHECK(stats.exec_calls == 1, "the segment ran %u times, want 1",
         stats.exec_calls);
   CHECK(stats.x_value_count == 1 && stats.x_values[0] == 1,
         "X values: %u -> %u, want exactly one value 1", stats.x_value_count,
         stats.x_values[0]);

   /* 一帧编码按 16408 字节提交到影子上下文 */
   CHECK(stats.submit_calls == 1, "%u frame submits, want 1", stats.submit_calls);
   CHECK(stats.submit_role == PANVK_VIDEO_ROLE_SHADOW_ENC,
         "the frame went to role %s, want SHADOW_ENC",
         panvk_video_role_name(stats.submit_role));
   CHECK(stats.submit_bytes == ENC_TABLE_BYTES,
         "the kernel entry received %u table bytes, want %u", stats.submit_bytes,
         ENC_TABLE_BYTES);

   /* 一段的步骤只有主上下文上的信号 P、GPU 等 X、工作线程等 P 的那一片、执行、写表
    * 提交、本帧的栅栏值、信号 X 与第 ⑤ 步之后的应用信号 A，共 8 步。 */
   CHECK(steps_total() == 8, "the segment recorded %u steps, want 8 (P, X wait, P "
         "slice, exec, submit, frame fence, X, A)", steps_total());
   CHECK(step_count_prefix("P-wait-slice:") == 1,
         "the worker entered %u slices waiting for P, want 1",
         step_count_prefix("P-wait-slice:"));
   CHECK(stats.exec_calls == 1 && step_index_prefix("exec:") <
            step_index_prefix("submit:"),
         "the frame submit does not follow the run of the segment");
   CHECK(step_count_prefix("submit:") == 1,
         "the segment submitted %u frames to the kernel entry, want 1",
         step_count_prefix("submit:"));
   CHECK(step_count_prefix("gpu-signal-P:") == 1,
         "the segment signalled P %u times, want 1",
         step_count_prefix("gpu-signal-P:"));
   CHECK(step_count_prefix("gpu-wait-X:") == 1,
         "the segment waited X %u times, want 1",
         step_count_prefix("gpu-wait-X:"));
   CHECK(step_count_prefix("X-cpu-signal:") == 1,
         "the worker signalled X %u times in one segment, want 1",
         step_count_prefix("X-cpu-signal:"));

   /* 内部 GPU 队列上没有提交。执行这一段走的是假任务入口（假入口只调写表提交，上面
    * 那 7 步记的也是它），因此这里能证明的是：这一段没有调 panvk_video_gpu.c 建内部
    * 队列、录内部命令、提交或等完成时经的设备分派表入口——那些入口在本文件里换成了
    * 计数替身，计数为零即表示一次也没进来。范围仅到这里：命令缓冲里的记录没有被
    * 解释（执行被整体替换），记录的解释与内部 GPU 队列的零提交在用例 3 里走真入口
    * 核对。写表提交走假入口，本用例按 1 次核对（它的字节数在用例 4 里核对）。
    *
    * 还有一点范围：panvk_video_gpu_get 是驱动内的直接调用、不经过设备分派表，因此
    * 这里的零计数不覆盖"调了 panvk_video_gpu_get 但在碰设备分派表之前就返回 NULL"
    * 的情形（panvk_video_gpu.c 中该函数的几条早退：队列为空、不是工作线程、设备已
    * 丢失、分配失败）。早退本身意味着没有碰内部队列，故不削弱"没有提交"的结论。 */
   CHECK(offline->dev.vk.dispatch_table.QueueSubmit2 == count_queue_submit2 &&
            offline->dev.vk.dispatch_table.CreateCommandPool ==
               count_create_command_pool,
         "the internal GPU queue counters are not installed on the device's "
         "dispatch table; the zero count below would prove nothing");
   CHECK(stats.internal_gpu_calls == 0,
         "the segment took %u internal GPU queue entr(ies) (first: %s); one video "
         "command buffer with a frame submit makes no submission there",
         stats.internal_gpu_calls, step_name_prefix("internal-gpu:"));

   panvk_video_queue_destroy(&queue->vk);
}

/* ------------------------------------------------------------------ */
/* 用例 3：一段只有屏障与查询复位                                      */
/* ------------------------------------------------------------------ */

static void
test_barrier_only_segment(void)
{
   env_init(board_facts());

   struct panvk_video_queue *queue = queue_new(PANVK_VIDEO_QUEUE_KIND_ENCODE);

   if (queue == NULL)
      return;

   /* 一条真的结果状态查询池子，两条查询先写成可用（用工作线程写结果的同一个按架构
    * 入口），复位之后回到不可用是可观察的。 */
   VkQueryPool pool = query_pool_new(2);

   if (pool == VK_NULL_HANDLE)
      return;

   int32_t status = 0;
   VkResult before = VK_SUCCESS;

   CHECK(panvk_per_arch(query_video_store)(
            pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR) == 0,
         "arming query 0 fails");
   CHECK(panvk_per_arch(query_video_store)(
            pool, 1, (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR) == 0,
         "arming query 1 fails");

   before = query_pool_status(pool, 0, &status);
   CHECK(before == VK_SUCCESS &&
            status == (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR,
         "query 0 before the segment is %d with status %d, want COMPLETE (%d)",
         (int)before, (int)status, (int)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);

   before = query_pool_status(pool, 1, &status);
   CHECK(before == VK_SUCCESS &&
            status == (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR,
         "query 1 before the segment is %d with status %d, want ERROR (%d)",
         (int)before, (int)status, (int)VK_QUERY_RESULT_STATUS_ERROR_KHR);

   steps_reset();
   stats_reset();

   task_should_run_records = true;
   fake.p_publish_enabled = true;

   /* 两条命令缓冲，每条只含一条屏障与一条查询复位：
    *   A：屏障 → 复位查询 0
    *   B：屏障 → 复位查询 1
    * 屏障落在执行一侧的 default 分支（没有副作用），复位走按架构的复位入口。两条
    * 查询都回到不可用，说明执行走到了两条命令缓冲各自的复位记录，也就走过了排在它
    * 前面的屏障记录。 */
   record_cmd_prepare(&record_cmd_a);
   record_barrier(&record_cmd_a);
   record_reset_query(&record_cmd_a, pool, 0, 1);

   record_cmd_prepare(&record_cmd_b);
   record_barrier(&record_cmd_b);
   record_reset_query(&record_cmd_b, pool, 1, 1);

   struct vk_queue_submit submit;
   struct vk_command_buffer *cmdbufs[2] = {
      &record_cmd_a.vk,
      &record_cmd_b.vk,
   };

   memset(&submit, 0, sizeof(submit));
   submit.command_buffers = cmdbufs;
   submit.command_buffer_count = 2;

   const VkResult result = panvk_video_queue_submit(&queue->vk, &submit);

   CHECK(result == VK_SUCCESS, "submit returned %d", (int)result);
   CHECK(wait_fence_at_least(&fake_x, 1, 3000),
         "X did not reach 1 (X=%" PRIu64 ")", p_atomic_read(&fake_x.value));

   CHECK(stats.exec_calls == 1, "the segment ran %u times, want 1",
         stats.exec_calls);

   /* 记录由队列的真执行入口解释：假任务入口在一段里调 panvk_video_worker_execute，
    * 队列的 task_execute 仍是假入口（不换成真的），这一段因此仍走五步提交。 */
   CHECK(stats.records_runs == 1 && stats.records_ret == 0,
         "the records were run %u time(s) with result %d, want once with 0",
         stats.records_runs, stats.records_ret);
   CHECK(step_count_prefix("records:") == 1 && step_index_prefix("records:") >
            step_index_prefix("exec:"),
         "the records do not run inside the segment's execution");

   /* 这一段只信号 X 一次，值取段号 1 */
   CHECK(stats.x_value_count == 1 && stats.x_values[0] == 1,
         "X values: %u -> %u, want exactly one value 1", stats.x_value_count,
         stats.x_values[0]);

   /* 写表提交一次也没有：屏障不提交，查询复位也不提交 */
   CHECK(stats.submit_calls == 0,
         "%u frames were submitted by a segment with no frame command",
         stats.submit_calls);
   CHECK(step_count_prefix("submit:") == 0,
         "a segment with no frame command reached the kernel submit entry");

   /* 内部 GPU 队列一次也没有进来（与用例 2 同一个计数） */
   CHECK(stats.internal_gpu_calls == 0,
         "the segment took %u internal GPU queue entr(ies) (first: %s); a "
         "barrier and a query reset make no submission there",
         stats.internal_gpu_calls, step_name_prefix("internal-gpu:"));

   /* 查询复位有可观察的效果：两条查询回到不可用，报告不再被读 */
   status = 0x5a5a5a5a;
   before = query_pool_status(pool, 0, &status);
   CHECK(before == VK_NOT_READY,
         "after the segment query 0 is %d, want VK_NOT_READY", (int)before);
   CHECK(status == 0x5a5a5a5a, "the unavailable query 0 wrote 0x%x",
         (uint32_t)status);

   /* 查询 1 与查询 0 对称核对：也回到不可用，报告同样不被写 */
   status = 0x5a5a5a5a;
   before = query_pool_status(pool, 1, &status);
   CHECK(before == VK_NOT_READY,
         "after the segment query 1 is %d, want VK_NOT_READY", (int)before);
   CHECK(status == 0x5a5a5a5a, "the unavailable query 1 wrote 0x%x",
         (uint32_t)status);

   /* 一段的步骤：GPU 信号 P、GPU 等 X、等 P 的一片、执行、解释记录、信号 X、应用
    * 信号 A */
   CHECK(steps_total() == 7, "the segment recorded %u steps, want 7 (P, X wait, P "
         "slice, exec, records, X, A)", steps_total());
   CHECK(step_count_prefix("gpu-signal-P:") == 1,
         "the segment signalled P %u times, want 1",
         step_count_prefix("gpu-signal-P:"));
   CHECK(step_count_prefix("gpu-wait-X:") == 1,
         "the segment waited X %u times, want 1",
         step_count_prefix("gpu-wait-X:"));
   CHECK(step_count_prefix("X-cpu-signal:") == 1,
         "the worker signalled X %u times in one segment, want 1",
         step_count_prefix("X-cpu-signal:"));

   query_pool_destroy(pool);
   panvk_video_queue_destroy(&queue->vk);
}

/* ------------------------------------------------------------------ */
/* 用例 4：带字节数的提交与解码一侧的 3088                              */
/* ------------------------------------------------------------------ */

static void
test_table_bytes(void)
{
   /* 编码一侧：16408 字节 */
   env_init(board_facts());

   struct panvk_video_queue *enc = queue_new(PANVK_VIDEO_QUEUE_KIND_ENCODE);

   if (enc == NULL)
      return;

   steps_reset();
   stats_reset();
   task_should_submit = true;
   fake.p_publish_enabled = true;

   CHECK(submit_one_cmdbuf(enc, &dummy_cmdbuf_a) == VK_SUCCESS,
         "the encode submit failed");
   CHECK(wait_fence_at_least(&fake_x, 1, 3000),
         "X did not reach 1 on the encode queue (X=%" PRIu64 ")",
         p_atomic_read(&fake_x.value));

   CHECK(stats.submit_calls == 1, "%u frame submits, want 1", stats.submit_calls);
   CHECK(stats.submit_bytes == 16408u,
         "the encode table is %u bytes at the kernel entry, want 16408",
         stats.submit_bytes);
   CHECK(stats.submit_bytes == ENC_TABLE_BYTES,
         "the encode table size %u differs from RKG_VID_SUB_ENC_PRIV_SIZE %u",
         stats.submit_bytes, ENC_TABLE_BYTES);

   panvk_video_queue_destroy(&enc->vk);

   /* 解码一侧：经 panvk_video_worker_submit 仍是 3088 字节 */
   env_init(board_facts());

   struct panvk_video_queue *dec = queue_new(PANVK_VIDEO_QUEUE_KIND_DECODE);

   if (dec == NULL)
      return;

   steps_reset();
   stats_reset();
   task_should_submit = true;
   fake.p_publish_enabled = true;

   CHECK(submit_one_cmdbuf(dec, &dummy_cmdbuf_a) == VK_SUCCESS,
         "the decode submit failed");
   CHECK(wait_fence_at_least(&fake_x, 1, 3000),
         "X did not reach 1 on the decode queue (X=%" PRIu64 ")",
         p_atomic_read(&fake_x.value));

   CHECK(stats.submit_calls == 1, "%u frame submits, want 1", stats.submit_calls);
   CHECK(stats.submit_role == PANVK_VIDEO_ROLE_SHADOW_MAIN,
         "the decode frame went to role %s, want SHADOW_MAIN",
         panvk_video_role_name(stats.submit_role));
   CHECK(stats.submit_bytes == 3088u,
         "the decode table is %u bytes at the kernel entry, want 3088",
         stats.submit_bytes);
   CHECK(stats.submit_bytes == DEC_TABLE_BYTES,
         "the decode table size %u differs from RKG_VID_SUB_PRIV_SIZE %u",
         stats.submit_bytes, DEC_TABLE_BYTES);

   panvk_video_queue_destroy(&dec->vk);
}

/* ------------------------------------------------------------------ */
/* 用例 5：非工作线程调编码一侧的提交                                  */
/* ------------------------------------------------------------------ */

static void
test_submit_outside_worker(void)
{
   env_init(board_facts());

   struct panvk_video_queue *queue = queue_new(PANVK_VIDEO_QUEUE_KIND_ENCODE);

   if (queue == NULL)
      return;

   stats_reset();

   /* 设备节点序取开发板实测的 VEPU580 = 3；私有数据按编码一帧的长度给 */
   static char table[ENC_TABLE_BYTES];
   uint64_t fence_value = 0xdeadbeefull;

   cap_begin();
   const int ret = panvk_video_worker_submit_bytes(
      queue, PANVK_VIDEO_ROLE_SHADOW_ENC, table, ENC_TABLE_BYTES, 1u, 2u, "H264",
      &fence_value);
   const char *log = cap_end();

   CHECK(ret == -EINVAL, "the submit outside the worker returned %d, want %d",
         ret, -EINVAL);
   CHECK(fence_value == 0,
         "the refused submit wrote the fence value %" PRIu64 ", want 0",
         fence_value);
   CHECK(count_of(log, "worker thread only") == 1,
         "%u lines say the entry runs on the worker thread only, want 1: %s",
         count_of(log, "worker thread only"), log);
   CHECK(count_of(log, "video queue") == 1,
         "%u lines name the queue, want 1: %s", count_of(log, "video queue"), log);
   CHECK(stats.submit_calls == 0,
         "%u frames reached the kernel entry from outside the worker",
         stats.submit_calls);
   CHECK(p_atomic_read(
            &queue->diag.count[PANVK_VIDEO_QUEUE_REASON_NOT_WORKER]) == 1,
         "not-worker lines: %u, want 1",
         p_atomic_read(
            &queue->diag.count[PANVK_VIDEO_QUEUE_REASON_NOT_WORKER]));
   CHECK(!vk_queue_is_lost(&queue->vk),
         "a refused submit marked the queue lost");

   panvk_video_queue_destroy(&queue->vk);
}

/* ------------------------------------------------------------------ */
/* 用例 6：拆除时有 2 段排队（设备丢失）                               */
/* ------------------------------------------------------------------ */

static struct panvk_video_queue *queue_of_test;

static bool
pred_two_queued(void)
{
   if (stats.slice_calls == 0)
      return false;

   mtx_lock(&queue_of_test->worker.mutex);
   const bool done = queue_of_test->worker.queued == 1;
   mtx_unlock(&queue_of_test->worker.mutex);

   /* 工作线程取走了第一段、停在该段的 P 上，链表里还剩第二段 */
   return done && queue_of_test->next_segment == 2 &&
          stats.x_value_count == 0 && stats.exec_calls == 0;
}

static void
test_teardown_with_two_queued(void)
{
   env_init(board_facts());

   struct panvk_video_queue *queue = queue_new(PANVK_VIDEO_QUEUE_KIND_ENCODE);

   if (queue == NULL)
      return;

   steps_reset();
   stats_reset();

   task_should_submit = true;
   fake.p_publish_enabled = false;
   queue_of_test = queue;

   for (uint32_t i = 0; i < 2; i++) {
      const VkResult result = submit_one_cmdbuf(queue, &dummy_cmdbuf_a);

      CHECK(result == VK_SUCCESS, "submit %u returned %d", i + 1, (int)result);
   }

   CHECK(queue->next_segment == 2, "next segment is %u, want 2",
         queue->next_segment);
   CHECK(wait_until(pred_two_queued, 3000),
         "two segments did not stay queued (queued=%u, slices=%u)",
         queue->worker.queued, stats.slice_calls);

   /* 设备丢失：工作线程等不到 P，拆除时不再执行任务，只按序信号 X */
   vk_device_set_lost(&offline->dev.vk, "test: the device is removed");

   panvk_video_queue_destroy(&queue->vk);
   queue_of_test = NULL;

   CHECK(stats.exec_calls == 0,
         "segments ran %u times although the device was removed and the queue "
         "was destroyed", stats.exec_calls);
   CHECK(stats.submit_calls == 0,
         "%u frames were submitted after the device was removed",
         stats.submit_calls);
   CHECK(stats.x_value_count == 2 && stats.x_values[0] == 1 &&
            stats.x_values[1] == 2,
         "X values: %u -> %u %u (want 2: 1 2)", stats.x_value_count,
         stats.x_values[0], stats.x_values[1]);
}

int
main(void)
{
   offline = calloc(1, sizeof(*offline));
   if (offline == NULL) {
      printf("out of memory\n");
      return 1;
   }

   steps_init();

   /* 写表提交的内核一层换成假入口（连分页点一并：单测没有进程 VM） */
   panvk_video_queue_test_submit_hook(fake_submit);

   test_encode_contexts();
   test_encode_segment();
   test_barrier_only_segment();
   test_table_bytes();
   test_submit_outside_worker();
   test_teardown_with_two_queued();

   panvk_video_queue_test_submit_hook(NULL);

   if (failures == 0)
      printf("panvk_video_enc_queue: all checks passed\n");
   else
      printf("panvk_video_enc_queue: %d check(s) failed\n", failures);

   return failures == 0 ? 0 : 1;
}
