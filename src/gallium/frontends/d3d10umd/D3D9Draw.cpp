/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026 Ake Rehnman
 */
/*
 * 源自 ref/virtio-win-mesa（mesa 26.1.0 分叉）同名文件；中文注释是本项目的。
 * 文档：D9
 */
#include "D3D9Private.h"
#include "D3D9FfVertex.h"
#include "D3D9NineShader.h"
#include "D3D9ShaderTranslate.h"
#include "D3D9StateConvert.h"
#include "D3D9Timing.h"
#include "D3D9Unfilled.h"

#include <stdio.h>

/* 纯判定头 D3D9StateConvert.h 里写死的两侧取值与真头逐组
 * 对齐（做法同 D3D9Resource.cpp 对 D3D9Lock.h 的核对）。SDK 侧对着
 * d3d9types.h 的枚举，PIPE 侧对着 p_defines.h、util/blend.h 与
 * u_formats.h。 */
static_assert(d3d10umd_d9state::BLEND_ZERO == D3DBLEND_ZERO &&
                 d3d10umd_d9state::BLEND_ONE == D3DBLEND_ONE &&
                 d3d10umd_d9state::BLEND_SRCCOLOR == D3DBLEND_SRCCOLOR &&
                 d3d10umd_d9state::BLEND_INVSRCCOLOR == D3DBLEND_INVSRCCOLOR &&
                 d3d10umd_d9state::BLEND_SRCALPHA == D3DBLEND_SRCALPHA &&
                 d3d10umd_d9state::BLEND_INVSRCALPHA == D3DBLEND_INVSRCALPHA &&
                 d3d10umd_d9state::BLEND_DESTALPHA == D3DBLEND_DESTALPHA &&
                 d3d10umd_d9state::BLEND_INVDESTALPHA == D3DBLEND_INVDESTALPHA &&
                 d3d10umd_d9state::BLEND_DESTCOLOR == D3DBLEND_DESTCOLOR &&
                 d3d10umd_d9state::BLEND_INVDESTCOLOR == D3DBLEND_INVDESTCOLOR &&
                 d3d10umd_d9state::BLEND_SRCALPHASAT == D3DBLEND_SRCALPHASAT &&
                 d3d10umd_d9state::BLEND_BOTHSRCALPHA == D3DBLEND_BOTHSRCALPHA &&
                 d3d10umd_d9state::BLEND_BOTHINVSRCALPHA ==
                    D3DBLEND_BOTHINVSRCALPHA &&
                 d3d10umd_d9state::BLEND_BLENDFACTOR == D3DBLEND_BLENDFACTOR &&
                 d3d10umd_d9state::BLEND_INVBLENDFACTOR ==
                    D3DBLEND_INVBLENDFACTOR &&
                 d3d10umd_d9state::BLEND_SRCCOLOR2 == D3DBLEND_SRCCOLOR2 &&
                 d3d10umd_d9state::BLEND_INVSRCCOLOR2 == D3DBLEND_INVSRCCOLOR2,
              "D3DBLEND drift vs SDK");

static_assert(d3d10umd_d9state::BLENDOP_ADD == D3DBLENDOP_ADD &&
                 d3d10umd_d9state::BLENDOP_SUBTRACT == D3DBLENDOP_SUBTRACT &&
                 d3d10umd_d9state::BLENDOP_REVSUBTRACT ==
                    D3DBLENDOP_REVSUBTRACT &&
                 d3d10umd_d9state::BLENDOP_MIN == D3DBLENDOP_MIN &&
                 d3d10umd_d9state::BLENDOP_MAX == D3DBLENDOP_MAX,
              "D3DBLENDOP drift vs SDK");

static_assert(d3d10umd_d9state::CMP_NEVER == D3DCMP_NEVER &&
                 d3d10umd_d9state::CMP_LESS == D3DCMP_LESS &&
                 d3d10umd_d9state::CMP_EQUAL == D3DCMP_EQUAL &&
                 d3d10umd_d9state::CMP_LESSEQUAL == D3DCMP_LESSEQUAL &&
                 d3d10umd_d9state::CMP_GREATER == D3DCMP_GREATER &&
                 d3d10umd_d9state::CMP_NOTEQUAL == D3DCMP_NOTEQUAL &&
                 d3d10umd_d9state::CMP_GREATEREQUAL == D3DCMP_GREATEREQUAL &&
                 d3d10umd_d9state::CMP_ALWAYS == D3DCMP_ALWAYS,
              "D3DCMPFUNC drift vs SDK");

static_assert(d3d10umd_d9state::STENCILOP_KEEP == D3DSTENCILOP_KEEP &&
                 d3d10umd_d9state::STENCILOP_ZERO == D3DSTENCILOP_ZERO &&
                 d3d10umd_d9state::STENCILOP_REPLACE == D3DSTENCILOP_REPLACE &&
                 d3d10umd_d9state::STENCILOP_INCRSAT == D3DSTENCILOP_INCRSAT &&
                 d3d10umd_d9state::STENCILOP_DECRSAT == D3DSTENCILOP_DECRSAT &&
                 d3d10umd_d9state::STENCILOP_INVERT == D3DSTENCILOP_INVERT &&
                 d3d10umd_d9state::STENCILOP_INCR == D3DSTENCILOP_INCR &&
                 d3d10umd_d9state::STENCILOP_DECR == D3DSTENCILOP_DECR,
              "D3DSTENCILOP drift vs SDK");

static_assert(d3d10umd_d9state::CULL_NONE == D3DCULL_NONE &&
                 d3d10umd_d9state::CULL_CW == D3DCULL_CW &&
                 d3d10umd_d9state::CULL_CCW == D3DCULL_CCW,
              "D3DCULL drift vs SDK");

static_assert(d3d10umd_d9state::FILL_POINT == D3DFILL_POINT &&
                 d3d10umd_d9state::FILL_WIREFRAME == D3DFILL_WIREFRAME &&
                 d3d10umd_d9state::FILL_SOLID == D3DFILL_SOLID,
              "D3DFILLMODE drift vs SDK");
static_assert(d3d10umd_d9unfilled::PRIM_POINTLIST == D3DPT_POINTLIST &&
                 d3d10umd_d9unfilled::PRIM_LINELIST == D3DPT_LINELIST &&
                 d3d10umd_d9unfilled::PRIM_LINESTRIP == D3DPT_LINESTRIP &&
                 d3d10umd_d9unfilled::PRIM_TRIANGLELIST == D3DPT_TRIANGLELIST &&
                 d3d10umd_d9unfilled::PRIM_TRIANGLESTRIP == D3DPT_TRIANGLESTRIP &&
                 d3d10umd_d9unfilled::PRIM_TRIANGLEFAN == D3DPT_TRIANGLEFAN &&
                 d3d10umd_d9unfilled::FILL_POINT == D3DFILL_POINT &&
                 d3d10umd_d9unfilled::FILL_WIREFRAME == D3DFILL_WIREFRAME &&
                 d3d10umd_d9unfilled::FILL_SOLID == D3DFILL_SOLID,
              "D3D9Unfilled drift vs SDK");

static_assert(d3d10umd_d9state::SHADE_FLAT == D3DSHADE_FLAT &&
                 d3d10umd_d9state::SHADE_GOURAUD == D3DSHADE_GOURAUD &&
                 d3d10umd_d9state::SHADE_PHONG == D3DSHADE_PHONG,
              "D3DSHADEMODE drift vs SDK");

static_assert(d3d10umd_d9state::COLORWRITE_RED == D3DCOLORWRITEENABLE_RED &&
                 d3d10umd_d9state::COLORWRITE_GREEN ==
                    D3DCOLORWRITEENABLE_GREEN &&
                 d3d10umd_d9state::COLORWRITE_BLUE ==
                    D3DCOLORWRITEENABLE_BLUE &&
                 d3d10umd_d9state::COLORWRITE_ALPHA ==
                    D3DCOLORWRITEENABLE_ALPHA,
              "D3DCOLORWRITEENABLE drift vs SDK");

static_assert(d3d10umd_d9state::PIPE_FUNC_NEVER == PIPE_FUNC_NEVER &&
                 d3d10umd_d9state::PIPE_FUNC_LESS == PIPE_FUNC_LESS &&
                 d3d10umd_d9state::PIPE_FUNC_EQUAL == PIPE_FUNC_EQUAL &&
                 d3d10umd_d9state::PIPE_FUNC_LEQUAL == PIPE_FUNC_LEQUAL &&
                 d3d10umd_d9state::PIPE_FUNC_GREATER == PIPE_FUNC_GREATER &&
                 d3d10umd_d9state::PIPE_FUNC_NOTEQUAL == PIPE_FUNC_NOTEQUAL &&
                 d3d10umd_d9state::PIPE_FUNC_GEQUAL == PIPE_FUNC_GEQUAL &&
                 d3d10umd_d9state::PIPE_FUNC_ALWAYS == PIPE_FUNC_ALWAYS,
              "PIPE_FUNC drift");

static_assert(d3d10umd_d9state::PIPE_POLYGON_MODE_FILL ==
                    PIPE_POLYGON_MODE_FILL &&
                 d3d10umd_d9state::PIPE_POLYGON_MODE_LINE ==
                    PIPE_POLYGON_MODE_LINE &&
                 d3d10umd_d9state::PIPE_POLYGON_MODE_POINT ==
                    PIPE_POLYGON_MODE_POINT,
              "PIPE_POLYGON_MODE drift");

static_assert(d3d10umd_d9state::FACE_NONE == PIPE_FACE_NONE &&
                 d3d10umd_d9state::FACE_FRONT == PIPE_FACE_FRONT &&
                 d3d10umd_d9state::FACE_BACK == PIPE_FACE_BACK,
              "PIPE_FACE drift");

static_assert(d3d10umd_d9state::PIPE_STENCIL_OP_KEEP == PIPE_STENCIL_OP_KEEP &&
                 d3d10umd_d9state::PIPE_STENCIL_OP_ZERO ==
                    PIPE_STENCIL_OP_ZERO &&
                 d3d10umd_d9state::PIPE_STENCIL_OP_REPLACE ==
                    PIPE_STENCIL_OP_REPLACE &&
                 d3d10umd_d9state::PIPE_STENCIL_OP_INCR ==
                    PIPE_STENCIL_OP_INCR &&
                 d3d10umd_d9state::PIPE_STENCIL_OP_DECR ==
                    PIPE_STENCIL_OP_DECR &&
                 d3d10umd_d9state::PIPE_STENCIL_OP_INCR_WRAP ==
                    PIPE_STENCIL_OP_INCR_WRAP &&
                 d3d10umd_d9state::PIPE_STENCIL_OP_DECR_WRAP ==
                    PIPE_STENCIL_OP_DECR_WRAP &&
                 d3d10umd_d9state::PIPE_STENCIL_OP_INVERT ==
                    PIPE_STENCIL_OP_INVERT,
              "PIPE_STENCIL_OP drift");

static_assert(d3d10umd_d9state::PIPE_BLENDFACTOR_ONE == PIPE_BLENDFACTOR_ONE &&
                 d3d10umd_d9state::PIPE_BLENDFACTOR_SRC_COLOR ==
                    PIPE_BLENDFACTOR_SRC_COLOR &&
                 d3d10umd_d9state::PIPE_BLENDFACTOR_SRC_ALPHA ==
                    PIPE_BLENDFACTOR_SRC_ALPHA &&
                 d3d10umd_d9state::PIPE_BLENDFACTOR_DST_ALPHA ==
                    PIPE_BLENDFACTOR_DST_ALPHA &&
                 d3d10umd_d9state::PIPE_BLENDFACTOR_DST_COLOR ==
                    PIPE_BLENDFACTOR_DST_COLOR &&
                 d3d10umd_d9state::PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE ==
                    PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE &&
                 d3d10umd_d9state::PIPE_BLENDFACTOR_CONST_COLOR ==
                    PIPE_BLENDFACTOR_CONST_COLOR &&
                 d3d10umd_d9state::PIPE_BLENDFACTOR_ZERO ==
                    PIPE_BLENDFACTOR_ZERO &&
                 d3d10umd_d9state::PIPE_BLENDFACTOR_INV_SRC_COLOR ==
                    PIPE_BLENDFACTOR_INV_SRC_COLOR &&
                 d3d10umd_d9state::PIPE_BLENDFACTOR_INV_SRC_ALPHA ==
                    PIPE_BLENDFACTOR_INV_SRC_ALPHA &&
                 d3d10umd_d9state::PIPE_BLENDFACTOR_INV_DST_ALPHA ==
                    PIPE_BLENDFACTOR_INV_DST_ALPHA &&
                 d3d10umd_d9state::PIPE_BLENDFACTOR_INV_DST_COLOR ==
                    PIPE_BLENDFACTOR_INV_DST_COLOR &&
                 d3d10umd_d9state::PIPE_BLENDFACTOR_INV_CONST_COLOR ==
                    PIPE_BLENDFACTOR_INV_CONST_COLOR &&
                 d3d10umd_d9state::PIPE_BLENDFACTOR_SRC1_COLOR ==
                    PIPE_BLENDFACTOR_SRC1_COLOR &&
                 d3d10umd_d9state::PIPE_BLENDFACTOR_INV_SRC1_COLOR ==
                    PIPE_BLENDFACTOR_INV_SRC1_COLOR,
              "PIPE_BLENDFACTOR drift");

static_assert(d3d10umd_d9state::RS_ZENABLE == D3DRS_ZENABLE &&
                 d3d10umd_d9state::RS_SRCBLEND == D3DRS_SRCBLEND &&
                 d3d10umd_d9state::RS_DESTBLEND == D3DRS_DESTBLEND &&
                 d3d10umd_d9state::RS_SRCBLENDALPHA == D3DRS_SRCBLENDALPHA &&
                 d3d10umd_d9state::RS_DESTBLENDALPHA == D3DRS_DESTBLENDALPHA &&
                 d3d10umd_d9state::ZB_FALSE == D3DZB_FALSE &&
                 d3d10umd_d9state::ZB_TRUE == D3DZB_TRUE &&
                 d3d10umd_d9state::ZB_USEW == D3DZB_USEW,
              "render state value check drift");

static_assert(d3d10umd_d9wrap::RS_WRAP0 == D3DRS_WRAP0 &&
                 d3d10umd_d9wrap::RS_WRAP0 + 7 == D3DRS_WRAP7 &&
                 d3d10umd_d9wrap::RS_WRAP8 == D3DRS_WRAP8 &&
                 d3d10umd_d9wrap::RS_WRAP8 + 7 == D3DRS_WRAP15 &&
                 d3d10umd_d9wrap::WRAP_COORD_BITS ==
                    (D3DWRAPCOORD_0 | D3DWRAPCOORD_1 | D3DWRAPCOORD_2 |
                     D3DWRAPCOORD_3),
              "D3DRS_WRAP drift");
static_assert(d3d10umd_d9wrap::WRAP_GS_MAX_VARYINGS == PIPE_MAX_ATTRIBS,
              "WrapGsKey varying count drift");

static_assert(d3d10umd_d9state::PIPE_BLEND_ADD == PIPE_BLEND_ADD &&
                 d3d10umd_d9state::PIPE_BLEND_SUBTRACT == PIPE_BLEND_SUBTRACT &&
                 d3d10umd_d9state::PIPE_BLEND_REVERSE_SUBTRACT ==
                    PIPE_BLEND_REVERSE_SUBTRACT &&
                 d3d10umd_d9state::PIPE_BLEND_MIN == PIPE_BLEND_MIN &&
                 d3d10umd_d9state::PIPE_BLEND_MAX == PIPE_BLEND_MAX,
              "PIPE_BLEND drift");

static_assert(d3d10umd_d9state::MASK_R == PIPE_MASK_R &&
                 d3d10umd_d9state::MASK_G == PIPE_MASK_G &&
                 d3d10umd_d9state::MASK_B == PIPE_MASK_B &&
                 d3d10umd_d9state::MASK_A == PIPE_MASK_A,
              "PIPE_MASK drift");

/* 采样状态两侧取值的对齐。SDK 侧对着 d3d9types.h 的枚举与
 * 宏，PIPE 侧对着 p_defines.h 的枚举。 */
static_assert(d3d10umd_d9state::TEXADDRESS_WRAP == D3DTADDRESS_WRAP &&
                 d3d10umd_d9state::TEXADDRESS_MIRROR == D3DTADDRESS_MIRROR &&
                 d3d10umd_d9state::TEXADDRESS_CLAMP == D3DTADDRESS_CLAMP &&
                 d3d10umd_d9state::TEXADDRESS_BORDER == D3DTADDRESS_BORDER &&
                 d3d10umd_d9state::TEXADDRESS_MIRRORONCE ==
                    D3DTADDRESS_MIRRORONCE,
              "D3DTEXTUREADDRESS drift vs SDK");

static_assert(d3d10umd_d9state::TEXF_NONE == D3DTEXF_NONE &&
                 d3d10umd_d9state::TEXF_POINT == D3DTEXF_POINT &&
                 d3d10umd_d9state::TEXF_LINEAR == D3DTEXF_LINEAR &&
                 d3d10umd_d9state::TEXF_ANISOTROPIC == D3DTEXF_ANISOTROPIC &&
                 d3d10umd_d9state::TEXF_PYRAMIDALQUAD ==
                    D3DTEXF_PYRAMIDALQUAD &&
                 d3d10umd_d9state::TEXF_GAUSSIANQUAD == D3DTEXF_GAUSSIANQUAD,
              "D3DTEXTUREFILTERTYPE drift vs SDK");

static_assert(d3d10umd_d9state::STAGE_DMAPSAMPLER == D3DDMAPSAMPLER &&
                 d3d10umd_d9state::STAGE_VERTEXTEXTURE0 ==
                    D3DVERTEXTEXTURESAMPLER0 &&
                 d3d10umd_d9state::STAGE_VERTEXTEXTURE3 ==
                    D3DVERTEXTEXTURESAMPLER3,
              "vertex texture sampler slots drift vs SDK");

static_assert(d3d10umd_d9state::STAGE_VERTEXTEXTURE3 -
                    d3d10umd_d9state::STAGE_VERTEXTEXTURE0 + 1 ==
                 NINE_MAX_SAMPLERS_VS,
              "vertex sampler count drift");

static_assert(d3d10umd_d9state::STAGE_TEXTURE_COUNT ==
                 D3D9_TEXTURE_STAGE_COUNT,
              "texture stage array size drift");

static_assert(d3d10umd_d9state::FETCH4_MARKER ==
                 (UINT)D3D9FourCC('G', 'E', 'T', '4'),
              "FETCH4 marker drift vs reference frontend");

/* 流频率标志与槽位布局数字和真头对齐
 * （[SDK: shared/d3d9types.h 的 D3DSTREAMSOURCE_INDEXEDDATA 与
 * D3DSTREAMSOURCE_INSTANCEDATA]、D3D9NineShader.h 的 NINE_MAX_CONST_*）。 */
static_assert(d3d10umd_d9state::STREAMSOURCE_INDEXEDDATA ==
                    D3DSTREAMSOURCE_INDEXEDDATA &&
                 d3d10umd_d9state::STREAMSOURCE_INSTANCEDATA ==
                    D3DSTREAMSOURCE_INSTANCEDATA,
              "stream source freq flags drift vs SDK");

static_assert(d3d10umd_d9state::NINE_CONST_F_COUNT == NINE_MAX_CONST_F &&
                 d3d10umd_d9state::NINE_CONST_F_PS_COUNT ==
                    NINE_MAX_CONST_F_PS3 &&
                 d3d10umd_d9state::NINE_CONST_I_COUNT == NINE_MAX_CONST_I &&
                 d3d10umd_d9state::NINE_CONST_B_COUNT == NINE_MAX_CONST_B &&
                 d3d10umd_d9state::NINE_CONST_VS_SPE_COUNT ==
                    NINE_MAX_CONST_VS_SPE &&
                 d3d10umd_d9state::NINE_CONST_PS_SPE_COUNT ==
                    NINE_MAX_CONST_PS_SPE,
              "nine const slot layout drift vs D3D9NineShader.h");

static_assert(d3d10umd_d9state::PIPE_TEX_WRAP_REPEAT == PIPE_TEX_WRAP_REPEAT &&
                 d3d10umd_d9state::PIPE_TEX_WRAP_CLAMP == PIPE_TEX_WRAP_CLAMP &&
                 d3d10umd_d9state::PIPE_TEX_WRAP_CLAMP_TO_EDGE ==
                    PIPE_TEX_WRAP_CLAMP_TO_EDGE &&
                 d3d10umd_d9state::PIPE_TEX_WRAP_CLAMP_TO_BORDER ==
                    PIPE_TEX_WRAP_CLAMP_TO_BORDER &&
                 d3d10umd_d9state::PIPE_TEX_WRAP_MIRROR_REPEAT ==
                    PIPE_TEX_WRAP_MIRROR_REPEAT &&
                 d3d10umd_d9state::PIPE_TEX_WRAP_MIRROR_CLAMP ==
                    PIPE_TEX_WRAP_MIRROR_CLAMP &&
                 d3d10umd_d9state::PIPE_TEX_WRAP_MIRROR_CLAMP_TO_EDGE ==
                    PIPE_TEX_WRAP_MIRROR_CLAMP_TO_EDGE &&
                 d3d10umd_d9state::PIPE_TEX_WRAP_MIRROR_CLAMP_TO_BORDER ==
                    PIPE_TEX_WRAP_MIRROR_CLAMP_TO_BORDER,
              "PIPE_TEX_WRAP drift");

static_assert(d3d10umd_d9state::PIPE_TEX_FILTER_NEAREST ==
                    PIPE_TEX_FILTER_NEAREST &&
                 d3d10umd_d9state::PIPE_TEX_FILTER_LINEAR ==
                    PIPE_TEX_FILTER_LINEAR,
              "PIPE_TEX_FILTER drift");

static_assert(d3d10umd_d9state::PIPE_TEX_MIPFILTER_NEAREST ==
                    PIPE_TEX_MIPFILTER_NEAREST &&
                 d3d10umd_d9state::PIPE_TEX_MIPFILTER_LINEAR ==
                    PIPE_TEX_MIPFILTER_LINEAR &&
                 d3d10umd_d9state::PIPE_TEX_MIPFILTER_NONE ==
                    PIPE_TEX_MIPFILTER_NONE,
              "PIPE_TEX_MIPFILTER drift");

#include "pipe/p_state.h"
#include "tgsi/tgsi_ureg.h"
#include "D3D9WrapGs.h"
#include "util/bitscan.h"
#include "util/u_draw.h"
#include "util/format/u_format.h"
#include "util/u_inlines.h"
#include "util/u_gen_mipmap.h"
#include "util/u_sampler.h"
#include "util/u_upload_mgr.h"

#include "D3D9Platform.h"

#include <float.h>
#include <stdlib.h>

static float D3D9PointSize(const D3D9Device *device);

static constexpr UINT D3D9_DEFAULT_VERTEX_INPUT_BUFFER = 16;
/* 取 4 取样的私有标记在纯判定头（SamplerLodBias/SamplerFetch4Requested），
 * 这里只留别名给着色器翻译侧的状态键。 */
static constexpr UINT D3D9_SAMPLER_FETCH4 = d3d10umd_d9state::FETCH4_MARKER;

static bool
D3D9OrderedContextWorkerEnabled()
{
   static int enabled = -1;

   if (enabled < 0) {
      enabled = debug_get_bool_option(
         "D3D10UMD_D3D9_ORDERED_CONTEXT_WORKER", true) ? 1 : 0;
   }
   return enabled != 0;
}

/* 参考实现的异步绘制失败口（按后端回执消费失败），本项目没有对应机制：
 * 本函数恒返回 false，绘制仍然交 GPU。 */
static bool
D3D9ConsumeBackendDrawFailure(D3D9Device *device)
{
   (void)device;
   return false;
}

struct D3D9AutoUploadResources
{
   struct pipe_context *pipe = NULL;
   struct pipe_resource *resources[PIPE_MAX_ATTRIBS] = {};

   ~D3D9AutoUploadResources()
   {
      if (!pipe)
         return;

      for (UINT i = 0; i < ARRAYSIZE(resources); ++i)
         pipe_resource_release(pipe, resources[i]);
   }
};

static bool
D3D9ProjectionUsesZFog(const D3D9Device *device)
{
   const D3DMATRIX &projection = device->transforms[D3DTS_PROJECTION];

   return projection._34 == 0.0f && projection._44 == 1.0f;
}

