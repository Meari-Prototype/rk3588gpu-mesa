/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Present_test.cpp --
 *    D3D9Present.h 纯逻辑的 PC 单测——Present 交运行时回调
 *    （pfnPresentCb）的出口判定与 D3DDDICB_PRESENT 分配字段。四组输入：
 *      1. D3DDDI_PRESENTFLAGS 的 5 个定义位全组合（2^5 = 32 组，位值取 SDK
 *         头注释列 [SDK: um/d3dumddi.h]），逐组核判定不变——Blt 与 Flip
 *         走同一条回调路（D3DDDICB_PRESENT 没有"呈现模型"字段，见 D3D9Present.h
 *         文件头的字段口径）。
 *      2. Reserved 区 27 位是未定取值，按原样输入（0xFFFFFFFF 全置位、
 *         0xFFFFFFE0 只有 Reserved、带定义位的组合），判定与字段不受影响。
 *      3. 判定优先级的 16 组布尔组合（回调 × 源分配 × MSAA × 运行时上下文）
 *         对照 DecidePath 的顺序：回调、源分配、MSAA、运行时上下文。
 *      4. D3D9 运行时实际会发的呈现形态各传入一遍（按 DDI 形状传入；开发板实收
 *         见 4b、4c）：窗口化 Present（探针 -clear 的形态：Blt、源 = 自建
 *         分配的后备缓冲、无目的分配）、全屏 Flip（源 = 主表面）、带目的
 *         分配的 Blt、屏建资源（无分配句柄）、打开的 MSAA 共享面（带分配
 *         但内容未解析）。
 *      4b. 开发板上实收的取值：窗口化 Present 的 Flags 原值 0x00000001、
 *         源采样数 1；同一帧修好之前源没有分配句柄（no-source-allocation）；
 *         渲染到纹理的纹理（-tex）当源时同样没有分配句柄
 *         （开发板实测）。
 *      4c. 开发板实收的成功帧：D3D9PresentCb ok，Flags 原值
 *         0x00000001、hSrcAllocation=0x400004c0、hDstAllocation=0x0、
 *         hr=0x00000000，同一后备缓冲连交三帧字段不变（开发板实测）。
 *      5. BuildCbArgs 的字段直通与 E_FAIL 的 SDK 值（0x80004005 [SDK:
 *         shared/winerror.h]）。
 *      6. 交帧上下文的拷贝程序登记（DecideKitGate）：开发板 -clear 与 WPF
 *         的帧（格式 0x16、256x256 与 504x201、标志 0x00000001、用户态日志的
 *         两个 hContext）、5 个定义位全组合与 Reserved 未定取值、D3DDDIFORMAT
 *         0～130 逐个、软件档、组重建换上下文、一个进程三次打开适配器（开发板
 *         只建一台设备；另按三台设备各一个上下文、一台失败、设备重建各走一遍）、
 *         原因名字与 skip 行的帧字段。
 *      7. Present1 的源数组（开发板实收的 1 个源，另加 2、3 个源、0 个
 *         源、空数组、源句柄为 0 与脏矩形；核对函数在 UmdPolicy.h，与
 *         D3D10/11 前端共用）、翻页间隔的定义域（0～4；5 只用于 PresentCb 的
 *         SyncIntervalOverride，6 起未定义）、Flush1 的标志（0、0x2、未定义位
 *         与全 1，按 SDK 逐值输入）。
 *      8. 全屏翻页——呈现模型（5 个定义位全组合：只带 Flip 一类的
 *         是翻页）、翻页间隔与立即翻页标志的照传（原值原样收下、只解码立即
 *         位；Present 与 Present1 都带 FlipInterval）、主表面的扫描格式
 *         （D3DDDIFORMAT 0～130 逐个，只有 21、22 能扫）。开发板从未进过全屏
 *         （探针 -fs 未运行），按 SDK 逐值输入；上板后把实收值补进。
 *      9. 换模式——处置逐值（格式 0～130，只有 21、22 判 submit）、
 *         当前主表面记录与私有格式失败码（0x8876087A，MAKE_D3DDDIHRESULT(2170)）。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host，同 D3D9Lock_test.cpp）。
 * 文档：D9-PRES-WIN
 */

#include "D3D9Present.h"

/* 扫描格式的两个头必须一致：D3D9Alloc.h 写 RKG_SURF_PRIV.Format 的 DXGI
 * 值，D3D9Present.h 的判定按同一对值核。 */
#include "D3D9Alloc.h"

/* Present1 的入参核对与每源日志的节奏，与 D3D10/11 前端共用。 */
#include "UmdPolicy.h"

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_d9present;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* ------------------------------------------------------------------ */
/* 交帧上下文的拷贝程序登记（DecideKitGate 一节）                   */
/* ------------------------------------------------------------------ */

/* 开发板实测的取值：
 *   -clear 的帧：后备缓冲 D3DFMT_X8R8G8B8 = 0x16、256x256、Present 标志
 *     0x00000001（源区 0,0-256,256、flags 0x1）；
 *   WPF 的帧：同格式、504x201、标志 0x1（源区 0,0-504,201），
 *     用户态 hContext 是 000002AF2AE96CC0 与 00000226EFB85420；
 *   WPF 进程三次 OpenAdapter（ACCEPT Interface=9 三行），只建了一台设备
 *     （panfrost screen ok 一行，D3D9PresentCb 只有一个 hRTDevice）。 */
static const unsigned BOARD_FMT = 0x16u;
static const unsigned BOARD_FLAGS = 0x00000001u;
static const uint64_t BOARD_CTX_WPF2 = 0x000002AF2AE96CC0ull;
static const uint64_t BOARD_CTX_9080 = 0x00000226EFB85420ull;

/* 一台设备在测试里的样子：D3D9Device 的 present_kit_state / present_kit_context */
struct SimDevice {
   unsigned state;
   uint64_t context;
};

/* 按 D3D9Resource.cpp 的 D3D9PresentKitPrepare 走一帧：先判，要建或再登记就按
 * build_ok / reg_ok 给结果，再判一次。回这一帧最终的判定。 */
static KitGate
sim_present(SimDevice *dev, bool *process_off, uint64_t ctx, unsigned flags,
            unsigned format, bool build_ok, bool reg_ok)
{
   KitQuery q;
   q.flags_value = flags;
   q.src_format = format;
   q.kit_compiled = true;
   q.state = dev->state;
   q.process_off = *process_off;
   q.registered_context = dev->context;
   q.present_context = ctx;

   const KitGate gate = DecideKitGate(q);
   if (gate != KIT_GATE_BUILD && gate != KIT_GATE_REREGISTER)
      return gate;

   const bool built = gate == KIT_GATE_BUILD ? build_ok : true;
   const bool registered = built && reg_ok;
   const KitState st = KitStateAfter(gate, built, registered);
   dev->state = st;
   dev->context = st == KIT_REGISTERED ? ctx : 0;
   if (KitFailureStopsProcess(st))
      *process_off = true;

   q.state = dev->state;
   q.process_off = *process_off;
   q.registered_context = dev->context;
   return DecideKitGate(q);
}

