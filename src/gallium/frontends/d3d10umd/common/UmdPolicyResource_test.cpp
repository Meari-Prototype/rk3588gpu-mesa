/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UmdPolicyResource_test.cpp --
 *    UmdPolicy.h 共享分配、子资源拷贝拆分、CPU 不可见、共享拒绝与打开形态、
 *    可映射缺省、纹理布局、WDDM 2.0 舍弃字段、DSA 变体与可显示视频表面
 *    纯逻辑的 PC 单测（从 UmdPolicy_test.cpp 拆出）。
 * 文档：D3D
 */

#include "UmdPolicy_test_priv.h"

void
test_shared_alloc_plan(void)
{
   /* 16. 共享与主表面分配的分类 SharedAllocPlanFor（文件头第六节）。开发板原值：
    *     应用的翻页交换链缓冲 B8G8R8A8_UNORM 1920x1080、MiscFlags=0x20002、
    *     BindFlags=0xa8、pPrimaryDesc 非空（Flags 0x1 = DXGI_DDI_PRIMARY_OPTIONAL，
    *     VidPnSourceId 0 或 0xFFFFFFFF，开发板实测）；dwm 的交换链缓冲
    *     MiscFlags=0x0、BindFlags=0xa8、没有描述（开发板实测）；dwm 的主表面
    *     MiscFlags=0x20000（不共享）、带描述（开发板实测）；R16G16B16A16_FLOAT 与
    *     R10G10B10A2_UNORM 的 64x64 可显示纹理 misc 0x20002、bind 0xa0、描述 Flags 0x1
    *     （开发板实测）。 */
   {
      const unsigned DISP = DDI_MISC_SHARED | DDI_MISC_DISPLAYABLE_SURFACE;   /* 0x20002 */
      const unsigned OPTIONAL = 0x1u;
      SharedAllocInput in;
      SharedAllocPlan p;

      CHECK(DDI_PRIMARY_INDIRECT == 0x8u);

      /* 应用的翻页交换链缓冲：共享的显示候选，0x21，置 Primary，源号按原样写 0 */
      in = { true, OPTIONAL, 0u, DISP, DXGI_FMT_B8G8R8A8_UNORM, false };
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_DISPLAYABLE && p.priv_flags == 0x21u);
      CHECK(p.primary && p.vidpn_source_id == 0u && !p.source_id_replaced);
      CHECK(p.display_candidate && !p.no_scanout);
      /* 描述源号是运行库的无效回答 0xFFFFFFFF：改填 0 并记下改过 */
      in.primary_source_id = DDI_PRIMARY_SRC_ID_INVALID;
      p = SharedAllocPlanFor(in);
      CHECK(p.primary && p.vidpn_source_id == 0u && p.source_id_replaced);
      /* 有效的非 0 源号按原样写 */
      in.primary_source_id = 1u;
      p = SharedAllocPlanFor(in);
      CHECK(p.vidpn_source_id == 1u && !p.source_id_replaced);
      /* pPrimaryDesc->Flags 为 0 与 NONPREROTATED（0x2）结论相同 */
      in.primary_source_id = 0u;
      in.primary_flags = 0u;
      CHECK(SharedAllocPlanFor(in).primary);
      in.primary_flags = 0x2u;
      CHECK(SharedAllocPlanFor(in).primary);

      /* 换算格式不能扫描的两种必需格式：按普通共享建（私有标志 0），Primary 照置
       * （dxgkrnl 对带 SharedDisplayable 的建分配要求它），描述回 NO_SCANOUT */
      in = { true, OPTIONAL, 0u, DISP, DXGI_FMT_R16G16B16A16_FLOAT, false };
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_PLAIN && p.priv_flags == 0u);
      CHECK(p.primary && p.display_candidate && p.no_scanout);
      in.format = DXGI_FMT_R10G10B10A2_UNORM;
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_PLAIN && p.primary && p.no_scanout);
      /* R10G10B10A2_UNORM 按 AFBC 建时可扫描：进显示类，不回 NO_SCANOUT */
      in.afbc = true;
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_DISPLAYABLE && p.priv_flags == 0x21u && !p.no_scanout);

      /* 合成交换链的缓冲（可显示位、没有描述）：显示类，不置 Primary */
      in = { false, 0u, 0u, DISP, DXGI_FMT_B8G8R8A8_UNORM, false };
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_DISPLAYABLE && !p.primary && !p.no_scanout);
      CHECK(p.vidpn_source_id == 0u);

      /* dwm 的交换链缓冲：普通共享以外的路线都不进 */
      in = { false, 0u, 0u, 0x0u, DXGI_FMT_B8G8R8A8_UNORM, false };
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_PLAIN && p.priv_flags == 0u && !p.primary);
      CHECK(!p.display_candidate);
      /* dwm / DComp 的共享面（0x2，没有描述）：普通共享 */
      in.misc_flags = DDI_MISC_SHARED;
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_PLAIN && !p.primary);

      /* dwm 的主表面（不共享、带描述）：F_SCANOUT 并置 Primary */
      in = { true, OPTIONAL, 0u, 0x20000u, DXGI_FMT_B8G8R8A8_UNORM, false };
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_PRIMARY && p.priv_flags == 0x8u && p.primary);
      /* 不共享的主表面不看格式；格式不能扫描时回 NO_SCANOUT */
      in.format = DXGI_FMT_NV12;
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_PRIMARY && p.primary && p.no_scanout);

      /* 带描述的共享资源不带可显示位（接口低于 2.0 时运行时不设这一位）：按
       * rosumd 置 Primary，格式能扫描时进显示类 */
      in = { true, OPTIONAL, 0u, DDI_MISC_SHARED, DXGI_FMT_B8G8R8A8_UNORM, false };
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_DISPLAYABLE && p.primary && p.display_candidate);

      /* 间接呈现（INDIRECT）：不经扫描，不置 Primary；带可显示位时仍按显示类建 */
      in = { true, DDI_PRIMARY_INDIRECT, 0u, DISP, DXGI_FMT_B8G8R8A8_UNORM, false };
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_DISPLAYABLE && !p.primary);
      in.misc_flags = DDI_MISC_SHARED;
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_PLAIN && !p.primary && !p.display_candidate);
      in.misc_flags = 0u;
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_PLAIN && !p.primary);

      /* SDK 头的未定取值：描述 Flags 全 1（含 INDIRECT）、格式 UNKNOWN（0）、
       * MiscFlags 全 1（含 SHARED 与可显示位） */
      in = { true, 0xffffffffu, 0u, DISP, DXGI_FMT_B8G8R8A8_UNORM, false };
      CHECK(!SharedAllocPlanFor(in).primary);
      in = { true, OPTIONAL, 0u, DISP, 0u, false };
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_PLAIN && p.primary && p.no_scanout);
      in = { false, 0u, 0u, 0xffffffffu, DXGI_FMT_B8G8R8A8_UNORM, false };
      CHECK(SharedAllocPlanFor(in).cls == SHARED_ALLOC_DISPLAYABLE);

      /* 格式分档：六个 32 位 RGB 线性即可扫描，其余（含 10 位线性）按普通共享 */
      const unsigned scanout_ok[] = {
         DXGI_FMT_B8G8R8A8_UNORM, DXGI_FMT_B8G8R8X8_UNORM, DXGI_FMT_R8G8B8A8_UNORM,
         DXGI_FMT_B8G8R8A8_UNORM_SRGB, DXGI_FMT_B8G8R8X8_UNORM_SRGB,
         DXGI_FMT_R8G8B8A8_UNORM_SRGB,
      };
      const unsigned not_ok[] = {
         DXGI_FMT_NV12, DXGI_FMT_YUY2, DXGI_FMT_R10G10B10A2_UNORM,
         DXGI_FMT_R16G16B16A16_FLOAT, 2u /* R32G32B32A32_UINT */, 0u /* UNKNOWN */,
      };
      for (unsigned i = 0; i < sizeof scanout_ok / sizeof scanout_ok[0]; i++) {
         CHECK(FormatScanoutOkFor(scanout_ok[i], false));
         in = { true, OPTIONAL, 0u, DISP, scanout_ok[i], false };
         CHECK(SharedAllocPlanFor(in).cls == SHARED_ALLOC_DISPLAYABLE);
      }
      for (unsigned i = 0; i < sizeof not_ok / sizeof not_ok[0]; i++) {
         CHECK(!FormatScanoutOkFor(not_ok[i], false));
         in = { true, OPTIONAL, 0u, DISP, not_ok[i], false };
         p = SharedAllocPlanFor(in);
         CHECK(p.cls == SHARED_ALLOC_PLAIN && p.priv_flags == 0u && p.no_scanout);
      }
      CHECK(strcmp(SharedAllocClassName(SHARED_ALLOC_PLAIN), "plain") == 0);
      CHECK(strcmp(SharedAllocClassName(SHARED_ALLOC_PRIMARY), "primary") == 0);
      CHECK(strcmp(SharedAllocClassName(SHARED_ALLOC_DISPLAYABLE), "displayable") == 0);

      /* CheckFormatSupport 报可显示位的六种（开发板实测：不报时 10 与 24 的
       * 可显示纹理在运行库被按 E_OUTOFMEMORY 拒）：四种 RGB 与两种视频格式
       * NV12、YUY2（第 48 节核可显示视频表面的建法）；其余（含 P010、AYUV）
       * 不报 */
      CHECK(DisplayableFormatOk(DXGI_FMT_B8G8R8A8_UNORM));
      CHECK(DisplayableFormatOk(DXGI_FMT_R8G8B8A8_UNORM));
      CHECK(DisplayableFormatOk(DXGI_FMT_R16G16B16A16_FLOAT));
      CHECK(DisplayableFormatOk(DXGI_FMT_R10G10B10A2_UNORM));
      CHECK(!DisplayableFormatOk(DXGI_FMT_B8G8R8X8_UNORM));
      CHECK(!DisplayableFormatOk(DXGI_FMT_B8G8R8A8_UNORM_SRGB));
      CHECK(!DisplayableFormatOk(DXGI_FMT_B8G8R8X8_UNORM_SRGB));
      CHECK(!DisplayableFormatOk(DXGI_FMT_R8G8B8A8_UNORM_SRGB));
      CHECK(DisplayableFormatOk(DXGI_FMT_NV12));
      CHECK(DisplayableFormatOk(DXGI_FMT_YUY2));
      CHECK(!DisplayableFormatOk(DXGI_FMT_P010));
      CHECK(!DisplayableFormatOk(DXGI_FMT_AYUV));
      CHECK(!DisplayableFormatOk(0u));           /* DXGI_FORMAT_UNKNOWN */
      CHECK(!DisplayableFormatOk(0xffffffffu));  /* DXGI_FORMAT_FORCE_UINT */
   }
}

