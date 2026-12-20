/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-GTS-SO
 */

/*
 * 流输出规则头（header-only 纯函数，模块文档
 * rk3588gpu-win/docs/d3d12/gs-tess-so/stream-output/）：流输出声明的校验、声明到流输出
 * 表的换算、图形管线状态三个着色器句柄到源阶段的路由，以及 RasterizedStream 的
 * 两个读法。
 *
 * DDI 交来的是"寄存器 + 掩码"，不带语义名：一条声明是流号、缓冲槽、寄存器号与
 * 4 位掩码 [SDK: um/d3d12umddi.h]，源阶段的输出签名条目同样是系统值、
 * 寄存器、掩码与流号 [SDK: um/d3d12umddi.h]。流输出表把一条声明换成
 * 一个或多个"缓冲、字节偏移、流号、目标、位置号或系统值下标、第一个分量、分量
 * 个数"，PanVK 一侧据此建 nir_xfb_info。不走 dxil-spirv 的流输出回调：回调只按
 * 语义名工作，而运行时交来的 DXIL 程序从程序头开始、不带签名部件。
 *
 * 用法（建管线状态时）：
 *   1. d3d12_so_route：在顶点、几何、域三个句柄里找带流输出的着色器对象，定源阶段
 *      与取字节码的句柄。
 *   2. d3d12_so_validate：按 D3D11.3 功能规范的声明规则校验 [参考:
 *      ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm:13026-13075]。
 *   3. d3d12_so_plan_build：校验通过后算表，交编译。
 * 建带流输出的着色器对象时只复制声明、不校验：合法的声明一律要建成，建管线状态
 * 失败时运行时会移除设备。
 *
 * 本头不读系统、不写日志、不分配内存：拒绝的原因由调用方按 d3d12_so_reject 写。
 */

#ifndef D3D12_SO_RULES_H
#define D3D12_SO_RULES_H

#include "d3d12_shader.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- D3D 的流输出上限 ------------------------------------------------------ */

/* WDK um/d3d12umddi.h按 const UINT 给出这几个流输出常量。
 * 那一段在 d3d12_adapter.h 里被 _D3D12_CONSTANTS 守卫整体关掉（C 的全局 const
 * 在两个编译单元各定义一份会报重复符号），本头因此按数值重写一份并在此钉住
 * 取值。 */
#define D3D12_SO_MAX_STREAMS 4u             /* D3D12_SO_STREAM_COUNT */
#define D3D12_SO_MAX_BUFFERS 4u             /* D3D12_SO_BUFFER_SLOT_COUNT */
#define D3D12_SO_MAX_STRIDE_BYTES 2048u     /* D3D12_SO_BUFFER_MAX_STRIDE_IN_BYTES */
#define D3D12_SO_MAX_WINDOW_BYTES 512u      /* D3D12_SO_BUFFER_MAX_WRITE_WINDOW_IN_BYTES */
#define D3D12_SO_MAX_STREAM_COMPONENTS 128u /* D3D12_SO_OUTPUT_COMPONENT_COUNT */
#define D3D12_SO_GAP_REGISTER 0xFFFFFFFFu   /* D3D12_SO_DDI_REGISTER_INDEX_DENOTING_GAP */
#define D3D12_SO_NO_RASTERIZED 0xFFFFFFFFu  /* D3D12_SO_NO_RASTERIZED_STREAM */

_Static_assert(D3D12_SO_MAX_STREAMS == 4u, "D3D12_SO_STREAM_COUNT is 4");
_Static_assert(D3D12_SO_MAX_BUFFERS == 4u, "D3D12_SO_BUFFER_SLOT_COUNT is 4");
_Static_assert(D3D12_SO_MAX_STRIDE_BYTES == 2048u,
               "D3D12_SO_BUFFER_MAX_STRIDE_IN_BYTES is 2048");
_Static_assert(D3D12_SO_MAX_WINDOW_BYTES == 512u,
               "D3D12_SO_BUFFER_MAX_WRITE_WINDOW_IN_BYTES is 512");
_Static_assert(D3D12_SO_MAX_STREAM_COMPONENTS == 128u,
               "D3D12_SO_OUTPUT_COMPONENT_COUNT is 128");
_Static_assert(D3D12_SO_GAP_REGISTER == 0xFFFFFFFFu &&
                  D3D12_SO_NO_RASTERIZED == 0xFFFFFFFFu,
               "the gap register index and the no-rasterized-stream value are all ones");

/* 一条声明最宽 4 个分量，四条流各 128 个分量：声明条数与流输出表的项数都以
 * 512 为上限（表里一项至少占一个分量，同一分量在一条流内不能写两次）。 */
#define D3D12_SO_MAX_ENTRIES                                                   \
   (D3D12_SO_MAX_STREAMS * D3D12_SO_MAX_STREAM_COMPONENTS)

_Static_assert(D3D12_SO_MAX_ENTRIES == 512u,
               "at most 512 declarations and 512 table items");

/* ---- 系统值与阶段 ---------------------------------------------------------- */

/* 签名条目的系统值（D3D10_SB_NAME，WDK um/d3d12TokenizedProgramFormat.hpp 第
 * 2148～2160 行）。其余取值（顶点号 6、实例号 8、朝向 9、采样号 10、细分因子
 * 11～22、像素输出 64 起）不能从流输出捕获。 */
