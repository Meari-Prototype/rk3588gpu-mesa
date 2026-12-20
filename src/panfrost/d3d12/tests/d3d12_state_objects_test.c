/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 三种状态对象的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定
 * 见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码：d3d12_state_objects.c 与 d3d12_pipeline_area.c（静态库 d3d12umd_fe）。
 * 用例：
 *   1. 对照 DDI：0010、0095、0102 三份描述结构与渲染目标混合结构的字段次序与
 *      大小，枚举的取值域，九个入口赋给 DDI 的函数指针类型；按区填表换成
 *      十七项，几何、外壳、域三种入口不动。
 *   2. 三种状态对象各建一次缺省描述：私有内存的大小、描述副本逐字段相同、
 *      建成行原文、不引用运行时的描述缓冲、存活计数。
 *   3. 混合的八个渲染目标总是逐项写出；IndependentBlendEnable=0 时另写一句
 *      RT[1..7] 被复用的说明。
 *   4. 描述为空：建立入口经 pfnSetErrorCb 报告 E_INVALIDARG，私有内存一个字节
 *      也不写；各枚举取表外或未定的值时照样建成、不报告错误，描述副本与输入
 *      相同（开发板实测运行时对报告的错误移除设备，取值规则在翻译模块里）。
 *   5. 三种对象的 LibraryReference.hLibrary 非空：照样建成，原值留在副本里。
 *   6. 计数：每种建 2 个、拆 1 个再拆 1 个；销毁未建成的对象只写原因。
 *
 * 输入说明：开发板上三种状态对象都是桩，描述取值
 * 没有记下。缺省描述按 SDK 头 d3d12.h 的 D3D12_DEFAULT 取值原样写进用例，属
 * 限制：按 SDK 头枚举的取值，尚无开发板实测。D3D12DDI 的枚举取值与 SDK 的对应关系在
 * 用例 1 里逐项核对。
 * 文档：D12-PSO-STOBJ
 */

#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_shader.h"
#include "d3d12_state_objects.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

#define N_ELEMENTS(a) (sizeof(a) / sizeof((a)[0]))

/* 日志收集器：每行原样存进线性缓冲，含前缀与行尾换行。 */
static char sink_buf[128 * 1024];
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
sink_reset(void)
{
   sink_len = 0;
   sink_buf[0] = '\0';
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

/* 模拟的运行时与就地构造的设备对象：设备只用 hRTDevice 与 um_callbacks，
 * 状态对象模块不碰后端表。 */
static struct d3d12_fake_rt rt;
static struct d3d12_device dev;

/* 对象的私有内存：运行时给的缓冲，8 字节对齐。每种对象两块，用于计数用例。 */
static _Alignas(8) unsigned char blend_mem[2][512];
static _Alignas(8) unsigned char depth_mem[2][512];
static _Alignas(8) unsigned char raster_mem[2][512];

static D3D12DDI_HDEVICE
device_handle(void)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = &dev;
   return h;
}

/* 每个用例前重置：设备对象只填状态对象模块读的两项，日志计数与输出钩子重置。 */
static void
setup(void)
{
   memset(&dev, 0, sizeof(dev));
   d3d12_fake_rt_init(&rt);
   dev.hRTDevice.handle = &rt;
   dev.um_callbacks = rt.um_cbs;
   d3d12_log_reset_for_test();
   d3d12_log_set_sink(sink_collect, NULL);
   sink_reset();
   memset(blend_mem, 0xcd, sizeof(blend_mem));
   memset(depth_mem, 0xcd, sizeof(depth_mem));
   memset(raster_mem, 0xcd, sizeof(raster_mem));
}

static struct d3d12_device_live_counts
live_counts(void)
{
   struct d3d12_device_live_counts counts;

   d3d12_device_live_objects(&dev, &counts);
   return counts;
}

static D3D12DDI_HBLENDSTATE
blend_handle(unsigned index)
{
   D3D12DDI_HBLENDSTATE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = blend_mem[index];
   return h;
}

static D3D12DDI_HDEPTHSTENCILSTATE
depth_handle(unsigned index)
{
   D3D12DDI_HDEPTHSTENCILSTATE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = depth_mem[index];
   return h;
}

static D3D12DDI_HRASTERIZERSTATE
raster_handle(unsigned index)
{
   D3D12DDI_HRASTERIZERSTATE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = raster_mem[index];
   return h;
}

static D3D12DDI_HBLENDSTATE
null_blend_handle(void)
{
   D3D12DDI_HBLENDSTATE h;

   memset(&h, 0, sizeof(h));
   return h;
}

/* ---- 缺省描述（SDK 头 d3d12.h 的 D3D12_DEFAULT 取值，逐项写原值） --------- */

/* 混合：AlphaToCoverageEnable=FALSE、IndependentBlendEnable=FALSE；八个渲染目标
 * 的 SrcBlend=ONE(2)、DestBlend=ZERO(1)、BlendOp=ADD(1)、SrcBlendAlpha=ONE(2)、
 * DestBlendAlpha=ZERO(1)、BlendOpAlpha=ADD(1)、LogicOp=NOOP(4)、
 * RenderTargetWriteMask=ALL(0xf)。 */
static D3D12DDI_BLEND_DESC_0010
default_blend_desc(void)
{
   D3D12DDI_BLEND_DESC_0010 desc;
   unsigned i;

   memset(&desc, 0, sizeof(desc));
   desc.AlphaToCoverageEnable = 0;
   desc.IndependentBlendEnable = 0;
   for (i = 0; i < D3D12DDI_SIMULTANEOUS_RENDER_TARGET_COUNT; i++) {
      desc.RenderTarget[i].BlendEnable = 0;
      desc.RenderTarget[i].LogicOpEnable = 0;
      desc.RenderTarget[i].SrcBlend = 2;
      desc.RenderTarget[i].DestBlend = 1;
      desc.RenderTarget[i].BlendOp = 1;
      desc.RenderTarget[i].SrcBlendAlpha = 2;
      desc.RenderTarget[i].DestBlendAlpha = 1;
      desc.RenderTarget[i].BlendOpAlpha = 1;
      desc.RenderTarget[i].LogicOp = 4;
      desc.RenderTarget[i].RenderTargetWriteMask = 0xf;
   }
   return desc;
}

