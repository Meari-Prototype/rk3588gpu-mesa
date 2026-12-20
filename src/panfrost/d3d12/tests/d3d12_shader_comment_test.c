/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 着色器注释的单测（pfnRetrieveShaderComment，模块文档
 * rk3588gpu-win/docs/d3d12/integration/capture-replay/ 与
 * docs/d3d12/gfx-pipelines/graphics-pso/）。
 *
 * 被测代码在 d3d12_shader_comment.c 与 d3d12_pipeline_area.c 的装表一处。用例：
 *   1. 两次调用约定：pBuffer 为空回 S_OK 并写所需字符数；容量 1 与 264 回
 *      HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER)（0x8007007A）、写回所需数、
 *      缓冲不动；容量 265 写出、末尾是 0。
 *   2. 计算管线状态 0x0000011FCA650000：一段 compute、散列 0x1122334455667788、
 *      三项统计、无反汇编。所需字符数 265，文本逐字与 calc_expect.py 第 D 节的
 *      compute 一行相同。
 *   3. 图形管线状态 0x0000011FCA651000：vertex 带反汇编 NOP/RET、fragment 不带。
 *      所需字符数 318，文本逐字相同。
 *   4. 开发板实测的内部图形管线（参数见 docs/d3d12/gfx-pipelines/
 *      graphics-pso/testing.md：只有顶点段、点拓扑、没有渲染目标、缺省三种
 *      状态）：注释首行是 graphics、段数是 1、散列取开发板实测的
 *      ShaderCodeHash 前 8 字节 0xd4d971d33763af7a。
 *   5. 三种拒绝（Count 为空、管线状态句柄为空、句柄不是建成的对象）各回
 *      E_INVALIDARG，原因行各一行；重复调用只计数。
 *   6. RK_D3D12_SHADER_ASM 只认恰好 "1"；快照的置位与清位。
 *
 * 输入说明：两块管线状态的私有内存按 DDI 日志里的地址 0x0000011FCA650000 与
 * 0x0000011FCA651000 用 VirtualAlloc 固定映射，因此期望文本里的地址逐字相同；
 * 两个管线状态的段散列、统计与反汇编由假后端按段散列交回（与 calc_expect 第 D 节
 * 的输入相同）。计算着色器取语料 cs_empty、图形取 gfx_vs_position 与 gfx_ps_constant；
 * ShaderCodeHash 的前 8 字节按期望的散列填。真后端（PanVK）的可执行文件统计与
 * 反汇编在开发板上验证，电脑上的用例只经假后端。
 *
 * 日志走输出钩子（d3d12_log_set_sink），不写日志文件。
 * 文档：D12-INTG
 */

#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_dxil_program.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_pipeline_gfx.h"
#include "d3d12_root_signature.h"
#include "d3d12_shader.h"
#include "d3d12_shader_comment.h"
#include "d3d12_state_objects.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* ---- 日志收集器 ------------------------------------------------------------ */

static char sink_buf[64 * 1024];
static size_t sink_len;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
}

static void
reset_log(void)
{
   d3d12_log_reset_for_test();
   sink_len = 0;
   sink_buf[0] = '\0';
}

static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int n = 0;
   size_t len = strlen(sub);

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += len;
   }
   return n;
}

/* ---- 设备与固定地址的私有内存 ---------------------------------------------- */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;

/* 两块管线状态与开发板实测那一份的地址：与 calc_expect 第 D 节相同。 */
#define COMMENT_PSO_KIND_COMPUTE_ADDRESS 0x0000011FCA650000ull
#define COMMENT_PSO_GRAPHICS_ADDRESS 0x0000011FCA651000ull
#define COMMENT_PSO_BOARD_ADDRESS 0x0000011FCA658000ull
#define COMMENT_PSO_RESERVE_SIZE 0x20000ull
/* 图形管线状态的对象比计算对象大（十五份视图实例化变体与摘要）；开发板那一份放在
 * 0x658000，两块之间留出 0x7000 字节。 */
#define COMMENT_PSO_GRAPHICS_MAX_SIZE 0x7000ull

static void *pso_pages;

static _Alignas(16) unsigned char rs_mem[4096];
static _Alignas(8) unsigned char shader_compute[4096];
static _Alignas(8) unsigned char shader_vertex[8192];
static _Alignas(8) unsigned char shader_pixel[8192];
static _Alignas(8) unsigned char shader_board_vertex[8192];
static _Alignas(16) unsigned char blend_mem[1024];
static _Alignas(16) unsigned char depth_stencil_mem[1024];
static _Alignas(16) unsigned char rasterizer_mem[1024];

