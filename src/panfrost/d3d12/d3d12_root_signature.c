/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 根签名的实现（模块文档 rk3588gpu-win/docs/d3d12/binding/root-signature/）。
 *
 * 三个设备核心表项按同一个规划函数算布局：pfnCalcPrivateRootSignatureSize 只
 * 报告字节数，pfnCreateRootSignature 用同一份规划把对象就地构造在运行时的私有
 * 内存里。两处共用规划的原因：私有内存的大小由运行时按前者的返回值分配，两处
 * 各算一遍时，任何一项取值不同都会写到分配范围之外。
 *
 * 布局：推常量分成三段，段内按声明次序。
 * - 根描述符（CBV、SRV、UAV）在块首，每个 2 个双字，放 64 位 GPU 地址；
 * - 根常量紧随其后，占 Num32BitValues 个双字，直接就是推常量的内容；
 * - 描述符表在最后，每张表 1 个双字，放堆内偏移，着色器据此算描述符下标。
 * 根描述符放在块首的原因：翻译库把每个根描述符做成块首的一个成员（2 个双字），
 * 根常量字排在这些成员之后。当根描述符夹在根常量中间时，成员偏移与双字起点
 * 对不上。因此三段分开排。查询函数给出的序号可以直接交给翻译库：根描述符的
 * 序号当作 root_constant_index，根常量与描述符表的字序号当作 root_constant_index
 * 或 offset_in_words。翻译库自己再加上根描述符的个数。
 * 合计不得超过 D3D12_RSIG_MAX_DWORDS（64 个双字，即 256 字节）。这个上限与
 * PanVK 的推常量上限（256 字节）相同，因此布局可以直接交给推常量，不需要另行
 * 分配上传内存。合计按声明次序累计，三段重排不改变合计，也不改变越限时的日志行。
 *
 * 校验与日志的取舍：
 * - 每个校验失败都写出对象（哪个根参数、哪个范围）、字段与取值，按"只写一次再
 *   计数"登记，便于上板时从一轮日志看出被拒绝的原因（模块文档 reference.md 的
 *   "日志行"）。
 * - 头文件之外新增的 Flags 位只写一行，不拒绝：提前拒绝会使运行时此后传入的
 *   根签名无法创建（模块文档 design.md 的"校验"）。
 * - 版本 1.0 不看描述符范围与根描述符上的 Flags 字段，运行时在 1.0 版把两处填 0。
 *   本驱动照抄这两处，不据此拒绝。
 * - 无界范围（NumDescriptors 为 D3D12_RSIG_APPEND）记下整张表为无界，只写一行：
 *   它的描述符个数由堆内偏移与着色器决定，根签名布局不为它定个数；绑定时由
 *   d3d12_dxil_bindings.h 按 D3D12_DXIL_BINDING_RANGE_UNBOUNDED 只核起点。
 *
 * 两个直接索引标志（0x400 与 0x800）随根签名记下，由查询函数
 * d3d12_root_signature_heap_indexing 交出，建成行写明哪几个视图取自堆。上传
 * 一侧按标志核对两块堆是否已设置。与 LOCAL_ROOT_SIGNATURE（0x80）同用时建立
 * 返回 E_INVALIDARG 并写一行原因：着色器模型 6.6 的动态资源不允许本地根签名带
 * 这两个标志。
 *
 * 静态采样器集合（模块文档 design.md 的"静态采样器集合"）：根签名带静态采样器
 * 时，建立按固定次序做三件事——经堆模块的 d3d12_heap_create_embedded 建一块
 * N × 32 字节的内嵌 GPU 内存并映射、清零（堆对象的存储放在私有内存末段，运行
 * 时分配由核心层交出；描述符堆用同一个函数），逐个经
 * d3d12_static_sampler_encode 编码写进映射的第 i × 32 字节，再经后端
 * heap_set_create 建第 3 套外部集合（套号 D3D12_BIND_SET_STATIC_SAMPLERS，绑定
 * i 就是第 i 个静态采样器）。三样都建成之后才记头部句柄与存活计数，中途失败按
 * 相反次序收尾：内存建立与映射失败返回 E_OUTOFMEMORY（原始 HRESULT 写进日志），
 * 设备没有按架构函数表或后端没有建集合的入口、集合建立失败返回 E_FAIL。采样器描
 * 述的表外取值只换成缺省值并写原因（d3d12_sampler_rules.h），不使根签名建不
 * 成。集合的建成行与拆除行每次都写：命令列表一侧按根签名换用集合，出问题时要
 * 从一轮日志对出根签名与集合。
 * 没有静态采样器时三样都不建：运行时建设备时建一个 0 参数、0 静态采样器的内部
 * 空根签名（开发板实测），它不分配 GPU 内存。
 *
 * 代价：一个根签名的全部布局在私有内存里连续存放，外部模块按查询函数取用，不
 * 拷贝，因此根签名在 pfnDestroyRootSignature 之前必须保持有效。
 *
 * 文档：D12-BIND-RSIG
 */

#include "d3d12_root_signature.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "d3d12_bind_layout.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_sampler.h"

/* 已知的 D3D12DDI_ROOT_SIGNATURE_FLAGS 位：0x001～0x800 全部有定义（输入布局、
 * 拒绝五个阶段的访问、流输出、本地根签名、间接索引的两个堆）。其余位只写一行，
 * 不拒绝。 */
#define D3D12_RSIG_KNOWN_FLAGS 0x00000FFFu

/* 已知的 D3D12DDI_DESCRIPTOR_RANGE_FLAGS 位（1.1 版起有值）：0x001～0x008 与
 * 0x10000（保留缓冲边界检查的静态描述符）。 */
#define D3D12_RSIG_KNOWN_RANGE_FLAGS 0x0001000Fu

/* 已知的 D3D12DDI_ROOT_DESCRIPTOR_FLAGS 位（1.1 版起有值）：0x002～0x008。 */
#define D3D12_RSIG_KNOWN_DESCRIPTOR_FLAGS 0x0000000Eu

/* 上面三个掩码与两个直接索引标志取自头文件的枚举取值。头文件的取值改变时
 * 掩码要跟着改，这里在编译期核对五个端点。 */
typedef char d3d12_rsig_flag_mask_check
   [(D3D12DDI_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED == 0x800u &&
     D3D12DDI_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED == 0x400u &&
     D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE == 0x80u &&
     D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_DATA_STATIC == 0x8u &&
     D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_DATA_STATIC == 0x8u) ? 1 : -1];

/* 根签名对象：定长头部加三块变长数组，数组紧跟在头部之后，按 8 字节对齐依次为
 * 根参数表、描述符范围表、静态采样器表。数组位置记在头部；外部模块不读这些字
 * 段，经 d3d12_root_signature_* 查询函数取用。推常量的三段记在每个参数的起点
 * 里，不另占一块数组。带静态采样器时，静态采样器表之后还有一块内嵌 GPU 内存
 * 的堆对象存储（embedded_offset，按 16 字节对齐），集合与内存的句柄记在头部：
 * 销毁按它们把资源交回。 */
