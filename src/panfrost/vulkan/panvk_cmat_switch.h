/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-CMD-CMAT

#ifndef PANVK_CMAT_SWITCH_H
#define PANVK_CMAT_SWITCH_H

#include <stdbool.h>
#include <string.h>

/* rk3588gpu-win：协作矩阵（VK_KHR_cooperative_matrix）的开关判定。
 *
 * v11 及以后有 MMUL，照 RK_VK_RT 的约定：不设（NULL）与空串打开，只有恰好 "0"
 * 关闭，其余文本一律打开。
 *
 * v10 没有 MMUL：乘积与累加由 panvk_nir_lower_cmat_emul.c 展开成子组洗牌加标量
 * 乘加，一条 4×4×4 的 fp16 乘加要 8 次 CLPER 洗牌、半字拆包与 4 次 ffma（同一份
 * 单测数过，见 panvk_cmat_lower_test 的第 2、6 项）才顶一条 MMUL；按 VK_KHR_
 * cooperative_matrix 报出之后，ncnn 的 *_cm.comp 与 llama.cpp 的协作矩阵后端会从
 * 它们自己调好的内核换到这条路上，实测比关掉慢一到两个量级。所以 v10 缺省不报，
 * 只有恰好 "1" 才报（对照用），其余取值都按不报处理。
 *
 * 判定不记状态，供 panvk_vX_physical_device.c 的扩展/特性/属性与单测
 * panvk_cmat_switch_test 调用；建物理设备时读一次环境变量后存在静态变量里。
 *
 * 放在头文件而不是某个源文件里：扩展表、特性表与属性查询三处要在同一个进程内
 * 得出同一个结论。 */
static inline bool
panvk_cmat_enabled_for_arch(unsigned arch, const char *text)
{
   /* v9 及以前没有满子组的 4×4 线程网格（v6/v7 的子组是 4/8、v8 是 8），模拟不成立。 */
   if (arch < 10)
      return false;

   /* v11 及以后：MMUL 直接可用，缺省打开，恰好 "0" 关闭。 */
   if (arch >= 11)
      return !(text != NULL && strcmp(text, "0") == 0);

   /* v10：模拟，缺省不报，恰好 "1" 才报。 */
   return text != NULL && strcmp(text, "1") == 0;
}

#endif /* PANVK_CMAT_SWITCH_H */
