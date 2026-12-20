// Copyright 2023 Antonio Gomes.
// SPDX-License-Identifier: MIT

use crate::api::icd::*;
use crate::api::types::*;
use crate::core::context::*;
use crate::core::device::*;
use crate::core::format::*;
use crate::core::memory::*;
use crate::core::queue::*;
use crate::core::util::*;

// Windows 上没有 dlsym 取 EGL/GLX 入口，也没有 dmabuf fd 要关；GL 共享走 WGL 一支
#[cfg(not(windows))]
use libc_rust_gen::{close, dlsym};
// Windows 上的 WGL 入口与判定：取 opengl32.dll 的入口在 rusticl_wgl.c，判定是纯函数
#[cfg(windows)]
use mesa_rust_gen::{
    rusticl_wgl_check_props, rusticl_wgl_client_wait_sync, rusticl_wgl_close_handle,
    rusticl_wgl_current_dc, rusticl_wgl_delete_sync, rusticl_wgl_export_object,
    rusticl_wgl_flush_objects, rusticl_wgl_get_error, rusticl_wgl_props,
    rusticl_wgl_query_device_info, rusticl_wgl_wait_action, RUSTICL_WGL_KIND_NONE,
    RUSTICL_WGL_SYNC_FLUSH_COMMANDS_BIT, RUSTICL_WGL_WAIT_DONE, RUSTICL_WGL_WAIT_RETRY,
};
use mesa_rust::pipe::context::RWFlags;
use mesa_rust_gen::pipe_fd_type;
use rusticl_opencl_gen::*;

use mesa_rust::pipe::fence::*;
use mesa_rust::pipe::resource::*;
use mesa_rust::pipe::screen::*;

use std::collections::HashMap;
use std::ffi::CStr;
use std::ffi::CString;
use std::mem;
use std::os::raw::c_void;
use std::ptr;
use std::sync::Arc;

type CLGLMappings = Option<HashMap<PipeResourceOwned, PipeResourceOwned>>;

// GL_TIMEOUT_IGNORED：不限时地等 GLsync。bindgen 不展开 UINT64_MAX 组成的宏，所以在这里
// 写同一取值；WGL 的等待只在不限时时调用。
#[cfg(windows)]
const RUSTICL_GL_TIMEOUT_IGNORED: u64 = u64::MAX;

pub struct XPlatManager {
    #[cfg(glx)]
    glx_get_proc_addr: PFNGLXGETPROCADDRESSPROC,
    egl_get_proc_addr: PFNEGLGETPROCADDRESSPROC,
}

impl Default for XPlatManager {
    fn default() -> Self {
        Self::new()
    }
}

impl XPlatManager {
    pub fn new() -> Self {
        Self {
            #[cfg(glx)]
            glx_get_proc_addr: Self::get_proc_address_func(c"glXGetProcAddress"),
            // Windows 上不取 EGL 入口：EGL 一支不提供，取函数一律回
            // CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR；GL 共享走下面的 WGL 方法。
            #[cfg(windows)]
            egl_get_proc_addr: None,
            #[cfg(not(windows))]
            egl_get_proc_addr: Self::get_proc_address_func(c"eglGetProcAddress"),
        }
    }

    #[cfg(not(windows))]
    fn get_proc_address_func<T>(name: &CStr) -> T {
        unsafe {
            let pfn = dlsym(ptr::null_mut(), name.as_ptr());
            mem::transmute_copy(&pfn)
        }
    }

    #[cfg(glx)]
    unsafe fn get_func_glx(&self, cname: &CStr) -> CLResult<__GLXextFuncPtr> {
        unsafe {
            Ok(self
                .glx_get_proc_addr
                .ok_or(CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR)?(
                cname.as_ptr().cast(),
            ))
        }
    }

    // in theory it should return CLResult<__GLXextFuncPtr> but luckily it's identical
    #[cfg(not(glx))]
    unsafe fn get_func_glx(&self, _: &CStr) -> CLResult<__eglMustCastToProperFunctionPointerType> {
        Err(CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR)
    }

    fn get_func<T>(&self, name: &str) -> CLResult<T> {
        let cname = CString::new(name).unwrap();
        unsafe {
            let raw_func = if name.starts_with("glX") {
                self.get_func_glx(&cname)?
            } else if name.starts_with("egl") {
                self.egl_get_proc_addr
                    .ok_or(CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR)?(
                    cname.as_ptr().cast()
                )
            } else {
                panic!();
            };

            Ok(mem::transmute_copy(&raw_func))
        }
    }

    #[allow(non_snake_case)]
    pub fn MesaGLInteropEGLQueryDeviceInfo(
        &self,
    ) -> CLResult<PFNMESAGLINTEROPEGLQUERYDEVICEINFOPROC> {
        self.get_func::<PFNMESAGLINTEROPEGLQUERYDEVICEINFOPROC>("eglGLInteropQueryDeviceInfoMESA")
    }

