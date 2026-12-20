/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * cl_khr_gl_sharing 在 Windows 上的 WGL 入口与判定。
 *
 * 三个 wglMesaGLInterop* 入口是 mesa 的 GL 互操作扩展，要从 opengl32.dll 经
 * wglGetProcAddress 取；两个 GL 同步函数（glClientWaitSync、glDeleteSync）同样从那里取。
 * 取入口要调用线程有当前 WGL 上下文，所以 C 侧在第一次取到时把入口记下来，之后即使
 * 调用线程没有当前上下文也照样能用（取得与释放 OpenCL 对象不要求 GL 上下文是当前
 * 的）。Rust 侧不直接碰 opengl32.dll 与 Windows 头，统一走本头的声明与 rusticl_wgl.c
 * 的实现。
 *
 * 判定写成只依赖标准头与 mesa_glinterop.h 的纯函数（属性组合、互操作返回码到 OpenCL
 * 错误码的换算、GLsync 等待结果的处理），主机单测 rusticl_wgl_test.c 与
 * rusticl_wgl_sync_test.c 直接包含。原因文字用英文，Rust 侧补对象名、字段名与取值。
 */
// 文档：CMP-FEAT-GLSH、CMP-RCL-POSIX

#ifndef RUSTICL_WGL_H
#define RUSTICL_WGL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* MESA_GLINTEROP_* 错误码与 GLsync：判定的输入输出与 mesa 的接口对齐 */
#include "GL/mesa_glinterop.h"

/* OpenCL 错误码（include/CL/cl.h 的 cl.h）。本头只依赖标准头，取值照 cl.h 抄一份，
 * 单测逐个对照 cl.h 的原值 */
#define RUSTICL_WGL_CL_OUT_OF_RESOURCES (-5)
#define RUSTICL_WGL_CL_OUT_OF_HOST_MEMORY (-6)
#define RUSTICL_WGL_CL_INVALID_VALUE (-30)
#define RUSTICL_WGL_CL_INVALID_OPERATION (-59)
#define RUSTICL_WGL_CL_INVALID_GL_OBJECT (-60)
#define RUSTICL_WGL_CL_INVALID_MIP_LEVEL (-62)
#define RUSTICL_WGL_CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR (-1000)

/* 属性组合的结论：没有要共享的 GL 上下文，或走 WGL 一支 */
#define RUSTICL_WGL_KIND_NONE 0
#define RUSTICL_WGL_KIND_WGL 1

/* clCreateContext 与 clGetGLContextInfoKHR 的上下文属性里与 GL 共享有关的部分。四个布尔
 * 表示对应属性是不是非缺省值（非 NULL）；CGL share group 不在 Windows 上收，属性循环按
 * 不认识的属性名拒绝。 */
struct rusticl_wgl_props {
   bool has_gl_context;   /* CL_GL_CONTEXT_KHR */
   bool has_egl_display;  /* CL_EGL_DISPLAY_KHR */
   bool has_glx_display;  /* CL_GLX_DISPLAY_KHR */
   bool has_wgl_hdc;      /* CL_WGL_HDC_KHR */
};

/* 结论。error 为 0 时 kind 是 RUSTICL_WGL_KIND_*；error 非 0 时 reason 是一句英文原因，
 * 调用方写日志后按 error 返回。 */
struct rusticl_wgl_props_check {
   int error;
   int kind;
   const char *reason;
};

/* 属性组合的判定。次序照规范与上游 GLCtxManager::new：
 *   - 两个以上的显示属性（CL_EGL_DISPLAY_KHR、CL_GLX_DISPLAY_KHR、CL_WGL_HDC_KHR）非
 *     缺省时返回 CL_INVALID_OPERATION
 *     [参考: OpenCL 规范 opencl_platform_layer.asciidoc]；
 *   - 没有 CL_GL_CONTEXT_KHR 时没有要共享的上下文，返回 KIND_NONE、不报错；
 *   - Windows 上 EGL 与 GLX 两支不提供，返回 CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR；
 *   - 其余走 WGL。CL_WGL_HDC_KHR 缺省时由调用方取 wglGetCurrentDC。 */
