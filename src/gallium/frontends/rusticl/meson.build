# Copyright ©
# SPDX-License-Identifier: MIT

libmesa_rust_util_files = files(
  'util/lib.rs',
  'util/assert.rs',
  'util/bitset.rs',
  'util/feature.rs',
  'util/properties.rs',
  'util/ptr.rs',
  'util/string.rs',
)

libmesa_rust_files = files(
  'mesa/lib.rs',
  'mesa/compiler.rs',
  'mesa/compiler/clc.rs',
  'mesa/compiler/clc/spirv.rs',
  'mesa/compiler/nir.rs',
  'mesa/pipe.rs',
  'mesa/pipe/context.rs',
  'mesa/pipe/device.rs',
  'mesa/pipe/fence.rs',
  'mesa/pipe/screen.rs',
  'mesa/pipe/transfer.rs',
  'mesa/util.rs',
  'mesa/util/disk_cache.rs',
  'mesa/util/queue.rs',
  'mesa/util/vm.rs',
)

rusticl_proc_macros_files = files(
  'proc/lib.rs',
)

rusticl_files = files(
  'lib.rs',
  'api.rs',
  'api/context.rs',
  'api/device.rs',
  'api/event.rs',
  'api/icd.rs',
  'api/kernel.rs',
  'api/memory.rs',
  'api/platform.rs',
  'api/program.rs',
  'api/queue.rs',
  'api/semaphore.rs',
  'api/types.rs',
  'api/util.rs',
  'core.rs',
  'core/context.rs',
  'core/d3d10.rs',
  'core/d3d11.rs',
  'core/device.rs',
  'core/format.rs',
  'core/dx9.rs',
  'core/kernel.rs',
  'core/memory.rs',
  'core/platform.rs',
  'core/program.rs',
  'core/queue.rs',
  'core/semaphore.rs',
  'core/util.rs',
  'core/version.rs',
  'core/gl.rs',
)

rusticl_args = [
  # we error on all clippy warnings unless they are disabled
  '-Dclippy::all',

  rust_global_args,
  rust_2024_lint_args,

  # Should be ran manually before moving to the 2024 edition
  # '-Dtail_expr_drop_order',

  # we want to add asserts in control flow
  '-Aclippy::assertions_on_constants',
  # warns on Arc<_> as keys
  '-Aclippy::mutable_key_type',
  '-Aclippy::not_unsafe_ptr_arg_deref',
  # dunno, kind of looks nicier being explicit
  '-Aclippy::redundant_field_names',
  '-Aclippy::too_many_arguments',
  '-Aclippy::type_complexity',
]

# Disable warnings from future rustc versions.
# TODO: replace with rustc.get_supported_arguments when requiring meson-1.8+
if rustc.version().version_compare('>= 1.89')
  rusticl_args += ['-Amismatched_lifetime_syntaxes']
endif

rusticl_drivers_enable = get_option('gallium-rusticl-enable-drivers')
foreach driver : rusticl_drivers_enable
  rusticl_args += [
    '--cfg', 'rusticl_enable_' + driver,
  ]
endforeach

if with_platform_x11
  rusticl_args += [
    '--cfg', 'glx',
  ]
endif

rusticl_bindgen_args = [
  bindgen_output_args,
  '--raw-line', '#![allow(warnings)]',
  '--no-convert-floats',
  '--default-enum-style', 'rust',
  '--with-derive-partialeq',
  '--with-derive-eq',
  '--with-derive-partialord',
  '--with-derive-ord',
  '--with-derive-hash',
  '--with-derive-default',
  '--anon-fields-prefix', 'anon_',
]

rusticl_bindgen_c_args = [
  '-fno-builtin-malloc',
]

cl_c_args = [
  '-DCL_USE_DEPRECATED_OPENCL_1_0_APIS',
  '-DCL_USE_DEPRECATED_OPENCL_1_1_APIS',
  '-DCL_USE_DEPRECATED_OPENCL_1_2_APIS',
  '-DCL_USE_DEPRECATED_OPENCL_2_0_APIS',
  '-DCL_USE_DEPRECATED_OPENCL_2_1_APIS',
  '-DCL_USE_DEPRECATED_OPENCL_2_2_APIS',
  '-DCL_TARGET_OPENCL_VERSION=300',
]

