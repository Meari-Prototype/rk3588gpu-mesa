/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 日志标记。mesa 的日志输出形如 "wgl dx interop: warning: ..." */
// 文档：GL-ZINK-DXI
#ifdef MESA_LOG_TAG
#undef MESA_LOG_TAG
#endif
#define MESA_LOG_TAG "wgl dx interop"

/*
 * WGL_NV_DX_interop 与 WGL_NV_DX_interop2 的 WGL 入口。
 *
 * 应用经 wglGetProcAddress 取这 8 个入口。opengl32 把它们转给 DrvGetProcAddress，
 * 即 stw_getprocaddress.c 的入口表，最后落到本文件。这 8 个入口不进 DLL 的
 * 导出表。
 *
 * 本文件管五件事：
 *   - 互操作设备：按 ID3D10Device、ID3D11Device、IDirect3DDevice9Ex 的次序
 *     认出设备（D3D10 设备对 ID3D11Device 也回答成功，次序见
 *     stw_dxinterop_api_pick）；只得到 IDirect3DDevice9 时不接受，因为 WDDM 上
 *     D3D9 资源必须由 D3D9Ex 设备创建。设备的适配器 LUID 必须与 GL 屏的
 *     LUID 相同，否则 GL 用不到这个适配器上的资源。
 *   - 共享句柄表：wglDXSetResourceShareHandleNV 记下的 D3D9 资源与句柄。进程级，
 *     键是资源的规范 IUnknown 指针。
 *   - 对象表：互操作对象挂在所属设备下。对象与设备都是本前端分配的结构，句柄
 *     就是结构指针，结构头放魔数。
 *   - 资源路线：注册时从 COM 接口取描述，交 stw_dxinterop_rules.h 的纯函数判出
 *     零拷贝、副本或暂存。零拷贝取 NT 或全局句柄经 zink 导入；副本先在同一台
 *     设备上建同描述的共享副本，再按零拷贝路线导入副本；暂存在 GL 名字上建 GL
 *     自己的存储，锁定与解锁时经 D3D 暂存资源在 CPU 上搬运。三条路线都绑到应用
 *     的 GL 纹理、渲染缓冲或缓冲名，注销时解除绑定并放掉资源。名字的三种状态
 *     （不存在、glGen* 留下的占位、真对象）由 stw_dxinterop_name_state_of 判，
 *     处置照 GL 第一次绑定名字的规则。
 *   - 锁定与解锁：先按规范的"全部成功或全部不变"核一组对象的状态，再让
 *     stw_dxinterop_sync.c 排两个方向上的同步，成功之后才改对象的状态。副本
 *     路线的复制排在同步的外侧：锁定先复制再推栅栏点，解锁先等栅栏点再复制。
 *     暂存路线的 CPU 搬运在同步之前（锁定）与之后（解锁）各做一次，自己等 GL
 *     完成，不依赖同步路线选的是栅栏还是事件查询。
 *   - 拒绝日志：前缀统一为 "wgl dx interop:"，同一原因只写第一次，此后计数。
 */

/* mesa 的 main/ 头（dd.h）拒绝在 windows.h 之后被包含，因此它们的包含写在
 * windows.h 之前；其余头在 windows.h 之后。 */
#include "main/mtypes.h"
#include "main/bufferobj.h"
#include "main/context.h"
#include "main/fbobject.h"
#include "main/formats.h"
#include "main/hash.h"
#include "main/renderbuffer.h"
#include "main/teximage.h"
#include "main/texobj.h"
#include "main/textureview.h"
#include "state_tracker/st_cb_eglimage.h"
#include "state_tracker/st_cb_texture.h"
#include "state_tracker/st_context.h"
#include "state_tracker/st_format.h"
#include "state_tracker/st_manager.h"

#include "frontend/api.h"
#include "frontend/winsys_handle.h"
#include "pipe/p_screen.h"
#include "util/format/u_format.h"
#include "util/log.h"
#include "util/u_inlines.h"
#include "util/u_surface.h"

#include <windows.h>

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

#define WGL_WGLEXT_PROTOTYPES

#include <GL/gl.h>
#include <GL/wglext.h>

/* IID 取自 SDK 头：initguid.h 放在 D3D 头之前，DEFINE_GUID 展开成带初值的
 * 定义，链接不需要 dxguid.lib。手抄 GUID 有抄错的风险，抄错时 QueryInterface
 * 恒返回 E_NOINTERFACE，编译期查不出来。 */
#include <initguid.h>
#include <d3d11.h>
#include <d3d10.h>
#include <d3d9.h>
#include <dxgi.h>
#include <dxgi1_2.h>

#include "stw_ext_dxinterop.h"
#include "stw_dxinterop_rules.h"
#include "stw_context.h"
#include "stw_device.h"

/* 判定头里的标志位与 SDK 的值必须相同：判定头不包含 d3d11.h（单测只编判
 * 定），值在那边按原值写，这里当场对齐。 */
static_assert(STW_DXINTEROP_MISC_SHARED == D3D11_RESOURCE_MISC_SHARED,
              "MISC_SHARED value must match d3d11.h");
static_assert(STW_DXINTEROP_MISC_TEXTURECUBE == D3D11_RESOURCE_MISC_TEXTURECUBE,
              "MISC_TEXTURECUBE value must match d3d11.h");
static_assert(STW_DXINTEROP_MISC_SHARED_KEYEDMUTEX ==
                 D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX,
              "MISC_SHARED_KEYEDMUTEX value must match d3d11.h");
static_assert(STW_DXINTEROP_MISC_SHARED_NTHANDLE ==
                 D3D11_RESOURCE_MISC_SHARED_NTHANDLE,
              "MISC_SHARED_NTHANDLE value must match d3d11.h");
static_assert(STW_DXINTEROP_USAGE_DEFAULT == D3D11_USAGE_DEFAULT,
              "D3D11_USAGE_DEFAULT value must match d3d11.h");
static_assert(STW_DXINTEROP_D3DUSAGE_RENDERTARGET == D3DUSAGE_RENDERTARGET,
              "D3DUSAGE_RENDERTARGET value must match d3d9types.h");
static_assert(STW_DXINTEROP_D3DUSAGE_DEPTHSTENCIL == D3DUSAGE_DEPTHSTENCIL,
              "D3DUSAGE_DEPTHSTENCIL value must match d3d9types.h");
static_assert(STW_DXINTEROP_POOL_DEFAULT == D3DPOOL_DEFAULT,
              "D3DPOOL_DEFAULT value must match d3d9types.h");
static_assert(STW_DXINTEROP_BIND_SHADER_RESOURCE == D3D11_BIND_SHADER_RESOURCE,
              "BIND_SHADER_RESOURCE value must match d3d11.h");
static_assert(STW_DXINTEROP_BIND_RENDER_TARGET == D3D11_BIND_RENDER_TARGET,
              "BIND_RENDER_TARGET value must match d3d11.h");
static_assert(STW_DXINTEROP_BIND_DEPTH_STENCIL == D3D11_BIND_DEPTH_STENCIL,
              "BIND_DEPTH_STENCIL value must match d3d11.h");
static_assert(STW_DXINTEROP_MISC_SHARED == D3D10_RESOURCE_MISC_SHARED,
              "MISC_SHARED value must match d3d10.h");
static_assert(STW_DXINTEROP_USAGE_DEFAULT == D3D10_USAGE_DEFAULT,
              "D3D10_USAGE_DEFAULT value must match d3d10.h");

/* 判定头的格式值按 enum pipe_format 的原值写（它不能包含 mesa 的 util 头），
 * 这里逐个对齐；任何一个对不上时正式构建失败。 */
static_assert((unsigned)STW_DXINTEROP_FORMAT_NONE == (unsigned)PIPE_FORMAT_NONE,
              "format NONE must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R32G32B32A32_FLOAT == (unsigned)PIPE_FORMAT_R32G32B32A32_FLOAT,
              "format R32G32B32A32_FLOAT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R32G32B32A32_UINT == (unsigned)PIPE_FORMAT_R32G32B32A32_UINT,
              "format R32G32B32A32_UINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R32G32B32A32_SINT == (unsigned)PIPE_FORMAT_R32G32B32A32_SINT,
              "format R32G32B32A32_SINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R32G32B32_FLOAT == (unsigned)PIPE_FORMAT_R32G32B32_FLOAT,
              "format R32G32B32_FLOAT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R32G32B32_UINT == (unsigned)PIPE_FORMAT_R32G32B32_UINT,
              "format R32G32B32_UINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R32G32B32_SINT == (unsigned)PIPE_FORMAT_R32G32B32_SINT,
              "format R32G32B32_SINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R16G16B16A16_UNORM == (unsigned)PIPE_FORMAT_R16G16B16A16_UNORM,
              "format R16G16B16A16_UNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R16G16B16A16_UINT == (unsigned)PIPE_FORMAT_R16G16B16A16_UINT,
              "format R16G16B16A16_UINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R16G16B16A16_SNORM == (unsigned)PIPE_FORMAT_R16G16B16A16_SNORM,
              "format R16G16B16A16_SNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R16G16B16A16_SINT == (unsigned)PIPE_FORMAT_R16G16B16A16_SINT,
              "format R16G16B16A16_SINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R16G16B16A16_FLOAT == (unsigned)PIPE_FORMAT_R16G16B16A16_FLOAT,
              "format R16G16B16A16_FLOAT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R32G32_FLOAT == (unsigned)PIPE_FORMAT_R32G32_FLOAT,
              "format R32G32_FLOAT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R32G32_UINT == (unsigned)PIPE_FORMAT_R32G32_UINT,
              "format R32G32_UINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R32G32_SINT == (unsigned)PIPE_FORMAT_R32G32_SINT,
              "format R32G32_SINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R32_FLOAT == (unsigned)PIPE_FORMAT_R32_FLOAT,
              "format R32_FLOAT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R32_UINT == (unsigned)PIPE_FORMAT_R32_UINT,
              "format R32_UINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R32_SINT == (unsigned)PIPE_FORMAT_R32_SINT,
              "format R32_SINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R8G8B8A8_UNORM == (unsigned)PIPE_FORMAT_R8G8B8A8_UNORM,
              "format R8G8B8A8_UNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R8G8B8A8_UINT == (unsigned)PIPE_FORMAT_R8G8B8A8_UINT,
              "format R8G8B8A8_UINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R8G8B8A8_SNORM == (unsigned)PIPE_FORMAT_R8G8B8A8_SNORM,
              "format R8G8B8A8_SNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R8G8B8A8_SINT == (unsigned)PIPE_FORMAT_R8G8B8A8_SINT,
              "format R8G8B8A8_SINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R8G8B8A8_SRGB == (unsigned)PIPE_FORMAT_R8G8B8A8_SRGB,
              "format R8G8B8A8_SRGB must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R16G16_UNORM == (unsigned)PIPE_FORMAT_R16G16_UNORM,
              "format R16G16_UNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R16G16_UINT == (unsigned)PIPE_FORMAT_R16G16_UINT,
              "format R16G16_UINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R16G16_SNORM == (unsigned)PIPE_FORMAT_R16G16_SNORM,
              "format R16G16_SNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R16G16_SINT == (unsigned)PIPE_FORMAT_R16G16_SINT,
              "format R16G16_SINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R16G16_FLOAT == (unsigned)PIPE_FORMAT_R16G16_FLOAT,
              "format R16G16_FLOAT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R8G8_UNORM == (unsigned)PIPE_FORMAT_R8G8_UNORM,
              "format R8G8_UNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R8G8_UINT == (unsigned)PIPE_FORMAT_R8G8_UINT,
              "format R8G8_UINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R8G8_SNORM == (unsigned)PIPE_FORMAT_R8G8_SNORM,
              "format R8G8_SNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R8G8_SINT == (unsigned)PIPE_FORMAT_R8G8_SINT,
              "format R8G8_SINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R16_UNORM == (unsigned)PIPE_FORMAT_R16_UNORM,
              "format R16_UNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R16_UINT == (unsigned)PIPE_FORMAT_R16_UINT,
              "format R16_UINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R16_SNORM == (unsigned)PIPE_FORMAT_R16_SNORM,
              "format R16_SNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R16_SINT == (unsigned)PIPE_FORMAT_R16_SINT,
              "format R16_SINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R16_FLOAT == (unsigned)PIPE_FORMAT_R16_FLOAT,
              "format R16_FLOAT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R8_UNORM == (unsigned)PIPE_FORMAT_R8_UNORM,
              "format R8_UNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R8_UINT == (unsigned)PIPE_FORMAT_R8_UINT,
              "format R8_UINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R8_SNORM == (unsigned)PIPE_FORMAT_R8_SNORM,
              "format R8_SNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R8_SINT == (unsigned)PIPE_FORMAT_R8_SINT,
              "format R8_SINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_A8_UNORM == (unsigned)PIPE_FORMAT_A8_UNORM,
              "format A8_UNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_B8G8R8A8_UNORM == (unsigned)PIPE_FORMAT_B8G8R8A8_UNORM,
              "format B8G8R8A8_UNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_B8G8R8X8_UNORM == (unsigned)PIPE_FORMAT_B8G8R8X8_UNORM,
              "format B8G8R8X8_UNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_B8G8R8A8_SRGB == (unsigned)PIPE_FORMAT_B8G8R8A8_SRGB,
              "format B8G8R8A8_SRGB must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_B8G8R8X8_SRGB == (unsigned)PIPE_FORMAT_B8G8R8X8_SRGB,
              "format B8G8R8X8_SRGB must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_Z16_UNORM == (unsigned)PIPE_FORMAT_Z16_UNORM,
              "format Z16_UNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_Z32_FLOAT == (unsigned)PIPE_FORMAT_Z32_FLOAT,
              "format Z32_FLOAT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_Z24_UNORM_S8_UINT == (unsigned)PIPE_FORMAT_Z24_UNORM_S8_UINT,
              "format Z24_UNORM_S8_UINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_Z24X8_UNORM == (unsigned)PIPE_FORMAT_Z24X8_UNORM,
              "format Z24X8_UNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_Z32_FLOAT_S8X24_UINT == (unsigned)PIPE_FORMAT_Z32_FLOAT_S8X24_UINT,
              "format Z32_FLOAT_S8X24_UINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_DXT1_RGBA == (unsigned)PIPE_FORMAT_DXT1_RGBA,
              "format DXT1_RGBA must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_DXT1_SRGBA == (unsigned)PIPE_FORMAT_DXT1_SRGBA,
              "format DXT1_SRGBA must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_DXT3_RGBA == (unsigned)PIPE_FORMAT_DXT3_RGBA,
              "format DXT3_RGBA must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_DXT3_SRGBA == (unsigned)PIPE_FORMAT_DXT3_SRGBA,
              "format DXT3_SRGBA must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_DXT5_RGBA == (unsigned)PIPE_FORMAT_DXT5_RGBA,
              "format DXT5_RGBA must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_DXT5_SRGBA == (unsigned)PIPE_FORMAT_DXT5_SRGBA,
              "format DXT5_SRGBA must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R8G8_B8G8_422_UNORM == (unsigned)PIPE_FORMAT_R8G8_B8G8_422_UNORM,
              "format R8G8_B8G8 must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_G8R8_G8B8_422_UNORM == (unsigned)PIPE_FORMAT_G8R8_G8B8_422_UNORM,
              "format G8R8_G8B8 must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R9G9B9E5_FLOAT == (unsigned)PIPE_FORMAT_R9G9B9E5_FLOAT,
              "format R9G9B9E5_FLOAT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R1_UNORM == (unsigned)PIPE_FORMAT_R1_UNORM,
              "format R1_UNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R11G11B10_FLOAT == (unsigned)PIPE_FORMAT_R11G11B10_FLOAT,
              "format R11G11B10_FLOAT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R10G10B10A2_UNORM == (unsigned)PIPE_FORMAT_R10G10B10A2_UNORM,
              "format R10G10B10A2_UNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_R10G10B10A2_UINT == (unsigned)PIPE_FORMAT_R10G10B10A2_UINT,
              "format R10G10B10A2_UINT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_RGTC1_UNORM == (unsigned)PIPE_FORMAT_RGTC1_UNORM,
              "format RGTC1_UNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_RGTC1_SNORM == (unsigned)PIPE_FORMAT_RGTC1_SNORM,
              "format RGTC1_SNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_RGTC2_UNORM == (unsigned)PIPE_FORMAT_RGTC2_UNORM,
              "format RGTC2_UNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_RGTC2_SNORM == (unsigned)PIPE_FORMAT_RGTC2_SNORM,
              "format RGTC2_SNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_BPTC_RGB_UFLOAT == (unsigned)PIPE_FORMAT_BPTC_RGB_UFLOAT,
              "format BPTC_RGB_UFLOAT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_BPTC_RGB_FLOAT == (unsigned)PIPE_FORMAT_BPTC_RGB_FLOAT,
              "format BPTC_RGB_FLOAT must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_BPTC_RGBA_UNORM == (unsigned)PIPE_FORMAT_BPTC_RGBA_UNORM,
              "format BPTC_RGBA_UNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_BPTC_SRGBA == (unsigned)PIPE_FORMAT_BPTC_SRGBA,
              "format BPTC_SRGBA must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_B5G6R5_UNORM == (unsigned)PIPE_FORMAT_B5G6R5_UNORM,
              "format B5G6R5_UNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_B5G5R5A1_UNORM == (unsigned)PIPE_FORMAT_B5G5R5A1_UNORM,
              "format B5G5R5A1_UNORM must match u_format_gen.h");
static_assert((unsigned)STW_DXINTEROP_FORMAT_B4G4R4A4_UNORM == (unsigned)PIPE_FORMAT_B4G4R4A4_UNORM,
              "format B4G4R4A4_UNORM must match u_format_gen.h");

