/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 假的后端表：五步各建一个哨兵指针填进设备对象（第五步的布局不在设备对象里）、
 * 各记一条记录，逆操作再各记一条；内存一节（导入、打开、释放、映射、解除映射、
 * 建缓冲、拆缓冲、让出、收回）与着色器四项（建布局、拆布局、编译、销毁着色器）各记一条
 * 调用记录，交回内存对象、缓冲、CPU 地址与着色器对象的哨兵，并写进记录。判据与
 * 用具见 d3d12_fake_backend.h。
 *
 * 与真的后端表同一约定：物理设备那一步成功之后，kmod 设备交给物理设备
 * （dev->kmod_device 置空），因此 kmod:destroy 那一条不再销毁任何东西，只释放
 * 传输上下文的位置留给真的实现。
 *
 * 未释放计数：kmod 设备、内部物理设备与内部逻辑设备三步建出来的对象各按
 * d3d12_device_live_add 记一笔，逆操作按 d3d12_device_live_remove 减一笔（内部实例
 * 与内部绑定布局不记）。逆操作只在对应那一步建成过之后才减，否则失败路径上无条件
 * 调的五条逆操作会把没建过的对象也减掉。三类的分配对应关系：kmod 设备一个上下文，
 * 内部物理设备一个同步对象，内部逻辑设备一个分配。着色器对象由编译入口加一笔、
 * 销毁入口减一笔。
 *
 * 着色器、图像、视频、稀疏、光追、队列与呈现、命令七族（各自的状态、假实现、子表或
 * 主表项与访问器）在 d3d12_fake_backend_shader.c、_image.c、_video.c、_sparse.c、
 * _raytrace.c、_queue.c、_cmd.c；各族 .c 之间的接口在 d3d12_fake_backend_priv.h。
 */
// 文档：D12-TEST-UNIT

#include "d3d12_fake_backend.h"
#include "d3d12_fake_backend_priv.h"

#include "d3d12_device.h"
#include "d3d12_log.h"

/* 后端表末尾五项装的真函数（与改成经表调用之前前端直调的是同一批）：取四套布局与
 * 顶点输入翻译（视频子表末尾六项的在 d3d12_fake_backend_video.c）。71 个单测目标的
 * 依赖里都有 d3d12_panvk_dev_deps，这些头都找得到。 */
#include "d3d12_panvk_layouts.h"
#include "d3d12_vertex_input_vk.h"

#include "util/simple_mtx.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>


static const char *steps[D3D12_FAKE_BACKEND_STEPS];
static int step_count;

static uint64_t reserve_address[D3D12_FAKE_BACKEND_RESERVES];
static uint64_t reserve_size[D3D12_FAKE_BACKEND_RESERVES];
static int reserve_count;

/* 内存一节的记录。上限之外的调用只把条数加一，不再记录。 */
static struct d3d12_fake_backend_memory_call
   memory_calls[D3D12_FAKE_BACKEND_MEMORY_CALLS];
static int memory_call_count;

/* 分配日志属主一项的记录。与内存调用共用序号，用例据此核对它在放掉内存对象之前
 * 还是之后。这一项不进调用步骤表。 */
static struct d3d12_fake_backend_owner_call
   owner_calls[D3D12_FAKE_BACKEND_OWNER_CALLS];
static int owner_call_count;
static uint32_t call_seq;

/* 交回的 GPU 地址取开发板实测的地址堆起点 0x102000000（逻辑设备的地址堆是
 * [0x102000000, 0x200000000)）。假后端不分配地址，只回一个用例可核对的取值。 */
#define D3D12_FAKE_BACKEND_MEMORY_ADDRESS 0x102000000ULL
#define D3D12_FAKE_BACKEND_ADDRESS_HEAP_START 0x102000000ULL
#define D3D12_FAKE_BACKEND_ADDRESS_HEAP_SIZE 0xFE000000ULL

/* 失败注入：非负时那一步返回 fail_hr。 */
static int fail_step = -1;
static HRESULT fail_hr = S_OK;

/* 内存导入的失败注入：非 S_OK 时导入返回它且不交回输出。0 表示成功路径。 */
static HRESULT fail_memory_import_hr = S_OK;

/* 按给定地址导入的失败注入：非 S_OK 时那一次导入返回它且不交回输出，模拟 PanVK
 * 取不到给定地址（地址已被占用、跨预留范围）。0 表示成功路径。 */
static HRESULT fail_memory_import_at_hr = S_OK;

/* 映射的失败注入：非 S_OK 时映射返回它且不交回指针。0 表示成功路径。 */
static HRESULT fail_memory_map_hr = S_OK;

/* 数据窗口径（见 d3d12_fake_backend_set_data_windows）：关闭时 address_stats 报
 * data_window_size 0，memory_import_ex 按旧的两项交回。打开时应用堆的自选导入从
 * 假数据窗 [0x200000000, 0x300000000) 自顶向下发地址，data_next 是下一次的上界。 */
#define D3D12_FAKE_BACKEND_DATA_WINDOW_START 0x200000000ULL
#define D3D12_FAKE_BACKEND_DATA_WINDOW_SIZE 0x100000000ULL
#define D3D12_FAKE_BACKEND_DATA_WINDOW_MAX 4u
static bool data_windows_on;
static uint64_t data_next =
   D3D12_FAKE_BACKEND_DATA_WINDOW_START + D3D12_FAKE_BACKEND_DATA_WINDOW_SIZE;

/* address_stats 报的两个已用量（d3d12_fake_backend_set_address_used）。 */
static uint64_t stats_as_used;
static uint64_t stats_data_used;

/* memory_import_ex 的失败注入（d3d12_fake_backend_inject_import_ex_failure）。 */
static HRESULT fail_import_ex_hr = S_OK;
static uint32_t fail_import_ex_fail;
static uint32_t fail_import_ex_heap;
static bool fail_import_ex_have_stats;
static struct d3d12_address_stats fail_import_ex_stats;

/* 打开的失败注入：非 S_OK 时打开返回它且不交回任何输出。0 表示成功路径。 */
static HRESULT fail_memory_open_hr = S_OK;

/* 成功导入时交回的分配管理权。缺省为真：kmod 持有分配。 */
static bool import_owned = true;

/* 可写映射的格数。关闭时导入与映射仍交回下面的哨兵。解绑失败留下的块不再释放，
 * 各占一格：解码器堆的用例里旧格式的 8 块、H.264 的 9 块与后处理块用例的 2 块（堆内
 * 原生面与后处理块）先后各留一份，合计 19 格；取 32 留出余量。 */