/* 深度模板：DepthEnable=TRUE、DepthWriteMask=ALL(1)、DepthFunc=LESS(2)、
 * StencilEnable=FALSE、正反面四个掩码都是 0xff、正反面的三个模板运算都是
 * KEEP(1)、StencilFunc=ALWAYS(8)、DepthBoundsTestEnable=FALSE。 */
static D3D12DDI_DEPTH_STENCIL_DESC_0095
default_depth_stencil_desc(void)
{
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc;

   memset(&desc, 0, sizeof(desc));
   desc.DepthEnable = 1;
   desc.DepthWriteMask = 1;
   desc.DepthFunc = 2;
   desc.StencilEnable = 0;
   desc.FrontEnable = 0;
   desc.BackEnable = 0;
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
   desc.DepthBoundsTestEnable = 0;
   desc.BackFaceStencilReadMask = 0xff;
   desc.BackFaceStencilWriteMask = 0xff;
   return desc;
}

/* 光栅化：FillMode=SOLID(3)、CullMode=BACK(3)、FrontCounterClockwise=FALSE、
 * 三个深度偏移项为 0、DepthClipEnable=TRUE、ScissorEnable=FALSE、
 * LineRasterizationMode=ALIASED(0)、ForcedSampleCount=0、
 * ConservativeRasterizationMode=OFF(0)。 */
static D3D12DDI_RASTERIZER_DESC_0102
default_rasterizer_desc(void)
{
   D3D12DDI_RASTERIZER_DESC_0102 desc;

   memset(&desc, 0, sizeof(desc));
   desc.FillMode = 3;
   desc.CullMode = 3;
   desc.FrontCounterClockwise = 0;
   desc.DepthBias = 0.0f;
   desc.DepthBiasClamp = 0.0f;
   desc.SlopeScaledDepthBias = 0.0f;
   desc.DepthClipEnable = 1;
   desc.ScissorEnable = 0;
   desc.LineRasterizationMode = 0;
   desc.ForcedSampleCount = 0;
   desc.ConservativeRasterizationMode = 0;
   return desc;
}

/* ---- 1. 对照 DDI ----------------------------------------------------------- */

/* 按 WDK 头写镜像结构，字段次序与 D3D12DDI 的结构相同，用来核对驱动按名字取用
 * 的偏移与整体大小。镜像与真实结构不一致时单测失败。 */
struct blend_desc_mirror {
   BOOL AlphaToCoverageEnable;
   BOOL IndependentBlendEnable;
   D3D12DDI_RENDER_TARGET_BLEND_DESC
      RenderTarget[D3D12DDI_SIMULTANEOUS_RENDER_TARGET_COUNT];
   D3D12DDI_LIBRARY_REFERENCE_0010 LibraryReference;
};

struct render_target_blend_mirror {
   BOOL BlendEnable;
   BOOL LogicOpEnable;
   D3D12DDI_BLEND SrcBlend;
   D3D12DDI_BLEND DestBlend;
   D3D12DDI_BLEND_OP BlendOp;
   D3D12DDI_BLEND SrcBlendAlpha;
   D3D12DDI_BLEND DestBlendAlpha;
   D3D12DDI_BLEND_OP BlendOpAlpha;
   D3D12DDI_LOGIC_OP LogicOp;
   UINT8 RenderTargetWriteMask;
};

struct depth_stencil_desc_mirror {
   BOOL DepthEnable;
   D3D12DDI_DEPTH_WRITE_MASK DepthWriteMask;
   D3D12DDI_COMPARISON_FUNC DepthFunc;
   BOOL StencilEnable;
   BOOL FrontEnable;
   BOOL BackEnable;
   UINT8 FrontFaceStencilReadMask;
   UINT8 FrontFaceStencilWriteMask;
   D3D12DDI_DEPTH_STENCILOP_DESC FrontFace;
   D3D12DDI_DEPTH_STENCILOP_DESC BackFace;
   D3D12DDI_LIBRARY_REFERENCE_0010 LibraryReference;
   BOOL DepthBoundsTestEnable;
   UINT8 BackFaceStencilReadMask;
   UINT8 BackFaceStencilWriteMask;
};

struct rasterizer_desc_mirror {
   D3D12DDI_FILL_MODE FillMode;
   D3D12DDI_CULL_MODE CullMode;
   BOOL FrontCounterClockwise;
   FLOAT DepthBias;
   FLOAT DepthBiasClamp;
   FLOAT SlopeScaledDepthBias;
   BOOL DepthClipEnable;
   BOOL ScissorEnable;
   D3D12DDI_LINE_RASTERIZATION_MODE LineRasterizationMode;
   UINT ForcedSampleCount;
   D3D12DDI_CONSERVATIVE_RASTERIZATION_MODE ConservativeRasterizationMode;
   D3D12DDI_LIBRARY_REFERENCE_0010 LibraryReference;
};

/* 九个入口的类型与 DDI 原型一致，赋值在编译期核对。 */
static PFND3D12DDI_CALCPRIVATEBLENDSTATESIZE_0010 blend_calc_entry =
   d3d12_blend_state_calc_private_size;
static PFND3D12DDI_CREATEBLENDSTATE_0010 blend_create_entry =
   d3d12_blend_state_create;
static PFND3D12DDI_DESTROYBLENDSTATE blend_destroy_entry =
   d3d12_blend_state_destroy;
static PFND3D12DDI_CALCPRIVATEDEPTHSTENCILSTATESIZE_0095 depth_calc_entry =
   d3d12_depth_stencil_state_calc_private_size;
static PFND3D12DDI_CREATEDEPTHSTENCILSTATE_0095 depth_create_entry =
   d3d12_depth_stencil_state_create;
static PFND3D12DDI_DESTROYDEPTHSTENCILSTATE depth_destroy_entry =
   d3d12_depth_stencil_state_destroy;
static PFND3D12DDI_CALCPRIVATERASTERIZERSTATESIZE_0102 raster_calc_entry =
   d3d12_rasterizer_state_calc_private_size;
static PFND3D12DDI_CREATERASTERIZERSTATE_0102 raster_create_entry =
   d3d12_rasterizer_state_create;
static PFND3D12DDI_DESTROYRASTERIZERSTATE raster_destroy_entry =
   d3d12_rasterizer_state_destroy;

