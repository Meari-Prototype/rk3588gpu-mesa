/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 根参数的状态与上传（模块文档 rk3588gpu-win/docs/d3d12/binding/root-arguments/ 与
 * rk3588gpu-win/docs/d3d12/gfx-pipelines/gfx-root-args/）。
 *
 * 设置函数按根签名的三段布局写入推常量。描述符表只存原始 GPU 句柄，堆内偏移
 * 留到上传再换算，因此设表与设堆的先后不影响句柄。不合法的调用写明对象、字段
 * 与取值后忽略，已写入的字与堆指针保持原样。带入口名的通用版供两个绑定点的
 * 入口共用；计算一侧原有的函数名是薄包装，行为与日志不变。
 *
 * 上传经设备后端绑定四套外部描述符集并写入推常量，第 3 套是当前根签名的静态
 * 采样器集合。是否重绑看两件事：堆代数变了，或当前根签名的集合与最近一次绑定的
 * 第 3 套不是同一个指针。后一条与 vkd3d-proton 设根签名后置静态采样器集合脏
 * 位、下一次绘制或派发重绑的做法一致
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:6238-6241]。两个绑定点共用
 * PanVK 的一块推常量区，归属记在堆状态的 push_owner 里。本文件不读 PanVK 的
 * 字段。
 *
 * 根签名带直接索引标志（CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED 与
 * SAMPLER_HEAP_DIRECTLY_INDEXED）而对应的堆没有设置时，上传写一行原因后仍然
 * 继续：应用应在设根签名之前设堆，缺堆的套由 PanVK 的资源表检查让命令缓冲
 * 出错，原因行让日志能指出是哪一个根签名。
 *
 * 文档：D12-BIND-RARG
 */

#include "d3d12_cmd_root.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_device.h"
#include "d3d12_log.h"

#include <string.h>

_Static_assert(D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE == 0,
               "descriptor table is 0");
_Static_assert(D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS == 1,
               "root constants are 1");
_Static_assert(D3D12DDI_ROOT_PARAMETER_TYPE_CBV == 2, "root CBV is 2");
_Static_assert(D3D12DDI_ROOT_PARAMETER_TYPE_SRV == 3, "root SRV is 3");
_Static_assert(D3D12DDI_ROOT_PARAMETER_TYPE_UAV == 4, "root UAV is 4");

static bool
d3d12_cmd_root_ready(const char *func, const char *entry,
                     struct d3d12_root_heaps *heaps,
                     struct d3d12_root_state *state)
{
   if (heaps != NULL && state != NULL)
      return true;
   d3d12_log_once(func, "null state",
                  "%s: root heaps %p root state %p, a state pointer is NULL, "
                  "this call is ignored",
                  entry, (void *)heaps, (void *)state);
   return false;
}

static void
d3d12_cmd_root_clear_values(struct d3d12_root_state *state)
{
   memset(state->push, 0, sizeof(state->push));
   memset(state->table_handle, 0, sizeof(state->table_handle));
   state->dirty |= D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES;
}

static bool
d3d12_cmd_root_param(const char *func, const char *entry,
                     struct d3d12_root_state *state, UINT index,
                     const struct d3d12_rsig_parameter **out)
{
   struct d3d12_root_signature_layout layout;
   const struct d3d12_rsig_parameter *param;

   *out = NULL;
   if (state->signature == NULL) {
      d3d12_log_once(func, "no root signature",
                     "%s: root state %p parameter %u: root signature is NULL, "
                     "this call is ignored",
                     entry, (void *)state, index);
      return false;
   }
   param = d3d12_root_signature_parameter(state->signature, index);
   if (param == NULL) {
      memset(&layout, 0, sizeof(layout));
      d3d12_root_signature_get_layout(state->signature, &layout);
      d3d12_log_once(func, "parameter index",
                     "%s: root state %p parameter %u: RootParameterIndex %u "
                     "is outside num_parameters %u, this call is ignored",
                     entry, (void *)state, index, index, layout.num_parameters);
      return false;
   }
   *out = param;
   return true;
}

static bool
d3d12_cmd_root_expect(const char *func, const char *entry,
                      struct d3d12_root_state *state, UINT index,
                      const struct d3d12_rsig_parameter *param,
                      D3D12DDI_ROOT_PARAMETER_TYPE expect, const char *expect_name)
{
   if (param->type == expect)
      return true;
   d3d12_log_once(func, "parameter type",
                  "%s: root state %p parameter %u: type %s (%u), this entry "
                  "requires %s, this call is ignored",
                  entry, (void *)state, index,
                  d3d12_root_signature_parameter_type_name(param->type),
                  (unsigned)param->type,
                  expect_name);
   return false;
}

