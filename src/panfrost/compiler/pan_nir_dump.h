/*
 * Copyright (C) 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：CMP-AI-PERF

#ifndef __PAN_NIR_DUMP_H__
#define __PAN_NIR_DUMP_H__

#include "pan_compiler.h"

struct blob;
struct util_dynarray;

/*
 * 着色器转储（.pnir 文件）把 pan_shader_compile 的一次调用所需的全部输入
 * 存成文件，电脑上读回后重编，得到与开发板逐字节相同的二进制。
 *
 * 文件内容全部是小端的 32 位字，依次为：
 *   magic、version；
 *   pointer_bytes：写转储的进程的指针字节数（sizeof(void *)，4 或 8）
 *   NIR 指令表的指纹三个字：nir_num_opcodes、nir_num_intrinsics、table_hash，
 *   取值见 pan_nir_dump_nir_table；
 *   PAN_NIR_DUMP_FIELDS 列出的 pan_compile_inputs 标量字段，每个一个字；
 *   架构 9 及以上另有一个字 valhall.use_ld_var_buf；
 *   def_index_words，后面跟这么多个字的 SSA 编号表：逐个函数实现依次是
 *   ssa_alloc、SSA 值的个数、按块与指令的先后每个值的编号（nir_def::index）
 *   nir_size，后面跟 nir_size 字节由 nir_serialize 得到的 NIR，文件到此结束。
 *
 * SSA 编号表不能省：编译器拿 NIR 的 SSA 编号当自己的值编号，寄存器分配的取舍
 * 与它有关，而 nir_serialize 不存它。
 * fau_consts.values 是编译器的输出缓冲，不存；读回后由调用者提供。
 * 本文件的头部格式（字段表）有增删时，PAN_NIR_DUMP_VERSION 加一；只认这一个版本，
 * 其它版本的文件按原因拒绝，要用当前的驱动或工具重新写出。
 *
 * pointer_bytes 不能省：nir_serialize 把 shader_info 按内存里的原样整块写出，
 * 其中有指针，32 位与 64 位进程写出的这一段长度不同。读回的进程指针字节数与
 * pointer_bytes 不同时，按原因拒绝，不交给 nir_deserialize（否则读错位，在
 * glsl 类型的断言里中止）。
 *
 * NIR 指令表的指纹不能省：nir_serialize 不带版本，指令只存它在 nir_op_infos、
 * nir_intrinsic_infos 里的下标，读回时按本构建的表解释。mesa 增删或改动指令后，
 * 旧文件的下标指到别的指令，nir_deserialize 在断言里中止。读回时指纹与本构建
 * 不同就按原因拒绝，不交给 nir_deserialize。指纹只随指令表与 shader_info、
 * nir_variable_data 两个结构的大小变，同一份 mesa 源码、同一种指针字节数的
 * 每次构建都相同，所以源码树里的样本不必随每次构建重写。指纹覆盖什么、不覆盖
 * 什么，见 pan_nir_dump_nir_table 的定义。
 */
#define PAN_NIR_DUMP_MAGIC   0x52494e50u /* 按字节读是 "PNIR" */
#define PAN_NIR_DUMP_VERSION 4u

/* NIR 指令表的指纹 */
struct pan_nir_dump_nir_table {
   uint32_t num_opcodes;    /* nir_num_opcodes */
   uint32_t num_intrinsics; /* nir_num_intrinsics */
   /* 按下标逐个对 ALU 指令的名字与各操作数的分量数、内建指令的名字、源个数、
    * 有无结果、结果与各源的分量数、常量下标的种类与先后求 XXH32，再并上
    * sizeof(shader_info) 与 sizeof(nir_variable_data)；覆盖范围与不覆盖的改动
    * 见 pan_nir_dump_nir_table 的定义 */
   uint32_t table_hash;
};

/* 本构建的 NIR 指令表指纹 */
void pan_nir_dump_nir_table(struct pan_nir_dump_nir_table *out);

