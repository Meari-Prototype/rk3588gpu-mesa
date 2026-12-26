/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VbRobustPolicy_test.cpp --
 *    VbRobustPolicy.h（顶点缓冲越界取数的兜底口径）的 PC 单测。
 *    只测纯算术：零尾巴的字数、交给屏的资源宽度、一次绘制最远取到哪、判定落在
 *    哪一档。往缓冲里写零、绑定与绘制走 gallium，留给上板。
 *
 *    用例的数字取自本单的板上读数（WebGL CTS 的
 *    sdk/tests/conformance/rendering/out-of-bounds-array-buffers.html）：
 *      - 属性 1 的缓冲 24 B（6 个 float）、stride 16、vec4；
 *      - 两次绘制是 drawArrays(TRIANGLES, 6, 6) 与
 *        drawArrays(TRIANGLES, 1194, 6)，顶点号到 1199；
 *      - 越界距离 16 × 1199 + 16 − 24 = 19176 B，落进 32 KiB 的零尾巴；
 *      - 同一页单独跑时越界读打在未映射页上（page-klog.txt 第 34～38 行，
 *        "va 0000000011567a80 ... core 0 (shader) ... access READ"），即没有零
 *        尾巴时这一档是 FETCH_BEYOND_TAIL。
 * 文档：D11-PIPE
 */

#include "VbRobustPolicy.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

using namespace d3d10umd_vb;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* 资源宽度：D3D 的字节数加上尾巴；越过 32 位时饱和。 */
static void
test_descriptor_bytes(void)
{
   CHECK(DescriptorBytes(24, ZERO_TAIL_BYTES) == 24u + 32768u);
   CHECK(DescriptorBytes(0, 0) == 0u);
   CHECK(DescriptorBytes(9600, ZERO_TAIL_BYTES) == 9600u + 32768u);

   /* 尾巴为 0 时就是原样 */
   CHECK(DescriptorBytes(4096, 0) == 4096u);

   /* 32 位边界：不溢出回绕 */
   CHECK(DescriptorBytes(0xFFFFFFFFull, 0) == 0xFFFFFFFFu);
   CHECK(DescriptorBytes(0xFFFFFFFFull, ZERO_TAIL_BYTES) == 0xFFFFFFFFu);
   CHECK(DescriptorBytes(0xFFFFFF00ull, ZERO_TAIL_BYTES) == 0xFFFFFFFFu);
   CHECK(DescriptorBytes(0xFFFF0000ull, ZERO_TAIL_BYTES) == 0xFFFF0000u + 32768u);

   /* 32 KiB 这个数本身就是判据的一部分：改它要连同板上读数一起改 */
   CHECK(ZERO_TAIL_BYTES == 32768u);
}

/* 最远取数位置：offset + (first + count − 1) × stride + element。 */
static void
test_farthest_fetch(void)
{
   /* 缓冲之内：属性 0 的 200 个四边形，第一次绘制 first=6 count=6 stride=8 */
   CHECK(FarthestFetch(0, 8, 6, 6, 8) == 11u * 8u + 8u);
   /* 恰好等于缓冲末尾时算之内（判定用 <=） */
   CHECK(FarthestFetch(0, 8, 0, 3, 8) == 24u);

   /* 板上那一页的属性 1：24 B、stride 16、vec4、顶点号到 11 */
   CHECK(FarthestFetch(0, 16, 6, 6, 16) == 11u * 16u + 16u);
   /* 第二次绘制：顶点号到 1199，越界 19176 B */
   CHECK(FarthestFetch(0, 16, 1194, 6, 16) == 1199u * 16u + 16u);
   CHECK(FarthestFetch(0, 16, 1194, 6, 16) - 24u == 19176u);

   /* count 为 0 时只剩一个元素的长度（绘制本来就不画，这里只要不越界） */
   CHECK(FarthestFetch(0, 16, 1000000, 0, 16) == 16u);
   /* stride 为 0：所以顶点读同一处 */
   CHECK(FarthestFetch(8, 0, 1194, 6, 16) == 24u);
   /* 绑定偏移参与 */
   CHECK(FarthestFetch(64, 16, 0, 2, 16) == 64u + 16u + 16u);

   /* 32 位输入的乘积可以超过 32 位：按 64 位算，不回绕 */
   CHECK(FarthestFetch(0, 16, 0x10000000ull, 2, 16) > 0x10000000ull);
   CHECK(FarthestFetch(0, 16, 0x10000000ull, 2, 16) == (0x10000000ull + 1ull) * 16ull + 16ull);

   /* 饱和：不给出一个回绕后的小数 */
   CHECK(FarthestFetch(0, 0xFFFFFFFFu, 0xFFFFFFFFull, 0xFFFFFFFFull, 16) == UINT64_MAX);
   CHECK(FarthestFetch(0xFFFFFFFFu, 0xFFFFFFFFu, UINT64_MAX, 1, 0xFFFFFFFFu) == UINT64_MAX);
}

