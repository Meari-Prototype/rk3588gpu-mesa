// Copyright 2020 Red Hat.
// SPDX-License-Identifier: MIT

use crate::api::icd::CLResult;
use crate::api::util::*;
use crate::core::platform::*;
use crate::core::semaphore::EXTERNAL_HANDLE_TYPES;
use crate::core::version::*;

use mesa_rust_util::ptr::*;
use rusticl_opencl_gen::*;
use rusticl_proc_macros::cl_entrypoint;
use rusticl_proc_macros::cl_info_entrypoint;

use std::ffi::CStr;

// clGetDeviceIDsFromD3D10KHR、clGetDeviceIDsFromD3D11KHR、clGetDeviceIDsFromDX9MediaAdapterKHR
// 用到：按 LUID 找设备、把设备指针转成 cl_device_id
#[cfg(windows)]
use crate::api::icd::ReferenceCountedAPIPointer;
#[cfg(windows)]
use crate::core::device::*;
#[cfg(windows)]
use crate::core::d3d10;
#[cfg(windows)]
use crate::core::d3d11;
#[cfg(windows)]
use crate::core::dx9;
#[cfg(windows)]
use mesa_rust::pipe::screen::LUID_SIZE;
#[cfg(windows)]
use std::cmp::min;
#[cfg(windows)]
use std::ffi::c_void;
#[cfg(windows)]
use std::slice;

#[cl_info_entrypoint(clGetPlatformInfo)]
unsafe impl CLInfo<cl_platform_info> for cl_platform_id {
    fn query(&self, q: cl_platform_info, v: CLInfoValue) -> CLResult<CLInfoRes> {
        self.get_ref()?;
        match q {
            // Provided by the cl_khr_external_memory extension.
            CL_PLATFORM_EXTERNAL_MEMORY_IMPORT_HANDLE_TYPES_KHR => {
                v.write::<&[cl_external_memory_handle_type_khr]>(
                    if Platform::get().all_devs_have_external_memories() {
                        &[CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR]
                    } else {
                        &[]
                    },
                )
            }
            CL_PLATFORM_EXTENSIONS => v.write::<&str>(&Platform::get().extension_string),
            CL_PLATFORM_EXTENSIONS_WITH_VERSION => {
                v.write::<&[cl_name_version]>(&Platform::get().extensions)
            }
            CL_PLATFORM_HOST_TIMER_RESOLUTION => v.write::<cl_ulong>(1),
            CL_PLATFORM_ICD_SUFFIX_KHR => v.write::<&CStr>(c"MESA"),
            CL_PLATFORM_NAME => v.write::<&CStr>(c"rusticl"),
            CL_PLATFORM_NUMERIC_VERSION => v.write::<cl_version>(CLVersion::Cl3_0.into()),
            CL_PLATFORM_PROFILE => v.write::<&CStr>(c"FULL_PROFILE"),
            CL_PLATFORM_SEMAPHORE_EXPORT_HANDLE_TYPES_KHR => {
                v.write::<&[cl_external_semaphore_handle_type_khr]>(
                    if Platform::get().all_devs_have_external_semaphores() {
                        EXTERNAL_HANDLE_TYPES
                    } else {
                        &[]
                    },
                )
            }
            CL_PLATFORM_SEMAPHORE_IMPORT_HANDLE_TYPES_KHR => {
                v.write::<&[cl_external_semaphore_handle_type_khr]>(
                    if Platform::get().all_devs_have_external_semaphores() {
                        EXTERNAL_HANDLE_TYPES
                    } else {
                        &[]
                    },
                )
            }
            CL_PLATFORM_SEMAPHORE_TYPES_KHR => {
                v.write::<&[cl_semaphore_type_khr]>(if Platform::get().all_devs_have_semaphores() {
                    &[CL_SEMAPHORE_TYPE_BINARY_KHR]
                } else {
                    &[]
                })
            }
            CL_PLATFORM_VENDOR => v.write::<&CStr>(c"Mesa/X.org"),
            // OpenCL<space><major_version.minor_version><space><platform-specific information>
            CL_PLATFORM_VERSION => v.write::<&CStr>(c"OpenCL 3.0 "),
            // CL_INVALID_VALUE if param_name is not one of the supported values
            _ => Err(CL_INVALID_VALUE),
        }
    }
}

