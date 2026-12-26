/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 堆描述的纯函数（模块文档 rk3588gpu-win/docs/d3d12/memory/heaps/）。
 *
 * 堆描述的校验、写进日志的字段文本、64 KiB 取整、GPU 地址对齐、内存对象要的
 * Vulkan 属性位、
 * RKG_ALLOC_PRIV2 的填法（含可显示资源的分配附加项）与地址堆的容纳判定都不做
 * 系统调用、不读模块状态，只用
 * 参数算出结果，全收在本头文件（header-only，static inline）。d3d12_heap.c 是
 * 使用者，单测直接 include 本文件逐个输入边界取值。
 *
 * 只依赖 D3D12 DDI 头与主仓库的共享契约头：前者经 d3d12_adapter.h 一并引入
 * windows.h、NTSTATUS 与四个 const 守卫，后者是 rk3588gpu_wddm.h。两类类型都
 * 由 WDK 与主仓库提供，不含 PanVK 与 kmod 的头文件，x64 档在电脑上单测。
 *
 * 文档：D12-MEM-HEAP
 */

#ifndef D3D12_HEAP_RULES_H
#define D3D12_HEAP_RULES_H

#include <stdio.h>

#include "d3d12_adapter.h"
#include "rk3588gpu_wddm.h"

/* 堆大小的取整粒度：D3D12 堆按 64 KiB 向上取整。 */
#define D3D12_HEAP_SIZE_GRANULARITY (64 * 1024)

/* 单个 VkBuffer 的大小上限，与 PanVK 的 PANVK_MAX_BUFFER_SIZE（UINT32_MAX，
 * src/panfrost/vulkan/panvk_buffer.h）同值；本头文件不含 PanVK 的头，因此另写
 * 一份。放缓冲的堆在整块内存上建一个 VkBuffer，堆的分配大小超过它时无法创建。 */
#define D3D12_HEAP_MAX_BUFFER_SIZE ((uint64_t)0xFFFFFFFFu)

/* 放缓冲的堆（Flags 含 D3D12DDI_HEAP_FLAG_BUFFERS）要在整块内存上建一个
 * VkBuffer。分配大小不超过单个 VkBuffer 的上限时返回 1。 */
static inline int
d3d12_heap_buffer_size_fits(uint64_t heap_size)
{
   return heap_size <= D3D12_HEAP_MAX_BUFFER_SIZE;
}

/* 内核分配的页粒度：RKG_ALLOC_PRIV2.Size 按它向上取整（主仓库
 * driver/alloc.c 的 RkgAllocParsePriv 按 4 KiB 取整后回
 * DXGK_ALLOCATIONINFO.Size）。 */
#define D3D12_HEAP_ALLOC_PAGE 4096u

/* D3D12DDIARG_CREATEHEAP_0001.Alignment 收的两个非零取值。0 表示缺省，按
 * 64 KiB 处理，见 d3d12_heap_gpu_va_alignment。 */
#define D3D12_HEAP_ALIGNMENT_64K (64 * 1024)
#define D3D12_HEAP_ALIGNMENT_4M (4 * 1024 * 1024)

/* 内存对象要的 Vulkan 属性位，数值同 VkMemoryPropertyFlagBits。本头文件不引
 * Vulkan 头；单测用编译期断言核对这些数值，PanVK 一侧按这些位挑内存类型。
 * HOST_CACHED 不列：本驱动的 CPU 映射只有写合并，kmod 也不报 WB_MMAP。 */
enum d3d12_heap_vk_memory_property {
   D3D12_HEAP_VK_MEMORY_DEVICE_LOCAL = 0x00000001u,
   D3D12_HEAP_VK_MEMORY_HOST_VISIBLE = 0x00000002u,
   D3D12_HEAP_VK_MEMORY_HOST_COHERENT = 0x00000004u,
};

