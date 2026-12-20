// Copyright 2025 Red Hat.
// SPDX-License-Identifier: MIT

use {
    crate::{
        api::{
            event::create_and_queue,
            icd::{ArcedCLObject, BaseCLObject, CLResult, ReferenceCountedAPIPointer},
            util::{event_list_from_cl, CLInfo, CLInfoRes, CLInfoValue},
        },
        core::{
            context::Context,
            device::Device,
            queue::Queue,
            semaphore::{
                sema_handle_type_name, sema_handle_type_reject_reason, sema_payload_is_point,
                sema_payload_list_missing, sema_payload_missing_reason, sema_payload_schedules,
                sema_reject, Semaphore, SemaphoreHandle, SemaphorePoint, SEMA_HANDLE_D3D12_FENCE,
            },
        },
    },
    mesa_rust_util::{
        conversion::TryIntoWithErr,
        properties::{MultiValProperties, Properties},
        ptr::CheckedPtr,
    },
    // 本平台不收的几种信号量句柄类型：cl_ext.h 把它们的定义放在 CL_ENABLE_BETA_EXTENSIONS
    // 之下，OpenCL 的绑定里没有，取自判定头的同名常量
    mesa_rust_gen::{
        RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_FD,
        RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32,
        RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32_KMT,
        RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32_NAME,
    },
    rusticl_opencl_gen::*,
    rusticl_proc_macros::{cl_entrypoint, cl_info_entrypoint},
    std::{
        ffi::{c_int, c_void},
        mem,
        sync::Arc,
    },
};

#[cl_info_entrypoint(clGetSemaphoreInfoKHR)]
unsafe impl CLInfo<cl_semaphore_info_khr> for cl_semaphore_khr {
    fn query(&self, q: cl_semaphore_info_khr, v: CLInfoValue) -> CLResult<CLInfoRes> {
        let sema = Semaphore::ref_from_raw(*self)?;

        match q {
            CL_SEMAPHORE_CONTEXT_KHR => {
                v.write::<cl_context>(cl_context::from_ptr(Arc::as_ptr(&sema.ctx)))
            }
            CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR => {
                v.write::<&[cl_device_id]>(&[cl_device_id::from_ptr(sema.dev)])
            }
            CL_SEMAPHORE_EXPORT_HANDLE_TYPES_KHR => {
                // In reality it's a list, but we are not supporting more than one anyway, so Option
                // is fine here.
                match sema.handle_type {
                    Some(handle_type) => {
                        v.write::<&[cl_external_semaphore_handle_type_khr]>(&[handle_type])
                    }
                    None => v.write::<&[cl_external_semaphore_handle_type_khr]>(&[]),
                }
            }
            // Exporting a semaphore handle from a semaphore that was created by importing an
            // external semaphore handle is not permitted.
            CL_SEMAPHORE_EXPORTABLE_KHR => {
                v.write::<cl_bool>((!sema.imported && sema.handle_type.is_some()).into())
            }
            CL_SEMAPHORE_PAYLOAD_KHR => {
                v.write::<cl_semaphore_payload_khr>(sema.is_signalled().into())
            }
            CL_SEMAPHORE_PROPERTIES_KHR => {
                v.write::<&MultiValProperties<cl_semaphore_properties_khr>>(&sema.props)
            }
            CL_SEMAPHORE_REFERENCE_COUNT_KHR => v.write::<cl_uint>(Semaphore::refcnt(*self)?),
            CL_SEMAPHORE_TYPE_KHR => v.write::<cl_semaphore_type_khr>(CL_SEMAPHORE_TYPE_BINARY_KHR),
            _ => Err(CL_INVALID_VALUE),
        }
    }
}

