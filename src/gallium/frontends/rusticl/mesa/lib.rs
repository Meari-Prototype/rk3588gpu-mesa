// Copyright 2020 Red Hat.
// SPDX-License-Identifier: MIT

// bindgen 在 MSVC 目标上把 C 枚举的底层类型取成 i32，Linux（Itanium ABI）上是 u32。
// 本 crate 在枚举与 u32/i32 之间用 `as` 转换，让同一份代码在两个平台都成立；
// 在 Linux 上这些转换是空转换，clippy 会报 unnecessary_cast，这里放行。
#![allow(clippy::unnecessary_cast)]

pub mod compiler;
pub mod pipe;
pub mod util;