    #[allow(non_snake_case)]
    pub fn MesaGLInteropGLXQueryDeviceInfo(
        &self,
    ) -> CLResult<PFNMESAGLINTEROPGLXQUERYDEVICEINFOPROC> {
        self.get_func::<PFNMESAGLINTEROPGLXQUERYDEVICEINFOPROC>("glXGLInteropQueryDeviceInfoMESA")
    }

    #[allow(non_snake_case)]
    pub fn MesaGLInteropEGLExportObject(&self) -> CLResult<PFNMESAGLINTEROPEGLEXPORTOBJECTPROC> {
        self.get_func::<PFNMESAGLINTEROPEGLEXPORTOBJECTPROC>("eglGLInteropExportObjectMESA")
    }

    #[allow(non_snake_case)]
    pub fn MesaGLInteropGLXExportObject(&self) -> CLResult<PFNMESAGLINTEROPGLXEXPORTOBJECTPROC> {
        self.get_func::<PFNMESAGLINTEROPGLXEXPORTOBJECTPROC>("glXGLInteropExportObjectMESA")
    }

    #[allow(non_snake_case)]
    pub fn MesaGLInteropEGLFlushObjects(&self) -> CLResult<PFNMESAGLINTEROPEGLFLUSHOBJECTSPROC> {
        self.get_func::<PFNMESAGLINTEROPEGLFLUSHOBJECTSPROC>("eglGLInteropFlushObjectsMESA")
    }

    #[allow(non_snake_case)]
    pub fn MesaGLInteropGLXFlushObjects(&self) -> CLResult<PFNMESAGLINTEROPGLXFLUSHOBJECTSPROC> {
        self.get_func::<PFNMESAGLINTEROPGLXFLUSHOBJECTSPROC>("glXGLInteropFlushObjectsMESA")
    }

    /// Windows 上取三个 wglMesaGLInterop* 入口与两个 GL 同步函数的那一条路：实现在
    /// rusticl_wgl.c，这里只转交。entry 是调用入口的名字（写日志用）。
    ///
    /// 取入口要调用线程有当前 WGL 上下文，取不到时 C 侧在 reason 里给出 "no current WGL
    /// context on the calling thread" 或缺失的入口名；两处都写成拒绝原因，按
    /// CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR 返回。
    #[cfg(windows)]
    #[allow(non_snake_case)]
    pub fn MesaGLInteropWGLQueryDeviceInfo(
        &self,
        entry: &str,
        dc: *mut c_void,
        gl_context: *mut c_void,
        info: &mut mesa_glinterop_device_info,
    ) -> CLResult<()> {
        let mut load_reason: *const std::os::raw::c_char = ptr::null();

        // SAFETY: dc 是应用交进来的 HDC 或 wglGetCurrentDC 的返回值，gl_context 是
        // CL_GL_CONTEXT_KHR 的原值，info 是本函数调用方持有的可写结构。C 侧只把前两个
        // 转交 wglMesaGLInteropQueryDeviceInfo，并写满 info。
        let err = unsafe {
            rusticl_wgl_query_device_info(
                dc.cast(),
                gl_context.cast(),
                (info as *mut mesa_glinterop_device_info).cast(),
                &mut load_reason,
            )
        };

        if err != 0 {
            let reason = if load_reason.is_null() {
                format!(
                    "wglMesaGLInteropQueryDeviceInfo failed with OpenCL error {}",
                    err
                )
            } else {
                // SAFETY: C 侧回的是以 NUL 结尾的静态英文串
                unsafe { CStr::from_ptr(load_reason) }
                    .to_string_lossy()
                    .into_owned()
            };
            ext_mem_reject(entry, "CL_GL_CONTEXT_KHR", gl_context as i64, &reason);
            return Err(err);
        }

        Ok(())
    }
}

#[allow(clippy::upper_case_acronyms)]
#[derive(PartialEq, Eq)]
enum GLCtx {
    // Windows 上这两支只参与匹配、不构造（入口一律经 WGL），构建时按死代码放行
    #[cfg_attr(windows, allow(dead_code))]
    EGL(EGLDisplay, EGLContext),
    #[cfg_attr(windows, allow(dead_code))]
    GLX(*mut _XDisplay, *mut __GLXcontextRec),
    /// Windows 上的 WGL：HDC 与 HGLRC。两者都是应用交进来的句柄，或 HDC 缺省时取的
    /// wglGetCurrentDC
    #[cfg(windows)]
    WGL(*mut c_void, *mut c_void),
}

pub struct GLCtxManager {
    pub interop_dev_info: mesa_glinterop_device_info,
    pub xplat_manager: XPlatManager,
    gl_ctx: GLCtx,
}

// SAFETY: We do have a few pointers inside [GLCtxManager], but nothing really relevant here:
//  * pointers of the GL/EGL/GLX/WGL context and display, but we don't do much with them
//    except calling into our mesa internal GL sharing extension, which properly locks data.
//  * pointer to the _XDisplay/EGLDisplay/HDC
unsafe impl Send for GLCtxManager {}
unsafe impl Sync for GLCtxManager {}

