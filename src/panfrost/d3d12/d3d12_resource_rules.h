/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 资源的堆类别、缓冲资源描述、放置与地址范围的纯函数（模块文档
 * rk3588gpu-win/docs/d3d12/memory/buffers/、rk3588gpu-win/docs/d3d12/textures/placed-aliasing/
 * 与 rk3588gpu-win/docs/d3d12/memory/gpu-va/）。
 *
 * 堆的类别位与资源类别、缓冲描述的校验、分配信息、放置偏移、缓冲的 GPU 地址与
 * 运行时预留范围的裁剪都不做系统调用、不读模块状态，只用参数算出结果，全收在
 * 本头文件（header-only，static inline）。d3d12_resource.c 与 d3d12_texture.c
 * 是使用者，单测直接 include 本文件逐个输入边界取值。
 *
 * 只依赖 D3D12 DDI 头：经 d3d12_adapter.h 一并引入 windows.h、NTSTATUS 与四个
 * const 守卫。不含 PanVK 与 kmod 的头文件，x64 档在电脑上单测。预留范围裁剪的
 * 实现取自 panfrost/lib/pan_va_range.h（只引 <stdint.h> 的纯函数头，PanVK 适配层
 * 预留时用同一份），本头的 d3d12_resource_clip_reserved_range 是它的薄包装。
 *
 * 文档：D12-MEM-BUF、D12-TEX-ALIAS、D12-MEM-GVA
 */

#ifndef D3D12_RESOURCE_RULES_H
#define D3D12_RESOURCE_RULES_H

#include "d3d12_adapter.h"

#include "panfrost/lib/pan_va_range.h"

#include <stdint.h>
#include <string.h>

/* 缓冲分配大小与放置偏移的粒度：D3D12 按 64 KiB 取整与对齐。 */
#define D3D12_RESOURCE_SIZE_GRANULARITY (64 * 1024)
#define D3D12_RESOURCE_PLACEMENT_ALIGNMENT (64 * 1024)

/* 紧密对齐的缓冲的粒度：带 D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT 的
 * 缓冲按 256 字节取整与对齐。256 是规范给出的放置缓冲对齐上限，也是
 * D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT；vkd3d-proton 取同一个值
 * （VKD3D_MIN_BUFFER_ALIGNMENT）
 * [参考: ext-src/DirectX-Specs/d3d/D3D12TightPlacedResourceAlignment.md:58-69]、
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/vkd3d_private.h]。 */
#define D3D12_RESOURCE_TIGHT_PLACEMENT_ALIGNMENT 256

/* 缓冲的 Width 上限：放缓冲的堆在整块内存上建一个 VkBuffer，单个 VkBuffer 不超过
 * UINT32_MAX 字节（PanVK 的 PANVK_MAX_BUFFER_SIZE，d3d12_heap_rules.h 的
 * D3D12_HEAP_MAX_BUFFER_SIZE）；缓冲的分配大小按 64 KiB 向上取整，因此 Width 的
 * 上限是 UINT32_MAX 向下取整到 64 KiB，即 0xFFFF0000。超过它的 Width 要 4 GiB 的
 * 堆，无法创建；分配信息查询与建立入口都在描述校验处拒绝，两处口径相同
 * （design.md"大小与对齐"）。两份参考都不对这一上限定规则：vkd3d-proton 只对超过
 * maxBufferSize 的缓冲写一行 FIXME，微软示例原样回答 Width。 */
#define D3D12_RESOURCE_MAX_WIDTH                                             \
   ((uint64_t)0xFFFFFFFFu & ~((uint64_t)D3D12_RESOURCE_SIZE_GRANULARITY - 1))

/* 头文件里定义过的资源标志位。未在头文件出现的位一律拒绝，不静默丢弃运行时
 * 要求的行为。0003 之后的几位（ONLY_*_PLACEMENT、4MB_ALIGNED、SAMPLER_FEEDBACK、
 * 视频编码与光追）在头文件里标 Unused 或属于别的资源类型，仍算已知位。其中
 * SAMPLER_FEEDBACK 只对纹理：缓冲带这一位时在 Flags 一项另判拒绝，见
 * d3d12_resource_buffer_desc_valid。 */
#define D3D12_RESOURCE_FLAGS_KNOWN                                          \
   ((unsigned)(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |                   \
               D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL |                   \
               D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER |                   \
               D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS |             \
               D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE |                 \
               D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY |     \
               D3D12DDI_RESOURCE_FLAG_0020_CONTENT_PROTECTION |              \
               D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |                \
               D3D12DDI_RESOURCE_FLAG_0041_ONLY_NON_RT_DS_TEXTURE_PLACEMENT |\
               D3D12DDI_RESOURCE_FLAG_0041_ONLY_RT_DS_TEXTURE_PLACEMENT |    \
               D3D12DDI_RESOURCE_FLAG_0041_4MB_ALIGNED |                     \
               D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK |                \
               D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY |     \
               D3D12DDI_RESOURCE_FLAG_0088_RAYTRACING_ACCELERATION_STRUCTURE))

