/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT
 */

/*
 * 加速结构命令列表表项的实现（模块文档
 * rk3588gpu-win/docs/d3d12/advanced/raytracing/）。
 *
 * pfnBuildRaytracingAccelerationStructure（命令列表表下标 60，_0054 版原型）把
 * 一次加速结构构建录进当前命令缓冲：保留 T3 的入参行（详细开关打开时每次一行，
 * 否则第一次一行），之后按 d3d12_rt_rules.h 核对构建输入与四个地址的对齐（目标
 * 与草稿 256、实例描述 16、AABB 数组 8；3×4 变换的 16 字节在核对输入之内），把
 * 目标、源（更新时）、草稿与内联构建后信息的目标地址经设备的地址查找表
 * （d3d12_va_map.h）换出"堆的缓冲 + 偏移"，调后端表 rt 子表（d3d12_rt_backend.h 光线
 * 追踪一节）的 cmd_rt_build 录制。顶点、索引、AABB 与实例数组的地址保持 GPU 地址
 * 原值交后端（后端表按同一约定取数）。核对或查找不通过时写一行原因（字段、
 * 原值与原因短语）、不录命令；后端失败经 d3d12_cmd_list_backend_failed 进入
 * 出错态。
 *
 * pfnEmitRaytracingAccelerationStructurePostbuildInfo（下标 61）把一次构建后
 * 信息的输出录进当前命令缓冲：保留 T3 的入参行与源地址的逐项行，按类型取目标
 * 字节数（d3d12_rt_postbuild_info_size），第 i 个源的目标地址是 Desc.DestBuffer
 * 加"i × 目标字节数"。目标这样连续排列的依据是 DXR 对这一项的规定：多个源的
 * 输出是一段连续排列的输出结构，各结构的类型由 InfoType 决定（"EmitRaytracing
 * AccelerationStructurePostbuildInfo" 一节，NumSourceAccelerationStructures 一
 * 项）。每个源地址与每个目标地址都经地址查找表核对，目标地址各自按 8 字节核对
 * （输出结构的自然对齐，同上 DestBuffer 一项）。解析与校验是先做完的一遍：全部
 * 源与全部目标都通过后才逐源调后端表的 cmd_rt_postbuild_info——后端按一次调用
 * 一个源的语义把这一项写在给定的目的地；任何一处不通过则一个源都不录。
 *
 * pfnCopyRaytracingAccelerationStructure（下标 62）把一次拷贝录进当前命令缓冲：
 * 保留 T3 的入参行，按 d3d12_rt_rules.h 的 d3d12_rt_copy_mode 换算模式，核对
 * 目标与源两个地址的 128 字节对齐（DXR 的 "CopyRaytracingAccelerationStructure"
 * 一节：与 Mode 无关；加速结构要 256、OMM 数组要 128，拷贝入口只给地址，录制时
 * 分不出源是哪一种，取较松的 128），把该查的一侧经地址查找表核对。克隆与压缩
 * 两侧都是加速结构或 OMM 数组；序列化的源是对象、目的地是普通内存地址；反序列化
 * 的源是普通内存地址、目的地是对象；工具可视化的源是对象、目的地是普通内存地址，
 * 另把目的地解析成"堆缓冲 + 偏移 + 余下字节数"交后端（解码大小只有对象头部知道，
 * 写不写得下由后端按它判）。内存一侧只核对地址落在建出的缓冲里，交后端的
 * 是原地址（序列化数据可以越过对象的 128/256 字节粒度）。
 *
 * 入参行的内容按 d3d12_cmd_rtas.h 写的次序：目标与源地址、构建输入的类型与
 * 标志、几何描述（最多前四份，其余写个数）、草稿地址与内联构建后信息的各项。
 * 几何描述按 DescsLayout 取数组或指针数组；指针数组里的空项写 NULL，不读它。
 * 几何个数与构建后信息个数取自运行时，最多读四份，避免入参异常时读越界。
 * OMM 三角形几何（0110 档的第三个几何类型，D12-ADV-RT 的 T89）的那一份另写它的
 * 链接：索引格式、索引缓冲的地址与步长、BaseLocation 与 OMM 数组的地址；指针为
 * 空时只写哪一个是 NULL，不读它。
 * 顶层与底层结构的入参行各是一种记录（内容不同），各写第一次。
 *
 * 拒绝与后端失败都不经 pfnSetErrorCb 报错给运行时：经 pfnSetErrorCb 报错会
 * 移除设备（d3d12_state_objects.c 文件头的说明），录制的失败记在命令缓冲上，
 * 提交时应用取得。
 *
 * 批量合并（RK_D3D12_RT_BATCH，d3d12_rt_batch.h，D12-ADV-RT 第五阶段的 T73）：
 * 旋钮为 1 时构建入口把上面整理好的这一份追加进命令列表持有的待建批，别的写
 * 命令缓冲的命令或 Close 把整批一次交给后端（后端只调一次
 * vkCmdBuildAccelerationStructuresKHR）；批满、类型变化与三段地址区间相交时先
 * 冲刷再追加。旋钮为 0（缺省，T77 之前）时照起点立即录、每份一次后端调用。
 * OMM 数组的构建（结构类型 2）不进待建批：遇到它先冲刷再立即录（OMM 数组的
 * 构建与加速结构的构建不是同一种命令，冲刷条件按类型写，见 rtas_build_omm）。
 */

#include "d3d12_cmd_rtas.h"

#include <stdio.h>
#include <stdlib.h>

#include "d3d12_cmd_list.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_rt_backend.h"
#include "d3d12_rt_batch.h"
#include "d3d12_rt_rules.h"
#include "d3d12_va_map.h"

/* 待建批（d3d12_rt_batch.h）：RK_D3D12_RT_BATCH 为 1 时构建不再是每份各调
 * 一次后端，而是攒进命令列表持有的这一份，下一次别的写命令缓冲的命令或
 * Close 一次交出（冲刷点与日志行见 d3d12_cmd_list_state.c 的
 * d3d12_cmd_list_rt_batch_flush）。三段地址区间是从地址起到所在堆末尾的字节
 * 数（前端只知道堆的大小，见头文件的说明），纯函数按 64 位饱和加法判相交。 */

struct d3d12_rt_batch *
d3d12_rt_batch_create(void)
{
   return calloc(1, sizeof(struct d3d12_rt_batch));
}

bool
d3d12_rt_batch_append(struct d3d12_rt_batch *batch, unsigned type,
                      const struct d3d12_rt_batch_range ranges[3],
                      const struct d3d12_rt_build_args *info)
{
   struct d3d12_rt_batch_entry *entry;
   uint32_t geometry_count;
   uint32_t postbuild_count;

   if (batch == NULL || ranges == NULL || info == NULL || info->desc == NULL ||
       batch->count >= D3D12_RT_BATCH_MAX)
      return false;

   entry = &batch->entries[batch->count];
   memset(entry, 0, sizeof(*entry));
   entry->type = (enum d3d12_rt_structure_type)type;
   memcpy(entry->ranges, ranges, sizeof(entry->ranges));

   /* 中立描述里的几何数组按份复制：前端在这次调用返回后就释放它。 */
   entry->desc = *info->desc;
   geometry_count = entry->desc.geometry_count;
   if (geometry_count > 0) {
      if (info->desc->geometries == NULL)
         return false;
      entry->geometries =
         malloc(sizeof(*entry->geometries) * (size_t)geometry_count);
      if (entry->geometries == NULL)
         return false;
      memcpy(entry->geometries, info->desc->geometries,
             sizeof(*entry->geometries) * (size_t)geometry_count);
      entry->desc.geometries = entry->geometries;
   } else {
      entry->desc.geometries = NULL;
   }

   /* 内联构建后信息同样按份复制。 */
   postbuild_count = info->postbuilds != NULL ? info->postbuild_count : 0;
   if (postbuild_count > 0) {
      entry->postbuilds =
         malloc(sizeof(*entry->postbuilds) * (size_t)postbuild_count);
      if (entry->postbuilds == NULL) {
         free(entry->geometries);
         entry->geometries = NULL;
         return false;
      }
      memcpy(entry->postbuilds, info->postbuilds,
             sizeof(*entry->postbuilds) * (size_t)postbuild_count);
   }

   entry->args = *info;
   entry->args.desc = &entry->desc;
   entry->args.postbuilds = entry->postbuilds;
   batch->count++;
   return true;
}

