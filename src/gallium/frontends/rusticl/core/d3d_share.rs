// Copyright © 2026 Meari
// SPDX-License-Identifier: MIT

// D3D 互操作的共用记账：D3D11、D3D10 与 D3D9 媒体表面三种 API 各带自己的资源指针、子资源号
// 或平面号与查询要返回的值。"同一资源的同一子资源只能建一份对象"的进程级登记表、取得状态的
// 读写与内核入队时的未取得检查都按 API 种类分派。
//
// 资源的 COM 指针按整数存：对象构造时取一份引用、销毁时放掉，查询入口才能返回活的指针。
// 取放经 rusticl_d3d11.h 的 IUnknown 调用，与 API 无关；只有 Windows 上有 D3D 对象，其它
// 平台上这些函数是空的，登记表始终为空。
// 文档：CMP-FEAT-D3D11、CMP-FEAT-DX9

use crate::api::icd::CLResult;
use crate::core::memory::{ext_mem_reject, MemBase};
use rusticl_opencl_gen::*;

use std::collections::BTreeSet;
use std::ffi::c_char;
use std::ffi::c_void;
use std::ffi::CStr;
use std::sync::atomic::Ordering;
#[cfg(windows)]
use std::sync::Arc;
use std::sync::Mutex;

#[cfg(windows)]
use crate::core::d3d10::Shadow as D3D10Shadow;
#[cfg(windows)]
use crate::core::d3d11::Shadow;
#[cfg(windows)]
use crate::core::dx9::Shadow as D3D9Shadow;

#[cfg(windows)]
use mesa_rust_gen::{
    rusticl_d3d11_check_use, rusticl_d3d11_release_object, rusticl_d3d11_retain_object,
};

/// D3D 互操作的 API 种类。登记表的键与内核入队检查的错误码按它分派。
#[derive(Clone, Copy, Debug, Eq, Ord, PartialEq, PartialOrd)]
pub enum D3DApi {
    D3D11,
    D3D10,
    D3D9,
}

impl D3DApi {
    /// 内核命令用到未取得的对象时本 API 的错误码。三个码分别在 cl_d3d11.h、cl_d3d10.h 与
    /// cl_dx9_media_sharing.h 里，取值互不相同。这三个头只有 Windows 上有，判定本身也只在
    /// Windows 上可达
    #[cfg(windows)]
    pub fn not_acquired_error(self) -> cl_int {
        match self {
            D3DApi::D3D11 => CL_D3D11_RESOURCE_NOT_ACQUIRED_KHR,
            D3DApi::D3D10 => CL_D3D10_RESOURCE_NOT_ACQUIRED_KHR,
            D3DApi::D3D9 => CL_DX9_MEDIA_SURFACE_NOT_ACQUIRED_KHR,
        }
    }
}

/// 一份按 D3D 资源建的内存对象的互操作信息。
pub enum D3DShare {
    /// cl_khr_d3d11_sharing：ID3D11Resource 与子资源号。shadow 是拷贝式对象（GPU 影子或
    /// CPU 暂存）的 D3D11 一侧，零拷贝的对象为 None
    D3D11 {
        resource: usize,
        subresource: cl_uint,
        #[cfg(windows)]
        shadow: Option<Arc<Shadow>>,
    },
    /// cl_khr_d3d10_sharing：ID3D10Resource 与子资源号。shadow 是拷贝式对象（CPU 暂存）的
    /// D3D10 一侧，零拷贝的对象为 None
    D3D10 {
        resource: usize,
        subresource: cl_uint,
        #[cfg(windows)]
        shadow: Option<Arc<D3D10Shadow>>,
    },
    /// cl_khr_dx9_media_sharing：适配器类型、应用交入的表面信息原样一份与平面号。
    /// 表面信息是 cl_dx9_media_sharing.h 的结构，那个头只有 Windows 上有
    /// cl_khr_dx9_media_sharing：适配器类型、表面信息原样一份与平面号。shadow 是拷贝式对象
    /// （CPU 暂存）的 D3D9 一侧，零拷贝的对象为 None
    #[cfg(windows)]
    D3D9 {
        adapter_type: cl_dx9_media_adapter_type_khr,
        surface_info: cl_dx9_surface_info_khr,
        plane: cl_uint,
        shadow: Option<Arc<D3D9Shadow>>,
    },
}

// 可以跨线程共享的理由：D3D9 的表面信息里是两个指针，只按原值写回查询、不在别的线程上
// 解引用；COM 引用在构造时取、Drop 时放，指针在对象的整个生命期内有效。
unsafe impl Send for D3DShare {}
unsafe impl Sync for D3DShare {}

