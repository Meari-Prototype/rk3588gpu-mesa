/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Alloc_test.cpp --
 *    D3D9Alloc.h 纯逻辑的 PC 单测——D3D9 格式与资源类型到
 *    本项目分配私有数据的映射。四组输入：
 *      1. D3DDDIFORMAT 0～130 全值逐个传入 format_to_dxgi（含 D3DDDIFMT_UNKNOWN
 *         = 0 与各段间空隙、X4R4G4B4 / X1R5G5B5 / A2R10G10B10 这些"没有 DXGI
 *         对应值"的格式）；已知映射的 13 个格式逐个点名（含
 *         A16B16G16R16F → R16G16B16A16_FLOAT），DXGI 值按 SDK 头
 *         [SDK: shared/dxgiformat.h]。
 *         开发板实收的格式见第 5、6 组。
 *      2. 反向映射 dxgi_to_format：0～200 全值传入一遍，16 个映射；共享格式对照
 *         的 13 对双向各构成一次往返，三个 _SRGB 值解回对应的 UNORM D3D9 格式
 *         （D3D9 没有 sRGB 格式，按 UNORM 写回）。D3D10/11 侧会写进
 *         RKG_SURF_PRIV.Format 的值（87/88/45 一类）解码得到 D3D9 侧的对应
 *         格式，跨前端打开时两边读的是同一字段。
 *      2b. 非共享呈现表面的自建分配判据 own_alloc_format：0～130 全值与全 1
 *         传入一遍，恰为格式对照里带自建分配用途的 12 个格式，FP16 不在内；
 *         原因枚举的原有取值不变，新原因追加在末尾。
 *      3. 资源类型矩阵传入 own_path：交换链表面（Primary、DiscardRenderTarget）
 *         与可呈现的普通渲染目标走自建分配；渲染目标纹理、多面、mip 链、
 *         autogen、MSAA、立方体、体纹理、顶点/索引缓冲各给一条"不走"的原因。
 *         非共享的 A16B16G16R16F 呈现表面回 tiled-format（有 DXGI 对照值、但
 *         不走自建线性分配，保留屏建的平铺布局），按格式 0～130 逐个遍历证明
 *         其余格式的结论不变。
 *      4. 两级私有数据的构建与校验：256 B 行距取整（含溢出）、RKG_SURF_PRIV
 *         字段值（魔数/版本/单 mip 单 array 单采样/恒线性/BIND 位，含共享的
 *         A16B16G16R16F 渲染目标纹理：DXGI 10、行距按每像素 8 字节）、
 *         RKG_ALLOC_PRIV2 的 F_SCANOUT 与请求尺寸、打开方对不可信输入的
 *         校验口径（坏魔数、坏版本、破布局、越界几何）。
 *      5. 开发板上实收的取值（窗口交换链后备缓冲与
 *         渲染到纹理的纹理）：格式 0x16、pipe 格式 282、bind 0x100082、
 *         采样数 1、256×256，另 `-tex` 的 pipe 格式 105、bind 0x10000a
 *         （开发板实测）。
 *      6. 开发板实收的完整形态：后备缓冲
 *         （RenderTarget|NotLockable，pool=LOCALVIDMEM）、`-tex` 的渲染到
 *         纹理（Texture|RenderTarget|NotLockable）、立方体与 BC 纹理、
 *         `-tri` 的顶点/索引缓冲、CPU 读回的暂存纹理，pipe 侧的 73、
 *         171/172/173、bind 0x10/0x20/0x8（开发板实测）。
 *      7. 共享资源：带 SharedResource 的判定矩阵逐值输入（含枚举
 *         外与全 1 形态）——共享纹理渲染目标（D3D9Ex FLIPEX 后备缓冲）走自
 *         建分配，缓冲/深度模板/系统内存池/立方体/多面/mip/MSAA/格式不可互
 *         映各给一条拒绝原因；RKG_SURF_PRIV 的 MISC_SHARED 与 BIND_PRESENT
 *         （display_target 口径）、alloc_scanout 的主表面判定。D3D9 侧
 *         SharedResource 开发板尚未实收（形态日志无 0x800 位，探针无
 *         -share 相），按 SDK 逐值并注明；打开方校验的私有数据字段用
 *         D3D10/11 侧开发板实收的共享面（dwm 建的 B8G8R8A8 1024x832，
 *         MiscFlags=0x2、BindFlags=0xa8）输入（开发板实测）。
 *      8. color_target：颜色目标的判定。TrackMania 窗口建设备与全屏 Reset
 *         的开发板实收形态逐个输入——自动深度模板 0x00001082（带
 *         DiscardRenderTarget）与 0x00000082 不算，全屏共享主表面
 *         0x00018881、窗口后备缓冲 0x00001081、格式 21/23/31 的渲染目标
 *         纹理 0x00010081 算（开发板实测）。
 *      9. CPU 映射不了的自建分配与拷贝路线（alloc_cpu_invisible、
 *         copy_route）。d3d9probe -fsblack 的资源形态按开发板实测逐个输入：
 *         全屏共享主表面 0x00018881（内核建成"segment 2 only, not cpu
 *         visible"，对它的 D3DKMTLock2 回 0xC000000D）、窗口后备缓冲
 *         0x00001081、64x64 离屏渲染目标 0x00000081、运行时为
 *         GetFrontBufferData 建的 1920x1080 暂存面 0x00000000（pipe 格式 105，
 *         bind 0x10008a / 0x100082 / 0x100002）；探针每帧的三次拷贝
 *         （StretchRect、GetFrontBufferData 的 Blt、GetRenderTargetData）按
 *         两边的实测形态传入 copy_route。拒绝的五种原因逐个输入，两边各 7 个
 *         属性的全组合对照参考式，原因枚举全值过 copy_refuse_name。
 *     10. 打开的分配能不能 CPU 映射（open_cpu_invisible）：d3d9probe -share
 *         子进程打开 D3D9Ex 共享纹理的开发板实测形态（判映射得了）、-fsblack
 *         全屏共享主表面的分配级私有数据（判映射不了）、不带或不是本驱动的
 *         分配级私有数据与多分配（判映射不了并核依据名）、16 位私有标志全值
 *         对照参考式，依据枚举全值过 open_cpu_basis_name。
 *    与真结构的对齐（字段大小、魔数、BIND 位值）在 D3D9Resource.cpp 的
 *    static_assert，这里只测纯逻辑。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host，同 D3D9Open_test）。
 * 文档：D9-RES-ALLOC
 */

#include "D3D9Alloc.h"

/* 开发板实收的 pipe 格式与绑定位（第 5 组）：格式枚举与位定义取 mesa 自己的
 * 头，开发板日志里的数字与这里逐项对上。 */
#include "pipe/p_defines.h"
#include "util/format/u_formats.h"

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_d9alloc;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

static D3D9AllocInfo
swapchain_x8r8g8b8(void)
{
   /* d3d9probe -clear 的窗口交换链：X8R8G8B8、单面、无 mip、无 MSAA、
    * 窗口 DISCARD 模型（DiscardRenderTarget 位）。 */
   D3D9AllocInfo in;
   memset(&in, 0, sizeof(in));
   in.format = 22;           /* D3DDDIFMT_X8R8G8B8 */
   in.surf_count = 1;
   in.discard_rt = true;
   in.render_target = true;
   return in;
}

/* 开发板实测的 D3D9Ex 全屏主表面（TrackMania 切全屏时 CreateResource2 的
 * Flags=0x00018881）：A8R8G8B8（21）、单面、MipLevels=1、RenderTarget、
 * NotLockable（D3D9AllocInfo 不收）、SharedResource、Primary、Texture。
 * 1920×1080、行距 7680。 */
static D3D9AllocInfo
board_fullscreen_primary(void)
{
   D3D9AllocInfo in;
   memset(&in, 0, sizeof(in));
   in.format = 21;           /* D3DDDIFMT_A8R8G8B8 */
   in.surf_count = 1;
   in.mip_levels = 1;
   in.primary = true;
   in.render_target = true;
   in.texture = true;
   in.shared = true;
   return in;
}

