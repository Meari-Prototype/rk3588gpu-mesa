// Copyright 2022 Red Hat.
// SPDX-License-Identifier: MIT

use crate::pipe::{context::PipeContext, screen::*};

// Windows 上没有 POSIX fd 可关：栅栏以 HANDLE 传递，本流程也不导出 fd。
#[cfg(not(windows))]
use libc_rust_gen::close;
use mesa_rust_gen::*;
use mesa_rust_util::ptr::ThreadSafeCPtr;

use std::ffi::c_int;
#[cfg(windows)]
use std::ffi::c_void;

pub struct FenceFd {
    pub fd: i32,
}

impl Drop for FenceFd {
    fn drop(&mut self) {
        #[cfg(not(windows))]
        unsafe {
            close(self.fd);
        }
    }
}

pub struct PipeFence {
    fence: ThreadSafeCPtr<pipe_fence_handle>,
    screen: PipeScreenOwned,
}

unsafe impl Send for PipeFence {}

impl PipeFence {
    pub fn new(fence: *mut pipe_fence_handle, screen: &PipeScreen) -> Option<Self> {
        Some(Self {
            fence: unsafe { ThreadSafeCPtr::new(fence)? },
            screen: screen.to_owned(),
        })
    }

    pub fn export_fd(&self) -> c_int {
        self.screen.fence_get_fd(self.fence.as_ptr())
    }

    /// 导出 NT 句柄。句柄归调用方，用完 CloseHandle。
    #[cfg(windows)]
    pub fn export_win32_handle(&self) -> Option<*mut c_void> {
        self.screen.fence_get_win32_handle(self.fence.as_ptr())
    }

    pub fn gpu_signal(&self, ctx: &PipeContext) {
        debug_assert!(ctx.has_fence_server());
        unsafe {
            ctx.pipe().as_ref().fence_server_signal.unwrap()(
                ctx.pipe().as_ptr(),
                self.fence.as_ptr(),
                0,
            );
        }
    }

    pub fn gpu_wait(&self, ctx: &PipeContext) {
        debug_assert!(ctx.has_fence_server());
        unsafe {
            ctx.pipe().as_ref().fence_server_sync.unwrap()(
                ctx.pipe().as_ptr(),
                self.fence.as_ptr(),
                0,
            );
        }
    }

    /// 在调用方给的时间线点上等。D3D11 一类外部栅栏的等待点由调用方算好（导入时栅栏可能
    /// 已被推过点，靠驱动自己的计数对不上），所以这里显式给点。value 为 0 时驱动改用自己
    /// 的计数（panfrost 的 fence_server_sync 把 0 当作"没有给值"），调用方要排等待就必须
    /// 给非 0 的点。
    pub fn gpu_wait_point(&self, ctx: &PipeContext, value: u64) {
        debug_assert!(ctx.has_fence_server());
        unsafe {
            ctx.pipe().as_ref().fence_server_sync.unwrap()(
                ctx.pipe().as_ptr(),
                self.fence.as_ptr(),
                value,
            );
        }
    }

    /// 同上，把栅栏推到调用方给的点。value 为 0 时驱动改用自己取的点，与等待一侧相同
    pub fn gpu_signal_point(&self, ctx: &PipeContext, value: u64) {
        debug_assert!(ctx.has_fence_server());
        unsafe {
            ctx.pipe().as_ref().fence_server_signal.unwrap()(
                ctx.pipe().as_ptr(),
                self.fence.as_ptr(),
                value,
            );
        }
    }

    /// Returns false on errors.
    ///
    /// TODO: should be a Result.
    pub fn wait(&self) -> bool {
        self.screen.fence_finish(self.fence.as_ptr())
    }
}

impl Drop for PipeFence {
    fn drop(&mut self) {
        self.screen.unref_fence(self.fence.as_ptr());
    }
}
