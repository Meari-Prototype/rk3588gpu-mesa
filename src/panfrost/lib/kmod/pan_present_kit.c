/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D3D-PRES-BLT、D12-PRES-FLIP

/*
 * pan_present_kit.c -- Blt 类呈现的 GPU 拷贝程序：编译、排版与登记载荷（接口与
 * 用途见 pan_present_kit.h）。
 *
 * 本文件不建设备分配、不发 Escape：两个前端的分配方式不同（D3D 用户态驱动经
 * D3DDDI 回调，D3D12 用户态驱动经 PanVK 的内部 BO），这里只往调用方给的 CPU 映射
 * 写字节，地址取调用方给的 base_va。
 *
 * 编译步骤是 panfrost 的预处理、纹理早期降级、后处理、纹理晚期降级与
 * pan_shader_compile。Gallium panfrost 另有系统量与资源下标两步
 * （panfrost_nir_lower_sysvals、panfrost_nir_lower_res_indices），对这三个变体不改
 * 任何指令：着色器不读系统量（只读工作组号与组内号，Valhall 按预载寄存器给），
 * UBO 0 的资源句柄是 pan_res_handle(PAN_TABLE_UBO, 0) = 0。D3D12 用户态驱动不链
 * Gallium panfrost，因此两个前端都不调这两步；主机单测 PresentKitNir_test.c 按
 * 同一串步骤编译并核推入字数。
 *
 * 参数块走 FAU 的原因：内核只往 DMA 缓冲写 MOV48 / MOV32 / CALL。模板流把内核
 * 载入的指针变成 FAU_0 = (字数 << 56) | 参数块 VA，与 panfrost 对自身预编译计算
 * 内核的做法相同（src/gallium/drivers/panfrost/pan_precomp.c）。
 */

#include "pan_present_kit.h"

#include <assert.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rk3588gpu_wddm.h"   /* RKG_PRESENT_BLT_PARAMS（着色器读的参数块） */

#ifndef PAN_ARCH
#define PAN_ARCH 10
#endif
#if PAN_ARCH != 10
#error "pan_present_kit.c packs Valhall v10 descriptors only"
#endif

#include "genxml/gen_macros.h"
#include "genxml/cs_builder.h"
#include "pan_present_kit_cs.h"
#include "pan_present_kit_nir.h"
#include "panfrost/lib/pan_desc.h"
#include "panfrost/lib/pan_shader.h"
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/pan_nir.h"
#include "panfrost/model/pan_model.h"
#include "util/macros.h"
#include "util/ralloc.h"
#include "util/u_dynarray.h"

/* 着色器按写死的偏移读参数块（pan_present_kit_nir.h 的 0、8、16、20、24、28，转换
 * 变体另读 32～44 与偏移 48 的目的字节序），契约头一改就必须在这里编不过。 */
static_assert(sizeof(RKG_PRESENT_BLT_PARAMS) == PRESENT_KIT_PARAM_BYTES,
              "RKG_PRESENT_BLT_PARAMS must be PRESENT_KIT_PARAM_BYTES (64)");
static_assert(offsetof(RKG_PRESENT_BLT_PARAMS, SrcVa) == 0, "params.SrcVa at 0");
static_assert(offsetof(RKG_PRESENT_BLT_PARAMS, DstVa) == 8, "params.DstVa at 8");
static_assert(offsetof(RKG_PRESENT_BLT_PARAMS, SrcPitch) == 16,
              "params.SrcPitch at 16");
static_assert(offsetof(RKG_PRESENT_BLT_PARAMS, DstPitch) == 20,
              "params.DstPitch at 20");
static_assert(offsetof(RKG_PRESENT_BLT_PARAMS, Width) == 24, "params.Width at 24");
static_assert(offsetof(RKG_PRESENT_BLT_PARAMS, Height) == 28,
              "params.Height at 28");
static_assert(offsetof(RKG_PRESENT_BLT_PARAMS, Reserved) ==
                 PRESENT_KIT_ORDER_OFFSET,
              "params.Reserved must be at PRESENT_KIT_ORDER_OFFSET (48)");