static void
test_kit_gate(void)
{
   /* 6a. -clear 与 WPF 的开发板帧：第一帧建并登记，之后正常交。修好之前这两种帧
    *     在没登记的上下文上交出去、被内核拒；现在没登记就不会交。 */
   {
      SimDevice dev = { KIT_NOT_BUILT, 0 };
      bool off = false;
      CHECK(sim_present(&dev, &off, BOARD_CTX_WPF2, BOARD_FLAGS, BOARD_FMT, true, true) ==
            KIT_GATE_USE);
      CHECK(dev.state == KIT_REGISTERED);
      CHECK(dev.context == BOARD_CTX_WPF2);
      /* WPF 日志里三次 D3D9PresentCb 都是同一个 hContext：后两帧直接用 */
      CHECK(sim_present(&dev, &off, BOARD_CTX_WPF2, BOARD_FLAGS, BOARD_FMT, false, false) ==
            KIT_GATE_USE);
      CHECK(sim_present(&dev, &off, BOARD_CTX_WPF2, BOARD_FLAGS, BOARD_FMT, false, false) ==
            KIT_GATE_USE);
      CHECK(!off);

      /* 还没建的设备遇到开发板那一帧：先建，不会直接交 */
      KitQuery q;
      q.flags_value = BOARD_FLAGS;
      q.src_format = BOARD_FMT;
      q.kit_compiled = true;
      q.state = KIT_NOT_BUILT;
      q.process_off = false;
      q.registered_context = 0;
      q.present_context = BOARD_CTX_9080;
      CHECK(DecideKitGate(q) == KIT_GATE_BUILD);
   }

   /* 6b. 只带 Flip 一类标志的帧不看登记（内核对它们回成功、不写 DMA）；带 Blt 或
    *     ColorFill 的才看。5 个定义位全组合。 */
   {
      static const unsigned bits[] = {
         PRESENT_BLT, PRESENT_COLORFILL, PRESENT_FLIP,
         PRESENT_ALLOW_TEARING, PRESENT_ALLOW_FLEXIBLE_REFRESH,
      };
      for (unsigned combo = 0; combo < 32u; ++combo) {
         unsigned flags = 0;
         for (unsigned i = 0; i < 5u; ++i)
            flags |= ((combo >> i) & 1u) ? bits[i] : 0u;
         KitQuery q;
         q.flags_value = flags;
         q.src_format = BOARD_FMT;
         q.kit_compiled = true;
         q.state = KIT_NOT_BUILT;
         q.process_off = false;
         q.registered_context = 0;
         q.present_context = BOARD_CTX_WPF2;
         KitGate expected;
         if (!(flags & (PRESENT_BLT | PRESENT_COLORFILL)))
            expected = KIT_GATE_NOT_NEEDED;
         else if (flags & PRESENT_COLORFILL)
            expected = KIT_GATE_SKIP_COLORFILL;
         else
            expected = KIT_GATE_BUILD;
         CHECK(DecideKitGate(q) == expected);
      }
      /* Reserved 区的未定取值按原样输入：全置位时带 ColorFill，按 ColorFill 不交 */
      KitQuery q;
      q.flags_value = 0xFFFFFFFFu;
      q.src_format = BOARD_FMT;
      q.kit_compiled = true;
      q.state = KIT_REGISTERED;
      q.process_off = false;
      q.registered_context = BOARD_CTX_WPF2;
      q.present_context = BOARD_CTX_WPF2;
      CHECK(DecideKitGate(q) == KIT_GATE_SKIP_COLORFILL);
      q.flags_value = PRESENT_RESERVED | PRESENT_BLT;
      CHECK(DecideKitGate(q) == KIT_GATE_USE);
      q.flags_value = PRESENT_RESERVED;
      CHECK(DecideKitGate(q) == KIT_GATE_NOT_NEEDED);
   }

   /* 6c. 源格式：D3DDDIFORMAT 0～130 逐个输入，只有 21、22、31 走 GPU 拷贝 */
   {
      for (unsigned fmt = 0; fmt <= 130u; ++fmt) {
         KitQuery q;
         q.flags_value = BOARD_FLAGS;
         q.src_format = fmt;
         q.kit_compiled = true;
         q.state = KIT_NOT_BUILT;
         q.process_off = false;
         q.registered_context = 0;
         q.present_context = BOARD_CTX_WPF2;
         const bool ok = fmt == 21u || fmt == 22u || fmt == 31u;
         CHECK(GpuCopyFormatOk(fmt) == ok);
         CHECK(DecideKitGate(q) == (ok ? KIT_GATE_BUILD : KIT_GATE_SKIP_FORMAT));
      }
      CHECK(KIT_FMT_X8R8G8B8 == BOARD_FMT);
      /* 未定取值：FOURCC 一类的大数、全置位 */
      CHECK(!GpuCopyFormatOk(0x31545844u));   /* 'DXT1' */
      CHECK(!GpuCopyFormatOk(0xFFFFFFFFu));
   }

   /* 6d. 软件档的 DLL 没有拷贝程序：带 Blt 的帧不交 */
   {
      KitQuery q;
      q.flags_value = BOARD_FLAGS;
      q.src_format = BOARD_FMT;
      q.kit_compiled = false;
      q.state = KIT_NOT_BUILT;
      q.process_off = false;
      q.registered_context = 0;
      q.present_context = BOARD_CTX_WPF2;
      CHECK(DecideKitGate(q) == KIT_GATE_SKIP_UNAVAILABLE);
   }

   /* 6e. 组重建换了上下文：旧登记随旧上下文释放，再登记给新上下文 */
   {
      SimDevice dev = { KIT_REGISTERED, BOARD_CTX_WPF2 };
      bool off = false;
      CHECK(sim_present(&dev, &off, BOARD_CTX_9080, BOARD_FLAGS, BOARD_FMT, false, true) ==
            KIT_GATE_USE);
      CHECK(dev.context == BOARD_CTX_9080);
      /* 再登记失败：这台设备不再交 Blt 帧，整进程停用 */
      CHECK(sim_present(&dev, &off, BOARD_CTX_WPF2, BOARD_FLAGS, BOARD_FMT, true, false) ==
            KIT_GATE_SKIP_REGISTER_FAILED);
      CHECK(dev.state == KIT_REGISTER_FAILED);
      CHECK(off);
      /* KitStateAfter 的四种组合 */
      CHECK(KitStateAfter(KIT_GATE_BUILD, false, false) == KIT_BUILD_FAILED);
      CHECK(KitStateAfter(KIT_GATE_BUILD, true, false) == KIT_REGISTER_FAILED);
      CHECK(KitStateAfter(KIT_GATE_BUILD, true, true) == KIT_REGISTERED);
      CHECK(KitStateAfter(KIT_GATE_REREGISTER, false, true) == KIT_REGISTERED);
      CHECK(!KitFailureStopsProcess(KIT_REGISTERED));
      CHECK(!KitFailureStopsProcess(KIT_NOT_BUILT));
      CHECK(KitFailureStopsProcess(KIT_BUILD_FAILED));
      CHECK(KitFailureStopsProcess(KIT_REGISTER_FAILED));
   }

   /* 6f. 一个进程三次打开适配器。
    *     开发板的样子：三次 OpenAdapter 只建一台设备，一个上下文，第一帧登记。 */
   {
      SimDevice dev = { KIT_NOT_BUILT, 0 };
      bool off = false;
      for (unsigned i = 0; i < 3u; ++i)
         CHECK(sim_present(&dev, &off, BOARD_CTX_WPF2, BOARD_FLAGS, BOARD_FMT, true, true) ==
               KIT_GATE_USE);
      CHECK(dev.state == KIT_REGISTERED && !off);
   }
   /*     三次打开各建一台设备、各有一个上下文：每台各自登记，别的设备的登记不算
    *     数；一台建失败只拦还没建的设备，已登记的正常交。 */
   {
      static const uint64_t ctx[3] = {
         BOARD_CTX_WPF2, BOARD_CTX_9080, 0x000002AF2AE90000ull,
      };
      SimDevice dev[3] = { { KIT_NOT_BUILT, 0 }, { KIT_NOT_BUILT, 0 },
                           { KIT_NOT_BUILT, 0 } };
      bool off = false;
      CHECK(sim_present(&dev[0], &off, ctx[0], BOARD_FLAGS, BOARD_FMT, true, true) ==
            KIT_GATE_USE);
      /* 设备 1 第一帧：设备 0 已登记，但登记在别的上下文上，设备 1 自己建 */
      KitQuery q;
      q.flags_value = BOARD_FLAGS;
      q.src_format = BOARD_FMT;
      q.kit_compiled = true;
      q.state = dev[1].state;
      q.process_off = off;
      q.registered_context = dev[1].context;
      q.present_context = ctx[1];
      CHECK(DecideKitGate(q) == KIT_GATE_BUILD);
      CHECK(sim_present(&dev[1], &off, ctx[1], BOARD_FLAGS, BOARD_FMT, true, true) ==
            KIT_GATE_USE);
      CHECK(dev[0].context != dev[1].context);
      /* 设备 2 建失败：本设备不交，整进程停用 */
      CHECK(sim_present(&dev[2], &off, ctx[2], BOARD_FLAGS, BOARD_FMT, false, false) ==
            KIT_GATE_SKIP_BUILD_FAILED);
      CHECK(off);
      CHECK(sim_present(&dev[2], &off, ctx[2], BOARD_FLAGS, BOARD_FMT, true, true) ==
            KIT_GATE_SKIP_BUILD_FAILED);
      /* 已登记的两台不受影响 */
      CHECK(sim_present(&dev[0], &off, ctx[0], BOARD_FLAGS, BOARD_FMT, false, false) ==
            KIT_GATE_USE);
      CHECK(sim_present(&dev[1], &off, ctx[1], BOARD_FLAGS, BOARD_FMT, false, false) ==
            KIT_GATE_USE);
      /* 设备重建（运行时拆掉设备 0 再建一台）：新设备还没建，整进程已停用，不交 */
      SimDevice rebuilt = { KIT_NOT_BUILT, 0 };
      CHECK(sim_present(&rebuilt, &off, 0x000002AF2AE91111ull, BOARD_FLAGS, BOARD_FMT, true,
                        true) == KIT_GATE_SKIP_PROCESS_OFF);
      CHECK(rebuilt.state == KIT_NOT_BUILT);
      /* Flip 帧不受整进程停用影响 */
      CHECK(sim_present(&rebuilt, &off, 0x000002AF2AE91111ull, PRESENT_FLIP, BOARD_FMT,
                        true, true) == KIT_GATE_NOT_NEEDED);
   }
   /*     没有失败时设备重建：新设备在新上下文上自己建、自己登记 */
   {
      SimDevice dev = { KIT_NOT_BUILT, 0 };
      bool off = false;
      CHECK(sim_present(&dev, &off, BOARD_CTX_WPF2, BOARD_FLAGS, BOARD_FMT, true, true) ==
            KIT_GATE_USE);
      SimDevice rebuilt = { KIT_NOT_BUILT, 0 };
      CHECK(sim_present(&rebuilt, &off, BOARD_CTX_9080, BOARD_FLAGS, BOARD_FMT, true, true) ==
            KIT_GATE_USE);
      CHECK(rebuilt.context == BOARD_CTX_9080);
   }

   /* 6g. 原因编号与名字：六个不交的原因各一个计数槽，名字互不相同 */
   {
      CHECK(KIT_GATE_SKIP_COUNT == 6u);
      CHECK(KIT_GATE_SKIP_FIRST == KIT_GATE_SKIP_COLORFILL);
      for (unsigned a = 0; a < (unsigned)KIT_GATE_COUNT; ++a) {
         const char *na = KitGateName((KitGate)a);
         CHECK(na && strcmp(na, "unknown") != 0);
         for (unsigned b = a + 1; b < (unsigned)KIT_GATE_COUNT; ++b)
            CHECK(strcmp(na, KitGateName((KitGate)b)) != 0);
      }
      CHECK(strcmp(KitGateName(KIT_GATE_COUNT), "unknown") == 0);
      CHECK(strcmp(KitStateName(KIT_REGISTERED), "registered") == 0);
      CHECK(strcmp(KitStateName(99u), "unknown") == 0);
   }

   /* 6h. skip 行的帧字段按开发板取值写出来的样子 */
   {
      char buf[160];
      FormatKitSkipFields(buf, sizeof(buf), KIT_GATE_SKIP_REGISTER_FAILED,
                          KIT_REGISTER_FAILED, BOARD_FMT, 256u, 256u, BOARD_FLAGS);
      CHECK(strcmp(buf, "reason=present-blt-register-failed kit_state=register-failed "
                        "format=22 256x256 flags=0x00000001") == 0);
      FormatKitSkipFields(buf, sizeof(buf), KIT_GATE_SKIP_PROCESS_OFF, KIT_NOT_BUILT,
                          BOARD_FMT, 504u, 201u, BOARD_FLAGS);
      CHECK(strcmp(buf, "reason=copy-program-off-in-process kit_state=not-built "
                        "format=22 504x201 flags=0x00000001") == 0);
      /* 缓冲不够长时截断但不越界 */
      char small[8];
      FormatKitSkipFields(small, sizeof(small), KIT_GATE_SKIP_FORMAT, KIT_NOT_BUILT,
                          23u, 504u, 201u, BOARD_FLAGS);
      CHECK(strlen(small) == 7u);
   }
}

