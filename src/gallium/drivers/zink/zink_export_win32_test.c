/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * zink 在 Windows 上导出 GL 对象时的判定，主机单测。
 *
 * 输入：
 *   - 句柄类型：winsys_handle.h 里每个取值各输入一遍（0～8，含 Windows 上
 *     才有的 6、7、8），另加表外的 0xffffffff。只有 WIN32_HANDLE（2）能导出。
 *   - 采样数：pipe_resource::nr_samples 的"未指定"取值 0，以及 1、2、4。
 *   - 拒绝条件：逐条单独置位，再同时置两条，核对判定次序。
 *   - 行距核对：PanVK 线性布局的期望值（导出期望值脚本的 "stride check"
 *     一节）与宽、每块字节为 0 的错误描述。
 *   - 原因名与两个修饰符常量。
 *   - 换后备对象时的同步：三种动作各配有、无调用方上下文。
 * 文档：GL-ZINK-EXP
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "zink_export_win32.h"
#include "drm-uapi/drm_fourcc.h"   /* 只取两个修饰符常量做编译期核对 */

static int failures;
/* 已经执行过的检查条数。每项测试各印一次，末行之前印总数。 */
static unsigned checks;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      checks++;                                                                \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 运行一项测试并印出它用掉的检查条数。 */
static void
run_test(const char *name, void (*test)(void))
{
   const unsigned before = checks;

   test();
   printf("zink_export_win32_test: test %-16s checks=%u\n", name,
          checks - before);
}

/* GL 纹理的常态：未导出、按 OPTIMAL 建的单采样单平面 RGBA8 二维纹理，
 * 句柄类型为 WIN32_HANDLE。各项测试在它上面改一两个字段。 */
static struct zink_w32x_res
plain_image(void)
{
   struct zink_w32x_res r;

   memset(&r, 0, sizeof(r));
   r.handle_type = WINSYS_HANDLE_TYPE_WIN32_HANDLE;
   r.is_buffer = false;
   r.nr_samples = 1;
   r.num_planes = 1;
   return r;
}

/* 未导出的缓冲。缓冲没有平面与采样数，linear 按约定填真。 */
static struct zink_w32x_res
plain_buffer(void)
{
   struct zink_w32x_res r = plain_image();

   r.is_buffer = true;
   r.nr_samples = 0;
   r.num_planes = 0;
   r.linear = true;
   return r;
}

/* 判定一次，核对动作与原因。 */
static void
check_decide(const struct zink_w32x_res *r, enum zink_w32x_action want_action,
             enum zink_w32x_reason want_reason, const char *what)
{
   enum zink_w32x_reason why = ZINK_W32X_REASON_COUNT;
   enum zink_w32x_action action = zink_w32x_decide(r, &why);

   CHECK(action == want_action, "%s: action %d, want %d", what, action,
         want_action);
   CHECK(why == want_reason, "%s: reason %s, want %s", what,
         zink_w32x_reason_name(why), zink_w32x_reason_name(want_reason));
}

/* winsys_handle.h 的取值与本单测按数字给的输入一致。 */
static void
test_handle_values(void)
{
   CHECK(WINSYS_HANDLE_TYPE_SHARED == 0, "SHARED");
   CHECK(WINSYS_HANDLE_TYPE_KMS == 1, "KMS");
   CHECK(WINSYS_HANDLE_TYPE_FD == 2, "FD");
   CHECK(WINSYS_HANDLE_TYPE_WIN32_HANDLE == 2, "WIN32_HANDLE");
   CHECK(WINSYS_HANDLE_TYPE_SHMID == 3, "SHMID");
   CHECK(WINSYS_HANDLE_TYPE_D3D12_RES == 4, "D3D12_RES");
   CHECK(WINSYS_HANDLE_TYPE_WIN32_NAME == 5, "WIN32_NAME");
   CHECK(WINSYS_HANDLE_TYPE_UNBACKED == 5, "UNBACKED");
#ifdef _WIN32
   CHECK(WINSYS_HANDLE_TYPE_WDDM_ALLOCATION == 6, "WDDM_ALLOCATION");
   CHECK(WINSYS_HANDLE_TYPE_D3D11_TEXTURE == 7, "D3D11_TEXTURE");
   CHECK(WINSYS_HANDLE_TYPE_D3D11_TEXTURE_KMT == 8, "D3D11_TEXTURE_KMT");
#endif
}

