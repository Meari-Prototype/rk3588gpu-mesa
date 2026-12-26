/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 堆描述纯函数的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架
 * 约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_heap_rules.h（header-only，不链接 d3d12_heap.c）。用例与
 * 模块文档 rk3588gpu-win/docs/d3d12/memory/heaps/ 的 design.md、reference.md 逐条对应：
 *   1. 每次拒绝的字段名、原值与原因短语：ByteSize、Alignment、MemoryPool、
 *      CPUPageProperty、Flags、两个节点掩码与空的描述指针。
 *   2. 堆描述的取值逐项：ByteSize 取 0、1、65535、65536、65537、0xFE000000、
 *      0xFE000001 与取整回绕的两级；Alignment 取 0、4096、65536、4 MiB、
 *      8 MiB；MemoryPool 取 0、1、2；CPUPageProperty 取 0、1、2、3；Flags 逐位
 *      与非法位（含 0115 起的隐含堆位 0x80）；两个节点掩码取 0、1、2。开发板上
 *      还没见过的枚举按头文件的"未定""未指定"取值逐项输入（NOT_AVAILABLE、
 *      FLAG_NONE）。
 *   3. 64 KiB 取整、GPU 地址对齐与地址堆的容纳判定：地址堆用开发板实测的
 *      [0x102000000, 0x200000000)，另取第一次解除映射的 0x1FF400000 与回绕、
 *      长度 0 的边界。
 *   4. 内存对象要的 Vulkan 属性位：CPU 不可见只要 DEVICE_LOCAL；写合并与写回
 *      都要 DEVICE_LOCAL、HOST_VISIBLE、HOST_COHERENT，不要 HOST_CACHED。
 *   5. RKG_ALLOC_PRIV2 的逐字段填法：Magic、Version 2、Size 取整、Alignment 0、
 *      其余为 0；NOT_AVAILABLE 置 NO_CPU_VISIBLE。
 *   6. 每次拒绝的返回码：ByteSize 取整回绕返回 E_OUTOFMEMORY，其余返回
 *      E_INVALIDARG。
 *   7. 堆描述的文本：七个字段的写法、最大取值的长度、空描述与截断。
 *
 * 输入说明：开发板实测的堆描述有两组。一组是 ByteSize=18446744073709551615
 * （UINT64_MAX），只记下这一个字段，其余字段取默认堆的取值。另一组是
 * 七个字段齐全的六种：Alignment 65536 与 4194304，MemoryPool=0，
 * CPUPageProperty 0、1、2，Flags 在 CPU 不能映射时是 0x26、能映射时是 0x2e
 * （多出 COHERENT_SYSTEMWIDE），两个节点掩码 1。枚举按
 * d3d12umddi.h 的全部取值与边界逐个输入；地址堆区间
 * [0x102000000, 0x200000000) 与第一次解除映射的 va=0x1FF400000 按开发板实测
 * 取值输入。RKG_ALLOC_PRIV2 与 Vulkan 属性位的数值用编译期断言核对。
 */
// 文档：D12-MEM-HEAP

#include "d3d12_heap_rules.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan_core.h>

/* 共享契约 RKG_ALLOC_PRIV2 的布局、本头文件的常量与 Vulkan 属性位的数值。
 * 头文件不引 Vulkan 头，这里用编译期断言把两边钉在一起。 */
_Static_assert(sizeof(RKG_ALLOC_PRIV) == 32, "RKG_ALLOC_PRIV is 32 bytes");
_Static_assert(sizeof(RKG_ALLOC_PRIV2) == 48, "RKG_ALLOC_PRIV2 is 48 bytes");
_Static_assert(offsetof(RKG_ALLOC_PRIV2, Size) == 32,
               "RKG_ALLOC_PRIV2.Size at offset 32");
_Static_assert(offsetof(RKG_ALLOC_PRIV2, Alignment) == 40,
               "RKG_ALLOC_PRIV2.Alignment at offset 40");
_Static_assert(offsetof(RKG_ALLOC_PRIV2, Reserved) == 44,
               "RKG_ALLOC_PRIV2.Reserved at offset 44");
_Static_assert(D3D12_HEAP_SIZE_GRANULARITY == 65536,
               "the heap granularity is 64 KiB");
_Static_assert(D3D12_HEAP_ALIGNMENT_64K == 65536,
               "the 64 KiB alignment matches the granularity");
_Static_assert(D3D12_HEAP_ALIGNMENT_4M == 4194304,
               "the 4 MiB alignment is 4 MiB");
_Static_assert((unsigned)D3D12_HEAP_VK_MEMORY_DEVICE_LOCAL ==
                  (unsigned)VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
               "DEVICE_LOCAL bit matches Vulkan");