/* 判定三档。 */
static void
test_judge(void)
{
   /* 缓冲之内 */
   CHECK(Judge(9600, ZERO_TAIL_BYTES, 0, 8, 0, 1200, 8) == FETCH_IN_BOUNDS);
   CHECK(Judge(24, ZERO_TAIL_BYTES, 0, 16, 0, 1, 16) == FETCH_IN_BOUNDS);
   /* 第二个顶点：16 + 16 = 32 > 24，越过 8 B，靠尾巴 */
   CHECK(Judge(24, ZERO_TAIL_BYTES, 0, 16, 0, 2, 16) == FETCH_TAIL_COVERS);
   /* 8 B 的元素：16 + 8 = 24 恰好在之内（判定是 <=） */
   CHECK(Judge(24, ZERO_TAIL_BYTES, 0, 16, 0, 2, 8) == FETCH_IN_BOUNDS);

   /* 板上那一页：两次绘制都越过 24 B，但落在 32 KiB 的尾巴里 */
   CHECK(Judge(24, ZERO_TAIL_BYTES, 0, 16, 6, 6, 16) == FETCH_TAIL_COVERS);
   CHECK(Judge(24, ZERO_TAIL_BYTES, 0, 16, 1194, 6, 16) == FETCH_TAIL_COVERS);
   /* 尾巴的最后一字节之内仍算盖住，再多 1 B 就出界：越界到 32 B 处 */
   CHECK(Judge(24, 8, 0, 16, 1, 1, 16) == FETCH_TAIL_COVERS);   /* 32 = 24 + 8 */
   CHECK(Judge(24, 7, 0, 16, 1, 1, 16) == FETCH_BEYOND_TAIL);

   /* 没挂尾巴：越界就是出界（单独跑那一页打出页错误的读数） */
   CHECK(Judge(24, 0, 0, 16, 1194, 6, 16) == FETCH_BEYOND_TAIL);

   /* 越过零尾巴：索引值大到上万而属性缓冲只有几十字节 */
   CHECK(Judge(24, ZERO_TAIL_BYTES, 0, 16, 65535, 1, 16) == FETCH_BEYOND_TAIL);

   /* 绑定偏移比缓冲本身还大：不按"之内"算（上溢的反面） */
   CHECK(Judge(24, ZERO_TAIL_BYTES, 4096, 16, 0, 1, 16) == FETCH_TAIL_COVERS);
   CHECK(Judge(24, ZERO_TAIL_BYTES, 4096, 16, 100000, 1, 16) == FETCH_BEYOND_TAIL);
   CHECK(Judge(24, 0, 4096, 16, 0, 1, 16) == FETCH_BEYOND_TAIL);

   /* 0 字节的缓冲（没绑的槽指全零缓冲）：任何取数都靠尾巴 */
   CHECK(Judge(0, ZERO_TAIL_BYTES, 0, 16, 0, 1, 16) == FETCH_TAIL_COVERS);
   CHECK(Judge(0, 0, 0, 16, 0, 1, 16) == FETCH_BEYOND_TAIL);

   /* 判定名：日志用，改名字要连日志判据一起改 */
   CHECK(strcmp(FetchVerdictName(FETCH_IN_BOUNDS), "in bounds") == 0);
   CHECK(strcmp(FetchVerdictName(FETCH_TAIL_COVERS), "tail covers") == 0);
   CHECK(strcmp(FetchVerdictName(FETCH_BEYOND_TAIL), "beyond tail") == 0);
   CHECK(strcmp(FetchVerdictName((FetchVerdict)99), "?") == 0);
}

