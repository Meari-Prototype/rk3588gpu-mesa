/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 纹理对象的对外接口（模块文档 rk3588gpu-win/docs/d3d12/textures/texture-resources/）。
 *
 * 纹理与缓冲共用一份资源对象 struct d3d12_resource（定义在 d3d12_resource.h）：
 * 描述副本、分配大小、放置偏移、GPU 地址、所在堆与资源类型由资源模块填，
 * 纹理特有的字段收在本文件的 struct d3d12_texture_state 里，由本模块填。
 * pfnCreateHeapAndResource 收到纹理描述时由资源模块分派到 d3d12_texture_create_at，
 * pfnDestroyHeapAndResource 按资源类型分派到 d3d12_texture_destroy。五个资源查询里
 * 涉及纹理的三项由资源模块分派到本文件的三个查询（分配信息、已建资源的分配信息、
 * 子资源信息）；地址查询与分配句柄查询由资源模块直接回答。另提供两个只读查询，
 * 回答一个子资源的 AFBC 头部区间与三维纹理的 Z 片段数，供屏障与清除模块使用。
 *
 * 一个纹理是一个 PanVK 图像，按偏移绑在某个堆的内存对象上。建立次序：校验纹理
 * 描述（d3d12_texture_rules.h）→ 取堆与偏移 → 按放置方式与堆的 CPU 属性挑布局
 * 类别 → 后端查询大小、对齐、布局类别与平面数 → 校验大小上限与放置偏移 → 后端
 * 建图像并绑定 → 记下。偏移与大小按与缓冲相同的口径核对，堆的类别位按纹理的
 * 渲染目标、深度模板标志核对。采样器反馈图的建图像参数换成私有的 R32G32_UINT
 * 图像（填充宽高、1 级 mip、存储与采样及拷贝用途、不用 AFBC），分配按 64 KiB
 * 对齐；D3D 一侧的宽高、mip 数与层数保留在资源描述里。
 *
 * 所有权：纹理不持有分配，显存归它所在的堆。销毁只放 PanVK 图像，堆的分配由堆
 * 对象按自己的路径释放。建纹理失败时对象保持为零值，调用方按相反次序收尾
 * （提交纹理还要拆掉刚建的堆）。
 *
 * 建立失败时写出对象、字段与取值：描述不合格回 rules 给出的 HRESULT，堆没有建出、
 * 放置不合格返回 E_INVALIDARG，后端查询或建立失败返回它的 HRESULT，大小超过 32 位
 * 字段返回 E_OUTOFMEMORY。
 *
 * 文档：D12-TEX-TRES
 */

#ifndef D3D12_TEXTURE_H
#define D3D12_TEXTURE_H

#include "d3d12_adapter.h"
#include "d3d12_displayable.h"
#include "d3d12_texture_view.h"
#include "d3d12_video_res.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_device;
struct d3d12_heap;
struct d3d12_resource;
struct d3d12_shared_open_plan;

/* 反馈图的种类：D3D12 一侧的两种不透明格式。0 表示这张纹理不是反馈图。 */
#define D3D12_TEXTURE_FEEDBACK_KIND_NONE 0u
#define D3D12_TEXTURE_FEEDBACK_KIND_MIN_MIP 1u
#define D3D12_TEXTURE_FEEDBACK_KIND_MIP_REGION_USED 2u

/* 反馈图在纹理对象里记下的字段：种类、原描述里的 mip 区域（每一维是 2 的幂、
 * 不小于 4），以及私有 R32G32_UINT 图像的填充宽高（编码后的 0 级区域数按 16
 * 对齐、低 4 位换成区域宽高的对数）。D3D 一侧的宽高、mip 数与层数仍按原描述
 * 保留在资源描述里，供运行时查询；子资源号按 mip + 层 × MipLevels 编，映射到
 * 图像时落在 0 级、对应层。
 *
 * 这几个量不另存进纹理对象：资源描述已经记下格式（种类）、宽高、mip 数、层数
 * 与 mip 区域，填充宽高由纯函数 d3d12_feedback_padded_extent 按同一组字段算出，
 * 与建资源时用的同一份；重复存一份会随纹理对象一起放大每个资源的私有内存。 */