_Static_assert((unsigned)D3D12_HEAP_VK_MEMORY_HOST_VISIBLE ==
                  (unsigned)VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
               "HOST_VISIBLE bit matches Vulkan");
_Static_assert((unsigned)D3D12_HEAP_VK_MEMORY_HOST_COHERENT ==
                  (unsigned)VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
               "HOST_COHERENT bit matches Vulkan");

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 开发板实测的地址堆区间：整窗 [0x100000000, 0x200000000) 里可分配的一段。 */
#define BOARD_ADDRESS_HEAP_START 0x102000000ull
#define BOARD_ADDRESS_HEAP_SIZE 0xFE000000ull

/* 构造一个全部字段都合法的堆描述，再按参数替换。 */
static D3D12DDIARG_CREATEHEAP_0001
make_desc(uint64_t byte_size, uint64_t alignment,
          D3D12DDI_MEMORY_POOL pool, D3D12DDI_CPU_PAGE_PROPERTY page,
          unsigned flags, unsigned creation_node, unsigned visible_node)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ByteSize = byte_size;
   desc.Alignment = alignment;
   desc.MemoryPool = pool;
   desc.CPUPageProperty = page;
   desc.Flags = (D3D12DDI_HEAP_FLAGS)flags;
   desc.CreationNodeMask = creation_node;
   desc.VisibleNodeMask = visible_node;
   return desc;
}

static void
check_accept(const D3D12DDIARG_CREATEHEAP_0001 *desc)
{
   struct d3d12_heap_rules_error err = {"unchanged", 0x1234, "unchanged",
                                        (HRESULT)0x1234};

   CHECK(d3d12_heap_desc_valid(desc, &err) == 1);
   CHECK(strcmp(err.field, "unchanged") == 0);
   CHECK(err.value == 0x1234);
   CHECK(err.hr == (HRESULT)0x1234);
}

static void
check_reject(const D3D12DDIARG_CREATEHEAP_0001 *desc, const char *field,
             unsigned long long value, const char *reason)
{
   struct d3d12_heap_rules_error err = {"", 0, "", S_OK};

   CHECK(d3d12_heap_desc_valid(desc, &err) == 0);
   CHECK(err.field != NULL && strcmp(err.field, field) == 0);
   CHECK(err.value == value);
   CHECK(err.reason != NULL && strcmp(err.reason, reason) == 0);
   /* 返回码：只有 ByteSize 取整回绕返回 E_OUTOFMEMORY，其余都是 E_INVALIDARG。 */
   CHECK(err.hr == (strcmp(reason, "rounding to 64 KiB overflows") == 0
                       ? E_OUTOFMEMORY
                       : E_INVALIDARG));
}

/* 组 1：合法的取值逐项。大小、对齐、池、CPU 页属性、标志与两个节点掩码各自
 * 单独换一个值；另取堆描述的五种常见组合（默认、上传、回读、自定义写合并与
 * 写回）。 */
static void
case_desc_accept(void)
{
   static const uint64_t sizes[] = {
      1, 65535, 65536, 65537, 0xFE000000ull, 0xFE000001ull,
   };
   static const uint64_t alignments[] = {
      0, D3D12_HEAP_ALIGNMENT_64K, D3D12_HEAP_ALIGNMENT_4M,
   };
   static const unsigned pools[] = {
      D3D12DDI_MEMORY_POOL_L0, D3D12DDI_MEMORY_POOL_L1,
   };
   static const unsigned pages[] = {
      D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,
      D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE,
      D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK,
   };
   static const unsigned flags[] = {
      0,
      D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
      D3D12DDI_HEAP_FLAG_BUFFERS,
      D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES,
      D3D12DDI_HEAP_FLAG_0041_DENY_L0_DEMOTION,
      D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES | D3D12DDI_HEAP_FLAG_BUFFERS |
         D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES |
         D3D12DDI_HEAP_FLAG_0041_DENY_L0_DEMOTION,
   };
   static const unsigned nodes[] = {0, 1};
   D3D12DDIARG_CREATEHEAP_0001 desc;
   unsigned i;

   for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
      desc = make_desc(sizes[i], 0, D3D12DDI_MEMORY_POOL_L0,
                       D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 0, 0);
      check_accept(&desc);
   }

   for (i = 0; i < sizeof(alignments) / sizeof(alignments[0]); i++) {
      desc = make_desc(65536, alignments[i], D3D12DDI_MEMORY_POOL_L1,
                       D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE, 0, 0, 0);
      check_accept(&desc);
   }

   for (i = 0; i < sizeof(pools) / sizeof(pools[0]); i++) {
      desc = make_desc(65536, 0, (D3D12DDI_MEMORY_POOL)pools[i],
                       D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 0, 0);
      check_accept(&desc);
   }

   for (i = 0; i < sizeof(pages) / sizeof(pages[0]); i++) {
      desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                       (D3D12DDI_CPU_PAGE_PROPERTY)pages[i], 0, 0, 0);
      check_accept(&desc);
   }

   for (i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) {
      desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                       D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, flags[i],
                       0, 0);
      check_accept(&desc);
   }

   for (i = 0; i < sizeof(nodes) / sizeof(nodes[0]); i++) {
      desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                       D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0,
                       nodes[i], 0);
      check_accept(&desc);
      desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                       D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 0,
                       nodes[i]);
      check_accept(&desc);
   }

   /* 探针 -mem 要建的几种堆：默认堆（L1，CPU 不可见）、上传（L0 写合并）、
    * 回读（L0 写回）、自定义 L0 写合并、自定义 L0 写回，缓冲堆另带 BUFFERS
    * 位。 */
   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L1,
                    D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE, 0, 1, 1);
   check_accept(&desc);
   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 1, 1);
   check_accept(&desc);
   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK, 0, 1, 1);
   check_accept(&desc);
   desc = make_desc(65536, D3D12_HEAP_ALIGNMENT_4M, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE,
                    D3D12DDI_HEAP_FLAG_BUFFERS, 1, 1);
   check_accept(&desc);
   desc = make_desc(65536, D3D12_HEAP_ALIGNMENT_4M, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK,
                    D3D12DDI_HEAP_FLAG_BUFFERS, 1, 1);
   check_accept(&desc);
}