/* 共享句柄表的一项。 */
struct stw_dxinterop_share {
   IUnknown *resource;
   HANDLE handle;
   struct stw_dxinterop_share *next;
};

/* 一个已注册的对象。基础结构在 stw_ext_dxinterop.h：句柄与对象表只认它的指
 * 针，本文件在它后面追加资源路线的字段。base 是第一个成员，两个地址相同，
 * 因此在两者之间转换不改变指针值。 */
struct stw_dxinterop_reg {
   struct stw_dxinterop_object base;

   enum stw_dxinterop_route route;
   enum stw_dxinterop_handle handle_kind;
   enum stw_dxinterop_access access;
   GLenum gl_type;
   GLuint name;
   bool locked;

   /* 副本路线的副本与它的原资源接口；其余两条路线为 NULL。注销时放掉。 */
   struct stw_dxinterop_copy *copy;

   /* 暂存路线的原资源引用与两份暂存资源；其余两条路线为 NULL。注销时放掉。 */
   struct stw_dxinterop_staging *staging;

   /* 导入得到的 pipe 资源，本对象持有一个引用；注销时放掉。暂存路线里这是
    * 绑在 GL 名字上的 GL 存储。 */
   struct pipe_resource *texture;
   /* 导入用的内存对象，注销时销毁。NT 句柄由它自己关闭复制的一份。 */
   struct pipe_memory_object *memobj;
};

/* wglDXSetResourceShareHandleNV 的结果。 */
enum stw_dxinterop_share_result {
   STW_DXINTEROP_SHARE_ADDED = 0,
   STW_DXINTEROP_SHARE_DUPLICATE,
   STW_DXINTEROP_SHARE_REGISTERED,
   STW_DXINTEROP_SHARE_NOMEM,
};

static struct stw_dxinterop_device *stw_dxinterop_devices;
static struct stw_dxinterop_share *stw_dxinterop_shares;

static unsigned stw_dxinterop_failure_counts[STW_DXINTEROP_FAILURE_COUNT];
/* 判定与导入的拒绝按原因计数：同一原因只写第一次。 */
static unsigned stw_dxinterop_reason_counts[STW_DXINTEROP_REASON_COUNT];
/* 每条路线的注册成功行只写第一次，其余只计数。 */
static unsigned stw_dxinterop_register_counts[STW_DXINTEROP_ROUTE_COUNT];
/* GL 名字接不上资源的拒绝按名字的原因（stw_dxinterop_name_fault）分别计数，
 * 每种原因各写第一次。当前上下文没有状态跟踪器的拒绝另记在
 * STW_DXINTEROP_REASON_GL_NAME 上。 */
#define STW_DXINTEROP_NAME_FAULT_SLOTS (STW_DXINTEROP_NAME_FAULT_NO_MEMORY + 1)
static unsigned stw_dxinterop_name_fault_counts[STW_DXINTEROP_NAME_FAULT_SLOTS];

/* 两条同步路线（实现在 stw_dxinterop_sync.c）。只有本文件调用，同步状态的结
 * 构不对其它文件可见，因此声明写在这里而不另建头文件。锁定与解锁时各调一次：
 * 选定路线并排两个方向上的等待。失败时给出原因枚举与一段带取值的说明，由入口
 * 写进拒绝日志并取错误码。 */
bool
stw_dxinterop_sync_lock(struct stw_dxinterop_device *device,
                        struct gl_context *gl, int count,
                        enum stw_dxinterop_reason *reason, char *detail,
                        size_t size);

bool
stw_dxinterop_sync_unlock(struct stw_dxinterop_device *device,
                          struct gl_context *gl, int count,
                          enum stw_dxinterop_reason *reason, char *detail,
                          size_t size);

/* 关设备时放掉这台设备的同步状态。 */
void
stw_dxinterop_sync_forget(struct stw_dxinterop_device *device);

/* 副本路线（实现在 stw_dxinterop_copy.c）。建副本并把它的共享句柄交给调用方
 * 导入；复制分两个方向，由入口按 sync 的先后调用；关设备时放掉这台设备的立即
 * 上下文与多线程接口。 */
struct stw_dxinterop_copy;

bool
stw_dxinterop_copy_create(struct stw_dxinterop_device *device, IUnknown *resource,
                          const struct stw_dxinterop_desc *desc,
                          struct stw_dxinterop_copy **copy_out,
                          enum stw_dxinterop_handle *handle_kind,
                          HANDLE *handle_out, enum stw_dxinterop_reason *reason,
                          char *detail, size_t size);

void
stw_dxinterop_copy_destroy(struct stw_dxinterop_copy *copy);

/* 副本的 D3D 绑定标志。导入副本时按它给 pipe 资源的用途：GL 既读又写副本，
 * 副本本身带 SHADER_RESOURCE 与（格式允许时）RENDER_TARGET。 */
unsigned
stw_dxinterop_copy_bind_flags(const struct stw_dxinterop_copy *copy);

bool
stw_dxinterop_copy_to_copy(struct stw_dxinterop_device *device,
                           struct stw_dxinterop_copy *copy,
                           enum stw_dxinterop_reason *reason, char *detail,
                           size_t size);

bool
stw_dxinterop_copy_to_original(struct stw_dxinterop_device *device,
                               struct stw_dxinterop_copy *copy,
                               enum stw_dxinterop_reason *reason, char *detail,
                               size_t size);

void
stw_dxinterop_copy_forget(struct stw_dxinterop_device *device);

/* 暂存路线（实现在 stw_dxinterop_staging.c）。注册时取原资源的一份引用并记住
 * 计划；GL 存储由本文件建并绑到名字上，锁定与解锁时交本文件调用两次搬运。
 * D3D 暂存资源按需在首次用到时建，由对象持有，注销时放掉。 */
struct stw_dxinterop_staging;

bool
stw_dxinterop_staging_create(struct stw_dxinterop_device *device,
                             IUnknown *resource,
                             const struct stw_dxinterop_desc *desc,
                             const struct stw_dxinterop_staging_plan *plan,
                             struct stw_dxinterop_staging **staging_out,
                             enum stw_dxinterop_reason *reason, char *detail,
                             size_t size);

void
stw_dxinterop_staging_destroy(struct stw_dxinterop_staging *staging);

/* 锁定方向：D3D 一侧的内容复制到读暂存，读出后写进 GL 存储。 */
bool
stw_dxinterop_staging_to_gl(struct stw_dxinterop_device *device,
                            struct stw_dxinterop_staging *staging,
                            struct gl_context *gl,
                            struct pipe_resource *gl_storage,
                            enum stw_dxinterop_reason *reason, char *detail,
                            size_t size);

bool
stw_dxinterop_staging_from_gl(struct stw_dxinterop_device *device,
                              struct stw_dxinterop_staging *staging,
                              struct gl_context *gl,
                              struct pipe_resource *gl_storage,
                              enum stw_dxinterop_reason *reason, char *detail,
                              size_t size);

void
stw_dxinterop_staging_forget(struct stw_dxinterop_device *device);

/* 进程级的表与计数共用一把锁。用 INIT_ONCE 初始化，避免依赖 DLL 的加载顺序。 */
static INIT_ONCE stw_dxinterop_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION stw_dxinterop_mutex;

static BOOL CALLBACK
stw_dxinterop_init_lock(PINIT_ONCE once, PVOID param, PVOID *context)
{
   InitializeCriticalSection(&stw_dxinterop_mutex);
   return TRUE;
}

void
stw_dxinterop_lock(void)
{
   InitOnceExecuteOnce(&stw_dxinterop_once, stw_dxinterop_init_lock, NULL, NULL);
   EnterCriticalSection(&stw_dxinterop_mutex);
}

void
stw_dxinterop_unlock(void)
{
   LeaveCriticalSection(&stw_dxinterop_mutex);
}

bool
stw_dxinterop_failure_first(enum stw_dxinterop_failure failure)
{
   bool first;

   if ((unsigned)failure >= STW_DXINTEROP_FAILURE_COUNT)
      return true;

   stw_dxinterop_lock();
   first = stw_dxinterop_failure_counts[failure] == 0;
   stw_dxinterop_failure_counts[failure]++;
   stw_dxinterop_unlock();

   return first;
}

/* 本次拒绝是否要写出。第一次遇到该原因返回 true，此后返回 false 并只计数。 */
static bool
stw_dxinterop_reason_first(enum stw_dxinterop_reason reason)
{
   bool first;

   if ((unsigned)reason >= STW_DXINTEROP_REASON_COUNT)
      return true;

   stw_dxinterop_lock();
   first = stw_dxinterop_reason_counts[reason] == 0;
   stw_dxinterop_reason_counts[reason]++;
   stw_dxinterop_unlock();

   return first;
}

/* GL 名字的这种拒绝原因第一次出现时返回 true，此后返回 false 并只计数。 */
static bool
stw_dxinterop_name_fault_first(enum stw_dxinterop_name_fault fault)
{
   bool first;

   if ((unsigned)fault >= STW_DXINTEROP_NAME_FAULT_SLOTS)
      return true;

   stw_dxinterop_lock();
   first = stw_dxinterop_name_fault_counts[fault] == 0;
   stw_dxinterop_name_fault_counts[fault]++;
   stw_dxinterop_unlock();

   return first;
}

/* 这条路线上的第一次注册返回 true，此后只计数。 */
static bool
stw_dxinterop_register_first(enum stw_dxinterop_route route)
{
   bool first;

   if ((unsigned)route >= STW_DXINTEROP_ROUTE_COUNT)
      return true;

   stw_dxinterop_lock();
   first = stw_dxinterop_register_counts[route] == 0;
   stw_dxinterop_register_counts[route]++;
   stw_dxinterop_unlock();

   return first;
}

const char *
stw_dxinterop_failure_name(enum stw_dxinterop_failure failure)
{
   static const char *const names[STW_DXINTEROP_FAILURE_COUNT] = {
      [STW_DXINTEROP_FAILURE_DEVICE_NULL] = "dxDevice is NULL",
      [STW_DXINTEROP_FAILURE_DEVICE_TYPE] = "unsupported D3D device type",
      [STW_DXINTEROP_FAILURE_DEVICE_LUID] = "adapter LUID is not available",
      [STW_DXINTEROP_FAILURE_DEVICE_LUID_MISMATCH] = "adapter LUID differs from the GL screen",
      [STW_DXINTEROP_FAILURE_DEVICE_HANDLE] = "invalid interop device handle",
      [STW_DXINTEROP_FAILURE_NO_CONTEXT] = "no GL context is current",
      [STW_DXINTEROP_FAILURE_RESOURCE_NULL] = "resource is NULL",
      [STW_DXINTEROP_FAILURE_NAME] = "GL name is 0",
      [STW_DXINTEROP_FAILURE_GL_TYPE] = "GL type is not in wgl.objtypes",
      [STW_DXINTEROP_FAILURE_ACCESS] = "access is not one of the three WGL_ACCESS_* values",
      [STW_DXINTEROP_FAILURE_OBJECT_HANDLE] = "invalid interop object handle",
      [STW_DXINTEROP_FAILURE_OBJECT_DEVICE] = "object does not belong to the device",
      [STW_DXINTEROP_FAILURE_SHARE_RESOURCE_NULL] = "resource is NULL",
      [STW_DXINTEROP_FAILURE_SHARE_RESOURCE_IDENTITY] =
         "resource identity (IUnknown) is not available",
      [STW_DXINTEROP_FAILURE_SHARE_HANDLE_NULL] = "share handle is NULL",
      [STW_DXINTEROP_FAILURE_SHARE_DUPLICATE] = "share handle was already set for the resource",
      [STW_DXINTEROP_FAILURE_SHARE_REGISTERED] = "resource is already registered with the GL",
      [STW_DXINTEROP_FAILURE_ALLOC] = "out of memory",
      [STW_DXINTEROP_FAILURE_UNIMPLEMENTED_REGISTER] = "resource path is not implemented",
      [STW_DXINTEROP_FAILURE_UNIMPLEMENTED_UNREGISTER] = "resource path is not implemented",
      [STW_DXINTEROP_FAILURE_UNIMPLEMENTED_ACCESS] = "access change is not implemented",
      [STW_DXINTEROP_FAILURE_UNIMPLEMENTED_LOCK] = "lock path is not implemented",
      [STW_DXINTEROP_FAILURE_UNIMPLEMENTED_UNLOCK] = "unlock path is not implemented",
   };

   if ((unsigned)failure >= STW_DXINTEROP_FAILURE_COUNT)
      return "unknown";

   return names[failure] != NULL ? names[failure] : "unknown";
}

void
stw_dxinterop_report_suppressed(void)
{
   static bool reported;
   unsigned counts[STW_DXINTEROP_FAILURE_COUNT];
   unsigned reasons[STW_DXINTEROP_REASON_COUNT];
   unsigned routes[STW_DXINTEROP_ROUTE_COUNT];
   unsigned name_faults[STW_DXINTEROP_NAME_FAULT_SLOTS];

   stw_dxinterop_lock();
   if (reported) {
      stw_dxinterop_unlock();
      return;
   }
   reported = true;
   memcpy(counts, stw_dxinterop_failure_counts, sizeof(counts));
   memcpy(reasons, stw_dxinterop_reason_counts, sizeof(reasons));
   memcpy(routes, stw_dxinterop_register_counts, sizeof(routes));
   memcpy(name_faults, stw_dxinterop_name_fault_counts, sizeof(name_faults));
   stw_dxinterop_unlock();

   for (unsigned i = 0; i < STW_DXINTEROP_FAILURE_COUNT; i++) {
      if (counts[i] > 1) {
         mesa_logw("%s: %u more time(s) suppressed (only the first line was written)",
                   stw_dxinterop_failure_name((enum stw_dxinterop_failure)i),
                   counts[i] - 1);
      }
   }

   for (unsigned i = 0; i < STW_DXINTEROP_REASON_COUNT; i++) {
      if (reasons[i] > 1) {
         mesa_logw("%s: %u more time(s) suppressed (only the first line was written)",
                   stw_dxinterop_reason_name((enum stw_dxinterop_reason)i),
                   reasons[i] - 1);
      }
   }

   for (unsigned i = 0; i < STW_DXINTEROP_NAME_FAULT_SLOTS; i++) {
      if (name_faults[i] > 1) {
         mesa_logw("GL name (%s): %u more time(s) suppressed (only the first "
                   "line was written)",
                   stw_dxinterop_name_fault_name((enum stw_dxinterop_name_fault)i),
                   name_faults[i] - 1);
      }
   }

   for (unsigned i = 0; i < STW_DXINTEROP_ROUTE_COUNT; i++) {
      if (routes[i] > 1) {
         mesa_logi("path=%s: %u more registration(s) not logged",
                   stw_dxinterop_route_name((enum stw_dxinterop_route)i),
                   routes[i] - 1);
      }
   }
}

bool
stw_dxinterop_device_known_locked(const struct stw_dxinterop_device *dev)
{
   for (const struct stw_dxinterop_device *it = stw_dxinterop_devices; it;
        it = it->next) {
      if (it == dev)
         return true;
   }

   return false;
}

bool
stw_dxinterop_device_owns_object_locked(const struct stw_dxinterop_device *dev,
                                        const struct stw_dxinterop_object *object)
{
   for (const struct stw_dxinterop_object *it = dev->objects; it; it = it->next) {
      if (it == object)
         return true;
   }

   return false;
}

/* 句柄是否指向一台已登记的设备。 */
static bool
stw_dxinterop_device_valid(HANDLE handle)
{
   struct stw_dxinterop_device *dev = (struct stw_dxinterop_device *)handle;
   bool known;

   if (dev == NULL || dev->magic != STW_DXINTEROP_DEVICE_MAGIC)
      return false;

   stw_dxinterop_lock();
   known = stw_dxinterop_device_known_locked(dev);
   stw_dxinterop_unlock();

   return known;
}

/* 对象是否指向一个已注册的对象。 */
static bool
stw_dxinterop_object_valid(HANDLE handle)
{
   struct stw_dxinterop_object *object = (struct stw_dxinterop_object *)handle;
   bool known = false;

   if (object == NULL || object->magic != STW_DXINTEROP_OBJECT_MAGIC)
      return false;

   stw_dxinterop_lock();
   for (struct stw_dxinterop_device *dev = stw_dxinterop_devices; dev && !known;
        dev = dev->next) {
      known = stw_dxinterop_device_owns_object_locked(dev, object);
   }
   stw_dxinterop_unlock();

   return known;
}

/* 同上，调用者已持进程级的锁。 */
static bool
stw_dxinterop_object_known_locked(const struct stw_dxinterop_object *object)
{
   for (struct stw_dxinterop_device *dev = stw_dxinterop_devices; dev;
        dev = dev->next) {
      if (stw_dxinterop_device_owns_object_locked(dev, object))
         return true;
   }

   return false;
}

/* 取设备的适配器 LUID。失败时写一条原因，返回 false。
 * D3D11 与 D3D10 设备经 IDXGIDevice 取适配器；D3D9Ex 设备经
 * IDirect3D9Ex::GetAdapterLUID 取，创建设备时的适配器序号从
 * IDirect3DDevice9::GetCreationParameters 得到。 */
