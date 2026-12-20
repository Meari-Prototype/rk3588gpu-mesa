// Copyright 2020 Red Hat.
// SPDX-License-Identifier: MIT

#![cfg_attr(test, allow(dead_code))]
#![cfg_attr(test, allow(unused_imports))]

// 同 mesa/lib.rs：bindgen 在 MSVC 目标上把 C 枚举的底层类型取成 i32，Itanium ABI（Linux）
// 上是 u32。本 crate 在枚举常量和 u32/i32 之间用 `as` 转换让两个平台都成立，
// 在 Linux 上这些转换是空转换，clippy 会报 unnecessary_cast，这里放行。
#![allow(clippy::unnecessary_cast)]

mod api;
pub mod core;
