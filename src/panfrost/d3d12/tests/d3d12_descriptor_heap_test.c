/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 描述符堆对象的单测（meson test，套件 d3d12，名称 D12-BIND-DHEAP (object)）。
 *
 * 设备用假后端与假运行时建出。Type、Flags、NodeMask、NumDescriptors
 * 按头文件的取值与未定取值输入。核心层回调版本
 * 0x0062、GPU 号 0xa8670005、分配句柄 0x40000740、地址堆起点 0x102000000 是
 * 开发板实测：前两项由假后端在建设备时交回，后两项是假运行时与可写映射的起点。
 * 对象类型 24 在用例里核对。
 *
 * 着色器可见堆会把映射到的内存全部写成 0。缺省的映射哨兵只有一个字节，写下去
 * 会越过它。因此凡是可能建出着色器可见堆的调用，都先打开可写映射。
 *
 * GPU 句柄是 (堆序号 << 32) | (下标 × 64)，序号由设备发出、建堆时取、拆堆时归还。
 * 在用过的设备上用例不假定序号的取值，只核两块堆的序号不同、下标换算与序号复用；
 * case_board_gpu_start 先重建设备，序号从 1 起发，再按开发板实测的建堆行核起点。
 */
// 文档：D12-BIND-DHEAP

#include "d3d12_adapter.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_ddi_areas.h"
#include "d3d12_descriptor_heap.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"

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
static unsigned char reject_mem[8192];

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

static int
count_core(const char *name)
{
   int i;
   int n = 0;
   int total = d3d12_fake_rt_allocation_count(&rt);

   for (i = 0; i < total; i++) {
      const struct d3d12_fake_rt_allocation *rec =
         d3d12_fake_rt_allocation(&rt, i);

      if (rec != NULL && strcmp(rec->name, name) == 0)
         n++;
   }
   return n;
}

static void
prepare(void)
{
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_core_alloc_hr(&rt, S_OK);
   d3d12_fake_rt_set_core_deallocate_hr(&rt, S_OK);
   d3d12_fake_backend_fail_memory_import(S_OK);
   d3d12_fake_backend_fail_memory_map(S_OK);
   d3d12_fake_backend_fail_heap_set_create(0, S_OK);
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

static int
is_shader(const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc)
{
   return desc != NULL &&
          (desc->Flags & D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) != 0;
}

static void
arm_mapping(const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc)
{
   if (is_shader(desc))
      d3d12_fake_backend_set_writable_mapping(1);
}

static HRESULT
create_heap(const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc,
            unsigned char **out_mem)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   SIZE_T bytes;
   HRESULT hr;

   *out_mem = NULL;
   arm_mapping(desc);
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

static HRESULT
create_reject(const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;

   arm_mapping(desc);
   memset(reject_mem, 0, sizeof(reject_mem));
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = reject_mem;
   return core_table.pfnCreateDescriptorHeap(make_device(), desc, hHeap);
}

static const struct d3d12_descriptor_heap *
as_heap(const unsigned char *mem)
{
   return (const struct d3d12_descriptor_heap *)mem;
}

static void
case_table(void)
{
   CHECK(core_table.pfnCalcPrivateDescriptorHeapSize != NULL);
   CHECK(core_table.pfnCreateDescriptorHeap != NULL);
   CHECK(core_table.pfnDestroyDescriptorHeap != NULL);
   CHECK(core_table.pfnGetDescriptorSizeInBytes != NULL);
   CHECK(core_table.pfnGetCPUDescriptorHandleForHeapStart != NULL);
   CHECK(core_table.pfnGetGPUDescriptorHandleForHeapStart != NULL);
   /* 三个缓冲视图入口、采样器、渲染目标视图与深度模板视图都已装上。 */
   CHECK(core_table.pfnCreateConstantBufferView != NULL);
   CHECK(core_table.pfnCreateShaderResourceView != NULL);
   CHECK(core_table.pfnCreateUnorderedAccessView != NULL);
   CHECK(core_table.pfnCreateSampler != NULL);
   CHECK(core_table.pfnCreateRenderTargetView != NULL);
   CHECK(core_table.pfnCreateDepthStencilView != NULL);
   CHECK(core_table.pfnCopyDescriptors != NULL);
   CHECK(core_table.pfnCopyDescriptorsSimple != NULL);
   CHECK((unsigned)D3D12DDI_HT_DESCRIPTOR_HEAP == 24);
}

static void
case_increment_and_calc(void)
{
   static const unsigned types[] = {0, 1, 2, 3, 4, 0xFFFFFFFFu};
   static const unsigned flags[] = {0, 1, 2, 3, 4};
   static const unsigned nodes[] = {0, 1, 2};
   static const unsigned counts[] = {0, 1, 2048, 2049, 4080, 4081, 1000000,
                                     1000001, 0xFFFFFFFFu};
   unsigned i;

   prepare();
   for (i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
      UINT got = core_table.pfnGetDescriptorSizeInBytes(
         make_device(), (D3D12DDI_DESCRIPTOR_HEAP_TYPE)types[i]);

      if (types[i] <= 3)
         CHECK(got == 64);
      else
         CHECK(got == 0);
   }
   CHECK(sink_contains("type 4 is not 0, 1, 2 or 3"));

   for (i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) {
      unsigned t;
      unsigned n;

      for (t = 0; t < 4; t++) {
         for (n = 0; n < sizeof(nodes) / sizeof(nodes[0]); n++) {
            unsigned c;
            for (c = 0; c < sizeof(counts) / sizeof(counts[0]); c++) {
               D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc =
                  make_desc(t, counts[c], flags[i], nodes[n]);
               SIZE_T bytes = core_table.pfnCalcPrivateDescriptorHeapSize(
                  make_device(), &desc);
               int shader = (flags[i] & 2) != 0;
               int ok = t <= 3 && (flags[i] & ~3u) == 0 && counts[c] != 0 &&
                        (nodes[n] == 0 || nodes[n] == 1) &&
                        !(shader && (t == 2 || t == 3)) &&
                        !(shader && t == 0 && counts[c] > 1000000) &&
                        !(shader && t == 1 && counts[c] > 4080);

               /* 私有内存放不进 SIZE_T 时也返回 0：32 位下 0xFFFFFFFF 条记录
                * （每条 80 字节）超出 4 GiB。 */
               int fits = (uint64_t)counts[c] * 80u <= (uint64_t)SIZE_MAX;

               if (ok && fits)
                  CHECK(bytes != 0);
               else
                  CHECK(bytes == 0);
            }
         }
      }
   }

   {
      D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 one =
         make_desc(0, 1, 0, 1);
      D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 big =
         make_desc(0, 0xFFFFFFFFu, 0, 1);
      D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 view =
         make_desc(0, 1000000, 2, 1);
      D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 view_one =
         make_desc(0, 1, 2, 1);
      SIZE_T b1 = core_table.pfnCalcPrivateDescriptorHeapSize(make_device(),
                                                               &one);
      SIZE_T bbig = core_table.pfnCalcPrivateDescriptorHeapSize(make_device(),
                                                                 &big);
      SIZE_T bv = core_table.pfnCalcPrivateDescriptorHeapSize(make_device(),
                                                               &view);
      SIZE_T bv1 = core_table.pfnCalcPrivateDescriptorHeapSize(make_device(),
                                                                &view_one);

      CHECK(b1 >= 80);
#if SIZE_MAX > 0xFFFFFFFFu
      CHECK(bbig == b1 + ((SIZE_T)0xFFFFFFFFu - 1u) * 80u);
#else
      /* 32 位 SIZE_T：0xFFFFFFFF 条记录的私有内存超出 SIZE_T，入口返回 0。 */
      CHECK(bbig == 0);
#endif
      CHECK(bv1 > b1);
      CHECK(bv == bv1 + (1000000u - 1u) * 80u);
      CHECK(core_table.pfnCalcPrivateDescriptorHeapSize(make_device(),
                                                         NULL) == 0);
   }
}

static void
case_cpu_log_once(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 1, 1, 1);
   unsigned char *a = NULL;
   unsigned char *b = NULL;
   int verbose;
   int n1;
   int n2;

   prepare();
   verbose = d3d12_log_verbose_enabled();
   CHECK(create_heap(&desc, &a) == S_OK);
   n1 = sink_count("pfnCreateDescriptorHeap: descriptor heap");
   CHECK(n1 >= 1);
   CHECK(create_heap(&desc, &b) == S_OK);
   n2 = sink_count("pfnCreateDescriptorHeap: descriptor heap");
   if (verbose)
      CHECK(n2 == n1 + 1);
   else
      CHECK(n2 == n1);
   destroy_heap(a);
   destroy_heap(b);
   CHECK(live_allocations() == baseline_allocations);
}

