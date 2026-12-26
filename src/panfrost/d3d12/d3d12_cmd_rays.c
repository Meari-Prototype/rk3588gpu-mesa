/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT
 */

/*
 * 光线追踪两个命令列表表项的实现（模块文档
 * rk3588gpu-win/docs/d3d12/advanced/raytracing/）。
 *
 * pfnSetPipelineState1（下标 63）只改列表的状态：把状态对象存为"当前管线状态"，
 * 与计算、图形管线状态同一个槽位，后设者替换前者。是不是建成的光追管线状态当场
 * 用 d3d12_rt_state_object.h 的只读查询核对（对象头有建成标记），不在这里解析
 * 子对象。
 *
 * pfnDispatchRays（下标 64）按 d3d12_cmd_rays.h 写的次序核对与录制。绑定点是
 * Vulkan 的光追绑定点，D3D12 的光追用计算根签名，因此根参数取计算绑定点那一份
 * 状态，按六个光追阶段之或上传（d3d12_root_apply_raytracing）。重绑的记账在命令
 * 列表一方（d3d12_cmd_list.h 的两个访问器对）：绑管线与设栈大小各记一项，换命令
 * 缓冲时清空。设栈大小照 vkd3d-proton 的做法：绑了新管线之后必设一次，同一管线
 * 下值变了再设一次 [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:7544-7560]。
 *
 * 光线生成区的步长不交：一块表里只有一条记录，后端录制时取它的大小
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:21918-21923]。
 *
 * 光追的准备拆成两步供间接光追派发共用（pfnExecuteIndirect 的光线追踪派发一支）：
 * d3d12_cmd_rays_pipeline 核对当前管线状态并交出状态对象、后端管线、第 3 套与栈
 * 大小；d3d12_cmd_rays_prepare 上传根参数、绑管线、设栈大小。间接派发先做前一步
 * （谓词区间开在它之后），计数改写之后再做后一步——内部着色器绑过自己的管线、
 * 作废了根参数状态，改写之后必须重做这三步。
 *
 * 参数核对照规范（Raytracing.md 5026-5110）：四块表的起点对齐 64 字节、三块表的
 * 记录步长是 32 的倍数且在 0...4096 内、三维之积不超过 2^30；任一维为 0 时规范
 * 规定不发线程，因此不录也不写原因。核对不合格与没有设光追管线都写一行原因、不
 * 录，不进入出错态；后端缺失与失败按录制中的失败处理（进入出错态并经
 * pfnSetCommandListErrorCb 报一次）。
 *
 * 谓词：DispatchRays 不在可被谓词的操作里，因此不开谓词区间。编程指南的
 * Predication 一节列出 13 项可被谓词的操作（两类绘制、Dispatch、四种拷贝、
 * 解析、四种清除与 ExecuteIndirect），其中没有 DispatchRays
 * [参考: ext-src/ms-win32-direct3d12/desktop-src/direct3d12/predication.md:46-60]。
 * vkd3d-proton 同样没有它：DispatchRays 一处留了
 * "TODO: Is DispatchRays predicated?" 而没有开区间
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:21898-21904]。
 */

#include "d3d12_cmd_rays.h"

#include "d3d12_cmd_bundle.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_root.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_rt_backend.h"
#include "d3d12_rt_state_object.h"

#include <stdint.h>
#include <string.h>

/* 着色器表的起点对齐与记录对齐（Raytracing.md 5403-5425 的两个常量
 * D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT 与
 * D3D12_RAYTRACING_SHADER_RECORD_BYTE_ALIGNMENT）。 */
#define D3D12_CMD_RAYS_TABLE_ALIGNMENT 64u
#define D3D12_CMD_RAYS_RECORD_ALIGNMENT 32u

/* 记录步长的上限：规范规定在 [0, 4096] 字节内（Raytracing.md 5057-5075）。 */
#define D3D12_CMD_RAYS_MAX_STRIDE 4096u