static void
case_ddi_contract(void)
{
   D3D12DDI_DEVICE_FUNCS_CORE_0109 core;
   struct d3d12_ddi_tables tables;

   /* 原型：经 DDI 的函数指针类型取一次（不建对象，只看签名）。 */
   CHECK(blend_calc_entry != NULL && blend_create_entry != NULL &&
         blend_destroy_entry != NULL);
   CHECK(depth_calc_entry != NULL && depth_create_entry != NULL &&
         depth_destroy_entry != NULL);
   CHECK(raster_calc_entry != NULL && raster_create_entry != NULL &&
         raster_destroy_entry != NULL);

   /* 混合与渲染目标结构：整体大小与每个字段的偏移。 */
   CHECK(sizeof(struct blend_desc_mirror) ==
         sizeof(D3D12DDI_BLEND_DESC_0010));
#define SAME_OFFSET(mirror, type, field)                                     \
   CHECK(offsetof(struct mirror, field) == offsetof(type, field))
   SAME_OFFSET(blend_desc_mirror, D3D12DDI_BLEND_DESC_0010,
               AlphaToCoverageEnable);
   SAME_OFFSET(blend_desc_mirror, D3D12DDI_BLEND_DESC_0010,
               IndependentBlendEnable);
   SAME_OFFSET(blend_desc_mirror, D3D12DDI_BLEND_DESC_0010, RenderTarget);
   SAME_OFFSET(blend_desc_mirror, D3D12DDI_BLEND_DESC_0010, LibraryReference);
#undef SAME_OFFSET
   CHECK(sizeof(struct render_target_blend_mirror) ==
         sizeof(D3D12DDI_RENDER_TARGET_BLEND_DESC));
#define SAME_RT_OFFSET(field)                                                \
   CHECK(offsetof(struct render_target_blend_mirror, field) ==              \
         offsetof(D3D12DDI_RENDER_TARGET_BLEND_DESC, field))
   SAME_RT_OFFSET(BlendEnable);
   SAME_RT_OFFSET(LogicOpEnable);
   SAME_RT_OFFSET(SrcBlend);
   SAME_RT_OFFSET(DestBlend);
   SAME_RT_OFFSET(BlendOp);
   SAME_RT_OFFSET(SrcBlendAlpha);
   SAME_RT_OFFSET(DestBlendAlpha);
   SAME_RT_OFFSET(BlendOpAlpha);
   SAME_RT_OFFSET(LogicOp);
   SAME_RT_OFFSET(RenderTargetWriteMask);
#undef SAME_RT_OFFSET

   /* 深度模板结构：0095 把正反面的掩码分开，并在库引用之后多两项。 */
   CHECK(sizeof(struct depth_stencil_desc_mirror) ==
         sizeof(D3D12DDI_DEPTH_STENCIL_DESC_0095));
#define SAME_DS_OFFSET(field)                                                \
   CHECK(offsetof(struct depth_stencil_desc_mirror, field) ==               \
         offsetof(D3D12DDI_DEPTH_STENCIL_DESC_0095, field))
   SAME_DS_OFFSET(DepthEnable);
   SAME_DS_OFFSET(DepthWriteMask);
   SAME_DS_OFFSET(DepthFunc);
   SAME_DS_OFFSET(StencilEnable);
   SAME_DS_OFFSET(FrontEnable);
   SAME_DS_OFFSET(BackEnable);
   SAME_DS_OFFSET(FrontFaceStencilReadMask);
   SAME_DS_OFFSET(FrontFaceStencilWriteMask);
   SAME_DS_OFFSET(FrontFace);
   SAME_DS_OFFSET(BackFace);
   SAME_DS_OFFSET(LibraryReference);
   SAME_DS_OFFSET(DepthBoundsTestEnable);
   SAME_DS_OFFSET(BackFaceStencilReadMask);
   SAME_DS_OFFSET(BackFaceStencilWriteMask);
#undef SAME_DS_OFFSET

   /* 光栅化结构：0102 用 LineRasterizationMode，没有旧的两位。 */
   CHECK(sizeof(struct rasterizer_desc_mirror) ==
         sizeof(D3D12DDI_RASTERIZER_DESC_0102));
#define SAME_RS_OFFSET(field)                                                \
   CHECK(offsetof(struct rasterizer_desc_mirror, field) ==                  \
         offsetof(D3D12DDI_RASTERIZER_DESC_0102, field))
   SAME_RS_OFFSET(FillMode);
   SAME_RS_OFFSET(CullMode);
   SAME_RS_OFFSET(FrontCounterClockwise);
   SAME_RS_OFFSET(DepthBias);
   SAME_RS_OFFSET(DepthBiasClamp);
   SAME_RS_OFFSET(SlopeScaledDepthBias);
   SAME_RS_OFFSET(DepthClipEnable);
   SAME_RS_OFFSET(ScissorEnable);
   SAME_RS_OFFSET(LineRasterizationMode);
   SAME_RS_OFFSET(ForcedSampleCount);
   SAME_RS_OFFSET(ConservativeRasterizationMode);
   SAME_RS_OFFSET(LibraryReference);
#undef SAME_RS_OFFSET

   /* 枚举的取值域：合法性规则用的边界值一并核对。 */
   CHECK(D3D12DDI_FILL_MODE_WIREFRAME == 2);
   CHECK(D3D12DDI_FILL_MODE_SOLID == 3);
   CHECK(D3D12DDI_CULL_MODE_NONE == 1);
   CHECK(D3D12DDI_CULL_MODE_FRONT == 2);
   CHECK(D3D12DDI_CULL_MODE_BACK == 3);
   CHECK(D3D12DDI_CONSERVATIVE_RASTERIZATION_MODE_OFF == 0);
   CHECK(D3D12DDI_CONSERVATIVE_RASTERIZATION_MODE_ON == 1);
   CHECK(D3D12DDI_LINE_RASTERIZATION_MODE_ALIASED == 0);
   CHECK(D3D12DDI_LINE_RASTERIZATION_MODE_ALPHA_ANTIALIASED == 1);
   CHECK(D3D12DDI_LINE_RASTERIZATION_MODE_QUADRILATERAL_WIDE == 2);
   CHECK(D3D12DDI_LINE_RASTERIZATION_MODE_QUADRILATERAL_NARROW == 3);
   CHECK(D3D12DDI_COMPARISON_FUNC_NEVER == 1);
   CHECK(D3D12DDI_COMPARISON_FUNC_ALWAYS == 8);
   CHECK(D3D12DDI_DEPTH_WRITE_MASK_ZERO == 0);
   CHECK(D3D12DDI_DEPTH_WRITE_MASK_ALL == 1);
   CHECK(D3D12DDI_STENCIL_OP_KEEP == 1);
   CHECK(D3D12DDI_STENCIL_OP_DECR == 8);
   CHECK(D3D12DDI_BLEND_ZERO == 1);
   CHECK(D3D12DDI_BLEND_SRC_ALPHASAT == 11);
   CHECK(D3D12DDI_BLEND_BLEND_FACTOR == 14);
   CHECK(D3D12DDI_BLEND_INV_ALPHA_FACTOR == 21);
   CHECK(D3D12DDI_BLEND_OP_ADD == 1);
   CHECK(D3D12DDI_BLEND_OP_MAX == 5);
   CHECK(D3D12DDI_LOGIC_OP_CLEAR == 0);
   CHECK(D3D12DDI_LOGIC_OP_NOOP == 4);
   CHECK(D3D12DDI_LOGIC_OP_OR_INVERTED == 15);
   CHECK(D3D12DDI_SIMULTANEOUS_RENDER_TARGET_COUNT == 8);
   CHECK(D3D12DDI_COLOR_WRITE_ENABLE_ALL == 0xf);

   /* 按区填表：十七项换成实现，几何、外壳、域三种入口不动。 */
   memset(&core, 0, sizeof(core));
   memset(&tables, 0, sizeof(tables));
   tables.device_core = &core;
   d3d12_ddi_area_pipelines(&tables);
   CHECK(core.pfnCalcPrivateBlendStateSize ==
         d3d12_blend_state_calc_private_size);
   CHECK(core.pfnCreateBlendState == d3d12_blend_state_create);
   CHECK(core.pfnDestroyBlendState == d3d12_blend_state_destroy);
   CHECK(core.pfnCalcPrivateDepthStencilStateSize ==
         d3d12_depth_stencil_state_calc_private_size);
   CHECK(core.pfnCreateDepthStencilState ==
         d3d12_depth_stencil_state_create);
   CHECK(core.pfnDestroyDepthStencilState ==
         d3d12_depth_stencil_state_destroy);
   CHECK(core.pfnCalcPrivateRasterizerStateSize ==
         d3d12_rasterizer_state_calc_private_size);
   CHECK(core.pfnCreateRasterizerState == d3d12_rasterizer_state_create);
   CHECK(core.pfnDestroyRasterizerState == d3d12_rasterizer_state_destroy);
   CHECK(core.pfnCreateGeometryShader == d3d12_shader_create_geometry);
   CHECK(core.pfnCreateHullShader != NULL);
   CHECK(core.pfnCreateDomainShader != NULL);
   CHECK(core.pfnCalcPrivateShaderSize == d3d12_shader_calc_private_size);
   CHECK(core.pfnCalcPrivatePipelineStateSize != NULL);
   CHECK(core.pfnCreatePipelineState != NULL);
   CHECK(core.pfnDestroyPipelineState != NULL);

   /* 没有表时什么也不做。 */
   tables.device_core = NULL;
   d3d12_ddi_area_pipelines(&tables);
}

