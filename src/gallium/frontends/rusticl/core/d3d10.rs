// Copyright © 2026 Meari
// SPDX-License-Identifier: MIT

// D3D10 互操作：COM 调用在 C 侧（rusticl_d3d10.c），这里只把判定结果换成 CL 错误码、写拒绝
// 原因，以及持有 D3D10 设备引用的对象与一个上下文的同步状态。
//
// 只有 Windows 有这个模块：COM 与 d3d10.h 都只在 Windows 上有。
// 文档：CMP-FEAT-DX9

use crate::api::icd::CLResult;
use crate::core::context::Context;
use crate::core::d3d_share::{check, reason_text};
use crate::core::device::Device;
use crate::core::memory::{ext_mem_reject, MemBase};
use rusticl_opencl_gen::*;

use crate::api::types::CLVec;
use crate::core::memory::{ConstMemoryPtr, MutMemoryPtr};
use crate::core::queue::QueueContext;
use mesa_rust::pipe::screen::LUID_SIZE;
use mesa_rust_gen::{
    rusticl_d3d10_adapter_luid, rusticl_d3d10_check_context_interop,
    rusticl_d3d10_check_context_luid, rusticl_d3d10_check_device_set,
    rusticl_d3d10_check_dimension, rusticl_d3d10_check_dimension_entry,
    rusticl_d3d10_check_global_handle,
    rusticl_d3d10_check_misc_flags, rusticl_d3d10_check_object,
    rusticl_d3d10_check_resource_device, rusticl_d3d10_check_source,
    rusticl_d3d10_check_state, rusticl_d3d10_check_subresource,
    rusticl_d3d10_check_texture, rusticl_d3d10_check_usage, rusticl_d3d10_cl_format,
    rusticl_d3d10_copy_back, rusticl_d3d10_copy_create_staging, rusticl_d3d10_copy_destroy,
    rusticl_d3d10_copy_download, rusticl_d3d10_copy_host_size, rusticl_d3d10_copy_upload,
    rusticl_d3d10_release_object, rusticl_d3d10_resolve_mips, rusticl_d3d10_resource_desc,
    rusticl_d3d10_retain_object, rusticl_d3d10_shared_handle, rusticl_d3d10_sync_destroy,
    rusticl_d3d10_sync_drain, rusticl_d3d10_sync_init, rusticl_d3d10_sync_lock,
    rusticl_d3d10_route, rusticl_d3d10_route_reason,
    rusticl_d3d10_sync_path, rusticl_d3d10_sync_unlock, rusticl_d3d11_decode_subresource,
};
use mesa_rust_gen::rusticl_d3d_copy_back;
// 资源描述与同步状态的不透明结构本身就是类型：C 侧定义，Rust 侧只传指针
use mesa_rust_gen::rusticl_d3d10_sync;

use std::collections::hash_map::Entry as HashEntry;
use std::collections::HashMap;
use std::ffi::c_char;
use std::ffi::c_void;
use std::marker::PhantomData;
use std::ptr;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Mutex, OnceLock};

/// 扩展开关：cl_khr_d3d10_sharing 只在设了 RUSTICL_FEATURES=d3d10 时可用。
///
/// clGetExtensionFunctionAddress 没开开关时不给指针，但 ICD 加载器把这几个名字当
/// ICD-aware 扩展函数拦截并给出自己的跳板，调用经加载器自管的分发表进到入口。所以入口
/// 自己也按同一判据拒绝，并写对象、字段与取值；错误码用加载器对空表项的取值
/// CL_INVALID_OPERATION，两边一致
pub fn feature_gate(object: &str) -> CLResult<()> {
    if crate::core::platform::Platform::features_once().d3d10 {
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
            "cl_khr_d3d10_sharing is not enabled (RUSTICL_FEATURES={features} does not contain d3d10)"
        ),
    );
    Err(CL_INVALID_OPERATION)
}

/// 取适配器 LUID。设备源与设备对象都要是 cl_d3d10.h 的取值，判不过时按
/// CL_INVALID_D3D10_DEVICE_KHR 拒绝
pub fn adapter_luid(
    object_name: &str,
    source: cl_d3d10_device_source_khr,
    object: *mut c_void,
) -> CLResult<[u8; LUID_SIZE]> {
    let mut luid = [0u8; LUID_SIZE];

    // SAFETY: C 侧只读 source、按 source 解释 object，通过时写满 8 字节
    let reason = unsafe { rusticl_d3d10_adapter_luid(source, object, luid.as_mut_ptr()) };
    check(
        object_name,
        "adapter LUID",
        source as i64,
        reason,
        CL_INVALID_D3D10_DEVICE_KHR,
    )?;

    Ok(luid)
}

