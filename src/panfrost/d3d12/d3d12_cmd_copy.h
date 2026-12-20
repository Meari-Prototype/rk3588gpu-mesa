/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CMD-BCOPY
 */

/*
 * 缓冲拷贝三个命令列表表项的对外接口（模块文档
 * rk3588gpu-win/docs/d3d12/commands/buffer-copy/）。
 *
 * 本文件声明命令列表表的 pfnResourceCopy（下标 11）与 pfnCopyBufferRegion、
 * pfnAtomicCopyBufferRegion（下标 13 与 51，两者同用 _0003 版原型），以及立即
 * 写入 pfnWriteBufferImmediate（下标 56，_0032 版原型）。四个入口都只在录制态
 * 起作用：经 d3d12_cmd_list_recording_target 按转换表核对并取设备与当前命令
 * 缓冲，再经设备后端表的对应项录制；拷贝三项经 d3d12_resource.h 的只读查询取
 * 两端的后端缓冲；立即写入经设备查找表（d3d12_va_map.h）由 GPU 地址找缓冲。
 * 录制中后端失败经 d3d12_cmd_list_backend_failed 进入出错态并报一次。
 */

#ifndef D3D12_CMD_COPY_H
#define D3D12_CMD_COPY_H

#include "d3d12_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* pfnResourceCopy（下标 11）。按资源类型分派：两个缓冲按两者描述里较小的
 * Width 经后端表的 cmd_copy_buffer 整段拷贝（目的与源偏移都是 0）；两个纹理经
 * cmd_copy_image 每个平面、每个 mip 一个区域、覆盖全部数组层整拷。参数不合法
 * （句柄为空、对象没有建出、一端是缓冲另一端是纹理、两个纹理的形状或块字节
 * 数不同）写一行原因、忽略这一次调用，不进入出错态。 */
void APIENTRY
d3d12_cmd_list_resource_copy(D3D12DDI_HCOMMANDLIST hCommandList,
                             D3D12DDI_HRESOURCE hDstResource,
                             D3D12DDI_HRESOURCE hSrcResource);

/* pfnCopyBufferRegion 与 pfnAtomicCopyBufferRegion（下标 13 与 51，_0003 同型）。
 * 两者共用一条实现路径，经后端表的 cmd_copy_buffer 录一次拷贝：Mali 上对齐的 4、
 * 8 字节单次拷贝按单个访问完成，原子拷贝不另做。目的与源的偏移加长度都不得
 * 越过所在缓冲（按 64 位算，两个比较都不可能溢出）；长度为 0 什么也不录；
 * 同一缓冲里区间重叠不在这里拒绝（单一区域的拷贝硬件按整体完成）[推断]。 */
void APIENTRY
d3d12_cmd_list_copy_buffer_region(D3D12DDI_HCOMMANDLIST hCommandList,
                                  D3D12DDIARG_BUFFER_PLACEMENT dst,
                                  D3D12DDIARG_BUFFER_PLACEMENT src,
                                  UINT64 num_bytes);

/* pfnAtomicCopyBufferRegion：与上一个入口同型同行为，只是日志行里写自己的
 * 入口名。 */
void APIENTRY
d3d12_cmd_list_atomic_copy_buffer_region(D3D12DDI_HCOMMANDLIST hCommandList,
                                         D3D12DDIARG_BUFFER_PLACEMENT dst,
                                         D3D12DDIARG_BUFFER_PLACEMENT src,
                                         UINT64 num_bytes);

/* pfnWriteBufferImmediate（下标 56，_0032 版原型）：Count 个 {Dst, Value} 逐个
 * 处理，每个经后端表的 cmd_update_buffer 写 4 字节。目的地址不按 4 字节对齐、
 * 不在任何建出的缓冲里或 4 字节越过缓冲末尾时写一行原因、跳过该参数；模式取
 * DEFAULT=0、MARKER_IN=1 时按次序写，MARKER_OUT=2 先录一条全局屏障（源
 * ALL_COMMANDS 与 MEMORY_WRITE，目的 ALL_COMMANDS|HOST 与
 * MEMORY_READ|MEMORY_WRITE|HOST_READ，这一项之前的命令全部完成）再写，模式
 * 在此之外的参数跳过；pModes 为空按 DEFAULT。后端缺失或失败进入出错态并报
 * 一次，其后不再处理余下的参数。 */
void APIENTRY
d3d12_cmd_list_write_buffer_immediate(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT Count,
   const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *pParams,
   const D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 *pModes);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_COPY_H */