impl GLCtxManager {
    pub fn new(
        gl_context: *mut c_void,
        glx_display: *mut _XDisplay,
        egl_display: EGLDisplay,
        #[cfg(windows)] wgl_dc: *mut c_void,
        #[cfg(windows)] entry: &'static str,
    ) -> CLResult<Option<Self>> {
        let mut info = mesa_glinterop_device_info {
            version: 4,
            ..Default::default()
        };
        let xplat_manager = XPlatManager::new();

        // Windows：GL 共享经 WGL 的互操作入口。属性组合的判定在 rusticl_wgl.h 的纯函数
        // 里；这里补上没有当前 WGL 上下文、取不到入口与互操作失败的日志。
        #[cfg(windows)]
        {
            let props = rusticl_wgl_props {
                has_gl_context: !gl_context.is_null(),
                has_egl_display: !egl_display.is_null(),
                has_glx_display: !glx_display.is_null(),
                has_wgl_hdc: !wgl_dc.is_null(),
            };
            // SAFETY: props 是本函数的局部结构体，纯函数只读它
            let check = unsafe { rusticl_wgl_check_props(&props) };
            if check.error != 0 {
                let reason = if check.reason.is_null() {
                    "the context properties are not supported"
                } else {
                    // SAFETY: C 侧回的是以 NUL 结尾的静态英文串
                    unsafe { CStr::from_ptr(check.reason) }
                        .to_str()
                        .unwrap_or("the context properties are not supported")
                };
                ext_mem_reject(entry, "cl_context_properties", 0, reason);
                return Err(check.error);
            }

            if check.kind as u32 == RUSTICL_WGL_KIND_NONE {
                return Ok(None);
            }

            // CL_WGL_HDC_KHR 缺省时用调用线程当前的 HDC
            let dc = if wgl_dc.is_null() {
                // SAFETY: 取当前线程的 HDC，没有时返回 NULL，不解引用
                unsafe { rusticl_wgl_current_dc() }
            } else {
                wgl_dc
            };
            if dc.is_null() {
                ext_mem_reject(
                    entry,
                    "CL_WGL_HDC_KHR",
                    0,
                    "no current WGL context on the calling thread",
                );
                return Err(CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR);
            }

            xplat_manager.MesaGLInteropWGLQueryDeviceInfo(
                entry,
                dc,
                gl_context,
                &mut info,
            )?;

            return Ok(Some(GLCtxManager {
                gl_ctx: GLCtx::WGL(dc, gl_context),
                interop_dev_info: info,
                xplat_manager,
            }));
        }

        #[cfg(not(windows))]
        {
            // More than one of the attributes CL_CGL_SHAREGROUP_KHR, CL_EGL_DISPLAY_KHR,
            // CL_GLX_DISPLAY_KHR, and CL_WGL_HDC_KHR is set to a non-default value.
            if !egl_display.is_null() && !glx_display.is_null() {
                return Err(CL_INVALID_OPERATION);
            }

            if gl_context.is_null() {
                return Ok(None);
            }

            if !egl_display.is_null() {
                let egl_query_device_info_func = xplat_manager
                    .MesaGLInteropEGLQueryDeviceInfo()?
                    .ok_or(CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR)?;

                let err = unsafe {
                    egl_query_device_info_func(egl_display.cast(), gl_context.cast(), &mut info)
                };

                if err != MESA_GLINTEROP_SUCCESS as i32 {
                    return Err(interop_to_cl_error(err));
                }

                Ok(Some(GLCtxManager {
                    gl_ctx: GLCtx::EGL(egl_display.cast(), gl_context),
                    interop_dev_info: info,
                    xplat_manager: xplat_manager,
                }))
            } else if !glx_display.is_null() && cfg!(glx) {
                let glx_query_device_info_func = xplat_manager
                    .MesaGLInteropGLXQueryDeviceInfo()?
                    .ok_or(CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR)?;

                let err = unsafe {
                    glx_query_device_info_func(glx_display.cast(), gl_context.cast(), &mut info)
                };

                if err != MESA_GLINTEROP_SUCCESS as i32 {
                    return Err(interop_to_cl_error(err));
                }

                Ok(Some(GLCtxManager {
                    gl_ctx: GLCtx::GLX(glx_display.cast(), gl_context.cast()),
                    interop_dev_info: info,
                    xplat_manager: xplat_manager,
                }))
            } else {
                Err(CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR)
            }
        }
    }