/* ---- 2. 三种缺省描述各建一次 ---------------------------------------------- */

/* 描述副本逐字段相同的核对。整份 memcmp 之外再逐字段比一次，两者都通过才说明
 * 复制没有偏移错误。 */
static void
check_blend_desc(const D3D12DDI_BLEND_DESC_0010 *got,
                 const D3D12DDI_BLEND_DESC_0010 *want)
{
   unsigned i;

   CHECK(got->AlphaToCoverageEnable == want->AlphaToCoverageEnable);
   CHECK(got->IndependentBlendEnable == want->IndependentBlendEnable);
   for (i = 0; i < D3D12DDI_SIMULTANEOUS_RENDER_TARGET_COUNT; i++) {
      const D3D12DDI_RENDER_TARGET_BLEND_DESC *g = &got->RenderTarget[i];
      const D3D12DDI_RENDER_TARGET_BLEND_DESC *w = &want->RenderTarget[i];

      CHECK(g->BlendEnable == w->BlendEnable);
      CHECK(g->LogicOpEnable == w->LogicOpEnable);
      CHECK(g->SrcBlend == w->SrcBlend);
      CHECK(g->DestBlend == w->DestBlend);
      CHECK(g->BlendOp == w->BlendOp);
      CHECK(g->SrcBlendAlpha == w->SrcBlendAlpha);
      CHECK(g->DestBlendAlpha == w->DestBlendAlpha);
      CHECK(g->BlendOpAlpha == w->BlendOpAlpha);
      CHECK(g->LogicOp == w->LogicOp);
      CHECK(g->RenderTargetWriteMask == w->RenderTargetWriteMask);
   }
   CHECK(got->LibraryReference.hLibrary.pDrvPrivate == NULL);
   CHECK(got->LibraryReference.PipelineIndex == 0);
}

static void
check_depth_stencil_desc(const D3D12DDI_DEPTH_STENCIL_DESC_0095 *got,
                         const D3D12DDI_DEPTH_STENCIL_DESC_0095 *want)
{
   CHECK(got->DepthEnable == want->DepthEnable);
   CHECK(got->DepthWriteMask == want->DepthWriteMask);
   CHECK(got->DepthFunc == want->DepthFunc);
   CHECK(got->StencilEnable == want->StencilEnable);
   CHECK(got->FrontEnable == want->FrontEnable);
   CHECK(got->BackEnable == want->BackEnable);
   CHECK(got->FrontFaceStencilReadMask == want->FrontFaceStencilReadMask);
   CHECK(got->FrontFaceStencilWriteMask == want->FrontFaceStencilWriteMask);
   CHECK(got->BackFaceStencilReadMask == want->BackFaceStencilReadMask);
   CHECK(got->BackFaceStencilWriteMask == want->BackFaceStencilWriteMask);
   CHECK(got->FrontFace.StencilFailOp == want->FrontFace.StencilFailOp);
   CHECK(got->FrontFace.StencilDepthFailOp ==
         want->FrontFace.StencilDepthFailOp);
   CHECK(got->FrontFace.StencilPassOp == want->FrontFace.StencilPassOp);
   CHECK(got->FrontFace.StencilFunc == want->FrontFace.StencilFunc);
   CHECK(got->BackFace.StencilFailOp == want->BackFace.StencilFailOp);
   CHECK(got->BackFace.StencilDepthFailOp ==
         want->BackFace.StencilDepthFailOp);
   CHECK(got->BackFace.StencilPassOp == want->BackFace.StencilPassOp);
   CHECK(got->BackFace.StencilFunc == want->BackFace.StencilFunc);
   CHECK(got->DepthBoundsTestEnable == want->DepthBoundsTestEnable);
   CHECK(got->LibraryReference.hLibrary.pDrvPrivate == NULL);
   CHECK(got->LibraryReference.PipelineIndex == 0);
}

