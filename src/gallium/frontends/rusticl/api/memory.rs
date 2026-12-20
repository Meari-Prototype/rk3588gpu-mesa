// Copyright 2020 Red Hat.
// SPDX-License-Identifier: MIT

#![allow(non_upper_case_globals)]

use crate::api::event::create_and_queue;
#[cfg(windows)]
use crate::api::event::create_and_queue_with_fallback;
use crate::api::icd::*;
use crate::api::types::*;
use crate::api::util::*;
use crate::core::context::Context;
#[cfg(windows)]
use crate::core::d3d10;
#[cfg(windows)]
use crate::core::d3d11;
#[cfg(windows)]
use crate::core::d3d_share::{self, D3DShare};
#[cfg(windows)]
use crate::core::dx9;
use crate::core::device::*;
use crate::core::event::EventSig;
#[cfg(windows)]
use crate::core::event::Event;
use crate::core::format::*;
use crate::core::gl::*;
use crate::core::memory::*;
use crate::core::queue::*;

use mesa_rust_gen::pipe_fd_type;
// 外部内存导入的判定：句柄类型、对象个数与对象表、acquire 与 release 收哪些对象与哪个队列
// 四个纯函数，拒绝码是它们回的；acquire 与 release 的错误码按拒绝码换
#[cfg(windows)]
use mesa_rust_gen::rusticl_ext_mem_win32_acquire_error;
#[cfg(windows)]
use mesa_rust_gen::rusticl_ext_mem_win32_check_handle_type;
#[cfg(windows)]
use mesa_rust_gen::rusticl_ext_mem_win32_check_object_list;
#[cfg(windows)]
use mesa_rust_gen::rusticl_ext_mem_win32_check_object;
#[cfg(windows)]
use mesa_rust_gen::rusticl_ext_mem_win32_check_queue_device;
#[cfg(windows)]
use mesa_rust_gen::RUSTICL_EXT_MEM_WIN32_OK;
// acquire 与 release 在应用线程上等什么：纯判定在 rusticl_d3d_wait.h（三种 D3D 互操作共用一份，
// 主机单测 rusticl_d3d11_test.c、rusticl_d3d10_test.c 与 rusticl_dx9_test.c 覆盖）
#[cfg(windows)]
use mesa_rust_gen::rusticl_d3d_entry_wait;
#[cfg(windows)]
use mesa_rust_gen::rusticl_d3d_wait_list_skip_reason;
// 与 rusticl_d3d_wait.h 的 RUSTICL_D3D_ENTRY_WAIT_PRIOR_WORK 相同（那个头里的常量不经
// bindgen 发出，两边各自写一份，主机单测对照这两个数）
#[cfg(windows)]
const ENTRY_WAIT_PRIOR_WORK: u32 = 1;
use mesa_rust_util::properties::MultiValProperties;
use mesa_rust_util::properties::Properties;
use mesa_rust_util::ptr::*;
use mesa_rust_util::static_assert;
use rusticl_opencl_gen::*;
use rusticl_proc_macros::cl_entrypoint;
use rusticl_proc_macros::cl_info_entrypoint;

use std::cmp;
use std::cmp::Ordering;
use std::collections::HashSet;
use std::num::NonZeroU64;
use std::os::raw::c_void;
use std::ptr;
use std::sync::Arc;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum MemFlagValidationType {
    /// For plain object creation.
    Plain,

    /// For when the memory object is imported.
    Imported,

    /// For when he memory object is sub-allocated from an existing memory object.
    SubAlloc,
}

fn validate_mem_flags(flags: cl_mem_flags, validation: MemFlagValidationType) -> CLResult<()> {
    let mut valid_flags = cl_bitfield::from(
        CL_MEM_READ_WRITE
            | CL_MEM_WRITE_ONLY
            | CL_MEM_READ_ONLY
            | CL_MEM_KERNEL_READ_AND_WRITE
            | CL_MEM_IMMUTABLE_EXT,
    );

    if validation != MemFlagValidationType::Imported {
        valid_flags |= cl_bitfield::from(
            CL_MEM_USE_HOST_PTR
                | CL_MEM_ALLOC_HOST_PTR
                | CL_MEM_COPY_HOST_PTR
                | CL_MEM_HOST_WRITE_ONLY
                | CL_MEM_HOST_READ_ONLY
                | CL_MEM_HOST_NO_ACCESS,
        );
    }

    if flags & !valid_flags != 0 {
        return Err(CL_INVALID_VALUE);
    }

    Ok(())
}

fn validate_mem_flags_create(
    flags: cl_mem_flags,
    validation: MemFlagValidationType,
) -> CLResult<()> {
    let read_write_group =
        cl_bitfield::from(CL_MEM_READ_WRITE | CL_MEM_WRITE_ONLY | CL_MEM_READ_ONLY);

    let alloc_host_group = cl_bitfield::from(CL_MEM_ALLOC_HOST_PTR | CL_MEM_USE_HOST_PTR);

    let copy_host_group = cl_bitfield::from(CL_MEM_COPY_HOST_PTR | CL_MEM_USE_HOST_PTR);

    let host_read_write_group =
        cl_bitfield::from(CL_MEM_HOST_WRITE_ONLY | CL_MEM_HOST_READ_ONLY | CL_MEM_HOST_NO_ACCESS);

    let write_flags_group =
        cl_bitfield::from(CL_MEM_READ_WRITE | CL_MEM_WRITE_ONLY | CL_MEM_HOST_WRITE_ONLY);

    if (flags & read_write_group).count_ones() > 1
        || (flags & alloc_host_group).count_ones() > 1
        || (flags & copy_host_group).count_ones() > 1
        || (flags & host_read_write_group).count_ones() > 1
    {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_VALUE if CL_MEM_IMMUTABLE_EXT is set in flags and CL_MEM_READ_WRITE,
    // CL_MEM_WRITE_ONLY, or CL_MEM_HOST_WRITE_ONLY is set in flags
    if flags & cl_mem_flags::from(CL_MEM_IMMUTABLE_EXT) != 0 {
        if flags & write_flags_group != 0 {
            return Err(CL_INVALID_VALUE);
        }

        // CL_INVALID_VALUE .. if CL_MEM_IMMUTABLE_EXT is set in flags and none of the following
        // conditions are met:
        //   CL_MEM_COPY_HOST_PTR or CL_MEM_USE_HOST_PTR is set in flags
        //   the image is being created from another memory object (buffer or image)
        //   properties includes an external memory handle
        if validation == MemFlagValidationType::Plain && flags & copy_host_group == 0 {
            return Err(CL_INVALID_VALUE);
        }
    }

    validate_mem_flags(flags, validation)
}

fn validate_map_flags_common(map_flags: cl_mem_flags) -> CLResult<()> {
    // CL_INVALID_VALUE ... if values specified in map_flags are not valid.
    let valid_flags =
        cl_bitfield::from(CL_MAP_READ | CL_MAP_WRITE | CL_MAP_WRITE_INVALIDATE_REGION);
    let read_write_group = cl_bitfield::from(CL_MAP_READ | CL_MAP_WRITE);
    let invalidate_group = cl_bitfield::from(CL_MAP_WRITE_INVALIDATE_REGION);

    if (map_flags & !valid_flags != 0)
        || ((map_flags & read_write_group != 0) && (map_flags & invalidate_group != 0))
    {
        return Err(CL_INVALID_VALUE);
    }

    Ok(())
}

fn validate_map_flags(m: &MemBase, map_flags: cl_mem_flags) -> CLResult<()> {
    validate_map_flags_common(map_flags)?;

    // CL_INVALID_OPERATION if buffer has been created with CL_MEM_HOST_WRITE_ONLY or
    // CL_MEM_HOST_NO_ACCESS and CL_MAP_READ is set in map_flags
    if bit_check(m.flags, CL_MEM_HOST_WRITE_ONLY | CL_MEM_HOST_NO_ACCESS) &&
      bit_check(map_flags, CL_MAP_READ) ||
      // or if buffer has been created with CL_MEM_HOST_READ_ONLY or CL_MEM_HOST_NO_ACCESS and
      // CL_MAP_WRITE or CL_MAP_WRITE_INVALIDATE_REGION is set in map_flags.
      // CL_INVALID_OPERATION if buffer was created with CL_MEM_IMMUTABLE_EXT in flags and
      // CL_MAP_WRITE or CL_MAP_WRITE_INVALIDATE_REGION is set in map_flags.
      bit_check(m.flags, CL_MEM_HOST_READ_ONLY | CL_MEM_HOST_NO_ACCESS | CL_MEM_IMMUTABLE_EXT) &&
      bit_check(map_flags, CL_MAP_WRITE | CL_MAP_WRITE_INVALIDATE_REGION)
    {
        return Err(CL_INVALID_OPERATION);
    }

    Ok(())
}

fn filter_image_access_flags(flags: cl_mem_flags) -> cl_mem_flags {
    flags
        & (CL_MEM_READ_WRITE
            | CL_MEM_WRITE_ONLY
            | CL_MEM_READ_ONLY
            | CL_MEM_KERNEL_READ_AND_WRITE
            | CL_MEM_IMMUTABLE_EXT) as cl_mem_flags
}

fn inherit_mem_flags(mut flags: cl_mem_flags, mem: &MemBase) -> cl_mem_flags {
    let read_write_mask = cl_bitfield::from(
        CL_MEM_READ_WRITE |
      CL_MEM_WRITE_ONLY |
      CL_MEM_READ_ONLY |
      // not in spec, but...
      CL_MEM_KERNEL_READ_AND_WRITE,
    );
    let host_ptr_mask =
        cl_bitfield::from(CL_MEM_USE_HOST_PTR | CL_MEM_ALLOC_HOST_PTR | CL_MEM_COPY_HOST_PTR);
    let host_mask =
        cl_bitfield::from(CL_MEM_HOST_WRITE_ONLY | CL_MEM_HOST_READ_ONLY | CL_MEM_HOST_NO_ACCESS);

    // For CL_MEM_OBJECT_IMAGE1D_BUFFER image type, or an image created from another memory object
    // (image or buffer)...
    //
    // ... if the CL_MEM_READ_WRITE, CL_MEM_READ_ONLY or CL_MEM_WRITE_ONLY values are not
    // specified in flags, they are inherited from the corresponding memory access qualifiers
    // associated with mem_object. ...
    if flags & read_write_mask == 0 {
        flags |= mem.flags & read_write_mask;
    }

    // ... The CL_MEM_USE_HOST_PTR, CL_MEM_ALLOC_HOST_PTR and CL_MEM_COPY_HOST_PTR values cannot
    // be specified in flags but are inherited from the corresponding memory access qualifiers
    // associated with mem_object. ...
    flags &= !host_ptr_mask;
    flags |= mem.flags & host_ptr_mask;

    // ... If the CL_MEM_HOST_WRITE_ONLY, CL_MEM_HOST_READ_ONLY or CL_MEM_HOST_NO_ACCESS values
    // are not specified in flags, they are inherited from the corresponding memory access
    // qualifiers associated with mem_object.
    if flags & host_mask == 0 {
        flags |= mem.flags & host_mask;
    }

    flags
}

fn image_type_valid(image_type: cl_mem_object_type) -> bool {
    CL_IMAGE_TYPES.contains(&image_type)
}

fn validate_addressing_mode(addressing_mode: cl_addressing_mode) -> CLResult<()> {
    match addressing_mode {
        CL_ADDRESS_NONE
        | CL_ADDRESS_CLAMP_TO_EDGE
        | CL_ADDRESS_CLAMP
        | CL_ADDRESS_REPEAT
        | CL_ADDRESS_MIRRORED_REPEAT => Ok(()),
        _ => Err(CL_INVALID_VALUE),
    }
}

fn validate_filter_mode(filter_mode: cl_filter_mode) -> CLResult<()> {
    match filter_mode {
        CL_FILTER_NEAREST | CL_FILTER_LINEAR => Ok(()),
        _ => Err(CL_INVALID_VALUE),
    }
}

fn validate_host_ptr(host_ptr: *mut ::std::os::raw::c_void, flags: cl_mem_flags) -> CLResult<()> {
    // CL_INVALID_HOST_PTR if host_ptr is NULL and CL_MEM_USE_HOST_PTR or CL_MEM_COPY_HOST_PTR are
    // set in flags
    if host_ptr.is_null()
        && flags & (cl_mem_flags::from(CL_MEM_USE_HOST_PTR | CL_MEM_COPY_HOST_PTR)) != 0
    {
        return Err(CL_INVALID_HOST_PTR);
    }

    // or if host_ptr is not NULL but CL_MEM_COPY_HOST_PTR or CL_MEM_USE_HOST_PTR are not set in
    // flags.
    if !host_ptr.is_null()
        && flags & (cl_mem_flags::from(CL_MEM_USE_HOST_PTR | CL_MEM_COPY_HOST_PTR)) == 0
    {
        return Err(CL_INVALID_HOST_PTR);
    }

    Ok(())
}

fn validate_matching_buffer_flags(mem: &MemBase, flags: cl_mem_flags) -> CLResult<()> {
    // CL_INVALID_VALUE if an image is being created from another memory object (buffer or image)
    // under one of the following circumstances:
    //
    // 1) mem_object was created with CL_MEM_WRITE_ONLY and
    //    flags specifies CL_MEM_READ_WRITE or CL_MEM_READ_ONLY,
    if bit_check(mem.flags, CL_MEM_WRITE_ONLY) && bit_check(flags, CL_MEM_READ_WRITE | CL_MEM_READ_ONLY) ||
      // 2) mem_object was created with CL_MEM_READ_ONLY and
      //    flags specifies CL_MEM_READ_WRITE or CL_MEM_WRITE_ONLY,
      bit_check(mem.flags, CL_MEM_READ_ONLY) && bit_check(flags, CL_MEM_READ_WRITE | CL_MEM_WRITE_ONLY) ||
      // 3) flags specifies CL_MEM_USE_HOST_PTR or CL_MEM_ALLOC_HOST_PTR or CL_MEM_COPY_HOST_PTR.
      bit_check(flags, CL_MEM_USE_HOST_PTR | CL_MEM_ALLOC_HOST_PTR | CL_MEM_COPY_HOST_PTR) ||
      // CL_INVALID_VALUE if an image is being created from another memory object (buffer or image)
      // and mem_object was created with CL_MEM_HOST_WRITE_ONLY and flags specifies CL_MEM_HOST_READ_ONLY
      bit_check(mem.flags, CL_MEM_HOST_WRITE_ONLY) && bit_check(flags, CL_MEM_HOST_READ_ONLY) ||
      // or if mem_object was created with CL_MEM_HOST_READ_ONLY and flags specifies CL_MEM_HOST_WRITE_ONLY
      bit_check(mem.flags, CL_MEM_HOST_READ_ONLY) && bit_check(flags, CL_MEM_HOST_WRITE_ONLY) ||
      // or if mem_object was created with CL_MEM_HOST_NO_ACCESS and_flags_ specifies CL_MEM_HOST_READ_ONLY or CL_MEM_HOST_WRITE_ONLY.
      bit_check(mem.flags, CL_MEM_HOST_NO_ACCESS) && bit_check(flags, CL_MEM_HOST_READ_ONLY | CL_MEM_HOST_WRITE_ONLY) ||
      // CL_INVALID_VALUE if buffer was created with CL_MEM_IMMUTABLE_EXT and flags specifies CL_MEM_READ_WRITE, CL_MEM_WRITE_ONLY, or CL_MEM_HOST_WRITE_ONLY.
      bit_check(mem.flags, CL_MEM_IMMUTABLE_EXT) && bit_check(flags, CL_MEM_READ_WRITE | CL_MEM_WRITE_ONLY | CL_MEM_HOST_WRITE_ONLY)
    {
        return Err(CL_INVALID_VALUE);
    }

    Ok(())
}

#[cl_info_entrypoint(clGetMemObjectInfo)]
unsafe impl CLInfo<cl_mem_info> for cl_mem {
    fn query(&self, q: cl_mem_info, v: CLInfoValue) -> CLResult<CLInfoRes> {
        let mem = MemBase::ref_from_raw(*self)?;
        match *q {
            CL_MEM_ASSOCIATED_MEMOBJECT => {
                let ptr = match mem.parent() {
                    // Note we use as_ptr here which doesn't increase the reference count.
                    Some(Mem::Buffer(buffer)) => cl_mem::from_ptr(Arc::as_ptr(buffer)),
                    Some(Mem::Image(image)) => cl_mem::from_ptr(Arc::as_ptr(image)),
                    None => ptr::null_mut(),
                };
                v.write::<cl_mem>(ptr.cast())
            }
            CL_MEM_CONTEXT => {
                // Note we use as_ptr here which doesn't increase the reference count.
                let ptr = Arc::as_ptr(&mem.context);
                v.write::<cl_context>(cl_context::from_ptr(ptr))
            }
            CL_MEM_DEVICE_ADDRESS_EXT => {
                let buffer = Buffer::ref_from_raw(*self)?;
                let addresses = buffer
                    .dev_addresses()
                    // CL_INVALID_OPERATION is returned for the CL_MEM_DEVICE_ADDRESS_EXT query if
                    // the cl_ext_buffer_device_address extension is not supported or if the buffer
                    // was not allocated with CL_MEM_DEVICE_PRIVATE_ADDRESS_EXT.
                    //
                    // We don't have to explicitly check here, as we will get None returned if
                    // either of those conditions are true.
                    .ok_or(CL_INVALID_OPERATION)?
                    .map(|(_, address)| address.map(NonZeroU64::get).unwrap_or_default());

                v.write_iter::<cl_mem_device_address_ext>(addresses)
            }
            CL_MEM_FLAGS => v.write::<cl_mem_flags>(mem.flags),
            // cl_khr_d3d10_sharing：回建这个对象用的 ID3D10Resource。对象不是由
            // clCreateFromD3D10* 建的时候返回 CL_INVALID_D3D10_RESOURCE_KHR；扩展不报时这一项
            // 不是支持的查询项，返回 CL_INVALID_VALUE
            // [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
            #[cfg(windows)]
            CL_MEM_D3D10_RESOURCE_KHR => {
                let resource = d3d10_info_object(
                    "clGetMemObjectInfo",
                    "CL_MEM_D3D10_RESOURCE_KHR",
                    mem,
                    mem.d3d10_resource(),
                )?;
                v.write::<*mut c_void>(resource)
            }
            // cl_khr_d3d11_sharing：回建这个对象用的 ID3D11Resource。对象不是由
            // clCreateFromD3D11* 建的时候返回 CL_INVALID_D3D11_RESOURCE_KHR；扩展不报时这一项
            // 不是支持的查询项，返回 CL_INVALID_VALUE
            // [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
            #[cfg(windows)]
            CL_MEM_D3D11_RESOURCE_KHR => {
                let resource = d3d11_info_object(
                    "clGetMemObjectInfo",
                    "CL_MEM_D3D11_RESOURCE_KHR",
                    mem,
                    mem.d3d11_resource(),
                )?;
                v.write::<*mut c_void>(resource)
            }
            // cl_khr_dx9_media_sharing：回建这个对象时的媒体适配器类型与表面信息原样。
            // 对象不是由 clCreateFromDX9MediaSurfaceKHR 建的、扩展不报时，两项都按
            // CL_INVALID_DX9_MEDIA_SURFACE_KHR 或 CL_INVALID_VALUE 拒绝
            // [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
            #[cfg(windows)]
            CL_MEM_DX9_MEDIA_ADAPTER_TYPE_KHR => {
                let adapter_type = d3d9_info_object(
                    "clGetMemObjectInfo",
                    "CL_MEM_DX9_MEDIA_ADAPTER_TYPE_KHR",
                    mem,
                    mem.d3d9_adapter_type(),
                )?;
                v.write::<cl_dx9_media_adapter_type_khr>(adapter_type)
            }
            #[cfg(windows)]
            CL_MEM_DX9_MEDIA_SURFACE_INFO_KHR => {
                let surface_info = d3d9_info_object(
                    "clGetMemObjectInfo",
                    "CL_MEM_DX9_MEDIA_SURFACE_INFO_KHR",
                    mem,
                    mem.d3d9_surface_info(),
                )?;
                // cl_dx9_surface_info_khr 是两个指针字段（resource、shared_handle）的结构。
                // CLInfoValue 给结构按两个 usize 写出参：布局与大小相同，param_value_size
                // 按 16 字节判，应用拿到的就是建对象时交入的值
                v.write::<[usize; 2]>([
                    surface_info.resource as usize,
                    surface_info.shared_handle as usize,
                ])
            }
            // TODO debugging feature
            CL_MEM_MAP_COUNT => v.write::<cl_uint>(0),
            CL_MEM_HOST_PTR => v.write::<*mut c_void>(mem.host_ptr()),
            CL_MEM_OFFSET => v.write::<usize>(if mem.is_buffer() {
                Buffer::ref_from_raw(*self)?.offset()
            } else {
                0
            }),
            CL_MEM_PROPERTIES => v.write::<&MultiValProperties<cl_mem_properties>>(&mem.props),
            CL_MEM_REFERENCE_COUNT => v.write::<cl_uint>(if mem.is_buffer() {
                Buffer::refcnt(*self)?
            } else {
                Image::refcnt(*self)?
            }),
            CL_MEM_SIZE => v.write::<usize>(mem.size),
            CL_MEM_TYPE => v.write::<cl_mem_object_type>(mem.mem_type),
            CL_MEM_USES_SVM_POINTER | CL_MEM_USES_SVM_POINTER_ARM => {
                v.write::<cl_bool>(mem.is_svm().into())
            }
            _ => Err(CL_INVALID_VALUE),
        }
    }
}

// 读 cl_mem_properties。CL_MEM_DEVICE_HANDLE_LIST_KHR 的值是列表（以
// CL_MEM_DEVICE_HANDLE_LIST_END_KHR 结尾），所以按多值键读，与
// clCreateSemaphoreWithPropertiesKHR 的 CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR 一样。
fn parse_mem_properties(
    properties: *const cl_mem_properties,
) -> CLResult<MultiValProperties<cl_mem_properties>> {
    let mut multi_val_keys: Vec<cl_mem_properties> = Vec::new();

    // 只有 Windows 上有外部内存的导入，设备列表才是列表值
    #[cfg(windows)]
    multi_val_keys.push(CL_MEM_DEVICE_HANDLE_LIST_KHR.into());

    // CL_INVALID_PROPERTY [...] if the same property name is specified more than once.
    unsafe { MultiValProperties::new(properties, &multi_val_keys) }.ok_or(CL_INVALID_PROPERTY)
}

// 属性表里带句柄类型键就说明这次是导入：对象的内容来自外部，不再建分配
#[cfg(windows)]
fn imports_external_handle(props: &MultiValProperties<cl_mem_properties>) -> bool {
    props
        .get(CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR.into())
        .is_some()
}

#[cl_entrypoint(clCreateBufferWithProperties)]
fn create_buffer_with_properties(
    context: cl_context,
    properties: *const cl_mem_properties,
    flags: cl_mem_flags,
    size: usize,
    host_ptr: *mut ::std::os::raw::c_void,
) -> CLResult<cl_mem> {
    let c = Context::arc_from_raw(context)?;

    // CL_INVALID_VALUE if values specified in flags are not valid as defined in the Memory Flags table.
    validate_mem_flags_create(flags, MemFlagValidationType::Plain)?;

    // CL_INVALID_BUFFER_SIZE if size is 0
    if size == 0 {
        return Err(CL_INVALID_BUFFER_SIZE);
    }

    // ... or if size is greater than CL_DEVICE_MAX_MEM_ALLOC_SIZE for all devices in context,
    if checked_compare(size, Ordering::Greater, c.max_mem_alloc()) {
        return Err(CL_INVALID_BUFFER_SIZE);
    }

    validate_host_ptr(host_ptr, flags)?;

    // or if CL_MEM_USE_HOST_PTR is set in flags and host_ptr is a pointer returned by clSVMAlloc
    // and size is greater than the size passed to clSVMAlloc.
    if let Some((svm_ptr, alloc_size)) = c.find_svm_alloc(host_ptr as usize) {
        // SAFETY: they are part of the same allocation, and because host_ptr >= svm_ptr we can cast
        // to usize.
        let diff = unsafe { host_ptr.byte_offset_from(svm_ptr) } as usize;

        // technically we don't have to account for the offset, but it's almost for free.
        if size > alloc_size - diff {
            return Err(CL_INVALID_BUFFER_SIZE);
        }
    }

    // CL_INVALID_PROPERTY [...] if the same property name is specified more than once.
    let props = parse_mem_properties(properties)?;

    // CL_INVALID_PROPERTY if a property name in properties is not a supported property name, if
    // the value specified for a supported property name is not valid, or if the same property name
    // is specified more than once.
    for (key, vals) in props.iter() {
        match u32::try_from(key).or(Err(CL_INVALID_PROPERTY))? {
            CL_MEM_DEVICE_PRIVATE_ADDRESS_EXT => {
                // CL_INVALID_OPERATION If properties includes CL_MEM_DEVICE_PRIVATE_ADDRESS_EXT and
                // there are no devices in the context that support the cl_ext_buffer_device_address
                // extension.
                if c.devs.iter().all(|dev| !dev.bda_supported()) {
                    return Err(CL_INVALID_OPERATION);
                }
            }
            // 设备列表：设备必须有效、在上下文里、不重复，由导入的判定核
            #[cfg(windows)]
            CL_MEM_DEVICE_HANDLE_LIST_KHR => {
                if vals.is_empty() {
                    ext_mem_reject(
                        "clCreateBufferWithProperties",
                        "CL_MEM_DEVICE_HANDLE_LIST_KHR",
                        0,
                        "device list is empty",
                    );
                    return Err(CL_INVALID_DEVICE);
                }
            }
            // 句柄类型做键：值是一个 NT 句柄
            #[cfg(windows)]
            CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR => {
                if vals.len() != 1 {
                    ext_mem_reject(
                        "clCreateBufferWithProperties",
                        "handle count",
                        vals.len() as i64,
                        "the handle type property takes exactly one handle",
                    );
                    return Err(CL_INVALID_VALUE);
                }
            }
            // 其它外部内存句柄类型：旧式全局句柄 0x2062、按名字打开 0x2069、fd 0x2060 与
            // dma-buf 0x2067 都不做导入。判定核只收 NT 句柄，这里把它的原因写出去再回错
            #[cfg(windows)]
            CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KMT_KHR
            | CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_NAME_KHR
            | CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_FD_KHR
            | CL_EXTERNAL_MEMORY_HANDLE_DMA_BUF_KHR => {
                let status = unsafe { rusticl_ext_mem_win32_check_handle_type(key) };
                ext_mem_reject(
                    "clCreateBufferWithProperties",
                    "handle type",
                    key as i64,
                    ext_mem_status_name(status),
                );
                return Err(CL_INVALID_PROPERTY);
            }
            _ => return Err(CL_INVALID_PROPERTY),
        }
    }

    // 导入的对象不接主机指针：外部分配的行由应用从外部句柄已经定好了
    #[cfg(windows)]
    if !host_ptr.is_null() && imports_external_handle(&props) {
        ext_mem_reject(
            "clCreateBufferWithProperties",
            "host_ptr",
            host_ptr as i64,
            "host pointer is given for an imported allocation",
        );
        return Err(CL_INVALID_VALUE);
    }

    Ok(MemBase::new_buffer(c, flags, size, host_ptr, props)?.into_cl())
}

#[cl_entrypoint(clCreateBuffer)]
fn create_buffer(
    context: cl_context,
    flags: cl_mem_flags,
    size: usize,
    host_ptr: *mut ::std::os::raw::c_void,
) -> CLResult<cl_mem> {
    create_buffer_with_properties(context, ptr::null(), flags, size, host_ptr)
}

#[cl_entrypoint(clCreateSubBuffer)]
fn create_sub_buffer(
    buffer: cl_mem,
    mut flags: cl_mem_flags,
    buffer_create_type: cl_buffer_create_type,
    buffer_create_info: *const ::std::os::raw::c_void,
) -> CLResult<cl_mem> {
    let b = Buffer::arc_from_raw(buffer)?;

    // CL_INVALID_MEM_OBJECT if buffer ... is a sub-buffer object.
    if b.parent().is_some() {
        return Err(CL_INVALID_MEM_OBJECT);
    }

    validate_matching_buffer_flags(&b, flags)?;

    flags = inherit_mem_flags(flags, &b);
    validate_mem_flags_create(flags, MemFlagValidationType::SubAlloc)?;

    let (offset, size) = match buffer_create_type {
        CL_BUFFER_CREATE_TYPE_REGION => {
            // buffer_create_info is a pointer to a cl_buffer_region structure specifying a region of
            // the buffer.
            // CL_INVALID_VALUE if value(s) specified in buffer_create_info (for a given
            // buffer_create_type) is not valid or if buffer_create_info is NULL.
            let region = unsafe { buffer_create_info.cast::<cl_buffer_region>().as_ref() }
                .ok_or(CL_INVALID_VALUE)?;

            // CL_INVALID_BUFFER_SIZE if the size field of the cl_buffer_region structure passed in
            // buffer_create_info is 0.
            if region.size == 0 {
                return Err(CL_INVALID_BUFFER_SIZE);
            }

            // CL_INVALID_VALUE if the region specified by the cl_buffer_region structure passed in
            // buffer_create_info is out of bounds in buffer.
            if region.origin >= b.size || region.size > b.size - region.origin {
                return Err(CL_INVALID_VALUE);
            }

            (region.origin, region.size)
        }
        // CL_INVALID_VALUE if the value specified in buffer_create_type is not valid.
        _ => return Err(CL_INVALID_VALUE),
    };

    // CL_MISALIGNED_SUB_BUFFER_OFFSET if there are no devices in context associated with buffer for
    // which offset is aligned to CL_DEVICE_MEM_BASE_ADDR_ALIGN.
    let is_aligned_for_any_dev = b
        .context
        .devs
        .iter()
        .any(|&dev| offset % dev.mem_base_addr_align_bytes() == 0);

    if !is_aligned_for_any_dev {
        return Err(CL_MISALIGNED_SUB_BUFFER_OFFSET);
    }

    Ok(MemBase::new_sub_buffer(b, flags, offset, size).into_cl())
}

#[cl_entrypoint(clSetMemObjectDestructorCallback)]
fn set_mem_object_destructor_callback(
    memobj: cl_mem,
    pfn_notify: Option<FuncMemCB>,
    user_data: *mut ::std::os::raw::c_void,
) -> CLResult<()> {
    let m = MemBase::ref_from_raw(memobj)?;

    // SAFETY: The requirements on `MemCB::new` match the requirements
    // imposed by the OpenCL specification. It is the caller's duty to uphold them.
    let cb = unsafe { MemCB::new(pfn_notify, user_data)? };

    m.cbs.lock().unwrap().push(cb);
    Ok(())
}

fn validate_image_format<'a>(
    image_format: *const cl_image_format,
) -> CLResult<(&'a cl_image_format, u8)> {
    // CL_INVALID_IMAGE_FORMAT_DESCRIPTOR ... if image_format is NULL.
    let format = unsafe { image_format.as_ref() }.ok_or(CL_INVALID_IMAGE_FORMAT_DESCRIPTOR)?;
    let pixel_size = format
        .pixel_size()
        .ok_or(CL_INVALID_IMAGE_FORMAT_DESCRIPTOR)?;

    // Depth images with an image channel order of CL_DEPTH_STENCIL can only be created using the
    // clCreateFromGLTexture API
    if format.image_channel_order == CL_DEPTH_STENCIL {
        return Err(CL_INVALID_IMAGE_FORMAT_DESCRIPTOR);
    }

    // special validation
    let valid_combination = match format.image_channel_data_type {
        CL_UNORM_SHORT_565 | CL_UNORM_SHORT_555 | CL_UNORM_INT_101010 => {
            [CL_RGB, CL_RGBx].contains(&format.image_channel_order)
        }
        CL_UNORM_INT_101010_2 => format.image_channel_order == CL_RGBA,
        _ => true,
    };
    if !valid_combination {
        return Err(CL_INVALID_IMAGE_FORMAT_DESCRIPTOR);
    }

    Ok((format, pixel_size))
}