struct d3d12_root_signature {
   UINT version;
   UINT node_mask;
   D3D12DDI_ROOT_SIGNATURE_FLAGS flags;
   UINT num_parameters;
   UINT num_static_samplers;
   UINT num_ranges;
   UINT push_constant_dwords;
   SIZE_T parameters_offset;
   SIZE_T ranges_offset;
   SIZE_T samplers_offset;
   /* 内嵌 GPU 内存的堆对象存储相对对象起点的字节数；没有静态采样器时为 0。 */
   SIZE_T embedded_offset;
   /* 内嵌堆已建出并映射（销毁时要解除映射并销毁）。 */
   int embedded_live;
   /* 第 3 套外部描述符集（后端 heap_set_create 交出的不透明指针）。 */
   void *static_set;
   SIZE_T private_size;
};

/* 三块变长数组、内嵌堆存储的位置与私有内存的总字节数。 */
struct d3d12_rsig_offsets {
   SIZE_T parameters;
   SIZE_T ranges;
   SIZE_T samplers;
   SIZE_T embedded;
   SIZE_T total;
};

/* 一次规划的结论：校验通过的取值与算好的布局。 */
struct d3d12_rsig_plan {
   UINT version;
   UINT node_mask;
   D3D12DDI_ROOT_SIGNATURE_FLAGS flags;
   UINT num_parameters;
   /* 全部描述符表的范围个数之和。逐表按 64 位累加，规划结束时核对放得进
    * UINT（范围的下标 first_range 是 UINT）。 */
   uint64_t num_ranges;
   UINT num_static_samplers;
   UINT push_constant_dwords;
   struct d3d12_rsig_offsets offsets;
};

/* 进程内存活的根签名数，只在日志与单测里使用。 */
static volatile LONG d3d12_rsig_live;

/* 版本号在日志里的写法。 */
static const char *
d3d12_rsig_version_name(UINT version)
{
   switch (version) {
   case D3D12_RSIG_VERSION_1_0:
      return "1_0";
   case D3D12_RSIG_VERSION_1_1:
      return "1_1";
   case D3D12_RSIG_VERSION_1_2:
      return "1_2";
   default:
      return "unknown";
   }
}

/* 直接索引的位在日志里的写法（建成行用）：none、views、samplers、
 * views+samplers，表外取值写 unknown。 */
static const char *
d3d12_rsig_heap_indexing_name(unsigned bits)
{
   switch (bits) {
   case 0:
      return "none";
   case D3D12_RSIG_HEAP_INDEXED_VIEWS:
      return "views";
   case D3D12_RSIG_HEAP_INDEXED_SAMPLERS:
      return "samplers";
   case D3D12_RSIG_HEAP_INDEXED_VIEWS | D3D12_RSIG_HEAP_INDEXED_SAMPLERS:
      return "views+samplers";
   default:
      return "unknown";
   }
}

/* CBV、SRV、UAV 是根描述符：每个占块首的 2 个双字。描述符表与根常量不是。 */
static bool
d3d12_rsig_is_root_descriptor(D3D12DDI_ROOT_PARAMETER_TYPE type)
{
   return type == D3D12DDI_ROOT_PARAMETER_TYPE_CBV ||
          type == D3D12DDI_ROOT_PARAMETER_TYPE_SRV ||
          type == D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
}

const char *
d3d12_root_signature_parameter_type_name(D3D12DDI_ROOT_PARAMETER_TYPE type)
{
   switch (type) {
   case D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE:
      return "DESCRIPTOR_TABLE";
   case D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
      return "32BIT_CONSTANTS";
   case D3D12DDI_ROOT_PARAMETER_TYPE_CBV:
      return "CBV";
   case D3D12DDI_ROOT_PARAMETER_TYPE_SRV:
      return "SRV";
   case D3D12DDI_ROOT_PARAMETER_TYPE_UAV:
      return "UAV";
   default:
      return "unknown";
   }
}

static uint64_t
d3d12_rsig_align(uint64_t offset, uint64_t align)
{
   return (offset + (align - 1u)) & ~(align - 1u);
}

/* 私有内存的分段按 64 位计算：范围个数是各表 NumDescriptorRanges 之和，每个
 * 32 位，乘以每个范围的字节数可能超出 32 位。每一步的值都远小于 2^64（参数
 * 不超过 64 个，范围总数不超过 2^32 - 1，静态采样器不超过 2032 个），按 64 位
 * 累加不会回绕；最后核对总字节数放得进 SIZE_T，放不下时返回 false。 */
static bool
d3d12_rsig_offsets(UINT num_parameters, uint64_t num_ranges,
                   UINT num_static_samplers, struct d3d12_rsig_offsets *offsets)
{
   uint64_t offset = d3d12_rsig_align(sizeof(struct d3d12_root_signature), 8);
   uint64_t parameters, ranges, samplers, embedded = 0;

   parameters = offset;
   offset = d3d12_rsig_align(
      offset + (uint64_t)num_parameters * sizeof(struct d3d12_rsig_parameter),
      8);
   ranges = offset;
   offset = d3d12_rsig_align(
      offset + num_ranges * sizeof(struct d3d12_rsig_range), 8);
   samplers = offset;
   offset += (uint64_t)num_static_samplers *
             sizeof(D3D12DDI_STATIC_SAMPLER_0100);
   /* 内嵌 GPU 内存只随静态采样器出现，堆对象存储按 16 字节对齐放在末段（与描
    * 述符堆的内嵌写法相同；d3d12_heap 里有锁与 64 位字段）。运行时的分配不在这
    * 块私有内存里，由核心层另行交出。 */
   if (num_static_samplers > 0) {
      embedded = d3d12_rsig_align(offset, 16);
      offset = embedded + d3d12_heap_private_size();
   }
   if (offset > (uint64_t)SIZE_MAX)
      return false;
   offsets->parameters = (SIZE_T)parameters;
   offsets->ranges = (SIZE_T)ranges;
   offsets->samplers = (SIZE_T)samplers;
   offsets->embedded = (SIZE_T)embedded;
   offsets->total = (SIZE_T)offset;
   return true;
}

/* 一个根参数占用的推常量双字数，同时完成取值校验。返回 E_INVALIDARG 时已写一行
 * 原因。where 是调用点；范围数累加到 num_ranges。 */