rusticl_opencl_bindings_rs = rust.bindgen(
  input : [
    'rusticl_opencl_bindings.h',
    opencl_headers,
  ],
  output : 'rusticl_opencl_bindings.rs',
  include_directories : [
    inc_include,
  ],
  dependencies : [
    dep_x11,
  ],
  c_args : [
    rusticl_bindgen_c_args,
    pre_args,
    cl_c_args,
  ],
  args : [
    rusticl_bindgen_args,
    '--disable-header-comment',
    '--ignore-functions',
    # needed because bindgen adds *mut void fields...
    '--raw-line', 'unsafe impl std::marker::Sync for _cl_icd_dispatch {}',
    # _cl_image_desc contains a pointer to _cl_mem
    '--raw-line', 'unsafe impl std::marker::Send for _cl_image_desc {}',
    '--raw-line', 'unsafe impl std::marker::Sync for _cl_image_desc {}',
    '--allowlist-type', 'cl_.*',
    '--blocklist-type', '(__)?cl_.*[2348(16)]',
    '--allowlist-type', 'cl.*_fn',
    '--allowlist-var', 'CL_.*',
    # needed for gl_sharing extension
    '--allowlist-var', 'GL_.*',
    '--allowlist-var', 'MESA_GLINTEROP_.*',
    '--allowlist-type', 'PFNEGLGETPROCADDRESSPROC',
    '--allowlist-type', 'PFNGLXGETPROCADDRESSPROC',
    '--allowlist-type', 'PFNMESAGLINTEROP.*',
    # some info types need to be strongly typed so we can implement various get_infos
    '--new-type-alias-deref', 'cl_(mem|image|pipe|gl_texture)_info',
    '--new-type-alias-deref', 'cl_kernel_(arg|work_group)_info',
    '--new-type-alias-deref', 'cl_(event|profiling)_info',
    # turn gl interop enums into constfields so we can compare with rust types
    '--constified-enum', 'MESA_GLINTEROP_.*',
    # 函数指针类型按 extern "system" 生成，与入口、回调类型的写法一致（proc/lib.rs、
    # api/types.rs、api/icd.rs），分派表与扩展入口直接按类型赋值，签名与 ABI 由编译器核对。
    # 不加时 bindgen 给的是主机的 ABI 名：32 位 Windows 上 stdcall，其它目标上 C，与
    # "system" 类型不相等。所有 OpenCL 与 D3D11 的函数指针在 32 位 Windows 上本来就是
    # stdcall，换成 system 机器码不变。EGL 与 GL 互操作的 PFN*、__egl* 类型名不匹配下面的
    # 正则，保持 bindgen 按头文件原样生成的调用约定：其中 6 个 PFNMESAGLINTEROP* 与
    # __eglMustCastToProperFunctionPointerType 在 32 位 Windows 上是 cdecl，换成 system
    # 会变成 stdcall；PFNEGLGETPROCADDRESSPROC 由 EGLAPIENTRY 声明，本来就是 stdcall。
    # 正则从名字开头排除 "PFN" 与 "__e"，其余全部匹配。头文件以后若新增不以 "PFN"、"__e"
    # 开头的 cdecl 函数指针类型，它在 32 位 Windows 上会按 stdcall 生成，要扩展排除的正则
    '--override-abi', '([^P_]|P[^F]|PF[^N]|_[^_]|__[^e]).*=system',
  ],
)

rusticl_opencl_gen = static_library(
  'rusticl_opencl_gen',
  rusticl_opencl_bindings_rs,
  gnu_symbol_visibility : 'hidden',
  rust_abi : 'rust',
)

rusticl_llvm_bindings_rs = rust.bindgen(
  input : 'rusticl_llvm_bindings.hpp',
  output : 'rusticl_llvm_bindings.rs',
  c_args : [
    rusticl_bindgen_c_args,
    pre_args,
  ],
  dependencies : [
    dep_clang,
    dep_llvm,
    dep_llvmspirvlib,
  ],
  args : [
    bindgen_output_args,
    # we want to limit what to generate bindings for
    '--generate', 'constructors,functions,types,vars',
    # and all types will be opaque
    '--opaque-type', '.*',
    # LLVM/Clang/Translator stuff, only used for build-id
    # also only use functions from very basic header files, otherwise bindgen might crash :')
    '--allowlist-function', 'clang::getClangFullVersion',
    '--allowlist-function', 'llvm::LLVMContext::LLVMContext',
    '--allowlist-function', 'llvm::writeSpirv',
    '--allowlist-var', 'LLVM_VERSION_.*'
  ],
)

