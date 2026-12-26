/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * ShaderTestHarness.h -- 着色器翻译链单测的公共基座。
 *
 * 假 pipe_screen 与整链：D3D10 token 流（DDI 收到的 pCode）→
 * Shader_tgsi_translate → TGSI 结构检查（相对寻址的临时寄存器必须落在带
 * ArrayID 的数组里）→ tgsi_to_nir（假屏的 nir_options / caps 取 panfrost v10
 * 的值）→ nir_validate_shader → panfrost 的 create_shader_state 两段 NIR 步骤
 * → pan_shader_compile（Valhall v10，Mali-G610）。
 *
 * 假屏、整链和 RESULT 行用到的结果结构从 ShaderTGSI_test.c 抽出，两个单测
 * 程序共用。用例、判据和输出格式留在各自的 *_test.c 里。
 * 文档：D11-SM5-CORP
 */

#ifndef SHADER_TEST_HARNESS_H
#define SHADER_TEST_HARNESS_H

#include <stdio.h>

#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "ShaderTGSI.h"
#include "nir/tgsi_to_nir.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "tgsi/tgsi_parse.h"
#include "util/macros.h"
#include "util/mesa-sha1.h"
#include "util/u_prim.h"

#include "gallium/drivers/panfrost/pan_gs.h"
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/pan_nir.h"

/* 系统值表、资源表编号、脏位与 panfrost 着色器各步的入口（panfrost_nir_lower_sysvals、
 * panfrost_nir_lower_res_indices、panfrost_nir_retype_tgsi_vs_inputs 等）都取驱动自己的
 * 头：单测走的是驱动建状态与编变体的同一组函数，声明与常量不另抄一份。pan_tess.h
 * 同样包含这个头。 */
#include "gallium/drivers/panfrost/pan_context.h"

#define TEST_GPU_ID 0xa8670000u   /* Mali-G610（RK3588），pan_arch() = 10 */

/* 假屏：tgsi_to_nir 只读 nir_options / caps / shader_caps / finalize_nir
 * （panfrost 没有 finalize_nir，走 ttn_optimize_nir）。 */
extern struct pipe_screen g_screen;
void init_screen(void);

extern bool g_print_tgsi;
extern bool g_print_nir;
extern unsigned g_failures;
/* VS 另编一个软件变体（RK_GS=1 时驱动对每个 VS 都编，pan_gs.c） */
extern bool g_vs_sw;
/* 按 key.fs.dual_src_blend = true 编 FS（混合态 rt0 读 SRC1） */
extern bool g_dual_src;
/* 文件重放时按 key.fs.clip_plane_enable 编 FS；缺省为 0，不影响既有语料。 */
extern unsigned g_fs_clip_plane_enable;
/* 按 key.vs.mirror_strip 编 VS 的光栅化变体：要删的寄存器另写份 GENERIC[r] 的掩码
 *（驱动由 panfrost_vs_key_mirror_strip 按片段着色器的输入算）。缺省为 0，此时
 * 不删除任何寄存器。 */
extern uint32_t g_vs_mirror_strip;
/* 定向像素与几何着色器用例的 DDI 输入输出签名；缺省为 NULL，保持文件重放原行为。 */
extern const D3D10DDIARG_STAGE_IO_SIGNATURES *g_ps_signatures;

#define CHECK(cond, ...)                                                      \
   do {                                                                       \
      if (!(cond)) {                                                          \
         fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);      \
         fprintf(stderr, __VA_ARGS__);                                        \
         fprintf(stderr, "\n");                                               \
         ++g_failures;                                                        \
      }                                                                       \
   } while (0)

struct tgsi_stats {
   unsigned arrays;
   unsigned temp_ind_reads, temp_ind_writes;
   unsigned imm_ind_reads;
   unsigned bad_temp_ind;     /* 相对寻址的临时寄存器不在带 ArrayID 的数组里 */
};

