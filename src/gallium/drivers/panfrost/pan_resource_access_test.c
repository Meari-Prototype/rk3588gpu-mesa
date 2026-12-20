/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 资源 CPU 访问路径与 GPU 拷贝的判定（pan_resource_access.h）的主机单测
 * （meson test，仅 x64 host）。
 *
 * 判定与驱动共用一份：pan_resource.c 的布局选择（panfrost_should_afbc、
 * panfrost_should_tile）、panfrost_ptr_map、panfrost_map_would_block 与
 * panfrost_resource_copy_region 调用它们。输入：
 *   - D3D 用法到 gallium 用法的四种取值（d3d10umd 的 translate_resource_usage：
 *     DEFAULT、IMMUTABLE、DYNAMIC、STAGING 依次是 PIPE_USAGE_DEFAULT、
 *     IMMUTABLE、DYNAMIC、STAGING），格式取交换链与读回常用的 B8G8R8A8、
 *     深度 D24S8、D32 与块压缩 BC1；
 *   - 开发板实测的 AFBC 主表面修饰符 0x0800000000000051（16x16 | YTR | SPARSE）
 *     走暂存映射；
 *   - D3D11 拷贝要求同一 TYPELESS 族：UNORM 与 SRGB、FLOAT、SNORM 与 UINT 各一对；
 *   - GPU 缓冲拷贝的地址：BO 起点 4 KiB 对齐、平铺缓冲预留段 64 KiB 对齐，偏移与
 *     长度取 0、1、3、4、16 与 D3D 结构化缓冲常见的 12 字节步长；
 *   - 尚未上板的输入按取值逐个输一遍：四种用法 × FormatTranslate 实际给出的块压缩
 *     （14 个）、96 位、深度模板、sRGB 与 SNORM 格式；映射路径四个条件的 16 种组合；
 *     3、6、12 字节格式要换 UINT 视图时回 PIPE_FORMAT_NONE。
 * 文档：D3D-GAL-PANF
 */

#include <stdio.h>

#include "pan_resource_access.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

static void
test_staging_linear(void)
{
   /* 只有 STAGING 的非深度模板纹理按线性建 */
   CHECK(pan_staging_is_linear(PIPE_USAGE_STAGING, PIPE_FORMAT_B8G8R8A8_UNORM));
   CHECK(pan_staging_is_linear(PIPE_USAGE_STAGING, PIPE_FORMAT_DXT1_RGBA));
   CHECK(!pan_staging_is_linear(PIPE_USAGE_STAGING,
                                PIPE_FORMAT_Z24_UNORM_S8_UINT));
   CHECK(!pan_staging_is_linear(PIPE_USAGE_STAGING, PIPE_FORMAT_Z32_FLOAT));
   CHECK(!pan_staging_is_linear(PIPE_USAGE_DEFAULT, PIPE_FORMAT_B8G8R8A8_UNORM));
   CHECK(!pan_staging_is_linear(PIPE_USAGE_IMMUTABLE,
                                PIPE_FORMAT_B8G8R8A8_UNORM));
   CHECK(!pan_staging_is_linear(PIPE_USAGE_DYNAMIC, PIPE_FORMAT_B8G8R8A8_UNORM));
   CHECK(!pan_staging_is_linear(PIPE_USAGE_STREAM, PIPE_FORMAT_B8G8R8A8_UNORM));
}

static void
test_map_staging(void)
{
   /* 线性、交错布局直接映射 */
   CHECK(!pan_map_uses_staging(false, false, false, false));
   /* AFBC 主表面（0x0800000000000051）、AFRC、平铺资源、不可映射的导入 */
   CHECK(pan_map_uses_staging(true, false, false, false));
   CHECK(pan_map_uses_staging(false, true, false, false));
   CHECK(pan_map_uses_staging(false, false, true, false));
   CHECK(pan_map_uses_staging(false, false, false, true));
}

static void
test_map_discard(void)
{
   /* 整幅 DISCARD_RANGE 写映射，普通 BO：作废旧内容 */
   CHECK(pan_map_can_discard(true, false, false, true, true, false));
   /* 只有 GPU 地址的平铺资源（没有 BO）：不作废，也不去读 BO 的标志 */
   CHECK(!pan_map_can_discard(true, false, false, true, false, false));
   /* 其余任一条件不满足都不作废 */
   CHECK(!pan_map_can_discard(false, false, false, true, true, false));
   CHECK(!pan_map_can_discard(true, true, false, true, true, false));
   CHECK(!pan_map_can_discard(true, false, true, true, true, false));
   CHECK(!pan_map_can_discard(true, false, false, false, true, false));
   CHECK(!pan_map_can_discard(true, false, false, true, true, true));
}