rusticl_llvm_gen = static_library(
  'rusticl_llvm_gen',
  rusticl_llvm_bindings_rs,
  gnu_symbol_visibility : 'hidden',
  rust_abi : 'rust',
)

rusticl_libc_bindings_rs = rust.bindgen(
  input : 'rusticl_libc_bindings.h',
  output : 'rusticl_libc_bindings.rs',
  dependencies: [
    dep_valgrind,
  ],
  c_args : [
    rusticl_bindgen_c_args,
    pre_args,
  ],
  args : [
    rusticl_bindgen_args,
    '--allowlist-function',     'close',
    '--allowlist-function',     'dlsym',
    '--allowlist-function',     'free',
    '--allowlist-function',     'malloc',
  ]
)

_idep_mesa_bindings = declare_dependency(
  sources : spirv_info,
)

rusticl_mesa_bindings = rust.bindgen(
  input : 'rusticl_mesa_bindings.h',
  output : 'rusticl_mesa_bindings.rs',
  output_inline_wrapper : 'rusticl_mesa_bindings.c',
  include_directories : [
    inc_gallium,
    inc_gallium_aux,
    inc_include,
    inc_src,
  ],
  dependencies: [
    _idep_mesa_bindings,
    idep_nir_headers,
    dep_valgrind,
  ],
  c_args : [
    rusticl_bindgen_c_args,
    pre_args,
  ],
  args : [
    rusticl_bindgen_args,

    # we want that for mesa
    '--use-array-pointers-in-arguments',

    # mesa utils
    '--allowlist-function',     'blob_.*',
    '--allowlist-function',     'disk_cache_.*',
    '--allowlist-type',         'float_controls',
    '--allowlist-function',     'mesa_.*',
    '--allowlist-var',          'OS_.*',
    '--allowlist-function',     'rz?alloc_.*',
    '--allowlist-function',     'SHA1.*',
    '--allowlist-var',          'SHA1_.*',
    '--allowlist-function',     'u_.*',
    '--allowlist-function',     'util_format_.*',
    '--allowlist-function',     'util_queue_.*',
    '--allowlist-function',     'util_vma_.*',
    '--allowlist-function',     'util_get_cpu_caps',
    '--no-copy',                'util_vma_heap', # it's a linked list
    '--no-copy',                'util_queue',
    '--no-copy',                'util_queue_fence',

    # CL API
    '--allowlist-type',         'cl_sampler_.*_mode',
    '--constified-enum-module', 'cl_sampler_.*_mode',

    # 外部内存导入的判定头：拒绝码、句柄类型与图像形状的宏在 Rust 侧直接比较，要进绑定
    '--allowlist-var',          'RUSTICL_EXT_MEM_WIN32_.*',

    # RUSTICL_FEATURES 三项 D3D 共享扩展的缺省值与开关：结构体要进绑定（两个纯函数
    # 由 rusticl_.* 收进）
    '--allowlist-type',         'rusticl_sharing_flags',

    # cl_khr_gl_sharing 的 WGL 判定：属性的种类、拒绝码与不限时等待的取值在 Rust 侧
    # 直接比较；结构体与纯函数由 rusticl_.* 与它们自身的引用收进
    '--allowlist-var',          'RUSTICL_WGL_.*',

    # clc
    '--allowlist-function',     'clc_.*',
    '--allowlist-type',         'clc_kernel_arg_access_qualifier',
    '--bitfield-enum',          'clc_kernel_arg_access_qualifier',
    '--allowlist-type',         'clc_kernel_arg_type_qualifier',
    '--bitfield-enum',          'clc_kernel_arg_type_qualifier',

    # gl
    '--allowlist-type',         'gl_access_qualifier',
    '--bitfield-enum',          'gl_access_qualifier',
    '--allowlist-function',     'glsl_.*',

    # nir and spirv
    '--allowlist-function',     'nir_.*',
    '--allowlist-var',          'nir_debug',
    '--allowlist-var',          'NIR_DEBUG_.*',
    '--bitfield-enum',          'nir_lower_int64_options',
    '--bitfield-enum',          'nir_opt_if_options',
    '--bitfield-enum',          'nir_variable_mode',
    '--allowlist-function',     'should_.*_nir',
    '--allowlist-function',     'spirv_.*',

    # gallium
    '--allowlist-function',     'pipe_.*',
    '--allowlist-var',          'PIPE_.*',
    '--allowlist-type',         'pipe_endian',
    '--bitfield-enum',          'pipe_map_flags',
    '--allowlist-type',         'pipe_query_type',
    '--constified-enum-module', 'pipe_query_type',
    '--allowlist-type',         'pipe_resource_usage',
    '--bitfield-enum',          'pipe_resource_usage',
    '--allowlist-type',         'pipe_tex_filter',
    '--constified-enum-module', 'pipe_tex_filter',
    '--allowlist-type',         'pipe_tex_wrap',
    '--constified-enum-module', 'pipe_tex_wrap',
    '--allowlist-type',         'pipe_swizzle',
    '--constified-enum-module', 'pipe_swizzle',
    '--blocklist-function',     'pipe_shader_state_from_tgsi',

    # rusticl C functions
    '--allowlist-function',     'rusticl_.*',
    '--allowlist-function',     'std(err|out)_ptr',

    # libc
    '--allowlist-function',     'mmap',
    '--allowlist-function',     'munmap',
    '--allowlist-var',          'MAP_.*',
    '--allowlist-var',          'PROT_.*',

    # winsys
    '--allowlist-var',          'WINSYS_HANDLE_TYPE_.*',
  ],
)

