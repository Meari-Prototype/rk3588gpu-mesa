/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 管线库对象（模块文档 rk3588gpu-win/docs/d3d12/cache/pipeline-library/）。
 *
 * 六个设备核心表项（d3d12_ddi_members.h 的下标 85～90）：大小、建立、销毁、按下
 * 标存一条管线状态、序列化大小与序列化。库对象就地构造在运行时给的私有内存里，
 * 条目表（键 + 各阶段序列化字节）在进程堆上，销毁时释放。
 *
 * 条目按 DDI 的 PipelineIndex 存，一个下标一条：图形管线的一条里放该管线状态的
 * 全部各段（顶点系或网格系）与视图实例化实际编出的各份（运行时按同一个
 * LibraryReference.PipelineIndex 载入整条管线状态）；计算管线的一条一段。理由与
 * 格式的逐字节说明写在 d3d12_pipeline_library.h 的文件头。
 *
 * 两个来源：
 *   - 键取自管线状态创建时存下的副本（d3d12_pipeline_get_cache_key 与
 *     d3d12_pipeline_gfx_get_library_key），本文件不重算键；
 *   - 序列化字节取自 PanVK 一侧的 panvk_d3d12_shader_serialize（与着色器缓存同一条
 *     路径，vk_shader_serialize 写出的运行时字节）。前端不包含 Vulkan 头：入口按
 *     调用形状另声明一次，与 d3d12_shader_cache.c 的写法相同。
 *
 * 校验的次序与返回码照 vkd3d-proton（ext-src/vkd3d-proton/libs/vkd3d/cache.c）：
 *   - 头放不下（2183-2199 之外的 2220-2221 的长度不符）、魔数与格式版本不对
 *     （362-367 的版本不符）：D3D12_ERROR_DRIVER_VERSION_MISMATCH（0x887E0002）；
 *   - 编译器标识不同（2226-2230 的 build 与 shader-interface key、433-438 的校验
 *     和）：同一个码；
 *   - 设备标识不同（2223-2224 的 vendor/device 不符）：D3D12_ERROR_ADAPTER_NOT_FOUND
 *     （0x887E0001）；
 *   - 条目数超过上限（2183-2199 的条目校验、456-472 的结构损坏）：E_INVALIDARG。
 * 头不符时整个库不能用（建库失败）；条目不符只丢那一条（建库成功），每处原因写
 * 一次，同一原因之后只计数（d3d12_log_once）。
 *
 * 长度与偏移一律按 64 位算：pInitialData 来自应用（可能由旧驱动或别的机器写出），
 * 条目长度可以是任意 64 位数；先核条目是否放得下再读内容，不按"写了一半"处理。
 * 一个阶段序列化字节的上限取 16 MiB，远超本驱动的 Mali 二进制（几 KB 量级），只
 * 用来挡住损坏的长度。
 *
 * 库对象不计入设备的九类未释放计数（d3d12_device.h 的 live 表不在本包装内改）：
 * 库句柄的生存期由运行时管理，设备的销毁路径不检查它。
 *
 * 文档：D12-CACH-PLIB
 */

#include "d3d12_pipeline_library.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_arch.h"
#include "d3d12_cache_link.h"
#include "d3d12_cache_rules.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_pipeline_gfx.h"

#include "util/blob.h"

/* PanVK 一侧的序列化入口（src/panfrost/vulkan/panvk_d3d12.h 的着色器缓存一节）。
 * 前端不包含 Vulkan 头，按调用形状另声明一次：句柄与着色器按 void * 传，blob 是
 * util/blob.h 的结构，返回码是 VkResult（32 位枚举），这里按 int32_t 收，成功是 0。
 * 没有编 PanVK 一侧时（meson.build 的 D3D12_WITH_PANVK_DEVICE 为假）入口不存在：
 * 不声明，存入走"没有 PanVK 一侧"的失败行。 */
#ifdef D3D12_WITH_PANVK_DEVICE
int32_t
panvk_d3d12_shader_serialize(void *device, void *shader, void *out);
#endif

/* 库对象在私有内存里的标记（'D'、'2'、'L'、'L' 按小端读成的 32 位值），销毁与
 * 取条目时按它判对象是否建成过。运行时的库句柄类型是 D3D12DDI_HT_0010_PIPELINE_
 * LIBRARY；标记只在建成的对象头里。 */
#define D3D12_PIPELINE_LIBRARY_MAGIC 0x4C4C3244u

/* 一个阶段序列化字节的上限（理由见文件头）。 */
#define D3D12_PIPELINE_LIBRARY_MAX_PAYLOAD_BYTES (16u * 1024u * 1024u)

/* 序列化格式的段与偏移（逐字节说明见 .h）：
 *   条目  0  8  条目内容的字节数
 *   内容  0  4  PipelineIndex
 *         4  4  阶段数（1～5；计算条目 1）
 *         8  4  段组成（D3D12_PIPELINE_LIBRARY_COMPOSITION_* 的位）
 *        12  4  变体数（1～15）
 *        16  8  条目校验和（FNV-1a 64，覆盖 [0,16) 与 [24,末尾)）
 *        24 ... 链接块（段组成非 0 时）与第 0 份各段
 *   第 0 份阶段  0  4  阶段号
 *         4  4  保留（0）
 *         8  8  序列化字节数
 *        16 1884 键
 *      1900 ... 序列化字节
 *   第 1 份起阶段  0  4  阶段号
 *         4  4  变体号
 *         8  8  序列化字节数
 *        16 ... 序列化字节（不重复键） */
#define D3D12_PIPELINE_LIBRARY_ENTRY_LENGTH_BYTES 8u
#define D3D12_PIPELINE_LIBRARY_BODY_OFF_INDEX 0u
#define D3D12_PIPELINE_LIBRARY_BODY_OFF_STAGE_COUNT 4u
#define D3D12_PIPELINE_LIBRARY_BODY_OFF_COMPOSITION 8u
#define D3D12_PIPELINE_LIBRARY_BODY_OFF_VARIANT_COUNT 12u
#define D3D12_PIPELINE_LIBRARY_BODY_OFF_CHECKSUM 16u
#define D3D12_PIPELINE_LIBRARY_BODY_FIXED_BYTES 24u
#define D3D12_PIPELINE_LIBRARY_STAGE_OFF_STAGE 0u
#define D3D12_PIPELINE_LIBRARY_STAGE_OFF_RESERVED 4u
#define D3D12_PIPELINE_LIBRARY_STAGE_OFF_PAYLOAD_LENGTH 8u
#define D3D12_PIPELINE_LIBRARY_STAGE_OFF_KEY 16u
#define D3D12_PIPELINE_LIBRARY_STAGE_FIXED_BYTES                                   \
   (D3D12_PIPELINE_LIBRARY_STAGE_OFF_KEY + D3D12_CACHE_KEY_BYTES)
/* 第 1 份起一个阶段的固定部分：阶段号、变体号与序列化字节数，键不再重复。 */
#define D3D12_PIPELINE_LIBRARY_VARIANT_STAGE_OFF_STAGE 0u
#define D3D12_PIPELINE_LIBRARY_VARIANT_STAGE_OFF_VARIANT 4u
#define D3D12_PIPELINE_LIBRARY_VARIANT_STAGE_OFF_PAYLOAD_LENGTH 8u
#define D3D12_PIPELINE_LIBRARY_VARIANT_STAGE_FIXED_BYTES 16u

/* winerror.h 的两个 D3D12 错误码（D3D12_ERROR_ADAPTER_NOT_FOUND 与
 * D3D12_ERROR_DRIVER_VERSION_MISMATCH，值 0x887E0001 与 0x887E0002）。WDK 的
 * d3d12umddi.h 不定义它们，本文件按值写常量，注释里留原名，避免不同 SDK 档的
 * 包含次序影响编译。 */
#define D3D12_PIPELINE_LIBRARY_ERROR_ADAPTER_NOT_FOUND ((HRESULT)0x887E0001L)
#define D3D12_PIPELINE_LIBRARY_ERROR_DRIVER_VERSION_MISMATCH                    \
   ((HRESULT)0x887E0002L)

/* 库对象里的一个阶段：阶段号、创建时的键与序列化字节（blob 归本库，销毁或替换
 * 条目时 blob_finish）。 */
struct d3d12_pipeline_library_stage {
   unsigned stage;
   struct d3d12_cache_key key;
   struct blob payload;
};

/* 库对象里第 1 份起的一个阶段：阶段号与序列化字节（键只在第 0 份记一次）。 */
struct d3d12_pipeline_library_variant_record {
   unsigned stage;
   struct blob payload;
};

/* 库对象里的一条条目：PipelineIndex、阶段数、段组成、变体数、链接块、第 0 份各段
 * 与第 1 份起各段。段组成非 0 时 link 指向链接块（d3d12_cache_link.h 的结构）；
 * variant_stages 按份序、阶段表次序放 (variant_count−1) × stage_count 项，销毁或
 * 丢弃条目时释放。 */
struct d3d12_pipeline_library_entry {
   UINT pipeline_index;
   unsigned stage_count;
   unsigned composition;
   unsigned variant_count;
   struct d3d12_cache_link *link;
   struct d3d12_pipeline_library_stage
      stages[D3D12_PIPELINE_LIBRARY_MAX_STAGES];
   struct d3d12_pipeline_library_variant_record *variant_stages;
};

/* 库对象。magic 之外是序列化要写的两份标识（建立时算一次）、条目表与容量。条目表
 * 按 PipelineIndex 升序，取条目用二分查找。 */
struct d3d12_pipeline_library {
   unsigned magic;
   struct d3d12_cache_compiler_id compiler;
   struct d3d12_cache_device_id device;
   struct d3d12_pipeline_library_entry *entries;
   unsigned entry_count;
   unsigned entry_capacity;
};

/* ---- 对象与条目 ---------------------------------------------------------- */

/* 运行时句柄里的库对象；句柄为空或对象不是建成的库时返回 NULL。 */
static struct d3d12_pipeline_library *
library_object(D3D12DDI_HPIPELINELIBRARY hLibrary)
{
   struct d3d12_pipeline_library *lib = hLibrary.pDrvPrivate;

   if (lib == NULL || lib->magic != D3D12_PIPELINE_LIBRARY_MAGIC)
      return NULL;
   return lib;
}

