/* SPDX-License-Identifier: MIT */

/**************************************************************************
 *
 * Copyright  VMware, Inc.
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sub license, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT.
 * IN NO EVENT SHALL THE COPYRIGHT HOLDERS, AUTHORS AND/OR ITS SUPPLIERS BE
 * LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF
 * CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 **************************************************************************/

/*
 * ShaderTGSI_uav.c -- 可读写资源的声明与访问，以及 g#、u#、t# 三种存储共用的
 * 原始与结构化读写、原子（SM 5.0）。
 *
 * 部分代码移植自 ref/virtio-win-mesa 的 ShaderTGSI.c：
 *   - 有类型 UAV 声明 DCL_UNORDERED_ACCESS_VIEW_TYPED：；
 *   - 原始与结构化 UAV 声明：；
 *   - 原始与结构化 SRV 声明：；
 *   - 按 32 位字逐分量读写：sample_i_buffer_dwords_ureg_emit :、
 *     image_buffer_load_dwords_ureg_emit :；LD_RAW、LD_STRUCTURED、
 *     STORE_RAW、STORE_STRUCTURED 的 g#、u#、t# 分支与原子 :、
 *     :、:。参考实现每种存储各写一遍地址换算，这里合成
 *     一份（Shader_tgsi_mem_*），存储类别只决定寻址单位与指令；
 *   - LD_UAV_TYPED：；STORE_UAV_TYPED：；
 *   - bufinfo 的原始与结构化算术：；UAV 分支与 t# 分支：。
 * 槽位约定、回错文字与本项目的状态结构是新增的。
 *
 * 槽位约定（D3D11 可读写资源的绑定照此实现）：
 *   - UAV u# 接图像槽 #。原始与结构化 UAV 是 R32_UINT 的缓冲图像，结构步长
 *     取自声明；有类型 UAV 的图像格式按指令的用法与声明里的返回类型选，规则
 *     见 ShaderTGSI_uav.h。
 *   - 只读的原始与结构化 SRV t# 是 R32_UINT 的缓冲采样视图，用纹理取数读。
 *     理由：panfrost 的 VS、GS 没有图像槽和着色器缓冲槽
 *     （panfrost/pan_screen.c:）。
 *   - D3D 的槽位号原样用作 TGSI 的槽位号：u# 用 TGSI_FILE_IMAGE 的 #，t# 用
 *     TGSI_FILE_SAMPLER_VIEW 的 #。因此 D3D 的 t0 与 u0 在 TGSI 里是两个不同的
 *     文件里的 0 号槽，互不覆盖。
 *   - 追加与消耗计数器接着色器缓冲槽，一个 32 位计数。槽号不取 u#：着色器缓冲
 *     槽只有 32 个，u# 有 64 个，翻译按程序次序给每个用到追加或消耗的 u#
 *     分一个紧排的槽 0、1、2……，超过 32 个时建着色器失败。映射表（64 项，
 *     未用为 UAV_COUNTER_SLOT_NONE）随翻译结果交给着色器对象，绑定侧按它重绑。
 *
 * 声明状态是 struct uav_xlate，挂在 Shader_xlate.uav 上。Shader_tgsi_uav_begin
 * 在 ShaderTGSI.c 建好 ureg 之后分配，每次翻译都从空状态开始；翻译结束时
 * Shader_tgsi_uav_counter_map_get 把计数器映射表交给翻译返回的元数据，状态由
 * ShaderTGSI.c 释放。
 * 文档：D11-SM5-UATOM
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ShaderTGSI_priv.h"
#include "ShaderTGSI_uav.h"

#include "util/macros.h"

/* 图像槽的上限与 PIPE_MAX_SHADER_IMAGES 一致（p_state.h 中该常量为 64）。11_0 的
 * UAV 只有 8 个，11_1 是 64 个，正好用满。 */
#define UAV_MAX_IMAGES PIPE_MAX_SHADER_IMAGES

/* 缓冲采样视图按 D3D 的 t# 编号；与 SHADER_MAX_RESOURCES 相同。 */
#define UAV_MAX_RESOURCES SHADER_MAX_RESOURCES

struct uav_image {
   bool declared;
   bool typed;        /* dcl_uav_typed：各指令按用法与返回类型选格式 */
   bool raw;          /* dcl_uav_raw */
   bool structured;   /* dcl_uav_structured */
   unsigned target;   /* TGSI_TEXTURE_x */
   /* 声明的格式。原始与结构化恒为 R32_UINT；有类型为 PIPE_FORMAT_NONE：声明
    * 不知道视图的格式，读写与原子各自另取（ShaderTGSI_uav.h）。 */
   enum pipe_format format;
   unsigned ret_type; /* 有类型 UAV 的返回类型（D3D10_SB_RESOURCE_RETURN_TYPE） */
   unsigned stride;   /* 结构化 UAV 的步长（字节），其它为 0 */
   unsigned glc;      /* 声明里的 globallycoherent 标志，见 uav_qualifier */
   unsigned counter;  /* 声明里的计数标志；计数器只核声明是结构化的 */
   struct ureg_src reg;
};

struct uav_resource {
   bool declared;
   bool raw;
   bool structured;
   unsigned stride;
};

struct uav_xlate {
   struct ureg_program *ureg;
   unsigned shader_type;
   struct uav_image image[UAV_MAX_IMAGES];
   struct uav_resource resource[UAV_MAX_RESOURCES];
   /* 计数器映射表：counter_map[u#] 是计数器所在的着色器缓冲槽，未用为
    * UAV_COUNTER_SLOT_NONE；num_counters 是已分出的槽数。追加与消耗计数器
    * 用着色器缓冲槽，个数受 PIPE_MAX_SHADER_BUFFERS 限制，因此按程序次序
    * 紧排，不取 u#（见文件头）。 */
   unsigned char counter_map[UAV_COUNTER_MAP_SIZE];
   unsigned num_counters;
};

static const char *
uav_stage_name(const struct Shader_xlate *sx)
{
   return Shader_tgsi_stage_name(sx->uav->shader_type);
}

/* 图像槽在顶点、几何、外壳、域、像素与计算六个阶段可用。D3D11.1 的功能等级
 * 要求各阶段的可读写资源：11.1 接口的输出合并侧绑定把同一批 u# 交给顶点、外壳、
 * 域、几何与像素五个阶段（Uav.cpp 的 UavBindOutputMerger），计算侧另有自己的入口
 *（CsSetUnorderedAccessViews）。panfrost 对这六个阶段都报图像与着色器缓冲槽；
 * 写内存的顶点、几何与域阶段在几何着色器模拟开着时经几何链运行
 *（pan_screen.c 的 panfrost_init_shader_caps、pan_sidefx.h）。
 *
 * 翻译只按阶段判断，不看设备的等级：11_0 设备上运行时不会建带可读写资源的外壳、
 * 域、顶点或几何着色器，即使经测试开关建出来，绑定侧在 11_0 也不往这些阶段绑
 * 图像，读写不落到任何资源上。 */
static bool
uav_stage_has_images(const struct Shader_xlate *sx, const char *what, unsigned opcode)
{
   struct uav_xlate *uav = sx->uav;
   if (uav->shader_type == D3D10_SB_PIXEL_SHADER ||
       uav->shader_type == D3D10_SB_VERTEX_SHADER ||
       uav->shader_type == D3D10_SB_GEOMETRY_SHADER ||
       uav->shader_type == D3D11_SB_HULL_SHADER ||
       uav->shader_type == D3D11_SB_DOMAIN_SHADER ||
       uav->shader_type == D3D11_SB_COMPUTE_SHADER)
      return true;

   SHADER_FATAL_FMT("%s (%u) in a %s shader: the %s stage has no UAV image slots",
                    what, opcode, uav_stage_name(sx), uav_stage_name(sx));
   return false;
}

/* UAV 的维度到 TGSI 纹理目标。D3D11 的 UAV 只允许缓冲、1D、2D、3D 与两种数组；
 * 多重采样与立方体 UAV 在 D3D11 里不能建，看到就回错。 */