fn validate_image_desc(
    image_desc: *const cl_image_desc,
    host_ptr: *mut ::std::os::raw::c_void,
    elem_size: usize,
    flags: cl_mem_flags,
    devs: &[&Device],
) -> CLResult<(cl_image_desc, Option<Mem>)> {
    // CL_INVALID_IMAGE_DESCRIPTOR if values specified in image_desc are not valid
    const err: cl_int = CL_INVALID_IMAGE_DESCRIPTOR;

    // CL_INVALID_IMAGE_DESCRIPTOR ... if image_desc is NULL.
    let mut desc = *unsafe { image_desc.as_ref() }.ok_or(err)?;

    // image_type describes the image type and must be either CL_MEM_OBJECT_IMAGE1D,
    // CL_MEM_OBJECT_IMAGE1D_BUFFER, CL_MEM_OBJECT_IMAGE1D_ARRAY, CL_MEM_OBJECT_IMAGE2D,
    // CL_MEM_OBJECT_IMAGE2D_ARRAY, or CL_MEM_OBJECT_IMAGE3D.
    if !CL_IMAGE_TYPES.contains(&desc.image_type) {
        return Err(err);
    }

    let (dims, array) = desc.type_info();

    // image_width is the width of the image in pixels. For a 2D image and image array, the image
    // width must be a value ≥ 1 and ≤ CL_DEVICE_IMAGE2D_MAX_WIDTH. For a 3D image, the image width
    // must be a value ≥ 1 and ≤ CL_DEVICE_IMAGE3D_MAX_WIDTH. For a 1D image buffer, the image width
    // must be a value ≥ 1 and ≤ CL_DEVICE_IMAGE_MAX_BUFFER_SIZE. For a 1D image and 1D image array,
    // the image width must be a value ≥ 1 and ≤ CL_DEVICE_IMAGE2D_MAX_WIDTH.
    //
    // image_height is the height of the image in pixels. This is only used if the image is a 2D or
    // 3D image, or a 2D image array. For a 2D image or image array, the image height must be a
    // value ≥ 1 and ≤ CL_DEVICE_IMAGE2D_MAX_HEIGHT. For a 3D image, the image height must be a
    // value ≥ 1 and ≤ CL_DEVICE_IMAGE3D_MAX_HEIGHT.
    //
    // image_depth is the depth of the image in pixels. This is only used if the image is a 3D image
    // and must be a value ≥ 1 and ≤ CL_DEVICE_IMAGE3D_MAX_DEPTH.
    if desc.image_width < 1
        || desc.image_height < 1 && dims >= 2
        || desc.image_depth < 1 && dims >= 3
        || desc.image_array_size < 1 && array
    {
        return Err(err);
    }

    let max_size = if dims == 3 {
        devs.iter().map(|d| d.image_3d_size()).min()
    } else if desc.image_type == CL_MEM_OBJECT_IMAGE1D_BUFFER {
        devs.iter().map(|d| d.image_buffer_max_size_pixels()).min()
    } else {
        devs.iter().map(|d| d.caps.image_2d_size as usize).min()
    }
    .unwrap();
    let max_array = devs.iter().map(|d| d.image_array_size()).min().unwrap();

    // CL_INVALID_IMAGE_SIZE if image dimensions specified in image_desc exceed the maximum image
    // dimensions described in the Device Queries table for all devices in context.
    if desc.image_width > max_size
        || desc.image_height > max_size && dims >= 2
        || desc.image_depth > max_size && dims >= 3
        || desc.image_array_size > max_array && array
    {
        return Err(CL_INVALID_IMAGE_SIZE);
    }

    // num_mip_levels and num_samples must be 0.
    if desc.num_mip_levels != 0 || desc.num_samples != 0 {
        return Err(err);
    }

    // mem_object may refer to a valid buffer or image memory object. mem_object can be a buffer
    // memory object if image_type is CL_MEM_OBJECT_IMAGE1D_BUFFER or CL_MEM_OBJECT_IMAGE2D.
    // mem_object can be an image object if image_type is CL_MEM_OBJECT_IMAGE2D. Otherwise it must
    // be NULL.
    //
    // TODO: cl_khr_image2d_from_buffer is an optional feature
    let p = unsafe { &desc.anon_1.mem_object };
    let parent = if !p.is_null() {
        let p = MemBase::arc_from_raw(*p)?;
        if !match desc.image_type {
            CL_MEM_OBJECT_IMAGE1D_BUFFER => p.is_buffer(),
            CL_MEM_OBJECT_IMAGE2D => {
                (p.is_buffer() && devs.iter().any(|d| d.image2d_from_buffer_supported()))
                    || p.mem_type == CL_MEM_OBJECT_IMAGE2D
            }
            _ => false,
        } {
            return Err(CL_INVALID_OPERATION);
        }

        // CL_INVALID_VALUE if CL_MEM_IMMUTABLE_EXT is not set in flags and mem_object was created
        // with CL_MEM_IMMUTABLE_EXT
        if bit_check(p.flags, CL_MEM_IMMUTABLE_EXT) && !bit_check(flags, CL_MEM_IMMUTABLE_EXT) {
            return Err(CL_INVALID_VALUE);
        }

        Some(p)
    } else {
        None
    };

    // image_row_pitch is the scan-line pitch in bytes. This must be 0 if host_ptr is NULL and can
    // be either 0 or ≥ image_width × size of element in bytes if host_ptr is not NULL. If host_ptr
    // is not NULL and image_row_pitch = 0, image_row_pitch is calculated as image_width × size of
    // element in bytes. If image_row_pitch is not 0, it must be a multiple of the image element
    // size in bytes. For a 2D image created from a buffer, the pitch specified (or computed if
    // pitch specified is 0) must be a multiple of the maximum of the
    // CL_DEVICE_IMAGE_PITCH_ALIGNMENT value for all devices in the context associated with the
    // buffer specified by mem_object that support images.
    //
    // image_slice_pitch is the size in bytes of each 2D slice in the 3D image or the size in bytes
    // of each image in a 1D or 2D image array. This must be 0 if host_ptr is NULL. If host_ptr is
    // not NULL, image_slice_pitch can be either 0 or ≥ image_row_pitch × image_height for a 2D
    // image array or 3D image and can be either 0 or ≥ image_row_pitch for a 1D image array. If
    // host_ptr is not NULL and image_slice_pitch = 0, image_slice_pitch is calculated as
    // image_row_pitch × image_height for a 2D image array or 3D image and image_row_pitch for a 1D
    // image array. If image_slice_pitch is not 0, it must be a multiple of the image_row_pitch.
    let has_buf_parent = parent.as_ref().is_some_and(|p| p.is_buffer());
    if host_ptr.is_null() {
        if (desc.image_row_pitch != 0 || desc.image_slice_pitch != 0) && !has_buf_parent {
            return Err(err);
        }

        if desc.image_row_pitch == 0 {
            desc.image_row_pitch = desc.image_width * elem_size;
        }
        if desc.image_slice_pitch == 0 {
            desc.image_slice_pitch = desc.image_row_pitch * cmp::max(1, desc.image_height);
        }

        if has_buf_parent && desc.image_type != CL_MEM_OBJECT_IMAGE1D_BUFFER {
            let pitch_alignment = devs
                .iter()
                .map(|d| d.image_pitch_alignment())
                .max()
                .unwrap() as usize;
            if desc.image_row_pitch % (pitch_alignment * elem_size) != 0 {
                return Err(err);
            }
        }
    } else {
        if desc.image_row_pitch == 0 {
            desc.image_row_pitch = desc.image_width * elem_size;
        } else if desc.image_row_pitch % elem_size != 0 {
            return Err(err);
        }

        if dims == 3 || array {
            let valid_slice_pitch = desc.image_row_pitch * cmp::max(1, desc.image_height);
            if desc.image_slice_pitch == 0 {
                desc.image_slice_pitch = valid_slice_pitch;
            } else if desc.image_slice_pitch < valid_slice_pitch
                || desc.image_slice_pitch % desc.image_row_pitch != 0
            {
                return Err(err);
            }
        }
    }

    Ok((desc, parent))
}

fn validate_image_bounds(i: &Image, origin: CLVec<usize>, region: CLVec<usize>) -> CLResult<()> {
    let dims = i.image_desc.dims_with_array();
    let bound = region + origin;
    if bound > i.image_desc.size() {
        return Err(CL_INVALID_VALUE);
    }

    // If image is a 2D image object, origin[2] must be 0. If image is a 1D image or 1D image buffer
    // object, origin[1] and origin[2] must be 0. If image is a 1D image array object, origin[2]
    // must be 0.
    if dims < 3 && origin[2] != 0 || dims < 2 && origin[1] != 0 {
        return Err(CL_INVALID_VALUE);
    }

    // If image is a 2D image object, region[2] must be 1. If image is a 1D image or 1D image buffer
    // object, region[1] and region[2] must be 1. If image is a 1D image array object, region[2]
    // must be 1. The values in region cannot be 0.
    if dims < 3 && region[2] != 1 || dims < 2 && region[1] != 1 || region.contains(&0) {
        return Err(CL_INVALID_VALUE);
    }

    Ok(())
}

fn desc_eq_no_buffer(a: &cl_image_desc, b: &cl_image_desc) -> bool {
    a.image_type == b.image_type
        && a.image_width == b.image_width
        && a.image_height == b.image_height
        && a.image_depth == b.image_depth
        && a.image_array_size == b.image_array_size
        && a.image_row_pitch == b.image_row_pitch
        && a.image_slice_pitch == b.image_slice_pitch
        && a.num_mip_levels == b.num_mip_levels
        && a.num_samples == b.num_samples
}

fn validate_buffer(
    desc: &cl_image_desc,
    mut flags: cl_mem_flags,
    format: &cl_image_format,
    host_ptr: *mut ::std::os::raw::c_void,
    elem_size: usize,
) -> CLResult<cl_mem_flags> {
    // CL_INVALID_IMAGE_DESCRIPTOR if values specified in image_desc are not valid
    const err: cl_int = CL_INVALID_IMAGE_DESCRIPTOR;
    let mem_object = unsafe { desc.anon_1.mem_object };

    // mem_object may refer to a valid buffer or image memory object. mem_object can be a buffer
    // memory object if image_type is CL_MEM_OBJECT_IMAGE1D_BUFFER or CL_MEM_OBJECT_IMAGE2D
    // mem_object can be an image object if image_type is CL_MEM_OBJECT_IMAGE2D. Otherwise it must
    // be NULL. The image pixels are taken from the memory objects data store. When the contents of
    // the specified memory objects data store are modified, those changes are reflected in the
    // contents of the image object and vice-versa at corresponding synchronization points.
    if !mem_object.is_null() {
        let mem = MemBase::ref_from_raw(mem_object)?;

        match mem.mem_type {
            CL_MEM_OBJECT_BUFFER => {
                match desc.image_type {
                    // For a 1D image buffer created from a buffer object, the image_width × size of
                    // element in bytes must be ≤ size of the buffer object.
                    CL_MEM_OBJECT_IMAGE1D_BUFFER => {
                        if desc.image_width * elem_size > mem.size {
                            return Err(err);
                        }
                    }
                    // For a 2D image created from a buffer object, the image_row_pitch × image_height
                    // must be ≤ size of the buffer object specified by mem_object.
                    CL_MEM_OBJECT_IMAGE2D => {
                        //TODO
                        //• CL_INVALID_IMAGE_FORMAT_DESCRIPTOR if a 2D image is created from a buffer and the row pitch and base address alignment does not follow the rules described for creating a 2D image from a buffer.
                        if desc.image_row_pitch * desc.image_height > mem.size {
                            return Err(err);
                        }

                        // If the buffer object specified by mem_object was created with
                        // CL_MEM_USE_HOST_PTR, the host_ptr specified to clCreateBuffer or
                        // clCreateBufferWithProperties must be aligned to the maximum of the
                        // CL_DEVICE_IMAGE_BASE_ADDRESS_ALIGNMENT value for all devices in the
                        // context associated with the buffer specified by mem_object that support
                        // images.
                        if mem.flags & CL_MEM_USE_HOST_PTR as cl_mem_flags != 0 {
                            for dev in &mem.context.devs {
                                // CL_DEVICE_IMAGE_BASE_ADDRESS_ALIGNMENT is only relevant for 2D
                                // images created from a buffer object.
                                let addr_alignment = dev.image_base_address_alignment();
                                if addr_alignment == 0 {
                                    return Err(CL_INVALID_OPERATION);
                                } else if !is_aligned_to(host_ptr, addr_alignment as usize) {
                                    return Err(err);
                                }
                            }
                        }
                    }
                    _ => return Err(err),
                }
            }
            // For an image object created from another image object, the values specified in the
            // image descriptor except for mem_object must match the image descriptor information
            // associated with mem_object.
            CL_MEM_OBJECT_IMAGE2D => {
                let image = Image::ref_from_raw(mem_object).unwrap();
                if desc.image_type != mem.mem_type || !desc_eq_no_buffer(desc, &image.image_desc) {
                    return Err(err);
                }

                // CL_INVALID_IMAGE_FORMAT_DESCRIPTOR if a 2D image is created from a 2D image object
                // and the rules described above are not followed.

                // Creating a 2D image object from another 2D image object creates a new 2D image
                // object that shares the image data store with mem_object but views the pixels in the
                //  image with a different image channel order. Restrictions are:
                //
                // The image channel data type specified in image_format must match the image channel
                // data type associated with mem_object.
                if format.image_channel_data_type != image.image_format.image_channel_data_type {
                    return Err(CL_INVALID_IMAGE_FORMAT_DESCRIPTOR);
                }

                // The image channel order specified in image_format must be compatible with the image
                // channel order associated with mem_object. Compatible image channel orders are:
                if format.image_channel_order != image.image_format.image_channel_order {
                    // in image_format | in  mem_object:
                    // CL_sBGRA | CL_BGRA
                    // CL_BGRA  | CL_sBGRA
                    // CL_sRGBA | CL_RGBA
                    // CL_RGBA  | CL_sRGBA
                    // CL_sRGB  | CL_RGB
                    // CL_RGB   | CL_sRGB
                    // CL_sRGBx | CL_RGBx
                    // CL_RGBx  | CL_sRGBx
                    // CL_DEPTH | CL_R
                    match (
                        format.image_channel_order,
                        image.image_format.image_channel_order,
                    ) {
                        (CL_sBGRA, CL_BGRA)
                        | (CL_BGRA, CL_sBGRA)
                        | (CL_sRGBA, CL_RGBA)
                        | (CL_RGBA, CL_sRGBA)
                        | (CL_sRGB, CL_RGB)
                        | (CL_RGB, CL_sRGB)
                        | (CL_sRGBx, CL_RGBx)
                        | (CL_RGBx, CL_sRGBx)
                        | (CL_DEPTH, CL_R) => (),
                        _ => return Err(CL_INVALID_IMAGE_FORMAT_DESCRIPTOR),
                    }
                }
            }
            _ => return Err(err),
        }

        validate_matching_buffer_flags(mem, flags)?;

        flags = inherit_mem_flags(flags, mem);
    // implied by spec
    } else if desc.image_type == CL_MEM_OBJECT_IMAGE1D_BUFFER {
        return Err(err);
    }

    Ok(flags)
}

#[cl_info_entrypoint(clGetImageInfo)]
unsafe impl CLInfo<cl_image_info> for cl_mem {
    fn query(&self, q: cl_image_info, v: CLInfoValue) -> CLResult<CLInfoRes> {
        let mem = Image::ref_from_raw(*self)?;
        match *q {
            CL_IMAGE_ARRAY_SIZE => v.write::<usize>(mem.image_desc.image_array_size),
            CL_IMAGE_BUFFER => v.write::<cl_mem>(unsafe { mem.image_desc.anon_1.buffer }),
            CL_IMAGE_DEPTH => v.write::<usize>(mem.image_desc.image_depth),
            CL_IMAGE_ELEMENT_SIZE => v.write::<usize>(mem.image_elem_size.into()),
            CL_IMAGE_FORMAT => v.write::<cl_image_format>(mem.image_format),
            CL_IMAGE_HEIGHT => v.write::<usize>(mem.image_desc.image_height),
            CL_IMAGE_NUM_MIP_LEVELS => v.write::<cl_uint>(mem.image_desc.num_mip_levels),
            CL_IMAGE_NUM_SAMPLES => v.write::<cl_uint>(mem.image_desc.num_samples),
            CL_IMAGE_ROW_PITCH => v.write::<usize>(mem.image_desc.image_row_pitch),
            CL_IMAGE_SLICE_PITCH => v.write::<usize>(match mem.image_desc.image_type {
                // For a 1D image, 1D image buffer and 2D image object return 0.
                CL_MEM_OBJECT_IMAGE1D | CL_MEM_OBJECT_IMAGE1D_BUFFER | CL_MEM_OBJECT_IMAGE2D => 0,
                _ => mem.image_desc.image_slice_pitch,
            }),
            CL_IMAGE_WIDTH => v.write::<usize>(mem.image_desc.image_width),
            // cl_khr_d3d10_sharing：回建这个对象时给的子资源号。对象不是由
            // clCreateFromD3D10Texture2DKHR/3DKHR 建的、扩展不报时，与 CL_MEM_D3D10_RESOURCE_KHR
            // 同一规则
            // [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
            #[cfg(windows)]
            CL_IMAGE_D3D10_SUBRESOURCE_KHR => {
                let subresource = d3d10_info_object(
                    "clGetImageInfo",
                    "CL_IMAGE_D3D10_SUBRESOURCE_KHR",
                    mem,
                    mem.d3d10_subresource(),
                )?;
                v.write::<cl_uint>(subresource)
            }
            // cl_khr_d3d11_sharing：回建这个对象时给的子资源号。对象不是由
            // clCreateFromD3D11Texture2DKHR/3DKHR 建的、扩展不报时，与 CL_MEM_D3D11_RESOURCE_KHR
            // 同一规则
            // [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
            #[cfg(windows)]
            CL_IMAGE_D3D11_SUBRESOURCE_KHR => {
                let subresource = d3d11_info_object(
                    "clGetImageInfo",
                    "CL_IMAGE_D3D11_SUBRESOURCE_KHR",
                    mem,
                    mem.d3d11_subresource(),
                )?;
                v.write::<cl_uint>(subresource)
            }
            // cl_khr_dx9_media_sharing：回建这个对象时给的平面号
            // [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
            #[cfg(windows)]
            CL_IMAGE_DX9_MEDIA_PLANE_KHR => {
                let plane = d3d9_info_object(
                    "clGetImageInfo",
                    "CL_IMAGE_DX9_MEDIA_PLANE_KHR",
                    mem,
                    mem.d3d9_plane(),
                )?;
                v.write::<cl_uint>(plane)
            }
            _ => Err(CL_INVALID_VALUE),
        }
    }
}

#[cl_entrypoint(clCreateImageWithProperties)]
fn create_image_with_properties(
    context: cl_context,
    properties: *const cl_mem_properties,
    mut flags: cl_mem_flags,
    image_format: *const cl_image_format,
    image_desc: *const cl_image_desc,
    host_ptr: *mut ::std::os::raw::c_void,
) -> CLResult<cl_mem> {
    let c = Context::arc_from_raw(context)?;

    // CL_INVALID_OPERATION if there are no devices in context that support images (i.e.
    // CL_DEVICE_IMAGE_SUPPORT specified in the Device Queries table is CL_FALSE).
    c.devs
        .iter()
        .find(|d| d.caps.has_images)
        .ok_or(CL_INVALID_OPERATION)?;

    // 外部内存判行距用的应用原值：validate_image_desc 在 host_ptr 为空时会把行距与层距
    // 按宽高补齐，补过的值再判会把"应用传 0"误判成"应用带了行距"，所以在这里先取出
    let ext_app_pitch = unsafe { image_desc.as_ref() }
        .map(|d| (d.image_row_pitch, d.image_slice_pitch))
        .unwrap_or((0, 0));

    let (format, elem_size) = validate_image_format(image_format)?;
    let (desc, parent) =
        validate_image_desc(image_desc, host_ptr, elem_size.into(), flags, &c.devs)?;

    // validate host_ptr before merging flags
    validate_host_ptr(host_ptr, flags)?;

    flags = validate_buffer(&desc, flags, format, host_ptr, elem_size.into())?;

    // For all image types except CL_MEM_OBJECT_IMAGE1D_BUFFER, if the value specified for flags is 0, the
    // default is used which is CL_MEM_READ_WRITE.
    if flags == 0 && desc.image_type != CL_MEM_OBJECT_IMAGE1D_BUFFER {
        flags = CL_MEM_READ_WRITE.into();
    }

    validate_mem_flags_create(
        flags,
        if parent.is_some() {
            MemFlagValidationType::SubAlloc
        } else {
            MemFlagValidationType::Plain
        },
    )?;

    let filtered_flags = filter_image_access_flags(flags);
    // CL_IMAGE_FORMAT_NOT_SUPPORTED if there are no devices in context that support image_format.
    c.devs
        .iter()
        .filter_map(|d| d.formats.get(format))
        .filter_map(|f| f.get(&desc.image_type))
        .find(|f| *f & filtered_flags == filtered_flags)
        .ok_or(CL_IMAGE_FORMAT_NOT_SUPPORTED)?;

    // CL_INVALID_PROPERTY [...] if the same property name is specified more than once.
    let props = parse_mem_properties(properties)?;

    // CL_INVALID_PROPERTY if a property name in properties is not a supported property name, if
    // the value specified for a supported property name is not valid, or if the same property name
    // is specified more than once.
    for (key, vals) in props.iter() {
        match u32::try_from(key).or(Err(CL_INVALID_PROPERTY))? {
            // 设备列表：设备由导入的判定核，这里只要求不是空的
            #[cfg(windows)]
            CL_MEM_DEVICE_HANDLE_LIST_KHR => {
                if vals.is_empty() {
                    ext_mem_reject(
                        "clCreateImageWithProperties",
                        "CL_MEM_DEVICE_HANDLE_LIST_KHR",
                        0,
                        "device list is empty",
                    );
                    return Err(CL_INVALID_DEVICE);
                }
            }
            // 句柄类型做键：值是一个 NT 句柄
            #[cfg(windows)]
            CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR => {
                if vals.len() != 1 {
                    ext_mem_reject(
                        "clCreateImageWithProperties",
                        "handle count",
                        vals.len() as i64,
                        "the handle type property takes exactly one handle",
                    );
                    return Err(CL_INVALID_VALUE);
                }
            }
            // 其它外部内存句柄类型：同样不做导入，原因由判定核给
            #[cfg(windows)]
            CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KMT_KHR
            | CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_NAME_KHR
            | CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_FD_KHR
            | CL_EXTERNAL_MEMORY_HANDLE_DMA_BUF_KHR => {
                let status = unsafe { rusticl_ext_mem_win32_check_handle_type(key) };
                ext_mem_reject(
                    "clCreateImageWithProperties",
                    "handle type",
                    key as i64,
                    ext_mem_status_name(status),
                );
                return Err(CL_INVALID_PROPERTY);
            }
            // we don't support any other properties
            _ => return Err(CL_INVALID_PROPERTY),
        }
    }

    // 导入的对象不接主机指针：纹理的布局由外部句柄那一侧定
    #[cfg(windows)]
    if !host_ptr.is_null() && imports_external_handle(&props) {
        ext_mem_reject(
            "clCreateImageWithProperties",
            "host_ptr",
            host_ptr as i64,
            "host pointer is given for an imported allocation",
        );
        return Err(CL_INVALID_VALUE);
    }

    Ok(MemBase::new_image(
        c,
        parent,
        flags,
        format,
        desc,
        elem_size,
        host_ptr,
        props,
        None,
        ext_app_pitch,
        0,
    )?
    .into_cl())
}

#[cl_entrypoint(clCreateImage)]
fn create_image(
    context: cl_context,
    flags: cl_mem_flags,
    image_format: *const cl_image_format,
    image_desc: *const cl_image_desc,
    host_ptr: *mut ::std::os::raw::c_void,
) -> CLResult<cl_mem> {
    create_image_with_properties(
        context,
        ptr::null(),
        flags,
        image_format,
        image_desc,
        host_ptr,
    )
}

#[cl_entrypoint(clCreateImage2D)]
fn create_image_2d(
    context: cl_context,
    flags: cl_mem_flags,
    image_format: *const cl_image_format,
    image_width: usize,
    image_height: usize,
    image_row_pitch: usize,
    host_ptr: *mut ::std::os::raw::c_void,
) -> CLResult<cl_mem> {
    let image_desc = cl_image_desc {
        image_type: CL_MEM_OBJECT_IMAGE2D,
        image_width: image_width,
        image_height: image_height,
        image_row_pitch: image_row_pitch,
        ..Default::default()
    };

    create_image(context, flags, image_format, &image_desc, host_ptr)
}

#[cl_entrypoint(clCreateImage3D)]
fn create_image_3d(
    context: cl_context,
    flags: cl_mem_flags,
    image_format: *const cl_image_format,
    image_width: usize,
    image_height: usize,
    image_depth: usize,
    image_row_pitch: usize,
    image_slice_pitch: usize,
    host_ptr: *mut ::std::os::raw::c_void,
) -> CLResult<cl_mem> {
    let image_desc = cl_image_desc {
        image_type: CL_MEM_OBJECT_IMAGE3D,
        image_width: image_width,
        image_height: image_height,
        image_depth: image_depth,
        image_row_pitch: image_row_pitch,
        image_slice_pitch: image_slice_pitch,
        ..Default::default()
    };

    create_image(context, flags, image_format, &image_desc, host_ptr)
}

// ---- cl_khr_d3d11_sharing：由 D3D11 的资源建内存对象 -------------------------
//
// 三个入口只在 Windows 上、扩展报出时（RUSTICL_FEATURES=d3d11=0 关）经
// clGetExtensionFunctionAddress 给出（见 api/icd.rs）。规范要求收任意不带共享标志的缓冲、
// 二维纹理（任意 mip 与 array 子资源）与三维纹理（任意 mip），只许拒绝 IMMUTABLE、带多重采样的
// 二维纹理、表外格式或设备不支持的 CL 格式、重复建对象与设备不对
// [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]。
// 按资源选路（rusticl_d3d11.h 的"资源走哪条路"一节）：
//   - 零拷贝：带 NT 共享标志的单子资源二维纹理，取 NT 共享句柄后走外部内存的导入路径，与
//     clCreateImageWithProperties 带 CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR 相同（原有做法）。
//   - GPU 影子（缺省，RUSTICL_D3D11_GPU_SHADOW=0 时关）：零拷贝打不开的二维纹理建一张 NT 共享的单子
//     资源影子纹理，按同一条导入路径导入；无法创建或导入失败时退到 CPU 暂存。
//   - CPU 暂存：缓冲、三维纹理，以及关掉 GPU 影子或影子无法创建/导入失败的二维纹理。CL 对象是普通的缓冲或图像。
// 拷贝在 acquire 与 release 里做，见下一节。

// 三个建对象入口的 flags 检查：与导入的外部内存同一套规则（不收主机指针类标志、读写权限
// 至多一个）。不通过时写一行原因，取值为 flags 的原值
#[cfg(windows)]
fn d3d11_validate_flags(object: &str, flags: cl_mem_flags) -> CLResult<()> {
    validate_mem_flags_create(flags, MemFlagValidationType::Imported).inspect_err(|_| {
        ext_mem_reject(
            object,
            "flags",
            flags as i64,
            "flags are not valid for a memory object created from a D3D11 resource",
        )
    })
}

// CL_MEM_D3D11_RESOURCE_KHR 与 CL_IMAGE_D3D11_SUBRESOURCE_KHR 两项查询共用：扩展不报时这两项
// 不是支持的查询项，返回 CL_INVALID_VALUE；对象不是由 clCreateFromD3D11* 建的，回
// CL_INVALID_D3D11_RESOURCE_KHR。两种拒绝都写对象、查询项与原因
#[cfg(windows)]
fn d3d11_info_object<T>(
    object: &str,
    param: &str,
    mem: &MemBase,
    value: Option<T>,
) -> CLResult<T> {
    if !crate::core::platform::Platform::features().d3d11 {
        ext_mem_reject(
            object,
            param,
            mem as *const MemBase as usize as i64,
            "cl_khr_d3d11_sharing is not enabled (RUSTICL_FEATURES=d3d11=0 turns it off)",
        );
        return Err(CL_INVALID_VALUE);
    }

    value.ok_or_else(|| {
        ext_mem_reject(
            object,
            param,
            mem as *const MemBase as usize as i64,
            "memory object was not created from a D3D11 resource",
        );
        CL_INVALID_D3D11_RESOURCE_KHR
    })
}

// 三个建对象入口共用：上下文没带 D3D11 设备时，资源不可能来自"建上下文用的那台 D3D11
// 设备"，按 CL_INVALID_D3D11_RESOURCE_KHR 拒绝并写原因
#[cfg(windows)]
fn d3d11_context_device(object: &str, c: &Context) -> CLResult<()> {
    if c.d3d11_device.is_some() {
        return Ok(());
    }

    ext_mem_reject(
        object,
        "CL_CONTEXT_D3D11_DEVICE_KHR",
        0,
        "the context was not created with a D3D11 device, so the resource is not from its D3D11 device",
    );
    Err(CL_INVALID_D3D11_RESOURCE_KHR)
}