/* 资源描述校验收下的标志位：上面一组加上紧密对齐（0x8000）。与上面一组分开
 * 写：跨 API 共享的描述块（pan_wddm_shared_desc.h）不能包含 DDI 头，它的资源
 * 标志位集合在 d3d12_shared_rules.h 里用编译期断言与上面一组核成相同；紧密
 * 对齐只是放置提示，不进入描述块，因此不进上面一组。 */
#define D3D12_RESOURCE_FLAGS_ACCEPTED                                       \
   ((unsigned)(D3D12_RESOURCE_FLAGS_KNOWN |                                 \
               D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT))

/* 校验失败时的对象：字段名、该字段的原值与原因短语。原因短语是英文，调用方
 * 直接写进日志行（reference.md"拒绝的字段与原因"）。 */
struct d3d12_resource_rules_error {
   const char *field;
   unsigned long long value;
   const char *reason;
};

/* 一段 GPU 地址范围，终点不含。裁剪结果为空时起点与终点都是 0。 */
struct d3d12_resource_va_range {
   uint64_t start;
   uint64_t end;
};

/* 记一次拒绝。err 可以为空：只需要判定、不写日志的调用方传空。 */
static inline void
d3d12_resource_rules_reject(struct d3d12_resource_rules_error *err,
                            const char *field, unsigned long long value,
                            const char *reason)
{
   if (err != NULL) {
      err->field = field;
      err->value = value;
      err->reason = reason;
   }
}

/* 缓冲的可转换格式表里第 index 项的字段名。前 8 项各有一个静态串，更长的表
 * （运行时不会给缓冲交这么长的表）用不带下标的字段名。拒绝行按字段名写对象。 */
static inline const char *
d3d12_resource_castable_format_field(unsigned index)
{
   static const char *const fields[] = {
      "pCastableFormats[0]", "pCastableFormats[1]", "pCastableFormats[2]",
      "pCastableFormats[3]", "pCastableFormats[4]", "pCastableFormats[5]",
      "pCastableFormats[6]", "pCastableFormats[7]",
   };

   return index < sizeof(fields) / sizeof(fields[0]) ? fields[index]
                                                     : "pCastableFormats";
}

/* 缓冲描述的校验。收下回 1；拒绝回 0，并（err 非空时）写出第一个不合格的字段、
 * 它的原值与原因。校验次序固定：ResourceType、Width、Height、DepthOrArraySize、
 * MipLevels、Format、SampleDesc、Layout、Flags、可转换格式表（design.md"校验
 * 规则"）。Flags 一项内先判未知位、再判 SAMPLER_FEEDBACK 位。
 *
 * CreateAtVirtualAddress 不在这里判：缓冲可以在给定的 GPU 地址上建（能力 1087
 * 报 TIER_1），地址的对齐、是否落在设备的地址堆里由建堆入口的
 * d3d12_heap_create_at_check 判，放置缓冲另核对"堆的地址加偏移等于给定地址"
 * （d3d12_resource.c）。本函数只看描述自身的字段，看不到堆。纹理带非 0 地址时
 * 仍在这里按资源类型拒绝（d3d12_texture_rules.h）。
 *
 * InitialBarrierLayout 不参与校验：运行时可传 UNDEFINED 或不传，取值由
 * d3d12_resource_initial_barrier_layout 交给调用方记一行。 */
