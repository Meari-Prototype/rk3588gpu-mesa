/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 后台编译排队与模式设置 DDI 入口的单测（meson test，套件 d3d12-load）：
 *   1. 填表与初始值：设备核心表下标 114 装入 d3d12_bgp_set_mode；建设备后模式为
 *      ALLOWED(0)、动作为 KEEP_ALL(0)、计数全 0，并写回调指针状态行。
 *   2. 模式与动作组合：4x4 组合各写一行且 pbFurtherMeasurementsDesired 置 FALSE；
 *      详细档关时再设同组不再写，开详档时每次都写。
 *   3. 空指针与无效值：设备句柄为空不写出参；出参指针为空写一次原因后仍生效；
 *      模式或动作越界各写一行带取值的原因且状态不变。
 *   4. 禁用模式退回即时执行：DISABLE_BACKGROUND_WORK / DISABLE_ALL_PROFILING 下
 *      提交返回 RUN_INLINE 且不调运行时排队回调；切回允许模式恢复排队，提交
 *      动作（COMMIT_RESULTS 等）不阻断排队。
 *   5. 缺省 RUN_NOW：提交返回 QUEUED，clone/run/drop 各 1 且未归还控制块归零。
 *   6. DEFER 档：排队后逐条按 FIFO 执行或全部取消；至少 260 项队列不丢项。
 *   7. CANCEL_NOW：排队回调同步取消时返回 RUN_INLINE，计数 cancelled 与
 *      cancelled while queuing 各 1，销毁汇总差值为 0，未归还归零。
 *   8. FAIL 档：排队回调返回失败码时退回 RUN_INLINE，错误行含返回码且仅写一次，
 *      副本释放、队列计数回退、未归还归零。
 *   9. 空回调、RK_D3D12_BGP=0 开关与分配失败：分别计入对应分类并退回即时执行。
 *  10. THREAD 档：Win32 后台线程严格 FIFO 执行与排空；4 线程并发提交 400 项无竞态。
 *  11. 销毁设备仍余未收尾项：汇总行写出 queued/ran/cancelled，第二行写出差值，
 *      不等待也不释放；随后人工取消后未归还归零。
 *  12. 假运行时着色器缓存动态扩容（>= 64 条缓存项 / >= 128 条调用记录）核对。
 */
// 文档：D12-LOAD-BGP

#include "d3d12_background.h"

#include "d3d12_caps.h"
#include "d3d12_ddi_stubs.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "util/u_atomic.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

static char sink_buf[128 * 1024];
static size_t sink_len;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
}

static void
sink_reset(void)
{
   sink_len = 0;
   sink_buf[0] = '\0';
   d3d12_log_reset_for_test();
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int n = 0;
   size_t len = strlen(sub);

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += len;
   }
   return n;
}

static void
env_save_and_set(const char *name, const char *val, char *saved,
                 size_t saved_sz, int *had_saved)
{
   DWORD n = GetEnvironmentVariableA(name, saved, (DWORD)saved_sz);

   *had_saved = (n > 0 && n < (DWORD)saved_sz) ? 1 : 0;
   SetEnvironmentVariableA(name, val);
}

static void
env_restore(const char *name, const char *saved, int had_saved)
{
   SetEnvironmentVariableA(name, had_saved ? saved : NULL);
}

static struct d3d12_device *
test_device_create(struct d3d12_fake_rt *rt)
{
   struct d3d12_device *dev;
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter;

   dev = (struct d3d12_device *)calloc(1, sizeof(*dev));
   CHECK(dev != NULL);
   if (!dev)
      return NULL;

   memset(&hAdapter, 0, sizeof(hAdapter));
   hAdapter.pDrvPrivate = (void *)0x55667788;
   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = rt;
   args.Interface = 0x000C0050;
   args.Version = 0x006E0000;
   args.pKTCallbacks = &rt->kt_cbs;
   args.hDrvDevice.pDrvPrivate = dev;
   args.p12UMCallbacks_0062 = &rt->um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   return dev;
}

static void
test_device_destroy(struct d3d12_device *dev)
{
   D3D12DDI_HDEVICE hDevice;

   if (!dev)
      return;
   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = dev;
   d3d12_device_destroy(hDevice);
   free(dev);
}

static void
fill_device_core_table(struct d3d12_fake_rt *rt,
                       D3D12DDI_DEVICE_FUNCS_CORE_0109 *core_out)
{
   D3D12DDIARG_OPENADAPTER open_args;
   D3D12DDI_HRTTABLE hrt;
   HRESULT hr;

   hr = d3d12_fake_rt_open(rt, &open_args);
   CHECK(hr == S_OK);
   memset(core_out, 0, sizeof(*core_out));
   if (hr != S_OK)
      return;
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)0x100;
   CHECK(rt->funcs.pfnFillDDITable(open_args.hAdapter,
                                   D3D12DDI_TABLE_TYPE_DEVICE_CORE, core_out,
                                   sizeof(*core_out), 0, hrt) == S_OK);
   CHECK(rt->funcs.pfnCloseAdapter(open_args.hAdapter) == S_OK);
}

/* ---- 工作项生命周期与次序记录器 -------------------------------------------- */

#define TRACK_MAX_ITEMS 512

struct bgp_track {
   int32_t clones;
   int32_t runs;
   int32_t drops;
   int32_t live_copies;
   int32_t inline_runs;
   int32_t order_pos;
   int32_t order[TRACK_MAX_ITEMS];
   int32_t seen[TRACK_MAX_ITEMS];
   int32_t bad_dev;
   int32_t bad_orig_alias;
   int32_t bad_copy_magic;
   struct d3d12_device *expected_dev;
};

#define PAYLOAD_MAGIC 0x5A112233u
#define COPY_MAGIC 0x6B223344u

struct bgp_payload {
   uint32_t magic;
   struct bgp_track *track;
   int id;
   int fail_clone;
};

struct bgp_copy_hdr {
   uint32_t magic;
   int id;
   struct bgp_track *track;
   struct bgp_payload *orig;
};

/* 假工作项副本固定占 64 字节，按结构大小校验不随指针位宽变化。 */
struct bgp_copy {
   struct bgp_copy_hdr hdr;
   uint8_t payload[64u - sizeof(struct bgp_copy_hdr)];
};

_Static_assert(sizeof(struct bgp_copy) == 64u, "bgp_copy must be 64 bytes");

