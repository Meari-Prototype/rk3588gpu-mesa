// Copyright 2020 Red Hat.
// SPDX-License-Identifier: MIT

use crate::api::icd::*;
use crate::api::types::*;
use crate::api::util::*;
use crate::core::context::*;
use crate::core::d3d_share::D3DShare;
use crate::core::device::*;
use crate::core::format::*;
use crate::core::gl::*;
use crate::core::platform::*;
use crate::core::queue::*;
use crate::core::util::*;
use crate::impl_cl_type_trait;
use crate::impl_cl_type_trait_base;
use crate::perf_warning;

use mesa_rust::pipe::context::*;
use mesa_rust::pipe::resource::*;
use mesa_rust::pipe::screen::ResourceType;
use mesa_rust::pipe::transfer::*;
use mesa_rust_gen::*;
use mesa_rust_util::conversion::*;
use mesa_rust_util::properties::{MultiValProperties, Properties};
use mesa_rust_util::ptr::AllocSize;
use mesa_rust_util::ptr::TrackedPointers;
use rusticl_opencl_gen::*;

use std::alloc;
use std::alloc::Layout;
use std::cmp;
use std::collections::btree_map::Entry;
use std::collections::HashMap;
use std::convert::TryInto;
use std::fmt::Debug;
use std::hash::Hash;
use std::mem;
use std::num::NonZeroU64;
use std::ops::Deref;
use std::os::raw::c_void;
use std::ptr;
use std::sync::Arc;
use std::sync::Mutex;
use std::sync::atomic::AtomicBool;
use std::sync::MutexGuard;

struct Mapping<T> {
    layout: Layout,
    writes: bool,
    ptr: Option<MutMemoryPtr>,
    /// reference count from the API perspective. Once it reaches 0, we need to write back the
    /// mappings content to the GPU resource.
    count: u32,
    inner: T,
}

impl<T> Mapping<T> {
    fn size(&self) -> usize {
        self.layout.size()
    }
}

impl<T> Drop for Mapping<T> {
    fn drop(&mut self) {
        if let Some(ptr) = &self.ptr {
            unsafe {
                alloc::dealloc(ptr.as_ptr().cast(), self.layout);
            }
        }
    }
}

impl<T> AllocSize<usize> for Mapping<T> {
    fn size(&self) -> usize {
        self.layout.size()
    }
}

impl<T> Deref for Mapping<T> {
    type Target = T;

    fn deref(&self) -> &Self::Target {
        &self.inner
    }
}

struct BufferMapping {
    offset: usize,
}

struct ImageMapping {
    origin: CLVec<usize>,
    region: CLVec<usize>,
}

#[repr(transparent)]
#[derive(Clone, Copy)]
pub struct ConstMemoryPtr {
    ptr: *const c_void,
}
unsafe impl Send for ConstMemoryPtr {}
unsafe impl Sync for ConstMemoryPtr {}

impl ConstMemoryPtr {
    pub fn as_ptr(&self) -> *const c_void {
        self.ptr
    }

    /// # Safety
    ///
    /// Users need to ensure that `ptr` is only accessed in a thread-safe manner sufficient for
    /// [Send] and [Sync]
    pub unsafe fn from_ptr(ptr: *const c_void) -> Self {
        Self { ptr: ptr }
    }
}

impl Debug for ConstMemoryPtr {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        self.ptr.fmt(f)
    }
}

impl From<MutMemoryPtr> for ConstMemoryPtr {
    fn from(value: MutMemoryPtr) -> Self {
        Self {
            ptr: value.ptr.cast(),
        }
    }
}

#[repr(transparent)]
#[derive(Clone, Copy)]
pub struct MutMemoryPtr {
    ptr: *mut c_void,
}
unsafe impl Send for MutMemoryPtr {}
unsafe impl Sync for MutMemoryPtr {}

impl Debug for MutMemoryPtr {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        self.ptr.fmt(f)
    }
}

impl MutMemoryPtr {
    pub fn as_ptr(&self) -> *mut c_void {
        self.ptr
    }

    /// # Safety
    ///
    /// Users need to ensure that `ptr` is only accessed in a thread-safe manner sufficient for
    /// [Send] and [Sync]
    pub unsafe fn from_ptr(ptr: *mut c_void) -> Self {
        Self { ptr: ptr }
    }
}

#[derive(Copy, Clone, Debug, PartialEq)]
pub enum ResourceValidityEntity {
    Host,
    Device(&'static Device),
}

/// Allocation with real GPU backing storage. Tracks on which device the content is valid on.
pub struct ResourceAllocation {
    pub res: HashMap<&'static Device, PipeResourceOwned>,
    valid_on: Mutex<Vec<ResourceValidityEntity>>,
    // it's a bit hacky, but storing the pointer as `usize` gives us `Send` and `Sync`. The
    // application is required to ensure no data races exist on the memory anyway.
    host_ptr: usize,
    hostptr_devs: Vec<ResourceValidityEntity>,
    // this might be non zero for dma-buf imported resources
    offset: usize,
}

impl ResourceAllocation {
    /// # Panics
    ///
    /// valid_on needs to be a Vec with at least one element, will panic otherwise.
    fn get_best_valid_entity_for_transfer(
        valid_on: &MutexGuard<Vec<ResourceValidityEntity>>,
    ) -> ResourceValidityEntity {
        // We want to avoid having to copy over the PCIe bus, so we prefer an entity which is either
        // the host itself or a device using host memory.
        let res = valid_on.iter().min_by_key(|entity| match entity {
            ResourceValidityEntity::Host => 0,
            ResourceValidityEntity::Device(dev) => {
                if dev.unified_memory() {
                    1
                } else {
                    2
                }
            }
        });

        *res.unwrap()
    }

    /// Small helper function to indicate when transparent migration is never required, e.g. if it's
    /// a single device allocation with no hostptr.
    fn can_skip_migration(&self) -> bool {
        match self.hostptr_devs.len() {
            // If storage isn't shared between devices, we only need to migrate when there is more
            // than one device.
            0 => self.res.len() == 1,

            // If all devices use a host_ptr allocation, the content is automatically synchronized
            // as they share the same storage. The - 1 is required as the Host is also part of
            // `hostptr_devs`.
            len => len - 1 == self.res.len(),
        }
    }

    /// Returns the GPU resource for the device `ctx` is associated with. It will transparently
    /// migrate the data to the GPU.
    /// TODO: add a map function to return a mapping to the resource of one device the data is valid
    ///       on instead of migrating if the user would simply map the resource anyway.
    fn get_res_for_access(&self, ctx: &QueueContext, rw: RWFlags) -> CLResult<&PipeResourceOwned> {
        let dev = ctx.dev;
        let dev_entity = ResourceValidityEntity::Device(dev);
        let Some(to_res) = self.res.get(dev) else {
            // 只有外部内存按部分设备导入时才会缺某台设备的资源（ext_mem_import_handles）
            ext_mem_reject(
                "memory object",
                "device of the command queue",
                dev as *const Device as usize as i64,
                "the memory object has no storage on this device, it was imported with a \
                 CL_MEM_DEVICE_HANDLE_LIST_KHR that leaves this device out",
            );
            return Err(CL_OUT_OF_HOST_MEMORY);
        };

        // in most cases we can skip most of the work below.
        if self.can_skip_migration() {
            return Ok(to_res);
        }

        let Ok(mut valid_on) = self.valid_on.lock() else {
            return Err(CL_OUT_OF_HOST_MEMORY);
        };

        // If the content isn't valid on dev we need to migrate it to it.
        if matches!(rw, RWFlags::RD | RWFlags::RW) && !valid_on.contains(&dev_entity) {
            // valid_on is a vec with at least one element, so this call won't panic.
            let entity = Self::get_best_valid_entity_for_transfer(&valid_on);

            let helper_ctx;
            let map;
            let flush;

            if Platform::dbg().memory {
                eprintln!("migrating {self:?} from {entity:?} to {dev_entity:?}");
            }

            if to_res.is_buffer() {
                let ptr;
                match entity {
                    ResourceValidityEntity::Host => {
                        flush = false;
                        ptr = self.host_ptr as *mut c_void;
                    }
                    ResourceValidityEntity::Device(dev) => {
                        flush = true;

                        let from_res = &self.res[dev];
                        helper_ctx = dev.helper_ctx();

                        // update the resource and wait for the operation to finish. We also map the resources
                        // unsynchronized as we can't block or flush any other contexts here as this might cause
                        // deadlocks.
                        map = helper_ctx
                            .map_buffer_unsynchronized(
                                from_res,
                                0,
                                from_res.width() as i32,
                                RWFlags::RD,
                            )
                            .ok_or(CL_OUT_OF_HOST_MEMORY)?;

                        ptr = map.ptr();
                    }
                }

                ctx.buffer_subdata(to_res, 0, ptr, to_res.width());
            } else {
                let ResourceValidityEntity::Device(dev) = entity else {
                    // we don't support migrating from host_ptr for images yet. It's also not needed
                    // because the Image struct has a more optimized way of doing things there.
                    unimplemented!();
                };

                flush = true;
                let from_res = &self.res[dev];
                helper_ctx = dev.helper_ctx();

                // update the resource and wait for the operation to finish. We also map the resources
                // unsynchronized as we can't block or flush any other contexts here as this might cause
                // deadlocks.
                let bx = pipe_box {
                    width: from_res.width() as i32,
                    height: from_res.height() as i32,
                    depth: from_res.depth() as i16,
                    ..Default::default()
                };

                map = helper_ctx
                    .map_texture_unsynchronized(from_res, &bx, RWFlags::RD)
                    .ok_or(CL_OUT_OF_HOST_MEMORY)?;

                let row_pitch: u32 = map.row_pitch();
                let slice_pitch: usize = map.slice_pitch();

                let bx = pipe_box {
                    width: to_res.width() as i32,
                    height: to_res.height() as i32,
                    depth: to_res.depth() as i16,
                    ..Default::default()
                };

                ctx.texture_subdata(to_res, &bx, map.ptr(), row_pitch, slice_pitch);
            }

            // TODO: we really kinda need to figure out how we can make the compiler scream, that
            //       temporarily mapped memory might be accessed at some random point in the future
            //       by a GPU unless it's queues are flushed and processed.
            if flush {
                ctx.flush().wait();
            }
        }

        if matches!(rw, RWFlags::WR | RWFlags::RW) {
            // If the user writes to it it's not valid on any other device anymore.
            valid_on.clear();
        }

        if !valid_on.contains(&dev_entity) {
            // if we update one hostptr resource, we update them all.
            if self.hostptr_devs.contains(&dev_entity) {
                valid_on.extend_from_slice(&self.hostptr_devs);
            } else {
                valid_on.push(ResourceValidityEntity::Device(dev));
            }
        }

        Ok(to_res)
    }

    pub fn migrate_to_hostptr(&self, ctx: &QueueContext, rw: RWFlags) -> CLResult<()> {
        let host_entity = ResourceValidityEntity::Host;
        let host_ptr = self.host_ptr as *mut c_void;

        // in most cases we can skip most of the work below.
        if self.can_skip_migration() || host_ptr.is_null() {
            return Ok(());
        }

        let Ok(mut valid_on) = self.valid_on.lock() else {
            return Err(CL_OUT_OF_HOST_MEMORY);
        };

        // If the content isn't valid on the host we need to migrate it to it.
        if matches!(rw, RWFlags::RD | RWFlags::RW) && !valid_on.contains(&host_entity) {
            let ctx_dev_entity = ResourceValidityEntity::Device(ctx.dev);
            let mut entity = ctx_dev_entity;

            if !valid_on.contains(&entity) {
                // valid_on is a vec with at least one element, so this call won't panic.
                entity = Self::get_best_valid_entity_for_transfer(&valid_on);
            }

            debug_assert!(entity != ResourceValidityEntity::Host);

            let ResourceValidityEntity::Device(from_dev) = entity else {
                // we check if `valid_on` contains a host entity above, so this should never happen.
                unreachable!();
            };

            let helper_ctx;
            let map;
            let from_res = &self.res[from_dev];

            assert!(
                from_res.is_buffer(),
                "Transparent resource migration only supported on buffers."
            );

            if from_dev == ctx.dev {
                map = ctx
                    .buffer_map(from_res, 0, from_res.width() as i32, RWFlags::RD)
                    .ok_or(CL_OUT_OF_HOST_MEMORY)?;
            } else {
                helper_ctx = from_dev.helper_ctx();
                // update the resource and wait for the operation to finish. We also map the resources
                // unsynchronized as we can't block or flush any other contexts here as this might cause
                // deadlocks.
                map = helper_ctx
                    .map_buffer_unsynchronized(from_res, 0, from_res.width() as i32, RWFlags::RD)
                    .ok_or(CL_OUT_OF_HOST_MEMORY)?;
            }

            let ptr = map.ptr();
            // SAFETY: The application promises, that host_ptr is big enough to hold the entire
            //         content of the buffer, also `ptr` is the mapped resource containing at least
            //         `from_res.width()` bytes. Also both pointers do not overlap.
            unsafe {
                ptr::copy_nonoverlapping(ptr, host_ptr, from_res.width() as usize);
            }
        }

        if matches!(rw, RWFlags::WR | RWFlags::RW) {
            // If the user writes to it it's not valid on any other device anymore.
            valid_on.clear();
        }

        if !valid_on.contains(&host_entity) {
            // if we update the hostptr, we update all devices having a hostptr allocation.
            valid_on.extend_from_slice(&self.hostptr_devs);
        }

        Ok(())
    }
}

impl Debug for ResourceAllocation {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_fmt(format_args!("ResourceAllocation@{:?}", self as *const _))
    }
}