/// clCreateContext 的 CL_CONTEXT_D3D10_DEVICE_KHR：这台 D3D10 设备要能与上下文的每台
/// OpenCL 设备互操作，即在同一个适配器上（判据见 rusticl_d3d10.h 的
/// rusticl_d3d10_check_context_luid）。取不到 D3D10 设备的 LUID、或有一台 OpenCL 设备
/// 不在它的适配器上时返回 CL_INVALID_D3D10_DEVICE_KHR，日志写第一台对不上的设备
pub fn check_context_device(d3d10_device: *mut c_void, devs: &[&Device]) -> CLResult<()> {
    let object = "clCreateContext";
    let luid = adapter_luid(object, CL_D3D10_DEVICE_KHR, d3d10_device)?;

    for dev in devs {
        let cl_luid = dev.screen().device_luid();
        // SAFETY: 两个指针都指向 8 字节的数组；cl_has_luid 为假时 C 侧不读 cl_luid
        let reason = unsafe {
            rusticl_d3d10_check_context_luid(
                luid.as_ptr(),
                cl_luid.is_some(),
                cl_luid.as_ref().map_or(ptr::null(), |l| l.as_ptr()),
            )
        };
        // 取值一栏写 D3D10 设备的 LUID，8 字节按有符号整数，与 clGetDeviceIDsFromD3D10KHR
        // 的拒绝行同一写法
        check(
            object,
            "CL_CONTEXT_D3D10_DEVICE_KHR adapter LUID",
            i64::from_le_bytes(luid),
            reason,
            CL_INVALID_D3D10_DEVICE_KHR,
        )?;
    }

    Ok(())
}

/// 同时指定 CL_CONTEXT_D3D10_DEVICE_KHR 与 D3D11 互操作或非空的 OpenGL 上下文时回
/// CL_INVALID_OPERATION。判定在 rusticl_d3d10.h 的纯函数里，日志写冲突的那一项属性的原值：
/// 同时带 D3D11 时写 D3D11 的设备指针，否则写 GL 上下文指针
pub fn check_context_interop(
    d3d10_device: *mut c_void,
    d3d11_device: Option<*mut c_void>,
    gl_context: *mut c_void,
) -> CLResult<()> {
    // SAFETY: C 侧只把三个指针当整数比 0，不解引用
    let reason = unsafe {
        rusticl_d3d10_check_context_interop(
            d3d10_device as u64,
            d3d11_device.map_or(0, |device| device as u64),
            gl_context as u64,
        )
    };

    let (field, value) = if d3d11_device.is_some() {
        ("CL_CONTEXT_D3D11_DEVICE_KHR", d3d11_device.unwrap() as i64)
    } else {
        ("CL_GL_CONTEXT_KHR", gl_context as i64)
    };

    check(
        "clCreateContext",
        field,
        value,
        reason,
        CL_INVALID_OPERATION,
    )
}

/// 设备源与设备集的值判断：两者都是 cl_d3d10.h 的枚举，表外的取值按 CL_INVALID_VALUE 拒绝
pub fn check_device_source(
    object_name: &str,
    source: cl_d3d10_device_source_khr,
) -> CLResult<()> {
    // SAFETY: C 侧只读一个 u32，不碰指针
    let reason = unsafe { rusticl_d3d10_check_source(source) };
    check(
        object_name,
        "d3d_device_source",
        source as i64,
        reason,
        CL_INVALID_VALUE,
    )
}

/// 设备集的值判断。CL_PREFERRED_DEVICES_FOR_D3D10_KHR 与
/// CL_ALL_DEVICES_FOR_D3D10_KHR 都接受，表外的取值按 CL_INVALID_VALUE 拒绝
pub fn check_device_set(object_name: &str, set: cl_d3d10_device_set_khr) -> CLResult<()> {
    // SAFETY: C 侧只读一个 u32，不碰指针
    let reason = unsafe { rusticl_d3d10_check_device_set(set) };
    check(
        object_name,
        "d3d_device_set",
        set as i64,
        reason,
        CL_INVALID_VALUE,
    )
}

/// D3D10 设备对象不能为空：空的 ID3D10Device 取不到 LUID。判不过时按
/// CL_INVALID_D3D10_DEVICE_KHR 拒绝
pub fn check_device_object(object_name: &str, object: *mut c_void) -> CLResult<()> {
    // SAFETY: C 侧只把指针当整数比 0，不解引用
    let reason = unsafe { rusticl_d3d10_check_object(object as u64) };
    check(
        object_name,
        "d3d_object",
        0,
        reason,
        CL_INVALID_D3D10_DEVICE_KHR,
    )
}

/// 上下文属性 CL_CONTEXT_D3D10_DEVICE_KHR 交进来的 ID3D10Device。
///
/// 建上下文时取一次 COM 引用，上下文销毁时放掉：应用可以在建完上下文之后自己
/// Release 这台设备，建内存对象时仍然要能取到它的共享句柄。指针本身不拷贝指向的
/// 对象，只借 COM 的引用计数活着。
pub struct D3D10DeviceRef(*mut c_void);

// 本实现对它只做三件事：建与毁时各调一次 AddRef、Release（COM 的引用计数按约定可以在任意
// 线程上调 [推断]）；clCreateContext 在应用调用它的线程上取一次适配器 LUID。所以不依赖
// ID3D10Device 自由线程：应用以单线程标志建设备时也成立。
unsafe impl Send for D3D10DeviceRef {}
unsafe impl Sync for D3D10DeviceRef {}