/* 一次派发的线程数上限 2^30（Raytracing.md 5036-5043）。 */
#define D3D12_CMD_RAYS_MAX_RAYS 1073741824ull

/* 三维之积是否超过 2^30。三维都是 32 位无符号，先乘前两维（最多 (2^32-1)^2，装
 * 得进 64 位），再与上限比；第三维用除法判，避免乘积回绕。任一维为 0 时乘积为
 * 0，不超过上限（不发线程由调用方另行处理）。 */
static bool
rays_thread_count_ok(UINT width, UINT height, UINT depth)
{
   const uint64_t plane = (uint64_t)width * (uint64_t)height;

   if (plane > D3D12_CMD_RAYS_MAX_RAYS)
      return false;
   if (depth == 0 || plane == 0)
      return true;
   return plane <= D3D12_CMD_RAYS_MAX_RAYS / (uint64_t)depth;
}

/* 一块带步长的表的核对：起点对齐 64 字节，步长是 32 的倍数且不超过 4096。不合
 * 格时写一行原因（命令列表、字段与取值），同一原因只写第一次。table 是日志里的
 * 表名。 */
static bool
rays_region_check(const char *entry, struct d3d12_cmd_list *list,
                  const char *table,
                  const D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE_AND_STRIDE *region)
{
   if ((region->StartAddress % D3D12_CMD_RAYS_TABLE_ALIGNMENT) != 0) {
      d3d12_log_once(entry, "table start not aligned",
                     "%s: command list %p: %s table StartAddress 0x%llx "
                     "SizeInBytes %llu StrideInBytes %llu: the start is not "
                     "aligned to %u bytes, the ray dispatch is skipped",
                     entry, (void *)list, table,
                     (unsigned long long)region->StartAddress,
                     (unsigned long long)region->SizeInBytes,
                     (unsigned long long)region->StrideInBytes,
                     (unsigned)D3D12_CMD_RAYS_TABLE_ALIGNMENT);
      return false;
   }
   if ((region->StrideInBytes % D3D12_CMD_RAYS_RECORD_ALIGNMENT) != 0 ||
       region->StrideInBytes > D3D12_CMD_RAYS_MAX_STRIDE) {
      d3d12_log_once(entry, "record stride out of range",
                     "%s: command list %p: %s table StartAddress 0x%llx "
                     "SizeInBytes %llu StrideInBytes %llu: the stride must be "
                     "a multiple of %u and at most %u bytes, the ray dispatch "
                     "is skipped",
                     entry, (void *)list, table,
                     (unsigned long long)region->StartAddress,
                     (unsigned long long)region->SizeInBytes,
                     (unsigned long long)region->StrideInBytes,
                     (unsigned)D3D12_CMD_RAYS_RECORD_ALIGNMENT,
                     (unsigned)D3D12_CMD_RAYS_MAX_STRIDE);
      return false;
   }
   return true;
}

/* 规范核对：光线生成记录与三块表。光线生成区只要起点对齐（一块表里只有一条记
 * 录，没有步长）。 */
static bool
rays_args_check(const char *entry, struct d3d12_cmd_list *list,
                const D3D12DDIARG_DISPATCH_RAYS_0054 *desc)
{
   if ((desc->RayGenerationShaderRecord.StartAddress %
        D3D12_CMD_RAYS_TABLE_ALIGNMENT) != 0) {
      d3d12_log_once(entry, "table start not aligned",
                     "%s: command list %p: raygen record StartAddress 0x%llx "
                     "SizeInBytes %llu: the start is not aligned to %u bytes, "
                     "the ray dispatch is skipped",
                     entry, (void *)list,
                     (unsigned long long)desc->RayGenerationShaderRecord.StartAddress,
                     (unsigned long long)desc->RayGenerationShaderRecord.SizeInBytes,
                     (unsigned)D3D12_CMD_RAYS_TABLE_ALIGNMENT);
      return false;
   }
   if (!rays_region_check(entry, list, "miss", &desc->MissShaderTable))
      return false;
   if (!rays_region_check(entry, list, "hit group", &desc->HitGroupTable))
      return false;
   if (!rays_region_check(entry, list, "callable", &desc->CallableShaderTable))
      return false;
   if (!rays_thread_count_ok(desc->Width, desc->Height, desc->Depth)) {
      d3d12_log_once(entry, "too many rays",
                     "%s: command list %p: the thread grid %ux%ux%u exceeds "
                     "2^30 = %llu rays, the ray dispatch is skipped",
                     entry, (void *)list, (unsigned)desc->Width,
                     (unsigned)desc->Height, (unsigned)desc->Depth,
                     (unsigned long long)D3D12_CMD_RAYS_MAX_RAYS);
      return false;
   }
   return true;
}