/* 开发板实测的两块着色器可见 CBV_SRV_UAV 堆与一块 CPU 侧 RTV 堆：私有内存
 * 字节数、记录区相对对象起点的偏移、句柄起点的下标换算与所属堆解析。
 *
 * 实测值（两块样例进程各一块 CBV_SRV_UAV 堆、hello 另有一块 RTV 堆）：
 * hello 的 CBV_SRV_UAV 堆对象 0x27268881CC0、cpu start 0x27268881eb0、1 个
 * 描述符、flags 0x3、node mask 0x1、gpu start 0x1fff90000；lighting 的
 * CBV_SRV_UAV 堆对象 0x1D19FFA0D20、cpu start 0x1d19ffa0f10、3 个描述符；
 * hello 的 RTV 堆对象 0x272681CC160、cpu start 0x272681cc210、3 个描述符、
 * flags 0x1。两个着色器可见堆的对象到 cpu start 都差 0x1F0，RTV 堆差 0xB0。
 *
 * 对象头里有指针，32 位进程的偏移更小，32 位构建改用 x86 进程的实测（探针
 * -tex）：tex_minlod 的 CBV_SRV_UAV 堆对象 0C78AC60、cpu start 0xc78adf0、12 个
 * 描述符、flags 0x3；子测试开头的 CBV_SRV_UAV 堆对象 02DD3240、cpu start
 * 0x2dd33d0、13 个描述符、flags 0x3；同处的 RTV 堆对象 02DD3DF8、cpu start
 * 0x2dd3e88、5 个描述符、flags 0x1。着色器可见堆差 0x190，RTV 堆差 0x90。
 *
 * 守护的性质：私有内存按"记录区之前的对象头 + 个数 × 64 + 个数 × 16"算出
 * （着色器可见堆的对象头另含内嵌堆），记录区与视图参数区整段落在这一块之内、
 * 最后一条记录的 56～63 字节是堆对象地址；CPU 句柄起于记录区起点，下标按 64
 * 换算，越界、不是 64 的整数倍、类型不符与空句柄都解析不到堆。 */
static void
case_board_heaps(void)
{
   static const struct {
      unsigned type;
      unsigned count;
      unsigned flags;
      unsigned node;
      size_t bytes;
      uintptr_t records_offset;
   } board[] = {
#if UINTPTR_MAX > 0xFFFFFFFFu
      {0, 1, 3, 1, 576u, 0x1F0u}, /* hello 的 CBV_SRV_UAV 堆 */
      {0, 3, 3, 1, 736u, 0x1F0u}, /* lighting 的 CBV_SRV_UAV 堆 */
      {2, 3, 1, 1, 416u, 0xB0u},  /* hello 的 RTV 堆 */
#else
      {0, 12, 3, 1, 1360u, 0x190u}, /* tex_minlod 的 CBV_SRV_UAV 堆 */
      {0, 13, 3, 1, 1440u, 0x190u}, /* -tex 开头的 CBV_SRV_UAV 堆 */
      {2, 5, 1, 1, 544u, 0x90u},    /* -tex 开头的 RTV 堆 */
#endif
   };
   unsigned char *mem[3];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE cpu[3];
   struct d3d12_descriptor_view view;
   uint32_t index;
   unsigned i;
   unsigned d;

   prepare();
   for (i = 0; i < 3; i++) {
      D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc =
         make_desc(board[i].type, board[i].count, board[i].flags,
                   board[i].node);
      D3D12DDI_HDESCRIPTORHEAP hHeap;
      SIZE_T bytes;

      mem[i] = NULL;
      memset(&cpu[i], 0, sizeof(cpu[i]));
      bytes = core_table.pfnCalcPrivateDescriptorHeapSize(make_device(),
                                                           &desc);
      CHECK(bytes == board[i].bytes);
      CHECK(create_heap(&desc, &mem[i]) == S_OK);
      if (mem[i] == NULL)
         continue;

      memset(&hHeap, 0, sizeof(hHeap));
      hHeap.pDrvPrivate = mem[i];
      cpu[i] = core_table.pfnGetCPUDescriptorHandleForHeapStart(make_device(),
                                                                hHeap);
      CHECK((uintptr_t)cpu[i].ptr - (uintptr_t)mem[i] ==
            board[i].records_offset);

      /* 整段落在这一块之内：最后一条记录的所属堆字段仍是对象地址，最后一条
       * 视图参数读得出来，块内最后一个字节可读（视图参数区以清零写到这里）。 */
      CHECK(d3d12_descriptor_record_owner(
               mem[i] + board[i].records_offset +
                  (size_t)(board[i].count - 1u) *
                     D3D12_DESCRIPTOR_RECORD_BYTES) ==
            (uint64_t)(uintptr_t)mem[i]);
      CHECK(d3d12_descriptor_view_read(
               (const struct d3d12_descriptor_heap *)mem[i],
               board[i].count - 1u, &view));
      CHECK(mem[i][board[i].bytes - 1u] == 0);
   }

   /* 两块 CBV_SRV_UAV 堆同时存在，句柄按起点加下标换算，各自解析到自己那块，
    * 不串到另一块。 */
   for (d = 0; d < 2; d++) {
      for (i = 0; i < board[d].count; i++) {
         D3D12DDI_CPU_DESCRIPTOR_HANDLE handle = cpu[d];

         handle.ptr += (size_t)i * D3D12_DESCRIPTOR_INCREMENT_BYTES;
         index = 0xFFFFFFFFu;
         CHECK(d3d12_descriptor_heap_from_cpu_handle(
                  handle, D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                  &index) == (struct d3d12_descriptor_heap *)mem[d]);
         CHECK(index == i);
      }
   }

   /* 解析不到堆的取值：越过记录区的下标、不是 64 的整数倍、类型不符、空句柄，
    * 下标指针为空。没解析到时下标不写。
    *
    * 前两例要读句柄 +0x38 处的 8 字节，1 个与 3 个描述符的堆上这一读会越过私有
    * 内存（记录区之后只有 16 或 48 字节的视图参数）；用例因此另建一块 4 个描述符
    * 的 CPU 侧堆做这两例：4 条记录之后还有 64 字节视图参数，句柄越过记录区时
    * 那一读仍落在块内。4 是边界取值，不对应开发板实测。 */
   {
      D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 4, 1, 1);
      unsigned char *over = NULL;
      D3D12DDI_HDESCRIPTORHEAP hHeap;
      D3D12DDI_CPU_DESCRIPTOR_HANDLE handle;

      CHECK(create_heap(&desc, &over) == S_OK);
      if (over != NULL) {
         memset(&hHeap, 0, sizeof(hHeap));
         hHeap.pDrvPrivate = over;
         handle = core_table.pfnGetCPUDescriptorHandleForHeapStart(
            make_device(), hHeap);

         index = 0xFFFFFFFFu;
         handle.ptr += 4u * D3D12_DESCRIPTOR_INCREMENT_BYTES;
         CHECK(d3d12_descriptor_heap_from_cpu_handle(
                  handle, D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                  &index) == NULL);
         CHECK(index == 0xFFFFFFFFu);

         handle = core_table.pfnGetCPUDescriptorHandleForHeapStart(
            make_device(), hHeap);
         handle.ptr += 32u;
         CHECK(d3d12_descriptor_heap_from_cpu_handle(
                  handle, D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                  &index) == NULL);
         destroy_heap(over);
      }
   }

   CHECK(d3d12_descriptor_heap_from_cpu_handle(
            cpu[0], D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER, &index) == NULL);
   CHECK(d3d12_descriptor_heap_from_cpu_handle(
            cpu[0], D3D12DDI_DESCRIPTOR_HEAP_TYPE_NUM_TYPES, &index) == NULL);
   {
      D3D12DDI_CPU_DESCRIPTOR_HANDLE handle = cpu[0];

      handle.ptr = 0;
      CHECK(d3d12_descriptor_heap_from_cpu_handle(
               handle, D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
               &index) == NULL);
   }
   CHECK(d3d12_descriptor_heap_from_cpu_handle(
            cpu[0], D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, NULL) == NULL);

   for (i = 0; i < 3; i++)
      destroy_heap(mem[i]);
   CHECK(live_allocations() == baseline_allocations);
}