static void *
track_clone(void *payload)
{
   struct bgp_payload *src = (struct bgp_payload *)payload;
   struct bgp_copy *copy;

   p_atomic_inc(&src->track->clones);
   if (src->fail_clone)
      return NULL;

   copy = (struct bgp_copy *)malloc(sizeof(*copy));
   if (!copy)
      return NULL;
   memset(copy, 0, sizeof(*copy));
   copy->hdr.magic = COPY_MAGIC;
   copy->hdr.id = src->id;
   copy->hdr.track = src->track;
   copy->hdr.orig = src;
   p_atomic_inc(&src->track->live_copies);
   return copy;
}

static void
track_run(struct d3d12_device *dev, void *copy_ptr)
{
   struct bgp_copy *copy = (struct bgp_copy *)copy_ptr;
   struct bgp_track *t = copy->hdr.track;
   int32_t pos;

   if (copy->hdr.magic != COPY_MAGIC)
      p_atomic_inc(&t->bad_copy_magic);
   if (copy_ptr == (void *)copy->hdr.orig)
      p_atomic_inc(&t->bad_orig_alias);
   if (dev != t->expected_dev)
      p_atomic_inc(&t->bad_dev);

   pos = p_atomic_inc_return(&t->order_pos) - 1;
   if (pos >= 0 && pos < TRACK_MAX_ITEMS)
      t->order[pos] = copy->hdr.id;
   if (copy->hdr.id >= 0 && copy->hdr.id < TRACK_MAX_ITEMS)
      p_atomic_inc(&t->seen[copy->hdr.id]);
   p_atomic_inc(&t->runs);
}

static void
track_drop(void *copy_ptr)
{
   struct bgp_copy *copy = (struct bgp_copy *)copy_ptr;
   struct bgp_track *t = copy->hdr.track;

   if (copy->hdr.magic != COPY_MAGIC)
      p_atomic_inc(&t->bad_copy_magic);
   copy->hdr.magic = 0xDEADBEEFu;
   p_atomic_inc(&t->drops);
   p_atomic_dec(&t->live_copies);
   free(copy);
}

static const struct d3d12_bgp_ops track_ops = {
   .clone = track_clone,
   .run = track_run,
   .drop = track_drop,
};

static enum d3d12_bgp_submit_result
submit_tracked(struct d3d12_device *dev, struct bgp_track *t, int id,
               int fail_clone)
{
   struct bgp_payload orig;
   enum d3d12_bgp_submit_result res;

   orig.magic = PAYLOAD_MAGIC;
   orig.track = t;
   orig.id = id;
   orig.fail_clone = fail_clone;

   res = d3d12_bgp_submit(dev, &track_ops, &orig);
   if (res == D3D12_BGP_RUN_INLINE) {
      CHECK(orig.magic == PAYLOAD_MAGIC);
      p_atomic_inc(&t->inline_runs);
   }
   return res;
}

/* ---- 1. 填表、槽位偏移与初始值 -------------------------------------------- */

static void
case_table_and_init(void)
{
   struct d3d12_fake_rt rt;
   D3D12DDI_DEVICE_FUNCS_CORE_0109 core;
   D3D12DDI_DEVICE_FUNCS_CORE_0109 stub_core;
   struct d3d12_device *dev;

   d3d12_fake_rt_init(&rt);
   sink_reset();
   fill_device_core_table(&rt, &core);
   d3d12_ddi_stubs_device_core(&stub_core);

   CHECK(offsetof(D3D12DDI_DEVICE_FUNCS_CORE_0109,
                  pfnSetBackgroundProcessingMode) ==
         114u * sizeof(void *));
   CHECK(core.pfnSetBackgroundProcessingMode !=
         stub_core.pfnSetBackgroundProcessingMode);
   CHECK(core.pfnSetBackgroundProcessingMode == d3d12_bgp_set_mode);

   sink_reset();
   dev = test_device_create(&rt);
   CHECK(dev != NULL);
   CHECK(p_atomic_read(&dev->bgp.mode) ==
         (int32_t)D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOWED);
   CHECK(p_atomic_read(&dev->bgp.action) ==
         (int32_t)D3D12DDI_MEASUREMENTS_ACTION_0062_KEEP_ALL);
   CHECK(p_atomic_read(&dev->bgp.queued) == 0);
   CHECK(p_atomic_read(&dev->bgp.ran) == 0);
   CHECK(p_atomic_read(&dev->bgp.cancelled) == 0);
   CHECK(p_atomic_read(&dev->bgp.inline_total) == 0);
   CHECK(sink_contains("pfnQueueBackgroundProcessingWorkCb="));

   test_device_destroy(dev);
   CHECK(sink_contains("background work: queued 0, ran 0, cancelled 0, "
                       "inline 0 (switch 0, no callback 0, disabled mode 0, "
                       "no memory 0, queue failed 0, cancelled while queuing 0)"));
   CHECK(!sink_contains("incomplete background work items"));
   CHECK(d3d12_bgp_live_items_for_test() == 0);
   d3d12_fake_rt_cleanup(&rt);
}

/* ---- 2. 模式与动作组合 + 详细开关行为 -------------------------------------- */

