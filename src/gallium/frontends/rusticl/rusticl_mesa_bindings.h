/*
 * Copyright 2020 Red Hat.
 *
 * SPDX-License-Identifier: MIT
 */

#include "rusticl_system_bindings.h"

#include "compiler/clc/nir_clc_helpers.h"
#include "compiler/clc/clc.h"
#include "compiler/clc/clc_helpers.h"
#include "compiler/shader_enums.h"
#include "glsl_types.h"
#include "nir_serialize.h"
#include "spirv/nir_spirv.h"
#include "spirv/spirv_info.h"

#include "pipe/p_context.h"
#include "pipe/p_defines.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "pipe-loader/pipe_loader.h"

#include "util/blob.h"
#include "util/disk_cache.h"
#include "util/hex.h"
#include "util/os_time.h"
#include "util/sha1/sha1.h"
#include "util/u_cpu_detect.h"
#include "util/u_inlines.h"
#include "util/u_upload_mgr.h"
#include "util/u_printf.h"
#include "util/u_queue.h"
#include "util/u_sampler.h"
#include "util/u_screen.h"
#include "util/u_surface.h"
#include "util/u_transfer.h"
#include "util/vma.h"

#include "rusticl_nir.h"

/* 外部内存导入的判定：纯函数，Rust 侧经 bindgen 的 inline wrapper 调用 */
#include "rusticl_ext_mem_win32.h"

/* D3D11 互操作：判定是纯函数，取 LUID 与 COM 引用计数在 rusticl_d3d11.c */
#include "rusticl_d3d11.h"

/* D3D10 互操作：判定是纯函数，取 LUID 与 COM 引用计数在 rusticl_d3d10.c */
#include "rusticl_d3d10.h"

/* D3D9 媒体表面互操作：判定是纯函数，取 LUID 与 COM 引用计数在 rusticl_dx9.c */
#include "rusticl_dx9.h"

/* RUSTICL_FEATURES 三项 D3D 共享扩展的缺省值与开关：纯函数，Rust 侧经 bindgen 的
 * inline wrapper 调用，主机单测 rusticl_sharing_defaults_test.c */
#include "rusticl_sharing_defaults.h"

/* cl_khr_gl_sharing 的 WGL 入口与判定：判定是纯函数，取 opengl32.dll 的入口在
 * rusticl_wgl.c */
#include "rusticl_wgl.h"
