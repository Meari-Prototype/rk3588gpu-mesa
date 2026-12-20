/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 描述符堆纯函数的单测（meson test，套件 d3d12，名称 D12-BIND-DHEAP (rules)；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_descriptor_heap_rules.h 与 d3d12_bind_layout.h（header-only，
 * 不建堆、不写日志）。用例与模块文档 rk3588gpu-win/docs/d3d12/binding/descriptor-heaps/ 的
 * design.md 对应：
 *   1. 记录 64 字节的三段偏移、四类增量、三套套号、辅助数组宏、两个上限。
 *   2. 建堆参数：Type 取 0～4 与 0xFFFFFFFF；Flags 取 0、1、2、3、4；
 *      NodeMask 取 0、1、2；NumDescriptors 取 0、1、2048、2049、4080、4081、1000000、
 *      1000001 与 UINT_MAX。每次拒绝核对原因串与 HRESULT。
 *   3. 记录区字节数、对象头相加后是否放得进 SIZE_T、64 位乘法与加法的边界。
 *   4. 着色器可见堆的三段偏移，以及分配字节数不小于个数乘 64。
 *   5. CPU 句柄到下标：对齐、越界、起点为 0；GPU 句柄的编码与解码：序号、64 的
 *      整数倍、个数。
 *   6. 记录 56～63 字节的所属堆地址，其余字节不被改写。
 *
 * 输入说明：枚举按
 * d3d12umddi.h 的取值与未定取值逐个输入。两个上限用能力 1082 的现值
 * （views=1000000、samplers=4080）。CPU 句柄的换算用开发板实测的地址堆起点
 * 0x102000000 作为记录区起点；这不是一块描述符堆的 GPU 句柄。GPU 句柄的六例
 * 按 GPU 句柄的编码规则（起点加下标乘 64）与 "GPU descriptor handle
 * encoding" 一节；按 DDI 类型给出的句柄另用开发板实测的两块堆（探针 -tex 的
 * tex_minlod：序号 1 的 12 条视图堆、序号 2 的 2 条采样器堆）。
 */
// 文档：D12-BIND-DHEAP

#include "d3d12_descriptor_heap_rules.h"

#include <stdio.h>
#include <string.h>

_Static_assert(E_INVALIDARG == (HRESULT)0x80070057, "E_INVALIDARG");
_Static_assert(E_OUTOFMEMORY == (HRESULT)0x8007000E, "E_OUTOFMEMORY");
_Static_assert(sizeof(size_t) == 4 || sizeof(size_t) == 8,
               "this test builds for 32-bit or 64-bit SIZE_T");
_Static_assert(D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS == 1000000u,
               "1082 view limit");
_Static_assert(D3D12_BIND_MAX_SHADER_VISIBLE_SAMPLERS == 4080u,
               "1082 sampler limit");
_Static_assert(D3D12_DXIL_BINDING_AUX_SET == 2, "aux set");
_Static_assert(D3D12_DXIL_BINDING_AUX_BINDING == 0, "aux binding");
_Static_assert(D3D12_DXIL_BINDING_AUX_UNIT_BYTES == 8, "aux unit");
_Static_assert(D3D12_DXIL_BINDING_AUX_SLOT_BYTES == 32, "aux slot");
_Static_assert(D3D12_DXIL_BINDING_AUX_RAW_OFFSET == 0, "aux raw");
_Static_assert(D3D12_DXIL_BINDING_AUX_TYPED_OFFSET == 8, "aux typed");
_Static_assert(D3D12_DXIL_BINDING_AUX_COUNTER_ADDRESS == 16, "aux counter");
_Static_assert(D3D12_DXIL_BINDING_AUX_LAYOUT_UNTYPED == 0, "layout untyped");
_Static_assert(D3D12_DXIL_BINDING_AUX_LAYOUT_TYPED == 1, "layout typed");
_Static_assert(D3D12_DXIL_BINDING_AUX_LAYOUT_STRIDE == 4, "layout stride");
_Static_assert(D3D12_DXIL_BINDING_AUX_LAYOUT_COUNTER == 2, "layout counter");

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 开发板实测的地址堆起点。描述符堆的 GPU 地址按起点加下标乘 64 的规则换算。 */
#define BOARD_ADDRESS_HEAP_START 0x102000000ull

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

