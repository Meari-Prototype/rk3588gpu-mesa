/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 间接执行（D3D12 的 ExecuteIndirect 改状态的命令签名）在命令缓冲上的状态，以及
 * 各打包处把本条命令的参数补进刚打包的那一份的命令流帮助函数。
 *
 * 前端对每条命令调一次间接绘制或间接派发。PanVK 仍然按 CPU 的状态打包推常量块、
 * 顶点与索引缓冲的描述符与内核参数；打包处读本头的状态，把本条命令的参数补进刚
 * 打包的那一份。不生效时（不是逐条展开的命令、或签名不改状态）补丁处一条指令也
 * 不录。签名带索引缓冲项时同一条命令按索引位宽录两遍，各遍的位宽与图元重启是 CPU
 * 已知的常数，读取处按这一遍的值补参数。
 *
 * 补丁表的布局在 panvk_d3d12_core.h（内部接口头 panvk_d3d12.h 里 PanVK 核心也要用的
 * 小头，只含类型、宏与纯内联函数，可以单独包含；本头经 csf/panvk_cmd_buffer.h 进
 * PanVK 核心，因此只包含它、不包含 panvk_d3d12.h）：状态按指针存表，帮助函数按项
 * 读表。D3D12 前端（src/panfrost/d3d12/）另写一份相同的布局，两份由编译期断言核对。
 */
// 文档：D12-X12-ISTAT

#ifndef PANVK_ISTAT_H
#define PANVK_ISTAT_H

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

#include "vulkan/panvk_d3d12_core.h"

/* 补丁的目标（见 struct panvk_istat_state 的 rt_variant）：本头只存指针，不解引用，
 * 因此不必引 panvk_shader.h（它由包含本头的编译单元按需引入）。 */
struct panvk_shader_variant;

/* 正在录制的一条命令的间接执行状态。录制这条命令期间 active 为真：补丁处按 desc
 * 找到要改的项，cmd_addr 是这条命令的参数起点（前端算好的 GPU 地址），index 是它
 * 在 MaxCommandCount 里的序号（递增常量取它）。一条命令录完清掉。
 *
 * 签名带索引缓冲项时这一条命令录两遍（16 位与 32 位索引各一遍），ib_size_B 是正在
 * 录的这一遍的索引字节数；其余情形为 0。 */
struct panvk_istat_state {
   bool active;
   const struct panvk_d3d12_istat_desc *desc;
   uint64_t cmd_addr;
   uint32_t index;

   /* 这一遍的索引字节数：2 或 4。签名没有索引缓冲项时为 0。 */
   uint32_t ib_size_B;

   /* 按值传给预编译内核的参数里待补的索引缓冲字段：字段在参数结构里的字节偏移。
    * 调用处登记，dispatch_precomp 把参数拷进推常量块之后录补丁并清掉。valid 为假
    * 时下面的偏移不用。 */
   struct {
      bool valid;
      uint32_t addr_offset;
      uint32_t count_offset;
   } precomp_ib;

   /* 为真时顶点着色器的驱动集沿用已打包的那一份，不重新打包、不再录顶点缓冲的
    * 补丁。只在起始实例修正内核派发之后、重写图形状态的那一次 prepare_draw 期间
    * 为真：内核是计算作业，写过 IDVS 的 0～39 号暂存寄存器，图形状态因此全部置脏
    * 要重写；而驱动集里本条命令的属性偏移刚被内核改过，重新打包会丢掉这次修正。 */
   bool keep_vs_driver_set;

   /* 补丁只落到这一个着色器变体上（间接光追派发一项），为空表示不限定（绘制、网格
    * 派发与计算派发三项）。光追派发的每条命令经 CmdTraceRaysIndirect2KHR 先用内部
    * 计算着色器把三个维度换算成组数，那只着色器也读推常量；补丁落到它的块上会改掉
    * 它的入参，因此光追一支把光追管线的着色器变体记在这里，打包处只补它。 */
   const struct panvk_shader_variant *rt_variant;
};

/* 进入与离开"沿用驱动集"的区间（见 keep_vs_driver_set）。不生效的状态不进入：
 * 没有本条命令的驱动集可沿用。 */
