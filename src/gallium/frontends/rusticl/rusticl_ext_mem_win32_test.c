/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 外部内存导入与信号量的判定，主机单测。
 *
 * 主机上建不了带外部内存的设备（要 WDDM 设备与 D3D11 建的共享分配），所以这里只传入纯判
 * 定函数，输入用真常量与开发板的真实数字：
 *   - 句柄类型：cl_ext.h 的五种内存句柄类型逐个输入，只有 NT 句柄 0x2061 被接受。
 *   - 句柄为空、标志、大小、图像形状、对象个数各拒绝一组。
 *   - 大小与图像的宽高用开发板 1920×1061 那一例的原值（行距 7680、请求 8148480 字节）。
 *   - 信号量：导入与导出收的句柄类型（只收 D3D12 栅栏 0x2059，cl_ext.h 的其余五种与枚举
 *     以外的值逐个输入）；按句柄类型判等待与信号要不要由应用给 payload；取值表为空而要取
 *     值时的判定与原因文字；取值为 0 时不排 GPU 等待或信号。
 *
 * 开发板取值的来源：
 * （Vulkan 驱动导入同一张 D3D11 共享纹理时的日志；两侧走同一套 kmod 打开与私有数据）。
 * 文档：CMP-FEAT-EXTM
 */

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 只在单测里引 CL 的两个头，用来核对纯函数里的常量；判定函数本身不带它们。
 * 不写 CL_TARGET_OPENCL_VERSION 时 cl_version.h 发一条 #pragma message 警告，单测按 3.0 的头声明。
 * 信号量的句柄类型 0x2055～0x2059 与 0x2068 在 cl_ext.h 的 CL_ENABLE_BETA_EXTENSIONS 之下，
 * 打开它才能拿宏核对判定头里的常量。 */
#define CL_TARGET_OPENCL_VERSION 300
#define CL_ENABLE_BETA_EXTENSIONS
#include "CL/cl.h"
#include "CL/cl_ext.h"

#include "rusticl_ext_mem_win32.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 本文件的常量必须与 CL 头一致：不一致说明抄错了 */
static void
test_constants(void)
{
   CHECK(RUSTICL_EXT_MEM_WIN32_HANDLE_OPAQUE ==
            (uint32_t)CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR,
         "opaque handle type %#x != cl_ext.h 的 %#x",
         RUSTICL_EXT_MEM_WIN32_HANDLE_OPAQUE,
         (uint32_t)CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR);
   CHECK(RUSTICL_EXT_MEM_WIN32_IMAGE_2D == (uint32_t)CL_MEM_OBJECT_IMAGE2D,
         "image type %#x != cl.h 的 %#x", RUSTICL_EXT_MEM_WIN32_IMAGE_2D,
         (uint32_t)CL_MEM_OBJECT_IMAGE2D);
   CHECK(RUSTICL_EXT_MEM_WIN32_HOST_PTR_FLAGS ==
            (uint64_t)(CL_MEM_USE_HOST_PTR | CL_MEM_ALLOC_HOST_PTR |
                       CL_MEM_COPY_HOST_PTR),
         "host ptr flags %#" PRIx64 " != cl.h 的三位",
         (uint64_t)RUSTICL_EXT_MEM_WIN32_HOST_PTR_FLAGS);
   /* 信号量的句柄类型：D3D12 栅栏。D3D11 的栅栏经 ID3D11Fence::CreateSharedHandle 给出
    * 的句柄也归这一种 [参考: ext-src\opencl-docs\api\opencl_runtime_layer.asciidoc] */
   CHECK(RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_D3D12_FENCE ==
            (uint32_t)CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR,
         "semaphore D3D12 fence handle type %#x != cl_ext.h 的 %#x",
         RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_D3D12_FENCE,
         (uint32_t)CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR);
   /* 本平台不收的几种信号量句柄类型：clCreateSemaphoreWithPropertiesKHR 的拒绝原因行按
    * 这几个常量写字段名，抄错时日志里的字段名与取值对不上 */
   CHECK(RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_FD ==
            (uint32_t)CL_SEMAPHORE_HANDLE_OPAQUE_FD_KHR,
         "semaphore opaque fd handle type %#x != cl_ext.h 的 %#x",
         RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_FD,
         (uint32_t)CL_SEMAPHORE_HANDLE_OPAQUE_FD_KHR);
   CHECK(RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32 ==
            (uint32_t)CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR,
         "semaphore opaque win32 handle type %#x != cl_ext.h 的 %#x",
         RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32,
         (uint32_t)CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR);
   CHECK(RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32_KMT ==
            (uint32_t)CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KMT_KHR,
         "semaphore opaque win32 KMT handle type %#x != cl_ext.h 的 %#x",
         RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32_KMT,
         (uint32_t)CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KMT_KHR);
   CHECK(RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32_NAME ==
            (uint32_t)CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_NAME_KHR,
         "semaphore opaque win32 name handle type %#x != cl_ext.h 的 %#x",
         RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_OPAQUE_WIN32_NAME,
         (uint32_t)CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_NAME_KHR);
}