void
test_copy_split_subresource(void)
{
   /* 17. 拷贝的子资源拆分（CopySplitSubresource）。资源拷贝本身只调驱动的
    *     resource_copy_region，不在前端选路。 */
   {
     /* 区域拷贝：子资源号拆级与层（mip 数 = last_level + 1）——多级与 2D 数组
       * 各传入一组 */
      {
         unsigned level, layer;
         CopySplitSubresource(0, 3, &level, &layer);
         CHECK(level == 0 && layer == 0);
         CopySplitSubresource(2, 3, &level, &layer);      /* 3 mip：末级 */
         CHECK(level == 2 && layer == 0);
         CopySplitSubresource(3, 3, &level, &layer);
         CHECK(level == 0 && layer == 1);
         CopySplitSubresource(5, 3, &level, &layer);      /* 3 层 × 3 mip：第 1 层第 2 级 */
         CHECK(level == 2 && layer == 1);
         CopySplitSubresource(1, 2, &level, &layer);      /* 2D 数组 4 层 × 2 mip */
         CHECK(level == 1 && layer == 0);
         CopySplitSubresource(7, 2, &level, &layer);
         CHECK(level == 1 && layer == 3);
      }
   }
}

void
test_cpu_invisible_and_subresource_copy(void)
{
   /* 26. CPU 映射不了的分配与 DXGI Blt 的子资源拷贝（文件头第十四节）。分配私有
    *     标志的判法：F_SCANOUT 的主表面（独占全屏的那一块）与 0x21 并列判映射不了；
    *     拷法按格式、两边采样数与拉伸逐项传入（采样数 0/1/2/4/8/16）；矩形的全零、
    *     子矩形、越界与空矩形。 */
   {
      /* 私有标志：两位并列——F_NO_CPU_VISIBLE（创建方声明这块分配不映射，0x21 的
       * 共享可显示缓冲是常用的一种）与 F_SCANOUT（主表面）。 */
      CHECK(!AllocPrivCpuInvisible(0x0u));
      CHECK(AllocPrivCpuInvisible(DDI_PRIV_F_NO_CPU_VISIBLE));
      /* F_SCANOUT 单独：本驱动建主表面时写的就是这一位（0x8）；开发板实测，内核日志
       * 对这样的分配写 "scanout primary: segment 2 only, not cpu visible"，
       * D3DKMTLock2 对它回 0xC000000D（见 rk3588gpu-win/docs/d3d9/resources/blt/README.md 的
       * "CPU 映射不了的主表面"）。 */
      CHECK(AllocPrivCpuInvisible(DDI_PRIV_F_SCANOUT));
      CHECK(AllocPrivCpuInvisible(0x8u));
      /* 与 0x21 同时：0x29 是 F_SCANOUT | F_DISPLAYABLE | F_NO_CPU_VISIBLE */
      CHECK(AllocPrivCpuInvisible(DDI_PRIV_F_SCANOUT | DDI_PRIV_F_DISPLAYABLE |
                                  DDI_PRIV_F_NO_CPU_VISIBLE));
      CHECK(AllocPrivCpuInvisible(0x29u));
      CHECK(AllocPrivCpuInvisible(0x21u));
      /* 都没有：普通共享（0x20）与普通资源（0x0）都映射得了 */
      CHECK(!AllocPrivCpuInvisible(DDI_PRIV_F_DISPLAYABLE));
      CHECK(!AllocPrivCpuInvisible(0x20u));
      CHECK(AllocPrivCpuInvisible(0xFFFFFFFFu));
      /* 全 1 去掉这两位（0x1、0x8）才映射得了：判定只认这两位 */
      CHECK(!AllocPrivCpuInvisible(0xFFFFFFF6u));
      /* 接口档低于 3.0：内核照报 CpuVisible，判定不看档位（用户态查不到内核编译档，
       * 适配器私有应答里没有这一项），同一组标志仍判映射不了——此时只多一次 GPU
       * 中转，像素结果与 CPU 拷贝相同。这两位之外再加无关位，答案不变。 */
      CHECK(AllocPrivCpuInvisible(0x8u));
      CHECK(AllocPrivCpuInvisible(0x8u | 0x2u | 0x4u));
      CHECK(!AllocPrivCpuInvisible(0x2u | 0x4u));
      /* 只能放在扫描段（驻留宽限期固定 1 s）：可显示与不可 CPU 访问两位都带
       * （0x21），或带 F_SCANOUT（0x8）。单独带 F_NO_CPU_VISIBLE（0x1）或
       * F_DISPLAYABLE（0x20）的都可放段 1，不在此列。0x21、0x8、0x29 与 0x20
       * 的取值是开发板实测的私有标志。 */
      CHECK(AllocPrivScanoutOnly(0x21u));
      CHECK(AllocPrivScanoutOnly(DDI_PRIV_F_DISPLAYABLE |
                                 DDI_PRIV_F_NO_CPU_VISIBLE));
      CHECK(AllocPrivScanoutOnly(DDI_PRIV_F_SCANOUT));
      CHECK(AllocPrivScanoutOnly(0x8u));
      CHECK(!AllocPrivScanoutOnly(0x20u));
      CHECK(!AllocPrivScanoutOnly(DDI_PRIV_F_DISPLAYABLE));
      CHECK(!AllocPrivScanoutOnly(0x1u));
      CHECK(!AllocPrivScanoutOnly(DDI_PRIV_F_NO_CPU_VISIBLE));
      CHECK(!AllocPrivScanoutOnly(0x0u));
      CHECK(AllocPrivScanoutOnly(0x29u));
      /* 分类给出的私有标志：主表面 0x8、共享显示类 0x21 判映射不了，普通共享不 */
      {
         SharedAllocInput in = { true, 0x1u, 0u, 0x20000u, DXGI_FMT_B8G8R8A8_UNORM, false };
         CHECK(SharedAllocPlanFor(in).priv_flags == 0x8u);
         CHECK(AllocPrivCpuInvisible(SharedAllocPlanFor(in).priv_flags));
         in.misc_flags = DDI_MISC_SHARED | DDI_MISC_DISPLAYABLE_SURFACE;
         CHECK(AllocPrivCpuInvisible(SharedAllocPlanFor(in).priv_flags));
         in.misc_flags = DDI_MISC_SHARED;
         in.has_primary_desc = false;
         CHECK(!AllocPrivCpuInvisible(SharedAllocPlanFor(in).priv_flags));
      }

      /* DXGI Blt、拷贝式轮换与 hDst 呈现的拷法（SubresourceCopyRouteFor，文件头第十四节）。
       * 开发板原样：应用翻页交换链缓冲 256x256 B8G8R8A8 单采样、私有标志 0x21（开发板
       * 实测）拷进同格式 STAGING：原样拷贝，CPU 映射不了的一边由驱动处理。 */
      CHECK(SubresourceCopyRouteFor(true, 1, 1, false) == SUBCOPY_COPY_REGION);
      CHECK(SubresourceCopyRouteFor(true, 0, 0, false) == SUBCOPY_COPY_REGION);   /* 0 按 1 */
      CHECK(SubresourceCopyRouteFor(true, 0, 1, false) == SUBCOPY_COPY_REGION);
      /* 格式不同（UNORM 与 SRGB 也算不同）或拉伸：blit */
      CHECK(SubresourceCopyRouteFor(false, 1, 1, false) == SUBCOPY_BLIT);
      CHECK(SubresourceCopyRouteFor(true, 1, 1, true) == SUBCOPY_BLIT);
      CHECK(SubresourceCopyRouteFor(false, 0, 0, true) == SUBCOPY_BLIT);
      /* 源多采样、目的单采样：解析（Flags.Resolve 置不置都一样）；格式不同、拉伸照解析 */
      const unsigned ms[] = { 2, 4, 8, 16 };
      for (unsigned i = 0; i < sizeof ms / sizeof ms[0]; i++) {
         CHECK(SubresourceCopyRouteFor(true, ms[i], 1, false) == SUBCOPY_RESOLVE);
         CHECK(SubresourceCopyRouteFor(true, ms[i], 0, false) == SUBCOPY_RESOLVE);
         CHECK(SubresourceCopyRouteFor(false, ms[i], 1, true) == SUBCOPY_RESOLVE);
         /* 两边同采样数、同格式、不拉伸：原样拷 */
         CHECK(SubresourceCopyRouteFor(true, ms[i], ms[i], false) == SUBCOPY_COPY_REGION);
         /* 两边多采样又要转换或拉伸、目的多采样而源采样数不同：拒绝 */
         CHECK(SubresourceCopyRouteFor(false, ms[i], ms[i], false) == SUBCOPY_REFUSE_SAMPLES);
         CHECK(SubresourceCopyRouteFor(true, ms[i], ms[i], true) == SUBCOPY_REFUSE_SAMPLES);
         CHECK(SubresourceCopyRouteFor(true, 1, ms[i], false) == SUBCOPY_REFUSE_SAMPLES);
         CHECK(SubresourceCopyRouteFor(true, 0, ms[i], false) == SUBCOPY_REFUSE_SAMPLES);
      }
      CHECK(SubresourceCopyRouteFor(true, 4, 2, false) == SUBCOPY_REFUSE_SAMPLES);
      CHECK(strcmp(SubresourceCopyRouteName(SUBCOPY_COPY_REGION), "copy_region") == 0);
      CHECK(strcmp(SubresourceCopyRouteName(SUBCOPY_BLIT), "blit") == 0);
      CHECK(strcmp(SubresourceCopyRouteName(SUBCOPY_RESOLVE), "blit(resolve)") == 0);
      CHECK(strcmp(SubresourceCopyRouteName(SUBCOPY_REFUSE_SAMPLES), "refused(samples)") == 0);

      /* 矩形（CopyClipRect）：全零 = 整个子资源；其余截到子资源内；空矩形 */
      {
         CopySpan r = CopyClipRect(0, 0, 0, 0, 256, 256);
         CHECK(!r.empty && r.x0 == 0 && r.y0 == 0 && r.x1 == 256 && r.y1 == 256);
         /* Blt1 的源子矩形不在原点：原样保留起点 */
         r = CopyClipRect(64, 32, 192, 160, 256, 256);
         CHECK(!r.empty && r.x0 == 64 && r.y0 == 32 && r.x1 == 192 && r.y1 == 160);
         /* 越界的右下角截到子资源边界 */
         r = CopyClipRect(200, 200, 300, 400, 256, 256);
         CHECK(!r.empty && r.x1 == 256 && r.y1 == 256);
         /* 起点在边界外、左右相等、左大于右：都为空 */
         CHECK(CopyClipRect(256, 0, 300, 10, 256, 256).empty);
         CHECK(CopyClipRect(10, 10, 10, 20, 256, 256).empty);
         CHECK(CopyClipRect(20, 10, 10, 20, 256, 256).empty);
         /* 子资源本身为 0 宽（不会出现，仍判空） */
         CHECK(CopyClipRect(0, 0, 0, 0, 0, 16).empty);
         /* Edge 的 929x1004 后备缓冲整幅（开发板实测） */
         r = CopyClipRect(0, 0, 0, 0, 929, 1004);
         CHECK(!r.empty && r.x1 == 929 && r.y1 == 1004);
      }
   }
}