static inline void
panvk_istat_keep_vs_driver_set_begin(struct panvk_istat_state *istat)
{
   istat->keep_vs_driver_set = istat->active;
}

static inline void
panvk_istat_keep_vs_driver_set_end(struct panvk_istat_state *istat)
{
   istat->keep_vs_driver_set = false;
}

/* 驱动集的打包处问：这一次要不要沿用已打包的那一份。 */
static inline bool
panvk_istat_vs_driver_set_kept(const struct panvk_istat_state *istat)
{
   return istat->active && istat->keep_vs_driver_set;
}

/* 补丁录在命令流上。命令流只在 v10 起有：更早的架构用 jm 后端，不包含本头里的
 * 帮助函数（那些架构的命令缓冲状态里也没有间接执行的状态这一项）。 */
#if PAN_ARCH >= 10

#include "genxml/cs_builder.h"

/* 推常量一侧的一个 64 位字在 FAU 里的字节数（panvk_shader.h 的 FAU_WORD_SIZE）。
 * 本头不引 panvk_shader.h：补丁只按位集与 sysval 的个数换算偏移，不需要着色器
 * 的其他字段，而包含方的编译单元不需要多一份着色器头的依赖。 */
#define PANVK_ISTAT_FAU_WORD_SIZE 8u

/* 推常量双字 dst 在块里的字节偏移，与 panvk_shader.h 的
 * shader_remapped_push_const_offset(shader, 4 × dst) 是同一个算式：sysval 先占
 * sysval_count 个 64 位字，其后是着色器读到的推常量字按 64 位字紧排。位集按 64 位
 * 字编号（第 d 个双字在第 d/2 位），前 64 个双字最多查到第 31 位。
 *
 * 这里按位集指针查而不能用 BITSET_PREFIX_SUM：后者取 ARRAY_SIZE，只接受数组，
 * 传进来的位集是着色器的成员、到这里已经退化成指针。 */
static inline uint32_t
panvk_istat_push_offset(const BITSET_WORD *used_push_consts,
                        uint32_t sysval_count, uint32_t dst)
{
   uint32_t words = 0;

   for (uint32_t w = 0; w < dst / 2u; w++)
      words += BITSET_TEST(used_push_consts, w) ? 1u : 0u;

   return sysval_count * PANVK_ISTAT_FAU_WORD_SIZE +
          words * PANVK_ISTAT_FAU_WORD_SIZE + (dst % 2u) * 4u;
}

/* 补丁表里有至少一项推常量字是这项位集读到的。块的其余项与这块无关，不算命中：
 * 补丁处按它决定录不录，没有命中时一条指令也不录。 */
static inline bool
panvk_istat_push_patch_hits(const struct panvk_d3d12_istat_desc *desc,
                            const BITSET_WORD *used_push_consts)
{
   assert(desc != NULL);

   for (uint32_t i = 0; i < desc->op_count; i++) {
      const struct panvk_d3d12_istat_op *op = &desc->ops[i];

      if (op->kind == PANVK_D3D12_ISTAT_PUSH32 &&
          BITSET_TEST(used_push_consts, op->dst / 2u))
         return true;
   }

   return false;
}

/* 这一块现在要不要补：状态生效，且补丁表里有这块读到的推常量字。 */
static inline bool
panvk_istat_push_patch_needed(const struct panvk_istat_state *istat,
                              const BITSET_WORD *used_push_consts)
{
   return istat->active && istat->desc != NULL &&
          panvk_istat_push_patch_hits(istat->desc, used_push_consts);
}

/* 补丁要不要落在这个着色器的块上：rt_variant 为空表示不限定（绘制、网格派发与计算
 * 派发三项）；非空时只有光追管线自己的那个着色器变体才补（间接光追派发一项，见
 * struct panvk_istat_state 的 rt_variant）。
 *
 * 比较按不透明指针做：本头不引 panvk_shader.h，取不到变体的定义，也不需要——两个
 * 指针来自同一个设备、同一个命令缓冲，指向同一对象才是同一个。 */
static inline bool
panvk_istat_push_patch_targets(const struct panvk_istat_state *istat,
                               const void *shader)
{
   return istat->rt_variant == NULL || (const void *)istat->rt_variant == shader;
}