/* 根常量的 DestOffset 加个数不得超过该参数的 Num32BitValues。个数为 0 时不读
 * 源指针，也不改推常量。 */
static bool
d3d12_cmd_root_store_constants(const char *func, const char *entry,
                               struct d3d12_root_state *state, UINT index,
                               const struct d3d12_rsig_parameter *param,
                               UINT count, const void *src, UINT offset)
{
   UINT at;

   if (count > 0 && src == NULL) {
      d3d12_log_once(func, "null constants",
                     "%s: root state %p parameter %u: Num32BitValuesToSet %u "
                     "but pSrcData is NULL, this call is ignored",
                     entry, (void *)state, index, count);
      return false;
   }
   if (count > param->u.constants.num_32bit_values ||
       offset > param->u.constants.num_32bit_values - count) {
      d3d12_log_once(func, "constant offset",
                     "%s: root state %p parameter %u: DestOffsetIn32BitValues "
                     "%u plus count %u exceeds Num32BitValues %u, this call "
                     "is ignored",
                     entry, (void *)state, index, offset, count,
                     param->u.constants.num_32bit_values);
      return false;
   }
   if (count == 0)
      return true;
   if (param->push_constant_offset > D3D12_RSIG_MAX_DWORDS ||
       offset > D3D12_RSIG_MAX_DWORDS - param->push_constant_offset) {
      d3d12_log_once(func, "push offset",
                     "%s: root state %p parameter %u: push offset %u plus "
                     "DestOffsetIn32BitValues %u exceeds %u dwords, this call "
                     "is ignored",
                     entry, (void *)state, index, param->push_constant_offset,
                     offset, D3D12_RSIG_MAX_DWORDS);
      return false;
   }
   at = param->push_constant_offset + offset;
   if (count > D3D12_RSIG_MAX_DWORDS - at) {
      d3d12_log_once(func, "push offset",
                     "%s: root state %p parameter %u: push offset %u plus "
                     "count %u exceeds %u dwords, this call is ignored",
                     entry, (void *)state, index, at, count,
                     D3D12_RSIG_MAX_DWORDS);
      return false;
   }
   memcpy(&state->push[at], src, (size_t)count * sizeof(uint32_t));
   state->dirty |= D3D12_ROOT_DIRTY_PUSH;
   return true;
}

static void
d3d12_cmd_root_store_address(const char *func, const char *entry,
                             struct d3d12_root_state *state, UINT index,
                             const struct d3d12_rsig_parameter *param,
                             D3D12DDI_GPU_VIRTUAL_ADDRESS address)
{
   UINT at = param->push_constant_offset;

   if (param->dwords < 2 || at > D3D12_RSIG_MAX_DWORDS - 2) {
      d3d12_log_once(func, "push offset",
                     "%s: root state %p parameter %u: push offset %u dwords %u "
                     "cannot hold a 64-bit address, this call is ignored",
                     entry, (void *)state, index, at, param->dwords);
      return;
   }
   state->push[at] = (uint32_t)address;
   state->push[at + 1] = (uint32_t)(address >> 32);
   state->dirty |= D3D12_ROOT_DIRTY_PUSH;
}

struct d3d12_cmd_root_pick {
   struct d3d12_descriptor_heap *heap;
   struct d3d12_descriptor_heap *first;
   UINT index;
   unsigned count;
};

static void
d3d12_cmd_root_pick_add(struct d3d12_cmd_root_pick *pick,
                        struct d3d12_descriptor_heap *heap, UINT index)
{
   if (pick->count == 0)
      pick->first = heap;
   pick->heap = heap;
   pick->index = index;
   pick->count++;
}

static void
d3d12_cmd_root_note_duplicate(struct d3d12_root_heaps *heaps, const char *type_name,
                              const struct d3d12_cmd_root_pick *pick)
{
   if (pick->count < 2)
      return;
   /* 不是拒绝：这次调用仍然生效，同一类里留下后一个。同一类型只在第一次写出
    * 整行，行里有被留下的堆与更早的那一个；之后只计数。type_name 是字符串常量，
    * CBV/SRV/UAV 与采样器各记各的第一次。 */
   d3d12_log_once(__func__, type_name,
                  "pfnSetDescriptorHeaps: root heaps %p type %s count %u, index %u "
                  "heap %p is kept, earlier heap %p is not used",
                  (void *)heaps, type_name, pick->count, pick->index,
                  (void *)pick->heap, (void *)pick->first);
}