impl D3D10DeviceRef {
    /// 取一次引用。调用方保证 object 指向一个活的 COM 对象
    pub unsafe fn new(object: *mut c_void) -> Self {
        // SAFETY: 调用方保证 object 是一个活的 COM 对象
        unsafe { rusticl_d3d10_retain_object(object) };
        Self(object)
    }

    pub fn as_ptr(&self) -> *mut c_void {
        self.0
    }
}

impl Drop for D3D10DeviceRef {
    fn drop(&mut self) {
        // SAFETY: 引用是 new 里取的，这里放掉同一份
        unsafe { rusticl_d3d10_release_object(self.0) };
    }
}

/// cl_khr_d3d10_sharing：一份 D3D10 资源的描述。字段由 C 侧从 `GetDesc` 填，判据在
/// `rusticl_d3d10.h` 的纯函数里
pub use mesa_rust_gen::rusticl_d3d10_resource_info as ResourceInfo;

/// 取资源描述：维度、MiscFlags、用途、DXGI 格式与形状。资源的维度不是二维纹理时不在这里
/// 拒，由调用方按入口决定回什么
pub fn resource_desc(object_name: &str, resource: *mut c_void) -> CLResult<ResourceInfo> {
    let mut info = ResourceInfo::default();

    // SAFETY: C 侧只读 resource，通过时写满 info，失败时 info 全 0
    let reason = unsafe { rusticl_d3d10_resource_desc(resource, &mut info) };
    check(
        object_name,
        "d3d10_resource",
        resource as i64,
        reason,
        CL_INVALID_D3D10_RESOURCE_KHR,
    )?;

    Ok(info)
}

// 三个建对象入口的编号，与 rusticl_d3d10.h 的 RUSTICL_D3D10_ENTRY_* 相同（C 侧单测
// test_dimension_entry 逐个对照这三个数）
pub const ENTRY_BUFFER: u32 = 1;
pub const ENTRY_TEXTURE2D: u32 = 2;
pub const ENTRY_TEXTURE3D: u32 = 3;

/// 资源维度要与入口相符：缓冲入口只收缓冲，二维与三维两条各收自己那种
pub fn check_dimension_entry(object_name: &str, entry: u32, dimension: u32) -> CLResult<()> {
    // SAFETY: C 侧只看两个 u32
    let reason = unsafe { rusticl_d3d10_check_dimension_entry(entry, dimension) };
    check(
        object_name,
        "resource dimension",
        dimension as i64,
        reason,
        CL_INVALID_D3D10_RESOURCE_KHR,
    )
}

/// 资源维度：缓冲、二维与三维纹理都收（一维没有建对象入口）。哪条入口收哪一种由
/// check_dimension_entry 判
pub fn check_dimension(object_name: &str, dimension: u32) -> CLResult<()> {
    // SAFETY: C 侧只看一个 u32
    let reason = unsafe { rusticl_d3d10_check_dimension(dimension) };
    check(
        object_name,
        "resource dimension",
        dimension as i64,
        reason,
        CL_INVALID_D3D10_RESOURCE_KHR,
    )
}

/// 共享标志：只拒立方体纹理。带不带共享标志不影响收不收：不带的走拷贝式路径，见
/// `rusticl_d3d10_route`
pub fn check_misc_flags(object_name: &str, misc_flags: u32) -> CLResult<()> {
    // SAFETY: C 侧只看一个 u32
    let reason = unsafe { rusticl_d3d10_check_misc_flags(misc_flags) };
    check(
        object_name,
        "misc_flags",
        misc_flags as i64,
        reason,
        CL_INVALID_D3D10_RESOURCE_KHR,
    )
}

/// 用途：带 `D3D10_USAGE_IMMUTABLE` 的资源按 `CL_INVALID_D3D10_RESOURCE_KHR` 拒绝。规范在
/// 缓冲、二维纹理与三维纹理三张错误表里各写一条，所以三个建对象入口都调
pub fn check_usage(object_name: &str, info: &ResourceInfo) -> CLResult<()> {
    // SAFETY: C 侧只看两个 u32
    let reason = unsafe { rusticl_d3d10_check_usage(info.dimension, info.usage) };
    check(
        object_name,
        "D3D10_USAGE",
        info.usage as i64,
        reason,
        CL_INVALID_D3D10_RESOURCE_KHR,
    )
}

/// 纹理的形状：单 mip、单 array、无多重采样
pub fn check_texture(object_name: &str, info: &ResourceInfo) -> CLResult<()> {
    // SAFETY: C 侧只看三个 u32
    let reason = unsafe {
        rusticl_d3d10_check_texture(info.mip_levels, info.array_size, info.sample_count)
    };
    if reason.is_null() {
        return Ok(());
    }

    // 日志里的字段名与取值写失败的那一项。判定在 C 侧按 mip、array、采样的顺序做，
    // 第一个不满足的那一项就是原因对应的那一项
    let (field, value) = if info.mip_levels != 1 {
        ("mip_levels", info.mip_levels as i64)
    } else if info.array_size != 1 {
        ("array_size", info.array_size as i64)
    } else {
        ("sample_count", info.sample_count as i64)
    };

    check(
        object_name,
        field,
        value,
        reason,
        CL_INVALID_D3D10_RESOURCE_KHR,
    )
}