/* 一次派发的描述换成后端的中立结构。光线生成区的步长留 0：后端录制时取它的大
 * 小（一块表里只有一条记录）。 */
static void
rays_fill_desc(const D3D12DDIARG_DISPATCH_RAYS_0054 *in,
               struct d3d12_rt_trace_rays *out)
{
   memset(out, 0, sizeof(*out));
   out->raygen.address = in->RayGenerationShaderRecord.StartAddress;
   out->raygen.size = in->RayGenerationShaderRecord.SizeInBytes;
   out->raygen.stride = 0;
   out->miss.address = in->MissShaderTable.StartAddress;
   out->miss.size = in->MissShaderTable.SizeInBytes;
   out->miss.stride = in->MissShaderTable.StrideInBytes;
   out->hit.address = in->HitGroupTable.StartAddress;
   out->hit.size = in->HitGroupTable.SizeInBytes;
   out->hit.stride = in->HitGroupTable.StrideInBytes;
   out->callable.address = in->CallableShaderTable.StartAddress;
   out->callable.size = in->CallableShaderTable.SizeInBytes;
   out->callable.stride = in->CallableShaderTable.StrideInBytes;
   out->width = in->Width;
   out->height = in->Height;
   out->depth = in->Depth;
}

void
d3d12_cmd_rays_set_pipeline_state(
   struct d3d12_cmd_list *list, D3D12DDI_HSTATEOBJECT_0054 hStateObject)
{
   static const char entry[] = "pfnSetPipelineState1";
   const struct d3d12_rt_state_object *so = hStateObject.pDrvPrivate;
   struct d3d12_rt_state_object_info info;

   /* 空句柄：写一行原因、忽略这一次调用（与 pfnSetPipelineState 清掉已存句柄的
    * 做法不同：规范没有规定设空句柄的含义，本驱动不改当前管线状态）。 */
   if (so == NULL) {
      d3d12_log_once(entry, "ray tracing pipeline state1 null",
                     "%s: command list %p: hStateObject is NULL, the pipeline "
                     "state is not changed (current %p)",
                     entry, (void *)list, d3d12_cmd_list_pipeline(list));
      return;
   }

   memset(&info, 0, sizeof(info));
   if (!d3d12_rt_state_object_get_info(so, &info) ||
       info.type != D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE) {
      d3d12_log_once(entry,
                     "ray tracing pipeline state1 not a ray tracing pipeline",
                     "%s: command list %p: state object %p is not a created "
                     "ray tracing pipeline state object (type %u), the "
                     "pipeline state is not changed (current %p)",
                     entry, (void *)list, (const void *)so, (unsigned)info.type,
                     d3d12_cmd_list_pipeline(list));
      return;
   }

   d3d12_cmd_list_set_raytracing_pipeline_state(list, so);
   d3d12_log_verbose("%s: command list %p: ray tracing pipeline state object "
                     "%p set (backend pipeline %p, exports %u, default stack "
                     "size %llu byte(s))",
                     entry, (void *)list, (const void *)so,
                     d3d12_rt_state_object_pipeline(so), info.export_count,
                     (unsigned long long)info.default_stack_size);
}

