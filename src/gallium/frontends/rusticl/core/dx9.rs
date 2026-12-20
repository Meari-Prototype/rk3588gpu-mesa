// Copyright © 2026 Meari
// SPDX-License-Identifier: MIT

// D3D9 媒体表面互操作：COM 调用在 C 侧（rusticl_dx9.c），这里只把判定结果换成 CL 错误码、写
// 拒绝原因，以及持有 D3D9 设备的引用。
//
// 只有 Windows 有这个模块：COM 与 d3d9.h 都只在 Windows 上有。
// 文档：CMP-FEAT-DX9

use crate::api::icd::CLResult;
use crate::core::context::Context;
use crate::core::d3d_share::{check, reason_text};
use crate::core::device::{devs, Device};
use crate::core::memory::{ext_mem_reject, MemBase};
use rusticl_opencl_gen::*;

use crate::api::types::CLVec;
use crate::core::memory::{ConstMemoryPtr, MutMemoryPtr};
use crate::core::queue::QueueContext;
use mesa_rust::pipe::screen::LUID_SIZE;
use mesa_rust_gen::{
    rusticl_dx9_adapter_luid, rusticl_dx9_check_adapter_object,
    rusticl_dx9_check_adapter_set, rusticl_dx9_check_adapter_type,
    rusticl_dx9_check_adapter_type_supported, rusticl_dx9_check_context_interop,
    rusticl_dx9_check_context_luid, rusticl_dx9_check_format, rusticl_dx9_check_plane,
    rusticl_dx9_check_surface_adapter, rusticl_dx9_check_surface_device,
    rusticl_dx9_check_surface_handle, rusticl_dx9_check_surface_object,
    rusticl_dx9_check_surface_pool, rusticl_dx9_check_state, rusticl_dx9_cl_format,
    rusticl_dx9_copy_back, rusticl_dx9_copy_create_staging, rusticl_dx9_copy_destroy,
    rusticl_dx9_copy_download,
    rusticl_dx9_copy_host_size, rusticl_dx9_copy_upload, rusticl_dx9_plane_bytes_per_pixel,
    rusticl_dx9_plane_extent, rusticl_dx9_release_object, rusticl_dx9_route,
    rusticl_dx9_route_reason, rusticl_dx9_retain_object,
    rusticl_dx9_select_device, rusticl_dx9_surface_desc, rusticl_dx9_sync_destroy,
    rusticl_dx9_sync_drain, rusticl_dx9_sync_init, rusticl_dx9_sync_lock,
    rusticl_dx9_sync_path, rusticl_dx9_sync_unlock,
};
use mesa_rust_gen::rusticl_d3d_copy_back;
// 同步状态的不透明结构本身就是类型：C 侧定义，Rust 侧只传指针
use mesa_rust_gen::rusticl_dx9_sync;

use std::collections::hash_map::Entry as HashEntry;
use std::collections::HashMap;
use std::ffi::{c_char, c_void, CStr};
use std::marker::PhantomData;
use std::ptr;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Mutex, OnceLock};

/// 扩展开关：cl_khr_dx9_media_sharing 只在设了 RUSTICL_FEATURES=dx9 时可用。
///
/// clGetExtensionFunctionAddress 没开开关时不给指针，但 ICD 加载器把这几个名字当
/// ICD-aware 扩展函数拦截并给出自己的跳板，调用经加载器自管的分发表进到入口。所以入口
/// 自己也按同一判据拒绝，并写对象、字段与取值；错误码用加载器对空表项的取值
/// CL_INVALID_OPERATION，两边一致
pub fn feature_gate(object: &str) -> CLResult<()> {
    if crate::core::platform::Platform::features_once().d3d9 {
        return Ok(());
    }

    // 日志带上 RUSTICL_FEATURES 的实际值：取值固定写 0 分不清是没设开关还是设了别的
    // 开关。没设时记 (none)。取值一栏只能放整数，实际值并进原因里；环境变量在进程内
    // 不变，原因串稳定，不影响"同一个原因只写第一次"
    let features = match std::env::var("RUSTICL_FEATURES") {
        Ok(v) => v,
        Err(_) => "(none)".to_string(),
    };
    ext_mem_reject(
        object,
        "RUSTICL_FEATURES",
        0,
        &format!(
            "cl_khr_dx9_media_sharing is not enabled (RUSTICL_FEATURES={features} does not contain dx9)"
        ),
    );
    Err(CL_INVALID_OPERATION)
}

/// 取适配器 LUID 的共用实现。失败按 err 拒绝，日志写对象名、字段名（上下文属性的 name 或
/// "adapter LUID"）、适配器类型与原因。设备查询入口对无效的适配器项返回 CL_INVALID_VALUE，
/// 上下文属性对不能互操作的适配器返回 CL_INVALID_DX9_MEDIA_ADAPTER_KHR，两个调用方各传一个
fn adapter_luid(
    object_name: &str,
    field: &str,
    adapter_type: cl_dx9_media_adapter_type_khr,
    object: *mut c_void,
    err: cl_int,
) -> CLResult<[u8; LUID_SIZE]> {
    let mut luid = [0u8; LUID_SIZE];

    // SAFETY: C 侧只读 adapter_type、按类型解释 object，通过时写满 8 字节
    let reason = unsafe { rusticl_dx9_adapter_luid(adapter_type, object, luid.as_mut_ptr()) };
    check(object_name, field, object as i64, reason, err)?;

    Ok(luid)
}