/* 组 2：每次拒绝的字段名、原值与原因。 */
static void
case_desc_reject(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;
   const uint64_t max_ok = ~(uint64_t)0 - (D3D12_HEAP_SIZE_GRANULARITY - 1);

   /* 描述指针为空。 */
   CHECK(d3d12_heap_desc_valid(NULL, NULL) == 0);
   {
      struct d3d12_heap_rules_error err = {"", 0, "", S_OK};
      CHECK(d3d12_heap_desc_valid(NULL, &err) == 0);
      CHECK(strcmp(err.field, "desc") == 0);
      CHECK(err.value == 0);
      CHECK(strcmp(err.reason, "is NULL") == 0);
      CHECK(err.hr == E_INVALIDARG);
   }

   desc = make_desc(0, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 0, 0);
   check_reject(&desc, "ByteSize", 0, "is zero");

   desc = make_desc(max_ok + 1, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 0, 0);
   check_reject(&desc, "ByteSize", max_ok + 1, "rounding to 64 KiB overflows");
   desc = make_desc(~(uint64_t)0, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 0, 0);
   check_reject(&desc, "ByteSize", ~(uint64_t)0,
                "rounding to 64 KiB overflows");
   /* 开发板实测：运行时交下 ByteSize=18446744073709551615（UINT64_MAX），驱动
    * 只记下了这一个字段；其余字段开发板上没有记下，取默认堆的取值
    * （Alignment 65536、L1、不可映射、BUFFERS、两个节点掩码 1）。回绕的两级边界：
    * UINT64_MAX - 65534 拒绝，UINT64_MAX - 65535 收下。 */
   desc = make_desc(18446744073709551615ull, 65536, D3D12DDI_MEMORY_POOL_L1,
                    D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,
                    D3D12DDI_HEAP_FLAG_BUFFERS, 1, 1);
   check_reject(&desc, "ByteSize", 18446744073709551615ull,
                "rounding to 64 KiB overflows");
   desc.ByteSize = 18446744073709551615ull - 65534;
   check_reject(&desc, "ByteSize", 18446744073709551615ull - 65534,
                "rounding to 64 KiB overflows");
   desc.ByteSize = 18446744073709551615ull - 65535;
   check_accept(&desc);
   /* 上限本身取整后仍是自己，收下。 */
   desc = make_desc(max_ok, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 0, 0);
   check_accept(&desc);

   desc = make_desc(65536, 4096, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 0, 0);
   check_reject(&desc, "Alignment", 4096, "is not 0, 65536 or 4194304");
   desc = make_desc(65536, 65537, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 0, 0);
   check_reject(&desc, "Alignment", 65537, "is not 0, 65536 or 4194304");
   desc = make_desc(65536, 8 * 1024 * 1024, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 0, 0);
   check_reject(&desc, "Alignment", 8 * 1024 * 1024,
                "is not 0, 65536 or 4194304");
   desc = make_desc(65536, 0xFFFFFFFFu, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 0, 0);
   check_reject(&desc, "Alignment", 0xFFFFFFFFu,
                "is not 0, 65536 or 4194304");

   desc = make_desc(65536, 0, (D3D12DDI_MEMORY_POOL)2,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 0, 0);
   check_reject(&desc, "MemoryPool", 2,
                "is not D3D12DDI_MEMORY_POOL_L0 or L1");
   desc = make_desc(65536, 0, (D3D12DDI_MEMORY_POOL)3,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 0, 0);
   check_reject(&desc, "MemoryPool", 3,
                "is not D3D12DDI_MEMORY_POOL_L0 or L1");

   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    (D3D12DDI_CPU_PAGE_PROPERTY)3, 0, 0, 0);
   check_reject(&desc, "CPUPageProperty", 3,
                "is not D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE, "
                "WRITE_COMBINE or WRITE_BACK");

   /* 头文件里没有的位逐个一个，另取已知位与未知位混合的一个。 */
   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0x1, 0, 0);
   check_reject(&desc, "Flags", 0x1, "has unknown bits");
   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0x100, 0, 0);
   check_reject(&desc, "Flags", 0x100, "has unknown bits");
   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0x80000000u, 0,
                    0);
   check_reject(&desc, "Flags", 0x80000000u, "has unknown bits");
   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0x80000066u, 0,
                    0);
   check_reject(&desc, "Flags", 0x80000066u, "has unknown bits");

   /* 开发板实测：运行时建堆时交下的六种堆描述，ByteSize 取运行时照驱动的
    * 分配信息合成出的大小（与资源描述的 Width 相同）。CPU 不能映射的堆
    * Flags=0x26；CPU 能映射的堆（CPUPageProperty 1 与 2）Flags=0x2e，多出的
    * 0x8 是 COHERENT_SYSTEMWIDE。六种都收下。 */
   desc = make_desc(65536, 65536, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE, 0x26, 1, 1);
   check_accept(&desc);
   desc = make_desc(4194304, 4194304, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE, 0x26, 1, 1);
   check_accept(&desc);
   desc = make_desc(67108864, 65536, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE, 0x26, 1, 1);
   check_accept(&desc);
   desc = make_desc(65536, 65536, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0x2e, 1, 1);
   check_accept(&desc);
   desc = make_desc(4194304, 4194304, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0x2e, 1, 1);
   check_accept(&desc);
   desc = make_desc(65536, 65536, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK, 0x2e, 1, 1);
   check_accept(&desc);
   desc = make_desc(4194304, 4194304, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK, 0x2e, 1, 1);
   check_accept(&desc);

   /* COHERENT_SYSTEMWIDE 单独出现、与 BUFFERS 混合、出现在 CPU 不能映射的堆上
    * 都收下：这一位不要求驱动多做什么。 */
   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE,
                    D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE, 0, 0);
   check_accept(&desc);
   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,
                    D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE |
                       D3D12DDI_HEAP_FLAG_BUFFERS,
                    0, 0);
   check_accept(&desc);

   /* 0115 起的隐含堆位（0x80）收下：单独出现、与 BUFFERS 混合都收下，判定为
    * 提交资源的隐含堆（d3d12_heap_desc_implicit）。它与别的位不冲突，也不要求
    * 驱动多做什么。 */
   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,
                    D3D12DDI_HEAP_FLAG_0115_IMPLICIT, 0, 0);
   check_accept(&desc);
   CHECK(d3d12_heap_desc_implicit(&desc));
   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,
                    D3D12DDI_HEAP_FLAG_0115_IMPLICIT |
                       D3D12DDI_HEAP_FLAG_BUFFERS,
                    0, 0);
   check_accept(&desc);
   CHECK(d3d12_heap_desc_implicit(&desc));
   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE,
                    D3D12DDI_HEAP_FLAG_BUFFERS, 0, 0);
   check_accept(&desc);
   CHECK(!d3d12_heap_desc_implicit(&desc));
   CHECK(!d3d12_heap_desc_implicit(NULL));

   /* PRIMARY 现在收下：这一位表示堆放交换链缓冲，建法由可显示资源的判定与计划
    * 决定（模块文档 rk3588gpu-win/docs/d3d12/present/displayable/）。堆描述的校验只看得到堆，
    * 不合格的资源形状由那一侧按自己的原因拒绝。单独与混合 BUFFERS、混合
    * COHERENT_SYSTEMWIDE 都收下。 */
   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE,
                    D3D12DDI_HEAP_FLAG_PRIMARY |
                       D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE,
                    0, 0);
   check_accept(&desc);
   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,
                    D3D12DDI_HEAP_FLAG_PRIMARY, 0, 0);
   check_accept(&desc);
   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,
                    D3D12DDI_HEAP_FLAG_PRIMARY | D3D12DDI_HEAP_FLAG_BUFFERS,
                    0, 0);
   check_accept(&desc);
   /* 开发板实测的交换链缓冲堆描述：Flags=0x36（PRIMARY、BUFFERS、
    * NON_RT_DS_TEXTURES、RT_DS_TEXTURES），ByteSize=327680、
    * Alignment=65536、CPU 不能映射。 */
   desc = make_desc(327680, 65536, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE, 0x36, 1, 1);
   check_accept(&desc);

   /* 两个节点掩码只收 0 与 1。 */
   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 2, 0);
   check_reject(&desc, "CreationNodeMask", 2, "is not 0 or 1");
   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 0xFFFFFFFFu,
                    0);
   check_reject(&desc, "CreationNodeMask", 0xFFFFFFFFu, "is not 0 or 1");
   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 0, 2);
   check_reject(&desc, "VisibleNodeMask", 2, "is not 0 or 1");
   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 0,
                    0xFFFFFFFFu);
   check_reject(&desc, "VisibleNodeMask", 0xFFFFFFFFu, "is not 0 or 1");
}

