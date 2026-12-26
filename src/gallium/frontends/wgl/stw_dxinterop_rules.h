/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：GL-ZINK-DXI

#ifndef STW_DXINTEROP_RULES_H
#define STW_DXINTEROP_RULES_H

/*
 * WGL_NV_DX_interop 的判定函数。
 *
 * 本头只放纯函数与数据表：访问方式的取值、GL 类型与 D3D 资源类型的对应
 * 关系、资源描述到路线的判定、DXGI_FORMAT 与 D3DFORMAT 到 pipe_format 的表、
 * 错误码的名字。入口、对象表与 COM 调用在 stw_ext_dxinterop.c。分开的原因：
 * 判定能在主机单测里逐行核对，不必建 D3D 设备。
 *
 * 对应关系照规范的两张 wgl.objtypes 表逐行抄写：WGL_NV_DX_interop 的表，
 * 以及 WGL_NV_DX_interop2 追加的表。D3D 版本写进资源类型的名字里，因为
 * interop2 把 ID3D10Texture2D 与 ID3D11Texture2D 分行列出，两者的
 * QueryInterface 也不同。
 *
 * 规范的表里没有的组合一律判不过。例如规范的示例代码用
 * GL_TEXTURE_2D_MULTISAMPLE 注册 IDirect3DSurface9，而表里没有这一项，
 * 本实现按表拒绝。
 */

#include <windows.h>

#include <stdbool.h>
#include <stdint.h>

#include <GL/gl.h>
#include <GL/wglext.h>

/* 格式号的原值：DXGI_FORMAT 与 D3DFORMAT 都只取枚举，不含 COM 接口。单测按这
 * 两个头里的名字给输入，与 Format.cpp、D3D9Alloc.h 的对照不靠手抄数字。 */
#include <dxgiformat.h>
#include <d3d9types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 互操作设备所属的 D3D 版本。D3D9 只收 D3D9Ex 设备，见
 * wglDXOpenDeviceNV 的说明。 */
enum stw_dxinterop_api {
   STW_DXINTEROP_API_NONE = 0,
   STW_DXINTEROP_API_D3D11,
   STW_DXINTEROP_API_D3D10,
   STW_DXINTEROP_API_D3D9EX,
};

/* 注册时可以接受的 D3D 资源类型。每一种对应一个 COM 接口，名字即接口名，
 * 用于日志与错误信息。 */
enum stw_dxinterop_dx_kind {
   STW_DXINTEROP_DX_UNKNOWN = 0,

   STW_DXINTEROP_DX_D3D9_SURFACE,
   STW_DXINTEROP_DX_D3D9_TEXTURE,
   STW_DXINTEROP_DX_D3D9_CUBE_TEXTURE,
   STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE,
   STW_DXINTEROP_DX_D3D9_VERTEX_BUFFER,
   STW_DXINTEROP_DX_D3D9_INDEX_BUFFER,

   STW_DXINTEROP_DX_D3D10_TEXTURE1D,
   STW_DXINTEROP_DX_D3D10_TEXTURE2D,
   STW_DXINTEROP_DX_D3D10_TEXTURE3D,
   STW_DXINTEROP_DX_D3D10_BUFFER,

   STW_DXINTEROP_DX_D3D11_TEXTURE1D,
   STW_DXINTEROP_DX_D3D11_TEXTURE2D,
   STW_DXINTEROP_DX_D3D11_TEXTURE3D,
   STW_DXINTEROP_DX_D3D11_BUFFER,
};

/* 注册与改访问方式时 <access> 的取值。 */
enum stw_dxinterop_access {
   STW_DXINTEROP_ACCESS_NONE = 0,
   STW_DXINTEROP_ACCESS_READ_ONLY,
   STW_DXINTEROP_ACCESS_READ_WRITE,
   STW_DXINTEROP_ACCESS_WRITE_DISCARD,
};

/* 判定用的描述字段取值。本头不包含 d3d11.h（单测只编判定，不建 D3D 设备），
 * 这几项按 SDK 的原值写；stw_ext_dxinterop.c 用 static_assert 与
 * D3D11_RESOURCE_MISC_*、D3D11_USAGE_DEFAULT、D3DPOOL_DEFAULT 对齐，SDK 的
 * 值变了会当场编不过。D3DFORMAT 的取值直接取 d3d9types.h 的枚举。 */
#define STW_DXINTEROP_MISC_SHARED             0x00000002u /* D3D11_RESOURCE_MISC_SHARED */
#define STW_DXINTEROP_MISC_TEXTURECUBE        0x00000004u /* D3D11_RESOURCE_MISC_TEXTURECUBE */
#define STW_DXINTEROP_MISC_SHARED_KEYEDMUTEX  0x00000100u /* D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX */
#define STW_DXINTEROP_MISC_SHARED_NTHANDLE    0x00000800u /* D3D11_RESOURCE_MISC_SHARED_NTHANDLE */
#define STW_DXINTEROP_USAGE_DEFAULT           0u          /* D3D11_USAGE_DEFAULT */
#define STW_DXINTEROP_USAGE_STAGING           3u          /* D3D11_USAGE_STAGING */
#define STW_DXINTEROP_D3DUSAGE_RENDERTARGET   0x00000001u /* D3DUSAGE_RENDERTARGET */
#define STW_DXINTEROP_D3DUSAGE_DEPTHSTENCIL   0x00000002u /* D3DUSAGE_DEPTHSTENCIL */
#define STW_DXINTEROP_POOL_DEFAULT            0u          /* D3DPOOL_DEFAULT */
#define STW_DXINTEROP_CPU_ACCESS_READ         0x00020000u /* D3D11_CPU_ACCESS_READ */
#define STW_DXINTEROP_CPU_ACCESS_WRITE        0x00010000u /* D3D11_CPU_ACCESS_WRITE */

/* 绑定标志。只列判定与已导入 resource 的 bind 位用到的三项，值同
 * D3D11_BIND_SHADER_RESOURCE、D3D11_BIND_RENDER_TARGET 与
 * D3D11_BIND_DEPTH_STENCIL。 */
#define STW_DXINTEROP_BIND_SHADER_RESOURCE    0x00000008u
#define STW_DXINTEROP_BIND_RENDER_TARGET      0x00000020u
#define STW_DXINTEROP_BIND_DEPTH_STENCIL      0x00000040u

/* 注册时判出的资源路线。 */
enum stw_dxinterop_route {
   STW_DXINTEROP_ROUTE_NONE = 0,
   /* 应用交来的资源直接导入：D3D11 二维纹理的 NT 句柄或全局句柄，
    * D3D9Ex 资源经 wglDXSetResourceShareHandleNV 交来的全局句柄。 */
   STW_DXINTEROP_ROUTE_ZERO_COPY,
   /* 前端在同一台设备上建同描述的副本，锁定与解锁时两侧各复制一次。 */
   STW_DXINTEROP_ROUTE_COPY,
   /* 资源放在 GL 自己的存储里，锁定与解锁时经暂存资源在 CPU 上搬运。 */
   STW_DXINTEROP_ROUTE_STAGING,
   STW_DXINTEROP_ROUTE_COUNT,
};

/* 零拷贝路线取哪一种句柄。NT 句柄由前端取、导入后关闭自己取的那一份；全局
 * 句柄不持引用、不能关闭也不能复制。 */
enum stw_dxinterop_handle {
   STW_DXINTEROP_HANDLE_NONE = 0,
   STW_DXINTEROP_HANDLE_NT,
   STW_DXINTEROP_HANDLE_KMT,
   STW_DXINTEROP_HANDLE_COUNT,
};

/* 拒绝的原因，或者路线本身可用。判定按固定次序给
 * 出第一项不成立的，次序改变会让同一份资源在不同版本里落到不同的路线。 */
enum stw_dxinterop_reason {
   STW_DXINTEROP_REASON_NONE = 0,
   /* 进入拒绝的判定项 */
   STW_DXINTEROP_REASON_ACCESS,   /* <access> 不是三个取值之一 */
   STW_DXINTEROP_REASON_KIND,     /* 资源维度为 D3D11_RESOURCE_DIMENSION_UNKNOWN */
   STW_DXINTEROP_REASON_GL_TYPE,  /* GL 类型与资源类型不在 wgl.objtypes 的同一行上 */
   STW_DXINTEROP_REASON_API,      /* 资源不是这台设备所属的 D3D 版本建的 */
   STW_DXINTEROP_REASON_FORMAT,   /* 格式没有对应的 pipe_format */
   STW_DXINTEROP_REASON_SHAPE,    /* GL 目标与资源描述的级数、层数或立方体位不一致 */
   STW_DXINTEROP_REASON_SAMPLES,  /* 多重采样的资源不能共享 */
   STW_DXINTEROP_REASON_USAGE,    /* D3D11 的 Usage 不是 D3D11_USAGE_DEFAULT */
   STW_DXINTEROP_REASON_POOL,     /* D3D9 的 Pool 不是 D3DPOOL_DEFAULT */
   STW_DXINTEROP_REASON_LOCKABLE, /* D3D9 的表面可锁定 */
   STW_DXINTEROP_REASON_BUSY,     /* 对象已锁定 */
   STW_DXINTEROP_REASON_ROUTE,    /* 三条路线都不适用于这个资源 */
   /* 副本路线的判定项 */
   STW_DXINTEROP_REASON_DEPTH,           /* 深度模板资源不能共享 */
   STW_DXINTEROP_REASON_COPY_COMBINATION, /* StretchRect 的允许表里没有这个表面组合 */
   STW_DXINTEROP_REASON_CAPS_FAILED,     /* D3D9 的 D3DCAPS9 取不到，或没有纹理位 */
   STW_DXINTEROP_REASON_COPY_CREATE,     /* 同描述的副本无法创建 */
   STW_DXINTEROP_REASON_COPY_D3D,        /* 原资源与副本之间的复制失败 */
   /* 暂存路线的判定项与失败 */
   STW_DXINTEROP_REASON_STAGING_LOCKABLE, /* D3D9 资源锁不住，无法在 CPU 上搬运 */
   STW_DXINTEROP_REASON_STAGING_CREATE,   /* GL 一侧的存储无法创建 */
   STW_DXINTEROP_REASON_STAGING_D3D,      /* 暂存路线上的 D3D 调用失败 */
   STW_DXINTEROP_REASON_STAGING_GL,       /* 暂存路线上的 GL 传输失败 */
   /* 入口一侧的失败 */
   STW_DXINTEROP_REASON_D3D,      /* 取描述或取句柄的 D3D 调用失败 */
   STW_DXINTEROP_REASON_IMPORT,   /* 经 zink 导入失败 */
   STW_DXINTEROP_REASON_GL_NAME,  /* GL 名字查不到、目标不符或已是不变存储 */
   /* 解锁与同步路线的失败 */
   STW_DXINTEROP_REASON_NOT_LOCKED,   /* 解锁时对象未锁定 */
   STW_DXINTEROP_REASON_SYNC_PATH,    /* 设备没有可用的同步路线 */
   STW_DXINTEROP_REASON_SYNC_POINT,   /* 共享栅栏的点值用尽 */
   STW_DXINTEROP_REASON_SYNC_TIMEOUT, /* 事件查询在时限内没有完成 */
   STW_DXINTEROP_REASON_SYNC_D3D,     /* 同步路线上的 D3D 调用失败 */
   STW_DXINTEROP_REASON_SYNC_GL,      /* 同步路线上的 GL 调用失败 */
   STW_DXINTEROP_REASON_COUNT,
};

/* 对应表中的一行属于哪张 objtypes 表。单测按表逐行核对。 */
#define STW_DXINTEROP_OBJTYPE_TABLE_INTEROP   0
#define STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2  1

struct stw_dxinterop_objtype_row {
   unsigned table;
   GLenum gl_type;
   enum stw_dxinterop_dx_kind dx_kind;
};

/* 两张表逐行合并，一行是表里的一个格子（一个 GL 类型与一个 D3D 资源类型
 * 的组合）。 */
static const struct stw_dxinterop_objtype_row stw_dxinterop_objtypes[] = {
   /* WGL_NV_DX_interop 的 wgl.objtypes 表 */
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP, GL_TEXTURE_2D,
     STW_DXINTEROP_DX_D3D9_SURFACE },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP, GL_TEXTURE_2D,
     STW_DXINTEROP_DX_D3D9_TEXTURE },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP, GL_TEXTURE_3D,
     STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP, GL_TEXTURE_CUBE_MAP,
     STW_DXINTEROP_DX_D3D9_CUBE_TEXTURE },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP, GL_TEXTURE_RECTANGLE,
     STW_DXINTEROP_DX_D3D9_SURFACE },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP, GL_TEXTURE_RECTANGLE,
     STW_DXINTEROP_DX_D3D9_TEXTURE },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP, GL_RENDERBUFFER,
     STW_DXINTEROP_DX_D3D9_SURFACE },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP, GL_NONE,
     STW_DXINTEROP_DX_D3D9_INDEX_BUFFER },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP, GL_NONE,
     STW_DXINTEROP_DX_D3D9_VERTEX_BUFFER },

   /* WGL_NV_DX_interop2 追加的 wgl.objtypes 表 */
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_1D,
     STW_DXINTEROP_DX_D3D10_TEXTURE1D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_1D,
     STW_DXINTEROP_DX_D3D11_TEXTURE1D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_1D_ARRAY,
     STW_DXINTEROP_DX_D3D10_TEXTURE1D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_1D_ARRAY,
     STW_DXINTEROP_DX_D3D11_TEXTURE1D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_2D,
     STW_DXINTEROP_DX_D3D10_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_2D,
     STW_DXINTEROP_DX_D3D11_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_2D_ARRAY,
     STW_DXINTEROP_DX_D3D10_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_2D_ARRAY,
     STW_DXINTEROP_DX_D3D11_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_3D,
     STW_DXINTEROP_DX_D3D10_TEXTURE3D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_3D,
     STW_DXINTEROP_DX_D3D11_TEXTURE3D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_CUBE_MAP,
     STW_DXINTEROP_DX_D3D10_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_CUBE_MAP,
     STW_DXINTEROP_DX_D3D11_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_RECTANGLE,
     STW_DXINTEROP_DX_D3D10_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_RECTANGLE,
     STW_DXINTEROP_DX_D3D11_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_RENDERBUFFER,
     STW_DXINTEROP_DX_D3D10_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_RENDERBUFFER,
     STW_DXINTEROP_DX_D3D11_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_NONE,
     STW_DXINTEROP_DX_D3D10_BUFFER },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_NONE,
     STW_DXINTEROP_DX_D3D11_BUFFER },
};