static inline int
d3d12_resource_buffer_desc_valid(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   struct d3d12_resource_rules_error *err)
{
   unsigned flags, i;

   if (desc == NULL) {
      d3d12_resource_rules_reject(err, "desc", 0, "is NULL");
      return 0;
   }

   if (desc->ResourceType != D3D12DDI_RT_BUFFER) {
      d3d12_resource_rules_reject(err, "ResourceType", desc->ResourceType,
                                  "is not D3D12DDI_RT_BUFFER");
      return 0;
   }

   if (desc->Width < 1 || desc->Width > D3D12_RESOURCE_MAX_WIDTH) {
      d3d12_resource_rules_reject(err, "Width", desc->Width,
                                  "is not in 1..0xFFFF0000 (UINT32_MAX, the "
                                  "single VkBuffer limit, rounded down to "
                                  "64 KiB)");
      return 0;
   }

   if (desc->Height != 1) {
      d3d12_resource_rules_reject(err, "Height", desc->Height, "is not 1");
      return 0;
   }
   if (desc->DepthOrArraySize != 1) {
      d3d12_resource_rules_reject(err, "DepthOrArraySize",
                                  desc->DepthOrArraySize, "is not 1");
      return 0;
   }
   if (desc->MipLevels != 1) {
      d3d12_resource_rules_reject(err, "MipLevels", desc->MipLevels,
                                  "is not 1");
      return 0;
   }

   if (desc->Format != DXGI_FORMAT_UNKNOWN) {
      d3d12_resource_rules_reject(err, "Format", desc->Format,
                                  "is not DXGI_FORMAT_UNKNOWN");
      return 0;
   }

   if (desc->SampleDesc.Count != 1) {
      d3d12_resource_rules_reject(err, "SampleDesc.Count",
                                  desc->SampleDesc.Count, "is not 1");
      return 0;
   }
   if (desc->SampleDesc.Quality != 0) {
      d3d12_resource_rules_reject(err, "SampleDesc.Quality",
                                  desc->SampleDesc.Quality, "is not 0");
      return 0;
   }

   if (desc->Layout != D3D12DDI_TL_ROW_MAJOR) {
      d3d12_resource_rules_reject(err, "Layout", desc->Layout,
                                  "is not D3D12DDI_TL_ROW_MAJOR");
      return 0;
   }

   flags = (unsigned)desc->Flags;
   /* 带 CROSS_ADAPTER 的缓冲收下：跨适配器共享的堆只在系统内存上，缓冲放上去按
    * 共享堆上的普通缓冲建，与不带这一位的缓冲同一路径，这里只核已知位与紧密
    * 对齐位。纹理的 CROSS_ADAPTER 一位在 d3d12_texture_rules.h 里写原因拒绝
    * （本驱动不报行主序纹理）。 */
   if ((flags & ~D3D12_RESOURCE_FLAGS_ACCEPTED) != 0) {
      d3d12_resource_rules_reject(err, "Flags", flags, "has unknown bits");
      return 0;
   }

   /* SAMPLER_FEEDBACK 只对纹理：反馈图是本驱动按纹理建的私有编码图，缓冲没有
    * 可反馈的采样。带这一位的缓冲按纹理的标志拒绝，不静默收下。 */
   if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK) != 0) {
      d3d12_resource_rules_reject(
         err, "Flags", flags,
         "has the sampler feedback bit, which only textures have");
      return 0;
   }

   /* CreateAtVirtualAddress 不在这里判：缓冲可以在给定的 GPU 地址上建（能力
    * 1087 报 TIER_1），地址的对齐与地址堆范围由建堆入口判，放置缓冲的地址由
    * 资源入口核对堆与偏移（见上面的函数注释）。 */

   /* 可转换格式表：缓冲的表只收 DXGI_FORMAT_UNKNOWN。运行时允许给缓冲交一份没有
    * 意义的表（vkd3d-proton 的 d3d12_resource_validate_usage 同样收下并只接受
    * UNKNOWN），其他取值没有对应的资源格式，拒绝。 */
   if (desc->NumCastableFormats != 0) {
      if (desc->pCastableFormats == NULL) {
         d3d12_resource_rules_reject(
            err, "pCastableFormats", 0,
            "is NULL while NumCastableFormats is not 0");
         return 0;
      }
      for (i = 0; i < desc->NumCastableFormats; i++) {
         if (desc->pCastableFormats[i] != DXGI_FORMAT_UNKNOWN) {
            d3d12_resource_rules_reject(
               err, d3d12_resource_castable_format_field(i),
               (unsigned long long)desc->pCastableFormats[i],
               "is not DXGI_FORMAT_UNKNOWN: a buffer's castable format list "
               "may only contain DXGI_FORMAT_UNKNOWN");
            return 0;
         }
      }
   }

   return 1;
}

/* 加速结构缓冲的堆要求。带 RAYTRACING_ACCELERATION_STRUCTURE 位时，堆要是默认堆
 * 或等价的定制堆，即 CPU 不可访问（CPUPageProperty 为 NOT_AVAILABLE）；上传堆与
 * 回读堆（WRITE_COMBINE、WRITE_BACK）拒绝。不按 MemoryPool 判：本适配器报 UMA
 * （d3d12_caps.c 的 1002），UMA 上默认堆的内存池就是 L0，L1 只在独立显存上出现
 * （d3d12umddi.h：D3D12DDI_MEMORY_POOL_L0 "Always system memory"）。开发板实测
 * vkd3d-proton 的 test_raytracing_acceleration_structure_validation 以默认堆建
 * 加速结构缓冲，到达驱动时 Flags=0x2090、MemoryPool=0（L0），按 L1 判会拒、
 * D3D12Core 随即移除设备。不带这一位时不判，回 1。收下回 1；拒绝回 0，并写出
 * 不合格的字段、原值与原因。
 *
 * 依据：加速结构只能放在默认堆（或等价的定制堆）里 [参考:
 * ext-src/DirectX-Specs/d3d/Raytracing.md:2328-2337]。不在这里拒绝“带加速结构
 * 位但缺 ALLOW_UNORDERED_ACCESS”：传统 CreateCommittedResource 入口的这一项由
 * D3D12Core 在进驱动前拦截，而 Windows 11 的 CreateCommittedResource3（增强屏障）
 * 会直接把该组合交到 pfnCreateHeapAndResource，且 CResource::FinalConstruct 的
 * ProcessDriverErrors(1) 只接受 S_OK 与 E_OUTOFMEMORY，驱动返回 E_INVALIDARG 会
 * 触发设备移除（0x887A0005）；WARP 与 NVIDIA 均收下该缓冲而不移除设备。
 *
 * 不核对初始资源状态：DDI 的资源描述（D3D12DDIARG_CREATERESOURCE_0088 与之后
 * 的版本）没有初始资源状态字段，加速结构缓冲到达驱动时 InitialBarrierLayout 是
 * UNDEFINED（开发板实测，事实第 2 条）；层级为 0 时运行时自己拒绝这一状态的缓
 * 冲（开发板实测，事实第 1 条）。cpu_page_property 取堆描述的 CPUPageProperty
 * （d3d12_heap_desc 的回答）。 */