    // object 只在 Windows 的 WGL 拒绝行里用；Linux 的 EGL、GLX 两支沿用上游，拒绝
    // 不写入口名。
    fn do_flush(
        &self,
        exports_in: &mut [mesa_glinterop_export_in],
        object: &str,
    ) -> CLResult<GLFlush> {
        #[cfg(not(windows))]
        let _ = object;
        let mut fd = -1;
        // Windows 上没有 fd：WGL 一支在等待线程上的 GLsync（waited_gl_sync），Linux 两支
        // 返回 fd。这个变量只在 Windows 的 WGL 分支里改。
        #[allow(unused_mut)]
        let mut waited_gl_sync = false;
        let mut flush_out = mesa_glinterop_flush_out {
            version: 1,
            fence_fd: &mut fd,
            ..Default::default()
        };

        match self.gl_ctx {
            GLCtx::EGL(disp, ctx) => {
                let egl_flush_objects_func = self
                    .xplat_manager
                    .MesaGLInteropEGLFlushObjects()?
                    .ok_or(CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR)?;

                let err = unsafe {
                    egl_flush_objects_func(
                        disp.cast(),
                        ctx.cast(),
                        exports_in.len() as u32,
                        exports_in.as_mut_ptr(),
                        &mut flush_out,
                    )
                };

                if err != MESA_GLINTEROP_SUCCESS as i32 {
                    return Err(interop_to_cl_error(err));
                }
            }
            GLCtx::GLX(disp, ctx) => {
                let glx_flush_objects_func = self
                    .xplat_manager
                    .MesaGLInteropGLXFlushObjects()?
                    .ok_or(CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR)?;

                let err = unsafe {
                    glx_flush_objects_func(
                        disp.cast(),
                        ctx.cast(),
                        exports_in.len() as u32,
                        exports_in.as_mut_ptr(),
                        &mut flush_out,
                    )
                };

                if err != MESA_GLINTEROP_SUCCESS as i32 {
                    return Err(interop_to_cl_error(err));
                }
            }
            // Windows：入口在 rusticl_wgl.c，C 侧已经按 CL 错误码换算。只收 GLsync、不收
            // fence_fd：zink 在 Windows 上的 fence_get_fd 取的是 SYNC_FD，Windows 上没有
            // 这种句柄。返回的 GLsync 不为空时在同一线程上等完再删；为空（调用线程没有
            // 当前上下文）不等，规范要求应用已 glFinish。
            #[cfg(windows)]
            GLCtx::WGL(dc, ctx) => {
                let mut sync = ptr::null_mut();
                flush_out.sync = &mut sync;
                flush_out.fence_fd = ptr::null_mut();

                let mut load_reason: *const std::os::raw::c_char = ptr::null();
                // SAFETY: dc 与 ctx 是本上下文建时收的句柄；exports_in 是本函数的可写
                // 切片；sync 是本函数的局部变量；C 侧只把它们转交给
                // wglMesaGLInteropFlushObjects，再由 mesa 填 sync
                let err = unsafe {
                    rusticl_wgl_flush_objects(
                        dc.cast(),
                        ctx.cast(),
                        exports_in.len() as u32,
                        exports_in.as_mut_ptr().cast(),
                        (&mut flush_out as *mut mesa_glinterop_flush_out).cast(),
                        &mut load_reason,
                    )
                };

                if err != 0 {
                    let reason = if load_reason.is_null() {
                        format!(
                            "wglMesaGLInteropFlushObjects failed with OpenCL error {}",
                            err
                        )
                    } else {
                        // SAFETY: C 侧回的是以 NUL 结尾的静态英文串
                        unsafe { CStr::from_ptr(load_reason) }
                            .to_string_lossy()
                            .into_owned()
                    };
                    ext_mem_reject(object, "CL_GL_CONTEXT_KHR", ctx as i64, &reason);
                    return Err(err);
                }

                if !sync.is_null() {
                    waited_gl_sync = true;
                    let mut wait_reason: *const std::os::raw::c_char = ptr::null();
                    loop {
                        // SAFETY: sync 是 mesa 刚建出的 GLsync，由本线程在同一个上下文上
                        // 等待；timeout 是 GL_TIMEOUT_IGNORED（不限时）
                        let result = unsafe {
                            rusticl_wgl_client_wait_sync(
                                sync.cast(),
                                RUSTICL_WGL_SYNC_FLUSH_COMMANDS_BIT,
                                RUSTICL_GL_TIMEOUT_IGNORED,
                                &mut wait_reason,
                            )
                        };
                        // SAFETY: 纯函数，只看一个 GL 返回值
                        let action = unsafe { rusticl_wgl_wait_action(result) };
                        if action == RUSTICL_WGL_WAIT_DONE as i32 {
                            break;
                        }
                        // 不限时的等待不会超时；出现时再等一次
                        if action == RUSTICL_WGL_WAIT_RETRY as i32 {
                            continue;
                        }
                        {
                            let reason = if wait_reason.is_null() {
                                // SAFETY: 纯函数；只在当前线程、当前上下文上取一次
                                let gl_error = unsafe { rusticl_wgl_get_error() };
                                format!(
                                    "glClientWaitSync failed, glGetError = 0x{:04x}",
                                    gl_error
                                )
                            } else {
                                // SAFETY: C 侧回的是以 NUL 结尾的静态英文串
                                unsafe { CStr::from_ptr(wait_reason) }
                                    .to_string_lossy()
                                    .into_owned()
                            };
                            ext_mem_reject(object, "GLsync", sync as i64, &reason);
                            // SAFETY: sync 是本线程刚等到失败的 GLsync，删除一次
                            unsafe { rusticl_wgl_delete_sync(sync.cast()) };
                            return Err(CL_OUT_OF_RESOURCES);
                        }
                    }
                    // SAFETY: 已等到完成的 GLsync，删除一次
                    unsafe { rusticl_wgl_delete_sync(sync.cast()) };
                }
            }
        }

        let fence_fd = if fd != -1 {
            Some(FenceFd { fd: fd })
        } else {
            None
        };

        Ok(GLFlush {
            fence_fd: fence_fd,
            waited_gl_sync: waited_gl_sync,
        })
    }

