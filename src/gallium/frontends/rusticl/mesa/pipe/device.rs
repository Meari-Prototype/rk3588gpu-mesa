// Copyright 2020 Red Hat.
// SPDX-License-Identifier: MIT

use crate::pipe::screen::*;

use mesa_rust_gen::*;
use mesa_rust_util::ptr::ThreadSafeCPtr;
use mesa_rust_util::string::c_string_to_string;

use std::collections::HashMap;
use std::ffi::CStr;
use std::{env, ptr};

#[derive(PartialEq)]
pub(super) struct PipeLoaderDevice {
    ldev: ThreadSafeCPtr<pipe_loader_device>,
}

impl PipeLoaderDevice {
    fn new(ldev: *mut pipe_loader_device) -> Option<Self> {
        Some(Self {
            // SAFETY: `pipe_loader_device` is considered to be thread-safe
            ldev: unsafe { ThreadSafeCPtr::new(ldev)? },
        })
    }

    fn load_screen(self) -> Option<PipeScreenWithLdev> {
        let s = unsafe { pipe_loader_create_screen(self.ldev.as_ptr(), false) };
        PipeScreenWithLdev::new(self, s)
    }

    pub fn driver_name(&self) -> &CStr {
        // SAFETY: ldev is a valid memory allocation
        let ldev = unsafe { self.ldev.as_ref() };

        // SAFETY: The driver name is a valid C string pointer
        unsafe { CStr::from_ptr(ldev.driver_name) }
    }

    pub fn device_type(&self) -> pipe_loader_device_type {
        unsafe { self.ldev.as_ref().type_ }
    }
}

impl Drop for PipeLoaderDevice {
    fn drop(&mut self) {
        unsafe {
            pipe_loader_release(&mut self.ldev.as_ptr(), 1);
        }
    }
}

fn load_devs() -> impl Iterator<Item = PipeLoaderDevice> {
    let n = unsafe { pipe_loader_probe(ptr::null_mut(), 0, true) };
    let mut devices: Vec<*mut pipe_loader_device> = vec![ptr::null_mut(); n as usize];
    unsafe {
        pipe_loader_probe(devices.as_mut_ptr(), n, true);
    }

    devices.into_iter().filter_map(PipeLoaderDevice::new)
}

/// 缺省驱动名单。每一项由 meson 的 `-Dgallium-rusticl-enable-drivers` 决定
/// （meson.build 按选项逐个加 `--cfg rusticl_enable_<驱动>`）。
///
/// `panfrost` 单独按参数传进来，不直接读 cfg：Windows 上的设备由 pipe-loader 的
/// WDDM 后端报这个名字，Linux 上由 DRM 后端报，所以只在构建选项点名
/// `panfrost` 时才进缺省名单。选项的缺省取值 `['auto']` 不含它，Linux 的行为不变
/// （`auto` 只对 asahi 有意义，见 upstream 的写法）。
fn default_devs(panfrost: bool) -> Vec<&'static str> {
    // 这里要写类型：这个列表随构建选项可能为空
    let mut devs: Vec<&'static str> = Vec::new();
    #[cfg(any(rusticl_enable_asahi, rusticl_enable_auto))]
    devs.push("asahi");
    #[cfg(rusticl_enable_freedreno)]
    devs.push("freedreno");
    #[cfg(rusticl_enable_radeonsi)]
    devs.push("radeonsi");
    if panfrost {
        devs.push("panfrost");
    }
    devs
}

/// 解析 `RUSTICL_ENABLE` 的值：逗号分隔的 `驱动名[:设备号]`，以及紧跟在驱动名后面
/// 的裸数字（`1` 表示上一项的那一台）。设备号是位图，取走一台右移一位。
fn parse_enabled_devs(enabled_devs: &str) -> HashMap<String, u32> {
    let mut res = HashMap::new();

    let mut last_driver = None;
    for driver_str in enabled_devs.split(',') {
        if driver_str.is_empty() {
            continue;
        }

        // if the string parses to a number, just updated the device bitset
        if let Ok(dev_id) = driver_str.parse::<u8>() {
            if let Some(last_driver) = last_driver {
                *res.get_mut(last_driver).unwrap() |= 1 << dev_id;
            }
            continue;
        } else {
            let driver_str: Vec<_> = driver_str.split(':').collect();
            let mut devices = 0;

            if driver_str.len() == 1 {
                devices = !0;
            } else if let Ok(dev_id) = driver_str[1].parse::<u8>() {
                devices |= 1 << dev_id;
            }

            let driver_str = match driver_str[0] {
                "llvmpipe" | "lp" => "swrast",
                "freedreno" => "msm",
                a => a,
            };

            res.insert(driver_str.to_owned(), devices);
            last_driver = Some(driver_str);
        }
    }

    if res.contains_key("panfrost") {
        res.insert("panthor".to_owned(), res["panfrost"]);
    }

    res
}