/// clGetDeviceIDsFromDX9MediaAdapterKHR 的一项适配器取 LUID。规范把这个入口收的无效项与表外
/// 取值都归 CL_INVALID_VALUE
/// [参考: OpenCL 规范 opencl_platform_layer.asciidoc]
pub fn query_adapter_luid(
    object_name: &str,
    adapter_type: cl_dx9_media_adapter_type_khr,
    object: *mut c_void,
) -> CLResult<[u8; LUID_SIZE]> {
    adapter_luid(object_name, "adapter LUID", adapter_type, object, CL_INVALID_VALUE)
}

/// 适配器类型的值判断：三项之内才认，表外取值（含 cl_intel_dx9_media_sharing 的 0x4022）
/// 按 CL_INVALID_VALUE 拒绝
pub fn check_adapter_type(
    object_name: &str,
    adapter_type: cl_dx9_media_adapter_type_khr,
) -> CLResult<()> {
    // SAFETY: C 侧只读一个 u32，不碰指针
    let reason = unsafe { rusticl_dx9_check_adapter_type(adapter_type) };
    check(
        object_name,
        "media_adapter_type",
        adapter_type as i64,
        reason,
        CL_INVALID_VALUE,
    )
}

/// 设备集的值判断。两种都接受，表外取值按 CL_INVALID_VALUE 拒绝
pub fn check_adapter_set(
    object_name: &str,
    set: cl_dx9_media_adapter_set_khr,
) -> CLResult<()> {
    // SAFETY: C 侧只读一个 u32，不碰指针
    let reason = unsafe { rusticl_dx9_check_adapter_set(set) };
    check(
        object_name,
        "media_adapter_set",
        set as i64,
        reason,
        CL_INVALID_VALUE,
    )
}

/// 适配器对象不能为空：空的 IDirect3DDevice9 取不到 LUID。判不过时按 CL_INVALID_VALUE 拒绝，
/// 与表外类型同一码（规范把 media_adapters 里的无效项归 CL_INVALID_VALUE）
pub fn check_adapter_object(object_name: &str, object: *mut c_void) -> CLResult<()> {
    // SAFETY: C 侧只把指针当整数比 0，不解引用
    let reason = unsafe { rusticl_dx9_check_adapter_object(object as u64) };
    check(
        object_name,
        "media_adapters",
        0,
        reason,
        CL_INVALID_VALUE,
    )
}

/// 多项适配器的设备匹配：每项已有类型与取到的 LUID（DXVA 项填 0），与本平台的设备表比。
///
/// 判定在 rusticl_dx9.h 的纯函数里：DXVA 项跳过，其余项按 LUID 逐字节比，取第一台相同的
/// 设备。全部项都不匹配（含全部是 DXVA）时返回 CL_DEVICE_NOT_FOUND，日志写第一项有效适配器的
/// LUID 或"全部是 DXVA"
pub fn select_device(
    object_name: &str,
    adapter_types: &[cl_dx9_media_adapter_type_khr],
    item_luids: &[u8],
) -> CLResult<&'static Device> {
    // 只有报了 LUID 的设备参与匹配；没有 LUID 的设备不在任何适配器上
    let mut dev_luids = Vec::new();
    let mut matched_devs = Vec::new();
    for dev in devs() {
        if let Some(luid) = dev.screen().device_luid() {
            dev_luids.extend_from_slice(&luid);
            matched_devs.push(dev);
        }
    }

    let types: Vec<u32> = adapter_types.iter().map(|t| *t as u32).collect();

    // SAFETY: 两个数组的长度与项数、设备数一致，C 侧只读
    let index = unsafe {
        rusticl_dx9_select_device(
            types.as_ptr(),
            item_luids.as_ptr(),
            types.len() as u32,
            dev_luids.as_ptr(),
            matched_devs.len() as u32,
        )
    };

    if index >= 0 {
        return Ok(matched_devs[index as usize]);
    }

    // 拒绝前写一行原因。全部是 DXVA 时写单项类型，其余写第一项有效适配器的 LUID：
    // 多项都不同时一行日志放不下全部取值，取第一项足够定位应用给的是什么
    let all_dxva = adapter_types
        .iter()
        .all(|t| *t == CL_ADAPTER_DXVA_KHR);
    if all_dxva {
        ext_mem_reject(
            object_name,
            "media_adapter_type",
            CL_ADAPTER_DXVA_KHR as i64,
            "no media adapter item corresponds to a device on this platform: every item is CL_ADAPTER_DXVA_KHR, which this implementation does not support",
        );
    } else {
        let first_valid = adapter_types
            .iter()
            .position(|t| *t != CL_ADAPTER_DXVA_KHR)
            .unwrap_or(0);
        let offset = first_valid * LUID_SIZE;
        let mut luid = [0u8; LUID_SIZE];
        luid.copy_from_slice(&item_luids[offset..offset + LUID_SIZE]);
        ext_mem_reject(
            object_name,
            "adapter LUID",
            i64::from_le_bytes(luid),
            "no device on this platform reports any of the adapter LUIDs",
        );
    }

    Err(CL_DEVICE_NOT_FOUND)
}