pub struct SubAllocation {
    mem: Mem,
    // offset relative to the actual resource, not relative to `mem`. This saves us a few
    // calculations and we only need the total amount anyway.
    offset: usize,
}

pub struct SvmAllocation {
    alloc: Arc<Allocation>,
    offset: usize,
}

/// Abstraction over the memory allocation. It might be a real GPU backing storage or simply a sub
/// allocation over an existing memory object.
pub enum Allocation {
    Resource(ResourceAllocation),
    SubAlloc(SubAllocation),
    Svm(SvmAllocation),
}

// TODO: - Once it's used for more stuff might make sense to split it into an Image and Buffer
//         variant.
//       - Instead of doing full migration every time, it could also do it for only parts of the
//         allocation.
impl Allocation {
    /// Creates a new allocation object assuming the initial data is valid on every device.
    pub fn new(
        res: HashMap<&'static Device, PipeResourceOwned>,
        offset: usize,
        host_ptr: *mut c_void,
    ) -> Self {
        let hostptr_devs = if !host_ptr.is_null() {
            res.iter()
                // we only add devices we actually have a host ptr resource for
                .filter_map(|(&dev, res)| {
                    res.is_user().then_some(ResourceValidityEntity::Device(dev))
                })
                // and the host itself
                .chain([ResourceValidityEntity::Host])
                .collect()
        } else {
            Vec::new()
        };

        let mut valid_on: Vec<_> = res
            .keys()
            .copied()
            .map(ResourceValidityEntity::Device)
            .collect();
        if !host_ptr.is_null() {
            valid_on.push(ResourceValidityEntity::Host);
        }

        Self::Resource(ResourceAllocation {
            valid_on: Mutex::new(valid_on),
            res: res,
            host_ptr: host_ptr as usize,
            hostptr_devs: hostptr_devs,
            offset: offset,
        })
    }

    fn new_sub(mem: Mem, offset: usize) -> Self {
        Self::SubAlloc(SubAllocation {
            // we precalculate the entire offset here.
            offset: offset + mem.alloc.offset(),
            mem: mem,
        })
    }

    fn new_svm(alloc: Arc<Allocation>, offset: usize) -> Self {
        Self::Svm(SvmAllocation {
            // we precalculate the entire offset here.
            offset: alloc.offset() + offset,
            alloc: alloc,
        })
    }

    /// Returns true if the backing storage of the two objects is equal.
    fn backing_resource_eq(&self, other: &Self) -> bool {
        ptr::eq(self.get_real_resource(), other.get_real_resource())
    }

    /// Follows the sub-allocation chain until it hits a real GPU allocation.
    pub fn get_real_resource(&self) -> &ResourceAllocation {
        match self {
            Allocation::SubAlloc(sub) => sub.mem.alloc.get_real_resource(),
            Allocation::Resource(res) => res,
            Allocation::Svm(svm) => svm.alloc.get_real_resource(),
        }
    }

    /// Returns the resource associated with `dev` without any data migration.
    fn get_res_of_dev(&self, dev: &Device) -> Option<&PipeResourceOwned> {
        self.get_real_resource().res.get(dev)
    }

    /// Returns the resource associated with `ctx.dev` and transparently migrate the data.
    pub fn get_res_for_access(
        &self,
        ctx: &QueueContext,
        rw: RWFlags,
    ) -> CLResult<&PipeResourceOwned> {
        self.get_real_resource().get_res_for_access(ctx, rw)
    }

    /// Migrates the content to the host. Fails if there is no host ptr.
    pub fn migrate_to_hostptr(&self, ctx: &QueueContext, rw: RWFlags) -> CLResult<()> {
        self.get_real_resource().migrate_to_hostptr(ctx, rw)
    }

    pub fn host_ptr(&self) -> *mut c_void {
        let mut host_ptr = self.get_real_resource().host_ptr;

        // we can only apply the offset as long the host_ptr isn't null.
        if host_ptr != 0 {
            host_ptr += self.offset();
        }

        host_ptr as _
    }

    fn is_user_alloc_for_dev(&self, dev: &Device) -> bool {
        if let Some(res) = self.get_res_of_dev(dev) {
            res.is_user()
        } else {
            // for SVM allocations there might not even be a real resource
            dev.system_svm_supported()
        }
    }

    fn offset(&self) -> usize {
        match self {
            Allocation::Resource(res) => res.offset,
            Allocation::SubAlloc(sub) => sub.offset,
            Allocation::Svm(svm) => svm.offset,
        }
    }
}

pub enum Mem {
    Buffer(Arc<Buffer>),
    Image(Arc<Image>),
}

impl Deref for Mem {
    type Target = MemBase;

    fn deref(&self) -> &Self::Target {
        match self {
            Self::Buffer(b) => &b.base,
            Self::Image(i) => &i.base,
        }
    }
}

impl Mem {
    pub fn is_mapped_ptr(&self, ptr: *mut c_void) -> bool {
        match self {
            Self::Buffer(b) => b.is_mapped_ptr(ptr),
            Self::Image(i) => i.is_mapped_ptr(ptr),
        }
    }

    pub fn sync_unmap(&self, ctx: &QueueContext, ptr: MutMemoryPtr) -> CLResult<()> {
        match self {
            Self::Buffer(b) => b.sync_unmap(ctx, ptr),
            Self::Image(i) => i.sync_unmap(ctx, ptr),
        }
    }

    pub fn unmap(&self, ptr: MutMemoryPtr) -> CLResult<bool> {
        match self {
            Self::Buffer(b) => b.unmap(ptr),
            Self::Image(i) => i.unmap(ptr),
        }
    }
}

/// # Mapping memory
///
/// Maps the queue associated device's resource.
///
/// Mapping resources could have been quite straightforward if OpenCL wouldn't allow for so called
/// non blocking maps. Non blocking maps shall return a valid pointer to the mapped region
/// immediately, but should not synchronize data (in case of shadow buffers) until after the map
/// event is reached in the queue. This makes it not possible to simply use pipe_transfers as those
/// can't be explicitly synced by the frontend.
///
/// In order to have a compliant implementation of the mapping API we have to consider the following
/// cases:
///   1. Mapping a cl_mem object with CL_MEM_USE_HOST_PTR: We simply return the host_ptr.
///      Synchronization of shadowed host ptrs are done in `sync_shadow` on demand.
///   2. Mapping linear resources on UMA systems: We simply create the pipe_transfer with
///      `PIPE_MAP_DIRECTLY` and `PIPE_MAP_UNSYNCHRONIZED` and return the attached pointer.
///   3. On non UMA systems or when 2. fails (e.g. due to the resource being tiled) we
///      - create a shadow pipe_resource with `PIPE_USAGE_STAGING`,
///        `PIPE_RESOURCE_FLAG_MAP_PERSISTENT` and `PIPE_RESOURCE_FLAG_MAP_COHERENT`
///      - create a pipe_transfer with `PIPE_MAP_COHERENT`, `PIPE_MAP_PERSISTENT` and
///        `PIPE_MAP_UNSYNCHRONIZED`
///      - sync the shadow buffer like a host_ptr shadow buffer in 1.
///
/// Taking this approach we guarentee that we only copy when actually needed while making sure the
/// content behind the returned pointer is valid until unmapped.
pub struct MemBase {
    pub base: CLObjectBase<CL_INVALID_MEM_OBJECT>,
    pub context: Arc<Context>,
    pub mem_type: cl_mem_object_type,
    pub flags: cl_mem_flags,
    pub size: usize,
    // CL_MEM_DEVICE_HANDLE_LIST_KHR 与句柄类型键都是多值键，所以用带多值键读法的属性
    // 表，与信号量的 CL_SEMAPHORE_* 一样
    pub props: MultiValProperties<cl_mem_properties>,
    pub cbs: Mutex<Vec<MemCB>>,
    pub gl_obj: Option<GLObject>,
    alloc: Allocation,
    // 外部内存：这份对象是不是按外部句柄导入来的
    imported: bool,
    // 外部内存与 D3D 互操作：这份对象现在是不是已由 CL 持有（acquire 之后、release 之前）。
    // acquire 与 release 在事件线程里改它，其它命令读它。读写集中在 core/d3d_share.rs
    pub(crate) acquired: AtomicBool,
    // D3D 互操作：建这份对象用的资源与子资源号或平面号，按 API 分派。None 表示对象不是按
    // D3D 的共享资源建的
    pub(crate) d3d: Option<D3DShare>,
}

pub struct Buffer {
    base: MemBase,
    address: Option<HashMap<&'static Device, NonZeroU64>>,
    maps: Mutex<TrackedPointers<usize, Mapping<BufferMapping>>>,
}

pub struct Image {
    base: MemBase,
    pub image_format: cl_image_format,
    pub pipe_format: pipe_format,
    pub image_desc: cl_image_desc,
    pub image_elem_size: u8,
    maps: Mutex<TrackedPointers<usize, Mapping<ImageMapping>>>,
}

impl Deref for Buffer {
    type Target = MemBase;

    fn deref(&self) -> &Self::Target {
        &self.base
    }
}

impl Deref for Image {
    type Target = MemBase;

    fn deref(&self) -> &Self::Target {
        &self.base
    }
}

impl_cl_type_trait_base!(cl_mem, MemBase, [Buffer, Image], CL_INVALID_MEM_OBJECT);
impl_cl_type_trait!(cl_mem, Buffer, CL_INVALID_MEM_OBJECT, base.base);
impl_cl_type_trait!(cl_mem, Image, CL_INVALID_MEM_OBJECT, base.base);

pub trait CLImageDescInfo {
    fn type_info(&self) -> (u8, bool);
    fn pixels(&self) -> usize;
    fn bx(&self) -> CLResult<pipe_box>;
    fn row_pitch(&self) -> CLResult<u32>;
    fn slice_pitch(&self) -> usize;
    fn set_packed_pitches(&mut self, elem_size: usize);
    fn width(&self) -> CLResult<u32>;
    fn height(&self) -> CLResult<u32>;
    fn size(&self) -> CLVec<usize>;

    fn dims(&self) -> u8 {
        self.type_info().0
    }

    fn dims_with_array(&self) -> u8 {
        let array: u8 = self.is_array().into();
        self.dims() + array
    }

    fn has_slice(&self) -> bool {
        self.dims() == 3 || self.is_array()
    }

    fn is_array(&self) -> bool {
        self.type_info().1
    }
}

impl CLImageDescInfo for cl_image_desc {
    fn type_info(&self) -> (u8, bool) {
        match self.image_type {
            CL_MEM_OBJECT_IMAGE1D | CL_MEM_OBJECT_IMAGE1D_BUFFER => (1, false),
            CL_MEM_OBJECT_IMAGE1D_ARRAY => (1, true),
            CL_MEM_OBJECT_IMAGE2D => (2, false),
            CL_MEM_OBJECT_IMAGE2D_ARRAY => (2, true),
            CL_MEM_OBJECT_IMAGE3D => (3, false),
            _ => panic!("unknown image_type {:x}", self.image_type),
        }
    }