void
test_shared_alloc_shape(void)
{
   /* 27. 共享路线的形状判定（SharedAllocShapeOk，文件头第十五节）。
    *     三组组合逐项传入：不问 ExtendedResourceSharing 都
    *     保证可共享的 1 mip、1 层；ERS=1 另外可共享的多 mip、多层与组合；即使
    *     ERS=1 也不能共享的多重采样（维度与格式、绑定、用法的拒绝另有用例，本函数
    *     只看形状）。并原样传入开发板 dwm 的共享面（1920x1080 B8G8R8A8、MiscFlags
    *     0x2、BindFlags 0xa8，1 mip、1 层）——必须仍走共享路线。 */
   {
      /* 保证可共享（第一组）：2D、1 mip、1 层、单采样。gallium 的采样数
       * 0 与 1 都是单采样（CreateResource 原判定 <= 1 同口径） */
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D, 1, 1, 1));
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D, 1, 1, 0));
      /* ERS=1 另外可共享（第二组）：探针 -sharex 的形状——7 mip、4 层、
       * 7x4；上限恰好取满（15 级 = D3D11_REQ_MIP_LEVELS、2048 层 =
       * D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION） */
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D, 7, 1, 1));
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D, 1, 4, 1));
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D, 7, 4, 1));
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D, SHARED_MAX_MIP_LEVELS, 1, 1));
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D, 1, SHARED_MAX_ARRAY_SIZE, 1));
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D, SHARED_MAX_MIP_LEVELS,
                               SHARED_MAX_ARRAY_SIZE, 1));
      /* 二维数组另编一个 target，一样收 */
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D_ARRAY, 7, 4, 1));
      /* 即使 ERS=1 也不能共享（第三组）里形状管得到的：多重采样 */
      CHECK(!SharedAllocShapeOk(SHARED_TARGET_2D, 1, 1, 2));
      CHECK(!SharedAllocShapeOk(SHARED_TARGET_2D, 1, 1, 4));
      CHECK(!SharedAllocShapeOk(SHARED_TARGET_2D, 1, 1, 8));
      CHECK(!SharedAllocShapeOk(SHARED_TARGET_2D, 1, 1, 16));
      /* 别的维度不收：gallium target 全表扫一遍，只有 2D 与 2D 数组过
       * （0 buffer、1 1D、3 3D、4 cube、5 rect、6 1D 数组、8 cube 数组） */
      for (unsigned t = 0; t <= 8; t++) {
         const bool ok = t == SHARED_TARGET_2D || t == SHARED_TARGET_2D_ARRAY;
         CHECK(SharedAllocShapeOk(t, 1, 1, 1) == ok);
      }
      /* 越界与 0：私有数据是跨进程来的，打开方拿同一判定当不可信输入的上限 */
      CHECK(!SharedAllocShapeOk(SHARED_TARGET_2D, 0, 1, 1));
      CHECK(!SharedAllocShapeOk(SHARED_TARGET_2D, 16, 1, 1));
      CHECK(!SharedAllocShapeOk(SHARED_TARGET_2D, 1, 0, 1));
      CHECK(!SharedAllocShapeOk(SHARED_TARGET_2D, 1, 2049, 1));
      /* 开发板原样：dwm 两分钟建 / 毁约 5.1 万次的共享面 1920x1080 B8G8R8A8、
       * MiscFlags=0x2、BindFlags=0xa8、1 mip、1 层、单采样
，此后必须仍走共享路线
       * （验收要点 1：单 mip、单层的共享路径逐位不变） */
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D, 1, 1, 1));
   }
}

void
test_shared_reject_core(void)
{
   /* 28. 共享请求的不可共享组合判定（SharedRejectFor /
    *     SharedRejectText，文件头第十六节）。按单测要求逐位逐值输入：
    *     D3D10_DDI_RESOURCE_MISC_FLAG 与 D3D10_DDI_RESOURCE_BIND_FLAG 的每一位、
    *     D3D10_DDI_RESOURCE_USAGE 的每个取值（含枚举外取值）、YUV 十格式逐个、
    *     非 YUV 扩展格式 35 个逐个，另按原样传入开发板 dwm 的共享面与探针 -sharex
    *     的五个 reject 项。 */
   {
      const unsigned any2d = 3u;   /* D3D10DDIRESOURCE_TEXTURE2D [SDK: um/d3d10umddi.h] */
      const unsigned bgra8 = 87u;  /* DXGI_FORMAT_B8G8R8A8_UNORM [SDK: shared/dxgiformat.h] */

      /* 底稿 = 开发板 dwm 的共享面原样：MiscFlags 0x2、BindFlags 0xa8、DEFAULT、
       * 单采样、2D、B8G8R8A8（1920x1080）
——不拒，行为不变 */
      const SharedRejectInput dwm = { 0x2u, 0xa8u, 0u, 1u, any2d, bgra8 };
      CHECK(SharedRejectFor(dwm) == SHARED_REJECT_NONE);

      /* 开发板其余三类建资源的原样输入（来源，
       * 开发板实测）：
       * dwm 的交换链缓冲 0x0/0xa8（没带共享位）、应用 flip 模型缓冲
       * 0x20002/0xa8、BitBlt 模型缓冲 0x8/0xa0——都不拒 */
      const SharedRejectInput dwm_buf = { 0x0u, 0xa8u, 0u, 1u, any2d, bgra8 };
      CHECK(SharedRejectFor(dwm_buf) == SHARED_REJECT_NONE);
      const SharedRejectInput flip_buf = { 0x20002u, 0xa8u, 0u, 1u, any2d, bgra8 };
      CHECK(SharedRejectFor(flip_buf) == SHARED_REJECT_NONE);
      const SharedRejectInput blt_buf = { 0x8u, 0xa0u, 0u, 1u, any2d, bgra8 };
      CHECK(SharedRejectFor(blt_buf) == SHARED_REJECT_NONE);

      /* 不带共享标志的资源：组合再坏也回 NONE（
       * 行为不变）。最坏组合：CLAMP|RESTRICTED_CONTENT、DS|DECODER、STAGING、
       * 4x 采样、cube 维度、NV12 */
      {
         const SharedRejectInput worst = { 0x480u, 0x240u, 3u, 4u, 5u, 103u };
         CHECK(SharedRejectFor(worst) == SHARED_REJECT_NONE);
      }

      /* MISC 每一位 + SHARED，逐位输入（位值 [SDK: um/d3d10umddi.h 的 D3D10_DDI_RESOURCE_MISC_FLAG]）。
       * 拒绝集：TEXTURECUBE(0x4) / RESOURCE_CLAMP(0x80) / RESTRICTED_CONTENT(0x800)
       * / RESTRICT_SHARED_RESOURCE_DRIVER(0x1000) / HW_PROTECTED(0x10000) /
       * CONTAINS_HW_PROTECTED(0x40000)。其余位不拦：AUTO_GEN_MIP_MAP(0x1) 是
       * GenerateMips 组合（sharex_genmips）、SHARED_KEYEDMUTEX(0x100) 保留位当
       * 共享请求、DISCARD_ON_PRESENT / REMOTE / CROSS_ADAPTER / TILED / TILE_POOL
       * / NO_SHADER_ACCESS / PHYSICALLY_CONTIGUOUS 不在这两组清单（TILED /
       * TILE_POOL 等由 CreateResource11 的杂项位检查按旧口径拒）、三个缓冲位与
       * DISPLAYABLE(0x20000) 由形状判定与 dwm 缓冲在用。每一位另传入"去掉 SHARED"
       * 的变体：一律 NONE。 */
      {
         const struct { unsigned bit; SharedRejectReason want; } misc_bits[] = {
            { 0x1u, SHARED_REJECT_NONE },
            { 0x2u, SHARED_REJECT_NONE },
            { 0x4u, SHARED_REJECT_TEXTURECUBE },
            { 0x8u, SHARED_REJECT_NONE },
            { 0x10u, SHARED_REJECT_NONE },
            { 0x20u, SHARED_REJECT_NONE },
            { 0x40u, SHARED_REJECT_NONE },
            { 0x80u, SHARED_REJECT_RESOURCE_CLAMP },
            { 0x100u, SHARED_REJECT_NONE },
            /* 0x200 是保留给 D3D11_RESOURCE_MISC_GDI_COMPATIBLE 的位（位定义 [SDK:
             * um/d3d10umddi.h]），保证可共享组合的杂项位清单含它（第 4
             * 条），不拒 */
            { 0x200u, SHARED_REJECT_NONE },
            { 0x400u, SHARED_REJECT_NONE },
            { 0x800u, SHARED_REJECT_PROTECTED_CONTENT },
            { 0x1000u, SHARED_REJECT_PROTECTED_CONTENT },
            { 0x2000u, SHARED_REJECT_NONE },
            { 0x4000u, SHARED_REJECT_NONE },
            { 0x8000u, SHARED_REJECT_NONE },
            { 0x10000u, SHARED_REJECT_PROTECTED_CONTENT },
            { 0x20000u, SHARED_REJECT_NONE },
            { 0x40000u, SHARED_REJECT_PROTECTED_CONTENT },
            { 0x80000u, SHARED_REJECT_NONE },
            { 0x1000000u, SHARED_REJECT_NONE },
         };
         for (unsigned i = 0; i < sizeof(misc_bits) / sizeof(misc_bits[0]); i++) {
            SharedRejectInput in = dwm;
            in.misc_flags = 0x2u | misc_bits[i].bit;
            CHECK(SharedRejectFor(in) == misc_bits[i].want);
            SharedRejectInput nos = dwm;
            nos.misc_flags = misc_bits[i].bit == 0x2u ? 0u : misc_bits[i].bit;
            CHECK(SharedRejectFor(nos) == SHARED_REJECT_NONE);
         }
      }

       /* BIND 每一位 + SHARED，逐位输入（位值 [SDK: um/d3d10umddi.h 的 D3D10_DDI_RESOURCE_BIND_FLAG]）。
        * 拒绝集：DEPTH_STENCIL(0x40)。其余不拦——ERS=1 允许任意绑定组合（含只有
        * RT、没有绑定），UAV(0x100) 是 sharex_uav，DECODER(0x200) 可共享
        * （VideoResource.cpp 建解码纹理与解码缓冲）。每一位同样
        * 另传入"去掉 SHARED"的变体：一律 NONE。 */
       {
          const struct { unsigned bit; SharedRejectReason want; } bind_bits[] = {
             { 0x1u, SHARED_REJECT_NONE },
             { 0x2u, SHARED_REJECT_NONE },
             { 0x4u, SHARED_REJECT_NONE },
             { 0x8u, SHARED_REJECT_NONE },
             { 0x10u, SHARED_REJECT_NONE },
             { 0x20u, SHARED_REJECT_NONE },
             { 0x40u, SHARED_REJECT_DEPTH_STENCIL },
             { 0x80u, SHARED_REJECT_NONE },
             { 0x100u, SHARED_REJECT_NONE },
             { 0x200u, SHARED_REJECT_NONE },
            { 0x400u, SHARED_REJECT_NONE },
            { 0x800u, SHARED_REJECT_NONE },
         };
         for (unsigned i = 0; i < sizeof(bind_bits) / sizeof(bind_bits[0]); i++) {
            SharedRejectInput in = dwm;
            in.bind_flags = bind_bits[i].bit;
            CHECK(SharedRejectFor(in) == bind_bits[i].want);
            SharedRejectInput nos = in;
            nos.misc_flags = 0u;
            CHECK(SharedRejectFor(nos) == SHARED_REJECT_NONE);
         }
      }

      /* USAGE 每个取值（[SDK: um/d3d10umddi.h 的 D3D10_DDI_RESOURCE_USAGE]：DEFAULT / IMMUTABLE /
       * DYNAMIC / STAGING）+ 一个枚举外取值。可映射的三个拒（第三组），
       * 枚举外取值不是 DEFAULT，同拒（保守：运行时不该送）。 */
      {
         const struct { unsigned usage; SharedRejectReason want; } usages[] = {
            { 0u, SHARED_REJECT_NONE },
            { 1u, SHARED_REJECT_USAGE_MAPPABLE },
            { 2u, SHARED_REJECT_USAGE_MAPPABLE },
            { 3u, SHARED_REJECT_USAGE_MAPPABLE },
            { 4u, SHARED_REJECT_USAGE_MAPPABLE },
         };
         for (unsigned i = 0; i < sizeof(usages) / sizeof(usages[0]); i++) {
            SharedRejectInput in = dwm;
            in.usage = usages[i].usage;
            CHECK(SharedRejectFor(in) == usages[i].want);
         }
      }
   }
}

