/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 纹理对象的视图缓存（模块文档 rk3588gpu-win/docs/d3d12/textures/texture-views/ 的
 * "视图缓存"）。
 *
 * 每个纹理对象内嵌一张视图表：SRV、UAV、RTV、DSV 的入口按视图参数
 * （struct d3d12_texture_view_params，d3d12_texture_view_rules.h）查表，命中时
 * 直接交出缓存的 PanVK 视图与两份 32 字节硬件描述；没有时经设备后端表的
 * image_view_create 建出、插入表里再交出。键逐项比较，含 SRV 的最小 LOD（它
 * 写在纹理描述的 Minimum LOD 里，最小 LOD 不同就是不同的视图）。表由一把
 * SRWLOCK 保护，同一纹理上的视图建立与销毁因此串行：两个线程同时第一次取同一
 * 个视图时只建一个。
 *
 * 表的所有权跟随纹理对象：纹理建立成功之后初始化，销毁时在拆图像之前拆全部
 * 视图（视图描述指向图像的平面，图像拆掉之后视图不可再用）。建立失败不插入、
 * 不留对象：后端失败时不写表；表扩容失败时把刚建出的视图拆掉再回。
 *
 * 本文件另有三项设备核心表入口：渲染目标视图与深度模板视图（"渲染目标视图
 * 与深度模板视图的记录"一节），以及采样器反馈的无序访问视图（"采样器反馈的
 * 无序访问视图"一节）。RTV、DSV 两项用同一张视图表取视图，把视图句柄、D3D12
 * 的格式、mip、层范围、平面、只读标志与所属资源对象、该 mip 的宽高写成 56
 * 字节的 struct d3d12_texture_target_record；这两类描述符堆只在 CPU 侧使用，
 * 记录不进 GPU 内存。命令一侧经 d3d12_texture_target_record_read 由 CPU 句柄
 * 读回整份载荷。采样器反馈的视图按纹理 UAV 的写法把 PanVK 的存储描述与视图
 * 参数写进 CBV/SRV/UAV 堆。
 *
 * 表只在本模块与纹理对象之间传递，不对外分配：条目数组在取视图时按需扩容，
 * 销毁纹理时释放。字段对模块外不透明，其他模块只管取视图与读返回的结构。
 *
 * 文档：D12-TEX-TVIEW
 */

#ifndef D3D12_TEXTURE_VIEW_H
#define D3D12_TEXTURE_VIEW_H

#include "d3d12_adapter.h"
#include "d3d12_device.h"
#include "d3d12_texture_view_rules.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_resource;

/* 缓存的一个视图：键、PanVK 视图句柄与两份硬件描述。键是建视图时那一组视图
 * 参数；descs 是后端建视图时交回的字节，本模块不重算、不改写；view 是不透明
 * 指针（VkImageView）。取视图时整个结构复制给调用方，其中 params 换成这次调用
 * 给的键（与缓存的键逐项相等）；描述里的数据地址仍指向视图自己的描述表，视图在描述被使用期间必须存活。 */
struct d3d12_texture_view {
   struct d3d12_texture_view_params params;
   struct d3d12_image_view_descs descs;
   void *view;
};

/* 渲染目标视图与深度模板视图写在描述符记录里的 56 字节载荷（记录的第 0～55
 * 字节，记录的第 56～63 字节是所属堆的地址，由建堆写入）。这两类堆只在 CPU
 * 侧使用，没有着色器可见的 GPU 内存，因此第 0～31 字节不是硬件描述符，而是
 * 下面这个结构；第 48～55 字节留作以后扩展，写 0。
 *
 * 载荷让命令一侧只看 CPU 句柄就能取回视图与所属资源：视图句柄交给 PanVK 的
 * 绑定路径，格式、mip 与层范围、平面与只读标志是 D3D12 侧的语义；resource 是
 * 所属资源对象（d3d12_resource.h 的 struct d3d12_resource）的地址，width 与
 * height 是该 mip 的宽与高（mip 0 的虚拟尺寸逐级减半，最少 1）——清除、丢弃、
 * 解析、屏障与渲染区域都要由 CPU 句柄找回资源与尺寸，前端不读 PanVK 视图的
 * 字段（panvk_d3d12.h 的全局规则）。这些字段与视图缓存的键同值，因此同一记录
 * 的载荷与缓存条目一致。
 *
 * view 与 resource 按 64 位存放：记录是固定的二进制布局，与指针宽度无关；写
 * 入方把两个指针按 64 位转存。mip 是 RTV、DSV 的单级 MipSlice；base_layer 与
 * layer_count 是层的起点与个数（一维与二维的数组层、立方的面、三维的 z 片）；
 * plane 是二维视图的 PlaneSlice，其余维度为 0；flags 是 DSV 的只读标志原值，
 * RTV 为 0。 */
struct d3d12_texture_target_record {
   uint64_t view;
   uint32_t format;
   uint32_t mip;
   uint32_t base_layer;
   uint32_t layer_count;
   uint32_t plane;
   uint32_t flags;
   uint64_t resource;
   uint32_t width;
   uint32_t height;
   uint8_t reserved[8];
};