void
d3d12_rt_batch_clear(struct d3d12_rt_batch *batch)
{
   uint32_t i;

   if (batch == NULL)
      return;

   for (i = 0; i < batch->count; i++) {
      free(batch->entries[i].postbuilds);
      free(batch->entries[i].geometries);
      batch->entries[i].postbuilds = NULL;
      batch->entries[i].geometries = NULL;
   }
   batch->count = 0;
}

void
d3d12_rt_batch_destroy(struct d3d12_rt_batch **batch)
{
   if (*batch == NULL)
      return;

   d3d12_rt_batch_clear(*batch);
   free(*batch);
   *batch = NULL;
}

/* 入参行里最多写出的几何描述与构建后信息条数：其余只写个数。 */
#define D3D12_CMD_RTAS_MAX_ITEM 4u

/* 构建后信息目标的自然对齐：输出结构的最大成员是 UINT64，对齐 8 字节
 * （DXR 的 "EmitRaytracingAccelerationStructurePostbuildInfo Structures" 一节，
 * DestBuffer 一项）。 */
#define D3D12_CMD_RTAS_POSTBUILD_ALIGNMENT 8u

static const char *
rtas_structure_type_name(unsigned type)
{
   switch (type) {
   case D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL:
      return "TOP_LEVEL";
   case D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL:
      return "BOTTOM_LEVEL";
   default:
      return "unknown";
   }
}

static const char *
rtas_geometry_type_name(unsigned type)
{
   switch (type) {
   case D3D12DDI_RAYTRACING_GEOMETRY_TYPE_TRIANGLES:
      return "TRIANGLES";
   case D3D12DDI_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS:
      return "PROCEDURAL_PRIMITIVE_AABBS";
   case D3D12DDI_RAYTRACING_GEOMETRY_TYPE_OMM_TRIANGLES_0110:
      return "OMM_TRIANGLES";
   default:
      return "unknown";
   }
}

/* OMM 链接的索引格式名（0110 档，D12-ADV-RT 的 T89）：四种取值，表外写
 * unknown。 */
static const char *
rtas_omm_index_format_name(unsigned format)
{
   switch (format) {
   case DXGI_FORMAT_UNKNOWN:
      return "UNKNOWN";
   case DXGI_FORMAT_R8_UINT:
      return "R8_UINT";
   case DXGI_FORMAT_R16_UINT:
      return "R16_UINT";
   case DXGI_FORMAT_R32_UINT:
      return "R32_UINT";
   default:
      return "unknown";
   }
}

static const char *
rtas_elements_layout_name(unsigned layout)
{
   switch (layout) {
   case D3D12DDI_ELEMENTS_LAYOUT_ARRAY:
      return "ARRAY";
   case D3D12DDI_ELEMENTS_LAYOUT_ARRAY_OF_POINTERS:
      return "ARRAY_OF_POINTERS";
   default:
      return "unknown";
   }
}

static const char *
rtas_postbuild_type_name(unsigned type)
{
   switch (type) {
   case D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE:
      return "COMPACTED_SIZE";
   case D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_TOOLS_VISUALIZATION:
      return "TOOLS_VISUALIZATION";
   case D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_SERIALIZATION:
      return "SERIALIZATION";
   case D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_CURRENT_SIZE:
      return "CURRENT_SIZE";
   default:
      return "unknown";
   }
}

static const char *
rtas_copy_mode_name(unsigned mode)
{
   switch (mode) {
   case D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_CLONE:
      return "CLONE";
   case D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT:
      return "COMPACT";
   case D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_VISUALIZATION_DECODE_FOR_TOOLS:
      return "VISUALIZATION_DECODE_FOR_TOOLS";
   case D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_SERIALIZE:
      return "SERIALIZE";
   case D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_DESERIALIZE:
      return "DESERIALIZE";
   default:
      return "unknown";
   }
}

/* 一个 GPU 地址换出所在堆的缓冲与偏移（后端表光线追踪一节的位置约定）：地址
 * 落在登记的区间里时填 loc（buffer 是堆的后端缓冲句柄、offset 是地址在堆里的
 * 偏移、size 是堆的大小），回真；查不到写一行原因（字段与地址）、回假，调用方
 * 不录这一次调用。field 是日志行里的字段名。 */
static bool
rtas_resolve_location(struct d3d12_device *dev, const char *entry,
                      const char *field, uint64_t address,
                      struct d3d12_rt_build_loc *loc)
{
   void *buffer;
   uint64_t offset;
   uint64_t size;

   if (!d3d12_va_map_lookup(&dev->va_map, address, &buffer, &offset, &size)) {
      D3D12_LOG_ONCE("address not found",
                     "%s: %s address 0x%016llx is not inside any created "
                     "buffer, the call is not recorded",
                     entry, field, (unsigned long long)address);
      return false;
   }
   loc->buffer = buffer;
   loc->offset = offset;
   loc->size = size;
   return true;
}

/* 一份构建的三段地址区间：从地址起到所在堆末尾的字节数（前端只知道堆的总
 * 大小与偏移，见 d3d12_rt_batch.h 的说明）。非更新构建的源不给出，区间长度
 * 写作 0（纯函数按"这一段不存在"处理）。 */
static void
rtas_batch_ranges(const struct d3d12_rt_build_args *info, uint64_t dest_address,
                  uint64_t scratch_address, uint64_t src_address,
                  struct d3d12_rt_batch_range ranges[3])
{
   ranges[0].address = dest_address;
   ranges[0].size = info->dest.size > info->dest.offset
                       ? info->dest.size - info->dest.offset
                       : 0;
   ranges[1].address = scratch_address;
   ranges[1].size = info->scratch.size > info->scratch.offset
                       ? info->scratch.size - info->scratch.offset
                       : 0;
   ranges[2].address = src_address;
   ranges[2].size = info->src.buffer != NULL && info->src.size > info->src.offset
                       ? info->src.size - info->src.offset
                       : 0;
}

/* 旋钮为 1 时把这份整理好的构建追加进列表的待建批；批满、类型变化或区间相交
 * 时先冲刷再追加。返回 S_OK 表示已攒进批（还没有交给后端）；E_OUTOFMEMORY
 * 表示主机内存不足（原因已写，调用方按录制的失败处理）；其它失败是冲刷时后端
 * 失败，已经经 d3d12_cmd_list_backend_failed 报过，调用方不再报。 */
