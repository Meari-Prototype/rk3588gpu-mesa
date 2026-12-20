/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 缓冲视图的单测（meson test，套件 d3d12，名称 D12-BIND-BVIEW (views)）。
 *
 * 前半在 -DD3D12_BVIEW_UNPACK -DPAN_ARCH=10、12、13 下各编一份，用该架构的
 * genxml 解包，与 d3d12_vX_views_test.c 相同。后半建假设备，经三个视图入口
 * 写入 CPU 侧堆与着色器可见堆。
 *
 * 视图的参数按头文件取值输入。维度取 0～7，格式取 UNKNOWN、R32_TYPELESS、
 * R32_FLOAT 与 BC1_UNORM，Flags 取 0、1、2，分量映射取 0x1688 与 0。类型化
 * 另取元素字节数 4、8、12、16，FirstElement 取 0、1、3、15、16、17。计数器
 * 偏移取 0、4096、4095 与越过资源的 65536。加速结构维度的 Location 取 0、
 * 0x100000100 与 0x1001 三个例子。0x102000000 是假
 * 运行时的地址起点，也是开发板实测的地址堆起点。核心层回调版本 0x0062 与
 * GPU 号 0xa8670005 由假后端在建设备时交回。
 */
// 文档：D12-BIND-BVIEW

#ifdef D3D12_BVIEW_UNPACK

#include "pan_format.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define UNPACK_CHECK(cond)                                                     \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL v%d unpack %d: %s\n", PAN_ARCH, __LINE__,       \
                 #cond);                                                       \
         fails++;                                                              \
      }                                                                        \
   } while (0)

#if PAN_ARCH == 10
#define d3d12_bview_this_arch(name) d3d12_bview_##name##_v10
#elif PAN_ARCH == 12
#define d3d12_bview_this_arch(name) d3d12_bview_##name##_v12
#elif PAN_ARCH == 13
#define d3d12_bview_this_arch(name) d3d12_bview_##name##_v13
#else
#error "buffer view unpack is built for architectures 10, 12 and 13"
#endif

int
d3d12_bview_this_arch(check_buffer)(const void *raw, uint64_t address,
                                   uint32_t size)
{
   int fails = 0;

   if (raw == NULL) {
      fprintf(stderr, "FAIL v%d unpack: null descriptor\n", PAN_ARCH);
      return 1;
   }
   pan_unpack((const struct mali_buffer_packed *)raw, BUFFER, desc);
   UNPACK_CHECK(desc.type == MALI_DESCRIPTOR_TYPE_BUFFER);
   UNPACK_CHECK(desc.buffer_type == MALI_BUFFER_TYPE_SIMPLE);
   UNPACK_CHECK(desc.address == address);
   UNPACK_CHECK(desc.size == size);
#if PAN_ARCH >= 12
   UNPACK_CHECK(desc.size_hi == 0);
#endif
   UNPACK_CHECK(desc.stride == 0);
   UNPACK_CHECK(desc.conversion.memory_format == 0);
   UNPACK_CHECK(desc.conversion.raw == false);
   return fails;
}

int
d3d12_bview_this_arch(check_null)(const void *raw)
{
   int fails = 0;
   uint8_t zeros[32];

   if (raw == NULL) {
      fprintf(stderr, "FAIL v%d unpack: null descriptor\n", PAN_ARCH);
      return 1;
   }
   memset(zeros, 0, sizeof(zeros));
   UNPACK_CHECK(memcmp(raw, zeros, sizeof(zeros)) == 0);
   pan_unpack((const struct mali_null_descriptor_packed *)raw, NULL_DESCRIPTOR,
              nul);
   UNPACK_CHECK(nul.type == MALI_DESCRIPTOR_TYPE_NULL);
   return fails;
}

/* 类型化缓冲是种类为 Structure 的 Buffer。字节数不超过 32 位，因此 v12、v13
 * 的 Size hi 为 0。格式号为 0 表示没有这项，这里视为失败。 */
int
d3d12_bview_this_arch(check_texel)(const void *raw, uint64_t address,
                                  uint32_t size, uint32_t stride)
{
   int fails = 0;

   if (raw == NULL) {
      fprintf(stderr, "FAIL v%d unpack: null descriptor\n", PAN_ARCH);
      return 1;
   }
   pan_unpack((const struct mali_buffer_packed *)raw, BUFFER, desc);
   UNPACK_CHECK(desc.type == MALI_DESCRIPTOR_TYPE_BUFFER);
   UNPACK_CHECK(desc.buffer_type == MALI_BUFFER_TYPE_STRUCTURE);
   UNPACK_CHECK(desc.address == address);
   UNPACK_CHECK(desc.size == size);
#if PAN_ARCH >= 12
   UNPACK_CHECK(desc.size_hi == 0);
#endif
   UNPACK_CHECK(desc.stride == stride);
   UNPACK_CHECK(desc.stride != 0);
   UNPACK_CHECK(desc.conversion.memory_format != 0);
   UNPACK_CHECK(desc.conversion.raw == false);
   return fails;
}

#else /* !D3D12_BVIEW_UNPACK */

#include "d3d12_arch.h"
#include "d3d12_bind_layout.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_descriptor_heap.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_format.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                    \
         fails++;                                                              \
      }                                                                        \
   } while (0)

int d3d12_bview_check_buffer_v10(const void *raw, uint64_t address,
                                 uint32_t size);
int d3d12_bview_check_buffer_v12(const void *raw, uint64_t address,
                                 uint32_t size);
int d3d12_bview_check_buffer_v13(const void *raw, uint64_t address,
                                 uint32_t size);
int d3d12_bview_check_null_v10(const void *raw);
int d3d12_bview_check_null_v12(const void *raw);
int d3d12_bview_check_null_v13(const void *raw);
int d3d12_bview_check_texel_v10(const void *raw, uint64_t address,
                               uint32_t size, uint32_t stride);
int d3d12_bview_check_texel_v12(const void *raw, uint64_t address,
                               uint32_t size, uint32_t stride);
int d3d12_bview_check_texel_v13(const void *raw, uint64_t address,
                               uint32_t size, uint32_t stride);

static char sink_buf[256 * 1024];
static size_t sink_len;
static SRWLOCK sink_lock = SRWLOCK_INIT;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   AcquireSRWLockExclusive(&sink_lock);
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
   ReleaseSRWLockExclusive(&sink_lock);
}

static void
sink_reset(void)
{
   AcquireSRWLockExclusive(&sink_lock);
   sink_len = 0;
   sink_buf[0] = '\0';
   ReleaseSRWLockExclusive(&sink_lock);
   d3d12_log_reset_for_test();
}

static void
sink_clear(void)
{
   AcquireSRWLockExclusive(&sink_lock);
   sink_len = 0;
   sink_buf[0] = '\0';
   ReleaseSRWLockExclusive(&sink_lock);
}

static int
sink_contains(const char *sub)
{
   int found;

   AcquireSRWLockExclusive(&sink_lock);
   found = strstr(sink_buf, sub) != NULL;
   ReleaseSRWLockExclusive(&sink_lock);
   return found;
}

static int
sink_count(const char *sub)
{
   const char *p;
   int n = 0;

   AcquireSRWLockExclusive(&sink_lock);
   p = sink_buf;
   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += strlen(sub);
   }
   ReleaseSRWLockExclusive(&sink_lock);
   return n;
}

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static UINT device_allocations;
static UINT buffer_allocations;
static void *heap_mem;
static void *resource_mem;
static unsigned char *cpu_mem;
static unsigned char *gpu_mem;
static void *texture_heaps[5];
static void *texture_resources[5];

/* 开发板实测的地址堆起点。可写映射关闭时，假后端的每次导入都交回这个地址。 */
#define TEST_GPU_ADDRESS 0x102000000ull
#define TEST_RT_RESOURCE 0x40000741u
#define BUFFER_WIDTH 65536u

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

   d3d12_fake_rt_init(&rt);
   d3d12_fake_backend_install();
   memset(&dev_mem, 0, sizeof(dev_mem));
   memset(&hAdapter, 0, sizeof(hAdapter));
   hAdapter.pDrvPrivate = (void *)0x55667788;
   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = &rt;
   /* 开发板实测的 Interface 与 Version。核心层回调是 0062 版。 */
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
}

static void
setup_table(void)
{
   struct d3d12_ddi_tables tables;

   memset(&core_table, 0, sizeof(core_table));
   memset(&tables, 0, sizeof(tables));
   tables.device_core = &core_table;
   d3d12_ddi_area_memory(&tables);
   d3d12_ddi_area_descriptors(&tables);
}

static UINT
live_allocations(void)
{
   struct d3d12_device_live_counts live;

   d3d12_device_live_objects(&dev_mem, &live);
   return live.allocations;
}

static void
prepare(void)
{
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_backend_set_writable_mapping(0);
   sink_reset();
}

static D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001
make_desc(unsigned type, unsigned count, unsigned flags)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc;

   memset(&desc, 0, sizeof(desc));
   desc.Type = (D3D12DDI_DESCRIPTOR_HEAP_TYPE)type;
   desc.NumDescriptors = count;
   desc.Flags = (D3D12DDI_DESCRIPTOR_HEAP_FLAGS)flags;
   desc.NodeMask = 1;
   return desc;
}

static HRESULT
create_heap(const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc,
            unsigned char **out_mem)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   SIZE_T bytes;
   HRESULT hr;

   *out_mem = NULL;
   if (desc != NULL &&
       (desc->Flags & D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) != 0)
      d3d12_fake_backend_set_writable_mapping(1);
   bytes = core_table.pfnCalcPrivateDescriptorHeapSize(make_device(), desc);
   if (bytes == 0)
      return E_FAIL;
   *out_mem = (unsigned char *)calloc(1, bytes);
   if (*out_mem == NULL)
      return E_OUTOFMEMORY;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = *out_mem;
   hr = core_table.pfnCreateDescriptorHeap(make_device(), desc, hHeap);
   if (FAILED(hr)) {
      free(*out_mem);
      *out_mem = NULL;
   }
   return hr;
}

static void
destroy_heap(unsigned char *mem)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;

   if (mem == NULL)
      return;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = mem;
   core_table.pfnDestroyDescriptorHeap(make_device(), hHeap);
   free(mem);
}