struct nir_stats {
   unsigned ind_loads, ind_stores;   /* 临时变量上非常量下标的 load/store_deref */
   unsigned out_stores;              /* 输出变量上的 store_deref */
   unsigned out_stores_in_cf;        /* 其中不在函数顶层（在 if / loop 里）的 */
   unsigned in_loads;                /* 输入变量上的 load_deref */
   unsigned cont_jumps;              /* nir_jump_continue 个数 */
   unsigned cont_min_loop_depth;     /* 其中最小的祖先 nir_loop 层数 */
   unsigned max_loop_depth;          /* 所有块的最大 nir_loop 嵌套层数 */
   /* tgsi_to_nir 之后的 tex 指令按 op 计数，及相关 intrinsic / 变量位 */
   unsigned tex_tg4, tex_tg4_offset, tex_lod, tex_txf_ms, tex_samples;
   unsigned tex_cube_array;          /* sampler_dim = CUBE 且 is_array 的 tex */
   unsigned sample_id;               /* load_sample_id（SV_SampleIndex） */
   unsigned prim_id;                 /* load_primitive_id（SV_PrimitiveID 作系统值读） */
   unsigned in_primid_loads;         /* 输入变量 VARYING_SLOT_PRIMITIVE_ID 上的 load_deref */
   unsigned raster_cb;               /* 读 CB D3D10UMD_RASTER_CB_SLOT 的 load_ubo（"rasterizer"） */
   unsigned in_centroid, in_sample;  /* FS 输入变量带 centroid / sample 位的个数 */
   unsigned out_sample_mask;         /* FS 输出 FRAG_RESULT_SAMPLE_MASK（oMask） */
   bool sample_shading;              /* info.fs.uses_sample_shading */
   unsigned clip_distance_count, cull_distance_count;
   unsigned clip_input_mask, clip_output_mask; /* bit 0/1 = CLIP_DIST0/1 */
   uint32_t generic_input_mask;      /* 输入变量 VARYING_SLOT_VAR0 + r 的位 r（r < 32） */
   /* 计算阶段。workgroup_size 是 nir->info.workgroup_size；
    * 屏障按 nir_intrinsic_barrier 的下标统计（一条 sync 可以只落成一条屏障）。 */
   unsigned workgroup_size[3];
   bool workgroup_size_variable;
   unsigned barriers;                /* 屏障条数 */
   unsigned barrier_exec;            /* 执行范围是工作组的条数 */
   unsigned barrier_shared;          /* memory_modes 含共享内存的条数 */
   unsigned barrier_global;          /* memory_modes 含全局内存的条数 */
   unsigned barrier_mem_scope;       /* memory_scope 的最大值（SCOPE_*） */
   unsigned local_invocation_id;     /* load_local_invocation_id 个数（SV_GroupThreadID） */
   unsigned workgroup_id;            /* load_workgroup_id 个数（SV_GroupID） */
   /* 组内共享内存。shared_size 是 nir->info.shared_size；
    * 四个计数按 intrinsic 名分别统计。 */
   unsigned shared_size;
   unsigned load_shared, store_shared, shared_atomic, shared_atomic_swap;
};