static bool
stw_dxinterop_device_luid(enum stw_dxinterop_api api, IUnknown *device, LUID *luid,
                          const char **what, HRESULT *hr_out)
{
   HRESULT hr;

   if (api == STW_DXINTEROP_API_D3D9EX) {
      IDirect3DDevice9 *device9 = (IDirect3DDevice9 *)device;
      D3DDEVICE_CREATION_PARAMETERS params;
      IDirect3D9 *d3d9 = NULL;
      IDirect3D9Ex *d3d9ex = NULL;

      hr = device9->lpVtbl->GetCreationParameters(device9, &params);
      if (FAILED(hr)) {
         *what = "IDirect3DDevice9::GetCreationParameters";
         *hr_out = hr;
         return false;
      }

      hr = device9->lpVtbl->GetDirect3D(device9, &d3d9);
      if (FAILED(hr) || d3d9 == NULL) {
         *what = "IDirect3DDevice9::GetDirect3D";
         *hr_out = hr;
         return false;
      }

      hr = d3d9->lpVtbl->QueryInterface(d3d9, &IID_IDirect3D9Ex,
                                        (void **)&d3d9ex);
      d3d9->lpVtbl->Release(d3d9);
      if (FAILED(hr) || d3d9ex == NULL) {
         *what = "IDirect3D9::QueryInterface(IDirect3D9Ex)";
         *hr_out = hr;
         return false;
      }

      hr = d3d9ex->lpVtbl->GetAdapterLUID(d3d9ex, params.AdapterOrdinal, luid);
      d3d9ex->lpVtbl->Release(d3d9ex);
      if (FAILED(hr)) {
         *what = "IDirect3D9Ex::GetAdapterLUID";
         *hr_out = hr;
         return false;
      }

      return true;
   }

   IDXGIDevice *dxgi_device = NULL;
   IDXGIAdapter *adapter = NULL;
   DXGI_ADAPTER_DESC desc;

   hr = device->lpVtbl->QueryInterface(device, &IID_IDXGIDevice,
                                       (void **)&dxgi_device);
   if (FAILED(hr) || dxgi_device == NULL) {
      *what = "QueryInterface(IDXGIDevice)";
      *hr_out = hr;
      return false;
   }

   hr = dxgi_device->lpVtbl->GetAdapter(dxgi_device, &adapter);
   dxgi_device->lpVtbl->Release(dxgi_device);
   if (FAILED(hr) || adapter == NULL) {
      *what = "IDXGIDevice::GetAdapter";
      *hr_out = hr;
      return false;
   }

   hr = adapter->lpVtbl->GetDesc(adapter, &desc);
   adapter->lpVtbl->Release(adapter);
   if (FAILED(hr)) {
      *what = "IDXGIAdapter::GetDesc";
      *hr_out = hr;
      return false;
   }

   *luid = desc.AdapterLuid;
   return true;
}

/* GL 屏的 LUID。屏没有设备 LUID 时返回 false。 */
static bool
stw_dxinterop_gl_luid(LUID *luid)
{
   if (stw_dev == NULL || stw_dev->screen == NULL)
      return false;

   if (stw_dev->screen->get_device_luid == NULL)
      return false;

   memset(luid, 0, sizeof(*luid));
   stw_dev->screen->get_device_luid(stw_dev->screen, (char *)luid);
   return true;
}

/* 对象句柄是 stw_dxinterop_object 的指针，本文件的扩展结构以它为首成员。 */
static struct stw_dxinterop_reg *
stw_dxinterop_reg_of(struct stw_dxinterop_object *object)
{
   return (struct stw_dxinterop_reg *)object;
}

/* 当前的 GL 上下文。注册与注销都要它才能动 GL 名字。 */
static struct gl_context *
stw_dxinterop_gl_context(void)
{
   struct stw_context *ctx = stw_current_context();

   if (ctx == NULL || ctx->st == NULL)
      return NULL;

   return ((struct st_context *)ctx->st)->ctx;
}

/* 取 D3D11 资源的描述。按二维、一维、三维、缓冲的次序 QueryInterface：一台
 * 设备只能建它那一版的资源，命中哪一个就是资源维度。 */
static bool
stw_dxinterop_query_desc_d3d11(IUnknown *resource,
                               struct stw_dxinterop_desc *desc, const char **what,
                               HRESULT *hr_out)
{
   ID3D11Texture2D *texture2d = NULL;
   ID3D11Texture1D *texture1d = NULL;
   ID3D11Texture3D *texture3d = NULL;
   ID3D11Buffer *buffer = NULL;
   HRESULT hr;

   hr = resource->lpVtbl->QueryInterface(resource, &IID_ID3D11Texture2D,
                                         (void **)&texture2d);
   if (SUCCEEDED(hr) && texture2d != NULL) {
      D3D11_TEXTURE2D_DESC d;

      texture2d->lpVtbl->GetDesc(texture2d, &d);
      texture2d->lpVtbl->Release(texture2d);

      desc->kind = STW_DXINTEROP_DX_D3D11_TEXTURE2D;
      desc->format = (unsigned)d.Format;
      desc->width = d.Width;
      desc->height = d.Height;
      desc->depth = 1;
      desc->array_size = d.ArraySize;
      desc->mip_levels = d.MipLevels;
      desc->sample_count = d.SampleDesc.Count;
      desc->bind_flags = (unsigned)d.BindFlags;
      desc->misc_flags = (unsigned)d.MiscFlags;
      desc->usage = (unsigned)d.Usage;
      return true;
   }

   hr = resource->lpVtbl->QueryInterface(resource, &IID_ID3D11Texture1D,
                                         (void **)&texture1d);
   if (SUCCEEDED(hr) && texture1d != NULL) {
      D3D11_TEXTURE1D_DESC d;

      texture1d->lpVtbl->GetDesc(texture1d, &d);
      texture1d->lpVtbl->Release(texture1d);

      desc->kind = STW_DXINTEROP_DX_D3D11_TEXTURE1D;
      desc->format = (unsigned)d.Format;
      desc->width = d.Width;
      desc->height = 1;
      desc->depth = 1;
      desc->array_size = d.ArraySize;
      desc->mip_levels = d.MipLevels;
      desc->sample_count = 1;
      desc->bind_flags = (unsigned)d.BindFlags;
      desc->misc_flags = (unsigned)d.MiscFlags;
      desc->usage = (unsigned)d.Usage;
      return true;
   }

   hr = resource->lpVtbl->QueryInterface(resource, &IID_ID3D11Texture3D,
                                         (void **)&texture3d);
   if (SUCCEEDED(hr) && texture3d != NULL) {
      D3D11_TEXTURE3D_DESC d;

      texture3d->lpVtbl->GetDesc(texture3d, &d);
      texture3d->lpVtbl->Release(texture3d);

      desc->kind = STW_DXINTEROP_DX_D3D11_TEXTURE3D;
      desc->format = (unsigned)d.Format;
      desc->width = d.Width;
      desc->height = d.Height;
      desc->depth = d.Depth;
      desc->array_size = 1;
      desc->mip_levels = d.MipLevels;
      desc->sample_count = 1;
      desc->bind_flags = (unsigned)d.BindFlags;
      desc->misc_flags = (unsigned)d.MiscFlags;
      desc->usage = (unsigned)d.Usage;
      return true;
   }

   hr = resource->lpVtbl->QueryInterface(resource, &IID_ID3D11Buffer,
                                         (void **)&buffer);
   if (SUCCEEDED(hr) && buffer != NULL) {
      D3D11_BUFFER_DESC d;

      buffer->lpVtbl->GetDesc(buffer, &d);
      buffer->lpVtbl->Release(buffer);

      desc->kind = STW_DXINTEROP_DX_D3D11_BUFFER;
      desc->format = DXGI_FORMAT_UNKNOWN;
      desc->width = d.ByteWidth;
      desc->height = 1;
      desc->depth = 1;
      desc->array_size = 1;
      desc->mip_levels = 1;
      desc->sample_count = 1;
      desc->bind_flags = (unsigned)d.BindFlags;
      desc->misc_flags = (unsigned)d.MiscFlags;
      desc->usage = (unsigned)d.Usage;
      return true;
   }

   *what = "QueryInterface(ID3D11Texture2D/1D/3D/Buffer)";
   *hr_out = hr;
   return false;
}

/* 取 D3D10 资源的描述。D3D10_TEXTURE2D_DESC 的字段与 D3D11 同名，没有
 * SHARED_NTHANDLE。 */
static bool
stw_dxinterop_query_desc_d3d10(IUnknown *resource,
                               struct stw_dxinterop_desc *desc, const char **what,
                               HRESULT *hr_out)
{
   ID3D10Texture2D *texture2d = NULL;
   ID3D10Texture1D *texture1d = NULL;
   ID3D10Texture3D *texture3d = NULL;
   ID3D10Buffer *buffer = NULL;
   HRESULT hr;

   hr = resource->lpVtbl->QueryInterface(resource, &IID_ID3D10Texture2D,
                                         (void **)&texture2d);
   if (SUCCEEDED(hr) && texture2d != NULL) {
      D3D10_TEXTURE2D_DESC d;

      texture2d->lpVtbl->GetDesc(texture2d, &d);
      texture2d->lpVtbl->Release(texture2d);

      desc->kind = STW_DXINTEROP_DX_D3D10_TEXTURE2D;
      desc->format = (unsigned)d.Format;
      desc->width = d.Width;
      desc->height = d.Height;
      desc->depth = 1;
      desc->array_size = d.ArraySize;
      desc->mip_levels = d.MipLevels;
      desc->sample_count = d.SampleDesc.Count;
      desc->bind_flags = (unsigned)d.BindFlags;
      desc->misc_flags = (unsigned)d.MiscFlags;
      desc->usage = (unsigned)d.Usage;
      return true;
   }

   hr = resource->lpVtbl->QueryInterface(resource, &IID_ID3D10Texture1D,
                                         (void **)&texture1d);
   if (SUCCEEDED(hr) && texture1d != NULL) {
      D3D10_TEXTURE1D_DESC d;

      texture1d->lpVtbl->GetDesc(texture1d, &d);
      texture1d->lpVtbl->Release(texture1d);

      desc->kind = STW_DXINTEROP_DX_D3D10_TEXTURE1D;
      desc->format = (unsigned)d.Format;
      desc->width = d.Width;
      desc->height = 1;
      desc->depth = 1;
      desc->array_size = d.ArraySize;
      desc->mip_levels = d.MipLevels;
      desc->sample_count = 1;
      desc->bind_flags = (unsigned)d.BindFlags;
      desc->misc_flags = (unsigned)d.MiscFlags;
      desc->usage = (unsigned)d.Usage;
      return true;
   }

   hr = resource->lpVtbl->QueryInterface(resource, &IID_ID3D10Texture3D,
                                         (void **)&texture3d);
   if (SUCCEEDED(hr) && texture3d != NULL) {
      D3D10_TEXTURE3D_DESC d;

      texture3d->lpVtbl->GetDesc(texture3d, &d);
      texture3d->lpVtbl->Release(texture3d);

      desc->kind = STW_DXINTEROP_DX_D3D10_TEXTURE3D;
      desc->format = (unsigned)d.Format;
      desc->width = d.Width;
      desc->height = d.Height;
      desc->depth = d.Depth;
      desc->array_size = 1;
      desc->mip_levels = d.MipLevels;
      desc->sample_count = 1;
      desc->bind_flags = (unsigned)d.BindFlags;
      desc->misc_flags = (unsigned)d.MiscFlags;
      desc->usage = (unsigned)d.Usage;
      return true;
   }

   hr = resource->lpVtbl->QueryInterface(resource, &IID_ID3D10Buffer,
                                         (void **)&buffer);
   if (SUCCEEDED(hr) && buffer != NULL) {
      D3D10_BUFFER_DESC d;

      buffer->lpVtbl->GetDesc(buffer, &d);
      buffer->lpVtbl->Release(buffer);

      desc->kind = STW_DXINTEROP_DX_D3D10_BUFFER;
      desc->format = DXGI_FORMAT_UNKNOWN;
      desc->width = d.ByteWidth;
      desc->height = 1;
      desc->depth = 1;
      desc->array_size = 1;
      desc->mip_levels = 1;
      desc->sample_count = 1;
      desc->bind_flags = (unsigned)d.BindFlags;
      desc->misc_flags = (unsigned)d.MiscFlags;
      desc->usage = (unsigned)d.Usage;
      return true;
   }

   *what = "QueryInterface(ID3D10Texture2D/1D/3D/Buffer)";
   *hr_out = hr;
   return false;
}

/* 取 D3D9 资源的描述。表面、纹理、立方体纹理、体积纹理、顶点缓冲、索引缓冲
 * 依次试；一个 D3D9 资源只支持它自己那个接口。D3D9 的纹理按第 0 级取宽高与
 * 格式，级数另取。 */
static bool
stw_dxinterop_query_desc_d3d9(IUnknown *resource,
                              struct stw_dxinterop_desc *desc, const char **what,
                              HRESULT *hr_out)
{
   IDirect3DSurface9 *surface = NULL;
   IDirect3DTexture9 *texture = NULL;
   IDirect3DCubeTexture9 *cube = NULL;
   IDirect3DVolumeTexture9 *volume = NULL;
   IDirect3DVertexBuffer9 *vertex_buffer = NULL;
   IDirect3DIndexBuffer9 *index_buffer = NULL;
   HRESULT hr;

   hr = resource->lpVtbl->QueryInterface(resource, &IID_IDirect3DSurface9,
                                         (void **)&surface);
   if (SUCCEEDED(hr) && surface != NULL) {
      D3DSURFACE_DESC d;

      hr = surface->lpVtbl->GetDesc(surface, &d);
      surface->lpVtbl->Release(surface);
      if (FAILED(hr)) {
         *what = "IDirect3DSurface9::GetDesc";
         *hr_out = hr;
         return false;
      }

      desc->kind = STW_DXINTEROP_DX_D3D9_SURFACE;
      desc->format = (unsigned)d.Format;
      desc->width = d.Width;
      desc->height = d.Height;
      desc->depth = 1;
      desc->array_size = 1;
      desc->mip_levels = 1;
      desc->sample_count = 1;
      desc->usage = (unsigned)d.Usage;
      desc->pool = (unsigned)d.Pool;
      desc->lockable = stw_dxinterop_d3d9_lockable(d.Pool, d.Usage);
      return true;
   }

   hr = resource->lpVtbl->QueryInterface(resource, &IID_IDirect3DTexture9,
                                         (void **)&texture);
   if (SUCCEEDED(hr) && texture != NULL) {
      D3DSURFACE_DESC d;

      hr = texture->lpVtbl->GetLevelDesc(texture, 0, &d);
      if (FAILED(hr)) {
         texture->lpVtbl->Release(texture);
         *what = "IDirect3DTexture9::GetLevelDesc";
         *hr_out = hr;
         return false;
      }

      desc->kind = STW_DXINTEROP_DX_D3D9_TEXTURE;
      desc->format = (unsigned)d.Format;
      desc->width = d.Width;
      desc->height = d.Height;
      desc->depth = 1;
      desc->array_size = 1;
      desc->mip_levels = texture->lpVtbl->GetLevelCount(texture);
      desc->sample_count = 1;
      desc->usage = (unsigned)d.Usage;
      desc->pool = (unsigned)d.Pool;
      desc->lockable = stw_dxinterop_d3d9_lockable(d.Pool, d.Usage);
      texture->lpVtbl->Release(texture);
      return true;
   }

   hr = resource->lpVtbl->QueryInterface(resource, &IID_IDirect3DCubeTexture9,
                                         (void **)&cube);
   if (SUCCEEDED(hr) && cube != NULL) {
      D3DSURFACE_DESC d;

      hr = cube->lpVtbl->GetLevelDesc(cube, 0, &d);
      if (FAILED(hr)) {
         cube->lpVtbl->Release(cube);
         *what = "IDirect3DCubeTexture9::GetLevelDesc";
         *hr_out = hr;
         return false;
      }

      desc->kind = STW_DXINTEROP_DX_D3D9_CUBE_TEXTURE;
      desc->format = (unsigned)d.Format;
      desc->width = d.Width;
      desc->height = d.Height;
      desc->depth = 1;
      desc->array_size = 6;
      desc->mip_levels = cube->lpVtbl->GetLevelCount(cube);
      desc->sample_count = 1;
      desc->usage = (unsigned)d.Usage;
      desc->pool = (unsigned)d.Pool;
      desc->lockable = stw_dxinterop_d3d9_lockable(d.Pool, d.Usage);
      desc->misc_flags |= STW_DXINTEROP_MISC_TEXTURECUBE;
      cube->lpVtbl->Release(cube);
      return true;
   }

   hr = resource->lpVtbl->QueryInterface(resource, &IID_IDirect3DVolumeTexture9,
                                         (void **)&volume);
   if (SUCCEEDED(hr) && volume != NULL) {
      D3DVOLUME_DESC d;

      hr = volume->lpVtbl->GetLevelDesc(volume, 0, &d);
      if (FAILED(hr)) {
         volume->lpVtbl->Release(volume);
         *what = "IDirect3DVolumeTexture9::GetLevelDesc";
         *hr_out = hr;
         return false;
      }

      desc->kind = STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE;
      desc->format = (unsigned)d.Format;
      desc->width = d.Width;
      desc->height = d.Height;
      desc->depth = d.Depth;
      desc->array_size = 1;
      desc->mip_levels = volume->lpVtbl->GetLevelCount(volume);
      desc->sample_count = 1;
      desc->usage = (unsigned)d.Usage;
      desc->pool = (unsigned)d.Pool;
      desc->lockable = stw_dxinterop_d3d9_lockable(d.Pool, d.Usage);
      volume->lpVtbl->Release(volume);
      return true;
   }

   hr = resource->lpVtbl->QueryInterface(resource, &IID_IDirect3DVertexBuffer9,
                                         (void **)&vertex_buffer);
   if (SUCCEEDED(hr) && vertex_buffer != NULL) {
      D3DVERTEXBUFFER_DESC d;

      hr = vertex_buffer->lpVtbl->GetDesc(vertex_buffer, &d);
      vertex_buffer->lpVtbl->Release(vertex_buffer);
      if (FAILED(hr)) {
         *what = "IDirect3DVertexBuffer9::GetDesc";
         *hr_out = hr;
         return false;
      }

      desc->kind = STW_DXINTEROP_DX_D3D9_VERTEX_BUFFER;
      desc->format = (unsigned)d.Format;
      desc->width = d.Size;
      desc->height = 1;
      desc->depth = 1;
      desc->array_size = 1;
      desc->mip_levels = 1;
      desc->sample_count = 1;
      desc->usage = (unsigned)d.Usage;
      desc->pool = (unsigned)d.Pool;
      desc->lockable = stw_dxinterop_d3d9_lockable(d.Pool, d.Usage);
      return true;
   }

   hr = resource->lpVtbl->QueryInterface(resource, &IID_IDirect3DIndexBuffer9,
                                         (void **)&index_buffer);
   if (SUCCEEDED(hr) && index_buffer != NULL) {
      D3DINDEXBUFFER_DESC d;

      hr = index_buffer->lpVtbl->GetDesc(index_buffer, &d);
      index_buffer->lpVtbl->Release(index_buffer);
      if (FAILED(hr)) {
         *what = "IDirect3DIndexBuffer9::GetDesc";
         *hr_out = hr;
         return false;
      }

      desc->kind = STW_DXINTEROP_DX_D3D9_INDEX_BUFFER;
      desc->format = (unsigned)d.Format;
      desc->width = d.Size;
      desc->height = 1;
      desc->depth = 1;
      desc->array_size = 1;
      desc->mip_levels = 1;
      desc->sample_count = 1;
      desc->usage = (unsigned)d.Usage;
      desc->pool = (unsigned)d.Pool;
      desc->lockable = stw_dxinterop_d3d9_lockable(d.Pool, d.Usage);
      return true;
   }

   *what = "QueryInterface(IDirect3DSurface9/Texture9/CubeTexture9/"
           "VolumeTexture9/VertexBuffer9/IndexBuffer9)";
   *hr_out = hr;
   return false;
}