#define STW_DXINTEROP_OBJTYPE_ROW_COUNT \
   ((unsigned)(sizeof(stw_dxinterop_objtypes) / sizeof(stw_dxinterop_objtypes[0])))

/* 返回对应表的行数。 */
static inline unsigned
stw_dxinterop_objtype_row_count(void)
{
   return STW_DXINTEROP_OBJTYPE_ROW_COUNT;
}

/* 按序号取一行，供单测逐行核对。序号越界时返回 false。 */
static inline bool
stw_dxinterop_objtype_row(unsigned index, unsigned *table, GLenum *gl_type,
                          enum stw_dxinterop_dx_kind *dx_kind)
{
   if (index >= STW_DXINTEROP_OBJTYPE_ROW_COUNT)
      return false;

   *table = stw_dxinterop_objtypes[index].table;
   *gl_type = stw_dxinterop_objtypes[index].gl_type;
   *dx_kind = stw_dxinterop_objtypes[index].dx_kind;
   return true;
}

/* 把 <access> 换成取值。不是规范的三个取值之一时返回 false，此时不写 *out。 */
static inline bool
stw_dxinterop_access_decode(GLenum access, enum stw_dxinterop_access *out)
{
   switch (access) {
   case WGL_ACCESS_READ_ONLY_NV:
      *out = STW_DXINTEROP_ACCESS_READ_ONLY;
      return true;
   case WGL_ACCESS_READ_WRITE_NV:
      *out = STW_DXINTEROP_ACCESS_READ_WRITE;
      return true;
   case WGL_ACCESS_WRITE_DISCARD_NV:
      *out = STW_DXINTEROP_ACCESS_WRITE_DISCARD;
      return true;
   default:
      return false;
   }
}

static inline const char *
stw_dxinterop_access_name(enum stw_dxinterop_access access)
{
   switch (access) {
   case STW_DXINTEROP_ACCESS_NONE:
      return "none";
   case STW_DXINTEROP_ACCESS_READ_ONLY:
      return "WGL_ACCESS_READ_ONLY_NV";
   case STW_DXINTEROP_ACCESS_READ_WRITE:
      return "WGL_ACCESS_READ_WRITE_NV";
   case STW_DXINTEROP_ACCESS_WRITE_DISCARD:
      return "WGL_ACCESS_WRITE_DISCARD_NV";
   }

   return "unknown";
}

/* GL 类型的名字。对应表里没有的类型返回 NULL。 */
static inline const char *
stw_dxinterop_gl_type_name(GLenum gl_type)
{
   switch (gl_type) {
   case GL_NONE:
      return "GL_NONE";
   case GL_TEXTURE_1D:
      return "GL_TEXTURE_1D";
   case GL_TEXTURE_1D_ARRAY:
      return "GL_TEXTURE_1D_ARRAY";
   case GL_TEXTURE_2D:
      return "GL_TEXTURE_2D";
   case GL_TEXTURE_2D_ARRAY:
      return "GL_TEXTURE_2D_ARRAY";
   case GL_TEXTURE_3D:
      return "GL_TEXTURE_3D";
   case GL_TEXTURE_CUBE_MAP:
      return "GL_TEXTURE_CUBE_MAP";
   case GL_TEXTURE_RECTANGLE:
      return "GL_TEXTURE_RECTANGLE";
   case GL_RENDERBUFFER:
      return "GL_RENDERBUFFER";
   default:
      return NULL;
   }
}

/* D3D 资源类型的中文名字即接口名。 */
static inline const char *
stw_dxinterop_dx_kind_name(enum stw_dxinterop_dx_kind kind)
{
   switch (kind) {
   case STW_DXINTEROP_DX_UNKNOWN:
      return "unknown";
   case STW_DXINTEROP_DX_D3D9_SURFACE:
      return "IDirect3DSurface9";
   case STW_DXINTEROP_DX_D3D9_TEXTURE:
      return "IDirect3DTexture9";
   case STW_DXINTEROP_DX_D3D9_CUBE_TEXTURE:
      return "IDirect3DCubeTexture9";
   case STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE:
      return "IDirect3DVolumeTexture9";
   case STW_DXINTEROP_DX_D3D9_VERTEX_BUFFER:
      return "IDirect3DVertexBuffer9";
   case STW_DXINTEROP_DX_D3D9_INDEX_BUFFER:
      return "IDirect3DIndexBuffer9";
   case STW_DXINTEROP_DX_D3D10_TEXTURE1D:
      return "ID3D10Texture1D";
   case STW_DXINTEROP_DX_D3D10_TEXTURE2D:
      return "ID3D10Texture2D";
   case STW_DXINTEROP_DX_D3D10_TEXTURE3D:
      return "ID3D10Texture3D";
   case STW_DXINTEROP_DX_D3D10_BUFFER:
      return "ID3D10Buffer";
   case STW_DXINTEROP_DX_D3D11_TEXTURE1D:
      return "ID3D11Texture1D";
   case STW_DXINTEROP_DX_D3D11_TEXTURE2D:
      return "ID3D11Texture2D";
   case STW_DXINTEROP_DX_D3D11_TEXTURE3D:
      return "ID3D11Texture3D";
   case STW_DXINTEROP_DX_D3D11_BUFFER:
      return "ID3D11Buffer";
   }

   return "unknown";
}

/* 资源类型属于哪一版 D3D。注册时用它核对资源由哪一种设备创建。 */
static inline enum stw_dxinterop_api
stw_dxinterop_dx_kind_api(enum stw_dxinterop_dx_kind kind)
{
   switch (kind) {
   case STW_DXINTEROP_DX_D3D9_SURFACE:
   case STW_DXINTEROP_DX_D3D9_TEXTURE:
   case STW_DXINTEROP_DX_D3D9_CUBE_TEXTURE:
   case STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE:
   case STW_DXINTEROP_DX_D3D9_VERTEX_BUFFER:
   case STW_DXINTEROP_DX_D3D9_INDEX_BUFFER:
      return STW_DXINTEROP_API_D3D9EX;
   case STW_DXINTEROP_DX_D3D10_TEXTURE1D:
   case STW_DXINTEROP_DX_D3D10_TEXTURE2D:
   case STW_DXINTEROP_DX_D3D10_TEXTURE3D:
   case STW_DXINTEROP_DX_D3D10_BUFFER:
      return STW_DXINTEROP_API_D3D10;
   case STW_DXINTEROP_DX_D3D11_TEXTURE1D:
   case STW_DXINTEROP_DX_D3D11_TEXTURE2D:
   case STW_DXINTEROP_DX_D3D11_TEXTURE3D:
   case STW_DXINTEROP_DX_D3D11_BUFFER:
      return STW_DXINTEROP_API_D3D11;
   case STW_DXINTEROP_DX_UNKNOWN:
      return STW_DXINTEROP_API_NONE;
   }

   return STW_DXINTEROP_API_NONE;
}

static inline const char *
stw_dxinterop_api_name(enum stw_dxinterop_api api)
{
   switch (api) {
   case STW_DXINTEROP_API_NONE:
      return "none";
   case STW_DXINTEROP_API_D3D11:
      return "D3D11";
   case STW_DXINTEROP_API_D3D10:
      return "D3D10";
   case STW_DXINTEROP_API_D3D9EX:
      return "D3D9Ex";
   }

   return "unknown";
}

/* <gl_type> 是否出现在两张对应表里。 */
static inline bool
stw_dxinterop_objtype_gl_known(GLenum gl_type)
{
   for (unsigned i = 0; i < STW_DXINTEROP_OBJTYPE_ROW_COUNT; i++) {
      if (stw_dxinterop_objtypes[i].gl_type == gl_type)
         return true;
   }

   return false;
}

/* <gl_type> 与 <dx_kind> 是否在对应表的同一行上。 */
static inline bool
stw_dxinterop_objtype_ok(GLenum gl_type, enum stw_dxinterop_dx_kind dx_kind)
{
   if (dx_kind == STW_DXINTEROP_DX_UNKNOWN)
      return false;

   for (unsigned i = 0; i < STW_DXINTEROP_OBJTYPE_ROW_COUNT; i++) {
      if (stw_dxinterop_objtypes[i].gl_type == gl_type &&
          stw_dxinterop_objtypes[i].dx_kind == dx_kind)
         return true;
   }

   return false;
}

/* pipe_format 的取值。判定头不能包含 mesa 的 util 头（单测目标只给了
 * mesa/include 与构建目录的 util/format，取不到 pipe/p_format.h 一类），因此这些
 * 值按 enum pipe_format 的原值写在本头里，名字与 PIPE_FORMAT_* 相同。
 * stw_ext_dxinterop.c 对每一个值做 static_assert 与 PIPE_FORMAT_* 对齐，值抄错
 * 时正式构建当场失败。数值来自构建目录的 util/format/u_format_gen.h。 */
enum stw_dxinterop_format {
   STW_DXINTEROP_FORMAT_NONE = 0,
   STW_DXINTEROP_FORMAT_R32G32B32A32_FLOAT = 24,
   STW_DXINTEROP_FORMAT_R32G32B32A32_UINT = 16,
   STW_DXINTEROP_FORMAT_R32G32B32A32_SINT = 20,
   STW_DXINTEROP_FORMAT_R32G32B32_FLOAT = 23,
   STW_DXINTEROP_FORMAT_R32G32B32_UINT = 15,
   STW_DXINTEROP_FORMAT_R32G32B32_SINT = 19,
   STW_DXINTEROP_FORMAT_R16G16B16A16_UNORM = 60,
   STW_DXINTEROP_FORMAT_R16G16B16A16_UINT = 48,
   STW_DXINTEROP_FORMAT_R16G16B16A16_SNORM = 64,
   STW_DXINTEROP_FORMAT_R16G16B16A16_SINT = 52,
   STW_DXINTEROP_FORMAT_R16G16B16A16_FLOAT = 56,
   STW_DXINTEROP_FORMAT_R32G32_FLOAT = 22,
   STW_DXINTEROP_FORMAT_R32G32_UINT = 14,
   STW_DXINTEROP_FORMAT_R32G32_SINT = 18,
   STW_DXINTEROP_FORMAT_R32_FLOAT = 21,
   STW_DXINTEROP_FORMAT_R32_UINT = 13,
   STW_DXINTEROP_FORMAT_R32_SINT = 17,
   STW_DXINTEROP_FORMAT_R8G8B8A8_UNORM = 84,
   STW_DXINTEROP_FORMAT_R8G8B8A8_UINT = 76,
   STW_DXINTEROP_FORMAT_R8G8B8A8_SNORM = 88,
   STW_DXINTEROP_FORMAT_R8G8B8A8_SINT = 80,
   STW_DXINTEROP_FORMAT_R8G8B8A8_SRGB = 346,
   STW_DXINTEROP_FORMAT_R16G16_UNORM = 58,
   STW_DXINTEROP_FORMAT_R16G16_UINT = 46,
   STW_DXINTEROP_FORMAT_R16G16_SNORM = 62,
   STW_DXINTEROP_FORMAT_R16G16_SINT = 50,
   STW_DXINTEROP_FORMAT_R16G16_FLOAT = 54,
   STW_DXINTEROP_FORMAT_R8G8_UNORM = 82,
   STW_DXINTEROP_FORMAT_R8G8_UINT = 74,
   STW_DXINTEROP_FORMAT_R8G8_SNORM = 86,
   STW_DXINTEROP_FORMAT_R8G8_SINT = 78,
   STW_DXINTEROP_FORMAT_R16_UNORM = 57,
   STW_DXINTEROP_FORMAT_R16_UINT = 45,
   STW_DXINTEROP_FORMAT_R16_SNORM = 61,
   STW_DXINTEROP_FORMAT_R16_SINT = 49,
   STW_DXINTEROP_FORMAT_R16_FLOAT = 53,
   STW_DXINTEROP_FORMAT_R8_UNORM = 81,
   STW_DXINTEROP_FORMAT_R8_UINT = 73,
   STW_DXINTEROP_FORMAT_R8_SNORM = 85,
   STW_DXINTEROP_FORMAT_R8_SINT = 77,
   STW_DXINTEROP_FORMAT_A8_UNORM = 316,
   STW_DXINTEROP_FORMAT_B8G8R8A8_UNORM = 105,
   STW_DXINTEROP_FORMAT_B8G8R8X8_UNORM = 282,
   STW_DXINTEROP_FORMAT_B8G8R8A8_SRGB = 349,
   STW_DXINTEROP_FORMAT_B8G8R8X8_SRGB = 350,
   STW_DXINTEROP_FORMAT_Z16_UNORM = 269,
   STW_DXINTEROP_FORMAT_Z32_FLOAT = 272,
   STW_DXINTEROP_FORMAT_Z24_UNORM_S8_UINT = 273,
   STW_DXINTEROP_FORMAT_Z24X8_UNORM = 277,
   STW_DXINTEROP_FORMAT_Z32_FLOAT_S8X24_UINT = 280,
   STW_DXINTEROP_FORMAT_DXT1_RGBA = 171,
   STW_DXINTEROP_FORMAT_DXT1_SRGBA = 175,
   STW_DXINTEROP_FORMAT_DXT3_RGBA = 172,
   STW_DXINTEROP_FORMAT_DXT3_SRGBA = 176,
   STW_DXINTEROP_FORMAT_DXT5_RGBA = 173,
   STW_DXINTEROP_FORMAT_DXT5_SRGBA = 177,
   STW_DXINTEROP_FORMAT_R8G8_B8G8_422_UNORM = 357,
   STW_DXINTEROP_FORMAT_G8R8_G8B8_422_UNORM = 358,
   STW_DXINTEROP_FORMAT_R9G9B9E5_FLOAT = 367,
   STW_DXINTEROP_FORMAT_R1_UNORM = 368,
   STW_DXINTEROP_FORMAT_R11G11B10_FLOAT = 124,
   STW_DXINTEROP_FORMAT_R10G10B10A2_UNORM = 114,
   STW_DXINTEROP_FORMAT_R10G10B10A2_UINT = 112,
   STW_DXINTEROP_FORMAT_RGTC1_UNORM = 178,
   STW_DXINTEROP_FORMAT_RGTC1_SNORM = 179,
   STW_DXINTEROP_FORMAT_RGTC2_UNORM = 180,
   STW_DXINTEROP_FORMAT_RGTC2_SNORM = 181,
   STW_DXINTEROP_FORMAT_BPTC_RGB_UFLOAT = 199,
   STW_DXINTEROP_FORMAT_BPTC_RGB_FLOAT = 198,
   STW_DXINTEROP_FORMAT_BPTC_RGBA_UNORM = 197,
   STW_DXINTEROP_FORMAT_BPTC_SRGBA = 200,
   STW_DXINTEROP_FORMAT_B5G6R5_UNORM = 309,
   STW_DXINTEROP_FORMAT_B5G5R5A1_UNORM = 297,
   STW_DXINTEROP_FORMAT_B4G4R4A4_UNORM = 304,
};