static HRESULT
d3d12_rsig_plan_parameter(const char *where, UINT version, UINT index,
                          const D3D12DDI_ROOT_PARAMETER_0013 *param,
                          uint64_t *num_ranges, UINT *dwords_out)
{
   UINT j;

   if ((unsigned)param->ShaderVisibility >
       (unsigned)D3D12DDI_SHADER_VISIBILITY_MESH) {
      d3d12_log_once(where, "visibility",
                     "%s: invalid argument: parameter[%u] ShaderVisibility=%u "
                     "is not one of ALL (0) .. MESH (7), "
                     "reject with E_INVALIDARG (0x80070057)",
                     where, index, (unsigned)param->ShaderVisibility);
      return E_INVALIDARG;
   }

   switch (param->ParameterType) {
   case D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE: {
      const D3D12DDI_ROOT_DESCRIPTOR_TABLE_0013 *table =
         &param->DescriptorTable;

      /* 一张表的范围个数没有上限：d3d12umddi.h 的
       * D3D12DDI_ROOT_DESCRIPTOR_TABLE_0013 只有个数与指针，vkd3d-proton 也只
       * 遍历（libs/vkd3d/state.c 的三处 NumDescriptorRanges）。范围在对象里按
       * UINT 下标取用，累计个数放不进 UINT 时在读这张表的范围之前回
       * E_OUTOFMEMORY；私有内存放不进 SIZE_T 时由 d3d12_rsig_plan 回
       * E_OUTOFMEMORY。 */
      if (*num_ranges + (uint64_t)table->NumDescriptorRanges > UINT32_MAX) {
         d3d12_log_once(where, "range count",
                        "%s: parameter[%u] NumDescriptorRanges=%u brings the "
                        "descriptor ranges to %llu, which does not fit in "
                        "UINT, return E_OUTOFMEMORY (0x8007000e)",
                        where, index, (unsigned)table->NumDescriptorRanges,
                        (unsigned long long)(*num_ranges +
                                             table->NumDescriptorRanges));
         return E_OUTOFMEMORY;
      }
      if (table->NumDescriptorRanges > 0 && !table->pDescriptorRanges) {
         d3d12_log_once(where, "table ranges null",
                        "%s: invalid argument: parameter[%u] "
                        "pDescriptorRanges is NULL but NumDescriptorRanges=%u, "
                        "reject with E_INVALIDARG (0x80070057)",
                        where, index, (unsigned)table->NumDescriptorRanges);
         return E_INVALIDARG;
      }
      for (j = 0; j < table->NumDescriptorRanges; j++) {
         const D3D12DDI_DESCRIPTOR_RANGE_0013 *range =
            &table->pDescriptorRanges[j];

         if ((unsigned)range->RangeType >
             (unsigned)D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER) {
            d3d12_log_once(where, "range type",
                           "%s: invalid argument: parameter[%u] range[%u] "
                           "RangeType=%u is not one of SRV (0) .. SAMPLER (3), "
                           "reject with E_INVALIDARG (0x80070057)",
                           where, index, j, (unsigned)range->RangeType);
            return E_INVALIDARG;
         }
         if (version > D3D12_RSIG_VERSION_1_0 &&
             ((unsigned)range->Flags & ~D3D12_RSIG_KNOWN_RANGE_FLAGS)) {
            d3d12_log_once(where, "range flags",
                           "%s: parameter[%u] range[%u] has unknown Flags "
                           "0x%08x (known 0x%08x), continuing",
                           where, index, j, (unsigned)range->Flags,
                           D3D12_RSIG_KNOWN_RANGE_FLAGS);
         }
         if (range->NumDescriptors == D3D12_RSIG_APPEND) {
            d3d12_log_once(where, "unbounded range",
                           "%s: parameter[%u] range[%u] NumDescriptors=0x%08x "
                           "is an unbounded range: the descriptor count is "
                           "decided by the heap offset, continuing",
                           where, index, j, (unsigned)range->NumDescriptors);
         }
      }
      *num_ranges += (uint64_t)table->NumDescriptorRanges;
      *dwords_out = 1;
      return S_OK;
   }
   case D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
      if (param->Constants.Num32BitValues == 0 ||
          param->Constants.Num32BitValues > D3D12_RSIG_MAX_DWORDS) {
         d3d12_log_once(where, "constants count",
                        "%s: invalid argument: parameter[%u] "
                        "Num32BitValues=%u is not in 1..%u, "
                        "reject with E_INVALIDARG (0x80070057)",
                        where, index, (unsigned)param->Constants.Num32BitValues,
                        (unsigned)D3D12_RSIG_MAX_DWORDS);
         return E_INVALIDARG;
      }
      *dwords_out = param->Constants.Num32BitValues;
      return S_OK;
   case D3D12DDI_ROOT_PARAMETER_TYPE_CBV:
   case D3D12DDI_ROOT_PARAMETER_TYPE_SRV:
   case D3D12DDI_ROOT_PARAMETER_TYPE_UAV:
      if (version > D3D12_RSIG_VERSION_1_0 &&
          ((unsigned)param->Descriptor.Flags &
           ~D3D12_RSIG_KNOWN_DESCRIPTOR_FLAGS)) {
         d3d12_log_once(where, "descriptor flags",
                        "%s: parameter[%u] has unknown Flags 0x%08x "
                        "(known 0x%08x), continuing",
                        where, index, (unsigned)param->Descriptor.Flags,
                        D3D12_RSIG_KNOWN_DESCRIPTOR_FLAGS);
      }
      *dwords_out = 2;
      return S_OK;
   default:
      d3d12_log_once(where, "parameter type",
                     "%s: invalid argument: parameter[%u] ParameterType=%u is "
                     "not one of DESCRIPTOR_TABLE (0) .. UAV (4), "
                     "reject with E_INVALIDARG (0x80070057)",
                     where, index, (unsigned)param->ParameterType);
      return E_INVALIDARG;
   }
}

/* 校验静态采样器：可见性越界时拒绝并写一行原因。 */
static HRESULT
d3d12_rsig_plan_samplers(const char *where,
                         const D3D12DDI_ROOT_SIGNATURE_0100 *rs)
{
   UINT i;

   for (i = 0; i < rs->NumStaticSamplers; i++) {
      const D3D12DDI_STATIC_SAMPLER_0100 *sampler = &rs->pStaticSamplers[i];

      if ((unsigned)sampler->ShaderVisibility >
          (unsigned)D3D12DDI_SHADER_VISIBILITY_MESH) {
         d3d12_log_once(where, "sampler visibility",
                        "%s: invalid argument: static sampler[%u] "
                        "ShaderVisibility=%u is not one of "
                        "ALL (0) .. MESH (7), reject with E_INVALIDARG "
                        "(0x80070057)",
                        where, i, (unsigned)sampler->ShaderVisibility);
         return E_INVALIDARG;
      }
   }
   return S_OK;
}

/* 校验入参并算出推常量合计与私有内存分段。合计按声明次序累计，与三段的
 * 排列无关。成功返回 S_OK 并填好 plan；参数不合法返回 E_INVALIDARG，范围总数
 * 放不进 UINT 或私有内存放不进 SIZE_T 返回 E_OUTOFMEMORY，都已写一行写出对象、
 * 字段与取值。三段的起点在创建时再排。 */