static UINT
D3D9TranslatedPsFogKey(bool fog_enable, UINT fog_mode, bool zfog)
{
   return (fog_enable ? 1u : 0u) |
          ((fog_enable ? fog_mode : D3DFOG_NONE) << 1) |
          ((fog_enable && zfog ? 1u : 0u) << 3);
}

static UINT
D3D9TranslatedPsShadeKey(const D3D9Device *device)
{
   return device->render_states[D3DRS_SHADEMODE] == D3DSHADE_FLAT ?
      1u << 12 : 0u;
}

static bool
D3D9PixelShaderUsesPs1xSamplerTypes(const D3D9Object *shader)
{
   if (!shader || shader->kind != D3D9_OBJECT_SHADER ||
       shader->size < sizeof(UINT))
      return false;

   const UINT version = ((const UINT *)shader->data)[0];
   return (version >> 16) == 0xffff && ((version >> 8) & 0xff) < 2;
}

static UINT
D3D9Ps1xSamplerType(const D3D9Device *device, UINT stage)
{
   D3D9Resource *texture = D3D9CastResource(device->textures[stage]);
   if (!texture)
      return 0;

   struct pipe_resource *resource = texture->managed_source_pipe_resource ?
      texture->managed_source_pipe_resource :
      (texture->managed_default_pipe_resource ?
       texture->managed_default_pipe_resource : texture->pipe_resource);
   if (!resource)
      return 0;

   switch (resource->target) {
   case PIPE_TEXTURE_1D:
   case PIPE_TEXTURE_1D_ARRAY:
      return 1;
   case PIPE_TEXTURE_3D:
      return 3;
   case PIPE_TEXTURE_CUBE:
   case PIPE_TEXTURE_CUBE_ARRAY:
      return 2;
   default:
      return 0;
   }
}

static uint32_t
D3D9TranslatedPs1xSamplerTypes(const D3D9Device *device)
{
   uint32_t types = 0;
   const UINT count = MIN2((UINT)ARRAYSIZE(device->textures),
                           (UINT)NINE_MAX_SAMPLERS);

   for (UINT stage = 0; stage < count; ++stage)
      types |= D3D9Ps1xSamplerType(device, stage) << (stage * 2);

   return types;
}

static uint64_t
D3D9SmSamplerTypeFromTexture(const D3D9Resource *texture)
{
   if (!texture)
      return 0;

   struct pipe_resource *resource = texture->managed_source_pipe_resource ?
      texture->managed_source_pipe_resource :
      (texture->managed_default_pipe_resource ?
       texture->managed_default_pipe_resource : texture->pipe_resource);
   if (!resource)
      return 0;

   switch (resource->target) {
   case PIPE_TEXTURE_1D:
   case PIPE_TEXTURE_1D_ARRAY:
      return NINED3DSTT_1D;
   case PIPE_TEXTURE_3D:
      return NINED3DSTT_VOLUME;
   case PIPE_TEXTURE_CUBE:
   case PIPE_TEXTURE_CUBE_ARRAY:
      return NINED3DSTT_CUBE;
   default:
      return NINED3DSTT_2D;
   }
}

static void
D3D9TranslatedPsSamplerTypeOverrides(const D3D9Device *device,
                                     uint16_t sampler_mask,
                                     uint64_t *types,
                                     uint16_t *mask)
{
   *types = 0;
   *mask = 0;

   const UINT count = MIN2((UINT)ARRAYSIZE(device->textures),
                           (UINT)NINE_MAX_SAMPLERS_PS);
   for (UINT stage = 0; stage < count; ++stage) {
      if (!(sampler_mask & (1u << stage)))
         continue;

      D3D9Resource *texture = D3D9CastResource(device->textures[stage]);
      if (!texture)
         continue;

      *types |= D3D9SmSamplerTypeFromTexture(texture) << (stage * 3);
      *mask |= 1u << stage;
   }
}

static void
D3D9TranslatedPsFetch4(const D3D9Device *device, uint16_t sampler_mask,
                       uint16_t *fetch4, uint16_t *fetch4_ati1,
                       uint16_t *fetch4_projected_fallback)
{
   *fetch4 = 0;
   *fetch4_ati1 = 0;
   *fetch4_projected_fallback = 0;
   const UINT count = MIN2((UINT)ARRAYSIZE(device->texture_stage_states),
                           (UINT)NINE_MAX_SAMPLERS_PS);

   for (UINT stage = 0; stage < count; ++stage) {
      if ((sampler_mask & (1u << stage)) &&
          device->texture_stage_states[stage][D3DDDITSS_MIPMAPLODBIAS] ==
          D3D9_SAMPLER_FETCH4) {
         *fetch4 |= 1u << stage;

         D3D9Resource *texture = D3D9CastResource(device->textures[stage]);
         if (!texture)
            continue;

         if (texture->format == D3D9_FMT_ATI1)
            *fetch4_ati1 |= 1u << stage;
         else if (texture->format == D3DDDIFMT_A8R8G8B8)
            *fetch4_projected_fallback |= 1u << stage;
      }
   }
}

static UINT
D3D9DeclTypeComponentCount(BYTE type)
{
   switch (type) {
   case D3DDECLTYPE_FLOAT1:
      return 1;
   case D3DDECLTYPE_FLOAT2:
   case D3DDECLTYPE_SHORT2:
   case D3DDECLTYPE_SHORT2N:
   case D3DDECLTYPE_USHORT2N:
   case D3DDECLTYPE_FLOAT16_2:
      return 2;
   case D3DDECLTYPE_FLOAT3:
   case D3DDECLTYPE_DEC3N:
      return 3;
   case D3DDECLTYPE_FLOAT4:
   case D3DDECLTYPE_D3DCOLOR:
   case D3DDECLTYPE_UBYTE4:
   case D3DDECLTYPE_SHORT4:
   case D3DDECLTYPE_UBYTE4N:
   case D3DDECLTYPE_SHORT4N:
   case D3DDECLTYPE_USHORT4N:
   case D3DDECLTYPE_UDEC3:
   case D3DDECLTYPE_FLOAT16_4:
      return 4;
   default:
      return 0;
   }
}

static UINT
D3D9TexcoordDeclComponentCount(const D3D9Device *device, UINT index)
{
   const D3D9Object *decl = device ?
      (const D3D9Object *)device->vertex_shader_decl : NULL;
   if (!decl || decl->kind != D3D9_OBJECT_VERTEX_DECL)
      return 0;

   const D3DDDIVERTEXELEMENT *elements =
      (const D3DDDIVERTEXELEMENT *)decl->data;
   const UINT element_count = (UINT)(decl->size / sizeof(*elements));

   for (UINT i = 0; i < element_count; ++i) {
      const D3DDDIVERTEXELEMENT *element = &elements[i];
      if (element->Stream == 0xff || element->Type == D3DDECLTYPE_UNUSED)
         break;
      if (element->Usage == D3DDECLUSAGE_TEXCOORD &&
          element->UsageIndex == index)
         return D3D9DeclTypeComponentCount(element->Type);
   }

   return 0;
}

static uint8_t
D3D9TranslatedPsProjected(const D3D9Device *device)
{
   uint8_t projected = 0;
   const bool app_vs = device->vertex_shader_func != NULL;

   for (UINT stage = 0; stage < 4; ++stage) {
      const UINT flags =
         device->texture_stage_states[stage][D3DDDITSS_TEXTURETRANSFORMFLAGS];
      if (!(flags & D3DTTFF_PROJECTED))
         continue;

      /* 应用自带顶点着色器时，D3D9 按着色器输出坐标投影 ps_1.x 的纹理
       * 取样；固定功能的 COUNT 位只描述固定功能纹理变换的输出尺寸。 */
      UINT count = app_vs ? D3DTTFF_COUNT4 : (flags & 0xff);
      if (count < D3DTTFF_COUNT1 || count > D3DTTFF_COUNT4)
         count = D3D9TexcoordDeclComponentCount(device, stage);
      if (count < D3DTTFF_COUNT1 || count > D3DTTFF_COUNT4)
         count = D3DTTFF_COUNT4;

      projected |= (uint8_t)((count - 1) << (2 * stage));
   }

   return projected;
}
static void
D3D9StoreFloat(uint32_t *dst, float value)
{
   memcpy(dst, &value, sizeof(value));
}

static void
D3D9OverlayNineLocalFloatConstants(uint32_t (*constants)[4],
                                   unsigned max_consts,
                                   const struct nine_range *ranges,
                                   const float *data)
{
   unsigned src = 0;

   if (!constants || !data)
      return;

   for (const struct nine_range *range = ranges; range; range = range->next) {
      for (int slot = range->bgn; slot < range->end; ++slot, ++src) {
         if (slot >= 0 && (unsigned)slot < max_consts)
            memcpy(constants[slot], &data[src * 4], sizeof(constants[slot]));
      }
   }
}

static void
D3D9StoreNineIntConstant(uint32_t dst[4], const INT src[4],
                         bool native_integers)
{
   if (native_integers) {
      memcpy(dst, src, sizeof(uint32_t[4]));
      return;
   }

   for (unsigned c = 0; c < 4; ++c) {
      const float value = (float)src[c];
      memcpy(&dst[c], &value, sizeof(value));
   }
}

static void
D3D9StoreNineBoolConstant(uint32_t dst[4], const BOOL *src,
                          bool native_integers)
{
   for (unsigned c = 0; c < 4; ++c) {
      if (native_integers) {
         dst[c] = src[c] ? 0xffffffffu : 0u;
      } else {
         const float value = src[c] ? 1.0f : 0.0f;
         memcpy(&dst[c], &value, sizeof(value));
      }
   }
}

/* 槽位布局解码在纯判定头（NineVsSlotDecode/NinePsSlotDecode，D9-SHD-CONST），
 * 两个 StoreNine*ConstantSlot 按解码结果分派；布局数字的对齐断言在文件头。
 * VOID（超出布局）的槽不写，缓冲建出时已清零。 */
static void
D3D9StoreNineVsConstantSlot(D3D9Device *device, uint32_t dst[4],
                            unsigned slot, bool native_integers)
{
   const d3d10umd_d9state::NineConstSlot decoded =
      d3d10umd_d9state::NineVsSlotDecode(slot);

   switch (decoded.region) {
   case d3d10umd_d9state::NINE_SLOT_FLOAT:
      memcpy(dst, device->vs_float_constants[decoded.index],
             sizeof(uint32_t[4]));
      return;
   case d3d10umd_d9state::NINE_SLOT_INT:
      D3D9StoreNineIntConstant(dst, device->vs_int_constants[decoded.index],
                               native_integers);
      return;
   case d3d10umd_d9state::NINE_SLOT_BOOL:
      D3D9StoreNineBoolConstant(
         dst, &device->vs_bool_constants[decoded.index * 4],
         native_integers);
      return;
   case d3d10umd_d9state::NINE_SLOT_SPECIAL: {
      const unsigned special = decoded.index;

      if (special < ARRAYSIZE(device->clip_planes)) {
         D3D9StoreFloat(&dst[0], device->clip_planes[special][0]);
         D3D9StoreFloat(&dst[1], device->clip_planes[special][1]);
         D3D9StoreFloat(&dst[2], device->clip_planes[special][2]);
         D3D9StoreFloat(&dst[3], device->clip_planes[special][3]);
      } else if (special == 8) {
         const float point_size = D3D9PointSize(device);
         memcpy(&dst[0], &point_size, sizeof(point_size));
      } else if (special == 9) {
         const float width = device->viewport.Width ?
            (float)device->viewport.Width : 1.0f;
         const float height = device->viewport.Height ?
            (float)device->viewport.Height : 1.0f;
         const float min_z = device->zrange.MinZ;
         const float max_z = device->zrange.MaxZ ? device->zrange.MaxZ : 1.0f;
         const float scale_x = width / 2.0f;
         const float scale_y = -height / 2.0f;
         const float scale_z = max_z - min_z;
         const float inv_scale_x = scale_x != 0.0f ? 1.0f / scale_x : 1.0f;
         const float inv_scale_y = scale_y != 0.0f ? 1.0f / scale_y : 1.0f;
         const float inv_scale_z = scale_z != 0.0f ? 1.0f / scale_z : 1.0f;

         D3D9StoreFloat(&dst[0], inv_scale_x);
         D3D9StoreFloat(&dst[1], inv_scale_y);
         D3D9StoreFloat(&dst[2], inv_scale_z);
         D3D9StoreFloat(&dst[3], 1.0f);
      } else if (special == 10) {
         const float width = device->viewport.Width ?
            (float)device->viewport.Width : 1.0f;
         const float height = device->viewport.Height ?
            (float)device->viewport.Height : 1.0f;
         const float min_z = device->zrange.MinZ;
         const float half_width = width / 2.0f;
         const float half_height = height / 2.0f;
         const float translate_x = half_width + (float)device->viewport.X;
         const float translate_y = half_height + (float)device->viewport.Y;

         D3D9StoreFloat(&dst[0], translate_x);
         D3D9StoreFloat(&dst[1], translate_y);
         D3D9StoreFloat(&dst[2], min_z);
         D3D9StoreFloat(&dst[3], 0.0f);
      }
      break;
   }
   case d3d10umd_d9state::NINE_SLOT_VOID:
      return;
   }
}

static void
D3D9StoreNinePsConstantSlot(D3D9Device *device, uint32_t dst[4],
                            unsigned slot, bool native_integers)
{
   const d3d10umd_d9state::NineConstSlot decoded =
      d3d10umd_d9state::NinePsSlotDecode(slot);

   switch (decoded.region) {
   case d3d10umd_d9state::NINE_SLOT_FLOAT:
      memcpy(dst, device->ps_float_constants[decoded.index],
             sizeof(uint32_t[4]));
      return;
   case d3d10umd_d9state::NINE_SLOT_INT:
      D3D9StoreNineIntConstant(dst, device->ps_int_constants[decoded.index],
                               native_integers);
      return;
   case d3d10umd_d9state::NINE_SLOT_BOOL:
      D3D9StoreNineBoolConstant(
         dst, &device->ps_bool_constants[decoded.index * 4],
         native_integers);
      return;
   case d3d10umd_d9state::NINE_SLOT_SPECIAL: {
      const unsigned special = decoded.index;

      if (special < 8) {
         dst[0] = device->texture_stage_states[special][D3DTSS_BUMPENVMAT00];
         dst[1] = device->texture_stage_states[special][D3DTSS_BUMPENVMAT01];
         dst[2] = device->texture_stage_states[special][D3DTSS_BUMPENVMAT10];
         dst[3] = device->texture_stage_states[special][D3DTSS_BUMPENVMAT11];
      } else if (special < 12) {
         const unsigned stage = (special - 8) * 2;

         dst[0] = device->texture_stage_states[stage][D3DTSS_BUMPENVLSCALE];
         dst[1] = device->texture_stage_states[stage][D3DTSS_BUMPENVLOFFSET];
         dst[2] =
            device->texture_stage_states[stage + 1][D3DTSS_BUMPENVLSCALE];
         dst[3] =
            device->texture_stage_states[stage + 1][D3DTSS_BUMPENVLOFFSET];
      } else if (special == 12) {
         const UINT color = device->render_states[D3DRS_FOGCOLOR];
         const float r = (float)((color >> 16) & 0xff) / 255.0f;
         const float g = (float)((color >> 8) & 0xff) / 255.0f;
         const float b = (float)(color & 0xff) / 255.0f;
         const float a = (float)((color >> 24) & 0xff) / 255.0f;

         D3D9StoreFloat(&dst[0], r);
         D3D9StoreFloat(&dst[1], g);
         D3D9StoreFloat(&dst[2], b);
         D3D9StoreFloat(&dst[3], a);
      } else if (special == 13) {
         const float fog_start = d3d10umd_d9state::RenderStateFloat(
            device->render_states[D3DRS_FOGSTART]);
         const float fog_end = d3d10umd_d9state::RenderStateFloat(
            device->render_states[D3DRS_FOGEND]);
         const float fog_density = d3d10umd_d9state::RenderStateFloat(
            device->render_states[D3DRS_FOGDENSITY]);
         const UINT fog_mode =
            device->render_states[D3DRS_FOGTABLEMODE] & 0x3;
         const float denom = fog_end - fog_start;
         const float fog_coeff = denom != 0.0f ? 1.0f / denom : FLT_MAX;

         if (fog_mode == D3DFOG_LINEAR) {
            D3D9StoreFloat(&dst[0], fog_end);
            D3D9StoreFloat(&dst[1], fog_coeff);
         } else {
            D3D9StoreFloat(&dst[0], fog_density);
         }
         D3D9StoreFloat(&dst[2], fog_density);
      } else if (special == 14) {
         const float alpha_ref =
            (float)(device->render_states[D3DRS_ALPHAREF] & 0xff) / 255.0f;

         D3D9StoreFloat(&dst[0], alpha_ref);
      }
      break;
   }
   case d3d10umd_d9state::NINE_SLOT_VOID:
      return;
   }
}

static void *
D3D9TranslatedVsState(const D3D9Device *device)
{
   const D3D9Object *shader =
      (const D3D9Object *)device->vertex_shader_func;

   if (!shader || shader->kind != D3D9_OBJECT_SHADER)
      return NULL;

   return shader->translated_vs_cso;
}

static void *
D3D9TranslatedPsState(const D3D9Device *device)
{
   const D3D9Object *shader =
      (const D3D9Object *)device->pixel_shader;

   if (!shader || shader->kind != D3D9_OBJECT_SHADER)
      return NULL;

   return shader->translated_ps_cso;
}

static bool
D3D9ActiveVertexDeclHasPositionT(const D3D9Device *device);

static bool
D3D9CanUsePositionTDiffuseFixedFunction(const D3D9Device *device);

static bool
D3D9InitPositionTTexture0RuntimePsFixedFunctionVsInfo(
   const D3D9Device *device, const D3D9Object *ps, D3D9Object *vs_shader);

static bool
D3D9CanUsePositionTPsInputFixedFunction(const D3D9Device *device);

static bool
D3D9NoBoundTextures(const D3D9Device *device)
{
   if (!device)
      return false;

   for (UINT i = 0; i < ARRAYSIZE(device->textures); ++i) {
      if (device->textures[i])
         return false;
   }

   return true;
}

static HRESULT
D3D9UpdateTranslatedShaderState(D3D9Device *device)
{
   const bool fog_enable = device->render_states[D3DRS_FOGENABLE] != 0;
   const bool position_t = D3D9ActiveVertexDeclHasPositionT(device);
   const bool zfog = D3D9ProjectionUsesZFog(device);
   const UINT fog_mode = device->render_states[D3DRS_FOGTABLEMODE] & 0x3;
   const uint8_t projected = D3D9TranslatedPsProjected(device);
   const uint8_t clip_plane_mask =
      (uint8_t)(device->render_states[D3DRS_CLIPPLANEENABLE] & 0xff);

   D3D9Object *ps = (D3D9Object *)device->pixel_shader;
   if (ps && ps->kind == D3D9_OBJECT_SHADER) {
      const uint32_t sampler_ps1xtypes =
         D3D9PixelShaderUsesPs1xSamplerTypes(ps) ?
         D3D9TranslatedPs1xSamplerTypes(device) : 0;
      uint64_t sampler_type_overrides;
      uint16_t sampler_type_override_mask;
      D3D9TranslatedPsSamplerTypeOverrides(device,
                                           ps->translated_ps_sampler_mask,
                                           &sampler_type_overrides,
                                           &sampler_type_override_mask);
      uint16_t fetch4;
      uint16_t fetch4_ati1;
      uint16_t fetch4_projected_fallback;
      D3D9TranslatedPsFetch4(device, ps->translated_ps_sampler_mask, &fetch4,
                             &fetch4_ati1, &fetch4_projected_fallback);
      const UINT key = D3D9TranslatedPsFogKey(fog_enable, fog_mode, zfog) |
         ((UINT)projected << 4) | D3D9TranslatedPsShadeKey(device) |
         (sampler_ps1xtypes << 13);
      /* alpha 测试的使能与函数进翻译键（位段独立存
        * translated_ps_alpha_key，translated_ps_key 低位已占满），变化触发
        * 重翻；参考值 ALPHAREF 走特殊常量槽 14 逐绘制现取，不触发。 */
      const UINT alpha_key = d3d10umd_d9state::AlphaTestKeyBits(
         device->render_states[D3DRS_ALPHATESTENABLE],
         device->render_states[D3DRS_ALPHAFUNC]);
      if (ps->translated_ps_key != key ||
          ps->translated_ps_alpha_key != alpha_key ||
          ps->translated_ps_sampler_type_overrides !=
          sampler_type_overrides ||
          ps->translated_ps_sampler_type_override_mask !=
          sampler_type_override_mask ||
          ps->translated_ps_fetch4 != fetch4 ||
          ps->translated_ps_fetch4_ati1 != fetch4_ati1 ||
          ps->translated_ps_fetch4_projected_fallback !=
          fetch4_projected_fallback) {
         HRESULT hr = D3D9TranslatePixelShaderForState(device, ps, fog_enable,
                                                       fog_mode, zfog,
                                                       projected,
                                                       sampler_ps1xtypes,
                                                       sampler_type_overrides,
                                                       sampler_type_override_mask,
                                                       fetch4, fetch4_ati1,
                                                       fetch4_projected_fallback,
                                                       device->render_states[D3DRS_ALPHATESTENABLE] != 0,
                                                       device->render_states[D3DRS_ALPHAFUNC]);
         if (FAILED(hr))
            return hr;
      }
   }

   /* 顶点着色器在像素着色器之后翻：GENERIC 输出按像素着色器的换槽表取槽
    *（D3D9Varying.h），表随像素着色器的翻译结果给出。没有像素着色器（固定功能）
    * 或 ps<3 时表是空的。 */
   const struct d3d9_varying_map *varying_map =
      ps && ps->kind == D3D9_OBJECT_SHADER && ps->translated_ps_cso ?
         &ps->translated_ps_varying_map : NULL;
   struct d3d9_varying_map empty_map;
   d3d9_varying_map_init(&empty_map);
   D3D9Object *vs = (D3D9Object *)device->vertex_shader_func;
   if (vs && vs->kind == D3D9_OBJECT_SHADER) {
      /* 键与翻译入口同一处算（纯判定头），变体裁剪时按它
       * 命中缓存，不再每次重翻。换槽表与键一起比。 */
      const UINT key = d3d10umd_d9state::VertexShaderTranslateKey(
         fog_enable, position_t, clip_plane_mask);
      if (vs->translated_vs_key != key ||
          !d3d9_varying_map_equal(&vs->translated_vs_varying_map,
                                  varying_map ? varying_map : &empty_map)) {
         HRESULT hr =
            D3D9TranslateVertexShaderForState(device, vs, fog_enable,
                                              position_t, clip_plane_mask,
                                              varying_map);
         if (FAILED(hr))
            return hr;
      }
   }

   return S_OK;
}

static bool
D3D9HasTranslatedShaderPair(const D3D9Device *device)
{
   return D3D9TranslatedVsState(device) && D3D9TranslatedPsState(device);
}

static bool
D3D9TranslatedShaderPairIsRuntimeFixedFunction(const D3D9Device *device)
{
   const D3D9Object *vs =
      (const D3D9Object *)device->vertex_shader_func;
   const D3D9Object *ps =
      (const D3D9Object *)device->pixel_shader;

   return D3D9HasTranslatedShaderPair(device) &&
          D3D9ShaderHasRuntimeFixedFunctionComment(vs) &&
          D3D9ShaderHasRuntimeFixedFunctionComment(ps);
}

/* 绘制没有翻译好的 VS/PS 对时不能把 E_NOTIMPL 交回运行时。
 * d3d9.dll 的命令缓冲工作线程把任何 DDI 失败的返回码记进设备的错误字段，
 * 应用的下一次 Present 直接把它交回并把字段清零，不调驱动的 pfnPresent1
 * （反汇编与开发板读数见 rk3588gpu-win/docs/d3d9/device/README.md 的"DDI 返回失败时运行时
 * 怎样处理"）。这里跳过这一笔、写原因与当时的着色器句柄，返回
 * S_OK，让后续的 Present 到达驱动；画面缺这一笔由查看日志的人按原因追
 * （没有着色器对说明程序没绑定着色器，也不是运行时转出的固定功能着色器
 * ——后者带 $FF 注释，见 rk3588gpu-win/docs/d3d9/shaders/translate/README.md）。运行时的
 * `$FF` 像素着色器配已变换顶点、没有顶点着色器的绘制不到这里：顶点阶段由
 * D3D9CanUsePositionTRuntimePsFixedFunction 一路生成。
 * 驱动不猜程序想用哪一组着色器：程序视角的当前绑定只有运行时知道，按
 * "最后创建"之类的近似选一组会画出错误的颜色与混合。原因行带上本设备
 * 收到的 Create* 与 Set* 次数：create>0 而 set=0 说明运行时从未把绑定交给
 * 驱动，set>0 说明交过、此后被解绑或删掉。原因行在第 1、2、4、8……次跳过
 * 时各写一次，次数按 2 的幂增长，长时间运行也只有几十行，又能看出计数
 * 是否随帧变化。 */