#define D3D12_SO_SV_USER 0u        /* 普通输出，按位置号 */
#define D3D12_SO_SV_POSITION 1u
#define D3D12_SO_SV_CLIP_DISTANCE 2u
#define D3D12_SO_SV_CULL_DISTANCE 3u
#define D3D12_SO_SV_LAYER 4u       /* D3D10_SB_NAME_RENDER_TARGET_ARRAY_INDEX */
#define D3D12_SO_SV_VIEWPORT 5u    /* D3D10_SB_NAME_VIEWPORT_ARRAY_INDEX */
#define D3D12_SO_SV_PRIMITIVE_ID 7u

/* 流输出加在哪一段。取值等于程序头里的着色器种类
 * （1 顶点、2 几何、4 域），第 4 条的路由与管线状态据此填管线。 */
enum d3d12_so_stage {
   D3D12_SO_STAGE_VERTEX = 1,
   D3D12_SO_STAGE_GEOMETRY = 2,
   D3D12_SO_STAGE_DOMAIN = 4,
   D3D12_SO_STAGE_NO_PROGRAM = D3D12_SHADER_KIND_NO_PROGRAM,
};

/* 流输出表一项的目标：普通输出按位置号、位置与三个标量系统值按固定槽，裁剪与
 * 剔除距离按合并数组的下标。 */
enum d3d12_so_target {
   D3D12_SO_TARGET_GENERIC = 0,
   D3D12_SO_TARGET_POSITION,
   D3D12_SO_TARGET_CLIP_DISTANCE,
   D3D12_SO_TARGET_CULL_DISTANCE,
   D3D12_SO_TARGET_LAYER,
   D3D12_SO_TARGET_VIEWPORT,
   D3D12_SO_TARGET_PRIMITIVE_ID,
};

/* ---- 输入 ------------------------------------------------------------------ */

/* 一份流输出声明，由带流输出的着色器对象填（建对象时只复制、不校验）。字段与
 * D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 的同名成员同值
 * [SDK: um/d3d12umddi.h]；步长数组只取前四个（NumStrides 原值另
 * 记，超过 4 时按不合法拒）。 */
struct d3d12_so_desc {
   const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *entries; /* pOutputStreamDecl */
   unsigned entry_count;                                       /* NumEntries */
   uint32_t strides[D3D12_SO_MAX_BUFFERS];                     /* BufferStridesInBytes */
   unsigned stride_count;                                      /* NumStrides */
   uint32_t rasterized_stream;                                 /* RasterizedStream */
};

/* 内部设备的变换反馈能力，取自图形能力（VkPhysicalDeviceTransformFeedbackPropertiesEXT
 * 与两个特性的启用结果）。上限为 0 表示设备报得更小：合法声明用到的流、缓冲与
 * 步长超出时按能力不足返回 E_NOTIMPL。 */
struct d3d12_so_limits {
   bool transform_feedback;         /* 内部设备启用了 transformFeedback */
   bool geometry_streams;           /* 内部设备启用了 geometryStreams */
   bool rasterization_stream_select; /* 内部设备能选光栅化的流 */
   unsigned max_streams;
   unsigned max_buffers;
   uint32_t max_buffer_data_size;   /* 每个顶点写进一个缓冲的字节数上限 */
   uint32_t max_stream_data_size;   /* 每个顶点写进一条流的字节数上限 */
   uint32_t max_buffer_data_stride;
};

/* 拒绝的原因：字段名、条目号（缓冲与流的问题记槽号或流号）与该字段的取值。
 * why 是英文短语，调用方直接写进日志行。能力不足一项的 field 写能力名（例如
 * transformFeedback），value 记 0、entry 记 0。 */
struct d3d12_so_reject {
   const char *why;
   const char *field;
   unsigned entry;
   unsigned value;
};

/* ---- 流输出表 -------------------------------------------------------------- */

/* 表的一项。offset 从缓冲起点算，是这条声明写到该缓冲的位置；index 是普通输出
 * 的位置号（几何段已加该流的行偏移），或裁剪与剔除距离在合并数组里的下标
 * （剔除排在裁剪之后），其余目标记 0；first_component 与 count 是分量段。 */
struct d3d12_so_plan_item {
   uint32_t offset;               /* 缓冲内字节偏移 */
   uint16_t index;                /* 位置号，或裁剪与剔除的合并下标 */
   uint8_t buffer;                /* 缓冲槽 0～3 */
   uint8_t stream;                /* 流号 0～3 */
   enum d3d12_so_target target;
   uint8_t first_component;       /* 槽内第一个分量 0～3 */
   uint8_t count;                 /* 分量个数 1～4 */
};

/* 流输出表。调用方提供结构，本头不分配：项数最多 512，四个步长按字节，裁剪与
 * 剔除的个数供 PanVK 一侧核对 nir 的裁剪与剔除距离数组大小。 */
struct d3d12_so_plan {
   unsigned count;
   struct d3d12_so_plan_item items[D3D12_SO_MAX_ENTRIES];
   uint32_t strides[D3D12_SO_MAX_BUFFERS];
   unsigned clip_count;
   unsigned cull_count;
};

/* ---- 管线状态的路由 -------------------------------------------------------- */