/* 递增常量的值取本条命令在 MaxCommandCount 里的序号：CPU 侧把它写进推常量数据的
 * 那一格（补丁表里 INCR 项的 dst），命令流上不录指令。生效中且表里有 INCR 项时回
 * 真，其余情形什么也不写、回假。emit_push_patch 因此不必处理 INCR（见下面那段）。 */
static inline bool
panvk_istat_push_set_incrementing(const struct panvk_istat_state *istat,
                                  uint32_t *push)
{
   assert(istat != NULL);
   assert(push != NULL);

   if (!istat->active || istat->desc == NULL)
      return false;

   for (uint32_t i = 0; i < istat->desc->op_count; i++) {
      const struct panvk_d3d12_istat_op *op = &istat->desc->ops[i];

      if (op->kind == PANVK_D3D12_ISTAT_INCR) {
         push[op->dst] = istat->index;
         return true;
      }
   }

   return false;
}

/* 把本条命令的推常量值补进刚打包的一块：对每个命中的推常量项，从命令地址加该项的
 * 源偏移载入 32 位，存到块里该着色器读它的位置；最后等存储完成，之后发读这一块的
 * 作业。三个暂存寄存器由调用处给（一个存数据、两个存地址），在该处不承载别的值。
 * 没有命中的项时一条指令也不录。递增常量不在这里处理：它的值在 CPU 上已经写进
 * 推常量数据（见上面的 panvk_istat_push_set_incrementing）。 */
static inline void
panvk_istat_emit_push_patch(struct cs_builder *b,
                            const struct panvk_d3d12_istat_desc *desc,
                            const BITSET_WORD *used_push_consts,
                            uint32_t sysval_count, uint64_t push_addr,
                            uint64_t cmd_addr, struct cs_index data,
                            struct cs_index cmd_addr_reg,
                            struct cs_index push_addr_reg)
{
   assert(data.size == 1 && cmd_addr_reg.size == 2 && push_addr_reg.size == 2);

   if (!panvk_istat_push_patch_hits(desc, used_push_consts))
      return;

   cs_move64_to(b, cmd_addr_reg, cmd_addr);
   cs_move64_to(b, push_addr_reg, push_addr);

   for (uint32_t i = 0; i < desc->op_count; i++) {
      const struct panvk_d3d12_istat_op *op = &desc->ops[i];

      if (op->kind != PANVK_D3D12_ISTAT_PUSH32 ||
          !BITSET_TEST(used_push_consts, op->dst / 2u))
         continue;

      /* 存储读刚载入的那个寄存器：cs_src32 发现它有待完成的载入，先等载入完成。 */
      cs_load32_to(b, data, cmd_addr_reg, op->src_offset);
      cs_store32(b, data, push_addr_reg,
                 panvk_istat_push_offset(used_push_consts, sysval_count,
                                         op->dst));
   }

   cs_flush_stores(b);
}

/* ---- 顶点缓冲的补丁 ---- */

/* 驱动集里缓冲描述符与属性描述符的字节偏移（v10 的 BUFFER 与 ATTRIBUTE，每个描述
 * 符 32 字节）：缓冲描述符在 (vb_offset + 槽号) × 32，Size 在 +4、Address 在 +8；
 * 属性在位置号 × 32，字 0（格式）在 +0、Offset 在 +8、Stride 在 +16。 */
#define PANVK_ISTAT_DESC_SIZE 32u
#define PANVK_ISTAT_VB_SIZE_OFFSET 4
#define PANVK_ISTAT_VB_ADDRESS_OFFSET 8
#define PANVK_ISTAT_ATTRIB_WORD0_OFFSET 0
#define PANVK_ISTAT_ATTRIB_OFFSET_OFFSET 8
#define PANVK_ISTAT_ATTRIB_STRIDE_OFFSET 16

/* 被改写的槽上的属性：CPU 侧的打包处按管线状态与本条命令的补丁表填好，录补丁时
 * 按位置号逐个写驱动集。 */
struct panvk_istat_vb_patch {
   /* 位 i 置 1 表示位置号 i 在被改写的槽上，下面三项的项有效。 */
   uint32_t attrib_mask;

