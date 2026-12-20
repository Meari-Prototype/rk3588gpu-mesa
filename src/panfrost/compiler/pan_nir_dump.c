/*
 * Copyright (C) 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：CMP-AI-BENCH、CMP-AI-PERF

#include "pan_nir_dump.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/nir/nir.h"
#include "compiler/nir/nir_serialize.h"
#include "panfrost/model/pan_model.h"
#include "util/blob.h"
#include "util/detect_os.h"
#include "util/log.h"
#include "util/os_file.h"
#include "util/os_misc.h"
#include "util/simple_mtx.h"
#include "util/u_call_once.h"
/* xxhash 在 mesa 里只有头文件：先定义 XXH_INLINE_ALL，把实现展开在本编译单元里 */
#define XXH_INLINE_ALL
#include "util/xxhash.h"

#if DETECT_OS_WINDOWS
#define PATH_SEP "\\"
#else
#define PATH_SEP "/"
#endif

static util_once_flag dump_dir_once = UTIL_ONCE_FLAG_INIT;
static char *dump_dir;

static void
dump_dir_init(void)
{
   char *dir = os_get_option_dup("PAN_NIR_DUMP_DIR");

   if (dir && dir[0]) {
      /* 目录不存在时建一层；已存在或无法创建都不在这里报，写文件失败时再报 */
      os_mkdir(dir, 0755);
      dump_dir = dir;
   } else {
      free(dir);
   }
}

const char *
pan_nir_dump_dir(void)
{
   util_call_once(&dump_dir_once, dump_dir_init);
   return dump_dir;
}

/* 架构 9 及以上才有 valhall 这一支 */
static bool
has_valhall_fields(unsigned gpu_id)
{
   return pan_arch(gpu_id) >= 9;
}

/*
 * SSA 编号表。编译器直接拿 NIR 里每个 SSA 值的编号（nir_def::index）当自己的值
 * 编号，寄存器分配在候选相当时按编号取舍；nir_serialize 不存这个编号，读回的
 * NIR 按指令的先后重新编号，溢出的着色器就会编出不同的代码。所以另存一张表：
 * 逐个函数实现写 ssa_alloc、SSA 值的个数，再按块与指令的先后写每个值的编号。
 * 序列化与反序列化都保持块与指令的先后，读回后照同一顺序填回去。
 */
static void
write_def_indices(struct blob *blob, const nir_shader *nir)
{
   const intptr_t words_at = blob_reserve_uint32(blob);
   const size_t start = blob->size;

   nir_foreach_function_impl(impl, (nir_shader *)nir) {
      blob_write_uint32(blob, impl->ssa_alloc);
      const intptr_t count_at = blob_reserve_uint32(blob);
      uint32_t count = 0;

      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            const nir_def *def = nir_instr_def(instr);
            if (def) {
               blob_write_uint32(blob, def->index);
               count++;
            }
         }
      }
      if (count_at >= 0)
         blob_overwrite_uint32(blob, count_at, count);
   }

   if (words_at >= 0)
      blob_overwrite_uint32(blob, words_at, (uint32_t)((blob->size - start) / 4));
}

/* 把 write_def_indices 存的编号填回读回的 NIR。表与 NIR 对不上时返回 false */
static bool
restore_def_indices(nir_shader *nir, const struct pan_nir_dump *dump, char *err,
                    size_t err_size)
{
   struct blob_reader r;
   blob_reader_init(&r, dump->def_index_data, dump->def_index_words * 4);

   nir_foreach_function_impl(impl, nir) {
      const uint32_t ssa_alloc = blob_read_uint32(&r);
      const uint32_t count = blob_read_uint32(&r);
      uint32_t defs = 0, bad_index = 0;
      bool in_range = true;

      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            nir_def *def = nir_instr_def(instr);
            if (!def)
               continue;

            const uint32_t index = blob_read_uint32(&r);
            if (index < ssa_alloc) {
               def->index = index;
            } else if (in_range) {
               in_range = false;
               bad_index = index;
            }
            defs++;
         }
      }

      if (r.overrun || defs != count) {
         snprintf(err, err_size,
                  "SSA index table does not fit the NIR: table count=%" PRIu32
                  ", defs in NIR=%" PRIu32 ", table words=%zu",
                  count, defs, dump->def_index_words);
         return false;
      }
      if (!in_range) {
         snprintf(err, err_size,
                  "SSA index out of range: index=%" PRIu32 ", ssa_alloc=%" PRIu32,
                  bad_index, ssa_alloc);
         return false;
      }
      impl->ssa_alloc = ssa_alloc;
   }

   if (r.current != r.end) {
      snprintf(err, err_size,
               "SSA index table does not fit the NIR: table words=%zu, words used=%zu",
               dump->def_index_words, (size_t)(r.current - r.data) / 4);
      return false;
   }

   return true;
}

