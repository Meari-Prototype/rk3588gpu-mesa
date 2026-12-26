/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9ShaderScan_test.cpp --
 *    D3D9ShaderScan.h 纯逻辑的 PC 单测——$FF 注释识别、
 *    版本令牌解析与"首个不支持的操作码"的扫描。输入分三类：
 *      1. fxc 编译的真实样本：vs_1_1 / vs_2_0 / vs_3_0 与 ps_2_0 / ps_3_0
 *         各一（Windows SDK 10.0.26100 的 fxc，编译命令在样本旁）。这些样本
 *         带 CTAB 注释块，注释跳过与 SM2+ 的长度字段行走都按真实字节码验。
 *      2. 手写样本：ps_1_1 一条（本机 fxc 已不收 ps_1_x 目标，按 SDK 令牌
 *         格式手写 "mov r0, v0" [SDK: shared/d3d9types.h 的令牌
 *         定义]）；带 $FF 注释的版本在真实样本前加一块注释令牌构造（四字符
 *         码 TEXT、$FF 与 d3d9.dll 代转固定功能着色器时一致）。
 *      2a. 运行时实发样本：电脑上 x64 d3d9.dll  在接口档
 *         0x4002 下交给用户态驱动的固定功能 vs_2_0 / ps_2_0 各一（截取方法
 *         见样本旁）。
 *      2b. 开发板实收样本：三个架构 d3d9probe -ff、-ff2 的设备建在本驱动上，
 *         运行时交来的 $FF 着色器三个架构相同，共 16 个不同的哈希。日志行
 *         只有版本、类型、令牌数、哈希与前 16 个令牌，按原样输入；2a 的两份
 *         电脑样本在开发板收到同一哈希（聚光灯 vs 0x73e557ca、漫反射直通 ps
 *         0x55f26264），整段字节码的哈希与前 16 个令牌逐个核对。
 *      3. SDK 的未定取值：操作码空档 49-63 与 >BREAKP(96)、0x00000000、
 *         0xFFFFFFFF、带参操作码长度字段为 0、注释长度越界、截断的令牌
 *         流——按 把每个"未定"取值按原样输入一遍，口径
 *         是走不下去就停，宁可少报不误报。无参流控指令的长度字段本来就是
 *         0（真实令牌取自 fxc 样本 ps_br.h），行走不得在此停。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host，同 D3D9Open_test）。
 * 文档：D9-SHD-XLAT
 */

#include "D3D9ShaderScan.h"

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_d9shader;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/*
 * fxc 样本。编译命令（Windows SDK 10.0.26100 的 fxc，x64）：
 *   fxc /T vs_1_1 /E main /Fhvs_1_1.h vs_common.hlsl   （vs_2_0、vs_3_0 同）
 *   fxc /T ps_2_0 /E main /Fhps_2_0.h ps_tex.hlsl      （ps_3_0 同）
 *   vs_common.hlsl: float4x4 WVP; mul(pos, WVP) 写 POSITION，透传 COLOR0。
 *   ps_tex.hlsl:    sampler2D；tex2D 采一次写 COLOR0。
 * ps_1_1 目标当前 fxc 不收，样本手写（见文件头）。
 */

/* vs_1_1：dcl_position v0、dcl_color v1、4 次 dp4、mov oD0（58 令牌）。 */
static const uint32_t g_vs_1_1[] = {
    0xfffe0101u, 0x001efffeu, 0x42415443u, 0x0000001cu,
    0x0000004bu, 0xfffe0101u, 0x00000001u, 0x0000001cu,
    0x00000100u, 0x00000044u, 0x00000030u, 0x00000002u,
    0x00000004u, 0x00000034u, 0x00000000u, 0x00505657u,
    0x00030003u, 0x00040004u, 0x00000001u, 0x00000000u,
    0x315f7376u, 0x4d00315fu, 0x6f726369u, 0x74666f73u,
    0x29522820u, 0x534c4820u, 0x6853204cu, 0x72656461u,
    0x6d6f4320u, 0x656c6970u, 0x30312072u, 0xab00312eu,
    0x0000001fu, 0x80000000u, 0x900f0000u, 0x0000001fu,
    0x8000000au, 0x900f0001u, 0x00000009u, 0xc0010000u,
    0x90e40000u, 0xa0e40000u, 0x00000009u, 0xc0020000u,
    0x90e40000u, 0xa0e40001u, 0x00000009u, 0xc0040000u,
    0x90e40000u, 0xa0e40002u, 0x00000009u, 0xc0080000u,
    0x90e40000u, 0xa0e40003u, 0x00000001u, 0xd00f0000u,
    0x90e40001u, 0x0000ffffu
};

/* vs_2_0：同一 HLSL，DCL 与 DP4 带长度字段（58 令牌）。 */
static const uint32_t g_vs_2_0[] = {
    0xfffe0200u, 0x001efffeu, 0x42415443u, 0x0000001cu,
    0x0000004bu, 0xfffe0200u, 0x00000001u, 0x0000001cu,
    0x00000100u, 0x00000044u, 0x00000030u, 0x00000002u,
    0x00000004u, 0x00000034u, 0x00000000u, 0x00505657u,
    0x00030003u, 0x00040004u, 0x00000001u, 0x00000000u,
    0x325f7376u, 0x4d00305fu, 0x6f726369u, 0x74666f73u,
    0x29522820u, 0x534c4820u, 0x6853204cu, 0x72656461u,
    0x6d6f4320u, 0x656c6970u, 0x30312072u, 0xab00312eu,
    0x0200001fu, 0x80000000u, 0x900f0000u, 0x0200001fu,
    0x8000000au, 0x900f0001u, 0x03000009u, 0xc0010000u,
    0x90e40000u, 0xa0e40000u, 0x03000009u, 0xc0020000u,
    0x90e40000u, 0xa0e40001u, 0x03000009u, 0xc0040000u,
    0x90e40000u, 0xa0e40002u, 0x03000009u, 0xc0080000u,
    0x90e40000u, 0xa0e40003u, 0x02000001u, 0xd00f0000u,
    0x90e40001u, 0x0000ffffu
};

