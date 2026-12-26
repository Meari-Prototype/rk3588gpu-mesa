/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * ShaderTGSI.h --
 *    带元数据与 DDI 签名的翻译入口。
 *
 *    顶点、几何、像素着色器使用 D3D10DDIARG_STAGE_IO_SIGNATURES：完整签名是
 *    接口的并集，字节码只写其中一部分距离时也要按输出签名确定 CLIPDIST 的
 *    合并编号。11.1 入口在 Shader.cpp 转成这个形状后走同一函数。
 *    外壳与域的签名是 D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES，输入、输出
 *    与补丁常量三段，条目带系统值名字与分量掩码；普通控制点输入输出在字节
 *    码里没有系统值名字（fxc 只写 dcl_input v[..][..]、dcl_output o..），要
 *    靠签名才知道是 SV_Position 一类；补丁常量与细分因子的落点也只取补丁
 *    常量段。因此这两个阶段只能走这里的入口，把创建入口收到的签名传进翻译
 *    层；不带签名翻译外壳或域时翻译回错。
 * 文档：D11-SM5
 */

#ifndef SHADER_TGSI_H
#define SHADER_TGSI_H

#include "ShaderParse.h"
#include "ShaderTGSI_uav.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 翻译返回的元数据：建着色器入口除 TGSI 之外要记到着色器对象上的信息，都在
 * 这一次翻译里求出，入口不再另扫字节码或 TGSI。翻译失败时各项为 0，计数器
 * 映射表全为 UAV_COUNTER_SLOT_NONE。 */
struct Shader_tgsi_info {
   /* 外壳与域的 dcl_input_control_point_count，没有声明时为 0。 */
   unsigned input_control_points;
   /* 读 rasterizer 的采样数（sampleinfo、samplepos 取 rasterizer）：绑定侧要给
    * 这个阶段绑常量缓冲槽 D3D10UMD_RASTER_CB_SLOT。 */
   bool uses_raster_cb;
   /* 组内共享内存（g#）各声明的总字节数（起点按 4 字节对齐、末端向上取整
    * 到 4 字节），没有声明时为 0。建计算着色器时按它申请组内共享内存。 */
   unsigned tgsm_bytes;
   /* 追加与消耗计数器的映射表：uav_counter_map[u#] 是计数器所在的着色器
    * 缓冲槽，未用为 UAV_COUNTER_SLOT_NONE（ShaderTGSI_uav.h）。 */
   unsigned char uav_counter_map[UAV_COUNTER_MAP_SIZE];
   /* 另写了一份 GENERIC[r] 的输出寄存器（位 r）：寄存器里有系统值分量，翻译时
    * 把这些分量也写到 GENERIC[r]（ShaderTGSI_priv.h 的 mirror_mask）。驱动按
    * 下一阶段读不读这个寄存器决定留不留这份（panfrost 的
    * panfrost_shader_set_register_mirrors）。只有顶点、几何与域着色器有。寄存器
    * 另有普通分量时 GENERIC[r] 本来就要写，不进这张表（驱动不能删）。 */
   uint32_t register_mirrors;
};

/* 不带签名的翻译入口（顶点、几何、计算着色器），info 非 NULL 时带出元数据。
 * Shader_tgsi_translate（ShaderParse.h）等于 info 为 NULL 的这个入口。 */
const struct tgsi_token *
Shader_tgsi_translate_info(const unsigned *code,
                           unsigned *output_mapping,
                           struct Shader_tgsi_info *info);

/* 顶点、几何、像素着色器的带签名翻译入口。签名只在本次调用内使用：顶点与
 * 几何着色器输出的裁剪与剔除距离排布（CLIPDIST 的合并编号）按输出签名求。
 * 几何与像素着色器的距离输入按寄存器号读上游另写的 GENERIC[#]，不用签名。
 * signatures 为 NULL 时排布按字节码的声明求。 */
const struct tgsi_token *
Shader_tgsi_translate_sig(const unsigned *code,
                          unsigned *output_mapping,
                          const D3D10DDIARG_STAGE_IO_SIGNATURES *signatures,
                          struct Shader_tgsi_info *info);

/* 外壳（hs_5_0）与域（ds_5_0）的翻译入口，多收一份 DDI 的三段签名。
 * 外壳与域的 signatures 为 NULL 时回错（原因写阶段与类型值），不按字节码的
 * 声明另推接口。签名只在本次调用内有效（创建入口的参数），翻译不保存它。
 * 输入控制点数在 info->input_control_points。 */
const struct tgsi_token *
Shader_tgsi_translate_tess(const unsigned *code,
                           unsigned *output_mapping,
                           const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *signatures,
                           struct Shader_tgsi_info *info);

#ifdef __cplusplus
}
#endif

#endif /* SHADER_TGSI_H */