# rusticl_c 要 include 源目录，因为 rusticl_mesa_bindings.c 在构建目录里 include 源目录的同名头。
#
# Windows 上 fs.relative_to(project_build_root(), current_source_dir()) 算出的路径指向本目录之外，
# meson 报 "include_directories sandbox violation!"（只是 mlog.warning，构建继续）。
# 这里换成本目录；Linux 保持上游写法。
if host_machine.system() == 'windows'
  _rusticl_c_inc_dir = include_directories('.')
else
  _rusticl_c_inc_dir = include_directories(fs.relative_to(project_build_root(), current_source_dir()))
endif

# D3D9、D3D10 与 D3D11 互操作的 C 辅助：包含 d3d9.h、d3d10.h、d3d11.h 与 dxgi.h，只在
# Windows 编。别的平台上 rusticl_dx9.h、rusticl_d3d10.h、rusticl_d3d11.h 只有判定用的静态
# 内联函数，Rust 侧仍然拿到绑定。
_rusticl_dx9_sources = []
_rusticl_d3d10_sources = []
_rusticl_d3d11_sources = []
_rusticl_wgl_sources = []
if host_machine.system() == 'windows'
  _rusticl_dx9_sources = files('rusticl_dx9.c')
  _rusticl_d3d10_sources = files('rusticl_d3d10.c')
  _rusticl_d3d11_sources = files('rusticl_d3d11.c')
  _rusticl_wgl_sources = files('rusticl_wgl.c')
endif

rusticl_c = static_library(
  'rusticl_c',
  [
    'rusticl_nir.c',
    'rusticl_nir.h',
    'rusticl_system_bindings.c',
    'rusticl_system_bindings.h',
    rusticl_mesa_bindings[1],
    'rusticl_mesa_bindings.h',
    sha1_h,
    # D3D9、D3D10、D3D11 互操作的 COM 调用：包含 d3d9.h、d3d10.h、d3d11.h 与 dxgi.h，
    # 只在 Windows 编
    _rusticl_dx9_sources,
    _rusticl_d3d10_sources,
    _rusticl_d3d11_sources,
    # WGL 互操作入口的薄封装：包含 windows.h，只在 Windows 编
    _rusticl_wgl_sources,
  ],
  gnu_symbol_visibility : 'hidden',
  include_directories : [
    _rusticl_c_inc_dir,
    inc_gallium,
    inc_gallium_aux,
    inc_include,
    inc_nir,
    inc_src,
  ],
  c_args : [
    pre_args,
    cl_c_args,
    cc.get_supported_arguments('-Wno-missing-prototypes'),
  ],
  dependencies: [
    idep_nir_headers,
    dep_valgrind,
  ],
)