/* vs_3_0：同一 HLSL，dcl 后经输出寄存器 oPos/oD0 写出（64 令牌）。 */
static const uint32_t g_vs_3_0[] = {
    0xfffe0300u, 0x001efffeu, 0x42415443u, 0x0000001cu,
    0x0000004bu, 0xfffe0300u, 0x00000001u, 0x0000001cu,
    0x00000100u, 0x00000044u, 0x00000030u, 0x00000002u,
    0x00000004u, 0x00000034u, 0x00000000u, 0x00505657u,
    0x00030003u, 0x00040004u, 0x00000001u, 0x00000000u,
    0x335f7376u, 0x4d00305fu, 0x6f726369u, 0x74666f73u,
    0x29522820u, 0x534c4820u, 0x6853204cu, 0x72656461u,
    0x6d6f4320u, 0x656c6970u, 0x30312072u, 0xab00312eu,
    0x0200001fu, 0x80000000u, 0x900f0000u, 0x0200001fu,
    0x8000000au, 0x900f0001u, 0x0200001fu, 0x80000000u,
    0xe00f0000u, 0x0200001fu, 0x8000000au, 0xe00f0001u,
    0x03000009u, 0xe0010000u, 0x90e40000u, 0xa0e40000u,
    0x03000009u, 0xe0020000u, 0x90e40000u, 0xa0e40001u,
    0x03000009u, 0xe0040000u, 0x90e40000u, 0xa0e40002u,
    0x03000009u, 0xe0080000u, 0x90e40000u, 0xa0e40003u,
    0x02000001u, 0xe00f0001u, 0x90e40001u, 0x0000ffffu
};

/* ps_2_0：dcl t0.xy、dcl_2d s0、texld r0、mov oC0（46 令牌）。 */
static const uint32_t g_ps_2_0[] = {
    0xffff0200u, 0x001efffeu, 0x42415443u, 0x0000001cu,
    0x0000004bu, 0xffff0200u, 0x00000001u, 0x0000001cu,
    0x00000100u, 0x00000044u, 0x00000030u, 0x00000003u,
    0x00000001u, 0x00000034u, 0x00000000u, 0x00735f67u,
    0x000c0004u, 0x00010001u, 0x00000001u, 0x00000000u,
    0x325f7370u, 0x4d00305fu, 0x6f726369u, 0x74666f73u,
    0x29522820u, 0x534c4820u, 0x6853204cu, 0x72656461u,
    0x6d6f4320u, 0x656c6970u, 0x30312072u, 0xab00312eu,
    0x0200001fu, 0x80000000u, 0xb0030000u, 0x0200001fu,
    0x90000000u, 0xa00f0800u, 0x03000042u, 0x800f0000u,
    0xb0e40000u, 0xa0e40800u, 0x02000001u, 0x800f0800u,
    0x80e40000u, 0x0000ffffu
};

/* ps_3_0：dcl_color0 v0、dcl_2d s0、texld oC0（43 令牌）。 */
static const uint32_t g_ps_3_0[] = {
    0xffff0300u, 0x001efffeu, 0x42415443u, 0x0000001cu,
    0x0000004bu, 0xffff0300u, 0x00000001u, 0x0000001cu,
    0x00000100u, 0x00000044u, 0x00000030u, 0x00000003u,
    0x00000001u, 0x00000034u, 0x00000000u, 0x00735f67u,
    0x000c0004u, 0x00010001u, 0x00000001u, 0x00000000u,
    0x335f7370u, 0x4d00305fu, 0x6f726369u, 0x74666f73u,
    0x29522820u, 0x534c4820u, 0x6853204cu, 0x72656461u,
    0x6d6f4320u, 0x656c6970u, 0x30312072u, 0xab00312eu,
    0x0200001fu, 0x80000005u, 0x90030000u, 0x0200001fu,
    0x90000000u, 0xa00f0800u, 0x03000042u, 0x800f0800u,
    0x90e40000u, 0xa0e40800u, 0x0000ffffu
};

/*
 * 手写 ps_1_1（fxc 不收 ps_1_x 目标）：汇编 "mov r0, v0"。目标参数 r0 =
 * D3DSPR_TEMP(0) 写掩码全 1 [SDK: shared/d3d9types.h 的 D3DSPR_TEMP 与写掩码]；源
 * 参数 v0 = D3DSPR_INPUT(1) 带不变换 [SDK: shared/d3d9types.h 的 D3DSPR_INPUT 与源修饰符]。
 */
static const uint32_t g_ps_1_1[] = {
    0xffff0101u,   /* 版本：ps 1.1 */
    0x00000001u,   /* D3DSIO_MOV */
    0x000f0000u,   /* dst r0 */
    0x1000e400u,   /* src v0 */
    0x0000ffffu,   /* END */
};

/*
 * 运行时实发的固定功能着色器：电脑上 x64 d3d9.dll  在接口档
 * 0x4002 下（驱动报的 DriverVersion 与 D3DCAPS9 换成本驱动的值）运行探针
 * -ff2，在用户态驱动入口 pfnCreateVertexShaderFunc / pfnCreatePixelShader
 * 截下的字节码原样。运行时把固定功能转成 vs_2_0 / ps_2_0，紧跟版本令牌的
 * 第一块注释就是 TEXT + $FF；同一次运行里 pfnSetLight、pfnSetMaterial、
 * pfnSetTransform 一次都没有被调用（光照与变换都在这些着色器和常量里）。
 */

/* vs_2_0：-ff2 第 2 项 spot（ff2[2]，聚光灯），D3DDisassemble 反汇编见
 * D3D9NonLegacyMath_test.cpp 的逐条注释（189 令牌）。 */