static int
create_buffer(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_CLEAR_VALUES clear_values;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;
   SIZE_T heap_bytes = d3d12_heap_private_size();
   SIZE_T resource_bytes = d3d12_resource_private_size();
   HRESULT hr;

   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = BUFFER_WIDTH;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;
   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = D3D12DDI_RT_BUFFER;
   resource_desc.Width = BUFFER_WIDTH;
   resource_desc.Height = 1;
   resource_desc.DepthOrArraySize = 1;
   resource_desc.MipLevels = 1;
   resource_desc.Format = DXGI_FORMAT_UNKNOWN;
   resource_desc.SampleDesc.Count = 1;
   resource_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   resource_desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   resource_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   memset(&clear_values, 0, sizeof(clear_values));
   heap_mem = calloc(1, heap_bytes);
   resource_mem = calloc(1, resource_bytes);
   if (heap_mem == NULL || resource_mem == NULL)
      return 0;
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = resource_mem;
   /* 可写映射保持关闭，地址固定为开发板实测的起点。 */
   d3d12_fake_backend_set_writable_mapping(0);
   hr = core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc, &clear_values,
      session, hResource);
   return SUCCEEDED(hr);
}

static void
destroy_buffer(void)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   if (core_table.pfnDestroyHeapAndResource == NULL)
      return;
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hResource.pDrvPrivate = resource_mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
   free(heap_mem);
   free(resource_mem);
   heap_mem = NULL;
   resource_mem = NULL;
}

static D3D12DDI_HRESOURCE
resource_handle(void)
{
   D3D12DDI_HRESOURCE handle;

   memset(&handle, 0, sizeof(handle));
   handle.pDrvPrivate = resource_mem;
   return handle;
}

/* 一张纹理与它所在的堆。槽 0 是二维、12 层（两个立方）、4 级 mip、带渲染
 * 目标与无序访问标志；槽 1 是一维两层；槽 2 是三维；槽 3 是 R32_TYPELESS 配
 * 深度模板标志（R32_FLOAT 视图经 SRV 入口用）；槽 4 是 D32_FLOAT 的深度
 * 纹理。视图用例按资源类型、维度与格式取槽。 */
static int
create_texture_resource(unsigned slot, D3D12DDI_RESOURCE_TYPE type,
                        uint64_t width, uint64_t height, unsigned depth,
                        unsigned mips, DXGI_FORMAT format, unsigned flags,
                        D3D12DDI_HEAP_FLAGS heap_flags)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_CLEAR_VALUES clear_values;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;
   SIZE_T heap_bytes = d3d12_heap_private_size();
   SIZE_T resource_bytes = d3d12_resource_private_size();
   void *heap;
   void *resource;
   HRESULT hr;

   if (slot >= 5)
      return 0;
   heap = calloc(1, heap_bytes);
   resource = calloc(1, resource_bytes);
   if (heap == NULL || resource == NULL) {
      free(heap);
      free(resource);
      return 0;
   }
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = BUFFER_WIDTH;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = heap_flags;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;
   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = type;
   resource_desc.Width = width;
   resource_desc.Height = height;
   resource_desc.DepthOrArraySize = depth;
   resource_desc.MipLevels = mips;
   resource_desc.Format = format;
   resource_desc.SampleDesc.Count = 1;
   resource_desc.SampleDesc.Quality = 0;
   resource_desc.Layout = D3D12DDI_TL_UNDEFINED;
   resource_desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)flags;
   resource_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   memset(&clear_values, 0, sizeof(clear_values));
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = resource;
   d3d12_fake_backend_set_writable_mapping(0);
   hr = core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc, &clear_values,
      session, hResource);
   if (FAILED(hr)) {
      free(heap);
      free(resource);
      return 0;
   }
   texture_heaps[slot] = heap;
   texture_resources[slot] = resource;
   return 1;
}

static void
destroy_texture_resource(unsigned slot)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   if (slot >= 5 || texture_resources[slot] == NULL)
      return;
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = texture_heaps[slot];
   hResource.pDrvPrivate = texture_resources[slot];
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
   free(texture_heaps[slot]);
   free(texture_resources[slot]);
   texture_heaps[slot] = NULL;
   texture_resources[slot] = NULL;
}

static D3D12DDI_HRESOURCE
texture_handle(unsigned slot)
{
   D3D12DDI_HRESOURCE handle;

   memset(&handle, 0, sizeof(handle));
   handle.pDrvPrivate = texture_resources[slot];
   return handle;
}

static D3D12DDI_CPU_DESCRIPTOR_HANDLE
cpu_at(unsigned char *mem, uint32_t index)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE cpu;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&cpu, 0, sizeof(cpu));
   hHeap.pDrvPrivate = mem;
   cpu = core_table.pfnGetCPUDescriptorHandleForHeapStart(make_device(),
                                                           hHeap);
   cpu.ptr += (SIZE_T)index * 64u;
   return cpu;
}

static uint8_t *
record_at(unsigned char *mem, uint32_t index)
{
   return (uint8_t *)(uintptr_t)cpu_at(mem, index).ptr;
}

static int
open_heaps(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 cpu = make_desc(0, 8, 0);
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 gpu =
      make_desc(0, 8, D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE);

   prepare();
   cpu_mem = NULL;
   gpu_mem = NULL;
   if (FAILED(create_heap(&cpu, &cpu_mem)) ||
       FAILED(create_heap(&gpu, &gpu_mem))) {
      fprintf(stderr, "FAIL: cannot create descriptor heaps\n");
      fails++;
      destroy_heap(cpu_mem);
      destroy_heap(gpu_mem);
      cpu_mem = NULL;
      gpu_mem = NULL;
      return 0;
   }
   return 1;
}

static void
close_heaps(void)
{
   destroy_heap(cpu_mem);
   destroy_heap(gpu_mem);
   cpu_mem = NULL;
   gpu_mem = NULL;
   CHECK(live_allocations() == buffer_allocations);
}

static void
aux_of(uint8_t out[24], int with_count, uint32_t byte_count)
{
   uint32_t pair[2];

   memset(out, 0, 24);
   if (!with_count)
      return;
   pair[0] = 0;
   pair[1] = byte_count;
   memcpy(out, pair, sizeof(pair));
}

static unsigned
test_gcd(unsigned a, unsigned b)
{
   while (b != 0) {
      unsigned t = a % b;

      a = b;
      b = t;
   }
   return a;
}

static void
aux_typed(uint8_t out[24], uint32_t element_offset, uint32_t count,
          int with_counter, uint64_t counter_address)
{
   uint32_t pair[2];

   memset(out, 0, 24);
   pair[0] = element_offset;
   pair[1] = count;
   memcpy(out + D3D12_DXIL_BINDING_AUX_TYPED_OFFSET, pair, sizeof(pair));
   if (with_counter) {
      memcpy(out + D3D12_DXIL_BINDING_AUX_COUNTER_ADDRESS, &counter_address,
             sizeof(counter_address));
   }
}

static void
aux_with_counter(uint8_t out[24], uint32_t byte_count, uint64_t counter_address)
{
   uint32_t pair[2];

   memset(out, 0, 24);
   pair[0] = 0;
   pair[1] = byte_count;
   memcpy(out, pair, sizeof(pair));
   memcpy(out + D3D12_DXIL_BINDING_AUX_COUNTER_ADDRESS, &counter_address,
          sizeof(counter_address));
}

static void
check_gpu(unsigned char *mem, uint32_t index, const uint8_t *record)
{
   struct d3d12_descriptor_heap *heap =
      (struct d3d12_descriptor_heap *)mem;
   uint8_t *hw = d3d12_descriptor_heap_hw_cpu(heap);
   uint8_t *aux = d3d12_descriptor_heap_second_cpu(heap);
   unsigned i;

   CHECK(hw != NULL && aux != NULL);
   if (hw == NULL || aux == NULL)
      return;
   CHECK(memcmp(hw + (size_t)index * 32u, record, 32) == 0);
   CHECK(memcmp(aux + (size_t)index * 32u, record + 32, 24) == 0);
   for (i = 24; i < 32; i++)
      CHECK(aux[(size_t)index * 32u + i] == 0);
}

static void
expect_record(unsigned char *mem, int shader, uint32_t index, int is_null,
              uint64_t address, uint32_t size, const uint8_t aux[24])
{
   uint8_t *record = record_at(mem, index);
   uint8_t packed[32];
   uint64_t owner;
   const struct d3d12_arch_funcs *v10 = d3d12_arch_get(D3D12_ARCH_V10);
   const struct d3d12_arch_funcs *v12 = d3d12_arch_get(D3D12_ARCH_V12);
   const struct d3d12_arch_funcs *v13 = d3d12_arch_get(D3D12_ARCH_V13);

   CHECK(record != NULL);
   if (record == NULL || v10 == NULL || v12 == NULL || v13 == NULL)
      return;
   if (is_null) {
      fails += d3d12_bview_check_null_v10(record);
      fails += d3d12_bview_check_null_v12(record);
      fails += d3d12_bview_check_null_v13(record);
      v12->pack_null(packed);
      CHECK(memcmp(packed, record, 32) == 0);
      v13->pack_null(packed);
      CHECK(memcmp(packed, record, 32) == 0);
   } else {
      fails += d3d12_bview_check_buffer_v10(record, address, size);
      v10->pack_buffer(address, size, packed);
      CHECK(memcmp(record, packed, 32) == 0);
      v12->pack_buffer(address, size, packed);
      fails += d3d12_bview_check_buffer_v12(packed, address, size);
      v13->pack_buffer(address, size, packed);
      fails += d3d12_bview_check_buffer_v13(packed, address, size);
   }
   CHECK(memcmp(record + 32, aux, 24) == 0);
   memcpy(&owner, record + 56, 8);
   CHECK(owner == (uint64_t)(uintptr_t)mem);
   if (shader)
      check_gpu(mem, index, record);
}

/* 设备是 v10，写入的记录用 v10 解包，并与 v10 的 pack_texel_buffer 逐字节比较。
 * v12、v13 用各自的打包函数编出同一组参数后再解包，因为记录本身不是那两个
 * 架构的编码。 */
