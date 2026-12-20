// Copyright 2020 Red Hat.
// SPDX-License-Identifier: MIT

use crate::api::icd::*;
use crate::api::types::*;
use crate::api::util::*;
use crate::core::context::*;
// cl_khr_d3d10_sharing、cl_khr_d3d11_sharing、cl_khr_dx9_media_sharing：上下文属性交进来的
// 设备指针的持有者，只有 Windows 有这些模块
#[cfg(windows)]
use crate::core::d3d10::{self, D3D10DeviceRef};
#[cfg(windows)]
use crate::core::d3d11::D3D11DeviceRef;
#[cfg(windows)]
use crate::core::dx9::{self, D3D9AdapterRef};
use crate::core::device::*;
use crate::core::gl::*;
use crate::core::platform::*;

use mesa_rust::pipe::screen::UUID_SIZE;
use mesa_rust_util::properties::Properties;
use rusticl_opencl_gen::*;
use rusticl_proc_macros::cl_entrypoint;
use rusticl_proc_macros::cl_info_entrypoint;

use std::ffi::c_char;
use std::ffi::c_void;
use std::ptr;
use std::slice;

#[cl_info_entrypoint(clGetContextInfo)]
unsafe impl CLInfo<cl_context_info> for cl_context {
    fn query(&self, q: cl_context_info, v: CLInfoValue) -> CLResult<CLInfoRes> {
        let ctx = Context::ref_from_raw(*self)?;
        match q {
            CL_CONTEXT_DEVICES => {
                v.write_iter::<cl_device_id>(ctx.devs.iter().map(|&d| cl_device_id::from_ptr(d)))
            }
            CL_CONTEXT_NUM_DEVICES => v.write::<cl_uint>(ctx.devs.len() as u32),
            // need to return None if no properties exist
            CL_CONTEXT_PROPERTIES => v.write::<&Properties<cl_context_properties>>(&ctx.properties),
            CL_CONTEXT_REFERENCE_COUNT => v.write::<cl_uint>(Context::refcnt(*self)?),
            // 三个 D3D9 适配器键只在扩展报出（RUSTICL_FEATURES=dx9）时认，没开开关时与不
            // 认识的查询项一样返回 CL_INVALID_VALUE，并写一行原因
            #[cfg(windows)]
            CL_CONTEXT_ADAPTER_D3D9_KHR | CL_CONTEXT_ADAPTER_D3D9EX_KHR
                | CL_CONTEXT_ADAPTER_DXVA_KHR
                if !Platform::features().d3d9 =>
            {
                crate::core::memory::ext_mem_reject(
                    "clGetContextInfo",
                    "param_name",
                    q as i64,
                    "cl_khr_dx9_media_sharing is not enabled (RUSTICL_FEATURES does not contain dx9)",
                );
                Err(CL_INVALID_VALUE)
            }
            // 三个 D3D9 适配器键只是 clCreateContext 的属性名，不在 clGetContextInfo 的查询项
            // 表里，按不认识的查询项返回 CL_INVALID_VALUE。单写一行原因，避免应用照 cl_dx9
            // 头的分组查它时看不出为什么被拒。应用经 CL_CONTEXT_PROPERTIES 读回建上下文时
            // 给的设备 [参考: OpenCL 规范 opencl_platform_layer.asciidoc]
            #[cfg(windows)]
            CL_CONTEXT_ADAPTER_D3D9_KHR => {
                crate::core::memory::ext_mem_reject(
                    "clGetContextInfo",
                    "param_name",
                    q as i64,
                    "CL_CONTEXT_ADAPTER_D3D9_KHR is a clCreateContext property, not a clGetContextInfo query; read CL_CONTEXT_PROPERTIES",
                );
                Err(CL_INVALID_VALUE)
            }
            #[cfg(windows)]
            CL_CONTEXT_ADAPTER_D3D9EX_KHR => {
                crate::core::memory::ext_mem_reject(
                    "clGetContextInfo",
                    "param_name",
                    q as i64,
                    "CL_CONTEXT_ADAPTER_D3D9EX_KHR is a clCreateContext property, not a clGetContextInfo query; read CL_CONTEXT_PROPERTIES",
                );
                Err(CL_INVALID_VALUE)
            }
            #[cfg(windows)]
            CL_CONTEXT_ADAPTER_DXVA_KHR => {
                crate::core::memory::ext_mem_reject(
                    "clGetContextInfo",
                    "param_name",
                    q as i64,
                    "CL_CONTEXT_ADAPTER_DXVA_KHR is a clCreateContext property, not a clGetContextInfo query; read CL_CONTEXT_PROPERTIES",
                );
                Err(CL_INVALID_VALUE)
            }
            // cl_khr_d3d10_sharing 的查询项只在扩展报出（RUSTICL_FEATURES=d3d10）时认，
            // 没开开关时与不认识的查询项一样返回 CL_INVALID_VALUE，并写一行原因
            #[cfg(windows)]
            CL_CONTEXT_D3D10_PREFER_SHARED_RESOURCES_KHR
                if !Platform::features().d3d10 =>
            {
                crate::core::memory::ext_mem_reject(
                    "clGetContextInfo",
                    "param_name",
                    q as i64,
                    "cl_khr_d3d10_sharing is not enabled (RUSTICL_FEATURES does not contain d3d10)",
                );
                Err(CL_INVALID_VALUE)
            }
            // cl_khr_d3d10_sharing：本实现只收共享资源，所以恒定返回 CL_TRUE
            #[cfg(windows)]
            CL_CONTEXT_D3D10_PREFER_SHARED_RESOURCES_KHR => v.write::<cl_bool>(CL_TRUE),
            // CL_CONTEXT_D3D10_DEVICE_KHR 只是 clCreateContext 的属性名，不在
            // clGetContextInfo 的查询项表里，按不认识的查询项返回 CL_INVALID_VALUE。单写一行
            // 原因，避免应用照 cl_d3d10.h 的分组查它时看不出为什么被拒
            // [参考: OpenCL 规范 opencl_platform_layer.asciidoc]
            #[cfg(windows)]
            CL_CONTEXT_D3D10_DEVICE_KHR => {
                crate::core::memory::ext_mem_reject(
                    "clGetContextInfo",
                    "param_name",
                    q as i64,
                    "CL_CONTEXT_D3D10_DEVICE_KHR is a clCreateContext property, not a clGetContextInfo query; read CL_CONTEXT_PROPERTIES",
                );
                Err(CL_INVALID_VALUE)
            }
            // cl_khr_d3d11_sharing 的查询项只在扩展报出时认（Windows 上缺省报，
            // RUSTICL_FEATURES=d3d11=0 关掉），没报时与不认识的查询项一样回
            // CL_INVALID_VALUE，并写一行原因
            #[cfg(windows)]
            CL_CONTEXT_D3D11_PREFER_SHARED_RESOURCES_KHR if !Platform::features().d3d11 => {
                crate::core::memory::ext_mem_reject(
                    "clGetContextInfo",
                    "param_name",
                    q as i64,
                    "cl_khr_d3d11_sharing is not enabled (RUSTICL_FEATURES=d3d11=0 turns it off)",
                );
                Err(CL_INVALID_VALUE)
            }
            // cl_khr_d3d11_sharing：按规范原意返回 CL_TRUE——带共享标志的资源比不带的快
            // [参考: OpenCL 规范 opencl_platform_layer.asciidoc]。
            // 本实现里带 D3D11_RESOURCE_MISC_SHARED_NTHANDLE 的单子资源二维纹理零拷贝，其余资源
            // 在 acquire 与 release 时拷贝（见 core/d3d11.rs 的 Route）
            #[cfg(windows)]
            CL_CONTEXT_D3D11_PREFER_SHARED_RESOURCES_KHR => v.write::<cl_bool>(CL_TRUE),
            // CL_CONTEXT_D3D11_DEVICE_KHR 只是 clCreateContext 的属性名，不在 clGetContextInfo
            // 的查询项表里，按不认识的查询项返回 CL_INVALID_VALUE
            // [参考: OpenCL 规范 opencl_platform_layer.asciidoc]；
            // 应用经 CL_CONTEXT_PROPERTIES 读回建上下文时给的设备，CTS 的 d3d11 用例也这样读
            // [参考: OpenCL-CTS 的 d3d11/main.cpp]。
            // cl_d3d11.h 把它列在 cl_context_info 下，是头文件的分组。单写一行原因，避免应用
            // 照头文件查它时看不出为什么被拒
            #[cfg(windows)]
            CL_CONTEXT_D3D11_DEVICE_KHR => {
                crate::core::memory::ext_mem_reject(
                    "clGetContextInfo",
                    "param_name",
                    q as i64,
                    "CL_CONTEXT_D3D11_DEVICE_KHR is a clCreateContext property, not a clGetContextInfo query; read CL_CONTEXT_PROPERTIES",
                );
                Err(CL_INVALID_VALUE)
            }
            // CL_INVALID_VALUE if param_name is not one of the supported values
            _ => Err(CL_INVALID_VALUE),
        }
    }
}