/* 释放一条条目的各阶段缓冲、第 1 份起的各段缓冲与链接块并清零。 */
static void
library_entry_release(struct d3d12_pipeline_library_entry *entry)
{
   unsigned i, count;

   for (i = 0; i < entry->stage_count &&
                i < D3D12_PIPELINE_LIBRARY_MAX_STAGES;
        i++)
      blob_finish(&entry->stages[i].payload);
   count = entry->variant_count > 0u ? entry->variant_count - 1u : 0u;
   if (entry->variant_stages != NULL) {
      for (i = 0; i < count * entry->stage_count; i++)
         blob_finish(&entry->variant_stages[i].payload);
   }
   free(entry->variant_stages);
   free(entry->link);
   memset(entry, 0, sizeof(*entry));
}

/* 二分查找：返回下标相等的条目位置，没有时返回第一个大于它的位置（插入点）。 */
static unsigned
library_entry_lower_bound(const struct d3d12_pipeline_library *lib,
                          UINT pipeline_index)
{
   unsigned lo = 0, hi = lib->entry_count;

   while (lo < hi) {
      unsigned mid = lo + (hi - lo) / 2u;

      if (lib->entries[mid].pipeline_index < pipeline_index)
         lo = mid + 1u;
      else
         hi = mid;
   }
   return lo;
}

/* 按 PipelineIndex 找条目；没有时返回 NULL。 */
static struct d3d12_pipeline_library_entry *
library_entry_find(const struct d3d12_pipeline_library *lib,
                   UINT pipeline_index)
{
   unsigned pos = library_entry_lower_bound(lib, pipeline_index);

   if (pos < lib->entry_count &&
       lib->entries[pos].pipeline_index == pipeline_index)
      return &lib->entries[pos];
   return NULL;
}

/* 在插入点留一条空条目（按 PipelineIndex 升序），返回它的指针；条目表满或分配
 * 失败时返回 NULL。新条目的缓冲由调用方 blob_init 之前先清零（memset 已做）。 */
static struct d3d12_pipeline_library_entry *
library_entry_insert(struct d3d12_pipeline_library *lib, UINT pipeline_index)
{
   struct d3d12_pipeline_library_entry *grown;
   unsigned cap, pos;

   if (lib->entry_count >= D3D12_CACHE_LIBRARY_MAX_ENTRIES)
      return NULL;
   if (lib->entry_count == lib->entry_capacity) {
      cap = lib->entry_capacity != 0 ? lib->entry_capacity * 2u : 4u;
      if (cap > D3D12_CACHE_LIBRARY_MAX_ENTRIES)
         cap = D3D12_CACHE_LIBRARY_MAX_ENTRIES;
      grown = realloc(lib->entries, (size_t)cap * sizeof(*grown));
      if (grown == NULL)
         return NULL;
      lib->entries = grown;
      lib->entry_capacity = cap;
   }

   pos = library_entry_lower_bound(lib, pipeline_index);
   if (pos < lib->entry_count) {
      memmove(&lib->entries[pos + 1u], &lib->entries[pos],
              (size_t)(lib->entry_count - pos) * sizeof(*lib->entries));
   }
   memset(&lib->entries[pos], 0, sizeof(lib->entries[pos]));
   lib->entries[pos].pipeline_index = pipeline_index;
   lib->entry_count++;
   return &lib->entries[pos];
}

/* ---- 标识 ---------------------------------------------------------------- */

/* 填编译器标识与设备标识：编译器标识取 d3d12_cache_rules.h 的单一取值点，设备
 * 标识取设备的 GPU 参数（gpu_id 是内核报的原值，架构号由 d3d12_arch_from_gpu_id
 * 换算）。取不到时返回假并把原因写进 reason。 */
static bool
library_identity(struct d3d12_device *dev,
                 struct d3d12_cache_compiler_id *compiler,
                 struct d3d12_cache_device_id *device, char *reason,
                 size_t reason_size, const char **key)
{
   struct d3d12_device_gpu_info gpu;

   memset(&gpu, 0, sizeof(gpu));
   if (dev == NULL) {
      *key = "device is NULL";
      snprintf(reason, reason_size,
               "device is NULL, the GPU parameters and the compiler identity "
               "cannot be taken");
      return false;
   }
   if (dev->backend == NULL || dev->backend->gpu_info == NULL ||
       !dev->backend->gpu_info(dev, &gpu)) {
      *key = "no GPU parameters";
      snprintf(reason, reason_size,
               "device %p did not report the GPU parameters (backend %s, "
               "gpu_info %s), the device identity cannot be taken",
               (void *)dev, dev->backend == NULL ? "NULL" : "set",
               dev->backend == NULL || dev->backend->gpu_info == NULL ?
                  "NULL" : "set");
      return false;
   }

   d3d12_cache_compiler_id_init(compiler);
   memset(device, 0, sizeof(*device));
   device->arch = (uint32_t)d3d12_arch_from_gpu_id(gpu.gpu_id);
   device->gpu_id = gpu.gpu_id;
   device->variant = gpu.variant;
   return true;
}

/* ---- 校验结果到返回码 ---------------------------------------------------- */

/* 库头的第一个不符项换算成返回码（依据见文件头）。 */
static HRESULT
library_header_hr(enum d3d12_cache_check check)
{
   switch (check) {
   case D3D12_CACHE_CHECK_OK:
      return S_OK;
   case D3D12_CACHE_CHECK_BAD_DEVICE:
      return D3D12_PIPELINE_LIBRARY_ERROR_ADAPTER_NOT_FOUND;
   case D3D12_CACHE_CHECK_NO_DATA:
   case D3D12_CACHE_CHECK_NO_KEY:
   case D3D12_CACHE_CHECK_NO_IDENTITY:
   case D3D12_CACHE_CHECK_BAD_ENTRY_COUNT:
      return E_INVALIDARG;
   case D3D12_CACHE_CHECK_SHORT_HEADER:
   case D3D12_CACHE_CHECK_BAD_MAGIC:
   case D3D12_CACHE_CHECK_BAD_VERSION:
   case D3D12_CACHE_CHECK_BAD_KEY_LENGTH:
   case D3D12_CACHE_CHECK_SHORT_KEY:
   case D3D12_CACHE_CHECK_KEY_MISMATCH:
   case D3D12_CACHE_CHECK_BAD_COMPILER:
      return D3D12_PIPELINE_LIBRARY_ERROR_DRIVER_VERSION_MISMATCH;
   }
   return D3D12_PIPELINE_LIBRARY_ERROR_DRIVER_VERSION_MISMATCH;
}

/* ---- 读条目 -------------------------------------------------------------- */

/* 把阶段号列表写成 "1+2+0" 一类文本，供原因行使用。最多五项。 */
static void
library_stage_list(char *out, size_t size, const unsigned *stages,
                   unsigned count)
{
   size_t used = 0;
   unsigned i;

   if (size == 0)
      return;
   out[0] = '\0';
   for (i = 0; i < count && i < D3D12_PIPELINE_LIBRARY_MAX_STAGES; i++) {
      int written = i == 0 ?
                       snprintf(out + used, size - used, "%u", stages[i]) :
                       snprintf(out + used, size - used, "+%u", stages[i]);

      if (written < 0 || (size_t)written >= size - used)
         break;
      used += (size_t)written;
   }
}

/* 一条条目的内容按上面的格式读进 entry。成功时 entry 里的 blob 已初始化并由调用
 * 方按失败清理；失败时把原因写进 reason（对象、字段与取值），*key 写原因键。
 * 校验次序按判定条件：短、阶段数、段组成、变体数、条目校验和、链接块、
 * 第 0 份各段、第 1 份起各段、末尾多余字节、阶段表、像素键的码流字节数。 */