/* 开发板实测的内部图形管线的顶点输出签名：一个 SV_Position（系统值 1、寄存器 0、
 * 掩码 0xf）。 */
static D3D12DDIARG_SIGNATURE_ENTRY_0012 board_vs_out[1];

static D3D12DDI_HDEVICE
device_handle(void)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = &dev_mem;
   return h;
}

static unsigned
live_shaders(void)
{
   struct d3d12_device_live_counts counts;

   d3d12_device_live_objects(&dev_mem, &counts);
   return counts.shaders;
}

static unsigned
live_pipeline_states(void)
{
   struct d3d12_device_live_counts counts;

   d3d12_device_live_objects(&dev_mem, &counts);
   return counts.pipeline_states;
}

static void
create_device(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter;

   memset(&dev_mem, 0, sizeof(dev_mem));
   d3d12_fake_rt_init(&rt);
   d3d12_fake_backend_install();
   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = &rt;
   args.Interface = 0xC0050; /* 开发板实测 */
   args.Version = 0x6E0000;  /* 开发板实测 */
   args.pKTCallbacks = &rt.kt_cbs;
   args.hDrvDevice.pDrvPrivate = &dev_mem;
   args.p12UMCallbacks_0062 = &rt.um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   memset(&hAdapter, 0, sizeof(hAdapter));
   hAdapter.pDrvPrivate = (void *)0x55667788;
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
}

/* 开发板实测的空根签名：1.2 版、0 个参数、0 个静态采样器、Flags=0、NodeMask=1。 */
static D3D12DDI_HROOTSIGNATURE
create_root_signature(void)
{
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDI_HROOTSIGNATURE h;
   SIZE_T size;

   memset(&desc, 0, sizeof(desc));
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &desc;
   args.NodeMask = 1;
   size = d3d12_root_signature_calc_private_size(device_handle(), &args);
   CHECK(size > 0 && size <= sizeof(rs_mem));
   memset(rs_mem, 0, sizeof(rs_mem));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = rs_mem;
   CHECK(d3d12_root_signature_create(device_handle(), &args, h) == S_OK);
   return h;
}

/* ShaderCodeHash 的前 8 字节按期望的 64 位散列填（散列按字节次序拼，首字节是
 * 最高 8 位），其余 8 字节填 0x5a。 */
static void
fill_shader_hash(D3D12DDI_SHADERCACHE_HASH *hash, uint64_t value)
{
   unsigned i;

   memset(hash->Hash, 0x5a, sizeof(hash->Hash));
   for (i = 0; i < 8; i++)
      hash->Hash[i] = (BYTE)(value >> (56 - 8 * i));
}

/* 建一个着色器对象。输入输出两组签名由调用方给；kind 是程序头的种类（1 顶点、
 * 2 像素、5 计算）。 */
static int
create_shader(unsigned kind, const struct d3d12_dxil_corpus_entry *entry,
              unsigned char *memory, size_t memory_size,
              D3D12DDI_HROOTSIGNATURE hRootSignature,
              const D3D12DDIARG_STAGE_IO_SIGNATURES *sig,
              D3D12DDI_SHADERCACHE_HASH hash, D3D12DDI_HSHADER *out)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDI_HSHADER hShader;
   SIZE_T size;
   int errors_before = d3d12_fake_rt_error_count(&rt);

   memset(&args, 0, sizeof(args));
   args.hRootSignature = hRootSignature;
   args.pShaderCode = (const UINT *)entry->code;
   args.IOSignatures.Standard = sig;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.LibraryReference.PipelineIndex = 0;
   args.ShaderCodeHash = hash;

   size = d3d12_shader_calc_private_size(device_handle(), &args);
   if (size == 0 || size > memory_size) {
      CHECK(0);
      return 0;
   }
   memset(memory, 0, memory_size);
   memset(&hShader, 0, sizeof(hShader));
   hShader.pDrvPrivate = memory;
   if (kind == D3D12_DXIL_SHADER_VERTEX)
      d3d12_shader_create_vertex(device_handle(), &args, hShader);
   else if (kind == D3D12_DXIL_SHADER_PIXEL)
      d3d12_shader_create_pixel(device_handle(), &args, hShader);
   else
      d3d12_shader_create_compute(device_handle(), &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == errors_before);
   if (out != NULL)
      *out = hShader;
   return 1;
}