static_assert(PRESENT_KIT_DST_ORDER_BGRA == RKG_PRESENT_BLT_ORDER_BGRA &&
                 PRESENT_KIT_DST_ORDER_RGBA == RKG_PRESENT_BLT_ORDER_RGBA,
              "byte-order words must match the contract header");

/* 排版的对齐与内核的派生式用同一个数。 */
#define PRESENT_KIT_ALIGN 64u
static_assert(PRESENT_KIT_ALIGN == RKG_PRESENT_BLT_TEMPLATE_ALIGN,
              "layout alignment must match the kernel's derivation");
static_assert(PAN_PRESENT_KIT_ALLOC_BYTES % 4096u == 0u,
              "the kit allocation must be whole pages");

/* 参数块的 64 位字数：64 B / 8 = 8，写进 FAU_0 的高 8 位。 */
#define PRESENT_KIT_FAU_WORDS (PRESENT_KIT_PARAM_BYTES / 8u)

static void
kit_log(pan_present_kit_log_fn log, void *ctx, const char *fmt, ...)
   PRINTFLIKE(3, 4);

static void
kit_log(pan_present_kit_log_fn log, void *ctx, const char *fmt, ...)
{
   char line[512];
   va_list ap;

   if (log == NULL)
      return;
   va_start(ap, fmt);
   vsnprintf(line, sizeof(line), fmt, ap);
   va_end(ap);
   log(ctx, line);
}

/* 变体的日志名（英文，进程序输出）。 */
static const char *
kit_variant_name(unsigned variant)
{
   switch (variant) {
   case PRESENT_KIT_VARIANT_SWAP_RB:
      return "R/B swap";
   case PRESENT_KIT_VARIANT_CONV10:
      return "10-bit convert";
   default:
      return "straight";
   }
}

/* 这一个变体要参数块的推入常量盖到哪个字节：普通与红蓝交换读到偏移 28 的
 * Height，即 32 字节；转换变体另读偏移 48 的目的字节序，要盖满 52 字节。FAU 从
 * 参数块地址起整块载入，编译器只推着色器读过的字；推的字数不够，说明中间留了
 * 空档，偏移 48 会映到错的 FAU 槽上。 */
static unsigned
kit_push_needed_bytes(unsigned variant)
{
   return variant == PRESENT_KIT_VARIANT_CONV10 ? PRESENT_KIT_ORDER_OFFSET + 4u
                                                : PRESENT_KIT_PARAM_BYTES / 2u;
}

/* 同 panfrost 的 panfrost_ftz_mode：计算程序不用浮点，两个 ftz 位都是 0，落在
 * "保留非规格化数"。 */
static enum mali_flush_to_zero_mode
kit_ftz_mode(const struct pan_shader_info *info)
{
   if (info->ftz_fp32 || info->ftz_fp16)
      return MALI_FLUSH_TO_ZERO_MODE_DX11;
   return MALI_FLUSH_TO_ZERO_MODE_PRESERVE_SUBNORMALS;
}

struct kit_compiled {
   struct util_dynarray binary;
   struct pan_shader_info info;
};

/* 编一个变体。失败写原因并回 false，binary 已释放。 */
static bool
kit_compile(nir_shader *nir, uint32_t gpu_id, unsigned variant,
            struct kit_compiled *out, pan_present_kit_log_fn log, void *ctx)
{
   struct pan_compile_inputs inputs = {
      .gpu_id = gpu_id,
      .gpu_variant = 0,
      .robust_descriptors = true,
      /* 参数块走 FAU。 */
      .pushable_ubos = BITFIELD_BIT(0),
   };
   const char *what = kit_variant_name(variant);
   unsigned pushed_bytes, needed_bytes;
   nir_shader *s;

   memset(out, 0, sizeof(*out));
   out->binary = UTIL_DYNARRAY_INIT;

   s = nir_shader_clone(NULL, nir);
   if (s == NULL) {
      kit_log(log, ctx, "present kit: %s: cloning the NIR shader failed; not "
              "building the copy program", what);
      return false;
   }
   pan_preprocess_nir(s, gpu_id);
   pan_nir_lower_texture_early(s, gpu_id);
   pan_postprocess_nir(s, gpu_id);
   pan_nir_lower_texture_late(s, gpu_id);

