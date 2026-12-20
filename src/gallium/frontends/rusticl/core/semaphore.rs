// Copyright 2025 Red Hat.
// SPDX-License-Identifier: MIT

use {
    crate::{
        api::icd::{CLObjectBase, CLResult, RusticlTypes},
        core::{
            context::Context,
            device::{Device, HelperContextWrapper},
            event::EventSig,
            queue::Queue,
        },
        impl_cl_type_trait,
    },
    mesa_rust::pipe::{
        context::PipeContext,
        fence::{FenceFd, PipeFence},
    },
    mesa_rust_gen::pipe_fd_type,
    mesa_rust_util::properties::MultiValProperties,
    rusticl_opencl_gen::*,
    std::{
        ffi::{c_int, c_void, CStr},
        sync::{Arc, Condvar, Mutex, MutexGuard, Weak},
    },
};

// Windows 上信号量句柄类型的判定在 C 侧
#[cfg(windows)]
use mesa_rust_gen::{
    rusticl_ext_mem_win32_check_semaphore_handle_type,
    rusticl_ext_mem_win32_semaphore_payload_required, RUSTICL_EXT_MEM_WIN32_OK,
};
// 判定头在每套平台上都编进绑定，常量与平台无关：非 Windows 上只有 sync fd，但句柄大小
// 的判定仍读这个值
use mesa_rust_gen::{
    rusticl_ext_mem_win32_semaphore_payload_is_point,
    rusticl_ext_mem_win32_semaphore_payload_list_missing,
    rusticl_ext_mem_win32_semaphore_payload_missing_reason,
    rusticl_ext_mem_win32_semaphore_payload_schedules,
    RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_D3D12_FENCE,
    RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32,
    RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32_KMT,
    RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32_NAME,
};

pub enum SemaphoreHandle {
    SyncFD(c_int),
    /// NT 句柄：D3D11 或 D3D12 的共享栅栏，交给本进程当信号量用
    #[cfg(windows)]
    Win32(usize),
}

/// NT 句柄这一种。cl_ext.h 把它的定义放在 CL_ENABLE_BETA_EXTENSIONS 之下，rusticl 的
/// 绑定里没有 CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR，所以取自判定头的同名常量（0x2059）。
/// D3D11 与 D3D12 的栅栏都按这一种导入与导出
/// [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
pub const SEMA_HANDLE_D3D12_FENCE: cl_external_semaphore_handle_type_khr =
    RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_D3D12_FENCE;

/// 本平台导入与导出外部信号量用的句柄类型。设备与平台的四张句柄类型表、属性表与导出
/// 入口都读它，因此表里报的与真正收的永远是同一种。
pub const fn external_handle_type() -> cl_external_semaphore_handle_type_khr {
    #[cfg(windows)]
    {
        SEMA_HANDLE_D3D12_FENCE
    }
    #[cfg(not(windows))]
    {
        CL_SEMAPHORE_HANDLE_SYNC_FD_KHR
    }
}

/// 四张句柄类型表的内容：本平台只有一种
pub const EXTERNAL_HANDLE_TYPES: &[cl_external_semaphore_handle_type_khr] = &[external_handle_type()];

/// 某种句柄类型的信号量在等待与信号时要不要由应用给 payload：D3D12 栅栏要（取值经
/// PipeFence::gpu_wait_point / gpu_signal_point 传给驱动），其余不要、照规范忽略取值
/// [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]。
/// 判定写在 rusticl_ext_mem_win32.h 的纯函数里，主机单测（rusticl_ext_mem_win32_test.c）覆盖
#[cfg(windows)]
pub fn sema_handle_type_needs_payload(handle_type: cl_external_semaphore_handle_type_khr) -> bool {
    unsafe { rusticl_ext_mem_win32_semaphore_payload_required(handle_type as u64) != 0 }
}

/// 非 Windows 上只有 sync fd 一种，它的 payload 由实现自己记
#[cfg(not(windows))]
pub fn sema_handle_type_needs_payload(_handle_type: cl_external_semaphore_handle_type_khr) -> bool {
    false
}