/* 头文件里已知的堆标志位。
 *
 * COHERENT_SYSTEMWIDE 收下：开发板实测，运行时给每个 CPU 能映射的堆
 * （CPUPageProperty 为 WRITE_COMBINE 或 WRITE_BACK，即上传堆与回读堆）都带这
 * 一位，Flags 是 0x2e；CPU 不能映射的堆是 0x26。拒绝这一位时上传堆与回读堆
 * 都无法创建，而建入口返回 E_INVALIDARG 时运行时移除设备。本硬件是统一内存，
 * CPU 的映射与 GPU 访问的是同一组物理页，映射一律写合并，CPU 写入的内容不经
 * 另外的同步即对 GPU 可见，这一位不要求驱动多做什么。
 *
 * PRIMARY 收下：这一位表示堆放交换链缓冲，建法由可显示资源的判定与计划决定
 * （d3d12_present_rules.h 的 d3d12_displayable_judge）。缓冲、纹理的形状与格式
 * 合不合要求在那里判，那一条拒绝要两份描述，堆描述的校验只看得到堆。
 *
 * 0115_IMPLICIT 收下：DDI 0115 起运行时给提交资源的隐含堆带这一位（0x80），
 * 应用建 ID3D12Heap 时连带的堆不带 [SDK: um/d3d12umddi.h]、
 * [参考: ext-src/DirectX-Specs/d3d/D3D12TightPlacedResourceAlignment.md:225-234]。
 * 这一位只用来区分两种"堆描述与资源描述都非空"的调用：带它的是提交资源（堆是
 * 运行时替应用建的隐含堆），不带的是应用建的堆与覆盖整个堆的缓冲。见
 * d3d12_heap_desc_implicit 与 d3d12_resource.c 的放置基资源判定。 */
#define D3D12_HEAP_FLAGS_KNOWN                                              \
   ((unsigned)(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES |                      \
               D3D12DDI_HEAP_FLAG_BUFFERS |                                 \
               D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE |                     \
               D3D12DDI_HEAP_FLAG_PRIMARY |                                 \
               D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES |                          \
               D3D12DDI_HEAP_FLAG_0041_DENY_L0_DEMOTION |                   \
               D3D12DDI_HEAP_FLAG_0115_IMPLICIT))

/* 堆描述是不是提交资源的隐含堆：Flags 带 D3D12DDI_HEAP_FLAG_0115_IMPLICIT 时
 * 返回 1。只有 DDI 0115 及以后的运行时才会给这一位；更早的运行时上"堆描述与资源
 * 描述都非空"的用意由调用方的 with_heap 区分，与不带这一位时相同。desc 为空时
 * 返回 0。 */
static inline int
d3d12_heap_desc_implicit(const D3D12DDIARG_CREATEHEAP_0001 *desc)
{
   return desc != NULL && (((unsigned)desc->Flags &
                            (unsigned)D3D12DDI_HEAP_FLAG_0115_IMPLICIT) != 0);
}

/* 校验失败时的对象：字段名、该字段的原值、原因短语与调用方返回的 HRESULT。
 * 原因短语是英文，调用方直接写进日志行（reference.md"拒绝的字段与原因"）。 */
struct d3d12_heap_rules_error {
   const char *field;
   unsigned long long value;
   const char *reason;
   HRESULT hr;
};

/* 记一次拒绝。err 可以为空：只需要判定、不写日志的调用方传空。 */
static inline void
d3d12_heap_rules_reject(struct d3d12_heap_rules_error *err, const char *field,
                        unsigned long long value, const char *reason, HRESULT hr)
{
   if (err != NULL) {
      err->field = field;
      err->value = value;
      err->reason = reason;
      err->hr = hr;
   }
}

/* 堆描述七个字段的文本，供入参行与拒绝行写出整份描述：
 * "ByteSize=<十进制> Alignment=<十进制> MemoryPool=<n> CPUPageProperty=<n>
 * Flags=0x<x> CreationNodeMask=<n> VisibleNodeMask=<n>"。desc 为空时写 "NULL"。
 * 结果写进 buf（含结尾的 '\0'，装不下时截断），返回 buf。七个字段取最大值时
 * 是 181 个字符，调用方给 D3D12_HEAP_DESC_TEXT_SIZE 字节即可。 */