static void
check_accept(const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc,
             uint64_t header)
{
   struct d3d12_descriptor_heap_rules_error err;
   uint64_t record = 0;
   uint64_t expect;
   size_t got;

   memset(&err, 0x5a, sizeof(err));
   err.hr = (HRESULT)0x11111111;
   memcpy(err.reason, "sentinel", 9);

   CHECK(d3d12_descriptor_heap_check(desc, header, &err) == S_OK);
   CHECK(err.hr == (HRESULT)0x11111111);
   CHECK(strcmp(err.reason, "sentinel") == 0);

   got = d3d12_descriptor_heap_private_bytes(desc, header, &err);
   expect = header + (uint64_t)desc->NumDescriptors * 64u;
   CHECK(got == (size_t)expect);
   CHECK(got != 0);
   CHECK(err.hr == (HRESULT)0x11111111);
   CHECK(strcmp(err.reason, "sentinel") == 0);

   CHECK(d3d12_descriptor_heap_record_bytes(desc->NumDescriptors, &record) ==
         1);
   CHECK(record == (uint64_t)desc->NumDescriptors * 64u);
   CHECK(d3d12_descriptor_heap_check(desc, header, NULL) == S_OK);
   CHECK(d3d12_descriptor_heap_private_bytes(desc, header, NULL) == got);
}

static void
check_reject(const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc,
             uint64_t header, HRESULT hr, const char *reason)
{
   struct d3d12_descriptor_heap_rules_error err;

   memset(&err, 0, sizeof(err));
   CHECK(d3d12_descriptor_heap_check(desc, header, &err) == hr);
   CHECK(err.hr == hr);
   CHECK(strcmp(err.reason, reason) == 0);

   memset(&err, 0, sizeof(err));
   CHECK(d3d12_descriptor_heap_private_bytes(desc, header, &err) == 0);
   CHECK(err.hr == hr);
   CHECK(strcmp(err.reason, reason) == 0);

   CHECK(d3d12_descriptor_heap_check(desc, header, NULL) == hr);
   CHECK(d3d12_descriptor_heap_private_bytes(desc, header, NULL) == 0);
}

static void
case_names_and_increment(void)
{
   static const unsigned types[] = {0, 1, 2, 3};
   unsigned i;

   CHECK(strcmp(d3d12_descriptor_heap_type_name(0), "CBV_SRV_UAV") == 0);
   CHECK(strcmp(d3d12_descriptor_heap_type_name(1), "SAMPLER") == 0);
   CHECK(strcmp(d3d12_descriptor_heap_type_name(2), "RTV") == 0);
   CHECK(strcmp(d3d12_descriptor_heap_type_name(3), "DSV") == 0);
   CHECK(strcmp(d3d12_descriptor_heap_type_name(4), "UNKNOWN") == 0);
   CHECK(strcmp(d3d12_descriptor_heap_type_name(0xFFFFFFFFu), "UNKNOWN") == 0);

   for (i = 0; i < 4; i++)
      CHECK(d3d12_descriptor_increment(types[i]) == 64u);
   CHECK(d3d12_descriptor_increment(4) == 0);
   CHECK(d3d12_descriptor_increment(0xFFFFFFFFu) == 0);
   CHECK(d3d12_descriptor_heap_is_shader_visible(0) == 0);
   CHECK(d3d12_descriptor_heap_is_shader_visible(1) == 0);
   CHECK(d3d12_descriptor_heap_is_shader_visible(2) == 1);
   CHECK(d3d12_descriptor_heap_is_shader_visible(3) == 1);
}

/* 合法取值。个数、标志、类型与节点掩码按单测要求的集合逐个放进一份合法描述。
 * 着色器可见的视图堆收到 1000000，采样器堆收到 4080；CPU 侧堆收到更大的个数。 */