/* 一份 D3D 资源的描述，判定只读这些字段。入口按设备种类从 COM 接口的描述结构
 * 抄进来，单测直接填这一份，两边不共享 COM 调用。 */
struct stw_dxinterop_desc {
   enum stw_dxinterop_api api;
   enum stw_dxinterop_dx_kind kind;

   /* DXGI_FORMAT（D3D10/11）或 D3DFORMAT（D3D9）。 */
   unsigned format;

   unsigned width;
   unsigned height;
   /* 三维纹理的层数；其余资源为 1。 */
   unsigned depth;
   /* D3D10/11 的 ArraySize；D3D9 与缓冲为 1。立方体纹理为 6。 */
   unsigned array_size;
   unsigned mip_levels;
   unsigned sample_count;

   /* D3D11 与 D3D10 的 BindFlags 与 MiscFlags。 */
   unsigned bind_flags;
   unsigned misc_flags;
   /* D3D11 与 D3D10 的 Usage；D3D9 的 Usage（D3DUSAGE_*）。 */
   unsigned usage;
   /* D3D9 的 Pool；D3D10/11 恒为 STW_DXINTEROP_POOL_DEFAULT。 */
   unsigned pool;

   /* D3D9 的表面是否可锁定：Pool 不是 D3DPOOL_DEFAULT，或 Usage 带
    * D3DUSAGE_DYNAMIC 一类可锁定位。 */
   bool lockable;
   /* 资源经 wglDXSetResourceShareHandleNV 交过全局句柄（只对 D3D9 有意义）。 */
   bool has_share_handle;
};

/* 判定的结果。route 为 NONE 或 reason 不为 NONE 时注册要拒绝，error 是要交给
 * GetLastError 的错误码。levels 是纹理的级数，绑定 GL 名字时按它设为不变存储
 * 的级数。 */
struct stw_dxinterop_route_plan {
   enum stw_dxinterop_route route;
   enum stw_dxinterop_handle handle;
   enum stw_dxinterop_format format;
   enum stw_dxinterop_reason reason;
   DWORD error;
   unsigned levels;
};

static inline const char *
stw_dxinterop_route_name(enum stw_dxinterop_route route)
{
   switch (route) {
   case STW_DXINTEROP_ROUTE_NONE:
      return "none";
   case STW_DXINTEROP_ROUTE_ZERO_COPY:
      return "zero-copy";
   case STW_DXINTEROP_ROUTE_COPY:
      return "copy";
   case STW_DXINTEROP_ROUTE_STAGING:
      return "staging";
   case STW_DXINTEROP_ROUTE_COUNT:
      break;
   }

   return "unknown";
}

static inline const char *
stw_dxinterop_handle_name(enum stw_dxinterop_handle handle)
{
   switch (handle) {
   case STW_DXINTEROP_HANDLE_NONE:
      return "none";
   case STW_DXINTEROP_HANDLE_NT:
      return "nt";
   case STW_DXINTEROP_HANDLE_KMT:
      return "kmt";
   case STW_DXINTEROP_HANDLE_COUNT:
      break;
   }

   return "unknown";
}

/* 原因的名字，用在对外的拒绝日志里。 */
static inline const char *
stw_dxinterop_reason_name(enum stw_dxinterop_reason reason)
{
   switch (reason) {
   case STW_DXINTEROP_REASON_NONE:
      return "none";
   case STW_DXINTEROP_REASON_ACCESS:
      return "access is not one of the three WGL_ACCESS_* values";
   case STW_DXINTEROP_REASON_KIND:
      return "resource dimension is unknown";
   case STW_DXINTEROP_REASON_GL_TYPE:
      return "GL type and resource type are not on one row of wgl.objtypes";
   case STW_DXINTEROP_REASON_API:
      return "resource was created by another D3D version than the device";
   case STW_DXINTEROP_REASON_FORMAT:
      return "format has no pipe_format";
   case STW_DXINTEROP_REASON_SHAPE:
      return "GL target does not match the mip count, array size or cube flag";
   case STW_DXINTEROP_REASON_SAMPLES:
      return "multisampled resources cannot be shared";
   case STW_DXINTEROP_REASON_USAGE:
      return "D3D11 usage is not D3D11_USAGE_DEFAULT";
   case STW_DXINTEROP_REASON_POOL:
      return "D3D9 pool is not D3DPOOL_DEFAULT";
   case STW_DXINTEROP_REASON_LOCKABLE:
      return "D3D9 surface is lockable";
   case STW_DXINTEROP_REASON_BUSY:
      return "the object is locked";
   case STW_DXINTEROP_REASON_ROUTE:
      return "no resource path applies to this resource";
   case STW_DXINTEROP_REASON_DEPTH:
      return "depth and stencil resources cannot be shared";
   case STW_DXINTEROP_REASON_COPY_COMBINATION:
      return "the surface combination is not allowed by StretchRect";
   case STW_DXINTEROP_REASON_CAPS_FAILED:
      return "the D3D9 device capabilities are missing or lack "
             "D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES";
   case STW_DXINTEROP_REASON_COPY_CREATE:
      return "the copy resource could not be created";
   case STW_DXINTEROP_REASON_COPY_D3D:
      return "a Direct3D copy between the resource and the copy failed";
   case STW_DXINTEROP_REASON_STAGING_LOCKABLE:
      return "the D3D9 resource cannot be locked, so the staging path cannot "
             "reach it";
   case STW_DXINTEROP_REASON_STAGING_CREATE:
      return "the GL storage for the staging path could not be created";
   case STW_DXINTEROP_REASON_STAGING_D3D:
      return "a Direct3D call on the staging path failed";
   case STW_DXINTEROP_REASON_STAGING_GL:
      return "a GL transfer on the staging path failed";
   case STW_DXINTEROP_REASON_D3D:
      return "a Direct3D call failed";
   case STW_DXINTEROP_REASON_IMPORT:
      return "the resource could not be imported as a pipe resource";
   case STW_DXINTEROP_REASON_GL_NAME:
      return "the GL name is missing, has another target or is immutable";
   case STW_DXINTEROP_REASON_NOT_LOCKED:
      return "the object is not locked";
   case STW_DXINTEROP_REASON_SYNC_PATH:
      return "the device has no usable synchronization path with the GL";
   case STW_DXINTEROP_REASON_SYNC_POINT:
      return "the shared fence point is exhausted";
   case STW_DXINTEROP_REASON_SYNC_TIMEOUT:
      return "the event query did not complete within 5000 ms";
   case STW_DXINTEROP_REASON_SYNC_D3D:
      return "a Direct3D call on the synchronization path failed";
   case STW_DXINTEROP_REASON_SYNC_GL:
      return "a GL call on the synchronization path failed";
   case STW_DXINTEROP_REASON_COUNT:
      break;
   }

   return "unknown";
}

/* 每个原因对应的 GetLastError 码。规范只给三个码：<name>/<type>/<access> 不对
 * 为 ERROR_INVALID_DATA，打开资源失败为 ERROR_OPEN_FAILED。 */
static inline DWORD
stw_dxinterop_reason_error(enum stw_dxinterop_reason reason)
{
   switch (reason) {
   case STW_DXINTEROP_REASON_ACCESS:
   case STW_DXINTEROP_REASON_GL_TYPE:
   case STW_DXINTEROP_REASON_API:
   case STW_DXINTEROP_REASON_SHAPE:
   case STW_DXINTEROP_REASON_GL_NAME:
      return ERROR_INVALID_DATA;
   case STW_DXINTEROP_REASON_BUSY:
      return ERROR_BUSY;
   case STW_DXINTEROP_REASON_NOT_LOCKED:
      return ERROR_NOT_LOCKED;
   case STW_DXINTEROP_REASON_COPY_D3D:
      return ERROR_LOCK_FAILED;
   case STW_DXINTEROP_REASON_STAGING_D3D:
   case STW_DXINTEROP_REASON_STAGING_GL:
      return ERROR_LOCK_FAILED;
   case STW_DXINTEROP_REASON_SYNC_PATH:
   case STW_DXINTEROP_REASON_SYNC_POINT:
   case STW_DXINTEROP_REASON_SYNC_TIMEOUT:
   case STW_DXINTEROP_REASON_SYNC_D3D:
   case STW_DXINTEROP_REASON_SYNC_GL:
      return ERROR_LOCK_FAILED;
   case STW_DXINTEROP_REASON_NONE:
      return ERROR_SUCCESS;
   default:
      return ERROR_OPEN_FAILED;
   }
}



/* DXGI_FORMAT 到 pipe_format 的一行。depth_format 非 NONE 时表示这个格式随用途
 * 有两种解释（TYPELESS 的深度族），建深度资源时取它。 */
struct stw_dxinterop_format_row {
   unsigned dxgi;
   enum stw_dxinterop_format format;
   enum stw_dxinterop_format depth_format;
};

/* DXGI_FORMAT 到 pipe_format 的表，逐行照
 * src/gallium/frontends/d3d10umd/Format.cpp 的 FormatTranslate 抄写：同一个
 * DXGI_FORMAT 落同一个 pipe_format，TYPELESS 族也照它的处理（有类型视图按同宽
 * 度的有类型格式建，32 位 UNORM 族映到 UINT）。视频格式（NV12、P010、YUY2、
 * AYUV）在那边返回 PIPE_FORMAT_NONE，这里同样不列，查表不到即 NONE。 */