static void
test_buffer_unit(void)
{
   const uint64_t bo = 0x40001000ull;   /* BO 起点，4 KiB 对齐 */
   const uint64_t tiled = 0x80010000ull; /* 平铺缓冲预留段，64 KiB 对齐 */

   CHECK(pan_copy_buffer_unit(bo, tiled, 65536) == 16);
   CHECK(pan_copy_buffer_unit(bo + 16, tiled + 32, 4096) == 16);
   /* 结构化缓冲 12 字节步长：只能按 4 字节 */
   CHECK(pan_copy_buffer_unit(bo + 12, tiled, 12 * 100) == 4);
   CHECK(pan_copy_buffer_unit(bo + 4, tiled + 4, 16) == 4);
   /* 任一边或长度不按 4 字节对齐：按字节 */
   CHECK(pan_copy_buffer_unit(bo + 1, tiled, 16) == 1);
   CHECK(pan_copy_buffer_unit(bo, tiled + 3, 16) == 1);
   CHECK(pan_copy_buffer_unit(bo, tiled, 3) == 1);
}

static void
test_view_format(void)
{
   /* 同格式：取去掉 sRGB 的格式，不换算 */
   CHECK(pan_copy_view_format(PIPE_FORMAT_B8G8R8A8_UNORM,
                              PIPE_FORMAT_B8G8R8A8_UNORM) ==
         PIPE_FORMAT_B8G8R8A8_UNORM);
   CHECK(pan_copy_view_format(PIPE_FORMAT_B8G8R8A8_SRGB,
                              PIPE_FORMAT_B8G8R8A8_SRGB) ==
         PIPE_FORMAT_B8G8R8A8_UNORM);
   /* UNORM 与 SRGB 之间（D3D 同一 TYPELESS 族）：两边都按 UNORM，逐位不变 */
   CHECK(pan_copy_view_format(PIPE_FORMAT_R8G8B8A8_SRGB,
                              PIPE_FORMAT_R8G8B8A8_UNORM) ==
         PIPE_FORMAT_R8G8B8A8_UNORM);
   CHECK(pan_copy_view_format(PIPE_FORMAT_R8G8B8A8_UNORM,
                              PIPE_FORMAT_R8G8B8A8_SRGB) ==
         PIPE_FORMAT_R8G8B8A8_UNORM);
   /* 浮点要保住 NaN、SNORM 有两个 -1：换同字节数的 UINT */
   CHECK(pan_copy_view_format(PIPE_FORMAT_R32_FLOAT, PIPE_FORMAT_R32_FLOAT) ==
         PIPE_FORMAT_R32_UINT);
   CHECK(pan_copy_view_format(PIPE_FORMAT_R16G16B16A16_FLOAT,
                              PIPE_FORMAT_R16G16B16A16_FLOAT) ==
         PIPE_FORMAT_R32G32_UINT);
   CHECK(pan_copy_view_format(PIPE_FORMAT_R8G8_SNORM, PIPE_FORMAT_R8G8_SNORM) ==
         PIPE_FORMAT_R16_UINT);
   /* 格式族不同（R8G8B8A8_SNORM 与 R8G8B8A8_UINT）：UINT */
   CHECK(pan_copy_view_format(PIPE_FORMAT_R8G8B8A8_SNORM,
                              PIPE_FORMAT_R8G8B8A8_UINT) ==
         PIPE_FORMAT_R32_UINT);
   CHECK(pan_copy_view_format(PIPE_FORMAT_R8_UNORM, PIPE_FORMAT_R8_UINT) ==
         PIPE_FORMAT_R8_UINT);
   CHECK(pan_copy_view_format(PIPE_FORMAT_R32G32B32A32_FLOAT,
                              PIPE_FORMAT_R32G32B32A32_UINT) ==
         PIPE_FORMAT_R32G32B32A32_UINT);
   /* 12 字节格式没有同字节数的 UINT 渲染格式 */
   CHECK(pan_copy_view_format(PIPE_FORMAT_R32G32B32_FLOAT,
                              PIPE_FORMAT_R32G32B32_FLOAT) == PIPE_FORMAT_NONE);
}