/* 写入与读入共用这一张表，顺序即文件里的顺序 */
#define PAN_NIR_DUMP_FIELDS(X)                                                \
   X(gpu_id)                                                                  \
   X(gpu_variant)                                                             \
   X(is_blend)                                                                \
   X(is_blit)                                                                 \
   X(no_idvs)                                                                 \
   X(view_mask)                                                               \
   X(widen_fs_coverage)                                                       \
   X(robust2_modes)                                                           \
   X(robust_descriptors)                                                      \
   X(pushable_ubos)                                                           \
   X(fixed_varying_mask)                                                      \
   X(fau_consts.max_amount)                                                   \
   X(fau_consts.offset)

/* 读回的一份转储 */
struct pan_nir_dump {
   uint32_t version;
   /* 写转储的进程的指针字节数 */
   uint32_t pointer_bytes;
   /* 写转储的构建的 NIR 指令表指纹 */
   struct pan_nir_dump_nir_table nir_table;
   /* fau_consts.values 为 NULL：编译前由调用者指向不少于 max_amount 个字的缓冲 */
   struct pan_compile_inputs inputs;
   /* 以下指针都指向传给 pan_nir_dump_read 的缓冲内部，不另行分配 */
   const void *def_index_data;
   size_t def_index_words;
   const void *nir_data;
   size_t nir_size;
};

/* 环境变量 PAN_NIR_DUMP_DIR 的值；没设或为空时返回 NULL。只读一次环境变量 */
const char *pan_nir_dump_dir(void);

/* 把 inputs 与 nir 按文件格式写进 blob。必须在编译之前调用：编译会改 nir */
void pan_nir_dump_serialize(struct blob *blob, const nir_shader *nir,
                            const struct pan_compile_inputs *inputs);

/*
 * 把 pan_nir_dump_serialize 的结果存成 <dir>/<XXH64(bin, bin_size, 0) 的 16 位
 * 十六进制>.pnir，并在 <dir>/index.txt 末尾追加一行。同名文件已存在时两者都不写。
 * 文件已在目录里（本次写成或早已存在）时返回 true；失败时写一行日志并返回 false。
 */
bool pan_nir_dump_save(const char *dir, const struct blob *blob,
                       const nir_shader *nir, const void *bin, size_t bin_size,
                       const struct pan_shader_info *info);

/*
 * 解析一份转储。被拒绝时返回 false，并把原因（字段与取值）写进 err。
 * 魔数、版本不符，指针字节数与本进程不同，NIR 指令表指纹与本构建不同，架构
 * 不认识，fau_consts.max_amount 超过 PAN_MAX_PUSH，文件截断或有多余字节，都会被拒绝。SSA 编号表与 NIR 是否相符在
 * pan_nir_dump_deserialize 里核对。
 */
bool pan_nir_dump_read(const void *data, size_t size, struct pan_nir_dump *out,
                       char *err, size_t err_size);

/*
 * 把读回的 NIR 还原成 nir_shader 并填回 SSA 编号，编译选项取该架构在驱动里所用
 * 同一份。SSA 编号表与 NIR 对不上时返回 NULL，原因写进 err。
 */
nir_shader *pan_nir_dump_deserialize(void *mem_ctx,
                                     const struct pan_nir_dump *dump,
                                     char *err, size_t err_size);

/* 重放一份转储的结果 */
struct pan_nir_replay {
   /* 本次编出的二进制的 XXH64(数据, 字节数, 0)，与写转储时文件名里的散列同一算法 */
   uint64_t hash;
   size_t bin_size;
   unsigned gpu_id;
   mesa_shader_stage stage;
   /* 着色器的名字，按 index.txt 的规则整理过：没有名字时是 "-" */
   char name[256];
   struct pan_shader_info info;
   /* 溢出的细分统计，[0] 与 info.stats 对应，[1] 与 info.stats_idvs_varying 对应 */
   struct pan_spill_stats spill[2];
};

/*
 * 重放：解析 data 里的一份转储，还原 NIR，按文件里的编译输入调用
 * pan_shader_compile，二进制追加在 binary 的末尾（散列只算本次追加的部分）。
 * 转储被拒绝（含 SSA 编号表与 NIR 不符）时返回 false，原因在 err 里，binary 不变。
 * 调用之前要先 glsl_type_singleton_init_or_ref()。
 */
bool pan_nir_dump_replay(const void *data, size_t size,
                         struct util_dynarray *binary,
                         struct pan_nir_replay *out, char *err,
                         size_t err_size);

#endif /* __PAN_NIR_DUMP_H__ */