/* ------------------------------------------------------------------ */
/* Present1 的源数组、翻页间隔与 Flush1 的标志 */
/* ------------------------------------------------------------------ */

/* 7a. Present1 的源数组：SDK 头写成"源数组 + 个数" [SDK: um/d3dumddi.h:
 *    2863-2883]，交帧回调一次只带一个 hSrcAllocation [SDK: um/d3dumddi.h:
 *    3512-3546]，前端只交第 0 个源，第 1 个源起只记日志（UmdPolicy.h 的
 *    SubmitPresent1Surfaces，单测在 UmdPolicy_test.cpp）。入参核对对每个源都做，
 *    与 D3D10/11 前端共用 UmdPolicy.h 的 CheckPresent1Args，这里按 D3D9 的数组形状
 *    （D3DDDIARG_PRESENTSURFACE：资源句柄加子资源号）输入。
 *    开发板实测：TrackMania 从窗口 Reset 到全屏的那一帧经 Present1 交出，
 *    flags=0x00000001、flip_interval=0、dst=0，一个源、没有脏矩形；日志没有记
 *    源句柄的值，这里取非零的代表值。开发板上没有收到过多源的调用，源数 2、
 *    3 按同一形态输入，另加源数 0、数组为空与脏矩形两种。
 *    D3D9 的源句柄为 0 表示当前渲染目标 0（与 Present 相同），不算无效：前端
 *    不给核对函数读句柄的回调（传 NULL），带空句柄的数组照样通过。 */