unsafe impl CLInfo<cl_gl_context_info> for GLCtxManager {
    fn query(&self, q: cl_gl_context_info, v: CLInfoValue) -> CLResult<CLInfoRes> {
        let info = self.interop_dev_info;

        match q {
            CL_CURRENT_DEVICE_FOR_GL_CONTEXT_KHR => {
                let ptr = match get_dev_for_uuid(info.device_uuid) {
                    Some(dev) => dev,
                    None => ptr::null(),
                };
                v.write::<cl_device_id>(cl_device_id::from_ptr(ptr))
            }
            CL_DEVICES_FOR_GL_CONTEXT_KHR => {
                // TODO: support multiple devices
                v.write_iter::<cl_device_id>(
                    get_dev_for_uuid(info.device_uuid)
                        .iter()
                        .map(|&d| cl_device_id::from_ptr(d)),
                )
            }
            _ => Err(CL_INVALID_VALUE),
        }
    }
}

#[cl_entrypoint(clGetGLContextInfoKHR)]
pub fn get_gl_context_info_khr(
    properties: *const cl_context_properties,
    param_name: cl_gl_context_info,
    param_value_size: usize,
    param_value: *mut ::std::os::raw::c_void,
    param_value_size_ret: *mut usize,
) -> CLResult<()> {
    let mut egl_display: EGLDisplay = ptr::null_mut();
    let mut glx_display: *mut _XDisplay = ptr::null_mut();
    let mut gl_context: *mut c_void = ptr::null_mut();
    // Windows 上 WGL 的显示句柄：CL_WGL_HDC_KHR，缺省时 GLCtxManager 取 wglGetCurrentDC
    #[cfg(windows)]
    let mut wgl_dc: *mut c_void = ptr::null_mut();

    // CL_INVALID_PROPERTY [...] if the same property name is specified more than once.
    // SAFETY: properties is a 0 terminated array by spec.
    let props = unsafe { Properties::new(properties) }.ok_or(CL_INVALID_PROPERTY)?;
    for (&key, &val) in props.iter() {
        let key = u32::try_from(key).or(Err(CL_INVALID_PROPERTY))?;
        match key {
            // CL_INVALID_PLATFORM [...] if platform value specified in properties is not a valid platform.
            CL_CONTEXT_PLATFORM => {
                (val as cl_platform_id).get_ref()?;
            }
            CL_EGL_DISPLAY_KHR => {
                egl_display = val as *mut _;
            }
            CL_GL_CONTEXT_KHR => {
                gl_context = val as *mut _;
            }
            CL_GLX_DISPLAY_KHR => {
                glx_display = val as *mut _;
            }
            #[cfg(windows)]
            CL_WGL_HDC_KHR => {
                wgl_dc = val as *mut _;
            }
            // CL_INVALID_PROPERTY if context property name in properties is not a supported property name
            _ => return Err(CL_INVALID_PROPERTY),
        }
    }

    // cl_khr_gl_sharing 在 Windows 上只在开关 gl 打开时报，没开时按起点行为拒绝并写原因
    #[cfg(windows)]
    if !gl_context.is_null() && !Platform::features().gl {
        crate::core::memory::ext_mem_reject(
            "clGetGLContextInfoKHR",
            "CL_GL_CONTEXT_KHR",
            gl_context as i64,
            "cl_khr_gl_sharing is not enabled, set RUSTICL_FEATURES=gl",
        );
        return Err(CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR);
    }

    let gl_ctx_manager = GLCtxManager::new(
        gl_context,
        glx_display,
        egl_display,
        #[cfg(windows)]
        wgl_dc,
        #[cfg(windows)]
        "clGetGLContextInfoKHR",
    )?;
    // 没有 CL_GL_CONTEXT_KHR 时没有可查的 GL 上下文。上游在这里回共享组无效，补一行原因
    let Some(gl_ctx_manager) = gl_ctx_manager else {
        crate::core::memory::ext_mem_reject(
            "clGetGLContextInfoKHR",
            "CL_GL_CONTEXT_KHR",
            0,
            "CL_GL_CONTEXT_KHR is not set, there is no OpenGL context to query",
        );
        return Err(CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR);
    };
    unsafe {
        gl_ctx_manager.get_info(
            param_name,
            param_value_size,
            param_value,
            param_value_size_ret,
        )
    }
}

