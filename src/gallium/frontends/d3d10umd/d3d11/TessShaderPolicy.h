/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * TessShaderPolicy.h --
 *    D3D11 外壳（hs_5_0）与域（ds_5_0）着色器的纯逻辑判定：三个建入口的
 *    判定与私有区大小（CreateHullShader / CreateDomainShader /
 *    CalcPrivateTessellationShaderSize，11.1 签名，11.0 与 11.1 共用槽）、
 *    绑定入口的槽号范围（HsSetShaderResources 等八个槽、四个公共绑定入口
 *    ——顶点 / 几何 / 像素 / 计算 / 外壳 / 域六个阶段共用——与
 *    SoSetTargets 的两步）、绘制前的补丁
 *    检查（Draw.cpp 的各绘制入口）、建流输出对象时字节码程序类型的三支
 *    判定（Shader.cpp 的 CreateGeometryShaderWithStreamOutput 与
 *    CreateGeometryShaderWithStreamOutput11_1）与绘制时不带几何着色器的
 *    流输出以哪一级的输出为来源（Shader.cpp 的 ShaderResolveStreamOutVs）。纯逻辑：不依赖 WDK /
 *    D3D / gallium 头、不读全局状态。PC 单测直接 #include
 *   （src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_tess_shader）。
 *
 *    三段签名（输入、输出、补丁常量）各收一个条目数组与条数（SDK 头
 *    d3d10umddi.h 的 D3D11DDIARG_TESSELLATION_IO_SIGNATURES）。D3D 的每段
 *    寄存器上限都是 32（控制点输入 32 个寄存器，d3d11.h；外壳输出与补丁
 *    常量、域的输入同一上限）；超过的条数运行时给不出（超出的条目没有
 *    寄存器可放），创建入口按坏输入拒绝并写取值。
 *
 *    CalcPrivate 一类入口按约定不能失败：条数按 64 位累加再折返回 size_t，
 *    超上限的坏条数不会把 32 位档（x86）的大小回绕成小值；坏条数在创建
 *    入口被拒，算出多大的私有区都不会被写入。
 *
 *    拒绝只写判定与取值；日志行与错误码（建着色器的入口只能报
 *    E_OUTOFMEMORY）由调用方（Shader.cpp）给出。
 * 文档：D11-TESS-DDI
 */

#ifndef D3D10UMD_TESS_SHADER_POLICY_H
#define D3D10UMD_TESS_SHADER_POLICY_H

#include <stddef.h>
#include <stdint.h>