static bool
library_read_entry_body(struct d3d12_pipeline_library_entry *entry,
                        const uint8_t *body, uint64_t body_size, char *reason,
                        size_t reason_size, const char **key)
{
   uint64_t used, payload_size, checksum, computed;
   unsigned i, v, stage_count, composition, variant_count;
   bool has_task, has_pixel, is_compute;
   UINT pipeline_index;
   const char *field;
   size_t link_used;

   if (body_size < D3D12_PIPELINE_LIBRARY_BODY_FIXED_BYTES) {
      *key = "entry body too short";
      snprintf(reason, reason_size,
               "the entry body is %llu bytes, shorter than the %u bytes of the "
               "PipelineIndex, stage count, stage composition, variant count "
               "and entry checksum",
               (unsigned long long)body_size,
               (unsigned)D3D12_PIPELINE_LIBRARY_BODY_FIXED_BYTES);
      return false;
   }

   pipeline_index =
      d3d12_cache_read_u32(body + D3D12_PIPELINE_LIBRARY_BODY_OFF_INDEX);
   stage_count =
      d3d12_cache_read_u32(body + D3D12_PIPELINE_LIBRARY_BODY_OFF_STAGE_COUNT);
   composition =
      d3d12_cache_read_u32(body + D3D12_PIPELINE_LIBRARY_BODY_OFF_COMPOSITION);
   variant_count = d3d12_cache_read_u32(
      body + D3D12_PIPELINE_LIBRARY_BODY_OFF_VARIANT_COUNT);
   if (stage_count < 1u || stage_count > D3D12_PIPELINE_LIBRARY_MAX_STAGES) {
      *key = "stage count out of range";
      snprintf(reason, reason_size,
               "PipelineIndex %u declares %u stages, the library stores 1 to %u "
               "stages per entry",
               (unsigned)pipeline_index, stage_count,
               (unsigned)D3D12_PIPELINE_LIBRARY_MAX_STAGES);
      return false;
   }

   /* 段组成的合法性：未定义位与不合法的组合（报告第 3.1 节）。 */
   field = d3d12_cache_library_composition_check(composition);
   if (field != NULL) {
      *key = field;
      snprintf(reason, reason_size,
               "PipelineIndex %u carries stage composition 0x%x (%s), the "
               "defined bits are 0x%x; mesh cannot be combined with geometry, "
               "tessellation or stream output, nor view instancing with stream "
               "output",
               (unsigned)pipeline_index, composition, field,
               (unsigned)D3D12_PIPELINE_LIBRARY_COMPOSITION_MASK);
      return false;
   }
   if (variant_count < 1u ||
       variant_count > D3D12_PIPELINE_LIBRARY_MAX_VARIANTS ||
       ((composition & D3D12_PIPELINE_LIBRARY_COMPOSITION_VIEW_INSTANCING) == 0u &&
        variant_count != 1u)) {
      *key = "variant count";
      snprintf(reason, reason_size,
               "PipelineIndex %u declares variant count %u with stage "
               "composition 0x%x, the library stores 1 to %u variants and "
               "exactly one unless the composition has view instancing 0x%x",
               (unsigned)pipeline_index, variant_count, composition,
               (unsigned)D3D12_PIPELINE_LIBRARY_MAX_VARIANTS,
               (unsigned)D3D12_PIPELINE_LIBRARY_COMPOSITION_VIEW_INSTANCING);
      return false;
   }

   /* 条目校验和：覆盖 [0,16) 与 [24,末尾)。不符时先于链接块与各段报出。 */
   checksum = d3d12_cache_read_u64(
      body + D3D12_PIPELINE_LIBRARY_BODY_OFF_CHECKSUM);
   computed = d3d12_cache_link_entry_checksum(body, (size_t)body_size);
   if (checksum != computed) {
      *key = "entry checksum";
      snprintf(reason, reason_size,
               "PipelineIndex %u carries entry checksum 0x%016llx, the content "
               "hashes to 0x%016llx",
               (unsigned)pipeline_index, (unsigned long long)checksum,
               (unsigned long long)computed);
      return false;
   }

   entry->composition = composition;
   entry->stage_count = stage_count;
   entry->variant_count = variant_count;
   used = D3D12_PIPELINE_LIBRARY_BODY_FIXED_BYTES;

   /* 段组成非 0 时，固定部分之后先是第 5 版链接块；读校验见
    * d3d12_cache_link.h。段组成为 0 的条目没有链接块。 */
   if (composition != 0u) {
      struct d3d12_cache_link link;
      uint32_t link_length, link_items, link_clip, link_cull;

      memset(&link, 0, sizeof(link));
      field = NULL;
      link_used = 0;
      if (!d3d12_cache_link_read_v5(body + used, (size_t)(body_size - used),
                                    composition, variant_count, &link,
                                    &link_used, &field)) {
         /* 长度的前 4 字节、表项数与裁剪剔除个数在块内各自的位置：块太短时按剩余
          * 字节判，不读到块外。 */
         link_length = body_size - used >= 4u ?
                          d3d12_cache_read_u32(body + used) : 0u;
         link_items = body_size - used >= 44u ?
                         d3d12_cache_read_u32(body + used + 40u) : 0u;
         link_clip = body_size - used >= D3D12_CACHE_LINK_V5_FIXED_BYTES ?
                        d3d12_cache_read_u32(
                           body + used + D3D12_CACHE_LINK_OFF_CLIP_COUNT) : 0u;
         link_cull = body_size - used >= D3D12_CACHE_LINK_V5_FIXED_BYTES ?
                        d3d12_cache_read_u32(
                           body + used + D3D12_CACHE_LINK_OFF_CULL_COUNT) : 0u;
         *key = field;
         snprintf(reason, reason_size,
                  "PipelineIndex %u link block is rejected: %s (block length "
                  "%u, %u stream output item(s), %u clip distance(s) and %u "
                  "cull distance(s), %u variant(s), %llu byte(s) available in "
                  "the entry body of %llu)",
                  (unsigned)pipeline_index, field, link_length, link_items,
                  link_clip, link_cull, variant_count,
                  (unsigned long long)(body_size - used),
                  (unsigned long long)body_size);
         return false;
      }
      entry->link = malloc(sizeof(*entry->link));
      if (entry->link == NULL) {
         *key = "entry buffer";
         snprintf(reason, reason_size,
                  "PipelineIndex %u cannot allocate %zu bytes for the %zu-byte "
                  "link block",
                  (unsigned)pipeline_index, sizeof(*entry->link), link_used);
         return false;
      }
      *entry->link = link;
      used += link_used;
   }

   /* 第 0 份各段：阶段号、保留字、字节数、键与字节。阶段号认七个图形阶段与
    * 计算 0xFF。 */
   for (i = 0; i < stage_count; i++) {
      const uint8_t *stage = body + used;
      uint64_t stage_size;
      unsigned stage_id, reserved;

      if (body_size - used < D3D12_PIPELINE_LIBRARY_STAGE_FIXED_BYTES) {
         *key = "stage bounds";
         snprintf(reason, reason_size,
                  "PipelineIndex %u stage %u needs %u bytes for the stage id, "
                  "the reserved word, the payload length and the key, the entry "
                  "body has %llu bytes left of %llu",
                  (unsigned)pipeline_index, i,
                  (unsigned)D3D12_PIPELINE_LIBRARY_STAGE_FIXED_BYTES,
                  (unsigned long long)(body_size - used),
                  (unsigned long long)body_size);
         return false;
      }

      stage_id = d3d12_cache_read_u32(
         stage + D3D12_PIPELINE_LIBRARY_STAGE_OFF_STAGE);
      reserved = d3d12_cache_read_u32(
         stage + D3D12_PIPELINE_LIBRARY_STAGE_OFF_RESERVED);
      if (stage_id > D3D12_GFX_SHADER_DOMAIN &&
          stage_id != D3D12_GFX_SHADER_MESH &&
          stage_id != D3D12_GFX_SHADER_TASK &&
          stage_id != D3D12_CACHE_STAGE_NONE) {
         *key = "stage id out of range";
         snprintf(reason, reason_size,
                  "PipelineIndex %u stage %u carries stage id %u, expected a "
                  "graphics stage from %u (pixel) to %u (domain), %u (mesh), "
                  "%u (task) or %u (compute)",
                  (unsigned)pipeline_index, i, stage_id,
                  (unsigned)D3D12_GFX_SHADER_PIXEL,
                  (unsigned)D3D12_GFX_SHADER_DOMAIN,
                  (unsigned)D3D12_GFX_SHADER_MESH,
                  (unsigned)D3D12_GFX_SHADER_TASK,
                  (unsigned)D3D12_CACHE_STAGE_NONE);
         return false;
      }
      if (reserved != 0u) {
         *key = "stage reserved word";
         snprintf(reason, reason_size,
                  "PipelineIndex %u stage %u carries %u in the reserved word, "
                  "expected 0",
                  (unsigned)pipeline_index, i, reserved);
         return false;
      }

      payload_size = d3d12_cache_read_u64(
         stage + D3D12_PIPELINE_LIBRARY_STAGE_OFF_PAYLOAD_LENGTH);
      if (payload_size > D3D12_PIPELINE_LIBRARY_MAX_PAYLOAD_BYTES) {
         *key = "stage payload too large";
         snprintf(reason, reason_size,
                  "PipelineIndex %u stage %u declares %llu serialized bytes, "
                  "the limit is %llu bytes",
                  (unsigned)pipeline_index, i,
                  (unsigned long long)payload_size,
                  (unsigned long long)D3D12_PIPELINE_LIBRARY_MAX_PAYLOAD_BYTES);
         return false;
      }
      stage_size = D3D12_PIPELINE_LIBRARY_STAGE_FIXED_BYTES + payload_size;
      if (stage_size > body_size - used) {
         *key = "stage payload truncated";
         snprintf(reason, reason_size,
                  "PipelineIndex %u stage %u needs %llu bytes (%u fixed + %llu "
                  "serialized), the entry body has %llu bytes left of %llu",
                  (unsigned)pipeline_index, i,
                  (unsigned long long)stage_size,
                  (unsigned)D3D12_PIPELINE_LIBRARY_STAGE_FIXED_BYTES,
                  (unsigned long long)payload_size,
                  (unsigned long long)(body_size - used),
                  (unsigned long long)body_size);
         return false;
      }

      entry->stages[i].stage = stage_id;
      memcpy(&entry->stages[i].key,
             stage + D3D12_PIPELINE_LIBRARY_STAGE_OFF_KEY,
             D3D12_CACHE_KEY_BYTES);
      blob_init(&entry->stages[i].payload);
      if (!blob_write_bytes(&entry->stages[i].payload,
                            stage + D3D12_PIPELINE_LIBRARY_STAGE_FIXED_BYTES,
                            (size_t)payload_size)) {
         *key = "entry buffer";
         snprintf(reason, reason_size,
                  "PipelineIndex %u stage %u cannot allocate %llu bytes for the "
                  "serialized shader",
                  (unsigned)pipeline_index, i,
                  (unsigned long long)payload_size);
         return false;
      }
      used += stage_size;
   }

   /* 第 1 份起各段：阶段号必须等于第 0 份同一位置的阶段号，变体号等于份号；
    * 字节数上限与越界检查同第 0 份。不重复键。 */
   if (variant_count > 1u) {
      const unsigned extra = (variant_count - 1u) * stage_count;

      entry->variant_stages = calloc((size_t)extra,
                                     sizeof(*entry->variant_stages));
      if (entry->variant_stages == NULL) {
         *key = "entry buffer";
         snprintf(reason, reason_size,
                  "PipelineIndex %u cannot allocate %u variant stage records "
                  "(%u variants × %u stages)",
                  (unsigned)pipeline_index, extra, variant_count, stage_count);
         return false;
      }
      for (v = 1; v < variant_count; v++) {
         for (i = 0; i < stage_count; i++) {
            const unsigned index = (v - 1u) * stage_count + i;
            const uint8_t *stage = body + used;
            uint64_t stage_size;
            unsigned stage_id, variant;

            if (body_size - used <
                D3D12_PIPELINE_LIBRARY_VARIANT_STAGE_FIXED_BYTES) {
               *key = "stage bounds";
               snprintf(reason, reason_size,
                        "PipelineIndex %u variant %u stage %u needs %u bytes "
                        "for the stage id, the variant index and the payload "
                        "length, the entry body has %llu bytes left of %llu",
                        (unsigned)pipeline_index, v, i,
                        (unsigned)D3D12_PIPELINE_LIBRARY_VARIANT_STAGE_FIXED_BYTES,
                        (unsigned long long)(body_size - used),
                        (unsigned long long)body_size);
               return false;
            }
            stage_id = d3d12_cache_read_u32(
               stage + D3D12_PIPELINE_LIBRARY_VARIANT_STAGE_OFF_STAGE);
            variant = d3d12_cache_read_u32(
               stage + D3D12_PIPELINE_LIBRARY_VARIANT_STAGE_OFF_VARIANT);
            if (stage_id != entry->stages[i].stage || variant != v) {
               *key = "variant table";
               snprintf(reason, reason_size,
                        "PipelineIndex %u has a bad variant table: variant %u "
                        "stage %u carries stage id %u and variant %u, expected "
                        "stage id %u and variant %u from the first variant",
                        (unsigned)pipeline_index, v, i, stage_id, variant,
                        entry->stages[i].stage, v);
               return false;
            }
            payload_size = d3d12_cache_read_u64(
               stage + D3D12_PIPELINE_LIBRARY_VARIANT_STAGE_OFF_PAYLOAD_LENGTH);
            if (payload_size > D3D12_PIPELINE_LIBRARY_MAX_PAYLOAD_BYTES) {
               *key = "stage payload too large";
               snprintf(reason, reason_size,
                        "PipelineIndex %u variant %u stage %u declares %llu "
                        "serialized bytes, the limit is %llu bytes",
                        (unsigned)pipeline_index, v, i,
                        (unsigned long long)payload_size,
                        (unsigned long long)D3D12_PIPELINE_LIBRARY_MAX_PAYLOAD_BYTES);
               return false;
            }
            stage_size =
               D3D12_PIPELINE_LIBRARY_VARIANT_STAGE_FIXED_BYTES + payload_size;
            if (stage_size > body_size - used) {
               *key = "stage payload truncated";
               snprintf(reason, reason_size,
                        "PipelineIndex %u variant %u stage %u needs %llu bytes "
                        "(%u fixed + %llu serialized), the entry body has %llu "
                        "bytes left of %llu",
                        (unsigned)pipeline_index, v, i,
                        (unsigned long long)stage_size,
                        (unsigned)D3D12_PIPELINE_LIBRARY_VARIANT_STAGE_FIXED_BYTES,
                        (unsigned long long)payload_size,
                        (unsigned long long)(body_size - used),
                        (unsigned long long)body_size);
               return false;
            }
            entry->variant_stages[index].stage = stage_id;
            blob_init(&entry->variant_stages[index].payload);
            if (!blob_write_bytes(&entry->variant_stages[index].payload,
                                  stage +
                                     D3D12_PIPELINE_LIBRARY_VARIANT_STAGE_FIXED_BYTES,
                                  (size_t)payload_size)) {
               *key = "entry buffer";
               snprintf(reason, reason_size,
                        "PipelineIndex %u variant %u stage %u cannot allocate "
                        "%llu bytes for the serialized shader",
                        (unsigned)pipeline_index, v, i,
                        (unsigned long long)payload_size);
               return false;
            }
            used += stage_size;
         }
      }
   }

   if (used != body_size) {
      *key = "entry trailing bytes";
      snprintf(reason, reason_size,
               "PipelineIndex %u has %llu trailing bytes after %u stage(s) and "
               "%u variant(s) (%llu of %llu bytes used)",
               (unsigned)pipeline_index,
               (unsigned long long)(body_size - used), stage_count,
               variant_count, (unsigned long long)used,
               (unsigned long long)body_size);
      return false;
   }

   /* 阶段表（报告第 3.1 节）：计算条目是一段 0xFF、段组成为 0；图形条目按段组成、
    * 首段是不是放大与末段是不是像素得出。 */
   has_task = entry->stages[0].stage == D3D12_GFX_SHADER_TASK;
   has_pixel = entry->stages[stage_count - 1u].stage == D3D12_GFX_SHADER_PIXEL;
   is_compute = stage_count == 1u && composition == 0u &&
                entry->stages[0].stage == D3D12_CACHE_STAGE_NONE;
   if (!is_compute) {
      unsigned expected[D3D12_PIPELINE_LIBRARY_MAX_STAGES];
      unsigned declared[D3D12_PIPELINE_LIBRARY_MAX_STAGES];
      const unsigned expected_count = d3d12_cache_library_stage_table_v5(
         composition, has_task, has_pixel, expected);
      bool same = expected_count == stage_count;

      for (i = 0; i < stage_count; i++)
         declared[i] = entry->stages[i].stage;
      for (i = 0; same && i < stage_count; i++)
         same = declared[i] == expected[i];
      if (!same) {
         char got[32], want[32];

         library_stage_list(got, sizeof(got), declared, stage_count);
         library_stage_list(want, sizeof(want), expected, expected_count);
         *key = "stage table";
         snprintf(reason, reason_size,
                  "PipelineIndex %u declares the stage table %s, stage "
                  "composition 0x%x, %s amplification stage and %s pixel stage "
                  "give %s",
                  (unsigned)pipeline_index, got, composition,
                  has_task ? "an" : "no", has_pixel ? "a" : "no", want);
         return false;
      }
   }

   /* 像素键的码流字节数为 0 当且仅当段组成含补空片元段的 0x10：应用像素着色器
    * 的码流不可能是 0 字节。 */
   if (has_pixel) {
      const uint64_t pixel_code_size = d3d12_cache_read_u64(
         entry->stages[stage_count - 1u].key.bytes +
         D3D12_CACHE_KEY_OFF_CODE_SIZE);
      const bool synthetic = pixel_code_size == 0u;
      const bool want =
         (composition &
          D3D12_PIPELINE_LIBRARY_COMPOSITION_DEPTH_BOUNDS_EMPTY_PIXEL) != 0u;

      if (synthetic != want) {
         *key = "synthetic pixel key";
         snprintf(reason, reason_size,
                  "PipelineIndex %u has a bad synthetic pixel key: a pixel key "
                  "with %llu code bytes while the depth bounds empty pixel bit "
                  "0x%x is %s",
                  (unsigned)pipeline_index,
                  (unsigned long long)pixel_code_size,
                  (unsigned)D3D12_PIPELINE_LIBRARY_COMPOSITION_DEPTH_BOUNDS_EMPTY_PIXEL,
                  want ? "set" : "clear");
         return false;
      }
   }

   entry->pipeline_index = pipeline_index;
   return true;
}

