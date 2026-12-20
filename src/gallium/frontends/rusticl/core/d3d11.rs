// Copyright © 2026 Meari
// SPDX-License-Identifier: MIT

// D3D11 互操作：COM 调用在 C 侧（rusticl_d3d11.c），这里只把判定结果换成 CL 错误码、
// 写拒绝原因，以及持有 D3D11 设备引用的对象。
//
// 不带共享标志的资源走拷贝式影子（第一期）：选路、影子与暂存对象的生命期、持 InteropLock
// 的拷入拷出与 CL 一侧的读写都在本文件，规则见 rusticl_d3d11.h 的"资源走哪条路"一节。
//
// 只有 Windows 有这个模块：COM、NT 句柄与 d3d11.h 都只在 Windows 上有。
// 文档：CMP-FEAT-D3D11

use crate::api::icd::CLResult;
use crate::api::types::CLVec;
use crate::core::context::Context;
use crate::core::d3d_share::{check, reason_text};
use crate::core::device::Device;
use crate::core::memory::{
    ext_mem_reject, Buffer, ConstMemoryPtr, Image, Mem, MemBase, MutMemoryPtr,
};
use crate::core::queue::{Queue, QueueContext};
use rusticl_opencl_gen::*;

use mesa_rust::pipe::context::PipeContext;
use mesa_rust::pipe::fence::PipeFence;
use mesa_rust::pipe::screen::LUID_SIZE;
use mesa_rust_gen::{
    rusticl_d3d11_acquire_wait, rusticl_d3d11_adapter_luid, rusticl_d3d11_check_context_luid,
    rusticl_d3d11_check_device_set, rusticl_d3d11_check_dimension, rusticl_d3d11_check_object,
    rusticl_d3d11_check_resource_device, rusticl_d3d11_check_samples, rusticl_d3d11_check_source,
    rusticl_d3d11_check_state, rusticl_d3d11_check_subresource, rusticl_d3d11_check_usage,
    rusticl_d3d11_cl_content_ready, rusticl_d3d11_cl_format,
    rusticl_d3d11_close_handle, rusticl_d3d11_copy_create_shadow,
    rusticl_d3d11_copy_create_staging, rusticl_d3d11_copy_destroy, rusticl_d3d11_copy_download,
    rusticl_d3d11_copy_host_size, rusticl_d3d11_copy_shadow_in, rusticl_d3d11_copy_shadow_out,
    rusticl_d3d11_copy_upload, rusticl_d3d11_decode_subresource, rusticl_d3d11_fence_completed,
    rusticl_d3d11_fence_cpu_wait, rusticl_d3d11_fence_destroy, rusticl_d3d11_fence_idle,
    rusticl_d3d11_fence_return_point, rusticl_d3d11_fence_take_point,
    rusticl_d3d11_gpu_shadow_wanted, rusticl_d3d11_now_ms, rusticl_d3d11_release_object,
    rusticl_d3d11_resource_desc, rusticl_d3d11_retain_object, rusticl_d3d11_route,
    rusticl_d3d11_route_reason, rusticl_d3d11_shared_handle, rusticl_d3d11_sync_acquire_fence,
    rusticl_d3d11_sync_acquire_fence_object, rusticl_d3d11_sync_acquire_handle,
    rusticl_d3d11_sync_create_release_fence, rusticl_d3d11_sync_destroy, rusticl_d3d11_sync_drain,
    rusticl_d3d11_sync_init, rusticl_d3d11_sync_init_context, rusticl_d3d11_sync_lock,
    rusticl_d3d11_sync_path, rusticl_d3d11_sync_signal, rusticl_d3d11_sync_unlock,
    rusticl_d3d11_sync_wait,
};
// 拷回这一步的判定：三种 D3D 互操作共用 rusticl_d3d_wait.h 的纯函数
use mesa_rust_gen::rusticl_d3d_copy_back;
// 同步状态、栅栏与拷贝状态的不透明结构本身就是类型：C 侧定义，Rust 侧只传指针
use mesa_rust_gen::{rusticl_d3d11_copy, rusticl_d3d11_fence, rusticl_d3d11_sync};

use std::collections::hash_map::Entry as HashEntry;
use std::collections::HashMap;
use std::ffi::c_char;
use std::ffi::c_void;
use std::ffi::CString;
use std::marker::PhantomData;
use std::ptr;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, OnceLock, Weak};
use std::time::{Duration, Instant};

/// 扩展开关：cl_khr_d3d11_sharing 在 Windows 上缺省可用；RUSTICL_FEATURES=d3d11=0
/// 把它关掉。
///
/// clGetExtensionFunctionAddress 没开开关时不给指针，但 ICD 加载器把这几个名字当
/// ICD-aware 扩展函数拦截并给出自己的跳板，调用经加载器自管的分发表进到入口。所以入口
/// 自己也按同一判据拒绝，并写对象、字段与取值；错误码用加载器对空表项的取值
/// CL_INVALID_OPERATION，两边一致
pub fn feature_gate(object: &str) -> CLResult<()> {
    if crate::core::platform::Platform::features_once().d3d11 {
        return Ok(());
    }

    // 日志带上 RUSTICL_FEATURES 的实际值：关掉本扩展的写法是 d3d11=0，写实际的项才
    // 看得出是不是这一项。没设时记 (none)。取值一栏只能放整数，实际值并进原因里；环境
    // 变量在进程内不变，原因串稳定，不影响"同一个原因只写第一次"
    let features = match std::env::var("RUSTICL_FEATURES") {
        Ok(v) => v,
        Err(_) => "(none)".to_string(),
    };
    ext_mem_reject(
        object,
        "RUSTICL_FEATURES",
        0,
        &format!(
            "cl_khr_d3d11_sharing is not enabled (RUSTICL_FEATURES={features}; d3d11=0 turns it off)"
        ),
    );
    Err(CL_INVALID_OPERATION)
}

/// 取适配器 LUID。设备源与设备对象都要是 cl_d3d11.h 的取值，判不过时按
/// CL_INVALID_D3D11_DEVICE_KHR 拒绝
pub fn adapter_luid(
    object_name: &str,
    source: cl_d3d11_device_source_khr,
    object: *mut c_void,
) -> CLResult<[u8; LUID_SIZE]> {
    let mut luid = [0u8; LUID_SIZE];

    // SAFETY: C 侧只读 source、按 source 解释 object，通过时写满 8 字节
    let reason = unsafe { rusticl_d3d11_adapter_luid(source, object, luid.as_mut_ptr()) };
    check(
        object_name,
        "adapter LUID",
        source as i64,
        reason,
        CL_INVALID_D3D11_DEVICE_KHR,
    )?;

    Ok(luid)
}

/// clCreateContext 的 CL_CONTEXT_D3D11_DEVICE_KHR：这台 D3D11 设备要能与上下文的每台
/// OpenCL 设备互操作，即在同一个适配器上（判据见 rusticl_d3d11.h 的
/// rusticl_d3d11_check_context_luid）。取不到 D3D11 设备的 LUID、或有一台 OpenCL 设备
/// 不在它的适配器上时返回 CL_INVALID_D3D11_DEVICE_KHR，日志写第一台对不上的设备
pub fn check_context_device(d3d11_device: *mut c_void, devs: &[&Device]) -> CLResult<()> {
    let object = "clCreateContext";
    let luid = adapter_luid(object, CL_D3D11_DEVICE_KHR, d3d11_device)?;

    for dev in devs {
        let cl_luid = dev.screen().device_luid();
        // SAFETY: 两个指针都指向 8 字节的数组；cl_has_luid 为假时 C 侧不读 cl_luid
        let reason = unsafe {
            rusticl_d3d11_check_context_luid(
                luid.as_ptr(),
                cl_luid.is_some(),
                cl_luid.as_ref().map_or(ptr::null(), |l| l.as_ptr()),
            )
        };
        // 取值一栏写 D3D11 设备的 LUID，8 字节按有符号整数，与 clGetDeviceIDsFromD3D11KHR
        // 的拒绝行同一写法
        check(
            object,
            "CL_CONTEXT_D3D11_DEVICE_KHR adapter LUID",
            i64::from_le_bytes(luid),
            reason,
            CL_INVALID_D3D11_DEVICE_KHR,
        )?;
    }

    Ok(())
}

/// 设备源与设备集的值判断：两者都是 cl_d3d11.h 的枚举，表外的取值按 CL_INVALID_VALUE
/// 拒绝
pub fn check_device_source(
    object_name: &str,
    source: cl_d3d11_device_source_khr,
) -> CLResult<()> {
    // SAFETY: C 侧只读一个 u32，不碰指针
    let reason = unsafe { rusticl_d3d11_check_source(source) };
    check(
        object_name,
        "d3d_device_source",
        source as i64,
        reason,
        CL_INVALID_VALUE,
    )
}