/* in[] 的三个位置：0 顶点、1 几何、2 域。 */
enum d3d12_so_carrier {
   D3D12_SO_CARRIER_NONE = -1,
   D3D12_SO_CARRIER_VERTEX = 0,
   D3D12_SO_CARRIER_GEOMETRY = 1,
   D3D12_SO_CARRIER_DOMAIN = 2,
   D3D12_SO_CARRIER_GEOMETRY_NULL,
};

struct d3d12_so_route_input {
   bool present;                 /* 句柄非空 */
   bool stream_output;           /* 对象带流输出声明（d3d12_shader_get_stream_output 回真） */
   enum d3d12_so_stage stage;    /* 对象的种类 */
   uint64_t code_hash;           /* 对象的 ShaderCodeHash */
};

struct d3d12_so_route_result {
   enum d3d12_so_stage stage;    /* 流输出加在哪一段；没有流输出时记 0 */
   enum d3d12_so_carrier carrier; /* 取声明的句柄；gs-null 的程序取源阶段自己的句柄 */
   bool hash_mismatch;           /* 要写一行"两个句柄的哈希不同"的原因 */
   const char *why;              /* 拒绝原因；接受时为 NULL */
};

/* ---- 小工具 ---------------------------------------------------------------- */

/* 4 位掩码里的分量个数。 */
static inline unsigned
d3d12_so_mask_components(uint32_t mask)
{
   unsigned n = 0, c;

   for (c = 0; c < 4; c++)
      n += (mask >> c) & 1u;
   return n;
}

/* 4 位掩码的最低位置号。掩码为 0 时返回 0（校验先拒 0）。 */
static inline unsigned
d3d12_so_mask_low_bit(uint32_t mask)
{
   unsigned c;

   for (c = 0; c < 4; c++) {
      if ((mask >> c) & 1u)
         return c;
   }
   return 0;
}

/* 掩码是不是一段连续的分量（.x、.xy、.xyz、.xyzw 或其中一段，例如 .yzw）。
 * 规范要求声明的掩码"cannot have gaps between components"
 * [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm:13051-13058]。 */
static inline bool
d3d12_so_mask_contiguous(uint32_t mask)
{
   unsigned c, last = 0;
   bool seen = false;

   for (c = 0; c < 4; c++) {
      if (!((mask >> c) & 1u))
         continue;
      if (seen && c != last + 1)
         return false;
      last = c;
      seen = true;
   }
   return seen;
}

/* 写一个缓冲的流号位图（位号即流号）。间隔条目（寄存器号为 0xffffffff）只推进
 * 偏移、不写数据，不计入。 */
static inline uint32_t
d3d12_so_buffer_streams(const struct d3d12_so_desc *desc, unsigned slot)
{
   uint32_t streams = 0;
   unsigned i;

   for (i = 0; i < desc->entry_count; i++) {
      const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *entry = &desc->entries[i];

      if (entry->OutputSlot != slot ||
          entry->RegisterIndex == D3D12_SO_GAP_REGISTER)
         continue;
      if (entry->Stream < D3D12_SO_MAX_STREAMS)
         streams |= 1u << entry->Stream;
   }
   return streams;
}

/* 一个缓冲每个顶点写到的末尾偏移（字节，含间隔条目占的宽度）。 */
static inline uint32_t
d3d12_so_buffer_bytes(const struct d3d12_so_desc *desc, unsigned slot)
{
   uint32_t bytes = 0;
   unsigned i;

   for (i = 0; i < desc->entry_count; i++) {
      const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *entry = &desc->entries[i];

      if (entry->OutputSlot != slot)
         continue;
      bytes += 4u * d3d12_so_mask_components((uint32_t)entry->RegisterMask & 0xFu);
   }
   return bytes;
}

/* 一条流每个顶点写出的字节数（含间隔条目占的宽度）。 */
static inline uint32_t
d3d12_so_stream_bytes(const struct d3d12_so_desc *desc, unsigned stream)
{
   uint32_t bytes = 0;
   unsigned i;

   for (i = 0; i < desc->entry_count; i++) {
      const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *entry = &desc->entries[i];

      if (entry->Stream != stream)
         continue;
      bytes += 4u * d3d12_so_mask_components((uint32_t)entry->RegisterMask & 0xFu);
   }
   return bytes;
}

/* 记一次拒绝。rej 可以为空：只需要判定、不写日志的调用方传空。 */
static inline void
d3d12_so_reject(struct d3d12_so_reject *rej, const char *why, const char *field,
                unsigned entry, unsigned value)
{
   if (rej == NULL)
      return;
   rej->why = why;
   rej->field = field;
   rej->entry = entry;
   rej->value = value;
}

/* ---- 校验 ------------------------------------------------------------------ */