/* ---- 三种 D3D12 缺省状态 --------------------------------------------------- */

static D3D12DDI_HBLENDSTATE
create_blend_state(void)
{
   D3D12DDI_BLEND_DESC_0010 desc;
   D3D12DDI_HBLENDSTATE h;
   unsigned i;

   memset(&desc, 0, sizeof(desc));
   for (i = 0; i < D3D12DDI_SIMULTANEOUS_RENDER_TARGET_COUNT; i++) {
      desc.RenderTarget[i].SrcBlend = 2;
      desc.RenderTarget[i].DestBlend = 1;
      desc.RenderTarget[i].BlendOp = 1;
      desc.RenderTarget[i].SrcBlendAlpha = 2;
      desc.RenderTarget[i].DestBlendAlpha = 1;
      desc.RenderTarget[i].BlendOpAlpha = 1;
      desc.RenderTarget[i].LogicOp = 4;
      desc.RenderTarget[i].RenderTargetWriteMask = 0xf;
   }
   memset(blend_mem, 0, sizeof(blend_mem));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = blend_mem;
   CHECK(d3d12_blend_state_calc_private_size(device_handle(), &desc) > 0);
   d3d12_blend_state_create(device_handle(), &desc, h);
   return h;
}

static D3D12DDI_HDEPTHSTENCILSTATE
create_depth_stencil_state(void)
{
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc;
   D3D12DDI_HDEPTHSTENCILSTATE h;

   memset(&desc, 0, sizeof(desc));
   desc.DepthEnable = 1;
   desc.DepthWriteMask = 1;
   desc.DepthFunc = 2;
   desc.FrontFaceStencilReadMask = 0xff;
   desc.FrontFaceStencilWriteMask = 0xff;
   desc.FrontFace.StencilFailOp = 1;
   desc.FrontFace.StencilDepthFailOp = 1;
   desc.FrontFace.StencilPassOp = 1;
   desc.FrontFace.StencilFunc = 8;
   desc.BackFace.StencilFailOp = 1;
   desc.BackFace.StencilDepthFailOp = 1;
   desc.BackFace.StencilPassOp = 1;
   desc.BackFace.StencilFunc = 8;
   desc.BackFaceStencilReadMask = 0xff;
   desc.BackFaceStencilWriteMask = 0xff;
   memset(depth_stencil_mem, 0, sizeof(depth_stencil_mem));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = depth_stencil_mem;
   CHECK(d3d12_depth_stencil_state_calc_private_size(device_handle(), &desc) >
         0);
   d3d12_depth_stencil_state_create(device_handle(), &desc, h);
   return h;
}

static D3D12DDI_HRASTERIZERSTATE
create_rasterizer_state(void)
{
   D3D12DDI_RASTERIZER_DESC_0102 desc;
   D3D12DDI_HRASTERIZERSTATE h;

   memset(&desc, 0, sizeof(desc));
   desc.FillMode = 3;
   desc.CullMode = 3;
   desc.DepthClipEnable = 1;
   desc.LineRasterizationMode = 0;
   memset(rasterizer_mem, 0, sizeof(rasterizer_mem));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = rasterizer_mem;
   CHECK(d3d12_rasterizer_state_calc_private_size(device_handle(), &desc) > 0);
   d3d12_rasterizer_state_create(device_handle(), &desc, h);
   return h;
}

/* ---- 建两条管线状态 -------------------------------------------------------- */

/* 开发板实测的计算管线状态参数（d3d12_pipeline_test.c 的 board_args 同一份）。 */
static D3D12DDIARG_CREATE_PIPELINE_STATE_0099
compute_args(D3D12DDI_HSHADER hShader, D3D12DDI_HROOTSIGNATURE hRootSignature)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;

   memset(&args, 0, sizeof(args));
   args.hComputeShader = hShader;
   args.hRootSignature = hRootSignature;
   args.SampleMask = 0xffffffff; /* 开发板实测 */
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1; /* 开发板实测 */
   args.NodeMask = 0x1;       /* 开发板实测 */
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   return args;
}

/* 开发板实测的内部图形管线参数（docs/d3d12/gfx-pipelines/graphics-pso/
 * testing.md）：只有顶点着色器、三种缺省状态、点拓扑、没有渲染目标、
 * SampleMask=0、NodeMask=1。 */