struct d3d12_texture_feedback {
   unsigned kind;
   unsigned region_width;
   unsigned region_height;
   unsigned region_depth;
   uint64_t padded_width;
   uint64_t padded_height;
};

/* 纹理对象记下的字段，嵌在 struct d3d12_resource 里：
 *   - image：PanVK 图像句柄，非空表示对象已经建出；
 *   - format：建资源时收下的 DXGI 格式（资源格式）；
 *   - plane_count：PanVK 交回的平面数（两个带模板的深度族为 2）；
 *   - layout：PanVK 选出的布局类别，取 D3D12_IMAGE_LAYOUT_* 的一个位；
 *   - sample_count、sample_quality：描述里的采样数与质量档，供多重采样与渲染
 *     通道的后续模块读取；
 *   - sample_style：质量档归出的采样样式（标准或中心），渲染通道按它在
 *     多重采样渲染里设采样位置；单采样纹理同样有这一项，取值不影响结果；
 *   - subresource_count：mip × 层 × 平面，按 64 位算；
 *   - allocation_alignment：建立时按放置规则用的分配对齐（分配信息与子资源查询
 *     按它回答，与建立时核对过的偏移一致）；
 *   - initial_barrier_layout：描述里的初始屏障布局原值；
 *   - displayable：可显示资源建出时的建法计划（布局类别、行距、私有标志、
 *     PRIMARY 位与表面描述）。displayable.displayable 为 0 表示这张纹理不是可
 *     显示资源；呈现、显示模式与直接翻转按它取计划；
 *   - video：视频平面格式（NV12、P010）的纹理建出时的布局的派生量（
 *     d3d12_video_res.h 的 struct d3d12_video_res_cache），kind 为 0 表示这张纹理
 *     不是视频纹理；视频的纹理一律按它取行距、平面偏移与层距，不另算；
 *   - views：这张纹理的视图缓存（d3d12_texture_view.h）。SRV、UAV、RTV、DSV 的
 *     视图按视图参数缓存在这里，销毁纹理时在拆图像之前拆全部视图；
 *   - opened、from_desc：这张纹理是不是 pfnOpenHeapAndResource 在借来的分配上打开
 *     的，以及打开它的私有数据来源（描述块还是只有 56 字节头部）。
 * 字段对模块外不透明；资源模块只判 image 是否为空。 */
struct d3d12_texture_state {
   void *image;
   DXGI_FORMAT format;
   unsigned plane_count;
   unsigned layout;
   unsigned sample_count;
   unsigned sample_quality;
   unsigned sample_style;
   uint64_t subresource_count;
   unsigned allocation_alignment;
   unsigned initial_barrier_layout;
   struct d3d12_displayable_plan displayable;
   struct d3d12_video_res_cache video;
   struct d3d12_texture_view_table views;
   bool opened;
   bool from_desc;
};

/* 纹理对象是否已经建出（成功返回过 S_OK）。state 为空时返回 false。 */
bool
d3d12_texture_is_created(const struct d3d12_texture_state *state);

/* 这张纹理是不是已建出的采样器反馈图（格式为两种不透明格式之一）。resource
 * 为空或没有建出时返回 false。 */
bool
d3d12_texture_is_feedback(const struct d3d12_resource *resource);

/* 反馈图的种类、mip 区域与填充尺寸，按资源描述里的格式、宽高与 mip 区域算出
 * （填充尺寸用建资源时同一个纯函数）。不是反馈图（含空指针与没建出的对象）
 * 时返回 false，out 不写。转码、清除、拷贝与视图按它取填充宽高与区域大小。 */
bool
d3d12_texture_feedback_info(const struct d3d12_resource *resource,
                            struct d3d12_texture_feedback *out);

/* 可显示资源的建法计划：这张纹理是可显示资源时回它的计划，否则（不能显示资源
 * 的纹理、缓冲、没建出的对象、空指针）返回 NULL。呈现、显示模式与直接翻转按它取
 * 布局、行距、私有标志与表面描述。 */
const struct d3d12_displayable_plan *
d3d12_texture_displayable_plan(const struct d3d12_resource *resource);