/* 校验一份流输出声明。sig 与 sig_count 是源阶段的输出签名（D3D12DDIARG_SIGNATURE_ENTRY_0012），
 * limits 是内部设备的变换反馈能力。合格返回 S_OK；拒绝时填 rej 并返回 E_INVALIDARG
 * （声明不合法）或 E_NOTIMPL（能力不足）。判定次序：
 *
 *   1. 内部设备没启用变换反馈：E_NOTIMPL。
 *   2. NumEntries 大于 512、NumStrides 大于 4、声明指针为空而条数不为 0。
 *   3. RasterizedStream 不是 0～3 也不是 0xffffffff；要求选流而设备不能选流。
 *   4. 逐条（第一处不合格即停）：流号 0～3；不是几何段时流号必须为 0；流号不为 0
 *      而设备不报 geometryStreams；缓冲槽 0～3；掩码非 0、不高出低 4 位、连续；
 *      间隔条目的掩码只有 .x、.xy、.xyz、.xyzw；非间隔条目的寄存器在该流的输出
 *      签名里有条目、掩码是这些条目掩码之并的子集；同一流内同一寄存器的分量不
 *      重叠；系统值能捕获（层号与视口号一个分量、图元号只在几何段且一个分量）。
 *   5. 逐缓冲：只由一条流写；被写的槽有步长、步长非 0、是 4 的倍数、不超过 2048；
 *      按声明写到的末尾偏移不超过步长；每个顶点写进缓冲的字节数不超过 512 与设备
 *      报的上限。
 *   6. 逐流：每个顶点写出的字节数不超过设备报的上限。
 *
 * 拒绝行由调用方写：字段、条目号与取值取自 rej；步长与末尾偏移两条原因行要同时
 * 写出两个数时，调用方可按 d3d12_so_buffer_bytes 取末尾偏移。偏移与字节数按
 * 32 位累加：声明最多 512 条、每条最多 16 字节，末尾偏移不超过 8192，不会回绕。 */
