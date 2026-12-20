/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-MESH

#ifndef PANVK_MESH_LAYOUT_H
#define PANVK_MESH_LAYOUT_H

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "compiler/nir/nir_defines.h"
#include "compiler/shader_enums.h"
#include "util/bitscan.h"
#include "util/blob.h"
#include "util/macros.h"
#include "util/u_math.h"

/* rk3588gpu-win：网格着色器模拟的输出槽布局与分批的纯计算。
 *
 * 网格着色器编成两个变体：主段是计算着色器，把每个工作组的输出写进 GPU 队列的
 * poly heap；光栅段是驱动生成的硬件顶点着色器，按顶点号从同一块内存取值并写
 * varying。两段与命令录制之间只有一份约定，就是本文件的算式：
 *
 *  槽头        16 字节：第 0 字顶点数，第 1 字图元数，第 2、3 字为 0；
 *  顶点区      每个顶点 16 × 每顶点输出槽数 字节，第 sv 个槽在 16 × sv 处；
 *  图元区      每个图元 16 × (1 + 每图元输出槽数) 字节，头 16 字节是索引
 *              （点第 0 字、线第 0～1 字、三角第 0～2 字）与剔除位（第 3 字）；
 *  槽大小      三者之和按 64 字节向上取整。
 *
 * 每顶点槽取"全部输出掩码去掉每图元输出"，每图元槽再取掉索引与剔除位两槽，两侧
 * 都按槽号从小到大排；槽内第 sv 个槽的序号就是掩码里比它小的已用位数。这个定址
 * 照 RADV 的网格输出写内存的做法，顶点区在前、图元区在后照 llvmpipe。
 *
 * 槽号用 gl_varying_slot 的取值（src/compiler/shader_enums.h）。每槽记下 NIR 的
 * 分量类型，光栅段按它写 varying；16 位的槽按掩码记下，光栅段把读出的 32 位值取
 * 低 16 位。
 *
 * 全部函数是纯计算：不碰命令缓冲、不读设备。命令录制在录制时按本次绘制的网格
 * 大小与开关算一次布局，执行时只读 heap 起点。
 */

/* 网格输出的上限，与 VkPhysicalDeviceMeshShaderPropertiesEXT 报告的
 * maxMeshOutputVertices、maxMeshOutputPrimitives 相同。 */
#define PANVK_MESH_MAX_OUTPUT_VERTICES 256
#define PANVK_MESH_MAX_OUTPUT_PRIMITIVES 256

/* 一侧的输出槽数上限：报告的 maxMeshOutputComponents 是 128 个分量，即 32 个 vec4。 */
#define PANVK_MESH_MAX_SLOTS 32

/* 每个工作组输出槽的固定部分：头部与一个槽（vec4）的字节数。 */
#define PANVK_MESH_HEADER_B 16
#define PANVK_MESH_SLOT_B 16

/* 一批的组数上限：网格绘制的三轴上限是 65535，一批不超过它。 */
#define PANVK_MESH_MAX_BATCH_GROUPS 65535

/* 网格大小的上限：三轴之积不超过 2^22（Vulkan 的 maxMeshWorkGroupTotalCount 与
 * 每维小于 65536 两条）。 */
#define PANVK_MESH_MAX_WORKGROUPS (1u << 22)
#define PANVK_MESH_MAX_WORKGROUP_DIM 65535

/* 一个网格工作组的输出槽布局。字段单位见各自的注释。 */
struct panvk_mesh_layout {
   /* 应用在网格着色器里声明的输出上限（OutputVertices、OutputPrimitivesEXT）。 */
   uint32_t max_vertices;
   uint32_t max_primitives;

   /* 每个图元的顶点数：点 1、线 2、三角 3。光栅段按它把还原出的本地号拆成
    * 图元与角。 */
   uint8_t prim_verts;

   /* 两侧的槽数与槽号，槽号按从小到大排。 */
   uint8_t vtx_slot_count;
   uint8_t prim_slot_count;
   uint8_t vtx_slots[PANVK_MESH_MAX_SLOTS];
   uint8_t prim_slots[PANVK_MESH_MAX_SLOTS];

   /* 各槽的分量类型（含位宽）。上次写这类输出的类型；nir_type_invalid 表示还没填。 */
   nir_alu_type vtx_types[PANVK_MESH_MAX_SLOTS];
   nir_alu_type prim_types[PANVK_MESH_MAX_SLOTS];

