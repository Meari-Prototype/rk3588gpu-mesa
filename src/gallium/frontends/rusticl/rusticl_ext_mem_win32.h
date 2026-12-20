/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 外部内存导入的判定（纯函数，只依赖标准头）。
 *
 * clCreateBufferWithProperties / clCreateImageWithProperties 带
 * CL_MEM_DEVICE_HANDLE_LIST_KHR 时，Rust 侧取出 <设备, 句柄> 对，再用这里的函数判这
 * 一次导入能不能做：句柄类型、句柄是否为空、标志、大小、图像形状、对象个数。判定与设
 * 备对象分开写，主机单测（rusticl_ext_mem_win32_test.c）直接包含本头，不建屏、不碰
 * WDDM。
 *
 * 返回 0 表示通过，其余码是拒绝原因；rusticl_ext_mem_win32_status_name 给出英文原因文
 * 字，Rust 侧写日志时补上对象名、字段名与取值。
 *
 * 信号量也在这里判：导入与导出收哪种句柄类型（只收 D3D12 栅栏），以及某种句柄类型的
 * 等待与信号要不要由应用给 payload。两处判定同样与设备对象分开写，主机单测直接覆盖。
 */
// 文档：CMP-FEAT-EXTM

#ifndef RUSTICL_EXT_MEM_WIN32_H
#define RUSTICL_EXT_MEM_WIN32_H

#include <stdint.h>

/* CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR 的原值（include/CL/cl_ext.h）。
 * 只收这一种句柄：NT 句柄，D3D11 的共享资源经 CreateSharedHandle 得到它，kmod 按它打
 * 开分配。旧式全局句柄 0x2062 与按名字打开 0x2069 都不收。 */
#define RUSTICL_EXT_MEM_WIN32_HANDLE_OPAQUE 0x2061u

/* 图像的形状：只收二维（CL_MEM_OBJECT_IMAGE2D，include/CL/cl.h）。建侧只共享单
 * mip、单 array、无多重采样的二维线性纹理。 */
#define RUSTICL_EXT_MEM_WIN32_IMAGE_2D 0x10F1u

/* 与主机指针有关的三个标志（include/CL/cl.h 的 cl_mem_flags 一组）。外部分配不归
 * 本进程，应用不能
 * 要求把主机指针绑上去。 */
#define RUSTICL_EXT_MEM_WIN32_HOST_PTR_FLAGS 0x38ull

/* 拒绝原因 */
#define RUSTICL_EXT_MEM_WIN32_OK 0u
/* 句柄类型不是 NT 句柄 */
#define RUSTICL_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED 1u
/* 句柄为空 */
#define RUSTICL_EXT_MEM_WIN32_HANDLE_NULL 2u
/* 标志里带了 USE_HOST_PTR / ALLOC_HOST_PTR / COPY_HOST_PTR */
#define RUSTICL_EXT_MEM_WIN32_HOST_PTR_FLAGS_SET 3u
/* 缓冲大小为 0 */
#define RUSTICL_EXT_MEM_WIN32_SIZE_ZERO 4u
/* 缓冲大小超过 32 位行宽：gallium 资源的宽度是 32 位，更大的分配导不进来 */
#define RUSTICL_EXT_MEM_WIN32_SIZE_TOO_LARGE 5u
/* 图像类型不是二维 */
#define RUSTICL_EXT_MEM_WIN32_IMAGE_TYPE_UNSUPPORTED 6u
/* 图像描述不是单 mip、单 array、无多重采样，或者宽高为 0 */
#define RUSTICL_EXT_MEM_WIN32_IMAGE_DESC_UNSUPPORTED 7u
/* 图像带了行距或层距：布局由建侧定，导入方不按应用给的值重算 */
#define RUSTICL_EXT_MEM_WIN32_IMAGE_PITCH_UNSUPPORTED 8u
/* acquire 或 release 的对象个数为 0，对象表却不为空 */
#define RUSTICL_EXT_MEM_WIN32_NUM_OBJECTS_ZERO 9u
/* 信号量的句柄类型不是 NT 句柄 */
#define RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_TYPE_UNSUPPORTED 10u
/* acquire 或 release 的对象不是按外部句柄导入的 */
#define RUSTICL_EXT_MEM_WIN32_OBJECT_NOT_IMPORTED 11u
/* acquire 或 release 的对象是由 D3D11 资源建的（clCreateFromD3D11*）：它的取得与释放归
 * clEnqueueAcquireD3D11ObjectsKHR 与 clEnqueueReleaseD3D11ObjectsKHR */