    pub fn export_object(
        &self,
        cl_ctx: &Arc<Context>,
        target: cl_GLenum,
        flags: u32,
        miplevel: cl_GLint,
        texture: cl_GLuint,
    ) -> CLResult<GLExportManager> {
        let xplat_manager = &self.xplat_manager;
        let mut export_in = mesa_glinterop_export_in {
            version: 2,
            target: target,
            obj: texture,
            miplevel: miplevel as u32,
            access: cl_to_interop_flags(flags),
            ..Default::default()
        };

        let mut export_out = mesa_glinterop_export_out {
            version: 2,
            ..Default::default()
        };

        if let Some(fence_fd) = self.do_flush(&mut [export_in], "export_object")?.fence_fd {
            for dev in &cl_ctx.devs {
                let fence = dev
                    .helper_ctx()
                    .import_fence(&fence_fd, pipe_fd_type::PIPE_FD_TYPE_NATIVE_SYNC)?;
                fence.wait();
            }
        }

        match &self.gl_ctx {
            GLCtx::EGL(disp, ctx) => {
                let egl_export_object_func = xplat_manager
                    .MesaGLInteropEGLExportObject()?
                    .ok_or(CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR)?;

                let err = unsafe {
                    egl_export_object_func(disp.cast(), ctx.cast(), &mut export_in, &mut export_out)
                };

                if err != MESA_GLINTEROP_SUCCESS as i32 {
                    return Err(interop_to_cl_error(err));
                }
            }
            GLCtx::GLX(disp, ctx) => {
                let glx_export_object_func = xplat_manager
                    .MesaGLInteropGLXExportObject()?
                    .ok_or(CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR)?;

                let err = unsafe {
                    glx_export_object_func(disp.cast(), ctx.cast(), &mut export_in, &mut export_out)
                };

                if err != MESA_GLINTEROP_SUCCESS as i32 {
                    return Err(interop_to_cl_error(err));
                }
            }
            // Windows：入口在 rusticl_wgl.c，C 侧已经按 CL 错误码换算。导出结果的 NT
            // 句柄由导入方关闭（后续的导入一单一并处理）。
            #[cfg(windows)]
            GLCtx::WGL(dc, ctx) => {
                let mut load_reason: *const std::os::raw::c_char = ptr::null();
                // SAFETY: dc 与 ctx 是本上下文建时收的句柄；export_in 与 export_out 是
                // 本函数的局部结构体；C 侧只把它们转交给 wglMesaGLInteropExportObject
                let err = unsafe {
                    rusticl_wgl_export_object(
                        dc.cast(),
                        ctx.cast(),
                        (&mut export_in as *mut mesa_glinterop_export_in).cast(),
                        (&mut export_out as *mut mesa_glinterop_export_out).cast(),
                        &mut load_reason,
                    )
                };

                if err != 0 {
                    let reason = if load_reason.is_null() {
                        format!(
                            "wglMesaGLInteropExportObject failed with OpenCL error {}",
                            err
                        )
                    } else {
                        // SAFETY: C 侧回的是以 NUL 结尾的静态英文串
                        unsafe { CStr::from_ptr(load_reason) }
                            .to_string_lossy()
                            .into_owned()
                    };
                    ext_mem_reject(
                        "export_object",
                        "CL_GL_CONTEXT_KHR",
                        *ctx as i64,
                        &reason,
                    );
                    return Err(err);
                }
            }
        }

        // CL_INVALID_GL_OBJECT if bufobj is not a GL buffer object or is a GL buffer
        // object but does not have an existing data store or the size of the buffer is 0.
        if [GL_ARRAY_BUFFER, GL_TEXTURE_BUFFER].contains(&target) && export_out.buf_size == 0 {
            return Err(CL_INVALID_GL_OBJECT);
        }

        Ok(GLExportManager {
            export_in: export_in,
            export_out: export_out,
        })
    }

    pub fn flush(&self, mem_objects: &[Mem]) -> CLResult<GLFlush> {
        let mut exports_in = mem_objects
            .iter()
            .filter_map(|m| m.gl_obj.as_ref())
            .map(|gl_obj| gl_obj.props)
            .collect::<Vec<_>>();

        self.do_flush(&mut exports_in, "clEnqueueAcquireGLObjects")
    }
}

/// 一次 GL 侧的 flush 结果：Linux 两支给出可导入 CL 的 fd；Windows 的 WGL 一支在调用
/// 线程上等完 GLsync（`waited_gl_sync`），没有当前上下文时什么也不等。
pub struct GLFlush {
    pub fence_fd: Option<FenceFd>,
    pub waited_gl_sync: bool,
}