static D3D12DDIARG_CREATE_PIPELINE_STATE_0099
graphics_args(D3D12DDI_HSHADER hVertexShader, D3D12DDI_HSHADER hPixelShader,
              D3D12DDI_HROOTSIGNATURE hRootSignature,
              D3D12DDI_HBLENDSTATE hBlend,
              D3D12DDI_HRASTERIZERSTATE hRaster,
              D3D12DDI_HDEPTHSTENCILSTATE hDepthStencil)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;

   memset(&args, 0, sizeof(args));
   args.hVertexShader = hVertexShader;
   args.hPixelShader = hPixelShader;
   args.hRootSignature = hRootSignature;
   args.hBlendState = hBlend;
   args.SampleMask = 0;
   args.hRasterizerState = hRaster;
   args.hDepthStencilState = hDepthStencil;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT;
   args.NumRenderTargets = 0;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.SampleDesc.Quality = 0;
   args.NodeMask = 0x1;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   return args;
}

/* 在给定地址的固定映射内存上建一条管线状态：私有内存按结构性大小清零，句柄的
 * pDrvPrivate 就是这块地址，因此注释里的地址与 calc_expect 的期望值相同。 */
static D3D12DDI_HPIPELINESTATE
create_pipeline_at(uint64_t address, uint64_t max_size,
                   const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args)
{
   D3D12DDI_HPIPELINESTATE h;
   D3D12DDI_HRTPIPELINESTATE hRT;
   SIZE_T size = d3d12_pipeline_calc_private_size(device_handle(), args);
   void *memory = (void *)(uintptr_t)address;

   CHECK(size > 0 && (uint64_t)size <= max_size);
   CHECK(address >= (uint64_t)(uintptr_t)pso_pages &&
         address + (uint64_t)size <=
            (uint64_t)(uintptr_t)pso_pages + COMMENT_PSO_RESERVE_SIZE);
   memset(memory, 0, size);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = memory;
   memset(&hRT, 0, sizeof(hRT));
   hRT.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(device_handle(), args, h, hRT) == S_OK);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   return h;
}

/* ---- 期望文本（calc_expect.py 第 D 节） ------------------------------------- */

static const char expected_compute[] =
   "rk3588gpu D3D12 shader comment: compute pipeline state "
   "0x0000011fca650000\r\n"
   "[compute] hash 0x1122334455667788\r\n"
   "  Instruction count: 42\r\n"
   "  Thread count: 64\r\n"
   "  Spill count: 0\r\n"
   "  assembly: not captured (set RK_D3D12_SHADER_ASM=1 before the pipeline "
   "state is created)\r\n";

static const char expected_graphics[] =
   "rk3588gpu D3D12 shader comment: graphics pipeline state "
   "0x0000011fca651000\r\n"
   "[vertex] hash 0x0123456789abcdef\r\n"
   "  Instruction count: 17\r\n"
   "  assembly:\r\n"
   "    NOP\r\n"
   "    RET\r\n"
   "[fragment] hash 0x0fedcba987654321\r\n"
   "  Instruction count: 9\r\n"
   "  assembly: not captured (set RK_D3D12_SHADER_ASM=1 before the pipeline "
   "state is created)\r\n";

/* 假后端按段散列交回的统计与反汇编。 */
static const struct d3d12_fake_backend_comment_stat compute_stats[] = {
   { "Instruction count", "42" },
   { "Thread count", "64" },
   { "Spill count", "0" },
};
static const struct d3d12_fake_backend_comment_stat vertex_stats[] = {
   { "Instruction count", "17" },
};
static const struct d3d12_fake_backend_comment_stat fragment_stats[] = {
   { "Instruction count", "9" },
};
static const struct d3d12_fake_backend_comment_stat board_stats[] = {
   { "Instruction count", "42" },
};
static const struct d3d12_fake_backend_comment_stage comment_config[] = {
   { 0x1122334455667788ull, 3, compute_stats, NULL },
   { 0x0123456789abcdefull, 1, vertex_stats, "NOP\nRET" },
   { 0x0fedcba987654321ull, 1, fragment_stats, NULL },
   /* 计算管线与图形管线的散列各取开发板实测值，见
    * docs/d3d12/shaders/compute-pso/testing.md 与
    * docs/d3d12/gfx-pipelines/graphics-pso/testing.md。 */
   { 0x29a4312707fb6d52ull, 1, board_stats, NULL },
   { 0xd4d971d33763af7aull, 1, board_stats, NULL },
};

/* 开发板上实测的内部图形管线的 ShaderCodeHash（来源见
 * docs/d3d12/gfx-pipelines/graphics-pso/testing.md）。 */
