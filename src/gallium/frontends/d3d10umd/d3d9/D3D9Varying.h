/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9 着色器之间 varying 的 TGSI 语义与 GENERIC 槽号。
 *
 * D3D9 的 vs_3_0 输出与 ps_3_0 输入按（用途、下标）配对 [SDK: d3d9types.h 的
 * D3DDECLUSAGE；用途下标 0～15]，配对之外的寄存器号不参与链接。前端把一组（用途、
 * 下标）换成 TGSI 语义：POSITION0、COLOR0、PSIZE 与 TEXCOORD0～7（屏支持 TEXCOORD
 * 语义时）有专用语义，其余落到 GENERIC，下标按 nine 的式子（d3d9_varying_semantic）
 * 算。这个式子给出的 GENERIC 下标可以到 175（DEPTH15），而 tgsi_to_nir 只有 32 个
 * GENERIC 槽（VARYING_SLOT_VAR0～VAR31），下标不小于 32 的声明整条回错。
 *
 * 做法（无参考：nine 上游没有这一步，本前端自定）：一对着色器真正用到的 varying
 * 不超过像素着色器的输入数（ps_3_0 只有 v0～v9 十个输入寄存器 [SDK: D3D9 文档的
 * ps_3_0 Registers 表]），所以按像素着色器的输入把用到的项排进 0～31：
 *  1. 像素着色器翻译时按 DCL 的先后逐个登记 GENERIC 输入（d3d9_varying_map_add_input）：
 *     式子给出的下标小于 32、没有被先登记的输入占用、也不是别的用途的保留槽时照用；
 *     否则从 31 往下取第一个空槽，并把（用途、槽号）记进表。表随像素着色器的翻译结果
 *     存放。
 *  2. 顶点着色器与前端生成的着色器（POSITIONT 顶点着色器、大点与坐标环绕几何着色器）
 *     按同一张表换槽号（d3d9_varying_output_slot）：表里有的取表里的槽；不在表里的
 *     用式子的下标，下标不小于 32、落在表里分出去的槽上、或占了别的用途的保留槽时
 *     说明像素着色器不读它，丢掉这一项输出。顶点着色器的翻译键带上这张表，换像素
 *     着色器时按表重选变体。
 * 保留槽是翻译器自己写的固定 GENERIC 下标：0（TEXCOORD0，屏不支持 TEXCOORD 语义
 * 时），8（COLOR1；ps_2_x 的 v1 与 vs_3_0 没写 COLOR1 时补的 0），15（大点几何着色器
 * 读的点大小副本，D3D9NineShader.h 的 D3D9_NINE_POINT_SIZE_GENERIC），16（雾）。
 * 式子落在这几个槽上的别的用途（TEXCOORD8 落在 8、TEXCOORD15 落在 15）同样经表换槽，
 * 不再与保留槽重叠。表空（像素着色器没有这几类输入）时，各项的槽号与式子相同。
 *
 * 本头只用标准头，C 与 C++ 都能包含，供主机单测直接包含；TGSI 语义的取值另抄一份
 *（D3D9_VARYING_SEM_*），由 D3D9NineShader.c 与 D3D9Draw.cpp 对 p_shader_tokens.h 静态
 * 核对。
 * 文档：D9-SHD-XLAT
 */
#ifndef D3D10UMD_D3D9_VARYING_H
#define D3D10UMD_D3D9_VARYING_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 用途码：基本用途 + 下标 × D3D9_VARYING_USAGE_COUNT。与 D3D9NineShader.h 的
 * NINE_DECLUSAGE_* 与 NINE_DECLUSAGE_i 同一编码（D3D9NineShader.c 静态核对）。 */
#define D3D9_VARYING_POSITION      0u
#define D3D9_VARYING_BLENDWEIGHT   1u
#define D3D9_VARYING_BLENDINDICES  2u
#define D3D9_VARYING_NORMAL        3u
#define D3D9_VARYING_TEXCOORD      4u
#define D3D9_VARYING_TANGENT       5u
#define D3D9_VARYING_BINORMAL      6u
#define D3D9_VARYING_COLOR         7u
#define D3D9_VARYING_POSITIONT     8u
#define D3D9_VARYING_PSIZE         9u
#define D3D9_VARYING_TESSFACTOR    10u
#define D3D9_VARYING_DEPTH         11u
#define D3D9_VARYING_FOG           12u
#define D3D9_VARYING_SAMPLE        13u
#define D3D9_VARYING_NONE          14u
#define D3D9_VARYING_USAGE_COUNT   15u
#define D3D9_VARYING_USAGE(base, index) \
   ((uint16_t)((base) + (index) * D3D9_VARYING_USAGE_COUNT))

