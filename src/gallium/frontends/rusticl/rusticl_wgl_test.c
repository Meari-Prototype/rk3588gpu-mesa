/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * cl_khr_gl_sharing 的 WGL 判定，主机单测。
 *
 * 覆盖 rusticl_wgl.h 的两个纯函数：
 *   - 上下文属性的组合：没有 GL 上下文、只有 WGL、EGL 与 GLX 两支、两个以上显示属性、
 *     属性表为空指针；
 *   - MESA_GLINTEROP_* 返回码到 OpenCL 错误码的换算：每一个取值各一遍，加一个表外的
 *     值。
 *
 * 本头的错误码常量与 cl.h 各抄一份，这里逐个对照 cl.h 的原值，抄错时测试失败。
 * 文档：CMP-FEAT-GLSH
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* 只在单元测试包含 CL 头：不写版本时 cl_version.h 打一条 #pragma message 警告 */
#define CL_TARGET_OPENCL_VERSION 300
#include <CL/cl.h>
#include <CL/cl_gl.h>

#include "rusticl_wgl.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

static struct rusticl_wgl_props
props(bool gl_context, bool egl_display, bool glx_display, bool wgl_hdc)
{
   struct rusticl_wgl_props p = { gl_context, egl_display, glx_display,
                                  wgl_hdc };
   return p;
}

static void
test_error_constants(void)
{
   CHECK(RUSTICL_WGL_CL_OUT_OF_RESOURCES == CL_OUT_OF_RESOURCES,
         "CL_OUT_OF_RESOURCES mismatch: %d", CL_OUT_OF_RESOURCES);
   CHECK(RUSTICL_WGL_CL_OUT_OF_HOST_MEMORY == CL_OUT_OF_HOST_MEMORY,
         "CL_OUT_OF_HOST_MEMORY mismatch: %d", CL_OUT_OF_HOST_MEMORY);
   CHECK(RUSTICL_WGL_CL_INVALID_VALUE == CL_INVALID_VALUE,
         "CL_INVALID_VALUE mismatch: %d", CL_INVALID_VALUE);
   CHECK(RUSTICL_WGL_CL_INVALID_OPERATION == CL_INVALID_OPERATION,
         "CL_INVALID_OPERATION mismatch: %d", CL_INVALID_OPERATION);
   CHECK(RUSTICL_WGL_CL_INVALID_GL_OBJECT == CL_INVALID_GL_OBJECT,
         "CL_INVALID_GL_OBJECT mismatch: %d", CL_INVALID_GL_OBJECT);
   CHECK(RUSTICL_WGL_CL_INVALID_MIP_LEVEL == CL_INVALID_MIP_LEVEL,
         "CL_INVALID_MIP_LEVEL mismatch: %d", CL_INVALID_MIP_LEVEL);
   CHECK(RUSTICL_WGL_CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR ==
            CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR,
         "CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR mismatch: %d",
         CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR);
}

static void
test_props(void)
{
   struct rusticl_wgl_props p;
   struct rusticl_wgl_props_check r;
   unsigned bits;

   /* 四个布尔的全部 16 种组合各一遍。结论照 rusticl_wgl.h 的次序推出：
    *   - 两个以上显示属性：CL_INVALID_OPERATION，先于"没有 GL 上下文"判；
    *   - 没有 CL_GL_CONTEXT_KHR：不共享，KIND_NONE、不报错；
    *   - EGL 与 GLX 两支在 Windows 上不提供：回共享组无效；
    *   - 其余走 WGL。 */
   for (bits = 0; bits < 16; bits++) {
      bool gl_context = (bits & 1) != 0;
      bool egl_display = (bits & 2) != 0;
      bool glx_display = (bits & 4) != 0;
      bool wgl_hdc = (bits & 8) != 0;
      unsigned display_count = (egl_display ? 1u : 0u) +
                               (glx_display ? 1u : 0u) +
                               (wgl_hdc ? 1u : 0u);
      int want_error;
      int want_kind = RUSTICL_WGL_KIND_NONE;

      if (display_count > 1) {
         want_error = CL_INVALID_OPERATION;
      } else if (!gl_context) {
         want_error = 0;
      } else if (egl_display || glx_display) {
         want_error = CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR;
      } else {
         want_error = 0;
         want_kind = RUSTICL_WGL_KIND_WGL;
      }

      p = props(gl_context, egl_display, glx_display, wgl_hdc);
      r = rusticl_wgl_check_props(&p);
      CHECK(r.error == want_error,
            "combination %u returned %d, want %d", bits, r.error, want_error);
      if (want_error == 0) {
         CHECK(r.kind == want_kind, "combination %u returned kind %d, want %d",
               bits, r.kind, want_kind);
      } else {
         CHECK(r.reason != NULL, "combination %u was rejected without a reason",
               bits);
      }
   }

   /* 拒绝原因要能看出是哪个属性。EGL 与 GLX 两支各写名字，两个以上显示属性说
    * "more than one" */
   p = props(true, true, false, false);
   r = rusticl_wgl_check_props(&p);
   CHECK(r.reason != NULL && strstr(r.reason, "EGL") != NULL,
         "the EGL rejection does not name EGL");

   p = props(true, false, true, false);
   r = rusticl_wgl_check_props(&p);
   CHECK(r.reason != NULL && strstr(r.reason, "GLX") != NULL,
         "the GLX rejection does not name GLX");

   p = props(true, true, true, false);
   r = rusticl_wgl_check_props(&p);
   CHECK(r.reason != NULL && strstr(r.reason, "more than one") != NULL,
         "the multi-display rejection does not say why");

   /* 空指针 */
   r = rusticl_wgl_check_props(NULL);
   CHECK(r.error == RUSTICL_WGL_CL_INVALID_VALUE,
         "a NULL property table returned %d", r.error);
   CHECK(r.reason != NULL && strstr(r.reason, "NULL") != NULL,
         "the NULL rejection does not say why");
}

