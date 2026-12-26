/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9UserMem_test.cpp --
 *    D3D9UserMem.h（CreateResource2 的用户内存资源）的单测。输入：
 *      - 开发板实测（ILSpy x64 与 ARM64，WPF 经 D3D9Ex 渲染）：驱动日志
 *        `CreateResource2 refused ... field=Flags2 value=0x00000002
 *        reason=user-memory format=21 pool=1 surfaces=1 levels=0
 *        flags=0x00000000`（
 *        keepr-ilspy-x64/d3d10umd-6692.log）。这一形态必须收下；日志没有写
 *        宽高与行距，宽高取一个奇数宽度（37×5）以覆盖"行距不按 4 对齐"的
 *        情形，行距按文档（宽度乘每像素字节数）、SysMemPitch 为 0 与带填充
 *        三种各传入一遍。
 *      - D3DDDI_POOL 的每个取值与枚举外的 0 [SDK: shared/d3dukmdt.h 的
 *        D3DDDI_POOL]：只有 SYSTEMMEM（1）收。
 *    "写入后读回内容一致"按驱动对这类资源的三条访问路径逐字节核对：Lock 写
 *    （地址换算 TexelOffset）后程序按自己的行距读到同样的值；驱动作为拷贝源
 *    按布局读出一块矩形与程序写的一致；驱动回读写进程序内存后，程序按自己的
 *    行距读到，行尾填充字节不被访问。
 *    只含纯头，不链接 gallium（注册见 src/gallium/frontends/d3d10umd/hosttest/meson.build）。
 * 文档：D9-RES-ALLOC
 */
#include "D3D9UserMem.h"

#include <stdio.h>
#include <string.h>
#include <vector>

static int failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++failures; \
      } \
   } while (0)

using namespace d3d10umd_d9usermem;

/* 开发板实测的形态：pool=1、surfaces=1、levels=0、flags=0。 */
static Request
BoardRequest(void)
{
   Request r;
   memset(&r, 0, sizeof(r));
   r.pool = POOL_SYSTEMMEM;
   r.surf_count = 1;
   r.mip_levels = 0;
   return r;
}

/* 程序内存按 app_pitch 摆放一张 width×height 的 A8R8G8B8 图，验证三条访问
 * 路径。sys_pitch 是运行时交来的 SysMemPitch（0 表示没给）。 */
static void
CheckRoundTrip(uint32_t width, uint32_t height, uint32_t app_pitch,
               uint32_t sys_pitch)
{
   const uint32_t bpp = 4;
   const uint32_t row_bytes = width * bpp;
   std::vector<uint8_t> app((size_t)app_pitch * height + 16, 0xcd);

   Layout l;
   CHECK(SurfaceLayout(app.data(), sys_pitch, 0, row_bytes, height, 1,
                       row_bytes, &l) == USERMEM_OK);
   CHECK(l.pitch == app_pitch);
   CHECK(l.size == (size_t)app_pitch * (height - 1) + row_bytes);

   /* 路径 1：Lock 写，程序读。 */
   for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
         const uint32_t v = 0xff000000u | (y << 8) | x;
         memcpy(app.data() + TexelOffset(l, x, y, 0, bpp), &v, 4);
      }
   }
   for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
         uint32_t v;
         memcpy(&v, app.data() + (size_t)y * app_pitch + (size_t)x * bpp, 4);
         CHECK(v == (0xff000000u | (y << 8) | x));
      }
      /* 行尾填充不被写。 */
      for (uint32_t b = row_bytes; b < app_pitch; ++b)
         CHECK(app[(size_t)y * app_pitch + b] == 0xcd);
   }

   /* 路径 2：驱动作拷贝源，读 (1,1) 起 3×2 的矩形（图小于 4×3 时读整张）。 */
   const uint32_t rx = width >= 4 && height >= 3 ? 1 : 0;
   const uint32_t ry = rx;
   const uint32_t rw = rx ? 3 : width;
   const uint32_t rh = rx ? 2 : height;
   std::vector<uint32_t> rect((size_t)rw * rh);
   for (uint32_t y = 0; y < rh; ++y)
      memcpy(&rect[(size_t)y * rw],
             app.data() + TexelOffset(l, rx, ry + y, 0, bpp), rw * bpp);
   for (uint32_t y = 0; y < rh; ++y)
      for (uint32_t x = 0; x < rw; ++x)
         CHECK(rect[(size_t)y * rw + x] ==
               (0xff000000u | ((ry + y) << 8) | (rx + x)));

   /* 路径 3：驱动回读写进程序内存（整张图换成另一组值）。 */
   for (uint32_t y = 0; y < height; ++y) {
      std::vector<uint32_t> row(width);
      for (uint32_t x = 0; x < width; ++x)
         row[x] = 0x00ff0000u ^ (y * 131u + x);
      memcpy(app.data() + TexelOffset(l, 0, y, 0, bpp), row.data(),
             row_bytes);
   }
   for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
         uint32_t v;
         memcpy(&v, app.data() + (size_t)y * app_pitch + (size_t)x * bpp, 4);
         CHECK(v == (0x00ff0000u ^ (y * 131u + x)));
      }
      for (uint32_t b = row_bytes; b < app_pitch; ++b)
         CHECK(app[(size_t)y * app_pitch + b] == 0xcd);
   }
   /* 跨度之外（最后一行之后）不被访问。 */
   for (size_t i = l.size; i < app.size(); ++i)
      CHECK(app[i] == 0xcd);
}