/* 一块挂了尾巴的顶点缓冲，D3D 那一侧的内容与尾巴互不影响：判定的分界正好落在
 * d3d_bytes 上，与尾巴大小无关地成立。 */
static void
test_boundary_is_the_d3d_size(void)
{
   const uint64_t d3d = 4096;

   for (unsigned tail = 0; tail <= 32768; tail += 4096) {
      /* 正好读完 D3D 的那一段：之内 */
      CHECK(Judge(d3d, tail, 0, 16, 0, d3d / 16, 16) == FETCH_IN_BOUNDS);
      /* 再读一个顶点：越过 D3D 的末尾，靠尾巴（tail 为 0 时就是出界） */
      const FetchVerdict v = Judge(d3d, tail, 0, 16, 0, d3d / 16 + 1, 16);
      CHECK(v == (tail >= 16 ? FETCH_TAIL_COVERS : FETCH_BEYOND_TAIL));
   }
}

/* 尾巴对 D3D 不可见：D3D 那一侧的字节数是资源宽度减掉尾巴，四处"应用看得见多
 * 少字节"的窗口（Map、UpdateSubresource 无 box 的整资源、ResourceCopyRegion 无
 * 源 box、索引与间接参数的范围校验）都按它。不按它的话，UploadSubresource 会从
 * 应用的源指针多读一整个尾巴、拷贝会多写一个尾巴、Map 与索引校验的窗口也大一
 * 个尾巴——越界取数读到的就不再是 0（VbRobustPolicy.h 的文件头）。 */
static void
test_d3d_bytes_invisible(void)
{
   /* 没有尾巴的资源：原样返回（平铺池、平铺缓冲、共享、纹理、staging） */
   CHECK(D3dBytesFromResourceBytes(0, 0) == 0u);
   CHECK(D3dBytesFromResourceBytes(24, 0) == 24u);
   CHECK(D3dBytesFromResourceBytes(0xFFFFFFFFu, 0) == 0xFFFFFFFFu);

   /* 板上那一页的属性缓冲：24 B + 32 KiB 尾巴，D3D 只看得见 24 B */
   CHECK(D3dBytesFromResourceBytes(24u + ZERO_TAIL_BYTES, ZERO_TAIL_BYTES) == 24u);
   CHECK(D3dBytesFromResourceBytes(9600u + ZERO_TAIL_BYTES, ZERO_TAIL_BYTES) == 9600u);
   CHECK(D3dBytesFromResourceBytes(ZERO_TAIL_BYTES, ZERO_TAIL_BYTES) == 0u);

   /* 与 DescriptorBytes 互为反函数（未饱和的区间） */
   for (unsigned d3d = 0; d3d <= 4096; d3d += 512) {
      const unsigned res = DescriptorBytes(d3d, ZERO_TAIL_BYTES);

      CHECK(D3dBytesFromResourceBytes(res, ZERO_TAIL_BYTES) == d3d);
   }

   /* 32 位饱和那一档反推不出原值：夹到 0，不给出比应用请求更大的窗口 */
   CHECK(D3dBytesFromResourceBytes(0xFFFFFFFFu, ZERO_TAIL_BYTES) ==
         0xFFFFFFFFu - ZERO_TAIL_BYTES);

   /* 四个调用点的口径：窗口 = min(资源给出来的宽度, D3D 字节)，缓冲才夹 */
   for (unsigned d3d = 0; d3d <= 8192; d3d += 1024) {
      const unsigned res = DescriptorBytes(d3d, ZERO_TAIL_BYTES);
      const unsigned visible = D3dBytesFromResourceBytes(res, ZERO_TAIL_BYTES);
      /* Map / UpdateSubresource 无 box / ResourceCopyRegion 无源 box */
      const unsigned box_width = res > visible ? visible : res;
      /* 索引与间接参数的范围校验窗口 */
      const unsigned check_window = res > visible ? visible : res;

      CHECK(box_width == d3d);
      CHECK(check_window == d3d);
      /* 不挂尾巴的缓冲与所有纹理：窗口就是资源宽度，夹不会把窗口放大 */
      CHECK(D3dBytesFromResourceBytes(res, 0) == res);
      CHECK(visible <= res);
   }
}

