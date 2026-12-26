/*
 * PresentKit.h -- GPU 交帧（blit 模型）路径用的拷贝程序。
 *
 * “拷贝程序”是一组计算着色器加上它们需要的 Mali 描述符。每次计算调用从源矩形
 * 拷 16 字节（4 个像素）到目的矩形；其中一个变体对调每个像素内的红、蓝字节，
 * 另一个把每通道 10 位的字缩到 8 位，按参数块的字节序字写 BGRA 或 RGBA。着色器
 * 读的参数块是 RKG_PRESENT_BLT_PARAMS（64 B，driver/rk3588gpu_wddm.h），由内核
 * 写进交帧的 DMA 缓冲。编译、排版与登记载荷在与 D3D12 用户态驱动共用的
 * src/panfrost/present_kit/pan_present_kit.h，本头只管 D3D 用户态驱动一侧的分配与
 * 登记。
 *
 * 只有 panfrost 屏建拷贝程序。软件屏（softpipe）得到 NULL，交帧路径保持当前
 * 行为。拷贝程序只有 Valhall v10（Mali-G610）一份；其他架构的 GPU 同样得到 NULL。
 *
 * 用户态驱动的调用次序：
 *   1. d3d10umd_present_kit：在第一次需要它的交帧路径上按设备懒建。它建拷贝程序
 *      （申请分配后由共用部分编译并写入三段模板流）。
 *   2. PresentKit_RegisterOwner 把三段流登记给交帧用的上下文
 *      （RKG_PRESENT_BLT_REG 第 2 版，escape 0xC41；转换流的地址由内核派生）。
 *   3. 随设备调用 PresentKit_Destroy。
 *
 * SPDX-License-Identifier: MIT
 * 文档：D3D-PRES-BLT
 */
#ifndef D3D10UMD_PRESENTKIT_H
#define D3D10UMD_PRESENTKIT_H

/* 本头用 D3DDDI_DEVICECALLBACKS 与 HANDLE，所以自带 DDK 的基础包含：
 * DriverIncludes.h 拉进 winddk_compat.h、d3d10_1.h 与 d3d10umddi.h，
 * 与同目录其它 .cpp 的包含次序一致（先 DriverIncludes.h 再本头）。 */
#include "DriverIncludes.h"
#include <stdint.h>

struct pipe_screen;
struct pipe_context;
struct Device;

struct PresentKit;

/* 建一套拷贝程序。screen 不是 panfrost、架构不是 v10、或编译失败时返回 NULL，
 * 日志写出原因（对象、字段、取值）。cb 要活到 PresentKit_Destroy。
 * cb 可以是只到 WDDM2_1_2 块（pfnReclaimAllocations3Cb）的前缀副本：D3D9 前端
 * 按 WIN7 档编，回调表只能用前缀副本传进来。拷贝程序用到的回调都在这段
 * 前缀里，PresentKit.cpp 用编译期断言守住。 */
struct PresentKit *PresentKit_Create(struct pipe_screen *screen,
                                     const D3DDDI_DEVICECALLBACKS *cb,
                                     HANDLE hDevice);

void PresentKit_Destroy(struct PresentKit *kit);

/* 把拷贝程序登记给 pipe 交帧用的上下文（Escape 0xC41），D3D9 与 D3D10/11 两个前端
 * 都用它。owner 非空时登记成功那一行末尾加 " owner=<owner>"；out_context 非空时
 * 成功后写回登记用的运行时上下文句柄，调用方据此判断此后交帧的上下文是否还是它
 * （组重建后句柄会变）。 */
bool PresentKit_RegisterOwner(struct PresentKit *kit, HANDLE hAdapter,
                              struct pipe_context *pipe, const char *owner,
                              void **out_context);

/* 本设备的拷贝程序（懒建 + 登记；Device.cpp 定义）。返回 NULL =
 * 这条设备不交 GPU 拷贝（没建、建失败、登记失败，或整进程已停用），调用方走
 * GDI 读回；回非 NULL = 已建好并登记给交帧用的上下文。选路用它判断
 * "已登记"；只有关闭开关没关、且窗口 / 尺寸 / 格式都满足的帧才调用它。 */
struct PresentKit *d3d10umd_present_kit(struct Device *device);

#endif /* D3D10UMD_PRESENTKIT_H */