void
test_shared_reject_formats_and_errors(void)
{
   {
      const unsigned any2d = 3u;   /* D3D10DDIRESOURCE_TEXTURE2D [SDK: um/d3d10umddi.h] */
      const unsigned bgra8 = 87u;  /* DXGI_FORMAT_B8G8R8A8_UNORM [SDK: shared/dxgiformat.h] */
      const unsigned rtsrv = 0x28u; /* D3D10_DDI_BIND_RENDER_TARGET | _SHADER_RESOURCE */
      const SharedRejectInput dwm = { 0x2u, 0xa8u, 0u, 1u, any2d, bgra8 };
       /* YUV 十格式逐个 + SHARED。四种视频格式
        * （AYUV 100、NV12 103、P010 104、YUY2 107）有 VideoResource.cpp 的建资源
        * 与打开路径，可共享，回 NONE；其余六种（Y410 101、Y416 102、P016 105、
        * Y210 108、Y216 109、NV11 110）仍回 YUV_FORMAT。同格式不带共享标志一律
        * NONE（走未映射格式检查的旧路径，行为不变）。值
        * [SDK: shared/dxgiformat.h 的 DXGI_FORMAT]。 */
       {
          const unsigned video_fmt[] = { 100u, 103u, 104u, 107u };
          for (unsigned i = 0; i < sizeof(video_fmt) / sizeof(video_fmt[0]); i++) {
             SharedRejectInput in = dwm;
             in.format = video_fmt[i];
             CHECK(SharedRejectFor(in) == SHARED_REJECT_NONE);
             SharedRejectInput nos = in;
             nos.misc_flags = 0u;
             CHECK(SharedRejectFor(nos) == SHARED_REJECT_NONE);
          }
          const unsigned yuv_rej[] = { 101u, 102u, 105u, 108u, 109u, 110u };
          for (unsigned i = 0; i < sizeof(yuv_rej) / sizeof(yuv_rej[0]); i++) {
             SharedRejectInput in = dwm;
             in.format = yuv_rej[i];
             CHECK(SharedRejectFor(in) == SHARED_REJECT_YUV_FORMAT);
             SharedRejectInput nos = in;
             nos.misc_flags = 0u;
             CHECK(SharedRejectFor(nos) == SHARED_REJECT_NONE);
          }
       }

       /* BIND_DECODER + SHARED + NV12（解码纹理的组合）：两者都
        * 放行——绑定位与视频格式都不拒。 */
       {
          const SharedRejectInput dec = { 0x2u, 0x200u, 0u, 1u, any2d, 103u };
          CHECK(SharedRejectFor(dec) == SHARED_REJECT_NONE);
       }

      /* 非 YUV 扩展格式 35 个逐个 + SHARED（探针 sharex_fmt_* 的 35 项，值
       * [SDK: shared/dxgiformat.h 的 DXGI_FORMAT]）——都不拒，都能走共享分配并被打开 */
      {
         const unsigned ext[] = {
            1u, 2u, 3u, 4u,                   /* R32G32B32A32_TYPELESS/FLOAT/UINT/SINT */
            9u, 10u, 11u, 12u, 13u, 14u,      /* R16G16B16A16_TYPELESS/FLOAT/UNORM/UINT/SNORM/SINT */
            25u,                              /* R10G10B10A2_UINT */
            27u, 28u, 29u, 30u, 31u, 32u,     /* R8G8B8A8_TYPELESS/UNORM/UNORM_SRGB/UINT/SNORM/SINT */
            90u, 92u,                         /* B8G8R8A8_TYPELESS / B8G8R8X8_TYPELESS */
            39u, 41u, 42u, 43u,               /* R32_TYPELESS/FLOAT/UINT/SINT */
            53u, 54u, 56u, 57u, 58u, 59u,     /* R16_TYPELESS/FLOAT/UNORM/UINT/SNORM/SINT */
            60u, 61u, 62u, 63u, 64u,          /* R8_TYPELESS/UNORM/UINT/SNORM/SINT */
            65u,                              /* A8_UNORM */
         };
         for (unsigned i = 0; i < sizeof(ext) / sizeof(ext[0]); i++) {
            SharedRejectInput in = dwm;
            in.bind_flags = 0u;   /* sharex_fmt_* 无绑定 */
            in.format = ext[i];
            CHECK(SharedRejectFor(in) == SHARED_REJECT_NONE);
         }
         CHECK(sizeof(ext) / sizeof(ext[0]) == 35u);
      }

      /* 保证可共享的组合（第一组）逐格式：RT|SRV、DEFAULT、MISC_SHARED，
       * 八个格式 [SDK: shared/dxgiformat.h 的 DXGI_FORMAT]——NONE */
      {
         const unsigned guaranteed[] = { 28u, 29u, 87u, 91u, 88u, 93u, 24u, 10u };
         for (unsigned i = 0; i < sizeof(guaranteed) / sizeof(guaranteed[0]); i++) {
            const SharedRejectInput in = { 0x2u, rtsrv, 0u, 1u, any2d, guaranteed[i] };
            CHECK(SharedRejectFor(in) == SHARED_REJECT_NONE);
         }
      }

      /* 探针 -sharex 的五个 reject 项按 DDI 层取值原样输入（d3d11probe.c 的
       * sharex_reject_* 表：misc 都带 MISC_SHARED；开发板判据见 rk3588gpu-win/docs/d3d-umd/resources/shared-resources/testing.md 的
       * -sharex 判据表——建资源一步失败） */
      {
         const SharedRejectInput ds = { 0x2u, 0x40u, 0u, 1u, any2d, 40u };
         CHECK(SharedRejectFor(ds) == SHARED_REJECT_DEPTH_STENCIL);
         const SharedRejectInput msaa = { 0x2u, rtsrv, 0u, 4u, any2d, 28u };
         CHECK(SharedRejectFor(msaa) == SHARED_REJECT_MULTISAMPLE);
         const SharedRejectInput clamp = { 0x82u, rtsrv, 0u, 1u, any2d, 28u };
         CHECK(SharedRejectFor(clamp) == SHARED_REJECT_RESOURCE_CLAMP);
         const SharedRejectInput usage = { 0x2u, 0x0u, 3u, 1u, any2d, 28u };
         CHECK(SharedRejectFor(usage) == SHARED_REJECT_USAGE_MAPPABLE);
         const SharedRejectInput cube_misc = { 0x6u, rtsrv, 0u, 1u, any2d, 28u };
         CHECK(SharedRejectFor(cube_misc) == SHARED_REJECT_TEXTURECUBE);
         const SharedRejectInput cube_dim = { 0x2u, rtsrv, 0u, 1u, 5u, 28u };
         CHECK(SharedRejectFor(cube_dim) == SHARED_REJECT_TEXTURECUBE);
      }

      /* 拒绝时经 pfnSetErrorCb 交出的错误码（SharedRejectDdiError）：
       * E_OUTOFMEMORY（0x8007000E），不是 E_INVALIDARG（0x80070057）也不是
       * DXGI_DDI_ERR_UNSUPPORTED（0x887B0002）：两者在开发板上都让运行时移除设备
       * （开发板实测共享深度纹理回 0x887a0005）。
       * 开发板原样输入：vkinterop -ext d3d11 的 fmt_d16_unorm，驱动日志
       * "CreateResource11: shared resource rejected: MiscFlags=0x2
       * BindFlags=0x40 Usage=0 SampleDesc.Count=1 Format=DXGI_FORMAT_D16_UNORM
       * (55)"（开发板实测）。另按多重采样与 DYNAMIC 用法各一例，其余各类与
       * 不拒的情形一并核对 */
      {
         const SharedRejectInput board_d16 = { 0x2u, 0x40u, 0u, 1u, any2d, 55u };
         CHECK(SharedRejectFor(board_d16) == SHARED_REJECT_DEPTH_STENCIL);
         CHECK(SharedRejectDdiError(SharedRejectFor(board_d16)) == 0x8007000Eu);
         CHECK(SharedRejectDdiError(SharedRejectFor(board_d16)) != 0x80070057u);
         CHECK(SharedRejectDdiError(SharedRejectFor(board_d16)) != 0x887B0002u);
         CHECK(DDI_ERR_UNSUPPORTED == 0x887B0002u);
         CHECK(DDI_E_OUTOFMEMORY == 0x8007000Eu);

         /* 多重采样：SampleDesc.Count = 4，其余同开发板的 RT/SRV 共享面 */
         const SharedRejectInput msaa4 = { 0x2u, rtsrv, 0u, 4u, any2d, 28u };
         CHECK(SharedRejectFor(msaa4) == SHARED_REJECT_MULTISAMPLE);
         CHECK(SharedRejectDdiError(SharedRejectFor(msaa4)) == 0x8007000Eu);

         /* DYNAMIC 用法（D3D10_DDI_USAGE_DYNAMIC = 2 [SDK: um/d3d10umddi.h]） */
         const SharedRejectInput dynamic = { 0x2u, 0x8u, 2u, 1u, any2d, 28u };
         CHECK(SharedRejectFor(dynamic) == SHARED_REJECT_USAGE_MAPPABLE);
         CHECK(SharedRejectDdiError(SharedRejectFor(dynamic)) == 0x8007000Eu);

         /* 每一类拒绝回同一个码，两个入口因此一致；不拒回 0 */
         for (int r = SHARED_REJECT_DEPTH_STENCIL;
              r <= SHARED_REJECT_PROTECTED_CONTENT; r++)
            CHECK(SharedRejectDdiError((SharedRejectReason)r) == 0x8007000Eu);
         CHECK(SharedRejectDdiError(SHARED_REJECT_NONE) == 0u);
         /* 同一组字段不带共享标志：不拒、不回错 */
         const SharedRejectInput d16_noshare = { 0x0u, 0x40u, 0u, 1u, any2d, 55u };
         CHECK(SharedRejectDdiError(SharedRejectFor(d16_noshare)) == 0u);
      }

      /* sharex_uav / sharex_genmips / sharex_nobind 的 DDI 取值（d3d11probe.c 的
       * sharex 表）：UAV|SRV、SHARED|AUTO_GEN_MIP_MAP、无绑定——都不拒 */
      {
         const SharedRejectInput uav = { 0x2u, 0x108u, 0u, 1u, any2d, 28u };
         CHECK(SharedRejectFor(uav) == SHARED_REJECT_NONE);
         const SharedRejectInput genmips = { 0x3u, rtsrv, 0u, 1u, any2d, 28u };
         CHECK(SharedRejectFor(genmips) == SHARED_REJECT_NONE);
         const SharedRejectInput nobind = { 0x2u, 0x0u, 0u, 1u, any2d, 28u };
         CHECK(SharedRejectFor(nobind) == SHARED_REJECT_NONE);
      }

       /* 一个请求命中几条时写排前面的规则（判定次序 = 枚举次序，日志一行只写
        * 一个原因）：DS 排最前，其后 CLAMP、用法、cube、YUV、受保护。 */
       {
          const SharedRejectInput all = { 0x482u, 0x240u, 3u, 4u, 5u, 110u };
          CHECK(SharedRejectFor(all) == SHARED_REJECT_DEPTH_STENCIL);
          const SharedRejectInput yuv_cube = { 0x6u, rtsrv, 0u, 1u, any2d, 110u };
          CHECK(SharedRejectFor(yuv_cube) == SHARED_REJECT_TEXTURECUBE);
          const SharedRejectInput yuv_only = { 0x2u, rtsrv, 0u, 1u, any2d, 110u };
          CHECK(SharedRejectFor(yuv_only) == SHARED_REJECT_YUV_FORMAT);
          /* 四种视频格式不再排在 cube 之后被 YUV 拦：带 cube 的 NV12 仍先回
           * cube，不带 cube 的 NV12 回 NONE。 */
          const SharedRejectInput nv12_cube = { 0x6u, rtsrv, 0u, 1u, any2d, 103u };
          CHECK(SharedRejectFor(nv12_cube) == SHARED_REJECT_TEXTURECUBE);
          const SharedRejectInput nv12_only = { 0x2u, rtsrv, 0u, 1u, any2d, 103u };
          CHECK(SharedRejectFor(nv12_only) == SHARED_REJECT_NONE);
       }

      /* 文本辅助：每个原因都给非空文本，NONE 之外不写 "none"；缓冲不够时安全
       * 截断（snprintf） */
      {
         for (int r = SHARED_REJECT_NONE; r <= SHARED_REJECT_PROTECTED_CONTENT; r++) {
            char buf[160];
            SharedRejectText(buf, sizeof buf, (SharedRejectReason)r);
            CHECK(buf[0] != 0);
            CHECK(r == SHARED_REJECT_NONE || strncmp(buf, "none", 4) != 0);
         }
         char small[8];
         SharedRejectText(small, sizeof small, SHARED_REJECT_DEPTH_STENCIL);
         CHECK(small[sizeof small - 1] == 0);
      }
   }
}