static const uint32_t g_rt_ff_vs_spot[] = {
    0xfffe0200u, 0x0002fffeu, 0x54584554u, 0x00464624u, 0x0200001fu, 0x80000000u,
    0x900f0000u, 0x0200001fu, 0x80000003u, 0x900f0001u, 0x0200001fu, 0x8000000au,
    0x900f0002u, 0x03000005u, 0x800f0000u, 0x90000000u, 0xa0e4000au, 0x04000004u,
    0x800f0000u, 0x90550000u, 0xa0e4000bu, 0x80e40000u, 0x04000004u, 0x800f0000u,
    0x90aa0000u, 0xa0e4000cu, 0x80e40000u, 0x03000002u, 0x800f0000u, 0xa0e4000du,
    0x80e40000u, 0x03000017u, 0x80070001u, 0x90e40001u, 0xa0e4000eu, 0x03000005u,
    0x800f000bu, 0x90000000u, 0xa0e40003u, 0x04000004u, 0x800f000bu, 0x90550000u,
    0xa0e40004u, 0x80e4000bu, 0x04000004u, 0x800f000bu, 0x90aa0000u, 0xa0e40005u,
    0x80e4000bu, 0x03000002u, 0xc00f0000u, 0xa0e40006u, 0x80e4000bu, 0x02000001u,
    0x8007000au, 0xa0e40064u, 0x03000005u, 0x8007000au, 0x80e4000au, 0xa0e40007u,
    0x03000002u, 0x8007000au, 0x80e4000au, 0xa0e40065u, 0x03000002u, 0x80070005u,
    0xa0e4006du, 0x81e40000u, 0x03000008u, 0x80020009u, 0x80e40005u, 0x80e40005u,
    0x02000007u, 0x80020009u, 0x80550009u, 0x03000005u, 0x80070005u, 0x80e40005u,
    0x80550009u, 0x02000006u, 0x80020009u, 0x80550009u, 0x0300000du, 0x80040009u,
    0xa0aa006fu, 0x80550009u, 0x03000005u, 0x80080009u, 0xa0aa006eu, 0x80550009u,
    0x03000002u, 0x80080009u, 0xa055006eu, 0x80ff0009u, 0x04000004u, 0x80080009u,
    0x80ff0009u, 0x80550009u, 0xa000006eu, 0x02000006u, 0x80080009u, 0x80ff0009u,
    0x03000005u, 0x80040009u, 0x80aa0009u, 0x80ff0009u, 0x03000008u, 0x80020009u,
    0x80e40005u, 0xa1e4006cu, 0x03000002u, 0x80080007u, 0xa000006fu, 0xa155006fu,
    0x02000006u, 0x80080007u, 0x80ff0007u, 0x03000002u, 0x80010007u, 0x80550009u,
    0xa155006fu, 0x03000005u, 0x80080007u, 0x80ff0007u, 0x80000007u, 0x03000020u,
    0x80080007u, 0x80ff0007u, 0xa0ff006eu, 0x0300000cu, 0x80020007u, 0xa000006fu,
    0x80550009u, 0x0300000bu, 0x80080007u, 0x80ff0007u, 0x80550007u, 0x0300000cu,
    0x80040007u, 0xa055006fu, 0x80550009u, 0x03000005u, 0x80080007u, 0x80ff0007u,
    0x80aa0007u, 0x03000005u, 0x80040009u, 0x80aa0009u, 0x80ff0007u, 0x03000008u,
    0x80010009u, 0x80e40001u, 0x80e40005u, 0x02010029u, 0x80000009u, 0xa0000000u,
    0x03000005u, 0x80070008u, 0x80000009u, 0x90e40002u, 0x03000005u, 0x80070008u,
    0x80e40008u, 0xa0e4006au, 0x04000004u, 0x8007000au, 0x80e40008u, 0x80aa0009u,
    0x80e4000au, 0x0000002bu, 0x03000005u, 0x80070007u, 0xa0e40064u, 0x80aa0009u,
    0x04000004u, 0x8007000au, 0x80e40007u, 0xa0e40069u, 0x80e4000au, 0x02000001u,
    0xd0070000u, 0x80e4000au, 0x02000001u, 0xd0080000u, 0x90ff0002u, 0x02000001u,
    0xe0010000u, 0xa0e40000u, 0x0000ffffu,
};

/* ps_2_0：-ff2 方向光、点光源、聚光灯、多光源四项共用的纹理阶段 0 =
 * SELECTARG1(DIFFUSE)（30 令牌）：
 * texld_pp r1, t0, s0；mov_sat_pp r5.xyz, v0；mov_sat_pp r5.w, r1；
 * mov_pp r1, r5；mov_pp oC0, r1。 */
static const uint32_t g_rt_ff_ps_diffuse[] = {
    0xffff0200u, 0x0002fffeu, 0x54584554u, 0x00464624u, 0x0200001fu, 0x80000000u,
    0x900f0000u, 0x0200001fu, 0x80000000u, 0xb00f0000u, 0x0200001fu, 0x90000000u,
    0xa00f0800u, 0x03000042u, 0x802f0001u, 0xb0e40000u, 0xa0e40800u, 0x02000001u,
    0x80370005u, 0x90e40000u, 0x02000001u, 0x80380005u, 0x80e40001u, 0x02000001u,
    0x802f0001u, 0x80e40005u, 0x02000001u, 0x802f0800u, 0x80e40001u, 0x0000ffffu,
};

/*
 * 开发板实收的固定功能着色器：三个架构（arm64、x64、x86）的 d3d9probe -ff
 * 与 -ff2，设备建在本驱动上，运行时交来的 $FF 着色器三个架构完全相同。
 * 每个不同的哈希一项，取 $FF 日志行的原文：类型、版本、令牌数、哈希与前
 * 16 个令牌（日志只写前 16 个令牌，没有整段字节码）。-ff 收到 6 个，-ff2
 * 收到 11 个，漫反射直通 ps 0x55f26264 两个探针都收到。
 */
enum { PROBE_FF = 1u, PROBE_FF2 = 2u };

struct BoardFFSample {
   uint32_t hash;           /* 日志行 hash= */
   uint8_t kind;            /* 日志行 vs / ps */
   uint8_t major;           /* 日志行 version=2.0 */
   uint8_t minor;
   unsigned probes;         /* 收到它的探针 */
   uint32_t tokens;         /* 日志行 tokens=（含 END 令牌） */
   uint32_t first16[16];    /* 日志行 first16= */
};