static const struct stw_dxinterop_format_row stw_dxinterop_dxgi_formats[] = {
   { DXGI_FORMAT_R32G32B32A32_FLOAT, STW_DXINTEROP_FORMAT_R32G32B32A32_FLOAT, 0 },
   { DXGI_FORMAT_R32G32B32A32_UINT, STW_DXINTEROP_FORMAT_R32G32B32A32_UINT, 0 },
   { DXGI_FORMAT_R32G32B32A32_SINT, STW_DXINTEROP_FORMAT_R32G32B32A32_SINT, 0 },
   { DXGI_FORMAT_R32G32B32_FLOAT, STW_DXINTEROP_FORMAT_R32G32B32_FLOAT, 0 },
   { DXGI_FORMAT_R32G32B32_UINT, STW_DXINTEROP_FORMAT_R32G32B32_UINT, 0 },
   { DXGI_FORMAT_R32G32B32_SINT, STW_DXINTEROP_FORMAT_R32G32B32_SINT, 0 },
   { DXGI_FORMAT_R16G16B16A16_UNORM, STW_DXINTEROP_FORMAT_R16G16B16A16_UNORM, 0 },
   { DXGI_FORMAT_R16G16B16A16_UINT, STW_DXINTEROP_FORMAT_R16G16B16A16_UINT, 0 },
   { DXGI_FORMAT_R16G16B16A16_SNORM, STW_DXINTEROP_FORMAT_R16G16B16A16_SNORM, 0 },
   { DXGI_FORMAT_R16G16B16A16_SINT, STW_DXINTEROP_FORMAT_R16G16B16A16_SINT, 0 },
   { DXGI_FORMAT_R32G32_FLOAT, STW_DXINTEROP_FORMAT_R32G32_FLOAT, 0 },
   { DXGI_FORMAT_R32G32_UINT, STW_DXINTEROP_FORMAT_R32G32_UINT, 0 },
   { DXGI_FORMAT_R32G32_SINT, STW_DXINTEROP_FORMAT_R32G32_SINT, 0 },
   { DXGI_FORMAT_R8G8B8A8_UNORM, STW_DXINTEROP_FORMAT_R8G8B8A8_UNORM, 0 },
   { DXGI_FORMAT_R8G8B8A8_UINT, STW_DXINTEROP_FORMAT_R8G8B8A8_UINT, 0 },
   { DXGI_FORMAT_R8G8B8A8_SNORM, STW_DXINTEROP_FORMAT_R8G8B8A8_SNORM, 0 },
   { DXGI_FORMAT_R8G8B8A8_SINT, STW_DXINTEROP_FORMAT_R8G8B8A8_SINT, 0 },
   { DXGI_FORMAT_R16G16_UNORM, STW_DXINTEROP_FORMAT_R16G16_UNORM, 0 },
   { DXGI_FORMAT_R16G16_UINT, STW_DXINTEROP_FORMAT_R16G16_UINT, 0 },
   { DXGI_FORMAT_R16G16_SNORM, STW_DXINTEROP_FORMAT_R16G16_SNORM, 0 },
   { DXGI_FORMAT_R16G16_SINT, STW_DXINTEROP_FORMAT_R16G16_SINT, 0 },
   { DXGI_FORMAT_D32_FLOAT, STW_DXINTEROP_FORMAT_Z32_FLOAT, 0 },
   { DXGI_FORMAT_R32_FLOAT, STW_DXINTEROP_FORMAT_R32_FLOAT, 0 },
   { DXGI_FORMAT_R32_UINT, STW_DXINTEROP_FORMAT_R32_UINT, 0 },
   { DXGI_FORMAT_R32_SINT, STW_DXINTEROP_FORMAT_R32_SINT, 0 },
   { DXGI_FORMAT_D24_UNORM_S8_UINT, STW_DXINTEROP_FORMAT_Z24_UNORM_S8_UINT, 0 },
   { DXGI_FORMAT_R8G8_UNORM, STW_DXINTEROP_FORMAT_R8G8_UNORM, 0 },
   { DXGI_FORMAT_R8G8_UINT, STW_DXINTEROP_FORMAT_R8G8_UINT, 0 },
   { DXGI_FORMAT_R8G8_SNORM, STW_DXINTEROP_FORMAT_R8G8_SNORM, 0 },
   { DXGI_FORMAT_R8G8_SINT, STW_DXINTEROP_FORMAT_R8G8_SINT, 0 },
   { DXGI_FORMAT_D16_UNORM, STW_DXINTEROP_FORMAT_Z16_UNORM, 0 },
   { DXGI_FORMAT_R16_UNORM, STW_DXINTEROP_FORMAT_R16_UNORM, 0 },
   { DXGI_FORMAT_R16_UINT, STW_DXINTEROP_FORMAT_R16_UINT, 0 },
   { DXGI_FORMAT_R16_SNORM, STW_DXINTEROP_FORMAT_R16_SNORM, 0 },
   { DXGI_FORMAT_R16_SINT, STW_DXINTEROP_FORMAT_R16_SINT, 0 },
   { DXGI_FORMAT_R8_UNORM, STW_DXINTEROP_FORMAT_R8_UNORM, 0 },
   { DXGI_FORMAT_R8_UINT, STW_DXINTEROP_FORMAT_R8_UINT, 0 },
   { DXGI_FORMAT_R8_SNORM, STW_DXINTEROP_FORMAT_R8_SNORM, 0 },
   { DXGI_FORMAT_R8_SINT, STW_DXINTEROP_FORMAT_R8_SINT, 0 },
   { DXGI_FORMAT_A8_UNORM, STW_DXINTEROP_FORMAT_A8_UNORM, 0 },
   { DXGI_FORMAT_BC1_UNORM, STW_DXINTEROP_FORMAT_DXT1_RGBA, 0 },
   { DXGI_FORMAT_BC1_UNORM_SRGB, STW_DXINTEROP_FORMAT_DXT1_SRGBA, 0 },
   { DXGI_FORMAT_BC2_UNORM, STW_DXINTEROP_FORMAT_DXT3_RGBA, 0 },
   { DXGI_FORMAT_BC2_UNORM_SRGB, STW_DXINTEROP_FORMAT_DXT3_SRGBA, 0 },
   { DXGI_FORMAT_BC3_UNORM, STW_DXINTEROP_FORMAT_DXT5_RGBA, 0 },
   { DXGI_FORMAT_BC3_UNORM_SRGB, STW_DXINTEROP_FORMAT_DXT5_SRGBA, 0 },
   { DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, STW_DXINTEROP_FORMAT_R8G8B8A8_SRGB, 0 },
   { DXGI_FORMAT_R8G8B8A8_TYPELESS, STW_DXINTEROP_FORMAT_R8G8B8A8_UNORM, 0 },
   { DXGI_FORMAT_BC1_TYPELESS, STW_DXINTEROP_FORMAT_DXT1_RGBA, 0 },
   { DXGI_FORMAT_BC2_TYPELESS, STW_DXINTEROP_FORMAT_DXT3_RGBA, 0 },
   { DXGI_FORMAT_BC3_TYPELESS, STW_DXINTEROP_FORMAT_DXT5_RGBA, 0 },
   { DXGI_FORMAT_R8_TYPELESS, STW_DXINTEROP_FORMAT_R8_UNORM, 0 },
   { DXGI_FORMAT_R32G32B32A32_TYPELESS, STW_DXINTEROP_FORMAT_R32G32B32A32_UINT, 0 },
   { DXGI_FORMAT_R32G32B32_TYPELESS, STW_DXINTEROP_FORMAT_R32G32B32_UINT, 0 },
   { DXGI_FORMAT_R16G16B16A16_TYPELESS, STW_DXINTEROP_FORMAT_R16G16B16A16_UNORM, 0 },
   { DXGI_FORMAT_R32G32_TYPELESS, STW_DXINTEROP_FORMAT_R32G32_UINT, 0 },
   { DXGI_FORMAT_R8G8_TYPELESS, STW_DXINTEROP_FORMAT_R8G8_UNORM, 0 },
   { DXGI_FORMAT_R16_TYPELESS, STW_DXINTEROP_FORMAT_R16_UNORM, STW_DXINTEROP_FORMAT_Z16_UNORM },
   { DXGI_FORMAT_R16G16_TYPELESS, STW_DXINTEROP_FORMAT_R16G16_UNORM, 0 },
   { DXGI_FORMAT_R32_TYPELESS, STW_DXINTEROP_FORMAT_R32_FLOAT, STW_DXINTEROP_FORMAT_Z32_FLOAT },
   { DXGI_FORMAT_R24G8_TYPELESS, STW_DXINTEROP_FORMAT_Z24_UNORM_S8_UINT, 0 },
   { DXGI_FORMAT_R24_UNORM_X8_TYPELESS, STW_DXINTEROP_FORMAT_Z24X8_UNORM, 0 },
   { DXGI_FORMAT_X24_TYPELESS_G8_UINT, STW_DXINTEROP_FORMAT_Z24_UNORM_S8_UINT, 0 },
   { DXGI_FORMAT_R8G8_B8G8_UNORM, STW_DXINTEROP_FORMAT_R8G8_B8G8_422_UNORM, 0 },
   { DXGI_FORMAT_G8R8_G8B8_UNORM, STW_DXINTEROP_FORMAT_G8R8_G8B8_422_UNORM, 0 },
   { DXGI_FORMAT_R16G16B16A16_FLOAT, STW_DXINTEROP_FORMAT_R16G16B16A16_FLOAT, 0 },
   { DXGI_FORMAT_R16G16_FLOAT, STW_DXINTEROP_FORMAT_R16G16_FLOAT, 0 },
   { DXGI_FORMAT_R16_FLOAT, STW_DXINTEROP_FORMAT_R16_FLOAT, 0 },
   { DXGI_FORMAT_R9G9B9E5_SHAREDEXP, STW_DXINTEROP_FORMAT_R9G9B9E5_FLOAT, 0 },
   { DXGI_FORMAT_R1_UNORM, STW_DXINTEROP_FORMAT_R1_UNORM, 0 },
   { DXGI_FORMAT_D32_FLOAT_S8X24_UINT, STW_DXINTEROP_FORMAT_Z32_FLOAT_S8X24_UINT, 0 },
   { DXGI_FORMAT_R32G8X24_TYPELESS, STW_DXINTEROP_FORMAT_Z32_FLOAT_S8X24_UINT, 0 },
   { DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, STW_DXINTEROP_FORMAT_Z32_FLOAT_S8X24_UINT, 0 },
   { DXGI_FORMAT_X32_TYPELESS_G8X24_UINT, STW_DXINTEROP_FORMAT_Z32_FLOAT_S8X24_UINT, 0 },
   { DXGI_FORMAT_R10G10B10A2_TYPELESS, STW_DXINTEROP_FORMAT_R10G10B10A2_UNORM, 0 },
   { DXGI_FORMAT_R10G10B10A2_UNORM, STW_DXINTEROP_FORMAT_R10G10B10A2_UNORM, 0 },
   { DXGI_FORMAT_R10G10B10A2_UINT, STW_DXINTEROP_FORMAT_R10G10B10A2_UINT, 0 },
   { DXGI_FORMAT_R11G11B10_FLOAT, STW_DXINTEROP_FORMAT_R11G11B10_FLOAT, 0 },
   { DXGI_FORMAT_BC4_TYPELESS, STW_DXINTEROP_FORMAT_RGTC1_UNORM, 0 },
   { DXGI_FORMAT_BC4_UNORM, STW_DXINTEROP_FORMAT_RGTC1_UNORM, 0 },
   { DXGI_FORMAT_BC4_SNORM, STW_DXINTEROP_FORMAT_RGTC1_SNORM, 0 },
   { DXGI_FORMAT_BC5_TYPELESS, STW_DXINTEROP_FORMAT_RGTC2_UNORM, 0 },
   { DXGI_FORMAT_BC5_UNORM, STW_DXINTEROP_FORMAT_RGTC2_UNORM, 0 },
   { DXGI_FORMAT_BC5_SNORM, STW_DXINTEROP_FORMAT_RGTC2_SNORM, 0 },
   { DXGI_FORMAT_BC6H_TYPELESS, STW_DXINTEROP_FORMAT_BPTC_RGB_UFLOAT, 0 },
   { DXGI_FORMAT_BC6H_UF16, STW_DXINTEROP_FORMAT_BPTC_RGB_UFLOAT, 0 },
   { DXGI_FORMAT_BC6H_SF16, STW_DXINTEROP_FORMAT_BPTC_RGB_FLOAT, 0 },
   { DXGI_FORMAT_BC7_TYPELESS, STW_DXINTEROP_FORMAT_BPTC_RGBA_UNORM, 0 },
   { DXGI_FORMAT_BC7_UNORM, STW_DXINTEROP_FORMAT_BPTC_RGBA_UNORM, 0 },
   { DXGI_FORMAT_BC7_UNORM_SRGB, STW_DXINTEROP_FORMAT_BPTC_SRGBA, 0 },
   { DXGI_FORMAT_B5G6R5_UNORM, STW_DXINTEROP_FORMAT_B5G6R5_UNORM, 0 },
   { DXGI_FORMAT_B5G5R5A1_UNORM, STW_DXINTEROP_FORMAT_B5G5R5A1_UNORM, 0 },
   { DXGI_FORMAT_B4G4R4A4_UNORM, STW_DXINTEROP_FORMAT_B4G4R4A4_UNORM, 0 },
   { DXGI_FORMAT_B8G8R8A8_UNORM, STW_DXINTEROP_FORMAT_B8G8R8A8_UNORM, 0 },
   { DXGI_FORMAT_B8G8R8X8_UNORM, STW_DXINTEROP_FORMAT_B8G8R8X8_UNORM, 0 },
   { DXGI_FORMAT_B8G8R8A8_TYPELESS, STW_DXINTEROP_FORMAT_B8G8R8A8_UNORM, 0 },
   { DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, STW_DXINTEROP_FORMAT_B8G8R8A8_SRGB, 0 },
   { DXGI_FORMAT_B8G8R8X8_TYPELESS, STW_DXINTEROP_FORMAT_B8G8R8X8_UNORM, 0 },
   { DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, STW_DXINTEROP_FORMAT_B8G8R8X8_SRGB, 0 },
   { DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM, STW_DXINTEROP_FORMAT_R10G10B10A2_UNORM, 0 },
};

#define STW_DXINTEROP_DXGI_FORMAT_COUNT \
   ((unsigned)(sizeof(stw_dxinterop_dxgi_formats) /                        \
               sizeof(stw_dxinterop_dxgi_formats[0])))

/* 表里没有的格式返回 STW_DXINTEROP_FORMAT_NONE，与 FormatTranslate 的 default 一致。
 * depth 为真时取 TYPELESS 深度族的深度解释。 */
