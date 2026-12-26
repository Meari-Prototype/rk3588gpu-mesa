/*
 * Copyright © 2024 Collabora Ltd.
 * Copyright © 2024 Arm Ltd.
 * SPDX-License-Identifier: MIT
 */
#include "drm-uapi/panthor_drm.h"

#include "panvk_cmd_buffer.h"
#include "panvk_device.h"
#include "panvk_tiler_oom_diag.h"

#ifdef PAN_WDDM
#include "lib/kmod/pan_wddm_kmod.h" /* 交接次序的上板对照开关 oom_order_* */
#endif

static enum cs_reg_perm
tiler_oom_reg_perm_cb(struct cs_builder *b, unsigned reg)
{
   switch (reg) {
   /* The bbox is set up by the fragment subqueue, we should not modify it. */
   case 42:
   case 43:
   /* We should only load from the subqueue context. */
   case PANVK_CS_REG_SUBQUEUE_CTX_START:
   case PANVK_CS_REG_SUBQUEUE_CTX_END:
      return CS_REG_RD;
   }
   return CS_REG_RW;
}

/* 增量渲染一层的暂存描述符。get_fb_descs 为三轮增量渲染各建了一组完整的描述符
 * （每个启用的层一份），这里把本层的那一份整份复制到暂存描述符，再从本层的普通
 * 描述符取两项运行期才确定的内容：
 *   - 含首发顶点的一个字（PANVK_FBD_PROVOKING_VERTEX_WORD_OFFSET）；
 *   - Tiler：并发使用的命令缓冲里平铺器描述符在描述符环形缓冲里，地址只写在普通
 *     描述符的运行期副本上。
 * 整份复制的做法同上游 panvk_vX_exception_handler.c 的 copy_fbd；上游只取
 * Tiler，不取首发顶点的字。本实现同样整份复制：普通描述符的第 0、6、7、12 字、
 * 深度模板扩展的第 0 字与各渲染目标的第 1 字都由 cs_copy_ir_fbd 从运行期副本取，
 * 第 0 字里的层内序号按"第 n 份描述符就是第 n 层"递推；稀疏的多视图掩码下也成立。 */
void
panvk_per_arch(cs_copy_ir_fbd)(
   struct cs_builder *b, bool has_zs_ext, uint32_t rt_count,
   struct cs_index layer_fbd_ptr_reg, struct cs_index ir_fbd_ptr_reg,
   struct cs_index scratch_fbd_ptr_reg, struct cs_index scratch_registers_5)
{
   assert(scratch_registers_5.type == CS_INDEX_REGISTER &&
          "invalid register type");
   assert(scratch_registers_5.size == 5 && "scratch register size must be 5");

   const uint32_t fbd_size = get_fbd_size(has_zs_ext, rt_count);

   struct cs_index copy_fbd_staging_regs =
      cs_extract_tuple(b, scratch_registers_5, 0, 4);
   struct cs_index fbd_offset_reg = cs_extract32(b, scratch_registers_5, 4);