static void
expect_texel(unsigned char *mem, int shader, uint32_t index, uint64_t address,
             uint32_t elements, uint32_t size, uint32_t stride,
             unsigned pipe_format, const uint8_t aux[24])
{
   uint8_t *record = record_at(mem, index);
   uint8_t packed[32];
   uint64_t owner;
   const struct d3d12_arch_funcs *v10 = d3d12_arch_get(D3D12_ARCH_V10);
   const struct d3d12_arch_funcs *v12 = d3d12_arch_get(D3D12_ARCH_V12);
   const struct d3d12_arch_funcs *v13 = d3d12_arch_get(D3D12_ARCH_V13);

   CHECK(record != NULL);
   CHECK((address & 63ull) == 0);
   CHECK(v10 != NULL && v12 != NULL && v13 != NULL);
   if (record == NULL || v10 == NULL || v12 == NULL || v13 == NULL)
      return;
   CHECK(v10->pack_texel_buffer != NULL);
   CHECK(v12->pack_texel_buffer != NULL);
   CHECK(v13->pack_texel_buffer != NULL);
   CHECK(v10->texel_buffer_format_supported != NULL);
   CHECK(v12->texel_buffer_format_supported != NULL);
   CHECK(v13->texel_buffer_format_supported != NULL);
   CHECK(v10->texel_buffer_format_supported(pipe_format));
   CHECK(v12->texel_buffer_format_supported(pipe_format));
   CHECK(v13->texel_buffer_format_supported(pipe_format));
   if (v10->pack_texel_buffer == NULL || v12->pack_texel_buffer == NULL ||
       v13->pack_texel_buffer == NULL)
      return;
   fails += d3d12_bview_check_texel_v10(record, address, size, stride);
   v10->pack_texel_buffer(pipe_format, address, elements, packed);
   CHECK(memcmp(record, packed, 32) == 0);
   v12->pack_texel_buffer(pipe_format, address, elements, packed);
   fails += d3d12_bview_check_texel_v12(packed, address, size, stride);
   v13->pack_texel_buffer(pipe_format, address, elements, packed);
   fails += d3d12_bview_check_texel_v13(packed, address, size, stride);
   CHECK(memcmp(record + 32, aux, 24) == 0);
   memcpy(&owner, record + 56, 8);
   CHECK(owner == (uint64_t)(uintptr_t)mem);
   if (shader)
      check_gpu(mem, index, record);
}

static D3D12DDI_CONSTANT_BUFFER_VIEW_DESC
cbv_desc(UINT64 location, UINT size)
{
   D3D12DDI_CONSTANT_BUFFER_VIEW_DESC desc;

   memset(&desc, 0, sizeof(desc));
   desc.BufferLocation = location;
   desc.SizeInBytes = size;
   return desc;
}

static D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002
srv_desc(DXGI_FORMAT format, unsigned dimension, uint64_t first, UINT count,
         UINT stride, unsigned flags, unsigned mapping, int with_resource)
{
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 desc;

   memset(&desc, 0, sizeof(desc));
   if (with_resource)
      desc.hDrvResource = resource_handle();
   desc.Format = format;
   desc.ResourceDimension = (D3D12DDI_RESOURCE_DIMENSION)dimension;
   desc.Shader4ComponentMapping = mapping;
   desc.Buffer.FirstElement = first;
   desc.Buffer.NumElements = count;
   desc.Buffer.StructureByteStride = stride;
   desc.Buffer.Flags = (D3D12DDI_BUFFER_SRV_FLAGS)flags;
   return desc;
}

static D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002
uav_desc(DXGI_FORMAT format, unsigned dimension, uint64_t first, UINT count,
         UINT stride, unsigned flags, void *counter, UINT counter_offset,
         int with_resource)
{
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 desc;

   memset(&desc, 0, sizeof(desc));
   if (with_resource)
      desc.hDrvResource = resource_handle();
   desc.Format = format;
   desc.ResourceDimension = (D3D12DDI_RESOURCE_DIMENSION)dimension;
   desc.Buffer.FirstElement = first;
   desc.Buffer.NumElements = count;
   desc.Buffer.StructureByteStride = stride;
   desc.Buffer.Flags = (D3D12DDI_BUFFER_UAV_FLAGS)flags;
   desc.Buffer.hDrvCounterResource.pDrvPrivate = counter;
   desc.Buffer.CounterOffsetInBytes = counter_offset;
   return desc;
}

static D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002
srv_texture_desc(unsigned slot, unsigned dimension, DXGI_FORMAT format,
                 unsigned mip, unsigned mips, unsigned layer, unsigned count,
                 unsigned plane, float min_lod)
{
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 desc;

   memset(&desc, 0, sizeof(desc));
   desc.hDrvResource = texture_handle(slot);
   desc.Format = format;
   desc.ResourceDimension = (D3D12DDI_RESOURCE_DIMENSION)dimension;
   desc.Shader4ComponentMapping = D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING;
   switch (dimension) {
   case D3D12DDI_RD_TEXTURE1D:
      desc.Tex1D.MostDetailedMip = mip;
      desc.Tex1D.MipLevels = mips;
      desc.Tex1D.FirstArraySlice = layer;
      desc.Tex1D.ArraySize = count;
      desc.Tex1D.ResourceMinLODClamp = min_lod;
      break;
   case D3D12DDI_RD_TEXTURE2D:
      desc.Tex2D.MostDetailedMip = mip;
      desc.Tex2D.MipLevels = mips;
      desc.Tex2D.FirstArraySlice = layer;
      desc.Tex2D.ArraySize = count;
      desc.Tex2D.PlaneSlice = plane;
      desc.Tex2D.ResourceMinLODClamp = min_lod;
      break;
   case D3D12DDI_RD_TEXTURE3D:
      desc.Tex3D.MostDetailedMip = mip;
      desc.Tex3D.MipLevels = mips;
      desc.Tex3D.ResourceMinLODClamp = min_lod;
      break;
   case D3D12DDI_RD_TEXTURECUBE:
      desc.TexCube.MostDetailedMip = mip;
      desc.TexCube.MipLevels = mips;
      desc.TexCube.First2DArrayFace = layer;
      desc.TexCube.NumCubes = count;
      desc.TexCube.ResourceMinLODClamp = min_lod;
      break;
   default:
      break;
   }
   return desc;
}

static D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002
uav_texture_desc(unsigned slot, unsigned dimension, DXGI_FORMAT format,
                 unsigned mip, unsigned layer, unsigned count, unsigned plane)
{
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 desc;

   memset(&desc, 0, sizeof(desc));
   desc.hDrvResource = texture_handle(slot);
   desc.Format = format;
   desc.ResourceDimension = (D3D12DDI_RESOURCE_DIMENSION)dimension;
   switch (dimension) {
   case D3D12DDI_RD_TEXTURE1D:
      desc.Tex1D.MipSlice = mip;
      desc.Tex1D.FirstArraySlice = layer;
      desc.Tex1D.ArraySize = count;
      break;
   case D3D12DDI_RD_TEXTURE2D:
      desc.Tex2D.MipSlice = mip;
      desc.Tex2D.FirstArraySlice = layer;
      desc.Tex2D.ArraySize = count;
      desc.Tex2D.PlaneSlice = plane;
      break;
   case D3D12DDI_RD_TEXTURE3D:
      desc.Tex3D.MipSlice = mip;
      desc.Tex3D.FirstW = layer;
      desc.Tex3D.WSize = count;
      break;
   default:
      break;
   }
   return desc;
}

/* 纹理视图的记录：SRV 的硬件描述符是假后端交回的纹理描述（0x10 起逐字节
 * 加 1），UAV 是存储描述（0x40 起）；辅助字节全 0（最小 LOD 写在纹理描述的
 * Minimum LOD 里，min_lod 是描述里给的 ResourceMinLODClamp，不进辅助字节）。
 * 着色器可见堆的 GPU 数组与 CPU 副本逐字节相同。 */
static void
expect_texture_record(unsigned char *mem, int shader, uint32_t index, int uav,
                      float min_lod)
{
   uint8_t *record = record_at(mem, index);
   uint8_t aux[24];
   uint64_t owner;
   uint8_t base = (uint8_t)(uav ? D3D12_FAKE_BACKEND_VIEW_STORAGE_BASE
                                : D3D12_FAKE_BACKEND_VIEW_TEXTURE_BASE);
   unsigned i;

   CHECK(record != NULL);
   if (record == NULL)
      return;
   for (i = 0; i < 32; i++)
      CHECK(record[i] == (uint8_t)(base + i));
   (void)min_lod;
   memset(aux, 0, sizeof(aux));
   CHECK(memcmp(record + 32, aux, 24) == 0);
   memcpy(&owner, record + 56, 8);
   CHECK(owner == (uint64_t)(uintptr_t)mem);
   if (shader)
      check_gpu(mem, index, record);
}

/* 纹理视图的 16 字节视图参数：格式、纹理类别、mip 范围（低 8 位起点、高 8
 * 位级数）、层范围。 */
static void
expect_texture_view(unsigned char *mem, uint32_t index, int uav,
                    unsigned format, unsigned base_mip, unsigned mip_count,
                    unsigned base_layer, unsigned layer_count)
{
   struct d3d12_descriptor_view view;

   CHECK(d3d12_descriptor_view_read(
      (const struct d3d12_descriptor_heap *)mem, index, &view));
   CHECK(view.format == format);
   CHECK(view.kind == (uav ? D3D12_DESCRIPTOR_VIEW_UAV_TEXTURE
                           : D3D12_DESCRIPTOR_VIEW_SRV_TEXTURE));
   CHECK(view.flags == 0);
   CHECK(view.element_bytes ==
         (uint16_t)(base_mip | (mip_count << 8)));
   CHECK(view.first_element == base_layer);
   CHECK(view.element_count == layer_count);
}

/* 最近一次建视图的 pipe 格式与 aspect。无类型深度资源配 R32_FLOAT 视图时，
 * 图像的 pipe 格式取资源格式的深度代表，不是视图格式。 */
static void
expect_last_view_pipe(enum pipe_format format, uint32_t aspects)
{
   const struct d3d12_fake_backend_view_call *rec = NULL;
   int i;

   for (i = d3d12_fake_backend_view_call_count() - 1; i >= 0; i--) {
      rec = d3d12_fake_backend_view_call(i);
      if (rec != NULL && strcmp(rec->name, "view:create") == 0)
         break;
      rec = NULL;
   }
   CHECK(rec != NULL);
   if (rec != NULL) {
      CHECK(rec->format == (uint32_t)format);
      CHECK(rec->aspects == aspects);
   }
}

static void
expect_null_view(unsigned char *mem, uint32_t index)
{
   struct d3d12_descriptor_view view;

   CHECK(d3d12_descriptor_view_read(
      (const struct d3d12_descriptor_heap *)mem, index, &view));
   CHECK(view.format == 0);
   CHECK(view.kind == D3D12_DESCRIPTOR_VIEW_NONE);
   CHECK(view.flags == 0);
   CHECK(view.element_bytes == 0);
   CHECK(view.first_element == 0);
   CHECK(view.element_count == 0);
}

static void
case_table(void)
{
   CHECK(core_table.pfnCreateConstantBufferView != NULL);
   CHECK(core_table.pfnCreateShaderResourceView != NULL);
   CHECK(core_table.pfnCreateUnorderedAccessView != NULL);
   CHECK(core_table.pfnCreateSampler != NULL);
   CHECK(core_table.pfnCreateRenderTargetView != NULL);
   CHECK(core_table.pfnCreateDepthStencilView != NULL);
   CHECK((unsigned)D3D12DDI_HT_DESCRIPTOR_HEAP == 24);
   CHECK(D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING == 0x1688u);
   CHECK(d3d12_arch_from_gpu_id(0xa8670005u) == D3D12_ARCH_V10);
   CHECK(dev_mem.arch_funcs == d3d12_arch_get(D3D12_ARCH_V10));
}

