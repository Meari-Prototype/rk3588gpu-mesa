/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9ResOpt.h --
 *    D3D9 四个可选资源入口的纯判定（D3D9Resource.cpp 的入口调用，PC 单测
 *    D3D9ResOpt_test.cpp，不依赖 windows.h / WDK 头 / gallium）。四块内容：
 *      1. 系统内存上传（UpdateSubresourceUP）的目的框与源字节数。目的框为
 *         整面时由子资源的尺寸填；给了框时核次序、范围，块压缩格式另核块
 *         对齐。源数据要读的字节数按行距与层距算出，调用点据此只读源缓冲
 *         里实际用到的部分。
 *      2. 丢弃（Discard）的子资源范围：首子资源与个数落在资源的子资源表内。
 *      3. 单色卷积核的宽高取值。
 *      4. 按位合成（ComposeRects）的参数：两个资源句柄、矩形数、操作。
 *    1、3、4 的判定只在这里写一次：调用点按结果写日志或回错误码，不另写
 *    上限与取值范围。
 *
 *    子资源号到级与面不在这里换算：D3D9Private.h 的 D3D9PipeMipLevel 与
 *    D3D9PipeLayer 是 D3D9 一侧唯一的换算处，入口照它们取级与面。
 *
 *    格式的每像素字节数与块压缩的每块字节数也不在这里建表：D3D9Resource.cpp
 *    的 D3D9FormatBytesPerPixel、D3D9FormatBlockSize 与
 *    D3D9FormatIsBlockCompressed 是 D3D9 一侧唯一的一张表（行距计算与上传都
 *    用它）。调用点按格式算好每像素或每块字节数、格式类别传进来，两处不各
 *    存一份。
 * 文档：D9-RES-OPT
 */

#ifndef D3D10UMD_D3D9_RESOPT_H
#define D3D10UMD_D3D9_RESOPT_H

#include <stdint.h>

