/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-HEVC

/*
 * HEVC 的参考与 POC：参数段的 POC 与参考有效位、错误参考、参考帧与参考 colmv
 * 的地址、POC 高位段，以及 reg021 的 error_intra_mode。
 *
 * 参考的选取按硬件参考集模式：RefPicList 的十五项按 DXVA 的次序对应 reg067～082
 * 与 reg099 的前十五位，第十六格写 0。有效参考（bPicEntry 不是 0xFF 或 0x7F）
 * 的 POC 原样写；空槽的 POC 写 0。参考表面缺失、colmv 无效，或行距、对齐高度、
 * 位深与当前表面不同的槽换成错误参考的地址与 colmv，空槽也换成错误参考的地址与
 * colmv，因此任何参考地址都不为 0。
 *
 * 错误参考取 POC 与当前帧最接近的有效参考（距离相同取列表中靠前的一项）。一个
 * 有效参考也没有时，调用方在 Gray 里给了完整的灰色表面（亮度与 colmv 地址都非 0）
 * 就用它，reg021 的 error_intra_mode 写 0、POC 高位不写 3；没有给时错误参考就是
 * 当前帧，reg021 的 error_intra_mode 置 1。错误参考
 * 是当前帧时，换成错误参考的槽把 POC 高位的对应格写 3，与当前帧的 POC 分开。
 *
 * 写表直接追加到已初始化的 RKG_VID_SUB_PRIV（经 vcodec_regs.c 的公共追加函数），
 * 不排序、不核对；调用方在写完其余段之后调 vcodec_wtab_finish。失败时表的条目数
 * 恢复为调用前的值，出参带写表层的字段名、取值、寄存器偏移与原因码。
 */

#include <string.h>

#include "vcodec_hevc.h"
#include "vdpu381_hevc_regs.h"
#include "vcodec_wtab.h"

/* DXVA 的 RefPicList 有十五项，硬件有十六个参考格。 */
#define REF_LIST_COUNT      VCODEC_HEVC_REF_LIST_COUNT
#define REF_SLOT_COUNT      16u

/* 空参考槽的 bPicEntry：0xFF 是"未指定"，0x7F 的 Index7Bits 是"无效"。 */
#define REF_ENTRY_UNSPEC    0xFFu
#define REF_ENTRY_INVALID   0x7Fu

/* reg021 的固定两位：帧间错误处理方式为 0（按 MPP 的取值），去块错误处理打开。 */
#define ERROR_INTER_PRC     0u
#define ERROR_DEB_EN        1u