/*
 * 指纹覆盖 nir_deserialize 读回时按本构建的表与结构解释的部分：
 * - ALU 指令（nir_op_infos，按下标）名字、操作数个数、结果与各操作数的分量数；
 * - 内建指令（nir_intrinsic_infos，按下标）名字、源个数、有无结果、结果与各源
 *   分量数（dest_components、src_components，读回时按其中为 0 的一项定
 *   num_components）、常量下标的个数、种类与先后；
 * - 按 sizeof 整块拷贝的两个结构：shader_info 与 nir_variable_data，只并入大小。
 * 名字一并算进去，指令改名或换位而总数不变时指纹也变。各项都是单字节或逐字节
 * 取值，或按小端写出的 32 位大小，指纹与端序无关。
 *
 * 不覆盖：nir_serialize 自身的编码写法（各指令头的位域布局、压缩方式）有改动；
 * shader_info、nir_variable_data 的字段增删或换位而 sizeof 不变；其它按本构建
 * 解释、但不在上面几张表里的取值（例如 glsl 类型的编码）。这些改动发生时指纹
 * 不变，旧文件可能在 nir_deserialize 里读错或中止。
 */
void
pan_nir_dump_nir_table(struct pan_nir_dump_nir_table *out)
{
   uint32_t h = 0;

   for (unsigned i = 0; i < nir_num_opcodes; i++) {
      const nir_op_info *op = &nir_op_infos[i];
      h = XXH32(op->name, strlen(op->name) + 1, h);
      h = XXH32(&op->num_inputs, sizeof(op->num_inputs), h);
      h = XXH32(&op->output_size, sizeof(op->output_size), h);
      h = XXH32(op->input_sizes, sizeof(op->input_sizes), h);
   }

   for (unsigned i = 0; i < nir_num_intrinsics; i++) {
      const nir_intrinsic_info *intr = &nir_intrinsic_infos[i];
      h = XXH32(intr->name, strlen(intr->name) + 1, h);
      h = XXH32(&intr->num_srcs, sizeof(intr->num_srcs), h);
      h = XXH32(&intr->has_dest, sizeof(intr->has_dest), h);
      h = XXH32(&intr->dest_components, sizeof(intr->dest_components), h);
      h = XXH32(intr->src_components, intr->num_srcs, h);
      h = XXH32(&intr->num_indices, sizeof(intr->num_indices), h);
      h = XXH32(intr->indices, intr->num_indices, h);
   }

   /* 大小按小端逐字节并入，与本机端序无关 */
   const uint32_t sizes[] = {
      (uint32_t)sizeof(struct shader_info),
      (uint32_t)sizeof(struct nir_variable_data),
   };
   for (unsigned i = 0; i < ARRAY_SIZE(sizes); i++) {
      const uint8_t le[4] = {
         (uint8_t)sizes[i],
         (uint8_t)(sizes[i] >> 8),
         (uint8_t)(sizes[i] >> 16),
         (uint8_t)(sizes[i] >> 24),
      };
      h = XXH32(le, sizeof(le), h);
   }

   out->num_opcodes = nir_num_opcodes;
   out->num_intrinsics = nir_num_intrinsics;
   out->table_hash = h;
}