static HRESULT
D3D9SkipDrawWithoutShaderPair(D3D9Device *device, UINT primitive_type,
                              UINT vertex_count, bool indexed)
{
   if (!device)
      return S_OK;
   const unsigned n = ++device->bind_calls.skipped_draws;
   if (n & (n - 1))
      return S_OK;
   D3D9Warnf("unsupported D3D9 draw without a translated VS/PS pair "
             "owner=d3d9-draw reason=no-translated-vs-ps-pair "
             "action=skip-draw skipped=%u primitive=%u vertices=%u "
             "indexed=%u vs=%p ps=%p decl=%p create_vs=%u create_ps=%u "
             "create_decl=%u set_vs=%u set_ps=%u set_decl=%u "
             "set_render_state=%u set_texture=%u\n",
             n, primitive_type, vertex_count, indexed ? 1u : 0u,
             (void *)device->vertex_shader_func, (void *)device->pixel_shader,
             (void *)device->vertex_shader_decl,
             device->bind_calls.create_vs, device->bind_calls.create_ps,
             device->bind_calls.create_decl, device->bind_calls.set_vs,
             device->bind_calls.set_ps, device->bind_calls.set_decl,
             device->bind_calls.set_render_state,
             device->bind_calls.set_texture);
   return S_OK;
}

static bool
D3D9ActiveVertexDeclHasPositionT(const D3D9Device *device)
{
   const D3D9Object *decl = device ?
      (const D3D9Object *)device->vertex_shader_decl : NULL;
   if (!decl || decl->kind != D3D9_OBJECT_VERTEX_DECL)
      return false;

   const D3DDDIVERTEXELEMENT *elements =
      (const D3DDDIVERTEXELEMENT *)decl->data;
   const UINT element_count = (UINT)(decl->size / sizeof(*elements));

   for (UINT i = 0; i < element_count; ++i) {
      const D3DDDIVERTEXELEMENT *element = &elements[i];
      if (element->Stream == 0xff || element->Type == D3DDECLTYPE_UNUSED)
         break;
      if (element->Usage == D3DDECLUSAGE_POSITIONT &&
          element->UsageIndex == 0)
         return true;
   }

   return false;
}

static bool
D3D9TranslatedVsOutputsPointSize(const D3D9Device *device)
{
   const D3D9Object *shader =
      (const D3D9Object *)device->vertex_shader_func;

   return shader && shader->kind == D3D9_OBJECT_SHADER &&
          shader->translated_vs_cso &&
          shader->translated_vs_outputs_point_size;
}

static enum mesa_prim
D3D9PrimitiveToPipe(D3DPRIMITIVETYPE primitive)
{
   switch (primitive) {
   case D3DPT_POINTLIST:
      return MESA_PRIM_POINTS;
   case D3DPT_LINELIST:
      return MESA_PRIM_LINES;
   case D3DPT_LINESTRIP:
      return MESA_PRIM_LINE_STRIP;
   case D3DPT_TRIANGLELIST:
      return MESA_PRIM_TRIANGLES;
   case D3DPT_TRIANGLESTRIP:
      return MESA_PRIM_TRIANGLE_STRIP;
   case D3DPT_TRIANGLEFAN:
      return MESA_PRIM_TRIANGLE_FAN;
   default:
      return MESA_PRIM_COUNT;
   }
}

static UINT
D3D9PrimitiveVertexCount(D3DPRIMITIVETYPE primitive, UINT primitive_count)
{
   switch (primitive) {
   case D3DPT_POINTLIST:
      return primitive_count;
   case D3DPT_LINELIST:
      return primitive_count * 2;
   case D3DPT_LINESTRIP:
      return primitive_count + 1;
   case D3DPT_TRIANGLELIST:
      return primitive_count * 3;
   case D3DPT_TRIANGLESTRIP:
   case D3DPT_TRIANGLEFAN:
      return primitive_count + 2;
   default:
      return 0;
   }
}

/* D3DCMPFUNC、D3DSTENCILOP、D3DBLEND、D3DBLENDOP、D3DCULL、D3DFILLMODE、
 * D3DCOLORWRITEENABLE 与 D3DCOLOR 到 gallium 取值的换算收进纯判定头
 * D3D9StateConvert.h，本文件直接调它。 */
static enum pipe_format
D3D9DeclTypeToPipeFormat(UINT type)
{
   switch (type) {
   case D3DDECLTYPE_FLOAT1:
      return PIPE_FORMAT_R32_FLOAT;
   case D3DDECLTYPE_FLOAT2:
      return PIPE_FORMAT_R32G32_FLOAT;
   case D3DDECLTYPE_FLOAT3:
      return PIPE_FORMAT_R32G32B32_FLOAT;
   case D3DDECLTYPE_FLOAT4:
      return PIPE_FORMAT_R32G32B32A32_FLOAT;
   case D3DDECLTYPE_D3DCOLOR:
      return PIPE_FORMAT_B8G8R8A8_UNORM;
   case D3DDECLTYPE_UBYTE4:
      return PIPE_FORMAT_R8G8B8A8_USCALED;
   case D3DDECLTYPE_SHORT2:
      return PIPE_FORMAT_R16G16_SSCALED;
   case D3DDECLTYPE_SHORT4:
      return PIPE_FORMAT_R16G16B16A16_SSCALED;
   case D3DDECLTYPE_UBYTE4N:
      return PIPE_FORMAT_R8G8B8A8_UNORM;
   case D3DDECLTYPE_SHORT2N:
      return PIPE_FORMAT_R16G16_SNORM;
   case D3DDECLTYPE_SHORT4N:
      return PIPE_FORMAT_R16G16B16A16_SNORM;
   case D3DDECLTYPE_USHORT2N:
      return PIPE_FORMAT_R16G16_UNORM;
   case D3DDECLTYPE_USHORT4N:
      return PIPE_FORMAT_R16G16B16A16_UNORM;
   case D3DDECLTYPE_FLOAT16_2:
      return PIPE_FORMAT_R16G16_FLOAT;
   case D3DDECLTYPE_FLOAT16_4:
      return PIPE_FORMAT_R16G16B16A16_FLOAT;
   default:
      return PIPE_FORMAT_NONE;
   }
}

static uint16_t
D3D9DeclElementUsage(const D3DDDIVERTEXELEMENT *element)
{
   return nine_d3d9_to_nine_declusage(element->Usage, element->UsageIndex);
}

static bool
D3D9PositionTDiffuseDeclOnly(const D3D9Device *device)
{
   if (!device)
      return false;

   const D3D9Object *decl = (const D3D9Object *)device->vertex_shader_decl;
   if (!decl || decl->kind != D3D9_OBJECT_VERTEX_DECL)
      return false;

   const D3DDDIVERTEXELEMENT *elements =
      (const D3DDDIVERTEXELEMENT *)decl->data;
   const UINT element_count = (UINT)(decl->size / sizeof(*elements));
   bool position_t = false;
   bool color0 = false;

   for (UINT i = 0; i < element_count; ++i) {
      const D3DDDIVERTEXELEMENT *element = &elements[i];
      if (element->Stream == 0xff || element->Type == D3DDECLTYPE_UNUSED)
         break;

      const uint16_t usage = D3D9DeclElementUsage(element);
      if (usage == NINE_DECLUSAGE_i(POSITIONT, 0) &&
          element->Type == D3DDECLTYPE_FLOAT4) {
         position_t = true;
      } else if (usage == NINE_DECLUSAGE_i(COLOR, 0) &&
                 element->Type == D3DDECLTYPE_D3DCOLOR) {
         color0 = true;
      } else {
         return false;
      }
   }

   return position_t && color0;
}

static bool
D3D9CanUsePositionTDiffuseFixedFunction(const D3D9Device *device)
{
   return device && !device->vertex_shader_func && D3D9NoBoundTextures(device) &&
          D3D9PositionTDiffuseDeclOnly(device);
}

static bool
D3D9InitPositionTTexture0RuntimePsFixedFunctionVsInfo(
   const D3D9Device *device, const D3D9Object *ps, D3D9Object *vs_shader)
{
   if (!device || !ps || !vs_shader || !device->pixel_shader ||
       !device->textures[0])
      return false;
   if (ps->kind != D3D9_OBJECT_SHADER || !ps->translated_ps_cso ||
       !D3D9ShaderHasRuntimeFixedFunctionComment(ps))
      return false;

   for (UINT i = 1; i < ARRAYSIZE(device->textures); ++i) {
      if (device->textures[i])
         return false;
   }

   if ((ps->translated_ps_sampler_mask & 1) == 0 ||
       ps->translated_ps_sampler_targets[0] != TGSI_TEXTURE_2D)
      return false;

   const D3D9Object *decl = (const D3D9Object *)device->vertex_shader_decl;
   if (!decl || decl->kind != D3D9_OBJECT_VERTEX_DECL)
      return false;

   const D3DDDIVERTEXELEMENT *elements =
      (const D3DDDIVERTEXELEMENT *)decl->data;
   const UINT element_count = (UINT)(decl->size / sizeof(*elements));
   uint16_t position_usage = NINE_DECLUSAGE_NONE;
   bool texcoord0 = false;

   for (UINT i = 0; i < element_count; ++i) {
      const D3DDDIVERTEXELEMENT *element = &elements[i];
      if (element->Stream == 0xff || element->Type == D3DDECLTYPE_UNUSED)
         break;

      const uint16_t usage = D3D9DeclElementUsage(element);
      if (usage == NINE_DECLUSAGE_i(POSITIONT, 0) &&
          element->Type == D3DDECLTYPE_FLOAT4) {
         position_usage = usage;
      } else if (usage == NINE_DECLUSAGE_i(TEXCOORD, 0) &&
                 element->Type == D3DDECLTYPE_FLOAT2) {
         texcoord0 = true;
      } else {
         return false;
      }
   }

   if (position_usage == NINE_DECLUSAGE_NONE || !texcoord0)
      return false;

   memset(vs_shader, 0, sizeof(*vs_shader));
   vs_shader->kind = D3D9_OBJECT_SHADER;
   vs_shader->translated_vs_num_inputs = 2;
   vs_shader->translated_vs_input_map[0] = position_usage;
   vs_shader->translated_vs_input_map[1] = NINE_DECLUSAGE_i(TEXCOORD, 0);
   return true;
}

static_assert(D3D9_VARYING_SEM_POSITION == TGSI_SEMANTIC_POSITION &&
                 D3D9_VARYING_SEM_COLOR == TGSI_SEMANTIC_COLOR &&
                 D3D9_VARYING_SEM_PSIZE == TGSI_SEMANTIC_PSIZE &&
                 D3D9_VARYING_SEM_GENERIC == TGSI_SEMANTIC_GENERIC &&
                 D3D9_VARYING_SEM_TEXCOORD == TGSI_SEMANTIC_TEXCOORD,
              "D3D9Varying.h semantics match enum tgsi_semantic");

/* 前端生成的着色器（POSITIONT 顶点着色器、大点与坐标环绕几何着色器）写给像素
 * 着色器的一项输出：用途码换成 TGSI 语义与下标，与 nine 翻译器同一份式子
 *（D3D9Varying.h）。GENERIC 的下标按像素着色器 ps 的换槽表取槽（ps<3 与没有
 * 像素着色器时表是空的）。用途做不了 varying、或像素着色器不读这一项时返回
 * false。 */
static bool
D3D9NineDeclUsageToTgsi(const D3D9Device *device, const D3D9Object *ps,
                        uint16_t usage, unsigned *semantic, unsigned *index)
{
   const bool want_texcoord = device->screen->caps.tgsi_texcoord;

   if (!d3d9_varying_semantic(usage, want_texcoord, semantic, index))
      return false;
   if (*semantic != TGSI_SEMANTIC_GENERIC)
      return true;

   const unsigned slot = d3d9_varying_output_slot(
      ps ? &ps->translated_ps_varying_map : NULL, usage, *index);
   if (slot == D3D9_VARYING_DROP)
      return false;
   *index = slot;
   return true;
}

static bool
D3D9AppendUniqueVsInput(D3D9Object *shader, uint16_t usage)
{
   if (usage == NINE_DECLUSAGE_NONE)
      return true;

   for (UINT i = 0; i < shader->translated_vs_num_inputs; ++i) {
      if (shader->translated_vs_input_map[i] == usage)
         return true;
   }

   if (shader->translated_vs_num_inputs >=
       ARRAYSIZE(shader->translated_vs_input_map))
      return false;

   shader->translated_vs_input_map[shader->translated_vs_num_inputs++] = usage;
   return true;
}

/* 像素着色器实际读的输入，按 nine 的声明用途列出。ps>=3 取 DCL 输入表；
 * ps<3 没有 DCL 输入表（input_map 为空），按翻译器记下的颜色与纹理坐标掩码
 * 列（PsLegacyInputList）。include_fog 只对 ps<3 有效：雾开着时几何着色器
 * 要把雾转发给尾段的雾混合。返回写入 usages 的项数。 */
static UINT
D3D9PsInputUsages(const D3D9Device *device, const D3D9Object *ps,
                  bool include_fog, uint16_t *usages, UINT max)
{
   if (!ps)
      return 0;

   const UINT ps_version = ps->size >= sizeof(UINT) ?
      *(const UINT *)ps->data : 0;
   UINT count = 0;
   if (((ps_version >> 8) & 0xff) < 3) {
      d3d10umd_d9state::PsLegacyInput list[
         d3d10umd_d9state::PS_LEGACY_INPUT_MAX];
      const unsigned n = d3d10umd_d9state::PsLegacyInputList(
         ps->translated_ps_input_color_mask,
         ps->translated_ps_input_texcoord_mask,
         include_fog && device->render_states[D3DRS_FOGENABLE],
         list, ARRAYSIZE(list));
      for (unsigned i = 0; i < n && count < max; ++i) {
         switch (list[i].kind) {
         case d3d10umd_d9state::PS_INPUT_COLOR:
            usages[count++] = NINE_DECLUSAGE_i(COLOR, list[i].index);
            break;
         case d3d10umd_d9state::PS_INPUT_TEXCOORD:
            usages[count++] = NINE_DECLUSAGE_i(TEXCOORD, list[i].index);
            break;
         default:
            usages[count++] = NINE_DECLUSAGE_i(FOG, 0);
            break;
         }
      }
   } else {
      for (UINT i = 0; i < ps->translated_ps_num_inputs && count < max; ++i)
         usages[count++] = ps->translated_ps_input_map[i];
   }
   return count;
}

static bool
D3D9CanUsePositionTPsInputFixedFunction(const D3D9Device *device)
{
   const D3D9Object *ps = device ?
      (const D3D9Object *)device->pixel_shader : NULL;
   uint16_t usages[PIPE_MAX_ATTRIBS];

   return device && !device->vertex_shader_func && ps &&
          ps->kind == D3D9_OBJECT_SHADER && ps->translated_ps_cso &&
          D3D9PsInputUsages(device, ps, false, usages, ARRAYSIZE(usages)) &&
          !D3D9ShaderHasRuntimeFixedFunctionComment(ps) &&
          D3D9ActiveVertexDeclHasPositionT(device);
}

/* 当前声明按 D3D9FfVertex.h 的布局读：两者逐字段相同。 */
static_assert(sizeof(d3d10umd_d9ffvtx::DeclElement) ==
                 sizeof(D3DDDIVERTEXELEMENT),
              "DeclElement mirrors D3DDDIVERTEXELEMENT");
static_assert(offsetof(d3d10umd_d9ffvtx::DeclElement, usage) ==
                 offsetof(D3DDDIVERTEXELEMENT, Usage) &&
              offsetof(d3d10umd_d9ffvtx::DeclElement, usage_index) ==
                 offsetof(D3DDDIVERTEXELEMENT, UsageIndex) &&
              offsetof(d3d10umd_d9ffvtx::DeclElement, type) ==
                 offsetof(D3DDDIVERTEXELEMENT, Type),
              "DeclElement field offsets match D3DDDIVERTEXELEMENT");

/* 当前声明里有没有某个 D3DDECLUSAGE 与序号的元素。 */
static bool
D3D9ActiveVertexDeclHas(const D3D9Device *device, unsigned usage,
                        unsigned usage_index)
{
   const D3D9Object *decl = device ?
      (const D3D9Object *)device->vertex_shader_decl : NULL;
   if (!decl || decl->kind != D3D9_OBJECT_VERTEX_DECL)
      return false;

   return d3d10umd_d9ffvtx::DeclHasUsage(
      (const d3d10umd_d9ffvtx::DeclElement *)decl->data,
      (unsigned)(decl->size / sizeof(D3DDDIVERTEXELEMENT)), usage,
      usage_index);
}

/* 像素着色器版本令牌的主版本号；取不到时按 0 处理。 */
static unsigned
D3D9PsMajorVersion(const D3D9Object *ps)
{
   if (!ps || ps->size < sizeof(UINT))
      return 0;
   return (*(const UINT *)ps->data >> 8) & 0xff;
}

/* 生成的 POSITIONT 顶点着色器要不要输出顶点雾（规则见 D3D9FfVertex.h）。 */
static bool
D3D9PositionTVsOutputsFog(const D3D9Device *device)
{
   return device && d3d10umd_d9ffvtx::VertexFogFromSpecular(
      device->render_states[D3DRS_FOGENABLE] != 0,
      device->render_states[D3DRS_FOGTABLEMODE],
      D3D9PsMajorVersion((const D3D9Object *)device->pixel_shader));
}

/* 运行时只交了 `$FF` 像素着色器、没有顶点着色器、声明带 POSITIONT：固定功能
 * 顶点处理对已变换顶点只是把顶点属性原样交给光栅化，前端按像素着色器的
 * 输入生成这一段（条件见 D3D9FfVertex.h 的 RuntimePsNeedsPositionTVs）。
 * 只认漫反射单项或纹理坐标 0 单项的两条旧路径排在它前面，形态更宽的声明
 * （例如开发板实测 TrackMania 的 POSITIONT + COLOR0 + TEXCOORD0 + TEXCOORD1）
 * 落到这里。 */
static bool
D3D9CanUsePositionTRuntimePsFixedFunction(const D3D9Device *device)
{
   const D3D9Object *ps = device ?
      (const D3D9Object *)device->pixel_shader : NULL;
   if (!ps || ps->kind != D3D9_OBJECT_SHADER)
      return false;

   return d3d10umd_d9ffvtx::RuntimePsNeedsPositionTVs(
      device->vertex_shader_func != NULL, ps->translated_ps_cso != NULL,
      D3D9ShaderHasRuntimeFixedFunctionComment(ps),
      D3D9ActiveVertexDeclHasPositionT(device));
}

/* POSITIONT 顶点（已变换到屏幕空间）不经顶点处理：前端生成的顶点着色器只做
 * 屏幕坐标到裁剪空间的换算，其余输入按像素着色器实际读的用途从声明里取来
 * 原样输出。ps<3 的输入取自翻译器记的掩码，不能只看 DCL 输入表，否则顶点
 * 着色器只输出位置，像素着色器读到的颜色与纹理坐标都是 0。要由顶点给雾时
 * （D3D9PositionTVsOutputsFog）另取声明里的 COLOR1，雾因子是它的 alpha。 */
static bool
D3D9InitPositionTPsInputFixedFunctionVsInfo(const D3D9Device *device,
                                            D3D9Object *shader,
                                            const D3D9Object *ps)
{
   memset(shader, 0, sizeof(*shader));
   shader->kind = D3D9_OBJECT_SHADER;

   if (!D3D9AppendUniqueVsInput(shader, NINE_DECLUSAGE_i(POSITIONT, 0)))
      return false;

   uint16_t usages[PIPE_MAX_ATTRIBS];
   const UINT usage_count =
      D3D9PsInputUsages(device, ps, false, usages, ARRAYSIZE(usages));
   for (UINT input = 0; input < usage_count; ++input) {
      const uint16_t usage = usages[input];
      const unsigned base = usage % NINE_DECLUSAGE_COUNT;

      if (usage == NINE_DECLUSAGE_NONE)
         continue;
      if (base == NINE_DECLUSAGE_POSITION ||
          base == NINE_DECLUSAGE_POSITIONT)
         continue;
      if (!D3D9AppendUniqueVsInput(shader, usage))
         return false;
   }

   if (D3D9PositionTVsOutputsFog(device) &&
       D3D9ActiveVertexDeclHas(device, d3d10umd_d9ffvtx::DECLUSAGE_COLOR, 1) &&
       !D3D9AppendUniqueVsInput(shader, NINE_DECLUSAGE_i(COLOR, 1)))
      return false;

   return true;
}

static void
D3D9InitPositionTDiffuseFixedFunctionVsInfo(D3D9Object *shader)
{
   memset(shader, 0, sizeof(*shader));
   shader->kind = D3D9_OBJECT_SHADER;
   shader->translated_vs_num_inputs = 2;
   shader->translated_vs_input_map[0] = NINE_DECLUSAGE_i(POSITIONT, 0);
   shader->translated_vs_input_map[1] = NINE_DECLUSAGE_i(COLOR, 0);
}

static void *
D3D9CreatePositionTPsInputFixedFunctionVs(D3D9Device *device,
                                          const D3D9Object *shader)
{
   struct ureg_program *ureg = ureg_create(MESA_SHADER_VERTEX);
   if (!ureg)
      return NULL;

   const float width = device->viewport.Width ? (float)device->viewport.Width :
      1.0f;
   const float height = device->viewport.Height ?
      (float)device->viewport.Height : 1.0f;
   const float min_z = device->zrange.MinZ;
   const float max_z = device->zrange.MaxZ;
   const float z_scale = max_z != min_z ? 1.0f / (max_z - min_z) : 0.0f;

   struct ureg_src inputs[PIPE_MAX_ATTRIBS];
   memset(inputs, 0, sizeof(inputs));
   for (UINT input = 0; input < shader->translated_vs_num_inputs; ++input)
      inputs[input] = ureg_DECL_vs_input(ureg, input);

   struct ureg_dst out_pos =
      ureg_DECL_output(ureg, TGSI_SEMANTIC_POSITION, 0);
   struct ureg_dst tmp = ureg_DECL_temporary(ureg);

   ureg_MOV(ureg, tmp, inputs[0]);
   ureg_ADD(ureg, ureg_writemask(tmp, TGSI_WRITEMASK_XYZ),
            ureg_src(tmp),
            ureg_imm4f(ureg, -(float)device->viewport.X,
                       -(float)device->viewport.Y, -min_z, 0.0f));
   ureg_MUL(ureg, ureg_writemask(tmp, TGSI_WRITEMASK_XYZ),
            ureg_src(tmp),
            ureg_imm4f(ureg, 2.0f / width, 2.0f / height, z_scale, 0.0f));
   ureg_ADD(ureg, ureg_writemask(tmp, TGSI_WRITEMASK_XY),
            ureg_src(tmp), ureg_imm4f(ureg, -1.0f, -1.0f, 0.0f, 0.0f));
   ureg_MOV(ureg, ureg_writemask(tmp, TGSI_WRITEMASK_Y),
            ureg_negate(ureg_scalar(ureg_src(tmp), TGSI_SWIZZLE_Y)));
   ureg_CMP(ureg, ureg_writemask(tmp, TGSI_WRITEMASK_W),
            ureg_negate(ureg_abs(ureg_scalar(ureg_src(tmp), TGSI_SWIZZLE_W))),
            ureg_scalar(ureg_src(tmp), TGSI_SWIZZLE_W),
            ureg_imm1f(ureg, 1.0f));
   ureg_RCP(ureg, ureg_writemask(tmp, TGSI_WRITEMASK_W),
            ureg_scalar(ureg_src(tmp), TGSI_SWIZZLE_W));
   ureg_MUL(ureg, ureg_writemask(tmp, TGSI_WRITEMASK_XYZ),
            ureg_src(tmp),
            ureg_scalar(ureg_src(tmp), TGSI_SWIZZLE_W));
   ureg_MOV(ureg, out_pos, ureg_src(tmp));

   int color1_input = -1;
   for (UINT input = 1; input < shader->translated_vs_num_inputs; ++input) {
      const uint16_t usage = shader->translated_vs_input_map[input];
      unsigned semantic, index;

      if (!D3D9NineDeclUsageToTgsi(
             device, (const D3D9Object *)device->pixel_shader, usage,
             &semantic, &index)) {
         ureg_destroy(ureg);
         return NULL;
      }

      /* 声明里没有这一项时，顶点取到的是缺省输入缓冲的 0；固定功能缺漫反射
       * 时漫反射是不透明白色（D3D9FfVertex.h 规则 2），这里改写成常量。 */
      const unsigned base = usage % NINE_DECLUSAGE_COUNT;
      const unsigned usage_index = usage / NINE_DECLUSAGE_COUNT;
      const unsigned d3d_usage = base == NINE_DECLUSAGE_COLOR ?
         d3d10umd_d9ffvtx::DECLUSAGE_COLOR : 0xffu;
      const bool in_decl =
         d3d_usage == 0xffu ||
         D3D9ActiveVertexDeclHas(device, d3d_usage, usage_index);

      struct ureg_dst output =
         ureg_DECL_output(ureg, (enum tgsi_semantic)semantic, index);
      if (!in_decl &&
          d3d10umd_d9ffvtx::MissingInputFor(d3d_usage, usage_index) ==
             d3d10umd_d9ffvtx::MISSING_ONE)
         ureg_MOV(ureg, output, ureg_imm4f(ureg, 1.0f, 1.0f, 1.0f, 1.0f));
      else
         ureg_MOV(ureg, output, inputs[input]);

      if (base == NINE_DECLUSAGE_COLOR && usage_index == 1 && in_decl)
         color1_input = (int)input;
   }

   /* 顶点雾：已变换顶点的雾因子是镜面颜色的 alpha，声明没有镜面时取 0
    * （D3D9FfVertex.h 规则 3）。像素着色器在雾表模式为 NONE 时从 GENERIC 16
    * 读雾，与翻译器给运行时 `$FF` 顶点着色器的输出同一个槽。 */
   if (D3D9PositionTVsOutputsFog(device)) {
      struct ureg_dst out_fog =
         ureg_DECL_output(ureg, TGSI_SEMANTIC_GENERIC, 16);
      if (color1_input >= 0)
         ureg_MOV(ureg,
                  ureg_writemask(ureg_saturate(out_fog), TGSI_WRITEMASK_X),
                  ureg_scalar(inputs[color1_input], TGSI_SWIZZLE_W));
      else
         ureg_MOV(ureg, ureg_writemask(out_fog, TGSI_WRITEMASK_X),
                  ureg_imm1f(ureg, 0.0f));
   }

   ureg_release_temporary(ureg, tmp);
   ureg_END(ureg);

   return ureg_create_shader_and_destroy(ureg, device->pipe);
}