    fn pixels(&self) -> usize {
        let mut res = self.image_width;
        let dims = self.dims();

        if dims > 1 {
            res *= self.image_height;
        }

        if dims > 2 {
            res *= self.image_depth;
        }

        if self.is_array() {
            res *= self.image_array_size;
        }

        res
    }

    fn size(&self) -> CLVec<usize> {
        let mut height = cmp::max(self.image_height, 1);
        let mut depth = cmp::max(self.image_depth, 1);

        match self.image_type {
            CL_MEM_OBJECT_IMAGE1D_ARRAY => height = self.image_array_size,
            CL_MEM_OBJECT_IMAGE2D_ARRAY => depth = self.image_array_size,
            _ => {}
        }

        CLVec::new([self.image_width, height, depth])
    }

    fn bx(&self) -> CLResult<pipe_box> {
        create_pipe_box(CLVec::default(), self.size(), self.image_type)
    }

    fn row_pitch(&self) -> CLResult<u32> {
        self.image_row_pitch
            .try_into_with_err(CL_OUT_OF_HOST_MEMORY)
    }

    fn slice_pitch(&self) -> usize {
        self.image_slice_pitch
    }

    // 按紧排布局填行距与层距：行距 = 宽 × 像素字节，层距 = 行距 × 高（一维数组为行距）。
    // 这两个值描述主机一侧的布局：clEnqueueMapImage 返回给应用的行距、映射用的影子缓冲
    // 的大小、clGetImageInfo 的 CL_IMAGE_ROW_PITCH 都取它，与不带 host_ptr 的普通图像
    // 由 validate_image_desc 补出的值相同。资源在设备上的行距另由 texture_map 返回的
    // 传输对象给出，拷贝时两边各用各的。不经 validate_image_desc 的建图像入口（D3D11
    // 共享纹理、GL 共享）要调它，否则行距为 0，映射的影子缓冲长度为 0、逐行拷贝全写到
    // 同一处
    fn set_packed_pitches(&mut self, elem_size: usize) {
        self.image_row_pitch = self.image_width * elem_size;
        self.image_slice_pitch = if self.image_type == CL_MEM_OBJECT_IMAGE1D_ARRAY {
            self.image_row_pitch
        } else {
            self.image_row_pitch * cmp::max(1, self.image_height)
        };
    }

    fn width(&self) -> CLResult<u32> {
        self.image_width.try_into_with_err(CL_OUT_OF_HOST_MEMORY)
    }

    fn height(&self) -> CLResult<u32> {
        self.image_height.try_into_with_err(CL_OUT_OF_HOST_MEMORY)
    }
}

fn sw_copy(
    src: *const c_void,
    dst: *mut c_void,
    region: &CLVec<usize>,
    src_origin: &CLVec<usize>,
    src_row_pitch: usize,
    src_slice_pitch: usize,
    dst_origin: &CLVec<usize>,
    dst_row_pitch: usize,
    dst_slice_pitch: usize,
    pixel_size: u8,
) {
    let pixel_size = pixel_size as usize;
    for z in 0..region[2] {
        // 整片一次拷贝只在每行的拷贝长度正好等于行距、行间没有空隙时成立，所以比的是
        // 区域的宽（region[0]）。比高（region[1]）会在"高 × 像素字节 = 行距"而宽更窄时
        // 误走这条路：连续拷 宽 × 高 × 像素字节，只得到前几整行，其余行没拷
        if src_row_pitch == dst_row_pitch && region[0] * pixel_size == src_row_pitch {
            unsafe {
                ptr::copy(
                    src.byte_add(
                        (*src_origin + [0, 0, z]) * [pixel_size, src_row_pitch, src_slice_pitch],
                    ),
                    dst.byte_add(
                        (*dst_origin + [0, 0, z]) * [pixel_size, dst_row_pitch, dst_slice_pitch],
                    ),
                    region[0] * region[1] * pixel_size,
                )
            }
        } else {
            for y in 0..region[1] {
                unsafe {
                    ptr::copy(
                        src.byte_add(
                            (*src_origin + [0, y, z])
                                * [pixel_size, src_row_pitch, src_slice_pitch],
                        ),
                        dst.byte_add(
                            (*dst_origin + [0, y, z])
                                * [pixel_size, dst_row_pitch, dst_slice_pitch],
                        ),
                        region[0] * pixel_size,
                    )
                };
            }
        }
    }
}

// ---- 外部内存（Windows）----------------------------------------------------
//
// clCreateBufferWithProperties / clCreateImageWithProperties 带句柄类型键时，值是 D3D11
// 一侧的 NT 句柄，指向一份共享分配。属性表与 cl_khr_external_semaphore 同形：
//   <句柄类型> = <句柄>                          键是 cl_ext.h 的 0x2061
//   CL_MEM_DEVICE_HANDLE_LIST_KHR = <设备> … 0    设备列表，可以不带
// 导入规则：
//   - 句柄类型、标志、大小与图像形状由 rusticl_ext_mem_win32.h 的纯函数判，用例在
//     rusticl_ext_mem_win32_test.c（主机单测，不建屏）；
//   - 设备列里不能有上下文以外的设备，同一设备不能出现两次；
//   - 设备列可以只列上下文的一部分设备：只在列出的设备上导入、建资源，没列出的设备
//     上对象没有存储，acquire 与 release 拒绝那台设备上的队列，别的命令在那台设备上
//     取资源时失败并写原因；不带设备列时用于上下文的每台设备；
//   - 每个设备再按句柄走屏的 resource_from_handle（WINSYS_HANDLE_TYPE_WIN32_HANDLE），
//     由 gallium 打开分配并核对格式、行距与大小。
// 拒绝时写对象、字段、取值与原因；同一个原因只写第一次，之后每 1000 次补一行计数。
// 没有导入路径的平台上是空的：调用方不用按平台分叉
#[cfg(windows)]
pub(crate) fn ext_mem_reject(object: &str, field: &str, value: i64, reason: &str) {
    use std::collections::hash_map::Entry as HashEntry;
    use std::sync::OnceLock;

    static COUNTS: OnceLock<Mutex<HashMap<String, u64>>> = OnceLock::new();
    let mut counts = COUNTS
        .get_or_init(|| Mutex::new(HashMap::new()))
        .lock()
        .unwrap();
    let count = match counts.entry(format!("{object}: {field}: {reason}")) {
        HashEntry::Occupied(entry) => {
            let count = entry.into_mut();
            *count += 1;
            *count
        }
        HashEntry::Vacant(entry) => {
            entry.insert(1);
            1
        }
    };
    let print = count == 1 || count % 1000 == 0;
    drop(counts);

    if print {
        eprintln!("rusticl: {object}: {field} = {value} rejected: {reason} (count {count})");
    }
}

// 不只 Windows：其它平台没有外部句柄导入，写原因的函数留空
#[cfg(not(windows))]
pub(crate) fn ext_mem_reject(_object: &str, _field: &str, _value: i64, _reason: &str) {}

// 纯函数回的码换成原因文字。文字用英文，经 ssh 传回的中文会变成乱码
#[cfg(windows)]
pub(crate) fn ext_mem_status_name(status: u32) -> &'static str {
    use std::ffi::CStr;

    unsafe {
        let name = rusticl_ext_mem_win32_status_name(status);
        if name.is_null() {
            return "unknown";
        }
        CStr::from_ptr(name).to_str().unwrap_or("unknown")
    }
}

// 纯函数判定的结果换成错误码：拒绝时先写一行原因，再回调用方给的码
#[cfg(windows)]
fn ext_mem_check(
    object: &str,
    field: &str,
    value: i64,
    status: u32,
    err: cl_int,
) -> CLResult<()> {
    if status == RUSTICL_EXT_MEM_WIN32_OK {
        return Ok(());
    }

    ext_mem_reject(object, field, value, ext_mem_status_name(status));
    Err(err)
}

// 解析属性表里的外部句柄。返回 None 表示表里没有句柄类型键，对象不是导入来的；Some 是要
// 导入的每台设备对应的句柄与句柄种类：设备列里的那些，不带设备列时是上下文的每台设备。
// 句柄种类按用的是哪一个句柄类型键定：CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR 是 NT
// 句柄（WINSYS_HANDLE_TYPE_WIN32_HANDLE），..._KMT_KHR 是 32 位全局共享句柄
// （WINSYS_HANDLE_TYPE_SHARED，D3D10 与 D3D9 互操作按它导入自己取的共享句柄）。公开的
// clCreate*WithProperties 入口在 api/memory.rs 的判定里拒收 KMT，这一种只由 D3D10 的
// clCreateFromD3D10* 与 D3D9 的 clCreateFromDX9MediaSurfaceKHR 入口构造
#[cfg(windows)]
fn ext_mem_import_handles(
    context: &Context,
    props: &MultiValProperties<cl_mem_properties>,
) -> CLResult<Option<(HashMap<&'static Device, u64>, u32)>> {
    let object = "clCreateBufferWithProperties/clCreateImageWithProperties";
    let dev_list = props.get(CL_MEM_DEVICE_HANDLE_LIST_KHR.into());

    let (vals, handle_type) = match props.get(CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR.into()) {
        Some(vals) => (vals, WINSYS_HANDLE_TYPE_WIN32_HANDLE),
        None => match props.get(CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KMT_KHR.into()) {
            Some(vals) => (vals, WINSYS_HANDLE_TYPE_SHARED),
            // 有设备列表却没有句柄类型键：导入做不成
            None => {
                if dev_list.is_some() {
                    ext_mem_reject(
                        object,
                        "CL_MEM_DEVICE_HANDLE_LIST_KHR",
                        dev_list.map_or(0, |vals| vals.len() as i64),
                        "device list is given without a handle type property",
                    );
                    return Err(CL_INVALID_VALUE);
                }
                return Ok(None);
            }
        },
    };

    // 一次只收一个句柄：多设备上下文里同一个句柄用于每台设备
    let [handle] = vals else {
        ext_mem_reject(
            object,
            "handle count",
            vals.len() as i64,
            "more than one handle is given for the device list",
        );
        return Err(CL_INVALID_VALUE);
    };
    let handle = *handle;

    let status = unsafe { rusticl_ext_mem_win32_check_handle(handle) };
    if status != RUSTICL_EXT_MEM_WIN32_OK {
        ext_mem_reject(object, "handle", handle as i64, ext_mem_status_name(status));
        return Err(CL_INVALID_VALUE);
    }

    let mut devs: Vec<&'static Device> = Vec::new();
    for &raw in dev_list.unwrap_or(&[]) {
        let Some(dev) = Device::ref_from_raw(raw as _)
            .ok()
            .and_then(|dev| dev.to_static())
        else {
            ext_mem_reject(
                object,
                "CL_MEM_DEVICE_HANDLE_LIST_KHR device",
                raw as i64,
                "device is not a valid device",
            );
            return Err(CL_INVALID_DEVICE);
        };

        // 列表里的设备必须在上下文里，也不能重复
        if !context.devs.contains(&dev) || devs.contains(&dev) {
            ext_mem_reject(
                object,
                "CL_MEM_DEVICE_HANDLE_LIST_KHR device",
                raw as i64,
                "device is not one of the devices in the context, or is listed more than once",
            );
            return Err(CL_INVALID_DEVICE);
        }

        // 屏不提供 resource_from_handle 的设备导不进来
        if !dev.screen().supports_external_memory_import() {
            ext_mem_reject(
                object,
                "CL_MEM_DEVICE_HANDLE_LIST_KHR device",
                raw as i64,
                "device cannot import an external memory handle",
            );
            return Err(CL_INVALID_DEVICE);
        }

        devs.push(dev);
    }

    // 不带设备列表时句柄用于上下文里的每台设备，与 cl_khr_external_semaphore 一致
    if devs.is_empty() {
        devs = context.devs.clone();
    }

    Ok(Some((
        devs.into_iter().map(|dev| (dev, handle)).collect(),
        handle_type,
    )))
}

impl MemBase {
    // 外部内存：这份对象是不是按外部句柄导入来的。acquire 与 release 只对这类对象有效
    pub fn is_imported(&self) -> bool {
        self.imported
    }