fn get_enabled_devs() -> HashMap<String, u32> {
    let default_devs = default_devs(cfg!(all(rusticl_enable_panfrost, windows)));

    // I wished we could use different iterators, but that's not really working out.
    parse_enabled_devs(&env::var("RUSTICL_ENABLE").unwrap_or(default_devs.join(",")))
}

/// 按驱动名过滤一台设备：名单里有这个驱动名，且它的设备位图最低位还留着，就启用这台。
/// 名单的键是 pipe-loader 报的 `driver_name`（panfrost 设备的驱动名就是 "panfrost"）。
fn device_enabled(enabled_devs: &mut HashMap<String, u32>, driver_name: &str) -> bool {
    match enabled_devs.get_mut(driver_name) {
        Some(bits) => {
            let res = (*bits & 1) == 1;
            *bits >>= 1;
            res
        }
        None => false,
    }
}

pub fn load_screens() -> impl Iterator<Item = PipeScreenWithLdev> {
    let devs = load_devs();
    let mut enabled_devs = get_enabled_devs();

    devs.filter(move |dev| {
        let driver_name = unsafe { c_string_to_string(dev.ldev.as_ref().driver_name) };

        device_enabled(&mut enabled_devs, &driver_name)
    })
    .filter_map(PipeLoaderDevice::load_screen)
}

#[test]
fn default_devs_contain_panfrost_only_when_enabled() {
    assert!(default_devs(true).contains(&"panfrost"));
    assert!(!default_devs(false).contains(&"panfrost"));
    // 名单里不会有重复项：同样的驱动名进两次，位图语义就乱了
    assert_eq!(default_devs(true).iter().filter(|d| **d == "panfrost").count(), 1);
}

#[test]
fn enabled_devs_parse_panfrost() {
    // 缺省名单原样拼成的串：每一项没有 `:设备号`，表示该驱动的全部设备
    let devs = parse_enabled_devs(&default_devs(true).join(","));
    assert_eq!(devs.get("panfrost"), Some(&!0));
    // panfrost 的名单同时给 panthor：DRM 后端的 panthor 报的是另一个驱动名
    assert_eq!(devs.get("panthor"), Some(&!0));

    // 显式点名只启用 1 号设备（位图第 1 位）
    assert_eq!(parse_enabled_devs("panfrost:1").get("panfrost"), Some(&2));
    // 裸数字并进上一项的位图：`panfrost:2,1` = 2 号与 1 号设备
    assert_eq!(parse_enabled_devs("panfrost:2,1").get("panfrost"), Some(&6));
    // 名单里没有的驱动名不出现
    assert!(!parse_enabled_devs("panfrost").contains_key("swrast"));
}

#[test]
fn device_name_filter_matches_driver_names() {
    // llvmpipe 在名单里写成 llvmpipe，pipe-loader 报的驱动名是 swrast；裸数字 1
    // 把 1 号设备并进上一项的位图。panfrost 只要 2 号。
    let mut devs = parse_enabled_devs("llvmpipe:0,1,panfrost:2");
    assert!(device_enabled(&mut devs, "swrast")); // 0 号
    assert!(device_enabled(&mut devs, "swrast")); // 1 号
    assert!(!device_enabled(&mut devs, "swrast")); // 2 号没启用
    assert!(!device_enabled(&mut devs, "panfrost")); // 0 号
    assert!(!device_enabled(&mut devs, "panfrost")); // 1 号
    assert!(device_enabled(&mut devs, "panfrost")); // 2 号

    // 名单里没有的驱动名一台也不启用
    let mut none = parse_enabled_devs("panfrost:1");
    assert!(!device_enabled(&mut none, "swrast"));
    assert!(!device_enabled(&mut none, "panthor2"));
    // 名字要对上整串：panfrost 的设备不会被 panthor 这个键取走
    assert!(!device_enabled(&mut none, "panthor"));
}