   /* 16 位的槽，按槽序号的位。光栅段把读出的值取低 16 位。 */
   uint32_t vtx_io16_mask;
   uint32_t prim_io16_mask;

   /* 以下的字节数都从槽起点算起。 */
   uint32_t vtx_stride_B; /* 每个顶点 16 × 每顶点输出槽数 */
   uint32_t prim_stride_B; /* 每个图元 16 × (1 + 每图元输出槽数) */
   uint32_t vtx_off_B; /* 顶点区起点，固定为头部之后 */
   uint32_t prim_off_B; /* 图元区起点 = 头部 + 最大顶点数 × 顶点步长 */
   uint32_t slot_B; /* 一个工作组的槽大小，按 64 字节取整 */
};

/* 由输出掩码与上限算布局。算不出时返回假、不填 *layout，原因由调用方写日志：
 * 最大顶点数或最大图元数为 0 或超过 256；每图元顶点数不是 1～3；任一侧的槽数
 * 超过 32。 */
static inline bool
panvk_mesh_layout_init(struct panvk_mesh_layout *layout, uint64_t outputs_written,
                       uint64_t per_primitive_outputs, uint32_t max_vertices,
                       uint32_t max_primitives, uint32_t prim_verts)
{
   memset(layout, 0, sizeof(*layout));

   if (max_vertices == 0 || max_vertices > PANVK_MESH_MAX_OUTPUT_VERTICES ||
       max_primitives == 0 ||
       max_primitives > PANVK_MESH_MAX_OUTPUT_PRIMITIVES ||
       prim_verts < 1 || prim_verts > 3)
      return false;

   /* 每图元输出掩码里有两个不是普通输出的槽：索引数组与剔除位。它们与索引同放
    * 图元区的头 16 字节，不再各占一槽。 */
   const uint64_t prim_mask =
      per_primitive_outputs & ~(VARYING_BIT_PRIMITIVE_INDICES |
                                VARYING_BIT_CULL_PRIMITIVE);
   const uint64_t vtx_mask = outputs_written & ~per_primitive_outputs;

   uint8_t vtx_slots[PANVK_MESH_MAX_SLOTS];
   uint8_t prim_slots[PANVK_MESH_MAX_SLOTS];
   uint8_t vtx_count = 0, prim_count = 0;

   u_foreach_bit64(slot, vtx_mask) {
      if (vtx_count == PANVK_MESH_MAX_SLOTS)
         return false;
      vtx_slots[vtx_count++] = (uint8_t)slot;
   }

   u_foreach_bit64(slot, prim_mask) {
      if (prim_count == PANVK_MESH_MAX_SLOTS)
         return false;
      prim_slots[prim_count++] = (uint8_t)slot;
   }

   layout->max_vertices = max_vertices;
   layout->max_primitives = max_primitives;
   layout->prim_verts = prim_verts;
   layout->vtx_slot_count = vtx_count;
   layout->prim_slot_count = prim_count;
   memcpy(layout->vtx_slots, vtx_slots, vtx_count);
   memcpy(layout->prim_slots, prim_slots, prim_count);

   /* 类型还没填：第 0 字的枚举值是 nir_type_invalid。 */
   for (unsigned i = 0; i < vtx_count; i++)
      layout->vtx_types[i] = nir_type_invalid;
   for (unsigned i = 0; i < prim_count; i++)
      layout->prim_types[i] = nir_type_invalid;

   layout->vtx_stride_B = (uint32_t)vtx_count * PANVK_MESH_SLOT_B;
   layout->prim_stride_B = (uint32_t)(1 + prim_count) * PANVK_MESH_SLOT_B;
   layout->vtx_off_B = PANVK_MESH_HEADER_B;
   layout->prim_off_B =
      PANVK_MESH_HEADER_B + max_vertices * layout->vtx_stride_B;
   layout->slot_B = ALIGN_POT(layout->prim_off_B +
                                 max_primitives * layout->prim_stride_B,
                              64);

   return true;
}

/* 记下一个输出槽的分量类型。16 位的类型（nir_type_int16、nir_type_uint16、
 * nir_type_float16）同时把 16 位掩码的对应位置位；其余类型只记类型。
 *
 * 调用方对同一个槽只调一次：同一槽出现两种类型时保留第一次的，由调用方判
 * vtx_types[槽序号] 是否还是 nir_type_invalid。 */