/* 把整份 pInitialData 的条目读进库。声明的条目数由调用方从库头取来。截断或损坏
 * 的条目丢弃并写一行原因，其余仍然存进库；建库本身不因此失败。 */
static void
library_read_entries(struct d3d12_pipeline_library *lib, const void *data,
                     size_t size, uint32_t declared_count)
{
   const uint8_t *p = (const uint8_t *)data +
                      D3D12_CACHE_LIBRARY_HEADER_BYTES;
   uint64_t remaining =
      (uint64_t)size - (uint64_t)D3D12_CACHE_LIBRARY_HEADER_BYTES;
   unsigned read = 0;

   while (read < declared_count &&
          remaining >= D3D12_PIPELINE_LIBRARY_ENTRY_LENGTH_BYTES) {
      struct d3d12_pipeline_library_entry entry;
      struct d3d12_pipeline_library_entry *stored;
      uint64_t entry_size = d3d12_cache_read_u64(p);
      char reason[384];
      const char *key = "";

      memset(&entry, 0, sizeof(entry));
      reason[0] = '\0';
      p += D3D12_PIPELINE_LIBRARY_ENTRY_LENGTH_BYTES;
      remaining -= D3D12_PIPELINE_LIBRARY_ENTRY_LENGTH_BYTES;

      /* 条目本身放不下说明这份数据被截断：它后面再没有可信的条目，停下。 */
      if (entry_size > remaining) {
         d3d12_log_once("pfnCreatePipelineLibrary", "entry truncated",
                        "pfnCreatePipelineLibrary: entry %u is truncated: the "
                        "length prefix says %llu bytes, only %llu bytes remain "
                        "after it, device %p, data %llu bytes; the entry and "
                        "everything after it is dropped, the library keeps the "
                        "%u entr(ies) read before it",
                        (unsigned)read, (unsigned long long)entry_size,
                        (unsigned long long)remaining, (void *)lib,
                        (unsigned long long)size, lib->entry_count);
         break;
      }
      if (entry_size < D3D12_PIPELINE_LIBRARY_BODY_FIXED_BYTES) {
         /* 长度前缀自身可信但不构成一条条目：后面的数据不可信，停下。 */
         d3d12_log_once("pfnCreatePipelineLibrary", "entry body too short",
                        "pfnCreatePipelineLibrary: entry %u declares %llu body "
                        "bytes, shorter than the %u bytes of the PipelineIndex, "
                        "stage count, stage composition, variant count and "
                        "entry checksum, device %p, data %llu bytes; the entry "
                        "and everything after it is dropped, the library keeps "
                        "the %u entr(ies) read before it",
                        (unsigned)read, (unsigned long long)entry_size,
                        (unsigned)D3D12_PIPELINE_LIBRARY_BODY_FIXED_BYTES,
                        (void *)lib, (unsigned long long)size,
                        lib->entry_count);
         break;
      }

      read++;
      if (!library_read_entry_body(&entry, p, entry_size, reason,
                                   sizeof(reason), &key)) {
         d3d12_log_once("pfnCreatePipelineLibrary", key,
                        "pfnCreatePipelineLibrary: entry %u is dropped (%s), "
                        "device %p, data %llu bytes; the rest of the library is "
                        "read normally",
                        (unsigned)read - 1u, reason, (void *)lib,
                        (unsigned long long)size);
         library_entry_release(&entry);
         p += (size_t)entry_size;
         remaining -= entry_size;
         continue;
      }

      /* 同一个下标重复出现时留先读到的一条。 */
      if (library_entry_find(lib, entry.pipeline_index) != NULL) {
         d3d12_log_once("pfnCreatePipelineLibrary", "duplicate index",
                        "pfnCreatePipelineLibrary: entry %u repeats "
                        "PipelineIndex %u, which is already in the library "
                        "(device %p, data %llu bytes); the repeated entry is "
                        "dropped",
                        (unsigned)read - 1u, (unsigned)entry.pipeline_index,
                        (void *)lib, (unsigned long long)size);
         library_entry_release(&entry);
         p += (size_t)entry_size;
         remaining -= entry_size;
         continue;
      }

      stored = library_entry_insert(lib, entry.pipeline_index);
      if (stored == NULL) {
         d3d12_log_once("pfnCreatePipelineLibrary", "entry table",
                        "pfnCreatePipelineLibrary: entry %u (PipelineIndex %u) "
                        "does not fit into the entry table (%u entr(ies), the "
                        "limit is %u), device %p, data %llu bytes; the entry is "
                        "dropped",
                        (unsigned)read - 1u, (unsigned)entry.pipeline_index,
                        lib->entry_count,
                        (unsigned)D3D12_CACHE_LIBRARY_MAX_ENTRIES, (void *)lib,
                        (unsigned long long)size);
         library_entry_release(&entry);
         p += (size_t)entry_size;
         remaining -= entry_size;
         continue;
      }
      *stored = entry;
      d3d12_log_verbose("pfnCreatePipelineLibrary: entry %u read: "
                        "PipelineIndex %u, %u stage(s), stage composition "
                        "0x%x, %u variant(s), a %u-byte link block, %zu "
                        "serialized bytes in the first stage\n",
                        (unsigned)read - 1u, (unsigned)entry.pipeline_index,
                        entry.stage_count, entry.composition,
                        entry.variant_count,
                        entry.link != NULL ?
                           d3d12_cache_link_bytes_v5(entry.link) : 0u,
                        entry.stage_count > 0 ?
                           entry.stages[0].payload.size : 0u);
      p += (size_t)entry_size;
      remaining -= entry_size;
   }

   if (remaining > 0) {
      d3d12_log_once("pfnCreatePipelineLibrary", "trailing data",
                     "pfnCreatePipelineLibrary: %llu bytes follow the %u "
                     "entr(ies) the library header declares, device %p, data "
                     "%llu bytes; the trailing bytes are ignored",
                     (unsigned long long)remaining, (unsigned)read, (void *)lib,
                     (unsigned long long)size);
   }
   if (read < declared_count && remaining == 0) {
      d3d12_log_once("pfnCreatePipelineLibrary", "fewer entries",
                     "pfnCreatePipelineLibrary: the library header declares %u "
                     "entr(ies), the data holds %u: the rest is missing, device "
                     "%p, data %llu bytes; the library keeps the %u entr(ies) "
                     "read before the end",
                     (unsigned)declared_count, (unsigned)read, (void *)lib,
                     (unsigned long long)size, lib->entry_count);
   }
}