#define D3D12_FAKE_WRITABLE_SLOTS 32

struct d3d12_fake_writable_slot {
   int live;
   uint64_t size;
   uint64_t address;
   void *bytes;
};

static int writable_map_on;
static struct d3d12_fake_writable_slot
   writable_slots[D3D12_FAKE_WRITABLE_SLOTS];
static uint64_t writable_next_address = D3D12_FAKE_BACKEND_MEMORY_ADDRESS;
static simple_mtx_t writable_lock = SIMPLE_MTX_INITIALIZER;

/* 可写映射首次分配的内存里的填充值。缺省 0：与 calloc 的结果逐字节相同。
 * 用例传非 0 值（例如 0xCD）时，调用方必须先清零才能读到 0，据此核对清零确实
 * 执行过。 */
static unsigned char writable_map_fill;

/* 建缓冲的失败注入：非 S_OK 时建缓冲返回它且不交回输出。0 表示成功路径。 */
static HRESULT fail_buffer_create_hr = S_OK;

/* 收回的失败注入：复位之后第 fail_memory_reclaim_at 次（从 0 数）收回回 E_FAIL，
 * 其余仍然成功。-1 表示不注入。 */
static int fail_memory_reclaim_at = -1;
static int memory_reclaim_calls;

static HRESULT fail_zero_vertex_buffer_create_hr = S_OK;

/* 全零顶点缓冲那一步取到的 GPU 地址，没建时为 0。候选起点都在假后端的地址堆
 * [0x102000000, 0x200000000) 里；建的时候挑第一个不落在已预留窗口里的，用来核
 * 对零顶点缓冲排在预留之后（预留先占住的窗口它不会再去用）。 */
static uint64_t zero_vb_address;
static const uint64_t zero_vb_candidates[] = {
   0x110000000ull,
   0x118000000ull,
   0x120000000ull,
   0x1f0000000ull,
};

/* 各步是否建成过。逆操作按它决定要不要减未释放计数。 */
static bool step_built[D3D12_FAKE_STEP_COUNT];

/* 填进设备对象的哨兵。前四步各用一个，用例据此判断设备里存的是哪一步的结果；
 * 第五步的布局不进设备对象，没有哨兵。 */
static char fake_kmod_device;
static char fake_instance;
static char fake_physical_device;
static char fake_logical_device;
static char fake_zero_vertex_buffer;

/* 内存一节交回的哨兵：一个内存对象与一个缓冲。用例据此判断前端存下、传回的是不是
 * 后端交回的那一个。 */
static char fake_memory_object;
static char fake_buffer_object;

/* 没开可写映射时映射交回的 CPU 地址：首次映射时用 VirtualAlloc 保留一段 256 MiB
 * 的地址，只把前 1 MiB 提交为 PAGE_READONLY 的全 0 内存，其余只保留、不提交；此后
 * 每次交回同一个地址，进程退出时由系统收回。读不越过 1 MiB 的用例仍然通过；漏开
 * 可写映射而写进映射内存的用例在第一次写入处访问违例；越过 1 MiB 的读写落在只保留
 * 的地址上，同样立刻访问违例，不会落到相邻的分配。调试器栈顶就是访问点。不用静态
 * 变量作哨兵：静态变量之后是测试与 CRT 的静态数据，写进去不会立刻失败，而是写坏
 * 日志收集、计数与退出锁。1 MiB 大于各用例映射的内嵌堆与缓冲。 */
#define D3D12_FAKE_READONLY_MAP_BYTES (1u << 20)
#define D3D12_FAKE_READONLY_RESERVE_BYTES (256u << 20)
static void *readonly_map_bytes;
static simple_mtx_t readonly_map_lock = SIMPLE_MTX_INITIALIZER;

void
d3d12_fake_record(const char *name)
{
   if (step_count < D3D12_FAKE_BACKEND_STEPS)
      steps[step_count] = name;
   step_count++;
}

/* 第 step 步是否要注入失败。 */
static bool
fails_at(int step)
{
   return fail_step == step;
}

static HRESULT
fake_kmod_device_create(struct d3d12_device *dev)
{
   d3d12_fake_record("kmod:create");
   if (fails_at(D3D12_FAKE_STEP_KMOD_DEVICE))
      return fail_hr;
   dev->kmod_device = (struct pan_kmod_dev *)&fake_kmod_device;
   dev->xport_ctx = NULL;
   d3d12_device_live_add(dev, D3D12_DEVICE_LIVE_CONTEXT, 1);
   step_built[D3D12_FAKE_STEP_KMOD_DEVICE] = true;
   return S_OK;
}

static void
fake_kmod_device_destroy(struct d3d12_device *dev)
{
   d3d12_fake_record("kmod:destroy");
   if (step_built[D3D12_FAKE_STEP_KMOD_DEVICE]) {
      d3d12_device_live_remove(dev, D3D12_DEVICE_LIVE_CONTEXT, 1);
      step_built[D3D12_FAKE_STEP_KMOD_DEVICE] = false;
   }
   dev->kmod_device = NULL;
   dev->xport_ctx = NULL;
}

static HRESULT
fake_instance_create(struct d3d12_device *dev)
{
   d3d12_fake_record("instance:create");
   if (fails_at(D3D12_FAKE_STEP_INSTANCE))
      return fail_hr;
   dev->instance = (struct panvk_instance *)&fake_instance;
   step_built[D3D12_FAKE_STEP_INSTANCE] = true;
   return S_OK;
}

static void
fake_instance_destroy(struct d3d12_device *dev)
{
   d3d12_fake_record("instance:destroy");
   step_built[D3D12_FAKE_STEP_INSTANCE] = false;
   dev->instance = NULL;
}

static HRESULT
fake_physical_device_create(struct d3d12_device *dev)
{
   d3d12_fake_record("physical:create");
   if (fails_at(D3D12_FAKE_STEP_PHYSICAL_DEVICE))
      return fail_hr;
   dev->physical_device = (struct panvk_physical_device *)&fake_physical_device;
   /* 与真的实现同一约定：kmod 设备交给物理设备之后不再由本设备持有。 */
   dev->kmod_device = NULL;
   d3d12_device_live_add(dev, D3D12_DEVICE_LIVE_SYNC_OBJECT, 1);
   step_built[D3D12_FAKE_STEP_PHYSICAL_DEVICE] = true;
   return S_OK;
}