// 设备要支持这个 OpenCL 图像格式（按图像类型）。new_image 里 to_pipe_format 返回 None 会直接
// 中止，所以先在设备报的格式表里筛一遍。不支持时与表外格式同一错误码
// CL_INVALID_IMAGE_FORMAT_DESCRIPTOR
// [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
#[cfg(windows)]
fn d3d11_check_image_format(
    object: &str,
    c: &Context,
    flags: cl_mem_flags,
    format: &cl_image_format,
    image_type: cl_mem_object_type,
) -> CLResult<u8> {
    let filtered_flags = filter_image_access_flags(flags);
    let supported = c
        .devs
        .iter()
        .filter_map(|d| d.formats.get(format))
        .filter_map(|f| f.get(&image_type))
        .any(|f| *f & filtered_flags == filtered_flags);
    if !supported {
        ext_mem_reject(
            object,
            "OpenCL image format",
            format.image_channel_order as i64,
            "no device in the context supports the OpenCL image format of this DXGI format",
        );
        return Err(CL_INVALID_IMAGE_FORMAT_DESCRIPTOR);
    }

    format.pixel_size().ok_or_else(|| {
        ext_mem_reject(
            object,
            "OpenCL image format",
            format.image_channel_data_type as i64,
            "OpenCL image format has no pixel size",
        );
        CL_INVALID_IMAGE_FORMAT_DESCRIPTOR
    })
}

// 零拷贝与 GPU 影子共用：NT 句柄按外部内存的属性表交给导入路径，建线性二维图像。宽高取自
// 子资源。资源在设备上的行距与大小由 gallium 打开分配时从建侧的私有数据取，映射与读写时经
// texture_map 的传输对象生效。desc 里的行距与层距是主机一侧的紧排布局（映射返回给应用的行距、
// 影子缓冲的大小），不经 validate_image_desc，所以在这里补上
#[cfg(windows)]
fn d3d11_import_image(
    c: Arc<Context>,
    flags: cl_mem_flags,
    format: &cl_image_format,
    geom: &d3d11::SubresourceGeom,
    elem_size: u8,
    handle: &d3d11::SharedHandle,
    d3d_mem: D3DShare,
) -> CLResult<Arc<Image>> {
    let mut raw_props: [cl_mem_properties; 3] = [
        CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR as cl_mem_properties,
        handle.get() as cl_mem_properties,
        0,
    ];
    let props = parse_mem_properties(raw_props.as_mut_ptr())?;

    let mut image_desc = cl_image_desc {
        image_type: CL_MEM_OBJECT_IMAGE2D,
        image_width: geom.width as usize,
        image_height: geom.height as usize,
        ..Default::default()
    };
    image_desc.set_packed_pitches(elem_size.into());
    // 外部内存的形状判定要的是"应用给的行距与层距"：这条入口的应用不给，按 0 判
    let ext_app_pitch = (0, 0);

    MemBase::new_image(
        c,
        None,
        flags,
        format,
        image_desc,
        elem_size,
        ptr::null_mut(),
        props,
        Some(d3d_mem),
        ext_app_pitch,
        0,
    )
}

// CPU 暂存：普通的 rusticl 缓冲或图像（二维或三维，子资源的宽高深），挂上 STAGING 一侧
#[cfg(windows)]
fn d3d11_cpu_object(
    object: &str,
    c: Arc<Context>,
    flags: cl_mem_flags,
    resource: *mut c_void,
    subresource: cl_uint,
    info: &d3d11::ResourceInfo,
    geom: &d3d11::SubresourceGeom,
    image: Option<(cl_image_format, u8)>,
    mut d3d_mem: D3DShare,
) -> CLResult<cl_mem> {
    let Some(device) = c.d3d11_device.as_ref() else {
        return Err(CL_INVALID_D3D11_RESOURCE_KHR);
    };
    let pixel = image.map_or(1, |(_, elem_size)| elem_size as usize);
    let shadow = d3d11::Shadow::cpu(
        object,
        device,
        resource,
        subresource,
        info,
        geom,
        pixel,
        flags,
    )?;
    d3d_mem.set_d3d11_shadow(Arc::new(shadow));

    match image {
        None => Ok(MemBase::new_buffer_d3d(
            c,
            flags,
            geom.width as usize,
            ptr::null_mut(),
            MultiValProperties::default(),
            Some(d3d_mem),
        )?
        .into_cl()),
        Some((format, elem_size)) => {
            let three_d = info.dimension == d3d11::DIMENSION_TEXTURE3D;
            let mut image_desc = cl_image_desc {
                image_type: if three_d {
                    CL_MEM_OBJECT_IMAGE3D
                } else {
                    CL_MEM_OBJECT_IMAGE2D
                },
                image_width: geom.width as usize,
                image_height: geom.height as usize,
                image_depth: if three_d { geom.depth as usize } else { 0 },
                ..Default::default()
            };
            image_desc.set_packed_pitches(elem_size.into());
            Ok(MemBase::new_image(
                c,
                None,
                flags,
                &format,
                image_desc,
                elem_size,
                ptr::null_mut(),
                MultiValProperties::default(),
                Some(d3d_mem),
                (0, 0),
                0,
            )?
            .into_cl())
        }
    }
}

// 同一张资源的同一个子资源已建过对象时返回 CL_INVALID_D3D11_RESOURCE_KHR，不限于本上下文
// [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]；
// CTS 的 d3d11 用例在同一上下文里对同一子资源建第二次，期望的也是这个码
// [参考: OpenCL-CTS 的 d3d11/misc.cpp]。
// 登记放在取共享句柄、建影子与暂存之前，第二次建不再另建一份；之后哪一步失败，登记与资源
// 引用随 D3DShare 一起去掉
#[cfg(windows)]
fn d3d11_register(object: &str, resource: *mut c_void, subresource: cl_uint) -> CLResult<D3DShare> {
    D3DShare::from_d3d11(resource as usize, subresource).ok_or_else(|| {
        let reason = "an OpenCL memory object was already created from this subresource";
        ext_mem_reject(object, "d3d11_resource", resource as i64, reason);
        ext_mem_reject(object, "subresource", subresource as i64, reason);
        CL_INVALID_D3D11_RESOURCE_KHR
    })
}

// 三个建对象入口共用。entry 是 d3d11::ENTRY_*；缓冲的子资源号恒为 0
#[cfg(windows)]
fn create_from_d3d11(
    object: &'static str,
    context: cl_context,
    mut flags: cl_mem_flags,
    resource: *mut c_void,
    subresource: cl_uint,
    entry: u32,
) -> CLResult<cl_mem> {
    d3d11::feature_gate(object)?;
    let c = Context::arc_from_raw(context)?;
    let is_image = entry != d3d11::ENTRY_BUFFER;

    // 上下文要按 CL_CONTEXT_D3D11_DEVICE_KHR 建。规范把"上下文不是按建资源的那台 D3D11
    // 设备建的"归到 CL_INVALID_D3D11_RESOURCE_KHR，CL_INVALID_CONTEXT 只用于上下文本身无效
    // [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]；
    // 没带 D3D11 设备的上下文同属这一条。放在资源检查之前，这样同一张已导入的资源不会先被
    // 资源检查或共享句柄那几步碰到
    d3d11_context_device(object, &c)?;

    // CL_INVALID_OPERATION if there are no devices in context that support images
    if is_image && c.devs.iter().all(|d| !d.caps.has_images) {
        ext_mem_reject(
            object,
            "devices",
            0,
            "no device in the context supports images (caps.has_images)",
        );
        return Err(CL_INVALID_OPERATION);
    }

    // 资源描述：维度、用法、MiscFlags、DXGI 格式与形状。空指针与非 D3D11 资源在这一步拒绝
    let info = d3d11::resource_desc(object, resource)?;

    // 维度要与入口相符。维度先判，下面的子资源上限按这种资源算
    d3d11::check_dimension(object, entry, info.dimension)?;
    // 子资源号不是有效下标时返回 CL_INVALID_VALUE。缓冲没有子资源号
    if is_image {
        d3d11::check_subresource(object, subresource, &info)?;
    }
    // 资源要由上下文的 D3D11 设备建。上面已判过上下文带设备
    if let Some(device) = &c.d3d11_device {
        d3d11::check_resource_device(object, resource, device)?;
    }
    // 规范只拒 IMMUTABLE 与多重采样；共享标志、mip 与 array 层数不判
    d3d11::check_usage(object, info.usage)?;
    d3d11::check_samples(object, info.sample_count)?;

    // 格式按对照表换，表外的拒绝。日志写 DXGI_FORMAT 的数值
    let format = if is_image {
        Some(d3d11::cl_format(object, info.dxgi_format)?)
    } else {
        None
    };

    // CL_INVALID_VALUE if values specified in flags are not valid。0 与读写同义
    if flags == 0 {
        flags = CL_MEM_READ_WRITE.into();
    }
    // 不收带主机指针的三个标志：存储由资源或本实现建，不归应用
    d3d11_validate_flags(object, flags)?;

    let image_type = if entry == d3d11::ENTRY_TEXTURE3D {
        CL_MEM_OBJECT_IMAGE3D
    } else {
        CL_MEM_OBJECT_IMAGE2D
    };
    let image = match &format {
        Some(format) => Some((
            *format,
            d3d11_check_image_format(object, &c, flags, format, image_type)?,
        )),
        None => None,
    };

    let sub = if is_image { subresource } else { 0 };
    let geom = d3d11::decode_subresource(object, &info, sub)?;
    let d3d_mem = d3d11_register(object, resource, sub)?;
    let (route, why) = d3d11::route(&info);

    match route {
        d3d11::Route::ZeroCopy => {
            let (format, elem_size) = image.ok_or(CL_INVALID_D3D11_RESOURCE_KHR)?;
            // 取共享句柄。失败时日志里带 HRESULT
            let handle = d3d11::shared_handle(object, resource)?;
            let mem = d3d11_import_image(c, flags, &format, &geom, elem_size, &handle, d3d_mem)?;
            d3d11::log_route(object, route, why);
            Ok(mem.into_cl())
        }
        d3d11::Route::GpuShadow => {
            let (format, elem_size) = image.ok_or(CL_INVALID_D3D11_RESOURCE_KHR)?;
            let device = c
                .d3d11_device
                .as_ref()
                .ok_or(CL_INVALID_D3D11_RESOURCE_KHR)?;
            // 影子无法创建（运行时拒了格式，例如 D3D11.1 扩展共享表里没有的 RG 双通道格式）或
            // 导入失败时退到 CPU 暂存：慢，但结果对
            let fallback = match d3d11::Shadow::gpu(
                device,
                resource,
                subresource,
                &info,
                &geom,
                elem_size as usize,
                flags,
            ) {
                Ok((shadow, handle)) => {
                    let mut d3d_mem = d3d_mem;
                    d3d_mem.set_d3d11_shadow(Arc::new(shadow));
                    match d3d11_import_image(c.clone(), flags, &format, &geom, elem_size, &handle, d3d_mem) {
                        Ok(mem) => {
                            d3d11::log_route(object, route, why);
                            return Ok(mem.into_cl());
                        }
                        // 导入失败时 d3d_mem 已随失败的对象放掉，登记也去掉了，退回时重登记
                        Err(err) => format!(
                            "falling back from the gpu shadow: CL import of the shadow texture failed with {err}, DXGI format {}",
                            info.dxgi_format
                        ),
                    }
                }
                Err((reason, hresult)) => {
                    drop(d3d_mem);
                    format!(
                        "falling back from the gpu shadow: {reason} (hresult=0x{hresult:08x}), DXGI format {}",
                        info.dxgi_format
                    )
                }
            };
            let d3d_mem = d3d11_register(object, resource, sub)?;
            let mem = d3d11_cpu_object(
                object, c, flags, resource, sub, &info, &geom, image, d3d_mem,
            )?;
            d3d11::log_route(object, d3d11::Route::CpuStaging, &fallback);
            Ok(mem)
        }
        d3d11::Route::CpuStaging => {
            let mem = d3d11_cpu_object(
                object, c, flags, resource, sub, &info, &geom, image, d3d_mem,
            )?;
            d3d11::log_route(object, route, why);
            Ok(mem)
        }
    }
}

#[cfg(windows)]
#[cl_entrypoint(clCreateFromD3D11Texture2DKHR)]
fn create_from_d3d11_texture_2d(
    context: cl_context,
    flags: cl_mem_flags,
    resource: *mut ID3D11Texture2D,
    subresource: cl_uint,
) -> CLResult<cl_mem> {
    // 入口的参数类型照 cl_d3d11.h 写，分派表按它核对签名；判定函数都按 COM 对象指针收
    create_from_d3d11(
        "clCreateFromD3D11Texture2DKHR",
        context,
        flags,
        resource.cast::<c_void>(),
        subresource,
        d3d11::ENTRY_TEXTURE2D,
    )
}

#[cfg(windows)]
#[cl_entrypoint(clCreateFromD3D11BufferKHR)]
fn create_from_d3d11_buffer(
    context: cl_context,
    flags: cl_mem_flags,
    resource: *mut ID3D11Buffer,
) -> CLResult<cl_mem> {
    create_from_d3d11(
        "clCreateFromD3D11BufferKHR",
        context,
        flags,
        resource.cast::<c_void>(),
        0,
        d3d11::ENTRY_BUFFER,
    )
}

#[cfg(windows)]
#[cl_entrypoint(clCreateFromD3D11Texture3DKHR)]
fn create_from_d3d11_texture_3d(
    context: cl_context,
    flags: cl_mem_flags,
    resource: *mut ID3D11Texture3D,
    subresource: cl_uint,
) -> CLResult<cl_mem> {
    create_from_d3d11(
        "clCreateFromD3D11Texture3DKHR",
        context,
        flags,
        resource.cast::<c_void>(),
        subresource,
        d3d11::ENTRY_TEXTURE3D,
    )
}

// ---- cl_khr_d3d11_sharing：acquire 与 release -------------------------------------
//
// 两个入口的要求相同：个数与对象表一致、对象有效、上下文按 D3D11 设备建、同上下文、按 D3D11
// 的共享纹理建的对象，且记账对得上（重复 acquire 与未 acquire 就 release 在 cl_d3d11.h 里各有
// 一个专用错误码）。0 个对象且对象表为空时不做任何事、回成功
// [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]。
// 同步按上下文选定的那条路做，见 core/d3d11.rs 的 SyncPath。

// D3D11 与外部内存两组 acquire、release 共用：个数与对象表要一致（rusticl_ext_mem_win32.h 的
// rusticl_ext_mem_win32_check_object_list），不一致返回 CL_INVALID_VALUE；表里的对象都要有效，
// 否则返回 CL_INVALID_MEM_OBJECT。0 个且表为空时回空表，由调用方只排一条空命令
#[cfg(windows)]
fn interop_object_vec(
    object: &str,
    num_objects: cl_uint,
    mem_objects: *const cl_mem,
) -> CLResult<Vec<Mem>> {
    // SAFETY: 纯函数，只看一个整数与一个布尔
    let status = unsafe {
        rusticl_ext_mem_win32_check_object_list(num_objects.into(), mem_objects.is_null().into())
    };
    if status != RUSTICL_EXT_MEM_WIN32_OK {
        ext_mem_reject(
            object,
            "num_objects",
            num_objects as i64,
            ext_mem_status_name(status),
        );
        // SAFETY: 纯函数，只看一个整数
        return Err(unsafe { rusticl_ext_mem_win32_acquire_error(status) });
    }

    match MemBase::arcs_from_arr(mem_objects, num_objects) {
        Ok(objs) => Ok(objs),
        Err(err) => {
            ext_mem_reject(
                object,
                "mem_objects",
                mem_objects as usize as i64,
                "the memory object array holds a value which is not a memory object",
            );
            Err(err)
        }
    }
}

// 上下文、同一上下文与记账：两个入口共用
#[cfg(windows)]
fn check_d3d11_objects(
    q: &Arc<Queue>,
    object: &str,
    objs: &[Mem],
    acquire: bool,
) -> CLResult<()> {
    // 队列的上下文不是按 D3D11 设备建的：CL_INVALID_CONTEXT
    // [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]。
    // 先于对象检查：这样的上下文里没有 D3D11 对象，再判对象只会得到不指向原因的
    // CL_INVALID_MEM_OBJECT
    if q.context.d3d11_device.is_none() {
        ext_mem_reject(
            object,
            "CL_CONTEXT_D3D11_DEVICE_KHR",
            0,
            "the context of the command queue was not created with a D3D11 device",
        );
        return Err(CL_INVALID_CONTEXT);
    }

    // 对象与队列不在同一个上下文：规范的错误表没有这一条，照 OpenCL 对象与队列上下文不符时
    // 的通常做法返回 CL_INVALID_CONTEXT
    if let Some(obj) = objs
        .iter()
        .find(|obj| !Arc::ptr_eq(&obj.context, &q.context))
    {
        ext_mem_reject(
            object,
            "memory object",
            &**obj as *const MemBase as usize as i64,
            "memory object is not from the context of the command queue",
        );
        return Err(CL_INVALID_CONTEXT);
    }

    // 记账：同一个对象不能在表里出现两次，acquire 与 release 要轮着来
    let mut seen = HashSet::new();
    for obj in objs {
        let duplicate = !seen.insert(&**obj as *const MemBase as usize);
        d3d11::check_state(object, obj, duplicate, acquire)?;
    }

    Ok(())
}

// acquire 与 release 成功入队后的一行：首个对象、对象数、同步路径与结果。上板按这一行
// 判读取得与释放；拒绝不写成功行，原因另有拒绝日志。对象一栏与拒绝行同一取法
#[cfg(windows)]
fn log_interop_result(object: &str, objs: &[Mem], path: d3d11::SyncPath) {
    eprintln!(
        "rusticl: cl_khr_d3d11_sharing: {}: memory object = {} count = {} sync path = {} result = CL_SUCCESS",
        object,
        &*objs[0] as *const MemBase as usize,
        objs.len(),
        path.name(),
    );
}

// GL 的 acquire 与 release 成功入队后的一行：扩展名换成 cl_khr_gl_sharing，同步路径是
// `gl sync`（导出得到 GLsync 并在应用线程上等完）或 `none`（没有当前上下文，或 release）。
#[cfg(windows)]
fn log_interop_result_gl(object: &str, first: Option<usize>, count: usize, waited_gl_sync: bool) {
    let Some(first) = first else {
        return;
    };
    eprintln!(
        "rusticl: cl_khr_gl_sharing: {}: memory object = {} count = {} sync path = {} result = CL_SUCCESS",
        object,
        first,
        count,
        if waited_gl_sync { "gl sync" } else { "none" },
    );
}

// 拷贝式对象（GPU 影子与 CPU 暂存）：对象表里挂着拷贝状态的那些，连同 CL 一侧的对象。零拷贝
// 的对象不在里面
#[cfg(windows)]
fn d3d11_shadows(objs: &[Mem]) -> Vec<(d3d11::ClObject, Arc<d3d11::Shadow>)> {
    objs.iter()
        .filter_map(|obj| {
            obj.d3d11_shadow()
                .map(|shadow| (d3d11::ClObject::of(obj), shadow.clone()))
        })
        .collect()
}

// 只留 CPU 暂存的那些：它们的 CL 一侧读写排在 acquire 或 release 这条命令里
#[cfg(windows)]
fn d3d11_cpu_shadows(
    shadows: &[(d3d11::ClObject, Arc<d3d11::Shadow>)],
) -> Vec<(d3d11::ClObject, Arc<d3d11::Shadow>)> {
    shadows
        .iter()
        .filter(|(_, shadow)| shadow.route() == d3d11::Route::CpuStaging)
        .cloned()
        .collect()
}

// 在一把 InteropLock 里把表里的对象依次拷入（acquire）
#[cfg(windows)]
fn d3d11_copy_in_all(
    lock: &d3d11::InteropLock,
    object: &str,
    shadows: &[(d3d11::ClObject, Arc<d3d11::Shadow>)],
) -> CLResult<()> {
    for (_, shadow) in shadows {
        lock.copy_in(object, shadow)?;
    }
    Ok(())
}

// 在一把 InteropLock 里把表里的对象依次拷回（release）。prior_work_done 是入口这次等本队列
// 此前提交的工作等到没有、成功没有：GPU 影子没有主机读回，它的拷回就靠这一条（判据见
// rusticl_d3d11.h 的 rusticl_d3d11_cl_content_ready）
#[cfg(windows)]
fn d3d11_copy_out_all(
    lock: &d3d11::InteropLock,
    object: &str,
    shadows: &[(d3d11::ClObject, Arc<d3d11::Shadow>)],
    prior_work_done: bool,
) -> CLResult<()> {
    for (_, shadow) in shadows {
        lock.copy_out(object, shadow, prior_work_done)?;
    }
    Ok(())
}

// ---- 三种 D3D 互操作的 acquire 与 release 共用：读回与入口等待 --------------------
//
// 拷入、拷回要用应用的 D3D 设备，只能在应用调用 acquire 或 release 的线程上、入口返回之前
// 做；入口在那条线程上只能等"本队列此前提交的工作"，等待表由队列消化（等它等于自己等自己，
// 见 rusticl_d3d_wait.h 的文件头）。三个 API 的做法一样，只有命令类型与对象种类不同。

/// 读回那条内部命令：拷贝式对象的 CL 内容读进主机缓冲。排在本命令之前，只依赖本队列此前
/// 提交的工作（deps 取那一项），不依赖本次调用的等待表；入口等的是它
#[cfg(windows)]
fn d3d_read_back(q: &Arc<Queue>, cmd_type: cl_command_type, work: EventSig) -> Arc<Event> {
    let read_back = Event::new(q, cmd_type, q.last_event().into_iter().collect(), work);
    q.queue(Arc::clone(&read_back));
    read_back
}

/// 入口这一次在应用线程上等什么：纯判定在 rusticl_d3d_wait.h（三种 D3D 互操作共用一份）
#[cfg(windows)]
fn d3d_entry_wait(
    path: u32,
    copy_back: bool,
    d3d_side_ordered: bool,
    wait_list_user_events: u32,
) -> u32 {
    // SAFETY: C 侧只看三个布尔与两个整数，返回一个编号
    unsafe { rusticl_d3d_entry_wait(path, copy_back, d3d_side_ordered, wait_list_user_events) }
}

/// 入口不等等待表时写一行原因：同一原因只写第一次、之后计数
#[cfg(windows)]
fn d3d_log_wait_list_skip(object: &str, wait_list_user_events: u32) {
    ext_mem_reject(
        object,
        "event wait list",
        wait_list_user_events as i64,
        // SAFETY: C 侧回的是静态的英文串，以 0 结尾
        unsafe { d3d_share::reason_text(rusticl_d3d_wait_list_skip_reason()) }
            .unwrap_or("the entry does not wait for the wait list"),
    );
}

#[cfg(windows)]
#[cl_entrypoint(clEnqueueAcquireD3D11ObjectsKHR)]
fn enqueue_acquire_d3d11_objects(
    command_queue: cl_command_queue,
    num_objects: cl_uint,
    mem_objects: *const cl_mem,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let object = "clEnqueueAcquireD3D11ObjectsKHR";
    d3d11::feature_gate(object)?;
    let q = Queue::arc_from_raw(command_queue)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;
    let objs = interop_object_vec(object, num_objects, mem_objects)?;

    // 0 个对象且对象表为空：不同步、不改状态，回成功。应用要了事件时照样给一个：排一条空
    // 命令，等列表里的事件做完后完成
    if objs.is_empty() {
        return create_and_queue(
            q,
            CL_COMMAND_ACQUIRE_D3D11_OBJECTS_KHR,
            evs,
            event,
            false,
            Box::new(|_, _| Ok(())),
        );
    }

    check_d3d11_objects(&q, object, &objs, true)?;

    // 同步状态：第一次 acquire 时选路并建一次，之后复用
    let interop = q.context.d3d11_interop()?;

    // 拷贝式对象：D3D11 一侧的拷入在本线程上持锁排进立即上下文，排在下面的 Signal 或事件
    // 查询之前，CL 一侧等到的点覆盖拷贝；CPU 暂存的对象在这条命令执行时把主机缓冲写进 CL
    // 对象，按队列顺序排在此后的内核之前
    let shadows = d3d11_shadows(&objs);
    let cpu = d3d11_cpu_shadows(&shadows);
    let write_cpu = move |ctx: &QueueContext| -> CLResult<()> {
        for (cl, shadow) in &cpu {
            shadow.write_cl(cl, ctx)?;
        }
        Ok(())
    };

    let work: EventSig = match interop.path() {
        // 应用自己同步它自己的 D3D11 工作；实现插入的拷入仍要等它做完（GPU 影子排了拷贝就用
        // 事件查询等；CPU 暂存的下载在 Map 里已等完）
        d3d11::SyncPath::UserSync => {
            if !shadows.is_empty() {
                let lock = interop.lock();
                d3d11_copy_in_all(&lock, object, &shadows)?;
                if shadows
                    .iter()
                    .any(|(_, shadow)| shadow.route() == d3d11::Route::GpuShadow)
                {
                    lock.drain(object)?;
                }
            }
            Box::new(move |_, ctx| write_cpu(&**ctx))
        }
        // 共享栅栏：D3D11 一侧先把 acquire 栅栏推到这一点（该点排在此前提交的 D3D11 命令
        // 之后，含此前 release 排进的 Wait），CL 的提交在 GPU 侧等它。两步都不阻塞 CPU。
        // D3D11 一侧在本线程（应用调用 acquire 的线程）上做，不放进队列工作线程，理由见
        // release。
        //
        // 取点与 Signal 持锁做完：别的线程同时 acquire 时点不重复，各点按大小排进同一个立即
        // 上下文；Signal 失败时点退回。Signal 成功后点已由 D3D11 发出，下面入队失败也不用退。
        //
        // CL 一侧等的是本队列的设备导入的那份 acquire 栅栏（这台设备第一次 acquire 时在这里
        // 导入）。导入失败（原因已写）时照样取点、Signal，改由队列工作线程在 CPU 上等 D3D11
        // 的 acquire 栅栏到这一点。有实现插入的 GPU 拷贝（GPU 影子）时同样在 CPU 上等：拷贝点
        // 先于内核这一条于是不靠 CL 设备等导入的栅栏，见 rusticl_d3d11.h 的
        // rusticl_d3d11_acquire_wait。不能在本线程上持锁等 D3D11 做完：D3D11 可能排着某个队列
        // release 点的 Wait，那一点又等着应用随后才置位的用户事件，本线程永远等不到，别的
        // 线程也卡在锁上
        //
        // 拷贝式对象的拷入在取点之前排：拷入失败时不用退点，Signal 排在拷入之后
        d3d11::SyncPath::SharedFence => {
            let lock = interop.lock();
            let copies_on_gpu = shadows
                .iter()
                .any(|(_, shadow)| shadow.route() == d3d11::Route::GpuShadow);
            let wait = lock.acquire_wait(object, q.device, copies_on_gpu)?;
            d3d11_copy_in_all(&lock, object, &shadows)?;
            let point = lock.acquire_point(object)?;
            if let Err(err) = lock.d3d11_signal(object, point) {
                lock.return_acquire_point(object, point);
                return Err(err);
            }
            drop(lock);
            Box::new(move |_, ctx| {
                wait.wait(ctx, object, point)?;
                write_cpu(&**ctx)
            })
        }
        // 事件查询：下面在入队之前先让 D3D11 上的工作做完
        d3d11::SyncPath::EventQuery => Box::new(move |_, ctx| write_cpu(&**ctx)),
    };

    // 事件查询这条路的代价：CPU 等到 D3D11 的命令做完。拷入排在事件查询之前
    if interop.path() == d3d11::SyncPath::EventQuery {
        let lock = interop.lock();
        d3d11_copy_in_all(&lock, object, &shadows)?;
        lock.drain(object)?;
    }

    // 状态在入队时改：后面的 release 与内核都按队列顺序看到新状态
    for obj in &objs {
        obj.set_acquired(true);
    }

    let res = create_and_queue(
        q,
        CL_COMMAND_ACQUIRE_D3D11_OBJECTS_KHR,
        evs,
        event,
        false,
        work,
    );

    // 入队失败时把状态退回去，避免对象一直记着"由 CL 持有"
    if res.is_err() {
        for obj in &objs {
            obj.set_acquired(false);
        }
        return res;
    }

    log_interop_result(object, &objs, interop.path());
    res
}