/* d3d10umd 的 translate_resource_usage 对 D3D10_DDI_RESOURCE_USAGE 四个取值
 * （DEFAULT、IMMUTABLE、DYNAMIC、STAGING）给出的 gallium 用法 */
static const enum pipe_resource_usage d3d_usages[] = {
   PIPE_USAGE_DEFAULT,
   PIPE_USAGE_IMMUTABLE,
   PIPE_USAGE_DYNAMIC,
   PIPE_USAGE_STAGING,
};

/* d3d10umd 的 FormatTranslate 实际给出的几类格式，逐个输入：块压缩（BC1～BC7 的
 * 全部 14 个 gallium 格式）、96 位、深度模板、sRGB 与 SNORM。`view` 是与自身拷贝
 * 时 pan_copy_view_format 应给出的视图格式。 */
struct format_case {
   enum pipe_format format;
   bool depth_stencil;
   enum pipe_format view;
};

static const struct format_case frontend_formats[] = {
   /* 块压缩：去掉 sRGB 原样拷；SNORM 换同字节数的 UINT。BC6H（BPTC_RGB_FLOAT、
    * BPTC_RGB_UFLOAT）在 u_format 里不算浮点格式，同样原样拷 */
   {PIPE_FORMAT_DXT1_RGBA, false, PIPE_FORMAT_DXT1_RGBA},
   {PIPE_FORMAT_DXT1_SRGBA, false, PIPE_FORMAT_DXT1_RGBA},
   {PIPE_FORMAT_DXT3_RGBA, false, PIPE_FORMAT_DXT3_RGBA},
   {PIPE_FORMAT_DXT3_SRGBA, false, PIPE_FORMAT_DXT3_RGBA},
   {PIPE_FORMAT_DXT5_RGBA, false, PIPE_FORMAT_DXT5_RGBA},
   {PIPE_FORMAT_DXT5_SRGBA, false, PIPE_FORMAT_DXT5_RGBA},
   {PIPE_FORMAT_RGTC1_UNORM, false, PIPE_FORMAT_RGTC1_UNORM},
   {PIPE_FORMAT_RGTC1_SNORM, false, PIPE_FORMAT_R32G32_UINT},
   {PIPE_FORMAT_RGTC2_UNORM, false, PIPE_FORMAT_RGTC2_UNORM},
   {PIPE_FORMAT_RGTC2_SNORM, false, PIPE_FORMAT_R32G32B32A32_UINT},
   {PIPE_FORMAT_BPTC_RGBA_UNORM, false, PIPE_FORMAT_BPTC_RGBA_UNORM},
   {PIPE_FORMAT_BPTC_SRGBA, false, PIPE_FORMAT_BPTC_RGBA_UNORM},
   {PIPE_FORMAT_BPTC_RGB_FLOAT, false, PIPE_FORMAT_BPTC_RGB_FLOAT},
   {PIPE_FORMAT_BPTC_RGB_UFLOAT, false, PIPE_FORMAT_BPTC_RGB_UFLOAT},
   /* 96 位：浮点没有 12 字节的 UINT 视图；整数同格式原样（能不能 blit 由屏的
    * 格式支持决定） */
   {PIPE_FORMAT_R32G32B32_FLOAT, false, PIPE_FORMAT_NONE},
   {PIPE_FORMAT_R32G32B32_UINT, false, PIPE_FORMAT_R32G32B32_UINT},
   {PIPE_FORMAT_R32G32B32_SINT, false, PIPE_FORMAT_R32G32B32_SINT},
   /* 深度模板 */
   {PIPE_FORMAT_Z16_UNORM, true, PIPE_FORMAT_Z16_UNORM},
   {PIPE_FORMAT_Z24_UNORM_S8_UINT, true, PIPE_FORMAT_Z24_UNORM_S8_UINT},
   {PIPE_FORMAT_Z32_FLOAT, true, PIPE_FORMAT_R32_UINT},
   {PIPE_FORMAT_Z32_FLOAT_S8X24_UINT, true, PIPE_FORMAT_R32G32_UINT},
   /* sRGB */
   {PIPE_FORMAT_R8G8B8A8_SRGB, false, PIPE_FORMAT_R8G8B8A8_UNORM},
   {PIPE_FORMAT_B8G8R8A8_SRGB, false, PIPE_FORMAT_B8G8R8A8_UNORM},
   /* SNORM */
   {PIPE_FORMAT_R8_SNORM, false, PIPE_FORMAT_R8_UINT},
   {PIPE_FORMAT_R8G8_SNORM, false, PIPE_FORMAT_R16_UINT},
   {PIPE_FORMAT_R8G8B8A8_SNORM, false, PIPE_FORMAT_R32_UINT},
   {PIPE_FORMAT_R16_SNORM, false, PIPE_FORMAT_R16_UINT},
   {PIPE_FORMAT_R16G16_SNORM, false, PIPE_FORMAT_R32_UINT},
   {PIPE_FORMAT_R16G16B16A16_SNORM, false, PIPE_FORMAT_R32G32_UINT},
};