/* CPU 侧堆的建成行与销毁行按设备各写第一次：标志在设备对象里，随设备建立
 * 清零。拆掉设备、在同一块内存上重建之后，第一块 CPU 侧堆的建成行与销毁行
 * 再写一次关键行，第二块只在详细开关下写。调用前这块设备内存上已经建拆过
 * CPU 侧堆（case_cpu_log_once 等）。 */
static void
case_cpu_log_new_device(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 1, 1, 1);
   unsigned char *a = NULL;
   unsigned char *b = NULL;
   int verbose;

   destroy_device();
   create_device();
   prepare();
   verbose = d3d12_log_verbose_enabled();
   CHECK(create_heap(&desc, &a) == S_OK);
   CHECK(sink_count(" created: type ") == 1);
   destroy_heap(a);
   CHECK(sink_count(" destroyed") == 1);
   CHECK(create_heap(&desc, &b) == S_OK);
   destroy_heap(b);
   if (verbose) {
      CHECK(sink_count(" created: type ") == 2);
      CHECK(sink_count(" destroyed") == 2);
   } else {
      CHECK(sink_count(" created: type ") == 1);
      CHECK(sink_count(" destroyed") == 1);
   }
}

static void
case_reject_create(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc;
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   unsigned before;

   prepare();
   desc = make_desc(4, 1, 1, 1);
   before = live_allocations();
   CHECK(create_reject(&desc) == E_INVALIDARG);
   CHECK(live_allocations() == before);
   CHECK(count_core("pfnAllocateCb") == 0);
   CHECK(sink_contains("Type=4 is not 0, 1, 2 or 3"));

   /* 原因键按类别（规则头给的 "type"），不同的 Type 取值只写第一次。 */
   desc = make_desc(0xFFFFFFFFu, 1, 1, 0);
   CHECK(create_reject(&desc) == E_INVALIDARG);
   CHECK(sink_count("is not 0, 1, 2 or 3") == 1);
   CHECK(!sink_contains("Type=4294967295"));

   desc = make_desc(0, 1, 4, 1);
   CHECK(create_reject(&desc) == E_INVALIDARG);
   CHECK(sink_contains("Flags=0x4"));

   desc = make_desc(2, 1, 2, 1);
   CHECK(create_reject(&desc) == E_INVALIDARG);
   desc = make_desc(3, 1, 3, 1);
   CHECK(create_reject(&desc) == E_INVALIDARG);
   CHECK(sink_contains("cannot be shader visible"));

   desc = make_desc(0, 0, 1, 1);
   CHECK(create_reject(&desc) == E_INVALIDARG);
   CHECK(sink_contains("NumDescriptors=0"));

   desc = make_desc(0, 1, 1, 2);
   CHECK(create_reject(&desc) == E_INVALIDARG);
   CHECK(sink_contains("NodeMask=2"));

   desc = make_desc(0, 1000001, 2, 1);
   CHECK(create_reject(&desc) == E_INVALIDARG);
   CHECK(sink_contains("exceeds 1000000"));

   desc = make_desc(1, 4081, 2, 1);
   CHECK(create_reject(&desc) == E_INVALIDARG);
   CHECK(sink_contains("exceeds 4080"));

   memset(&hHeap, 0, sizeof(hHeap));
   CHECK(core_table.pfnCreateDescriptorHeap(make_device(), NULL, hHeap) ==
         E_INVALIDARG);
   hHeap.pDrvPrivate = NULL;
   desc = make_desc(0, 1, 1, 1);
   CHECK(core_table.pfnCreateDescriptorHeap(make_device(), &desc, hHeap) ==
         E_INVALIDARG);
   CHECK(count_core("pfnAllocateCb") == 0);
   CHECK(live_allocations() == baseline_allocations);
}

static void
check_cpu_heap(unsigned type, unsigned flags, unsigned node)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc =
      make_desc(type, 4, flags, node);
   unsigned char *mem = NULL;
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE cpu;
   D3D12DDI_GPU_DESCRIPTOR_HANDLE gpu;
   const struct d3d12_descriptor_heap *heap;
   uint32_t index = 99;
   struct d3d12_descriptor_heap *found;

   CHECK(create_heap(&desc, &mem) == S_OK);
   heap = as_heap(mem);
   CHECK(d3d12_descriptor_heap_is_created(heap));
   CHECK(d3d12_descriptor_heap_type(heap) ==
         (D3D12DDI_DESCRIPTOR_HEAP_TYPE)type);
   CHECK(d3d12_descriptor_heap_count(heap) == 4);
   CHECK(!d3d12_descriptor_heap_shader_visible(heap));
   CHECK(d3d12_descriptor_heap_embedded(heap) == NULL);
   CHECK(d3d12_descriptor_heap_hw_cpu(heap) == NULL);
   CHECK(d3d12_descriptor_heap_hw_gpu(heap) == 0);
   CHECK(live_allocations() == baseline_allocations);

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = mem;
   cpu = core_table.pfnGetCPUDescriptorHandleForHeapStart(make_device(),
                                                           hHeap);
   gpu = core_table.pfnGetGPUDescriptorHandleForHeapStart(make_device(),
                                                           hHeap);
   CHECK(cpu.ptr != 0);
   CHECK(gpu.ptr == 0);
   found = d3d12_descriptor_heap_from_cpu_handle(
      cpu, (D3D12DDI_DESCRIPTOR_HEAP_TYPE)type, &index);
   CHECK(found == (struct d3d12_descriptor_heap *)mem);
   CHECK(index == 0);
   cpu.ptr += 2u * 64u;
   found = d3d12_descriptor_heap_from_cpu_handle(
      cpu, (D3D12DDI_DESCRIPTOR_HEAP_TYPE)type, &index);
   CHECK(found == (struct d3d12_descriptor_heap *)mem);
   CHECK(index == 2);
   cpu.ptr += 32u;
   CHECK(d3d12_descriptor_heap_from_cpu_handle(
            cpu, (D3D12DDI_DESCRIPTOR_HEAP_TYPE)type, &index) == NULL);
   destroy_heap(mem);
}