namespace d3d10umd_tessshader {

enum Constants : unsigned {
   /* D3D 的每段签名条目上限（32 个寄存器）。 */
   MAX_SIG_ENTRIES = 32u,
   /* D3D11 的补丁拓扑段：SDK 头 d3d10umddi.h 的
    * D3D11_DDI_PRIMITIVE_TOPOLOGY_1～32_CONTROL_POINT_PATCHLIST 是 33～64，
    * 每补丁控制点数 = 拓扑值 − 32。段外（UNDEFINED 0、普通图元 1～13、
    * 保留的 14～32、越界）不是补丁。 */
   PATCH_TOPOLOGY_FIRST = 33u,
   PATCH_TOPOLOGY_LAST = 64u,
   /* D3D11 每阶段的槽位数（SDK 头 d3d11.h 的 COMMONSHADER_*_SLOT_COUNT，
    * 与 10.x 头 d3d10.h 的 D3D10_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT 同值）：
    * 资源视图 128、采样器 16、API 常量缓冲 14。应用常量缓冲到 13 为止：
    * 槽 14 是驱动自用的接口隐藏常量缓冲（ShaderTGSI_priv.h 的
    * D3D10UMD_IFACE_CB_SLOT），槽 15 是 rasterizer 采样数（ShaderParse.h 的
    * D3D10UMD_RASTER_CB_SLOT）；应用常量缓冲越过 13 会盖掉这两个隐藏槽。 */
   MAX_SRV_SLOTS = 128u,
   MAX_SAMPLER_SLOTS = 16u,
   MAX_CB_SLOTS = 14u,
   /* 流输出目标的槽数（SDK 头 d3d11.h 的 D3D11_SO_BUFFER_SLOT_COUNT 4，与
    * pipe 的 PIPE_MAX_SO_BUFFERS 同值）。so_targets 表按它定长，
    * Shader.cpp 的 SoSetTargets 按它截断要绑与要清的个数。 */
   MAX_SO_SLOTS = 4u,
};

/* 程序类型（d3d11TokenizedProgramFormat.hpp 的 D3D10_SB_TOKENIZED_PROGRAM_
 * TYPE：像素 0、顶点 1、几何 2、外壳 3、域 4、计算 5、保留 0xFFF0）。 */
enum ProgramType : unsigned {
   PROGRAM_PIXEL = 0u,
   PROGRAM_VERTEX = 1u,
   PROGRAM_GEOMETRY = 2u,
   PROGRAM_HULL = 3u,
   PROGRAM_DOMAIN = 4u,
   PROGRAM_COMPUTE = 5u,
   PROGRAM_RESERVED = 0xFFF0u,
};

enum SigCheck {
   TESS_SIG_OK = 0,
   TESS_SIG_REJECT_INPUT,   /* 输入签名条数超过 32 */
   TESS_SIG_REJECT_OUTPUT,  /* 输出签名条数超过 32 */
   TESS_SIG_REJECT_PATCH,   /* 补丁常量签名条数超过 32 */
};

struct SigVerdict {
   SigCheck verdict;
   unsigned num;    /* 越界那段收到的条数 */
   unsigned limit;  /* 每段的上限（32） */
};

inline SigVerdict
SigOk(void)
{
   SigVerdict v = {};
   v.verdict = TESS_SIG_OK;
   return v;
}

/* 判定三段签名的条数。次序：输入、输出、补丁常量（两段以上越界时报的是
 * 排在前面的那段，日志里给出的是最先要改的那个）。 */
inline SigVerdict
CheckSignatureCounts(unsigned num_input, unsigned num_output,
                     unsigned num_patch)
{
   SigVerdict v = {};
   v.limit = MAX_SIG_ENTRIES;

   if (num_input > MAX_SIG_ENTRIES) {
      v.verdict = TESS_SIG_REJECT_INPUT;
      v.num = num_input;
      return v;
   }
   if (num_output > MAX_SIG_ENTRIES) {
      v.verdict = TESS_SIG_REJECT_OUTPUT;
      v.num = num_output;
      return v;
   }
   if (num_patch > MAX_SIG_ENTRIES) {
      v.verdict = TESS_SIG_REJECT_PATCH;
      v.num = num_patch;
      return v;
   }
   v.verdict = TESS_SIG_OK;
   return v;
}

/* 私有区大小：着色器对象之后接三段条目（次序输入、输出、补丁常量；
 * entry_size 是调用方给的条目字节数，纯逻辑头不依赖 WDK 的条目类型）。 */
inline size_t
PrivateSize(size_t shader_size, size_t entry_size,
            unsigned num_input, unsigned num_output, unsigned num_patch)
{
   const unsigned long long entries =
      (unsigned long long)num_input + num_output + num_patch;
   const unsigned long long bytes =
      (unsigned long long)shader_size + entries * entry_size;
   const unsigned long long cap = (unsigned long long)(size_t)-1;
   return bytes > cap ? (size_t)cap : (size_t)bytes;
}

struct ProgramVerdict {
   bool ok;
   unsigned type;   /* 不合时收到的程序类型值 */
};

/* 建入口只收本阶段的程序类型：外壳建入口收 hs（3）、域建入口收 ds（4），
 * 其它程序类型（包括保留值 0xFFF0）拒绝并写收到的类型值。字节码是 5.0 的
 * 版本门槛在翻译层（ShaderTGSI.c 的头部放行，hs_4_0 之类在那里拒绝）。 */
inline ProgramVerdict
CheckProgramType(unsigned actual_type, unsigned expected_type)
{
   ProgramVerdict v = {};
   v.ok = actual_type == expected_type;
   v.type = actual_type;
   return v;
}

/* 建流输出对象时字节码的程序类型分三支（Shader.cpp 的
 * CreateGeometryShaderWithStreamOutput 与 CreateGeometryShaderWithStreamOutput11_1
 * 共用，不在两处各写一遍）。D3D 的约定：带几何着色器的流输出传几何着色器的
 * 字节码；不需要几何着色器时给"空几何着色器"加只有流 0 的声明，到达几何阶段的
 * 图元原样写进流输出 [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm
 * 的 14.3 节，12940-12950 行]；应用层此时传的是几何阶段之前那一级（顶点或域着色器）
 * 的字节码或不传。
 *   - 没有字节码、vs_5_0 或 ds_5_0：不带几何着色器的流输出（so_only）。不翻译、
 *     不建几何着色器，只留声明；来源阶段在绘制时按绑定决定（SoPassthroughFeed：
 *     绑着域着色器时是域，否则是顶点着色器），与字节码是哪一种无关。这与
 *     vkd3d-proton 只在一处按"几何阶段之前最后一级"选流输出阶段的做法相同
 *     [参考: ext-src/vkd3d-proton/libs/vkd3d/state.c:5766-5771]。D3D11 运行时对
 *     vs_5_0 与 ds_5_0 建的这种对象传给用户态驱动的都是空字节码（开发板实测），
 *     带字节码时同样归入这一支，不按字节码另建一份程序；
 *   - gs_4_x / gs_5_0：应用给的几何着色器；
 *   - 其余（像素、外壳、计算与保留值 0xFFF0）：不是这个入口能收的字节码，建入口
 *     拒绝并写程序类型的取值。
 * 空字节码与像素着色器（程序类型 0）的区别只在 has_code：空字节码没有程序类型
 * 可解（调用方按 0 传）。 */
enum SoProgramKind {
   SO_PROGRAM_PASSTHROUGH = 0,  /* 没有字节码、vs_5_0 或 ds_5_0：so_only */
   SO_PROGRAM_GEOMETRY = 1,     /* 几何着色器字节码 */
   SO_PROGRAM_REJECT = 2,       /* 这个入口不收的程序类型 */
};

struct SoProgramVerdict {
   SoProgramKind kind;
   unsigned type;      /* 收到的程序类型（空字节码时调用方传 0） */
   bool so_only;       /* 不带几何着色器：仅保留声明，绘制时按 SoPassthroughFeed 挂接 */
};

inline SoProgramVerdict
CheckSoProgramType(bool has_code, unsigned program_type)
{
   SoProgramVerdict v = {};
   v.type = program_type;

   /* D3D10_SB_VERTEX_SHADER 与 PROGRAM_VERTEX 同值（1）。 */
   if (!has_code || program_type == PROGRAM_VERTEX ||
       program_type == PROGRAM_DOMAIN) {
      v.kind = SO_PROGRAM_PASSTHROUGH;
      v.so_only = true;
   } else if (program_type == PROGRAM_GEOMETRY) {
      v.kind = SO_PROGRAM_GEOMETRY;
   } else {
      v.kind = SO_PROGRAM_REJECT;
   }

   return v;
}

/* 绑着的 so_only 对象（不带几何着色器的流输出）在这次绘制里以哪一级的输出为来源。D3D 的
 * 语义是几何阶段直通，写进流输出的是几何阶段之前最后一级的输出：开着曲面细分（绑着域
 * 着色器）时是域，否则是顶点着色器。声明里的寄存器号是这一级的输出寄存器号，建对象
 * 时运行时已按这一级的输出签名核对过。
 *
 * 建 so_only 对象时无法区分它来自哪一种字节码：D3D11 运行时对 vs_5_0 与 ds_5_0 建的
 * 只做流输出的对象，传给用户态驱动的都是空字节码（开发板实测：vs_5_0 建的对象日志是
 * "shader code: none"；ds_5_0 建的对象 panfrost 一侧从未收到域建的几何状态，补丁绘制
 * 的几何槽为空）。因此仅能在绘制时按绑定判定。
 *   - SO_FEED_NONE：没绑 so_only 对象，或声明没有条目，不挂；
 *   - SO_FEED_VS：声明挂到顶点着色器上，另建一份"顶点 + 流输出"绑在顶点槽；
 *   - SO_FEED_DS：用域着色器的程序加声明建一份只做流输出的几何状态，绑在几何槽
 *    （驱动按细分输出的图元编译内部直通几何着色器）。顶点槽绑普通的顶点着色器。
 * 两种来源的 RasterizedStream 处理相同：非 0（1～3 与 NO_RASTERIZED_STREAM）时
 * 这一级只有流 0，没有顶点送去光栅化。
 * ds_bound 仅看域槽是否绑着对象；域创建失败（没有程序）时调用方无法创建几何状态，这次
 * 绘制也会被绘制前的补丁检查拒绝。 */
enum SoFeed {
   SO_FEED_NONE = 0,
   SO_FEED_VS = 1,
   SO_FEED_DS = 2,
};

inline SoFeed
SoPassthroughFeed(bool so_only_bound, unsigned decl_entries, bool ds_bound)
{
   if (!so_only_bound || decl_entries == 0)
      return SO_FEED_NONE;

   return ds_bound ? SO_FEED_DS : SO_FEED_VS;
}

/* 槽号越界判定：返回落在上限以内的个数，越界的部分不绑（绑定类入口是
 * void，回不了错；写原因由调用方给）。运行时按 SDK 头 d3d11.h 的
 * _In_range_ 约定只送合法槽位，这里核的是防御：越界的槽没有语义，夹进
 * 合法范围会改应用的绑定；先判 start < limit 再相减，start 越界时减法
 * 不回绕。 */
struct SlotVerdict {
   unsigned bind_num;   /* 要绑的个数：收到的个数里落在上限内的部分 */
   bool ok;             /* 收到的全部槽号都在上限内 */
};

inline SlotVerdict
CheckSlotRange(unsigned start, unsigned num, unsigned limit)
{
   SlotVerdict v = {};

   if (start < limit) {
      const unsigned room = limit - start;
      v.bind_num = num <= room ? num : room;
   }
   v.ok = v.bind_num == num;
   return v;
}

/* 流输出目标的两步截断（Shader.cpp 的 SoSetTargets）：先按上限截住要绑的个数
 * （起槽是 0），再按剩下的槽位截住要紧跟其后清掉的个数（起槽是第一步放行的
 * 个数）。清的范围因此紧接在绑的范围之后，两段不重叠也不留空。两步共用
 * CheckSlotRange；上限是 MAX_SO_SLOTS（4）。越界的个数没有槽可放，绑与清都
 * 只走到上限为止，不写出设备上的 so_targets 表之外。 */
struct SoTargetVerdict {
   unsigned buffers;   /* 要绑的流输出目标个数：收到的个数里落在上限内的部分 */
   unsigned clears;    /* 要清的个数：绑完剩下的槽位里放得下的部分 */
   bool ok;             /* 收到的两个个数都在上限内 */
};

inline SoTargetVerdict
CheckSoTargets(unsigned so_targets, unsigned clear_targets, unsigned limit)
{
   SoTargetVerdict v = {};

   v.buffers = CheckSlotRange(0, so_targets, limit).bind_num;
   v.clears = CheckSlotRange(v.buffers, clear_targets, limit).bind_num;
   v.ok = v.buffers == so_targets && v.clears == clear_targets;
   return v;
}

/* 拓扑值 → 每补丁控制点数：补丁拓扑段（33～64）落 1～32，其余 0。
 * IaSetTopology（InputAssembly.cpp）用它算 set_patch_vertices 的取值，
 * 绘制前的补丁检查用它比对拓扑与外壳的声明。 */
inline unsigned
PatchVerticesFromTopology(unsigned topology)
{
   return topology >= PATCH_TOPOLOGY_FIRST && topology <= PATCH_TOPOLOGY_LAST
             ? topology - (PATCH_TOPOLOGY_FIRST - 1u)
             : 0u;
}

/* 绘制前的补丁检查（Draw.cpp 的每个绘制入口调一次）。三种情形、四种结论
 *（缺外壳与缺域分开，原因行与计数按结论分）：
 *   - 补丁拓扑缺外壳或缺域：补丁绘制整条管线要有外壳与域；
 *   - 绑着外壳与域而拓扑不在补丁段：细分链只在补丁拓扑上派发，普通拓扑
 *     的绘制不能带着这两个阶段走；
 *   - 补丁拓扑下外壳声明的输入控制点数（dcl_input_control_point_count）
 *     与拓扑的每补丁控制点数不等：网格形状对不上，GPU 端算不出补丁数。
 * "有外壳 / 有域"由调用方按"绑着且 handle 非 0"传（State.h 的 bound_hs /
 * bound_ds；创建被拒的空着色器 handle 为空，按没有算，口径见
 * Shader.cpp 的 ShaderSetTessShader）。ds_cp 只回写给原因行，判定不读它
 *（D3D 里域的这条声明是对外壳的复核，网格形状由外壳与拓扑定）。判定只写
 * 结论与取值，原因行与限频由调用方给（本头其它判定同一口径）。 */
enum DrawCheck {
   TESS_DRAW_OK = 0,
   TESS_DRAW_PATCH_NO_HS,   /* 补丁拓扑缺外壳 */
   TESS_DRAW_PATCH_NO_DS,   /* 补丁拓扑缺域 */
   TESS_DRAW_NOT_PATCH,     /* 有外壳与域而拓扑不是补丁段 */
   TESS_DRAW_CP_MISMATCH,   /* 外壳声明的输入控制点数与拓扑不等 */
};

struct DrawVerdict {
   DrawCheck verdict;
   unsigned topology;        /* 收到的 D3D 拓扑值（原因行写它） */
   unsigned patch_vertices;  /* 拓扑的每补丁控制点数（补丁段 1～32，其余 0） */
   uintptr_t hs_handle;      /* 绑着的外壳对象指针值（没绑为 0） */
   uintptr_t ds_handle;      /* 绑着的域对象指针值（没绑为 0） */
   unsigned hs_cp;           /* 外壳声明的输入控制点数（缺外壳或未声明为 0） */
   unsigned ds_cp;           /* 域声明的输入控制点数（缺域或未声明为 0） */
};

inline DrawVerdict
CheckDraw(unsigned topology,
          bool hs_bound, uintptr_t hs_handle, unsigned hs_cp,
          bool ds_bound, uintptr_t ds_handle, unsigned ds_cp)
{
   DrawVerdict v = {};
   v.topology = topology;
   v.patch_vertices = PatchVerticesFromTopology(topology);
   v.hs_handle = hs_handle;
   v.ds_handle = ds_handle;
   v.hs_cp = hs_cp;
   v.ds_cp = ds_cp;

   /* 非补丁拓扑：只有外壳与域都绑着才拒绝；其余的非补丁绘制（10.x 的
    * 普通管线、只绑一个阶段的）仍然，行为与没有本检查时相同。 */
   if (!v.patch_vertices) {
      v.verdict = hs_bound && ds_bound ? TESS_DRAW_NOT_PATCH : TESS_DRAW_OK;
      return v;
   }
   if (!hs_bound) {
      v.verdict = TESS_DRAW_PATCH_NO_HS;
   } else if (!ds_bound) {
      v.verdict = TESS_DRAW_PATCH_NO_DS;
   } else {
      v.verdict = v.hs_cp == v.patch_vertices ? TESS_DRAW_OK
                                              : TESS_DRAW_CP_MISMATCH;
   }
   return v;
}

} /* namespace d3d10umd_tessshader */

#endif   /* D3D10UMD_TESS_SHADER_POLICY_H */