/// 登记表的键：API 种类、资源指针与子资源号或平面号。
#[derive(Clone, Copy, Debug, Eq, Ord, PartialEq, PartialOrd)]
struct ShareKey {
    api: D3DApi,
    resource: usize,
    subresource: cl_uint,
}

impl ShareKey {
    fn new(api: D3DApi, resource: usize, subresource: cl_uint) -> Self {
        Self {
            api,
            resource,
            subresource,
        }
    }
}

/// 已建了内存对象的 D3D 资源与子资源号，整个进程一张表。规范的条件是"这张资源的这个子资源
/// 已用对应的 clCreateFrom* 建过对象"，不限于同一个上下文，所以三种 API 的登记放在一处
static D3D_SHARE_OBJECTS: Mutex<BTreeSet<ShareKey>> = Mutex::new(BTreeSet::new());

/// 登记一项。已登记过（同一 API 的同一资源同一子资源已有对象）时返回 None
fn register(key: ShareKey) -> Option<()> {
    if D3D_SHARE_OBJECTS.lock().unwrap().insert(key) {
        Some(())
    } else {
        None
    }
}

/// 去掉一项
fn unregister(key: ShareKey) {
    D3D_SHARE_OBJECTS.lock().unwrap().remove(&key);
}

impl D3DShare {
    /// 按 D3D11 的资源建的对象。同一资源的同一子资源已有对象时返回 None。缓冲的子资源号给 0
    pub fn from_d3d11(resource: usize, subresource: cl_uint) -> Option<Self> {
        register(ShareKey::new(D3DApi::D3D11, resource, subresource))?;
        com_retain(resource);
        Some(Self::D3D11 {
            resource,
            subresource,
            #[cfg(windows)]
            shadow: None,
        })
    }

    /// 挂上拷贝式对象的 D3D11 一侧。只对 D3D11 的对象有效
    #[cfg(windows)]
    pub fn set_d3d11_shadow(&mut self, new: Arc<Shadow>) {
        if let D3DShare::D3D11 { shadow, .. } = self {
            *shadow = Some(new);
        }
    }

    /// 按 D3D10 的共享纹理建的对象。同一资源的同一子资源已有对象时返回 None
    pub fn from_d3d10(resource: usize, subresource: cl_uint) -> Option<Self> {
        register(ShareKey::new(D3DApi::D3D10, resource, subresource))?;
        com_retain(resource);
        Some(Self::D3D10 {
            resource,
            subresource,
            #[cfg(windows)]
            shadow: None,
        })
    }

    /// 挂上拷贝式对象的 D3D10 一侧。只对 D3D10 的对象有效
    #[cfg(windows)]
    pub fn set_d3d10_shadow(&mut self, new: Arc<D3D10Shadow>) {
        if let D3DShare::D3D10 { shadow, .. } = self {
            *shadow = Some(new);
        }
    }

    /// 按 D3D9 的共享媒体表面建的对象。同一表面的同一平面已有对象时返回 None。
    /// surface_info 原样留一份，供 CL_MEM_DX9_MEDIA_SURFACE_INFO_KHR 查询
    #[cfg(windows)]
    pub fn from_d3d9(
        adapter_type: cl_dx9_media_adapter_type_khr,
        surface_info: cl_dx9_surface_info_khr,
        plane: cl_uint,
    ) -> Option<Self> {
        let resource = surface_info.resource as usize;
        register(ShareKey::new(D3DApi::D3D9, resource, plane))?;
        com_retain(resource);
        Some(Self::D3D9 {
            adapter_type,
            surface_info,
            plane,
            shadow: None,
        })
    }

    /// 挂上拷贝式对象的 D3D9 一侧。只对 D3D9 的对象有效
    #[cfg(windows)]
    pub fn set_d3d9_shadow(&mut self, new: Arc<D3D9Shadow>) {
        if let D3DShare::D3D9 { shadow, .. } = self {
            *shadow = Some(new);
        }
    }

    /// 本对象所属的 API
    pub fn api(&self) -> D3DApi {
        match self {
            D3DShare::D3D11 { .. } => D3DApi::D3D11,
            D3DShare::D3D10 { .. } => D3DApi::D3D10,
            #[cfg(windows)]
            D3DShare::D3D9 { .. } => D3DApi::D3D9,
        }
    }

    /// 资源指针。D3D9 的是表面信息里的 resource
    fn resource(&self) -> usize {
        match self {
            D3DShare::D3D11 { resource, .. } | D3DShare::D3D10 { resource, .. } => *resource,
            #[cfg(windows)]
            D3DShare::D3D9 { surface_info, .. } => surface_info.resource as usize,
        }
    }

    /// 子资源号。D3D9 的是平面号
    fn subresource(&self) -> cl_uint {
        match self {
            D3DShare::D3D11 { subresource, .. } | D3DShare::D3D10 { subresource, .. } => {
                *subresource
            }
            #[cfg(windows)]
            D3DShare::D3D9 { plane, .. } => *plane,
        }
    }