static void
case_set_mode_combinations(void)
{
   static const char *const mode_names[4] = {
      "ALLOWED",
      "ALLOW_INTRUSIVE_MEASUREMENTS",
      "DISABLE_BACKGROUND_WORK",
      "DISABLE_ALL_PROFILING",
   };
   static const char *const action_names[4] = {
      "KEEP_ALL",
      "COMMIT_RESULTS",
      "COMMIT_RESULTS_HIGH_PRIORITY",
      "DISCARD_PREVIOUS",
   };
   struct d3d12_fake_rt rt;
   D3D12DDI_DEVICE_FUNCS_CORE_0109 core;
   struct d3d12_device *dev;
   D3D12DDI_HDEVICE hdev;
   char saved_verbose[32];
   int had_verbose = 0;
   unsigned m, a;

   env_save_and_set("RK_D3D12_VERBOSE", NULL, saved_verbose,
                    sizeof(saved_verbose), &had_verbose);
   d3d12_fake_rt_init(&rt);
   fill_device_core_table(&rt, &core);
   dev = test_device_create(&rt);
   memset(&hdev, 0, sizeof(hdev));
   hdev.pDrvPrivate = dev;

   /* 缺省详档关闭：4x4 组合各写一行关键行；再重复设同一组不再写。 */
   sink_reset();
   for (m = 0; m < 4; m++) {
      for (a = 0; a < 4; a++) {
         BOOL further = TRUE;
         char expected[192];

         core.pfnSetBackgroundProcessingMode(
            hdev, (D3D12DDI_BACKGROUND_PROCESSING_MODE_0062)m,
            (D3D12DDI_MEASUREMENTS_ACTION_0062)a, &further);
         CHECK(further == FALSE);
         CHECK(p_atomic_read(&dev->bgp.mode) == (int32_t)m);
         CHECK(p_atomic_read(&dev->bgp.action) == (int32_t)a);
         snprintf(expected, sizeof(expected),
                  " K pfnSetBackgroundProcessingMode: device %p mode %s(%u) "
                  "action %s(%u), further measurements desired = FALSE\n",
                  (void *)dev, mode_names[m], m, action_names[a], a);
         CHECK(sink_contains(expected));
      }
   }
   CHECK(sink_count(" K pfnSetBackgroundProcessingMode: device ") == 16);
   CHECK(sink_count(" V pfnSetBackgroundProcessingMode: device ") == 0);
   CHECK(sink_count("pfnSetBackgroundProcessingMode: device ") == 16);

   for (m = 0; m < 4; m++) {
      for (a = 0; a < 4; a++) {
         BOOL further = TRUE;

         core.pfnSetBackgroundProcessingMode(
            hdev, (D3D12DDI_BACKGROUND_PROCESSING_MODE_0062)m,
            (D3D12DDI_MEASUREMENTS_ACTION_0062)a, &further);
         CHECK(further == FALSE);
      }
   }
   CHECK(sink_count(" K pfnSetBackgroundProcessingMode: device ") == 16);
   CHECK(sink_count(" V pfnSetBackgroundProcessingMode: device ") == 0);
   CHECK(sink_count("pfnSetBackgroundProcessingMode: device ") == 16);

   /* 打开详档：第一遍写关键行，其后每次同组都写详细行。 */
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1");
   sink_reset();
   (void)d3d12_log_verbose_enabled();
   {
      BOOL further = TRUE;
      char expected_k[192];
      char expected_v[192];

      snprintf(expected_k, sizeof(expected_k),
               " K pfnSetBackgroundProcessingMode: device %p mode ALLOWED(0) "
               "action COMMIT_RESULTS(1), further measurements desired = FALSE\n",
               (void *)dev);
      snprintf(expected_v, sizeof(expected_v),
               " V pfnSetBackgroundProcessingMode: device %p mode ALLOWED(0) "
               "action COMMIT_RESULTS(1), further measurements desired = FALSE\n",
               (void *)dev);

      core.pfnSetBackgroundProcessingMode(
         hdev, D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOWED,
         D3D12DDI_MEASUREMENTS_ACTION_0062_COMMIT_RESULTS, &further);
      CHECK(further == FALSE);
      further = TRUE;
      core.pfnSetBackgroundProcessingMode(
         hdev, D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOWED,
         D3D12DDI_MEASUREMENTS_ACTION_0062_COMMIT_RESULTS, &further);
      CHECK(further == FALSE);
      further = TRUE;
      core.pfnSetBackgroundProcessingMode(
         hdev, D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOWED,
         D3D12DDI_MEASUREMENTS_ACTION_0062_COMMIT_RESULTS, &further);
      CHECK(further == FALSE);
      CHECK(sink_count(expected_k) == 1);
      CHECK(sink_count(expected_v) == 2);
   }
   CHECK(sink_count("pfnSetBackgroundProcessingMode: device ") == 3);

   env_restore("RK_D3D12_VERBOSE", saved_verbose, had_verbose);
   test_device_destroy(dev);
   d3d12_fake_rt_cleanup(&rt);
}

/* ---- 3. 空指针与无效参数校验 ---------------------------------------------- */