void
d3d12_cmd_set_descriptor_heaps(struct d3d12_root_heaps *heaps,
                               struct d3d12_root_state *state,
                               UINT NumDescriptorHeaps,
                               D3D12DDI_HDESCRIPTORHEAP *pDescriptorHeaps)
{
   struct d3d12_cmd_root_pick cbv;
   struct d3d12_cmd_root_pick samp;
   struct d3d12_descriptor_heap *next_cbv;
   struct d3d12_descriptor_heap *next_samp;
   UINT i;

   if (!d3d12_cmd_root_ready(__func__, "pfnSetDescriptorHeaps", heaps, state))
      return;
   /* 个数为 0 时不读堆列表，两块堆与代数都保持原样。 */
   if (NumDescriptorHeaps == 0)
      return;
   if (pDescriptorHeaps == NULL) {
      d3d12_log_once(__func__, "null heap list",
                     "pfnSetDescriptorHeaps: root heaps %p root state %p: "
                     "NumDescriptorHeaps %u but pDescriptorHeaps is NULL, "
                     "this call is ignored",
                     (void *)heaps, (void *)state, NumDescriptorHeaps);
      return;
   }

   memset(&cbv, 0, sizeof(cbv));
   memset(&samp, 0, sizeof(samp));
   for (i = 0; i < NumDescriptorHeaps; i++) {
      struct d3d12_descriptor_heap *heap =
         (struct d3d12_descriptor_heap *)pDescriptorHeaps[i].pDrvPrivate;
      D3D12DDI_DESCRIPTOR_HEAP_TYPE type;

      if (!d3d12_descriptor_heap_is_created(heap)) {
         d3d12_log_once(__func__, "heap not created",
                        "pfnSetDescriptorHeaps: root heaps %p root state %p "
                        "index %u: descriptor heap %p has not been created, "
                        "this call is ignored",
                        (void *)heaps, (void *)state, i, (void *)heap);
         return;
      }
      type = d3d12_descriptor_heap_type(heap);
      if (type != D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV &&
          type != D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER) {
         d3d12_log_once(__func__, "heap type",
                        "pfnSetDescriptorHeaps: root heaps %p root state %p "
                        "index %u: descriptor heap %p type %s (%u) is not "
                        "CBV_SRV_UAV or SAMPLER, this call is ignored",
                        (void *)heaps, (void *)state, i, (void *)heap,
                        d3d12_descriptor_heap_type_name((unsigned)type),
                        (unsigned)type);
         return;
      }
      if (!d3d12_descriptor_heap_shader_visible(heap)) {
         d3d12_log_once(__func__, "heap not shader visible",
                        "pfnSetDescriptorHeaps: root heaps %p root state %p "
                        "index %u: descriptor heap %p is not shader visible, "
                        "this call is ignored",
                        (void *)heaps, (void *)state, i, (void *)heap);
         return;
      }
      if (type == D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV)
         d3d12_cmd_root_pick_add(&cbv, heap, i);
      else
         d3d12_cmd_root_pick_add(&samp, heap, i);
   }

   d3d12_cmd_root_note_duplicate(heaps, "CBV_SRV_UAV", &cbv);
   d3d12_cmd_root_note_duplicate(heaps, "SAMPLER", &samp);
   next_cbv = cbv.count != 0 ? cbv.heap : heaps->cbv_srv_uav;
   next_samp = samp.count != 0 ? samp.heap : heaps->sampler;
   if (next_cbv == heaps->cbv_srv_uav && next_samp == heaps->sampler)
      return;
   heaps->cbv_srv_uav = next_cbv;
   heaps->sampler = next_samp;
   if (heaps->generation != UINT64_MAX)
      heaps->generation++;
}

/* 带入口名的通用设置函数。"只写第一次"的计数以 DDI 入口名为调用点：计算与
 * 图形的入口各行其名，同一个原因在两个入口各写第一次。行首与计数键都是
 * entry。 */
void
d3d12_cmd_set_root_signature(struct d3d12_root_heaps *heaps,
                             struct d3d12_root_state *state, const char *entry,
                             D3D12DDI_HROOTSIGNATURE hRootSignature)
{
   const struct d3d12_root_signature *next =
      (const struct d3d12_root_signature *)hRootSignature.pDrvPrivate;

   if (!d3d12_cmd_root_ready(entry, entry, heaps, state))
      return;
   /* 空句柄的 pDrvPrivate 为空，表示取消当前根签名。与当前是同一个对象时
    * 推常量与脏标记都保持原样。 */
   if (next == state->signature)
      return;
   d3d12_cmd_root_clear_values(state);
   state->signature = next;
}