static inline struct rusticl_wgl_props_check
rusticl_wgl_check_props(const struct rusticl_wgl_props *props)
{
   struct rusticl_wgl_props_check out = { 0, RUSTICL_WGL_KIND_NONE, NULL };
   unsigned display_count;

   if (props == NULL) {
      out.error = RUSTICL_WGL_CL_INVALID_VALUE;
      out.reason = "context properties are NULL";
      return out;
   }

   display_count = (props->has_egl_display ? 1u : 0u) +
                    (props->has_glx_display ? 1u : 0u) +
                    (props->has_wgl_hdc ? 1u : 0u);
   if (display_count > 1) {
      out.error = RUSTICL_WGL_CL_INVALID_OPERATION;
      out.reason = "more than one of CL_EGL_DISPLAY_KHR, CL_GLX_DISPLAY_KHR and "
                   "CL_WGL_HDC_KHR is set";
      return out;
   }

   if (!props->has_gl_context)
      return out;

   if (props->has_egl_display) {
      out.error = RUSTICL_WGL_CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR;
      out.reason = "the EGL display binding is not supported on Windows";
      return out;
   }

   if (props->has_glx_display) {
      out.error = RUSTICL_WGL_CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR;
      out.reason = "the GLX display binding is not supported on Windows";
      return out;
   }

   out.kind = RUSTICL_WGL_KIND_WGL;
   return out;
}

/* MESA_GLINTEROP_* 到 OpenCL 错误码的换算，与上游 core/gl.rs 的 interop_to_cl_error
 * 逐项相同：成功是 0；资源与主机内存两类各对应同名错误；上下文与显示无效表示共享组无效；
 * 目标与对象无效对应 CL_INVALID_GL_OBJECT；级数对应 CL_INVALID_MIP_LEVEL；其余（含
 * MESA_GLINTEROP_INVALID_VERSION、UNSUPPORTED 与不认识的值）照上游回
 * CL_OUT_OF_HOST_MEMORY。 */
static inline int
rusticl_wgl_interop_to_cl(int error)
{
   switch (error) {
   case MESA_GLINTEROP_SUCCESS:
      return 0;
   case MESA_GLINTEROP_OUT_OF_RESOURCES:
      return RUSTICL_WGL_CL_OUT_OF_RESOURCES;
   case MESA_GLINTEROP_OUT_OF_HOST_MEMORY:
      return RUSTICL_WGL_CL_OUT_OF_HOST_MEMORY;
   case MESA_GLINTEROP_INVALID_OPERATION:
      return RUSTICL_WGL_CL_INVALID_OPERATION;
   case MESA_GLINTEROP_INVALID_CONTEXT:
   case MESA_GLINTEROP_INVALID_DISPLAY:
      return RUSTICL_WGL_CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR;
   case MESA_GLINTEROP_INVALID_TARGET:
   case MESA_GLINTEROP_INVALID_OBJECT:
      return RUSTICL_WGL_CL_INVALID_GL_OBJECT;
   case MESA_GLINTEROP_INVALID_MIP_LEVEL:
      return RUSTICL_WGL_CL_INVALID_MIP_LEVEL;
   default:
      return RUSTICL_WGL_CL_OUT_OF_HOST_MEMORY;
   }
}

/* glClientWaitSync 的结果（GL/gl.h 的取值）。GL_TIMEOUT_EXPIRED 在不限时的等待里
 * 不会出现，出现时再等一次；其余三值以外的值按失败处理。 */
#define RUSTICL_WGL_GL_ALREADY_SIGNALED 0x911Au
#define RUSTICL_WGL_GL_TIMEOUT_EXPIRED 0x911Bu
#define RUSTICL_WGL_GL_CONDITION_SATISFIED 0x911Cu
#define RUSTICL_WGL_GL_WAIT_FAILED 0x911Du

/* glClientWaitSync 的 flags：发完等待前把此前的 GL 命令推下去 */
#define RUSTICL_WGL_SYNC_FLUSH_COMMANDS_BIT 0x00000001u

