/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 采样器入口与静态采样器编码的单测（meson test，套件 d3d12，名称
 * D12-TEX-SAMP (entry)；框架约定见模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测的是 d3d12_sampler.c：pfnCreateSampler 把动态采样器描述换成参数、按设备
 * 的架构函数表编成 32 字节硬件描述，经 d3d12_descriptor_write 写进采样器堆的
 * 记录；d3d12_static_sampler_encode 由静态采样器描述编出同一形状的 32 字节。
 * 设备与描述符堆用假后端与假运行时的核心层分配回调建出（PC 上没有本驱动的
 * 适配器），采样器堆的 GPU 一侧由描述符堆模块映射。
 *
 * 用例与模块文档 samplers/ 的"电脑上的检查"逐条对应：
 *   1. 写记录：同一条动态采样器写进 CPU 侧采样器堆与着色器可见采样器堆。记录
 *      的 0～31 字节与按架构编出的 32 字节逐字节相同，32～55 字节为 0，56～63
 *      字节是所属堆的地址；着色器可见堆的 GPU 硬件描述符数组与 CPU 副本相同，
 *      保留数组为 0。
 *   2. 拷贝：同一条记录在着色器可见堆里拷到另一条，CPU 副本与 GPU 数组都一致。
 *   3. 表外取值与拒绝：表外的过滤、寻址、比较函数与标志换成缺省值，记录照写
 *      （与规则换算后再打包的 32 字节相同），每个字段写一行原因（同一字段只写
 *      第一次）；目的句柄在 RTV 或 DSV 堆里时不写记录并写原因；采样器描述为空
 *      或设备没有按架构函数表时写空并写原因。
 *   4. 静态采样器：五个边框色各编一次，32 字节与规则换算后再打包的结果相同；
 *      边框色的四个字节按枚举的分量核对。表外边框色按透明黑编码并写原因。
 *   5. 建拆：建堆与拆堆之间核心层分配配平，拆设备后未释放计数为 0。
 *   6. 开发板实测的输入：-gsh 的表内点采样采样器（探针源码给 MaxAnisotropy=1，
 *      pfnCreateSampler 收到 0）与静态点采样器（MaxAnisotropy=0）。点过滤与线性
 *      过滤带 0 时记录与编码非空、各向异性关；各向异性过滤带 16 时各向异性开，
 *      带 0 时各向异性关；点过滤带 17 时不读这一项，记录照写。-tex 的
 *      采样器子测试的输入：表内采样器与根签名的第一个静态采样器（各向异性
 *      过滤）都带 ComparisonFunc=0，记录与编码照写；不带比较的过滤带 9 照写，
 *      比较过滤带 0 与 9 都按从不照写、各写一行原因。
 * 文档：D12-TEX-SAMP
 */

#include "d3d12_adapter.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_arch.h"
#include "d3d12_bind_layout.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_descriptor_copy.h"
#include "d3d12_descriptor_heap.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_sampler.h"
#include "d3d12_sampler_rules.h"

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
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