static inline HRESULT
d3d12_so_validate(const struct d3d12_so_desc *desc, enum d3d12_so_stage stage,
                  const D3D12DDIARG_SIGNATURE_ENTRY_0012 *sig, unsigned sig_count,
                  const struct d3d12_so_limits *limits, struct d3d12_so_reject *rej)
{
   unsigned b, i, j, s;

   if (!limits->transform_feedback) {
      d3d12_so_reject(rej, "transform feedback is not enabled", "transformFeedback",
                      0, 0);
      return E_NOTIMPL;
   }

   if (desc->entry_count != 0 && desc->entries == NULL) {
      d3d12_so_reject(rej, "the declaration array is empty", "pOutputStreamDecl",
                      0, desc->entry_count);
      return E_INVALIDARG;
   }
   if (desc->entry_count > D3D12_SO_MAX_ENTRIES) {
      d3d12_so_reject(rej, "more declarations than 4 streams of 128 components each",
                     "NumEntries", 0, desc->entry_count);
      return E_INVALIDARG;
   }
   if (desc->stride_count > D3D12_SO_MAX_BUFFERS) {
      d3d12_so_reject(rej, "more strides than stream output buffers", "NumStrides", 0,
                     desc->stride_count);
      return E_INVALIDARG;
   }
   if (desc->rasterized_stream >= D3D12_SO_MAX_STREAMS &&
       desc->rasterized_stream != D3D12_SO_NO_RASTERIZED) {
      d3d12_so_reject(rej, "the rasterized stream is not 0 to 3 and not none",
                     "RasterizedStream", 0, desc->rasterized_stream);
      return E_INVALIDARG;
   }
   if (desc->rasterized_stream != 0 &&
       desc->rasterized_stream != D3D12_SO_NO_RASTERIZED &&
       !limits->rasterization_stream_select) {
      d3d12_so_reject(rej, "the device cannot rasterize a stream other than 0",
                     "rasterizationStreamSelect", 0, desc->rasterized_stream);
      return E_NOTIMPL;
   }

   for (i = 0; i < desc->entry_count; i++) {
      const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *entry = &desc->entries[i];
      const uint32_t mask = (uint32_t)entry->RegisterMask & 0xFu;
      uint32_t union_mask = 0;
      unsigned width, c;

      if (entry->Stream >= D3D12_SO_MAX_STREAMS) {
         d3d12_so_reject(rej, "the stream is not 0 to 3", "Stream", i,
                        entry->Stream);
         return E_INVALIDARG;
      }
      if (stage != D3D12_SO_STAGE_GEOMETRY && entry->Stream != 0) {
         d3d12_so_reject(rej,
                        "only a geometry shader can write a stream other than 0",
                        "Stream", i, entry->Stream);
         return E_INVALIDARG;
      }
      if (entry->Stream != 0 && !limits->geometry_streams) {
         d3d12_so_reject(rej, "the device does not support geometry streams",
                        "geometryStreams", i, entry->Stream);
         return E_NOTIMPL;
      }
      if (entry->OutputSlot >= D3D12_SO_MAX_BUFFERS) {
         d3d12_so_reject(rej, "the output slot is not 0 to 3", "OutputSlot", i,
                        entry->OutputSlot);
         return E_INVALIDARG;
      }
      if (((uint32_t)entry->RegisterMask & ~0xFu) != 0 || mask == 0) {
         d3d12_so_reject(rej, "the mask is not inside the four components",
                        "RegisterMask", i, entry->RegisterMask);
         return E_INVALIDARG;
      }
      if (!d3d12_so_mask_contiguous(mask)) {
         d3d12_so_reject(rej, "the mask has a gap between components",
                        "RegisterMask", i, mask);
         return E_INVALIDARG;
      }
      width = d3d12_so_mask_components(mask);

      if (entry->RegisterIndex == D3D12_SO_GAP_REGISTER) {
         if (mask != 0x1u && mask != 0x3u && mask != 0x7u && mask != 0xFu) {
            d3d12_so_reject(rej, "a gap takes .x, .xy, .xyz or .xyzw",
                           "RegisterMask", i, mask);
            return E_INVALIDARG;
         }
         continue;
      }

      for (j = 0; j < sig_count; j++) {
         if (sig[j].Stream == entry->Stream &&
             sig[j].Register == entry->RegisterIndex)
            union_mask |= (uint32_t)sig[j].Mask & 0xFu;
      }
      if (union_mask == 0) {
         d3d12_so_reject(rej, "the register is not an output of the stream",
                        "RegisterIndex", i, entry->RegisterIndex);
         return E_INVALIDARG;
      }
      if ((mask & ~union_mask) != 0) {
         d3d12_so_reject(rej, "the mask is not inside the signature mask of the register",
                        "RegisterMask", i, mask);
         return E_INVALIDARG;
      }

      for (j = 0; j < i; j++) {
         const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *other = &desc->entries[j];

         if (other->RegisterIndex != entry->RegisterIndex ||
             other->Stream != entry->Stream)
            continue;
         if ((((uint32_t)other->RegisterMask & 0xFu) & mask) != 0) {
            d3d12_so_reject(rej,
                           "the same component is streamed twice in one stream",
                           "RegisterMask", i, mask);
            return E_INVALIDARG;
         }
      }

      for (c = 0; c < 4; c++) {
         unsigned system_value = 0;
         bool found = false;

         if (!((mask >> c) & 1u))
            continue;
         for (j = 0; j < sig_count; j++) {
            if (sig[j].Stream != entry->Stream ||
                sig[j].Register != entry->RegisterIndex)
               continue;
            if (!(((uint32_t)sig[j].Mask >> c) & 1u))
               continue;
            system_value = (unsigned)sig[j].SystemValue;
            found = true;
            break;
         }
         if (!found)
            continue; /* 掩码子集一项已拒 */

         switch (system_value) {
         case D3D12_SO_SV_USER:
         case D3D12_SO_SV_POSITION:
         case D3D12_SO_SV_CLIP_DISTANCE:
         case D3D12_SO_SV_CULL_DISTANCE:
            break;
         case D3D12_SO_SV_LAYER:
         case D3D12_SO_SV_VIEWPORT:
            if (width != 1) {
               d3d12_so_reject(rej,
                              "a layer or viewport index takes one component",
                              "RegisterMask", i, mask);
               return E_INVALIDARG;
            }
            break;
         case D3D12_SO_SV_PRIMITIVE_ID:
            if (stage != D3D12_SO_STAGE_GEOMETRY) {
               d3d12_so_reject(rej,
                              "the primitive id can only come from a geometry shader",
                              "SystemValue", i, system_value);
               return E_INVALIDARG;
            }
            if (width != 1) {
               d3d12_so_reject(rej, "the primitive id takes one component",
                              "RegisterMask", i, mask);
               return E_INVALIDARG;
            }
            break;
         default:
            d3d12_so_reject(rej, "the system value cannot be captured",
                           "SystemValue", i, system_value);
            return E_INVALIDARG;
         }
      }
   }

   for (b = 0; b < D3D12_SO_MAX_BUFFERS; b++) {
      const uint32_t streams = d3d12_so_buffer_streams(desc, b);
      const uint32_t bytes = d3d12_so_buffer_bytes(desc, b);
      uint32_t stride;

      if (streams == 0)
         continue; /* 只被间隔条目走到的缓冲不写数据，不核步长 */
      if ((streams & (streams - 1u)) != 0) {
         d3d12_so_reject(rej, "the buffer is written by two streams", "OutputSlot", b,
                        b);
         return E_INVALIDARG;
      }
      if (b >= desc->stride_count) {
         d3d12_so_reject(rej, "the written buffer has no stride", "NumStrides", b,
                        desc->stride_count);
         return E_INVALIDARG;
      }
      stride = desc->strides[b];
      if (stride == 0) {
         d3d12_so_reject(rej, "the stride of a written buffer is 0",
                        "BufferStridesInBytes", b, 0);
         return E_INVALIDARG;
      }
      if ((stride & 3u) != 0) {
         d3d12_so_reject(rej, "the stride is not a multiple of 4",
                        "BufferStridesInBytes", b, stride);
         return E_INVALIDARG;
      }
      if (stride > D3D12_SO_MAX_STRIDE_BYTES) {
         d3d12_so_reject(rej, "the stride is above 2048 bytes",
                        "BufferStridesInBytes", b, stride);
         return E_INVALIDARG;
      }
      if (stride > limits->max_buffer_data_stride) {
         d3d12_so_reject(rej, "the device takes a shorter buffer stride",
                        "maxTransformFeedbackBufferDataStride", b, stride);
         return E_NOTIMPL;
      }
      if (bytes > stride) {
         d3d12_so_reject(rej,
                        "the declaration writes past the end of the buffer stride",
                        "BufferStridesInBytes", b, stride);
         return E_INVALIDARG;
      }
      if (bytes > D3D12_SO_MAX_WINDOW_BYTES) {
         d3d12_so_reject(rej, "more bytes per vertex than the 512-byte write window",
                        "pOutputStreamDecl", b, bytes);
         return E_INVALIDARG;
      }
      if (bytes > limits->max_buffer_data_size) {
         d3d12_so_reject(rej, "the device writes fewer bytes per vertex into a buffer",
                        "maxTransformFeedbackBufferDataSize", b, bytes);
         return E_NOTIMPL;
      }
   }

   for (s = 0; s < D3D12_SO_MAX_STREAMS; s++) {
      const uint32_t bytes = d3d12_so_stream_bytes(desc, s);

      if (bytes == 0)
         continue;
      if (bytes > limits->max_stream_data_size) {
         d3d12_so_reject(rej, "the device writes fewer bytes per vertex into a stream",
                        "maxTransformFeedbackStreamDataSize", s, bytes);
         return E_NOTIMPL;
      }
   }

   return S_OK;
}