/* 用到的 TGSI 语义（enum tgsi_semantic 的取值） */
#define D3D9_VARYING_SEM_POSITION  0u
#define D3D9_VARYING_SEM_COLOR     1u
#define D3D9_VARYING_SEM_PSIZE     4u
#define D3D9_VARYING_SEM_GENERIC   5u
#define D3D9_VARYING_SEM_TEXCOORD  19u

/* tgsi_to_nir 的 GENERIC 槽数（VARYING_SLOT_VAR0～VAR31） */
#define D3D9_VARYING_GENERIC_SLOTS 32u

/* 保留槽 */
#define D3D9_VARYING_SLOT_TEXCOORD0  0u
#define D3D9_VARYING_SLOT_COLOR1     8u
#define D3D9_VARYING_SLOT_POINT_SIZE 15u
#define D3D9_VARYING_SLOT_FOG        16u

/* 一张表最多的项数：ps_3_0 的输入寄存器 v0～v9 */
#define D3D9_VARYING_MAP_MAX 10u

/* 顶点一侧丢掉这一项输出 */
#define D3D9_VARYING_DROP 0xffu

/* 换槽表。整个结构没有隐含填充，先清零再填，可以按 memcmp 比较、放进按 memcmp 比较
 * 的缓存键里。used 是像素着色器全部 GENERIC 输入（含没换槽的）占的槽。 */
struct d3d9_varying_map {
   uint16_t usage[D3D9_VARYING_MAP_MAX]; /* 换了槽的输入的用途码 */
   uint8_t slot[D3D9_VARYING_MAP_MAX];   /* 换到的槽 */
   uint8_t count;
   uint8_t reserved;
   uint32_t used;
};

static inline void
d3d9_varying_map_init(struct d3d9_varying_map *map)
{
   memset(map, 0, sizeof(*map));
}

static inline bool
d3d9_varying_map_equal(const struct d3d9_varying_map *a,
                       const struct d3d9_varying_map *b)
{
   return memcmp(a, b, sizeof(*a)) == 0;
}

/*
 * 用途码换成 TGSI 语义与式子给出的下标（nine 的 sm1_declusage_to_tgsi 同一式子）：
 *   POSITION、POSITIONT：下标 0 是 POSITION，其余 GENERIC 10 × 下标 + 7；
 *   COLOR：下标 0 是 COLOR，其余 GENERIC 10 × (下标 − 1) + 8；
 *   TEXCOORD：texcoord_semantic 为真且下标小于 8 时是 TEXCOORD，否则 GENERIC 下标；
 *   FOG：GENERIC 16；PSIZE：PSIZE；
 *   BLENDWEIGHT、BLENDINDICES、NORMAL、TANGENT、BINORMAL、TESSFACTOR、DEPTH：
 *   GENERIC 10 × 下标 + 19、20、21、22、23、24、25。
 * TEXCOORD 下标不小于 16、FOG 与 PSIZE 下标不为 0、SAMPLE 与编码外的值返回 false。
 */
static inline bool
d3d9_varying_semantic(uint16_t usage, bool texcoord_semantic, unsigned *name,
                      unsigned *index)
{
   const unsigned base = usage % D3D9_VARYING_USAGE_COUNT;
   const unsigned i = usage / D3D9_VARYING_USAGE_COUNT;

   switch (base) {
   case D3D9_VARYING_POSITION:
   case D3D9_VARYING_POSITIONT:
      *name = i == 0 ? D3D9_VARYING_SEM_POSITION : D3D9_VARYING_SEM_GENERIC;
      *index = i == 0 ? 0 : 10 * i + 7;
      return true;
   case D3D9_VARYING_COLOR:
      *name = i == 0 ? D3D9_VARYING_SEM_COLOR : D3D9_VARYING_SEM_GENERIC;
      *index = i == 0 ? 0 : 10 * (i - 1) + 8;
      return true;
   case D3D9_VARYING_TEXCOORD:
      if (i >= 16)
         return false;
      *name = texcoord_semantic && i < 8 ? D3D9_VARYING_SEM_TEXCOORD
                                         : D3D9_VARYING_SEM_GENERIC;
      *index = i;
      return true;
   case D3D9_VARYING_FOG:
      if (i)
         return false;
      *name = D3D9_VARYING_SEM_GENERIC;
      *index = D3D9_VARYING_SLOT_FOG;
      return true;
   case D3D9_VARYING_PSIZE:
      if (i)
         return false;
      *name = D3D9_VARYING_SEM_PSIZE;
      *index = 0;
      return true;
   case D3D9_VARYING_BLENDWEIGHT:
   case D3D9_VARYING_BLENDINDICES:
   case D3D9_VARYING_NORMAL:
   case D3D9_VARYING_TANGENT:
   case D3D9_VARYING_BINORMAL:
   case D3D9_VARYING_TESSFACTOR:
   case D3D9_VARYING_DEPTH:
      *name = D3D9_VARYING_SEM_GENERIC;
      *index = 10 * i + 19 + (base == D3D9_VARYING_BLENDWEIGHT ? 0 :
                              base == D3D9_VARYING_BLENDINDICES ? 1 :
                              base == D3D9_VARYING_NORMAL ? 2 :
                              base == D3D9_VARYING_TANGENT ? 3 :
                              base == D3D9_VARYING_BINORMAL ? 4 :
                              base == D3D9_VARYING_TESSFACTOR ? 5 : 6);
      return true;
   default:
      return false;
   }
}