/* 流频率的解码在纯判定头（StreamFreqValue / StreamFreqInstanceDivisor /
 * StreamFreqInstanceCount，D9-SHD-CONST），对齐断言在文件头。 */

static bool
D3D9DeclElementMatchesInputUsage(uint16_t element_usage, uint16_t input_usage,
                                 bool position_t)
{
   if (element_usage == input_usage)
      return true;

   return position_t &&
          element_usage == NINE_DECLUSAGE_i(POSITIONT, 0) &&
          input_usage == NINE_DECLUSAGE_i(POSITION, 0);
}

static UINT
D3D9FillTranslatedVsVertexElements(const D3D9Device *device,
                                   const D3D9Object *shader,
                                   struct pipe_vertex_element *elements,
                                   UINT max_elements,
                                   uint32_t *stream_mask,
                                   bool *uses_default_input)
{
   const D3D9Object *decl = (const D3D9Object *)device->vertex_shader_decl;
   if (!decl || decl->kind != D3D9_OBJECT_VERTEX_DECL)
      return 0;

   const D3DDDIVERTEXELEMENT *decl_elements =
      (const D3DDDIVERTEXELEMENT *)decl->data;
   const UINT decl_element_count = (UINT)(decl->size / sizeof(*decl_elements));
   UINT count = 0;
   const bool position_t = D3D9ActiveVertexDeclHasPositionT(device);
   *stream_mask = 0;
   *uses_default_input = false;

   if (!shader || shader->translated_vs_num_inputs > max_elements ||
       D3D9_DEFAULT_VERTEX_INPUT_BUFFER >= PIPE_MAX_ATTRIBS)
      return 0;

   for (UINT input = 0; input < shader->translated_vs_num_inputs; ++input) {
      const uint16_t input_usage = shader->translated_vs_input_map[input];
      const D3DDDIVERTEXELEMENT *element = NULL;

      if (input_usage == NINE_DECLUSAGE_NONE)
         return 0;

      for (UINT i = 0; i < decl_element_count; ++i) {
         const D3DDDIVERTEXELEMENT *candidate = &decl_elements[i];

         if (candidate->Stream == 0xff ||
             candidate->Type == D3DDECLTYPE_UNUSED)
            break;
         if (D3D9DeclElementMatchesInputUsage(D3D9DeclElementUsage(candidate),
                                              input_usage, position_t)) {
            element = candidate;
            break;
         }
      }

      if (!element) {
         memset(&elements[input], 0, sizeof(elements[input]));
         elements[input].vertex_buffer_index = D3D9_DEFAULT_VERTEX_INPUT_BUFFER;
         elements[input].src_format = PIPE_FORMAT_R32G32B32A32_FLOAT;
         *uses_default_input = true;
         count = input + 1;
         continue;
      }

      if (element->Stream >= ARRAYSIZE(device->streams) ||
          element->Method != D3DDECLMETHOD_DEFAULT)
         return 0;

      const enum pipe_format format = D3D9DeclTypeToPipeFormat(element->Type);
      if (format == PIPE_FORMAT_NONE)
         return 0;

      memset(&elements[input], 0, sizeof(elements[input]));
      elements[input].src_offset = element->Offset;
      elements[input].vertex_buffer_index = element->Stream;
      elements[input].src_format = format;
      elements[input].src_stride = device->streams[element->Stream].stride;
      elements[input].instance_divisor =
         d3d10umd_d9state::StreamFreqInstanceDivisor(
            device->streams[element->Stream].divider);
      *stream_mask |= 1u << element->Stream;
      count = input + 1;
   }

   return count;
}

static void *
D3D9CreatePositionTDiffuseFixedFunctionVs(D3D9Device *device)
{
   struct ureg_program *ureg = ureg_create(MESA_SHADER_VERTEX);
   if (!ureg)
      return NULL;

   const float width = device->viewport.Width ? (float)device->viewport.Width :
      1.0f;
   const float height = device->viewport.Height ?
      (float)device->viewport.Height : 1.0f;
   const float min_z = device->zrange.MinZ;
   const float max_z = device->zrange.MaxZ;
   const float z_scale = max_z != min_z ? 1.0f / (max_z - min_z) : 0.0f;

   struct ureg_src pos = ureg_DECL_vs_input(ureg, 0);
   struct ureg_src color = ureg_DECL_vs_input(ureg, 1);
   struct ureg_dst out_pos =
      ureg_DECL_output(ureg, TGSI_SEMANTIC_POSITION, 0);
   struct ureg_dst out_color =
      ureg_DECL_output(ureg, TGSI_SEMANTIC_COLOR, 0);
   struct ureg_dst tmp = ureg_DECL_temporary(ureg);

   ureg_MOV(ureg, tmp, pos);
   ureg_ADD(ureg, ureg_writemask(tmp, TGSI_WRITEMASK_XYZ),
            ureg_src(tmp),
            ureg_imm4f(ureg, -(float)device->viewport.X,
                       -(float)device->viewport.Y, -min_z, 0.0f));
   ureg_MUL(ureg, ureg_writemask(tmp, TGSI_WRITEMASK_XYZ),
            ureg_src(tmp),
            ureg_imm4f(ureg, 2.0f / width, 2.0f / height, z_scale, 0.0f));
   ureg_ADD(ureg, ureg_writemask(tmp, TGSI_WRITEMASK_XY),
            ureg_src(tmp), ureg_imm4f(ureg, -1.0f, -1.0f, 0.0f, 0.0f));
   ureg_MOV(ureg, ureg_writemask(tmp, TGSI_WRITEMASK_Y),
            ureg_negate(ureg_scalar(ureg_src(tmp), TGSI_SWIZZLE_Y)));
   ureg_CMP(ureg, ureg_writemask(tmp, TGSI_WRITEMASK_W),
            ureg_negate(ureg_abs(ureg_scalar(ureg_src(tmp), TGSI_SWIZZLE_W))),
            ureg_scalar(ureg_src(tmp), TGSI_SWIZZLE_W),
            ureg_imm1f(ureg, 1.0f));
   ureg_RCP(ureg, ureg_writemask(tmp, TGSI_WRITEMASK_W),
            ureg_scalar(ureg_src(tmp), TGSI_SWIZZLE_W));
   ureg_MUL(ureg, ureg_writemask(tmp, TGSI_WRITEMASK_XYZ),
            ureg_src(tmp),
            ureg_scalar(ureg_src(tmp), TGSI_SWIZZLE_W));
   ureg_MOV(ureg, out_pos, ureg_src(tmp));
   ureg_MOV(ureg, out_color, color);
   ureg_release_temporary(ureg, tmp);
   ureg_END(ureg);

   return ureg_create_shader_and_destroy(ureg, device->pipe);
}

static_assert(d3d10umd_d9state::POSITION_T_VS_MAX_INPUTS == PIPE_MAX_ATTRIBS,
              "PositionTVsKey input count drift");

/* 生成 POSITIONT 辅助顶点着色器用的键。生成的 TGSI 只取决于
 * 视口、深度范围、输入用途表、雾输出与 COLOR0 是否在声明里；同一组取值
 * 翻出的程序相同，可以共用一份 CSO。 */
static void
D3D9PositionTVsKeyFromState(const D3D9Device *device,
                            const D3D9Object *shader, bool diffuse,
                            d3d10umd_d9state::PositionTVsKey *key)
{
   d3d10umd_d9state::PositionTVsKeyInit(key);
   d3d10umd_d9state::PositionTVsKeySetViewport(
      key, (float)device->viewport.X, (float)device->viewport.Y,
      (float)device->viewport.Width, (float)device->viewport.Height);
   d3d10umd_d9state::PositionTVsKeySetZRange(key, device->zrange.MinZ,
                                             device->zrange.MaxZ);
   d3d10umd_d9state::PositionTVsKeySetInputs(key,
                                             shader->translated_vs_input_map,
                                             shader->translated_vs_num_inputs);
   if (diffuse) {
      /* 漫反射变体的程序只吃视口与深度范围，输入与标志固定，不随设备状态
       * 变化；写固定值，避免雾与 COLOR0 的变化多占槽。 */
      d3d10umd_d9state::PositionTVsKeySetFlags(key, false, true, true);
   } else {
      d3d10umd_d9state::PositionTVsKeySetFlags(
         key, D3D9PositionTVsOutputsFog(device),
         D3D9ActiveVertexDeclHas(device, d3d10umd_d9ffvtx::DECLUSAGE_COLOR, 0),
         false);
      /* 输出的 GENERIC 槽按像素着色器的换槽表取（D3D9NineDeclUsageToTgsi） */
      const D3D9Object *ps = (const D3D9Object *)device->pixel_shader;
      d3d10umd_d9state::PositionTVsKeySetVaryingMap(
         key, ps ? &ps->translated_ps_varying_map : NULL);
   }
}

/* 取一份生成的 POSITIONT 顶点着色器：命中缓存直接返回，未命中才建一份并
 * 放进槽（槽满时轮转覆盖最旧的一槽）。生成失败返回 NULL。 */
static void *
D3D9GetPositionTVs(D3D9Device *device, const D3D9Object *shader, bool diffuse)
{
   d3d10umd_d9state::PositionTVsKey key;
   D3D9PositionTVsKeyFromState(device, shader, diffuse, &key);

   bool hit = false;
   const unsigned slot = d3d10umd_d9state::PositionTVsVariantSlot(
      device->position_t_vs_keys, d3d10umd_d9state::POSITION_T_VS_KEY_SLOTS,
      &key, &device->position_t_vs_recycle, &hit);
   if (hit)
      return device->position_t_vs[slot];

   void *cso = diffuse ?
      D3D9CreatePositionTDiffuseFixedFunctionVs(device) :
      D3D9CreatePositionTPsInputFixedFunctionVs(device, shader);
   if (!cso)
      return NULL;

   const bool had_old =
      !d3d10umd_d9state::PositionTVsKeyIsEmpty(&device->position_t_vs_keys[slot]);
   const uint32_t old_hash = had_old ?
      d3d10umd_d9state::PositionTVsKeyHash(&device->position_t_vs_keys[slot]) : 0;

   /* 腾出的槽先解绑再删：上一笔绘制失败时它可能还绑在上下文上。 */
   if (device->position_t_vs[slot]) {
      device->pipe->bind_vs_state(device->pipe, NULL);
      device->pipe->delete_vs_state(device->pipe, device->position_t_vs[slot]);
   }
   device->position_t_vs[slot] = cso;
   device->position_t_vs_keys[slot] = key;

   char key_text[16];
   char old_key_text[16];
   snprintf(key_text, sizeof(key_text), "0x%08x",
            d3d10umd_d9state::PositionTVsKeyHash(&key));
   if (had_old)
      snprintf(old_key_text, sizeof(old_key_text), "0x%08x", old_hash);
   D3D9LogNewShaderObject("VS", cso, "aux-cache-miss", key_text,
                          had_old ? old_key_text : NULL);
   return cso;
}

/* 几何着色器要转发的一项 varying：TGSI 语义名与序号，以及它是第几组纹理
 * 坐标（不是纹理坐标时为 WRAP_NOT_TEXCOORD）。 */
struct D3D9GsForward
{
   unsigned semantic;
   unsigned index;
   unsigned texcoord_index;
};

/* 前端生成的几何着色器（大点展开、坐标环绕）要转发的 varying 清单：像素
 * 着色器实际读的输入，去掉位置与点大小，按 nine 的规则换成 TGSI 语义，同一
 * 语义只留第一项。只转发像素着色器读的项：多声明的项上游顶点着色器没写；
 * COLOR1 在 nine 里的槽位是 GENERIC 8，不能声明成 COLOR 1。ps_3_0 以前开雾时
 * 多一项雾。某项用途没有对应的语义时返回 false，*bad_usage 是那一项。 */
static bool
D3D9GsForwardedInputs(const D3D9Device *device, const D3D9Object *ps,
                      D3D9GsForward forwards[PIPE_MAX_ATTRIBS], UINT *count,
                      uint16_t *bad_usage)
{
   uint16_t usages[PIPE_MAX_ATTRIBS];
   const UINT usage_count =
      D3D9PsInputUsages(device, ps, true, usages, ARRAYSIZE(usages));

   *count = 0;
   for (UINT input = 0; input < usage_count; ++input) {
      const uint16_t usage = usages[input];
      const unsigned base = usage % NINE_DECLUSAGE_COUNT;
      const unsigned usage_index = usage / NINE_DECLUSAGE_COUNT;
      if (usage == NINE_DECLUSAGE_NONE || base == NINE_DECLUSAGE_POSITION ||
          base == NINE_DECLUSAGE_POSITIONT || base == NINE_DECLUSAGE_PSIZE)
         continue;

      unsigned semantic, index;
      if (!D3D9NineDeclUsageToTgsi(device, ps, usage, &semantic, &index)) {
         *bad_usage = usage;
         return false;
      }

      bool duplicate = false;
      for (UINT i = 0; i < *count; ++i) {
         if (forwards[i].semantic == semantic && forwards[i].index == index) {
            duplicate = true;
            break;
         }
      }
      if (duplicate)
         continue;

      D3D9GsForward *f = &forwards[(*count)++];
      f->semantic = semantic;
      f->index = index;
      f->texcoord_index = base == NINE_DECLUSAGE_TEXCOORD ?
         usage_index : d3d10umd_d9wrap::WRAP_NOT_TEXCOORD;
   }
   return true;
}

static void *
D3D9CreatePointPositionGs(D3D9Device *device, const D3D9Object *ps,
                          float x_scale, float y_scale,
                          bool use_input_point_size,
                          bool use_generic_point_size,
                          float point_size_min, float point_size_max,
                          bool sprite_enable)
{
   struct pipe_context *pipe = device->pipe;
   struct ureg_program *ureg = ureg_create(MESA_SHADER_GEOMETRY);
   if (!ureg || !ps) {
      if (ureg)
         ureg_destroy(ureg);
      return NULL;
   }

   struct ureg_src pos =
      ureg_src_dimension(ureg_DECL_input(ureg, TGSI_SEMANTIC_POSITION, 0,
                                         0, 1), 0);
   struct PointVarying {
      struct ureg_src input;
      struct ureg_dst output;
      unsigned semantic;
      unsigned index;
      bool sprite;
   } varyings[PIPE_MAX_ATTRIBS];
   UINT varying_count = 0;

   /* 只转发像素着色器实际读的输入（清单见 D3D9GsForwardedInputs）。 */
   D3D9GsForward forwards[PIPE_MAX_ATTRIBS];
   UINT forward_count = 0;
   uint16_t bad_usage = 0;
   if (!D3D9GsForwardedInputs(device, ps, forwards, &forward_count,
                              &bad_usage)) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "point GS rejected object=ps-input "
                    "field=usage value=0x%04x reason=unmapped-semantic\n",
                    bad_usage);
      ureg_destroy(ureg);
      return NULL;
   }

   for (UINT input = 0; input < forward_count; ++input) {
      const unsigned semantic = forwards[input].semantic;
      const unsigned index = forwards[input].index;

      struct PointVarying *v = &varyings[varying_count++];
      v->input = ureg_src_dimension(
         ureg_DECL_input(ureg, (enum tgsi_semantic)semantic, index, 0, 1), 0);
      v->output = ureg_DECL_output(ureg, (enum tgsi_semantic)semantic, index);
      v->semantic = semantic;
      v->index = index;
      v->sprite = sprite_enable && forwards[input].texcoord_index < 8;
   }

   struct ureg_src in_clipdist[2];
   struct ureg_dst out_clipdist[2];
   const unsigned clip_mask = d3d10umd_d9state::ClipPlaneMaskToPipe(
      device->render_states[D3DRS_CLIPPLANEENABLE]);
   for (UINT i = 0; i < 2; ++i) {
      if (!(clip_mask & (0x0fu << (i * 4))))
         continue;
      in_clipdist[i] = ureg_src_dimension(
         ureg_DECL_input(ureg, TGSI_SEMANTIC_CLIPDIST, i, 0, 1), 0);
      out_clipdist[i] =
         ureg_DECL_output(ureg, TGSI_SEMANTIC_CLIPDIST, i);
   }
   /* 裁剪距离的个数与顶点尾段相同：最高一个打开的面号加 1（D3D9NineShader.c 的
    * clip_plane_emulation 一段按同一个 CLIPPLANEENABLE 掩码算 num_clipdist）。不设时
    * tgsi_to_nir 按 0 个处理，CLIPDIST 输出一个分量都不存，片元一侧按光栅化状态的
    * 掩码读到的裁剪距离不是顶点算出的值。 */
   if (clip_mask)
      ureg_property(ureg, TGSI_PROPERTY_NUM_CLIPDIST_ENABLED,
                    util_last_bit(clip_mask));

   struct ureg_dst delta = ureg_DECL_temporary(ureg);
   struct ureg_dst clamped_point_size = ureg_dst_undef();
   struct ureg_dst out_pos =
      ureg_DECL_output(ureg, TGSI_SEMANTIC_POSITION, 0);
   struct ureg_src point_size =
      use_input_point_size ?
      ureg_src_dimension(
         ureg_DECL_input(ureg,
                         use_generic_point_size ? TGSI_SEMANTIC_GENERIC :
                         TGSI_SEMANTIC_PSIZE,
                         use_generic_point_size ?
                         D3D9_NINE_POINT_SIZE_GENERIC : 0, 0, 1), 0) :
      pos;

   ureg_property(ureg, TGSI_PROPERTY_GS_INPUT_PRIM, MESA_PRIM_POINTS);
   ureg_property(ureg, TGSI_PROPERTY_GS_OUTPUT_PRIM,
                 MESA_PRIM_TRIANGLE_STRIP);
   ureg_property(ureg, TGSI_PROPERTY_GS_MAX_OUTPUT_VERTICES, 6);
   ureg_property(ureg, TGSI_PROPERTY_GS_INVOCATIONS, 1);

   if (use_input_point_size) {
      clamped_point_size = ureg_DECL_temporary(ureg);
      ureg_MAX(ureg, ureg_writemask(clamped_point_size, TGSI_WRITEMASK_X),
               ureg_scalar(point_size, TGSI_SWIZZLE_X),
               ureg_imm1f(ureg, point_size_min));
      ureg_MIN(ureg, ureg_writemask(clamped_point_size, TGSI_WRITEMASK_X),
               ureg_scalar(ureg_src(clamped_point_size), TGSI_SWIZZLE_X),
               ureg_imm1f(ureg, point_size_max));
      point_size = ureg_src(clamped_point_size);
   }

   const UINT vertex_indices[6] = {0, 1, 2, 2, 1, 3};
   for (UINT vertex = 0; vertex < 6; ++vertex) {
      const UINT i = vertex_indices[vertex];
      const float x_sign = (i & 1) ? 1.0f : -1.0f;
      const float y_sign = (i & 2) ? -1.0f : 1.0f;
      float s = 0.0f;
      float t = 0.0f;
      d3d10umd_d9state::PointSpriteCornerSt(i, &s, &t);

      ureg_MOV(ureg, out_pos, pos);
      ureg_MUL(ureg, ureg_writemask(delta, TGSI_WRITEMASK_X),
               ureg_scalar(point_size, use_input_point_size ?
                            TGSI_SWIZZLE_X : TGSI_SWIZZLE_W),
               ureg_imm1f(ureg, x_scale));
      ureg_MAD(ureg, ureg_writemask(out_pos, TGSI_WRITEMASK_X),
               ureg_scalar(ureg_src(delta), TGSI_SWIZZLE_X),
               ureg_imm1f(ureg, x_sign),
               ureg_scalar(pos, TGSI_SWIZZLE_X));
      ureg_MUL(ureg, ureg_writemask(delta, TGSI_WRITEMASK_Y),
               ureg_scalar(point_size, use_input_point_size ?
                            TGSI_SWIZZLE_X : TGSI_SWIZZLE_W),
               ureg_imm1f(ureg, y_scale));
      ureg_MAD(ureg, ureg_writemask(out_pos, TGSI_WRITEMASK_Y),
               ureg_scalar(ureg_src(delta), TGSI_SWIZZLE_Y),
               ureg_imm1f(ureg, y_sign),
               ureg_scalar(pos, TGSI_SWIZZLE_Y));
      const struct ureg_src corner = ureg_imm4f(ureg, s, t, 0.0f, 1.0f);
      for (UINT varying = 0; varying < varying_count; ++varying) {
         ureg_MOV(ureg, varyings[varying].output,
                  varyings[varying].sprite ? corner : varyings[varying].input);
      }
      for (UINT clip = 0; clip < 2; ++clip) {
         if (clip_mask & (0x0fu << (clip * 4)))
            ureg_MOV(ureg, out_clipdist[clip], in_clipdist[clip]);
      }
      ureg_EMIT(ureg, ureg_imm1u(ureg, 0));
      if (vertex == 2)
         ureg_ENDPRIM(ureg, ureg_imm1u(ureg, 0));
   }
   ureg_ENDPRIM(ureg, ureg_imm1u(ureg, 0));
   if (!ureg_dst_is_undef(clamped_point_size))
      ureg_release_temporary(ureg, clamped_point_size);
   ureg_release_temporary(ureg, delta);
   ureg_END(ureg);
   return ureg_create_shader_and_destroy(ureg, pipe);
}

static_assert(d3d10umd_d9wrap::WRAP_PRIM_POINT == 1 &&
                 d3d10umd_d9wrap::WRAP_PRIM_LINE == 2 &&
                 d3d10umd_d9wrap::WRAP_PRIM_TRIANGLE == 3,
              "D3D9Unfilled.h WrapPrimVertices returns the WRAP_PRIM_* values");

/* 坐标环绕几何着色器看到的图元有几个顶点（点 1、线段 2、三角形 3）。它绑在驱动
 * 展开线框与点填充之前，规则见 D3D9Unfilled.h 的 WrapPrimVertices。 */
static unsigned
D3D9DrawPrimVertices(const D3D9Device *device, D3DPRIMITIVETYPE primitive_type)
{
   return d3d10umd_d9unfilled::WrapPrimVertices(
      primitive_type, device->render_states[D3DRS_FILLMODE]);
}

