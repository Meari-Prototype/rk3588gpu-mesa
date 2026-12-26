/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * PresentHwq_test.cpp --
 *    PresentHwq.h（打开硬件调度时 DXGI 呈现选哪个回调）的 PC 单测。
 *
 *    1. 接口门槛：DXGI 表末尾两个硬件队列呈现回调按接口版本能不能读。输入含
 *       开发板实测的三个接口值：缺省 WDDM 2.6 的 0x000b0027、D3D11.1 的
 *       0x000b000f、WDDM 1.3 的 0x000b0010；另加 10.x 的 0x000a0002、门槛两侧的
 *       0x000b0024～0x000b0026、0 与全 1。
 *    2. 选择：有无硬件队列记录 × DXGI 表两个回调指针的 4 种组合逐一核对。
 *       开发板实测的一组：打开硬件调度、组有队列记录（内核日志的建队列行），
 *       接口 0x000b0027；两个指针的取值未在开发板上打印，4 种都输入。
 *    3. 接口门槛与指针合起来的选择（日志里每一项的状态 0/1/2）。
 *    4. 带不带进度值、各个名字（日志用）。
 *    5. 路径说明行每台设备每条路只写一次。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host）。
 * 文档：D3D-PRES-BLT
 */

#include "PresentHwq.h"

#include <stdio.h>
#include <string.h>

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

namespace hwq = d3d10umd_present_hwq;

/* ---- 1. 接口门槛 ---------------------------------------------------------- */

static void
test_readable(void)
{
   /* 开发板实测的缺省接口（WDDM 2.6）：两项都能读 */
   CHECK(hwq::DxgiHwqCallbackReadable(0x000b0027u, true));
   CHECK(hwq::DxgiHwqCallbackReadable(0x000b0027u, false));
   /* 开发板实测的 D3D11.1 与 WDDM 1.3 接口、10.x 接口：都不能读 */
   CHECK(!hwq::DxgiHwqCallbackReadable(0x000b000fu, true));
   CHECK(!hwq::DxgiHwqCallbackReadable(0x000b000fu, false));
   CHECK(!hwq::DxgiHwqCallbackReadable(0x000b0010u, true));
   CHECK(!hwq::DxgiHwqCallbackReadable(0x000b0010u, false));
   CHECK(!hwq::DxgiHwqCallbackReadable(0x000a0002u, true));
   CHECK(!hwq::DxgiHwqCallbackReadable(0x000a0002u, false));
   /* 门槛两侧：2.3 都不能读；2.4 只有单队列入口；2.5 起两项都能读 */
   CHECK(!hwq::DxgiHwqCallbackReadable(0x000b0024u, true));
   CHECK(!hwq::DxgiHwqCallbackReadable(0x000b0024u, false));
   CHECK(!hwq::DxgiHwqCallbackReadable(0x000b0025u, true));
   CHECK(hwq::DxgiHwqCallbackReadable(0x000b0025u, false));
   CHECK(hwq::DxgiHwqCallbackReadable(0x000b0026u, true));
   CHECK(hwq::DxgiHwqCallbackReadable(0x000b0026u, false));
   /* 设备结构清零时接口为 0：都不能读；全 1 都能读 */
   CHECK(!hwq::DxgiHwqCallbackReadable(0u, true));
   CHECK(!hwq::DxgiHwqCallbackReadable(0u, false));
   CHECK(hwq::DxgiHwqCallbackReadable(0xffffffffu, true));
   CHECK(hwq::DxgiHwqCallbackReadable(0xffffffffu, false));
}

/* ---- 2. 选择 --------------------------------------------------------------- */

static hwq::Inputs
make_inputs(bool has_queue, unsigned bits)
{
   hwq::Inputs in;

   memset(&in, 0, sizeof in);
   in.has_hw_queue = has_queue;
   in.dxgi_submit_present = (bits & 1u) != 0;
   in.dxgi_submit_present_blt = (bits & 2u) != 0;
   return in;
}