/* 四种用法 × 前端的各类格式：只有 STAGING 的非深度模板格式按线性建 */
static void
test_staging_linear_all(void)
{
   for (unsigned u = 0; u < ARRAY_SIZE(d3d_usages); u++) {
      for (unsigned f = 0; f < ARRAY_SIZE(frontend_formats); f++) {
         const struct format_case *c = &frontend_formats[f];
         const bool want =
            d3d_usages[u] == PIPE_USAGE_STAGING && !c->depth_stencil;

         if (pan_staging_is_linear(d3d_usages[u], c->format) != want) {
            fprintf(stderr, "FAIL staging linear: usage %u format %s\n",
                    (unsigned)d3d_usages[u], util_format_name(c->format));
            ++g_failures;
         }
      }
   }
}

/* 映射路径的四个条件逐个组合（16 种）：任一成立就经暂存资源 */
static void
test_map_staging_all(void)
{
   for (unsigned bits = 0; bits < 16; bits++) {
      const bool afbc = bits & 1, afrc = bits & 2, gpu_va_only = bits & 4,
                 unmappable = bits & 8;

      CHECK(pan_map_uses_staging(afbc, afrc, gpu_va_only, unmappable) ==
            (bits != 0));
   }
}

/* 前端的各类格式与自身拷贝时的视图格式；3、6、12 字节的格式在要换 UINT 的
 * 情形下没有同字节数的 UINT 视图 */
static void
test_view_format_all(void)
{
   for (unsigned f = 0; f < ARRAY_SIZE(frontend_formats); f++) {
      const struct format_case *c = &frontend_formats[f];
      const enum pipe_format got = pan_copy_view_format(c->format, c->format);

      if (got != c->view) {
         fprintf(stderr, "FAIL view format: %s -> %s, want %s\n",
                 util_format_name(c->format), util_format_name(got),
                 util_format_name(c->view));
         ++g_failures;
      }
   }

   /* 3 字节：格式族不同 */
   CHECK(pan_copy_view_format(PIPE_FORMAT_R8G8B8_UNORM,
                              PIPE_FORMAT_R8G8B8_SNORM) == PIPE_FORMAT_NONE);
   /* 6 字节：浮点 */
   CHECK(pan_copy_view_format(PIPE_FORMAT_R16G16B16_FLOAT,
                              PIPE_FORMAT_R16G16B16_FLOAT) == PIPE_FORMAT_NONE);
   /* 12 字节：格式族不同（D3D 同一 R32G32B32_TYPELESS 族的 UINT 与 SINT）、浮点
    * 与 UINT */
   CHECK(pan_copy_view_format(PIPE_FORMAT_R32G32B32_UINT,
                              PIPE_FORMAT_R32G32B32_SINT) == PIPE_FORMAT_NONE);
   CHECK(pan_copy_view_format(PIPE_FORMAT_R32G32B32_FLOAT,
                              PIPE_FORMAT_R32G32B32_UINT) == PIPE_FORMAT_NONE);
}

/* 块拷贝能不能做（pan_copy_blocks_ok）：前端的各类格式 × 三种布局 × 单采样与 4
 * 采样，同格式拷贝；另核块字节数不同、块压缩与同块字节数的非压缩格式之间、
 * 块不是 1x1 的非压缩格式与多平面格式 */