static void
case_four_types(void)
{
   unsigned type;
   unsigned flags;

   prepare();
   for (type = 0; type < 4; type++) {
      check_cpu_heap(type, 0, 0);
      check_cpu_heap(type, 1, 1);
   }
   for (flags = 2; flags <= 3; flags++) {
      D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc =
         make_desc(0, 1, flags, 1);
      unsigned char *mem = NULL;

      CHECK(create_heap(&desc, &mem) == S_OK);
      CHECK(d3d12_descriptor_heap_shader_visible(as_heap(mem)));
      destroy_heap(mem);
      desc = make_desc(1, 1, flags, 0);
      CHECK(create_heap(&desc, &mem) == S_OK);
      CHECK(d3d12_descriptor_heap_shader_visible(as_heap(mem)));
      destroy_heap(mem);
   }
   CHECK(live_allocations() == baseline_allocations);
}

static void
case_shader_order_and_ranges(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 3, 2, 1);
   unsigned char *a = NULL;
   unsigned char *b = NULL;
   const struct d3d12_heap *embedded;
   const D3D12DDIARG_CREATEHEAP_0001 *hd;
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   D3D12DDI_GPU_DESCRIPTOR_HANDLE gpu_a;
   D3D12DDI_GPU_DESCRIPTOR_HANDLE gpu_b;
   char marker[96];
   const struct d3d12_fake_backend_memory_call *call;

   prepare();
   CHECK(create_heap(&desc, &a) == S_OK);
   embedded = d3d12_descriptor_heap_embedded(as_heap(a));
   CHECK(embedded != NULL);
   CHECK(d3d12_heap_is_created(embedded));
   CHECK(d3d12_heap_map_count(embedded) == 1);
   hd = d3d12_heap_desc(embedded);
   CHECK(hd != NULL);
   CHECK(hd->MemoryPool == D3D12DDI_MEMORY_POOL_L0);
   CHECK(hd->CPUPageProperty == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE);
   CHECK(hd->Flags == D3D12DDI_HEAP_FLAG_BUFFERS);
   CHECK(hd->Alignment == 0);
   CHECK(hd->CreationNodeMask == 1);
   CHECK(hd->VisibleNodeMask == 1);
   CHECK(hd->ByteSize == 3u * 64u + 32u);
   CHECK(d3d12_heap_byte_size(embedded) >= 3u * 64u);
   CHECK(d3d12_heap_allocation(embedded) == (D3DKMT_HANDLE)0x40000740u);
   CHECK(d3d12_fake_backend_memory_call_count() == 2);
   call = d3d12_fake_backend_memory_call(0);
   CHECK(call != NULL && strcmp(call->name, "memory:import") == 0);
   /* 着色器可见描述符堆由运行时驻留（开发板实测：建成之后运行时调一次
    * pfnMakeResident，换算出这块内嵌堆的分配）：导入时交 runtime_residency，
    * kmod 第一次映射时不再驻留。 */
   CHECK(call != NULL && call->runtime_residency);
   CHECK(sink_contains("residency=runtime"));
   call = d3d12_fake_backend_memory_call(1);
   CHECK(call != NULL && strcmp(call->name, "memory:map") == 0);
   snprintf(marker, sizeof(marker), "hResource=%p", (void *)NULL);
   CHECK(sink_contains(marker));
   snprintf(marker, sizeof(marker), "embedded heap %p", (const void *)embedded);
   CHECK(sink_contains(marker));
   snprintf(marker, sizeof(marker), "heap %p created", (const void *)embedded);
   CHECK(sink_contains(marker));
   CHECK(sink_contains("increment 64"));
   CHECK(sink_contains("descriptor sets 2"));
   CHECK(live_allocations() == baseline_allocations + 1);

   CHECK(create_heap(&desc, &b) == S_OK);
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = a;
   gpu_a = core_table.pfnGetGPUDescriptorHandleForHeapStart(make_device(),
                                                             hHeap);
   hHeap.pDrvPrivate = b;
   gpu_b = core_table.pfnGetGPUDescriptorHandleForHeapStart(make_device(),
                                                             hHeap);
   CHECK(gpu_a.ptr != 0);
   CHECK(gpu_b.ptr != 0);
   CHECK(gpu_a.ptr != gpu_b.ptr);
   /* GPU 句柄是 (序号 << 32) | (下标 × 64)：两块堆的起点低 32 位都是 0，序号
    * 不同。句柄不是堆内存的地址，因此两者不按大小比较。 */
   CHECK((gpu_a.ptr & 0xFFFFFFFFu) == 0);
   CHECK((gpu_b.ptr & 0xFFFFFFFFu) == 0);
   CHECK((uint32_t)(gpu_a.ptr >> 32) != 0);
   CHECK((uint32_t)(gpu_a.ptr >> 32) != (uint32_t)(gpu_b.ptr >> 32));
   CHECK(d3d12_heap_allocation(d3d12_descriptor_heap_embedded(as_heap(b))) ==
         (D3DKMT_HANDLE)0x40000741u);

   {
      int n = d3d12_fake_backend_memory_call_count();

      destroy_heap(a);
      call = d3d12_fake_backend_memory_call(n);
      CHECK(call != NULL && strcmp(call->name, "memory:unmap") == 0);
      call = d3d12_fake_backend_memory_call(n + 1);
      CHECK(call != NULL && strcmp(call->name, "memory:free") == 0);
   }
   destroy_heap(b);
   CHECK(live_allocations() == baseline_allocations);
   CHECK(sink_contains("pfnDestroyDescriptorHeap: descriptor heap"));
}