struct TestPresentSource {
   void *hResource;
   unsigned SubResourceIndex;
};

static void
test_present1_source(void)
{
   using namespace d3d10umd_policy;

   static int res_a, res_b, res_c;
   const TestPresentSource sources[3] = {
      { &res_a, 0u }, { &res_b, 0u }, { &res_c, 0u },
   };

   /* 开发板实测的一帧（1 个源、DirtyRects=0）与同形态的 2、3 个源：核对通过。
    * 核对通过后入口只交第 0 个源，其余的源只记日志。 */
   for (unsigned count = 1; count <= 3u; ++count) {
      const Present1ArgCheck c =
         CheckPresent1Args(sources, count, NULL, false, 0u);
      CHECK(c.verdict == PRESENT1_ARGS_OK);
      CHECK(c.surface == 0u);
   }

   /* 源数为 0：有数组也无效。 */
   CHECK(CheckPresent1Args(sources, 0u, NULL, false, 0u).verdict ==
         PRESENT1_ARGS_NO_SURFACES);

   /* 数组为空：个数再大也无效（SDK 的 UINT 域逐值，含 0 与全 1）。 */
   static const unsigned counts[] = {
      0u, 1u, 2u, 3u, 4u, 8u, 255u, 0xFFFFFFFFu,
   };
   for (unsigned i = 0; i < sizeof(counts) / sizeof(counts[0]); ++i) {
      CHECK(CheckPresent1Args(NULL, counts[i], NULL, false, 0u).verdict ==
            PRESENT1_ARGS_NO_SURFACE_ARRAY);
   }

   /* 源句柄为 0：D3D9 不核对句柄，1 个源与多源里夹一个都通过。 */
   {
      const TestPresentSource second_null[3] = {
         { &res_a, 0u }, { NULL, 0u }, { &res_c, 0u },
      };
      const TestPresentSource only_null[1] = { { NULL, 0u } };
      CHECK(CheckPresent1Args(only_null, 1u, NULL, false, 0u).verdict ==
            PRESENT1_ARGS_OK);
      CHECK(CheckPresent1Args(second_null, 3u, NULL, false, 0u).verdict ==
            PRESENT1_ARGS_OK);
   }

   /* 脏矩形：带数组时有效（只核对，不交出）；个数非零而数组为空无效。 */
   CHECK(CheckPresent1Args(sources, 1u, NULL, true, 1u).verdict ==
         PRESENT1_ARGS_OK);
   CHECK(CheckPresent1Args(sources, 2u, NULL, true, 4u).verdict ==
         PRESENT1_ARGS_OK);
   CHECK(CheckPresent1Args(sources, 1u, NULL, false, 3u).verdict ==
         PRESENT1_ARGS_DIRTY_RECTS_WITHOUT_ARRAY);
   CHECK(CheckPresent1Args(sources, 3u, NULL, false, 1u).verdict ==
         PRESENT1_ARGS_DIRTY_RECTS_WITHOUT_ARRAY);
   /* 源的问题先于脏矩形的问题报。 */
   CHECK(CheckPresent1Args(sources, 0u, NULL, false, 3u).verdict ==
         PRESENT1_ARGS_NO_SURFACES);

   /* 拒绝行里 reason= 的取值（D3D9Resource.cpp 的 present1 rejected 行）。 */
   CHECK(strcmp(Present1ArgVerdictName(PRESENT1_ARGS_NO_SURFACE_ARRAY),
                "no-surface-array") == 0);
   CHECK(strcmp(Present1ArgVerdictName(PRESENT1_ARGS_NO_SURFACES),
                "zero-surfaces") == 0);
   CHECK(strcmp(Present1ArgVerdictName(PRESENT1_ARGS_DIRTY_RECTS_WITHOUT_ARRAY),
                "dirty-rects-without-array") == 0);

   /* 每源日志的节奏：开发板实测的形态（每次 1 个源）只有前 3 次写；源数变成
    * 2 的那一次写。 */
   {
      Present1LogState s = {};
      for (unsigned n = 1; n <= 8u; ++n)
         CHECK(Present1LogDue(&s, 1u, false) == (n <= 3u));
      CHECK(Present1LogDue(&s, 2u, false) == true);
      CHECK(Present1LogDue(&s, 2u, false) == false);
      CHECK(s.calls == 10u);
   }
}

/* 7b. 翻页间隔：Present1 的 FlipInterval 只接受 0～4 [SDK:
 *    shared/d3dukmdt.h]。5 是 IMMEDIATE_ALLOW_TEARING，SDK 注释限定
 *    它只用于 PresentCb 的 SyncIntervalOverride 字段 [SDK:
 *    shared/d3dukmdt.h]，在 Present1 里算超范围；6 起未定义。前端
 *    只记超范围取值，不据此拒绝（这个字段由运行时送进内核的呈现结构，驱动的
 *    交帧回调没有它 [SDK: um/d3dumddi.h]）。 */
static void
test_flip_interval(void)
{
   CHECK(FLIP_INTERVAL_IMMEDIATE == 0u);
   CHECK(FLIP_INTERVAL_MAX_DEFINED == 4u);
   for (unsigned value = 0; value <= 4u; ++value)
      CHECK(FlipIntervalDefined(value) == true);
   CHECK(FlipIntervalDefined(5u) == false);
   CHECK(FlipIntervalDefined(6u) == false);
   CHECK(FlipIntervalDefined(7u) == false);
   CHECK(FlipIntervalDefined(0xFFFFFFFFu) == false);
}

/* 7c. Flush1 的标志：SDK 只定义 0（普通 flush）与 0x2（TRIM_MEMORY）
 *    [SDK: um/d3dumddi.h]。开发板从未收到 Flush1，按 UINT 域逐值
 *    输入，含未定义位与全 1：TRIM 与未知位各自检出、互不吞并，两者都照冲。 */
static void
test_flush1_flags(void)
{
   static const unsigned values[] = {
      0u, 2u, 1u, 3u, 4u, 0x10u, 0x80000000u, 0xFFFFFFFDu, 0xFFFFFFFFu,
   };
   for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
      const unsigned flags = values[i];
      const bool trim = Flush1TrimRequested(flags);
      const unsigned unknown = Flush1UnknownBits(flags);

      CHECK(trim == ((flags & 0x2u) != 0));
      CHECK(unknown == (flags & ~0x2u));
      /* 两个判定拼回原值：TRIM 位与未知位不重叠、不遗漏。 */
      CHECK((trim ? 0x2u : 0u) + unknown == flags);
   }
   CHECK(FLUSH1_TRIM_MEMORY == 0x2u);

   /* 位域语义：0x3 同时带 TRIM 与未定义位 0x1，两个原因都报。 */
   CHECK(Flush1TrimRequested(0x3u) == true);
   CHECK(Flush1UnknownBits(0x3u) == 0x1u);
   /* 只有 TRIM：未知位为空。 */
   CHECK(Flush1TrimRequested(0x2u) == true);
   CHECK(Flush1UnknownBits(0x2u) == 0u);
}