static const unsigned char board_hash[16] = {
   0xd4, 0xd9, 0x71, 0xd3, 0x37, 0x63, 0xaf, 0x7a,
   0x23, 0x54, 0xfa, 0x0e, 0x16, 0x14, 0xdc, 0x04,
};

/* ---- 文本核对 -------------------------------------------------------------- */

static int
wide_equals(const WCHAR *buffer, const char *text)
{
   while (*text != '\0') {
      if (*buffer != (WCHAR)*text)
         return 0;
      buffer++;
      text++;
   }
   return *buffer == 0;
}

/* UTF-16 缓冲里有没有一段 ASCII 文本（不区分大小写；注释与段名都是 ASCII）。 */
static int
wide_contains(const WCHAR *buffer, const char *text)
{
   const WCHAR *p;

   for (p = buffer; *p != 0; p++) {
      const WCHAR *w = p;
      const char *t = text;

      while (*t != '\0' && *w == (WCHAR)*t) {
         w++;
         t++;
      }
      if (*t == '\0')
         return 1;
   }
   return 0;
}

static SIZE_T
retrieve(D3D12DDI_HPIPELINESTATE hPipelineState, WCHAR *buffer, SIZE_T *count)
{
   return d3d12_shader_comment_retrieve(device_handle(), hPipelineState, buffer,
                                        count);
}

/* 两次调用约定：pBuffer 为空取所需数，再按三种容量各调一次。 */
static void
check_two_call(const D3D12DDI_HPIPELINESTATE hPipelineState,
               const char *expected, SIZE_T chars_including_null)
{
   WCHAR buffer[400];
   SIZE_T count;
   HRESULT hr;
   size_t i;

   count = 0xdead;
   hr = retrieve(hPipelineState, NULL, &count);
   CHECK(hr == S_OK);
   CHECK(count == chars_including_null);

   for (i = 0; i < 2; i++) {
      SIZE_T capacity = i == 0 ? 1 : chars_including_null - 1;
      unsigned j;

      memset(buffer, 0x7e, sizeof(buffer));
      count = capacity;
      hr = retrieve(hPipelineState, buffer, &count);
      CHECK(hr == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER));
      CHECK((unsigned long)hr == 0x8007007aul);
      CHECK(count == chars_including_null);
      for (j = 0; j < sizeof(buffer) / sizeof(buffer[0]); j++)
         CHECK(buffer[j] == 0x7e7e);
   }

   memset(buffer, 0x7e, sizeof(buffer));
   count = chars_including_null;
   hr = retrieve(hPipelineState, buffer, &count);
   CHECK(hr == S_OK);
   CHECK(count == chars_including_null);
   CHECK(wide_equals(buffer, expected));
   CHECK(buffer[chars_including_null - 1] == 0);
   /* 多给一格时同样成功，*count 仍是所需数。 */
   count = chars_including_null + 10;
   hr = retrieve(hPipelineState, buffer, &count);
   CHECK(hr == S_OK);
   CHECK(count == chars_including_null);
   CHECK(wide_equals(buffer, expected));
}

/* ---- 1～4. 三条管线状态的注释 --------------------------------------------- */

static void
case_compute(void)
{
   D3D12DDI_HROOTSIGNATURE hRootSignature;
   D3D12DDI_HSHADER hShader;
   D3D12DDI_HSHADER hNone;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_SHADERCACHE_HASH hash;
   const struct d3d12_fake_backend_comment_call *call;

   memset(&hNone, 0, sizeof(hNone));
   reset_log();
   create_device();
   d3d12_fake_backend_set_shader_comment(comment_config,
                                         (unsigned)(sizeof(comment_config) /
                                                    sizeof(comment_config[0])));
   hRootSignature = create_root_signature();

   memset(&sig, 0, sizeof(sig));
   fill_shader_hash(&hash, 0x1122334455667788ull);
   CHECK(create_shader(D3D12_DXIL_SHADER_COMPUTE,
                       &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY],
                       shader_compute, sizeof(shader_compute), hRootSignature,
                       &sig, hash, &hShader));
   args = compute_args(hShader, hRootSignature);
   hPso = create_pipeline_at(COMMENT_PSO_KIND_COMPUTE_ADDRESS, 0x1000, &args);
   CHECK(live_pipeline_states() == 1);

   /* 两次调用约定与计算注释的全文。 */
   check_two_call(hPso, expected_compute,
                  sizeof(expected_compute) - 1 + 1);
   CHECK(sizeof(expected_compute) - 1 + 1 == 265);

   /* 假后端收到一段，段名与散列是前端填的。 */
   CHECK(d3d12_fake_backend_comment_call_count() >= 1);
   call = d3d12_fake_backend_comment_call(
      d3d12_fake_backend_comment_call_count() - 1);
   CHECK(call != NULL && strcmp(call->name, "pipeline:describe") == 0);
   CHECK(call->stage_count == 1);
   CHECK(strcmp(call->stage_names[0], "compute") == 0);
   CHECK(call->stage_hashes[0] == 0x1122334455667788ull);
   CHECK(call->stat_count == 3);
   CHECK(call->assembly_count == 1);

   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   d3d12_shader_destroy(device_handle(), hShader);
   d3d12_root_signature_destroy(device_handle(), hRootSignature);
   CHECK(live_shaders() == 0);
   d3d12_device_destroy(device_handle());
}