static inline enum stw_dxinterop_format
stw_dxinterop_format_from_dxgi(unsigned dxgi, bool depth)
{
   for (unsigned i = 0; i < STW_DXINTEROP_DXGI_FORMAT_COUNT; i++) {
      const struct stw_dxinterop_format_row *row = &stw_dxinterop_dxgi_formats[i];

      if (row->dxgi == dxgi)
         return depth && row->depth_format != STW_DXINTEROP_FORMAT_NONE ? row->depth_format
                                                              : row->format;
   }

   return STW_DXINTEROP_FORMAT_NONE;
}

/* D3DFORMAT 到 DXGI_FORMAT 的一行，照 src/gallium/frontends/d3d10umd/d3d9/D3D9Alloc.h
 * 的 format_to_dxgi 抄写。之后走同一张 DXGI 表，D3D9 与 D3D11 的同一个管道格式
 * 不会各写一份。 */
struct stw_dxinterop_d3d9_format_row {
   unsigned d3d9;
   unsigned dxgi;
};

static const struct stw_dxinterop_d3d9_format_row stw_dxinterop_d3d9_formats[] = {
   { D3DFMT_A8R8G8B8, DXGI_FORMAT_B8G8R8A8_UNORM },
   { D3DFMT_X8R8G8B8, DXGI_FORMAT_B8G8R8X8_UNORM },
   { D3DFMT_A8B8G8R8, DXGI_FORMAT_R8G8B8A8_UNORM },
   { D3DFMT_A16B16G16R16, DXGI_FORMAT_R16G16B16A16_UNORM },
   { D3DFMT_R5G6B5, DXGI_FORMAT_B5G6R5_UNORM },
   { D3DFMT_A1R5G5B5, DXGI_FORMAT_B5G5R5A1_UNORM },
   { D3DFMT_A4R4G4B4, DXGI_FORMAT_B4G4R4A4_UNORM },
   { D3DFMT_A8, DXGI_FORMAT_A8_UNORM },
   { D3DFMT_A2B10G10R10, DXGI_FORMAT_R10G10B10A2_UNORM },
   { D3DFMT_D24S8, DXGI_FORMAT_D24_UNORM_S8_UINT },
   { D3DFMT_D16, DXGI_FORMAT_D16_UNORM },
   { D3DFMT_D32F_LOCKABLE, DXGI_FORMAT_D32_FLOAT },
};

#define STW_DXINTEROP_D3D9_FORMAT_COUNT \
   ((unsigned)(sizeof(stw_dxinterop_d3d9_formats) /                         \
               sizeof(stw_dxinterop_d3d9_formats[0])))

static inline unsigned
stw_dxinterop_dxgi_from_d3d9(unsigned d3d9)
{
   for (unsigned i = 0; i < STW_DXINTEROP_D3D9_FORMAT_COUNT; i++) {
      if (stw_dxinterop_d3d9_formats[i].d3d9 == d3d9)
         return stw_dxinterop_d3d9_formats[i].dxgi;
   }

   return DXGI_FORMAT_UNKNOWN;
}

static inline enum stw_dxinterop_format
stw_dxinterop_format_from_d3d9(unsigned d3d9)
{
   return stw_dxinterop_format_from_dxgi(stw_dxinterop_dxgi_from_d3d9(d3d9),
                                         false);
}

/* D3D9 的表面是否可锁定：规范要求交来的表面不可锁定。Pool 不是
 * D3DPOOL_DEFAULT 时系统可以给它加锁位；D3DUSAGE_DYNAMIC 的资源本来就为锁定
 * 而建。 */
static inline bool
stw_dxinterop_d3d9_lockable(unsigned pool, unsigned usage)
{
   return pool != STW_DXINTEROP_POOL_DEFAULT ||
          (usage & D3DUSAGE_DYNAMIC) != 0;
}

/* GL 目标与资源描述的形状是否一致。固定次序的判定第 2 项：
 * 二维要求单层，二维数组收任意层数，立方体要求立方体位与 6 层，矩形与渲染缓
 * 冲要求单级单层。 */
static inline bool
stw_dxinterop_shape_ok(const struct stw_dxinterop_desc *desc, GLenum gl_type)
{
   const bool cube = (desc->misc_flags & STW_DXINTEROP_MISC_TEXTURECUBE) != 0;
   const bool single_level = desc->mip_levels <= 1;
   const bool single_layer = desc->array_size == 1;

   switch (gl_type) {
   case GL_TEXTURE_1D:
      return single_layer;
   case GL_TEXTURE_1D_ARRAY:
   case GL_TEXTURE_2D_ARRAY:
   case GL_TEXTURE_3D:
   case GL_NONE:
      return true;
   case GL_TEXTURE_2D:
      return single_layer && !cube;
   case GL_TEXTURE_CUBE_MAP:
      return cube && desc->array_size == 6;
   case GL_TEXTURE_RECTANGLE:
   case GL_RENDERBUFFER:
      return single_level && single_layer;
   }

   return false;
}

/* 三条路线的判定。次序固定：先拒绝不合要求的资源，再依次判零拷贝、副本与暂
 * 存。D3D10 的二维纹理与 D3D11 同样处理（全局句柄），D3D9 的渲染目标纹理与渲
 * 染目标表面同样处理。 */
static inline enum stw_dxinterop_route
stw_dxinterop_pick_route(const struct stw_dxinterop_desc *desc,
                         enum stw_dxinterop_handle *handle)
{
   const bool shared =
      (desc->misc_flags & STW_DXINTEROP_MISC_SHARED) != 0;
   const bool nt_handle =
      (desc->misc_flags & STW_DXINTEROP_MISC_SHARED_NTHANDLE) != 0;
   const bool render_target =
      (desc->bind_flags & STW_DXINTEROP_BIND_RENDER_TARGET) != 0 ||
      (desc->usage & STW_DXINTEROP_D3DUSAGE_RENDERTARGET) != 0;

   *handle = STW_DXINTEROP_HANDLE_NONE;

   switch (desc->kind) {
   case STW_DXINTEROP_DX_D3D11_TEXTURE2D:
   case STW_DXINTEROP_DX_D3D10_TEXTURE2D:
      if (nt_handle) {
         *handle = STW_DXINTEROP_HANDLE_NT;
         return STW_DXINTEROP_ROUTE_ZERO_COPY;
      }
      if (shared) {
         *handle = STW_DXINTEROP_HANDLE_KMT;
         return STW_DXINTEROP_ROUTE_ZERO_COPY;
      }
      return STW_DXINTEROP_ROUTE_COPY;
   case STW_DXINTEROP_DX_D3D9_SURFACE:
   case STW_DXINTEROP_DX_D3D9_TEXTURE:
   case STW_DXINTEROP_DX_D3D9_CUBE_TEXTURE:
      /* D3D9Ex 的全局句柄只能在建资源时经 pSharedHandle 取得，应用经
       * wglDXSetResourceShareHandleNV 交来；没交时只能在设备上建副本。 */
      if (desc->has_share_handle) {
         *handle = STW_DXINTEROP_HANDLE_KMT;
         return STW_DXINTEROP_ROUTE_ZERO_COPY;
      }
      /* 副本路线只建二维的渲染目标表面与渲染目标纹理：立方体纹理的副本要按
       * 六个面各建一个表面才能复制，本版本不做，应用须自己交共享句柄。 */
      if (desc->kind == STW_DXINTEROP_DX_D3D9_CUBE_TEXTURE)
         return STW_DXINTEROP_ROUTE_NONE;
      return render_target ? STW_DXINTEROP_ROUTE_COPY : STW_DXINTEROP_ROUTE_NONE;
   case STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE:
   case STW_DXINTEROP_DX_D3D9_VERTEX_BUFFER:
   case STW_DXINTEROP_DX_D3D9_INDEX_BUFFER:
   case STW_DXINTEROP_DX_D3D10_TEXTURE1D:
   case STW_DXINTEROP_DX_D3D10_TEXTURE3D:
   case STW_DXINTEROP_DX_D3D10_BUFFER:
   case STW_DXINTEROP_DX_D3D11_TEXTURE1D:
   case STW_DXINTEROP_DX_D3D11_TEXTURE3D:
   case STW_DXINTEROP_DX_D3D11_BUFFER:
      return STW_DXINTEROP_ROUTE_STAGING;
   case STW_DXINTEROP_DX_UNKNOWN:
      break;
   }

   return STW_DXINTEROP_ROUTE_NONE;
}

/* 路线在本版本是否接上了。三条路线都已接上；这一项留给以后新增的路线，未接上
 * 的路线按无路线拒绝。 */
static inline bool
stw_dxinterop_route_ready(enum stw_dxinterop_route route)
{
   switch (route) {
   case STW_DXINTEROP_ROUTE_ZERO_COPY:
   case STW_DXINTEROP_ROUTE_COPY:
   case STW_DXINTEROP_ROUTE_STAGING:
      return true;
   case STW_DXINTEROP_ROUTE_NONE:
   case STW_DXINTEROP_ROUTE_COUNT:
      return false;
   }

   return false;
}

/* 判定一份资源要走的路线。返回 true 时 route 与 handle 可用，reason 为 NONE；
 * 返回 false 时 reason 与 error 说明拒绝的第一项。 */
static inline bool
stw_dxinterop_classify(const struct stw_dxinterop_desc *desc, GLenum gl_type,
                       enum stw_dxinterop_access access,
                       struct stw_dxinterop_route_plan *out)
{
   enum stw_dxinterop_route route;

   out->route = STW_DXINTEROP_ROUTE_NONE;
   out->handle = STW_DXINTEROP_HANDLE_NONE;
   out->format = STW_DXINTEROP_FORMAT_NONE;
   out->reason = STW_DXINTEROP_REASON_NONE;
   out->error = ERROR_SUCCESS;
   out->levels = desc->mip_levels > 0 ? desc->mip_levels : 1;

#define STW_DXINTEROP_REJECT(reason_)                                          \
   do {                                                                        \
      out->reason = (reason_);                                                 \
      out->error = stw_dxinterop_reason_error(reason_);                        \
      return false;                                                            \
   } while (0)

   if (access != STW_DXINTEROP_ACCESS_READ_ONLY &&
       access != STW_DXINTEROP_ACCESS_READ_WRITE &&
       access != STW_DXINTEROP_ACCESS_WRITE_DISCARD)
      STW_DXINTEROP_REJECT(STW_DXINTEROP_REASON_ACCESS);

   if (desc->kind == STW_DXINTEROP_DX_UNKNOWN)
      STW_DXINTEROP_REJECT(STW_DXINTEROP_REASON_KIND);

   if (desc->api == STW_DXINTEROP_API_NONE ||
       stw_dxinterop_dx_kind_api(desc->kind) != desc->api)
      STW_DXINTEROP_REJECT(STW_DXINTEROP_REASON_API);

   if (!stw_dxinterop_objtype_ok(gl_type, desc->kind))
      STW_DXINTEROP_REJECT(STW_DXINTEROP_REASON_GL_TYPE);

   /* 缓冲没有格式：GL_NONE 对应的对象是缓冲，暂存路线按字节搬运，不需要
    * pipe_format。纹理与渲染缓冲必须有格式。 */
   if (gl_type != GL_NONE) {
      out->format = desc->api == STW_DXINTEROP_API_D3D9EX
                       ? stw_dxinterop_format_from_d3d9(desc->format)
                       : stw_dxinterop_format_from_dxgi(desc->format, false);
      if (out->format == STW_DXINTEROP_FORMAT_NONE)
         STW_DXINTEROP_REJECT(STW_DXINTEROP_REASON_FORMAT);
   }

   if (!stw_dxinterop_shape_ok(desc, gl_type))
      STW_DXINTEROP_REJECT(STW_DXINTEROP_REASON_SHAPE);

   if (desc->sample_count > 1)
      STW_DXINTEROP_REJECT(STW_DXINTEROP_REASON_SAMPLES);

   if (desc->api == STW_DXINTEROP_API_D3D9EX) {
      if (desc->pool != STW_DXINTEROP_POOL_DEFAULT)
         STW_DXINTEROP_REJECT(STW_DXINTEROP_REASON_POOL);
      /* 规范只要求 IDirect3DSurface9 不可锁定（wgl.restrictions 表）。纹理与立
       * 方体纹理的各个面按表面看，同样要求；体积纹理与缓冲没有这一项，暂存路
       * 线反而要能锁住它们，能否锁定由 stw_dxinterop_staging_plan_make 判。 */
      if (desc->lockable &&
          (desc->kind == STW_DXINTEROP_DX_D3D9_SURFACE ||
           desc->kind == STW_DXINTEROP_DX_D3D9_TEXTURE ||
           desc->kind == STW_DXINTEROP_DX_D3D9_CUBE_TEXTURE))
         STW_DXINTEROP_REJECT(STW_DXINTEROP_REASON_LOCKABLE);
   } else if (desc->usage != STW_DXINTEROP_USAGE_DEFAULT) {
      STW_DXINTEROP_REJECT(STW_DXINTEROP_REASON_USAGE);
   }

   route = stw_dxinterop_pick_route(desc, &out->handle);
   out->route = route;

   if (route == STW_DXINTEROP_ROUTE_NONE)
      STW_DXINTEROP_REJECT(STW_DXINTEROP_REASON_ROUTE);

   if (!stw_dxinterop_route_ready(route))
      STW_DXINTEROP_REJECT(STW_DXINTEROP_REASON_ROUTE);

#undef STW_DXINTEROP_REJECT