static void
case_write(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 4, 2, 1);
   unsigned char *mem = NULL;
   unsigned char payload[D3D12_DESCRIPTOR_WRITE_BYTES];
   unsigned char other[D3D12_DESCRIPTOR_WRITE_BYTES];
   struct d3d12_descriptor_heap *heap;
   uint8_t *record;
   uint8_t *hw;
   uint8_t *aux;
   uint32_t i;
   uint64_t owner;

   prepare();
   CHECK(create_heap(&desc, &mem) == S_OK);
   heap = (struct d3d12_descriptor_heap *)mem;
   hw = (uint8_t *)d3d12_descriptor_heap_hw_cpu(heap);
   aux = (uint8_t *)d3d12_descriptor_heap_second_cpu(heap);
   CHECK(hw != NULL && aux != NULL);
   CHECK(d3d12_descriptor_heap_tail_cpu(heap) != NULL);
   {
      D3D12DDI_HDESCRIPTORHEAP hHeap;
      D3D12DDI_GPU_DESCRIPTOR_HANDLE gpu;

      memset(&hHeap, 0, sizeof(hHeap));
      hHeap.pDrvPrivate = mem;
      gpu = core_table.pfnGetGPUDescriptorHandleForHeapStart(make_device(),
                                                              hHeap);
      /* GPU 句柄是编码值，不是内嵌堆的地址：高 32 位是序号，低位全是 0。
       * 集合与辅助数组 SSBO 用的仍是真实地址（hw_gpu 起算）。 */
      CHECK((gpu.ptr & 0xFFFFFFFFu) == 0);
      CHECK((uint32_t)(gpu.ptr >> 32) != 0);
      CHECK(d3d12_descriptor_heap_hw_gpu(heap) != 0);
      CHECK(d3d12_descriptor_heap_hw_gpu(heap) != gpu.ptr);
      CHECK(d3d12_descriptor_heap_second_gpu(heap) ==
            d3d12_descriptor_heap_hw_gpu(heap) + (uint64_t)4u * 32u);
      CHECK(d3d12_descriptor_heap_tail_gpu(heap) ==
            d3d12_descriptor_heap_hw_gpu(heap) + (uint64_t)4u * 64u);
   }
   memset(hw + 32, 0x5A, 32);
   memset(aux + 32, 0x5A, 32);
   for (i = 0; i < D3D12_DESCRIPTOR_WRITE_BYTES; i++)
      payload[i] = (unsigned char)(0x10 + i);
   CHECK(d3d12_descriptor_write(heap, 1, payload));
   {
      D3D12DDI_HDESCRIPTORHEAP hHeap;
      D3D12DDI_CPU_DESCRIPTOR_HANDLE cpu;

      memset(&hHeap, 0, sizeof(hHeap));
      hHeap.pDrvPrivate = mem;
      cpu = core_table.pfnGetCPUDescriptorHandleForHeapStart(make_device(),
                                                              hHeap);
      record = (uint8_t *)(uintptr_t)(cpu.ptr + 64u);
   }
   CHECK(memcmp(record, payload, D3D12_DESCRIPTOR_WRITE_BYTES) == 0);
   memcpy(&owner, record + 56, 8);
   CHECK(owner == (uint64_t)(uintptr_t)heap);
   CHECK(memcmp(hw + 32, payload, 32) == 0);
   CHECK(memcmp(aux + 32, payload + 32, 24) == 0);
   CHECK(aux[32 + 24] == 0 && aux[32 + 31] == 0);
   CHECK(hw[0] == 0 && hw[31] == 0);
   CHECK(aux[0] == 0);
   for (i = 0; i < D3D12_DESCRIPTOR_WRITE_BYTES; i++)
      other[i] = (unsigned char)(0x80 + (i & 15));
   CHECK(d3d12_descriptor_write(heap, 1, other));
   CHECK(memcmp(hw + 32, other, 32) == 0);
   CHECK(memcmp(aux + 32, other + 32, 24) == 0);
   CHECK(d3d12_descriptor_write(heap, 4, payload) == false);
   CHECK(d3d12_descriptor_write(heap, 1, NULL) == false);

   destroy_heap(mem);

   desc = make_desc(1, 2, 2, 1);
   CHECK(create_heap(&desc, &mem) == S_OK);
   heap = (struct d3d12_descriptor_heap *)mem;
   hw = (uint8_t *)d3d12_descriptor_heap_hw_cpu(heap);
   aux = (uint8_t *)d3d12_descriptor_heap_second_cpu(heap);
   CHECK(hw != NULL && aux != NULL);
   CHECK(d3d12_descriptor_heap_tail_cpu(heap) == NULL);
   CHECK(d3d12_descriptor_heap_tail_gpu(heap) == 0);
   memset(aux, 0x5A, 32);
   CHECK(d3d12_descriptor_write(heap, 0, payload));
   CHECK(memcmp(hw, payload, 32) == 0);
   CHECK(aux[0] == 0x5A && aux[31] == 0x5A);
   destroy_heap(mem);

   desc = make_desc(0, 2, 1, 1);
   CHECK(create_heap(&desc, &mem) == S_OK);
   heap = (struct d3d12_descriptor_heap *)mem;
   CHECK(d3d12_descriptor_write(heap, 0, payload));
   CHECK(d3d12_descriptor_heap_hw_cpu(heap) == NULL);
   destroy_heap(mem);
   CHECK(live_allocations() == baseline_allocations);
}

/* 视图参数区在记录区之后，每条 16 字节，建堆时清 0。读写两条查询都不改记录；
 * 由 CPU 句柄的查询同时交出堆与下标。参数区与记录区不重叠。 */
static void
case_view_params(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 4, 1, 1);
   unsigned char *mem = NULL;
   struct d3d12_descriptor_heap *heap;
   struct d3d12_descriptor_view view;
   struct d3d12_descriptor_view got;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE cpu;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE handle;
   uint32_t index = 0;
   uint32_t i;

   prepare();
   CHECK(create_heap(&desc, &mem) == S_OK);
   heap = (struct d3d12_descriptor_heap *)mem;

   for (i = 0; i < 4; i++) {
      CHECK(d3d12_descriptor_view_read(heap, i, &got));
      CHECK(got.format == 0 && got.kind == D3D12_DESCRIPTOR_VIEW_NONE);
      CHECK(got.flags == 0 && got.element_bytes == 0);
      CHECK(got.first_element == 0 && got.element_count == 0);
   }
   CHECK(d3d12_descriptor_view_read(heap, 4, &got) == false);
   CHECK(d3d12_descriptor_view_read(heap, 4, NULL) == false);
   CHECK(d3d12_descriptor_view_write(heap, 4, &view) == false);

   /* 一条写进去，左右两条不动。 */
   memset(&view, 0, sizeof(view));
   view.format = (uint32_t)DXGI_FORMAT_R32G32B32A32_FLOAT;
   view.kind = D3D12_DESCRIPTOR_VIEW_UAV_TYPED;
   view.flags = 1;
   view.element_bytes = 16;
   view.first_element = 3;
   view.element_count = 7;
   CHECK(d3d12_descriptor_view_write(heap, 2, &view));
   CHECK(d3d12_descriptor_view_read(heap, 2, &got));
   CHECK(memcmp(&got, &view, sizeof(view)) == 0);
   CHECK(d3d12_descriptor_view_read(heap, 1, &got));
   CHECK(got.kind == D3D12_DESCRIPTOR_VIEW_NONE && got.element_count == 0);
   CHECK(d3d12_descriptor_view_read(heap, 3, &got));
   CHECK(got.kind == D3D12_DESCRIPTOR_VIEW_NONE && got.element_count == 0);

   /* 参数区与记录区不重叠：写记录与写参数各不改对方的字节。 */
   {
      unsigned char payload[D3D12_DESCRIPTOR_WRITE_BYTES];
      D3D12DDI_HDESCRIPTORHEAP hHeap;

      memset(&hHeap, 0, sizeof(hHeap));
      hHeap.pDrvPrivate = mem;
      cpu = core_table.pfnGetCPUDescriptorHandleForHeapStart(make_device(),
                                                              hHeap);
      for (i = 0; i < D3D12_DESCRIPTOR_WRITE_BYTES; i++)
         payload[i] = (unsigned char)(0x10 + i);
      CHECK(d3d12_descriptor_write(heap, 2, payload));
      CHECK(d3d12_descriptor_view_read(heap, 2, &got));
      CHECK(memcmp(&got, &view, sizeof(view)) == 0);
      CHECK(d3d12_descriptor_view_write(heap, 2, NULL));
      CHECK(memcmp((uint8_t *)(uintptr_t)cpu.ptr + 2u * 64u, payload,
                   D3D12_DESCRIPTOR_WRITE_BYTES) == 0);
   }

   /* 由 CPU 句柄取视图参数。句柄属于别的类型、不属于任何堆或越过个数时
    * 返回空，下标与视图都不写。 */
   CHECK(d3d12_descriptor_view_write(heap, 2, &view));
   index = 0xFFFFFFFFu;
   memset(&got, 0xA5, sizeof(got));
   CHECK(d3d12_descriptor_view_from_cpu_handle(
            cpu, D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, &index, &got) ==
         heap);
   CHECK(index == 0);
   CHECK(got.kind == D3D12_DESCRIPTOR_VIEW_NONE && got.element_count == 0);

   cpu.ptr += 2u * 64u;
   index = 0xFFFFFFFFu;
   CHECK(d3d12_descriptor_view_from_cpu_handle(
            cpu, D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, &index, &got) ==
         heap);
   CHECK(index == 2);
   CHECK(memcmp(&got, &view, sizeof(view)) == 0);

   index = 2;
   CHECK(d3d12_descriptor_view_from_cpu_handle(
            cpu, D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER, &index, &got) == NULL);
   handle.ptr = 0;
   CHECK(d3d12_descriptor_view_from_cpu_handle(
            handle, D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, &index,
            &got) == NULL);
   cpu.ptr += 2u * 64u;
   CHECK(d3d12_descriptor_view_from_cpu_handle(
            cpu, D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, &index,
            &got) == NULL);

   /* 拆完之后读与写都失败。销毁入口只清标记，内存仍在，用例自己释放。 */
   {
      D3D12DDI_HDESCRIPTORHEAP hHeap;

      memset(&hHeap, 0, sizeof(hHeap));
      hHeap.pDrvPrivate = mem;
      core_table.pfnDestroyDescriptorHeap(make_device(), hHeap);
      CHECK(d3d12_descriptor_view_read(heap, 0, &got) == false);
      CHECK(d3d12_descriptor_view_write(heap, 0, NULL) == false);
      CHECK(got.kind == D3D12_DESCRIPTOR_VIEW_NONE && got.element_count == 0);
   }
   free(mem);
   CHECK(live_allocations() == baseline_allocations);
}