static unsigned
uav_texture_target(D3D10_SB_RESOURCE_DIMENSION dim, const char *what,
                   unsigned opcode, unsigned slot)
{
   switch (dim) {
   case D3D10_SB_RESOURCE_DIMENSION_BUFFER:
      return TGSI_TEXTURE_BUFFER;
   case D3D10_SB_RESOURCE_DIMENSION_TEXTURE1D:
      return TGSI_TEXTURE_1D;
   case D3D10_SB_RESOURCE_DIMENSION_TEXTURE1DARRAY:
      return TGSI_TEXTURE_1D_ARRAY;
   case D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D:
      return TGSI_TEXTURE_2D;
   case D3D10_SB_RESOURCE_DIMENSION_TEXTURE2DARRAY:
      return TGSI_TEXTURE_2D_ARRAY;
   case D3D10_SB_RESOURCE_DIMENSION_TEXTURE3D:
      return TGSI_TEXTURE_3D;
   default:
      SHADER_FATAL_FMT("%s (%u) on u%u: resource dimension %u is not a UAV "
                       "dimension", what, opcode, slot, (unsigned)dim);
      return TGSI_TEXTURE_UNKNOWN;
   }
}

static const char *
uav_ret_type_name(unsigned type)
{
   switch (type) {
   case D3D10_SB_RETURN_TYPE_UNORM: return "UNORM";
   case D3D10_SB_RETURN_TYPE_SNORM: return "SNORM";
   case D3D10_SB_RETURN_TYPE_SINT: return "SINT";
   case D3D10_SB_RETURN_TYPE_UINT: return "UINT";
   case D3D10_SB_RETURN_TYPE_FLOAT: return "FLOAT";
   case D3D10_SB_RETURN_TYPE_MIXED: return "MIXED";
   case D3D11_SB_RETURN_TYPE_DOUBLE: return "DOUBLE";
   case D3D11_SB_RETURN_TYPE_CONTINUED: return "CONTINUED";
   case D3D11_SB_RETURN_TYPE_UNUSED: return "UNUSED";
   default: return "unknown";
   }
}

/* 有类型 UAV 在某种用法下的图像格式，规则写在 ShaderTGSI_uav.h。返回类型不能
 * 用于这种用法时回错，写出指令、槽位与返回类型。
 *
 * 不照搬 ref/virtio-win-mesa 的 trans_image_format（ShaderTGSI.c）：
 * 它按返回类型只给一个格式，FLOAT 是单通道的 R32_FLOAT，panfrost 会按它把
 * float4 的写入截成一个分量，softpipe 会按它写。有类型读同理：附加格式之后
 * 视图可以是同族的任意一个格式（FLOAT 读配浮点视图，UNORM / SNORM 读配归一化
 * 视图），浮点与归一化格式的读带 NONE，由图像描述符按视图转换；整数两种带四
 * 个分量的纯整数格式，因为图像指令的数据类型按格式取，而分量数要让同槽先读
 * 后写的写入保留四个分量（见 ShaderTGSI_uav.h）。 */
static bool
uav_image_format(enum uav_typed_use use, unsigned ret_type, const char *what,
                 unsigned opcode, unsigned slot, enum pipe_format *format)
{
   if (uav_typed_format(use, ret_type, format))
      return true;

   if (!uav_typed_ret_type_valid(ret_type))
      SHADER_FATAL_FMT("typed UAV u%u: return type %s (%u) is not supported as an "
                       "image format", slot, uav_ret_type_name(ret_type), ret_type);
   else
      SHADER_FATAL_FMT("%s (%u) on u%u: a %s (%u) typed UAV is not R32_UINT or "
                       "R32_SINT; typed atomics need return type UINT or SINT",
                       what, opcode, slot, uav_ret_type_name(ret_type), ret_type);
   return false;
}

bool
Shader_tgsi_uav_begin(struct Shader_xlate *sx, unsigned shader_type)
{
   struct uav_xlate *uav;

   /* ShaderTGSI_uav.h 不含 WDK 头，按原值写返回类型。 */
   STATIC_ASSERT((unsigned)UAV_RET_UNORM == (unsigned)D3D10_SB_RETURN_TYPE_UNORM);
   STATIC_ASSERT((unsigned)UAV_RET_SNORM == (unsigned)D3D10_SB_RETURN_TYPE_SNORM);
   STATIC_ASSERT((unsigned)UAV_RET_SINT == (unsigned)D3D10_SB_RETURN_TYPE_SINT);
   STATIC_ASSERT((unsigned)UAV_RET_UINT == (unsigned)D3D10_SB_RETURN_TYPE_UINT);
   STATIC_ASSERT((unsigned)UAV_RET_FLOAT == (unsigned)D3D10_SB_RETURN_TYPE_FLOAT);
   /* 映射表按 D3D11 的 u# 个数定长；计数器的槽号是着色器缓冲槽，两者不能
    * 混用。未用标记必须大于任何合法槽号。 */
   STATIC_ASSERT(UAV_COUNTER_MAP_SIZE == PIPE_MAX_SHADER_IMAGES);
   STATIC_ASSERT(UAV_MAX_COUNTER_SLOTS == PIPE_MAX_SHADER_BUFFERS);
   STATIC_ASSERT(UAV_COUNTER_SLOT_NONE >= UAV_MAX_COUNTER_SLOTS);

   uav = CALLOC_STRUCT(uav_xlate);
   sx->uav = uav;
   if (!uav) {
      SHADER_FATAL_FMT("out of memory for the UAV translation state (%u bytes)",
                       (unsigned)sizeof(struct uav_xlate));
      return false;
   }
   uav->ureg = sx->ureg;
   uav->shader_type = shader_type;
   memset(uav->counter_map, UAV_COUNTER_SLOT_NONE, sizeof uav->counter_map);
   return true;
}

void
Shader_tgsi_uav_counter_map_get(const struct Shader_xlate *sx,
                                unsigned char out[UAV_COUNTER_MAP_SIZE])
{
   if (sx->uav)
      memcpy(out, sx->uav->counter_map, sizeof sx->uav->counter_map);
   else
      memset(out, UAV_COUNTER_SLOT_NONE, UAV_COUNTER_MAP_SIZE);
}

/* 操作数是一维立即数下标时返回 true 并写出槽位号。源与目的操作数的 base
 * 结构相同，调用方传 &operand->base。 */
static bool
uav_immediate_index(const struct Shader_operand *operand, const char *what,
                    unsigned opcode, unsigned *slot)
{
   if (operand->index_dim != 1 ||
       operand->index[0].index_rep != D3D10_SB_OPERAND_INDEX_IMMEDIATE32) {
      SHADER_FATAL_FMT("%s (%u): operand index must be an immediate 32-bit slot "
                       "number", what, opcode);
      return false;
   }

   *slot = operand->index[0].imm;
   return true;
}

/* 结构化声明的步长校验。D3D 要求步长非 0 且是 4 的倍数：读写的单位是 32 位字，
 * 步长不是 4 的倍数时字节地址换不成字下标。 */
static bool
uav_check_stride(unsigned stride, unsigned slot, const char *what,
                 unsigned opcode)
{
   if (!stride || (stride & 3)) {
      SHADER_FATAL_FMT("%s (%u) on slot %u: structure stride %u must be a nonzero "
                       "multiple of 4", what, opcode, slot, stride);
      return false;
   }

   return true;
}

/* dcl_resource_raw t# / dcl_resource_structured t#, stride。两者都声明成
 * R32_UINT 的缓冲采样视图：只读的原始与结构化 SRV 在 VS、GS 上没有图像槽，
 * 只能用纹理取数（panfrost/pan_screen.c:）。 */