/* 句柄类型：NT 句柄通过，另外四种 cl_ext.h 的内存句柄类型与别的枚举值都拒绝 */
static void
test_handle_type(void)
{
   CHECK(rusticl_ext_mem_win32_check_handle_type(
            CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR) ==
            RUSTICL_EXT_MEM_WIN32_OK,
         "NT handle must be accepted");

   /* CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KMT_KHR 0x2062：旧式全局句柄，kmod 没有
    * 打开它的路 */
   CHECK(rusticl_ext_mem_win32_check_handle_type(0x2062) ==
            RUSTICL_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED,
         "KMT handle must be rejected");
   /* CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_NAME_KHR 0x2069：按名字打开，没有测试路
    * 径 */
   CHECK(rusticl_ext_mem_win32_check_handle_type(0x2069) ==
            RUSTICL_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED,
         "name handle must be rejected");
   /* CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_FD_KHR 0x2060：fd 方式，Windows 上不存在 */
   CHECK(rusticl_ext_mem_win32_check_handle_type(0x2060) ==
            RUSTICL_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED,
         "opaque fd handle type must be rejected");
   /* CL_EXTERNAL_MEMORY_HANDLE_DMA_BUF_KHR 0x2067：dma-buf，同上 */
   CHECK(rusticl_ext_mem_win32_check_handle_type(0x2067) ==
            RUSTICL_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED,
         "dma-buf handle type must be rejected");
   /* 信号量的各种句柄类型不是内存句柄 */
   CHECK(rusticl_ext_mem_win32_check_handle_type(0x2056) ==
            RUSTICL_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED,
         "semaphore handle type must be rejected");
   CHECK(rusticl_ext_mem_win32_check_handle_type(0x2057) ==
            RUSTICL_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED,
         "KMT semaphore handle type must be rejected");
   CHECK(rusticl_ext_mem_win32_check_handle_type(0x2059) ==
            RUSTICL_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED,
         "d3d12 fence handle type must be rejected");
   CHECK(rusticl_ext_mem_win32_check_handle_type(0x2055) ==
            RUSTICL_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED,
         "semaphore opaque fd handle type must be rejected");
   CHECK(rusticl_ext_mem_win32_check_handle_type(0x2058) ==
            RUSTICL_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED,
         "sync fd handle type must be rejected");
   CHECK(rusticl_ext_mem_win32_check_handle_type(0x2068) ==
            RUSTICL_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED,
         "semaphore name handle type must be rejected");
   CHECK(rusticl_ext_mem_win32_check_handle_type(0) ==
            RUSTICL_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED,
         "zero handle type must be rejected");
   CHECK(rusticl_ext_mem_win32_check_handle_type(UINT64_MAX) ==
            RUSTICL_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED,
         "UINT64_MAX handle type must be rejected");
}

/* 句柄：空的拒绝。句柄值是本进程内的 NT 句柄，小整数代表一个打开的对象 */
static void
test_handle(void)
{
   CHECK(rusticl_ext_mem_win32_check_handle(0) ==
            RUSTICL_EXT_MEM_WIN32_HANDLE_NULL,
         "null handle must be rejected");
   CHECK(rusticl_ext_mem_win32_check_handle(4) == RUSTICL_EXT_MEM_WIN32_OK,
         "a small handle value must be accepted");
   CHECK(rusticl_ext_mem_win32_check_handle(0x7ffffffc) ==
            RUSTICL_EXT_MEM_WIN32_OK,
         "a large handle value must be accepted");
}