    // 外部内存：这份对象在 dev 上有没有存储。按外部句柄导入的对象只在导入时设备列里的
    // 设备上有资源（不带设备列时是上下文的每台设备）；不是导入来的对象一律算有
    pub fn has_storage_on(&self, dev: &Device) -> bool {
        !self.imported || self.alloc.get_res_of_dev(dev).is_some()
    }

    pub fn new_buffer(
        context: Arc<Context>,
        flags: cl_mem_flags,
        size: usize,
        host_ptr: *mut c_void,
        props: MultiValProperties<cl_mem_properties>,
    ) -> CLResult<Arc<Buffer>> {
        Self::new_buffer_d3d(context, flags, size, host_ptr, props, None)
    }

    // cl_khr_d3d11_sharing：按 D3D11 的缓冲建的对象带资源与拷贝状态（d3d），其它入口经
    // new_buffer 给 None
    pub fn new_buffer_d3d(
        context: Arc<Context>,
        flags: cl_mem_flags,
        size: usize,
        mut host_ptr: *mut c_void,
        props: MultiValProperties<cl_mem_properties>,
        d3d: Option<D3DShare>,
    ) -> CLResult<Arc<Buffer>> {
        let bda = props
            .get(CL_MEM_DEVICE_PRIVATE_ADDRESS_EXT.into())
            .and_then(|vals| vals.first())
            .copied()
            == Some(CL_TRUE.into());

        // 外部内存：属性表带句柄类型键时按句柄导入，不再建分配
        #[cfg(windows)]
        let imported = match ext_mem_import_handles(&context, &props)? {
            Some((handles, handle_type)) => {
                // 标志与大小先按纯函数判：外部分配不归本进程，主机指针三位要拒
                ext_mem_check(
                    "clCreateBufferWithProperties",
                    "flags",
                    flags as i64,
                    unsafe { rusticl_ext_mem_win32_check_mem_flags(flags as u64) },
                    CL_INVALID_VALUE,
                )?;
                ext_mem_check(
                    "clCreateBufferWithProperties",
                    "size",
                    size as i64,
                    unsafe { rusticl_ext_mem_win32_check_buffer_size(size as u64) },
                    CL_INVALID_BUFFER_SIZE,
                )?;
                Some((handles, handle_type))
            }
            None => None,
        };
        #[cfg(not(windows))]
        let imported: Option<(HashMap<&'static Device, u64>, u32)> = None;

        // if it's a SVM host ptr, we just use the already allocated resource if it exists, because
        // this is actually mandated by the spec. The size requirement will be checked inside the
        // API layer.
        //
        // From the OpenCL spec:
        //   If clCreateBuffer or clCreateBufferWithProperties is called with a pointer returned
        //   clSVMAlloc as its host_ptr argument, and CL_MEM_USE_HOST_PTR is set in its flags
        //   argument, clCreateBuffer or clCreateBufferWithProperties will succeed and return
        //   valid non-zero buffer object as long as the size argument is no larger than the size
        //   argument passed in the original clSVMAlloc call. The new buffer object returned has the
        //   shared memory as the underlying storage.
        let svm = bit_check(flags, CL_MEM_USE_HOST_PTR)
            .then(|| context.get_svm_alloc(host_ptr as usize))
            .flatten();

        let alloc = if let Some((svm_ptr, ref svm_alloc)) = svm {
            // SAFETY: svm_ptr is the base of the allocation host_ptr points into.
            let offset = unsafe { host_ptr.byte_offset_from(svm_ptr) } as usize;
            Allocation::new_svm(Arc::clone(svm_alloc), offset)
        } else {
            #[cfg(windows)]
            let imported_res = match imported.as_ref() {
                Some((handles, handle_type)) => {
                    Some(context.import_buffer(size, handles, *handle_type)?)
                }
                None => None,
            };
            #[cfg(not(windows))]
            let imported_res: Option<HashMap<&'static Device, PipeResourceOwned>> = None;

            let res_type = if bit_check(flags, CL_MEM_ALLOC_HOST_PTR) {
                ResourceType::Staging
            } else if bit_check(flags, CL_MEM_IMMUTABLE_EXT) {
                ResourceType::Immutable
            } else {
                ResourceType::Normal
            };

            // 导入的资源已经在了，只有普通对象才建分配
            let buffer = match imported_res {
                Some(res) => res,
                None => context.create_buffer(
                    size,
                    host_ptr,
                    bit_check(flags, CL_MEM_COPY_HOST_PTR),
                    bda,
                    res_type,
                )?,
            };

            // We can only keep the host_ptr when `CL_MEM_USE_HOST_PTR` is set.
            if !bit_check(flags, CL_MEM_USE_HOST_PTR) {
                host_ptr = ptr::null_mut()
            }

            Allocation::new(buffer, 0, host_ptr)
        };

        let addresses = bda.then(|| {
            context
                .devs
                .iter()
                .filter(|dev| dev.bda_supported())
                // 外部内存按部分设备导入时，没列出的设备上没有资源，也就没有地址
                .filter(|dev| imported.is_none() || alloc.get_res_of_dev(dev).is_some())
                .map(|&dev| {
                    // If the buffer is backed by an SVM allocation, we need to use its address.
                    let address = if let Some((address, _)) = svm {
                        NonZeroU64::new(address as usize as u64)
                    } else if let Some(res) = alloc.get_res_of_dev(dev) {
                        res.resource_get_address()
                    } else {
                        // if there is no resource, it's a system SVM allocation
                        assert!(dev.system_svm_supported());
                        NonZeroU64::new(alloc.host_ptr() as u64)
                    };

                    Some((dev, address?))
                })
                .collect::<Option<_>>()
                .unwrap()
        });

        let buffer = Arc::new(Buffer {
            base: Self {
                base: CLObjectBase::new(RusticlTypes::Buffer),
                context: context,
                mem_type: CL_MEM_OBJECT_BUFFER,
                flags: flags,
                size: size,
                props: props,
                gl_obj: None,
                cbs: Mutex::new(Vec::new()),
                alloc: alloc,
                imported: imported.is_some(),
                acquired: AtomicBool::new(false),
                d3d: d3d,
            },
            address: addresses,
            maps: Mutex::new(TrackedPointers::new()),
        });

        if buffer.address.is_some() {
            buffer.context.add_bda_ptr(&buffer);
        }

        Ok(buffer)
    }

    pub fn new_sub_buffer(
        parent: Arc<Buffer>,
        flags: cl_mem_flags,
        offset: usize,
        size: usize,
    ) -> Arc<Buffer> {
        let address = parent.address.as_ref().map(|addresses| {
            addresses
                .iter()
                // checked_add should never fail, because an allocation will never wrap around.
                .map(|(&dev, address)| (dev, address.checked_add(offset as u64).unwrap()))
                .collect()
        });

        Arc::new(Buffer {
            base: Self {
                base: CLObjectBase::new(RusticlTypes::Buffer),
                context: Arc::clone(&parent.context),
                mem_type: CL_MEM_OBJECT_BUFFER,
                flags: flags,
                size: size,
                props: MultiValProperties::default(),
                gl_obj: None,
                cbs: Mutex::new(Vec::new()),
                alloc: Allocation::new_sub(Mem::Buffer(parent), offset),
                // 子缓冲按父对象分配，自己不导入外部句柄
                imported: false,
                acquired: AtomicBool::new(false),
                d3d: None,
            },
            address: address,
            maps: Mutex::new(TrackedPointers::new()),
        })
    }

    pub fn new_image(
        context: Arc<Context>,
        parent: Option<Mem>,
        flags: cl_mem_flags,
        image_format: &cl_image_format,
        mut image_desc: cl_image_desc,
        image_elem_size: u8,
        mut host_ptr: *mut c_void,
        props: MultiValProperties<cl_mem_properties>,
        // cl_khr_d3d11_sharing：按 D3D11 的共享纹理建时带资源、子资源号与查询要返回的值，
        // 其它入口给 None
        d3d: Option<D3DShare>,
        // 外部内存判行距用的应用原值 <行距, 层距>：clCreateImageWithProperties 的入口在
        // host_ptr 为空时会把这两个值按宽高补齐，补过的值再判会把"应用传 0"误判成"应用
        // 带了行距"，开发板实测的 extmem 就是这样被拒的。其它入口的 desc 没补过，
        // 传 desc 里的值
        ext_app_pitch: (usize, usize),
        // 导入时交给 gallium 的平面号：D3D9 的 NV12 分两次导入（0 亮度、1 色度），
        // 其它入口给 0
        import_plane: u32,
    ) -> CLResult<Arc<Image>> {
        // we have to sanitize the image_desc a little for internal use
        let api_image_desc = image_desc;
        let dims = image_desc.dims();
        let is_array = image_desc.is_array();
        if dims < 3 {
            image_desc.image_depth = 1;
        }
        if dims < 2 {
            image_desc.image_height = 1;
        }
        if !is_array {
            image_desc.image_array_size = 1;
        }

        // 外部内存：属性表带句柄类型键时按句柄导入成线性二维纹理，不再建纹理
        #[cfg(windows)]
        let imported = match ext_mem_import_handles(&context, &props)? {
            Some((handles, handle_type)) => {
                ext_mem_check(
                    "clCreateImageWithProperties",
                    "flags",
                    flags as i64,
                    unsafe { rusticl_ext_mem_win32_check_mem_flags(flags as u64) },
                    CL_INVALID_VALUE,
                )?;
                // 形状：只收二维、单 array、无多重采样、不带行距与层距的图像。行距与层
                // 距判的是应用给的原值，不是补齐后的值
                ext_mem_check(
                    "clCreateImageWithProperties",
                    "image_desc",
                    api_image_desc.image_type as i64,
                    unsafe {
                        rusticl_ext_mem_win32_check_image(
                            api_image_desc.image_type as u64,
                            api_image_desc.image_width as u64,
                            api_image_desc.image_height as u64,
                            api_image_desc.image_depth as u64,
                            api_image_desc.image_array_size as u64,
                            api_image_desc.num_samples as u64,
                            ext_app_pitch.0 as u64,
                            ext_app_pitch.1 as u64,
                        )
                    },
                    CL_INVALID_IMAGE_DESCRIPTOR,
                )?;

                // 建侧只为单 mip 的纹理建共享分配，行距只有一层的
                if api_image_desc.num_mip_levels > 1 {
                    ext_mem_reject(
                        "clCreateImageWithProperties",
                        "image_desc num_mip_levels",
                        api_image_desc.num_mip_levels as i64,
                        "image has more than one mip level",
                    );
                    return Err(CL_INVALID_IMAGE_DESCRIPTOR);
                }

                Some((handles, handle_type))
            }
            None => None,
        };
        #[cfg(not(windows))]
        let imported: Option<(HashMap<&'static Device, u64>, u32)> = None;

        let res_type = if bit_check(flags, CL_MEM_ALLOC_HOST_PTR) {
            ResourceType::Staging
        } else if bit_check(flags, CL_MEM_IMMUTABLE_EXT) {
            ResourceType::Immutable
        } else {
            ResourceType::Normal
        };

        let alloc = if let Some(parent) = parent {
            Allocation::new_sub(parent, 0)
        } else {
            #[cfg(windows)]
            let imported_res = match imported.as_ref() {
                Some((handles, handle_type)) => Some(context.import_texture(
                    &image_desc,
                    image_format,
                    handles,
                    *handle_type,
                    import_plane,
                )?),
                None => None,
            };
            #[cfg(not(windows))]
            let imported_res: Option<HashMap<&'static Device, PipeResourceOwned>> = None;

            // 导入的资源已经在了，只有普通对象才建纹理
            let texture = if let Some(res) = imported_res {
                Ok(res)
            } else {
                let texture = context.create_texture(
                    &image_desc,
                    image_format,
                    host_ptr,
                    bit_check(flags, CL_MEM_COPY_HOST_PTR),
                    res_type,
                );

                // if we error allocating a Staging resource, just try with normal as
                // `CL_MEM_ALLOC_HOST_PTR` is just a performance hint.
                if res_type == ResourceType::Staging && texture.is_err() {
                    context.create_texture(
                        &image_desc,
                        image_format,
                        host_ptr,
                        bit_check(flags, CL_MEM_COPY_HOST_PTR),
                        ResourceType::Normal,
                    )
                } else {
                    texture
                }
            };

            // We can only keep the host_ptr when `CL_MEM_USE_HOST_PTR` is set.
            if !bit_check(flags, CL_MEM_USE_HOST_PTR) {
                host_ptr = ptr::null_mut()
            }

            Allocation::new(texture?, 0, host_ptr)
        };

        let pipe_format = image_format.to_pipe_format().unwrap();
        // 按 D3D 共享资源建的对象，属性表是 clCreateFrom* 自己拼的（句柄
        // 类型键与入口返回前就关掉的 NT 句柄），只用于上面的导入。应用没有给过属性表，
        // CL_MEM_PROPERTIES 与其它不带属性表的入口一样回空（param_value_size_ret 为 0）
        let props = if d3d.is_some() {
            MultiValProperties::default()
        } else {
            props
        };
        Ok(Arc::new(Image {
            base: Self {
                base: CLObjectBase::new(RusticlTypes::Image),
                context: context,
                mem_type: image_desc.image_type,
                flags: flags,
                size: image_desc.pixels() * image_format.pixel_size().unwrap() as usize,
                props: props,
                gl_obj: None,
                cbs: Mutex::new(Vec::new()),
                alloc: alloc,
                imported: imported.is_some(),
                acquired: AtomicBool::new(false),
                d3d: d3d,
            },
            image_format: *image_format,
            pipe_format: pipe_format,
            image_desc: api_image_desc,
            image_elem_size: image_elem_size,
            maps: Mutex::new(TrackedPointers::new()),
        }))
    }

    pub fn arc_from_raw(ptr: cl_mem) -> CLResult<Mem> {
        let mem = Self::ref_from_raw(ptr)?;
        match mem.base.get_type()? {
            RusticlTypes::Buffer => Ok(Mem::Buffer(Buffer::arc_from_raw(ptr)?)),
            RusticlTypes::Image => Ok(Mem::Image(Image::arc_from_raw(ptr)?)),
            _ => Err(CL_INVALID_MEM_OBJECT),
        }
    }

    pub fn arcs_from_arr(objs: *const cl_mem, count: u32) -> CLResult<Vec<Mem>> {
        let count = count as usize;
        let mut res = Vec::with_capacity(count);
        for i in 0..count {
            res.push(Self::arc_from_raw(unsafe { *objs.add(i) })?);
        }
        Ok(res)
    }

    pub fn from_gl(
        context: Arc<Context>,
        flags: cl_mem_flags,
        gl_export_manager: GLExportManager,
    ) -> CLResult<cl_mem> {
        // close_win32_handle 只在 Windows 上改这个结构，别处不需要 mut。
        #[cfg(windows)]
        let mut gl_export_manager = gl_export_manager;
        #[cfg(not(windows))]
        let gl_export_manager = gl_export_manager;
        let export_in = gl_export_manager.export_in;
        let internal_format = gl_export_manager.export_out.internal_format;
        let modifier = gl_export_manager.export_out.modifier;

        let mem_type = mem_type_from_gl(export_in.target)?;
        let gl_mem_props = gl_export_manager.get_gl_mem_props()?;

        // Handle Buffers
        let (image_format, pipe_format, rusticl_type) = if gl_export_manager.is_gl_buffer() {
            (
                cl_image_format::default(),
                pipe_format::PIPE_FORMAT_NONE,
                RusticlTypes::Buffer,
            )
        } else {
            let image_format = format_from_gl(internal_format).ok_or(CL_OUT_OF_HOST_MEMORY)?;
            (
                image_format,
                image_format.to_pipe_format().unwrap(),
                RusticlTypes::Image,
            )
        };

        // Windows 的 mesa_glinterop_export_out 没有 dmabuf_fd，只有 win32_handle：导出
        // 交出的是 NT 句柄副本，导入之后由 OpenCL 一侧关掉（成功时在下面关，失败时由
        // GLExportManager 的 Drop 关）。Linux 仍走 dmabuf fd。
        #[cfg(windows)]
        let import_handle = gl_export_manager.export_out.win32_handle as usize as u64;
        #[cfg(not(windows))]
        let import_handle = gl_export_manager.export_out.dmabuf_fd as u64;

        let imported_gl_tex = context.import_gl_buffer(
            import_handle,
            modifier,
            mem_type,
            export_in.target,
            image_format,
            gl_mem_props.clone(),
        )?;

        // 导入成功之后关掉导出的 NT 句柄副本：gallium panfrost 已经在导入时按它打开
        // 了分配，BO 自己持有打开的引用，不接管这个句柄。
        #[cfg(windows)]
        gl_export_manager.close_win32_handle();

        // Cube maps faces are not linear in memory, so copy all contents
        // of desired face into a 2D image and copy it back after gl release.
        let (shadow_map, texture) = if is_cube_map_face(export_in.target) {
            let shadow = create_shadow_slice(&imported_gl_tex, image_format)?;

            let res_map = shadow
                .iter()
                .map(|(dev, resource)| {
                    (
                        resource.new_ref(),
                        imported_gl_tex.get(dev).unwrap().new_ref(),
                    )
                })
                .collect();

            (Some(res_map), shadow)
        } else {
            (None, imported_gl_tex)
        };

        // it's kinda not supported, but we want to know if anything actually hits this as it's
        // certainly not tested by the CL CTS.
        if mem_type != CL_MEM_OBJECT_BUFFER {
            assert_eq!(gl_mem_props.offset, 0);
        }

        // Windows：偏移已经在 resource_from_handle 里按 winsys_handle.offset 落进布局
        // （缓冲的起点），这里不再加一次；Linux 的 dmabuf 导入从 0 开始，偏移在这里加。
        #[cfg(windows)]
        let alloc = Allocation::new(texture, 0, ptr::null_mut());
        #[cfg(not(windows))]
        let alloc = Allocation::new(texture, gl_mem_props.offset as usize, ptr::null_mut());

        let base = Self {
            base: CLObjectBase::new(rusticl_type),
            context: context,
            mem_type: mem_type,
            flags: flags,
            size: gl_mem_props.size(),
            props: MultiValProperties::default(),
            gl_obj: Some(GLObject {
                props: export_in,
                shadow_map: shadow_map,
            }),
            cbs: Mutex::new(Vec::new()),
            alloc: alloc,
            // GL 共享的对象不按外部句柄导入
            imported: false,
            acquired: AtomicBool::new(false),
            d3d: None,
        };

        Ok(if rusticl_type == RusticlTypes::Buffer {
            Arc::new(Buffer {
                base: base,
                address: None,
                maps: Mutex::new(TrackedPointers::new()),
            })
            .into_cl()
        } else {
            // 描述不经 validate_image_desc，行距与层距在这里按紧排布局补上，映射才有长度
            let mut image_desc = cl_image_desc {
                image_type: mem_type,
                image_width: gl_mem_props.width as usize,
                image_height: gl_mem_props.height as usize,
                image_depth: gl_mem_props.depth as usize,
                image_array_size: gl_mem_props.array_size as usize,
                num_mip_levels: 0,
                num_samples: 0,
                ..Default::default()
            };
            image_desc.set_packed_pitches(gl_mem_props.pixel_size.into());

            Arc::new(Image {
                base: base,
                image_format: image_format,
                pipe_format: pipe_format,
                image_desc: image_desc,
                image_elem_size: gl_mem_props.pixel_size,
                maps: Mutex::new(TrackedPointers::new()),
            })
            .into_cl()
        })
    }

    pub fn is_buffer(&self) -> bool {
        self.mem_type == CL_MEM_OBJECT_BUFFER
    }

    /// Checks if the backing memory is actually the same memory object.
    pub fn backing_memory_eq(&self, other: &Self) -> bool {
        self.alloc.backing_resource_eq(&other.alloc)
    }

    // this is kinda bogus, because that won't work with system SVM, but the spec wants us to
    // implement this.
    pub fn is_svm(&self) -> bool {
        self.context
            .find_svm_alloc(self.host_ptr() as usize)
            .is_some()
            && bit_check(self.flags, CL_MEM_USE_HOST_PTR)
    }

    pub fn get_res_for_access(
        &self,
        ctx: &QueueContext,
        rw: RWFlags,
    ) -> CLResult<&PipeResourceOwned> {
        self.alloc.get_res_for_access(ctx, rw)
    }

    /// Returns the parent memory object or None if self isn't a sub allocated memory object.
    pub fn parent(&self) -> Option<&Mem> {
        match &self.alloc {
            Allocation::SubAlloc(sub) => Some(&sub.mem),
            Allocation::Resource(_) => None,
            // In theory the SVM allocation is the parent, but that's not a memory object on the API
            // level.
            Allocation::Svm(_) => None,
        }
    }

    pub fn host_ptr(&self) -> *mut c_void {
        self.alloc.host_ptr()
    }

    fn is_pure_user_memory(&self, d: &Device) -> bool {
        // 1Dbuffer objects are weird. The parent memory object can be a host_ptr thing, but we are
        // not allowed to actually return a pointer based on the host_ptr when mapping.
        self.alloc.is_user_alloc_for_dev(d) && !self.host_ptr().is_null()
    }

    fn map<T>(
        &self,
        offset: usize,
        layout: Layout,
        writes: bool,
        maps: &Mutex<TrackedPointers<usize, Mapping<T>>>,
        inner: T,
    ) -> CLResult<MutMemoryPtr> {
        let host_ptr = self.host_ptr();
        let ptr = unsafe {
            let ptr = if !host_ptr.is_null() {
                host_ptr.byte_add(offset)
            } else {
                alloc::alloc(layout).cast()
            };

            MutMemoryPtr::from_ptr(ptr)
        };

        match maps.lock().unwrap().entry(ptr.as_ptr() as usize) {
            Entry::Occupied(mut e) => {
                debug_assert!(!host_ptr.is_null());
                e.get_mut().count += 1;
            }
            Entry::Vacant(e) => {
                e.insert(Mapping {
                    layout: layout,
                    writes: writes,
                    ptr: host_ptr.is_null().then_some(ptr),
                    count: 1,
                    inner: inner,
                });
            }
        }

        Ok(ptr)
    }
}

impl Drop for MemBase {
    fn drop(&mut self) {
        let cbs = mem::take(self.cbs.get_mut().unwrap());
        for cb in cbs.into_iter().rev() {
            cb.call(self);
        }
    }
}

impl Buffer {
    fn apply_offset(&self, offset: usize) -> CLResult<usize> {
        self.offset()
            .checked_add(offset)
            .ok_or(CL_OUT_OF_HOST_MEMORY)
    }

    pub fn copy_rect(
        &self,
        dst: &Self,
        ctx: &QueueContext,
        region: &CLVec<usize>,
        src_origin: &CLVec<usize>,
        src_row_pitch: usize,
        src_slice_pitch: usize,
        dst_origin: &CLVec<usize>,
        dst_row_pitch: usize,
        dst_slice_pitch: usize,
    ) -> CLResult<()> {
        let src_offset = CLVec::calc_offset(src_origin, [1, src_row_pitch, src_slice_pitch]);
        let mut src_offset = self.apply_offset(src_offset)?;
        let src_res = self.get_res_for_access(ctx, RWFlags::RD)?;

        let dst_offset = CLVec::calc_offset(dst_origin, [1, dst_row_pitch, dst_slice_pitch]);
        let mut dst_offset = self.apply_offset(dst_offset)?;
        let dst_res = dst.get_res_for_access(ctx, RWFlags::WR)?;

        if src_row_pitch == dst_row_pitch && region[1] == src_row_pitch {
            let slice_size = (region[0] * region[1]).try_into_with_err(CL_OUT_OF_RESOURCES)?;
            for _ in 0..region[2] {
                ctx.resource_copy_buffer(
                    src_res,
                    src_offset as i32,
                    dst_res,
                    dst_offset as u32,
                    slice_size,
                );

                src_offset += src_slice_pitch;
                dst_offset += dst_slice_pitch;
            }
        } else {
            let row_size = region[0].try_into_with_err(CL_OUT_OF_RESOURCES)?;
            for _ in 0..region[2] {
                for _ in 0..region[1] {
                    ctx.resource_copy_buffer(
                        src_res,
                        src_offset as i32,
                        dst_res,
                        dst_offset as u32,
                        row_size,
                    );

                    src_offset += src_row_pitch;
                    dst_offset += dst_row_pitch;
                }

                src_offset += src_slice_pitch - (src_row_pitch * region[1]);
                dst_offset += dst_slice_pitch - (dst_row_pitch * region[1]);
            }
        }

        Ok(())
    }

    pub fn copy_to_buffer(
        &self,
        ctx: &QueueContext,
        dst: &Buffer,
        src_offset: usize,
        dst_offset: usize,
        size: usize,
    ) -> CLResult<()> {
        let src_res = self.get_res_for_access(ctx, RWFlags::RD)?;
        let dst_res = dst.get_res_for_access(ctx, RWFlags::WR)?;
        let size = size.try_into().map_err(|_| CL_OUT_OF_HOST_MEMORY)?;
        let src_offset = self
            .apply_offset(src_offset)?
            .try_into_with_err(CL_OUT_OF_HOST_MEMORY)?;
        let dst_offset = dst
            .apply_offset(dst_offset)?
            .try_into_with_err(CL_OUT_OF_HOST_MEMORY)?;

        ctx.resource_copy_buffer(src_res, src_offset, dst_res, dst_offset, size);
        Ok(())
    }

    pub fn copy_to_image(
        &self,
        ctx: &QueueContext,
        dst: &Image,
        src_offset: usize,
        mut dst_origin: CLVec<usize>,
        region: &CLVec<usize>,
    ) -> CLResult<()> {
        let bpp = dst.image_format.pixel_size().unwrap().into();
        let src_pitch = [bpp, bpp * region[0], bpp * region[0] * region[1]];

        // If image is created from a buffer do a simple rect copy.
        if let Some(Mem::Buffer(buffer)) = dst.parent() {
            // need to update the dst origin to account for the pixel size.
            dst_origin[0] *= bpp;
            return self.copy_rect(
                buffer,
                ctx,
                region,
                &CLVec::new([src_offset, 0, 0]),
                src_pitch[1],
                src_pitch[2],
                &dst_origin,
                dst.image_desc.row_pitch()? as usize,
                dst.image_desc.slice_pitch(),
            );
        }

        if ctx.has_buffer_texture_copies() {
            let src_res = self.get_res_for_access(ctx, RWFlags::RD)?;
            let dst_res = dst.get_res_for_access(ctx, RWFlags::WR)?;

            let src_offset = self
                .apply_offset(src_offset)?
                .try_into_with_err(CL_OUT_OF_HOST_MEMORY)?;
            let bx = create_pipe_box(dst_origin, *region, dst.mem_type)?;
            ctx.resource_copy_buffer_texture(src_res, dst_res, src_offset, &bx);
            return Ok(());
        }

        let size = CLVec::calc_size(region, src_pitch);
        let src_offset = self.apply_offset(src_offset)?;
        let tx_src = self.tx(ctx, src_offset, size, RWFlags::RD)?;
        let tx_dst = dst.tx_image(
            ctx,
            &create_pipe_box(dst_origin, *region, dst.mem_type)?,
            RWFlags::WR,
        )?;

        let dst_pitch = [1, tx_dst.row_pitch() as usize, tx_dst.slice_pitch()];

        // Those pitch values cannot have 0 value in its coordinates
        debug_assert!(src_pitch[0] != 0 && src_pitch[1] != 0 && src_pitch[2] != 0);
        debug_assert!(dst_pitch[0] != 0 && dst_pitch[1] != 0 && dst_pitch[2] != 0);

        perf_warning!("clEnqueueCopyBufferToImage stalls the GPU");

        sw_copy(
            tx_src.ptr(),
            tx_dst.ptr(),
            region,
            &CLVec::default(),
            src_pitch[1],
            src_pitch[2],
            &CLVec::default(),
            dst_pitch[1],
            dst_pitch[2],
            bpp as u8,
        );
        Ok(())
    }

    pub fn dev_address(&self, dev: &Device) -> Option<NonZeroU64> {
        self.address.as_ref()?.get(dev).copied()
    }

    /// Returns an iterator of device address pairs in the same order as devices in the associated
    /// context.
    pub fn dev_addresses(
        &self,
    ) -> Option<impl ExactSizeIterator<Item = (&'static Device, Option<NonZeroU64>)> + '_> {
        let address = self.address.as_ref()?;
        Some(
            self.context
                .devs
                .iter()
                .map(|&dev| (dev, address.get(dev).copied())),
        )
    }

    pub fn fill(
        &self,
        ctx: &QueueContext,
        pattern: &[u8],
        offset: usize,
        size: usize,
    ) -> CLResult<()> {
        let offset = self.apply_offset(offset)?;
        let res = self.get_res_for_access(ctx, RWFlags::WR)?;
        ctx.clear_buffer(
            res,
            pattern,
            offset.try_into_with_err(CL_OUT_OF_HOST_MEMORY)?,
            size.try_into_with_err(CL_OUT_OF_HOST_MEMORY)?,
        );
        Ok(())
    }

    fn is_mapped_ptr(&self, ptr: *mut c_void) -> bool {
        let mut maps = self.maps.lock().unwrap();
        let entry = maps.entry(ptr as usize);
        matches!(entry, Entry::Occupied(entry) if entry.get().count > 0)
    }

    pub fn map(&self, size: usize, offset: usize, writes: bool) -> CLResult<MutMemoryPtr> {
        let layout =
            unsafe { Layout::from_size_align_unchecked(size, size_of::<[cl_ulong; 16]>()) };
        self.base.map(
            offset,
            layout,
            writes,
            &self.maps,
            BufferMapping { offset: offset },
        )
    }

    pub fn offset(&self) -> usize {
        self.alloc.offset()
    }

    pub fn read(
        &self,
        ctx: &QueueContext,
        offset: usize,
        ptr: MutMemoryPtr,
        size: usize,
    ) -> CLResult<()> {
        let ptr = ptr.as_ptr();
        let tx = self.tx(ctx, offset, size, RWFlags::RD)?;

        perf_warning!("clEnqueueReadBuffer and clEnqueueMapBuffer stall the GPU");

        unsafe {
            ptr::copy(tx.ptr(), ptr, size);
        }

        Ok(())
    }

    pub fn read_rect(
        &self,
        dst: MutMemoryPtr,
        ctx: &QueueContext,
        region: &CLVec<usize>,
        src_origin: &CLVec<usize>,
        src_row_pitch: usize,
        src_slice_pitch: usize,
        dst_origin: &CLVec<usize>,
        dst_row_pitch: usize,
        dst_slice_pitch: usize,
    ) -> CLResult<()> {
        let dst = dst.as_ptr();
        let (offset, size) =
            CLVec::calc_offset_size(src_origin, region, [1, src_row_pitch, src_slice_pitch]);
        let tx = self.tx(ctx, offset, size, RWFlags::RD)?;

        perf_warning!("clEnqueueReadBufferRect stalls the GPU");

        sw_copy(
            tx.ptr(),
            dst,
            region,
            &CLVec::default(),
            src_row_pitch,
            src_slice_pitch,
            dst_origin,
            dst_row_pitch,
            dst_slice_pitch,
            1,
        );

        Ok(())
    }

    pub fn sync_map(&self, ctx: &QueueContext, ptr: MutMemoryPtr) -> CLResult<()> {
        let maps = self.maps.lock().unwrap();
        let Some(mapping) = maps.find_alloc_precise(ptr.as_ptr() as usize) else {
            return Err(CL_INVALID_VALUE);
        };

        // in this case we only need to migrate to the device if the data is located on a device not
        // having a userptr allocation.
        if self.is_pure_user_memory(ctx.dev) {
            let rw = if mapping.writes {
                RWFlags::RW
            } else {
                RWFlags::RD
            };

            let _ = self.get_res_for_access(ctx, rw)?;
            return Ok(());
        }

        self.read(ctx, mapping.offset, ptr, mapping.size())
    }

    pub fn sync_unmap(&self, ctx: &QueueContext, ptr: MutMemoryPtr) -> CLResult<()> {
        // no need to update
        if self.is_pure_user_memory(ctx.dev) {
            return Ok(());
        }

        match self.maps.lock().unwrap().entry(ptr.as_ptr() as usize) {
            Entry::Vacant(_) => Err(CL_INVALID_VALUE),
            Entry::Occupied(entry) => {
                let mapping = entry.get();

                if mapping.writes {
                    self.write(ctx, mapping.offset, ptr.into(), mapping.size())?;
                }

                // only remove if the mapping wasn't reused in the meantime
                if mapping.count == 0 {
                    entry.remove();
                }

                Ok(())
            }
        }
    }

    fn tx<'a>(
        &self,
        ctx: &'a QueueContext,
        offset: usize,
        size: usize,
        rw: RWFlags,
    ) -> CLResult<PipeTransfer<'a>> {
        let offset = self.apply_offset(offset)?;
        let r = self.get_res_for_access(ctx, rw)?;

        ctx.buffer_map(
            r,
            offset.try_into_with_err(CL_OUT_OF_HOST_MEMORY)?,
            size.try_into_with_err(CL_OUT_OF_HOST_MEMORY)?,
            rw,
        )
        .ok_or(CL_OUT_OF_RESOURCES)
    }

    pub fn unmap(&self, ptr: MutMemoryPtr) -> CLResult<bool> {
        match self.maps.lock().unwrap().entry(ptr.as_ptr() as usize) {
            Entry::Vacant(_) => Err(CL_INVALID_VALUE),
            Entry::Occupied(mut entry) => {
                let entry = entry.get_mut();
                debug_assert!(entry.count > 0);
                entry.count -= 1;
                Ok(entry.count == 0)
            }
        }
    }

    pub fn write(
        &self,
        ctx: &QueueContext,
        offset: usize,
        ptr: ConstMemoryPtr,
        size: usize,
    ) -> CLResult<()> {
        let ptr = ptr.as_ptr();
        let offset = self.apply_offset(offset)?;
        let r = self.get_res_for_access(ctx, RWFlags::WR)?;

        perf_warning!("clEnqueueWriteBuffer and clEnqueueUnmapMemObject might stall the GPU");

        ctx.buffer_subdata(
            r,
            offset.try_into_with_err(CL_OUT_OF_HOST_MEMORY)?,
            ptr,
            size.try_into_with_err(CL_OUT_OF_HOST_MEMORY)?,
        );
        Ok(())
    }

    pub fn write_rect(
        &self,
        src: ConstMemoryPtr,
        ctx: &QueueContext,
        region: &CLVec<usize>,
        src_origin: &CLVec<usize>,
        src_row_pitch: usize,
        src_slice_pitch: usize,
        dst_origin: &CLVec<usize>,
        dst_row_pitch: usize,
        dst_slice_pitch: usize,
    ) -> CLResult<()> {
        let mut src = src.as_ptr();
        let src_offset = CLVec::calc_offset(src_origin, [1, src_row_pitch, src_slice_pitch]);
        src = unsafe { src.byte_add(src_offset) };

        let dst_offset = CLVec::calc_offset(dst_origin, [1, dst_row_pitch, dst_slice_pitch]);
        let mut dst_offset = self.apply_offset(dst_offset)?;
        let dst_res = self.get_res_for_access(ctx, RWFlags::WR)?;

        if src_row_pitch == dst_row_pitch && region[1] == src_row_pitch {
            let slice_size = (region[0] * region[1]).try_into_with_err(CL_OUT_OF_RESOURCES)?;
            for _ in 0..region[2] {
                ctx.buffer_subdata(dst_res, dst_offset as u32, src, slice_size);

                src = unsafe { src.byte_add(src_slice_pitch) };
                dst_offset += dst_slice_pitch;
            }
        } else {
            let row_size = region[0].try_into_with_err(CL_OUT_OF_RESOURCES)?;
            for _ in 0..region[2] {
                for _ in 0..region[1] {
                    ctx.buffer_subdata(dst_res, dst_offset as u32, src, row_size);

                    src = unsafe { src.byte_add(src_row_pitch) };
                    dst_offset += dst_row_pitch;
                }

                src = unsafe { src.byte_add(src_slice_pitch - (src_row_pitch * region[1])) };
                dst_offset += dst_slice_pitch - (dst_row_pitch * region[1]);
            }
        }

        Ok(())
    }
}

impl Drop for Buffer {
    fn drop(&mut self) {
        if self.address.is_some() {
            self.context.remove_bda(self);
        }
    }
}

impl Image {
    pub fn copy_to_buffer(
        &self,
        ctx: &QueueContext,
        dst: &Buffer,
        mut src_origin: CLVec<usize>,
        dst_offset: usize,
        region: &CLVec<usize>,
    ) -> CLResult<()> {
        let bpp = self.image_format.pixel_size().unwrap().into();

        // the result is linear without any gaps because it's a plain buffer.
        let dst_pitch = [bpp, bpp * region[0], bpp * region[0] * region[1]];
        let dst_origin: CLVec<usize> = [dst_offset, 0, 0].into();

        // if the parent object of this image is a buffer, we can simply do a rect copy between
        // buffers here while taking the bpp into account.
        if let Some(Mem::Buffer(buffer)) = self.parent() {
            let mut region = *region;

            region[0] *= bpp;
            src_origin[0] *= bpp;

            return buffer.copy_rect(
                dst,
                ctx,
                &region,
                &src_origin,
                self.image_desc.row_pitch()? as usize,
                self.image_desc.slice_pitch(),
                &dst_origin,
                dst_pitch[1],
                dst_pitch[2],
            );
        }

        if ctx.has_buffer_texture_copies() {
            let src_res = self.get_res_for_access(ctx, RWFlags::RD)?;
            let dst_res = dst.get_res_for_access(ctx, RWFlags::WR)?;

            let dst_offset = dst
                .apply_offset(dst_offset)?
                .try_into_with_err(CL_OUT_OF_HOST_MEMORY)?;
            let bx = create_pipe_box(src_origin, *region, self.mem_type)?;
            ctx.resource_copy_buffer_texture(src_res, dst_res, dst_offset, &bx);
            return Ok(());
        }

        let tx_src = self.tx_image(
            ctx,
            &create_pipe_box(src_origin, *region, self.mem_type)?,
            RWFlags::RD,
        )?;

        let src_pitch = [1, tx_src.row_pitch() as usize, tx_src.slice_pitch()];
        let offset = dst_offset;
        let size = CLVec::calc_size(region, dst_pitch);
        let tx_dst = dst.tx(ctx, offset, size, RWFlags::WR)?;

        // Those pitch values cannot have 0 value in its coordinates
        debug_assert!(src_pitch[0] != 0 && src_pitch[1] != 0 && src_pitch[2] != 0);
        debug_assert!(dst_pitch[0] != 0 && dst_pitch[1] != 0 && dst_pitch[2] != 0);

        perf_warning!("clEnqueueCopyImageToBuffer stalls the GPU");

        sw_copy(
            tx_src.ptr(),
            tx_dst.ptr(),
            region,
            &CLVec::default(),
            src_pitch[1],
            src_pitch[2],
            &CLVec::default(),
            dst_pitch[1],
            dst_pitch[2],
            bpp as u8,
        );
        Ok(())
    }

