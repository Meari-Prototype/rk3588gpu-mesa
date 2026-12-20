/*
 * Copyright (C) 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * pan_nir_replay：在电脑上重编着色器转储（.pnir 文件，由环境变量
 * PAN_NIR_DUMP_DIR 让驱动写出），核对重编出的二进制的散列与文件名相同，并把
 * 每个着色器的编译统计写成一行 CSV。
 *
 * 用法：pan_nir_replay [--disasm <目录>] <文件或目录>...
 *
 * - 目录逐层往下找 .pnir 文件；全部输入按文件名排序（文件名相同时按路径），
 *   与命令行上给出的先后无关。
 * - 标准输出是 CSV：第一行表头，其后每个文件一行。按 IDVS 编成位置与 varying
 *   两段的顶点着色器另有第二行，stage 列是 vertex.varying，统计与溢出细分是
 *   varying 一段的，其余各列与第一行相同。
 * - 标准错误：被拒绝的文件、编译器或反汇编器中止的文件各一行原因，末尾一行
 *   汇总。
 * - 一个文件被拒绝或让编译器中止（断言、非法访存），其余文件仍然处理。
 * - 退出码：全部 match 为 0；有 MISMATCH 或被拒绝的文件为 1；命令行有误或
 *   没有找到任何 .pnir 文件为 2；编译器或反汇编器中止过为 3。
 * - BIFROST_MESA_DEBUG 仍然生效，例如加 spill、nossara 与缺省的结果对照。
 *
 * 文件格式的读入与重编只有 pan_nir_dump.c 里的一份实现，这里不另写。
 */
// 文档：CMP-AI-PERF

#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "compiler/glsl_types.h"
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/pan_nir_dump.h"
#include "util/detect_os.h"
#include "util/os_file.h"
#include "util/u_dynarray.h"

#if DETECT_OS_WINDOWS
#include <io.h>
#include <process.h>
#define PATH_SEP "\\"
#define IS_SEP(c) ((c) == '\\' || (c) == '/')
#else
#include <dirent.h>
#include <unistd.h>
#define PATH_SEP "/"
#define IS_SEP(c) ((c) == '/')
#endif

#define DUMP_SUFFIX ".pnir"

/* 中止过这么多次就不再接着处理剩下的文件：每次中止之后多一层进程 */
#define MAX_CRASHES 64

/* CSV 的表头。前 11 列是着色器与编译统计；bin_size、replay_hash 是本次重编出的
 * 二进制的字节数与散列；从 demand是溢出的细分，列名与次序取自编译器的字段表
 * PAN_SPILL_STATS_FIELDS，各列的含义见该表的注释 */
#define X(field) "," #field
static const char csv_header[] =
   "hash,stage,name,status,instrs,loops,spills,fills,spill_cost,registers,"
   "threads,bin_size,replay_hash,file" PAN_SPILL_STATS_FIELDS(X);
#undef X

#define X(field) +1
enum { CSV_BREAKDOWN_COLUMNS = 0 PAN_SPILL_STATS_FIELDS(X) };
#undef X

enum replay_status {
   REPLAY_MATCH,
   REPLAY_MISMATCH,
   REPLAY_REJECTED,
   REPLAY_CRASHED,
   REPLAY_STATUS_COUNT,
};

/* 整次运行的状态。编译器中止时信号处理函数要用，所以放在全局 */
static struct {
   int argc;
   char **argv;
   const char *disasm_dir;

   unsigned total;   /* 排序后的文件个数 */
   unsigned current; /* 正在处理的文件的下标 */
   unsigned counts[REPLAY_STATUS_COUNT];
   unsigned disasm_crashes;
   bool inputs_ok;   /* 命令行给的目录都列得出来 */

   /* 正在处理的文件；in_disasm 为真时编译已经完成，CSV 行已写出，结果是
    * disasm_status，还没有计入 counts */
   const char *file;
   uint64_t file_hash;
   bool have_hash;
   bool in_disasm;
   enum replay_status disasm_status;
} run;

static bool
is_dir(const char *path)
{
   struct stat st;

   return stat(path, &st) == 0 && (st.st_mode & S_IFMT) == S_IFDIR;
}

static bool
has_suffix(const char *s, const char *suffix)
{
   const size_t n = strlen(s), m = strlen(suffix);

   return n >= m && strcmp(s + n - m, suffix) == 0;
}