static void
write_both(uint32_t index, int is_null, uint64_t address, uint32_t size,
           int with_aux)
{
   unsigned char *mems[2];
   int shader;
   uint8_t aux[24];

   mems[0] = cpu_mem;
   mems[1] = gpu_mem;
   aux_of(aux, with_aux, size);
   for (shader = 0; shader < 2; shader++)
      expect_record(mems[shader], shader, index, is_null, address, size, aux);
}

static void
expect_view(unsigned char *mem, uint32_t index, uint32_t format, uint8_t kind,
            uint8_t flags, uint16_t element_bytes, uint32_t first,
            uint32_t count)
{
   struct d3d12_descriptor_view view;

   CHECK(d3d12_descriptor_view_read(
      (const struct d3d12_descriptor_heap *)mem, index, &view));
   CHECK(view.format == format);
   CHECK(view.kind == kind);
   CHECK(view.flags == flags);
   CHECK(view.element_bytes == element_bytes);
   CHECK(view.first_element == first);
   CHECK(view.element_count == count);
}

static void
expect_view_both(uint32_t index, uint32_t format, uint8_t kind, uint8_t flags,
                 uint16_t element_bytes, uint32_t first, uint32_t count)
{
   expect_view(cpu_mem, index, format, kind, flags, element_bytes, first, count);
   expect_view(gpu_mem, index, format, kind, flags, element_bytes, first, count);
}

static void
case_views(void)
{
   D3D12DDI_CONSTANT_BUFFER_VIEW_DESC cbv;
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 uav;
   const uint64_t base = d3d12_resource_address(
      (const struct d3d12_resource *)resource_mem);
   uint8_t zeros[24];
   int shader;
   unsigned char *mems[2];

   if (!open_heaps())
      return;
   CHECK(base == TEST_GPU_ADDRESS);
   memset(zeros, 0, sizeof(zeros));
   mems[0] = cpu_mem;
   mems[1] = gpu_mem;

   cbv = cbv_desc(base, 256);
   for (shader = 0; shader < 2; shader++)
      core_table.pfnCreateConstantBufferView(make_device(), &cbv,
                                              cpu_at(mems[shader], 0));
   write_both(0, 0, base, 256, 0);

   /* 65536 是 CBV 字节上限，仍按 256 对齐。 */
   cbv = cbv_desc(base + 256, 65536);
   core_table.pfnCreateConstantBufferView(make_device(), &cbv,
                                          cpu_at(cpu_mem, 1));
   expect_record(cpu_mem, 0, 1, 0, base + 256, 65536, zeros);

   srv = srv_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 4, 8, 0, 1,
                  D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 1);
   for (shader = 0; shader < 2; shader++)
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 2));
   write_both(2, 0, base + 16, 32, 1);

   uav = uav_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 4, 8, 0, 1,
                  NULL, 0, 1);
   for (shader = 0; shader < 2; shader++)
      core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                               cpu_at(mems[shader], 3));
   write_both(3, 0, base + 16, 32, 1);

   srv = srv_desc(DXGI_FORMAT_UNKNOWN, D3D12DDI_RD_BUFFER, 1, 4, 16, 0,
                  D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 1);
   for (shader = 0; shader < 2; shader++)
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 4));
   write_both(4, 0, base + 16, 64, 1);

   uav = uav_desc(DXGI_FORMAT_UNKNOWN, D3D12DDI_RD_BUFFER, 1, 4, 16, 0, NULL, 0,
                  1);
   for (shader = 0; shader < 2; shader++)
      core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                               cpu_at(mems[shader], 5));
   write_both(5, 0, base + 16, 64, 1);

   /* 资源为空时不看格式与元素。不写原因。 */
   sink_clear();
   srv = srv_desc(DXGI_FORMAT_R32_FLOAT, D3D12DDI_RD_BUFFER, 99, 99, 0, 0,
                  D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 0);
   uav = uav_desc(DXGI_FORMAT_R32_FLOAT, D3D12DDI_RD_BUFFER, 99, 99, 0, 0,
                  resource_mem, 4096, 0);
   for (shader = 0; shader < 2; shader++) {
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 6));
      core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                               cpu_at(mems[shader], 7));
   }
   write_both(6, 1, 0, 0, 0);
   write_both(7, 1, 0, 0, 0);
   CHECK(!sink_contains("pfnCreateShaderResourceView"));
   CHECK(!sink_contains("pfnCreateUnorderedAccessView"));
   CHECK(!sink_contains("CounterOffsetInBytes"));

   /* 下标 1 的相邻记录在着色器可见堆上仍是空的，没有被下标 0 的 CBV 碰到。 */
   expect_record(gpu_mem, 1, 1, 1, 0, 0, zeros);
   close_heaps();
}

/* 每条描述符的 16 字节视图参数。五类视图各写一条，CPU 侧堆与着色器可见堆
 * 各看一遍；空视图把五项清 0，同一条上先写的非空参数不留下。 */
static void
case_view_params(void)
{
   D3D12DDI_CONSTANT_BUFFER_VIEW_DESC cbv;
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 uav;
   const uint64_t base = d3d12_resource_address(
      (const struct d3d12_resource *)resource_mem);
   int shader;
   unsigned char *mems[2];

   if (!open_heaps())
      return;
   CHECK(base == TEST_GPU_ADDRESS);
   mems[0] = cpu_mem;
   mems[1] = gpu_mem;

   /* CBV：按 1 字节一个元素，元素个数是 SizeInBytes。 */
   cbv = cbv_desc(base, 256);
   for (shader = 0; shader < 2; shader++)
      core_table.pfnCreateConstantBufferView(make_device(), &cbv,
                                              cpu_at(mems[shader], 0));
   expect_view_both(0, (uint32_t)DXGI_FORMAT_UNKNOWN,
                    D3D12_DESCRIPTOR_VIEW_CBV, 0, 1, 0, 256);

   /* 原始 SRV 与 UAV：元素是 4 字节，标志 bit0 是 RAW。 */
   srv = srv_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 4, 8, 0, 1,
                  D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 1);
   uav = uav_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 4, 8, 0, 1,
                  NULL, 0, 1);
   for (shader = 0; shader < 2; shader++) {
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 1));
      core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                               cpu_at(mems[shader], 2));
   }
   expect_view_both(1, (uint32_t)DXGI_FORMAT_R32_TYPELESS,
                    D3D12_DESCRIPTOR_VIEW_SRV_RAW, 1, 4, 4, 8);
   expect_view_both(2, (uint32_t)DXGI_FORMAT_R32_TYPELESS,
                    D3D12_DESCRIPTOR_VIEW_UAV_RAW, 1, 4, 4, 8);

   /* 结构化：格式 UNKNOWN，元素字节数是步长。 */
   srv = srv_desc(DXGI_FORMAT_UNKNOWN, D3D12DDI_RD_BUFFER, 1, 4, 16, 0,
                  D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 1);
   uav = uav_desc(DXGI_FORMAT_UNKNOWN, D3D12DDI_RD_BUFFER, 1, 4, 16, 0, NULL, 0,
                  1);
   for (shader = 0; shader < 2; shader++) {
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 3));
      core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                               cpu_at(mems[shader], 4));
   }
   expect_view_both(3, (uint32_t)DXGI_FORMAT_UNKNOWN,
                    D3D12_DESCRIPTOR_VIEW_SRV_STRUCTURED, 0, 16, 1, 4);
   expect_view_both(4, (uint32_t)DXGI_FORMAT_UNKNOWN,
                    D3D12_DESCRIPTOR_VIEW_UAV_STRUCTURED, 0, 16, 1, 4);

   /* 类型化：格式与元素字节数来自格式换算，首元素与元素个数照描述。 */
   srv = srv_desc(DXGI_FORMAT_R32G32B32A32_FLOAT, D3D12DDI_RD_BUFFER, 16, 2, 0,
                  0, D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 1);
   uav = uav_desc(DXGI_FORMAT_R32G32B32A32_FLOAT, D3D12DDI_RD_BUFFER, 16, 2, 0,
                  0, NULL, 0, 1);
   for (shader = 0; shader < 2; shader++) {
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 5));
      core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                               cpu_at(mems[shader], 6));
   }
   expect_view_both(5, (uint32_t)DXGI_FORMAT_R32G32B32A32_FLOAT,
                    D3D12_DESCRIPTOR_VIEW_SRV_TYPED, 0, 16, 16, 2);
   expect_view_both(6, (uint32_t)DXGI_FORMAT_R32G32B32A32_FLOAT,
                    D3D12_DESCRIPTOR_VIEW_UAV_TYPED, 0, 16, 16, 2);

   /* 空视图把五项清 0：先在同一个下标写一条非空视图，再用没有资源的视图覆盖。 */
   srv = srv_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 4, 8, 0, 1,
                  D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 1);
   for (shader = 0; shader < 2; shader++)
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 7));
   expect_view_both(7, (uint32_t)DXGI_FORMAT_R32_TYPELESS,
                    D3D12_DESCRIPTOR_VIEW_SRV_RAW, 1, 4, 4, 8);
   srv = srv_desc(DXGI_FORMAT_R32_FLOAT, D3D12DDI_RD_BUFFER, 99, 99, 0, 0,
                  D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 0);
   for (shader = 0; shader < 2; shader++)
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 7));
   expect_view_both(7, 0, D3D12_DESCRIPTOR_VIEW_NONE, 0, 0, 0, 0);

   close_heaps();
}