    pub fn copy_to_image(
        &self,
        ctx: &QueueContext,
        dst: &Image,
        mut src_origin: CLVec<usize>,
        mut dst_origin: CLVec<usize>,
        region: &CLVec<usize>,
    ) -> CLResult<()> {
        let bpp = self.image_format.pixel_size().unwrap().into();
        let src_parent = self.parent();
        let dst_parent = dst.parent();

        let src_pitch = [
            bpp,
            self.image_desc.row_pitch()? as usize,
            self.image_desc.slice_pitch(),
        ];

        let dst_pitch = [
            bpp,
            dst.image_desc.row_pitch()? as usize,
            dst.image_desc.slice_pitch(),
        ];

        // We lower this operation depending on the parent object. Only if both the src and dst are
        // images we use the resource_copy_texture path.
        match (src_parent, dst_parent) {
            (Some(Mem::Buffer(src_buffer)), Some(Mem::Buffer(dst_buffer))) => {
                let mut region = *region;

                region[0] *= bpp;
                src_origin[0] *= bpp;
                dst_origin[0] *= bpp;

                src_buffer.copy_rect(
                    dst_buffer,
                    ctx,
                    &region,
                    &src_origin,
                    src_pitch[1],
                    src_pitch[2],
                    &dst_origin,
                    dst_pitch[1],
                    dst_pitch[2],
                )
            }
            (Some(Mem::Buffer(src)), _) => src.copy_to_image(
                ctx,
                dst,
                CLVec::calc_offset(src_origin, src_pitch),
                dst_origin,
                region,
            ),
            (_, Some(Mem::Buffer(dst))) => self.copy_to_buffer(
                ctx,
                dst,
                src_origin,
                CLVec::calc_offset(dst_origin, dst_pitch),
                region,
            ),
            _ => {
                let src_res = self.get_res_for_access(ctx, RWFlags::RD)?;
                let dst_res = dst.get_res_for_access(ctx, RWFlags::WR)?;
                let bx = create_pipe_box(src_origin, *region, self.mem_type)?;
                let mut dst_origin: [u32; 3] = dst_origin.try_into()?;

                if self.mem_type == CL_MEM_OBJECT_IMAGE1D_ARRAY {
                    (dst_origin[1], dst_origin[2]) = (dst_origin[2], dst_origin[1]);
                }

                ctx.resource_copy_texture(src_res, dst_res, &dst_origin, &bx);
                Ok(())
            }
        }
    }

