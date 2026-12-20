/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 描述符拷贝的单测（meson test，套件 d3d12，名称 D12-BIND-DCOPY）。
 *
 * 经 d3d12_ddi_area_descriptors 调用两个 _0003 入口。设备用假后端与假运行时
 * 建出。DescriptorHeapsType 取 0～4。
 * 核心层回调版本 0x0062、GPU 号 0xa8670005 是开发板实测，由假后端在建设备时
 * 交回。对象类型 24 在用例里核对。
 *
 * 着色器可见堆会把映射到的内存全部写成 0。缺省的映射哨兵只有一个字节，写下去
 * 会越过它。因此凡是建着色器可见堆的调用，都先打开可写映射。
 */
// 文档：D12-BIND-DCOPY

#include "d3d12_adapter.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_ddi_areas.h"
#include "d3d12_descriptor_copy.h"
#include "d3d12_descriptor_heap.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"

#include "util/crc32.h"

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

static char sink_buf[256 * 1024];
static size_t sink_len;
static SRWLOCK sink_lock = SRWLOCK_INIT;
static char saved_verbose[64];
static int saved_verbose_present;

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
static UINT baseline_allocations;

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
destroy_device(void)
{
   d3d12_device_destroy(make_device());
}

static void
setup_table(void)
{
   struct d3d12_ddi_tables tables;

   memset(&core_table, 0, sizeof(core_table));
   memset(&tables, 0, sizeof(tables));
   tables.device_core = &core_table;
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
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "0");
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_core_alloc_hr(&rt, S_OK);
   d3d12_fake_rt_set_core_deallocate_hr(&rt, S_OK);
   d3d12_fake_backend_fail_memory_import(S_OK);
   d3d12_fake_backend_fail_memory_map(S_OK);
   d3d12_fake_backend_set_import_owned(true);
   sink_reset();
}

static D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001
make_desc(unsigned type, unsigned count, unsigned flags, unsigned node)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc;

   memset(&desc, 0, sizeof(desc));
   desc.Type = (D3D12DDI_DESCRIPTOR_HEAP_TYPE)type;
   desc.NumDescriptors = count;
   desc.Flags = (D3D12DDI_DESCRIPTOR_HEAP_FLAGS)flags;
   desc.NodeMask = node;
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

static struct d3d12_descriptor_heap *
as_heap(unsigned char *mem)
{
   return (struct d3d12_descriptor_heap *)mem;
}

static D3D12DDI_CPU_DESCRIPTOR_HANDLE
cpu_at(unsigned char *mem, uint32_t index)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE cpu;

   memset(&hHeap, 0, sizeof(hHeap));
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

static void
fill_payload(uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES], uint8_t tag)
{
   uint32_t i;

   for (i = 0; i < D3D12_DESCRIPTOR_WRITE_BYTES; i++)
      payload[i] = (uint8_t)(tag + i);
}

static void
write_tag(unsigned char *mem, uint32_t index, uint8_t tag,
          uint8_t out[D3D12_DESCRIPTOR_WRITE_BYTES])
{
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];

   fill_payload(payload, tag);
   if (out != NULL)
      memcpy(out, payload, sizeof(payload));
   CHECK(d3d12_descriptor_write(as_heap(mem), index, payload));
}

static void
expect_cpu(unsigned char *mem, uint32_t index,
           const uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES])
{
   uint8_t *rec = record_at(mem, index);
   uint64_t owner;

   CHECK(memcmp(rec, payload, D3D12_DESCRIPTOR_WRITE_BYTES) == 0);
   memcpy(&owner, rec + 56, 8);
   CHECK(owner == (uint64_t)(uintptr_t)mem);
}