#[cfg(windows)]
#[cl_entrypoint(clEnqueueReleaseD3D11ObjectsKHR)]
fn enqueue_release_d3d11_objects(
    command_queue: cl_command_queue,
    num_objects: cl_uint,
    mem_objects: *const cl_mem,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let object = "clEnqueueReleaseD3D11ObjectsKHR";
    d3d11::feature_gate(object)?;
    let q = Queue::arc_from_raw(command_queue)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;
    let objs = interop_object_vec(object, num_objects, mem_objects)?;

    // 0 个对象且对象表为空：同 acquire，只排一条空命令
    if objs.is_empty() {
        return create_and_queue(
            q,
            CL_COMMAND_RELEASE_D3D11_OBJECTS_KHR,
            evs,
            event,
            false,
            Box::new(|_, _| Ok(())),
        );
    }

    check_d3d11_objects(&q, object, &objs, false)?;

    let interop = q.context.d3d11_interop()?;
    // 入队之后还要冲刷或等这个队列，先留一份
    let queue = q.clone();

    // 拷贝式对象里要拷回的（CL_MEM_READ_ONLY 的不拷回）。CPU 暂存的对象在下面那条读回命令
    // 执行时先把 CL 对象读进主机缓冲，读回命令排在本命令之前；两种拷贝式对象都由本线程在入口
    // 返回之前交给 D3D11（CPU 暂存经 STAGING，GPU 影子排 CopySubresourceRegion）
    let copies: Vec<(d3d11::ClObject, Arc<d3d11::Shadow>)> = d3d11_shadows(&objs)
        .into_iter()
        .filter(|(_, shadow)| shadow.copies_back())
        .collect();
    let cpu = d3d11_cpu_shadows(&copies);
    let read_cpu = move |ctx: &QueueContext| -> CLResult<()> {
        for (cl, shadow) in &cpu {
            shadow.read_cl(cl, ctx)?;
        }
        Ok(())
    };

    // 共享栅栏这条路的点在入队时就定下：CL 一侧在队列工作线程上把本队列的 release 栅栏推到
    // 这一点，D3D11 一侧在本线程上等它（见下面入队之后的一段）。release 栅栏每个队列一个，
    // 本队列第一次 release 时在这里建（core/d3d11.rs 的 InteropLock::release_fence）。
    //
    // 从取点到 D3D11 的 Wait 排好持锁：别的线程同时向同一队列 release 时，点的大小与入队顺序
    // 一致，队列工作线程按这个顺序发信号，栅栏单调增加；入队失败时点退回，栅栏上不留没有
    // 信号方的点；Wait 排在此后任何 acquire 的 Signal 之前。取不到 release 栅栏（到了上限、
    // 建或导入失败，原因已写）时这次 release 退回在 CPU 上等 CL 做完，与 D3D11 不收 Wait 时
    // 相同
    let lock = match interop.path() {
        d3d11::SyncPath::SharedFence => Some(interop.lock()),
        _ => None,
    };
    let release = match &lock {
        Some(lock) => match lock.release_fence(object, &q) {
            Some(fence) => {
                let point = lock.release_point(object, &fence)?;
                Some((fence, point))
            }
            None => None,
        },
        None => None,
    };
    // 退回 CPU 等待时 D3D11 一侧不排 Wait，不必再持锁
    let lock = if release.is_some() { lock } else { None };

    // 读回单独一条内部命令，排在本命令之前：应用线程等的是它，不是本命令——本命令要等本次
    // 调用的等待表，而等待表里可能有应用在入口返回之后才置位的用户事件
    let read_back = d3d_read_back(
        &q,
        CL_COMMAND_BARRIER,
        Box::new(move |_, ctx| read_cpu(&**ctx)),
    );

    let (work, fallback): (EventSig, Option<EventSig>) = match &release {
        // 共享栅栏：CL 的提交末尾把本队列的 release 栅栏推到这一点。依赖失败、本事件的 work
        // 不执行时也照样推（收尾工作）：D3D11 一侧已经在等这一点，不推它，D3D11 的后续命令
        // 永远不执行
        //
        // 读回在本命令之前（上面那条内部命令），推点排在读回之后：D3D11 一侧等到这一点时读回
        // 已经做完
        Some((fence, point)) => {
            let point = *point;
            let signal = fence.clone();
            let fallback = fence.clone();
            (
                // 推点带一行诊断（时刻与完成值，见 ReleaseFence::gpu_signal_traced），信号本身不变
                Box::new(move |_, ctx| {
                    signal.gpu_signal_traced(ctx, point);
                    Ok(())
                }),
                Some(Box::new(move |_, ctx| {
                    fallback.gpu_signal_traced(ctx, point);
                    Ok(())
                })),
            )
        }
        // 用户同步、事件查询与退回 CPU 等待：这条命令自己没有工作，读回在上面那条内部命令里
        None => (Box::new(|_, _| Ok(())), None),
    };

    // 状态在入队时改，理由同 acquire
    for obj in &objs {
        obj.set_acquired(false);
    }

    // 本次调用的等待表里有几项是用户事件：只用来写一行说明（入口不等等待表，见下面）
    let wait_list_user_events = evs.iter().filter(|ev| ev.is_user()).count() as u32;

    let res = create_and_queue_with_fallback(
        q,
        CL_COMMAND_RELEASE_D3D11_OBJECTS_KHR,
        evs,
        event,
        false,
        work,
        fallback,
    );

    if res.is_err() {
        for obj in &objs {
            obj.set_acquired(true);
        }
        if let (Some(lock), Some((fence, point))) = (&lock, &release) {
            lock.return_release_point(object, fence, *point);
        }
        return res;
    }

    // 提交：读回那条内部命令与本命令都交给队列工作线程，入口不等
    queue.flush(false)?;

    // 共享栅栏这条路：D3D11 一侧在应用此后的命令之前等本队列的这一点，入口返回之前排进 D3D11。
    // 此时 CL 一侧的信号可能还没提交：监视栅栏允许 GPU 等一个尚未信号的点，Wait 只把等待排进
    // D3D11 的队列；上面那次冲刷已经把信号送进队列，不依赖应用再调 clFlush 或 clFinish。
    // D3D11 的立即上下文同一时刻只许一个线程调用，所以 Wait 在本线程（应用调用 release 的
    // 线程）上排，不放进队列工作线程
    let mut d3d_side_ordered = false;
    if let (Some(lock), Some((fence, point))) = (&lock, &release) {
        let waited = lock.d3d11_wait(object, fence, *point);
        if waited.is_ok() {
            d3d_side_ordered = true;
            // 诊断行：Wait 排好时的时刻与栅栏完成值（只读，见 d3d11::log_release_wait）
            d3d11::log_release_wait(fence, *point);
        } else {
            // D3D11 没收下等待：退回等 CL 做完，本线程返回时 D3D11 一侧照样可以安全地用这些对象。
            // HRESULT 已由 d3d11_wait 写出；这一行写退回的做法，同样只写第一次、之后计数，点号
            // 只作取值，不进计数的键
            ext_mem_reject(
                object,
                "fence point",
                *point as i64,
                "D3D11 did not take the wait, waiting on the CPU for the CL queue instead",
            );
        }
    }
    // 放锁：下面等 CL 与拷回都不持锁（拷回自己再取一把）
    drop(lock);

    // 入口在应用线程上等什么：有要拷回的对象、或这条同步路没有 GPU 保序时，等本队列此前提交的
    // 工作（读回那条内部命令跑完，主机缓冲里才是 CL 写的内容）；否则直接返回。等待表不参与判定
    let entry_wait = d3d_entry_wait(
        interop.path().wait_path(),
        !copies.is_empty(),
        d3d_side_ordered,
        wait_list_user_events,
    );
    // 本队列此前提交的工作等到没有：CPU 暂存靠它判读回跑过没有，GPU 影子没有主机读回，拷回就
    // 直接靠这一条（判据见 rusticl_d3d11.h 的 rusticl_d3d11_cl_content_ready）。没等时不算做完
    let mut prior_work_done = false;
    if entry_wait == ENTRY_WAIT_PRIOR_WORK {
        // 等的是内部命令，不是本命令：本命令要等等待表。GPU 影子的拷回同样等在这里，不只靠
        // 排在前面的 Wait：开发板上影子路线 release 之后 D3D11 读回的不是 CL 写的内容，CPU 等完
        // 再拷回，拷回就不依赖 D3D11 一侧的 GPU 等待是否生效
        prior_work_done = read_back.wait() == CL_SUCCESS as cl_int;
    } else if wait_list_user_events != 0 {
        d3d_log_wait_list_skip(object, wait_list_user_events);
    }

    // 拷回：两种拷贝式对象都在入口返回之前排进 D3D11，release 事件在拷回之后才完成，应用等这个
    // 事件就等于等拷回做完。CL 的内容没就绪时不拷回，D3D11 的资源保持 acquire 之前的内容，
    // 理由与日志见 InteropLock::copy_out
    if !copies.is_empty() {
        d3d11_copy_out_all(&interop.lock(), object, &copies, prior_work_done)?;
    }

    // 事件查询这条路的代价：排空 D3D11 此前提交的命令，此后应用发出的 D3D11 命令才不会读到旧内容
    if interop.path() == d3d11::SyncPath::EventQuery {
        interop.lock().drain(object)?;
    }

    log_interop_result(object, &objs, interop.path());
    Ok(())
}

// ---- cl_khr_d3d10_sharing：由 D3D10 的资源建内存对象 -------------------------
//
// 与上面 D3D11 那一节同一套做法，差别只有句柄：D3D10 的资源经 IDXGIResource::GetSharedHandle
// 交出的是 32 位的全局共享句柄（不是 NT 句柄），导入时按 WINSYS_HANDLE_TYPE_SHARED 交给
// gallium。三个入口只在 Windows 上、开了 RUSTICL_FEATURES=d3d10 时经
// clGetExtensionFunctionAddress 给出（见 api/icd.rs）。二维纹理那条是真实现，建对象走外部内存
// 的导入路径；缓冲与三维纹理那条：建侧只为单 mip、单 array、无多重采样的二维纹理建共享分配，
// 缓冲与三维纹理取不到共享句柄，所以入口照样保留（扩展报出时入口必须在），做完规范的参数检查
// 之后返回 CL_INVALID_D3D10_RESOURCE_KHR，日志写资源维度、MiscFlags 与原因。

// 三个建对象入口的 flags 检查：与导入的外部内存同一套规则（不收主机指针类标志、读写权限
// 至多一个）。不通过时写一行原因，取值为 flags 的原值
#[cfg(windows)]
fn d3d10_validate_flags(object: &str, flags: cl_mem_flags) -> CLResult<()> {
    validate_mem_flags_create(flags, MemFlagValidationType::Imported).inspect_err(|_| {
        ext_mem_reject(
            object,
            "flags",
            flags as i64,
            "flags are not valid for a memory object created from a D3D10 resource",
        )
    })
}

// CL_MEM_D3D10_RESOURCE_KHR 与 CL_IMAGE_D3D10_SUBRESOURCE_KHR 两项查询共用：扩展不报时这两项
// 不是支持的查询项，返回 CL_INVALID_VALUE；对象不是由 clCreateFromD3D10* 建的，回
// CL_INVALID_D3D10_RESOURCE_KHR。两种拒绝都写对象、查询项与原因
#[cfg(windows)]
fn d3d10_info_object<T>(
    object: &str,
    param: &str,
    mem: &MemBase,
    value: Option<T>,
) -> CLResult<T> {
    if !crate::core::platform::Platform::features().d3d10 {
        ext_mem_reject(
            object,
            param,
            mem as *const MemBase as usize as i64,
            "cl_khr_d3d10_sharing is not enabled (RUSTICL_FEATURES does not contain d3d10)",
        );
        return Err(CL_INVALID_VALUE);
    }

    value.ok_or_else(|| {
        ext_mem_reject(
            object,
            param,
            mem as *const MemBase as usize as i64,
            "memory object was not created from a D3D10 resource",
        );
        CL_INVALID_D3D10_RESOURCE_KHR
    })
}

// 三个建对象入口共用：上下文没带 D3D10 设备时，资源不可能来自"建上下文用的那台 D3D10
// 设备"，按 CL_INVALID_D3D10_RESOURCE_KHR 拒绝并写原因。规范的错误表把"上下文不是按建资源
// 的那台设备建的"归到这个码
#[cfg(windows)]
fn d3d10_context_device(object: &str, c: &Context) -> CLResult<()> {
    if c.d3d10_device.is_some() {
        return Ok(());
    }

    ext_mem_reject(
        object,
        "CL_CONTEXT_D3D10_DEVICE_KHR",
        0,
        "the context was not created with a D3D10 device, so the resource is not from its D3D10 device",
    );
    Err(CL_INVALID_D3D10_RESOURCE_KHR)
}

// CPU 暂存：普通的 rusticl 缓冲或图像（二维或三维，子资源的宽高深），挂上 STAGING 一侧。
// 缓冲与三维纹理都只有这一条路（D3D10 的驱动只为单 mip、单层的二维纹理建共享分配）
#[cfg(windows)]
fn d3d10_cpu_object(
    object: &str,
    c: Arc<Context>,
    flags: cl_mem_flags,
    resource: *mut c_void,
    subresource: cl_uint,
    info: &d3d10::ResourceInfo,
    geom: &d3d10::SubresourceGeom,
    image: Option<(cl_image_format, u8)>,
    mut d3d_mem: D3DShare,
) -> CLResult<cl_mem> {
    let Some(device) = c.d3d10_device.as_ref() else {
        ext_mem_reject(
            object,
            "CL_CONTEXT_D3D10_DEVICE_KHR",
            0,
            "the context has no D3D10 device to build the STAGING copy on",
        );
        return Err(CL_INVALID_D3D10_RESOURCE_KHR);
    };
    let pixel = image.map_or(1, |(_, elem_size)| elem_size as usize);
    let shadow = d3d10::Shadow::cpu(
        object, device, resource, subresource, info, geom, pixel, flags,
    )?;
    d3d_mem.set_d3d10_shadow(Arc::new(shadow));

    match image {
        None => Ok(MemBase::new_buffer_d3d(
            c,
            flags,
            geom.width as usize,
            ptr::null_mut(),
            MultiValProperties::default(),
            Some(d3d_mem),
        )?
        .into_cl()),
        Some((format, elem_size)) => {
            let three_d = info.dimension == d3d10::DIMENSION_TEXTURE3D;
            let mut image_desc = cl_image_desc {
                image_type: if three_d {
                    CL_MEM_OBJECT_IMAGE3D
                } else {
                    CL_MEM_OBJECT_IMAGE2D
                },
                image_width: geom.width as usize,
                image_height: geom.height as usize,
                image_depth: if three_d { geom.depth as usize } else { 0 },
                ..Default::default()
            };
            image_desc.set_packed_pitches(elem_size.into());
            Ok(MemBase::new_image(
                c,
                None,
                flags,
                &format,
                image_desc,
                elem_size,
                ptr::null_mut(),
                MultiValProperties::default(),
                Some(d3d_mem),
                (0, 0),
                0,
            )?
            .into_cl())
        }
    }
}

// 同一张资源的同一个子资源已建过对象时返回 CL_INVALID_D3D10_RESOURCE_KHR，不限于本上下文。
// 登记放在取共享句柄与建暂存之前，第二次建不再另建一份
#[cfg(windows)]
fn d3d10_register(object: &str, resource: *mut c_void, subresource: cl_uint) -> CLResult<D3DShare> {
    D3DShare::from_d3d10(resource as usize, subresource).ok_or_else(|| {
        let reason = "an OpenCL memory object was already created from this subresource";
        ext_mem_reject(object, "d3d10_resource", resource as i64, reason);
        ext_mem_reject(object, "subresource", subresource as i64, reason);
        CL_INVALID_D3D10_RESOURCE_KHR
    })
}

#[cfg(windows)]
#[cl_entrypoint(clCreateFromD3D10Texture2DKHR)]
fn create_from_d3d10_texture_2d(
    context: cl_context,
    mut flags: cl_mem_flags,
    resource: *mut ID3D10Texture2D,
    subresource: cl_uint,
) -> CLResult<cl_mem> {
    let object = "clCreateFromD3D10Texture2DKHR";
    // 入口的参数类型照 cl_d3d10.h 写，分派表按它核对签名；判定函数都按 COM 对象指针收
    let resource = resource.cast::<c_void>();
    d3d10::feature_gate(object)?;
    let c = Context::arc_from_raw(context)?;

    // 上下文要按 CL_CONTEXT_D3D10_DEVICE_KHR 建。放在资源检查之前，这样同一张已导入的资源
    // 不会先被资源检查或共享句柄那几步碰到
    d3d10_context_device(object, &c)?;

    // CL_INVALID_OPERATION if there are no devices in context that support images
    if c.devs.iter().all(|d| !d.caps.has_images) {
        ext_mem_reject(
            object,
            "devices",
            0,
            "no device in the context supports images (caps.has_images)",
        );
        return Err(CL_INVALID_OPERATION);
    }

    // 资源描述：维度、MiscFlags、用途、DXGI 格式与形状。空指针与非 D3D10 资源在这一步拒绝
    let mut info = d3d10::resource_desc(object, resource)?;
    // MipLevels 为 0（取完整链）时解成实际层数：子资源号的上限按解出来的层数算
    d3d10::resolve_mips(object, &mut info)?;

    // 二维纹理这条入口只收二维纹理。维度先判，下面的子资源上限按二维纹理算
    d3d10::check_dimension(object, info.dimension)?;
    d3d10::check_dimension_entry(object, d3d10::ENTRY_TEXTURE2D, info.dimension)?;
    // 子资源号不是这张纹理的有效下标时返回 CL_INVALID_VALUE；先于形状检查，多 mip、多层的
    // 纹理给出界的号时回的也是这个码
    d3d10::check_subresource(object, subresource, &info)?;
    // 立方体纹理仍不收：它是 6 层的二维数组，规范把它与二维纹理分开
    d3d10::check_misc_flags(object, info.misc_flags)?;
    // 带 D3D10_USAGE_IMMUTABLE 的纹理不收：内容只读，release 时写不回（规范的二维纹理与
    // 三维纹理两张错误表各有一条）
    d3d10::check_usage(object, &info)?;
    // 资源要由上下文的 D3D10 设备建。上面已判过上下文带设备
    if let Some(device) = &c.d3d10_device {
        d3d10::check_resource_device(object, resource, device)?;
    }
    // 多重采样不收；多 mip、多层都收（子资源号选中其中一层，走拷贝式路径）
    d3d10::check_texture(object, &info)?;
    // 格式按与 D3D11 共用的对照表换，表外的拒绝。日志写 DXGI_FORMAT 的数值
    let format = d3d10::cl_format(object, info.dxgi_format)?;

    // CL_INVALID_VALUE if values specified in flags are not valid
    if flags == 0 {
        flags = CL_MEM_READ_WRITE.into();
    }
    // 导入的对象不归本进程：带主机指针的三个标志都不收
    d3d10_validate_flags(object, flags)?;

    // 设备要支持这个 OpenCL 图像格式。new_image 里 to_pipe_format 返回 None 会直接中止，
    // 所以先在设备报的格式表里筛一遍。不支持时与表外格式同一错误码
    // CL_INVALID_IMAGE_FORMAT_DESCRIPTOR
    // [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
    let filtered_flags = filter_image_access_flags(flags);
    let supported = c
        .devs
        .iter()
        .filter_map(|d| d.formats.get(&format))
        .filter_map(|f| f.get(&CL_MEM_OBJECT_IMAGE2D))
        .any(|f| *f & filtered_flags == filtered_flags);
    if !supported {
        ext_mem_reject(
            object,
            "OpenCL image format",
            format.image_channel_order as i64,
            "no device in the context supports the OpenCL image format of this DXGI format",
        );
        return Err(CL_INVALID_IMAGE_FORMAT_DESCRIPTOR);
    }

    let Some(elem_size) = format.pixel_size() else {
        ext_mem_reject(
            object,
            "OpenCL image format",
            format.image_channel_data_type as i64,
            "OpenCL image format has no pixel size",
        );
        return Err(CL_INVALID_IMAGE_FORMAT_DESCRIPTOR);
    };

    // 同一张资源的同一个子资源已建过对象时返回 CL_INVALID_D3D10_RESOURCE_KHR，不限于本上下文。
    // 登记放在取共享句柄之前，第二次建不再另取句柄、另导入一份；之后哪一步失败，登记与
    // 资源引用随 d3d_mem 一起去掉
    let Some(mut d3d_mem) = D3DShare::from_d3d10(resource as usize, subresource) else {
        let reason = "an OpenCL memory object was already created from this subresource";
        ext_mem_reject(object, "d3d10_resource", resource as i64, reason);
        ext_mem_reject(object, "subresource", subresource as i64, reason);
        return Err(CL_INVALID_D3D10_RESOURCE_KHR);
    };

    // 选路：共享标志在、单 mip、单层的二维纹理走零拷贝，其余走 CPU 暂存（见
    // rusticl_d3d10.h 的"资源走哪条路"一节）。同一条路、同一个理由只写第一次与每 1000 次
    let (route, route_reason) = d3d10::route(&info);
    d3d10::log_route(object, route, route_reason);

    // 图像的大小取这个子资源（mip 层）的宽高
    let geom = d3d10::decode_subresource(object, &info, subresource)?;

    let props = match route {
        // 零拷贝：取全局共享句柄。资源不是按共享标志建的时候这一步失败，日志里带 HRESULT；
        // 高 32 位不为 0 的值同按资源不可共享拒绝。D3D10 的句柄是全局共享句柄，所以用 KMT
        // 那个键：core/memory.rs 按键选 WINSYS_HANDLE_TYPE_SHARED
        d3d10::Route::ZeroCopy => {
            let handle = d3d10::shared_handle(object, resource)?;
            let mut raw_props: [cl_mem_properties; 3] = [
                CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KMT_KHR as cl_mem_properties,
                handle.get() as cl_mem_properties,
                0,
            ];
            parse_mem_properties(raw_props.as_mut_ptr())?
        }
        // 拷贝式：不导入，本进程自己建一份图像，acquire 与 release 时经 STAGING 拷
        d3d10::Route::CpuStaging => parse_mem_properties(ptr::null())?,
    };

    // 宽高取自资源描述。资源在设备上的行距与大小由 gallium 打开分配时从建侧的私有数据
    // 取，映射与读写时经 texture_map 的传输对象生效。desc 里的行距与层距是主机一侧的
    // 紧排布局（映射返回给应用的行距、影子缓冲的大小），不经 validate_image_desc，所以
    // 在这里补上
    let mut image_desc = cl_image_desc {
        image_type: CL_MEM_OBJECT_IMAGE2D,
        image_width: geom.width as usize,
        image_height: geom.height as usize,
        ..Default::default()
    };
    image_desc.set_packed_pitches(elem_size.into());
    // 外部内存的形状判定要的是"应用给的行距与层距"：这条入口的应用不给，按 0 判
    let ext_app_pitch = (0, 0);

    // 拷贝式的对象挂上 D3D10 一侧的 STAGING 资源。建在上下文那台设备上，随内存对象销毁；
    // 这里只建资源，不拷贝
    if route == d3d10::Route::CpuStaging {
        let Some(device) = &c.d3d10_device else {
            ext_mem_reject(
                object,
                "CL_CONTEXT_D3D10_DEVICE_KHR",
                0,
                "the context has no D3D10 device to build the STAGING copy on",
            );
            return Err(CL_INVALID_D3D10_RESOURCE_KHR);
        };
        let shadow = d3d10::Shadow::cpu(
            object,
            device,
            resource,
            subresource,
            &info,
            &geom,
            elem_size as usize,
            flags,
        )?;
        d3d_mem.set_d3d10_shadow(Arc::new(shadow));
    }

    let mem = MemBase::new_image(
        c,
        None,
        flags,
        &format,
        image_desc,
        elem_size,
        ptr::null_mut(),
        props,
        Some(d3d_mem),
        ext_app_pitch,
        0,
    )?;

    Ok(mem.into_cl())
}

// 缓冲：拷贝式路径（建侧不共享缓冲），参数检查照规范做完再建对象。
// D3D10_USAGE_IMMUTABLE 的缓冲另有一句原因（见 rusticl_d3d10_check_usage）
#[cfg(windows)]
#[cl_entrypoint(clCreateFromD3D10BufferKHR)]
fn create_from_d3d10_buffer(
    context: cl_context,
    mut flags: cl_mem_flags,
    resource: *mut ID3D10Buffer,
) -> CLResult<cl_mem> {
    let object = "clCreateFromD3D10BufferKHR";
    // 入口的参数类型照 cl_d3d10.h 写，分派表按它核对签名；判定函数都按 COM 对象指针收
    let resource = resource.cast::<c_void>();
    d3d10::feature_gate(object)?;
    let c = Context::arc_from_raw(context)?;

    // 与二维纹理同一条件：上下文要按 CL_CONTEXT_D3D10_DEVICE_KHR 建，没带设备先在这里拒绝
    d3d10_context_device(object, &c)?;

    // CL_INVALID_VALUE if values specified in flags are not valid
    d3d10_validate_flags(object, flags)?;

    let info = d3d10::resource_desc(object, resource)?;
    // 缓冲入口只收缓冲
    d3d10::check_dimension(object, info.dimension)?;
    d3d10::check_dimension_entry(object, d3d10::ENTRY_BUFFER, info.dimension)?;
    // 规范把带 D3D10_USAGE_IMMUTABLE 的缓冲单列一条：内容只读，写不回，不收
    d3d10::check_usage(object, &info)?;
    // 资源要由上下文的 D3D10 设备建：acquire 与 release 的同步排在上下文那台设备上
    if let Some(device) = &c.d3d10_device {
        d3d10::check_resource_device(object, resource, device)?;
    }

    // 缓冲一律走 CPU 暂存：D3D10 的驱动只为二维纹理建共享分配
    let (route, route_reason) = d3d10::route(&info);
    d3d10::log_route(object, route, route_reason);
    let geom = d3d10::decode_subresource(object, &info, 0)?;
    let d3d_mem = d3d10_register(object, resource, 0)?;

    // CL_INVALID_VALUE if values specified in flags are not valid：0 按 CL_MEM_READ_WRITE
    if flags == 0 {
        flags = CL_MEM_READ_WRITE.into();
    }
    d3d10_validate_flags(object, flags)?;

    d3d10_cpu_object(object, c, flags, resource, 0, &info, &geom, None, d3d_mem)
}

// 三维纹理：同上，建侧也不共享
#[cfg(windows)]
#[cl_entrypoint(clCreateFromD3D10Texture3DKHR)]
fn create_from_d3d10_texture_3d(
    context: cl_context,
    mut flags: cl_mem_flags,
    resource: *mut ID3D10Texture3D,
    subresource: cl_uint,
) -> CLResult<cl_mem> {
    let object = "clCreateFromD3D10Texture3DKHR";
    // 入口的参数类型照 cl_d3d10.h 写，分派表按它核对签名；判定函数都按 COM 对象指针收
    let resource = resource.cast::<c_void>();
    d3d10::feature_gate(object)?;
    let c = Context::arc_from_raw(context)?;

    // 与二维纹理同一条件：上下文要按 CL_CONTEXT_D3D10_DEVICE_KHR 建，没带设备先在这里拒绝
    d3d10_context_device(object, &c)?;

    // CL_INVALID_VALUE if values specified in flags are not valid
    d3d10_validate_flags(object, flags)?;

    let mut info = d3d10::resource_desc(object, resource)?;
    // MipLevels 为 0 时解成完整链的层数
    d3d10::resolve_mips(object, &mut info)?;
    // 三维纹理这条入口只收三维纹理
    d3d10::check_dimension(object, info.dimension)?;
    d3d10::check_dimension_entry(object, d3d10::ENTRY_TEXTURE3D, info.dimension)?;
    // 子资源号不是有效下标时返回 CL_INVALID_VALUE，与二维纹理同一判法：三维纹理的子资源是
    // mip 层，resource_desc 对它填 array_size = 1
    d3d10::check_subresource(object, subresource, &info)?;
    // 带 D3D10_USAGE_IMMUTABLE 的纹理不收：内容只读，release 时写不回
    d3d10::check_usage(object, &info)?;
    // 资源要由上下文的 D3D10 设备建：acquire 与 release 的同步排在上下文那台设备上
    if let Some(device) = &c.d3d10_device {
        d3d10::check_resource_device(object, resource, device)?;
    }

    // 三维纹理一律走 CPU 暂存：建侧只为单 mip、单层的二维纹理建共享分配
    let (route, route_reason) = d3d10::route(&info);
    d3d10::log_route(object, route, route_reason);
    let geom = d3d10::decode_subresource(object, &info, subresource)?;

    // 格式按与 D3D11 共用的对照表换，表外的拒绝
    let format = d3d10::cl_format(object, info.dxgi_format)?;
    // CL_INVALID_VALUE if values specified in flags are not valid：0 按 CL_MEM_READ_WRITE
    if flags == 0 {
        flags = CL_MEM_READ_WRITE.into();
    }
    d3d10_validate_flags(object, flags)?;

    // 设备要支持这个 OpenCL 图像格式
    let filtered_flags = filter_image_access_flags(flags);
    let supported = c
        .devs
        .iter()
        .filter_map(|d| d.formats.get(&format))
        .filter_map(|f| f.get(&CL_MEM_OBJECT_IMAGE3D))
        .any(|f| *f & filtered_flags == filtered_flags);
    if !supported {
        ext_mem_reject(
            object,
            "OpenCL image format",
            format.image_channel_order as i64,
            "no device in the context supports the OpenCL image format of this DXGI format for 3D images",
        );
        return Err(CL_INVALID_IMAGE_FORMAT_DESCRIPTOR);
    }

    let Some(elem_size) = format.pixel_size() else {
        ext_mem_reject(
            object,
            "OpenCL image format",
            format.image_channel_data_type as i64,
            "OpenCL image format has no pixel size",
        );
        return Err(CL_INVALID_IMAGE_FORMAT_DESCRIPTOR);
    };

    let d3d_mem = d3d10_register(object, resource, subresource)?;
    d3d10_cpu_object(
        object,
        c,
        flags,
        resource,
        subresource,
        &info,
        &geom,
        Some((format, elem_size)),
        d3d_mem,
    )
}

// ---- cl_khr_d3d10_sharing：acquire 与 release -------------------------------------
//
// 要求与 D3D11 的两个入口相同：个数与对象表一致、对象有效、上下文按 D3D10 设备建、同上下文、
// 按 D3D10 的共享纹理建的对象，且记账对得上（重复 acquire 与未 acquire 就 release 在
// cl_d3d10.h 里各有一个专用错误码）。0 个对象且对象表为空时不做任何事、回成功。同步按上下文
// 选定的那条路做，见 core/d3d10.rs 的 SyncPath。

// 上下文、同一上下文与记账：两个入口共用
#[cfg(windows)]
fn check_d3d10_objects(
    q: &Arc<Queue>,
    object: &str,
    objs: &[Mem],
    acquire: bool,
) -> CLResult<()> {
    // 队列的上下文不是按 D3D10 设备建的：CL_INVALID_CONTEXT
    // [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]。
    // 先于对象检查：这样的上下文里没有 D3D10 对象，再判对象只会得到不指向原因的
    // CL_INVALID_MEM_OBJECT
    if q.context.d3d10_device.is_none() {
        ext_mem_reject(
            object,
            "CL_CONTEXT_D3D10_DEVICE_KHR",
            0,
            "the context of the command queue was not created with a D3D10 device",
        );
        return Err(CL_INVALID_CONTEXT);
    }

    // 对象与队列不在同一个上下文：规范的错误表没有这一条，照 OpenCL 对象与队列上下文不符时
    // 的通常做法返回 CL_INVALID_CONTEXT
    if let Some(obj) = objs
        .iter()
        .find(|obj| !Arc::ptr_eq(&obj.context, &q.context))
    {
        ext_mem_reject(
            object,
            "memory object",
            &**obj as *const MemBase as usize as i64,
            "memory object is not from the context of the command queue",
        );
        return Err(CL_INVALID_CONTEXT);
    }

    // 记账：同一个对象不能在表里出现两次，acquire 与 release 要轮着来
    let mut seen = HashSet::new();
    for obj in objs {
        let duplicate = !seen.insert(&**obj as *const MemBase as usize);
        d3d10::check_state(object, obj, duplicate, acquire)?;
    }

    Ok(())
}

// acquire 与 release 成功入队后的一行：首个对象、对象数、同步路径与结果。上板按这一行
// 判读取得与释放；拒绝不写成功行，原因另有拒绝日志。对象一栏与拒绝行同一取法
#[cfg(windows)]
fn log_interop_result_d3d10(object: &str, objs: &[Mem], path: d3d10::SyncPath) {
    eprintln!(
        "rusticl: cl_khr_d3d10_sharing: {}: memory object = {} count = {} sync path = {} result = CL_SUCCESS",
        object,
        &*objs[0] as *const MemBase as usize,
        objs.len(),
        path.name(),
    );
}