/* ------------------------------------------------------------------ */
/* 全屏翻页——呈现模型、标志照传与主表面扫描格式 */
/* ------------------------------------------------------------------ */

/* 8a. 呈现模型：5 个定义位全组合与 Reserved 未定取值。只带 Flip 一类（含
 *     AllowTearing / AllowFlexibleRefresh）的是翻页；带 Blt 或 ColorFill 的
 *     按 Blt 归类，与内核的归类同一口径（driver/dispout_calc.c）。 */
static void
test_present_model(void)
{
   static const unsigned bits[] = {
      PRESENT_BLT, PRESENT_COLORFILL, PRESENT_FLIP,
      PRESENT_ALLOW_TEARING, PRESENT_ALLOW_FLEXIBLE_REFRESH,
   };
   for (unsigned combo = 0; combo < 32u; ++combo) {
      unsigned flags = 0;
      for (unsigned i = 0; i < 5u; ++i)
         flags |= ((combo >> i) & 1u) ? bits[i] : 0u;

      PresentModel expected;
      if (flags & (PRESENT_BLT | PRESENT_COLORFILL))
         expected = PRESENT_MODEL_BLT;
      else if (flags & PRESENT_FLIP)
         expected = PRESENT_MODEL_FLIP;
      else
         expected = PRESENT_MODEL_NONE;
      CHECK(PresentModelFor(flags) == expected);
      CHECK(FlipFrame(flags) == (expected == PRESENT_MODEL_FLIP));
   }

   /* Reserved 区未定取值：归类只看定义位，0 组与全 1 组都按它判。 */
   CHECK(PresentModelFor(PRESENT_RESERVED) == PRESENT_MODEL_NONE);
   CHECK(PresentModelFor(PRESENT_RESERVED | PRESENT_FLIP) == PRESENT_MODEL_FLIP);
   CHECK(PresentModelFor(0xFFFFFFFFu) == PRESENT_MODEL_BLT);

   CHECK(strcmp(PresentModelName(PRESENT_MODEL_NONE), "none") == 0);
   CHECK(strcmp(PresentModelName(PRESENT_MODEL_BLT), "blt") == 0);
   CHECK(strcmp(PresentModelName(PRESENT_MODEL_FLIP), "flip") == 0);
   CHECK(strcmp(PresentModelName((PresentModel)99), "unknown") == 0);
}

/* 8b. 翻页间隔与立即翻页标志照传：原值原样收下，只解码立即位。Present 与
 *     Present1 的入参都带 FlipInterval（interval_valid=true：间隔 0 是
 *     IMMEDIATE，5 起超范围但仍然原样带回，不参与拒绝）。开发板从未进过全屏，
 *     按 SDK 的 UINT 域逐值输入，上板后回填。 */
static void
test_flip_pass_through(void)
{
   static const unsigned intervals[] = {
      0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 0xFFFFFFFFu,
   };
   static const unsigned bits[] = {
      PRESENT_BLT, PRESENT_COLORFILL, PRESENT_FLIP,
      PRESENT_ALLOW_TEARING, PRESENT_ALLOW_FLEXIBLE_REFRESH,
   };
   for (unsigned combo = 0; combo < 32u; ++combo) {
      unsigned flags = 0;
      for (unsigned i = 0; i < 5u; ++i)
         flags |= ((combo >> i) & 1u) ? bits[i] : 0u;
      for (unsigned i = 0; i < sizeof(intervals) / sizeof(intervals[0]); ++i) {
         const unsigned interval = intervals[i];

         /* 两个入口都带 FlipInterval，同一组取值逐项传入一遍。 */
         const FlipPassThrough present =
            BuildFlipPassThrough(flags, true, interval);
         CHECK(present.flags_value == flags);
         CHECK(present.flip_interval == interval);
         CHECK(present.interval_valid);
         CHECK(present.immediate ==
               (((flags & PRESENT_ALLOW_TEARING) != 0) || interval == 0u));

         const FlipPassThrough present1 =
            BuildFlipPassThrough(flags, true, interval);
         CHECK(present1.flags_value == flags);
         CHECK(present1.flip_interval == interval);
         CHECK(present1.interval_valid);
         CHECK(present1.immediate ==
               (((flags & PRESENT_ALLOW_TEARING) != 0) || interval == 0u));
      }
   }

   CHECK(FLIP_INTERVAL_IMMEDIATE == 0u);
   CHECK(!FlipImmediate(0u));
   CHECK(FlipImmediate(PRESENT_ALLOW_TEARING));
   CHECK(FlipImmediate(PRESENT_FLIP | PRESENT_ALLOW_TEARING));
   CHECK(!FlipImmediate(PRESENT_FLIP | PRESENT_ALLOW_FLEXIBLE_REFRESH));
}

/* 8c. 主表面的扫描格式：D3DDDIFORMAT 0～130 逐个输入，只有 21、22 能扫；
 *     DXGI 值必须与 D3D9Alloc.h 的写入口径一致（21 → 87、22 → 88），内核
 *     按它换回 D3DDDIFORMAT 与提交模式比对。 */
static void
test_primary_scanout_format(void)
{
   for (unsigned fmt = 0; fmt <= 130u; ++fmt) {
      const bool ok = fmt == 21u || fmt == 22u;
      CHECK(PrimaryScanoutFormatOk(fmt) == ok);
      if (ok)
         CHECK(PrimaryScanoutDxgi(fmt) != 0u);
      else
         CHECK(PrimaryScanoutDxgi(fmt) == 0u);
   }

   CHECK(SCANOUT_FMT_A8R8G8B8 == 21u);
   CHECK(SCANOUT_FMT_X8R8G8B8 == 22u);
   CHECK(SCANOUT_DXGI_B8G8R8A8_UNORM == 87u);
   CHECK(SCANOUT_DXGI_B8G8R8X8_UNORM == 88u);
   CHECK(PrimaryScanoutDxgi(SCANOUT_FMT_A8R8G8B8) ==
         SCANOUT_DXGI_B8G8R8A8_UNORM);
   CHECK(PrimaryScanoutDxgi(SCANOUT_FMT_X8R8G8B8) ==
         SCANOUT_DXGI_B8G8R8X8_UNORM);
   /* D3D9Alloc.h 的 format_to_dxgi 是写 RKG_SURF_PRIV.Format 的那一份。 */
   CHECK(d3d10umd_d9alloc::format_to_dxgi(SCANOUT_FMT_A8R8G8B8) ==
         SCANOUT_DXGI_B8G8R8A8_UNORM);
   CHECK(d3d10umd_d9alloc::format_to_dxgi(SCANOUT_FMT_X8R8G8B8) ==
         SCANOUT_DXGI_B8G8R8X8_UNORM);

   /* 未定取值：FOURCC 一类的大数与全 1 不认。 */
   CHECK(!PrimaryScanoutFormatOk(0x31545844u));
   CHECK(!PrimaryScanoutFormatOk(0xFFFFFFFFu));
   CHECK(PrimaryScanoutDxgi(0xFFFFFFFFu) == 0u);
}

/* 8d. 全屏帧的两条入口：按 D3D9/D3D9Ex 运行时会发的形状传入一遍。全屏的源是
 *     主表面（Flags.Primary 的自建分配，有 KMT 分配句柄），无目的分配（由
 *     内核定）；只带 Flip 一类标志，不看拷贝程序登记。 */