/// 子资源号要是这份资源的有效下标（mip 层数 x array 层数之内）。不是时回
/// `CL_INVALID_VALUE`，与 D3D11 同一判据与同一句原因
pub fn check_subresource(
    object_name: &str,
    subresource: cl_uint,
    info: &ResourceInfo,
) -> CLResult<()> {
    // SAFETY: C 侧只看三个 u32
    let reason =
        unsafe { rusticl_d3d10_check_subresource(subresource, info.mip_levels, info.array_size) };
    check(
        object_name,
        "subresource",
        subresource as i64,
        reason,
        CL_INVALID_VALUE,
    )
}

/// 资源要由上下文的 D3D10 设备建：另一台设备的资源，acquire 与 release 的同步排在上下文
/// 那台设备上，对资源所在设备的命令不起作用。规范的错误码是 `CL_INVALID_D3D10_RESOURCE_KHR`
pub fn check_resource_device(
    object_name: &str,
    resource: *mut c_void,
    device: &D3D10DeviceRef,
) -> CLResult<()> {
    // SAFETY: resource 已经过 resource_desc 的判定，是一个活的 ID3D10Resource；device 是上下文
    // 持有引用的 ID3D10Device。C 侧取的引用都在返回前放掉
    let reason = unsafe { rusticl_d3d10_check_resource_device(resource, device.as_ptr()) };
    check(
        object_name,
        "d3d10_resource",
        resource as i64,
        reason,
        CL_INVALID_D3D10_RESOURCE_KHR,
    )
}

/// DXGI 格式换成 OpenCL 的图像格式。表与 D3D11 共用（DXGI 取值两边相同，能导入的 7 种也
/// 一样）。表外的格式按 `CL_INVALID_IMAGE_FORMAT_DESCRIPTOR` 拒绝，日志写 DXGI_FORMAT 的
/// 数值
pub fn cl_format(object_name: &str, dxgi_format: u32) -> CLResult<cl_image_format> {
    let mut order = 0u32;
    let mut data_type = 0u32;

    // SAFETY: C 侧只读一个 u32，通过时写两个出参
    let reason = unsafe { rusticl_d3d10_cl_format(dxgi_format, &mut order, &mut data_type) };
    check(
        object_name,
        "DXGI format",
        dxgi_format as i64,
        reason,
        CL_INVALID_IMAGE_FORMAT_DESCRIPTOR,
    )?;

    Ok(cl_image_format {
        image_channel_order: order,
        image_channel_data_type: data_type,
    })
}

/// 取到的全局共享句柄。D3D10 的 `IDXGIResource::GetSharedHandle` 交回的是 32 位的
/// `D3DKMT_HANDLE`，不是进程句柄：不持有引用，也不能 `CloseHandle`，所以本结构在 Drop 里
/// 什么也不做，与 D3D11 的 NT 句柄不同
/// [参考: IDXGIResource::GetSharedHandle 文档]
pub struct SharedHandle(u64);

impl SharedHandle {
    pub fn get(&self) -> u64 {
        self.0
    }
}

/// 取全局共享句柄并核对位宽。资源没带共享标志时 `GetSharedHandle` 在本机实测回 `S_OK`
/// 但句柄为空，这种与调用失败（HRESULT 非 0）分开写原因；日志除原因外还写 HRESULT，
/// 只看 MiscFlags 的取值分不清是哪一种。高 32 位不为 0 的值不是
/// D3DKMT_HANDLE，同按资源不可共享拒绝
pub fn shared_handle(object_name: &str, resource: *mut c_void) -> CLResult<SharedHandle> {
    let mut handle = 0u64;
    let mut hresult = 0u32;

    // SAFETY: C 侧只读 resource，通过时往 handle 写句柄
    let reason = unsafe { rusticl_d3d10_shared_handle(resource, &mut handle, &mut hresult) };
    if let Some(reason) = reason_text(reason) {
        ext_mem_reject(
            object_name,
            "GetSharedHandle HRESULT",
            hresult as i64,
            reason,
        );
        return Err(CL_INVALID_D3D10_RESOURCE_KHR);
    }

    // SAFETY: C 侧只看一个 u64
    let reason = unsafe { rusticl_d3d10_check_global_handle(handle) };
    check(
        object_name,
        "shared handle",
        handle as i64,
        reason,
        CL_INVALID_D3D10_RESOURCE_KHR,
    )?;

    Ok(SharedHandle(handle))
}

/// acquire 与 release 的对象记账判定。不是按 D3D10 共享纹理建的对象按
/// `CL_INVALID_MEM_OBJECT` 拒绝；重复 acquire 与未 acquire 就 release 是 cl_d3d10.h 给这扩展
/// 的两个专用码 [SDK: include/CL/cl_d3d10.h]
pub fn check_state(
    object_name: &str,
    mem: &MemBase,
    duplicate: bool,
    acquire: bool,
) -> CLResult<()> {
    // SAFETY: C 侧只看四个布尔，不碰指针
    let reason = unsafe {
        rusticl_d3d10_check_state(mem.is_d3d10(), mem.is_acquired(), duplicate, acquire)
    };

    let err = if !mem.is_d3d10() {
        CL_INVALID_MEM_OBJECT
    } else if acquire {
        CL_D3D10_RESOURCE_ALREADY_ACQUIRED_KHR
    } else {
        CL_D3D10_RESOURCE_NOT_ACQUIRED_KHR
    };

    check(
        object_name,
        "memory object",
        mem as *const MemBase as usize as i64,
        reason,
        err,
    )
}