/* ---- 流输出表的换算 -------------------------------------------------------- */

/* 裁剪与剔除距离的分量在合并数组里的下标：签名按条目次序、每个条目按掩码由低到
 * 高各占一个下标，裁剪与剔除各自从 0 编号，剔除接在裁剪之后（与 vk_spirv_to_nir
 * 合并这两个数组之后的次序相同）。找不到时返回 false。 */
static inline bool
d3d12_so_distance_index(const D3D12DDIARG_SIGNATURE_ENTRY_0012 *sig,
                        unsigned sig_count, unsigned reg, unsigned stream,
                        unsigned component, unsigned clip_count,
                        enum d3d12_so_target *target, unsigned *index)
{
   unsigned clip = 0, cull = 0, j, c;

   for (j = 0; j < sig_count; j++) {
      for (c = 0; c < 4; c++) {
         const bool hit = sig[j].Register == reg &&
                          (unsigned)sig[j].Stream == stream && c == component;

         if (!(((uint32_t)sig[j].Mask >> c) & 1u))
            continue;
         if ((unsigned)sig[j].SystemValue == D3D12_SO_SV_CLIP_DISTANCE) {
            if (hit) {
               *target = D3D12_SO_TARGET_CLIP_DISTANCE;
               *index = clip;
               return true;
            }
            clip++;
         } else if ((unsigned)sig[j].SystemValue == D3D12_SO_SV_CULL_DISTANCE) {
            if (hit) {
               *target = D3D12_SO_TARGET_CULL_DISTANCE;
               *index = clip_count + cull;
               return true;
            }
            cull++;
         }
      }
   }
   return false;
}

/* 追加一项。项数超出表的上限时返回 false（校验通过后到不了这里，仍不越界）。 */
static inline bool
d3d12_so_plan_push(struct d3d12_so_plan *plan, unsigned buffer, uint32_t offset,
                   unsigned stream, enum d3d12_so_target target, unsigned index,
                   unsigned first_component, unsigned count)
{
   struct d3d12_so_plan_item *item;

   if (plan->count >= D3D12_SO_MAX_ENTRIES || index > 0xFFFFu)
      return false;
   item = &plan->items[plan->count++];
   item->offset = offset;
   item->index = (uint16_t)index;
   item->buffer = (uint8_t)buffer;
   item->stream = (uint8_t)stream;
   item->target = target;
   item->first_component = (uint8_t)first_component;
   item->count = (uint8_t)count;
   return true;
}

/* 算流输出表。只在校验通过之后调用（本函数不校验，输入不合法时返回 false）。
 * 换算规则：
 *   - 普通输出：位置号是寄存器号；几何段的第 s 条流另加前 s 条流的行数之和，一条
 *     流的行数是该流各签名条目的寄存器号加 1 的最大值（与 dxil-spirv 的位置号
 *     规则相同 [参考: subprojects/dxil-spirv/dxil_converter.cpp:4828-4848]）。
 *   - 位置、层号、视口号、图元号：按固定的系统值槽，层号等三个标量记分量 0。
 *   - 裁剪与剔除距离：按合并数组的下标，跨 4 个分量的槽边界时拆成两项。
 *   - 一条声明的掩码跨过同一寄存器的几个签名条目时按条目拆开，字节偏移按分量
 *     依次前进；间隔条目只推进偏移。
 *   - 每个缓冲每个顶点的偏移按声明次序累加，四项步长按字节抄下。 */
static inline bool
d3d12_so_plan_build(const struct d3d12_so_desc *desc, enum d3d12_so_stage stage,
                    const D3D12DDIARG_SIGNATURE_ENTRY_0012 *sig, unsigned sig_count,
                    struct d3d12_so_plan *plan)
{
   uint32_t row_offset[D3D12_SO_MAX_STREAMS] = { 0 };
   uint32_t slot_offset[D3D12_SO_MAX_BUFFERS] = { 0 };
   unsigned clip_count = 0, cull_count = 0;
   unsigned i, j, b;

   plan->count = 0;
   plan->clip_count = 0;
   plan->cull_count = 0;
   for (b = 0; b < D3D12_SO_MAX_BUFFERS; b++)
      plan->strides[b] = b < desc->stride_count ? desc->strides[b] : 0;

   if (desc->entry_count == 0)
      return true;

   for (j = 0; j < sig_count; j++) {
      const uint32_t components = (uint32_t)sig[j].Mask & 0xFu;

      if ((unsigned)sig[j].SystemValue == D3D12_SO_SV_CLIP_DISTANCE)
         clip_count += d3d12_so_mask_components(components);
      else if ((unsigned)sig[j].SystemValue == D3D12_SO_SV_CULL_DISTANCE)
         cull_count += d3d12_so_mask_components(components);
   }
   plan->clip_count = clip_count;
   plan->cull_count = cull_count;