/* 标志：读写权限位与导入无关，主机指针那三位拒绝 */
static void
test_mem_flags(void)
{
   CHECK(rusticl_ext_mem_win32_check_mem_flags(0) == RUSTICL_EXT_MEM_WIN32_OK,
         "flags 0 must be accepted");
   CHECK(rusticl_ext_mem_win32_check_mem_flags(CL_MEM_READ_WRITE) ==
            RUSTICL_EXT_MEM_WIN32_OK,
         "CL_MEM_READ_WRITE must be accepted");
   CHECK(rusticl_ext_mem_win32_check_mem_flags(CL_MEM_READ_ONLY) ==
            RUSTICL_EXT_MEM_WIN32_OK,
         "CL_MEM_READ_ONLY must be accepted");
   CHECK(rusticl_ext_mem_win32_check_mem_flags(CL_MEM_WRITE_ONLY) ==
            RUSTICL_EXT_MEM_WIN32_OK,
         "CL_MEM_WRITE_ONLY must be accepted");
   CHECK(rusticl_ext_mem_win32_check_mem_flags(CL_MEM_READ_WRITE |
                                               CL_MEM_HOST_READ_ONLY) ==
            RUSTICL_EXT_MEM_WIN32_OK,
         "host access flags must be accepted");

   CHECK(rusticl_ext_mem_win32_check_mem_flags(CL_MEM_USE_HOST_PTR) ==
            RUSTICL_EXT_MEM_WIN32_HOST_PTR_FLAGS_SET,
         "CL_MEM_USE_HOST_PTR must be rejected");
   CHECK(rusticl_ext_mem_win32_check_mem_flags(CL_MEM_ALLOC_HOST_PTR) ==
            RUSTICL_EXT_MEM_WIN32_HOST_PTR_FLAGS_SET,
         "CL_MEM_ALLOC_HOST_PTR must be rejected");
   CHECK(rusticl_ext_mem_win32_check_mem_flags(CL_MEM_COPY_HOST_PTR) ==
            RUSTICL_EXT_MEM_WIN32_HOST_PTR_FLAGS_SET,
         "CL_MEM_COPY_HOST_PTR must be rejected");
   CHECK(rusticl_ext_mem_win32_check_mem_flags(CL_MEM_READ_WRITE |
                                               CL_MEM_COPY_HOST_PTR) ==
            RUSTICL_EXT_MEM_WIN32_HOST_PTR_FLAGS_SET,
         "CL_MEM_READ_WRITE|CL_MEM_COPY_HOST_PTR must be rejected");
}

/* 缓冲大小：开发板 1920×1061 那一例是 8148480 字节（7680 × 1061），整页 8151040 */
static void
test_buffer_size(void)
{
   CHECK(rusticl_ext_mem_win32_check_buffer_size(0) ==
            RUSTICL_EXT_MEM_WIN32_SIZE_ZERO,
         "size 0 must be rejected");
   CHECK(rusticl_ext_mem_win32_check_buffer_size(1) == RUSTICL_EXT_MEM_WIN32_OK,
         "size 1 must be accepted");
   CHECK(rusticl_ext_mem_win32_check_buffer_size(8148480) ==
            RUSTICL_EXT_MEM_WIN32_OK,
         "the board example 8148480 must be accepted");
   CHECK(rusticl_ext_mem_win32_check_buffer_size(8151040) ==
            RUSTICL_EXT_MEM_WIN32_OK,
         "the board page size 8151040 must be accepted");
   CHECK(rusticl_ext_mem_win32_check_buffer_size(UINT32_MAX) ==
            RUSTICL_EXT_MEM_WIN32_OK,
         "UINT32_MAX must be accepted");
   CHECK(rusticl_ext_mem_win32_check_buffer_size(UINT64_C(4294967296)) ==
            RUSTICL_EXT_MEM_WIN32_SIZE_TOO_LARGE,
         "2^32 must be rejected");
   CHECK(rusticl_ext_mem_win32_check_buffer_size(UINT64_MAX) ==
            RUSTICL_EXT_MEM_WIN32_SIZE_TOO_LARGE,
         "UINT64_MAX must be rejected");
}