void
Shader_tgsi_uav_dcl_resource(struct Shader_xlate *sx,
                             const struct Shader_opcode *opcode, bool structured)
{
   struct uav_xlate *uav = sx->uav;
   const char *name = structured ? "DCL_RESOURCE_STRUCTURED"
                                 : "DCL_RESOURCE_RAW";
   unsigned opcode_num = (unsigned)opcode->type;
   unsigned slot;
   unsigned stride = structured ? opcode->dcl_structured_stride : 0;
   struct ureg_program *ureg = sx->ureg;

   if (opcode->dst[0].base.index_dim != 1 ||
       opcode->dst[0].base.index[0].index_rep !=
          D3D10_SB_OPERAND_INDEX_IMMEDIATE32) {
      SHADER_FATAL_FMT("%s (%u): register index must be an immediate 32-bit slot "
                       "number", name, opcode_num);
      return;
   }

   slot = opcode->dst[0].base.index[0].imm;
   if (slot >= UAV_MAX_RESOURCES) {
      SHADER_FATAL_FMT("%s (%u): t%u is beyond the %u resource slots", name,
                       opcode_num, slot, UAV_MAX_RESOURCES);
      return;
   }

   if (structured && !uav_check_stride(stride, slot, name, opcode_num))
      return;

   if (uav->resource[slot].declared) {
      SHADER_FATAL_FMT("%s (%u): t%u is declared more than once", name, opcode_num,
                       slot);
      return;
   }

   uav->resource[slot].declared = true;
   uav->resource[slot].raw = !structured;
   uav->resource[slot].structured = structured;
   uav->resource[slot].stride = stride;

   /* 取数路径与 bufinfo 都读 sx->resources / sx->sv，照 DCL_RESOURCE 的做法
    * 写同一份状态，别的 SM4 代码不用知道这是 SM5 的声明。 */
   sx->resources[slot].target = TGSI_TEXTURE_BUFFER;
   sx->sv[slot] = ureg_DECL_sampler_view(ureg, slot, TGSI_TEXTURE_BUFFER,
                                         TGSI_RETURN_TYPE_UINT,
                                         TGSI_RETURN_TYPE_UINT,
                                         TGSI_RETURN_TYPE_UINT,
                                         TGSI_RETURN_TYPE_UINT);
}

/* dcl_uav_typed u# (...)、dcl_uav_raw u#、dcl_uav_structured u#, stride。
 * globallycoherent 标志决定访问的限定符（uav_qualifier）。 */
void
Shader_tgsi_uav_dcl_uav(struct Shader_xlate *sx,
                        const struct Shader_opcode *opcode, bool typed,
                        bool structured)
{
   struct uav_xlate *uav = sx->uav;
   const char *name = typed ? "DCL_UNORDERED_ACCESS_VIEW_TYPED" :
                      structured ? "DCL_UAV_STRUCTURED" : "DCL_UAV_RAW";
   unsigned opcode_num = (unsigned)opcode->type;
   unsigned slot;
   unsigned target = TGSI_TEXTURE_BUFFER;
   enum pipe_format format = PIPE_FORMAT_R32_UINT;
   unsigned ret_type = 0;
   unsigned stride = 0;

   if (!uav_stage_has_images(sx, name, opcode_num))
      return;

   if (opcode->dst[0].base.index_dim != 1 ||
       opcode->dst[0].base.index[0].index_rep !=
          D3D10_SB_OPERAND_INDEX_IMMEDIATE32) {
      SHADER_FATAL_FMT("%s (%u): register index must be an immediate 32-bit slot "
                       "number", name, opcode_num);
      return;
   }

   slot = opcode->dst[0].base.index[0].imm;
   if (slot >= UAV_MAX_IMAGES) {
      SHADER_FATAL_FMT("%s (%u): u%u is beyond the %u image slots", name,
                       opcode_num, slot, UAV_MAX_IMAGES);
      return;
   }

   if (uav->image[slot].declared) {
      SHADER_FATAL_FMT("%s (%u): u%u is declared more than once", name, opcode_num,
                       slot);
      return;
   }

   if (typed) {
      /* D3D 的有类型 UAV 只允许四个分量同一返回类型；fxc 总是写四个相同的值。
       * 不一致的声明是坏输入，回错写分量与两个取值。 */
      for (unsigned component = 1; component < 4; component++) {
         if (opcode->dcl_resource_ret_type[component] !=
             opcode->dcl_resource_ret_type[0]) {
            SHADER_FATAL_FMT("typed UAV u%u: return type %u in component %u differs "
                             "from component 0 (%u)", slot,
                             (unsigned)opcode->dcl_resource_ret_type[component],
                             component,
                             (unsigned)opcode->dcl_resource_ret_type[0]);
            return;
         }
      }

      target = uav_texture_target(opcode->specific.dcl_resource_dimension,
                                  name, opcode_num, slot);
      if (target == TGSI_TEXTURE_UNKNOWN)
         return;
      /* 声明只核返回类型能不能用，格式与写入相同（PIPE_FORMAT_NONE）。读与
       * 原子在各自的指令里另取格式。 */
      ret_type = opcode->dcl_resource_ret_type[0];
      if (!uav_image_format(UAV_TYPED_STORE, ret_type, name, opcode_num, slot,
                            &format))
         return;
   } else if (structured) {
      stride = opcode->dcl_structured_stride;
      if (!uav_check_stride(stride, slot, name, opcode_num))
         return;
   }

   uav->image[slot].declared = true;
   uav->image[slot].typed = typed;
   uav->image[slot].raw = !typed && !structured;
   uav->image[slot].structured = structured;
   uav->image[slot].target = target;
   uav->image[slot].format = format;
   uav->image[slot].ret_type = ret_type;
   uav->image[slot].stride = stride;
   uav->image[slot].glc = opcode->dcl_uav_glc;
   uav->image[slot].counter = opcode->dcl_uav_counter;
   uav->image[slot].reg = ureg_DECL_image(sx->ureg, slot, target, format,
                                         true, false);
}

/* u# 访问的 TGSI 限定符。D3D 规定没有声明 globallycoherent 的 UAV，写入只保证
 * 在本线程组内可见；声明了的跨线程组可见；图形阶段的 UAV 一律按 globally
 * coherent 处理 [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm
 * 22.17.7 节 sync 的 _uglobal 说明]。这两种访问都带 TGSI_MEMORY_COHERENT，
 * tgsi_to_nir 落成 ACCESS_COHERENT。dxbc-spirv 同样把 globallycoherent 落成
 * 一致性标志 [参考: ext-src/dxbc-spirv/dxbc/dxbc_resources.cpp:]。 */
static unsigned
uav_qualifier(const struct Shader_xlate *sx, unsigned slot)
{
   const struct uav_xlate *uav = sx->uav;

   if (uav->image[slot].glc || uav->shader_type != D3D11_SB_COMPUTE_SHADER)
      return TGSI_MEMORY_COHERENT;
   return 0;
}

/* -------------------------------------------------------------------------
 * 原始与结构化访问：g#、u#、t# 共用一份
 *
 * 三种存储的地址算法相同（功能规范 ld_raw、ld_structured、store_raw、
 * store_structured 各节）：
 *   原始：     字节地址 = 字节偏移；
 *   结构化：   字节地址 = 元素下标 × 步长 + 元素内字节偏移。
 * 访问按 32 位字逐分量进行：读的第 i 个目的分量取第 swizzle[i] 个字，写的
 * 第 i 个写掩码分量写第 i 个字。三种存储只在寻址单位与指令上不同：
 *   g#：TGSI 共享内存按字节寻址，地址加上本声明在共享内存里的起点；
 *   u#：R32_UINT 缓冲图像按 32 位字寻址（字节地址右移 2 位），访问带
 *       uav_qualifier 给的限定符；
 *   t#：R32_UINT 缓冲采样视图按 32 位字寻址，只读，用 SAMPLE_I 取数。
 * ------------------------------------------------------------------------- */

enum mem_class {
   MEM_TGSM,
   MEM_UAV,
   MEM_SRV,
};

struct mem_target {
   enum mem_class cls;
   unsigned slot;           /* g#、u#、t# 的槽号，回错原因用 */
   struct ureg_src reg;     /* TGSI 共享内存、图像或采样视图 */
   unsigned stride;         /* 结构步长（字节），原始为 0 */
   unsigned target;         /* TGSI_TEXTURE_x */
   enum pipe_format format;
   unsigned qualifier;      /* TGSI_MEMORY_x */
   unsigned tgsm_base;      /* g#：本声明在共享内存里的起点（字节） */
   unsigned tgsm_last_dword; /* g#：最后一个 32 位字的字节地址（总长 - 4） */
};

static const char *
mem_class_name(enum mem_class cls)
{
   return cls == MEM_TGSM ? "g#" : cls == MEM_UAV ? "UAV" : "SRV";
}

static char
mem_class_letter(enum mem_class cls)
{
   return cls == MEM_TGSM ? 'g' : cls == MEM_UAV ? 'u' : 't';
}

/* 按访存操作数取存储参数并核对声明。structured 是指令要求的形状：0 原始、
 * 1 结构化、-1 取声明的形状（原子不分原始与结构化两条指令）。write 为真时
 * 拒绝只读的 t#；atomic 为真时只收 g# 与 u#。有类型 UAV 不走这里。返回 false
 * 表示已写原因。 */