void
d3d12_cmd_set_root_descriptor_table(struct d3d12_root_heaps *heaps,
                                    struct d3d12_root_state *state,
                                    const char *entry, UINT RootParameterIndex,
                                    D3D12DDI_GPU_DESCRIPTOR_HANDLE BaseDescriptor)
{
   const struct d3d12_rsig_parameter *param;

   if (!d3d12_cmd_root_ready(entry, entry, heaps, state))
      return;
   if (!d3d12_cmd_root_param(entry, entry, state, RootParameterIndex,
                             &param))
      return;
   if (!d3d12_cmd_root_expect(entry, entry, state, RootParameterIndex,
                              param,
                              D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                              "DESCRIPTOR_TABLE"))
      return;
   if (RootParameterIndex >= D3D12_RSIG_MAX_PARAMETERS) {
      d3d12_log_once(entry, "parameter index",
                     "%s: root state %p parameter %u: RootParameterIndex %u "
                     "exceeds %u, this call is ignored",
                     entry, (void *)state, RootParameterIndex,
                     RootParameterIndex, D3D12_RSIG_MAX_PARAMETERS);
      return;
   }
   state->table_handle[RootParameterIndex] = BaseDescriptor.ptr;
   state->dirty |= D3D12_ROOT_DIRTY_TABLES;
}

void
d3d12_cmd_set_root_32bit_constant(struct d3d12_root_heaps *heaps,
                                  struct d3d12_root_state *state,
                                  const char *entry, UINT RootParameterIndex,
                                  UINT SrcData, UINT DestOffsetIn32BitValues)
{
   const struct d3d12_rsig_parameter *param;

   if (!d3d12_cmd_root_ready(entry, entry, heaps, state))
      return;
   if (!d3d12_cmd_root_param(entry, entry, state, RootParameterIndex,
                             &param))
      return;
   if (!d3d12_cmd_root_expect(entry, entry, state, RootParameterIndex,
                              param,
                              D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
                              "32BIT_CONSTANTS"))
      return;
   d3d12_cmd_root_store_constants(entry, entry, state, RootParameterIndex,
                                  param, 1, &SrcData,
                                  DestOffsetIn32BitValues);
}

void
d3d12_cmd_set_root_32bit_constants(struct d3d12_root_heaps *heaps,
                                   struct d3d12_root_state *state,
                                   const char *entry, UINT RootParameterIndex,
                                   UINT Num32BitValuesToSet, const void *pSrcData,
                                   UINT DestOffsetIn32BitValues)
{
   const struct d3d12_rsig_parameter *param;

   if (!d3d12_cmd_root_ready(entry, entry, heaps, state))
      return;
   if (!d3d12_cmd_root_param(entry, entry, state, RootParameterIndex,
                             &param))
      return;
   if (!d3d12_cmd_root_expect(entry, entry, state, RootParameterIndex,
                              param,
                              D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
                              "32BIT_CONSTANTS"))
      return;
   d3d12_cmd_root_store_constants(entry, entry, state, RootParameterIndex,
                                  param, Num32BitValuesToSet, pSrcData,
                                  DestOffsetIn32BitValues);
}

static void
d3d12_cmd_root_set_view(const char *func, const char *entry,
                        struct d3d12_root_heaps *heaps,
                        struct d3d12_root_state *state, UINT RootParameterIndex,
                        D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation,
                        D3D12DDI_ROOT_PARAMETER_TYPE expect,
                        const char *expect_name)
{
   const struct d3d12_rsig_parameter *param;

   if (!d3d12_cmd_root_ready(func, entry, heaps, state))
      return;
   if (!d3d12_cmd_root_param(func, entry, state, RootParameterIndex, &param))
      return;
   if (!d3d12_cmd_root_expect(func, entry, state, RootParameterIndex, param,
                              expect, expect_name))
      return;
   d3d12_cmd_root_store_address(func, entry, state, RootParameterIndex, param,
                                BufferLocation);
}

void
d3d12_cmd_set_root_constant_buffer_view(struct d3d12_root_heaps *heaps,
                                        struct d3d12_root_state *state,
                                        const char *entry,
                                        UINT RootParameterIndex,
                                        D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation)
{
   d3d12_cmd_root_set_view(entry, entry, heaps, state, RootParameterIndex,
                           BufferLocation, D3D12DDI_ROOT_PARAMETER_TYPE_CBV,
                           "CBV");
}