// 拷贝式对象（CPU 暂存）：对象表里挂着 D3D10 拷贝状态的那些，连同 CL 一侧的对象。零拷贝
// 的对象不在里面
#[cfg(windows)]
fn d3d10_shadows(objs: &[Mem]) -> Vec<(d3d10::ClObject, Arc<d3d10::Shadow>)> {
    objs.iter()
        .filter_map(|obj| {
            obj.d3d10_shadow()
                .map(|shadow| (d3d10::ClObject::of(obj), shadow.clone()))
        })
        .collect()
}

// 在一把 InteropLock 里把表里的对象依次拷入（acquire）或拷回（release）
#[cfg(windows)]
fn d3d10_copy_all(
    lock: &d3d10::InteropLock,
    object: &str,
    shadows: &[(d3d10::ClObject, Arc<d3d10::Shadow>)],
    acquire: bool,
) -> CLResult<()> {
    for (_, shadow) in shadows {
        if acquire {
            lock.copy_in(object, shadow)?;
        } else {
            lock.copy_out(object, shadow)?;
        }
    }
    Ok(())
}

#[cfg(windows)]
#[cl_entrypoint(clEnqueueAcquireD3D10ObjectsKHR)]
fn enqueue_acquire_d3d10_objects(
    command_queue: cl_command_queue,
    num_objects: cl_uint,
    mem_objects: *const cl_mem,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let object = "clEnqueueAcquireD3D10ObjectsKHR";
    d3d10::feature_gate(object)?;
    let q = Queue::arc_from_raw(command_queue)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;
    let objs = interop_object_vec(object, num_objects, mem_objects)?;

    // 0 个对象且对象表为空：不同步、不改状态，回成功。应用要了事件时照样给一个：排一条空
    // 命令，等列表里的事件做完后完成
    if objs.is_empty() {
        return create_and_queue(
            q,
            CL_COMMAND_ACQUIRE_D3D10_OBJECTS_KHR,
            evs,
            event,
            false,
            Box::new(|_, _| Ok(())),
        );
    }

    check_d3d10_objects(&q, object, &objs, true)?;

    // 同步状态：第一次 acquire 时选路并建一次，之后复用
    let interop = q.context.d3d10_interop()?;

    // 拷贝式对象：D3D10 一侧的拷入在本线程上持锁做完（下载在 Map 里等 D3D10 做完这次拷贝），
    // CL 一侧的写入在这条命令执行时按队列顺序排在此后的内核之前
    let shadows = d3d10_shadows(&objs);
    if !shadows.is_empty() {
        let lock = interop.lock();
        d3d10_copy_all(&lock, object, &shadows, true)?;
    }

    // 事件查询这条路的代价：CPU 等到 D3D10 的命令做完。D3D10 一侧的调用在本线程（应用调用
    // acquire 的线程）上做：设备同一时刻只许一个线程调用，放进队列工作线程会与应用互相等
    if interop.path() == d3d10::SyncPath::EventQuery {
        interop.lock().drain(object)?;
    }

    let cpu = shadows.clone();
    let write_cpu = move |ctx: &QueueContext| -> CLResult<()> {
        for (cl, shadow) in &cpu {
            shadow.write_cl(cl, ctx)?;
        }
        Ok(())
    };

    // 状态在入队时改：后面的 release 与内核都按队列顺序看到新状态
    for obj in &objs {
        obj.set_acquired(true);
    }

    let res = create_and_queue(
        q,
        CL_COMMAND_ACQUIRE_D3D10_OBJECTS_KHR,
        evs,
        event,
        false,
        Box::new(move |_, ctx| write_cpu(&**ctx)),
    );

    // 入队失败时把状态退回去，避免对象一直记着"由 CL 持有"
    if res.is_err() {
        for obj in &objs {
            obj.set_acquired(false);
        }
        return res;
    }

    log_interop_result_d3d10(object, &objs, interop.path());
    res
}

#[cfg(windows)]
#[cl_entrypoint(clEnqueueReleaseD3D10ObjectsKHR)]
fn enqueue_release_d3d10_objects(
    command_queue: cl_command_queue,
    num_objects: cl_uint,
    mem_objects: *const cl_mem,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let object = "clEnqueueReleaseD3D10ObjectsKHR";
    d3d10::feature_gate(object)?;
    let q = Queue::arc_from_raw(command_queue)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;
    let objs = interop_object_vec(object, num_objects, mem_objects)?;

    // 0 个对象且对象表为空：同 acquire，只排一条空命令
    if objs.is_empty() {
        return create_and_queue(
            q,
            CL_COMMAND_RELEASE_D3D10_OBJECTS_KHR,
            evs,
            event,
            false,
            Box::new(|_, _| Ok(())),
        );
    }

    check_d3d10_objects(&q, object, &objs, false)?;

    let interop = q.context.d3d10_interop()?;
    // 入队之后还要等这个队列，先留一份
    let queue = q.clone();

    // 要拷回的拷贝式对象（CL_MEM_READ_ONLY 的不拷回）。CPU 暂存的读回在这条命令执行时
    // 由队列工作线程做，本线程等它做完再把主机缓冲交给 D3D10
    let copies: Vec<(d3d10::ClObject, Arc<d3d10::Shadow>)> = d3d10_shadows(&objs)
        .into_iter()
        .filter(|(_, shadow)| shadow.copies_back())
        .collect();
    let cpu = copies.clone();
    let read_cpu = move |ctx: &QueueContext| -> CLResult<()> {
        for (cl, shadow) in &cpu {
            shadow.read_cl(cl, ctx)?;
        }
        Ok(())
    };

    // 读回单独一条内部命令，排在本命令之前：应用线程等的是它，不是本命令——本命令要等本次
    // 调用的等待表，而等待表里可能有应用在入口返回之后才置位的用户事件
    let read_back = d3d_read_back(
        &q,
        CL_COMMAND_BARRIER,
        Box::new(move |_, ctx| read_cpu(&**ctx)),
    );

    // 本次调用的等待表里有几项是用户事件：只用来写一行说明（入口不等等待表）
    let wait_list_user_events = evs.iter().filter(|ev| ev.is_user()).count() as u32;

    // 状态在入队时改，理由同 acquire
    for obj in &objs {
        obj.set_acquired(false);
    }

    let res = create_and_queue(
        q,
        CL_COMMAND_RELEASE_D3D10_OBJECTS_KHR,
        evs,
        event,
        false,
        Box::new(|_, _| Ok(())),
    );

    if res.is_err() {
        for obj in &objs {
            obj.set_acquired(true);
        }
        return res;
    }

    // 提交：读回那条内部命令与本命令都交给队列工作线程，入口不等
    queue.flush(false)?;

    // 入口在应用线程上等什么：D3D10 没有栅栏，事件查询这条路与本路有要拷回的对象时都等本队列
    // 此前提交的工作；此后应用发出的 D3D10 命令不会读到旧内容，也不必在 D3D10 的设备上再排空
    let entry_wait = d3d_entry_wait(
        interop.path().wait_path(),
        !copies.is_empty(),
        false,
        wait_list_user_events,
    );
    if entry_wait == ENTRY_WAIT_PRIOR_WORK {
        let _ = read_back.wait();
    } else if wait_list_user_events != 0 {
        d3d_log_wait_list_skip(object, wait_list_user_events);
    }

    // 拷回：在入口返回之前排进 D3D10，release 事件在拷回之后才完成。读回没跑（此前的工作失败）
    // 时不拷回，D3D10 的资源保持 acquire 之前的内容，理由与日志见 InteropLock::copy_out
    if !copies.is_empty() {
        let lock = interop.lock();
        d3d10_copy_all(&lock, object, &copies, false)?;
    }

    log_interop_result_d3d10(object, &objs, interop.path());
    Ok(())
}

// ---- cl_khr_dx9_media_sharing：由 D3D9 的媒体表面建内存对象 --------------------
//
// 与上面 D3D10 那一节同一套做法，差别是句柄与平面：D3D9Ex 的 pSharedHandle 交出的是
// 32 位的全局共享句柄（不是 NT 句柄），导入时按 WINSYS_HANDLE_TYPE_SHARED 交给 gallium；
// NV12 的表面按平面分两次导入，平面 0 是亮度、平面 1 是色度。建对象走外部内存的导入路径，
// 参数判定在 rusticl_dx9.h 与 core/dx9.rs。

// 三个建对象入口共用的 flags 检查：只收 CL_MEM_READ_ONLY、CL_MEM_WRITE_ONLY、
// CL_MEM_READ_WRITE 三种之一，0 按 CL_MEM_READ_WRITE
#[cfg(windows)]
fn d3d9_validate_flags(object: &str, flags: cl_mem_flags) -> CLResult<()> {
    let read_write = cl_bitfield::from(CL_MEM_READ_ONLY | CL_MEM_WRITE_ONLY | CL_MEM_READ_WRITE);

    if flags & !read_write != 0 || (flags & read_write).count_ones() > 1 {
        ext_mem_reject(
            object,
            "flags",
            flags as i64,
            "flags are not valid for a memory object created from a D3D9 media surface (only CL_MEM_READ_ONLY, CL_MEM_WRITE_ONLY and CL_MEM_READ_WRITE are accepted)",
        );
        return Err(CL_INVALID_VALUE);
    }

    Ok(())
}

// 三项 D3D9 查询共用：扩展不报时不是支持的查询项，返回 CL_INVALID_VALUE；对象不是由
// clCreateFromDX9MediaSurfaceKHR 建的，返回 CL_INVALID_DX9_MEDIA_SURFACE_KHR
#[cfg(windows)]
fn d3d9_info_object<T>(
    object: &str,
    param: &str,
    mem: &MemBase,
    value: Option<T>,
) -> CLResult<T> {
    if !crate::core::platform::Platform::features().d3d9 {
        ext_mem_reject(
            object,
            param,
            mem as *const MemBase as usize as i64,
            "cl_khr_dx9_media_sharing is not enabled (RUSTICL_FEATURES does not contain dx9)",
        );
        return Err(CL_INVALID_VALUE);
    }

    value.ok_or_else(|| {
        ext_mem_reject(
            object,
            param,
            mem as *const MemBase as usize as i64,
            "memory object was not created from a D3D9 media surface",
        );
        CL_INVALID_DX9_MEDIA_SURFACE_KHR
    })
}