static bool
mem_resolve(struct Shader_xlate *sx, const struct Shader_operand *operand,
            int structured, bool write, bool atomic, const char *name,
            unsigned opcode, struct mem_target *t)
{
   struct uav_xlate *uav = sx->uav;
   bool decl_structured;
   unsigned slot = 0;

   memset(t, 0, sizeof *t);
   t->target = TGSI_TEXTURE_BUFFER;
   t->format = PIPE_FORMAT_R32_UINT;

   switch ((unsigned)operand->type) {
   case D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY:
      if (!Shader_tgsi_cs_tgsm_target(sx, operand, name, opcode, &t->reg,
                                      &t->tgsm_base, &t->stride))
         return false;
      t->cls = MEM_TGSM;
      t->tgsm_last_dword = Shader_tgsi_cs_shared_bytes(sx) >= 4 ?
                           Shader_tgsi_cs_shared_bytes(sx) - 4 : 0;
      slot = operand->index[0].imm;
      decl_structured = t->stride != 0;
      break;

   case D3D10_SB_OPERAND_TYPE_RESOURCE:
      if (atomic) {
         SHADER_FATAL_FMT("%s (%u): operand type %u is not a UAV or group shared "
                          "memory", name, opcode, (unsigned)operand->type);
         return false;
      }
      if (!uav_immediate_index(operand, name, opcode, &slot))
         return false;
      if (write) {
         SHADER_FATAL_FMT("%s (%u): the destination t%u is read-only; SRVs cannot "
                          "be written, store needs a UAV (u#)", name, opcode, slot);
         return false;
      }
      if (slot >= UAV_MAX_RESOURCES) {
         SHADER_FATAL_FMT("%s (%u): t%u is beyond the %u resource slots", name,
                          opcode, slot, UAV_MAX_RESOURCES);
         return false;
      }
      if (!uav->resource[slot].declared) {
         SHADER_FATAL_FMT("%s (%u): t%u is not declared as a raw or structured "
                          "buffer", name, opcode, slot);
         return false;
      }
      t->cls = MEM_SRV;
      t->reg = sx->sv[slot];
      t->stride = uav->resource[slot].stride;
      decl_structured = uav->resource[slot].structured;
      break;

   case D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW:
      if (!uav_stage_has_images(sx, name, opcode))
         return false;
      if (!uav_immediate_index(operand, name, opcode, &slot))
         return false;
      if (slot >= UAV_MAX_IMAGES) {
         SHADER_FATAL_FMT("%s (%u): u%u is beyond the %u image slots", name, opcode,
                          slot, UAV_MAX_IMAGES);
         return false;
      }
      if (!uav->image[slot].declared) {
         SHADER_FATAL_FMT("%s (%u): u%u is not declared", name, opcode, slot);
         return false;
      }
      if (uav->image[slot].typed) {
         SHADER_FATAL_FMT("%s (%u) on u%u: the UAV is not a raw or structured "
                          "buffer", name, opcode, slot);
         return false;
      }
      t->cls = MEM_UAV;
      t->reg = uav->image[slot].reg;
      t->stride = uav->image[slot].stride;
      t->target = uav->image[slot].target;
      t->format = uav->image[slot].format;
      t->qualifier = uav_qualifier(sx, slot);
      decl_structured = uav->image[slot].structured;
      break;

   default:
      SHADER_FATAL_FMT("%s (%u): operand type %u is not group shared memory, a "
                       "resource or a UAV", name, opcode, (unsigned)operand->type);
      return false;
   }

   t->slot = slot;
   if (structured >= 0 && decl_structured != (structured != 0)) {
      SHADER_FATAL_FMT("%s (%u) on %c%u: %s was declared as %s, this instruction "
                       "needs %s", name, opcode, mem_class_letter(t->cls), slot,
                       mem_class_name(t->cls),
                       decl_structured ? "structured" : "raw",
                       structured ? "structured" : "raw");
      return false;
   }
   return true;
}

/* 立即数源操作数第 comp 个选中分量的值。不是立即数时返回 false。 */
static bool
mem_src_immediate(const struct Shader_src_operand *operand, unsigned comp,
                  uint32_t *value)
{
   unsigned c;

   if (operand->base.type != D3D10_SB_OPERAND_TYPE_IMMEDIATE32)
      return false;
   c = operand->swizzle[comp];
   if (c > 3)
      return false;
   *value = operand->imm[c].u32;
   return true;
}

/* 访问的基址：先按上面的公式求字节地址，再换成本存储的寻址单位（g# 加声明
 * 起点，u#、t# 右移 2 位换成 32 位字下标）。index 取 index_op 的第 index_comp
 * 个分量，元素内字节偏移取 offset_op 的第 offset_comp 个分量（只在结构化时
 * 使用）。两者都是立即数时在翻译时算出，记在 addr->is_const 与 value；否则
 * 写进 addr->reg.x。 */
struct mem_address {
   bool is_const;
   uint32_t value;
   struct ureg_dst reg;
};

static void
mem_base_address(struct Shader_xlate *sx, const struct mem_target *t,
                 struct mem_address *addr,
                 const struct Shader_src_operand *index_op, unsigned index_comp,
                 const struct Shader_src_operand *offset_op,
                 unsigned offset_comp)
{
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst addr_x = ureg_writemask(addr->reg, TGSI_WRITEMASK_X);
   struct ureg_src addr_src = ureg_scalar(ureg_src(addr->reg), TGSI_SWIZZLE_X);
   uint32_t index, offset = 0;

   if (mem_src_immediate(index_op, index_comp, &index) &&
       (!t->stride || mem_src_immediate(offset_op, offset_comp, &offset))) {
      uint32_t bytes = t->stride ? index * t->stride + offset : index;

      addr->is_const = true;
      addr->value = t->cls == MEM_TGSM ? bytes + t->tgsm_base : bytes >> 2;
      return;
   }

   addr->is_const = false;
   if (t->stride) {
      ureg_UMUL(ureg, addr_x,
                ureg_scalar(Shader_tgsi_translate_src(sx, index_op, OF_UINT),
                            index_comp),
                ureg_imm1u(ureg, t->stride));
      ureg_UADD(ureg, addr_x, addr_src,
                ureg_scalar(Shader_tgsi_translate_src(sx, offset_op, OF_UINT),
                            offset_comp));
   } else {
      ureg_MOV(ureg, addr_x,
               ureg_scalar(Shader_tgsi_translate_src(sx, index_op, OF_UINT),
                           index_comp));
   }

   if (t->cls == MEM_TGSM) {
      if (t->tgsm_base)
         ureg_UADD(ureg, addr_x, addr_src, ureg_imm1u(ureg, t->tgsm_base));
   } else {
      ureg_USHR(ureg, addr_x, addr_src, ureg_imm1u(ureg, 2));
   }
}

/* 第 dword 个 32 位字的地址（标量源），需要计算时写进 scratch.x。
 *
 * g# 的地址限在声明总长之内：功能规范规定 g# 越界只使本线程组的全部共享
 * 内存内容变成未定义，不会写到别的线程组 [参考: ext-src/d3d11-functional-
 * spec/D3D11_3_FunctionalSpec.htm:，22.17.8 atomic_and 一节，
 * 其它访存指令同一写法]。组内共享内存按声明总长申请（Compute.cpp），所以
 * 字节地址夹到最后一个 32 位字（总长 - 4），越界的访问落在本组的共享内存里。 */
static struct ureg_src
mem_dword_address(struct Shader_xlate *sx, const struct mem_target *t,
                  const struct mem_address *addr, unsigned dword,
                  struct ureg_dst scratch)
{
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst scratch_x = ureg_writemask(scratch, TGSI_WRITEMASK_X);
   unsigned step = t->cls == MEM_TGSM ? 4 * dword : dword;
   struct ureg_src base;

   if (addr->is_const) {
      uint32_t value = addr->value + step;

      if (t->cls == MEM_TGSM)
         value = MIN2(value, t->tgsm_last_dword);
      return ureg_imm1u(ureg, value);
   }

   base = ureg_scalar(ureg_src(addr->reg), TGSI_SWIZZLE_X);
   if (t->cls != MEM_TGSM && !step)
      return base;

   if (step) {
      ureg_UADD(ureg, scratch_x, base, ureg_imm1u(ureg, step));
      base = ureg_scalar(ureg_src(scratch), TGSI_SWIZZLE_X);
   }
   if (t->cls == MEM_TGSM)
      ureg_UMIN(ureg, scratch_x, base, ureg_imm1u(ureg, t->tgsm_last_dword));
   return ureg_scalar(ureg_src(scratch), TGSI_SWIZZLE_X);
}

