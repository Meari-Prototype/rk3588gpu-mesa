/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * Rotate.h --
 *    RotateResourceIdentities 真轮换（换身份、不拷内容）。
 *    纯逻辑在 RotateIdentity.h，这里是和 gallium 状态打交道的部分。
 * 文档：D3D-PRES-FLIP
 */

#ifndef D3D10UMD_ROTATE_H
#define D3D10UMD_ROTATE_H

#include "RotateIdentity.h"

struct Device;
struct Resource;

/* 同一次轮换最多几个槽（DXGI_MAX_SWAP_CHAIN_BUFFERS = 16）。 */
#define ROTATE_MAX_SLOTS 16

/*
 * 试着按 DXGI 的方向把 slots[0..n) 的身份循环前移（slots[i] 拿走原
 * slots[i+1] 的），让引用这些槽的 RTV / DSV / SRV / UAV 和设备上已绑定的
 * 状态跟上。视频视图由每次使用时读取当前身份，不在这里重建。
 * 成功返回 ROT_OK；任何不满足条件的情形（条件见 Rotate.cpp 的 RotateCheckSlots）
 * 或 SRV 重建失败返回原因（RotateIdentity.h 的 RotateRefusal），此时没有改任何
 * 状态，调用方按 RotateRefusalAllowsCopy 决定退回拷贝式还是回错。n 必须 >= 2。
 * 共享槽换身份之后，各块分配的销毁句柄随运行时的前移改写（RotateFollowRuntime），
 * DestroyResource 放掉槽当前持有的身份即可（RotateIdentity.h 的"销毁句柄跟着运行时的
 * 轮换走"）。
 */
d3d10umd_rot::RotateRefusal RotateIdentitiesTry(Device *device, Resource *const *slots,
                                                unsigned n);

/*
 * 运行时完成一次轮换之后改各槽 BO 的销毁句柄（只对自有共享槽；非共享、借来的
 * 槽与超过 ROTATE_MAX_SLOTS 个槽时什么都不做）。身份轮换在 RotateIdentitiesTry
 * 里调（copied = false）；拷贝式轮换成功之后由调用方调（copied = true）：驱动
 * 没换身份，运行时照样前移了关联。
 */
void RotateFollowRuntime(Resource *const *slots, unsigned n, bool copied);

/* DestroyResource：资源先于视图销毁（DDI 不许，防御）时摘空还挂着的视图。 */
void ResourceDetachViews(Resource *res);

#endif /* D3D10UMD_ROTATE_H */