#[cl_entrypoint(clGetPlatformIDs)]
fn get_platform_ids(
    num_entries: cl_uint,
    platforms: *mut cl_platform_id,
    num_platforms: *mut cl_uint,
) -> CLResult<()> {
    // CL_INVALID_VALUE if num_entries is equal to zero and platforms is not NULL
    if num_entries == 0 && !platforms.is_null() {
        return Err(CL_INVALID_VALUE);
    }

    // or if both num_platforms and platforms are NULL."
    if num_platforms.is_null() && platforms.is_null() {
        return Err(CL_INVALID_VALUE);
    }

    // run initialization code once
    Platform::init_once();

    // platforms returns a list of OpenCL platforms available for access through the Khronos ICD Loader.
    // The cl_platform_id values returned in platforms are ICD compatible and can be used to identify a
    // specific OpenCL platform. If the platforms argument is NULL, then this argument is ignored. The
    // number of OpenCL platforms returned is the minimum of the value specified by num_entries or the
    // number of OpenCL platforms available.
    // SAFETY: Caller is responsible for providing a null pointer or one valid
    // for a write of `num_entries * size_of::<cl_platform_id>()`. We are
    // guaranteed to write at most one value, and if `platforms` is non-null,
    // `num_entries` is guaranteed to be at least 1.
    unsafe { platforms.write_checked(Platform::get().as_ptr()) };

    // num_platforms returns the number of OpenCL platforms available. If num_platforms is NULL, then
    // this argument is ignored.
    // SAFETY: Caller is responsible for providing a null pointer or one valid
    // for a write of `size_of::<cl_uint>()`.
    unsafe { num_platforms.write_checked(1) };

    Ok(())
}

#[cl_entrypoint(clUnloadPlatformCompiler)]
fn unload_platform_compiler(platform: cl_platform_id) -> CLResult<()> {
    platform.get_ref()?;
    // TODO unload the compiler
    Ok(())
}

// cl_khr_d3d11_sharing：把 D3D11 的设备或 DXGI 的适配器对上本平台的 OpenCL 设备。
// 匹配只按适配器 LUID：两边的 8 字节由各自的取法给出，都是同一个适配器的 LUID。
// 一个适配器只有一台 OpenCL 设备，所以 CL_PREFERRED_DEVICES_FOR_D3D11_KHR 与
// CL_ALL_DEVICES_FOR_D3D11_KHR 都回这一台。
#[cfg(windows)]
#[cl_entrypoint(clGetDeviceIDsFromD3D11KHR)]
fn get_device_ids_from_d3d11_khr(
    platform: cl_platform_id,
    d3d_device_source: cl_d3d11_device_source_khr,
    d3d_object: *mut c_void,
    d3d_device_set: cl_d3d11_device_set_khr,
    num_entries: cl_uint,
    devices: *mut cl_device_id,
    num_devices: *mut cl_uint,
) -> CLResult<()> {
    let object = "clGetDeviceIDsFromD3D11KHR";

    // 扩展开关：加载器的分发表跳板会把没开开关时的调用也送进来，见 core/d3d11.rs
    d3d11::feature_gate(object)?;

    // CL_INVALID_PLATFORM if platform is not a valid platform
    platform.get_ref()?;

    // 源、对象与设备集：三个值都在 cl_d3d11.h 里，判定在 rusticl_d3d11.h
    d3d11::check_device_source(object, d3d_device_source)?;
    d3d11::check_device_object(object, d3d_object)?;
    d3d11::check_device_set(object, d3d_device_set)?;

    // CL_INVALID_VALUE if devices is NULL and num_devices is NULL, or if num_entries
    // is 0 and devices is not NULL
    if devices.is_null() && num_devices.is_null() {
        crate::core::memory::ext_mem_reject(
            object,
            "devices",
            0,
            "devices and num_devices are both NULL",
        );
        return Err(CL_INVALID_VALUE);
    }
    if num_entries == 0 && !devices.is_null() {
        crate::core::memory::ext_mem_reject(
            object,
            "num_entries",
            0,
            "num_entries is 0 while devices is not NULL",
        );
        return Err(CL_INVALID_VALUE);
    }

    let luid = d3d11::adapter_luid(object, d3d_device_source, d3d_object)?;

    // CL_DEVICE_NOT_FOUND if no devices in platform match. 没有 LUID 的设备不参与匹配
    // 拒绝前写一行原因，取值一栏是这个 LUID 的 8 字节按有符号整数
    let dev = get_dev_for_luid(luid).ok_or_else(|| {
        crate::core::memory::ext_mem_reject(
            "clGetDeviceIDsFromD3D11KHR",
            "adapter LUID",
            i64::from_le_bytes(luid),
            "no device on this platform reports this adapter LUID",
        );
        CL_DEVICE_NOT_FOUND
    })?;

    let found = [cl_device_id::from_ptr(dev)];

    // 只写一台，调用方给的数多于 1 时多出来的位置不动
    // SAFETY: devices 非空时长度至少 1，写入不超过 1 个元素
    unsafe { devices.copy_from_checked(found.as_ptr(), min(num_entries as usize, 1)) };
    // SAFETY: num_devices 为空时 write_checked 不写
    unsafe { num_devices.write_checked(1) };

    Ok(())
}