void
pan_nir_dump_serialize(struct blob *blob, const nir_shader *nir,
                       const struct pan_compile_inputs *inputs)
{
   struct pan_nir_dump_nir_table table;
   pan_nir_dump_nir_table(&table);

   blob_write_uint32(blob, PAN_NIR_DUMP_MAGIC);
   blob_write_uint32(blob, PAN_NIR_DUMP_VERSION);
   blob_write_uint32(blob, (uint32_t)sizeof(void *));
   blob_write_uint32(blob, table.num_opcodes);
   blob_write_uint32(blob, table.num_intrinsics);
   blob_write_uint32(blob, table.table_hash);

#define X(field) blob_write_uint32(blob, (uint32_t)inputs->field);
   PAN_NIR_DUMP_FIELDS(X)
#undef X

   if (has_valhall_fields(inputs->gpu_id))
      blob_write_uint32(blob, inputs->valhall.use_ld_var_buf);

   write_def_indices(blob, nir);

   /* NIR 单独序列化再拷进来：blob 按"距缓冲开头的偏移"对齐，读回时 NIR 这一段
    * 是从自己的开头算偏移的，直接接在头部后面写会让 8 字节对齐的位置错开 */
   struct blob nir_blob;
   blob_init(&nir_blob);
   nir_serialize(&nir_blob, nir, false);
   blob_write_uint32(blob, (uint32_t)nir_blob.size);
   blob_write_bytes(blob, nir_blob.data, nir_blob.size);
   if (nir_blob.out_of_memory)
      blob->out_of_memory = true;
   blob_finish(&nir_blob);
}

