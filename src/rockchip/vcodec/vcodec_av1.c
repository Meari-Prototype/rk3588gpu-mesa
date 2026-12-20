/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-AV1

/*
 * AV1 的入口（VDPU981）。
 *
 * 每帧一次：核对不支持的取值，核对本帧装得下调用方建解码器时的布局（解码器级块
 * 各段的偏移取这份布局），按本帧核对后处理器输出，核对并补零码流，调跨帧推导与
 * 各段，写入口负责的寄存器，按可写表逐条发出写表条目，出表前按内核的规则核对一遍。
 *
 * 写表是单元 2 的可写表：218 个偏移，按偏移升序，每个偏移一条，值可以为 0。
 * 可写表就是 MPP 寄存器结构中具名、号不大于 394 的寄存器，去掉内核自管的
 * swreg0、swreg1 与 64 位地址的高半；表只在 vcodec_wtab.c 里有一份，入口经
 * vcodec_wtab_vdpu981_writable 按序遍历它。高半寄存器由内核在启动序列写 0，条目
 * 里出现即被内核拒绝。
 *
 * 带地址标志的只有本帧用到的低半地址寄存器：当前帧的三个地址、全局运动、CDEF、
 * 超分辨率与环路恢复的列缓冲、tile 信息、码流、两张 CDF 表、两块 MC 同步、
 * 去块数据与控制、后处理器输出的两个地址，分段启用时加段图读地址（primary ref
 * 的 MI 网格与本帧不同时指向解码器级块的全 0 段图区），施加颗粒时
 * 加颗粒缓冲，帧间帧（含帧内块复制）加七个参考的三组地址。其余地址寄存器（左列
 * 缓冲、tile 方式输出的基址等）写普通值 0，因为硬件本帧不读它们。
 *
 * 帧内帧（KEY、INTRA_ONLY，且不是帧内块复制）不用参考：七个参考地址填的是当前
 * 帧，按普通值写，不标地址标志。帧间帧的缺失参考也填当前帧，但硬件会读这七个
 * 寄存器，故仍然标地址标志。
 *
 * 入口负责的寄存器：码流长度（寄存器 6）、缓冲长度（258）、起始偏移（259，写
 * 0），以及两档硬件超时（318、319）。起始位由 tile 段写寄存器 5。超时照主线与
 * MPP 写固定周期数 0xfffffff，不按像素数分档；两个寄存器都写周期数并置覆盖位。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <string.h>

#include "vcodec_av1.h"
#include "vcodec_wtab.h"

static const char *const av1_build_reason[] = {
   "OK",
   "POINTER",
   "ADDR",
   "PROFILE",
   "BIT_DEPTH",
   "CHROMA",
   "CUR_PIC",
   "SUPER_RES",
   "LAYOUT",
   "STREAM_CAP",
   "STATE",
   "FRAME",
   "TILE",
   "FILTER",
   "CDEF_LR",
   "REFS",
   "MFMV",
   "GM",
   "FG",
   "PP",
   "WTAB",
   "DECODER",
};

static uint32_t
reject (VCODEC_AV1_ERROR *Err, uint32_t Code, const char *Field,
        uint32_t Value)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

/* 写表出错：除字段名与取值之外，另给出出错条目的寄存器偏移与核对层的原因码。 */
static uint32_t
reject_wtab (VCODEC_AV1_ERROR *Err, const VCODEC_WTAB_ERROR *WErr,
             uint32_t Reg)
{
   if (Err != NULL) {
      Err->Reg = Reg;
      Err->SubCode = WErr->Code;
   }
   return reject(Err, VCODEC_AV1_BUILD_REJ_WTAB, WErr->Field, WErr->Value);
}

const char *
vcodec_av1_build_reason_name (uint32_t Code)
{
   if (Code < VCODEC_AV1_BUILD_REJ_TOTAL)
      return av1_build_reason[Code];
   return "?";
}

/*
 * 硬件超时的周期数。TimeoutThreshold 为 0 时取固定值 0xfffffff，不按像素数分档：
 * 主线 rockchip_vpu981_hw_av1_dec.c 与 MPP hal_av1d_vdpu.c 对 VDPU981 都给
 * 318、319 两个寄存器写 0xfffffff 并置覆盖位。TimeoutThreshold 非 0 时原样
 * 使用（故障用例写 1）；超过 31 位的值在周期字段里截成低 31 位，覆盖位仍为 1。
 */