static void
fake_physical_device_destroy(struct d3d12_device *dev)
{
   d3d12_fake_record("physical:destroy");
   if (step_built[D3D12_FAKE_STEP_PHYSICAL_DEVICE]) {
      d3d12_device_live_remove(dev, D3D12_DEVICE_LIVE_SYNC_OBJECT, 1);
      step_built[D3D12_FAKE_STEP_PHYSICAL_DEVICE] = false;
   }
   dev->physical_device = NULL;
}

static HRESULT
fake_logical_device_create(struct d3d12_device *dev)
{
   d3d12_fake_record("logical:create");
   if (fails_at(D3D12_FAKE_STEP_LOGICAL_DEVICE))
      return fail_hr;
   dev->logical_device = (struct panvk_device *)&fake_logical_device;
   /* 零顶点缓冲不在这一步：它是步表里紧跟在预留地址范围之后的另一步，见
    * fake_zero_vertex_buffer_create。 */
   dev->zero_vertex_buffer = NULL;
   d3d12_device_live_add(dev, D3D12_DEVICE_LIVE_ALLOCATION, 1);
   step_built[D3D12_FAKE_STEP_LOGICAL_DEVICE] = true;
   return S_OK;
}

/* 全零顶点缓冲那一步：与真实现同一分工，只交出一块 64 字节的缓冲，不碰逻辑设备。
 * 地址按"候选起点里第一个不落在已预留窗口里的"取（假后端的地址分配器就这一条
 * 规律），因此用例可以看出它排在预留之后。 */
static HRESULT
fake_zero_vertex_buffer_create(struct d3d12_device *dev)
{
   uint64_t address = 0;
   UINT i;
   int r;

   d3d12_fake_record("zerovb:create");
   if (fails_at(D3D12_FAKE_STEP_ZERO_VERTEX_BUFFER))
      return fail_hr;
   if (FAILED(fail_zero_vertex_buffer_create_hr)) {
      d3d12_log_once("fake_zero_vertex_buffer_create", "zero vertex buffer",
                     "pfnCreateDevice: cannot create the %u-byte zero vertex "
                     "buffer on device %p, return HRESULT 0x%08lx",
                     (unsigned)D3D12_ZERO_VERTEX_BUFFER_SIZE, (void *)dev,
                     (unsigned long)fail_zero_vertex_buffer_create_hr);
      return fail_zero_vertex_buffer_create_hr;
   }

   for (i = 0; i < ARRAY_SIZE(zero_vb_candidates) && address == 0; i++) {
      const uint64_t candidate = zero_vb_candidates[i];
      bool busy = false;

      for (r = 0; r < reserve_count; r++) {
         if (candidate >= reserve_address[r] &&
             candidate < reserve_address[r] + reserve_size[r]) {
            busy = true;
            break;
         }
      }
      if (!busy)
         address = candidate;
   }
   /* 候选起点都用完时仍给一个地址：这一步的失败留给注入，不按地址不足拒绝。 */
   if (address == 0)
      address = zero_vb_candidates[ARRAY_SIZE(zero_vb_candidates) - 1];

   zero_vb_address = address;
   dev->zero_vertex_buffer = &fake_zero_vertex_buffer;
   return S_OK;
}

static void
fake_logical_device_destroy(struct d3d12_device *dev)
{
   d3d12_fake_record("logical:destroy");
   if (step_built[D3D12_FAKE_STEP_LOGICAL_DEVICE]) {
      d3d12_device_live_remove(dev, D3D12_DEVICE_LIVE_ALLOCATION, 1);
      step_built[D3D12_FAKE_STEP_LOGICAL_DEVICE] = false;
   }
   /* 与真实现同一个次序语义：零顶点缓冲那一步的逆操作在这里一并做（零顶点缓冲 →
    * 逻辑设备），两步拆开之后建立的反序仍然是它。 */
   dev->zero_vertex_buffer = NULL;
   zero_vb_address = 0;
   dev->logical_device = NULL;
}

/* 第六步：内部绑定布局。四套布局不是三类计数里的对象，因此不记未释放计数，只记
 * 建立与拆除各一条。真的实现把四套句柄保存在后端一侧（d3d12_shader_panvk.c），
 * 假后端不需要保存，编译入口也不核对它们。 */
static HRESULT
fake_binding_layouts_create(struct d3d12_device *dev)
{
   (void)dev;
   d3d12_fake_record("layouts:create");
   if (fails_at(D3D12_FAKE_STEP_BINDING_LAYOUTS))
      return fail_hr;
   step_built[D3D12_FAKE_STEP_BINDING_LAYOUTS] = true;
   return S_OK;
}

static void
fake_binding_layouts_destroy(struct d3d12_device *dev)
{
   (void)dev;
   d3d12_fake_record("layouts:destroy");
   step_built[D3D12_FAKE_STEP_BINDING_LAYOUTS] = false;
}

static bool
fake_address_reserve(struct d3d12_device *dev, uint64_t address, uint64_t size)
{
   d3d12_fake_record("reserve");
   /* 已经被内部分配占住的窗口不算空闲：假后端把零顶点缓冲占的地址当成唯一的
    * "已占用"记账。零顶点缓冲排在预留之后时窗口还是空的，预留成功；次序反过来
    * 就会在这里回假，用例据此核对次序。 */
   if (zero_vb_address != 0 &&
       address < zero_vb_address + D3D12_ZERO_VERTEX_BUFFER_SIZE &&
       zero_vb_address < address + size)
      return false;
   if (reserve_count < D3D12_FAKE_BACKEND_RESERVES) {
      reserve_address[reserve_count] = address;
      reserve_size[reserve_count] = size;
   }
   reserve_count++;
   return true;
}

/* 地址堆区间取开发板实测的 [0x102000000, 0x200000000)：建堆的容纳判定按它
 * 拒绝放不下的堆。本项只是读，不记步骤（记了会改变建堆用例核对的调用次序）。 */
static bool
fake_address_range(struct d3d12_device *dev, uint64_t *out_start,
                   uint64_t *out_size)
{
   (void)dev;
   if (out_start == NULL || out_size == NULL)
      return false;
   *out_start = D3D12_FAKE_BACKEND_ADDRESS_HEAP_START;
   *out_size = D3D12_FAKE_BACKEND_ADDRESS_HEAP_SIZE;
   return true;
}

/* GPU 参数取开发板实测值：内核报的 gpu_id 为 0xa8670005、shader_present 为
 * 0x50005（计算核心掩码按它报）、GPU_MEM_FEATURES 为 0x301 即 L2 4 切片、GPU
 * 地址 48 位。本项只是读，不记步骤。 */