bool
pan_nir_dump_read(const void *data, size_t size, struct pan_nir_dump *out,
                  char *err, size_t err_size)
{
   struct blob_reader r;
   blob_reader_init(&r, data, size);
   memset(out, 0, sizeof(*out));

   uint32_t magic = blob_read_uint32(&r);
   uint32_t version = blob_read_uint32(&r);

   if (r.overrun) {
      snprintf(err, err_size, "truncated: size=%zu, header needs at least 8",
               size);
      return false;
   }
   if (magic != PAN_NIR_DUMP_MAGIC) {
      snprintf(err, err_size, "bad magic: magic=0x%08" PRIx32 ", expected 0x%08x",
               magic, PAN_NIR_DUMP_MAGIC);
      return false;
   }
   if (version != PAN_NIR_DUMP_VERSION) {
      snprintf(err, err_size,
               "unsupported version: version=%" PRIu32 ", this build has %u"
               " (dump it again with a matching driver or tool)",
               version, PAN_NIR_DUMP_VERSION);
      return false;
   }
   out->version = version;
   out->pointer_bytes = blob_read_uint32(&r);
   if (!r.overrun && out->pointer_bytes != sizeof(void *)) {
      snprintf(err, err_size,
               "pointer size mismatch: pointer_bytes=%" PRIu32
               ", this build has %u (the NIR part holds shader_info as raw"
               " bytes; replay it on a build with the same pointer size)",
               out->pointer_bytes, (unsigned)sizeof(void *));
      return false;
   }

   /* 指纹不同时 NIR 一段按本构建的指令表读不回来，不交给 nir_deserialize */
   struct pan_nir_dump_nir_table table;
   pan_nir_dump_nir_table(&table);
   out->nir_table.num_opcodes = blob_read_uint32(&r);
   out->nir_table.num_intrinsics = blob_read_uint32(&r);
   out->nir_table.table_hash = blob_read_uint32(&r);
   if (!r.overrun &&
       (out->nir_table.num_opcodes != table.num_opcodes ||
        out->nir_table.num_intrinsics != table.num_intrinsics ||
        out->nir_table.table_hash != table.table_hash)) {
      snprintf(err, err_size,
               "NIR table mismatch: file has opcodes=%" PRIu32
               " intrinsics=%" PRIu32 " table_hash=0x%08" PRIx32
               ", this build has opcodes=%" PRIu32 " intrinsics=%" PRIu32
               " table_hash=0x%08" PRIx32
               " (dump it again with a build of the same mesa source)",
               out->nir_table.num_opcodes, out->nir_table.num_intrinsics,
               out->nir_table.table_hash, table.num_opcodes,
               table.num_intrinsics, table.table_hash);
      return false;
   }

#define X(field) out->inputs.field = blob_read_uint32(&r);
   PAN_NIR_DUMP_FIELDS(X)
#undef X

   /* 先核架构再读后面的字段：有没有 valhall 一支要按架构定 */
   unsigned arch = r.overrun ? 0 : pan_arch(out->inputs.gpu_id);
   if (!r.overrun && (arch < 4 || arch == 8 || arch > 13)) {
      snprintf(err, err_size, "unknown arch: gpu_id=0x%08x, arch=%u",
               out->inputs.gpu_id, arch);
      return false;
   }
   /* 重放时常量缓冲按 PAN_MAX_PUSH 个字给，更大的值编译器会写出缓冲 */
   if (!r.overrun && out->inputs.fau_consts.max_amount > PAN_MAX_PUSH) {
      snprintf(err, err_size,
               "fau_consts.max_amount out of range: max_amount=%" PRIu32 ", limit %u",
               out->inputs.fau_consts.max_amount, PAN_MAX_PUSH);
      return false;
   }
   if (!r.overrun && has_valhall_fields(out->inputs.gpu_id))
      out->inputs.valhall.use_ld_var_buf = blob_read_uint32(&r);

   const uint32_t index_words = blob_read_uint32(&r);
   if (!r.overrun && index_words > (size_t)(r.end - r.current) / 4) {
      snprintf(err, err_size,
               "truncated: def_index_words=%" PRIu32 ", bytes left=%zu, file size=%zu",
               index_words, (size_t)(r.end - r.current), size);
      return false;
   }
   out->def_index_data = r.current;
   out->def_index_words = index_words;
   blob_skip_bytes(&r, (size_t)index_words * 4);

   uint32_t nir_size = blob_read_uint32(&r);
   size_t left = r.overrun ? 0 : (size_t)(r.end - r.current);

   if (r.overrun || nir_size != left) {
      snprintf(err, err_size,
               "truncated or trailing bytes: nir_size=%" PRIu32 ", bytes left=%zu, file size=%zu",
               nir_size, left, size);
      return false;
   }

   out->nir_data = r.current;
   out->nir_size = nir_size;
   return true;
}

nir_shader *
pan_nir_dump_deserialize(void *mem_ctx, const struct pan_nir_dump *dump,
                         char *err, size_t err_size)
{
   struct blob_reader r;
   blob_reader_init(&r, dump->nir_data, dump->nir_size);

   nir_shader *nir = nir_deserialize(
      mem_ctx,
      pan_get_nir_shader_compiler_options(pan_arch(dump->inputs.gpu_id)), &r);

   if (!restore_def_indices(nir, dump, err, err_size)) {
      ralloc_free(nir);
      return NULL;
   }

   return nir;
}

/* 保护 index.txt 的追加与下面的失败记录 */
static simple_mtx_t save_lock = SIMPLE_MTX_INITIALIZER;

/*
 * 写失败的日志：同一原因（哪一步、errno）只写第一次，之后只计数，计数随下一条
 * 新原因的日志一起写出。原因超过表长时不再写新行。
 */
static void
log_write_failure(const char *step, const char *path, mesa_shader_stage stage,
                  int err)
{
   static struct {
      const char *step;
      int err;
   } seen[8];
   static unsigned nr_seen, suppressed;

   simple_mtx_lock(&save_lock);
   bool known = nr_seen == ARRAY_SIZE(seen);
   for (unsigned i = 0; i < nr_seen && !known; i++)
      known = seen[i].step == step && seen[i].err == err;

   if (known) {
      suppressed++;
   } else {
      seen[nr_seen].step = step;
      seen[nr_seen++].err = err;
      mesa_loge("pan_nir_dump: %s failed: path=%s stage=%s errno=%d suppressed=%u",
                step, path, mesa_shader_stage_name(stage), err, suppressed);
   }
   simple_mtx_unlock(&save_lock);
}