#[cl_entrypoint(clCreateSemaphoreWithPropertiesKHR)]
fn create_semaphore(
    context: cl_context,
    sema_props: *const cl_semaphore_properties_khr,
) -> CLResult<cl_semaphore_khr> {
    let context = Context::arc_from_raw(context)?;

    // CL_INVALID_VALUE if sema_props is NULL
    if sema_props.is_null() {
        sema_reject(
            "clCreateSemaphoreWithPropertiesKHR",
            "sema_props",
            0,
            "sema_props is NULL, the minimum property set CL_SEMAPHORE_TYPE_KHR is missing",
        );
        return Err(CL_INVALID_VALUE);
    }

    let mut handle = None;
    let mut sema_type = 0;
    let mut dev = None;
    let mut handle_type = None;
    let sema_props = unsafe {
        MultiValProperties::new(
            sema_props,
            &[
                CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR.into(),
                CL_SEMAPHORE_EXPORT_HANDLE_TYPES_KHR.into(),
            ],
        )
        // CL_INVALID_PROPERTY [..] if the same property name is specified more than once.
        .ok_or(CL_INVALID_PROPERTY)?
    };

    for (key, vals) in sema_props.iter() {
        // CL_INVALID_PROPERTY if a property name in sema_props is not a supported property name
        let key = u32::try_from(key).or(Err(CL_INVALID_PROPERTY))?;
        match key {
            CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR => {
                // CL_INVALID_DEVICE if CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR is specified as part of
                // sema_props, but it does not identify exactly one valid device;
                let Some((&dev_in, &[])) = vals.split_first() else {
                    sema_reject(
                        "clCreateSemaphoreWithPropertiesKHR",
                        "CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR",
                        vals.len() as i64,
                        "the device handle list must identify exactly one device",
                    );
                    return Err(CL_INVALID_DEVICE);
                };

                let dev_raw = dev_in as i64;
                let Some(dev_in) = Device::ref_from_raw(dev_in as _)?.to_static() else {
                    sema_reject(
                        "clCreateSemaphoreWithPropertiesKHR",
                        "CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR",
                        dev_raw,
                        "the device handle is not a device of this implementation",
                    );
                    return Err(CL_INVALID_DEVICE);
                };

                // CL_INVALID_DEVICE [..] if a device identified by
                // CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR is not one of the devices within context.
                if !context.devs.contains(&dev_in) {
                    sema_reject(
                        "clCreateSemaphoreWithPropertiesKHR",
                        "CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR",
                        dev_raw,
                        "the device is not one of the devices within context",
                    );
                    return Err(CL_INVALID_DEVICE);
                }

                dev = Some(dev_in);
            }
            CL_SEMAPHORE_EXPORT_HANDLE_TYPES_KHR => {
                if let Some((&handle_type_in, remaining)) = vals.split_first() {
                    // CL_INVALID_VALUE if more than one semaphore handle type is specified in the
                    // CL_SEMAPHORE_EXPORT_HANDLE_TYPES_KHR list.
                    if !remaining.is_empty() {
                        sema_reject(
                            "clCreateSemaphoreWithPropertiesKHR",
                            "CL_SEMAPHORE_EXPORT_HANDLE_TYPES_KHR",
                            vals.len() as i64,
                            "the export handle type list takes exactly one handle type",
                        );
                        return Err(CL_INVALID_VALUE);
                    }

                    let handle_type_in = handle_type_in.try_into_with_err(CL_INVALID_PROPERTY)?;
                    // 本平台只导出一种句柄类型，表里报的与这里收的是同一个值
                    if let Some(reason) = sema_handle_type_reject_reason(handle_type_in) {
                        sema_reject(
                            "clCreateSemaphoreWithPropertiesKHR",
                            "CL_SEMAPHORE_EXPORT_HANDLE_TYPES_KHR",
                            handle_type_in as i64,
                            reason,
                        );
                        return Err(CL_INVALID_PROPERTY);
                    }
                    handle_type = Some(handle_type_in);
                }
            }
            CL_SEMAPHORE_HANDLE_SYNC_FD_KHR => {
                #[cfg(windows)]
                {
                    // Windows 上没有 sync fd 这条路：报的句柄类型只有 NT 句柄
                    sema_reject(
                        "clCreateSemaphoreWithPropertiesKHR",
                        "CL_SEMAPHORE_HANDLE_SYNC_FD_KHR",
                        vals[0] as i64,
                        "sync fd handles are not supported on Windows",
                    );
                    return Err(CL_INVALID_PROPERTY);
                }
                #[cfg(not(windows))]
                {
                    handle = Some(SemaphoreHandle::SyncFD(
                        // we cast to a signed int to be able to handle negative FDs such as -1.
                        //
                        // CL_INVALID_PROPERTY [..] if the value specified for a supported property name
                        // is not valid
                        (vals[0] as i64).try_into_with_err(CL_INVALID_PROPERTY)?,
                    ));
                }
            }
            // NT 句柄：D3D11 或 D3D12 的共享栅栏。句柄归调用方传进来，导入成功后归实现所有
            SEMA_HANDLE_D3D12_FENCE => {
                #[cfg(windows)]
                {
                    let [raw] = vals else {
                        sema_reject(
                            "clCreateSemaphoreWithPropertiesKHR",
                            "CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR",
                            vals.len() as i64,
                            "the handle type property takes exactly one handle",
                        );
                        return Err(CL_INVALID_PROPERTY);
                    };
                    handle = Some(SemaphoreHandle::Win32(*raw as usize));
                }
                #[cfg(not(windows))]
                {
                    // 其它平台上没有 NT 句柄：句柄类型表里也没有这一项
                    sema_reject(
                        "clCreateSemaphoreWithPropertiesKHR",
                        "CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR",
                        vals.first().copied().unwrap_or(0) as i64,
                        "NT handles only exist on Windows",
                    );
                    return Err(CL_INVALID_PROPERTY);
                }
            }
            CL_SEMAPHORE_TYPE_KHR => {
                // CL_INVALID_PROPERTY [..] if the value specified for a supported property name is
                // not valid
                sema_type = vals[0].try_into_with_err(CL_INVALID_PROPERTY)?;
                if sema_type != CL_SEMAPHORE_TYPE_BINARY_KHR {
                    sema_reject(
                        "clCreateSemaphoreWithPropertiesKHR",
                        "CL_SEMAPHORE_TYPE_KHR",
                        sema_type as i64,
                        "only CL_SEMAPHORE_TYPE_BINARY_KHR is supported",
                    );
                    return Err(CL_INVALID_PROPERTY);
                }
            }
            // 句柄类型的属性键：本平台只收 D3D12 栅栏一种。这几种 cl_ext.h 有定义，本平台
            // 的句柄类型表里没有，导入请改用 CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR
            RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_FD
            | RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32
            | RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32_KMT
            | RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32_NAME => {
                sema_reject(
                    "clCreateSemaphoreWithPropertiesKHR",
                    sema_handle_type_name(key),
                    vals.first().copied().unwrap_or(0) as i64,
                    "handle type is not CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR, import with that handle type",
                );
                return Err(CL_INVALID_PROPERTY);
            }
            // CL_INVALID_PROPERTY if a property name in sema_props is not a supported property name
            _ => {
                sema_reject(
                    "clCreateSemaphoreWithPropertiesKHR",
                    &format!("property 0x{key:04x}"),
                    vals.first().copied().unwrap_or(0) as i64,
                    "property name is not supported, import external semaphores with CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR",
                );
                return Err(CL_INVALID_PROPERTY);
            }
        }
    }

    let dev = match dev {
        Some(dev) => dev,
        None => {
            // CL_INVALID_PROPERTY [..] Additionally, if context is a multiple device context and
            // sema_props does not specify CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR.
            let Some((dev_from_ctx, &[])) = context.devs.split_first() else {
                sema_reject(
                    "clCreateSemaphoreWithPropertiesKHR",
                    "CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR",
                    context.devs.len() as i64,
                    "context is a multiple device context and sema_props does not specify CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR",
                );
                return Err(CL_INVALID_PROPERTY);
            };

            // If CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR is not specified as part of sema_props, the
            // semaphore object created by clCreateSemaphoreWithPropertiesKHR is by default
            // associated with all devices in the context.
            dev_from_ctx
        }
    };

    // CL_INVALID_VALUE [..] if sema_props do not specify <property, value> pairs for minimum set of
    // properties (i.e. CL_SEMAPHORE_TYPE_KHR) required for successful creation of a
    // cl_semaphore_khr
    if sema_type == 0 {
        sema_reject(
            "clCreateSemaphoreWithPropertiesKHR",
            "CL_SEMAPHORE_TYPE_KHR",
            0,
            "sema_props does not specify CL_SEMAPHORE_TYPE_KHR",
        );
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_OPERATION If props_list specifies a cl_external_semaphore_handle_type_khr followed
    // by a handle as well as CL_SEMAPHORE_EXPORT_HANDLE_TYPES_KHR. Exporting a semaphore handle
    // from a semaphore that was created by importing an external semaphore handle is not permitted.
    if handle_type.is_some() && handle.is_some() {
        sema_reject(
            "clCreateSemaphoreWithPropertiesKHR",
            "CL_SEMAPHORE_EXPORT_HANDLE_TYPES_KHR",
            handle_type.map_or(0, |handle_type| handle_type as i64),
            "exporting a handle from a semaphore created by importing one is not permitted",
        );
        return Err(CL_INVALID_OPERATION);
    }

    Ok(Semaphore::new(context, sema_props, dev, handle_type, handle)?.into_cl())

    // CL_INVALID_DEVICE if one or more devices identified by properties CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR cannot import the requested external semaphore handle type.
}

#[cl_entrypoint(clEnqueueSignalSemaphoresKHR)]
fn enqueue_signal_semaphores(
    command_queue: cl_command_queue,
    num_sema_objects: cl_uint,
    sema_objects: *const cl_semaphore_khr,
    sema_payload_list: *const cl_semaphore_payload_khr,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    // CL_INVALID_VALUE if num_sema_objects is 0.
    if num_sema_objects == 0 {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_SEMAPHORE_KHR if any of the semaphore objects specified by sema_objects is not
    // valid.
    let semas = Semaphore::arcs_from_arr(sema_objects, num_sema_objects)?;

    // CL_INVALID_CONTEXT if the context associated with command_queue and any of the semaphore
    // objects in sema_objects are not the same
    if semas.iter().any(|sema| sema.ctx != q.context) {
        return Err(CL_INVALID_CONTEXT);
    }

    // CL_INVALID_COMMAND_QUEUE [..] if the device associated with command_queue is not same as one
    // of the devices specified by CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR at the time of creating one
    // or more of sema_objects, or if one or more of sema_objects belong to a context that does not
    // contain a device associated with command_queue.
    for sema in &semas {
        if q.device != sema.dev || !sema.ctx.devs.contains(&q.device) {
            return Err(CL_INVALID_COMMAND_QUEUE);
        }
    }

    let points = sema_points("clEnqueueSignalSemaphoresKHR", &semas, sema_payload_list)?;

    let work = Semaphore::gpu_signal(semas, &q, points);
    create_and_queue(q, CL_COMMAND_SEMAPHORE_SIGNAL_KHR, evs, event, false, work)
}

#[cl_entrypoint(clEnqueueWaitSemaphoresKHR)]
fn enqueue_wait_semaphores(
    command_queue: cl_command_queue,
    num_sema_objects: cl_uint,
    sema_objects: *const cl_semaphore_khr,
    sema_payload_list: *const cl_semaphore_payload_khr,
    num_events_in_wait_list: cl_uint,
    event_wait_list: *const cl_event,
    event: *mut cl_event,
) -> CLResult<()> {
    let q = Queue::arc_from_raw(command_queue)?;
    let evs = event_list_from_cl(&q, num_events_in_wait_list, event_wait_list)?;

    // CL_INVALID_VALUE if num_sema_objects is 0.
    if num_sema_objects == 0 {
        return Err(CL_INVALID_VALUE);
    }

    // CL_INVALID_SEMAPHORE_KHR if any of the semaphore objects specified by sema_objects is not
    // valid.
    let semas = Semaphore::arcs_from_arr(sema_objects, num_sema_objects)?;

    // CL_INVALID_CONTEXT if the context associated with command_queue and any of the semaphore
    // objects in sema_objects are not the same
    if semas.iter().any(|sema| sema.ctx != q.context) {
        return Err(CL_INVALID_CONTEXT);
    }

    // CL_INVALID_COMMAND_QUEUE [..] if the device associated with command_queue is not same as one
    // of the devices specified by CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR at the time of creating one
    // or more of sema_objects, or if one or more of sema_objects belong to a context that does not
    // contain a device associated with command_queue.
    for sema in &semas {
        if q.device != sema.dev || !sema.ctx.devs.contains(&q.device) {
            return Err(CL_INVALID_COMMAND_QUEUE);
        }
    }

    let points = sema_points("clEnqueueWaitSemaphoresKHR", &semas, sema_payload_list)?;

    create_and_queue(
        q,
        CL_COMMAND_SEMAPHORE_WAIT_KHR,
        evs,
        event,
        false,
        Box::new(move |_, ctx| {
            for (sema, point) in semas.into_iter().zip(points) {
                sema.gpu_wait(ctx, point)?;
            }
            Ok(())
        }),
    )
}

/// 取出等待与信号的取值，换成每一项要排进 GPU 的点。按句柄类型判每一项要不要取值：不要取值
/// 的项照规范忽略应用给的取值
/// [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]。
/// 要取值而 sema_payload_list 为 NULL 时返回 CL_INVALID_VALUE，原因行写对象、句柄类型与缺值的
/// 序号 [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]。
///
/// 回的表与 semas 一一对应：At 是应用给的点，DriverPicks 表示点由驱动按自己的计数取，
/// Skip 表示这一项不排。栅栏由两侧驱动的信号量（driven_outside：按 D3D12 栅栏导入的、建来
/// 导出的）在应用给了取值表时用表里的取值当点：对方按应用给的值等与发，驱动自己取的点与那些
/// 值对不上。取值表为 NULL 时全部由驱动取点。
fn sema_points(
    entrypoint: &'static str,
    semas: &[Arc<Semaphore>],
    payload_list: *const cl_semaphore_payload_khr,
) -> CLResult<Vec<SemaphorePoint>> {
    let needs_payload: Vec<bool> = semas.iter().map(|sema| sema.needs_payload()).collect();
    let required = needs_payload.iter().any(|&needs| needs);

    if sema_payload_list_missing(required, payload_list.is_null()) {
        // 原因行写对象、句柄类型与缺值的序号
        let index = needs_payload.iter().position(|&needs| needs).unwrap_or(0);
        sema_reject(
            entrypoint,
            "sema_payload_list",
            index as i64,
            sema_payload_missing_reason(),
        );
        return Err(CL_INVALID_VALUE);
    }

    // 每一项的点取不取表里的取值。没有一项要取时表可以照规范为 NULL，也就不解引用它
    let uses_payload: Vec<bool> = semas
        .iter()
        .zip(&needs_payload)
        .map(|(sema, &needs)| {
            sema_payload_is_point(
                u32::from(needs),
                u32::from(sema.driven_outside()),
                i32::from(payload_list.is_null()),
            )
        })
        .collect();

    if !uses_payload.iter().any(|&uses| uses) {
        return Ok(vec![SemaphorePoint::DriverPicks; semas.len()]);
    }

    // SAFETY: 规范要求 sema_payload_list 指向 num_sema_objects 个取值
    let payloads = unsafe { std::slice::from_raw_parts(payload_list, semas.len()) };

    Ok(uses_payload
        .iter()
        .zip(payloads)
        .map(|(&uses, &payload)| {
            // 不取表里取值的项：点由驱动按自己的计数取
            if !uses {
                return SemaphorePoint::DriverPicks;
            }

            // 取值为 0：规范没有写（无参考），这一项不排 GPU 等待或信号
            if !sema_payload_schedules(payload) {
                return SemaphorePoint::Skip;
            }

            SemaphorePoint::At(payload)
        })
        .collect())
}

#[cl_entrypoint(clGetSemaphoreHandleForTypeKHR)]
fn get_semaphore_handle_for_type(
    sema_object: cl_semaphore_khr,
    device: cl_device_id,
    handle_type: cl_external_semaphore_handle_type_khr,
    handle_size: usize,
    handle_ptr: *mut c_void,
    handle_size_ret: *mut usize,
) -> CLResult<()> {
    let sema = Semaphore::ref_from_raw(sema_object)?;
    let dev = Device::ref_from_raw(device)?;

    // CL_INVALID_DEVICE [..] if sema_object belongs to a context that is not associated with
    // device.
    if !sema.ctx.devs.contains(&dev) {
        return Err(CL_INVALID_DEVICE);
    }

    // CL_INVALID_VALUE if the requested external semaphore handle type was not specified when
    // sema_object was created.
    if sema.handle_type != Some(handle_type) {
        return Err(CL_INVALID_VALUE);
    }

    // 句柄的大小按类型定：sync fd 是一个 int，NT 句柄是一个指针宽的值
    let handle_bytes = if handle_type == SEMA_HANDLE_D3D12_FENCE {
        mem::size_of::<*mut c_void>()
    } else {
        mem::size_of::<c_int>()
    };

    unsafe { handle_size_ret.write_checked(handle_bytes) };
    if !handle_ptr.is_null() {
        // CL_INVALID_VALUE if the size in bytes specified by handle_size is less than size of the
        // requested handle and handle_ptr is not NULL.
        if handle_size < handle_bytes {
            return Err(CL_INVALID_VALUE);
        }

        if handle_type == SEMA_HANDLE_D3D12_FENCE {
            // 句柄归调用方，用完 CloseHandle
            let handle = sema.win32_handle()?;
            unsafe {
                handle_ptr.cast::<*mut c_void>().write(handle);
            }
        } else {
            let fd = sema.fd()?;
            unsafe {
                handle_ptr.cast::<c_int>().write(fd);
            }
        }
    }

    Ok(())
}

#[cl_entrypoint(clReleaseSemaphoreKHR)]
fn release_semaphore(sema_object: cl_semaphore_khr) -> CLResult<()> {
    Semaphore::release(sema_object)
}

#[cl_entrypoint(clRetainSemaphoreKHR)]
fn retain_semaphore(sema_object: cl_semaphore_khr) -> CLResult<()> {
    Semaphore::retain(sema_object)
}

#[cl_entrypoint(clReImportSemaphoreSyncFdKHR)]
fn re_import_semaphore_sync_fd(
    sema_object: cl_semaphore_khr,
    reimport_props: *mut cl_semaphore_reimport_properties_khr,
    fd: c_int,
) -> CLResult<()> {
    let sema = Semaphore::ref_from_raw(sema_object)?;

    // CL_INVALID_SEMAPHORE_KHR if a CL_SEMAPHORE_HANDLE_SYNC_FD_KHR handle was not imported when
    // sema_object was created.
    if sema.imported_handle_type != Some(CL_SEMAPHORE_HANDLE_SYNC_FD_KHR) {
        sema_reject(
            "clReImportSemaphoreSyncFdKHR",
            "semaphore object",
            sema_object as usize as i64,
            "the semaphore was not created from a sync fd handle",
        );
        return Err(CL_INVALID_SEMAPHORE_KHR);
    }

    // reimport_props is an optional list of properties that affect the re-import behavior. [..] If
    // no properties are required, reimport_props may be NULL. This extension does not define any
    // optional properties.
    // SAFETY: The list is terminated with the special property 0.
    let props = unsafe { Properties::new(reimport_props) }.ok_or(CL_INVALID_PROPERTY)?;
    if !props.is_empty() {
        // We don't support any optional properties, so just throw an error for now.
        return Err(CL_INVALID_PROPERTY);
    }

    // CL_INVALID_VALUE if fd is invalid.
    sema.reimport(fd)
}