/* 图像：二维、单 mip、单 array、无多重采样、无行距与层距。宽高用开发板的 1920×1061 */
static void
test_image(void)
{
   CHECK(rusticl_ext_mem_win32_check_image(CL_MEM_OBJECT_IMAGE2D, 1920, 1061, 0,
                                           0, 0, 0, 0) ==
            RUSTICL_EXT_MEM_WIN32_OK,
         "the board 1920x1061 image must be accepted");
   CHECK(rusticl_ext_mem_win32_check_image(CL_MEM_OBJECT_IMAGE2D, 1, 1, 1, 1, 0,
                                           0, 0) == RUSTICL_EXT_MEM_WIN32_OK,
         "depth and array size 1 must be accepted");
   CHECK(rusticl_ext_mem_win32_check_image(CL_MEM_OBJECT_IMAGE2D, 1, 1, 0, 0, 1,
                                           0, 0) ==
            RUSTICL_EXT_MEM_WIN32_IMAGE_DESC_UNSUPPORTED,
         "num_samples 1 must be rejected");

   /* 其余图像类型逐个输入 */
   CHECK(rusticl_ext_mem_win32_check_image(CL_MEM_OBJECT_BUFFER, 1920, 1061, 0, 0,
                                           0, 0, 0) ==
            RUSTICL_EXT_MEM_WIN32_IMAGE_TYPE_UNSUPPORTED,
         "a buffer image type must be rejected");
   CHECK(rusticl_ext_mem_win32_check_image(CL_MEM_OBJECT_IMAGE3D, 1920, 1061, 1, 0,
                                           0, 0, 0) ==
            RUSTICL_EXT_MEM_WIN32_IMAGE_TYPE_UNSUPPORTED,
         "a 3D image must be rejected");
   CHECK(rusticl_ext_mem_win32_check_image(CL_MEM_OBJECT_IMAGE2D_ARRAY, 1920,
                                           1061, 0, 1, 0, 0, 0) ==
            RUSTICL_EXT_MEM_WIN32_IMAGE_TYPE_UNSUPPORTED,
         "a 2D array image must be rejected");
   CHECK(rusticl_ext_mem_win32_check_image(CL_MEM_OBJECT_IMAGE1D, 1920, 1, 0, 0, 0,
                                           0, 0) ==
            RUSTICL_EXT_MEM_WIN32_IMAGE_TYPE_UNSUPPORTED,
         "a 1D image must be rejected");

   /* 形状不对：宽为 0、高为 0、两层、两个 array 元素、多重采样 */
   CHECK(rusticl_ext_mem_win32_check_image(CL_MEM_OBJECT_IMAGE2D, 0, 1061, 0, 0, 0,
                                           0, 0) ==
            RUSTICL_EXT_MEM_WIN32_IMAGE_DESC_UNSUPPORTED,
         "width 0 must be rejected");
   CHECK(rusticl_ext_mem_win32_check_image(CL_MEM_OBJECT_IMAGE2D, 1920, 0, 0, 0, 0,
                                           0, 0) ==
            RUSTICL_EXT_MEM_WIN32_IMAGE_DESC_UNSUPPORTED,
         "height 0 must be rejected");
   CHECK(rusticl_ext_mem_win32_check_image(CL_MEM_OBJECT_IMAGE2D, 1920, 1061, 2, 0,
                                           0, 0, 0) ==
            RUSTICL_EXT_MEM_WIN32_IMAGE_DESC_UNSUPPORTED,
         "two depth slices must be rejected");
   CHECK(rusticl_ext_mem_win32_check_image(CL_MEM_OBJECT_IMAGE2D, 1920, 1061, 0, 2,
                                           0, 0, 0) ==
            RUSTICL_EXT_MEM_WIN32_IMAGE_DESC_UNSUPPORTED,
         "two array layers must be rejected");
   CHECK(rusticl_ext_mem_win32_check_image(CL_MEM_OBJECT_IMAGE2D, 1920, 1061, 0, 0,
                                           4, 0, 0) ==
            RUSTICL_EXT_MEM_WIN32_IMAGE_DESC_UNSUPPORTED,
         "a multisample image must be rejected");

   /* 行距与层距由建侧给，应用带值就拒绝。7680 是开发板那一例的行距 */
   CHECK(rusticl_ext_mem_win32_check_image(CL_MEM_OBJECT_IMAGE2D, 1920, 1061, 0, 0,
                                           0, 7680, 0) ==
            RUSTICL_EXT_MEM_WIN32_IMAGE_PITCH_UNSUPPORTED,
         "a row pitch must be rejected");
   CHECK(rusticl_ext_mem_win32_check_image(CL_MEM_OBJECT_IMAGE2D, 1920, 1061, 0, 0,
                                           0, 0, 7680) ==
            RUSTICL_EXT_MEM_WIN32_IMAGE_PITCH_UNSUPPORTED,
         "a slice pitch must be rejected");

   /* 开发板 那次 extmem 的真实数字：64x64 R8G8B8A8_UNORM，D3D11
    * 侧行距 256，测试程序按规范传 0。实现先按宽高把行距补成 256 再判，把"传 0"误判成
    * "带了行距"拒掉。判原值时这两种输入必须一收一拒 */
   CHECK(rusticl_ext_mem_win32_check_image(CL_MEM_OBJECT_IMAGE2D, 64, 64, 0, 0, 0,
                                           0, 0) == RUSTICL_EXT_MEM_WIN32_OK,
         "the board 64x64 import with the app given pitch 0 must be accepted");
   CHECK(rusticl_ext_mem_win32_check_image(CL_MEM_OBJECT_IMAGE2D, 64, 64, 0, 0, 0,
                                           256, 0) ==
            RUSTICL_EXT_MEM_WIN32_IMAGE_PITCH_UNSUPPORTED,
         "the board 64x64 texture with an app given pitch 256 must be rejected");
}

/* acquire 与 release 的对象个数与对象表：四种组合都输入一遍。0 个且表为空是规范写明的
 * 成功情形（只排一条空命令），不能拒；个数与表不一致的两种回 CL_INVALID_VALUE，原因不同 */