int
main(void)
{
   /* 1. 形态：开发板实测的那一项收下。 */
   const Request board = BoardRequest();
   CHECK(Plan(board) == USERMEM_OK);

   /* 二维纹理单层（文档写明的形态）收。 */
   Request tex = board;
   tex.mip_levels = 1;
   CHECK(Plan(tex) == USERMEM_OK);

   /* D3DDDI_POOL 逐值：0（枚举外）、1 SYSTEMMEM、2 VIDEOMEMORY、
    * 3 LOCALVIDMEM、4 NONLOCALVIDMEM、5 STAGINGMEM。 */
   for (unsigned pool = 0; pool <= 5; ++pool) {
      Request r = board;
      r.pool = pool;
      CHECK(Plan(r) == (pool == POOL_SYSTEMMEM ? USERMEM_OK :
                                                 USERMEM_NOT_SYSTEMMEM));
   }

   Request r = board;
   r.surf_count = 0;
   CHECK(Plan(r) == USERMEM_NO_SURFACES);
   r = board; r.vertex_or_index_buffer = true;
   CHECK(Plan(r) == USERMEM_SHAPE);
   r = board; r.cube_or_volume = true;
   CHECK(Plan(r) == USERMEM_SHAPE);
   r = board; r.render_target = true;
   CHECK(Plan(r) == USERMEM_SHAPE);
   r = board; r.depth_stencil = true;
   CHECK(Plan(r) == USERMEM_SHAPE);
   r = board; r.shared_resource = true;
   CHECK(Plan(r) == USERMEM_SHAPE);
   r = board; r.mip_levels = 2; r.surf_count = 2;
   CHECK(Plan(r) == USERMEM_MIP_CHAIN);
   r = board; r.surf_count = 6;
   CHECK(Plan(r) == USERMEM_MIP_CHAIN);

   /* 原因名都以 user-memory 开头，两两不同。 */
   for (unsigned i = 1; i < USERMEM_REASON_COUNT; ++i) {
      CHECK(strncmp(ReasonName((Reason)i), "user-memory", 11) == 0);
      for (unsigned j = i + 1; j < USERMEM_REASON_COUNT; ++j)
         CHECK(strcmp(ReasonName((Reason)i), ReasonName((Reason)j)) != 0);
   }
   CHECK(strcmp(ReasonName(USERMEM_OK), "ok") == 0);

   /* 2. 布局：指针为空、行距不够、片距不够。 */
   uint8_t dummy[64];
   Layout l;
   CHECK(SurfaceLayout(NULL, 0, 0, 148, 5, 1, 148, &l) ==
         USERMEM_NULL_POINTER);
   CHECK(SurfaceLayout(dummy, 144, 0, 148, 5, 1, 148, &l) == USERMEM_PITCH);
   CHECK(SurfaceLayout(dummy, 148, 148 * 4, 148, 5, 2, 148, &l) ==
         USERMEM_PITCH);
   /* SysMemPitch 为 0 时行距按文档取宽度乘每像素字节数，不按 4 字节对齐：
    * R5G6B5 37 像素宽，行距是 74；驱动缺省行距会对齐成 76，用它就错位。 */
   CHECK(SurfaceLayout(dummy, 0, 0, 74, 5, 1, 74, &l) == USERMEM_OK);
   CHECK(l.pitch == 74u && l.slice_pitch == 370u);
   CHECK(l.size == (size_t)74 * 4 + 74);
   /* 块压缩（DXT1 8×8：2×2 个块、每块 8 字节，一行块 16 字节、2 行块）。 */
   CHECK(SurfaceLayout(dummy, 0, 0, 16, 2, 1, 16, &l) == USERMEM_OK);
   CHECK(l.pitch == 16u && l.size == 32u);
   /* rows、depth 为 0 按 1 处理。 */
   CHECK(SurfaceLayout(dummy, 0, 0, 16, 0, 0, 16, &l) == USERMEM_OK);
   CHECK(l.size == 16u);

   /* 3. 写入后读回：开发板实测形态（A8R8G8B8，37×5）。 */
   CheckRoundTrip(37, 5, 37 * 4, 0);        /* SysMemPitch 没给，按文档 */
   CheckRoundTrip(37, 5, 37 * 4, 37 * 4);   /* SysMemPitch 等于文档值 */
   CheckRoundTrip(37, 5, 160, 160);         /* 带行尾填充 */
   CheckRoundTrip(1, 1, 4, 0);

   if (failures) {
      fprintf(stderr, "FAIL %d check(s)\n", failures);
      return 1;
   }
   printf("D3D9UserMem_test: ok\n");
   return 0;
}