/* 坐标环绕几何着色器的键：图元顶点数、用户裁剪面掩码、像素着色器读的每项
 * 输入的语义与它的分量掩码。清单与大点几何着色器同一份
 * （D3D9GsForwardedInputs），所以转发的 varying 与像素着色器的输入逐项对上。
 * 某项用途没有对应语义或清单放不进键时返回 false。 */
static bool
D3D9WrapGsKeyFromState(const D3D9Device *device, const D3D9Object *ps,
                       unsigned prim_vertices,
                       d3d10umd_d9wrap::WrapGsKey *key, uint16_t *bad_usage)
{
   d3d10umd_d9wrap::WrapGsKeyInit(
      key, prim_vertices,
      d3d10umd_d9state::ClipPlaneMaskToPipe(
         device->render_states[D3DRS_CLIPPLANEENABLE]));

   unsigned wrap_values[d3d10umd_d9wrap::WRAP_STATE_COUNT];
   for (unsigned i = 0; i < d3d10umd_d9wrap::WRAP_STATE_COUNT; ++i)
      wrap_values[i] =
         device->render_states[d3d10umd_d9wrap::WrapStateForIndex(i)];

   D3D9GsForward forwards[PIPE_MAX_ATTRIBS];
   UINT forward_count = 0;
   *bad_usage = 0;
   if (!D3D9GsForwardedInputs(device, ps, forwards, &forward_count, bad_usage))
      return false;

   for (UINT i = 0; i < forward_count; ++i) {
      if (!d3d10umd_d9wrap::WrapGsKeyAddVarying(
             key, forwards[i].semantic, forwards[i].index,
             d3d10umd_d9wrap::WrapInputMask(wrap_values,
                                            forwards[i].texcoord_index)))
         return false;
   }
   return true;
}

/* 取这次绘制要绑的坐标环绕几何着色器。不需要换算时返回 NULL：图元是点，或
 * 像素着色器读的输入里没有被环绕的纹理坐标。需要时命中缓存直接返回，未命中
 * 才生成并建一份放进槽（槽满时轮转覆盖最旧的一槽）。无法创建时也返回 NULL，
 * 这次绘制不做坐标环绕，写一次原因。只在 WRAP 状态有非零掩码时调用。 */
static void *
D3D9GetWrapGs(D3D9Device *device, const D3D9Object *ps, unsigned prim_vertices)
{
   if (!ps || (prim_vertices != d3d10umd_d9wrap::WRAP_PRIM_LINE &&
               prim_vertices != d3d10umd_d9wrap::WRAP_PRIM_TRIANGLE))
      return NULL;

   d3d10umd_d9wrap::WrapGsKey key;
   uint16_t bad_usage = 0;
   if (!D3D9WrapGsKeyFromState(device, ps, prim_vertices, &key, &bad_usage)) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "limited D3D9 coordinate wrapping "
                    "owner=d3d9-draw reason=ps-input-list-not-forwardable "
                    "fallback=draw-without-wrap device=%p ps=%p "
                    "unmapped_usage=0x%04x color_mask=0x%02x "
                    "texcoord_mask=0x%04x\n",
                    (void *)device, (const void *)ps, bad_usage,
                    ps->translated_ps_input_color_mask,
                    ps->translated_ps_input_texcoord_mask);
      return NULL;
   }
   if (!d3d10umd_d9wrap::WrapNeedsGs(
          prim_vertices, d3d10umd_d9wrap::WrapGsKeyAnyMask(&key)))
      return NULL;

   bool hit = false;
   const unsigned slot = d3d10umd_d9wrap::WrapGsVariantSlot(
      device->wrap_gs_keys, d3d10umd_d9wrap::WRAP_GS_KEY_SLOTS, &key,
      &device->wrap_gs_recycle, &hit);
   if (hit)
      return device->wrap_gs[slot];

   const uint32_t key_hash = d3d10umd_d9wrap::WrapGsKeyHash(&key);
   struct ureg_program *ureg = d3d10umd_d9wrap::WrapGsBuild(&key);
   void *cso = ureg ?
      ureg_create_shader_and_destroy(ureg, device->pipe) : NULL;
   if (!cso) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "limited D3D9 coordinate wrapping "
                    "owner=d3d9-draw reason=wrap-gs-creation-failed "
                    "fallback=draw-without-wrap device=%p ps=%p key=0x%08x "
                    "prim_vertices=%u varyings=%u clip_planes=0x%02x\n",
                    (void *)device, (const void *)ps, key_hash, prim_vertices,
                    (unsigned)key.num_varyings,
                    (unsigned)key.clip_plane_mask);
      return NULL;
   }

   const bool had_old =
      !d3d10umd_d9wrap::WrapGsKeyIsEmpty(&device->wrap_gs_keys[slot]);
   const uint32_t old_hash = had_old ?
      d3d10umd_d9wrap::WrapGsKeyHash(&device->wrap_gs_keys[slot]) : 0;

   /* 腾出的槽先解绑再删：上一笔绘制失败时它可能还绑在上下文上。 */
   if (device->wrap_gs[slot]) {
      device->pipe->bind_gs_state(device->pipe, NULL);
      device->pipe->delete_gs_state(device->pipe, device->wrap_gs[slot]);
   }
   device->wrap_gs[slot] = cso;
   device->wrap_gs_keys[slot] = key;

   /* 开发板据这一行确认坐标环绕的绘制绑了几何着色器（进程内只写第一次）。
    * wrapped 列出掩码非零的各项：语义名、序号与掩码。 */
   static volatile LONG logged_first;
   if (InterlockedCompareExchange(&logged_first, 1, 0) == 0) {
      char wrapped[96];
      size_t used = 0;
      wrapped[0] = 0;
      for (unsigned i = 0; i < key.num_varyings; ++i) {
         if (!key.varyings[i].mask || used >= sizeof(wrapped))
            continue;
         const int n = snprintf(wrapped + used, sizeof(wrapped) - used,
                                "%s%u.%u:0x%x", used ? "," : "",
                                (unsigned)key.varyings[i].semantic,
                                (unsigned)key.varyings[i].index,
                                (unsigned)key.varyings[i].mask);
         if (n < 0)
            break;
         used += (size_t)n;
      }
      DebugPrintf("d3d9ddi: coordinate wrap GS created: object=%p "
                  "key=0x%08x ps=%p prim_vertices=%u varyings=%u "
                  "wrapped=%s clip_planes=0x%02x\n",
                  cso, key_hash, (const void *)ps, prim_vertices,
                  (unsigned)key.num_varyings, wrapped,
                  (unsigned)key.clip_plane_mask);
   }

   char key_text[16];
   char old_key_text[16];
   snprintf(key_text, sizeof(key_text), "0x%08x", key_hash);
   if (had_old)
      snprintf(old_key_text, sizeof(old_key_text), "0x%08x", old_hash);
   D3D9LogNewShaderObject("GS", cso, "wrap-gs", key_text,
                          had_old ? old_key_text : NULL);
   return cso;
}

static void
D3D9SetBlendColor(D3D9Device *device)
{
   struct pipe_blend_color state;

   d3d10umd_d9state::BlendColorToPipe(
      device->render_states[D3DRS_BLENDFACTOR], state.color);
   device->pipe->set_blend_color(device->pipe, &state);
}

/* 三个 gallium 状态对象换成设备上的缓存——键填充（读设备
 * 状态）与建构（只吃键）分开，键相等复用、不等重建。建构函数签名只收
 * pipe 与键，读不到设备：键少收一个消费中的状态编译不过。键的字段集合与
 * 建构函数消费的状态一一对应，单测核键的相等判定。 */
static void
D3D9FillBlendKey(const D3D9Device *device,
                 d3d10umd_d9state::BlendKey *key)
{
   key->alpha_blend_enable =
      device->render_states[D3DRS_ALPHABLENDENABLE];
   key->src_blend = device->render_states[D3DRS_SRCBLEND];
   key->dest_blend = device->render_states[D3DRS_DESTBLEND];
   key->blend_op = device->render_states[D3DRS_BLENDOP];
   key->separate_alpha =
      device->render_states[D3DRS_SEPARATEALPHABLENDENABLE];
   key->src_blend_alpha = device->render_states[D3DRS_SRCBLENDALPHA];
   key->dest_blend_alpha = device->render_states[D3DRS_DESTBLENDALPHA];
   key->blend_op_alpha = device->render_states[D3DRS_BLENDOPALPHA];
   static const UINT color_write_states[4] = {
      D3DRS_COLORWRITEENABLE,
      D3DRS_COLORWRITEENABLE1,
      D3DRS_COLORWRITEENABLE2,
      D3DRS_COLORWRITEENABLE3,
   };
   for (UINT i = 0; i < ARRAYSIZE(color_write_states); ++i)
      key->color_write[i] = device->render_states[color_write_states[i]];
}

static_assert(sizeof(d3d10umd_d9state::BlendKey) == sizeof(UINT) * 12,
              "BlendKey has padding");
static_assert(sizeof(((d3d10umd_d9state::BlendKey *)0)->color_write) ==
                 sizeof(UINT) * d3d10umd_d9state::BLEND_RT_COUNT,
              "BlendKey color_write count drift");

/* 这组混合键是不是双源混合（判定见 D3D9StateConvert.h 的 BlendUsesDualSource）。 */
static bool
D3D9BlendKeyUsesDualSource(const d3d10umd_d9state::BlendKey *key)
{
   return d3d10umd_d9state::BlendUsesDualSource(
      key->alpha_blend_enable, key->src_blend, key->dest_blend,
      key->separate_alpha, key->src_blend_alpha, key->dest_blend_alpha);
}

static void *
D3D9CreateBlendState(struct pipe_context *pipe,
                     const d3d10umd_d9state::BlendKey *key)
{
   struct pipe_blend_state state;
   memset(&state, 0, sizeof(state));

   if (key->alpha_blend_enable) {
      const UINT blend_op = key->blend_op ? key->blend_op : D3DBLENDOP_ADD;
      const bool separate_alpha = key->separate_alpha != 0;
      const UINT blend_op_alpha =
         separate_alpha && key->blend_op_alpha ?
         key->blend_op_alpha : blend_op;

      /* 生效的四个因子（缺省替换、BOTHSRCALPHA 族展开、alpha 因子跟随）。 */
      unsigned factors[d3d10umd_d9state::BLEND_FACTOR_COUNT];
      d3d10umd_d9state::BlendResolveFactors(
         key->src_blend, key->dest_blend, key->separate_alpha,
         key->src_blend_alpha, key->dest_blend_alpha, factors);

      state.rt[0].blend_enable = 1;
      state.rt[0].rgb_src_factor =
         d3d10umd_d9state::BlendFactorToPipe(factors[0]);
      state.rt[0].rgb_dst_factor =
         d3d10umd_d9state::BlendFactorToPipe(factors[1]);
      state.rt[0].rgb_func = d3d10umd_d9state::BlendOpToPipe(blend_op);
      state.rt[0].alpha_src_factor =
         d3d10umd_d9state::BlendFactorToPipe(factors[2]);
      state.rt[0].alpha_dst_factor =
         d3d10umd_d9state::BlendFactorToPipe(factors[3]);
      state.rt[0].alpha_func =
         d3d10umd_d9state::BlendOpToPipe(blend_op_alpha);
   } else {
      state.rt[0].rgb_src_factor = PIPE_BLENDFACTOR_ONE;
      state.rt[0].rgb_dst_factor = PIPE_BLENDFACTOR_ZERO;
      state.rt[0].rgb_func = PIPE_BLEND_ADD;
      state.rt[0].alpha_src_factor = PIPE_BLENDFACTOR_ONE;
      state.rt[0].alpha_dst_factor = PIPE_BLENDFACTOR_ZERO;
      state.rt[0].alpha_func = PIPE_BLEND_ADD;
   }

   /* 四个渲染目标都描述（max_rt 取 3）：max_rt 留 0 时 panfrost 把第 1～3 个
    * 目标当成"不写"，多渲染目标绘制只写第 0 个目标（开发板 -states 的 mrt 相
    * 第 1 个目标读回清屏色）。双源混合时只描述第 0 个目标。换算与理由见
    * D3D9StateConvert.h 的 BlendRtLayout。 */
   unsigned max_rt = 0;
   bool independent = false;
   d3d10umd_d9state::BlendRtLayout(key->color_write,
                                   D3D9BlendKeyUsesDualSource(key), &max_rt,
                                   &independent);
   state.max_rt = max_rt;
   state.independent_blend_enable = independent ? 1 : 0;
   state.rt[0].colormask = d3d10umd_d9state::ColorWriteMaskToPipe(
      key->color_write[0]);
   for (UINT i = 1; i < ARRAYSIZE(key->color_write); ++i) {
      state.rt[i] = state.rt[0];
      state.rt[i].colormask = d3d10umd_d9state::ColorWriteMaskToPipe(
         key->color_write[i]);
   }

   return pipe->create_blend_state(pipe, &state);
}

static void
D3D9FillRasterizerKey(const D3D9Device *device, bool position_t_depth_clamp,
                      bool point_position_gs,
                      d3d10umd_d9state::RasterizerKey *key)
{
   key->shade_mode = device->render_states[D3DRS_SHADEMODE];
   key->scissor_test_enable =
      device->render_states[D3DDDIRS_SCISSORTESTENABLE];
   key->last_pixel = device->render_states[D3DRS_LASTPIXEL];
   key->cull_mode = device->render_states[D3DRS_CULLMODE];
   key->fill_mode = device->render_states[D3DRS_FILLMODE];
   key->depth_bias = device->render_states[D3DRS_DEPTHBIAS];
   key->slope_scale_depth_bias =
      device->render_states[D3DRS_SLOPESCALEDEPTHBIAS];
   key->point_size = device->render_states[D3DRS_POINTSIZE];
   key->point_size_min = device->render_states[D3DRS_POINTSIZE_MIN];
   key->point_size_max = device->render_states[D3DRS_POINTSIZE_MAX];
   key->point_sprite_enable = device->render_states[D3DRS_POINTSPRITEENABLE];
   /* 裁剪面掩码进键。panfrost
    * 的像素着色器编译只在 pipe_rasterizer_state.clip_plane_enable 非零时
    * 把片元 discard 注进去（pan_shader.c 的 build_fs_key 与
    * nir_lower_clip_fs）；掩码为零时片元不做裁剪，顶点尾段产出的 CLIPDIST
    * 不被消费。 */
   key->clip_plane_enable =
      d3d10umd_d9state::ClipPlaneMaskToPipe(
         device->render_states[D3DRS_CLIPPLANEENABLE]);
   key->position_t_depth_clamp = position_t_depth_clamp ? 1u : 0u;
   key->point_position_gs = point_position_gs ? 1u : 0u;
}

static_assert(sizeof(d3d10umd_d9state::RasterizerKey) == sizeof(UINT) * 14,
              "RasterizerKey has padding");

static void *
D3D9CreateRasterizerState(struct pipe_context *pipe,
                          const d3d10umd_d9state::RasterizerKey *key)
{
   struct pipe_rasterizer_state state;
   memset(&state, 0, sizeof(state));
   state.half_pixel_center = 1;
   state.bottom_edge_rule = 0;
   state.clip_halfz = 1;
   const bool depth_clamp = key->position_t_depth_clamp != 0;
   const bool point_position_gs = key->point_position_gs != 0;
   const bool point_sprite = key->point_sprite_enable != 0;
   state.flatshade =
      d3d10umd_d9state::ShadeModeIsFlat(key->shade_mode);
   state.flatshade_first = 1;
   state.depth_clip_near = depth_clamp ? 0 : 1;
   state.depth_clip_far = depth_clamp ? 0 : 1;
   state.depth_clamp = depth_clamp ? 1 : 0;
   state.scissor = key->scissor_test_enable ? 1 : 0;
   state.line_last_pixel = key->last_pixel ? 1 : 0;
   state.multisample = 1;
   state.cull_face = d3d10umd_d9state::CullModeToPipe(key->cull_mode);
   /* 线框与点填充由驱动展开（D3D9Unfilled.h）：三角形照原样交下去，填充模式
    * 写进两面。剔除先于展开，深度偏移按原三角形算一次。 */
   state.fill_front = d3d10umd_d9state::FillModeToPipe(key->fill_mode);
   state.fill_back = state.fill_front;
   /* 深度偏移转 offset_units/offset_scale。D3D9 只对三角形偏移（线框与点填充
    * 的三角形也按三角形偏移），offset_tri 按非零置位；点列表与线图元不偏移，
    * offset_point、offset_line 保持 0。 */
   {
      float bias_units = 0.0f;
      float bias_scale = 0.0f;
      if (d3d10umd_d9state::DepthBiasOffsets(key->depth_bias,
                                             key->slope_scale_depth_bias,
                                             &bias_units, &bias_scale)) {
         state.offset_tri = 1;
         state.offset_units = bias_units;
         state.offset_scale = bias_scale;
      }
   }
   state.line_width = 1.0f;
   state.point_size = d3d10umd_d9state::PointSizeToPipe(
      key->point_size, key->point_size_min, key->point_size_max);
   state.point_quad_rasterization =
      !point_position_gs &&
      (state.point_size > 1.0f || point_sprite);
   state.sprite_coord_mode = PIPE_SPRITE_COORD_UPPER_LEFT;
   if (!point_position_gs && point_sprite)
      state.sprite_coord_enable = 0xff;
   /* 裁剪面使能位进光栅化状态。panfrost 的
    * 模型：顶点着色器输出 CLIPDIST（nine 翻译尾段已有，点积对 oPos），
    * 像素着色器编译按该掩码把"插值裁剪距离小于 0 就丢弃"注进片元
    * （nir_lower_clip_fs）；掩码为 0 时什么都不注。
    * 光栅化状态变了经 FS 键重选变体（panfrost_build_fs_key 收该字段）。 */
   state.clip_plane_enable = key->clip_plane_enable;
   return pipe->create_rasterizer_state(pipe, &state);
}

static float
D3D9PointSize(const D3D9Device *device)
{
   /* 换算在纯判定头（PointSizeToPipe，非有限位型按缺省
    * 处理），这里只取三个渲染状态。 */
   return d3d10umd_d9state::PointSizeToPipe(
      device->render_states[D3DRS_POINTSIZE],
      device->render_states[D3DRS_POINTSIZE_MIN],
      device->render_states[D3DRS_POINTSIZE_MAX]);
}

static void
D3D9FillDepthStencilKey(const D3D9Device *device,
                        d3d10umd_d9state::DepthStencilKey *key)
{
   memset(key, 0, sizeof(*key));
   key->has_depth_stencil = device->depth_stencil ? 1u : 0u;
   key->z_enable = device->render_states[D3DDDIRS_ZENABLE];
   key->z_write_enable = device->render_states[D3DDDIRS_ZWRITEENABLE];
   key->z_func = device->render_states[D3DDDIRS_ZFUNC];
   key->alpha_test_enable = device->render_states[D3DRS_ALPHATESTENABLE];
   key->alpha_func = device->render_states[D3DRS_ALPHAFUNC];
   key->alpha_ref = device->render_states[D3DRS_ALPHAREF];
   key->stencil_enable = device->render_states[D3DRS_STENCILENABLE];
   key->stencil_func = device->render_states[D3DRS_STENCILFUNC];
   key->stencil_fail = device->render_states[D3DRS_STENCILFAIL];
   key->stencil_zfail = device->render_states[D3DRS_STENCILZFAIL];
   key->stencil_pass = device->render_states[D3DRS_STENCILPASS];
   key->stencil_mask = device->render_states[D3DRS_STENCILMASK];
   key->stencil_writemask = device->render_states[D3DRS_STENCILWRITEMASK];
   key->twosided = device->render_states[D3DRS_TWOSIDEDSTENCILMODE];
   key->ccw_stencil_func = device->render_states[D3DRS_CCW_STENCILFUNC];
   key->ccw_stencil_fail = device->render_states[D3DRS_CCW_STENCILFAIL];
   key->ccw_stencil_zfail = device->render_states[D3DRS_CCW_STENCILZFAIL];
   key->ccw_stencil_pass = device->render_states[D3DRS_CCW_STENCILPASS];
}

static_assert(sizeof(d3d10umd_d9state::DepthStencilKey) == sizeof(UINT) * 19,
              "DepthStencilKey has padding");

static void *
D3D9CreateDepthStencilState(struct pipe_context *pipe,
                            const d3d10umd_d9state::DepthStencilKey *key)
{
   struct pipe_depth_stencil_alpha_state state;
   memset(&state, 0, sizeof(state));

   /* 深度与模板的使能都以绑了深度模板面为前提（键字段
    * has_depth_stencil）。 */
   const bool depth_active = key->has_depth_stencil &&
      key->z_enable != D3DZB_FALSE;
   state.depth_enabled = depth_active ? 1 : 0;
   state.depth_writemask = depth_active && key->z_write_enable ? 1 : 0;
   state.depth_func = d3d10umd_d9state::CompareToPipe(
      key->z_func ? key->z_func : D3DCMP_LESSEQUAL);
   state.alpha_enabled = key->alpha_test_enable ? 1 : 0;
   state.alpha_func = d3d10umd_d9state::CompareToPipe(
      key->alpha_func ? key->alpha_func : D3DCMP_ALWAYS);
   state.alpha_ref_value = (float)(key->alpha_ref & 0xff) / 255.0f;

   if (key->has_depth_stencil && key->stencil_enable) {
      struct pipe_stencil_state *front = &state.stencil[0];
      struct pipe_stencil_state *back = &state.stencil[1];
      const UINT stencil_mask = key->stencil_mask;
      const UINT stencil_write_mask = key->stencil_writemask;

      front->enabled = 1;
      front->func = d3d10umd_d9state::CompareToPipe(
         key->stencil_func ? key->stencil_func : D3DCMP_ALWAYS);
      front->fail_op = d3d10umd_d9state::StencilOpToPipe(
         key->stencil_fail ? key->stencil_fail : D3DSTENCILOP_KEEP);
      front->zfail_op = d3d10umd_d9state::StencilOpToPipe(
         key->stencil_zfail ? key->stencil_zfail : D3DSTENCILOP_KEEP);
      front->zpass_op = d3d10umd_d9state::StencilOpToPipe(
         key->stencil_pass ? key->stencil_pass : D3DSTENCILOP_KEEP);
      front->valuemask = stencil_mask;
      front->writemask = stencil_write_mask;

      if (key->twosided) {
         *back = *front;
         back->enabled = 1;
         back->func = d3d10umd_d9state::CompareToPipe(
            key->ccw_stencil_func ? key->ccw_stencil_func : D3DCMP_ALWAYS);
         back->fail_op =
            d3d10umd_d9state::StencilOpToPipe(
               key->ccw_stencil_fail ? key->ccw_stencil_fail :
               D3DSTENCILOP_KEEP);
         back->zfail_op =
            d3d10umd_d9state::StencilOpToPipe(
               key->ccw_stencil_zfail ? key->ccw_stencil_zfail :
               D3DSTENCILOP_KEEP);
         back->zpass_op =
            d3d10umd_d9state::StencilOpToPipe(
               key->ccw_stencil_pass ? key->ccw_stencil_pass :
               D3DSTENCILOP_KEEP);
      }
   }

   return pipe->create_depth_stencil_alpha_state(pipe, &state);
}

/* 缓存的三个状态对象：键相等复用，不等时重建并换下旧对象（旧对象此时已
 * 解绑——绘制结束一律 bind NULL，见绘制收尾）。无法创建新对象时保留旧对象
 * 与旧键，下次绘制重试。 */
static bool
D3D9EnsureBlendState(D3D9Device *device,
                     const d3d10umd_d9state::BlendKey *key)
{
   if (device->blend_state &&
       d3d10umd_d9state::StateKeySame(&device->blend_state_key, key))
      return true;

   void *state = D3D9CreateBlendState(device->pipe, key);
   if (!state)
      return false;
   if (device->blend_state)
      device->pipe->delete_blend_state(device->pipe, device->blend_state);
   device->blend_state = state;
   device->blend_state_key = *key;
   return true;
}

static bool
D3D9EnsureRasterizerState(D3D9Device *device,
                          const d3d10umd_d9state::RasterizerKey *key)
{
   if (device->rasterizer_state &&
       d3d10umd_d9state::StateKeySame(&device->rasterizer_state_key, key))
      return true;

   void *state = D3D9CreateRasterizerState(device->pipe, key);
   if (!state)
      return false;
   if (device->rasterizer_state)
      device->pipe->delete_rasterizer_state(device->pipe,
                                            device->rasterizer_state);
   device->rasterizer_state = state;
   device->rasterizer_state_key = *key;
   return true;
}