static bool
fake_gpu_info(struct d3d12_device *dev, struct d3d12_device_gpu_info *info)
{
   (void)dev;
   if (info == NULL)
      return false;
   *info = (struct d3d12_device_gpu_info){
      .gpu_id = 0xa8670005,
      .variant = 0,
      .core_mask = 0x50005,
      .l2_slices = 4,
      .address_bits = 48,
   };
   return true;
}

/* 记一条内存一节的调用：先按调用次序记进 steps（与各步的建立、拆除共用一条
 * 记录表），再装进内存调用记录。上限之外的调用只计数。 */
static struct d3d12_fake_backend_memory_call *
fake_memory_record(const char *name)
{
   struct d3d12_fake_backend_memory_call *rec = NULL;

   if (memory_call_count < D3D12_FAKE_BACKEND_MEMORY_CALLS) {
      rec = &memory_calls[memory_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
      rec->seq = call_seq;
   }
   call_seq++;
   memory_call_count++;
   d3d12_fake_record(name);
   return rec;
}

static int
writable_contains(const void *memory)
{
   const char *p = (const char *)memory;
   const char *begin = (const char *)writable_slots;

   return memory != NULL && p >= begin &&
          p < begin + sizeof(writable_slots);
}

static struct d3d12_fake_writable_slot *
writable_alloc(uint64_t size, uint64_t *address)
{
   struct d3d12_fake_writable_slot *slot = NULL;
   int i;

   simple_mtx_lock(&writable_lock);
   for (i = 0; i < D3D12_FAKE_WRITABLE_SLOTS; i++) {
      if (!writable_slots[i].live) {
         slot = &writable_slots[i];
         break;
      }
   }
   if (slot == NULL || size > UINT64_MAX - writable_next_address) {
      simple_mtx_unlock(&writable_lock);
      return NULL;
   }
   slot->live = 1;
   slot->size = size;
   slot->address = writable_next_address;
   slot->bytes = NULL;
   writable_next_address += size;
   *address = slot->address;
   simple_mtx_unlock(&writable_lock);
   return slot;
}

static void *
writable_map_slot(struct d3d12_fake_writable_slot *slot)
{
   void *bytes;

   simple_mtx_lock(&writable_lock);
   if (slot->bytes == NULL && slot->size <= (uint64_t)SIZE_MAX) {
      slot->bytes = calloc(1, (size_t)slot->size);
      /* 按用例设的填充值填满：调用方没有清零时读到的是这个值，而不是全 0。 */
      if (slot->bytes != NULL && writable_map_fill != 0)
         memset(slot->bytes, writable_map_fill, (size_t)slot->size);
   }
   bytes = slot->bytes;
   simple_mtx_unlock(&writable_lock);
   return bytes;
}

static void
writable_release(struct d3d12_fake_writable_slot *slot)
{
   void *bytes;

   simple_mtx_lock(&writable_lock);
   bytes = slot->bytes;
   slot->bytes = NULL;
   slot->live = 0;
   slot->size = 0;
   simple_mtx_unlock(&writable_lock);
   free(bytes);
}

/* 没开可写映射时交回的只读地址，用途见 readonly_map_bytes。提交失败时写原因行、
 * 交回 NULL，映射据此返回 E_OUTOFMEMORY。 */
static void *
readonly_map_pointer(void)
{
   void *bytes;

   simple_mtx_lock(&readonly_map_lock);
   if (readonly_map_bytes == NULL) {
      void *reserved = VirtualAlloc(NULL, D3D12_FAKE_READONLY_RESERVE_BYTES,
                                    MEM_RESERVE, PAGE_NOACCESS);

      if (reserved == NULL) {
         fprintf(stderr,
                 "fake backend: VirtualAlloc reserve of the read-only map "
                 "sentinel failed: bytes=%u error=%lu\n",
                 D3D12_FAKE_READONLY_RESERVE_BYTES, GetLastError());
      } else if (VirtualAlloc(reserved, D3D12_FAKE_READONLY_MAP_BYTES,
                              MEM_COMMIT, PAGE_READONLY) == NULL) {
         fprintf(stderr,
                 "fake backend: VirtualAlloc commit of the read-only map "
                 "sentinel failed: bytes=%u error=%lu\n",
                 D3D12_FAKE_READONLY_MAP_BYTES, GetLastError());
         VirtualFree(reserved, 0, MEM_RELEASE);
      } else {
         readonly_map_bytes = reserved;
      }
   }
   bytes = readonly_map_bytes;
   simple_mtx_unlock(&readonly_map_lock);
   return bytes;
}

/* 内存一节的假实现只记调用与交回哨兵，不访问 PanVK：PC 上没有本驱动的适配器，
 * 真的内存对象与缓冲无法创建。判据是调用次序与参数，交回的取值写进记录。
 * 可写映射打开时，导入交回槽位里的内存对象，映射交回按大小清零的内存。 */
static HRESULT
fake_memory_import(struct d3d12_device *dev, uint32_t h_allocation,
                   void *h_rt_resource, uint64_t size, uint64_t va_alignment,
                   uint32_t vk_memory_properties, bool runtime_residency,
                   void **out_memory, uint64_t *out_address,
                   bool *out_allocation_owned)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "memory:import");

   (void)dev;
   if (rec != NULL) {
      rec->h_allocation = h_allocation;
      rec->h_rt_resource = h_rt_resource;
      rec->size = size;
      rec->alignment = va_alignment;
      rec->vk_memory_properties = vk_memory_properties;
      rec->runtime_residency = runtime_residency;
   }
   /* 注入的失败按真实导入的做法不写输出；分配管理权回假（BO 没有被 kmod
    * 接管），前端据此调核心层 pfnDeallocateCb。 */
   if (fail_memory_import_hr != S_OK) {
      if (out_memory != NULL)
         *out_memory = NULL;
      if (out_address != NULL)
         *out_address = 0;
      if (out_allocation_owned != NULL)
         *out_allocation_owned = false;
      return fail_memory_import_hr;
   }
   if (writable_map_on) {
      uint64_t address = 0;
      struct d3d12_fake_writable_slot *slot = writable_alloc(size, &address);

      if (slot == NULL) {
         if (out_memory != NULL)
            *out_memory = NULL;
         if (out_address != NULL)
            *out_address = 0;
         if (out_allocation_owned != NULL)
            *out_allocation_owned = false;
         return E_OUTOFMEMORY;
      }
      if (out_memory != NULL) {
         *out_memory = slot;
         if (rec != NULL)
            rec->handle = slot;
      }
      if (out_address != NULL) {
         *out_address = address;
         if (rec != NULL)
            rec->address = address;
      }
      if (out_allocation_owned != NULL) {
         *out_allocation_owned = import_owned;
         if (rec != NULL)
            rec->allocation_owned = import_owned;
      }
      return S_OK;
   }
   if (out_memory != NULL) {
      *out_memory = &fake_memory_object;
      if (rec != NULL)
         rec->handle = *out_memory;
   }
   if (out_address != NULL) {
      *out_address = D3D12_FAKE_BACKEND_MEMORY_ADDRESS;
      if (rec != NULL)
         rec->address = *out_address;
   }
   if (out_allocation_owned != NULL) {
      *out_allocation_owned = import_owned;
      if (rec != NULL)
         rec->allocation_owned = import_owned;
   }
   return S_OK;
}