/// 设备集的值判断。CL_PREFERRED_DEVICES_FOR_D3D11_KHR 与
/// CL_ALL_DEVICES_FOR_D3D11_KHR 都接受，表外的取值按 CL_INVALID_VALUE 拒绝
pub fn check_device_set(object_name: &str, set: cl_d3d11_device_set_khr) -> CLResult<()> {
    // SAFETY: C 侧只读一个 u32，不碰指针
    let reason = unsafe { rusticl_d3d11_check_device_set(set) };
    check(
        object_name,
        "d3d_device_set",
        set as i64,
        reason,
        CL_INVALID_VALUE,
    )
}

/// D3D11 设备对象不能为空：空的 ID3D11Device 取不到 LUID。判不过时按
/// CL_INVALID_D3D11_DEVICE_KHR 拒绝
pub fn check_device_object(object_name: &str, object: *mut c_void) -> CLResult<()> {
    // SAFETY: C 侧只把指针当整数比 0，不解引用
    let reason = unsafe { rusticl_d3d11_check_object(object as u64) };
    check(
        object_name,
        "d3d_object",
        0,
        reason,
        CL_INVALID_D3D11_DEVICE_KHR,
    )
}

/// cl_khr_d3d11_sharing：一份 D3D11 资源的描述。字段由 C 侧从 `GetDesc` 填，判据在
/// `rusticl_d3d11.h` 的纯函数里
pub use mesa_rust_gen::rusticl_d3d11_resource_info as ResourceInfo;

/// 取资源描述：维度、MiscFlags、DXGI 格式与形状。资源的维度不是二维纹理时不在这里拒，
/// 由调用方按入口决定回什么
pub fn resource_desc(object_name: &str, resource: *mut c_void) -> CLResult<ResourceInfo> {
    let mut info = ResourceInfo::default();

    // SAFETY: C 侧只读 resource，通过时写满 info，失败时 info 全 0
    let reason = unsafe { rusticl_d3d11_resource_desc(resource, &mut info) };
    check(
        object_name,
        "d3d11_resource",
        resource as i64,
        reason,
        CL_INVALID_D3D11_RESOURCE_KHR,
    )?;

    Ok(info)
}

// 三个建对象入口的编号，与 rusticl_d3d11.h 的 RUSTICL_D3D11_ENTRY_* 相同（C 侧单测
// test_route 逐个对照这三个数）
pub const ENTRY_BUFFER: u32 = 1;
pub const ENTRY_TEXTURE2D: u32 = 2;
pub const ENTRY_TEXTURE3D: u32 = 3;

// D3D11_RESOURCE_DIMENSION_TEXTURE3D 的原值，与 rusticl_d3d11.h 的
// RUSTICL_D3D11_DIMENSION_TEXTURE3D 相同（C 侧单测对照 SDK）
pub const DIMENSION_TEXTURE3D: u32 = 4;

/// 资源维度要与入口相符。共享标志、mip 层数与 array 层数不看：规范不许以这几条拒绝
pub fn check_dimension(object_name: &str, entry: u32, dimension: u32) -> CLResult<()> {
    // SAFETY: C 侧只看两个 u32
    let reason = unsafe { rusticl_d3d11_check_dimension(entry, dimension) };
    check(
        object_name,
        "resource dimension",
        dimension as i64,
        reason,
        CL_INVALID_D3D11_RESOURCE_KHR,
    )
}

/// 用法：只拒 D3D11_USAGE_IMMUTABLE
/// [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
pub fn check_usage(object_name: &str, usage: u32) -> CLResult<()> {
    // SAFETY: C 侧只看一个 u32
    let reason = unsafe { rusticl_d3d11_check_usage(usage) };
    check(
        object_name,
        "usage",
        usage as i64,
        reason,
        CL_INVALID_D3D11_RESOURCE_KHR,
    )
}

/// 多重采样的二维纹理拒绝
pub fn check_samples(object_name: &str, sample_count: u32) -> CLResult<()> {
    // SAFETY: C 侧只看一个 u32
    let reason = unsafe { rusticl_d3d11_check_samples(sample_count) };
    check(
        object_name,
        "sample_count",
        sample_count as i64,
        reason,
        CL_INVALID_D3D11_RESOURCE_KHR,
    )
}

/// 子资源的 mip 层、array 层与宽高深（缓冲的宽是字节数）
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

/// 一份资源建对象时走的路，见 rusticl_d3d11.h 的"资源走哪条路"一节
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Route {
    /// 按 NT 句柄打开应用的资源本身
    ZeroCopy,
    /// 单 mip、单层的 NT 共享影子纹理，acquire 与 release 时在 D3D11 的 GPU 上拷
    GpuShadow,
    /// STAGING 资源加主机缓冲，acquire 与 release 时经 CPU 拷
    CpuStaging,
}

// 与 rusticl_d3d11.h 的 RUSTICL_D3D11_ROUTE_* 相同，C 侧单测 test_route 逐个对照
const ROUTE_ZERO_COPY: u32 = 1;
const ROUTE_GPU_SHADOW: u32 = 2;
const ROUTE_CPU_STAGING: u32 = 3;

impl Route {
    /// 日志里用的名字
    pub fn name(self) -> &'static str {
        match self {
            Route::ZeroCopy => "zero copy",
            Route::GpuShadow => "gpu shadow",
            Route::CpuStaging => "cpu staging",
        }
    }

    /// 与 rusticl_d3d11.h 的 RUSTICL_D3D11_ROUTE_* 同一个编号：C 侧的纯判定只看它
    fn code(self) -> u32 {
        match self {
            Route::ZeroCopy => ROUTE_ZERO_COPY,
            Route::GpuShadow => ROUTE_GPU_SHADOW,
            Route::CpuStaging => ROUTE_CPU_STAGING,
        }
    }
}

/// GPU 影子开关的环境变量，与 rusticl_d3d11.h 的 RUSTICL_D3D11_GPU_SHADOW_ENV 相同
const GPU_SHADOW_ENV: &str = "RUSTICL_D3D11_GPU_SHADOW";

/// GPU 影子开没开：每次建对象时读环境变量，判定在 C 侧（rusticl_d3d11_gpu_shadow_wanted，
/// 缺省开，值恰为 "0" 时关）。说明见 rusticl_d3d11.h 的"资源走哪条路"一节
fn gpu_shadow_wanted() -> u32 {
    let value = std::env::var(GPU_SHADOW_ENV)
        .ok()
        .and_then(|v| CString::new(v).ok());
    let ptr = value.as_ref().map_or(ptr::null(), |v| v.as_ptr());
    // SAFETY: ptr 为空或指向本函数内活着的 C 串
    unsafe { rusticl_d3d11_gpu_shadow_wanted(ptr) }
}

/// 按资源描述选路，连同理由文字。GPU 影子无法创建时由调用方退到 CPU 暂存
pub fn route(info: &ResourceInfo) -> (Route, &'static str) {
    let gpu_shadow = gpu_shadow_wanted();
    // SAFETY: C 侧只看五个 u32
    let code = unsafe {
        rusticl_d3d11_route(
            info.dimension,
            info.misc_flags,
            info.mip_levels,
            info.array_size,
            gpu_shadow,
        )
    };
    // SAFETY: 同上，回静态串
    let reason = unsafe {
        rusticl_d3d11_route_reason(
            info.dimension,
            info.misc_flags,
            info.mip_levels,
            info.array_size,
            gpu_shadow,
        )
    };
    let route = match code {
        ROUTE_ZERO_COPY => Route::ZeroCopy,
        ROUTE_GPU_SHADOW => Route::GpuShadow,
        _ => Route::CpuStaging,
    };
    (route, reason_text(reason).unwrap_or("unknown"))
}

/// 选路与退回的日志：同一个入口、同一条路、同一个理由只在第一次与每 1000 次写一行，带
/// 计数。上板按它核对每种资源实际走了哪条路（零拷贝、GPU 影子、CPU 暂存与退回原因）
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
            "rusticl: cl_khr_d3d11_sharing: {object}: route = {}: {detail} (count {count})",
            route.name()
        );
    }
}

/// 子资源号要是这份资源的有效下标（mip 层数 x array 层数之内）。不是时返回 CL_INVALID_VALUE
/// [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]；
/// CTS 的 d3d11 用例对 4 mip、4 层的纹理给子资源号 16，期望的也是这个码
/// [参考: OpenCL-CTS 的 d3d11/misc.cpp]。
/// 下标有效的一律收下：零拷贝打不开的形状（多 mip、多层或不带 NT 共享标志）改走拷贝式影子，
/// 见 route
pub fn check_subresource(object_name: &str, subresource: cl_uint, info: &ResourceInfo) -> CLResult<()> {
    // SAFETY: C 侧只看三个 u32
    let reason =
        unsafe { rusticl_d3d11_check_subresource(subresource, info.mip_levels, info.array_size) };
    check(
        object_name,
        "subresource",
        subresource as i64,
        reason,
        CL_INVALID_VALUE,
    )
}

