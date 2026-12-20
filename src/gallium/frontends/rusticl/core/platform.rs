// Copyright 2020 Red Hat.
// SPDX-License-Identifier: MIT

use crate::api::icd::CLResult;
use crate::api::icd::DISPATCH;
use crate::core::device::*;
use crate::core::version::*;

use mesa_rust::pipe::screen::ScreenVMAllocation;
use mesa_rust::util;
use mesa_rust::util::vm::VM;
use mesa_rust_gen::*;
use mesa_rust_util::string::char_arr_to_cstr;
use rusticl_opencl_gen::*;

use std::cmp;
use std::env;
use std::ffi::c_void;
use std::num::NonZeroU64;
use std::ops::Deref;
use std::ptr;
use std::ptr::addr_of;
use std::ptr::addr_of_mut;
use std::sync::LazyLock;
use std::sync::Mutex;
use std::sync::Once;

/// Maximum size a pixel can be across all supported image formats.
pub const MAX_PIXEL_SIZE_BYTES: u64 = 4 * 4;

pub struct PlatformVM<'a> {
    vm: Mutex<VM>,
    // we make use of the drop to automatically free the reserved VM
    _dev_allocs: Vec<ScreenVMAllocation<'a>>,
}

impl Deref for PlatformVM<'_> {
    type Target = Mutex<VM>;

    fn deref(&self) -> &Self::Target {
        &self.vm
    }
}

#[repr(C)]
pub struct Platform {
    dispatch: &'static cl_icd_dispatch,
    pub dispatch_data: usize,
    pub devs: Vec<Device>,
    pub extension_string: String,
    pub extensions: Vec<cl_name_version>,
    // lifetime has to match the one of devs
    pub vm: Option<PlatformVM<'static>>,
    pub worker_queue: LazyLock<util::queue::Queue>,
}

pub enum PerfDebugLevel {
    None,
    Once,
    Spam,
}

pub struct PlatformDebug {
    pub allow_invalid_spirv: bool,
    pub clc: bool,
    pub max_grid_size: u32,
    // 一个提交的线程数上限，超过的派发切成多个提交；0 = 不限
    pub max_launch_threads: usize,
    pub memory: bool,
    pub nir: bool,
    pub no_variants: bool,
    pub perf: PerfDebugLevel,
    pub program: bool,
    pub reuse_context: bool,
    pub sync_every_event: bool,
    pub validate_spirv: bool,
}

pub struct PlatformFeatures {
    /// `cl_khr_dx9_media_sharing` 的开关。Windows 上缺省为真，`RUSTICL_FEATURES=d3d9=0`
    /// 关掉（项名沿用 dx9）
    pub d3d9: bool,
    /// `cl_khr_d3d10_sharing` 的开关。Windows 上缺省为真，`RUSTICL_FEATURES=d3d10=0`
    /// 关掉
    pub d3d10: bool,
    /// `cl_khr_d3d11_sharing` 的开关。Windows 上缺省为真，`RUSTICL_FEATURES=d3d11=0`
    /// 关掉
    pub d3d11: bool,
    /// `cl_khr_gl_sharing` 的开关，上下文经 WGL 的互操作入口。Windows 上缺省为真，
    /// `RUSTICL_FEATURES=gl=0` 关掉；缺省报出时仍要设备有 UUID、屏能按句柄导入、进程里有
    /// opengl32.dll 的 WGL 入口（见 core/device.rs 的 is_gl_sharing_supported）
    pub gl: bool,
    pub fp64: bool,
    pub intel: bool,
}

static PLATFORM_ENV_ONCE: Once = Once::new();
static PLATFORM_ONCE: Once = Once::new();

static mut PLATFORM: Platform = Platform {
    dispatch: &DISPATCH,
    dispatch_data: 0,
    devs: Vec::new(),
    extension_string: String::new(),
    extensions: Vec::new(),
    vm: None,
    // 工作队列随平台存活到进程结束。放在上下文里时，编译作业的闭包在 worker 线程上释放，
    // 可能连带释放最后一个上下文引用，于是队列在自己的 worker 线程上被销毁。
    worker_queue: LazyLock::new(|| {
        let worker_count = u32::max(util::cpu_count() / 2, 1);
        let max_job_count = worker_count * 8;
        util::queue::Queue::new(c"clctxworker", max_job_count, worker_count)
    }),
};
static mut PLATFORM_DBG: PlatformDebug = PlatformDebug {
    allow_invalid_spirv: false,
    clc: false,
    max_grid_size: 0,
    max_launch_threads: 0,
    memory: false,
    nir: false,
    no_variants: false,
    perf: PerfDebugLevel::None,
    program: false,
    reuse_context: true,
    sync_every_event: false,
    validate_spirv: false,
};
static mut PLATFORM_FEATURES: PlatformFeatures = PlatformFeatures {
    // 缺省值在 load_env 里按 rusticl_sharing_flags_default 设：Windows 上三项 D3D 共享扩展
    // 都报，gl 也缺省报出。这里的初值只在 load_env 之前的不完整状态下可见。
    d3d9: false,
    d3d10: false,
    d3d11: false,
    gl: false,
    fp64: false,
    intel: false,
};