/* 整资源拷贝（Resource.cpp 的 ResourceCopy）两侧的大小判据：缓冲的资源宽度里含
 * 尾巴，两边宽度可以不等。板上那条是带尾巴的顶点缓冲 → 不带尾巴的 staging
 * （rusticl 的 clCreateFromD3D10BufferKHR 走 CPU 暂存：256 B 的顶点缓冲拷进
 * 256 B 的 STAGING 资源），D3D 那一侧的字节数相等，运行库按它校验同大小。
 * 断言与拷贝窗口都按 D3D 可见字节数（State.h 的 ResourceD3dBytes，这里用它的
 * 纯算术 D3dBytesFromResourceBytes）：按 width0 断会把这条合法拷贝断在入口，
 * 按 width0 拷则把整个 32 KiB 尾巴写到 staging 的 256 B 之外。 */
static void
test_copy_buffer_to_staging(void)
{
   for (unsigned d3d = 256; d3d <= 8192; d3d *= 2) {
      /* 应用侧：顶点缓冲，宽度是 D3D 字节数加尾巴；staging：不带尾巴 */
      const unsigned vb_bytes = DescriptorBytes(d3d, ZERO_TAIL_BYTES);
      const unsigned staging_bytes = DescriptorBytes(d3d, 0);
      const unsigned vb_visible = D3dBytesFromResourceBytes(vb_bytes, ZERO_TAIL_BYTES);
      const unsigned staging_visible = D3dBytesFromResourceBytes(staging_bytes, 0);

      /* 资源宽度不等，D3D 可见字节数相等：缓冲的断言按后者成立 */
      CHECK(vb_bytes != staging_bytes);
      CHECK(vb_visible == staging_visible);
      CHECK(vb_visible == d3d);

      /* 拷贝窗口 = min(两边可见字节) 再按资源宽度夹一次（ResourceCopy 的
       * d3d_bytes 与 box.width 那两行）：落在这边的 D3D 字节数上，尾巴不进 staging */
      const unsigned copy_bytes =
         vb_visible < staging_visible ? vb_visible : staging_visible;
      CHECK((copy_bytes < vb_bytes ? copy_bytes : vb_bytes) == vb_visible);
      CHECK((copy_bytes < staging_bytes ? copy_bytes : staging_bytes) == staging_visible);

      /* 反方向（staging → 顶点缓冲）：目标宽度 32 KiB 多，夹完同样只写 D3D 字节 */
      CHECK((copy_bytes < vb_bytes ? copy_bytes : vb_bytes) < vb_bytes);
   }

   /* 两个都是顶点缓冲（都带尾巴、同 D3D 字节数）：宽度也相等，一个尾巴不多拷 */
   CHECK(DescriptorBytes(4096, ZERO_TAIL_BYTES) - ZERO_TAIL_BYTES == 4096u);

   /* 两边 D3D 字节数真不等（运行库本该拦下的错误）：断言这一档仍要断住 */
   CHECK(D3dBytesFromResourceBytes(DescriptorBytes(256, ZERO_TAIL_BYTES),
                                   ZERO_TAIL_BYTES) !=
         D3dBytesFromResourceBytes(DescriptorBytes(512, 0), 0));
}

/* tess_so 现场：截断缓冲同时带 STREAM_OUTPUT 与 VERTEX_BUFFER（供随后
 * DrawAuto），D3D 可见 1600 B，资源 width0 = 1600 + 32768 = 34368。
 * SO 目标逻辑长度必须取 D3D 可见字节数：stride 16 B、每图元 3 顶点（48 B）
 * 时整图元截断只留 33 个图元 = 99 顶点 = 1584 B，剩 16 B 不写入，后续
 * DrawAuto 读回 99 顶点。若按 width0 算，会留 716 个图元，64 个三角形 /
 * 192 顶点全部写进 32 KiB 零尾巴。 */