void
d3d12_cmd_set_root_shader_resource_view(struct d3d12_root_heaps *heaps,
                                        struct d3d12_root_state *state,
                                        const char *entry,
                                        UINT RootParameterIndex,
                                        D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation)
{
   d3d12_cmd_root_set_view(entry, entry, heaps, state, RootParameterIndex,
                           BufferLocation, D3D12DDI_ROOT_PARAMETER_TYPE_SRV,
                           "SRV");
}

void
d3d12_cmd_set_root_unordered_access_view(struct d3d12_root_heaps *heaps,
                                         struct d3d12_root_state *state,
                                         const char *entry,
                                         UINT RootParameterIndex,
                                         D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation)
{
   d3d12_cmd_root_set_view(entry, entry, heaps, state, RootParameterIndex,
                           BufferLocation, D3D12DDI_ROOT_PARAMETER_TYPE_UAV,
                           "UAV");
}

void
d3d12_cmd_set_compute_root_signature(struct d3d12_root_heaps *heaps,
                                     struct d3d12_root_state *state,
                                     D3D12DDI_HROOTSIGNATURE hRootSignature)
{
   d3d12_cmd_set_root_signature(heaps, state, "pfnSetComputeRootSignature",
                                hRootSignature);
}

void
d3d12_cmd_set_compute_root_descriptor_table(
   struct d3d12_root_heaps *heaps, struct d3d12_root_state *state,
   UINT RootParameterIndex, D3D12DDI_GPU_DESCRIPTOR_HANDLE BaseDescriptor)
{
   d3d12_cmd_set_root_descriptor_table(heaps, state,
                                       "pfnSetComputeRootDescriptorTable",
                                       RootParameterIndex, BaseDescriptor);
}

void
d3d12_cmd_set_compute_root_32bit_constant(struct d3d12_root_heaps *heaps,
                                          struct d3d12_root_state *state,
                                          UINT RootParameterIndex,
                                          UINT SrcData,
                                          UINT DestOffsetIn32BitValues)
{
   d3d12_cmd_set_root_32bit_constant(heaps, state,
                                     "pfnSetComputeRoot32BitConstant",
                                     RootParameterIndex, SrcData,
                                     DestOffsetIn32BitValues);
}

void
d3d12_cmd_set_compute_root_32bit_constants(struct d3d12_root_heaps *heaps,
                                           struct d3d12_root_state *state,
                                           UINT RootParameterIndex,
                                           UINT Num32BitValuesToSet,
                                           const void *pSrcData,
                                           UINT DestOffsetIn32BitValues)
{
   d3d12_cmd_set_root_32bit_constants(heaps, state,
                                      "pfnSetComputeRoot32BitConstants",
                                      RootParameterIndex, Num32BitValuesToSet,
                                      pSrcData, DestOffsetIn32BitValues);
}

void
d3d12_cmd_set_compute_root_constant_buffer_view(
   struct d3d12_root_heaps *heaps, struct d3d12_root_state *state,
   UINT RootParameterIndex, D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation)
{
   d3d12_cmd_set_root_constant_buffer_view(
      heaps, state, "pfnSetComputeRootConstantBufferView", RootParameterIndex,
      BufferLocation);
}

void
d3d12_cmd_set_compute_root_shader_resource_view(
   struct d3d12_root_heaps *heaps, struct d3d12_root_state *state,
   UINT RootParameterIndex, D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation)
{
   d3d12_cmd_set_root_shader_resource_view(
      heaps, state, "pfnSetComputeRootShaderResourceView", RootParameterIndex,
      BufferLocation);
}

void
d3d12_cmd_set_compute_root_unordered_access_view(
   struct d3d12_root_heaps *heaps, struct d3d12_root_state *state,
   UINT RootParameterIndex, D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation)
{
   d3d12_cmd_set_root_unordered_access_view(
      heaps, state, "pfnSetComputeRootUnorderedAccessView", RootParameterIndex,
      BufferLocation);
}

void
d3d12_cmd_clear_root_arguments(struct d3d12_root_heaps *heaps,
                               struct d3d12_root_state *state)
{
   if (!d3d12_cmd_root_ready(__func__, "pfnClearRootArguments", heaps, state))
      return;
   /* 根签名与两块堆不动。示例里这个入口是空函数；这里清掉已设的值并标脏，
    * 下一次上传会把清零后的推常量交出去。 */
   d3d12_cmd_root_clear_values(state);
}

void
d3d12_cmd_root_reset(struct d3d12_root_heaps *heaps,
                     struct d3d12_root_state *state)
{
   if (!d3d12_cmd_root_ready(__func__, "d3d12_cmd_root_reset", heaps, state))
      return;
   memset(heaps, 0, sizeof(*heaps));
   memset(state, 0, sizeof(*state));
}