void
test_shared_open_shape(void)
{
   /* 31. 共享纹理的打开方目标还原（SharedOpenShapeOf，文件头
    *     第十九节）。四组合 = 探针 -sharex 扩展项表（d3d11probe.c 的 sx_item
    *     ext[]）的四个形状：1 层 1 mip（sharex_base / sharex_uav）、1 层 7 mip
    *     （sharex_mips）、4 层 1 mip（sharex_array）、4 层 7 mip
    *     （sharex_mips_array）。
    *     开发板输入：纹理 64x64、格式 R8G8B8A8_UNORM（探针 RT_SIZE = 64、默认
    *     格式 r8g8b8a8_unorm），四项都带 MISC_SHARED、绑 RT|SRV；开发板
    *     sharex_array（4 层 1 mip）与 sharex_mips_array（4 层 7 mip）在子进程里
    *     触发 Resource.cpp 的 ResourceCopy 目标断言，sharex_mips（1 层 7 mip）通过——两边
    *     的目标都是 PIPE_TEXTURE_2D，一致
。 */
   {
      const struct {
         unsigned layers;
         unsigned mips;
         unsigned want_target;
      } cases[] = {
         { 1u, 1u, SHARED_TARGET_2D },
         { 1u, 7u, SHARED_TARGET_2D },
         { 4u, 1u, SHARED_TARGET_2D_ARRAY },
         { 4u, 7u, SHARED_TARGET_2D_ARRAY },
      };
      for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
         const SharedOpenShape s = SharedOpenShapeOf(cases[i].layers, cases[i].mips);
         CHECK(s.target == cases[i].want_target);
         CHECK(s.array_size == cases[i].layers);
         CHECK(s.last_level == cases[i].mips - 1);
         /* 口径对照：创建方（Resource.cpp 的 translate_texture_target 的二维分支：
          * 层数 > 1 → PIPE_TEXTURE_2D_ARRAY）按同一个层数给同一个目标。两边
          * 类型一致，ResourceCopy 的
          * assert(dst_resource->target == src_resource->target) 才不会再触发 */
         const unsigned creator_target =
            (cases[i].layers > 1) ? SHARED_TARGET_2D_ARRAY : SHARED_TARGET_2D;
         CHECK(s.target == creator_target);
      }

      /* 单 mip、单层：三个值与改前逐位相同（目标写死 PIPE_TEXTURE_2D、层数与
       * mip 级数照私有数据还原）——单 mip、单层的共享路径不变 */
      {
         const SharedOpenShape s = SharedOpenShapeOf(1u, 1u);
         CHECK(s.target == SHARED_TARGET_2D);
         CHECK(s.array_size == 1u);
         CHECK(s.last_level == 0u);
      }

      /* 越界与 0：私有数据是跨进程来的，kmod 的打开档已核层数 1..2048、mip
       * 1..15，到不了这里；纯函数给作为最后的处理值（层数 0 按单层、mip 0 按 0 级） */
      {
         const SharedOpenShape s = SharedOpenShapeOf(0u, 0u);
         CHECK(s.target == SHARED_TARGET_2D);
         CHECK(s.array_size == 0u);
         CHECK(s.last_level == 0u);
      }

      /* 上限边界：层数 2048（SHARED_MAX_ARRAY_SIZE）、mip 15
       * （SHARED_MAX_MIP_LEVELS）——目标照层数走，级数照数还原 */
      {
         const SharedOpenShape s =
            SharedOpenShapeOf(SHARED_MAX_ARRAY_SIZE, SHARED_MAX_MIP_LEVELS);
         CHECK(s.target == SHARED_TARGET_2D_ARRAY);
         CHECK(s.array_size == SHARED_MAX_ARRAY_SIZE);
         CHECK(s.last_level == SHARED_MAX_MIP_LEVELS - 1);
      }
   }
}