#define RUSTICL_EXT_MEM_WIN32_OBJECT_D3D11 12u
/* acquire 或 release 的队列所在设备不在对象导入时的 CL_MEM_DEVICE_HANDLE_LIST_KHR 里：
 * 设备表只列一部分设备时，对象只在列出的设备上有存储 */
#define RUSTICL_EXT_MEM_WIN32_QUEUE_DEVICE_NOT_LISTED 13u
/* acquire 或 release 的对象个数大于 0，对象表却为空 */
#define RUSTICL_EXT_MEM_WIN32_OBJECT_LIST_NULL 14u

/* acquire 与 release 用到的三个 OpenCL 错误码的原值（include/CL/cl.h 的错误码一组）。
 * 本头不包含 CL 的头，单测拿 cl.h 的宏逐个比对 */
#define RUSTICL_EXT_MEM_WIN32_CL_INVALID_VALUE (-30)
#define RUSTICL_EXT_MEM_WIN32_CL_INVALID_COMMAND_QUEUE (-36)
#define RUSTICL_EXT_MEM_WIN32_CL_INVALID_MEM_OBJECT (-38)

/* 信号量的句柄类型（include/CL/cl_ext.h 的 cl_external_semaphore_handle_type_khr
 * 一组）：D3D12 栅栏
 * CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR 0x2059。D3D11 的栅栏经
 * ID3D11Fence::CreateSharedHandle 给出的句柄也归这一种，导入与导出都走它
 * [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]。
 * 不透明的二值对象 0x2056（OPAQUE_WIN32）、旧式全局句柄 0x2057、按名字打开 0x2068、
 * opaque fd 0x2055 与 sync fd 0x2058 都不收：在时间线上模拟二值信号量再共享，上游写明
 * 不能支持共享接口（src/vulkan/runtime/vk_sync_binary.h 中 vk_sync_binary 的说明），
 * Windows 上也没有 fd
 * 这条路。外部内存的句柄类型不受影响，见上面的 RUSTICL_EXT_MEM_WIN32_HANDLE_OPAQUE */
#define RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_D3D12_FENCE 0x2059u

/* 信号量的另外几种句柄类型（include/CL/cl_ext.h 的 cl_external_semaphore_handle_type_khr
 * 各组）：opaque fd 0x2055、
 * 不透明的二值对象 0x2056、旧式全局句柄 0x2057、按名字打开 0x2068。本平台一种也不收。
 * clCreateSemaphoreWithPropertiesKHR 的属性键就是句柄类型本身，这几种键落到拒绝分支，
 * Rust 侧读这里的常量写原因行（字段名与取值）。cl_ext.h 把 0x2056、0x2057、0x2068 放在
 * CL_ENABLE_BETA_EXTENSIONS 之下，rusticl 的绑定里没有，所以与 0x2059 一样取自本头 */
#define RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_FD 0x2055u
#define RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32 0x2056u
#define RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32_KMT 0x2057u
#define RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32_NAME 0x2068u

/* 句柄类型：只收 NT 句柄。类型取值照 cl_ext.h 的原值 */
static inline uint32_t
rusticl_ext_mem_win32_check_handle_type(uint64_t handle_type)
{
   return handle_type == RUSTICL_EXT_MEM_WIN32_HANDLE_OPAQUE
             ? RUSTICL_EXT_MEM_WIN32_OK
             : RUSTICL_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED;
}

/* 句柄为空时不做导入：空的 NT 句柄打不开任何分配 */
static inline uint32_t
rusticl_ext_mem_win32_check_handle(uint64_t handle)
{
   return handle != 0 ? RUSTICL_EXT_MEM_WIN32_OK
                      : RUSTICL_EXT_MEM_WIN32_HANDLE_NULL;
}

/* 标志只看与主机指针有关的三位；读写权限位与导入无关 */
static inline uint32_t
rusticl_ext_mem_win32_check_mem_flags(uint64_t flags)
{
   return (flags & RUSTICL_EXT_MEM_WIN32_HOST_PTR_FLAGS) == 0
             ? RUSTICL_EXT_MEM_WIN32_OK
             : RUSTICL_EXT_MEM_WIN32_HOST_PTR_FLAGS_SET;
}