#define D3D12_HEAP_DESC_TEXT_SIZE 192

static inline const char *
d3d12_heap_desc_text(const D3D12DDIARG_CREATEHEAP_0001 *desc, char *buf,
                     size_t size)
{
   if (buf == NULL || size == 0)
      return "";
   if (desc == NULL) {
      snprintf(buf, size, "NULL");
      return buf;
   }
   snprintf(buf, size,
            "ByteSize=%llu Alignment=%llu MemoryPool=%u CPUPageProperty=%u "
            "Flags=0x%x CreationNodeMask=%u VisibleNodeMask=%u",
            (unsigned long long)desc->ByteSize,
            (unsigned long long)desc->Alignment, (unsigned)desc->MemoryPool,
            (unsigned)desc->CPUPageProperty, (unsigned)desc->Flags,
            (unsigned)desc->CreationNodeMask, (unsigned)desc->VisibleNodeMask);
   return buf;
}

/* 堆描述的校验。收下返回 1；拒绝返回 0，并（err 非空时）写出第一个不合格的字段、
 * 它的原值、原因与 HRESULT。校验次序固定：ByteSize、Alignment、MemoryPool、
 * CPUPageProperty、Flags、CreationNodeMask、VisibleNodeMask（design.md
 * "校验规则"）。
 *
 * ByteSize 取整会回绕时返回 E_OUTOFMEMORY，其余拒绝返回 E_INVALIDARG。这样的大小
 * 没有任何设备放得下，按显存不足回答，与"放不进地址堆"同码；开发板实测运行时
 * 交下过 ByteSize=UINT64_MAX，而建入口返回 E_INVALIDARG 时运行时移除设备。 */
static inline int
d3d12_heap_desc_valid(const D3D12DDIARG_CREATEHEAP_0001 *desc,
                      struct d3d12_heap_rules_error *err)
{
   /* ByteSize 加 64 KiB 取整余数会回绕的上限。超出时取整结果不可用，按
    * ByteSize 拒绝；地址堆放不放得下由 d3d12_heap_fits_address_range 另判。 */
   const uint64_t max_byte_size =
      ~(uint64_t)0 - (D3D12_HEAP_SIZE_GRANULARITY - 1);
   unsigned flags;

   if (desc == NULL) {
      d3d12_heap_rules_reject(err, "desc", 0, "is NULL", E_INVALIDARG);
      return 0;
   }

   if (desc->ByteSize == 0) {
      d3d12_heap_rules_reject(err, "ByteSize", desc->ByteSize, "is zero",
                              E_INVALIDARG);
      return 0;
   }
   if (desc->ByteSize > max_byte_size) {
      d3d12_heap_rules_reject(err, "ByteSize", desc->ByteSize,
                              "rounding to 64 KiB overflows", E_OUTOFMEMORY);
      return 0;
   }

   if (desc->Alignment != 0 && desc->Alignment != D3D12_HEAP_ALIGNMENT_64K &&
       desc->Alignment != D3D12_HEAP_ALIGNMENT_4M) {
      d3d12_heap_rules_reject(err, "Alignment", desc->Alignment,
                              "is not 0, 65536 or 4194304", E_INVALIDARG);
      return 0;
   }

   if (desc->MemoryPool != D3D12DDI_MEMORY_POOL_L0 &&
       desc->MemoryPool != D3D12DDI_MEMORY_POOL_L1) {
      d3d12_heap_rules_reject(err, "MemoryPool", desc->MemoryPool,
                              "is not D3D12DDI_MEMORY_POOL_L0 or L1",
                              E_INVALIDARG);
      return 0;
   }

   if (desc->CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE &&
       desc->CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE &&
       desc->CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK) {
      d3d12_heap_rules_reject(
         err, "CPUPageProperty", desc->CPUPageProperty,
         "is not D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE, WRITE_COMBINE or "
         "WRITE_BACK",
         E_INVALIDARG);
      return 0;
   }