/// 资源要由上下文的 D3D11 设备建：另一台设备的资源，acquire 与 release 的同步排在上下文
/// 那台设备上，对资源所在设备的命令不起作用。规范的错误码是 CL_INVALID_D3D11_RESOURCE_KHR
/// [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
pub fn check_resource_device(
    object_name: &str,
    resource: *mut c_void,
    device: &D3D11DeviceRef,
) -> CLResult<()> {
    // SAFETY: resource 已经过 resource_desc 的判定，是一个活的 ID3D11Resource；device 是上下文
    // 持有引用的 ID3D11Device。C 侧取的引用都在返回前放掉
    let reason = unsafe { rusticl_d3d11_check_resource_device(resource, device.as_ptr()) };
    check(
        object_name,
        "d3d11_resource",
        resource as i64,
        reason,
        CL_INVALID_D3D11_RESOURCE_KHR,
    )
}

/// DXGI 格式换成 OpenCL 的图像格式。表外的格式按 CL_INVALID_IMAGE_FORMAT_DESCRIPTOR 拒绝
/// [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]，
/// 日志写 DXGI_FORMAT 的数值
pub fn cl_format(object_name: &str, dxgi_format: u32) -> CLResult<cl_image_format> {
    let mut order = 0u32;
    let mut data_type = 0u32;

    // SAFETY: C 侧只读一个 u32，通过时写两个出参
    let reason = unsafe { rusticl_d3d11_cl_format(dxgi_format, &mut order, &mut data_type) };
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

/// 取到的 NT 共享句柄。用完整份导入就关掉：导入得到的 BO 自己持有打开的引用，关句柄不
/// 影响它，D3D 侧的分配归建侧
pub struct SharedHandle(u64);

impl SharedHandle {
    pub fn get(&self) -> u64 {
        self.0
    }
}

impl Drop for SharedHandle {
    fn drop(&mut self) {
        // SAFETY: 句柄由 CreateSharedHandle 给出，只在这里关一次
        unsafe { rusticl_d3d11_close_handle(self.0) };
    }
}

/// 取 NT 共享句柄。没带 D3D11_RESOURCE_MISC_SHARED_NTHANDLE 的资源在这一步失败，日志
/// 除了原因还写 HRESULT：只看 MiscFlags 的取值分不清是没置位还是别的原因
pub fn shared_handle(object_name: &str, resource: *mut c_void) -> CLResult<SharedHandle> {
    let mut handle = 0u64;
    let mut hresult = 0u32;

    // SAFETY: C 侧只读 resource，通过时往 handle 写句柄
    let reason = unsafe { rusticl_d3d11_shared_handle(resource, &mut handle, &mut hresult) };
    if let Some(reason) = reason_text(reason) {
        ext_mem_reject(
            object_name,
            "CreateSharedHandle HRESULT",
            hresult as i64,
            reason,
        );
        return Err(CL_INVALID_D3D11_RESOURCE_KHR);
    }

    Ok(SharedHandle(handle))
}

/// 上下文属性 CL_CONTEXT_D3D11_DEVICE_KHR 交进来的 ID3D11Device。
///
/// 建上下文时取一次 COM 引用，上下文销毁时放掉：应用可以在建完上下文之后自己
/// Release 这台设备，上下文里用到的资源仍然要能取到共享句柄。指针本身不拷贝指向的
/// 对象，只借 COM 的引用计数活着。
pub struct D3D11DeviceRef(*mut c_void);

// 这里只存一个指针。本实现对它只做三件事：建与毁时各调一次 AddRef、Release（COM 的引用
// 计数按约定可以在任意线程上调 [推断]）；clCreateContext 在应用调用它的线程上取一次适配器
// LUID（check_context_device）；第一次 acquire 时在应用调用 acquire 的线程上、持上下文的
// d3d11_interop 锁调一次
// rusticl_d3d11_sync_init。所以不依赖 ID3D11Device 自由线程：应用以
// D3D11_CREATE_DEVICE_SINGLETHREADED 建设备时也成立。
unsafe impl Send for D3D11DeviceRef {}
unsafe impl Sync for D3D11DeviceRef {}

impl D3D11DeviceRef {
    /// 取一次引用。调用方保证 object 指向一个活的 COM 对象
    pub unsafe fn new(object: *mut c_void) -> Self {
        // SAFETY: 调用方保证 object 是一个活的 COM 对象
        unsafe { rusticl_d3d11_retain_object(object) };
        Self(object)
    }

    pub fn as_ptr(&self) -> *mut c_void {
        self.0
    }
}

impl Drop for D3D11DeviceRef {
    fn drop(&mut self) {
        // SAFETY: 引用是 new 里取的，这里放掉同一份
        unsafe { rusticl_d3d11_release_object(self.0) };
    }
}

/// acquire 与 release 的对象记账判定。不是按 D3D11 共享纹理建的对象按
/// CL_INVALID_D3D11_RESOURCE_KHR 拒绝；重复 acquire 与未 acquire 就 release 是
/// cl_d3d11.h 给这扩展的两个专用码 [SDK: include/CL/cl_d3d11.h]
pub fn check_state(
    object_name: &str,
    mem: &MemBase,
    duplicate: bool,
    acquire: bool,
) -> CLResult<()> {
    // SAFETY: C 侧只看四个布尔，不碰指针
    let reason = unsafe {
        rusticl_d3d11_check_state(mem.is_d3d11(), mem.is_acquired(), duplicate, acquire)
    };

    // 对象不是由 D3D11 资源建的：两个入口的错误表都写 CL_INVALID_MEM_OBJECT
    // [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
    let err = if !mem.is_d3d11() {
        CL_INVALID_MEM_OBJECT
    } else if acquire {
        CL_D3D11_RESOURCE_ALREADY_ACQUIRED_KHR
    } else {
        CL_D3D11_RESOURCE_NOT_ACQUIRED_KHR
    };

    check(
        object_name,
        "memory object",
        mem as *const MemBase as usize as i64,
        reason,
        err,
    )
}

/// acquire 与 release 的同步走哪条路。一个上下文选定一次，之后复用
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum SyncPath {
    /// 应用自己同步（上下文属性 CL_CONTEXT_INTEROP_USER_SYNC 为 CL_TRUE）
    UserSync,
    /// D3D11 一侧建可共享的监视栅栏，CL 导入同一个栅栏，两侧排 GPU 等待
    SharedFence,
    /// 后备：D3D11 的 Flush 加一个事件查询，CPU 等到 D3D11 的命令做完
    EventQuery,
}

impl SyncPath {
    /// 日志里用的名字。acquire 与 release 成功入队后各写一行，按它分辨走的哪条路
    pub fn name(&self) -> &'static str {
        match self {
            SyncPath::UserSync => "user sync",
            SyncPath::SharedFence => "shared fence",
            SyncPath::EventQuery => "event query",
        }
    }

    /// 三种 D3D 互操作共用的路编号，交给 rusticl_d3d_wait.h 的 rusticl_d3d_entry_wait 判入口
    /// 在应用线程上等什么。取值是那个头里的 RUSTICL_D3D_PATH_*，与 rusticl_d3d11.h 的
    /// RUSTICL_D3D11_PATH_* 是两套（头里的那套只给这个判定用）
    #[cfg(windows)]
    pub fn wait_path(self) -> u32 {
        match self {
            SyncPath::UserSync => WAIT_PATH_USER_SYNC,
            SyncPath::SharedFence => WAIT_PATH_SHARED_FENCE,
            SyncPath::EventQuery => WAIT_PATH_EVENT_QUERY,
        }
    }
}

// 与 rusticl_d3d11.h 的 RUSTICL_D3D11_PATH_* 相同。C 侧的单测（rusticl_d3d11_test.c
// 的 test_sync_path）逐个对照这三个数，两边不会各自漂移
// 与 rusticl_d3d_wait.h 的 RUSTICL_D3D_PATH_* 相同（那是三种 D3D 互操作共用的路编号，取值与
// 这里的 RUSTICL_D3D11_PATH_* 不同）。C 侧的单测（rusticl_d3d11_test.c 的 test_entry_wait）
// 逐个对照这三个数，两边不会各自漂移
#[cfg(windows)]
const WAIT_PATH_USER_SYNC: u32 = 0;
#[cfg(windows)]
const WAIT_PATH_SHARED_FENCE: u32 = 1;
#[cfg(windows)]
const WAIT_PATH_EVENT_QUERY: u32 = 2;
const PATH_USER_SYNC: u32 = 1;
const PATH_SHARED_FENCE: u32 = 2;

// 与 rusticl_d3d11.h 的 RUSTICL_D3D11_ACQUIRE_WAIT_* 相同。只有"在 CPU 上等"这一种要在这里
// 认：其余（GPU 侧等导入的栅栏、没有栅栏）都走这条路的原有做法。C 侧的单测
// （rusticl_d3d11_test.c 的 test_acquire_wait）逐个对照这三个数，两边不会各自漂移
#[cfg(windows)]
const ACQUIRE_WAIT_CPU: u32 = 2;

/// 上下文属性 CL_CONTEXT_INTEROP_USER_SYNC 为真时，同步全由应用做
fn interop_user_sync(ctx: &Context) -> bool {
    ctx.properties
        .iter()
        .any(|(&key, &val)| key as u32 == CL_CONTEXT_INTEROP_USER_SYNC && val != 0)
}