static void
expect_gpu_cbv(unsigned char *mem, uint32_t index,
               const uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES])
{
   uint8_t *hw = (uint8_t *)d3d12_descriptor_heap_hw_cpu(as_heap(mem));
   uint8_t *aux = (uint8_t *)d3d12_descriptor_heap_second_cpu(as_heap(mem));

   CHECK(hw != NULL && aux != NULL);
   CHECK(memcmp(hw + (size_t)index * 32u, payload, 32) == 0);
   CHECK(memcmp(aux + (size_t)index * 32u, payload + 32, 24) == 0);
   CHECK(aux[(size_t)index * 32u + 24u] == 0);
   CHECK(aux[(size_t)index * 32u + 31u] == 0);
}

static void
copy_simple(unsigned type, UINT count, unsigned char *dest, uint32_t dest_index,
            unsigned char *src, uint32_t src_index)
{
   core_table.pfnCopyDescriptorsSimple(
      make_device(), count, cpu_at(dest, dest_index), cpu_at(src, src_index),
      (D3D12DDI_DESCRIPTOR_HEAP_TYPE)type);
}

static void
fill_view(struct d3d12_descriptor_view *view, uint32_t format, uint8_t kind,
          uint8_t flags, uint16_t element_bytes, uint32_t first, uint32_t count)
{
   memset(view, 0, sizeof(*view));
   view->format = format;
   view->kind = kind;
   view->flags = flags;
   view->element_bytes = element_bytes;
   view->first_element = first;
   view->element_count = count;
}

static void
write_view(unsigned char *mem, uint32_t index,
           const struct d3d12_descriptor_view *view)
{
   CHECK(d3d12_descriptor_view_write(as_heap(mem), index, view));
}

static void
expect_view(unsigned char *mem, uint32_t index,
            const struct d3d12_descriptor_view *want)
{
   struct d3d12_descriptor_view got;

   CHECK(d3d12_descriptor_view_read(as_heap(mem), index, &got));
   CHECK(memcmp(&got, want, sizeof(got)) == 0);
}

static void
expect_view_zero(unsigned char *mem, uint32_t index)
{
   struct d3d12_descriptor_view zero;

   memset(&zero, 0, sizeof(zero));
   expect_view(mem, index, &zero);
}

static void
case_table(void)
{
   CHECK(core_table.pfnCopyDescriptors == d3d12_descriptor_copy);
   CHECK(core_table.pfnCopyDescriptorsSimple == d3d12_descriptor_copy_simple);
   CHECK((unsigned)D3D12DDI_HT_DESCRIPTOR_HEAP == 24);
}

static void
case_cpu_to_cpu(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 2, 1, 1);
   unsigned char *src = NULL;
   unsigned char *dest = NULL;
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];
   uint8_t other[D3D12_DESCRIPTOR_WRITE_BYTES];

   prepare();
   CHECK(create_heap(&desc, &src) == S_OK);
   CHECK(create_heap(&desc, &dest) == S_OK);
   write_tag(src, 0, 0x20, payload);
   write_tag(dest, 0, 0x01, NULL);
   write_tag(dest, 1, 0x02, other);
   copy_simple(0, 1, dest, 0, src, 0);
   expect_cpu(dest, 0, payload);
   expect_cpu(dest, 1, other);
   destroy_heap(src);
   destroy_heap(dest);
   CHECK(live_allocations() == baseline_allocations);
}