   flags = (unsigned)desc->Flags;
   if ((flags & ~D3D12_HEAP_FLAGS_KNOWN) != 0) {
      d3d12_heap_rules_reject(err, "Flags", flags, "has unknown bits",
                              E_INVALIDARG);
      return 0;
   }

   if (desc->CreationNodeMask != 0 && desc->CreationNodeMask != 1) {
      d3d12_heap_rules_reject(err, "CreationNodeMask",
                              desc->CreationNodeMask, "is not 0 or 1",
                              E_INVALIDARG);
      return 0;
   }
   if (desc->VisibleNodeMask != 0 && desc->VisibleNodeMask != 1) {
      d3d12_heap_rules_reject(err, "VisibleNodeMask", desc->VisibleNodeMask,
                              "is not 0 or 1", E_INVALIDARG);
      return 0;
   }

   return 1;
}

/* 堆的分配大小：ByteSize 按 64 KiB 向上取整。调用前先经
 * d3d12_heap_desc_valid 校验，超出返回上限的取值不经过本函数。 */
static inline uint64_t
d3d12_heap_size_rounded(uint64_t byte_size)
{
   return (byte_size + (D3D12_HEAP_SIZE_GRANULARITY - 1)) &
          ~(uint64_t)(D3D12_HEAP_SIZE_GRANULARITY - 1);
}

/* 堆的 GPU 地址对齐：4 MiB 对齐的堆取 4 MiB，其余（含 Alignment=0 的缺省）取
 * 64 KiB。调用前先经 d3d12_heap_desc_valid 校验。 */
static inline uint64_t
d3d12_heap_gpu_va_alignment(const D3D12DDIARG_CREATEHEAP_0001 *desc)
{
   return desc->Alignment == D3D12_HEAP_ALIGNMENT_4M ? D3D12_HEAP_ALIGNMENT_4M
                                                     : D3D12_HEAP_ALIGNMENT_64K;
}

/* 堆能不能被 CPU 映射：CPUPageProperty 为 NOT_AVAILABLE 时不能，另外两种都能。
 * 能映射的堆也按写合并映射，CPUPageProperty 只决定能否映射，不决定缓存属性
 * （design.md"设计选择"）。 */
static inline int
d3d12_heap_cpu_visible(const D3D12DDIARG_CREATEHEAP_0001 *desc)
{
   return desc->CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
}

/* 内存对象要的 Vulkan 属性位：CPU 不可见的堆只要 DEVICE_LOCAL；能映射的堆要
 * DEVICE_LOCAL、HOST_VISIBLE 与 HOST_COHERENT。PanVK 一侧按这些位挑内存类型
 * （design.md"内存对象的属性位"）。 */
static inline unsigned
d3d12_heap_vk_memory_properties(const D3D12DDIARG_CREATEHEAP_0001 *desc)
{
   unsigned bits = D3D12_HEAP_VK_MEMORY_DEVICE_LOCAL;

   if (d3d12_heap_cpu_visible(desc)) {
      bits |= D3D12_HEAP_VK_MEMORY_HOST_VISIBLE |
              D3D12_HEAP_VK_MEMORY_HOST_COHERENT;
   }

   return bits;
}

/* 分配私有数据 RKG_ALLOC_PRIV2 的填法（主仓库 driver/rk3588gpu_wddm.h §13）：
 * Magic、Version 2，Size 取 64 KiB 取整后的大小，Alignment 填 0（0 = 4 KiB，
 * 共享契约的缺省；堆描述的 Alignment 是 GPU 地址对齐，由
 * d3d12_heap_gpu_va_alignment 另管），BoFlags、ExclusiveVmSeq、Label 与 Reserved
 * 为 0，CPUPageProperty 为 NOT_AVAILABLE 时 Flags 置 NO_CPU_VISIBLE
 * （design.md"分配私有数据"）。 */