/// 一个上下文里同时可用的 release 栅栏数的上限。每个向 D3D11 释放过对象的 CL 队列占一个；
/// 队列销毁、且栅栏上的点都已到之后，下一个新队列接着用它。上限防止应用反复建队列时栅栏
/// 无限增长（每个栅栏是一份内核同步对象与一份 CL 侧导入）。超过上限的队列的 release 退回在
/// CPU 上等 CL 做完
const MAX_RELEASE_FENCES: usize = 64;

/// 毁 release 栅栏时在 CPU 上等最后一个点的上限（毫秒）。上下文销毁时表里的全部栅栏共用这一个
/// 总时限，按表的顺序依次毁，每个栅栏只能用前面剩下的时间（见 Interop 的 Drop），最坏情况
/// 下销毁上下文也只阻塞这么久；栅栏在上下文销毁之后才放掉最后一份引用时，单个栅栏按它等
const RELEASE_FENCE_DESTROY_TIMEOUT_MS: u32 = 5000;

/// 一个 CL 队列的 release 栅栏：只由这个队列在提交末尾推点，D3D11 的立即上下文等它。
///
/// 两侧各有一个对象：D3D11 的 ID3D11Fence 与点计数（C 侧，`fence`），CL 侧导入的
/// pipe_fence（`cl`）。一个栅栏上只有一个信号方，点由该队列按入队顺序分配，队列工作线程按
/// 同一顺序执行（依赖失败时的收尾工作也在原位置执行），信号单调增加，不需要先等上一个点，
/// 也不需要允许栅栏回退
pub struct ReleaseFence {
    fence: *mut rusticl_d3d11_fence,
    cl: PipeFence,
}

// 可以跨线程共享的理由：fence 指向的 C 侧结构只在持 InteropLock 时经它的方法读写，或在
// Drop 里毁（此时已没有别的引用）；cl 与普通的 pipe_fence 一样可以在队列工作线程上用
unsafe impl Send for ReleaseFence {}
unsafe impl Sync for ReleaseFence {}

impl ReleaseFence {
    /// release：CL 的提交末尾把本队列的 release 栅栏推到 point。在队列工作线程上调（要用
    /// CL 的管线上下文）
    pub fn gpu_signal(&self, ctx: &PipeContext, point: u64) {
        self.cl.gpu_signal_point(ctx, point);
    }

    /// gpu_signal 加一行诊断（只读，不改信号本身）：排信号之前读一次 D3D11 一侧的完成值，
    /// 排进之后记时刻、再读一次，写一行。时刻与 clinterop 的 NowMs 同一个时钟：读回不对时拿
    /// 它与测试程序写的读回返回时刻比先后，分得开"D3D11 的拷贝在 CL 排信号之前就做完了"
    /// （D3D11 的 Wait 没挡住）与"CL 先排了信号、D3D11 读到的仍是旧内容"（信号早于内核的写
    /// 落地）。信号排进之后才写日志，不拖慢信号
    pub fn gpu_signal_traced(&self, ctx: &PipeContext, point: u64) {
        let before = self.completed();
        self.gpu_signal(ctx, point);
        let t = now_ms();
        let after = self.completed();
        eprintln!(
            "rusticl: cl_khr_d3d11_sharing: release fence diag: point {point}: CL GPU signal queued at t={t:.3} ms (fence completed value {before} before, {after} after)"
        );
    }

    /// 诊断（只读）：D3D11 一侧此刻的完成值。不读点计数、不取锁，任意线程可调
    pub fn completed(&self) -> u64 {
        // SAFETY: fence 由 rusticl_d3d11_sync_create_release_fence 建，只在本结构的 destroy 里
        // 毁；调用方持有本结构的引用，destroy 还没调到（C 侧对空指针返回 0）
        unsafe { rusticl_d3d11_fence_completed(self.fence) }
    }

    /// 毁 D3D11 一侧的栅栏：C 侧先在 CPU 上等最后分配的点到了（最多 timeout_ms 毫秒），再放
    /// ID3D11Fence 的引用。D3D11 排着的 Wait 都不大于这一点，到了它们都已满足。只毁一次，
    /// 之后再调什么也不做；CL 侧导入的 cl 随字段释放
    fn destroy(&mut self, timeout_ms: u32) {
        let fence = std::mem::replace(&mut self.fence, ptr::null_mut());
        if fence.is_null() {
            return;
        }

        // SAFETY: fence 由 rusticl_d3d11_sync_create_release_fence 建，上面已置空，只毁这一次
        let rc = unsafe { rusticl_d3d11_fence_destroy(fence, timeout_ms) };
        if rc != 0 {
            ext_mem_reject(
                "D3D11 interop release fence",
                "destroy timeout ms",
                timeout_ms as i64,
                "the last release point was not reached before the fence was destroyed, the D3D11 fence reference is released anyway",
            );
        }
    }
}

impl Drop for ReleaseFence {
    fn drop(&mut self) {
        // 上下文销毁时已按总时限毁过的栅栏在这里什么也不做
        self.destroy(RELEASE_FENCE_DESTROY_TIMEOUT_MS);
    }
}

/// 诊断：此刻的时刻（毫秒，QueryPerformanceCounter），与 clinterop 的 NowMs 同一个时钟
pub fn now_ms() -> f64 {
    // SAFETY: 只读性能计数器
    unsafe { rusticl_d3d11_now_ms() }
}

/// 诊断行（只读）：release 在应用线程上把 D3D11 的 Wait 排好之后写一行，带此刻的时刻与栅栏的
/// 完成值。完成值已不小于 point 说明排 Wait 时这一点已经到了，而 CL 一侧还没推它
pub fn log_release_wait(fence: &ReleaseFence, point: u64) {
    let t = now_ms();
    let completed = fence.completed();
    eprintln!(
        "rusticl: cl_khr_d3d11_sharing: release fence diag: point {point}: D3D11 Wait queued at t={t:.3} ms, fence completed value {completed}"
    );
}

/// release 栅栏表的一项：栅栏、导入它的设备与当前用它的队列
struct ReleaseSlot {
    /// 弱引用不让队列活着，只用来认队列：弱引用在，队列对象的内存就不回收，别的队列不会
    /// 得到同一个地址
    owner: Weak<Queue>,
    /// CL 侧导入栅栏的设备。导入的 pipe_fence 只能在这台设备的管线上下文里推点，接手的新
    /// 队列必须在同一台设备上
    device: &'static Device,
    fence: Arc<ReleaseFence>,
}

/// 一台 CL 设备导入的 acquire 栅栏。D3D11 一侧只有一个 acquire 栅栏，上下文里每台设备各导入
/// 一份，队列只等自己设备上的那份
pub struct AcquireFence {
    cl: PipeFence,
}

// 可以跨线程共享的理由：cl 导入后不再改，只经 gpu_wait 在队列工作线程上用，与普通的
// pipe_fence 一样可以由同一台设备的几个队列的工作线程同时用
unsafe impl Send for AcquireFence {}
unsafe impl Sync for AcquireFence {}

impl AcquireFence {
    /// acquire：CL 的提交在 GPU 侧等 acquire 栅栏到 point。在队列工作线程上调，ctx 必须是导入
    /// 本栅栏的那台设备的管线上下文
    pub fn gpu_wait(&self, ctx: &PipeContext, point: u64) {
        self.cl.gpu_wait_point(ctx, point);
    }
}

/// acquire 栅栏的 D3D11 一侧（ID3D11Fence）的一份引用，供 CL 侧导入失败的设备在队列工作
/// 线程上 CPU 等点。引用随本结构放，栅栏活到等完为止，与上下文何时销毁无关
pub struct AcquireCpuFence {
    fence: *mut c_void,
}

// 可以跨线程共享的理由：只经 ID3D11Fence 自己的方法（GetCompletedValue、SetEventOnCompletion）
// 用，不经立即上下文；ID3D11Fence 的这两个方法任意线程可调
unsafe impl Send for AcquireCpuFence {}
unsafe impl Sync for AcquireCpuFence {}

impl AcquireCpuFence {
    /// 在 CPU 上等 acquire 栅栏到 point，不限时，不取锁。在队列工作线程上调。等待失败时写
    /// 原因（只写第一次、之后计数），回错误，调用方的事件按失败处理
    pub fn cpu_wait(&self, object: &str, point: u64) -> CLResult<()> {
        let mut hresult = 0u32;

        // SAFETY: fence 是本结构持有引用的 ID3D11Fence，活着
        let reason = unsafe { rusticl_d3d11_fence_cpu_wait(self.fence, point, &mut hresult) };
        if let Some(text) = reason_text(reason) {
            ext_mem_reject(
                object,
                "D3D11 interop acquire fence CPU wait HRESULT",
                hresult as i64,
                &format!("{text}, the acquire command fails"),
            );
            return Err(CL_OUT_OF_RESOURCES);
        }
        Ok(())
    }
}