/* 第 1 条：句柄类型逐个输入，只有 2 能导出。 */
static void
test_handle_type(void)
{
   static const unsigned types[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 0xffffffffu };

   for (unsigned i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
      struct zink_w32x_res r = plain_image();
      char what[32];

      /* 未导出的单采样线性 RGBA8 二维纹理。 */
      r.linear = true;
      r.handle_type = types[i];
      snprintf(what, sizeof(what), "handle_type %u", types[i]);
      if (types[i] == 2)
         check_decide(&r, ZINK_W32X_MAKE_EXPORTABLE, ZINK_W32X_REASON_NONE,
                      what);
      else
         check_decide(&r, ZINK_W32X_REJECT, ZINK_W32X_REASON_HANDLE_TYPE,
                      what);
   }

   /* 句柄类型在最前：类型不对时，后面的拒绝条件不起作用。 */
   struct zink_w32x_res r = plain_image();
   r.handle_type = 1;
   r.display_target = true;
   r.nr_samples = 4;
   check_decide(&r, ZINK_W32X_REJECT, ZINK_W32X_REASON_HANDLE_TYPE,
                "kms + display_target + msaa");
}

/* 第 2～5 条各自单独置位；同时置位时次序在前的一条胜出。 */
static void
test_object_kinds(void)
{
   struct zink_w32x_res r;

   r = plain_image();
   r.display_target = true;
   check_decide(&r, ZINK_W32X_REJECT, ZINK_W32X_REASON_DISPLAY_TARGET,
                "display_target");

   r = plain_image();
   r.imported = true;
   check_decide(&r, ZINK_W32X_REJECT, ZINK_W32X_REASON_IMPORTED, "imported");

   r = plain_image();
   r.user_mem = true;
   check_decide(&r, ZINK_W32X_REJECT, ZINK_W32X_REASON_USER_MEMORY,
                "user_mem");

   r = plain_image();
   r.sparse = true;
   check_decide(&r, ZINK_W32X_REJECT, ZINK_W32X_REASON_SPARSE, "sparse");

   r = plain_buffer();
   r.imported = true;
   check_decide(&r, ZINK_W32X_REJECT, ZINK_W32X_REASON_IMPORTED,
                "imported buffer");

   r = plain_buffer();
   r.user_mem = true;
   check_decide(&r, ZINK_W32X_REJECT, ZINK_W32X_REASON_USER_MEMORY,
                "user_mem buffer");

   r = plain_image();
   r.display_target = true;
   r.imported = true;
   check_decide(&r, ZINK_W32X_REJECT, ZINK_W32X_REASON_DISPLAY_TARGET,
                "display_target + imported");

   /* 已可导出不越过前面的拒绝条件。 */
   r = plain_image();
   r.imported = true;
   r.exportable = true;
   r.linear = true;
   check_decide(&r, ZINK_W32X_REJECT, ZINK_W32X_REASON_IMPORTED,
                "imported + exportable linear");
}

/* 第 6 条：平面数与辅助平面只看图像。 */
static void
test_planes(void)
{
   struct zink_w32x_res r;

   r = plain_image();
   r.num_planes = 2;
   check_decide(&r, ZINK_W32X_REJECT, ZINK_W32X_REASON_MULTI_PLANE,
                "image num_planes 2");

   r = plain_image();
   r.is_aux = true;
   check_decide(&r, ZINK_W32X_REJECT, ZINK_W32X_REASON_MULTI_PLANE,
                "image is_aux");

   r = plain_buffer();
   r.num_planes = 2;
   check_decide(&r, ZINK_W32X_MAKE_EXPORTABLE, ZINK_W32X_REASON_NONE,
                "buffer num_planes 2");

   /* 平面在采样数之前。 */
   r = plain_image();
   r.num_planes = 3;
   r.nr_samples = 4;
   check_decide(&r, ZINK_W32X_REJECT, ZINK_W32X_REASON_MULTI_PLANE,
                "image num_planes 3 + msaa");
}