fn load_env() {
    // SAFETY: no other references exist at this point
    let debug = unsafe { &mut *addr_of_mut!(PLATFORM_DBG) };
    if let Ok(debug_flags) = env::var("RUSTICL_DEBUG") {
        for flag in debug_flags.split(',') {
            match flag {
                "allow_invalid_spirv" => debug.allow_invalid_spirv = true,
                "clc" => debug.clc = true,
                "memory" => debug.memory = true,
                "nir" => debug.nir = true,
                "no_reuse_context" => debug.reuse_context = false,
                "no_variants" => debug.no_variants = true,
                "perf" => debug.perf = PerfDebugLevel::Once,
                "perfspam" => debug.perf = PerfDebugLevel::Spam,
                "program" => debug.program = true,
                "sync" => debug.sync_every_event = true,
                "validate" => debug.validate_spirv = true,
                "" => (),
                _ => eprintln!("Unknown RUSTICL_DEBUG flag found: {}", flag),
            }
        }
    }

    debug.max_grid_size = env::var("RUSTICL_MAX_WORK_GROUPS")
        .ok()
        .and_then(|s| s.parse().ok())
        .unwrap_or(u32::MAX);

    // 缺省 2^24：开发板实测 268,419,072 个线程的图像拷贝内核一次提交超过 2 s；
    // 16,777,216 个线程的一段按实测最慢的工作组形状估算约 0.4 s
    debug.max_launch_threads = env::var("RUSTICL_MAX_LAUNCH_THREADS")
        .ok()
        .and_then(|s| s.parse().ok())
        .unwrap_or(1 << 24);

    // SAFETY: no other references exist at this point
    let features = unsafe { &mut *addr_of_mut!(PLATFORM_FEATURES) };
    // 三项 D3D 共享扩展的缺省值：Windows 上三项都报（dx9、d3d10、d3d11）。三项在开发板上
    // 都有结论，零拷贝打不开的资源由各自的拷贝式路径接住，缺省报出来不会再出现"报出来但
    // 建对象全失败"的扩展；环境变量作恢复手段，写 =0 关掉。
    let windows = cfg!(windows);
    // SAFETY: 纯函数，只读 windows 并返回一个三布尔的结构体
    let defaults = unsafe { rusticl_sharing_flags_default(windows) };
    features.d3d9 = defaults.d3d9;
    features.d3d10 = defaults.d3d10;
    features.d3d11 = defaults.d3d11;
    // cl_khr_gl_sharing 同样缺省报出，只在 Windows 上认。报出仍要满足设备侧的条件：设备有
    // UUID、屏能按句柄导入、进程里有 opengl32.dll 的 WGL 入口，见 core/device.rs 的
    // is_gl_sharing_supported
    features.gl = windows;
    if let Ok(feature_flags) = env::var("RUSTICL_FEATURES") {
        for flag in feature_flags.split(',') {
            // 三项共享扩展的判定在 rusticl_sharing_defaults.h（纯函数，有主机单测）。
            // 项名后可写 =0 关掉这一项，用作恢复手段；写成别的与不写相同。
            let mut sharing = rusticl_sharing_flags {
                d3d9: features.d3d9,
                d3d10: features.d3d10,
                d3d11: features.d3d11,
            };
            // SAFETY: 纯函数；flag 的指针与长度来自同一个 &str，sharing 是本地可变结构体
            if unsafe {
                rusticl_sharing_flags_apply(
                    flag.as_ptr() as *const std::ffi::c_char,
                    flag.len(),
                    windows,
                    &mut sharing,
                )
            } {
                features.d3d9 = sharing.d3d9;
                features.d3d10 = sharing.d3d10;
                features.d3d11 = sharing.d3d11;
                if !windows {
                    eprintln!(
                        "rusticl: RUSTICL_FEATURES={} ignored: D3D sharing needs COM and is only available on Windows",
                        flag
                    );
                } else if flag.ends_with("=0") {
                    eprintln!("rusticl: RUSTICL_FEATURES={}: the sharing extension is turned off", flag);
                } else if flag.starts_with("d3d11") {
                    // D3D11 收不带共享标志的资源：零拷贝之外的资源在 acquire 与 release 时拷贝
                    eprintln!(
                        "rusticl: RUSTICL_FEATURES={}: the sharing extension is reported by default, resources other than single subresource 2D textures with D3D11_RESOURCE_MISC_SHARED_NTHANDLE are copied at acquire and release",
                        flag
                    );
                } else {
                    // D3D10 与 D3D9 也收不带共享标志的资源：拷进一份暂存资源（D3D10 是
                    // STAGING 资源，D3D9 是 SYSTEMMEM 表面），acquire 时读进 CL 对象、
                    // release 时写回
                    eprintln!(
                        "rusticl: RUSTICL_FEATURES={}: the sharing extension is reported by default, resources without a shared handle are copied at acquire and release through a staging allocation",
                        flag
                    );
                }
                continue;
            }
            match flag {
                // cl_khr_gl_sharing 的开关：只在 Windows 上认，缺省报出。项名后可写
                // =0 关掉这一项，=1 与不写相同
                "gl" | "gl=0" | "gl=1" => {
                    features.gl = windows && flag != "gl=0";
                    if !windows {
                        eprintln!(
                            "rusticl: RUSTICL_FEATURES={} ignored: WGL GL sharing is only available on Windows",
                            flag
                        );
                    } else if features.gl {
                        eprintln!(
                            "rusticl: RUSTICL_FEATURES={}: cl_khr_gl_sharing is enabled (reported by default on Windows), devices with a UUID report it and create contexts through the WGL interop entries",
                            flag
                        );
                    } else {
                        eprintln!(
                            "rusticl: RUSTICL_FEATURES={}: cl_khr_gl_sharing is turned off",
                            flag
                        );
                    }
                }
                "fp64" => features.fp64 = true,
                "intel" => features.intel = true,
                "" => (),
                _ => eprintln!("Unknown RUSTICL_FEATURES flag found: {}", flag),
            }
        }
    }
}