static const char *
base_name(const char *path)
{
   const char *base = path;

   for (const char *c = path; *c; c++) {
      if (IS_SEP(*c))
         base = c + 1;
   }

   return base;
}

static char *
join_path(const char *dir, const char *name)
{
   const size_t len = strlen(dir) + strlen(name) + 2;
   char *path = malloc(len);

   if (!path) {
      fprintf(stderr, "pan_nir_replay: out of memory\n");
      exit(2);
   }

   snprintf(path, len, "%s" PATH_SEP "%s", dir, name);
   return path;
}

/* 把 dir 下（含各级子目录）的 .pnir 文件加进 paths。目录打不开时写一行原因并
 * 返回 false，其余目录仍然处理 */
static bool
collect_dir(struct util_dynarray *paths, const char *dir)
{
   struct util_dynarray names = UTIL_DYNARRAY_INIT;
   bool ok = true;

#if DETECT_OS_WINDOWS
   char pattern[1024];
   struct __finddata64_t fd;

   snprintf(pattern, sizeof(pattern), "%s" PATH_SEP "*", dir);
   intptr_t h = _findfirst64(pattern, &fd);
   if (h == -1) {
      /* 空目录在这里报 ENOENT，不算失败 */
      if (errno != ENOENT) {
         fprintf(stderr, "pan_nir_replay: cannot list directory: path=%s errno=%d\n",
                 dir, errno);
         ok = false;
      }
   } else {
      do {
         util_dynarray_append(&names, strdup(fd.name));
      } while (_findnext64(h, &fd) == 0);
      _findclose(h);
   }
#else
   DIR *d = opendir(dir);
   if (!d) {
      fprintf(stderr, "pan_nir_replay: cannot list directory: path=%s errno=%d\n",
              dir, errno);
      ok = false;
   } else {
      struct dirent *e;
      while ((e = readdir(d)))
         util_dynarray_append(&names, strdup(e->d_name));
      closedir(d);
   }
#endif

   util_dynarray_foreach(&names, char *, name) {
      if (strcmp(*name, ".") != 0 && strcmp(*name, "..") != 0) {
         char *path = join_path(dir, *name);

         if (is_dir(path)) {
            ok &= collect_dir(paths, path);
            free(path);
         } else if (has_suffix(*name, DUMP_SUFFIX)) {
            util_dynarray_append(paths, path);
         } else {
            free(path);
         }
      }
      free(*name);
   }
   util_dynarray_fini(&names);

   return ok;
}

static int
compare_paths(const void *a, const void *b)
{
   const char *pa = *(const char *const *)a, *pb = *(const char *const *)b;
   const int by_name = strcmp(base_name(pa), base_name(pb));

   return by_name ? by_name : strcmp(pa, pb);
}

/* 文件名须是 16 位十六进制的散列加 .pnir */
static bool
parse_file_hash(const char *path, uint64_t *hash)
{
   const char *base = base_name(path);

   if (strlen(base) != 16 + strlen(DUMP_SUFFIX) || !has_suffix(base, DUMP_SUFFIX))
      return false;

   *hash = 0;
   for (unsigned i = 0; i < 16; i++) {
      const char c = base[i];
      unsigned digit;

      if (c >= '0' && c <= '9')
         digit = c - '0';
      else if (c >= 'a' && c <= 'f')
         digit = c - 'a' + 10;
      else if (c >= 'A' && c <= 'F')
         digit = c - 'A' + 10;
      else
         return false;
      *hash = (*hash << 4) | digit;
   }

   return true;
}

/* 含逗号、引号或换行的字段加引号，引号写两遍 */
static void
csv_field(FILE *fp, const char *s)
{
   if (!strpbrk(s, ",\"\r\n")) {
      fputs(s, fp);
      return;
   }

   fputc('"', fp);
   for (; *s; s++) {
      if (*s == '"')
         fputc('"', fp);
      fputc(*s, fp);
   }
   fputc('"', fp);
}

/* 三种指令集的统计各有一个结构，取出 CSV 要的七项。Midgard 没有溢出代价，
 * 寄存器数的单位是 vec4 */