   if (stage == D3D12_SO_STAGE_GEOMETRY) {
      uint32_t rows[D3D12_SO_MAX_STREAMS] = { 0 };

      for (j = 0; j < sig_count; j++) {
         const unsigned stream = (unsigned)sig[j].Stream;
         const uint32_t end = sig[j].Register + 1u;

         if (stream >= D3D12_SO_MAX_STREAMS || sig[j].Register == 0xFFFFFFFFu)
            continue;
         if (end > rows[stream])
            rows[stream] = end;
      }
      for (b = 1; b < D3D12_SO_MAX_STREAMS; b++)
         row_offset[b] = row_offset[b - 1] + rows[b - 1];
   }

   for (i = 0; i < desc->entry_count; i++) {
      const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *entry = &desc->entries[i];
      const uint32_t mask = (uint32_t)entry->RegisterMask & 0xFu;
      const unsigned width = d3d12_so_mask_components(mask);
      const unsigned first = d3d12_so_mask_low_bit(mask);

      if (entry->RegisterIndex == D3D12_SO_GAP_REGISTER) {
         slot_offset[entry->OutputSlot] += 4u * width;
         continue;
      }

      for (j = 0; j < sig_count; j++) {
         const uint32_t covered = mask & ((uint32_t)sig[j].Mask & 0xFu);
         unsigned c = 0;

         if (sig[j].Stream != entry->Stream ||
             sig[j].Register != entry->RegisterIndex || covered == 0)
            continue;

         if ((unsigned)sig[j].SystemValue == D3D12_SO_SV_CLIP_DISTANCE ||
             (unsigned)sig[j].SystemValue == D3D12_SO_SV_CULL_DISTANCE) {
            while (c < 4) {
               enum d3d12_so_target target;
               struct d3d12_so_plan_item *last;
               unsigned index, slot_component;
               uint32_t offset;

               if (!((covered >> c) & 1u)) {
                  c++;
                  continue;
               }
               if (!d3d12_so_distance_index(sig, sig_count, entry->RegisterIndex,
                                            entry->Stream, c, clip_count, &target,
                                            &index))
                  return false;
               slot_component = index % 4u;
               offset = slot_offset[entry->OutputSlot] + 4u * (c - first);
               last = plan->count > 0 ? &plan->items[plan->count - 1] : NULL;
               /* 合并下标与槽内位置都连续时并进上一项，跨槽边界时不并 */
               if (last != NULL && last->buffer == entry->OutputSlot &&
                   last->stream == entry->Stream && last->target == target &&
                   last->count < 4 &&
                   last->first_component + last->count == slot_component &&
                   last->index + last->count == index &&
                   last->offset + 4u * last->count == offset) {
                  last->count++;
               } else if (!d3d12_so_plan_push(plan, entry->OutputSlot, offset,
                                              entry->Stream, target, index,
                                              slot_component, 1)) {
                  return false;
               }
               c++;
            }
            continue;
         }

         if ((unsigned)sig[j].SystemValue == D3D12_SO_SV_LAYER ||
             (unsigned)sig[j].SystemValue == D3D12_SO_SV_VIEWPORT ||
             (unsigned)sig[j].SystemValue == D3D12_SO_SV_PRIMITIVE_ID) {
            const enum d3d12_so_target target =
               (unsigned)sig[j].SystemValue == D3D12_SO_SV_LAYER
                  ? D3D12_SO_TARGET_LAYER
                  : (unsigned)sig[j].SystemValue == D3D12_SO_SV_VIEWPORT
                       ? D3D12_SO_TARGET_VIEWPORT
                       : D3D12_SO_TARGET_PRIMITIVE_ID;

            c = d3d12_so_mask_low_bit(covered);
            if (!d3d12_so_plan_push(plan, entry->OutputSlot,
                                    slot_offset[entry->OutputSlot] + 4u * (c - first),
                                    entry->Stream, target, 0, 0, 1))
               return false;
            continue;
         }

         /* 普通输出与位置：覆盖到的每一段连续分量算一项 */
         while (c < 4) {
            unsigned run_first, run_count = 0, index;

            if (!((covered >> c) & 1u)) {
               c++;
               continue;
            }
            run_first = c;
            while (c < 4 && ((covered >> c) & 1u)) {
               run_count++;
               c++;
            }
            index = (unsigned)sig[j].SystemValue == D3D12_SO_SV_POSITION
                       ? 0
                       : sig[j].Register + row_offset[entry->Stream];
            if (!d3d12_so_plan_push(plan, entry->OutputSlot,
                                    slot_offset[entry->OutputSlot] +
                                       4u * (run_first - first),
                                    entry->Stream,
                                    (unsigned)sig[j].SystemValue ==
                                          D3D12_SO_SV_POSITION
                                       ? D3D12_SO_TARGET_POSITION
                                       : D3D12_SO_TARGET_GENERIC,
                                    index, run_first, run_count))
               return false;
         }
      }

      slot_offset[entry->OutputSlot] += 4u * width;
   }

   return true;
}

/* ---- 管线状态的路由 -------------------------------------------------------- */