# libmesa_rust_gen 的依赖：Windows 上不能同时传 libgallium 与 idep_mesaclc。
#
# 两条链路都把 dep_llvm 带进 rustc 的链接参数（libgallium 的 dependencies 里有 dep_llvm，
# _libmesaclc 的 dependencies 里也有），而 meson 把 link_with 目标的 external_deps 与
# dependencies 的 external_deps 直接拼接、不查重（ninjabackend.py）。rustc 1.95
# 对同一个 -lstatic:-bundle=<名字> 出现两次直接报
# "error: overriding linking modifiers from command line is not supported"。
# 所以在 Windows 下只留 libgallium 这一条链路（LLVM 由它带进来），Linux 保持上游写法。
_libmesa_rust_gen_deps = []
if host_machine.system() != 'windows'
  _libmesa_rust_gen_deps = [idep_mesaclc]
endif

libmesa_rust_gen = static_library(
  'mesa_rust_gen',
  rusticl_mesa_bindings[0],
  gnu_symbol_visibility : 'hidden',
  link_with: [
    libgallium,
  ],
  dependencies: [
    _libmesa_rust_gen_deps,
  ],
  rust_abi : 'rust',
)

libc_rust_gen = static_library(
  'libc_rust_gen',
  rusticl_libc_bindings_rs,
  gnu_symbol_visibility : 'hidden',
  rust_abi : 'rust',
)

libmesa_rust_util = static_library(
  'mesa_rust_util',
  [libmesa_rust_util_files],
  gnu_symbol_visibility : 'hidden',
  rust_abi : 'rust',
  rust_args : [
    rusticl_args,
  ],
)

libmesa_rust = static_library(
  'mesa_rust',
  [libmesa_rust_files],
  gnu_symbol_visibility : 'hidden',
  rust_abi : 'rust',
  rust_args : [
    rusticl_args,
  ],
  link_with : [
    libc_rust_gen,
    libmesa_rust_gen,
    libmesa_rust_util,
    rusticl_c,
  ]
)

rusticl_proc_macros = rust.proc_macro(
  'rusticl_proc_macros',
  [rusticl_proc_macros_files],
  rust_args : [
    rusticl_args,
  ],
)

# Windows：librusticl 是 Rust 静态库，这里只记录 Rust 侧的链接。
#
# CLC 的 C 库（_libmesaclc / libmesaclc）在最终 DLL 目标里加，见
# src/gallium/targets/rusticl/meson.build 的 RusticlOpenCL。
# 不要在这里给 librusticl 加 idep_mesaclc：CLC 的外部库（LLVM、clang、SPIRV-Tools、
# diaguids）已经通过 link_with 里的 libmesa_rust → libmesa_rust_gen → libgallium 传进
# rustc 的命令行，再加一条就是重复的 -lstatic:-bundle=<名字>，rustc 1.95 报
# "error: overriding linking modifiers from command line is not supported"。
# 上游在 Linux 上也不给 librusticl 带 idep_mesaclc，这里保持空、两档一致。
_librusticl_deps = []

librusticl = static_library(
  'rusticl',
  [rusticl_files],
  gnu_symbol_visibility : 'hidden',
  rust_abi : 'c',
  rust_args : [
    rusticl_args,
  ],
  dependencies : _librusticl_deps,
  link_with : [
    libc_rust_gen,
    libmesa_rust,
    libmesa_rust_gen,
    libmesa_rust_util,
    rusticl_llvm_gen,
    rusticl_opencl_gen,
    rusticl_proc_macros,
  ],
)

# 外部内存导入的判定单测：判定写在 rusticl_ext_mem_win32.h 的纯函数里，Rust 侧经
# bindgen 的 inline wrapper 调它，clCreateBufferWithProperties 与
# clCreateImageWithProperties 用它判句柄类型、标志、大小与图像形状。这个测试只包含那
# 一个头与 CL 的两个头，所以不链任何库；注册方式照 gallium 的纯函数单测，只在 x64 主
# 机上运行（ARM64 的产物不能在本机执行）。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'rusticl_ext_mem_win32',
    executable(
      'rusticl_ext_mem_win32_test',
      files('rusticl_ext_mem_win32_test.c'),
      include_directories : [inc_include, include_directories('.')],
    ),
    suite : ['rusticl'],
  )