static inline int
d3d12_resource_rtas_buffer_valid(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc, unsigned cpu_page_property,
   struct d3d12_resource_rules_error *err)
{
   unsigned flags = (unsigned)desc->Flags;

   if ((flags &
        (unsigned)D3D12DDI_RESOURCE_FLAG_0088_RAYTRACING_ACCELERATION_STRUCTURE) ==
       0)
      return 1;

   if (cpu_page_property !=
       (unsigned)D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE) {
      d3d12_resource_rules_reject(
         err, "CPUPageProperty", cpu_page_property,
         "is CPU visible (an upload or readback heap, not the default heap) "
         "while the buffer has the raytracing acceleration structure bit");
      return 0;
   }

   return 1;
}

/* 缓冲的 InitialBarrierLayout 原值。校验不拒绝这个字段，调用方拿它写一行
 * （只有不是 UNDEFINED 时值得写）。 */
static inline unsigned
d3d12_resource_initial_barrier_layout(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   return (unsigned)desc->InitialBarrierLayout;
}

/* 这份缓冲或纹理描述是否按紧密放置对齐回答。收下回 1，不收紧回 0。三个条件：
 * 带 D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT、不带跨适配器标志、Layout
 * 不是两种 64 KiB 平铺布局。
 *
 * 跨适配器资源必须按 64 KiB 对齐（多重采样 4 MiB）；64 KiB 平铺布局本身按
 * 64 KiB 对齐，收紧没有意义。运行时只在驱动报告紧密对齐能力之后才交来这一位
 * [参考: ext-src/DirectX-Specs/d3d/D3D12TightPlacedResourceAlignment.md:130-136]、
 * [参考: ext-src/DirectX-Specs/d3d/D3D12TightPlacedResourceAlignment.md:178-214]。 */
static inline int
d3d12_resource_rules_tight(const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   unsigned flags = (unsigned)desc->Flags;

   if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT) == 0)
      return 0;
   if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER) != 0)
      return 0;
   if (desc->Layout == D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE ||
       desc->Layout == D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE)
      return 0;
   return 1;
}

/* 缓冲的分配大小（不收紧时）：Width 按 64 KiB 向上取整。调用前先经
 * d3d12_resource_buffer_desc_valid 校验，Width 超出上限的取值不经过本函数。
 * 收紧时的分配大小见 d3d12_resource_placement_size。 */
static inline uint64_t
d3d12_resource_size_rounded(uint64_t width)
{
   return (width + (D3D12_RESOURCE_SIZE_GRANULARITY - 1)) &
          ~(uint64_t)(D3D12_RESOURCE_SIZE_GRANULARITY - 1);
}

/* 分配信息里两个附加数据对齐（AdditionalDataHeaderAlignment 与
 * AdditionalDataAlignment）的取值。本驱动的资源没有附加数据，两个附加数据大小
 * 是 0，但对齐不能填 0：运行时把数据大小按这两个对齐依次向上取整
 * （d3d12_resource_allocation_info_api_size），对齐为 0 时第一步就判为溢出。
 * 1 是不改变大小的对齐。微软的示例驱动对缓冲同样填 1
 * [参考: ext-src/graphics-driver-samples/compute-only-sample/cosumd12/CosUmd12DeviceDDI.cpp:1157-1163]。 */
#define D3D12_RESOURCE_ADDITIONAL_DATA_ALIGNMENT 1u

/* 分配信息无法给出时写进 ResourceDataSize 的取值。运行时按这个大小合成出
 * UINT64_MAX，得不到可用的堆，不会按这条描述建资源；真实的原因由调用方写在
 * 日志行里。 */
#define D3D12_RESOURCE_ALLOCATION_INFO_UNSUPPORTED (~(UINT64)0)

/* 分配信息的初值：全部清零，两个附加数据对齐填
 * D3D12_RESOURCE_ADDITIONAL_DATA_ALIGNMENT。缓冲、纹理、已建出的资源与答不出
 * 来的各个分支都先调本函数，再填各自的字段，结构里不留对齐为 0 的回答。
 *
 * 原因：开发板实测，两个附加数据对齐为 0 时运行时对每个资源都合成出
 * SizeInBytes = UINT64_MAX，建堆的 ByteSize 也是这个值，堆与提交资源一个也建
 * 不出。 */
static inline void
d3d12_resource_allocation_info_init(D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
   memset(info, 0, sizeof(*info));
   info->AdditionalDataHeaderAlignment =
      D3D12_RESOURCE_ADDITIONAL_DATA_ALIGNMENT;
   info->AdditionalDataAlignment = D3D12_RESOURCE_ADDITIONAL_DATA_ALIGNMENT;
}