static void
case_graphics(void)
{
   D3D12DDI_HROOTSIGNATURE hRootSignature;
   D3D12DDI_HBLENDSTATE hBlend;
   D3D12DDI_HRASTERIZERSTATE hRaster;
   D3D12DDI_HDEPTHSTENCILSTATE hDepthStencil;
   D3D12DDI_HSHADER hVertex, hPixel;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_SHADERCACHE_HASH vertex_hash, fragment_hash;
   const struct d3d12_fake_backend_comment_call *call;

   reset_log();
   create_device();
   d3d12_fake_backend_set_shader_comment(comment_config,
                                         (unsigned)(sizeof(comment_config) /
                                                    sizeof(comment_config[0])));
   hRootSignature = create_root_signature();
   hBlend = create_blend_state();
   hDepthStencil = create_depth_stencil_state();
   hRaster = create_rasterizer_state();

   memset(board_vs_out, 0, sizeof(board_vs_out));
   board_vs_out[0].SystemValue = (D3D10_SB_NAME)1; /* SV_Position */
   board_vs_out[0].Register = 0;
   board_vs_out[0].Mask = 0xf;
   board_vs_out[0].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   board_vs_out[0].MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;

   memset(&sig, 0, sizeof(sig));
   sig.pOutputSignature = board_vs_out;
   sig.NumOutputSignatureEntries = 1;
   fill_shader_hash(&vertex_hash, 0x0123456789abcdefull);
   CHECK(create_shader(D3D12_DXIL_SHADER_VERTEX,
                       &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_vertex, sizeof(shader_vertex), hRootSignature,
                       &sig, vertex_hash, &hVertex));
   memset(&sig, 0, sizeof(sig));
   fill_shader_hash(&fragment_hash, 0x0fedcba987654321ull);
   CHECK(create_shader(D3D12_DXIL_SHADER_PIXEL,
                       &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                       shader_pixel, sizeof(shader_pixel), hRootSignature, &sig,
                       fragment_hash, &hPixel));
   args = graphics_args(hVertex, hPixel, hRootSignature, hBlend, hRaster,
                        hDepthStencil);
   hPso = create_pipeline_at(COMMENT_PSO_GRAPHICS_ADDRESS,
                             COMMENT_PSO_GRAPHICS_MAX_SIZE, &args);
   CHECK(live_pipeline_states() == 1);

   check_two_call(hPso, expected_graphics, sizeof(expected_graphics) - 1 + 1);
   CHECK(sizeof(expected_graphics) - 1 + 1 == 318);

   call = d3d12_fake_backend_comment_call(
      d3d12_fake_backend_comment_call_count() - 1);
   CHECK(call != NULL && call->stage_count == 2);
   CHECK(strcmp(call->stage_names[0], "vertex") == 0);
   CHECK(strcmp(call->stage_names[1], "fragment") == 0);
   CHECK(call->stage_hashes[0] == 0x0123456789abcdefull);
   CHECK(call->stage_hashes[1] == 0x0fedcba987654321ull);
   CHECK(call->stat_count == 2);
   CHECK(call->assembly_count == 2);

   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   d3d12_shader_destroy(device_handle(), hVertex);
   d3d12_shader_destroy(device_handle(), hPixel);
   d3d12_rasterizer_state_destroy(device_handle(), hRaster);
   d3d12_depth_stencil_state_destroy(device_handle(), hDepthStencil);
   d3d12_blend_state_destroy(device_handle(), hBlend);
   d3d12_root_signature_destroy(device_handle(), hRootSignature);
   CHECK(live_shaders() == 0);
   d3d12_device_destroy(device_handle());
}