static void
check_rasterizer_desc(const D3D12DDI_RASTERIZER_DESC_0102 *got,
                      const D3D12DDI_RASTERIZER_DESC_0102 *want)
{
   CHECK(got->FillMode == want->FillMode);
   CHECK(got->CullMode == want->CullMode);
   CHECK(got->FrontCounterClockwise == want->FrontCounterClockwise);
   CHECK(got->DepthBias == want->DepthBias);
   CHECK(got->DepthBiasClamp == want->DepthBiasClamp);
   CHECK(got->SlopeScaledDepthBias == want->SlopeScaledDepthBias);
   CHECK(got->DepthClipEnable == want->DepthClipEnable);
   CHECK(got->ScissorEnable == want->ScissorEnable);
   CHECK(got->LineRasterizationMode == want->LineRasterizationMode);
   CHECK(got->ForcedSampleCount == want->ForcedSampleCount);
   CHECK(got->ConservativeRasterizationMode ==
         want->ConservativeRasterizationMode);
   CHECK(got->LibraryReference.hLibrary.pDrvPrivate == NULL);
   CHECK(got->LibraryReference.PipelineIndex == 0);
}

static void
case_default_blend(void)
{
   D3D12DDI_BLEND_DESC_0010 desc = default_blend_desc();
   D3D12DDI_BLEND_DESC_0010 runtime = desc;
   D3D12DDI_BLEND_DESC_0010 got;
   D3D12DDI_HBLENDSTATE hState;
   D3D12DDI_HDEVICE hDevice;
   struct d3d12_device_live_counts counts;
   SIZE_T size;
   unsigned i;
   char want[256];

   setup();
   hDevice = device_handle();
   hState = blend_handle(0);
   memset(&got, 0x5a, sizeof(got));

   size = d3d12_blend_state_calc_private_size(hDevice, &runtime);
   CHECK(size == d3d12_blend_state_private_size(&desc));
   CHECK(size >= sizeof(desc) + 8);
   CHECK(size % 8 == 0);

   d3d12_blend_state_create(hDevice, &runtime, hState);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   counts = live_counts();
   CHECK(counts.blend_states == 1);
   CHECK(counts.depth_stencil_states == 0 && counts.rasterizer_states == 0);

   /* 建成行：第一项、八行 RT，IndependentBlendEnable=0 时另写一句复用说明。 */
   snprintf(want, sizeof(want),
            "pfnCreateBlendState: blend state %p created: "
            "AlphaToCoverageEnable=0, IndependentBlendEnable=0, "
            "render targets=8, LibraryReference.hLibrary=%p, PipelineIndex=0",
            (void *)blend_mem[0], (void *)NULL);
   CHECK(sink_contains(want));
   for (i = 0; i < D3D12DDI_SIMULTANEOUS_RENDER_TARGET_COUNT; i++) {
      snprintf(want, sizeof(want),
               "pfnCreateBlendState: blend state %p: RT[%u]: BlendEnable=0, "
               "LogicOpEnable=0, SrcBlend=2, DestBlend=1, BlendOp=1, "
               "SrcBlendAlpha=2, DestBlendAlpha=1, BlendOpAlpha=1, LogicOp=4, "
               "WriteMask=0x0f", (void *)blend_mem[0], i);
      CHECK(sink_contains(want));
   }
   CHECK(sink_contains("RT[1..7] are not used, IndependentBlendEnable=0 reuses "
                       "the first render target entry"));

   /* 描述副本逐字段相同，对象不引用运行时的描述缓冲。 */
   CHECK(d3d12_blend_state_get_desc((const struct d3d12_blend_state *)blend_mem[0],
                                    &got));
   check_blend_desc(&got, &desc);
   CHECK(memcmp(&got, &desc, sizeof(desc)) == 0);
   memset(&runtime, 0x5a, sizeof(runtime));
   CHECK(d3d12_blend_state_get_desc((const struct d3d12_blend_state *)blend_mem[0],
                                    &got));
   check_blend_desc(&got, &desc);
   CHECK(memcmp(&got, &desc, sizeof(desc)) == 0);

   d3d12_blend_state_destroy(hDevice, hState);
   counts = live_counts();
   CHECK(counts.blend_states == 0);
   CHECK(!d3d12_blend_state_get_desc((const struct d3d12_blend_state *)blend_mem[0],
                                     &got));
}