   if (!s->info.first_ubo_is_default_ubo) {
      kit_log(log, ctx, "present kit: %s: NIR lost first_ubo_is_default_ubo; "
              "not building the copy program", what);
      ralloc_free(s);
      return false;
   }

   pan_shader_compile(s, &inputs, &out->binary, &out->info);
   ralloc_free(s);

   /* 参数块要整块落进 FAU 的推入常量：push.count 是 32 位字的个数。只看推入的
    * 字数：UBO 读降成 FAU 是后端 IR 做的，NIR 里那条 load_ubo 不会被删掉，数它
    * 没有意义（src/panfrost/compiler/bifrost/bi_opt_push_ubo.c）。 */
   pushed_bytes = out->info.push.count * 4u;
   needed_bytes = kit_push_needed_bytes(variant);
   if (pushed_bytes < needed_bytes) {
      kit_log(log, ctx, "present kit: %s: params not fully pushed to FAU "
              "(push.count=%u words = %u B, %u B needed); not building the "
              "copy program", what, out->info.push.count, pushed_bytes,
              needed_bytes);
      util_dynarray_fini(&out->binary);
      return false;
   }
   if (out->binary.size == 0) {
      kit_log(log, ctx, "present kit: %s: pan_shader_compile produced 0 bytes; "
              "not building the copy program", what);
      util_dynarray_fini(&out->binary);
      return false;
   }
   if (out->info.tls_size != 0 || out->info.wls_size != 0) {
      /* 没有栈与共享内存的着色器才不用另给 scratchpad 与共享内存。 */
      kit_log(log, ctx, "present kit: %s: tls_size=%u wls_size=%u (expected "
              "0/0); not building the copy program", what, out->info.tls_size,
              out->info.wls_size);
      util_dynarray_fini(&out->binary);
      return false;
   }
   return true;
}

/* 编译好的三个变体与排版要用的两项 CSIF 取值（pan_present_kit.h 的
 * pan_present_kit_compile）。 */
struct pan_present_kit_program {
   uint32_t gpu_id;
   uint32_t cs_reg_count;
   uint32_t param_reg;
   unsigned compiled_count;
   struct kit_compiled compiled[PAN_PRESENT_KIT_VARIANTS];
};

void
pan_present_kit_program_free(struct pan_present_kit_program *program)
{
   unsigned i;

   if (program == NULL)
      return;
   for (i = 0; i < program->compiled_count; i++)
      util_dynarray_fini(&program->compiled[i].binary);
   free(program);
}

struct pan_present_kit_program *
pan_present_kit_compile(uint32_t gpu_id, uint32_t cs_reg_count,
                        uint32_t unpreserved_cs_reg_count,
                        pan_present_kit_log_fn log, void *log_ctx)
{
   const nir_shader_compiler_options *options;
   struct pan_present_kit_program *program;
   unsigned i;

   if (pan_arch(gpu_id) != 10) {
      kit_log(log, log_ctx, "present kit: gpu_id=0x%08x is arch %u, this copy "
              "program is only built for arch 10 (Mali-G610)", gpu_id,
              pan_arch(gpu_id));
      return NULL;
   }
   /* 参数指针的那一对寄存器：内核按 cs_reg_count − unpreserved_cs_reg_count 算
    * （driver/jobseq.c 的 JsParamsFromCsif），保留下来的寄存器放不下这一对时内核
    * 同样拒，这里先放弃。 */
   if (unpreserved_cs_reg_count < 4 ||
       unpreserved_cs_reg_count + 2 > cs_reg_count) {
      kit_log(log, log_ctx, "present kit: CSIF props unusable: cs_reg_count=%u "
              "unpreserved_cs_reg_count=%u (need unpreserved >= 4 and "
              "cs_reg_count - unpreserved >= 2); not building the copy program",
              cs_reg_count, unpreserved_cs_reg_count);
      return NULL;
   }

   options = pan_get_nir_shader_compiler_options(pan_arch(gpu_id));
   if (options == NULL) {
      kit_log(log, log_ctx, "present kit: panfrost gave no NIR compiler options "
              "for arch %u; not building the copy program", pan_arch(gpu_id));
      return NULL;
   }

   program = calloc(1, sizeof(*program));
   if (program == NULL) {
      kit_log(log, log_ctx, "present kit: allocating %u bytes for the compiled "
              "copy program failed; not building the copy program",
              (unsigned)sizeof(*program));
      return NULL;
   }
   program->gpu_id = gpu_id;
   program->cs_reg_count = cs_reg_count;
   program->param_reg = cs_reg_count - unpreserved_cs_reg_count;

   for (i = 0; i < PAN_PRESENT_KIT_VARIANTS; i++) {
      nir_shader *nir = PresentKitBuildNir(NULL, options, i);
      bool compiled_ok;

      if (nir == NULL) {
         kit_log(log, log_ctx, "present kit: %s: building the NIR shader "
                 "failed; not building the copy program", kit_variant_name(i));
         pan_present_kit_program_free(program);
         return NULL;
      }
      nir_validate_shader(nir, "present copy program");
      compiled_ok =
         kit_compile(nir, gpu_id, i, &program->compiled[i], log, log_ctx);
      ralloc_free(nir);
      if (!compiled_ok) {
         pan_present_kit_program_free(program);
         return NULL;
      }
      program->compiled_count = i + 1;
   }
   return program;
}