void
d3d12_cmd_root_invalidate(struct d3d12_root_heaps *heaps,
                          struct d3d12_root_state *state)
{
   if (!d3d12_cmd_root_ready(__func__, "d3d12_cmd_root_invalidate", heaps,
                             state))
      return;
   state->dirty |= D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES;
   state->uploaded_generation = D3D12_ROOT_GENERATION_INVALID;
   state->rt_uploaded_generation = D3D12_ROOT_GENERATION_INVALID;
   /* 推常量区是两个绑定点与内部计算着色器共用的：作废之后哪个绑定点的已推送
    * 字都不能再信，归属写成 NONE，两个绑定点的下一次上传都重新推送。描述符
    * 集按阶段分别绑进 PanVK 各自的描述符状态，内部计算着色器不换图形一侧的
    * 绑定，堆代数保持原样即可。 */
   heaps->push_owner = D3D12_ROOT_PUSH_OWNER_NONE;
}

/* VkShaderStageFlags 的三个阶段组。本文件不包含 Vulkan 头。 */
#define D3D12_ROOT_STAGE_COMPUTE 0x00000020u
#define D3D12_ROOT_STAGE_ALL_GRAPHICS 0x0000001Fu
/* 全部图形阶段加放大与网格两段：网格管线的描述符集与推常量要对这两段可见。 */
#define D3D12_ROOT_STAGE_GRAPHICS_MESH 0x000000DFu
/* 六个光追阶段的阶段位之或（光线生成 0x100、任意命中 0x200、最近命中 0x400、
 * 未命中 0x800、相交 0x1000、可调用 0x2000）：集合与推常量要对六个光追阶段都
 * 可见，PanVK 一侧按这一个取值写进光追绑定点的一组。 */
#define D3D12_ROOT_STAGE_RAYTRACING 0x00003F00u

/* 没有这类堆、句柄不在堆内、不是 64 的整数倍，三种情况共用这一条原因。偏移
 * 写成 0 后上传继续：着色器不用这张表时，其余根参数仍然有效。func 是上传
 * 入口的名字，写进行首与计数键。 */
static uint32_t
d3d12_root_table_offset(struct d3d12_device *dev, const char *func,
                        struct d3d12_root_state *state,
                        UINT index, struct d3d12_descriptor_heap *heap,
                        uint64_t handle, const char *heap_type)
{
   D3D12DDI_GPU_DESCRIPTOR_HANDLE gpu;
   uint64_t gpu_start = 0;
   uint32_t count = 0;
   uint32_t at = 0;

   gpu.ptr = handle;
   if (heap != NULL && d3d12_descriptor_heap_gpu_index(heap, gpu, &at))
      return at;

   if (heap != NULL) {
      D3D12DDI_HDEVICE hDevice;
      D3D12DDI_HDESCRIPTORHEAP hHeap;
      D3D12DDI_GPU_DESCRIPTOR_HANDLE start;

      memset(&hDevice, 0, sizeof(hDevice));
      memset(&hHeap, 0, sizeof(hHeap));
      hDevice.pDrvPrivate = dev;
      hHeap.pDrvPrivate = heap;
      start = d3d12_descriptor_heap_gpu_start(hDevice, hHeap);
      gpu_start = start.ptr;
      count = d3d12_descriptor_heap_count(heap);
   }
   d3d12_log_once(func, "bad table handle",
                  "%s: root state %p parameter %u: "
                  "%s table handle 0x%llx heap %p gpu start 0x%llx "
                  "descriptors %u, offset written as 0, upload continues",
                  func, (void *)state, index, heap_type,
                  (unsigned long long)handle, (void *)heap,
                  (unsigned long long)gpu_start, count);
   return 0;
}

/* 四套集合：第 0、1、2 套来自两块堆，第 3 套是根签名的静态采样器集合（根签
 * 名没有静态采样器时为空）。 */
static void
d3d12_root_apply_sets(const struct d3d12_root_heaps *heaps,
                      const struct d3d12_root_signature *signature,
                      void *sets[4])
{
   void *from_cbv[3];
   void *from_samp[3];

   sets[0] = NULL;
   sets[1] = NULL;
   sets[2] = NULL;
   sets[3] = d3d12_root_signature_static_sampler_set(signature);
   if (heaps->cbv_srv_uav != NULL) {
      d3d12_descriptor_heap_sets(heaps->cbv_srv_uav, from_cbv);
      sets[0] = from_cbv[0];
      sets[2] = from_cbv[2];
   }
   if (heaps->sampler != NULL) {
      d3d12_descriptor_heap_sets(heaps->sampler, from_samp);
      sets[1] = from_samp[1];
   }
}