static void
test_object_list(void)
{
   CHECK(rusticl_ext_mem_win32_check_object_list(0, 1) ==
            RUSTICL_EXT_MEM_WIN32_OK,
         "zero objects with a NULL list must be accepted");
   CHECK(rusticl_ext_mem_win32_check_object_list(0, 0) ==
            RUSTICL_EXT_MEM_WIN32_NUM_OBJECTS_ZERO,
         "zero objects with a non-NULL list must be rejected");
   CHECK(rusticl_ext_mem_win32_check_object_list(1, 1) ==
            RUSTICL_EXT_MEM_WIN32_OBJECT_LIST_NULL,
         "one object with a NULL list must be rejected");
   CHECK(rusticl_ext_mem_win32_check_object_list(1, 0) ==
            RUSTICL_EXT_MEM_WIN32_OK,
         "one object with a list must be accepted");
   CHECK(rusticl_ext_mem_win32_check_object_list(UINT32_MAX, 0) ==
            RUSTICL_EXT_MEM_WIN32_OK,
         "UINT32_MAX objects with a list must be accepted");
}

/* acquire 与 release 的拒绝原因换成的错误码：常量与 cl.h 逐个比对，每个原因对上规范错误表
 * 里的那一条。对象不是按外部句柄导入的（含 D3D11 对象）回 CL_INVALID_MEM_OBJECT，不是
 * CL_INVALID_VALUE */
static void
test_acquire_error(void)
{
   CHECK(RUSTICL_EXT_MEM_WIN32_CL_INVALID_VALUE == CL_INVALID_VALUE,
         "CL_INVALID_VALUE differs from cl.h");
   CHECK(RUSTICL_EXT_MEM_WIN32_CL_INVALID_COMMAND_QUEUE == CL_INVALID_COMMAND_QUEUE,
         "CL_INVALID_COMMAND_QUEUE differs from cl.h");
   CHECK(RUSTICL_EXT_MEM_WIN32_CL_INVALID_MEM_OBJECT == CL_INVALID_MEM_OBJECT,
         "CL_INVALID_MEM_OBJECT differs from cl.h");

   CHECK(rusticl_ext_mem_win32_acquire_error(
            RUSTICL_EXT_MEM_WIN32_NUM_OBJECTS_ZERO) == CL_INVALID_VALUE,
         "zero objects with a list must give CL_INVALID_VALUE");
   CHECK(rusticl_ext_mem_win32_acquire_error(
            RUSTICL_EXT_MEM_WIN32_OBJECT_LIST_NULL) == CL_INVALID_VALUE,
         "a NULL list with objects must give CL_INVALID_VALUE");
   CHECK(rusticl_ext_mem_win32_acquire_error(
            RUSTICL_EXT_MEM_WIN32_OBJECT_NOT_IMPORTED) == CL_INVALID_MEM_OBJECT,
         "an object not imported from an external handle must give "
         "CL_INVALID_MEM_OBJECT");
   CHECK(rusticl_ext_mem_win32_acquire_error(
            RUSTICL_EXT_MEM_WIN32_OBJECT_D3D11) == CL_INVALID_MEM_OBJECT,
         "an object created from a D3D11 resource must give "
         "CL_INVALID_MEM_OBJECT");
   CHECK(rusticl_ext_mem_win32_acquire_error(
            RUSTICL_EXT_MEM_WIN32_QUEUE_DEVICE_NOT_LISTED) ==
            CL_INVALID_COMMAND_QUEUE,
         "a queue on a device left out of the device list must give "
         "CL_INVALID_COMMAND_QUEUE");
}

/* acquire 与 release 收哪些对象。四种组合都输入一遍：按句柄导入的对象收；普通对象拒；
 * 由 D3D11 资源建的对象内部也是按句柄导入的（imported 为真），同样要拒，原因与普通对象
 * 不同；imported 为假而 d3d11 为真的组合实际不出现，也按 D3D11 对象拒 */
static void
test_check_object(void)
{
   CHECK(rusticl_ext_mem_win32_check_object(1, 0) == RUSTICL_EXT_MEM_WIN32_OK,
         "an object imported from an external handle must be accepted");
   CHECK(rusticl_ext_mem_win32_check_object(0, 0) ==
            RUSTICL_EXT_MEM_WIN32_OBJECT_NOT_IMPORTED,
         "an object not created from an external handle must be rejected");
   CHECK(rusticl_ext_mem_win32_check_object(1, 1) ==
            RUSTICL_EXT_MEM_WIN32_OBJECT_D3D11,
         "an object created from a D3D11 resource must be rejected");
   CHECK(rusticl_ext_mem_win32_check_object(0, 1) ==
            RUSTICL_EXT_MEM_WIN32_OBJECT_D3D11,
         "a D3D11 object that is not marked imported must be rejected");
}