/// clCreateContext 的 D3D9 适配器属性：这台 D3D9 设备要能与上下文的每台 OpenCL 设备互操作，
/// 即在同一个适配器上（判据见 rusticl_dx9.h 的 rusticl_dx9_check_context_luid）。
///
/// CL_CONTEXT_ADAPTER_DXVA_KHR 一律拒绝：本实现不支持 DXVA，判不出它在哪个适配器上。
/// D3D9 与 D3D9Ex 两台取不到 LUID、或有一台 OpenCL 设备不在它的适配器上时回
/// CL_INVALID_DX9_MEDIA_ADAPTER_KHR，日志写第一台对不上的设备
pub fn check_context_adapter(
    object_name: &str,
    field: &str,
    adapter_type: cl_dx9_media_adapter_type_khr,
    device: *mut c_void,
    devs: &[&Device],
) -> CLResult<()> {
    // SAFETY: C 侧只读一个 u32
    let reason = unsafe { rusticl_dx9_check_adapter_type_supported(adapter_type) };
    check(
        object_name,
        field,
        device as i64,
        reason,
        CL_INVALID_DX9_MEDIA_ADAPTER_KHR,
    )?;

    let luid = adapter_luid(
        object_name,
        field,
        adapter_type,
        device,
        CL_INVALID_DX9_MEDIA_ADAPTER_KHR,
    )?;

    for dev in devs {
        let cl_luid = dev.screen().device_luid();
        // SAFETY: 两个指针都指向 8 字节的数组；cl_has_luid 为假时 C 侧不读 cl_luid
        let reason = unsafe {
            rusticl_dx9_check_context_luid(
                luid.as_ptr(),
                cl_luid.is_some(),
                cl_luid.as_ref().map_or(ptr::null(), |l| l.as_ptr()),
            )
        };
        // 取值一栏写 D3D9 设备的 LUID，8 字节按有符号整数，与设备查询的拒绝行同一写法
        let field_luid = format!("{field} adapter LUID");
        check(
            object_name,
            &field_luid,
            i64::from_le_bytes(luid),
            reason,
            CL_INVALID_DX9_MEDIA_ADAPTER_KHR,
        )?;
    }

    Ok(())
}

/// 三个 D3D9 适配器属性互斥、以及与 D3D10、D3D11、OpenGL 的互操作互斥。冲突时回
/// CL_INVALID_OPERATION，日志写冲突那一项的属性名与原值；原因由 rusticl_dx9.h 的纯函数给出
pub fn check_context_interop(props: [u64; 6]) -> CLResult<()> {
    let mut conflict_field: *const c_char = ptr::null();
    let mut conflict_value: u64 = 0;

    // SAFETY: C 侧只读六个整数，通过时按冲突项写字段名与取值，不解引用
    let reason = unsafe {
        rusticl_dx9_check_context_interop(
            props[0],
            props[1],
            props[2],
            props[3],
            props[4],
            props[5],
            &mut conflict_field,
            &mut conflict_value,
        )
    };

    let Some(reason) = reason_text(reason) else {
        return Ok(());
    };

    // SAFETY: 冲突时 C 侧回的是静态的英文属性名，以 0 结尾
    let field = if conflict_field.is_null() {
        "context properties"
    } else {
        unsafe { CStr::from_ptr(conflict_field).to_str().unwrap_or("unknown") }
    };

    ext_mem_reject(
        "clCreateContext",
        field,
        conflict_value as i64,
        reason,
    );
    Err(CL_INVALID_OPERATION)
}

/// 上下文属性 CL_CONTEXT_ADAPTER_D3D9_KHR 或 CL_CONTEXT_ADAPTER_D3D9EX_KHR 交进来的
/// IDirect3DDevice9，连同它是哪一项属性。
///
/// 建上下文时取一次 COM 引用，上下文销毁时放掉：应用可以在建完上下文之后自己 Release 这台
/// 设备。类型留一份，后面的表面单要按它判断表面与上下文是否同一类适配器。
pub struct D3D9AdapterRef {
    device: *mut c_void,
    adapter_type: cl_dx9_media_adapter_type_khr,
}

// 本实现对设备只做三件事：建与毁时各调一次 AddRef、Release（IUnknown 的引用计数按 COM 的
// 约定可以在任意线程上调 [推断]）；clCreateContext 在应用调用它的线程上取一次适配器 LUID。
// 所以不依赖 IDirect3DDevice9 的线程模型：应用以单线程标志建设备时也成立。
unsafe impl Send for D3D9AdapterRef {}
unsafe impl Sync for D3D9AdapterRef {}

impl D3D9AdapterRef {
    /// 取一次引用。调用方保证 device 指向一个活的 COM 对象
    pub unsafe fn new(adapter_type: cl_dx9_media_adapter_type_khr, device: *mut c_void) -> Self {
        // SAFETY: 调用方保证 device 是一个活的 COM 对象
        unsafe { rusticl_dx9_retain_object(device) };
        Self {
            device,
            adapter_type,
        }
    }

    pub fn as_ptr(&self) -> *mut c_void {
        self.device
    }

    pub fn adapter_type(&self) -> cl_dx9_media_adapter_type_khr {
        self.adapter_type
    }
}

impl Drop for D3D9AdapterRef {
    fn drop(&mut self) {
        // SAFETY: 引用是 new 里取的，这里放掉同一份
        unsafe { rusticl_dx9_release_object(self.device) };
    }
}

// ---- 媒体表面：描述、判定、导入与查询 -------------------------------------
//
// 判定与 D3D10 那一节同一套做法：C 侧只读值、填描述，纯函数返回原因，这里换成 CL 错误码
// 并写日志。格式、池、平面与共享句柄的判定都在 rusticl_dx9.h。

/// cl_khr_dx9_media_sharing：一份 D3D9 媒体表面的描述。字段由 C 侧从 `GetDesc` 填
pub use mesa_rust_gen::rusticl_dx9_surface_info as SurfaceInfo;