    fn key(&self) -> ShareKey {
        ShareKey::new(self.api(), self.resource(), self.subresource())
    }
}

impl Drop for D3DShare {
    fn drop(&mut self) {
        unregister(self.key());
        com_release(self.resource());
    }
}

/// 取一份 COM 引用。与 API 无关：D3D11 与 D3D10 的资源、D3D9 的表面都是 IUnknown
#[cfg(windows)]
fn com_retain(object: usize) {
    // SAFETY: 调用方保证 object 在调用时是活的 COM 对象，Drop 里放的是同一份
    unsafe { rusticl_d3d11_retain_object(object as *mut c_void) }
}

#[cfg(windows)]
fn com_release(object: usize) {
    // SAFETY: 引用由 com_retain 取，只在这里放一次
    unsafe { rusticl_d3d11_release_object(object as *mut c_void) }
}

// 其它平台上没有 D3D 对象，引用不取也不放
#[cfg(not(windows))]
fn com_retain(_object: usize) {}

#[cfg(not(windows))]
fn com_release(_object: usize) {}

impl MemBase {
    /// 这份对象带不带 D3D 互操作信息。不带的对象在内核入队检查里通过
    pub fn d3d_share(&self) -> Option<&D3DShare> {
        self.d3d.as_ref()
    }

    /// 这份对象现在是不是由 CL 持有（acquire 之后、release 之前）。外部内存的 acquire 与
    /// release 与 D3D 互操作共用这一格
    pub fn is_acquired(&self) -> bool {
        self.acquired.load(Ordering::Relaxed)
    }

    /// 改"由 CL 持有"这个状态。acquire 与 release 的事件线程调它
    pub fn set_acquired(&self, acquired: bool) {
        self.acquired.store(acquired, Ordering::Relaxed);
    }

    /// cl_khr_d3d11_sharing：对象是不是按 D3D11 的资源建的。外部内存的 acquire 与 release
    /// 用它拒绝由 D3D11 资源建的对象
    pub fn is_d3d11(&self) -> bool {
        matches!(self.d3d, Some(D3DShare::D3D11 { .. }))
    }

    /// cl_khr_d3d11_sharing：拷贝式对象的 D3D11 一侧。零拷贝与不是 D3D11 的对象返回 None，
    /// acquire 与 release 据此决定要不要拷
    #[cfg(windows)]
    pub fn d3d11_shadow(&self) -> Option<&Arc<Shadow>> {
        match &self.d3d {
            Some(D3DShare::D3D11 {
                shadow: Some(shadow),
                ..
            }) => Some(shadow),
            _ => None,
        }
    }

    /// cl_khr_d3d11_sharing：clGetMemObjectInfo(CL_MEM_D3D11_RESOURCE_KHR) 读它。对象不是
    /// 按 D3D11 的资源建的时候返回 None，查询入口据此返回 CL_INVALID_D3D11_RESOURCE_KHR
    pub fn d3d11_resource(&self) -> Option<*mut c_void> {
        match self.d3d {
            Some(D3DShare::D3D11 { resource, .. }) => Some(resource as *mut c_void),
            _ => None,
        }
    }

    /// cl_khr_d3d11_sharing：clGetImageInfo(CL_IMAGE_D3D11_SUBRESOURCE_KHR) 读它
    pub fn d3d11_subresource(&self) -> Option<cl_uint> {
        match self.d3d {
            Some(D3DShare::D3D11 { subresource, .. }) => Some(subresource),
            _ => None,
        }
    }

    /// cl_khr_d3d10_sharing：对象是不是按 D3D10 的共享纹理建的。acquire 与 release 用它拒绝
    /// 不是 D3D10 资源的对象
    pub fn is_d3d10(&self) -> bool {
        matches!(self.d3d, Some(D3DShare::D3D10 { .. }))
    }

    /// cl_khr_d3d10_sharing：clGetMemObjectInfo(CL_MEM_D3D10_RESOURCE_KHR) 读它。对象不是
    /// 按 D3D10 的共享纹理建的时候返回 None，查询入口据此返回 CL_INVALID_D3D10_RESOURCE_KHR
    pub fn d3d10_resource(&self) -> Option<*mut c_void> {
        match self.d3d {
            Some(D3DShare::D3D10 { resource, .. }) => Some(resource as *mut c_void),
            _ => None,
        }
    }

    /// cl_khr_d3d10_sharing：clGetImageInfo(CL_IMAGE_D3D10_SUBRESOURCE_KHR) 读它
    pub fn d3d10_subresource(&self) -> Option<cl_uint> {
        match self.d3d {
            Some(D3DShare::D3D10 { subresource, .. }) => Some(subresource),
            _ => None,
        }
    }