static void
case_set_mode_validation(void)
{
   struct d3d12_fake_rt rt;
   D3D12DDI_DEVICE_FUNCS_CORE_0109 core;
   struct d3d12_device *dev;
   D3D12DDI_HDEVICE hdev, hnull;
   BOOL further;
   char expected[192];

   d3d12_fake_rt_init(&rt);
   fill_device_core_table(&rt, &core);
   dev = test_device_create(&rt);
   memset(&hdev, 0, sizeof(hdev));
   hdev.pDrvPrivate = dev;
   memset(&hnull, 0, sizeof(hnull));

   sink_reset();

   /* 1) 设备句柄为空：写出一次原因，不改写 *pbFurtherMeasurementsDesired。 */
   further = TRUE;
   core.pfnSetBackgroundProcessingMode(
      hnull, D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOWED,
      D3D12DDI_MEASUREMENTS_ACTION_0062_KEEP_ALL, &further);
   CHECK(further == TRUE);
   core.pfnSetBackgroundProcessingMode(
      hnull, D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOWED,
      D3D12DDI_MEASUREMENTS_ACTION_0062_KEEP_ALL, &further);
   CHECK(sink_count("pfnSetBackgroundProcessingMode: invalid argument: "
                    "device NULL, ignored") == 1);

   /* 2) pbFurtherMeasurementsDesired 为空：首次写一次原因，模式与动作仍然更新。 */
   core.pfnSetBackgroundProcessingMode(
      hdev,
      D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOW_INTRUSIVE_MEASUREMENTS,
      D3D12DDI_MEASUREMENTS_ACTION_0062_COMMIT_RESULTS, NULL);
   CHECK(p_atomic_read(&dev->bgp.mode) ==
         (int32_t)
            D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOW_INTRUSIVE_MEASUREMENTS);
   CHECK(p_atomic_read(&dev->bgp.action) ==
         (int32_t)D3D12DDI_MEASUREMENTS_ACTION_0062_COMMIT_RESULTS);
   core.pfnSetBackgroundProcessingMode(
      hdev, D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOWED,
      D3D12DDI_MEASUREMENTS_ACTION_0062_KEEP_ALL, NULL);
   snprintf(expected, sizeof(expected),
            "pfnSetBackgroundProcessingMode: invalid argument: device %p "
            "pbFurtherMeasurementsDesired=NULL, continuing",
            (void *)dev);
   CHECK(sink_count(expected) == 1);
   CHECK(p_atomic_read(&dev->bgp.mode) ==
         (int32_t)D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOWED);
   CHECK(p_atomic_read(&dev->bgp.action) ==
         (int32_t)D3D12DDI_MEASUREMENTS_ACTION_0062_KEEP_ALL);

   /* 3) 先显式设为 (1, 3)，再测试 Mode 与 MeasurementsAction 越界：
    *    每次越界调用后出参仍写 FALSE，状态仍保持为 (1, 3)，同一原因只写一次。 */
   further = TRUE;
   core.pfnSetBackgroundProcessingMode(
      hdev,
      D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOW_INTRUSIVE_MEASUREMENTS,
      D3D12DDI_MEASUREMENTS_ACTION_0062_DISCARD_PREVIOUS, &further);
   CHECK(further == FALSE);
   CHECK(p_atomic_read(&dev->bgp.mode) ==
         (int32_t)
            D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOW_INTRUSIVE_MEASUREMENTS);
   CHECK(p_atomic_read(&dev->bgp.action) ==
         (int32_t)D3D12DDI_MEASUREMENTS_ACTION_0062_DISCARD_PREVIOUS);

   further = TRUE;
   core.pfnSetBackgroundProcessingMode(
      hdev, (D3D12DDI_BACKGROUND_PROCESSING_MODE_0062)4,
      D3D12DDI_MEASUREMENTS_ACTION_0062_KEEP_ALL, &further);
   CHECK(further == FALSE);
   CHECK(p_atomic_read(&dev->bgp.mode) == 1);
   CHECK(p_atomic_read(&dev->bgp.action) == 3);
   snprintf(expected, sizeof(expected),
            "pfnSetBackgroundProcessingMode: invalid argument: device %p "
            "Mode=4 (expected 0..3), mode unchanged",
            (void *)dev);
   CHECK(sink_count(expected) == 1);
   further = TRUE;
   core.pfnSetBackgroundProcessingMode(
      hdev, (D3D12DDI_BACKGROUND_PROCESSING_MODE_0062)4,
      D3D12DDI_MEASUREMENTS_ACTION_0062_KEEP_ALL, &further);
   CHECK(further == FALSE);
   CHECK(p_atomic_read(&dev->bgp.mode) == 1);
   CHECK(p_atomic_read(&dev->bgp.action) == 3);
   CHECK(sink_count(expected) == 1);

   further = TRUE;
   core.pfnSetBackgroundProcessingMode(
      hdev, (D3D12DDI_BACKGROUND_PROCESSING_MODE_0062)0x80000000u,
      D3D12DDI_MEASUREMENTS_ACTION_0062_KEEP_ALL, &further);
   CHECK(further == FALSE);
   CHECK(p_atomic_read(&dev->bgp.mode) == 1);
   CHECK(p_atomic_read(&dev->bgp.action) == 3);
   snprintf(expected, sizeof(expected),
            "pfnSetBackgroundProcessingMode: invalid argument: device %p "
            "Mode=2147483648 (expected 0..3), mode unchanged",
            (void *)dev);
   CHECK(sink_count(expected) == 1);

   further = TRUE;
   core.pfnSetBackgroundProcessingMode(
      hdev, (D3D12DDI_BACKGROUND_PROCESSING_MODE_0062)0xFFFFFFFFu,
      D3D12DDI_MEASUREMENTS_ACTION_0062_KEEP_ALL, &further);
   CHECK(further == FALSE);
   CHECK(p_atomic_read(&dev->bgp.mode) == 1);
   CHECK(p_atomic_read(&dev->bgp.action) == 3);
   snprintf(expected, sizeof(expected),
            "pfnSetBackgroundProcessingMode: invalid argument: device %p "
            "Mode=4294967295 (expected 0..3), mode unchanged",
            (void *)dev);
   CHECK(sink_count(expected) == 1);

   /* 4) MeasurementsAction 越界：写出取值，出参置 FALSE，状态仍保持为 (1, 3)。 */
   further = TRUE;
   core.pfnSetBackgroundProcessingMode(
      hdev, D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOWED,
      (D3D12DDI_MEASUREMENTS_ACTION_0062)4, &further);
   CHECK(further == FALSE);
   CHECK(p_atomic_read(&dev->bgp.mode) == 1);
   CHECK(p_atomic_read(&dev->bgp.action) == 3);
   snprintf(expected, sizeof(expected),
            "pfnSetBackgroundProcessingMode: invalid argument: device %p "
            "MeasurementsAction=4 (expected 0..3), action unchanged",
            (void *)dev);
   CHECK(sink_count(expected) == 1);
   further = TRUE;
   core.pfnSetBackgroundProcessingMode(
      hdev, D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOWED,
      (D3D12DDI_MEASUREMENTS_ACTION_0062)4, &further);
   CHECK(further == FALSE);
   CHECK(p_atomic_read(&dev->bgp.mode) == 1);
   CHECK(p_atomic_read(&dev->bgp.action) == 3);
   CHECK(sink_count(expected) == 1);

   test_device_destroy(dev);
   d3d12_fake_rt_cleanup(&rt);
}

/* ---- 4 & 5. 模式切换与 RUN_NOW --------------------------------------------- */