static HRESULT
rtas_batch_record(struct d3d12_cmd_list *list, const char *entry,
                  const struct d3d12_rt_build_args *info,
                  uint64_t dest_address, uint64_t scratch_address,
                  uint64_t src_address)
{
   struct d3d12_rt_batch_range ranges[3];
   struct d3d12_rt_batch *batch;
   enum d3d12_rt_batch_append why;
   HRESULT hr;

   rtas_batch_ranges(info, dest_address, scratch_address, src_address, ranges);

   batch = d3d12_cmd_list_rt_batch_rw(list);
   if (batch == NULL) {
      D3D12_LOG_ONCE("rt batch oom",
                     "%s: command list %p: the pending raytracing build batch "
                     "cannot be created (out of host memory), report "
                     "E_OUTOFMEMORY (0x8007000e)",
                     entry, (void *)list);
      return E_OUTOFMEMORY;
   }

   why = d3d12_rt_batch_can_append(batch, (unsigned)info->desc->type, ranges);
   if (why != D3D12_RT_BATCH_APPEND) {
      hr = d3d12_cmd_list_rt_batch_flush(list, entry,
                                         d3d12_rt_batch_reason_name(why));
      if (FAILED(hr))
         return hr;
   }

   if (!d3d12_rt_batch_append(batch, (unsigned)info->desc->type, ranges, info)) {
      D3D12_LOG_ONCE("rt batch append oom",
                     "%s: command list %p: the raytracing build cannot be "
                     "copied into the pending batch (out of host memory), "
                     "report E_OUTOFMEMORY (0x8007000e)",
                     entry, (void *)list);
      return E_OUTOFMEMORY;
   }

   return S_OK;
}

/* 一份几何描述的入参行：三角形的七个字段与 AABB 的三个字段各自一组，OMM 三角形
 * 一组另带四个链接字段（D12-ADV-RT 的 T89：索引格式、索引缓冲与步长、
 * BaseLocation 与 OMM 数组地址）。两个指针为空时只写哪一个是 NULL，不读它。 */
static void
rtas_log_geometry(const char *entry, void *list, UINT index,
                  const D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 *geom)
{
   char key[24];

   snprintf(key, sizeof(key), "geometry %u", (unsigned)index);
   if (geom->Type == D3D12DDI_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS) {
      d3d12_log_first(entry, key,
                      "%s: command list %p geometry[%u] Type=%u (%s) "
                      "Flags=0x%x AABBCount=%llu AABBs=0x%llx "
                      "StrideInBytes=%llu",
                      entry, list, (unsigned)index, (unsigned)geom->Type,
                      rtas_geometry_type_name((unsigned)geom->Type),
                      (unsigned)geom->Flags,
                      (unsigned long long)geom->AABBs.AABBCount,
                      (unsigned long long)geom->AABBs.AABBs.StartAddress,
                      (unsigned long long)geom->AABBs.AABBs.StrideInBytes);
      return;
   }
   if (geom->Type == D3D12DDI_RAYTRACING_GEOMETRY_TYPE_OMM_TRIANGLES_0110) {
      const D3D12DDI_RAYTRACING_GEOMETRY_TRIANGLES_DESC_0054 *tri =
         geom->OMMTriangles.pTriangles;
      const D3D12DDI_RAYTRACING_GEOMETRY_OMM_LINKAGE_DESC_0110 *omm =
         geom->OMMTriangles.pOmmLinkage;

      if (tri == NULL || omm == NULL) {
         d3d12_log_first(entry, key,
                         "%s: command list %p geometry[%u] Type=%u (%s) "
                         "Flags=0x%x pTriangles=%s pOmmLinkage=%s (a NULL "
                         "one is not read)",
                         entry, list, (unsigned)index, (unsigned)geom->Type,
                         rtas_geometry_type_name((unsigned)geom->Type),
                         (unsigned)geom->Flags,
                         tri == NULL ? "NULL" : "given",
                         omm == NULL ? "NULL" : "given");
         return;
      }
      d3d12_log_first(
         entry, key,
         "%s: command list %p geometry[%u] Type=%u (%s) Flags=0x%x "
         "VertexFormat=%u IndexFormat=%u IndexCount=%u VertexCount=%u "
         "IndexBuffer=0x%llx VertexBuffer=0x%llx StrideInBytes=%llu "
         "Transform=0x%llx OmmIndexFormat=%u (%s) OmmIndexBuffer=0x%llx "
         "OmmIndexStride=%llu OmmBaseLocation=%u OmmArray=0x%llx",
         entry, list, (unsigned)index, (unsigned)geom->Type,
         rtas_geometry_type_name((unsigned)geom->Type), (unsigned)geom->Flags,
         (unsigned)tri->VertexFormat, (unsigned)tri->IndexFormat,
         tri->IndexCount, tri->VertexCount,
         (unsigned long long)tri->IndexBuffer,
         (unsigned long long)tri->VertexBuffer.StartAddress,
         (unsigned long long)tri->VertexBuffer.StrideInBytes,
         (unsigned long long)tri->ColumnMajorTransform3x4,
         (unsigned)omm->OpacityMicromapIndexFormat,
         rtas_omm_index_format_name((unsigned)omm->OpacityMicromapIndexFormat),
         (unsigned long long)omm->OpacityMicromapIndexBuffer.StartAddress,
         (unsigned long long)omm->OpacityMicromapIndexBuffer.StrideInBytes,
         (unsigned)omm->OpacityMicromapBaseLocation,
         (unsigned long long)omm->OpacityMicromapArray);
      return;
   }
   d3d12_log_first(
      entry, key,
      "%s: command list %p geometry[%u] Type=%u (%s) Flags=0x%x "
      "VertexFormat=%u IndexFormat=%u IndexCount=%u VertexCount=%u "
      "IndexBuffer=0x%llx VertexBuffer=0x%llx StrideInBytes=%llu "
      "Transform=0x%llx",
      entry, list, (unsigned)index, (unsigned)geom->Type,
      rtas_geometry_type_name((unsigned)geom->Type), (unsigned)geom->Flags,
      (unsigned)geom->Triangles.VertexFormat,
      (unsigned)geom->Triangles.IndexFormat,
      (unsigned)geom->Triangles.IndexCount,
      (unsigned)geom->Triangles.VertexCount,
      (unsigned long long)geom->Triangles.IndexBuffer,
      (unsigned long long)geom->Triangles.VertexBuffer.StartAddress,
      (unsigned long long)geom->Triangles.VertexBuffer.StrideInBytes,
      (unsigned long long)geom->Triangles.ColumnMajorTransform3x4);
}

/* OMM 数组构建的入参行：类型、标志、直方图、输入缓冲与逐项描述。描述为空时
 * 只写地址与个数。 */