#[cl_entrypoint(clCreateContext)]
fn create_context(
    properties: *const cl_context_properties,
    num_devices: cl_uint,
    devices: *const cl_device_id,
    pfn_notify: Option<FuncCreateContextCB>,
    user_data: *mut ::std::os::raw::c_void,
) -> CLResult<cl_context> {
    // TODO: Actually hook this callback up so it gets called when appropriate.
    // SAFETY: The requirements on `CreateContextCB::try_new` match the requirements
    // imposed by the OpenCL specification. It is the caller's duty to uphold them.
    let _cb_opt = unsafe { CreateContextCB::try_new(pfn_notify, user_data)? };

    // CL_INVALID_VALUE if devices is NULL.
    if devices.is_null() {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_VALUE if num_devices is equal to zero.
    if num_devices == 0 {
        return Err(CL_INVALID_VALUE);
    }

    let mut egl_display: EGLDisplay = ptr::null_mut();
    let mut glx_display: *mut _XDisplay = ptr::null_mut();
    let mut gl_context: *mut c_void = ptr::null_mut();
    // Windows 上 WGL 的显示句柄：CL_WGL_HDC_KHR，缺省时 GLCtxManager 取 wglGetCurrentDC
    #[cfg(windows)]
    let mut wgl_dc: *mut c_void = ptr::null_mut();

    // CL_INVALID_PROPERTY [...] if the same property name is specified more than once.
    // SAFETY: properties is a 0 terminated array by spec.
    let props = unsafe { Properties::new(properties) }.ok_or(CL_INVALID_PROPERTY)?;
    // cl_khr_d3d10_sharing、cl_khr_d3d11_sharing、cl_khr_dx9_media_sharing：属性表里可以带
    // 一台 ID3D10Device、ID3D11Device 或一个 D3D9 适配器。D3D10 与 D3D11 的设备在这里取一次
    // COM 引用；D3D9 的三个适配器属性先留原值，互斥与适配器判定都在设备表确定之后做
    #[cfg(windows)]
    let mut d3d9_adapter_props: [u64; 3] = [0; 3];
    #[cfg(windows)]
    let mut d3d10_device: Option<D3D10DeviceRef> = None;
    #[cfg(windows)]
    let mut d3d11_device: Option<D3D11DeviceRef> = None;
    for (&key, &val) in props.iter() {
        let key = u32::try_from(key).or(Err(CL_INVALID_PROPERTY))?;
        match key {
            // CL_INVALID_PLATFORM [...] if platform value specified in properties is not a valid platform.
            CL_CONTEXT_PLATFORM => {
                (val as cl_platform_id).get_ref()?;
            }
            CL_CONTEXT_INTEROP_USER_SYNC => {
                check_cl_bool(val).ok_or(CL_INVALID_PROPERTY)?;
            }
            // cl_khr_dx9_media_sharing：没开 RUSTICL_FEATURES=dx9 时这三个键不是本实现支持的
            // 属性名，按 CL_INVALID_PROPERTY 拒绝并写原因。属性的缺省值是 NULL，值为 NULL 的
            // 项等于没有指定适配器，上下文仍然建。原值留下：三个属性互斥、与 D3D10、D3D11、
            // OpenGL 也互斥，判定要在属性表读完之后做
            #[cfg(windows)]
            CL_CONTEXT_ADAPTER_D3D9_KHR => {
                if !Platform::features().d3d9 {
                    crate::core::memory::ext_mem_reject(
                        "clCreateContext",
                        "CL_CONTEXT_ADAPTER_D3D9_KHR",
                        val as i64,
                        "cl_khr_dx9_media_sharing is not enabled, set RUSTICL_FEATURES=dx9",
                    );
                    return Err(CL_INVALID_PROPERTY);
                }
                d3d9_adapter_props[0] = val as u64;
            }
            #[cfg(windows)]
            CL_CONTEXT_ADAPTER_D3D9EX_KHR => {
                if !Platform::features().d3d9 {
                    crate::core::memory::ext_mem_reject(
                        "clCreateContext",
                        "CL_CONTEXT_ADAPTER_D3D9EX_KHR",
                        val as i64,
                        "cl_khr_dx9_media_sharing is not enabled, set RUSTICL_FEATURES=dx9",
                    );
                    return Err(CL_INVALID_PROPERTY);
                }
                d3d9_adapter_props[1] = val as u64;
            }
            #[cfg(windows)]
            CL_CONTEXT_ADAPTER_DXVA_KHR => {
                if !Platform::features().d3d9 {
                    crate::core::memory::ext_mem_reject(
                        "clCreateContext",
                        "CL_CONTEXT_ADAPTER_DXVA_KHR",
                        val as i64,
                        "cl_khr_dx9_media_sharing is not enabled, set RUSTICL_FEATURES=dx9",
                    );
                    return Err(CL_INVALID_PROPERTY);
                }
                d3d9_adapter_props[2] = val as u64;
            }
            // cl_khr_d3d10_sharing：没开 RUSTICL_FEATURES=d3d10 时这个键不是本实现
            // 支持的属性名，按 CL_INVALID_PROPERTY 拒绝并写原因
            #[cfg(windows)]
            CL_CONTEXT_D3D10_DEVICE_KHR => {
                if !Platform::features().d3d10 {
                    crate::core::memory::ext_mem_reject(
                        "clCreateContext",
                        "CL_CONTEXT_D3D10_DEVICE_KHR",
                        val as i64,
                        "cl_khr_d3d10_sharing is not enabled, set RUSTICL_FEATURES=d3d10",
                    );
                    return Err(CL_INVALID_PROPERTY);
                }
                // 属性的缺省值是 NULL，值为 NULL 等于没有指定 D3D10 设备，上下文仍然建
                // [参考: OpenCL 规范 opencl_platform_layer.asciidoc]；
                // CL_INVALID_D3D10_DEVICE_KHR 只对非 NULL 的值判
                if val != 0 {
                    // SAFETY: 属性值是应用交进来的 ID3D10Device 指针，后面取一次引用
                    d3d10_device = Some(unsafe { D3D10DeviceRef::new(val as *mut c_void) });
                }
            }
            // cl_khr_d3d11_sharing：扩展没报时（Windows 上由 RUSTICL_FEATURES=d3d11=0
            // 关掉）这个键不是本实现
            // 支持的属性名，按 CL_INVALID_PROPERTY 拒绝并写原因
            #[cfg(windows)]
            CL_CONTEXT_D3D11_DEVICE_KHR => {
                if !Platform::features().d3d11 {
                    crate::core::memory::ext_mem_reject(
                        "clCreateContext",
                        "CL_CONTEXT_D3D11_DEVICE_KHR",
                        val as i64,
                        "cl_khr_d3d11_sharing is not enabled (RUSTICL_FEATURES=d3d11=0 turns it off)",
                    );
                    return Err(CL_INVALID_PROPERTY);
                }
                // 属性的缺省值是 NULL，值为 NULL 等于没有指定 D3D11 设备，上下文仍然建
                // [参考: OpenCL 规范 opencl_platform_layer.asciidoc]；
                // CL_INVALID_D3D11_DEVICE_KHR 只对非 NULL 的值判
                // [参考: OpenCL 规范 opencl_platform_layer.asciidoc]
                if val != 0 {
                    // SAFETY: 属性值是应用交进来的 ID3D11Device 指针，后面取一次引用
                    d3d11_device = Some(unsafe { D3D11DeviceRef::new(val as *mut c_void) });
                }
            }
            CL_EGL_DISPLAY_KHR => {
                egl_display = val as *mut _;
            }
            CL_GL_CONTEXT_KHR => {
                gl_context = val as *mut _;
            }
            CL_GLX_DISPLAY_KHR => {
                glx_display = val as *mut _;
            }
            #[cfg(windows)]
            CL_WGL_HDC_KHR => {
                wgl_dc = val as *mut _;
            }
            // CL_INVALID_PROPERTY if context property name in properties is not a supported property name
            _ => return Err(CL_INVALID_PROPERTY),
        }
    }

    // Duplicate devices specified in devices are ignored.
    let mut devs = unsafe { slice::from_raw_parts(devices, num_devices as usize) }.to_owned();
    devs.sort();
    devs.dedup();
    let devs: Result<_, _> = devs.into_iter().map(Device::ref_from_raw).collect();
    let devs: Vec<&Device> = devs?;

    #[cfg(windows)]
    {
        // cl_khr_dx9_media_sharing：三个 D3D9 适配器属性互斥，与 D3D10、D3D11、OpenGL 的
        // 互操作也互斥，同时指定时返回 CL_INVALID_OPERATION。日志写冲突那一项的属性名与原值；
        // 判定次序与原因在 rusticl_dx9.h 的纯函数里
        // [参考: OpenCL 规范 opencl_platform_layer.asciidoc]
        dx9::check_context_interop([
            d3d9_adapter_props[0],
            d3d9_adapter_props[1],
            d3d9_adapter_props[2],
            d3d10_device
                .as_ref()
                .map_or(0, |device| device.as_ptr() as u64),
            d3d11_device
                .as_ref()
                .map_or(0, |device| device.as_ptr() as u64),
            gl_context as u64,
        ])?;
    }

    #[cfg(windows)]
    if let Some(d3d10) = &d3d10_device {
        // 同时指定了 D3D10 与 D3D11 的互操作、或与非空的 OpenGL 上下文时回
        // CL_INVALID_OPERATION，日志写冲突的那一项属性的原值
        // [参考: OpenCL 规范 opencl_platform_layer.asciidoc]
        d3d10::check_context_interop(
            d3d10.as_ptr(),
            d3d11_device.as_ref().map(|device| device.as_ptr()),
            gl_context,
        )?;
        // D3D10 设备要能与每台设备互操作，即在同一个适配器上
        d3d10::check_context_device(d3d10.as_ptr(), &devs)?;
    }

    #[cfg(windows)]
    if let Some(d3d11) = &d3d11_device {
        // 同时指定了 D3D11 与 OpenGL 的互操作时返回 CL_INVALID_OPERATION
        // [参考: OpenCL 规范 opencl_platform_layer.asciidoc]。
        // OpenGL 一侧以 CL_GL_CONTEXT_KHR 非空为准：只有它指定了要共享的 GL 上下文
        if !gl_context.is_null() {
            crate::core::memory::ext_mem_reject(
                "clCreateContext",
                "CL_GL_CONTEXT_KHR",
                gl_context as i64,
                "D3D11 interoperability (CL_CONTEXT_D3D11_DEVICE_KHR) and OpenGL interoperability are both specified",
            );
            return Err(CL_INVALID_OPERATION);
        }
        // D3D11 设备要能与每台设备互操作，即在同一个适配器上
        crate::core::d3d11::check_context_device(d3d11.as_ptr(), &devs)?;
    }

    #[cfg(windows)]
    let mut d3d9_adapter: Option<D3D9AdapterRef> = None;
    #[cfg(windows)]
    if d3d9_adapter_props[0] != 0
        || d3d9_adapter_props[1] != 0
        || d3d9_adapter_props[2] != 0
    {
        // 互斥判定已经通过，所以这里只有一个非空项。D3D9 与 D3D9Ex 设备要能与上下文的每台
        // OpenCL 设备在同一适配器上，DXVA 一律拒绝（判据与原因见 core/dx9.rs）
        let (field, adapter_type, value) = if d3d9_adapter_props[0] != 0 {
            (
                "CL_CONTEXT_ADAPTER_D3D9_KHR",
                CL_ADAPTER_D3D9_KHR,
                d3d9_adapter_props[0],
            )
        } else if d3d9_adapter_props[1] != 0 {
            (
                "CL_CONTEXT_ADAPTER_D3D9EX_KHR",
                CL_ADAPTER_D3D9EX_KHR,
                d3d9_adapter_props[1],
            )
        } else {
            (
                "CL_CONTEXT_ADAPTER_DXVA_KHR",
                CL_ADAPTER_DXVA_KHR,
                d3d9_adapter_props[2],
            )
        };

        dx9::check_context_adapter(
            "clCreateContext",
            field,
            adapter_type,
            value as *mut c_void,
            &devs,
        )?;
        // SAFETY: 属性值是应用交进来的 IDirect3DDevice9 指针，这里取一次引用交给 Context
        d3d9_adapter = Some(unsafe { D3D9AdapterRef::new(adapter_type, value as *mut c_void) });
    }

    // cl_khr_gl_sharing 在 Windows 上只在开关 gl 打开时报，没开时按起点行为拒绝并写原因
    #[cfg(windows)]
    if !gl_context.is_null() && !Platform::features().gl {
        crate::core::memory::ext_mem_reject(
            "clCreateContext",
            "CL_GL_CONTEXT_KHR",
            gl_context as i64,
            "cl_khr_gl_sharing is not enabled, set RUSTICL_FEATURES=gl",
        );
        return Err(CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR);
    }

    let gl_ctx_manager = GLCtxManager::new(
        gl_context,
        glx_display,
        egl_display,
        #[cfg(windows)]
        wgl_dc,
        #[cfg(windows)]
        "clCreateContext",
    )?;
    if let Some(gl_ctx_manager) = &gl_ctx_manager {
        // errcode_ret returns CL_INVALID_OPERATION if a context was specified as described above
        // and any of the following conditions hold:
        // ...
        // Any of the devices specified in the devices argument cannot support OpenCL objects which
        // share the data store of an OpenGL object.

        let [dev] = devs.as_slice() else {
            crate::core::memory::ext_mem_reject(
                "clCreateContext",
                "num_devices",
                num_devices as i64,
                "an OpenGL sharing context supports exactly one device",
            );
            return Err(CL_INVALID_OPERATION);
        };

        if !dev.is_gl_sharing_supported() {
            crate::core::memory::ext_mem_reject(
                "clCreateContext",
                "CL_GL_CONTEXT_KHR",
                gl_context as i64,
                "the device does not support cl_khr_gl_sharing: it needs a device UUID, resource_from_handle on the screen, and must not be a software device, and RUSTICL_FEATURES must contain gl",
            );
            return Err(CL_INVALID_OPERATION);
        }

        // gl sharing is only supported on devices with an UUID, so we can simply unwrap it
        let dev_uuid: [c_char; UUID_SIZE] = dev
            .screen()
            .device_uuid()
            .unwrap_or_default()
            .map(|val| val as c_char);
        if gl_ctx_manager.interop_dev_info.device_uuid != dev_uuid {
            // we only support gl_sharing on the same device
            crate::core::memory::ext_mem_reject(
                "clCreateContext",
                "CL_GL_CONTEXT_KHR",
                gl_context as i64,
                &format!(
                    "the OpenGL device UUID {} does not match the OpenCL device UUID {}",
                    uuid_hex(&gl_ctx_manager.interop_dev_info.device_uuid),
                    uuid_hex(&dev_uuid)
                ),
            );
            return Err(CL_INVALID_OPERATION);
        }
    }

    Ok(Context::new(
        devs,
        props,
        gl_ctx_manager,
        #[cfg(windows)]
        d3d9_adapter,
        #[cfg(windows)]
        d3d10_device,
        #[cfg(windows)]
        d3d11_device,
    )
    .into_cl())
}

#[cl_entrypoint(clCreateContextFromType)]
fn create_context_from_type(
    properties: *const cl_context_properties,
    device_type: cl_device_type,
    pfn_notify: Option<FuncCreateContextCB>,
    user_data: *mut ::std::os::raw::c_void,
) -> CLResult<cl_context> {
    // CL_INVALID_DEVICE_TYPE if device_type is not a valid value.
    check_cl_device_type(device_type)?;

    let devs: Vec<_> = get_devs_for_type(device_type)
        .into_iter()
        .map(|d| cl_device_id::from_ptr(d))
        .collect();

    // CL_DEVICE_NOT_FOUND if no devices that match device_type and property values specified in properties were found.
    if devs.is_empty() {
        return Err(CL_DEVICE_NOT_FOUND);
    }

    // errors are essentially the same and we will always pass in a valid
    // device list, so that's fine as well.
    create_context(
        properties,
        devs.len() as u32,
        devs.as_ptr(),
        pfn_notify,
        user_data,
    )
}

#[cl_entrypoint(clRetainContext)]
fn retain_context(context: cl_context) -> CLResult<()> {
    Context::retain(context)
}

#[cl_entrypoint(clReleaseContext)]
fn release_context(context: cl_context) -> CLResult<()> {
    Context::release(context)
}

#[cl_entrypoint(clSetContextDestructorCallback)]
fn set_context_destructor_callback(
    context: cl_context,
    pfn_notify: ::std::option::Option<FuncDeleteContextCB>,
    user_data: *mut ::std::os::raw::c_void,
) -> CLResult<()> {
    let c = Context::ref_from_raw(context)?;

    // SAFETY: The requirements on `DeleteContextCB::new` match the requirements
    // imposed by the OpenCL specification. It is the caller's duty to uphold them.
    let cb = unsafe { DeleteContextCB::new(pfn_notify, user_data)? };

    c.dtors.lock().unwrap().push(cb);
    Ok(())
}