/* 无法给出时的分配信息：初值之上只把 ResourceDataSize 写成
 * D3D12_RESOURCE_ALLOCATION_INFO_UNSUPPORTED。 */
static inline void
d3d12_resource_allocation_info_unsupported(
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
   d3d12_resource_allocation_info_init(info);
   info->ResourceDataSize = D3D12_RESOURCE_ALLOCATION_INFO_UNSUPPORTED;
}

/* 缓冲的分配信息（0109 的 pfnCheckResourceAllocationInfo 输出）。不收紧时数据
 * 大小按 64 KiB 取整、数据对齐 64 KiB，布局取描述的 ROW_MAJOR；缓冲没有附加
 * 数据，附加数据的两个大小填 0、两个对齐填 1（design.md"分配信息"）。
 *
 * 收紧（d3d12_resource_rules_tight 为真）时数据大小等于 Width、数据对齐取
 * max(alignment_restriction, 256)：规范要求驱动返回不小于 AlignmentRestriction
 * 的对齐，放置缓冲的上限是 256 字节，HLK 核对"对齐不大于 256、大小等于 Width"
 * [参考: ext-src/DirectX-Specs/d3d/D3D12TightPlacedResourceAlignment.md:58-69]、
 * [参考: ext-src/DirectX-Specs/d3d/D3D12TightPlacedResourceAlignment.md:216-223]。
 *
 * alignment_restriction 必须是 2 的幂，0 也不收：运行时按对齐取整合成大小，
 * 非 2 的幂的取值得不到可用的堆。不满足时回"无法给出"，原因由调用方写。
 * 已建资源的入口没有这个入参，调用方传资源对象记下的建立时对齐
 * （d3d12_resource_check_existing_allocation_info），与建立时的回答相同。 */
static inline void
d3d12_resource_allocation_info(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc, unsigned alignment_restriction,
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
   d3d12_resource_allocation_info_init(info);

   if (d3d12_resource_rules_tight(desc)) {
      if (alignment_restriction == 0 ||
          (alignment_restriction & (alignment_restriction - 1)) != 0) {
         info->ResourceDataSize = D3D12_RESOURCE_ALLOCATION_INFO_UNSUPPORTED;
         return;
      }
      if (alignment_restriction < D3D12_RESOURCE_TIGHT_PLACEMENT_ALIGNMENT)
         alignment_restriction = D3D12_RESOURCE_TIGHT_PLACEMENT_ALIGNMENT;
      info->ResourceDataSize = desc->Width;
      info->ResourceDataAlignment = alignment_restriction;
      info->Layout = desc->Layout;
      return;
   }

   info->ResourceDataSize = d3d12_resource_size_rounded(desc->Width);
   info->ResourceDataAlignment = D3D12_RESOURCE_PLACEMENT_ALIGNMENT;
   info->Layout = desc->Layout;
}

/* 运行时由一份分配信息合成出的资源大小与对齐，即应用经
 * GetResourceAllocationInfo 看到的 SizeInBytes 与 Alignment 的来源，也是运行时
 * 建堆时交下的 ByteSize 的来源。驱动用它在答复行里写出"运行时会得到的大小"，
 * 单测用它核对每一种回答都合成得出可用的大小。
 *
 * 规则照运行时的实现（x64 版 D3D12Core.dll 10.0.26100.9549，电脑上反汇编）：
 * 整数都按 64 位无符号计算，三个对齐先零扩展到 64 位；min_alignment 是调用方
 * 给的对齐下限。
 *   1. Alignment = max(AdditionalDataAlignment, min_alignment,
 *      AdditionalDataHeaderAlignment, ResourceDataAlignment)。
 *   2. a = ResourceDataSize + AdditionalDataHeaderAlignment - 1，a 小于
 *      ResourceDataSize 时失败；a 按 AdditionalDataHeaderAlignment 向下取整后加
 *      AdditionalDataHeaderSize，加法回绕时失败。
 *   3. b = a + AdditionalDataAlignment - 1，b 小于 a 时失败；b 按
 *      AdditionalDataAlignment 向下取整后加 AdditionalDataSize，加法回绕时失败。
 *   4. c = b + Alignment - 1，c 小于 b 时失败；SizeInBytes 是 c 按 Alignment
 *      向下取整。
 * 任一步失败时回 UINT64_MAX；*alignment 不论成败都写第 1 步的结果（可以为空）。
 *
 * 对齐为 0 时"加对齐减 1"等于减 1，结果小于原值，判为失败（原值为 0 时除外）：
 * 这就是两个附加数据对齐不能填 0 的原因。 */