/* acquire 与 release 的队列：设备表只列一部分设备时，队列所在设备没列出的拒绝。
 * 对象在这台设备上没有导入的资源，排在这台设备上的取得与释放同步不到任何东西 */
static void
test_check_queue_device(void)
{
   CHECK(rusticl_ext_mem_win32_check_queue_device(1) == RUSTICL_EXT_MEM_WIN32_OK,
         "a queue on a listed device must be accepted");
   CHECK(rusticl_ext_mem_win32_check_queue_device(0) ==
            RUSTICL_EXT_MEM_WIN32_QUEUE_DEVICE_NOT_LISTED,
         "a queue on a device left out of the device list must be rejected");
}

/* 每个码都有自己的原因文字，日志才看得出是哪一条 */
static void
test_status_name(void)
{
   const char *names[] = {
      rusticl_ext_mem_win32_status_name(RUSTICL_EXT_MEM_WIN32_OK),
      rusticl_ext_mem_win32_status_name(
         RUSTICL_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED),
      rusticl_ext_mem_win32_status_name(RUSTICL_EXT_MEM_WIN32_HANDLE_NULL),
      rusticl_ext_mem_win32_status_name(
         RUSTICL_EXT_MEM_WIN32_HOST_PTR_FLAGS_SET),
      rusticl_ext_mem_win32_status_name(RUSTICL_EXT_MEM_WIN32_SIZE_ZERO),
      rusticl_ext_mem_win32_status_name(RUSTICL_EXT_MEM_WIN32_SIZE_TOO_LARGE),
      rusticl_ext_mem_win32_status_name(
         RUSTICL_EXT_MEM_WIN32_IMAGE_TYPE_UNSUPPORTED),
      rusticl_ext_mem_win32_status_name(
         RUSTICL_EXT_MEM_WIN32_IMAGE_DESC_UNSUPPORTED),
      rusticl_ext_mem_win32_status_name(
         RUSTICL_EXT_MEM_WIN32_IMAGE_PITCH_UNSUPPORTED),
      rusticl_ext_mem_win32_status_name(
         RUSTICL_EXT_MEM_WIN32_NUM_OBJECTS_ZERO),
      rusticl_ext_mem_win32_status_name(
         RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_TYPE_UNSUPPORTED),
      rusticl_ext_mem_win32_status_name(
         RUSTICL_EXT_MEM_WIN32_OBJECT_NOT_IMPORTED),
      rusticl_ext_mem_win32_status_name(RUSTICL_EXT_MEM_WIN32_OBJECT_D3D11),
      rusticl_ext_mem_win32_status_name(
         RUSTICL_EXT_MEM_WIN32_QUEUE_DEVICE_NOT_LISTED),
      rusticl_ext_mem_win32_status_name(RUSTICL_EXT_MEM_WIN32_OBJECT_LIST_NULL),
   };

   for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
      CHECK(names[i] != NULL, "status %u has no name", i);
      for (unsigned j = 0; j < i; j++)
         CHECK(names[i] != names[j], "status %u and %u share a name", i, j);
   }

   /* 未定义的码回 unknown，不炸 */
   CHECK(rusticl_ext_mem_win32_status_name(1000) != NULL,
         "an unknown status must still return a name");
}

/* 导入的句柄类型表：只收 D3D12 栅栏。clCreateSemaphoreWithPropertiesKHR 按句柄类型这个
 * 属性键匹配，键值就是句柄类型本身，所以这里判的就是导入收哪些 */