static void
test_tess_so_truncation(void)
{
   const uint32_t d3d_bytes = 1600;
   const uint32_t width0 = DescriptorBytes(d3d_bytes, ZERO_TAIL_BYTES);
   const uint32_t stride = 16;
   const uint32_t verts_per_prim = 3;
   const uint32_t prim_bytes = stride * verts_per_prim;

   CHECK(width0 == 1600u + 32768u);
   CHECK(width0 == 34368u);
   CHECK(D3dBytesFromResourceBytes(width0, ZERO_TAIL_BYTES) == d3d_bytes);

   /* SO 目标从偏移 0 起算的逻辑长度 = D3D 可见字节数，零尾巴不算 */
   const uint32_t so_bytes = SoTargetBufferSize(d3d_bytes, 0u);
   CHECK(so_bytes == d3d_bytes);

   const uint32_t prims = so_bytes / prim_bytes;
   const uint32_t verts = prims * verts_per_prim;
   const uint32_t written = verts * stride;
   const uint32_t left = so_bytes - written;

   CHECK(prims == 33u);
   CHECK(verts == 99u);
   CHECK(written == 1584u);
   CHECK(left == 16u);
   /* 剩的 16 B 装不下一个完整图元（48 B），第 34 个图元起不写入 */
   CHECK(left < prim_bytes);
   /* 随后 DrawAuto 读回写成顶点数 = 步长数 */
   CHECK(written / stride == 99u);

   /* 绑定偏移到末尾、越过末尾：夹到 0，不下溢成大数 */
   CHECK(SoTargetBufferSize(d3d_bytes, 0u) == 1600u);
   CHECK(SoTargetBufferSize(d3d_bytes, 16u) == 1584u);
   CHECK(SoTargetBufferSize(d3d_bytes, d3d_bytes) == 0u);
   CHECK(SoTargetBufferSize(d3d_bytes, d3d_bytes + 1u) == 0u);
   CHECK(SoTargetBufferSize(d3d_bytes, UINT32_MAX) == 0u);
   CHECK(SoTargetBufferSize(0u, 0u) == 0u);

   /* 反向对照：按 width0 算会变成 716 个图元，64 个三角形 / 192 顶点全写得下 */
   CHECK(SoTargetBufferSize(width0, 0u) / prim_bytes == 716u);
   CHECK(SoTargetBufferSize(width0, 0u) / prim_bytes != prims);
   CHECK(192u * stride > so_bytes);
}

/* 常量缓冲（10.x SetConstantBuffers 与 11.x SetConstantBuffersRange）可见字节口径：
 * 即使缓冲同时挂了顶点缓冲的 32 KiB 零尾巴，按 ResourceD3dBytes 换算出的有效长度
 * 也只等于 D3D 逻辑大小，不得把零尾巴算入 CB 长度；无尾巴缓冲保持原值。 */
static void
test_cb_d3d_bytes_without_zero_tail(void)
{
   const unsigned sizes[] = { 16u, 64u, 256u, 4096u, 65536u };

   for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
      const unsigned d3d = sizes[i];
      const unsigned with_tail = DescriptorBytes(d3d, ZERO_TAIL_BYTES);
      const unsigned without_tail = DescriptorBytes(d3d, 0u);

      CHECK(with_tail == d3d + ZERO_TAIL_BYTES);
      CHECK(D3dBytesFromResourceBytes(with_tail, ZERO_TAIL_BYTES) == d3d);
      CHECK(D3dBytesFromResourceBytes(with_tail, ZERO_TAIL_BYTES) != with_tail);
      CHECK(D3dBytesFromResourceBytes(without_tail, 0u) == d3d);
   }
}

int
main(void)
{
   test_descriptor_bytes();
   test_farthest_fetch();
   test_judge();
   test_boundary_is_the_d3d_size();
   test_d3d_bytes_invisible();
   test_copy_buffer_to_staging();
   test_tess_so_truncation();
   test_cb_d3d_bytes_without_zero_tail();

   if (g_failures) {
      fprintf(stderr, "d3d10umd_vb_robust: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("d3d10umd_vb_robust: all passed\n");
   return 0;
}