static void
test_interop_errors(void)
{
   CHECK(rusticl_wgl_interop_to_cl(MESA_GLINTEROP_SUCCESS) == 0,
         "SUCCESS did not map to 0");
   CHECK(rusticl_wgl_interop_to_cl(MESA_GLINTEROP_OUT_OF_RESOURCES) ==
            CL_OUT_OF_RESOURCES,
         "OUT_OF_RESOURCES mapped to %d",
         rusticl_wgl_interop_to_cl(MESA_GLINTEROP_OUT_OF_RESOURCES));
   CHECK(rusticl_wgl_interop_to_cl(MESA_GLINTEROP_OUT_OF_HOST_MEMORY) ==
            CL_OUT_OF_HOST_MEMORY,
         "OUT_OF_HOST_MEMORY mapped to %d",
         rusticl_wgl_interop_to_cl(MESA_GLINTEROP_OUT_OF_HOST_MEMORY));
   CHECK(rusticl_wgl_interop_to_cl(MESA_GLINTEROP_INVALID_OPERATION) ==
            CL_INVALID_OPERATION,
         "INVALID_OPERATION mapped to %d",
         rusticl_wgl_interop_to_cl(MESA_GLINTEROP_INVALID_OPERATION));
   CHECK(rusticl_wgl_interop_to_cl(MESA_GLINTEROP_INVALID_CONTEXT) ==
            CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR,
         "INVALID_CONTEXT mapped to %d",
         rusticl_wgl_interop_to_cl(MESA_GLINTEROP_INVALID_CONTEXT));
   CHECK(rusticl_wgl_interop_to_cl(MESA_GLINTEROP_INVALID_DISPLAY) ==
            CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR,
         "INVALID_DISPLAY mapped to %d",
         rusticl_wgl_interop_to_cl(MESA_GLINTEROP_INVALID_DISPLAY));
   CHECK(rusticl_wgl_interop_to_cl(MESA_GLINTEROP_INVALID_TARGET) ==
            CL_INVALID_GL_OBJECT,
         "INVALID_TARGET mapped to %d",
         rusticl_wgl_interop_to_cl(MESA_GLINTEROP_INVALID_TARGET));
   CHECK(rusticl_wgl_interop_to_cl(MESA_GLINTEROP_INVALID_OBJECT) ==
            CL_INVALID_GL_OBJECT,
         "INVALID_OBJECT mapped to %d",
         rusticl_wgl_interop_to_cl(MESA_GLINTEROP_INVALID_OBJECT));
   CHECK(rusticl_wgl_interop_to_cl(MESA_GLINTEROP_INVALID_MIP_LEVEL) ==
            CL_INVALID_MIP_LEVEL,
         "INVALID_MIP_LEVEL mapped to %d",
         rusticl_wgl_interop_to_cl(MESA_GLINTEROP_INVALID_MIP_LEVEL));

   /* 上游 core/gl.rs 的 interop_to_cl_error 对这三项走 default，回主机内存不足 */
   CHECK(rusticl_wgl_interop_to_cl(MESA_GLINTEROP_INVALID_VERSION) ==
            CL_OUT_OF_HOST_MEMORY,
         "INVALID_VERSION mapped to %d",
         rusticl_wgl_interop_to_cl(MESA_GLINTEROP_INVALID_VERSION));
   CHECK(rusticl_wgl_interop_to_cl(MESA_GLINTEROP_UNSUPPORTED) ==
            CL_OUT_OF_HOST_MEMORY,
         "UNSUPPORTED mapped to %d",
         rusticl_wgl_interop_to_cl(MESA_GLINTEROP_UNSUPPORTED));
   CHECK(rusticl_wgl_interop_to_cl(12345) == CL_OUT_OF_HOST_MEMORY,
         "an unknown code mapped to %d", rusticl_wgl_interop_to_cl(12345));
}

int
main(void)
{
   test_error_constants();
   test_props();
   test_interop_errors();

   if (failures) {
      printf("rusticl_wgl: %d failure(s)\n", failures);
      return 1;
   }
   printf("rusticl_wgl: all checks passed\n");
   return 0;
}