#[derive(Clone)]
pub struct GLMemProps {
    pub height: u32,
    pub depth: u16,
    pub width: u32,
    pub offset: u32,
    pub array_size: u16,
    /// 导出的视图给了几级 mip（`view_numlevels`）。0 表示普通纹理没有填这一项
    /// （mesa 只在纹理视图上设 `Attrib.NumLevels`），导入侧按 1 级处理，并用分配
    /// 大小判多层纹理是否实际有更多级。
    pub mip_levels: u8,
    pub pixel_size: u8,
    pub stride: u32,
}

impl GLMemProps {
    pub fn size(&self) -> usize {
        self.height as usize
            * self.depth as usize
            * self.array_size as usize
            * self.width as usize
            * self.pixel_size as usize
    }
}

pub struct GLExportManager {
    pub export_in: mesa_glinterop_export_in,
    pub export_out: mesa_glinterop_export_out,
}

impl GLExportManager {
    /// 关掉导出的 NT 句柄副本。Windows 上一份导出只交出一个句柄，导入成功之后由
    /// `from_gl` 调用一次；导入失败时 `Drop` 调用。句柄已关时不再关。
    #[cfg(windows)]
    pub fn close_win32_handle(&mut self) {
        let handle = self.export_out.win32_handle;
        if !handle.is_null() {
            // SAFETY: 句柄是 wglMesaGLInteropExportObject 交出的、归调用方关闭的副本
            unsafe { rusticl_wgl_close_handle(handle as usize as u64) };
            self.export_out.win32_handle = ptr::null_mut();
        }
    }

    pub fn get_gl_mem_props(&self) -> CLResult<GLMemProps> {
        let pixel_size = if self.is_gl_buffer() {
            1
        } else {
            format_from_gl(self.export_out.internal_format)
                .ok_or(CL_OUT_OF_HOST_MEMORY)?
                .pixel_size()
                .unwrap()
        };

        let mut height = self.export_out.height;
        let mut depth = self.export_out.depth as u16;
        let mut width = self.export_out.width;
        let mut array_size = 1;
        let mut offset = 0;

        // some fixups
        match self.export_in.target {
            GL_TEXTURE_1D_ARRAY => {
                array_size = height as u16;
                height = 1;
                depth = 1;
            }
            GL_TEXTURE_2D_ARRAY => {
                array_size = depth;
                depth = 1;
            }
            GL_ARRAY_BUFFER | GL_TEXTURE_BUFFER => {
                array_size = 1;
                width = self.export_out.buf_size as u32;
                offset = self.export_out.buf_offset as u32;
                height = 1;
                depth = 1;
            }
            _ => {}
        }
        if is_cube_map_face(self.export_in.target) {
            array_size = 6;
        }

        // 0 是普通纹理（mesa 只给纹理视图填 Attrib.NumLevels），按 1 级处理；多层
        // 纹理实际有几级由 panfrost 按分配大小判。
        let mip_levels = if self.export_out.view_numlevels == 0 {
            1
        } else {
            self.export_out.view_numlevels.min(u8::MAX as u32) as u8
        };

        Ok(GLMemProps {
            height: height,
            depth: depth,
            width: width,
            offset: offset,
            array_size: array_size,
            mip_levels: mip_levels,
            pixel_size: pixel_size,
            stride: self.export_out.stride,
        })
    }

    pub fn is_gl_buffer(&self) -> bool {
        self.export_out.internal_format == GL_NONE
    }
}

impl Drop for GLExportManager {
    fn drop(&mut self) {
        // Windows 上导出交出的是 NT 句柄副本，导入成功之后已经关掉；导入失败时在这里
        // 关。Linux 上关 dmabuf fd。
        #[cfg(windows)]
        self.close_win32_handle();
        #[cfg(not(windows))]
        unsafe {
            close(self.export_out.dmabuf_fd);
        }
    }
}

pub struct GLObject {
    pub props: mesa_glinterop_export_in,
    pub shadow_map: CLGLMappings,
}

// SAFETY: We never use the pointer inside mesa_glinterop_export_in for anything.
unsafe impl Send for GLObject {}
unsafe impl Sync for GLObject {}

impl GLObject {
    pub fn cl_gl_type(&self) -> CLResult<cl_gl_object_type> {
        Ok(match self.props.target {
            GL_ARRAY_BUFFER => CL_GL_OBJECT_BUFFER,
            GL_TEXTURE_BUFFER => CL_GL_OBJECT_TEXTURE_BUFFER,
            GL_RENDERBUFFER => CL_GL_OBJECT_RENDERBUFFER,
            GL_TEXTURE_1D => CL_GL_OBJECT_TEXTURE1D,
            GL_TEXTURE_1D_ARRAY => CL_GL_OBJECT_TEXTURE1D_ARRAY,
            GL_TEXTURE_CUBE_MAP_NEGATIVE_X
            | GL_TEXTURE_CUBE_MAP_NEGATIVE_Y
            | GL_TEXTURE_CUBE_MAP_NEGATIVE_Z
            | GL_TEXTURE_CUBE_MAP_POSITIVE_X
            | GL_TEXTURE_CUBE_MAP_POSITIVE_Y
            | GL_TEXTURE_CUBE_MAP_POSITIVE_Z
            | GL_TEXTURE_2D
            | GL_TEXTURE_RECTANGLE => CL_GL_OBJECT_TEXTURE2D,
            GL_TEXTURE_2D_ARRAY => CL_GL_OBJECT_TEXTURE2D_ARRAY,
            GL_TEXTURE_3D => CL_GL_OBJECT_TEXTURE3D,
            _ => return Err(CL_INVALID_VALUE),
        })
    }

