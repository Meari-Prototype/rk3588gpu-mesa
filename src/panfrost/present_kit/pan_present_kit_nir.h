/*
 * pan_present_kit_nir.h -- GPU 交帧拷贝程序的 NIR 构造函数。
 * 驱动与主机单测共用此头，单测不需要屏对象或 WDK 头。
 * 本头另定义第三个变体：读 32 位 10 位色深字，把三个 10 位通道缩成 8 位，
 * 按参数块偏移 48 的目的字节序写 BGRA 或 RGBA（缩位规则与 CPU 读回同一条）。
 *
 * SPDX-License-Identifier: MIT
 */
// 文档：D3D-PRES-BLT
#ifndef PAN_PRESENT_KIT_NIR_H
#define PAN_PRESENT_KIT_NIR_H

/* 上游 nir_builder.h 在 clang-cl 下有一条既有缩进诊断；只屏蔽本次包含。 */
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#endif
#include "compiler/nir/nir_builder.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

/* pan_present_kit.h 已定义这几项；单测只包含此头时在这里定义。 */
#ifndef PRESENT_KIT_PARAM_BYTES
#define PRESENT_KIT_PARAM_BYTES 64u
#endif
#ifndef PRESENT_KIT_PIXELS_PER_CALL
#define PRESENT_KIT_PIXELS_PER_CALL 4u
#endif
#ifndef PRESENT_KIT_GROUP_SIZE
#define PRESENT_KIT_GROUP_SIZE 64u
#endif

/* 变体编号（三个；pan_present_kit.c 的 variant[] 与模板流都按它排）。 */
#define PRESENT_KIT_VARIANT_STRAIGHT 0u   /* 一次搬 16 字节，右边或对齐不满足时逐像素 */
#define PRESENT_KIT_VARIANT_SWAP_RB  1u   /* 逐像素对调第 0、2 字节（R8G8B8A8 族源） */
#define PRESENT_KIT_VARIANT_CONV10   2u   /* 10 位色深缩 8 位（R10G10B10A2 源） */

/* 参数块偏移 48 的目的字节序（与内核契约头的 RKG_PRESENT_BLT_ORDER_* 同值；
 * 写死避免此头依赖契约头——单测只要 nir_builder）。
 * pan_present_kit.c 用 static_assert 对齐两处。 */
#define PRESENT_KIT_DST_ORDER_BGRA 0u
#define PRESENT_KIT_DST_ORDER_RGBA 1u
#define PRESENT_KIT_ORDER_OFFSET   48u

/* 构造后填实际读取范围，避免 C++ 把指定初始化当 C99 扩展告警。 */
static nir_def *
PresentKitNirLoadUbo(nir_builder *b, unsigned components, unsigned off,
                     unsigned bytes)
{
   nir_def *value = nir_load_ubo(b, components, 32, nir_imm_int(b, 0),
                                 nir_imm_int(b, off));
   nir_intrinsic_instr *load = nir_def_as_intrinsic(value);

   nir_intrinsic_set_range_base(load, off);
   nir_intrinsic_set_range(load, bytes);
   return value;
}

/* 读参数块的第 off 字节起的 32 位（push constant 形式：UBO 0 可推入 FAU）。 */
static nir_def *
PresentKitNirLoadU32(nir_builder *b, unsigned off)
{
   return PresentKitNirLoadUbo(b, 1, off, 4);
}

/* 读参数块里的一个 GPU 地址（两个 32 位拼 64 位）。 */
static nir_def *
PresentKitNirLoadVa(nir_builder *b, unsigned off)
{
   return nir_pack_64_2x32(b, PresentKitNirLoadUbo(b, 2, off, 8));
}

/* 10 位通道缩到 8 位（与 CPU 读回的 Rgb10A2ChannelTo8 同一条式子）
 * round(v * 255 / 1023) = (v * 255 + 511) / 1023。除法交给编译器的整数除法
 * 降级（nir_lower_idiv 的精确算法），不手写移位近似——两条路线要逐像素相同。 */
static nir_def *
PresentKitNirShrink10(nir_builder *b, nir_def *v10)
{
   return nir_udiv_imm(b, nir_iadd_imm(b, nir_imul_imm(b, v10, 255), 511), 1023);
}