/// 取表面描述：格式、池、宽高与多重采样类型。表面为空或 `GetDesc` 失败时按
/// `CL_INVALID_DX9_MEDIA_SURFACE_KHR` 拒绝
pub fn surface_desc(object_name: &str, surface: *mut c_void) -> CLResult<SurfaceInfo> {
    let mut info = SurfaceInfo::default();

    // SAFETY: C 侧只读 surface，通过时写满 info，失败时 info 全 0
    let reason = unsafe { rusticl_dx9_surface_desc(surface, &mut info) };
    check(
        object_name,
        "surface",
        surface as i64,
        reason,
        CL_INVALID_DX9_MEDIA_SURFACE_KHR,
    )?;

    Ok(info)
}

/// 媒体表面的适配器类型要与上下文的适配器一致，DXVA 一律不支持：两者都回
/// `CL_INVALID_OPERATION`（"no devices in context that support adapter_type"）。上下文没带
/// D3D9 适配器也按这一条拒绝
pub fn check_surface_adapter(
    object_name: &str,
    adapter_type: cl_dx9_media_adapter_type_khr,
    ctx: &Context,
) -> CLResult<()> {
    let (has_context, context_type) = match &ctx.d3d9_adapter {
        Some(adapter) => (true, adapter.adapter_type() as u32),
        None => (false, 0),
    };

    // SAFETY: C 侧只读三个整数
    let reason = unsafe {
        rusticl_dx9_check_surface_adapter(adapter_type, has_context, context_type)
    };
    check(
        object_name,
        "media_adapter_type",
        adapter_type as i64,
        reason,
        CL_INVALID_OPERATION,
    )
}

/// 表面对象不能为空。空指针取不到描述，按 `CL_INVALID_DX9_MEDIA_SURFACE_KHR` 拒绝
pub fn check_surface_object(object_name: &str, surface: *mut c_void) -> CLResult<()> {
    // SAFETY: C 侧只把指针当整数比 0，不解引用
    let reason = unsafe { rusticl_dx9_check_surface_object(surface as u64) };
    check(
        object_name,
        "surface",
        0,
        reason,
        CL_INVALID_DX9_MEDIA_SURFACE_KHR,
    )
}

/// 表面由上下文的 D3D9 设备建：另一台设备的表面，acquire 与 release 的同步排在上下文
/// 那台设备上，对表面所在设备的命令不起作用。回 `CL_INVALID_DX9_MEDIA_SURFACE_KHR`
pub fn check_surface_device(
    object_name: &str,
    surface: *mut c_void,
    adapter: &D3D9AdapterRef,
) -> CLResult<()> {
    // SAFETY: surface 已判过非空；adapter 由上下文持有引用。C 侧取的引用都在返回前放掉
    let reason = unsafe { rusticl_dx9_check_surface_device(surface, adapter.as_ptr()) };
    check(
        object_name,
        "surface",
        surface as i64,
        reason,
        CL_INVALID_DX9_MEDIA_SURFACE_KHR,
    )
}

/// 池：只有 `D3DPOOL_DEFAULT` 的表面能共享
/// [参考: D3D9Ex 共享文档 dx9lh.md]
pub fn check_surface_pool(object_name: &str, info: &SurfaceInfo) -> CLResult<()> {
    // SAFETY: C 侧只看一个 u32
    let reason = unsafe { rusticl_dx9_check_surface_pool(info.pool) };
    check(
        object_name,
        "D3DPOOL",
        info.pool as i64,
        reason,
        CL_INVALID_DX9_MEDIA_SURFACE_KHR,
    )
}

/// D3D9 格式要在扩展的格式表、本驱动的共享表与 gallium 的线性导入表三者的交集里。
/// 表外的按 `CL_INVALID_IMAGE_FORMAT_DESCRIPTOR` 拒绝，原因分三种
pub fn check_format(object_name: &str, format: u32) -> CLResult<()> {
    // SAFETY: C 侧只看一个 u32
    let reason = unsafe { rusticl_dx9_check_format(format) };
    check(
        object_name,
        "D3D9 format",
        format as i64,
        reason,
        CL_INVALID_IMAGE_FORMAT_DESCRIPTOR,
    )
}

/// 平面号：NV12 取 0 或 1，其余格式取 0。表外按 `CL_INVALID_VALUE` 拒绝
/// [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
pub fn check_plane(object_name: &str, format: u32, plane: cl_uint) -> CLResult<()> {
    // SAFETY: C 侧只看两个 u32
    let reason = unsafe { rusticl_dx9_check_plane(format, plane) };
    check(
        object_name,
        "plane",
        plane as i64,
        reason,
        CL_INVALID_VALUE,
    )
}

/// 平面换成 OpenCL 的图像格式。格式与平面已判过，表外的按
/// `CL_INVALID_IMAGE_FORMAT_DESCRIPTOR` 拒绝
pub fn cl_format(
    object_name: &str,
    format: u32,
    plane: cl_uint,
) -> CLResult<cl_image_format> {
    let mut order = 0u32;
    let mut data_type = 0u32;

    // SAFETY: C 侧只看两个 u32，通过时写两个出参
    let reason = unsafe { rusticl_dx9_cl_format(format, plane, &mut order, &mut data_type) };
    check(
        object_name,
        "D3D9 format",
        format as i64,
        reason,
        CL_INVALID_IMAGE_FORMAT_DESCRIPTOR,
    )?;

    Ok(cl_image_format {
        image_channel_order: order,
        image_channel_data_type: data_type,
    })
}

/// 平面在表面里的宽高：NV12 的色度平面是半宽 × 半高，其余平面是表面的宽高
pub fn plane_extent(format: u32, plane: cl_uint, info: &SurfaceInfo) -> (u32, u32) {
    let mut width = 0u32;
    let mut height = 0u32;

    // SAFETY: C 侧只读写四个 u32
    unsafe {
        rusticl_dx9_plane_extent(
            format,
            plane,
            info.width,
            info.height,
            &mut width,
            &mut height,
        )
    };

    (width, height)
}