impl Drop for AcquireCpuFence {
    fn drop(&mut self) {
        // SAFETY: 引用由 rusticl_d3d11_sync_acquire_fence_object 加，只放这一次
        unsafe { rusticl_d3d11_release_object(self.fence) };
    }
}

/// 一次 acquire 在队列工作线程上怎么等 D3D11 的 acquire 栅栏：没有实现插入的 GPU 拷贝、设备
/// 又导入成功时在 GPU 侧等；有 GPU 拷贝（GPU 影子）或导入失败时在 CPU 上等。选哪个见
/// rusticl_d3d11.h 的 rusticl_d3d11_acquire_wait
pub enum AcquireWait {
    Gpu(Arc<AcquireFence>),
    Cpu(AcquireCpuFence),
}

impl AcquireWait {
    /// 在队列工作线程上等 acquire 栅栏到 point，ctx 是本队列的管线上下文。
    ///
    /// CPU 等之前先冲刷 ctx：本队列此前 release 的信号可能还在管线上下文里没提交，D3D11 排在
    /// 这一点之前的 Wait 正等着它，不冲刷时两侧互等。GPU 影子的拷入排在 D3D11 的 Signal 之前，
    /// 等到这一点就是拷贝做完了，此后本队列的内核才写这张影子
    pub fn wait(&self, ctx: &PipeContext, object: &str, point: u64) -> CLResult<()> {
        match self {
            AcquireWait::Gpu(fence) => {
                fence.gpu_wait(ctx, point);
                Ok(())
            }
            AcquireWait::Cpu(fence) => {
                let _ = ctx.flush();
                // 诊断行：这条路上拷贝点先于内核由 CPU 等这一点保证，上板按这一行确认走的哪条
                eprintln!(
                    "rusticl: cl_khr_d3d11_sharing: {object}: acquire fence point {point}: the queue thread waits on the D3D11 fence on the CPU"
                );
                fence.cpu_wait(object, point)
            }
        }
    }
}

/// acquire 栅栏导入表的一项。fence 为 None 表示这台设备导入失败过，不再重试：这台设备上的
/// acquire 照样由 D3D11 Signal，改由队列工作线程在 CPU 上等这一点（AcquireCpuFence）
struct AcquireSlot {
    device: &'static Device,
    fence: Option<Arc<AcquireFence>>,
}

/// 一个上下文的 D3D11 同步状态：第一次 acquire 时建一次，之后复用，上下文销毁时毁。
///
/// 共享栅栏这条路上每个监视栅栏只有一个信号方（原因见 rusticl_d3d11.h 的同步一节）：
/// acquire 栅栏每个上下文一个，由 D3D11 推点、CL 的各队列等，上下文里每台 CL 设备各导入一份
/// （AcquireFence）；release 栅栏每个 CL 队列一个（ReleaseFence），由该队列推点、D3D11 等，
/// 在该队列的设备上导入。CL 侧导入的栅栏只能在导入它的设备上用。
pub struct Interop {
    path: SyncPath,
    /// C 侧的 D3D11 设备、立即上下文、acquire 栅栏与锁（rusticl_d3d11.c 的不透明结构）。用户
    /// 同步这条路上只有设备与立即上下文（拷贝式对象的拷贝要用），取不到立即上下文时是空指针
    sync: *mut rusticl_d3d11_sync,
    /// 各设备导入的 acquire 栅栏，每台设备第一次 acquire 时导入。只在持 InteropLock 时访问
    /// （锁的次序：先 InteropLock，再这把 Mutex）
    acquires: Mutex<Vec<AcquireSlot>>,
    /// 各队列的 release 栅栏。只在持 InteropLock 时访问，锁的次序同上
    releases: Mutex<Vec<ReleaseSlot>>,
}

// 可以跨线程共享的理由：
// - path 建好之后不再改；两张栅栏表只在持 InteropLock 时读写，表里的栅栏各自说明了跨线程
//   使用的理由。
// - C 侧结构里会变的部分（点计数、惰性建的查询对象）与设备、立即上下文上的调用都只经
//   InteropLock 访问，InteropLock 持有 C 侧的锁，同一时刻只有一个线程在用。立即上下文
//   不是自由线程的，InteropLock 只在应用调用 acquire 或 release 的线程上取，不在队列工作
//   线程上取。
// - 建（new）与毁（drop）时没有别的线程持有这个结构。
unsafe impl Send for Interop {}
unsafe impl Sync for Interop {}

/// 持有 C 侧同步状态的锁（rusticl_d3d11_sync_lock）。取点、退点、取 release 栅栏与 D3D11
/// 一侧的 Signal、Wait、drain 都是它的方法，不持锁调不到。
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
        unsafe { rusticl_d3d11_sync_unlock(self.interop.sync) };
    }
}

impl Interop {
    /// 选路并建同步状态。一个上下文的第一次 acquire 调一次
    pub fn new(ctx: &Context) -> CLResult<Self> {
        let object = "clEnqueueAcquireD3D11ObjectsKHR";

        // 应用自己同步时不建栅栏。拷贝式对象（GPU 影子与 CPU 暂存）的拷贝是实现插入的，
        // 应用同步不到，仍要立即上下文来排拷贝、要事件查询来等拷贝做完：只取立即上下文
        if interop_user_sync(ctx) {
            eprintln!(
                "rusticl: cl_khr_d3d11_sharing: CL_CONTEXT_INTEROP_USER_SYNC is CL_TRUE, acquire and release do not sync"
            );
            let mut sync: *mut rusticl_d3d11_sync = ptr::null_mut();
            if let Some(device) = ctx.d3d11_device.as_ref() {
                let mut reason: *const c_char = ptr::null();
                // SAFETY: device 由 D3D11DeviceRef 持有，活到上下文销毁为止
                let rc = unsafe {
                    rusticl_d3d11_sync_init_context(device.as_ptr(), &mut sync, &mut reason)
                };
                if rc != 0 {
                    sync = ptr::null_mut();
                    ext_mem_reject(
                        object,
                        "CL_CONTEXT_D3D11_DEVICE_KHR",
                        0,
                        &format!(
                            "{}, objects copied at acquire and release fail on this context",
                            reason_text(reason)
                                .unwrap_or("the D3D11 immediate context is not available")
                        ),
                    );
                }
            }
            return Ok(Self::bare(SyncPath::UserSync, sync));
        }

        let Some(device) = ctx.d3d11_device.as_ref() else {
            ext_mem_reject(
                object,
                "CL_CONTEXT_D3D11_DEVICE_KHR",
                0,
                "the context was not created with a D3D11 device to sync with",
            );
            return Err(CL_INVALID_CONTEXT);
        };

        let mut sync: *mut rusticl_d3d11_sync = ptr::null_mut();
        let mut nt_handle: *mut c_void = ptr::null_mut();
        let mut reason: *const c_char = ptr::null();
        let mut hresult = 0u32;

        // SAFETY: device 由 D3D11DeviceRef 持有，活到上下文销毁为止
        let rc = unsafe {
            rusticl_d3d11_sync_init(
                device.as_ptr(),
                &mut sync,
                &mut nt_handle,
                &mut reason,
                &mut hresult,
            )
        };

        // 两条路都要立即上下文，它拿不到就没有可用的同步做法
        if rc != 0 || sync.is_null() {
            ext_mem_reject(
                object,
                "D3D11 interop HRESULT",
                hresult as i64,
                reason_text(reason).unwrap_or("the D3D11 interop sync state could not be created"),
            );
            return Err(CL_INVALID_D3D11_DEVICE_KHR);
        }

        // 选路时降级过：写清是哪一次调用失败、HRESULT 多少、退到哪条路
        if let Some(text) = reason_text(reason) {
            eprintln!(
                "rusticl: {object}: {text} (hresult=0x{hresult:08x}), falling back to the D3D11 event query path"
            );
        }

        let shared = !nt_handle.is_null();
        // init 交出的句柄只表示 acquire 栅栏建成了：CL 侧导入的栅栏只能在导入它的设备上用，
        // 各设备第一次 acquire 时另取句柄导入（InteropLock::acquire_fence），这一份不用
        if shared {
            // SAFETY: 句柄由 CreateSharedHandle 给出，只关这一次
            unsafe { rusticl_d3d11_close_handle(nt_handle as u64) };
        }

        // SAFETY: C 侧只看两个布尔
        let path = match unsafe { rusticl_d3d11_sync_path(false, shared) } {
            PATH_USER_SYNC => SyncPath::UserSync,
            PATH_SHARED_FENCE => SyncPath::SharedFence,
            _ => SyncPath::EventQuery,
        };

        if shared {
            eprintln!(
                "rusticl: cl_khr_d3d11_sharing: shared fence path selected, acquire and release sync on the GPU"
            );
        } else {
            eprintln!(
                "rusticl: cl_khr_d3d11_sharing: event query path selected, acquire blocks the CPU until the D3D11 queue drains and release drains the CL queue"
            );
        }
        Ok(Self::bare(path, sync))
    }