#define AV1_TIMEOUT_CYCLES 0x0FFFFFFFu

static uint32_t
timeout_threshold (const VCODEC_AV1_BUILD_IN *In)
{
   return (In->TimeoutThreshold != 0u) ? In->TimeoutThreshold
                                       : AV1_TIMEOUT_CYCLES;
}

/*
 * 把一个地址写进寄存器值与“本帧用到”的标记。Flag 为 0 时只写值、不标地址
 * 标志（帧内帧的七个参考填的是当前帧，按普通值写）。地址不小于写表核对的上界
 * VCODEC_WTAB_IOVA_LIMIT 时拒绝：写表只存低半，高半由内核写 0，超过 32 位的地址
 * 会被静默截断；最上面 2 MiB 留给以后的 SRAM 行缓冲。地址为 0 不在这里
 * 拒绝：当前帧的三个地址在入口开头无条件核对（帧间帧的七个参考全部有效时
 * 参考帧段不回填当前帧，只有入口能拦住 0 地址），解码器级块、CDF 表与码流的
 * 地址也在入口开头核对，其余各段的地址在给出时已保证非 0。
 */
static uint32_t
put_addr (VCODEC_AV1_REG_SET *Set, uint8_t *Used, uint32_t Reg, uint64_t Addr,
          uint32_t Flag, const char *Field, VCODEC_AV1_ERROR *Err)
{
   uint32_t Index = (Reg >> 2) & (VCODEC_AV1_REG_COUNT - 1u);

   if (Addr >= (uint64_t)VCODEC_WTAB_IOVA_LIMIT)
      return reject(Err, VCODEC_AV1_BUILD_REJ_ADDR, Field, (uint32_t)Addr);

   Set->Value[Index] = (uint32_t)Addr;
   if (Flag != 0u)
      Used[Index] = 1u;
   return VCODEC_AV1_BUILD_OK;
}

/*
 * 本帧装得下调用方按 DecoderLayout 分配的缓冲：放大后的宽（DXVA 的 width）、高、
 * 位深与 tile 列数都不超过建解码器时的取值。编码宽不大于放大后的宽，上界随之满足；
 * 编码宽与高的逐帧下界是 VCODEC_AV1_FRAME_MIN_DIM（16，AV1 规范 5.9.8 与 MPP
 * 允许的最小帧尺寸），建解码器缓冲分配的布局下界仍是 VCODEC_AV1_MIN_DIM（64）。
 * 超出时写出字段与本帧的取值。
 */
static uint32_t
check_decoder_fit (const DXVA_PicParams_AV1 *Pp, const VCODEC_AV1_LAYOUT *Dl,
                   VCODEC_AV1_ERROR *Err)
{
   uint32_t CodedWidth = vcodec_av1_coded_width(Pp);

   if (CodedWidth < VCODEC_AV1_FRAME_MIN_DIM)
      return reject(Err, VCODEC_AV1_BUILD_REJ_LAYOUT, "coded_width",
                    CodedWidth);
   if (Pp->height < VCODEC_AV1_FRAME_MIN_DIM)
      return reject(Err, VCODEC_AV1_BUILD_REJ_LAYOUT, "height", Pp->height);
   if (Pp->width > Dl->Width)
      return reject(Err, VCODEC_AV1_BUILD_REJ_DECODER, "width", Pp->width);
   if (Pp->height > Dl->Height)
      return reject(Err, VCODEC_AV1_BUILD_REJ_DECODER, "height", Pp->height);
   if (Pp->bitdepth > Dl->BitDepth)
      return reject(Err, VCODEC_AV1_BUILD_REJ_DECODER, "bitdepth",
                    Pp->bitdepth);
   if (Pp->tiles.cols > Dl->TileCols)
      return reject(Err, VCODEC_AV1_BUILD_REJ_DECODER, "tiles.cols",
                    Pp->tiles.cols);
   return VCODEC_AV1_BUILD_OK;
}