/* 按给定地址导入：与导入相同，只是把交回的 GPU 地址换成调用方给的地址（真的
 * PanVK 按这个地址取址并映射）。记录里 address 是收到的地址。可写映射打开时
 * 照导入分配一个槽位，交回的地址仍是给定的那一个。 */
static HRESULT
fake_memory_import_at(struct d3d12_device *dev, uint32_t h_allocation,
                      void *h_rt_resource, uint64_t size, uint64_t address,
                      uint64_t va_alignment, uint32_t vk_memory_properties,
                      bool runtime_residency, void **out_memory,
                      uint64_t *out_address, bool *out_allocation_owned)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "memory:import_at");

   (void)dev;
   if (rec != NULL) {
      rec->h_allocation = h_allocation;
      rec->h_rt_resource = h_rt_resource;
      rec->size = size;
      rec->alignment = va_alignment;
      rec->vk_memory_properties = vk_memory_properties;
      rec->runtime_residency = runtime_residency;
      rec->address = address;
   }
   /* 注入的失败按真实导入的做法不写输出；分配管理权回假（BO 没有被 kmod
    * 接管），前端据此调核心层 pfnDeallocateCb。 */
   if (fail_memory_import_at_hr != S_OK) {
      if (out_memory != NULL)
         *out_memory = NULL;
      if (out_address != NULL)
         *out_address = 0;
      if (out_allocation_owned != NULL)
         *out_allocation_owned = false;
      return fail_memory_import_at_hr;
   }
   if (writable_map_on) {
      uint64_t slot_address = 0;
      struct d3d12_fake_writable_slot *slot = writable_alloc(size, &slot_address);

      if (slot == NULL) {
         if (out_memory != NULL)
            *out_memory = NULL;
         if (out_address != NULL)
            *out_address = 0;
         if (out_allocation_owned != NULL)
            *out_allocation_owned = false;
         return E_OUTOFMEMORY;
      }
      if (out_memory != NULL) {
         *out_memory = slot;
         if (rec != NULL)
            rec->handle = slot;
      }
   } else if (out_memory != NULL) {
      *out_memory = &fake_memory_object;
      if (rec != NULL)
         rec->handle = *out_memory;
   }
   if (out_address != NULL)
      *out_address = address;
   if (out_allocation_owned != NULL) {
      *out_allocation_owned = import_owned;
      if (rec != NULL)
         rec->allocation_owned = import_owned;
   }
   return S_OK;
}

/* 两个地址堆的统计：首窗取开发板实测的 [0x102000000, 0x200000000)，已用量取用例
 * 设定的值（缺省 0）。数据窗口径关闭时 data_window_size 为 0，前端按首窗口径处理，
 * 读数与加这一项之前相同；打开时报 4 GiB 数据窗、单设备 4 个。本项只是读，不记
 * 步骤。 */
static bool
fake_address_stats(struct d3d12_device *dev, bool with_largest_free,
                   struct d3d12_address_stats *out)
{
   (void)dev;
   if (out == NULL)
      return false;
   memset(out, 0, sizeof(*out));
   out->as_start = D3D12_FAKE_BACKEND_ADDRESS_HEAP_START;
   out->as_size = D3D12_FAKE_BACKEND_ADDRESS_HEAP_SIZE;
   out->as_used = stats_as_used;
   out->as_peak = stats_as_used;
   if (with_largest_free && stats_as_used <= out->as_size)
      out->as_largest_free = out->as_size - stats_as_used;
   out->data_window_max = D3D12_FAKE_BACKEND_DATA_WINDOW_MAX;
   if (data_windows_on) {
      const uint64_t windows =
         (stats_data_used + D3D12_FAKE_BACKEND_DATA_WINDOW_SIZE - 1) /
         D3D12_FAKE_BACKEND_DATA_WINDOW_SIZE;

      out->data_window_size = D3D12_FAKE_BACKEND_DATA_WINDOW_SIZE;
      out->data_windows = (uint32_t)windows;
      out->data_size = windows * D3D12_FAKE_BACKEND_DATA_WINDOW_SIZE;
      out->data_used = stats_data_used;
      out->data_peak = stats_data_used;
      if (with_largest_free)
         out->data_largest_free = out->data_size - stats_data_used;
   }
   return true;
}

/* 导入（memory_import_ex）：缺省口径按旧的两项做（自选地址走 fake_memory_import，
 * 给定地址走 fake_memory_import_at，记录名、地址与两个失败注入都与旧项相同），
 * 记录里另记 via_ex、app_data 与收到的 address。数据窗口径打开时应用堆的自选导入
 * 把交回的地址换成假数据窗里的地址。out_info 写地址来源；失败时写原因与统计。 */