static void
rtas_log_omm_args(const char *entry, void *list,
                  const D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054
                     *pDesc)
{
   const D3D12DDI_RAYTRACING_OPACITY_MICROMAP_ARRAY_DESC_0110 *omm =
      pDesc->Inputs.pOpacityMicromapArrayDesc;

   if (omm == NULL) {
      d3d12_log_first(
         entry, "args opacity micromap array",
         "%s: command list %p Dest=0x%llx Scratch=0x%llx Inputs.Type=%u "
         "(OPACITY_MICROMAP_ARRAY) Flags=0x%x NumDescs=%u DescsLayout=%u (%s) "
         "OmmDesc=NULL NumPostbuildInfoDescs=%u",
         entry, list, (unsigned long long)pDesc->DestAccelerationStructureData,
         (unsigned long long)pDesc->ScratchAccelerationStructureData,
         (unsigned)pDesc->Inputs.Type, (unsigned)pDesc->Inputs.Flags,
         (unsigned)pDesc->Inputs.NumDescs,
         (unsigned)pDesc->Inputs.DescsLayout,
         rtas_elements_layout_name((unsigned)pDesc->Inputs.DescsLayout),
         (unsigned)pDesc->NumPostbuildInfoDescs);
      return;
   }
   d3d12_log_first(
      entry, "args opacity micromap array",
      "%s: command list %p Dest=0x%llx Scratch=0x%llx Inputs.Type=%u "
      "(OPACITY_MICROMAP_ARRAY) Flags=0x%x NumDescs=%u DescsLayout=%u (%s) "
      "NumOmmHistogramEntries=%u InputBuffer=0x%llx PerOmmDescs=0x%llx "
      "StrideInBytes=%llu NumPostbuildInfoDescs=%u",
      entry, list, (unsigned long long)pDesc->DestAccelerationStructureData,
      (unsigned long long)pDesc->ScratchAccelerationStructureData,
      (unsigned)pDesc->Inputs.Type, (unsigned)pDesc->Inputs.Flags,
      (unsigned)pDesc->Inputs.NumDescs, (unsigned)pDesc->Inputs.DescsLayout,
      rtas_elements_layout_name((unsigned)pDesc->Inputs.DescsLayout),
      (unsigned)omm->NumOmmHistogramEntries,
      (unsigned long long)omm->InputBuffer,
      (unsigned long long)omm->PerOmmDescs.StartAddress,
      (unsigned long long)omm->PerOmmDescs.StrideInBytes,
      (unsigned)pDesc->NumPostbuildInfoDescs);
}

/* OMM 数组的构建录制。与加速结构一条路分开：结构类型 2 的输入是直方图与两个
 * GPU 地址（输入缓冲与逐项描述），目标与草稿按 OMM 数组的 128 字节核对，后端
 * 走 cmd_rt_omm_build（PanVK 一侧的 panvk_omm_record_build）。批量合并遇到它时
 * 先冲刷再立即录：OMM 数组构建与加速结构构建不是同一种命令，待建批的冲刷条件
 * 按类型写，不与加速结构构建合进一批。 */
static void
rtas_build_omm(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
               const D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054
                  *pDesc)
{
   void *list = hCommandList.pDrvPrivate;
   struct d3d12_device *dev;
   void *cmdbuf;
   struct d3d12_cmd_list *cmd_list;
   struct d3d12_rt_rules_error err;
   struct d3d12_rt_omm_build_desc desc;
   struct d3d12_rt_postbuild_info *postbuilds = NULL;
   struct d3d12_rt_omm_build_args info;
   HRESULT hr;
   UINT postbuild_count;
   UINT i;

   rtas_log_omm_args(entry, list, pDesc);

   cmd_list = d3d12_cmd_list_build_target(hCommandList, entry, &dev, &cmdbuf);
   if (cmd_list == NULL)
      return;

   if (dev->backend == NULL || dev->backend->rt->cmd_rt_omm_build == NULL) {
      D3D12_LOG_ONCE("no rt omm build backend",
                     "%s: command list %p: this build has no opacity micromap "
                     "backend, the call is not recorded, report E_FAIL "
                     "(0x80004005)",
                     entry, list);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }

   /* 输入的核对：类型、个数、布局、直方图、输入缓冲与逐项描述的对齐（128 与
    * 4）。标志另核：OMM 数组不更新，ALLOW_UPDATE 与 PERFORM_UPDATE 拒绝。 */
   memset(&err, 0, sizeof(err));
   if (!d3d12_rt_omm_build_flags_ok((unsigned)pDesc->Inputs.Flags, &err)) {
      D3D12_LOG_ONCE(err.field != NULL ? err.field : "omm flags",
                     "%s: command list %p: %s=%llu: %s, the call is not "
                     "recorded",
                     entry, list, err.field, err.value, err.reason);
      return;
   }
   if (!d3d12_rt_omm_build_desc_convert(&pDesc->Inputs, &desc, &err)) {
      D3D12_LOG_ONCE(err.field != NULL ? err.field : "omm check",
                     "%s: command list %p: %s=%llu: %s, the call is not "
                     "recorded",
                     entry, list, err.field, err.value, err.reason);
      return;
   }
   if (pDesc->SourceAccelerationStructureData != 0) {
      D3D12_LOG_ONCE("omm source",
                     "%s: command list %p: "
                     "SourceAccelerationStructureData=0x%llx is not 0; an "
                     "opacity micromap array is not updated in place, the call "
                     "is not recorded",
                     entry, list,
                     (unsigned long long)pDesc->SourceAccelerationStructureData);
      return;
   }
   if (!d3d12_rt_omm_address_aligned(
          pDesc->DestAccelerationStructureData)) {
      D3D12_LOG_ONCE("omm dest alignment",
                     "%s: command list %p: DestAccelerationStructureData=0x%llx "
                     "is not 128-byte aligned, the call is not recorded",
                     entry, list,
                     (unsigned long long)pDesc->DestAccelerationStructureData);
      return;
   }
   if (!d3d12_rt_omm_address_aligned(
          pDesc->ScratchAccelerationStructureData)) {
      D3D12_LOG_ONCE("omm scratch alignment",
                     "%s: command list %p: "
                     "ScratchAccelerationStructureData=0x%llx is not 128-byte "
                     "aligned, the call is not recorded",
                     entry, list,
                     (unsigned long long)pDesc->ScratchAccelerationStructureData);
      return;
   }

   /* 内联构建后信息的地址与加速结构一条路相同（目标字节数随类型）。 */
   postbuild_count = pDesc->NumPostbuildInfoDescs;
   if (postbuild_count != 0u && pDesc->pPostbuildInfoDescs == NULL) {
      D3D12_LOG_ONCE("null postbuild descs",
                     "%s: command list %p: pPostbuildInfoDescs is NULL but "
                     "NumPostbuildInfoDescs=%u, the inline postbuild info is "
                     "not written",
                     entry, list, (unsigned)postbuild_count);
      postbuild_count = 0;
   }
   if (postbuild_count != 0u) {
      postbuilds = malloc(sizeof(*postbuilds) * postbuild_count);
      if (postbuilds == NULL) {
         D3D12_LOG_ONCE("omm postbuild oom",
                        "%s: command list %p: %u postbuild info descs cannot "
                        "be recorded (out of host memory), report "
                        "E_OUTOFMEMORY (0x8007000e)",
                        entry, list, (unsigned)postbuild_count);
         d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
         return;
      }
   }

   memset(&info, 0, sizeof(info));
   info.desc = &desc;
   if (!rtas_resolve_location(dev, entry, "DestAccelerationStructureData",
                              pDesc->DestAccelerationStructureData,
                              &info.dest))
      goto out_free;
   if (!rtas_resolve_location(dev, entry, "ScratchAccelerationStructureData",
                              pDesc->ScratchAccelerationStructureData,
                              &info.scratch))
      goto out_free;
   for (i = 0; i < postbuild_count; i++) {
      struct d3d12_rt_build_loc loc;

      if (!rtas_resolve_location(dev, entry, "postbuild DestBuffer",
                                 pDesc->pPostbuildInfoDescs[i].DestBuffer,
                                 &loc))
         goto out_free;
      postbuilds[i] = (struct d3d12_rt_postbuild_info){
         .info_type = (unsigned)pDesc->pPostbuildInfoDescs[i].InfoType,
         .dest_buffer = loc.buffer,
         .dest_offset = loc.offset,
      };
   }
   info.postbuild_count = postbuild_count;
   info.postbuilds = postbuilds;

   /* 批量合并：先冲刷待建批再立即录（理由见本函数头）。 */
   if (d3d12_cmd_list_rt_batch_enabled(cmd_list)) {
      hr = d3d12_cmd_list_rt_batch_flush(cmd_list, entry,
                                         "opacity micromap array build");
      if (FAILED(hr))
         goto out_free;
   }

   hr = dev->backend->rt->cmd_rt_omm_build(dev, cmdbuf, &info);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend omm build failed",
                     "%s: command list %p: backend cmd_rt_omm_build returned "
                     "HRESULT 0x%08lx, the call is not recorded",
                     entry, list, (unsigned long)hr);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
   }