   /* 位置号到槽号。 */
   uint8_t attrib_slot[PANVK_D3D12_ISTAT_ZERO_FORMAT_COUNT];

   /* 地址为 0 时写进去的"取零"属性描述符的字 0：格式取补丁表按位置号给的取零
    * 格式、偏移 0，其余字段与载入的那一份相同。 */
   uint32_t attrib_zero_word0[PANVK_D3D12_ISTAT_ZERO_FORMAT_COUNT];

   /* 为真时这个属性的步长写 0，不写载入的值：除数为 0 的逐实例属性硬件读不到步
    * 长，原代码也写 0（见 panvk_vX_cmd_draw.c 的 emit_vs_attrib）。 */
   bool attrib_stride_zero[PANVK_D3D12_ISTAT_ZERO_FORMAT_COUNT];
};

/* 补丁表里有没有顶点缓冲项。有的话每条命令要重新打包驱动集，并在驱动集打包之后
 * 录一次补丁。 */
static inline bool
panvk_istat_desc_has_vb_ops(const struct panvk_d3d12_istat_desc *desc)
{
   for (uint32_t i = 0; i < desc->op_count; i++) {
      if (desc->ops[i].kind == PANVK_D3D12_ISTAT_VB)
         return true;
   }

   return false;
}

/* 本条命令要不要补驱动集：状态生效，且补丁表里有顶点缓冲项。 */
static inline bool
panvk_istat_vb_patch_needed(const struct panvk_istat_state *istat)
{
   return istat->active && istat->desc != NULL &&
          panvk_istat_desc_has_vb_ops(istat->desc);
}

/* 顶点缓冲槽 slot 是不是本条命令的补丁表改写的槽。 */
static inline bool
panvk_istat_vb_slot_changed(const struct panvk_istat_state *istat, uint32_t slot)
{
   if (!istat->active || istat->desc == NULL)
      return false;

   for (uint32_t i = 0; i < istat->desc->op_count; i++) {
      const struct panvk_d3d12_istat_op *op = &istat->desc->ops[i];

      if (op->kind == PANVK_D3D12_ISTAT_VB && op->dst == slot)
         return true;
   }

   return false;
}

/* 把本条命令的顶点缓冲视图补进一份驱动集。对每个被改写的槽，从命令里载入缓冲地
 * 址（64 位）、大小与步长；地址为 0 时这一槽写设备级全零顶点缓冲的地址与字节数、
 * 该槽各属性"取零"那一份描述符的字 0 与字 2（偏移 0）、步长 0，否则写载入的地
 * 址、大小与该槽各属性的步长。最后等存储完成，之后才发读这份驱动集的作业。
 *
 * 五个暂存寄存器由调用处给，在该处不承载别的值：一个存载入的数据与立即数，一个
 * 存载入的步长（地址为 0 的那一支不用），三个 64 位的分别存命令地址、驱动集地址
 * 与载入的缓冲地址（地址为 0 时这里换成全零缓冲的地址）。写进去的偏移都在存储指
 * 令的 16 位有符号数范围内：驱动集最大约 3 KB。
 *
 * 补丁表里没有顶点缓冲项时一条指令也不录。 */
static inline void
panvk_istat_emit_vb_patch(struct cs_builder *b,
                          const struct panvk_d3d12_istat_desc *desc,
                          const struct panvk_istat_vb_patch *patch,
                          uint32_t vb_offset, uint64_t set_addr,
                          uint64_t cmd_addr, uint64_t zero_vb_addr,
                          uint64_t zero_vb_size, struct cs_index data,
                          struct cs_index stride, struct cs_index vb_addr,
                          struct cs_index set_addr_reg,
                          struct cs_index cmd_addr_reg)
{
   assert(patch != NULL && desc != NULL);
   assert(data.size == 1 && stride.size == 1 && vb_addr.size == 2 &&
          set_addr_reg.size == 2 && cmd_addr_reg.size == 2);

   if (!panvk_istat_desc_has_vb_ops(desc))
      return;

   cs_move64_to(b, cmd_addr_reg, cmd_addr);
   cs_move64_to(b, set_addr_reg, set_addr);