    pub fn cl_mem_type(&self) -> CLResult<cl_mem_object_type> {
        mem_type_from_gl(self.props.target)
    }

    pub fn name(&self) -> cl_GLuint {
        self.props.obj
    }

    pub fn target(&self) -> cl_GLuint {
        self.props.target
    }
}

pub fn create_shadow_slice(
    cube_map: &HashMap<&'static Device, PipeResourceOwned>,
    image_format: cl_image_format,
) -> CLResult<HashMap<&'static Device, PipeResourceOwned>> {
    let mut slice = HashMap::new();

    for (dev, imported_gl_res) in cube_map {
        let width = imported_gl_res.width();
        let height = imported_gl_res.height();

        let shadow = dev
            .screen()
            .resource_create_texture(
                width,
                height,
                1,
                1,
                cl_mem_type_to_texture_target(CL_MEM_OBJECT_IMAGE2D),
                image_format.to_pipe_format().unwrap(),
                ResourceType::Normal,
                false,
            )
            .ok_or(CL_OUT_OF_HOST_MEMORY)?;

        slice.insert(*dev, shadow);
    }

    Ok(slice)
}

pub fn copy_cube_to_slice(ctx: &QueueContext, mem_objects: &[Mem]) -> CLResult<()> {
    for mem in mem_objects {
        let Mem::Image(image) = mem else {
            continue;
        };
        let gl_obj = image.gl_obj.as_ref().unwrap();
        if !is_cube_map_face(gl_obj.target()) {
            continue;
        }
        let width = image.image_desc.image_width;
        let height = image.image_desc.image_height;

        // Fill in values for doing the copy
        let idx = get_array_slice_idx(gl_obj.target());
        let src_origin = CLVec::<usize>::new([0, 0, idx]);
        let dst_offset: [u32; 3] = [0, 0, 0];
        let region = CLVec::<usize>::new([width, height, 1]);
        let src_bx = create_pipe_box(src_origin, region, CL_MEM_OBJECT_IMAGE2D_ARRAY)?;

        let cl_res = image.get_res_for_access(ctx, RWFlags::WR)?;
        let gl_res = gl_obj.shadow_map.as_ref().unwrap().get(cl_res).unwrap();

        ctx.resource_copy_texture(gl_res, cl_res, &dst_offset, &src_bx);
    }

    Ok(())
}

pub fn copy_slice_to_cube(ctx: &QueueContext, mem_objects: &[Mem]) -> CLResult<()> {
    for mem in mem_objects {
        let Mem::Image(image) = mem else {
            continue;
        };
        let gl_obj = image.gl_obj.as_ref().unwrap();
        if !is_cube_map_face(gl_obj.target()) {
            continue;
        }
        let width = image.image_desc.image_width;
        let height = image.image_desc.image_height;

        // Fill in values for doing the copy
        let idx = get_array_slice_idx(gl_obj.target()) as u32;
        let src_origin = CLVec::<usize>::new([0, 0, 0]);
        let dst_offset: [u32; 3] = [0, 0, idx];
        let region = CLVec::<usize>::new([width, height, 1]);
        let src_bx = create_pipe_box(src_origin, region, CL_MEM_OBJECT_IMAGE2D_ARRAY)?;

        let cl_res = image.get_res_for_access(ctx, RWFlags::WR)?;
        let gl_res = gl_obj.shadow_map.as_ref().unwrap().get(cl_res).unwrap();

        ctx.resource_copy_texture(cl_res, gl_res, &dst_offset, &src_bx);
    }

    Ok(())
}

/// 把 16 字节的设备 UUID 写成 `xx:xx:...` 的十六进制串，日志里同时写出两边的值再比对。
pub fn uuid_hex(uuid: &[std::ffi::c_char; UUID_SIZE]) -> String {
    use std::fmt::Write;

    let mut out = String::with_capacity(UUID_SIZE * 3);
    for (i, byte) in uuid.iter().enumerate() {
        if i > 0 {
            out.push(':');
        }
        write!(out, "{:02x}", *byte as u8).unwrap();
    }
    out
}