/// acquire 与 release 的同步走哪条路。一个上下文选定一次，之后复用。D3D10 没有可共享的
/// 监视栅栏，只有这两种
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum SyncPath {
    /// 应用自己同步（上下文属性 `CL_CONTEXT_INTEROP_USER_SYNC` 为 `CL_TRUE`）
    UserSync,
    /// D3D10 的 Flush 加一个事件查询，CPU 等到 D3D10 的命令做完
    EventQuery,
}

impl SyncPath {
    /// 日志里用的名字。acquire 与 release 成功入队后各写一行，按它分辨走的哪条路
    pub fn name(&self) -> &'static str {
        match self {
            SyncPath::UserSync => "user sync",
            SyncPath::EventQuery => "event query",
        }
    }

    /// 三种 D3D 互操作共用的路编号，交给 rusticl_d3d_wait.h 的 rusticl_d3d_entry_wait 判入口
    /// 在应用线程上等什么。D3D10 没有栅栏，只有用户同步与事件查询两条路
    #[cfg(windows)]
    pub fn wait_path(self) -> u32 {
        match self {
            SyncPath::UserSync => WAIT_PATH_USER_SYNC,
            SyncPath::EventQuery => WAIT_PATH_EVENT_QUERY,
        }
    }
}

// 与 rusticl_d3d_wait.h 的 RUSTICL_D3D_PATH_* 相同（三种 D3D 互操作共用的路编号，取值与这里的
// RUSTICL_D3D10_PATH_* 不同）。C 侧的单测（rusticl_d3d10_test.c 的 test_entry_wait）逐个对照
// 这两个数，两边不会各自漂移
#[cfg(windows)]
const WAIT_PATH_USER_SYNC: u32 = 0;
#[cfg(windows)]
const WAIT_PATH_EVENT_QUERY: u32 = 2;

// 与 rusticl_d3d10.h 的 RUSTICL_D3D10_PATH_* 相同。C 侧的单测（rusticl_d3d10_test.c 的
// test_sync_path）逐个对照这两个数，两边不会各自漂移
const PATH_USER_SYNC: u32 = 1;

// 与 rusticl_d3d10.h 的 RUSTICL_D3D10_DIMENSION_* 相同。C 侧的单测（rusticl_d3d10_test.c 的
// test_dimension_entry 与 test_route）逐个对照这几个数，两边不会各自漂移
pub const DIMENSION_BUFFER: u32 = 1;
pub const DIMENSION_TEXTURE2D: u32 = 3;
pub const DIMENSION_TEXTURE3D: u32 = 4;

/// 上下文属性 CL_CONTEXT_INTEROP_USER_SYNC 为真时，同步全由应用做
fn interop_user_sync(ctx: &Context) -> bool {
    ctx.properties
        .iter()
        .any(|(&key, &val)| key as u32 == CL_CONTEXT_INTEROP_USER_SYNC && val != 0)
}

/// 一个上下文的 D3D10 同步状态：第一次 acquire 时建一次，之后复用，上下文销毁时毁。
///
/// D3D10 没有可共享的监视栅栏，只有事件查询一条路：acquire 在应用调用它的线程上让设备
/// Flush、End 一个 `D3D10_QUERY_EVENT` 并轮询到完成，release 只把 CL 队列排空。两条都
/// 要调用应用的设备，而 D3D10 的设备同一时刻只许一个线程调用，所以调用时持 C 侧的锁
pub struct Interop {
    path: SyncPath,
    /// C 侧的 D3D10 设备、事件查询对象与锁（rusticl_d3d10.c 的不透明结构）。用户同步这条
    /// 路上是空指针
    sync: *mut rusticl_d3d10_sync,
}

// 可以跨线程共享的理由：
// - path 建好之后不再改。
// - C 侧结构里会变的部分（惰性建的查询对象）与设备上的调用都只经 InteropLock 访问，
//   InteropLock 持有 C 侧的锁，同一时刻只有一个线程在用。设备不是自由线程的，
//   InteropLock 只在应用调用 acquire 或 release 的线程上取，不在队列工作线程上取。
// - 建（new）与毁（drop）时没有别的线程持有这个结构。
unsafe impl Send for Interop {}
unsafe impl Sync for Interop {}

/// 持有 C 侧同步状态的锁（rusticl_d3d10_sync_lock）。drain 是它的方法，不持锁调不到。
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
        unsafe { rusticl_d3d10_sync_unlock(self.interop.sync) };
    }
}