static void
test_copy_blocks(void)
{
   static const enum pan_copy_layout layouts[] = {
      PAN_COPY_LAYOUT_LINEAR,
      PAN_COPY_LAYOUT_U_INTERLEAVED,
      PAN_COPY_LAYOUT_OTHER,
   };

   for (unsigned f = 0; f < ARRAY_SIZE(frontend_formats); f++) {
      const enum pipe_format fmt = frontend_formats[f].format;

      for (unsigned l = 0; l < ARRAY_SIZE(layouts); l++) {
         for (unsigned samples = 1; samples <= 4; samples *= 4) {
            /* 前端的格式块字节数都在 1～16 的支持范围内，块都是 1x1 或 4x4 */
            const bool want =
               layouts[l] != PAN_COPY_LAYOUT_OTHER && samples == 1;

            if (pan_copy_blocks_ok(fmt, layouts[l], samples, fmt,
                                   PAN_COPY_LAYOUT_LINEAR, 1) != want ||
                pan_copy_blocks_ok(fmt, PAN_COPY_LAYOUT_LINEAR, 1, fmt,
                                   layouts[l], samples) != want) {
               fprintf(stderr, "FAIL copy blocks: %s layout %u samples %u\n",
                       util_format_name(fmt), (unsigned)layouts[l], samples);
               ++g_failures;
            }
         }
      }
   }

   /* 微块边长：块压缩 4x4 个块，1x1 块的非压缩格式 16x16 个像素 */
   CHECK(pan_copy_block_tile_shift(PIPE_FORMAT_DXT1_RGBA) == 2);
   CHECK(pan_copy_block_tile_shift(PIPE_FORMAT_BPTC_RGBA_UNORM) == 2);
   CHECK(pan_copy_block_tile_shift(PIPE_FORMAT_R32G32B32_FLOAT) == 4);
   CHECK(pan_copy_block_tile_shift(PIPE_FORMAT_Z24_UNORM_S8_UINT) == 4);
   /* 4:2:2 打包格式的块是 2x1，交错布局的微块不是正方形：不处理，线性可以 */
   CHECK(pan_copy_block_tile_shift(PIPE_FORMAT_YUYV) == 0);
   CHECK(!pan_copy_blocks_ok(PIPE_FORMAT_YUYV, PAN_COPY_LAYOUT_U_INTERLEAVED, 1,
                             PIPE_FORMAT_YUYV, PAN_COPY_LAYOUT_LINEAR, 1));
   CHECK(pan_copy_blocks_ok(PIPE_FORMAT_YUYV, PAN_COPY_LAYOUT_LINEAR, 1,
                            PIPE_FORMAT_YUYV, PAN_COPY_LAYOUT_LINEAR, 1));
   /* 多平面格式 */
   CHECK(!pan_copy_blocks_ok(PIPE_FORMAT_NV12, PAN_COPY_LAYOUT_LINEAR, 1,
                             PIPE_FORMAT_NV12, PAN_COPY_LAYOUT_LINEAR, 1));

   /* 块字节数相同、块宽高不同：BC1（8 字节 4x4）与 R32G32_UINT、BC3（16 字节）与
    * R32G32B32A32_UINT 之间可以；块字节数不同不行 */
   CHECK(pan_copy_blocks_ok(PIPE_FORMAT_DXT1_RGBA, PAN_COPY_LAYOUT_U_INTERLEAVED,
                            1, PIPE_FORMAT_R32G32_UINT, PAN_COPY_LAYOUT_LINEAR,
                            1));
   CHECK(pan_copy_blocks_ok(PIPE_FORMAT_R32G32B32A32_UINT,
                            PAN_COPY_LAYOUT_U_INTERLEAVED, 1,
                            PIPE_FORMAT_DXT5_RGBA, PAN_COPY_LAYOUT_U_INTERLEAVED,
                            1));
   CHECK(!pan_copy_blocks_ok(PIPE_FORMAT_DXT1_RGBA, PAN_COPY_LAYOUT_LINEAR, 1,
                             PIPE_FORMAT_DXT5_RGBA, PAN_COPY_LAYOUT_LINEAR, 1));

   /* 支持的块字节数逐个输入，另输入 0、5、24、32 */
   for (unsigned b = 0; b <= 32; b++) {
      const bool want = b == 1 || b == 2 || b == 3 || b == 4 || b == 6 ||
                        b == 8 || b == 12 || b == 16;

      CHECK(pan_copy_block_bytes_ok(b) == want);
   }
}

/* ---- 写者表：一份分配上的多个平面别名 -------------------------------------
 *
 * 视频格式资源把一份分配按平面导入成几个资源对象（d3d10umd VideoResource 的
 * alias[0] 亮度与 alias[1] 色度，另有 compact[] 与 packed422），它们共用同一块 BO
 * （pan_resource.c 的 WDDM 导入按分配句柄去重）。写者表的键是资源对象，按亮度别名
 * 查表查不到色度别名上的写批：读映射亮度别名时它既不交出也不等，CPU 读到旧色度
 * （录屏切片一轮代码审读时发现：读映射亮度别名读到的色度是旧的）。
 *
 * 这里把写者表做成一张小表，每项给资源对象（分配 + 平面号）与它用的 BO（就是那份
 * 分配）。查表用 pan_writer_is_same_alloc，与 pan_job.c 的
 * panfrost_batch_writing_rsrc 同一份判定。交出写批的模型是"把待写的值落进分配"，
 * 映射读回取分配里的内容：断言交出之后读到的色度是新值，不是旧值。
 */

