/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DXGI 格式到 pipe 格式、资源格式、格式族与平面数（模块文档
 * rk3588gpu-win/docs/d3d12/textures/formats/）。
 *
 * 全部函数查同一张以 DXGI 取值为下标的表（d3d12_format.c），表覆盖 SDK 头文件
 * dxgiformat.h 里的全部取值。没有对应的 pipe 格式时，d3d12_format_to_pipe 返回
 * PIPE_FORMAT_NONE，d3d12_format_element_bytes 返回 0。名字含 TYPELESS 的取值
 * 是无类型格式，同样返回这两项。
 *
 * 建资源与查子资源用另外三个函数：d3d12_format_resource_pipe 回答资源用的
 * pipe 格式（无类型格式与深度格式在资源上有代表），d3d12_format_family
 * 回答可互转格式族，d3d12_format_plane_count 回答平面数。图形管线状态的渲染
 * 目标与深度模板格式只经 d3d12_format_rtv_pipe 与 d3d12_format_dsv 两个函数换算：
 * 建管线状态时的校验、着色器编译与绘制三处用同一个结果。pipe 格式到 VkFormat
 * 一步在后端（d3d12_panvk_backend.h 的 d3d12_panvk_vk_format）。
 *
 * 函数不分配内存，不写日志，不加锁。
 *
 * 文档：D12-TEX-FMT
 */

#ifndef D3D12_FORMAT_H
#define D3D12_FORMAT_H

#include "d3d12_adapter.h"

#include <stdbool.h>

#include "util/format/u_formats.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 把 DXGI 格式换成 pipe 格式。format 可以是 dxgiformat.h 里的任一取值，
 * 也可以是表外的数。没有对应项时返回 PIPE_FORMAT_NONE。 */
enum pipe_format
d3d12_format_to_pipe(DXGI_FORMAT format);

/* 一个块的字节数。压缩格式返回一个压缩块的字节数。没有对应的 pipe 格式，
 * 或该格式的块位数为 0 时，返回 0。 */
unsigned
d3d12_format_element_bytes(DXGI_FORMAT format);

/* 顶点取数格式：输入装配从顶点缓冲读一个元素用的 pipe 格式。允许表（实现里的
 * d3d12_format_vertex_table，微软格式支持表 Input Assembler Vertex Buffer 一行的
 * 47 个取值）以外的取值回答 PIPE_FORMAT_NONE，含表外的数与 DXGI_FORMAT_UNKNOWN；
 * B8G8R8X8_UNORM 回答 PIPE_FORMAT_B8G8R8_UNORM（理由见实现）；其余取值与
 * d3d12_format_to_pipe 相同。元素字节数不随这一换算变化，仍按
 * d3d12_format_element_bytes。能力回答（VERTEX_BUFFER 位）与建管线时读取元素的
 * 判定都经本函数取取数格式，两处同源。 */
enum pipe_format
d3d12_format_vertex_pipe(DXGI_FORMAT format);

/* 建资源使用的 pipe 格式。无类型格式回答族内代表；R32_TYPELESS 与
 * R16_TYPELESS 随 depth_stencil 在颜色代表与深度代表之间切换，R24G8_TYPELESS
 * 与 R32G8X24_TYPELESS 两族只有深度代表；四个深度 DXGI 格式仅当
 * depth_stencil 为真时回答深度 pipe 格式，否则没有资源格式。其余取值与
 * d3d12_format_to_pipe 相同。 */
enum pipe_format
d3d12_format_resource_pipe(DXGI_FORMAT format, bool depth_stencil);

/* 渲染目标格式（管线状态的 RTVFormats）的 pipe 格式：与不带深度模板标志的
 * d3d12_format_resource_pipe 相同，无类型格式回答族内代表（vkd3d-proton 对无类型
 * 的渲染目标格式同样取族内代表的 VkFormat）。返回 PIPE_FORMAT_NONE 的格式不能作
 * 颜色附件；listed 非空时写出格式在不在表内：在表内而不能作颜色附件的格式（例如
 * 深度格式、BC1_UNORM）按 vkd3d-proton 当作空附件，不在表内的才是参数错误。
 * DXGI_FORMAT_UNKNOWN 返回 NONE、listed 为假。 */
enum pipe_format
d3d12_format_rtv_pipe(DXGI_FORMAT format, bool *listed);

/* 一个格式作深度模板目标时的回答。pipe 是附件的 pipe 格式；depth 与 stencil 是
 * 这一格式能作哪两个面（两平面格式的只开深度或只开模板的视图格式只有一面）；
 * depth_bias_unit 是 D3D12 的 DepthBias 的单位（最小可表示深度差：D16 是
 * 1/65535，D24 是 1/16777215，浮点深度与没有深度面时为 0）。 */
struct d3d12_format_dsv_info {
   enum pipe_format pipe;
   bool depth;
   bool stencil;
   float depth_bias_unit;
};

/* 管线状态的 DSVFormat 换成深度模板附件。可作深度模板目标的取值按
 * vkd3d-proton 的 vkd3d_depth_stencil_formats：四个深度 DXGI 格式、四族的无类型
 * 母格式、只开深度或只开模板的四个视图格式，以及 R32_FLOAT 与 R16_UNORM。其余
 * 在表内的格式回答 pipe 为 NONE、两面都为假（调用方按没有深度模板附件处理）。
 * DXGI_FORMAT_UNKNOWN 同样回答 NONE。返回假表示格式不在表内（参数错误），out 照样
 * 写成 NONE。out 不得为空。 */
bool
d3d12_format_dsv(DXGI_FORMAT format, struct d3d12_format_dsv_info *out);