/* 组 3：64 KiB 取整。 */
static void
case_size_rounding(void)
{
   CHECK(d3d12_heap_size_rounded(0) == 0);
   CHECK(d3d12_heap_size_rounded(1) == 65536);
   CHECK(d3d12_heap_size_rounded(65535) == 65536);
   CHECK(d3d12_heap_size_rounded(65536) == 65536);
   CHECK(d3d12_heap_size_rounded(65537) == 131072);
   CHECK(d3d12_heap_size_rounded(0xFE000000ull) == 0xFE000000ull);
   CHECK(d3d12_heap_size_rounded(0xFE000001ull) == 0xFE010000ull);
   CHECK(d3d12_heap_size_rounded(~(uint64_t)0 -
                                 (D3D12_HEAP_SIZE_GRANULARITY - 1)) ==
         ~(uint64_t)0 - (D3D12_HEAP_SIZE_GRANULARITY - 1));
}

/* 组 4：GPU 地址对齐。 */
static void
case_gpu_va_alignment(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;

   desc = make_desc(65536, 0, D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 0, 0);
   CHECK(d3d12_heap_gpu_va_alignment(&desc) == D3D12_HEAP_ALIGNMENT_64K);

   desc = make_desc(65536, D3D12_HEAP_ALIGNMENT_64K,
                    D3D12DDI_MEMORY_POOL_L0,
                    D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 0, 0);
   CHECK(d3d12_heap_gpu_va_alignment(&desc) == D3D12_HEAP_ALIGNMENT_64K);

   desc = make_desc(65536, D3D12_HEAP_ALIGNMENT_4M, D3D12DDI_MEMORY_POOL_L1,
                    D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE, 0, 0, 0);
   CHECK(d3d12_heap_gpu_va_alignment(&desc) == D3D12_HEAP_ALIGNMENT_4M);
}