/* pfnCreateHeapAndResource 的纹理分支，由资源模块在受保护会话与描述空指针的
 * 检查之后分派。committed 为真表示堆与资源由同一个入口一起建出（提交纹理），
 * 偏移固定为 0；为假表示在已有堆上放置，偏移取调用方给的值。
 *
 * displayable 非空时按可显示资源建（d3d12_displayable.c 的提交资源入口）：布局
 * 掩码取计划的两个可显示掩码之一（AFBC 或显式线性），线性路线的行距取计划的
 * 行距；建成之后核对布局与行距（d3d12_displayable_verify_image），再把计划记进
 * 纹理对象。为空时按放置方式与堆的 CPU 属性挑布局类别（不能显示资源的那条路，
 * 一个字节也不变）。
 *
 * 视频平面格式（NV12、P010）的纹理走独立的第三条路线（模块文档
 * rk3588gpu-win/docs/video/d3d12-video/resources/）：建图像参数由
 * d3d12_layout_rules_video_params 换算（显式线性修饰符带两个平面的偏移、同一个
 * 行距与层距），建成之后按平面核对 PanVK 交回的子资源布局，不同时拆掉图像回
 * E_FAIL，并把布局记进纹理对象供视频的模块取。
 *
 * resource 是运行时给的私有内存里的资源对象，调用前已清零。成功时填描述副本、
 * 分配大小、偏移、GPU 地址、所在堆、资源类型与纹理字段；失败时保持为零值。
 * 描述副本的 pCastableFormats 指向本模块复制的可转换格式表（视图规则按它核对
 * 视图格式），销毁纹理时释放；pRowMajorLayout 置空。 */
HRESULT
d3d12_texture_create_at(struct d3d12_device *dev, struct d3d12_heap *heap,
                        const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                        bool committed, uint64_t offset,
                        struct d3d12_resource *resource,
                        const struct d3d12_displayable_plan *displayable);

/* pfnOpenHeapAndResource 的纹理分支：在打开的堆（借来的分配）上按共享打开计划
 * 记下的布局路线建图像。plan 由 d3d12_shared_rules.h 的 d3d12_shared_open_plan
 * 还原：来源是描述块（D3D12 建的纹理）时按描述块记的修饰符与行距；来源只有
 * 56 字节头部（D3D 用户态驱动建的共享面）时按头部。
 *
 * 布局路线到建图像参数：显式线性行距（EXPLICIT_MODIFIER、线性、计划行距）、
 * 隐式线性（EXPLICIT_MODIFIER、线性、行距 0）、AFBC 0x51（DISPLAYABLE_AFBC）、
 * 描述块携带的其它修饰符（EXPLICIT_MODIFIER，只含该修饰符的列表）、视频线性
 * （VIDEO_LINEAR，行距、平面数与色度起点按计划，不按公式重算）。
 *
 * 建成之后核：后端再按同一组参数查询一次的修饰符等于计划的修饰符、图像大小不
 * 超过分配大小；子资源 0 的 mip 0 行距按布局类别换到描述块口径（u-interleaved
 * 的内部 tile 行距除以一块的元素行数）后等于计划的行距；只有头部的来源另要求
 * 后端交回的"布局与两个前端共用的布局函数逐项相同"为真，否则拒绝并写第一处
 * 不同。
 *
 * 资源标志按计划（只有头部的来源带 SIMULTANEOUS_ACCESS）；对象记"打开的纹理"
 * 与来源，GPU 地址等于堆地址（偏移固定 0），大小取计划与查询交回的大小中较大
 * 者。对象由本入口填好并挂到堆的资源链上（运行时的拆除路径由此找到它）。
 *
 * 一切拒绝返回 E_OUTOFMEMORY，写对象（分配与内核资源句柄）、字段与取值，同一
 * 原因只写第一次。失败时刚建的图像先拆掉、对象保持为零值，调用方按相反次序
 * 拆掉刚打开的堆。 */
HRESULT
d3d12_texture_open(struct d3d12_device *dev, struct d3d12_heap *heap,
                   const struct d3d12_shared_open_plan *plan,
                   D3DKMT_HANDLE h_km_resource,
                   struct d3d12_resource *resource);

/* 纹理描述的三组只校验、不建的核对：描述本身（d3d12_texture_rules_desc_valid）、
 * 采样数与质量档（按格式能力的采样数掩码）、行主序布局。不合格时写一行原因
 * （类型、字段、取值与原因，每种原因只写第一次）并回对应的 HRESULT；都合格时回
 * S_OK。d3d12_texture_create_at 与可显示资源的建立共用这一份：可显示资源在建
 * 内核分配之前先运行它，不合格的描述不建分配。 */