endif

# D3D11 互操作的判定单测：判定函数在 rusticl_d3d11.h（只依赖标准头），COM 调用在
# rusticl_d3d11.c，主机上运行不了 COM，所以只测判定与 LUID 的字节序。cl_d3d11.h 要
# d3d11.h，只在 Windows 上建这个可执行文件。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  # RUSTICL_FEATURES 三项 D3D 共享扩展的缺省值与开关：判定在
  # rusticl_sharing_defaults.h（只依赖标准头），缺省与 =0 关闭写法各输入一遍。
  test(
    'rusticl_sharing_defaults',
    executable(
      'rusticl_sharing_defaults_test',
      files('rusticl_sharing_defaults_test.c'),
      include_directories : [inc_include, include_directories('.')],
    ),
    suite : ['rusticl'],
  )

  test(
    'rusticl_d3d11',
    executable(
      'rusticl_d3d11_test',
      files('rusticl_d3d11_test.c'),
      include_directories : [inc_include, include_directories('.')],
    ),
    suite : ['rusticl'],
  )

  # D3D9 媒体表面互操作的判定单测：判定与多项选择在 rusticl_dx9.h（只依赖标准头）；取 LUID
  # 走 rusticl_dx9.c 的两支（IDirect3D9Ex::GetAdapterLUID 与 D3DKMTOpenAdapterFromGdiDisplayName），
  # 在一台有隐藏窗口的 D3D9Ex 设备上实测。cl_dx9_media_sharing.h 要 d3d9.h，只在 Windows 上
  # 建这个可执行文件。
  test(
    'rusticl_dx9',
    executable(
      'rusticl_dx9_test',
      files('rusticl_dx9_test.c', 'rusticl_dx9.c'),
      include_directories : [inc_include, include_directories('.')],
      dependencies : [
        cc.find_library('d3d9'),
        cc.find_library('dxgi'),
      ],
    ),
    suite : ['rusticl'],
  )

  # D3D10 互操作的判定单测：判定函数在 rusticl_d3d10.h（只依赖标准头）；取 LUID 走
  # rusticl_d3d10.c → rusticl_d3d11.c，在一台 WARP 的 D3D10 设备上实测。cl_d3d10.h 要
  # d3d10.h，只在 Windows 上建这个可执行文件。
  test(
    'rusticl_d3d10',
    executable(
      'rusticl_d3d10_test',
      files('rusticl_d3d10_test.c', 'rusticl_d3d10.c', 'rusticl_d3d11.c'),
      include_directories : [inc_include, include_directories('.')],
      dependencies : [
        cc.find_library('d3d10'),
        cc.find_library('d3d10_1'),
      ],
    ),
    suite : ['rusticl'],
  )

  # 同步状态的 COM 单测：在 WARP 设备上建真实的共享栅栏，调 rusticl_d3d11.c 的 Signal 与
  # Wait。机器上没有 WARP 或运行时不支持共享栅栏时返回 77，meson 记为跳过
  test(
    'rusticl_d3d11_sync',
    executable(
      'rusticl_d3d11_sync_test',
      files('rusticl_d3d11_sync_test.c', 'rusticl_d3d11.c'),
      include_directories : [inc_include, include_directories('.')],
      dependencies : cc.find_library('d3d11'),
    ),
    suite : ['rusticl'],
  )

  # 拷贝式影子的 COM 单测：在 WARP 设备上建不带共享标志的缓冲、
  # 二维与三维纹理，调 rusticl_d3d11.c 的 GPU 影子与 CPU 暂存拷贝，用自己的 STAGING 读回
  # 核对。机器上没有 WARP 时返回 77，meson 记为跳过
  test(
    'rusticl_d3d11_copy',
    executable(
      'rusticl_d3d11_copy_test',
      files('rusticl_d3d11_copy_test.c', 'rusticl_d3d11.c'),
      include_directories : [inc_include, include_directories('.')],
      dependencies : cc.find_library('d3d11'),
    ),
    suite : ['rusticl'],
  )

  # WGL GL 共享的判定单测：属性组合与 MESA_GLINTEROP_* 到 OpenCL 错误码的换算都在
  # rusticl_wgl.h（只依赖标准头与 mesa_glinterop.h），不碰 opengl32.dll。错误码常量与
  # cl.h 逐个对照。cl_khr_gl_sharing 的上下文与设备匹配只在 Windows 上提供，所以这个
  # 可执行文件同样只在 Windows 上建。
  test(
    'rusticl_wgl',
    executable(
      'rusticl_wgl_test',
      files('rusticl_wgl_test.c'),
      include_directories : [inc_include, include_directories('.')],
    ),
    suite : ['rusticl'],
  )

  # GLsync 等待结果的处理单测：rusticl_wgl_wait_action 只算一个整数，取值对照
  # GL/gl.h 与 GL/glext.h 的原宏。不建 GL 上下文，也不碰 opengl32.dll。
  test(
    'rusticl_wgl_sync',
    executable(
      'rusticl_wgl_sync_test',
      files('rusticl_wgl_sync_test.c'),
      include_directories : [inc_include, include_directories('.')],
    ),
    suite : ['rusticl'],
  )