/* 组 5：内存对象要的 Vulkan 属性位与 CPU 可见判定。 */
static void
case_vk_memory_properties(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;
   unsigned bits;
   unsigned pools[] = {D3D12DDI_MEMORY_POOL_L0, D3D12DDI_MEMORY_POOL_L1};
   unsigned i;

   for (i = 0; i < 2; i++) {
      desc = make_desc(65536, 0, (D3D12DDI_MEMORY_POOL)pools[i],
                       D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE, 0, 0, 0);
      CHECK(d3d12_heap_cpu_visible(&desc) == 0);
      bits = d3d12_heap_vk_memory_properties(&desc);
      CHECK(bits == D3D12_HEAP_VK_MEMORY_DEVICE_LOCAL);
      CHECK((bits & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) == 0);

      desc = make_desc(65536, 0, (D3D12DDI_MEMORY_POOL)pools[i],
                       D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0, 0, 0);
      CHECK(d3d12_heap_cpu_visible(&desc) == 1);
      bits = d3d12_heap_vk_memory_properties(&desc);
      CHECK(bits == (D3D12_HEAP_VK_MEMORY_DEVICE_LOCAL |
                     D3D12_HEAP_VK_MEMORY_HOST_VISIBLE |
                     D3D12_HEAP_VK_MEMORY_HOST_COHERENT));
      CHECK((bits & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) == 0);

      desc = make_desc(65536, 0, (D3D12DDI_MEMORY_POOL)pools[i],
                       D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK, 0, 0, 0);
      CHECK(d3d12_heap_cpu_visible(&desc) == 1);
      bits = d3d12_heap_vk_memory_properties(&desc);
      CHECK(bits == (D3D12_HEAP_VK_MEMORY_DEVICE_LOCAL |
                     D3D12_HEAP_VK_MEMORY_HOST_VISIBLE |
                     D3D12_HEAP_VK_MEMORY_HOST_COHERENT));
      CHECK((bits & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) == 0);
   }
}

