/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * ShaderTGSI_uav.h --
 *    有类型 UAV 的图像格式：按用法与声明里的返回类型，给 TGSI 内存指令选
 *    Memory.Format。纯逻辑：不含 WDK 头、不读翻译状态。ShaderTGSI_uav.c 与
 *    PC 单测 ShaderTGSI_test.c 共用。
 *
 *    D3D 的 dcl_uav_typed 只写返回类型，不写格式；元素的格式由绑定的视图决定。
 *    TGSI 的格式有三个使用方，规则按它们定：
 *      - tgsi_to_nir 按格式定图像指令的数据类型（纯整数格式为 uint / int，
 *        其余为 float），并把格式写进 image_* 的 format。panfrost 的
 *        nir_opt_shrink_stores 再按格式的通道数截写入的分量；PIPE_FORMAT_NONE
 *        不截。
 *      - softpipe 按格式读写；写入时 PIPE_FORMAT_NONE 退回资源的格式。
 *      - NIR 校验只让原子落在 32 位整数格式上。
 *
 *    三种用法：
 *      - 写入（store_uav_typed）：一律 PIPE_FORMAT_NONE。D3D 按视图的格式转换
 *        [网页: https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/store-uav-typed--sm5---asm-]；
 *        单通道格式会让编译器只送第一个分量，NONE 保留四个分量，由图像描述符
 *        转换。
 *      - 有类型读（ld_uav_typed）：FLOAT、UNORM、SNORM 用 PIPE_FORMAT_NONE，
 *        读的结果由图像描述符按绑定的视图格式转换；UINT、SINT 用
 *        R32G32B32A32_UINT / R32G32B32A32_SINT。NONE 的数据类型是 float
 *        （tgsi_to_nir 按格式的第一个通道取），整数读带 NONE 会把读回的值当
 *        浮点，因此整数两种带纯整数格式。整数读的格式必须是四个分量：
 *        tgsi_to_nir 的图像变量由第一条访问建、格式取那一条，nir_opt_shrink_stores
 *        按变量的分量数截写入；R32 让"先读后写"的写入截成一个分量（2 个以上
 *        分量的整数视图只写第一个分量）。四个分量的纯整数格式仍让
 *        tgsi_to_nir 定成 uint / int，写入也就保留四个分量。视图只能取同族的
 *        格式：FLOAT 读配浮点视图，UNORM / SNORM 读配归一化视图；描述符仍按
 *        视图格式转换，整数视图可以是 1、2、4 个分量。
 *      - 原子：只有 UINT / SINT，读写 R32_UINT / R32_SINT
 *        [网页: https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/atomic-iadd--sm5---asm-]。
 *
 *    计数器槽的紧排：
 *      - 追加与消耗计数器用着色器缓冲槽，个数受 PIPE_MAX_SHADER_BUFFERS（32）
 *        限制，而 D3D11 的 u# 有 64 个。因此计数器不按 u# 取槽号，翻译按程序
 *        次序给每个用到追加或消耗的 u# 分一个紧排的槽 0、1、2……；同一个 u#
 *        反复用同一个槽。超过 32 个时建着色器失败，原因写着色器类型、u# 与
 *        上限。
 *      - 映射表按 u# 定长（64 项），未用的 u# 记 UAV_COUNTER_SLOT_NONE。表随
 *        翻译结果交给着色器对象，绑定侧按它把 u# 的隐藏计数缓冲绑到对应槽。
 * 文档：D11-SM5-UATOM
 */

#ifndef SHADER_TGSI_UAV_H
#define SHADER_TGSI_UAV_H

#include <stdbool.h>

#include "util/format/u_formats.h"

/* D3D10_SB_RESOURCE_RETURN_TYPE 中有类型 UAV 能用的五个值
 * [SDK: um/d3d11TokenizedProgramFormat.hpp]。本头不含 WDK 头，
 * ShaderTGSI_uav.c 用 STATIC_ASSERT 与头文件同判。 */
enum uav_ret_type {
   UAV_RET_UNORM = 1,
   UAV_RET_SNORM = 2,
   UAV_RET_SINT = 3,
   UAV_RET_UINT = 4,
   UAV_RET_FLOAT = 5,
};

/* 计数器映射表的项数：D3D11 的 u# 有 64 个，与 PIPE_MAX_SHADER_IMAGES 相同。
 * ShaderTGSI_uav.c 用 STATIC_ASSERT 对齐。 */
#define UAV_COUNTER_MAP_SIZE 64

/* 映射表里未用项的取值。它必须大于任何合法的槽号，这样绑定侧一眼能看出
 * 这个 u# 没有计数器。 */
#define UAV_COUNTER_SLOT_NONE 0xFF

/* 一个着色器最多用到的计数器个数，与 PIPE_MAX_SHADER_BUFFERS 相同：计数器
 * 各占一个着色器缓冲槽。 */
#define UAV_MAX_COUNTER_SLOTS 32

/* 有类型 UAV 的三种用法。追加与消耗只用在结构化 UAV 上，不在此列。 */
enum uav_typed_use {
   UAV_TYPED_STORE,    /* store_uav_typed */
   UAV_TYPED_LOAD,     /* ld_uav_typed */
   UAV_TYPED_ATOMIC,   /* atomic_* 与 imm_atomic_* */
};

/* 返回类型是否能声明有类型 UAV。MIXED、DOUBLE、CONTINUED、UNUSED 与枚举外的
 * 值都不行。 */
static inline bool
uav_typed_ret_type_valid(unsigned ret_type)
{
   return ret_type >= UAV_RET_UNORM && ret_type <= UAV_RET_FLOAT;
}

/* 这种用法下指令带的格式。返回 false 表示返回类型不能用于这种用法，
 * *format 置 PIPE_FORMAT_NONE。写入成功时 *format 也是 PIPE_FORMAT_NONE。 */
static inline bool
uav_typed_format(enum uav_typed_use use, unsigned ret_type,
                 enum pipe_format *format)
{
   *format = PIPE_FORMAT_NONE;
   if (!uav_typed_ret_type_valid(ret_type))
      return false;

   switch (use) {
   case UAV_TYPED_STORE:
      return true;
   case UAV_TYPED_LOAD:
      /* 浮点与归一化格式不带格式：读的结果由图像描述符按视图格式转换，
       * 视图可以是 15 个成组格式里的任意一个。整数两种必须带纯整数格式，
       * 否则 tgsi_to_nir 按 NONE 把读回的值定成 float。整数读取四个分量：
       * tgsi_to_nir 的图像变量由第一条访问建，格式与分量数都取那一条，
       * 单分量的 R32 会让同槽"先读后写"的写入被 nir_opt_shrink_stores
       * 截成一个分量（2 个以上分量的整数视图只写第一个分量）。 */
      switch (ret_type) {
      case UAV_RET_UINT: *format = PIPE_FORMAT_R32G32B32A32_UINT; break;
      case UAV_RET_SINT: *format = PIPE_FORMAT_R32G32B32A32_SINT; break;
      default: break;
      }
      return true;
   case UAV_TYPED_ATOMIC:
      if (ret_type == UAV_RET_UINT)
         *format = PIPE_FORMAT_R32_UINT;
      else if (ret_type == UAV_RET_SINT)
         *format = PIPE_FORMAT_R32_SINT;
      return *format != PIPE_FORMAT_NONE;
   default:
      return false;
   }
}

#endif /* SHADER_TGSI_UAV_H */