static void
csv_stats(FILE *fp, const struct pan_stats *stats)
{
   switch (stats->isa) {
   case PAN_STAT_VALHALL: {
      const struct valhall_stats *s = &stats->valhall;
      fprintf(fp, "%u,%u,%u,%u,%u,%u,%u", s->instrs, s->loops, s->spills,
              s->fills, s->spill_cost, s->registers_used, s->threads);
      break;
   }
   case PAN_STAT_BIFROST: {
      const struct bifrost_stats *s = &stats->bifrost;
      fprintf(fp, "%u,%u,%u,%u,%u,%u,%u", s->instrs, s->loops, s->spills,
              s->fills, s->spill_cost, s->registers_used, s->threads);
      break;
   }
   default: {
      const struct midgard_stats *s = &stats->midgard;
      fprintf(fp, "%u,%u,%u,%u,,%u,%u", s->inst, s->loops, s->spills, s->fills,
              s->registers, s->threads);
      break;
   }
   }
}

static void
csv_breakdown_blank(FILE *fp)
{
   for (unsigned i = 0; i < CSV_BREAKDOWN_COLUMNS; i++)
      fputc(',', fp);
}

/* 溢出的细分。Midgard 的编译器不填这些计数，留空 */
static void
csv_breakdown(FILE *fp, const struct pan_shader_info *info,
              const struct pan_spill_stats *spill)
{
   if (info->stats.isa != PAN_STAT_VALHALL &&
       info->stats.isa != PAN_STAT_BIFROST) {
      csv_breakdown_blank(fp);
      return;
   }

#define X(field) fprintf(fp, ",%u", spill->field);
   PAN_SPILL_STATS_FIELDS(X)
#undef X
}

/* 编出结果的文件的一行。stage 是 stage 列的内容，stats 与 spill 是这一行的统计
 * 与溢出细分；散列、名字、二进制与路径各列取自 r */
static void
csv_row(FILE *fp, const struct pan_nir_replay *r, const char *stage,
        const struct pan_stats *stats, const struct pan_spill_stats *spill,
        bool match, const char *path)
{
   fprintf(fp, "%016" PRIx64 ",%s,", run.file_hash, stage);
   csv_field(fp, r->name);
   fprintf(fp, ",%s,", match ? "match" : "MISMATCH");
   csv_stats(fp, stats);
   fprintf(fp, ",%zu,%016" PRIx64 ",", r->bin_size, r->hash);
   csv_field(fp, path);
   csv_breakdown(fp, &r->info, spill);
   fputc('\n', fp);
}

/* 没有编出结果的文件（被拒绝、编译器中止）的一行：只有散列、状态与路径 */
static void
csv_failed_row(FILE *fp, const char *status)
{
   if (run.have_hash)
      fprintf(fp, "%016" PRIx64, run.file_hash);
   fprintf(fp, ",,,%s,,,,,,,,,,", status);
   csv_field(fp, run.file);
   csv_breakdown_blank(fp);
   fputc('\n', fp);
}

static enum replay_status
reject(const char *reason)
{
   fprintf(stderr, "pan_nir_replay: rejected: file=%s %s\n", run.file, reason);
   csv_failed_row(stdout, "REJECTED");
   return REPLAY_REJECTED;
}

static void
write_disasm(const void *bin, size_t bin_size, unsigned gpu_id)
{
   char path[1024];

   snprintf(path, sizeof(path), "%s" PATH_SEP "%016" PRIx64 ".txt",
            run.disasm_dir, run.file_hash);
   FILE *fp = fopen(path, "w");
   if (!fp) {
      fprintf(stderr, "pan_nir_replay: cannot write disassembly: path=%s errno=%d\n",
              path, errno);
      return;
   }

   pan_disassemble(fp, bin, bin_size, gpu_id, false);
   fclose(fp);
}