static void
case_accept(void)
{
   static const unsigned cpu_counts[] = {
      1, 2048, 2049, 4080, 4081, 1000000, 1000001,
#if SIZE_MAX > 0xFFFFFFFFu
      0xFFFFFFFFu,
#else
      /* 32 位 SIZE_T：0xFFFFFFFF 条记录（256 GiB）放不进 SIZE_T，CPU 侧堆能收的
       * 最大个数是 SIZE_MAX / 64。 */
      (unsigned)(SIZE_MAX / 64u),
#endif
   };
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc;
   unsigned i;

   for (i = 0; i < sizeof(cpu_counts) / sizeof(cpu_counts[0]); i++) {
      desc = make_desc(0, cpu_counts[i], 0, 0);
      check_accept(&desc, 0);
      desc = make_desc(0, cpu_counts[i], 1, 1);
      check_accept(&desc, 16);
      desc = make_desc(1, cpu_counts[i], 0, 0);
      check_accept(&desc, 0);
      desc = make_desc(2, cpu_counts[i], 1, 0);
      check_accept(&desc, 0);
      desc = make_desc(3, cpu_counts[i], 0, 1);
      check_accept(&desc, 8);
   }

   desc = make_desc(0, 1, 2, 0);
   check_accept(&desc, 0);
   desc = make_desc(0, 2048, 2, 1);
   check_accept(&desc, 0);
   desc = make_desc(0, 2049, 3, 0);
   check_accept(&desc, 0);
   desc = make_desc(0, 1000000, 2, 1);
   check_accept(&desc, 32);
   desc = make_desc(0, 1000000, 3, 0);
   check_accept(&desc, 0);

   desc = make_desc(1, 1, 2, 0);
   check_accept(&desc, 0);
   desc = make_desc(1, 2048, 2, 1);
   check_accept(&desc, 0);
   desc = make_desc(1, 2048, 3, 0);
   check_accept(&desc, 0);
   desc = make_desc(1, 2049, 2, 0);
   check_accept(&desc, 0);
   desc = make_desc(1, 4080, 2, 1);
   check_accept(&desc, 0);
   desc = make_desc(1, 4080, 3, 0);
   check_accept(&desc, 0);

   /* 对象头加上 64 字节记录后恰好等于 SIZE_MAX（SIZE_T 的位宽由架构决定）。 */
   desc = make_desc(0, 1, 0, 0);
   check_accept(&desc, (uint64_t)SIZE_MAX - 64u);
   CHECK(d3d12_descriptor_heap_private_bytes(&desc, (uint64_t)SIZE_MAX - 64u,
                                             NULL) == SIZE_MAX);
}

static void
case_reject(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc;

   check_reject(NULL, 0, E_INVALIDARG, "descriptor heap: desc=NULL");

   desc = make_desc(4, 1, 0, 0);
   check_reject(&desc, 0, E_INVALIDARG,
                "descriptor heap: Type=4 is not 0, 1, 2 or 3");
   desc = make_desc(0xFFFFFFFFu, 1, 1, 1);
   check_reject(&desc, 0, E_INVALIDARG,
                "descriptor heap: Type=4294967295 is not 0, 1, 2 or 3");

   desc = make_desc(0, 1, 4, 0);
   check_reject(&desc, 0, E_INVALIDARG,
                "descriptor heap: Flags=0x4 has bits other than "
                "CPU_VISIBLE (0x1) and SHADER_VISIBLE (0x2)");
   desc = make_desc(1, 1, 0x80000000u, 0);
   check_reject(&desc, 0, E_INVALIDARG,
                "descriptor heap: Flags=0x80000000 has bits other than "
                "CPU_VISIBLE (0x1) and SHADER_VISIBLE (0x2)");

   desc = make_desc(2, 1, 2, 0);
   check_reject(&desc, 0, E_INVALIDARG,
                "descriptor heap: Type=RTV (2), Flags=0x2; an RTV or DSV "
                "heap cannot be shader visible");
   desc = make_desc(3, 16, 3, 1);
   check_reject(&desc, 0, E_INVALIDARG,
                "descriptor heap: Type=DSV (3), Flags=0x3; an RTV or DSV "
                "heap cannot be shader visible");

   desc = make_desc(0, 0, 0, 0);
   check_reject(&desc, 0, E_INVALIDARG,
                "descriptor heap: NumDescriptors=0");
   desc = make_desc(1, 0, 2, 1);
   check_reject(&desc, 0, E_INVALIDARG,
                "descriptor heap: NumDescriptors=0");

   desc = make_desc(0, 1000001, 2, 0);
   check_reject(&desc, 0, E_INVALIDARG,
                "descriptor heap: Type=CBV_SRV_UAV, NumDescriptors=1000001 "
                "exceeds 1000000");
   desc = make_desc(0, 0xFFFFFFFFu, 3, 1);
   check_reject(&desc, 0, E_INVALIDARG,
                "descriptor heap: Type=CBV_SRV_UAV, NumDescriptors=4294967295 "
                "exceeds 1000000");

   desc = make_desc(1, 4081, 2, 0);
   check_reject(&desc, 0, E_INVALIDARG,
                "descriptor heap: Type=SAMPLER, NumDescriptors=4081 "
                "exceeds 4080");
   desc = make_desc(1, 1000000, 2, 0);
   check_reject(&desc, 0, E_INVALIDARG,
                "descriptor heap: Type=SAMPLER, NumDescriptors=1000000 "
                "exceeds 4080");
   desc = make_desc(1, 1000001, 3, 1);
   check_reject(&desc, 0, E_INVALIDARG,
                "descriptor heap: Type=SAMPLER, NumDescriptors=1000001 "
                "exceeds 4080");

   desc = make_desc(0, 1, 0, 2);
   check_reject(&desc, 0, E_INVALIDARG,
                "descriptor heap: NodeMask=2 is not 0 or 1");

   /* 多项同时不合法时，按固定次序只报告第一项。 */
   desc = make_desc(4, 0, 4, 2);
   check_reject(&desc, UINT64_MAX, E_INVALIDARG,
                "descriptor heap: Type=4 is not 0, 1, 2 or 3");
   desc = make_desc(2, 1, 6, 0);
   check_reject(&desc, 0, E_INVALIDARG,
                "descriptor heap: Flags=0x6 has bits other than "
                "CPU_VISIBLE (0x1) and SHADER_VISIBLE (0x2)");
   desc = make_desc(0, 0, 0, 2);
   check_reject(&desc, UINT64_MAX, E_INVALIDARG,
                "descriptor heap: NumDescriptors=0");
   desc = make_desc(0, 1, 0, 2);
   check_reject(&desc, UINT64_MAX, E_INVALIDARG,
                "descriptor heap: NodeMask=2 is not 0 or 1");

   desc = make_desc(0, 1, 0, 0);
   check_reject(&desc, UINT64_MAX, E_OUTOFMEMORY,
                "descriptor heap: header_bytes=18446744073709551615 plus "
                "record_bytes=64 does not fit in SIZE_T");
   check_reject(&desc, UINT64_MAX - 63u, E_OUTOFMEMORY,
                "descriptor heap: header_bytes=18446744073709551552 plus "
                "record_bytes=64 does not fit in SIZE_T");
}