/* 读一个 32 位字到 fetch.x。 */
static void
mem_load_dword(struct Shader_xlate *sx, const struct mem_target *t,
               struct ureg_dst fetch, struct ureg_src address)
{
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst fetch_x = ureg_writemask(fetch, TGSI_WRITEMASK_X);
   struct ureg_src src[2];

   if (t->cls == MEM_SRV) {
      src[0] = address;
      src[1] = t->reg;
      ureg_tex_insn(ureg, TGSI_OPCODE_SAMPLE_I, &fetch_x, 1,
                    TGSI_TEXTURE_UNKNOWN, NULL, 0, src, 2);
      return;
   }

   src[0] = t->reg;
   src[1] = address;
   ureg_memory_insn(ureg, TGSI_OPCODE_LOAD, &fetch_x, 1, src, 2, t->qualifier,
                    t->target, t->format);
}

/* ld_raw dst, byteOffset, mem / ld_structured dst, index, byteOffset, mem。
 * 先读进临时寄存器再写目的，目的与地址源是同一寄存器时地址不被覆盖。 */
void
Shader_tgsi_mem_ld(struct Shader_xlate *sx, const struct Shader_opcode *opcode,
                   bool structured)
{
   const char *name = Shader_tgsi_sm5_opcode_name(opcode->type);
   unsigned opcode_num = (unsigned)opcode->type;
   const struct Shader_src_operand *mem = &opcode->src[structured ? 2 : 1];
   struct ureg_program *ureg = sx->ureg;
   struct mem_target t;
   struct mem_address addr;
   struct ureg_dst dst, scratch, fetch;
   unsigned writemask;

   if (!mem_resolve(sx, &mem->base, structured, false, false, name, opcode_num,
                    &t))
      return;

   /* 目的是 null：读没有副作用，不发指令。 */
   if (opcode->dst[0].base.type == D3D10_SB_OPERAND_TYPE_NULL)
      return;

   dst = Shader_tgsi_translate_dst(sx, &opcode->dst[0], opcode->saturate);
   if (ureg_dst_is_undef(dst))
      return;
   writemask = opcode->dst[0].mask >> D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT;

   addr.reg = ureg_DECL_temporary(ureg);
   mem_base_address(sx, &t, &addr, &opcode->src[0], TGSI_SWIZZLE_X,
                    &opcode->src[1], TGSI_SWIZZLE_X);

   scratch = ureg_DECL_temporary(ureg);
   fetch = ureg_DECL_temporary(ureg);
   for (unsigned chan = 0; chan < 4; chan++) {
      if (!(writemask & (1u << chan)))
         continue;

      mem_load_dword(sx, &t, fetch,
                     mem_dword_address(sx, &t, &addr, mem->swizzle[chan],
                                       scratch));
      ureg_MOV(ureg, ureg_writemask(dst, TGSI_WRITEMASK_X << chan),
               ureg_scalar(ureg_src(fetch), TGSI_SWIZZLE_X));
   }

   ureg_release_temporary(ureg, fetch);
   ureg_release_temporary(ureg, scratch);
   ureg_release_temporary(ureg, addr.reg);
}

/* ld_uav_typed dst, coord, u#：按图像的维度与读的格式取一个元素。移植自
 * ref/virtio-win-mesa 的 ShaderTGSI.c。先读进临时寄存器再 MOV
 * 到目的，目的的写掩码与饱和修饰都不影响取数。 */
void
Shader_tgsi_uav_ld_typed(struct Shader_xlate *sx,
                         const struct Shader_opcode *opcode)
{
   struct uav_xlate *uav = sx->uav;
   const char *name = "LD_UAV_TYPED";
   unsigned opcode_num = (unsigned)opcode->type;
   const struct Shader_src_operand *mem = &opcode->src[1];
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst dst, load;
   struct ureg_src src[2];
   enum pipe_format format;
   unsigned slot;

   if (mem->base.type != D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW) {
      SHADER_FATAL_FMT("%s (%u): operand type %u is not a UAV", name, opcode_num,
                       (unsigned)mem->base.type);
      return;
   }

   if (!uav_stage_has_images(sx, name, opcode_num))
      return;

   if (!uav_immediate_index(&mem->base, name, opcode_num, &slot))
      return;

   if (slot >= UAV_MAX_IMAGES) {
      SHADER_FATAL_FMT("%s (%u): u%u is beyond the %u image slots", name, opcode_num,
                       slot, UAV_MAX_IMAGES);
      return;
   }

   if (!uav->image[slot].declared) {
      SHADER_FATAL_FMT("%s (%u): u%u is not declared", name, opcode_num, slot);
      return;
   }

   if (!uav->image[slot].typed) {
      SHADER_FATAL_FMT("%s (%u) on u%u: the UAV is not a typed image", name,
                       opcode_num, slot);
      return;
   }

   if (!uav_image_format(UAV_TYPED_LOAD, uav->image[slot].ret_type, name,
                         opcode_num, slot, &format))
      return;

   /* 目的是 null：读没有副作用，不发指令。 */
   if (opcode->dst[0].base.type == D3D10_SB_OPERAND_TYPE_NULL)
      return;

   dst = Shader_tgsi_translate_dst(sx, &opcode->dst[0], opcode->saturate);
   if (ureg_dst_is_undef(dst))
      return;

   load = ureg_DECL_temporary(ureg);
   src[0] = uav->image[slot].reg;
   src[1] = Shader_tgsi_translate_src(sx, &opcode->src[0], OF_UINT);
   ureg_memory_insn(ureg, TGSI_OPCODE_LOAD, &load, 1, src, 2,
                    uav_qualifier(sx, slot), uav->image[slot].target, format);
   /* u# 操作数带的分量选择决定读出的四元组怎样排到目的的各分量（D3D11 功能
    * 规范 22.4.8 ld_uav_typed：与 ld 的 srcResource 同一规则）。fxc 把单分量
    * 的读结果放进 r#.y 时写的是 u0.xxxx，不按它排就把 .y 填成 0。 */
   ureg_MOV(ureg, dst,
            ureg_swizzle(ureg_src(load), mem->swizzle[0], mem->swizzle[1],
                         mem->swizzle[2], mem->swizzle[3]));
   ureg_release_temporary(ureg, load);
}

/* 写掩码必须是 .x、.xy、.xyz、.xyzw 之一。D3D 的 store_raw 与 store_structured
 * 只允许无空隙的写掩码：n 个分量按 32 位字连续写，不允许 .y 或 .xz，g# 与 u#
 * 相同。letter 是存储类别的字母（g、u）。
 * [网页: https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/store-raw--sm5---asm-
 *  与 store-structured--sm5---asm- 的 Remarks] */
static bool
uav_check_store_mask(unsigned mask, const char *name, unsigned opcode,
                     char letter, unsigned slot)
{
   if (mask != 0x1 && mask != 0x3 && mask != 0x7 && mask != 0xf) {
      SHADER_FATAL_FMT("%s (%u) on %c%u: write mask 0x%x must be .x, .xy, .xyz or "
                       ".xyzw (no gaps)", name, opcode, letter, slot, mask);
      return false;
   }

   return true;
}

/* store_uav_typed u#, coord, value：一条 STORE 写整个元素。D3D 规定目的
 * 写掩码恒为 .xyzw，四个分量都必须写；按绑定视图的格式转换，不做字节级
 * 拆分。指令带 PIPE_FORMAT_NONE（ShaderTGSI_uav.h），编译器不按声明截分量。
 * 移植自 ref/virtio-win-mesa 的 ShaderTGSI.c。 */