/* 组 6：RKG_ALLOC_PRIV2 的逐字段填法。 */
static void
case_alloc_priv2(void)
{
   static const uint64_t sizes[] = {65535, 65537, 0xFE000001ull};
   static const unsigned pages[] = {
      D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,
      D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE,
      D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK,
   };
   D3D12DDIARG_CREATEHEAP_0001 desc;
   RKG_ALLOC_PRIV2 priv;
   unsigned i, j;

   for (i = 0; i < sizeof(pages) / sizeof(pages[0]); i++) {
      for (j = 0; j < sizeof(sizes) / sizeof(sizes[0]); j++) {
         desc = make_desc(sizes[j], 0, D3D12DDI_MEMORY_POOL_L0,
                          (D3D12DDI_CPU_PAGE_PROPERTY)pages[i], 0, 0, 0);
         memset(&priv, 0xA5, sizeof(priv));
         d3d12_heap_alloc_priv2(&desc, &priv);
         CHECK(priv.Base.Magic == RKG_ALLOC_PRIV_MAGIC);
         CHECK(priv.Base.Version == RKG_ALLOC_PRIV_VERSION_2);
         CHECK(priv.Base.Flags ==
               (pages[i] == D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE
                   ? RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE
                   : 0));
         CHECK(priv.Base.BoFlags == 0);
         CHECK(priv.Base.ExclusiveVmSeq == 0);
         CHECK(priv.Base.Label == 0);
         CHECK(priv.Size == d3d12_heap_size_rounded(sizes[j]));
         CHECK(priv.Alignment == 0);
         CHECK(priv.Reserved == 0);
      }
   }
}

/* 组 7：地址堆的容纳判定。 */
static void
case_address_range(void)
{
   /* 开发板实测的地址堆放得下与放不下整窗大小的堆。 */
   CHECK(d3d12_heap_fits_address_range(
            BOARD_ADDRESS_HEAP_SIZE, D3D12_HEAP_ALIGNMENT_4M,
            BOARD_ADDRESS_HEAP_START, BOARD_ADDRESS_HEAP_SIZE) == 1);
   CHECK(d3d12_heap_fits_address_range(
            BOARD_ADDRESS_HEAP_SIZE, D3D12_HEAP_ALIGNMENT_64K,
            BOARD_ADDRESS_HEAP_START, BOARD_ADDRESS_HEAP_SIZE) == 1);
   CHECK(d3d12_heap_fits_address_range(
            BOARD_ADDRESS_HEAP_SIZE + 65536, D3D12_HEAP_ALIGNMENT_4M,
            BOARD_ADDRESS_HEAP_START, BOARD_ADDRESS_HEAP_SIZE) == 0);

   /* 起点没有 4 MiB 对齐时，先抬到对齐处再比：抬掉 0x3FFFFF 字节之后，
    * 原来的整窗大小放不下，少 4 MiB 的放得下。 */
   CHECK(d3d12_heap_fits_address_range(
            BOARD_ADDRESS_HEAP_SIZE, D3D12_HEAP_ALIGNMENT_4M,
            BOARD_ADDRESS_HEAP_START + 1, BOARD_ADDRESS_HEAP_SIZE) == 0);
   CHECK(d3d12_heap_fits_address_range(
            BOARD_ADDRESS_HEAP_SIZE - 4 * 1024 * 1024,
            D3D12_HEAP_ALIGNMENT_4M, BOARD_ADDRESS_HEAP_START + 1,
            BOARD_ADDRESS_HEAP_SIZE) == 1);

   /* 第一次解除映射的起点是开发板实测的 0x1FF400000（pages=2560，即 10 MiB）；
    * 该地址到地址堆末尾 [0x102000000, 0x200000000) 的末尾为 0xC00000 字节
    * （12 MiB）。下面的容纳判定另取一个起点在该地址、长 16 MiB 的堆。 */
   CHECK(d3d12_heap_fits_address_range(0x1000000ull,
                                       D3D12_HEAP_ALIGNMENT_64K,
                                       0x1FF400000ull, 0x1000000ull) == 1);
   CHECK(d3d12_heap_fits_address_range(0x1000001ull,
                                       D3D12_HEAP_ALIGNMENT_64K,
                                       0x1FF400000ull, 0x1000000ull) == 0);

   /* 长度 0、大小为 0、对齐不是 2 的幂、区间回绕都不算放得下。 */
   CHECK(d3d12_heap_fits_address_range(1, D3D12_HEAP_ALIGNMENT_64K,
                                       BOARD_ADDRESS_HEAP_START, 0) == 0);
   CHECK(d3d12_heap_fits_address_range(0, D3D12_HEAP_ALIGNMENT_64K,
                                       BOARD_ADDRESS_HEAP_START,
                                       BOARD_ADDRESS_HEAP_SIZE) == 0);
   CHECK(d3d12_heap_fits_address_range(65536, 0, BOARD_ADDRESS_HEAP_START,
                                       BOARD_ADDRESS_HEAP_SIZE) == 0);
   CHECK(d3d12_heap_fits_address_range(65536, 3, BOARD_ADDRESS_HEAP_START,
                                       BOARD_ADDRESS_HEAP_SIZE) == 0);
   CHECK(d3d12_heap_fits_address_range(0x1000, 0x1000, ~(uint64_t)0 - 0xFFFull,
                                       0x1000) == 0);

   /* 区间恰好结束在 2^64 的写法按回绕拒绝；到 2^64 - 1 结尾的收下。 */
   CHECK(d3d12_heap_fits_address_range(0xFFFull, 0x1000,
                                       ~(uint64_t)0 - 0xFFFull, 0xFFFull) == 1);
   CHECK(d3d12_heap_fits_address_range(1, 1, 0, ~(uint64_t)0) == 1);
}