/* 按文件头第二节的规则直接写出期望值，与被测函数分开推 */
static hwq::Callback
expected(bool has_queue, unsigned bits)
{
   if (!has_queue)
      return hwq::CB_PRESENT_CB;
   if (bits & 1u)
      return hwq::CB_DXGI_SUBMIT_PRESENT;
   if (bits & 2u)
      return hwq::CB_DXGI_SUBMIT_PRESENT_BLT;
   return hwq::CB_PRESENT_CB;
}

static void
test_select_all(void)
{
   for (unsigned q = 0; q < 2; q++) {
      for (unsigned bits = 0; bits < 4; bits++) {
         const hwq::Decision d = hwq::SelectPresentHwqCallback(make_inputs(q != 0, bits));
         const hwq::Callback want = expected(q != 0, bits);

         CHECK(d.callback == want);
         if (q == 0)
            CHECK(d.reason == hwq::REASON_NO_HW_QUEUE);
         else if (want == hwq::CB_PRESENT_CB)
            CHECK(d.reason == hwq::REASON_CALLBACKS_NULL);
         else
            CHECK(d.reason == hwq::REASON_SELECTED);
      }
   }
}

/* ---- 3. 接口门槛与指针合起来 ------------------------------------------------ */

/* 与 DxgiFns.cpp 的 PresentHwqCb 同一种拼法：接口低于门槛的一项不读 */
static hwq::Callback
pick(unsigned iface, bool has_queue, bool bcast_non_null, bool blt_non_null)
{
   hwq::Inputs in;

   memset(&in, 0, sizeof in);
   in.has_hw_queue = has_queue;
   in.dxgi_submit_present = hwq::DxgiHwqCallbackReadable(iface, true) && bcast_non_null;
   in.dxgi_submit_present_blt = hwq::DxgiHwqCallbackReadable(iface, false) && blt_non_null;
   return hwq::SelectPresentHwqCallback(in).callback;
}

static void
test_select_board(void)
{
   /* 开发板实测：打开硬件调度、组有队列记录，接口 0x000b0027。广播一项先选、
    * 单队列一项次选，都不可用时 pfnPresentCb */
   CHECK(pick(0x000b0027u, true, true, true) == hwq::CB_DXGI_SUBMIT_PRESENT);
   CHECK(pick(0x000b0027u, true, false, true) == hwq::CB_DXGI_SUBMIT_PRESENT_BLT);
   CHECK(pick(0x000b0027u, true, true, false) == hwq::CB_DXGI_SUBMIT_PRESENT);
   CHECK(pick(0x000b0027u, true, false, false) == hwq::CB_PRESENT_CB);
   /* 门槛：2.5 两项都读；2.4 只读单队列一项；2.3 与 11.1、10.x 都不读 */
   CHECK(pick(0x000b0026u, true, true, true) == hwq::CB_DXGI_SUBMIT_PRESENT);
   CHECK(pick(0x000b0025u, true, true, true) == hwq::CB_DXGI_SUBMIT_PRESENT_BLT);
   CHECK(pick(0x000b0024u, true, true, true) == hwq::CB_PRESENT_CB);
   CHECK(pick(0x000b000fu, true, true, true) == hwq::CB_PRESENT_CB);
   CHECK(pick(0x000a0002u, true, true, true) == hwq::CB_PRESENT_CB);
   /* 不打开硬件调度（组没有队列记录）：指针怎样都回 pfnPresentCb */
   for (unsigned bits = 0; bits < 4; bits++)
      CHECK(pick(0x000b0027u, false, (bits & 1u) != 0, (bits & 2u) != 0) ==
            hwq::CB_PRESENT_CB);

   /* 日志里每一项的状态：0 = NULL，1 = 非 NULL，2 = 接口低于门槛、不读 */
   CHECK(hwq::CallbackState(hwq::DxgiHwqCallbackReadable(0x000b0027u, true), true) == 1u);
   CHECK(hwq::CallbackState(hwq::DxgiHwqCallbackReadable(0x000b0027u, true), false) == 0u);
   CHECK(hwq::CallbackState(hwq::DxgiHwqCallbackReadable(0x000b0025u, true), true) == 2u);
   CHECK(hwq::CallbackState(hwq::DxgiHwqCallbackReadable(0x000b0025u, false), true) == 1u);
}