static inline void
d3d12_heap_alloc_priv2(const D3D12DDIARG_CREATEHEAP_0001 *desc,
                       RKG_ALLOC_PRIV2 *priv)
{
   priv->Base.Magic = RKG_ALLOC_PRIV_MAGIC;
   priv->Base.Version = RKG_ALLOC_PRIV_VERSION_2;
   priv->Base.Flags = d3d12_heap_cpu_visible(desc)
                         ? 0
                         : RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE;
   priv->Base.BoFlags = 0;
   priv->Base.ExclusiveVmSeq = 0;
   priv->Base.Label = 0;
   priv->Size = d3d12_heap_size_rounded(desc->ByteSize);
   priv->Alignment = 0;
   priv->Reserved = 0;
}

/* 分配附加项：可显示资源的建堆要带的几项，取值由可显示计划算出
 * （d3d12_present_rules.h 的 d3d12_displayable_plan）。堆的建堆入口可选地收一
 * 份；不传（NULL）时两级私有数据、私有标志与分配大小与不能显示资源的堆逐字节
 * 相同。
 *
 *   - resource_private_data 与 resource_private_data_size：资源一级私有数据，
 *     即 RKG_SURF_PRIV，dxgkrnl 原样透传，dwm 打开缓冲时由 D3D 用户态驱动按它
 *     还原资源；
 *   - priv_flags：叠加进 RKG_ALLOC_PRIV2.Base.Flags 的位（RKG_ALLOC_PRIV_F_*），
 *     与 d3d12_heap_alloc_priv2 按 CPU 页属性写的 NO_CPU_VISIBLE 位或起来；
 *   - allocation_primary：置 D3DDDI_ALLOCATIONINFO2.Flags.Primary，表示这一
 *     条分配是主表面；
 *   - vidpn_source_id：D3DDDI_ALLOCATIONINFO2.VidPnSourceId，可显示计划恒为 0；
 *   - min_size：分配大小的下限，取可显示计划的最小分配大小与后端查询大小中的
 *     大者。分配大小另不小于 64 KiB 取整后的 ByteSize，并按 4 KiB 向上取整。 */
struct d3d12_heap_alloc_extras {
   const void *resource_private_data;
   unsigned resource_private_data_size;
   unsigned priv_flags;
   int allocation_primary;
   uint32_t vidpn_source_id;
   uint64_t min_size;
};

/* 把分配附加项叠进 RKG_ALLOC_PRIV2，返回叠好之后的分配大小。extras 为空时一
 * 个字节也不改，返回 d3d12_heap_alloc_priv2 填好的大小。 */
static inline uint64_t
d3d12_heap_alloc_priv2_extras(RKG_ALLOC_PRIV2 *priv,
                              const struct d3d12_heap_alloc_extras *extras)
{
   uint64_t size = priv->Size;

   if (extras == NULL)
      return size;

   /* 与堆按 CPU 页属性写的那一位或起来。交换链缓冲的堆 CPUPageProperty 为 0
    * （NOT_AVAILABLE，开发板实测），NO_CPU_VISIBLE（0x1）已经在
    * priv->Base.Flags 里：计划位为 0 的档位（plain 档与 R16G16B16A16_FLOAT）实际
    * 交给内核的仍是 0x1。日志按叠加之后的值写（d3d12_heap_alloc_priv_flags）。 */
   priv->Base.Flags = (uint16_t)(priv->Base.Flags |
                                 (uint16_t)extras->priv_flags);
   if (extras->min_size > size)
      size = extras->min_size;
   size = (size + (D3D12_HEAP_ALLOC_PAGE - 1)) &
          ~(uint64_t)(D3D12_HEAP_ALLOC_PAGE - 1);
   priv->Size = size;
   return size;
}

/* 大小 size、对齐 alignment 的堆放不放得进 [range_start, range_start +
 * range_size)。判定与实际分配一致：先把起点抬到 alignment 的整数倍，再核对
 * 剩余长度。size 为 0、alignment 不是 2 的幂或区间回绕时都返回 0。对齐与大小都
 * 是字节数，取自 d3d12_heap_gpu_va_alignment 与 d3d12_heap_size_rounded。 */