void
test_mappable_default(void)
{
   /* 34. 带 CPU 访问标志的默认缓冲的建立判定（D11-OPT 工作流，文件头第二十五
    *     节）：MapFlags 的每个取值、Usage 的每个取值、维度、绑定位、MiscFlags
    *     与采样数逐值传入 MappableDefaultVerdictFor；真实输入取三份建资源参数：电脑上
    *     `-swdll 13` 运行 opt_map_buf 时运行时送的两份（SRV + CPU 写、UAV + CPU 读），
    *     以及开发板上 Edge 的 D3D11 后端送的一份（UAV + CPU 读写、带
    *     BUFFER_ALLOW_RAW_VIEWS）。 */
   {
      /* 真实输入（电脑实测，`-swdll 13` 的 opt_map_buf，驱动日志的
       * CreateResource11 行）：输入缓冲 Usage=0（DEFAULT）、BindFlags=0x8
       * （SHADER_RESOURCE）、MapFlags=0x1（CPU 写）、MiscFlags=0、维度 1
       * （BUFFER）、单采样；输出缓冲 BindFlags=0x100（UNORDERED_ACCESS）、
       * MapFlags=0x2（CPU 读）。两份都收下。 */
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, 1u, 1u, 0x1u) ==
            MAPPABLE_DEFAULT_OK);
      CHECK(MappableDefaultVerdictFor(0u, 0x100u, 0u, 1u, 1u, 0x2u) ==
            MAPPABLE_DEFAULT_OK);
      /* 真实输入（开发板实测，Edge 的 D3D11 后端建的缓冲）：Usage=0、
       * BindFlags=0x100（UNORDERED_ACCESS）、MiscFlags=0x20
       * （BUFFER_ALLOW_RAW_VIEWS）、MapFlags=0x3（CPU 读写）、维度 1
       * （BUFFER）、单采样。运行库把它交给驱动，驱动收下。 */
      CHECK(MappableDefaultVerdictFor(0u, 0x100u, 0x20u, 1u, 1u, 0x3u) ==
            MAPPABLE_DEFAULT_OK);
      /* 两个绑定位同时用、两个 CPU 访问位同时用也收下。 */
      CHECK(MappableDefaultVerdictFor(0u, 0x108u, 0u, 1u, 1u, 0x3u) ==
            MAPPABLE_DEFAULT_OK);
      /* 不带绑定位（只当拷贝源/目标）也收下：规则只限制"能用哪些位"。 */
      CHECK(MappableDefaultVerdictFor(0u, 0u, 0u, 1u, 1u, 0x3u) ==
            MAPPABLE_DEFAULT_OK);

      /* MapFlags 每个取值：0 表示不是这一类资源（走原路径），1/2/3 是 CPU 访问，
       * 表外位（4、0x80000000、全 1）里没有 CPU 访问位时同样不算。 */
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, 1u, 1u, 0u) ==
            MAPPABLE_DEFAULT_NONE);
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, 1u, 1u, 0x4u) ==
            MAPPABLE_DEFAULT_NONE);
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, 1u, 1u, 0x80000000u) ==
            MAPPABLE_DEFAULT_NONE);
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, 1u, 1u, 0xFFFFFFFFu) ==
            MAPPABLE_DEFAULT_OK);   /* 低两位在场 */

      /* Usage 每个取值：只有 DEFAULT（0）是这一类资源，IMMUTABLE / DYNAMIC /
       * STAGING 与表外值都走原路径（DYNAMIC、STAGING 本来就可映射）。 */
      for (unsigned usage = 0; usage <= 4; ++usage) {
         const MappableDefaultVerdict want =
            usage == 0u ? MAPPABLE_DEFAULT_OK : MAPPABLE_DEFAULT_NONE;
         CHECK(MappableDefaultVerdictFor(usage, 0x8u, 0u, 1u, 1u, 0x1u) == want);
      }
      CHECK(MappableDefaultVerdictFor(0xFFFFFFFFu, 0x8u, 0u, 1u, 1u, 0x1u) ==
            MAPPABLE_DEFAULT_NONE);

      /* 维度 0～6 与表外值：只有 BUFFER（1）收下，其余是拒绝（默认纹理的映射
       * 是 MapOnDefaultTextures，本驱动不报）。 */
      for (unsigned dim = 0; dim <= 6; ++dim) {
         const MappableDefaultVerdict want =
            dim == 1u ? MAPPABLE_DEFAULT_OK : MAPPABLE_DEFAULT_REJECT_DIMENSION;
         CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, dim, 1u, 0x1u) == want);
      }
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, 7u, 1u, 0x1u) ==
            MAPPABLE_DEFAULT_REJECT_DIMENSION);

      /* 绑定位逐位：SHADER_RESOURCE（0x8）与 UNORDERED_ACCESS（0x100）收下，
       * 其余每一位单独出现都拒。 */
      {
         static const unsigned other_binds[] = {
            0x1u, 0x2u, 0x4u, 0x10u, 0x20u, 0x40u, 0x80u, 0x200u,
            0x400u, 0x800u, 0x1000u, 0x8000u, 0x20000u, 0x40000u,
         };
         for (size_t i = 0; i < sizeof other_binds / sizeof other_binds[0]; ++i)
            CHECK(MappableDefaultVerdictFor(0u, other_binds[i], 0u, 1u, 1u, 0x1u) ==
                  MAPPABLE_DEFAULT_REJECT_BIND);
         /* 允许的两位与别的位混用同样拒。 */
         CHECK(MappableDefaultVerdictFor(0u, 0x8u | 0x40u, 0u, 1u, 1u, 0x1u) ==
               MAPPABLE_DEFAULT_REJECT_BIND);
         CHECK(MappableDefaultVerdictFor(0u, 0xFFFFFFFFu, 0u, 1u, 1u, 0x1u) ==
               MAPPABLE_DEFAULT_REJECT_BIND);
      }

      /* MiscFlags：功能规格放行 BUFFER_ALLOW_RAW_VIEWS（0x20）与
       * BUFFER_STRUCTURED（0x40），这两位单独出现都收下；其余位单独出现都拒。 */
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0x20u, 1u, 1u, 0x1u) ==
            MAPPABLE_DEFAULT_OK);
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0x40u, 1u, 1u, 0x1u) ==
            MAPPABLE_DEFAULT_OK);
      {
         static const unsigned misc_bits[] = {
            0x1u, 0x2u, 0x4u, 0x8u, 0x10u, 0x80u,
            0x100u, 0x200u, 0x400u, 0x800u, 0x1000u, 0x2000u,
            0x4000u, 0x8000u, 0x10000u, 0x20000u, 0x40000u, 0x80000u,
         };
         for (size_t i = 0; i < sizeof misc_bits / sizeof misc_bits[0]; ++i)
            CHECK(MappableDefaultVerdictFor(0u, 0x8u, misc_bits[i], 1u, 1u, 0x1u) ==
                  MAPPABLE_DEFAULT_REJECT_MISC);
         CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0xFFFFFFFFu, 1u, 1u, 0x1u) ==
               MAPPABLE_DEFAULT_REJECT_MISC);
      }

      /* 采样数：单采样（0 与 1）收下，2、4、8 与表外值拒。 */
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, 1u, 0u, 0x1u) ==
            MAPPABLE_DEFAULT_OK);
      for (unsigned n = 2; n <= 8; n *= 2)
         CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, 1u, n, 0x1u) ==
               MAPPABLE_DEFAULT_REJECT_SAMPLES);
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, 1u, 0xFFFFFFFFu, 0x1u) ==
            MAPPABLE_DEFAULT_REJECT_SAMPLES);

      /* 判定次序：一个请求命中几条时写排在前面的那条（维度、MISC、绑定、
       * 采样）。 */
      CHECK(MappableDefaultVerdictFor(0u, 0x40u, 0x1u, 2u, 4u, 0x1u) ==
            MAPPABLE_DEFAULT_REJECT_DIMENSION);
      CHECK(MappableDefaultVerdictFor(0u, 0x40u, 0x1u, 1u, 4u, 0x1u) ==
            MAPPABLE_DEFAULT_REJECT_MISC);
      CHECK(MappableDefaultVerdictFor(0u, 0x40u, 0u, 1u, 4u, 0x1u) ==
            MAPPABLE_DEFAULT_REJECT_BIND);

      /* 拒绝文本逐条非空、且互不相同（日志按它写原因）。 */
      {
         static const MappableDefaultVerdict all[] = {
            MAPPABLE_DEFAULT_NONE, MAPPABLE_DEFAULT_OK,
            MAPPABLE_DEFAULT_REJECT_DIMENSION, MAPPABLE_DEFAULT_REJECT_BIND,
            MAPPABLE_DEFAULT_REJECT_MISC, MAPPABLE_DEFAULT_REJECT_SAMPLES,
         };
         char txt[sizeof all / sizeof all[0]][160];
         for (size_t i = 0; i < sizeof all / sizeof all[0]; ++i) {
            MappableDefaultVerdictText(txt[i], sizeof txt[i], all[i]);
            CHECK(txt[i][0] != '\0');
            for (size_t j = 0; j < i; ++j)
               CHECK(strcmp(txt[i], txt[j]) != 0);
         }
      }

      /* 类型常量与 DDI 值（Adapter.cpp 另有 static_assert）。 */
      CHECK(CAPS_TYPE_MEMORY_ARCHITECTURE == 145u);
      CHECK(DDI_MAP_CPU_ACCESS_WRITE == 0x1u && DDI_MAP_CPU_ACCESS_READ == 0x2u &&
            DDI_MAP_CPU_ACCESS_MASK == 0x3u);
      CHECK(DDI_BIND_SHADER_RESOURCE == 0x8u && DDI_BIND_UNORDERED_ACCESS == 0x100u);
      CHECK(DDI_DIMENSION_BUFFER == 1u);
   }
}

void
test_texture_layout(void)
{
   /* 35. 默认纹理的布局判定与布局出参（D11-OPT 工作流，文件头第二十六节）：
    *     TextureLayout 的每个枚举值逐个输入；带 CPU 访问标志的默认纹理的绑定位、
    *     MISC 位与采样数；真实输入取开发板上 dwm 的 CreateResource（MiscFlags=0、
    *     BindFlags=0xa8）；线性布局的逐子资源出参与层步长；类型 156 的 DataSize
    *     比结构小时只写放得下的字数。 */
   {
      /* 真实输入（开发板实测，rk3588gpu-win/docs/d3d11/optional/uma-map-default/ 的
       * testing.md）：dwm 的 CreateResource 送 MiscFlags=0x0、BindFlags=0xa8
       * （SHADER_RESOURCE | RENDER_TARGET | PRESENT）、Usage=0、单采样、维度 3
       * （TEXTURE2D）。10.x 与 11.x 的接口没有 TextureLayout 字段，判定为
       * NONE，行为与改前相同；2.0 起的接口上运行时按应用的请求填 UNDEFINED。 */
      CHECK(TextureLayoutVerdictFor(DDI_TL_NOT_PRESENT, 0u, 0xa8u, 0x0u, 3u, 1u, 0u) ==
            TEXTURE_LAYOUT_NONE);
      CHECK(TextureLayoutVerdictFor(DDI_TL_UNDEFINED, 0u, 0xa8u, 0x0u, 3u, 1u, 0u) ==
            TEXTURE_LAYOUT_NONE);

      /* TextureLayout 的每个枚举值（含"未定"的 UNDEFINED）：ROW_MAJOR 建线性
       * 布局；UNDEFINED 不带 CPU 访问标志时照原路径；标准交错与设备相关布局
       * 拒绝；0～0x110 之间的表外值同样拒绝。 */
      CHECK(TextureLayoutVerdictFor(DDI_TL_UNDEFINED, 0u, 0u, 0u, 3u, 1u, 0u) ==
            TEXTURE_LAYOUT_NONE);
      CHECK(TextureLayoutVerdictFor(DDI_TL_ROW_MAJOR, 0u, 0u, 0u, 3u, 1u, 0u) ==
            TEXTURE_LAYOUT_LINEAR);
      CHECK(TextureLayoutVerdictFor(DDI_TL_STANDARD_SWIZZLE_64K_TILE, 0u, 0u, 0u, 3u, 1u, 0u) ==
            TEXTURE_LAYOUT_REJECT_SWIZZLE);
      CHECK(TextureLayoutVerdictFor(DDI_TL_DEVICE_DEPENDENT_0, 0u, 0u, 0u, 3u, 1u, 0u) ==
            TEXTURE_LAYOUT_REJECT_SWIZZLE);
      for (unsigned layout = 0; layout <= 0x110u; ++layout) {
         const TextureLayoutVerdict want =
            layout == DDI_TL_UNDEFINED ? TEXTURE_LAYOUT_NONE
            : layout == DDI_TL_ROW_MAJOR ? TEXTURE_LAYOUT_LINEAR
            : TEXTURE_LAYOUT_REJECT_SWIZZLE;
         CHECK(TextureLayoutVerdictFor(layout, 0u, 0u, 0u, 3u, 1u, 0u) == want);
      }
      CHECK(TextureLayoutVerdictFor(0xFFFFFFFFu, 0u, 0u, 0u, 3u, 1u, 0u) ==
            TEXTURE_LAYOUT_NONE);   /* 结构里没有这个字段 */
      CHECK(TextureLayoutVerdictFor(0xFFFFFFFEu, 0u, 0u, 0u, 3u, 1u, 0u) ==
            TEXTURE_LAYOUT_REJECT_SWIZZLE);

      /* 缓冲没有布局：判定为 NONE，走默认缓冲的规则（MappableDefaultVerdictFor）。 */
      CHECK(TextureLayoutVerdictFor(DDI_TL_ROW_MAJOR, 0u, 0x8u, 0u, 1u, 1u, 0x1u) ==
            TEXTURE_LAYOUT_NONE);

      /* 带 CPU 访问标志的默认纹理：电脑实测只有 BindFlags=0 能建
       * （CreateTexture2D1 上带任一绑定标志回 0x80070057，运行时自己拒绝）。 */
      CHECK(TextureLayoutVerdictFor(DDI_TL_ROW_MAJOR, 0u, 0u, 0u, 3u, 1u, 0x3u) ==
            TEXTURE_LAYOUT_LINEAR);
      CHECK(TextureLayoutVerdictFor(DDI_TL_UNDEFINED, 0u, 0u, 0u, 3u, 1u, 0x1u) ==
            TEXTURE_LAYOUT_STAGING);
      for (unsigned bit = 0; bit < 32; ++bit) {
         const unsigned bind = 1u << bit;
         CHECK(TextureLayoutVerdictFor(DDI_TL_ROW_MAJOR, 0u, bind, 0u, 3u, 1u, 0x1u) ==
               TEXTURE_LAYOUT_REJECT_CPU_BIND);
      }
      for (unsigned bit = 0; bit < 32; ++bit) {
         const unsigned misc = 1u << bit;
         CHECK(TextureLayoutVerdictFor(DDI_TL_ROW_MAJOR, 0u, 0u, misc, 3u, 1u, 0x1u) ==
               TEXTURE_LAYOUT_REJECT_CPU_MISC);
      }
      CHECK(TextureLayoutVerdictFor(DDI_TL_ROW_MAJOR, 0u, 0u, 0u, 3u, 2u, 0x1u) ==
            TEXTURE_LAYOUT_REJECT_CPU_SAMPLES);
      /* 判定次序：MISC、绑定、采样。 */
      CHECK(TextureLayoutVerdictFor(DDI_TL_ROW_MAJOR, 0u, 0x8u, 0x1u, 3u, 4u, 0x1u) ==
            TEXTURE_LAYOUT_REJECT_CPU_MISC);
      CHECK(TextureLayoutVerdictFor(DDI_TL_ROW_MAJOR, 0u, 0x8u, 0u, 3u, 4u, 0x1u) ==
            TEXTURE_LAYOUT_REJECT_CPU_BIND);
      /* 不带 CPU 访问标志时不查绑定、MISC 与采样数。 */
      CHECK(TextureLayoutVerdictFor(DDI_TL_ROW_MAJOR, 0u, 0x8u, 0x1u, 3u, 4u, 0u) ==
            TEXTURE_LAYOUT_LINEAR);

      /* 拒绝文本逐条非空、且互不相同（日志按它写原因）。 */
      {
         static const TextureLayoutVerdict all[] = {
            TEXTURE_LAYOUT_NONE, TEXTURE_LAYOUT_LINEAR, TEXTURE_LAYOUT_STAGING,
            TEXTURE_LAYOUT_REJECT_SWIZZLE, TEXTURE_LAYOUT_REJECT_CPU_MISC,
            TEXTURE_LAYOUT_REJECT_CPU_BIND, TEXTURE_LAYOUT_REJECT_CPU_SAMPLES,
         };
         char txt[sizeof all / sizeof all[0]][160];
         for (size_t i = 0; i < sizeof all / sizeof all[0]; ++i) {
            TextureLayoutVerdictText(txt[i], sizeof txt[i], all[i]);
            CHECK(txt[i][0] != '\0');
            for (size_t j = 0; j < i; ++j)
               CHECK(strcmp(txt[i], txt[j]) != 0);
         }
      }

      /* 线性布局的逐子资源出参：行距 64、高 16 的一级是 1024 字节；层步长由
       * panfrost 给（resource_get_param 的 PIPE_RESOURCE_PARAM_LAYER_STRIDE），
       * 这里按给定值算第 1 层的起点。 */
      {
         const SubresourceLayout l0 = LinearSubresourceLayout(0, 0, 64, 16, 0);
         CHECK(l0.base_offset == 0 && l0.row_pitch == 64 && l0.depth_pitch == 1024);
         const SubresourceLayout l1 = LinearSubresourceLayout(1, 0, 64, 16, 4096);
         CHECK(l1.base_offset == 4096 && l1.row_pitch == 64 &&
               l1.depth_pitch == 1024);
         /* 层步长不是本层大小时（panfrost 的层对齐）照给定值落位 */
         CHECK(LinearSubresourceLayout(2, 64, 32, 8, 65536).base_offset ==
               64u + 2u * 65536u);

         /* 压缩格式的深度步长按块高算：BC1/BC3 的块是 4×4 像素，BC1 256×256 的
          * 行距 512、256 像素折成 64 行块；BC3 512×256 的行距 2048、同样 64 行块。 */
         CHECK(LinearSubresourceLayout(0, 0, 512, 64, 0).depth_pitch == 32768);
         CHECK(LinearSubresourceLayout(0, 0, 2048, 64, 0).depth_pitch == 131072);
         /* 3D 纹理的一个 Z 切片：行距 256、高 64 */
         CHECK(LinearSubresourceLayout(0, 0, 256, 64, 0).depth_pitch == 16384);
      }

      /* 类型 156（D3DWDDM2_2DDI_TEXTURE_LAYOUT_CAPS，四个 32 位字）的 DataSize
       * 比结构小时只写放得下的字数，且全 0（没有设备相关布局、不支持标准
       * 交错）。DataSize 为 0 与 3 时一个字都不写。 */
      {
         static const unsigned sizes[] = { 0u, 3u, 4u, 8u, 12u, 16u, 20u };
         for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
            unsigned words[WDDM20_CAPS_MAX_WORDS] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
            unsigned n = 0;
            unsigned want = sizes[i] / (unsigned)sizeof(unsigned);
            if (want > WDDM20_CAPS_MAX_WORDS)
               want = WDDM20_CAPS_MAX_WORDS;
            CHECK(Wddm20CapsAnswer(CAPS_TYPE_TEXTURE_LAYOUT_2_2, sizes[i], true, true, words, &n));
            CHECK(n == want);
            for (unsigned w = 0; w < n; ++w)
               CHECK(words[w] == 0u);
         }
      }

      /* 常量与 DDI 值（Resource.cpp 另有 static_assert）。 */
      CHECK(DDI_TL_UNDEFINED == 0u && DDI_TL_ROW_MAJOR == 1u &&
            DDI_TL_STANDARD_SWIZZLE_64K_TILE == 3u &&
            DDI_TL_DEVICE_DEPENDENT_0 == 0x100u &&
            DDI_TL_NOT_PRESENT == 0xFFFFFFFFu);
   }
}