/* 组 8：堆描述的文本。入参行与拒绝行用它写出七个字段。 */
static void
case_desc_text(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;
   char text[D3D12_HEAP_DESC_TEXT_SIZE];
   char small[16];

   /* 开发板实测的 ByteSize（UINT64_MAX），其余字段取默认堆的取值。 */
   desc = make_desc(18446744073709551615ull, 65536, D3D12DDI_MEMORY_POOL_L1,
                    D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,
                    D3D12DDI_HEAP_FLAG_BUFFERS, 1, 1);
   CHECK(strcmp(d3d12_heap_desc_text(&desc, text, sizeof(text)),
                "ByteSize=18446744073709551615 Alignment=65536 MemoryPool=1 "
                "CPUPageProperty=0 Flags=0x4 CreationNodeMask=1 "
                "VisibleNodeMask=1") == 0);

   /* 全零的描述：头文件里"未指定"一类的取值（L0、NOT_AVAILABLE、
    * HEAP_FLAG_NONE、节点掩码 0）。 */
   memset(&desc, 0, sizeof(desc));
   CHECK(strcmp(d3d12_heap_desc_text(&desc, text, sizeof(text)),
                "ByteSize=0 Alignment=0 MemoryPool=0 CPUPageProperty=0 "
                "Flags=0x0 CreationNodeMask=0 VisibleNodeMask=0") == 0);

   /* 每个字段取最大值：容量 D3D12_HEAP_DESC_TEXT_SIZE 装得下，不截断。 */
   memset(&desc, 0xFF, sizeof(desc));
   d3d12_heap_desc_text(&desc, text, sizeof(text));
   CHECK(strlen(text) == 181);
   CHECK(strstr(text, "VisibleNodeMask=4294967295") != NULL);

   /* 描述为空写 NULL；缓冲太小时截断并以 '\0' 结尾；没有缓冲时回空串。 */
   CHECK(strcmp(d3d12_heap_desc_text(NULL, text, sizeof(text)), "NULL") == 0);
   d3d12_heap_desc_text(&desc, small, sizeof(small));
   CHECK(strlen(small) == sizeof(small) - 1);
   CHECK(strcmp(d3d12_heap_desc_text(&desc, NULL, 0), "") == 0);
}

/* 应用堆的容纳判定、地址堆的四档与失败行的限频（D12-MEM-GVA，模块文档
 * memory/gpu-va/）。首窗取开发板实测的 [0x102000000, 0x200000000)。 */