static inline uint64_t
d3d12_resource_allocation_info_api_size(
   const D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info, uint64_t min_alignment,
   uint64_t *alignment)
{
   const uint64_t failed = ~(uint64_t)0;
   const uint64_t header_alignment = info->AdditionalDataHeaderAlignment;
   const uint64_t data_alignment = info->AdditionalDataAlignment;
   uint64_t align = data_alignment;
   uint64_t a, b, c, sum;

   if (min_alignment > align)
      align = min_alignment;
   if (header_alignment > align)
      align = header_alignment;
   if (info->ResourceDataAlignment > align)
      align = info->ResourceDataAlignment;
   if (alignment != NULL)
      *alignment = align;

   a = info->ResourceDataSize + (header_alignment - 1);
   if (a < info->ResourceDataSize)
      return failed;
   a &= ~(header_alignment - 1);
   sum = a + info->AdditionalDataHeaderSize;
   if (sum < a)
      return failed;
   a = sum;

   b = a + (data_alignment - 1);
   if (b < a)
      return failed;
   b &= ~(data_alignment - 1);
   sum = b + info->AdditionalDataSize;
   if (sum < b)
      return failed;
   b = sum;

   c = b + (align - 1);
   if (c < b)
      return failed;
   return c & ~(align - 1);
}

/* 放置资源归哪一类堆。堆层级 2 只要求同一个堆能放缓冲与两类纹理，三个类别位
 * 可以同时出现在一个堆里（rk3588gpu-win/docs/d3d12/textures/placed-aliasing/design.md）。 */
enum d3d12_resource_heap_category {
   D3D12_RESOURCE_HEAP_CATEGORY_BUFFER = 0,
   D3D12_RESOURCE_HEAP_CATEGORY_NON_RT_DS_TEXTURE,
   D3D12_RESOURCE_HEAP_CATEGORY_RT_DS_TEXTURE,
};

/* 描述归哪一类堆：缓冲归缓冲类；带 RENDER_TARGET 或 DEPTH_STENCIL 标志的纹理
 * 归 RT_DS 纹理类；其余纹理归普通纹理类。调用方先按各自的规则校验描述，类型
 * 不属于缓冲与三种纹理的取值不经过本函数。 */
static inline enum d3d12_resource_heap_category
d3d12_resource_placement_category(const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   unsigned flags = (unsigned)desc->Flags;

   if (desc->ResourceType == D3D12DDI_RT_BUFFER)
      return D3D12_RESOURCE_HEAP_CATEGORY_BUFFER;
   if ((flags & (unsigned)(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                           D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)) != 0)
      return D3D12_RESOURCE_HEAP_CATEGORY_RT_DS_TEXTURE;
   return D3D12_RESOURCE_HEAP_CATEGORY_NON_RT_DS_TEXTURE;
}

/* 堆的 Flags 能不能放这一类资源：缓冲要 D3D12DDI_HEAP_FLAG_BUFFERS，普通纹理
 * 要 NON_RT_DS_TEXTURES，带 RT 或 DS 的纹理要 RT_DS_TEXTURES。另外两个类别位
 * 同时出现不影响判定，层级 2 的堆可以混放三类资源。收下回 1；拒绝回 0，并把整份
 * 标志值写进 err（design.md"放置偏移"的"堆的类别位"）。 */
static inline int
d3d12_resource_heap_allows_category(D3D12DDI_HEAP_FLAGS heap_flags,
                                    enum d3d12_resource_heap_category category,
                                    struct d3d12_resource_rules_error *err)
{
   unsigned flags = (unsigned)heap_flags;
   unsigned needed;
   const char *reason;

   switch (category) {
   case D3D12_RESOURCE_HEAP_CATEGORY_BUFFER:
      needed = (unsigned)D3D12DDI_HEAP_FLAG_BUFFERS;
      reason = "does not have D3D12DDI_HEAP_FLAG_BUFFERS";
      break;
   case D3D12_RESOURCE_HEAP_CATEGORY_NON_RT_DS_TEXTURE:
      needed = (unsigned)D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
      reason = "does not have D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES";
      break;
   case D3D12_RESOURCE_HEAP_CATEGORY_RT_DS_TEXTURE:
      needed = (unsigned)D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES;
      reason = "does not have D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES";
      break;
   default:
      d3d12_resource_rules_reject(err, "heap category", (unsigned)category,
                                  "is not a known heap category");
      return 0;
   }

   if ((flags & needed) == 0) {
      d3d12_resource_rules_reject(err, "heap Flags", flags, reason);
      return 0;
   }

   return 1;
}

/* 缓冲放置时的分配大小：收紧时 align(Width, 256)，否则 align(Width, 64 KiB)。
 * 调用前先经 d3d12_resource_buffer_desc_valid 校验，Width 超出上限的取值不经过
 * 这两个函数。 */
static inline uint64_t
d3d12_resource_placement_size(const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   if (!d3d12_resource_rules_tight(desc))
      return d3d12_resource_size_rounded(desc->Width);
   return (desc->Width + (D3D12_RESOURCE_TIGHT_PLACEMENT_ALIGNMENT - 1)) &
          ~(uint64_t)(D3D12_RESOURCE_TIGHT_PLACEMENT_ALIGNMENT - 1);
}