static inline int
d3d12_heap_fits_address_range(uint64_t size, uint64_t alignment,
                              uint64_t range_start, uint64_t range_size)
{
   uint64_t skip;

   if (size == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0)
      return 0;
   if (range_size > ~(uint64_t)0 - range_start)
      return 0;
   skip = range_start & (alignment - 1);
   if (skip != 0)
      skip = alignment - skip;

   return skip <= range_size && size <= range_size - skip;
}

/* 运行时交下的应用堆的容纳判定（模块文档 rk3588gpu-win/docs/d3d12/memory/gpu-va/）。
 * 应用堆的地址从数据窗取：data_window_size 非 0 时（后端还能扩数据窗）按"放得进
 * 一个 [0, data_window_size) 的对齐整窗"判，单个数据窗就是应用堆的单堆上限；为 0 时
 * （退路单窗、没有预留入口）应用堆只能落在首窗里，按首窗
 * [as_start, as_start + as_size) 判。收下回 1，放不下回 0；size 为 0、对齐不是 2 的
 * 幂时回 0（同 d3d12_heap_fits_address_range）。
 *
 * 以 0 为起点的模型与 PanVK 实际取址逐字节一致：数据窗起点 ws 是 4 GiB 对齐的
 * （kmod 申请的整窗"必须 4 GiB 对齐"，按地址开的窗是 seg & ~(window - 1)），PanVK
 * 灌进数据堆的是 [ws, ws + data_window_size)，隔开相邻窗的 64 KiB 在窗顶
 * （panvk_va_budget.h 的 PANVK_AS_DATA_WINDOW_GUARD）。所以任何不超过 4 GiB 的对齐
 * 都从 ws 起算，size <= data_window_size 就一定能在一个新开的空窗里取到 ws。 */
static inline int
d3d12_heap_fits_app_range(uint64_t size, uint64_t alignment,
                          uint64_t data_window_size, uint64_t as_start,
                          uint64_t as_size)
{
   if (data_window_size != 0)
      return d3d12_heap_fits_address_range(size, alignment, 0,
                                           data_window_size);
   return d3d12_heap_fits_address_range(size, alignment, as_start, as_size);
}

/* 地址堆已用量的四档（跨档行用）：50%、75%、90%、95%。返回已达到的档位掩码，
 * 第 0～3 位依次对应这四档（used * 100 >= capacity * 档值）。capacity 为 0 时不算
 * 档，返回 0。乘积拆成高低两个 32 位半段比较，不在 64 位上溢出。 */
#define D3D12_HEAP_VA_LEVEL_COUNT 4

static inline const unsigned *
d3d12_heap_va_level_percents(void)
{
   static const unsigned percents[D3D12_HEAP_VA_LEVEL_COUNT] = {50, 75, 90, 95};
   return percents;
}

static inline unsigned
d3d12_heap_va_level_bits(uint64_t used, uint64_t capacity)
{
   const unsigned *percents = d3d12_heap_va_level_percents();
   unsigned bits = 0;

   if (capacity == 0)
      return 0;

   for (unsigned i = 0; i < D3D12_HEAP_VA_LEVEL_COUNT; i++) {
      /* used / capacity >= p / 100  <=>  used * 100 >= capacity * p。两边都拆成
       * 高低两半比较，免得 used * 100 在 64 位上溢出（地址堆是 48 位地址，但单测
       * 会喂边界值）。 */
      const uint64_t p = percents[i];
      const uint64_t lhs_hi = (used >> 32) * 100;
      const uint64_t lhs_lo = (used & 0xFFFFFFFFull) * 100;
      const uint64_t rhs_hi = (capacity >> 32) * p;
      const uint64_t rhs_lo = (capacity & 0xFFFFFFFFull) * p;
      /* x = hi * 2^32 + lo；lo 不超过 2^39，hi 不超过 2^39：按 (hi + lo >> 32,
       * lo & 0xFFFFFFFF) 归一之后逐段比较 */
      const uint64_t lhs_h = lhs_hi + (lhs_lo >> 32);
      const uint64_t lhs_l = lhs_lo & 0xFFFFFFFFull;
      const uint64_t rhs_h = rhs_hi + (rhs_lo >> 32);
      const uint64_t rhs_l = rhs_lo & 0xFFFFFFFFull;

      if (lhs_h > rhs_h || (lhs_h == rhs_h && lhs_l >= rhs_l))
         bits |= 1u << i;
   }
   return bits;
}