// cl_khr_d3d10_sharing：把 D3D10 的设备或 DXGI 的适配器对上本平台的 OpenCL 设备。匹配只按
// 适配器 LUID，与 D3D11 那一支同一判据，见 clGetDeviceIDsFromD3D11KHR 上面的说明。
#[cfg(windows)]
#[cl_entrypoint(clGetDeviceIDsFromD3D10KHR)]
fn get_device_ids_from_d3d10_khr(
    platform: cl_platform_id,
    d3d_device_source: cl_d3d10_device_source_khr,
    d3d_object: *mut c_void,
    d3d_device_set: cl_d3d10_device_set_khr,
    num_entries: cl_uint,
    devices: *mut cl_device_id,
    num_devices: *mut cl_uint,
) -> CLResult<()> {
    let object = "clGetDeviceIDsFromD3D10KHR";

    // 扩展开关：加载器的分发表跳板会把没开开关时的调用也送进来，见 core/d3d10.rs
    d3d10::feature_gate(object)?;

    // CL_INVALID_PLATFORM if platform is not a valid platform
    if platform.get_ref().is_err() {
        crate::core::memory::ext_mem_reject(
            object,
            "platform",
            platform as usize as i64,
            "platform is not a valid platform",
        );
        return Err(CL_INVALID_PLATFORM);
    }

    // 源、对象与设备集：三个值都在 cl_d3d10.h 里，判定在 rusticl_d3d10.h
    d3d10::check_device_source(object, d3d_device_source)?;
    d3d10::check_device_object(object, d3d_object)?;
    d3d10::check_device_set(object, d3d_device_set)?;

    // CL_INVALID_VALUE if devices is NULL and num_devices is NULL, or if num_entries
    // is 0 and devices is not NULL
    if devices.is_null() && num_devices.is_null() {
        crate::core::memory::ext_mem_reject(
            object,
            "devices",
            0,
            "devices and num_devices are both NULL",
        );
        return Err(CL_INVALID_VALUE);
    }
    if num_entries == 0 && !devices.is_null() {
        crate::core::memory::ext_mem_reject(
            object,
            "num_entries",
            0,
            "num_entries is 0 while devices is not NULL",
        );
        return Err(CL_INVALID_VALUE);
    }

    let luid = d3d10::adapter_luid(object, d3d_device_source, d3d_object)?;

    // CL_DEVICE_NOT_FOUND if no devices in platform match. 没有 LUID 的设备不参与匹配
    // 拒绝前写一行原因，取值一栏是这个 LUID 的 8 字节按有符号整数
    let dev = get_dev_for_luid(luid).ok_or_else(|| {
        crate::core::memory::ext_mem_reject(
            "clGetDeviceIDsFromD3D10KHR",
            "adapter LUID",
            i64::from_le_bytes(luid),
            "no device on this platform reports this adapter LUID",
        );
        CL_DEVICE_NOT_FOUND
    })?;

    let found = [cl_device_id::from_ptr(dev)];

    // 只写一台，调用方给的数多于 1 时多出来的位置不动
    // SAFETY: devices 非空时长度至少 1，写入不超过 1 个元素
    unsafe { devices.copy_from_checked(found.as_ptr(), min(num_entries as usize, 1)) };
    // SAFETY: num_devices 为空时 write_checked 不写
    unsafe { num_devices.write_checked(1) };

    Ok(())
}