static void
case_overflow(void)
{
   uint64_t out = 1;
   size_t total = 1;
   const uint64_t mul_limit = UINT64_MAX / 64u;

   CHECK(d3d12_descriptor_heap_mul(0, 64, &out) == 1);
   CHECK(out == 0);
   CHECK(d3d12_descriptor_heap_mul(mul_limit, 64, &out) == 1);
   CHECK(out == mul_limit * 64u);
   CHECK(d3d12_descriptor_heap_mul(mul_limit + 1u, 64, &out) == 0);
   CHECK(d3d12_descriptor_heap_mul(2, 64, NULL) == 0);
   CHECK(d3d12_descriptor_heap_record_bytes(mul_limit, &out) == 1);
   CHECK(d3d12_descriptor_heap_record_bytes(mul_limit + 1u, &out) == 0);
   CHECK(d3d12_descriptor_heap_record_bytes(1, NULL) == 0);

   CHECK(d3d12_descriptor_heap_add(UINT64_MAX, 0, &out) == 1);
   CHECK(out == UINT64_MAX);
   CHECK(d3d12_descriptor_heap_add(UINT64_MAX, 1, &out) == 0);
   CHECK(d3d12_descriptor_heap_add(1, 1, NULL) == 0);

   CHECK(d3d12_descriptor_heap_fits_size_t(0, 0, &total) == 1);
   CHECK(total == 0);
#if SIZE_MAX > 0xFFFFFFFFu
   CHECK(d3d12_descriptor_heap_fits_size_t(0, UINT64_MAX, &total) == 1);
   CHECK(total == SIZE_MAX);
   CHECK(d3d12_descriptor_heap_fits_size_t(UINT64_MAX, 0, &total) == 1);
   CHECK(total == SIZE_MAX);
   CHECK(d3d12_descriptor_heap_fits_size_t(UINT64_MAX, 1, &total) == 0);
#else
   /* 32 位 SIZE_T：SIZE_MAX 就是边界，64 位的最大值放不进 SIZE_T。各架构都核到
    * 自己的边界：恰好放得下与多 1 字节。 */
   CHECK(d3d12_descriptor_heap_fits_size_t(0, SIZE_MAX, &total) == 1);
   CHECK(total == SIZE_MAX);
   CHECK(d3d12_descriptor_heap_fits_size_t(SIZE_MAX, 0, &total) == 1);
   CHECK(total == SIZE_MAX);
   CHECK(d3d12_descriptor_heap_fits_size_t(SIZE_MAX, 1, &total) == 0);
   CHECK(d3d12_descriptor_heap_fits_size_t(0, UINT64_MAX, &total) == 0);
   CHECK(d3d12_descriptor_heap_fits_size_t(UINT64_MAX, 0, &total) == 0);
   CHECK(d3d12_descriptor_heap_fits_size_t(UINT64_MAX, 1, &total) == 0);
#endif
   CHECK(d3d12_descriptor_heap_fits_size_t(1, 1, NULL) == 0);
}

