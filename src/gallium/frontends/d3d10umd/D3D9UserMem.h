/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9UserMem.h --
 *    CreateResource2 带 D3DDDI_RESOURCEFLAGS2.UserMemory（0x2）的资源：资源的
 *    存储就是程序给出的内存（每个子资源的 D3DDDI_SURFACEINFO.pSysMem，行距
 *    SysMemPitch）[SDK: shared/d3dukmdt.h 的 D3DDDI_SURFACEINFO 与
 *    D3DDDI_RESOURCEFLAGS2]。Windows Vista
 *    起的 D3D9 允许程序把自己的内存指针经 pSharedHandle 交给 CreateTexture，
 *    "This API wraps the supplied memory in a texture"；限制是池必须为
 *    D3DPOOL_SYSTEMMEM、只有一层 mip、行距等于宽度乘每像素字节数、内存在
 *    纹理用完之前不得释放 [网页: https://learn.microsoft.com/en-us/windows/
 *    win32/direct3d9/dx9lh 的 "Texture Creation in System Memory"；
 *    https://learn.microsoft.com/en-us/windows/win32/api/d3d9helper/
 *    nf-d3d9helper-idirect3ddevice9-createtexture 的 Remarks]。运行时以这一位
 *    交给驱动。离屏平面表面文档没有写，开发板实测 WPF（ILSpy）交来的正是
 *    flags=0x00000000、pool=1、format=21 的平面表面，按同一规则收。
 *    WPF 用它把软件栅格化的位图交给 D3D9：位图像素所在的内存直接建成表面，
 *    再经 UpdateSurface（DDI 的 TexBlt/Blt）拷进显存纹理；回读时方向相反。
 *    文档没有禁止程序在资源存续期间直接改这块内存，驱动不能在建资源时拷一份
 *    就算数：本驱动不为它建 GPU 资源，CPU 侧数据直接指向程序的内存，每次拷贝
 *    都从这块内存现读、回读也直接写进这块内存。
 *
 *    本头给出三样东西（D3D9Resource.cpp 调用，单测 D3D9UserMem_test.cpp）：
 *      1. 收不收：只收 SYSTEMMEM 池、单层的平面表面或二维纹理；其余形态各有
 *         原因名，入口按 DDI 返回 E_INVALIDARG 并写对象、字段与取值。
 *      2. 每个子资源的布局：行距取 SysMemPitch，为 0 时按文档取一行像素的
 *         字节数（宽度乘每像素字节数，不再按 4 字节对齐）；小于一行像素的
 *         字节数时拒；size 取程序内存里实际会被读写的跨度，不越过最后一行的
 *         像素末尾。
 *      3. Lock 与拷贝用的地址换算（与 D3D9Lock 的 CPU 路径同一公式）。
 *    不依赖 Windows、WDK 与 gallium 头：池与标志的取值写死并注明出处。
 * 文档：D9-RES-ALLOC
 */
#ifndef D3D10UMD_D3D9_USER_MEM_H
#define D3D10UMD_D3D9_USER_MEM_H

#include <stddef.h>
#include <stdint.h>