#[cfg(windows)]
#[cl_entrypoint(clCreateFromDX9MediaSurfaceKHR)]
fn create_from_dx9_media_surface(
    context: cl_context,
    mut flags: cl_mem_flags,
    adapter_type: cl_dx9_media_adapter_type_khr,
    surface_info: *mut c_void,
    plane: cl_uint,
) -> CLResult<cl_mem> {
    let object = "clCreateFromDX9MediaSurfaceKHR";
    dx9::feature_gate(object)?;
    let c = Context::arc_from_raw(context)?;

    // 上下文要按 D3D9 的适配器建，adapter_type 要与它一致且不是 DXVA。规范把这两种都归
    // CL_INVALID_OPERATION（"no devices in context that support adapter_type"）
    dx9::check_surface_adapter(object, adapter_type, &c)?;

    // _surface_info 与它里面的 resource 都不能为空，规范把两者归 CL_INVALID_VALUE
    if surface_info.is_null() {
        ext_mem_reject(object, "surface_info", 0, "surface_info is NULL");
        return Err(CL_INVALID_VALUE);
    }

    // SAFETY: 调用方保证 surface_info 指向一个 cl_dx9_surface_info_khr
    let info = unsafe { *surface_info.cast::<cl_dx9_surface_info_khr>() };
    let surface = info.resource.cast::<c_void>();
    if surface.is_null() {
        ext_mem_reject(
            object,
            "surface_info->resource",
            0,
            "surface_info->resource is NULL",
        );
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_OPERATION if there are no devices in context that support images
    if c.devs.iter().all(|d| !d.caps.has_images) {
        ext_mem_reject(
            object,
            "devices",
            0,
            "no device in the context supports images (caps.has_images)",
        );
        return Err(CL_INVALID_OPERATION);
    }

    // 表面描述：格式、池、宽高与多重采样类型。空指针只在这里前判过，GetDesc 失败时拒绝
    let desc = dx9::surface_desc(object, surface)?;

    // 表面要由上下文那台 D3D9 设备建。上面已判过上下文带适配器
    if let Some(adapter) = &c.d3d9_adapter {
        dx9::check_surface_device(object, surface, adapter)?;
    }

    // 池：D3DPOOL_DEFAULT 与 D3DPOOL_SYSTEMMEM 两种都收，其余拒绝
    dx9::check_surface_pool(object, &desc)?;
    // 格式按三张表的交集换，表外的拒绝并写原因
    dx9::check_format(object, desc.format)?;
    // 平面号：NV12 取 0、1，其余格式取 0
    dx9::check_plane(object, desc.format, plane)?;
    // 共享句柄：0 表示没有（走拷贝式路径），非 0 时要是 32 位的全局共享句柄
    let handle = info.shared_handle as usize as u64;
    dx9::check_surface_handle(object, handle)?;

    // 同一表面的同一平面已建过对象时返回 CL_INVALID_DX9_MEDIA_SURFACE_KHR，不限于本上下文。
    // 登记放在导入之前，第二次建不再另取句柄、另导入一份；之后哪一步失败，登记与表面的
    // 引用随 d3d_mem 一起去掉。两个平面各自导入一次：底层同一块 BO 由 gallium 按句柄去重，
    // 第二次打开在 kmod 的句柄表命中后立刻关掉，只多一次打开的开销
    let Some(mut d3d_mem) = D3DShare::from_d3d9(adapter_type, info, plane) else {
        let reason = "an OpenCL memory object was already created from this surface plane";
        ext_mem_reject(object, "surface", info.resource as i64, reason);
        ext_mem_reject(object, "plane", plane as i64, reason);
        return Err(CL_INVALID_DX9_MEDIA_SURFACE_KHR);
    };

    // 平面换成 OpenCL 的图像格式。表外与被拒的平面已在上面拒绝，这里只写映射
    let format = dx9::cl_format(object, desc.format, plane)?;

    // CL_INVALID_VALUE if values specified in flags are not valid：0 按 CL_MEM_READ_WRITE
    if flags == 0 {
        flags = CL_MEM_READ_WRITE.into();
    }
    d3d9_validate_flags(object, flags)?;

    // 设备要支持这个 OpenCL 图像格式与用法
    let filtered_flags = filter_image_access_flags(flags);
    let supported = c
        .devs
        .iter()
        .filter_map(|d| d.formats.get(&format))
        .filter_map(|f| f.get(&CL_MEM_OBJECT_IMAGE2D))
        .any(|f| *f & filtered_flags == filtered_flags);
    if !supported {
        ext_mem_reject(
            object,
            "OpenCL image format",
            format.image_channel_order as i64,
            "no device in the context supports the OpenCL image format of this D3D9 format",
        );
        return Err(CL_INVALID_IMAGE_FORMAT_DESCRIPTOR);
    }

    let Some(elem_size) = format.pixel_size() else {
        ext_mem_reject(
            object,
            "OpenCL image format",
            format.image_channel_data_type as i64,
            "OpenCL image format has no pixel size",
        );
        return Err(CL_INVALID_IMAGE_FORMAT_DESCRIPTOR);
    };

    // NV12 的色度平面是半宽半高，其余平面是表面的宽高
    let (width, height) = dx9::plane_extent(desc.format, plane, &desc);

    // 选路：带共享句柄的 DEFAULT 池表面走零拷贝，其余可读回的表面走 CPU 暂存（见
    // rusticl_dx9.h 的"资源走哪条路"一节）。三种都不收时 route 已经按原因拒绝
    let (route, route_reason) = dx9::route(object, &desc, handle)?;
    dx9::log_route(object, route, route_reason);

    // 句柄按外部内存的属性表交给导入路径。D3D9 的句柄是全局共享句柄，用 KMT 那个键：
    // core/memory.rs 按键选 WINSYS_HANDLE_TYPE_SHARED。拷贝式的不导入，属性表为空
    let props = match route {
        dx9::Route::ZeroCopy => {
            let mut raw_props: [cl_mem_properties; 3] = [
                CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KMT_KHR as cl_mem_properties,
                handle as cl_mem_properties,
                0,
            ];
            parse_mem_properties(raw_props.as_mut_ptr())?
        }
        dx9::Route::CpuStaging => parse_mem_properties(ptr::null())?,
    };

    // 宽高按平面取。资源在设备上的行距、色度平面偏移与大小由 gallium 从建侧的私有数据取，
    // 映射与读写时经 texture_map 的传输对象生效。desc 里的行距与层距是主机一侧的紧排布局，
    // 不经 validate_image_desc，所以在这里补上
    let mut image_desc = cl_image_desc {
        image_type: CL_MEM_OBJECT_IMAGE2D,
        image_width: width as usize,
        image_height: height as usize,
        ..Default::default()
    };
    image_desc.set_packed_pitches(elem_size.into());
    // 外部内存的形状判定要的是"应用给的行距与层距"：这条入口的应用不给，按 0 判
    let ext_app_pitch = (0, 0);

    // 拷贝式的对象挂上 D3D9 一侧的暂存表面。只建表面，不拷贝
    if route == dx9::Route::CpuStaging {
        let Some(adapter) = &c.d3d9_adapter else {
            ext_mem_reject(
                object,
                "CL_CONTEXT_ADAPTER_D3D9_KHR",
                0,
                "the context has no D3D9 media adapter to build the staging surface on",
            );
            return Err(CL_INVALID_DX9_MEDIA_SURFACE_KHR);
        };
        let shadow = dx9::Shadow::cpu(
            object, adapter, surface, &desc, plane, width, height, flags,
        )?;
        d3d_mem.set_d3d9_shadow(Arc::new(shadow));
    }

    let mem = MemBase::new_image(
        c,
        None,
        flags,
        &format,
        image_desc,
        elem_size,
        ptr::null_mut(),
        props,
        Some(d3d_mem),
        ext_app_pitch,
        plane,
    )?;

    Ok(mem.into_cl())
}

// ---- cl_khr_dx9_media_sharing：acquire 与 release ------------------------------

// 上下文、同一上下文与记账：两个入口共用。队列的上下文没带 D3D9 适配器时按
// CL_INVALID_CONTEXT 拒绝（规范：context associated with command_queue was not created from
// a device that can share the media surface）
#[cfg(windows)]
fn check_d3d9_objects(
    q: &Arc<Queue>,
    object: &str,
    objs: &[Mem],
    acquire: bool,
) -> CLResult<()> {
    if q.context.d3d9_adapter.is_none() {
        ext_mem_reject(
            object,
            "CL_CONTEXT_ADAPTER_D3D9_KHR",
            0,
            "the context of the command queue was not created with a D3D9 media adapter",
        );
        return Err(CL_INVALID_CONTEXT);
    }

    if let Some(obj) = objs
        .iter()
        .find(|obj| !Arc::ptr_eq(&obj.context, &q.context))
    {
        ext_mem_reject(
            object,
            "memory object",
            &**obj as *const MemBase as usize as i64,
            "memory object is not from the context of the command queue",
        );
        return Err(CL_INVALID_CONTEXT);
    }

    let mut seen = HashSet::new();
    for obj in objs {
        let duplicate = !seen.insert(&**obj as *const MemBase as usize);
        dx9::check_state(object, obj, duplicate, acquire)?;
    }

    Ok(())
}

// acquire 与 release 成功入队后的一行：首个对象、对象数、同步路径与结果
#[cfg(windows)]
fn log_interop_result_d3d9(object: &str, objs: &[Mem], path: dx9::SyncPath) {
    eprintln!(
        "rusticl: cl_khr_dx9_media_sharing: {}: memory object = {} count = {} sync path = {} result = CL_SUCCESS",
        object,
        &*objs[0] as *const MemBase as usize,
        objs.len(),
        path.name(),
    );
}

// 拷贝式对象（CPU 暂存）：对象表里挂着 D3D9 拷贝状态的那些，连同 CL 一侧的对象
#[cfg(windows)]
fn d3d9_shadows(objs: &[Mem]) -> Vec<(dx9::ClObject, Arc<dx9::Shadow>)> {
    objs.iter()
        .filter_map(|obj| {
            obj.d3d9_shadow()
                .map(|shadow| (dx9::ClObject::of(obj), shadow.clone()))
        })
        .collect()
}

// 在一把 InteropLock 里把表里的对象依次拷入（acquire）或拷回（release）
#[cfg(windows)]
fn d3d9_copy_all(
    lock: &dx9::InteropLock,
    object: &str,
    shadows: &[(dx9::ClObject, Arc<dx9::Shadow>)],
    acquire: bool,
) -> CLResult<()> {
    for (_, shadow) in shadows {
        if acquire {
            lock.copy_in(object, shadow)?;
        } else {
            lock.copy_out(object, shadow)?;
        }
    }
    Ok(())
}

#[cfg(windows)]
#[cl_entrypoint(clEnqueueAcquireDX9MediaSurfacesKHR)]
fn enqueue_acquire_dx9_media_surfaces(
    command_queue: cl_command_queue,
    num_objects: cl_uint,
    mem_objects: *const cl_mem,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let object = "clEnqueueAcquireDX9MediaSurfacesKHR";
    dx9::feature_gate(object)?;
    let q = Queue::arc_from_raw(command_queue)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;
    let objs = interop_object_vec(object, num_objects, mem_objects)?;

    // 0 个对象且对象表为空：不同步、不改状态，回成功。应用要了事件时照样排一条空命令
    if objs.is_empty() {
        return create_and_queue(
            q,
            CL_COMMAND_ACQUIRE_DX9_MEDIA_SURFACES_KHR,
            evs,
            event,
            false,
            Box::new(|_, _| Ok(())),
        );
    }

    check_d3d9_objects(&q, object, &objs, true)?;

    let interop = q.context.d3d9_interop()?;

    // 拷贝式对象：D3D9 一侧的读回在本线程上持锁做完（GetRenderTargetData 加 LockRect），
    // CL 一侧的写入在这条命令执行时按队列顺序排在此后的内核之前
    let shadows = d3d9_shadows(&objs);
    if !shadows.is_empty() {
        let lock = interop.lock();
        d3d9_copy_all(&lock, object, &shadows, true)?;
    }

    // 事件查询这条路的代价：CPU 等到 D3D9 的命令做完。D3D9 一侧的调用在本线程（应用调用
    // acquire 的线程）上做：设备同一时刻只许一个线程调用
    if interop.path() == dx9::SyncPath::EventQuery {
        interop.lock().drain(object)?;
    }

    let cpu = shadows.clone();
    let write_cpu = move |ctx: &QueueContext| -> CLResult<()> {
        for (cl, shadow) in &cpu {
            shadow.write_cl(cl, ctx)?;
        }
        Ok(())
    };

    for obj in &objs {
        obj.set_acquired(true);
    }

    let res = create_and_queue(
        q,
        CL_COMMAND_ACQUIRE_DX9_MEDIA_SURFACES_KHR,
        evs,
        event,
        false,
        Box::new(move |_, ctx| write_cpu(&**ctx)),
    );

    if res.is_err() {
        for obj in &objs {
            obj.set_acquired(false);
        }
        return res;
    }

    log_interop_result_d3d9(object, &objs, interop.path());
    res
}

#[cfg(windows)]
#[cl_entrypoint(clEnqueueReleaseDX9MediaSurfacesKHR)]
fn enqueue_release_dx9_media_surfaces(
    command_queue: cl_command_queue,
    num_objects: cl_uint,
    mem_objects: *const cl_mem,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let object = "clEnqueueReleaseDX9MediaSurfacesKHR";
    dx9::feature_gate(object)?;
    let q = Queue::arc_from_raw(command_queue)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;
    let objs = interop_object_vec(object, num_objects, mem_objects)?;

    if objs.is_empty() {
        return create_and_queue(
            q,
            CL_COMMAND_RELEASE_DX9_MEDIA_SURFACES_KHR,
            evs,
            event,
            false,
            Box::new(|_, _| Ok(())),
        );
    }

    check_d3d9_objects(&q, object, &objs, false)?;

    let interop = q.context.d3d9_interop()?;
    let queue = q.clone();

    // 要拷回的拷贝式对象（CL_MEM_READ_ONLY 的不拷回）。CL 一侧的读回在这条命令执行时由
    // 队列工作线程做，本线程等它做完再把主机缓冲交给 D3D9
    let copies: Vec<(dx9::ClObject, Arc<dx9::Shadow>)> = d3d9_shadows(&objs)
        .into_iter()
        .filter(|(_, shadow)| shadow.copies_back())
        .collect();
    let cpu = copies.clone();
    let read_cpu = move |ctx: &QueueContext| -> CLResult<()> {
        for (cl, shadow) in &cpu {
            shadow.read_cl(cl, ctx)?;
        }
        Ok(())
    };

    // 读回单独一条内部命令，排在本命令之前：应用线程等的是它，不是本命令——本命令要等本次
    // 调用的等待表，而等待表里可能有应用在入口返回之后才置位的用户事件
    let read_back = d3d_read_back(
        &q,
        CL_COMMAND_BARRIER,
        Box::new(move |_, ctx| read_cpu(&**ctx)),
    );

    // 本次调用的等待表里有几项是用户事件：只用来写一行说明（入口不等等待表）
    let wait_list_user_events = evs.iter().filter(|ev| ev.is_user()).count() as u32;

    for obj in &objs {
        obj.set_acquired(false);
    }

    let res = create_and_queue(
        q,
        CL_COMMAND_RELEASE_DX9_MEDIA_SURFACES_KHR,
        evs,
        event,
        false,
        Box::new(|_, _| Ok(())),
    );

    if res.is_err() {
        for obj in &objs {
            obj.set_acquired(true);
        }
        return res;
    }

    // 提交：读回那条内部命令与本命令都交给队列工作线程，入口不等
    queue.flush(false)?;

    // 入口在应用线程上等什么：D3D9 没有栅栏，事件查询这条路与有要拷回的对象时都等本队列此前
    // 提交的工作；此后应用发出的 D3D9 命令不会读到旧内容，也不必在 D3D9 的设备上再排空
    let entry_wait = d3d_entry_wait(
        interop.path().wait_path(),
        !copies.is_empty(),
        false,
        wait_list_user_events,
    );
    if entry_wait == ENTRY_WAIT_PRIOR_WORK {
        let _ = read_back.wait();
    } else if wait_list_user_events != 0 {
        d3d_log_wait_list_skip(object, wait_list_user_events);
    }

    // 拷回：在入口返回之前排进 D3D9，release 事件在拷回之后才完成。读回没跑（此前的工作失败）
    // 时不拷回，D3D9 一侧的资源保持 acquire 之前的内容，理由与日志见 InteropLock::copy_out
    if !copies.is_empty() {
        let lock = interop.lock();
        d3d9_copy_all(&lock, object, &copies, false)?;
    }

    log_interop_result_d3d9(object, &objs, interop.path());
    Ok(())
}

#[cl_entrypoint(clGetSupportedImageFormats)]
fn get_supported_image_formats(
    context: cl_context,
    flags: cl_mem_flags,
    image_type: cl_mem_object_type,
    num_entries: cl_uint,
    image_formats: *mut cl_image_format,
    num_image_formats: *mut cl_uint,
) -> CLResult<()> {
    let c = Context::ref_from_raw(context)?;

    // CL_INVALID_VALUE if flags
    validate_mem_flags(flags, MemFlagValidationType::Plain)?;

    // or image_type are not valid
    if !image_type_valid(image_type) {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_VALUE ... if num_entries is 0 and image_formats is not NULL.
    if num_entries == 0 && !image_formats.is_null() {
        return Err(CL_INVALID_VALUE);
    }

    let mut res = Vec::<cl_image_format>::new();
    let filtered_flags = filter_image_access_flags(flags);
    for dev in &c.devs {
        for f in &dev.formats {
            let s = f.1.get(&image_type).unwrap_or(&0);

            if filtered_flags & s == filtered_flags {
                res.push(*f.0);
            }
        }
    }

    res.sort();
    res.dedup();

    debug_assert!(
        res.len() <= cl_uint::MAX as usize,
        "number of supported formats exceeds `cl_uint::MAX`"
    );

    // `num_image_formats` should be the full count of supported formats,
    // regardless of the value of `num_entries`. It may be null, in which case
    // it is ignored.
    // SAFETY: Callers are responsible for providing either a null pointer or
    // one for which a write of `size_of::<cl_uint>()` is valid.
    unsafe { num_image_formats.write_checked(res.len() as cl_uint) };

    // `image_formats` may be null, in which case it is ignored.
    let num_entries_to_write = cmp::min(res.len(), num_entries as usize);
    // SAFETY: Callers are responsible for providing either a null pointer or
    // one for which a write of `num_entries * size_of::<cl_image_format>()` is
    // valid. The validity of reading from `res` is guaranteed by the compiler.
    unsafe { image_formats.copy_from_checked(res.as_ptr(), num_entries_to_write) };

    Ok(())
}

#[cl_info_entrypoint(clGetSamplerInfo)]
unsafe impl CLInfo<cl_sampler_info> for cl_sampler {
    fn query(&self, q: cl_sampler_info, v: CLInfoValue) -> CLResult<CLInfoRes> {
        let sampler = Sampler::ref_from_raw(*self)?;
        match q {
            CL_SAMPLER_ADDRESSING_MODE => v.write::<cl_addressing_mode>(sampler.addressing_mode),
            CL_SAMPLER_CONTEXT => {
                // Note we use as_ptr here which doesn't increase the reference count.
                let ptr = Arc::as_ptr(&sampler.context);
                v.write::<cl_context>(cl_context::from_ptr(ptr))
            }
            CL_SAMPLER_FILTER_MODE => v.write::<cl_filter_mode>(sampler.filter_mode),
            CL_SAMPLER_NORMALIZED_COORDS => v.write::<bool>(sampler.normalized_coords),
            CL_SAMPLER_REFERENCE_COUNT => v.write::<cl_uint>(Sampler::refcnt(*self)?),
            CL_SAMPLER_PROPERTIES => v.write::<&Properties<cl_sampler_properties>>(&sampler.props),
            // CL_INVALID_VALUE if param_name is not one of the supported values
            _ => Err(CL_INVALID_VALUE),
        }
    }
}

fn create_sampler_impl(
    context: cl_context,
    normalized_coords: cl_bool,
    addressing_mode: cl_addressing_mode,
    filter_mode: cl_filter_mode,
    props: Properties<cl_sampler_properties>,
) -> CLResult<cl_sampler> {
    let c = Context::arc_from_raw(context)?;

    // CL_INVALID_OPERATION if images are not supported by any device associated with context (i.e.
    // CL_DEVICE_IMAGE_SUPPORT specified in the Device Queries table is CL_FALSE).
    c.devs
        .iter()
        .find(|d| d.caps.has_images)
        .ok_or(CL_INVALID_OPERATION)?;

    // CL_INVALID_VALUE if addressing_mode, filter_mode, normalized_coords or a combination of these
    // arguements are not valid.
    validate_addressing_mode(addressing_mode)?;
    validate_filter_mode(filter_mode)?;

    let sampler = Sampler::new(
        c,
        check_cl_bool(normalized_coords).ok_or(CL_INVALID_VALUE)?,
        addressing_mode,
        filter_mode,
        props,
    );
    Ok(sampler.into_cl())
}

#[cl_entrypoint(clCreateSampler)]
fn create_sampler(
    context: cl_context,
    normalized_coords: cl_bool,
    addressing_mode: cl_addressing_mode,
    filter_mode: cl_filter_mode,
) -> CLResult<cl_sampler> {
    create_sampler_impl(
        context,
        normalized_coords,
        addressing_mode,
        filter_mode,
        Properties::default(),
    )
}

#[cl_entrypoint(clCreateSamplerWithProperties)]
fn create_sampler_with_properties(
    context: cl_context,
    sampler_properties: *const cl_sampler_properties,
) -> CLResult<cl_sampler> {
    let mut normalized_coords = CL_TRUE;
    let mut addressing_mode = CL_ADDRESS_CLAMP;
    let mut filter_mode = CL_FILTER_NEAREST;

    // CL_INVALID_VALUE if the same property name is specified more than once.
    // SAFETY: sampler_properties is a 0 terminated array by spec.
    let sampler_properties =
        unsafe { Properties::new(sampler_properties) }.ok_or(CL_INVALID_VALUE)?;
    for (&key, &val) in sampler_properties.iter() {
        match u32::try_from(key).or(Err(CL_INVALID_VALUE))? {
            CL_SAMPLER_ADDRESSING_MODE => {
                addressing_mode = cl_addressing_mode::try_from(val).or(Err(CL_INVALID_VALUE))?
            }
            CL_SAMPLER_FILTER_MODE => {
                filter_mode = cl_filter_mode::try_from(val).or(Err(CL_INVALID_VALUE))?
            }
            CL_SAMPLER_NORMALIZED_COORDS => {
                normalized_coords = cl_bool::try_from(val).or(Err(CL_INVALID_VALUE))?
            }
            // CL_INVALID_VALUE if the property name in sampler_properties is not a supported
            // property name
            _ => return Err(CL_INVALID_VALUE),
        }
    }

    create_sampler_impl(
        context,
        normalized_coords,
        addressing_mode,
        filter_mode,
        sampler_properties,
    )
}

#[cl_entrypoint(clRetainSampler)]
fn retain_sampler(sampler: cl_sampler) -> CLResult<()> {
    Sampler::retain(sampler)
}

#[cl_entrypoint(clReleaseSampler)]
fn release_sampler(sampler: cl_sampler) -> CLResult<()> {
    Sampler::release(sampler)
}

#[cl_entrypoint(clEnqueueReadBuffer)]
fn enqueue_read_buffer(
    command_queue: cl_command_queue,
    buffer: cl_mem,
    blocking_read: cl_bool,
    offset: usize,
    cb: usize,
    ptr: *mut ::std::os::raw::c_void,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let b = Buffer::arc_from_raw(buffer)?;
    let block = check_cl_bool(blocking_read).ok_or(CL_INVALID_VALUE)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    // CL_INVALID_VALUE if the region being read or written specified by (offset, size) is out of
    // bounds or if ptr is a NULL value.
    if offset + cb > b.size || ptr.is_null() {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_CONTEXT if the context associated with command_queue and buffer are not the same
    if b.context != q.context {
        return Err(CL_INVALID_CONTEXT);
    }

    // CL_INVALID_OPERATION if clEnqueueReadBuffer is called on buffer which has been created with
    // CL_MEM_HOST_WRITE_ONLY or CL_MEM_HOST_NO_ACCESS.
    if bit_check(b.flags, CL_MEM_HOST_WRITE_ONLY | CL_MEM_HOST_NO_ACCESS) {
        return Err(CL_INVALID_OPERATION);
    }

    // SAFETY: it's required that applications do not cause data races
    let ptr = unsafe { MutMemoryPtr::from_ptr(ptr) };
    create_and_queue(
        q,
        CL_COMMAND_READ_BUFFER,
        evs,
        event,
        block,
        Box::new(move |_, ctx| b.read(ctx, offset, ptr, cb)),
    )

    // TODO
    // CL_MISALIGNED_SUB_BUFFER_OFFSET if buffer is a sub-buffer object and offset specified when the sub-buffer object is created is not aligned to CL_DEVICE_MEM_BASE_ADDR_ALIGN value for device associated with queue.
}

#[cl_entrypoint(clEnqueueWriteBuffer)]
fn enqueue_write_buffer(
    command_queue: cl_command_queue,
    buffer: cl_mem,
    blocking_write: cl_bool,
    offset: usize,
    cb: usize,
    ptr: *const ::std::os::raw::c_void,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let b = Buffer::arc_from_raw(buffer)?;
    let block = check_cl_bool(blocking_write).ok_or(CL_INVALID_VALUE)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    // CL_INVALID_VALUE if the region being read or written specified by (offset, size) is out of
    // bounds or if ptr is a NULL value.
    if offset + cb > b.size || ptr.is_null() {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_CONTEXT if the context associated with command_queue and buffer are not the same
    if b.context != q.context {
        return Err(CL_INVALID_CONTEXT);
    }

    // CL_INVALID_OPERATION if clEnqueueWriteBuffer is called on buffer which has been created with
    // CL_MEM_HOST_READ_ONLY or CL_MEM_HOST_NO_ACCESS.
    // CL_INVALID_OPERATION if clEnqueueWriteBuffer is called on buffer which has been created with
    // CL_MEM_IMMUTABLE_EXT.
    if bit_check(
        b.flags,
        CL_MEM_HOST_READ_ONLY | CL_MEM_HOST_NO_ACCESS | CL_MEM_IMMUTABLE_EXT,
    ) {
        return Err(CL_INVALID_OPERATION);
    }

    // SAFETY: it's required that applications do not cause data races
    let ptr = unsafe { ConstMemoryPtr::from_ptr(ptr) };
    create_and_queue(
        q,
        CL_COMMAND_WRITE_BUFFER,
        evs,
        event,
        block,
        Box::new(move |_, ctx| b.write(ctx, offset, ptr, cb)),
    )

    // TODO
    // CL_MISALIGNED_SUB_BUFFER_OFFSET if buffer is a sub-buffer object and offset specified when the sub-buffer object is created is not aligned to CL_DEVICE_MEM_BASE_ADDR_ALIGN value for device associated with queue.
}

#[cl_entrypoint(clEnqueueCopyBuffer)]
fn enqueue_copy_buffer(
    command_queue: cl_command_queue,
    src_buffer: cl_mem,
    dst_buffer: cl_mem,
    src_offset: usize,
    dst_offset: usize,
    size: usize,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let src = Buffer::arc_from_raw(src_buffer)?;
    let dst = Buffer::arc_from_raw(dst_buffer)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    // CL_INVALID_CONTEXT if the context associated with command_queue, src_buffer and dst_buffer
    // are not the same
    if q.context != src.context || q.context != dst.context {
        return Err(CL_INVALID_CONTEXT);
    }

    // CL_INVALID_OPERATION if dst_buffer was created with CL_MEM_IMMUTABLE_EXT.
    if bit_check(dst.flags, CL_MEM_IMMUTABLE_EXT) {
        return Err(CL_INVALID_OPERATION);
    }

    // CL_INVALID_VALUE if src_offset, dst_offset, size, src_offset + size or dst_offset + size
    // require accessing elements outside the src_buffer and dst_buffer buffer objects respectively.
    if src_offset + size > src.size || dst_offset + size > dst.size {
        return Err(CL_INVALID_VALUE);
    }

    // CL_MEM_COPY_OVERLAP if src_buffer and dst_buffer are the same buffer or sub-buffer object
    // and the source and destination regions overlap or if src_buffer and dst_buffer are different
    // sub-buffers of the same associated buffer object and they overlap. The regions overlap if
    // src_offset ≤ dst_offset ≤ src_offset + size - 1 or if dst_offset ≤ src_offset ≤ dst_offset + size - 1.
    if src.backing_memory_eq(&dst) {
        let src_offset = src_offset + src.offset();
        let dst_offset = dst_offset + dst.offset();

        if (src_offset <= dst_offset && dst_offset < src_offset + size)
            || (dst_offset <= src_offset && src_offset < dst_offset + size)
        {
            return Err(CL_MEM_COPY_OVERLAP);
        }
    }

    create_and_queue(
        q,
        CL_COMMAND_COPY_BUFFER,
        evs,
        event,
        false,
        Box::new(move |_, ctx| src.copy_to_buffer(ctx, &dst, src_offset, dst_offset, size)),
    )

    // TODO
    //• CL_MISALIGNED_SUB_BUFFER_OFFSET if src_buffer is a sub-buffer object and offset specified when the sub-buffer object is created is not aligned to CL_DEVICE_MEM_BASE_ADDR_ALIGN value for device associated with queue.
    //• CL_MISALIGNED_SUB_BUFFER_OFFSET if dst_buffer is a sub-buffer object and offset specified when the sub-buffer object is created is not aligned to CL_DEVICE_MEM_BASE_ADDR_ALIGN value for device associated with queue.
    //• CL_MEM_OBJECT_ALLOCATION_FAILURE if there is a failure to allocate memory for data store associated with src_buffer or dst_buffer.
}

#[cl_entrypoint(clEnqueueReadBufferRect)]
fn enqueue_read_buffer_rect(
    command_queue: cl_command_queue,
    buffer: cl_mem,
    blocking_read: cl_bool,
    buffer_origin: *const usize,
    host_origin: *const usize,
    region: *const usize,
    mut buffer_row_pitch: usize,
    mut buffer_slice_pitch: usize,
    mut host_row_pitch: usize,
    mut host_slice_pitch: usize,
    ptr: *mut ::std::os::raw::c_void,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let block = check_cl_bool(blocking_read).ok_or(CL_INVALID_VALUE)?;
    let q = Queue::arc_from_raw(command_queue)?;
    let buf = Buffer::arc_from_raw(buffer)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    // CL_INVALID_OPERATION if clEnqueueReadBufferRect is called on buffer which has been created
    // with CL_MEM_HOST_WRITE_ONLY or CL_MEM_HOST_NO_ACCESS.
    if bit_check(buf.flags, CL_MEM_HOST_WRITE_ONLY | CL_MEM_HOST_NO_ACCESS) {
        return Err(CL_INVALID_OPERATION);
    }

    // CL_INVALID_VALUE if buffer_origin, host_origin, or region is NULL.
    if buffer_origin.is_null() ||
      host_origin.is_null() ||
      region.is_null() ||
      // CL_INVALID_VALUE if ptr is NULL.
      ptr.is_null()
    {
        return Err(CL_INVALID_VALUE);
    }

    let r = unsafe { CLVec::from_raw(region) };
    let buf_ori = unsafe { CLVec::from_raw(buffer_origin) };
    let host_ori = unsafe { CLVec::from_raw(host_origin) };

    // CL_INVALID_VALUE if any region array element is 0.
    if r.contains(&0) ||
      // CL_INVALID_VALUE if buffer_row_pitch is not 0 and is less than region[0].
      buffer_row_pitch != 0 && buffer_row_pitch < r[0] ||
      // CL_INVALID_VALUE if host_row_pitch is not 0 and is less than region[0].
      host_row_pitch != 0 && host_row_pitch < r[0]
    {
        return Err(CL_INVALID_VALUE);
    }

    // If buffer_row_pitch is 0, buffer_row_pitch is computed as region[0].
    if buffer_row_pitch == 0 {
        buffer_row_pitch = r[0];
    }

    // If host_row_pitch is 0, host_row_pitch is computed as region[0].
    if host_row_pitch == 0 {
        host_row_pitch = r[0];
    }

    // CL_INVALID_VALUE if buffer_slice_pitch is not 0 and is less than region[1] × buffer_row_pitch and not a multiple of buffer_row_pitch.
    if buffer_slice_pitch != 0 && buffer_slice_pitch < r[1] * buffer_row_pitch && buffer_slice_pitch % buffer_row_pitch != 0 ||
      // CL_INVALID_VALUE if host_slice_pitch is not 0 and is less than region[1] × host_row_pitch and not a multiple of host_row_pitch.
      host_slice_pitch != 0 && host_slice_pitch < r[1] * host_row_pitch && host_slice_pitch % host_row_pitch != 0
    {
        return Err(CL_INVALID_VALUE);
    }

    // If buffer_slice_pitch is 0, buffer_slice_pitch is computed as region[1] × buffer_row_pitch.
    if buffer_slice_pitch == 0 {
        buffer_slice_pitch = r[1] * buffer_row_pitch;
    }

    // If host_slice_pitch is 0, host_slice_pitch is computed as region[1] × host_row_pitch.
    if host_slice_pitch == 0 {
        host_slice_pitch = r[1] * host_row_pitch
    }

    // CL_INVALID_VALUE if the region being read or written specified by (buffer_origin, region,
    // buffer_row_pitch, buffer_slice_pitch) is out of bounds.
    if CLVec::calc_size(r + buf_ori, [1, buffer_row_pitch, buffer_slice_pitch]) > buf.size {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_CONTEXT if the context associated with command_queue and buffer are not the same
    if q.context != buf.context {
        return Err(CL_INVALID_CONTEXT);
    }

    // SAFETY: it's required that applications do not cause data races
    let ptr = unsafe { MutMemoryPtr::from_ptr(ptr) };
    create_and_queue(
        q,
        CL_COMMAND_READ_BUFFER_RECT,
        evs,
        event,
        block,
        Box::new(move |_, ctx| {
            buf.read_rect(
                ptr,
                ctx,
                &r,
                &buf_ori,
                buffer_row_pitch,
                buffer_slice_pitch,
                &host_ori,
                host_row_pitch,
                host_slice_pitch,
            )
        }),
    )

    // TODO
    // CL_MISALIGNED_SUB_BUFFER_OFFSET if buffer is a sub-buffer object and offset specified when the sub-buffer object is created is not aligned to CL_DEVICE_MEM_BASE_ADDR_ALIGN value for device associated with queue.
}

#[cl_entrypoint(clEnqueueWriteBufferRect)]
fn enqueue_write_buffer_rect(
    command_queue: cl_command_queue,
    buffer: cl_mem,
    blocking_write: cl_bool,
    buffer_origin: *const usize,
    host_origin: *const usize,
    region: *const usize,
    mut buffer_row_pitch: usize,
    mut buffer_slice_pitch: usize,
    mut host_row_pitch: usize,
    mut host_slice_pitch: usize,
    ptr: *const ::std::os::raw::c_void,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let block = check_cl_bool(blocking_write).ok_or(CL_INVALID_VALUE)?;
    let q = Queue::arc_from_raw(command_queue)?;
    let buf = Buffer::arc_from_raw(buffer)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    // CL_INVALID_OPERATION if clEnqueueWriteBufferRect is called on buffer which has been created
    // with CL_MEM_HOST_READ_ONLY or CL_MEM_HOST_NO_ACCESS.
    // CL_INVALID_OPERATION if clEnqueueWriteBufferRect is called on buffer which has been created
    // with CL_MEM_IMMUTABLE_EXT.
    if bit_check(
        buf.flags,
        CL_MEM_HOST_READ_ONLY | CL_MEM_HOST_NO_ACCESS | CL_MEM_IMMUTABLE_EXT,
    ) {
        return Err(CL_INVALID_OPERATION);
    }

    // CL_INVALID_VALUE if buffer_origin, host_origin, or region is NULL.
    if buffer_origin.is_null() ||
      host_origin.is_null() ||
      region.is_null() ||
      // CL_INVALID_VALUE if ptr is NULL.
      ptr.is_null()
    {
        return Err(CL_INVALID_VALUE);
    }

    let r = unsafe { CLVec::from_raw(region) };
    let buf_ori = unsafe { CLVec::from_raw(buffer_origin) };
    let host_ori = unsafe { CLVec::from_raw(host_origin) };

    // CL_INVALID_VALUE if any region array element is 0.
    if r.contains(&0) ||
      // CL_INVALID_VALUE if buffer_row_pitch is not 0 and is less than region[0].
      buffer_row_pitch != 0 && buffer_row_pitch < r[0] ||
      // CL_INVALID_VALUE if host_row_pitch is not 0 and is less than region[0].
      host_row_pitch != 0 && host_row_pitch < r[0]
    {
        return Err(CL_INVALID_VALUE);
    }

    // If buffer_row_pitch is 0, buffer_row_pitch is computed as region[0].
    if buffer_row_pitch == 0 {
        buffer_row_pitch = r[0];
    }

    // If host_row_pitch is 0, host_row_pitch is computed as region[0].
    if host_row_pitch == 0 {
        host_row_pitch = r[0];
    }

    // CL_INVALID_VALUE if buffer_slice_pitch is not 0 and is less than region[1] × buffer_row_pitch and not a multiple of buffer_row_pitch.
    if buffer_slice_pitch != 0 && buffer_slice_pitch < r[1] * buffer_row_pitch && buffer_slice_pitch % buffer_row_pitch != 0 ||
      // CL_INVALID_VALUE if host_slice_pitch is not 0 and is less than region[1] × host_row_pitch and not a multiple of host_row_pitch.
      host_slice_pitch != 0 && host_slice_pitch < r[1] * host_row_pitch && host_slice_pitch % host_row_pitch != 0
    {
        return Err(CL_INVALID_VALUE);
    }

    // If buffer_slice_pitch is 0, buffer_slice_pitch is computed as region[1] × buffer_row_pitch.
    if buffer_slice_pitch == 0 {
        buffer_slice_pitch = r[1] * buffer_row_pitch;
    }

    // If host_slice_pitch is 0, host_slice_pitch is computed as region[1] × host_row_pitch.
    if host_slice_pitch == 0 {
        host_slice_pitch = r[1] * host_row_pitch
    }

    // CL_INVALID_VALUE if the region being read or written specified by (buffer_origin, region,
    // buffer_row_pitch, buffer_slice_pitch) is out of bounds.
    if CLVec::calc_size(r + buf_ori, [1, buffer_row_pitch, buffer_slice_pitch]) > buf.size {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_CONTEXT if the context associated with command_queue and buffer are not the same
    if q.context != buf.context {
        return Err(CL_INVALID_CONTEXT);
    }

    // SAFETY: it's required that applications do not cause data races
    let ptr = unsafe { ConstMemoryPtr::from_ptr(ptr) };
    create_and_queue(
        q,
        CL_COMMAND_WRITE_BUFFER_RECT,
        evs,
        event,
        block,
        Box::new(move |_, ctx| {
            buf.write_rect(
                ptr,
                ctx,
                &r,
                &host_ori,
                host_row_pitch,
                host_slice_pitch,
                &buf_ori,
                buffer_row_pitch,
                buffer_slice_pitch,
            )
        }),
    )

    // TODO
    // CL_MISALIGNED_SUB_BUFFER_OFFSET if buffer is a sub-buffer object and offset specified when the sub-buffer object is created is not aligned to CL_DEVICE_MEM_BASE_ADDR_ALIGN value for device associated with queue.
}

#[cl_entrypoint(clEnqueueCopyBufferRect)]
fn enqueue_copy_buffer_rect(
    command_queue: cl_command_queue,
    src_buffer: cl_mem,
    dst_buffer: cl_mem,
    src_origin: *const usize,
    dst_origin: *const usize,
    region: *const usize,
    mut src_row_pitch: usize,
    mut src_slice_pitch: usize,
    mut dst_row_pitch: usize,
    mut dst_slice_pitch: usize,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let src = Buffer::arc_from_raw(src_buffer)?;
    let dst = Buffer::arc_from_raw(dst_buffer)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    // CL_INVALID_VALUE if src_origin, dst_origin, or region is NULL.
    if src_origin.is_null() || dst_origin.is_null() || region.is_null() {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_OPERATION if dst_buffer was created with CL_MEM_IMMUTABLE_EXT.
    if bit_check(dst.flags, CL_MEM_IMMUTABLE_EXT) {
        return Err(CL_INVALID_OPERATION);
    }

    let r = unsafe { CLVec::from_raw(region) };
    let src_ori = unsafe { CLVec::from_raw(src_origin) };
    let dst_ori = unsafe { CLVec::from_raw(dst_origin) };

    // CL_INVALID_VALUE if any region array element is 0.
    if r.contains(&0) ||
      // CL_INVALID_VALUE if src_row_pitch is not 0 and is less than region[0].
      src_row_pitch != 0 && src_row_pitch < r[0] ||
      // CL_INVALID_VALUE if dst_row_pitch is not 0 and is less than region[0].
      dst_row_pitch != 0 && dst_row_pitch < r[0]
    {
        return Err(CL_INVALID_VALUE);
    }

    // If src_row_pitch is 0, src_row_pitch is computed as region[0].
    if src_row_pitch == 0 {
        src_row_pitch = r[0];
    }

    // If dst_row_pitch is 0, dst_row_pitch is computed as region[0].
    if dst_row_pitch == 0 {
        dst_row_pitch = r[0];
    }

    // CL_INVALID_VALUE if src_slice_pitch is not 0 and is less than region[1] × src_row_pitch
    if src_slice_pitch != 0 && src_slice_pitch < r[1] * src_row_pitch ||
      // CL_INVALID_VALUE if dst_slice_pitch is not 0 and is less than region[1] × dst_row_pitch
      dst_slice_pitch != 0 && dst_slice_pitch < r[1] * dst_row_pitch ||
      // if src_slice_pitch is not 0 and is not a multiple of src_row_pitch.
      src_slice_pitch != 0 && src_slice_pitch % src_row_pitch != 0 ||
      // if dst_slice_pitch is not 0 and is not a multiple of dst_row_pitch.
      dst_slice_pitch != 0 && dst_slice_pitch % dst_row_pitch != 0
    {
        return Err(CL_INVALID_VALUE);
    }

    // If src_slice_pitch is 0, src_slice_pitch is computed as region[1] × src_row_pitch.
    if src_slice_pitch == 0 {
        src_slice_pitch = r[1] * src_row_pitch;
    }

    // If dst_slice_pitch is 0, dst_slice_pitch is computed as region[1] × dst_row_pitch.
    if dst_slice_pitch == 0 {
        dst_slice_pitch = r[1] * dst_row_pitch;
    }

    // CL_INVALID_VALUE if src_buffer and dst_buffer are the same buffer object and src_slice_pitch
    // is not equal to dst_slice_pitch and src_row_pitch is not equal to dst_row_pitch.
    if src_buffer == dst_buffer
        && src_slice_pitch != dst_slice_pitch
        && src_row_pitch != dst_row_pitch
    {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_VALUE if (src_origin, region, src_row_pitch, src_slice_pitch) or (dst_origin,
    // region, dst_row_pitch, dst_slice_pitch) require accessing elements outside the src_buffer
    // and dst_buffer buffer objects respectively.
    if CLVec::calc_size(r + src_ori, [1, src_row_pitch, src_slice_pitch]) > src.size
        || CLVec::calc_size(r + dst_ori, [1, dst_row_pitch, dst_slice_pitch]) > dst.size
    {
        return Err(CL_INVALID_VALUE);
    }

    // CL_MEM_COPY_OVERLAP if src_buffer and dst_buffer are the same buffer or sub-buffer object and
    // the source and destination regions overlap or if src_buffer and dst_buffer are different
    // sub-buffers of the same associated buffer object and they overlap.
    if src.backing_memory_eq(&dst)
        && check_copy_overlap(
            &src_ori,
            src.offset(),
            &dst_ori,
            dst.offset(),
            &r,
            src_row_pitch,
            src_slice_pitch,
        )
    {
        return Err(CL_MEM_COPY_OVERLAP);
    }

    // CL_INVALID_CONTEXT if the context associated with command_queue, src_buffer and dst_buffer
    // are not the same
    if src.context != q.context || dst.context != q.context {
        return Err(CL_INVALID_CONTEXT);
    }

    create_and_queue(
        q,
        CL_COMMAND_COPY_BUFFER_RECT,
        evs,
        event,
        false,
        Box::new(move |_, ctx| {
            src.copy_rect(
                &dst,
                ctx,
                &r,
                &src_ori,
                src_row_pitch,
                src_slice_pitch,
                &dst_ori,
                dst_row_pitch,
                dst_slice_pitch,
            )
        }),
    )

    // TODO
    // CL_MISALIGNED_SUB_BUFFER_OFFSET if src_buffer is a sub-buffer object and offset specified when the sub-buffer object is created is not aligned to CL_DEVICE_MEM_BASE_ADDR_ALIGN value for device associated with queue.
}

#[cl_entrypoint(clEnqueueFillBuffer)]
fn enqueue_fill_buffer(
    command_queue: cl_command_queue,
    buffer: cl_mem,
    pattern: *const ::std::os::raw::c_void,
    pattern_size: usize,
    offset: usize,
    size: usize,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let b = Buffer::arc_from_raw(buffer)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    // CL_INVALID_OPERATION if buffer was created with CL_MEM_IMMUTABLE_EXT.
    if bit_check(b.flags, CL_MEM_IMMUTABLE_EXT) {
        return Err(CL_INVALID_OPERATION);
    }

    // CL_INVALID_VALUE if offset or offset + size require accessing elements outside the buffer
    // buffer object respectively.
    if offset + size > b.size {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_VALUE if pattern is NULL or if pattern_size is 0 or if pattern_size is not one of
    // { 1, 2, 4, 8, 16, 32, 64, 128 }.
    if pattern.is_null() || pattern_size.count_ones() != 1 || pattern_size > 128 {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_VALUE if offset and size are not a multiple of pattern_size.
    if offset % pattern_size != 0 || size % pattern_size != 0 {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_CONTEXT if the context associated with command_queue and buffer are not the same
    if b.context != q.context {
        return Err(CL_INVALID_CONTEXT);
    }

    // The caller may free `pattern` once the `clEnqueueFillBuffer()` call
    // returns, so we need to duplicate its contents to hold onto.
    // SAFETY: `cl_slice::from_raw_parts()` verifies the testable invariants of
    // `slice::from_raw_parts()`. The caller is responsible for providing a
    // pointer to appropriately-sized, initialized memory.
    let pattern = unsafe { cl_slice::from_raw_parts(pattern.cast(), pattern_size)? }.to_vec();
    create_and_queue(
        q,
        CL_COMMAND_FILL_BUFFER,
        evs,
        event,
        false,
        Box::new(move |_, ctx| b.fill(ctx, &pattern, offset, size)),
    )

    // TODO
    //• CL_MISALIGNED_SUB_BUFFER_OFFSET if buffer is a sub-buffer object and offset specified when the sub-buffer object is created is not aligned to CL_DEVICE_MEM_BASE_ADDR_ALIGN value for device associated with queue.
    //• CL_MEM_OBJECT_ALLOCATION_FAILURE if there is a failure to allocate memory for data store associated with buffer.
}

#[cl_entrypoint(clEnqueueMapBuffer)]
fn enqueue_map_buffer(
    command_queue: cl_command_queue,
    buffer: cl_mem,
    blocking_map: cl_bool,
    map_flags: cl_map_flags,
    offset: usize,
    size: usize,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<*mut c_void> {
    let q = Queue::arc_from_raw(command_queue)?;
    let b = Buffer::arc_from_raw(buffer)?;
    let block = check_cl_bool(blocking_map).ok_or(CL_INVALID_VALUE)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    validate_map_flags(&b, map_flags)?;

    // CL_INVALID_VALUE if region being mapped given by (offset, size) is out of bounds or if size
    // is 0
    if offset >= b.size || size > b.size - offset || size == 0 {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_CONTEXT if context associated with command_queue and buffer are not the same
    if b.context != q.context {
        return Err(CL_INVALID_CONTEXT);
    }

    let ptr = b.map(size, offset, map_flags != CL_MAP_READ.into())?;
    create_and_queue(
        q,
        CL_COMMAND_MAP_BUFFER,
        evs,
        event,
        block,
        Box::new(move |_, ctx| {
            if map_flags != CL_MAP_WRITE_INVALIDATE_REGION.into() {
                b.sync_map(ctx, ptr)
            } else {
                Ok(())
            }
        }),
    )?;

    Ok(ptr.as_ptr())

    // TODO
    // CL_MISALIGNED_SUB_BUFFER_OFFSET if buffer is a sub-buffer object and offset specified when the sub-buffer object is created is not aligned to CL_DEVICE_MEM_BASE_ADDR_ALIGN value for the device associated with queue. This error code is missing before version 1.1.
    // CL_MAP_FAILURE if there is a failure to map the requested region into the host address space. This error cannot occur for buffer objects created with CL_MEM_USE_HOST_PTR or CL_MEM_ALLOC_HOST_PTR.
    // CL_INVALID_OPERATION if mapping would lead to overlapping regions being mapped for writing.
}

#[cl_entrypoint(clEnqueueReadImage)]
fn enqueue_read_image(
    command_queue: cl_command_queue,
    image: cl_mem,
    blocking_read: cl_bool,
    origin: *const usize,
    region: *const usize,
    mut row_pitch: usize,
    mut slice_pitch: usize,
    ptr: *mut ::std::os::raw::c_void,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let i = Image::arc_from_raw(image)?;
    let block = check_cl_bool(blocking_read).ok_or(CL_INVALID_VALUE)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;
    let pixel_size = i.image_format.pixel_size().unwrap() as usize;

    // CL_INVALID_CONTEXT if the context associated with command_queue and image are not the same
    if i.context != q.context {
        return Err(CL_INVALID_CONTEXT);
    }

    // CL_INVALID_OPERATION if clEnqueueReadImage is called on image which has been created with
    // CL_MEM_HOST_WRITE_ONLY or CL_MEM_HOST_NO_ACCESS.
    if bit_check(i.flags, CL_MEM_HOST_WRITE_ONLY | CL_MEM_HOST_NO_ACCESS) {
        return Err(CL_INVALID_OPERATION);
    }

    // Not supported with depth stencil or msaa images.
    if i.image_format.image_channel_order == CL_DEPTH_STENCIL || i.image_desc.num_samples > 0 {
        return Err(CL_INVALID_OPERATION);
    }

    // CL_INVALID_VALUE if origin or region is NULL.
    // CL_INVALID_VALUE if ptr is NULL.
    if origin.is_null() || region.is_null() || ptr.is_null() {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_VALUE if image is a 1D or 2D image and slice_pitch or input_slice_pitch is not 0.
    if !i.image_desc.has_slice() && slice_pitch != 0 {
        return Err(CL_INVALID_VALUE);
    }

    let r = unsafe { CLVec::from_raw(region) };
    let o = unsafe { CLVec::from_raw(origin) };

    // CL_INVALID_VALUE if the region being read or written specified by origin and region is out of
    // bounds.
    // CL_INVALID_VALUE if values in origin and region do not follow rules described in the argument
    // description for origin and region.
    validate_image_bounds(&i, o, r)?;

    // If row_pitch (or input_row_pitch) is set to 0, the appropriate row pitch is calculated based
    // on the size of each element in bytes multiplied by width.
    if row_pitch == 0 {
        row_pitch = r[0] * pixel_size;
    }

    // If slice_pitch (or input_slice_pitch) is set to 0, the appropriate slice pitch is calculated
    // based on the row_pitch × height.
    if slice_pitch == 0 {
        slice_pitch = row_pitch * r[1];
    }

    // SAFETY: it's required that applications do not cause data races
    let ptr = unsafe { MutMemoryPtr::from_ptr(ptr) };
    create_and_queue(
        q,
        CL_COMMAND_READ_IMAGE,
        evs,
        event,
        block,
        Box::new(move |_, ctx| i.read(ptr, ctx, &r, &o, row_pitch, slice_pitch)),
    )

    //• CL_INVALID_IMAGE_SIZE if image dimensions (image width, height, specified or compute row and/or slice pitch) for image are not supported by device associated with queue.
    //• CL_IMAGE_FORMAT_NOT_SUPPORTED if image format (image channel order and data type) for image are not supported by device associated with queue.
    //• CL_INVALID_OPERATION if the device associated with command_queue does not support images (i.e. CL_DEVICE_IMAGE_SUPPORT specified in the Device Queries table is CL_FALSE).
}

#[cl_entrypoint(clEnqueueWriteImage)]
fn enqueue_write_image(
    command_queue: cl_command_queue,
    image: cl_mem,
    blocking_write: cl_bool,
    origin: *const usize,
    region: *const usize,
    mut row_pitch: usize,
    mut slice_pitch: usize,
    ptr: *const ::std::os::raw::c_void,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let i = Image::arc_from_raw(image)?;
    let block = check_cl_bool(blocking_write).ok_or(CL_INVALID_VALUE)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;
    let pixel_size = i.image_format.pixel_size().unwrap() as usize;

    // CL_INVALID_CONTEXT if the context associated with command_queue and image are not the same
    if i.context != q.context {
        return Err(CL_INVALID_CONTEXT);
    }

    // CL_INVALID_OPERATION if clEnqueueWriteImage is called on image which has been created with
    // CL_MEM_HOST_READ_ONLY or CL_MEM_HOST_NO_ACCESS.
    // CL_INVALID_OPERATION if clEnqueueWriteImage is called on image which has been created with
    // CL_MEM_IMMUTABLE_EXT.
    if bit_check(
        i.flags,
        CL_MEM_HOST_READ_ONLY | CL_MEM_HOST_NO_ACCESS | CL_MEM_IMMUTABLE_EXT,
    ) {
        return Err(CL_INVALID_OPERATION);
    }

    // Not supported with depth stencil or msaa images.
    if i.image_format.image_channel_order == CL_DEPTH_STENCIL || i.image_desc.num_samples > 0 {
        return Err(CL_INVALID_OPERATION);
    }

    // CL_INVALID_VALUE if origin or region is NULL.
    // CL_INVALID_VALUE if ptr is NULL.
    if origin.is_null() || region.is_null() || ptr.is_null() {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_VALUE if image is a 1D or 2D image and slice_pitch or input_slice_pitch is not 0.
    if !i.image_desc.has_slice() && slice_pitch != 0 {
        return Err(CL_INVALID_VALUE);
    }

    let r = unsafe { CLVec::from_raw(region) };
    let o = unsafe { CLVec::from_raw(origin) };

    // CL_INVALID_VALUE if the region being read or written specified by origin and region is out of
    // bounds.
    // CL_INVALID_VALUE if values in origin and region do not follow rules described in the argument
    // description for origin and region.
    validate_image_bounds(&i, o, r)?;

    // If row_pitch (or input_row_pitch) is set to 0, the appropriate row pitch is calculated based
    // on the size of each element in bytes multiplied by width.
    if row_pitch == 0 {
        row_pitch = r[0] * pixel_size;
    }

    // If slice_pitch (or input_slice_pitch) is set to 0, the appropriate slice pitch is calculated
    // based on the row_pitch × height.
    if slice_pitch == 0 {
        slice_pitch = row_pitch * r[1];
    }

    // SAFETY: it's required that applications do not cause data races
    let ptr = unsafe { ConstMemoryPtr::from_ptr(ptr) };
    create_and_queue(
        q,
        CL_COMMAND_WRITE_BUFFER_RECT,
        evs,
        event,
        block,
        Box::new(move |_, ctx| i.write(ptr, ctx, &r, row_pitch, slice_pitch, &o)),
    )

    //• CL_INVALID_IMAGE_SIZE if image dimensions (image width, height, specified or compute row and/or slice pitch) for image are not supported by device associated with queue.
    //• CL_IMAGE_FORMAT_NOT_SUPPORTED if image format (image channel order and data type) for image are not supported by device associated with queue.
    //• CL_INVALID_OPERATION if the device associated with command_queue does not support images (i.e. CL_DEVICE_IMAGE_SUPPORT specified in the Device Queries table is CL_FALSE).
}

#[cl_entrypoint(clEnqueueCopyImage)]
fn enqueue_copy_image(
    command_queue: cl_command_queue,
    src_image: cl_mem,
    dst_image: cl_mem,
    src_origin: *const usize,
    dst_origin: *const usize,
    region: *const usize,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let src_image = Image::arc_from_raw(src_image)?;
    let dst_image = Image::arc_from_raw(dst_image)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    // CL_INVALID_CONTEXT if the context associated with command_queue, src_image and dst_image are not the same
    if src_image.context != q.context || dst_image.context != q.context {
        return Err(CL_INVALID_CONTEXT);
    }

    // CL_INVALID_OPERATION if dst_image was created with CL_MEM_IMMUTABLE_EXT.
    if bit_check(dst_image.flags, CL_MEM_IMMUTABLE_EXT) {
        return Err(CL_INVALID_OPERATION);
    }

    // CL_IMAGE_FORMAT_MISMATCH if src_image and dst_image do not use the same image format.
    if src_image.image_format != dst_image.image_format {
        return Err(CL_IMAGE_FORMAT_MISMATCH);
    }

    // Not supported with depth stencil or msaa images.
    if src_image.image_format.image_channel_order == CL_DEPTH_STENCIL
        || dst_image.image_format.image_channel_order == CL_DEPTH_STENCIL
        || src_image.image_desc.num_samples > 0
        || dst_image.image_desc.num_samples > 0
    {
        return Err(CL_INVALID_OPERATION);
    }

    // CL_INVALID_VALUE if src_origin, dst_origin, or region is NULL.
    if src_origin.is_null() || dst_origin.is_null() || region.is_null() {
        return Err(CL_INVALID_VALUE);
    }

    let region = unsafe { CLVec::from_raw(region) };
    let dst_origin = unsafe { CLVec::from_raw(dst_origin) };
    let src_origin = unsafe { CLVec::from_raw(src_origin) };

    // CL_INVALID_VALUE if the 2D or 3D rectangular region specified by src_origin and
    // src_origin + region refers to a region outside src_image, or if the 2D or 3D rectangular
    // region specified by dst_origin and dst_origin + region refers to a region outside dst_image.
    // CL_INVALID_VALUE if values in src_origin, dst_origin and region do not follow rules described
    // in the argument description for src_origin, dst_origin and region.
    validate_image_bounds(&src_image, src_origin, region)?;
    validate_image_bounds(&dst_image, dst_origin, region)?;

    create_and_queue(
        q,
        CL_COMMAND_COPY_IMAGE,
        evs,
        event,
        false,
        Box::new(move |_, ctx| {
            src_image.copy_to_image(ctx, &dst_image, src_origin, dst_origin, &region)
        }),
    )

    //• CL_INVALID_IMAGE_SIZE if image dimensions (image width, height, specified or compute row and/or slice pitch) for src_image or dst_image are not supported by device associated with queue.
    //• CL_IMAGE_FORMAT_NOT_SUPPORTED if image format (image channel order and data type) for src_image or dst_image are not supported by device associated with queue.
    //• CL_INVALID_OPERATION if the device associated with command_queue does not support images (i.e. CL_DEVICE_IMAGE_SUPPORT specified in the Device Queries table is CL_FALSE).
    //• CL_MEM_COPY_OVERLAP if src_image and dst_image are the same image object and the source and destination regions overlap.
}

#[cl_entrypoint(clEnqueueFillImage)]
fn enqueue_fill_image(
    command_queue: cl_command_queue,
    image: cl_mem,
    fill_color: *const ::std::os::raw::c_void,
    origin: *const usize,
    region: *const usize,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let i = Image::arc_from_raw(image)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    // CL_INVALID_CONTEXT if the context associated with command_queue and image are not the same
    if i.context != q.context {
        return Err(CL_INVALID_CONTEXT);
    }

    // CL_INVALID_OPERATION if image was created with CL_MEM_IMMUTABLE_EXT.
    if bit_check(i.flags, CL_MEM_IMMUTABLE_EXT) {
        return Err(CL_INVALID_OPERATION);
    }

    // Not supported with depth stencil or msaa images.
    if i.image_format.image_channel_order == CL_DEPTH_STENCIL || i.image_desc.num_samples > 0 {
        return Err(CL_INVALID_OPERATION);
    }

    // CL_INVALID_VALUE if fill_color is NULL.
    // CL_INVALID_VALUE if origin or region is NULL.
    if fill_color.is_null() || origin.is_null() || region.is_null() {
        return Err(CL_INVALID_VALUE);
    }

    let region = unsafe { CLVec::from_raw(region.cast()) };
    let origin = unsafe { CLVec::from_raw(origin.cast()) };

    // CL_INVALID_VALUE if the region being filled as specified by origin and region is out of
    // bounds.
    // CL_INVALID_VALUE if values in origin and region do not follow rules described in the argument
    // description for origin and region.
    validate_image_bounds(&i, origin, region)?;

    // The fill color is a single floating-point value if the channel order is CL_DEPTH. Otherwise,
    // the fill color is a four component RGBA floating-point color value if the image channel data
    // type is not an unnormalized signed or unsigned integer type, is a four component signed
    // integer value if the image channel data type is an unnormalized signed integer type and is a
    // four component unsigned integer value if the image channel data type is an unnormalized
    // unsigned integer type.
    let fill_color = if i.image_format.image_channel_order == CL_DEPTH {
        [unsafe { fill_color.cast::<u32>().read() }, 0, 0, 0]
    } else {
        unsafe { fill_color.cast::<[u32; 4]>().read() }
    };

    create_and_queue(
        q,
        CL_COMMAND_FILL_BUFFER,
        evs,
        event,
        false,
        Box::new(move |_, ctx| i.fill(ctx, fill_color, &origin, &region)),
    )

    //• CL_INVALID_IMAGE_SIZE if image dimensions (image width, height, specified or compute row and/or slice pitch) for image are not supported by device associated with queue.
    //• CL_IMAGE_FORMAT_NOT_SUPPORTED if image format (image channel order and data type) for
    //image are not supported by device associated with queue.
}

#[cl_entrypoint(clEnqueueCopyBufferToImage)]
fn enqueue_copy_buffer_to_image(
    command_queue: cl_command_queue,
    src_buffer: cl_mem,
    dst_image: cl_mem,
    src_offset: usize,
    dst_origin: *const usize,
    region: *const usize,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let src = Buffer::arc_from_raw(src_buffer)?;
    let dst = Image::arc_from_raw(dst_image)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    // CL_INVALID_CONTEXT if the context associated with command_queue, src_buffer and dst_image
    // are not the same
    if q.context != src.context || q.context != dst.context {
        return Err(CL_INVALID_CONTEXT);
    }

    // CL_INVALID_OPERATION if dst_image was created with CL_MEM_IMMUTABLE_EXT.
    if bit_check(dst.flags, CL_MEM_IMMUTABLE_EXT) {
        return Err(CL_INVALID_OPERATION);
    }

    // Not supported with depth stencil or msaa images.
    if dst.image_format.image_channel_order == CL_DEPTH_STENCIL || dst.image_desc.num_samples > 0 {
        return Err(CL_INVALID_OPERATION);
    }

    // CL_INVALID_VALUE if dst_origin or region is NULL.
    if dst_origin.is_null() || region.is_null() {
        return Err(CL_INVALID_VALUE);
    }

    let region = unsafe { CLVec::from_raw(region) };
    let dst_origin = unsafe { CLVec::from_raw(dst_origin) };

    // CL_INVALID_VALUE if values in dst_origin and region do not follow rules described in the
    // argument description for dst_origin and region.
    // CL_INVALID_VALUE if the 1D, 2D or 3D rectangular region specified by dst_origin and
    // dst_origin + region refer to a region outside dst_image,
    validate_image_bounds(&dst, dst_origin, region)?;

    create_and_queue(
        q,
        CL_COMMAND_COPY_BUFFER_TO_IMAGE,
        evs,
        event,
        false,
        Box::new(move |_, ctx| src.copy_to_image(ctx, &dst, src_offset, dst_origin, &region)),
    )

    //• CL_INVALID_MEM_OBJECT if src_buffer is not a valid buffer object or dst_image is not a valid image object or if dst_image is a 1D image buffer object created from src_buffer.
    //• CL_INVALID_VALUE ... if the region specified by src_offset and src_offset + src_cb refer to a region outside src_buffer.
    //• CL_MISALIGNED_SUB_BUFFER_OFFSET if src_buffer is a sub-buffer object and offset specified when the sub-buffer object is created is not aligned to CL_DEVICE_MEM_BASE_ADDR_ALIGN value for device associated with queue.
    //• CL_INVALID_IMAGE_SIZE if image dimensions (image width, height, specified or compute row and/or slice pitch) for dst_image are not supported by device associated with queue.
    //• CL_IMAGE_FORMAT_NOT_SUPPORTED if image format (image channel order and data type) for dst_image are not supported by device associated with queue.
    //• CL_MEM_OBJECT_ALLOCATION_FAILURE if there is a failure to allocate memory for data store associated with src_buffer or dst_image.
    //• CL_INVALID_OPERATION if the device associated with command_queue does not support images (i.e. CL_DEVICE_IMAGE_SUPPORT specified in the Device Queries table is CL_FALSE).
}

#[cl_entrypoint(clEnqueueCopyImageToBuffer)]
fn enqueue_copy_image_to_buffer(
    command_queue: cl_command_queue,
    src_image: cl_mem,
    dst_buffer: cl_mem,
    src_origin: *const usize,
    region: *const usize,
    dst_offset: usize,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let src = Image::arc_from_raw(src_image)?;
    let dst = Buffer::arc_from_raw(dst_buffer)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    // CL_INVALID_CONTEXT if the context associated with command_queue, src_image and dst_buffer
    // are not the same
    if q.context != src.context || q.context != dst.context {
        return Err(CL_INVALID_CONTEXT);
    }

    // CL_INVALID_OPERATION if dst_buffer was created with CL_MEM_IMMUTABLE_EXT.
    if bit_check(dst.flags, CL_MEM_IMMUTABLE_EXT) {
        return Err(CL_INVALID_OPERATION);
    }

    // Not supported with depth stencil or msaa images.
    if src.image_format.image_channel_order == CL_DEPTH_STENCIL || src.image_desc.num_samples > 0 {
        return Err(CL_INVALID_OPERATION);
    }

    // CL_INVALID_VALUE if src_origin or region is NULL.
    if src_origin.is_null() || region.is_null() {
        return Err(CL_INVALID_VALUE);
    }

    let region = unsafe { CLVec::from_raw(region) };
    let src_origin = unsafe { CLVec::from_raw(src_origin) };

    // CL_INVALID_VALUE if values in src_origin and region do not follow rules described in the
    // argument description for src_origin and region.
    // CL_INVALID_VALUE if the 1D, 2D or 3D rectangular region specified by src_origin and
    // src_origin + region refers to a region outside src_image, or if the region specified by
    // dst_offset and dst_offset + dst_cb to a region outside dst_buffer.
    validate_image_bounds(&src, src_origin, region)?;

    create_and_queue(
        q,
        CL_COMMAND_COPY_IMAGE_TO_BUFFER,
        evs,
        event,
        false,
        Box::new(move |_, ctx| src.copy_to_buffer(ctx, &dst, src_origin, dst_offset, &region)),
    )

    //• CL_INVALID_MEM_OBJECT if src_image is not a valid image object or dst_buffer is not a valid buffer object or if src_image is a 1D image buffer object created from dst_buffer.
    //• CL_INVALID_VALUE ... if the region specified by dst_offset and dst_offset + dst_cb to a region outside dst_buffer.
    //• CL_MISALIGNED_SUB_BUFFER_OFFSET if dst_buffer is a sub-buffer object and offset specified when the sub-buffer object is created is not aligned to CL_DEVICE_MEM_BASE_ADDR_ALIGN value for device associated with queue. This error code is missing before version 1.1.
    //• CL_INVALID_IMAGE_SIZE if image dimensions (image width, height, specified or compute row and/or slice pitch) for src_image are not supported by device associated with queue.
    //• CL_IMAGE_FORMAT_NOT_SUPPORTED if image format (image channel order and data type) for src_image are not supported by device associated with queue.
    //• CL_MEM_OBJECT_ALLOCATION_FAILURE if there is a failure to allocate memory for data store associated with src_image or dst_buffer.
    //• CL_INVALID_OPERATION if the device associated with command_queue does not support images (i.e. CL_DEVICE_IMAGE_SUPPORT specified in the Device Queries table is CL_FALSE).
}

#[cl_entrypoint(clEnqueueMapImage)]
fn enqueue_map_image(
    command_queue: cl_command_queue,
    image: cl_mem,
    blocking_map: cl_bool,
    map_flags: cl_map_flags,
    origin: *const usize,
    region: *const usize,
    image_row_pitch: *mut usize,
    image_slice_pitch: *mut usize,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<*mut ::std::os::raw::c_void> {
    let q = Queue::arc_from_raw(command_queue)?;
    let i = Image::arc_from_raw(image)?;
    let block = check_cl_bool(blocking_map).ok_or(CL_INVALID_VALUE)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    // CL_INVALID_VALUE ... or if values specified in map_flags are not valid.
    validate_map_flags(&i, map_flags)?;

    // CL_INVALID_CONTEXT if context associated with command_queue and image are not the same
    if i.context != q.context {
        return Err(CL_INVALID_CONTEXT);
    }

    // Not supported with depth stencil or msaa images.
    if i.image_format.image_channel_order == CL_DEPTH_STENCIL || i.image_desc.num_samples > 0 {
        return Err(CL_INVALID_OPERATION);
    }

    // CL_INVALID_VALUE if origin or region is NULL.
    // CL_INVALID_VALUE if image_row_pitch is NULL.
    if origin.is_null() || region.is_null() || image_row_pitch.is_null() {
        return Err(CL_INVALID_VALUE);
    }

    let region = unsafe { CLVec::from_raw(region) };
    let origin = unsafe { CLVec::from_raw(origin) };

    // CL_INVALID_VALUE if region being mapped given by (origin, origin + region) is out of bounds
    // CL_INVALID_VALUE if values in origin and region do not follow rules described in the argument
    // description for origin and region.
    validate_image_bounds(&i, origin, region)?;

    let mut dummy_slice_pitch: usize = 0;
    let image_slice_pitch = if image_slice_pitch.is_null() {
        // CL_INVALID_VALUE if image is a 3D image, 1D or 2D image array object and
        // image_slice_pitch is NULL.
        if i.image_desc.is_array() || i.image_desc.image_type == CL_MEM_OBJECT_IMAGE3D {
            return Err(CL_INVALID_VALUE);
        }
        &mut dummy_slice_pitch
    } else {
        unsafe { image_slice_pitch.as_mut().unwrap() }
    };

    let ptr = i.map(
        origin,
        region,
        unsafe { image_row_pitch.as_mut().unwrap() },
        image_slice_pitch,
        map_flags != CL_MAP_READ.into(),
    )?;

    create_and_queue(
        q,
        CL_COMMAND_MAP_IMAGE,
        evs,
        event,
        block,
        Box::new(move |_, ctx| {
            if map_flags != CL_MAP_WRITE_INVALIDATE_REGION.into() {
                i.sync_map(ctx, ptr)
            } else {
                Ok(())
            }
        }),
    )?;

    Ok(ptr.as_ptr())

    //• CL_INVALID_IMAGE_SIZE if image dimensions (image width, height, specified or compute row and/or slice pitch) for image are not supported by device associated with queue.
    //• CL_IMAGE_FORMAT_NOT_SUPPORTED if image format (image channel order and data type) for image are not supported by device associated with queue.
    //• CL_MAP_FAILURE if there is a failure to map the requested region into the host address space. This error cannot occur for image objects created with CL_MEM_USE_HOST_PTR or CL_MEM_ALLOC_HOST_PTR.
    //• CL_INVALID_OPERATION if the device associated with command_queue does not support images (i.e. CL_DEVICE_IMAGE_SUPPORT specified in the Device Queries table is CL_FALSE).
    //• CL_INVALID_OPERATION if mapping would lead to overlapping regions being mapped for writing.
}

#[cl_entrypoint(clRetainMemObject)]
fn retain_mem_object(mem: cl_mem) -> CLResult<()> {
    let m = MemBase::ref_from_raw(mem)?;
    match m.base.get_type()? {
        RusticlTypes::Buffer => Buffer::retain(mem),
        RusticlTypes::Image => Image::retain(mem),
        _ => Err(CL_INVALID_MEM_OBJECT),
    }
}

#[cl_entrypoint(clReleaseMemObject)]
fn release_mem_object(mem: cl_mem) -> CLResult<()> {
    let m = MemBase::ref_from_raw(mem)?;
    match m.base.get_type()? {
        RusticlTypes::Buffer => Buffer::release(mem),
        RusticlTypes::Image => Image::release(mem),
        _ => Err(CL_INVALID_MEM_OBJECT),
    }
}

#[cl_entrypoint(clEnqueueUnmapMemObject)]
fn enqueue_unmap_mem_object(
    command_queue: cl_command_queue,
    memobj: cl_mem,
    mapped_ptr: *mut ::std::os::raw::c_void,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let m = MemBase::arc_from_raw(memobj)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    // CL_INVALID_CONTEXT if context associated with command_queue and memobj are not the same
    if q.context != m.context {
        return Err(CL_INVALID_CONTEXT);
    }

    // CL_INVALID_VALUE if mapped_ptr is not a valid pointer returned by clEnqueueMapBuffer or
    // clEnqueueMapImage for memobj.
    if !m.is_mapped_ptr(mapped_ptr) {
        return Err(CL_INVALID_VALUE);
    }

    // SAFETY: it's required that applications do not cause data races
    let mapped_ptr = unsafe { MutMemoryPtr::from_ptr(mapped_ptr) };
    let needs_sync = m.unmap(mapped_ptr)?;
    create_and_queue(
        q,
        CL_COMMAND_UNMAP_MEM_OBJECT,
        evs,
        event,
        false,
        Box::new(move |_, ctx| {
            if needs_sync {
                m.sync_unmap(ctx, mapped_ptr)
            } else {
                Ok(())
            }
        }),
    )
}

#[cl_entrypoint(clEnqueueMigrateMemObjects)]
fn enqueue_migrate_mem_objects(
    command_queue: cl_command_queue,
    num_mem_objects: cl_uint,
    mem_objects: *const cl_mem,
    flags: cl_mem_migration_flags,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;
    let bufs = MemBase::refs_from_arr(mem_objects, num_mem_objects)?;

    // CL_INVALID_VALUE if num_mem_objects is zero or if mem_objects is NULL.
    if bufs.is_empty() {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_CONTEXT if the context associated with command_queue and memory objects in
    // mem_objects are not the same
    if bufs.iter().any(|b| b.context != q.context) {
        return Err(CL_INVALID_CONTEXT);
    }

    // CL_INVALID_VALUE if flags is not 0 or is not any of the values described in the table above.
    if flags != 0
        && bit_check(
            flags,
            !(CL_MIGRATE_MEM_OBJECT_HOST | CL_MIGRATE_MEM_OBJECT_CONTENT_UNDEFINED),
        )
    {
        return Err(CL_INVALID_VALUE);
    }

    // we should do something, but it's legal to not do anything at all
    create_and_queue(
        q,
        CL_COMMAND_MIGRATE_MEM_OBJECTS,
        evs,
        event,
        false,
        Box::new(|_, _| Ok(())),
    )

    //• CL_MEM_OBJECT_ALLOCATION_FAILURE if there is a failure to allocate memory for the specified set of memory objects in mem_objects.
}

#[cl_info_entrypoint(clGetPipeInfo)]
unsafe impl CLInfo<cl_pipe_info> for cl_mem {
    fn query(&self, _q: cl_pipe_info, _v: CLInfoValue) -> CLResult<CLInfoRes> {
        // CL_INVALID_MEM_OBJECT if pipe is a not a valid pipe object.
        Err(CL_INVALID_MEM_OBJECT)
    }
}

pub fn svm_alloc(
    context: cl_context,
    flags: cl_svm_mem_flags,
    size: usize,
    alignment: cl_uint,
) -> CLResult<*mut c_void> {
    // clSVMAlloc will fail if

    // context is not a valid context
    let c = Context::ref_from_raw(context)?;

    // or no devices in context support SVM.
    if !c.has_svm_devs() {
        return Err(CL_INVALID_OPERATION);
    }

    // flags does not contain CL_MEM_SVM_FINE_GRAIN_BUFFER but does contain CL_MEM_SVM_ATOMICS.
    if !bit_check(flags, CL_MEM_SVM_FINE_GRAIN_BUFFER) && bit_check(flags, CL_MEM_SVM_ATOMICS) {
        return Err(CL_INVALID_VALUE);
    }

    // flags contains CL_MEM_IMMUTABLE_EXT.
    if bit_check(flags, CL_MEM_IMMUTABLE_EXT) {
        return Err(CL_INVALID_VALUE);
    }

    // When alignment is 0, the size of the largest supported type is used.
    // In the case of the full profile, that's `long16`.
    let alignment = NonZeroU64::new(alignment.into())
        .unwrap_or(NonZeroU64::new(size_of::<[u64; 16]>() as u64).unwrap());

    // size is 0 or > CL_DEVICE_MAX_MEM_ALLOC_SIZE value for any device in context.
    let size = NonZeroU64::new(size as u64).ok_or(CL_INVALID_VALUE)?;
    if size.get() > c.max_mem_alloc() {
        return Err(CL_INVALID_VALUE);
    }

    c.alloc_svm_ptr(size, alignment)

    // Values specified in flags do not follow rules described for supported values in the SVM Memory Flags table.
    // CL_MEM_SVM_FINE_GRAIN_BUFFER or CL_MEM_SVM_ATOMICS is specified in flags and these are not supported by at least one device in context.
    // The values specified in flags are not valid, i.e. don’t match those defined in the SVM Memory Flags table.
    // the OpenCL implementation cannot support the specified alignment for at least one device in context.
    // There was a failure to allocate resources.
}

pub fn svm_free(context: cl_context, svm_pointer: usize) -> CLResult<()> {
    let c = Context::ref_from_raw(context)?;
    c.remove_svm_ptr(svm_pointer);
    Ok(())
}

fn enqueue_svm_free_impl(
    command_queue: cl_command_queue,
    num_svm_pointers: cl_uint,
    svm_pointers: *mut *mut c_void,
    pfn_free_func: Option<FuncSVMFreeCb>,
    user_data: *mut c_void,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
    cmd_type: cl_command_type,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    // CL_INVALID_VALUE if num_svm_pointers is 0 and svm_pointers is non-NULL, or if svm_pointers is
    // NULL and num_svm_pointers is not 0.
    if num_svm_pointers == 0 && !svm_pointers.is_null()
        || num_svm_pointers != 0 && svm_pointers.is_null()
    {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_OPERATION if the device associated with command queue does not support SVM.
    if !q.device.api_svm_supported() {
        return Err(CL_INVALID_OPERATION);
    }

    // The application is allowed to reuse or free the memory referenced by `svm_pointers` after this
    // function returns, so we have to make a copy.
    let mut svm_pointers = if !svm_pointers.is_null() {
        // SAFETY: `cl_slice::from_raw_parts()` verifies that testable
        // invariants of `slice::from_raw_parts()` are satisfied. Callers are
        // responsible for providing pointers to appropriately-sized,
        // initialized memory.
        unsafe { cl_slice::from_raw_parts(svm_pointers.cast(), num_svm_pointers as usize)? }
            .to_vec()
    } else {
        // A slice must not be created from a raw null pointer, so simply create
        // an empty vec instead.
        Vec::new()
    };

    // SAFETY: The requirements on `SVMFreeCb::new` match the requirements
    // imposed by the OpenCL specification. It is the caller's duty to uphold them.
    let cb_opt = unsafe { SVMFreeCb::new(pfn_free_func, user_data) }.ok();

    create_and_queue(
        Arc::clone(&q),
        cmd_type,
        evs,
        event,
        false,
        Box::new(move |cl_ctx, _| {
            if let Some(cb) = cb_opt {
                cb.call(&q, &mut svm_pointers);
            } else {
                for ptr in svm_pointers {
                    cl_ctx.remove_svm_ptr(ptr);
                }
            }

            Ok(())
        }),
    )
}

#[cl_entrypoint(clEnqueueSVMFree)]
fn enqueue_svm_free(
    command_queue: cl_command_queue,
    num_svm_pointers: cl_uint,
    svm_pointers: *mut *mut c_void,
    pfn_free_func: Option<FuncSVMFreeCb>,
    user_data: *mut c_void,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    enqueue_svm_free_impl(
        command_queue,
        num_svm_pointers,
        svm_pointers,
        pfn_free_func,
        user_data,
        num_events_in_wait_list,
        event_wait_list,
        event,
        CL_COMMAND_SVM_FREE,
    )
}

#[cl_entrypoint(clEnqueueSVMFreeARM)]
fn enqueue_svm_free_arm(
    command_queue: cl_command_queue,
    num_svm_pointers: cl_uint,
    svm_pointers: *mut *mut c_void,
    pfn_free_func: Option<FuncSVMFreeCb>,
    user_data: *mut c_void,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    enqueue_svm_free_impl(
        command_queue,
        num_svm_pointers,
        svm_pointers,
        pfn_free_func,
        user_data,
        num_events_in_wait_list,
        event_wait_list,
        event,
        CL_COMMAND_SVM_FREE_ARM,
    )
}

fn enqueue_svm_memcpy_impl(
    command_queue: cl_command_queue,
    blocking_copy: cl_bool,
    dst_ptr: *mut c_void,
    src_ptr: *const c_void,
    size: usize,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
    cmd_type: cl_command_type,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;
    let block = check_cl_bool(blocking_copy).ok_or(CL_INVALID_VALUE)?;

    // CL_INVALID_OPERATION if the device associated with command queue does not support SVM.
    if !q.device.api_svm_supported() {
        return Err(CL_INVALID_OPERATION);
    }

    // CL_INVALID_VALUE if dst_ptr or src_ptr is NULL.
    if src_ptr.is_null() || dst_ptr.is_null() {
        return Err(CL_INVALID_VALUE);
    }

    let src_ptr = src_ptr as usize;
    let dst_ptr = dst_ptr as usize;

    // CL_MEM_COPY_OVERLAP if the values specified for dst_ptr, src_ptr and size result in an
    // overlapping copy.
    if (src_ptr <= dst_ptr && dst_ptr < src_ptr + size)
        || (dst_ptr <= src_ptr && src_ptr < dst_ptr + size)
    {
        return Err(CL_MEM_COPY_OVERLAP);
    }

    create_and_queue(
        q,
        cmd_type,
        evs,
        event,
        block,
        Box::new(move |cl_ctx, ctx| cl_ctx.copy_svm(ctx, src_ptr, dst_ptr, size)),
    )
}

#[cl_entrypoint(clEnqueueSVMMemcpy)]
fn enqueue_svm_memcpy(
    command_queue: cl_command_queue,
    blocking_copy: cl_bool,
    dst_ptr: *mut c_void,
    src_ptr: *const c_void,
    size: usize,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    enqueue_svm_memcpy_impl(
        command_queue,
        blocking_copy,
        dst_ptr,
        src_ptr,
        size,
        num_events_in_wait_list,
        event_wait_list,
        event,
        CL_COMMAND_SVM_MEMCPY,
    )
}

#[cl_entrypoint(clEnqueueSVMMemcpyARM)]
fn enqueue_svm_memcpy_arm(
    command_queue: cl_command_queue,
    blocking_copy: cl_bool,
    dst_ptr: *mut c_void,
    src_ptr: *const c_void,
    size: usize,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    enqueue_svm_memcpy_impl(
        command_queue,
        blocking_copy,
        dst_ptr,
        src_ptr,
        size,
        num_events_in_wait_list,
        event_wait_list,
        event,
        CL_COMMAND_SVM_MEMCPY_ARM,
    )
}

fn enqueue_svm_mem_fill_impl(
    command_queue: cl_command_queue,
    svm_ptr: *mut ::std::os::raw::c_void,
    pattern: *const ::std::os::raw::c_void,
    pattern_size: usize,
    size: usize,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
    cmd_type: cl_command_type,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    // CL_INVALID_OPERATION if the device associated with command queue does not support SVM.
    if !q.device.api_svm_supported() {
        return Err(CL_INVALID_OPERATION);
    }

    // CL_INVALID_VALUE if svm_ptr is NULL.
    if svm_ptr.is_null() {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_VALUE if svm_ptr is not aligned to pattern_size bytes.
    if !is_aligned_to(svm_ptr, pattern_size) {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_VALUE if pattern is NULL [...]
    if pattern.is_null() {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_VALUE if size is not a multiple of pattern_size.
    if size % pattern_size != 0 {
        return Err(CL_INVALID_VALUE);
    }

    // The provided `$bytesize` must equal `pattern_size`.
    macro_rules! generate_fill_closure {
        ($bytesize:literal) => {{
            // We need the value of `$bytesize`` at compile time, so we need to pass it in, but it
            // should always match `pattern_size`.
            assert!($bytesize == pattern_size);

            // Three reasons we define our own bag-of-bytes type here:
            //
            // We'd otherwise have to pass a type to this macro. Verifying that the type we passed
            // upholds all the properties we need or want is more trouble than defining our own.
            //
            // The primitive Rust types only go up to `u128` anyway and their alignments are
            // platfrom defined. E.g. At the time of this writing `u128` only has an alignment of 8
            // on x86-64, even though its size is 16. Defining our own type with an alignment of 16
            // allows the compiler to generate better code.
            //
            // The alignment of OpenCL types is currently what we need on x86-64, but the spec
            // explicitly states that's just a recommendation and ultimately it's up to the
            // cl_platform.h header. The very descriptive names of the CL types don't make
            // verifying the match calling this macro any easier on a glance.
            // "Was `cl_uint` 4 byte or 8 byte? Eh, I'm sure nobody got it wrong by accident."
            #[repr(C)]
            #[repr(align($bytesize))]
            #[derive(Copy, Clone)]
            struct Pattern([u8; $bytesize]);

            // Just to make sure the compiler didn't generate anything weird.
            static_assert!($bytesize == size_of::<Pattern>());
            static_assert!($bytesize == align_of::<Pattern>());

            // CAST: We don't know exactly which type `pattern` points to, but we know it's an
            // Application Scalar Data Type (cl_char, cl_ulong, etc.) or an Application Vector Data
            // Type (cl_double4, etc.). All of them are `Copy`, do not contain padding bytes, and
            // have no invalid bit patterns. AKA they are POD data types.
            // Since we only copy it around, we can cast to any POD type as long as its size
            // matches `pattern_size`.
            let pattern_ptr = pattern.cast::<Pattern>();

            // The application is allowed to reuse or free the memory referenced by `pattern_ptr`
            // after this function returns, so we need to create a copy.
            //
            // There's no explicit alignment guarantee and we don't rely on `Pattern` matching the
            // alignment of whichever Application Data Type we're actually presented with. Thus, do
            // an unaligned read.
            //
            // SAFETY: We've checked that `pattern_ptr` is not NULL above. It is otherwise the
            // calling application's responsibility to ensure that it is valid for reads of
            // `pattern_size` bytes and properly initialized.
            // Creating a bitwise copy can't create memory safety issues, since `Pattern` is `Copy`.
            let pattern = unsafe { pattern_ptr.read_unaligned() };
            let svm_ptr = svm_ptr as usize;

            Box::new(move |cl_ctx, ctx| cl_ctx.clear_svm(ctx, svm_ptr, size, pattern.0))
        }};
    }

    // Generate optimized code paths for each of the possible pattern sizes.
    let work: EventSig = match pattern_size {
        1 => generate_fill_closure!(1),
        2 => generate_fill_closure!(2),
        4 => generate_fill_closure!(4),
        8 => generate_fill_closure!(8),
        16 => generate_fill_closure!(16),
        32 => generate_fill_closure!(32),
        64 => generate_fill_closure!(64),
        128 => generate_fill_closure!(128),
        _ => {
            // CL_INVALID_VALUE if [...] pattern_size is 0 or if pattern_size is not one of
            // {1, 2, 4, 8, 16, 32, 64, 128}.
            return Err(CL_INVALID_VALUE);
        }
    };

    create_and_queue(q, cmd_type, evs, event, false, work)
}

#[cl_entrypoint(clEnqueueSVMMemFill)]
fn enqueue_svm_mem_fill(
    command_queue: cl_command_queue,
    svm_ptr: *mut ::std::os::raw::c_void,
    pattern: *const ::std::os::raw::c_void,
    pattern_size: usize,
    size: usize,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    enqueue_svm_mem_fill_impl(
        command_queue,
        svm_ptr,
        pattern,
        pattern_size,
        size,
        num_events_in_wait_list,
        event_wait_list,
        event,
        CL_COMMAND_SVM_MEMFILL,
    )
}

#[cl_entrypoint(clEnqueueSVMMemFillARM)]
fn enqueue_svm_mem_fill_arm(
    command_queue: cl_command_queue,
    svm_ptr: *mut ::std::os::raw::c_void,
    pattern: *const ::std::os::raw::c_void,
    pattern_size: usize,
    size: usize,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    enqueue_svm_mem_fill_impl(
        command_queue,
        svm_ptr,
        pattern,
        pattern_size,
        size,
        num_events_in_wait_list,
        event_wait_list,
        event,
        CL_COMMAND_SVM_MEMFILL_ARM,
    )
}

fn enqueue_svm_map_impl(
    command_queue: cl_command_queue,
    blocking_map: cl_bool,
    flags: cl_map_flags,
    svm_ptr: *mut ::std::os::raw::c_void,
    size: usize,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
    cmd_type: cl_command_type,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;
    let block = check_cl_bool(blocking_map).ok_or(CL_INVALID_VALUE)?;

    // CL_INVALID_OPERATION if the device associated with command queue does not support SVM.
    if !q.device.api_svm_supported() {
        return Err(CL_INVALID_OPERATION);
    }

    // CL_INVALID_VALUE if svm_ptr is NULL.
    if svm_ptr.is_null() {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_VALUE if size is 0 ...
    if size == 0 {
        return Err(CL_INVALID_VALUE);
    }

    // ... or if values specified in map_flags are not valid.
    validate_map_flags_common(flags)?;

    let svm_ptr = svm_ptr as usize;
    create_and_queue(
        q,
        cmd_type,
        evs,
        event,
        block,
        Box::new(move |cl_ctx, ctx| cl_ctx.copy_svm_to_host(ctx, svm_ptr, flags)),
    )
}

#[cl_entrypoint(clEnqueueSVMMap)]
fn enqueue_svm_map(
    command_queue: cl_command_queue,
    blocking_map: cl_bool,
    flags: cl_map_flags,
    svm_ptr: *mut ::std::os::raw::c_void,
    size: usize,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    enqueue_svm_map_impl(
        command_queue,
        blocking_map,
        flags,
        svm_ptr,
        size,
        num_events_in_wait_list,
        event_wait_list,
        event,
        CL_COMMAND_SVM_MAP,
    )
}

#[cl_entrypoint(clEnqueueSVMMapARM)]
fn enqueue_svm_map_arm(
    command_queue: cl_command_queue,
    blocking_map: cl_bool,
    flags: cl_map_flags,
    svm_ptr: *mut ::std::os::raw::c_void,
    size: usize,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    enqueue_svm_map_impl(
        command_queue,
        blocking_map,
        flags,
        svm_ptr,
        size,
        num_events_in_wait_list,
        event_wait_list,
        event,
        CL_COMMAND_SVM_MAP_ARM,
    )
}

fn enqueue_svm_unmap_impl(
    command_queue: cl_command_queue,
    svm_ptr: *mut ::std::os::raw::c_void,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
    cmd_type: cl_command_type,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    // CL_INVALID_OPERATION if the device associated with command queue does not support SVM.
    if !q.device.api_svm_supported() {
        return Err(CL_INVALID_OPERATION);
    }

    // CL_INVALID_VALUE if svm_ptr is NULL.
    if svm_ptr.is_null() {
        return Err(CL_INVALID_VALUE);
    }

    create_and_queue(
        q,
        cmd_type,
        evs,
        event,
        false,
        // TODO: we _could_ migrate the content somewhere, but it's really pointless to do
        Box::new(move |_, _| Ok(())),
    )
}

#[cl_entrypoint(clEnqueueSVMUnmap)]
fn enqueue_svm_unmap(
    command_queue: cl_command_queue,
    svm_ptr: *mut ::std::os::raw::c_void,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    enqueue_svm_unmap_impl(
        command_queue,
        svm_ptr,
        num_events_in_wait_list,
        event_wait_list,
        event,
        CL_COMMAND_SVM_UNMAP,
    )
}

#[cl_entrypoint(clEnqueueSVMUnmapARM)]
fn enqueue_svm_unmap_arm(
    command_queue: cl_command_queue,
    svm_ptr: *mut ::std::os::raw::c_void,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    enqueue_svm_unmap_impl(
        command_queue,
        svm_ptr,
        num_events_in_wait_list,
        event_wait_list,
        event,
        CL_COMMAND_SVM_UNMAP_ARM,
    )
}

#[cl_entrypoint(clEnqueueSVMMigrateMem)]
fn enqueue_svm_migrate_mem(
    command_queue: cl_command_queue,
    num_svm_pointers: cl_uint,
    svm_pointers: *mut *const ::std::os::raw::c_void,
    sizes: *const usize,
    flags: cl_mem_migration_flags,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    // CL_INVALID_OPERATION if the device associated with command queue does not support SVM.
    if !q.device.api_svm_supported() {
        return Err(CL_INVALID_OPERATION);
    }

    // CL_INVALID_VALUE if num_svm_pointers is zero
    if num_svm_pointers == 0 {
        return Err(CL_INVALID_VALUE);
    }

    let num_svm_pointers = num_svm_pointers as usize;
    // SAFETY: Just hoping the application is alright.
    let mut svm_pointers: Vec<usize> =
        unsafe { cl_slice::from_raw_parts(svm_pointers.cast(), num_svm_pointers)? }.to_owned();
    // if sizes is NULL, every allocation containing the pointers need to be migrated
    let mut sizes = if sizes.is_null() {
        vec![0; num_svm_pointers]
    } else {
        unsafe { cl_slice::from_raw_parts(sizes, num_svm_pointers)? }.to_owned()
    };

    // CL_INVALID_VALUE if sizes[i] is non-zero range [svm_pointers[i], svm_pointers[i]+sizes[i]) is
    // not contained within an existing clSVMAlloc allocation.
    for (ptr, size) in svm_pointers.iter_mut().zip(&mut sizes) {
        if let Some((alloc, alloc_size)) = q.context.find_svm_alloc(*ptr) {
            let ptr_addr = *ptr;
            let alloc_addr = alloc as usize;

            // if the offset + size is bigger than the allocation we are out of bounds
            if (ptr_addr - alloc_addr) + *size <= alloc_size {
                // if the size is 0, the entire allocation should be migrated
                if *size == 0 {
                    *ptr = alloc as usize;
                    *size = alloc_size;
                }
                continue;
            }
        }

        return Err(CL_INVALID_VALUE);
    }

    let to_device = !bit_check(flags, CL_MIGRATE_MEM_OBJECT_HOST);
    let content_undefined = bit_check(flags, CL_MIGRATE_MEM_OBJECT_CONTENT_UNDEFINED);

    create_and_queue(
        q,
        CL_COMMAND_SVM_MIGRATE_MEM,
        evs,
        event,
        false,
        Box::new(move |cl_ctx, ctx| {
            cl_ctx.migrate_svm(ctx, svm_pointers, sizes, to_device, content_undefined)
        }),
    )
}

#[cl_entrypoint(clCreatePipe)]
fn create_pipe(
    _context: cl_context,
    _flags: cl_mem_flags,
    _pipe_packet_size: cl_uint,
    _pipe_max_packets: cl_uint,
    _properties: *const cl_pipe_properties,
) -> CLResult<cl_mem> {
    Err(CL_INVALID_OPERATION)
}

#[cl_info_entrypoint(clGetGLTextureInfo)]
unsafe impl CLInfo<cl_gl_texture_info> for cl_mem {
    fn query(&self, q: cl_gl_texture_info, v: CLInfoValue) -> CLResult<CLInfoRes> {
        let mem = MemBase::ref_from_raw(*self)?;
        match *q {
            CL_GL_MIPMAP_LEVEL => v.write::<cl_GLint>(0),
            CL_GL_TEXTURE_TARGET => {
                v.write::<cl_GLenum>(mem.gl_obj.as_ref().ok_or(CL_INVALID_GL_OBJECT)?.target())
            }
            _ => Err(CL_INVALID_VALUE),
        }
    }
}

fn create_from_gl(
    context: cl_context,
    flags: cl_mem_flags,
    target: cl_GLenum,
    miplevel: cl_GLint,
    texture: cl_GLuint,
) -> CLResult<cl_mem> {
    let c = Context::arc_from_raw(context)?;
    let gl_ctx_manager = &c.gl_ctx_manager;

    // CL_INVALID_CONTEXT if context associated with command_queue was not created from an OpenGL context
    if gl_ctx_manager.is_none() {
        return Err(CL_INVALID_CONTEXT);
    }

    // CL_INVALID_VALUE if values specified in flags are not valid or if value specified in
    // texture_target is not one of the values specified in the description of texture_target.
    validate_mem_flags_create(flags, MemFlagValidationType::Imported)?;

    // CL_INVALID_MIP_LEVEL if miplevel is greather than zero and the OpenGL
    // implementation does not support creating from non-zero mipmap levels.
    if miplevel > 0 {
        return Err(CL_INVALID_MIP_LEVEL);
    }

    // CL_INVALID_CONTEXT if context [..] was not created from a GL context.
    if let Some(gl_ctx_manager) = gl_ctx_manager {
        let gl_export_manager =
            gl_ctx_manager.export_object(&c, target, flags as u32, miplevel, texture)?;

        Ok(MemBase::from_gl(c, flags, gl_export_manager)?)
    } else {
        Err(CL_INVALID_CONTEXT)
    }
}

#[cl_entrypoint(clCreateFromGLTexture)]
fn create_from_gl_texture(
    context: cl_context,
    flags: cl_mem_flags,
    target: cl_GLenum,
    miplevel: cl_GLint,
    texture: cl_GLuint,
) -> CLResult<cl_mem> {
    // CL_INVALID_VALUE if values specified in flags are not valid or if value specified in
    // texture_target is not one of the values specified in the description of texture_target.
    if !is_valid_gl_texture(target) {
        return Err(CL_INVALID_VALUE);
    }

    create_from_gl(context, flags, target, miplevel, texture)
}

#[cl_entrypoint(clCreateFromGLTexture2D)]
fn create_from_gl_texture_2d(
    context: cl_context,
    flags: cl_mem_flags,
    target: cl_GLenum,
    miplevel: cl_GLint,
    texture: cl_GLuint,
) -> CLResult<cl_mem> {
    // CL_INVALID_VALUE if values specified in flags are not valid or if value specified in
    // texture_target is not one of the values specified in the description of texture_target.
    if !is_valid_gl_texture_2d(target) {
        return Err(CL_INVALID_VALUE);
    }

    create_from_gl(context, flags, target, miplevel, texture)
}

#[cl_entrypoint(clCreateFromGLTexture3D)]
fn create_from_gl_texture_3d(
    context: cl_context,
    flags: cl_mem_flags,
    target: cl_GLenum,
    miplevel: cl_GLint,
    texture: cl_GLuint,
) -> CLResult<cl_mem> {
    // CL_INVALID_VALUE if values specified in flags are not valid or if value specified in
    // texture_target is not one of the values specified in the description of texture_target.
    if target != GL_TEXTURE_3D {
        return Err(CL_INVALID_VALUE);
    }

    create_from_gl(context, flags, target, miplevel, texture)
}

#[cl_entrypoint(clCreateFromGLBuffer)]
fn create_from_gl_buffer(
    context: cl_context,
    flags: cl_mem_flags,
    bufobj: cl_GLuint,
) -> CLResult<cl_mem> {
    create_from_gl(context, flags, GL_ARRAY_BUFFER, 0, bufobj)
}

#[cl_entrypoint(clCreateFromGLRenderbuffer)]
fn create_from_gl_renderbuffer(
    context: cl_context,
    flags: cl_mem_flags,
    renderbuffer: cl_GLuint,
) -> CLResult<cl_mem> {
    create_from_gl(context, flags, GL_RENDERBUFFER, 0, renderbuffer)
}

#[cl_entrypoint(clGetGLObjectInfo)]
fn get_gl_object_info(
    memobj: cl_mem,
    gl_object_type: *mut cl_gl_object_type,
    gl_object_name: *mut cl_GLuint,
) -> CLResult<()> {
    let m = MemBase::ref_from_raw(memobj)?;

    match &m.gl_obj {
        Some(gl_obj) => {
            // Either `gl_object_type` or `gl_object_name` may be null, in which
            // case they are ignored.
            // SAFETY: Caller is responsible for providing null pointers or ones
            // which are valid for a write of the appropriate size.
            unsafe { gl_object_type.write_checked(gl_obj.cl_gl_type()?) };
            unsafe { gl_object_name.write_checked(gl_obj.name()) };
        }
        None => {
            // CL_INVALID_GL_OBJECT if there is no GL object associated with memobj.
            return Err(CL_INVALID_GL_OBJECT);
        }
    }

    Ok(())
}

#[cl_entrypoint(clEnqueueAcquireGLObjects)]
fn enqueue_acquire_gl_objects(
    command_queue: cl_command_queue,
    num_objects: cl_uint,
    mem_objects: *const cl_mem,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;
    let objs = MemBase::arcs_from_arr(mem_objects, num_objects)?;
    let gl_ctx_manager = &q.context.gl_ctx_manager;

    // CL_INVALID_CONTEXT if context associated with command_queue was not created from an OpenGL context
    if gl_ctx_manager.is_none() {
        return Err(CL_INVALID_CONTEXT);
    }

    // CL_INVALID_GL_OBJECT if memory objects in mem_objects have not been created from a GL object(s).
    if objs.iter().any(|o| o.gl_obj.is_none()) {
        return Err(CL_INVALID_GL_OBJECT);
    }

    // We need to flush on the applications thread:
    //
    // If an OpenGL context is bound to the current thread, then any OpenGL commands which
    //   1. affect or access the contents of a memory object listed in the mem_objects list, and
    //   2. were issued on that OpenGL context prior to the call to clEnqueueAcquireGLObjects
    // will complete before execution of any OpenCL commands following the clEnqueueAcquireGLObjects
    // which affect or access any of those memory objects. If a non-NULL event object is returned,
    // it will report completion only after completion of such OpenGL commands.
    // Windows 上 flush 在应用线程上等 GLsync 做完，返回的 waited_gl_sync 进日志；Linux
    // 上返回 fd，由下面导入成栅栏。
    let flush = q.context.flush_gl_mem_objects(&objs)?;
    let fence_fd = flush.fence_fd;
    // 日志用的首个对象与个数在 objs 移进工作函数之前取好
    #[cfg(windows)]
    let log_first = objs.first().map(|o| &**o as *const MemBase as usize);
    #[cfg(windows)]
    let log_count = objs.len();
    create_and_queue(
        q,
        CL_COMMAND_ACQUIRE_GL_OBJECTS,
        evs,
        event,
        false,
        Box::new(move |_, ctx| {
            if let Some(fence_fd) = fence_fd {
                ctx.import_fence(&fence_fd, pipe_fd_type::PIPE_FD_TYPE_NATIVE_SYNC)
                    .ok_or(CL_OUT_OF_RESOURCES)?
                    .gpu_wait(ctx)
            }
            copy_cube_to_slice(ctx, &objs)
        }),
    )
    .map(|res| {
        #[cfg(windows)]
        log_interop_result_gl(
            "clEnqueueAcquireGLObjects",
            log_first,
            log_count,
            flush.waited_gl_sync,
        );
        res
    })
}

#[cl_entrypoint(clEnqueueReleaseGLObjects)]
fn enqueue_release_gl_objects(
    command_queue: cl_command_queue,
    num_objects: cl_uint,
    mem_objects: *const cl_mem,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;
    let objs = MemBase::arcs_from_arr(mem_objects, num_objects)?;
    let gl_ctx_manager = &q.context.gl_ctx_manager;

    // CL_INVALID_CONTEXT if context associated with command_queue was not created from an OpenGL context
    if gl_ctx_manager.is_none() {
        return Err(CL_INVALID_CONTEXT);
    }

    // CL_INVALID_GL_OBJECT if memory objects in mem_objects have not been created from a GL object(s).
    if objs.iter().any(|o| o.gl_obj.is_none()) {
        return Err(CL_INVALID_GL_OBJECT);
    }

    // 日志用的首个对象与个数在 objs 移进工作函数之前取好
    #[cfg(windows)]
    let log_first = objs.first().map(|o| &**o as *const MemBase as usize);
    #[cfg(windows)]
    let log_count = objs.len();
    create_and_queue(
        q,
        CL_COMMAND_RELEASE_GL_OBJECTS,
        evs,
        event,
        false,
        Box::new(move |_, ctx| copy_slice_to_cube(ctx, &objs)),
    )
    .map(|res| {
        #[cfg(windows)]
        log_interop_result_gl("clEnqueueReleaseGLObjects", log_first, log_count, false);
        res
    })
}

// 外部内存 acquire 与 release 共用的对象检查，错误码取自两个入口的错误表
// [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
#[cfg(windows)]
fn check_ext_mem_objects(q: &Arc<Queue>, object: &str, objs: &[Mem], acquire: bool) -> CLResult<()> {
    for obj in objs {
        let addr = &**obj as *const MemBase as usize as i64;

        // 对象所属的上下文不含队列的设备：CL_INVALID_COMMAND_QUEUE（规范原文）。属于另一个
        // 含这台设备的上下文：规范没有这一条，照对象与队列上下文不符时的通常做法回
        // CL_INVALID_CONTEXT
        if !Arc::ptr_eq(&obj.context, &q.context) {
            if !obj.context.devs.iter().any(|&d| ptr::eq(d, q.device)) {
                ext_mem_reject(
                    object,
                    "memory object",
                    addr,
                    "memory object belongs to a context that does not contain the device of the command queue",
                );
                return Err(CL_INVALID_COMMAND_QUEUE);
            }
            ext_mem_reject(
                object,
                "memory object",
                addr,
                "memory object is not from the context of the command queue",
            );
            return Err(CL_INVALID_CONTEXT);
        }

        // 只收按外部句柄导入的对象，由 D3D11 资源建的对象也拒（rusticl_ext_mem_win32_check_object）；
        // 队列所在设备要在对象导入时的设备表里，设备表只列一部分设备时，对象在没列出的设备上
        // 没有存储（rusticl_ext_mem_win32_check_queue_device）。错误码按原因换
        // SAFETY: 两个纯函数，只看整数
        let status = unsafe {
            let kind =
                rusticl_ext_mem_win32_check_object(obj.is_imported().into(), obj.is_d3d11().into());
            if kind != RUSTICL_EXT_MEM_WIN32_OK {
                kind
            } else {
                rusticl_ext_mem_win32_check_queue_device(obj.has_storage_on(q.device).into())
            }
        };
        if status != RUSTICL_EXT_MEM_WIN32_OK {
            ext_mem_reject(object, "memory object", addr, ext_mem_status_name(status));
            // SAFETY: 纯函数，只看一个整数
            return Err(unsafe { rusticl_ext_mem_win32_acquire_error(status) });
        }
    }

    // 重复 acquire 与未 acquire 就 release 的行为由实现定义
    // [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]；
    // 本实现拒绝，返回 CL_INVALID_VALUE。同一个对象在表里出现两次按重复处理
    let mut seen = HashSet::new();
    for obj in objs {
        let addr = &**obj as *const MemBase as usize;
        let wrong_state = if acquire {
            obj.is_acquired()
        } else {
            !obj.is_acquired()
        };
        if wrong_state || !seen.insert(addr) {
            ext_mem_reject(
                object,
                "memory object",
                addr as i64,
                if acquire {
                    "memory object is already acquired, or is listed more than once"
                } else {
                    "memory object is not acquired, or is listed more than once"
                },
            );
            return Err(CL_INVALID_VALUE);
        }
    }

    Ok(())
}

#[cl_entrypoint(clEnqueueAcquireExternalMemObjectsKHR)]
fn enqueue_acquire_external_mem_objects(
    command_queue: cl_command_queue,
    num_mem_objects: cl_uint,
    mem_objects: *const cl_mem,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    // 其它平台不报 cl_khr_external_memory：没有可导入的外部句柄，调用照旧回不支持
    #[cfg(not(windows))]
    {
        let _ = (
            command_queue,
            num_mem_objects,
            mem_objects,
            num_events_in_wait_list,
            event_wait_list,
            event,
        );
        Err(CL_INVALID_OPERATION)
    }

    #[cfg(windows)]
    {
        let object = "clEnqueueAcquireExternalMemObjectsKHR";
        let q = Queue::arc_from_raw(command_queue)?;
        let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;
        let objs = interop_object_vec(object, num_mem_objects, mem_objects)?;

        // 0 个对象且对象表为空：等列表里的事件做完后直接完成，并更新完成事件
        // [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
        if objs.is_empty() {
            return create_and_queue(
                q,
                CL_COMMAND_ACQUIRE_EXTERNAL_MEM_OBJECTS_KHR,
                evs,
                event,
                false,
                Box::new(|_, _| Ok(())),
            );
        }

        check_ext_mem_objects(&q, object, &objs, true)?;

        // 状态在入队时改：后面的 release 与内核都按队列顺序看到新状态
        for obj in &objs {
            obj.set_acquired(true);
        }

        // 同步沿用共享栅栏的做法：D3D11 一侧先把可共享的监视栅栏推到点 v，CL 的提交在
        // GPU 侧等 fence >= v。栅栏的导入口在外部信号量一侧，这里没有可等的栅栏，所以
        // acquire 只作为一条命令排在它之前的命令之后。
        let work: EventSig = Box::new(move |_, _| Ok(()));
        let res = create_and_queue(
            q,
            CL_COMMAND_ACQUIRE_EXTERNAL_MEM_OBJECTS_KHR,
            evs,
            event,
            false,
            work,
        );

        // 入队失败时把状态退回去，避免对象一直记着"由 CL 持有"
        if res.is_err() {
            for obj in &objs {
                obj.set_acquired(false);
            }
        }

        res
    }
}

#[cl_entrypoint(clEnqueueReleaseExternalMemObjectsKHR)]
fn enqueue_release_external_mem_objects(
    command_queue: cl_command_queue,
    num_mem_objects: cl_uint,
    mem_objects: *const cl_mem,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    // 其它平台不报 cl_khr_external_memory：没有可导入的外部句柄，调用照旧回不支持
    #[cfg(not(windows))]
    {
        let _ = (
            command_queue,
            num_mem_objects,
            mem_objects,
            num_events_in_wait_list,
            event_wait_list,
            event,
        );
        Err(CL_INVALID_OPERATION)
    }

    #[cfg(windows)]
    {
        let object = "clEnqueueReleaseExternalMemObjectsKHR";
        let q = Queue::arc_from_raw(command_queue)?;
        let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;
        let objs = interop_object_vec(object, num_mem_objects, mem_objects)?;

        // 0 个对象且对象表为空：同 acquire
        // [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]
        if objs.is_empty() {
            return create_and_queue(
                q,
                CL_COMMAND_RELEASE_EXTERNAL_MEM_OBJECTS_KHR,
                evs,
                event,
                false,
                Box::new(|_, _| Ok(())),
            );
        }

        check_ext_mem_objects(&q, object, &objs, false)?;

        // 状态在入队时改，理由同 acquire
        for obj in &objs {
            obj.set_acquired(false);
        }

        // 同步沿用共享栅栏的做法：CL 的提交末尾把自己的栅栏推到点 w，D3D11 一侧在后续
        // 命令前等这一份。栅栏的导出口同样在外部信号量一侧，所以这里只把 release 排成一条
        // 命令，完成事件代表此前提交的 CL 命令都做完了。
        let work: EventSig = Box::new(move |_, _| Ok(()));
        let res = create_and_queue(
            q,
            CL_COMMAND_RELEASE_EXTERNAL_MEM_OBJECTS_KHR,
            evs,
            event,
            false,
            work,
        );

        if res.is_err() {
            for obj in &objs {
                obj.set_acquired(true);
            }
        }

        res
    }
}