static HRESULT
fake_memory_import_ex(struct d3d12_device *dev, uint32_t h_allocation,
                      void *h_rt_resource, uint64_t size, uint64_t address,
                      uint64_t va_alignment, uint32_t vk_memory_properties,
                      bool runtime_residency, void **out_memory,
                      uint64_t *out_address, bool *out_allocation_owned,
                      bool app_data, struct d3d12_memory_import_info *out_info)
{
   const int index = memory_call_count;
   struct d3d12_fake_backend_memory_call *rec = NULL;
   const bool to_data = address == 0 && app_data && data_windows_on;
   HRESULT hr;

   if (out_info != NULL)
      memset(out_info, 0, sizeof(*out_info));

   if (fail_import_ex_hr != S_OK) {
      rec = fake_memory_record(address != 0 ? "memory:import_at"
                                            : "memory:import");
      if (rec != NULL) {
         rec->h_allocation = h_allocation;
         rec->h_rt_resource = h_rt_resource;
         rec->size = size;
         rec->alignment = va_alignment;
         rec->vk_memory_properties = vk_memory_properties;
         rec->runtime_residency = runtime_residency;
         rec->address = address;
      }
      if (out_memory != NULL)
         *out_memory = NULL;
      if (out_address != NULL)
         *out_address = 0;
      if (out_allocation_owned != NULL)
         *out_allocation_owned = false;
      hr = fail_import_ex_hr;
      if (out_info != NULL) {
         out_info->fail = fail_import_ex_fail;
         out_info->heap = fail_import_ex_heap;
         out_info->va_size = size;
         if (fail_import_ex_have_stats)
            out_info->stats = fail_import_ex_stats;
         else
            fake_address_stats(dev, true, &out_info->stats);
      }
   } else if (address != 0) {
      hr = fake_memory_import_at(dev, h_allocation, h_rt_resource, size,
                                 address, va_alignment, vk_memory_properties,
                                 runtime_residency, out_memory, out_address,
                                 out_allocation_owned);
   } else {
      hr = fake_memory_import(dev, h_allocation, h_rt_resource, size,
                              va_alignment, vk_memory_properties,
                              runtime_residency, out_memory, out_address,
                              out_allocation_owned);
   }

   if (index < D3D12_FAKE_BACKEND_MEMORY_CALLS && index < memory_call_count)
      rec = &memory_calls[index];
   if (rec != NULL) {
      rec->via_ex = true;
      rec->app_data = app_data;
      rec->requested_address = address;
   }
   if (fail_import_ex_hr != S_OK)
      return hr;

   if (SUCCEEDED(hr) && to_data && out_address != NULL) {
      const uint64_t align = va_alignment != 0 ? va_alignment : 65536;
      uint64_t va = data_next >= size ? data_next - size : 0;

      va &= ~(align - 1);
      if (va < D3D12_FAKE_BACKEND_DATA_WINDOW_START) {
         /* 假数据窗用尽：退回首窗的那个地址（与改前相同），来源写 FIRST */
         if (out_info != NULL)
            out_info->heap = D3D12_MEMORY_VA_HEAP_FIRST;
      } else {
         data_next = va;
         *out_address = va;
         if (rec != NULL)
            rec->address = va;
         if (writable_map_on && out_memory != NULL && *out_memory != NULL)
            ((struct d3d12_fake_writable_slot *)*out_memory)->address = va;
         if (out_info != NULL)
            out_info->heap = D3D12_MEMORY_VA_HEAP_DATA;
      }
   } else if (SUCCEEDED(hr) && out_info != NULL) {
      out_info->heap = D3D12_MEMORY_VA_HEAP_FIRST;
   }

   if (out_info != NULL) {
      out_info->va_size = size;
      out_info->bo_size = size;
      if (FAILED(hr)) {
         /* 旧项的失败注入：给定地址按 VA_AT，自选按 VA_HEAP；统计取当前读数 */
         out_info->fail = address != 0 ? D3D12_MEMORY_IMPORT_FAIL_VA_AT
                                       : D3D12_MEMORY_IMPORT_FAIL_VA_HEAP;
         out_info->heap = to_data ? D3D12_MEMORY_VA_HEAP_DATA
                                  : D3D12_MEMORY_VA_HEAP_FIRST;
         fake_address_stats(dev, true, &out_info->stats);
      }
   }
   return hr;
}

static void
fake_memory_free(struct d3d12_device *dev, void *memory)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "memory:free");

   (void)dev;
   if (rec != NULL) {
      rec->memory = memory;
      rec->handle = memory;
   }
   if (writable_contains(memory))
      writable_release((struct d3d12_fake_writable_slot *)memory);
}

static HRESULT
fake_memory_map(struct d3d12_device *dev, void *memory, void **out_ptr)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "memory:map");

   (void)dev;
   if (rec != NULL)
      rec->memory = memory;
   if (fail_memory_map_hr != S_OK) {
      if (out_ptr != NULL)
         *out_ptr = NULL;
      return fail_memory_map_hr;
   }
   if (writable_contains(memory)) {
      void *ptr = writable_map_slot((struct d3d12_fake_writable_slot *)memory);

      if (out_ptr != NULL)
         *out_ptr = ptr;
      if (rec != NULL)
         rec->handle = ptr;
      if (ptr == NULL)
         return E_OUTOFMEMORY;
      return S_OK;
   }
   void *ptr = readonly_map_pointer();

   if (out_ptr != NULL)
      *out_ptr = ptr;
   if (rec != NULL)
      rec->handle = ptr;
   if (ptr == NULL)
      return E_OUTOFMEMORY;
   return S_OK;
}

static HRESULT
fake_memory_unmap(struct d3d12_device *dev, void *memory)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "memory:unmap");

   (void)dev;
   if (rec != NULL) {
      rec->memory = memory;
      rec->handle = memory;
   }
   return S_OK;
}

/* 分配日志属主一项：不改内存调用记录与步骤表，单独记进 owner_calls。序号与内存
 * 调用共用，用例按它核对属主在 memory:free 之前。 */
static void
fake_memory_set_log_owner(struct d3d12_device *dev, void *memory, uint64_t owner)
{
   (void)dev;

   if (owner_call_count < D3D12_FAKE_BACKEND_OWNER_CALLS) {
      struct d3d12_fake_backend_owner_call *rec =
         &owner_calls[owner_call_count];

      memset(rec, 0, sizeof(*rec));
      rec->memory = memory;
      rec->owner = owner;
      rec->seq = call_seq;
   }
   call_seq++;
   owner_call_count++;
}

/* 打开：与导入交回同一个内存对象与地址（PC 上没有 PanVK，判据是调用次序与参数）。
 * 不交回分配管理权（这一项没有那个输出）：打开的分配始终不归本进程。 */
static HRESULT
fake_memory_open(struct d3d12_device *dev, uint32_t h_allocation, uint64_t size,
                 uint64_t va_alignment, uint32_t vk_memory_properties,
                 bool no_mmap, void **out_memory, uint64_t *out_address)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "memory:open");

   (void)dev;
   if (rec != NULL) {
      rec->h_allocation = h_allocation;
      rec->size = size;
      rec->alignment = va_alignment;
      rec->vk_memory_properties = vk_memory_properties;
      rec->no_mmap = no_mmap;
   }
   if (fail_memory_open_hr != S_OK) {
      if (out_memory != NULL)
         *out_memory = NULL;
      if (out_address != NULL)
         *out_address = 0;
      return fail_memory_open_hr;
   }
   if (out_memory != NULL) {
      *out_memory = &fake_memory_object;
      if (rec != NULL)
         rec->handle = *out_memory;
   }
   if (out_address != NULL) {
      *out_address = D3D12_FAKE_BACKEND_MEMORY_ADDRESS;
      if (rec != NULL)
         rec->address = *out_address;
   }
   return S_OK;
}