// cl_khr_dx9_media_sharing：把 num_media_adapters 个 D3D9 媒体适配器对上本平台的 OpenCL
// 设备。匹配只按适配器 LUID，与 D3D11、D3D10 那一支同一判据，见
// clGetDeviceIDsFromD3D11KHR 上面的说明。
//
// 各项的类型可以不同。每一项先判类型与对象，再按类型取 LUID：DXVA 项跳过，本实现不支持
// DXVA（判不出它在哪个适配器上），全部项都是 DXVA 时没有设备可回，按 CL_DEVICE_NOT_FOUND
// 拒绝。错误码依据
// [参考: OpenCL 规范 opencl_platform_layer.asciidoc]
#[cfg(windows)]
#[cl_entrypoint(clGetDeviceIDsFromDX9MediaAdapterKHR)]
fn get_device_ids_from_dx9_media_adapter_khr(
    platform: cl_platform_id,
    num_media_adapters: cl_uint,
    media_adapter_type: *mut cl_dx9_media_adapter_type_khr,
    media_adapters: *mut c_void,
    media_adapter_set: cl_dx9_media_adapter_set_khr,
    num_entries: cl_uint,
    devices: *mut cl_device_id,
    num_devices: *mut cl_uint,
) -> CLResult<()> {
    let object = "clGetDeviceIDsFromDX9MediaAdapterKHR";

    // 扩展开关：加载器的分发表跳板会把没开开关时的调用也送进来，见 core/dx9.rs
    dx9::feature_gate(object)?;

    // CL_INVALID_PLATFORM if platform is not a valid platform
    platform.get_ref()?;

    // CL_INVALID_VALUE if num_media_adapters is zero, or media_adapter_type /
    // media_adapters is NULL
    if num_media_adapters == 0 {
        crate::core::memory::ext_mem_reject(
            object,
            "num_media_adapters",
            0,
            "num_media_adapters is zero",
        );
        return Err(CL_INVALID_VALUE);
    }
    if media_adapter_type.is_null() {
        crate::core::memory::ext_mem_reject(
            object,
            "media_adapter_type",
            0,
            "media_adapter_type is NULL",
        );
        return Err(CL_INVALID_VALUE);
    }
    if media_adapters.is_null() {
        crate::core::memory::ext_mem_reject(
            object,
            "media_adapters",
            0,
            "media_adapters is NULL",
        );
        return Err(CL_INVALID_VALUE);
    }

    // SAFETY: 规范要求两个数组各有 num_media_adapters 项，调用方负责给出这么长
    let adapter_types =
        unsafe { slice::from_raw_parts(media_adapter_type, num_media_adapters as usize) }
            .to_owned();
    // media_adapters 是 void*，实际指向 num_media_adapters 个对象指针组成的数组
    // [参考: OpenCL 规范 opencl_platform_layer.asciidoc]
    // SAFETY: 同上，元素是 IDirect3DDevice9 或 IDXVAHD_Device 指针
    let adapters =
        unsafe { slice::from_raw_parts(media_adapters as *const *mut c_void, num_media_adapters as usize) }
            .to_owned();

    // 每一项的类型与对象都要有效：表外类型与空对象都返回 CL_INVALID_VALUE
    for (i, adapter_type) in adapter_types.iter().enumerate() {
        dx9::check_adapter_type(object, *adapter_type)?;
        dx9::check_adapter_object(object, adapters[i])?;
    }

    // CL_INVALID_VALUE if media_adapter_set is not a valid value
    dx9::check_adapter_set(object, media_adapter_set)?;

    // CL_INVALID_VALUE if devices is NULL and num_devices is NULL, or if num_entries
    // is 0 and devices is not NULL
    if devices.is_null() && num_devices.is_null() {
        crate::core::memory::ext_mem_reject(
            object,
            "devices",
            0,
            "devices and num_devices are both NULL",
        );
        return Err(CL_INVALID_VALUE);
    }
    if num_entries == 0 && !devices.is_null() {
        crate::core::memory::ext_mem_reject(
            object,
            "num_entries",
            0,
            "num_entries is 0 while devices is not NULL",
        );
        return Err(CL_INVALID_VALUE);
    }

    // 每项取 LUID；DXVA 项没有适配器 LUID，留 0 不参与匹配
    let mut item_luids = Vec::with_capacity(adapter_types.len() * LUID_SIZE);
    for (i, adapter_type) in adapter_types.iter().enumerate() {
        if *adapter_type == CL_ADAPTER_DXVA_KHR {
            item_luids.extend_from_slice(&[0u8; LUID_SIZE]);
            continue;
        }
        let luid = dx9::query_adapter_luid(object, *adapter_type, adapters[i])?;
        item_luids.extend_from_slice(&luid);
    }

    // CL_DEVICE_NOT_FOUND if no devices in platform match. 全部项都不匹配（含全是 DXVA）
    // 时拒绝，原因在 core/dx9.rs 里写
    let dev = dx9::select_device(object, &adapter_types, &item_luids)?;

    let found = [cl_device_id::from_ptr(dev)];

    // 只写一台，调用方给的数多于 1 时多出来的位置不动
    // SAFETY: devices 非空时长度至少 1，写入不超过 1 个元素
    unsafe { devices.copy_from_checked(found.as_ptr(), min(num_entries as usize, 1)) };
    // SAFETY: num_devices 为空时 write_checked 不写
    unsafe { num_devices.write_checked(1) };

    Ok(())
}