impl Platform {
    pub fn as_ptr(&self) -> cl_platform_id {
        ptr::from_ref(self) as cl_platform_id
    }

    pub fn get() -> &'static Self {
        debug_assert!(PLATFORM_ONCE.is_completed());
        // SAFETY: no mut references exist at this point
        unsafe { &*addr_of!(PLATFORM) }
    }

    /// # Safety
    ///
    /// The caller needs to guarantee that there is no concurrent access on the platform
    unsafe fn get_mut() -> &'static mut Self {
        debug_assert!(PLATFORM_ONCE.is_completed());
        // SAFETY: the caller has to guarantee it's safe to call
        unsafe { &mut *addr_of_mut!(PLATFORM) }
    }

    pub fn dbg() -> &'static PlatformDebug {
        debug_assert!(PLATFORM_ENV_ONCE.is_completed());
        unsafe { &*addr_of!(PLATFORM_DBG) }
    }

    pub fn features() -> &'static PlatformFeatures {
        debug_assert!(PLATFORM_ENV_ONCE.is_completed());
        unsafe { &*addr_of!(PLATFORM_FEATURES) }
    }

    /// 开关的读取。给不在平台初始化路径上的入口用：clGetExtensionFunctionAddress
    /// 可能在 clGetPlatformIDs 之前被调用，那时 features() 的前置条件还不成立
    pub fn features_once() -> &'static PlatformFeatures {
        PLATFORM_ENV_ONCE.call_once(load_env);
        // SAFETY: 环境变量只读一次，之后不再写
        unsafe { &*addr_of!(PLATFORM_FEATURES) }
    }

    fn alloc_vm(devs: &[Device]) -> Option<PlatformVM<'_>> {
        // We support buffer SVM only on 64 bit platforms
        if cfg!(not(target_pointer_width = "64")) {
            return None;
        }

        // No need to check system SVM devices
        let devs = devs
            .iter()
            .filter(|dev| !dev.system_svm_supported() && dev.svm_supported());

        let (start, end) = devs.clone().filter_map(|dev| dev.vm_alloc_range()).reduce(
            |(min_a, max_a), (min_b, max_b)| (cmp::max(min_a, min_b), cmp::min(max_a, max_b)),
        )?;

        // Allocate 1/8 of the available VM. No specific reason for this limit. Might have to bump
        // this later, but it's probably fine as there is plenty of VM available.
        let size = NonZeroU64::new((end.get() / 8).next_power_of_two())?;
        if start > size {
            return None;
        }

        let mut allocs = Vec::new();
        for dev in devs {
            allocs.push(dev.screen().alloc_vm(size, size)?);
        }

        Some(PlatformVM {
            vm: Mutex::new(VM::new(size, size)),
            _dev_allocs: allocs,
        })
    }

    fn init(&'static mut self) {
        unsafe {
            glsl_type_singleton_init_or_ref();
        }

        self.devs = Device::all();

        self.vm = Self::alloc_vm(&self.devs);

        if self
            .devs
            .iter()
            .any(|dev| !dev.system_svm_supported() && dev.svm_supported())
            && self.vm.is_none()
        {
            // TODO: in theory we should also remove the exposed SVM extension, but...
            eprintln!("rusticl: could not initialize SVM support");
        }

        let mut exts_str: Vec<&str> = Vec::new();
        let mut add_ext = |major, minor, patch, ext: &'static str| {
            self.extensions
                .push(mk_cl_version_ext(major, minor, patch, ext));
            exts_str.push(ext);
        };

        // Add all platform extensions we don't expect devices to advertise.
        add_ext(2, 0, 0, "cl_khr_icd");

        let mut exts;
        if let Some((first, rest)) = self.devs.split_first() {
            exts = first.extensions.clone();

            for dev in rest {
                // This isn't fast, but the lists are small, so it doesn't really matter.
                exts.retain(|ext| dev.extensions.contains(ext));
            }

            // Now that we found all extensions supported by all devices, we push them to the
            // platform.
            for ext in &exts {
                exts_str.push(
                    // SAFETY: ext.name contains a nul terminated string.
                    unsafe { char_arr_to_cstr(&ext.name) }.to_str().unwrap(),
                );
                self.extensions.push(*ext);
            }
        }

        self.extension_string = exts_str.join(" ");
    }

    /// Updates the dispatch_data of the platform and all devices.
    ///
    /// This function is only supposed to be called once, but we don't really care about that.
    pub fn init_icd_dispatch_data(&mut self, dispatch_data: *mut c_void) {
        let dispatch_data = dispatch_data as usize;
        self.dispatch_data = dispatch_data;
        for dev in &mut self.devs {
            dev.base.dispatch_data = dispatch_data;
        }
    }

    pub fn init_once() {
        PLATFORM_ENV_ONCE.call_once(load_env);
        // SAFETY: no concurrent static mut access due to std::Once
        #[allow(static_mut_refs)]
        PLATFORM_ONCE.call_once(|| unsafe { PLATFORM.init() });
    }

    pub fn all_devs_have_semaphores(&self) -> bool {
        self.devs.iter().all(|dev| dev.are_semaphores_supported())
    }

    pub fn all_devs_have_external_semaphores(&self) -> bool {
        self.devs
            .iter()
            .all(|dev| dev.are_external_semaphores_supported())
    }

    // 外部内存的导入：每台设备都要能导入，平台才报句柄类型
    pub fn all_devs_have_external_memories(&self) -> bool {
        self.devs
            .iter()
            .all(|dev| dev.are_external_memories_supported())
    }
}