    /// cl_khr_dx9_media_sharing：对象是不是按 D3D9 的共享媒体表面建的。acquire 与 release
    /// 用它拒绝不是 D3D9 表面的对象
    #[cfg(windows)]
    pub fn is_d3d9(&self) -> bool {
        matches!(self.d3d, Some(D3DShare::D3D9 { .. }))
    }

    /// cl_khr_dx9_media_sharing：clGetMemObjectInfo(CL_MEM_DX9_MEDIA_ADAPTER_TYPE_KHR) 读它
    #[cfg(windows)]
    pub fn d3d9_adapter_type(&self) -> Option<cl_dx9_media_adapter_type_khr> {
        match self.d3d {
            Some(D3DShare::D3D9 { adapter_type, .. }) => Some(adapter_type),
            _ => None,
        }
    }

    /// cl_khr_dx9_media_sharing：clGetMemObjectInfo(CL_MEM_DX9_MEDIA_SURFACE_INFO_KHR) 读它，
    /// 回建对象时交入的表面信息原样
    #[cfg(windows)]
    pub fn d3d9_surface_info(&self) -> Option<cl_dx9_surface_info_khr> {
        match self.d3d {
            Some(D3DShare::D3D9 { surface_info, .. }) => Some(surface_info),
            _ => None,
        }
    }

    /// cl_khr_dx9_media_sharing：clGetImageInfo(CL_IMAGE_DX9_MEDIA_PLANE_KHR) 读它
    #[cfg(windows)]
    pub fn d3d9_plane(&self) -> Option<cl_uint> {
        match self.d3d {
            Some(D3DShare::D3D9 { plane, .. }) => Some(plane),
            _ => None,
        }
    }

    /// cl_khr_d3d10_sharing：拷贝式对象的 D3D10 一侧。零拷贝与不是 D3D10 的对象返回 None，
    /// acquire 与 release 据此决定要不要拷
    #[cfg(windows)]
    pub fn d3d10_shadow(&self) -> Option<&Arc<D3D10Shadow>> {
        match &self.d3d {
            Some(D3DShare::D3D10 {
                shadow: Some(shadow),
                ..
            }) => Some(shadow),
            _ => None,
        }
    }

    /// cl_khr_dx9_media_sharing：拷贝式对象的 D3D9 一侧。零拷贝与不是 D3D9 的对象返回
    /// None，acquire 与 release 据此决定要不要拷
    #[cfg(windows)]
    pub fn d3d9_shadow(&self) -> Option<&Arc<D3D9Shadow>> {
        match &self.d3d {
            Some(D3DShare::D3D9 {
                shadow: Some(shadow),
                ..
            }) => Some(shadow),
            _ => None,
        }
    }
}

/// C 侧判定的返回值换成原因文字：空指针表示通过
pub fn reason_text(reason: *const c_char) -> Option<&'static str> {
    if reason.is_null() {
        return None;
    }

    // SAFETY: C 侧回的都是静态的英文串，以 0 结尾
    unsafe { Some(CStr::from_ptr(reason).to_str().unwrap_or("unknown")) }
}

/// 判定没过时写一行原因再回调用方给的错误码。原因里带对象名、字段名与取值，同一个原因只写
/// 第一次（计数与外部内存、信号量共用）
pub fn check(
    object: &str,
    field: &str,
    value: i64,
    reason: *const c_char,
    err: cl_int,
) -> CLResult<()> {
    match reason_text(reason) {
        None => Ok(()),
        Some(reason) => {
            ext_mem_reject(object, field, value, reason);
            Err(err)
        }
    }
}

/// 内核命令入队时用：D3D 的资源在 acquire 之前不能交给内核，acquire 与 release 之间才归 CL。
/// 没带 D3D 信息的对象通过；未取得时写一行原因，回本 API 的错误码。
/// 设参数（clSetKernelArg）只把对象绑到内核上，不判取得状态：应用可以先设参数后 acquire。
///
/// 取得状态的判定用与 API 无关的纯函数 rusticl_d3d11_check_use，它只看"是不是 D3D 对象"与
/// "是否已取得"两个布尔，三种 API 共用同一句原因
#[cfg(windows)]
pub fn check_use(object_name: &str, mem: &MemBase) -> CLResult<()> {
    let Some(api) = mem.d3d_share().map(|share| share.api()) else {
        return Ok(());
    };

    // SAFETY: C 侧只看两个布尔
    let reason = unsafe { rusticl_d3d11_check_use(true, mem.is_acquired()) };

    check(
        object_name,
        "memory object",
        mem as *const MemBase as usize as i64,
        reason,
        api.not_acquired_error(),
    )
}