    pub fn fill(
        &self,
        ctx: &QueueContext,
        pattern: [u32; 4],
        origin: &CLVec<usize>,
        region: &CLVec<usize>,
    ) -> CLResult<()> {
        let res = self.get_res_for_access(ctx, RWFlags::WR)?;

        // make sure we allocate multiples of 4 bytes so drivers don't read out of bounds or
        // unaligned.
        let pixel_size: usize = self.image_format.pixel_size().unwrap().into();
        let mut new_pattern: Vec<u32> = vec![0; pixel_size.div_ceil(size_of::<u32>())];

        // SAFETY: pointers have to be valid for read/writes of exactly one pixel of their
        // respective format.
        // `new_pattern` has the correct size due to the `size` above.
        // `pattern` is validated through the CL API and allows undefined behavior if not followed
        // by CL API rules.
        unsafe {
            util_format_pack_rgba(
                self.pipe_format,
                new_pattern.as_mut_ptr().cast(),
                pattern.as_ptr().cast(),
                1,
            );
        }

        // If image is created from a buffer, use clear_image_buffer instead
        if let Some(Mem::Buffer(parent)) = self.parent() {
            let strides = (
                self.image_desc.row_pitch()? as usize,
                self.image_desc.slice_pitch(),
            );
            let offset = parent.apply_offset(CLVec::calc_offset(
                origin,
                [pixel_size, strides.0, strides.1],
            ))?;

            ctx.clear_image_buffer(
                res,
                &new_pattern,
                offset.try_into_with_err(CL_OUT_OF_HOST_MEMORY)?,
                region,
                strides,
                pixel_size,
            );
        } else {
            let bx = create_pipe_box(*origin, *region, self.mem_type)?;
            ctx.clear_texture(res, &new_pattern, &bx);
        }

        Ok(())
    }