/* 按堆截短的分配大小。OpenExistingHeapFromAddress 与跨适配器堆的大小是内核驱动
 * 按页取整的字节数（例如 4096），不一定是 64 KiB 的整数倍；UE 的 GPU 崩溃追踪在
 * 这样的 4096 字节堆的偏移 0 上放 1536 字节的缓冲，运行时已核对收下。缓冲实际
 * 占用的 [offset, offset + width) 落在堆内、取整后的 size 超出堆尾时，分配大小
 * 截到堆的剩余部分；width 本身放不下时原样返回，由放置判定拒绝。64 KiB 整数倍
 * 的堆上偏移按 64 KiB（收紧时 256 字节）对齐，堆的剩余部分是对齐粒度的整数倍，
 * width 放得下时取整后的 size 也放得下，截短不发生，结果与不截时相同。 */
static inline uint64_t
d3d12_resource_placement_fit_size(uint64_t offset, uint64_t size,
                                  uint64_t width, uint64_t heap_size)
{
   if (offset <= heap_size && width <= heap_size - offset &&
       size > heap_size - offset)
      return heap_size - offset;
   return size;
}

/* 缓冲放置偏移的对齐：收紧时 256 字节，否则 64 KiB。 */
static inline unsigned
d3d12_resource_placement_alignment(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   return d3d12_resource_rules_tight(desc)
             ? D3D12_RESOURCE_TIGHT_PLACEMENT_ALIGNMENT
             : D3D12_RESOURCE_PLACEMENT_ALIGNMENT;
}

/* 偏移加分配大小不超过堆的大小（偏移本身越过堆尾也算放不下）。放置校验的第 2
 * 条；建入口据此区分"放不下"（回 E_OUTOFMEMORY）与其余拒绝（回 E_INVALIDARG）。 */
static inline int
d3d12_resource_placement_fits(uint64_t offset, uint64_t size,
                              uint64_t heap_size)
{
   return offset <= heap_size && size <= heap_size - offset;
}

/* 放置偏移的校验。收下回 1；拒绝回 0，并写出第一个不合格的对象与取值：
 *   1. 偏移与 alignment 对齐（调用方传 d3d12_resource_placement_alignment 的
 *      回答：256 或 64 KiB）；
 *   2. 偏移加资源的分配大小不超过堆的大小（size 是按对齐取整、再经
 *      d3d12_resource_placement_fit_size 按堆截短的分配大小；heap_size 是堆的
 *      字节数，打开的跨适配器堆按页取整，不一定是 64 KiB 的整数倍）；
 *   3. 堆的 Flags 放这一类资源（见上一个函数，类别由 d3d12_resource_placement_category
 *      回答）。
 * 次序固定（design.md"放置偏移"）。 */
static inline int
d3d12_resource_placement_valid(uint64_t offset, uint64_t size,
                               unsigned alignment,
                               enum d3d12_resource_heap_category category,
                               D3D12DDI_HEAP_FLAGS heap_flags,
                               uint64_t heap_size,
                               struct d3d12_resource_rules_error *err)
{
   if ((offset & (alignment - 1)) != 0) {
      d3d12_resource_rules_reject(
         err, "ReuseBufferGPUVA.BaseAddress.UMD.Offset", offset,
         alignment == D3D12_RESOURCE_TIGHT_PLACEMENT_ALIGNMENT
            ? "is not 256 B aligned"
            : "is not 64 KiB aligned");
      return 0;
   }

   if (!d3d12_resource_placement_fits(offset, size, heap_size)) {
      d3d12_resource_rules_reject(
         err, "ReuseBufferGPUVA.BaseAddress.UMD.Offset", offset,
         "offset plus size exceeds the heap");
      return 0;
   }

   return d3d12_resource_heap_allows_category(heap_flags, category, err);
}

/* 缓冲的 GPU 地址：堆的地址加放置偏移。调用前先经
 * d3d12_resource_placement_valid 校验，偏移与大小都落在堆里。 */
static inline D3D12DDI_GPU_VIRTUAL_ADDRESS
d3d12_resource_gpu_va(D3D12DDI_GPU_VIRTUAL_ADDRESS heap_va, uint64_t offset)
{
   return heap_va + offset;
}

/* 运行时要求预留的范围 [start, start + size) 按地址堆 [heap_start,
 * heap_start + heap_size) 裁剪，落在堆内的部分写进 out：
 *
 *   - 整条在堆内：原样返回；
 *   - 跨堆起点或终点、覆盖整个堆：返回交集；
 *   - 在堆外、长度为 0、范围或堆的末尾回绕：返回空（收下回 0，out 的起点与
 *     终点都写 0）。
 *
 * 收下（交集非空）回 1，返回空回 0。回绕的两段按空处理，不把回绕后的长度
 * 当作有效范围（design.md"预留范围的裁剪"）。
 *
 * 实现是 panfrost/lib/pan_va_range.h 的 pan_va_range_clip（PanVK 适配层预留时调
 * 同一份）；这里只把它的结果抄进前端的结构，名字与签名保持不变。 */
static inline int
d3d12_resource_clip_reserved_range(uint64_t start, uint64_t size,
                                   uint64_t heap_start, uint64_t heap_size,
                                   struct d3d12_resource_va_range *out)
{
   struct pan_va_range clipped;
   const int ret =
      pan_va_range_clip(start, size, heap_start, heap_size, &clipped);