/* 缓冲：大小非 0，且装得进 32 位行宽 */
static inline uint32_t
rusticl_ext_mem_win32_check_buffer_size(uint64_t size)
{
   if (size == 0)
      return RUSTICL_EXT_MEM_WIN32_SIZE_ZERO;

   if (size > UINT32_MAX)
      return RUSTICL_EXT_MEM_WIN32_SIZE_TOO_LARGE;

   return RUSTICL_EXT_MEM_WIN32_OK;
}

/* 图像：二维、单 mip、单 array、无多重采样、宽高非 0；行距与层距由建侧给，应用带值
 * 就拒绝。调用方传的必须是应用给的原值：clCreateImageWithProperties 的入口在 host_ptr
 * 为空时会把行距按宽高补齐，补过的值再传进来会把"应用传 0"误判成"带了行距"。
 * depth 与 array_size 在 cl_image_desc 里二维时可能给 0，按"不超过 1"判。 */
static inline uint32_t
rusticl_ext_mem_win32_check_image(uint64_t image_type, uint64_t width,
                                  uint64_t height, uint64_t depth,
                                  uint64_t array_size, uint64_t num_samples,
                                  uint64_t row_pitch, uint64_t slice_pitch)
{
   if (image_type != RUSTICL_EXT_MEM_WIN32_IMAGE_2D)
      return RUSTICL_EXT_MEM_WIN32_IMAGE_TYPE_UNSUPPORTED;

   if (width == 0 || height == 0 || depth > 1 || array_size > 1 ||
       num_samples > 0)
      return RUSTICL_EXT_MEM_WIN32_IMAGE_DESC_UNSUPPORTED;

   if (row_pitch != 0 || slice_pitch != 0)
      return RUSTICL_EXT_MEM_WIN32_IMAGE_PITCH_UNSUPPORTED;

   return RUSTICL_EXT_MEM_WIN32_OK;
}

/* acquire 与 release 的对象个数与对象表：两者要一致，"0 个、表为空"与"多于 0 个、表
 * 不为空"都通过。0 个且表为空时调用方不做任何同步，只排一条空命令、回成功
 * [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]；
 * cl_khr_d3d11_sharing 的 acquire 与 release 是同一条规则
 * [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]，
 * 两组入口共用这个判定。list_null 是"对象表指针为空" */
static inline uint32_t
rusticl_ext_mem_win32_check_object_list(uint64_t num_mem_objects, int list_null)
{
   if (num_mem_objects == 0 && !list_null)
      return RUSTICL_EXT_MEM_WIN32_NUM_OBJECTS_ZERO;
   if (num_mem_objects != 0 && list_null)
      return RUSTICL_EXT_MEM_WIN32_OBJECT_LIST_NULL;
   return RUSTICL_EXT_MEM_WIN32_OK;
}

/* 外部内存的 acquire 与 release 收哪些对象：只收按外部句柄导入的对象。由 D3D11 资源建的
 * 对象内部也走外部句柄的导入路径，imported 同样为真，但要另外拒：它的同步由 D3D11 那两个
 * 入口做，外部内存的入口不做 D3D11 一侧的同步，却会把两组入口共用的"已由 CL 持有"置真，
 * 之后内核入队的取得检查就放行了 */
static inline uint32_t
rusticl_ext_mem_win32_check_object(int imported, int d3d11)
{
   if (d3d11)
      return RUSTICL_EXT_MEM_WIN32_OBJECT_D3D11;
   if (!imported)
      return RUSTICL_EXT_MEM_WIN32_OBJECT_NOT_IMPORTED;
   return RUSTICL_EXT_MEM_WIN32_OK;
}

/* 外部内存的 acquire 与 release 收哪个队列：队列所在设备必须是对象导入时设备表里的
 * 一台。设备表可以只列上下文的一部分设备，这时对象只在列出的设备上导入、建资源，
 * 在别的设备上没有存储，也没有可同步的东西。dev_listed 是"队列所在设备在设备表里"；
 * 导入时不带设备表的对象在上下文每台设备上都有存储，调用方传 1 */