static void
case_default_depth_stencil(void)
{
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc = default_depth_stencil_desc();
   D3D12DDI_DEPTH_STENCIL_DESC_0095 runtime = desc;
   D3D12DDI_DEPTH_STENCIL_DESC_0095 got;
   D3D12DDI_HDEPTHSTENCILSTATE hState;
   D3D12DDI_HDEVICE hDevice;
   struct d3d12_device_live_counts counts;
   SIZE_T size;
   char want[64];

   setup();
   hDevice = device_handle();
   hState = depth_handle(0);

   size = d3d12_depth_stencil_state_calc_private_size(hDevice, &runtime);
   CHECK(size == d3d12_depth_stencil_state_private_size(&desc));
   CHECK(size >= sizeof(desc) + 8);
   /* 对象头部末字段是指针，对象大小按指针宽度对齐（64 位是 8 的倍数，32 位是
    * 4 的倍数）。 */
   CHECK(size % sizeof(void *) == 0);

   d3d12_depth_stencil_state_create(hDevice, &runtime, hState);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   counts = live_counts();
   CHECK(counts.depth_stencil_states == 1);

   CHECK(sink_contains("pfnCreateDepthStencilState: depth stencil state "));
   CHECK(sink_contains("DepthEnable=1, DepthWriteMask=1, DepthFunc=2, "
                       "StencilEnable=0, FrontEnable=0, BackEnable=0"));
   CHECK(sink_contains("FrontFaceStencilReadMask=0xff, "
                       "FrontFaceStencilWriteMask=0xff, "
                       "BackFaceStencilReadMask=0xff, "
                       "BackFaceStencilWriteMask=0xff"));
   CHECK(sink_contains("FrontFace: StencilFailOp=1, StencilDepthFailOp=1, "
                       "StencilPassOp=1, StencilFunc=8"));
   CHECK(sink_contains("BackFace: StencilFailOp=1, StencilDepthFailOp=1, "
                       "StencilPassOp=1, StencilFunc=8, "
                       "DepthBoundsTestEnable=0"));
   snprintf(want, sizeof(want),
            "LibraryReference.hLibrary=%p, PipelineIndex=0", (void *)NULL);
   CHECK(sink_contains(want));

   CHECK(d3d12_depth_stencil_state_get_desc(
      (const struct d3d12_depth_stencil_state *)depth_mem[0], &got));
   check_depth_stencil_desc(&got, &desc);
   CHECK(memcmp(&got, &desc, sizeof(desc)) == 0);
   memset(&runtime, 0x5a, sizeof(runtime));
   CHECK(d3d12_depth_stencil_state_get_desc(
      (const struct d3d12_depth_stencil_state *)depth_mem[0], &got));
   check_depth_stencil_desc(&got, &desc);
   CHECK(memcmp(&got, &desc, sizeof(desc)) == 0);

   d3d12_depth_stencil_state_destroy(hDevice, hState);
   counts = live_counts();
   CHECK(counts.depth_stencil_states == 0);
}

static void
case_default_rasterizer(void)
{
   D3D12DDI_RASTERIZER_DESC_0102 desc = default_rasterizer_desc();
   D3D12DDI_RASTERIZER_DESC_0102 runtime = desc;
   D3D12DDI_RASTERIZER_DESC_0102 got;
   D3D12DDI_HRASTERIZERSTATE hState;
   D3D12DDI_HDEVICE hDevice;
   struct d3d12_device_live_counts counts;
   SIZE_T size;
   char want[64];

   setup();
   hDevice = device_handle();
   hState = raster_handle(0);

   size = d3d12_rasterizer_state_calc_private_size(hDevice, &runtime);
   CHECK(size == d3d12_rasterizer_state_private_size(&desc));
   CHECK(size >= sizeof(desc) + 8);
   CHECK(size % sizeof(void *) == 0);

   d3d12_rasterizer_state_create(hDevice, &runtime, hState);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   counts = live_counts();
   CHECK(counts.rasterizer_states == 1);

   CHECK(sink_contains("pfnCreateRasterizerState: rasterizer state "));
   CHECK(sink_contains("FillMode=3, CullMode=3, FrontCounterClockwise=0, "
                       "DepthBias=0, DepthBiasClamp=0, "
                       "SlopeScaledDepthBias=0, DepthClipEnable=1, "
                       "ScissorEnable=0, LineRasterizationMode=0, "
                       "ForcedSampleCount=0, "
                       "ConservativeRasterizationMode=0"));
   snprintf(want, sizeof(want),
            "LibraryReference.hLibrary=%p, PipelineIndex=0", (void *)NULL);
   CHECK(sink_contains(want));

   CHECK(d3d12_rasterizer_state_get_desc(
      (const struct d3d12_rasterizer_state *)raster_mem[0], &got));
   check_rasterizer_desc(&got, &desc);
   CHECK(memcmp(&got, &desc, sizeof(desc)) == 0);
   memset(&runtime, 0x5a, sizeof(runtime));
   CHECK(d3d12_rasterizer_state_get_desc(
      (const struct d3d12_rasterizer_state *)raster_mem[0], &got));
   check_rasterizer_desc(&got, &desc);
   CHECK(memcmp(&got, &desc, sizeof(desc)) == 0);

   d3d12_rasterizer_state_destroy(hDevice, hState);
   counts = live_counts();
   CHECK(counts.rasterizer_states == 0);
}

/* ---- 3. 独立混合的八个渲染目标 -------------------------------------------- */

static void
case_independent_blend(void)
{
   D3D12DDI_BLEND_DESC_0010 desc = default_blend_desc();
   D3D12DDI_HBLENDSTATE hState;
   D3D12DDI_HDEVICE hDevice;
   unsigned i;

   setup();
   hDevice = device_handle();
   hState = blend_handle(0);
   desc.IndependentBlendEnable = 1;
   for (i = 0; i < D3D12DDI_SIMULTANEOUS_RENDER_TARGET_COUNT; i++) {
      desc.RenderTarget[i].BlendEnable = 1;
      desc.RenderTarget[i].SrcBlend = (D3D12DDI_BLEND)(2 + i);
   }

   d3d12_blend_state_create(hDevice, &desc, hState);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_counts().blend_states == 1);
   CHECK(sink_contains("IndependentBlendEnable=1, render targets=8"));
   for (i = 0; i < D3D12DDI_SIMULTANEOUS_RENDER_TARGET_COUNT; i++) {
      char want[256];

      snprintf(want, sizeof(want),
               "RT[%u]: BlendEnable=1, LogicOpEnable=0, SrcBlend=%u, "
               "DestBlend=1, BlendOp=1, SrcBlendAlpha=2, DestBlendAlpha=1, "
               "BlendOpAlpha=1, LogicOp=4, WriteMask=0x0f",
               i, 2 + i);
      CHECK(sink_contains(want));
   }
   CHECK(!sink_contains("RT[1..7] are not used"));

   d3d12_blend_state_destroy(hDevice, hState);
   CHECK(live_counts().blend_states == 0);
}

/* ---- 4. 描述为空与表外取值 ---------------------------------------------- */