    fn bare(path: SyncPath, sync: *mut rusticl_d3d11_sync) -> Self {
        Self {
            path,
            sync,
            acquires: Mutex::new(Vec::new()),
            releases: Mutex::new(Vec::new()),
        }
    }

    pub fn path(&self) -> SyncPath {
        self.path
    }

    /// 取 C 侧同步状态的锁，阻塞到拿到为止。只在应用调用 acquire 或 release 的线程上取，
    /// 规则见 rusticl_d3d11.h 的 rusticl_d3d11_sync_lock。用户同步这条路上只为拷贝式对象的
    /// 拷入拷出取；sync 为空时锁什么也不做，拷贝按"没有立即上下文"失败
    pub fn lock(&self) -> InteropLock<'_> {
        // SAFETY: sync 是选路时建的，只在这个结构销毁时毁；空指针由 C 侧放过
        unsafe { rusticl_d3d11_sync_lock(self.sync) };
        InteropLock {
            interop: self,
            _not_send: PhantomData,
        }
    }
}

const ACQUIRE_FIELD: &str = "D3D11 interop acquire fence point";
const RELEASE_FIELD: &str = "D3D11 interop release fence point";

impl InteropLock<'_> {
    /// 在 fence 上分配下一个点。0 不能拿来等（两侧都立刻满足），第一个点是 1
    fn take_point(
        &self,
        object: &str,
        field: &str,
        fence: *mut rusticl_d3d11_fence,
    ) -> CLResult<u64> {
        let mut point = 0u64;

        // SAFETY: 持锁；C 侧通过时写点，失败时写最后分配的点
        let reason = unsafe { rusticl_d3d11_fence_take_point(fence, &mut point) };
        check(object, field, point as i64, reason, CL_OUT_OF_RESOURCES)?;

        Ok(point)
    }

    /// 退回刚取的点：取点之后入队失败或 D3D11 不收 Signal 时调，栅栏上不留没有信号方的点
    fn return_point(&self, object: &str, field: &str, fence: *mut rusticl_d3d11_fence, point: u64) {
        // SAFETY: 持锁；C 侧只比较、改计数
        let rc = unsafe { rusticl_d3d11_fence_return_point(fence, point) };
        if rc != 0 {
            ext_mem_reject(
                object,
                field,
                point as i64,
                "the fence point to return is not the last one taken on this fence",
            );
        }
    }

    /// acquire 栅栏上的下一个点
    pub fn acquire_point(&self, object: &str) -> CLResult<u64> {
        // SAFETY: 持锁；事件查询路径上回空指针，C 侧按原因拒绝
        let fence = unsafe { rusticl_d3d11_sync_acquire_fence(self.interop.sync) };
        self.take_point(object, ACQUIRE_FIELD, fence)
    }

    pub fn return_acquire_point(&self, object: &str, point: u64) {
        // SAFETY: 同上
        let fence = unsafe { rusticl_d3d11_sync_acquire_fence(self.interop.sync) };
        self.return_point(object, ACQUIRE_FIELD, fence, point);
    }

    /// queue 自己的 release 栅栏上的下一个点
    pub fn release_point(&self, object: &str, fence: &ReleaseFence) -> CLResult<u64> {
        self.take_point(object, RELEASE_FIELD, fence.fence)
    }

    pub fn return_release_point(&self, object: &str, fence: &ReleaseFence, point: u64) {
        self.return_point(object, RELEASE_FIELD, fence.fence, point);
    }

    /// 一次 acquire 在队列工作线程上怎么等 D3D11 的 acquire 栅栏到 point。在应用线程上持锁调
    ///
    /// copies_on_gpu 是这次 acquire 有没有实现插入的 GPU 拷贝（GPU 影子）：有时在 CPU 上等
    /// D3D11 一侧的这一点（AcquireCpuFence），拷贝点先于内核这一条就不靠 CL 设备等导入的
    /// 栅栏。没有时照旧在 GPU 侧等本队列设备导入的那份（AcquireFence）。判定见
    /// rusticl_d3d11.h 的 rusticl_d3d11_acquire_wait
    pub fn acquire_wait(
        &self,
        object: &str,
        device: &'static Device,
        copies_on_gpu: bool,
    ) -> CLResult<AcquireWait> {
        let shared = self.interop.path() == SyncPath::SharedFence;
        // SAFETY: C 侧只看两个布尔，返回一个编号
        let wait = unsafe { rusticl_d3d11_acquire_wait(shared, copies_on_gpu) };

        if wait == ACQUIRE_WAIT_CPU {
            return Ok(AcquireWait::Cpu(self.acquire_cpu_fence(object)?));
        }

        match self.acquire_fence(object, device) {
            Some(fence) => Ok(AcquireWait::Gpu(fence)),
            None => Ok(AcquireWait::Cpu(self.acquire_cpu_fence(object)?)),
        }
    }

    /// 取 device 导入的 acquire 栅栏：这台设备第一次 acquire 时另取一个 NT 句柄并在它上面导入，
    /// 之后回同一份。取句柄或导入失败时写原因（只写第一次、之后计数）并返回 None，这台设备以后
    /// 也不再重试；调用方这次 acquire 照样让 D3D11 Signal，改由队列工作线程在 CPU 上等这一点
    /// （acquire_cpu_fence）。
    ///
    /// 在应用线程上持锁调
    fn acquire_fence(&self, object: &str, device: &'static Device) -> Option<Arc<AcquireFence>> {
        let mut slots = self.interop.acquires.lock().unwrap();

        if let Some(slot) = slots.iter().find(|slot| ptr::eq(slot.device, device)) {
            if slot.fence.is_none() {
                // 导入失败过：失败原因已在第一次写出。这里记这次 acquire 的退回，同样只写
                // 第一次、之后计数
                ext_mem_reject(
                    object,
                    "D3D11 interop acquire fence of the queue's device",
                    0,
                    "the acquire fence could not be imported on this device earlier, the queue thread waits on the CPU for the D3D11 acquire fence point",
                );
            }
            return slot.fence.clone();
        }

        let fence = self.import_acquire_fence(object, device);
        slots.push(AcquireSlot {
            device,
            fence: fence.clone(),
        });
        fence
    }

    /// 为 device 另取一个 acquire 栅栏的 NT 句柄并在它上面导入。导入得到的是本进程在这个栅栏上
    /// 的一份额外的打开引用，与 D3D11 那份互不影响
    /// 句柄归本进程：驱动已按它
    /// 打开对象，导入后即关掉
    fn import_acquire_fence(
        &self,
        object: &str,
        device: &'static Device,
    ) -> Option<Arc<AcquireFence>> {
        let mut nt_handle: *mut c_void = ptr::null_mut();
        let mut hresult = 0u32;

        // SAFETY: 持锁；C 侧通过时写句柄
        let reason = unsafe {
            rusticl_d3d11_sync_acquire_handle(self.interop.sync, &mut nt_handle, &mut hresult)
        };
        if let Some(text) = reason_text(reason) {
            ext_mem_reject(
                object,
                "D3D11 interop acquire fence HRESULT",
                hresult as i64,
                &format!("{text}, on this device the queue thread waits on the CPU for the D3D11 acquire fence point"),
            );
            return None;
        }

        let cl = device.screen().create_fence_win32(nt_handle as usize);
        // SAFETY: 句柄由 CreateSharedHandle 给出，只关这一次
        unsafe { rusticl_d3d11_close_handle(nt_handle as u64) };

        match cl {
            Some(cl) => Some(Arc::new(AcquireFence { cl })),
            None => {
                ext_mem_reject(
                    object,
                    "D3D11 interop acquire fence handle",
                    nt_handle as i64,
                    "CL import of the D3D11 shared acquire fence failed on the queue's device, on this device the queue thread waits on the CPU for the D3D11 acquire fence point",
                );
                None
            }
        }
    }

    /// acquire 栅栏的 D3D11 一侧加一份引用，交给 CL 侧导入失败的设备的 acquire 命令，由队列
    /// 工作线程在 CPU 上等点。只在共享栅栏这条路上调，回不到引用是内部的矛盾
    fn acquire_cpu_fence(&self, object: &str) -> CLResult<AcquireCpuFence> {
        // SAFETY: 持锁；sync 是选路时建的，只在 Interop 销毁时毁
        let fence = unsafe { rusticl_d3d11_sync_acquire_fence_object(self.interop.sync) };
        if fence.is_null() {
            ext_mem_reject(
                object,
                "D3D11 interop acquire fence",
                0,
                "the sync state has no acquire fence on the shared fence path",
            );
            return Err(CL_OUT_OF_RESOURCES);
        }
        Ok(AcquireCpuFence { fence })
    }

    /// 取 queue 的 release 栅栏：用过的回同一个；第一次 release 时接手一个已空闲的（原队列已
    /// 销毁、栅栏上的点都已到、在同一台设备上导入），没有就新建。取不到（到了上限、建或导入
    /// 失败）时写原因（只写第一次、之后计数）并返回 None，调用方这次 release 退回在 CPU 上等
    /// CL 做完。
    ///
    /// 在应用线程上持锁调：建栅栏要调应用的 D3D11 设备
    pub fn release_fence(&self, object: &str, queue: &Arc<Queue>) -> Option<Arc<ReleaseFence>> {
        let mut slots = self.interop.releases.lock().unwrap();
        let me = Arc::as_ptr(queue);

        if let Some(slot) = slots.iter().find(|slot| ptr::eq(slot.owner.as_ptr(), me)) {
            return Some(slot.fence.clone());
        }

        // 接手的条件三条都要：原队列已销毁，不会再推点；最后一个点已到，D3D11 没有排着的
        // 等待、原队列也没有尚未执行的信号；栅栏在新队列的设备上导入，新队列的管线上下文才能
        // 推它（上下文里有几台设备时，别的设备导入的栅栏不能用）。新队列接着从最后一个点往上
        // 推，栅栏仍单调
        if let Some(slot) = slots.iter_mut().find(|slot| {
            ptr::eq(slot.device, queue.device)
                && slot.owner.strong_count() == 0
                // SAFETY: 持锁；栅栏归表项，活着
                && unsafe { rusticl_d3d11_fence_idle(slot.fence.fence) }
        }) {
            slot.owner = Arc::downgrade(queue);
            return Some(slot.fence.clone());
        }

        if slots.len() >= MAX_RELEASE_FENCES {
            ext_mem_reject(
                object,
                "D3D11 interop release fences in the context",
                slots.len() as i64,
                "every release fence of the context belongs to a live queue or has pending points, this release waits on the CPU",
            );
            return None;
        }

        let fence = self.create_release_fence(object, queue)?;
        slots.push(ReleaseSlot {
            owner: Arc::downgrade(queue),
            device: queue.device,
            fence: fence.clone(),
        });
        Some(fence)
    }

    /// 建一个 release 栅栏并在 queue 的设备上导入
    fn create_release_fence(&self, object: &str, queue: &Queue) -> Option<Arc<ReleaseFence>> {
        let mut fence: *mut rusticl_d3d11_fence = ptr::null_mut();
        let mut nt_handle: *mut c_void = ptr::null_mut();
        let mut hresult = 0u32;

        // SAFETY: 持锁，在应用线程上；C 侧通过时写栅栏与句柄
        let reason = unsafe {
            rusticl_d3d11_sync_create_release_fence(
                self.interop.sync,
                &mut fence,
                &mut nt_handle,
                &mut hresult,
            )
        };
        if let Some(text) = reason_text(reason) {
            ext_mem_reject(
                object,
                "D3D11 interop release fence HRESULT",
                hresult as i64,
                &format!("{text}, this release waits on the CPU"),
            );
            return None;
        }

        let cl = queue.device.screen().create_fence_win32(nt_handle as usize);
        // SAFETY: 句柄由 CreateSharedHandle 给出，只关这一次
        unsafe { rusticl_d3d11_close_handle(nt_handle as u64) };

        match cl {
            Some(cl) => Some(Arc::new(ReleaseFence { fence, cl })),
            None => {
                ext_mem_reject(
                    object,
                    "D3D11 interop release fence handle",
                    nt_handle as i64,
                    "CL import of the D3D11 shared release fence failed, this release waits on the CPU",
                );
                // SAFETY: 栅栏刚建，没有分配过点，不会等
                unsafe { rusticl_d3d11_fence_destroy(fence, 0) };
                None
            }
        }
    }

    /// acquire：D3D11 一侧把 acquire 栅栏推到 point，随即冲刷立即上下文，不阻塞（理由见
    /// rusticl_d3d11.c 的 rusticl_d3d11_sync_signal）。
    ///
    /// D3D11 一侧的调用（本函数、d3d11_wait、drain 与建 release 栅栏）都用应用的设备或立即
    /// 上下文：立即上下文同一时刻只许一个线程调用，应用线程随时可能在用它，所以 InteropLock
    /// 只在应用调用 acquire 或 release 的线程上取
    pub fn d3d11_signal(&self, object: &str, point: u64) -> CLResult<()> {
        let mut hresult = 0u32;

        // SAFETY: 持锁；sync 是选路时建的，只在 Interop 销毁时毁
        let rc = unsafe { rusticl_d3d11_sync_signal(self.interop.sync, point, &mut hresult) };
        if rc == 0 {
            return Ok(());
        }

        ext_mem_reject(
            object,
            "ID3D11DeviceContext4::Signal HRESULT",
            hresult as i64,
            "the D3D11 immediate context did not take the interop fence signal",
        );
        Err(CL_OUT_OF_RESOURCES)
    }

    /// release：D3D11 一侧等 fence 到 point。此后提交的 D3D11 命令都排在 CL 做完之后，不阻塞
    pub fn d3d11_wait(&self, object: &str, fence: &ReleaseFence, point: u64) -> CLResult<()> {
        let mut hresult = 0u32;

        // SAFETY: 同上；fence 由调用方持有，活着
        let rc = unsafe {
            rusticl_d3d11_sync_wait(self.interop.sync, fence.fence, point, &mut hresult)
        };
        if rc == 0 {
            return Ok(());
        }

        ext_mem_reject(
            object,
            "ID3D11DeviceContext4::Wait HRESULT",
            hresult as i64,
            "the D3D11 immediate context did not take the interop fence wait",
        );
        Err(CL_OUT_OF_RESOURCES)
    }

    /// 事件查询：D3D11 的 Flush 加一个 D3D11_QUERY_EVENT，CPU 持锁等到 D3D11 的命令做完。
    ///
    /// 只在事件查询这条路上调：这条路上 D3D11 不等任何 CL 栅栏，持锁等不会卡住别的线程。共享
    /// 栅栏这条路上 D3D11 可能排着某个 CL 队列 release 点的 Wait，而那一点又可能等应用随后才
    /// 置位的用户事件，持锁在应用线程上等会永远等不到，所以那条路不用本函数
    pub fn drain(&self, object: &str) -> CLResult<()> {
        let mut hresult = 0u32;

        // SAFETY: 同上
        let rc = unsafe { rusticl_d3d11_sync_drain(self.interop.sync, &mut hresult) };
        if rc == 0 {
            return Ok(());
        }

        ext_mem_reject(
            object,
            "D3D11_QUERY_EVENT HRESULT",
            hresult as i64,
            "the D3D11 event query did not complete",
        );
        Err(CL_OUT_OF_RESOURCES)
    }
}