static void
case_mode_switch_and_run_now(void)
{
   struct d3d12_fake_rt rt;
   D3D12DDI_DEVICE_FUNCS_CORE_0109 core;
   struct d3d12_device *dev;
   D3D12DDI_HDEVICE hdev;
   struct bgp_track track;
   const struct d3d12_fake_rt_bgp_queue_call *qcall;
   int32_t clones_before;
   BOOL further = TRUE;

   d3d12_fake_rt_init(&rt);
   fill_device_core_table(&rt, &core);
   dev = test_device_create(&rt);
   memset(&hdev, 0, sizeof(hdev));
   hdev.pDrvPrivate = dev;
   d3d12_fake_rt_reset_records(&rt);

   /* 缺省模式 0、RUN_NOW：提交 1 次。 */
   memset(&track, 0, sizeof(track));
   track.expected_dev = dev;
   CHECK(submit_tracked(dev, &track, 0, 0) == D3D12_BGP_QUEUED);
   CHECK(track.clones == 1 && track.runs == 1 && track.drops == 1 &&
         track.live_copies == 0 && track.inline_runs == 0);
   CHECK(track.bad_dev == 0 && track.bad_orig_alias == 0 &&
         track.bad_copy_magic == 0);
   CHECK(d3d12_fake_rt_device_calls(&rt) == 1);
   CHECK(d3d12_fake_rt_bgp_queue_count(&rt) == 1);
   qcall = d3d12_fake_rt_bgp_queue_call(&rt, 0);
   CHECK(qcall != NULL);
   if (qcall != NULL) {
      CHECK(qcall->h_rt_device == &rt);
      CHECK(qcall->has_cancel != 0);
      CHECK(qcall->hr == S_OK);
   }
   CHECK(p_atomic_read(&dev->bgp.queued) == 1);
   CHECK(p_atomic_read(&dev->bgp.ran) == 1);
   CHECK(p_atomic_read(&dev->bgp.cancelled) == 0);
   CHECK(p_atomic_read(&dev->bgp.inline_total) == 0);
   CHECK(d3d12_bgp_live_items_for_test() == 0);

   /* 模式 2、模式 3 禁用模式提交：清零记录后连续提交两次，均退回 RUN_INLINE，
    * 不调 clone 与排队回调，inline_disabled_mode 为 2。 */
   d3d12_fake_rt_reset_records(&rt);
   clones_before = track.clones;
   core.pfnSetBackgroundProcessingMode(
      hdev, D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_DISABLE_BACKGROUND_WORK,
      D3D12DDI_MEASUREMENTS_ACTION_0062_KEEP_ALL, &further);
   CHECK(submit_tracked(dev, &track, 1, 0) == D3D12_BGP_RUN_INLINE);
   core.pfnSetBackgroundProcessingMode(
      hdev, D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_DISABLE_ALL_PROFILING,
      D3D12DDI_MEASUREMENTS_ACTION_0062_COMMIT_RESULTS_HIGH_PRIORITY, &further);
   CHECK(submit_tracked(dev, &track, 2, 0) == D3D12_BGP_RUN_INLINE);
   CHECK(track.clones == clones_before);
   CHECK(track.runs == 1 && track.drops == 1 && track.live_copies == 0 &&
         track.inline_runs == 2);
   CHECK(d3d12_fake_rt_bgp_queue_count(&rt) == 0);
   CHECK(d3d12_fake_rt_device_calls(&rt) == 0);
   CHECK(p_atomic_read(&dev->bgp.inline_disabled_mode) == 2);
   CHECK(p_atomic_read(&dev->bgp.inline_total) == 2);

   /* 切回 ALLOW_INTRUSIVE_MEASUREMENTS 并换不同测量动作，恢复排队。 */
   core.pfnSetBackgroundProcessingMode(
      hdev,
      D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOW_INTRUSIVE_MEASUREMENTS,
      D3D12DDI_MEASUREMENTS_ACTION_0062_COMMIT_RESULTS, &further);
   CHECK(submit_tracked(dev, &track, 3, 0) == D3D12_BGP_QUEUED);
   CHECK(track.clones == 2 && track.runs == 2 && track.drops == 2 &&
         track.live_copies == 0);
   CHECK(d3d12_fake_rt_device_calls(&rt) == 1);
   CHECK(d3d12_fake_rt_bgp_queue_count(&rt) == 1);
   CHECK(p_atomic_read(&dev->bgp.queued) == 2);
   CHECK(p_atomic_read(&dev->bgp.ran) == 2);
   CHECK(d3d12_bgp_live_items_for_test() == 0);

   test_device_destroy(dev);
   d3d12_fake_rt_cleanup(&rt);
}

/* ---- 6. DEFER 档（逐条执行、取消与 >=256 队列扩容） ------------------------- */

static void
case_defer_mode(void)
{
   struct d3d12_fake_rt rt;
   D3D12DDI_DEVICE_FUNCS_CORE_0109 core;
   struct d3d12_device *dev;
   D3D12DDI_HDEVICE hdev;
   struct bgp_track track;
   BOOL further = TRUE;
   int i;

   d3d12_fake_rt_init(&rt);
   fill_device_core_table(&rt, &core);
   d3d12_fake_rt_set_bgp_mode(&rt, D3D12_FAKE_RT_BGP_DEFER);
   dev = test_device_create(&rt);
   memset(&hdev, 0, sizeof(hdev));
   hdev.pDrvPrivate = dev;

   /* A. 显式将模式设为 1（ALLOW_INTRUSIVE_MEASUREMENTS）后提交 3 项，验证
    *    run_next + run_all 严格 FIFO。 */
   core.pfnSetBackgroundProcessingMode(
      hdev,
      D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOW_INTRUSIVE_MEASUREMENTS,
      D3D12DDI_MEASUREMENTS_ACTION_0062_KEEP_ALL, &further);
   CHECK(further == FALSE);
   CHECK(p_atomic_read(&dev->bgp.mode) ==
         (int32_t)
            D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOW_INTRUSIVE_MEASUREMENTS);
   memset(&track, 0, sizeof(track));
   track.expected_dev = dev;
   for (i = 0; i < 3; i++)
      CHECK(submit_tracked(dev, &track, i, 0) == D3D12_BGP_QUEUED);
   CHECK(d3d12_fake_rt_bgp_queue_count(&rt) == 3);
   CHECK(d3d12_fake_rt_bgp_pending_count(&rt) == 3);
   CHECK(track.clones == 3 && track.runs == 0 && track.drops == 0 &&
         track.live_copies == 3);
   CHECK(d3d12_bgp_live_items_for_test() == 3);

   d3d12_fake_rt_bgp_run_next(&rt);
   CHECK(d3d12_fake_rt_bgp_pending_count(&rt) == 2);
   CHECK(track.runs == 1 && track.drops == 1 && track.live_copies == 2 &&
         track.order[0] == 0);
   CHECK(d3d12_bgp_live_items_for_test() == 2);

   d3d12_fake_rt_bgp_run_all(&rt);
   CHECK(d3d12_fake_rt_bgp_pending_count(&rt) == 0);
   CHECK(track.runs == 3 && track.drops == 3 && track.live_copies == 0);
   CHECK(track.order[0] == 0 && track.order[1] == 1 && track.order[2] == 2);
   CHECK(p_atomic_read(&dev->bgp.queued) == 3);
   CHECK(p_atomic_read(&dev->bgp.ran) == 3);
   CHECK(p_atomic_read(&dev->bgp.cancelled) == 0);
   CHECK(d3d12_bgp_live_items_for_test() == 0);

   /* B. 提交 2 项并全部取消。 */
   memset(&track, 0, sizeof(track));
   track.expected_dev = dev;
   for (i = 0; i < 2; i++)
      CHECK(submit_tracked(dev, &track, i, 0) == D3D12_BGP_QUEUED);
   CHECK(d3d12_fake_rt_bgp_pending_count(&rt) == 2);
   d3d12_fake_rt_bgp_cancel_all(&rt);
   CHECK(d3d12_fake_rt_bgp_pending_count(&rt) == 0);
   CHECK(track.clones == 2 && track.runs == 0 && track.drops == 2 &&
         track.live_copies == 0);
   CHECK(p_atomic_read(&dev->bgp.queued) == 5);
   CHECK(p_atomic_read(&dev->bgp.ran) == 3);
   CHECK(p_atomic_read(&dev->bgp.cancelled) == 2);
   CHECK(d3d12_bgp_live_items_for_test() == 0);

   /* C. 超越 256 项队列：提交 260 项后全执行，全部按 FIFO 完成并释放。 */
   memset(&track, 0, sizeof(track));
   track.expected_dev = dev;
   for (i = 0; i < 260; i++)
      CHECK(submit_tracked(dev, &track, i, 0) == D3D12_BGP_QUEUED);
   CHECK(d3d12_fake_rt_bgp_pending_count(&rt) == 260);
   d3d12_fake_rt_bgp_run_all(&rt);
   CHECK(track.clones == 260 && track.runs == 260 && track.drops == 260 &&
         track.live_copies == 0);
   for (i = 0; i < 260; i++)
      CHECK(track.order[i] == i && track.seen[i] == 1);
   CHECK(d3d12_bgp_live_items_for_test() == 0);

   test_device_destroy(dev);
   d3d12_fake_rt_cleanup(&rt);
}