   /* Copy fbd+dbd+rtds to scratch */
   {
      /* Our loop is copying 16 bytes at a time, so make sure the
       * fbd_size is aligned to 16 bytes. */
      const int32_t copy_stride = 16;
      assert(fbd_size == ALIGN_POT(fbd_size, copy_stride));

      /* 本层的增量渲染描述符整份复制到暂存描述符。 */
      cs_move32_to(b, fbd_offset_reg, fbd_size);
      cs_while(b, MALI_CS_CONDITION_GREATER, fbd_offset_reg) {
         cs_add32(b, fbd_offset_reg, fbd_offset_reg, -copy_stride);

         cs_load_to(b, copy_fbd_staging_regs, ir_fbd_ptr_reg,
                    BITFIELD_MASK(4), 0);
         cs_store(b, copy_fbd_staging_regs, scratch_fbd_ptr_reg,
                  BITFIELD_MASK(4), 0);

         cs_add64(b, ir_fbd_ptr_reg, ir_fbd_ptr_reg, copy_stride);
         cs_add64(b, scratch_fbd_ptr_reg, scratch_fbd_ptr_reg, copy_stride);
      }

      /* 下面用立即数改写刚存过的寄存器（polygon_list），先等复制写完：构造器
       * 只在寄存器有未完成的读取时自动补等待，对未完成的写入不补。 */
      cs_flush_stores(b);

      /* 两个地址退回各自描述符的起点。 */
      cs_add64(b, scratch_fbd_ptr_reg, scratch_fbd_ptr_reg, -fbd_size);
      cs_add64(b, ir_fbd_ptr_reg, ir_fbd_ptr_reg, -fbd_size);

      /* 含首发顶点的一个字取本层的普通描述符的（循环结束后 fbd_offset_reg 空出来，
       * 用它过手；之后到本函数末尾的冲刷不再改它）。 */
      struct cs_index pv_word = fbd_offset_reg;

      cs_load32_to(b, pv_word, layer_fbd_ptr_reg,
                   PANVK_FBD_PROVOKING_VERTEX_WORD_OFFSET);
      cs_store32(b, pv_word, scratch_fbd_ptr_reg,
                 PANVK_FBD_PROVOKING_VERTEX_WORD_OFFSET);

      /* Tiler 一项取本层的普通描述符的。
       *
       * 本层所在的平铺器描述符的多边形列表为 0 时，暂存描述符的 Tiler 一项写 0，
       * 这一层按没有图元画（与只清除的通道相同：prepare_fb_desc 在没有平铺器
       * 描述符时写 0），载入、清除与写回仍然。片元作业不经由多边形列表为 0 的
       * 描述符读图元。
       *
       * 推断：多边形列表为 0 表示这个描述符自建立或上次清零以来还没有分块，硬件
       * 在一个描述符第一次分块时从平铺器堆里分配多边形列表、把地址写回描述符。
       * genxml（v10.xml 的 Tiler Context）只有字段定义，上游也没有说明这一硬件
       * 行为。依据：本树与上游的 get_tiler_desc 建描述符时都把多边形列表写 0
       * （"Reset the polygon list"），之后由命令流交给 RUN_IDVS，驱动不再写它；
       * 本树与上游的处理程序交还块时都把多边形列表与两个完成块指针清零（上游在
       * FINISH_FRAGMENT 之后，本树在之前，见 cs_emit_tiler_oom_handler 的交接
       * 循环），再让分块接着进行。
       *
       * 按这一推断，多层通道每次绘制按描述符依次分块，处理程序处理完又把全部
       * 描述符清零，处理程序与通道末尾的片元作业都会遇到多边形列表为 0 的描述符：
       * 当前绘制还没轮到的，与上一次处理之后没有再分块的。
       *
       * 描述符地址从本层的普通描述符读；地址为 0（只清除的通道）时不读多边形
       * 列表，polygon_list 保持非 0 的初值，写进暂存描述符的就是这个 0。两个
       * 条件块依次放、不嵌套：构造器的条件块结束后要等下一条指令才收尾，嵌套在
       * 末尾的条件块不能随外层一起结束。 */
      struct cs_index td_ptr = cs_extract64(b, scratch_registers_5, 0);
      struct cs_index polygon_list = cs_extract64(b, scratch_registers_5, 2);

      cs_load64_to(b, td_ptr, layer_fbd_ptr_reg, PANVK_FBD_TILER_OFFSET);
      cs_move64_to(b, polygon_list, 1);
      cs_if(b, MALI_CS_CONDITION_NEQUAL, td_ptr)
         cs_load64_to(b, polygon_list, td_ptr, 0);
      cs_if(b, MALI_CS_CONDITION_EQUAL, polygon_list)
         cs_move64_to(b, td_ptr, 0);
      cs_store64(b, td_ptr, scratch_fbd_ptr_reg, PANVK_FBD_TILER_OFFSET);

      cs_flush_stores(b);
   }
}

/* 诊断记录的第一段（panvk_tiler_oom_diag.h，64 轮的环）。到回绕还剩的格数为 0 时
 * 写指针回到环的基址、格数重置；把轮次、描述符个数、第一个描述符的地址、轮序号与
 * 每个描述符的完成块首尾指针、多边形列表写进本轮的记录，记入口时间戳，并把本轮
 * 第二段的地址写进上下文。v10 的命令流没有与运算，环下标用倒数加比较分支。只读
 * 平铺器描述符，不改它们，也不改 tiler_ptr。 */