static void
case_import_fail(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 2, 2, 1);
   unsigned char *mem = NULL;

   prepare();
   d3d12_fake_backend_fail_memory_import((long)E_OUTOFMEMORY);
   CHECK(create_heap(&desc, &mem) == E_OUTOFMEMORY);
   CHECK(mem == NULL);
   CHECK(count_core("pfnAllocateCb") == 1);
   CHECK(count_core("pfnDeallocateCb") == 1);
   CHECK(live_allocations() == baseline_allocations);
   CHECK(d3d12_fake_backend_memory_call_count() == 1);
   CHECK(strcmp(d3d12_fake_backend_memory_call(0)->name, "memory:import") ==
         0);
   CHECK(sink_contains("embedded heap create failed"));
}

static void
case_map_fail(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(1, 2, 2, 1);
   unsigned char *mem = NULL;
   int imports;

   prepare();
   d3d12_fake_backend_set_import_owned(false);
   d3d12_fake_backend_fail_memory_map((long)E_FAIL);
   CHECK(create_heap(&desc, &mem) == E_FAIL);
   CHECK(mem == NULL);
   CHECK(count_core("pfnAllocateCb") == 1);
   CHECK(count_core("pfnDeallocateCb") == 1);
   CHECK(live_allocations() == baseline_allocations);
   imports = d3d12_fake_backend_memory_call_count();
   CHECK(imports >= 3);
   CHECK(strcmp(d3d12_fake_backend_memory_call(0)->name, "memory:import") ==
         0);
   CHECK(strcmp(d3d12_fake_backend_memory_call(1)->name, "memory:map") == 0);
   CHECK(strcmp(d3d12_fake_backend_memory_call(2)->name, "memory:free") == 0);
   CHECK(sink_contains("map failed"));

   prepare();
   d3d12_fake_backend_fail_memory_map((long)E_FAIL);
   CHECK(create_heap(&desc, &mem) == E_FAIL);
   CHECK(count_core("pfnAllocateCb") == 1);
   CHECK(count_core("pfnDeallocateCb") == 0);
   CHECK(live_allocations() == baseline_allocations);
   CHECK(strcmp(d3d12_fake_backend_memory_call(2)->name, "memory:free") == 0);
}

struct thread_arg {
   int side;
   SIZE_T bytes;
   unsigned char *blocks[20];
   volatile LONG *bad;
};

static DWORD WINAPI
thread_body(LPVOID param)
{
   struct thread_arg *arg = (struct thread_arg *)param;
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 1, 1, 1);
   int i;

   for (i = 0; i < 20; i++) {
      D3D12DDI_HDESCRIPTORHEAP hHeap;
      HRESULT hr;

      memset(&hHeap, 0, sizeof(hHeap));
      hHeap.pDrvPrivate = arg->blocks[i];
      hr = core_table.pfnCreateDescriptorHeap(make_device(), &desc, hHeap);
      if (hr != S_OK) {
         InterlockedIncrement(arg->bad);
         continue;
      }
      core_table.pfnDestroyDescriptorHeap(make_device(), hHeap);
   }
   return 0;
}

static void
case_threads(void)
{
   struct thread_arg args[2];
   HANDLE threads[2];
   volatile LONG bad = 0;
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 1, 1, 1);
   SIZE_T bytes;
   int side;
   int i;

   prepare();
   bytes = core_table.pfnCalcPrivateDescriptorHeapSize(make_device(), &desc);
   CHECK(bytes != 0 && bytes <= 16384);
   memset(args, 0, sizeof(args));
   for (side = 0; side < 2; side++) {
      args[side].side = side;
      args[side].bytes = bytes;
      args[side].bad = &bad;
      for (i = 0; i < 20; i++) {
         args[side].blocks[i] = (unsigned char *)calloc(1, bytes);
         CHECK(args[side].blocks[i] != NULL);
      }
   }
   for (side = 0; side < 2; side++) {
      threads[side] = CreateThread(NULL, 0, thread_body, &args[side], 0,
                                    NULL);
      CHECK(threads[side] != NULL);
   }
   for (side = 0; side < 2; side++) {
      if (threads[side] != NULL) {
         WaitForSingleObject(threads[side], INFINITE);
         CloseHandle(threads[side]);
      }
   }
   CHECK(bad == 0);
   CHECK(live_allocations() == baseline_allocations);
   for (side = 0; side < 2; side++) {
      for (i = 0; i < 20; i++)
         free(args[side].blocks[i]);
   }
}

static const struct d3d12_fake_backend_bind_call *
bind_at(int i)
{
   return d3d12_fake_backend_bind_call(i);
}

static const char *
step_at(int i)
{
   return d3d12_fake_backend_step(i);
}

/* 第 2 套的 GPU 地址是尾部描述符。辅助数组的起点写在这条描述符里面，
 * 不作为集合的地址。GPU 地址来自假后端的可写映射，起点是开发板实测的
 * 0x102000000，之后按导入字节数递增。 */