#[cl_entrypoint(clIcdSetPlatformDispatchDataKHR)]
fn icd_set_platform_dispatch_data(
    platform: cl_platform_id,
    dispatch_data: *mut ::std::os::raw::c_void,
) -> CLResult<()> {
    // SAFETY: this API is expected to be called from the ICD loader at initialization time and
    //         therefore no concurrent access should exist.
    let p = unsafe { platform.get_mut()? };
    p.init_icd_dispatch_data(dispatch_data);
    Ok(())
}

#[test]
fn test_get_platform_info() {
    let mut s: usize = 0;
    // Being a lil sneaky sneak, shhhh
    Platform::init_once();
    let p = Platform::get().as_ptr();
    let mut r =
        unsafe { clGetPlatformInfo(p, CL_PLATFORM_EXTENSIONS, 0, std::ptr::null_mut(), &mut s) };
    assert_eq!(r, CL_SUCCESS as i32);
    assert!(s > 0);

    let mut v: Vec<u8> = vec![0; s];
    r = unsafe { clGetPlatformInfo(p, CL_PLATFORM_EXTENSIONS, s, v.as_mut_ptr().cast(), &mut s) };

    assert_eq!(r, CL_SUCCESS as i32);
    assert_eq!(s, v.len());
    assert!(!v[0..s - 2].contains(&0));
    assert_eq!(v[s - 1], 0);
}