uint32_t
vcodec_av1_build_ex (const VCODEC_AV1_BUILD_IN *In, VCODEC_AV1_BUILD_OUT *Out,
                     VCODEC_AV1_ERROR *Err)
{
   const VCODEC_AV1_DEC_BLOCK *Dec;
   VCODEC_AV1_PP_OUT     PpLayout;
   VCODEC_LAYOUT_ERROR   LErr;
   VCODEC_WTAB_ERROR     WErr;
   VCODEC_AV1_FRAME      Frame;
   VCODEC_AV1_TILE       Tile;
   VCODEC_AV1_FILTER     Filter;
   VCODEC_AV1_CDEF_LR    CdefLr;
   VCODEC_AV1_REFS       Refs;
   VCODEC_AV1_MFMV       Mfmv;
   VCODEC_AV1_GM         Gm;
   VCODEC_AV1_FG         Fg;
   VCODEC_AV1_PP         PpOut;
   VCODEC_AV1_REG_SET    Set;
   uint8_t               AddrUsed[VCODEC_AV1_REG_COUNT];
   uint32_t              CurTex, Height;
   uint32_t              FrameIsIntra, Intrabc, Timeout, Ret, i;
   uint32_t              WritableCount;
   const uint16_t       *Writable;
   uint64_t              StreamSize;

   if (Err != NULL) {
      Err->Code = VCODEC_AV1_BUILD_OK;
      Err->Field = NULL;
      Err->Value = 0u;
      Err->Reg = 0u;
      Err->SubCode = 0u;
   }
   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (In == NULL)
      return reject(Err, VCODEC_AV1_BUILD_REJ_POINTER, "in", 0u);
   if (In->Pp == NULL)
      return reject(Err, VCODEC_AV1_BUILD_REJ_POINTER, "pp", 0u);
   if (In->Priv == NULL)
      return reject(Err, VCODEC_AV1_BUILD_REJ_POINTER, "priv", 0u);
   if (In->Surfaces == NULL)
      return reject(Err, VCODEC_AV1_BUILD_REJ_POINTER, "surfaces", 0u);
   if (In->Tiles == NULL || In->TileCount == 0u)
      return reject(Err, VCODEC_AV1_BUILD_REJ_POINTER, "tiles",
                    In->Tiles == NULL ? 0u : In->TileCount);
   if (In->StreamCpu == NULL)
      return reject(Err, VCODEC_AV1_BUILD_REJ_POINTER, "stream.cpu", 0u);
   if (In->DecCpu == NULL)
      return reject(Err, VCODEC_AV1_BUILD_REJ_POINTER, "dec.cpu", 0u);
   if (In->DecoderLayout == NULL)
      return reject(Err, VCODEC_AV1_BUILD_REJ_POINTER, "decoder_layout", 0u);

   /* 不支持的取值逐一拒绝。tile 的个数、次序与覆盖范围由 tile 段核对。 */
   if (In->Pp->seq_profile != 0u)
      return reject(Err, VCODEC_AV1_BUILD_REJ_PROFILE, "seq_profile",
                    In->Pp->seq_profile);
   if (In->Pp->bitdepth != VCODEC_AV1_BIT_DEPTH_8 &&
       In->Pp->bitdepth != VCODEC_AV1_BIT_DEPTH_10)
      return reject(Err, VCODEC_AV1_BUILD_REJ_BIT_DEPTH, "bitdepth",
                    In->Pp->bitdepth);
   if (In->Pp->format.mono_chrome != 0u)
      return reject(Err, VCODEC_AV1_BUILD_REJ_CHROMA, "mono_chrome",
                    In->Pp->format.mono_chrome);
   if (In->Pp->format.subsampling_x != 1u)
      return reject(Err, VCODEC_AV1_BUILD_REJ_CHROMA, "subsampling_x",
                    In->Pp->format.subsampling_x);
   if (In->Pp->format.subsampling_y != 1u)
      return reject(Err, VCODEC_AV1_BUILD_REJ_CHROMA, "subsampling_y",
                    In->Pp->format.subsampling_y);
   if (In->Pp->CurrPicTextureIndex >= VCODEC_AV1_SURFACE_COUNT)
      return reject(Err, VCODEC_AV1_BUILD_REJ_CUR_PIC, "CurrPicTextureIndex",
                    In->Pp->CurrPicTextureIndex);
   if (In->Pp->superres_denom < 8u || In->Pp->superres_denom > 16u)
      return reject(Err, VCODEC_AV1_BUILD_REJ_SUPER_RES, "superres_denom",
                    In->Pp->superres_denom);

   if (In->StreamGpu == 0u)
      return reject(Err, VCODEC_AV1_BUILD_REJ_ADDR, "stream.gpu",
                    In->StreamGpu);
   if (In->DecGpu == 0u)
      return reject(Err, VCODEC_AV1_BUILD_REJ_ADDR, "dec.gpu",
                    (uint32_t)In->DecGpu);
   if (In->CdfInGpu == 0u)
      return reject(Err, VCODEC_AV1_BUILD_REJ_ADDR, "cdf_in.gpu",
                    (uint32_t)In->CdfInGpu);
   if (In->CdfOutGpu == 0u)
      return reject(Err, VCODEC_AV1_BUILD_REJ_ADDR, "cdf_out.gpu",
                    (uint32_t)In->CdfOutGpu);

   /* 当前帧的三个地址无条件核对：入口总是以地址标志把这三个地址写进 65、
    * 99、133。帧间帧的七个参考全部有效时，参考帧段不会回填当前帧，只有这里
    * 能拦住 0 地址。 */
   if (In->Surfaces[In->Pp->CurrPicTextureIndex].LumaAddr == 0u)
      return reject(Err, VCODEC_AV1_BUILD_REJ_ADDR, "surface.luma_addr", 0u);
   if (In->Surfaces[In->Pp->CurrPicTextureIndex].ChromaAddr == 0u)
      return reject(Err, VCODEC_AV1_BUILD_REJ_ADDR, "surface.chroma_addr", 0u);
   if (In->Surfaces[In->Pp->CurrPicTextureIndex].MvAddr == 0u)
      return reject(Err, VCODEC_AV1_BUILD_REJ_ADDR, "surface.mv_addr", 0u);

   /* 解码器级块的各段偏移取建解码器时的布局，先核对本帧装得下：下面用 CPU 写进
    * DecCpu 的全局运动、tile 信息、颗粒三块与段图区的清 0，以及硬件按这份布局写的
    * 去块、CDEF、超分辨率、环路恢复与 mc_sync 各段，都落在调用方按这份布局建的
    * 分配之内（见头文件 VCODEC_AV1_BUILD_IN）。 */
   Height = In->Pp->height;
   memset(&LErr, 0, sizeof(LErr));
   Ret = check_decoder_fit(In->Pp, In->DecoderLayout, Err);
   if (Ret != VCODEC_AV1_BUILD_OK)
      return Ret;
   Dec = &In->DecoderLayout->Dec;

   /* 后处理器输出按本帧写出的宽（超分辨率时是放大后的宽）与高核对行距与对齐
    * 高度。 */
   Ret = vcodec_av1_pp_layout(In->Pp->width, Height, In->OutputFormat,
                              In->OutputStride, In->OutputHeightAligned,
                              &PpLayout, &LErr);
   if (Ret != VCODEC_AV1_LAYOUT_OK)
      return reject(Err, VCODEC_AV1_BUILD_REJ_LAYOUT, LErr.Field, LErr.Value);

   /* 补齐后的长度不能超过缓冲容量，补齐的字节清 0。 */
   StreamSize = vcodec_av1_stream_size(In->StreamLength);
   if (StreamSize > (uint64_t)In->StreamCapacity)
      return reject(Err, VCODEC_AV1_BUILD_REJ_STREAM_CAP, "stream.capacity",
                    (uint32_t)StreamSize);
   memset(In->StreamCpu + In->StreamLength, 0,
          (size_t)(StreamSize - In->StreamLength));

   /* 跨帧推导（纯计算，含参考尺寸界）。 */
   memset(&Frame, 0, sizeof(Frame));
   Ret = vcodec_av1_state_derive(In->Pp, In->Surfaces, &Frame, &LErr);
   if (Ret != VCODEC_AV1_STATE_OK)
      return reject(Err, VCODEC_AV1_BUILD_REJ_STATE, LErr.Field, LErr.Value);

   memset(&Set, 0, sizeof(Set));
   memset(AddrUsed, 0, sizeof(AddrUsed));

   /* 各段按主线的次序：参数、全局运动、tile、参考、投影、分段与环路滤波、
    * CDEF 与 LR、颗粒、后处理器。各段只按位或，次序不影响寄存器值。 */
   Ret = vcodec_av1_frame_params(In->Pp, &Frame, &Set, &LErr);
   if (Ret != VCODEC_AV1_FRAME_OK)
      return reject(Err, VCODEC_AV1_BUILD_REJ_FRAME, LErr.Field, LErr.Value);

   memset(&Gm, 0, sizeof(Gm));
   Ret = vcodec_av1_gm_params(In->Pp,
                              In->DecCpu + Dec->GlobalModel.Offset,
                              &Set, &Gm, &LErr);
   if (Ret != VCODEC_AV1_GM_OK)
      return reject(Err, VCODEC_AV1_BUILD_REJ_GM, LErr.Field, LErr.Value);

   memset(&Tile, 0, sizeof(Tile));
   Ret = vcodec_av1_tile_params_ex(In->Pp, In->Tiles, In->TileCount,
                                   In->StreamCpu, In->StreamLength,
                                   In->TileSizeBytes,
                                   In->DecCpu + Dec->TileInfo.Offset,
                                   &Set, &Tile, &LErr);
   if (Ret != VCODEC_AV1_TILE_OK)
      return reject(Err, VCODEC_AV1_BUILD_REJ_TILE, LErr.Field, LErr.Value);

   memset(&Refs, 0, sizeof(Refs));
   Ret = vcodec_av1_refs_params(In->Pp, &Frame, In->Surfaces, &Set, &Refs,
                                &LErr);
   if (Ret != VCODEC_AV1_REFS_OK)
      return reject(Err, VCODEC_AV1_BUILD_REJ_REFS, LErr.Field, LErr.Value);

   memset(&Mfmv, 0, sizeof(Mfmv));
   Ret = vcodec_av1_mfmv_params(In->Pp, &Frame, In->Surfaces, &Set, &Mfmv,
                                &LErr);
   if (Ret != VCODEC_AV1_MFMV_OK)
      return reject(Err, VCODEC_AV1_BUILD_REJ_MFMV, LErr.Field, LErr.Value);

   memset(&Filter, 0, sizeof(Filter));
   Ret = vcodec_av1_filter_params(In->Pp, &Frame, In->Surfaces, &Set, &Filter,
                                  &LErr);
   if (Ret != VCODEC_AV1_FILTER_OK)
      return reject(Err, VCODEC_AV1_BUILD_REJ_FILTER, LErr.Field, LErr.Value);

   memset(&CdefLr, 0, sizeof(CdefLr));
   Ret = vcodec_av1_filter_cdef_lr(In->Pp, Dec, In->DecGpu, &Set,
                                   &CdefLr, &LErr);
   if (Ret != VCODEC_AV1_FILTER_OK)
      return reject(Err, VCODEC_AV1_BUILD_REJ_CDEF_LR, LErr.Field, LErr.Value);

   memset(&Fg, 0, sizeof(Fg));
   Ret = vcodec_av1_fg_params(In->Pp,
                              In->DecCpu + Dec->FilmGrain.Offset,
                              Dec, In->DecGpu, &Set, &Fg, &LErr);
   if (Ret != VCODEC_AV1_FG_OK)
      return reject(Err, VCODEC_AV1_BUILD_REJ_FG, LErr.Field, LErr.Value);

   memset(&PpOut, 0, sizeof(PpOut));
   Ret = vcodec_av1_pp_params(In->Pp, &PpLayout, In->OutputAddr, &Set,
                              &PpOut, &LErr);
   if (Ret != VCODEC_AV1_PP_OK)
      return reject(Err, VCODEC_AV1_BUILD_REJ_PP, LErr.Field, LErr.Value);

   /* 入口负责的寄存器：码流长度、缓冲长度、起始偏移与两档超时。 */
   vcodec_av1_reg_field(&Set, VDPU981_REG_STREAM_LEN,
                        VDPU981_STREAM_LEN_SHIFT, VDPU981_STREAM_LEN_WIDTH,
                        In->StreamLength);
   vcodec_av1_reg_field(&Set, VDPU981_REG_STREAM_BUF_LEN,
                        VDPU981_STREAM_BUF_LEN_SHIFT,
                        VDPU981_STREAM_BUF_LEN_WIDTH, (uint32_t)StreamSize);
   vcodec_av1_reg_field(&Set, VDPU981_REG_STREAM_START,
                        VDPU981_STREAM_START_SHIFT,
                        VDPU981_STREAM_START_WIDTH, 0u);

   Timeout = timeout_threshold(In);
   vcodec_av1_reg_field(&Set, VDPU981_REG_TIMEOUT_EXT,
                        VDPU981_TIMEOUT_EXT_CYCLES_SHIFT,
                        VDPU981_TIMEOUT_EXT_CYCLES_WIDTH, Timeout);
   vcodec_av1_reg_field(&Set, VDPU981_REG_TIMEOUT_EXT,
                        VDPU981_TIMEOUT_EXT_OVERRIDE_SHIFT,
                        VDPU981_TIMEOUT_EXT_OVERRIDE_WIDTH, 1u);
   vcodec_av1_reg_field(&Set, VDPU981_REG_TIMEOUT,
                        VDPU981_TIMEOUT_CYCLES_SHIFT,
                        VDPU981_TIMEOUT_CYCLES_WIDTH, Timeout);
   vcodec_av1_reg_field(&Set, VDPU981_REG_TIMEOUT,
                        VDPU981_TIMEOUT_OVERRIDE_SHIFT,
                        VDPU981_TIMEOUT_OVERRIDE_WIDTH, 1u);

   /* 本帧用到的地址寄存器。帧内帧（不含帧内块复制）不用参考，七个参考地址
    * 填当前帧、按普通值写。 */
   Intrabc = (In->Pp->coding.intrabc != 0u) ? 1u : 0u;
   FrameIsIntra = (!Intrabc &&
                   (In->Pp->format.frame_type == VCODEC_AV1_FRAME_TYPE_KEY ||
                    In->Pp->format.frame_type ==
                    VCODEC_AV1_FRAME_TYPE_INTRA_ONLY)) ? 1u : 0u;
   CurTex = In->Pp->CurrPicTextureIndex;

#define ADDR_SET(reg, addr, field)                                             \
   do {                                                                        \
      Ret = put_addr(&Set, AddrUsed, (reg), (addr), 1u, (field), Err);          \
      if (Ret != VCODEC_AV1_BUILD_OK)                                          \
         return Ret;                                                           \
   } while (0)

   ADDR_SET(VDPU981_ADDR_CUR_LUMA_LO, In->Surfaces[CurTex].LumaAddr,
            "surface.luma_addr");
   ADDR_SET(VDPU981_ADDR_CUR_CHROMA_LO, In->Surfaces[CurTex].ChromaAddr,
            "surface.chroma_addr");
   ADDR_SET(VDPU981_ADDR_CUR_MV_LO, In->Surfaces[CurTex].MvAddr,
            "surface.mv_addr");

   ADDR_SET(VDPU981_ADDR_GLOBAL_MODEL_LO,
            In->DecGpu + Dec->GlobalModel.Offset, "dec.global_model");
   ADDR_SET(VDPU981_ADDR_CDEF_COL_LO, In->DecGpu + Dec->Cdef.Offset,
            "dec.cdef");
   ADDR_SET(VDPU981_ADDR_SR_COL_LO, In->DecGpu + Dec->Sr.Offset,
            "dec.sr");
   ADDR_SET(VDPU981_ADDR_LR_COL_LO, In->DecGpu + Dec->Lr.Offset,
            "dec.lr");
   ADDR_SET(VDPU981_ADDR_TILE_INFO_LO, In->DecGpu + Dec->TileInfo.Offset,
            "dec.tile_info");
   ADDR_SET(VDPU981_ADDR_STREAM_LO,
            (uint64_t)In->StreamGpu + Tile.StreamOffset, "stream.gpu");
   ADDR_SET(VDPU981_ADDR_CDF_OUT_LO, In->CdfOutGpu, "cdf_out.gpu");
   ADDR_SET(VDPU981_ADDR_CDF_IN_LO, In->CdfInGpu, "cdf_in.gpu");
   ADDR_SET(VDPU981_ADDR_MC_SYNC_CUR_LO,
            In->DecGpu + Dec->McSync.Offset, "dec.mc_sync");
   ADDR_SET(VDPU981_ADDR_MC_SYNC_LEFT_LO,
            In->DecGpu + Dec->McSync.Offset, "dec.mc_sync");
   ADDR_SET(VDPU981_ADDR_DB_DATA_LO, In->DecGpu + Dec->DbData.Offset,
            "dec.db_data");
   ADDR_SET(VDPU981_ADDR_DB_CTRL_LO, In->DecGpu + Dec->DbCtrl.Offset,
            "dec.db_ctrl");

   /* 段图读地址：primary ref 的 MI 网格与本帧不同时指向全 0 段图区，并在这一帧
    * 把它清 0（规范 6.8.2 的 load_previous_segment_ids 取全 0 段号；硬件只读
    * 这一区）。 */
   if (Filter.SegMapZero != 0u) {
      memset(In->DecCpu + Dec->SegMapZero.Offset, 0,
             (size_t)Dec->SegMapZero.Size);
      ADDR_SET(VDPU981_ADDR_SEG_MAP_LO, In->DecGpu + Dec->SegMapZero.Offset,
               "dec.seg_map_zero");
   } else if (Filter.SegMapUsed != 0u) {
      ADDR_SET(VDPU981_ADDR_SEG_MAP_LO, Filter.SegMapAddr, "seg_map.addr");
   }
   if (Fg.ApplyGrain != 0u)
      ADDR_SET(VDPU981_ADDR_GRAIN_LO, Fg.FilmGrainAddr, "film_grain.addr");

   if (FrameIsIntra == 0u) {
      for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++) {
         ADDR_SET(VDPU981_ADDR_REF_LUMA_LO(i), Refs.LumaAddr[i],
                  "ref.luma_addr");
         ADDR_SET(VDPU981_ADDR_REF_CHROMA_LO(i), Refs.ChromaAddr[i],
                  "ref.chroma_addr");
         ADDR_SET(VDPU981_ADDR_REF_MV_LO(i), Refs.MvAddr[i], "ref.mv_addr");
      }
   } else {
      /* 帧内帧不用参考：七个参考填的是当前帧，按普通值写，不标地址标志。 */
      for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++) {
         Ret = put_addr(&Set, AddrUsed, VDPU981_ADDR_REF_LUMA_LO(i),
                        Refs.LumaAddr[i], 0u, "ref.luma_addr", Err);
         if (Ret != VCODEC_AV1_BUILD_OK)
            return Ret;
         Ret = put_addr(&Set, AddrUsed, VDPU981_ADDR_REF_CHROMA_LO(i),
                        Refs.ChromaAddr[i], 0u, "ref.chroma_addr", Err);
         if (Ret != VCODEC_AV1_BUILD_OK)
            return Ret;
         Ret = put_addr(&Set, AddrUsed, VDPU981_ADDR_REF_MV_LO(i),
                        Refs.MvAddr[i], 0u, "ref.mv_addr", Err);
         if (Ret != VCODEC_AV1_BUILD_OK)
            return Ret;
      }
   }

   ADDR_SET(VDPU981_ADDR_PP_OUT_LUMA_LO, PpOut.LumaAddr, "pp.luma_addr");
   ADDR_SET(VDPU981_ADDR_PP_OUT_CHROMA_LO, PpOut.ChromaAddr,
            "pp.chroma_addr");