static bool
stw_dxinterop_query_desc(enum stw_dxinterop_api api, IUnknown *resource,
                         struct stw_dxinterop_desc *desc, const char **what,
                         HRESULT *hr_out)
{
   desc->api = api;
   desc->pool = STW_DXINTEROP_POOL_DEFAULT;

   switch (api) {
   case STW_DXINTEROP_API_D3D11:
      return stw_dxinterop_query_desc_d3d11(resource, desc, what, hr_out);
   case STW_DXINTEROP_API_D3D10:
      return stw_dxinterop_query_desc_d3d10(resource, desc, what, hr_out);
   case STW_DXINTEROP_API_D3D9EX:
      return stw_dxinterop_query_desc_d3d9(resource, desc, what, hr_out);
   case STW_DXINTEROP_API_NONE:
      break;
   }

   *what = "the device has no D3D API";
   *hr_out = E_FAIL;
   return false;
}

/* 资源经 wglDXSetResourceShareHandleNV 交来的句柄。表以规范的 IUnknown 指针为
 * 键，这里取同一指针查。 */
static bool
stw_dxinterop_share_lookup(IUnknown *resource, HANDLE *handle)
{
   IUnknown *canonical = NULL;
   bool found = false;
   HRESULT hr;

   hr = resource->lpVtbl->QueryInterface(resource, &IID_IUnknown,
                                         (void **)&canonical);
   if (FAILED(hr) || canonical == NULL)
      return false;

   stw_dxinterop_lock();
   for (struct stw_dxinterop_share *it = stw_dxinterop_shares; it; it = it->next) {
      if (it->resource == canonical) {
         *handle = it->handle;
         found = true;
         break;
      }
   }
   stw_dxinterop_unlock();

   canonical->lpVtbl->Release(canonical);
   return found;
}

/* 取导入要用的句柄。NT 句柄由前端取，调用方导入之后自己关闭；全局句柄不持引
 * 用、不能关闭。D3D9 的全局句柄由应用在建资源时取得并经
 * wglDXSetResourceShareHandleNV 交来，这里直接用。 */
static HANDLE
stw_dxinterop_take_handle(enum stw_dxinterop_handle kind, IUnknown *resource,
                          HANDLE share_handle, const char **what,
                          HRESULT *hr_out)
{
   if (kind == STW_DXINTEROP_HANDLE_NONE)
      return NULL;

   if (kind == STW_DXINTEROP_HANDLE_KMT && share_handle != NULL)
      return share_handle;

   if (kind == STW_DXINTEROP_HANDLE_KMT) {
      IDXGIResource *dxgi_resource = NULL;
      HANDLE handle = NULL;
      HRESULT hr;

      hr = resource->lpVtbl->QueryInterface(resource, &IID_IDXGIResource,
                                            (void **)&dxgi_resource);
      if (FAILED(hr) || dxgi_resource == NULL) {
         *what = "QueryInterface(IDXGIResource)";
         *hr_out = hr;
         return NULL;
      }

      hr = dxgi_resource->lpVtbl->GetSharedHandle(dxgi_resource, &handle);
      dxgi_resource->lpVtbl->Release(dxgi_resource);
      if (FAILED(hr) || handle == NULL) {
         *what = "IDXGIResource::GetSharedHandle";
         *hr_out = FAILED(hr) ? hr : E_FAIL;
         return NULL;
      }

      return handle;
   }

   IDXGIResource1 *dxgi_resource1 = NULL;
   HANDLE handle = NULL;
   HRESULT hr;

   hr = resource->lpVtbl->QueryInterface(resource, &IID_IDXGIResource1,
                                         (void **)&dxgi_resource1);
   if (FAILED(hr) || dxgi_resource1 == NULL) {
      *what = "QueryInterface(IDXGIResource1)";
      *hr_out = hr;
      return NULL;
   }

   hr = dxgi_resource1->lpVtbl->CreateSharedHandle(
      dxgi_resource1, NULL,
      DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, NULL, &handle);
   dxgi_resource1->lpVtbl->Release(dxgi_resource1);
   if (FAILED(hr) || handle == NULL) {
      *what = "IDXGIResource1::CreateSharedHandle";
      *hr_out = FAILED(hr) ? hr : E_FAIL;
      return NULL;
   }

   return handle;
}

/* GL 目标对应的 pipe 纹理类型。与 st_bind_egl_image 用同一个换算，绑定时两边
 * 才判等。渲染缓冲没有 GL 纹理目标，按二维纹理导入。 */
static enum pipe_texture_target
stw_dxinterop_pipe_target(GLenum gl_type)
{
   if (gl_type == GL_RENDERBUFFER)
      return PIPE_TEXTURE_2D;

   return gl_target_to_pipe(gl_type);
}

/* 导入用的 pipe_resource 的绑定。先由 stw_dxinterop_gl_bind_flags 按 GL 目标
 * 补用途（纹理总补采样，渲染缓冲补渲染目标），再换成 pipe 的绑定位。副本路线
 * 传副本的绑定标志，其余传 stw_dxinterop_import_bind_flags 从原资源描述换算
 * 的。 */
static unsigned
stw_dxinterop_pipe_bind(unsigned dx_bind_flags, GLenum gl_type)
{
   unsigned flags = stw_dxinterop_gl_bind_flags(dx_bind_flags, gl_type);
   unsigned bind = 0;

   if (flags & STW_DXINTEROP_BIND_SHADER_RESOURCE)
      bind |= PIPE_BIND_SAMPLER_VIEW;
   if (flags & STW_DXINTEROP_BIND_RENDER_TARGET)
      bind |= PIPE_BIND_RENDER_TARGET;
   if (flags & STW_DXINTEROP_BIND_DEPTH_STENCIL)
      bind |= PIPE_BIND_DEPTH_STENCIL;

   return bind;
}

/* 经 zink 把句柄导入成 pipe 资源。内存对象留在对象里，注销时销毁。 */
static struct pipe_resource *
stw_dxinterop_import(struct stw_dxinterop_reg *reg,
                     const struct stw_dxinterop_desc *desc,
                     const struct stw_dxinterop_route_plan *plan,
                     HANDLE handle)
{
   struct pipe_screen *screen = stw_dev->screen;
   struct pipe_resource templ;
   struct winsys_handle whandle;
   struct pipe_memory_object *memobj;
   struct pipe_resource *ptex;

   if (screen == NULL || screen->memobj_create_from_handle == NULL ||
       screen->resource_from_memobj == NULL)
      return NULL;

   memset(&templ, 0, sizeof(templ));
   templ.target = stw_dxinterop_pipe_target(reg->gl_type);
   templ.format = (enum pipe_format)plan->format;
   /* 副本路线导入的是副本，用途按副本的绑定标志给。 */
   templ.bind = stw_dxinterop_pipe_bind(reg->copy != NULL
                                           ? stw_dxinterop_copy_bind_flags(reg->copy)
                                           : stw_dxinterop_import_bind_flags(desc),
                                        reg->gl_type);
   templ.usage = PIPE_USAGE_DEFAULT;
   templ.width0 = desc->width;
   templ.height0 = desc->height;
   templ.depth0 = desc->kind == STW_DXINTEROP_DX_D3D11_TEXTURE3D ||
                         desc->kind == STW_DXINTEROP_DX_D3D10_TEXTURE3D ||
                         desc->kind == STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE
                     ? desc->depth
                     : 1;
   templ.array_size = desc->array_size;
   templ.last_level = desc->mip_levels > 0 ? desc->mip_levels - 1 : 0;
   templ.nr_samples = 1;
   templ.nr_storage_samples = 1;

   /* 两种句柄按 winsys_handle.h 的类型交给 zink：NT 句柄由 zink 复制一份自己
    * 关闭，全局句柄原值交给驱动。D3D11 的导入不看 modifier（不是 DMA-BUF 句
    * 柄），留 0。 */
   memset(&whandle, 0, sizeof(whandle));
   whandle.type = reg->handle_kind == STW_DXINTEROP_HANDLE_NT
                     ? WINSYS_HANDLE_TYPE_D3D11_TEXTURE
                     : WINSYS_HANDLE_TYPE_D3D11_TEXTURE_KMT;
   whandle.handle = handle;
   whandle.format = (uint64_t)plan->format;

   memobj = screen->memobj_create_from_handle(screen, &whandle, true);
   if (memobj == NULL)
      return NULL;

   ptex = screen->resource_from_memobj(screen, &templ, memobj, 0);
   if (ptex == NULL) {
      screen->memobj_destroy(screen, memobj);
      return NULL;
   }

   reg->memobj = memobj;
   return ptex;
}

/* 把纹理对象上的互操作绑定清掉：释放各面图像与对象上的 pipe 资源，去掉不变存
 * 储标记，名字回到没有存储的状态。调用者须已持有该对象的纹理锁。 */
static void
stw_dxinterop_clear_texture_binding(struct gl_context *ctx,
                                    struct gl_texture_object *texObj)
{
   /* _mesa_clear_texture_object 对每个图像调用 FreeTextureImageBuffer，各面
    * texImage->pt 在这里放掉。对象自己的 texObj->pt 另放一次。 */
   _mesa_clear_texture_object(ctx, texObj, NULL);
   texObj->surface_based = GL_FALSE;
   texObj->Immutable = GL_FALSE;
   texObj->External = GL_FALSE;
   texObj->level_override = -1;
   texObj->layer_override = -1;
   texObj->Attrib.ImmutableLevels = 0;
   texObj->Attrib.NumLevels = 0;
   texObj->Attrib.NumLayers = 0;
   texObj->Attrib.MinLevel = 0;
   texObj->Attrib.MinLayer = 0;
   pipe_resource_reference(&texObj->pt, NULL);
   _mesa_dirty_texobj(ctx, texObj);
}

/* 把导入的资源绑到应用的 GL 纹理名上。做法照 st_cb_eglimage.c 的
 * st_bind_egl_image：对象切成 surface_based、记下 pipe 资源、把每个面第 0 级
 * 的图像指向它；之后按 texstorage 的写法设成不变存储（
 * _mesa_set_texture_view_state）。EGL 图像只映射一张图，这里映射整个纹理，因此
 * 清掉它设的单级单层限制。 */
static enum stw_dxinterop_name_fault
stw_dxinterop_bind_texture(struct gl_context *ctx, GLuint name, GLenum gl_type,
                           struct pipe_resource *ptex, unsigned levels,
                           enum stw_dxinterop_name_state *state_out)
{
   struct gl_texture_object *texObj = _mesa_lookup_texture(ctx, name);
   const enum stw_dxinterop_name_state state = stw_dxinterop_name_state_of(
      texObj != NULL, texObj != NULL ? texObj->Name : 0, name);
   const unsigned faces = gl_type == GL_TEXTURE_CUBE_MAP ? 6 : 1;
   const unsigned depth = gl_type == GL_TEXTURE_2D_ARRAY ? ptex->array_size
                           : gl_type == GL_TEXTURE_3D     ? ptex->depth0
                                                          : 1;
   /* 一维纹理数组的层数记在图像的高度上（_mesa_set_texture_view_state 按它给
    * NumLayers），二维数组与立方体数组记在深度上。 */
   const unsigned layers = gl_type == GL_TEXTURE_1D_ARRAY ? ptex->array_size : 0;

   *state_out = state;

   /* 名字与目标先在这里判，拒绝时日志写得出原因，也不在应用的上下文里留下
    * GL 错误；_mesa_lookup_or_create_texture 只做查找或新建。 */
   if (stw_dxinterop_name_bind_action(state, _mesa_is_desktop_gl_core(ctx)) ==
       STW_DXINTEROP_NAME_REFUSE)
      return STW_DXINTEROP_NAME_FAULT_NOT_GENERATED;
   if (texObj != NULL && texObj->Target != 0 && texObj->Target != gl_type)
      return STW_DXINTEROP_NAME_FAULT_TARGET;

   texObj = _mesa_lookup_or_create_texture(ctx, gl_type, name, false, false,
                                           "wglDXRegisterObjectNV");
   if (texObj == NULL)
      return STW_DXINTEROP_NAME_FAULT_NO_MEMORY;

   _mesa_lock_texture(ctx, texObj);

   /* 已按 glTexStorage 或另一次互操作注册建过存储的对象不能再接一份资源：
    * 与 glEGLImageTargetTexture2D 对不变存储的处理相同。 */
   if (texObj->Immutable) {
      _mesa_unlock_texture(ctx, texObj);
      return STW_DXINTEROP_NAME_FAULT_STORAGE;
   }

   for (unsigned face = 0; face < faces; face++) {
      const GLenum target = faces == 6 ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + face
                                       : gl_type;
      struct gl_texture_image *texImage =
         _mesa_get_tex_image(ctx, texObj, target, 0);
      struct st_egl_image stimg;

      if (texImage == NULL) {
         /* 失败路径只回退本函数已经建立的绑定：第 0 面取不到图像时还没动过对象，
          * 不动它；已经绑上面之后取不到，就整个清掉，调用方无论是否再调
          * stw_dxinterop_unbind_texture 都不会留下指向已放掉资源的指针。 */
         if (face > 0)
            stw_dxinterop_clear_texture_binding(ctx, texObj);
         _mesa_unlock_texture(ctx, texObj);
         return STW_DXINTEROP_NAME_FAULT_IMAGE;
      }

      st_FreeTextureImageBuffer(ctx, texImage);

      memset(&stimg, 0, sizeof(stimg));
      stimg.texture = ptex;
      stimg.format = ptex->format;
      stimg.level = 0;
      stimg.layer = 0;
      stimg.internalformat = 0;
      st_bind_egl_image(ctx, texObj, texImage, &stimg, true, true);

      texObj->level_override = -1;
      texObj->layer_override = -1;
      if (depth > 1)
         texImage->Depth = depth;
      if (layers > 0)
         texImage->Height = layers;
   }

   _mesa_set_texture_view_state(ctx, texObj, gl_type, levels);
   _mesa_update_fbo_texture(ctx, texObj, 0, 0);
   _mesa_dirty_texobj(ctx, texObj);
   _mesa_unlock_texture(ctx, texObj);

   return STW_DXINTEROP_NAME_FAULT_NONE;
}

/* 把导入的资源绑到应用的渲染缓冲名上。做法照
 * st_egl_image_target_renderbuffer_storage：按资源第 0 层建一个 pipe 表面，格式
 * 记进渲染缓冲。名字上还是 glGenRenderbuffers 放的占位对象时，照 fbobject.c 的
 * allocate_renderbuffer_locked 新建真对象并写回名字表：占位对象是所有名字共用
 * 的静态结构，不能往里写格式与表面，否则名字表里仍是占位对象，
 * glFramebufferRenderbuffer 报 "non-existent renderbuffer"。 */
static enum stw_dxinterop_name_fault
stw_dxinterop_bind_renderbuffer(struct gl_context *ctx, GLuint name,
                                struct pipe_resource *ptex,
                                enum stw_dxinterop_name_state *state_out)
{
   struct _mesa_HashTable *table = &ctx->Shared->RenderBuffers;
   struct gl_renderbuffer *rb;
   struct pipe_surface surf_tmpl;
   enum stw_dxinterop_name_state state;
   enum stw_dxinterop_name_action action;
   mesa_format format;

   u_surface_default_template(&surf_tmpl, ptex);
   surf_tmpl.level = 0;
   surf_tmpl.first_layer = 0;
   surf_tmpl.last_layer = 0;

   format = st_pipe_format_to_mesa_format(surf_tmpl.format);