   return true;
}

/* 暂存路线：资源在 GL 自己的存储里，D3D 一侧的内容经两份暂存资源在 CPU 上搬
 * 运。D3D11/10 的暂存资源按 read 与 write 两份描述建：锁定方向用 read（D3D 复
 * 制到它，CPU 读出），解锁方向用 write（CPU 写入，D3D 复制回去）。D3D9 没有暂
 * 存资源，直接锁原资源，lock9 为真。
 *
 * CopyResource 只要求两份资源的类型、尺寸、格式、级数、层数与采样数相同，
 * Usage、BindFlags 与 CPUAccessFlags 可以不同，因此一份 STAGING 资源能接原资源
 * 的内容。D3D11_USAGE_STAGING 的资源不能作任何 GPU 绑定，BindFlags 与
 * MiscFlags 必须为 0。 */
enum stw_dxinterop_staging_kind {
   STW_DXINTEROP_STAGING_NONE = 0,
   STW_DXINTEROP_STAGING_BUFFER,
   STW_DXINTEROP_STAGING_TEXTURE1D,
   STW_DXINTEROP_STAGING_TEXTURE3D,
};

struct stw_dxinterop_staging_desc {
   enum stw_dxinterop_staging_kind kind;
   /* DXGI_FORMAT；缓冲为 DXGI_FORMAT_UNKNOWN。 */
   unsigned format;
   /* 缓冲为字节数。 */
   unsigned width;
   unsigned height;
   unsigned depth;
   unsigned array_size;
   unsigned mip_levels;
   /* D3D11/10 的 Usage、BindFlags、CPUAccessFlags 与 MiscFlags。 */
   unsigned usage;
   unsigned bind_flags;
   unsigned cpu_access_flags;
   unsigned misc_flags;
};

struct stw_dxinterop_staging_plan {
   enum stw_dxinterop_staging_kind kind;
   /* GL 存储用的 pipe_format；缓冲为 STW_DXINTEROP_FORMAT_NONE，按字节搬运。 */
   enum stw_dxinterop_format format;

   /* 原描述里的 DXGI_FORMAT 或 D3DFORMAT，建暂存资源时原样交给 D3D。 */
   unsigned dx_format;
   unsigned width;
   unsigned height;
   unsigned depth;
   unsigned array_size;
   unsigned mip_levels;

   /* 复制的份数：三维纹理为级数，一维纹理为级数×层数，缓冲为 1。 */
   unsigned subresources;
   /* D3D9 直接锁原资源，不建暂存资源。 */
   bool lock9;

   struct stw_dxinterop_staging_desc read;
   struct stw_dxinterop_staging_desc write;

   enum stw_dxinterop_reason reason;
   DWORD error;
};

static inline void
stw_dxinterop_staging_desc_fill(struct stw_dxinterop_staging_plan *out,
                                struct stw_dxinterop_staging_desc *desc,
                                unsigned cpu_access_flags)
{
   desc->kind = out->kind;
   desc->format = out->dx_format;
   desc->width = out->width;
   desc->height = out->height;
   desc->depth = out->depth;
   desc->array_size = out->array_size;
   desc->mip_levels = out->mip_levels;
   desc->usage = STW_DXINTEROP_USAGE_STAGING;
   desc->bind_flags = 0;
   desc->cpu_access_flags = cpu_access_flags;
   desc->misc_flags = 0;
}

/* 由原资源的描述给出暂存路线的计划。返回 false 时 reason 与 error 说明第一项
 * 不成立的判定项，注册阶段就拒绝：
 *   - 资源不是缓冲、一维或三维纹理；
 *   - 纹理的格式没有对应的 pipe_format；
 *   - D3D9 的缓冲或体积纹理锁不住，CPU 拿不到它的内容。
 * D3D9 的锁不住一项可写入 Usage 与 Pool：调用方按 desc 写日志。 */
static inline bool
stw_dxinterop_staging_plan_make(const struct stw_dxinterop_desc *desc,
                                struct stw_dxinterop_staging_plan *out)
{
   out->kind = STW_DXINTEROP_STAGING_NONE;
   out->format = STW_DXINTEROP_FORMAT_NONE;
   out->dx_format = 0;
   out->width = 0;
   out->height = 0;
   out->depth = 0;
   out->array_size = 0;
   out->mip_levels = 0;
   out->subresources = 0;
   out->lock9 = false;
   out->reason = STW_DXINTEROP_REASON_NONE;
   out->error = ERROR_SUCCESS;

#define STW_DXINTEROP_STAGING_REJECT(why_)                                     \
   do {                                                                        \
      out->kind = STW_DXINTEROP_STAGING_NONE;                                  \
      out->reason = (why_);                                                    \
      out->error = stw_dxinterop_reason_error(why_);                           \
      return false;                                                            \
   } while (0)

   if (desc->kind == STW_DXINTEROP_DX_UNKNOWN)
      STW_DXINTEROP_STAGING_REJECT(STW_DXINTEROP_REASON_KIND);

   out->width = desc->width;
   out->height = desc->height > 0 ? desc->height : 1;
   out->depth = desc->depth > 0 ? desc->depth : 1;
   out->array_size = desc->array_size > 0 ? desc->array_size : 1;
   out->mip_levels = desc->mip_levels > 0 ? desc->mip_levels : 1;

   switch (desc->kind) {
   case STW_DXINTEROP_DX_D3D11_BUFFER:
   case STW_DXINTEROP_DX_D3D10_BUFFER:
   case STW_DXINTEROP_DX_D3D9_VERTEX_BUFFER:
   case STW_DXINTEROP_DX_D3D9_INDEX_BUFFER:
      out->kind = STW_DXINTEROP_STAGING_BUFFER;
      out->dx_format = DXGI_FORMAT_UNKNOWN;
      out->height = 1;
      out->depth = 1;
      out->array_size = 1;
      out->mip_levels = 1;
      out->lock9 = desc->api == STW_DXINTEROP_API_D3D9EX;
      break;
   case STW_DXINTEROP_DX_D3D11_TEXTURE1D:
   case STW_DXINTEROP_DX_D3D10_TEXTURE1D:
      out->kind = STW_DXINTEROP_STAGING_TEXTURE1D;
      out->dx_format = desc->format;
      out->height = 1;
      out->depth = 1;
      break;
   case STW_DXINTEROP_DX_D3D11_TEXTURE3D:
   case STW_DXINTEROP_DX_D3D10_TEXTURE3D:
      out->kind = STW_DXINTEROP_STAGING_TEXTURE3D;
      out->dx_format = desc->format;
      out->array_size = 1;
      break;
   case STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE:
      out->kind = STW_DXINTEROP_STAGING_TEXTURE3D;
      out->dx_format = desc->format;
      out->array_size = 1;
      out->lock9 = true;
      break;
   default:
      STW_DXINTEROP_STAGING_REJECT(STW_DXINTEROP_REASON_ROUTE);
   }

   /* 纹理要有 pipe_format：GL 存储按它建。缓冲按字节搬运，不要格式。 */
   if (out->kind != STW_DXINTEROP_STAGING_BUFFER) {
      out->format = desc->api == STW_DXINTEROP_API_D3D9EX
                       ? stw_dxinterop_format_from_d3d9(desc->format)
                       : stw_dxinterop_format_from_dxgi(desc->format, false);
      if (out->format == STW_DXINTEROP_FORMAT_NONE)
         STW_DXINTEROP_STAGING_REJECT(STW_DXINTEROP_REASON_FORMAT);
   }

   /* D3D9 没有暂存资源，内容只能靠 Lock 或 LockBox 取得与写回。D3DPOOL_DEFAULT
    * 的资源只有带 D3DUSAGE_DYNAMIC 时才能锁；锁不住时在注册阶段拒绝，不等到锁定。 */
   if (out->lock9 && !desc->lockable)
      STW_DXINTEROP_STAGING_REJECT(STW_DXINTEROP_REASON_STAGING_LOCKABLE);

   out->subresources = out->kind == STW_DXINTEROP_STAGING_TEXTURE3D
                          ? out->mip_levels
                          : out->mip_levels * out->array_size;

   stw_dxinterop_staging_desc_fill(out, &out->read,
                                   STW_DXINTEROP_CPU_ACCESS_READ);
   stw_dxinterop_staging_desc_fill(out, &out->write,
                                   STW_DXINTEROP_CPU_ACCESS_WRITE);

#undef STW_DXINTEROP_STAGING_REJECT

   return true;
}

/* 副本路线怎样复制：整份、逐子资源或逐级。选定的依据是 D3D 版本与资源形状，
 * 由 stw_dxinterop_copy_plan_make 给出；实现在 stw_dxinterop_copy.c。 */
enum stw_dxinterop_copy_op {
   STW_DXINTEROP_COPY_OP_NONE = 0,
   /* D3D11/10 的 CopyResource：描述完全相同的两个资源整份复制。 */
   STW_DXINTEROP_COPY_OP_RESOURCE,
   /* 立方体：副本是不带 TEXTURECUBE 的 6×n 层二维数组，每级每层各复制一次。 */
   STW_DXINTEROP_COPY_OP_SUBRESOURCE,
   /* D3D9Ex 的 StretchRect(D3DTEXF_NONE)：每级把一个表面复制到另一个表面。 */
   STW_DXINTEROP_COPY_OP_STRETCH_RECT,
};

/* 副本的描述。D3D11/10 的字段直接用来填 D3D11_TEXTURE2D_DESC 或
 * D3D10_TEXTURE2D_DESC；D3D9Ex 只用 format、width、height、mip_levels 与
 * usage（D3DUSAGE_RENDERTARGET），bind_flags 在那一边只用来给导入的 pipe 资源
 * 定用途。 */
struct stw_dxinterop_copy_plan {
   enum stw_dxinterop_copy_op op;
   /* op 为 NONE 时说明第一项不成立的判定项。 */
   enum stw_dxinterop_reason reason;
   DWORD error;

   /* 原资源是立方体：副本按 6×n 层二维数组建，不带 TEXTURECUBE。 */
   bool cube;

   unsigned format;
   unsigned width;
   unsigned height;
   unsigned array_size;
   unsigned mip_levels;
   unsigned bind_flags;
   unsigned misc_flags;
   unsigned usage;
   unsigned sample_count;
   /* 复制的份数：整份复制为 1，逐子资源为级数×层数，逐级为级数。 */
   unsigned subresources;
};

/* DXGI_FORMAT 能否作渲染目标。不能的格式（压缩格式、三通道 32 位、A8、R1、
 * 共享指数、两通道打包与显示用的 XR_BIAS）在副本上只留
 * D3D11_BIND_SHADER_RESOURCE。深度族不在此列：深度资源在副本路线里直接拒绝。 */
static inline bool
stw_dxinterop_dxgi_format_is_rt(unsigned dxgi)
{
   switch (dxgi) {
   case DXGI_FORMAT_R32G32B32_TYPELESS:
   case DXGI_FORMAT_R32G32B32_FLOAT:
   case DXGI_FORMAT_R32G32B32_UINT:
   case DXGI_FORMAT_R32G32B32_SINT:
   case DXGI_FORMAT_A8_UNORM:
   case DXGI_FORMAT_R1_UNORM:
   case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
   case DXGI_FORMAT_R8G8_B8G8_UNORM:
   case DXGI_FORMAT_G8R8_G8B8_UNORM:
   case DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM:
   case DXGI_FORMAT_BC1_TYPELESS:
   case DXGI_FORMAT_BC1_UNORM:
   case DXGI_FORMAT_BC1_UNORM_SRGB:
   case DXGI_FORMAT_BC2_TYPELESS:
   case DXGI_FORMAT_BC2_UNORM:
   case DXGI_FORMAT_BC2_UNORM_SRGB:
   case DXGI_FORMAT_BC3_TYPELESS:
   case DXGI_FORMAT_BC3_UNORM:
   case DXGI_FORMAT_BC3_UNORM_SRGB:
   case DXGI_FORMAT_BC4_TYPELESS:
   case DXGI_FORMAT_BC4_UNORM:
   case DXGI_FORMAT_BC4_SNORM:
   case DXGI_FORMAT_BC5_TYPELESS:
   case DXGI_FORMAT_BC5_UNORM:
   case DXGI_FORMAT_BC5_SNORM:
   case DXGI_FORMAT_BC6H_TYPELESS:
   case DXGI_FORMAT_BC6H_UF16:
   case DXGI_FORMAT_BC6H_SF16:
   case DXGI_FORMAT_BC7_TYPELESS:
   case DXGI_FORMAT_BC7_UNORM:
   case DXGI_FORMAT_BC7_UNORM_SRGB:
      return false;
   default:
      return true;
   }
}

/* 格式是不是深度模板。D3D 用户态驱动不共享深度模板，副本路线整族拒绝。 */
static inline bool
stw_dxinterop_format_is_depth(unsigned format, enum stw_dxinterop_api api)
{
   if (api == STW_DXINTEROP_API_D3D9EX) {
      switch (format) {
      case D3DFMT_D16_LOCKABLE:
      case D3DFMT_D16:
      case D3DFMT_D32:
      case D3DFMT_D15S1:
      case D3DFMT_D24S8:
      case D3DFMT_D24X8:
      case D3DFMT_D24X4S4:
      case D3DFMT_D32F_LOCKABLE:
      case D3DFMT_D24FS8:
         return true;
      default:
         return false;
      }
   }

   switch (format) {
   case DXGI_FORMAT_D16_UNORM:
   case DXGI_FORMAT_D24_UNORM_S8_UINT:
   case DXGI_FORMAT_D32_FLOAT:
   case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
      return true;
   default:
      return false;
   }
}