/// 共享句柄：0 表示表面没有共享句柄，本实现只收共享资源；高 32 位不为 0 的值不是
/// `D3DKMT_HANDLE`。两种都回 `CL_INVALID_DX9_MEDIA_SURFACE_KHR`
pub fn check_surface_handle(object_name: &str, handle: u64) -> CLResult<()> {
    // SAFETY: C 侧只看一个 u64
    let reason = unsafe { rusticl_dx9_check_surface_handle(handle) };
    check(
        object_name,
        "shared handle",
        handle as i64,
        reason,
        CL_INVALID_DX9_MEDIA_SURFACE_KHR,
    )
}

/// acquire 与 release 的对象记账判定。不是按 D3D9 的共享表面建的对象按
/// `CL_INVALID_MEM_OBJECT` 拒绝；重复 acquire 与未 acquire 就 release 是 cl_dx9_media_sharing.h
/// 给这扩展的两个专用码 [SDK: include/CL/cl_dx9_media_sharing.h]
pub fn check_state(
    object_name: &str,
    mem: &MemBase,
    duplicate: bool,
    acquire: bool,
) -> CLResult<()> {
    // SAFETY: C 侧只看四个布尔，不碰指针
    let reason = unsafe {
        rusticl_dx9_check_state(mem.is_d3d9(), mem.is_acquired(), duplicate, acquire)
    };

    let err = if !mem.is_d3d9() {
        CL_INVALID_MEM_OBJECT
    } else if acquire {
        CL_DX9_MEDIA_SURFACE_ALREADY_ACQUIRED_KHR
    } else {
        CL_DX9_MEDIA_SURFACE_NOT_ACQUIRED_KHR
    };

    check(
        object_name,
        "memory object",
        mem as *const MemBase as usize as i64,
        reason,
        err,
    )
}

/// acquire 与 release 的同步走哪条路。D3D9 只有"应用自己同步"与"事件查询"两种
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum SyncPath {
    /// 应用自己同步（上下文属性 `CL_CONTEXT_INTEROP_USER_SYNC` 为 `CL_TRUE`）
    UserSync,
    /// D3D9 的事件查询，CPU 等到 D3D9 的命令做完
    EventQuery,
}

impl SyncPath {
    /// 日志里用的名字
    pub fn name(&self) -> &'static str {
        match self {
            SyncPath::UserSync => "user sync",
            SyncPath::EventQuery => "event query",
        }
    }

    /// 三种 D3D 互操作共用的路编号，交给 rusticl_d3d_wait.h 的 rusticl_d3d_entry_wait 判入口
    /// 在应用线程上等什么。D3D9 没有栅栏，只有用户同步与事件查询两条路
    #[cfg(windows)]
    pub fn wait_path(self) -> u32 {
        match self {
            SyncPath::UserSync => WAIT_PATH_USER_SYNC,
            SyncPath::EventQuery => WAIT_PATH_EVENT_QUERY,
        }
    }
}

// 与 rusticl_d3d_wait.h 的 RUSTICL_D3D_PATH_* 相同（三种 D3D 互操作共用的路编号，取值与这里的
// RUSTICL_DX9_PATH_* 不同）。C 侧的单测（rusticl_dx9_test.c 的 test_entry_wait）逐个对照
// 这两个数，两边不会各自漂移
#[cfg(windows)]
const WAIT_PATH_USER_SYNC: u32 = 0;
#[cfg(windows)]
const WAIT_PATH_EVENT_QUERY: u32 = 2;

// 与 rusticl_dx9.h 的 RUSTICL_DX9_PATH_* 相同。C 侧的单测（rusticl_dx9_test.c 的
// test_sync_path）逐个对照这两个数
const PATH_USER_SYNC: u32 = 1;

/// 上下文属性 CL_CONTEXT_INTEROP_USER_SYNC 为真时，同步全由应用做
fn interop_user_sync(ctx: &Context) -> bool {
    ctx.properties
        .iter()
        .any(|(&key, &val)| key as u32 == CL_CONTEXT_INTEROP_USER_SYNC && val != 0)
}

/// 一个上下文的 D3D9 同步状态：第一次 acquire 时建一次，之后复用，上下文销毁时毁。
///
/// D3D9 只有事件查询一条路：acquire 在应用调用它的线程上 `Issue(D3DISSUE_END)` 一个
/// `D3DQUERYTYPE_EVENT` 查询并轮询 `GetData`（带 `D3DGETDATA_FLUSH`）到完成，release 只把
/// CL 队列排空。两条都要调用应用的设备，而 D3D9 的设备同一时刻只许一个线程调用，所以调用
/// 时持 C 侧的锁
pub struct Interop {
    path: SyncPath,
    /// C 侧的 D3D9 设备、事件查询对象与锁（rusticl_dx9.c 的不透明结构）。用户同步这条路上
    /// 是空指针
    sync: *mut rusticl_dx9_sync,
}

// 可以跨线程共享的理由与 D3D10 的 Interop 相同：path 建好之后不再改；C 侧结构里会变的
// 部分（惰性建的查询对象）与设备上的调用都只经 InteropLock 访问，InteropLock 持有 C 侧的锁，
// 同一时刻只有一个线程在用；建与毁时没有别的线程持有这个结构
unsafe impl Send for Interop {}
unsafe impl Sync for Interop {}

/// 持有 C 侧同步状态的锁（rusticl_dx9_sync_lock）。drain 是它的方法，不持锁调不到。
///
/// C 侧的锁是 SRWLOCK，要由加锁的线程放锁，所以本结构不能送到别的线程（PhantomData 里的
/// 裸指针让它不实现 Send）。也不可重入：同一线程持锁时不能再取一次
pub struct InteropLock<'a> {
    interop: &'a Interop,
    _not_send: PhantomData<*const ()>,
}