static inline uint32_t
rusticl_ext_mem_win32_check_queue_device(int dev_listed)
{
   return dev_listed ? RUSTICL_EXT_MEM_WIN32_OK
                     : RUSTICL_EXT_MEM_WIN32_QUEUE_DEVICE_NOT_LISTED;
}

/* acquire 与 release 的拒绝原因对应的 OpenCL 错误码，取自两个入口的错误表
 * [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]：
 *   - 对象个数与对象表不一致：CL_INVALID_VALUE；
 *   - 对象不是按外部句柄导入的：CL_INVALID_MEM_OBJECT。由 D3D11 资源建的对象不是应用按
 *     外部句柄导入的（句柄由实现内部取），同样回这个码；
 *   - 队列所在设备不在对象导入时的 CL_MEM_DEVICE_HANDLE_LIST_KHR 里：
 *     CL_INVALID_COMMAND_QUEUE。
 * 别的原因不属于这两个入口，返回 CL_INVALID_VALUE */
static inline int32_t
rusticl_ext_mem_win32_acquire_error(uint32_t status)
{
   switch (status) {
   case RUSTICL_EXT_MEM_WIN32_OBJECT_NOT_IMPORTED:
   case RUSTICL_EXT_MEM_WIN32_OBJECT_D3D11:
      return RUSTICL_EXT_MEM_WIN32_CL_INVALID_MEM_OBJECT;
   case RUSTICL_EXT_MEM_WIN32_QUEUE_DEVICE_NOT_LISTED:
      return RUSTICL_EXT_MEM_WIN32_CL_INVALID_COMMAND_QUEUE;
   default:
      return RUSTICL_EXT_MEM_WIN32_CL_INVALID_VALUE;
   }
}

/* 信号量的句柄类型：只收 D3D12 栅栏。导入的属性键与导出的声明都按这个判 */
static inline uint32_t
rusticl_ext_mem_win32_check_semaphore_handle_type(uint64_t handle_type)
{
   return handle_type == RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_D3D12_FENCE
             ? RUSTICL_EXT_MEM_WIN32_OK
             : RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_TYPE_UNSUPPORTED;
}

/* 某种句柄类型的信号量在等待与信号时要不要由应用给 payload：D3D12 栅栏要，其余不要
 * [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]。
 * 返回 1 表示要，返回 0 表示不要（应用给的取值照规范忽略） */
static inline uint32_t
rusticl_ext_mem_win32_semaphore_payload_required(uint64_t handle_type)
{
   return handle_type == RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_D3D12_FENCE ? 1u : 0u;
}

/* 要取值的项而取值表为空：返回 1 表示拒绝（CL_INVALID_VALUE）。required 是"列表里至少
 * 有一项要取值"，payload_list_null 是"sema_payload_list 为 NULL"
 * [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]。
 * 拒绝的原因行由 Rust 侧写：对象是入口名，字段是 sema_payload_list，取值是第一个要取值
 * 的项的序号，原因文字见下面那个函数 */
static inline uint32_t
rusticl_ext_mem_win32_semaphore_payload_list_missing(uint32_t required,
                                                     int payload_list_null)
{
   return (required && payload_list_null) ? 1u : 0u;
}

/* 取值表为空而拒绝时写的原因文字。句柄类型写在这句里，序号由 Rust 侧补在取值上。单测
 * 核对它写出了字段名与句柄类型 */
static inline const char *
rusticl_ext_mem_win32_semaphore_payload_missing_reason(void)
{
   return "sema_payload_list is NULL while a semaphore created from "
          "CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR (0x2059) requires a payload, "
          "the value is the index of the first such semaphore";
}

/* 取值为 0 的等待与信号：规范没有写，无参考。推断：等 0 恒满足（D3D12 栅栏初值 0），
 * 信号到 0 不推进栅栏；panfrost 的 fence_server_sync 与 fence_server_signal 把
 * value == 0 当作"没有给值"、改用驱动自己的计数，所以 0 不能原样传下去。返回 1 表示这一
 * 项的取值要排进 GPU 等待或信号，返回 0 表示这一项不排 */
static inline uint32_t
rusticl_ext_mem_win32_semaphore_payload_schedules(uint64_t payload)
{
   return payload != 0 ? 1u : 0u;
}