/* D3D9 的压缩格式。StretchRect 的两侧都不能是压缩表面。 */
static inline bool
stw_dxinterop_d3d9_format_is_compressed(unsigned format)
{
   switch (format) {
   case D3DFMT_DXT1:
   case D3DFMT_DXT2:
   case D3DFMT_DXT3:
   case D3DFMT_DXT4:
   case D3DFMT_DXT5:
      return true;
   default:
      return false;
   }
}

/* 由原资源的描述给出副本的描述。返回 true 时 out 的字段可用来建副本；返回
 * false 时 out->reason 与 out->error 说明第一项不成立的判定项，注册阶段就拒绝，
 * 不等到锁定。
 *
 * D3D11 的副本同时带 SHARED 与 SHARED_NTHANDLE。两个位都要的原因有两处：电脑上
 * NVIDIA 驱动的实测是只带 SHARED_NTHANDLE 时 CreateTexture2D 返回 E_INVALIDARG
 * （0x80070057）；本项目 D3D UMD 的共享路径也要求 MiscFlags 带 SHARED
 * （UmdPolicy.h 的 SharedRejectFor 对不带 SHARED 与 SHARED_KEYEDMUTEX 的资源按
 * 非共享处理，SharedAllocShapeOk 再判二维、级数、层数与采样数）。
 * D3D11_RESOURCE_MISC_SHARED 的说明写它只适用于无 mip 的二维纹理，与这里带 mip
 * 的副本不一致；带 mip 的副本因此依赖驱动接受这一组合。
 * D3D10 的 d3d10.h 没有 SHARED_NTHANDLE，副本只用 SHARED 取全局句柄。
 * D3D9Ex 的副本是渲染目标表面或渲染目标纹理，建时带 pSharedHandle 取全局句柄。
 *
 * <stretch_from_textures> 是 D3D9 设备 D3DCAPS9.DevCaps2 的
 * D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES：源或目标是纹理表面时 StretchRect
 * 要求这一位 [网页: https://learn.microsoft.com/windows/win32/api/d3d9/nf-d3d9-idirect3ddevice9-stretchrect]。
 * 取不到 D3DCAPS9 与取到但没有这一位都按 CAPS_FAILED 拒绝，两种情况的取值由
 * stw_dxinterop_copy.c 分别写进日志。 */
static inline bool
stw_dxinterop_copy_plan_make(const struct stw_dxinterop_desc *desc,
                             bool stretch_from_textures,
                             struct stw_dxinterop_copy_plan *out)
{
   out->op = STW_DXINTEROP_COPY_OP_NONE;
   out->reason = STW_DXINTEROP_REASON_NONE;
   out->error = ERROR_SUCCESS;
   out->cube = false;
   out->format = desc->format;
   out->width = desc->width;
   out->height = desc->height;
   out->array_size = desc->array_size;
   out->mip_levels = desc->mip_levels > 0 ? desc->mip_levels : 1;
   out->bind_flags = 0;
   out->misc_flags = 0;
   out->usage = 0;
   out->sample_count = desc->sample_count > 0 ? desc->sample_count : 1;
   out->subresources = 1;

#define STW_DXINTEROP_COPY_REJECT(why_)                                        \
   do {                                                                        \
      out->op = STW_DXINTEROP_COPY_OP_NONE;                                    \
      out->reason = (why_);                                                    \
      out->error = stw_dxinterop_reason_error(why_);                           \
      return false;                                                            \
   } while (0)

   /* 副本经 CopyResource 或 StretchRect 整份搬运，多重采样的资源要先解析，
    * 两条路都做不到。 */
   if (out->sample_count > 1)
      STW_DXINTEROP_COPY_REJECT(STW_DXINTEROP_REASON_SAMPLES);

   /* 深度模板：D3D 用户态驱动不共享深度模板。 */
   if (stw_dxinterop_format_is_depth(desc->format, desc->api) ||
       (desc->bind_flags & STW_DXINTEROP_BIND_DEPTH_STENCIL) != 0)
      STW_DXINTEROP_COPY_REJECT(STW_DXINTEROP_REASON_DEPTH);

   if (desc->api == STW_DXINTEROP_API_D3D11 ||
       desc->api == STW_DXINTEROP_API_D3D10) {
      if (desc->kind != STW_DXINTEROP_DX_D3D11_TEXTURE2D &&
          desc->kind != STW_DXINTEROP_DX_D3D10_TEXTURE2D)
         STW_DXINTEROP_COPY_REJECT(STW_DXINTEROP_REASON_ROUTE);

      out->cube = (desc->misc_flags & STW_DXINTEROP_MISC_TEXTURECUBE) != 0;
      if (out->cube && out->array_size % 6 != 0)
         STW_DXINTEROP_COPY_REJECT(STW_DXINTEROP_REASON_SHAPE);

      out->op = out->cube ? STW_DXINTEROP_COPY_OP_SUBRESOURCE
                          : STW_DXINTEROP_COPY_OP_RESOURCE;
      out->usage = STW_DXINTEROP_USAGE_DEFAULT;
      out->bind_flags = STW_DXINTEROP_BIND_SHADER_RESOURCE;
      if (stw_dxinterop_dxgi_format_is_rt(desc->format))
         out->bind_flags |= STW_DXINTEROP_BIND_RENDER_TARGET;
      out->misc_flags = desc->api == STW_DXINTEROP_API_D3D11
                           ? STW_DXINTEROP_MISC_SHARED |
                                STW_DXINTEROP_MISC_SHARED_NTHANDLE
                           : STW_DXINTEROP_MISC_SHARED;
      out->subresources = out->op == STW_DXINTEROP_COPY_OP_SUBRESOURCE
                             ? out->mip_levels * out->array_size
                             : 1;
      return true;
   }

   if (desc->api == STW_DXINTEROP_API_D3D9EX) {
      /* 副本路线只收渲染目标：源不是渲染目标时两边没有可 StretchRect 的表面。 */
      if ((desc->usage & STW_DXINTEROP_D3DUSAGE_RENDERTARGET) == 0)
         STW_DXINTEROP_COPY_REJECT(STW_DXINTEROP_REASON_COPY_COMBINATION);
      if (desc->kind != STW_DXINTEROP_DX_D3D9_SURFACE &&
          desc->kind != STW_DXINTEROP_DX_D3D9_TEXTURE)
         STW_DXINTEROP_COPY_REJECT(STW_DXINTEROP_REASON_COPY_COMBINATION);
      if (stw_dxinterop_d3d9_format_is_compressed(desc->format))
         STW_DXINTEROP_COPY_REJECT(STW_DXINTEROP_REASON_COPY_COMBINATION);
      /* 源是纹理表面时 StretchRect 要求 D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES。
       * 取不到 D3DCAPS9 与取到但没有这一位是两件事，都判 CAPS_FAILED，取值由
       * stw_dxinterop_copy.c 分别写进日志。 */
      if (desc->kind == STW_DXINTEROP_DX_D3D9_TEXTURE && !stretch_from_textures)
         STW_DXINTEROP_COPY_REJECT(STW_DXINTEROP_REASON_CAPS_FAILED);

      out->op = STW_DXINTEROP_COPY_OP_STRETCH_RECT;
      out->usage = STW_DXINTEROP_D3DUSAGE_RENDERTARGET;
      /* D3D9 没有绑定标志。这两项只用来给导入的 pipe 资源定用途：副本是渲染目
       * 标，也能作采样源。 */
      out->bind_flags = STW_DXINTEROP_BIND_SHADER_RESOURCE |
                        STW_DXINTEROP_BIND_RENDER_TARGET;
      out->subresources = out->mip_levels;
      return true;
   }

   STW_DXINTEROP_COPY_REJECT(STW_DXINTEROP_REASON_ROUTE);

#undef STW_DXINTEROP_COPY_REJECT
}

/* 两台设备之间的同步路线。每台互操作设备在第一次锁定时选定一次，之后不再改变。
 * 判定与 COM 调用分开：这里只按"设备能不能建共享栅栏、GL 能不能导入它"选路，
 * 建栅栏、导入与推点值在 stw_dxinterop_sync.c。 */
enum stw_dxinterop_sync_path {
   STW_DXINTEROP_SYNC_PATH_NONE = 0,
   /* 一个 D3D 栅栏，两侧交替推同一个时间线的点，GPU 一侧互相等待。 */
   STW_DXINTEROP_SYNC_PATH_SHARED_FENCE,
   /* 事件查询：锁定时 CPU 等 D3D 此前的命令做完，解锁时 CPU 等 GL 做完。 */
   STW_DXINTEROP_SYNC_PATH_EVENT_QUERY,
};

static inline const char *
stw_dxinterop_sync_path_name(enum stw_dxinterop_sync_path path)
{
   switch (path) {
   case STW_DXINTEROP_SYNC_PATH_NONE:
      return "none";
   case STW_DXINTEROP_SYNC_PATH_SHARED_FENCE:
      return "shared fence";
   case STW_DXINTEROP_SYNC_PATH_EVENT_QUERY:
      return "event query";
   }

   return "unknown";
}

/* 选路。两个条件缺一不可：D3D 一侧建成了可共享的栅栏，GL 一侧把它导入成时间线
 * 信号量。只建成一侧时栅栏上的点没有等待方或没有信号方，等于不同步，因此退到
 * 事件查询。 */
static inline enum stw_dxinterop_sync_path
stw_dxinterop_sync_path_pick(bool fence_available, bool gl_import_available)
{
   return fence_available && gl_import_available
             ? STW_DXINTEROP_SYNC_PATH_SHARED_FENCE
             : STW_DXINTEROP_SYNC_PATH_EVENT_QUERY;
}

/* 共享栅栏的下一个点值。点从 0 起，两侧交替推：锁定推一次、解锁推一次。点值不回
 * 绕：最后一个可用的点是 UINT64_MAX - 1，之后再取点返回 false。UINT64_MAX 是设备
 * 丢失时栅栏的完成值，不能用作等待或信号的点。 */
static inline bool
stw_dxinterop_point_next(uint64_t last, uint64_t *next)
{
   if (last >= UINT64_MAX - 1)
      return false;

   *next = last + 1;
   return true;
}

/* 锁定与解锁。规范要求"全部成功或全部不变"：先按调用前的状态逐个核，任何一项
 * 不成立时整组不改。 */
enum stw_dxinterop_lock_op {
   STW_DXINTEROP_LOCK = 0,
   STW_DXINTEROP_UNLOCK,
};

/* 一个对象在本次调用前的状态。valid 为假表示句柄不是已注册的互操作对象；
 * same_device 为假表示它属于别的互操作设备。 */
struct stw_dxinterop_lock_item {
   bool valid;
   bool same_device;
   bool locked;
};

enum stw_dxinterop_lock_status {
   STW_DXINTEROP_LOCK_OK = 0,
   STW_DXINTEROP_LOCK_BUSY,           /* 锁定：对象已锁定 */
   STW_DXINTEROP_LOCK_NOT_LOCKED,     /* 解锁：对象未锁定 */
   STW_DXINTEROP_LOCK_INVALID_HANDLE, /* 句柄不是已注册的互操作对象 */
   STW_DXINTEROP_LOCK_OTHER_DEVICE,   /* 对象属于别的互操作设备 */
};

static inline DWORD
stw_dxinterop_lock_status_error(enum stw_dxinterop_lock_status status)
{
   switch (status) {
   case STW_DXINTEROP_LOCK_OK:
      return ERROR_SUCCESS;
   case STW_DXINTEROP_LOCK_BUSY:
      return ERROR_BUSY;
   case STW_DXINTEROP_LOCK_NOT_LOCKED:
      return ERROR_NOT_LOCKED;
   case STW_DXINTEROP_LOCK_INVALID_HANDLE:
   case STW_DXINTEROP_LOCK_OTHER_DEVICE:
      return ERROR_INVALID_DATA;
   }

   return ERROR_INVALID_DATA;
}

struct stw_dxinterop_lock_result {
   enum stw_dxinterop_lock_status status;
   DWORD error;
   /* 第一处不成立的对象在数组中的序号。 */
   unsigned index;
};

/* 判一组对象能否锁定（op 为 LOCK）或解锁（op 为 UNLOCK），并按"全部成功或全部
 * 不变"改写每个 item 的状态：任一对象不成立时整组保持原状、返回 false，out 写
 * 第一处不成立的原因与序号；全部成立时把每个 item 的 locked 改成目标值并返回
 * true。同步失败时入口不把 item 的目标状态抄进对象，因此对象也保持原状。 */
static inline bool
stw_dxinterop_lock_group(enum stw_dxinterop_lock_op op,
                         struct stw_dxinterop_lock_item *items, unsigned count,
                         struct stw_dxinterop_lock_result *out)
{
   out->status = STW_DXINTEROP_LOCK_OK;
   out->error = ERROR_SUCCESS;
   out->index = 0;

