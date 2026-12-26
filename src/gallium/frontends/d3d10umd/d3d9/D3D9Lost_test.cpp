/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Lost_test.cpp --
 *    D3D9Lost.h 纯判定的 PC 单测——回调返回码的分类、
 *    设备状态机（ok / lost / removed）、运行时 Reset 重建后的状态、入口的
 *    返回码、整卡复位状态的判定。
 *
 *    单测要求口径（
 *    D3D9 回调从未收到过丢失与移除返回码——运行时先于驱动认出移除
 *    （-removed 整卡复位轮实测：运行时先拆除设备，之后的调用不再进入驱动，
 *    门一次也没挡过入口），因此按 SDK 头与 D3D9 运行时的错误码逐值输入：
 *      - d3dumddi.h 的全部 17 个 D3DDDIERR_*（15 个
 *        MAKE_D3DDDIHRESULT 码：380、540、2154、2156、2160、2161、2162、
 *        2163、2169、2170、2171、2172、2174、2181、2183；另两个取内核的
 *        图形错误码 0xC0262109、0xC0262111，见 d3dumddi.h 的 D3DDDIERR_*）；
 *      - 内核设备移除码 STATUS_DEVICE_REMOVED 0xC00002B6（winddk_compat.h
 *        的 STATUS_DEVICE_REMOVED；d3d9 运行时把查询回的它折成 0x88760870）；
 *      - D3D9 运行时给应用的设备状态一族 0x88760868、0x88760869、0x88760874、
 *        0x88760827（探针文档 rk3588gpu-win/docs/d3d9/testing/d3d9probe/README.md:49）；
 *      - 成功与普通失败的边界：0、S_FALSE(1)、0x7fffffff、E_FAIL、
 *        E_INVALIDARG、E_OUTOFMEMORY、0xffffffff；
 *      - gallium 的 pipe_reset_status 0～3 与枚举外 4、0xffffffff。
 *    应用侧的开发板实收值（查询一族 D3DERR_INVALIDCALL 0x8876086c、
 *    Present/CheckDeviceState D3DERR_DEVICEHUNG 0x88760874、状态类 S_OK）进
 *    第 9 组——这些码经回调透传上来时分类不得把 INVALIDCALL 当移除。
 *    移除行的来源细节按开发板实测的 TrackMania 移除（detail=3，内核无复位，
 *    来源是提交失败之后的读回被拒）输入，进第 10 组。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host，同 D3D9Offer_test）。
 * 文档：D9-PRES-LOST
 */

#include "D3D9Lost.h"

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_d9lost;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