static void
emit_tiler_oom_diag_entry(struct cs_builder *b, struct cs_index subqueue_ctx,
                          struct cs_index tiler_ptr)
{
   struct cs_index slots_left = cs_scratch_reg32(b, 0);
   struct cs_index seq = cs_scratch_reg32(b, 1);
   struct cs_index slot = cs_scratch_reg64(b, 2);
   /* 记录头的四个字：轮次、描述符个数、第一个描述符的地址。 */
   struct cs_index hdr = cs_scratch_reg_tuple(b, 4, 4);
   struct cs_index hdr_counter = cs_scratch_reg32(b, 4);
   struct cs_index remaining_tds = cs_scratch_reg32(b, 5);
   struct cs_index td = cs_scratch_reg64(b, 6);
   struct cs_index rec = cs_scratch_reg64(b, 8);
   /* 一个描述符的六个字：完成块首尾指针（描述符的第 10～13 字）与多边形列表
    * （第 0、1 字），次序同 struct panvk_tiler_oom_diag_entry。 */
   struct cs_index entry = cs_scratch_reg_tuple(b, 10, 6);
   struct cs_index completed = cs_scratch_reg_tuple(b, 10, 4);
   struct cs_index polygon_list = cs_scratch_reg64(b, 14);
   struct cs_index release = cs_scratch_reg64(b, 16);

   STATIC_ASSERT(offsetof(struct panvk_tiler_oom_diag_round, td_count) == 4);
   STATIC_ASSERT(offsetof(struct panvk_tiler_oom_diag_round, td_base) == 8);
   STATIC_ASSERT(sizeof(struct panvk_tiler_oom_diag_entry) == 6 * 4);
   STATIC_ASSERT(offsetof(struct panvk_tiler_oom_diag_entry, polygon_list) ==
                 4 * 4);
   STATIC_ASSERT(PANVK_TILER_OOM_DIAG_REL(t_entry) >= INT16_MIN);

   cs_load32_to(b, slots_left, subqueue_ctx,
                TILER_OOM_CTX_FIELD_OFFSET(diag_slots_left));
   cs_load64_to(b, slot, subqueue_ctx, TILER_OOM_CTX_FIELD_OFFSET(diag_next));

   /* 写满一圈（或建队列后的第一轮）：回到第 0 格。 */
   cs_if(b, MALI_CS_CONDITION_EQUAL, slots_left) {
      cs_load64_to(b, slot, subqueue_ctx, TILER_OOM_CTX_FIELD_OFFSET(diag_base));
      cs_move32_to(b, slots_left, PANVK_TILER_OOM_DIAG_ROUNDS);
   }
   cs_add32(b, slots_left, slots_left, -1);
   cs_store32(b, slots_left, subqueue_ctx,
              TILER_OOM_CTX_FIELD_OFFSET(diag_slots_left));

   cs_load32_to(b, seq, subqueue_ctx, TILER_OOM_CTX_FIELD_OFFSET(diag_seq));
   cs_load32_to(b, hdr_counter, subqueue_ctx,
                TILER_OOM_CTX_FIELD_OFFSET(counter));
   cs_load32_to(b, remaining_tds, subqueue_ctx,
                TILER_OOM_CTX_FIELD_OFFSET(td_count));
   cs_add64(b, td, tiler_ptr, 0);
   cs_store(b, hdr, slot, BITFIELD_MASK(4), 0);
   cs_store32(b, seq, slot, offsetof(struct panvk_tiler_oom_diag_round, seq));
   cs_store_state(b, slot, offsetof(struct panvk_tiler_oom_diag_round, t_entry),
                  MALI_CS_STATE_TIMESTAMP, cs_now());
   /* 记录头里的描述符个数与地址、轮序号接着当循环变量改，先等记录头写完。 */
   cs_flush_stores(b);
   cs_add32(b, seq, seq, 1);
   cs_store32(b, seq, subqueue_ctx, TILER_OOM_CTX_FIELD_OFFSET(diag_seq));

   cs_add64(b, rec, slot, offsetof(struct panvk_tiler_oom_diag_round, entry));
   cs_add64(b, release, slot,
            offsetof(struct panvk_tiler_oom_diag_round, release));