    fn is_mapped_ptr(&self, ptr: *mut c_void) -> bool {
        let mut maps = self.maps.lock().unwrap();
        let entry = maps.entry(ptr as usize);
        matches!(entry, Entry::Occupied(entry) if entry.get().count > 0)
    }

    pub fn map(
        &self,
        origin: CLVec<usize>,
        region: CLVec<usize>,
        row_pitch: &mut usize,
        slice_pitch: &mut usize,
        writes: bool,
    ) -> CLResult<MutMemoryPtr> {
        let pixel_size = self.image_format.pixel_size().unwrap() as usize;

        *row_pitch = self.image_desc.row_pitch()? as usize;
        *slice_pitch = self.image_desc.slice_pitch();

        let offset = CLVec::calc_offset(origin, [pixel_size, *row_pitch, *slice_pitch]);

        // From the CL Spec:
        //
        //   The pointer returned maps a 1D, 2D or 3D region starting at origin and is at least
        //   region[0] pixels in size for a 1D image, 1D image buffer or 1D image array,
        //   (image_row_pitch × region[1]) pixels in size for a 2D image or 2D image array, and
        //   (image_slice_pitch × region[2]) pixels in size for a 3D image. The result of a memory
        //   access outside this region is undefined.
        //
        // It's not guaranteed that the row_pitch is taken into account for 1D images, but the CL
        // CTS relies on this behavior.
        //
        // Also note, that the spec wording is wrong in regards to arrays, which need to take the
        // image_slice_pitch into account.
        let size = if self.image_desc.is_array() || self.image_desc.dims() == 3 {
            debug_assert_ne!(*slice_pitch, 0);
            // the slice count is in region[1] for 1D array images
            if self.mem_type == CL_MEM_OBJECT_IMAGE1D_ARRAY {
                region[1] * *slice_pitch
            } else {
                region[2] * *slice_pitch
            }
        } else {
            debug_assert_ne!(*row_pitch, 0);
            region[1] * *row_pitch
        };

        let layout;
        unsafe {
            layout = Layout::from_size_align_unchecked(size, size_of::<[u32; 4]>());
        }

        self.base.map(
            offset,
            layout,
            writes,
            &self.maps,
            ImageMapping {
                origin: origin,
                region: region,
            },
        )
    }

    pub fn read(
        &self,
        dst: MutMemoryPtr,
        ctx: &QueueContext,
        region: &CLVec<usize>,
        src_origin: &CLVec<usize>,
        dst_row_pitch: usize,
        dst_slice_pitch: usize,
    ) -> CLResult<()> {
        let dst = dst.as_ptr();
        let pixel_size = self.image_format.pixel_size().unwrap();

        let tx;
        let mut src_row_pitch;
        let src_slice_pitch;
        if let Some(Mem::Buffer(buffer)) = self.parent() {
            src_row_pitch = self.image_desc.image_row_pitch;
            src_slice_pitch = self.image_desc.image_slice_pitch;

            let (offset, size) = CLVec::calc_offset_size(
                src_origin,
                region,
                [pixel_size.into(), src_row_pitch, src_slice_pitch],
            );

            tx = buffer.tx(ctx, offset, size, RWFlags::RD)?;
        } else {
            let bx = create_pipe_box(*src_origin, *region, self.mem_type)?;
            tx = self.tx_image(ctx, &bx, RWFlags::RD)?;
            src_row_pitch = tx.row_pitch() as usize;
            src_slice_pitch = tx.slice_pitch();

            if self.mem_type == CL_MEM_OBJECT_IMAGE1D_ARRAY {
                src_row_pitch = src_slice_pitch;
            }
        };

        perf_warning!("clEnqueueReadImage and clEnqueueMapImage stall the GPU");

        sw_copy(
            tx.ptr(),
            dst,
            region,
            &CLVec::default(),
            src_row_pitch,
            src_slice_pitch,
            &CLVec::default(),
            dst_row_pitch,
            dst_slice_pitch,
            pixel_size,
        );

        Ok(())
    }

    pub fn sync_map(&self, ctx: &QueueContext, ptr: MutMemoryPtr) -> CLResult<()> {
        let maps = self.maps.lock().unwrap();
        let Some(mapping) = maps.find_alloc_precise(ptr.as_ptr() as usize) else {
            return Err(CL_INVALID_VALUE);
        };

        // in this case we only need to migrate to the device if the data is located on a device not
        // having a userptr allocation.
        if self.is_pure_user_memory(ctx.dev) {
            let rw = if mapping.writes {
                RWFlags::RW
            } else {
                RWFlags::RD
            };

            let _ = self.get_res_for_access(ctx, rw)?;
            return Ok(());
        }

        let row_pitch = self.image_desc.row_pitch()? as usize;
        let slice_pitch = self.image_desc.slice_pitch();

        self.read(
            ptr,
            ctx,
            &mapping.region,
            &mapping.origin,
            row_pitch,
            slice_pitch,
        )
    }

    pub fn sync_unmap(&self, ctx: &QueueContext, ptr: MutMemoryPtr) -> CLResult<()> {
        // no need to update
        if self.is_pure_user_memory(ctx.dev) {
            return Ok(());
        }

        match self.maps.lock().unwrap().entry(ptr.as_ptr() as usize) {
            Entry::Vacant(_) => Err(CL_INVALID_VALUE),
            Entry::Occupied(entry) => {
                let mapping = entry.get();
                let row_pitch = self.image_desc.row_pitch()? as usize;
                let slice_pitch = self.image_desc.slice_pitch();

                if mapping.writes {
                    self.write(
                        ptr.into(),
                        ctx,
                        &mapping.region,
                        row_pitch,
                        slice_pitch,
                        &mapping.origin,
                    )?;
                }

                // only remove if the mapping wasn't reused in the meantime
                if mapping.count == 0 {
                    entry.remove();
                }

                Ok(())
            }
        }
    }