static void
case_cbv_reject(void)
{
   const uint64_t base = TEST_GPU_ADDRESS;
   D3D12DDI_CONSTANT_BUFFER_VIEW_DESC good;
   D3D12DDI_CONSTANT_BUFFER_VIEW_DESC bad;
   uint8_t zeros[24];
   int shader;
   unsigned char *mems[2];

   if (!open_heaps())
      return;
   memset(zeros, 0, sizeof(zeros));
   mems[0] = cpu_mem;
   mems[1] = gpu_mem;
   good = cbv_desc(base, 256);

   for (shader = 0; shader < 2; shader++) {
      /* 两个堆各看一遍空描述符。原因行只在第一块堆上核对，同一原因不再写第二次。 */
      core_table.pfnCreateConstantBufferView(make_device(), &good,
                                              cpu_at(mems[shader], 0));
      sink_clear();
      bad = cbv_desc(base + 128, 256);
      core_table.pfnCreateConstantBufferView(make_device(), &bad,
                                              cpu_at(mems[shader], 0));
      expect_record(mems[shader], shader, 0, 1, 0, 0, zeros);
      if (shader == 0) {
         CHECK(sink_contains("BufferLocation=0x102000080"));
         CHECK(sink_contains("is not a multiple of 256"));
      }

      core_table.pfnCreateConstantBufferView(make_device(), &good,
                                              cpu_at(mems[shader], 0));
      sink_clear();
      bad = cbv_desc(base, 0);
      core_table.pfnCreateConstantBufferView(make_device(), &bad,
                                              cpu_at(mems[shader], 0));
      expect_record(mems[shader], shader, 0, 1, 0, 0, zeros);
      if (shader == 0)
         CHECK(sink_contains("SizeInBytes=0"));

      core_table.pfnCreateConstantBufferView(make_device(), &good,
                                              cpu_at(mems[shader], 0));
      sink_clear();
      bad = cbv_desc(base, 128);
      core_table.pfnCreateConstantBufferView(make_device(), &bad,
                                              cpu_at(mems[shader], 0));
      expect_record(mems[shader], shader, 0, 1, 0, 0, zeros);
      if (shader == 0)
         CHECK(sink_contains("SizeInBytes=128 is not a multiple of 256"));

      core_table.pfnCreateConstantBufferView(make_device(), &good,
                                              cpu_at(mems[shader], 0));
      sink_clear();
      bad = cbv_desc(base, 65792);
      core_table.pfnCreateConstantBufferView(make_device(), &bad,
                                              cpu_at(mems[shader], 0));
      expect_record(mems[shader], shader, 0, 1, 0, 0, zeros);
      if (shader == 0)
         CHECK(sink_contains("SizeInBytes=65792 exceeds 65536"));
   }

   /* 地址 0 是空常量缓冲，不写原因。字节数不合法也不再看。 */
   sink_clear();
   bad = cbv_desc(0, 128);
   core_table.pfnCreateConstantBufferView(make_device(), &bad,
                                          cpu_at(cpu_mem, 0));
   expect_record(cpu_mem, 0, 0, 1, 0, 0, zeros);
   CHECK(!sink_contains("pfnCreateConstantBufferView"));

   /* 同一原因写一次，第二次只计数。 */
   sink_reset();
   bad = cbv_desc(base, 0);
   core_table.pfnCreateConstantBufferView(make_device(), &bad,
                                          cpu_at(cpu_mem, 0));
   core_table.pfnCreateConstantBufferView(make_device(), &bad,
                                          cpu_at(cpu_mem, 1));
   CHECK(sink_count("SizeInBytes=0") == 1);
   d3d12_log_summary("bview");
   CHECK(sink_contains("pfnCreateConstantBufferView:size zero x2"));
   close_heaps();
}

static void
case_bounds(void)
{
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
   uint8_t zeros[24];
   uint8_t aux[24];
   const uint64_t base = TEST_GPU_ADDRESS;

   if (!open_heaps())
      return;
   memset(zeros, 0, sizeof(zeros));
   aux_of(aux, 1, 4);
   srv = srv_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 0, 1, 0, 1,
                  D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 1);
   core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                          cpu_at(gpu_mem, 0));
   expect_record(gpu_mem, 1, 0, 0, base, 4, aux);

   sink_clear();
   srv = srv_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 0, 16385, 0, 1,
                  D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 1);
   core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                          cpu_at(gpu_mem, 0));
   expect_record(gpu_mem, 1, 0, 1, 0, 0, zeros);
   CHECK(sink_contains("NumElements=16385"));
   CHECK(sink_contains("exceeds the resource"));

   sink_clear();
   {
      D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 uav =
         uav_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, UINT64_MAX, 1,
                  0, 1, NULL, 0, 1);

      core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                               cpu_at(cpu_mem, 1));
      expect_record(cpu_mem, 0, 1, 1, 0, 0, zeros);
      CHECK(sink_contains("overflows"));
   }
   close_heaps();
}

static void
case_dimensions(void)
{
   unsigned dimension;
   unsigned char *mems[2];
   int shader;
   char line[64];
   uint8_t zeros[24];
   uint8_t aux[24];
   const uint64_t base = TEST_GPU_ADDRESS;

   if (!open_heaps())
      return;
   memset(zeros, 0, sizeof(zeros));
   aux_of(aux, 1, 16);
   mems[0] = cpu_mem;
   mems[1] = gpu_mem;
   for (dimension = 0; dimension <= 7; dimension++) {
      D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv =
         srv_desc(DXGI_FORMAT_R32_TYPELESS, dimension, 0, 4, 0, 1,
                  D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 1);
      D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 uav =
         uav_desc(DXGI_FORMAT_R32_TYPELESS, dimension, 0, 4, 0, 1, NULL, 0, 1);

      sink_clear();
      for (shader = 0; shader < 2; shader++) {
         core_table.pfnCreateShaderResourceView(
            make_device(), &srv, cpu_at(mems[shader], dimension));
         if (dimension == D3D12DDI_RD_BUFFER)
            expect_record(mems[shader], shader, dimension, 0, base, 16, aux);
         else
            expect_record(mems[shader], shader, dimension, 1, 0, 0, zeros);
      }
      snprintf(line, sizeof(line), "ResourceDimension=%u", dimension);
      if (dimension == D3D12DDI_RD_BUFFER) {
         CHECK(!sink_contains("ResourceDimension="));
      } else if (dimension >= 2 && dimension <= 5) {
         /* 缓冲资源用纹理维度：资源类型不是纹理，四个维度是同一原因，只写
          * 第一次。第一条（维度 2）写出资源与维度，其后只计数。 */
         if (dimension == 2) {
            CHECK(sink_contains(line));
            CHECK(sink_contains("ResourceType=1 is not a texture"));
         }
      } else if (dimension == 6) {
         /* 加速结构维度：Location 与 Buffer.FirstElement 是同一联合体，这里
          * 取 0，写成空描述符与 0 地址，不写原因；三个取值在 case_rtas。 */
         CHECK(!sink_contains("ResourceDimension="));
      } else {
         CHECK(sink_contains(line));
         CHECK(sink_contains("is not BUFFER (1)"));
      }

      sink_clear();
      core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                               cpu_at(cpu_mem, dimension));
      if (dimension == D3D12DDI_RD_BUFFER)
         expect_record(cpu_mem, 0, dimension, 0, base, 16, aux);
      else
         expect_record(cpu_mem, 0, dimension, 1, 0, 0, zeros);
      if (dimension == 6) {
         CHECK(sink_contains(line));
         CHECK(sink_contains("is an acceleration structure"));
      }
   }
   close_heaps();
}

/* 加速结构 SRV 的三例：Location 取 0、0x100000100 与 0x1001。0 与 0x100000100
 * 把地址写进辅助 16～23 字节（0x100000100 的小端序是 00 01 00 00 01 00 00 00），
 * 硬件描述符是空描述符；0x1001 不是 256 字节对齐，写空描述符并写出原因，辅助
 * 全 0。加速结构 SRV 的三个取值是写定的例子。 */
static void
case_rtas(void)
{
   static const uint64_t locations[3] = { 0x0ull, 0x100000100ull, 0x1001ull };
   /* 0x100000100 的小端序字节。 */
   static const uint8_t location_le[8] = { 0x00, 0x01, 0x00, 0x00,
                                           0x01, 0x00, 0x00, 0x00 };
   uint8_t zeros[24];
   uint8_t aux[24];
   unsigned i;
   int shader;
   unsigned char *mems[2];

   if (!open_heaps())
      return;
   memset(zeros, 0, sizeof(zeros));
   mems[0] = cpu_mem;
   mems[1] = gpu_mem;
   for (i = 0; i < 3; i++) {
      D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
      int aligned = locations[i] == 0 ||
                    (locations[i] % 256u) == 0;

      memset(&srv, 0, sizeof(srv));
      srv.ResourceDimension =
         D3D12DDI_RD_RAYTRACING_ACCELERATION_STRUCTURE_0042;
      srv.Shader4ComponentMapping =
         D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      srv.RaytracingAccelerationStructure.Location = locations[i];
      sink_clear();
      for (shader = 0; shader < 2; shader++) {
         core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                                cpu_at(mems[shader], i));
         if (aligned && locations[i] != 0) {
            memset(aux, 0, 24);
            memcpy(aux + D3D12_DXIL_BINDING_AUX_RTAS_ADDRESS, location_le,
                   sizeof(location_le));
         } else {
            memcpy(aux, zeros, sizeof(aux));
         }
         expect_record(mems[shader], shader, i, 1, 0, 0, aux);
      }
      if (aligned)
         CHECK(!sink_contains("not 256-byte aligned"));
      else
         CHECK(sink_contains("RaytracingAccelerationStructure.Location="
                             "0x0000000000001001 is not 256-byte aligned"));
   }
   close_heaps();
}

static void
case_mapping(void)
{
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
   uint8_t aux[24];
   const uint64_t base = TEST_GPU_ADDRESS;
   int shader;
   unsigned char *mems[2];

   if (!open_heaps())
      return;
   mems[0] = cpu_mem;
   mems[1] = gpu_mem;
   aux_of(aux, 1, 16);
   srv = srv_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 0, 4, 0, 1,
                  D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 1);
   sink_clear();
   for (shader = 0; shader < 2; shader++)
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 0));
   write_both(0, 0, base, 16, 1);
   CHECK(!sink_contains("Shader4ComponentMapping"));

   srv.Shader4ComponentMapping = 0;
   sink_clear();
   for (shader = 0; shader < 2; shader++)
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 1));
   write_both(1, 0, base, 16, 1);
   CHECK(sink_count("Shader4ComponentMapping=0x0 is not 0x1688, ignored") ==
         1);

   sink_clear();
   core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                          cpu_at(cpu_mem, 2));
   expect_record(cpu_mem, 0, 2, 0, base, 16, aux);
   CHECK(!sink_contains("Shader4ComponentMapping"));
   close_heaps();
}

