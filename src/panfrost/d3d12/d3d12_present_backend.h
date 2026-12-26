/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 设备后端表的 present 子表（模块文档 rk3588gpu-win/docs/d3d12/backend/device-mode/ 的
 * "后端表的组织"）：
 * 翻页呈现要的两个句柄、Blt 类呈现的拷贝模板登记与录制次序、图像的 blit、多平面
 * 叠加要问的显示适配器。共 5 项。
 *
 * 装在主表（d3d12_device_backend.h 的 struct d3d12_device_backend）的 present 一项
 * 里，调用写法 dev->backend->present->display_adapter(…)。present 指针在每一份表里都非空，
 * 可以缺的是子表里的表项：调用方照旧只对表项判空，不判子表指针。PanVK 的实例
 * 是 d3d12_device_panvk.c 的 d3d12_panvk_present_backend（经主表的
 * d3d12_device_backend_panvk.present 取，不另给 extern），单测的假子表是
 * tests/d3d12_fake_backend.c 的 fake_present_backend。
 *
 * 表项的名字、签名与注释按在原表里的先后原样搬来；参数结构与 struct d3d12_device
 * 仍在 d3d12_device.h。表项只在结构末尾追加。
 *
 * 文档：D12-PRES-DXGI
 */

#ifndef D3D12_PRESENT_BACKEND_H
#define D3D12_PRESENT_BACKEND_H

#include "d3d12_device.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* present 子表。装在 struct d3d12_device_backend 的 present 一项里。 */
struct d3d12_present_backend {
   /* Blt 呈现的次序（模块文档 rk3588gpu-win/docs/d3d12/present/flip-present/
    * design.md 的"执行次序"）：pfnPresent 的 Blt 分支一进来就调，此后这张命令
    * 缓冲按三条子队列流录（不收窄屏障源侧、不推迟对空图形子队列的等待、三条流
    * 都发结束指令），关闭时的全屏障因此一定落到子队列 0（顶点与分块）上：内核把
    * Blt 挂在子队列 0 的环上，它开始之前子队列 0 已等齐本列表的中转拷贝（计算）
    * 与之前的渲染（片元）。同一张命令缓冲可以重复调，只在第一次生效。实现在
    * d3d12_device_panvk.c 里直接调 PanVK 一侧的
    * panvk_d3d12_internal_cmd_present_order；单测的假后端记步骤 cmd:present_order
    * 与调用次数。失败时调用方只写一行原因，不报运行时。 */
   HRESULT (*cmd_present_order)(struct d3d12_device *dev, void *cmdbuf);
   /* 呈现（模块文档 rk3588gpu-win/docs/d3d12/present/flip-present/）：翻页呈现要的两个句柄，由
    * 队列的内核上下文查出。实现是 d3d12_queue_panvk.c 的
    * d3d12_panvk_queue_present_handles，转给 PanVK 一侧队列一节的
    * panvk_d3d12_internal_queue_present_handles。
    *
    * 只读：不改队列、内核的组与硬件队列状态，不建对象。out_rt_context 是队列内核
    * 上下文的运行时 HANDLE（pfnPresent 的 hContext），out_hw_queue 是组的硬件队列
    * 句柄、out_has_hw_queue 为假时写 0。队列不是经 D3D 运行时回调建的时候
    * out_rt_context 为空（单测的假后端与假 kmod 设备就是这种情形）。
    *
    * 返回码按本表的规则折算：建出的队列返回 S_OK；队列为空、内核上下文取不到或
    * PanVK 一侧判参数不合法返回 E_FAIL（原因由 PanVK 一侧写出，本表只回答返回码）。
    * 三项输出先清零，失败时不写。 */
   HRESULT (*queue_present_handles)(struct d3d12_device *dev, void *queue,
                                    void **out_rt_context,
                                    uint64_t *out_hw_queue,
                                    bool *out_has_hw_queue);
   /* Blt 类呈现的拷贝模板登记（模块文档 rk3588gpu-win/docs/d3d12/present/flip-present/ 的
    * "Blt 呈现"）：把拷贝模板登记给队列的内核上下文（Escape 0xC41），每次调用都
    * 发一次；是否已登记由前端按队列记。拷贝程序按设备懒建（第一次调用时建进
    * present_kit，之后复用）。实现是 d3d12_queue_panvk.c 的
    * d3d12_panvk_present_blt_register，转给 PanVK 一侧"Blt 类呈现的拷贝程序"一节；
    * 它自己取 present_kit_lock，调用方不持锁。
    *
    * 返回码：登记成功返回 S_OK；拷贝程序建不成返回 E_FAIL（原因由共用部分写出）或
    * E_OUTOFMEMORY，*out_nt 为 0；内核拒绝登记返回 E_FAIL，设备已移除回
    * DXGI_ERROR_DEVICE_REMOVED，*out_nt 是 NTSTATUS（原因行由前端写）。 */
   HRESULT (*present_blt_register)(struct d3d12_device *dev, void *queue,
                                   uint32_t *out_nt);
   /* 图像的 blit（模块文档 rk3588gpu-win/docs/d3d12/present/dxgi-ddi/ 的 Blt 一节）：把前端
    * 换算好的区域换成 VkImageBlit2，两端布局统一写 GENERAL，随后转给 PanVK
    * 一侧"呈现"一节的 blit 入口。实现是 d3d12_present_panvk.c 的
    * d3d12_panvk_cmd_blit_image。
    *
    * 尺寸、格式与旋转的换算与拒绝在前端：尺寸或格式不同的 Blt 走这一项，同
    * 尺寸同格式的按纹理拷贝（后端表"绘制"一节的 cmd_copy_image）。区域个数与
    * 次序原样交，不合并、不拆分。filter 是 VkFilter 的原值（0 点采样、1
    * 线性），表外取值由 PanVK 一侧写原因拒绝。
    *
    * 返回码按本表的规则折算：建成与录完返回 S_OK；设备或内部逻辑设备不在、区域
    * 数组分配失败与 PanVK 一侧判参数不合法返回 E_FAIL 或 E_OUTOFMEMORY（原因由
    * 分配处与 PanVK 一侧写出，本表只回答返回码）。 */
   HRESULT (*cmd_blit_image)(struct d3d12_device *dev, void *cmdbuf,
                             void *src_image, void *dst_image,
                             uint32_t region_count,
                             const struct d3d12_present_image_blit *regions,
                             uint32_t filter);
   /* 多平面叠加要问的显示适配器（模块文档 rk3588gpu-win/docs/d3d12/present/direct-flip/ 的
    * "适配器与显示源"）：本驱动的、带显示源的那一台的 LUID 与显示源个数。实现是
    * d3d12_present_panvk.c 的 d3d12_panvk_display_adapter，转给 kmod 的
    * pan_wddm_kmod_find_display_adapter（与 D3D 用户态驱动同一个入口）。
    *
    * 不用设备的内核对象：枚举与识别都按 LUID 另开句柄，返回前全部关闭。返回码：
    * 找到返回 S_OK 并写两项输出；没有这样的适配器或枚举失败返回 E_FAIL（原因由 kmod
    * 写出，本表只回答返回码），两项输出不写。 */
   HRESULT (*display_adapter)(struct d3d12_device *dev, LUID *out_luid,
                              unsigned *out_num_sources);
};

#ifdef __cplusplus
}
#endif

#endif /* D3D12_PRESENT_BACKEND_H */