/* 第 7 条：0（未指定）与 1 都是单采样；缓冲不看采样数。 */
static void
test_samples(void)
{
   static const struct {
      unsigned samples;
      enum zink_w32x_action action;
      enum zink_w32x_reason reason;
   } cases[] = {
      { 0, ZINK_W32X_MAKE_EXPORTABLE, ZINK_W32X_REASON_NONE },
      { 1, ZINK_W32X_MAKE_EXPORTABLE, ZINK_W32X_REASON_NONE },
      { 2, ZINK_W32X_REJECT, ZINK_W32X_REASON_MULTISAMPLE },
      { 4, ZINK_W32X_REJECT, ZINK_W32X_REASON_MULTISAMPLE },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      struct zink_w32x_res r = plain_image();
      char what[32];

      r.nr_samples = cases[i].samples;
      snprintf(what, sizeof(what), "image nr_samples %u", cases[i].samples);
      check_decide(&r, cases[i].action, cases[i].reason, what);
   }

   struct zink_w32x_res b = plain_buffer();
   b.nr_samples = 4;
   check_decide(&b, ZINK_W32X_MAKE_EXPORTABLE, ZINK_W32X_REASON_NONE,
                "buffer nr_samples 4");

   /* 已可导出的线性图像同样先过采样数一条。 */
   struct zink_w32x_res r = plain_image();
   r.nr_samples = 4;
   r.exportable = true;
   r.linear = true;
   check_decide(&r, ZINK_W32X_REJECT, ZINK_W32X_REASON_MULTISAMPLE,
                "exportable linear msaa");
}

/* 第 8～10 条：已可导出与未可导出。 */
static void
test_exportable(void)
{
   struct zink_w32x_res r;

   r = plain_buffer();
   r.exportable = true;
   check_decide(&r, ZINK_W32X_EXPORT, ZINK_W32X_REASON_NONE,
                "exportable buffer");

   /* 缓冲不看 linear 一项。 */
   r = plain_buffer();
   r.exportable = true;
   r.linear = false;
   check_decide(&r, ZINK_W32X_EXPORT, ZINK_W32X_REASON_NONE,
                "exportable buffer, linear unset");

   r = plain_image();
   r.exportable = true;
   r.linear = true;
   check_decide(&r, ZINK_W32X_EXPORT, ZINK_W32X_REASON_NONE,
                "exportable linear image");

   r = plain_image();
   r.exportable = true;
   r.linear = false;
   check_decide(&r, ZINK_W32X_REJECT, ZINK_W32X_REASON_OPTIMAL_EXPORTABLE,
                "exportable optimal image");

   r = plain_image();
   check_decide(&r, ZINK_W32X_MAKE_EXPORTABLE, ZINK_W32X_REASON_NONE,
                "optimal image");

   r = plain_image();
   r.linear = true;
   check_decide(&r, ZINK_W32X_MAKE_EXPORTABLE, ZINK_W32X_REASON_NONE,
                "linear image, not exportable");

   r = plain_buffer();
   check_decide(&r, ZINK_W32X_MAKE_EXPORTABLE, ZINK_W32X_REASON_NONE,
                "buffer, not exportable");

   /* why 为空指针时不写，动作正常给出。 */
   r = plain_image();
   CHECK(zink_w32x_decide(&r, NULL) == ZINK_W32X_MAKE_EXPORTABLE,
         "why NULL, make exportable");
   r.sparse = true;
   CHECK(zink_w32x_decide(&r, NULL) == ZINK_W32X_REJECT, "why NULL, reject");
}