/* 载荷的字节数与字段的字节偏移。56 与描述的写入长度相同。 */
#define D3D12_TEXTURE_TARGET_RECORD_BYTES 56u
#define D3D12_TEXTURE_TARGET_AUX_BYTES 8u

_Static_assert(sizeof(struct d3d12_texture_target_record) ==
                  D3D12_TEXTURE_TARGET_RECORD_BYTES,
               "the target view payload is 56 bytes");
_Static_assert(offsetof(struct d3d12_texture_target_record, view) == 0,
               "the view handle starts the payload");
_Static_assert(offsetof(struct d3d12_texture_target_record, format) == 8,
               "the format follows the view handle");
_Static_assert(offsetof(struct d3d12_texture_target_record, mip) == 12,
               "the mip follows the format");
_Static_assert(offsetof(struct d3d12_texture_target_record, base_layer) == 16,
               "the first layer follows the mip");
_Static_assert(offsetof(struct d3d12_texture_target_record, layer_count) == 20,
               "the layer count follows the first layer");
_Static_assert(offsetof(struct d3d12_texture_target_record, plane) == 24,
               "the plane follows the layer count");
_Static_assert(offsetof(struct d3d12_texture_target_record, flags) == 28,
               "the flags follow the plane");
_Static_assert(offsetof(struct d3d12_texture_target_record, resource) == 32,
               "the resource address follows the flags");
_Static_assert(offsetof(struct d3d12_texture_target_record, width) == 40,
               "the mip width follows the resource address");
_Static_assert(offsetof(struct d3d12_texture_target_record, height) == 44,
               "the mip height follows the mip width");
_Static_assert(offsetof(struct d3d12_texture_target_record, reserved) == 48,
               "the reserved bytes follow the mip height");
_Static_assert(D3D12_TEXTURE_TARGET_AUX_BYTES == 8u,
               "the target view payload reserves 8 bytes");

/* 纹理对象内嵌的视图表：锁、条目数组与所属资源对象的地址。
 *
 * owner 是资源对象（键里的 resource）的地址，image 是这张纹理的图像句柄。取
 * 视图时核对这两个指针，键指向别的资源或另一张图像时写原因、不建视图：一张
 * 纹理的视图表只装它自己的视图。 */
struct d3d12_texture_view_table {
   SRWLOCK lock;
   struct d3d12_texture_view *entries;
   unsigned count;
   unsigned capacity;
   const void *owner;
   void *image;
};

/* 初始化一张视图表：清零、初始化锁、记下所属资源与图像。在纹理建立成功、
 * 对象字段填好之后调用一次；重复调用会丢掉已有的条目，调用方不得这样做。 */
void
d3d12_texture_view_table_init(struct d3d12_texture_view_table *table,
                              const void *owner, void *image);

/* 拆掉表里的全部视图并释放条目数组，然后把表清零。dev 为空或后端表没有
 * image_view_destroy 时写一行原因、视图不拆（这种构建里视图也无法创建来）。
 * 必须在拆图像之前调用。 */
void
d3d12_texture_view_table_destroy(struct d3d12_device *dev,
                                 struct d3d12_texture_view_table *table);

/* 取一个视图。先按 key 查表：命中时把缓存的条目复制进 *out、把 *out 的 params
 * 换成这次给的 key 并回真，不调后端，image_params 不被读取。没有时经后端表的
 * image_view_create 用 image_params 建出：成功则插入表里，复制进 *out 并回真；
 * 后端失败或表扩容失败时回假，*out 写零（view 为空、描述全零），表里没有新条目
 * （扩容失败时刚建出的视图已拆掉）。
 *
 * 参数为空、键的资源或图像不是这张纹理的、后端表没有 image_view_create 时写
 * 一行原因（对象、字段与取值）并回假。
 *
 * 同一张表上的调用由表里的锁串行：两个线程同时第一次取同一个视图时只建一个，
 * 后到的线程读到前一个插入的条目。 */
bool
d3d12_texture_view_get(struct d3d12_device *dev,
                       struct d3d12_texture_view_table *table,
                       const struct d3d12_texture_view_params *key,
                       const struct d3d12_image_view_params *image_params,
                       struct d3d12_texture_view *out);

/* 表里当前的视图个数（在锁内读）。table 为空时返回 0。 */
unsigned
d3d12_texture_view_count(struct d3d12_texture_view_table *table);