static void
case_view_params(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 4, 1, 1);
   unsigned char *src = NULL;
   unsigned char *dest = NULL;
   struct d3d12_descriptor_view v[3];
   struct d3d12_descriptor_view keep;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dests[2];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE srcs[2];
   UINT dest_sizes[2];
   UINT src_sizes[2];
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];

   prepare();
   CHECK(create_heap(&desc, &src) == S_OK);
   CHECK(create_heap(&desc, &dest) == S_OK);
   fill_view(&v[0], (uint32_t)DXGI_FORMAT_R32_TYPELESS,
             D3D12_DESCRIPTOR_VIEW_SRV_RAW, 1, 4, 4, 8);
   fill_view(&v[1], (uint32_t)DXGI_FORMAT_UNKNOWN,
             D3D12_DESCRIPTOR_VIEW_UAV_STRUCTURED, 0, 16, 1, 4);
   fill_view(&v[2], (uint32_t)DXGI_FORMAT_R32G32B32A32_FLOAT,
             D3D12_DESCRIPTOR_VIEW_UAV_TYPED, 0, 16, 16, 2);
   fill_view(&keep, (uint32_t)DXGI_FORMAT_R32_FLOAT, D3D12_DESCRIPTOR_VIEW_CBV,
             0, 1, 0, 65536);

   /* 源 0、1 各写一条视图参数。目的先放别的参数，复制之后与源相同；这一段
    * 之外的目的参数不动。 */
   write_tag(src, 0, 0x20, NULL);
   write_tag(src, 1, 0x21, NULL);
   write_view(src, 0, &v[0]);
   write_view(src, 1, &v[1]);
   write_view(dest, 0, &keep);
   write_view(dest, 1, &keep);
   write_view(dest, 2, &keep);
   write_tag(dest, 3, 0x30, payload);
   write_view(dest, 3, &keep);
   copy_simple(0, 2, dest, 0, src, 0);
   expect_view(dest, 0, &v[0]);
   expect_view(dest, 1, &v[1]);
   expect_view(dest, 2, &keep);
   expect_view(dest, 3, &keep);

   /* 源写成空视图时，目的原来的非空参数清成 0。 */
   write_view(src, 2, NULL);
   write_view(dest, 0, &keep);
   copy_simple(0, 1, dest, 0, src, 2);
   expect_view_zero(dest, 0);

   /* 两个区间按描述符先后配对，参数跟着各自的源描述符。 */
   write_view(src, 0, &v[0]);
   write_view(src, 2, &v[2]);
   dests[0] = cpu_at(dest, 1);
   dests[1] = cpu_at(dest, 2);
   dest_sizes[0] = 1;
   dest_sizes[1] = 1;
   srcs[0] = cpu_at(src, 0);
   srcs[1] = cpu_at(src, 2);
   src_sizes[0] = 1;
   src_sizes[1] = 1;
   core_table.pfnCopyDescriptors(make_device(), 2, dests, dest_sizes, 2, srcs,
                                 src_sizes,
                                 D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   expect_view(dest, 1, &v[0]);
   expect_view(dest, 2, &v[2]);
   expect_view(dest, 3, &keep);

   destroy_heap(src);
   destroy_heap(dest);
   CHECK(live_allocations() == baseline_allocations);
}

static void
case_cpu_to_shader(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 cpu = make_desc(0, 2, 1, 1);
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 gpu = make_desc(0, 2, 2, 1);
   unsigned char *src = NULL;
   unsigned char *dest = NULL;
   uint8_t a[D3D12_DESCRIPTOR_WRITE_BYTES];
   uint8_t b[D3D12_DESCRIPTOR_WRITE_BYTES];

   prepare();
   CHECK(create_heap(&cpu, &src) == S_OK);
   CHECK(create_heap(&gpu, &dest) == S_OK);
   write_tag(src, 0, 0x30, a);
   write_tag(src, 1, 0x50, b);
   copy_simple(0, 2, dest, 0, src, 0);
   expect_cpu(dest, 0, a);
   expect_cpu(dest, 1, b);
   expect_gpu_cbv(dest, 0, a);
   expect_gpu_cbv(dest, 1, b);
   destroy_heap(src);
   destroy_heap(dest);
   CHECK(live_allocations() == baseline_allocations);
}