/* 行距核对。前 8 项取自导出期望值脚本的 "stride check" 一节。 */
static void
test_stride(void)
{
   static const struct {
      uint32_t width;
      uint32_t block_bytes;
      uint64_t stride;
      bool ok;
   } cases[] = {
      { 64, 4, 256, true },
      { 60, 4, 256, true },
      { 60, 4, 240, true },
      { 60, 4, 236, false },
      { 64, 4, 0, false },
      { 33, 4, 192, true },
      { 33, 4, 132, true },
      { 16, 16, 256, true },
      { 0, 4, 256, false },
      { 64, 0, 256, false },
      /* 宽 × 每块字节超出 32 位时按 64 位比较。 */
      { 0x80000000u, 4, UINT64_C(0x200000000), true },
      { 0x80000000u, 4, UINT64_C(0x1ffffffff), false },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      CHECK(zink_w32x_stride_ok(cases[i].width, cases[i].block_bytes,
                                cases[i].stride) == cases[i].ok,
            "stride_ok(%u, %u, %llu) want %d", cases[i].width,
            cases[i].block_bytes, (unsigned long long)cases[i].stride,
            cases[i].ok);
   }
}

/* 原因名逐个核对；越界为 unknown。 */
static void
test_reason_names(void)
{
   static const char *const want[] = {
      [ZINK_W32X_REASON_NONE] = "none",
      [ZINK_W32X_REASON_HANDLE_TYPE] = "handle_type",
      [ZINK_W32X_REASON_DISPLAY_TARGET] = "display_target",
      [ZINK_W32X_REASON_IMPORTED] = "imported",
      [ZINK_W32X_REASON_USER_MEMORY] = "user_memory",
      [ZINK_W32X_REASON_SPARSE] = "sparse",
      [ZINK_W32X_REASON_MULTI_PLANE] = "multi_plane",
      [ZINK_W32X_REASON_MULTISAMPLE] = "multisample",
      [ZINK_W32X_REASON_OPTIMAL_EXPORTABLE] = "optimal_exportable",
      [ZINK_W32X_REASON_NO_LINEAR_BACKING] = "no_linear_backing",
      [ZINK_W32X_REASON_BAD_STRIDE] = "bad_stride",
      [ZINK_W32X_REASON_GET_HANDLE_FAILED] = "get_handle_failed",
      [ZINK_W32X_REASON_DUPLICATE_FAILED] = "duplicate_failed",
   };

   CHECK(sizeof(want) / sizeof(want[0]) == ZINK_W32X_REASON_COUNT,
         "reason count %u", (unsigned)ZINK_W32X_REASON_COUNT);
   for (unsigned i = 0; i < ZINK_W32X_REASON_COUNT; i++) {
      const char *name = zink_w32x_reason_name((enum zink_w32x_reason)i);

      CHECK(want[i] && strcmp(name, want[i]) == 0, "reason %u: %s", i, name);
   }
   CHECK(strcmp(zink_w32x_reason_name(ZINK_W32X_REASON_COUNT), "unknown") == 0,
         "reason COUNT");
   CHECK(strcmp(zink_w32x_reason_name((enum zink_w32x_reason)0x7fffffff),
                "unknown") == 0,
         "reason 0x7fffffff");
}

/* 换后备对象时的同步：只有 MAKE_EXPORTABLE 做；有调用方上下文时先 flush 它，
 * 复制上下文一律等做完再交句柄。GL 纹理的常态（plain_image）走这一支：
 * clinterop 的 glsync 清除之后不 glFinish 就建对象，导出时换后备对象，复制没
 * 等完就交出句柄时 OpenCL 读到新对象的初值。 */