static nir_shader *
PresentKitBuildNir(void *mem_ctx, const nir_shader_compiler_options *options,
                   unsigned variant)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, options,
      variant == PRESENT_KIT_VARIANT_SWAP_RB ? "rkg_present_blit_swap"
      : variant == PRESENT_KIT_VARIANT_CONV10 ? "rkg_present_blit_conv10"
                                              : "rkg_present_blit");
   nir_shader *s = b.shader;

   s->info.workgroup_size[0] = PRESENT_KIT_GROUP_SIZE;
   s->info.workgroup_size[1] = 1;
   s->info.workgroup_size[2] = 1;
   /* 参数块是 UBO 0；panfrost 把它当缺省 UBO 改进 FAU（boost for push）。 */
   s->info.first_ubo_is_default_ubo = true;

   nir_def *wg = nir_load_workgroup_id(&b);
   nir_def *li = nir_load_local_invocation_id(&b);

   nir_def *src_va = PresentKitNirLoadVa(&b, 0);
   nir_def *dst_va = PresentKitNirLoadVa(&b, 8);
   nir_def *src_pitch = PresentKitNirLoadU32(&b, 16);
   nir_def *dst_pitch = PresentKitNirLoadU32(&b, 20);
   nir_def *width = PresentKitNirLoadU32(&b, 24);
   nir_def *height = PresentKitNirLoadU32(&b, 28);

   /* 本次调用负责的 4 个像素：列 = (组号 × 组大小 + 组内号) × 4，行 = 组号 Y。
    * 行号按参数块的 Height 再判一次：内核按 GroupCountY = Height组，但那是约定
    * 用法、不是硬件保证；多出来的组整组跳过，不读写矩形外的行。 */
   nir_def *x0 = nir_imul_imm(
      &b, nir_iadd(&b, nir_imul_imm(&b, nir_channel(&b, wg, 0),
                                    (int)PRESENT_KIT_GROUP_SIZE),
                   nir_channel(&b, li, 0)),
      (int)PRESENT_KIT_PIXELS_PER_CALL);
   nir_def *y = nir_channel(&b, wg, 1);

   nir_def *src_addr = nir_iadd(
      &b, src_va, nir_iadd(&b, nir_imul(&b, nir_u2u64(&b, y), nir_u2u64(&b, src_pitch)),
                           nir_imul_imm(&b, nir_u2u64(&b, x0), 4)));
   nir_def *dst_addr = nir_iadd(
      &b, dst_va, nir_iadd(&b, nir_imul(&b, nir_u2u64(&b, y), nir_u2u64(&b, dst_pitch)),
                           nir_imul_imm(&b, nir_u2u64(&b, x0), 4)));

   nir_push_if(&b, nir_ult(&b, y, height));

   if (variant == PRESENT_KIT_VARIANT_SWAP_RB) {
      /* 逐像素交换红蓝：32 位字内第 0 与第 2 个字节对调。 */
      for (unsigned i = 0; i < PRESENT_KIT_PIXELS_PER_CALL; i++) {
         nir_push_if(&b, nir_ult(&b, nir_iadd_imm(&b, x0, (int)i), width));
         nir_def *word = nir_load_global(&b, 1, 32,
                                        nir_iadd_imm(&b, src_addr, 4 * (int)i));
         nir_def *lo = nir_ishl(&b, nir_iand_imm(&b, word, 0xff),
                                nir_imm_int(&b, 16));
         nir_def *hi = nir_iand_imm(&b, nir_ushr_imm(&b, word, 16), 0xff);
         nir_def *keep = nir_iand_imm(&b, word, (int)0xff00ff00u);
         nir_def *swapped = nir_ior(&b, nir_ior(&b, keep, lo), hi);
         nir_store_global(&b, swapped, nir_iadd_imm(&b, dst_addr, 4 * (int)i));
         nir_pop_if(&b, NULL);
      }
   } else if (variant == PRESENT_KIT_VARIANT_CONV10) {
      /* 10 位色深缩 8 位。除字节序外还要读参数块偏移 32～44 的
       * GroupCountX/Y/Z 与 GroupSize：一方面照 Height 的做法把组号再判一次，
       * 另一方面让推入常量的字表盖到偏移 48——FAU 是从参数块地址起整块载入的，
       * 编译器只推它读过的字，中间留空档会把偏移 48 映到错的 FAU 槽上。 */
      nir_def *group_x = PresentKitNirLoadU32(&b, 32);
      nir_def *group_y = PresentKitNirLoadU32(&b, 36);
      nir_def *group_z = PresentKitNirLoadU32(&b, 40);
      nir_def *group_size = PresentKitNirLoadU32(&b, 44);
      nir_def *order = PresentKitNirLoadU32(&b, PRESENT_KIT_ORDER_OFFSET);
      nir_def *in_grid = nir_iand(
         &b, nir_ult(&b, nir_channel(&b, wg, 0), group_x),
         nir_iand(&b, nir_ult(&b, nir_channel(&b, wg, 1), group_y),
                  nir_iand(&b, nir_ult(&b, nir_channel(&b, wg, 2), group_z),
                           nir_ult(&b, nir_channel(&b, li, 0), group_size))));
      /* 目的字节序：BGRA 时低字节写蓝，RGBA 时低字节写红；只有第 0、2 字节不同。 */
      nir_def *is_bgra = nir_ieq_imm(&b, order, PRESENT_KIT_DST_ORDER_BGRA);

      nir_push_if(&b, in_grid);
      for (unsigned i = 0; i < PRESENT_KIT_PIXELS_PER_CALL; i++) {
         nir_push_if(&b, nir_ult(&b, nir_iadd_imm(&b, x0, (int)i), width));
         nir_def *word = nir_load_global(&b, 1, 32,
                                        nir_iadd_imm(&b, src_addr, 4 * (int)i));
         nir_def *r8 = PresentKitNirShrink10(&b, nir_iand_imm(&b, word, 0x3ff));
         nir_def *g8 = PresentKitNirShrink10(
            &b, nir_iand_imm(&b, nir_ushr_imm(&b, word, 10), 0x3ff));
         nir_def *b8 = PresentKitNirShrink10(
            &b, nir_iand_imm(&b, nir_ushr_imm(&b, word, 20), 0x3ff));
         nir_def *a8 = nir_imul_imm(
            &b, nir_iand_imm(&b, nir_ushr_imm(&b, word, 30), 0x3), 85);
         nir_def *lo = nir_bcsel(&b, is_bgra, b8, r8);
         nir_def *hi = nir_bcsel(&b, is_bgra, r8, b8);
         nir_def *out = nir_ior(
            &b, nir_ior(&b, lo, nir_ishl_imm(&b, g8, 8)),
            nir_ior(&b, nir_ishl_imm(&b, hi, 16), nir_ishl_imm(&b, a8, 24)));
         nir_store_global(&b, out, nir_iadd_imm(&b, dst_addr, 4 * (int)i));
         nir_pop_if(&b, NULL);
      }
      nir_pop_if(&b, NULL);
   } else {
      /* 整 16 字节一次拷要求右边不越界且两边都 16 字节对齐；否则逐像素拷。 */
      nir_def *aligned = nir_ieq(
         &b, nir_iand_imm(&b, nir_ior(&b, src_addr, dst_addr), 15),
         nir_imm_int64(&b, 0));
      nir_push_if(&b, nir_iand(&b, nir_ult(&b, nir_iadd_imm(&b, x0, 3), width),
                               aligned));
      nir_store_global(&b, nir_load_global(&b, 4, 32, src_addr), dst_addr);
      nir_push_else(&b, NULL);
      for (unsigned i = 0; i < PRESENT_KIT_PIXELS_PER_CALL; i++) {
         nir_push_if(&b, nir_ult(&b, nir_iadd_imm(&b, x0, (int)i), width));
         nir_store_global(&b, nir_load_global(&b, 1, 32,
                                              nir_iadd_imm(&b, src_addr, 4 * (int)i)),
                          nir_iadd_imm(&b, dst_addr, 4 * (int)i));
         nir_pop_if(&b, NULL);
      }
      nir_pop_if(&b, NULL);
   }
   nir_pop_if(&b, NULL);

   (void)mem_ctx;
   return s;
}

#endif /* PAN_PRESENT_KIT_NIR_H */
