/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * panvk_d3d12.h 的"呈现"与"Blt 类呈现的拷贝程序"两节，原样搬出、次序不变，
 * 只经伞头包含：本头不含任何头，用到的类型、宏与前面各节的声明都由伞头在包含本
 * 头之前给出。这几节的调用规则、只读约定与所有权写在下面各节的开头；
 * 全局规则与分节总表在 panvk_d3d12.h。
 *
 * 文档：D12-PVK-API、D12-PRES-DXGI、D12-PRES-FLIP
 */

#ifndef PANVK_D3D12_H
#error "include panvk_d3d12.h instead of panvk_d3d12_api_present.h"
#endif

#ifndef PANVK_D3D12_API_PRESENT_H
#define PANVK_D3D12_API_PRESENT_H

/* ==========================================================================
 * 呈现（D12-PRES-DXGI，文档 rk3588gpu-win/docs/d3d12/present/dxgi-ddi/ 与
 * rk3588gpu-win/docs/d3d12/draw/texture-copy/）
 *
 * 调用规则：
 *
 * - 逻辑设备已建好；命令缓冲来自命令一节且正在录制，两个图像是纹理一节建出的
 *   对象。入口在建设备之后、拆逻辑设备之前调用。
 * - 只读：两个图像按不透明句柄传，区域数组只在调用期间读取，不建对象、不插
 *   屏障。两端布局一律 VK_IMAGE_LAYOUT_GENERAL，与纹理拷贝三项同一条约定
 *   （D3D12 的 Blt 不带布局，资源状态由屏障表达）。
 * - 区域由前端换算好：两端的子资源层、源与目的矩形的两个角点，加一个过滤
 *   方式。本侧不合并、不拆分区域；按图像核子资源的 mip 级与层数、核矩形落在
 *   mip 级的尺寸之内，作为最后一道防线。同一图像时区域不重叠、整数与深度格式
 *   只用点采样、两端格式的 BLIT 特性与旋转由前端核对。
 * - 所有权：不改所有权。
 * - 线程：入口不加锁，同一命令缓冲的调用由调用方串行化（D3D12 录制中的列表
 *   由应用外部同步）。
 * ========================================================================== */

/* 把一张图像的矩形画进另一张图像的矩形。
 *
 * 用途：D3D12 的 Blt 里尺寸或格式不同的那一路落到 PanVK 的 CmdBlitImage2。
 *       一次调用可以带多个区域，区域原样交给分发表。
 * 调用条件：逻辑设备已建好；命令缓冲正在录制；srcImage 与 dstImage 非空；
 *       两端布局都是 VK_IMAGE_LAYOUT_GENERAL；regionCount 非 0 且 pRegions
 *       非空；每个区域两端的子资源 aspect 只有一位、层数非 0，mip 级与数组层
 *       落在图像之内；两端的矩形终点的 x 与 y 大于起点、两个角点落在该 mip
 *       级的尺寸之内、z 取 0 与 1；filter 是 VK_FILTER_NEAREST 或
 *       VK_FILTER_LINEAR。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合约束时
 *       VK_ERROR_INITIALIZATION_FAILED，并写一行原因（区域下标与取值）。
 * 所有权：不改所有权；区域数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_blit_image(struct panvk_device *device, void *cmdbuf,
                                    const VkBlitImageInfo2 *info);

/* ==========================================================================
 * Blt 类呈现的拷贝程序（D12-PRES-FLIP，文档 rk3588gpu-win/docs/d3d12/present/flip-present/）
 *
 * 调用规则：
 *
 * - 内核只在登记过拷贝模板（Escape 0xC41）的普通上下文上执行 Blt 类呈现。拷贝
 *   程序（三个计算着色器变体、描述符与三段模板流）由两个前端共用的
 *   src/panfrost/lib/kmod/pan_present_kit.c 编好，放在本设备的一块可执行内部
 *   BO 里；本节建它、拆它、把它登记给一条队列的内核上下文（组）。
 * - 建与拆在逻辑设备之内：建在建逻辑设备之后，拆在拆逻辑设备之前、所有队列都已
 *   拆掉之后（内核不会再 CALL 进这段地址）。
 * - 线程：建好的对象只读，登记入口可以在任意线程调用；建与拆由调用方串行化。
 * ========================================================================== */

struct panvk_d3d12_present_kit;

/* 建一套拷贝程序。
 *
 * 用途：D3D12 的 Blt 类呈现第一次到达时由前端按设备懒建。
 * 调用条件：device 已建好。
 * 返回：成功时 VK_SUCCESS 并经 out_kit 交出对象；GPU 不是 v10、CSIF 取值不可用、
 *       编译或排版失败时 VK_ERROR_INITIALIZATION_FAILED（输入每次相同，调用方不必
 *       重建），结构或 BO 申请失败时回申请的失败码（可以下次再建），原因（对象、
 *       字段与取值）写进日志，out_kit 写空。编译在申请 BO 之前，编译失败时不申请。
 * 所有权：对象归调用方，用 panvk_d3d12_internal_present_kit_destroy 拆。 */
VkResult
panvk_d3d12_internal_present_kit_create(
   struct panvk_device *device, struct panvk_d3d12_present_kit **out_kit);

/* 拆拷贝程序：释放 BO。kit 为空时什么也不做。内核随上下文销毁释放登记副本，本
 * 入口不发清除登记的 Escape。 */
void
panvk_d3d12_internal_present_kit_destroy(struct panvk_d3d12_present_kit *kit);

/* 把拷贝程序登记给组 group 的内核上下文。
 *
 * 用途：Blt 类呈现交给运行时之前，保证这一帧所在的上下文已登记。
 * 调用条件：kit 已建好；group 是队列的内核组号（panvk_d3d12_internal_queue_group_handle）。
 *       每次调用都发一次 Escape：是否已登记由调用方按队列记（组号会被拆掉之后
 *       新建的队列复用），内核对同一上下文的再次登记覆盖旧副本。
 * 返回：登记成功时 VK_SUCCESS。载荷本地核对不过时 VK_ERROR_INITIALIZATION_FAILED
 *       并写一行原因；内核拒绝或通道失败时回 VK_ERROR_DEVICE_LOST（设备已移除）、
 *       VK_ERROR_OUT_OF_HOST_MEMORY 或 VK_ERROR_INITIALIZATION_FAILED，*out_nt 是
 *       NTSTATUS，原因行由调用方写。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_present_kit_register(struct panvk_d3d12_present_kit *kit,
                                          uint32_t group, uint32_t *out_nt);

#endif /* PANVK_D3D12_API_PRESENT_H */