/* ---- 大小与序列化 -------------------------------------------------------- */

/* 一条条目内容的字节数（24 字节的 Index、阶段数、段组成、变体数与校验和 +
 * 链接块 + 第 0 份各段 + 第 1 份起各段）。溢出时返回 UINT64_MAX。 */
static uint64_t
library_entry_body_size(const struct d3d12_pipeline_library_entry *entry)
{
   uint64_t total = D3D12_PIPELINE_LIBRARY_BODY_FIXED_BYTES;
   unsigned i, count;

   if (entry->link != NULL) {
      const uint64_t link = d3d12_cache_link_bytes_v5(entry->link);

      if (total > UINT64_MAX - link)
         return UINT64_MAX;
      total += link;
   }
   for (i = 0; i < entry->stage_count; i++) {
      uint64_t stage = D3D12_PIPELINE_LIBRARY_STAGE_FIXED_BYTES +
                       (uint64_t)entry->stages[i].payload.size;

      if (total > UINT64_MAX - stage)
         return UINT64_MAX;
      total += stage;
   }
   count = entry->variant_count > 0u ? entry->variant_count - 1u : 0u;
   for (i = 0; i < count * entry->stage_count; i++) {
      uint64_t stage = D3D12_PIPELINE_LIBRARY_VARIANT_STAGE_FIXED_BYTES +
                       (uint64_t)entry->variant_stages[i].payload.size;

      if (total > UINT64_MAX - stage)
         return UINT64_MAX;
      total += stage;
   }
   return total;
}

/* 整份库数据的字节数（库头 + 各条目的长度前缀与内容）。溢出时返回 UINT64_MAX。 */
static uint64_t
library_serialized_size64(const struct d3d12_pipeline_library *lib)
{
   uint64_t total = D3D12_CACHE_LIBRARY_HEADER_BYTES;
   unsigned i;

   for (i = 0; i < lib->entry_count; i++) {
      uint64_t entry = D3D12_PIPELINE_LIBRARY_ENTRY_LENGTH_BYTES +
                       library_entry_body_size(&lib->entries[i]);

      if (entry == UINT64_MAX || total > UINT64_MAX - entry)
         return UINT64_MAX;
      total += entry;
   }
   return total;
}

SIZE_T APIENTRY
d3d12_pipeline_library_calc_serialized_size(
   D3D12DDI_HDEVICE hDevice, D3D12DDI_HPIPELINELIBRARY hLibrary)
{
   struct d3d12_pipeline_library *lib = library_object(hLibrary);
   uint64_t total;

   if (lib == NULL) {
      d3d12_log_once("pfnCalcSerializedLibrarySize", "not a library",
                     "pfnCalcSerializedLibrarySize: invalid argument: library "
                     "handle is %s, device %p, return 0",
                     hLibrary.pDrvPrivate == NULL ? "NULL" : "not a built "
                     "library", hDevice.pDrvPrivate);
      return 0;
   }

   total = library_serialized_size64(lib);
   if (total == UINT64_MAX || total > (uint64_t)SIZE_MAX) {
      d3d12_log_once("pfnCalcSerializedLibrarySize", "size overflow",
                     "pfnCalcSerializedLibrarySize: the library %p with %u "
                     "entr(ies) does not fit into SIZE_T (64-bit byte count "
                     "overflows), device %p, return 0",
                     (void *)lib, lib->entry_count, hDevice.pDrvPrivate);
      return 0;
   }
   return (SIZE_T)total;
}

HRESULT APIENTRY
d3d12_pipeline_library_serialize(D3D12DDI_HDEVICE hDevice,
                                 D3D12DDI_HPIPELINELIBRARY hLibrary,
                                 VOID *pBlob)
{
   struct d3d12_pipeline_library *lib = library_object(hLibrary);
   uint8_t *out = pBlob;
   uint64_t total;
   unsigned i;

   if (lib == NULL) {
      d3d12_log_once("pfnSerializeLibrary", "not a library",
                     "pfnSerializeLibrary: invalid argument: library handle is "
                     "%s, device %p, return E_INVALIDARG (0x%08x)",
                     hLibrary.pDrvPrivate == NULL ? "NULL" : "not a built "
                     "library", hDevice.pDrvPrivate, (unsigned)E_INVALIDARG);
      return E_INVALIDARG;
   }
   if (pBlob == NULL) {
      d3d12_log_once("pfnSerializeLibrary", "blob is NULL",
                     "pfnSerializeLibrary: invalid argument: pBlob is NULL, "
                     "library %p with %u entr(ies), device %p, return "
                     "E_INVALIDARG (0x%08x)",
                     (void *)lib, lib->entry_count, hDevice.pDrvPrivate,
                     (unsigned)E_INVALIDARG);
      return E_INVALIDARG;
   }

   total = library_serialized_size64(lib);
   if (total == UINT64_MAX || total > (uint64_t)SIZE_MAX) {
      d3d12_log_once("pfnSerializeLibrary", "size overflow",
                     "pfnSerializeLibrary: the library %p with %u entr(ies) "
                     "does not fit into SIZE_T, device %p, return E_FAIL "
                     "(0x%08x)",
                     (void *)lib, lib->entry_count, hDevice.pDrvPrivate,
                     (unsigned)E_FAIL);
      return E_FAIL;
   }

   if (d3d12_cache_library_header_write(out, (size_t)total, &lib->compiler,
                                        &lib->device,
                                        lib->entry_count) !=
       D3D12_CACHE_LIBRARY_HEADER_BYTES) {
      d3d12_log_once("pfnSerializeLibrary", "header write",
                     "pfnSerializeLibrary: the %u-byte library header did not "
                     "fit into the %llu-byte blob, library %p, device %p, "
                     "return E_FAIL (0x%08x)",
                     (unsigned)D3D12_CACHE_LIBRARY_HEADER_BYTES,
                     (unsigned long long)total, (void *)lib,
                     hDevice.pDrvPrivate, (unsigned)E_FAIL);
      return E_FAIL;
   }

   out += D3D12_CACHE_LIBRARY_HEADER_BYTES;
   for (i = 0; i < lib->entry_count; i++) {
      const struct d3d12_pipeline_library_entry *entry = &lib->entries[i];
      const uint64_t body_size = library_entry_body_size(entry);
      unsigned s, v, count;

      d3d12_cache_write_u64(out, body_size);
      out += D3D12_PIPELINE_LIBRARY_ENTRY_LENGTH_BYTES;
      {
         uint8_t *const body = out;

         d3d12_cache_write_u32(body + D3D12_PIPELINE_LIBRARY_BODY_OFF_INDEX,
                               entry->pipeline_index);
         d3d12_cache_write_u32(
            body + D3D12_PIPELINE_LIBRARY_BODY_OFF_STAGE_COUNT,
            entry->stage_count);
         d3d12_cache_write_u32(
            body + D3D12_PIPELINE_LIBRARY_BODY_OFF_COMPOSITION,
            entry->composition);
         d3d12_cache_write_u32(
            body + D3D12_PIPELINE_LIBRARY_BODY_OFF_VARIANT_COUNT,
            entry->variant_count);
         out += D3D12_PIPELINE_LIBRARY_BODY_FIXED_BYTES;

         /* 段组成非 0 时，第 5 版链接块写在各阶段之前，字节数已算进 body_size。 */
         if (entry->link != NULL) {
            const unsigned link_bytes = d3d12_cache_link_write_v5(
               entry->link, out,
               (size_t)(body_size - D3D12_PIPELINE_LIBRARY_BODY_FIXED_BYTES));

            out += link_bytes;
         }

         /* 第 0 份：阶段号、保留字、字节数、键与字节。 */
         for (s = 0; s < entry->stage_count; s++) {
            const struct d3d12_pipeline_library_stage *stage =
               &entry->stages[s];

            d3d12_cache_write_u32(
               out + D3D12_PIPELINE_LIBRARY_STAGE_OFF_STAGE, stage->stage);
            d3d12_cache_write_u32(
               out + D3D12_PIPELINE_LIBRARY_STAGE_OFF_RESERVED, 0u);
            d3d12_cache_write_u64(
               out + D3D12_PIPELINE_LIBRARY_STAGE_OFF_PAYLOAD_LENGTH,
               (uint64_t)stage->payload.size);
            memcpy(out + D3D12_PIPELINE_LIBRARY_STAGE_OFF_KEY,
                   stage->key.bytes, D3D12_CACHE_KEY_BYTES);
            if (stage->payload.size != 0)
               memcpy(out + D3D12_PIPELINE_LIBRARY_STAGE_FIXED_BYTES,
                      stage->payload.data, stage->payload.size);
            out += D3D12_PIPELINE_LIBRARY_STAGE_FIXED_BYTES +
                   stage->payload.size;
         }

         /* 第 1 份起：阶段号、变体号、字节数与字节，不重复键。 */
         count = entry->variant_count > 0u ? entry->variant_count - 1u : 0u;
         for (v = 0; v < count; v++) {
            for (s = 0; s < entry->stage_count; s++) {
               const struct d3d12_pipeline_library_variant_record *stage =
                  &entry->variant_stages[v * entry->stage_count + s];

               d3d12_cache_write_u32(
                  out + D3D12_PIPELINE_LIBRARY_VARIANT_STAGE_OFF_STAGE,
                  stage->stage);
               d3d12_cache_write_u32(
                  out + D3D12_PIPELINE_LIBRARY_VARIANT_STAGE_OFF_VARIANT,
                  v + 1u);
               d3d12_cache_write_u64(
                  out + D3D12_PIPELINE_LIBRARY_VARIANT_STAGE_OFF_PAYLOAD_LENGTH,
                  (uint64_t)stage->payload.size);
               if (stage->payload.size != 0)
                  memcpy(out + D3D12_PIPELINE_LIBRARY_VARIANT_STAGE_FIXED_BYTES,
                         stage->payload.data, stage->payload.size);
               out += D3D12_PIPELINE_LIBRARY_VARIANT_STAGE_FIXED_BYTES +
                      stage->payload.size;
            }
         }

         /* 内容写完再算校验和并回填偏移 16：覆盖 [0,16) 与 [24, body_size)。 */
         d3d12_cache_write_u64(
            body + D3D12_PIPELINE_LIBRARY_BODY_OFF_CHECKSUM,
            d3d12_cache_link_entry_checksum(body, (size_t)body_size));
      }
   }

   d3d12_log_verbose("pfnSerializeLibrary: library %p, %u entr(ies), %llu "
                     "bytes written for device %p\n", (void *)lib,
                     lib->entry_count, (unsigned long long)total,
                     hDevice.pDrvPrivate);
   return S_OK;
}