// 拒绝时写一行原因。写法与计数与外部内存共用（对象名不同，互不影响）
pub(crate) fn sema_reject(object: &str, field: &str, value: i64, reason: &str) {
    crate::core::memory::ext_mem_reject(object, field, value, reason);
}

/// 要取值的项而 sema_payload_list 为 NULL：判定写在判定头的纯函数里，主机单测
/// （rusticl_ext_mem_win32_test.c）覆盖
/// [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
pub fn sema_payload_list_missing(required: bool, payload_list_null: bool) -> bool {
    unsafe {
        rusticl_ext_mem_win32_semaphore_payload_list_missing(
            u32::from(required),
            i32::from(payload_list_null),
        ) != 0
    }
}

/// 取值表为空而拒绝时写的原因文字，取自判定头（单测核对它写出字段名与句柄类型）
pub fn sema_payload_missing_reason() -> &'static str {
    unsafe {
        CStr::from_ptr(rusticl_ext_mem_win32_semaphore_payload_missing_reason())
            .to_str()
            .unwrap_or("sema_payload_list is NULL while a payload is required")
    }
}

/// 取值为 0 时这一项不排 GPU 等待或信号：规范没有写（无参考），推断与判定头的说明相同
pub fn sema_payload_schedules(payload: cl_semaphore_payload_khr) -> bool {
    unsafe { rusticl_ext_mem_win32_semaphore_payload_schedules(payload) != 0 }
}

/// 这一项等待与信号的点用不用 sema_payload_list 里的取值：栅栏由两侧驱动的（按 D3D12 栅栏
/// 导入的、建来导出的）用，只有本进程驱动栅栏的不用。判定写在判定头的纯函数里，主机单测
/// （rusticl_ext_mem_win32_test.c）覆盖
/// [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
pub fn sema_payload_is_point(
    payload_required: u32,
    driven_outside: u32,
    payload_list_null: i32,
) -> bool {
    unsafe {
        rusticl_ext_mem_win32_semaphore_payload_is_point(
            payload_required,
            driven_outside,
            payload_list_null,
        ) != 0
    }
}

/// 句柄类型要是本平台导出的那一种：不是时回一条原因文字，是时返回 None。
/// Windows 上的判定写在 rusticl_ext_mem_win32.h 的纯函数里，cl_ext.h 的每一种取值都有
/// 主机单测（rusticl_ext_mem_win32_test.c）。
#[cfg(windows)]
pub fn sema_handle_type_reject_reason(
    handle_type: cl_external_semaphore_handle_type_khr,
) -> Option<&'static str> {
    let status = unsafe { rusticl_ext_mem_win32_check_semaphore_handle_type(handle_type as u64) };

    if status == RUSTICL_EXT_MEM_WIN32_OK {
        None
    } else {
        Some(crate::core::memory::ext_mem_status_name(status))
    }
}

#[cfg(not(windows))]
pub fn sema_handle_type_reject_reason(
    handle_type: cl_external_semaphore_handle_type_khr,
) -> Option<&'static str> {
    if handle_type == CL_SEMAPHORE_HANDLE_SYNC_FD_KHR {
        None
    } else {
        Some("handle type is not CL_SEMAPHORE_HANDLE_SYNC_FD_KHR")
    }
}

/// 句柄类型的名字：拒绝时写进字段，日志里能直接看出应用用了哪一种。cl_ext.h 把 0x2056、
/// 0x2057、0x2068 放在 CL_ENABLE_BETA_EXTENSIONS 之下，绑定里没有，取值与判定头的常量
/// 一一对应（主机单测核对那几个常量与 cl_ext.h 相同）
pub fn sema_handle_type_name(handle_type: cl_external_semaphore_handle_type_khr) -> &'static str {
    match handle_type {
        SEMA_HANDLE_D3D12_FENCE => "CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR",
        CL_SEMAPHORE_HANDLE_OPAQUE_FD_KHR => "CL_SEMAPHORE_HANDLE_OPAQUE_FD_KHR",
        CL_SEMAPHORE_HANDLE_SYNC_FD_KHR => "CL_SEMAPHORE_HANDLE_SYNC_FD_KHR",
        RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32 => {
            "CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR"
        }
        RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32_KMT => {
            "CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KMT_KHR"
        }
        RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32_NAME => {
            "CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_NAME_KHR"
        }
        _ => "unknown handle type",
    }
}