bool
d3d12_cmd_rays_pipeline(const char *entry, struct d3d12_cmd_list *list,
                        const void *signature, struct d3d12_cmd_rays_target *out)
{
   const struct d3d12_rt_state_object *so;
   struct d3d12_rt_state_object_info info;
   void *pipeline;

   if (entry == NULL || list == NULL || out == NULL)
      return false;

   memset(out, 0, sizeof(*out));

   /* 当前管线状态必须是建成的光追管线状态：没有设、或设的是计算与图形管线状态
    * 时写一行原因（当前管线状态的指针一并写出）、不录。签名非空时是间接执行的
    * 光追一支，原因里另写出签名的动作参数。 */
   so = d3d12_cmd_list_raytracing_pipeline(list);
   if (so == NULL) {
      d3d12_log_once(entry, "ray dispatch without a ray tracing pipeline",
                     "%s: command list %p: the current pipeline state %p is not a "
                     "ray tracing pipeline state object%s, the ray dispatch is "
                     "skipped",
                     entry, (void *)list, d3d12_cmd_list_pipeline(list),
                     signature != NULL
                        ? " (the command signature has a DISPATCH_RAYS argument)"
                        : "");
      return false;
   }
   memset(&info, 0, sizeof(info));
   if (!d3d12_rt_state_object_get_info(so, &info) ||
       info.type != D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE) {
      d3d12_log_once(entry, "ray dispatch with a destroyed pipeline",
                     "%s: command list %p: state object %p is not a created ray "
                     "tracing pipeline state object (type %u)%s, the ray dispatch "
                     "is skipped",
                     entry, (void *)list, (const void *)so, (unsigned)info.type,
                     signature != NULL
                        ? " (the command signature has a DISPATCH_RAYS argument)"
                        : "");
      return false;
   }
   pipeline = d3d12_rt_state_object_pipeline(so);
   if (pipeline == NULL) {
      d3d12_log_once(entry, "ray dispatch without a backend pipeline",
                     "%s: command list %p: state object %p has no backend "
                     "pipeline%s, the ray dispatch is skipped",
                     entry, (void *)list, (const void *)so,
                     signature != NULL
                        ? " (the command signature has a DISPATCH_RAYS argument)"
                        : "");
      return false;
   }

   out->state_object = so;
   out->pipeline = pipeline;
   out->static_sampler_set = d3d12_rt_state_object_static_sampler_set(so);
   /* 栈大小：状态对象里的当前值（本阶段取建成时按规范公式算出的缺省值，属性
    * 入口设在状态对象一侧）。取值超过 32 位时按规范的上界截断（规范规定运行时
    * 丢弃大于等于 0xffffffff 的设定值，驱动收不到，这里只是防回绕）。 */
   out->stack_size = info.default_stack_size > UINT32_MAX
                        ? UINT32_MAX
                        : (uint32_t)info.default_stack_size;
   return true;
}