static void
test_fullscreen_flip_frames(void)
{
   /* D3D9 的 Present：Flags.Flip、FlipInterval 0（IMMEDIATE 取值）。 */
   {
      PresentQuery q;
      q.flags_value = PRESENT_FLIP;
      q.src_allocation = 0x0000d0d0u;
      q.dst_allocation = 0;
      q.msaa_source = false;
      q.has_present_cb = true;
      q.has_hcontext = true;
      CHECK(DecidePath(q) == PRESENT_RUNTIME_CB);
      CHECK(PresentModelFor(q.flags_value) == PRESENT_MODEL_FLIP);
      const PresentCbArgs args = BuildCbArgs(q);
      CHECK(args.h_src_allocation == 0x0000d0d0u);
      CHECK(args.h_dst_allocation == 0u);

      const FlipPassThrough flip = BuildFlipPassThrough(q.flags_value, true, 0u);
      CHECK(flip.flags_value == PRESENT_FLIP);
      CHECK(flip.flip_interval == 0u);
      CHECK(flip.interval_valid);
      CHECK(flip.immediate);
   }

   /* D3D9Ex 的 Present1：Flags.Flip、FlipInterval 1（同步到垂直同步）。 */
   {
      PresentQuery q;
      q.flags_value = PRESENT_FLIP;
      q.src_allocation = 0x0000d0d0u;
      q.dst_allocation = 0;
      q.msaa_source = false;
      q.has_present_cb = true;
      q.has_hcontext = true;
      CHECK(DecidePath(q) == PRESENT_RUNTIME_CB);
      CHECK(FlipIntervalDefined(1u));
      const FlipPassThrough flip = BuildFlipPassThrough(q.flags_value, true, 1u);
      CHECK(flip.flip_interval == 1u);
      CHECK(flip.interval_valid);
      CHECK(!flip.immediate);
   }

   /* 立即翻页的两条路：Flags 带 AllowTearing 位；FlipInterval 为 0（两个
    * 入口都带这个字段）。 */
   {
      const FlipPassThrough present =
         BuildFlipPassThrough(PRESENT_FLIP | PRESENT_ALLOW_TEARING, true, 1u);
      CHECK(present.immediate);
      const FlipPassThrough present1 =
         BuildFlipPassThrough(PRESENT_FLIP, true, FLIP_INTERVAL_IMMEDIATE);
      CHECK(present1.immediate);
   }

   /* 超范围的翻页间隔仍然照原值带回，归类与交帧判定都不变。 */
   {
      const FlipPassThrough out_of_range =
         BuildFlipPassThrough(PRESENT_FLIP, true, 5u);
      CHECK(out_of_range.flip_interval == 5u);
      CHECK(!FlipIntervalDefined(out_of_range.flip_interval));
      CHECK(PresentModelFor(out_of_range.flags_value) == PRESENT_MODEL_FLIP);
   }

   /* 拷程序建/登记失败、整进程停用都不拦 Flip 帧（内核对它们回成功、不写
    * DMA，不看登记）。 */
   {
      KitQuery q;
      q.flags_value = PRESENT_FLIP | PRESENT_ALLOW_TEARING;
      q.src_format = 22u;
      q.kit_compiled = false;
      q.state = KIT_REGISTER_FAILED;
      q.process_off = true;
      q.registered_context = 0;
      q.present_context = 0x000002AF2AE96CC0ull;
      CHECK(DecideKitGate(q) == KIT_GATE_NOT_NEEDED);
   }
}

/* ------------------------------------------------------------------ */
/* 换模式——处置、当前主表面记录与私有格式失败码 */
/* ------------------------------------------------------------------ */

/* 9a. 换模式处置逐值：D3DDDIFORMAT 0～130 逐个传入（沿第 8 组的全值），只有
 *     21、22 是 submit；其余是 submit-degraded（内核按格式不符降级翻页）。
 *     另外按四种资源形态传入：没带 Flags.Primary、没有分配、带共享标志。开发板
 *     从未进过全屏（探针 -fs 未运行），按 SDK 与 DDI 形状输入；上板后把实收
 *     的模式、格式与分配句柄补进。 */
static void
test_mode_switch(void)
{
   DisplayModeState no_previous;
   memset(&no_previous, 0, sizeof(no_previous));

   /* 第一帧主表面（1920×1080 A8R8G8B8）：没记录时算换模式。 */
   {
      DisplayModePrimary p;
      memset(&p, 0, sizeof(p));
      p.format = 21u;
      p.width = 1920u;
      p.height = 1080u;
      p.primary_flag = true;
      p.allocation = 0x0000d0d0u;

      bool changed = false;
      CHECK(DecideModeSwitch(p, no_previous, &changed) == MODE_SWITCH_SUBMIT);
      CHECK(changed);
   }

   /* 同一份主表面再交一次：不算换模式。 */
   {
      DisplayModeState previous;
      memset(&previous, 0, sizeof(previous));
      previous.valid = true;
      previous.allocation = 0x0000d0d0u;
      previous.format = 21u;
      previous.width = 1920u;
      previous.height = 1080u;

      DisplayModePrimary same;
      memset(&same, 0, sizeof(same));
      same.format = 21u;
      same.width = 1920u;
      same.height = 1080u;
      same.primary_flag = true;
      same.allocation = 0x0000d0d0u;

      bool changed = true;
      CHECK(DecideModeSwitch(same, previous, &changed) == MODE_SWITCH_SUBMIT);
      CHECK(!changed);

      /* 换到 1280×720：运行时按新模新建主表面，分配与新几何都变。 */
      DisplayModePrimary smaller = same;
      smaller.width = 1280u;
      smaller.height = 720u;
      smaller.allocation = 0x0000d0d1u;
      CHECK(DecideModeSwitch(smaller, previous, &changed) ==
            MODE_SWITCH_SUBMIT);
      CHECK(changed);

      /* 只换格式（21 → 22 的 X8R8G8B8）：也算换模式。 */
      DisplayModePrimary x8 = same;
      x8.format = 22u;
      x8.allocation = 0x0000d0d2u;
      CHECK(DecideModeSwitch(x8, previous, &changed) == MODE_SWITCH_SUBMIT);
      CHECK(changed);

      /* 只换分配（同一几何与格式，例如运行时重建了主表面）：算换模式。 */
      DisplayModePrimary other_alloc = same;
      other_alloc.allocation = 0x0000d0d3u;
      CHECK(DecideModeSwitch(other_alloc, previous, &changed) ==
            MODE_SWITCH_SUBMIT);
      CHECK(changed);
   }

   /* 格式全值：只有 21、22 能扫。 */
   for (unsigned fmt = 0; fmt <= 130u; ++fmt) {
      DisplayModePrimary p;
      memset(&p, 0, sizeof(p));
      p.format = fmt;
      p.width = 640u;
      p.height = 480u;
      p.primary_flag = true;
      p.allocation = 0x0000c0c0u;

      bool changed = false;
      const ModeSwitchDecision decision =
         DecideModeSwitch(p, no_previous, &changed);
      CHECK(decision == (DisplayModeFormatOk(fmt) ? MODE_SWITCH_SUBMIT :
                                                    MODE_SWITCH_SUBMIT_DEGRADED));
      CHECK(changed);
   }
   CHECK(DisplayModeFormatOk(0x31545844u) == false); /* FOURCC 'DXT1' */
   CHECK(DisplayModeFormatOk(0xFFFFFFFFu) == false);

   /* 资源形态：没带 Flags.Primary 照交但报原因；没有分配就拒绝；共享主
    * 表面照交（分配由共享路径建）。 */
   {
      DisplayModePrimary p;
      memset(&p, 0, sizeof(p));
      p.format = 21u;
      p.width = 1920u;
      p.height = 1080u;
      p.primary_flag = false;
      p.allocation = 0x0000d0d0u;
      bool changed = false;
      CHECK(DecideModeSwitch(p, no_previous, &changed) ==
            MODE_SWITCH_SUBMIT_NOT_PRIMARY);

      p.primary_flag = true;
      CHECK(DecideModeSwitch(p, no_previous, &changed) == MODE_SWITCH_SUBMIT);

      p.shared = true;
      CHECK(DecideModeSwitch(p, no_previous, &changed) == MODE_SWITCH_SUBMIT);

      p.allocation = 0u;
      CHECK(DecideModeSwitch(p, no_previous, &changed) ==
            MODE_SWITCH_REJECT_NO_ALLOCATION);
      CHECK(changed);
   }

   CHECK(strcmp(ModeSwitchDecisionName(MODE_SWITCH_SUBMIT), "submit") == 0);
   CHECK(strcmp(ModeSwitchDecisionName(MODE_SWITCH_SUBMIT_DEGRADED),
                "submit-degraded") == 0);
   CHECK(strcmp(ModeSwitchDecisionName(MODE_SWITCH_SUBMIT_NOT_PRIMARY),
                "submit-not-primary") == 0);
   CHECK(strcmp(ModeSwitchDecisionName(MODE_SWITCH_REJECT_NO_ALLOCATION),
                "reject-no-allocation") == 0);
   CHECK(strcmp(ModeSwitchDecisionName((ModeSwitchDecision)99), "unknown") == 0);
}