/* 失败行的限频（导入失败、pfnAllocateCb 失败、放不下三类）：n 是这一类的累计次数
 * （d3d12_log_count 交回，从 1 起）。前 8 次逐条写，之后只在 2 的幂次写（16、32、
 * 64 …），其余只计数。n 为 0（登记失败，计数不可用）时照写：宁可多写也不漏掉。 */
static inline int
d3d12_log_burst_wanted(unsigned long n)
{
   if (n == 0 || n <= 8)
      return 1;
   return (n & (n - 1)) == 0;
}

/* 按给定地址建堆的拒绝：字段名、原值与 HRESULT 三项与
 * struct d3d12_heap_rules_error 相同。原因短语里带取值（对齐、大小、地址堆
 * 区间），因此是字符数组而不是常量串；key 是不带取值的原因类别，调用方按它
 * "同一原因只写第一次"。 */
#define D3D12_HEAP_CREATE_AT_REASON_MAX 192

struct d3d12_heap_create_at_error {
   const char *field;
   unsigned long long value;
   const char *key;
   char reason[D3D12_HEAP_CREATE_AT_REASON_MAX];
   HRESULT hr;
};

/* 按给定地址建堆的判定。addr 是资源描述的 CreateAtVirtualAddress，size 是堆
 * 按 64 KiB 取整后的大小，align 取 d3d12_heap_gpu_va_alignment（65536 或
 * 4194304），[as_start, as_start + as_size) 是设备逻辑设备的 GPU 地址堆。次序
 * 固定：
 *
 *   1. 地址不是 align 的整数倍：拒绝；
 *   2. 地址加大小回绕、地址在地址堆之前、或末尾越过地址堆：拒绝；
 *   3. 通过。
 *
 * 两条拒绝都返回 E_INVALIDARG。地址在堆里但已被占用、或跨预留范围的边界，不在
 * 这里判：后端按给定地址取址失败时报出。收下返回 1；拒绝返回 0，并在 err 非空时
 * 写出字段名、原值、原因键、原因短语与 HRESULT。 */
static inline int
d3d12_heap_create_at_check(uint64_t addr, uint64_t size, uint64_t align,
                           uint64_t as_start, uint64_t as_size,
                           struct d3d12_heap_create_at_error *err)
{
   uint64_t as_end;

   if (err != NULL) {
      err->field = "CreateAtVirtualAddress";
      err->value = (unsigned long long)addr;
      err->key = NULL;
      err->reason[0] = '\0';
      err->hr = S_OK;
   }

   if ((addr & (align - 1)) != 0) {
      if (err != NULL) {
         err->key = "create at misaligned";
         err->hr = E_INVALIDARG;
         snprintf(err->reason, sizeof(err->reason),
                  "CreateAtVirtualAddress=0x%016llx is not %llu-byte aligned",
                  (unsigned long long)addr, (unsigned long long)align);
      }
      return 0;
   }

   as_end = as_start + as_size;
   if (as_size > ~(uint64_t)0 - as_start || size > ~(uint64_t)0 - addr ||
       addr < as_start || addr + size > as_end) {
      if (err != NULL) {
         err->key = "create at outside heap";
         err->hr = E_INVALIDARG;
         snprintf(err->reason, sizeof(err->reason),
                  "CreateAtVirtualAddress=0x%016llx size 0x%016llx is outside "
                  "the device's GPU address heap 0x%016llx + 0x%016llx",
                  (unsigned long long)addr, (unsigned long long)size,
                  (unsigned long long)as_start, (unsigned long long)as_size);
      }
      return 0;
   }

   return 1;
}

#endif /* D3D12_HEAP_RULES_H */
