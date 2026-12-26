/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9FuncTable_test.cpp --
 *    D3D9FuncTable.h 纯逻辑的 PC 单测——函数表处置表、
 *    "记一次后计数"的判定、建屏的运行时回调门槛与新档入参矩阵。四组输入：
 *      1. 处置表本身：缺省编译档（WDDM1_3）下 140 项 = 基础段
 *         99 + WIN7 块 22 + WIN8 块 10 + WDDM1_3 块 9 [SDK: um/d3dumddi.h]
 *         逐项传入——每项的处置只许 REAL / NOTIMPL / RESERVED
 *         三值，成员名两两不同（D3D9State.cpp 的 static_assert 只对得上总数，
 *         名字重复会让它盖不住缺项），并按 SDK 结构的顺序抽查首尾与分段的
 *         界碑成员。函数表无空函数项由两层保证：处置表盖满全部成员（本测试
 *         + 总数 static_assert），填表按同一张表走（D3D9State.cpp，REAL 填
 *         实现、NOTIMPL 填桩、RESERVED 填 NULL）。旧档（0x2003）编译时缩回
 *         121 项、12 个 NOTIMPL，计数随档分支。
 *      2. "记一次后计数"：同一槽位传入 3 次，第一次返回"要写日志"，之后只
 *         计数；不同槽位互不影响（同一个原因只写第一次）。
 *      3. 建屏的回调门槛：运行时接口版本的档位取 shared/d3dukmdt.h 的实际
 *         取值——0x11000（WDDM3_2_1，d3d9.dll 试的最高档）、0x6001（WDDM2_1_2，
 *         门槛所在档）、0x5002（WDDM2_0，差一块）、0x2003（WIN7，本地回调
 *         表只有 22 项）、0（结构清零后的值）。开发板实测：运行时送 0x11000。
 *      4. 新档（WIN8 / WDDM1_3 块）新成员的入参矩阵逐值：Flush1
 *         的 D3DDDI_FLUSH_FLAGS、让出收回一族 CopyFlags 与
 *         D3DDDI_OFFER_PRIORITY、CreateResource2 的 D3DDDI_RESOURCEFLAGS2
 *         位值、Present1 的源数组形态。开发板没实收过（接口档升级后运行时才
 *         送这些入口），按 SDK 逐值输入并注明。让出、收回与 CreateResource2
 *         的逐值语义在 D3D9Offer_test.cpp；Present1 与 Flush1 的逐值判定在
 *         D3D9Present_test.cpp。
 *      5. 运行时对函数表的整表校验（d3d9.dll 在驱动建完设备之后查）：电脑
 *         实测的 NVIDIA 表与改一项后的表、开发板上那一版的表（开发板实测
 *         CreateDeviceEx 回 0x8876086a）、现在按处置表填并留空旧入口的表，
 *         各档 DriverVersion（0x2003、0x4000、0x4001、0x4002、0x11000）。
 *      6. 运行时回调诊断包装：GPU 等待、GPU 信号、建分页队列、提交四个回调
 *         的槽号按 SDK 成员次序核；两个参数结构镜像在 x64 上逐字段核偏移，
 *         32 位档的总长按公式核（x86 构建里另有 static_assert）。
 *      7. 呈现时长入口的答案：与 D3D11 一侧共用的 PresentDurationAnswerFor
 *         对内核的三种应答（支持、目标不支持、Escape 发不出去）各核一格，
 *         请求按开发板实测的源号 0 与三个时长原样输入。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host，同 D3D9Open_test）。
 * 文档：D9-DEV-CREAT
 */

#include "D3D9FuncTable.h"
#include "UmdPolicy.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

using namespace d3d10umd_d9funcs;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* 处置表的收集侧：名字与处置按表序取出。 */
struct FuncEntry {
   const char *name;
   FuncKind kind;
};

#define D3D9_TEST_ITEM(name, kind, third) { #name, FUNC_##kind },
static const FuncEntry g_entries[] = {
   D3D9_DEVICE_FUNCS(D3D9_TEST_ITEM)
};
static const unsigned g_entry_count =
   (unsigned)(sizeof(g_entries) / sizeof(g_entries[0]));