/* 只清本次看到的行，不重置"只写一次"的计数。 */
static void
sink_clear(void)
{
   sink_len = 0;
   sink_buf[0] = '\0';
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

/* ---- 设备与表 -------------------------------------------------------------- */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;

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

/* ---- 描述符堆 -------------------------------------------------------------- */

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

/* ---- 分配与内存 ------------------------------------------------------------ */

static void
check_allocations_balanced(void)
{
   int n = d3d12_fake_rt_allocation_count(&rt);
   int i;
   int allocated = 0;
   int deallocated = 0;
   int freed = 0;

   for (i = 0; i < n; i++) {
      const struct d3d12_fake_rt_allocation *rec =
         d3d12_fake_rt_allocation(&rt, i);

      if (rec == NULL)
         continue;
      if (strcmp(rec->name, "pfnAllocateCb") == 0 && rec->hr == S_OK)
         allocated++;
      if (strcmp(rec->name, "pfnDeallocateCb") == 0)
         deallocated++;
   }
   for (i = 0; i < d3d12_fake_backend_memory_call_count(); i++) {
      const struct d3d12_fake_backend_memory_call *rec =
         d3d12_fake_backend_memory_call(i);

      if (rec != NULL && strcmp(rec->name, "memory:free") == 0)
         freed++;
   }
   if (allocated != deallocated + freed)
      fprintf(stderr, "balance: allocated=%d deallocated=%d freed=%d\n",
              allocated, deallocated, freed);
   CHECK(allocated == deallocated + freed);
}

static int
memory_zero(const void *mem, size_t size)
{
   const unsigned char *p = (const unsigned char *)mem;
   size_t i;

   for (i = 0; i < size; i++) {
      if (p[i] != 0)
         return 0;
   }
   return 1;
}

/* ---- 采样器描述与期望值 ---------------------------------------------------- */

/* 用例的采样器：各向异性过滤、三种不同的寻址、比较函数、非零 LOD 偏置与
 * 浮点边框色。用例只改要核对的那一项。 */
static void
sampler_desc_init(D3D12DDI_SAMPLER_DESC_0096 *desc)
{
   memset(desc, 0, sizeof(*desc));
   desc->Filter = D3D12DDI_FILTER_ANISOTROPIC;
   desc->AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   desc->AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_MIRROR;
   desc->AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc->MipLODBias = 1.5f;
   desc->MaxAnisotropy = 8;
   desc->ComparisonFunc = D3D12DDI_COMPARISON_FUNC_LESS_EQUAL;
   desc->FloatBorderColor[0] = 0.25f;
   desc->FloatBorderColor[1] = 0.5f;
   desc->FloatBorderColor[2] = 0.75f;
   desc->FloatBorderColor[3] = 1.0f;
   desc->MinLOD = 0.0f;
   desc->MaxLOD = 15.0f;
   desc->Flags = D3D12DDI_SAMPLER_FLAG_NONE;
}

/* 由描述算出期望的 32 字节：规则换算之后经本架构的函数表打包。 */
static void
expected_pack(const D3D12DDI_SAMPLER_DESC_0096 *desc, uint8_t out[32])
{
   struct d3d12_sampler_params params;
   struct d3d12_texture_rules_error err;
   const struct d3d12_arch_funcs *v10 = d3d12_arch_get(D3D12_ARCH_V10);

   memset(&params, 0, sizeof(params));
   memset(&err, 0, sizeof(err));
   memset(out, 0, 32);
   CHECK(v10 != NULL);
   if (v10 == NULL)
      return;
   if (!d3d12_sampler_params_from_desc(desc, &params, &err)) {
      fprintf(stderr, "FAIL: expected value conversion rejected %s\n",
              err.reason);
      fails++;
      return;
   }
   v10->pack_sampler(&params, out);
}

/* 记录：前 32 字节是期望值，32～55 字节为 0，56～63 字节是所属堆的地址。 */
static void
check_record(unsigned char *mem, uint32_t index, const uint8_t expected[32])
{
   const uint8_t *record = record_at(mem, index);
   uint64_t owner;

   CHECK(memcmp(record, expected, 32) == 0);
   CHECK(memory_zero(record + 32, 24));
   memcpy(&owner, record + 56, sizeof(owner));
   CHECK(owner == (uint64_t)(uintptr_t)mem);
}

/* 着色器可见采样器堆的 GPU 一侧：硬件描述符数组与 CPU 副本相同，保留数组
 * 为 0。 */
static void
check_gpu(unsigned char *mem, uint32_t index)
{
   struct d3d12_descriptor_heap *heap =
      (struct d3d12_descriptor_heap *)mem;
   uint8_t *hw = d3d12_descriptor_heap_hw_cpu(heap);
   uint8_t *reserved = d3d12_descriptor_heap_second_cpu(heap);
   const uint8_t *record = record_at(mem, index);

   CHECK(hw != NULL && reserved != NULL);
   if (hw == NULL || reserved == NULL)
      return;
   CHECK(memcmp(hw + (size_t)index * 32u, record, 32) == 0);
   CHECK(memory_zero(reserved + (size_t)index * 32u, 32));
   /* 其余条目的保留区同样保持 0，采样器不写那一段。 */
   CHECK(memory_zero(reserved, (size_t)index * 32u));
}

/* ---- 1. 两种堆的写出 ------------------------------------------------------- */

static void
case_write(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 cpu_desc =
      make_desc(D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER, 4, 0);
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 gpu_desc =
      make_desc(D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER, 4,
                D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE);
   D3D12DDI_SAMPLER_DESC_0096 desc;
   D3D12DDIARG_CREATE_SAMPLER_0096 args;
   uint8_t expected[32];
   unsigned char *cpu_mem = NULL;
   unsigned char *gpu_mem = NULL;

   CHECK(create_heap(&cpu_desc, &cpu_mem) == S_OK);
   CHECK(create_heap(&gpu_desc, &gpu_mem) == S_OK);
   if (cpu_mem == NULL || gpu_mem == NULL) {
      destroy_heap(cpu_mem);
      destroy_heap(gpu_mem);
      return;
   }

   sampler_desc_init(&desc);
   expected_pack(&desc, expected);
   args.pSamplerDesc = &desc;

   core_table.pfnCreateSampler(make_device(), &args, cpu_at(cpu_mem, 0));
   check_record(cpu_mem, 0, expected);

   core_table.pfnCreateSampler(make_device(), &args, cpu_at(gpu_mem, 0));
   check_record(gpu_mem, 0, expected);
   check_gpu(gpu_mem, 0);

   /* 第二条用比较过滤：参数的比较位与翻转后的比较函数一起体现。 */
   desc.Filter = D3D12DDI_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
   desc.ComparisonFunc = D3D12DDI_COMPARISON_FUNC_GREATER;
   expected_pack(&desc, expected);
   core_table.pfnCreateSampler(make_device(), &args, cpu_at(gpu_mem, 1));
   check_record(gpu_mem, 1, expected);
   check_gpu(gpu_mem, 1);

   /* 第三条记录与第一条相邻：写入只动所选下标，前面的记录不变。 */
   core_table.pfnCreateSampler(make_device(), &args, cpu_at(gpu_mem, 2));
   check_record(gpu_mem, 2, expected);
   check_gpu(gpu_mem, 0);
   check_gpu(gpu_mem, 1);

   destroy_heap(cpu_mem);
   destroy_heap(gpu_mem);
   check_allocations_balanced();
}

/* ---- 2. 描述符拷贝 --------------------------------------------------------- */

static void
case_copy(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 gpu_desc =
      make_desc(D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER, 4,
                D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE);
   D3D12DDI_SAMPLER_DESC_0096 desc;
   D3D12DDIARG_CREATE_SAMPLER_0096 args;
   uint8_t expected[32];
   unsigned char *gpu_mem = NULL;

   CHECK(create_heap(&gpu_desc, &gpu_mem) == S_OK);
   if (gpu_mem == NULL)
      return;

   sampler_desc_init(&desc);
   expected_pack(&desc, expected);
   args.pSamplerDesc = &desc;

   core_table.pfnCreateSampler(make_device(), &args, cpu_at(gpu_mem, 0));
   check_record(gpu_mem, 0, expected);
   check_gpu(gpu_mem, 0);

   core_table.pfnCopyDescriptorsSimple(
      make_device(), 1, cpu_at(gpu_mem, 1), cpu_at(gpu_mem, 0),
      D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER);
   CHECK(memcmp(record_at(gpu_mem, 1), record_at(gpu_mem, 0),
                D3D12_DESCRIPTOR_WRITE_BYTES) == 0);
   check_gpu(gpu_mem, 1);

   /* 复制不改源记录。 */
   check_record(gpu_mem, 0, expected);

   destroy_heap(gpu_mem);
   check_allocations_balanced();
}

/* ---- 3. 拒绝 --------------------------------------------------------------- */

/* 先把第 index 条写成一条有效采样器，再在同一个位置上触发拒绝：记录的 56
 * 字节与 GPU 一侧都回到空描述。 */
static void
expect_empty_after(unsigned char *mem, uint32_t index, int shader_visible)
{
   CHECK(memory_zero(record_at(mem, index), D3D12_DESCRIPTOR_WRITE_BYTES));
   if (shader_visible) {
      struct d3d12_descriptor_heap *heap =
         (struct d3d12_descriptor_heap *)mem;
      uint8_t *hw = d3d12_descriptor_heap_hw_cpu(heap);

      CHECK(hw != NULL);
      if (hw != NULL)
         CHECK(memory_zero(hw + (size_t)index * 32u, 32));
   }
}

static void
case_wrong_heap(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 rtv_desc =
      make_desc(D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, 4, 0);
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 dsv_desc =
      make_desc(D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV, 4, 0);
   D3D12DDI_SAMPLER_DESC_0096 desc;
   D3D12DDIARG_CREATE_SAMPLER_0096 args;
   uint8_t before[D3D12_DESCRIPTOR_WRITE_BYTES];
   unsigned char *rtv_mem = NULL;
   unsigned char *dsv_mem = NULL;

   CHECK(create_heap(&rtv_desc, &rtv_mem) == S_OK);
   CHECK(create_heap(&dsv_desc, &dsv_mem) == S_OK);
   if (rtv_mem == NULL || dsv_mem == NULL) {
      destroy_heap(rtv_mem);
      destroy_heap(dsv_mem);
      return;
   }

   sampler_desc_init(&desc);
   args.pSamplerDesc = &desc;

   /* 两种非采样器堆各以真实句柄触发拒绝：记录先填哨兵值，拒绝之后逐字节
    * 不变（既不写采样器记录，也不写空记录）。 */
   memset(before, 0x5a, sizeof(before));
   memcpy(record_at(rtv_mem, 3), before, sizeof(before));
   sink_reset();
   core_table.pfnCreateSampler(make_device(), &args, cpu_at(rtv_mem, 3));
   CHECK(sink_contains("is not in a SAMPLER heap"));
   CHECK(memcmp(record_at(rtv_mem, 3), before, sizeof(before)) == 0);

   memset(before, 0xa5, sizeof(before));
   memcpy(record_at(dsv_mem, 1), before, sizeof(before));
   sink_reset();
   core_table.pfnCreateSampler(make_device(), &args, cpu_at(dsv_mem, 1));
   CHECK(sink_contains("is not in a SAMPLER heap"));
   CHECK(memcmp(record_at(dsv_mem, 1), before, sizeof(before)) == 0);

   destroy_heap(rtv_mem);
   destroy_heap(dsv_mem);
   check_allocations_balanced();
}

static unsigned
hw_max_anisotropy_field(const uint8_t *hw);

/* 表外取值的一条表内采样器写进第 index 条记录：记录与按规则换算后再打包的
 * 32 字节相同、不是空描述，GPU 一侧同步；line 非空时日志里有这一行原因。 */
static void
expect_fixup_written(unsigned char *mem, uint32_t index,
                     const D3D12DDI_SAMPLER_DESC_0096 *desc, const char *line)
{
   D3D12DDIARG_CREATE_SAMPLER_0096 args;
   uint8_t expected[32];

   expected_pack(desc, expected);
   args.pSamplerDesc = desc;
   sink_reset();
   core_table.pfnCreateSampler(make_device(), &args, cpu_at(mem, index));
   if (line != NULL)
      CHECK(sink_contains(line));
   CHECK(!sink_contains("written empty"));
   CHECK(!memory_zero(record_at(mem, index), 32));
   check_record(mem, index, expected);
   check_gpu(mem, index);
}

static void
case_invalid_params(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 gpu_desc =
      make_desc(D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER, 4,
                D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE);
   D3D12DDI_SAMPLER_DESC_0096 desc;
   D3D12DDIARG_CREATE_SAMPLER_0096 args;
   uint8_t expected[32];
   uint8_t again_record_flags_0x10[32]; /* Flags=0x10 一条换算后再打包的结果 */
   unsigned char *gpu_mem = NULL;

   sink_reset();
   CHECK(create_heap(&gpu_desc, &gpu_mem) == S_OK);
   if (gpu_mem == NULL)
      return;
   sampler_desc_init(&desc);
   expected_pack(&desc, expected);
   args.pSamplerDesc = &desc;

   /* 先写一条有效记录，再逐项给表外取值：记录按规则换成的缺省值照写，每个
    * 字段写一行原因。 */
   core_table.pfnCreateSampler(make_device(), &args, cpu_at(gpu_mem, 2));
   check_record(gpu_mem, 2, expected);

   desc.Filter = 0x3f; /* 位域上拼得出，但不在过滤枚举的 40 个取值里。 */
   expect_fixup_written(gpu_mem, 2, &desc,
                        "Filter=63 (0x3f) is not a D3D12 filter value");

   sampler_desc_init(&desc);
   desc.AddressU = 0;
   expect_fixup_written(gpu_mem, 2, &desc,
                        "AddressU=0 (0x0) is not a texture address mode, WRAP "
                        "is used");

   /* 各向异性过滤（sampler_desc_init 的过滤）带 17：钳到 16，不写原因。 */
   sampler_desc_init(&desc);
   desc.MaxAnisotropy = 17;
   expect_fixup_written(gpu_mem, 2, &desc, NULL);
   CHECK(hw_max_anisotropy_field(record_at(gpu_mem, 2)) == 15);

   /* 比较过滤带 9：按从不。不带比较的过滤不读这一项，见 case_board_inputs。 */
   sampler_desc_init(&desc);
   desc.Filter = D3D12DDI_FILTER_COMPARISON_ANISOTROPIC;
   desc.ComparisonFunc = 9;
   expect_fixup_written(gpu_mem, 2, &desc,
                        "ComparisonFunc=9 (0x9) is not in 1..8 with a "
                        "comparison filter, NEVER is used");

   sampler_desc_init(&desc);
   desc.Flags = 0x8;
   expect_fixup_written(gpu_mem, 2, &desc,
                        "Flags=8 (0x8) has unknown bits, they are ignored");

   /* 同一字段第二次只计数，不再写整行。 */
   sampler_desc_init(&desc);
   desc.Flags = 0x10;
   expected_pack(&desc, again_record_flags_0x10);
   args.pSamplerDesc = &desc;
   sink_clear();
   core_table.pfnCreateSampler(make_device(), &args, cpu_at(gpu_mem, 2));
   CHECK(!sink_contains("Flags=16"));
   check_record(gpu_mem, 2, again_record_flags_0x10);

   /* 描述包装为空：写原因，不写记录（第 2 条仍是上面写成的一条）；采样器描述
    * 为空：写原因，记录写成空。 */
   sampler_desc_init(&desc);
   sink_reset();
   core_table.pfnCreateSampler(make_device(), NULL, cpu_at(gpu_mem, 2));
   CHECK(sink_contains("desc is NULL, DestDescriptor.ptr="));
   CHECK(sink_contains("the sampler record is not written"));
   check_record(gpu_mem, 2, again_record_flags_0x10);
   check_gpu(gpu_mem, 2);

   args.pSamplerDesc = NULL;
   sink_reset();
   core_table.pfnCreateSampler(make_device(), &args, cpu_at(gpu_mem, 2));
   CHECK(sink_contains("pSamplerDesc is NULL, the sampler record is written "
                       "empty"));
   expect_empty_after(gpu_mem, 2, 1);

   /* 设备句柄为空与目的句柄为空：不写记录。 */
   args.pSamplerDesc = &desc;
   sink_reset();
   core_table.pfnCreateSampler(make_device(), &args, cpu_at(gpu_mem, 3));
   CHECK(!memory_zero(record_at(gpu_mem, 3), D3D12_DESCRIPTOR_WRITE_BYTES));

   sink_reset();
   {
      D3D12DDI_HDEVICE none;
      D3D12DDI_CPU_DESCRIPTOR_HANDLE dest;

      memset(&none, 0, sizeof(none));
      dest = cpu_at(gpu_mem, 2);
      core_table.pfnCreateSampler(none, &args, dest);
      CHECK(sink_contains("hDevice is NULL"));
      expect_empty_after(gpu_mem, 2, 1);

      sink_reset();
      memset(&dest, 0, sizeof(dest));
      core_table.pfnCreateSampler(make_device(), &args, dest);
      CHECK(sink_contains("DestDescriptor.ptr=0"));
      expect_empty_after(gpu_mem, 2, 1);
   }

   destroy_heap(gpu_mem);
   check_allocations_balanced();
}

/* 设备没有按架构函数表时不编码，记录写空并写原因。 */
static void
case_no_arch_table(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 gpu_desc =
      make_desc(D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER, 4,
                D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE);
   D3D12DDI_SAMPLER_DESC_0096 desc;
   D3D12DDIARG_CREATE_SAMPLER_0096 args;
   const struct d3d12_arch_funcs *saved;
   unsigned char *gpu_mem = NULL;

   CHECK(create_heap(&gpu_desc, &gpu_mem) == S_OK);
   if (gpu_mem == NULL)
      return;
   sampler_desc_init(&desc);
   args.pSamplerDesc = &desc;

   sink_reset();
   saved = dev_mem.arch_funcs;
   dev_mem.arch_funcs = NULL;
   core_table.pfnCreateSampler(make_device(), &args, cpu_at(gpu_mem, 3));
   CHECK(sink_contains("has no per-arch function table with pack_sampler"));
   expect_empty_after(gpu_mem, 3, 1);
   dev_mem.arch_funcs = saved;

   destroy_heap(gpu_mem);
   check_allocations_balanced();
}

/* ---- 4. 静态采样器编码 ------------------------------------------------------ */

/* 静态采样器描述的共用字段：线性过滤、三种寻址夹到边、无比较、无各向异性。 */
static void
static_sampler_init(D3D12DDI_STATIC_SAMPLER_0100 *desc)
{
   memset(desc, 0, sizeof(*desc));
   desc->Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR;
   desc->AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc->AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc->AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc->MipLODBias = 0.0f;
   desc->MaxAnisotropy = 1;
   desc->ComparisonFunc = D3D12DDI_COMPARISON_FUNC_ALWAYS;
   desc->MinLOD = 0.0f;
   desc->MaxLOD = 15.0f;
   desc->ShaderRegister = 2;
   desc->RegisterSpace = 1;
   desc->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_PIXEL;
   desc->Flags = D3D12DDI_SAMPLER_FLAG_NONE;
}

static void
case_static_border_colors(void)
{
   static const struct {
      unsigned color;
      uint32_t r, g, b, a;
      int is_uint;
   } cases[] = {
      { D3D12DDI_STATIC_BORDER_COLOR_TRANSPARENT_BLACK, 0, 0, 0, 0, 0 },
      { D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK, 0, 0, 0, 0x3f800000u, 0 },
      { D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_WHITE, 0x3f800000u, 0x3f800000u,
        0x3f800000u, 0x3f800000u, 0 },
      { D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK_UINT, 0, 0, 0, 1, 1 },
      { D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_WHITE_UINT, 1, 1, 1, 1, 1 },
   };
   D3D12DDI_STATIC_SAMPLER_0100 desc;
   unsigned c;

   sink_reset();
   for (c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
      uint8_t out[32];
      uint8_t expected[32];
      uint32_t word;
      struct d3d12_sampler_params params;
      struct d3d12_texture_rules_error err;
      const struct d3d12_arch_funcs *v10 = d3d12_arch_get(D3D12_ARCH_V10);


      static_sampler_init(&desc);
      desc.BorderColor = (D3D12DDI_STATIC_BORDER_COLOR)cases[c].color;

      memset(out, 0x5a, sizeof(out));
      memset(expected, 0, sizeof(expected));
      memset(&params, 0, sizeof(params));
      memset(&err, 0, sizeof(err));
      CHECK(d3d12_static_sampler_encode(&dev_mem, &desc, out));
      CHECK(v10 != NULL);
      if (v10 == NULL)
         continue;
      CHECK(d3d12_sampler_params_from_static(&desc, &params, &err));
      v10->pack_sampler(&params, expected);
      CHECK(memcmp(out, expected, 32) == 0);

      /* 边框色的第 4～7 字是 R、G、B、A。 */
      memcpy(&word, out + 16, sizeof(word));
      CHECK(word == cases[c].r);
      memcpy(&word, out + 20, sizeof(word));
      CHECK(word == cases[c].g);
      memcpy(&word, out + 24, sizeof(word));
      CHECK(word == cases[c].b);
      memcpy(&word, out + 28, sizeof(word));
      CHECK(word == cases[c].a);
      CHECK(params.uint_border_color == (unsigned)cases[c].is_uint);
   }

   /* 表外的边框色：按透明黑编码，写一行原因（寄存器、空间、字段与原值）。 */
   static_sampler_init(&desc);
   desc.BorderColor = (D3D12DDI_STATIC_BORDER_COLOR)5;
   sink_reset();
   {
      D3D12DDI_STATIC_SAMPLER_0100 black = desc;
      uint8_t out[32];
      uint8_t expected[32];

      black.BorderColor = D3D12DDI_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
      memset(expected, 0x77, sizeof(expected));
      CHECK(d3d12_static_sampler_encode(&dev_mem, &black, expected));
      memset(out, 0x5a, sizeof(out));
      CHECK(d3d12_static_sampler_encode(&dev_mem, &desc, out));
      CHECK(memcmp(out, expected, sizeof(out)) == 0);
      CHECK(sink_contains("d3d12_static_sampler_encode: static sampler "
                          "register 2 space 1: BorderColor=5 (0x5) is not a "
                          "static border color, TRANSPARENT_BLACK is used"));
   }

   /* 输出为空、描述为空与设备为空：各写原因，输出（非空时）写空。 */
   sink_reset();
   CHECK(!d3d12_static_sampler_encode(&dev_mem, &desc, NULL));
   CHECK(sink_contains("out is NULL"));

   sink_reset();
   {
      uint8_t out[32];

      memset(out, 0x5a, sizeof(out));
      CHECK(!d3d12_static_sampler_encode(&dev_mem, NULL, out));
      CHECK(memory_zero(out, sizeof(out)));
      CHECK(sink_contains("static sampler desc is NULL"));
   }

   static_sampler_init(&desc);
   sink_reset();
   {
      uint8_t out[32];

      memset(out, 0x5a, sizeof(out));
      CHECK(!d3d12_static_sampler_encode(NULL, &desc, out));
      CHECK(memory_zero(out, sizeof(out)));
      CHECK(sink_contains("has no per-arch function table with pack_sampler"));
   }

}

/* ---- 5. 开发板实测的输入 ---------------------------------------------------- */

/* 硬件描述第 2 字的两项各向异性字段：位 16～20 是 Maximum anisotropy（存值减 1），
 * 位 24～25 是 LOD algorithm（0 Isotropic，3 Anisotropic）。 */
static unsigned
hw_max_anisotropy_field(const uint8_t *hw)
{
   uint32_t word;

   memcpy(&word, hw + 8, sizeof(word));
   return (word >> 16) & 0x1fu;
}

static unsigned
hw_lod_algorithm(const uint8_t *hw)
{
   uint32_t word;

   memcpy(&word, hw + 8, sizeof(word));
   return (word >> 24) & 0x3u;
}

/* -gsh 的表内点采样采样器：探针源码给 MaxAnisotropy=1，开发板上 pfnCreateSampler
 * 收到 0（日志原文 "MaxAnisotropy=0 is not in 1..16"）；其余字段按探针源码。 */
static void
board_point_desc(D3D12DDI_SAMPLER_DESC_0096 *desc)
{
   memset(desc, 0, sizeof(*desc));
   desc->Filter = D3D12DDI_FILTER_MIN_MAG_MIP_POINT;
   desc->AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc->AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc->AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc->MipLODBias = 0.0f;
   desc->MaxAnisotropy = 0;
   desc->ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER;
   desc->MinLOD = 0.0f;
   desc->MaxLOD = 3.402823466e+38f;
   desc->Flags = D3D12DDI_SAMPLER_FLAG_NONE;
}

/* -gsh 的静态点采样器：开发板实测 MaxAnisotropy=0，寄存器 0、空间 0。 */
static void
board_point_static(D3D12DDI_STATIC_SAMPLER_0100 *desc)
{
   memset(desc, 0, sizeof(*desc));
   desc->Filter = D3D12DDI_FILTER_MIN_MAG_MIP_POINT;
   desc->AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc->AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc->AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc->MipLODBias = 0.0f;
   desc->MaxAnisotropy = 0;
   desc->ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER;
   desc->BorderColor = D3D12DDI_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
   desc->MinLOD = 0.0f;
   desc->MaxLOD = 3.402823466e+38f;
   desc->ShaderRegister = 0;
   desc->RegisterSpace = 0;
   desc->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   desc->Flags = D3D12DDI_SAMPLER_FLAG_NONE;
}

/* 一条表内采样器写进第 index 条记录：不写拒绝行，记录与按规则换算后再打包的
 * 32 字节相同且不是空描述，各向异性两项字段是期望值。 */
static void
expect_written(unsigned char *mem, uint32_t index,
               const D3D12DDI_SAMPLER_DESC_0096 *desc, unsigned lod_algorithm,
               unsigned max_field)
{
   D3D12DDIARG_CREATE_SAMPLER_0096 args;
   uint8_t expected[32];

   args.pSamplerDesc = desc;
   sink_reset();
   core_table.pfnCreateSampler(make_device(), &args, cpu_at(mem, index));
   CHECK(!sink_contains("sampler record rejected"));
   CHECK(!memory_zero(record_at(mem, index), 32));
   expected_pack(desc, expected);
   check_record(mem, index, expected);
   check_gpu(mem, index);
   CHECK(hw_lod_algorithm(record_at(mem, index)) == lod_algorithm);
   CHECK(hw_max_anisotropy_field(record_at(mem, index)) == max_field);
}

/* 一条静态采样器编出 32 字节：回 true，不写拒绝行，结果不是空描述，各向异性两项
 * 字段是期望值。 */
static void
expect_static_encoded(const D3D12DDI_STATIC_SAMPLER_0100 *desc,
                      unsigned lod_algorithm, unsigned max_field)
{
   uint8_t out[32];

   memset(out, 0x5a, sizeof(out));
   sink_reset();
   CHECK(d3d12_static_sampler_encode(&dev_mem, desc, out));
   CHECK(!sink_contains("static sampler rejected"));
   CHECK(!memory_zero(out, sizeof(out)));
   CHECK(hw_lod_algorithm(out) == lod_algorithm);
   CHECK(hw_max_anisotropy_field(out) == max_field);
}

static void
case_board_inputs(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 gpu_desc =
      make_desc(D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER, 8,
                D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE);
   D3D12DDI_SAMPLER_DESC_0096 desc;
   D3D12DDI_STATIC_SAMPLER_0100 sdesc;
   unsigned char *gpu_mem = NULL;

   CHECK(create_heap(&gpu_desc, &gpu_mem) == S_OK);
   if (gpu_mem == NULL)
      return;

   /* 点过滤与线性过滤带 MaxAnisotropy=0：记录非空，各向异性关。 */
   board_point_desc(&desc);
   expect_written(gpu_mem, 0, &desc, 0, 0);
   desc.Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR;
   expect_written(gpu_mem, 1, &desc, 0, 0);

   /* 各向异性过滤带 16：各向异性开，字段存 15。 */
   board_point_desc(&desc);
   desc.Filter = D3D12DDI_FILTER_ANISOTROPIC;
   desc.MaxAnisotropy = 16;
   expect_written(gpu_mem, 2, &desc, 3, 15);

   /* 各向异性过滤带 0：关掉各向异性（vkd3d-proton 按 maxAnisotropy < 1 关）。 */
   desc.MaxAnisotropy = 0;
   expect_written(gpu_mem, 3, &desc, 0, 0);

   /* 点过滤带 17：不是各向异性的过滤不读这一项，记录照写。 */
   board_point_desc(&desc);
   desc.MaxAnisotropy = 17;
   expect_written(gpu_mem, 4, &desc, 0, 0);

   /* -tex 的采样器子测试的表内采样器，开发板实测 ComparisonFunc=0：点过滤、
    * 三线性过滤与各向异性 16 都照写；不带比较的过滤带 9 也照写。 */
   board_point_desc(&desc);
   desc.MaxAnisotropy = 1;
   desc.ComparisonFunc = (D3D12DDI_COMPARISON_FUNC)0;
   expect_written(gpu_mem, 5, &desc, 0, 0);
   desc.Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR;
   expect_written(gpu_mem, 6, &desc, 0, 0);
   desc.Filter = D3D12DDI_FILTER_ANISOTROPIC;
   desc.MaxAnisotropy = 16;
   expect_written(gpu_mem, 7, &desc, 3, 15);
   desc.ComparisonFunc = (D3D12DDI_COMPARISON_FUNC)9;
   expect_written(gpu_mem, 7, &desc, 3, 15);

   /* 比较过滤带 0：照写，比较函数按从不，写一行原因。 */
   board_point_desc(&desc);
   desc.Filter = D3D12DDI_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR;
   desc.ComparisonFunc = (D3D12DDI_COMPARISON_FUNC)0;
   expect_written(gpu_mem, 6, &desc, 0, 0);
   CHECK(sink_contains("ComparisonFunc=0 (0x0) is not in 1..8 with a "
                       "comparison filter, NEVER is used"));

   /* 这里不再调 check_allocations_balanced：假后端的内存调用记录只存前 16 条，
    * 本组的第五块着色器可见堆的释放落在记录之外。分配是否配平由前几组的核对
    * 与拆设备后的 "unreleased after teardown: allocations=0" 一行覆盖。 */
   destroy_heap(gpu_mem);

   /* 静态采样器：开发板实测的点过滤带 0，线性过滤带 0，各向异性过滤带 16。 */
   board_point_static(&sdesc);
   expect_static_encoded(&sdesc, 0, 0);
   sdesc.Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR;
   expect_static_encoded(&sdesc, 0, 0);
   sdesc.Filter = D3D12DDI_FILTER_ANISOTROPIC;
   sdesc.MaxAnisotropy = 16;
   expect_static_encoded(&sdesc, 3, 15);

   /* -tex 的采样器子测试里根签名的两个静态采样器。第一个是开发板实测：各向异性
    * 过滤、三种寻址重复、MaxAnisotropy=16、ComparisonFunc=0。第二个按探针源码：
    * 比较过滤、三种寻址边框、ComparisonFunc=4、不透明白边框、寄存器 1。 */
   sdesc.AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   sdesc.AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   sdesc.AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   sdesc.ComparisonFunc = (D3D12DDI_COMPARISON_FUNC)0;
   expect_static_encoded(&sdesc, 3, 15);
   CHECK(!sink_contains("ComparisonFunc=0"));

   sdesc.Filter = D3D12DDI_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
   sdesc.AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_BORDER;
   sdesc.AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_BORDER;
   sdesc.AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_BORDER;
   sdesc.MaxAnisotropy = 1;
   sdesc.ComparisonFunc = D3D12DDI_COMPARISON_FUNC_LESS_EQUAL;
   sdesc.BorderColor = D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_WHITE;
   sdesc.ShaderRegister = 1;
   expect_static_encoded(&sdesc, 0, 0);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   create_device();
   setup_table();

   case_write();
   case_copy();
   case_wrong_heap();
   case_invalid_params();
   case_no_arch_table();
   case_static_border_colors();
   case_board_inputs();

   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0, shaders=0, pipeline states=0"));
   CHECK(d3d12_device_live_count() == 0);

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_sampler_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