/* 可互转格式族号。族内的格式位布局相同，视图与拷贝可以把资源当作族内
 * 另一成员解释。NONE 表示不属于任何族，只能按自身解释。 */
enum d3d12_format_family_id {
   D3D12_FORMAT_FAMILY_NONE = 0,
   D3D12_FORMAT_FAMILY_R32G32B32A32,
   D3D12_FORMAT_FAMILY_R32G32B32,
   D3D12_FORMAT_FAMILY_R16G16B16A16,
   D3D12_FORMAT_FAMILY_R32G32,
   D3D12_FORMAT_FAMILY_R32G8X24,
   D3D12_FORMAT_FAMILY_R10G10B10A2,
   D3D12_FORMAT_FAMILY_R8G8B8A8,
   D3D12_FORMAT_FAMILY_R16G16,
   D3D12_FORMAT_FAMILY_R32,
   D3D12_FORMAT_FAMILY_R24G8,
   D3D12_FORMAT_FAMILY_R8G8,
   D3D12_FORMAT_FAMILY_R16,
   D3D12_FORMAT_FAMILY_R8,
   D3D12_FORMAT_FAMILY_BC1,
   D3D12_FORMAT_FAMILY_BC2,
   D3D12_FORMAT_FAMILY_BC3,
   D3D12_FORMAT_FAMILY_BC4,
   D3D12_FORMAT_FAMILY_BC5,
   D3D12_FORMAT_FAMILY_BC6H,
   D3D12_FORMAT_FAMILY_BC7,
   D3D12_FORMAT_FAMILY_B8G8R8A8,
   D3D12_FORMAT_FAMILY_B8G8R8X8,
};

/* 一次格式族查询的答案。members 指向表内常量数组，寿命与进程相同，
 * 调用方不释放。id 为 NONE 时 members 为空、member_count 为 0。 */
struct d3d12_format_family_info {
   enum d3d12_format_family_id id;
   const DXGI_FORMAT *members;
   unsigned member_count;
};

/* 回答 format 所在的格式族与族内成员。成员按无类型母格式在前的顺序排列。
 * 不属于任何族时 id 为 D3D12_FORMAT_FAMILY_NONE。out 为空时不写。 */
void
d3d12_format_family(DXGI_FORMAT format, struct d3d12_format_family_info *out);

/* 无类型母格式：可以建资源、不能直接作视图，视图取族内有类型的成员。共 22 个：
 * 18 个颜色与块压缩族的母格式与 R32G8X24、R32、R24G8、R16 四个深度模板族的母
 * 格式。vkd3d-proton 把同一类别记在格式表里（libs/vkd3d/utils.c 的
 * VKD3D_FORMAT_TYPE_TYPELESS），只是没有给 B8G8R8X8_TYPELESS 这一标志。
 * 只开深度或只开模板的四个视图格式（R32_FLOAT_X8X24_TYPELESS 等）名字含
 * TYPELESS，但不是母格式，回答假。表外的数回答假。 */
bool
d3d12_format_typeless(DXGI_FORMAT format);

/* 视图格式固定看的平面：两平面资源上只开一个分量的视图格式由格式本身决定平面。
 * 两个模板视图格式（X24_TYPELESS_G8_UINT、X32_TYPELESS_G8X24_UINT）看模板平面，
 * 返回 1；两个只看深度的视图格式（R24_UNORM_X8_TYPELESS、R32_FLOAT_X8X24_TYPELESS）
 * 看深度平面，返回 0。其余格式不由格式本身决定平面，返回 -1。按格式表的平面数与
 * 深度模板目标的面（dsv_aspects）回答：平面数为 2 而只有一个面的四个取值。平面号
 * 与 D3D12 一致：平面 0 是深度、平面 1 是模板。vkd3d-proton 同样在格式表里给这
 * 四个格式记单个 aspect
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/utils.c:158-171]。两个两平面视频格式的
 * 两个平面由视图格式决定，回答在 d3d12_format_video_plane，不在这里。表外的数
 * 回答 -1。 */
int
d3d12_format_view_plane(DXGI_FORMAT format);

/* 视频格式：公共层 VideoFormat.h 的 vfmtGetInfo 收的四种（NV12、P010、YUY2、
 * AYUV）。纹理走视频路线（显式线性，布局按公共层的公式），两平面与单平面打包
 * 的都算。 */
bool
d3d12_format_is_video(DXGI_FORMAT format);

/* 两平面视频格式：NV12 与 P010。其余平面视频格式（P016、420_OPAQUE、NV11、
 * P208、V208、V408）本驱动不产出也不收，回答假。 */
bool
d3d12_format_is_video_planar(DXGI_FORMAT format);

/* 两平面视频格式的资源上，一个视图格式读哪个平面：按公共层 VideoFormat.h 的
 * vfmtFindView（NV12 的 R8 视图读平面 0、R8G8 视图读平面 1；P010 的 R16 视图读
 * 平面 0、R16G16 与 R32_UINT 视图读平面 1）。不是两平面视频格式的资源、视图
 * 格式不在表里（例如 NV12 资源上的 R16_UNORM）时返回 -1。 */
int
d3d12_format_video_plane(DXGI_FORMAT format, DXGI_FORMAT view);

/* 资源的平面数。两平面视频格式（NV12、P010）与两个带模板的深度格式（R24G8 与
 * R32G8X24 两族）为 2；其余六个平面视频格式（P016、420_OPAQUE、NV11、P208、
 * V208、V408）本驱动不支持，为 0；其余为 1。表外的数回答 1。 */
unsigned
d3d12_format_plane_count(DXGI_FORMAT format);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_FORMAT_H */