static void
case_null_description(void)
{
   D3D12DDI_HDEVICE hDevice;

   /* 大小入口只回对象的字节数；描述为空的调用由建立入口拒绝。 */
   setup();
   hDevice = device_handle();
   CHECK(d3d12_blend_state_calc_private_size(hDevice, NULL) ==
         d3d12_blend_state_private_size(NULL));
   d3d12_blend_state_create(hDevice, NULL, blend_handle(0));
   CHECK(d3d12_fake_rt_error(&rt, 0) == E_INVALIDARG);
   CHECK(sink_contains("pfnCreateBlendState: state object "));
   CHECK(sink_contains("rejected: the description is NULL, E_INVALIDARG"));
   CHECK(live_counts().blend_states == 0);
   CHECK(blend_mem[0][0] == 0xcd);

   setup();
   hDevice = device_handle();
   CHECK(d3d12_depth_stencil_state_calc_private_size(hDevice, NULL) ==
         d3d12_depth_stencil_state_private_size(NULL));
   d3d12_depth_stencil_state_create(hDevice, NULL, depth_handle(0));
   CHECK(d3d12_fake_rt_error(&rt, 0) == E_INVALIDARG);
   CHECK(sink_contains("pfnCreateDepthStencilState: state object "));
   CHECK(live_counts().depth_stencil_states == 0);

   setup();
   hDevice = device_handle();
   CHECK(d3d12_rasterizer_state_calc_private_size(hDevice, NULL) ==
         d3d12_rasterizer_state_private_size(NULL));
   d3d12_rasterizer_state_create(hDevice, NULL, raster_handle(0));
   CHECK(d3d12_fake_rt_error(&rt, 0) == E_INVALIDARG);
   CHECK(live_counts().rasterizer_states == 0);
}

/* 建立入口只复制描述：表外或未定的取值照样建成，不调 pfnSetErrorCb，描述副本
 * 与输入逐字节相同。取值规则在翻译模块里，建管线状态时只判被使用的字段（见
 * d3d12_blend_vk_test.c 等）。每个枚举各取一条表外或未定的值：
 * D3D12DDI_BLEND 的 12、13 是保留值，D3D12DDI_BLEND_OP 从 1 起，
 * D3D12DDI_LOGIC_OP 是 0-15，D3D12DDI_COMPARISON_FUNC 从 1 起（SDK 的
 * D3D12_COMPARISON_FUNC_NONE 是 0），D3D12DDI_DEPTH_WRITE_MASK 是 0 与 1，
 * D3D12DDI_STENCIL_OP 从 1 起，D3D12DDI_FILL_MODE 是 2 与 3，
 * D3D12DDI_CULL_MODE 是 1-3，D3D12DDI_LINE_RASTERIZATION_MODE 是 0-3，
 * D3D12DDI_CONSERVATIVE_RASTERIZATION_MODE 是 0 与 1，ForcedSampleCount 的公开
 * 取值是 0、1、4、8、16。 */
static void
case_accept_out_of_range(void)
{
   D3D12DDI_BLEND_DESC_0010 blend = default_blend_desc();
   D3D12DDI_DEPTH_STENCIL_DESC_0095 depth = default_depth_stencil_desc();
   D3D12DDI_RASTERIZER_DESC_0102 raster = default_rasterizer_desc();
   D3D12DDI_BLEND_DESC_0010 blend_copy;
   D3D12DDI_DEPTH_STENCIL_DESC_0095 depth_copy;
   D3D12DDI_RASTERIZER_DESC_0102 raster_copy;
   D3D12DDI_HDEVICE hDevice;

   setup();
   hDevice = device_handle();
   blend.IndependentBlendEnable = 1;
   blend.RenderTarget[0].SrcBlend = (D3D12DDI_BLEND)12;
   blend.RenderTarget[1].DestBlend = (D3D12DDI_BLEND)13;
   blend.RenderTarget[2].BlendOp = (D3D12DDI_BLEND_OP)0;
   blend.RenderTarget[3].BlendOpAlpha = (D3D12DDI_BLEND_OP)6;
   blend.RenderTarget[4].LogicOp = (D3D12DDI_LOGIC_OP)16;
   blend.RenderTarget[5].RenderTargetWriteMask = 0xff;
   blend.RenderTarget[6].BlendEnable = 1;
   blend.RenderTarget[6].LogicOpEnable = 1;
   CHECK(d3d12_blend_state_calc_private_size(hDevice, &blend) ==
         d3d12_blend_state_private_size(&blend));
   d3d12_blend_state_create(hDevice, &blend, blend_handle(0));
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_counts().blend_states == 1);
   CHECK(d3d12_blend_state_get_desc(
      (const struct d3d12_blend_state *)blend_mem[0], &blend_copy));
   CHECK(memcmp(&blend_copy, &blend, sizeof(blend)) == 0);
   d3d12_blend_state_destroy(hDevice, blend_handle(0));

   setup();
   hDevice = device_handle();
   depth.DepthFunc = (D3D12DDI_COMPARISON_FUNC)0;
   depth.DepthWriteMask = (D3D12DDI_DEPTH_WRITE_MASK)2;
   depth.FrontFace.StencilFailOp = (D3D12DDI_STENCIL_OP)0;
   depth.BackFace.StencilFunc = (D3D12DDI_COMPARISON_FUNC)9;
   d3d12_depth_stencil_state_create(hDevice, &depth, depth_handle(0));
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_counts().depth_stencil_states == 1);
   CHECK(d3d12_depth_stencil_state_get_desc(
      (const struct d3d12_depth_stencil_state *)depth_mem[0], &depth_copy));
   CHECK(memcmp(&depth_copy, &depth, sizeof(depth)) == 0);
   CHECK(sink_contains("DepthWriteMask=2, DepthFunc=0"));
   d3d12_depth_stencil_state_destroy(hDevice, depth_handle(0));

   setup();
   hDevice = device_handle();
   raster.FillMode = (D3D12DDI_FILL_MODE)1;
   raster.CullMode = (D3D12DDI_CULL_MODE)0;
   raster.LineRasterizationMode = (D3D12DDI_LINE_RASTERIZATION_MODE)4;
   raster.ConservativeRasterizationMode =
      (D3D12DDI_CONSERVATIVE_RASTERIZATION_MODE)2;
   raster.ForcedSampleCount = 2;
   d3d12_rasterizer_state_create(hDevice, &raster, raster_handle(0));
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_counts().rasterizer_states == 1);
   CHECK(d3d12_rasterizer_state_get_desc(
      (const struct d3d12_rasterizer_state *)raster_mem[0], &raster_copy));
   CHECK(memcmp(&raster_copy, &raster, sizeof(raster)) == 0);
   CHECK(sink_contains("FillMode=1, CullMode=0"));
   d3d12_rasterizer_state_destroy(hDevice, raster_handle(0));
}

/* ---- 5. 库引用 ------------------------------------------------------------ */