impl Interop {
    /// 选路并建同步状态。一个上下文的第一次 acquire 调一次
    pub fn new(ctx: &Context) -> CLResult<Self> {
        let object = "clEnqueueAcquireD3D10ObjectsKHR";

        // SAFETY: C 侧只看一个布尔
        let path = match unsafe { rusticl_d3d10_sync_path(interop_user_sync(ctx)) } {
            PATH_USER_SYNC => SyncPath::UserSync,
            _ => SyncPath::EventQuery,
        };

        if path == SyncPath::UserSync {
            eprintln!(
                "rusticl: cl_khr_d3d10_sharing: CL_CONTEXT_INTEROP_USER_SYNC is CL_TRUE, acquire and release do not sync"
            );
        }

        // 两条路都要设备：用户同步这条路上实现不 drain，但拷贝式对象（CPU 暂存）的拷入拷出
        // 是实现插入的，仍要设备来排 CopySubresourceRegion 与 Map
        let Some(device) = ctx.d3d10_device.as_ref() else {
            if path == SyncPath::UserSync {
                return Ok(Self {
                    path,
                    sync: ptr::null_mut(),
                });
            }
            ext_mem_reject(
                object,
                "CL_CONTEXT_D3D10_DEVICE_KHR",
                0,
                "the context was not created with a D3D10 device to sync with",
            );
            return Err(CL_INVALID_CONTEXT);
        };

        let mut sync: *mut rusticl_d3d10_sync = ptr::null_mut();
        let mut reason: *const c_char = ptr::null();
        let mut hresult = 0u32;

        // SAFETY: device 由 D3D10DeviceRef 持有，活到上下文销毁为止
        let rc = unsafe {
            rusticl_d3d10_sync_init(device.as_ptr(), &mut sync, &mut reason, &mut hresult)
        };

        if rc != 0 || sync.is_null() {
            ext_mem_reject(
                object,
                "D3D10 interop HRESULT",
                hresult as i64,
                reason_text(reason)
                    .unwrap_or("the D3D10 interop sync state could not be created"),
            );
            return Err(CL_INVALID_D3D10_DEVICE_KHR);
        }

        if path == SyncPath::EventQuery {
            eprintln!(
                "rusticl: cl_khr_d3d10_sharing: event query path selected, acquire blocks the CPU until the D3D10 queue drains and release drains the CL queue"
            );
        }

        Ok(Self { path, sync })
    }

    pub fn path(&self) -> SyncPath {
        self.path
    }

    /// 取 C 侧同步状态的锁，等到拿到为止。只在应用调用 acquire 或 release 的线程上取，
    /// 规则见 rusticl_d3d10.h 的同步一节。用户同步这条路上 sync 为空，锁什么也不做，也没有
    /// 可调的方法
    pub fn lock(&self) -> InteropLock<'_> {
        // SAFETY: sync 是选路时建的，只在这个结构销毁时毁；空指针由 C 侧放过
        unsafe { rusticl_d3d10_sync_lock(self.sync) };
        InteropLock {
            interop: self,
            _not_send: PhantomData,
        }
    }
}

impl InteropLock<'_> {
    /// 事件查询：D3D10 的 Flush 加一个 `D3D10_QUERY_EVENT`，CPU 持锁等到 D3D10 的命令做完。
    ///
    /// 只在事件查询这条路上调：这条路上 D3D10 不等 CL 一侧的任何东西，持锁等不会使别的
    /// 线程停止响应。用户同步这条路上应用自己负责，不调
    pub fn drain(&self, object: &str) -> CLResult<()> {
        let mut hresult = 0u32;

        // SAFETY: 持锁；sync 是选路时建的，只在 Interop 销毁时毁
        let rc = unsafe { rusticl_d3d10_sync_drain(self.interop.sync, &mut hresult) };
        if rc == 0 {
            return Ok(());
        }

        ext_mem_reject(
            object,
            "D3D10_QUERY_EVENT HRESULT",
            hresult as i64,
            "the D3D10 event query did not complete",
        );
        Err(CL_OUT_OF_RESOURCES)
    }
}

impl Drop for Interop {
    fn drop(&mut self) {
        // SAFETY: sync 由选路时建，只在这里毁一次（空指针由 C 侧放过）
        unsafe { rusticl_d3d10_sync_destroy(self.sync) };
    }
}

// ---- 拷贝式路径（第二期：CPU 暂存） ---------------------------------------------
//
// 零拷贝打不开的资源缺省走 CPU 暂存：D3D10 一侧一份 STAGING 资源，CL 一侧是普通的缓冲或
// 图像。规则见 rusticl_d3d10.h 的"资源走哪条路"一节；选路、影子的生命期、持 InteropLock 的
// 拷入拷出与 CL 一侧的读写都在下面。D3D10 的设备只许在应用调用 acquire 或 release 的线程上
// 调用，所以 D3D10 一侧的拷贝都在这把锁里做，CL 一侧的读写在队列工作线程上。

/// CL 一侧的对象：CPU 暂存的读写要按缓冲或图像分开调。与 D3D11 共用同一份实现（它只包一层
/// Arc，与是哪个 D3D API 无关）
pub use crate::core::d3d11::ClObject;

/// 子资源的位置与大小：mip 层、array 层与该子资源的宽高深。D3D10 的子资源号算式与 D3D11
/// 相同，几何的算式直接复用（rusticl_d3d11.h 的 rusticl_d3d11_decode_subresource）
pub use mesa_rust_gen::rusticl_d3d11_subresource_geom as SubresourceGeom;