impl Drop for Interop {
    fn drop(&mut self) {
        // 先毁各队列的 release 栅栏，再毁 C 侧状态。栅栏不依赖 C 侧状态，只是让放引用的
        // 次序与建的次序相反。
        //
        // 毁栅栏要在 CPU 上等它最后一个点，表里的栅栏共用一个总时限，依次毁，每个只用前面
        // 剩下的时间：表最多 64 项，各等满上限时销毁上下文会阻塞很久。时间用完后的栅栏不再
        // 等，未到点时照样写原因。还在事件里的栅栏引用随事件释放，那时按单个栅栏的上限等
        let deadline = Instant::now() + Duration::from_millis(RELEASE_FENCE_DESTROY_TIMEOUT_MS.into());
        for slot in self.releases.get_mut().unwrap().drain(..) {
            if let Ok(mut fence) = Arc::try_unwrap(slot.fence) {
                let left = deadline.saturating_duration_since(Instant::now()).as_millis();
                fence.destroy(left.min(RELEASE_FENCE_DESTROY_TIMEOUT_MS.into()) as u32);
            }
        }
        self.acquires.get_mut().unwrap().clear();
        // SAFETY: sync 由选路时建，只在这里毁一次（空指针由 C 侧放过）
        unsafe { rusticl_d3d11_sync_destroy(self.sync) };
    }
}

// ---- 拷贝式影子（第一期） --------------------------------------------------------
//
// 零拷贝打不开的二维纹理缺省走 GPU 影子（设 RUSTICL_D3D11_GPU_SHADOW=0 时关），影子无法创建
// 或导入失败的以及缓冲、三维纹理走 CPU 暂存（选路见 route）。D3D11 一侧的拷贝都在应用调用 acquire 或 release 的线程上持
// InteropLock 排进立即上下文（线程归属与原有的 Signal、Wait 相同）；CPU 暂存的 CL 一侧读写
// 在队列工作线程上，排在 acquire 或 release 这条命令里，按队列顺序与内核排好。

/// CL 一侧的对象。CPU 暂存的读写要按缓冲或图像分开调
#[derive(Clone)]
pub enum ClObject {
    Buffer(Arc<Buffer>),
    Image(Arc<Image>),
}

impl ClObject {
    pub fn of(mem: &Mem) -> Self {
        match mem {
            Mem::Buffer(b) => ClObject::Buffer(b.clone()),
            Mem::Image(i) => ClObject::Image(i.clone()),
        }
    }
}