/* 把一组视图参数（缓存的键）与它的资源换成 PanVK 一侧的建视图参数
 * （d3d12_device.h 的 struct d3d12_image_view_params）。SRV、UAV 的入口与
 * 缓存的取视图与 RTV、DSV 的入口都经这一处换算，不各写一份：两处换算不一致
 * 时，缓存会把错的视图挂在正确的键下。
 *
 * 换算按视图类别 × 维度查（参考 vkd3d-proton 的四个建视图入口）：
 *   - VkImageViewType 与层范围：一维、二维按层数分单层与数组；三维的 SRV、UAV
 *     建三维视图、层范围为 0 与 1，UAV 的 z 片范围另交给存储描述；三维 RTV 建
 *     二维数组视图、层取 z 片；立方的 SRV 分单个立方与立方数组，RTV、DSV 的
 *     立方按面范围建二维或二维数组视图；
 *   - 视图格式换成 pipe 格式（深度模板资源用资源格式的深度代表）；
 *   - aspect 位由视图格式决定（模板视图格式看模板，两平面格式按平面切片取）；
 *   - SRV 的分量映射取视图格式固有的重排（模板值在 G、B8G8R8X8 的 A 为 1）与
 *     应用映射的合成；UAV、RTV、DSV 的分量映射为恒等；
 *   - 视图用途按类别给一位：SRV 采样、UAV 存储、RTV 颜色附件、DSV 深度模板
 *     附件；
 *   - SRV 的最小 LOD 由键里的 24.8 定点值换回浮点（按资源 mip 号计），详细开关
 *     打开时写一行"Minimum LOD <视图空间值> written as <定点值>"。
 * mip 范围原样传下去。
 *
 * 收下回真并写 *out。key 或 resource 为空、key 指向别的资源、资源没有建出、
 * 视图格式换不出 pipe 格式、维度或分量映射不合法时回假：*out 写成零值，
 * 并写一行原因（对象、字段与取值），同一原因只写第一次。 */
bool
d3d12_texture_view_image_params(const struct d3d12_texture_view_params *key,
                                const struct d3d12_resource *resource,
                                struct d3d12_image_view_params *out);

/* 两个设备核心表项：pfnCreateRenderTargetView（_0002）与
 * pfnCreateDepthStencilView。入口没有返回值，不调用 pfnSetErrorCb。
 *
 * 流程：核对设备、描述与目的句柄；目的句柄须属于 RTV 或 DSV 堆；描述的资源
 * 为空时把记录写成 56 字节全零；资源没有建出、是缓冲或不是纹理时写一行原因并
 * 写空；再用 d3d12_texture_view_rules.h 的 _rtv_params 或 _dsv_params 核对并换算
 * 视图参数，经 d3d12_texture_view_image_params 换算建视图参数，经
 * d3d12_texture_view_get 取视图（没有时建立并缓存），最后把
 * struct d3d12_texture_target_record 经 d3d12_descriptor_write 写进记录。
 *
 * 缓冲的 RTV 不由本模块处理：D3D12 的缓冲 RTV 按元素窗口绑定，归渲染目标的
 * 绑定模块；本入口写原因、写空，不建视图。DSV 没有缓冲维度。
 *
 * 拒绝时写出对象、字段与取值，同一原因只写第一次。目的句柄不在对应类型的堆里
 * 时只写原因，不改记录（句柄指向别的堆，写下去会破坏那条记录）。 */
void APIENTRY
d3d12_render_target_view_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 *desc,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dest);

void APIENTRY
d3d12_depth_stencil_view_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW *desc,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dest);

/* 采样器反馈的无序访问视图：pfnCreateSamplerFeedbackUnorderedAccessView（_0075
 * 版，返回 VOID；设备核心表的第 117 项）。
 *
 * 目的描述符写成反馈图 R32G32_UINT 图像的存储描述：格式 R32G32_UINT、mip 0、
 * 层从 0 起，层数取反馈图的 DepthOrArraySize（一层建二维视图，多层建二维数组
 * 视图）。配对资源只用于判空：为空时按规范写空 UAV 描述符，着色器的写入没有
 * 效果（SamplerFeedback.md 的"Null feedback map binding is permitted"）。
 * hDrvFeedbackResource 不是反馈图时写一行原因并写空描述符。
 *
 * 视图经 d3d12_texture_view_get 取（没有时建立并缓存），描述与视图参数按纹理
 * UAV 的写法写入，命令一侧按视图参数清除与拷贝。入口没有返回值，不调用
 * pfnSetErrorCb；目的句柄不在 CBV/SRV/UAV 堆里时只写原因，不改记录。 */
void APIENTRY
d3d12_sampler_feedback_unordered_access_view_create(
   D3D12DDI_HDEVICE hDevice,
   D3D12DDI_HRESOURCE hDrvTargetedResource,
   D3D12DDI_HRESOURCE hDrvFeedbackResource,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dest);

/* 由 CPU 句柄读一条渲染目标视图或深度模板视图的 56 字节载荷。句柄先经
 * d3d12_descriptor_heap_from_cpu_handle 按 type 类型核对（在该堆的记录区内、
 * 与记录起点相差 64 的整数倍），再整份复制进 *out。渲染目标的绑定入口用它把
 * RTV、DSV 的记录复制进命令列表的绑定快照。
 *
 * out 为空、句柄为 0 或句柄不在 type 类型的堆里时回假，*out 不写；不写日志：
 * 调用方写原因。 */
bool
d3d12_texture_target_record_read(D3D12DDI_CPU_DESCRIPTOR_HANDLE handle,
                                 D3D12DDI_DESCRIPTOR_HEAP_TYPE type,
                                 struct d3d12_texture_target_record *out);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_TEXTURE_VIEW_H */