/* index.txt 的列用制表符分隔，名字里的制表符与控制字符换成下划线 */
static void
sanitize_name(char *dst, size_t dst_size, const char *name)
{
   snprintf(dst, dst_size, "%s", (name && name[0]) ? name : "-");
   for (char *c = dst; *c; c++) {
      if ((unsigned char)*c < 0x20)
         *c = '_';
   }
}

bool
pan_nir_dump_save(const char *dir, const struct blob *blob,
                  const nir_shader *nir, const void *bin, size_t bin_size,
                  const struct pan_shader_info *info)
{
   static const char step_dump[] = "write dump", step_index[] = "append index";
   const mesa_shader_stage stage = nir->info.stage;
   const uint64_t hash = XXH64(bin, bin_size, 0);
   char path[1024];

   snprintf(path, sizeof(path), "%s" PATH_SEP "%016" PRIx64 ".pnir", dir, hash);

   if (blob->out_of_memory) {
      log_write_failure(step_dump, path, stage, ENOMEM);
      return false;
   }

   /* "x"：文件已存在时失败。另一个线程或更早的一次编译已经写过同一个二进制 */
   FILE *fp = fopen(path, "wbx");
   if (!fp) {
      if (errno == EEXIST)
         return true;
      log_write_failure(step_dump, path, stage, errno);
      return false;
   }

   size_t written = fwrite(blob->data, 1, blob->size, fp);
   int err = written == blob->size ? 0 : errno;
   if (fclose(fp) != 0 && err == 0)
      err = errno;
   if (err != 0) {
      /* 不留半截文件：留下的话，后面同一个着色器会被当成已经写过 */
      remove(path);
      log_write_failure(step_dump, path, stage, err);
      return false;
   }

   char name[256];
   sanitize_name(name, sizeof(name), nir->info.name);
   snprintf(path, sizeof(path), "%s" PATH_SEP "index.txt", dir);

   /* 整行在锁内一次写出，多个线程的行不会交错 */
   simple_mtx_lock(&save_lock);
   fp = fopen(path, "ab");
   err = fp ? 0 : errno;
   if (fp) {
      fprintf(fp, "%016" PRIx64 "\t%s\t%s\t%zu\t", hash,
              mesa_shader_stage_name(stage), name, bin_size);
      /* 与 BIFROST_MESA_DEBUG=shaderdb 打印的是同一行，自带行尾换行 */
      pan_stats_fprintf(fp, mesa_shader_stage_name(stage), &info->stats);
      if (ferror(fp))
         err = errno;
      if (fclose(fp) != 0 && err == 0)
         err = errno;
   }
   simple_mtx_unlock(&save_lock);

   if (err != 0)
      log_write_failure(step_index, path, stage, err);

   return true;
}

bool
pan_nir_dump_replay(const void *data, size_t size, struct util_dynarray *binary,
                    struct pan_nir_replay *out, char *err, size_t err_size)
{
   struct pan_nir_dump dump;
   uint32_t fau_values[PAN_MAX_PUSH];

   if (!pan_nir_dump_read(data, size, &dump, err, err_size))
      return false;
   dump.inputs.fau_consts.values = fau_values;
   dump.inputs.spill_stats = out->spill;

   nir_shader *nir = pan_nir_dump_deserialize(NULL, &dump, err, err_size);
   if (!nir)
      return false;

   const size_t bin_start = binary->size;

   out->gpu_id = dump.inputs.gpu_id;
   out->stage = nir->info.stage;
   sanitize_name(out->name, sizeof(out->name), nir->info.name);

   pan_shader_compile(nir, &dump.inputs, binary, &out->info);

   out->bin_size = binary->size - bin_start;
   out->hash = XXH64((const uint8_t *)binary->data + bin_start, out->bin_size, 0);
   ralloc_free(nir);
   return true;
}