   cs_while(b, MALI_CS_CONDITION_GREATER, remaining_tds) {
      cs_load_to(b, completed, td, BITFIELD_MASK(4), 10 * 4);
      cs_load64_to(b, polygon_list, td, 0);
      cs_store(b, entry, rec, BITFIELD_MASK(6), 0);
      /* 下一次循环重新装载这六个寄存器，先等这次写完。 */
      cs_flush_stores(b);

      cs_add64(b, td, td, pan_size(TILER_CONTEXT));
      cs_add64(b, rec, rec, sizeof(struct panvk_tiler_oom_diag_entry));
      cs_add32(b, remaining_tds, remaining_tds, -1);
   }

   cs_add64(b, slot, slot, sizeof(struct panvk_tiler_oom_diag_round));
   cs_store64(b, slot, subqueue_ctx, TILER_OOM_CTX_FIELD_OFFSET(diag_next));
   cs_store64(b, release, subqueue_ctx,
              TILER_OOM_CTX_FIELD_OFFSET(diag_release));
   cs_flush_stores(b);
}

size_t
panvk_per_arch(cs_emit_tiler_oom_handler)(
   const struct drm_panthor_csif_info *csif_info, uint16_t all_iters_mask,
   struct cs_buffer handler_mem, bool has_zs_ext, uint32_t rt_count,
   bool tracing_enabled, bool diag_enabled, enum panvk_tiler_oom_order order,
   bool *valid, uint32_t *dump_region_size)
{
   assert(rt_count >= 1 && rt_count <= MAX_RTS);

   const uint32_t fbd_size = get_fbd_size(has_zs_ext, rt_count);
   const uint32_t fbd_tag = panvk_fbd_pointer_tag(has_zs_ext, rt_count);

   struct cs_builder b;
   struct cs_builder_conf conf = {
      .nr_registers = csif_info->cs_reg_count,
      .nr_kernel_registers = MAX2(csif_info->unpreserved_cs_reg_count, 4),
      .reg_perm = tiler_oom_reg_perm_cb,
      .ls_sb_slot = SB_ID(LS),
   };
   cs_builder_init(&b, &conf, handler_mem);

   struct cs_function handler;
   struct cs_function_ctx handler_ctx = {
      .ctx_reg = cs_subqueue_ctx_reg(&b),
      .dump_addr_offset =
         offsetof(struct panvk_cs_subqueue_context, reg_dump_addr),
   };
   struct cs_tracing_ctx tracing_ctx = {
      .enabled = tracing_enabled,
      .ctx_reg = cs_subqueue_ctx_reg(&b),
      .tracebuf_addr_offset =
         offsetof(struct panvk_cs_subqueue_context, debug.tracebuf.cs),
   };

   cs_function_def(&b, &handler, handler_ctx) {
      struct cs_index subqueue_ctx = cs_subqueue_ctx_reg(&b);

      struct cs_index zero = cs_scratch_reg64(&b, 0);
      /* Have flush_id read part of the double zero register */
      struct cs_index flush_id = cs_scratch_reg32(&b, 0);

      struct cs_index completed_chunks = cs_scratch_reg_tuple(&b, 2, 4);
      struct cs_index completed_top = cs_scratch_reg64(&b, 2);
      struct cs_index completed_bottom = cs_scratch_reg64(&b, 4);
      struct cs_index td_count = cs_scratch_reg32(&b, 6);

      /* Counter is used early before any over lap registers are used */
      struct cs_index counter = cs_scratch_reg32(&b, 0);

      /* FBD patching registers */
      struct cs_index scratch_regs = cs_scratch_reg_tuple(&b, 2, 5);
      struct cs_index layer_count = cs_scratch_reg32(&b, 7);
      /* 本层的增量渲染描述符的地址。 */
      struct cs_index ir_fbd_ptr_reg = cs_scratch_reg64(&b, 8);
      struct cs_index scratch_fbd_ptr_reg = cs_scratch_reg64(&b, 10);
      struct cs_index current_fbd_ptr_reg = cs_scratch_reg64(&b, 12);
      /* 上下文里本轮描述符数组地址所在的那一格的地址。 */
      struct cs_index ir_descs_slot = cs_scratch_reg64(&b, 14);

      /* Run fragment registers will only be used after FBD patching */
      struct cs_index run_fragment_regs = cs_scratch_reg_tuple(&b, 0, 4);

      /* The tiler pointer is pre-filled. */
      struct cs_index tiler_ptr = cs_reg64(&b, 38);

      /* 诊断记录的第一段：片元作业之前各平铺器描述符的状态。放在最前面，此时
       * 暂存寄存器都还没有用。 */
      if (diag_enabled)
         emit_tiler_oom_diag_entry(&b, subqueue_ctx, tiler_ptr);

      cs_load64_to(&b, scratch_fbd_ptr_reg, subqueue_ctx,
                   TILER_OOM_CTX_FIELD_OFFSET(ir_scratch_fbd_ptr));
      cs_load32_to(&b, counter, subqueue_ctx,
                   TILER_OOM_CTX_FIELD_OFFSET(counter));
      cs_load32_to(&b, layer_count, subqueue_ctx,
                   TILER_OOM_CTX_FIELD_OFFSET(layer_count));
      cs_load64_to(&b, current_fbd_ptr_reg, subqueue_ctx,
                   TILER_OOM_CTX_FIELD_OFFSET(layer_fbd_ptr));

      cs_add64(&b, ir_descs_slot, subqueue_ctx,
               TILER_OOM_CTX_FIELD_OFFSET(ir_descs));

      /* Move FBD pointer to the scratch fbd */
      /* 上下文里的两个描述符地址不带指针标记（setup_tiler_oom_ctx），交给
       * RUN_FRAGMENT 时加上。 */
      cs_add64(&b, cs_sr_reg64(&b, FRAGMENT, FBD_POINTER), scratch_fbd_ptr_reg,
               fbd_tag);

      /* Use different framebuffer descriptor depending on whether incremental
       * rendering has already been triggered */
      cs_if(&b, MALI_CS_CONDITION_GREATER, counter) {
         cs_add64(&b, ir_descs_slot, ir_descs_slot,
                  sizeof(uint64_t) * PANVK_IR_MIDDLE_PASS);
      }

      cs_load64_to(&b, ir_fbd_ptr_reg, ir_descs_slot, 0);

      /* Increment counter */
      cs_add32(&b, counter, counter, 1);
      cs_store32(&b, counter, subqueue_ctx,
                 TILER_OOM_CTX_FIELD_OFFSET(counter));

      cs_wait_slot(&b, SB_ID(LS));

      /* 诊断：本轮第二段的地址，四个时间戳按它的负偏移写。16、17 号暂存寄存器
       * 在入口一段之后不再有别的用途。 */
      struct cs_index diag_round = cs_scratch_reg64(&b, 16);
      if (diag_enabled) {
         cs_load64_to(&b, diag_round, subqueue_ctx,
                      TILER_OOM_CTX_FIELD_OFFSET(diag_release));
      }

      cs_while(&b, MALI_CS_CONDITION_GREATER, layer_count) {
         cs_add32(&b, layer_count, layer_count, -1);

         panvk_per_arch(cs_copy_ir_fbd)(&b, has_zs_ext, rt_count,
                                        current_fbd_ptr_reg, ir_fbd_ptr_reg,
                                        scratch_fbd_ptr_reg, scratch_regs);

         cs_trace_run_fragment(&b, &tracing_ctx, run_fragment_regs, false,
                               MALI_TILE_RENDER_ORDER_Z_ORDER);

         /* 诊断：片元作业发出之后、不等它（多层通道留最后一层的值）。 */
         if (diag_enabled)
            cs_store_state(&b, diag_round,
                           PANVK_TILER_OOM_DIAG_REL(t_ir_issue),
                           MALI_CS_STATE_TIMESTAMP, cs_now());

         /* 两个数组各前进一层。 */
         cs_add64(&b, current_fbd_ptr_reg, current_fbd_ptr_reg, fbd_size);
         cs_add64(&b, ir_fbd_ptr_reg, ir_fbd_ptr_reg, fbd_size);

         /* Serialize run fragments since we reuse FBD for the runs */
         cs_wait_slots(&b, all_iters_mask);

         /* 诊断：本层的片元作业做完。 */
         if (diag_enabled)
            cs_store_state(&b, diag_round, PANVK_TILER_OOM_DIAG_REL(t_ir_done),
                           MALI_CS_STATE_TIMESTAMP, cs_now());
      }

      cs_load32_to(&b, td_count, subqueue_ctx,
                   TILER_OOM_CTX_FIELD_OFFSET(td_count));
      cs_move64_to(&b, zero, 0);

      /* 诊断记录的第二段的写入位置。8、9 号暂存寄存器在层循环之后不再使用。 */
      struct cs_index diag_release = cs_scratch_reg64(&b, 8);
      if (diag_enabled) {
         cs_load64_to(&b, diag_release, subqueue_ctx,
                      TILER_OOM_CTX_FIELD_OFFSET(diag_release));
      }

      /* 交接：每个平铺器描述符交还完成的块（FINISH_FRAGMENT），并把多边形列表
       * （字 0、1）与完成块首尾指针（字 10～13）写 0，分块器下一次在这个描述符上
       * 分块时从堆里重新取块。三种次序（ISS-VK-CMD-GFX-T560，开发板对照用
       * PAN_WDDM_COHERENCY_DIAG 的 oom_order_old、oom_order_a 选）：
       *
       * - old：修复之前的次序，与上游 eaf68f744b 之前相同。先 FINISH_FRAGMENT
       *   再写 0，循环之后失效其它缓存，写 0 与失效之间不等存储。开发板上偶有一次
       *   处理的写 0 没有生效（出错次数与增量渲染次数成正比，每个通道的第一次
       *   增量渲染从不出错）：描述符的多边形列表与完成块尾仍指向上一次处理之前的
       *   旧头块，旧头块已被交还、又被新的一段取回写满，块链里出现 next 指向自己
       *   的一块，片元作业沿旧多边形列表把数据字当指针读（plr 读页错误），分块器
       *   沿坏链写（polygon-list-writer 写页错误）。写 0 没生效有三个候选：
       *   (i) 失效先于写 0 落地；(ii) 固件在 FINISH_FRAGMENT 时就让分块器恢复，
       *   抢在写 0 之前；(iii) 分块器自己缓存的描述符回写，盖掉写 0。
       * - a：old 之上只在循环之后那次失效之前等存储写完，防 (i)。同上游 panvk
       *   eaf68f744b（ext-src/mesa-main 的 panvk_vX_exception_handler.c:347）。
       * - b（缺省）：每个描述符先写 0、等存储写完、失效其它缓存并等它做完，最后
       *   才 FINISH_FRAGMENT；循环之后的失效之前同样等存储。写 0 在交还块、分块器
       *   可能恢复之前已经落地并越过缓存，同时防 (i) 与 (ii)。(iii) a、b 都防
       *   不住：开发板上 b 仍出错、块链仍有自环时指向它。
       *
       * 写 0 之前先等装载落地（old 与 a 由 FINISH_FRAGMENT 读这几个寄存器时自动
       * 等，b 在写 0 之前显式等），所以三种次序交还的块相同。失效沿用 flush_id
       * （与 zero 共用的 0 号暂存寄存器，值为 0），不另占寄存器，tiler_oom_ctx
       * 的布局不变。 */
      const bool zero_before_finish = order == PANVK_TILER_OOM_ORDER_B;

      cs_while(&b, MALI_CS_CONDITION_GREATER, td_count) {
         /* Load completed chunks */
         cs_load_to(&b, completed_chunks, tiler_ptr, BITFIELD_MASK(4), 10 * 4);

         /* 诊断记录的第二段：FINISH_FRAGMENT 实际用的完成块首尾指针。下一次循环
          * 要重新装载这四个寄存器，先等这次写完。 */
         if (diag_enabled) {
            cs_store(&b, completed_chunks, diag_release, BITFIELD_MASK(4), 0);
            cs_flush_stores(&b);
            cs_add64(&b, diag_release, diag_release,
                     sizeof(struct panvk_tiler_oom_diag_release));
         }

         if (zero_before_finish) {
            /* b：先等上面装载完成块首尾指针落地，再写 0，等写完，失效其它缓存并
             * 等它做完，最后交还块。写 0 的源（zero）与地址（tiler_ptr）都不是
             * 刚装载的寄存器，构造器不会自己补这条等待（cs_flush_load_to 只看
             * 寄存器）；不等时装载与写 0 对同一地址的先后全看 LS 单元是否保序，
             * genxml 与上游都没有说明，读到 0 时 FINISH_FRAGMENT 交还 0/0、块不
             * 回收。带诊断时上面的 cs_store 与 cs_flush_stores 已等过，这里不再
             * 多发指令。 */
            cs_flush_loads(&b);
            cs_store64(&b, zero, tiler_ptr, 0);
            cs_store64(&b, zero, tiler_ptr, 10 * 4);
            cs_store64(&b, zero, tiler_ptr, 12 * 4);
            cs_wait_slot(&b, SB_ID(LS));
            cs_flush_caches(&b, MALI_CS_FLUSH_MODE_NONE, MALI_CS_FLUSH_MODE_NONE,
                            MALI_CS_OTHER_FLUSH_MODE_INVALIDATE, flush_id,
                            cs_defer(SB_IMM_MASK, SB_ID(IMM_FLUSH)));
            cs_wait_slot(&b, SB_ID(IMM_FLUSH));
            cs_finish_fragment(&b, false, completed_top, completed_bottom,
                               cs_now());
         } else {
            cs_finish_fragment(&b, false, completed_top, completed_bottom,
                               cs_now());

            /* Zero out polygon list, completed_top and completed_bottom */
            cs_store64(&b, zero, tiler_ptr, 0);
            cs_store64(&b, zero, tiler_ptr, 10 * 4);
            cs_store64(&b, zero, tiler_ptr, 12 * 4);
         }

         cs_add64(&b, tiler_ptr, tiler_ptr, pan_size(TILER_CONTEXT));
         cs_add32(&b, td_count, td_count, -1);
      }

      /* 诊断：最后一次 FINISH_FRAGMENT 之后（块已交还）。 */
      if (diag_enabled)
         cs_store_state(&b, diag_round, PANVK_TILER_OOM_DIAG_REL(t_release),
                        MALI_CS_STATE_TIMESTAMP, cs_now());

      /* a 与 b：失效之前等写 0 落地（上游 eaf68f744b）。old 不等。 */
      if (order != PANVK_TILER_OOM_ORDER_OLD)
         cs_wait_slot(&b, SB_ID(LS));

      /* We need to flush the texture caches so future preloads see the new
       * content. */
      cs_flush_caches(&b, MALI_CS_FLUSH_MODE_NONE, MALI_CS_FLUSH_MODE_NONE,
                      MALI_CS_OTHER_FLUSH_MODE_INVALIDATE, flush_id,
                      cs_defer(SB_IMM_MASK, SB_ID(IMM_FLUSH)));

      cs_wait_slot(&b, SB_ID(IMM_FLUSH));
   }

   /* 程序的长度按实际写到的位置取。cs_function_end 为函数首尾的保存与恢复按
    * "每段两条、另加四条"预留并按 8 条对齐，实际首尾各先读保存区地址再等待，
    * 比预留多两条；函数体落在对齐余量不足两条的长度上时，handler.length 不含
    * 恢复寄存器的最后几条。片元子队列按这里返回的长度执行处理程序、按它排列各
    * 变体，长度不含这几条时被打断的命令流的暂存寄存器不能复原，后一个变体也会
    * 覆盖它们。函数从 handler_mem 的起点开始写。 */
   const uint32_t emitted_instrs = b.cur_chunk.pos;

   *valid = cs_is_valid(&b);
   cs_end(&b);
   cs_builder_fini(&b);
   *dump_region_size = handler.dump_size;

   return MAX2(handler.length, emitted_instrs) * sizeof(uint64_t);
}