/* 在 in[]（0 顶点、1 几何、2 域）里找带流输出的着色器对象，定源阶段与声明所在
 * 的句柄。合格返回 S_OK；拒绝时填 out->why 并返回 E_INVALIDARG。判定次序：
 *
 *   1. 多于一个句柄带流输出：拒绝。
 *   2. 在几何句柄：种类是几何 → 源阶段几何；种类是顶点 → 没有应用的几何段，流
 *      输出加在顶点段、字节码取这个对象（顶点句柄也非空而哈希不同时置
 *      hash_mismatch）；种类是域 → 源阶段域，域段取这个对象（域句柄也非空而哈希
 *      不同时置 hash_mismatch）。无程序 → 有域段取域程序，否则取顶点程序。
 *   3. 在顶点句柄：种类必须是顶点，几何与域句柄都为空（流输出必须加在最后一个
 *      光栅化前的阶段）。
 *   4. 在域句柄：种类必须是域，几何句柄为空。
 *   5. 都没有：源阶段记 0，carrier 记 D3D12_SO_CARRIER_NONE。
 *
 * 域源的两条放行都由调用方按内部设备的变换反馈能力与细分段的存在收下：源阶段是
 * 域段时流输出表按域段的输出签名算，PanVK 一侧对它施加。 */
static inline HRESULT
d3d12_so_route(const struct d3d12_so_route_input in[3],
               struct d3d12_so_route_result *out)
{
   enum d3d12_so_carrier carrier = D3D12_SO_CARRIER_NONE;
   unsigned count = 0, i;

   out->stage = 0;
   out->carrier = D3D12_SO_CARRIER_NONE;
   out->hash_mismatch = false;
   out->why = NULL;

   for (i = 0; i < 3; i++) {
      if (in[i].present && in[i].stream_output) {
         carrier = (enum d3d12_so_carrier)i;
         count++;
      }
   }
   if (count > 1) {
      out->why = "stream output is declared by more than one shader";
      return E_INVALIDARG;
   }
   if (in[1].present && in[1].stage == D3D12_SO_STAGE_NO_PROGRAM &&
       !in[1].stream_output) {
      out->why = "the geometry handle holds a shader with no program or "
                 "stream output declaration";
      return E_INVALIDARG;
   }
   if (count == 0)
      return S_OK;

   out->carrier = carrier;

   switch (carrier) {
   case D3D12_SO_CARRIER_GEOMETRY:
      switch (in[1].stage) {
      case D3D12_SO_STAGE_GEOMETRY:
         out->stage = D3D12_SO_STAGE_GEOMETRY;
         return S_OK;
      case D3D12_SO_STAGE_VERTEX:
         out->stage = D3D12_SO_STAGE_VERTEX;
         out->hash_mismatch =
            in[0].present && in[0].code_hash != in[1].code_hash;
         return S_OK;
      case D3D12_SO_STAGE_DOMAIN:
         out->stage = D3D12_SO_STAGE_DOMAIN;
         out->hash_mismatch =
            in[2].present && in[2].code_hash != in[1].code_hash;
         return S_OK;
      case D3D12_SO_STAGE_NO_PROGRAM:
         if (!in[0].present) {
            out->carrier = D3D12_SO_CARRIER_NONE;
            out->why = "the geometry handle carries stream output without a "
                       "program and the vertex handle is empty";
            return E_INVALIDARG;
         }
         out->stage = in[2].present ? D3D12_SO_STAGE_DOMAIN
                                    : D3D12_SO_STAGE_VERTEX;
         out->carrier = D3D12_SO_CARRIER_GEOMETRY_NULL;
         return S_OK;
      default:
         out->carrier = D3D12_SO_CARRIER_NONE;
         out->why =
            "the stream output object is not a vertex, geometry or domain shader";
         return E_INVALIDARG;
      }
   case D3D12_SO_CARRIER_VERTEX:
      if (in[0].stage != D3D12_SO_STAGE_VERTEX) {
         out->carrier = D3D12_SO_CARRIER_NONE;
         out->why = "the stream output object is not a vertex shader";
         return E_INVALIDARG;
      }
      if (in[1].present || in[2].present) {
         out->carrier = D3D12_SO_CARRIER_NONE;
         out->why = "stream output must be added to the last stage before "
                    "rasterization";
         return E_INVALIDARG;
      }
      out->stage = D3D12_SO_STAGE_VERTEX;
      return S_OK;
   default:
      if (in[2].stage != D3D12_SO_STAGE_DOMAIN) {
         out->carrier = D3D12_SO_CARRIER_NONE;
         out->why = "the stream output object is not a domain shader";
         return E_INVALIDARG;
      }
      if (in[1].present) {
         out->carrier = D3D12_SO_CARRIER_NONE;
         out->why = "a geometry shader is present, so the domain shader cannot "
                    "write stream output";
         return E_INVALIDARG;
      }
      out->stage = D3D12_SO_STAGE_DOMAIN;
      return S_OK;
   }
}

/* ---- RasterizedStream ------------------------------------------------------ */

/* 哪条流都不送光栅化（0xffffffff）。为真时管线不带片元段、置
 * rasterizerDiscardEnable [参考: ext-src/vkd3d-proton/libs/vkd3d/state.c:2518-2524]。 */
static inline bool
d3d12_so_rasterizer_discard(uint32_t rasterized_stream)
{
   return rasterized_stream == D3D12_SO_NO_RASTERIZED;
}

/* 送去光栅化的流号：0～3 回原值，其余（0xffffffff 与越界值）返回 0，调用方据此
 * 决定要不要挂 VkPipelineRasterizationStateStreamCreateInfoEXT。 */
static inline unsigned
d3d12_so_rasterization_stream(uint32_t rasterized_stream)
{
   return rasterized_stream < D3D12_SO_MAX_STREAMS ? rasterized_stream : 0;
}

#endif /* D3D12_SO_RULES_H */