static void
check_view_layout(uint64_t count)
{
   struct d3d12_descriptor_gpu_layout layout;
   struct d3d12_descriptor_heap_rules_error err;
   uint64_t hw = count * 32u;
   uint64_t span = count * 64u;

   memset(&err, 0x5a, sizeof(err));
   err.hr = (HRESULT)0x11111111;
   CHECK(d3d12_descriptor_heap_gpu_layout(0, 2, count, &layout, &err) == S_OK);
   CHECK(err.hr == (HRESULT)0x11111111);
   CHECK(layout.hw_offset == 0);
   CHECK(layout.hw_bytes == hw);
   CHECK(layout.second_offset == hw);
   CHECK(layout.second_bytes == hw);
   CHECK(layout.tail_offset == span);
   CHECK(layout.tail_bytes == 32u);
   CHECK(layout.bytes == span + 32u);
   CHECK(layout.bytes >= span);
}

static void
check_sampler_layout(uint64_t count)
{
   struct d3d12_descriptor_gpu_layout layout;
   uint64_t hw = count * 32u;
   uint64_t span = count * 64u;

   CHECK(d3d12_descriptor_heap_gpu_layout(1, 3, count, &layout, NULL) ==
         S_OK);
   CHECK(layout.hw_offset == 0);
   CHECK(layout.hw_bytes == hw);
   CHECK(layout.second_offset == hw);
   CHECK(layout.second_bytes == hw);
   CHECK(layout.tail_offset == 0);
   CHECK(layout.tail_bytes == 0);
   CHECK(layout.bytes == span);
}

static void
case_gpu_layout(void)
{
   struct d3d12_descriptor_gpu_layout layout;
   struct d3d12_descriptor_gpu_layout untouched;
   struct d3d12_descriptor_heap_rules_error err;
   const uint64_t too_wide = UINT64_MAX / 32u;

   check_view_layout(1);
   check_view_layout(3);
   check_view_layout(2049);
   check_view_layout(1000000);
   check_view_layout(UINT64_MAX / 64u);
   check_sampler_layout(1);
   check_sampler_layout(3);
   check_sampler_layout(2048);
   check_sampler_layout(4080);
   check_sampler_layout(UINT64_MAX / 64u);

   memset(&layout, 0, sizeof(layout));
   CHECK(d3d12_descriptor_heap_gpu_layout(0, 0, 4, &layout, NULL) == S_OK);
   CHECK(layout.bytes == 0);
   CHECK(layout.hw_bytes == 0);
   CHECK(layout.second_bytes == 0);
   CHECK(layout.tail_bytes == 0);
   CHECK(d3d12_descriptor_heap_gpu_layout(2, 1, 1000001, &layout, NULL) ==
         S_OK);
   CHECK(layout.bytes == 0);
   CHECK(d3d12_descriptor_heap_gpu_layout(3, 0, 1, &layout, NULL) == S_OK);
   CHECK(layout.bytes == 0);

   memset(&untouched, 0xa5, sizeof(untouched));
   layout = untouched;
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_descriptor_heap_gpu_layout(2, 2, 1, &layout, &err) ==
         E_INVALIDARG);
   CHECK(memcmp(&layout, &untouched, sizeof(layout)) == 0);
   CHECK(strcmp(err.reason,
                "descriptor heap: Type=RTV (2), Flags=0x2; an RTV or DSV "
                "heap cannot be shader visible") == 0);

   layout = untouched;
   CHECK(d3d12_descriptor_heap_gpu_layout(4, 2, 1, &layout, &err) ==
         E_INVALIDARG);
   CHECK(memcmp(&layout, &untouched, sizeof(layout)) == 0);
   CHECK(d3d12_descriptor_heap_gpu_layout(0, 4, 1, &layout, &err) ==
         E_INVALIDARG);
   CHECK(strcmp(err.reason,
                "descriptor heap: Flags=0x4 has bits other than "
                "CPU_VISIBLE (0x1) and SHADER_VISIBLE (0x2)") == 0);
   CHECK(d3d12_descriptor_heap_gpu_layout(0, 2, 0, &layout, &err) ==
         E_INVALIDARG);
   CHECK(strcmp(err.reason, "descriptor heap: NumDescriptors=0") == 0);
   CHECK(d3d12_descriptor_heap_gpu_layout(0, 2, 1, NULL, &err) ==
         E_INVALIDARG);
   CHECK(strcmp(err.reason, "descriptor heap: layout=NULL") == 0);

   layout = untouched;
   CHECK(d3d12_descriptor_heap_gpu_layout(0, 2, too_wide, &layout, &err) ==
         E_OUTOFMEMORY);
   CHECK(memcmp(&layout, &untouched, sizeof(layout)) == 0);
   CHECK(strcmp(err.reason,
                "descriptor heap: count=576460752303423487 times 64 "
                "overflows uint64") == 0);
   CHECK(d3d12_descriptor_heap_gpu_layout(1, 2, too_wide, &layout, NULL) ==
         E_OUTOFMEMORY);
}