static HRESULT
d3d12_rsig_plan(const char *where,
                const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 *pArgs,
                struct d3d12_rsig_plan *plan)
{
   const D3D12DDI_ROOT_SIGNATURE_0100 *rs;
   UINT dwords = 0;
   UINT i;

   memset(plan, 0, sizeof(*plan));

   if (!pArgs) {
      d3d12_log_once(where, "null args",
                     "%s: invalid argument: pArgs is NULL, "
                     "reject with E_INVALIDARG (0x80070057)",
                     where);
      return E_INVALIDARG;
   }
   if (pArgs->Version != D3D12_RSIG_VERSION_1_0 &&
       pArgs->Version != D3D12_RSIG_VERSION_1_1 &&
       pArgs->Version != D3D12_RSIG_VERSION_1_2) {
      d3d12_log_once(where, "version",
                     "%s: invalid argument: pArgs->Version=0x%08x is not "
                     "1_0 (0x1), 1_1 (0x2) or 1_2 (0x3), "
                     "reject with E_INVALIDARG (0x80070057)",
                     where, (unsigned)pArgs->Version);
      return E_INVALIDARG;
   }
   rs = pArgs->pRootSignature_1_2;
   if (!rs) {
      d3d12_log_once(where, "null root signature",
                     "%s: invalid argument: pArgs->pRootSignature_1_2 is NULL, "
                     "reject with E_INVALIDARG (0x80070057)",
                     where);
      return E_INVALIDARG;
   }
   if (rs->NumParameters > D3D12_RSIG_MAX_PARAMETERS) {
      d3d12_log_once(where, "parameters count",
                     "%s: invalid argument: NumParameters=%u exceeds %u, "
                     "reject with E_INVALIDARG (0x80070057)",
                     where, (unsigned)rs->NumParameters,
                     (unsigned)D3D12_RSIG_MAX_PARAMETERS);
      return E_INVALIDARG;
   }
   if (rs->NumParameters > 0 && !rs->pRootParameters) {
      d3d12_log_once(where, "null root parameters",
                     "%s: invalid argument: pRootParameters is NULL but "
                     "NumParameters=%u, reject with E_INVALIDARG (0x80070057)",
                     where, (unsigned)rs->NumParameters);
      return E_INVALIDARG;
   }
   if (rs->NumStaticSamplers > D3D12_RSIG_MAX_STATIC_SAMPLERS) {
      d3d12_log_once(where, "samplers count",
                     "%s: invalid argument: NumStaticSamplers=%u exceeds %u, "
                     "reject with E_INVALIDARG (0x80070057)",
                     where, (unsigned)rs->NumStaticSamplers,
                     (unsigned)D3D12_RSIG_MAX_STATIC_SAMPLERS);
      return E_INVALIDARG;
   }
   if (rs->NumStaticSamplers > 0 && !rs->pStaticSamplers) {
      d3d12_log_once(where, "null static samplers",
                     "%s: invalid argument: pStaticSamplers is NULL but "
                     "NumStaticSamplers=%u, reject with E_INVALIDARG "
                     "(0x80070057)",
                     where, (unsigned)rs->NumStaticSamplers);
      return E_INVALIDARG;
   }
   if ((unsigned)rs->Flags & ~D3D12_RSIG_KNOWN_FLAGS) {
      d3d12_log_once(where, "unknown flags",
                     "%s: unknown Flags 0x%08x (known 0x%08x), continuing",
                     where, (unsigned)rs->Flags, D3D12_RSIG_KNOWN_FLAGS);
   }
   /* 本地根签名与两个直接索引标志同用：着色器模型 6.6 的动态资源不允许本地根
    * 签名带这两个标志，三个版本都拒绝。 */
   if (((unsigned)rs->Flags &
        D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE) != 0 &&
       ((unsigned)rs->Flags &
        (D3D12DDI_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
         D3D12DDI_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED)) != 0) {
      const unsigned direct =
         (unsigned)rs->Flags &
         (D3D12DDI_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
          D3D12DDI_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED);
      const char *name;

      if (direct ==
          (unsigned)D3D12DDI_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED)
         name = "CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED";
      else if (direct ==
               (unsigned)D3D12DDI_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED)
         name = "SAMPLER_HEAP_DIRECTLY_INDEXED";
      else
         name = "CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED and "
                "SAMPLER_HEAP_DIRECTLY_INDEXED";
      d3d12_log_once(where, "local root signature heap indexing",
                     "%s: invalid argument: Flags=0x%08x combines "
                     "LOCAL_ROOT_SIGNATURE with %s, which the shader model "
                     "6.6 dynamic resources forbid on local root signatures, "
                     "reject with E_INVALIDARG (0x80070057)",
                     where, (unsigned)rs->Flags, name);
      return E_INVALIDARG;
   }

   for (i = 0; i < rs->NumParameters; i++) {
      UINT dwords_here = 0;
      HRESULT hr;

      hr = d3d12_rsig_plan_parameter(where, pArgs->Version, i,
                                     &rs->pRootParameters[i],
                                     &plan->num_ranges, &dwords_here);
      if (hr != S_OK)
         return hr;
      dwords += dwords_here;
      if (dwords > D3D12_RSIG_MAX_DWORDS) {
         d3d12_log_once(where, "push constant dwords",
                        "%s: invalid argument: parameter[%u] type=%s takes %u "
                        "dwords, the root signature reaches %u dwords and "
                        "exceeds %u, reject with E_INVALIDARG (0x80070057)",
                        where, i,
                        d3d12_root_signature_parameter_type_name(
                           rs->pRootParameters[i].ParameterType),
                        dwords_here, dwords,
                        (unsigned)D3D12_RSIG_MAX_DWORDS);
         return E_INVALIDARG;
      }
   }

   if (d3d12_rsig_plan_samplers(where, rs) != S_OK)
      return E_INVALIDARG;

   plan->version = pArgs->Version;
   plan->node_mask = pArgs->NodeMask;
   plan->flags = rs->Flags;
   plan->num_parameters = rs->NumParameters;
   plan->num_static_samplers = rs->NumStaticSamplers;
   plan->push_constant_dwords = dwords;
   if (!d3d12_rsig_offsets(plan->num_parameters, plan->num_ranges,
                           plan->num_static_samplers, &plan->offsets)) {
      d3d12_log_once(where, "private size",
                     "%s: NumParameters=%u with %llu descriptor ranges in "
                     "total and NumStaticSamplers=%u: the private memory does "
                     "not fit in SIZE_T, return "
                     "E_OUTOFMEMORY (0x8007000e)",
                     where, (unsigned)plan->num_parameters,
                     (unsigned long long)plan->num_ranges,
                     (unsigned)plan->num_static_samplers);
      return E_OUTOFMEMORY;
   }
   return S_OK;
}

