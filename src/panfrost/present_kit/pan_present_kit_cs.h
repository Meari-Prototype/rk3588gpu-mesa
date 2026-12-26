/*
 * pan_present_kit_cs.h -- GPU 交帧拷贝程序的模板流（内核每个子矩形
 * CALL 一次的那段 CSF 指令）。两个前端共用的拷贝程序（pan_present_kit.c）与主机单测共用此头。
 *
 * 包含之前先 #define PAN_ARCH 10 并包含 genxml/cs_builder.h：指令编码只有
 * v10（Mali-G610）一份。
 *
 * 顺序照 panfrost 自己起一次计算作业的 CSF 分支（pan_precomp.c），
 * 结尾照 panfrost 每批末尾（pan_csf.c 的 csf_emit_batch_end）写回缓存：
 *   SET_SB_ENTRY(端点 2) → 参数块 +32 的三个字载入 JOB_SIZE_X/Y/Z → 等装载 →
 *   FAU_0 = (字数 << 56) | 参数块 VA → SPD_0 / TSD_0 / WG_SIZE / 作业偏移 /
 *   SRT_0 → RUN_COMPUTE → 等端点 → 写回 L2 与 LS 缓存 → 等写回。
 * 与 panfrost 的差别：工作组数与参数指针来自内核写的参数块，不走立即数。
 *
 * SPDX-License-Identifier: MIT
 */
// 文档：D3D-PRES-BLT
#ifndef PAN_PRESENT_KIT_CS_H
#define PAN_PRESENT_KIT_CS_H

#if !defined(PAN_ARCH) || PAN_ARCH != 10
#error "pan_present_kit_cs.h: define PAN_ARCH 10 and include genxml/cs_builder.h first"
#endif

#include <stdint.h>
#include <string.h>

/* 装载/写入用的记分板槽：panfrost 的 cs_builder 配置里 ls_sb_slot = 0
 * （pan_csf.c）。参数块的三个字载入 JOB_SIZE_* 之后要等这一槽再起计算；
 * 结尾的缓存写回也在这一槽上发信号再等，同 csf_emit_batch_end。 */
#define PRESENT_KIT_LS_SB 0u

/* 端点记分板槽：panfrost 每批开始在同一个槽上选端点（csf_init_batch 的
 * cs_select_endpoint_sb(b, 2)，pan_csf.c），本模板写同一个值，改的是同一份
 * 队列常驻状态，值一致才不会影响应用自己的批次。 */
#define PRESENT_KIT_EP_SB 2u

/* 建一段模板流要的全部输入。nr_regs 与 param_reg 取自 CSIF（cs_reg_count 与
 * cs_reg_count − unpreserved_cs_reg_count，本板 96 与 92），与内核 jobseq.c 的
 * JsParamsFromCsif 同源；其余三项取自这个变体的排版。 */
struct PresentKitCsArgs
{
   unsigned nr_regs;        /* CS 寄存器总数 */
   unsigned param_reg;      /* 内核放参数块指针的寄存器对的低号（本板 92） */
   uint64_t spd_va;         /* SHADER_PROGRAM 描述符 */
   uint64_t tsd_va;         /* LOCAL_STORAGE 描述符 */
   uint32_t wg_size_word;   /* COMPUTE_SIZE_WORKGROUP 打包字 */
   uint32_t fau_words;      /* 参数块的 64 位字数，装进 FAU_0 的高 8 位 */
};

/* 构造一个寄存器 cs_index。内核保留的那一两个寄存器超出 cs_builder 认的可用上界
 * （cs_reg_tuple 的 assert，cs_builder.h），读它们只能按结构体直接构造。 */
static inline struct cs_index
PresentKitCsReg(unsigned reg, unsigned size)
{
   struct cs_index idx;

   memset(&idx, 0, sizeof(idx));
   idx.type = CS_INDEX_REGISTER;
   idx.size = (uint8_t)size;
   idx.reg = (uint8_t)reg;
   return idx;
}

/* 建一段模板流写进 out（容量 out_instrs 条 64 位指令），回字节数；cs_builder
 * 空间不够时回 0（原因由调用方写日志）。模板流不引用自己的地址，所以可以建在
 * 本地缓冲里、之后再定 GPU VA。 */