   /* 查找与新建在同一次名字表锁内完成，与 glBindRenderbuffer 相同。名字的状态
    * 先查出来，格式不对时拒绝行也写得出名字上原有的是什么。 */
   _mesa_HashLockMutex(table);
   rb = (struct gl_renderbuffer *)_mesa_HashLookupLocked(table, name);
   state = stw_dxinterop_name_state_of(rb != NULL, rb != NULL ? rb->Name : 0,
                                       name);
   *state_out = state;
   action = stw_dxinterop_name_bind_action(state, _mesa_is_desktop_gl_core(ctx));
   if (action == STW_DXINTEROP_NAME_REFUSE) {
      _mesa_HashUnlockMutex(table);
      return STW_DXINTEROP_NAME_FAULT_NOT_GENERATED;
   }
   if (format == MESA_FORMAT_NONE) {
      _mesa_HashUnlockMutex(table);
      return STW_DXINTEROP_NAME_FAULT_FORMAT;
   }
   if (action == STW_DXINTEROP_NAME_CREATE) {
      rb = calloc(1, sizeof(*rb));
      if (rb == NULL) {
         _mesa_HashUnlockMutex(table);
         return STW_DXINTEROP_NAME_FAULT_NO_MEMORY;
      }
      _mesa_init_renderbuffer(rb, name);
      _mesa_HashInsertLocked(table, name, rb);
   }
   _mesa_HashUnlockMutex(table);

   /* 渲染缓冲可能已挂在帧缓冲对象上，换存储之前先交出已排队的绘制，与
    * glEGLImageTargetRenderbufferStorageOES 相同。 */
   FLUSH_VERTICES(ctx, _NEW_BUFFERS, 0);

   rb->Format = format;
   rb->_BaseFormat = _mesa_get_format_base_format(format);
   rb->InternalFormat = rb->_BaseFormat;
   st_set_ws_renderbuffer_surface(rb, &surf_tmpl);

   return STW_DXINTEROP_NAME_FAULT_NONE;
}

/* 解除纹理名上的绑定：对象回到没有存储的状态，应用仍持有这个名字。名字已被删
 * 除、或已换成别的存储时不动，见 stw_dxinterop_name_unbind。 */
static void
stw_dxinterop_unbind_texture(struct gl_context *ctx, GLuint name,
                             GLenum gl_type, struct pipe_resource *storage)
{
   struct gl_texture_object *texObj = _mesa_lookup_texture(ctx, name);
   const enum stw_dxinterop_name_state state = stw_dxinterop_name_state_of(
      texObj != NULL, texObj != NULL ? texObj->Name : 0, name);

   if (!stw_dxinterop_name_unbind(state, texObj != NULL &&
                                            texObj->Target == gl_type &&
                                            texObj->pt == storage))
      return;

   _mesa_lock_texture(ctx, texObj);
   stw_dxinterop_clear_texture_binding(ctx, texObj);
   _mesa_unlock_texture(ctx, texObj);
}

/* 解除渲染缓冲名上的绑定。占位对象、已删除的名字与已换成别的存储的对象都不
 * 动。 */
static void
stw_dxinterop_unbind_renderbuffer(struct gl_context *ctx, GLuint name,
                                  struct pipe_resource *storage)
{
   struct gl_renderbuffer *rb = _mesa_lookup_renderbuffer(ctx, name);
   const enum stw_dxinterop_name_state state =
      stw_dxinterop_name_state_of(rb != NULL, rb != NULL ? rb->Name : 0, name);

   if (!stw_dxinterop_name_unbind(state, rb != NULL && rb->texture == storage))
      return;

   FLUSH_VERTICES(ctx, _NEW_BUFFERS, 0);

   pipe_resource_reference(&rb->texture, NULL);
   memset(&rb->surface, 0, sizeof(rb->surface));
   rb->format_linear = PIPE_FORMAT_NONE;
   rb->format_srgb = PIPE_FORMAT_NONE;
   rb->Format = MESA_FORMAT_NONE;
   rb->_BaseFormat = GL_NONE;
   rb->InternalFormat = GL_NONE;
   rb->Width = 0;
   rb->Height = 0;
}

/* 把 GL 存储接到应用的缓冲名上。名字上原有的存储必须为空：与纹理一样，已建过
 * 存储的名字不能再接一份资源。做法照 bufferobj.c 的 BufferData 路径：资源由 GL
 * 驱动建，对象记下它、字节数与用法；标记为不变存储，应用再用 glBufferData 时就
 * 会拒绝，互操作期间的内容不会被换掉。名字先按名字表查：占位对象交给
 * _mesa_handle_bind_buffer_gen 换成真对象，与 glBindBuffer 第一次绑定相同。 */
static enum stw_dxinterop_name_fault
stw_dxinterop_bind_buffer(struct gl_context *ctx, GLuint name,
                          struct pipe_resource *ptex, unsigned size,
                          enum stw_dxinterop_name_state *state_out)
{
   struct gl_buffer_object *buf = _mesa_lookup_bufferobj(ctx, name);
   const enum stw_dxinterop_name_state state =
      stw_dxinterop_name_state_of(buf != NULL, buf != NULL ? buf->Name : 0, name);

   *state_out = state;

   switch (stw_dxinterop_name_bind_action(state, _mesa_is_desktop_gl_core(ctx))) {
   case STW_DXINTEROP_NAME_REFUSE:
      return STW_DXINTEROP_NAME_FAULT_NOT_GENERATED;
   case STW_DXINTEROP_NAME_CREATE:
      /* 名字已判过，这里只会因内存不足失败。 */
      if (!_mesa_handle_bind_buffer_gen(ctx, name, &buf,
                                        "wglDXRegisterObjectNV", false) ||
          buf == NULL)
         return STW_DXINTEROP_NAME_FAULT_NO_MEMORY;
      break;
   case STW_DXINTEROP_NAME_USE:
      break;
   }

   if (buf->buffer != NULL || buf->Immutable)
      return STW_DXINTEROP_NAME_FAULT_STORAGE;

   /* 不变存储的缓冲只允许 StorageFlags 里给出的访问：bufferobj.c 对
    * glBufferSubData 要 GL_DYNAMIC_STORAGE_BIT，对 glMapBufferRange 的读写要
    * GL_MAP_READ_BIT 与 GL_MAP_WRITE_BIT。互操作的缓冲由应用经 GL 读写，三位
    * 都给，与可变存储的缓冲能做的相同；只有 glBufferData 换存储被拒。 */
   pipe_resource_reference(&buf->buffer, ptex);
   buf->Size = size;
   buf->Usage = GL_DYNAMIC_DRAW_ARB;
   buf->StorageFlags = GL_DYNAMIC_STORAGE_BIT | GL_MAP_READ_BIT |
                       GL_MAP_WRITE_BIT;
   buf->Immutable = GL_TRUE;
   buf->MinMaxCacheDirty = true;

   return STW_DXINTEROP_NAME_FAULT_NONE;
}

/* 解除缓冲名上的绑定：名字回到没有存储的状态，应用仍持有这个名字。占位对象、
 * 已删除的名字与已换成别的存储的对象都不动。 */
static void
stw_dxinterop_unbind_buffer(struct gl_context *ctx, GLuint name,
                            struct pipe_resource *storage)
{
   struct gl_buffer_object *buf = _mesa_lookup_bufferobj(ctx, name);
   const enum stw_dxinterop_name_state state =
      stw_dxinterop_name_state_of(buf != NULL, buf != NULL ? buf->Name : 0, name);

   if (!stw_dxinterop_name_unbind(state, buf != NULL && buf->buffer == storage))
      return;

   pipe_resource_reference(&buf->buffer, NULL);
   buf->Size = 0;
   buf->Immutable = GL_FALSE;
   buf->StorageFlags = 0;
   buf->Usage = GL_STATIC_DRAW_ARB;
}

/* 暂存路线的 GL 存储。纹理按 GL 目标对应的 pipe 目标建，级数与层数照 D3D 描
 * 述；缓冲按字节存放，绑定标志覆盖应用可能绑的各个目标。资源由 GL 驱动建，
 * 与零拷贝路线导入的资源在绑定处没有区别。 */
static struct pipe_resource *
stw_dxinterop_staging_storage(const struct stw_dxinterop_staging_plan *plan,
                              GLenum gl_type)
{
   struct pipe_screen *screen = stw_dev != NULL ? stw_dev->screen : NULL;
   struct pipe_resource templ;

   if (screen == NULL || screen->resource_create == NULL)
      return NULL;

   memset(&templ, 0, sizeof(templ));
   templ.format = (enum pipe_format)plan->format;
   templ.bind = PIPE_BIND_SAMPLER_VIEW;
   templ.usage = PIPE_USAGE_DEFAULT;
   templ.width0 = plan->width;
   templ.height0 = plan->height;
   templ.depth0 = plan->depth;
   templ.array_size = plan->array_size;
   templ.last_level = plan->mip_levels > 0 ? plan->mip_levels - 1 : 0;
   templ.nr_samples = 1;
   templ.nr_storage_samples = 1;

   if (gl_type == GL_NONE) {
      templ.target = PIPE_BUFFER;
      templ.format = PIPE_FORMAT_R8_UNORM;
      templ.bind = PIPE_BIND_VERTEX_BUFFER | PIPE_BIND_INDEX_BUFFER |
                   PIPE_BIND_CONSTANT_BUFFER | PIPE_BIND_SHADER_BUFFER |
                   PIPE_BIND_SAMPLER_VIEW;
      /* 解锁方向每次都要从 CPU 读回，用法按 bufferobj.c 对 GL_DYNAMIC_DRAW 的
       * 换算给：驱动优先给 CPU 能直接映射的内存。 */
      templ.usage = PIPE_USAGE_DYNAMIC;
      templ.height0 = 1;
      templ.depth0 = 1;
      templ.array_size = 1;
      templ.last_level = 0;
   } else {
      templ.target = stw_dxinterop_pipe_target(gl_type);
   }

   return screen->resource_create(screen, &templ);
}

/* 放掉一个对象的资源：解除 GL 名字上的绑定（有当前上下文时），放掉 pipe 资
 * 源与内存对象，再从设备的链表里摘掉。 */
static void
stw_dxinterop_release_object(struct stw_dxinterop_device *dev,
                             struct stw_dxinterop_object *object, bool unbind_gl)
{
   struct stw_dxinterop_reg *reg = stw_dxinterop_reg_of(object);
   struct gl_context *ctx = unbind_gl ? stw_dxinterop_gl_context() : NULL;

   stw_dxinterop_lock();
   for (struct stw_dxinterop_object **link = &dev->objects; *link;
        link = &(*link)->next) {
      if (*link == object) {
         *link = object->next;
         break;
      }
   }
   stw_dxinterop_unlock();

   if (ctx != NULL) {
      if (reg->gl_type == GL_RENDERBUFFER)
         stw_dxinterop_unbind_renderbuffer(ctx, reg->name, reg->texture);
      else if (reg->gl_type == GL_NONE)
         stw_dxinterop_unbind_buffer(ctx, reg->name, reg->texture);
      else
         stw_dxinterop_unbind_texture(ctx, reg->name, reg->gl_type,
                                      reg->texture);
   }

   pipe_resource_reference(&reg->texture, NULL);

   if (reg->memobj != NULL && stw_dev != NULL && stw_dev->screen != NULL &&
       stw_dev->screen->memobj_destroy != NULL) {
      stw_dev->screen->memobj_destroy(stw_dev->screen, reg->memobj);
      reg->memobj = NULL;
   }

   /* 副本路线的副本与它的原资源引用在导入的资源放掉之后才放：导入的内存仍是
    * 副本的分页。暂存路线的原资源与暂存资源与 GL 存储无关，顺序不限。 */
   stw_dxinterop_copy_destroy(reg->copy);
   reg->copy = NULL;

   stw_dxinterop_staging_destroy(reg->staging);
   reg->staging = NULL;

   if (object->resource != NULL)
      object->resource->lpVtbl->Release(object->resource);

   object->magic = 0;
   free(object);
}

/* 一组对象未通过状态检查时的拒绝日志。同一原因只写第一次，此后只计数。 */
static void
stw_dxinterop_log_group_refusal(const char *entry,
                                const struct stw_dxinterop_device *dev,
                                GLint count, HANDLE *hObjects,
                                const struct stw_dxinterop_lock_result *result)
{
   struct stw_dxinterop_object *object =
      (struct stw_dxinterop_object *)hObjects[result->index];
   const char *rule;
   bool first;

   switch (result->status) {
   case STW_DXINTEROP_LOCK_BUSY:
      rule = "the object is already locked";
      first = stw_dxinterop_reason_first(STW_DXINTEROP_REASON_BUSY);
      break;
   case STW_DXINTEROP_LOCK_NOT_LOCKED:
      rule = "the object is not locked";
      first = stw_dxinterop_reason_first(STW_DXINTEROP_REASON_NOT_LOCKED);
      break;
   case STW_DXINTEROP_LOCK_INVALID_HANDLE:
      rule = "the handle is not a registered interop object";
      first = stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_OBJECT_HANDLE);
      break;
   case STW_DXINTEROP_LOCK_OTHER_DEVICE:
   default:
      rule = "the object belongs to another interop device";
      first = stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_OBJECT_DEVICE);
      break;
   }

   if (!first)
      return;

   /* 句柄认不出来时不能按对象结构取字段。 */
   if (result->status == STW_DXINTEROP_LOCK_INVALID_HANDLE) {
      mesa_logw("%s failed: device=%s count=%d objects[%u]=%p (%s) -> %s", entry,
                stw_dxinterop_api_name(dev->api), (int)count, result->index,
                (void *)object, rule,
                stw_dxinterop_error_name(result->error));
      return;
   }

   {
      struct stw_dxinterop_reg *reg = stw_dxinterop_reg_of(object);

      mesa_logw("%s failed: device=%s count=%d objects[%u]=%p name=%u type=%s "
                "access=%s (%s) -> %s",
                entry, stw_dxinterop_api_name(dev->api), (int)count, result->index,
                (void *)object, (unsigned)reg->name,
                stw_dxinterop_gl_type_name(reg->gl_type),
                stw_dxinterop_access_name(reg->access), rule,
                stw_dxinterop_error_name(result->error));
   }
}

/* 副本路线的一组复制。锁定时按 access 把原资源复制到副本，解锁时把副本复制回
 * 原资源；WRITE_DISCARD 的锁定与 READ_ONLY 的解锁不复制。一个对象失败时停下，
 * failed 是它在数组中的序号，reason 与 detail 交给入口写日志。对象的状态由入口
 * 在同步成功之后才改，因此这里失败时对象仍是原状态。 */
static bool
stw_dxinterop_copy_group(struct stw_dxinterop_device *dev, GLint count,
                         HANDLE *hObjects, enum stw_dxinterop_lock_op op,
                         unsigned *failed, enum stw_dxinterop_reason *reason,
                         char *detail, size_t size)
{
   *failed = 0;

   for (GLint i = 0; i < count; i++) {
      struct stw_dxinterop_reg *reg = stw_dxinterop_reg_of(
         (struct stw_dxinterop_object *)hObjects[i]);
      enum stw_dxinterop_copy_dir dir;
      bool ok;

      if (reg->route != STW_DXINTEROP_ROUTE_COPY || reg->copy == NULL)
         continue;

      dir = stw_dxinterop_copy_direction(reg->access, op);
      if (dir == STW_DXINTEROP_COPY_DIR_NONE)
         continue;

      if (dir == STW_DXINTEROP_COPY_DIR_TO_COPY)
         ok = stw_dxinterop_copy_to_copy(dev, reg->copy, reason, detail, size);
      else
         ok = stw_dxinterop_copy_to_original(dev, reg->copy, reason, detail,
                                             size);

      if (!ok) {
         *failed = (unsigned)i;
         return false;
      }
   }

   return true;
}

/* 暂存路线的一组搬运。锁定时按 access 把 D3D 一侧的内容搬进 GL 存储，解锁时搬
 * 回原资源；WRITE_DISCARD 的锁定与 READ_ONLY 的解锁不搬。一个对象失败时停下，
 * failed 是它在数组中的序号，reason 与 detail 交给入口写日志。对象的状态由入口
 * 在同步成功之后才改，因此这里失败时对象仍是原状态。 */
static bool
stw_dxinterop_staging_group(struct stw_dxinterop_device *dev,
                            struct gl_context *gl_ctx, GLint count,
                            HANDLE *hObjects, enum stw_dxinterop_lock_op op,
                            unsigned *failed, enum stw_dxinterop_reason *reason,
                            char *detail, size_t size)
{
   *failed = 0;

   for (GLint i = 0; i < count; i++) {
      struct stw_dxinterop_reg *reg = stw_dxinterop_reg_of(
         (struct stw_dxinterop_object *)hObjects[i]);
      enum stw_dxinterop_copy_dir dir;
      bool ok;

      if (reg->route != STW_DXINTEROP_ROUTE_STAGING || reg->staging == NULL)
         continue;

      dir = stw_dxinterop_copy_direction(reg->access, op);
      if (dir == STW_DXINTEROP_COPY_DIR_NONE)
         continue;

      if (dir == STW_DXINTEROP_COPY_DIR_TO_COPY)
         ok = stw_dxinterop_staging_to_gl(dev, reg->staging, gl_ctx,
                                          reg->texture, reason, detail, size);
      else
         ok = stw_dxinterop_staging_from_gl(dev, reg->staging, gl_ctx,
                                            reg->texture, reason, detail, size);

      if (!ok) {
         *failed = (unsigned)i;
         return false;
      }
   }

   return true;
}