static void
case_app_range_levels_burst(void)
{
   const uint64_t as_start = 0x102000000ull, as_size = 0xFE000000ull;
   const uint64_t win = 0x100000000ull;
   const uint64_t guard_win = win - 0x10000ull; /* PanVK 报的每窗可用长度 */

   /* 数据窗口径：放得进一个数据窗就收 */
   CHECK(d3d12_heap_fits_app_range(0xFE010000ull, 65536, win, as_start,
                                   as_size));
   CHECK(d3d12_heap_fits_app_range(win, 65536, win, as_start, as_size));
   CHECK(!d3d12_heap_fits_app_range(win + 0x10000ull, 65536, win, as_start,
                                    as_size));
   /* PanVK 报的每窗可用长度（4 GiB 减去窗顶 64 KiB）：恰好放得下，多 64 KiB
    * 放不下。隔离段在窗顶、窗起点 4 GiB 对齐，4 MiB 对齐也从窗起点起算，这个判定
    * 与 PanVK 实际取址一致（panvk_va_budget_test 的
    * test_data_window_big_alignment） */
   CHECK(d3d12_heap_fits_app_range(guard_win, 4194304, guard_win, as_start,
                                   as_size));
   CHECK(!d3d12_heap_fits_app_range(win, 65536, guard_win, as_start,
                                    as_size));
   /* 退路口径（data_window_size 为 0）：按首窗判，与 fits_address_range 相同 */
   CHECK(!d3d12_heap_fits_app_range(0xFE010000ull, 65536, 0, as_start,
                                    as_size));
   CHECK(d3d12_heap_fits_app_range(as_size, 65536, 0, as_start, as_size));
   /* size 为 0、对齐不是 2 的幂：两种口径都拒 */
   CHECK(!d3d12_heap_fits_app_range(0, 65536, win, as_start, as_size));
   CHECK(!d3d12_heap_fits_app_range(65536, 3, win, as_start, as_size));
   CHECK(!d3d12_heap_fits_app_range(65536, 0, 0, as_start, as_size));

   /* 四档：50/75/90/95%，等于档值算到了 */
   CHECK(d3d12_heap_va_level_percents()[0] == 50 &&
         d3d12_heap_va_level_percents()[3] == 95);
   CHECK(d3d12_heap_va_level_bits(0, as_size) == 0);
   CHECK(d3d12_heap_va_level_bits(49, 100) == 0);
   CHECK(d3d12_heap_va_level_bits(50, 100) == 0x1);
   CHECK(d3d12_heap_va_level_bits(74, 100) == 0x1);
   CHECK(d3d12_heap_va_level_bits(75, 100) == 0x3);
   CHECK(d3d12_heap_va_level_bits(89, 100) == 0x3);
   CHECK(d3d12_heap_va_level_bits(90, 100) == 0x7);
   CHECK(d3d12_heap_va_level_bits(95, 100) == 0xF);
   CHECK(d3d12_heap_va_level_bits(100, 100) == 0xF);
   CHECK(d3d12_heap_va_level_bits(200, 100) == 0xF);
   /* 文明 6 那一刻：首窗已用 0xDFE66000（88.1%）到了两档 */
   CHECK(d3d12_heap_va_level_bits(0xDFE66000ull, as_size) == 0x3);
   CHECK(d3d12_heap_va_level_bits(as_size / 2 - 1, as_size) == 0);
   CHECK(d3d12_heap_va_level_bits(as_size / 2, as_size) == 0x1);
   /* 容量为 0 不算档；64 位边界值不溢出 */
   CHECK(d3d12_heap_va_level_bits(123, 0) == 0);
   CHECK(d3d12_heap_va_level_bits(~0ull, ~0ull) == 0xF);
   CHECK(d3d12_heap_va_level_bits(~0ull / 2, ~0ull) == 0);
   CHECK(d3d12_heap_va_level_bits(~0ull / 2 + 1, ~0ull) == 0x1);
   /* ceil((2^64 - 1) × 95 / 100) = 0xF333333333333333 */
   CHECK(d3d12_heap_va_level_bits(0xF333333333333333ull, ~0ull) == 0xF);
   CHECK(d3d12_heap_va_level_bits(0xF333333333333332ull, ~0ull) == 0x7);

   /* 限频：0（登记失败）与第 1～8 次照写，之后只在 2 的幂次写 */
   CHECK(d3d12_log_burst_wanted(0));
   for (unsigned long n = 1; n <= 8; n++)
      CHECK(d3d12_log_burst_wanted(n));
   CHECK(!d3d12_log_burst_wanted(9));
   CHECK(!d3d12_log_burst_wanted(15));
   CHECK(d3d12_log_burst_wanted(16));
   CHECK(!d3d12_log_burst_wanted(17));
   CHECK(!d3d12_log_burst_wanted(31));
   CHECK(d3d12_log_burst_wanted(32));
   CHECK(d3d12_log_burst_wanted(1024));
   CHECK(!d3d12_log_burst_wanted(1025));
   CHECK(d3d12_log_burst_wanted(0x80000000ul));
   {
      unsigned written = 0;

      for (unsigned long n = 1; n <= 20; n++)
         written += d3d12_log_burst_wanted(n) ? 1u : 0u;
      CHECK(written == 9);
   }
}

int
main(void)
{
   case_desc_accept();
   case_desc_reject();
   case_size_rounding();
   case_gpu_va_alignment();
   case_vk_memory_properties();
   case_alloc_priv2();
   case_address_range();
   case_desc_text();
   case_app_range_levels_burst();

   printf("d3d12_heap_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