SIZE_T APIENTRY
d3d12_root_signature_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 *pArgs)
{
   struct d3d12_rsig_plan plan;

   /* 设备句柄只作标识：私有内存的大小只取决于根签名本身。 */
   (void)hDevice;

   /* 返回值装不下错误码：入参不合法时返回 0，运行时不分配私有内存，随后的
    * pfnCreateRootSignature 用同一份规划拒绝并写出原因。这里补一行写明本函数的
    * 答复是 0，避免把上一行的拒绝结果当成这个函数的返回值。 */
   if (d3d12_rsig_plan("pfnCalcPrivateRootSignatureSize", pArgs, &plan) !=
       S_OK) {
      d3d12_log_once("pfnCalcPrivateRootSignatureSize", "size reply",
                     "pfnCalcPrivateRootSignatureSize: invalid arguments, "
                     "return 0 as the private size; pfnCreateRootSignature "
                     "rejects the same arguments with the HRESULT in the "
                     "line above");
      return 0;
   }

   if (d3d12_log_verbose_enabled()) {
      const D3D12DDI_ROOT_SIGNATURE_0100 *rs = pArgs->pRootSignature_1_2;

      d3d12_log_verbose("pfnCalcPrivateRootSignatureSize: Version=%s (0x%x) "
                        "NumParameters=%u NumStaticSamplers=%u Flags=0x%08x, "
                        "push-constant dwords=%u/%u, private size=%llu bytes",
                        d3d12_rsig_version_name(plan.version),
                        (unsigned)plan.version, (unsigned)plan.num_parameters,
                        (unsigned)plan.num_static_samplers, (unsigned)rs->Flags,
                        (unsigned)plan.push_constant_dwords,
                        (unsigned)D3D12_RSIG_MAX_DWORDS,
                        (unsigned long long)plan.offsets.total);
   }
   return plan.offsets.total;
}

/* 复制一张描述符表的范围，同时算出每个范围在表内的起点与整张表的描述符个数。
 * 返回 D3D12_RSIG_APPEND 表示表里有范围是无界的。 */
static UINT
d3d12_rsig_copy_ranges(const D3D12DDI_ROOT_DESCRIPTOR_TABLE_0013 *table,
                       struct d3d12_rsig_range *dst, UINT first)
{
   UINT running = 0;
   UINT i;

   for (i = 0; i < table->NumDescriptorRanges; i++) {
      const D3D12DDI_DESCRIPTOR_RANGE_0013 *src = &table->pDescriptorRanges[i];
      struct d3d12_rsig_range *range = &dst[first + i];

      range->type = src->RangeType;
      range->num_descriptors = src->NumDescriptors;
      range->base_shader_register = src->BaseShaderRegister;
      range->register_space = src->RegisterSpace;
      range->flags = src->Flags;
      if (src->OffsetInDescriptorsFromTableStart != D3D12_RSIG_APPEND)
         running = src->OffsetInDescriptorsFromTableStart;
      range->table_offset = running;
      if (src->NumDescriptors == D3D12_RSIG_APPEND)
         running = D3D12_RSIG_APPEND;
      else if (running != D3D12_RSIG_APPEND)
         running += src->NumDescriptors;
   }
   return running;
}

/* 后两段的起点。根描述符从 0 起；根常量紧随全部根描述符；描述符表再紧随
 * 全部根常量。段内的次序由创建时按声明次序往后排。params 在个数为 0 时
 * 可以是空指针，循环不读取它。 */
static void
d3d12_rsig_segment_bases(const D3D12DDI_ROOT_PARAMETER_0013 *params,
                         UINT num_parameters, UINT *constants_base,
                         UINT *tables_base)
{
   UINT descriptors = 0;
   UINT constants = 0;
   UINT i;

   for (i = 0; i < num_parameters; i++) {
      if (params[i].ParameterType ==
          D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS)
         constants += params[i].Constants.Num32BitValues;
      else if (d3d12_rsig_is_root_descriptor(params[i].ParameterType))
         descriptors += 2;
   }
   *constants_base = descriptors;
   *tables_base = descriptors + constants;
}

/* 建静态采样器集合，次序固定：内嵌 GPU 内存（N × 32 字节）的建立、映射与清
 * 零，逐个编码写入，第 3 套外部集合。三样都建成之后才写头部的两个句柄
 * （embedded_live 与 static_set），中途失败按相反次序收尾并返回：
 * - 设备没有按架构函数表（编码要 pack_sampler）或后端没有 heap_set_create：
 *   在建内存之前写原因，返回 E_FAIL；
 * - 内存建立或映射失败：堆模块写出步骤与原始 HRESULT 并收尾，这里再写一行，
 *   返回 E_OUTOFMEMORY；
 * - 集合建立失败（后端 heap_set_create）：返回 E_FAIL，原始 HRESULT 写进日志。
 * 采样器描述的表外取值由编码函数换成缺省值并写原因，不是失败。失败返回时
 * 头部的两个句柄保持清零，随后的销毁不再碰这两样资源。 */
static HRESULT
d3d12_rsig_create_static_samplers(D3D12DDI_HDEVICE hDevice,
                                  struct d3d12_device *dev,
                                  const D3D12DDI_ROOT_SIGNATURE_0100 *src,
                                  struct d3d12_root_signature *rs)
{
   const struct d3d12_device_backend *backend = dev->backend;
   D3D12DDI_HHEAP h_embedded;
   struct d3d12_heap *embedded;
   void *map_ptr = NULL;
   UINT64 gpu_address;
   void *set = NULL;
   UINT num = rs->num_static_samplers;
   HRESULT hr;
   UINT i;

   if (dev->arch_funcs == NULL || dev->arch_funcs->pack_sampler == NULL ||
       backend == NULL || backend->heap_set_create == NULL) {
      d3d12_log_once("pfnCreateRootSignature", "static samplers unusable",
                     "pfnCreateRootSignature: root signature %p cannot build "
                     "the static sampler set: arch table %p, backend %p, "
                     "heap_set_create %p, return E_FAIL (0x80004005)",
                     (void *)rs, (const void *)dev->arch_funcs,
                     (const void *)backend,
                     backend != NULL
                        ? (const void *)backend->heap_set_create
                        : NULL);
      return E_FAIL;
   }

   embedded = (struct d3d12_heap *)((char *)rs + rs->embedded_offset);
   memset(&h_embedded, 0, sizeof(h_embedded));
   h_embedded.pDrvPrivate = embedded;

   hr = d3d12_heap_create_embedded(
      hDevice, h_embedded, (UINT64)num * D3D12_BIND_HW_DESCRIPTOR_BYTES,
      "pfnCreateRootSignature", "root signature", rs, false, &map_ptr);
   if (FAILED(hr)) {
      d3d12_log_once("pfnCreateRootSignature", "static samplers memory",
                     "pfnCreateRootSignature: root signature %p embedded GPU "
                     "memory for %u static samplers is not created (HRESULT "
                     "0x%08x), return E_OUTOFMEMORY (0x8007000e)",
                     (void *)rs, num, (unsigned)hr);
      return E_OUTOFMEMORY;
   }