/* 9b. pfnSetDisplayModeCb 的私有格式失败码：只有
 *     D3DDDIERR_INCOMPATIBLEPRIVATEFORMAT（0x8876087A）要写原因，别的失败码
 *     走普通失败行。0x8876087A = MAKE_HRESULT(1, 0x876, 2170) 与 SDK 的
 *     MAKE_D3DDDIHRESULT(2170) 一致 [SDK: um/d3dumddi.h]。 */
static void
test_mode_switch_private_format(void)
{
   CHECK(D3DDDIERR_INCOMPATIBLEPRIVATEFORMAT_VALUE == 0x8876087Au);
   CHECK(D3DDDIERR_INCOMPATIBLEPRIVATEFORMAT_VALUE ==
         (0x80000000u | (0x876u << 16) | 2170u));
   CHECK(SetDisplayModeHrNeedsPrivateFormat(0x8876087Au));

   /* 其它 D3DDDI 失败码与通用 HRESULT 都不算。 */
   static const unsigned long values[] = {
      0x00000000u, /* S_OK */
      0x80070057u, /* E_INVALIDARG */
      0x80004005u, /* E_FAIL */
      0x88760870u, /* D3DDDIERR_DEVICEREMOVED */
      0x8876087Bu, /* 相邻的 2171 UNSUPPORTEDOVERLAY */
      0xFFFFFFFFu,
   };
   for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); ++i)
      CHECK(!SetDisplayModeHrNeedsPrivateFormat(values[i]));
}