static bool
D3D9EnsureDepthStencilState(D3D9Device *device,
                            const d3d10umd_d9state::DepthStencilKey *key)
{
   if (device->dsa_state &&
       d3d10umd_d9state::StateKeySame(&device->dsa_state_key, key))
      return true;

   void *state = D3D9CreateDepthStencilState(device->pipe, key);
   if (!state)
      return false;
   if (device->dsa_state)
      device->pipe->delete_depth_stencil_alpha_state(device->pipe,
                                                     device->dsa_state);
   device->dsa_state = state;
   device->dsa_state_key = *key;
   return true;
}

static void
D3D9BindViewport(D3D9Device *device)
{
   struct pipe_viewport_state state;
   memset(&state, 0, sizeof(state));

   /* 算式在纯判定头（ViewportToPipe）。D3D9 定义像素中心
    * 在整数窗口坐标，gallium 侧 half_pixel_center=1，平移补半像素。 */
   d3d10umd_d9state::ViewportToPipe(device->viewport.X, device->viewport.Y,
                                    device->viewport.Width,
                                    device->viewport.Height,
                                    device->zrange.MinZ, device->zrange.MaxZ,
                                    state.scale, state.translate);
   device->pipe->set_viewport_states(device->pipe, 0, 1, &state);
}

static bool
D3D9BindFramebuffer(D3D9Device *device, struct pipe_framebuffer_state *fb)
{
   memset(fb, 0, sizeof(*fb));

   D3D9Resource *rt = D3D9CastResource(device->render_targets[0]);
   if (!rt || !rt->pipe_resource)
      return false;

   D3D9SubResource *rt_sub =
      D3D9GetSubResource(device->render_targets[0],
                         device->render_target_subresources[0]);
   if (!rt_sub)
      return false;

   fb->width = rt_sub->width;
   fb->height = rt_sub->height;

   const UINT max_render_targets =
      MIN2((UINT)ARRAYSIZE(device->render_targets),
           (UINT)ARRAYSIZE(fb->cbufs));
   for (UINT i = 0; i < max_render_targets; ++i) {
      D3D9Resource *cbuf_resource =
         D3D9CastResource(device->render_targets[i]);
      if (!cbuf_resource || !cbuf_resource->pipe_resource)
         continue;

      D3D9SubResource *cbuf_sub =
         D3D9GetSubResource(device->render_targets[i],
                            device->render_target_subresources[i]);
      if (!cbuf_sub || cbuf_sub->width != fb->width ||
          cbuf_sub->height != fb->height)
         continue;

      fb->cbufs[i].format = cbuf_resource->pipe_resource->format;
      /* sRGB 写出经视图格式实现——SRGBWRITEENABLE 使能时把
       * cbuf 格式换成 sRGB 变体，硬件写回时做线性到 sRGB 的换算（gallium 的
       * cbuf format 就是写入口径）。帧缓冲每次绘制重建、绘制结束解绑，状态
       * 切换只影响下一次重建的视图格式（"切换只重建视图"）；本状态不进
       * 混合/光栅化/深度模板三个缓存键——三个键的字段集合与建构函数消费的
       * 状态一一对应（D3D9StateConvert.h），没有一个键消费它，无冲突。
       * D3DDDIRS_SRGBWRITEENABLE 是 BOOL 语义，保留原始 DWORD 任意非零按
       * TRUE（SrgbWriteEnable）。 */
      if (d3d10umd_d9state::SrgbWriteEnable(
             device->render_states[D3DDDIRS_SRGBWRITEENABLE])) {
         const enum pipe_format srgb_format =
            util_format_srgb(fb->cbufs[i].format);
         if (srgb_format != PIPE_FORMAT_NONE) {
            fb->cbufs[i].format = srgb_format;
         } else {
            /* SDK 把本状态限定在暴露 D3DUSAGE_QUERY_SRGBWRITE 的格式：没有
             * sRGB 变体的格式（浮点与整型一类）按线性写，原生驱动同样忽略；
             * 按"拒绝要写原因"记一次（目标序号与格式）。 */
            static volatile LONG logged;
            D3D9WarnOncef(
               &logged,
               "inactive D3D9 render-target sRGB owner=d3d9-draw "
               "reason=render-target-format-has-no-srgb-view "
               "compatibility=write-linear rt=%u format=%u\n",
               i, (unsigned)fb->cbufs[i].format);
         }
      }
      fb->cbufs[i].level =
         D3D9PipeMipLevel(cbuf_resource,
                          device->render_target_subresources[i]);
      fb->cbufs[i].first_layer =
         D3D9PipeLayer(cbuf_resource,
                       device->render_target_subresources[i]);
      fb->cbufs[i].last_layer = fb->cbufs[i].first_layer;
      fb->cbufs[i].texture = cbuf_resource->pipe_resource;
      fb->nr_cbufs = i + 1;
   }

   D3D9Resource *zs = D3D9CastResource(device->depth_stencil);
   if (zs && zs->pipe_resource) {
      D3D9SubResource *zs_sub = D3D9GetSubResource(device->depth_stencil, 0);
      if (zs_sub && zs_sub->width >= fb->width && zs_sub->height >= fb->height) {
         fb->zsbuf.format = zs->pipe_resource->format;
         fb->zsbuf.level = 0;
         fb->zsbuf.first_layer = 0;
         fb->zsbuf.last_layer = 0;
         fb->zsbuf.texture = zs->pipe_resource;
      } else if (zs_sub) {
         /* 深度模板面小于渲染目标时不绑（gallium 的 zsbuf 尺
          * 寸不能小于帧缓冲），深度与模板测试随之失效；D3D9 要求它不小于
          * 渲染目标，按"拒绝要写原因"记一次（对象、尺寸与目标尺寸）。 */
         static volatile LONG logged;
         D3D9WarnOncef(&logged,
                       "inactive D3D9 depth-stencil binding owner=d3d9-draw "
                       "reason=depth-stencil-smaller-than-render-target "
                       "resource=%p size=%ux%u render-target=%ux%u\n",
                       (const void *)zs, zs_sub->width, zs_sub->height,
                       fb->width, fb->height);
      }
   }

   device->pipe->set_framebuffer_state(device->pipe, fb);
   return true;
}

static void *
D3D9CreateNineVsConstants(D3D9Device *device, unsigned *out_size)
{
   const D3D9Object *shader =
      (const D3D9Object *)device->vertex_shader_func;
   const unsigned *ranges = shader ? shader->translated_vs_const_ranges : NULL;
   const unsigned size = shader ? shader->translated_vs_const_used_size : 0;
   const unsigned max_consts = size / sizeof(uint32_t[4]);
   uint32_t (*constants)[4];
   unsigned dst = 0;
   const bool native_integers =
      device->screen->shader_caps[MESA_SHADER_VERTEX].integers;

   if (out_size)
      *out_size = 0;

   if (!size || !max_consts)
      return NULL;

   constants = (uint32_t (*)[4])calloc(1, size);
   if (!constants)
      return NULL;

   if (ranges) {
      for (unsigned range = 0; ranges[range * 2 + 1] && dst < max_consts;
           ++range) {
         const unsigned start = ranges[range * 2];
         const unsigned count = ranges[range * 2 + 1];

         for (unsigned i = 0; i < count && dst < max_consts; ++i, ++dst) {
            const unsigned slot = start + i;

            D3D9StoreNineVsConstantSlot(device, constants[dst], slot,
                                        native_integers);
         }
      }
   } else {
      for (unsigned i = 0; i < max_consts; ++i)
         D3D9StoreNineVsConstantSlot(device, constants[i], i,
                                     native_integers);
   }

   D3D9OverlayNineLocalFloatConstants(constants, max_consts,
                                      shader ?
                                      shader->translated_vs_lconstf_ranges :
                                      NULL,
                                      shader ?
                                      shader->translated_vs_lconstf_data :
                                      NULL);

   if (out_size)
      *out_size = size;
   return constants;
}

static void *
D3D9CreateNinePsConstants(D3D9Device *device, const D3D9Object *shader,
                          unsigned *out_size)
{
   const unsigned *ranges = shader ? shader->translated_ps_const_ranges : NULL;
   const unsigned size = shader ? shader->translated_ps_const_used_size : 0;
   const unsigned max_consts = size / sizeof(uint32_t[4]);
   uint32_t (*constants)[4];
   unsigned dst = 0;
   const bool native_integers =
      device->screen->shader_caps[MESA_SHADER_FRAGMENT].integers;

   if (out_size)
      *out_size = 0;

   if (!size || !max_consts)
      return NULL;

   constants = (uint32_t (*)[4])calloc(1, size);
   if (!constants)
      return NULL;

   if (ranges) {
      for (unsigned range = 0; ranges[range * 2 + 1] && dst < max_consts;
           ++range) {
         const unsigned start = ranges[range * 2];
         const unsigned count = ranges[range * 2 + 1];

         for (unsigned i = 0; i < count && dst < max_consts; ++i, ++dst) {
            const unsigned slot = start + i;

            D3D9StoreNinePsConstantSlot(device, constants[dst], slot,
                                        native_integers);
         }
      }
   } else {
      for (unsigned i = 0; i < max_consts; ++i)
         D3D9StoreNinePsConstantSlot(device, constants[i], i,
                                     native_integers);
   }

   D3D9OverlayNineLocalFloatConstants(constants, max_consts,
                                      shader ?
                                      shader->translated_ps_lconstf_ranges :
                                      NULL,
                                      shader ?
                                      shader->translated_ps_lconstf_data :
                                      NULL);

   if (out_size)
      *out_size = size;
   return constants;
}

/* 采样寻址与过滤的换算在纯判定头 D3D9StateConvert.h
 * （TextureAddressToPipe/TextureFilterToPipe/TextureMipFilterToPipe）。 */

static void
D3D9InitSamplerLod(struct pipe_sampler_state *sampler)
{
   sampler->min_lod = 0.0f;
   sampler->max_lod = PIPE_MAX_TEXTURE_LEVELS - 1;
}

static bool
D3D9UploadTexture(D3D9Device *device, D3D9Resource *texture)
{
   if (!device || !texture)
      return false;

   for (UINT i = 0; i < texture->surf_count; ++i) {
      if (!D3D9UploadSubResource(device, texture, i))
         return false;
   }

   return true;
}

static UINT
D3D9TextureLayerCount(const struct pipe_resource *resource)
{
   if (!resource)
      return 0;

   switch (resource->target) {
   case PIPE_TEXTURE_1D_ARRAY:
   case PIPE_TEXTURE_2D_ARRAY:
   case PIPE_TEXTURE_CUBE:
   case PIPE_TEXTURE_CUBE_ARRAY:
      return resource->array_size;
   case PIPE_TEXTURE_3D:
      return resource->depth0;
   default:
      return 1;
   }
}

static bool
D3D9GenerateAutogenMipmaps(D3D9Device *device, D3D9Resource *texture)
{
   if (!device || !device->pipe || !texture || !texture->pipe_resource ||
       !texture->autogen_mipmap_dirty)
      return true;

   struct pipe_resource *resource = texture->pipe_resource;
   if (resource->target == PIPE_BUFFER || !resource->last_level) {
      texture->autogen_mipmap_dirty = false;
      return true;
   }

   const UINT layer_count = D3D9TextureLayerCount(resource);
   if (!layer_count)
      return false;

   if (!util_gen_mipmap(device->pipe, resource, resource->format, 0,
                        resource->last_level, 0, layer_count - 1,
                        PIPE_TEX_FILTER_LINEAR)) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "unsupported D3D9 autogen mipmap "
                    "resource=%p target=%u format=%u levels=%u\n",
                    texture, resource->target, resource->format,
                    resource->last_level + 1);
      return false;
   }

   texture->autogen_mipmap_dirty = false;
   return true;
}

/* MAXMIPLEVEL 到采样视图级次的判定在纯判定头
 * （SamplerViewFirstLevel/SamplerViewLastLevel），这里只取状态与纹理级数。 */
static UINT
D3D9TextureBaseLevel(D3D9Device *device, UINT stage, D3D9Resource *texture)
{
   const UINT texture_levels = texture->pipe_resource->last_level + 1;
   return d3d10umd_d9state::SamplerViewFirstLevel(
      device->texture_stage_states[stage][D3DDDITSS_MIPFILTER],
      device->texture_stage_states[stage][D3DDDITSS_MAXMIPLEVEL],
      texture_levels);
}

static UINT
D3D9TextureLastLevel(D3D9Device *device, UINT stage, D3D9Resource *texture,
                     UINT base_level)
{
   return d3d10umd_d9state::SamplerViewLastLevel(
      device->texture_stage_states[stage][D3DDDITSS_MIPFILTER],
      device->texture_stage_states[stage][D3DDDITSS_MAXMIPLEVEL],
      base_level, texture->pipe_resource->last_level);
}

static bool
D3D9FillSamplerState(D3D9Device *device, UINT stage,
                     struct pipe_sampler_state *sampler)
{
   if (!device || !sampler || stage >= ARRAYSIZE(device->texture_stage_states))
      return false;

   memset(sampler, 0, sizeof(*sampler));
   D3D9InitSamplerLod(sampler);
   /* 换算在纯判定头 D3D9StateConvert.h；MIRRORONCE 按真 mirror-clamp 换算
    * （panfrost 支持），BORDER 的自定义边框色随 CLAMP_TO_BORDER 生效
    * （panfrost 把 border_color 写进采样器描述字）。 */
   sampler->wrap_s = d3d10umd_d9state::TextureAddressToPipe(
      device->texture_stage_states[stage][D3DDDITSS_ADDRESSU]);
   sampler->wrap_t = d3d10umd_d9state::TextureAddressToPipe(
      device->texture_stage_states[stage][D3DDDITSS_ADDRESSV]);
   sampler->wrap_r = d3d10umd_d9state::TextureAddressToPipe(
      device->texture_stage_states[stage][D3DDDITSS_ADDRESSW]);
   sampler->min_img_filter = d3d10umd_d9state::TextureFilterToPipe(
      device->texture_stage_states[stage][D3DDDITSS_MINFILTER]);
   sampler->mag_img_filter = d3d10umd_d9state::TextureFilterToPipe(
      device->texture_stage_states[stage][D3DDDITSS_MAGFILTER]);
   sampler->min_mip_filter = d3d10umd_d9state::TextureMipFilterToPipe(
      device->texture_stage_states[stage][D3DDDITSS_MIPFILTER]);
   sampler->lod_bias = d3d10umd_d9state::SamplerLodBias(
      device->texture_stage_states[stage][D3DDDITSS_MIPMAPLODBIAS]);
   if (device->texture_stage_states[stage][D3DDDITSS_MINFILTER] ==
          D3DTEXF_ANISOTROPIC ||
       device->texture_stage_states[stage][D3DDDITSS_MAGFILTER] ==
          D3DTEXF_ANISOTROPIC) {
      sampler->max_anisotropy = d3d10umd_d9state::SamplerAnisotropyToPipe(
         device->texture_stage_states[stage][D3DDDITSS_MAXANISOTROPY]);
   }
   /* 边框色与 D3DRS_BLENDFACTOR 同为 D3DCOLOR，拆位共用 BlendColorToPipe。 */
   d3d10umd_d9state::BlendColorToPipe(
      device->texture_stage_states[stage][D3DDDITSS_BORDERCOLOR],
      sampler->border_color.f);
   return true;
}

static UINT
D3D9NullTextureIndex(unsigned tgsi_target)
{
   switch (tgsi_target) {
   case TGSI_TEXTURE_1D:
   case TGSI_TEXTURE_SHADOW1D:
      return 0;
   case TGSI_TEXTURE_2D:
   case TGSI_TEXTURE_SHADOW2D:
      return 1;
   case TGSI_TEXTURE_3D:
      return 2;
   case TGSI_TEXTURE_CUBE:
      return 3;
   default:
      return UINT_MAX;
   }
}

static enum pipe_texture_target
D3D9NullPipeTarget(unsigned tgsi_target)
{
   switch (tgsi_target) {
   case TGSI_TEXTURE_1D:
   case TGSI_TEXTURE_SHADOW1D:
      return PIPE_TEXTURE_1D;
   case TGSI_TEXTURE_2D:
   case TGSI_TEXTURE_SHADOW2D:
      return PIPE_TEXTURE_2D;
   case TGSI_TEXTURE_3D:
      return PIPE_TEXTURE_3D;
   case TGSI_TEXTURE_CUBE:
      return PIPE_TEXTURE_CUBE;
   default:
      return PIPE_MAX_TEXTURE_TYPES;
   }
}

static struct pipe_resource *
D3D9GetNullTexture(D3D9Device *device, unsigned tgsi_target)
{
   const UINT index = D3D9NullTextureIndex(tgsi_target);
   if (!device || !device->screen || index >= ARRAYSIZE(device->null_textures))
      return NULL;

   if (device->null_textures[index])
      return device->null_textures[index];

   const enum pipe_texture_target target = D3D9NullPipeTarget(tgsi_target);
   if (target == PIPE_MAX_TEXTURE_TYPES)
      return NULL;

   struct pipe_resource templ;
   memset(&templ, 0, sizeof(templ));
   templ.target = target;
   templ.format = PIPE_FORMAT_R8G8B8A8_UNORM;
   templ.width0 = 1;
   templ.height0 = 1;
   templ.depth0 = 1;
   templ.array_size = target == PIPE_TEXTURE_CUBE ? 6 : 1;
   templ.last_level = 0;
   templ.nr_samples = 1;
   templ.nr_storage_samples = 1;
   templ.bind = PIPE_BIND_SAMPLER_VIEW;
   templ.usage = PIPE_USAGE_IMMUTABLE;

   device->null_textures[index] =
      device->screen->resource_create(device->screen, &templ);
   return device->null_textures[index];
}

static bool
D3D9CreateNullTextureBinding(D3D9Device *device, UINT stage,
                             unsigned tgsi_target, void **sampler_state,
                             struct pipe_sampler_view **sampler_view)
{
   struct pipe_resource *resource = D3D9GetNullTexture(device, tgsi_target);
   if (!resource)
      return false;

   struct pipe_sampler_state sampler;
   if (!D3D9FillSamplerState(device, stage, &sampler))
      return false;

   struct pipe_sampler_view view;
   u_sampler_view_default_template(&view, resource, resource->format);
   view.target = resource->target;
   view.u.tex.first_level = 0;
   view.u.tex.last_level = 0;
   view.u.tex.first_layer = 0;
   view.u.tex.last_layer = resource->target == PIPE_TEXTURE_CUBE ? 5 : 0;
   view.swizzle_a = PIPE_SWIZZLE_1;
   if (resource->target == PIPE_TEXTURE_CUBE)
      sampler.seamless_cube_map = true;

   *sampler_state = device->pipe->create_sampler_state(device->pipe,
                                                       &sampler);
   *sampler_view = device->pipe->create_sampler_view(device->pipe, resource,
                                                     &view);
   if (!*sampler_state || !*sampler_view) {
      if (*sampler_state) {
         device->pipe->delete_sampler_state(device->pipe, *sampler_state);
         *sampler_state = NULL;
      }
      if (*sampler_view) {
         pipe_sampler_view_release(*sampler_view);
         *sampler_view = NULL;
      }
      return false;
   }

   return true;
}

static bool
D3D9CreateTextureBinding(D3D9Device *device, UINT stage,
                         void **sampler_state,
                         struct pipe_sampler_view **sampler_view)
{
   D3D9Resource *texture = D3D9CastResource(device->textures[stage]);
   if (!texture || !texture->pipe_resource ||
       texture->pipe_resource->target == PIPE_BUFFER ||
       !D3D9UploadTexture(device, texture) ||
       !D3D9GenerateAutogenMipmaps(device, texture))
      return false;

   struct pipe_sampler_state sampler;
   if (!D3D9FillSamplerState(device, stage, &sampler))
      return false;

   struct pipe_resource *view_resource = texture->managed_source_pipe_resource ?
      texture->managed_source_pipe_resource :
      (texture->managed_default_pipe_resource ?
       texture->managed_default_pipe_resource : texture->pipe_resource);
   const UINT view_base_level = texture->managed_source_pipe_resource ?
      texture->managed_source_base_level : 0;
   enum pipe_format view_format = view_resource->format;
   if (d3d10umd_d9state::SamplerSrgbEnable(
          device->texture_stage_states[stage][D3DDDITSS_SRGBTEXTURE])) {
      const enum pipe_format srgb_format = util_format_srgb(view_format);
      if (srgb_format != PIPE_FORMAT_NONE) {
         view_format = srgb_format;
      } else {
         /* 浮点与整型等格式没有 sRGB 视图：原生驱动同样忽略，按"拒绝要写
          * 原因"记一次（对象、格式与取值）。 */
         static volatile LONG logged;
         D3D9WarnOncef(
            &logged,
            "inactive D3D9 sampler sRGB owner=d3d9-draw "
            "reason=texture-format-has-no-srgb-view "
            "compatibility=sample-linear stage=%u format=%u\n",
            stage, (unsigned)view_resource->format);
      }
   }

   const UINT level = D3D9TextureBaseLevel(device, stage, texture);
   const UINT last_level = D3D9TextureLastLevel(device, stage, texture, level);
   const UINT first_view_level =
      MIN2(view_base_level + level, view_resource->last_level);
   const UINT last_view_level =
      MIN2(view_base_level + last_level, view_resource->last_level);
   struct pipe_sampler_view view;
   u_sampler_view_default_template(&view, view_resource, view_format);
   const UINT layer_count = D3D9TextureLayerCount(view_resource);
   view.target = view_resource->target;
   view.u.tex.first_level = first_view_level;
   view.u.tex.last_level = last_view_level;
   view.u.tex.first_layer = 0;
   view.u.tex.last_layer = layer_count ? layer_count - 1 : 0;
   if (view.target == PIPE_TEXTURE_CUBE ||
       view.target == PIPE_TEXTURE_CUBE_ARRAY)
      sampler.seamless_cube_map = true;
   if (texture->format == D3D9_FMT_L8 ||
       texture->format == D3D9_FMT_L16 ||
       texture->format == D3D9_FMT_ATI1) {
      view.swizzle_g = PIPE_SWIZZLE_X;
      view.swizzle_b = PIPE_SWIZZLE_X;
      view.swizzle_a = PIPE_SWIZZLE_1;
   }
   if (texture->format == D3D9_FMT_R16F ||
       texture->format == D3D9_FMT_R32F) {
      view.swizzle_g = PIPE_SWIZZLE_1;
      view.swizzle_b = PIPE_SWIZZLE_1;
      view.swizzle_a = PIPE_SWIZZLE_1;
   }
   if (texture->format == D3D9_FMT_G16R16 ||
       texture->format == D3D9_FMT_G16R16F ||
       texture->format == D3D9_FMT_G32R32F) {
      view.swizzle_b = PIPE_SWIZZLE_1;
      view.swizzle_a = PIPE_SWIZZLE_1;
   }
   if (texture->format == D3D9_FMT_V8U8 ||
       texture->format == D3D9_FMT_V16U16) {
      view.swizzle_b = PIPE_SWIZZLE_1;
      view.swizzle_a = PIPE_SWIZZLE_1;
   }
   if (texture->format == D3D9_FMT_DF16 ||
       texture->format == D3D9_FMT_DF24) {
      view.swizzle_g = PIPE_SWIZZLE_X;
      view.swizzle_b = PIPE_SWIZZLE_X;
      view.swizzle_a = PIPE_SWIZZLE_1;
   }
   if (texture->format == D3D9_FMT_INTZ) {
      view.swizzle_g = PIPE_SWIZZLE_X;
      view.swizzle_b = PIPE_SWIZZLE_X;
      view.swizzle_a = PIPE_SWIZZLE_X;
   }

   *sampler_state = device->pipe->create_sampler_state(device->pipe,
                                                       &sampler);
   *sampler_view = device->pipe->create_sampler_view(device->pipe,
                                                     view_resource,
                                                     &view);
   if (!*sampler_state || !*sampler_view) {
      if (*sampler_state) {
         device->pipe->delete_sampler_state(device->pipe, *sampler_state);
         *sampler_state = NULL;
      }
      if (*sampler_view) {
         pipe_sampler_view_release(*sampler_view);
         *sampler_view = NULL;
      }
      return false;
   }

   return true;
}