WINGDIAPI HANDLE APIENTRY
wglDXOpenDeviceNV(void *dxDevice)
{
   IUnknown *unknown = (IUnknown *)dxDevice;
   IUnknown *com = NULL;
   enum stw_dxinterop_api api = STW_DXINTEROP_API_NONE;
   struct stw_dxinterop_device *dev;
   const char *what = NULL;
   HRESULT hr = S_OK;
   LUID luid;
   LUID gl_luid;

   if (unknown == NULL) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_DEVICE_NULL))
         mesa_logw("wglDXOpenDeviceNV failed: dxDevice=NULL (the device pointer "
                   "must not be NULL) -> %s",
                   stw_dxinterop_error_name(ERROR_INVALID_HANDLE));
      SetLastError(ERROR_INVALID_HANDLE);
      return NULL;
   }

   /* 三个接口都问一遍，版本由 stw_dxinterop_api_pick 按回答定；设备记下所定
    * 版本的接口，其余放掉。 */
   {
      static const IID *const iids[3] = {
         &IID_ID3D10Device, &IID_ID3D11Device, &IID_IDirect3DDevice9Ex,
      };
      static const enum stw_dxinterop_api apis[3] = {
         STW_DXINTEROP_API_D3D10, STW_DXINTEROP_API_D3D11,
         STW_DXINTEROP_API_D3D9EX,
      };
      IUnknown *answers[3] = { NULL, NULL, NULL };

      for (unsigned i = 0; i < 3; i++) {
         HRESULT qhr = unknown->lpVtbl->QueryInterface(unknown, iids[i],
                                                       (void **)&answers[i]);
         if (FAILED(qhr))
            answers[i] = NULL;
         /* 只得到 IDirect3DDevice9 时的拒绝行写 D3D9Ex 一问的结果。 */
         if (apis[i] == STW_DXINTEROP_API_D3D9EX)
            hr = qhr;
      }

      api = stw_dxinterop_api_pick(answers[0] != NULL, answers[1] != NULL,
                                   answers[2] != NULL);
      for (unsigned i = 0; i < 3; i++) {
         if (answers[i] == NULL)
            continue;
         if (apis[i] == api)
            com = answers[i];
         else
            answers[i]->lpVtbl->Release(answers[i]);
      }
   }

   if (api == STW_DXINTEROP_API_NONE) {
      HRESULT hr9;

      com = NULL;
      hr9 = unknown->lpVtbl->QueryInterface(unknown, &IID_IDirect3DDevice9,
                                            (void **)&com);
      if (SUCCEEDED(hr9) && com != NULL) {
         com->lpVtbl->Release(com);
         if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_DEVICE_TYPE))
            mesa_logw("wglDXOpenDeviceNV failed: dxDevice=%p is a "
                      "IDirect3DDevice9 but not a IDirect3DDevice9Ex (hr=0x%08lx; "
                      "WDDM requires a D3D9Ex device) -> %s",
                      dxDevice, (unsigned long)hr,
                      stw_dxinterop_error_name(ERROR_NOT_SUPPORTED));
      } else if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_DEVICE_TYPE)) {
         mesa_logw("wglDXOpenDeviceNV failed: dxDevice=%p is not a ID3D11Device, "
                   "ID3D10Device, IDirect3DDevice9Ex or IDirect3DDevice9 "
                   "(hr=0x%08lx) -> %s",
                   dxDevice, (unsigned long)hr9,
                   stw_dxinterop_error_name(ERROR_NOT_SUPPORTED));
      }

      SetLastError(ERROR_NOT_SUPPORTED);
      return NULL;
   }

   if (!stw_dxinterop_device_luid(api, com, &luid, &what, &hr)) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_DEVICE_LUID))
         mesa_logw("wglDXOpenDeviceNV failed: api=%s device=%p %s failed "
                   "(hr=0x%08lx, the adapter LUID is needed to compare with the "
                   "GL screen) -> %s",
                   stw_dxinterop_api_name(api), com, what, (unsigned long)hr,
                   stw_dxinterop_error_name(ERROR_OPEN_FAILED));
      com->lpVtbl->Release(com);
      SetLastError(ERROR_OPEN_FAILED);
      return NULL;
   }

   if (!stw_dxinterop_gl_luid(&gl_luid)) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_DEVICE_LUID))
         mesa_logw("wglDXOpenDeviceNV failed: api=%s device=%p LUID=%08lx:%08lx, "
                   "the GL screen reports no device LUID (screen=%s) -> %s",
                   stw_dxinterop_api_name(api), com, (unsigned long)luid.HighPart,
                   (unsigned long)luid.LowPart,
                   stw_dev != NULL && stw_dev->screen != NULL
                      ? stw_dev->screen->get_name(stw_dev->screen)
                      : "none",
                   stw_dxinterop_error_name(ERROR_NOT_SUPPORTED));
      com->lpVtbl->Release(com);
      SetLastError(ERROR_NOT_SUPPORTED);
      return NULL;
   }

   if (memcmp(&luid, &gl_luid, sizeof(LUID)) != 0) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_DEVICE_LUID_MISMATCH))
         mesa_logw("wglDXOpenDeviceNV failed: api=%s device=%p LUID=%08lx:%08lx "
                   "differs from the GL screen LUID=%08lx:%08lx (the adapter is "
                   "not accessible to the GL) -> %s",
                   stw_dxinterop_api_name(api), com, (unsigned long)luid.HighPart,
                   (unsigned long)luid.LowPart,
                   (unsigned long)gl_luid.HighPart,
                   (unsigned long)gl_luid.LowPart,
                   stw_dxinterop_error_name(ERROR_NOT_SUPPORTED));
      com->lpVtbl->Release(com);
      SetLastError(ERROR_NOT_SUPPORTED);
      return NULL;
   }

   dev = calloc(1, sizeof(*dev));
   if (dev == NULL) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_ALLOC))
         mesa_logw("wglDXOpenDeviceNV failed: api=%s device=%p allocate %zu bytes "
                   "-> %s",
                   stw_dxinterop_api_name(api), com, sizeof(*dev),
                   stw_dxinterop_error_name(ERROR_NOT_ENOUGH_MEMORY));
      com->lpVtbl->Release(com);
      SetLastError(ERROR_NOT_ENOUGH_MEMORY);
      return NULL;
   }

   dev->magic = STW_DXINTEROP_DEVICE_MAGIC;
   dev->api = api;
   dev->device = com;
   dev->luid = luid;

   stw_dxinterop_lock();
   dev->next = stw_dxinterop_devices;
   stw_dxinterop_devices = dev;
   stw_dxinterop_unlock();

   mesa_logi("wglDXOpenDeviceNV: %p api=%s luid=%08lx:%08lx screen=%s",
             (void *)dev, stw_dxinterop_api_name(api),
             (unsigned long)luid.HighPart, (unsigned long)luid.LowPart,
             stw_dev->screen->get_name(stw_dev->screen));

   return (HANDLE)dev;
}

WINGDIAPI BOOL APIENTRY
wglDXCloseDeviceNV(HANDLE hDevice)
{
   struct stw_dxinterop_device *dev = (struct stw_dxinterop_device *)hDevice;
   struct stw_dxinterop_object *object, *next;

   if (!stw_dxinterop_device_valid(hDevice)) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_DEVICE_HANDLE))
         mesa_logw("wglDXCloseDeviceNV failed: hDevice=%p (no such interop device) "
                   "-> %s",
                   hDevice, stw_dxinterop_error_name(ERROR_INVALID_DATA));
      SetLastError(ERROR_INVALID_DATA);
      return FALSE;
   }

   stw_dxinterop_lock();
   for (struct stw_dxinterop_device **link = &stw_dxinterop_devices; *link;
        link = &(*link)->next) {
      if (*link == dev) {
         *link = dev->next;
         break;
      }
   }
   object = dev->objects;
   dev->objects = NULL;
   stw_dxinterop_unlock();

   /* 规范没有定义关设备时还有已注册对象的结果：前端仍逐个注销，并写警告。
    * 没有当前上下文时解不了 GL 名字上的绑定，只放掉资源。 */
   if (object != NULL) {
      mesa_logw("wglDXCloseDeviceNV: %p still owns registered objects, "
                "unregistering them",
                (void *)dev);
   }

   for (; object != NULL; object = next) {
      next = object->next;
      /* 对象已从链表里摘下，注销不再按链表查。 */
      object->next = NULL;
      stw_dxinterop_release_object(dev, object, true);
   }

   /* 同步状态里的栅栏与查询对象一直用到最后一刻，对象都注销完之后再放；副本路
    * 线的立即上下文同理。 */
   stw_dxinterop_sync_forget(dev);
   stw_dxinterop_copy_forget(dev);
   stw_dxinterop_staging_forget(dev);

   dev->magic = 0;
   dev->device->lpVtbl->Release(dev->device);
   free(dev);

   stw_dxinterop_report_suppressed();

   mesa_logi("wglDXCloseDeviceNV: %p closed", hDevice);
   return TRUE;
}

WINGDIAPI BOOL APIENTRY
wglDXSetResourceShareHandleNV(void *dxResource, HANDLE shareHandle)
{
   IUnknown *resource = (IUnknown *)dxResource;
   IUnknown *probe = NULL;
   IUnknown *canonical = NULL;
   struct stw_dxinterop_share *share;
   enum stw_dxinterop_share_result result;
   HRESULT hr;

   if (resource == NULL) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_SHARE_RESOURCE_NULL))
         mesa_logw("wglDXSetResourceShareHandleNV failed: dxResource=NULL "
                   "(the resource pointer must not be NULL) -> %s",
                   stw_dxinterop_error_name(ERROR_INVALID_HANDLE));
      SetLastError(ERROR_INVALID_HANDLE);
      return FALSE;
   }

   /* 先按设备种类判，再判句柄是否为 NULL。D3D10 与 D3D11 资源不用交共享
    * 句柄，对它们调用本函数不算错、也没有作用（WGL_NV_DX_interop2 第 61～63
    * 行），因此这种调用与句柄的取值无关：(D3D11/D3D10 资源, NULL 句柄) 也
    * 返回 TRUE。若先判句柄为 NULL，这种调用会被当成参数错误拒绝。资源指针已在
    * 上面判过 NULL，这里可以解引用。 */
   if (SUCCEEDED(resource->lpVtbl->QueryInterface(resource, &IID_ID3D11Resource,
                                                  (void **)&probe)) &&
       probe != NULL) {
      probe->lpVtbl->Release(probe);
      return TRUE;
   }

   probe = NULL;
   if (SUCCEEDED(resource->lpVtbl->QueryInterface(resource, &IID_ID3D10Resource,
                                                  (void **)&probe)) &&
       probe != NULL) {
      probe->lpVtbl->Release(probe);
      return TRUE;
   }

   if (shareHandle == NULL) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_SHARE_HANDLE_NULL))
         mesa_logw("wglDXSetResourceShareHandleNV failed: dxResource=%p "
                   "shareHandle=NULL (the share handle must not be NULL) -> %s",
                   dxResource, stw_dxinterop_error_name(ERROR_INVALID_PARAMETER));
      SetLastError(ERROR_INVALID_PARAMETER);
      return FALSE;
   }

   /* 表以资源的规范 IUnknown 指针为键：同一个资源经不同接口指针传入时，
    * QueryInterface(IID_IUnknown) 得到同一个指针。取不到时原因与资源指针为
    * NULL 不同，单列一项，报告被抑制的次数时才不会显示成 "resource is NULL"。 */
   hr = resource->lpVtbl->QueryInterface(resource, &IID_IUnknown,
                                         (void **)&canonical);
   if (FAILED(hr) || canonical == NULL) {
      if (stw_dxinterop_failure_first(
             STW_DXINTEROP_FAILURE_SHARE_RESOURCE_IDENTITY))
         mesa_logw("wglDXSetResourceShareHandleNV failed: dxResource=%p "
                   "QueryInterface(IID_IUnknown) failed (hr=0x%08lx); the share "
                   "handle table is keyed by the resource identity -> %s",
                   dxResource, (unsigned long)hr,
                   stw_dxinterop_error_name(ERROR_INVALID_DATA));
      SetLastError(ERROR_INVALID_DATA);
      return FALSE;
   }

   stw_dxinterop_lock();
   result = STW_DXINTEROP_SHARE_ADDED;
   for (struct stw_dxinterop_share *it = stw_dxinterop_shares; it;
        it = it->next) {
      if (it->resource == canonical) {
         result = STW_DXINTEROP_SHARE_DUPLICATE;
         break;
      }
   }

   /* 已注册成 GL 对象的资源不能再交句柄：注册之前必须交过（规范第 203～208 行）。 */
   if (result == STW_DXINTEROP_SHARE_ADDED) {
      for (struct stw_dxinterop_device *dev = stw_dxinterop_devices; dev;
           dev = dev->next) {
         for (struct stw_dxinterop_object *object = dev->objects; object;
              object = object->next) {
            if (object->resource == canonical) {
               result = STW_DXINTEROP_SHARE_REGISTERED;
               break;
            }
         }
      }
   }

   share = NULL;
   if (result == STW_DXINTEROP_SHARE_ADDED) {
      share = calloc(1, sizeof(*share));
      if (share == NULL) {
         result = STW_DXINTEROP_SHARE_NOMEM;
      } else {
         share->resource = canonical; /* 带走 QueryInterface 得到的引用 */
         share->handle = shareHandle;
         share->next = stw_dxinterop_shares;
         stw_dxinterop_shares = share;
      }
   }
   stw_dxinterop_unlock();

   if (result == STW_DXINTEROP_SHARE_ADDED)
      return TRUE;

   canonical->lpVtbl->Release(canonical);

   switch (result) {
   case STW_DXINTEROP_SHARE_DUPLICATE:
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_SHARE_DUPLICATE))
         mesa_logw("wglDXSetResourceShareHandleNV failed: dxResource=%p "
                   "handle=%p (a share handle was already set for this resource; "
                   "the call is allowed only once per resource) -> %s",
                   dxResource, shareHandle,
                   stw_dxinterop_error_name(ERROR_INVALID_DATA));
      SetLastError(ERROR_INVALID_DATA);
      return FALSE;
   case STW_DXINTEROP_SHARE_REGISTERED:
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_SHARE_REGISTERED))
         mesa_logw("wglDXSetResourceShareHandleNV failed: dxResource=%p "
                   "handle=%p (the resource is already registered with the GL; "
                   "set the share handle before registering it) -> %s",
                   dxResource, shareHandle,
                   stw_dxinterop_error_name(ERROR_INVALID_DATA));
      SetLastError(ERROR_INVALID_DATA);
      return FALSE;
   case STW_DXINTEROP_SHARE_NOMEM:
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_ALLOC))
         mesa_logw("wglDXSetResourceShareHandleNV failed: dxResource=%p "
                   "allocate %zu bytes -> %s",
                   dxResource, sizeof(*share),
                   stw_dxinterop_error_name(ERROR_NOT_ENOUGH_MEMORY));
      SetLastError(ERROR_NOT_ENOUGH_MEMORY);
      return FALSE;
   case STW_DXINTEROP_SHARE_ADDED:
      break;
   }

   return TRUE;
}