namespace d3d10umd_d9usermem {

/* D3DDDIPOOL_SYSTEMMEM [SDK: shared/d3dukmdt.h 的 D3DDDI_POOL]。 */
static const unsigned POOL_SYSTEMMEM = 1;

/* 资源形态（取自 D3DDDI_RESOURCEFLAGS 与 MipLevels，调用方填）。 */
struct Request {
   unsigned pool;
   unsigned surf_count;
   unsigned mip_levels;      /* 0 与 1 都是单层 */
   bool vertex_or_index_buffer;
   bool cube_or_volume;
   bool render_target;       /* RenderTarget、Primary、DiscardRenderTarget */
   bool depth_stencil;       /* ZBuffer */
   bool shared_resource;     /* SharedResource */
};

enum Reason {
   USERMEM_OK = 0,
   USERMEM_NOT_SYSTEMMEM,    /* 池不是 SYSTEMMEM */
   USERMEM_NO_SURFACES,      /* SurfCount 为 0 或 pSurfList 为空 */
   USERMEM_SHAPE,            /* 缓冲、立方体、体积、渲染目标、深度或共享资源 */
   USERMEM_MIP_CHAIN,        /* 多于一层 */
   USERMEM_NULL_POINTER,     /* 某个子资源的 pSysMem 为空 */
   USERMEM_PITCH,            /* SysMemPitch 或 SysMemSlicePitch 放不下一行/一片 */
   USERMEM_REASON_COUNT
};

/* 日志用的原因名（程序输出用英文；都以 user-memory 开头，开发板按这个前缀
 * 一次查全）。 */
inline const char *
ReasonName(Reason reason)
{
   switch (reason) {
   case USERMEM_OK:
      return "ok";
   case USERMEM_NOT_SYSTEMMEM:
      return "user-memory-not-systemmem-pool";
   case USERMEM_NO_SURFACES:
      return "user-memory-no-surfaces";
   case USERMEM_SHAPE:
      return "user-memory-unsupported-shape";
   case USERMEM_MIP_CHAIN:
      return "user-memory-mip-chain";
   case USERMEM_NULL_POINTER:
      return "user-memory-null-pointer";
   case USERMEM_PITCH:
      return "user-memory-pitch-too-small";
   default:
      return "user-memory-unknown";
   }
}

/* 1. 形态判定（逐个子资源的指针与行距在 SurfaceLayout 里判）。 */
inline Reason
Plan(const Request &r)
{
   if (r.pool != POOL_SYSTEMMEM)
      return USERMEM_NOT_SYSTEMMEM;
   if (r.surf_count == 0)
      return USERMEM_NO_SURFACES;
   if (r.vertex_or_index_buffer || r.cube_or_volume || r.render_target ||
       r.depth_stencil || r.shared_resource)
      return USERMEM_SHAPE;
   if (r.mip_levels > 1 || r.surf_count > 1)
      return USERMEM_MIP_CHAIN;
   return USERMEM_OK;
}

/* 2. 一个子资源在程序内存里的布局。row_bytes 是一行像素（块压缩格式是一行
 * 块）的字节数，rows 是行数（块压缩格式是块行数），depth 至少为 1；
 * default_pitch 是 SysMemPitch 为 0 时用的行距，调用方按文档传 row_bytes。 */
struct Layout {
   uint32_t pitch;
   uint32_t slice_pitch;
   size_t size;              /* 程序内存里会被读写的跨度 */
};

inline Reason
SurfaceLayout(const void *sys_mem, uint32_t sys_pitch,
              uint32_t sys_slice_pitch, uint32_t row_bytes, uint32_t rows,
              uint32_t depth, uint32_t default_pitch, Layout *out)
{
   if (!sys_mem)
      return USERMEM_NULL_POINTER;
   if (rows == 0)
      rows = 1;
   if (depth == 0)
      depth = 1;

   const uint32_t pitch = sys_pitch ? sys_pitch : default_pitch;
   if (pitch < row_bytes)
      return USERMEM_PITCH;

   const uint64_t min_slice = (uint64_t)pitch * rows;
   const uint64_t slice = sys_slice_pitch ? sys_slice_pitch : min_slice;
   if (slice < min_slice || slice > 0xffffffffull)
      return USERMEM_PITCH;

   out->pitch = pitch;
   out->slice_pitch = (uint32_t)slice;
   out->size = (size_t)(slice * (depth - 1) + (uint64_t)pitch * (rows - 1) +
                        row_bytes);
   return USERMEM_OK;
}

/* 3. 子资源内 (x, y, z) 像素的字节偏移（bpp 是每像素字节数）。 */
inline size_t
TexelOffset(const Layout &l, uint32_t x, uint32_t y, uint32_t z, uint32_t bpp)
{
   return (size_t)z * l.slice_pitch + (size_t)y * l.pitch + (size_t)x * bpp;
}

} /* namespace d3d10umd_d9usermem */

#endif /* D3D10UMD_D3D9_USER_MEM_H */