int
main(void)
{
   /* 1a. 总数与处置值：缺省编译档（WDDM1_3）140 项 = SDK 头该档布局的全部
    *    成员 = 基础段 99 + WIN7 块 22 + WIN8 块 10 + WDDM1_3 块 9（含保留槽）。
    *    NOTIMPL 10 项（宏桩：StateSet 一项、扩展设备 3 项、叠加 6 项）。
    *    REAL 129 项 = 基础段 89 项（含内容保护 13 项、DrawRectPatch /
    *    DrawTriPatch 两个手写桩、Rename、DXVA2 解码 7 项与视频处理 6 项、
    *    单色卷积核与按位合成）+ WIN7 块 22 项（DXVA-HD 7 项等）+
    *    WIN8 块 10 项 + WDDM1_3 块 8 项（CheckCounter 一族的手写桩、
    *    Flush1、UpdateSubresourceUP、Present1、SetMarker 与 SetMarkerMode）。
    *    RESERVED 1 项（pfnReserved1），
    *    三值之外不许有第四种处置。旧档（0x2003）编译时缩回 121 / 12。 */
   CHECK(g_entry_count == FUNC_COUNT);
#if D3D9_UMD_COMPILED_VERSION >= 0x4002
   CHECK(FUNC_COUNT == 140u);            /* 99 + WIN7 22 + WIN8 10 + WDDM1_3 9 */
   CHECK(FUNC_NOTIMPL_COUNT == 10u);     /* 31 - 3 - 1 - 4 - 13 = 10：三个叠加与
                                          * 呈现能力查询、一个叠加呈现、四个可选
                                          * 资源入口接实现，内容保护 13 项也接
                                          * 实现 */
   /* 抽查 WIN8 块（新档段）的处置：让出、收回、CreateResource2 是真实现；
    * Present1 与 Flush1 是真实现；VolBlt1、
    * BufBlt1、TexBlt1 转调旧拷贝入口（运行时的整表校验要它们，见第 5 组）；
    * 直接翻转、叠加核对、叠加呈现、呈现时长、丢弃与系统内存上传是真实
    * 现；其余两参入口仍是宏桩。 */
   CHECK(strcmp(g_entries[121].name, "VolBlt1") == 0);      /* WIN8 块首项 */
   CHECK(g_entries[121].kind == FUNC_REAL);
   CHECK(strcmp(g_entries[122].name, "BufBlt1") == 0);
   CHECK(g_entries[122].kind == FUNC_REAL);
   CHECK(strcmp(g_entries[123].name, "TexBlt1") == 0);
   CHECK(g_entries[123].kind == FUNC_REAL);
   CHECK(strcmp(g_entries[124].name, "Discard") == 0);
   CHECK(g_entries[124].kind == FUNC_REAL);
   CHECK(strcmp(g_entries[125].name, "OfferResources") == 0);
   CHECK(g_entries[125].kind == FUNC_REAL);
   CHECK(strcmp(g_entries[126].name, "ReclaimResources") == 0);
   CHECK(g_entries[126].kind == FUNC_REAL);
   CHECK(strcmp(g_entries[127].name, "CheckDirectFlipSupport") == 0);
   CHECK(g_entries[127].kind == FUNC_REAL);
   CHECK(strcmp(g_entries[128].name, "CreateResource2") == 0);
   CHECK(g_entries[128].kind == FUNC_REAL);
   CHECK(strcmp(g_entries[129].name, "CheckMultiPlaneOverlaySupport") == 0);
   CHECK(g_entries[129].kind == FUNC_REAL);
   CHECK(strcmp(g_entries[130].name, "PresentMultiPlaneOverlay") == 0);
   CHECK(g_entries[130].kind == FUNC_REAL);
   CHECK(strcmp(g_entries[131].name, "Reserved1") == 0);    /* WDDM1_3 块首项 */
   CHECK(g_entries[131].kind == FUNC_RESERVED);
   CHECK(strcmp(g_entries[132].name, "Flush1") == 0);
   CHECK(g_entries[132].kind == FUNC_REAL);
   CHECK(strcmp(g_entries[135].name, "UpdateSubresourceUP") == 0);
   CHECK(g_entries[135].kind == FUNC_REAL);
   CHECK(strcmp(g_entries[136].name, "Present1") == 0);
   CHECK(g_entries[136].kind == FUNC_REAL);
   CHECK(strcmp(g_entries[137].name, "CheckPresentDurationSupport") == 0);
   CHECK(g_entries[137].kind == FUNC_REAL);
   CHECK(strcmp(g_entries[139].name, "SetMarkerMode") == 0); /* 末项 */
   CHECK(g_entries[139].kind == FUNC_REAL);   /* 手写桩（三参，盖不进桩宏） */
#else
   CHECK(FUNC_COUNT == 121u);            /* 基础段 99 + WIN7 块 22 */
   CHECK(FUNC_NOTIMPL_COUNT == 12u);     /* 基础段与 WIN7 块的宏桩：
                                          * 10 项同上，旧档没有 WIN8 与
                                          * WDDM1_3 块 */
#endif
   CHECK(FUNC_NOTIMPL_COUNT < FUNC_COUNT);
   for (unsigned i = 0; i < g_entry_count; ++i) {
      CHECK(g_entries[i].kind == FUNC_REAL ||
            g_entries[i].kind == FUNC_NOTIMPL ||
            g_entries[i].kind == FUNC_RESERVED);
      CHECK(g_entries[i].name && g_entries[i].name[0]);
   }

   /* 1b. 成员名两两不同：名字重复 = 表里两行盖同一个成员、真成员漏空。 */
   for (unsigned i = 0; i < g_entry_count; ++i) {
      for (unsigned j = i + 1; j < g_entry_count; ++j) {
         CHECK(strcmp(g_entries[i].name, g_entries[j].name) != 0);
      }
   }

   /* 1c. 顺序界碑：按 SDK 结构的顺序抽查（[SDK: um/d3dumddi.h]
    *     的成员序——首项、基础段第 92 项 DestroyDevice、基础段末项 Rename、
    *     WIN7 块首项 CreateVideoProcessor、末项 ResolveSharedResource）。 */
   CHECK(strcmp(g_entries[0].name, "SetRenderState") == 0);
   CHECK(strcmp(g_entries[91].name, "DestroyDevice") == 0);
   CHECK(strcmp(g_entries[98].name, "Rename") == 0);
   /* Rename 是真实现（按住 LockAsync 之后的改名通知，空操作
    * 回 S_OK，判定在 D3D9Lock_test.cpp）。 */
   CHECK(g_entries[98].kind == FUNC_REAL);
   CHECK(strcmp(g_entries[99].name, "CreateVideoProcessor") == 0);
   CHECK(strcmp(g_entries[120].name, "ResolveSharedResource") == 0);
   /* 抽查处置：视频中的 DXVA2 解码 7 项、视频处理 6 项与 DXVA-HD 7 项有实现，
    * 扩展设备与叠加仍是桩；绘制与资源有实现。 */
   CHECK(g_entries[19].kind == FUNC_NOTIMPL);   /* StateSet */
   CHECK(strcmp(g_entries[19].name, "StateSet") == 0);
   CHECK(g_entries[35].kind == FUNC_REAL);      /* Lock */
   CHECK(strcmp(g_entries[35].name, "Lock") == 0);
   CHECK(g_entries[96].kind == FUNC_REAL);      /* LockAsync（已有实现，本次接表） */
   CHECK(strcmp(g_entries[96].name, "LockAsync") == 0);
   CHECK(g_entries[115].kind == FUNC_REAL);     /* GetPitch（同上） */
   CHECK(strcmp(g_entries[115].name, "GetPitch") == 0);

   /* 内容保护 13 项（基础段 106～114 与 116～119，115 号的 GetPitch 不在
    * 其中）：认证通道与加解密都接真实现（D3D9Crypto.cpp），原因是本驱动
    * 没有硬件内容保护。 */
   CHECK(strcmp(g_entries[106].name, "CreateAuthenticatedChannel") == 0);
   CHECK(strcmp(g_entries[111].name, "CreateCryptoSession") == 0);
   CHECK(strcmp(g_entries[119].name, "DecryptionBlt") == 0);
   for (unsigned i = 106; i <= 114; ++i)
      CHECK(g_entries[i].kind == FUNC_REAL);
   for (unsigned i = 116; i <= 119; ++i)
      CHECK(g_entries[i].kind == FUNC_REAL);

   /* 单色卷积核与按位合成（基础段）：真实现，判定在 D3D9ResOpt.h。卷积核在
    * 宽高 1～7 时收下回 S_OK，按位合成核对参数后回 E_NOTIMPL（本驱动不报
    * D3DFMT_A1）。 */
   CHECK(strcmp(g_entries[53].name, "SetConvolutionKernelMono") == 0);
   CHECK(g_entries[53].kind == FUNC_REAL);
   CHECK(strcmp(g_entries[54].name, "ComposeRects") == 0);
   CHECK(g_entries[54].kind == FUNC_REAL);

   /* 1d. DXVA2 解码的 7 项（SDK 头 pfnCreateDecodeDevice 起，基础段 69～75）
    * 换成有实现：建拆设备、设目标、帧的三个入口与扩展执行。接口档两档都编译，
    * 这七项的处置不随档变。 */
   CHECK(strcmp(g_entries[69].name, "CreateDecodeDevice") == 0);
   CHECK(strcmp(g_entries[70].name, "DestroyDecodeDevice") == 0);
   CHECK(strcmp(g_entries[71].name, "SetDecodeRenderTarget") == 0);
   CHECK(strcmp(g_entries[72].name, "DecodeBeginFrame") == 0);
   CHECK(strcmp(g_entries[73].name, "DecodeEndFrame") == 0);
   CHECK(strcmp(g_entries[74].name, "DecodeExecute") == 0);
   CHECK(strcmp(g_entries[75].name, "DecodeExtensionExecute") == 0);
   for (unsigned i = 69; i <= 75; ++i)
      CHECK(g_entries[i].kind == FUNC_REAL);
   /* 同段的其余视频入口仍是桩：扩展设备 3 项、叠加 6 项。DXVA2 视频处理的
    * 6 项（基础段 76～81）已接真实现。 */
   CHECK(strcmp(g_entries[76].name, "CreateVideoProcessDevice") == 0);
   CHECK(strcmp(g_entries[81].name, "VideoProcessBlt") == 0);
   CHECK(strcmp(g_entries[82].name, "CreateExtensionDevice") == 0);
   CHECK(strcmp(g_entries[84].name, "ExtensionExecute") == 0);
   CHECK(strcmp(g_entries[90].name, "DestroyOverlay") == 0);
   for (unsigned i = 76; i <= 81; ++i)
      CHECK(g_entries[i].kind == FUNC_REAL);
   for (unsigned i = 82; i <= 90; ++i)
      CHECK(g_entries[i].kind == FUNC_NOTIMPL);
   /* DXVA-HD 的 7 项（WIN7 块）：建拆处理器、两个设状态、两个取私有状态与
    * VideoProcessBltHD 都接真实现。 */
   CHECK(strcmp(g_entries[99].name, "CreateVideoProcessor") == 0);
   CHECK(strcmp(g_entries[100].name, "SetVideoProcessBltState") == 0);
   CHECK(strcmp(g_entries[101].name, "GetVideoProcessBltStatePrivate") == 0);
   CHECK(strcmp(g_entries[102].name, "SetVideoProcessStreamState") == 0);
   CHECK(strcmp(g_entries[103].name, "GetVideoProcessStreamStatePrivate") == 0);
   CHECK(strcmp(g_entries[104].name, "VideoProcessBltHD") == 0);
   CHECK(strcmp(g_entries[105].name, "DestroyVideoProcessor") == 0);
   for (unsigned i = 99; i <= 105; ++i)
      CHECK(g_entries[i].kind == FUNC_REAL);

   /* 2. 记一次后计数：第一次要写日志，之后只计数；槽位之间互不影响。 */
   {
      NotImplSlot slot = {0, 0};
      CHECK(NotImplHit(&slot) == true);
      CHECK(slot.count == 1);
      CHECK(NotImplHit(&slot) == false);
      CHECK(slot.count == 2);
      CHECK(NotImplHit(&slot) == false);
      CHECK(slot.count == 3);

      NotImplSlot other = {0, 0};
      CHECK(NotImplHit(&other) == true);   /* 新槽位第一次照样记 */
      CHECK(other.count == 1);
      CHECK(slot.count == 3);              /* 旧槽位不受影响 */
   }

   /* 3. 建屏的回调门槛：档位取 shared/d3dukmdt.h 的实际取值。 */
   CHECK(ScreenCallbacksAccepted(0x11000u) == true);   /* WDDM3_2_1：开发板实收档 */
   CHECK(ScreenCallbacksAccepted(0x6001u) == true);    /* WDDM2_1_2：门槛所在档 */
   CHECK(ScreenCallbacksAccepted(0x6000u) == false);   /* 比门槛低一点 */
   CHECK(ScreenCallbacksAccepted(0x5002u) == false);   /* WDDM2_0：回调表差一块 */
   CHECK(ScreenCallbacksAccepted(0x2003u) == false);   /* WIN7：本地表只有 22 项 */
   CHECK(ScreenCallbacksAccepted(0u) == false);        /* 结构清零后的值 */
   /* 回调前缀长度与回调传输的誊写表一致（基础段 22 + WIN8 6 + WDDM1_3 1 +
    * WDDM2_0 21 + WDDM2_1_1 2 + pfnReclaimAllocations3Cb 1 = 53）。 */
   CHECK(RT_CALLBACK_COUNT == 53u);
   /* 硬件队列回调：WDDM2_2_1 起拷到 pfnSubmitSignalSyncObjectsToHwQueueCb
    * （53 + Acquire/ReleaseResource 2 + 建拆硬件上下文 2 + 硬件队列 5 = 62），
    * 低于它只拷 53 项；副本容量 64 项（再加 WDDM2_4_2、WDDM2_5_2 两项呈现）。 */
   CHECK(RtCallbackCopyCount(0x11000u) == 62u);   /* WDDM3_2_1：开发板实收档 */
   CHECK(RtCallbackCopyCount(0x7000u) == 62u);    /* WDDM2_2_1：硬件队列块所在档 */
   CHECK(RtCallbackCopyCount(0x6002u) == 53u);    /* WDDM2_1_3：还没有硬件队列块 */
   CHECK(RtCallbackCopyCount(0x6001u) == 53u);    /* WDDM2_1_2：建屏门槛 */
   CHECK(RT_CALLBACK_HWQ_COUNT <= RT_CALLBACK_CAP && RT_CALLBACK_COUNT < RT_CALLBACK_HWQ_COUNT);

#if D3D9_UMD_COMPILED_VERSION >= 0x4002
   /* 4. 新档新成员的入参矩阵逐值。开发板没实收过（接口档升级后
    *    运行时才送这些入口），按 SDK 逐值输入并在此注明（
    *    第 4 节"单测要使用真实输入"）。SDK 出处与写死的
    *    值见 D3D9FuncTable.h 第 4 块；与 SDK 头的对齐在 D3D9State.cpp 的
    *    static_assert（本测试不引 WDK 头）。 */
   {
      /* Flush1 的 D3DDDI_FLUSH_FLAGS [SDK: um/d3dumddi.h]：SDK 只
       * 定义 0x2（TRIM_MEMORY），0 = 普通 flush；未定义值 0x1 / 0x3 也是
       * 运行时可能送的输入（按普通 flush 处理并记一次）。 */
      CHECK(FLUSH_FLAG_NONE == 0x0u);
      CHECK(FLUSH_FLAG_TRIM_MEMORY == 0x2u);
      CHECK(FLUSH_FLAG_NONE != FLUSH_FLAG_TRIM_MEMORY);

      /* 让出收回一族的 D3DDDI_COPY_FLAGS [SDK: um/d3dumddi.h]：
       * 两定义值 + 未定义组合 0x3。 */
      CHECK(COPY_FLAG_NO_OVERWRITE == 0x1u);
      CHECK(COPY_FLAG_DISCARD == 0x2u);
      CHECK((COPY_FLAG_NO_OVERWRITE | COPY_FLAG_DISCARD) == 0x3u);

      /* D3DDDI_OFFER_PRIORITY [SDK: shared/d3dukmdt.h]：0..4 全值 +
       * 枚举外（5、全 1），枚举外按拒绝记原因。 */
      CHECK(OFFER_PRIORITY_NONE == 0u);
      CHECK(OFFER_PRIORITY_LOW == 1u);
      CHECK(OFFER_PRIORITY_NORMAL == 2u);
      CHECK(OFFER_PRIORITY_HIGH == 3u);
      CHECK(OFFER_PRIORITY_AUTO == 4u);
      static const unsigned offer_outside[] = { 5u, 0xffffffffu };
      for (unsigned i = 0; i < sizeof(offer_outside) / sizeof(offer_outside[0]);
           ++i) {
         CHECK(offer_outside[i] > OFFER_PRIORITY_AUTO);
      }

      /* CreateResource2 的 D3DDDI_RESOURCEFLAGS2 位值 [SDK: shared/
       * d3dukmdt.h]：本档位段到 IsDisplayable 为止，逐位 + 组合 +
       * 全 1（高位是更高档的保留位，收下按 0 处理）。 */
      CHECK(RESFLAGS2_VIDEO_ENCODER == 0x1u);
      CHECK(RESFLAGS2_USER_MEMORY == 0x2u);
      CHECK(RESFLAGS2_CROSS_ADAPTER == 0x4u);
      CHECK(RESFLAGS2_IS_DISPLAYABLE == 0x8u);
      CHECK((RESFLAGS2_VIDEO_ENCODER | RESFLAGS2_USER_MEMORY |
             RESFLAGS2_CROSS_ADAPTER | RESFLAGS2_IS_DISPLAYABLE) == 0xfu);

      /* Present1 的源数组形态 [SDK: um/d3dumddi.h]：本档每源一项
       * D3DDDIARG_PRESENTSURFACE（句柄 + 子资源号），SrcResources = 1 是普通
       * 单源；多源（D3D9Ex 翻页模型）从 2 起。 */
      CHECK(PRESENT1_SRC_SINGLE == 1u);
   }
#endif

   /* 5. 运行时对函数表的整表校验（RuntimeFuncsViolations，规则见
    *    D3D9FuncTable.h）。输入：
    *    - 电脑实测 NVIDIA 驱动（DriverVersion 0x11000）的表：旧的 VolBlt/
    *      BufBlt/TexBlt/CreateResource/Flush/Present 全空，1/2 号入口与
    *      WDDM1_3 块全有；运行时接受。只让 pfnBufBlt 非空，电脑实测
    *      CreateDeviceEx 回 0x8876086a——规则判 BufBlt 违规。
    *    - 开发板上那一版的表（DriverVersion 0x4002，处置表里所有成员都填，
    *      VolBlt1 一族是桩但非空）：开发板实测 CreateDeviceEx 回 0x8876086a，
    *      规则判六条违规。
    *    - 现在的表：按处置表填，再按 LegacyEntriesNullFor 留空旧入口。
    *    - 退回 Win7 档（0x2003）：不查。 */
   {
      FuncsShape nv = {};
      nv.vol_blt1 = nv.buf_blt1 = nv.tex_blt1 = nv.create_resource2 = true;
      nv.flush1 = nv.check_counter_info = nv.check_counter = true;
      nv.update_subresource_up = nv.present1 = true;
      nv.set_marker = nv.set_marker_mode = true;
      nv.acquire_resource = nv.release_resource = true;
      CHECK(RuntimeWddm13Table(0x11000u, nv));
      CHECK(RuntimeFuncsViolations(0x11000u, nv) == 0u);
      CHECK(RuntimeFuncsViolations(0x4002u, nv) == 0u);
      FuncsShape nv_bad = nv;
      nv_bad.buf_blt = true;
      CHECK(RuntimeFuncsViolations(0x11000u, nv_bad) == FUNCS_RULE_BUFBLT);
      CHECK(strcmp(FuncsRuleName(FUNCS_RULE_BUFBLT),
                   "BufBlt-must-be-null-BufBlt1-set") == 0);
      /* 0x6001 起要同步入口：缺了就违规，本前端报不到这一档。 */
      FuncsShape nv_nosync = nv;
      nv_nosync.acquire_resource = false;
      CHECK(RuntimeFuncsViolations(0x11000u, nv_nosync) == FUNCS_RULE_SYNC);
      CHECK(RuntimeFuncsViolations(0x4002u, nv_nosync) == 0u);

      /* 开发板上那一版：全部非空。 */
      FuncsShape old_board = nv;
      old_board.vol_blt = old_board.buf_blt = old_board.tex_blt = true;
      old_board.create_resource = old_board.flush = old_board.present = true;
      old_board.acquire_resource = old_board.release_resource = false;
      const unsigned old_bad = RuntimeFuncsViolations(0x4002u, old_board);
      CHECK(old_bad == (FUNCS_RULE_BUFBLT | FUNCS_RULE_TEXBLT |
                        FUNCS_RULE_VOLBLT | FUNCS_RULE_CREATERESOURCE |
                        FUNCS_RULE_FLUSH | FUNCS_RULE_PRESENT));
      CHECK(strcmp(FuncsRuleName(old_bad), "BufBlt-must-be-null-BufBlt1-set") == 0);
      /* 同一张表退回 Win7 档：运行时不查，接受。 */
      CHECK(RuntimeFuncsViolations(0x2003u, old_board) == 0u);
      CHECK(!LegacyEntriesNullFor(0x2003u));

      /* "WDDM1_3 表"不成立时（缺 UpdateSubresourceUP，或 0x4002 缺
       * SetMarker），Flush/Present 两条不查，其余四条照查。 */
      FuncsShape no13 = old_board;
      no13.update_subresource_up = false;
      CHECK(!RuntimeWddm13Table(0x4002u, no13));
      CHECK(RuntimeFuncsViolations(0x4002u, no13) ==
            (FUNCS_RULE_BUFBLT | FUNCS_RULE_TEXBLT | FUNCS_RULE_VOLBLT |
             FUNCS_RULE_CREATERESOURCE));
      FuncsShape nomarker = nv;
      nomarker.set_marker = false;
      CHECK(!RuntimeWddm13Table(0x4002u, nomarker));
      CHECK(RuntimeWddm13Table(0x4001u, nomarker));   /* 0x4001 不要求 SetMarker */
      CHECK(!RuntimeWddm13Table(0x4000u, nv));
      /* 1/2 号入口缺了也违规（旧入口空、新入口空）。 */
      FuncsShape none = {};
      CHECK(RuntimeFuncsViolations(0x4002u, none) ==
            (FUNCS_RULE_BUFBLT | FUNCS_RULE_TEXBLT | FUNCS_RULE_VOLBLT |
             FUNCS_RULE_CREATERESOURCE));
      CHECK(RuntimeFuncsViolations(0u, none) == 0u);

#if D3D9_UMD_COMPILED_VERSION >= 0x4002
      /* 现在的表：处置表里 REAL / NOTIMPL 的成员都非空、RESERVED 为空，
       * 再按 LegacyEntriesNullFor(0x4002) 留空旧入口——运行时接受。 */
      CHECK(LegacyEntriesNullFor(0x4002u));
      FuncsShape now = {};
      for (unsigned i = 0; i < g_entry_count; ++i) {
         const bool set = g_entries[i].kind != FUNC_RESERVED;
         const char *n = g_entries[i].name;
         if (!strcmp(n, "VolBlt1")) now.vol_blt1 = set;
         else if (!strcmp(n, "BufBlt1")) now.buf_blt1 = set;
         else if (!strcmp(n, "TexBlt1")) now.tex_blt1 = set;
         else if (!strcmp(n, "CreateResource2")) now.create_resource2 = set;
         else if (!strcmp(n, "Flush1")) now.flush1 = set;
         else if (!strcmp(n, "CheckCounterInfo")) now.check_counter_info = set;
         else if (!strcmp(n, "CheckCounter")) now.check_counter = set;
         else if (!strcmp(n, "UpdateSubresourceUP")) now.update_subresource_up = set;
         else if (!strcmp(n, "Present1")) now.present1 = set;
         else if (!strcmp(n, "SetMarker")) now.set_marker = set;
         else if (!strcmp(n, "SetMarkerMode")) now.set_marker_mode = set;
         else if (!strcmp(n, "VolBlt")) now.vol_blt = set;
         else if (!strcmp(n, "BufBlt")) now.buf_blt = set;
         else if (!strcmp(n, "TexBlt")) now.tex_blt = set;
         else if (!strcmp(n, "CreateResource")) now.create_resource = set;
         else if (!strcmp(n, "Flush")) now.flush = set;
         else if (!strcmp(n, "Present")) now.present = set;
      }
      CHECK(RuntimeWddm13Table(0x4002u, now));
      CHECK(RuntimeFuncsViolations(0x4002u, now) != 0u);   /* 留空之前 */
      now.vol_blt = now.buf_blt = now.tex_blt = false;
      now.create_resource = now.flush = now.present = false;
      CHECK(RuntimeFuncsViolations(0x4002u, now) == 0u);   /* 留空之后 */
#endif
   }

   /* 6. 运行时回调诊断包装的槽号与参数结构镜像。槽号按 SDK 成员次序数：
    * 基础段 22（0～21）、WIN8 块 6（22～27）、WDDM1_3 块 1（28），WDDM2_0 块
    * MakeResident 29、Evict 30、WaitFromCpu 31、SignalFromCpu 32、
    * WaitFromGpu 33、SignalFromGpu 34、CreatePagingQueue 35、……、
    * CreateContextVirtual 44、SubmitCommand 45 [SDK: um/d3dumddi.h]。
    * 镜像结构在本机（x64）的布局逐字段核；32 位档的总长由公式给出，
    * D3D9Adapter.cpp 在 x86 构建里按同一公式 static_assert。开发板实测：x86
    * 进程 -ff2 第 4 项起提交前的 GPU 等待回 0xC000000D，失败行要打出这两个
    * 结构在该进程里的大小。 */
   {
      CHECK(RT_CB_LOG_UMD_MARKER == 28u);
      CHECK(RT_CB_WAIT_FROM_GPU == RT_CB_LOG_UMD_MARKER + 5u);
      CHECK(RT_CB_SIGNAL_FROM_GPU == RT_CB_WAIT_FROM_GPU + 1u);
      CHECK(RT_CB_CREATE_PAGING_QUEUE == RT_CB_SIGNAL_FROM_GPU + 1u);
      CHECK(RT_CB_SUBMIT_COMMAND == RT_CB_LOG_UMD_MARKER + 17u);
      CHECK(RT_CB_SUBMIT_COMMAND < RT_CALLBACK_COUNT);

      CHECK(sizeof(void *) == 8u);   /* 单测只在 x64 主机档运行 */
      CHECK(sizeof(RtCbFenceFromGpu) == RtCbFenceFromGpuSize(8u));
      CHECK(offsetof(RtCbFenceFromGpu, ObjectCount) == 8u);
      CHECK(offsetof(RtCbFenceFromGpu, ObjectHandleArray) == 16u);
      CHECK(offsetof(RtCbFenceFromGpu, MonitoredFenceValueArray) == 24u);
      CHECK(RtCbFenceFromGpuSize(4u) == 80u);

      CHECK(sizeof(RtCbCreatePagingQueue) == RtCbCreatePagingQueueSize(8u));
      CHECK(offsetof(RtCbCreatePagingQueue, hSyncObject) == 8u);
      CHECK(offsetof(RtCbCreatePagingQueue, FenceValueCPUVirtualAddress) == 16u);
      CHECK(offsetof(RtCbCreatePagingQueue, PhysicalAdapterIndex) == 24u);
      CHECK(RtCbCreatePagingQueueSize(4u) == 20u);
   }

   /* 7. 呈现时长入口的答案（D3D9Mpo.cpp 的 D3D9CheckPresentDurationSupport）。入口
    *    在 D3D9Mpo.cpp，与 D3D11 一侧共用 UmdPolicy.h 的 PresentDurationAnswerFor：
    *    内核收下时两个最接近值原样写进 D3DDDIARG_CHECKPRESENTDURATIONSUPPORT，取不
    *    到时两个值都写 0 并给原因串，入口一律回 S_OK。处置表那一项已是真实现（第 1
    *    组核过，140 项 / 10 个未实现桩）。三种应答各一格：支持（416593, 500000, 0）、
    *    本源目标不支持（0, 0, 原因码 2）、Escape 发不出去（返回码非 0）。请求按开发
    *    板实测的源号 0 与三个时长 416667、417083、333333 原样输入。 */
   {
      static const unsigned board_durations[] = { 416667u, 417083u, 333333u };
      d3d10umd_policy::PresentDurationRequest request;
      d3d10umd_policy::PresentDurationReply reply;
      d3d10umd_policy::PresentDurationAnswer answer;

      for (unsigned i = 0; i < 3; ++i) {
         request.vidpn_source_id = 0;          /* 开发板实测 */
         request.desired = board_durations[i]; /* 开发板实测 */
         reply = {};
         reply.channel = d3d10umd_policy::PRESENT_DURATION_OK;
         reply.closest_smaller = 416593u;
         reply.closest_larger = 500000u;
         answer = d3d10umd_policy::PresentDurationAnswerFor(request, reply);
         CHECK(answer.source == 0);
         CHECK(answer.desired == board_durations[i]);
         CHECK(answer.closest_smaller == 416593u);
         CHECK(answer.closest_larger == 500000u);
         CHECK(strcmp(answer.reason_name, "ok") == 0);
      }

      reply = {};
      reply.channel = d3d10umd_policy::PRESENT_DURATION_OK;
      reply.reason = 2u;
      answer = d3d10umd_policy::PresentDurationAnswerFor(request, reply);
      CHECK(answer.closest_smaller == 0u);
      CHECK(answer.closest_larger == 0u);
      CHECK(strcmp(answer.reason_name, "target not capable") == 0);

      reply = {};
      reply.channel = d3d10umd_policy::PRESENT_DURATION_SEND_FAILED;
      reply.nt = 0xC000000Du;
      answer = d3d10umd_policy::PresentDurationAnswerFor(request, reply);
      CHECK(answer.closest_smaller == 0u);
      CHECK(answer.closest_larger == 0u);
      CHECK(strcmp(answer.reason_name, "escape send failed") == 0);
      CHECK(answer.nt == 0xC000000Du);
   }

   if (g_failures) {
      fprintf(stderr, "d3d9functable_test: %d check(s) failed\n", g_failures);
      return 1;
   }
   printf("d3d9functable_test: PASS (%u table entries, %u notimpl)\n",
          g_entry_count, FUNC_NOTIMPL_COUNT);
   return 0;
}