static bool
D3D9BindTranslatedTextures(D3D9Device *device, void **sampler_states,
                           struct pipe_sampler_view **sampler_views,
                           UINT *ps_sampler_count,
                           UINT *vs_sampler_count)
{
   UINT ps_count = 0;
   UINT vs_count = 0;
   const D3D9Object *ps = device ?
      (const D3D9Object *)device->pixel_shader : NULL;
   const D3D9Object *vs = device ?
      (const D3D9Object *)device->vertex_shader_func : NULL;
   const uint16_t ps_sampler_mask =
      (ps && ps->kind == D3D9_OBJECT_SHADER) ?
      ps->translated_ps_sampler_mask : 0;
   const uint16_t vs_sampler_mask =
      (vs && vs->kind == D3D9_OBJECT_SHADER) ?
      vs->translated_vs_sampler_mask : 0;

   for (UINT i = 0; i < ARRAYSIZE(device->textures); ++i) {
      sampler_states[i] = NULL;
      sampler_views[i] = NULL;
   }

   for (UINT i = 0; i < NINE_MAX_SAMPLERS_PS; ++i) {
      if (!device->textures[i] && !(ps_sampler_mask & (1u << i)))
         continue;

      bool ok = false;
      if (device->textures[i]) {
         ok = D3D9CreateTextureBinding(device, i, &sampler_states[i],
                                       &sampler_views[i]);
      } else {
         ok = D3D9CreateNullTextureBinding(device, i,
                                           ps->translated_ps_sampler_targets[i],
                                           &sampler_states[i],
                                           &sampler_views[i]);
      }
      if (!ok) {
         for (UINT j = 0; j < ARRAYSIZE(device->textures); ++j) {
            if (sampler_states[j])
               device->pipe->delete_sampler_state(device->pipe,
                                                  sampler_states[j]);
            if (sampler_views[j]) {
               pipe_sampler_view_release(sampler_views[j]);
               sampler_views[j] = NULL;
            }
         }
         return false;
      }
      ps_count = i + 1;
   }

   if (ps_count) {
      device->pipe->bind_sampler_states(device->pipe, MESA_SHADER_FRAGMENT,
                                        0, ps_count, sampler_states);
      device->pipe->set_sampler_views(device->pipe, MESA_SHADER_FRAGMENT,
                                      0, ps_count, 0, sampler_views);
   }

   for (UINT i = 0; i < NINE_MAX_SAMPLERS_VS; ++i) {
      /* 顶点采样器序号到 D3DVERTEXTEXTURESAMPLER0..3 槽号的
       * 换算在纯判定头（VertexTextureStageOfSamplerIndex）；序号 0..3 都
       * 有对应槽号，static_assert 已钉住计数。 */
      const UINT texture_stage =
         d3d10umd_d9state::VertexTextureStageOfSamplerIndex(i);
      if (!device->textures[texture_stage] && !(vs_sampler_mask & (1u << i)))
         continue;

      bool ok = false;
      if (device->textures[texture_stage]) {
         ok = D3D9CreateTextureBinding(device, texture_stage,
                                       &sampler_states[texture_stage],
                                       &sampler_views[texture_stage]);
      } else {
         ok = D3D9CreateNullTextureBinding(device, texture_stage,
                                           vs->translated_vs_sampler_targets[i],
                                           &sampler_states[texture_stage],
                                           &sampler_views[texture_stage]);
      }
      if (!ok) {
         for (UINT j = 0; j < ARRAYSIZE(device->textures); ++j) {
            if (sampler_states[j])
               device->pipe->delete_sampler_state(device->pipe,
                                                  sampler_states[j]);
            if (sampler_views[j]) {
               pipe_sampler_view_release(sampler_views[j]);
               sampler_views[j] = NULL;
            }
         }
         return false;
      }
      vs_count = i + 1;
   }

   if (vs_count) {
      device->pipe->bind_sampler_states(device->pipe, MESA_SHADER_VERTEX,
                                        0, vs_count,
                                        &sampler_states[D3DVERTEXTEXTURESAMPLER0]);
      device->pipe->set_sampler_views(device->pipe, MESA_SHADER_VERTEX,
                                      0, vs_count, 0,
                                      &sampler_views[D3DVERTEXTEXTURESAMPLER0]);
   }

   *ps_sampler_count = ps_count;
   *vs_sampler_count = vs_count;
   return true;
}

static void
D3D9UnbindTranslatedTextures(D3D9Device *device, void **sampler_states,
                             struct pipe_sampler_view **sampler_views,
                             UINT ps_sampler_count, UINT vs_sampler_count)
{
   void *null_samplers[ARRAYSIZE(device->textures)];
   struct pipe_sampler_view *null_views[ARRAYSIZE(device->textures)];

   if (!ps_sampler_count && !vs_sampler_count)
      return;

   memset(null_samplers, 0, sizeof(null_samplers));
   memset(null_views, 0, sizeof(null_views));
   if (ps_sampler_count) {
      device->pipe->bind_sampler_states(device->pipe, MESA_SHADER_FRAGMENT, 0,
                                        ps_sampler_count, null_samplers);
      device->pipe->set_sampler_views(device->pipe, MESA_SHADER_FRAGMENT, 0,
                                      ps_sampler_count, 0, null_views);
   }
   if (vs_sampler_count) {
      device->pipe->bind_sampler_states(device->pipe, MESA_SHADER_VERTEX, 0,
                                        vs_sampler_count, null_samplers);
      device->pipe->set_sampler_views(device->pipe, MESA_SHADER_VERTEX, 0,
                                      vs_sampler_count, 0, null_views);
   }
   for (UINT i = 0; i < ps_sampler_count; ++i) {
      if (sampler_states[i])
         device->pipe->delete_sampler_state(device->pipe, sampler_states[i]);
      if (sampler_views[i])
         pipe_sampler_view_release(sampler_views[i]);
      sampler_states[i] = NULL;
      sampler_views[i] = NULL;
   }
   for (UINT i = 0; i < vs_sampler_count; ++i) {
      const UINT texture_stage =
         d3d10umd_d9state::VertexTextureStageOfSamplerIndex(i);
      if (sampler_states[texture_stage])
         device->pipe->delete_sampler_state(device->pipe,
                                            sampler_states[texture_stage]);
      if (sampler_views[texture_stage])
         pipe_sampler_view_release(sampler_views[texture_stage]);
      sampler_states[texture_stage] = NULL;
      sampler_views[texture_stage] = NULL;
   }
}

static bool
D3D9BufferSubResourceHasLiveCpuData(const D3D9Resource *resource,
                                    const D3D9SubResource *sub)
{
   if (!resource || !sub || !sub->data)
      return false;

   /* 缓冲只有一个子资源，notify-only 的层数按子资源 0 查；嵌套锁只要还有
    * 一层没收到，CPU 后备就是绘制时的真相。 */
   if (D3D9SubResourceNotifyLocked(resource, 0))
      return true;

   return D3D9ResourceUsesCpuBufferStorage(resource) &&
      (sub->cpu_locked || sub->cpu_dirty);
}

static D3D9SubResource *
D3D9GetLiveCpuBufferSubResource(D3D9Resource *resource)
{
   if (!resource || !resource->surf_count)
      return NULL;

   D3D9SubResource *sub = &resource->surfaces[0];
   if (D3D9BufferSubResourceHasLiveCpuData(resource, sub))
      return sub;

   D3D9Resource *source = resource->managed_source_resource;
   if (!source || !source->surf_count)
      return NULL;

   D3D9SubResource *source_sub = &source->surfaces[0];
   return D3D9BufferSubResourceHasLiveCpuData(source, source_sub) ?
      source_sub : NULL;
}

static bool
D3D9FillStreamVertexBuffer(D3D9Device *device, UINT stream,
                           INT first_vertex_offset,
                           struct pipe_vertex_buffer *vbuffer)
{
   if (stream >= ARRAYSIZE(device->streams) ||
       (!device->streams[stream].sysmem &&
        !device->streams[stream].vertex_buffer) ||
       !device->streams[stream].stride)
      return false;

   /* 绘制 2 号入口的字节偏移按 SDK 只作用 stream 0 的非实例
    * 流（FirstVertexOffset/BaseVertexOffset 的 SDK 注释都写 stream 0）；
    * 套用到其余非实例流时，多流绘制的第二个顶点流会被错误偏移。 */
   const INT stream_offset =
      d3d10umd_d9state::StreamDrawOffsetAppliesTo(stream, device->streams[stream].divider) ?
      first_vertex_offset : 0;
   if (device->streams[stream].sysmem) {
      if (stream_offset < 0)
         return false;
      vbuffer->is_user_buffer = true;
      vbuffer->buffer.user = (const uint8_t *)device->streams[stream].sysmem +
                             stream_offset;
   } else {
      D3D9Resource *resource =
         D3D9CastResource(device->streams[stream].vertex_buffer);
      if (!resource || !resource->pipe_resource)
         return false;
      const int64_t buffer_offset =
         (int64_t)device->streams[stream].offset + stream_offset;
      if (buffer_offset < 0)
         return false;
      D3D9SubResource *resource_sub = resource->surf_count ?
         &resource->surfaces[0] : NULL;
      D3D9SubResource *sub = D3D9GetLiveCpuBufferSubResource(resource);
      if (sub) {
         if ((uint64_t)buffer_offset > sub->size)
            return false;
         vbuffer->is_user_buffer = true;
         vbuffer->buffer.user = sub->data + buffer_offset;
         vbuffer->buffer_offset = 0;
         return true;
      }
      if (resource_sub && resource_sub->cpu_dirty &&
          !D3D9UploadSubResource(device, resource, 0))
         return false;
      vbuffer->is_user_buffer = false;
      vbuffer->buffer.resource = resource->pipe_resource;
      vbuffer->buffer_offset = (unsigned)buffer_offset;
   }

   return true;
}

static bool
D3D9UploadWorkerUserVertexBuffers(
   D3D9Device *device,
   const struct pipe_vertex_element *elements,
   UINT element_count,
   bool indexed,
   INT index_bias,
   UINT min_index,
   UINT num_vertices,
   UINT start_vertex,
   UINT vertex_count,
   UINT instance_count,
   struct pipe_vertex_buffer *vbuffers,
   UINT vbuffer_count,
   D3D9AutoUploadResources *uploads)
{
   struct pipe_context *pipe = device ? device->pipe : NULL;
   if (!pipe || !pipe->stream_uploader || !elements || !element_count ||
       !vbuffers || !uploads)
      return false;

   uploads->pipe = pipe;

   const int64_t indexed_first = (int64_t)min_index + index_bias;
   if (indexed && indexed_first < 0)
      return false;

   const uint64_t vertex_first = indexed ?
      (uint64_t)indexed_first : start_vertex;
   const uint64_t vertices = indexed ?
      (num_vertices ? num_vertices : 1) : vertex_count;

   for (UINT stream = 0; stream < vbuffer_count; ++stream) {
      struct pipe_vertex_buffer *vbuffer = &vbuffers[stream];

      uint64_t span = 0;
      UINT stride = 0;
      UINT divisor = 0;
      bool used = false;
      for (UINT i = 0; i < element_count; ++i) {
         const struct pipe_vertex_element *element = &elements[i];
         if (element->vertex_buffer_index != stream)
            continue;

         const unsigned size = util_format_get_blocksize(
            (enum pipe_format)element->src_format);
         if (!size || (used && (stride != element->src_stride ||
                               divisor != element->instance_divisor)))
            return false;

         used = true;
         stride = element->src_stride;
         divisor = element->instance_divisor;
         span = MAX2(span, (uint64_t)element->src_offset + size);
      }

      /* vbuffer_count 是最高有效流号加一，稀疏声明会在数组里留下空项；
       * 这些空项没有可快照的内容。 */
      if (!used)
         continue;
      if (!span || !vbuffer->buffer.user)
         return false;

      const uint64_t first = divisor ? 0 : vertex_first;
      const uint64_t count = divisor ?
         DIV_ROUND_UP((uint64_t)MAX2(instance_count, 1u), divisor) :
         vertices;
      if (!count || span > UINT_MAX ||
          (stride &&
           (first > UINT_MAX / stride ||
            count - 1 > (UINT_MAX - span) / stride)))
         return false;

      const uint64_t source_offset = first * stride;
      const uint64_t size = stride ? (count - 1) * stride + span : span;
      if (source_offset > UINT_MAX - size)
         return false;

      if (!vbuffer->is_user_buffer) {
         if (stream >= ARRAYSIZE(device->streams) ||
             !device->streams[stream].vertex_buffer)
            continue;

         D3D9Resource *resource = D3D9CastResource(
            device->streams[stream].vertex_buffer);
         D3D9SubResource *sub = resource && resource->surf_count ?
            &resource->surfaces[0] : NULL;
         if (!sub || !sub->worker_upload_buffer)
            continue;

         const uint64_t logical_source =
            (uint64_t)vbuffer->buffer_offset + source_offset;
         const uint64_t snapshot_start = sub->worker_upload_source_offset;
         const uint64_t snapshot_end =
            snapshot_start + sub->worker_upload_size;
         if (logical_source < snapshot_start ||
             logical_source + size < logical_source ||
             logical_source + size > snapshot_end)
            continue;

         const uint64_t new_buffer_offset =
            (uint64_t)sub->worker_upload_offset + vbuffer->buffer_offset;
         if (new_buffer_offset < snapshot_start ||
             new_buffer_offset - snapshot_start > UINT_MAX)
            return false;

         vbuffer->buffer.resource = sub->worker_upload_buffer;
         vbuffer->buffer_offset =
            (unsigned)(new_buffer_offset - snapshot_start);
         continue;
      }

      unsigned upload_offset = 0;
      struct pipe_resource *upload_buffer = NULL;
      struct pipe_resource *release_buffer = NULL;
      u_upload_data(pipe->stream_uploader,
                    (unsigned)source_offset,
                    (unsigned)size,
                    16,
                    (const uint8_t *)vbuffer->buffer.user + source_offset,
                    &upload_offset,
                    &upload_buffer,
                    &release_buffer);
      if (!upload_buffer || upload_offset < source_offset) {
         pipe_resource_release(pipe, release_buffer);
         return false;
      }

      uploads->resources[stream] = release_buffer;
      vbuffer->is_user_buffer = false;
      vbuffer->buffer.resource = upload_buffer;
      vbuffer->buffer_offset = upload_offset - (unsigned)source_offset;
   }

   return true;
}