   /* 映射到的内存已全部清零：集合里编号在 N 之外的绑定读到的都是空描述符。
    * 设备已核过有 pack_sampler，编码不会失败。 */
   for (i = 0; i < num; i++) {
      void *dst =
         (unsigned char *)map_ptr + (size_t)i * D3D12_BIND_HW_DESCRIPTOR_BYTES;

      d3d12_static_sampler_encode(dev, &src->pStaticSamplers[i], dst);
   }

   gpu_address = d3d12_heap_address(embedded);
   hr = backend->heap_set_create(dev, D3D12_BIND_SET_STATIC_SAMPLERS,
                                 gpu_address, map_ptr, num, &set);
   if (FAILED(hr) || set == NULL) {
      d3d12_log_once("pfnCreateRootSignature", "static samplers set create",
                     "pfnCreateRootSignature: root signature %p static sampler "
                     "set create failed (HRESULT 0x%08x): set %u, %u samplers, "
                     "gpu 0x%llx, cpu %p, the embedded GPU memory is released, "
                     "return E_FAIL (0x80004005)",
                     (void *)rs, (unsigned)hr,
                     (unsigned)D3D12_BIND_SET_STATIC_SAMPLERS, num,
                     (unsigned long long)gpu_address, map_ptr);
      if (set != NULL && backend->heap_set_destroy != NULL)
         backend->heap_set_destroy(dev, set);
      d3d12_heap_destroy_embedded(hDevice, h_embedded);
      return E_FAIL;
   }

   rs->static_set = set;
   rs->embedded_live = 1;
   /* 建成行前 8 条写关键行，详细开关下每次都写（绑定一侧换根签名时从详细日志
    * 对出根签名与集合）；关闭时第 9 条起只计数（d3d12_log_first_n）。 */
   d3d12_log_first_n("pfnCreateRootSignature", "static sampler set",
                     "pfnCreateRootSignature: root signature %p static sampler "
                     "set created: set %u, %u samplers, %u bytes, gpu 0x%llx, "
                     "cpu %p, set %p",
                     (void *)rs, (unsigned)D3D12_BIND_SET_STATIC_SAMPLERS, num,
                     (unsigned)(num * D3D12_BIND_HW_DESCRIPTOR_BYTES),
                     (unsigned long long)gpu_address, map_ptr, set);
   return S_OK;
}