bool
pan_present_kit_layout(const struct pan_present_kit_program *program,
                       uint64_t base_va, void *cpu, uint32_t alloc_size,
                       struct pan_present_kit *out, pan_present_kit_log_fn log,
                       void *log_ctx)
{
   uint64_t instrs[PAN_PRESENT_KIT_VARIANTS][PAN_PRESENT_KIT_TPL_INSTRS_MAX];
   const struct kit_compiled *compiled;
   unsigned i, param_reg;
   uint32_t gpu_id, cs_reg_count;
   uint8_t *bytes = cpu;
   uint32_t off;
   bool ok = false;

   if (out == NULL)
      return false;
   memset(out, 0, sizeof(*out));
   if (program == NULL ||
       program->compiled_count != PAN_PRESENT_KIT_VARIANTS) {
      kit_log(log, log_ctx, "present kit: no compiled copy program to lay out "
              "(program=%p, %u of %u variants); not building the copy program",
              (const void *)program,
              program != NULL ? program->compiled_count : 0u,
              PAN_PRESENT_KIT_VARIANTS);
      return false;
   }
   if (cpu == NULL || base_va == 0 || alloc_size == 0) {
      kit_log(log, log_ctx, "present kit: no allocation to lay out the copy "
              "program in (cpu=%p va=0x%llx size=%u); not building the copy "
              "program", cpu, (unsigned long long)base_va, alloc_size);
      return false;
   }
   compiled = program->compiled;
   gpu_id = program->gpu_id;
   cs_reg_count = program->cs_reg_count;
   param_reg = program->param_reg;

   out->gpu_id = gpu_id;
   out->base_va = base_va;
   out->alloc_size = alloc_size;

   /* 排版：代码 → SHADER_PROGRAM → LOCAL_STORAGE → 模板流，逐项 64 B 对齐。建模板
    * 流要用的几项（WG_SIZE 打包字、参数块字数、工作组大小、红蓝交换标志）在同一步
    * 填好，模板流在下面按它们建。 */
   off = 0;
   for (i = 0; i < PAN_PRESENT_KIT_VARIANTS; i++) {
      struct pan_present_kit_variant *v = &out->variant[i];
      struct mali_compute_size_workgroup_packed wg;

      v->code_size = (uint32_t)compiled[i].binary.size;
      v->code_va = base_va + off;
      off += ALIGN_POT(v->code_size, PRESENT_KIT_ALIGN);
      v->work_reg_count = compiled[i].info.work_reg_count;
      v->group_size = PRESENT_KIT_GROUP_SIZE;
      v->push_words = PRESENT_KIT_FAU_WORDS;
      v->push_count = compiled[i].info.push.count;
      v->swap_rb = i == PRESENT_KIT_VARIANT_SWAP_RB;

      memset(&wg, 0, sizeof(wg));
      pan_pack(&wg, COMPUTE_SIZE_WORKGROUP, cfg) {
         cfg.workgroup_size_x = PRESENT_KIT_GROUP_SIZE;
         cfg.workgroup_size_y = 1;
         cfg.workgroup_size_z = 1;
         cfg.allow_merging_workgroups =
            compiled[i].info.cs.allow_merging_workgroups;
      }
      v->wg_size_word = wg.opaque[0];
   }
   for (i = 0; i < PAN_PRESENT_KIT_VARIANTS; i++) {
      out->variant[i].spd_va = base_va + off;
      off += ALIGN_POT(pan_size(SHADER_PROGRAM), PRESENT_KIT_ALIGN);
   }
   for (i = 0; i < PAN_PRESENT_KIT_VARIANTS; i++) {
      out->variant[i].tsd_va = base_va + off;
      off += ALIGN_POT(pan_size(LOCAL_STORAGE), PRESENT_KIT_ALIGN);
   }

   /* 模板流排在描述符之后，逐项 64 B 对齐；第三段（10 位转换）紧跟红蓝交换那段
    * 之后：内核不收它的地址，按 SwapVa + align64(SwapSize) 派生。 */
   for (i = 0; i < PAN_PRESENT_KIT_VARIANTS; i++) {
      const struct pan_present_kit_variant *v = &out->variant[i];
      struct PresentKitCsArgs a;
      uint32_t size;

      memset(&a, 0, sizeof(a));
      a.nr_regs = cs_reg_count;
      a.param_reg = param_reg;
      a.spd_va = v->spd_va;
      a.tsd_va = v->tsd_va;
      a.wg_size_word = v->wg_size_word;
      a.fau_words = PRESENT_KIT_FAU_WORDS;
      size = PresentKitCsBuild(&a, instrs[i], PAN_PRESENT_KIT_TPL_INSTRS_MAX);
      if (size == 0) {
         kit_log(log, log_ctx, "present kit: %s template stream: cs_builder ran "
                 "out of space (capacity %u instructions, regs 0-%u of %u); not "
                 "building the copy program", kit_variant_name(i),
                 PAN_PRESENT_KIT_TPL_INSTRS_MAX, param_reg - 1, cs_reg_count);
         goto out;
      }
      if (size > RKG_PRESENT_BLT_TEMPLATE_MAX) {
         kit_log(log, log_ctx, "present kit: %s template stream is %u bytes, the "
                 "contract allows at most %u; not building the copy program",
                 kit_variant_name(i), size, RKG_PRESENT_BLT_TEMPLATE_MAX);
         goto out;
      }
      out->tpl[i].size = size;
      out->tpl[i].va = base_va + off;
      off += ALIGN_POT(size, PRESENT_KIT_ALIGN);
   }
   if (out->tpl[2].va != pan_present_kit_conv_va(out->tpl[1].va,
                                                 out->tpl[1].size)) {
      kit_log(log, log_ctx, "present kit: 10-bit convert template at 0x%llx does "
              "not follow the swap stream (0x%llx+%u aligned to %u) as the "
              "kernel derives it; not building the copy program",
              (unsigned long long)out->tpl[2].va,
              (unsigned long long)out->tpl[1].va, out->tpl[1].size,
              PRESENT_KIT_ALIGN);
      goto out;
   }
   if (off > alloc_size) {
      kit_log(log, log_ctx, "present kit: %u bytes of code, descriptors and "
              "template streams do not fit in %u bytes; not building the copy "
              "program", off, alloc_size);
      goto out;
   }

   /* 写字节：机器码、两个描述符、模板流。 */
   memset(bytes, 0, alloc_size);
   for (i = 0; i < PAN_PRESENT_KIT_VARIANTS; i++) {
      const struct pan_present_kit_variant *v = &out->variant[i];

      memcpy(bytes + (v->code_va - base_va), compiled[i].binary.data,
             v->code_size);

      /* SHADER_PROGRAM：与 panfrost 的 prepare_shader 对计算程序填的字段一致。 */
      pan_pack((struct mali_shader_program_packed *)(bytes +
                                                     (v->spd_va - base_va)),
               SHADER_PROGRAM, cfg) {
         cfg.stage = MALI_SHADER_STAGE_COMPUTE;
         cfg.register_allocation =
            pan_register_allocation(compiled[i].info.work_reg_count);
         cfg.binary = v->code_va;
         cfg.preload.r48_r63 = (compiled[i].info.preload >> 48);
         cfg.flush_to_zero_mode = kit_ftz_mode(&compiled[i].info);
      }

      /* LOCAL_STORAGE：tls 与 wls 都是 0（编译时核过）。panfrost 的
       * GENX(pan_emit_tls) 在 wls.size == 0 时显式写
       * wls_instances = MALI_LOCAL_STORAGE_NO_WORKGROUP_MEM（src/panfrost/lib/
       * pan_desc.c），整份描述符因此不是全 0，按同一写法打。 */
      pan_pack((struct mali_local_storage_packed *)(bytes +
                                                    (v->tsd_va - base_va)),
               LOCAL_STORAGE, cfg) {
         cfg.wls_instances = MALI_LOCAL_STORAGE_NO_WORKGROUP_MEM;
      }
   }
   for (i = 0; i < PAN_PRESENT_KIT_VARIANTS; i++) {
      memcpy(bytes + (out->tpl[i].va - base_va), instrs[i], out->tpl[i].size);
   }

   out->used_bytes = off;
   out->ready = true;
   kit_log(log, log_ctx, "present kit: ready gpu_id=0x%08x va=0x%llx variants=%u "
           "group=%u words=%u push=%u/%u/%uw regs=%u/%u/%u code=%u/%u/%u B "
           "template=0x%llx+%u/0x%llx+%u/0x%llx+%u B", gpu_id,
           (unsigned long long)base_va, PAN_PRESENT_KIT_VARIANTS,
           PRESENT_KIT_GROUP_SIZE, PRESENT_KIT_FAU_WORDS,
           out->variant[0].push_count, out->variant[1].push_count,
           out->variant[2].push_count, out->variant[0].work_reg_count,
           out->variant[1].work_reg_count, out->variant[2].work_reg_count,
           out->variant[0].code_size, out->variant[1].code_size,
           out->variant[2].code_size, (unsigned long long)out->tpl[0].va,
           out->tpl[0].size, (unsigned long long)out->tpl[1].va,
           out->tpl[1].size, (unsigned long long)out->tpl[2].va,
           out->tpl[2].size);
   ok = true;

out:
   if (!ok)
      memset(out, 0, sizeof(*out));
   return ok;
}