static void
check_one_index(uint64_t start, uint32_t count, uint64_t handle, int ok,
                uint32_t expect)
{
   uint32_t index = 0xFFFFFFFFu;

   CHECK(d3d12_descriptor_cpu_index(start, handle, count, &index) == ok);
   if (ok)
      CHECK(index == expect);
   else
      CHECK(index == 0xFFFFFFFFu || index == expect);
}

/* GPU 句柄：编码与解码互为逆运算，解码同时核序号、64 的整数倍与个数。期望值
 * 按 GPU 句柄的编码规则（起点加下标乘 64）与 "GPU descriptor handle
 * encoding" 一节。 */
static void
check_gpu_handle(uint32_t serial, uint32_t index, uint64_t handle)
{
   uint32_t got = 0xFFFFFFFFu;

   CHECK(d3d12_descriptor_gpu_handle_encode(serial, index) == handle);
   CHECK(d3d12_descriptor_gpu_index(handle, serial, index + 1u, &got) == 1);
   CHECK(got == index);
   /* 翻译库（dxil-spirv opcodes/dxil/dxil_resources.cpp 653～703 行）把局部根
    * 签名表里的句柄按低 32 位右移 6 位换算堆下标，与本编码的低位一致。 */
   CHECK((uint32_t)(handle & 0xFFFFFFFFu) >> 6 == index);
}