   for (uint32_t i = 0; i < desc->op_count; i++) {
      const struct panvk_d3d12_istat_op *op = &desc->ops[i];

      if (op->kind != PANVK_D3D12_ISTAT_VB)
         continue;

      const int desc_offset = PANVK_ISTAT_DESC_SIZE * (vb_offset + op->dst);

      cs_load64_to(b, vb_addr, cmd_addr_reg, op->src_offset);
      cs_load32_to(b, data, cmd_addr_reg, op->src_offset + 8);
      cs_load32_to(b, stride, cmd_addr_reg, op->src_offset + 12);

      cs_if(b, MALI_CS_CONDITION_EQUAL, vb_addr) {
         /* 地址为 0：这一槽按未绑定处理，写出全 0。 */
         cs_move32_to(b, data, (uint32_t)zero_vb_size);
         cs_store32(b, data, set_addr_reg,
                    desc_offset + PANVK_ISTAT_VB_SIZE_OFFSET);

         cs_move64_to(b, vb_addr, zero_vb_addr);
         cs_store64(b, vb_addr, set_addr_reg,
                    desc_offset + PANVK_ISTAT_VB_ADDRESS_OFFSET);

         for (uint32_t a = 0; a < PANVK_D3D12_ISTAT_ZERO_FORMAT_COUNT; a++) {
            const int attrib_offset = PANVK_ISTAT_DESC_SIZE * a;

            if (!(patch->attrib_mask & BITFIELD_BIT(a)) ||
                patch->attrib_slot[a] != op->dst)
               continue;

            cs_move32_to(b, data, patch->attrib_zero_word0[a]);
            cs_store32(b, data, set_addr_reg,
                       attrib_offset + PANVK_ISTAT_ATTRIB_WORD0_OFFSET);

            cs_move32_to(b, data, 0);
            cs_store32(b, data, set_addr_reg,
                       attrib_offset + PANVK_ISTAT_ATTRIB_OFFSET_OFFSET);
            cs_store32(b, data, set_addr_reg,
                       attrib_offset + PANVK_ISTAT_ATTRIB_STRIDE_OFFSET);
         }
      } cs_else(b) {
         cs_store32(b, data, set_addr_reg,
                    desc_offset + PANVK_ISTAT_VB_SIZE_OFFSET);
         cs_store64(b, vb_addr, set_addr_reg,
                    desc_offset + PANVK_ISTAT_VB_ADDRESS_OFFSET);

         for (uint32_t a = 0; a < PANVK_D3D12_ISTAT_ZERO_FORMAT_COUNT; a++) {
            if (!(patch->attrib_mask & BITFIELD_BIT(a)) ||
                patch->attrib_slot[a] != op->dst)
               continue;

            if (patch->attrib_stride_zero[a])
               cs_move32_to(b, data, 0);

            cs_store32(b, patch->attrib_stride_zero[a] ? data : stride,
                       set_addr_reg, PANVK_ISTAT_DESC_SIZE * a +
                                      PANVK_ISTAT_ATTRIB_STRIDE_OFFSET);
         }
      }
   }

   cs_flush_stores(b);
}

/* ---- 逐实例属性的起始实例修正 ---- */

/* 起始实例修正内核是计算作业，发在顶点/分块命令流上。v10 的计算与 IDVS 共用 0～39
 * 号暂存寄存器（资源表、推常量、SPD、TSD 与绘制参数），派发处只把对应的图形状态置
 * 脏。内核又只能在本条命令的驱动集打包、补丁录完之后派发，即 prepare_draw 已经写过
 * 这些寄存器之后。所以派发之后要按置脏的状态再走一遍 prepare_draw，驱动集沿用内核
 * 改过的那一份（keep_vs_driver_set），之后才发 RUN_IDVS。不重写时 RUN_IDVS 读到的
 * 是内核的资源表、推常量与着色器，一个像素也画不出。
 *
 * 起始实例修正内核（libpan 的 panlib_istat_instance_offsets）的四个参数：本条命令
 * 驱动集的 GPU 地址、这条命令的绘制参数地址、要加偏移的属性位置号掩码、是否带索引
 * （带索引时起始实例在第 4 个字，否则第 3 个）。
 *
 * 布局与 pregen 生成的 panlib_istat_instance_offsets_args 相同：四项、24 字节、没有
 * 填充。派发处按字段抄进那一份。 */