/* ---- 7 & 8. CANCEL_NOW 与 FAIL 档 ----------------------------------------- */

static void
case_cancel_now_and_fail(void)
{
   struct d3d12_fake_rt rt;
   struct d3d12_device *dev;
   struct bgp_track track;

   /* CANCEL_NOW：同步取消，退回 RUN_INLINE，差值 0。 */
   d3d12_fake_rt_init(&rt);
   d3d12_fake_rt_set_bgp_mode(&rt, D3D12_FAKE_RT_BGP_CANCEL_NOW);
   sink_reset();
   dev = test_device_create(&rt);
   memset(&track, 0, sizeof(track));
   track.expected_dev = dev;
   CHECK(submit_tracked(dev, &track, 0, 0) == D3D12_BGP_RUN_INLINE);
   CHECK(track.clones == 1 && track.runs == 0 && track.drops == 1 &&
         track.live_copies == 0 && track.inline_runs == 1);
   CHECK(d3d12_fake_rt_bgp_queue_count(&rt) == 1);
   CHECK(p_atomic_read(&dev->bgp.queued) == 1);
   CHECK(p_atomic_read(&dev->bgp.ran) == 0);
   CHECK(p_atomic_read(&dev->bgp.cancelled) == 1);
   CHECK(p_atomic_read(&dev->bgp.inline_cancelled_while_queuing) == 1);
   CHECK(p_atomic_read(&dev->bgp.inline_total) == 1);
   CHECK(d3d12_bgp_live_items_for_test() == 0);
   test_device_destroy(dev);
   CHECK(!sink_contains("incomplete background work items"));
   d3d12_fake_rt_cleanup(&rt);

   /* FAIL：回调返回 E_OUTOFMEMORY，退回 RUN_INLINE，错因行只写第一次。 */
   d3d12_fake_rt_init(&rt);
   d3d12_fake_rt_set_bgp_mode(&rt, D3D12_FAKE_RT_BGP_FAIL);
   d3d12_fake_rt_set_bgp_fail_hr(&rt, E_OUTOFMEMORY);
   sink_reset();
   dev = test_device_create(&rt);
   memset(&track, 0, sizeof(track));
   track.expected_dev = dev;
   CHECK(submit_tracked(dev, &track, 0, 0) == D3D12_BGP_RUN_INLINE);
   CHECK(submit_tracked(dev, &track, 1, 0) == D3D12_BGP_RUN_INLINE);
   CHECK(track.clones == 2 && track.runs == 0 && track.drops == 2 &&
         track.live_copies == 0 && track.inline_runs == 2);
   CHECK(d3d12_fake_rt_bgp_queue_count(&rt) == 2);
   CHECK(d3d12_fake_rt_bgp_queue_call(&rt, 0) != NULL &&
         d3d12_fake_rt_bgp_queue_call(&rt, 0)->hr == E_OUTOFMEMORY);
   CHECK(d3d12_fake_rt_bgp_queue_call(&rt, 1) != NULL &&
         d3d12_fake_rt_bgp_queue_call(&rt, 1)->hr == E_OUTOFMEMORY);
   CHECK(p_atomic_read(&dev->bgp.queued) == 0);
   CHECK(p_atomic_read(&dev->bgp.ran) == 0);
   CHECK(p_atomic_read(&dev->bgp.cancelled) == 0);
   CHECK(p_atomic_read(&dev->bgp.inline_queue_failed) == 2);
   CHECK(p_atomic_read(&dev->bgp.inline_total) == 2);
   CHECK(sink_count("pfnQueueBackgroundProcessingWorkCb failed (hr=0x8007000e)") ==
         1);
   CHECK(d3d12_bgp_live_items_for_test() == 0);
   test_device_destroy(dev);
   d3d12_fake_rt_cleanup(&rt);
}

/* ---- 9. 空回调、RK_D3D12_BGP=0 开关与分配失败 ------------------------------- */