static void
case_gpu_handles(void)
{
   const uint64_t base = 0x10000;
   uint32_t index = 0xFFFFFFFFu;
   uint32_t count;
   uint32_t serial;

   /* 六例：序号与下标的各种取值，含高位置位的序号与大堆的下标。 */
   check_gpu_handle(0x1u, 0u, 0x0000000100000000ull);
   check_gpu_handle(0x2u, 5u, 0x0000000200000140ull);
   check_gpu_handle(0xffffu, 999999u, 0x0000ffff03d08fc0ull);
   check_gpu_handle(0x7u, 2047u, 0x000000070001ffc0ull);
   check_gpu_handle(0x80000000u, 1u, 0x8000000000000040ull);

   /* 第二例在着色器一侧再加表的起点、寄存器号与范围起点：句柄只给出 5，
    * 加 3、2、减 1 之后是 9（同 expect 文件第二行括号里的用法）。 */
   {
      uint64_t handle = d3d12_descriptor_gpu_handle_encode(0x2u, 5u);

      CHECK(d3d12_descriptor_gpu_index(handle, 0x2u, 6u, &index) == 1);
      CHECK(index + 3u + 2u - 1u == 9u);
   }

   /* 序号不符、低位不是 64 的整数倍、下标越界各一例，均不写下标。 */
   index = 0xFFFFFFFFu;
   CHECK(d3d12_descriptor_gpu_index(0x0000000200000140ull, 0x3u, 8u,
                                    &index) == 0);
   CHECK(index == 0xFFFFFFFFu);
   CHECK(d3d12_descriptor_gpu_index(0x0000000200000140ull + 32u, 0x2u, 8u,
                                    &index) == 0);
   CHECK(index == 0xFFFFFFFFu);
   CHECK(d3d12_descriptor_gpu_index(0x0000000200000140ull, 0x2u, 5u,
                                    &index) == 0);
   CHECK(index == 0xFFFFFFFFu);
   /* 同上三例在边界上：下标正好等于个数、低位为 63、序号 0 与 0xffffffff。 */
   CHECK(d3d12_descriptor_gpu_index(
            d3d12_descriptor_gpu_handle_encode(0x1u, 4u), 0x1u, 4u,
            &index) == 0);
   CHECK(d3d12_descriptor_gpu_index(0x000000010000003full, 0x1u, 4u,
                                    &index) == 0);
   CHECK(d3d12_descriptor_gpu_index(0x0000000000000000ull, 0x1u, 4u,
                                    &index) == 0);
   CHECK(d3d12_descriptor_gpu_index(
            d3d12_descriptor_gpu_handle_encode(0xffffffffu, 0u), 0xffffffffu,
            4u, &index) == 1);
   CHECK(index == 0u);
   /* 序号 0 是 CPU 侧堆，没有 GPU 句柄；个数为 0 与 index 为空都不写。 */
   CHECK(d3d12_descriptor_gpu_index(
            d3d12_descriptor_gpu_handle_encode(0x0u, 0u), 0x0u, 1u,
            &index) == 0);
   serial = 0x1u;
   count = 0u;
   CHECK(d3d12_descriptor_gpu_index(
            d3d12_descriptor_gpu_handle_encode(serial, 0u), serial, count,
            &index) == 0);
   CHECK(d3d12_descriptor_gpu_index(
            d3d12_descriptor_gpu_handle_encode(serial, 0u), serial, 1u,
            NULL) == 0);

   /* 下标乘 64 只占低 32 位：1000000 条的堆最后一个下标的低位是 0x03d08fc0。 */
   CHECK((uint32_t)(d3d12_descriptor_gpu_handle_encode(0x1u, 999999u) &
                    0xFFFFFFFFu) == 0x03d08fc0u);
   /* CPU 句柄仍然按真实地址的差值换算，与 GPU 句柄的编码无关。 */
   CHECK(d3d12_descriptor_cpu_index(base, base + 64u, 4u, &index) == 1);
   CHECK(index == 1u);
}

static void
case_handles(void)
{
   const uint64_t base = 0x10000;

   check_one_index(base, 4, base, 1, 0);
   check_one_index(base, 4, base + 64u, 1, 1);
   check_one_index(base, 4, base + 3u * 64u, 1, 3);
   check_one_index(base, 4, base + 4u * 64u, 0, 0xFFFFFFFFu);
   check_one_index(base, 4, base + 32u, 0, 0xFFFFFFFFu);
   check_one_index(base, 4, base - 1u, 0, 0xFFFFFFFFu);
   check_one_index(0, 4, 0, 0, 0xFFFFFFFFu);
   check_one_index(0, 4, base, 0, 0xFFFFFFFFu);
   check_one_index(base, 0, base, 0, 0xFFFFFFFFu);

   CHECK(d3d12_descriptor_cpu_index(base, base, 1, NULL) == 0);

   /* 起点靠近 2^64，区间末端加出来会回绕。下标仍按差值判断。 */
   check_one_index(UINT64_MAX - 63u, 1, UINT64_MAX - 63u, 1, 0);
   check_one_index(UINT64_MAX - 63u, 1, UINT64_MAX, 0, 0xFFFFFFFFu);

   check_one_index(BOARD_ADDRESS_HEAP_START, 4, BOARD_ADDRESS_HEAP_START, 1,
                   0);
   check_one_index(BOARD_ADDRESS_HEAP_START, 4,
                   BOARD_ADDRESS_HEAP_START + 64u, 1, 1);
   check_one_index(BOARD_ADDRESS_HEAP_START, 4,
                   BOARD_ADDRESS_HEAP_START + 4u * 64u, 0, 0xFFFFFFFFu);
   check_one_index(BOARD_ADDRESS_HEAP_START, 1000000,
                   BOARD_ADDRESS_HEAP_START + 999999ull * 64u, 1, 999999u);
   check_one_index(BOARD_ADDRESS_HEAP_START, 1000000,
                   BOARD_ADDRESS_HEAP_START + 1000000ull * 64u, 0,
                   0xFFFFFFFFu);

   case_gpu_handles();
}