static inline void
panvk_mesh_layout_set_vtx_type(struct panvk_mesh_layout *layout, unsigned index,
                              nir_alu_type type)
{
   assert(index < layout->vtx_slot_count);

   layout->vtx_types[index] = type;
   if (nir_alu_type_get_type_size(type) == 16)
      layout->vtx_io16_mask |= 1u << index;
}

static inline void
panvk_mesh_layout_set_prim_type(struct panvk_mesh_layout *layout, unsigned index,
                                nir_alu_type type)
{
   assert(index < layout->prim_slot_count);

   layout->prim_types[index] = type;
   if (nir_alu_type_get_type_size(type) == 16)
      layout->prim_io16_mask |= 1u << index;
}

/* 第 vertex 个顶点的第 slot_index 个每顶点输出槽的偏移。 */
static inline uint32_t
panvk_mesh_vtx_offset(const struct panvk_mesh_layout *layout, uint32_t vertex,
                      unsigned slot_index)
{
   return layout->vtx_off_B + vertex * layout->vtx_stride_B +
          slot_index * PANVK_MESH_SLOT_B;
}

/* 第 prim 个图元的索引槽偏移：点的第 0 字、线的第 0～1 字、三角的第 0～2 字。 */
static inline uint32_t
panvk_mesh_prim_index_offset(const struct panvk_mesh_layout *layout,
                             uint32_t prim)
{
   return layout->prim_off_B + prim * layout->prim_stride_B;
}

/* 第 prim 个图元的剔除位偏移：图元区的第 3 字，0 或 1。 */
static inline uint32_t
panvk_mesh_prim_cull_offset(const struct panvk_mesh_layout *layout,
                            uint32_t prim)
{
   return panvk_mesh_prim_index_offset(layout, prim) + 12;
}

/* 第 prim 个图元的第 slot_index 个每图元输出槽的偏移：索引槽之后的第 slot_index
 * 个槽。 */
static inline uint32_t
panvk_mesh_prim_offset(const struct panvk_mesh_layout *layout, uint32_t prim,
                       unsigned slot_index)
{
   return panvk_mesh_prim_index_offset(layout, prim) + PANVK_MESH_SLOT_B +
          slot_index * PANVK_MESH_SLOT_B;
}

/* 由槽号查每顶点输出的槽序号，不是本侧的槽时返回 -1。 */
static inline int
panvk_mesh_vtx_slot_index(const struct panvk_mesh_layout *layout,
                          unsigned slot)
{
   for (unsigned i = 0; i < layout->vtx_slot_count; i++) {
      if (layout->vtx_slots[i] == slot)
         return (int)i;
   }

   return -1;
}

static inline int
panvk_mesh_prim_slot_index(const struct panvk_mesh_layout *layout,
                           unsigned slot)
{
   for (unsigned i = 0; i < layout->prim_slot_count; i++) {
      if (layout->prim_slots[i] == slot)
         return (int)i;
   }

   return -1;
}

/* 一批最多放得下多少个工作组的输出槽：heap 字节数除以槽大小，不超过 65535。
 * heap_B 是这条 GPU 队列的 poly heap 字节数（PANVK_POLY_HEAP_SIZE）。
 *
 * 命令录制按 panvk_mesh_plan.h 的划分算一批的组数（那里扣掉控制区、顶点数数组与
 * 任务区），不再调用这里；还在调用的只有离线编译单测的诊断行
 * （tests/panvk_mesh_compile_test.c），它打印这个上界。布局没有填（槽大小为 0）时
 * 返回 0。 */
static inline uint32_t
panvk_mesh_batch_groups(const struct panvk_mesh_layout *layout, uint64_t heap_B)
{
   if (layout->slot_B == 0)
      return 0;

   const uint64_t groups = heap_B / layout->slot_B;

   return groups > PANVK_MESH_MAX_BATCH_GROUPS ? PANVK_MESH_MAX_BATCH_GROUPS
                                              : (uint32_t)groups;
}

/* 总组数按一批的组数分成的批数。总数为 0 或一批为 0 时是 0。 */
static inline uint32_t
panvk_mesh_batch_count(uint32_t total, uint32_t batch)
{
   if (batch == 0)
      return 0;

   return total / batch + (total % batch != 0);
}