int
main(void)
{
   /* 1. D3DDDIFORMAT → DXGI_FORMAT：0～130 全值传入一遍。 */
   {
      unsigned mapped = 0;
      for (uint32_t f = 0; f <= 130; ++f) {
         const uint32_t dxgi = format_to_dxgi(f);
         if (f == 21) {
            CHECK(dxgi == DXGI_B8G8R8A8_UNORM);
         } else if (f == 22) {
            CHECK(dxgi == DXGI_B8G8R8X8_UNORM);
         } else if (f == 23) {
            CHECK(dxgi == DXGI_B5G6R5_UNORM);
         } else if (f == 25) {
            CHECK(dxgi == DXGI_B5G5R5A1_UNORM);
         } else if (f == 26) {
            CHECK(dxgi == DXGI_B4G4R4A4_UNORM);
         } else if (f == 28) {
            CHECK(dxgi == DXGI_A8_UNORM);
         } else if (f == 31) {
            CHECK(dxgi == DXGI_R10G10B10A2_UNORM);
         } else if (f == 32) {
            CHECK(dxgi == DXGI_R8G8B8A8_UNORM);
         } else if (f == 36) {
            CHECK(dxgi == DXGI_R16G16B16A16_UNORM);
         } else if (f == 75) {
            CHECK(dxgi == DXGI_D24_UNORM_S8_UINT);
         } else if (f == 80) {
            CHECK(dxgi == DXGI_D16_UNORM);
         } else if (f == 82) {
            CHECK(dxgi == DXGI_D32_FLOAT);
         } else if (f == FMT_A16B16G16R16F) {
            CHECK(dxgi == DXGI_R16G16B16A16_FLOAT);
         } else {
            CHECK(dxgi == 0);
         }
         if (dxgi)
            ++mapped;
      }
      CHECK(mapped == 13);

      /* 点名几个"没有 DXGI 对应值"的：X4R4G4B4(30)、X1R5G5B5(24)、
       * BGR 序的 A2R10G10B10(35)、L8(50)、P8(41)、D24X8(77)。 */
      CHECK(format_to_dxgi(30) == 0);
      CHECK(format_to_dxgi(24) == 0);
      CHECK(format_to_dxgi(35) == 0);
      CHECK(format_to_dxgi(50) == 0);
      CHECK(format_to_dxgi(41) == 0);
      CHECK(format_to_dxgi(77) == 0);
      CHECK(format_to_dxgi(0) == 0);        /* D3DDDIFMT_UNKNOWN */
      CHECK(format_to_dxgi(0xFFFFFFFFu) == 0);
   }

   /* 2. DXGI → D3DDDIFORMAT：0～200 全值传入一遍，16 个映射。 */
   {
      unsigned mapped = 0;
      for (uint32_t d = 0; d <= 200; ++d)
         if (dxgi_to_format(d))
            ++mapped;
      CHECK(mapped == 16);

      /* 共享格式对照的 13 对：两个方向都落在同一行上，往返相同。 */
      static const uint32_t pairs[][2] = {
         { DXGI_B8G8R8A8_UNORM, 21 },
         { DXGI_B8G8R8X8_UNORM, 22 },
         { DXGI_B5G6R5_UNORM, 23 },
         { DXGI_B5G5R5A1_UNORM, 25 },
         { DXGI_B4G4R4A4_UNORM, 26 },
         { DXGI_A8_UNORM, 28 },
         { DXGI_R10G10B10A2_UNORM, 31 },
         { DXGI_R8G8B8A8_UNORM, 32 },
         { DXGI_R16G16B16A16_UNORM, 36 },
         { DXGI_D24_UNORM_S8_UINT, 75 },
         { DXGI_D16_UNORM, 80 },
         { DXGI_D32_FLOAT, 82 },
         { DXGI_R16G16B16A16_FLOAT, 113 },
      };
      for (unsigned i = 0; i < sizeof(pairs) / sizeof(pairs[0]); ++i) {
         CHECK(dxgi_to_format(pairs[i][0]) == pairs[i][1]);
         CHECK(format_to_dxgi(pairs[i][1]) == pairs[i][0]);
      }
      CHECK(FMT_A16B16G16R16F == 113);

      /* 三个 _SRGB 值只解回：D3D9 没有 sRGB 格式，按对应的 UNORM 格式打开，
       * 再按建资源一侧写回时给出 UNORM 的 DXGI 值。 */
      CHECK(dxgi_to_format(DXGI_R8G8B8A8_UNORM_SRGB) == FMT_A8B8G8R8);
      CHECK(format_to_dxgi(FMT_A8B8G8R8) == DXGI_R8G8B8A8_UNORM);
      CHECK(dxgi_to_format(DXGI_B8G8R8A8_UNORM_SRGB) == FMT_A8R8G8B8);
      CHECK(format_to_dxgi(FMT_A8R8G8B8) == DXGI_B8G8R8A8_UNORM);
      CHECK(dxgi_to_format(DXGI_B8G8R8X8_UNORM_SRGB) == FMT_X8R8G8B8);
      CHECK(format_to_dxgi(FMT_X8R8G8B8) == DXGI_B8G8R8X8_UNORM);

      /* 0（结构体清零）、FORCE_UINT 一类的值不认。 */
      CHECK(dxgi_to_format(0) == 0);
      CHECK(dxgi_to_format(0xFFFFFFFFu) == 0);
   }

   /* 2b. 非共享呈现表面的自建分配判据：0～130 全值逐个传入。 */
   {
      /* 判定次序与日志原因的原有取值不变：OWN_NO_FORMAT 仍是 7，新原因追加
       * 在枚举末尾。 */
      CHECK(OWN_NO_FORMAT == 7);
      CHECK(OWN_NO_POOL == 10);
      CHECK(OWN_NO_TILED_FORMAT == 11);
      CHECK(OWN_REASON_COUNT == 12);

      unsigned own = 0;
      for (uint32_t f = 0; f <= 130; ++f) {
         const bool want = f == 21 || f == 22 || f == 23 || f == 25 || f == 26 ||
                           f == 28 || f == 31 || f == 32 || f == 36 || f == 75 ||
                           f == 80 || f == 82;
         const bool got = own_alloc_format(f);
         CHECK(got == want);
         own += got;
      }
      CHECK(own == 12);
      /* FP16 可以共享（写 DXGI 10），但非共享的呈现表面不走自建线性分配。 */
      CHECK(!own_alloc_format(FMT_A16B16G16R16F));
      CHECK(!own_alloc_format(0));
      CHECK(!own_alloc_format(0xFFFFFFFFu));
   }

   /* 3. 资源类型矩阵 → own_path。 */
   {
      /* 交换链表面（探针 -clear 的窗口 DISCARD 模型）：走自建分配。 */
      D3D9AllocInfo in = swapchain_x8r8g8b8();
      CHECK(own_path(&in) == OWN_YES);

      /* 全屏主表面：同走。 */
      in.primary = true;
      in.discard_rt = false;
      CHECK(own_path(&in) == OWN_YES);

      /* 普通渲染目标（非纹理）：走自建分配。窗口交换链的 D3DSWAPEFFECT_COPY
       * 后备缓冲与 IDirect3DDevice9::CreateRenderTarget 的离屏目标都是这一类，
       * Present 要有它的 KMT 分配句柄。 */
      D3D9AllocInfo plain = swapchain_x8r8g8b8();
      plain.primary = false;
      plain.discard_rt = false;
      CHECK(own_path(&plain) == OWN_YES);

      /* 渲染目标纹理（可采样的离屏目标，保 OPTIMAL 平铺）：不走。 */
      D3D9AllocInfo rtt = plain;
      rtt.texture = true;
      CHECK(own_path(&rtt) == OWN_NO_SAMPLED_RT);

      /* 立方体渲染目标：同样按采样用途拒。 */
      D3D9AllocInfo cube_rt = plain;
      cube_rt.cubemap = true;
      CHECK(own_path(&cube_rt) == OWN_NO_SAMPLED_RT);

      /* 不是渲染目标（顶点缓冲、深度模板、纯纹理）：不走，原因是类型。 */
      D3D9AllocInfo vb_plain = plain;
      vb_plain.render_target = false;
      vb_plain.vertex_buffer = true;
      CHECK(own_path(&vb_plain) == OWN_NO_NOT_SWAPCHAIN);

      /* 开发板实测的 D24S8 输入：DiscardRenderTarget|NotLockable|ZBuffer。
       * discard_rt 不能把深度面送进自建分配。 */
      D3D9AllocInfo depth = swapchain_x8r8g8b8();
      depth.format = 75;
      depth.render_target = false;
      depth.zbuffer = true;
      CHECK(own_path(&depth) == OWN_NO_DEPTH);

      /* 多面（mip 链或交换链多缓冲）：不走。 */
      D3D9AllocInfo multi = swapchain_x8r8g8b8();
      multi.surf_count = 2;
      CHECK(own_path(&multi) == OWN_NO_MULTI_SURFACE);

      /* mip 链与 autogen：不走。 */
      D3D9AllocInfo mip = swapchain_x8r8g8b8();
      mip.mip_levels = 2;
      CHECK(own_path(&mip) == OWN_NO_MIP_CHAIN);
      D3D9AllocInfo autogen = swapchain_x8r8g8b8();
      autogen.autogen_mipmap = true;
      CHECK(own_path(&autogen) == OWN_NO_MIP_CHAIN);

      /* MSAA：不走（panfrost 线性 explicit 布局无 MSAA）。 */
      D3D9AllocInfo msaa = swapchain_x8r8g8b8();
      msaa.multisample_type = 2;
      CHECK(own_path(&msaa) == OWN_NO_MSAA);

      /* 立方体、体纹理、顶点/索引缓冲：不走。 */
      D3D9AllocInfo cube = swapchain_x8r8g8b8();
      cube.cubemap = true;
      CHECK(own_path(&cube) == OWN_NO_VOLUME);
      D3D9AllocInfo vol = swapchain_x8r8g8b8();
      vol.volume = true;
      CHECK(own_path(&vol) == OWN_NO_VOLUME);
      D3D9AllocInfo vb = swapchain_x8r8g8b8();
      vb.vertex_buffer = true;
      CHECK(own_path(&vb) == OWN_NO_VOLUME);

      /* 格式没有 DXGI 对应值：不走（A2R10G10B10 的 BGR 序、L8）。 */
      D3D9AllocInfo bgr10 = swapchain_x8r8g8b8();
      bgr10.format = 35;
      CHECK(own_path(&bgr10) == OWN_NO_FORMAT);
      D3D9AllocInfo l8 = swapchain_x8r8g8b8();
      l8.format = 50;
      CHECK(own_path(&l8) == OWN_NO_FORMAT);

      /* 非共享的 A16B16G16R16F 渲染目标（CreateRenderTarget 的形态：可呈现、
       * 不带采样用途）。格式有共享与打开的对照值，但非共享的呈现表面不走
       * 自建线性分配：自建分配恒线性、256 B 行距，会放弃 panfrost 按用途选的
       * 平铺。own_path 只看形态、不看几何，64×64 与 1920×1080 结论相同，行距
       * 由调用方按每像素 8 字节算。 */
      D3D9AllocInfo rt_f16 = swapchain_x8r8g8b8();
      rt_f16.discard_rt = false;
      rt_f16.format = FMT_A16B16G16R16F;
      CHECK(pitch_for(64, 8) == 512);
      CHECK(own_path(&rt_f16) == OWN_NO_TILED_FORMAT);
      CHECK(pitch_for(1920, 8) == 15360);
      CHECK(own_path(&rt_f16) == OWN_NO_TILED_FORMAT);

      /* 同上带 Texture（渲染目标纹理）：按采样用途拒，与格式无关。 */
      D3D9AllocInfo rtt_f16 = rt_f16;
      rtt_f16.texture = true;
      CHECK(own_path(&rtt_f16) == OWN_NO_SAMPLED_RT);

      /* 交换链表面的形态（DiscardRenderTarget 位）：D3D9 的交换链格式里没有
       * FP16，运行时不会这样建，判定仍要稳。 */
      D3D9AllocInfo chain_f16 = swapchain_x8r8g8b8();
      chain_f16.format = FMT_A16B16G16R16F;
      CHECK(own_path(&chain_f16) == OWN_NO_TILED_FORMAT);

      /* 非共享的可呈现渲染目标按格式 0～130 逐个：走自建分配的那 12 个与
       * own_alloc_format 一致，113 回 tiled-format，其余回 no-dxgi-format。
       * 这样证明除 113 之外，非共享一支的结论逐值不变。 */
      unsigned own_formats = 0, tiled_formats = 0, no_format_formats = 0;
      for (uint32_t f = 0; f <= 130; ++f) {
         D3D9AllocInfo by_format = plain;
         by_format.format = f;
         const D3D9AllocOwnReason reason = own_path(&by_format);
         if (own_alloc_format(f)) {
            CHECK(reason == OWN_YES);
            ++own_formats;
         } else if (f == FMT_A16B16G16R16F) {
            CHECK(reason == OWN_NO_TILED_FORMAT);
            ++tiled_formats;
         } else {
            CHECK(reason == OWN_NO_FORMAT);
            ++no_format_formats;
         }
      }
      CHECK(own_formats == 12 && tiled_formats == 1 && no_format_formats == 118);

      CHECK(own_path(NULL) == OWN_NO_NOT_SWAPCHAIN);
   }

   /* 3b. 带 SharedResource 的判定矩阵：D3D9 侧 SharedResource 的开发板
    *    读数见 TrackMania 切全屏时的 CreateResource2（Flags=0x00018881，含
    *    0x800 位；见 rk3588gpu-win/docs/d3d9/present/fullscreen/README.md 的"窗口建设备后
    *    Reset 到全屏"）；位值本身按 [SDK: shared/d3dukmdt.h] 的
    *    Flags.SharedResource 逐值输入。判定次序对照 D3D10/11 前端 UmdPolicy.h
    *    的 SharedRejectFor。 */
   {
      /* 共享的纹理渲染目标：D3D9Ex FLIPEX 后备缓冲的形态
       * （SharedResource|RenderTarget|Texture），走自建分配。 */
      D3D9AllocInfo flipex = swapchain_x8r8g8b8();
      flipex.texture = true;
      flipex.shared = true;
      CHECK(own_path(&flipex) == OWN_YES);

      /* 共享的普通渲染目标、共享的纯表面（无 RT/纹理位，CreateSurface 分享）：
       * 同走。 */
      D3D9AllocInfo shared_rt = swapchain_x8r8g8b8();
      shared_rt.shared = true;
      CHECK(own_path(&shared_rt) == OWN_YES);
      D3D9AllocInfo shared_plain = shared_rt;
      shared_plain.render_target = false;
      shared_plain.discard_rt = false;
      CHECK(own_path(&shared_plain) == OWN_YES);

      /* 共享的顶点/索引缓冲：拒（自建分配只收表面）。 */
      D3D9AllocInfo shared_vb = shared_plain;
      shared_vb.vertex_buffer = true;
      CHECK(own_path(&shared_vb) == OWN_NO_BUFFER);
      D3D9AllocInfo shared_ib = shared_plain;
      shared_ib.index_buffer = true;
      CHECK(own_path(&shared_ib) == OWN_NO_BUFFER);

      /* 共享的深度模板：拒（D3D10/11 前端同一立场：扩展共享也不收）。 */
      D3D9AllocInfo shared_z = shared_rt;
      shared_z.zbuffer = true;
      shared_z.render_target = false;
      shared_z.discard_rt = false;
      CHECK(own_path(&shared_z) == OWN_NO_DEPTH);

      /* 共享但池是系统内存/暂存：拒（共享要求默认池）。 */
      D3D9AllocInfo shared_sysmem = shared_rt;
      shared_sysmem.systemmem = true;
      CHECK(own_path(&shared_sysmem) == OWN_NO_POOL);

      /* 共享的立方体/体纹理：拒（非 2D）。 */
      D3D9AllocInfo shared_cube = shared_rt;
      shared_cube.cubemap = true;
      CHECK(own_path(&shared_cube) == OWN_NO_VOLUME);
      D3D9AllocInfo shared_vol = shared_rt;
      shared_vol.volume = true;
      CHECK(own_path(&shared_vol) == OWN_NO_VOLUME);

      /* 共享的多面 / mip 链 / autogen / MSAA：拒。 */
      D3D9AllocInfo shared_multi = shared_rt;
      shared_multi.surf_count = 2;
      CHECK(own_path(&shared_multi) == OWN_NO_MULTI_SURFACE);
      D3D9AllocInfo shared_mip = shared_rt;
      shared_mip.mip_levels = 2;
      CHECK(own_path(&shared_mip) == OWN_NO_MIP_CHAIN);
      D3D9AllocInfo shared_autogen = shared_rt;
      shared_autogen.autogen_mipmap = true;
      CHECK(own_path(&shared_autogen) == OWN_NO_MIP_CHAIN);
      D3D9AllocInfo shared_msaa = shared_rt;
      shared_msaa.multisample_type = 2;
      CHECK(own_path(&shared_msaa) == OWN_NO_MSAA);

      /* 共享但格式不可互映（A2R10G10B10 的 BGR 序 35、L8 50）：拒。 */
      D3D9AllocInfo shared_bgr10 = shared_rt;
      shared_bgr10.format = 35;
      CHECK(own_path(&shared_bgr10) == OWN_NO_FORMAT);
      D3D9AllocInfo shared_l8 = shared_rt;
      shared_l8.format = 50;
      CHECK(own_path(&shared_l8) == OWN_NO_FORMAT);

      /* 共享的 A8B8G8R8 / A16B16G16R16 纹理（互映补齐后可共享）。 */
      D3D9AllocInfo shared_rgba8 = shared_rt;
      shared_rgba8.format = 32;
      shared_rgba8.render_target = false;
      shared_rgba8.discard_rt = false;
      shared_rgba8.texture = true;
      CHECK(own_path(&shared_rgba8) == OWN_YES);
      D3D9AllocInfo shared_rgba16 = shared_rgba8;
      shared_rgba16.format = 36;
      CHECK(own_path(&shared_rgba16) == OWN_YES);

      /* 共享的 A16B16G16R16F：共享格式对照含它（写 DXGI 10），走自建分配。
       * 共享一支按格式对照判、不看 own_alloc_format，两种形态都一样。 */
      D3D9AllocInfo flipex_f16 = flipex;
      flipex_f16.format = FMT_A16B16G16R16F;
      CHECK(own_path(&flipex_f16) == OWN_YES);
      D3D9AllocInfo shared_plain_f16 = shared_plain;
      shared_plain_f16.format = FMT_A16B16G16R16F;
      CHECK(own_path(&shared_plain_f16) == OWN_YES);

      /* 共享的单面二维渲染目标纹理按格式 0～130 逐个：共享格式对照里的 13 种
       * 走自建分配，其余按没有对照值拒。 */
      unsigned shared_yes = 0, shared_no = 0;
      for (uint32_t f = 0; f <= 130; ++f) {
         D3D9AllocInfo by_format = shared_rt;
         by_format.format = f;
         if (format_to_dxgi(f)) {
            CHECK(own_path(&by_format) == OWN_YES);
            ++shared_yes;
         } else {
            CHECK(own_path(&by_format) == OWN_NO_FORMAT);
            ++shared_no;
         }
      }
      CHECK(shared_yes == 13 && shared_no == 118);

      /* 非 shared 的渲染到纹理不受本次影响（回归：保 OPTIMAL 平铺）。 */
      D3D9AllocInfo plain_rtt = swapchain_x8r8g8b8();
      plain_rtt.primary = false;
      plain_rtt.discard_rt = false;
      plain_rtt.texture = true;
      CHECK(own_path(&plain_rtt) == OWN_NO_SAMPLED_RT);

      /* 全 1 形态（枚举外）：命中 buffer 规则（判定次序第一条）。 */
      D3D9AllocInfo all_ones;
      memset(&all_ones, 0xFF, sizeof(all_ones));
      CHECK(own_path(&all_ones) == OWN_NO_BUFFER);
   }

   /* 4a. 行距：256 B 取整与溢出。 */
   {
      CHECK(pitch_for(640, 4) == 2560);
      CHECK(pitch_for(799, 4) == 3328);     /* 3196 → 3328 */
      CHECK(pitch_for(641, 2) == 1536);     /* 1282 → 1536 */
      CHECK(pitch_for(1, 1) == PITCH_ALIGN);
      CHECK(pitch_for(0xFFFFFFFFu, 4) == 0);
      CHECK(pitch_for(0, 4) == 0);  /* 0 宽在 surf_priv_fill 拒 */
   }

   /* 4b. RKG_SURF_PRIV 字段集（探针 -clear 的 X8R8G8B8 交换链样本）。 */
   {
      D3D9AllocInfo in = swapchain_x8r8g8b8();
      D3D9SurfPriv surf;
      memset(&surf, 0xAA, sizeof(surf));
      CHECK(surf_priv_fill(&in, 640, 480, pitch_for(640, 4), &surf));
      CHECK(surf.magic == SURF_MAGIC && surf.version == SURF_VERSION);
      CHECK(surf.width == 640 && surf.height == 480);
      CHECK(surf.pitch == 2560);
      CHECK(surf.format == DXGI_B8G8R8X8_UNORM);
      CHECK(surf.bind_flags == (BIND_RENDER_TARGET | BIND_PRESENT));
      CHECK(surf.misc_flags == 0);
      CHECK(surf.mip_levels == 1 && surf.array_size == 1 && surf.sample_count == 1);
      CHECK(surf.reserved == 0 && surf.modifier == MODIFIER_LINEAR);
      CHECK(!surf_priv_fill(&in, 0, 480, 2560, &surf));
      CHECK(!surf_priv_fill(&in, 640, 0, 2560, &surf));
      CHECK(!surf_priv_fill(&in, 640, 480, 0, &surf));

      /* FLIPEX 型（Primary + Texture）：RENDER_TARGET | SHADER_RESOURCE |
       * PRESENT。 */
      D3D9AllocInfo flipex = swapchain_x8r8g8b8();
      flipex.primary = true;
      flipex.discard_rt = false;
      flipex.texture = true;
      CHECK(surf_priv_fill(&flipex, 640, 480, 2560, &surf));
      CHECK(surf.bind_flags ==
            (BIND_RENDER_TARGET | BIND_SHADER_RESOURCE | BIND_PRESENT));

      /* 深度模板（Z24S8 自建分配的字段，虽不走自建路径，fill 是全量的）。 */
      D3D9AllocInfo z = swapchain_x8r8g8b8();
      memset(&z, 0, sizeof(z));
      z.format = 75;
      z.zbuffer = true;
      CHECK(surf_priv_fill(&z, 640, 480, 2560, &surf));
      CHECK(surf.format == DXGI_D24_UNORM_S8_UINT);
      CHECK(surf.bind_flags == BIND_DEPTH_STENCIL);

      CHECK(!surf_priv_fill(NULL, 640, 480, 2560, &surf));
      CHECK(!surf_priv_fill(&in, 640, 480, 2560, NULL));
      D3D9AllocInfo nomap = swapchain_x8r8g8b8();
      nomap.format = 50;
      CHECK(!surf_priv_fill(&nomap, 640, 480, 2560, &surf));

      /* 共享资源的私有数据字段：MiscFlags 装 MISC_SHARED；BIND_
       * PRESENT 按 display_target 给——共享的纹理渲染目标（FLIPEX 后备缓冲）
       * 也要呈现位，打开方据此还原显示目标语义。 */
      D3D9AllocInfo shared_flipex = flipex;      /* RT + Texture + shared */
      shared_flipex.shared = true;
      CHECK(surf_priv_fill(&shared_flipex, 640, 480, 2560, &surf));
      CHECK(surf.misc_flags == MISC_SHARED);
      CHECK(MISC_SHARED == 0x2u);
      CHECK(surf.bind_flags ==
            (BIND_RENDER_TARGET | BIND_SHADER_RESOURCE | BIND_PRESENT));

      /* 共享的纯纹理（无渲染用途）：只有采样位加 MISC_SHARED。 */
      D3D9AllocInfo shared_tex = swapchain_x8r8g8b8();
      shared_tex.render_target = false;
      shared_tex.discard_rt = false;
      shared_tex.texture = true;
      shared_tex.shared = true;
      CHECK(surf_priv_fill(&shared_tex, 640, 480, 2560, &surf));
      CHECK(surf.misc_flags == MISC_SHARED);
      CHECK(surf.bind_flags == BIND_SHADER_RESOURCE);

      /* 共享的 A16B16G16R16F 渲染目标纹理：RKG_SURF_PRIV.Format 写 DXGI 10，
       * 行距按每像素 8 字节、256 B 对齐（64 宽 512、1920 宽 15360）。 */
      D3D9AllocInfo shared_f16 = shared_flipex;
      shared_f16.format = FMT_A16B16G16R16F;
      CHECK(surf_priv_fill(&shared_f16, 64, 64, pitch_for(64, 8), &surf));
      CHECK(surf.format == DXGI_R16G16B16A16_FLOAT);
      CHECK(surf.format == 10);
      CHECK(surf.pitch == 512);
      CHECK(surf.bind_flags ==
            (BIND_RENDER_TARGET | BIND_SHADER_RESOURCE | BIND_PRESENT));
      CHECK(surf.bind_flags == 0xa8);
      CHECK(surf.misc_flags == MISC_SHARED);
      CHECK(surf.mip_levels == 1 && surf.array_size == 1 &&
            surf.sample_count == 1);
      CHECK(surf.modifier == MODIFIER_LINEAR);
      CHECK(pitch_for(1920, 8) == 15360);
      CHECK(surf_priv_fill(&shared_f16, 1920, 1080, pitch_for(1920, 8), &surf));
      CHECK(surf.pitch == 15360);

      /* 主表面判定 alloc_scanout：带 Flags.Primary 的都算，共享的主表面也算
       * （D3D9Ex 全屏交换链以 SharedResource|Primary|Texture 到达；开发板实测
       * 落在段 1、cpuvis=1，内核没有可扫描的主表面）。共享分配带 Primary
       * 位在非旧模式设备上被接受是 [推断]：依据是同一内核驱动在 D3D11 共享
       * 可显示分配上实测通过（rk3588gpu-win/docs/display/present/independent-flip/README.md
       * 的"系统为什么拒绝共享分配带 Primary 位"），D3D9 这条路径待 -fsreset
       * 上板核对。 */
      D3D9AllocInfo primary_only = board_fullscreen_primary();
      CHECK(alloc_scanout(&primary_only));
      D3D9AllocInfo primary_shared = primary_only;
      primary_shared.shared = true;
      CHECK(alloc_scanout(&primary_shared));
      /* 开发板原样输入（flags=0x00018881）：自建分配判定的结果、两级私有数据
       * 与分配级 F_SCANOUT 都按这份形态核。 */
      D3D9AllocInfo board = board_fullscreen_primary();
      CHECK(own_path(&board) == OWN_YES);
      CHECK(alloc_scanout(&board));
      CHECK(surf_priv_fill(&board, 1920, 1080, 7680, &surf));
      CHECK(surf.format == DXGI_B8G8R8A8_UNORM);
      CHECK(surf.misc_flags == MISC_SHARED);
      CHECK(surf.bind_flags ==
            (BIND_RENDER_TARGET | BIND_SHADER_RESOURCE | BIND_PRESENT));
      CHECK(surf.mip_levels == 1 && surf.array_size == 1 &&
            surf.sample_count == 1);
      {
         D3D9AllocPriv2 priv2;
         alloc_priv2_fill(7680ull * 1080, alloc_scanout(&board), &priv2);
         CHECK(priv2.flags == ALLOC_F_SCANOUT);
         CHECK(priv2.size == 7680ull * 1080);
      }
      /* 共享但不是主表面的资源（D3D9Ex 共享纹理：RenderTarget 位清掉、
       * Texture 位留着）不带 Primary 位。 */
      D3D9AllocInfo shared_not_primary = board_fullscreen_primary();
      shared_not_primary.primary = false;
      shared_not_primary.render_target = false;
      CHECK(own_path(&shared_not_primary) == OWN_YES);
      CHECK(!alloc_scanout(&shared_not_primary));
      CHECK(!alloc_scanout(NULL));
   }

   /* 4c. RKG_ALLOC_PRIV2 字段集：主表面装 F_SCANOUT，其余 0（CPU 可见）。 */
   {
      D3D9AllocPriv2 priv;
      memset(&priv, 0xAA, sizeof(priv));
      alloc_priv2_fill(2560ull * 480, true, &priv);
      CHECK(priv.magic == ALLOC_MAGIC && priv.version == ALLOC_VERSION_2);
      CHECK(priv.flags == ALLOC_F_SCANOUT);
      CHECK(priv.size == 2560ull * 480);
      CHECK(priv.alignment == 0 && priv.reserved == 0);

      alloc_priv2_fill(2560ull * 480, false, &priv);
      CHECK(priv.flags == 0);
      CHECK(priv.magic == ALLOC_MAGIC && priv.version == ALLOC_VERSION_2);

      alloc_priv2_fill(0, true, NULL);   /* 不崩即可 */
   }

   /* 4d. 打开方校验：跨进程输入按不可信核。 */
   {
      D3D9AllocInfo in = swapchain_x8r8g8b8();
      D3D9SurfPriv surf;
      CHECK(surf_priv_fill(&in, 640, 480, 2560, &surf));
      CHECK(surf_priv_check(sizeof(surf), &surf) == SURF_OK);
      CHECK(surf_priv_check(SURF_SIZE, &surf) == SURF_OK);
      CHECK(surf_priv_check(SURF_SIZE - 1, &surf) == SURF_BAD_MAGIC);

      const uint32_t good_magic = surf.magic;
      const uint32_t good_version = surf.version;

      surf.magic = 0;
      CHECK(surf_priv_check(sizeof(surf), &surf) == SURF_BAD_MAGIC);
      surf.magic = good_magic;
      surf.version = 2;
      CHECK(surf_priv_check(sizeof(surf), &surf) == SURF_BAD_VERSION);
      surf.version = good_version;

      surf.mip_levels = 2;
      CHECK(surf_priv_check(sizeof(surf), &surf) == SURF_BAD_LAYOUT);
      surf.mip_levels = 1;
      surf.modifier = 1;
      CHECK(surf_priv_check(sizeof(surf), &surf) == SURF_BAD_LAYOUT);
      surf.modifier = MODIFIER_LINEAR;

      surf.width = 0;
      CHECK(surf_priv_check(sizeof(surf), &surf) == SURF_BAD_GEOMETRY);
      surf.width = MAX_DIM + 1;
      CHECK(surf_priv_check(sizeof(surf), &surf) == SURF_BAD_GEOMETRY);
      surf.width = 640;
      surf.pitch = 0;
      CHECK(surf_priv_check(sizeof(surf), &surf) == SURF_BAD_GEOMETRY);
      surf.pitch = MAX_PITCH + 1;
      CHECK(surf_priv_check(sizeof(surf), &surf) == SURF_BAD_GEOMETRY);

      CHECK(surf_priv_check(sizeof(surf), NULL) == SURF_BAD_MAGIC);
   }

   /* 5. 开发板上实收的取值：窗口交换链的后备缓冲（探针 -clear）与渲染到纹理的
    *    纹理（探针 -tex）。日志原文 format=282 bind=0x100082 与 format=105
    *    bind=0x10000a 是 pipe 侧的值，这里按原样输入并核到 D3D9 侧的形态
    *    （开发板实测）。 */
   {
      /* 后备缓冲：X8R8G8B8（0x16）、256×256、单面、单 mip、采样数 1
       * （MultisampleType=0，pipe 侧 nr_samples=1）、非纹理的渲染目标。 */
      D3D9AllocInfo backbuffer;
      memset(&backbuffer, 0, sizeof(backbuffer));
      backbuffer.format = 0x16;         /* D3DDDIFMT_X8R8G8B8 */
      backbuffer.surf_count = 1;
      backbuffer.mip_levels = 1;
      backbuffer.multisample_type = 0;
      backbuffer.render_target = true;

      /* 修好后的判定：走自建分配，Present 才拿得到源分配句柄。 */
      CHECK(own_path(&backbuffer) == OWN_YES);

      /* 开发板 bind=0x100082 = RENDER_TARGET | DISPLAY_TARGET | SHARED，没有
       * SAMPLER_VIEW；pipe 格式 282 是 B8G8R8X8，与 format_to_dxgi(0x16) 同一
       * 族。这三项就是 D3D9Resource.cpp 的 D3D9PipeBind 与这张表的映射结果。 */
      CHECK(format_to_dxgi(0x16) == DXGI_B8G8R8X8_UNORM);
      CHECK(PIPE_FORMAT_B8G8R8X8_UNORM == 282);
      CHECK((PIPE_BIND_RENDER_TARGET | PIPE_BIND_DISPLAY_TARGET |
             PIPE_BIND_SHARED) == 0x100082);

      /* 256×256 的线性布局：行距 256 B 对齐后 1024 字节。 */
      CHECK(pitch_for(256, 4) == 1024);
      D3D9SurfPriv surf;
      memset(&surf, 0, sizeof(surf));
      CHECK(surf_priv_fill(&backbuffer, 256, 256, pitch_for(256, 4), &surf));
      CHECK(surf.width == 256 && surf.height == 256 && surf.pitch == 1024);
      CHECK(surf.format == DXGI_B8G8R8X8_UNORM);
      CHECK(surf.bind_flags == (BIND_RENDER_TARGET | BIND_PRESENT));

      /* -tex 的渲染到纹理：A8R8G8B8（0x15）、Texture 位在，bind=0x10000a =
       * RENDER_TARGET | SAMPLER_VIEW | SHARED。它不进自建分配，Present 因此
       * 交不出去（原因见 D3D9Present_test.cpp 的 no-source-allocation）。 */
      D3D9AllocInfo rtt = backbuffer;
      rtt.format = 21;                  /* D3DDDIFMT_A8R8G8B8 */
      rtt.texture = true;
      CHECK(own_path(&rtt) == OWN_NO_SAMPLED_RT);
      CHECK(PIPE_FORMAT_B8G8R8A8_UNORM == 105);
      CHECK((PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW |
             PIPE_BIND_SHARED) == 0x10000a);
   }

   /* 6. 开发板实收的完整形态：CreateResource 日志行的原文
    *    字段逐项输入（开发板实测）。flags 位值按
    *    [SDK: shared/d3dukmdt.h] 解码。 */
   {
      /* shape #0：-clear 的窗口后备缓冲。flags=0x00000081 =
       * RenderTarget|NotLockable（没有 Primary/DiscardRenderTarget 位），
       * pool=3（D3DDDIPOOL_LOCALVIDMEM [SDK: shared/d3dukmdt.h]），
       * 256x256 单面单 mip。走自建分配的判定与第 5 组一致。 */
      D3D9AllocInfo bb;
      memset(&bb, 0, sizeof(bb));
      bb.format = 22;               /* 日志原文 format=22 */
      bb.surf_count = 1;
      bb.mip_levels = 0;
      bb.multisample_type = 0;
      bb.render_target = true;
      CHECK(bb.format == 0x16);
      CHECK(own_path(&bb) == OWN_YES);
      CHECK(PIPE_FORMAT_B8G8R8X8_UNORM == 282);
      CHECK((PIPE_BIND_RENDER_TARGET | PIPE_BIND_DISPLAY_TARGET |
             PIPE_BIND_SHARED) == 0x100082);

      /* shape #13：-tex 的渲染到纹理。flags=0x00010081 =
       * Texture|RenderTarget|NotLockable，pool=2，256x256，mip 1。
       * 日志原文 pipe_format=105 bind=0x10000a -> sampled-render-target。 */
      D3D9AllocInfo rtt = bb;
      rtt.format = 21;
      rtt.mip_levels = 1;
      rtt.texture = true;
      CHECK(own_path(&rtt) == OWN_NO_SAMPLED_RT);
      CHECK(PIPE_FORMAT_B8G8R8A8_UNORM == 105);

      /* shape #14：-tex 的立方体纹理。flags=0x00030000 = Texture|CubeMap，
       * pool=1，4x4，6 面，无 RenderTarget 位 -> not-swapchain。 */
      D3D9AllocInfo cube;
      memset(&cube, 0, sizeof(cube));
      cube.format = 21;
      cube.surf_count = 6;
      cube.mip_levels = 1;
      cube.texture = true;
      cube.cubemap = true;
      CHECK(own_path(&cube) == OWN_NO_NOT_SWAPCHAIN);

      /* shape #1/#3：-tri 的顶点/索引缓冲。VertexBuffer|MightDrawFromLocked|
       * Dynamic（0x02080004）65536x1；IndexBuffer|WriteOnly|Dynamic|
       * MightDrawFromLocked（0x02100044）4096x1。日志原文 pipe_format=73、
       * bind=0x10 与 0x20。 */
      D3D9AllocInfo vb;
      memset(&vb, 0, sizeof(vb));
      vb.format = 100;              /* D3DDDIFMT_VERTEXDATA [SDK: d3dukmdt.h] */
      vb.vertex_buffer = true;
      CHECK(own_path(&vb) == OWN_NO_NOT_SWAPCHAIN);
      D3D9AllocInfo ib = vb;
      ib.format = 101;              /* D3DDDIFMT_INDEX16 */
      ib.vertex_buffer = false;
      ib.index_buffer = true;
      CHECK(own_path(&ib) == OWN_NO_NOT_SWAPCHAIN);
      CHECK(PIPE_FORMAT_R8_UINT == 73);
      CHECK(PIPE_BIND_VERTEX_BUFFER == 0x10);
      CHECK(PIPE_BIND_INDEX_BUFFER == 0x20);

      /* shape #7：-tex 的 BC 纹理。fourcc DXT1（0x31545844，日志原文
       * format=827611204）、Texture（0x00010000）、pool=1、4x4。日志原文
       * pipe_format=171 bind=0x8；DXT3/DXT5 的 #9/#11 是 172/173。 */
      D3D9AllocInfo dxt;
      memset(&dxt, 0, sizeof(dxt));
      dxt.format = 0x31545844u;     /* D3D9FourCC('D','X','T','1') */
      dxt.surf_count = 1;
      dxt.mip_levels = 1;
      dxt.texture = true;
      CHECK(dxt.format == 827611204u);
      CHECK(format_to_dxgi(dxt.format) == 0);
      CHECK(own_path(&dxt) == OWN_NO_NOT_SWAPCHAIN);
      CHECK(PIPE_FORMAT_DXT1_RGBA == 171);
      CHECK(PIPE_FORMAT_DXT3_RGBA == 172);
      CHECK(PIPE_FORMAT_DXT5_RGBA == 173);
      CHECK(PIPE_BIND_SAMPLER_VIEW == 0x8);

      /* shape #20：-tex 收尾的 CPU 读回暂存纹理。flags=0x00000000，
       * pool=1，256x256，日志原文 pipe_format=0 bind=0x0。 */
      D3D9AllocInfo staging = bb;
      staging.render_target = false;
      CHECK(own_path(&staging) == OWN_NO_NOT_SWAPCHAIN);
   }

   /* 7. 开发板实收的共享面私有数据（打开方口径）：dwm 经 D3D10/11 前端
    *    建的共享后备缓冲，日志原文 `CreateResource present/primary #1:
    *    DXGI_FORMAT_B8G8R8A8_UNORM 1024x832x1 MiscFlags=0x2 BindFlags=0xa8
    *    MipLevels=1 ArraySize=1 samples=1`（开发板实测），自建分配行
    *    `CreateSharedResource #1: 1024x832 pitch 4096 size 3407872`（同一次实测）。
    *    D3D9Ex 打开这份共享面时收到同一份 RKG_SURF_PRIV，按原样输入。D3D9
    *    侧 SharedResource 的建资源开发板没实收，按 SDK 逐值见第 3b 组。 */
   {
      d3d10umd_d9alloc::D3D9SurfPriv dwm;
      memset(&dwm, 0, sizeof(dwm));
      dwm.magic = SURF_MAGIC;
      dwm.version = SURF_VERSION;
      dwm.width = 1024;
      dwm.height = 832;
      dwm.pitch = 4096;                    /* 1024 × 4，256 B 已对齐 */
      dwm.format = DXGI_B8G8R8A8_UNORM;    /* D3D10/11 前端写 DXGI 原值 87 */
      dwm.bind_flags = 0xa8;               /* PRESENT | RENDER_TARGET | SHADER_RESOURCE */
      dwm.misc_flags = MISC_SHARED;        /* 0x2 */
      dwm.mip_levels = 1;
      dwm.array_size = 1;
      dwm.sample_count = 1;
      dwm.modifier = MODIFIER_LINEAR;
      CHECK(surf_priv_check(sizeof(dwm), &dwm) == SURF_OK);

      /* 打开方解格式：87 → A8R8G8B8，pipe 侧 B8G8R8A8（105），与创建方
       * D3D9FormatToPipe(A8R8G8B8) 同一张表（格式互映的闭环）。 */
      CHECK(dxgi_to_format(DXGI_B8G8R8A8_UNORM) == 21);
      CHECK(format_to_dxgi(21) == DXGI_B8G8R8A8_UNORM);
      CHECK(PIPE_FORMAT_B8G8R8A8_UNORM == 105);

      /* 行距 × 高不超分配大小：4096 × 832 = 3407872，与分配级行一致。 */
      CHECK((uint64_t)dwm.pitch * dwm.height == 3407872ull);

      /* 三个 BIND 位解回 pipe 绑定：PRESENT → DISPLAY_TARGET，其余原样。 */
      CHECK((dwm.bind_flags & BIND_PRESENT) == BIND_PRESENT);
      CHECK((dwm.bind_flags & BIND_RENDER_TARGET) == BIND_RENDER_TARGET);
      CHECK((dwm.bind_flags & BIND_SHADER_RESOURCE) == BIND_SHADER_RESOURCE);
      CHECK(MISC_SHARED == 0x2u);
   }

   /* 8. color_target：颜色目标的判定（缺省渲染目标与"没有 KMT 分配"说明
    *    共用）。开发板原样输入：TrackMania 窗口建设备与全屏 Reset 时的形态
    *    （flags 原值、格式），自动深度模板带 DiscardRenderTarget 到达。 */
   {
      /* 自动深度模板 0x00001082（ZBuffer|NotLockable|DiscardRenderTarget）、
       * 格式 75（D24S8）：不是颜色目标，自建分配判定照旧是 depth-stencil。 */
      D3D9AllocInfo depth;
      memset(&depth, 0, sizeof(depth));
      depth.format = 75;
      depth.surf_count = 1;
      depth.zbuffer = true;
      depth.discard_rt = true;
      CHECK(!color_target(&depth));
      CHECK(own_path(&depth) == OWN_NO_DEPTH);

      /* 16x16 深度模板 0x00000082（ZBuffer|NotLockable）。 */
      depth.discard_rt = false;
      CHECK(!color_target(&depth));

      /* 全屏共享主表面 0x00018881、格式 21：颜色目标，走自建分配。 */
      const D3D9AllocInfo primary = board_fullscreen_primary();
      CHECK(color_target(&primary));
      CHECK(own_path(&primary) == OWN_YES);

      /* 窗口后备缓冲 0x00001081（RenderTarget|NotLockable|
       * DiscardRenderTarget）、格式 21：颜色目标，走自建分配。 */
      D3D9AllocInfo back;
      memset(&back, 0, sizeof(back));
      back.format = 21;
      back.surf_count = 1;
      back.render_target = true;
      back.discard_rt = true;
      CHECK(color_target(&back));
      CHECK(own_path(&back) == OWN_YES);

      /* 1920x1080 渲染目标纹理 0x00010081（RenderTarget|NotLockable|
       * Texture），格式 21、23、31 三种（开发板实收）：颜色目标，留在屏建
       * （sampled-render-target），只是不能作 Present 的源。 */
      const uint32_t rtt_formats[] = { 21u, 23u, 31u };
      for (unsigned i = 0; i < sizeof(rtt_formats) / sizeof(rtt_formats[0]);
           ++i) {
         D3D9AllocInfo rtt;
         memset(&rtt, 0, sizeof(rtt));
         rtt.format = rtt_formats[i];
         rtt.surf_count = 1;
         rtt.mip_levels = 1;
         rtt.render_target = true;
         rtt.texture = true;
         CHECK(color_target(&rtt));
         CHECK(own_path(&rtt) == OWN_NO_SAMPLED_RT);
      }

      /* 顶点缓冲 0x02080004 与托管纹理 0x00010000：不是颜色目标。 */
      D3D9AllocInfo vb;
      memset(&vb, 0, sizeof(vb));
      vb.format = 100;
      vb.surf_count = 1;
      vb.vertex_buffer = true;
      CHECK(!color_target(&vb));
      D3D9AllocInfo tex;
      memset(&tex, 0, sizeof(tex));
      tex.format = 21;
      tex.surf_count = 10;
      tex.mip_levels = 10;
      tex.texture = true;
      CHECK(!color_target(&tex));

      /* 单独的 Primary 或 DiscardRenderTarget 位也算颜色目标；空输入不算。 */
      D3D9AllocInfo bit;
      memset(&bit, 0, sizeof(bit));
      bit.primary = true;
      CHECK(color_target(&bit));
      memset(&bit, 0, sizeof(bit));
      bit.discard_rt = true;
      CHECK(color_target(&bit));
      CHECK(!color_target(NULL));
   }

   /* 9. CPU 映射不了的自建分配与拷贝路线。d3d9probe -fsblack 的形态按开发板
    *    实测输入：pipe 格式 105（B8G8R8A8_UNORM），flags 位值按
    *    [SDK: shared/d3dukmdt.h] 解码。 */
   {
      CHECK(PIPE_FORMAT_B8G8R8A8_UNORM == 105);
      /* 主表面 bind=0x10008a、离屏渲染目标 bind=0x100082、运行时暂存面
       * bind=0x100002（开发板实测）。 */
      CHECK((PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW |
             PIPE_BIND_DISPLAY_TARGET | PIPE_BIND_SHARED) == 0x10008a);
      CHECK((PIPE_BIND_RENDER_TARGET | PIPE_BIND_DISPLAY_TARGET |
             PIPE_BIND_SHARED) == 0x100082);
      CHECK((PIPE_BIND_RENDER_TARGET | PIPE_BIND_SHARED) == 0x100002);

      /* 全屏共享主表面 0x00018881、1920x1080：走自建分配，带 F_SCANOUT，
       * CPU 映射不了（开发板实测内核建成第 2 段、不报 CpuVisible，
       * D3DKMTLock2 回 0xC000000D）。 */
      const D3D9AllocInfo primary = board_fullscreen_primary();
      CHECK(own_path(&primary) == OWN_YES);
      CHECK(alloc_cpu_invisible(&primary));
      /* 不带 SharedResource 的主表面（全屏建设备的普通交换链）同样映射不了 */
      D3D9AllocInfo primary_plain = primary;
      primary_plain.shared = false;
      primary_plain.texture = false;
      CHECK(own_path(&primary_plain) == OWN_YES);
      CHECK(alloc_cpu_invisible(&primary_plain));

      /* 窗口后备缓冲 0x00001081（RenderTarget|NotLockable|
       * DiscardRenderTarget）、640x480：自建分配，CPU 映射得了（窗口模式的
       * 读回判据 rc_read 在开发板上通过的就是这条路）。 */
      D3D9AllocInfo window_bb;
      memset(&window_bb, 0, sizeof(window_bb));
      window_bb.format = 21;
      window_bb.surf_count = 1;
      window_bb.render_target = true;
      window_bb.discard_rt = true;
      CHECK(own_path(&window_bb) == OWN_YES);
      CHECK(!alloc_cpu_invisible(&window_bb));

      /* 64x64 离屏渲染目标 0x00000081（RenderTarget|NotLockable）：自建
       * 分配，映射得了。 */
      D3D9AllocInfo small_rt = window_bb;
      small_rt.discard_rt = false;
      CHECK(own_path(&small_rt) == OWN_YES);
      CHECK(!alloc_cpu_invisible(&small_rt));

      /* 运行时为 GetFrontBufferData 建的暂存面 0x00000000、pool=3：不走
       * 自建分配（not-swapchain），也不算映射不了。 */
      D3D9AllocInfo front_tmp;
      memset(&front_tmp, 0, sizeof(front_tmp));
      front_tmp.format = 21;
      front_tmp.surf_count = 1;
      CHECK(own_path(&front_tmp) == OWN_NO_NOT_SWAPCHAIN);
      CHECK(!alloc_cpu_invisible(&front_tmp));
      CHECK(!alloc_cpu_invisible(NULL));

      /* 两边的 gallium 形态：B8G8R8A8 的 2D 单采样颜色面，屏答能作渲染
       * 目标、能采样。 */
      D3D9CopySide bb_side;
      memset(&bb_side, 0, sizeof(bb_side));
      bb_side.cpu_invisible = true;
      bb_side.tex2d = true;
      bb_side.samples = 1;
      bb_side.rt_ok = true;
      bb_side.sampler_ok = true;
      D3D9CopySide visible = bb_side;
      visible.cpu_invisible = false;

      /* StretchRect（后备缓冲正中 64x64 → 离屏渲染目标）与
       * GetFrontBufferData 的 Blt（前缓冲 → 暂存面）：源是主表面，走 GPU。
       * 改前走 CPU，Lock2 失败后目的面保持全 0，探针读到黑。 */
      D3D9CopyDecision d = copy_route(&bb_side, &visible);
      CHECK(d.route == COPY_ROUTE_GPU_BLIT && d.reason == COPY_REFUSE_NONE);
      /* GetRenderTargetData（离屏渲染目标 → 系统内存面）的读回与窗口模式
       * 的拷贝：两边都映射得了，照旧 CPU。 */
      d = copy_route(&visible, &visible);
      CHECK(d.route == COPY_ROUTE_CPU && d.reason == COPY_REFUSE_NONE);
      /* 读回资源的填充（主表面 → 线性暂存）、Lock 的写回与上传（线性暂存
       * → 主表面）、两边都映射不了。 */
      d = copy_route(&visible, &bb_side);
      CHECK(d.route == COPY_ROUTE_GPU_BLIT);
      d = copy_route(&bb_side, &bb_side);
      CHECK(d.route == COPY_ROUTE_GPU_BLIT);
      /* 空输入照旧 CPU（调用点不该这样调，判定不因此崩）。 */
      CHECK(copy_route(NULL, &bb_side).route == COPY_ROUTE_CPU);
      CHECK(copy_route(&bb_side, NULL).route == COPY_ROUTE_CPU);

      /* 五种拒绝原因逐个输入；映射得了的一边同样要满足 blit 的条件。 */
      D3D9CopySide s = bb_side;
      D3D9CopySide t = visible;
      t.tex2d = false;                    /* 目的是立方体或体纹理 */
      d = copy_route(&s, &t);
      CHECK(d.route == COPY_ROUTE_REFUSE && d.reason == COPY_REFUSE_NOT_2D);
      t = visible;
      s.samples = 4;                      /* 源多重采样 */
      d = copy_route(&s, &t);
      CHECK(d.route == COPY_ROUTE_REFUSE && d.reason == COPY_REFUSE_SAMPLES);
      s = bb_side;
      t.depth_stencil = true;
      d = copy_route(&s, &t);
      CHECK(d.route == COPY_ROUTE_REFUSE && d.reason == COPY_REFUSE_DEPTH);
      t = visible;
      t.compressed = true;
      d = copy_route(&s, &t);
      CHECK(d.route == COPY_ROUTE_REFUSE &&
            d.reason == COPY_REFUSE_COMPRESSED);
      t = visible;
      t.rt_ok = false;                    /* 目的格式不能作渲染目标 */
      d = copy_route(&s, &t);
      CHECK(d.route == COPY_ROUTE_REFUSE && d.reason == COPY_REFUSE_FORMAT);
      t = visible;
      s.sampler_ok = false;               /* 源格式不能采样 */
      d = copy_route(&s, &t);
      CHECK(d.route == COPY_ROUTE_REFUSE && d.reason == COPY_REFUSE_FORMAT);
      /* 只看源的采样与目的的渲染：源不能作渲染目标、目的不能采样不拒。 */
      s = bb_side;
      s.rt_ok = false;
      t.sampler_ok = false;
      CHECK(copy_route(&s, &t).route == COPY_ROUTE_GPU_BLIT);
      /* 几个原因同时命中时取判定次序的第一个：源不是 2D 先于多重采样。 */
      s = bb_side;
      s.tex2d = false;
      s.samples = 4;
      t = visible;
      t.depth_stencil = true;
      CHECK(copy_route(&s, &t).reason == COPY_REFUSE_NOT_2D);

      /* 两边各 7 个属性的全组合（采样数取 1 与 4）对照参考式。 */
      unsigned gpu = 0, cpu = 0, refuse = 0;
      for (unsigned a = 0; a < 128; ++a) {
         for (unsigned b = 0; b < 128; ++b) {
            D3D9CopySide sides[2];
            const unsigned bits[2] = { a, b };
            for (unsigned i = 0; i < 2; ++i) {
               sides[i].cpu_invisible = (bits[i] & 1u) != 0;
               sides[i].tex2d = (bits[i] & 2u) != 0;
               sides[i].samples = (bits[i] & 4u) ? 4u : 1u;
               sides[i].depth_stencil = (bits[i] & 8u) != 0;
               sides[i].compressed = (bits[i] & 16u) != 0;
               sides[i].rt_ok = (bits[i] & 32u) != 0;
               sides[i].sampler_ok = (bits[i] & 64u) != 0;
            }
            const D3D9CopySide *src = &sides[0];
            const D3D9CopySide *dst = &sides[1];
            const bool any_invisible = src->cpu_invisible || dst->cpu_invisible;
            const bool blit_ok =
               src->tex2d && dst->tex2d && src->samples == 1 &&
               dst->samples == 1 && !src->depth_stencil &&
               !dst->depth_stencil && !src->compressed && !dst->compressed &&
               src->sampler_ok && dst->rt_ok;
            const D3D9CopyRoute want =
               !any_invisible ? COPY_ROUTE_CPU
                              : (blit_ok ? COPY_ROUTE_GPU_BLIT
                                         : COPY_ROUTE_REFUSE);
            const D3D9CopyDecision got = copy_route(src, dst);
            CHECK(got.route == want);
            CHECK((got.route == COPY_ROUTE_REFUSE) ==
                  (got.reason != COPY_REFUSE_NONE));
            CHECK(got.reason < COPY_REFUSE_COUNT);
            gpu += got.route == COPY_ROUTE_GPU_BLIT;
            cpu += got.route == COPY_ROUTE_CPU;
            refuse += got.route == COPY_ROUTE_REFUSE;
         }
      }
      /* 两边都映射得了：其余 6 个属性两边各 64 种，共 64 × 64 组走 CPU。
       * 走 GPU：至少一边映射不了（3 种），两边都是单采样的 2D 颜色面，源能
       * 采样、目的能作渲染目标；源的渲染问答与目的的采样问答不影响结果
       * （各 2 种），共 3 × 2 × 2 组。 */
      CHECK(cpu == 64u * 64u);
      CHECK(gpu + cpu + refuse == 128u * 128u);
      CHECK(gpu == 3u * 2u * 2u);

      /* 原因名：枚举全值（含 COUNT 占位与越界值）都有名字，互不相同。 */
      const char *names[COPY_REFUSE_COUNT + 2];
      for (unsigned r = 0; r < COPY_REFUSE_COUNT + 2; ++r) {
         names[r] = copy_refuse_name((D3D9CopyRefuse)r);
         CHECK(names[r] != NULL && names[r][0] != '\0');
      }
      for (unsigned r = 0; r < COPY_REFUSE_COUNT; ++r)
         for (unsigned q = r + 1; q < COPY_REFUSE_COUNT; ++q)
            CHECK(strcmp(names[r], names[q]) != 0);
      CHECK(strcmp(names[COPY_REFUSE_COUNT], "unknown") == 0);
      CHECK(strcmp(names[COPY_REFUSE_COUNT + 1], "unknown") == 0);
      CHECK(strcmp(copy_refuse_name(COPY_REFUSE_FORMAT),
                   "format-not-rt-or-sampler") == 0);
   }

   /* 10. 打开的分配能不能 CPU 映射（open_cpu_invisible），与建资源一侧共用
    *     alloc_flags_cpu_invisible。 */
   {
      /* 10a. 开发板实测的打开：d3d9probe -share 的子进程打开 D3D9Ex 自建的
       *      64x64 共享纹理（三个架构相同）。打开行原文：allocations=1
       *      hAllocation0=0x40000800 private=56 bytes magic=0x544b4752；
       *      出口行：format=21 flags=0x00008801 size=64x64 pitch=256
       *      pipe_format=105 pipe_bind=0x8a。分配级私有数据不在日志里，按
       *      创建方的同一份代码生成：用途 RENDERTARGET 的共享纹理
       *      （RenderTarget|Texture|SharedResource，不带 Primary）。 */
      D3D9AllocInfo creator;
      memset(&creator, 0, sizeof(creator));
      creator.format = 21;         /* D3DDDIFMT_A8R8G8B8 */
      creator.surf_count = 1;
      creator.mip_levels = 1;
      creator.render_target = true;
      creator.texture = true;
      creator.shared = true;
      CHECK(own_path(&creator) == OWN_YES);
      CHECK(!alloc_cpu_invisible(&creator));
      CHECK(alloc_priv_flags(&creator) == 0u);
      CHECK(pitch_for(64, 4) == 256u);
      D3D9SurfPriv surf;
      CHECK(surf_priv_fill(&creator, 64, 64, pitch_for(64, 4), &surf));
      /* 资源级私有数据就是打开行里的 56 字节、魔数 0x544b4752。 */
      CHECK(SURF_SIZE == 56u && surf.magic == 0x544b4752u);
      CHECK(surf_priv_check(SURF_SIZE, &surf) == SURF_OK);
      CHECK(dxgi_to_format(surf.format) == 21u);
      /* 打开方把 BindFlags 译回 pipe 绑定：采样 | 渲染目标 | 显示目标 =
       * 出口行的 pipe_bind 0x8a；出口行 flags 0x00008801 = RenderTarget
       * (0x1) | SharedResource (0x800) | Primary (0x8000，由显示目标还原)
       * [SDK: shared/d3dukmdt.h]。 */
      CHECK(surf.bind_flags ==
            (BIND_SHADER_RESOURCE | BIND_RENDER_TARGET | BIND_PRESENT));
      CHECK((PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_RENDER_TARGET |
             PIPE_BIND_DISPLAY_TARGET) == 0x8a);
      CHECK((0x1u | 0x800u | 0x8000u) == 0x00008801u);

      D3D9AllocPriv2 priv2;
      alloc_priv2_fill((uint64_t)surf.pitch * 64, alloc_scanout(&creator),
                       &priv2);
      D3D9OpenAllocView share;
      memset(&share, 0, sizeof(share));
      share.alloc_count = 1;
      share.priv_size = ALLOC_PRIV2_SIZE;
      share.magic = priv2.magic;
      share.version = priv2.version;
      share.flags = priv2.flags;
      D3D9OpenCpuDecision d = open_cpu_invisible(&share);
      CHECK(!d.cpu_invisible);
      CHECK(d.basis == OPEN_CPU_ALLOC_FLAGS && d.flags == 0u);
      CHECK(strcmp(open_cpu_basis_name(d.basis), "alloc-priv-flags") == 0);

      /* 10b. -fsblack 的全屏共享主表面（0x00018881、1920x1080、行距 7680，
       *      开发板实测内核建成 "segment 2 only, not cpu visible"）：别的进程
       *      打开它时读到的分配级私有数据带 F_SCANOUT，判映射不了，与建资源
       *      一侧的判定相同。 */
      const D3D9AllocInfo primary = board_fullscreen_primary();
      alloc_priv2_fill(7680ull * 1080, alloc_scanout(&primary), &priv2);
      CHECK(priv2.flags == ALLOC_F_SCANOUT);
      D3D9OpenAllocView fs = share;
      fs.flags = priv2.flags;
      d = open_cpu_invisible(&fs);
      CHECK(d.cpu_invisible && d.basis == OPEN_CPU_ALLOC_FLAGS);
      CHECK(d.flags == ALLOC_F_SCANOUT);
      CHECK(d.cpu_invisible == alloc_cpu_invisible(&primary));

      /* 10c. 不带分配级私有数据的打开（别的驱动或组件建的分配、按内核资源
       *      句柄导入）：依据定不下，判映射不了，原因 no-alloc-priv。 */
      D3D9OpenAllocView none;
      memset(&none, 0, sizeof(none));
      none.alloc_count = 1;
      d = open_cpu_invisible(&none);
      CHECK(d.cpu_invisible && d.basis == OPEN_CPU_NO_ALLOC_PRIV);
      CHECK(d.flags == 0u);
      CHECK(strcmp(open_cpu_basis_name(d.basis), "no-alloc-priv") == 0);
      /* 不足 48 字节（只有 32 字节的 RKG_ALLOC_PRIV 头）同样定不下，即使头里
       * 的标志是 0。 */
      D3D9OpenAllocView shortp = share;
      shortp.priv_size = ALLOC_PRIV_SIZE;
      d = open_cpu_invisible(&shortp);
      CHECK(d.cpu_invisible && d.basis == OPEN_CPU_NO_ALLOC_PRIV);
      shortp.priv_size = ALLOC_PRIV2_SIZE - 1;
      CHECK(open_cpu_invisible(&shortp).basis == OPEN_CPU_NO_ALLOC_PRIV);
      /* 多于 48 字节的私有数据按前 48 字节读，正常判。 */
      D3D9OpenAllocView longp = share;
      longp.priv_size = 64;
      d = open_cpu_invisible(&longp);
      CHECK(d.basis == OPEN_CPU_ALLOC_FLAGS && !d.cpu_invisible);
      /* 魔数不是 'AKGR'（例如把资源级的 'TKGR' 放在分配级）或版本不是 2：
       * 不是本驱动的分配级私有数据，判映射不了。 */
      D3D9OpenAllocView foreign = share;
      foreign.priv_size = 56;
      foreign.magic = SURF_MAGIC;
      d = open_cpu_invisible(&foreign);
      CHECK(d.cpu_invisible && d.basis == OPEN_CPU_FOREIGN_ALLOC_PRIV);
      CHECK(strcmp(open_cpu_basis_name(d.basis), "foreign-alloc-priv") == 0);
      foreign = share;
      foreign.version = 1;
      CHECK(open_cpu_invisible(&foreign).basis == OPEN_CPU_FOREIGN_ALLOC_PRIV);
      foreign.version = 3;
      CHECK(open_cpu_invisible(&foreign).cpu_invisible);
      /* 分配不止一个：本驱动的共享资源只有一个分配，判映射不了。分配数 0
       * 在调用点已按 no-allocations 拒，判定照样不崩。 */
      D3D9OpenAllocView multi = share;
      multi.alloc_count = 2;
      d = open_cpu_invisible(&multi);
      CHECK(d.cpu_invisible && d.basis == OPEN_CPU_MULTI_ALLOC);
      multi.alloc_count = 0;
      CHECK(open_cpu_invisible(&multi).basis == OPEN_CPU_MULTI_ALLOC);
      d = open_cpu_invisible(NULL);
      CHECK(d.cpu_invisible && d.basis == OPEN_CPU_NO_ALLOC_PRIV);

      /* 10d. 分配级私有标志逐值：内核不报 CpuVisible 的两种组合——F_SCANOUT
       *      （0x8）与 D3D10/11 前端共享可显示表面的 F_DISPLAYABLE |
       *      F_NO_CPU_VISIBLE（0x21）——判映射不了；单带 F_NO_CPU_VISIBLE
       *      （0x1）按创建方的声明判映射不了；F_DISPLAYABLE 单独（0x20，段集合
       *      含光圈段）、F_EXCLUSIVE（0x2）、F_UNCACHED（0x4）、
       *      F_SCANOUT_TEST（0x10）内核照报 CpuVisible，判映射得了。 */
      CHECK(ALLOC_F_NO_CPU_VISIBLE == 0x1u && ALLOC_F_SCANOUT == 0x8u &&
            ALLOC_F_DISPLAYABLE == 0x20u);
      CHECK(alloc_flags_cpu_invisible(0x8u));
      CHECK(alloc_flags_cpu_invisible(0x21u));
      CHECK(alloc_flags_cpu_invisible(0x1u));
      CHECK(alloc_flags_cpu_invisible(0x28u));
      CHECK(!alloc_flags_cpu_invisible(0x0u));
      CHECK(!alloc_flags_cpu_invisible(0x20u));
      CHECK(!alloc_flags_cpu_invisible(0x2u));
      CHECK(!alloc_flags_cpu_invisible(0x4u));
      CHECK(!alloc_flags_cpu_invisible(0x10u));
      /* 16 位标志全值：打开方的结论等于参考式，且与建资源一侧用同一函数。 */
      unsigned invisible = 0;
      for (uint32_t f = 0; f <= 0xFFFFu; ++f) {
         D3D9OpenAllocView v = share;
         v.flags = f;
         const D3D9OpenCpuDecision got = open_cpu_invisible(&v);
         const bool want = (f & 0x1u) != 0 || (f & 0x8u) != 0;
         CHECK(got.basis == OPEN_CPU_ALLOC_FLAGS);
         CHECK(got.cpu_invisible == want);
         CHECK(got.cpu_invisible == alloc_flags_cpu_invisible(f));
         CHECK(got.flags == f);
         invisible += got.cpu_invisible;
      }
      /* 0x1 与 0x8 两位都不带的占 1/4 */
      CHECK(invisible == 0x10000u - 0x4000u);

      /* 建资源一侧：alloc_cpu_invisible 等于"按将写进私有数据的标志判"，
       * 主表面以外的自建分配写 0、映射得了。 */
      D3D9AllocInfo window_bb = swapchain_x8r8g8b8();
      CHECK(alloc_priv_flags(&window_bb) == 0u);
      CHECK(!alloc_cpu_invisible(&window_bb));
      CHECK(alloc_priv_flags(&primary) == ALLOC_F_SCANOUT);
      CHECK(alloc_priv_flags(NULL) == 0u);

      /* 依据名：枚举全值（含 COUNT 占位与越界值）都有名字，互不相同。 */
      const char *names[OPEN_CPU_BASIS_COUNT + 2];
      for (unsigned b = 0; b < OPEN_CPU_BASIS_COUNT + 2; ++b) {
         names[b] = open_cpu_basis_name((D3D9OpenCpuBasis)b);
         CHECK(names[b] != NULL && names[b][0] != '\0');
      }
      for (unsigned b = 0; b < OPEN_CPU_BASIS_COUNT; ++b)
         for (unsigned q = b + 1; q < OPEN_CPU_BASIS_COUNT; ++q)
            CHECK(strcmp(names[b], names[q]) != 0);
      CHECK(strcmp(names[OPEN_CPU_BASIS_COUNT], "unknown") == 0);
      CHECK(strcmp(names[OPEN_CPU_BASIS_COUNT + 1], "unknown") == 0);
      CHECK(strcmp(open_cpu_basis_name(OPEN_CPU_MULTI_ALLOC),
                   "multi-allocation") == 0);
   }

   if (g_failures) {
      fprintf(stderr, "D3D9Alloc_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("D3D9Alloc_test: all passed\n");
   return 0;
}