impl Drop for InteropLock<'_> {
    fn drop(&mut self) {
        // SAFETY: 锁是本结构建时在本线程上取的，这里放同一把
        unsafe { rusticl_dx9_sync_unlock(self.interop.sync) };
    }
}

impl Interop {
    /// 选路并建同步状态。一个上下文的第一次 acquire 调一次
    pub fn new(ctx: &Context) -> CLResult<Self> {
        let object = "clEnqueueAcquireDX9MediaSurfacesKHR";

        // SAFETY: C 侧只看一个布尔
        let path = match unsafe { rusticl_dx9_sync_path(interop_user_sync(ctx)) } {
            PATH_USER_SYNC => SyncPath::UserSync,
            _ => SyncPath::EventQuery,
        };

        // 应用自己同步时实现不动：连查询对象都不建
        if path == SyncPath::UserSync {
            eprintln!(
                "rusticl: cl_khr_dx9_media_sharing: CL_CONTEXT_INTEROP_USER_SYNC is CL_TRUE, acquire and release do not sync"
            );
            return Ok(Self {
                path,
                sync: ptr::null_mut(),
            });
        }

        let Some(adapter) = ctx.d3d9_adapter.as_ref() else {
            ext_mem_reject(
                object,
                "CL_CONTEXT_ADAPTER_D3D9_KHR",
                0,
                "the context was not created with a D3D9 media adapter to sync with",
            );
            return Err(CL_INVALID_CONTEXT);
        };

        let mut sync: *mut rusticl_dx9_sync = ptr::null_mut();
        let mut reason: *const c_char = ptr::null();
        let mut hresult = 0u32;

        // SAFETY: adapter 由 D3D9AdapterRef 持有，活到上下文销毁为止
        let rc = unsafe {
            rusticl_dx9_sync_init(adapter.as_ptr(), &mut sync, &mut reason, &mut hresult)
        };

        if rc != 0 || sync.is_null() {
            ext_mem_reject(
                object,
                "D3D9 interop HRESULT",
                hresult as i64,
                reason_text(reason)
                    .unwrap_or("the D3D9 interop sync state could not be created"),
            );
            return Err(CL_INVALID_DX9_MEDIA_ADAPTER_KHR);
        }

        eprintln!(
            "rusticl: cl_khr_dx9_media_sharing: event query path selected, acquire blocks the CPU until the D3D9 queue drains and release drains the CL queue"
        );

        Ok(Self { path, sync })
    }

    pub fn path(&self) -> SyncPath {
        self.path
    }

    /// 取 C 侧同步状态的锁，等到拿到为止。只在应用调用 acquire 或 release 的线程上取
    pub fn lock(&self) -> InteropLock<'_> {
        // SAFETY: sync 是选路时建的，只在这个结构销毁时毁；空指针由 C 侧放过
        unsafe { rusticl_dx9_sync_lock(self.sync) };
        InteropLock {
            interop: self,
            _not_send: PhantomData,
        }
    }
}

impl InteropLock<'_> {
    /// 事件查询：`Issue(D3DISSUE_END)` 加轮询 `GetData`，CPU 持锁等到 D3D9 的命令做完。
    /// 设备丢失等失败回 `CL_OUT_OF_RESOURCES`，原因写 HRESULT
    pub fn drain(&self, object: &str) -> CLResult<()> {
        let mut hresult = 0u32;

        // SAFETY: 持锁；sync 是选路时建的，只在 Interop 销毁时毁
        let rc = unsafe { rusticl_dx9_sync_drain(self.interop.sync, &mut hresult) };
        if rc == 0 {
            return Ok(());
        }

        ext_mem_reject(
            object,
            "D3DQUERYTYPE_EVENT HRESULT",
            hresult as i64,
            "the D3D9 event query did not complete",
        );
        Err(CL_OUT_OF_RESOURCES)
    }
}

impl Drop for Interop {
    fn drop(&mut self) {
        // SAFETY: sync 由选路时建，只在这里毁一次（空指针由 C 侧放过）
        unsafe { rusticl_dx9_sync_destroy(self.sync) };
    }
}

// ---- 拷贝式路径（第二期：CPU 暂存） ---------------------------------------------
//
// 没有共享句柄、或共享句柄不是零拷贝那条路的表面，缺省走 CPU 暂存：D3D9 一侧一份
// SYSTEMMEM 的暂存表面，CL 一侧是普通的图像。规则见 rusticl_dx9.h 的"资源走哪条路"一节；
// 选路、拷贝状态的生命期、持 InteropLock 的拷入拷出与 CL 一侧的读写都在下面。D3D9 的设备
// 只许在应用调用 acquire 或 release 的线程上调用，所以 D3D9 一侧的拷贝都在这把锁里做，
// CL 一侧的读写在队列工作线程上。

/// CL 一侧的对象：CPU 暂存的读写要按缓冲或图像分开调。与 D3D11 共用同一份实现（它只包一层
/// Arc，与是哪个 D3D API 无关）。D3D9 一侧只有图像
pub use crate::core::d3d11::ClObject;

/// 一份媒体表面建对象时走的路，见 rusticl_dx9.h 的"资源走哪条路"一节
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Route {
    /// 按 32 位全局共享句柄打开应用的表面本身
    ZeroCopy,
    /// SYSTEMMEM 的暂存表面加主机缓冲，acquire 与 release 时经 CPU 拷
    CpuStaging,
}