static void
case_shader_to_cpu(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 gpu = make_desc(0, 1, 2, 1);
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 cpu = make_desc(0, 1, 1, 1);
   unsigned char *src = NULL;
   unsigned char *dest = NULL;
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];
   uint8_t *hw;

   prepare();
   CHECK(create_heap(&gpu, &src) == S_OK);
   CHECK(create_heap(&cpu, &dest) == S_OK);
   write_tag(src, 0, 0x40, payload);
   hw = (uint8_t *)d3d12_descriptor_heap_hw_cpu(as_heap(src));
   CHECK(hw != NULL);
   CHECK(hw != record_at(src, 0));
   /* GPU 内存是写合并的。改它不应进入目的记录。 */
   hw[0] = (uint8_t)(payload[0] ^ 0xFFu);
   copy_simple(0, 1, dest, 0, src, 0);
   expect_cpu(dest, 0, payload);
   CHECK(record_at(dest, 0)[0] != hw[0]);
   destroy_heap(src);
   destroy_heap(dest);
   CHECK(live_allocations() == baseline_allocations);
}

static void
case_empty_sizes(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 4, 1, 1);
   unsigned char *src = NULL;
   unsigned char *dest = NULL;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dests[3];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE srcs[3];
   uint8_t payload[3][D3D12_DESCRIPTOR_WRITE_BYTES];
   uint8_t keep[D3D12_DESCRIPTOR_WRITE_BYTES];
   unsigned i;

   prepare();
   CHECK(create_heap(&desc, &src) == S_OK);
   CHECK(create_heap(&desc, &dest) == S_OK);
   for (i = 0; i < 3; i++) {
      write_tag(src, i, (uint8_t)(0x60 + i * 4u), payload[i]);
      dests[i] = cpu_at(dest, i);
      srcs[i] = cpu_at(src, i);
   }
   write_tag(dest, 3, 0x0E, keep);
   core_table.pfnCopyDescriptors(make_device(), 3, dests, NULL, 3, srcs, NULL,
                                 D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   for (i = 0; i < 3; i++)
      expect_cpu(dest, i, payload[i]);
   expect_cpu(dest, 3, keep);
   destroy_heap(src);
   destroy_heap(dest);
}

/* 目的区间长度 3、2，源区间长度 1、4。两边合计都是 5，按描述符先后配对。 */
static void
case_split_ranges(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 6, 1, 1);
   unsigned char *src = NULL;
   unsigned char *dest = NULL;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dests[2];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE srcs[2];
   UINT dest_sizes[2];
   UINT src_sizes[2];
   uint8_t payload[5][D3D12_DESCRIPTOR_WRITE_BYTES];
   uint8_t keep[D3D12_DESCRIPTOR_WRITE_BYTES];
   unsigned i;

   prepare();
   CHECK(create_heap(&desc, &src) == S_OK);
   CHECK(create_heap(&desc, &dest) == S_OK);
   for (i = 0; i < 5; i++)
      write_tag(src, i, (uint8_t)(0xA0 + i * 3u), payload[i]);
   write_tag(dest, 5, 0x11, keep);
   dests[0] = cpu_at(dest, 0);
   dests[1] = cpu_at(dest, 3);
   dest_sizes[0] = 3;
   dest_sizes[1] = 2;
   srcs[0] = cpu_at(src, 0);
   srcs[1] = cpu_at(src, 1);
   src_sizes[0] = 1;
   src_sizes[1] = 4;
   core_table.pfnCopyDescriptors(make_device(), 2, dests, dest_sizes, 2, srcs,
                                 src_sizes,
                                 D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   for (i = 0; i < 5; i++)
      expect_cpu(dest, i, payload[i]);
   expect_cpu(dest, 5, keep);
   CHECK(!sink_contains("does not equal source descriptor count"));
   destroy_heap(src);
   destroy_heap(dest);
}