struct pan_result {
   unsigned bytes;
   unsigned tls_size;
   unsigned work_regs;
   unsigned vs_in_f32, vs_in_u32;   /* 送进后端前 VS load_input 的 dest_type */
   /* 后端二进制的摘要（改前 / 改后逐字节比对）。_mesa_sha1_* 在这版 mesa 里实为
    * BLAKE3（util/sha1/sha1.h），输出 64 个十六进制字符 */
   char sha1[SHA1_DIGEST_STRING_LENGTH];
   nir_alu_type blend_src1_type;           /* FS 的 blend2_pan 第二源类型（invalid = 没发 src1） */
   unsigned dual_src_stores;               /* 送进后端前 store_output 带 dual_source_blend_index=1 的个数 */
   unsigned data1_stores;                  /* 送进后端前 store_output 落在 FRAG_RESULT_DATA1 的个数 */
   /* panfrost_nir_lower_sysvals 产出的 sysval 个数；其中 panfrost_analyze_sysvals
    * 的表不认识的；TEXTURE_SAMPLES 的个数与其中带纹理脏位的个数 */
   unsigned sysvals, sysvals_unknown, sysval_tex_samples, sysval_tex_samples_dirty;
   /* 送进后端前 VS 的 load_attribute_pan 个数（XFB 程序按顶点表取属性），其中资源表
    * 不是属性表的个数（panfrost_nir_lower_res_indices 漏了它时，开发板上会读错描述符） */
   unsigned vs_attr_pan, vs_attr_pan_bad_table;
   /* 光栅化 VS 写剔除插值量的 store_output 个数与两个固定槽各自的分量掩码。 */
   unsigned cull_inside_stores;
   unsigned cull_inside_mask[2];
   /* 后端指令数（info.stats）；IDVS 的 VS 另有 varying 着色器的指令数与寄存器数
    *（work_regs 是位置着色器的，RESULT 行的 regs= 不变） */
   unsigned instrs, instrs_var, regs_var;
   /* 共享内存（驱动编 GS 的计算程序时 req_local_mem = 0，panfrost_shader_compile
    * 断言 0 >= wls_size） */
   unsigned wls_size;
   /* FS 的编译产物：info.fs.reads_primitive_id（驱动据此打开 tiler 的图元号供应）、
    * info.varyings.fixed_varyings（片元着色器的固定 varying 槽），以及这一份是否走
    * LD_VAR_BUF（按槽号直接算缓冲偏移，不经属性描述符） */
   bool fs_reads_primid;
   unsigned fs_fixed_varyings;
   bool fs_ld_var_buf;
   /* VS 删完另写份之后、补剔除插值量之前的 outputs_written（驱动的同一时刻） */
   uint64_t vs_outputs_written;
};

#define TEST_GS_MAX_EMITS 16

/* 每个 emit_vertex 之前最后一次写这几个输出的值从哪来（gs_classify） */
enum { GS_T_POS, GS_T_VAR1, GS_T_VAR2, GS_T_LAYER, GS_T_VIEWPORT, GS_T_PRIMID, GS_T_COUNT };
extern const int gs_tracked_loc[GS_T_COUNT];

/* loc：输入变量的 location；-1 = 不是直接读 GS 输入，-2 = load_primitive_id，-3 = 这次 emit 前没写。
 * vtx：常量顶点下标；comp：标量输出取的输入分量（vec4 整体读为 -1）。 */
struct gs_src {
   int loc, vtx, comp;
};

struct gs_result {
   /* tgsi_to_nir 之后 */
   unsigned input_primitive, output_primitive, vertices_in, vertices_out, invocations;
   unsigned active_stream_mask;
   bool uses_end_primitive;
   unsigned emits, ends, bad_stream;          /* emit_vertex / end_primitive；流号超出 0～3 的 */
   unsigned prim_id_loads;                    /* load_primitive_id */
   unsigned in_loads, in_loads_dyn_vertex;    /* GS 输入的 load_deref；其中顶点下标不是常量的 */
   struct gs_src src[TEST_GS_MAX_EMITS][GS_T_COUNT];
   int out_type[GS_T_COUNT];                  /* 输出变量的 glsl base type（-1 = 没有这个输出） */
   /* 通用处理之后 */
   unsigned emits_left, emits_counter, ends_counter, set_counts, per_vertex_loads, store_outputs;
   bool ok;
};

enum { GSP_MAIN, GSP_COUNT, GSP_PRE, GSP_RAST, GSP_COUNT_ };