namespace d3d10umd_d9resopt {

/* ------------------------------------------------------------------ */
/* 复制与上传的标志位                                                   */
/* ------------------------------------------------------------------ */

/* D3DDDIARG_COPYFLAGS 的位 [SDK: um/d3dumddi.h 的 D3DDDIARG_COPYFLAGS]。
 * 低两位是性能提示：Discard 表示旧内容不要了，NoOverwrite 表示这次写不与
 * 先前的写重叠；BoxValid 表示 DstBox 有效，为 0 时目的框是整个子资源。
 * 头里是位域，位值进不了 static_assert，由单测按 SDK 头注释列的位值逐个
 * 传入（与 D3D9Lock.h 的 D3DDDI_LOCKFLAGS 同一做法）。 */
static const unsigned COPY_NO_OVERWRITE = 0x00000001u;
static const unsigned COPY_DISCARD = 0x00000002u;
static const unsigned COPY_BOX_VALID = 0x01000000u;

/* ------------------------------------------------------------------ */
/* 一、系统内存上传：目的框与源字节数                                   */
/* ------------------------------------------------------------------ */

/* 子资源的格式类别。REGULAR 按每像素算，BLOCK 按 4x4 的块算，BUFFER 只有
 * 一个字节维度。类别的来源是 D3D9FormatIsBlockCompressed 与资源的类（见
 * 文件头）。 */
enum UpFormatKind {
   UP_FORMAT_REGULAR = 0,
   UP_FORMAT_BLOCK = 1,
   UP_FORMAT_BUFFER = 2,
};

/* 块压缩的块边长（像素）。D3D9 的块压缩格式一律 4x4 [SDK: um/d3dumddi.h
 * 的 D3DDDIFMT_DXT1 起的一组，块大小见 D3D9Resource.cpp 的
 * D3D9FormatBlockSize]。 */
enum { UP_BLOCK_EDGE = 4 };

/* 子资源的几何与格式。depth 为 0 时按 1 层算，二维资源的层数就是 1。
 * unit_bytes 是每像素字节数（REGULAR）或每块字节数（BLOCK）。缓冲的字节数
 * 放在 width，unit_bytes 不用于缓冲。 */
struct UpGeometry {
   unsigned kind;
   unsigned width;
   unsigned height;
   unsigned depth;
   unsigned unit_bytes;
};

/* 目的框，字段与次序同 D3DDDIBOX [SDK: um/d3dumddi.h 的 D3DDDIBOX]。 */
struct UpBox {
   unsigned left;
   unsigned top;
   unsigned front;
   unsigned right;
   unsigned bottom;
   unsigned back;
};

/* 上传被拒的原因。名字是英文短串，调用点写进日志的 reason= 一项，同一原因
 * 只写第一次。 */
enum UpReject {
   UP_OK = 0,
   UP_BOX_ORDER,     /* left >= right、top >= bottom 或 front >= back */
   UP_BOX_RANGE,     /* 框的终点超出子资源的尺寸 */
   UP_BLOCK_ALIGN,   /* 块压缩格式的框没有落在块边界上 */
};

inline const char *
UpRejectName(UpReject reject)
{
   switch (reject) {
   case UP_OK:          return "ok";
   case UP_BOX_ORDER:   return "box-order";
   case UP_BOX_RANGE:   return "box-range";
   case UP_BLOCK_ALIGN: return "block-align";
   }
   return "?";
}

/* 检查结果。reject 不是 UP_OK 时 dst 与 src_bytes 无意义（都写 0）。
 * src_bytes 是源缓冲里这一框实际占用的字节数，算法是
 *   (层数 - 1) × 层距 + (行数 - 1) × 行距 + 一行的字节数，
 * 块压缩按块行与块列算，缓冲只有一个维度时就是框的长度。 */
struct UpPlan {
   UpReject reject;
   UpBox dst;
   uint64_t src_bytes;
};

/* 目的框与源字节数（文件头第 1 块）。box_valid 为 0 时不看 box（运行时在
 * 这时的框是未初始化的值），目的框按尺寸填整面。判定次序：次序、范围、
 * 块对齐，与 D3D9 运行时的口径一致，先报最先不合的一项。 */
inline UpPlan
UpdateUpPlan(const UpGeometry &geometry, bool box_valid, const UpBox &box,
             unsigned row_pitch, unsigned depth_pitch)
{
   UpPlan out = {};
   const unsigned depth = geometry.depth ? geometry.depth : 1;

   out.reject = UP_OK;

   UpBox dst = box;
   if (!box_valid) {
      dst.left = 0;
      dst.top = 0;
      dst.front = 0;
      dst.right = geometry.width;
      dst.bottom = geometry.height;
      dst.back = depth;
   }

   /* 缓冲没有行列：目的框只从前到后走一遍，顶、底、前、后不参与。运行时
    * 对缓冲填的也是 Left/Right 为字节偏移。缓冲的字节数放在 width，源字节
    * 数按框的字节跨度算，unit_bytes 不参与。 */
   if (geometry.kind == UP_FORMAT_BUFFER) {
      if (dst.left >= dst.right) {
         out.reject = UP_BOX_ORDER;
         return out;
      }
      if (dst.right > geometry.width) {
         out.reject = UP_BOX_RANGE;
         return out;
      }
      out.dst = dst;
      out.src_bytes = dst.right - dst.left;
      return out;
   }

   if (dst.left >= dst.right || dst.top >= dst.bottom ||
       dst.front >= dst.back) {
      out.reject = UP_BOX_ORDER;
      return out;
   }
   if (dst.right > geometry.width || dst.bottom > geometry.height ||
       dst.back > depth) {
      out.reject = UP_BOX_RANGE;
      return out;
   }

   if (geometry.kind == UP_FORMAT_BLOCK) {
      /* 块压缩的框按整块写：起点落在块边界上；终点落在块边界上，或正好是
       * 子资源的边长（mip 的边长不是 4 的倍数时，最后一个块只有一部分落在
       * 资源内，运行时的框终点可以等于边长）。 */
      if (dst.left % UP_BLOCK_EDGE || dst.top % UP_BLOCK_EDGE ||
          (dst.right % UP_BLOCK_EDGE && dst.right != geometry.width) ||
          (dst.bottom % UP_BLOCK_EDGE && dst.bottom != geometry.height)) {
         out.reject = UP_BLOCK_ALIGN;
         return out;
      }
   }

   /* 有效行列数：块压缩按块计，起点已对齐，所以跨度按块取整。 */
   unsigned rows = dst.bottom - dst.top;
   unsigned units = dst.right - dst.left;
   if (geometry.kind == UP_FORMAT_BLOCK) {
      rows = (rows + UP_BLOCK_EDGE - 1) / UP_BLOCK_EDGE;
      units = (units + UP_BLOCK_EDGE - 1) / UP_BLOCK_EDGE;
   }

   const uint64_t layers = dst.back - dst.front;
   const uint64_t row_bytes = (uint64_t)units * geometry.unit_bytes;

   out.dst = dst;
   out.src_bytes = (layers - 1) * depth_pitch +
      (uint64_t)(rows - 1) * row_pitch + row_bytes;
   return out;
}

/* ------------------------------------------------------------------ */
/* 二、丢弃：子资源范围                                                 */
/* ------------------------------------------------------------------ */

/* Discard 的子资源范围（文件头第 2 块）。子资源数不能为 0；范围必须整段
 * 落在 0～子资源数之内。丢弃只是提示，范围越界说明运行时与驱动对资源的
 * 子资源数理解不一致，入口按参数无效拒绝并写原因。 */
inline bool
DiscardRangeOk(unsigned first_subresource, unsigned num_subresources,
               unsigned subresource_count)
{
   if (num_subresources == 0)
      return false;
   if (first_subresource >= subresource_count)
      return false;
   return num_subresources <= subresource_count - first_subresource;
}

/* ------------------------------------------------------------------ */
/* 三、单色卷积核的取值                                                 */
/* ------------------------------------------------------------------ */

/* 卷积核的宽高范围 [参考: ext-src/ms-ddi-d3d9-mpo-opt\
 * api\nf-d3d9-idirect3ddevice9ex-setconvolutionmonokernel.md]："the filter
 * kernel resolution ranges from 1 x 1 to 7 x 7"。 */
enum {
   CONV_KERNEL_MIN = 1,
   CONV_KERNEL_MAX = 7,
};

inline bool
ConvKernelOk(unsigned width, unsigned height)
{
   return width >= CONV_KERNEL_MIN && width <= CONV_KERNEL_MAX &&
      height >= CONV_KERNEL_MIN && height <= CONV_KERNEL_MAX;
}

/* ------------------------------------------------------------------ */
/* 四、按位合成的参数                                                   */
/* ------------------------------------------------------------------ */

/* D3DDDI_COMPOSERECTSOP 的取值 [SDK: um/d3dumddi.h 的 D3DDDI_COMPOSERECTSOP]。
 * FORCE_UINT 是枚举的哨兵值，不是可用的操作。 */
enum {
   COMPOSE_RECTS_COPY = 1,
   COMPOSE_RECTS_OR = 2,
   COMPOSE_RECTS_AND = 3,
   COMPOSE_RECTS_NEG = 4,
   COMPOSE_RECTS_MAX_RECTS = 0xFFFF,
};

/* 按位合成的入参。句柄只用来判空与比较是否同一份资源，所以收 void *，
 * 不引入 Windows 的 HANDLE。 */
struct ComposeRectsArgs {
   const void *src_resource;
   const void *dst_resource;
   unsigned num_rects;
   unsigned operation;
};

/* 第一个不合格的字段名，全部合格时为 nullptr（文件头第 4 块）。两句柄必须
 * 非空且指向两份不同的资源：D3D9Ex 的 ComposeRects 在源与目的相同时没有
 * 意义，运行时不会送，送到即视为参数错误。矩形数的上限是 Where 描述表用
 * 的 16 位计数 [SDK: um/d3dumddi.h 的 D3DDDIARG_COMPOSERECTS，NumRects 为
 * UINT，D3D9 的 API 侧上限 0xFFFF]。 */
inline const char *
ComposeRectsArgsOk(const ComposeRectsArgs &args)
{
   if (args.src_resource == nullptr)
      return "source-resource";
   if (args.dst_resource == nullptr)
      return "destination-resource";
   if (args.src_resource == args.dst_resource)
      return "same-resource";
   if (args.num_rects > COMPOSE_RECTS_MAX_RECTS)
      return "rect-count";
   if (args.operation < COMPOSE_RECTS_COPY ||
       args.operation > COMPOSE_RECTS_NEG)
      return "operation";
   return nullptr;
}

} /* namespace d3d10umd_d9resopt */

#endif /* D3D10UMD_D3D9_RESOPT_H */