struct RealFence {
    fence: PipeFence,
    is_signalled: bool,
}

enum Fence {
    AlwaysSignalled,
    Fence(RealFence),
}

impl Fence {
    fn from_fence(fence: PipeFence) -> Self {
        Self::Fence(RealFence {
            fence: fence,
            is_signalled: false,
        })
    }
}

struct SemaphoreState {
    fence: Fence,
    last_queue: Option<Weak<Queue>>,
}

/// 这一项等待或信号要排进 GPU 的点
#[derive(Clone, Copy)]
pub enum SemaphorePoint {
    /// 应用在 sema_payload_list 里给的栅栏点：栅栏由两侧驱动的信号量，见 driven_outside
    At(cl_semaphore_payload_khr),
    /// 点由驱动按自己的计数取：只有本进程驱动栅栏的信号量，或应用没有给取值表
    DriverPicks,
    /// 不排 GPU 等待或信号：应用给的取值为 0（规范没有写，无参考）
    Skip,
}

enum SemaphoreWaitAction {
    Signal,
    /// 栅栏由两侧驱动的信号量的信号：等待它的一方在本进程之外（D3D11、D3D12 或另一个
    /// 进程），那边的等待不会把本进程记的状态复位，所以不按本进程的状态排队
    /// [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
    SignalPeer,
    Wait,
    /// 同上，等待一侧：对方的信号不经过本进程，按本进程记的"已发信号"状态排队会一直等下去
    WaitPeer,
}

impl SemaphoreState {
    fn gpu_signal(&mut self, ctx: &PipeContext, point: SemaphorePoint) {
        match &mut self.fence {
            Fence::AlwaysSignalled => {}
            Fence::Fence(fence) => {
                match point {
                    // 应用给的栅栏点
                    SemaphorePoint::At(point) => fence.fence.gpu_signal_point(ctx, point),
                    // 本进程建的信号量：点由驱动按自己的计数取
                    SemaphorePoint::DriverPicks => fence.fence.gpu_signal(ctx),
                    // 取值为 0：不排 GPU 信号
                    SemaphorePoint::Skip => {}
                }
                fence.is_signalled = true;
            }
        }
    }

    fn gpu_wait(&mut self, ctx: &PipeContext, point: SemaphorePoint) {
        match &mut self.fence {
            Fence::AlwaysSignalled => {}
            Fence::Fence(fence) => {
                match point {
                    // 应用给的栅栏点
                    SemaphorePoint::At(point) => fence.fence.gpu_wait_point(ctx, point),
                    // 本进程建的信号量：点由驱动按自己的计数取
                    SemaphorePoint::DriverPicks => fence.fence.gpu_wait(ctx),
                    // 取值为 0：不排 GPU 等待
                    SemaphorePoint::Skip => {}
                }
                fence.is_signalled = false
            }
        }
    }

    fn is_signalled(&self) -> bool {
        match &self.fence {
            Fence::AlwaysSignalled => true,
            Fence::Fence(fence) => fence.is_signalled,
        }
    }