WINGDIAPI HANDLE APIENTRY
wglDXRegisterObjectNV(HANDLE hDevice, void *dxResource, GLuint name, GLenum type,
                      GLenum access)
{
   struct stw_dxinterop_device *dev = (struct stw_dxinterop_device *)hDevice;
   enum stw_dxinterop_access decoded_access;
   const char *type_name;

   if (stw_current_context() == NULL) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_NO_CONTEXT))
         mesa_logw("wglDXRegisterObjectNV failed: device=%p resource=%p "
                   "(no GL context is current on the calling thread) -> %s",
                   hDevice, dxResource,
                   stw_dxinterop_error_name(ERROR_INVALID_HANDLE));
      SetLastError(ERROR_INVALID_HANDLE);
      return NULL;
   }

   if (!stw_dxinterop_device_valid(hDevice)) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_DEVICE_HANDLE))
         mesa_logw("wglDXRegisterObjectNV failed: hDevice=%p (no such interop "
                   "device) -> %s",
                   hDevice, stw_dxinterop_error_name(ERROR_INVALID_DATA));
      SetLastError(ERROR_INVALID_DATA);
      return NULL;
   }

   if (dxResource == NULL) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_RESOURCE_NULL))
         mesa_logw("wglDXRegisterObjectNV failed: device=%s resource=NULL "
                   "(the resource pointer must not be NULL) -> %s",
                   stw_dxinterop_api_name(dev->api),
                   stw_dxinterop_error_name(ERROR_INVALID_DATA));
      SetLastError(ERROR_INVALID_DATA);
      return NULL;
   }

   if (name == 0) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_NAME))
         mesa_logw("wglDXRegisterObjectNV failed: device=%s resource=%p name=0 "
                   "(name must be an existing GL object name) -> %s",
                   stw_dxinterop_api_name(dev->api), dxResource,
                   stw_dxinterop_error_name(ERROR_INVALID_DATA));
      SetLastError(ERROR_INVALID_DATA);
      return NULL;
   }

   type_name = stw_dxinterop_gl_type_name(type);
   if (type_name == NULL) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_GL_TYPE))
         mesa_logw("wglDXRegisterObjectNV failed: device=%s resource=%p "
                   "type=0x%04X (the type is not in wgl.objtypes) -> %s",
                   stw_dxinterop_api_name(dev->api), dxResource, (unsigned)type,
                   stw_dxinterop_error_name(ERROR_INVALID_DATA));
      SetLastError(ERROR_INVALID_DATA);
      return NULL;
   }

   if (!stw_dxinterop_access_decode(access, &decoded_access)) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_ACCESS))
         mesa_logw("wglDXRegisterObjectNV failed: device=%s resource=%p "
                   "type=%s access=0x%X (access is not one of the three "
                   "WGL_ACCESS_* values) -> %s",
                   stw_dxinterop_api_name(dev->api), dxResource, type_name,
                   (unsigned)access,
                   stw_dxinterop_error_name(ERROR_INVALID_DATA));
      SetLastError(ERROR_INVALID_DATA);
      return NULL;
   }

   /* 判定按固定次序：先拒绝不合要求的资源，再依次
    * 判零拷贝、副本与暂存。判出路线之后才取句柄与导入。 */
   {
      struct stw_dxinterop_desc desc;
      struct stw_dxinterop_route_plan plan;
      struct stw_dxinterop_reg *reg;
      struct gl_context *gl_ctx;
      struct pipe_resource *ptex;
      HANDLE share_handle = NULL;
      HANDLE handle = NULL;
      const char *what = NULL;
      HRESULT hr = S_OK;
      enum stw_dxinterop_name_fault name_fault;
      /* 绑定函数在判定之前写入名字在名字表里原有的状态。 */
      enum stw_dxinterop_name_state name_state = STW_DXINTEROP_NAME_MISSING;

      memset(&desc, 0, sizeof(desc));

      if (!stw_dxinterop_query_desc(dev->api, (IUnknown *)dxResource, &desc,
                                    &what, &hr)) {
         if (stw_dxinterop_reason_first(STW_DXINTEROP_REASON_D3D))
            mesa_logw("wglDXRegisterObjectNV failed: device=%s resource=%p "
                      "%s failed (hr=0x%08lx) -> %s",
                      stw_dxinterop_api_name(dev->api), dxResource, what,
                      (unsigned long)hr,
                      stw_dxinterop_error_name(
                         stw_dxinterop_reason_error(STW_DXINTEROP_REASON_D3D)));
         SetLastError(stw_dxinterop_reason_error(STW_DXINTEROP_REASON_D3D));
         return NULL;
      }

      /* D3D9 的全局句柄只能在建资源时取得，应用经
       * wglDXSetResourceShareHandleNV 交来；D3D10/11 走自己的共享标志。 */
      if (dev->api == STW_DXINTEROP_API_D3D9EX &&
          stw_dxinterop_share_lookup((IUnknown *)dxResource, &share_handle))
         desc.has_share_handle = true;

      if (!stw_dxinterop_classify(&desc, type, decoded_access, &plan)) {
         if (stw_dxinterop_reason_first(plan.reason))
            mesa_logw("wglDXRegisterObjectNV failed: device=%s resource=%p "
                      "kind=%s %ux%ux%u fmt=%u mip=%u array=%u samples=%u "
                      "bind=0x%X misc=0x%X usage=%u pool=%u type=%s access=%s "
                      "(%s) -> %s",
                      stw_dxinterop_api_name(dev->api), dxResource,
                      stw_dxinterop_dx_kind_name(desc.kind), desc.width,
                      desc.height,
                      desc.kind == STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE
                         ? desc.depth
                         : desc.array_size,
                      desc.format, desc.mip_levels, desc.array_size,
                      desc.sample_count, desc.bind_flags, desc.misc_flags,
                      desc.usage, desc.pool, type_name,
                      stw_dxinterop_access_name(decoded_access),
                      stw_dxinterop_reason_name(plan.reason),
                      stw_dxinterop_error_name(plan.error));
         SetLastError(plan.error);
         return NULL;
      }

      gl_ctx = stw_dxinterop_gl_context();
      if (gl_ctx == NULL) {
         if (stw_dxinterop_reason_first(STW_DXINTEROP_REASON_GL_NAME))
            mesa_logw("wglDXRegisterObjectNV failed: device=%s resource=%p "
                      "name=%u (the current context has no state tracker) -> %s",
                      stw_dxinterop_api_name(dev->api), dxResource,
                      (unsigned)name,
                      stw_dxinterop_error_name(
                         stw_dxinterop_reason_error(STW_DXINTEROP_REASON_GL_NAME)));
         SetLastError(
            stw_dxinterop_reason_error(STW_DXINTEROP_REASON_GL_NAME));
         return NULL;
      }

      reg = calloc(1, sizeof(*reg));
      if (reg == NULL) {
         if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_ALLOC))
            mesa_logw("wglDXRegisterObjectNV failed: device=%s resource=%p "
                      "allocate %zu bytes -> %s",
                      stw_dxinterop_api_name(dev->api), dxResource, sizeof(*reg),
                      stw_dxinterop_error_name(ERROR_NOT_ENOUGH_MEMORY));
         SetLastError(ERROR_NOT_ENOUGH_MEMORY);
         return NULL;
      }

      reg->route = plan.route;
      reg->handle_kind = plan.handle;
      reg->access = decoded_access;
      reg->gl_type = type;
      reg->name = name;

      /* 三条路线准备资源的方式不同：零拷贝取原资源的 NT 或全局句柄，副本路线
       * 建副本并取副本的句柄，暂存路线在 GL 名字上建 GL 自己的存储。 */
      if (plan.route == STW_DXINTEROP_ROUTE_COPY) {
         enum stw_dxinterop_reason copy_reason;
         enum stw_dxinterop_handle copy_handle = STW_DXINTEROP_HANDLE_NONE;
         char copy_detail[256];

         if (!stw_dxinterop_copy_create(dev, (IUnknown *)dxResource, &desc,
                                        &reg->copy, &copy_handle, &handle,
                                        &copy_reason, copy_detail,
                                        sizeof(copy_detail))) {
            if (stw_dxinterop_reason_first(copy_reason))
               mesa_logw("wglDXRegisterObjectNV failed: device=%s resource=%p "
                         "path=copy type=%s (%s) -> %s",
                         stw_dxinterop_api_name(dev->api), dxResource, type_name,
                         copy_detail,
                         stw_dxinterop_error_name(
                            stw_dxinterop_reason_error(copy_reason)));
            free(reg);
            SetLastError(stw_dxinterop_reason_error(copy_reason));
            return NULL;
         }

         reg->handle_kind = copy_handle;
         ptex = stw_dxinterop_import(reg, &desc, &plan, handle);

         /* NT 句柄由前端取，导入方已复制自己的一份：关闭前端这一份。全局句柄
          * 不持引用，不能关闭。 */
         if (reg->handle_kind == STW_DXINTEROP_HANDLE_NT)
            CloseHandle(handle);

         if (ptex == NULL) {
            if (stw_dxinterop_reason_first(STW_DXINTEROP_REASON_IMPORT))
               mesa_logw("wglDXRegisterObjectNV failed: device=%s resource=%p "
                         "kind=%s %ux%ux%u fmt=%u format=%s path=%s handle=%s "
                         "(the driver cannot import this resource; the inquiry "
                         "line of the driver states the reason) -> %s",
                         stw_dxinterop_api_name(dev->api), dxResource,
                         stw_dxinterop_dx_kind_name(desc.kind), desc.width,
                         desc.height, desc.array_size, desc.format,
                         util_format_short_name((enum pipe_format)plan.format),
                         stw_dxinterop_route_name(plan.route),
                         stw_dxinterop_handle_name(reg->handle_kind),
                         stw_dxinterop_error_name(
                            stw_dxinterop_reason_error(STW_DXINTEROP_REASON_IMPORT)));
            SetLastError(
               stw_dxinterop_reason_error(STW_DXINTEROP_REASON_IMPORT));
            stw_dxinterop_copy_destroy(reg->copy);
            free(reg);
            return NULL;
         }
      } else if (plan.route == STW_DXINTEROP_ROUTE_STAGING) {
         struct stw_dxinterop_staging_plan staging_plan;
         enum stw_dxinterop_reason staging_reason;
         char staging_detail[256];

         /* 暂存计划先判 D3D9 的缓冲与体积纹理锁不锁得住：锁不住时这里就拒绝，
          * 日志写出建资源时的 Usage 与 Pool。 */
         if (!stw_dxinterop_staging_plan_make(&desc, &staging_plan)) {
            if (stw_dxinterop_reason_first(staging_plan.reason))
               mesa_logw("wglDXRegisterObjectNV failed: device=%s resource=%p "
                         "path=staging kind=%s %ux%ux%u fmt=%u mip=%u array=%u "
                         "usage=%u pool=%u type=%s (%s) -> %s",
                         stw_dxinterop_api_name(dev->api), dxResource,
                         stw_dxinterop_dx_kind_name(desc.kind), desc.width,
                         desc.height, desc.array_size, desc.format,
                         desc.mip_levels, desc.array_size, desc.usage, desc.pool,
                         type_name, stw_dxinterop_reason_name(staging_plan.reason),
                         stw_dxinterop_error_name(staging_plan.error));
            free(reg);
            SetLastError(staging_plan.error);
            return NULL;
         }

         if (!stw_dxinterop_staging_create(dev, (IUnknown *)dxResource, &desc,
                                           &staging_plan, &reg->staging,
                                           &staging_reason, staging_detail,
                                           sizeof(staging_detail))) {
            if (stw_dxinterop_reason_first(staging_reason))
               mesa_logw("wglDXRegisterObjectNV failed: device=%s resource=%p "
                         "path=staging type=%s (%s) -> %s",
                         stw_dxinterop_api_name(dev->api), dxResource, type_name,
                         staging_detail,
                         stw_dxinterop_error_name(
                            stw_dxinterop_reason_error(staging_reason)));
            free(reg);
            SetLastError(stw_dxinterop_reason_error(staging_reason));
            return NULL;
         }

         ptex = stw_dxinterop_staging_storage(&staging_plan, type);
         if (ptex == NULL) {
            if (stw_dxinterop_reason_first(STW_DXINTEROP_REASON_STAGING_CREATE))
               mesa_logw("wglDXRegisterObjectNV failed: device=%s resource=%p "
                         "path=staging kind=%s %ux%ux%u fmt=%u mip=%u array=%u "
                         "(the GL storage could not be created) -> %s",
                         stw_dxinterop_api_name(dev->api), dxResource,
                         stw_dxinterop_dx_kind_name(desc.kind), desc.width,
                         desc.height, desc.array_size, desc.format,
                         desc.mip_levels, desc.array_size,
                         stw_dxinterop_error_name(
                            stw_dxinterop_reason_error(
                               STW_DXINTEROP_REASON_STAGING_CREATE)));
            stw_dxinterop_staging_destroy(reg->staging);
            free(reg);
            SetLastError(
               stw_dxinterop_reason_error(STW_DXINTEROP_REASON_STAGING_CREATE));
            return NULL;
         }
      } else {
         handle = stw_dxinterop_take_handle(plan.handle, (IUnknown *)dxResource,
                                            share_handle, &what, &hr);
         if (handle == NULL) {
            if (stw_dxinterop_reason_first(STW_DXINTEROP_REASON_D3D))
               mesa_logw("wglDXRegisterObjectNV failed: device=%s resource=%p "
                         "kind=%s handle=%s %s failed (hr=0x%08lx) -> %s",
                         stw_dxinterop_api_name(dev->api), dxResource,
                         stw_dxinterop_dx_kind_name(desc.kind),
                         stw_dxinterop_handle_name(plan.handle), what,
                         (unsigned long)hr,
                         stw_dxinterop_error_name(
                            stw_dxinterop_reason_error(STW_DXINTEROP_REASON_D3D)));
            free(reg);
            SetLastError(stw_dxinterop_reason_error(STW_DXINTEROP_REASON_D3D));
            return NULL;
         }

         ptex = stw_dxinterop_import(reg, &desc, &plan, handle);

         /* NT 句柄由前端取，导入方已复制自己的一份：关闭前端这一份。全局句柄
          * 不持引用，不能关闭。 */
         if (reg->handle_kind == STW_DXINTEROP_HANDLE_NT)
            CloseHandle(handle);

         if (ptex == NULL) {
            if (stw_dxinterop_reason_first(STW_DXINTEROP_REASON_IMPORT))
               mesa_logw("wglDXRegisterObjectNV failed: device=%s resource=%p "
                         "kind=%s %ux%ux%u fmt=%u format=%s path=%s handle=%s "
                         "(the driver cannot import this resource; the inquiry "
                         "line of the driver states the reason) -> %s",
                         stw_dxinterop_api_name(dev->api), dxResource,
                         stw_dxinterop_dx_kind_name(desc.kind), desc.width,
                         desc.height, desc.array_size, desc.format,
                         util_format_short_name((enum pipe_format)plan.format),
                         stw_dxinterop_route_name(plan.route),
                         stw_dxinterop_handle_name(reg->handle_kind),
                         stw_dxinterop_error_name(
                            stw_dxinterop_reason_error(STW_DXINTEROP_REASON_IMPORT)));
            SetLastError(
               stw_dxinterop_reason_error(STW_DXINTEROP_REASON_IMPORT));
            free(reg);
            return NULL;
         }
      }

      /* 对象持有一份 pipe 资源的引用，注销时放掉；绑定与清理由 GL 名字各持有
       * 自己的一份。这里不能再先赋值再 pipe_resource_reference：两者相等时它
       * 直接返回，不会加引用。 */
      pipe_resource_reference(&reg->texture, ptex);

      if (type == GL_NONE)
         name_fault = stw_dxinterop_bind_buffer(gl_ctx, name, ptex, desc.width,
                                                &name_state);
      else if (type == GL_RENDERBUFFER)
         name_fault = stw_dxinterop_bind_renderbuffer(gl_ctx, name, ptex,
                                                      &name_state);
      else
         name_fault = stw_dxinterop_bind_texture(gl_ctx, name, type, ptex,
                                                 plan.levels, &name_state);

      /* 导入得到的引用留在对象里；绑定时 st_bind_egl_image 另各取一份。这里放
       * 掉局部这一份，对象引用仍在。 */
      pipe_resource_reference(&ptex, NULL);

      if (name_fault != STW_DXINTEROP_NAME_FAULT_NONE) {
         if (stw_dxinterop_name_fault_first(name_fault))
            mesa_logw("wglDXRegisterObjectNV failed: device=%s resource=%p "
                      "type=%s name=%u state=%s profile=%s (the GL name cannot "
                      "take the resource: %s) -> %s",
                      stw_dxinterop_api_name(dev->api), dxResource, type_name,
                      (unsigned)name, stw_dxinterop_name_state_name(name_state),
                      _mesa_is_desktop_gl_core(gl_ctx) ? "core" : "compat",
                      stw_dxinterop_name_fault_name(name_fault),
                      stw_dxinterop_error_name(
                         stw_dxinterop_reason_error(STW_DXINTEROP_REASON_GL_NAME)));
         /* 绑定的失败路径自己回退了已经绑上的面，GL 名字上不再指向这份资源；
          * 这里只放掉对象自己那一份引用与内存对象，不必再解绑。 */
         stw_dxinterop_release_object(dev, &reg->base, false);
         SetLastError(
            stw_dxinterop_reason_error(STW_DXINTEROP_REASON_GL_NAME));
         return NULL;
      }

      reg->base.magic = STW_DXINTEROP_OBJECT_MAGIC;
      reg->base.device = dev;
      reg->base.resource = (IUnknown *)dxResource;
      reg->base.resource->lpVtbl->AddRef(reg->base.resource);

      stw_dxinterop_lock();
      reg->base.next = dev->objects;
      dev->objects = &reg->base;
      stw_dxinterop_unlock();

      /* 每条路线只写第一次注册行。行里的宽高与"深或层"按资源种类给：三维纹
       * 理写深度，其余写层数。 */
      if (stw_dxinterop_register_first(plan.route)) {
         mesa_logi("register %s %ux%ux%u fmt=%u -> %s name=%u path=%s "
                   "handle=%s",
                   stw_dxinterop_dx_kind_name(desc.kind), desc.width,
                   desc.height,
                   desc.kind == STW_DXINTEROP_DX_D3D11_TEXTURE3D ||
                         desc.kind == STW_DXINTEROP_DX_D3D10_TEXTURE3D ||
                         desc.kind == STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE
                      ? desc.depth
                      : desc.array_size,
                   desc.format, type_name, (unsigned)name,
                   stw_dxinterop_route_name(plan.route),
                   stw_dxinterop_handle_name(reg->handle_kind));
      }

      return (HANDLE)&reg->base;
   }
}

WINGDIAPI BOOL APIENTRY
wglDXUnregisterObjectNV(HANDLE hDevice, HANDLE hObject)
{
   struct stw_dxinterop_device *dev = (struct stw_dxinterop_device *)hDevice;
   struct stw_dxinterop_object *object = (struct stw_dxinterop_object *)hObject;
   bool owned = false;

   if (!stw_dxinterop_device_valid(hDevice)) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_DEVICE_HANDLE))
         mesa_logw("wglDXUnregisterObjectNV failed: hDevice=%p (no such interop "
                   "device) -> %s",
                   hDevice, stw_dxinterop_error_name(ERROR_INVALID_DATA));
      SetLastError(ERROR_INVALID_DATA);
      return FALSE;
   }

   if (object == NULL || object->magic != STW_DXINTEROP_OBJECT_MAGIC) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_OBJECT_HANDLE))
         mesa_logw("wglDXUnregisterObjectNV failed: device=%s hObject=%p "
                   "(not an interop object handle) -> %s",
                   stw_dxinterop_api_name(dev->api), hObject,
                   stw_dxinterop_error_name(ERROR_INVALID_DATA));
      SetLastError(ERROR_INVALID_DATA);
      return FALSE;
   }

   stw_dxinterop_lock();
   owned = stw_dxinterop_device_owns_object_locked(dev, object);
   stw_dxinterop_unlock();

   if (!owned) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_OBJECT_DEVICE))
         mesa_logw("wglDXUnregisterObjectNV failed: device=%s hObject=%p "
                   "(the object belongs to another interop device) -> %s",
                   stw_dxinterop_api_name(dev->api), hObject,
                   stw_dxinterop_error_name(ERROR_INVALID_DATA));
      SetLastError(ERROR_INVALID_DATA);
      return FALSE;
   }

   /* 注销：已锁定为 ERROR_BUSY；否则解除 GL 名字上的绑定，放掉 pipe 资源、
    * 内存对象与 D3D 引用。GL 名字本身由应用删除。 */
   {
      struct stw_dxinterop_reg *reg = stw_dxinterop_reg_of(object);

      if (reg->locked) {
         if (stw_dxinterop_reason_first(STW_DXINTEROP_REASON_BUSY))
            mesa_logw("wglDXUnregisterObjectNV failed: device=%s object=%p "
                      "name=%u type=%s (%s) -> %s",
                      stw_dxinterop_api_name(dev->api), hObject,
                      (unsigned)reg->name,
                      stw_dxinterop_gl_type_name(reg->gl_type),
                      stw_dxinterop_reason_name(STW_DXINTEROP_REASON_BUSY),
                      stw_dxinterop_error_name(ERROR_BUSY));
         SetLastError(ERROR_BUSY);
         return FALSE;
      }

      /* 没有当前上下文时解不了 GL 名字上的绑定：规范不定义这种调用，前端仍
       * 放掉资源并写一行警告。 */
      if (stw_dxinterop_gl_context() == NULL)
         mesa_logw("wglDXUnregisterObjectNV: device=%s object=%p name=%u "
                   "(no GL context is current; the GL binding is left as it "
                   "is and the resource is released)",
                   stw_dxinterop_api_name(dev->api), hObject,
                   (unsigned)reg->name);

      stw_dxinterop_release_object(dev, object, true);
   }

   return TRUE;
}