endif

if meson.version().version_compare('>= 1.9.0') and with_tests
  # Tests may fail to build with versions of meson prior to 1.9 due to a bug
  # involving parameters passed to the linker.
  #
  # See https://github.com/mesonbuild/meson/issues/14622
  librusticl_test = static_library(
    'rusticl_test',
    'test/lib.rs',
    rust_abi : 'c',
    rust_args : rust_global_args,
  )

  # Windows：这些测试 exe 会把 LLVM 的静态库一起链进来，而 LLVMSupport 里的
  # rpmalloc 调 advapi32 的 OpenProcessToken / LookupPrivilegeValueW /
  # AdjustTokenPrivileges，lld-link 报 undefined symbol。
  #
  # 不能靠 -ladvapi32：meson 把依赖里的 "-ladvapi32"（panfrost kmod 的
  # cc.find_library）原样拼成 -Clink-arg=-ladvapi32，lld-link 只认 MSVC 的库名，
  # 会回 "ignoring unknown argument"。所以这里补默认库名。
  # Linux 上这条不需要（advapi32 是 Windows 系统库），保持空。
  _rusticl_test_link_args = []
  if host_machine.system() == 'windows'
    _rusticl_test_link_args = ['-Clink-arg=/DEFAULTLIB:advapi32.lib']
  endif

  rust.test('rusticl_opencl_gen_test', rusticl_opencl_gen, suite : ['rusticl'], rust_args : _rusticl_test_link_args)
  rust.test('rusticl_llvm_gen_test', rusticl_llvm_gen, suite : ['rusticl'], rust_args : _rusticl_test_link_args)
  rust.test('rusticl_proc_macros_test', rusticl_proc_macros, suite : ['rusticl'], rust_args : _rusticl_test_link_args)
  rust.test('libc_rust_gen_test', libc_rust_gen, suite : ['rusticl'], rust_args : _rusticl_test_link_args)
  rust.test('libmesa_rust_gen_test', libmesa_rust_gen, suite : ['rusticl'], rust_args : _rusticl_test_link_args)
  rust.test('libmesa_rust_util_test', libmesa_rust_util, suite : ['rusticl'], rust_args : _rusticl_test_link_args)
  rust.test('libmesa_rust_test', libmesa_rust, suite : ['rusticl'], rust_args : _rusticl_test_link_args)

  # Windows：rusticl_test 不建。它把整个 librusticl 连同 C 侧一起链成测试 exe，而 rustc 是直接调
  # lld-link、只拿 C 目标明确传给它的库——要补齐就得把 src/gallium/targets/rusticl/meson.build 那份
  # 驱动/winsys/pipe-loader/version.lib 清单复制一份过来，而那条链路在 Windows 上本身还差
  # HAVE_LIBDRM 打开后才引用的 pipe_loader_drm_*（pipe_loader_drm.c 在 dep_libdrm 缺失时不编）。
  # 其余七个测试只依赖 Rust 侧，照建。Linux 上照上游建。
  if host_machine.system() != 'windows'
    rust.test('rusticl_test', librusticl,
      link_with : [
        librusticl_test,
      ],
      suite : ['rusticl'],
      rust_args : _rusticl_test_link_args,
    )
  endif
endif