static const BoardFFSample g_board_ff[] = {
   { 0x53c3fec3u, SHADER_VERTEX, 2, 0, PROBE_FF, 38u,
     { 0xfffe0200u, 0x0002fffeu, 0x54584554u, 0x00464624u, 0x0200001fu, 0x80000000u,
       0x900f0000u, 0x0200001fu, 0x8000000au, 0x900f0001u, 0x0200001fu, 0x80000005u,
       0x900f0002u, 0x03000005u, 0x800f000bu, 0x90000000u } },
   { 0x55f26264u, SHADER_PIXEL, 2, 0, PROBE_FF | PROBE_FF2, 30u,
     { 0xffff0200u, 0x0002fffeu, 0x54584554u, 0x00464624u, 0x0200001fu, 0x80000000u,
       0x900f0000u, 0x0200001fu, 0x80000000u, 0xb00f0000u, 0x0200001fu, 0x90000000u,
       0xa00f0800u, 0x03000042u, 0x802f0001u, 0xb0e40000u } },
   { 0xaab58a25u, SHADER_VERTEX, 2, 0, PROBE_FF, 105u,
     { 0xfffe0200u, 0x0002fffeu, 0x54584554u, 0x00464624u, 0x0200001fu, 0x80000000u,
       0x900f0000u, 0x0200001fu, 0x80000003u, 0x900f0001u, 0x0200001fu, 0x8000000au,
       0x900f0002u, 0x0200001fu, 0x80000005u, 0x900f0003u } },
   { 0x1de6a45fu, SHADER_VERTEX, 2, 0, PROBE_FF, 67u,
     { 0xfffe0200u, 0x0002fffeu, 0x54584554u, 0x00464624u, 0x0200001fu, 0x80000000u,
       0x900f0000u, 0x0200001fu, 0x8000000au, 0x900f0001u, 0x0200001fu, 0x80000005u,
       0x900f0002u, 0x03000005u, 0x800f0000u, 0x90000000u } },
   { 0x7a9badd9u, SHADER_VERTEX, 2, 0, PROBE_FF, 41u,
     { 0xfffe0200u, 0x0002fffeu, 0x54584554u, 0x00464624u, 0x0200001fu, 0x80000000u,
       0x900f0000u, 0x0200001fu, 0x8000000au, 0x900f0001u, 0x0200001fu, 0x80000005u,
       0x900f0002u, 0x03000005u, 0x800f000bu, 0x90000000u } },
   { 0x6e3661e4u, SHADER_PIXEL, 2, 0, PROBE_FF, 57u,
     { 0xffff0200u, 0x0002fffeu, 0x54584554u, 0x00464624u, 0x0200001fu, 0x80000000u,
       0x900f0000u, 0x0200001fu, 0x80000000u, 0xb00f0000u, 0x0200001fu, 0x80000000u,
       0xb00f0001u, 0x0200001fu, 0x90000000u, 0xa00f0800u } },
   { 0x908f9209u, SHADER_VERTEX, 2, 0, PROBE_FF2, 102u,
     { 0xfffe0200u, 0x0002fffeu, 0x54584554u, 0x00464624u, 0x0200001fu, 0x80000000u,
       0x900f0000u, 0x0200001fu, 0x80000003u, 0x900f0001u, 0x0200001fu, 0x8000000au,
       0x900f0002u, 0x03000005u, 0x800f0000u, 0x90000000u } },
   { 0x07f4bcacu, SHADER_VERTEX, 2, 0, PROBE_FF2, 146u,
     { 0xfffe0200u, 0x0002fffeu, 0x54584554u, 0x00464624u, 0x0200001fu, 0x80000000u,
       0x900f0000u, 0x0200001fu, 0x80000003u, 0x900f0001u, 0x0200001fu, 0x8000000au,
       0x900f0002u, 0x03000005u, 0x800f0000u, 0x90000000u } },
   { 0x73e557cau, SHADER_VERTEX, 2, 0, PROBE_FF2, 189u,
     { 0xfffe0200u, 0x0002fffeu, 0x54584554u, 0x00464624u, 0x0200001fu, 0x80000000u,
       0x900f0000u, 0x0200001fu, 0x80000003u, 0x900f0001u, 0x0200001fu, 0x8000000au,
       0x900f0002u, 0x03000005u, 0x800f0000u, 0x90000000u } },
   { 0xf2fc8ecau, SHADER_VERTEX, 2, 0, PROBE_FF2, 325u,
     { 0xfffe0200u, 0x0002fffeu, 0x54584554u, 0x00464624u, 0x0200001fu, 0x80000000u,
       0x900f0000u, 0x0200001fu, 0x80000003u, 0x900f0001u, 0x0200001fu, 0x8000000au,
       0x900f0002u, 0x03000005u, 0x800f0000u, 0x90000000u } },
   { 0x98874471u, SHADER_VERTEX, 2, 0, PROBE_FF2, 138u,
     { 0xfffe0200u, 0x0002fffeu, 0x54584554u, 0x00464624u, 0x0200001fu, 0x80000000u,
       0x900f0000u, 0x0200001fu, 0x80000003u, 0x900f0001u, 0x0200001fu, 0x8000000au,
       0x900f0002u, 0x03000005u, 0x800f0000u, 0x90000000u } },
   { 0x26c9bba2u, SHADER_PIXEL, 2, 0, PROBE_FF2, 40u,
     { 0xffff0200u, 0x0002fffeu, 0x54584554u, 0x00464624u, 0x0200001fu, 0x80000000u,
       0x900f0000u, 0x0200001fu, 0x80000000u, 0x900f0001u, 0x0200001fu, 0x80000000u,
       0xb00f0000u, 0x0200001fu, 0x90000000u, 0xa00f0800u } },
   { 0x6b7340bfu, SHADER_VERTEX, 2, 0, PROBE_FF2, 64u,
     { 0xfffe0200u, 0x0002fffeu, 0x54584554u, 0x00464624u, 0x0200001fu, 0x80000000u,
       0x900f0000u, 0x0200001fu, 0x8000000au, 0x900f0001u, 0x03000005u, 0x800f0000u,
       0x90000000u, 0xa0e4000au, 0x04000004u, 0x800f0000u } },
   { 0x7d87a203u, SHADER_VERTEX, 2, 0, PROBE_FF2, 35u,
     { 0xfffe0200u, 0x0002fffeu, 0x54584554u, 0x00464624u, 0x0200001fu, 0x80000000u,
       0x900f0000u, 0x0200001fu, 0x8000000au, 0x900f0001u, 0x03000005u, 0x800f000bu,
       0x90000000u, 0xa0e40003u, 0x04000004u, 0x800f000bu } },
   { 0x9f52f6c3u, SHADER_VERTEX, 2, 0, PROBE_FF2, 51u,
     { 0xfffe0200u, 0x0002fffeu, 0x54584554u, 0x00464624u, 0x0200001fu, 0x80000000u,
       0x900f0000u, 0x0200001fu, 0x8000000au, 0x900f0001u, 0x0200001fu, 0x80000005u,
       0x900f0002u, 0x03000005u, 0x800f000bu, 0x90000000u } },
   { 0xbe2280bfu, SHADER_PIXEL, 2, 0, PROBE_FF2, 31u,
     { 0xffff0200u, 0x0002fffeu, 0x54584554u, 0x00464624u, 0x0200001fu, 0x80000000u,
       0x900f0000u, 0x0200001fu, 0x80000000u, 0xb00f0000u, 0x0200001fu, 0x90000000u,
       0xa00f0800u, 0x03000042u, 0x802f0001u, 0xb0e40000u } },
};

/* 注释块：TEXT + $FF 两令牌（运行时代转固定功能着色器的开块）。注释
 * 令牌 = D3DSIO_COMMENT(0xFFFE) | (长度 << 16)，长度在高位（与样本自带
 * 的 CTAB 块 0x001efffe 同布局）。 */
static const uint32_t g_ff_comment[] = {
    0x0002fffeu,   /* D3DSIO_COMMENT，长度 2 令牌 */
    0x54584554u,   /* 'TEXT' */
    0x00464624u,   /* '$FF\0' */
};