bool
d3d12_cmd_rays_prepare(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                       struct d3d12_cmd_list *list, struct d3d12_device *dev,
                       void *cmdbuf,
                       const struct d3d12_cmd_rays_target *target)
{
   struct d3d12_root_heaps *heaps;
   struct d3d12_root_state *state;
   uint32_t stack_size;
   bool rebind;
   HRESULT hr;

   if (entry == NULL || list == NULL || dev == NULL || target == NULL ||
       target->state_object == NULL || target->pipeline == NULL)
      return false;

   /* 光追用计算根签名：没有设计算根签名时根参数无从上传，写一行原因、不录。 */
   heaps = d3d12_cmd_list_root_heaps_rw(list);
   state = d3d12_cmd_list_root_state_rw(list);
   if (heaps == NULL || state == NULL || state->signature == NULL) {
      d3d12_log_once(entry, "ray dispatch without a compute root signature",
                     "%s: command list %p: the compute root parameter state %p "
                     "or the shader visible heap state %p is not available or "
                     "has no root signature, the ray dispatch is skipped",
                     entry, (void *)list, (void *)state, (void *)heaps);
      return false;
   }

   /* 根参数上传：四套集合与推常量按六个光追阶段之或交上去。第 3 套取状态对象自己
    * 那一套（全局与各局部根签名的静态采样器合并，着色器按它取绑定）；对象没有局部
    * 静态采样器时交空，按当前计算根签名的那一套。失败报列表错误，不录派发。 */
   hr = d3d12_root_apply_raytracing(dev, heaps, state,
                                    target->static_sampler_set, cmdbuf);
   if (FAILED(hr)) {
      d3d12_log_once(entry, "ray root upload failed",
                     "%s: command list %p: d3d12_root_apply_raytracing "
                     "returned HRESULT 0x%08lx, the ray dispatch is not "
                     "recorded",
                     entry, (void *)list, (unsigned long)hr);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }

   /* 重绑：当前命令缓冲里绑着的不是这条光追管线时绑一次。 */
   rebind = d3d12_cmd_list_rt_bound(list) != target->pipeline;
   if (rebind) {
      if (dev->backend == NULL || dev->backend->rt->cmd_bind_rt_pipeline == NULL) {
         d3d12_log_once(entry, "no ray tracing pipeline bind backend",
                        "%s: command list %p: this build has no ray tracing "
                        "pipeline bind backend, the ray dispatch is not "
                        "recorded",
                        entry, (void *)list);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return false;
      }
      hr = dev->backend->rt->cmd_bind_rt_pipeline(dev, cmdbuf, target->pipeline);
      if (FAILED(hr)) {
         d3d12_log_once(entry, "ray tracing pipeline bind failed",
                        "%s: command list %p: backend cmd_bind_rt_pipeline "
                        "returned HRESULT 0x%08lx (state object %p, pipeline "
                        "%p), the ray dispatch is not recorded",
                        entry, (void *)list, (unsigned long)hr,
                        target->state_object, target->pipeline);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return false;
      }
      d3d12_cmd_list_rt_bound_set(list, target->pipeline);
   }

   /* 栈大小：绑了新管线之后必设一次，同一管线下状态对象里的值不同再设一次。 */
   stack_size = d3d12_cmd_list_rt_stack(list);
   if (rebind || stack_size != target->stack_size) {
      if (dev->backend == NULL || dev->backend->rt->cmd_set_rt_stack_size == NULL) {
         d3d12_log_once(entry, "no ray tracing stack size backend",
                        "%s: command list %p: this build has no ray tracing "
                        "stack size backend, the ray dispatch is not recorded",
                        entry, (void *)list);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return false;
      }
      hr = dev->backend->rt->cmd_set_rt_stack_size(dev, cmdbuf, target->stack_size);
      if (FAILED(hr)) {
         d3d12_log_once(entry, "ray tracing stack size failed",
                        "%s: command list %p: backend cmd_set_rt_stack_size "
                        "returned HRESULT 0x%08lx (stack size %u byte(s), "
                        "previous %u byte(s)), the ray dispatch is not "
                        "recorded",
                        entry, (void *)list, (unsigned long)hr,
                        (unsigned)target->stack_size, (unsigned)stack_size);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return false;
      }
      d3d12_cmd_list_rt_stack_set(list, target->stack_size);
   }

   return true;
}

