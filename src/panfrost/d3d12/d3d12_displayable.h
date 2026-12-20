/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 可显示资源的建法（模块文档 rk3588gpu-win/docs/d3d12/present/displayable/）。
 *
 * 交换链缓冲由运行时经 pfnCreateHeapAndResource 一次建出堆与资源，堆描述带
 * D3D12DDI_HEAP_FLAG_PRIMARY。这份分配由显示控制器扫描，也是 dwm 直接翻转时的
 * 一方：内核按资源级私有数据 RKG_SURF_PRIV 记录表面并按私有标志选段，dwm 由
 * D3D 用户态驱动按同一份私有数据还原资源后合成。三处规则要同时成立，布局与各
 * 字段因此在建之前由纯函数算出来（d3d12_present_rules.h 的
 * d3d12_displayable_judge 与 d3d12_displayable_plan），本文件把计划接到建堆与
 * 建图像两步上。
 *
 * 建立次序（同一次 pfnCreateHeapAndResource 里堆已由 d3d12_heap_create 记下
 * 描述、分配还没建）：
 *   1. 由堆描述、资源描述、开关档位（RK_D3D12_DISPLAYABLE，四档）与内核是否允许
 *      AFBC 主表面（d3d12_displayable_current_afbc）算计划；判定不过时写原因并回
 *      E_INVALIDARG（缓冲、非二维、多 mip、表外格式等）；
 *   2. 经后端 image_query 按可显示掩码查询一次，取图像大小与对齐；分配大小取
 *      它与计划最小分配大小的大者；
 *   3. 建分配（d3d12_heap_create_displayable）：资源级私有数据是计划的
 *      RKG_SURF_PRIV，分配私有标志是计划的位，PRIMARY 位与显示源号按档位；
 *   4. 建图像（同一个掩码）：AFBC 16×16|YTR|SPARSE 或显式线性加计划的行距；
 *   5. 核对实际的布局与行距（子资源布局查询）与计划相同，不符时拆图像、写原因，
 *      分配由调用方按现有失败路径（拆堆）收回；
 *   6. 写一行 `displayable resource:` 供开发板上核对。
 *
 * 开关不是可显示资源的纹理、缓冲与堆不走这里：它们的建法一个字节也不变。
 *
 * 分配信息入口（pfnCheckResourceAllocationInfo）的可显示分支也在本模块：优化
 * 标志带 PRIMARY 且描述可显示时按同一份计划回答分配大小与对齐，与建成资源时
 * 相同。
 *
 * 文档：D12-PRES-DISP
 */

#ifndef D3D12_DISPLAYABLE_H
#define D3D12_DISPLAYABLE_H

#include "d3d12_adapter.h"
#include "d3d12_layout_rules.h"
#include "d3d12_present_rules.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_device;
struct d3d12_resource;
struct d3d12_heap;

/* 开关 RK_D3D12_DISPLAYABLE 的档位：读环境变量一次，按纯函数的表解析。取值
 * 不认识时按缺省档 primary 并写一行原因；第一次用到档位时写一行来源。 */
enum d3d12_displayable_mode
d3d12_displayable_current_mode(void);

/* 单测用的档位覆盖（与 d3d12_caps_set_test_switches 同做法）：value 非空时按它
 * 解析；传 NULL 时按"未设"（primary），此后仍不读环境变量。驱动代码不使用。 */
void
d3d12_displayable_set_test_mode(const char *value);

/* 内核是否允许 AFBC 主表面（计划的 AFBC 输入）：取 d3d12_adapter_afbc_qai 的打包值，
 * 按纯函数 d3d12_displayable_afbc_from_qai 算出。答案（允许与否、hw.flags、原因）
 * 与上一次不同时写一行：不允许时写出 hw.flags 与原因，读不到内核回答时写出原因。
 * 建立与分配信息两个入口各取一次，两者因此按同一个答案计划。 */
struct d3d12_displayable_afbc_input
d3d12_displayable_current_afbc(void);