/* 各组上传共用的实现。stage 是 VkShaderStageFlags 的阶段位，owner 是本绑定点在
 * push_owner 里的取值，static_sampler_set 非空时用它代替第 3 套，func 是上传入口
 * 的名字（行首与计数键）。 */
static HRESULT
d3d12_root_apply(struct d3d12_device *dev, struct d3d12_root_heaps *heaps,
                 struct d3d12_root_state *state, void *cmdbuf, uint32_t stage,
                 enum d3d12_root_push_owner owner, void *static_sampler_set,
                 const char *func)
{
   struct d3d12_root_signature_layout layout;
   uint32_t upload[D3D12_RSIG_MAX_DWORDS];
   void *sets[4];
   uint64_t *uploaded_generation;
   void **bound_static_set;
   UINT i;
   int tables_changed = 0;
   int need_bind;
   int need_push;
   HRESULT hr;

   if (dev == NULL || heaps == NULL || state == NULL) {
      d3d12_log_once(func, "null state",
                     "%s: device %p root heaps %p root "
                     "state %p, a required pointer is NULL, return "
                     "E_INVALIDARG (0x80070057)",
                     func, (void *)dev, (void *)heaps, (void *)state);
      return E_INVALIDARG;
   }
   if (state->signature == NULL) {
      d3d12_log_once(func, "no root signature",
                     "%s: root state %p: root signature "
                     "is NULL, return E_INVALIDARG (0x80070057)",
                     func, (void *)state);
      return E_INVALIDARG;
   }

   memset(&layout, 0, sizeof(layout));
   d3d12_root_signature_get_layout(state->signature, &layout);
   if (layout.push_constant_dwords > D3D12_RSIG_MAX_DWORDS) {
      d3d12_log_once(func, "push dwords",
                     "%s: root state %p: "
                     "push_constant_dwords %u exceeds %u, return "
                     "E_INVALIDARG (0x80070057)",
                     func, (void *)state, layout.push_constant_dwords,
                     D3D12_RSIG_MAX_DWORDS);
      return E_INVALIDARG;
   }

   /* 根签名带直接索引标志时对应的堆必须先设置：应用在设根签名之前调用
    * SetDescriptorHeaps。规范没有规定缺堆时驱动返回错误，空套由 PanVK 的资源表
    * 检查让命令缓冲出错；这里只写一行原因，上传继续。 */
   {
      const unsigned indexed =
         d3d12_root_signature_heap_indexing(state->signature);

      if ((indexed & D3D12_RSIG_HEAP_INDEXED_VIEWS) != 0 &&
          heaps->cbv_srv_uav == NULL)
         d3d12_log_once(func, "heap indexed views without heap",
                        "root upload: root state %p root signature %p "
                        "Flags=0x%08x has "
                        "CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED but no CBV/SRV/UAV "
                        "heap is set; the shader reads of "
                        "ResourceDescriptorHeap are undefined",
                        (void *)state, (void *)state->signature,
                        (unsigned)layout.flags);
      if ((indexed & D3D12_RSIG_HEAP_INDEXED_SAMPLERS) != 0 &&
          heaps->sampler == NULL)
         d3d12_log_once(func, "heap indexed samplers without heap",
                        "root upload: root state %p root signature %p "
                        "Flags=0x%08x has SAMPLER_HEAP_DIRECTLY_INDEXED but "
                        "no sampler heap is set; the shader reads of "
                        "SamplerDescriptorHeap are undefined",
                        (void *)state, (void *)state->signature,
                        (unsigned)layout.flags);
   }

   memcpy(upload, state->push, sizeof(upload));
   for (i = 0; i < layout.num_parameters && i < D3D12_RSIG_MAX_PARAMETERS; i++) {
      const struct d3d12_rsig_parameter *param;
      const struct d3d12_rsig_range *range;
      struct d3d12_descriptor_heap *heap;
      const char *heap_type;
      uint32_t offset;
      UINT slot;

      param = d3d12_root_signature_parameter(state->signature, i);
      if (param == NULL ||
          param->type != D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE)
         continue;
      slot = param->push_constant_offset;
      if (slot >= D3D12_RSIG_MAX_DWORDS)
         continue;
      range = d3d12_root_signature_parameter_range(state->signature, i, 0);
      if (range != NULL &&
          range->type == D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER) {
         heap = heaps->sampler;
         heap_type = "SAMPLER";
      } else {
         heap = heaps->cbv_srv_uav;
         heap_type = "CBV_SRV_UAV";
      }
      offset = d3d12_root_table_offset(dev, func, state, i, heap,
                                       state->table_handle[i], heap_type);
      if (upload[slot] == offset)
         continue;
      upload[slot] = offset;
      if (slot < layout.push_constant_dwords)
         tables_changed = 1;
   }

   d3d12_root_apply_sets(heaps, state->signature, sets);
   /* 第 3 套由调用方指定时用它：光追派发按状态对象算出的合并静态采样器集合交
    * 下来，其余绑定点取当前根签名的集合。光追与计算共用这份状态，但 PanVK 里
    * state.rt 与 state.compute 的描述符集各自独立，各记各的已上传代数与第 3 套。 */
   if (static_sampler_set != NULL)
      sets[3] = static_sampler_set;
   if (owner == D3D12_ROOT_PUSH_OWNER_RAYTRACING) {
      uploaded_generation = &state->rt_uploaded_generation;
      bound_static_set = &state->rt_bound_static_set;
   } else {
      uploaded_generation = &state->uploaded_generation;
      bound_static_set = &state->bound_static_set;
   }
   need_bind = heaps->generation != *uploaded_generation ||
               sets[3] != *bound_static_set;
   need_push = layout.push_constant_dwords > 0 &&
               ((state->dirty & D3D12_ROOT_DIRTY_PUSH) != 0 || tables_changed ||
                heaps->push_owner != owner);
   if ((need_bind || need_push) &&
       (dev->backend == NULL ||
        (need_bind && dev->backend->cmd->cmd_bind_heap_sets == NULL) ||
        (need_push && dev->backend->cmd->cmd_push_root == NULL))) {
      d3d12_log_once(func, "no backend",
                     "%s: device %p backend %p cannot "
                     "bind descriptor sets or push constants, return E_FAIL "
                     "(0x80004005)",
                     func, (void *)dev, dev->backend);
      return E_FAIL;
   }

   if (need_bind) {
      hr = dev->backend->cmd->cmd_bind_heap_sets(dev, cmdbuf, stage, sets);
      if (FAILED(hr))
         return hr;
   }
   if (need_push) {
      hr = dev->backend->cmd->cmd_push_root(dev, cmdbuf, stage,
                                       upload, layout.push_constant_dwords);
      if (FAILED(hr))
         return hr;
      memcpy(state->push, upload,
             (size_t)layout.push_constant_dwords * sizeof(uint32_t));
      heaps->push_owner = owner;
   }

   state->dirty = 0;
   *uploaded_generation = heaps->generation;
   *bound_static_set = sets[3];
   return S_OK;
}