out_free:
   free(postbuilds);
}

void APIENTRY
d3d12_cmd_rtas_build(
   D3D12DDI_HCOMMANDLIST hCommandList,
   const D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 *pDesc)
{
   const char *entry = "pfnBuildRaytracingAccelerationStructure";
   void *list = hCommandList.pDrvPrivate;
   struct d3d12_device *dev;
   void *cmdbuf;
   struct d3d12_cmd_list *cmd_list;
   struct d3d12_rt_rules_error err;
   struct d3d12_rt_build_desc desc;
   struct d3d12_rt_geometry *geometries = NULL;
   struct d3d12_rt_postbuild_info *postbuilds = NULL;
   struct d3d12_rt_build_args info;
   HRESULT hr;
   UINT postbuild_count;
   UINT shown;
   UINT i;

   if (pDesc == NULL) {
      D3D12_LOG_ONCE("null desc",
                     "%s: command list %p: pDesc is NULL, the call is ignored",
                     entry, list);
      return;
   }

   /* 结构类型是 OMM 数组（取值 2）时走另一条路：输入是直方图与两个 GPU 地址，
    * 目标与草稿按 128 字节核对，后端是 cmd_rt_omm_build。 */
   if (pDesc->Inputs.Type ==
       D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_OPACITY_MICROMAP_ARRAY_0110) {
      rtas_build_omm(hCommandList, entry, pDesc);
      return;
   }

   if (pDesc->Inputs.Type ==
       D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL) {
      d3d12_log_first(
         entry, "args top level",
         "%s: command list %p Dest=0x%llx Source=0x%llx Scratch=0x%llx "
         "Inputs.Type=%u (%s) Flags=0x%x NumDescs=%u DescsLayout=%u (%s) "
         "InstanceDescs=0x%llx NumPostbuildInfoDescs=%u",
         entry, list, (unsigned long long)pDesc->DestAccelerationStructureData,
         (unsigned long long)pDesc->SourceAccelerationStructureData,
         (unsigned long long)pDesc->ScratchAccelerationStructureData,
         (unsigned)pDesc->Inputs.Type,
         rtas_structure_type_name((unsigned)pDesc->Inputs.Type),
         (unsigned)pDesc->Inputs.Flags, (unsigned)pDesc->Inputs.NumDescs,
         (unsigned)pDesc->Inputs.DescsLayout,
         rtas_elements_layout_name((unsigned)pDesc->Inputs.DescsLayout),
         (unsigned long long)pDesc->Inputs.InstanceDescs,
         (unsigned)pDesc->NumPostbuildInfoDescs);
   } else {
      d3d12_log_first(
         entry, "args bottom level",
         "%s: command list %p Dest=0x%llx Source=0x%llx Scratch=0x%llx "
         "Inputs.Type=%u (%s) Flags=0x%x NumDescs=%u DescsLayout=%u (%s) "
         "NumPostbuildInfoDescs=%u",
         entry, list, (unsigned long long)pDesc->DestAccelerationStructureData,
         (unsigned long long)pDesc->SourceAccelerationStructureData,
         (unsigned long long)pDesc->ScratchAccelerationStructureData,
         (unsigned)pDesc->Inputs.Type,
         rtas_structure_type_name((unsigned)pDesc->Inputs.Type),
         (unsigned)pDesc->Inputs.Flags, (unsigned)pDesc->Inputs.NumDescs,
         (unsigned)pDesc->Inputs.DescsLayout,
         rtas_elements_layout_name((unsigned)pDesc->Inputs.DescsLayout),
         (unsigned)pDesc->NumPostbuildInfoDescs);

      /* 几何描述只在底层结构里有；指针数组里的空项写 NULL，不读它。类型不是
       * 底层结构时不读这个联合（顶层结构在这一格放的是实例描述数组的地址）。 */
      if (pDesc->Inputs.Type ==
             D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL &&
          pDesc->Inputs.pGeometryDescs != NULL) {
         const D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 *const *pointers =
            pDesc->Inputs.DescsLayout ==
                   D3D12DDI_ELEMENTS_LAYOUT_ARRAY_OF_POINTERS
               ? pDesc->Inputs.ppGeometryDescs
               : NULL;
         const D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 *geometries =
            pDesc->Inputs.pGeometryDescs;
         const UINT count = (UINT)pDesc->Inputs.NumDescs;

         shown = count < D3D12_CMD_RTAS_MAX_ITEM ? count
                                                  : D3D12_CMD_RTAS_MAX_ITEM;
         for (i = 0; i < shown; i++) {
            const D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 *geom =
               pointers != NULL ? pointers[i] : &geometries[i];

            if (geom == NULL) {
               char key[24];

               snprintf(key, sizeof(key), "geometry %u", (unsigned)i);
               d3d12_log_first(entry, key,
                               "%s: command list %p geometry[%u]=NULL, the "
                               "entry is not read",
                               entry, list, (unsigned)i);
               continue;
            }
            rtas_log_geometry(entry, list, i, geom);
         }
         if (count > shown) {
            d3d12_log_first(entry, "geometry rest",
                            "%s: command list %p geometry[%u..%u]: %u more "
                            "geometry descs, not written",
                            entry, list, (unsigned)shown, (unsigned)count - 1u,
                            (unsigned)(count - shown));
         }
      }
   }

   if (pDesc->NumPostbuildInfoDescs != 0u &&
       pDesc->pPostbuildInfoDescs == NULL) {
      D3D12_LOG_ONCE("null postbuild descs",
                     "%s: command list %p: pPostbuildInfoDescs is NULL but "
                     "NumPostbuildInfoDescs=%u, the inline postbuild info is "
                     "not written",
                     entry, list, (unsigned)pDesc->NumPostbuildInfoDescs);
   } else if (pDesc->pPostbuildInfoDescs != NULL) {
      shown = pDesc->NumPostbuildInfoDescs < D3D12_CMD_RTAS_MAX_ITEM
                 ? (UINT)pDesc->NumPostbuildInfoDescs
                 : D3D12_CMD_RTAS_MAX_ITEM;
      for (i = 0; i < shown; i++) {
         const D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC_0054
            *info = &pDesc->pPostbuildInfoDescs[i];
         char key[24];

         snprintf(key, sizeof(key), "postbuild %u", (unsigned)i);
         d3d12_log_first(entry, key,
                         "%s: command list %p postbuild[%u] InfoType=%u (%s) "
                         "DestBuffer=0x%llx",
                         entry, list, (unsigned)i, (unsigned)info->InfoType,
                         rtas_postbuild_type_name((unsigned)info->InfoType),
                         (unsigned long long)info->DestBuffer);
      }
      if (pDesc->NumPostbuildInfoDescs > shown) {
         d3d12_log_first(entry, "postbuild rest",
                         "%s: command list %p postbuild[%u..%u]: %u more "
                         "postbuild info descs, not written",
                         entry, list, (unsigned)shown,
                         (unsigned)pDesc->NumPostbuildInfoDescs - 1u,
                         (unsigned)(pDesc->NumPostbuildInfoDescs - shown));
      }
   }

   /* 录制入口的解析：命令列表按转换表核对录制态并取设备与当前命令缓冲（回真
    * 之前已结束开着的渲染通道）。构建入口自己取列表时不冲刷待建批：连续的构建
    * 要攒进同一批（d3d12_cmd_list.h 的 d3d12_cmd_list_build_target）。 */
   cmd_list = d3d12_cmd_list_build_target(hCommandList, entry, &dev, &cmdbuf);
   if (cmd_list == NULL)
      return;

   /* 后端缺失：本表只回答返回码，写一行原因、按录制的失败处理。 */
   if (dev->backend == NULL || dev->backend->rt->cmd_rt_build == NULL) {
      D3D12_LOG_ONCE("no rt build backend",
                     "%s: command list %p: this build has no raytracing "
                     "backend, the call is not recorded, report E_FAIL "
                     "(0x80004005)",
                     entry, list);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }

   /* 构建输入的核对（d3d12_rt_rules.h 的次序：类型、标志与源、布局、个数、
    * 逐份几何）。拒绝写第一个不合格的字段、原值与原因。 */
   memset(&err, 0, sizeof(err));
   if (!d3d12_rt_build_info_check(pDesc, &err)) {
      D3D12_LOG_ONCE(err.field != NULL ? err.field : "check",
                     "%s: command list %p: %s=%llu: %s, the call is not "
                     "recorded",
                     entry, list, err.field, err.value, err.reason);
      return;
   }

   /* 四个地址的对齐（目标与草稿 256、实例描述 16、AABB 数组 8）。地址 0 按
    * 任何对齐都算对齐（个数不为 0 的顶层结构实例地址为 0 时由后端一侧判）。 */
   if (!d3d12_rt_acceleration_structure_address_aligned(
          pDesc->DestAccelerationStructureData)) {
      D3D12_LOG_ONCE("dest alignment",
                     "%s: command list %p: DestAccelerationStructureData=0x%llx "
                     "is not 256-byte aligned, the call is not recorded",
                     entry, list,
                     (unsigned long long)pDesc->DestAccelerationStructureData);
      return;
   }
   if (!d3d12_rt_acceleration_structure_address_aligned(
          pDesc->ScratchAccelerationStructureData)) {
      D3D12_LOG_ONCE("scratch alignment",
                     "%s: command list %p: ScratchAccelerationStructureData="
                     "0x%llx is not 256-byte aligned, the call is not recorded",
                     entry, list,
                     (unsigned long long)pDesc->ScratchAccelerationStructureData);
      return;
   }
   if (pDesc->Inputs.Type ==
          D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL &&
       pDesc->Inputs.NumDescs != 0u &&
       !d3d12_rt_instance_descs_address_aligned(pDesc->Inputs.InstanceDescs)) {
      D3D12_LOG_ONCE("instance alignment",
                     "%s: command list %p: InstanceDescs=0x%llx is not "
                     "16-byte aligned, the call is not recorded",
                     entry, list,
                     (unsigned long long)pDesc->Inputs.InstanceDescs);
      return;
   }
   if (pDesc->Inputs.Type ==
       D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL) {
      const UINT count = (UINT)pDesc->Inputs.NumDescs;

      for (i = 0; i < count; i++) {
         const D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 *geom =
            pDesc->Inputs.DescsLayout ==
                   D3D12DDI_ELEMENTS_LAYOUT_ARRAY_OF_POINTERS
               ? pDesc->Inputs.ppGeometryDescs[i]
               : &pDesc->Inputs.pGeometryDescs[i];

         /* 核对输入已拒掉指针数组里的空项，这里不为空。 */
         if (geom->Type !=
                D3D12DDI_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS ||
             d3d12_rt_aabb_address_aligned(geom->AABBs.AABBs.StartAddress))
            continue;
         D3D12_LOG_ONCE("aabb alignment",
                        "%s: command list %p: geometry %u AABBs.StartAddress="
                        "0x%llx is not 8-byte aligned, the call is not recorded",
                        entry, list, (unsigned)i,
                        (unsigned long long)geom->AABBs.AABBs.StartAddress);
         return;
      }
   }

   /* 中立描述与底层的几何数组：第一遍换出几何个数，分配数组之后第二遍逐份
    * 填（个数已核对在上限之内）。分配失败按录制的失败处理。 */
   d3d12_rt_build_desc_convert(pDesc, &desc, NULL, NULL);
   if (desc.geometry_count > 0) {
      geometries = malloc(sizeof(*geometries) * desc.geometry_count);
      if (geometries == NULL) {
         D3D12_LOG_ONCE("geometry oom",
                        "%s: command list %p: %u geometry descs cannot be "
                        "converted (out of host memory), report "
                        "E_OUTOFMEMORY (0x8007000e)",
                        entry, list, (unsigned)desc.geometry_count);
         d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
         return;
      }
      d3d12_rt_build_desc_convert(pDesc, &desc, geometries, NULL);
   }

   /* 内联构建后信息的目标地址同样经查找表换出（目标字节数随类型，后端一侧
    * 按类型写）。个数非 0 而数组为空时写一行原因、构建本体照录（内联构建后
    * 信息一项按 0 交后端），与 T3 的语义一致。 */
   postbuilds = NULL;
   postbuild_count = pDesc->NumPostbuildInfoDescs;
   if (postbuild_count != 0u && pDesc->pPostbuildInfoDescs == NULL) {
      D3D12_LOG_ONCE("null postbuild descs",
                     "%s: command list %p: pPostbuildInfoDescs is NULL but "
                     "NumPostbuildInfoDescs=%u, the inline postbuild info is "
                     "not written",
                     entry, list, (unsigned)postbuild_count);
      postbuild_count = 0;
   }
   if (postbuild_count != 0u) {
      postbuilds = malloc(sizeof(*postbuilds) * postbuild_count);
      if (postbuilds == NULL) {
         free(geometries);
         D3D12_LOG_ONCE("postbuild oom",
                        "%s: command list %p: %u postbuild info descs cannot "
                        "be recorded (out of host memory), report "
                        "E_OUTOFMEMORY (0x8007000e)",
                        entry, list, (unsigned)postbuild_count);
         d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
         return;
      }
   }

   /* 目标、源（更新时）与草稿换成所在堆的缓冲与偏移；内联构建后信息的目标
    * 同样换。查不到写一行原因、不录。 */
   memset(&info, 0, sizeof(info));
   info.desc = &desc;
   if (!rtas_resolve_location(dev, entry, "DestAccelerationStructureData",
                              pDesc->DestAccelerationStructureData,
                              &info.dest))
      goto out_free;
   if (desc.update &&
       !rtas_resolve_location(dev, entry, "SourceAccelerationStructureData",
                              pDesc->SourceAccelerationStructureData,
                              &info.src))
      goto out_free;
   if (!rtas_resolve_location(dev, entry, "ScratchAccelerationStructureData",
                              pDesc->ScratchAccelerationStructureData,
                              &info.scratch))
      goto out_free;
   for (i = 0; i < postbuild_count; i++) {
      struct d3d12_rt_build_loc loc;

      if (!rtas_resolve_location(dev, entry, "postbuild DestBuffer",
                                 pDesc->pPostbuildInfoDescs[i].DestBuffer,
                                 &loc))
         goto out_free;
      postbuilds[i] = (struct d3d12_rt_postbuild_info){
         .info_type = (unsigned)pDesc->pPostbuildInfoDescs[i].InfoType,
         .dest_buffer = loc.buffer,
         .dest_offset = loc.offset,
      };
   }
   info.postbuild_count = postbuild_count;
   info.postbuilds = postbuilds;

   if (d3d12_cmd_list_rt_batch_enabled(cmd_list)) {
      /* 旋钮为 1：整理好的这一份追加进待建批，下一次别的写命令缓冲的命令或
       * Close 一次交给后端。冲刷时后端失败的 HRESULT 已经报过，不再报；
       * 主机内存不足按录制的失败报。 */
      hr = rtas_batch_record(cmd_list, entry, &info,
                             pDesc->DestAccelerationStructureData,
                             pDesc->ScratchAccelerationStructureData,
                             pDesc->SourceAccelerationStructureData);
      if (hr == E_OUTOFMEMORY)
         d3d12_cmd_list_backend_failed(hCommandList, hr);
      goto out_free;
   }

   /* 旋钮为 0：照起点立即录，每次构建一次后端调用。 */
   hr = dev->backend->rt->cmd_rt_build(dev, cmdbuf, 1, &info);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend build failed",
                     "%s: command list %p: backend cmd_rt_build returned "
                     "HRESULT 0x%08lx, the call is not recorded",
                     entry, list, (unsigned long)hr);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
   }