/* ---- 六个表项 ------------------------------------------------------------ */

SIZE_T APIENTRY
d3d12_pipeline_library_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_PIPELINE_LIBRARY_0010 *pArgs)
{
   if (pArgs == NULL) {
      d3d12_log_once("pfnCalcPrivatePipelineLibrarySize", "arguments are NULL",
                     "pfnCalcPrivatePipelineLibrarySize: invalid argument: "
                     "pArgs is NULL, device %p, return 0",
                     hDevice.pDrvPrivate);
      return 0;
   }
   return (SIZE_T)sizeof(struct d3d12_pipeline_library);
}

HRESULT APIENTRY
d3d12_pipeline_library_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_PIPELINE_LIBRARY_0010 *pArgs,
   D3D12DDI_HPIPELINELIBRARY hLibrary)
{
   struct d3d12_pipeline_library *lib = hLibrary.pDrvPrivate;
   struct d3d12_device *dev = hDevice.pDrvPrivate;
   struct d3d12_cache_library_header header;
   enum d3d12_cache_check check;
   char reason[384];
   const char *key = "";
   HRESULT hr;

   if (lib == NULL || pArgs == NULL) {
      d3d12_log_once("pfnCreatePipelineLibrary", "arguments are NULL",
                     "pfnCreatePipelineLibrary: invalid argument: library "
                     "handle is %s, pArgs is %s, device %p, return "
                     "E_INVALIDARG (0x%08x)",
                     lib == NULL ? "NULL" : "valid",
                     pArgs == NULL ? "NULL" : "valid", (void *)dev,
                     (unsigned)E_INVALIDARG);
      return E_INVALIDARG;
   }

   memset(lib, 0, sizeof(*lib));
   if (!library_identity(dev, &lib->compiler, &lib->device, reason,
                         sizeof(reason), &key)) {
      d3d12_log_once("pfnCreatePipelineLibrary", key,
                     "pfnCreatePipelineLibrary: %s; return E_FAIL (0x%08x)",
                     reason, (unsigned)E_FAIL);
      return E_FAIL;
   }
   lib->magic = D3D12_PIPELINE_LIBRARY_MAGIC;

   if (pArgs->pInitialData == NULL || pArgs->InitialDataSize == 0) {
      d3d12_log_verbose("pfnCreatePipelineLibrary: empty library %p built for "
                        "device %p (initial data %s)\n", (void *)lib,
                        (void *)dev, pArgs->pInitialData == NULL ? "NULL" :
                        "size 0");
      return S_OK;
   }

   memset(&header, 0, sizeof(header));
   check = d3d12_cache_library_header_check(
      pArgs->pInitialData, (size_t)pArgs->InitialDataSize, &lib->compiler,
      &lib->device, &header);
   if (check != D3D12_CACHE_CHECK_OK) {
      const uint8_t *p = pArgs->pInitialData;
      const uint64_t size = (uint64_t)pArgs->InitialDataSize;
      char data_magic[16], data_version[16], data_build_id[17];
      uint32_t data_arch = 0, data_gpu_id = 0, data_variant = 0;
      uint32_t data_entries = 0;

      /* 写原因时把数据里读到的取值也写出来（字段与取值都要能对上）：数据可能连
       * 头都放不下，每一项都先按长度判再读。构建串只写前 8 字节的十六进制文本，
       * 应用给的数据里可能是任意字节。 */
      if (size >= 4u) {
         snprintf(data_magic, sizeof(data_magic), "0x%08x",
                  (unsigned)d3d12_cache_read_u32(
                     p + D3D12_CACHE_LIBRARY_HEADER_OFF_MAGIC));
      } else {
         snprintf(data_magic, sizeof(data_magic), "absent");
      }
      if (size >= D3D12_CACHE_LIBRARY_HEADER_OFF_BUILD_ID) {
         snprintf(data_version, sizeof(data_version), "0x%08x",
                  (unsigned)d3d12_cache_read_u32(
                     p + D3D12_CACHE_LIBRARY_HEADER_OFF_VERSION));
      } else {
         snprintf(data_version, sizeof(data_version), "absent");
      }
      if (size >= D3D12_CACHE_LIBRARY_HEADER_BYTES) {
         unsigned i;

         for (i = 0; i < 8u; i++)
            snprintf(data_build_id + i * 2u, sizeof(data_build_id) - i * 2u,
                     "%02x",
                     (unsigned)p[D3D12_CACHE_LIBRARY_HEADER_OFF_BUILD_ID + i]);
         data_arch = d3d12_cache_read_u32(
            p + D3D12_CACHE_LIBRARY_HEADER_OFF_ARCH);
         data_gpu_id = d3d12_cache_read_u32(
            p + D3D12_CACHE_LIBRARY_HEADER_OFF_GPU_ID);
         data_variant = d3d12_cache_read_u32(
            p + D3D12_CACHE_LIBRARY_HEADER_OFF_VARIANT);
         data_entries = d3d12_cache_read_u32(
            p + D3D12_CACHE_LIBRARY_HEADER_OFF_ENTRY_COUNT);
      } else {
         snprintf(data_build_id, sizeof(data_build_id), "absent");
      }

      hr = library_header_hr(check);
      d3d12_log_once("pfnCreatePipelineLibrary", d3d12_cache_check_name(check),
                     "pfnCreatePipelineLibrary: the library header is rejected: "
                     "%s, device %p, initial data %llu bytes; data magic %s, "
                     "version %s, build id %s..., arch %u gpu id 0x%08x variant "
                     "0x%08x, %u entries; expected version 0x%08x, compiler "
                     "build id %s, dxil-spirv %u.%u.%u, arch %u gpu id 0x%08x "
                     "variant 0x%08x, return 0x%08x; the library is not built",
                     d3d12_cache_check_name(check), (void *)dev,
                     (unsigned long long)size, data_magic, data_version,
                     data_build_id, (unsigned)data_arch,
                     (unsigned)data_gpu_id, (unsigned)data_variant,
                     (unsigned)data_entries, (unsigned)D3D12_CACHE_LIBRARY_VERSION,
                     lib->compiler.build_id,
                     (unsigned)lib->compiler.dxil_spirv_version[0],
                     (unsigned)lib->compiler.dxil_spirv_version[1],
                     (unsigned)lib->compiler.dxil_spirv_version[2],
                     (unsigned)lib->device.arch, (unsigned)lib->device.gpu_id,
                     (unsigned)lib->device.variant, (unsigned)hr);
      lib->magic = 0;
      return hr;
   }

   library_read_entries(lib, pArgs->pInitialData,
                        (size_t)pArgs->InitialDataSize, header.entry_count);
   d3d12_log_verbose("pfnCreatePipelineLibrary: library %p built from %llu "
                     "initial bytes: %u of %u declared entr(ies) loaded, "
                     "device %p\n", (void *)lib,
                     (unsigned long long)pArgs->InitialDataSize,
                     lib->entry_count, header.entry_count, (void *)dev);
   return S_OK;
}

VOID APIENTRY
d3d12_pipeline_library_destroy(D3D12DDI_HDEVICE hDevice,
                               D3D12DDI_HPIPELINELIBRARY hLibrary)
{
   struct d3d12_pipeline_library *lib = hLibrary.pDrvPrivate;
   unsigned i, count;

   if (lib == NULL || lib->magic != D3D12_PIPELINE_LIBRARY_MAGIC) {
      d3d12_log_once("pfnDestroyPipelineLibrary", "not a library",
                     "pfnDestroyPipelineLibrary: invalid argument: library "
                     "handle is %s, device %p, nothing is released",
                     lib == NULL ? "NULL" : "not a built library",
                     hDevice.pDrvPrivate);
      return;
   }

   count = lib->entry_count;
   for (i = 0; i < lib->entry_count; i++)
      library_entry_release(&lib->entries[i]);
   free(lib->entries);
   memset(lib, 0, sizeof(*lib));
   d3d12_log_verbose("pfnDestroyPipelineLibrary: library %p released %u "
                     "entr(ies), device %p\n", (void *)lib, count,
                     hDevice.pDrvPrivate);
}