struct gs_pan_result {
   bool ok;
   const char *bad;                 /* 剩下的驱动不认的 intrinsic（驱动据此拒收） */
   struct poly_gs_info info;
   bool has[GSP_COUNT_];
   bool prog_ok[GSP_COUNT_];
   struct pan_result prog[GSP_COUNT_];
   unsigned rast_store_global;      /* rast 程序写流输出的 store_global 个数（GS + 流输出时 > 0） */
   unsigned main_atomics;           /* 主 GS 的原子指令数 */
   unsigned main_atomic_stores;     /* store_global 的值直接来自原子结果的条数 */
   unsigned rast_external_writes;   /* rast 写外部内存的 intrinsic 数（原子转交后应为 0） */
   unsigned rast_value_outputs;     /* 位置以外的 store_output 数 */
   unsigned rast_load_global;       /* rast 从转交区读回的 load_global 数（本用例为 2） */
   bool main_empty;                 /* 主 GS 编出来是空的（静态拓扑，驱动不派发） */
   unsigned max_regs, max_tls, total_bytes, sysvals_unknown;
};

/* 外壳与域经 src/poly 改写后进 panfrost 的结果。panfrost 的编译器没有
 * TCS/TES 阶段（bifrost_compile.c 对 TCS 的 load_invocation_id 直接断言），
 * 两条程序先改写成它认的阶段再编：外壳按计算程序编、域按读缓冲的顶点
 * 程序编（见 ShaderTestHarness.c 的 compile_tcs_panfrost 上方说明）。 */
struct tess_pan_result {
   bool ok;
   unsigned workgroup[3];      /* 外壳当计算程序时的线程组大小 */
   struct pan_result prog;
};

struct chain_result {
   const char *stage;
   struct tgsi_stats tgsi;
   bool nir_done;
   bool xlate_failed;     /* Shader_tgsi_translate 回 NULL（回错，不 abort） */
   bool nir_failed;       /* tgsi_to_nir 回 NULL */
   /* 翻译期间应写出的 "shader translation failure" 行数
    *（dx10_shader_failure_count）。翻译成功时它不为 0，表示有指令被按不支持
    * 处理，开发板上会写出失败行并落盘字节码。 */
   unsigned xlate_failure_lines;
   const char *fail_reason;
   struct nir_stats nir;
   unsigned out[3][4];
   bool out_const[3];
   int out_input[3];
   bool pan_done, pan_ok;
   struct pan_result pan;
   bool gs_done;          /* GS 走 scan_gs + run_gs_pipeline，再经 poly 进 panfrost（见 gsp） */
   struct gs_result gs;
   /* GS 经 poly 拆成几个程序进 panfrost（pan_done / pan_ok 也随之置）；
    * VS 的软件变体（g_vs_sw） */
   struct gs_pan_result gsp;
   bool vs_sw_done, vs_sw_ok;
   struct pan_result vs_sw;
   /* 外壳与域经 poly 改写后进 panfrost（pan_done / pan_ok 也随之置） */
   struct tess_pan_result tess;
};

void scan_tgsi(const struct tgsi_token *tokens, struct tgsi_stats *st);
void scan_nir(nir_shader *nir, struct nir_stats *st);
/* tgsi_to_nir 之后、panfrost 处理之前：输出变量上的 store_deref 的值（常量折叠后） */
bool nir_output_value(nir_shader *nir, int location, unsigned out[4]);
/* 输出变量上的 store_deref 的值若直接是某个输入变量的整体 load，
 * 返回该输入的 driver_location（输入下标折成常量后的样子），否则 -1 */
int nir_output_input(nir_shader *nir, int location);

int glsl_type_size(const struct glsl_type *type, bool bindless);

bool compile_panfrost_variant(const nir_shader *nir, struct pan_result *r);
bool compile_panfrost_variant_ex(const nir_shader *nir, struct pan_result *r, bool sw_before_gs);
bool compile_panfrost(nir_shader *nir, struct pan_result *r, struct pan_result *sw, bool *sw_ok);

void scan_gs(nir_shader *nir, struct gs_result *g);
bool run_gs_pipeline(nir_shader *nir, struct gs_result *g);
void compile_gs_panfrost(const nir_shader *gs_in, struct gs_pan_result *gp);
void format_gs_programs(const struct gs_pan_result *gp, char *buf, size_t size);
/* 一份 tgsi_to_nir 出来的几何着色器按 panfrost 的路走到编译：通用处理
 * （run_gs_pipeline），再拆成几段程序逐段编译（compile_gs_panfrost）。都通过返回
 * true。detail 写各段的结果或不通过的原因。只收指针与基本类型：给不能包含本头的
 * C++ 单测用（本头带进来的 panfrost 与 poly 头是 C 写法）。 */