// 与 rusticl_dx9.h 的 RUSTICL_DX9_ROUTE_* 相同，C 侧单测 test_route 逐个对照
const ROUTE_ZERO_COPY: u32 = 1;

impl Route {
    /// 日志里用的名字
    pub fn name(self) -> &'static str {
        match self {
            Route::ZeroCopy => "zero copy",
            Route::CpuStaging => "cpu staging",
        }
    }
}

/// 按表面描述选路，连同理由文字。调用方在拒绝完池、格式与平面之后调它
pub fn route(object_name: &str, info: &SurfaceInfo, handle: u64) -> CLResult<(Route, &'static str)> {
    let has_handle = u32::from(handle != 0);
    // SAFETY: C 侧只看三个 u32
    let code = unsafe { rusticl_dx9_route(info.pool, info.usage, has_handle) };

    // 三种都不收（既不是 DEFAULT 池的渲染目标、也不是 SYSTEMMEM 的表面）时按
    // CL_INVALID_DX9_MEDIA_SURFACE_KHR 拒绝，原因由 C 侧的纯函数给
    if code == 0 {
        // SAFETY: C 侧同上，回静态串
        let reason = unsafe { rusticl_dx9_route_reason(info.pool, info.usage, has_handle) };
        check(
            object_name,
            "D3DPOOL",
            info.pool as i64,
            reason,
            CL_INVALID_DX9_MEDIA_SURFACE_KHR,
        )?;
    }

    // SAFETY: C 侧同上，回静态串
    let reason = unsafe { rusticl_dx9_route_reason(info.pool, info.usage, has_handle) };
    let route = if code == ROUTE_ZERO_COPY {
        Route::ZeroCopy
    } else {
        Route::CpuStaging
    };
    Ok((route, reason_text(reason).unwrap_or("unknown")))
}

/// 选路的日志：同一个入口、同一条路、同一个理由只在第一次与每 1000 次写一行，带计数
pub fn log_route(object: &str, route: Route, detail: &str) {
    static COUNTS: OnceLock<Mutex<HashMap<String, u64>>> = OnceLock::new();
    let mut counts = COUNTS
        .get_or_init(|| Mutex::new(HashMap::new()))
        .lock()
        .unwrap();
    let count = match counts.entry(format!("{object}: {}: {detail}", route.name())) {
        HashEntry::Occupied(entry) => {
            let count = entry.into_mut();
            *count += 1;
            *count
        }
        HashEntry::Vacant(entry) => {
            entry.insert(1);
            1
        }
    };
    drop(counts);

    if count == 1 || count % 1000 == 0 {
        eprintln!(
            "rusticl: cl_khr_dx9_media_sharing: {object}: route = {}: {detail} (count {count})",
            route.name()
        );
    }
}

/// 平面在表面里的每像素字节：A8R8G8B8 与 A8B8G8R8 是 4 字节，NV12 平面 0 是 1、平面 1 是 2。
/// 判定在 rusticl_dx9.h 的纯函数 rusticl_dx9_plane_bytes_per_pixel
pub fn plane_bytes_per_pixel(format: u32, plane: cl_uint) -> usize {
    // SAFETY: C 侧只看两个 u32
    unsafe { rusticl_dx9_plane_bytes_per_pixel(format, plane) as usize }
}

/// 一个拷贝式对象的 D3D9 一侧：SYSTEMMEM 的暂存表面（C 侧的 rusticl_dx9_copy）与一块紧排的
/// 主机缓冲。挂在 D3DShare::D3D9 上，随内存对象销毁
pub struct Shadow {
    copy: *mut mesa_rust_gen::rusticl_dx9_copy,
    /// 对象不是 CL_MEM_READ_ONLY：release 时要拷回
    copy_back: bool,
    /// CL 一侧的宽高（平面的大小）与紧排的行字节
    extent: [usize; 3],
    row_bytes: usize,
    /// CPU 暂存的主机缓冲。acquire 时应用线程写、队列工作线程读进 CL 对象；release 时队列
    /// 工作线程从 CL 对象读出、应用线程交给 D3D9
    host: Mutex<Vec<u8>>,
    /// release 那条命令已把 CL 对象读进主机缓冲。命令没执行（依赖失败）时不拷回
    fresh: AtomicBool,
}

// 可以跨线程共享的理由与 D3D10 的 Shadow 相同：copy 只在持 InteropLock 时经它的拷贝函数用，
// 建在构造时、毁在 Drop 里；host 与 fresh 自带同步
unsafe impl Send for Shadow {}
unsafe impl Sync for Shadow {}

impl Drop for Shadow {
    fn drop(&mut self) {
        // SAFETY: copy 由构造时的 C 函数建，只在这里毁一次
        unsafe { rusticl_dx9_copy_destroy(self.copy) }
    }
}