void
Shader_tgsi_uav_store_typed(struct Shader_xlate *sx,
                            const struct Shader_opcode *opcode)
{
   struct uav_xlate *uav = sx->uav;
   const char *name = "STORE_UAV_TYPED";
   unsigned opcode_num = (unsigned)opcode->type;
   const struct Shader_dst_operand *mem = &opcode->dst[0];
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst dst;
   struct ureg_src src[2];
   enum pipe_format format;
   unsigned slot;

   if (mem->base.type == D3D10_SB_OPERAND_TYPE_RESOURCE) {
      unsigned index = mem->base.index_dim == 1 ? mem->base.index[0].imm : 0;

      SHADER_FATAL_FMT("%s (%u): the destination t%u is read-only; SRVs cannot be "
                       "written, store needs a UAV (u#)", name, opcode_num, index);
      return;
   }

   if (mem->base.type != D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW) {
      SHADER_FATAL_FMT("%s (%u): operand type %u is not a UAV", name, opcode_num,
                       (unsigned)mem->base.type);
      return;
   }

   if (!uav_stage_has_images(sx, name, opcode_num))
      return;

   if (!uav_immediate_index(&mem->base, name, opcode_num, &slot))
      return;

   if (slot >= UAV_MAX_IMAGES) {
      SHADER_FATAL_FMT("%s (%u): u%u is beyond the %u image slots", name, opcode_num,
                       slot, UAV_MAX_IMAGES);
      return;
   }

   if (!uav->image[slot].declared) {
      SHADER_FATAL_FMT("%s (%u): u%u is not declared", name, opcode_num, slot);
      return;
   }

   if (!uav->image[slot].typed) {
      SHADER_FATAL_FMT("%s (%u) on u%u: the UAV is not a typed image", name,
                       opcode_num, slot);
      return;
   }

   /* D3D 的 store_uav_typed 目的恒有 .xyzw 写掩码；别的掩码是坏输入。 */
   if ((mem->mask >> D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT) != 0xf) {
      SHADER_FATAL_FMT("%s (%u) on u%u: write mask 0x%x must be .xyzw; all four "
                       "components are written", name, opcode_num, slot,
                       mem->mask >> D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT);
      return;
   }

   if (!uav_image_format(UAV_TYPED_STORE, uav->image[slot].ret_type, name,
                         opcode_num, slot, &format))
      return;

   dst = ureg_writemask(ureg_dst(uav->image[slot].reg), TGSI_WRITEMASK_XYZW);
   src[0] = Shader_tgsi_translate_src(sx, &opcode->src[0], OF_UINT);
   src[1] = Shader_tgsi_translate_src(sx, &opcode->src[1], OF_UINT);
   ureg_memory_insn(ureg, TGSI_OPCODE_STORE, &dst, 1, src, 2,
                    uav_qualifier(sx, slot), uav->image[slot].target, format);
}

/* D3D 的原子操作码到 TGSI 的映射，及值的数据类型；g#、u# 共用这一份。移植自
 * ref/virtio-win-mesa 的 ShaderTGSI.c。D3D 的 src[1] 是比较值、
 * src[2] 是写入值，TGSI 的 ATOMCAS 也是先收比较值再收写入值，所以次序不用换。
 * 不是原子（含追加与消耗，它们另走计数器）时返回 false。 */
static bool
uav_atomic_tgsi_op(D3D10_SB_OPCODE_TYPE type, unsigned *tgsi_opcode,
                   enum dx10_opcode_format *data_format, unsigned *num_src)
{
   *num_src = 3;
   *data_format = OF_UINT;

   switch (type) {
   case DX10_SM5_OPCODE_ATOMIC_AND:
   case DX10_SM5_OPCODE_IMM_ATOMIC_AND:
      *tgsi_opcode = TGSI_OPCODE_ATOMAND;
      break;
   case DX10_SM5_OPCODE_ATOMIC_OR:
   case DX10_SM5_OPCODE_IMM_ATOMIC_OR:
      *tgsi_opcode = TGSI_OPCODE_ATOMOR;
      break;
   case DX10_SM5_OPCODE_ATOMIC_XOR:
   case DX10_SM5_OPCODE_IMM_ATOMIC_XOR:
      *tgsi_opcode = TGSI_OPCODE_ATOMXOR;
      break;
   case DX10_SM5_OPCODE_IMM_ATOMIC_EXCH:
      *tgsi_opcode = TGSI_OPCODE_ATOMXCHG;
      break;
   case DX10_SM5_OPCODE_ATOMIC_CMP_STORE:
   case DX10_SM5_OPCODE_IMM_ATOMIC_CMP_EXCH:
      *tgsi_opcode = TGSI_OPCODE_ATOMCAS;
      *num_src = 4;
      break;
   case DX10_SM5_OPCODE_ATOMIC_IADD:
   case DX10_SM5_OPCODE_IMM_ATOMIC_IADD:
      *tgsi_opcode = TGSI_OPCODE_ATOMUADD;
      *data_format = OF_INT;
      break;
   case DX10_SM5_OPCODE_ATOMIC_IMAX:
   case DX10_SM5_OPCODE_IMM_ATOMIC_IMAX:
      *tgsi_opcode = TGSI_OPCODE_ATOMIMAX;
      *data_format = OF_INT;
      break;
   case DX10_SM5_OPCODE_ATOMIC_IMIN:
   case DX10_SM5_OPCODE_IMM_ATOMIC_IMIN:
      *tgsi_opcode = TGSI_OPCODE_ATOMIMIN;
      *data_format = OF_INT;
      break;
   case DX10_SM5_OPCODE_ATOMIC_UMAX:
   case DX10_SM5_OPCODE_IMM_ATOMIC_UMAX:
      *tgsi_opcode = TGSI_OPCODE_ATOMUMAX;
      break;
   case DX10_SM5_OPCODE_ATOMIC_UMIN:
   case DX10_SM5_OPCODE_IMM_ATOMIC_UMIN:
      *tgsi_opcode = TGSI_OPCODE_ATOMUMIN;
      break;
   default:
      *tgsi_opcode = TGSI_OPCODE_NOP;
      return false;
   }
   return true;
}

/* 追加与消耗计数器接着色器缓冲槽。D3D 的语义：
 *   imm_atomic_alloc   —— 计数器加 1，返回加之前的旧值（写入的位置）；
 *   imm_atomic_consume —— 计数器减 1，返回减之后的新值（取出的位置）。
 * 两者都是 ATOMUADD（旧值），consume 再用 UADD 减 1 得到新值。移植自
 * ref/virtio-win-mesa 的 ShaderTGSI.c，目标从计数图像换成
 * 本项目的着色器缓冲槽。buffer_slot 是紧排后的槽号，不是 u#。 */
static void
uav_counter_atomic(struct Shader_xlate *sx, const struct Shader_opcode *opcode,
                   unsigned buffer_slot, bool consume)
{
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst result, old;
   struct ureg_src src[3];
   /* 目的是 null 时不要返回值，计数器照样加减。 */
   bool discard = opcode->dst[0].base.type == D3D10_SB_OPERAND_TYPE_NULL;

   result = discard ? ureg_dst_undef()
                    : Shader_tgsi_translate_dst(sx, &opcode->dst[0],
                                                opcode->saturate);
   if (!discard && ureg_dst_is_undef(result))
      return;

   /* 一个 32 位计数在槽的偏移 0。原子标志写进声明，驱动据此知道这个缓冲
    * 要按原子访问。 */
   src[0] = ureg_DECL_buffer(ureg, buffer_slot, true);
   src[1] = ureg_imm1u(ureg, 0);
   src[2] = ureg_imm1u(ureg, consume ? ~0u : 1u);

   old = ureg_DECL_temporary(ureg);
   ureg_memory_insn(ureg, TGSI_OPCODE_ATOMUADD, &old, 1, src, 3, 0,
                    TGSI_TEXTURE_BUFFER, PIPE_FORMAT_R32_UINT);

   if (discard) {
      /* 旧值没人读。 */
   } else if (consume) {
      ureg_UADD(ureg, result, ureg_scalar(ureg_src(old), TGSI_SWIZZLE_X),
                ureg_imm1u(ureg, ~0u));
   } else {
      ureg_MOV(ureg, result, ureg_scalar(ureg_src(old), TGSI_SWIZZLE_X));
   }

   ureg_release_temporary(ureg, old);
}

/* 给一个用到追加或消耗的 u# 取计数器槽。同一个 u# 反复用同一个槽，新的 u#
 * 按程序次序取下一个空槽（0、1、2……）。一个着色器最多 UAV_MAX_COUNTER_SLOTS
 * 个：着色器缓冲槽只有这么多，超过时建着色器失败。返回 UAV_COUNTER_SLOT_NONE
 * 表示已回错。 */