static HRESULT
fake_buffer_create(struct d3d12_device *dev, void *memory, uint64_t offset,
                   uint64_t size, void **out_buffer, uint64_t *out_address)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "buffer:create");

   (void)dev;
   if (rec != NULL) {
      rec->memory = memory;
      rec->offset = offset;
      rec->size = size;
   }
   /* 注入的失败按真实建缓冲的做法不写输出。 */
   if (fail_buffer_create_hr != S_OK) {
      if (out_buffer != NULL)
         *out_buffer = NULL;
      if (out_address != NULL)
         *out_address = 0;
      return fail_buffer_create_hr;
   }
   if (out_buffer != NULL) {
      *out_buffer = &fake_buffer_object;
      if (rec != NULL)
         rec->handle = *out_buffer;
   }
   if (out_address != NULL) {
      *out_address = D3D12_FAKE_BACKEND_MEMORY_ADDRESS + offset;
      if (rec != NULL)
         rec->address = *out_address;
   }
   return S_OK;
}

static void
fake_buffer_destroy(struct d3d12_device *dev, void *buffer)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "buffer:destroy");

   (void)dev;
   if (rec != NULL)
      rec->handle = buffer;
}

/* 让出与收回只记调用。假的 PanVK 一侧只有一个内存对象哨兵，分不清两个堆，因此
 * 让出一律回"这次刚让出"；重复让出的回滚不在单测里模拟（真实现由 kmod 的
 * ALREADY 区分）。 */
static HRESULT
fake_memory_offer(struct d3d12_device *dev, void *memory,
                  bool *out_newly_offered)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "memory:offer");

   (void)dev;
   if (rec != NULL) {
      rec->memory = memory;
      rec->newly_offered = true;
   }
   if (out_newly_offered != NULL)
      *out_newly_offered = true;
   return S_OK;
}

static HRESULT
fake_memory_reclaim(struct d3d12_device *dev, void *memory)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "memory:reclaim");
   int call = memory_reclaim_calls++;

   (void)dev;
   if (rec != NULL) {
      rec->memory = memory;
      rec->handle = memory;
   }
   return call == fail_memory_reclaim_at ? E_FAIL : S_OK;
}

/* 取内核设备：只回 dev->kmod_device。假后端的物理设备是一个占位字节（建物理设备
 * 那一步把 dev->kmod_device 置空），真访问器 d3d12_panvk_kmod_device 会按 PanVK 的
 * 结构读它的 kmod 一项，这里不能那样读。 */
static struct pan_kmod_dev *
fake_kmod_device_get(struct d3d12_device *dev)
{
   return dev != NULL ? dev->kmod_device : NULL;
}

static const struct d3d12_device_backend fake_backend = {
   .kmod_device_create = fake_kmod_device_create,
   .kmod_device_destroy = fake_kmod_device_destroy,
   .instance_create = fake_instance_create,
   .instance_destroy = fake_instance_destroy,
   .physical_device_create = fake_physical_device_create,
   .physical_device_destroy = fake_physical_device_destroy,
   .logical_device_create = fake_logical_device_create,
   .logical_device_destroy = fake_logical_device_destroy,
   .zero_vertex_buffer_create = fake_zero_vertex_buffer_create,
   .address_reserve = fake_address_reserve,
   .address_range = fake_address_range,
   .gpu_info = fake_gpu_info,
   .memory_import = fake_memory_import,
   .memory_import_at = fake_memory_import_at,
   .memory_free = fake_memory_free,
   .memory_map = fake_memory_map,
   .memory_unmap = fake_memory_unmap,
   .buffer_create = fake_buffer_create,
   .buffer_destroy = fake_buffer_destroy,
   .memory_offer = fake_memory_offer,
   .memory_reclaim = fake_memory_reclaim,
   .memory_open = fake_memory_open,
   .memory_set_log_owner = fake_memory_set_log_owner,
   .binding_layouts_create = fake_binding_layouts_create,
   .binding_layouts_destroy = fake_binding_layouts_destroy,
   .queue_create = d3d12_fake_queue_create,
   .queue_destroy = d3d12_fake_queue_destroy,
   .queue_submit = d3d12_fake_queue_submit,
   .queue_submit_markers = d3d12_fake_queue_submit_markers,
   .timestamp_info = d3d12_fake_timestamp_info,
   .device_lost = d3d12_fake_device_lost,
   .heap_set_create = d3d12_fake_heap_set_create,
   .heap_set_destroy = d3d12_fake_heap_set_destroy,
   .query_pool_create = d3d12_fake_query_pool_create,
   .query_pool_destroy = d3d12_fake_query_pool_destroy,
   .query_pool_reset = d3d12_fake_query_pool_reset,
   .image_query = d3d12_fake_image_query,
   .image_explicit_usable = d3d12_fake_image_explicit_usable,
   .image_create = d3d12_fake_image_create,
   .image_destroy = d3d12_fake_image_destroy,
   .image_subresource = d3d12_fake_image_subresource,
   .format_features = d3d12_fake_format_features,
   .gfx_caps = d3d12_fake_gfx_caps,
   .shader_caps = d3d12_fake_shader_caps,
   .adapter_hw = d3d12_fake_adapter_hw,
   .image_view_create = d3d12_fake_image_view_create,
   .image_view_destroy = d3d12_fake_image_view_destroy,
   .queue_point_done = d3d12_fake_queue_point_done,
   .queue_gpu_wait_queue = d3d12_fake_queue_gpu_wait_queue,
   .video = &d3d12_fake_video_backend,
   .cmd = &d3d12_fake_cmd_backend,
   .shader = &d3d12_fake_shader_backend,
   .rt = &d3d12_fake_raytrace_backend,
   .sparse = &d3d12_fake_sparse_backend,
   .present = &d3d12_fake_present_backend,
   /* 前端库只经表调用的五项里留在主表的三项：取内核设备只回 dev->kmod_device，
    * 取四套布局与顶点输入翻译直接装真函数（与改前前端直调的是同一个）。 */
   .kmod_device_get = fake_kmod_device_get,
   .binding_layouts_get = d3d12_panvk_layouts_get,
   .vertex_input_translate = d3d12_vertex_input_translate,
   /* 主表末尾两项（memory/gpu-va/）：缺省口径与旧的两项读数相同，数据窗口径由用例
    * 显式打开（d3d12_fake_backend_set_data_windows）。 */
   .memory_import_ex = fake_memory_import_ex,
   .address_stats = fake_address_stats,
};