WINGDIAPI BOOL APIENTRY
wglDXObjectAccessNV(HANDLE hObject, GLenum access)
{
   enum stw_dxinterop_access decoded_access;

   if (!stw_dxinterop_object_valid(hObject)) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_OBJECT_HANDLE))
         mesa_logw("wglDXObjectAccessNV failed: hObject=%p (not a registered "
                   "interop object) -> %s",
                   hObject, stw_dxinterop_error_name(ERROR_INVALID_DATA));
      SetLastError(ERROR_INVALID_DATA);
      return FALSE;
   }

   if (!stw_dxinterop_access_decode(access, &decoded_access)) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_ACCESS))
         mesa_logw("wglDXObjectAccessNV failed: object=%p access=0x%X (access is "
                   "not one of the three WGL_ACCESS_* values) -> %s",
                   hObject, (unsigned)access,
                   stw_dxinterop_error_name(ERROR_INVALID_DATA));
      SetLastError(ERROR_INVALID_DATA);
      return FALSE;
   }

   /* 规范第 302～303 行：只在未锁定时可改，只影响之后的锁定。 */
   {
      struct stw_dxinterop_reg *reg = stw_dxinterop_reg_of(
         (struct stw_dxinterop_object *)hObject);

      if (reg->locked) {
         if (stw_dxinterop_reason_first(STW_DXINTEROP_REASON_BUSY))
            mesa_logw("wglDXObjectAccessNV failed: object=%p name=%u type=%s "
                      "access=%s (the object is locked; change the access mode "
                      "after unlocking it) -> %s",
                      hObject, (unsigned)reg->name,
                      stw_dxinterop_gl_type_name(reg->gl_type),
                      stw_dxinterop_access_name(decoded_access),
                      stw_dxinterop_error_name(ERROR_BUSY));
         SetLastError(ERROR_BUSY);
         return FALSE;
      }

      reg->access = decoded_access;
   }

   return TRUE;
}

WINGDIAPI BOOL APIENTRY
wglDXLockObjectsNV(HANDLE hDevice, GLint count, HANDLE *hObjects)
{
   struct stw_dxinterop_device *dev = (struct stw_dxinterop_device *)hDevice;
   struct stw_dxinterop_lock_item *items;
   struct stw_dxinterop_lock_result result;
   struct gl_context *gl_ctx;
   enum stw_dxinterop_reason sync_reason;
   char detail[256];

   if (!stw_dxinterop_device_valid(hDevice)) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_DEVICE_HANDLE))
         mesa_logw("wglDXLockObjectsNV failed: hDevice=%p (no such interop "
                   "device) -> %s",
                   hDevice, stw_dxinterop_error_name(ERROR_INVALID_DATA));
      SetLastError(ERROR_INVALID_DATA);
      return FALSE;
   }

   /* 没有对象要锁：按成功返回。规范没有定义 count 为 0 的结果。 */
   if (count <= 0)
      return TRUE;

   if (hObjects == NULL) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_OBJECT_HANDLE))
         mesa_logw("wglDXLockObjectsNV failed: device=%s count=%d hObjects=NULL "
                   "(the array must hold %d handles) -> %s",
                   stw_dxinterop_api_name(dev->api), (int)count, (int)count,
                   stw_dxinterop_error_name(ERROR_INVALID_DATA));
      SetLastError(ERROR_INVALID_DATA);
      return FALSE;
   }

   /* 锁定的方向 GL 要读写资源，两侧的同步都排在当前的 GL 命令流上：没有当前
    * 上下文就没有可以等待的一侧。 */
   gl_ctx = stw_dxinterop_gl_context();
   if (gl_ctx == NULL) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_NO_CONTEXT))
         mesa_logw("wglDXLockObjectsNV failed: device=%s count=%d (no GL context "
                   "is current on the calling thread) -> %s",
                   stw_dxinterop_api_name(dev->api), (int)count,
                   stw_dxinterop_error_name(ERROR_INVALID_HANDLE));
      SetLastError(ERROR_INVALID_HANDLE);
      return FALSE;
   }

   items = calloc((size_t)count, sizeof(*items));
   if (items == NULL) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_ALLOC))
         mesa_logw("wglDXLockObjectsNV failed: device=%s count=%d allocate %zu "
                   "bytes -> %s",
                   stw_dxinterop_api_name(dev->api), (int)count,
                   (size_t)count * sizeof(*items),
                   stw_dxinterop_error_name(ERROR_NOT_ENOUGH_MEMORY));
      SetLastError(ERROR_NOT_ENOUGH_MEMORY);
      return FALSE;
   }

   /* 先核整组的状态，再排同步：任何一项不成立时一个对象也不锁。 */
   stw_dxinterop_lock();
   for (GLint i = 0; i < count; i++) {
      struct stw_dxinterop_object *object =
         (struct stw_dxinterop_object *)hObjects[i];

      items[i].valid = object != NULL &&
                       object->magic == STW_DXINTEROP_OBJECT_MAGIC &&
                       stw_dxinterop_object_known_locked(object);
      items[i].same_device =
         items[i].valid && stw_dxinterop_device_owns_object_locked(dev, object);
      items[i].locked =
         items[i].same_device && stw_dxinterop_reg_of(object)->locked;
   }
   stw_dxinterop_unlock();

   if (!stw_dxinterop_lock_group(STW_DXINTEROP_LOCK, items, (unsigned)count,
                                 &result)) {
      stw_dxinterop_log_group_refusal("wglDXLockObjectsNV", dev, count, hObjects,
                                      &result);
      SetLastError(result.error);
      free(items);
      return FALSE;
   }

   /* 副本路线：先把原资源复制到副本，复制排在推栅栏点之前，GL 开始读写时副本
    * 已是原资源的内容。 */
   {
      unsigned failed = 0;
      enum stw_dxinterop_reason copy_reason = STW_DXINTEROP_REASON_NONE;
      char copy_detail[256];

      if (!stw_dxinterop_copy_group(dev, count, hObjects, STW_DXINTEROP_LOCK,
                                    &failed, &copy_reason, copy_detail,
                                    sizeof(copy_detail))) {
         struct stw_dxinterop_reg *reg = stw_dxinterop_reg_of(
            (struct stw_dxinterop_object *)hObjects[failed]);

         if (stw_dxinterop_reason_first(copy_reason))
            mesa_logw("wglDXLockObjectsNV failed: device=%s count=%d "
                      "objects[%u]=%p name=%u type=%s access=%s path=copy "
                      "(%s) -> %s",
                      stw_dxinterop_api_name(dev->api), (int)count, failed,
                      hObjects[failed], (unsigned)reg->name,
                      stw_dxinterop_gl_type_name(reg->gl_type),
                      stw_dxinterop_access_name(reg->access), copy_detail,
                      stw_dxinterop_error_name(
                         stw_dxinterop_reason_error(copy_reason)));
         SetLastError(stw_dxinterop_reason_error(copy_reason));
         free(items);
         return FALSE;
      }
   }

   /* 暂存路线：CPU 先把 D3D 一侧的内容搬进 GL 存储。这一步排在同步之前：Map
    * 等到 CopyResource 完成才返回，因此返回时 GL 存储已是原资源的内容。搬运前
    * 自己等 GL 完成，GL 存储可以整份换掉。 */
   {
      unsigned failed = 0;
      enum stw_dxinterop_reason staging_reason = STW_DXINTEROP_REASON_NONE;
      char staging_detail[256];

      if (!stw_dxinterop_staging_group(dev, gl_ctx, count, hObjects,
                                       STW_DXINTEROP_LOCK, &failed,
                                       &staging_reason, staging_detail,
                                       sizeof(staging_detail))) {
         struct stw_dxinterop_reg *reg = stw_dxinterop_reg_of(
            (struct stw_dxinterop_object *)hObjects[failed]);

         if (stw_dxinterop_reason_first(staging_reason))
            mesa_logw("wglDXLockObjectsNV failed: device=%s count=%d "
                      "objects[%u]=%p name=%u type=%s access=%s path=staging "
                      "(%s) -> %s",
                      stw_dxinterop_api_name(dev->api), (int)count, failed,
                      hObjects[failed], (unsigned)reg->name,
                      stw_dxinterop_gl_type_name(reg->gl_type),
                      stw_dxinterop_access_name(reg->access), staging_detail,
                      stw_dxinterop_error_name(
                         stw_dxinterop_reason_error(staging_reason)));
         SetLastError(stw_dxinterop_reason_error(staging_reason));
         free(items);
         return FALSE;
      }
   }

   /* 一组对象共用一次同步：一个栅栏点或一次事件查询。 */
   if (!stw_dxinterop_sync_lock(dev, gl_ctx, (int)count, &sync_reason, detail,
                                sizeof(detail))) {
      if (stw_dxinterop_reason_first(sync_reason))
         mesa_logw("wglDXLockObjectsNV failed: device=%s count=%d objects[0]=%p "
                   "(%s) -> %s",
                   stw_dxinterop_api_name(dev->api), (int)count, hObjects[0],
                   detail,
                   stw_dxinterop_error_name(
                      stw_dxinterop_reason_error(sync_reason)));
      SetLastError(stw_dxinterop_reason_error(sync_reason));
      free(items);
      return FALSE;
   }

   /* 同步成功之后才改状态：同步失败时整组保持原状。 */
   stw_dxinterop_lock();
   for (GLint i = 0; i < count; i++) {
      stw_dxinterop_reg_of((struct stw_dxinterop_object *)hObjects[i])->locked =
         items[i].locked;
   }
   stw_dxinterop_unlock();

   free(items);
   return TRUE;
}

WINGDIAPI BOOL APIENTRY
wglDXUnlockObjectsNV(HANDLE hDevice, GLint count, HANDLE *hObjects)
{
   struct stw_dxinterop_device *dev = (struct stw_dxinterop_device *)hDevice;
   struct stw_dxinterop_lock_item *items;
   struct stw_dxinterop_lock_result result;
   struct gl_context *gl_ctx;
   enum stw_dxinterop_reason sync_reason;
   char detail[256];

   if (!stw_dxinterop_device_valid(hDevice)) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_DEVICE_HANDLE))
         mesa_logw("wglDXUnlockObjectsNV failed: hDevice=%p (no such interop "
                   "device) -> %s",
                   hDevice, stw_dxinterop_error_name(ERROR_INVALID_DATA));
      SetLastError(ERROR_INVALID_DATA);
      return FALSE;
   }

   if (count <= 0)
      return TRUE;

   if (hObjects == NULL) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_OBJECT_HANDLE))
         mesa_logw("wglDXUnlockObjectsNV failed: device=%s count=%d hObjects=NULL "
                   "(the array must hold %d handles) -> %s",
                   stw_dxinterop_api_name(dev->api), (int)count, (int)count,
                   stw_dxinterop_error_name(ERROR_INVALID_DATA));
      SetLastError(ERROR_INVALID_DATA);
      return FALSE;
   }

   /* 解锁时要等 GL 此前的写入提交，同样需要当前的 GL 上下文。 */
   gl_ctx = stw_dxinterop_gl_context();
   if (gl_ctx == NULL) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_NO_CONTEXT))
         mesa_logw("wglDXUnlockObjectsNV failed: device=%s count=%d (no GL context "
                   "is current on the calling thread) -> %s",
                   stw_dxinterop_api_name(dev->api), (int)count,
                   stw_dxinterop_error_name(ERROR_INVALID_HANDLE));
      SetLastError(ERROR_INVALID_HANDLE);
      return FALSE;
   }

   items = calloc((size_t)count, sizeof(*items));
   if (items == NULL) {
      if (stw_dxinterop_failure_first(STW_DXINTEROP_FAILURE_ALLOC))
         mesa_logw("wglDXUnlockObjectsNV failed: device=%s count=%d allocate %zu "
                   "bytes -> %s",
                   stw_dxinterop_api_name(dev->api), (int)count,
                   (size_t)count * sizeof(*items),
                   stw_dxinterop_error_name(ERROR_NOT_ENOUGH_MEMORY));
      SetLastError(ERROR_NOT_ENOUGH_MEMORY);
      return FALSE;
   }

   stw_dxinterop_lock();
   for (GLint i = 0; i < count; i++) {
      struct stw_dxinterop_object *object =
         (struct stw_dxinterop_object *)hObjects[i];

      items[i].valid = object != NULL &&
                       object->magic == STW_DXINTEROP_OBJECT_MAGIC &&
                       stw_dxinterop_object_known_locked(object);
      items[i].same_device =
         items[i].valid && stw_dxinterop_device_owns_object_locked(dev, object);
      items[i].locked =
         items[i].same_device && stw_dxinterop_reg_of(object)->locked;
   }
   stw_dxinterop_unlock();

   if (!stw_dxinterop_lock_group(STW_DXINTEROP_UNLOCK, items, (unsigned)count,
                                 &result)) {
      stw_dxinterop_log_group_refusal("wglDXUnlockObjectsNV", dev, count, hObjects,
                                      &result);
      SetLastError(result.error);
      free(items);
      return FALSE;
   }

   if (!stw_dxinterop_sync_unlock(dev, gl_ctx, (int)count, &sync_reason, detail,
                                  sizeof(detail))) {
      if (stw_dxinterop_reason_first(sync_reason))
         mesa_logw("wglDXUnlockObjectsNV failed: device=%s count=%d objects[0]=%p "
                   "(%s) -> %s",
                   stw_dxinterop_api_name(dev->api), (int)count, hObjects[0],
                   detail,
                   stw_dxinterop_error_name(
                      stw_dxinterop_reason_error(sync_reason)));
      SetLastError(stw_dxinterop_reason_error(sync_reason));
      free(items);
      return FALSE;
   }

   /* 暂存路线：等 GL 此前的写入完成，读回 GL 存储的内容，写进写暂存并复制回
    * 原资源。这一步排在同步之后：共享栅栏路线下 GL 的信号已经推上去，本函数
    * 自己再等一道 CPU 栅栏，保证读回的是 GPU 已写完的内容。失败时对象仍算锁
    * 定，应用可以再解锁一次。 */
   {
      unsigned failed = 0;
      enum stw_dxinterop_reason staging_reason = STW_DXINTEROP_REASON_NONE;
      char staging_detail[256];

      if (!stw_dxinterop_staging_group(dev, gl_ctx, count, hObjects,
                                       STW_DXINTEROP_UNLOCK, &failed,
                                       &staging_reason, staging_detail,
                                       sizeof(staging_detail))) {
         struct stw_dxinterop_reg *reg = stw_dxinterop_reg_of(
            (struct stw_dxinterop_object *)hObjects[failed]);

         if (stw_dxinterop_reason_first(staging_reason))
            mesa_logw("wglDXUnlockObjectsNV failed: device=%s count=%d "
                      "objects[%u]=%p name=%u type=%s access=%s path=staging "
                      "(%s) -> %s",
                      stw_dxinterop_api_name(dev->api), (int)count, failed,
                      hObjects[failed], (unsigned)reg->name,
                      stw_dxinterop_gl_type_name(reg->gl_type),
                      stw_dxinterop_access_name(reg->access), staging_detail,
                      stw_dxinterop_error_name(
                         stw_dxinterop_reason_error(staging_reason)));
         SetLastError(stw_dxinterop_reason_error(staging_reason));
         free(items);
         return FALSE;
      }
   }

   /* 副本路线：等 GL 的点之后才把副本复制回原资源，D3D 接着用时原资源已是 GL
    * 写入的内容。失败时对象仍算锁定，应用可以再解锁一次。 */
   {
      unsigned failed = 0;
      enum stw_dxinterop_reason copy_reason = STW_DXINTEROP_REASON_NONE;
      char copy_detail[256];

      if (!stw_dxinterop_copy_group(dev, count, hObjects, STW_DXINTEROP_UNLOCK,
                                    &failed, &copy_reason, copy_detail,
                                    sizeof(copy_detail))) {
         struct stw_dxinterop_reg *reg = stw_dxinterop_reg_of(
            (struct stw_dxinterop_object *)hObjects[failed]);

         if (stw_dxinterop_reason_first(copy_reason))
            mesa_logw("wglDXUnlockObjectsNV failed: device=%s count=%d "
                      "objects[%u]=%p name=%u type=%s access=%s path=copy "
                      "(%s) -> %s",
                      stw_dxinterop_api_name(dev->api), (int)count, failed,
                      hObjects[failed], (unsigned)reg->name,
                      stw_dxinterop_gl_type_name(reg->gl_type),
                      stw_dxinterop_access_name(reg->access), copy_detail,
                      stw_dxinterop_error_name(
                         stw_dxinterop_reason_error(copy_reason)));
         SetLastError(stw_dxinterop_reason_error(copy_reason));
         free(items);
         return FALSE;
      }
   }

   stw_dxinterop_lock();
   for (GLint i = 0; i < count; i++) {
      stw_dxinterop_reg_of((struct stw_dxinterop_object *)hObjects[i])->locked =
         items[i].locked;
   }
   stw_dxinterop_unlock();

   free(items);
   return TRUE;
}