/* 这一项等待与信号的点用不用取值表里的取值。payload_required 是"按句柄类型就要取值"
 * （只有从 CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR 导入的要）；driven_outside 是"栅栏由两侧
 * 驱动"（导入的，或建来导出的）；payload_list_null 是"sema_payload_list 为 NULL"。
 *
 * 取值表为 NULL 时不能用（Rust 侧照规范此时也不解引用表）。栅栏由两侧驱动而应用给了取值
 * 时用表里的取值：对方（D3D11 或 D3D12 一侧、另一个进程）按应用给的值等与发，驱动自己取的
 * 点与那些值对不上，等待等不到、信号也放不开对方的等待。建来导出的信号量规范写成"忽略取值"
 * （它不是从 D3D12 栅栏导入的，所以取值表可以为 NULL），所以这里只在应用给了表时才用，且
 * 不因此拒绝没有取值表的调用 [参考:
 * OpenCL 规范 opencl_runtime_layer.asciidoc]。
 * 一致性测试的两个导出用例也按取值等与发：CL 等取值 1、D3D12 在 CPU 上发 1；CL 发取值 1、
 * D3D12 在队列上等 1 [参考:
 * OpenCL-CTS 的 D3D 外部信号量导出测试]。
 * 返回 1 表示这一项的点取表里的取值，返回 0 表示这一项的点由驱动按自己的计数取。主机单测
 * （rusticl_ext_mem_win32_test.c）覆盖四种组合 */
static inline uint32_t
rusticl_ext_mem_win32_semaphore_payload_is_point(uint32_t payload_required,
                                                 uint32_t driven_outside,
                                                 int payload_list_null)
{
   if (payload_list_null)
      return 0u;
   return (payload_required || driven_outside) ? 1u : 0u;
}

/* 拒绝的原因。日志里写名字与取值，同一原因只写第一次 */
static inline const char *
rusticl_ext_mem_win32_status_name(uint32_t status)
{
   switch (status) {
   case RUSTICL_EXT_MEM_WIN32_OK:
      return "ok";
   case RUSTICL_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED:
      return "handle type is not CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR";
   case RUSTICL_EXT_MEM_WIN32_HANDLE_NULL:
      return "handle is null";
   case RUSTICL_EXT_MEM_WIN32_HOST_PTR_FLAGS_SET:
      return "mem flags ask for a host pointer on an imported allocation";
   case RUSTICL_EXT_MEM_WIN32_SIZE_ZERO:
      return "buffer size is zero";
   case RUSTICL_EXT_MEM_WIN32_SIZE_TOO_LARGE:
      return "buffer size does not fit a 32 bit resource width";
   case RUSTICL_EXT_MEM_WIN32_IMAGE_TYPE_UNSUPPORTED:
      return "image type is not CL_MEM_OBJECT_IMAGE2D";
   case RUSTICL_EXT_MEM_WIN32_IMAGE_DESC_UNSUPPORTED:
      return "image is not single mip, single array layer and multisample free";
   case RUSTICL_EXT_MEM_WIN32_IMAGE_PITCH_UNSUPPORTED:
      return "image row or slice pitch is set, the layout comes from the importer";
   case RUSTICL_EXT_MEM_WIN32_NUM_OBJECTS_ZERO:
      return "number of memory objects is zero while the object list is not NULL";
   case RUSTICL_EXT_MEM_WIN32_OBJECT_LIST_NULL:
      return "object list is NULL while the number of memory objects is not zero";
   case RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_TYPE_UNSUPPORTED:
      return "handle type is not CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR";
   case RUSTICL_EXT_MEM_WIN32_OBJECT_NOT_IMPORTED:
      return "memory object was not created from an external handle";
   case RUSTICL_EXT_MEM_WIN32_OBJECT_D3D11:
      return "memory object was created from a D3D11 resource, use the "
             "cl_khr_d3d11_sharing acquire and release";
   case RUSTICL_EXT_MEM_WIN32_QUEUE_DEVICE_NOT_LISTED:
      return "device of the command queue is not in the "
             "CL_MEM_DEVICE_HANDLE_LIST_KHR the memory object was imported for";
   default:
      return "unknown";
   }
}

#endif /* RUSTICL_EXT_MEM_WIN32_H */