static void
case_flags_and_typed(void)
{
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 uav;
   uint8_t zeros[24];
   uint8_t aux[24];
   char line[64];
   const uint64_t base = TEST_GPU_ADDRESS;

   if (!open_heaps())
      return;
   memset(zeros, 0, sizeof(zeros));
   aux_of(aux, 1, 16);

   /* Flags 0、格式 R32_TYPELESS、步长 0：没有 pipe 格式，按不支持的类型化写空。 */
   sink_clear();
   srv = srv_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 0, 4, 0, 0,
                  D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 1);
   core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                          cpu_at(cpu_mem, 0));
   expect_record(cpu_mem, 0, 0, 1, 0, 0, zeros);
   CHECK(sink_contains("is not a supported typed buffer format"));
   snprintf(line, sizeof(line), "format %u",
            (unsigned)DXGI_FORMAT_R32_TYPELESS);
   CHECK(sink_contains(line));
   CHECK(sink_contains("element 0"));
   snprintf(line, sizeof(line), "pipe %u", (unsigned)PIPE_FORMAT_NONE);
   CHECK(sink_contains(line));

   sink_clear();
   uav = uav_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 0, 4, 0, 0,
                  NULL, 0, 1);
   core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                            cpu_at(gpu_mem, 0));
   expect_record(gpu_mem, 1, 0, 1, 0, 0, zeros);
   CHECK(sink_contains("pfnCreateUnorderedAccessView"));
   CHECK(sink_contains("is not a supported typed buffer format"));

   /* Flags 1：原始。 */
   sink_clear();
   srv = srv_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 0, 4, 0, 1,
                  D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 1);
   core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                          cpu_at(cpu_mem, 1));
   expect_record(cpu_mem, 0, 1, 0, base, 16, aux);
   CHECK(!sink_contains("pfnCreateShaderResourceView"));

   uav = uav_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 0, 4, 0, 1,
                  NULL, 0, 1);
   core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                            cpu_at(gpu_mem, 1));
   expect_record(gpu_mem, 1, 1, 0, base, 16, aux);

   /* Flags 2：RAW 以外的位。 */
   sink_clear();
   srv = srv_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 0, 4, 0, 2,
                  D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 1);
   core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                          cpu_at(cpu_mem, 2));
   expect_record(cpu_mem, 0, 2, 1, 0, 0, zeros);
   CHECK(sink_contains("flags 0x2"));
   CHECK(sink_contains("has bits other than RAW"));

   sink_clear();
   uav = uav_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 0, 4, 0, 2,
                  NULL, 0, 1);
   core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                            cpu_at(gpu_mem, 2));
   expect_record(gpu_mem, 1, 2, 1, 0, 0, zeros);
   CHECK(sink_contains("flags 0x2"));

   /* 无类型与压缩格式都是不支持的类型化。同一原因第二次只计数。 */
   sink_reset();
   srv = srv_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 0, 4, 0, 0,
                  D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 1);
   core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                          cpu_at(cpu_mem, 3));
   expect_record(cpu_mem, 0, 3, 1, 0, 0, zeros);
   CHECK(sink_contains("is not a supported typed buffer format"));
   sink_clear();
   srv = srv_desc(DXGI_FORMAT_BC1_UNORM, D3D12DDI_RD_BUFFER, 0, 1, 0, 0,
                  D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 1);
   core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                          cpu_at(gpu_mem, 3));
   expect_record(gpu_mem, 1, 3, 1, 0, 0, zeros);
   CHECK(sink_count("is not a supported typed buffer format") == 0);
   d3d12_log_summary("bview");
   CHECK(sink_contains("pfnCreateShaderResourceView:typed format x2"));

   /* UNKNOWN、步长 0、Flags 0 不是原始也不是结构化。 */
   sink_clear();
   srv = srv_desc(DXGI_FORMAT_UNKNOWN, D3D12DDI_RD_BUFFER, 0, 4, 0, 0,
                  D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 1);
   core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                          cpu_at(cpu_mem, 4));
   expect_record(cpu_mem, 0, 4, 1, 0, 0, zeros);
   CHECK(sink_contains("is not a raw or structured buffer view"));

   /* RAW 配 UNKNOWN，组合不合法。 */
   sink_clear();
   uav = uav_desc(DXGI_FORMAT_UNKNOWN, D3D12DDI_RD_BUFFER, 0, 4, 0, 1, NULL, 0,
                  1);
   core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                            cpu_at(cpu_mem, 5));
   expect_record(cpu_mem, 0, 5, 1, 0, 0, zeros);
   CHECK(sink_contains("is not a raw buffer view"));
   close_heaps();
}

static void
case_typed(void)
{
   static const struct {
      DXGI_FORMAT format;
      unsigned bytes;
   } sizes[] = {
      { DXGI_FORMAT_R32_FLOAT, 4 },
      { DXGI_FORMAT_R32G32_FLOAT, 8 },
      { DXGI_FORMAT_R32G32B32_FLOAT, 12 },
      { DXGI_FORMAT_R32G32B32A32_FLOAT, 16 },
   };
   static const uint64_t firsts[] = { 0, 1, 3, 15, 16, 17 };
   const UINT count = 2;
   uint8_t zeros[24];
   unsigned si;
   unsigned fi;
   int shader;
   unsigned char *mems[2];

   if (!open_heaps())
      return;
   memset(zeros, 0, sizeof(zeros));
   mems[0] = cpu_mem;
   mems[1] = gpu_mem;
   /* 下标 1 保持空，确认写下标 0 不会改到相邻记录。 */
   expect_record(cpu_mem, 0, 1, 1, 0, 0, zeros);
   expect_record(gpu_mem, 1, 1, 1, 0, 0, zeros);

   for (si = 0; si < sizeof(sizes) / sizeof(sizes[0]); si++) {
      enum pipe_format pipe = d3d12_format_to_pipe(sizes[si].format);
      unsigned div;
      unsigned k;

      CHECK(d3d12_format_element_bytes(sizes[si].format) == sizes[si].bytes);
      CHECK(pipe != PIPE_FORMAT_NONE);
      div = test_gcd(sizes[si].bytes, 64u);
      CHECK(div != 0 && (64u % div) == 0);
      k = 64u / div;
      for (fi = 0; fi < sizeof(firsts) / sizeof(firsts[0]); fi++) {
         uint64_t first = firsts[fi];
         uint32_t element_offset = (uint32_t)(first % k);
         uint64_t address =
            TEST_GPU_ADDRESS + (first - element_offset) * sizes[si].bytes;
         uint32_t packed = element_offset + count;
         uint32_t hw_bytes = packed * sizes[si].bytes;
         uint8_t aux[24];
         D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
         D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 uav;

         CHECK((address & 63ull) == 0);
         CHECK(first * sizes[si].bytes + (uint64_t)count * sizes[si].bytes <=
               BUFFER_WIDTH);
         aux_typed(aux, element_offset, count, 0, 0);
         srv = srv_desc(sizes[si].format, D3D12DDI_RD_BUFFER, first, count, 0,
                        0, D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 1);
         uav = uav_desc(sizes[si].format, D3D12DDI_RD_BUFFER, first, count, 0,
                        0, NULL, 0, 1);
         for (shader = 0; shader < 2; shader++) {
            core_table.pfnCreateShaderResourceView(
               make_device(), &srv, cpu_at(mems[shader], 0));
            expect_texel(mems[shader], shader, 0, address, packed, hw_bytes,
                         sizes[si].bytes, (unsigned)pipe, aux);
            core_table.pfnCreateUnorderedAccessView(
               make_device(), &uav, cpu_at(mems[shader], 0));
            expect_texel(mems[shader], shader, 0, address, packed, hw_bytes,
                         sizes[si].bytes, (unsigned)pipe, aux);
         }
      }
   }
   expect_record(cpu_mem, 0, 1, 1, 0, 0, zeros);
   expect_record(gpu_mem, 1, 1, 1, 0, 0, zeros);

   /* 4 字节、16385 个元素越过宽度 65536。 */
   sink_reset();
   {
      D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv =
         srv_desc(DXGI_FORMAT_R32_FLOAT, D3D12DDI_RD_BUFFER, 0, 16385, 0, 0,
                  D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 1);

      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(cpu_mem, 2));
      expect_record(cpu_mem, 0, 2, 1, 0, 0, zeros);
      CHECK(sink_contains("NumElements=16385"));
      CHECK(sink_contains("element=4"));
      CHECK(sink_contains("exceeds the resource"));
   }
   close_heaps();
}

static void
case_counter(void)
{
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 uav;
   uint8_t zeros[24];
   uint8_t aux_off[24];
   uint8_t aux_on[24];
   uint8_t hw_off[32];
   const uint64_t base = TEST_GPU_ADDRESS;

   if (!open_heaps())
      return;
   memset(zeros, 0, sizeof(zeros));

   /* 同一条原始 UAV，没有计数器。 */
   uav = uav_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 0, 4, 0, 1,
                  NULL, 0, 1);
   core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                            cpu_at(cpu_mem, 0));
   aux_of(aux_off, 1, 16);
   expect_record(cpu_mem, 0, 0, 0, base, 16, aux_off);
   memcpy(hw_off, record_at(cpu_mem, 0), 32);

   /* 同一条，偏移 0。硬件描述符不变，辅助 16～23 字节是资源地址。 */
   uav = uav_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 0, 4, 0, 1,
                  resource_mem, 0, 1);
   core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                            cpu_at(cpu_mem, 1));
   aux_with_counter(aux_on, 16, base);
   expect_record(cpu_mem, 0, 1, 0, base, 16, aux_on);
   CHECK(memcmp(hw_off, record_at(cpu_mem, 1), 32) == 0);

   /* 偏移 4096，写在着色器可见堆。 */
   sink_clear();
   uav = uav_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 0, 4, 0, 1,
                  resource_mem, 4096, 1);
   core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                            cpu_at(gpu_mem, 0));
   aux_with_counter(aux_on, 16, base + 4096);
   expect_record(gpu_mem, 1, 0, 0, base, 16, aux_on);
   CHECK(memcmp(hw_off, record_at(gpu_mem, 0), 32) == 0);
   CHECK(!sink_contains("CounterOffsetInBytes"));

   /* 同一条类型化 UAV，有计数器与没有计数器时硬件描述符相同。 */
   {
      enum pipe_format pipe = d3d12_format_to_pipe(DXGI_FORMAT_R32_UINT);
      uint8_t typed_off[24];
      uint8_t typed_on[24];

      CHECK(pipe != PIPE_FORMAT_NONE);
      CHECK(d3d12_format_element_bytes(DXGI_FORMAT_R32_UINT) == 4);
      aux_typed(typed_off, 0, 4, 0, 0);
      aux_typed(typed_on, 0, 4, 1, base + 4096);
      uav = uav_desc(DXGI_FORMAT_R32_UINT, D3D12DDI_RD_BUFFER, 0, 4, 0, 0, NULL,
                     0, 1);
      core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                               cpu_at(gpu_mem, 1));
      expect_texel(gpu_mem, 1, 1, base, 4, 16, 4, (unsigned)pipe, typed_off);
      memcpy(hw_off, record_at(gpu_mem, 1), 32);
      uav = uav_desc(DXGI_FORMAT_R32_UINT, D3D12DDI_RD_BUFFER, 0, 4, 0, 0,
                     resource_mem, 4096, 1);
      core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                               cpu_at(cpu_mem, 2));
      expect_texel(cpu_mem, 0, 2, base, 4, 16, 4, (unsigned)pipe, typed_on);
      CHECK(memcmp(hw_off, record_at(cpu_mem, 2), 32) == 0);
   }

   /* 4095 不是 4096 的倍数。第二次只计数。 */
   sink_reset();
   uav = uav_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 0, 4, 0, 1,
                  resource_mem, 4095, 1);
   core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                            cpu_at(gpu_mem, 2));
   expect_record(gpu_mem, 1, 2, 1, 0, 0, zeros);
   CHECK(sink_contains("CounterOffsetInBytes=4095"));
   CHECK(sink_contains("is not a multiple of 4096"));
   sink_clear();
   core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                            cpu_at(gpu_mem, 3));
   expect_record(gpu_mem, 1, 3, 1, 0, 0, zeros);
   CHECK(!sink_contains("CounterOffsetInBytes=4095"));
   d3d12_log_summary("bview");
   CHECK(sink_contains("pfnCreateUnorderedAccessView:counter align x2"));

   /* 65536 是 4096 的倍数，加 4 越过宽度 65536。 */
   sink_clear();
   uav = uav_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 0, 4, 0, 1,
                  resource_mem, 65536, 1);
   core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                            cpu_at(cpu_mem, 3));
   expect_record(cpu_mem, 0, 3, 1, 0, 0, zeros);
   CHECK(sink_contains("CounterOffsetInBytes=65536"));
   CHECK(sink_contains("width 65536"));
   CHECK(sink_contains("exceeds the counter resource"));
   close_heaps();
}