bool gs_chain_compiles(nir_shader *nir, char *detail, size_t size);

/* 外壳与域：原地改写成 panfrost 能编的程序（先 nir_lower_io，再 poly 的
 * 改写）。用例要在改写后的程序上核细分因子的落点，因此单独暴露。 */
void tess_lower_tcs(nir_shader *tcs);
void tess_lower_tes(nir_shader *tes);
/* poly 改写后，地址里以 float 计的常量偏移就是细分因子的落位（0～3 是
 * tess_level_outer、4～5 是 tess_level_inner，src/poly/geometry.h 的
 * poly_tcs_out_offs_el）。返回 false = 这个地址不是因子槽。 */
bool tess_factor_slot(nir_def *addr, unsigned *slot);
/* 同上，但不限定在因子槽：返回地址里以 float 计的常量偏移（动态项按 0 算），
 * 逐顶点输出与补丁常量的落点用它核。 */
int64_t tess_addr_const_el(nir_def *addr);
bool compile_tcs_panfrost(const nir_shader *tcs, struct tess_pan_result *r);
bool compile_tes_panfrost(const nir_shader *tes, struct tess_pan_result *r);

void run_chain(const char *name, const unsigned *code, struct chain_result *r);

/* 外壳与域的 DDI 三段签名（输入、输出、补丁常量）。建入口从运行时收到的
 * 这三段由 DXBC 容器的 ISGN、OSGN、PCSG 部件来；单测只有 SHEX 正文，按字节码的
 * 声明生成同样的三段，再交 Shader_tgsi_translate_tess，走与建入口相同的路。
 * 声明归段的规则照 dxbc-spirv 的 selectSignature 与 normalizeRegisterType
 * [参考: ext-src/dxbc-spirv/dxbc/dxbc_io_map.cpp:2047-2066、2195-2211]：
 *   - 输入段：v#（外壳与域的 [控制点][寄存器]）与 vicp/vcp（类型 25）；
 *   - 输出段：外壳控制点阶段的 o#、vocp（类型 26）、域的 o#；外壳在第一个
 *     阶段标记之前的声明段里声明的 o# 也归这一段，与翻译层只把补丁阶段的
 *     o# 当补丁常量一致（手写的单测把控制点输出声明在阶段标记之前）；
 *   - 补丁常量段：外壳分叉与合并阶段的 o#，外壳与域的 vpc#（类型 27）。
 * 同一段里（寄存器, 系统值）相同的声明并成一条、掩码取并集，其余按声明的
 * 次序排。条目的分量类型是 FLOAT32、精度是缺省。指针指向本结构里的数组，
 * 结构要活到翻译结束。 */
#define TEST_TESS_SIG_MAX_ENTRIES 128
struct test_tess_signatures {
   D3D11_1DDIARG_SIGNATURE_ENTRY2 input[TEST_TESS_SIG_MAX_ENTRIES];
   D3D11_1DDIARG_SIGNATURE_ENTRY2 output[TEST_TESS_SIG_MAX_ENTRIES];
   D3D11_1DDIARG_SIGNATURE_ENTRY2 patch[TEST_TESS_SIG_MAX_ENTRIES];
   D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES sig;
};
void test_tess_signatures_from_code(const unsigned *code,
                                    struct test_tess_signatures *out);

/* 单测的翻译入口：外壳与域按上面生成的三段签名走 Shader_tgsi_translate_tess，
 * 其余阶段走 Shader_tgsi_translate_info（info 可以为 NULL）。 */
const struct tgsi_token *test_translate(const unsigned *code,
                                        unsigned *output_mapping,
                                        struct Shader_tgsi_info *info);

#endif