static uint32_t
reject (VCODEC_HEVC_ERROR *Err, uint32_t Code, const char *Field,
        uint32_t Value)
{
   if (Err != NULL) {
      Err->Code  = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

/* bPicEntry 是否指向一个参考：0xFF 与 0x7F 都不是。 */
static int
entry_valid (const DXVA_PicEntry_HEVC *Entry)
{
   return Entry->bPicEntry != REF_ENTRY_UNSPEC &&
          Entry->bPicEntry != REF_ENTRY_INVALID;
}

/* 表面是否已经分配：亮度与 colmv 的 GPU 地址都不为 0。 */
static int
surface_present (const VCODEC_HEVC_SURFACE *Surface)
{
   return Surface->LumaGpu != 0u && Surface->ColmvGpu != 0u;
}

/*
 * 参考是否可用：表面已分配、colmv 有效，且行距、对齐高度与位深都与当前表面
 * 相同。硬件对全部参考只用一套行距与亮度平面大小（reg018～020，取自输出表面），
 * 布局不同的参考会按输出的行距读错位置，所以按缺失处理。
 */
static int
surface_usable (const VCODEC_HEVC_SURFACE *Surface,
                const VCODEC_HEVC_SURFACE *Current)
{
   return surface_present(Surface) && Surface->ColmvValid != 0u &&
          Surface->Stride == Current->Stride &&
          Surface->HeightAligned == Current->HeightAligned &&
          Surface->BitDepth == Current->BitDepth;
}

/*
 * 选错误参考：遍历 RefPicList，可用参考中 POC 与当前帧的差最小者当选，差相同
 * 时保留先遇到的一项。没有可用参考时：Gray 的亮度与 colmv 地址都非 0 就用
 * Gray（*GrayOut 置 1），否则返回当前帧，IntraOut 置 1。缺失的参考（表面不存在、
 * colmv 无效或布局与当前表面不同）记进 MissingOut 的位图，不参与挑选。
 */
static void
pick_error_ref (const DXVA_PicParams_HEVC *Pic,
                const VCODEC_HEVC_SURFACE *Surfaces, uint32_t Curr,
                const VCODEC_HEVC_SURFACE *Gray,
                uint32_t *ErrorOut, uint32_t *IntraOut,
                uint32_t *MissingOut, uint32_t *GrayOut)
{
   int64_t  Best = -1;
   uint32_t i;

   *ErrorOut = Curr;
   *IntraOut = 1u;
   *MissingOut = 0u;
   *GrayOut = 0u;

   for (i = 0u; i < REF_LIST_COUNT; i++) {
      uint32_t Index = Pic->RefPicList[i].Index7Bits;
      int64_t  Diff;
      int64_t  Distance;

      if (!entry_valid(&Pic->RefPicList[i]))
         continue;
      if (!surface_usable(&Surfaces[Index], &Surfaces[Curr])) {
         *MissingOut |= 1u << i;
         continue;
      }

      Diff = (int64_t)Pic->PicOrderCntValList[i] -
             (int64_t)Pic->CurrPicOrderCntVal;
      Distance = Diff < 0 ? -Diff : Diff;
      if (Best < 0 || Distance < Best) {
         Best = Distance;
         *ErrorOut = Index;
         *IntraOut = 0u;
      }
   }

   /* 没有可用参考：调用方给了完整的灰色表面就当错误参考（不是当前帧，
    * error_intra_mode 清 0），否则仍然返回当前帧。 */
   if (Best < 0 && Gray != NULL && Gray->LumaGpu != 0u && Gray->ColmvGpu != 0u) {
      *GrayOut = 1u;
      *IntraOut = 0u;
   }
}

uint32_t
vcodec_hevc_refs_write (const DXVA_PicParams_HEVC *Pic,
                        const VCODEC_HEVC_SURFACE *Surfaces,
                        const VCODEC_HEVC_SURFACE *Gray,
                        RKG_VID_SUB_PRIV *Table,
                        VCODEC_HEVC_REFS *Out, VCODEC_HEVC_ERROR *Err)
{
   uint32_t Luma[REF_SLOT_COUNT];
   uint32_t Colmv[REF_SLOT_COUNT];
   uint32_t Poc[REF_SLOT_COUNT];
   uint32_t High[5];
   uint32_t Protected[REF_LIST_COUNT];
   uint32_t Valid = 0u;
   uint32_t Missing = 0u;
   uint32_t Intra = 1u;
   uint32_t GraySel = 0u;
   uint32_t ErrorLuma, ErrorColmv;
   uint32_t Curr, Error, Ret, i;
   uint16_t Count0;
   VCODEC_WTAB_ERROR W;

   if (Err != NULL) {
      Err->Code  = VCODEC_HEVC_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }
   memset(&W, 0, sizeof(W));
   if (Out != NULL) {
      Out->MissingRefs   = 0u;
      Out->ValidRefs     = 0u;
      Out->ErrorRef      = 0u;
      Out->ErrorIsCurrent = 0u;
      Out->ErrorIntraMode = 0u;
      Out->ErrorGray     = 0u;
   }

   if (Pic == NULL)
      return reject(Err, VCODEC_HEVC_REJ_PIC_NULL, "pic", 0u);
   if (Table == NULL)
      return reject(Err, VCODEC_HEVC_REJ_TABLE_NULL, "refs.table", 0u);
   if (Surfaces == NULL)
      return reject(Err, VCODEC_HEVC_REJ_SURFACE_NULL, "refs.surfaces", 0u);
   if (Pic->CurrPic.bPicEntry == REF_ENTRY_UNSPEC)
      return reject(Err, VCODEC_HEVC_REJ_CUR_PIC, "CurrPic",
                    Pic->CurrPic.bPicEntry);
   if (Pic->CurrPic.Index7Bits == REF_ENTRY_INVALID)
      return reject(Err, VCODEC_HEVC_REJ_CUR_PIC, "CurrPic.Index7Bits",
                    Pic->CurrPic.Index7Bits);

   Curr = Pic->CurrPic.Index7Bits;
   if (!surface_present(&Surfaces[Curr]))
      return reject(Err, VCODEC_HEVC_REJ_CUR_PIC, "CurrPic.Index7Bits", Curr);

   Count0 = Table->Count;
   pick_error_ref(Pic, Surfaces, Curr, Gray, &Error, &Intra, &Missing,
                  &GraySel);

   /* 错误参考的地址：选中灰色表面时取 Gray（它不是 Surfaces 里的一项，没有
    * 下标），否则按选出的下标取（含当前帧）。 */
   if (GraySel) {
      ErrorLuma  = Gray->LumaGpu;
      ErrorColmv = Gray->ColmvGpu;
   } else {
      ErrorLuma  = Surfaces[Error].LumaGpu;
      ErrorColmv = Surfaces[Error].ColmvGpu;
   }

   /*
    * 每个参考格的地址、colmv、POC 与 POC 高位。Protected 为 1 表示该槽换成了
    * 错误参考且错误参考是当前帧，它的 POC 高位写 3；错误参考是灰色表面时不写
    * 3。
    */
   for (i = 0u; i < REF_LIST_COUNT; i++) {
      uint32_t Index = Pic->RefPicList[i].Index7Bits;
      int      Valid_entry = entry_valid(&Pic->RefPicList[i]);
      int      Usable = Valid_entry &&
                        surface_usable(&Surfaces[Index], &Surfaces[Curr]);
      int      Replaced = !Usable;

      Poc[i] = Valid_entry ? (uint32_t)Pic->PicOrderCntValList[i] : 0u;
      if (Usable) {
         Luma[i] = Surfaces[Index].LumaGpu;
         Colmv[i] = Surfaces[Index].ColmvGpu;
         Valid |= 1u << VDPU381_HEVC_REF_VALID_SHIFT(i);
      } else {
         Luma[i] = ErrorLuma;
         Colmv[i] = ErrorColmv;
         if (Valid_entry)
            Valid |= 1u << VDPU381_HEVC_REF_VALID_SHIFT(i);
      }
      Protected[i] = (Replaced && !GraySel && Error == Curr) ? 1u : 0u;
   }

   /* 第十六格不是 RefPicList 的项，POC 写 0，地址填错误参考，不留 0 地址。 */
   Poc[REF_LIST_COUNT] = 0u;
   Luma[REF_LIST_COUNT] = ErrorLuma;
   Colmv[REF_LIST_COUNT] = ErrorColmv;

   memset(High, 0, sizeof(High));
   for (i = 0u; i < REF_LIST_COUNT; i++) {
      if (Protected[i])
         High[i / VDPU381_POC_HIGH_REFS_PER_REG] |=
             VDPU381_HEVC_POC_HIGH_SELF << VDPU381_POC_HIGH_REF_SHIFT(i);
   }

#define VALUE_ADD(reg, value)                                                  \
   do {                                                                        \
      Ret = vdpu381_add_value(Table, (reg), (value), &W);                      \
      if (Ret != VCODEC_WTAB_OK)                                               \
         goto rollback;                                                        \
   } while (0)

#define ADDR_ADD(reg, iova)                                                    \
   do {                                                                        \
      Ret = vdpu381_add_addr(Table, (reg), (iova), &W);                        \
      if (Ret != VCODEC_WTAB_OK)                                               \
         goto rollback;                                                        \
   } while (0)

   /* reg021：错误参考是灰色表面或可用参考时 error_intra_mode 为 0，错误参考
    * 是当前帧时为 1。 */
   VALUE_ADD(VDPU381_REG_ERROR_CTRL,
             vdpu381_field_pack(ERROR_INTER_PRC,
                                VDPU381_REG021_INTER_ERROR_PRC_MODE_SHIFT,
                                VDPU381_REG021_INTER_ERROR_PRC_MODE_WIDTH) |
             vdpu381_field_pack(Intra,
                                VDPU381_REG021_ERROR_INTRA_MODE_SHIFT,
                                VDPU381_REG021_ERROR_INTRA_MODE_WIDTH) |
             vdpu381_field_pack(ERROR_DEB_EN,
                                VDPU381_REG021_ERROR_DEB_EN_SHIFT,
                                VDPU381_REG021_ERROR_DEB_EN_WIDTH));

   VALUE_ADD(VDPU381_REG_CUR_TOP_POC,
             (uint32_t)Pic->CurrPicOrderCntVal);

   for (i = 0u; i < VDPU381_HEVC_REF_POC_COUNT; i++)
      VALUE_ADD(VDPU381_HEVC_REF_POC_REG(i), Poc[i]);

   VALUE_ADD(VDPU381_REG_HEVC_REF_VALID, Valid);

   VALUE_ADD(VDPU381_REG_HEVC_REF_SAME_LAYER,
             vdpu381_field_pack(0xFFFFu,
                                VDPU381_REG103_HEVC_REF_SAME_LAYER_SHIFT,
                                VDPU381_REG103_HEVC_REF_SAME_LAYER_WIDTH));

   ADDR_ADD(VDPU381_REG_ERROR_REF_BASE, ErrorLuma);

   for (i = 0u; i < REF_SLOT_COUNT; i++)
      ADDR_ADD(VDPU381_REG_REF_BASE + 4u * i, Luma[i]);

   for (i = 0u; i < REF_SLOT_COUNT; i++)
      ADDR_ADD(VDPU381_REG_REF_COLMV_BASE + 4u * i, Colmv[i]);

   /* 前十五格落在 reg200、reg201；reg202、reg203 与当前图的 reg204 写 0。 */
   for (i = 0u; i < 5u; i++)
      VALUE_ADD(VDPU381_REG_REF_POC_HIGH + 4u * i, High[i]);

#undef VALUE_ADD
#undef ADDR_ADD

   if (Out != NULL) {
      Out->MissingRefs    = Missing;
      Out->ValidRefs      = Valid;
      Out->ErrorRef       = Error;
      /* 三个类别互斥：ErrorGray 为 1 是灰色表面；为 0 而 ErrorIsCurrent 为 1
       * 是当前帧；两者都为 0 是可用参考。 */
      Out->ErrorIsCurrent = (!GraySel && Error == Curr) ? 1u : 0u;
      Out->ErrorIntraMode = Intra;
      Out->ErrorGray      = GraySel;
   }

   return VCODEC_HEVC_OK;

rollback:
   Table->Count = Count0;
   return vcodec_hevc_reject_wtab(Err, &W);
}
