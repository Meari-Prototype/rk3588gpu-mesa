/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频纹理建出的布局（模块文档 rk3588gpu-win/docs/video/d3d12-video/resources/）。
 *
 * 四种视频格式（NV12、P010、YUY2、AYUV）的纹理建成 PanVK 的线性图像，两平面的
 * 是两平面图像、YUY2 与 AYUV 是单平面图像；层内各平面的偏移、共用行距、层距与
 * 总大小都由公共层的布局定（VideoFormatLayout.h 的 vfmtComputeD3d12Layout）。这份布局
 * 在建立时算一次、记进纹理对象，建成之后按它核对 PanVK 交回的子资源布局，之后
 * 供解码、编码与视频处理的模块按地址取参考帧与输出面。布局只有一份：本头与
 * d3d12_layout_rules_video_params 都调同一个函数，不另写行距、平面偏移与对齐。
 *
 * 本头不引 PanVK 的头；资源对象只读，不加锁（纹理建成之后布局不再改）。
 *
 * 文档：VID-D12V-RES
 */

#ifndef D3D12_VIDEO_RES_H
#define D3D12_VIDEO_RES_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_resource;
struct d3d12_device;

/* 视频纹理的三种种类：普通纹理（解码输出、视频处理的输入输出等）、解码的只供
 * 参考资源、编码的只供参考资源（重建帧）。三种的平面排法相同，编码只供参考资源
 * 的每层另留重建帧区（recon_slice_bytes）。解码只供参考资源的布局与普通纹理
 * 相同；三种都由建立入口按描述里的标志定，见 d3d12_texture.c。 */
#define D3D12_VIDEO_RES_KIND_PLAIN 0u
#define D3D12_VIDEO_RES_KIND_DECODE_REF 1u
#define D3D12_VIDEO_RES_KIND_ENCODE_REF 2u

/* 一张视频纹理建出时的布局。width 与 height 是资源的宽高（应用给的，不是对齐
 * 高度），aligned_height 是布局用的对齐高度；plane_offset 是层内各平面的起点
 * （单平面打包格式的 plane_offset[1] 是 0，没有第二个平面）；
 * array_stride 是层距（单层为 0）；total_size 是整份分配需要的字节数；
 * recon_slice_bytes 只对编码的只供参考资源非 0。
 *
 * 编码只供参考资源的层大小是"公共层的层大小"与 recon_slice_bytes 的较大者，层距
 * 与总大小由层大小定：单层层距为 0、总大小就是层大小，多层时层距取层大小、总
 * 大小是层大小乘层数。其余两种的层大小就是公共层的层大小。 */
struct d3d12_video_res_layout {
   DXGI_FORMAT format;
   uint32_t width;
   uint32_t height;
   uint32_t layers;
   unsigned kind;
   uint64_t row_pitch;
   uint32_t aligned_height;
   uint64_t plane_offset[2];
   uint64_t slice_size;
   uint64_t array_stride;
   uint64_t total_size;
   uint64_t recon_slice_bytes;
};

/* 一层的字节数：公共层的层大小与重建帧区取大者（普通纹理与解码只供参考资源的
 * 重建帧区是 0）。建立入口与 d3d12_layout_rules_video_params 共用这一个公式，
 * 交给 PanVK 的层距与分配大小因此与记下的布局一致。 */
static inline uint64_t
d3d12_video_res_layer_bytes(uint64_t slice_size, uint64_t recon_slice_bytes)
{
   return recon_slice_bytes > slice_size ? recon_slice_bytes : slice_size;
}

/* 纹理对象记下的那一份：只存由布局算出、资源描述里没有的量。格式、宽高与层数取
 * 资源描述（d3d12_video_res_layout_get 按它填满上面的结构），不另存一份：资源对象
 * 的内存是运行时按 d3d12_resource_private_size 取的私有内存，单测按 512 字节核对
 * 这个上限（d3d12_resource_test.c 的 d3d12_resource_private_size() <=
 * sizeof(resource_mem)），存满一份会把对象顶出上限。 */
struct d3d12_video_res_cache {
   uint64_t row_pitch;
   uint32_t aligned_height;
   unsigned kind; /* D3D12_VIDEO_RES_KIND_*；0 表示不是视频纹理 */
   uint64_t plane_offset[2];
   uint64_t slice_size;
   uint64_t array_stride;
   uint64_t total_size;
   uint64_t recon_slice_bytes;
};