void
d3d12_fake_backend_clear_steps(void)
{
   step_count = 0;
   d3d12_fake_cmd_clear_calls();
}

void
d3d12_fake_backend_reset(void)
{
   step_count = 0;
   reserve_count = 0;
   memory_call_count = 0;
   owner_call_count = 0;
   call_seq = 0;
   fail_step = -1;
   fail_hr = S_OK;
   zero_vb_address = 0;
   fail_memory_import_hr = S_OK;
   fail_memory_import_at_hr = S_OK;
   data_windows_on = false;
   data_next =
      D3D12_FAKE_BACKEND_DATA_WINDOW_START + D3D12_FAKE_BACKEND_DATA_WINDOW_SIZE;
   stats_as_used = 0;
   stats_data_used = 0;
   fail_import_ex_hr = S_OK;
   fail_import_ex_fail = 0;
   fail_import_ex_heap = 0;
   fail_import_ex_have_stats = false;
   memset(&fail_import_ex_stats, 0, sizeof(fail_import_ex_stats));
   fail_memory_map_hr = S_OK;
   fail_memory_open_hr = S_OK;
   import_owned = true;
   writable_map_on = 0;
   writable_map_fill = 0;
   fail_buffer_create_hr = S_OK;
   fail_memory_reclaim_at = -1;
   memory_reclaim_calls = 0;
   fail_zero_vertex_buffer_create_hr = S_OK;
   /* step_built 不清：用例常在建立与销毁之间调本函数清记录，清掉它会让销毁那五条
    * 逆操作不再减未释放计数。五步运行完之后标志自然回到假。 */

   /* 视频、稀疏、光追、着色器、图像、队列与呈现、命令七族的状态在各自的文件
    * 里，由各族的 reset 清。 */
   d3d12_fake_video_reset();
   d3d12_fake_sparse_reset();
   d3d12_fake_raytrace_reset();
   d3d12_fake_shader_reset();
   d3d12_fake_image_reset();
   d3d12_fake_queue_reset();
   d3d12_fake_cmd_reset();
}

void
d3d12_fake_backend_install(void)
{
   d3d12_fake_backend_reset();
   d3d12_device_set_backend_for_test(&fake_backend);
}

void
d3d12_fake_backend_fail_step(int step, long hr)
{
   fail_step = step >= 0 && step < D3D12_FAKE_STEP_COUNT ? step : -1;
   fail_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_memory_import(long hr)
{
   fail_memory_import_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_memory_import_at(long hr)
{
   fail_memory_import_at_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_set_data_windows(bool on)
{
   data_windows_on = on;
   data_next =
      D3D12_FAKE_BACKEND_DATA_WINDOW_START + D3D12_FAKE_BACKEND_DATA_WINDOW_SIZE;
}

void
d3d12_fake_backend_set_address_used(uint64_t as_used, uint64_t data_used)
{
   stats_as_used = as_used;
   stats_data_used = data_used;
}

void
d3d12_fake_backend_inject_import_ex_failure(long hr, uint32_t fail,
                                            uint32_t heap,
                                            const struct d3d12_address_stats *stats)
{
   fail_import_ex_hr = (HRESULT)hr;
   fail_import_ex_fail = fail;
   fail_import_ex_heap = heap;
   fail_import_ex_have_stats = stats != NULL;
   if (stats != NULL)
      fail_import_ex_stats = *stats;
   else
      memset(&fail_import_ex_stats, 0, sizeof(fail_import_ex_stats));
}

void
d3d12_fake_backend_fail_memory_map(long hr)
{
   fail_memory_map_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_memory_open(long hr)
{
   fail_memory_open_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_set_import_owned(bool owned)
{
   import_owned = owned;
}

void
d3d12_fake_backend_set_writable_mapping(int on)
{
   writable_map_on = on ? 1 : 0;
}

void
d3d12_fake_backend_set_map_fill(unsigned char byte)
{
   writable_map_fill = byte;
}

void
d3d12_fake_backend_fail_memory_reclaim_at(int call_index)
{
   fail_memory_reclaim_at = call_index;
   memory_reclaim_calls = 0;
}

void
d3d12_fake_backend_fail_buffer_create(long hr)
{
   fail_buffer_create_hr = (HRESULT)hr;
}

int
d3d12_fake_backend_step_count(void)
{
   return step_count;
}

const char *
d3d12_fake_backend_step(int i)
{
   if (i < 0 || i >= step_count || i >= D3D12_FAKE_BACKEND_STEPS)
      return NULL;
   return steps[i];
}

int
d3d12_fake_backend_reserve_count(void)
{
   return reserve_count;
}

void
d3d12_fake_backend_reserve(int i, uint64_t *address, uint64_t *size)
{
   if (i < 0 || i >= reserve_count || i >= D3D12_FAKE_BACKEND_RESERVES)
      return;
   if (address)
      *address = reserve_address[i];
   if (size)
      *size = reserve_size[i];
}

int
d3d12_fake_backend_memory_call_count(void)
{
   return memory_call_count;
}

const struct d3d12_fake_backend_memory_call *
d3d12_fake_backend_memory_call(int i)
{
   if (i < 0 || i >= memory_call_count ||
       i >= D3D12_FAKE_BACKEND_MEMORY_CALLS)
      return NULL;
   return &memory_calls[i];
}

int
d3d12_fake_backend_owner_call_count(void)
{
   return owner_call_count;
}

const struct d3d12_fake_backend_owner_call *
d3d12_fake_backend_owner_call(int i)
{
   if (i < 0 || i >= owner_call_count || i >= D3D12_FAKE_BACKEND_OWNER_CALLS)
      return NULL;
   return &owner_calls[i];
}

const struct d3d12_device_backend *
d3d12_fake_backend_table(void)
{
   return &fake_backend;
}

void *
d3d12_fake_backend_zero_vertex_buffer(void)
{
   return &fake_zero_vertex_buffer;
}

uint64_t
d3d12_fake_backend_zero_vertex_buffer_address(void)
{
   return zero_vb_address;
}

void
d3d12_fake_backend_fail_zero_vertex_buffer_create(long hr)
{
   fail_zero_vertex_buffer_create_hr = (HRESULT)hr;
}