    fn do_action(
        mut this: MutexGuard<Self>,
        cv: &Condvar,
        action: SemaphoreWaitAction,
        ctx: &PipeContext,
        point: SemaphorePoint,
    ) -> CLResult<()> {
        // If we are always signalled we can just skip this call.
        if matches!(this.fence, Fence::AlwaysSignalled) {
            return Ok(());
        }

        // On imported waits we ignore the state of this fence as it might have been waited on
        // somewhere else and this is out of our control.
        // 栅栏由两侧驱动的信号量（driven_outside）同理：本侧发信号、对方等待、本侧再发信号是正常的
        // 互操作序列，对方的等待与信号都不经过这里，按本进程记的状态等会让队列线程一直等下去。
        // 等待一侧更是只能落到栅栏上：对方（D3D12 在 CPU 上或队列上）推了栅栏值，本进程的状态
        // 不会因此改变，照本进程的状态等就等不到。
        if !matches!(
            action,
            SemaphoreWaitAction::WaitPeer | SemaphoreWaitAction::SignalPeer
        ) {
            // We need to wait until is_signalled gets set to the proper state.
            let is_signalled_expected = !matches!(action, SemaphoreWaitAction::Signal);
            this = cv
                .wait_while(this, |state| state.is_signalled() != is_signalled_expected)
                .or(Err(CL_OUT_OF_HOST_MEMORY))?;
        }

        match action {
            // If this semaphore was already signalled, we need to wait until something
            // successfully waited on it before we can re-signal.
            SemaphoreWaitAction::Signal | SemaphoreWaitAction::SignalPeer => {
                this.gpu_signal(ctx, point)
            }

            // We need to wait until something signals this semaphore before we can wait on it.
            SemaphoreWaitAction::Wait | SemaphoreWaitAction::WaitPeer => {
                this.gpu_wait(ctx, point)
            }
        }

        drop(this);
        cv.notify_all();
        Ok(())
    }
}

/// Object representing a GPU semaphore that can be signalled and waited on. A semaphore is either
/// in a signalled or reset state and can only be waited on by a single consumer after which it
/// needs to be reset by a new call to gpu_signal.
pub struct Semaphore {
    pub base: CLObjectBase<CL_INVALID_SEMAPHORE_KHR>,
    pub ctx: Arc<Context>,
    pub props: MultiValProperties<cl_semaphore_properties_khr>,
    pub dev: &'static Device,
    pub handle_type: Option<cl_external_semaphore_handle_type_khr>,
    pub imported: bool,
    /// 导入时用的句柄类型：本进程建的为 None。导出用的类型在 handle_type 里
    pub imported_handle_type: Option<cl_external_semaphore_handle_type_khr>,
    state: Mutex<SemaphoreState>,
    /// Condition Variable used for waiting on a gpu_signal or gpu_wait operation to executed on the
    /// queue thread.
    signal_cv: Condvar,
}

impl_cl_type_trait!(cl_semaphore_khr, Semaphore, CL_INVALID_SEMAPHORE_KHR);

impl Semaphore {
    fn create_semaphore(dev: &Device, handle: Option<SemaphoreHandle>) -> CLResult<Fence> {
        Ok(match handle {
            None => Fence::from_fence(
                dev.screen()
                    .create_semaphore()
                    .ok_or(CL_OUT_OF_HOST_MEMORY)?,
            ),
            Some(SemaphoreHandle::SyncFD(fd)) => {
                // The special value -1 for fd is treated like a valid sync file descriptor
                // referring to an object that has already signaled. The import operation will
                // succeed and the semaphore will have a temporarily imported payload as if a valid
                // file descriptor had been provided.
                if fd == -1 {
                    Fence::AlwaysSignalled
                } else {
                    // Importing a semaphore payload from a file descriptor transfers ownership of
                    // the file descriptor from the application to the OpenCL implementation. The
                    // application must not perform any operations on the file descriptor after a
                    // successful import.
                    let fence_fd = FenceFd { fd: fd };
                    let fence = dev
                        .helper_ctx()
                        .import_fence(&fence_fd, pipe_fd_type::PIPE_FD_TYPE_NATIVE_SYNC)?;
                    Fence::from_fence(fence)
                }
            }
            #[cfg(windows)]
            Some(SemaphoreHandle::Win32(handle)) => {
                // 句柄打不开时驱动已写是哪一次调用、哪个句柄、返回值；这里补 CL 侧的
                // 对象名与取值，同一原因只写第一次
                let Some(fence) = dev.screen().create_fence_win32(handle) else {
                    sema_reject(
                        "clCreateSemaphoreWithPropertiesKHR",
                        "CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR",
                        handle as i64,
                        "the shared fence could not be opened from the handle",
                    );
                    return Err(CL_INVALID_VALUE);
                };

                // 按 NT 句柄导入不转移句柄的所有权，与外部内存的导入相同：句柄仍归应用，
                // 用完由应用 CloseHandle。驱动在调用期间按句柄打开一份本进程的同步对象，
                // 那份本地句柄归返回的栅栏，栅栏放掉最后一个引用时由驱动关掉；调用返回后
                // 实现不再用应用的句柄。
                Fence::from_fence(fence)
            }
        })
    }