impl Shadow {
    /// 建 CPU 暂存：SYSTEMMEM 的暂存表面与紧排的主机缓冲。width、height 是平面的大小
    pub fn cpu(
        object: &str,
        adapter: &D3D9AdapterRef,
        surface: *mut c_void,
        info: &SurfaceInfo,
        plane: cl_uint,
        width: u32,
        height: u32,
        flags: cl_mem_flags,
    ) -> CLResult<Self> {
        let mut copy: *mut mesa_rust_gen::rusticl_dx9_copy = ptr::null_mut();
        let mut hresult = 0u32;

        // SAFETY: adapter 由上下文持有引用；surface 已过 surface_desc 与设备核对，是活的
        // IDirect3DSurface9；C 侧通过时写 copy
        let reason = unsafe {
            rusticl_dx9_copy_create_staging(
                adapter.as_ptr(),
                surface,
                info.format,
                plane,
                width,
                height,
                &mut copy,
                &mut hresult,
            )
        };
        if let Some(text) = reason_text(reason) {
            ext_mem_reject(object, "staging surface HRESULT", hresult as i64, text);
            return Err(CL_OUT_OF_RESOURCES);
        }

        let pixel = plane_bytes_per_pixel(info.format, plane);
        let extent = [width as usize, height as usize, 1];
        let shadow = Self {
            copy,
            // 方向：不是 CL_MEM_READ_ONLY 才写回，判定在纯函数里，有主机单测
            copy_back: unsafe { rusticl_dx9_copy_back(flags as u32) },
            extent,
            row_bytes: extent[0] * pixel,
            host: Mutex::new(Vec::new()),
            fresh: AtomicBool::new(false),
        };

        // SAFETY: copy 刚建好
        let size = unsafe { rusticl_dx9_copy_host_size(copy) } as usize;
        let mut host = Vec::new();
        if size == 0 || host.try_reserve_exact(size).is_err() {
            ext_mem_reject(
                object,
                "host copy size",
                size as i64,
                "the host buffer for the CPU copy of the plane could not be allocated",
            );
            return Err(CL_OUT_OF_HOST_MEMORY);
        }
        host.resize(size, 0);
        *shadow.host.lock().unwrap() = host;
        Ok(shadow)
    }

    /// release 时要不要拷回
    pub fn copies_back(&self) -> bool {
        self.copy_back
    }

    /// acquire（队列工作线程）：把主机缓冲写进 CL 图像
    pub fn write_cl(&self, cl: &ClObject, ctx: &QueueContext) -> CLResult<()> {
        let host = self.host.lock().unwrap();
        // SAFETY: host 在本函数内持锁，写完才放
        let src = unsafe { ConstMemoryPtr::from_ptr(host.as_ptr().cast()) };
        match cl {
            ClObject::Buffer(_) => Ok(()),
            ClObject::Image(i) => i.write(
                src,
                ctx,
                &CLVec::new(self.extent),
                self.row_bytes,
                self.row_bytes * self.extent[1],
                &CLVec::new([0, 0, 0]),
            ),
        }
    }

    /// release（队列工作线程）：把 CL 图像读进主机缓冲，读成了才记下可以拷回
    pub fn read_cl(&self, cl: &ClObject, ctx: &QueueContext) -> CLResult<()> {
        let mut host = self.host.lock().unwrap();
        // SAFETY: host 在本函数内持锁，读完才放
        let dst = unsafe { MutMemoryPtr::from_ptr(host.as_mut_ptr().cast()) };
        match cl {
            ClObject::Buffer(_) => {}
            ClObject::Image(i) => i.read(
                dst,
                ctx,
                &CLVec::new(self.extent),
                &CLVec::new([0, 0, 0]),
                self.row_bytes,
                self.row_bytes * self.extent[1],
            )?,
        }
        self.fresh.store(true, Ordering::Release);
        Ok(())
    }
}

impl InteropLock<'_> {
    /// acquire：D3D9 一侧读回应用的表面（GetRenderTargetData 或直接锁）再读进主机缓冲，
    /// 阻塞到读回做完。在应用线程上持锁调，排在事件查询之前
    pub fn copy_in(&self, object: &str, shadow: &Shadow) -> CLResult<()> {
        let mut hresult = 0u32;
        let mut host = shadow.host.lock().unwrap();
        shadow.fresh.store(false, Ordering::Relaxed);

        // SAFETY: 持锁；sync 与 copy 都活着，host 是本对象建时按 host_size 分配的
        let reason = unsafe {
            rusticl_dx9_copy_download(
                self.interop.sync,
                shadow.copy,
                host.as_mut_ptr().cast(),
                host.len() as u64,
                &mut hresult,
            )
        };

        match reason_text(reason) {
            None => Ok(()),
            Some(text) => {
                ext_mem_reject(object, "D3D9 copy-in HRESULT", hresult as i64, text);
                Err(CL_OUT_OF_RESOURCES)
            }
        }
    }

    /// release：D3D9 一侧把主机缓冲经暂存表面拷回应用的表面。调用方保证 CL 一侧已做完（读回
    /// 排在入口返回之前，见 api/memory.rs 的 release）。CL_MEM_READ_ONLY 的对象不拷回；读回没
    /// 跑时不拷回（判据见 rusticl_d3d_wait.h 的 rusticl_d3d_copy_back）
    pub fn copy_out(&self, object: &str, shadow: &Shadow) -> CLResult<()> {
        let fresh = shadow.fresh.swap(false, Ordering::Acquire);

        // SAFETY: C 侧只看两个布尔
        if !unsafe { rusticl_d3d_copy_back(shadow.copies_back(), fresh) } {
            if shadow.copies_back() {
                ext_mem_reject(
                    object,
                    "memory object",
                    shadow as *const Shadow as usize as i64,
                    "the release command did not read the CL object back, the D3D9 surface keeps its content",
                );
            }
            return Ok(());
        }

        let mut hresult = 0u32;
        let host = shadow.host.lock().unwrap();

        // SAFETY: 持锁；host 的大小同上
        let reason = unsafe {
            rusticl_dx9_copy_upload(
                self.interop.sync,
                shadow.copy,
                host.as_ptr().cast(),
                host.len() as u64,
                &mut hresult,
            )
        };

        match reason_text(reason) {
            None => Ok(()),
            Some(text) => {
                ext_mem_reject(object, "D3D9 copy-out HRESULT", hresult as i64, text);
                Err(CL_OUT_OF_RESOURCES)
            }
        }
    }
}