/* 按公共层的布局填一份布局：格式须是视频格式（NV12、P010、YUY2、AYUV），否则
 * 不写输出并回假。layers 是数组层数（二维的 DepthOrArraySize）。kind 是
 * D3D12_VIDEO_RES_KIND_*：编码只供参考资源另按编码库的布局函数求重建帧字节数，
 * 库拒绝这个宽高时（尺寸界、行距）不写输出并回假，调用方按库的原因码写拒绝行。 */
bool
d3d12_video_res_layout_fill(DXGI_FORMAT format, uint32_t width, uint32_t height,
                            uint32_t layers, unsigned kind,
                            struct d3d12_video_res_layout *out);

/* 按别人记下的行距与色度起点填一份布局：打开的共享视频纹理照创建方的布局建图像
 * （创建方可以是 D3D 用户态驱动，行距与本进程的布局函数算出的不同），解码、编码
 * 与视频处理取的布局也必须是这一份，不能重算。种类是普通视频纹理（共享资源不带
 * 只供参考的标志）。total_size 是整幅大小；单层时层大小取它、层距为 0，多层时
 * 层大小与层距取 slice_pitch。两平面格式的对齐高度取色度起点前的整行数。
 * 格式不是视频格式、行距为 0、色度起点落在亮度的有效行里、色度或亮度越出层、
 * 多层却没有层距时不写输出并回假。 */
bool
d3d12_video_res_layout_recorded(DXGI_FORMAT format, uint32_t width,
                                uint32_t height, uint32_t layers,
                                uint64_t row_pitch, uint64_t plane1_offset,
                                uint64_t slice_pitch, uint64_t total_size,
                                struct d3d12_video_res_layout *out);

/* 把一份布局的派生量记进纹理对象的那一份。 */
void
d3d12_video_res_cache_set(struct d3d12_video_res_cache *cache,
                          const struct d3d12_video_res_layout *layout);

/* 种类的名字（plain、decode-ref、encode-ref），供布局行与拒绝行写出。表外的取值
 * 回 "unknown"。 */
const char *
d3d12_video_res_kind_name(unsigned kind);

/* 一张建出的纹理记下的视频布局。不是视频格式的纹理、没建出的对象与空指针都
 * 回假，输出不写。 */
bool
d3d12_video_res_layout_get(const struct d3d12_resource *resource,
                           struct d3d12_video_res_layout *out);

/* 资源的 32 位视频地址：堆的映射加资源在堆里的偏移。视频单元只认 4 GiB 以下的
 * 地址；堆的映射经 d3d12_heap_video_va32 第一次被要时建立。缓冲与纹理都收；
 * 提交资源的偏移是 0。
 *
 * dev 或 resource 为空、输出指针为空、资源没有建出、资源所在的堆没有分配（堆
 * 为空或堆的分配还没建）时写一行原因并返回 E_INVALIDARG；堆的映射失败回它的
 * HRESULT；地址加偏移超过 32 位（0xFFFFFFFF）时返回 E_INVALIDARG，一行写出两边的
 * 值（开发板上 32 位范围映射自选起点，这一拦截下界外的组合）。 */
HRESULT
d3d12_video_res_va32(struct d3d12_device *dev,
                     const struct d3d12_resource *resource, uint64_t *out_va);

/* 建立视频内部 NV12 等 2D 纹理（按提交纹理路径建 L0 不可映射的非 RT/DS 纹理堆，
 * 再在其上建 D3D12 纹理资源）。与外部 DDI 建出的纹理同一套视频布局，可供 S1
 * 映射到 32 位地址段。 */
HRESULT
d3d12_video_res_create_internal(struct d3d12_device *dev, DXGI_FORMAT format,
                                UINT width, UINT height,
                                struct d3d12_resource **out);

/* 建立并清零视频内部缓冲区（按提交缓冲路径建 L0 写合并的 BUFFERS 堆，整块映射
 * 清零并解除映射后，在其上建 D3D12 缓冲资源）。仅供驱动内部自建状态缓冲，与外部
 * DDI 缓冲共享 S1 32 位映射路径。 */
HRESULT
d3d12_video_res_create_internal_buffer(struct d3d12_device *dev, UINT64 bytes,
                                       struct d3d12_resource **out);

/* 销毁由上面两项内部建立接口建出的资源，并随之释放其独享的内部堆。 */
void
d3d12_video_res_destroy_internal(struct d3d12_device *dev,
                                 struct d3d12_resource *resource);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_VIDEO_RES_H */