void
test_wddm20_dropped_fields(void)
{
   /* WDDM 2.0 丢弃的字段逐个核验：非零平面、保守光栅化，以及落不到 3D 上下文上的刷新与
    * 查询均拒绝。ContextType 的 ALL（0）与 3D（1）收下：开发板实测 dwm 的 Flush 收到
    * ContextType=0；应用经 CreateQuery 建的流水线统计与按流输出查询在 2.6 档下按 0 被拒，
    * 回 E_OUTOFMEMORY。COMPUTE、COPY、VIDEO 与位组合要另外的引擎上下文。 */
   {
      CHECK(Wddm20PlaneSliceSupported(0u));
      CHECK(!Wddm20PlaneSliceSupported(1u));
      CHECK(!Wddm20PlaneSliceSupported(0xFFFFFFFFu));

      CHECK(Wddm20ConservativeRasterizationSupported(0u));
      CHECK(!Wddm20ConservativeRasterizationSupported(1u));
      CHECK(!Wddm20ConservativeRasterizationSupported(2u));
      CHECK(!Wddm20ConservativeRasterizationSupported(0xFFFFFFFFu));

      CHECK(WDDM20_CONTEXTTYPE_ALL == 0u && WDDM20_CONTEXTTYPE_3D == 1u &&
            WDDM20_CONTEXTTYPE_COMPUTE == 2u && WDDM20_CONTEXTTYPE_COPY == 4u &&
            WDDM20_CONTEXTTYPE_VIDEO == 8u);
      /* 每个枚举值与 0x00～0x1F 的全部组合（含未定义位 0x10）：清掉 3D、COMPUTE、COPY
       * 三位后为 0 即收；带 VIDEO 或未定义位拒绝 */
      for (unsigned v = 0u; v < 0x20u; ++v) {
         const bool want = (v & ~7u) == 0u;
         CHECK(Wddm20ContextTypeServed(v) == want);
         if (!want)
            CHECK(Wddm20ContextTypeRejectReason(v) != NULL);
      }
      CHECK(Wddm20ContextTypeServed(0u));   /* 开发板实测：FlushWddm2_0 的 ContextType=0 */
      CHECK(Wddm20ContextTypeServed(1u));
      CHECK(Wddm20ContextTypeServed(2u));
      CHECK(Wddm20ContextTypeServed(4u));
      CHECK(Wddm20ContextTypeServed(7u));
      CHECK(!Wddm20ContextTypeServed(8u));
      CHECK(!Wddm20ContextTypeServed(9u));
      CHECK(!Wddm20ContextTypeServed(0x10u));
      CHECK(!Wddm20ContextTypeServed(0xFFFFFFFFu));
      CHECK(strncmp(Wddm20ContextTypeRejectReason(8u), "the VIDEO", 9) == 0);

      /* 同步令牌：设备正常、有回调、有运行时上下文才交给运行时（Wait 的 GPU 等待由此排进）；
       * 三个条件逐一缺失时各有原因，设备丢失优先 */
      CHECK(SyncTokenPlan(false, true, true) == SYNC_TOKEN_TO_RUNTIME);
      CHECK(SyncTokenPlan(true, true, true) == SYNC_TOKEN_DEVICE_LOST);
      CHECK(SyncTokenPlan(true, false, false) == SYNC_TOKEN_DEVICE_LOST);
      CHECK(SyncTokenPlan(false, false, true) == SYNC_TOKEN_NO_CALLBACK);
      CHECK(SyncTokenPlan(false, false, false) == SYNC_TOKEN_NO_CALLBACK);
      CHECK(SyncTokenPlan(false, true, false) == SYNC_TOKEN_NO_CONTEXT);
      CHECK(strcmp(SyncTokenSkipReason(SYNC_TOKEN_TO_RUNTIME), "none") == 0);
      CHECK(strncmp(SyncTokenSkipReason(SYNC_TOKEN_DEVICE_LOST), "the device is lost", 18) == 0);
      CHECK(strstr(SyncTokenSkipReason(SYNC_TOKEN_NO_CALLBACK), "pfnAcquireResourceCb") != NULL);
      CHECK(strstr(SyncTokenSkipReason(SYNC_TOKEN_NO_CONTEXT), "runtime context") != NULL);
      CHECK(strncmp(Wddm20ContextTypeRejectReason(0x10u), "undefined", 9) == 0);
   }
}

void
test_dsa_variant(void)
{
   /* 47. 深度模板状态的变体（UmdPolicy.h 的 DsaVariantFor）。只读 DSV 还没上过板，
    *     按 SDK 头的 D3D11_DDI_CREATE_DSV_FLAG 逐值传入 0～3，另传入两位以外的
    *     0x4、0xFFFFFFFF [SDK: um/d3d10umddi.h]。 */
   {
      CHECK(DSV_READ_ONLY_DEPTH == 0x1u);
      CHECK(DSV_READ_ONLY_STENCIL == 0x2u);
      for (unsigned ro = 0; ro <= 3u; ++ro) {
         /* 没绑 DSV：深度与模板都关，只读标志不适用 */
         CHECK(DsaVariantFor(false, false, ro) ==
               (unsigned)(DSA_STRIP_DEPTH | DSA_STRIP_STENCIL));
         CHECK(DsaVariantFor(false, true, ro) ==
               (unsigned)(DSA_STRIP_DEPTH | DSA_STRIP_STENCIL));
         /* 有模板分量的格式（D24S8 一类） */
         unsigned want = 0;
         if (ro & 1u) want |= DSA_DEPTH_READ_ONLY;
         if (ro & 2u) want |= DSA_STENCIL_READ_ONLY;
         CHECK(DsaVariantFor(true, true, ro) == want);
         /* 没有模板分量（D32_FLOAT 一类）：关模板，模板只读位无意义 */
         want = DSA_STRIP_STENCIL;
         if (ro & 1u) want |= DSA_DEPTH_READ_ONLY;
         CHECK(DsaVariantFor(true, false, ro) == want);
      }
      /* 普通 DSV（标志 0）与 10.x 的视图：原状态 */
      CHECK(DsaVariantFor(true, true, 0u) == 0u);
      /* 两位以外的位不影响结果 */
      CHECK(DsaVariantFor(true, true, 0x4u) == 0u);
      CHECK(DsaVariantFor(true, true, 0xffffffffu) ==
            (unsigned)(DSA_DEPTH_READ_ONLY | DSA_STENCIL_READ_ONLY));
      /* 编号都落在变体表内 */
      for (unsigned zs = 0; zs <= 1u; ++zs)
         for (unsigned st = 0; st <= 1u; ++st)
            for (unsigned ro = 0; ro <= 3u; ++ro)
               CHECK(DsaVariantFor(zs != 0, st != 0, ro) <
                     (unsigned)DSA_VARIANT_COUNT);
      static_assert(DsaVariantFor(true, true, DSV_READ_ONLY_DEPTH) ==
                       (unsigned)DSA_DEPTH_READ_ONLY,
                    "read-only depth keeps stencil writes");
   }
}