/* 单测用的内核回答覆盖：set 为真时按 packed 算（打包格式同
 * d3d12_adapter_afbc_qai），不再读适配器的进程内状态；set 为假恢复读进程内状态。
 * 驱动代码不使用。 */
void
d3d12_displayable_set_test_afbc_qai(bool set, unsigned long long packed);

/* PRIMARY 堆的资源入口：判定并建立可显示资源。heap 是那一步留下的、分配还没
 * 建的堆（d3d12_heap_allocation_pending 回真），desc 是同一次调用交下的资源
 * 描述，resource 是运行时给的、已清零的资源对象。
 *
 * 判定不过时写一行原因（对象、字段与取值）并返回 E_INVALIDARG，堆此时没有分配；
 * 后端查询失败或回答不可用时写原因并返回它的 HRESULT 或 E_FAIL；建分配失败回它的
 * HRESULT（分配已按堆的失败路径收回）；建图像或核对失败时图像已拆，回失败，分配
 * 由调用方拆堆收回。成功时资源对象已填好，并写两行（纹理建成行与
 * `displayable resource:` 行）。 */
HRESULT
d3d12_displayable_create_committed(
   struct d3d12_device *dev, D3D12DDI_HDEVICE hDevice, struct d3d12_heap *heap,
   const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   struct d3d12_resource *resource);

/* 计划对应的建图像参数：布局掩码按计划的布局类别取（AFBC 或显式线性），线性
 * 路线另把计划的行距填进 row_pitch。查询与建立两次都用这一份换算，两次的掩码与
 * 行距因此相同。 */
void
d3d12_displayable_image_params(const struct d3d12_displayable_plan *plan,
                               const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                               struct d3d12_image_params *out);

/* 建成之后核对图像的行距：查询子资源 0 的布局，行距必须等于计划的行距（写进
 * RKG_SURF_PRIV.Pitch 的就是它，内核按同一口径核）。线性路线另要求子资源没有
 * AFBC 头部；AFBC 的内部布局由查询时的布局类别与 PanVK 一侧的用例核过。不符时
 * 写一行原因并返回 E_FAIL，调用方拆掉刚建的图像。 */
HRESULT
d3d12_displayable_verify_image(struct d3d12_device *dev, void *image,
                               const struct d3d12_displayable_plan *plan);

/* 写成一行 `displayable resource:`：格式、宽高、布局与布局的来源（档位、内核的
 * AFBC 回答与 hw.flags）、行距、私有标志、分配的 PRIMARY 位、分配句柄、开关档位与
 * 直接翻转的候选。私有标志写 alloc_priv_flags，
 * 即建分配时实际交给内核的 RKG_ALLOC_PRIV2.Base.Flags（d3d12_heap_alloc_priv_flags），
 * 与内核日志的 priv flags 逐值相同。开发板上按它核对 AFBC 头部、内核的段与直接
 * 翻转的候选；不合格时行末括号里写出第一个不合格的条件。 */
void
d3d12_displayable_log_resource(const struct d3d12_displayable_plan *plan,
                               D3DKMT_HANDLE allocation,
                               unsigned alloc_priv_flags,
                               const void *resource);

/* pfnCheckResourceAllocationInfo 的可显示分支。优化标志带
 * D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_PRIMARY 且描述可显示时，按计划查询一次可
 * 显示掩码的图像大小，回答分配大小与对齐：大小取查询大小与计划最小分配大小的大
 * 者、按对齐向上取整，对齐与建立入口同一套规则，两者都与建成资源时相同。返回 1
 * 表示已写出 info，调用方不再按布局规则回答。
 *
 * 没有这一位时不写日志、不动作，返回 0。这一位在而描述不可显示、后端查询答不出或
 * 回答不可用时写一行原因并返回 0：调用方按原有的布局规则回答，因此不能显示资源的
 * 分配信息与加入可显示资源之前逐字节相同；运行时照这个回答建的分配在建立入口被
 * 同一条原因拒绝。 */
int
d3d12_displayable_check_allocation_info(
   struct d3d12_device *dev, const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS flags, UINT32 alignment_restriction,
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_DISPLAYABLE_H */