/* 开发板实测的内部图形管线（参数见 docs/d3d12/gfx-pipelines/graphics-pso/
 * testing.md）：注释首行是 graphics、段数是 1、散列是 ShaderCodeHash 前 8 字节。 */
static void
case_board_pipeline(void)
{
   D3D12DDI_HROOTSIGNATURE hRootSignature;
   D3D12DDI_HBLENDSTATE hBlend;
   D3D12DDI_HRASTERIZERSTATE hRaster;
   D3D12DDI_HDEPTHSTENCILSTATE hDepthStencil;
   D3D12DDI_HSHADER hVertex, hNone;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_SHADERCACHE_HASH hash;
   WCHAR buffer[1024];
   SIZE_T count = sizeof(buffer) / sizeof(buffer[0]);
   int stage_lines;
   HRESULT hr;

   memset(&hNone, 0, sizeof(hNone));
   reset_log();
   create_device();
   d3d12_fake_backend_set_shader_comment(comment_config,
                                         (unsigned)(sizeof(comment_config) /
                                                    sizeof(comment_config[0])));
   hRootSignature = create_root_signature();
   hBlend = create_blend_state();
   hDepthStencil = create_depth_stencil_state();
   hRaster = create_rasterizer_state();

   /* 开发板实测的顶点输出签名（一个 SV_Position）。 */
   memset(board_vs_out, 0, sizeof(board_vs_out));
   board_vs_out[0].SystemValue = (D3D10_SB_NAME)1;
   board_vs_out[0].Register = 0;
   board_vs_out[0].Mask = 0xf;
   board_vs_out[0].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   board_vs_out[0].MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   memset(&sig, 0, sizeof(sig));
   sig.pOutputSignature = board_vs_out;
   sig.NumOutputSignatureEntries = 1;

   memset(&hash, 0, sizeof(hash));
   memcpy(hash.Hash, board_hash, sizeof(board_hash));
   CHECK(create_shader(D3D12_DXIL_SHADER_VERTEX,
                       &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_board_vertex, sizeof(shader_board_vertex),
                       hRootSignature, &sig, hash, &hVertex));
   args = graphics_args(hVertex, hNone, hRootSignature, hBlend, hRaster,
                        hDepthStencil);
   hPso = create_pipeline_at(COMMENT_PSO_BOARD_ADDRESS,
                             COMMENT_PSO_GRAPHICS_MAX_SIZE, &args);
   CHECK(live_pipeline_states() == 1);

   memset(buffer, 0x7e, sizeof(buffer));
   hr = retrieve(hPso, buffer, &count);
   CHECK(hr == S_OK);
   CHECK(count <= sizeof(buffer) / sizeof(buffer[0]));
   CHECK(wide_equals(buffer,
                     "rk3588gpu D3D12 shader comment: graphics pipeline state "
                     "0x0000011fca658000\r\n"
                     "[vertex] hash 0xd4d971d33763af7a\r\n"
                     "  Instruction count: 42\r\n"
                     "  assembly: not captured (set RK_D3D12_SHADER_ASM=1 "
                     "before the pipeline state is created)\r\n"));
   /* 首行是 graphics、段数 1：文本里只有一处 "[" 开头的段节。 */
   CHECK(wide_contains(buffer, "graphics pipeline state"));
   CHECK(wide_contains(buffer, "[vertex]"));
   stage_lines = 0;
   {
      const WCHAR *p = buffer;

      if (p != NULL) {
         for (; *p != 0; p++) {
            if (*p == (WCHAR)'[')
               stage_lines++;
         }
      }
   }
   CHECK(stage_lines == 1);
   CHECK(!wide_contains(buffer, "[fragment]"));

   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   d3d12_shader_destroy(device_handle(), hVertex);
   d3d12_rasterizer_state_destroy(device_handle(), hRaster);
   d3d12_depth_stencil_state_destroy(device_handle(), hDepthStencil);
   d3d12_blend_state_destroy(device_handle(), hBlend);
   d3d12_root_signature_destroy(device_handle(), hRootSignature);
   CHECK(live_shaders() == 0);
   d3d12_device_destroy(device_handle());
}

/* ---- 5. 三种拒绝 ------------------------------------------------------------ */