static inline uint32_t
PresentKitCsBuild(const struct PresentKitCsArgs *a, uint64_t *out,
                  uint32_t out_instrs)
{
   struct cs_builder b;
   struct cs_builder_conf conf;
   const struct cs_buffer root = {out, 0, out_instrs};
   struct cs_index params;
   struct cs_index flush_id;
   uint32_t size;

   memset(&conf, 0, sizeof(conf));
   conf.nr_registers = (uint8_t)a->nr_regs;
   /* cs_builder 按 "reg + size ≤ nr_registers − nr_kernel_registers" 核可用上界。
    * 内核保留了寄存器文件顶部的 unpreserved 个（param_reg，本板 92～95），
    * 模板只读其中的参数块指针那一对、从不写它，所以这里填内核真正保留的个数。 */
   conf.nr_kernel_registers = (uint8_t)(a->nr_regs - a->param_reg);
   conf.ls_sb_slot = PRESENT_KIT_LS_SB;

   memset(out, 0, out_instrs * sizeof(*out));
   cs_builder_init(&b, &conf, root);

   /* 端点记分板：v10 的 SET_SB_ENTRY 同时把"其它"槽设成 ls_sb_slot，所以两处取
    * 值要与 panfrost 每批开始写的那个一致（见 PRESENT_KIT_EP_SB 的说明）。 */
   cs_select_endpoint_sb(&b, PRESENT_KIT_EP_SB);

   /* 参数块指针那一对由内核的 MOV48 填，落在 cs_builder 的可用上界之上：只能按
    * 结构体构造，不写它。 */
   params = PresentKitCsReg(a->param_reg, 2);

   /* 1. 工作组数：参数块偏移 32 的三个 32 位字（GroupCountX/Y/Z）→ COMPUTE 的
    *    JOB_SIZE_X/Y/Z（37、38、39）。载入是异步的，读这三项之前等装载记分板。 */
   cs_load_to(&b, cs_sr_reg_tuple(&b, COMPUTE, JOB_SIZE_X, 3), params,
              BITFIELD_MASK(3), 32);
   cs_wait_slot(&b, PRESENT_KIT_LS_SB);

   /* 2. 参数指针：FAU_0 = (字数 << 56) | 参数块 VA。VA 的高 32 位 OR 上字数等价于
    *    加 (字数 << 24)，低 32 位直接搬；参数块 VA 一定在 48 位以内，不会进位。 */
   cs_add32(&b, cs_sr_reg32(&b, COMPUTE, FAU_0), PresentKitCsReg(a->param_reg, 1), 0);
   cs_add32(&b, cs_sr_reg32(&b, COMPUTE, FAU_0 + 1),
            PresentKitCsReg(a->param_reg + 1, 1),
            (int32_t)(a->fau_words << 24));

   /* 3. 着色器指针与规格。SRT_0 = 0：本程序没有资源表（同 pan_precomp.c）。 */
   cs_move64_to(&b, cs_sr_reg64(&b, COMPUTE, SPD_0), a->spd_va);
   cs_move64_to(&b, cs_sr_reg64(&b, COMPUTE, TSD_0), a->tsd_va);
   cs_move32_to(&b, cs_sr_reg32(&b, COMPUTE, WG_SIZE), a->wg_size_word);
   cs_move32_to(&b, cs_sr_reg32(&b, COMPUTE, GLOBAL_ATTRIBUTE_OFFSET), 0);
   cs_move32_to(&b, cs_sr_reg32(&b, COMPUTE, JOB_OFFSET_X), 0);
   cs_move32_to(&b, cs_sr_reg32(&b, COMPUTE, JOB_OFFSET_Y), 0);
   cs_move32_to(&b, cs_sr_reg32(&b, COMPUTE, JOB_OFFSET_Z), 0);
   cs_move64_to(&b, cs_sr_reg64(&b, COMPUTE, SRT_0), 0);

   /* 4.计算：每个任务一个工作组、沿 X 轴，总组数由三个 JOB_SIZE 给。 */
   cs_run_compute(&b, 1, MALI_TASK_AXIS_X, cs_shader_res_sel(0, 0, 0, 0));

   /* 5. 等这次计算在端点记分板完成。 */
   cs_wait_slot(&b, PRESENT_KIT_EP_SB);

   /* 6. 把拷出的像素从 GPU 缓存写回内存，再回到内核的 CALL 之后。
    *    目的表面在系统内存里，GPU 侧按回写缓存映射；内核在 CALL 返回后报这一帧
    *    完成，系统随即读这块表面。不写回时读到的是上一帧留在内存里的内容：开发板
    *    只交一帧时屏上落后一帧，WPF 窗口一直黑。环序言只在作业开头写回，作业末尾
    *    不写，所以写回要由命令流自己做，panfrost 与 panvk 都在每批末尾做。
    *    写法同 csf_emit_batch_end：flush_id = 0 表示无条件，在装载槽上发信号再等。
    *    other 不动：本程序不经纹理等只读缓存。flush_id 借 JOB_SIZE_X：计算已做完，
    *    这个寄存器本来就由本模板写，不多碰应用的寄存器。 */
   flush_id = cs_sr_reg32(&b, COMPUTE, JOB_SIZE_X);
   cs_move32_to(&b, flush_id, 0);
   cs_flush_caches(&b, MALI_CS_FLUSH_MODE_CLEAN, MALI_CS_FLUSH_MODE_CLEAN,
                   MALI_CS_OTHER_FLUSH_MODE_NONE, flush_id,
                   cs_defer(0, PRESENT_KIT_LS_SB));
   cs_wait_slot(&b, PRESENT_KIT_LS_SB);

   cs_end(&b);
   if (!cs_is_valid(&b)) {
      cs_builder_fini(&b);
      return 0;
   }
   size = cs_root_chunk_size(&b);
   cs_builder_fini(&b);
   return size;
}

#endif /* PAN_PRESENT_KIT_CS_H */