static void
case_descriptor_sets(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 3, 2, 1);
   unsigned char *mem = NULL;
   struct d3d12_descriptor_heap *heap;
   const struct d3d12_fake_backend_bind_call *call;
   void *sets[3];
   void *set0;
   void *set2;
   uint64_t hw_gpu;
   uint64_t second_gpu;
   uint64_t tail_gpu;
   unsigned char packed[32];
   int steps;
   int binds;

   prepare();
   CHECK(dev_mem.arch_funcs != NULL && dev_mem.arch_funcs->pack_buffer != NULL);
   CHECK(create_heap(&desc, &mem) == S_OK);
   heap = (struct d3d12_descriptor_heap *)mem;
   hw_gpu = d3d12_descriptor_heap_hw_gpu(heap);
   second_gpu = d3d12_descriptor_heap_second_gpu(heap);
   tail_gpu = d3d12_descriptor_heap_tail_gpu(heap);
   CHECK(hw_gpu != 0);
   CHECK(second_gpu == hw_gpu + 3ull * 32ull);
   CHECK(tail_gpu == hw_gpu + 3ull * 64ull);
   CHECK(tail_gpu != second_gpu && tail_gpu != hw_gpu);
   CHECK(strcmp(step_at(0), "memory:import") == 0);
   CHECK(strcmp(step_at(1), "memory:map") == 0);
   CHECK(strcmp(step_at(2), "bind:heap_set_create") == 0);
   CHECK(strcmp(step_at(3), "bind:heap_set_create") == 0);
   call = bind_at(0);
   CHECK(call != NULL && call->set_index == 0 && call->gpu_address == hw_gpu &&
         call->cpu_address == d3d12_descriptor_heap_hw_cpu(heap) &&
         call->desc_count == 3 && call->handle != NULL);
   set0 = call->handle;
   call = bind_at(1);
   CHECK(call != NULL && call->set_index == 2 &&
         call->gpu_address == tail_gpu &&
         call->cpu_address == d3d12_descriptor_heap_tail_cpu(heap) &&
         call->desc_count == 1 && call->handle != NULL);
   set2 = call->handle;
   CHECK(set2 != set0);
   memset(packed, 0, sizeof(packed));
   dev_mem.arch_funcs->pack_buffer(second_gpu, 3u * 32u, packed);
   CHECK(memcmp(d3d12_descriptor_heap_tail_cpu(heap), packed, 32) == 0);
   d3d12_descriptor_heap_sets(heap, sets);
   CHECK(sets[0] == set0 && sets[1] == NULL && sets[2] == set2);
   d3d12_descriptor_heap_sets(heap, NULL);
   CHECK(sink_contains("out is NULL"));
   CHECK(sink_contains("descriptor sets 2"));

   steps = d3d12_fake_backend_step_count();
   binds = d3d12_fake_backend_bind_call_count();
   destroy_heap(mem);
   CHECK(strcmp(step_at(steps), "bind:heap_set_destroy") == 0);
   CHECK(strcmp(step_at(steps + 1), "bind:heap_set_destroy") == 0);
   CHECK(strcmp(step_at(steps + 2), "memory:unmap") == 0);
   CHECK(strcmp(step_at(steps + 3), "memory:free") == 0);
   CHECK(bind_at(binds) != NULL && bind_at(binds)->handle == set2);
   CHECK(bind_at(binds + 1) != NULL && bind_at(binds + 1)->handle == set0);
   CHECK(live_allocations() == baseline_allocations);

   prepare();
   desc = make_desc(1, 2, 2, 1);
   CHECK(create_heap(&desc, &mem) == S_OK);
   heap = (struct d3d12_descriptor_heap *)mem;
   hw_gpu = d3d12_descriptor_heap_hw_gpu(heap);
   CHECK(d3d12_fake_backend_bind_call_count() == 1);
   call = bind_at(0);
   CHECK(call != NULL && call->set_index == 1 && call->gpu_address == hw_gpu &&
         call->cpu_address == d3d12_descriptor_heap_hw_cpu(heap) &&
         call->desc_count == 2 && call->handle != NULL);
   CHECK(d3d12_descriptor_heap_tail_cpu(heap) == NULL);
   CHECK(d3d12_descriptor_heap_tail_gpu(heap) == 0);
   d3d12_descriptor_heap_sets(heap, sets);
   CHECK(sets[0] == NULL && sets[1] == call->handle && sets[2] == NULL);
   CHECK(sink_contains("descriptor sets 1"));
   set0 = call->handle;
   steps = d3d12_fake_backend_step_count();
   destroy_heap(mem);
   CHECK(strcmp(step_at(steps), "bind:heap_set_destroy") == 0);
   CHECK(bind_at(1) != NULL && bind_at(1)->handle == set0);
   CHECK(strcmp(step_at(steps + 1), "memory:unmap") == 0);
   CHECK(live_allocations() == baseline_allocations);

   prepare();
   desc = make_desc(0, 2, 1, 1);
   CHECK(create_heap(&desc, &mem) == S_OK);
   heap = (struct d3d12_descriptor_heap *)mem;
   CHECK(d3d12_fake_backend_bind_call_count() == 0);
   d3d12_descriptor_heap_sets(heap, sets);
   CHECK(sets[0] == NULL && sets[1] == NULL && sets[2] == NULL);
   destroy_heap(mem);
   CHECK(d3d12_fake_backend_bind_call_count() == 0);
   CHECK(live_allocations() == baseline_allocations);

   prepare();
   d3d12_fake_backend_set_import_owned(false);
   d3d12_fake_backend_fail_heap_set_create(1, (long)E_OUTOFMEMORY);
   desc = make_desc(0, 2, 2, 1);
   CHECK(create_heap(&desc, &mem) == E_OUTOFMEMORY);
   CHECK(mem == NULL);
   CHECK(count_core("pfnAllocateCb") == 1);
   CHECK(count_core("pfnDeallocateCb") == 1);
   CHECK(live_allocations() == baseline_allocations);
   CHECK(d3d12_fake_backend_bind_call_count() == 1);
   call = bind_at(0);
   CHECK(call != NULL && call->set_index == 0 && call->handle == NULL);
   CHECK(sink_contains("set 0 create failed"));
   CHECK(strcmp(d3d12_fake_backend_memory_call(2)->name, "memory:unmap") == 0);
   CHECK(strcmp(d3d12_fake_backend_memory_call(3)->name, "memory:free") == 0);

   prepare();
   d3d12_fake_backend_set_import_owned(false);
   d3d12_fake_backend_fail_heap_set_create(2, (long)E_FAIL);
   CHECK(create_heap(&desc, &mem) == E_FAIL);
   CHECK(mem == NULL);
   CHECK(count_core("pfnAllocateCb") == 1);
   CHECK(count_core("pfnDeallocateCb") == 1);
   CHECK(live_allocations() == baseline_allocations);
   CHECK(d3d12_fake_backend_bind_call_count() == 3);
   call = bind_at(0);
   CHECK(call != NULL && call->set_index == 0 && call->handle != NULL);
   set0 = call->handle;
   call = bind_at(1);
   CHECK(call != NULL && call->set_index == 2 && call->desc_count == 1 &&
         call->handle == NULL);
   call = bind_at(2);
   CHECK(call != NULL && strcmp(call->name, "bind:heap_set_destroy") == 0 &&
         call->handle == set0);
   CHECK(sink_contains("set 2 create failed"));
   CHECK(strcmp(step_at(2), "bind:heap_set_create") == 0);
   CHECK(strcmp(step_at(3), "bind:heap_set_create") == 0);
   CHECK(strcmp(step_at(4), "bind:heap_set_destroy") == 0);
   CHECK(strcmp(step_at(5), "memory:unmap") == 0);
   CHECK(strcmp(step_at(6), "memory:free") == 0);
}

/* GPU 句柄是 (堆序号 << 32) | (下标 × 64)（参考：vkd3d-proton
 * libs/vkd3d/device.c 3523～3548 行）。这里核四件事：序号进了高 32 位且两块堆
 * 的序号不同、本堆的句柄按 64 递增逐个换出下标、别的堆的句柄与不是 64 整数倍
 * 的句柄换不出、序号在拆堆时归还给设备由下一块堆复用。 */