   out->start = clipped.start;
   out->end = clipped.end;
   return ret;
}

/* 合并预留范围时丢弃一条的原因短语（英文，调用方直接写进日志行）。回绕分两种：
 * 取整前终点就跨过 2^64，与终点向上取整到 64 KiB 时跨过 2^64。 */
#define D3D12_RESOURCE_MERGE_DROP_SIZE_ZERO "size 0"
#define D3D12_RESOURCE_MERGE_DROP_WRAPS "end wraps past 2^64"
#define D3D12_RESOURCE_MERGE_DROP_WRAPS_ROUNDED \
   "end wraps past 2^64 after alignment"
#define D3D12_RESOURCE_MERGE_DROP_OUTSIDE "no part inside the GPU address heap"

/* 第一条被丢弃的范围：它在输入数组里的序号与上面的一条原因短语。没有丢弃时
 * 序号写成输入的条数、原因为空。 */
struct d3d12_resource_merge_drop {
   uint32_t index;
   const char *reason;
};

/* 运行时交下的预留范围按设备地址堆取整、裁剪、排序并合并：
 *
 *   1. 长度为 0 的范围丢弃；
 *   2. 终点跨过 2^64 的范围丢弃；
 *   3. 起点按 64 KiB 向下、终点按 64 KiB 向上取整，取整后的终点跨过 2^64 时
 *      丢弃；
 *   4. 与地址堆求交集（d3d12_resource_clip_reserved_range），交集为空的丢弃；
 *   5. 按起点排序，把重叠与相邻（下一条起点不大于上一条终点）的合并。
 *
 * 输出条数不超过输入条数，调用方按输入条数分配 out。64 KiB 是本驱动分配 GPU
 * 地址的最小粒度，也是 util_vma_heap 在主堆里取址的对齐。out_n 写出合并后的
 * 条数，dropped 写出丢弃的总条数，first_drop 写出第一条丢弃的序号与原因；三个
 * 指针都可以为空。in 为空、n 为 0 或 out 为空时写出 0 条。
 *
 * 排序用插入排序：条数来自抓帧文件，一次建设备只排一次，条数远小于需要
 * qsort 的量。 */
static inline void
d3d12_resource_merge_reserved_ranges(
   const D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE *in, uint32_t n,
   uint64_t heap_start, uint64_t heap_size,
   struct d3d12_resource_va_range *out, uint32_t *out_n,
   struct d3d12_resource_merge_drop *first_drop, uint32_t *dropped)
{
   const uint64_t page = D3D12_RESOURCE_PLACEMENT_ALIGNMENT;
   uint32_t count = 0;
   uint32_t drop_count = 0;
   uint32_t i, j;

   if (first_drop != NULL) {
      first_drop->index = n;
      first_drop->reason = NULL;
   }
   if (dropped != NULL)
      *dropped = 0;
   if (out_n != NULL)
      *out_n = 0;
   if (in == NULL || out == NULL || n == 0)
      return;

   for (i = 0; i < n; i++) {
      uint64_t start = in[i].StartAddress;
      uint64_t size = in[i].SizeInBytes;
      uint64_t end = 0;
      struct d3d12_resource_va_range clipped;
      const char *reason = NULL;

      if (size == 0) {
         reason = D3D12_RESOURCE_MERGE_DROP_SIZE_ZERO;
      } else if (size > ~(uint64_t)0 - start) {
         reason = D3D12_RESOURCE_MERGE_DROP_WRAPS;
      } else {
         end = start + size;
         start &= ~(page - 1);
         if (end > ~(uint64_t)0 - (page - 1)) {
            reason = D3D12_RESOURCE_MERGE_DROP_WRAPS_ROUNDED;
         } else {
            end = (end + (page - 1)) & ~(page - 1);
            if (!d3d12_resource_clip_reserved_range(start, end - start,
                                                    heap_start, heap_size,
                                                    &clipped))
               reason = D3D12_RESOURCE_MERGE_DROP_OUTSIDE;
         }
      }

      if (reason != NULL) {
         if (drop_count == 0 && first_drop != NULL) {
            first_drop->index = i;
            first_drop->reason = reason;
         }
         drop_count++;
         continue;
      }

      /* 按起点插入到已排好的部分。 */
      j = count;
      while (j > 0 && out[j - 1].start > clipped.start) {
         out[j] = out[j - 1];
         j--;
      }
      out[j] = clipped;
      count++;
   }

   /* 合并重叠与相邻：下一条起点不大于上一条终点时并成一条。 */
   j = 0;
   for (i = 1; i < count; i++) {
      if (out[i].start <= out[j].end) {
         if (out[i].end > out[j].end)
            out[j].end = out[i].end;
      } else {
         out[++j] = out[i];
      }
   }
   count = count > 0 ? j + 1 : 0;

   if (out_n != NULL)
      *out_n = count;
   if (dropped != NULL)
      *dropped = drop_count;
}

#endif /* D3D12_RESOURCE_RULES_H */