out_free:
   free(postbuilds);
   free(geometries);
}

void APIENTRY
d3d12_cmd_rtas_emit_postbuild_info(
   D3D12DDI_HCOMMANDLIST hCommandList,
   const D3D12DDIARG_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_0054
      *pDesc)
{
   const char *entry = "pfnEmitRaytracingAccelerationStructurePostbuildInfo";
   void *list = hCommandList.pDrvPrivate;
   struct d3d12_device *dev;
   void *cmdbuf;
   struct d3d12_rt_postbuild_args info;
   struct d3d12_rt_build_loc *sources;
   struct d3d12_rt_build_loc *dests;
   uint64_t size;
   UINT count;
   UINT shown;
   UINT i;
   HRESULT hr;

   if (pDesc == NULL) {
      D3D12_LOG_ONCE("null desc",
                     "%s: command list %p: pDesc is NULL, the call is ignored",
                     entry, list);
      return;
   }

   d3d12_log_first(entry, "args",
                   "%s: command list %p Desc.InfoType=%u (%s) "
                   "Desc.DestBuffer=0x%llx NumSourceAccelerationStructures=%u",
                   entry, list, (unsigned)pDesc->Desc.InfoType,
                   rtas_postbuild_type_name((unsigned)pDesc->Desc.InfoType),
                   (unsigned long long)pDesc->Desc.DestBuffer,
                   (unsigned)pDesc->NumSourceAccelerationStructures);

   if (pDesc->NumSourceAccelerationStructures == 0u) {
      D3D12_LOG_ONCE("no sources",
                     "%s: command list %p: NumSourceAccelerationStructures=0, "
                     "there is no source acceleration structure to read, the "
                     "call is not recorded",
                     entry, list);
      return;
   }
   if (pDesc->pSourceAccelerationStructureData == NULL) {
      D3D12_LOG_ONCE("null sources",
                     "%s: command list %p: "
                     "pSourceAccelerationStructureData is NULL but "
                     "NumSourceAccelerationStructures=%u, the source addresses "
                     "are not written, the call is not recorded",
                     entry, list,
                     (unsigned)pDesc->NumSourceAccelerationStructures);
      return;
   }

   shown = pDesc->NumSourceAccelerationStructures < D3D12_CMD_RTAS_MAX_ITEM
              ? (UINT)pDesc->NumSourceAccelerationStructures
              : D3D12_CMD_RTAS_MAX_ITEM;
   for (i = 0; i < shown; i++) {
      char key[24];

      snprintf(key, sizeof(key), "source %u", (unsigned)i);
      d3d12_log_first(entry, key,
                      "%s: command list %p source[%u]=0x%llx", entry, list,
                      (unsigned)i,
                      (unsigned long long)pDesc->pSourceAccelerationStructureData[i]);
   }
   if (pDesc->NumSourceAccelerationStructures > shown) {
      d3d12_log_first(entry, "source rest",
                      "%s: command list %p source[%u..%u]: %u more source "
                      "addresses, not written",
                      entry, list, (unsigned)shown,
                      (unsigned)pDesc->NumSourceAccelerationStructures - 1u,
                      (unsigned)(pDesc->NumSourceAccelerationStructures -
                                 shown));
   }

   /* 录制入口的解析（与构建入口同一函数）：核对录制态并取设备与当前命令缓冲。 */
   if (!d3d12_cmd_list_recording_target(hCommandList, entry, &dev, &cmdbuf))
      return;

   if (dev->backend == NULL || dev->backend->rt->cmd_rt_postbuild_info == NULL) {
      D3D12_LOG_ONCE("no rt postbuild backend",
                     "%s: command list %p: this build has no raytracing "
                     "backend, the call is not recorded, report E_FAIL "
                     "(0x80004005)",
                     entry, list);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }

   /* 目标字节数随类型（d3d12_rt_postbuild_info_size）：压缩后大小、工具可视化
    * 与当前大小各 8 字节，序列化 16 字节。表外的类型没有目标布局，拒绝。 */
   size = d3d12_rt_postbuild_info_size((unsigned)pDesc->Desc.InfoType);
   if (size == 0) {
      D3D12_LOG_ONCE("postbuild type",
                     "%s: command list %p: Desc.InfoType=%u is not a raytracing "
                     "postbuild info type (0 to 3), the call is not recorded",
                     entry, list, (unsigned)pDesc->Desc.InfoType);
      return;
   }

   count = pDesc->NumSourceAccelerationStructures;
   /* 两个数组一次分配：前半是各源的位置，后半是各源的目标位置。第二遍只调
    * 后端，不再解析或分配。 */
   sources = malloc(sizeof(*sources) * count * 2);
   if (sources == NULL) {
      D3D12_LOG_ONCE("postbuild sources oom",
                     "%s: command list %p: %u source and target locations "
                     "cannot be resolved (out of host memory), report "
                     "E_OUTOFMEMORY (0x8007000e)",
                     entry, list, (unsigned)count);
      d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
      return;
   }
   dests = sources + count;

   /* 第一遍：把全部源与全部目标解析校验完——源地址与第 i 个源的目标
    * （Desc.DestBuffer 加"i × 目标字节数"）都经地址查找表换出，目标各自按 8
    * 字节核对自然对齐。任何一处不通过就一行不录，一个源也不调后端。 */
   for (i = 0; i < count; i++) {
      if (!rtas_resolve_location(dev, entry, "source acceleration structure",
                                 pDesc->pSourceAccelerationStructureData[i],
                                 &sources[i]))
         goto out_free;
   }

   /* 第 i 个源的目标是 Desc.DestBuffer 加"i × 目标字节数"：DXR 规定多个源的
    * 输出是一段连续排列的输出结构。每个目标地址各自核对自然对齐并查找。 */
   for (i = 0; i < count; i++) {
      const uint64_t target = pDesc->Desc.DestBuffer + (uint64_t)i * size;

      if (!d3d12_rt_address_aligned(target,
                                    D3D12_CMD_RTAS_POSTBUILD_ALIGNMENT)) {
         D3D12_LOG_ONCE(
            "postbuild target alignment",
            "%s: command list %p: the target of source %u is 0x%llx "
            "(Desc.DestBuffer=0x%llx plus %u times %llu bytes), which is not "
            "8-byte aligned, the call is not recorded",
            entry, list, (unsigned)i, (unsigned long long)target,
            (unsigned long long)pDesc->Desc.DestBuffer, (unsigned)i,
            (unsigned long long)size);
         goto out_free;
      }
      if (!rtas_resolve_location(dev, entry, "postbuild DestBuffer", target,
                                 &dests[i]))
         goto out_free;
   }

   /* 第二遍：全部校验通过后逐源调后端（后端按一次调用一个源把这一项写在
    * 给定的目的地）。 */
   for (i = 0; i < count; i++) {
      memset(&info, 0, sizeof(info));
      info.info_type = (unsigned)pDesc->Desc.InfoType;
      info.dest_buffer = dests[i].buffer;
      info.dest_offset = dests[i].offset;
      info.source_count = 1;
      info.sources = &sources[i];

      hr = dev->backend->rt->cmd_rt_postbuild_info(dev, cmdbuf, &info);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("backend postbuild failed",
                        "%s: command list %p: backend cmd_rt_postbuild_info "
                        "returned HRESULT 0x%08lx, the call is not recorded",
                        entry, list, (unsigned long)hr);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         break;
      }
   }