/* 交接次序：缺省 b；开发板对照时由 PAN_WDDM_COHERENCY_DIAG 的 oom_order_old、
 * oom_order_a 选（两项都写按 old，kmod 进程里读一次，建设备之前设好）。 */
static enum panvk_tiler_oom_order
tiler_oom_order(struct panvk_device *dev)
{
#ifdef PAN_WDDM
   STATIC_ASSERT(PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_B ==
                 PANVK_TILER_OOM_ORDER_B);
   STATIC_ASSERT(PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_A ==
                 PANVK_TILER_OOM_ORDER_A);
   STATIC_ASSERT(PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_OLD ==
                 PANVK_TILER_OOM_ORDER_OLD);

   return (enum panvk_tiler_oom_order)pan_wddm_coherency_diag_oom_order(
      pan_wddm_kmod_coherency_diag(dev->kmod.dev));
#else
   (void)dev;
   return PANVK_TILER_OOM_ORDER_B;
#endif
}

static size_t
generate_tiler_oom_handler(struct panvk_device *dev,
                           struct cs_buffer handler_mem, bool has_zs_ext,
                           uint32_t rt_count, bool tracing_enabled,
                           enum panvk_tiler_oom_order order, bool *valid,
                           uint32_t *dump_region_size)
{
   return panvk_per_arch(cs_emit_tiler_oom_handler)(
      panthor_kmod_get_csif_props(dev->kmod.dev), dev->csf.sb.all_iters_mask,
      handler_mem, has_zs_ext, rt_count, tracing_enabled,
      PANVK_DEBUG(TILER_OOM_DIAG), order, valid, dump_region_size);
}