   for (unsigned i = 0; i < count; i++) {
      enum stw_dxinterop_lock_status status;

      if (!items[i].valid)
         status = STW_DXINTEROP_LOCK_INVALID_HANDLE;
      else if (!items[i].same_device)
         status = STW_DXINTEROP_LOCK_OTHER_DEVICE;
      else if (op == STW_DXINTEROP_LOCK && items[i].locked)
         status = STW_DXINTEROP_LOCK_BUSY;
      else if (op == STW_DXINTEROP_UNLOCK && !items[i].locked)
         status = STW_DXINTEROP_LOCK_NOT_LOCKED;
      else
         continue;

      out->status = status;
      out->error = stw_dxinterop_lock_status_error(status);
      out->index = i;
      return false;
   }

   for (unsigned i = 0; i < count; i++)
      items[i].locked = op == STW_DXINTEROP_LOCK;

   return true;
}

/* 副本路线的复制方向。锁定时 GL 要读资源，除 WRITE_DISCARD 外都要先把原资源
 * 复制到副本（WRITE_DISCARD 表示原内容可以丢，跳过这次复制）；解锁时 D3D 要读
 * 回资源，除 READ_ONLY 外都要把副本复制回原资源（READ_ONLY 表示 GL 没有写）。
 * 复制与同步的先后由入口排：锁定时复制排在推栅栏点之前，解锁时排在等栅栏点
 * 之后。 */
enum stw_dxinterop_copy_dir {
   STW_DXINTEROP_COPY_DIR_NONE = 0,
   /* 原资源 -> 副本，锁定方向。 */
   STW_DXINTEROP_COPY_DIR_TO_COPY,
   /* 副本 -> 原资源，解锁方向。 */
   STW_DXINTEROP_COPY_DIR_TO_ORIGINAL,
};

static inline enum stw_dxinterop_copy_dir
stw_dxinterop_copy_direction(enum stw_dxinterop_access access,
                             enum stw_dxinterop_lock_op op)
{
   if (op == STW_DXINTEROP_LOCK)
      return access != STW_DXINTEROP_ACCESS_WRITE_DISCARD
                ? STW_DXINTEROP_COPY_DIR_TO_COPY
                : STW_DXINTEROP_COPY_DIR_NONE;

   return access != STW_DXINTEROP_ACCESS_READ_ONLY
             ? STW_DXINTEROP_COPY_DIR_TO_ORIGINAL
             : STW_DXINTEROP_COPY_DIR_NONE;
}

static inline const char *
stw_dxinterop_copy_dir_name(enum stw_dxinterop_copy_dir dir)
{
   switch (dir) {
   case STW_DXINTEROP_COPY_DIR_NONE:
      return "none";
   case STW_DXINTEROP_COPY_DIR_TO_COPY:
      return "original to copy";
   case STW_DXINTEROP_COPY_DIR_TO_ORIGINAL:
      return "copy to original";
   }

   return "unknown";
}

/* 导入 pipe 资源时用的绑定标志（STW_DXINTEROP_BIND_*）。D3D11 与 D3D10 的描述
 * 自带 BindFlags，原样用。D3D9 的描述没有 BindFlags，用途在 Usage 里：
 * D3DUSAGE_RENDERTARGET 是渲染目标，D3DUSAGE_DEPTHSTENCIL 是深度模板；纹理、
 * 立方体纹理与体积纹理在 D3D9 里总能采样，加采样位。D3D9 的表面在 D3D9 里
 * 不能采样，这里不加；表面注册成 GL 纹理时由 stw_dxinterop_gl_bind_flags 按
 * GL 目标补采样位。不给渲染目标位时，GL 把导入的纹理挂到帧缓冲对象上，
 * st_atom_framebuffer.c 的断言（颜色附件的资源必须带 PIPE_BIND_RENDER_TARGET）
 * 失败，进程中止。 */
static inline unsigned
stw_dxinterop_import_bind_flags(const struct stw_dxinterop_desc *desc)
{
   unsigned bind = 0;

   if (desc->api != STW_DXINTEROP_API_D3D9EX)
      return desc->bind_flags;

   if ((desc->usage & STW_DXINTEROP_D3DUSAGE_RENDERTARGET) != 0)
      bind |= STW_DXINTEROP_BIND_RENDER_TARGET;
   if ((desc->usage & STW_DXINTEROP_D3DUSAGE_DEPTHSTENCIL) != 0)
      bind |= STW_DXINTEROP_BIND_DEPTH_STENCIL;
   if (desc->kind == STW_DXINTEROP_DX_D3D9_TEXTURE ||
       desc->kind == STW_DXINTEROP_DX_D3D9_CUBE_TEXTURE ||
       desc->kind == STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE)
      bind |= STW_DXINTEROP_BIND_SHADER_RESOURCE;

   return bind;
}

/* 导入时按 GL 目标在 D3D 绑定标志（STW_DXINTEROP_BIND_*）上补的用途。注册成
 * GL 纹理的资源都可能被 GL 采样，总补采样位，与副本路线的副本（采样加渲染目
 * 标）一致；渲染缓冲只挂到帧缓冲对象上，补渲染目标位。缓冲（GL_NONE）不补；
 * 结果为 0 时补采样位，导入的资源至少有一种用途。 */
static inline unsigned
stw_dxinterop_gl_bind_flags(unsigned dx_bind_flags, GLenum gl_type)
{
   unsigned bind = dx_bind_flags;

   if (gl_type == GL_RENDERBUFFER)
      bind |= STW_DXINTEROP_BIND_RENDER_TARGET;
   else if (gl_type != GL_NONE)
      bind |= STW_DXINTEROP_BIND_SHADER_RESOURCE;
   if ((bind & (STW_DXINTEROP_BIND_SHADER_RESOURCE |
                STW_DXINTEROP_BIND_RENDER_TARGET |
                STW_DXINTEROP_BIND_DEPTH_STENCIL)) == 0)
      bind |= STW_DXINTEROP_BIND_SHADER_RESOURCE;

   return bind;
}

/* 互操作设备的 D3D 版本，由设备回答了哪些接口决定。D3D10 与 D3D10.1 设备由
 * D3D11 运行时实现，对 ID3D11Device 与 ID3D10Device 都回答成功；D3D11 设备对
 * ID3D10Device 回答 E_NOINTERFACE。因此先认 ID3D10Device：反过来先认
 * ID3D11Device 时，D3D10 设备会被当成 D3D11 设备，其资源按 D3D11 取描述，
 * 同步也走 D3D11 的共享栅栏，而这台设备的立即上下文不接受栅栏信号。 */
static inline enum stw_dxinterop_api
stw_dxinterop_api_pick(bool answers_d3d10, bool answers_d3d11,
                       bool answers_d3d9ex)
{
   if (answers_d3d10)
      return STW_DXINTEROP_API_D3D10;
   if (answers_d3d11)
      return STW_DXINTEROP_API_D3D11;
   if (answers_d3d9ex)
      return STW_DXINTEROP_API_D3D9EX;
   return STW_DXINTEROP_API_NONE;
}

/* GL 名字在当前上下文命名空间里的状态。缓冲与渲染缓冲的 glGen* 只在名字表里
 * 放一个所有名字共用的静态占位对象（bufferobj.c 的 DummyBufferObject、
 * fbobject.c 的 DummyRenderbuffer），名字第一次绑定时才换成真对象。真对象的
 * Name 等于它在名字表里的键；占位对象是清零的静态结构，Name 为 0。
 * bufferobj.c 的 delete_buffers 按同一条不变式断言（Name 等于键，或者是占位对象）。纹
 * 理的 glGenTextures 直接建真对象，不经过本判定。 */
enum stw_dxinterop_name_state {
   STW_DXINTEROP_NAME_MISSING = 0, /* 名字表里没有这个名字 */
   STW_DXINTEROP_NAME_PLACEHOLDER, /* glGen* 保留了名字，对象还没有建 */
   STW_DXINTEROP_NAME_OBJECT,      /* 名字上已有真对象 */
};

/* found 为名字表里查到了条目，object_name 为该条目的 Name 字段。 */
static inline enum stw_dxinterop_name_state
stw_dxinterop_name_state_of(bool found, unsigned object_name, unsigned name)
{
   if (!found)
      return STW_DXINTEROP_NAME_MISSING;
   return object_name == name ? STW_DXINTEROP_NAME_OBJECT
                              : STW_DXINTEROP_NAME_PLACEHOLDER;
}

static inline const char *
stw_dxinterop_name_state_name(enum stw_dxinterop_name_state state)
{
   switch (state) {
   case STW_DXINTEROP_NAME_MISSING:
      return "missing";
   case STW_DXINTEROP_NAME_PLACEHOLDER:
      return "generated, no object yet";
   case STW_DXINTEROP_NAME_OBJECT:
      return "object";
   }

   return "unknown";
}

/* 注册时对缓冲名或渲染缓冲名的处置。照 GL 自己第一次绑定名字的做法
 * （bufferobj.c 的 handle_bind_buffer_gen、fbobject.c 的 bind_renderbuffer）：
 * 占位对象换成新建的真对象并写回名字表，不往共用的占位对象里写任何字段；核心
 * 档里没有经 glGen* 保留过的名字拒绝，兼容档里照 GL 的规则新建。 */
enum stw_dxinterop_name_action {
   STW_DXINTEROP_NAME_USE = 0, /* 用名字上已有的对象 */
   STW_DXINTEROP_NAME_CREATE,  /* 新建对象并写进名字表 */
   STW_DXINTEROP_NAME_REFUSE,  /* 拒绝：核心档里名字没有保留过 */
};

static inline enum stw_dxinterop_name_action
stw_dxinterop_name_bind_action(enum stw_dxinterop_name_state state,
                               bool core_profile)
{
   switch (state) {
   case STW_DXINTEROP_NAME_OBJECT:
      return STW_DXINTEROP_NAME_USE;
   case STW_DXINTEROP_NAME_PLACEHOLDER:
      return STW_DXINTEROP_NAME_CREATE;
   case STW_DXINTEROP_NAME_MISSING:
      break;
   }

   return core_profile ? STW_DXINTEROP_NAME_REFUSE : STW_DXINTEROP_NAME_CREATE;
}

/* 注销时是否解除名字上的绑定。只有名字上仍是真对象、且对象的存储仍是本次注册
 * 接上的那份资源时才解除：应用可以在注销之前删除名字，名字随后可能被
 * glGen* 重新发出、接上别的存储，这时动它会清掉另一个对象的内容。占位对象与
 * 查不到的名字都不动。 */
static inline bool
stw_dxinterop_name_unbind(enum stw_dxinterop_name_state state,
                          bool storage_is_ours)
{
   return state == STW_DXINTEROP_NAME_OBJECT && storage_is_ours;
}

/* GL 名字接不上资源的原因，用于注册的拒绝日志。 */
enum stw_dxinterop_name_fault {
   STW_DXINTEROP_NAME_FAULT_NONE = 0,
   STW_DXINTEROP_NAME_FAULT_NOT_GENERATED, /* 核心档里名字没有经 glGen* 保留 */
   STW_DXINTEROP_NAME_FAULT_TARGET,        /* 纹理名已绑到别的目标 */
   STW_DXINTEROP_NAME_FAULT_STORAGE,       /* 名字上已有存储或不变存储 */
   STW_DXINTEROP_NAME_FAULT_FORMAT,        /* 资源格式没有对应的 GL 格式 */
   STW_DXINTEROP_NAME_FAULT_IMAGE,         /* 纹理某个面的图像取不到 */
   STW_DXINTEROP_NAME_FAULT_NO_MEMORY,     /* 新建 GL 对象时内存不足 */
};

static inline const char *
stw_dxinterop_name_fault_name(enum stw_dxinterop_name_fault fault)
{
   switch (fault) {
   case STW_DXINTEROP_NAME_FAULT_NONE:
      return "none";
   case STW_DXINTEROP_NAME_FAULT_NOT_GENERATED:
      return "the name was not generated by glGen* (core profile)";
   case STW_DXINTEROP_NAME_FAULT_TARGET:
      return "the texture name is bound to another target";
   case STW_DXINTEROP_NAME_FAULT_STORAGE:
      return "the name already has storage";
   case STW_DXINTEROP_NAME_FAULT_FORMAT:
      return "the resource format has no GL format";
   case STW_DXINTEROP_NAME_FAULT_IMAGE:
      return "a texture image cannot be created";
   case STW_DXINTEROP_NAME_FAULT_NO_MEMORY:
      return "out of memory while creating the GL object";
   }

   return "unknown";
}

/* 错误码的名字，用于拒绝日志的末尾。表外的错误码返回 "unknown"。 */
static inline const char *
stw_dxinterop_error_name(DWORD error)
{
   switch (error) {
   case ERROR_SUCCESS:
      return "ERROR_SUCCESS";
   case ERROR_INVALID_HANDLE:
      return "ERROR_INVALID_HANDLE";
   case ERROR_INVALID_PARAMETER:
      return "ERROR_INVALID_PARAMETER";
   case ERROR_INVALID_DATA:
      return "ERROR_INVALID_DATA";
   case ERROR_NOT_SUPPORTED:
      return "ERROR_NOT_SUPPORTED";
   case ERROR_OPEN_FAILED:
      return "ERROR_OPEN_FAILED";
   case ERROR_BUSY:
      return "ERROR_BUSY";
   case ERROR_LOCK_FAILED:
      return "ERROR_LOCK_FAILED";
   case ERROR_NOT_LOCKED:
      return "ERROR_NOT_LOCKED";
   case ERROR_NOT_ENOUGH_MEMORY:
      return "ERROR_NOT_ENOUGH_MEMORY";
   default:
      return "unknown";
   }
}

#ifdef __cplusplus
}
#endif

#endif /* STW_DXINTEROP_RULES_H */