/* 一次 glClientWaitSync 之后该做什么：等完、再等一次、失败 */
#define RUSTICL_WGL_WAIT_DONE 0
#define RUSTICL_WGL_WAIT_RETRY 1
#define RUSTICL_WGL_WAIT_FAILED 2

/* glClientWaitSync 的返回值怎么处理。不限时的等待只看前三个成功的返回值与
 * GL_WAIT_FAILED，表外的值按失败处理（不再等，避免死循环）。 */
static inline int
rusticl_wgl_wait_action(unsigned result)
{
   switch (result) {
   case RUSTICL_WGL_GL_ALREADY_SIGNALED:
   case RUSTICL_WGL_GL_CONDITION_SATISFIED:
      return RUSTICL_WGL_WAIT_DONE;
   case RUSTICL_WGL_GL_TIMEOUT_EXPIRED:
      return RUSTICL_WGL_WAIT_RETRY;
   case RUSTICL_WGL_GL_WAIT_FAILED:
      return RUSTICL_WGL_WAIT_FAILED;
   default:
      return RUSTICL_WGL_WAIT_FAILED;
   }
}

#ifdef _WIN32
/* GL_TIMEOUT_IGNORED：不限时地等 GLsync */
#define RUSTICL_WGL_TIMEOUT_IGNORED UINT64_MAX

/* 当前线程的 HDC（wglGetCurrentDC）。opengl32.dll 未装载或没有当前上下文时返回 NULL。 */
void *rusticl_wgl_current_dc(void);

/* 三个互操作入口的薄封装。dc 是 HDC，hglrc 是 HGLRC；out、in、resources 指向
 * mesa_glinterop_* 结构，由 Rust 侧的绑定类型给出，C 侧只转交。返回值是 OpenCL 错误码，
 * 0 表示成功。
 *
 * load_reason 在入口取不到时指向一句静态英文原因（含入口名或"没有当前上下文"）；
 * 进入 mesa 之后失败时写 NULL，此时错误码是 MESA_GLINTEROP_* 按上一个函数换算的结果。
 * 调用方用完立即写日志。 */
int rusticl_wgl_query_device_info(void *dc, void *hglrc, void *out,
                                  const char **load_reason);
int rusticl_wgl_export_object(void *dc, void *hglrc, void *in, void *out,
                              const char **load_reason);
int rusticl_wgl_flush_objects(void *dc, void *hglrc, unsigned count,
                              void *resources, void *out,
                              const char **load_reason);

/* glClientWaitSync：返回 GL 的等待结果（GL_ALREADY_SIGNALED、GL_CONDITION_SATISFIED 与
 * GL_TIMEOUT_EXPIRED 等）。入口取不到时返回 GL_WAIT_FAILED，并在 load_reason 写原因。
 * glDeleteSync 没有返回值；入口取不到时什么也不做。
 *
 * glGetError 的封装：glClientWaitSync 返回 GL_WAIT_FAILED 时取一次 GL 的错误码，写进
 * rusticl 的拒绝行。入口取不到时返回 0。 */
unsigned rusticl_wgl_client_wait_sync(void *sync, unsigned flags,
                                      unsigned long long timeout,
                                      const char **load_reason);
void rusticl_wgl_delete_sync(void *sync);
unsigned rusticl_wgl_get_error(void);

/* CloseHandle 的封装：关掉 clCreateFromGL* 导出得到的 NT 句柄副本。句柄为 0 时不做
 * 什么。导入成功或失败之后由 OpenCL 一侧调用一次。 */
void rusticl_wgl_close_handle(uint64_t handle);

/* 进程里有没有可用的 WGL 互操作：opengl32.dll 已装载、导出 wglGetProcAddress 与
 * wglGetCurrentContext 时返回非 0。这一条不要求调用线程有当前上下文（三个
 * wglMesaGLInterop* 入口只能在有上下文时取），所以设备枚举时就能判：没有 opengl32 的
 * 进程给不出 WGL 入口，cl_khr_gl_sharing 不该报出来。 */
int rusticl_wgl_interop_loaded(void);
#endif

#endif /* RUSTICL_WGL_H */