static enum replay_status
replay_file(const char *path)
{
   char err[256];

   run.file = path;
   run.in_disasm = false;
   run.have_hash = parse_file_hash(path, &run.file_hash);

   if (!run.have_hash) {
      snprintf(err, sizeof(err),
               "bad file name: name=%s, expected 16 hex digits and " DUMP_SUFFIX,
               base_name(path));
      return reject(err);
   }

   size_t size = 0;
   char *data = os_read_file(path, &size);
   if (!data) {
      snprintf(err, sizeof(err), "cannot read: errno=%d", errno);
      return reject(err);
   }

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   /* 结果里有整个 pan_shader_info，不放在栈上 */
   static struct pan_nir_replay r;

   if (!pan_nir_dump_replay(data, size, &binary, &r, err, sizeof(err))) {
      free(data);
      return reject(err);
   }

   const bool match = r.hash == run.file_hash;

   csv_row(stdout, &r, mesa_shader_stage_name(r.stage), &r.info.stats,
           &r.spill[0], match, path);

   /* IDVS 的 varying 一段有自己的统计与溢出细分（pan_shader_info 的
    * stats_idvs_varying 与 spill[1]）。位置与 varying 合在一段编的架构
    * （secondary_offset 为 0）没有这一段的单独统计 */
   if (r.stage == MESA_SHADER_VERTEX && r.info.vs.idvs &&
       r.info.vs.secondary_enable && r.info.vs.secondary_offset != 0) {
      csv_row(stdout, &r, "vertex.varying", &r.info.stats_idvs_varying,
              &r.spill[1], match, path);
   }

   if (run.disasm_dir) {
      run.disasm_status = match ? REPLAY_MATCH : REPLAY_MISMATCH;
      run.in_disasm = true;
      write_disasm(binary.data, r.bin_size, r.gpu_id);
      run.in_disasm = false;
   }

   util_dynarray_fini(&binary);
   free(data);
   return match ? REPLAY_MATCH : REPLAY_MISMATCH;
}

/* 写汇总行，返回退出码 */
static int
finish(void)
{
   fprintf(stderr,
           "pan_nir_replay: total=%u match=%u mismatch=%u rejected=%u crashed=%u\n",
           run.total, run.counts[REPLAY_MATCH], run.counts[REPLAY_MISMATCH],
           run.counts[REPLAY_REJECTED], run.counts[REPLAY_CRASHED]);
   fflush(stderr);

   if (run.counts[REPLAY_CRASHED] || run.disasm_crashes)
      return 3;

   return (run.counts[REPLAY_MISMATCH] || run.counts[REPLAY_REJECTED] ||
           !run.inputs_ok)
             ? 1
             : 0;
}

#if DETECT_OS_WINDOWS
/* Windows 的子进程拿到的是一整条命令行：含空白或引号的参数要加引号，引号前与
 * 结尾的反斜杠要写两遍 */
static char *
quote_arg(const char *arg)
{
   if (arg[0] && !strpbrk(arg, " \t\""))
      return strdup(arg);

   char *out = malloc(2 * strlen(arg) + 3), *p = out;
   unsigned slashes = 0;

   *p++ = '"';
   for (const char *c = arg; *c; c++) {
      if (*c == '"') {
         for (unsigned i = 0; i <= slashes; i++)
            *p++ = '\\';
      }
      slashes = *c == '\\' ? slashes + 1 : 0;
      *p++ = *c;
   }
   for (unsigned i = 0; i < slashes; i++)
      *p++ = '\\';
   *p++ = '"';
   *p = 0;
   return out;
}
#endif

/*
 * 编译器中止之后进程不能接着用，剩下的文件交给一个新进程：命令行原样，前面加
 * "--resume <已处理的文件数>,<四种状态的计数>,<反汇编器中止的次数>"。新进程
 * 重新列出并排序同一批文件，跳过已处理的，不再写表头。返回要用的退出码。
 */
static int
resume_in_new_process(void)
{
   const unsigned done = run.current + 1;

   if (done >= run.total)
      return finish();

   if (run.counts[REPLAY_CRASHED] + run.disasm_crashes >= MAX_CRASHES) {
      fprintf(stderr,
              "pan_nir_replay: too many crashes: stopped after %u of %u files\n",
              done, run.total);
      return finish();
   }

   char state[128];
   snprintf(state, sizeof(state), "%u,%u,%u,%u,%u,%u", done,
            run.counts[REPLAY_MATCH], run.counts[REPLAY_MISMATCH],
            run.counts[REPLAY_REJECTED], run.counts[REPLAY_CRASHED],
            run.disasm_crashes);

   char **argv = calloc(run.argc + 3, sizeof(char *));
   int n = 0;
   argv[n++] = run.argv[0];
   argv[n++] = "--resume";
   argv[n++] = state;
   for (int i = 1; i < run.argc; i++) {
      /* 本进程自己就是接着处理的，旧的进度不再传下去 */
      if (strcmp(run.argv[i], "--resume") == 0)
         i++;
      else
         argv[n++] = run.argv[i];
   }

#if DETECT_OS_WINDOWS
   for (int i = 0; i < n; i++)
      argv[i] = quote_arg(argv[i]);
   const intptr_t rc = _spawnvp(_P_WAIT, run.argv[0], (const char *const *)argv);
   if (rc != -1)
      return (int)rc;
#else
   execvp(run.argv[0], argv);
#endif

   fprintf(stderr, "pan_nir_replay: cannot restart after a crash: path=%s errno=%d\n",
           run.argv[0], errno);
   return 3;
}