int
main(void)
{
   /* 0. 位值本体：5 个定义位与 Reserved 区互补、互不重叠。 */
   {
      CHECK(PRESENT_BLT == 0x1u);
      CHECK(PRESENT_COLORFILL == 0x2u);
      CHECK(PRESENT_FLIP == 0x4u);
      CHECK(PRESENT_ALLOW_TEARING == 0x8u);
      CHECK(PRESENT_ALLOW_FLEXIBLE_REFRESH == 0x10u);
      CHECK(PRESENT_RESERVED == 0xFFFFFFE0u);
      CHECK((PRESENT_BLT | PRESENT_COLORFILL | PRESENT_FLIP |
             PRESENT_ALLOW_TEARING | PRESENT_ALLOW_FLEXIBLE_REFRESH) ==
            ~PRESENT_RESERVED);
   }

   /* 1. 定义位全组合（32 组）：呈现模型不改变出口判定与分配字段。 */
   {
      static const unsigned bits[] = {
         PRESENT_BLT, PRESENT_COLORFILL, PRESENT_FLIP,
         PRESENT_ALLOW_TEARING, PRESENT_ALLOW_FLEXIBLE_REFRESH,
      };
      for (unsigned combo = 0; combo < 32u; ++combo) {
         unsigned flags = 0;
         for (unsigned i = 0; i < 5u; ++i)
            flags |= ((combo >> i) & 1u) ? bits[i] : 0u;

         PresentQuery q;
         q.flags_value = flags;
         q.src_allocation = 0x11111111u;
         q.dst_allocation = 0;
         q.msaa_source = false;
         q.has_present_cb = true;
         q.has_hcontext = true;

         CHECK(DecidePath(q) == PRESENT_RUNTIME_CB);
         const PresentCbArgs args = BuildCbArgs(q);
         CHECK(args.h_src_allocation == 0x11111111u);
         CHECK(args.h_dst_allocation == 0u);
      }

      /* Reserved 区未定取值按原样输入：判定与字段不受影响
       * [SDK: um/d3dumddi.h 的 Reserved]。 */
      static const unsigned undetermined[] = {
         0xFFFFFFFFu, PRESENT_RESERVED, PRESENT_RESERVED | PRESENT_BLT,
      };
      for (unsigned i = 0; i < 3u; ++i) {
         PresentQuery q;
         q.flags_value = undetermined[i];
         q.src_allocation = 0x22222222u;
         q.dst_allocation = 0x33333333u;
         q.msaa_source = false;
         q.has_present_cb = true;
         q.has_hcontext = true;

         CHECK(DecidePath(q) == PRESENT_RUNTIME_CB);
         const PresentCbArgs args = BuildCbArgs(q);
         CHECK(args.h_src_allocation == 0x22222222u);
         CHECK(args.h_dst_allocation == 0x33333333u);
      }
   }

   /* 2. 判定优先级：4 个布尔 16 组对照（src_allocation 为 0 / 非 0 二值）。 */
   {
      for (unsigned combo = 0; combo < 16u; ++combo) {
         PresentQuery q;
         q.flags_value = PRESENT_BLT;
         q.src_allocation = (combo & 1u) ? 0x44444444u : 0u;
         q.dst_allocation = 0;
         q.msaa_source = (combo & 2u) != 0;
         q.has_present_cb = (combo & 4u) != 0;
         q.has_hcontext = (combo & 8u) != 0;

         PresentPath expected;
         if (!q.has_present_cb)
            expected = PRESENT_SKIP_NO_CB;
         else if (!q.src_allocation)
            expected = PRESENT_SKIP_NO_SRC_ALLOC;
         else if (q.msaa_source)
            expected = PRESENT_SKIP_MSAA;
         else if (!q.has_hcontext)
            expected = PRESENT_SKIP_NO_HCONTEXT;
         else
            expected = PRESENT_RUNTIME_CB;

         CHECK(DecidePath(q) == expected);
      }
   }

   /* 3. D3D9 运行时实际会发的呈现形态（按 DDI 形状传入；开发板实收见 4b、4c）。 */
   {
      /* 窗口化 Present（探针 -clear：Clear 成红、Present(1)）：Flags.Blt、
       * 源 = 后备缓冲的自建分配、无目的分配。 */
      {
         PresentQuery q;
         q.flags_value = PRESENT_BLT;
         q.src_allocation = 0x0000abcdu;
         q.dst_allocation = 0;
         q.msaa_source = false;
         q.has_present_cb = true;
         q.has_hcontext = true;
         CHECK(DecidePath(q) == PRESENT_RUNTIME_CB);
         const PresentCbArgs args = BuildCbArgs(q);
         CHECK(args.h_src_allocation == 0x0000abcdu);
         CHECK(args.h_dst_allocation == 0u);
      }
      /* 全屏 Flip：Flags.Flip、源 = 主表面（Flags.Primary 的自建分配）、
       * 无目的分配（由内核定）。 */
      {
         PresentQuery q;
         q.flags_value = PRESENT_FLIP | PRESENT_ALLOW_TEARING;
         q.src_allocation = 0x0000befeu;
         q.dst_allocation = 0;
         q.msaa_source = false;
         q.has_present_cb = true;
         q.has_hcontext = true;
         CHECK(DecidePath(q) == PRESENT_RUNTIME_CB);
      }
      /* 运行时给了目的资源的 Blt 呈现：hDstAllocation = 目的分配。 */
      {
         PresentQuery q;
         q.flags_value = PRESENT_BLT;
         q.src_allocation = 0x0000abcdu;
         q.dst_allocation = 0x00005678u;
         q.msaa_source = false;
         q.has_present_cb = true;
         q.has_hcontext = true;
         CHECK(DecidePath(q) == PRESENT_RUNTIME_CB);
         const PresentCbArgs args = BuildCbArgs(q);
         CHECK(args.h_dst_allocation == 0x00005678u);
      }
      /* 屏建资源（panfrost resource_create，没有 D3DKMT 分配句柄）：交不
       * 出去，原因 no-source-allocation。 */
      {
         PresentQuery q;
         q.flags_value = PRESENT_BLT;
         q.src_allocation = 0;
         q.dst_allocation = 0;
         q.msaa_source = false;
         q.has_present_cb = true;
         q.has_hcontext = true;
         CHECK(DecidePath(q) == PRESENT_SKIP_NO_SRC_ALLOC);
      }
      /* 打开的 MSAA 共享面（带分配句柄但内容未解析）：交出去是未解析内容，
       * 宁拒不交，原因 msaa-source-unresolved。 */
      {
         PresentQuery q;
         q.flags_value = PRESENT_BLT;
         q.src_allocation = 0x0000fedcu;
         q.dst_allocation = 0;
         q.msaa_source = true;
         q.has_present_cb = true;
         q.has_hcontext = true;
         CHECK(DecidePath(q) == PRESENT_SKIP_MSAA);
      }
      /* 组丢失 / 软件屏（拿不到运行时上下文 HANDLE）：原因
       * no-runtime-hcontext。 */
      {
         PresentQuery q;
         q.flags_value = PRESENT_BLT;
         q.src_allocation = 0x0000abcdu;
         q.dst_allocation = 0;
         q.msaa_source = false;
         q.has_present_cb = true;
         q.has_hcontext = false;
         CHECK(DecidePath(q) == PRESENT_SKIP_NO_HCONTEXT);
      }
      /* 没有回调（防御路径：建设备已拒过低版本运行时）：原因
       * no-pfnPresentCb。 */
      {
         PresentQuery q;
         q.flags_value = PRESENT_BLT;
         q.src_allocation = 0x0000abcdu;
         q.dst_allocation = 0;
         q.msaa_source = false;
         q.has_present_cb = false;
         q.has_hcontext = true;
         CHECK(DecidePath(q) == PRESENT_SKIP_NO_CB);
      }
   }

   /* 4b. 开发板实收的取值：Flags 原值 0x00000001、采样数 1（-clear 的 Present
    *     行）。修好后后备缓冲走自建分配，源分配句柄非零、交得出去；修好之前
    *     同一帧没有分配句柄，原因 no-source-allocation。 */
   {
      PresentQuery q;
      q.flags_value = 0x00000001u;
      q.src_allocation = 0x0000abcdu;
      q.dst_allocation = 0;
      q.msaa_source = false;
      q.has_present_cb = true;
      q.has_hcontext = true;
      CHECK(DecidePath(q) == PRESENT_RUNTIME_CB);
      const PresentCbArgs args = BuildCbArgs(q);
      CHECK(args.h_src_allocation == 0x0000abcdu);
      CHECK(args.h_dst_allocation == 0u);

      /* 修好之前（开发板原文 src_allocation=0x0 samples=1 flags=0x00000001）。 */
      q.src_allocation = 0;
      CHECK(DecidePath(q) == PRESENT_SKIP_NO_SRC_ALLOC);

      /* 渲染到纹理的纹理当 Present 源（-tex 的 pipe 格式 105、bind 0x10000a）：
       * 它不进自建分配，源分配句柄为 0，原因同样是 no-source-allocation。 */
      q.flags_value = PRESENT_BLT;
      q.src_allocation = 0;
      q.dst_allocation = 0;
      q.msaa_source = false;
      CHECK(DecidePath(q) == PRESENT_SKIP_NO_SRC_ALLOC);
   }

   /* 4c. 修复包开发板实收的成功帧：D3D9PresentCb ok 的字段原值输入（-clear
    *     的窗口后备缓冲，连交三帧同参，开发板实测）。 */
   {
      PresentQuery q;
      q.flags_value = 0x00000001u;
      q.src_allocation = 0x400004c0u;
      q.dst_allocation = 0;
      q.msaa_source = false;
      q.has_present_cb = true;
      q.has_hcontext = true;
      CHECK(DecidePath(q) == PRESENT_RUNTIME_CB);
      const PresentCbArgs args = BuildCbArgs(q);
      CHECK(args.h_src_allocation == 0x400004c0u);
      CHECK(args.h_dst_allocation == 0u);
      /* 第 2、3 帧同一后备缓冲：BuildCbArgs 字段逐帧一致。 */
      const PresentCbArgs again = BuildCbArgs(q);
      CHECK(again.h_src_allocation == args.h_src_allocation);
      CHECK(again.h_dst_allocation == args.h_dst_allocation);
   }

   /* 4. 交不出去的返回码：E_FAIL，与 SDK 值一致。 */
   CHECK(STATUS_E_FAIL == 0x80004005u);

   test_kit_gate();
   test_present1_source();
   test_flip_interval();
   test_flush1_flags();
   test_present_model();
   test_flip_pass_through();
   test_primary_scanout_format();
   test_fullscreen_flip_frames();
   test_mode_switch();
   test_mode_switch_private_format();

   if (g_failures) {
      fprintf(stderr, "D3D9Present_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("D3D9Present_test: all passed\n");
   return 0;
}