struct panvk_istat_instance_args {
   uint64_t driver_set;
   uint64_t draw_params;
   uint32_t attrib_mask;
   uint32_t indexed;
};

/* 位置号在 binding 槽上的属性要不要加起始实例的偏移：在被签名改写的槽上，且按实例
 * 取值。按顶点取值的属性不随实例变化，不加。 */
static inline bool
panvk_istat_instance_attrib(const struct panvk_istat_state *istat,
                            uint32_t binding, bool per_instance)
{
   return per_instance && panvk_istat_vb_slot_changed(istat, binding);
}

/* 这条命令要不要派发起始实例修正的内核，要的话填出参数：状态生效、补丁表里有顶点
 * 缓冲项、被改写的槽上有逐实例属性（mask 非 0）。三者缺一个都不派发，args 不动。 */
static inline bool
panvk_istat_instance_args(const struct panvk_istat_state *istat,
                          uint64_t driver_set, uint64_t draw_params,
                          uint32_t attrib_mask, bool indexed,
                          struct panvk_istat_instance_args *args)
{
   if (!panvk_istat_vb_patch_needed(istat) || attrib_mask == 0)
      return false;

   *args = (struct panvk_istat_instance_args){
      .driver_set = driver_set,
      .draw_params = draw_params,
      .attrib_mask = attrib_mask,
      .indexed = indexed ? 1u : 0u,
   };

   return true;
}

/* ---- 索引缓冲的补丁 ---- */

/* PanVK 的空索引缓冲（见 panvk_vX_cmd_draw.c 的 CmdBindIndexBuffer2）：地址非 0、
 * 字节数 0，越界读回 0。命令里的地址为 0 时（D3D12 的空视图）写这一对值，与直接
 * 绘制按空视图绑定索引缓冲的写法相同。 */
#define PANVK_ISTAT_EMPTY_IB_ADDR 0x1000ull

/* 改索引缓冲的签名每条命令录两遍：第 0 遍按 16 位索引，第 1 遍按 32 位。两遍的
 * 索引字节数、图元重启与守卫要看的一侧都是 CPU 已知的常数；守卫按命令里的
 * DXGI_FORMAT 选一遍（42 = R32_UINT 走 32 位那一遍，其余走 16 位那一遍）。 */
#define PANVK_ISTAT_IB_PASS_COUNT 2u

static inline uint32_t
panvk_istat_ib_pass_size(unsigned pass)
{
   assert(pass < PANVK_ISTAT_IB_PASS_COUNT);

   return pass == 0 ? 2u : 4u;
}

static inline bool
panvk_istat_ib_pass_restart(const struct panvk_d3d12_istat_desc *desc,
                            unsigned pass)
{
   assert(desc != NULL && pass < PANVK_ISTAT_IB_PASS_COUNT);

   return pass == 0 ? desc->restart16 : desc->restart32;
}

/* 第 pass 遍是不是 32 位索引那一遍，即格式守卫要看的一侧。 */
static inline bool
panvk_istat_ib_pass_32(unsigned pass)
{
   assert(pass < PANVK_ISTAT_IB_PASS_COUNT);

   return pass == 1;
}

/* 索引字节数换成元素数的右移位数：16 位索引右移 1 位、32 位右移 2 位。 */
static inline unsigned
panvk_istat_ib_shift(uint32_t size_B)
{
   assert(size_B == 2 || size_B == 4);

   return size_B == 2 ? 1u : 2u;
}

/* 索引缓冲项的命令内源偏移，没有这一项时回 -1。签名一侧已核最多一项。 */
static inline int
panvk_istat_ib_op_src(const struct panvk_d3d12_istat_desc *desc)
{
   for (uint32_t i = 0; i < desc->op_count; i++) {
      if (desc->ops[i].kind == PANVK_D3D12_ISTAT_IB)
         return (int)desc->ops[i].src_offset;
   }

   return -1;
}