/* 槽 slot 是不是保留给别的用途的：0 给 TEXCOORD0、8 给 COLOR1、16 给雾，15 给点大小
 * 副本（不属于任何用途）。 */
static inline bool
d3d9_varying_slot_reserved_for_other(unsigned slot, uint16_t usage)
{
   switch (slot) {
   case D3D9_VARYING_SLOT_TEXCOORD0:
      return usage != D3D9_VARYING_USAGE(D3D9_VARYING_TEXCOORD, 0);
   case D3D9_VARYING_SLOT_COLOR1:
      return usage != D3D9_VARYING_USAGE(D3D9_VARYING_COLOR, 1);
   case D3D9_VARYING_SLOT_POINT_SIZE:
      return true;
   case D3D9_VARYING_SLOT_FOG:
      return usage != D3D9_VARYING_USAGE(D3D9_VARYING_FOG, 0);
   default:
      return false;
   }
}

static inline bool
d3d9_varying_slot_reserved(unsigned slot)
{
   return slot == D3D9_VARYING_SLOT_TEXCOORD0 ||
          slot == D3D9_VARYING_SLOT_COLOR1 ||
          slot == D3D9_VARYING_SLOT_POINT_SIZE ||
          slot == D3D9_VARYING_SLOT_FOG;
}

/* 表里登记的槽号；不在表里返回 D3D9_VARYING_DROP */
static inline unsigned
d3d9_varying_map_find(const struct d3d9_varying_map *map, uint16_t usage)
{
   for (unsigned k = 0; k < map->count; k++) {
      if (map->usage[k] == usage)
         return map->slot[k];
   }
   return D3D9_VARYING_DROP;
}

/* 像素着色器按 DCL 的先后登记一个 GENERIC 输入（usage 是用途码，generic 是式子给出的
 * 下标），返回它的槽号。已经换过槽的用途再登记时返回表里的槽号。槽用完时回
 * D3D9_VARYING_DROP（ps_3_0 最多十个输入，32 个槽减 4 个保留槽之后总有空槽，调用方
 * 仍按失败处理）。 */
static inline unsigned
d3d9_varying_map_add_input(struct d3d9_varying_map *map, uint16_t usage,
                           unsigned generic)
{
   unsigned slot = d3d9_varying_map_find(map, usage);

   if (slot != D3D9_VARYING_DROP)
      return slot;

   if (generic < D3D9_VARYING_GENERIC_SLOTS && !(map->used & (1u << generic)) &&
       !d3d9_varying_slot_reserved_for_other(generic, usage)) {
      map->used |= 1u << generic;
      return generic;
   }

   if (map->count >= D3D9_VARYING_MAP_MAX)
      return D3D9_VARYING_DROP;

   for (unsigned s = D3D9_VARYING_GENERIC_SLOTS; s-- > 0;) {
      if ((map->used & (1u << s)) || d3d9_varying_slot_reserved(s))
         continue;

      map->used |= 1u << s;
      map->usage[map->count] = usage;
      map->slot[map->count] = (uint8_t)s;
      map->count++;
      return s;
   }

   return D3D9_VARYING_DROP;
}

/* 顶点一侧（顶点着色器的输出、前端生成的着色器）一项 GENERIC 输出的槽号：表里有的取
 * 表里的；否则取式子的下标 generic，下标不小于 32、落在表里分出去的槽上或占了别的
 * 用途的保留槽时返回 D3D9_VARYING_DROP（像素着色器不读这一项）。map 为 NULL 按空表。 */
static inline unsigned
d3d9_varying_output_slot(const struct d3d9_varying_map *map, uint16_t usage,
                         unsigned generic)
{
   if (map) {
      const unsigned slot = d3d9_varying_map_find(map, usage);

      if (slot != D3D9_VARYING_DROP)
         return slot;

      for (unsigned k = 0; k < map->count; k++) {
         if (map->slot[k] == generic)
            return D3D9_VARYING_DROP;
      }
   }

   if (generic >= D3D9_VARYING_GENERIC_SLOTS ||
       d3d9_varying_slot_reserved_for_other(generic, usage))
      return D3D9_VARYING_DROP;

   return generic;
}

#ifdef __cplusplus
}
#endif

#endif