static void
case_pointers(void)
{
   D3D12DDI_CONSTANT_BUFFER_VIEW_DESC cbv = cbv_desc(TEST_GPU_ADDRESS, 256);
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
   D3D12DDI_HDEVICE empty;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE zero;
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 sampler = make_desc(1, 1, 0);
   unsigned char *sampler_mem = NULL;
   uint8_t aux[24];
   uint8_t *record;

   if (!open_heaps())
      return;
   aux_of(aux, 0, 0);
   core_table.pfnCreateConstantBufferView(make_device(), &cbv,
                                          cpu_at(cpu_mem, 0));
   expect_record(cpu_mem, 0, 0, 0, TEST_GPU_ADDRESS, 256, aux);
   record = record_at(cpu_mem, 0);

   sink_clear();
   memset(&empty, 0, sizeof(empty));
   core_table.pfnCreateConstantBufferView(empty, &cbv, cpu_at(cpu_mem, 0));
   CHECK(sink_contains("hDevice is NULL"));
   CHECK(memcmp(record, record_at(cpu_mem, 0), 56) == 0);

   sink_clear();
   core_table.pfnCreateShaderResourceView(make_device(), NULL,
                                          cpu_at(cpu_mem, 0));
   CHECK(sink_contains("desc is NULL"));
   CHECK(memcmp(record, record_at(cpu_mem, 0), 56) == 0);

   sink_clear();
   memset(&zero, 0, sizeof(zero));
   core_table.pfnCreateUnorderedAccessView(make_device(), NULL, zero);
   CHECK(sink_contains("DestDescriptor.ptr=0") ||
         sink_contains("desc is NULL"));

   sink_clear();
   srv = srv_desc(DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 0, 1, 0, 1,
                  D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING, 1);
   core_table.pfnCreateShaderResourceView(make_device(), &srv, zero);
   CHECK(sink_contains("DestDescriptor.ptr=0"));
   CHECK(memcmp(record, record_at(cpu_mem, 0), 56) == 0);

   CHECK(create_heap(&sampler, &sampler_mem) == S_OK);
   sink_clear();
   core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                          cpu_at(sampler_mem, 0));
   CHECK(sink_contains("is not in a CBV_SRV_UAV heap"));
   destroy_heap(sampler_mem);
   close_heaps();
}

/* 纹理维度的 SRV 与 UAV：每种纹理维度在 CPU 侧堆与着色器可见堆各写一次，
 * GPU 数组与 CPU 副本逐字节相同；描述符拷贝之后记录与视图参数都一致。 */
static void
case_texture_views(void)
{
   const unsigned format = (unsigned)DXGI_FORMAT_R8G8B8A8_UNORM;
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 uav;
   unsigned char *mems[2];
   uint8_t zeros[24];
   int shader;

   if (!open_heaps())
      return;
   memset(zeros, 0, sizeof(zeros));
   mems[0] = cpu_mem;
   mems[1] = gpu_mem;

   /* 槽 0：二维、12 层（两个立方）、4 级 mip、渲染目标与无序访问标志。
    * 槽 1：一维两层。槽 2：三维。槽 3：R32_TYPELESS 配深度模板标志。
    * 槽 4：D32_FLOAT 的深度纹理。 */
   CHECK(create_texture_resource(
      0, D3D12DDI_RT_TEXTURE2D, 64, 64, 12, 4,
      DXGI_FORMAT_R8G8B8A8_UNORM,
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
         D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS,
      D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES));
   CHECK(create_texture_resource(
      1, D3D12DDI_RT_TEXTURE1D, 64, 1, 2, 2, DXGI_FORMAT_R8G8B8A8_UNORM,
      D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS,
      D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES));
   CHECK(create_texture_resource(
      2, D3D12DDI_RT_TEXTURE3D, 32, 32, 8, 3, DXGI_FORMAT_R8G8B8A8_UNORM,
      D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS,
      D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES));
   CHECK(create_texture_resource(
      3, D3D12DDI_RT_TEXTURE2D, 64, 64, 2, 2, DXGI_FORMAT_R32_TYPELESS,
      D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL,
      D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES));
   CHECK(create_texture_resource(
      4, D3D12DDI_RT_TEXTURE2D, 64, 64, 2, 2, DXGI_FORMAT_D32_FLOAT,
      D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL,
      D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES));

   /* 二维单层：mip 0 起 4 级，层 0 起 1 层，最小 LOD 1.5。 */
   srv = srv_texture_desc(0, D3D12DDI_RD_TEXTURE2D, (DXGI_FORMAT)format, 0, 4,
                          0, 1, 0, 1.5f);
   for (shader = 0; shader < 2; shader++) {
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 0));
      expect_texture_record(mems[shader], shader, 0, 0, 1.5f);
      expect_texture_view(mems[shader], 0, 0, format, 0, 4, 0, 1);
   }

   /* 二维数组：mip 1 起 2 级，层 1 起 2 层。 */
   srv = srv_texture_desc(0, D3D12DDI_RD_TEXTURE2D, (DXGI_FORMAT)format, 1, 2,
                          1, 2, 0, -2.0f);
   for (shader = 0; shader < 2; shader++) {
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 1));
      expect_texture_record(mems[shader], shader, 1, 0, -2.0f);
      expect_texture_view(mems[shader], 1, 0, format, 1, 2, 1, 2);
   }

   /* 一维：单层与两层。 */
   srv = srv_texture_desc(1, D3D12DDI_RD_TEXTURE1D, (DXGI_FORMAT)format, 1, 1,
                          0, 1, 0, 1.0f);
   for (shader = 0; shader < 2; shader++) {
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 2));
      expect_texture_record(mems[shader], shader, 2, 0, 1.0f);
      expect_texture_view(mems[shader], 2, 0, format, 1, 1, 0, 1);
   }
   srv = srv_texture_desc(1, D3D12DDI_RD_TEXTURE1D, (DXGI_FORMAT)format, 0, 2,
                          0, 2, 0, 1.0f);
   for (shader = 0; shader < 2; shader++) {
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 3));
      expect_texture_record(mems[shader], shader, 3, 0, 1.0f);
      expect_texture_view(mems[shader], 3, 0, format, 0, 2, 0, 2);
   }

   /* 三维：mip 1 起 2 级。三维的采样视图没有 z 范围，层记 0 与 1。 */
   srv = srv_texture_desc(2, D3D12DDI_RD_TEXTURE3D, (DXGI_FORMAT)format, 1, 2,
                          0, 0, 0, 2.0f);
   for (shader = 0; shader < 2; shader++) {
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 4));
      expect_texture_record(mems[shader], shader, 4, 0, 2.0f);
      expect_texture_view(mems[shader], 4, 0, format, 1, 2, 0, 1);
   }

   /* 立方：一个立方（六个面）与两个立方（十二个面）。 */
   srv = srv_texture_desc(0, D3D12DDI_RD_TEXTURECUBE, (DXGI_FORMAT)format, 0,
                          1, 0, 1, 0, 0.0f);
   for (shader = 0; shader < 2; shader++) {
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 5));
      expect_texture_record(mems[shader], shader, 5, 0, 0.0f);
      expect_texture_view(mems[shader], 5, 0, format, 0, 1, 0, 6);
   }
   srv = srv_texture_desc(0, D3D12DDI_RD_TEXTURECUBE, (DXGI_FORMAT)format, 0,
                          1, 0, 2, 0, 0.0f);
   for (shader = 0; shader < 2; shader++) {
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 6));
      expect_texture_record(mems[shader], shader, 6, 0, 0.0f);
      expect_texture_view(mems[shader], 6, 0, format, 0, 1, 0, 12);
   }

   /* 层的末端边界：12 层的资源从第 11 层起 1 层。 */
   srv = srv_texture_desc(0, D3D12DDI_RD_TEXTURE2D, (DXGI_FORMAT)format, 0, 1,
                          11, 1, 0, 0.0f);
   for (shader = 0; shader < 2; shader++) {
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 1));
      expect_texture_record(mems[shader], shader, 1, 0, 0.0f);
      expect_texture_view(mems[shader], 1, 0, format, 0, 1, 11, 1);
   }

   /* 最小 LOD 高过视图最后一级（4 级 mip 的整链视图给 4.0）：这一视图只会取到
    * 视图范围外的级，写空描述并写出字段与定点值（vkd3d-proton 同样写空描述）。 */
   sink_clear();
   srv = srv_texture_desc(0, D3D12DDI_RD_TEXTURE2D, (DXGI_FORMAT)format, 0, 4,
                          0, 1, 0, 4.0f);
   core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                          cpu_at(cpu_mem, 1));
   expect_null_view(cpu_mem, 1);
   CHECK(sink_contains("ResourceMinLODClamp=1024"));

   /* 二维数组的 UAV：存储描述，辅助字节无最小 LOD。 */
   uav = uav_texture_desc(0, D3D12DDI_RD_TEXTURE2D, (DXGI_FORMAT)format, 1,
                          1, 2, 0);
   for (shader = 0; shader < 2; shader++) {
      core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                               cpu_at(mems[shader], 7));
      expect_texture_record(mems[shader], shader, 7, 1, 0.0f);
      expect_texture_view(mems[shader], 7, 1, format, 1, 1, 1, 2);
   }

   /* 一维的 UAV：单层与两层。 */
   uav = uav_texture_desc(1, D3D12DDI_RD_TEXTURE1D, (DXGI_FORMAT)format, 0,
                          0, 1, 0);
   for (shader = 0; shader < 2; shader++) {
      core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                               cpu_at(mems[shader], 2));
      expect_texture_record(mems[shader], shader, 2, 1, 0.0f);
      expect_texture_view(mems[shader], 2, 1, format, 0, 1, 0, 1);
   }
   uav = uav_texture_desc(1, D3D12DDI_RD_TEXTURE1D, (DXGI_FORMAT)format, 0,
                          0, 2, 0);
   for (shader = 0; shader < 2; shader++) {
      core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                               cpu_at(mems[shader], 3));
      expect_texture_record(mems[shader], shader, 3, 1, 0.0f);
      expect_texture_view(mems[shader], 3, 1, format, 0, 1, 0, 2);
   }

   /* 三维的 UAV：视图参数里的层范围是 FirstW 与 WSize。mip 0 的深度是 8，
    * 从第 2 片起 3 片落在范围内。 */
   uav = uav_texture_desc(2, D3D12DDI_RD_TEXTURE3D, (DXGI_FORMAT)format, 0,
                          2, 3, 0);
   for (shader = 0; shader < 2; shader++) {
      core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                               cpu_at(mems[shader], 4));
      expect_texture_record(mems[shader], shader, 4, 1, 0.0f);
      expect_texture_view(mems[shader], 4, 1, format, 0, 1, 2, 3);
   }

   /* 无类型深度资源配 R32_FLOAT 视图：视图参数里的格式是视图格式，图像的
    * pipe 格式取资源格式的深度代表 Z32_FLOAT。 */
   srv = srv_texture_desc(3, D3D12DDI_RD_TEXTURE2D, DXGI_FORMAT_R32_FLOAT, 0,
                          1, 0, 1, 0, 0.0f);
   for (shader = 0; shader < 2; shader++) {
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 5));
      expect_texture_record(mems[shader], shader, 5, 0, 0.0f);
      expect_texture_view(mems[shader], 5, 0,
                          (unsigned)DXGI_FORMAT_R32_FLOAT, 0, 1, 0, 1);
   }
   expect_last_view_pipe(PIPE_FORMAT_Z32_FLOAT, D3D12_IMAGE_ASPECT_DEPTH);

   /* D32_FLOAT 的深度纹理配同格式的采样视图。 */
   srv = srv_texture_desc(4, D3D12DDI_RD_TEXTURE2D, DXGI_FORMAT_D32_FLOAT, 1,
                          1, 1, 1, 0, 0.0f);
   for (shader = 0; shader < 2; shader++) {
      core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                              cpu_at(mems[shader], 6));
      expect_texture_record(mems[shader], shader, 6, 0, 0.0f);
      expect_texture_view(mems[shader], 6, 0,
                          (unsigned)DXGI_FORMAT_D32_FLOAT, 1, 1, 1, 1);
   }
   expect_last_view_pipe(PIPE_FORMAT_Z32_FLOAT, D3D12_IMAGE_ASPECT_DEPTH);

   /* 描述符拷贝：CPU 堆第 0 条的二维 SRV 拷到着色器可见堆第 7 条。记录与
    * 视图参数都与源一致，目的堆第 7 条原来的 UAV 参数被清掉。 */
   CHECK(core_table.pfnCopyDescriptorsSimple != NULL);
   sink_clear();
   core_table.pfnCopyDescriptorsSimple(
      make_device(), 1, cpu_at(gpu_mem, 7), cpu_at(cpu_mem, 0),
      D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   expect_texture_record(gpu_mem, 1, 7, 0, 1.5f);
   expect_texture_view(gpu_mem, 7, 0, format, 0, 4, 0, 1);
   expect_texture_view(cpu_mem, 0, 0, format, 0, 4, 0, 1);

   destroy_texture_resource(4);
   destroy_texture_resource(3);
   destroy_texture_resource(2);
   destroy_texture_resource(1);
   destroy_texture_resource(0);
   close_heaps();
}