/* 一条建成的图形管线状态的段组成：几何、细分与流输出三位可以同时出现，视图实例
 * 化、深度范围测试补空片元段与网格三位也按段存（视图实例化另存全部变体与视图
 * 比对段；网格走网格系阶段表）。六项取自管线状态的摘要。补空片元段一项的判法与
 * d3d12_pipeline_gfx_get_cache_key 相同：摘要按有像素段建成，而应用没有给像素
 * 着色器（像素段的程序版本为 0）。 */
static unsigned
library_gfx_composition(const struct d3d12_pipeline_gfx_info *info)
{
   const bool has_stream_output = info->stream_output_items != 0u;
   const bool view_instancing = info->view_instancing.view_count != 0u;
   const bool depth_bounds_empty_pixel =
      info->has_pixel && info->pixel_program_version == 0u;
   unsigned composition = 0;

   if (info->has_geometry)
      composition |= D3D12_PIPELINE_LIBRARY_COMPOSITION_GEOMETRY;
   if (info->has_tessellation)
      composition |= D3D12_PIPELINE_LIBRARY_COMPOSITION_TESSELLATION;
   if (has_stream_output)
      composition |= D3D12_PIPELINE_LIBRARY_COMPOSITION_STREAM_OUTPUT;
   if (view_instancing)
      composition |= D3D12_PIPELINE_LIBRARY_COMPOSITION_VIEW_INSTANCING;
   if (depth_bounds_empty_pixel)
      composition |= D3D12_PIPELINE_LIBRARY_COMPOSITION_DEPTH_BOUNDS_EMPTY_PIXEL;
   if (info->has_mesh)
      composition |= D3D12_PIPELINE_LIBRARY_COMPOSITION_MESH;
   return composition;
}

/* 阶段名的文本（与期望值脚本第 4 节的阶段表同一套名字）。 */
static const char *
library_stage_name(unsigned stage)
{
   switch (stage) {
   case D3D12_GFX_SHADER_VERTEX:
      return "vertex";
   case D3D12_GFX_SHADER_HULL:
      return "hull";
   case D3D12_GFX_SHADER_DOMAIN:
      return "domain";
   case D3D12_GFX_SHADER_GEOMETRY:
      return "geometry";
   case D3D12_GFX_SHADER_PIXEL:
      return "pixel";
   case D3D12_GFX_SHADER_MESH:
      return "mesh";
   case D3D12_GFX_SHADER_TASK:
      return "amplification";
   default:
      return "unknown";
   }
}

/* 阶段名以 + 相接写成 "vertex+hull+domain+geometry+pixel" 一类文本，供存入行与
 * 读入行使用。 */
static void
library_stage_names(char *out, size_t size, const unsigned *stages,
                    unsigned count)
{
   size_t used = 0;
   unsigned i;

   if (size == 0)
      return;
   out[0] = '\0';
   for (i = 0; i < count && i < D3D12_PIPELINE_LIBRARY_MAX_STAGES; i++) {
      int written = i == 0 ?
                       snprintf(out + used, size - used, "%s",
                                library_stage_name(stages[i])) :
                       snprintf(out + used, size - used, "+%s",
                                library_stage_name(stages[i]));

      if (written < 0 || (size_t)written >= size - used)
         break;
      used += (size_t)written;
   }
}

/* 从一条管线状态取各阶段的键与序列化字节：计算一段；图形按阶段表最多五段（顶点
 * 系或网格系）与一块链接块，视图实例化按实际编出的份数取各份的各段。失败时把原因
 * 写进 reason，已序列化的阶段由调用方释放。 */
static bool
library_entry_from_pso(struct d3d12_device *dev, void *pso,
                       struct d3d12_pipeline_library_entry *entry,
                       char *reason, size_t reason_size, const char **key)
{
   struct d3d12_pipeline_info compute_info;
   struct d3d12_pipeline_gfx_info gfx_info;
   unsigned v, s, count, variants;
   bool is_compute = false;

   memset(&compute_info, 0, sizeof(compute_info));
   memset(&gfx_info, 0, sizeof(gfx_info));

   if (d3d12_pipeline_get_info((const struct d3d12_pipeline *)pso,
                               &compute_info)) {
      is_compute = true;
      entry->stage_count = 1;
      entry->variant_count = 1;
      entry->stages[0].stage = D3D12_CACHE_STAGE_NONE;
      if (!d3d12_pipeline_get_cache_key((const struct d3d12_pipeline *)pso,
                                        &entry->stages[0].key)) {
         *key = "no compute key";
         snprintf(reason, reason_size,
                  "the compute pipeline state %p carries no cache key", pso);
         return false;
      }
      if (d3d12_pipeline_get_shader((const struct d3d12_pipeline *)pso) ==
          NULL) {
         *key = "no compute shader";
         snprintf(reason, reason_size,
                  "the compute pipeline state %p carries no shader", pso);
         return false;
      }
   } else if (d3d12_pipeline_gfx_get_info(pso, &gfx_info)) {
      unsigned table[D3D12_PIPELINE_LIBRARY_MAX_STAGES];
      const unsigned composition = library_gfx_composition(&gfx_info);
      const bool view_instancing = gfx_info.view_instancing.view_count != 0u;

      entry->composition = composition;
      entry->variant_count =
         view_instancing ? gfx_info.view_instancing_variants : 1u;
      if (entry->variant_count < 1u ||
          entry->variant_count > D3D12_PIPELINE_LIBRARY_MAX_VARIANTS) {
         *key = "variant count";
         snprintf(reason, reason_size,
                  "the graphics pipeline state %p has %u variant(s) with stage "
                  "composition 0x%x, the library stores 1 to %u",
                  pso, entry->variant_count, composition,
                  (unsigned)D3D12_PIPELINE_LIBRARY_MAX_VARIANTS);
         return false;
      }

      /* 阶段表按段组成、有无放大段与有无像素段得出（网格系是 [放大 14]、
       * 网格 13、[像素 0]）。 */
      count = d3d12_cache_library_stage_table_v5(
         composition, gfx_info.has_amplification, gfx_info.has_pixel, table);
      if (count == 0u) {
         *key = "stage table";
         snprintf(reason, reason_size,
                  "the graphics pipeline state %p cannot take a stage table for "
                  "stage composition 0x%x (amplification %u, pixel %u)",
                  pso, composition, gfx_info.has_amplification ? 1u : 0u,
                  gfx_info.has_pixel ? 1u : 0u);
         return false;
      }
      entry->stage_count = count;
      for (s = 0; s < count; s++) {
         if (!d3d12_pipeline_gfx_get_library_key(pso, table[s],
                                                &entry->stages[s].key)) {
            *key = "no stage key";
            snprintf(reason, reason_size,
                     "the graphics pipeline state %p carries no library key for "
                     "stage %u (%s), stage composition 0x%x",
                     pso, table[s], library_stage_name(table[s]), composition);
            return false;
         }
         if (d3d12_pipeline_gfx_get_stage_shader_variant(pso, 0, table[s]) ==
             NULL) {
            *key = "no stage shader";
            snprintf(reason, reason_size,
                     "the graphics pipeline state %p carries no shader object "
                     "for stage %u (%s) of variant 0, stage composition 0x%x",
                     pso, table[s], library_stage_name(table[s]), composition);
            return false;
         }
         entry->stages[s].stage = table[s];
      }

      /* 段组成非 0 时链接块记拓扑类型、流输出表与视图实例化段（比对字段）和各段
       * 只有翻译才得到的派生状态。 */
      if (composition != 0u) {
         entry->link = malloc(sizeof(*entry->link));
         if (entry->link == NULL) {
            *key = "entry buffer";
            snprintf(reason, reason_size,
                     "the graphics pipeline state %p cannot allocate %zu bytes "
                     "for the link block of stage composition 0x%x",
                     pso, sizeof(*entry->link), composition);
            return false;
         }
         if (!d3d12_pipeline_gfx_get_link(pso, entry->link)) {
            *key = "no link record";
            snprintf(reason, reason_size,
                     "the graphics pipeline state %p carries no link record "
                     "for stage composition 0x%x", pso, composition);
            free(entry->link);
            entry->link = NULL;
            return false;
         }
         /* 条目头的变体数必须等于链接块算出的实际份数，否则读库第 6 步会丢弃
          * 自己写出的条目。 */
         variants = d3d12_cache_link_view_variants(entry->link);
         if (variants != entry->variant_count) {
            *key = "variant count";
            snprintf(reason, reason_size,
                     "the graphics pipeline state %p holds %u variant(s) while "
                     "its view segment gives %u, stage composition 0x%x",
                     pso, entry->variant_count, variants, composition);
            free(entry->link);
            entry->link = NULL;
            return false;
         }
      }

      /* 第 1 份起各段的记录，按份序、阶段表次序分配。 */
      if (entry->variant_count > 1u) {
         const unsigned extra = (entry->variant_count - 1u) * count;

         entry->variant_stages = calloc((size_t)extra,
                                        sizeof(*entry->variant_stages));
         if (entry->variant_stages == NULL) {
            *key = "entry buffer";
            snprintf(reason, reason_size,
                     "the graphics pipeline state %p cannot allocate %u variant "
                     "stage records (%u variants × %u stages)",
                     pso, extra, entry->variant_count, count);
            return false;
         }
         for (v = 1; v < entry->variant_count; v++) {
            for (s = 0; s < count; s++) {
               const unsigned index = (v - 1u) * count + s;

               if (d3d12_pipeline_gfx_get_stage_shader_variant(pso, v,
                                                               table[s]) ==
                   NULL) {
                  *key = "no stage shader";
                  snprintf(reason, reason_size,
                           "the graphics pipeline state %p carries no shader "
                           "object for stage %u (%s) of variant %u, stage "
                           "composition 0x%x",
                           pso, table[s], library_stage_name(table[s]), v,
                           composition);
                  return false;
               }
               entry->variant_stages[index].stage = table[s];
            }
         }
      }
   } else {
      *key = "not a pipeline state";
      snprintf(reason, reason_size,
               "the handle %p is not a built compute or graphics pipeline "
               "state", pso);
      return false;
   }

   /* 各份各段各自序列化一次（与着色器缓存同一条路径与同一个上限）。 */
   for (v = 0; v < entry->variant_count; v++) {
      for (s = 0; s < entry->stage_count; s++) {
         const unsigned stage = entry->stages[s].stage;
         struct blob *payload =
            v == 0 ? &entry->stages[s].payload :
                     &entry->variant_stages[(v - 1u) * entry->stage_count + s]
                         .payload;
         void *shader;
         int32_t result;

         if (is_compute)
            shader = d3d12_pipeline_get_shader(
               (const struct d3d12_pipeline *)pso);
         else if (v == 0)
            shader = d3d12_pipeline_gfx_get_stage_shader(pso, stage);
         else
            shader = d3d12_pipeline_gfx_get_stage_shader_variant(pso, v, stage);

         blob_init(payload);
         if (dev->logical_device == NULL) {
            *key = "no PanVK logical device";
            snprintf(reason, reason_size,
                     "device %p has no PanVK logical device, the shader %p of "
                     "stage %u (variant %u) cannot be serialized", (void *)dev,
                     shader, stage, v);
            return false;
         }
#ifdef D3D12_WITH_PANVK_DEVICE
         result = panvk_d3d12_shader_serialize(dev->logical_device, shader,
                                               payload);
#else
         result = 1; /* 本档没有 PanVK 一侧，与序列化失败同样处理 */
#endif
         if (result != 0 || payload->size == 0) {
            *key = "serialize failed";
#ifdef D3D12_WITH_PANVK_DEVICE
            snprintf(reason, reason_size,
                     "the shader %p of stage %u (variant %u) did not serialize "
                     "(VkResult %d, %zu bytes), device %p", shader, stage, v,
                     (int)result, payload->size, (void *)dev);
#else
            snprintf(reason, reason_size,
                     "this build has no PanVK device backend (the DLL links no "
                     "Vulkan driver), the shader %p of stage %u (variant %u) "
                     "cannot be serialized, device %p", shader, stage, v,
                     (void *)dev);
#endif
            return false;
         }
         if (payload->size > D3D12_PIPELINE_LIBRARY_MAX_PAYLOAD_BYTES) {
            *key = "payload too large";
            snprintf(reason, reason_size,
                     "the shader %p of stage %u (variant %u) serialized to %zu "
                     "bytes, the limit is %u bytes, device %p", shader, stage,
                     v, payload->size,
                     (unsigned)D3D12_PIPELINE_LIBRARY_MAX_PAYLOAD_BYTES,
                     (void *)dev);
            return false;
         }
      }
   }
   return true;
}