static HRESULT
D3D9DrawDiffuse(D3D9Device *device, D3DPRIMITIVETYPE primitive_type,
                UINT primitive_count, UINT start_vertex,
                INT first_vertex_offset, bool indexed, INT index_bias,
                UINT start_index, UINT min_index, UINT num_vertices,
                UINT index_size, const void *user_indices,
                bool runtime_transformed_vertices)
{
   /* 设备状态门由四个 Draw 入口在参数检查之后、任何早退
    * 之前过；这里不重复过门。 */
   /* 整次绘制（含翻译、状态绑定、描述符发射、提交）在 pipe 访问锁内进行：
    * 应用线程同时可能删着色器、Lock/Unlock 或呈现，见 D3D9Private.h 的锁
    * 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "Draw");

   if (D3D9ConsumeBackendDrawFailure(device))
      return E_FAIL;

   /* 缺省关闭的绘制计时：帧缓冲绑定（批次的边界）、其余绘制准备与
    * draw_vbo（panfrost 建批、发描述符、提交都在里面）各用多少微秒。 */
   const bool timing = d3d10umd_d9timing::Enabled();
   const uint64_t timing_start =
      timing ? d3d10umd_d9timing::NowNs() : 0;
   uint64_t timing_fb = 0;

   const enum mesa_prim mode = D3D9PrimitiveToPipe(primitive_type);
   const UINT vertex_count =
      D3D9PrimitiveVertexCount(primitive_type, primitive_count);
   if (mode == MESA_PRIM_COUNT || !vertex_count)
      return E_INVALIDARG;
   if (indexed && index_size != 2 && index_size != 4)
      return E_INVALIDARG;
   if (indexed && (int64_t)min_index + index_bias < 0)
      return E_INVALIDARG;
   if (indexed && num_vertices && num_vertices - 1 > UINT_MAX - min_index)
      return E_INVALIDARG;

   D3D9Object fixed_function_vs_shader;
   if (device->vertex_shader_func || device->pixel_shader) {
      HRESULT shader_state_hr = D3D9UpdateTranslatedShaderState(device);
      if (FAILED(shader_state_hr))
         return shader_state_hr;
   }

   void *translated_ps = D3D9TranslatedPsState(device);
   void *translated_vs = D3D9TranslatedVsState(device);
   const bool translated_shader_pair = translated_vs && translated_ps;
   const bool runtime_fixed_function_pair =
      translated_shader_pair &&
      D3D9TranslatedShaderPairIsRuntimeFixedFunction(device);
   const bool generate_position_t_ps_input_vs =
      !translated_vs && D3D9CanUsePositionTPsInputFixedFunction(device);
   const bool generate_position_t_diffuse_vs =
      !generate_position_t_ps_input_vs && !translated_vs &&
      D3D9CanUsePositionTDiffuseFixedFunction(device);
   const D3D9Object *current_ps =
      translated_ps ? (const D3D9Object *)device->pixel_shader : NULL;
   const bool generate_position_t_texture0_runtime_ps_vs =
      !generate_position_t_ps_input_vs && !generate_position_t_diffuse_vs &&
      !device->vertex_shader_func && !translated_vs && translated_ps &&
      D3D9InitPositionTTexture0RuntimePsFixedFunctionVsInfo(
         device, current_ps, &fixed_function_vs_shader);
   /* DrawPrimitive2 可能带运行时处理的 SWVP 顶点。 */
   const bool generate_position_t_runtime_processed_diffuse_vs =
      runtime_transformed_vertices && D3D9NoBoundTextures(device) &&
      D3D9PositionTDiffuseDeclOnly(device);
   if (generate_position_t_runtime_processed_diffuse_vs)
      D3D9InitPositionTDiffuseFixedFunctionVsInfo(&fixed_function_vs_shader);
   const bool generate_position_t_runtime_processed_vs =
      runtime_transformed_vertices && D3D9ActiveVertexDeclHasPositionT(device) &&
      !generate_position_t_runtime_processed_diffuse_vs && translated_ps &&
      D3D9InitPositionTPsInputFixedFunctionVsInfo(device,
                                                  &fixed_function_vs_shader,
                                                  current_ps);
   /* POSITIONT 顶点不经顶点处理：运行时切到已变换顶点时不一定换下先前代转的
    * 固定功能顶点着色器（电脑上截 NVIDIA 驱动收到的调用，-states 点精灵相的
    * 绘制前没有 SetVertexShaderFunc，设备上还是上一相的 XYZ 顶点着色器，画面
    * 照样正确）。这种情况保留代转的像素着色器，顶点着色器按当前声明生成：
    * 只读纹理坐标 0 的声明照原取法，其余按像素着色器的输入清单取。 */
   const bool replace_position_t_runtime_ff_vs =
      runtime_fixed_function_pair && D3D9ActiveVertexDeclHasPositionT(device) &&
      (D3D9InitPositionTTexture0RuntimePsFixedFunctionVsInfo(
          device, current_ps, &fixed_function_vs_shader) ||
       D3D9InitPositionTPsInputFixedFunctionVsInfo(
          device, &fixed_function_vs_shader, current_ps));
   /* 运行时的 `$FF` 像素着色器配已变换顶点、前面几条形态都不合时，顶点阶段
    * 按像素着色器的输入生成（D3D9CanUsePositionTRuntimePsFixedFunction）。
    * 只在前面各条都不成立时才写 fixed_function_vs_shader，不覆盖它们的结果。 */
   const bool generate_position_t_runtime_ff_ps_vs =
      !translated_vs && !generate_position_t_ps_input_vs &&
      !generate_position_t_diffuse_vs &&
      !generate_position_t_texture0_runtime_ps_vs &&
      !generate_position_t_runtime_processed_diffuse_vs &&
      !generate_position_t_runtime_processed_vs &&
      !replace_position_t_runtime_ff_vs &&
      D3D9CanUsePositionTRuntimePsFixedFunction(device) &&
      D3D9InitPositionTPsInputFixedFunctionVsInfo(
         device, &fixed_function_vs_shader, current_ps);

   if (((!translated_vs || replace_position_t_runtime_ff_vs) &&
        !generate_position_t_ps_input_vs &&
        !generate_position_t_diffuse_vs &&
        !generate_position_t_texture0_runtime_ps_vs &&
        !generate_position_t_runtime_processed_diffuse_vs &&
        !generate_position_t_runtime_processed_vs &&
        !replace_position_t_runtime_ff_vs &&
        !generate_position_t_runtime_ff_ps_vs) || !translated_ps)
      return D3D9SkipDrawWithoutShaderPair(device, primitive_type,
                                           vertex_count, indexed);

   if (generate_position_t_ps_input_vs) {
      const D3D9Object *ps = (const D3D9Object *)device->pixel_shader;
      if (!D3D9InitPositionTPsInputFixedFunctionVsInfo(
             device, &fixed_function_vs_shader, ps))
         return E_FAIL;
   } else if (generate_position_t_diffuse_vs ||
              generate_position_t_runtime_processed_diffuse_vs) {
      D3D9InitPositionTDiffuseFixedFunctionVsInfo(&fixed_function_vs_shader);
   }

   const D3D9Object *translated_ps_shader =
      translated_ps ? (const D3D9Object *)device->pixel_shader : NULL;
   const D3D9Object *translated_vs_shader =
      (generate_position_t_ps_input_vs || generate_position_t_diffuse_vs ||
       generate_position_t_texture0_runtime_ps_vs ||
       generate_position_t_runtime_processed_diffuse_vs ||
       generate_position_t_runtime_processed_vs ||
       replace_position_t_runtime_ff_vs ||
       generate_position_t_runtime_ff_ps_vs) ?
      &fixed_function_vs_shader :
      (translated_vs ? (const D3D9Object *)device->vertex_shader_func : NULL);

   const bool translated_vs_needs_constants =
      translated_vs_shader && translated_vs_shader->translated_vs_const_used_size;
   const bool translated_vs_point_size =
      translated_vs && !generate_position_t_runtime_processed_diffuse_vs &&
      !generate_position_t_runtime_processed_vs &&
      !replace_position_t_runtime_ff_vs &&
      D3D9TranslatedVsOutputsPointSize(device);

   struct pipe_vertex_element elements[PIPE_MAX_ATTRIBS];
   uint32_t stream_mask = 0;
   bool uses_default_input = false;
   const UINT element_count =
      D3D9FillTranslatedVsVertexElements(device, translated_vs_shader, elements,
                                         ARRAYSIZE(elements), &stream_mask,
                                         &uses_default_input);
   if (!element_count || (!stream_mask && !uses_default_input))
      return E_FAIL;

   struct pipe_context *pipe = device->pipe;
   struct pipe_vertex_buffer vbuffers[PIPE_MAX_ATTRIBS];
   memset(vbuffers, 0, sizeof(vbuffers));
   UINT vbuffer_count = 0;
   for (UINT stream = 0; stream < ARRAYSIZE(device->streams); ++stream) {
      if (!(stream_mask & (1u << stream)))
         continue;
      if (!D3D9FillStreamVertexBuffer(device, stream, first_vertex_offset,
                                      &vbuffers[stream]))
         return E_INVALIDARG;
      vbuffer_count = stream + 1;
   }
   static const float default_input[4] = {};
   if (uses_default_input) {
      vbuffers[D3D9_DEFAULT_VERTEX_INPUT_BUFFER].is_user_buffer = true;
      vbuffers[D3D9_DEFAULT_VERTEX_INPUT_BUFFER].buffer.user = default_input;
      vbuffer_count = MAX2(vbuffer_count, D3D9_DEFAULT_VERTEX_INPUT_BUFFER + 1);
   }

   D3D9Resource *index_resource = NULL;
   const void *cpu_indices = NULL;
   if (indexed && !user_indices) {
      index_resource = D3D9CastResource(device->index_buffer);
      if (!index_resource || !index_resource->pipe_resource)
         return E_INVALIDARG;
      D3D9SubResource *index_sub =
         D3D9GetLiveCpuBufferSubResource(index_resource);
      if (index_sub) {
         const uint64_t index_offset = (uint64_t)start_index * index_size;
         if (index_offset > index_sub->size)
            return E_INVALIDARG;
         cpu_indices = index_sub->data + index_offset;
      } else if (index_resource->surf_count &&
                 index_resource->surfaces[0].cpu_dirty &&
                 !D3D9UploadSubResource(device, index_resource, 0)) {
         return E_FAIL;
      }
   }

   /* 实例数取自纯判定头（stream 0 的 INDEXEDDATA 值）。非索引路径经
    * util_draw_arrays_instanced 传实例数：util_draw_arrays 内部把
    * instance_count 固定成 1（u_draw.h 的 util_draw_init_info），stream 0
    * 带实例化标志的 DrawPrimitive 会丢实例数。 */
   const UINT instance_count =
      d3d10umd_d9state::StreamFreqInstanceCount(device->streams[0].divider);
   D3D9AutoUploadResources worker_vertex_uploads;
   if (D3D9OrderedContextWorkerEnabled() &&
       !D3D9UploadWorkerUserVertexBuffers(
          device, elements, element_count, indexed, index_bias,
          min_index, num_vertices, start_vertex, vertex_count,
          instance_count, vbuffers, vbuffer_count,
          &worker_vertex_uploads))
      return E_FAIL;

   const bool point_position_gs =
      mode == MESA_PRIM_POINTS &&
      (translated_vs_point_size || D3D9PointSize(device) > 1.0f);
   if (generate_position_t_ps_input_vs || generate_position_t_diffuse_vs ||
       generate_position_t_texture0_runtime_ps_vs ||
       generate_position_t_runtime_processed_diffuse_vs ||
       generate_position_t_runtime_processed_vs ||
       replace_position_t_runtime_ff_vs ||
       generate_position_t_runtime_ff_ps_vs) {
      /* 生成的顶点着色器按状态键缓存在设备上，同一组取值
       * 不再每笔绘制新建再删除（开发板实测每帧约 23 份、每份约 7.7 ms）。 */
      const bool diffuse_vs =
         generate_position_t_diffuse_vs ||
         generate_position_t_runtime_processed_diffuse_vs;
      void *generated_vs = D3D9GetPositionTVs(
         device, &fixed_function_vs_shader, diffuse_vs);
      if (!generated_vs)
         return E_FAIL;
      translated_vs = generated_vs;
      fixed_function_vs_shader.translated_vs_cso = translated_vs;
      /* 开发板据这一行确认运行时 `$FF` 像素着色器配已变换顶点的绘制走了生成的
       * 顶点阶段（进程内只写第一次）。 */
      if (generate_position_t_runtime_ff_ps_vs) {
         static volatile LONG logged;
         if (InterlockedCompareExchange(&logged, 1, 0) == 0)
            DebugPrintf("d3d9ddi: runtime fixed-function draw on transformed "
                        "vertices: generated POSITIONT VS ps=%p decl=%p "
                        "vs_inputs=%u color0_in_decl=%u fog_from_specular=%u "
                        "primitive=%u vertices=%u indexed=%u\n",
                        device->pixel_shader, device->vertex_shader_decl,
                        (unsigned)fixed_function_vs_shader
                           .translated_vs_num_inputs,
                        D3D9ActiveVertexDeclHas(
                           device, d3d10umd_d9ffvtx::DECLUSAGE_COLOR, 0) ?
                           1u : 0u,
                        D3D9PositionTVsOutputsFog(device) ? 1u : 0u,
                        primitive_type, vertex_count, indexed ? 1u : 0u);
      }
   }
   /* 三个状态对象走设备上的缓存——先算键（键的字段集合与
    * 建构函数消费的状态一一对应），键相等复用上一次的对象，状态没变不再
    * 每次绘制重建再删除。 */
   d3d10umd_d9state::BlendKey blend_key;
   D3D9FillBlendKey(device, &blend_key);
   const bool position_t_depth_clamp =
      D3D9ActiveVertexDeclHasPositionT(device);
   d3d10umd_d9state::RasterizerKey rasterizer_key;
   D3D9FillRasterizerKey(device, position_t_depth_clamp, point_position_gs,
                         &rasterizer_key);
   d3d10umd_d9state::DepthStencilKey dsa_key;
   D3D9FillDepthStencilKey(device, &dsa_key);
   if (!D3D9EnsureBlendState(device, &blend_key) ||
       !D3D9EnsureRasterizerState(device, &rasterizer_key) ||
       !D3D9EnsureDepthStencilState(device, &dsa_key))
      return E_FAIL;
   /* 双源混合只写第 0 个渲染目标（D3D9StateConvert.h 的 BlendRtLayout）。
    * 同时绑着第 1～3 个目标时它们仍然绑定、不写入，写一次原因。 */
   if (D3D9BlendKeyUsesDualSource(&blend_key) &&
       (device->render_targets[1] || device->render_targets[2] ||
        device->render_targets[3])) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "limited D3D9 dual-source blend owner=d3d9-draw "
                    "reason=dual-source-blend-writes-render-target-0-only "
                    "fallback=skip-writes-to-render-targets-1-3 device=%p "
                    "rt1=%p rt2=%p rt3=%p src=%u dest=%u src_alpha=%u "
                    "dest_alpha=%u separate_alpha=%u\n",
                    (void *)device, device->render_targets[1],
                    device->render_targets[2], device->render_targets[3],
                    blend_key.src_blend, blend_key.dest_blend,
                    blend_key.src_blend_alpha, blend_key.dest_blend_alpha,
                    blend_key.separate_alpha);
   }
   void *blend = device->blend_state;
   void *rasterizer = device->rasterizer_state;
   void *dsa = device->dsa_state;
   void *point_gs = NULL;
   if (point_position_gs) {
      const float point_size = D3D9PointSize(device);
      const float width = device->viewport.Width ? (float)device->viewport.Width :
         1.0f;
      const float height = device->viewport.Height ?
         (float)device->viewport.Height : 1.0f;

      float point_size_min = d3d10umd_d9state::RenderStateFloat(
         device->render_states[D3DRS_POINTSIZE_MIN]);
      float point_size_max = d3d10umd_d9state::RenderStateFloat(
         device->render_states[D3DRS_POINTSIZE_MAX]);
      if (point_size_min < 0.0f)
         point_size_min = 0.0f;
      if (point_size_max <= 0.0f)
         point_size_max = 8192.0f;

      point_gs = translated_vs_point_size ?
         D3D9CreatePointPositionGs(device, translated_ps_shader,
                                   1.0f / width, 1.0f / height, true,
                                   translated_vs_point_size,
                                   point_size_min, point_size_max,
                                   rasterizer_key.point_sprite_enable != 0) :
         D3D9CreatePointPositionGs(device, translated_ps_shader,
                                   point_size / width,
                                   point_size / height, false, false,
                                   point_size_min, point_size_max,
                                   rasterizer_key.point_sprite_enable != 0);
      if (point_gs)
         D3D9LogNewShaderObject("GS", point_gs, "point-gs", "none", NULL);
   }
   /* 坐标环绕：WRAP 状态有非零掩码时才查，绑的对象归设备缓存，绘制结束只
    * 解绑。大点展开的绘制是点图元，不经它。 */
   void *wrap_gs = NULL;
   if (device->wrap_states_set && !point_position_gs)
      wrap_gs = D3D9GetWrapGs(
         device, translated_ps_shader,
         D3D9DrawPrimVertices(device, primitive_type));

   unsigned constants_size = 0;
   void *constants = D3D9CreateNineVsConstants(device, &constants_size);
   /* 三个状态对象归设备缓存，失败路径不再删它们（这次绘制
    * 失败不影响缓存；无法创建时 Ensure 已保留旧对象）。 */
   if ((point_position_gs && !point_gs) ||
       (!constants && translated_vs_needs_constants)) {
      if (point_position_gs && !point_gs) {
         static volatile LONG logged;
         D3D9WarnOncef(&logged, "point GS creation failed object=ps "
                       "field=input-masks ps=%p color_mask=0x%02x "
                       "texcoord_mask=0x%04x point_size=%g sprite=%u "
                       "vs_point_size=%u\n",
                       translated_ps_shader,
                       translated_ps_shader ?
                          translated_ps_shader->translated_ps_input_color_mask : 0,
                       translated_ps_shader ?
                          translated_ps_shader->translated_ps_input_texcoord_mask : 0,
                       D3D9PointSize(device), rasterizer_key.point_sprite_enable,
                       translated_vs_point_size ? 1 : 0);
      }
      if (point_gs)
         pipe->delete_gs_state(pipe, point_gs);
      free(constants);
      return E_FAIL;
   }

   struct pipe_constant_buffer cb;
   memset(&cb, 0, sizeof(cb));
   cb.user_buffer = constants;
   cb.buffer_size = constants_size;

   void *translated_texture_samplers[ARRAYSIZE(device->textures)] = {};
   struct pipe_sampler_view *translated_texture_views[ARRAYSIZE(device->textures)] = {};
   UINT translated_ps_texture_count = 0;
   UINT translated_vs_texture_count = 0;
   void *fs_constants = NULL;
   unsigned fs_constants_size = 0;
   if (translated_ps_shader && translated_ps_shader->translated_ps_const_used_size) {
      if (!fs_constants) {
         fs_constants = D3D9CreateNinePsConstants(device,
                                                  translated_ps_shader,
                                                  &fs_constants_size);
      }
      if (!fs_constants) {
         if (point_gs)
            pipe->delete_gs_state(pipe, point_gs);
         free(constants);
         return E_FAIL;
      }
   }

   struct pipe_constant_buffer fs_cb;
   memset(&fs_cb, 0, sizeof(fs_cb));
   fs_cb.user_buffer = fs_constants;
   fs_cb.buffer_size = fs_constants_size;

   void *dynamic_vertex_elements =
      pipe->create_vertex_elements_state(pipe, element_count, elements);
   if (!dynamic_vertex_elements) {
      free(fs_constants);
      if (point_gs)
         pipe->delete_gs_state(pipe, point_gs);
      free(constants);
      return E_FAIL;
   }

   struct pipe_framebuffer_state fb;
   if (!D3D9BindFramebuffer(device, &fb)) {
      pipe->delete_vertex_elements_state(pipe, dynamic_vertex_elements);
      free(fs_constants);
      if (point_gs)
         pipe->delete_gs_state(pipe, point_gs);
      free(constants);
      return E_INVALIDARG;
   }
   if (timing)
      timing_fb = d3d10umd_d9timing::NowNs();
   D3D9BindViewport(device);
   pipe->bind_blend_state(pipe, blend);
   D3D9SetBlendColor(device);
   pipe->bind_rasterizer_state(pipe, rasterizer);
   pipe->bind_depth_stencil_alpha_state(pipe, dsa);
   if (device->render_states[D3DRS_STENCILENABLE]) {
      struct pipe_stencil_ref stencil_ref;
      stencil_ref.ref_value[0] =
         device->render_states[D3DRS_STENCILREF] & 0xff;
      stencil_ref.ref_value[1] = stencil_ref.ref_value[0];
      pipe->set_stencil_ref(pipe, stencil_ref);
   }
   if (pipe->set_sample_mask)
      pipe->set_sample_mask(pipe,
                            device->render_states[D3DRS_MULTISAMPLEMASK]);
   pipe->bind_vs_state(pipe, translated_vs);
   pipe->bind_fs_state(pipe, translated_ps);
   pipe->bind_gs_state(pipe, point_position_gs ? point_gs : wrap_gs);
   pipe->set_constant_buffer(pipe, MESA_SHADER_VERTEX, 0, &cb);
   pipe->set_constant_buffer(pipe, MESA_SHADER_FRAGMENT, 0, &fs_cb);
   if (!D3D9BindTranslatedTextures(device, translated_texture_samplers,
                                   translated_texture_views,
                                   &translated_ps_texture_count,
                                   &translated_vs_texture_count)) {
      memset(&fb, 0, sizeof(fb));
      if (point_position_gs || wrap_gs)
         pipe->bind_gs_state(pipe, NULL);
      pipe->set_framebuffer_state(pipe, &fb);
      /* 三个状态对象已绑定（bind 在建纹理绑定之前），此处
       * 解绑而不是删——对象归设备缓存。删绑着的对象会让上下文握着悬空
       * 指针。 */
      pipe->bind_depth_stencil_alpha_state(pipe, NULL);
      pipe->bind_rasterizer_state(pipe, NULL);
      pipe->bind_blend_state(pipe, NULL);
      /* 顶点/像素着色器在上面已经绑好，失败路径也必须解绑。
       * 不解绑时上下文保留这两个 CSO；下一次绘制若先重翻着色器（删掉旧 CSO
       * 再建新的），删的就是上下文还绑着的对象，panfrost 的 ctx->prog[] 会
       * 指向已释放的变体，随后的绘制按垃圾 info 发描述符。 */
      pipe->bind_vs_state(pipe, NULL);
      pipe->bind_fs_state(pipe, NULL);
      pipe->delete_vertex_elements_state(pipe, dynamic_vertex_elements);
      D3D9UnbindTranslatedTextures(device, translated_texture_samplers,
                                   translated_texture_views,
                                   translated_ps_texture_count,
                                   translated_vs_texture_count);
      pipe->set_constant_buffer(pipe, MESA_SHADER_FRAGMENT, 0, NULL);
      pipe->set_constant_buffer(pipe, MESA_SHADER_VERTEX, 0, NULL);
      free(fs_constants);
      if (point_gs)
         pipe->delete_gs_state(pipe, point_gs);
      free(constants);
      return E_FAIL;
   }
   pipe->bind_vertex_elements_state(pipe, dynamic_vertex_elements);
   pipe->set_vertex_buffers(pipe, vbuffer_count, vbuffers);

   if (point_position_gs) {
      static volatile LONG point_draws;
      const LONG n = InterlockedIncrement(&point_draws);
      if (n <= 8) {
         /* vs=positiont 是前端按声明生成的 POSITIONT 顶点着色器，vs_inputs
          * 是它的输入个数（位置加像素着色器读的各项）；vs=translated 是运行时
          * 或应用给的顶点着色器。 */
         const bool generated_vs =
            translated_vs_shader == &fixed_function_vs_shader;
         DebugPrintf("d3d9ddi: point GS draw #%ld device=%p ps=%p primitive=%u "
                     "start=%u count=%u indexed=%u point_size=%g sprite=%u "
                     "vs_point_size=%u ps_color_mask=0x%02x "
                     "ps_texcoord_mask=0x%04x vs=%s vs_inputs=%u\n",
                     n, device, translated_ps_shader, primitive_type,
                     start_vertex, vertex_count, indexed ? 1 : 0,
                     D3D9PointSize(device), rasterizer_key.point_sprite_enable,
                     translated_vs_point_size ? 1 : 0,
                     translated_ps_shader ?
                        translated_ps_shader->translated_ps_input_color_mask : 0,
                     translated_ps_shader ?
                        translated_ps_shader->translated_ps_input_texcoord_mask : 0,
                     generated_vs ? "positiont" : "translated",
                     generated_vs ?
                        (unsigned)fixed_function_vs_shader.translated_vs_num_inputs :
                        0u);
      }
   }

   const uint64_t timing_prep =
      timing ? d3d10umd_d9timing::NowNs() : 0;
   if (indexed) {
      struct pipe_draw_info info;
      memset(&info, 0, sizeof(info));
      info.mode = mode;
      info.index_size = index_size;
      info.instance_count = instance_count;
      info.index_bounds_valid = true;
      info.min_index = min_index;
      info.max_index = num_vertices ? min_index + num_vertices - 1 : min_index;
      if (user_indices) {
         info.has_user_indices = true;
         info.index.user = (const uint8_t *)user_indices + start_index * index_size;
      } else if (cpu_indices) {
         info.has_user_indices = true;
         info.index.user = cpu_indices;
      } else {
         info.index.resource = index_resource->pipe_resource;
      }

      struct pipe_draw_start_count_bias draw;
      memset(&draw, 0, sizeof(draw));
      draw.start = (user_indices || cpu_indices) ? 0 : start_index;
      draw.count = vertex_count;
      draw.index_bias = index_bias;
      pipe->draw_vbo(pipe, &info, 0, NULL, &draw, 1);
   } else {
      util_draw_arrays_instanced(pipe, mode, start_vertex, vertex_count, 0,
                                 instance_count);
   }

   if (timing) {
      const uint64_t timing_draw = d3d10umd_d9timing::NowNs();
      DebugPrintf("d3d9 timing: draw fb=%ux%u fb_us=%u prep_us=%u "
                  "draw_us=%u\n",
                  fb.width, fb.height,
                  d3d10umd_d9timing::ElapsedUs(timing_start, timing_fb),
                  d3d10umd_d9timing::ElapsedUs(timing_fb, timing_prep),
                  d3d10umd_d9timing::ElapsedUs(timing_prep, timing_draw));
   }

   pipe->set_vertex_buffers(pipe, 0, NULL);
   pipe->bind_vertex_elements_state(pipe, NULL);
   pipe->delete_vertex_elements_state(pipe, dynamic_vertex_elements);
   D3D9UnbindTranslatedTextures(device, translated_texture_samplers,
                                translated_texture_views,
                                translated_ps_texture_count,
                                translated_vs_texture_count);
   pipe->set_constant_buffer(pipe, MESA_SHADER_FRAGMENT, 0, NULL);
   pipe->set_constant_buffer(pipe, MESA_SHADER_VERTEX, 0, NULL);
   if (point_position_gs || wrap_gs)
      pipe->bind_gs_state(pipe, NULL);
   pipe->bind_vs_state(pipe, NULL);
   pipe->bind_fs_state(pipe, NULL);
   pipe->bind_depth_stencil_alpha_state(pipe, NULL);
   pipe->bind_rasterizer_state(pipe, NULL);
   pipe->bind_blend_state(pipe, NULL);
   memset(&fb, 0, sizeof(fb));
   pipe->set_framebuffer_state(pipe, &fb);
   /* 三个状态对象只解绑不删（归设备缓存），其余每绘制一份的
    * 顶点元素、采样器与常量照旧收回。 */
   free(fs_constants);
   if (point_gs)
      pipe->delete_gs_state(pipe, point_gs);
   free(constants);

   D3D9Tracef("Draw primitive=%u count=%u start=%u offset=%d vertices=%u "
              "indexed=%u index_bias=%d index_start=%u index_size=%u rhw=%u\n",
              primitive_type, primitive_count, start_vertex,
              first_vertex_offset, vertex_count, indexed ? 1 : 0,
              index_bias, start_index, index_size, 0);
   return D3D9DeviceFailureResult(device,
                                  D3D9ConsumeBackendDrawFailure(device) ?
                                     E_FAIL : S_OK,
                                  "Draw");
}

HRESULT APIENTRY
D3D9DrawPrimitive(HANDLE hDevice, const D3DDDIARG_DRAWPRIMITIVE *data,
                  const UINT *indices)
{
   (void)indices;
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("DrawPrimitive data=%p primitive=%u start=%u count=%u\n",
              data, data ? data->PrimitiveType : 0, data ? data->VStart : 0,
              data ? data->PrimitiveCount : 0);
   if (!device || !data)
      return E_INVALIDARG;
   /* 门放在入口最前面，PrimitiveCount 为 0 的早退也按
    * LOST/REMOVED 回设备已走码。 */
   D3D9_STATE_GATE(device, "DrawPrimitive");
   if (!data->PrimitiveCount)
      return S_OK;

   return D3D9DrawDiffuse(device, data->PrimitiveType,
                          data->PrimitiveCount, data->VStart, 0,
                          false, 0, 0, 0, 0, 0, NULL, false);
}

HRESULT APIENTRY
D3D9DrawIndexedPrimitive(HANDLE hDevice,
                         const D3DDDIARG_DRAWINDEXEDPRIMITIVE *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("DrawIndexedPrimitive data=%p primitive=%u base=%d min=%u "
              "vertices=%u start=%u count=%u index=%p stride=%u\n",
              data, data ? data->PrimitiveType : 0,
              data ? data->BaseVertexIndex : 0, data ? data->MinIndex : 0,
              data ? data->NumVertices : 0, data ? data->StartIndex : 0,
              data ? data->PrimitiveCount : 0,
              device ? device->index_buffer : NULL,
              device ? device->index_stride : 0);
   if (!device || !data)
      return E_INVALIDARG;
   D3D9_STATE_GATE(device, "DrawIndexedPrimitive");
   if (!data->PrimitiveCount)
      return S_OK;

   return D3D9DrawDiffuse(device, data->PrimitiveType,
                          data->PrimitiveCount, 0, 0, true,
                          data->BaseVertexIndex, data->StartIndex,
                          data->MinIndex, data->NumVertices,
                          device->index_stride, device->index_sysmem, false);
}

HRESULT APIENTRY
D3D9DrawPrimitive2(HANDLE hDevice, const D3DDDIARG_DRAWPRIMITIVE2 *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("DrawPrimitive2 data=%p primitive=%u first_offset=%u count=%u\n",
              data, data ? data->PrimitiveType : 0,
              data ? data->FirstVertexOffset : 0,
              data ? data->PrimitiveCount : 0);
   if (!device || !data)
      return E_INVALIDARG;
   D3D9_STATE_GATE(device, "DrawPrimitive2");
   if (!data->PrimitiveCount)
      return S_OK;

   return D3D9DrawDiffuse(device, data->PrimitiveType,
                          data->PrimitiveCount, 0,
                          data->FirstVertexOffset, false, 0, 0, 0, 0, 0,
                          NULL, true);
}

HRESULT APIENTRY
D3D9DrawIndexedPrimitive2(HANDLE hDevice,
                          const D3DDDIARG_DRAWINDEXEDPRIMITIVE2 *data,
                          UINT index_size,
                          const void *indices,
                          const UINT *index_remap)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("DrawIndexedPrimitive2 data=%p primitive=%u base_offset=%d "
              "min=%u vertices=%u start_offset=%u count=%u index_size=%u "
              "indices=%p\n",
              data, data ? data->PrimitiveType : 0,
              data ? data->BaseVertexOffset : 0, data ? data->MinIndex : 0,
              data ? data->NumVertices : 0, data ? data->StartIndexOffset : 0,
              data ? data->PrimitiveCount : 0, index_size, indices);
   if (!device || !data)
      return E_INVALIDARG;
   D3D9_STATE_GATE(device, "DrawIndexedPrimitive2");
   if (!data->PrimitiveCount)
      return S_OK;
   if (!indices || (index_size != 2 && index_size != 4))
      return E_INVALIDARG;
   if (data->StartIndexOffset % index_size)
      return E_INVALIDARG;
   if (index_remap) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "unsupported D3D9DrawIndexedPrimitive2 "
                    "index remap table\n");
      return E_NOTIMPL;
   }

   return D3D9DrawDiffuse(device, data->PrimitiveType,
                          data->PrimitiveCount, 0, data->BaseVertexOffset,
                          true, 0, data->StartIndexOffset / index_size,
                          data->MinIndex, data->NumVertices, index_size,
                          indices, true);
}

void
D3D9DestroyDrawState(D3D9Device *device)
{
   /* 收回缓存的状态对象。DestroyDevice 先调本函数再拆 pipe，
    * 此处删除安全；缓存键随设备整块释放，无需单独清。 */
   if (!device || !device->pipe)
      return;
   if (device->blend_state)
      device->pipe->delete_blend_state(device->pipe, device->blend_state);
   if (device->rasterizer_state)
      device->pipe->delete_rasterizer_state(device->pipe,
                                            device->rasterizer_state);
   if (device->dsa_state)
      device->pipe->delete_depth_stencil_alpha_state(device->pipe,
                                                     device->dsa_state);
   /* 收返回 POSITIONT 辅助顶点着色器的缓存。绘制结束已解绑，
    * 这里再解一次防止上一笔失败时还绑着。 */
   bool any_position_t_vs = false;
   for (unsigned i = 0; i < d3d10umd_d9state::POSITION_T_VS_KEY_SLOTS; ++i) {
      if (device->position_t_vs[i])
         any_position_t_vs = true;
   }
   if (any_position_t_vs)
      device->pipe->bind_vs_state(device->pipe, NULL);
   for (unsigned i = 0; i < d3d10umd_d9state::POSITION_T_VS_KEY_SLOTS; ++i) {
      if (device->position_t_vs[i])
         device->pipe->delete_vs_state(device->pipe, device->position_t_vs[i]);
      device->position_t_vs[i] = NULL;
      d3d10umd_d9state::PositionTVsKeyInit(&device->position_t_vs_keys[i]);
   }
   /* 收回坐标环绕几何着色器的缓存，同样先解绑。 */
   bool any_wrap_gs = false;
   for (unsigned i = 0; i < d3d10umd_d9wrap::WRAP_GS_KEY_SLOTS; ++i) {
      if (device->wrap_gs[i])
         any_wrap_gs = true;
   }
   if (any_wrap_gs)
      device->pipe->bind_gs_state(device->pipe, NULL);
   for (unsigned i = 0; i < d3d10umd_d9wrap::WRAP_GS_KEY_SLOTS; ++i) {
      if (device->wrap_gs[i])
         device->pipe->delete_gs_state(device->pipe, device->wrap_gs[i]);
      device->wrap_gs[i] = NULL;
      memset(&device->wrap_gs_keys[i], 0, sizeof(device->wrap_gs_keys[i]));
   }
}