/// 解子资源号。调用方已过 check_subresource，这里再失败只能是内部的矛盾，按
/// CL_INVALID_VALUE 回
pub fn decode_subresource(
    object_name: &str,
    info: &ResourceInfo,
    subresource: cl_uint,
) -> CLResult<SubresourceGeom> {
    let mut geom = SubresourceGeom::default();

    // SAFETY: C 侧只读几个 u32，通过时写满 geom
    let reason = unsafe {
        rusticl_d3d11_decode_subresource(
            info.dimension,
            info.width,
            info.height,
            info.depth,
            info.mip_levels,
            info.array_size,
            subresource,
            &mut geom,
        )
    };
    check(
        object_name,
        "subresource",
        subresource as i64,
        reason,
        CL_INVALID_VALUE,
    )?;
    Ok(geom)
}

/// MipLevels 为 0（取完整链）时解成实际层数：子资源号的上限按解出来的层数算，所以要在
/// check_subresource 之前调。判定在 rusticl_d3d10.h 的纯函数 rusticl_d3d10_resolve_mips
pub fn resolve_mips(object_name: &str, info: &mut ResourceInfo) -> CLResult<()> {
    // SAFETY: C 侧只读写本函数持有的资源描述
    let reason = unsafe { rusticl_d3d10_resolve_mips(info) };
    check(
        object_name,
        "mip_levels",
        info.mip_levels as i64,
        reason,
        CL_INVALID_D3D10_RESOURCE_KHR,
    )
}

/// 一份资源建对象时走的路，见 rusticl_d3d10.h 的"资源走哪条路"一节
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Route {
    /// 按 32 位全局共享句柄打开应用的资源本身
    ZeroCopy,
    /// STAGING 资源加主机缓冲，acquire 与 release 时经 CPU 拷
    CpuStaging,
}

// 与 rusticl_d3d10.h 的 RUSTICL_D3D10_ROUTE_* 相同，C 侧单测 test_route 逐个对照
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

/// 按资源描述选路，连同理由文字。三处调用方（缓冲、二维、三维）在拒绝完形状之后调它
pub fn route(info: &ResourceInfo) -> (Route, &'static str) {
    // SAFETY: C 侧只看四个 u32
    let code = unsafe {
        rusticl_d3d10_route(
            info.dimension,
            info.misc_flags,
            info.mip_levels,
            info.array_size,
        )
    };
    // SAFETY: 同上，回静态串
    let reason = unsafe {
        rusticl_d3d10_route_reason(
            info.dimension,
            info.misc_flags,
            info.mip_levels,
            info.array_size,
        )
    };
    let route = match code {
        ROUTE_ZERO_COPY => Route::ZeroCopy,
        _ => Route::CpuStaging,
    };
    (route, reason_text(reason).unwrap_or("unknown"))
}

/// 选路的日志：同一个入口、同一条路、同一个理由只在第一次与每 1000 次写一行，带计数。上板
/// 按它核对每种资源实际走了哪条路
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
            "rusticl: cl_khr_d3d10_sharing: {object}: route = {}: {detail} (count {count})",
            route.name()
        );
    }
}

/// 一个拷贝式对象的 D3D10 一侧：STAGING 资源（C 侧的 rusticl_d3d10_copy）与一块紧排的主机
/// 缓冲。挂在 D3DShare::D3D10 上，随内存对象销毁
pub struct Shadow {
    copy: *mut mesa_rust_gen::rusticl_d3d10_copy,
    /// 对象不是 CL_MEM_READ_ONLY：release 时要拷回。CL_MEM_WRITE_ONLY 照样拷入：内核可能只写
    /// 一部分，拷回时没写到的地方要保持原值
    copy_back: bool,
    /// CL 一侧的宽高深（缓冲是 [字节数, 1, 1]）与紧排的行字节
    extent: [usize; 3],
    row_bytes: usize,
    /// CPU 暂存的主机缓冲。acquire 时应用线程写、队列工作线程读进 CL 对象；release 时队列
    /// 工作线程从 CL 对象读出、应用线程交给 D3D10
    host: Mutex<Vec<u8>>,
    /// release 那条命令已把 CL 对象读进主机缓冲。命令没执行（依赖失败）时不拷回，D3D10 的
    /// 资源保持 acquire 之前的内容
    fresh: AtomicBool,
}

// 可以跨线程共享的理由：copy 指向的 C 侧结构只在持 InteropLock 时经它的拷贝函数用（D3D10
// 的设备由那把锁串行），建在构造时、毁在 Drop 里（此时已没有别的引用，只放 COM 引用）；
// host 与 fresh 自带同步
unsafe impl Send for Shadow {}
unsafe impl Sync for Shadow {}

impl Drop for Shadow {
    fn drop(&mut self) {
        // SAFETY: copy 由构造时的 C 函数建，只在这里毁一次
        unsafe { rusticl_d3d10_copy_destroy(self.copy) }
    }
}