static void
case_zero(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 1, 1, 1);
   unsigned char *src = NULL;
   unsigned char *dest = NULL;
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];

   prepare();
   CHECK(create_heap(&desc, &src) == S_OK);
   CHECK(create_heap(&desc, &dest) == S_OK);
   write_tag(src, 0, 0x21, NULL);
   write_tag(dest, 0, 0x22, payload);
   copy_simple(0, 0, dest, 0, src, 0);
   expect_cpu(dest, 0, payload);
   core_table.pfnCopyDescriptors(make_device(), 0, NULL, NULL, 0, NULL, NULL,
                                 D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   expect_cpu(dest, 0, payload);
   destroy_heap(src);
   destroy_heap(dest);
}

static void
case_type_mismatch(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 cbv = make_desc(0, 2, 1, 1);
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 sampler = make_desc(1, 1, 1, 1);
   unsigned char *dest = NULL;
   unsigned char *src = NULL;
   unsigned char *bad = NULL;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dests[2];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE srcs[2];
   uint8_t keep[D3D12_DESCRIPTOR_WRITE_BYTES];
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];

   prepare();
   CHECK(create_heap(&cbv, &dest) == S_OK);
   CHECK(create_heap(&cbv, &src) == S_OK);
   CHECK(create_heap(&sampler, &bad) == S_OK);
   write_tag(dest, 0, 0x31, keep);
   write_tag(src, 1, 0x32, payload);
   dests[0] = cpu_at(dest, 0);
   dests[1] = cpu_at(dest, 1);
   srcs[0] = cpu_at(bad, 0);
   srcs[1] = cpu_at(src, 1);
   core_table.pfnCopyDescriptors(make_device(), 2, dests, NULL, 2, srcs, NULL,
                                 D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   expect_cpu(dest, 0, keep);
   expect_cpu(dest, 1, payload);
   CHECK(sink_contains("does not match DescriptorHeapsType CBV_SRV_UAV"));
   CHECK(sink_contains("type SAMPLER"));
   CHECK(sink_contains("src range 0"));
   CHECK(sink_contains("range pair is skipped"));
   destroy_heap(dest);
   destroy_heap(src);
   destroy_heap(bad);
}

static void
case_not_a_heap(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 2, 1, 1);
   unsigned char *dest = NULL;
   unsigned char *src = NULL;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dests[2];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE srcs[2];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE zero;
   uint8_t blank[64];
   uint8_t keep[D3D12_DESCRIPTOR_WRITE_BYTES];
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];

   prepare();
   CHECK(create_heap(&desc, &dest) == S_OK);
   CHECK(create_heap(&desc, &src) == S_OK);
   write_tag(dest, 0, 0x41, keep);
   write_tag(src, 0, 0x42, NULL);
   memset(&zero, 0, sizeof(zero));
   core_table.pfnCopyDescriptorsSimple(
      make_device(), 1, zero, cpu_at(src, 0),
      D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   expect_cpu(dest, 0, keep);
   CHECK(sink_contains("descriptor handle 0x0 does not belong to a heap"));
   CHECK(sink_contains("range pair is skipped"));

   sink_reset();
   write_tag(dest, 0, 0x43, keep);
   write_tag(src, 1, 0x44, payload);
   memset(blank, 0, sizeof(blank));
   dests[0] = cpu_at(dest, 0);
   dests[1] = cpu_at(dest, 1);
   srcs[0].ptr = (SIZE_T)(uintptr_t)blank;
   srcs[1] = cpu_at(src, 1);
   core_table.pfnCopyDescriptors(make_device(), 2, dests, NULL, 2, srcs, NULL,
                                 D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   expect_cpu(dest, 0, keep);
   expect_cpu(dest, 1, payload);
   CHECK(sink_contains("does not belong to a heap"));
   CHECK(sink_contains("src range 0"));
   destroy_heap(dest);
   destroy_heap(src);
}

static void
case_past_end(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 4, 1, 1);
   unsigned char *dest = NULL;
   unsigned char *src = NULL;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dests[2];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE srcs[2];
   UINT dest_sizes[2];
   UINT src_sizes[2];
   uint8_t keep[D3D12_DESCRIPTOR_WRITE_BYTES];
   uint8_t tail[D3D12_DESCRIPTOR_WRITE_BYTES];
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];
   unsigned i;

   prepare();
   CHECK(create_heap(&desc, &dest) == S_OK);
   CHECK(create_heap(&desc, &src) == S_OK);
   for (i = 0; i < 4; i++)
      write_tag(dest, i, 0x51, keep);
   write_tag(src, 0, 0x52, NULL);
   write_tag(src, 3, 0x53, payload);
   write_tag(dest, 2, 0x54, tail);
   dests[0] = cpu_at(dest, 2);
   dests[1] = cpu_at(dest, 0);
   dest_sizes[0] = 3;
   dest_sizes[1] = 1;
   srcs[0] = cpu_at(src, 0);
   srcs[1] = cpu_at(src, 3);
   src_sizes[0] = 3;
   src_sizes[1] = 1;
   core_table.pfnCopyDescriptors(make_device(), 2, dests, dest_sizes, 2, srcs,
                                 src_sizes,
                                 D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   expect_cpu(dest, 0, payload);
   expect_cpu(dest, 2, tail);
   expect_cpu(dest, 3, keep);
   CHECK(sink_contains("extends past count 4"));
   CHECK(sink_contains("dest range 0"));
   CHECK(sink_contains("range pair is skipped"));
   destroy_heap(dest);
   destroy_heap(src);
}