out_free:
   free(sources);
}

void APIENTRY
d3d12_cmd_rtas_copy(
   D3D12DDI_HCOMMANDLIST hCommandList,
   const D3D12DDIARG_COPY_RAYTRACING_ACCELERATION_STRUCTURE_0054 *pDesc)
{
   const char *entry = "pfnCopyRaytracingAccelerationStructure";
   void *list = hCommandList.pDrvPrivate;
   struct d3d12_device *dev;
   void *cmdbuf;
   struct d3d12_rt_rules_error err;
   enum d3d12_rt_copy_mode mode;
   struct d3d12_rt_copy_args info;
   struct d3d12_rt_build_loc other;
   HRESULT hr;

   if (pDesc == NULL) {
      D3D12_LOG_ONCE("null desc",
                     "%s: command list %p: pDesc is NULL, the call is ignored",
                     entry, list);
      return;
   }

   d3d12_log_first(
      entry, "args",
      "%s: command list %p Dest=0x%llx Source=0x%llx Mode=%u (%s)", entry, list,
      (unsigned long long)pDesc->DestAccelerationStructureData,
      (unsigned long long)pDesc->SourceAccelerationStructureData,
      (unsigned)pDesc->Mode, rtas_copy_mode_name((unsigned)pDesc->Mode));

   /* 录制入口的解析（与构建入口同一函数）：核对录制态并取设备与当前命令缓冲。 */
   if (!d3d12_cmd_list_recording_target(hCommandList, entry, &dev, &cmdbuf))
      return;

   if (dev->backend == NULL || dev->backend->rt->cmd_rt_copy == NULL) {
      D3D12_LOG_ONCE("no rt copy backend",
                     "%s: command list %p: this build has no raytracing "
                     "backend, the call is not recorded, report E_FAIL "
                     "(0x80004005)",
                     entry, list);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }

   /* 模式的换算（d3d12_rt_rules.h）：克隆、压缩、序列化、反序列化与工具可视化
    * 五个中立编号，表外的取值写原因拒绝。 */
   memset(&err, 0, sizeof(err));
   if (!d3d12_rt_copy_mode((unsigned)pDesc->Mode, &mode, &err)) {
      D3D12_LOG_ONCE(err.field != NULL ? err.field : "check",
                     "%s: command list %p: %s=%llu: %s, the call is not "
                     "recorded",
                     entry, list, err.field, err.value, err.reason);
      return;
   }

   /* 目标与源两个地址都按 128 字节对齐（DXR 的
    * "CopyRaytracingAccelerationStructure" 一节：加速结构 256、OMM 数组 128，
    * 与 Mode 无关）。这里取两者中较松的 128：拷贝入口只给地址，驱动在录制时分不出
    * 源是加速结构还是 OMM 数组（类型由 GPU 上的头部魔数区分，见 copy.comp），
    * 256 的加速结构也满足 128。 */
   if (!d3d12_rt_omm_address_aligned(
          pDesc->DestAccelerationStructureData)) {
      D3D12_LOG_ONCE("dest alignment",
                     "%s: command list %p: DestAccelerationStructureData=0x%llx "
                     "is not 128-byte aligned, the call is not recorded",
                     entry, list,
                     (unsigned long long)pDesc->DestAccelerationStructureData);
      return;
   }
   if (!d3d12_rt_omm_address_aligned(
          pDesc->SourceAccelerationStructureData)) {
      D3D12_LOG_ONCE(
         "source alignment",
         "%s: command list %p: SourceAccelerationStructureData=0x%llx is not "
         "128-byte aligned, the call is not recorded",
         entry, list,
         (unsigned long long)pDesc->SourceAccelerationStructureData);
      return;
   }

   /* 该查的一侧经地址查找表核对：克隆与压缩两侧都是加速结构；序列化的源是加速
    * 结构，目的地只核对落在建出的缓冲里（交后端原地址）；反序列化相反；工具
    * 可视化的源是加速结构，目的地既交原地址又交"缓冲 + 偏移 + 余下字节数"。 */
   memset(&info, 0, sizeof(info));
   info.mode = (unsigned)mode;
   switch (mode) {
   case D3D12_RT_COPY_MODE_CLONE:
   case D3D12_RT_COPY_MODE_COMPACT:
      if (!rtas_resolve_location(dev, entry, "DestAccelerationStructureData",
                                 pDesc->DestAccelerationStructureData,
                                 &info.dst_as))
         return;
      if (!rtas_resolve_location(dev, entry, "SourceAccelerationStructureData",
                                 pDesc->SourceAccelerationStructureData,
                                 &info.src_as))
         return;
      break;
   case D3D12_RT_COPY_MODE_SERIALIZE:
      if (!rtas_resolve_location(dev, entry, "SourceAccelerationStructureData",
                                 pDesc->SourceAccelerationStructureData,
                                 &info.src_as))
         return;
      if (!rtas_resolve_location(dev, entry, "DestAccelerationStructureData",
                                 pDesc->DestAccelerationStructureData, &other))
         return;
      info.dst_address = pDesc->DestAccelerationStructureData;
      break;
   case D3D12_RT_COPY_MODE_DESERIALIZE:
      if (!rtas_resolve_location(dev, entry, "DestAccelerationStructureData",
                                 pDesc->DestAccelerationStructureData,
                                 &info.dst_as))
         return;
      if (!rtas_resolve_location(dev, entry, "SourceAccelerationStructureData",
                                 pDesc->SourceAccelerationStructureData,
                                 &other))
         return;
      info.src_address = pDesc->SourceAccelerationStructureData;
      break;
   case D3D12_RT_COPY_MODE_VISUALIZE:
      if (!rtas_resolve_location(dev, entry, "SourceAccelerationStructureData",
                                 pDesc->SourceAccelerationStructureData,
                                 &info.src_as))
         return;
      if (!rtas_resolve_location(dev, entry, "DestAccelerationStructureData",
                                 pDesc->DestAccelerationStructureData,
                                 &info.dst_as))
         return;
      /* 目的地的余下字节数是缓冲总大小减它在缓冲里的偏移：解码结果要整段写进
       * 这一段（偏小由后端与解码着色器判，录制时读不到头部）。 */
      info.dst_as.size -= info.dst_as.offset;
      info.dst_address = pDesc->DestAccelerationStructureData;
      break;
   default:
      /* d3d12_rt_copy_mode 只交出上面五个中立编号。 */
      return;
   }

   hr = dev->backend->rt->cmd_rt_copy(dev, cmdbuf, &info);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend copy failed",
                     "%s: command list %p: backend cmd_rt_copy returned HRESULT "
                     "0x%08lx, the call is not recorded",
                     entry, list, (unsigned long)hr);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
   }
}