HRESULT
d3d12_texture_desc_check(struct d3d12_device *dev,
                         const D3D12DDIARG_CREATERESOURCE_0109 *desc);

/* pfnDestroyHeapAndResource 的纹理分支。放 PanVK 图像并写一行关键行；对象没有
 * 建出时不动作。显存归堆，不在本入口释放。 */
void
d3d12_texture_destroy(struct d3d12_device *dev,
                      struct d3d12_resource *resource);

/* pfnCheckResourceAllocationInfo 的纹理分支，由资源模块在描述非空、不是缓冲时
 * 分派。按布局模块的规则合成分配信息（模块文档 textures/layouts/ 的"对齐与分配
 * 信息"）：这一描述可能落到的每种放置方式各按对应掩码查询一次后端，
 * 取最大者按对齐向上取整；对齐按运行时的 AlignmentRestriction 与 mip 0 的字节数
 * 回答。答不出时把 ResourceDataSize 写成 UINT64_MAX 并写一行原因（对象、字段与
 * 取值）；输出指针为空时写原因、不写输出。 */
void
d3d12_texture_check_allocation_info(
   struct d3d12_device *dev,
   const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   UINT32 alignment_restriction,
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info);

/* pfnCheckExistingResourceAllocationInfo 的纹理分支。按建立时记下的布局、分配
 * 大小与对齐回答，与建立时核对过的偏移一致；没建出时 ResourceDataSize 写
 * UINT64_MAX 并写一行原因。 */
void
d3d12_texture_check_existing_allocation_info(
   struct d3d12_device *dev, const struct d3d12_resource *resource,
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info);

/* pfnCheckSubresourceInfo 的纹理分支。把子资源下标拆成平面、mip 与层，经后端查
 * 该子资源的布局：线性布局写偏移、行距与片距，u-interleaved 与 AFBC 只写偏移、
 * 两个步长写 0。下标越界、后端缺席或查询失败时输出全 0 并写一行原因（对象、下标
 * 与个数）。 */
void
d3d12_texture_check_subresource_info(struct d3d12_device *dev,
                                     const struct d3d12_resource *resource,
                                     UINT subresource,
                                     D3D12DDI_SUBRESOURCE_INFO *info);

/* 一个子资源的 AFBC 头部区间的只读查询（模块文档 textures/placed-aliasing/）。
 * 成功时 *out_offset 是头部起点相对图像起点的偏移，*out_size 是字节数：区间从
 * 子资源的起点到一个仍小于子资源大小的载荷起点，三维按第一个 Z 片
 * （image-interop/ 的"子资源的口径"）。返回真表示头部区间可用；返回假表示
 * 这个子资源没有可用的头部——布局不是 AFBC、对象没建出、下标在子资源个数之外、
 * 后端缺席、后端查询失败或交回的区间不合上面的口径，此时两个输出不写。调用方
 * 把偏移加上资源的 GPU 地址即得地址。区间用于把头部写成全零的纯色编码，或在
 * 读写之前确认别名内存里没有旧头部。 */
bool
d3d12_texture_afbc_header_range(struct d3d12_device *dev,
                                const struct d3d12_resource *resource,
                                UINT subresource, uint64_t *out_offset,
                                uint64_t *out_size);

/* 一个子资源的 AFBC 头部段数与片距。三维纹理的每个 Z 片各有一段头部，首段就是
 * d3d12_texture_afbc_header_range 的区间；成功时 *out_count 是这一 mip 的深度，
 * *out_stride 是后端子资源信息的 depth_pitch。二维纹理与数组返回段数 1、片距 0。
 *
 * 返回假表示首段区间不可用、三维的最后一段越过子资源、输出指针为空、对象没建出、
 * 布局不是 AFBC、下标越界、后端缺席或查询失败，此时两个输出不写。调用方逐段把
 * 首段偏移加片距，可得到每个 Z 片的头部区间。 */
bool
d3d12_texture_afbc_header_slices(struct d3d12_device *dev,
                                 const struct d3d12_resource *resource,
                                 UINT subresource, unsigned *out_count,
                                 uint64_t *out_stride);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_TEXTURE_H */