/* ---- 4. 属性与名字 ---------------------------------------------------------- */

static void
test_properties(void)
{
   CHECK(!hwq::CallbackTakesProgress(hwq::CB_PRESENT_CB));
   CHECK(!hwq::CallbackTakesProgress(hwq::CB_DXGI_SUBMIT_PRESENT));
   CHECK(hwq::CallbackTakesProgress(hwq::CB_DXGI_SUBMIT_PRESENT_BLT));

   CHECK(strcmp(hwq::CallbackName(hwq::CB_PRESENT_CB), "PresentCb") == 0);
   CHECK(strcmp(hwq::CallbackName(hwq::CB_DXGI_SUBMIT_PRESENT),
                "dxgi.SubmitPresentToHwQueue") == 0);
   CHECK(strcmp(hwq::CallbackName(hwq::CB_DXGI_SUBMIT_PRESENT_BLT),
                "dxgi.SubmitPresentBltToHwQueue") == 0);
   CHECK(strcmp(hwq::CallbackName((hwq::Callback)99), "?") == 0);

   CHECK(strcmp(hwq::PathName(hwq::PATH_FLIP), "flip") == 0);
   CHECK(strcmp(hwq::PathName(hwq::PATH_BLT), "blt") == 0);
   CHECK(strcmp(hwq::PathName(hwq::PATH_COMPOSE), "comp") == 0);
   CHECK(strcmp(hwq::PathName(hwq::PATH_COUNT), "?") == 0);

   CHECK(strcmp(hwq::ReasonName(hwq::REASON_SELECTED), "?") != 0);
   CHECK(strcmp(hwq::ReasonName(hwq::REASON_NO_HW_QUEUE), "?") != 0);
   CHECK(strcmp(hwq::ReasonName(hwq::REASON_CALLBACKS_NULL), "?") != 0);
   CHECK(strcmp(hwq::ReasonName((hwq::Reason)99), "?") == 0);
}

/* ---- 5. 路径说明行的频次 ------------------------------------------------------ */

static void
test_path_log(void)
{
   unsigned dev_a = 0, dev_b = 0;

   /* 设备 A：每条路第一次写，第二次起不写 */
   CHECK(hwq::PathLogDue(&dev_a, hwq::PATH_BLT));
   CHECK(!hwq::PathLogDue(&dev_a, hwq::PATH_BLT));
   CHECK(hwq::PathLogDue(&dev_a, hwq::PATH_FLIP));
   CHECK(hwq::PathLogDue(&dev_a, hwq::PATH_COMPOSE));
   for (unsigned i = 0; i < 1000; i++) {
      CHECK(!hwq::PathLogDue(&dev_a, hwq::PATH_BLT));
      CHECK(!hwq::PathLogDue(&dev_a, hwq::PATH_FLIP));
      CHECK(!hwq::PathLogDue(&dev_a, hwq::PATH_COMPOSE));
   }
   CHECK(dev_a == 7u);
   /* 设备 B 与 A 互不影响（设备结构清零时位图为 0） */
   CHECK(hwq::PathLogDue(&dev_b, hwq::PATH_BLT));
   CHECK(dev_b == 2u);
}

int
main(void)
{
   test_readable();
   test_select_all();
   test_select_board();
   test_properties();
   test_path_log();

   if (g_failures) {
      fprintf(stderr, "d3d10umd_present_hwq: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("d3d10umd_present_hwq: all passed\n");
   return 0;
}