    fn tx_image<'a>(
        &self,
        ctx: &'a QueueContext,
        bx: &pipe_box,
        rw: RWFlags,
    ) -> CLResult<PipeTransfer<'a>> {
        let r = self.get_res_for_access(ctx, rw)?;
        ctx.texture_map(r, bx, rw).ok_or(CL_OUT_OF_RESOURCES)
    }

    pub fn unmap(&self, ptr: MutMemoryPtr) -> CLResult<bool> {
        match self.maps.lock().unwrap().entry(ptr.as_ptr() as usize) {
            Entry::Vacant(_) => Err(CL_INVALID_VALUE),
            Entry::Occupied(mut entry) => {
                let entry = entry.get_mut();
                debug_assert!(entry.count > 0);
                entry.count -= 1;
                Ok(entry.count == 0)
            }
        }
    }

    pub fn write(
        &self,
        src: ConstMemoryPtr,
        ctx: &QueueContext,
        region: &CLVec<usize>,
        src_row_pitch: usize,
        mut src_slice_pitch: usize,
        dst_origin: &CLVec<usize>,
    ) -> CLResult<()> {
        // texture_subdata most likely maps the resource anyway
        perf_warning!("clEnqueueWriteImage and clEnqueueUnmapMemObject stall the GPU");

        if let Some(Mem::Buffer(buffer)) = self.parent() {
            let bpp: usize = self.image_format.pixel_size().unwrap().into();

            let mut region = *region;
            let mut dst_origin = *dst_origin;

            dst_origin[0] *= bpp;
            region[0] *= bpp;

            buffer.write_rect(
                src,
                ctx,
                &region,
                &CLVec::default(),
                src_row_pitch,
                src_slice_pitch,
                &dst_origin,
                self.image_desc.image_row_pitch,
                self.image_desc.image_slice_pitch,
            )
        } else {
            let src = src.as_ptr();
            let res = self.get_res_for_access(ctx, RWFlags::WR)?;
            let bx = create_pipe_box(*dst_origin, *region, self.mem_type)?;

            if self.mem_type == CL_MEM_OBJECT_IMAGE1D_ARRAY {
                src_slice_pitch = src_row_pitch;
            }

            ctx.texture_subdata(
                res,
                &bx,
                src,
                src_row_pitch.try_into_with_err(CL_OUT_OF_HOST_MEMORY)?,
                src_slice_pitch,
            );
            Ok(())
        }
    }

    /// Creates metadata when an 2D image or sampler view is created over a buffer resource.
    fn buffer_2d_info(&self) -> CLResult<AppImgInfo> {
        Ok(AppImgInfo::new(
            self.image_desc.row_pitch()? / self.image_elem_size as u32,
            self.image_desc.width()?,
            self.image_desc.height()?,
        ))
    }

    pub fn sampler_view<'c>(&self, ctx: &'c QueueContext) -> CLResult<PipeSamplerView<'c>> {
        let res = self.get_res_for_access(ctx, RWFlags::RD)?;

        let mut template = if let Some(Mem::Buffer(parent)) = self.parent() {
            if self.mem_type == CL_MEM_OBJECT_IMAGE2D {
                res.pipe_sampler_view_template_2d_buffer(
                    self.pipe_format,
                    &self.buffer_2d_info()?,
                    parent.offset() as u32 / self.image_format.pixel_size().unwrap() as u32,
                )
            } else {
                assert_eq!(self.mem_type, CL_MEM_OBJECT_IMAGE1D_BUFFER);
                // we need to pass in the size of the buffer, not the width.
                let size = self.size.try_into_with_err(CL_OUT_OF_RESOURCES)?;
                let offset = parent.offset().try_into_with_err(CL_OUT_OF_RESOURCES)?;
                res.pipe_sampler_view_template_1d_buffer(self.pipe_format, size, offset)
            }
        } else if res.is_buffer() {
            let size = self.size.try_into_with_err(CL_OUT_OF_RESOURCES)?;
            res.pipe_sampler_view_template_1d_buffer(self.pipe_format, size, 0)
        } else {
            res.pipe_sampler_view_template()
        };

        // Some drivers won't do it themselves.
        if self.image_format.image_channel_order == CL_INTENSITY {
            // pipe_swizzle 的常量在 MSVC 上是 i32、Linux 上是 u32，set_swizzle_* 收 u32。
            template.set_swizzle_g(pipe_swizzle::PIPE_SWIZZLE_X as u32);
            template.set_swizzle_b(pipe_swizzle::PIPE_SWIZZLE_X as u32);
            template.set_swizzle_a(pipe_swizzle::PIPE_SWIZZLE_X as u32);
        }

        PipeSamplerView::new(ctx, res, &template).ok_or(CL_OUT_OF_HOST_MEMORY)
    }

    pub fn image_view(&self, ctx: &QueueContext, read_write: bool) -> CLResult<PipeImageView> {
        let rw = if read_write { RWFlags::RW } else { RWFlags::WR };

        let res = self.get_res_for_access(ctx, rw)?;
        if let Some(Mem::Buffer(parent)) = self.parent() {
            if self.mem_type == CL_MEM_OBJECT_IMAGE2D {
                Ok(res.pipe_image_view_2d_buffer(
                    self.pipe_format,
                    read_write,
                    &self.buffer_2d_info()?,
                    parent.offset() as u32 / self.image_format.pixel_size().unwrap() as u32,
                ))
            } else {
                assert_eq!(self.mem_type, CL_MEM_OBJECT_IMAGE1D_BUFFER);
                let size = self.size.try_into_with_err(CL_OUT_OF_RESOURCES)?;
                let offset = parent.offset().try_into_with_err(CL_OUT_OF_RESOURCES)?;
                Ok(res.pipe_image_view_1d_buffer(self.pipe_format, read_write, size, offset))
            }
        } else if res.is_buffer() {
            let size = self.size.try_into_with_err(CL_OUT_OF_RESOURCES)?;
            Ok(res.pipe_image_view_1d_buffer(self.pipe_format, read_write, size, 0))
        } else {
            Ok(res.pipe_image_view(read_write))
        }
    }
}

pub struct Sampler {
    pub base: CLObjectBase<CL_INVALID_SAMPLER>,
    pub context: Arc<Context>,
    pub normalized_coords: bool,
    pub addressing_mode: cl_addressing_mode,
    pub filter_mode: cl_filter_mode,
    pub props: Properties<cl_sampler_properties>,
}

impl_cl_type_trait!(cl_sampler, Sampler, CL_INVALID_SAMPLER);

impl Sampler {
    pub fn new(
        context: Arc<Context>,
        normalized_coords: bool,
        addressing_mode: cl_addressing_mode,
        filter_mode: cl_filter_mode,
        props: Properties<cl_sampler_properties>,
    ) -> Arc<Sampler> {
        Arc::new(Self {
            base: CLObjectBase::new(RusticlTypes::Sampler),
            context: context,
            normalized_coords: normalized_coords,
            addressing_mode: addressing_mode,
            filter_mode: filter_mode,
            props: props,
        })
    }

    pub fn nir_to_cl(
        addressing_mode: u32,
        filter_mode: u32,
        normalized_coords: u32,
    ) -> (cl_addressing_mode, cl_filter_mode, bool) {
        // 入参是 u32，而枚举常量的底层类型随目标变（MSVC: i32，Itanium: u32），
        // 所以按常量自己的 Type 落一次型再匹配，两边都能编。
        let addr_mode = match addressing_mode as cl_sampler_addressing_mode::Type {
            cl_sampler_addressing_mode::SAMPLER_ADDRESSING_MODE_NONE => CL_ADDRESS_NONE,
            cl_sampler_addressing_mode::SAMPLER_ADDRESSING_MODE_CLAMP_TO_EDGE => {
                CL_ADDRESS_CLAMP_TO_EDGE
            }
            cl_sampler_addressing_mode::SAMPLER_ADDRESSING_MODE_CLAMP => CL_ADDRESS_CLAMP,
            cl_sampler_addressing_mode::SAMPLER_ADDRESSING_MODE_REPEAT => CL_ADDRESS_REPEAT,
            cl_sampler_addressing_mode::SAMPLER_ADDRESSING_MODE_REPEAT_MIRRORED => {
                CL_ADDRESS_MIRRORED_REPEAT
            }
            _ => panic!("unknown addressing_mode"),
        };

        let filter = match filter_mode as cl_sampler_filter_mode::Type {
            cl_sampler_filter_mode::SAMPLER_FILTER_MODE_NEAREST => CL_FILTER_NEAREST,
            cl_sampler_filter_mode::SAMPLER_FILTER_MODE_LINEAR => CL_FILTER_LINEAR,
            _ => panic!("unknown filter_mode"),
        };

        (addr_mode, filter, normalized_coords != 0)
    }

    pub fn cl_to_pipe(
        (addressing_mode, filter_mode, normalized_coords): (
            cl_addressing_mode,
            cl_filter_mode,
            bool,
        ),
    ) -> pipe_sampler_state {
        let mut res = pipe_sampler_state::default();

        let wrap = match addressing_mode {
            CL_ADDRESS_CLAMP_TO_EDGE => pipe_tex_wrap::PIPE_TEX_WRAP_CLAMP_TO_EDGE,
            CL_ADDRESS_CLAMP => pipe_tex_wrap::PIPE_TEX_WRAP_CLAMP_TO_BORDER,
            CL_ADDRESS_REPEAT => pipe_tex_wrap::PIPE_TEX_WRAP_REPEAT,
            CL_ADDRESS_MIRRORED_REPEAT => pipe_tex_wrap::PIPE_TEX_WRAP_MIRROR_REPEAT,
            // TODO: what's a reasonable default?
            _ => pipe_tex_wrap::PIPE_TEX_WRAP_CLAMP_TO_EDGE,
        };

        let img_filter = match filter_mode {
            CL_FILTER_NEAREST => pipe_tex_filter::PIPE_TEX_FILTER_NEAREST,
            CL_FILTER_LINEAR => pipe_tex_filter::PIPE_TEX_FILTER_LINEAR,
            _ => panic!("unknown filter_mode"),
        };

        // pipe_tex_wrap / pipe_tex_filter 的常量在 MSVC 上是 i32、Linux 上是 u32，
        // set_* 收的都是 u32，这里按 u32 落型。
        res.set_min_img_filter(img_filter as u32);
        res.set_mag_img_filter(img_filter as u32);
        res.set_unnormalized_coords((!normalized_coords).into());
        res.set_wrap_r(wrap as u32);
        res.set_wrap_s(wrap as u32);
        res.set_wrap_t(wrap as u32);

        res
    }

    pub fn pipe(&self) -> pipe_sampler_state {
        Self::cl_to_pipe((
            self.addressing_mode,
            self.filter_mode,
            self.normalized_coords,
        ))
    }
}

/// A custom wrapper around pipe_sampler_state that implements certain Traits (e.g. Hash and
/// PartialEq) only looking at fields we actually care about. All other fields will be ignored!
#[repr(transparent)]
pub struct PipeSamplerState(pipe_sampler_state);

impl From<pipe_sampler_state> for PipeSamplerState {
    fn from(value: pipe_sampler_state) -> Self {
        Self(value)
    }
}

impl Hash for PipeSamplerState {
    fn hash<H: std::hash::Hasher>(&self, state: &mut H) {
        state.write_u32(self.0.wrap_r());
        state.write_u32(self.0.min_img_filter());
        state.write_u32(self.0.unnormalized_coords());
    }
}

impl PartialEq for PipeSamplerState {
    fn eq(&self, other: &Self) -> bool {
        self.0.wrap_r() == other.0.wrap_r()
            && self.0.min_img_filter() == other.0.min_img_filter()
            && self.0.unnormalized_coords() == other.0.unnormalized_coords()
    }
}

impl Eq for PipeSamplerState {}

impl PipeSamplerState {
    pub fn pipe(&self) -> &pipe_sampler_state {
        &self.0
    }
}