const char *
pan_present_kit_fill_reg(const struct pan_present_kit *kit,
                         RKG_PRESENT_BLT_REG *out)
{
   memset(out, 0, sizeof(*out));
   if (kit == NULL || !kit->ready)
      return "no copy program was built";

   out->Magic = RKG_PRESENT_BLT_REG_MAGIC;
   /* 第 2 版让内核收 10 位源的帧；老内核不认第 2 版时会拒。 */
   out->Version = (uint16_t)RKG_PRESENT_BLT_REG_VERSION_2;
   out->SrcFormat = (uint16_t)21;   /* D3DDDIFMT_A8R8G8B8，见头文件 */
   out->Flags = 0;
   out->GroupSize = PRESENT_KIT_GROUP_SIZE;
   /* 模板流不绑定队列：内核在哪条队列上 CALL 就在哪条上运行。 */
   out->QueueIndex = 0;
   out->TemplateSize = kit->tpl[0].size;
   out->SwapSize = kit->tpl[1].size;
   out->Reserved = kit->tpl[2].size;   /* 第 2 版：转换模板流的长度 */
   out->TemplateVa = kit->tpl[0].va;
   out->SwapVa = kit->tpl[1].va;       /* 转换流的地址由内核按它派生 */

   if (out->TemplateVa == 0 || out->SwapVa == 0)
      return "template stream GPU address is 0";
   if (out->TemplateSize == 0 || out->SwapSize == 0 || out->Reserved == 0 ||
       out->TemplateSize > RKG_PRESENT_BLT_TEMPLATE_MAX ||
       out->SwapSize > RKG_PRESENT_BLT_TEMPLATE_MAX ||
       out->Reserved > RKG_PRESENT_BLT_TEMPLATE_MAX)
      return "template stream length out of range";
   if (pan_present_kit_conv_va(out->SwapVa, out->SwapSize) != kit->tpl[2].va)
      return "convert stream is not at the derived address";
   return NULL;
}
