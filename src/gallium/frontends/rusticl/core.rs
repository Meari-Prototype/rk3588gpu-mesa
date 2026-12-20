// Copyright 2022 Red Hat.
// SPDX-License-Identifier: MIT

pub mod context;
// D3D 互操作的共用记账：COM 调用只在 Windows 上有，登记表在其它平台上始终为空
pub mod d3d_share;
// D3D10 互操作要用 COM 与 d3d10.h，只有 Windows 上有
#[cfg(windows)]
pub mod d3d10;
// D3D11 互操作要用 COM 与 d3d11.h，只有 Windows 上有
#[cfg(windows)]
pub mod d3d11;
// D3D9 媒体表面互操作要用 COM 与 d3d9.h，只有 Windows 上有
#[cfg(windows)]
pub mod dx9;
pub mod device;
pub mod event;
pub mod format;
pub mod gl;
pub mod kernel;
pub mod memory;
pub mod platform;
pub mod program;
pub mod queue;
pub mod semaphore;
pub mod util;
pub mod version;