VkResult
panvk_per_arch(init_tiler_oom)(struct panvk_device *device)
{
   const bool tracing_enabled = PANVK_DEBUG(TRACE);
   const enum panvk_tiler_oom_order order = tiler_oom_order(device);
   VkResult result = panvk_priv_bo_create(
      device, PANVK_TILER_OOM_HANDLER_MAX_SIZE * 2 * MAX_RTS,
      panvk_device_adjust_internal_bo_flags(device, PAN_KMOD_BO_FLAG_WB_MMAP),
      VK_SYSTEM_ALLOCATION_SCOPE_DEVICE, &device->tiler_oom.handlers_bo);
   if (result != VK_SUCCESS)
      return result;

   for (uint32_t zs_ext = 0; zs_ext <= 1; zs_ext++) {
      for (uint32_t rt_count = 1; rt_count <= MAX_RTS; rt_count++) {
         uint32_t idx = get_tiler_oom_handler_idx(zs_ext, rt_count);
         /* 每个变体占一格固定大小的位置，程序之后的部分填 0（NOP），片元子队列
          * 按整格执行。做法同上游 panvk_vX_exception_handler.c 的
          * init_tiler_oom：各变体的长度不必相同，也不依赖构造器对函数长度的
          * 估算。 */
         size_t offset = idx * PANVK_TILER_OOM_HANDLER_MAX_SIZE;

         struct cs_buffer handler_mem = {
            .cpu = device->tiler_oom.handlers_bo->addr.host + offset,
            .gpu = device->tiler_oom.handlers_bo->addr.dev + offset,
            .capacity = PANVK_TILER_OOM_HANDLER_MAX_SIZE / sizeof(uint64_t),
         };

         uint32_t dump_region_size;
         bool valid;
         size_t handler_length =
            generate_tiler_oom_handler(device, handler_mem, zs_ext, rt_count,
                                       tracing_enabled, order, &valid,
                                       &dump_region_size);

         /* 程序超出一格时不能登记：片元子队列会执行到下一个变体或缓冲之外。 */
         if (!valid || handler_length > PANVK_TILER_OOM_HANDLER_MAX_SIZE) {
            return panvk_errorf(device, VK_ERROR_INITIALIZATION_FAILED,
                                "tiler OOM handler (zs_ext %u, rt_count %u, "
                                "tracing %u, order %s) takes %zu bytes, does "
                                "not fit in %u bytes",
                                zs_ext, rt_count, tracing_enabled,
                                panvk_tiler_oom_order_name(order),
                                handler_length,
                                PANVK_TILER_OOM_HANDLER_MAX_SIZE);
         }

         memset((uint8_t *)handler_mem.cpu + handler_length, 0,
                PANVK_TILER_OOM_HANDLER_MAX_SIZE - handler_length);
         device->dump_region_size[PANVK_SUBQUEUE_FRAGMENT] =
            MAX2(device->dump_region_size[PANVK_SUBQUEUE_FRAGMENT],
                 dump_region_size);
      }
   }

   device->tiler_oom.handler_stride = PANVK_TILER_OOM_HANDLER_MAX_SIZE;

   panvk_priv_bo_flush(device->tiler_oom.handlers_bo, 0,
                       pan_kmod_bo_size(device->tiler_oom.handlers_bo->bo));

   return result;
}