static void
case_unequal(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 dest_desc = make_desc(0, 2, 1, 1);
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 src_desc = make_desc(0, 5, 1, 1);
   unsigned char *dest = NULL;
   unsigned char *src = NULL;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dests[1];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE srcs[1];
   UINT dest_sizes[1];
   UINT src_sizes[1];
   uint8_t payload[2][D3D12_DESCRIPTOR_WRITE_BYTES];
   unsigned i;

   prepare();
   CHECK(create_heap(&dest_desc, &dest) == S_OK);
   CHECK(create_heap(&src_desc, &src) == S_OK);
   for (i = 0; i < 2; i++)
      write_tag(src, i, (uint8_t)(0x70 + i), payload[i]);
   write_tag(src, 4, 0x7F, NULL);
   dests[0] = cpu_at(dest, 0);
   srcs[0] = cpu_at(src, 0);
   dest_sizes[0] = 2;
   src_sizes[0] = 5;
   core_table.pfnCopyDescriptors(make_device(), 1, dests, dest_sizes, 1, srcs,
                                 src_sizes,
                                 D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   core_table.pfnCopyDescriptors(make_device(), 1, dests, dest_sizes, 1, srcs,
                                 src_sizes,
                                 D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   expect_cpu(dest, 0, payload[0]);
   expect_cpu(dest, 1, payload[1]);
   CHECK(sink_count("does not equal source descriptor count") == 1);
   CHECK(sink_contains("dest descriptor count 2"));
   CHECK(sink_contains("source descriptor count 5"));
   CHECK(sink_contains("copy 2"));
   d3d12_log_summary("copy-test");
   CHECK(sink_contains("pfnCopyDescriptors:count x2"));
   destroy_heap(dest);
   destroy_heap(src);
}

static void
case_four_types(void)
{
   static const unsigned types[] = {0, 1, 2, 3};
   unsigned t;

   prepare();
   for (t = 0; t < 4; t++) {
      D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(types[t], 1, 1,
                                                                1);
      unsigned char *src = NULL;
      unsigned char *dest = NULL;
      uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];

      CHECK(create_heap(&desc, &src) == S_OK);
      CHECK(create_heap(&desc, &dest) == S_OK);
      write_tag(src, 0, (uint8_t)(0x80 + t), payload);
      copy_simple(types[t], 1, dest, 0, src, 0);
      expect_cpu(dest, 0, payload);
      destroy_heap(src);
      destroy_heap(dest);
   }
}

static void
case_bad_type_and_null(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 1, 1, 1);
   unsigned char *src = NULL;
   unsigned char *dest = NULL;
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE srcs[1];

   prepare();
   CHECK(create_heap(&desc, &src) == S_OK);
   CHECK(create_heap(&desc, &dest) == S_OK);
   write_tag(src, 0, 0x90, NULL);
   write_tag(dest, 0, 0x91, payload);
   copy_simple(4, 1, dest, 0, src, 0);
   expect_cpu(dest, 0, payload);
   CHECK(sink_contains("DescriptorHeapsType 4 is not 0, 1, 2 or 3"));

   sink_reset();
   srcs[0] = cpu_at(src, 0);
   core_table.pfnCopyDescriptors(make_device(), 1, NULL, NULL, 1, srcs, NULL,
                                 D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   expect_cpu(dest, 0, payload);
   CHECK(sink_contains("pDestDescriptorRangeStarts is NULL"));
   CHECK(sink_contains("NumDestDescriptorRanges=1"));

   sink_reset();
   core_table.pfnCopyDescriptors(make_device(), 1, srcs, NULL, 1, NULL, NULL,
                                 D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   CHECK(sink_contains("pSrcDescriptorRangeStarts is NULL"));
   CHECK(sink_contains("NumSrcDescriptorRanges=1"));
   destroy_heap(src);
   destroy_heap(dest);
}

static void
case_sampler_shader(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 cpu = make_desc(1, 1, 1, 1);
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 gpu = make_desc(1, 1, 2, 1);
   unsigned char *src = NULL;
   unsigned char *dest = NULL;
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];
   uint8_t *hw;
   uint8_t *reserved;

   prepare();
   CHECK(create_heap(&cpu, &src) == S_OK);
   CHECK(create_heap(&gpu, &dest) == S_OK);
   reserved = (uint8_t *)d3d12_descriptor_heap_second_cpu(as_heap(dest));
   CHECK(reserved != NULL);
   memset(reserved, 0x5A, 32);
   write_tag(src, 0, 0xB0, payload);
   copy_simple(1, 1, dest, 0, src, 0);
   expect_cpu(dest, 0, payload);
   hw = (uint8_t *)d3d12_descriptor_heap_hw_cpu(as_heap(dest));
   CHECK(hw != NULL);
   CHECK(memcmp(hw, payload, 32) == 0);
   CHECK(reserved[0] == 0x5A && reserved[31] == 0x5A);
   destroy_heap(src);
   destroy_heap(dest);
   CHECK(live_allocations() == baseline_allocations);
}

static int
crc_line_matches(uint32_t expect)
{
   char local[sizeof(sink_buf)];
   const char *p;
   unsigned src_crc;
   unsigned dest_crc;

   AcquireSRWLockExclusive(&sink_lock);
   memcpy(local, sink_buf, sink_len + 1);
   ReleaseSRWLockExclusive(&sink_lock);
   p = strstr(local, "source crc 0x");
   if (p == NULL)
      return 0;
   if (sscanf(p, "source crc 0x%x, dest crc 0x%x", &src_crc, &dest_crc) != 2)
      return 0;
   return src_crc == dest_crc && src_crc == expect;
}

static void
case_verbose_crc(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 1, 1, 1);
   unsigned char *src = NULL;
   unsigned char *dest = NULL;
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];

   prepare();
   CHECK(create_heap(&desc, &src) == S_OK);
   CHECK(create_heap(&desc, &dest) == S_OK);
   write_tag(src, 0, 0xC0, payload);
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1");
   sink_reset();
   copy_simple(0, 1, dest, 0, src, 0);
   CHECK(sink_contains("pfnCopyDescriptorsSimple: copied 1 descriptors"));
   CHECK(sink_contains("type CBV_SRV_UAV"));
   CHECK(sink_contains("ranges 1/1"));
   CHECK(crc_line_matches(util_hash_crc32(payload, D3D12_DESCRIPTOR_WRITE_BYTES)));
   expect_cpu(dest, 0, payload);

   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "0");
   sink_reset();
   copy_simple(0, 1, dest, 0, src, 0);
   CHECK(sink_count("source crc") == 0);
   destroy_heap(src);
   destroy_heap(dest);
}