pub fn interop_to_cl_error(error: i32) -> CLError {
    match error.try_into().unwrap() {
        MESA_GLINTEROP_OUT_OF_RESOURCES => CL_OUT_OF_RESOURCES,
        MESA_GLINTEROP_OUT_OF_HOST_MEMORY => CL_OUT_OF_HOST_MEMORY,
        MESA_GLINTEROP_INVALID_OPERATION => CL_INVALID_OPERATION,
        MESA_GLINTEROP_INVALID_CONTEXT | MESA_GLINTEROP_INVALID_DISPLAY => {
            CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR
        }
        MESA_GLINTEROP_INVALID_TARGET | MESA_GLINTEROP_INVALID_OBJECT => CL_INVALID_GL_OBJECT,
        MESA_GLINTEROP_INVALID_MIP_LEVEL => CL_INVALID_MIP_LEVEL,
        _ => CL_OUT_OF_HOST_MEMORY,
    }
}

pub fn cl_to_interop_flags(flags: u32) -> u32 {
    // MSVC 目标上 bindgen 把 mesa_glinterop_access 取成 i32，Linux 上是 u32，
    // 这里显式转换让两边都成立（Linux 上是空转换）。
    match flags {
        CL_MEM_READ_WRITE => MESA_GLINTEROP_ACCESS_READ_WRITE as u32,
        CL_MEM_READ_ONLY => MESA_GLINTEROP_ACCESS_READ_ONLY as u32,
        CL_MEM_WRITE_ONLY => MESA_GLINTEROP_ACCESS_WRITE_ONLY as u32,
        _ => 0,
    }
}

pub fn mem_type_from_gl(target: u32) -> CLResult<cl_mem_object_type> {
    Ok(match target {
        GL_ARRAY_BUFFER => CL_MEM_OBJECT_BUFFER,
        GL_TEXTURE_BUFFER => CL_MEM_OBJECT_IMAGE1D_BUFFER,
        GL_TEXTURE_1D => CL_MEM_OBJECT_IMAGE1D,
        GL_TEXTURE_1D_ARRAY => CL_MEM_OBJECT_IMAGE1D_ARRAY,
        GL_TEXTURE_CUBE_MAP_NEGATIVE_X
        | GL_TEXTURE_CUBE_MAP_NEGATIVE_Y
        | GL_TEXTURE_CUBE_MAP_NEGATIVE_Z
        | GL_TEXTURE_CUBE_MAP_POSITIVE_X
        | GL_TEXTURE_CUBE_MAP_POSITIVE_Y
        | GL_TEXTURE_CUBE_MAP_POSITIVE_Z
        | GL_TEXTURE_2D
        | GL_TEXTURE_RECTANGLE
        | GL_RENDERBUFFER => CL_MEM_OBJECT_IMAGE2D,
        GL_TEXTURE_2D_ARRAY => CL_MEM_OBJECT_IMAGE2D_ARRAY,
        GL_TEXTURE_3D => CL_MEM_OBJECT_IMAGE3D,
        _ => return Err(CL_INVALID_VALUE),
    })
}

pub fn is_valid_gl_texture(target: u32) -> bool {
    matches!(
        target,
        GL_TEXTURE_1D
            | GL_TEXTURE_1D_ARRAY
            | GL_TEXTURE_BUFFER
            | GL_TEXTURE_2D_ARRAY
            | GL_TEXTURE_3D
    ) || is_valid_gl_texture_2d(target)
}

pub fn is_valid_gl_texture_2d(target: u32) -> bool {
    matches!(
        target,
        GL_TEXTURE_2D
            | GL_TEXTURE_RECTANGLE
            | GL_TEXTURE_CUBE_MAP_NEGATIVE_X
            | GL_TEXTURE_CUBE_MAP_NEGATIVE_Y
            | GL_TEXTURE_CUBE_MAP_NEGATIVE_Z
            | GL_TEXTURE_CUBE_MAP_POSITIVE_X
            | GL_TEXTURE_CUBE_MAP_POSITIVE_Y
            | GL_TEXTURE_CUBE_MAP_POSITIVE_Z
    )
}

pub fn get_array_slice_idx(target: u32) -> usize {
    match target {
        GL_TEXTURE_CUBE_MAP_NEGATIVE_X
        | GL_TEXTURE_CUBE_MAP_NEGATIVE_Y
        | GL_TEXTURE_CUBE_MAP_NEGATIVE_Z
        | GL_TEXTURE_CUBE_MAP_POSITIVE_X
        | GL_TEXTURE_CUBE_MAP_POSITIVE_Y
        | GL_TEXTURE_CUBE_MAP_POSITIVE_Z => (target - GL_TEXTURE_CUBE_MAP_POSITIVE_X) as usize,
        _ => 0,
    }
}

pub fn is_cube_map_face(target: u32) -> bool {
    matches!(
        target,
        GL_TEXTURE_CUBE_MAP_NEGATIVE_X
            | GL_TEXTURE_CUBE_MAP_NEGATIVE_Y
            | GL_TEXTURE_CUBE_MAP_NEGATIVE_Z
            | GL_TEXTURE_CUBE_MAP_POSITIVE_X
            | GL_TEXTURE_CUBE_MAP_POSITIVE_Y
            | GL_TEXTURE_CUBE_MAP_POSITIVE_Z
    )
}