static void
case_gpu_handles(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 4, 2, 1);
   unsigned char *a = NULL;
   unsigned char *b = NULL;
   unsigned char *cpu_heap = NULL;
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   D3D12DDI_GPU_DESCRIPTOR_HANDLE start_a;
   D3D12DDI_GPU_DESCRIPTOR_HANDLE start_b;
   D3D12DDI_GPU_DESCRIPTOR_HANDLE again;
   D3D12DDI_GPU_DESCRIPTOR_HANDLE handle;
   uint32_t serial_a;
   uint32_t serial_b;
   uint32_t index;
   unsigned i;

   prepare();
   CHECK(create_heap(&desc, &a) == S_OK);
   CHECK(create_heap(&desc, &b) == S_OK);
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = a;
   start_a = core_table.pfnGetGPUDescriptorHandleForHeapStart(make_device(),
                                                              hHeap);
   hHeap.pDrvPrivate = b;
   start_b = core_table.pfnGetGPUDescriptorHandleForHeapStart(make_device(),
                                                              hHeap);
   serial_a = (uint32_t)(start_a.ptr >> 32);
   serial_b = (uint32_t)(start_b.ptr >> 32);
   CHECK(serial_a != 0 && serial_b != 0 && serial_a != serial_b);
   CHECK((start_a.ptr & 0xFFFFFFFFu) == 0 && (start_b.ptr & 0xFFFFFFFFu) == 0);
   CHECK(sink_contains("gpu handle 0x"));
   CHECK(sink_contains("increment 64"));

   /* 起点换出下标 0，逐条加 64 换出 1～3，第 4 条越界。 */
   for (i = 0; i < 4u; i++) {
      uint32_t got = 0xFFFFFFFFu;

      handle.ptr = start_a.ptr + (SIZE_T)i * 64u;
      CHECK(d3d12_descriptor_heap_gpu_index(as_heap(a), handle, &got));
      CHECK(got == i);
   }
   index = 0xFFFFFFFFu;
   handle.ptr = start_a.ptr + 4u * 64u;
   CHECK(!d3d12_descriptor_heap_gpu_index(as_heap(a), handle, &index));
   CHECK(index == 0xFFFFFFFFu);
   /* 不是 64 的整数倍 */
   handle.ptr = start_a.ptr + 32u;
   CHECK(!d3d12_descriptor_heap_gpu_index(as_heap(a), handle, &index));
   /* 别的堆的句柄：高 32 位的序号不同 */
   CHECK(!d3d12_descriptor_heap_gpu_index(as_heap(b), start_a, &index));
   CHECK(!d3d12_descriptor_heap_gpu_index(as_heap(a), start_b, &index));
   /* index 为空 */
   CHECK(!d3d12_descriptor_heap_gpu_index(as_heap(a), start_a, NULL));

   /* CPU 侧堆没有序号，GPU 起点为 0，任何句柄都不认。 */
   desc = make_desc(0, 4, 1, 1);
   CHECK(create_heap(&desc, &cpu_heap) == S_OK);
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = cpu_heap;
   again = core_table.pfnGetGPUDescriptorHandleForHeapStart(make_device(),
                                                             hHeap);
   CHECK(again.ptr == 0);
   CHECK(!d3d12_descriptor_heap_gpu_index(as_heap(cpu_heap), start_a, &index));
   destroy_heap(cpu_heap);
   cpu_heap = NULL;

   /* 拆掉 a 之后序号回到设备，下一块着色器可见堆复用它。 */
   destroy_heap(a);
   a = NULL;
   desc = make_desc(0, 4, 2, 1);
   CHECK(create_heap(&desc, &a) == S_OK);
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = a;
   again = core_table.pfnGetGPUDescriptorHandleForHeapStart(make_device(),
                                                             hHeap);
   CHECK((uint32_t)(again.ptr >> 32) == serial_a);
   CHECK((uint32_t)(again.ptr >> 32) != serial_b);
   CHECK(d3d12_descriptor_heap_gpu_index(as_heap(a), again, &index));
   CHECK(index == 0);

   destroy_heap(a);
   destroy_heap(b);
   CHECK(live_allocations() == baseline_allocations);
}

/* GPU 起点经 pfnGetGPUDescriptorHandleForHeapStart 交出时带着高 32 位的序号，
 * 32 位构建同样如此。输入是开发板实测（探针 -tex 的 tex_minlod 在一台设备上
 * 先后建的两块着色器可见堆）：CBV/SRV/UAV 堆 12 个描述符、Flags 0x3、NodeMask
 * 1，建堆行 "gpu handle 0x100000000 (serial 1)"；采样器堆 2 个描述符、Flags
 * 0x3、NodeMask 1，建堆行 "gpu handle 0x200000000 (serial 2)"。x86 上这一入口
 * 曾经 SIZE_T 把起点截成 0：开发板实测的上传行是 "table handle 0x0 heap ... gpu
 * start 0x0 descriptors 12, offset written as 0"，四轮派发的表偏移都成了 0。
 * 设备先重建一次，序号从 1 起发，与开发板上这两块堆的序号相同。 */
static void
case_board_gpu_start(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 view_desc = make_desc(0, 12, 3, 1);
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 samp_desc = make_desc(1, 2, 3, 1);
   unsigned char *view = NULL;
   unsigned char *samp = NULL;
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   D3D12DDI_GPU_DESCRIPTOR_HANDLE start;
   uint32_t index;
   UINT base;

   destroy_device();
   create_device();
   prepare();
   base = live_allocations();
   CHECK(create_heap(&view_desc, &view) == S_OK);
   CHECK(create_heap(&samp_desc, &samp) == S_OK);
   CHECK(sink_contains("type CBV_SRV_UAV, 12 descriptors, flags 0x3, node mask "
                       "0x1"));
   CHECK(sink_contains("gpu handle 0x100000000 (serial 1)"));
   CHECK(sink_contains("type SAMPLER, 2 descriptors, flags 0x3, node mask 0x1"));
   CHECK(sink_contains("gpu handle 0x200000000 (serial 2)"));

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = view;
   start = core_table.pfnGetGPUDescriptorHandleForHeapStart(make_device(),
                                                            hHeap);
   CHECK(start.ptr == 0x0000000100000000ull);
   index = 0xFFFFFFFFu;
   CHECK(d3d12_descriptor_heap_gpu_index(as_heap(view), start, &index));
   CHECK(index == 0u);
   start.ptr += 11u * 64u;
   CHECK(d3d12_descriptor_heap_gpu_index(as_heap(view), start, &index));
   CHECK(index == 11u);

   hHeap.pDrvPrivate = samp;
   start = core_table.pfnGetGPUDescriptorHandleForHeapStart(make_device(),
                                                            hHeap);
   CHECK(start.ptr == 0x0000000200000000ull);
   start.ptr += 64u;
   CHECK(d3d12_descriptor_heap_gpu_index(as_heap(samp), start, &index));
   CHECK(index == 1u);

   /* 截出的起点 0 不属于任何一块堆。 */
   start.ptr = 0;
   index = 0xFFFFFFFFu;
   CHECK(!d3d12_descriptor_heap_gpu_index(as_heap(view), start, &index));
   CHECK(!d3d12_descriptor_heap_gpu_index(as_heap(samp), start, &index));
   CHECK(index == 0xFFFFFFFFu);

   destroy_heap(samp);
   destroy_heap(view);
   CHECK(live_allocations() == base);
}

static void
case_same_handle_switch(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc = make_desc(0, 1, 2, 1);
   unsigned char *a = NULL;
   unsigned char *b = NULL;

   prepare();
   d3d12_fake_rt_set_increment_allocation_handles(&rt, 0);
   CHECK(create_heap(&desc, &a) == S_OK);
   CHECK(create_heap(&desc, &b) == S_OK);
   CHECK(d3d12_heap_allocation(d3d12_descriptor_heap_embedded(as_heap(a))) ==
         (D3DKMT_HANDLE)0x40000740u);
   CHECK(d3d12_heap_allocation(d3d12_descriptor_heap_embedded(as_heap(b))) ==
         (D3DKMT_HANDLE)0x40000740u);
   destroy_heap(a);
   destroy_heap(b);
   d3d12_fake_rt_set_increment_allocation_handles(&rt, 1);
   CHECK(live_allocations() == baseline_allocations);
}

int
main(void)
{
   struct d3d12_device_live_counts live;

   d3d12_log_set_sink(sink_collect, NULL);
   create_device();
   d3d12_device_live_objects(&dev_mem, &live);
   baseline_allocations = live.allocations;
   setup_table();

   case_table();
   case_cpu_log_once();
   case_increment_and_calc();
   case_reject_create();
   case_four_types();
   case_shader_order_and_ranges();
   case_write();
   case_view_params();
   case_import_fail();
   case_map_fail();
   case_descriptor_sets();
   case_threads();
   case_gpu_handles();
   case_same_handle_switch();
   case_board_heaps();
   case_cpu_log_new_device();
   case_board_gpu_start();

   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0"));
   CHECK(d3d12_device_live_count() == 0);
   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_descriptor_heap_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