#undef ADDR_SET

   /* 写表：可写表的每个偏移写一条，按偏移升序；用到的地址寄存器标地址标志，
    * 其余地址寄存器写普通值 0。 */
   vcodec_wtab_init(In->Priv, VCODEC_WTAB_FMT_AV1);
   WritableCount = vcodec_wtab_vdpu981_writable(&Writable);
   for (i = 0u; i < WritableCount; i++) {
      uint32_t Reg = Writable[i];
      uint32_t Value = Set.Value[(Reg >> 2) & (VCODEC_AV1_REG_COUNT - 1u)];

      Ret = (AddrUsed[(Reg >> 2) & (VCODEC_AV1_REG_COUNT - 1u)] != 0u)
               ? vcodec_wtab_add_addr(In->Priv, (uint16_t)Reg, Value, &WErr)
               : vcodec_wtab_add(In->Priv, (uint16_t)Reg, Value, &WErr);
      if (Ret != VCODEC_WTAB_OK)
         return reject_wtab(Err, &WErr, Reg);
   }

   Ret = vcodec_wtab_finish(In->Priv, In->ResvStart, In->ResvSize, &WErr);
   if (Ret != VCODEC_WTAB_OK)
      return reject_wtab(Err, &WErr, WErr.Reg);

   if (Out != NULL) {
      Out->PrimaryRefTexture = vcodec_av1_primary_ref_texture(In->Pp,
                                                               In->Surfaces);
      Out->DefaultCdf =
         (Out->PrimaryRefTexture == VCODEC_AV1_INVALID_TEXTURE) ? 1u : 0u;
      Out->MissingRefs = Refs.MissingMask;
      Out->TileCount = Tile.Count;
      Out->TileSizeBytes = Tile.TileSizeBytes;
      Out->ApplyGrain = Fg.ApplyGrain;
   }

   return VCODEC_AV1_BUILD_OK;
}