/* 样本（去掉版本令牌的部分）前加一块注释，构造带 $FF 的版本。 */
static void
PrependFFComment(const uint32_t *tokens, size_t count, uint32_t *out,
                 size_t out_capacity, size_t *out_count)
{
   size_t n = 0;
   out[n++] = tokens[0];
   for (size_t i = 0; i < sizeof(g_ff_comment) / sizeof(g_ff_comment[0]); ++i)
      out[n++] = g_ff_comment[i];
   for (size_t i = 1; i < count && n < out_capacity; ++i)
      out[n++] = tokens[i];
   *out_count = n;
}

static bool
ScanVersion(const uint32_t *tokens, size_t count, uint8_t expect_kind,
            uint8_t expect_major, uint8_t expect_minor)
{
   ShaderVersion v = {};
   if (!ParseShaderVersion(tokens, count, &v))
      return false;
   return v.kind == expect_kind && v.major == expect_major &&
          v.minor == expect_minor;
}

int
main(void)
{
   const size_t vs11_n = sizeof(g_vs_1_1) / sizeof(g_vs_1_1[0]);
   const size_t vs20_n = sizeof(g_vs_2_0) / sizeof(g_vs_2_0[0]);
   const size_t vs30_n = sizeof(g_vs_3_0) / sizeof(g_vs_3_0[0]);
   const size_t ps11_n = sizeof(g_ps_1_1) / sizeof(g_ps_1_1[0]);
   const size_t ps20_n = sizeof(g_ps_2_0) / sizeof(g_ps_2_0[0]);
   const size_t ps30_n = sizeof(g_ps_3_0) / sizeof(g_ps_3_0[0]);

   /* 1. 真实样本的版本解析与扫描：六个版本（vs/ps 1.1、2.0、3.0）各一，
    *    全部解析出类型与版本，且扫描不出不支持的操作码（fxc 出的码都在
    *    翻译器支持范围内）。 */
   CHECK(ScanVersion(g_vs_1_1, vs11_n, SHADER_VERTEX, 1, 1));
   CHECK(ScanVersion(g_vs_2_0, vs20_n, SHADER_VERTEX, 2, 0));
   CHECK(ScanVersion(g_vs_3_0, vs30_n, SHADER_VERTEX, 3, 0));
   CHECK(ScanVersion(g_ps_1_1, ps11_n, SHADER_PIXEL, 1, 1));
   CHECK(ScanVersion(g_ps_2_0, ps20_n, SHADER_PIXEL, 2, 0));
   CHECK(ScanVersion(g_ps_3_0, ps30_n, SHADER_PIXEL, 3, 0));

   const struct {
      const uint32_t *tokens;
      size_t count;
   } samples[] = {
      { g_vs_1_1, vs11_n }, { g_vs_2_0, vs20_n }, { g_vs_3_0, vs30_n },
      { g_ps_1_1, ps11_n }, { g_ps_2_0, ps20_n }, { g_ps_3_0, ps30_n },
   };
   for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
      ShaderVersion v = {};
      CHECK(ParseShaderVersion(samples[i].tokens, samples[i].count, &v));
      uint32_t bad = 0;
      size_t at = 0;
      CHECK(!FindFirstUnsupportedOpcode(samples[i].tokens, samples[i].count,
                                        &v, &bad, &at));
   }

   /* 2. 无效的版本令牌：类型位不是 0xfffe/0xffff、主版本超 3（翻译器只收
    *    3.0 及以下）、空流——都解析失败。 */
   {
      const uint32_t bad_types[] = { 0x00000101u, 0x12340101u, 0xfffd0101u };
      for (size_t i = 0; i < sizeof(bad_types) / sizeof(bad_types[0]); ++i) {
         const uint32_t tok[2] = { bad_types[i], 0x0000ffffu };
         ShaderVersion v = {};
         CHECK(!ParseShaderVersion(tok, 2, &v));
      }
      const uint32_t too_new[2] = { 0xfffe0400u, 0x0000ffffu };
      ShaderVersion v = {};
      CHECK(!ParseShaderVersion(too_new, 2, &v));
      CHECK(!ParseShaderVersion(NULL, 0, &v));
   }

   /* 3. $FF 注释识别：不带注释的真实样本是 false；前加 $FF 注释块是 true；
    *    只有 CTAB（真实样本自带的注释块）不是 $FF。 */
   CHECK(!IsRuntimeFixedFunctionComment(g_vs_2_0, vs20_n));
   CHECK(!IsRuntimeFixedFunctionComment(g_ps_1_1, ps11_n));

   {
      uint32_t buf[128];
      size_t n = 0;
      PrependFFComment(g_vs_2_0, vs20_n, buf, sizeof(buf) / sizeof(buf[0]),
                       &n);
      CHECK(IsRuntimeFixedFunctionComment(buf, n));
      /* 无指令、注释块后直接 END 的最小流也是 true。 */
      uint32_t head[5] = { 0xfffe0200u, g_ff_comment[0], g_ff_comment[1],
                           g_ff_comment[2], 0x0000ffffu };
      CHECK(IsRuntimeFixedFunctionComment(head, 5));
      /* 第二个四字符码不对（TEXT + 非 $FF）不是运行时固定功能。 */
      uint32_t wrong[5] = { 0xfffe0200u, 0x0002fffeu, 0x54584554u,
                            0x00464623u, 0x0000ffffu };
      CHECK(!IsRuntimeFixedFunctionComment(wrong, 5));
      /* 第一个四字符码不对（非 TEXT 开头）同样不是。 */
      uint32_t wrong2[5] = { 0xffff0200u, 0x0002fffeu, 0x42415443u,
                             0x00464624u, 0x0000ffffu };
      CHECK(!IsRuntimeFixedFunctionComment(wrong2, 5));
      /* $FF 注释出现在指令之后（不是紧跟版本令牌的注释块）不算。 */
      uint32_t late[9];
      size_t late_n = 0;
      late[late_n++] = 0xfffe0200u;
      late[late_n++] = 0x0200001fu;   /* DCL（ps/vs 2.0，长度 2） */
      late[late_n++] = 0x80000000u;
      late[late_n++] = 0x900f0000u;
      late[late_n++] = g_ff_comment[0];
      late[late_n++] = g_ff_comment[1];
      late[late_n++] = g_ff_comment[2];
      late[late_n++] = 0x0000ffffu;
      CHECK(!IsRuntimeFixedFunctionComment(late, late_n));
      /* 注释长度字段越界（声称 4 令牌只剩 1 个）与不足 4 令牌的流。 */
      uint32_t over[4] = { 0xfffe0200u, 0x0004fffeu, 0x54584554u,
                           0x00464624u };
      CHECK(!IsRuntimeFixedFunctionComment(over, 4));
      uint32_t short_stream[3] = { 0xfffe0200u, 0x0002fffeu, 0x54584554u };
      CHECK(!IsRuntimeFixedFunctionComment(short_stream, 3));
      CHECK(!IsRuntimeFixedFunctionComment(g_vs_2_0, 2));
      /* 注释块长度为 0（合法）时跳过继续看下一块。 */
      uint32_t zero[6] = { 0xfffe0200u, 0x0000fffeu, g_ff_comment[0],
                           g_ff_comment[1], g_ff_comment[2], 0x0000ffffu };
      CHECK(IsRuntimeFixedFunctionComment(zero, 6));
   }

   /* 3a. 运行时实发的固定功能着色器（电脑上截下的原样字节码）：识别为
    *     $FF、版本 2.0、扫不出不支持的操作码；哈希是 $FF 日志行里写的值，
    *     与开发板上收到的同一着色器相同（第 3c 组核对）。 */
   {
      const size_t vs_n = sizeof(g_rt_ff_vs_spot) / sizeof(g_rt_ff_vs_spot[0]);
      const size_t ps_n =
         sizeof(g_rt_ff_ps_diffuse) / sizeof(g_rt_ff_ps_diffuse[0]);
      CHECK(vs_n == 189u);
      CHECK(ps_n == 30u);
      CHECK(IsRuntimeFixedFunctionComment(g_rt_ff_vs_spot, vs_n));
      CHECK(IsRuntimeFixedFunctionComment(g_rt_ff_ps_diffuse, ps_n));
      CHECK(ScanVersion(g_rt_ff_vs_spot, vs_n, SHADER_VERTEX, 2, 0));
      CHECK(ScanVersion(g_rt_ff_ps_diffuse, ps_n, SHADER_PIXEL, 2, 0));
      ShaderVersion v = {};
      uint32_t bad = 0;
      size_t at = 0;
      CHECK(ParseShaderVersion(g_rt_ff_vs_spot, vs_n, &v));
      CHECK(!FindFirstUnsupportedOpcode(g_rt_ff_vs_spot, vs_n, &v, &bad, &at));
      CHECK(ParseShaderVersion(g_rt_ff_ps_diffuse, ps_n, &v));
      CHECK(!FindFirstUnsupportedOpcode(g_rt_ff_ps_diffuse, ps_n, &v, &bad,
                                        &at));
      CHECK(HashShaderTokens(g_rt_ff_vs_spot, vs_n) == 0x73e557cau);
      CHECK(HashShaderTokens(g_rt_ff_ps_diffuse, ps_n) == 0x55f26264u);
      /* 只截前 4 个令牌（版本 + 注释块）也识别得出：日志行的前 16 个令牌
       * 里就有判据。 */
      CHECK(IsRuntimeFixedFunctionComment(g_rt_ff_vs_spot, 4));
   }

   /* 3c. 开发板实收的 $FF 着色器（每个不同的哈希一项，前 16 个令牌）：
    *     版本令牌解析出日志行写的类型与版本，$FF 注释识别为真；前 16 个
    *     令牌里的指令（DCL、MUL、MAD、TEXLD）都在支持范围内，截断处停，
    *     不误报。哈希两两不同，-ff 6 项、-ff2 11 项。 */
   {
      const size_t board_n = sizeof(g_board_ff) / sizeof(g_board_ff[0]);
      CHECK(board_n == 16u);
      unsigned ff = 0, ff2 = 0, vs = 0, ps = 0;
      for (size_t i = 0; i < board_n; ++i) {
         const BoardFFSample *s = &g_board_ff[i];
         ShaderVersion v = {};
         CHECK(ParseShaderVersion(s->first16, 16, &v));
         CHECK(v.kind == s->kind && v.major == s->major &&
               v.minor == s->minor);
         CHECK(IsRuntimeFixedFunctionComment(s->first16, 16));
         /* 日志行的令牌数都多于 16，前 16 个令牌是截断的流 */
         CHECK(s->tokens > 16u);
         uint32_t bad = 0;
         size_t at = 0;
         CHECK(!FindFirstUnsupportedOpcode(s->first16, 16, &v, &bad, &at));
         for (size_t j = i + 1; j < board_n; ++j)
            CHECK(s->hash != g_board_ff[j].hash);
         ff += (s->probes & PROBE_FF) != 0;
         ff2 += (s->probes & PROBE_FF2) != 0;
         vs += s->kind == SHADER_VERTEX;
         ps += s->kind == SHADER_PIXEL;
      }
      CHECK(ff == 6u && ff2 == 11u);
      CHECK(vs == 12u && ps == 4u);

      /* 电脑上截下的两份样本在开发板上收到同一着色器：整段字节码算出的
       * 哈希等于开发板日志行的 hash=，令牌数与前 16 个令牌逐个相同。 */
      const struct {
         const uint32_t *tokens;
         size_t count;
         uint32_t board_hash;
      } pc[] = {
         { g_rt_ff_vs_spot, sizeof(g_rt_ff_vs_spot) / sizeof(g_rt_ff_vs_spot[0]),
           0x73e557cau },
         { g_rt_ff_ps_diffuse,
           sizeof(g_rt_ff_ps_diffuse) / sizeof(g_rt_ff_ps_diffuse[0]),
           0x55f26264u },
      };
      for (size_t k = 0; k < sizeof(pc) / sizeof(pc[0]); ++k) {
         const BoardFFSample *board = NULL;
         for (size_t i = 0; i < board_n; ++i)
            if (g_board_ff[i].hash == pc[k].board_hash)
               board = &g_board_ff[i];
         CHECK(board != NULL);
         if (!board)
            continue;
         CHECK(HashShaderTokens(pc[k].tokens, pc[k].count) == board->hash);
         CHECK(pc[k].count == board->tokens);
         CHECK(memcmp(pc[k].tokens, board->first16, sizeof(board->first16)) == 0);
      }
      /* 聚光灯 vs 只在 -ff2，漫反射直通 ps 两个探针都收到 */
      CHECK(g_board_ff[8].hash == 0x73e557cau &&
            g_board_ff[8].probes == PROBE_FF2);
      CHECK(g_board_ff[1].hash == 0x55f26264u &&
            g_board_ff[1].probes == (PROBE_FF | PROBE_FF2));
   }

   /* 3b. 字节码哈希（$FF 日志行用它给着色器对号）：空流回 0、零令牌
    *      回 FNV-1a 基数、点名向量按逐 DWORD 手算、同输入稳定、不同输入
    *      不同值。 */
   {
      const uint32_t ff_min[2] = { 0xfffe0200u, 0xfffe0002u };
      CHECK(HashShaderTokens(ff_min, 2) == 0xb4fb66a7u);
      CHECK(HashShaderTokens(NULL, 4) == 0u);
      CHECK(HashShaderTokens(g_vs_1_1, 0) == 0x811c9dc5u);
      CHECK(HashShaderTokens(g_vs_1_1, 4) == 0x6862da09u);
      const uint32_t whole = HashShaderTokens(g_vs_1_1, vs11_n);
      CHECK(HashShaderTokens(g_vs_1_1, vs11_n) == whole);
      CHECK(whole != HashShaderTokens(g_ps_2_0, ps20_n));
      CHECK(whole != HashShaderTokens(g_vs_1_1, vs11_n - 1));
   }

   /* 4. 首个不支持的操作码：
    *    4a. 支持范围内的操作码在别的版本不支持——vs_1_1 / ps_1_1 里的
    *        DP2ADD（90，仅 ps 2.0+）要报出来，且令牌下标对得上；MOV 按
    *        1.x 的参数数走（2 个参数令牌），下一条才是报的点。 */
   {
      uint32_t vs11_dp2add[] = { 0xfffe0101u, 0x0000005au, 0x000f0000u,
                                 0x90e40000u, 0xa0e40000u, 0xa0e40001u,
                                 0x0000ffffu };
      ShaderVersion v = {};
      CHECK(ParseShaderVersion(vs11_dp2add, 7, &v));
      uint32_t bad = 0;
      size_t at = 0;
      CHECK(FindFirstUnsupportedOpcode(vs11_dp2add, 7, &v, &bad, &at));
      CHECK(bad == 90u);
      CHECK(at == 1u);

      uint32_t ps11_mov_then_dp2add[] = { 0xffff0101u, 0x00000001u,
                                          0x000f0000u, 0x1000e400u,
                                          0x0000005au, 0x000f0000u,
                                          0x1000e400u, 0xa0e40000u,
                                          0xa0e40001u, 0xa0e40002u,
                                          0x0000ffffu };
      CHECK(ParseShaderVersion(ps11_mov_then_dp2add, 11, &v));
      CHECK(FindFirstUnsupportedOpcode(ps11_mov_then_dp2add, 11, &v, &bad,
                                       &at));
      CHECK(bad == 90u);
      CHECK(at == 4u);   /* MOV(1) + 2 参数后正好落在下一条 */

      /* TEXLD（66）在 ps_1_1 是支持的（1.0-1.3 行，1 目标 0 源）。 */
      uint32_t ps11_tex[] = { 0xffff0101u, 0x00000042u, 0x800f0000u,
                              0x0000ffffu };
      CHECK(ParseShaderVersion(ps11_tex, 4, &v));
      CHECK(!FindFirstUnsupportedOpcode(ps11_tex, 4, &v, &bad, &at));
   }

   /* 4b. 表外操作码：SDK 枚举的空档 49-63（例 50）与超过 BREAKP(96) 的
    *     未定值（例 200）都报出来。 */
   {
      uint32_t gap[] = { 0xfffe0101u, 0x00000032u, 0x000f0000u,
                         0x0000ffffu };
      ShaderVersion v = {};
      CHECK(ParseShaderVersion(gap, 4, &v));
      uint32_t bad = 0;
      size_t at = 0;
      CHECK(FindFirstUnsupportedOpcode(gap, 4, &v, &bad, &at));
      CHECK(bad == 50u);

      uint32_t beyond[] = { 0xffff0200u, 0x020000c8u, 0x800f0000u,
                            0x80e40000u, 0x0000ffffu };
      CHECK(ParseShaderVersion(beyond, 5, &v));
      CHECK(FindFirstUnsupportedOpcode(beyond, 5, &v, &bad, &at));
      CHECK(bad == 200u);
   }

   /* 4c. PHASE（0xFFFD）：ps_1_4 支持（无参数令牌），ps_2_0 与 vs_1_1 不
    *     支持，报出 0xFFFD 本身。 */
   {
      ShaderVersion v = {};
      uint32_t ps14_phase[] = { 0xffff0104u, 0x0000fffdu, 0x00000042u,
                                0x800f0000u, 0x0000ffffu };
      CHECK(ParseShaderVersion(ps14_phase, 5, &v));
      uint32_t bad = 0;
      size_t at = 0;
      CHECK(!FindFirstUnsupportedOpcode(ps14_phase, 5, &v, &bad, &at));

      uint32_t ps20_phase[] = { 0xffff0200u, 0x0000fffdu, 0x0000ffffu };
      CHECK(ParseShaderVersion(ps20_phase, 3, &v));
      CHECK(FindFirstUnsupportedOpcode(ps20_phase, 3, &v, &bad, &at));
      CHECK(bad == 0xfffdu);
      CHECK(at == 1u);

      uint32_t vs11_phase[] = { 0xfffe0101u, 0x0000fffdu, 0x0000ffffu };
      CHECK(ParseShaderVersion(vs11_phase, 3, &v));
      CHECK(FindFirstUnsupportedOpcode(vs11_phase, 3, &v, &bad, &at));
      CHECK(bad == 0xfffdu);
   }

   /* 4d. SM2+ 的长度字段：fxc 样本整条走得通（第 1 组已验）；带参操作码
    *     （MOV）长度字段为 0 的流走不下去，停而不误报。 */
   {
      ShaderVersion v = {};
      uint32_t zero_len[] = { 0xfffe0200u, 0x00000001u, 0x0000ffffu };
      CHECK(ParseShaderVersion(zero_len, 3, &v));
      uint32_t bad = 0;
      size_t at = 0;
      CHECK(!FindFirstUnsupportedOpcode(zero_len, 3, &v, &bad, &at));
      /* 长度字段声称的令牌数超出流（截断）同样停。 */
      uint32_t truncated[] = { 0xfffe0200u, 0x05000009u, 0x0000ffffu };
      CHECK(ParseShaderVersion(truncated, 3, &v));
      CHECK(!FindFirstUnsupportedOpcode(truncated, 3, &v, &bad, &at));
   }

   /* 4f. 无参流控指令的长度字段就是 0：fxc 实测 ps_3_0（[branch] 分支采样，
    *     编译命令 fxc /T ps_3_0 /E main /Fhps_br.h ps_br.hlsl）的
    *     else=0x0000002a、endif=0x0000002b（令牌解码）。指令段按原样取自该样本；首个不支持的操作码落
    *     在 ELSE/ENDIF 之后（收尾的 cmp 换成表外操作码 200）也要报出来，
    *     不能停成 none；换回真实收尾整条走得通、不误报。 */
   {
      ShaderVersion v = {};
      uint32_t branch[] = {
         0xffff0300u,                             /* 版本 ps_3_0 */
         0x02000029u, 0xa0000000u, 0x90000001u,   /* if_lt c0.x, v1.x */
         0x03000042u, 0x800f0001u, 0x90e40000u,
         0xa0e40800u,                             /* texld r1, v0, s0 */
         0x0000002au,                             /* else，长度 0（实测） */
         0x02000001u, 0x800f0001u, 0x80e40000u,   /* mov r1, c0.y */
         0x0000002bu,                             /* endif，长度 0（实测） */
         0x020000c8u, 0x800f0000u, 0x80e40000u,   /* 表外操作码 200 */
         0x0000ffffu,
      };
      const size_t branch_n = sizeof(branch) / sizeof(branch[0]);
      CHECK(ParseShaderVersion(branch, branch_n, &v));
      uint32_t bad = 0;
      size_t at = 0;
      CHECK(FindFirstUnsupportedOpcode(branch, branch_n, &v, &bad, &at));
      CHECK(bad == 200u);
      CHECK(at == 13u);

      uint32_t branch_ok[] = {
         0xffff0300u,
         0x02000029u, 0xa0000000u, 0x90000001u,
         0x03000042u, 0x800f0001u, 0x90e40000u, 0xa0e40800u,
         0x0000002au,
         0x02000001u, 0x800f0001u, 0x80e40000u,
         0x0000002bu,
         0x04000058u, 0x800f0800u, 0x80000000u, 0x90e40001u, 0x80e40001u,
         0x0000ffffu,                             /* cmp oC0, r0.x, v1, r1 */
      };
      const size_t ok_n = sizeof(branch_ok) / sizeof(branch_ok[0]);
      CHECK(ParseShaderVersion(branch_ok, ok_n, &v));
      CHECK(!FindFirstUnsupportedOpcode(branch_ok, ok_n, &v, &bad, &at));
   }

   /* 4e. SDK 的未定取值：全 0 令牌（opcode 0 = NOP，支持）、全 1 令牌
    *    （低位 0xFFFF 按操作码算，表外报出来）、无效版本令牌起头的流（解析不出版本，
    *    不扫）。 */
   {
      ShaderVersion v = {};
      uint32_t zeros[] = { 0xfffe0101u, 0x00000000u, 0x00000000u,
                           0x0000ffffu };
      CHECK(ParseShaderVersion(zeros, 4, &v));
      uint32_t bad = 0;
      size_t at = 0;
      CHECK(!FindFirstUnsupportedOpcode(zeros, 4, &v, &bad, &at));

      uint32_t ones[] = { 0xfffe0101u, 0xffffffffu, 0xffffffffu };
      CHECK(ParseShaderVersion(ones, 3, &v));
      CHECK(FindFirstUnsupportedOpcode(ones, 3, &v, &bad, &at));
      CHECK(bad == 0xffffu);
      CHECK(at == 1u);

      uint32_t badver[] = { 0x00000000u, 0x00000000u };
      CHECK(!ParseShaderVersion(badver, 2, &v));
      CHECK(!FindFirstUnsupportedOpcode(badver, 2, &v, &bad, &at));
      CHECK(!FindFirstUnsupportedOpcode(NULL, 0, &v, &bad, &at));
   }

   /* 5. 操作码支持表的行完整性：版本段有序、参数数有界；任一行的版本段
    *    两端用 LookupOpcode 都查得到（一码多行时并集覆盖）。 */
   for (size_t i = 0; i < ShaderOpcodeCount; ++i) {
      const ShaderOpcodeInfo *row = &ShaderOpcodeTable[i];
      CHECK(row->opcode <= 96u);
      CHECK(row->vs_lo <= row->vs_hi);
      CHECK(row->ps_lo <= row->ps_hi);
      CHECK((unsigned)(row->dst) + row->src + row->extra <= 8u);
      const uint16_t vmid = (uint16_t)((row->vs_lo + row->vs_hi) / 2);
      const uint16_t pmid = (uint16_t)((row->ps_lo + row->ps_hi) / 2);
      CHECK(LookupOpcode(row->opcode, SHADER_VERTEX, row->vs_lo) != NULL);
      CHECK(LookupOpcode(row->opcode, SHADER_VERTEX, vmid) != NULL);
      CHECK(LookupOpcode(row->opcode, SHADER_PIXEL, row->ps_lo) != NULL);
      CHECK(LookupOpcode(row->opcode, SHADER_PIXEL, pmid) != NULL);
   }
   CHECK(ShaderOpcodeCount == 86u);
   /* 版本段不盖住的查询要落空：LIT（16）在像素里只有 0.0 一段，ps_1_1 查
    * 不到；BREAK（44）vs 从 2.1 起，vs_1_1 查不到。 */
   CHECK(LookupOpcode(16, SHADER_PIXEL, 0x0101u) == NULL);
   CHECK(LookupOpcode(44, SHADER_VERTEX, 0x0101u) == NULL);
   CHECK(LookupOpcode(44, SHADER_VERTEX, 0x0201u) != NULL);

   /* 6. 名字表：抽查首尾、TEX、DP2ADD 与空档（49-63、表外）。 */
   {
      static const struct {
         uint32_t opcode;
         const char *name;
      } names[] = {
         { 0, "NOP" }, { 1, "MOV" }, { 31, "DCL" }, { 48, "DEFI" },
         { 64, "TEXCOORD" }, { 66, "TEX" }, { 81, "DEF" }, { 90, "DP2ADD" },
         { 95, "TEXLDL" }, { 96, "BREAKP" },
      };
      for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
         CHECK(strcmp(OpcodeName(names[i].opcode), names[i].name) == 0);
      CHECK(OpcodeName(49) == NULL);
      CHECK(OpcodeName(63) == NULL);
      CHECK(OpcodeName(97) == NULL);
   }

   if (g_failures) {
      fprintf(stderr, "d3d9shaderscan_test: %d check(s) failed\n",
              g_failures);
      return 1;
   }
   printf("d3d9shaderscan_test: PASS (%u opcode rows, 6 fxc + 2 runtime "
          "fixed-function shader samples, %u board $FF samples)\n",
          (unsigned)ShaderOpcodeCount,
          (unsigned)(sizeof(g_board_ff) / sizeof(g_board_ff[0])));
   return 0;
}