/* 纹理视图的拒绝：维度与资源不符、族外格式、mip 与层范围越界、带计数器的
 * 纹理 UAV（纹理 UAV 不读计数器，DDI 的计数器字段与 mip 与层起点共用一段
 * 内存）。拒绝一律写空描述符与空视图参数，并写出对象、字段与取值。 */
static void
case_texture_reject(void)
{
   const unsigned format = (unsigned)DXGI_FORMAT_R8G8B8A8_UNORM;
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 uav;
   uint8_t zeros[24];

   if (!open_heaps())
      return;
   memset(zeros, 0, sizeof(zeros));
   CHECK(create_texture_resource(
      0, D3D12DDI_RT_TEXTURE2D, 64, 64, 12, 4,
      DXGI_FORMAT_R8G8B8A8_UNORM,
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
         D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS,
      D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES));
   CHECK(create_texture_resource(2, D3D12DDI_RT_TEXTURE3D, 32, 32, 8, 3,
                                 DXGI_FORMAT_R8G8B8A8_UNORM, 0,
                                 D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES));

   /* 三维资源用二维视图：维度与资源类型不符。 */
   sink_clear();
   srv = srv_texture_desc(2, D3D12DDI_RD_TEXTURE2D, (DXGI_FORMAT)format, 0, 1,
                          0, 1, 0, 0.0f);
   core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                          cpu_at(cpu_mem, 0));
   expect_record(cpu_mem, 0, 0, 1, 0, 0, zeros);
   expect_null_view(cpu_mem, 0);
   CHECK(sink_contains("ResourceDimension=3"));
   CHECK(sink_contains("does not match the resource's texture type"));

   /* 族外格式：R32_FLOAT 不在 R8G8B8A8 族里。 */
   sink_clear();
   srv = srv_texture_desc(0, D3D12DDI_RD_TEXTURE2D, DXGI_FORMAT_R32_FLOAT, 0, 1,
                          0, 1, 0, 0.0f);
   core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                          cpu_at(cpu_mem, 0));
   expect_record(cpu_mem, 0, 0, 1, 0, 0, zeros);
   expect_null_view(cpu_mem, 0);
   CHECK(sink_contains("Format=41"));
   CHECK(sink_contains("is not in the resource format's family"));

   /* mip 范围越界：MipLevels 4 从 mip 1 起放不进 4 级的链。 */
   sink_clear();
   srv = srv_texture_desc(0, D3D12DDI_RD_TEXTURE2D, (DXGI_FORMAT)format, 1, 4,
                          0, 1, 0, 0.0f);
   core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                          cpu_at(cpu_mem, 0));
   expect_record(cpu_mem, 0, 0, 1, 0, 0, zeros);
   expect_null_view(cpu_mem, 0);
   CHECK(sink_contains("MipLevels=4"));
   CHECK(sink_contains("does not fit in the resource's mip chain"));

   /* 层范围越界：12 层从层 1 起放不进 12 层。 */
   sink_clear();
   srv = srv_texture_desc(0, D3D12DDI_RD_TEXTURE2D, (DXGI_FORMAT)format, 0, 1,
                          1, 12, 0, 0.0f);
   core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                          cpu_at(cpu_mem, 0));
   expect_record(cpu_mem, 0, 0, 1, 0, 0, zeros);
   expect_null_view(cpu_mem, 0);
   CHECK(sink_contains("ArraySize=12"));
   CHECK(sink_contains("does not fit in the resource's array layers"));

   /* 立方维度不能是无序访问视图。 */
   sink_clear();
   uav = uav_texture_desc(0, D3D12DDI_RD_TEXTURECUBE, (DXGI_FORMAT)format, 0,
                          0, 1, 0);
   core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                            cpu_at(cpu_mem, 0));
   expect_record(cpu_mem, 0, 0, 1, 0, 0, zeros);
   expect_null_view(cpu_mem, 0);
   CHECK(sink_contains("ResourceDimension=5"));
   CHECK(sink_contains("a UAV does not have a cube view"));

   /* 带计数器的纹理 UAV：把缓冲那一支的计数器句柄写进联合体，维度仍是二维。
    * 纹理分支不读计数器，那几个字节是 MipSlice 与 FirstArraySlice，因此按
    * mip 范围越界拒绝；日志里没有计数器字段。 */
   sink_clear();
   memset(&uav, 0, sizeof(uav));
   uav.hDrvResource = texture_handle(0);
   uav.Format = (DXGI_FORMAT)format;
   uav.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   uav.Buffer.hDrvCounterResource.pDrvPrivate = (void *)(uintptr_t)0x10000;
   uav.Buffer.FirstElement = 0;
   uav.Buffer.NumElements = 0;
   uav.Buffer.StructureByteStride = 0;
   uav.Buffer.Flags = D3D12DDI_BUFFER_UAV_FLAG_NONE;
   uav.Buffer.CounterOffsetInBytes = 0;
   core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                            cpu_at(cpu_mem, 0));
   expect_record(cpu_mem, 0, 0, 1, 0, 0, zeros);
   expect_null_view(cpu_mem, 0);
   CHECK(sink_contains("MipSlice=65536"));
   CHECK(sink_contains("is not inside the resource's mip chain"));
   CHECK(!sink_contains("CounterOffsetInBytes"));

   destroy_texture_resource(2);
   destroy_texture_resource(0);
   close_heaps();
}

int
main(void)
{
   struct d3d12_device_live_counts live;

   d3d12_log_set_sink(sink_collect, NULL);
   create_device();
   setup_table();
   d3d12_device_live_objects(&dev_mem, &live);
   device_allocations = live.allocations;
   if (!create_buffer()) {
      fprintf(stderr, "FAIL: cannot create the buffer\n");
      fails++;
   } else {
      buffer_allocations = live_allocations();
      CHECK(d3d12_resource_address(
               (const struct d3d12_resource *)resource_mem) ==
            TEST_GPU_ADDRESS);
      case_table();
      case_views();
      case_view_params();
      case_cbv_reject();
      case_bounds();
      case_dimensions();
      case_rtas();
      case_mapping();
      case_flags_and_typed();
      case_typed();
      case_counter();
      case_pointers();
      case_texture_views();
      case_texture_reject();
      destroy_buffer();
      CHECK(live_allocations() == device_allocations);
   }
   d3d12_device_destroy(make_device());

   printf("d3d12_buffer_view_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}

#endif /* D3D12_BVIEW_UNPACK */