static void
case_rejections(void)
{
   D3D12DDI_HPIPELINESTATE hNull, hUncreated;
   static _Alignas(16) unsigned char uncreated[256];
   WCHAR buffer[8];
   SIZE_T count;

   reset_log();
   create_device();
   d3d12_fake_backend_set_shader_comment(comment_config,
                                         (unsigned)(sizeof(comment_config) /
                                                    sizeof(comment_config[0])));

   memset(&hNull, 0, sizeof(hNull));
   memset(&hUncreated, 0, sizeof(hUncreated));
   memset(uncreated, 0, sizeof(uncreated));
   hUncreated.pDrvPrivate = uncreated;

   /* Count 为空：每次只写一行原因。 */
   count = 0;
   CHECK(retrieve(hNull, buffer, NULL) == E_INVALIDARG);
   CHECK(retrieve(hNull, buffer, NULL) == E_INVALIDARG);
   CHECK(sink_count("*CharacterCountIncludingNullTerminator is NULL") == 1);

   /* 句柄为空。 */
   count = sizeof(buffer) / sizeof(buffer[0]);
   CHECK(retrieve(hNull, buffer, &count) == E_INVALIDARG);
   CHECK(retrieve(hNull, buffer, &count) == E_INVALIDARG);
   CHECK(sink_count("hPipelineState.pDrvPrivate is NULL") == 1);

   /* 句柄不是建成的管线状态对象（计算与图形两种建成标记都不对）。 */
   count = sizeof(buffer) / sizeof(buffer[0]);
   CHECK(retrieve(hUncreated, buffer, &count) == E_INVALIDARG);
   CHECK(retrieve(hUncreated, buffer, &count) == E_INVALIDARG);
   CHECK(sink_count("the pipeline state is not a created") == 1);
   /* 三类原因各写一行：总共三行拒绝行。 */
   CHECK(sink_count("pfnRetrieveShaderComment: invalid argument") == 3);
   CHECK(sink_count("pfnRetrieveShaderComment: invalid argument: *Character") ==
         1);
   CHECK(sink_count("pfnRetrieveShaderComment: invalid argument: "
                   "hPipelineState") == 1);
   CHECK(sink_count("pfnRetrieveShaderComment: invalid argument: the pipeline "
                   "state") == 1);

   d3d12_device_destroy(device_handle());
}

/* ---- 6. RK_D3D12_SHADER_ASM ---------------------------------------------- */

static void
case_switch(void)
{
   SetEnvironmentVariableA("RK_D3D12_SHADER_ASM", NULL);
   CHECK(!d3d12_shader_comment_read_asm_switch());
   SetEnvironmentVariableA("RK_D3D12_SHADER_ASM", "0");
   CHECK(!d3d12_shader_comment_read_asm_switch());
   SetEnvironmentVariableA("RK_D3D12_SHADER_ASM", "01");
   CHECK(!d3d12_shader_comment_read_asm_switch());
   SetEnvironmentVariableA("RK_D3D12_SHADER_ASM", "1x");
   CHECK(!d3d12_shader_comment_read_asm_switch());
   SetEnvironmentVariableA("RK_D3D12_SHADER_ASM", "1");
   CHECK(d3d12_shader_comment_read_asm_switch());

   d3d12_shader_comment_set_asm_capture(true);
   CHECK(d3d12_shader_comment_asm_capture_enabled());
   d3d12_shader_comment_set_asm_capture(false);
   CHECK(!d3d12_shader_comment_asm_capture_enabled());

   SetEnvironmentVariableA("RK_D3D12_SHADER_ASM", NULL);
}

/* ---- 入口 ------------------------------------------------------------------ */

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);

   /* 固定地址的两页：计算对象在 0x0000011FCA650000，图形对象在
    * 0x0000011FCA651000，开发板实测那一份在 0x0000011FCA658000。三条用例的
    * 期望文本因此与 calc_expect 逐字相同。 */
   pso_pages = VirtualAlloc((void *)(uintptr_t)COMMENT_PSO_KIND_COMPUTE_ADDRESS,
                            COMMENT_PSO_RESERVE_SIZE, MEM_RESERVE | MEM_COMMIT,
                            PAGE_READWRITE);
   CHECK(pso_pages ==
         (void *)(uintptr_t)COMMENT_PSO_KIND_COMPUTE_ADDRESS);

   case_switch();
   if (pso_pages != NULL) {
      case_compute();
      case_graphics();
      case_board_pipeline();
      case_rejections();
      VirtualFree(pso_pages, 0, MEM_RELEASE);
      pso_pages = NULL;
   }

   d3d12_log_set_sink(NULL, NULL);
   d3d12_log_reset_for_test();
   printf("d3d12_shader_comment_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
