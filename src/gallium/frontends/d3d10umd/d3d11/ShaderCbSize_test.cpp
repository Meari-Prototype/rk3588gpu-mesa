/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * ShaderCbSize_test.cpp --
 *   直接调用 Shader.cpp 编译进 libd3d10umd 的 10.x SetConstantBuffers 入口
 *   （VsSetConstantBuffers / PsSetConstantBuffers / GsSetConstantBuffers）与
 *   11.x VsSetConstantBuffers11_1，核对绑下去的 pipe_constant_buffer::buffer_size
 *   统一走 ResourceD3dBytes：
 *     1. 带顶点缓冲 32 KiB 零尾巴的资源：width0 = d3d_bytes + 32768，10.x 与 11.x
 *        绑下去的 buffer_size 都严格等于 d3d_bytes，不把零尾巴算进 CB 有效长度；
 *     2. 普通无尾巴资源（d3d_bytes == width0）：buffer_size == width0；
 *     3. 未填 d3d_bytes（0）的回退资源：退回 width0；
 *     4. 空句柄或空 pipe_resource：buffer == NULL 且 buffer_size == 0。
 *
 *   构建：src/gallium/frontends/d3d10umd/meson.build，只在 with_tests 与
 *   with_gallium_panfrost 打开时注册（与同目录其它单测同一条件）。
 * 文档：D11-PIPE
 */

#include <stdio.h>
#include <string.h>

#include "State.h"
#include "Shader.h"
#include "VbRobustPolicy.h"

void APIENTRY VsSetConstantBuffers11_1(D3D10DDI_HDEVICE hDevice,
                                       UINT StartBuffer,
                                       UINT NumBuffers,
                                       const D3D10DDI_HRESOURCE *phBuffers,
                                       const UINT *pFirstConstant,
                                       const UINT *pNumConstants);

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         fflush(stderr); \
         ++g_failures; \
      } \
   } while (0)

struct CbCall {
   mesa_shader_stage stage;
   unsigned index;
   struct pipe_resource *buffer;
   unsigned offset;
   unsigned size;
};

struct FakeCbPipe {
   struct pipe_context base;
   struct CbCall calls[32];
   unsigned count;
};

static void
FakeSetConstantBuffer(struct pipe_context *pipe,
                      mesa_shader_stage shader,
                      uint index,
                      const struct pipe_constant_buffer *cb)
{
   FakeCbPipe *fp = reinterpret_cast<FakeCbPipe *>(pipe);

   if (fp->count < (unsigned)(sizeof(fp->calls) / sizeof(fp->calls[0]))) {
      struct CbCall &dst = fp->calls[fp->count++];
      dst.stage = shader;
      dst.index = index;
      dst.buffer = cb ? cb->buffer : NULL;
      dst.offset = cb ? cb->buffer_offset : 0u;
      dst.size = cb ? cb->buffer_size : 0u;
   }
}