void
test_displayable_video_alloc(void)
{
   /* 48. 可显示的视频表面（UmdPolicy.h 第六节的 VideoFormatScanoutOk、
    *     VideoAllocPlanFor 与 DisplayableFormatOk）。真实输入：共享可显示纹理的
    *     杂项位 0x20002、主表面描述的 Flags 0x1（DXGI_DDI_PRIMARY_OPTIONAL）与
    *     源号的两种取值 0 与 0xFFFFFFFF 都取自开发板实测（来源与第 16 节相同，
    *     见 rk3588gpu-win/docs/external/dxgkrnl/displayable.md 的"主表面描述的取值"一行）。
    *     可显示的 NV12、YUY2 表面还没有在开发板上建过，SDK 头里"未定/未指定"
    *     的取值（MiscFlags 全 1、描述 Flags 全 1、源号 0xFFFFFFFF、格式
    *     UNKNOWN 0）各传入一遍。 */
   {
      const unsigned DISP = DDI_MISC_SHARED | DDI_MISC_DISPLAYABLE_SURFACE;
      const unsigned OPTIONAL = 0x1u;
      const unsigned scanout[] = { DXGI_FMT_NV12, DXGI_FMT_YUY2 };
      const unsigned no_scan[] = { DXGI_FMT_P010, DXGI_FMT_AYUV };

      /* 格式表：内核的"格式可扫描"只收 NV12 与 YUY2，P010、AYUV 与视频格式以外
       * 的值一律不能 */
      CHECK(DXGI_FMT_AYUV == 100u && DXGI_FMT_P010 == 104u);
      CHECK(DXGI_FMT_NV12 == 103u && DXGI_FMT_YUY2 == 107u);
      for (unsigned i = 0; i < 2; ++i) {
         CHECK(VideoFormatScanoutOk(scanout[i]));
         CHECK(!VideoFormatScanoutOk(no_scan[i]));
      }
      CHECK(!VideoFormatScanoutOk(0u));
      CHECK(!VideoFormatScanoutOk(0xffffffffu));
      CHECK(!VideoFormatScanoutOk(DXGI_FMT_B8G8R8A8_UNORM));

      for (unsigned pass = 0; pass < 2; ++pass) {
         const unsigned *fmts = pass == 0 ? scanout : no_scan;
         const bool can = pass == 0;
         for (unsigned f = 0; f < 2; ++f) {
            const unsigned fmt = fmts[f];
            SharedAllocInput in;
            SharedAllocPlan p;

            /* 共享、可显示杂项位、直接描述：可扫描的进 0x21，其余按普通共享
             * （私有标志 0）并把描述标成 NO_SCANOUT */
            in = { true, OPTIONAL, 0u, DISP, fmt, false };
            p = VideoAllocPlanFor(in);
            CHECK(p.cls == (can ? SHARED_ALLOC_DISPLAYABLE : SHARED_ALLOC_PLAIN));
            CHECK(p.priv_flags == (can ? 0x21u : 0u));
            CHECK(p.primary && p.vidpn_source_id == 0u && !p.source_id_replaced);
            CHECK(p.display_candidate);
            CHECK(p.no_scanout == !can);
            /* 0x21 与 F_SCANOUT 的分配 CPU 映射不了，普通共享的能映射 */
            CHECK(AllocPrivCpuInvisible(p.priv_flags) == can);

            /* 描述源号是运行库的无效回答 0xFFFFFFFF：改填 0 并记下改过 */
            in.primary_source_id = DDI_PRIMARY_SRC_ID_INVALID;
            p = VideoAllocPlanFor(in);
            CHECK(p.primary && p.vidpn_source_id == 0u && p.source_id_replaced);
            /* 有效的非 0 源号按原样写 */
            in.primary_source_id = 1u;
            p = VideoAllocPlanFor(in);
            CHECK(p.vidpn_source_id == 1u && !p.source_id_replaced);

            /* 不共享、带直接描述：按主表面建（F_SCANOUT），不看格式；不能扫描
             * 的格式回 NO_SCANOUT */
            in = { true, OPTIONAL, 0u, 0x20000u, fmt, false };
            p = VideoAllocPlanFor(in);
            CHECK(p.cls == SHARED_ALLOC_PRIMARY && p.priv_flags == 0x8u);
            CHECK(p.primary && p.no_scanout == !can);
            CHECK(AllocPrivCpuInvisible(p.priv_flags));

            /* 共享、可显示杂项位、没有描述（合成交换链的后备缓冲）：可扫描的
             * 进 0x21，其余普通共享；都没有源号可填，不置 Primary */
            in = { false, 0u, 0u, DISP, fmt, false };
            p = VideoAllocPlanFor(in);
            CHECK(p.cls == (can ? SHARED_ALLOC_DISPLAYABLE : SHARED_ALLOC_PLAIN));
            CHECK(!p.primary && p.vidpn_source_id == 0u);
            CHECK(p.display_candidate && !p.no_scanout);

            /* 只有直接描述、不带可显示杂项位（接口低于 2.0 时的共享缓冲）：
             * 显示候选由描述给出，可扫描的进 0x21 */
            in = { true, OPTIONAL, 0u, DDI_MISC_SHARED, fmt, false };
            p = VideoAllocPlanFor(in);
            CHECK(p.cls == (can ? SHARED_ALLOC_DISPLAYABLE : SHARED_ALLOC_PLAIN));
            CHECK(p.primary && p.display_candidate);

            /* 间接呈现：不置 Primary，共享 + 可显示位时仍按显示类建 */
            in = { true, DDI_PRIMARY_INDIRECT, 0u, DISP, fmt, false };
            p = VideoAllocPlanFor(in);
            CHECK(!p.primary);
            CHECK(p.cls == (can ? SHARED_ALLOC_DISPLAYABLE : SHARED_ALLOC_PLAIN));

            /* 共享、既不带可显示位也没有描述（普通共享句柄）：按普通共享建，
             * 不是显示候选，也没有源号可填 */
            in = { false, 0u, 0u, DDI_MISC_SHARED, fmt, false };
            p = VideoAllocPlanFor(in);
            CHECK(p.cls == SHARED_ALLOC_PLAIN && p.priv_flags == 0u);
            CHECK(!p.primary && !p.display_candidate && !p.no_scanout);

            /* 不共享、只带可显示杂项位、没有描述：按普通分配建，不置 Primary
             * （Primary 只由直接主表面描述给出）。显示候选要求 SHARED 与
             * DISPLAYABLE_SURFACE 两位同时带（IsDisplayableResource），只有可显示
             * 位的资源不是候选，也没有 NO_SCANOUT 可回写 */
            in = { false, 0u, 0u, DDI_MISC_DISPLAYABLE_SURFACE, fmt, false };
            p = VideoAllocPlanFor(in);
            CHECK(p.cls == SHARED_ALLOC_PLAIN && p.priv_flags == 0u);
            CHECK(!p.primary && !p.display_candidate && !p.no_scanout);

            /* 不共享、没有描述、没有可显示位：普通分配 */
            in = { false, 0u, 0u, 0u, fmt, false };
            p = VideoAllocPlanFor(in);
            CHECK(p.cls == SHARED_ALLOC_PLAIN && p.priv_flags == 0u);
            CHECK(!p.primary && !p.display_candidate && !p.no_scanout);
         }
      }

      /* SDK 头的未定取值：描述 Flags 全 1（含 INDIRECT）、MiscFlags 全 1、
       * 格式 UNKNOWN 0。INDIRECT 时按间接呈现处理，不置 Primary */
      {
         SharedAllocInput in = { true, 0xffffffffu, 0u, DISP, DXGI_FMT_NV12, false };
         CHECK(!VideoAllocPlanFor(in).primary);
      }
      {
         SharedAllocInput in = { false, 0u, 0u, 0xffffffffu, DXGI_FMT_YUY2, false };
         SharedAllocPlan p = VideoAllocPlanFor(in);
         CHECK(p.cls == SHARED_ALLOC_DISPLAYABLE && p.priv_flags == 0x21u);
         CHECK(!p.primary);
      }
      {
         SharedAllocInput in = { true, OPTIONAL, 0u, DISP, 0u, false };
         SharedAllocPlan p = VideoAllocPlanFor(in);
         CHECK(p.cls == SHARED_ALLOC_PLAIN && p.primary && p.no_scanout);
      }

      /* 格式能力里的可显示位：NV12、YUY2 报；P010、AYUV 与其余视频格式不报；
       * 四种 RGB 照旧；UNKNOWN 与 FORCE_UINT 不报 */
      CHECK(DisplayableFormatOk(DXGI_FMT_NV12));
      CHECK(DisplayableFormatOk(DXGI_FMT_YUY2));
      CHECK(!DisplayableFormatOk(DXGI_FMT_P010));
      CHECK(!DisplayableFormatOk(DXGI_FMT_AYUV));
      CHECK(!DisplayableFormatOk(101u));   /* Y410 */
      CHECK(!DisplayableFormatOk(102u));   /* Y416 */
      CHECK(!DisplayableFormatOk(105u));   /* P016 */
      CHECK(!DisplayableFormatOk(108u));   /* Y210 */
      CHECK(!DisplayableFormatOk(109u));   /* Y216 */
      CHECK(!DisplayableFormatOk(110u));   /* NV11 */
      CHECK(DisplayableFormatOk(DXGI_FMT_B8G8R8A8_UNORM));
      CHECK(DisplayableFormatOk(DXGI_FMT_R8G8B8A8_UNORM));
      CHECK(DisplayableFormatOk(DXGI_FMT_R16G16B16A16_FLOAT));
      CHECK(DisplayableFormatOk(DXGI_FMT_R10G10B10A2_UNORM));
      CHECK(!DisplayableFormatOk(DXGI_FMT_B8G8R8X8_UNORM));
      CHECK(!DisplayableFormatOk(DXGI_FMT_B8G8R8A8_UNORM_SRGB));
      CHECK(!DisplayableFormatOk(0u));
      CHECK(!DisplayableFormatOk(0xffffffffu));
   }
}