/* 驱动交给运行时的 GPU 句柄按 DDI 类型给出，32 位构建里同样保留高 32 位的
 * 序号。输入是开发板实测（探针 -tex 的 tex_minlod，x64 与 x86 的建堆行相同）：
 * 12 个描述符的着色器可见 CBV/SRV/UAV 堆，建堆行 "gpu handle 0x100000000
 * (serial 1)"；2 个描述符的采样器堆，"gpu handle 0x200000000 (serial 2)"。
 * 探针每轮的 SRV 表从第 r*3 条起、UAV 表在第 r*3+2 条，四轮的采样器表依次是
 * 第 0、0、1、1 条。开发板实测的上传行 "table handle
 * 0x0 ... gpu start 0x0 descriptors 12"），0 换不回任何着色器可见堆。 */
static void
case_gpu_handle_ddi(void)
{
   static const uint32_t sampler_at[4] = {0u, 0u, 1u, 1u};
   const D3D12DDI_GPU_DESCRIPTOR_HANDLE view = d3d12_descriptor_gpu_handle(1u, 0u);
   const D3D12DDI_GPU_DESCRIPTOR_HANDLE samp = d3d12_descriptor_gpu_handle(2u, 0u);
   uint32_t index;
   unsigned r;

   CHECK(sizeof(view.ptr) == 8u);
   CHECK(view.ptr == 0x0000000100000000ull);
   CHECK(samp.ptr == 0x0000000200000000ull);
   CHECK(d3d12_descriptor_gpu_handle(0u, 0u).ptr == 0u);
   CHECK(d3d12_descriptor_gpu_handle(2u, 1u).ptr == 0x0000000200000040ull);
   for (r = 0; r < 4u; r++) {
      index = 0xFFFFFFFFu;
      CHECK(d3d12_descriptor_gpu_index(view.ptr + (uint64_t)(r * 3u) * 64u, 1u,
                                       12u, &index) == 1);
      CHECK(index == r * 3u);
      index = 0xFFFFFFFFu;
      CHECK(d3d12_descriptor_gpu_index(view.ptr + (uint64_t)(r * 3u + 2u) * 64u,
                                       1u, 12u, &index) == 1);
      CHECK(index == r * 3u + 2u);
      index = 0xFFFFFFFFu;
      CHECK(d3d12_descriptor_gpu_index(samp.ptr + (uint64_t)sampler_at[r] * 64u,
                                       2u, 2u, &index) == 1);
      CHECK(index == sampler_at[r]);
   }
   index = 0xFFFFFFFFu;
   CHECK(d3d12_descriptor_gpu_index(0x0ull, 1u, 12u, &index) == 0);
   CHECK(d3d12_descriptor_gpu_index(0x0ull, 2u, 2u, &index) == 0);
   CHECK(index == 0xFFFFFFFFu);
}

static void
case_owner(void)
{
   unsigned char record[D3D12_DESCRIPTOR_RECORD_BYTES];
   const uint64_t heap = 0x0123456789ABCDEFULL;
   unsigned i;

   memset(record, 0xa5, sizeof(record));
   d3d12_descriptor_record_set_owner(record, heap);
   for (i = 0; i < D3D12_DESCRIPTOR_OWNER_OFFSET; i++)
      CHECK(record[i] == 0xa5);
   CHECK(d3d12_descriptor_record_owner(record) == heap);
   CHECK(memcmp(record + D3D12_DESCRIPTOR_OWNER_OFFSET, &heap, 8) == 0);

   d3d12_descriptor_record_set_owner(record, 0);
   CHECK(d3d12_descriptor_record_owner(record) == 0);
   for (i = 0; i < D3D12_DESCRIPTOR_OWNER_OFFSET; i++)
      CHECK(record[i] == 0xa5);

   d3d12_descriptor_record_set_owner(NULL, heap);
   CHECK(d3d12_descriptor_record_owner(NULL) == 0);
}

int
main(void)
{
   case_names_and_increment();
   case_accept();
   case_reject();
   case_overflow();
   case_gpu_layout();
   case_handles();
   case_gpu_handle_ddi();
   case_owner();

   printf("d3d12_descriptor_heap_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