    pub fn new(
        ctx: Arc<Context>,
        props: MultiValProperties<cl_semaphore_properties_khr>,
        dev: &'static Device,
        export_handle_type: Option<cl_external_semaphore_handle_type_khr>,
        handle: Option<SemaphoreHandle>,
    ) -> CLResult<Arc<Self>> {
        let imported_handle_type = handle.as_ref().map(|handle| match handle {
            SemaphoreHandle::SyncFD(_) => CL_SEMAPHORE_HANDLE_SYNC_FD_KHR,
            #[cfg(windows)]
            SemaphoreHandle::Win32(_) => SEMA_HANDLE_D3D12_FENCE,
        });

        Ok(Arc::new(Self {
            base: CLObjectBase::new(RusticlTypes::Semaphore),
            ctx: ctx,
            props: props,
            dev: dev,
            handle_type: export_handle_type,
            imported: handle.is_some(),
            imported_handle_type: imported_handle_type,
            state: Mutex::new(SemaphoreState {
                fence: Self::create_semaphore(dev, handle)?,
                last_queue: None,
            }),
            signal_cv: Condvar::new(),
        }))
    }

    /// 按 D3D12 栅栏句柄导入的信号量。等待与信号的点由应用给，对方（D3D11、D3D12 或另一
    /// 个进程）的等待与信号不经过本进程
    /// [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
    pub fn imported_d3d12_fence(&self) -> bool {
        self.imported_handle_type == Some(SEMA_HANDLE_D3D12_FENCE)
    }

    /// 建来导出的信号量：创建时声明了导出句柄类型，句柄由
    /// `clGetSemaphoreHandleForTypeKHR` 交给对方（D3D11、D3D12 或另一个进程）。对方的等待与
    /// 信号不经过本进程，D3D12 一侧还会在 CPU 上直接推栅栏值。
    pub fn exported(&self) -> bool {
        self.handle_type.is_some()
    }

    /// 栅栏由两侧驱动：按 D3D12 栅栏导入的，或建来导出的。这种信号量的"已发信号"状态只有
    /// 本进程排的那几次信号会改，对方推的栅栏值不经过这里，因此等待与信号都不能按本进程记的
    /// 状态排队，点也不能由驱动自己取（对方按应用给的取值等与发）。
    pub fn driven_outside(&self) -> bool {
        self.imported_d3d12_fence() || self.exported()
    }

    /// 等待与信号要不要由应用给取值：只有按 D3D12 栅栏导入的要
    /// [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]。
    /// 本进程建的与导出的都不要：取值表为 NULL 不拒绝。导出的一侧对方按应用给的值等与发，
    /// 应用给了取值表时用表里的取值当点，见 driven_outside
    pub fn needs_payload(&self) -> bool {
        match self.imported_handle_type {
            Some(handle_type) => sema_handle_type_needs_payload(handle_type),
            None => false,
        }
    }