impl Drop for Platform {
    fn drop(&mut self) {
        unsafe {
            glsl_type_singleton_decref();
        }
    }
}

pub trait GetPlatformRef {
    /// # Safety
    ///
    /// The caller needs to guarantee that there is no concurrent access on the platform
    unsafe fn get_mut(&self) -> CLResult<&'static mut Platform>;
    fn get_ref(&self) -> CLResult<&'static Platform>;
}

impl GetPlatformRef for cl_platform_id {
    unsafe fn get_mut(&self) -> CLResult<&'static mut Platform> {
        if !self.is_null() && *self == Platform::get().as_ptr() {
            // SAFETY: the caller has to guarantee it's safe to call
            Ok(unsafe { Platform::get_mut() })
        } else {
            Err(CL_INVALID_PLATFORM)
        }
    }

    fn get_ref(&self) -> CLResult<&'static Platform> {
        if !self.is_null() && *self == Platform::get().as_ptr() {
            Ok(Platform::get())
        } else {
            Err(CL_INVALID_PLATFORM)
        }
    }
}

#[macro_export]
macro_rules! perf_warning {
    (@PRINT $format:tt, $($arg:tt)*) => {
        eprintln!(std::concat!("=== Rusticl perf warning: ", $format, " ==="), $($arg)*)
    };

    ($format:tt $(, $arg:tt)*) => {
        match $crate::core::platform::Platform::dbg().perf {
            $crate::core::platform::PerfDebugLevel::Once => {
                static PERF_WARN_ONCE: std::sync::Once = std::sync::Once::new();
                PERF_WARN_ONCE.call_once(|| {
                    perf_warning!(@PRINT $format, $($arg)*);
                })
            },
            $crate::core::platform::PerfDebugLevel::Spam => perf_warning!(@PRINT $format, $($arg)*),
            _ => (),
        }
    };
}