HRESULT APIENTRY
d3d12_root_signature_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 *pArgs,
   D3D12DDI_HROOTSIGNATURE hRootSignature)
{
   const D3D12DDI_ROOT_SIGNATURE_0100 *src;
   struct d3d12_device *dev;
   struct d3d12_rsig_plan plan;
   struct d3d12_root_signature *rs;
   struct d3d12_rsig_parameter *params;
   struct d3d12_rsig_range *ranges;
   D3D12DDI_STATIC_SAMPLER_0100 *samplers;
   UINT constants_base;
   UINT tables_base;
   UINT descriptor_at;
   UINT constant_at;
   UINT table_at;
   UINT range_index = 0;
   UINT i;
   HRESULT hr;
   LONG live;

   if (!hDevice.pDrvPrivate) {
      d3d12_log_once("pfnCreateRootSignature", "null device",
                     "pfnCreateRootSignature: invalid argument: hDevice is "
                     "NULL, reject with E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (!hRootSignature.pDrvPrivate) {
      d3d12_log_once("pfnCreateRootSignature", "null private memory",
                     "pfnCreateRootSignature: invalid argument: "
                     "hRootSignature.pDrvPrivate is NULL, "
                     "reject with E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   hr = d3d12_rsig_plan("pfnCreateRootSignature", pArgs, &plan);
   if (hr != S_OK)
      return hr;

   src = pArgs->pRootSignature_1_2;
   dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   rs = (struct d3d12_root_signature *)hRootSignature.pDrvPrivate;
   memset(rs, 0, plan.offsets.total);
   rs->version = plan.version;
   rs->node_mask = plan.node_mask;
   rs->flags = plan.flags;
   rs->num_parameters = plan.num_parameters;
   rs->num_static_samplers = plan.num_static_samplers;
   rs->num_ranges = (UINT)plan.num_ranges;
   rs->push_constant_dwords = plan.push_constant_dwords;
   rs->parameters_offset = plan.offsets.parameters;
   rs->ranges_offset = plan.offsets.ranges;
   rs->samplers_offset = plan.offsets.samplers;
   rs->embedded_offset = plan.offsets.embedded;
   rs->private_size = plan.offsets.total;

   params = (struct d3d12_rsig_parameter *)((char *)rs + rs->parameters_offset);
   ranges = (struct d3d12_rsig_range *)((char *)rs + rs->ranges_offset);
   samplers =
      (D3D12DDI_STATIC_SAMPLER_0100 *)((char *)rs + rs->samplers_offset);

   d3d12_rsig_segment_bases(src->pRootParameters, rs->num_parameters,
                            &constants_base, &tables_base);
   descriptor_at = 0;
   constant_at = constants_base;
   table_at = tables_base;

   for (i = 0; i < rs->num_parameters; i++) {
      const D3D12DDI_ROOT_PARAMETER_0013 *param = &src->pRootParameters[i];
      struct d3d12_rsig_parameter *dst = &params[i];

      dst->type = param->ParameterType;
      dst->visibility = param->ShaderVisibility;
      switch (param->ParameterType) {
      case D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE:
         dst->dwords = 1;
         dst->push_constant_offset = table_at;
         table_at += 1;
         dst->u.table.num_ranges = param->DescriptorTable.NumDescriptorRanges;
         dst->u.table.first_range = range_index;
         dst->u.table.num_descriptors =
            d3d12_rsig_copy_ranges(&param->DescriptorTable, ranges,
                                   range_index);
         range_index += param->DescriptorTable.NumDescriptorRanges;
         break;
      case D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
         dst->dwords = param->Constants.Num32BitValues;
         dst->push_constant_offset = constant_at;
         constant_at += dst->dwords;
         dst->u.constants.shader_register = param->Constants.ShaderRegister;
         dst->u.constants.register_space = param->Constants.RegisterSpace;
         dst->u.constants.num_32bit_values = param->Constants.Num32BitValues;
         break;
      default:
         dst->dwords = 2;
         dst->push_constant_offset = descriptor_at;
         descriptor_at += 2;
         dst->u.descriptor.shader_register = param->Descriptor.ShaderRegister;
         dst->u.descriptor.register_space = param->Descriptor.RegisterSpace;
         dst->u.descriptor.flags = param->Descriptor.Flags;
         break;
      }
   }

   if (src->NumStaticSamplers > 0) {
      memcpy(samplers, src->pStaticSamplers,
             (SIZE_T)src->NumStaticSamplers *
                sizeof(D3D12DDI_STATIC_SAMPLER_0100));
   }

   /* 静态采样器集合：内嵌 GPU 内存、编码写入与第 3 套外部集合。失败收尾在
    * d3d12_rsig_create_static_samplers 里完成，这里直接返回。 */
   if (rs->num_static_samplers > 0) {
      hr = d3d12_rsig_create_static_samplers(hDevice, dev, src, rs);
      if (hr != S_OK)
         return hr;
   }

   live = InterlockedIncrement(&d3d12_rsig_live);
   /* 建成行：游戏一局要建几百个根签名（文明 6 一局 518 个），本进程前 8 个写
    * 关键行，之后详细开关下写详细行、关闭时只计数（d3d12_log_first_n）；下面的
    * 逐参数详细行照旧。 */
   d3d12_log_first_n("pfnCreateRootSignature", "root signature",
                     "pfnCreateRootSignature: root signature %p created, "
                     "Version=%s (0x%x) NumParameters=%u NumStaticSamplers=%u "
                     "Flags=0x%08x NodeMask=%u, push-constant dwords=%u/%u, "
                     "private size=%llu bytes, heap_indexing=%s, live=%ld",
                     (void *)rs, d3d12_rsig_version_name(rs->version),
                     (unsigned)rs->version, (unsigned)rs->num_parameters,
                     (unsigned)rs->num_static_samplers, (unsigned)rs->flags,
                     (unsigned)rs->node_mask, (unsigned)rs->push_constant_dwords,
                     (unsigned)D3D12_RSIG_MAX_DWORDS,
                     (unsigned long long)rs->private_size,
                     d3d12_rsig_heap_indexing_name(
                        d3d12_root_signature_heap_indexing(rs)),
                     live);

   if (d3d12_log_verbose_enabled()) {
      for (i = 0; i < rs->num_parameters; i++) {
         const struct d3d12_rsig_parameter *param = &params[i];
         char descriptors[16];

         if (param->type == D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
            if (param->u.table.num_descriptors == D3D12_RSIG_APPEND)
               snprintf(descriptors, sizeof(descriptors), "unbounded");
            else
               snprintf(descriptors, sizeof(descriptors), "%u",
                        (unsigned)param->u.table.num_descriptors);
            d3d12_log_verbose("pfnCreateRootSignature: parameter[%u] type=%s "
                              "visibility=%u push-constant offset=%u dwords=%u "
                              "ranges=%u descriptors=%s",
                              i,
                              d3d12_root_signature_parameter_type_name(
                                 param->type),
                              (unsigned)param->visibility,
                              (unsigned)param->push_constant_offset,
                              (unsigned)param->dwords,
                              (unsigned)param->u.table.num_ranges,
                              descriptors);
         } else if (param->type ==
                    D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
            d3d12_log_verbose("pfnCreateRootSignature: parameter[%u] type=%s "
                              "visibility=%u push-constant offset=%u dwords=%u "
                              "shader register=%u space=%u values=%u",
                              i,
                              d3d12_root_signature_parameter_type_name(
                                 param->type),
                              (unsigned)param->visibility,
                              (unsigned)param->push_constant_offset,
                              (unsigned)param->dwords,
                              (unsigned)param->u.constants.shader_register,
                              (unsigned)param->u.constants.register_space,
                              (unsigned)param->u.constants.num_32bit_values);
         } else {
            d3d12_log_verbose("pfnCreateRootSignature: parameter[%u] type=%s "
                              "visibility=%u push-constant offset=%u dwords=%u "
                              "shader register=%u space=%u flags=0x%08x",
                              i,
                              d3d12_root_signature_parameter_type_name(
                                 param->type),
                              (unsigned)param->visibility,
                              (unsigned)param->push_constant_offset,
                              (unsigned)param->dwords,
                              (unsigned)param->u.descriptor.shader_register,
                              (unsigned)param->u.descriptor.register_space,
                              (unsigned)param->u.descriptor.flags);
         }
      }
   }

   return S_OK;
}

void APIENTRY
d3d12_root_signature_destroy(D3D12DDI_HDEVICE hDevice,
                             D3D12DDI_HROOTSIGNATURE hRootSignature)
{
   struct d3d12_root_signature *rs =
      (struct d3d12_root_signature *)hRootSignature.pDrvPrivate;
   LONG live;

   if (!rs) {
      d3d12_log_once("pfnDestroyRootSignature", "null handle",
                     "pfnDestroyRootSignature: invalid argument: "
                     "hRootSignature is NULL");
      return;
   }

   /* 静态采样器集合与内嵌 GPU 内存按建立的相反次序交回：先拆集合，再解除映射
    * 并销毁内嵌堆。私有内存由运行时释放，这两样是根签名自建的资源，必须在这
    * 里交回；句柄先清零，重复销毁不会二次释放。 */
   if (rs->static_set != NULL || rs->embedded_live) {
      struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;

      if (dev == NULL) {
         d3d12_log_once("pfnDestroyRootSignature", "null device",
                        "pfnDestroyRootSignature: root signature %p still "
                        "holds a static sampler set or an embedded GPU memory "
                        "but hDevice is NULL, they are not released",
                        (void *)rs);
      } else {
         const struct d3d12_device_backend *backend = dev->backend;

         if (rs->static_set != NULL) {
            void *set = rs->static_set;

            if (backend != NULL && backend->heap_set_destroy != NULL) {
               backend->heap_set_destroy(dev, set);
               d3d12_log("pfnDestroyRootSignature: root signature %p static "
                         "sampler set destroyed: set %u, %u samplers, "
                         "set %p",
                         (void *)rs,
                         (unsigned)D3D12_BIND_SET_STATIC_SAMPLERS,
                         (unsigned)rs->num_static_samplers, set);
            } else {
               d3d12_log_once("pfnDestroyRootSignature",
                              "no heap set destroy",
                              "pfnDestroyRootSignature: root signature %p has "
                              "no heap_set_destroy on device %p, the static "
                              "sampler set %p is not released",
                              (void *)rs, (void *)dev, set);
            }
            rs->static_set = NULL;
         }
         if (rs->embedded_live) {
            D3D12DDI_HHEAP h_embedded;

            memset(&h_embedded, 0, sizeof(h_embedded));
            h_embedded.pDrvPrivate = (char *)rs + rs->embedded_offset;
            d3d12_heap_destroy_embedded(hDevice, h_embedded);
            rs->embedded_live = 0;
         }
      }
   }

   live = InterlockedDecrement(&d3d12_rsig_live);
   d3d12_log("pfnDestroyRootSignature: root signature %p destroyed, "
             "Version=%s (0x%x) NumParameters=%u, live=%ld",
             (void *)rs, d3d12_rsig_version_name(rs->version),
             (unsigned)rs->version, (unsigned)rs->num_parameters, live);
}

long
d3d12_root_signature_live_count(void)
{
   return (long)InterlockedCompareExchange(&d3d12_rsig_live, 0, 0);
}

void
d3d12_ddi_area_root_signature(const struct d3d12_ddi_tables *tables)
{
   if (!tables->device_core)
      return;
   tables->device_core->pfnCalcPrivateRootSignatureSize =
      d3d12_root_signature_calc_private_size;
   tables->device_core->pfnCreateRootSignature = d3d12_root_signature_create;
   tables->device_core->pfnDestroyRootSignature = d3d12_root_signature_destroy;
}

void
d3d12_root_signature_get_layout(
   const struct d3d12_root_signature *rs,
   struct d3d12_root_signature_layout *layout)
{
   if (!rs || !layout)
      return;
   layout->version = rs->version;
   layout->node_mask = rs->node_mask;
   layout->flags = rs->flags;
   layout->num_parameters = rs->num_parameters;
   layout->num_static_samplers = rs->num_static_samplers;
   layout->push_constant_dwords = rs->push_constant_dwords;
   layout->private_size = rs->private_size;
}

unsigned
d3d12_root_signature_heap_indexing(const struct d3d12_root_signature *rs)
{
   unsigned bits = 0;

   if (!rs)
      return 0;
   if ((unsigned)rs->flags &
       D3D12DDI_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED)
      bits |= D3D12_RSIG_HEAP_INDEXED_VIEWS;
   if ((unsigned)rs->flags &
       D3D12DDI_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED)
      bits |= D3D12_RSIG_HEAP_INDEXED_SAMPLERS;
   return bits;
}

bool
d3d12_root_signature_matches_pipeline(
   const struct d3d12_root_signature *rs,
   const struct d3d12_pipeline_root_signature *pso,
   struct d3d12_root_signature_layout *out)
{
   struct d3d12_root_signature_layout layout;

   memset(&layout, 0, sizeof(layout));
   d3d12_root_signature_get_layout(rs, &layout);
   if (out != NULL)
      *out = layout;
   if (rs == NULL || pso == NULL)
      return false;
   return layout.version == pso->version &&
          layout.num_parameters == pso->num_parameters &&
          layout.num_static_samplers == pso->num_static_samplers &&
          layout.push_constant_dwords == pso->push_constant_dwords;
}

const struct d3d12_rsig_parameter *
d3d12_root_signature_parameter(const struct d3d12_root_signature *rs,
                               UINT index)
{
   if (!rs || index >= rs->num_parameters)
      return NULL;
   return &((const struct d3d12_rsig_parameter
                *)((const char *)rs + rs->parameters_offset))[index];
}

const struct d3d12_rsig_range *
d3d12_root_signature_parameter_range(const struct d3d12_root_signature *rs,
                                     UINT param_index, UINT range_index)
{
   const struct d3d12_rsig_parameter *param;
   const struct d3d12_rsig_range *ranges;

   param = d3d12_root_signature_parameter(rs, param_index);
   if (!param || param->type != D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE ||
       range_index >= param->u.table.num_ranges)
      return NULL;
   ranges = (const struct d3d12_rsig_range
                *)((const char *)rs + rs->ranges_offset);
   return &ranges[param->u.table.first_range + range_index];
}

const D3D12DDI_STATIC_SAMPLER_0100 *
d3d12_root_signature_static_sampler(const struct d3d12_root_signature *rs,
                                    UINT index)
{
   if (!rs || index >= rs->num_static_samplers)
      return NULL;
   return &((const D3D12DDI_STATIC_SAMPLER_0100
                *)((const char *)rs + rs->samplers_offset))[index];
}

UINT
d3d12_root_signature_static_sampler_copy(const struct d3d12_root_signature *rs,
                                         D3D12DDI_STATIC_SAMPLER_0100 *out,
                                         UINT capacity)
{
   const UINT count = rs ? rs->num_static_samplers : 0;

   if (out == NULL)
      return count;
   if (count < capacity)
      capacity = count;
   if (capacity > 0) {
      memcpy(out, (const char *)rs + rs->samplers_offset,
             (SIZE_T)capacity * sizeof(*out));
   }
   return count;
}

bool
d3d12_root_signature_static_sampler_same(const D3D12DDI_STATIC_SAMPLER_0100 *a,
                                         const D3D12DDI_STATIC_SAMPLER_0100 *b)
{
   if (a == NULL || b == NULL)
      return false;
   return a->Filter == b->Filter && a->AddressU == b->AddressU &&
          a->AddressV == b->AddressV && a->AddressW == b->AddressW &&
          a->MipLODBias == b->MipLODBias &&
          a->MaxAnisotropy == b->MaxAnisotropy &&
          a->ComparisonFunc == b->ComparisonFunc &&
          a->BorderColor == b->BorderColor && a->MinLOD == b->MinLOD &&
          a->MaxLOD == b->MaxLOD && a->ShaderRegister == b->ShaderRegister &&
          a->RegisterSpace == b->RegisterSpace &&
          a->ShaderVisibility == b->ShaderVisibility &&
          a->Flags == b->Flags;
}

void *
d3d12_root_signature_static_sampler_set(const struct d3d12_root_signature *rs)
{
   /* 没有静态采样器时集合没有建立：三样资源（编码、内存、集合）都不存在。 */
   if (!rs || rs->static_set == NULL)
      return NULL;
   return rs->static_set;
}

bool
d3d12_root_signature_root_descriptor_index(
   const struct d3d12_root_signature *rs, UINT index, UINT *ordinal)
{
   const struct d3d12_rsig_parameter *param;

   if (!ordinal)
      return false;
   param = d3d12_root_signature_parameter(rs, index);
   if (!param || !d3d12_rsig_is_root_descriptor(param->type))
      return false;
   /* 根描述符从块首连续排列，每个 2 个双字，中间没有空隙。序号就是起点除以 2。 */
   *ordinal = param->push_constant_offset / 2u;
   return true;
}

/* 根描述符段的双字数。字序号从这段之后起算，所以要先减去它。 */
static UINT
d3d12_rsig_root_descriptor_dwords(const struct d3d12_root_signature *rs)
{
   UINT i;
   UINT dwords = 0;

   for (i = 0; i < rs->num_parameters; i++) {
      const struct d3d12_rsig_parameter *param =
         d3d12_root_signature_parameter(rs, i);

      if (param && d3d12_rsig_is_root_descriptor(param->type))
         dwords += param->dwords;
   }
   return dwords;
}

bool
d3d12_root_signature_root_constant_word(const struct d3d12_root_signature *rs,
                                        UINT index, UINT *word)
{
   const struct d3d12_rsig_parameter *param;
   UINT descriptor_dwords;

   if (!word)
      return false;
   param = d3d12_root_signature_parameter(rs, index);
   if (!param ||
       (param->type != D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE &&
        param->type != D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS))
      return false;
   descriptor_dwords = d3d12_rsig_root_descriptor_dwords(rs);
   if (param->push_constant_offset < descriptor_dwords)
      return false;
   *word = param->push_constant_offset - descriptor_dwords;
   return true;
}