/// 一个拷贝式对象的 D3D11 一侧：影子纹理或 STAGING 资源（C 侧的 rusticl_d3d11_copy），
/// CPU 暂存另有一块紧排的主机缓冲。挂在 D3DShare::D3D11 上，随内存对象销毁
pub struct Shadow {
    route: Route,
    copy: *mut rusticl_d3d11_copy,
    /// 对象不是 CL_MEM_READ_ONLY：release 时要拷回。CL_MEM_WRITE_ONLY 照样拷入：内核可能只写
    /// 一部分，拷回时没写到的地方要保持原值
    copy_back: bool,
    /// CL 一侧的宽高深（缓冲是 [字节数, 1, 1]）与紧排的行字节
    extent: [usize; 3],
    row_bytes: usize,
    /// CPU 暂存的主机缓冲。acquire 时应用线程写、队列工作线程读进 CL 对象；release 时队列
    /// 工作线程从 CL 对象读出、应用线程交给 D3D11
    host: Mutex<Vec<u8>>,
    /// CPU 暂存：release 那条命令已把 CL 对象读进主机缓冲。命令没执行（依赖失败）时不拷回，
    /// D3D11 的资源保持 acquire 之前的内容。GPU 影子没有主机读回，这个标志恒为假，它的拷回
    /// 按入口等没等到本队列此前提交的工作定（见 copy_out 与 rusticl_d3d11.h 的
    /// rusticl_d3d11_cl_content_ready）
    fresh: AtomicBool,
}

// 可以跨线程共享的理由：copy 指向的 C 侧结构只在持 InteropLock 时经它的拷贝函数用（立即
// 上下文由那把锁串行），建在构造时、毁在 Drop 里（此时已没有别的引用，只放 COM 引用）；
// host 与 fresh 自带同步
unsafe impl Send for Shadow {}
unsafe impl Sync for Shadow {}

impl Drop for Shadow {
    fn drop(&mut self) {
        // SAFETY: copy 由构造时的 C 函数建，只在这里毁一次
        unsafe { rusticl_d3d11_copy_destroy(self.copy) };
    }
}

impl Shadow {
    fn bare(
        route: Route,
        copy: *mut rusticl_d3d11_copy,
        geom: &SubresourceGeom,
        pixel: usize,
        flags: cl_mem_flags,
    ) -> Self {
        let extent = [
            geom.width as usize,
            geom.height as usize,
            geom.depth as usize,
        ];
        Self {
            route,
            copy,
            copy_back: flags & cl_mem_flags::from(CL_MEM_READ_ONLY) == 0,
            extent,
            row_bytes: extent[0] * pixel,
            host: Mutex::new(Vec::new()),
            fresh: AtomicBool::new(false),
        }
    }

    /// 建 GPU 影子并取 NT 句柄，句柄交调用方按外部内存导入。无法创建时返回 C 侧的原因与 HRESULT，
    /// 调用方退到 CPU 暂存
    pub fn gpu(
        device: &D3D11DeviceRef,
        resource: *mut c_void,
        subresource: cl_uint,
        info: &ResourceInfo,
        geom: &SubresourceGeom,
        pixel: usize,
        flags: cl_mem_flags,
    ) -> Result<(Self, SharedHandle), (&'static str, u32)> {
        let mut copy: *mut rusticl_d3d11_copy = ptr::null_mut();
        let mut handle = 0u64;
        let mut hresult = 0u32;

        // SAFETY: device 由上下文持有引用；resource 已过 resource_desc 与设备核对，是活的
        // ID3D11Resource；C 侧通过时写 copy 与 handle
        let reason = unsafe {
            rusticl_d3d11_copy_create_shadow(
                device.as_ptr(),
                resource,
                subresource,
                info,
                geom,
                &mut copy,
                &mut handle,
                &mut hresult,
            )
        };
        if let Some(text) = reason_text(reason) {
            return Err((text, hresult));
        }

        Ok((
            Self::bare(Route::GpuShadow, copy, geom, pixel, flags),
            SharedHandle(handle),
        ))
    }

    /// 建 CPU 暂存：STAGING 资源与紧排的主机缓冲。pixel 是每像素字节，缓冲给 1
    pub fn cpu(
        object: &str,
        device: &D3D11DeviceRef,
        resource: *mut c_void,
        subresource: cl_uint,
        info: &ResourceInfo,
        geom: &SubresourceGeom,
        pixel: usize,
        flags: cl_mem_flags,
    ) -> CLResult<Self> {
        let mut copy: *mut rusticl_d3d11_copy = ptr::null_mut();
        let mut hresult = 0u32;

        // SAFETY: 同 gpu；C 侧通过时写 copy
        let reason = unsafe {
            rusticl_d3d11_copy_create_staging(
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

        let shadow = Self::bare(Route::CpuStaging, copy, geom, pixel, flags);
        // SAFETY: copy 刚建好
        let size = unsafe { rusticl_d3d11_copy_host_size(copy) } as usize;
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

    pub fn route(&self) -> Route {
        self.route
    }

    /// release 时要不要拷回
    pub fn copies_back(&self) -> bool {
        self.copy_back
    }

    /// acquire（队列工作线程）：把主机缓冲写进 CL 对象。只用于 CPU 暂存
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

    /// release（队列工作线程）：把 CL 对象读进主机缓冲，读成了才记下可以拷回。只用于 CPU 暂存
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
    /// acquire：D3D11 一侧把应用的子资源拷进影子（GPU，只排队）或拷进 STAGING 再读进主机
    /// 缓冲（CPU，阻塞到 D3D11 做完这次拷贝）。在应用线程上持锁调，排在 Signal 或事件查询
    /// 之前，CL 一侧等到的点覆盖这次拷贝
    pub fn copy_in(&self, object: &str, shadow: &Shadow) -> CLResult<()> {
        let mut hresult = 0u32;

        let reason = match shadow.route {
            // SAFETY: 持锁；sync 与 copy 都活着
            Route::GpuShadow => unsafe {
                rusticl_d3d11_copy_shadow_in(self.interop.sync, shadow.copy)
            },
            Route::CpuStaging => {
                let mut host = shadow.host.lock().unwrap();
                shadow.fresh.store(false, Ordering::Relaxed);
                // SAFETY: 持锁；host 是本对象建时按 rusticl_d3d11_copy_host_size 分配的
                unsafe {
                    rusticl_d3d11_copy_download(
                        self.interop.sync,
                        shadow.copy,
                        host.as_mut_ptr().cast(),
                        host.len() as u64,
                        &mut hresult,
                    )
                }
            }
            Route::ZeroCopy => ptr::null(),
        };

        match reason_text(reason) {
            None => Ok(()),
            Some(text) => {
                ext_mem_reject(object, "D3D11 copy-in HRESULT", hresult as i64, text);
                Err(CL_OUT_OF_RESOURCES)
            }
        }
    }

    /// release：D3D11 一侧把影子拷回应用的子资源，或把主机缓冲经 STAGING 拷回。只排队；
    /// 调用方保证 CL 一侧已做完（读回排在入口返回之前，见 api/memory.rs 的 release）。
    /// CL_MEM_READ_ONLY 的对象不拷回；CL 的内容还没就绪时不拷回（判据见 rusticl_d3d11.h 的
    /// rusticl_d3d11_cl_content_ready 与 rusticl_d3d_wait.h 的 rusticl_d3d_copy_back），D3D11
    /// 的资源保持 acquire 之前的内容。prior_work_done 是 release 入口这次等本队列此前提交的
    /// 工作是否等到并成功：GPU 影子没有主机读回，它的拷回就靠这一条
    pub fn copy_out(&self, object: &str, shadow: &Shadow, prior_work_done: bool) -> CLResult<()> {
        let fresh = shadow.fresh.swap(false, Ordering::Acquire);

        // SAFETY: C 侧只看两个布尔加一个路编号
        let ready = unsafe {
            rusticl_d3d11_cl_content_ready(shadow.route.code(), fresh, prior_work_done)
        };
        // SAFETY: C 侧只看两个布尔
        if !unsafe { rusticl_d3d_copy_back(shadow.copies_back(), ready) } {
            if shadow.copies_back() {
                ext_mem_reject(
                    object,
                    "memory object",
                    shadow as *const Shadow as usize as i64,
                    "the CL content was not ready when the release ran, the D3D11 resource keeps its content",
                );
            }
            return Ok(());
        }

        let mut hresult = 0u32;
        let reason = match shadow.route {
            // SAFETY: 持锁；sync 与 copy 都活着
            Route::GpuShadow => unsafe {
                rusticl_d3d11_copy_shadow_out(self.interop.sync, shadow.copy)
            },
            Route::CpuStaging => {
                let host = shadow.host.lock().unwrap();
                // SAFETY: 持锁；host 的大小同上
                unsafe {
                    rusticl_d3d11_copy_upload(
                        self.interop.sync,
                        shadow.copy,
                        host.as_ptr().cast(),
                        host.len() as u64,
                        &mut hresult,
                    )
                }
            }
            Route::ZeroCopy => ptr::null(),
        };

        match reason_text(reason) {
            None => Ok(()),
            Some(text) => {
                ext_mem_reject(object, "D3D11 copy-out HRESULT", hresult as i64, text);
                Err(CL_OUT_OF_RESOURCES)
            }
        }
    }
}