static void
test_rebind_sync(void)
{
   static const enum zink_w32x_action actions[] = {
      ZINK_W32X_EXPORT, ZINK_W32X_MAKE_EXPORTABLE, ZINK_W32X_REJECT,
   };

   CHECK(ZINK_W32X_SYNC_FLUSH_CALLER != 0 && ZINK_W32X_SYNC_WAIT_COPY != 0 &&
         (ZINK_W32X_SYNC_FLUSH_CALLER & ZINK_W32X_SYNC_WAIT_COPY) == 0,
         "sync bits 0x%x 0x%x", ZINK_W32X_SYNC_FLUSH_CALLER, ZINK_W32X_SYNC_WAIT_COPY);

   for (unsigned i = 0; i < sizeof(actions) / sizeof(actions[0]); i++) {
      for (unsigned caller = 0; caller < 2; caller++) {
         unsigned want = 0;

         if (actions[i] == ZINK_W32X_MAKE_EXPORTABLE)
            want = ZINK_W32X_SYNC_WAIT_COPY | (caller ? ZINK_W32X_SYNC_FLUSH_CALLER : 0);
         CHECK(zink_w32x_rebind_sync(actions[i], caller != 0) == want,
               "action %d caller %u: sync 0x%x, want 0x%x", actions[i], caller,
               zink_w32x_rebind_sync(actions[i], caller != 0), want);
      }
   }

   /* glsync 的纹理：判定为换后备对象，有调用方上下文，两步都做。 */
   struct zink_w32x_res r = plain_image();
   enum zink_w32x_action action = zink_w32x_decide(&r, NULL);
   CHECK(action == ZINK_W32X_MAKE_EXPORTABLE, "glsync texture: action %d", action);
   CHECK(zink_w32x_rebind_sync(action, true) ==
            (ZINK_W32X_SYNC_FLUSH_CALLER | ZINK_W32X_SYNC_WAIT_COPY),
         "glsync texture: sync 0x%x", zink_w32x_rebind_sync(action, true));

   /* 已可导出的线性图像直接导出，不换后备对象，不等。 */
   r.exportable = true;
   r.linear = true;
   action = zink_w32x_decide(&r, NULL);
   CHECK(action == ZINK_W32X_EXPORT && zink_w32x_rebind_sync(action, true) == 0,
         "exportable linear image: action %d sync 0x%x", action,
         zink_w32x_rebind_sync(action, true));
}

/* zink_resource.c 在 Windows 上把 DRM_FORMAT_MOD_* 定义成 0（上游原有，不改），我方的两个常量
 * 要与 drm_fourcc.h 的真值相同。 */
_Static_assert(ZINK_W32X_MOD_LINEAR == DRM_FORMAT_MOD_LINEAR, "ZINK_W32X_MOD_LINEAR matches drm_fourcc.h");
_Static_assert(ZINK_W32X_MOD_INVALID == DRM_FORMAT_MOD_INVALID, "ZINK_W32X_MOD_INVALID matches drm_fourcc.h");

/* 两个修饰符常量。期望值取自导出期望值脚本的末两行。 */
static void
test_modifiers(void)
{
   CHECK(ZINK_W32X_MOD_LINEAR == UINT64_C(0x0000000000000000),
         "MOD_LINEAR 0x%016llx", (unsigned long long)ZINK_W32X_MOD_LINEAR);
   CHECK(ZINK_W32X_MOD_INVALID == UINT64_C(0x00ffffffffffffff),
         "MOD_INVALID 0x%016llx", (unsigned long long)ZINK_W32X_MOD_INVALID);
}

int
main(void)
{
   run_test("handle_values", test_handle_values);
   run_test("handle_type", test_handle_type);
   run_test("object_kinds", test_object_kinds);
   run_test("planes", test_planes);
   run_test("samples", test_samples);
   run_test("exportable", test_exportable);
   run_test("stride", test_stride);
   run_test("reason_names", test_reason_names);
   run_test("rebind_sync", test_rebind_sync);
   run_test("modifiers", test_modifiers);

   printf("zink_export_win32_test: %u checks, %d failure(s)\n", checks,
          failures);

   if (failures != 0) {
      printf("zink_export_win32_test: FAIL (%d checks failed)\n", failures);
      return 1;
   }

   printf("zink_export_win32_test: PASS (0 checks failed)\n");
   return 0;
}