/* 库引用非空时照样建成，原值存在描述副本里，由图形管线状态判（回 E_NOTIMPL，
 * 用例在 d3d12_pipeline_gfx_test.c）。 */
static void
case_keep_library(void)
{
   D3D12DDI_BLEND_DESC_0010 blend = default_blend_desc();
   D3D12DDI_DEPTH_STENCIL_DESC_0095 depth = default_depth_stencil_desc();
   D3D12DDI_RASTERIZER_DESC_0102 raster = default_rasterizer_desc();
   D3D12DDI_BLEND_DESC_0010 blend_copy;
   D3D12DDI_DEPTH_STENCIL_DESC_0095 depth_copy;
   D3D12DDI_RASTERIZER_DESC_0102 raster_copy;
   D3D12DDI_HDEVICE hDevice;
   void *library = (void *)(UINT_PTR)0x0000028087194B00ull;
   char want[128];

   setup();
   hDevice = device_handle();
   blend.LibraryReference.hLibrary.pDrvPrivate = library;
   blend.LibraryReference.PipelineIndex = 7;
   d3d12_blend_state_create(hDevice, &blend, blend_handle(0));
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_counts().blend_states == 1);
   /* 句柄按 %p 写出，位宽随架构（64 位 16 位十六进制，32 位 8 位）。 */
   snprintf(want, sizeof(want), "LibraryReference.hLibrary=%p, PipelineIndex=7",
            library);
   CHECK(sink_contains(want));
   CHECK(d3d12_blend_state_get_desc(
      (const struct d3d12_blend_state *)blend_mem[0], &blend_copy));
   CHECK(blend_copy.LibraryReference.hLibrary.pDrvPrivate == library);
   CHECK(blend_copy.LibraryReference.PipelineIndex == 7);
   d3d12_blend_state_destroy(hDevice, blend_handle(0));

   setup();
   hDevice = device_handle();
   depth.LibraryReference.hLibrary.pDrvPrivate = library;
   depth.LibraryReference.PipelineIndex = 3;
   d3d12_depth_stencil_state_create(hDevice, &depth, depth_handle(0));
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(d3d12_depth_stencil_state_get_desc(
      (const struct d3d12_depth_stencil_state *)depth_mem[0], &depth_copy));
   CHECK(depth_copy.LibraryReference.PipelineIndex == 3);
   d3d12_depth_stencil_state_destroy(hDevice, depth_handle(0));

   setup();
   hDevice = device_handle();
   raster.LibraryReference.hLibrary.pDrvPrivate = library;
   raster.LibraryReference.PipelineIndex = 1;
   d3d12_rasterizer_state_create(hDevice, &raster, raster_handle(0));
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(d3d12_rasterizer_state_get_desc(
      (const struct d3d12_rasterizer_state *)raster_mem[0], &raster_copy));
   CHECK(raster_copy.LibraryReference.PipelineIndex == 1);
   d3d12_rasterizer_state_destroy(hDevice, raster_handle(0));
}

/* ---- 6. 计数 -------------------------------------------------------------- */

static void
case_counts(void)
{
   D3D12DDI_BLEND_DESC_0010 blend = default_blend_desc();
   D3D12DDI_DEPTH_STENCIL_DESC_0095 depth = default_depth_stencil_desc();
   D3D12DDI_RASTERIZER_DESC_0102 raster = default_rasterizer_desc();
   D3D12DDI_HDEVICE hDevice;
   struct d3d12_device_live_counts counts;

   setup();
   hDevice = device_handle();

   d3d12_blend_state_create(hDevice, &blend, blend_handle(0));
   d3d12_blend_state_create(hDevice, &blend, blend_handle(1));
   counts = live_counts();
   CHECK(counts.blend_states == 2);
   d3d12_blend_state_destroy(hDevice, blend_handle(0));
   counts = live_counts();
   CHECK(counts.blend_states == 1);
   d3d12_blend_state_destroy(hDevice, blend_handle(1));
   counts = live_counts();
   CHECK(counts.blend_states == 0);

   d3d12_depth_stencil_state_create(hDevice, &depth, depth_handle(0));
   d3d12_depth_stencil_state_create(hDevice, &depth, depth_handle(1));
   CHECK(live_counts().depth_stencil_states == 2);
   d3d12_depth_stencil_state_destroy(hDevice, depth_handle(0));
   CHECK(live_counts().depth_stencil_states == 1);
   d3d12_depth_stencil_state_destroy(hDevice, depth_handle(1));
   CHECK(live_counts().depth_stencil_states == 0);

   d3d12_rasterizer_state_create(hDevice, &raster, raster_handle(0));
   d3d12_rasterizer_state_create(hDevice, &raster, raster_handle(1));
   CHECK(live_counts().rasterizer_states == 2);
   d3d12_rasterizer_state_destroy(hDevice, raster_handle(0));
   CHECK(live_counts().rasterizer_states == 1);
   d3d12_rasterizer_state_destroy(hDevice, raster_handle(1));
   CHECK(live_counts().rasterizer_states == 0);

   /* 未建成的对象：内存全零时没有建成标记，销毁只写原因，计数照旧。 */
   sink_reset();
   d3d12_blend_state_destroy(hDevice, blend_handle(0));
   CHECK(sink_contains("has no created marker"));
   CHECK(live_counts().blend_states == 0);
   d3d12_depth_stencil_state_destroy(hDevice, depth_handle(0));
   CHECK(sink_contains("has no created marker"));
   CHECK(live_counts().depth_stencil_states == 0);
   d3d12_rasterizer_state_destroy(hDevice, raster_handle(0));
   CHECK(sink_contains("has no created marker"));
   CHECK(live_counts().rasterizer_states == 0);

   /* 空句柄：只写原因，不改计数。 */
   sink_reset();
   d3d12_blend_state_destroy(hDevice, null_blend_handle());
   CHECK(sink_contains("the state object handle is NULL, nothing is released"));
   CHECK(live_counts().blend_states == 0);
}

int
main(void)
{
   case_ddi_contract();
   case_default_blend();
   case_default_depth_stencil();
   case_default_rasterizer();
   case_independent_blend();
   case_null_description();
   case_accept_out_of_range();
   case_keep_library();
   case_counts();

   printf("%s: %s (%d checks failed)\n", "d3d12_state_objects_test",
          fails == 0 ? "PASS" : "FAIL", fails);
   return fails == 0 ? 0 : 1;
}