HRESULT APIENTRY
d3d12_pipeline_library_add_pipeline_state(
   D3D12DDI_HDEVICE hDevice, D3D12DDI_HPIPELINELIBRARY hLibrary,
   D3D12DDI_HPIPELINESTATE hPipelineState, UINT PipelineIndex)
{
   struct d3d12_pipeline_library *lib = library_object(hLibrary);
   struct d3d12_device *dev = hDevice.pDrvPrivate;
   void *pso = hPipelineState.pDrvPrivate;
   struct d3d12_pipeline_library_entry entry;
   struct d3d12_pipeline_library_entry *stored;
   char reason[384];
   const char *key = "";
   unsigned i;

   memset(&entry, 0, sizeof(entry));
   reason[0] = '\0';

   if (lib == NULL || dev == NULL || pso == NULL) {
      d3d12_log_once("pfnAddPipelineStateToLibrary", "arguments are NULL",
                     "pfnAddPipelineStateToLibrary: invalid argument: library "
                     "is %s, device is %s, pipeline state handle is %s, "
                     "PipelineIndex %u, return E_INVALIDARG (0x%08x)",
                     lib == NULL ? "NULL or not built" : "valid",
                     dev == NULL ? "NULL" : "valid",
                     pso == NULL ? "NULL" : "valid", (unsigned)PipelineIndex,
                     (unsigned)E_INVALIDARG);
      return E_INVALIDARG;
   }

   if (library_entry_find(lib, PipelineIndex) != NULL) {
      d3d12_log_once("pfnAddPipelineStateToLibrary", "duplicate index",
                     "pfnAddPipelineStateToLibrary: PipelineIndex %u is already "
                     "in the library %p (%u entr(ies)), device %p; the existing "
                     "entry is kept, return E_INVALIDARG (0x%08x)",
                     (unsigned)PipelineIndex, (void *)lib, lib->entry_count,
                     (void *)dev, (unsigned)E_INVALIDARG);
      return E_INVALIDARG;
   }

   if (!library_entry_from_pso(dev, pso, &entry, reason, sizeof(reason), &key)) {
      HRESULT hr = E_FAIL;

      d3d12_log_once("pfnAddPipelineStateToLibrary", key,
                     "pfnAddPipelineStateToLibrary: %s; PipelineIndex %u, "
                     "library %p, device %p, nothing is stored, return E_FAIL "
                     "(0x%08x)",
                     reason, (unsigned)PipelineIndex, (void *)lib, (void *)dev,
                     (unsigned)hr);
      library_entry_release(&entry);
      return hr;
   }

   stored = library_entry_insert(lib, PipelineIndex);
   if (stored == NULL) {
      d3d12_log_once("pfnAddPipelineStateToLibrary", "entry table",
                     "pfnAddPipelineStateToLibrary: PipelineIndex %u does not "
                     "fit into the entry table of library %p (%u entr(ies), the "
                     "limit is %u), device %p, nothing is stored, return "
                     "E_OUTOFMEMORY (0x%08x)",
                     (unsigned)PipelineIndex, (void *)lib, lib->entry_count,
                     (unsigned)D3D12_CACHE_LIBRARY_MAX_ENTRIES, (void *)dev,
                     (unsigned)E_OUTOFMEMORY);
      library_entry_release(&entry);
      return E_OUTOFMEMORY;
   }
   *stored = entry;
   /* 条目表按 PipelineIndex 排序，保存时按这个下标写一份（entry 里的那一项由插入
    * 函数填，这里覆盖成同一个值，避免两处不一致）。 */
   stored->pipeline_index = PipelineIndex;

   /* 段组成非 0 的按段条目：段组成、阶段名、链接块、流输出表项数与变体数。同一
    * 段组成只写第一次。段组成为 0 的两段条目不写这一行（行为与第 4 版相同）。 */
   if (entry.composition != 0u) {
      unsigned stages[D3D12_PIPELINE_LIBRARY_MAX_STAGES];
      char names[64], log_key[32];

      for (i = 0; i < entry.stage_count; i++)
         stages[i] = entry.stages[i].stage;
      library_stage_names(names, sizeof(names), stages, entry.stage_count);
      snprintf(log_key, sizeof(log_key), "stored by stage 0x%x",
               entry.composition);
      d3d12_log_once(
         "pfnAddPipelineStateToLibrary", log_key,
         "pfnAddPipelineStateToLibrary: the graphics pipeline state %p is "
         "stored by stage with stage composition 0x%x: %u stages (%s), a "
         "%u-byte link block, %u stream output item(s), %u variant(s)",
         pso, entry.composition, entry.stage_count, names,
         entry.link != NULL ? d3d12_cache_link_bytes_v5(entry.link) : 0u,
         entry.link != NULL ? entry.link->so_item_count : 0u,
         entry.variant_count);
   }

   {
      size_t payload_total = 0;

      for (i = 0; i < entry.stage_count; i++)
         payload_total += entry.stages[i].payload.size;
      d3d12_log_first(
         "pfnAddPipelineStateToLibrary", "entry added",
         "pfnAddPipelineStateToLibrary: pipeline state %p stored as "
         "PipelineIndex %u in library %p: %u stage(s), stage composition 0x%x, "
         "%u variant(s), %zu serialized byte(s) in the first variant (keys %u "
         "bytes each), a %u-byte link block, device %p",
         pso, (unsigned)PipelineIndex, (void *)lib, entry.stage_count,
         entry.composition, entry.variant_count, payload_total,
         (unsigned)D3D12_CACHE_KEY_BYTES,
         entry.link != NULL ? d3d12_cache_link_bytes_v5(entry.link) : 0u,
         (void *)dev);
   }
   return S_OK;
}

/* ---- 只读接口 ------------------------------------------------------------ */

unsigned
d3d12_pipeline_library_entry_count(
   const struct d3d12_pipeline_library *library)
{
   return library != NULL && library->magic == D3D12_PIPELINE_LIBRARY_MAGIC ?
             library->entry_count : 0u;
}

bool
d3d12_pipeline_library_get_entry(
   const struct d3d12_pipeline_library *library, UINT pipeline_index,
   struct d3d12_pipeline_library_entry_info *out)
{
   const struct d3d12_pipeline_library_entry *entry;
   unsigned i;

   if (library == NULL || library->magic != D3D12_PIPELINE_LIBRARY_MAGIC ||
       out == NULL)
      return false;

   entry = library_entry_find(library, pipeline_index);
   if (entry == NULL)
      return false;

   memset(out, 0, sizeof(*out));
   out->pipeline_index = entry->pipeline_index;
   out->stage_count = entry->stage_count;
   out->composition = entry->composition;
   out->variant_count = entry->variant_count;
   out->link = entry->link;
   for (i = 0; i < entry->stage_count &&
                i < D3D12_PIPELINE_LIBRARY_MAX_STAGES;
        i++) {
      out->stages[i].stage = entry->stages[i].stage;
      out->stages[i].key = &entry->stages[i].key;
      out->stages[i].data = entry->stages[i].payload.data;
      out->stages[i].size = entry->stages[i].payload.size;
   }
   return true;
}

bool
d3d12_pipeline_library_get_variant_stage(
   const struct d3d12_pipeline_library *library, UINT pipeline_index,
   unsigned variant, unsigned index,
   struct d3d12_pipeline_library_variant_stage *out)
{
   const struct d3d12_pipeline_library_entry *entry;

   if (library == NULL || library->magic != D3D12_PIPELINE_LIBRARY_MAGIC ||
       out == NULL)
      return false;
   entry = library_entry_find(library, pipeline_index);
   if (entry == NULL || index >= entry->stage_count ||
       variant >= entry->variant_count)
      return false;

   memset(out, 0, sizeof(*out));
   if (variant == 0u) {
      out->stage = entry->stages[index].stage;
      out->data = entry->stages[index].payload.data;
      out->size = entry->stages[index].payload.size;
   } else {
      const struct d3d12_pipeline_library_variant_record *stage =
         &entry->variant_stages[(variant - 1u) * entry->stage_count + index];

      out->stage = stage->stage;
      out->data = stage->payload.data;
      out->size = stage->payload.size;
   }
   return true;
}