static void
case_inline_fallbacks(void)
{
   struct d3d12_fake_rt rt;
   struct d3d12_device *dev, *dev2;
   struct bgp_track track;
   char saved_bgp[32];
   int had_bgp = 0;

   /* 1) 空回调：建设备写 is NULL，提交直接退回 RUN_INLINE。 */
   d3d12_fake_rt_init(&rt);
   d3d12_fake_rt_set_bgp_cb_enabled(&rt, 0);
   sink_reset();
   dev = test_device_create(&rt);
   CHECK(sink_contains("pfnQueueBackgroundProcessingWorkCb is NULL"));
   memset(&track, 0, sizeof(track));
   track.expected_dev = dev;
   CHECK(submit_tracked(dev, &track, 0, 0) == D3D12_BGP_RUN_INLINE);
   CHECK(track.clones == 0 && track.runs == 0 && track.drops == 0 &&
         track.live_copies == 0 && track.inline_runs == 1);
   CHECK(d3d12_fake_rt_bgp_queue_count(&rt) == 0);
   CHECK(p_atomic_read(&dev->bgp.inline_no_callback) == 1);
   CHECK(p_atomic_read(&dev->bgp.inline_total) == 1);
   test_device_destroy(dev);
   d3d12_fake_rt_cleanup(&rt);

   /* 2) 开关 RK_D3D12_BGP=0：两台设备只写一次，提交退回 RUN_INLINE。 */
   env_save_and_set("RK_D3D12_BGP", "0", saved_bgp, sizeof(saved_bgp),
                    &had_bgp);
   d3d12_fake_rt_init(&rt);
   sink_reset();
   dev = test_device_create(&rt);
   dev2 = test_device_create(&rt);
   CHECK(sink_count("background processing disabled by RK_D3D12_BGP=0") == 1);
   d3d12_fake_rt_reset_records(&rt);
   memset(&track, 0, sizeof(track));
   track.expected_dev = dev;
   CHECK(submit_tracked(dev, &track, 0, 0) == D3D12_BGP_RUN_INLINE);
   CHECK(track.clones == 0 && track.runs == 0 && track.drops == 0 &&
         track.live_copies == 0 && track.inline_runs == 1);
   CHECK(d3d12_fake_rt_bgp_queue_count(&rt) == 0);
   CHECK(d3d12_fake_rt_device_calls(&rt) == 0);
   CHECK(p_atomic_read(&dev->bgp.inline_switch) == 1);
   CHECK(p_atomic_read(&dev->bgp.inline_total) == 1);
   test_device_destroy(dev2);
   test_device_destroy(dev);
   env_restore("RK_D3D12_BGP", saved_bgp, had_bgp);
   d3d12_fake_rt_cleanup(&rt);

   /* 3) 内存分配失败与 clone 失败。 */
   d3d12_fake_rt_init(&rt);
   dev = test_device_create(&rt);
   memset(&track, 0, sizeof(track));
   track.expected_dev = dev;
   d3d12_bgp_set_test_alloc_fail(1);
   CHECK(submit_tracked(dev, &track, 0, 0) == D3D12_BGP_RUN_INLINE);
   d3d12_bgp_set_test_alloc_fail(0);
   CHECK(track.clones == 0 && track.runs == 0 && track.drops == 0 &&
         track.live_copies == 0 && track.inline_runs == 1);
   CHECK(p_atomic_read(&dev->bgp.inline_no_memory) == 1);
   CHECK(d3d12_bgp_live_items_for_test() == 0);

   CHECK(submit_tracked(dev, &track, 1, 1) == D3D12_BGP_RUN_INLINE);
   CHECK(track.clones == 1 && track.runs == 0 && track.drops == 0 &&
         track.live_copies == 0 && track.inline_runs == 2);
   CHECK(p_atomic_read(&dev->bgp.inline_no_memory) == 2);
   CHECK(p_atomic_read(&dev->bgp.inline_total) == 2);
   CHECK(d3d12_bgp_live_items_for_test() == 0);

   test_device_destroy(dev);
   d3d12_fake_rt_cleanup(&rt);
}

/* ---- 10. THREAD 档 FIFO 与 4 线程并发提交 -------------------------------- */

struct worker_arg {
   struct d3d12_device *dev;
   struct bgp_track *track;
   int base_id;
   int count;
   int failed_queued;
};

static DWORD WINAPI
submit_worker_proc(void *param)
{
   struct worker_arg *arg = (struct worker_arg *)param;
   int i;

   for (i = 0; i < arg->count; i++) {
      if (submit_tracked(arg->dev, arg->track, arg->base_id + i, 0) !=
          D3D12_BGP_QUEUED) {
         arg->failed_queued++;
      }
   }
   return 0;
}

static void
case_thread_mode(void)
{
   struct d3d12_fake_rt rt;
   struct d3d12_device *dev;
   struct bgp_track track;
   HANDLE threads[4];
   struct worker_arg wargs[4];
   int i;

   /* A. 单线程提交 100 项到 THREAD 档：严格 FIFO 执行。 */
   d3d12_fake_rt_init(&rt);
   d3d12_fake_rt_set_bgp_mode(&rt, D3D12_FAKE_RT_BGP_THREAD);
   dev = test_device_create(&rt);
   memset(&track, 0, sizeof(track));
   track.expected_dev = dev;

   for (i = 0; i < 100; i++)
      CHECK(submit_tracked(dev, &track, i, 0) == D3D12_BGP_QUEUED);
   d3d12_fake_rt_bgp_drain(&rt);
   CHECK(track.clones == 100 && track.runs == 100 && track.drops == 100 &&
         track.live_copies == 0 && track.inline_runs == 0);
   CHECK(d3d12_fake_rt_bgp_queue_count(&rt) == 100);
   CHECK(track.bad_dev == 0 && track.bad_orig_alias == 0 &&
         track.bad_copy_magic == 0);
   for (i = 0; i < 100; i++)
      CHECK(track.order[i] == i && track.seen[i] == 1);
   CHECK(p_atomic_read(&dev->bgp.queued) == 100);
   CHECK(p_atomic_read(&dev->bgp.ran) == 100);
   CHECK(d3d12_bgp_live_items_for_test() == 0);
   test_device_destroy(dev);
   d3d12_fake_rt_cleanup(&rt);

   /* B. 4 线程各提交 100 项（共 400 项）：无丢失、无重复、无泄漏。 */
   d3d12_fake_rt_init(&rt);
   d3d12_fake_rt_set_bgp_mode(&rt, D3D12_FAKE_RT_BGP_THREAD);
   dev = test_device_create(&rt);
   memset(&track, 0, sizeof(track));
   track.expected_dev = dev;

   for (i = 0; i < 4; i++) {
      wargs[i].dev = dev;
      wargs[i].track = &track;
      wargs[i].base_id = i * 100;
      wargs[i].count = 100;
      wargs[i].failed_queued = 0;
      threads[i] = CreateThread(NULL, 0, submit_worker_proc, &wargs[i], 0, NULL);
      CHECK(threads[i] != NULL);
   }
   WaitForMultipleObjects(4, threads, TRUE, INFINITE);
   for (i = 0; i < 4; i++) {
      CloseHandle(threads[i]);
      CHECK(wargs[i].failed_queued == 0);
   }
   d3d12_fake_rt_bgp_drain(&rt);
   CHECK(track.clones == 400 && track.runs == 400 && track.drops == 400 &&
         track.live_copies == 0);
   CHECK(d3d12_fake_rt_bgp_queue_count(&rt) == 400);
   CHECK(track.bad_dev == 0 && track.bad_orig_alias == 0 &&
         track.bad_copy_magic == 0);
   for (i = 0; i < 400; i++)
      CHECK(track.seen[i] == 1);
   CHECK(p_atomic_read(&dev->bgp.queued) == 400);
   CHECK(p_atomic_read(&dev->bgp.ran) == 400);
   CHECK(p_atomic_read(&dev->bgp.cancelled) == 0);
   CHECK(d3d12_bgp_live_items_for_test() == 0);

   test_device_destroy(dev);
   d3d12_fake_rt_cleanup(&rt);
}