static void
test_semaphore_import_handle_type(void)
{
   CHECK(rusticl_ext_mem_win32_check_semaphore_handle_type(
            CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR) == RUSTICL_EXT_MEM_WIN32_OK,
         "D3D12 fence semaphore handle must be accepted");

   /* CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR 0x2056：不透明的二值对象。在时间线上模拟二值
    * 信号量再共享，上游写明不能支持共享接口
    * （src/vulkan/runtime/vk_sync_binary.h 中 vk_sync_binary 的说明），因此信号量的导入
    * 不收这一种 */
   CHECK(rusticl_ext_mem_win32_check_semaphore_handle_type(
            CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR) ==
            RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_TYPE_UNSUPPORTED,
         "opaque win32 semaphore handle must be rejected");

   /* CL_SEMAPHORE_HANDLE_OPAQUE_FD_KHR 0x2055：fd 方式，Windows 上不存在 */
   CHECK(rusticl_ext_mem_win32_check_semaphore_handle_type(0x2055) ==
            RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_TYPE_UNSUPPORTED,
         "opaque fd semaphore handle must be rejected");
   /* CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KMT_KHR 0x2057：旧式全局句柄，kmod 没有打开它
    * 的路 */
   CHECK(rusticl_ext_mem_win32_check_semaphore_handle_type(0x2057) ==
            RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_TYPE_UNSUPPORTED,
         "KMT semaphore handle must be rejected");
   /* CL_SEMAPHORE_HANDLE_SYNC_FD_KHR 0x2058：Windows 上没有 fd 这条路 */
   CHECK(rusticl_ext_mem_win32_check_semaphore_handle_type(0x2058) ==
            RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_TYPE_UNSUPPORTED,
         "sync fd semaphore handle must be rejected");
   /* CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_NAME_KHR 0x2068：按名字打开，没有测试路径 */
   CHECK(rusticl_ext_mem_win32_check_semaphore_handle_type(0x2068) ==
            RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_TYPE_UNSUPPORTED,
         "name semaphore handle must be rejected");
   /* 枚举以外的值：0 与全 1 */
   CHECK(rusticl_ext_mem_win32_check_semaphore_handle_type(0) ==
            RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_TYPE_UNSUPPORTED,
         "handle type 0 must be rejected");
   CHECK(rusticl_ext_mem_win32_check_semaphore_handle_type(UINT64_MAX) ==
            RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_TYPE_UNSUPPORTED,
         "handle type UINT64_MAX must be rejected");
}

/* 导出的句柄类型表：建信号量时 CL_SEMAPHORE_EXPORT_HANDLE_TYPES_KHR 报的那一种，与
 * clGetSemaphoreHandleForTypeKHR 收的必须是同一个值。表里同样只有 D3D12 栅栏 */
static void
test_semaphore_export_handle_type(void)
{
   CHECK(rusticl_ext_mem_win32_check_semaphore_handle_type(
            CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR) == RUSTICL_EXT_MEM_WIN32_OK,
         "D3D12 fence semaphore handle must be accepted for export");

   /* 导出的声明里不再收 OPAQUE_WIN32：信号量的导出只走 D3D12 栅栏 */
   CHECK(rusticl_ext_mem_win32_check_semaphore_handle_type(
            CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR) ==
            RUSTICL_EXT_MEM_WIN32_SEMAPHORE_HANDLE_TYPE_UNSUPPORTED,
         "opaque win32 semaphore handle must be rejected for export");
}

/* 按句柄类型判要不要由应用给 payload：D3D12 栅栏要，其余不要
 * [参考: ext-src\opencl-docs\api\opencl_runtime_layer.asciidoc] */
static void
test_semaphore_payload_required(void)
{
   CHECK(rusticl_ext_mem_win32_semaphore_payload_required(
            CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR) == 1,
         "D3D12 fence semaphore must take a payload from the application");

   /* 其余句柄类型的 payload 由实现自己记，应用给的取值忽略 */
   CHECK(rusticl_ext_mem_win32_semaphore_payload_required(
            CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR) == 0,
         "opaque win32 semaphore must not take a payload");
   CHECK(rusticl_ext_mem_win32_semaphore_payload_required(0x2055) == 0,
         "opaque fd semaphore must not take a payload");
   CHECK(rusticl_ext_mem_win32_semaphore_payload_required(0x2057) == 0,
         "KMT semaphore must not take a payload");
   CHECK(rusticl_ext_mem_win32_semaphore_payload_required(0x2058) == 0,
         "sync fd semaphore must not take a payload");
   CHECK(rusticl_ext_mem_win32_semaphore_payload_required(0x2068) == 0,
         "name semaphore must not take a payload");
   /* 枚举以外的值不认，按不要取值处理 */
   CHECK(rusticl_ext_mem_win32_semaphore_payload_required(0) == 0,
         "handle type 0 must not take a payload");
   CHECK(rusticl_ext_mem_win32_semaphore_payload_required(UINT64_MAX) == 0,
         "handle type UINT64_MAX must not take a payload");
}

/* 取值表为空而要取值的项：四种组合都输入一遍。要取值而 sema_payload_list 为 NULL 时回
 * CL_INVALID_VALUE，其余三种放行
 * [参考: ext-src\opencl-docs\api\opencl_runtime_layer.asciidoc、14087-14089、14188-14190] */
static void
test_semaphore_payload_list_missing(void)
{
   CHECK(rusticl_ext_mem_win32_semaphore_payload_list_missing(1, 1) == 1,
         "a required payload with a NULL list must be rejected");
   CHECK(rusticl_ext_mem_win32_semaphore_payload_list_missing(1, 0) == 0,
         "a required payload with a list must be accepted");
   CHECK(rusticl_ext_mem_win32_semaphore_payload_list_missing(0, 1) == 0,
         "no required payload with a NULL list must be accepted");
   CHECK(rusticl_ext_mem_win32_semaphore_payload_list_missing(0, 0) == 0,
         "no required payload with a list must be accepted");
}