/* 本条命令要不要补索引缓冲：状态生效，且补丁表里有索引缓冲项。 */
static inline bool
panvk_istat_ib_patch_needed(const struct panvk_istat_state *istat)
{
   return istat->active && istat->desc != NULL &&
          panvk_istat_ib_op_src(istat->desc) >= 0;
}

/* 在命令流上把 src 右移 bits 位（1 或 2），结果写 dst。v10 的运算只有加立即数、
 * UMIN32 与"寄存器与 0 比较"的条件分支，没有移位：从第 31 位往下逐位试，先减
 * 2^i，为负说明这一位是 0，加回去；否则把商里对应的位加 1。第 31 位是符号位，不
 * 用减。写法与 panvk_vX_cmd_draw.c 里模拟乘法的那一段相同。
 *
 * src 可以与 dst 是同一个寄存器（先抄进 tmp）；tmp 是另一个 32 位暂存。三个寄存器
 * 在调用处不承载别的值。 */
static inline void
panvk_istat_emit_shr(struct cs_builder *b, struct cs_index dst,
                     struct cs_index src, struct cs_index tmp, unsigned bits)
{
   assert(bits == 1 || bits == 2);
   assert(dst.size == 1 && src.size == 1 && tmp.size == 1);

   cs_move_reg32(b, tmp, src);
   cs_move32_to(b, dst, 0);

   /* 第 31 位：值为负说明这一位是 1。剩余值加上 2^31 在 32 位上等于减掉它。 */
   cs_if(b, MALI_CS_CONDITION_LESS, tmp) {
      cs_add32(b, tmp, tmp, (int32_t)(1u << 31));
      cs_add32(b, dst, dst, (int32_t)(1u << (31u - bits)));
   }

   /* 第 30 位往下到第 bits 位：第 bits - 1 位及以下是右移丢掉的部分。 */
   for (uint32_t i = 30; i >= bits; i--) {
      cs_add32(b, tmp, tmp, -(int32_t)(1u << i));

      cs_if(b, MALI_CS_CONDITION_LESS, tmp) {
         cs_add32(b, tmp, tmp, (int32_t)(1u << i));
      } cs_else(b) {
         cs_add32(b, dst, dst, (int32_t)(1u << (i - bits)));
      }
   }
}

/* 把本条命令的索引缓冲视图补进两个寄存器：地址（64 位）与字节数（32 位）。地址为
 * 0 时改写地址 0x1000、字节数 0。三个暂存寄存器由调用处给，在该处不承载别的值：
 * 命令地址（64 位）、载入的缓冲地址（64 位）、载入的字节数（32 位）。只动寄存器，
 * 没有存储，不另等。 */
static inline void
panvk_istat_emit_ib_regs(struct cs_builder *b,
                         const struct panvk_istat_state *istat,
                         struct cs_index addr_dst, struct cs_index size_dst,
                         struct cs_index cmd_addr_reg, struct cs_index addr_reg,
                         struct cs_index data_reg)
{
   assert(addr_dst.size == 2 && size_dst.size == 1);
   assert(cmd_addr_reg.size == 2 && addr_reg.size == 2 && data_reg.size == 1);

   if (!panvk_istat_ib_patch_needed(istat))
      return;

   const int src = panvk_istat_ib_op_src(istat->desc);

   cs_move64_to(b, cmd_addr_reg, istat->cmd_addr);
   cs_load64_to(b, addr_reg, cmd_addr_reg, src);
   cs_load32_to(b, data_reg, cmd_addr_reg, src + 8);

   cs_if(b, MALI_CS_CONDITION_EQUAL, addr_reg) {
      /* 空视图：与直接绘制绑空索引缓冲的写法相同。 */
      cs_move64_to(b, addr_dst, PANVK_ISTAT_EMPTY_IB_ADDR);
      cs_move32_to(b, size_dst, 0);
   } cs_else(b) {
      cs_move_reg64(b, addr_dst, addr_reg);
      cs_move_reg32(b, size_dst, data_reg);
   }
}

