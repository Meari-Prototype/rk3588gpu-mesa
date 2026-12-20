/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-VP9

/*
 * VP9 的图像级寄存器与入口。
 *
 * 一帧的寄存器分五段写：公共、参数、地址、POC 高位与统计。本模块把标准 DXVA
 * 的图像参数、一项片控制与一帧码流换成这五段的每个可写偏移（值可以为 0），
 * 同时把差分概率表写进本帧的每帧块、计数区清 0。内核自管的偏移（0x028、
 * 0x02C、0x380、0x41C 与 0x424～0x430）不写；POC 高位段 reg200～204 是 H.264
 * 与 HEVC 共用的段，VP9 写全 0 清掉上一个作业留下的值。地址段的地址标志按内核的 VP9 集
 * 合给：reg128～142、160、162、164～172、180～197 共 44 个，其余地址段偏移
 * 写普通值 0。
 *
 * 码流的非压缩头由硬件自己解析（reg064 为 0），硬件按码流里的 profile、位深
 * 与帧尺寸写输出、colmv 与段图；本库的缓冲按 DXVA 的取值核对。两边不一致时
 * GPU 会写越过按 DXVA 核对过的缓冲，所以入口按 libvpx 的
 * read_uncompressed_header 读非压缩头开头的固定字段，读到帧尺寸为止：帧标
 * 记（二进制 10）、profile（0 或 2，且等于 DXVA 的 profile）、
 * show_existing_frame（0）；帧内帧的同步码、位深（profile 2 的
 * ten_or_twelve_bit）与色彩空间（4:2:0 不能是 RGB）；帧尺寸——关键帧与
 * intra_only 帧是显式尺寸，帧间帧是 found_ref 选中的参考槽的尺寸或显式尺
 * 寸。帧尺寸须等于 DXVA 的 width、height。之后的语法不读。另核对末尾没有
 * 超帧索引、两个头大小之和不超过帧长。压缩头交给 vcodec_vp9_hdr_parse（差
 * 分基准取缺省表：差分表写映射前的原始值，基准只影响映射结果，不影响原始
 * 值）。跨帧决策交给 vcodec_vp9_state_frame，成功出表后用
 * vcodec_vp9_state_commit 落状态；任何失败路径都不改状态，也不写码流补零
 * 区、计数区与差分表。
 *
 * 无效的参考（帧号 127 或不在 ref_frame_map 里）不拒绝：亮度与 colmv 地址填当前
 * 帧的，行距、平面大小与编码宽高寄存器保持 0，缩放按 1 处理。帧间帧上越出
 * 尺寸界的参考（规范第 7.2.5 节，由跨帧决策判定）照同一回退写。帧间帧的缺失
 * 位图与越界位图经出参交给调用方写日志；帧内帧不使用参考，出参的两个位图为 0。
 *
 * 公共段的固定部分、行缓冲地址、统计段与超时分档用 vcodec_regs.c 的公共函数
 * （与 H.264、HEVC 同一份）。硬件超时阈值缺省按 64 对齐宽高的像素数取主线的
 * 四档，故障用例用输入里的 TimeoutThreshold 覆盖。出表前调 vcodec_wtab_finish
 * 按内核的规则核对一遍。
 */

#include <string.h>

#include "vcodec_vp9.h"
#include "vdpu381_regs.h"
#include "vdpu381_vp9_regs.h"
#include "vcodec_wtab.h"