struct copy_thread_arg {
   unsigned char *dest;
   unsigned char *src;
   uint32_t index;
   volatile LONG *bad;
};

static DWORD WINAPI
copy_thread(LPVOID param)
{
   struct copy_thread_arg *arg = (struct copy_thread_arg *)param;
   int i;

   for (i = 0; i < 1000; i++) {
      core_table.pfnCopyDescriptorsSimple(
         make_device(), 1, cpu_at(arg->dest, arg->index),
         cpu_at(arg->src, arg->index),
         D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   }
   (void)arg->bad;
   return 0;
}

static void
case_threads(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 cpu = make_desc(0, 2, 1, 1);
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 gpu = make_desc(0, 2, 2, 1);
   unsigned char *src = NULL;
   unsigned char *dest = NULL;
   struct copy_thread_arg args[2];
   HANDLE threads[2];
   volatile LONG bad = 0;
   uint8_t payload[2][D3D12_DESCRIPTOR_WRITE_BYTES];
   int side;

   prepare();
   CHECK(create_heap(&cpu, &src) == S_OK);
   CHECK(create_heap(&gpu, &dest) == S_OK);
   write_tag(src, 0, 0x10, payload[0]);
   write_tag(src, 1, 0x90, payload[1]);
   memset(args, 0, sizeof(args));
   for (side = 0; side < 2; side++) {
      args[side].dest = dest;
      args[side].src = src;
      args[side].index = (uint32_t)side;
      args[side].bad = &bad;
      threads[side] = CreateThread(NULL, 0, copy_thread, &args[side], 0, NULL);
      CHECK(threads[side] != NULL);
   }
   for (side = 0; side < 2; side++) {
      if (threads[side] != NULL) {
         WaitForSingleObject(threads[side], INFINITE);
         CloseHandle(threads[side]);
      }
   }
   CHECK(bad == 0);
   expect_cpu(dest, 0, payload[0]);
   expect_cpu(dest, 1, payload[1]);
   expect_gpu_cbv(dest, 0, payload[0]);
   expect_gpu_cbv(dest, 1, payload[1]);
   destroy_heap(src);
   destroy_heap(dest);
   CHECK(live_allocations() == baseline_allocations);
}

int
main(void)
{
   struct d3d12_device_live_counts live;
   DWORD n;

   n = GetEnvironmentVariableA("RK_D3D12_VERBOSE", saved_verbose,
                               sizeof(saved_verbose));
   saved_verbose_present = (n > 0 && n < sizeof(saved_verbose));

   d3d12_log_set_sink(sink_collect, NULL);
   create_device();
   d3d12_device_live_objects(&dev_mem, &live);
   baseline_allocations = live.allocations;
   setup_table();

   case_table();
   case_cpu_to_cpu();
   case_view_params();
   case_cpu_to_shader();
   case_shader_to_cpu();
   case_empty_sizes();
   case_split_ranges();
   case_zero();
   case_type_mismatch();
   case_not_a_heap();
   case_past_end();
   case_unequal();
   case_four_types();
   case_bad_type_and_null();
   case_sampler_shader();
   case_verbose_crc();
   case_threads();

   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0"));
   CHECK(d3d12_device_live_count() == 0);
   d3d12_log_set_sink(NULL, NULL);
   if (saved_verbose_present)
      SetEnvironmentVariableA("RK_D3D12_VERBOSE", saved_verbose);
   else
      SetEnvironmentVariableA("RK_D3D12_VERBOSE", NULL);

   printf("d3d12_descriptor_copy_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