/* 一份分配：两个平面的内容，以及还没交出的写批要落进去的值 */
struct model_alloc {
   const char *label;
   uint32_t plane[2];
   uint32_t pending[2];
   bool has_pending[2];
};

/* 资源对象：一份分配上的一个平面别名 */
struct model_rsrc {
   struct model_alloc *alloc; /* 别名共用的那块 BO，就是这份分配 */
   uint32_t plane;
};

struct model_writer {
   struct model_rsrc *rsrc;
};

/* 写者表里有没有"写这份分配"的批：返回命中的下标，没有返回 -1 */
static int
model_find_writer(const struct model_writer *writers, unsigned n,
                  const struct model_rsrc *target)
{
   for (unsigned i = 0; i < n; i++) {
      if (pan_writer_is_same_alloc(writers[i].rsrc, target,
                                   writers[i].rsrc->alloc, target->alloc))
         return (int)i;
   }
   return -1;
}

/* 交出一项写批：待写的值落进分配 */
static void
model_submit(struct model_alloc *a, uint32_t plane)
{
   if (a->has_pending[plane]) {
      a->plane[plane] = a->pending[plane];
      a->has_pending[plane] = false;
   }
}

static void
test_alias_writer(void)
{
   struct model_alloc video = { .label = "video-format allocation" };
   struct model_alloc other = { .label = "another allocation" };
   struct model_rsrc luma = { &video, 0 };
   struct model_rsrc chroma = { &video, 1 };
   struct model_rsrc other_luma = { &other, 0 };
   struct model_writer writers[2];
   unsigned n = 0;
   int idx;

   /* 色度平面先由拷进色度别名的那一批写，批还没交出 */
   video.pending[1] = 0x0c0c0c0cu;
   video.has_pending[1] = true;
   writers[n++].rsrc = &chroma;

   /* 1. 读映射亮度别名：按整份分配查写者，要命中色度那一批 */
   idx = model_find_writer(writers, n, &luma);
   CHECK(idx == 0);

   /* 2. 另一份分配上的写批不算（不按 BO 误命中，没有多交出的批） */
   CHECK(model_find_writer(writers, n, &other_luma) < 0);

   /* 3. 交出命中的写批之后再读：色度是新的，不是旧值 */
   if (idx >= 0)
      model_submit(&video, 1);
   CHECK(video.plane[1] == 0x0c0c0c0cu);

   /* 4. 键相同的快路：映射色度别名本身命中色度那一项 */
   CHECK(model_find_writer(writers, n, &chroma) == 0);

   /* 5. 打包格式的全宽取样别名（packed422，与亮度同平面）上有写批时，
    * 映射色度别名同样要命中它 */
   n = 0;
   {
      struct model_rsrc packed = { &video, 0 };

      video.pending[0] = 0x0d0d0d0du;
      video.has_pending[0] = true;
      writers[n++].rsrc = &packed;
      CHECK(model_find_writer(writers, n, &chroma) == 0);
   }

   /* 6. 没有 BO 的资源（只有 GPU 地址的平铺资源）只按键相同算：两个不同的资源对象
    * 都没有 BO 时不算同一份分配，按保守的一边取 */
   {
      struct model_rsrc no_bo_luma = { NULL, 0 };
      struct model_rsrc no_bo_chroma = { NULL, 1 };

      CHECK(!pan_writer_is_same_alloc(&no_bo_luma, &no_bo_chroma, NULL, NULL));
      CHECK(pan_writer_is_same_alloc(&no_bo_luma, &no_bo_luma, NULL, NULL));
   }
}

int
main(void)
{
   test_staging_linear();
   test_map_staging();
   test_map_discard();
   test_buffer_unit();
   test_view_format();
   test_staging_linear_all();
   test_map_staging_all();
   test_view_format_all();
   test_copy_blocks();
   test_alias_writer();

   printf("pan_resource_access_test: %s (%d checks failed)\n",
          g_failures ? "FAIL" : "PASS", g_failures);
   return g_failures ? 1 : 0;
}