impl Shadow {
    /// 建 CPU 暂存：STAGING 资源与紧排的主机缓冲。pixel 是每像素字节，缓冲给 1
    pub fn cpu(
        object: &str,
        device: &D3D10DeviceRef,
        resource: *mut c_void,
        subresource: cl_uint,
        info: &ResourceInfo,
        geom: &SubresourceGeom,
        pixel: usize,
        flags: cl_mem_flags,
    ) -> CLResult<Self> {
        let mut copy: *mut mesa_rust_gen::rusticl_d3d10_copy = ptr::null_mut();
        let mut hresult = 0u32;

        // SAFETY: device 由上下文持有引用；resource 已过 resource_desc 与设备核对，是活的
        // ID3D10Resource；C 侧通过时写 copy
        let reason = unsafe {
            rusticl_d3d10_copy_create_staging(
                device.as_ptr(),
                resource,
                subresource,
                info,
                geom,
                pixel as u32,
                &mut copy,
                &mut hresult,
            )
        };
        if let Some(text) = reason_text(reason) {
            ext_mem_reject(object, "STAGING copy HRESULT", hresult as i64, text);
            return Err(CL_OUT_OF_RESOURCES);
        }

        let extent = [
            geom.width as usize,
            geom.height as usize,
            geom.depth as usize,
        ];
        let shadow = Self {
            copy,
            // 方向：不是 CL_MEM_READ_ONLY 才写回，判定在纯函数里，有主机单测
            copy_back: unsafe { rusticl_d3d10_copy_back(flags as u32) },
            extent,
            row_bytes: extent[0] * pixel,
            host: Mutex::new(Vec::new()),
            fresh: AtomicBool::new(false),
        };

        // SAFETY: copy 刚建好
        let size = unsafe { rusticl_d3d10_copy_host_size(copy) } as usize;
        let mut host = Vec::new();
        if size == 0 || host.try_reserve_exact(size).is_err() {
            ext_mem_reject(
                object,
                "host copy size",
                size as i64,
                "the host buffer for the CPU copy of the subresource could not be allocated",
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

    /// acquire（队列工作线程）：把主机缓冲写进 CL 对象
    pub fn write_cl(&self, cl: &ClObject, ctx: &QueueContext) -> CLResult<()> {
        let host = self.host.lock().unwrap();
        // SAFETY: host 在本函数内持锁，写完才放
        let src = unsafe { ConstMemoryPtr::from_ptr(host.as_ptr().cast()) };
        match cl {
            ClObject::Buffer(b) => b.write(ctx, 0, src, host.len()),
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

    /// release（队列工作线程）：把 CL 对象读进主机缓冲，读成了才记下可以拷回
    pub fn read_cl(&self, cl: &ClObject, ctx: &QueueContext) -> CLResult<()> {
        let mut host = self.host.lock().unwrap();
        let len = host.len();
        // SAFETY: host 在本函数内持锁，读完才放
        let dst = unsafe { MutMemoryPtr::from_ptr(host.as_mut_ptr().cast()) };
        match cl {
            ClObject::Buffer(b) => b.read(ctx, 0, dst, len)?,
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
    /// acquire：D3D10 一侧把应用的子资源拷进 STAGING 再读进主机缓冲，阻塞到 D3D10 做完这次
    /// 拷贝。在应用线程上持锁调，排在事件查询之前
    pub fn copy_in(&self, object: &str, shadow: &Shadow) -> CLResult<()> {
        let mut hresult = 0u32;
        let mut host = shadow.host.lock().unwrap();
        shadow.fresh.store(false, Ordering::Relaxed);

        // SAFETY: 持锁；sync 与 copy 都活着，host 是本对象建时按 host_size 分配的
        let reason = unsafe {
            rusticl_d3d10_copy_download(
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
                ext_mem_reject(object, "D3D10 copy-in HRESULT", hresult as i64, text);
                Err(CL_OUT_OF_RESOURCES)
            }
        }
    }

    /// release：D3D10 一侧把主机缓冲经 STAGING 拷回应用的子资源。只排队；调用方保证 CL 一侧
    /// 已做完（读回排在入口返回之前，见 api/memory.rs 的 release）。CL_MEM_READ_ONLY 的对象不
    /// 拷回；读回没跑时不拷回（判据见 rusticl_d3d_wait.h 的 rusticl_d3d_copy_back）
    pub fn copy_out(&self, object: &str, shadow: &Shadow) -> CLResult<()> {
        let fresh = shadow.fresh.swap(false, Ordering::Acquire);

        // SAFETY: C 侧只看两个布尔
        if !unsafe { rusticl_d3d_copy_back(shadow.copies_back(), fresh) } {
            if shadow.copies_back() {
                ext_mem_reject(
                    object,
                    "memory object",
                    shadow as *const Shadow as usize as i64,
                    "the release command did not read the CL object back, the D3D10 resource keeps its content",
                );
            }
            return Ok(());
        }

        let mut hresult = 0u32;
        let host = shadow.host.lock().unwrap();

        // SAFETY: 持锁；host 的大小同上
        let reason = unsafe {
            rusticl_d3d10_copy_upload(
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
                ext_mem_reject(object, "D3D10 copy-out HRESULT", hresult as i64, text);
                Err(CL_OUT_OF_RESOURCES)
            }
        }
    }
}