static unsigned
uav_counter_slot(const struct Shader_xlate *sx, unsigned uav_slot,
                 const char *what, unsigned opcode)
{
   struct uav_xlate *uav = sx->uav;
   if (uav->counter_map[uav_slot] != UAV_COUNTER_SLOT_NONE)
      return uav->counter_map[uav_slot];

   if (uav->num_counters >= UAV_MAX_COUNTER_SLOTS) {
      SHADER_FATAL_FMT("%s (%u) on u%u: a %s shader uses more than %u append/consume "
                       "counters; the %s stage has %u shader buffer slots", what,
                       opcode, uav_slot, uav_stage_name(sx), UAV_MAX_COUNTER_SLOTS,
                       uav_stage_name(sx), UAV_MAX_COUNTER_SLOTS);
      return UAV_COUNTER_SLOT_NONE;
   }

   uav->counter_map[uav_slot] = (unsigned char)uav->num_counters;
   return uav->num_counters++;
}

/* store_raw mem, byteOffset, value / store_structured mem, index, byteOffset,
 * value。写掩码选中的 n 个分量依次写进 n 个连续的 32 位字，每个分量一条
 * STORE。g# 与 u# 共用；t# 是只读的 SRV，mem_resolve 回错。 */
void
Shader_tgsi_mem_store(struct Shader_xlate *sx,
                      const struct Shader_opcode *opcode, bool structured)
{
   const char *name = Shader_tgsi_sm5_opcode_name(opcode->type);
   unsigned opcode_num = (unsigned)opcode->type;
   const struct Shader_dst_operand *mem = &opcode->dst[0];
   struct ureg_program *ureg = sx->ureg;
   struct mem_target t;
   struct mem_address addr;
   struct ureg_dst scratch, store;
   struct ureg_src data;
   unsigned writemask;

   if (!mem_resolve(sx, &mem->base, structured, true, false, name, opcode_num,
                    &t))
      return;

   writemask = mem->mask >> D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT;
   if (!uav_check_store_mask(writemask, name, opcode_num,
                             mem_class_letter(t.cls), t.slot))
      return;

   addr.reg = ureg_DECL_temporary(ureg);
   mem_base_address(sx, &t, &addr, &opcode->src[0], TGSI_SWIZZLE_X,
                    &opcode->src[1], TGSI_SWIZZLE_X);
   data = Shader_tgsi_translate_src(sx, &opcode->src[structured ? 2 : 1],
                                    OF_UINT);

   /* 目的是共享内存或图像本身，写掩码 .x 表示一次写一个 32 位字。 */
   store = ureg_writemask(ureg_dst(t.reg), TGSI_WRITEMASK_X);
   scratch = ureg_DECL_temporary(ureg);
   for (unsigned chan = 0; chan < 4; chan++) {
      struct ureg_src src[2];

      if (!(writemask & (1u << chan)))
         continue;

      src[0] = mem_dword_address(sx, &t, &addr, chan, scratch);
      src[1] = ureg_scalar(data, chan);
      ureg_memory_insn(ureg, TGSI_OPCODE_STORE, &store, 1, src, 2, t.qualifier,
                       t.target, t.format);
   }

   ureg_release_temporary(ureg, scratch);
   ureg_release_temporary(ureg, addr.reg);
}

/* 有类型 UAV 上的原子：地址是元素坐标，格式按返回类型取 R32_UINT 或
 * R32_SINT（UNORM、SNORM 与 FLOAT 不能做原子）。 */
static void
uav_typed_atomic(struct Shader_xlate *sx, const struct Shader_opcode *opcode,
                 unsigned slot, unsigned tgsi_opcode,
                 enum dx10_opcode_format data_format, unsigned num_src,
                 struct ureg_dst result)
{
   struct uav_xlate *uav = sx->uav;
   const char *name = Shader_tgsi_sm5_opcode_name(opcode->type);
   struct ureg_program *ureg = sx->ureg;
   enum pipe_format format;
   struct ureg_src src[4];

   if (!uav_image_format(UAV_TYPED_ATOMIC, uav->image[slot].ret_type, name,
                         (unsigned)opcode->type, slot, &format))
      return;

   src[0] = uav->image[slot].reg;
   src[1] = Shader_tgsi_translate_src(sx, &opcode->src[0], OF_UINT);
   src[2] = ureg_scalar(Shader_tgsi_translate_src(sx, &opcode->src[1],
                                                  data_format),
                        TGSI_SWIZZLE_X);
   if (num_src == 4)
      src[3] = ureg_scalar(Shader_tgsi_translate_src(sx, &opcode->src[2],
                                                     data_format),
                           TGSI_SWIZZLE_X);
   ureg_memory_insn(ureg, tgsi_opcode, &result, 1, src, num_src,
                    uav_qualifier(sx, slot), uav->image[slot].target, format);
}

/* 原子与追加、消耗计数器。带返回值的原子有两个目的，访存目标在第二个。
 *
 * 原始与结构化目标的地址是 src0 的分量：原始取 .x 为字节偏移，结构化取 .x 为
 * 元素下标、.y 为元素内字节偏移，换算与读写共用 mem_base_address。比较值与
 * 写入值都取各自源的 .x。TGSI 的 ATOMCAS 先收比较值再收写入值，与 D3D 的
 * atomic_cmp_store / imm_atomic_cmp_exch（src1 比较、src2 写入）同序。 */
void
Shader_tgsi_mem_atomic(struct Shader_xlate *sx,
                       const struct Shader_opcode *opcode)
{
   struct uav_xlate *uav = sx->uav;
   bool imm = opcode->num_dst == 2;
   const char *name = Shader_tgsi_sm5_opcode_name(opcode->type);
   unsigned opcode_num = (unsigned)opcode->type;
   const struct Shader_dst_operand *target = &opcode->dst[imm ? 1 : 0];
   struct ureg_program *ureg = sx->ureg;
   struct mem_target t;
   struct mem_address addr;
   struct ureg_dst result, scratch;
   struct ureg_src src[4];
   unsigned tgsi_opcode, num_src;
   enum dx10_opcode_format data_format;
   bool alloc_or_consume =
      opcode->type == DX10_SM5_OPCODE_IMM_ATOMIC_ALLOC ||
      opcode->type == DX10_SM5_OPCODE_IMM_ATOMIC_CONSUME;
   /* 旧值写回寄存器。imm_atomic_* 的第一个目的是 null 时着色器不要旧值，
    * 原子写内存照做，旧值落进临时寄存器（与不带返回值的 atomic_* 相同）。 */
   bool keep_result =
      imm && opcode->dst[0].base.type != D3D10_SB_OPERAND_TYPE_NULL;

   if (alloc_or_consume) {
      unsigned slot, buffer_slot;

      if (target->base.type != D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW) {
         SHADER_FATAL_FMT("%s (%u) with target operand type %u: append/consume "
                          "counters belong to a UAV", name, opcode_num,
                          (unsigned)target->base.type);
         return;
      }
      if (!uav_stage_has_images(sx, name, opcode_num) ||
          !uav_immediate_index(&target->base, name, opcode_num, &slot))
         return;
      if (slot >= UAV_MAX_IMAGES) {
         SHADER_FATAL_FMT("%s (%u): u%u is beyond the %u image slots", name,
                          opcode_num, slot, UAV_MAX_IMAGES);
         return;
      }
      if (!uav->image[slot].declared) {
         SHADER_FATAL_FMT("%s (%u): u%u is not declared", name, opcode_num, slot);
         return;
      }
      if (!imm) {
         SHADER_FATAL_FMT("%s (%u) on u%u: append/consume needs a result register",
                          name, opcode_num, slot);
         return;
      }
      /* D3D 只给结构化 UAV 配计数器。追加缓冲的计数器标志可以不写
       *（WDK 头的 DCL_UAV_STRUCTURED 说明：没有标志时按 API 的 APPEND 处理），
       * 所以只核声明是结构化的，不要求 counter 标志。 */
      if (!uav->image[slot].structured) {
         SHADER_FATAL_FMT("%s (%u) on u%u: append/consume counters need a structured "
                          "UAV, this one is %s", name, opcode_num, slot,
                          uav->image[slot].raw ? "raw" : "typed");
         return;
      }
      buffer_slot = uav_counter_slot(sx, slot, name, opcode_num);
      if (buffer_slot == UAV_COUNTER_SLOT_NONE)
         return;
      uav_counter_atomic(sx, opcode, buffer_slot,
                         opcode->type == DX10_SM5_OPCODE_IMM_ATOMIC_CONSUME);
      return;
   }

   if (!uav_atomic_tgsi_op(opcode->type, &tgsi_opcode, &data_format, &num_src)) {
      SHADER_FATAL_FMT("%s (%u) is not a translated atomic", name, opcode_num);
      return;
   }

   /* 有类型 UAV 单走元素坐标；其余目标经 mem_resolve 核对。 */
   if (target->base.type == D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW &&
       target->base.index_dim == 1 &&
       target->base.index[0].index_rep == D3D10_SB_OPERAND_INDEX_IMMEDIATE32 &&
       target->base.index[0].imm < UAV_MAX_IMAGES &&
       uav->image[target->base.index[0].imm].declared &&
       uav->image[target->base.index[0].imm].typed) {
      if (!uav_stage_has_images(sx, name, opcode_num))
         return;
      result = keep_result ? Shader_tgsi_translate_dst(sx, &opcode->dst[0],
                                                       opcode->saturate)
                           : ureg_DECL_temporary(ureg);
      if (ureg_dst_is_undef(result))
         return;
      uav_typed_atomic(sx, opcode, target->base.index[0].imm, tgsi_opcode,
                       data_format, num_src, result);
      if (!keep_result)
         ureg_release_temporary(ureg, result);
      return;
   }

   if (!mem_resolve(sx, &target->base, -1, true, true, name, opcode_num, &t))
      return;

   if (keep_result) {
      result = Shader_tgsi_translate_dst(sx, &opcode->dst[0], opcode->saturate);
      if (ureg_dst_is_undef(result))
         return;
   } else {
      result = ureg_DECL_temporary(ureg);
   }

   addr.reg = ureg_DECL_temporary(ureg);
   mem_base_address(sx, &t, &addr, &opcode->src[0], TGSI_SWIZZLE_X,
                    &opcode->src[0], TGSI_SWIZZLE_Y);
   scratch = ureg_DECL_temporary(ureg);

   src[0] = t.reg;
   src[1] = mem_dword_address(sx, &t, &addr, 0, scratch);
   src[2] = ureg_scalar(Shader_tgsi_translate_src(sx, &opcode->src[1],
                                                  data_format),
                        TGSI_SWIZZLE_X);
   if (num_src == 4)
      src[3] = ureg_scalar(Shader_tgsi_translate_src(sx, &opcode->src[2],
                                                     data_format),
                           TGSI_SWIZZLE_X);
   ureg_memory_insn(ureg, tgsi_opcode, &result, 1, src, num_src, t.qualifier,
                    t.target, t.format);

   ureg_release_temporary(ureg, scratch);
   ureg_release_temporary(ureg, addr.reg);
   if (!keep_result)
      ureg_release_temporary(ureg, result);
}
/* bufinfo 的算术：x = 元素数 / 结构数 / 字节数，四个分量同值。
 *
 * D3D 的规则（MS Learn "bufinfo (sm5 - asm)" 的 Remarks）：有类型缓冲返回元素个
 * 数，原始缓冲返回字节数，结构化缓冲返回结构数，全部写进 dest 的每个分量。
 * HLSL 的 GetDimensions 取的步长由 fxc 直接写成立即数（dcl 里的 stride），不走
 * bufinfo，所以这里不把步长放进 .y。 */