static void
test_set_constant_buffers_uses_resource_d3d_bytes(void)
{
   FakeCbPipe fp;
   memset(&fp, 0, sizeof fp);
   fp.base.set_constant_buffer = &FakeSetConstantBuffer;

   Device dev;
   memset(&dev, 0, sizeof dev);
   dev.pipe = &fp.base;

   D3D10DDI_HDEVICE hDev;
   hDev.pDrvPrivate = &dev;

   /* 1) 带 32 KiB 零尾巴的资源：D3D 逻辑大小 256 B，底层 width0 = 256 + 32768 */
   struct pipe_resource pr_tail;
   memset(&pr_tail, 0, sizeof pr_tail);
   pr_tail.width0 = d3d10umd_vb::DescriptorBytes(256u, d3d10umd_vb::ZERO_TAIL_BYTES);
   Resource res_tail;
   memset(&res_tail, 0, sizeof res_tail);
   res_tail.resource = &pr_tail;
   res_tail.d3d_bytes = 256u;

   /* 2) 普通常量缓冲（无尾巴）：d3d_bytes == width0 == 512 */
   struct pipe_resource pr_plain;
   memset(&pr_plain, 0, sizeof pr_plain);
   pr_plain.width0 = 512u;
   Resource res_plain;
   memset(&res_plain, 0, sizeof res_plain);
   res_plain.resource = &pr_plain;
   res_plain.d3d_bytes = 512u;

   /* 3) 回退资源（d3d_bytes == 0）：按 width0 取 1024 */
   struct pipe_resource pr_fallback;
   memset(&pr_fallback, 0, sizeof pr_fallback);
   pr_fallback.width0 = 1024u;
   Resource res_fallback;
   memset(&res_fallback, 0, sizeof res_fallback);
   res_fallback.resource = &pr_fallback;
   res_fallback.d3d_bytes = 0u;

   /* 4) 空 pipe_resource 的壳资源 */
   Resource res_empty;
   memset(&res_empty, 0, sizeof res_empty);
   res_empty.resource = NULL;
   res_empty.d3d_bytes = 256u;

   D3D10DDI_HRESOURCE handles[5];
   handles[0].pDrvPrivate = &res_tail;
   handles[1].pDrvPrivate = &res_plain;
   handles[2].pDrvPrivate = &res_fallback;
   handles[3].pDrvPrivate = &res_empty;
   handles[4].pDrvPrivate = NULL;

   /* 10.x VS / PS / GS 三条路径 */
   fp.count = 0;
   VsSetConstantBuffers(hDev, 1u, 5u, handles);
   CHECK(fp.count == 5u);
   CHECK(fp.calls[0].stage == MESA_SHADER_VERTEX && fp.calls[0].index == 1u);
   CHECK(fp.calls[0].buffer == &pr_tail && fp.calls[0].offset == 0u && fp.calls[0].size == 256u);
   CHECK(fp.calls[0].size != pr_tail.width0);
   CHECK(fp.calls[1].index == 2u && fp.calls[1].buffer == &pr_plain && fp.calls[1].size == 512u);
   CHECK(fp.calls[2].index == 3u && fp.calls[2].buffer == &pr_fallback && fp.calls[2].size == 1024u);
   CHECK(fp.calls[3].index == 4u && fp.calls[3].buffer == NULL && fp.calls[3].size == 0u);
   CHECK(fp.calls[4].index == 5u && fp.calls[4].buffer == NULL && fp.calls[4].size == 0u);

   fp.count = 0;
   PsSetConstantBuffers(hDev, 0u, 1u, &handles[0]);
   CHECK(fp.count == 1u);
   CHECK(fp.calls[0].stage == MESA_SHADER_FRAGMENT && fp.calls[0].index == 0u);
   CHECK(fp.calls[0].buffer == &pr_tail && fp.calls[0].offset == 0u && fp.calls[0].size == 256u);

   fp.count = 0;
   GsSetConstantBuffers(hDev, 2u, 1u, &handles[0]);
   CHECK(fp.count == 1u);
   CHECK(fp.calls[0].stage == MESA_SHADER_GEOMETRY && fp.calls[0].index == 2u);
   CHECK(fp.calls[0].buffer == &pr_tail && fp.calls[0].offset == 0u && fp.calls[0].size == 256u);

   /* 对照 11.x 无偏移无个数路径：与 10.x 绑定出的 buffer_size 完全一致 */
   fp.count = 0;
   VsSetConstantBuffers11_1(hDev, 1u, 5u, handles, NULL, NULL);
   CHECK(fp.count == 5u);
   CHECK(fp.calls[0].size == 256u);
   CHECK(fp.calls[1].size == 512u);
   CHECK(fp.calls[2].size == 1024u);
   CHECK(fp.calls[3].size == 0u);
   CHECK(fp.calls[4].size == 0u);
}

int
main(void)
{
   test_set_constant_buffers_uses_resource_d3d_bytes();

   if (g_failures) {
      fprintf(stderr, "d3d10umd_shader_cb_size: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("d3d10umd_shader_cb_size: all passed\n");
   return 0;
}