/* 把本条命令的索引缓冲视图补进一块 GPU 地址已知的内核参数：地址字段（8 字节）与
 * 元素数字段（4 字节），两个字段在参数结构里的字节偏移由调用处给。元素数由命令里
 * 的字节数右移本遍的位数模拟（panvk_istat_emit_shr）；地址为 0 时地址写 0x1000、
 * 元素数写 0。四个暂存寄存器由调用处给，在该处不承载别的值：命令地址（64 位）、
 * 载入的缓冲地址（64 位）、载入的字节数与商（32 位）、右移的暂存（32 位）。命令
 * 地址不再需要之后那一个寄存器改存块地址。最后等存储完成，之后才发读这一块的
 * 作业。 */
static inline void
panvk_istat_emit_ib_block(struct cs_builder *b,
                          const struct panvk_istat_state *istat,
                          uint64_t block_addr, uint32_t addr_offset,
                          uint32_t count_offset, struct cs_index cmd_addr_reg,
                          struct cs_index addr_reg, struct cs_index data_reg,
                          struct cs_index tmp_reg)
{
   assert(cmd_addr_reg.size == 2 && addr_reg.size == 2);
   assert(data_reg.size == 1 && tmp_reg.size == 1);

   if (!panvk_istat_ib_patch_needed(istat))
      return;

   const int src = panvk_istat_ib_op_src(istat->desc);

   cs_move64_to(b, cmd_addr_reg, istat->cmd_addr);
   cs_load64_to(b, addr_reg, cmd_addr_reg, src);
   cs_load32_to(b, data_reg, cmd_addr_reg, src + 8);

   /* 命令地址不再需要，这个寄存器改存块地址。 */
   cs_move64_to(b, cmd_addr_reg, block_addr);

   cs_if(b, MALI_CS_CONDITION_EQUAL, addr_reg) {
      cs_move64_to(b, addr_reg, PANVK_ISTAT_EMPTY_IB_ADDR);
      cs_store64(b, addr_reg, cmd_addr_reg, addr_offset);

      cs_move32_to(b, data_reg, 0);
      cs_store32(b, data_reg, cmd_addr_reg, count_offset);
   } cs_else(b) {
      cs_store64(b, addr_reg, cmd_addr_reg, addr_offset);

      panvk_istat_emit_shr(b, data_reg, data_reg, tmp_reg,
                           panvk_istat_ib_shift(istat->ib_size_B));
      cs_store32(b, data_reg, cmd_addr_reg, count_offset);
   }

   cs_flush_stores(b);
}

/* 登记一个按值传给预编译内核的参数里要补的索引缓冲字段：参数结构的起点、地址字段
 * 与元素数字段的字节偏移。随后派发一次预编译内核，dispatch_precomp 把参数拷进推
 * 常量块之后录补丁并清掉登记。状态不生效时不登记。 */
static inline void
panvk_istat_precomp_ib_begin(struct panvk_istat_state *istat,
                             uint32_t addr_offset, uint32_t count_offset)
{
   if (!panvk_istat_ib_patch_needed(istat)) {
      istat->precomp_ib.valid = false;
      return;
   }

   istat->precomp_ib.valid = true;
   istat->precomp_ib.addr_offset = addr_offset;
   istat->precomp_ib.count_offset = count_offset;
}

/* dispatch_precomp 在把内核参数拷进推常量块之后、发读这一块的作业之前调用：登记
 * 过索引缓冲的待补时，把本条命令的地址与元素数写进块里参数结构的字段偏移处。四个
 * 暂存寄存器由调用处给，要求同 panvk_istat_emit_ib_block。没有登记时一条指令也不
 * 录；录过之后清掉登记。 */
static inline void
panvk_istat_precomp_ib_emit(struct cs_builder *b,
                            struct panvk_istat_state *istat,
                            uint64_t data_addr, struct cs_index cmd_addr_reg,
                            struct cs_index addr_reg, struct cs_index data_reg,
                            struct cs_index tmp_reg)
{
   if (!istat->precomp_ib.valid)
      return;

   panvk_istat_emit_ib_block(b, istat, data_addr, istat->precomp_ib.addr_offset,
                             istat->precomp_ib.count_offset, cmd_addr_reg,
                             addr_reg, data_reg, tmp_reg);
   istat->precomp_ib.valid = false;
}

#endif /* PAN_ARCH >= 10 */

#endif /* PANVK_ISTAT_H */