enum uav_bufinfo_kind {
   UAV_BUFINFO_TYPED,      /* 元素数：尺寸原样 */
   UAV_BUFINFO_RAW,        /* 字节数：字 × 4 */
   UAV_BUFINFO_STRUCTURED, /* 结构数：字 ÷ (stride / 4) */
};

static void
uav_bufinfo_value(struct Shader_xlate *sx, struct ureg_dst dst,
                  struct ureg_src size_in_dwords, enum uav_bufinfo_kind kind,
                  unsigned stride)
{
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst value = ureg_DECL_temporary(ureg);
   struct ureg_src x = ureg_scalar(size_in_dwords, TGSI_SWIZZLE_X);

   switch (kind) {
   case UAV_BUFINFO_RAW:
      /* 缓冲图像与 R32_UINT 采样视图的尺寸都以 32 位字计。 */
      ureg_UMUL(ureg, value, x, ureg_imm1u(ureg, sizeof(uint32_t)));
      break;
   case UAV_BUFINFO_STRUCTURED:
      /* 一结构 = stride / 4 个字；声明时已核过 stride 是 4 的倍数。 */
      ureg_UDIV(ureg, value, x, ureg_imm1u(ureg, stride / 4));
      break;
   case UAV_BUFINFO_TYPED:
   default:
      ureg_MOV(ureg, value, x);
      break;
   }

   ureg_MOV(ureg, dst, ureg_scalar(ureg_src(value), TGSI_SWIZZLE_X));
   ureg_release_temporary(ureg, value);
}

/* bufinfo dst, u#：原始与结构化 UAV 用 RESQ（TGSl 图像尺寸，tgsi_to_nir 落成
 * nir_intrinsic_image_size），有类型 UAV 若是缓冲也走这里，格式取自声明
 * （有类型为 PIPE_FORMAT_NONE；softpipe 按视图的格式折算元素数）。
 * 纹理 UAV 的 GetDimensions 由 resinfo 翻，不走 bufinfo；D3D 的 bufinfo 也只收
 * 缓冲。 */
void
Shader_tgsi_uav_bufinfo_uav(struct Shader_xlate *sx,
                            const struct Shader_opcode *opcode,
                            struct ureg_dst dst)
{
   struct uav_xlate *uav = sx->uav;
   const char *name = "BUFINFO";
   unsigned opcode_num = (unsigned)opcode->type;
   const struct Shader_src_operand *mem = &opcode->src[0];
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst size;
   struct ureg_src image;
   unsigned slot;

   if (!uav_stage_has_images(sx, name, opcode_num))
      return;

   if (!uav_immediate_index(&mem->base, name, opcode_num, &slot))
      return;

   if (slot >= UAV_MAX_IMAGES) {
      SHADER_FATAL_FMT("%s (%u): u%u is beyond the %u image slots", name, opcode_num,
                       slot, UAV_MAX_IMAGES);
      return;
   }

   if (!uav->image[slot].declared) {
      SHADER_FATAL_FMT("%s (%u): u%u is not declared", name, opcode_num, slot);
      return;
   }

   if (uav->image[slot].target != TGSI_TEXTURE_BUFFER) {
      SHADER_FATAL_FMT("%s (%u) on u%u: texture target %u is not a buffer", name,
                       opcode_num, slot, uav->image[slot].target);
      return;
   }

   if (ureg_dst_is_undef(dst))
      return;

   size = ureg_DECL_temporary(ureg);
   image = uav->image[slot].reg;
   ureg_memory_insn(ureg, TGSI_OPCODE_RESQ, &size, 1, &image, 1, 0,
                    uav->image[slot].target, uav->image[slot].format);
   uav_bufinfo_value(sx, dst, ureg_src(size),
                     uav->image[slot].structured ? UAV_BUFINFO_STRUCTURED :
                     uav->image[slot].raw ? UAV_BUFINFO_RAW :
                     UAV_BUFINFO_TYPED,
                     uav->image[slot].stride);
   ureg_release_temporary(ureg, size);
}

/* bufinfo dst, t# 的原始与结构化分支：尺寸用 SVIEWINFO（tgsi_to_nir 的
 * nir_texop_txs，panfrost 对 PIPE_BUFFER 的 txs 有专门分支，
 * panfrost/pan_cmdstream.c:）。返回 true 表示这条 t# 是原始或结构化
 * 缓冲，已经翻完；返回 false 时调用方按有类型缓冲处理。 */
bool
Shader_tgsi_uav_bufinfo_srv(struct Shader_xlate *sx, struct ureg_dst dst,
                            unsigned slot)
{
   struct uav_xlate *uav = sx->uav;
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst size;

   if (!uav->resource[slot].declared)
      return false;

   if (ureg_dst_is_undef(dst))
      return true;

   size = ureg_DECL_temporary(ureg);
   ureg_SVIEWINFO(ureg, size, ureg_imm1u(ureg, 0), sx->sv[slot]);
   uav_bufinfo_value(sx, dst, ureg_src(size),
                     uav->resource[slot].raw ? UAV_BUFINFO_RAW
                                            : UAV_BUFINFO_STRUCTURED,
                     uav->resource[slot].stride);
   ureg_release_temporary(ureg, size);
   return true;
}