HRESULT
d3d12_root_apply_compute(struct d3d12_device *dev, struct d3d12_root_heaps *heaps,
                         struct d3d12_root_state *state, void *cmdbuf)
{
   return d3d12_root_apply(dev, heaps, state, cmdbuf, D3D12_ROOT_STAGE_COMPUTE,
                           D3D12_ROOT_PUSH_OWNER_COMPUTE, NULL, __func__);
}

HRESULT
d3d12_root_apply_graphics(struct d3d12_device *dev,
                          struct d3d12_root_heaps *heaps,
                          struct d3d12_root_state *state, void *cmdbuf)
{
   return d3d12_root_apply(dev, heaps, state, cmdbuf,
                           D3D12_ROOT_STAGE_ALL_GRAPHICS,
                           D3D12_ROOT_PUSH_OWNER_GRAPHICS, NULL, __func__);
}

HRESULT
d3d12_root_apply_graphics_mesh(struct d3d12_device *dev,
                               struct d3d12_root_heaps *heaps,
                               struct d3d12_root_state *state, void *cmdbuf)
{
   return d3d12_root_apply(dev, heaps, state, cmdbuf,
                           D3D12_ROOT_STAGE_GRAPHICS_MESH,
                           D3D12_ROOT_PUSH_OWNER_GRAPHICS, NULL, __func__);
}

HRESULT
d3d12_root_apply_raytracing(struct d3d12_device *dev,
                            struct d3d12_root_heaps *heaps,
                            struct d3d12_root_state *state,
                            void *static_sampler_set, void *cmdbuf)
{
   return d3d12_root_apply(dev, heaps, state, cmdbuf,
                           D3D12_ROOT_STAGE_RAYTRACING,
                           D3D12_ROOT_PUSH_OWNER_RAYTRACING, static_sampler_set,
                           __func__);
}