/* 拒绝的原因文字：写出字段名与句柄类型，日志才看得出是哪一条。缺值的序号由 Rust 侧补在
 * 取值上，所以这里只核对文字本身 */
static void
test_semaphore_payload_missing_reason(void)
{
   const char *reason = rusticl_ext_mem_win32_semaphore_payload_missing_reason();

   CHECK(reason != NULL, "the rejection must have a reason");
   CHECK(reason != NULL && strstr(reason, "sema_payload_list") != NULL,
         "the reason must name sema_payload_list: %s",
         reason ? reason : "(null)");
   CHECK(reason != NULL && strstr(reason, "0x2059") != NULL,
         "the reason must name the D3D12 fence handle type: %s",
         reason ? reason : "(null)");
}

/* 取值为 0：规范没有写（无参考），推断为不排 GPU 等待或信号；其余取值原样排进 GPU。
 * 1～5 是 clinterop extsema 四遍给的取值 */
static void
test_semaphore_payload_schedules(void)
{
   CHECK(rusticl_ext_mem_win32_semaphore_payload_schedules(0) == 0,
         "payload 0 must not schedule a GPU wait or signal");
   for (uint64_t payload = 1; payload <= 5; payload++)
      CHECK(rusticl_ext_mem_win32_semaphore_payload_schedules(payload) == 1,
            "payload %" PRIu64 " must schedule a GPU wait or signal",
            payload);
   CHECK(rusticl_ext_mem_win32_semaphore_payload_schedules(UINT64_MAX) == 1,
         "payload UINT64_MAX must schedule a GPU wait or signal");
}

/* 这一项的点用不用取值表里的取值：栅栏由两侧驱动的（导入的、建来导出的）用，只有本进程
 * 驱动栅栏的不用；取值表为 NULL 时一律不用。三个参数的八种组合各输入一条，共 8 条断言 [参考:
 * opencl-docs\api\opencl_runtime_layer.asciidoc] */
static void
test_semaphore_payload_is_point(void)
{
   /* 按句柄类型就要取值的项（从 D3D12 栅栏导入的信号量）：给了表就用表里的取值 */
   CHECK(rusticl_ext_mem_win32_semaphore_payload_is_point(1, 1, 0) == 1,
         "an imported D3D12 fence semaphore with a payload list must use it");
   CHECK(rusticl_ext_mem_win32_semaphore_payload_is_point(1, 0, 0) == 1,
         "the handle type alone decides the point when it requires a payload");

   /* 建来导出的信号量：取值表不要求，应用给了表时用表里的取值 */
   CHECK(rusticl_ext_mem_win32_semaphore_payload_is_point(0, 1, 0) == 1,
         "an exported semaphore with a payload list must use it");

   /* 只有本进程驱动栅栏的信号量：取值表里的取值照规范忽略 */
   CHECK(rusticl_ext_mem_win32_semaphore_payload_is_point(0, 0, 0) == 0,
         "a semaphore only this process drives must let the driver pick the point");

   /* 取值表为 NULL：四种情形都不用表里的取值（要取值的项在更早一步已经拒绝） */
   CHECK(rusticl_ext_mem_win32_semaphore_payload_is_point(1, 1, 1) == 0,
         "a NULL payload list has no value to use");
   CHECK(rusticl_ext_mem_win32_semaphore_payload_is_point(0, 1, 1) == 0,
         "a NULL payload list has no value to use for an exported semaphore");
   CHECK(rusticl_ext_mem_win32_semaphore_payload_is_point(0, 0, 1) == 0,
         "a NULL payload list has no value to use for a local semaphore");
   CHECK(rusticl_ext_mem_win32_semaphore_payload_is_point(1, 0, 1) == 0,
         "a NULL payload list has no value to use even when the handle type requires one");
}

int
main(void)
{
   test_constants();
   test_handle_type();
   test_handle();
   test_semaphore_import_handle_type();
   test_semaphore_export_handle_type();
   test_semaphore_payload_required();
   test_semaphore_payload_list_missing();
   test_semaphore_payload_missing_reason();
   test_semaphore_payload_schedules();
   test_semaphore_payload_is_point();
   test_mem_flags();
   test_buffer_size();
   test_image();
   test_object_list();
   test_acquire_error();
   test_check_object();
   test_check_queue_device();
   test_status_name();

   if (failures) {
      printf("rusticl_ext_mem_win32_test: %d failure(s)\n", failures);
      return 1;
   }

   printf("rusticl_ext_mem_win32_test: PASS\n");
   return 0;
}