static uint32_t
reject (VCODEC_VP9_ERROR *Err, uint32_t Code, const char *Field,
        uint32_t Value)
{
   if (Err != NULL) {
      Err->Code  = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

/* 参考 Ref 是否按缺失参考回退：缺失（宿主没给）与越出尺寸界两种都回退，亮
 * 度与 colmv 地址取当前帧，行距、平面大小与编码宽高寄存器写 0。 */
static uint32_t
ref_fallen_back (const VCODEC_VP9_FRAME *Frame, uint32_t Ref)
{
   return ((Frame->MissingMask | Frame->RefDimMask) >> Ref) & 1u;
}

/* 码流与 DXVA 不一致：Value 是码流一侧，Expected 是 DXVA 一侧。 */
static uint32_t
reject_mismatch (VCODEC_VP9_ERROR *Err, uint32_t Code, const char *Field,
                 uint32_t StreamValue, uint32_t DxvaValue)
{
   if (Err != NULL)
      Err->Expected = DxvaValue;
   return reject(Err, Code, Field, StreamValue);
}

/* 透传下层的拒绝：字段名与取值保留下层的，SubCode 带下层的原因码。 */
static uint32_t
reject_sub (VCODEC_VP9_ERROR *Err, uint32_t Code,
            const VCODEC_LAYOUT_ERROR *Sub)
{
   if (Err != NULL)
      Err->SubCode = Sub->Code;
   return reject(Err, Code, Sub->Field, Sub->Value);
}

/* 写表追加或核对失败：原因码归到 WTAB，出参带核对层的字段名、取值、寄存器
 * 偏移与核对层原因码。 */
uint32_t
vcodec_vp9_reject_wtab (VCODEC_VP9_ERROR *Err,
                      const struct VCODEC_WTAB_ERROR *W)
{
   if (Err != NULL) {
      Err->Code    = VCODEC_VP9_REJ_WTAB;
      Err->Field   = W->Field;
      Err->Value   = W->Value;
      Err->Reg     = W->Reg;
      Err->SubCode = W->Code;
   }
   return VCODEC_VP9_REJ_WTAB;
}

/* 一帧是否帧内帧：关键帧或 intra_only 帧（与跨帧状态层的判定相同）。 */
static uint32_t
is_intra (const DXVA_PicParams_VP9 *Pic)
{
   return (Pic->frame_type == 0u || Pic->intra_only != 0u) ? 1u : 0u;
}

/* 按 64 向上取整（超块）。 */
static uint64_t
align64 (uint64_t Value)
{
   return (Value + 63ull) / 64ull * 64ull;
}

/*
 * 非压缩头的位读取：高位在前（VP9 的 f(n)，libvpx 的 vpx_rb_read_literal）。
 * Size 是非压缩头的字节数；读越过末尾时 Over 置 1 并返回 0，由调用方拒绝。
 */
typedef struct VP9_HEAD_BITS {
   const uint8_t *Buf;
   uint32_t       Size;
   uint32_t       Pos;
   uint32_t       Over;
} VP9_HEAD_BITS;

static uint32_t
head_bits (VP9_HEAD_BITS *B, uint32_t Count)
{
   uint32_t Value = 0u;
   uint32_t i;

   for (i = 0u; i < Count; i++) {
      uint32_t Byte = B->Pos >> 3;

      if (Byte >= B->Size) {
         B->Over = 1u;
         return 0u;
      }
      Value = (Value << 1) | ((B->Buf[Byte] >> (7u - (B->Pos & 7u))) & 1u);
      B->Pos++;
   }
   return Value;
}

/* 帧内帧的同步码 0x49 0x83 0x42（libvpx 的 VP9_SYNC_CODE_0～2）。 */
#define VP9_SYNC_CODE 0x498342u

/* 色彩空间 CS_RGB（libvpx 的 VPX_CS_SRGB）：profile 0、2 不允许，4:2:0 只能
 * 是 YUV。 */
#define VP9_CS_RGB    7u

/*
 * 帧尺寸与 DXVA 的 width、height 比较。码流里写的是减 1 后的值，这里传入加
 * 1 后的宽高。
 */
static uint32_t
check_frame_size (const DXVA_PicParams_VP9 *Pic, uint32_t Width,
                  uint32_t Height, VCODEC_VP9_ERROR *Err)
{
   if (Width != Pic->width)
      return reject_mismatch(Err, VCODEC_VP9_REJ_FRAME_SIZE,
                             "stream.frame_width", Width, Pic->width);
   if (Height != Pic->height)
      return reject_mismatch(Err, VCODEC_VP9_REJ_FRAME_SIZE,
                             "stream.frame_height", Height, Pic->height);
   return VCODEC_VP9_OK;
}

/*
 * color_config（libvpx 的 read_bitdepth_colorspace_sampling）：profile 2 先
 * 读 ten_or_twelve_bit，位深须等于 DXVA 的 8 + BitDepthMinus8Luma（入口已核对
 * profile 2 的 DXVA 位深是 10）；色彩空间 3 位，profile 0、2 的 RGB 不合语法
 * （4:4:4 只在 profile 1、3），非 RGB 时再读 color_range 1 位。profile 0、2
 * 的次采样不在码流里，固定 4:2:0。
 */
static uint32_t
check_color_config (const DXVA_PicParams_VP9 *Pic, uint32_t Profile,
                    VP9_HEAD_BITS *B, VCODEC_VP9_ERROR *Err)
{
   uint32_t ColorSpace;

   if (Profile >= 2u) {
      uint32_t BitDepth = (head_bits(B, 1u) != 0u) ? 12u : 10u;

      if (B->Over == 0u && BitDepth != 8u + Pic->BitDepthMinus8Luma)
         return reject_mismatch(Err, VCODEC_VP9_REJ_BIT_DEPTH,
                                "stream.bit_depth", BitDepth,
                                8u + Pic->BitDepthMinus8Luma);
   }
   ColorSpace = head_bits(B, 3u);
   if (B->Over == 0u && ColorSpace == VP9_CS_RGB)
      return reject(Err, VCODEC_VP9_REJ_SUBSAMPLING, "stream.color_space",
                    ColorSpace);
   (void)head_bits(B, 1u); /* color_range */
   return VCODEC_VP9_OK;
}

/*
 * 码流的三个参考名各有一个 3 位的 ref_frame_idx（VP9 的 8 槽参考池下标）。它不是
 * DXVA 的表面号（Vulkan 一侧的 DPB slotIndex）：panvk 的换算是按参考名交
 * VkVideoReferenceSlotInfoKHR 的 slotIndex，ref_frame_map[] 的表项按名次序填、
 * Index7Bits 是那个 DPB 表面号（panvk_video_vp9.c 的参考表一段），码流的池号
 * 在表里没有对应项。因此这里按参考名取 frame_refs[name]、得到实际的 DPB 表面号
 * （即“池号经宿主映射后的实际 slot”），再在整张 8 项表里找 Index7Bits 等于它
 * 的那一项读编码宽高。找不到时回 0，调用方按缺失参考处理（不核对尺寸）。
 * 3 位的池号只用于读出码流的语法字段，不参与查表。
 */
static uint32_t
find_ref_slot (const DXVA_PicParams_VP9 *Pic, uint32_t Surface, uint32_t *Slot)
{
   uint32_t i;

   for (i = 0u; i < 8u; i++) {
      if (Pic->ref_frame_map[i].Index7Bits == Surface) {
         *Slot = i;
         return 1u;
      }
   }
   return 0u;
}

/*
 * 帧间帧的帧尺寸（libvpx 的 setup_frame_size_with_refs）：三个 found_ref 位
 * 中第一个为 1 的，帧尺寸就是它选中的那个参考的尺寸；三个都为 0 时是随后的
 * 显式尺寸。参考名的实际 DPB 表面号取 frame_refs[name].Index7Bits（码流的
 * 3 位 ref_frame_idx 只是 8 槽参考池下标，不是表面号），再在整张 8 项表里
 * 找 Index7Bits 等于它的表项、读该表项的 ref_frame_coded_width/height。找不到
 * 对应项时 DXVA 没有给出这个参考的尺寸，不核对，缺失参考由跨帧决策仍然回退。
 */
static uint32_t
check_inter_size (const DXVA_PicParams_VP9 *Pic, VP9_HEAD_BITS *B,
                  VCODEC_VP9_ERROR *Err)
{
   uint32_t RefIdx[3];
   uint32_t i, Width, Height;

   (void)head_bits(B, 8u); /* refresh_frame_flags */
   for (i = 0u; i < 3u; i++) {
      RefIdx[i] = head_bits(B, 3u); /* 8 槽参考池下标，不参与查表（见上） */
      (void)head_bits(B, 1u); /* ref_frame_sign_bias */
   }
   for (i = 0u; i < 3u; i++) {
      uint32_t Slot, Surface;

      if (head_bits(B, 1u) == 0u)
         continue;
      /* found_ref 落在参考名 i 上：该名的实际 DPB 表面号在 frame_refs[i]，
       * 再按它找表项（池号只有 3 位，不是表面号）。 */
      Surface = Pic->frame_refs[i].Index7Bits;
      if (B->Over != 0u || Surface == 127u ||
          find_ref_slot(Pic, Surface, &Slot) == 0u)
         return VCODEC_VP9_OK;
      (void)RefIdx[i];
      if (Pic->ref_frame_coded_width[Slot] != Pic->width)
         return reject_mismatch(Err, VCODEC_VP9_REJ_FRAME_SIZE,
                                "ref_frame_coded_width",
                                Pic->ref_frame_coded_width[Slot], Pic->width);
      if (Pic->ref_frame_coded_height[Slot] != Pic->height)
         return reject_mismatch(Err, VCODEC_VP9_REJ_FRAME_SIZE,
                                "ref_frame_coded_height",
                                Pic->ref_frame_coded_height[Slot],
                                Pic->height);
      return VCODEC_VP9_OK;
   }
   Width = head_bits(B, 16u) + 1u;
   Height = head_bits(B, 16u) + 1u;
   if (B->Over != 0u)
      return VCODEC_VP9_OK;
   return check_frame_size(Pic, Width, Height, Err);
}

/*
 * 提交的帧带不带 VP9 附录 B 的超帧索引（本库一次只收一帧，带索引即拒绝）。
 * 末尾字节的 superframe_marker 是 3 位的 0b110，随后 superframe_frames_minus1
 * 3 位、superframe_magnitude 2 位；每帧尺寸占 1 << magnitude 字节，索引总长
 * 2 + frames * (1 << magnitude)（首尾各一个相同的 marker 字节），索引首字节与
 * 末尾字节整字节相等。末尾字节的最高三位为 0b110 只是必要条件：正常单帧的末
 * 字节碰巧这样时，若按索引长算出的首字节整字节不等于末字节（包括高三位相同
 * 而低五位不同）或长度放不下，就不是超帧，必须放行（修前只凭末字节判，误杀
 * 约 1/8 的单帧）。回 1 = 是超帧（拒绝），0 = 不是。
 */
static uint32_t
has_superframe_index (const uint8_t *Buf, uint32_t StreamLength)
{
   uint32_t Marker, Frames, Magnitude, FrameBytes, IndexSize;

   if (StreamLength < 2u)
      return 0u;
   Marker = Buf[StreamLength - 1u];
   if ((Marker & 0xE0u) != 0xC0u)
      return 0u;
   Frames = (Marker >> 2) & 0x7u;      /* superframe_frames_minus1 */
   Magnitude = Marker & 0x3u;          /* superframe_magnitude */
   FrameBytes = 1u << Magnitude;
   IndexSize = 2u + (Frames + 1u) * FrameBytes;
   if (IndexSize > StreamLength)
      return 0u;                       /* 放不下索引：末尾字节是普通帧的一部分 */
   if (Buf[StreamLength - IndexSize] != Marker)
      return 0u;                       /* 首尾整字节不等：不是超帧（含低 5 位不同） */
   return 1u;
}

/*
 * 非压缩头开头的固定字段与末尾的核对，按 libvpx 的 read_uncompressed_header
 * 的次序读到帧尺寸为止。调用前 check_header_size 已保证非压缩头的字节数在
 * 1 与帧长之间，读取不越出码流。末字节高三位 0b110 是超帧索引的标记（VP9 附
 * 录 B），提交的帧前后不带超帧。profile 3 的保留位与 show_existing 位的位置
 * 随 profile 移动，profile 1、3 先行拒绝。硬件按码流的帧型解析，写表却按
 * DXVA 的帧型决定差分表的种类、上下文、参考缩放与参考尺寸界，所以码流的
 * frame_type 须等于 DXVA 的 frame_type，非关键帧的 intra_only 须等于 DXVA 的
 * intra_only（关键帧不带 intra_only 位，libvpx 的 read_uncompressed_header
 * 同样只在非关键帧读它），不等时以 FRAME_TYPE 拒绝。
 */
static uint32_t
check_stream_head (const VCODEC_VP9_BUILD_IN *In, uint32_t StreamLength,
                   VCODEC_VP9_ERROR *Err)
{
   const DXVA_PicParams_VP9 *Pic = In->Pic;
   const uint8_t            *Buf = In->StreamCpu;
   VP9_HEAD_BITS             B;
   uint32_t                  Marker, Profile, ShowExisting;
   uint32_t                  FrameType, KeyFrame, ShowFrame, ErrorRes;
   uint32_t                  IntraOnly;
   uint32_t                  Width, Height, Ret;

   if (has_superframe_index(Buf, StreamLength))
      return reject(Err, VCODEC_VP9_REJ_SUPERFRAME, "stream.superframe_index",
                    Buf[StreamLength - 1u]);

   B.Buf = Buf;
   B.Size = Pic->uncompressed_header_size_byte_aligned;
   B.Pos = 0u;
   B.Over = 0u;

   Marker = head_bits(&B, 2u);
   if (Marker != 2u)
      return reject(Err, VCODEC_VP9_REJ_STREAM_MARKER, "stream.frame_marker",
                    Marker);

   Profile = head_bits(&B, 1u);
   Profile |= head_bits(&B, 1u) << 1;
   /* 入口已把 DXVA 的 profile 限在 0、2，不等即包括码流的 1、3。 */
   if (Profile != Pic->profile)
      return reject_mismatch(Err, VCODEC_VP9_REJ_PROFILE, "stream.profile",
                             Profile, Pic->profile);

   ShowExisting = head_bits(&B, 1u);
   if (ShowExisting != 0u)
      return reject(Err, VCODEC_VP9_REJ_SHOW_EXISTING, "show_existing_frame",
                    ShowExisting);

   FrameType = head_bits(&B, 1u);
   if (B.Over == 0u && FrameType != Pic->frame_type)
      return reject_mismatch(Err, VCODEC_VP9_REJ_FRAME_TYPE, "stream.frame_type",
                             FrameType, Pic->frame_type);
   KeyFrame = (FrameType == 0u) ? 1u : 0u;
   ShowFrame = head_bits(&B, 1u);
   ErrorRes = head_bits(&B, 1u);
   IntraOnly = 0u;
   if (KeyFrame == 0u) {
      IntraOnly = (ShowFrame != 0u) ? 0u : head_bits(&B, 1u);
      if (B.Over == 0u && IntraOnly != Pic->intra_only)
         return reject_mismatch(Err, VCODEC_VP9_REJ_FRAME_TYPE,
                                "stream.intra_only", IntraOnly,
                                Pic->intra_only);
      if (ErrorRes == 0u)
         (void)head_bits(&B, 2u); /* reset_frame_context */
   }

   if (KeyFrame != 0u || IntraOnly != 0u) {
      uint32_t Sync = head_bits(&B, 24u);

      if (B.Over == 0u && Sync != VP9_SYNC_CODE)
         return reject(Err, VCODEC_VP9_REJ_SYNC_CODE, "stream.frame_sync_code",
                       Sync);
      /* intra_only 帧在 profile 0 不带 color_config（规范固定 8 位 4:2:0）。 */
      if (KeyFrame != 0u || Profile > 0u) {
         Ret = check_color_config(Pic, Profile, &B, Err);
         if (Ret != VCODEC_VP9_OK)
            return Ret;
      }
      if (KeyFrame == 0u)
         (void)head_bits(&B, 8u); /* refresh_frame_flags */
      Width = head_bits(&B, 16u) + 1u;
      Height = head_bits(&B, 16u) + 1u;
      if (B.Over == 0u) {
         Ret = check_frame_size(Pic, Width, Height, Err);
         if (Ret != VCODEC_VP9_OK)
            return Ret;
      }
   } else {
      Ret = check_inter_size(Pic, &B, Err);
      if (Ret != VCODEC_VP9_OK)
         return Ret;
   }

   if (B.Over != 0u)
      return reject(Err, VCODEC_VP9_REJ_HEADER_SIZE,
                    "uncompressed_header_size_byte_aligned", B.Size);
   return VCODEC_VP9_OK;
}

/*
 * 两个头大小：非压缩头的字节数不为 0，它与压缩头的和不超过帧长。两个头
 * 之后的码流是压缩数据本体，长度由 reg078 带给硬件。
 */
static uint32_t
check_header_size (const DXVA_PicParams_VP9 *Pic, uint32_t StreamLength,
                   VCODEC_VP9_ERROR *Err)
{
   uint32_t Uncompressed = Pic->uncompressed_header_size_byte_aligned;
   uint32_t First = Pic->first_partition_size;

   if (Uncompressed == 0u)
      return reject(Err, VCODEC_VP9_REJ_HEADER_SIZE,
                    "uncompressed_header_size_byte_aligned", 0u);
   if ((uint64_t)Uncompressed + First > (uint64_t)StreamLength)
      return reject(Err, VCODEC_VP9_REJ_HEADER_SIZE, "first_partition_size",
                    Uncompressed + First);
   return VCODEC_VP9_OK;
}

/* 硬件超时阈值：宽、高各按超块 64 对齐后交给公共分档（VP9 的解码单元按超块
 * 铺行）。布局层已核对宽高不超过 8192×4352，对齐后不超出 32 位。 */
static uint32_t
timeout_threshold (const VCODEC_VP9_BUILD_IN *In)
{
   return vdpu381_timeout_threshold(In->TimeoutThreshold,
                                    (uint32_t)align64(In->Pic->width),
                                    (uint32_t)align64(In->Pic->height));
}

/* 整帧无损：量化全 0（非压缩头的判断，libvpx 同式）。 */
static uint32_t
is_lossless (const DXVA_PicParams_VP9 *Pic)
{
   return (Pic->base_qindex == 0 && Pic->y_dc_delta_q == 0 &&
           Pic->uv_dc_delta_q == 0 && Pic->uv_ac_delta_q == 0) ? 1u : 0u;
}

/*
 * 解压缩头。差分基准取缺省表（Base 为 NULL）：差分表写映射前的原始值，基准
 * 只影响映射结果而不影响原始值，本库不维护 CPU 侧的概率（帧后自适应由硬件
 * 完成）。参考符号偏置按标准 DXVA 取 ref_frame_sign_bias 的 1～3（LAST、
 * GOLDEN、ALTREF；下标 0 是帧内，码流不读）。
 */
static uint32_t
parse_hdr (const VCODEC_VP9_BUILD_IN *In, uint32_t Intra,
           VCODEC_VP9_HDR *Hdr, VCODEC_VP9_ERROR *Err)
{
   VCODEC_VP9_HDR_INPUT HIn;
   VCODEC_LAYOUT_ERROR  LErr;
   uint32_t             Ret, i;

   memset(&HIn, 0, sizeof(HIn));
   HIn.Data = In->StreamCpu + In->Pic->uncompressed_header_size_byte_aligned;
   HIn.Size = In->Pic->first_partition_size;
   HIn.Lossless = is_lossless(In->Pic);
   HIn.IntraOnly = Intra;
   HIn.InterpFilter = In->Pic->interp_filter;
   HIn.AllowHighPrecisionMv = (In->Pic->allow_high_precision_mv != 0u) ? 1u : 0u;
   for (i = 0u; i < 3u; i++)
      HIn.RefSignBias[i] = (In->Pic->ref_frame_sign_bias[i + 1u] != 0) ? 1u : 0u;

   memset(&LErr, 0, sizeof(LErr));
   Ret = vcodec_vp9_hdr_parse(&HIn, NULL, Hdr, &LErr);
   if (Ret != VCODEC_VP9_HDR_OK)
      return reject_sub(Err, VCODEC_VP9_REJ_HDR, &LErr);
   return VCODEC_VP9_OK;
}

/* 公共段（寄存器 8～32）。0x028、0x02C 由内核自管，不在其中。 */
static uint32_t
write_common (RKG_VID_SUB_PRIV *Table, const VCODEC_VP9_BUILD_IN *In,
              const VCODEC_VP9_FRAME *Frame, const VCODEC_VP9_LAYOUT *Layout,
              VCODEC_WTAB_ERROR *W)
{
   VDPU381_COMMON C;

   memset(&C, 0, sizeof(C));
   C.DecMode = VCODEC_WTAB_FMT_VP9;
   C.Reg012 = vdpu381_field_pack(1u,
                                 VDPU381_REG012_COLMV_COMPRESS_EN_SHIFT,
                                 VDPU381_REG012_COLMV_COMPRESS_EN_WIDTH) |
              vdpu381_field_pack(1u,
                                 VDPU381_REG012_WAIT_RESET_EN_SHIFT,
                                 VDPU381_REG012_WAIT_RESET_EN_WIDTH);
   C.Reg013 = vdpu381_field_pack(1u, VDPU381_REG013_TIMEOUT_MODE_SHIFT,
                                 VDPU381_REG013_TIMEOUT_MODE_WIDTH) |
              vdpu381_field_pack((In->Pic->frame_type == 0u) ? 1u : 0u,
                                 VDPU381_REG013_CUR_PIC_IS_IDR_SHIFT,
                                 VDPU381_REG013_CUR_PIC_IS_IDR_WIDTH);
   C.StreamSize = (uint32_t)Layout->StreamSize;
   C.SliceNum = 0u;
   C.StrideUnits = Layout->StrideUnits;
   C.YSizeUnits = Layout->YSizeUnits;
   C.WriteErrorCtrl = 1u;
   C.ErrorCtrl = 0u;
   C.Reg028 = vdpu381_field_pack(Frame->WrProbIdx,
                                 VDPU381_REG028_VP9_PROB_WRITE_IDX_SHIFT,
                                 VDPU381_REG028_VP9_PROB_WRITE_IDX_WIDTH) |
              vdpu381_field_pack(Frame->RdProbIdx,
                                 VDPU381_REG028_VP9_PROB_READ_IDX_SHIFT,
                                 VDPU381_REG028_VP9_PROB_READ_IDX_WIDTH);
   C.Timeout = timeout_threshold(In);

   return vdpu381_write_common(Table, &C, W);
}

/* 参数段（寄存器 64～112）。 */
static uint32_t
write_param (RKG_VID_SUB_PRIV *Table, const VCODEC_VP9_BUILD_IN *In,
             const VCODEC_VP9_FRAME *Frame, const VCODEC_VP9_HDR *Hdr,
             uint32_t StreamLength, uint32_t Intra, VCODEC_WTAB_ERROR *W)
{
   const DXVA_PicParams_VP9 *Pic = In->Pic;
   const VCODEC_VP9_SURFACE *Surfaces = In->Surfaces;
   uint32_t Reg103, Seg, Ref, Ret;

#define PARAM_ADD(reg, value)                                                  \
   do {                                                                        \
      Ret = vdpu381_add_value(Table, (reg), (value), W);                       \
      if (Ret != VCODEC_WTAB_OK)                                               \
         return Ret;                                                           \
   } while (0)

   /* reg064：硬件从帧的第 0 字节自己解析非压缩头，压缩头偏移恒 0。 */
   PARAM_ADD(VDPU381_REG_VP9_HEAD, 0u);
   PARAM_ADD(VDPU381_REG_VP9_FRAME_NUM, Frame->FrameNum);
   PARAM_ADD(VDPU381_REG(66), 0u);

   /* reg067～074：上一帧的段 feature（掩码位 0～3 依次是量化、环路滤波、
    * 参考帧与跳过），abs_delta 只在 reg067 的位 0。 */
   for (Seg = 0u; Seg < VDPU381_VP9_SEG_COUNT; Seg++) {
      uint32_t Mask = Frame->LastFeatureMask[Seg];
      uint32_t Value;

      Value = vdpu381_field_pack((Seg == 0u) ? Frame->LastAbsDelta : 0u,
                                 VDPU381_REG067_VP9_SEG_ABS_DELTA_SHIFT,
                                 VDPU381_REG067_VP9_SEG_ABS_DELTA_WIDTH) |
              vdpu381_field_pack(Mask & 1u,
                                 VDPU381_REG067_VP9_SEG_Q_EN_SHIFT,
                                 VDPU381_REG067_VP9_SEG_Q_EN_WIDTH) |
              vdpu381_field_pack((uint32_t)Frame->LastFeatureData[Seg][0],
                                 VDPU381_REG067_VP9_SEG_Q_DELTA_SHIFT,
                                 VDPU381_REG067_VP9_SEG_Q_DELTA_WIDTH) |
              vdpu381_field_pack((Mask >> 1u) & 1u,
                                 VDPU381_REG067_VP9_SEG_LF_EN_SHIFT,
                                 VDPU381_REG067_VP9_SEG_LF_EN_WIDTH) |
              vdpu381_field_pack((uint32_t)Frame->LastFeatureData[Seg][1],
                                 VDPU381_REG067_VP9_SEG_LF_DELTA_SHIFT,
                                 VDPU381_REG067_VP9_SEG_LF_DELTA_WIDTH) |
              vdpu381_field_pack((Mask >> 2u) & 1u,
                                 VDPU381_REG067_VP9_SEG_REF_EN_SHIFT,
                                 VDPU381_REG067_VP9_SEG_REF_EN_WIDTH) |
              vdpu381_field_pack((uint32_t)Frame->LastFeatureData[Seg][2],
                                 VDPU381_REG067_VP9_SEG_REF_IDX_SHIFT,
                                 VDPU381_REG067_VP9_SEG_REF_IDX_WIDTH) |
              vdpu381_field_pack((Mask >> 3u) & 1u,
                                 VDPU381_REG067_VP9_SEG_SKIP_EN_SHIFT,
                                 VDPU381_REG067_VP9_SEG_SKIP_EN_WIDTH);
      PARAM_ADD(VDPU381_VP9_SEG_REG(Seg), Value);
   }

   PARAM_ADD(VDPU381_REG_VP9_SEG_INFO,
              vdpu381_field_pack(Frame->ModeDeltas14,
                                 VDPU381_REG075_VP9_MODE_DELTAS_SHIFT,
                                 VDPU381_REG075_VP9_MODE_DELTAS_WIDTH) |
              vdpu381_field_pack(Frame->SegUpdate,
                                 VDPU381_REG075_VP9_SEG_UPDATE_SHIFT,
                                 VDPU381_REG075_VP9_SEG_UPDATE_WIDTH) |
              vdpu381_field_pack(Frame->SegEnLast,
                                 VDPU381_REG075_VP9_SEG_EN_LAST_SHIFT,
                                 VDPU381_REG075_VP9_SEG_EN_LAST_WIDTH) |
              vdpu381_field_pack(Frame->ShowLast,
                                 VDPU381_REG075_VP9_SHOW_LAST_SHIFT,
                                 VDPU381_REG075_VP9_SHOW_LAST_WIDTH) |
              vdpu381_field_pack(Frame->IntraOnlyLast,
                                 VDPU381_REG075_VP9_INTRA_ONLY_LAST_SHIFT,
                                 VDPU381_REG075_VP9_INTRA_ONLY_LAST_WIDTH) |
              vdpu381_field_pack(Frame->SizeEq,
                                 VDPU381_REG075_VP9_SIZE_MATCH_SHIFT,
                                 VDPU381_REG075_VP9_SIZE_MATCH_WIDTH));

   /* reg076：压缩头解出的变换模式与参考方式（编码与 VCODEC_VP9_TX_*、
    * VCODEC_VP9_REF_* 相同）。 */
   PARAM_ADD(VDPU381_REG_VP9_TX_REF_MODE,
              vdpu381_field_pack(Hdr->TxMode,
                                 VDPU381_REG076_VP9_TX_MODE_SHIFT,
                                 VDPU381_REG076_VP9_TX_MODE_WIDTH) |
              vdpu381_field_pack(Hdr->ReferenceMode,
                                 VDPU381_REG076_VP9_REF_MODE_SHIFT,
                                 VDPU381_REG076_VP9_REF_MODE_WIDTH));

   PARAM_ADD(VDPU381_REG(77), 0u);
   PARAM_ADD(VDPU381_REG_VP9_DATA_SIZE,
              vdpu381_field_pack(StreamLength - Pic->first_partition_size,
                                 VDPU381_REG078_VP9_DATA_SIZE_SHIFT,
                                 VDPU381_REG078_VP9_DATA_SIZE_WIDTH));

   /* reg079～087：有效参考的行距与亮度平面大小取参考表面自己的值；缺失与越
    * 界参考只回退地址，这三组寄存器保持 0。行距与平面大小都以 16 字节为一格。 */
   for (Ref = 0u; Ref < 3u; Ref++) {
      uint32_t Missing = ref_fallen_back(Frame, Ref);
      uint32_t Surface = (Missing != 0u) ? Pic->CurrPic.Index7Bits
                                         : Pic->frame_refs[Ref].Index7Bits;
      uint64_t YSize = (uint64_t)Surfaces[Surface].Stride *
                       Surfaces[Surface].HeightAligned;

      PARAM_ADD(VDPU381_VP9_REF_STRIDE_Y_REG(Ref),
                (Missing != 0u) ? 0u : Surfaces[Surface].Stride / 16u);
      PARAM_ADD(VDPU381_VP9_REF_STRIDE_UV_REG(Ref),
                (Missing != 0u) ? 0u : Surfaces[Surface].Stride / 16u);
      PARAM_ADD(VDPU381_VP9_REF_Y_SIZE_REG(Ref),
                vdpu381_field_pack((Missing != 0u) ? 0u : (uint32_t)(YSize / 16u),
                                   VDPU381_REG085_VP9_REF_Y_SIZE_SHIFT,
                                   VDPU381_REG085_VP9_REF_Y_SIZE_WIDTH));
   }

   /* reg088～093：运动矢量缩放，只在非帧内帧写（帧内帧写 0）。 */
   for (Ref = 0u; Ref < 3u; Ref++) {
      PARAM_ADD(VDPU381_VP9_REF_SCALE_HOR_REG(Ref),
                (Intra != 0u) ? 0u : Frame->ScaleHor[Ref]);
      PARAM_ADD(VDPU381_VP9_REF_SCALE_VER_REG(Ref),
                (Intra != 0u) ? 0u : Frame->ScaleVer[Ref]);
   }

   PARAM_ADD(VDPU381_REG_VP9_REF_DELTA,
              vdpu381_field_pack((Intra != 0u) ? 0u : Frame->RefDeltas28,
                                 VDPU381_REG094_VP9_REF_DELTAS_SHIFT,
                                 VDPU381_REG094_VP9_REF_DELTAS_WIDTH));

   /* reg095～100：帧号（reg099、reg100 在读缺省表与轮换帧写 0）。 */
   for (Ref = 0u; Ref < 3u; Ref++)
      PARAM_ADD(VDPU381_VP9_REF_FRAME_NUM_REG(Ref), Frame->RefFrameNum[Ref]);
   PARAM_ADD(VDPU381_REG_VP9_COL_FRAME_NUM, Frame->ColFrameNum);
   PARAM_ADD(VDPU381_REG_VP9_PROB_FRAME_NUM, Frame->ProbFrameNum);
   PARAM_ADD(VDPU381_REG_VP9_SEG_FRAME_NUM, Frame->SegIdFrameNum);

   PARAM_ADD(VDPU381_REG(101), 0u);
   PARAM_ADD(VDPU381_REG(102), 0u);

   /* reg103：概率表的开关（位 20～31；inter_coef 的刷新位恒 0）。 */
   Reg103 = vdpu381_field_pack(1u, VDPU381_REG103_VP9_UPDATE_EN_SHIFT,
                               VDPU381_REG103_VP9_UPDATE_EN_WIDTH) |
            vdpu381_field_pack(Frame->RefreshEn,
                               VDPU381_REG103_VP9_REFRESH_EN_SHIFT,
                               VDPU381_REG103_VP9_REFRESH_EN_WIDTH) |
            vdpu381_field_pack(Frame->ProbSaveEn,
                               VDPU381_REG103_VP9_SAVE_EN_SHIFT,
                               VDPU381_REG103_VP9_SAVE_EN_WIDTH) |
            vdpu381_field_pack(Intra, VDPU381_REG103_VP9_INTRA_ONLY_SHIFT,
                               VDPU381_REG103_VP9_INTRA_ONLY_WIDTH) |
            vdpu381_field_pack((Intra == 0u &&
                                Hdr->TxMode == VCODEC_VP9_TX_MODE_SELECT)
                                   ? 1u : 0u,
                               VDPU381_REG103_VP9_TX_MODE_REFRESH_EN_SHIFT,
                               VDPU381_REG103_VP9_TX_MODE_REFRESH_EN_WIDTH) |
            vdpu381_field_pack(1u,
                               VDPU381_REG103_VP9_REF_MODE_REFRESH_EN_SHIFT,
                               VDPU381_REG103_VP9_REF_MODE_REFRESH_EN_WIDTH) |
            vdpu381_field_pack(1u,
                               VDPU381_REG103_VP9_SINGLE_REF_REFRESH_EN_SHIFT,
                               VDPU381_REG103_VP9_SINGLE_REF_REFRESH_EN_WIDTH) |
            vdpu381_field_pack(1u,
                               VDPU381_REG103_VP9_COMP_REF_REFRESH_EN_SHIFT,
                               VDPU381_REG103_VP9_COMP_REF_REFRESH_EN_WIDTH) |
            vdpu381_field_pack((Intra == 0u && Pic->interp_filter ==
                                VCODEC_VP9_INTERP_SWITCHABLE) ? 1u : 0u,
                               VDPU381_REG103_VP9_INTERP_REFRESH_EN_SHIFT,
                               VDPU381_REG103_VP9_INTERP_REFRESH_EN_WIDTH) |
            vdpu381_field_pack((Pic->allow_high_precision_mv != 0u) ? 1u : 0u,
                               VDPU381_REG103_VP9_HIGH_PREC_MV_SHIFT,
                               VDPU381_REG103_VP9_HIGH_PREC_MV_WIDTH) |
            vdpu381_field_pack(Frame->LastKeyFlag,
                               VDPU381_REG103_VP9_LAST_KEY_FRAME_SHIFT,
                               VDPU381_REG103_VP9_LAST_KEY_FRAME_WIDTH) |
            vdpu381_field_pack(0u,
                               VDPU381_REG103_VP9_INTER_COEF_REFRESH_EN_SHIFT,
                               VDPU381_REG103_VP9_INTER_COEF_REFRESH_EN_WIDTH);
   PARAM_ADD(VDPU381_REG_VP9_PROB_CTRL, Reg103);

   PARAM_ADD(VDPU381_REG(104), 0u);
   PARAM_ADD(VDPU381_REG(105), 0u);

   /* reg106～111：有效参考的编码宽高（DXVA 的 ref_frame_coded_width/height），
    * 缺失与越界参考保持 0。 */
   for (Ref = 0u; Ref < 3u; Ref++) {
      uint32_t Missing = ref_fallen_back(Frame, Ref);

      PARAM_ADD(VDPU381_VP9_REF_WIDTH_REG(Ref),
                (Missing != 0u) ? 0u : Frame->RefWidth[Ref]);
      PARAM_ADD(VDPU381_VP9_REF_HEIGHT_REG(Ref),
                (Missing != 0u) ? 0u : Frame->RefHeight[Ref]);
   }

   PARAM_ADD(VDPU381_REG(112), 0u);

#undef PARAM_ADD

   return VCODEC_WTAB_OK;
}

/* 地址段（寄存器 128～197）。带地址标志的恰是内核 VP9 集合的 44 个。 */
static uint32_t
write_addr (RKG_VID_SUB_PRIV *Table, const VCODEC_VP9_BUILD_IN *In,
            const VCODEC_VP9_FRAME *Frame, const VCODEC_VP9_LAYOUT *Layout,
            VCODEC_WTAB_ERROR *W)
{
   const DXVA_PicParams_VP9 *Pic = In->Pic;
   const VCODEC_VP9_SURFACE *Surfaces = In->Surfaces;
   uint32_t Curr = Pic->CurrPic.Index7Bits;
   uint32_t i, Ret;

#define ADDR_ADD(reg, iova)                                                    \
   do {                                                                        \
      Ret = vdpu381_add_addr(Table, (reg), (uint32_t)(iova), W);               \
      if (Ret != VCODEC_WTAB_OK)                                               \
         return Ret;                                                           \
   } while (0)

#define VALUE_ADD(reg, value)                                                  \
   do {                                                                        \
      Ret = vdpu381_add_value(Table, (reg), (value), W);                       \
      if (Ret != VCODEC_WTAB_OK)                                               \
         return Ret;                                                           \
   } while (0)

   ADDR_ADD(VDPU381_REG_RLC_BASE, In->StreamGpu);
   ADDR_ADD(VDPU381_REG_RLCWRITE_BASE, In->StreamGpu);
   ADDR_ADD(VDPU381_REG_DECOUT_BASE, Surfaces[Curr].YAddress);
   ADDR_ADD(VDPU381_REG_COLMV_CUR_BASE, Surfaces[Curr].ColmvAddress);
   ADDR_ADD(VDPU381_REG_ERROR_REF_BASE, 0u);

   Ret = vdpu381_write_rcb(Table, In->RcbGpu, Layout->Rcb, W);
   if (Ret != VCODEC_WTAB_OK)
      return Ret;

   /* reg143～159 保留；reg161（SPS/PPS 格）与 reg163（初始参考表）是 H.264
    * 与 HEVC 共用的段，VP9 写普通值 0。 */
   for (i = 0u; i < 17u; i++)
      VALUE_ADD(VDPU381_REG_ADDR_RSVD_143 + 4u * i, 0u);

   ADDR_ADD(VDPU381_REG_DELTA_PROB_BASE, In->PerFrameGpu);
   VALUE_ADD(VDPU381_REG_PPS_HEAD_BASE, 0u);
   ADDR_ADD(VDPU381_REG_LAST_PROB_BASE,
            In->CtxGpu + (Frame->CtxValid != 0u
                             ? VCODEC_VP9_CTX_OFFSET(Frame->Ctx) : 0u));
   VALUE_ADD(VDPU381_REG_RPS_BASE, 0u);

   /* reg164～166：LAST、GOLDEN、ALTREF 的亮度地址；reg173～179（参考槽
    * 3～15 的剩余位）VP9 不用，内核不把它们列为 VP9 的地址寄存器，写普通
    * 值 0（reg167～172 另作计数区、段图、上一帧 colmv 与概率写回的地址，
    * 见下面五条）。 */
   for (i = 0u; i < 3u; i++) {
      uint32_t Missing = ref_fallen_back(Frame, i);
      uint32_t Surface = (Missing != 0u) ? Curr
                                         : Pic->frame_refs[i].Index7Bits;

      ADDR_ADD(VDPU381_VP9_REF_ADDR_REG(i), Surfaces[Surface].YAddress);
   }
   for (i = 0u; i < 7u; i++)
      VALUE_ADD(VDPU381_REG_REF_BASE + 4u * (9u + i), 0u);

   ADDR_ADD(VDPU381_REG_VP9_COUNT_BASE,
            In->PerFrameGpu + VCODEC_VP9_COUNT_OFFSET);
   /* reg168：与过去独立的帧与宽高变化的帧读上下文块里的全 0 段图区，其余帧
    * 读轮换出的上一块（规则见 vcodec_vp9_state.c 的 SegLastZero）。 */
   ADDR_ADD(VDPU381_REG_VP9_SEG_LAST_BASE,
            (Frame->SegLastZero != 0u)
               ? In->CtxGpu + VCODEC_VP9_ZERO_SEGMAP_OFFSET
               : In->SegMapGpu + Frame->SegBlockLast * Layout->SegMapBlockSize);
   ADDR_ADD(VDPU381_REG_VP9_SEG_CUR_BASE,
            In->SegMapGpu + Frame->SegBlockCur * Layout->SegMapBlockSize);
   /* reg170：帧内帧与容错帧指本帧输出面的 colmv（照 Linux 主线）；其余帧取
    * 状态层的参考地址，还没有参考 colmv 时照 MPP 回退到当前帧的 colmv。 */
   ADDR_ADD(VDPU381_REG_VP9_PREV_COLMV_BASE,
            (Frame->ColmvSelf == 0u && Frame->PrevColmvAddr != 0u)
               ? Frame->PrevColmvAddr : Surfaces[Curr].ColmvAddress);
   ADDR_ADD(VDPU381_REG(171), 0u);
   ADDR_ADD(VDPU381_REG_VP9_PROB_WRITE_BASE,
            In->CtxGpu + VCODEC_VP9_CTX_OFFSET(Frame->Ctx));

   /* reg180（缩放表）与 reg184～196（参考 colmv 槽 3～15）、reg197（CABAC
    * 表）VP9 不用，在内核的地址集合里，写地址标志加 0。 */
   ADDR_ADD(VDPU381_REG_SCANLIST_BASE, 0u);
   for (i = 0u; i < 3u; i++) {
      uint32_t Missing = ref_fallen_back(Frame, i);
      uint32_t Surface = (Missing != 0u) ? Curr
                                         : Pic->frame_refs[i].Index7Bits;

      ADDR_ADD(VDPU381_VP9_REF_COLMV_ADDR_REG(i), Surfaces[Surface].ColmvAddress);
   }
   for (i = 0u; i < 13u; i++)
      ADDR_ADD(VDPU381_REG_REF_COLMV_BASE + 4u * (3u + i), 0u);
   ADDR_ADD(VDPU381_REG_CABAC_TABLE_BASE, 0u);

#undef ADDR_ADD
#undef VALUE_ADD

   return VCODEC_WTAB_OK;
}

/* POC 高位段（寄存器 200～204）：H.264 与 HEVC 共用的段，VP9 写全 0 清残留。 */
static uint32_t
write_poc_high (RKG_VID_SUB_PRIV *Table, VCODEC_WTAB_ERROR *W)
{
   uint32_t i, Ret;

#define POC_ADD(reg, value)                                                    \
   do {                                                                        \
      Ret = vdpu381_add_value(Table, (reg), (value), W);                       \
      if (Ret != VCODEC_WTAB_OK)                                               \
         return Ret;                                                           \
   } while (0)

   for (i = 0u; i < 4u; i++)
      POC_ADD(VDPU381_REG_REF_POC_HIGH + 4u * i, 0u);
   POC_ADD(VDPU381_REG_CUR_POC_HIGH, 0u);

#undef POC_ADD

   return VCODEC_WTAB_OK;
}

static const char *const vp9_reason[] = {
   "OK",
   "INPUT_NULL",
   "PIC_NULL",
   "PRIV_NULL",
   "SLICE_NULL",
   "SLICE_COUNT",
   "SLICE_LOCATION",
   "SLICE_CHOP",
   "STREAM_NULL",
   "STREAM_CAPACITY",
   "SURFACE_NULL",
   "PERFRAME_NULL",
   "PROFILE",
   "BIT_DEPTH",
   "SUBSAMPLING",
   "EXTRA_PLANE",
   "CUR_PIC",
   "STREAM_MARKER",
   "SHOW_EXISTING",
   "SUPERFRAME",
   "HEADER_SIZE",
   "LAYOUT",
   "HDR",
   "STATE",
   "DELTA",
   "WTAB",
   "STATE_NULL",
   "SYNC_CODE",
   "FRAME_SIZE",
   "FRAME_TYPE",
};

const char *
vcodec_vp9_reason_name (uint32_t Code)
{
   if (Code < VCODEC_VP9_REJ_TOTAL)
      return vp9_reason[Code];
   return "?";
}

uint32_t
vcodec_vp9_build (const VCODEC_VP9_BUILD_IN *In, VCODEC_VP9_STATE *State,
                  RKG_VID_SUB_PRIV *Priv, VCODEC_VP9_BUILD_OUT *Out,
                  VCODEC_VP9_ERROR *Err)
{
   VCODEC_VP9_LAYOUT    Layout;
   VCODEC_LAYOUT_ERROR  LErr;
   VCODEC_VP9_HDR       Hdr;
   VCODEC_VP9_DELTA_SEG Seg;
   VCODEC_VP9_FRAME     Frame;
   VCODEC_WTAB_ERROR    WErr;
   uint32_t             StreamLength, Intra, Ret, i;

   if (Err != NULL) {
      Err->Code  = VCODEC_VP9_OK;
      Err->Field = NULL;
      Err->Value = 0u;
      Err->Reg   = 0u;
      Err->SubCode = 0u;
      Err->Expected = 0u;
   }
   if (Out != NULL) {
      Out->Ctx = 0u;
      Out->CtxValid = 0u;
      Out->SegRotate = 0u;
      Out->MissingMask = 0u;
      Out->RefDimMask = 0u;
   }

   if (In == NULL)
      return reject(Err, VCODEC_VP9_REJ_INPUT_NULL, "in", 0u);
   if (In->Pic == NULL)
      return reject(Err, VCODEC_VP9_REJ_PIC_NULL, "pic", 0u);
   if (Priv == NULL)
      return reject(Err, VCODEC_VP9_REJ_PRIV_NULL, "priv", 0u);
   if (State == NULL)
      return reject(Err, VCODEC_VP9_REJ_STATE_NULL, "state", 0u);
   if (In->Surfaces == NULL)
      return reject(Err, VCODEC_VP9_REJ_SURFACE_NULL, "surfaces", 0u);
   if (In->Slices == NULL || In->SliceCount == 0u)
      return reject(Err, VCODEC_VP9_REJ_SLICE_NULL, "slices",
                    In->Slices == NULL ? 0u : In->SliceCount);
   if (In->SliceCount != 1u)
      return reject(Err, VCODEC_VP9_REJ_SLICE_COUNT, "slices", In->SliceCount);
   if (In->Slices[0].BSNALunitDataLocation != 0u)
      return reject(Err, VCODEC_VP9_REJ_SLICE_LOCATION,
                    "slice[0].BSNALunitDataLocation",
                    In->Slices[0].BSNALunitDataLocation);
   if (In->Slices[0].wBadSliceChopping != 0u)
      return reject(Err, VCODEC_VP9_REJ_SLICE_CHOP, "wBadSliceChopping",
                    In->Slices[0].wBadSliceChopping);
   if (In->StreamCpu == NULL)
      return reject(Err, VCODEC_VP9_REJ_STREAM_NULL, "stream.cpu", 0u);
   if (In->PerFrameCpu == NULL)
      return reject(Err, VCODEC_VP9_REJ_PERFRAME_NULL, "perframe.cpu", 0u);

   /* 帧长取片控制的 SliceBytesInBuffer；VP9 每次提交只放一帧。帧长超过码
    * 流缓冲容量时在读任何码流字节之前拒绝。 */
   StreamLength = In->Slices[0].SliceBytesInBuffer;
   if (StreamLength > In->StreamCapacity)
      return reject(Err, VCODEC_VP9_REJ_STREAM_CAPACITY,
                    "slice[0].SliceBytesInBuffer", StreamLength);

   /* 不支持的取值逐一拒绝。DXVA 的 profile 是 8 位字段，0 与 2 之外的取值
    * （1、3 与未定义的 4～255）都拒绝。 */
   if (In->Pic->profile != 0u && In->Pic->profile != 2u)
      return reject(Err, VCODEC_VP9_REJ_PROFILE, "profile", In->Pic->profile);

   /* 位深：profile 0 两路都是 0，profile 2 两路都是 2；不同按先查到的一路
    * 拒绝。 */
   {
      uint32_t Depth = (In->Pic->profile == 2u) ? 2u : 0u;

      if (In->Pic->BitDepthMinus8Luma != Depth)
         return reject(Err, VCODEC_VP9_REJ_BIT_DEPTH, "BitDepthMinus8Luma",
                       In->Pic->BitDepthMinus8Luma);
      if (In->Pic->BitDepthMinus8Chroma != Depth)
         return reject(Err, VCODEC_VP9_REJ_BIT_DEPTH, "BitDepthMinus8Chroma",
                       In->Pic->BitDepthMinus8Chroma);
   }

   if (In->Pic->subsampling_x != 1u || In->Pic->subsampling_y != 1u)
      return reject(Err, VCODEC_VP9_REJ_SUBSAMPLING,
                    (In->Pic->subsampling_x != 1u) ? "subsampling_x"
                                                   : "subsampling_y",
                    (In->Pic->subsampling_x != 1u) ? In->Pic->subsampling_x
                                                   : In->Pic->subsampling_y);
   if (In->Pic->extra_plane != 0u)
      return reject(Err, VCODEC_VP9_REJ_EXTRA_PLANE, "extra_plane",
                    In->Pic->extra_plane);
   if (In->Pic->CurrPic.Index7Bits == 127u)
      return reject(Err, VCODEC_VP9_REJ_CUR_PIC, "CurrPic.Index7Bits",
                    In->Pic->CurrPic.Index7Bits);

   /* 两个头大小在先：它保证非压缩头的字节数在 1 与帧长之间，码流头的核对
    * 只在这个范围里读。 */
   Ret = check_header_size(In->Pic, StreamLength, Err);
   if (Ret != VCODEC_VP9_OK)
      return Ret;
   Ret = check_stream_head(In, StreamLength, Err);
   if (Ret != VCODEC_VP9_OK)
      return Ret;

   /* 缓冲布局：宽高、行距、对齐高度与补零后的码流长度。 */
   memset(&LErr, 0, sizeof(LErr));
   Ret = vcodec_vp9_layout(In->Pic->width, In->Pic->height,
                           (In->Pic->profile == 2u) ? VCODEC_VP9_BIT_DEPTH_10
                                                    : VCODEC_VP9_BIT_DEPTH_8,
                           In->OutputStride, In->OutputHeight, StreamLength,
                           &Layout, &LErr);
   if (Ret != VCODEC_VP9_LAYOUT_OK)
      return reject_sub(Err, VCODEC_VP9_REJ_LAYOUT, &LErr);

   if ((uint64_t)Layout.StreamSize > In->StreamCapacity)
      return reject(Err, VCODEC_VP9_REJ_STREAM_CAPACITY, "stream.capacity",
                    (uint32_t)Layout.StreamSize);

   Intra = is_intra(In->Pic);

   /* 压缩头：越过 first_partition_size 或标记位非 0 由该层拒绝。 */
   memset(&Hdr, 0, sizeof(Hdr));
   Ret = parse_hdr(In, Intra, &Hdr, Err);
   if (Ret != VCODEC_VP9_OK)
      return Ret;

   /* 跨帧决策（纯计算，含参考尺寸界与参考位深）；失败不动状态。 */
   memset(&Frame, 0, sizeof(Frame));
   Ret = vcodec_vp9_state_frame(In->Pic, State, &Frame, &LErr);
   if (Ret != VCODEC_VP9_STATE_OK)
      return reject_sub(Err, VCODEC_VP9_REJ_STATE, &LErr);

   /* 五段写表只读入参与跨帧决策，不读码流与每帧块，先于写缓冲完成。 */
   vcodec_wtab_init(Priv, VCODEC_WTAB_FMT_VP9);

   memset(&WErr, 0, sizeof(WErr));
   Ret = write_common(Priv, In, &Frame, &Layout, &WErr);
   if (Ret == VCODEC_WTAB_OK)
      Ret = write_param(Priv, In, &Frame, &Hdr, StreamLength, Intra, &WErr);
   if (Ret == VCODEC_WTAB_OK)
      Ret = write_addr(Priv, In, &Frame, &Layout, &WErr);
   if (Ret == VCODEC_WTAB_OK)
      Ret = write_poc_high(Priv, &WErr);
   if (Ret == VCODEC_WTAB_OK)
      Ret = vdpu381_write_stat(Priv, &WErr);
   if (Ret == VCODEC_WTAB_OK)
      Ret = vcodec_wtab_finish(Priv, In->ResvStart, In->ResvSize, &WErr);
   if (Ret != VCODEC_WTAB_OK)
      return vcodec_vp9_reject_wtab(Err, &WErr);

   /* 全部核对通过后才写缓冲：码流补零到 align(帧长, 16) + 0x80；每帧块清
    * 计数区、写差分表。差分表层只核对指针与块长，入口已保证两者，这里的拒
    * 绝只在库自身出错时出现。 */
   memset(&Seg, 0, sizeof(Seg));
   for (i = 0u; i < 7u; i++)
      Seg.Tree[i] = In->Pic->stVP9Segments.tree_probs[i];
   for (i = 0u; i < 3u; i++)
      Seg.Pred[i] = In->Pic->stVP9Segments.pred_probs[i];

   memset(In->StreamCpu + StreamLength, 0,
          (size_t)(Layout.StreamSize - StreamLength));
   memset(In->PerFrameCpu + VCODEC_VP9_COUNT_OFFSET, 0,
          VCODEC_VP9_COUNT_SIZE);
   Ret = (Intra != 0u)
            ? vcodec_vp9_delta_intra(In->PerFrameCpu, VCODEC_VP9_DELTA_SIZE,
                                     &Hdr, &Seg, &LErr)
            : vcodec_vp9_delta_inter(In->PerFrameCpu, VCODEC_VP9_DELTA_SIZE,
                                     &Hdr, &Seg, &LErr);
   if (Ret != VCODEC_VP9_DELTA_OK)
      return reject_sub(Err, VCODEC_VP9_REJ_DELTA, &LErr);

   /* 帧内帧不使用参考：内部的缺失位图只用于回退地址，不作为缺失参考报给
    * 调用方；越界位图只在帧间帧上判，帧内帧本来为 0。 */
   if (Out != NULL) {
      Out->Ctx = Frame.Ctx;
      Out->CtxValid = Frame.CtxValid;
      Out->SegRotate = Frame.SegRotate;
      Out->MissingMask = (Intra != 0u) ? 0u : Frame.MissingMask;
      Out->RefDimMask = (Intra != 0u) ? 0u : Frame.RefDimMask;
   }

   /* 出表核对通过才落状态；上面的每个失败路径都不经过这里。 */
   vcodec_vp9_state_commit(In->Pic, In->Surfaces, State, &Frame);

   return VCODEC_VP9_OK;
}