int
main()
{
   /* 1. SDK 码值：与头文件逐个对上（D3D9State.cpp 另有 static_assert 对
    *    WDK 头核，这里核纯判定头的写死值）。 */
   {
      CHECK(D3DDDIERR_OUTOFVIDEOMEMORY_VALUE == 0x8876017Cu);
      CHECK(D3DDDIERR_WASSTILLDRAWING_VALUE == 0x8876021Cu);
      CHECK(D3DDDIERR_NOTAVAILABLE_VALUE == 0x8876086Au);
      CHECK(D3DDDIERR_INVALIDCALL_VALUE == 0x8876086Cu);
      CHECK(D3DDDIERR_DEVICEREMOVED_VALUE == 0x88760870u);
      CHECK(D3DDDIERR_PRIVILEGEDINSTRUCTION_VALUE == 0x88760871u);
      CHECK(D3DDDIERR_INVALIDINSTRUCTION_VALUE == 0x88760872u);
      CHECK(D3DDDIERR_INVALIDHANDLE_VALUE == 0x88760873u);
      CHECK(D3DDDIERR_INVALIDUSERBUFFER_VALUE == 0x88760879u);
      CHECK(D3DDDIERR_INCOMPATIBLEPRIVATEFORMAT_VALUE == 0x8876087Au);
      CHECK(D3DDDIERR_UNSUPPORTEDOVERLAY_VALUE == 0x8876087Bu);
      CHECK(D3DDDIERR_UNSUPPORTEDOVERLAYFORMAT_VALUE == 0x8876087Cu);
      CHECK(D3DDDIERR_UNSUPPORTEDCRYPTO_VALUE == 0x8876087Eu);
      CHECK(D3DDDIERR_APPLICATIONERROR_VALUE == 0x88760885u);
      CHECK(D3DDDIERR_OUTOFHWPROTECTEDMEMORY_VALUE == 0x88760887u);
      CHECK(D3DDDIERR_CANTEVICTPINNEDALLOCATION_VALUE == 0xC0262109u);
      CHECK(D3DDDIERR_CANTRENDERLOCKEDALLOCATION_VALUE == 0xC0262111u);
      CHECK(STATUS_DEVICE_REMOVED_VALUE == 0xC00002B6u);
      CHECK(D3DERR_DEVICELOST_VALUE == 0x88760868u);
      CHECK(D3DERR_DEVICENOTRESET_VALUE == 0x88760869u);
      CHECK(D3DERR_DEVICEHUNG_VALUE == 0x88760874u);
      CHECK(D3DERR_DRIVERINTERNALERROR_VALUE == 0x88760827u);
      CHECK(RESET_STATUS_NONE == 0u);
   }

   /* 2. ClassifyCallbackHr：SDK 的每个返回码各输入一遍。
    *    成功：符号位为 0 的都是成功（含 S_FALSE）；失败：其余按码分类。 */
   {
      /* 2a. 成功。 */
      CHECK(ClassifyCallbackHr(0x00000000u) == CALLBACK_OK); /* S_OK */
      CHECK(ClassifyCallbackHr(0x00000001u) == CALLBACK_OK); /* S_FALSE */
      CHECK(ClassifyCallbackHr(0x7FFFFFFFu) == CALLBACK_OK);

      /* 2b. 设备移除：DDI 码与内核码。 */
      CHECK(ClassifyCallbackHr(D3DDDIERR_DEVICEREMOVED_VALUE) ==
            CALLBACK_DEVICE_REMOVED);
      CHECK(ClassifyCallbackHr(STATUS_DEVICE_REMOVED_VALUE) ==
            CALLBACK_DEVICE_REMOVED);

      /* 2c. 可恢复的丢失：运行时给应用看的四个码。 */
      CHECK(ClassifyCallbackHr(D3DERR_DEVICELOST_VALUE) ==
            CALLBACK_DEVICE_LOST);
      CHECK(ClassifyCallbackHr(D3DERR_DEVICENOTRESET_VALUE) ==
            CALLBACK_DEVICE_LOST);
      CHECK(ClassifyCallbackHr(D3DERR_DEVICEHUNG_VALUE) ==
            CALLBACK_DEVICE_LOST);
      CHECK(ClassifyCallbackHr(D3DERR_DRIVERINTERNALERROR_VALUE) ==
            CALLBACK_DEVICE_LOST);

      /* 2d. 其余 D3DDDIERR_*：与设备状态无关的失败，不锁设备。 */
      const unsigned long other_ddi_errors[] = {
         D3DDDIERR_OUTOFVIDEOMEMORY_VALUE,
         D3DDDIERR_WASSTILLDRAWING_VALUE,
         D3DDDIERR_NOTAVAILABLE_VALUE,
         D3DDDIERR_INVALIDCALL_VALUE,
         D3DDDIERR_PRIVILEGEDINSTRUCTION_VALUE,
         D3DDDIERR_INVALIDINSTRUCTION_VALUE,
         D3DDDIERR_INVALIDHANDLE_VALUE,
         D3DDDIERR_CANTEVICTPINNEDALLOCATION_VALUE,
         D3DDDIERR_CANTRENDERLOCKEDALLOCATION_VALUE,
         D3DDDIERR_INVALIDUSERBUFFER_VALUE,
         D3DDDIERR_INCOMPATIBLEPRIVATEFORMAT_VALUE,
         D3DDDIERR_UNSUPPORTEDOVERLAY_VALUE,
         D3DDDIERR_UNSUPPORTEDOVERLAYFORMAT_VALUE,
         D3DDDIERR_UNSUPPORTEDCRYPTO_VALUE,
         D3DDDIERR_APPLICATIONERROR_VALUE,
         D3DDDIERR_OUTOFHWPROTECTEDMEMORY_VALUE,
      };
      for (unsigned i = 0; i < sizeof(other_ddi_errors) /
                                 sizeof(other_ddi_errors[0]); i++)
         CHECK(ClassifyCallbackHr(other_ddi_errors[i]) == CALLBACK_FAILED);

      /* 2e. 通用失败与枚举外：E_FAIL、E_INVALIDARG、E_OUTOFMEMORY、
       *     0xffffffff、0x80000000。 */
      CHECK(ClassifyCallbackHr(0x80004005u) == CALLBACK_FAILED); /* E_FAIL */
      CHECK(ClassifyCallbackHr(0x80070057u) == CALLBACK_FAILED);
      CHECK(ClassifyCallbackHr(0x8007000Eu) == CALLBACK_FAILED);
      CHECK(ClassifyCallbackHr(0xFFFFFFFFu) == CALLBACK_FAILED);
      CHECK(ClassifyCallbackHr(0x80000000u) == CALLBACK_FAILED);

      /* 2f. 日志用的名字。 */
      CHECK(CallbackResultName(CALLBACK_OK) != NULL);
      CHECK(CallbackResultName(CALLBACK_FAILED) != NULL);
      CHECK(CallbackResultName(CALLBACK_DEVICE_LOST) != NULL);
      CHECK(CallbackResultName(CALLBACK_DEVICE_REMOVED) != NULL);
   }

   /* 3. NextState：REMOVED 优先，LOST 次之，OK 清不掉已有状态。 */
   {
      const unsigned states[] = { DEVICE_OK, DEVICE_LOST, DEVICE_REMOVED };
      const unsigned expected[3][3] = {
         /* incoming: OK, LOST, REMOVED */
         { DEVICE_OK, DEVICE_LOST, DEVICE_REMOVED },      /* current OK */
         { DEVICE_LOST, DEVICE_LOST, DEVICE_REMOVED },    /* current LOST */
         { DEVICE_REMOVED, DEVICE_REMOVED, DEVICE_REMOVED }, /* REMOVED */
      };
      for (unsigned c = 0; c < 3; c++)
         for (unsigned i = 0; i < 3; i++)
            CHECK(NextState(states[c], states[i]) == expected[c][i]);
   }

   /* 4. StateForCallback：三种状态 × 各返回码 × 全屏标志。
    *    窗口帧的普通失败不改状态（窗口路径与加本判定之前相同）；全屏翻页
    *    的普通失败升级成 LOST；REMOVED 永不被降级。 */
   {
      /* 4a. 成功：任何状态都不变。 */
      const unsigned states[] = { DEVICE_OK, DEVICE_LOST, DEVICE_REMOVED };
      for (unsigned i = 0; i < 3; i++) {
         CHECK(StateForCallback(states[i], 0, false) == states[i]);
         CHECK(StateForCallback(states[i], 0, true) == states[i]);
         CHECK(StateForCallback(states[i], 0x00000001u, true) == states[i]);
      }

      /* 4b. 设备移除：任何状态都进 REMOVED。 */
      for (unsigned i = 0; i < 3; i++) {
         CHECK(StateForCallback(states[i], D3DDDIERR_DEVICEREMOVED_VALUE,
                                false) == DEVICE_REMOVED);
         CHECK(StateForCallback(states[i], STATUS_DEVICE_REMOVED_VALUE,
                                true) == DEVICE_REMOVED);
      }

      /* 4c. 丢失码：OK/LOST → LOST，REMOVED 保持。 */
      CHECK(StateForCallback(DEVICE_OK, D3DERR_DEVICELOST_VALUE, false) ==
            DEVICE_LOST);
      CHECK(StateForCallback(DEVICE_OK, D3DERR_DEVICENOTRESET_VALUE, true) ==
            DEVICE_LOST);
      CHECK(StateForCallback(DEVICE_OK, D3DERR_DEVICEHUNG_VALUE, false) ==
            DEVICE_LOST);
      CHECK(StateForCallback(DEVICE_OK, D3DERR_DRIVERINTERNALERROR_VALUE,
                             false) == DEVICE_LOST);
      CHECK(StateForCallback(DEVICE_LOST, D3DERR_DEVICELOST_VALUE, false) ==
            DEVICE_LOST);
      CHECK(StateForCallback(DEVICE_REMOVED, D3DERR_DEVICELOST_VALUE,
                             false) == DEVICE_REMOVED);

      /* 4d. 普通失败：窗口帧不改状态，全屏翻页升级成 LOST。 */
      CHECK(StateForCallback(DEVICE_OK, 0x80004005u, false) == DEVICE_OK);
      CHECK(StateForCallback(DEVICE_OK, 0x80004005u, true) == DEVICE_LOST);
      CHECK(StateForCallback(DEVICE_OK, D3DDDIERR_OUTOFVIDEOMEMORY_VALUE,
                             false) == DEVICE_OK);
      CHECK(StateForCallback(DEVICE_OK, D3DDDIERR_OUTOFVIDEOMEMORY_VALUE,
                             true) == DEVICE_LOST);
      CHECK(StateForCallback(DEVICE_LOST, 0x80004005u, false) == DEVICE_LOST);
      CHECK(StateForCallback(DEVICE_REMOVED, 0x80004005u, true) ==
            DEVICE_REMOVED);

      /* 4e. 每个普通失败码都传入一遍，全屏与窗口两条路各核一次。 */
      const unsigned long failures[] = {
         0x80004005u, 0x80070057u, 0x8007000Eu, 0xFFFFFFFFu,
         D3DDDIERR_OUTOFVIDEOMEMORY_VALUE,
         D3DDDIERR_WASSTILLDRAWING_VALUE,
         D3DDDIERR_NOTAVAILABLE_VALUE,
         D3DDDIERR_INVALIDCALL_VALUE,
         D3DDDIERR_INVALIDHANDLE_VALUE,
         D3DDDIERR_INCOMPATIBLEPRIVATEFORMAT_VALUE,
      };
      for (unsigned i = 0; i < sizeof(failures) / sizeof(failures[0]); i++) {
         CHECK(StateForCallback(DEVICE_OK, failures[i], false) == DEVICE_OK);
         CHECK(StateForCallback(DEVICE_OK, failures[i], true) == DEVICE_LOST);
         CHECK(StateForCallback(DEVICE_LOST, failures[i], true) == DEVICE_LOST);
         CHECK(StateForCallback(DEVICE_REMOVED, failures[i], false) ==
               DEVICE_REMOVED);
      }
   }

   /* 5. 运行时 Reset 重建：只清 LOST，不清 REMOVED。 */
   {
      CHECK(StateAfterResetRebuild(DEVICE_OK) == DEVICE_OK);
      CHECK(StateAfterResetRebuild(DEVICE_LOST) == DEVICE_OK);
      CHECK(StateAfterResetRebuild(DEVICE_REMOVED) == DEVICE_REMOVED);
      /* 清除后能把设备重新提交：再次进 LOST 仍从 OK 开始。 */
      CHECK(StateForCallback(StateAfterResetRebuild(DEVICE_LOST), 0x80004005u,
                             true) == DEVICE_LOST);
   }

   /* 6. 入口的返回码：LOST 与 REMOVED 都回 D3DDDIERR_DEVICEREMOVED
    *    (0x88760870)；allow_lost 的入口在 LOST 下回 S_OK。 */
   {
      CHECK(EntryResultHr(DEVICE_OK, false) == 0);
      CHECK(EntryResultHr(DEVICE_OK, true) == 0);
      CHECK(EntryResultHr(DEVICE_LOST, false) ==
            D3DDDIERR_DEVICEREMOVED_VALUE);
      CHECK(EntryResultHr(DEVICE_LOST, true) == 0);
      CHECK(EntryResultHr(DEVICE_REMOVED, false) ==
            D3DDDIERR_DEVICEREMOVED_VALUE);
      CHECK(EntryResultHr(DEVICE_REMOVED, true) ==
            D3DDDIERR_DEVICEREMOVED_VALUE);
      CHECK(EntryResultHr(DEVICE_REMOVED, true) == 0x88760870u);

      CHECK(EntryAllowed(DEVICE_OK, false));
      CHECK(EntryAllowed(DEVICE_LOST, true));
      CHECK(!EntryAllowed(DEVICE_LOST, false));
      CHECK(!EntryAllowed(DEVICE_REMOVED, true));
   }

   /* 7. 整卡复位状态：0 = 没复位；gallium 的三个复位原因
    *    (PIPE_GUILTY_CONTEXT_RESET 1、PIPE_INNOCENT_CONTEXT_RESET 2、
    *    PIPE_UNKNOWN_CONTEXT_RESET 3) 与枚举外值都按设备移除处理。 */
   {
      CHECK(!PipeResetIsRemoval(0));
      CHECK(PipeResetIsRemoval(1));
      CHECK(PipeResetIsRemoval(2));
      CHECK(PipeResetIsRemoval(3));
      CHECK(PipeResetIsRemoval(4));
      CHECK(PipeResetIsRemoval(0xFFFFFFFFu));

      /* 复位状态 → 状态机：按移除推进，LOST 也升成 REMOVED。 */
      for (unsigned i = 0; i < 3; i++) {
         const unsigned states[] = { DEVICE_OK, DEVICE_LOST, DEVICE_REMOVED };
         const unsigned next = PipeResetIsRemoval(1) ?
            NextState(states[i], DEVICE_REMOVED) : states[i];
         CHECK(next == DEVICE_REMOVED);
      }
   }

   /* 8. 状态名：日志行按它写英文状态。 */
   {
      CHECK(DeviceStateName(DEVICE_OK) != NULL);
      CHECK(DeviceStateName(DEVICE_LOST) != NULL);
      CHECK(DeviceStateName(DEVICE_REMOVED) != NULL);
      CHECK(DeviceStateName(DEVICE_OK)[0] == 'o');
      CHECK(DeviceStateName(DEVICE_LOST)[0] == 'l');
      CHECK(DeviceStateName(DEVICE_REMOVED)[0] == 'r');
   }

   /* 9. 开发板实测的应用侧返回码（d3d9probe -removed 整卡复位，两轮
    *    相同）：运行时认出移除后不再把调用送进驱动，按调用自己回码——查询与
    *    读回一族（ColorFill、Issue、GetData(D3DGETDATA_FLUSH)、
    *    GetRenderTargetData、Reset）回 D3DERR_INVALIDCALL（0x8876086c，
    *    shared/d3d9.h 的 D3DERR_INVALIDCALL），Present 与 CheckDeviceState 回
    *    D3DERR_DEVICEHUNG（0x88760874，shared/d3d9.h 的 D3DERR_DEVICEHUNG，按 OS 的复位原因
    *    分类），状态与对象类（SetRenderState、CreateTexture、GetRenderTarget、
    *    TestCooperativeLevel、BeginScene、Clear、EndScene）回 S_OK。这些码不
    *    从本驱动的入口产生（驱动的"设备已走"码只有 D3DDDIERR_DEVICEREMOVED
    *    0x88760870）；若经回调透传上来，分类不得把 INVALIDCALL 当移除锁死
    *    设备，HUNG 按可恢复丢失处理，REMOVED 不被降级。 */
   {
      CHECK(D3DDDIERR_INVALIDCALL_VALUE == 0x8876086Cu);
      CHECK(D3DERR_DEVICEHUNG_VALUE == 0x88760874u);
      CHECK(D3DDDIERR_DEVICEREMOVED_VALUE == 0x88760870u);

      CHECK(ClassifyCallbackHr(0x8876086Cu) == CALLBACK_FAILED);
      CHECK(ClassifyCallbackHr(0x88760874u) == CALLBACK_DEVICE_LOST);
      CHECK(ClassifyCallbackHr(0x00000000u) == CALLBACK_OK);

      CHECK(StateForCallback(DEVICE_OK, 0x8876086Cu, false) == DEVICE_OK);
      CHECK(StateForCallback(DEVICE_OK, 0x8876086Cu, true) == DEVICE_LOST);
      CHECK(StateForCallback(DEVICE_LOST, 0x8876086Cu, true) == DEVICE_LOST);
      CHECK(StateForCallback(DEVICE_OK, 0x88760874u, false) == DEVICE_LOST);
      CHECK(StateForCallback(DEVICE_REMOVED, 0x8876086Cu, false) ==
            DEVICE_REMOVED);
      CHECK(StateForCallback(DEVICE_REMOVED, 0x88760874u, false) ==
            DEVICE_REMOVED);
   }

   /* 10. 复位状态的来源细节（移除行的 cause 段）。开发板实测：TrackMania 的
    *     移除行是 detail=3（PIPE_UNKNOWN_CONTEXT_RESET），当时内核日志没有复位
    *     与页错误，状态由提交前 GPU 等待失败之后的读回被拒置上——来源
    *     "read-back-refused"，提交失败原因 "GPU wait before submit"，必须写成
    *     kernel=no。内核侧的四种来源写成 kernel=yes，其余用户态来源写成
    *     kernel=no，没记来源写 unknown；状态值 0～3 与枚举外值逐个取名。 */
   {
      char buf[192];

      CHECK(strcmp(ResetStatusName(0u), "none") == 0);
      CHECK(strcmp(ResetStatusName(1u), "guilty") == 0);
      CHECK(strcmp(ResetStatusName(2u), "innocent") == 0);
      CHECK(strcmp(ResetStatusName(3u), "unknown") == 0);
      CHECK(strcmp(ResetStatusName(4u), "out-of-range") == 0);
      CHECK(strcmp(ResetStatusName(0xFFFFFFFFu), "out-of-range") == 0);

      CHECK(ResetSourceIsKernel(NULL) == -1);
      CHECK(ResetSourceIsKernel("kernel-device-removed") == 1);
      CHECK(ResetSourceIsKernel("kernel-group-fatal-fault") == 1);
      CHECK(ResetSourceIsKernel("kernel-group-timedout") == 1);
      CHECK(ResetSourceIsKernel("kernel-fence-device-lost") == 1);
      CHECK(ResetSourceIsKernel("read-back-refused") == 0);
      CHECK(ResetSourceIsKernel("group-state-query-failed") == 0);
      CHECK(ResetSourceIsKernel("injected-group-loss") == 0);
      CHECK(ResetSourceIsKernel("") == 0);
      CHECK(ResetSourceIsKernel("kernel") == 0);

      FormatResetCause(buf, sizeof(buf), 3u, "read-back-refused",
                       "GPU wait before submit");
      CHECK(strcmp(buf, "status=unknown cause=read-back-refused kernel=no "
                        "last_submit_failure=\"GPU wait before submit\"") == 0);
      FormatResetCause(buf, sizeof(buf), 1u, "kernel-group-fatal-fault", NULL);
      CHECK(strcmp(buf, "status=guilty cause=kernel-group-fatal-fault "
                        "kernel=yes") == 0);
      FormatResetCause(buf, sizeof(buf), 3u, NULL, NULL);
      CHECK(strcmp(buf, "status=unknown cause=unrecorded kernel=unknown") == 0);

      /* 写不下时截断且有结尾 0；size 为 0 与 buf 为 NULL 时不写 */
      FormatResetCause(buf, 8, 3u, "read-back-refused", "GPU wait before submit");
      CHECK(strlen(buf) == 7u && strncmp(buf, "status=", 7) == 0);
      buf[0] = 'x';
      FormatResetCause(buf, 0, 3u, "read-back-refused", NULL);
      CHECK(buf[0] == 'x');
      FormatResetCause(NULL, 16, 3u, "read-back-refused", NULL);
   }

   if (g_failures) {
      fprintf(stderr, "d3d9lost_test: %d check(s) failed\n", g_failures);
      return 1;
   }
   printf("d3d9lost_test: PASS\n");
   return 0;
}