/* ---- 11. 销毁设备时还有未收尾项 ------------------------------------------- */

static void
case_incomplete_at_destroy(void)
{
   struct d3d12_fake_rt rt;
   struct d3d12_device *dev;
   struct bgp_track track;
   D3D12DDI_HDEVICE hdev;

   d3d12_fake_rt_init(&rt);
   d3d12_fake_rt_set_bgp_mode(&rt, D3D12_FAKE_RT_BGP_DEFER);
   dev = test_device_create(&rt);
   memset(&track, 0, sizeof(track));
   track.expected_dev = dev;

   CHECK(submit_tracked(dev, &track, 0, 0) == D3D12_BGP_QUEUED);
   CHECK(track.live_copies == 1);
   CHECK(d3d12_bgp_live_items_for_test() == 1);

   sink_reset();
   memset(&hdev, 0, sizeof(hdev));
   hdev.pDrvPrivate = dev;
   d3d12_device_destroy(hdev);
   CHECK(sink_contains("background work: queued 1, ran 0, cancelled 0"));
   CHECK(sink_contains("incomplete background work items at destroy"));
   CHECK(sink_contains("diff=1"));
   /* 未执行也未取消的工作项控制块仍留在运行时手里，销毁不等待也不强行释放。 */
   CHECK(d3d12_bgp_live_items_for_test() == 1);

   d3d12_fake_rt_bgp_cancel_all(&rt);
   CHECK(track.drops == 1 && track.runs == 0 && track.live_copies == 0);
   CHECK(p_atomic_read(&dev->bgp.cancelled) == 1);
   CHECK(d3d12_bgp_live_items_for_test() == 0);

   free(dev);
   d3d12_fake_rt_cleanup(&rt);
}

/* ---- 12. 假运行时着色器缓存动态容量（>= 64 条 / >= 128 次调用记录） ---------- */

static void
case_fake_rt_cache_dynamic_capacity(void)
{
   struct d3d12_fake_rt rt;
   D3D12DDI_SHADERCACHE_CALLBACKS_0021 cbs;
   D3D12DDI_HRTDEVICE hrt;
   D3D12DDI_HRTPIPELINESTATE hpso;
   D3D12DDI_SHADERCACHE_HASH hash;
   uint32_t key[4];
   uint32_t val[4];
   uint32_t out_val[4];
   SIZE_T len;
   unsigned i;

   d3d12_fake_rt_init(&rt);
   d3d12_fake_rt_get_shader_cache_callbacks(&rt, &cbs);
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = &rt;
   memset(&hpso, 0, sizeof(hpso));
   memset(&hash, 0, sizeof(hash));

   for (i = 0; i < 70u; i++) {
      key[0] = i;
      key[1] = 0xCAFEBABEu;
      key[2] = i ^ 0x5555u;
      key[3] = 70u - i;
      val[0] = i * 3u + 1u;
      val[1] = ~i;
      val[2] = 0x11223344u;
      val[3] = i;
      CHECK(cbs.pfnShaderCacheStoreValueCb(hrt, hpso, &hash, key, sizeof(key),
                                           val, sizeof(val)) == S_OK);
   }
   CHECK(d3d12_fake_rt_cache_entry_count(&rt) == 70);

   for (i = 0; i < 70u; i++) {
      key[0] = i;
      key[1] = 0xCAFEBABEu;
      key[2] = i ^ 0x5555u;
      key[3] = 70u - i;
      len = 0;
      CHECK(cbs.pfnShaderCacheGetValueCb(hrt, hpso, &hash, key, sizeof(key),
                                         NULL, &len) == S_OK);
      CHECK(len == sizeof(val));
      CHECK(cbs.pfnShaderCacheGetValueCb(hrt, hpso, &hash, key, sizeof(key),
                                         out_val, &len) == S_OK);
      CHECK(out_val[0] == i * 3u + 1u && out_val[1] == ~i &&
            out_val[3] == i);
   }
   CHECK(d3d12_fake_rt_cache_call_count(&rt) == 210);
   CHECK(d3d12_fake_rt_cache_call(&rt, 209) != NULL);
   CHECK(d3d12_fake_rt_cache_entry(&rt, 69) != NULL);

   d3d12_fake_rt_cleanup(&rt);
}

int
main(void)
{
   static const struct d3d12_policy_input accept_input = {
      "d3d12backgroundtest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
      NULL, NULL, NULL, NULL,
   };
   static const struct d3d12_caps_switches caps_defaults = { NULL, NULL };

   d3d12_fake_backend_install();
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   d3d12_log_set_sink(sink_collect, NULL);

   case_table_and_init();
   case_set_mode_combinations();
   case_set_mode_validation();
   case_mode_switch_and_run_now();
   case_defer_mode();
   case_cancel_now_and_fail();
   case_inline_fallbacks();
   case_thread_mode();
   case_incomplete_at_destroy();
   case_fake_rt_cache_dynamic_capacity();

   d3d12_log_set_sink(NULL, NULL);
   d3d12_caps_set_test_switches(NULL);
   d3d12_policy_set_test_input(NULL);
   d3d12_device_set_backend_for_test(NULL);

   printf("d3d12_background_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