    pub fn fd(&self) -> CLResult<c_int> {
        let mut state = self.state();
        if !state.is_signalled() {
            // Some drivers might block until the semaphore was signalled, so we need to flush
            // the last queue the semaphore was used on.
            if let Some(queue) = state.last_queue.take() {
                if let Some(queue) = queue.upgrade() {
                    queue.flush(false).ok().ok_or(CL_OUT_OF_RESOURCES)?;
                }
            }

            // Now we need to wait until the semaphore gets signalled.
            state = self
                .signal_cv
                .wait_while(state, |state| !state.is_signalled())
                .or(Err(CL_OUT_OF_HOST_MEMORY))?;
        }

        Ok(match &mut state.fence {
            Fence::Fence(fence) => {
                // Do the spinny
                loop {
                    let fd = fence.fence.export_fd();
                    if fd != -1 {
                        // After exporting a semaphore it's safe to re-signal it.
                        fence.is_signalled = false;
                        break fd;
                    }
                }
            }
            Fence::AlwaysSignalled => -1,
        })
    }

    /// 导出一个 NT 句柄，句柄归调用方，用完 CloseHandle。导出不改信号量的状态：NT 句柄
    /// 指的是栅栏对象本身，不是一次性的负载。
    #[cfg(windows)]
    pub fn win32_handle(&self) -> CLResult<*mut c_void> {
        let state = self.state();
        let Fence::Fence(fence) = &state.fence else {
            return Err(CL_INVALID_OPERATION);
        };

        fence.fence.export_win32_handle().ok_or(CL_INVALID_OPERATION)
    }

    /// 非 Windows 上没有 NT 句柄这种句柄，句柄类型表里也没有这一项
    #[cfg(not(windows))]
    pub fn win32_handle(&self) -> CLResult<*mut c_void> {
        Err(CL_INVALID_VALUE)
    }

    /// Makes the GPU signal the semaphore. points 与 semas 一一对应：At 是应用给的栅栏点，
    /// DriverPicks 表示点由驱动按自己的计数取，Skip 表示这一项不排 GPU 信号
    pub fn gpu_signal(
        semas: Vec<Arc<Self>>,
        q: &Arc<Queue>,
        points: Vec<SemaphorePoint>,
    ) -> EventSig {
        debug_assert_eq!(semas.len(), points.len());

        for sema in &semas {
            let mut state = sema.state();
            if !matches!(state.fence, Fence::AlwaysSignalled) {
                state.last_queue = Some(Arc::downgrade(q));
            }
        }

        Box::new(move |_, ctx| {
            for (sema, point) in semas.into_iter().zip(points) {
                SemaphoreState::do_action(
                    sema.state(),
                    &sema.signal_cv,
                    // 栅栏由两侧驱动的：对方的等待与信号不经过本进程，本进程记的"已发信号"
                    // 状态与栅栏的值对不上，不按它排队。sync fd 导入的照上游按本进程的状态排队：
                    // 重新导入 fd 会换掉负载
                    if sema.driven_outside() {
                        SemaphoreWaitAction::SignalPeer
                    } else {
                        SemaphoreWaitAction::Signal
                    },
                    ctx,
                    point,
                )?;
            }
            Ok(())
        })
    }

    /// Makes the GPU wait on the semaphore to be signalled. point 是这一项要排进 GPU 的点，
    /// Skip 表示这一项不排 GPU 等待
    pub fn gpu_wait(&self, ctx: &PipeContext, point: SemaphorePoint) -> CLResult<()> {
        SemaphoreState::do_action(
            self.state(),
            &self.signal_cv,
            // 导入的与建来导出的：对方的信号可能已经推了栅栏值，本进程记的"已发信号"状态却仍是
            // 未发信号，按它等会一直等下去。其余（本进程建的）照上游按本进程的状态等：它们的
            // 信号只由本进程排
            if self.imported || self.exported() {
                SemaphoreWaitAction::WaitPeer
            } else {
                SemaphoreWaitAction::Wait
            },
            ctx,
            point,
        )
    }

    pub fn is_signalled(&self) -> bool {
        self.state().is_signalled()
    }

    pub fn reimport(&self, fd: c_int) -> CLResult<()> {
        let new_fence = Self::create_semaphore(self.dev, Some(SemaphoreHandle::SyncFD(fd)))?;
        self.state().fence = new_fence;
        Ok(())
    }

    fn state(&self) -> MutexGuard<'_, SemaphoreState> {
        self.state.lock().unwrap()
    }
}