/* 第 index 批的线性组号范围。越界时组数为 0。 */
struct panvk_mesh_batch {
   uint32_t first; /* 批内第一组的应用线性组号 */
   uint32_t groups; /* 这一批的组数 */
};

static inline struct panvk_mesh_batch
panvk_mesh_batch(uint32_t total, uint32_t batch, uint32_t index)
{
   if (batch == 0 || (uint64_t)index * batch >= total)
      return (struct panvk_mesh_batch){0, 0};

   const uint32_t first = index * batch;

   return (struct panvk_mesh_batch){first, MIN2(batch, total - first)};
}

/* 应用线性组号还原成三轴组号：x 最快，其次 y，最后 z。gx 或 gy 为 0 时三轴都填 0。
 * 按次序除，gx × gy 可能超过 32 位。 */
static inline void
panvk_mesh_lin_to_xyz(uint32_t lin, uint32_t gx, uint32_t gy, uint32_t *x,
                      uint32_t *y, uint32_t *z)
{
   if (gx == 0 || gy == 0) {
      *x = *y = *z = 0;
      return;
   }

   *x = lin % gx;
   *y = (lin / gx) % gy;
   *z = lin / gx / gy;
}

/* 应用派发的网格大小能不能交出去。判定次序照下面的枚举次序。 */
enum panvk_mesh_grid_check {
   PANVK_MESH_GRID_OK = 0,

   /* 任一维为 0：没有工作组，绘制仍然录制但不派发主段。 */
   PANVK_MESH_GRID_NOOP,

   /* 任一维超过 65535。 */
   PANVK_MESH_GRID_BAD_DIM,

   /* 三轴之积超过 2^22。 */
   PANVK_MESH_GRID_BAD_TOTAL,
};

static inline enum panvk_mesh_grid_check
panvk_mesh_check_grid(uint32_t gx, uint32_t gy, uint32_t gz)
{
   if (gx == 0 || gy == 0 || gz == 0)
      return PANVK_MESH_GRID_NOOP;

   if (gx > PANVK_MESH_MAX_WORKGROUP_DIM ||
       gy > PANVK_MESH_MAX_WORKGROUP_DIM ||
       gz > PANVK_MESH_MAX_WORKGROUP_DIM)
      return PANVK_MESH_GRID_BAD_DIM;

   if ((uint64_t)gx * gy * gz > PANVK_MESH_MAX_WORKGROUPS)
      return PANVK_MESH_GRID_BAD_TOTAL;

   return PANVK_MESH_GRID_OK;
}

/* 每种结果一句英文。日志与程序输出不用中文，避免经 ssh 传回后乱码。 */
static inline const char *
panvk_mesh_grid_check_str(enum panvk_mesh_grid_check check)
{
   switch (check) {
   case PANVK_MESH_GRID_OK:
      return "ok";
   case PANVK_MESH_GRID_NOOP:
      return "no workgroups: one dimension is zero";
   case PANVK_MESH_GRID_BAD_DIM:
      return "workgroup count exceeds 65535 in a dimension";
   case PANVK_MESH_GRID_BAD_TOTAL:
      return "total workgroup count exceeds 4194304";
   default:
      return "unknown reason";
   }
}

/* 把布局写进着色器二进制。整个结构一次复制：全部字段都是定长的整数、枚举与数组，
 * 不引用别的对象；结构由 panvk_mesh_layout_init 清零后填，补齐字节因此是确定的，
 * 同一个着色器写两次得到同一段字节。字段的尺寸、次序或含义改变时，旧的二进制会按
 * 新结构解释，按 panvk_cache_uuid.h 的规则递增着色器二进制的格式版本号。 */
static inline void
panvk_mesh_layout_serialize(struct blob *blob,
                            const struct panvk_mesh_layout *layout)
{
   blob_write_bytes(blob, layout, sizeof(*layout));
}

/* 读回布局，放在写完阶段号与编译环境之后。读完之后由调用方看 blob 的 overrun 判
 * 成败；槽大小为 0 表示这段二进制里的布局无效（非网格的着色器或写入被截断），
 * 也要拒绝。 */
static inline void
panvk_mesh_layout_deserialize(struct blob_reader *blob,
                              struct panvk_mesh_layout *layout)
{
   blob_copy_bytes(blob, layout, sizeof(*layout));
}

#endif /* PANVK_MESH_LAYOUT_H */