static void
on_crash(int sig)
{
   fflush(stdout);

   if (run.in_disasm) {
      /* 这个文件已经编完，CSV 行也写了，只是没有反汇编 */
      fprintf(stderr, "pan_nir_replay: disassembler crashed: file=%s signal=%d\n",
              run.file ? run.file : "-", sig);
      run.disasm_crashes++;
      run.counts[run.disasm_status]++;
   } else {
      fprintf(stderr, "pan_nir_replay: compiler crashed: file=%s signal=%d\n",
              run.file ? run.file : "-", sig);
      if (run.file) {
         csv_failed_row(stdout, "CRASHED");
         run.counts[REPLAY_CRASHED]++;
      }
   }
   fflush(stdout);
   fflush(stderr);

   _exit(run.file ? resume_in_new_process() : 3);
}

static void
usage(void)
{
   fprintf(stderr,
           "usage: pan_nir_replay [--disasm <dir>] <file.pnir or directory>...\n"
           "  Recompiles shader dumps written with PAN_NIR_DUMP_DIR and checks\n"
           "  that the XXH64 of each binary equals the hash in the file name.\n"
           "  Directories are searched recursively; output is sorted by file name.\n"
           "  stdout: CSV, one row per file. stderr: reject and crash reasons and\n"
           "  a summary line.\n"
           "  --disasm <dir>  also write <dir>/<hash>.txt with the disassembly\n"
           "  exit code: 0 all match, 1 mismatch or rejected file, 2 usage error\n"
           "  or no input, 3 the compiler or the disassembler crashed on a file\n");
}

int
main(int argc, char **argv)
{
   struct util_dynarray paths = UTIL_DYNARRAY_INIT;
   unsigned first = 0;
   bool resumed = false;

   run.argc = argc;
   run.argv = argv;
   run.inputs_ok = true;

   for (int i = 1; i < argc; i++) {
      if (strcmp(argv[i], "--disasm") == 0 && i + 1 < argc) {
         run.disasm_dir = argv[++i];
      } else if (strcmp(argv[i], "--resume") == 0 && i + 1 < argc) {
         /* 只由 resume_in_new_process 传入 */
         resumed = sscanf(argv[++i], "%u,%u,%u,%u,%u,%u", &first,
                          &run.counts[REPLAY_MATCH],
                          &run.counts[REPLAY_MISMATCH],
                          &run.counts[REPLAY_REJECTED],
                          &run.counts[REPLAY_CRASHED],
                          &run.disasm_crashes) == 6;
         if (!resumed) {
            fprintf(stderr, "pan_nir_replay: bad --resume value: %s\n", argv[i]);
            return 2;
         }
      } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
         usage();
         return 0;
      } else if (argv[i][0] == '-' && argv[i][1] == '-') {
         fprintf(stderr, "pan_nir_replay: unknown or incomplete option: %s\n",
                 argv[i]);
         usage();
         return 2;
      } else if (is_dir(argv[i])) {
         run.inputs_ok &= collect_dir(&paths, argv[i]);
      } else {
         util_dynarray_append(&paths, strdup(argv[i]));
      }
   }

   run.total = util_dynarray_num_elements(&paths, char *);
   if (run.total == 0) {
      fprintf(stderr, "pan_nir_replay: no " DUMP_SUFFIX " files in the inputs\n");
      usage();
      return 2;
   }

   qsort(paths.data, run.total, sizeof(char *), compare_paths);

   if (run.disasm_dir)
      os_mkdir(run.disasm_dir, 0755);

   signal(SIGABRT, on_crash);
   signal(SIGSEGV, on_crash);
   glsl_type_singleton_init_or_ref();

   if (!resumed)
      puts(csv_header);

   for (run.current = first; run.current < run.total; run.current++) {
      const char *path = *util_dynarray_element(&paths, char *, run.current);

      run.counts[replay_file(path)]++;
      /* 逐行写出：编译器中止时已完成的行不丢 */
      fflush(stdout);
   }
   run.file = NULL;

   glsl_type_singleton_decref();
   return finish();
}