void
d3d12_cmd_rays_dispatch(D3D12DDI_HCOMMANDLIST hCommandList,
                        struct d3d12_cmd_list *list, struct d3d12_device *dev,
                        void *cmdbuf,
                        const D3D12DDIARG_DISPATCH_RAYS_0054 *pDesc)
{
   static const char entry[] = "pfnDispatchRays";
   struct d3d12_cmd_rays_target target;
   struct d3d12_rt_trace_rays desc;
   HRESULT hr;

   if (pDesc == NULL) {
      d3d12_log_once(entry, "ray dispatch without a description",
                     "%s: command list %p: pDesc is NULL, the ray dispatch is "
                     "skipped",
                     entry, (void *)list);
      return;
   }

   if (!d3d12_cmd_rays_pipeline(entry, list, NULL, &target))
      return;

   if (!rays_args_check(entry, list, pDesc))
      return;

   /* 任一维为 0：规范规定不发线程，不录、不写原因。 */
   if (pDesc->Width == 0 || pDesc->Height == 0 || pDesc->Depth == 0) {
      d3d12_log_verbose("%s: command list %p: the thread grid %ux%ux%u "
                        "contains a zero, nothing recorded",
                        entry, (void *)list, (unsigned)pDesc->Width,
                        (unsigned)pDesc->Height, (unsigned)pDesc->Depth);
      return;
   }

   if (!d3d12_cmd_rays_prepare(hCommandList, entry, list, dev, cmdbuf, &target))
      return;

   /* 录一次 TraceRays：四块表与三维线程数原样交给后端。 */
   rays_fill_desc(pDesc, &desc);
   if (dev->backend == NULL || dev->backend->rt->cmd_trace_rays == NULL) {
      d3d12_log_once(entry, "no ray tracing dispatch backend",
                     "%s: command list %p: this build has no ray tracing "
                     "dispatch backend, the ray dispatch is not recorded",
                     entry, (void *)list);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }
   hr = dev->backend->rt->cmd_trace_rays(dev, cmdbuf, &desc);
   if (FAILED(hr)) {
      d3d12_log_once(entry, "trace rays failed",
                     "%s: command list %p: backend cmd_trace_rays returned "
                     "HRESULT 0x%08lx (grid %ux%ux%u, raygen 0x%llx size %llu, "
                     "miss 0x%llx size %llu, hit 0x%llx size %llu, callable "
                     "0x%llx size %llu), the ray dispatch is not recorded",
                     entry, (void *)list, (unsigned long)hr,
                     (unsigned)desc.width, (unsigned)desc.height,
                     (unsigned)desc.depth,
                     (unsigned long long)desc.raygen.address,
                     (unsigned long long)desc.raygen.size,
                     (unsigned long long)desc.miss.address,
                     (unsigned long long)desc.miss.size,
                     (unsigned long long)desc.hit.address,
                     (unsigned long long)desc.hit.size,
                     (unsigned long long)desc.callable.address,
                     (unsigned long long)desc.callable.size);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return;
   }
   d3d12_log_verbose("%s: command list %p: grid %ux%ux%u recorded: state "
                     "object %p, pipeline %p, stack size %u byte(s), raygen "
                     "0x%llx size %llu, miss stride %llu, hit stride %llu, "
                     "callable stride %llu",
                     entry, (void *)list, (unsigned)desc.width,
                     (unsigned)desc.height, (unsigned)desc.depth,
                     target.state_object, target.pipeline,
                     (unsigned)target.stack_size,
                     (unsigned long long)desc.raygen.address,
                     (unsigned long long)desc.raygen.size,
                     (unsigned long long)desc.miss.stride,
                     (unsigned long long)desc.hit.stride,
                     (unsigned long long)desc.callable.stride);
}

void APIENTRY
d3d12_cmd_list_set_pipeline_state1(D3D12DDI_HCOMMANDLIST hCommandList,
                                   D3D12DDI_HSTATEOBJECT_0054 hStateObject)
{
   static const char entry[] = "pfnSetPipelineState1";
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, entry);

   if (list == NULL)
      return;
   if (d3d12_cmd_bundle_record_set_pipeline_state1(list, hStateObject))
      return;
   d3d12_cmd_rays_set_pipeline_state(list, hStateObject);
}

void APIENTRY
d3d12_cmd_list_dispatch_rays(D3D12DDI_HCOMMANDLIST hCommandList,
                             const D3D12DDIARG_DISPATCH_RAYS_0054 *pDesc)
{
   static const char entry[] = "pfnDispatchRays";
   struct d3d12_device *dev;
   void *cmdbuf;
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_dispatch_target(hCommandList, entry, &dev, &cmdbuf);

   if (list == NULL)
      return;
   if (d3d12_cmd_bundle_record_dispatch_rays(list, pDesc))
      return;
   d3d12_cmd_rays_dispatch(hCommandList, list, dev, cmdbuf, pDesc);
}
