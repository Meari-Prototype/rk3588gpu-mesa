/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 开发板取回的着色器原件离线翻译与翻译库中止的拦截（meson test，套件 d3d12，
 * 名称 D12-DXIL-DXSPV (board)）。
 *
 * 原件在 tests/board/（编译期写入目录 D3D12_BOARD_SHADER_DIR，命令行第一个参数
 * 可换成别的目录；第二个参数给出已存在的目录时，两份 SPIR-V 另写进该目录供
 * spirv-val 核对）：
 *   - dml-gemm-4d9f51c9.dxbc：DirectML 的 GEMM 计算着色器，应用交给 D3D12 运行时
 *     的 SM 5 DXBC 容器（8840 字节，ISGN、OSGN、SHEX、RTS0 四个部件，cs_5_0，
 *     numthreads 16×8×1，6 条 udiv）。开发板实测：从 dmlprobe 断言退出时的进程
 *     转储里按 DXBC 魔数与 ShaderCodeHash 取出，两个架构四份逐字节相同。
 *   - dml-gemm-4d9f51c9.dxil：同一着色器经运行时转成的 DXIL 程序，即驱动在
 *     pfnCreateComputeShader 收到的字节（7696 字节，程序版本 0x00050060 即
 *     cs_6_0，位码偏移 16、位码 7672 字节）。开发板实测：同一转储里按驱动日志
 *     记下的程序头前 64 字节取出，两个架构各两份逐字节相同。
 *
 * 根签名照开发板日志与容器的 RTS0：1.2 版，参数 0 是一张描述符表（一个 UAV
 * 范围，u0 起 4 个，空间 0，Flags 3），参数 1 是 b0 的 60 个根常量。
 *
 * 用例：
 *   1. DXIL 原件经计算入口译成功：入口 main，工作组 16×8×1，SPIR-V 带名为 UDiv
 *      与 UMod 的辅助函数，两者的 OpFunction 返回类型是 OpTypeInt 32 0（DXIL
 *      的 UDiv 运算，打过翻译库补丁 0002 才是这个类型；没打补丁且关掉断言时
 *      返回类型是结构体）。
 *   2. DXBC 原件的令牌流（SHEX 部件）经 DXBC 入口译成功，工作组与用例 1 相同。
 *   3. 拦截本身：保护区内调用 abort() 时 d3d12_abort_guard_run 返回 1、进程继续；
 *      连续两次都拦得住（处理函数每次重新装上）；带断言的构建里 C 运行库的
 *      _wassert（失败的 assert 调用它）同样拦得住；嵌套时内层的中止只回到
 *      内层，外层仍然返回 0；两个线程同时在保护区内、另一线程先中止离开时，
 *      本线程随后的中止仍拦得住。保护区之外 SIGABRT 的处理函数是原来的那个：
 *      没装时为 SIG_DFL；应用先装了自己的处理函数时，保护期间本线程的中止
 *      不调用它，离开后原样放回。
 *   4. 翻译库在解析、建转换器、转换三步里各中止一次（测试钩子在第 N 个保护区里
 *      调用 abort()）：翻译回失败，原因写出 "aborted in parse" 或
 *      "aborted in convert"，日志一行"<步骤> failed"；连续两次在转换一步中止时
 *      只写一行，原因写明库对象泄漏；之后同一线程再译一次 DXIL 原件仍然成功。
 *      DXBC 入口的转换一步同样拦得住。
 *   4b. 中止跨过 C++ 栈帧（d3d12_dxil_board_test_cpp.cpp）：带析构的局部对象往
 *      下两层后 assert(false)，拦截返回 1、进程继续、之后仍然译出 GEMM；析构
 *      执行的个数只记录。
 *   5. 落盘在翻译之前：RK_D3D12_DUMP_SHADERS=1、RK_D3D12_DUMP_DIR 指向
 *      %TEMP%\d3d12_dxil_board_test-<进程号>\ 下的临时目录（用例结束时删掉）、
 *      转换一步中止时，.dxil 已写进该目录且与程序字节相同，日志里
 *      "DXIL program written to" 在"convert failed"之前，.spv 不创建；翻译成功
 *      时 .spv 写进同一目录。DXBC 入口同样：合成的容器（.dxbc，头里的摘要是
 *      ShaderCodeHash）在中止之前已写出。
 *
 * 日志走输出钩子，不写真实日志文件。
 * 文档：D12-DXIL-DXSPV
 */

#include "d3d12_abort_guard.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_shader.h"
#include "d3d12_shader_dxbc.h"
#include "d3d12_shader_dxil.h"

#include <assert.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef D3D12_BOARD_SHADER_DIR
#error "D3D12_BOARD_SHADER_DIR is set by meson.build"
#endif

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 开发板实测的 ShaderCodeHash（容器头的摘要，也是驱动日志的 hash）。 */
static const unsigned char gemm_hash[D3D12_DXIL_SHADER_HASH_BYTES] = {
   0x4d, 0x9f, 0x51, 0xc9, 0x5e, 0x51, 0x59, 0xac,
   0x7b, 0xe1, 0x4c, 0xe2, 0x4a, 0x44, 0x77, 0xe2,
};

static const char gemm_hash_hex[] = "4d9f51c95e5159ac7be14ce24a4477e2";

#define GEMM_DXIL_BYTES 7696u
#define GEMM_DXBC_BYTES 8840u

static const char *board_dir = D3D12_BOARD_SHADER_DIR;

static unsigned char gemm_dxil[16 * 1024];
static size_t gemm_dxil_size;
static unsigned char gemm_dxbc[16 * 1024];
static size_t gemm_dxbc_size;

#define SINK_BYTES (128 * 1024)

static char sink_buf[SINK_BYTES];
static size_t sink_len;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
}

static void
sink_reset(void)
{
   sink_len = 0;
   sink_buf[0] = '\0';
   d3d12_log_reset_for_test();
}

static const char *
sink_find(const char *sub)
{
   return strstr(sink_buf, sub);
}

static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   size_t len = strlen(sub);
   int n = 0;

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += len;
   }
   return n;
}

static int
read_file(const char *path, unsigned char *buf, size_t cap, size_t *got)
{
   FILE *f = fopen(path, "rb");
   size_t n;

   *got = 0;
   if (f == NULL)
      return 0;
   n = fread(buf, 1, cap, f);
   if (!feof(f)) {
      fclose(f);
      return 0;
   }
   fclose(f);
   *got = n;
   return 1;
}

static int
load_board_file(const char *name, unsigned char *buf, size_t cap,
                size_t *got, size_t want)
{
   char path[MAX_PATH];

   snprintf(path, sizeof(path), "%s/%s", board_dir, name);
   if (!read_file(path, buf, cap, got)) {
      fprintf(stderr, "FAIL cannot read %s\n", path);
      fails++;
      return 0;
   }
   if (*got != want) {
      fprintf(stderr, "FAIL %s: %u bytes, %u expected\n", path,
              (unsigned)*got, (unsigned)want);
      fails++;
      return 0;
   }
   return 1;
}

#define PRIV_BYTES 8192

static union {
   unsigned char bytes[PRIV_BYTES];
   void *p;
   long long ll;
   double d;
} priv;

static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = d3d12_fake_rt_test_device();
   return h;
}

static D3D12DDI_HROOTSIGNATURE
make_root_signature(void)
{
   D3D12DDI_HROOTSIGNATURE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = priv.bytes;
   return h;
}

/* 开发板日志的根签名：参数 0 是 u0 起 4 个 UAV 的描述符表（RTS0 的范围 Flags 为
 * 3，即描述符与数据都可变），参数 1 是 b0 的 60 个根常量。 */
static const struct d3d12_root_signature *
create_gemm_root_signature(void)
{
   static D3D12DDI_DESCRIPTOR_RANGE_0013 range;
   static D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   SIZE_T n;

   memset(&range, 0, sizeof(range));
   range.RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV;
   range.NumDescriptors = 4;
   range.BaseShaderRegister = 0;
   range.RegisterSpace = 0;
   range.Flags = (D3D12DDI_DESCRIPTOR_RANGE_FLAGS)(
      D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_DESCRIPTORS_VOLATILE |
      D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_DATA_VOLATILE);
   range.OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;

   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[0].DescriptorTable.NumDescriptorRanges = 1;
   params[0].DescriptorTable.pDescriptorRanges = &range;
   params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[1].Constants.ShaderRegister = 0;
   params[1].Constants.RegisterSpace = 0;
   params[1].Constants.Num32BitValues = 60;

   memset(&rs, 0, sizeof(rs));
   rs.NumParameters = 2;
   rs.pRootParameters = params;
   rs.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &rs;
   args.NodeMask = 1;

   n = d3d12_root_signature_calc_private_size(make_device(), &args);
   if (n == 0 || n > PRIV_BYTES)
      return NULL;
   if (d3d12_root_signature_create(make_device(), &args, make_root_signature()) !=
       S_OK)
      return NULL;
   return (const struct d3d12_root_signature *)priv.bytes;
}

static const struct d3d12_root_signature *gemm_rs;

/* 名为 name 的 SPIR-V 函数的返回类型是不是 32 位无符号整数。先按 OpName（操作码
 * 5）取出名字对应的 ID，再找结果 ID 为它的 OpFunction（54）取返回类型，最后
 * 核对该类型是 OpTypeInt（21）、宽 32、无符号（signedness 0）。返回 1 表示
 * 三步都对上；没有这个名字或函数、类型不符时返回 0，*why 写出停在哪一步。
 * 只核 OpName 不够：翻译库关掉断言（NDEBUG）且没打补丁时，同名的辅助函数照样
 * 生成，返回类型却是结构体。 */
static int
spirv_function_returns_u32(const void *spirv, size_t size, const char *name,
                           const char **why)
{
   const uint32_t *w = spirv;
   size_t n = size / 4;
   size_t len = strlen(name);
   uint32_t id = 0;
   uint32_t type = 0;
   int pass;

   *why = "no OpName";
   for (pass = 0; pass < 3; pass++) {
      size_t i = 5;

      while (i < n) {
         unsigned count = w[i] >> 16;
         unsigned op = w[i] & 0xffff;

         if (count == 0 || i + count > n)
            return 0;
         if (pass == 0 && op == 5 && count >= 3 && (count - 2) * 4 > len &&
             memcmp(&w[i + 2], name, len + 1) == 0) {
            id = w[i + 1];
            break;
         }
         if (pass == 1 && op == 54 && count >= 5 && w[i + 2] == id) {
            type = w[i + 1];
            break;
         }
         if (pass == 2 && op == 21 && count == 4 && w[i + 1] == type) {
            if (w[i + 2] == 32 && w[i + 3] == 0)
               return 1;
            *why = "return type is an OpTypeInt but not 32-bit unsigned";
            return 0;
         }
         i += count;
      }
      if (pass == 0 && id == 0)
         return 0;
      if (pass == 1 && type == 0) {
         *why = "no OpFunction with that result id";
         return 0;
      }
   }
   *why = "return type is not an OpTypeInt";
   return 0;
}

static void
check_udiv_helpers(const struct d3d12_shader_dxil_output *out)
{
   static const char *const names[] = { "UDiv", "UMod" };
   unsigned i;

   for (i = 0; i < 2; i++) {
      const char *why = NULL;

      if (!spirv_function_returns_u32(out->spirv, out->spirv_size, names[i],
                                      &why)) {
         fprintf(stderr, "FAIL dml-gemm DXIL: SPIR-V function %s: %s\n",
                 names[i], why);
         fails++;
      }
   }
}

/* 命令行第二个参数给出时，两份 SPIR-V 写进该目录（dml-gemm-dxil.spv、
 * dml-gemm-dxbc.spv），供 spirv-val 核对。目录须已存在。 */
static const char *spv_out_dir;

static void
write_spv(const char *name, const struct d3d12_shader_dxil_output *out)
{
   char path[MAX_PATH];
   FILE *f;

   if (spv_out_dir == NULL || out->spirv == NULL)
      return;
   snprintf(path, sizeof(path), "%s/%s", spv_out_dir, name);
   f = fopen(path, "wb");
   CHECK(f != NULL);
   if (f == NULL)
      return;
   CHECK(fwrite(out->spirv, 1, out->spirv_size, f) == out->spirv_size);
   fclose(f);
   printf("SPIR-V written to %s\n", path);
}

static int
read_gemm_dxil(struct d3d12_dxil_program *program)
{
   const char *reason;

   memset(program, 0, sizeof(*program));
   reason = d3d12_dxil_program_read(gemm_dxil, (unsigned)gemm_dxil_size,
                                    D3D12_DXIL_SHADER_COMPUTE, gemm_hash,
                                    program);
   if (reason != NULL) {
      fprintf(stderr, "FAIL read dml-gemm DXIL: %s\n", reason);
      fails++;
      return 0;
   }
   return 1;
}

/* DXBC 容器的 SHEX 部件：驱动从运行时收到 DXBC 时，着色器对象存的是这段令牌
 * 流，计算着色器的两组签名都是 0 项。 */
static int
gemm_token_stream(const unsigned char **token, unsigned *size)
{
   uint32_t count;
   uint32_t i;

   if (gemm_dxbc_size < 32 || memcmp(gemm_dxbc, "DXBC", 4) != 0)
      return 0;
   memcpy(&count, gemm_dxbc + 28, 4);
   for (i = 0; i < count && 32 + 4 * (i + 1) <= gemm_dxbc_size; i++) {
      uint32_t off;
      uint32_t len;

      memcpy(&off, gemm_dxbc + 32 + 4 * i, 4);
      if (off > gemm_dxbc_size - 8)
         return 0;
      memcpy(&len, gemm_dxbc + off + 4, 4);
      if (memcmp(gemm_dxbc + off, "SHEX", 4) == 0 &&
          len <= gemm_dxbc_size - off - 8) {
         *token = gemm_dxbc + off + 8;
         *size = len;
         return 1;
      }
   }
   return 0;
}

static int
read_gemm_dxbc(struct d3d12_dxil_program *program,
               struct d3d12_shader_info *info)
{
   const unsigned char *token = NULL;
   unsigned size = 0;
   const char *reason;

   if (!gemm_token_stream(&token, &size)) {
      fprintf(stderr, "FAIL dml-gemm DXBC: no SHEX part\n");
      fails++;
      return 0;
   }
   memset(info, 0, sizeof(*info));
   info->kind = D3D12_DXIL_SHADER_COMPUTE;
   memcpy(&info->program_version, token, 4);
   info->bytecode = D3D12_DXBC_BYTECODE_DXBC;
   info->code = token;
   info->code_size = size;
   memcpy(info->hash.Hash, gemm_hash, D3D12_DXIL_SHADER_HASH_BYTES);
   memset(program, 0, sizeof(*program));
   reason = d3d12_dxil_program_read(token, size, D3D12_DXIL_SHADER_COMPUTE,
                                    gemm_hash, program);
   if (reason != NULL) {
      fprintf(stderr, "FAIL read dml-gemm DXBC token stream: %s\n", reason);
      fails++;
      return 0;
   }
   return 1;
}

static void
case_gemm_dxil(void)
{
   struct d3d12_dxil_program program;
   struct d3d12_shader_dxil_output out;
   const char *reason;

   memset(&out, 0, sizeof(out));
   if (!read_gemm_dxil(&program))
      return;
   CHECK(program.bytecode != D3D12_DXBC_BYTECODE_DXBC);
   CHECK(program.program_version == 0x00050060u);
   sink_reset();
   reason = d3d12_shader_dxil_translate(&program, gemm_rs, &out);
   if (reason != NULL) {
      fprintf(stderr, "FAIL dml-gemm DXIL: %s\n%s", reason, sink_buf);
      fails++;
      return;
   }
   CHECK(out.spirv != NULL && out.spirv_size >= 20 && out.spirv_size % 4 == 0);
   CHECK(out.entry_point != NULL && strcmp(out.entry_point, "main") == 0);
   CHECK(out.workgroup_x == 16 && out.workgroup_y == 8 && out.workgroup_z == 1);
   CHECK(out.uav == 4 && out.cbv == 1 && out.srv == 0 && out.sampler == 0);
   check_udiv_helpers(&out);
   {
      const char *why = NULL;

      /* 核对函数本身认得出返回类型不对：入口 main 返回 void。 */
      CHECK(!spirv_function_returns_u32(out.spirv, out.spirv_size, "main",
                                        &why));
   }
   write_spv("dml-gemm-dxil.spv", &out);
   printf("dml-gemm DXIL: entry=%s workgroup=%ux%ux%u uav=%u cbv=%u "
          "spirv=%u\n",
          out.entry_point != NULL ? out.entry_point : "(null)",
          out.workgroup_x, out.workgroup_y, out.workgroup_z, out.uav, out.cbv,
          (unsigned)out.spirv_size);
   d3d12_shader_dxil_output_free(&out);
}

static void
case_gemm_dxbc(void)
{
   struct d3d12_dxil_program program;
   struct d3d12_shader_info info;
   struct d3d12_shader_dxil_output out;
   const char *reason;

   memset(&out, 0, sizeof(out));
   if (!read_gemm_dxbc(&program, &info))
      return;
   CHECK(program.bytecode == D3D12_DXBC_BYTECODE_DXBC);
   CHECK(program.program_version == 0x00050050u);
   sink_reset();
   reason = d3d12_shader_dxbc_translate(&program, &info, gemm_rs, &out);
   if (reason != NULL) {
      fprintf(stderr, "FAIL dml-gemm DXBC: %s\n%s", reason, sink_buf);
      fails++;
      return;
   }
   CHECK(out.spirv != NULL && out.spirv_size >= 20 && out.spirv_size % 4 == 0);
   CHECK(out.workgroup_x == 16 && out.workgroup_y == 8 && out.workgroup_z == 1);
   write_spv("dml-gemm-dxbc.spv", &out);
   printf("dml-gemm DXBC: entry=%s workgroup=%ux%ux%u spirv=%u\n",
          out.entry_point != NULL ? out.entry_point : "(null)",
          out.workgroup_x, out.workgroup_y, out.workgroup_z,
          (unsigned)out.spirv_size);
   d3d12_shader_dxil_output_free(&out);
}

static int guard_calls;

/* 置 *arg 后调用 abort()；abort() 被拦下后控制回到 d3d12_abort_guard_run，本函数
 * 不返回。 */
static void
guarded_abort(void *arg)
{
   int *entered = arg;

   *entered = 1;
   abort();
}

#ifndef NDEBUG
/* 与翻译库里失败的 assert 走同一条路：C 运行库的 _wassert 把文本写到标准错误，
 * 再调用 abort()。 */
static void
guarded_wassert(void *arg)
{
   int *entered = arg;

   *entered = 1;
   _wassert(L"d3d12_dxil_board_test: expected assertion (guard check)",
            L"d3d12_dxil_board_test.c", __LINE__);
}
#endif

static void
guarded_count(void *arg)
{
   int *n = arg;

   (*n)++;
}

static void
guarded_nested(void *arg)
{
   int *inner = arg;
   int entered = 0;

   *inner = d3d12_abort_guard_run(guarded_abort, &entered);
   CHECK(entered == 1);
   guard_calls++;
}

/* 两个线程同时在保护区内：另一线程先中止并离开，本线程随后的中止仍拦得住
 * （离开时为仍在保护区内的线程重新装上处理函数）。 */
static DWORD WINAPI
other_thread(void *param)
{
   int *result = param;
   int entered = 0;

   *result = d3d12_abort_guard_run(guarded_abort, &entered);
   return 0;
}

static void
guarded_two_threads(void *arg)
{
   int *other_result = arg;
   HANDLE t = CreateThread(NULL, 0, other_thread, other_result, 0, NULL);

   if (t != NULL) {
      WaitForSingleObject(t, INFINITE);
      CloseHandle(t);
   }
   abort();
}

static int app_handler_calls;

static void
app_handler(int sig)
{
   (void)sig;
   app_handler_calls++;
}

/* 当前的 SIGABRT 处理函数：换成 SIG_DFL 读出，再原样放回。 */
static void (*current_sigabrt(void))(int)
{
   void (*cur)(int) = signal(SIGABRT, SIG_DFL);

   signal(SIGABRT, cur);
   return cur;
}

static void
case_guard(void)
{
   int entered = 0;
   int n = 0;
   int inner = -1;

   /* 保护区之外不留下本模块的处理函数；应用自己装的处理函数在保护期间不被
    * 调用（本线程的 abort 被拦下），离开后原样放回。 */
   CHECK(current_sigabrt() == SIG_DFL);
   signal(SIGABRT, app_handler);
   app_handler_calls = 0;
   CHECK(d3d12_abort_guard_run(guarded_abort, &entered) == 1);
   CHECK(entered == 1);
   CHECK(app_handler_calls == 0);
   CHECK(current_sigabrt() == app_handler);
   signal(SIGABRT, SIG_DFL);
   entered = 0;

   CHECK(d3d12_abort_guard_run(guarded_count, &n) == 0);
   CHECK(n == 1);
   CHECK(d3d12_abort_guard_run(guarded_abort, &entered) == 1);
   CHECK(entered == 1);
   entered = 0;
   CHECK(d3d12_abort_guard_run(guarded_abort, &entered) == 1);
   CHECK(entered == 1);
#ifndef NDEBUG
   entered = 0;
   CHECK(d3d12_abort_guard_run(guarded_wassert, &entered) == 1);
   CHECK(entered == 1);
#endif
   guard_calls = 0;
   CHECK(d3d12_abort_guard_run(guarded_nested, &inner) == 0);
   CHECK(inner == 1);
   CHECK(guard_calls == 1);
   CHECK(d3d12_abort_guard_run(guarded_count, &n) == 0);
   CHECK(n == 2);
   inner = -1;
   CHECK(d3d12_abort_guard_run(guarded_two_threads, &inner) == 1);
   CHECK(inner == 1);
   CHECK(current_sigabrt() == SIG_DFL);
   printf("guard: abort() inside the guard returns 1, nested abort returns to "
          "the inner guard only, the previous SIGABRT handler is restored\n");
}

/* 测试钩子：第 abort_at 个保护区（从 1 数起）里调用 abort()。 */
static int hook_count;
static int abort_at;

static void
abort_hook(void)
{
   hook_count++;
   if (hook_count == abort_at)
      abort();
}

static void
arm_hook(int at)
{
   hook_count = 0;
   abort_at = at;
   d3d12_abort_guard_set_test_hook(abort_hook);
}

static void
disarm_hook(void)
{
   d3d12_abort_guard_set_test_hook(NULL);
   abort_at = 0;
}

static void
case_translate_abort(void)
{
   static const struct {
      int at;
      const char *where;
   } steps[] = {
      { 1, "aborted in parse" },
      { 2, "aborted in convert" },
      { 3, "aborted in convert" },
   };
   struct d3d12_dxil_program program;
   struct d3d12_shader_info info;
   struct d3d12_shader_dxil_output out;
   const char *reason;
   unsigned i;

   memset(&out, 0, sizeof(out));
   if (!read_gemm_dxil(&program))
      return;
   for (i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
      sink_reset();
      arm_hook(steps[i].at);
      reason = d3d12_shader_dxil_translate(&program, gemm_rs, &out);
      disarm_hook();
      CHECK(reason != NULL);
      CHECK(reason != NULL && strstr(reason, steps[i].where) != NULL);
      CHECK(out.spirv == NULL && out.entry_point == NULL);
      CHECK(sink_find("failed: dxil_spv_result=") != NULL);
      CHECK(sink_find(gemm_hash_hex) != NULL);
      if (reason != NULL)
         printf("abort at guarded call %d: %s\n", steps[i].at, reason);
      d3d12_shader_dxil_output_free(&out);
   }

   /* 同一阶段的同一原因只写第一行：连续两次在转换一步中止，日志里只有一行
    * "aborted in convert"，原因里写明两个库对象泄漏。 */
   sink_reset();
   arm_hook(3);
   reason = d3d12_shader_dxil_translate(&program, gemm_rs, &out);
   disarm_hook();
   CHECK(reason != NULL && strstr(reason, "objects are leaked") != NULL);
   d3d12_shader_dxil_output_free(&out);
   arm_hook(3);
   reason = d3d12_shader_dxil_translate(&program, gemm_rs, &out);
   disarm_hook();
   CHECK(reason != NULL);
   CHECK(sink_count("aborted in convert") == 1);
   d3d12_shader_dxil_output_free(&out);

   /* 中止之后同一线程仍然翻译（线程分配器上下文与日志回调都已复位）。 */
   sink_reset();
   reason = d3d12_shader_dxil_translate(&program, gemm_rs, &out);
   CHECK(reason == NULL);
   CHECK(out.spirv != NULL && out.workgroup_x == 16);
   d3d12_shader_dxil_output_free(&out);

   if (!read_gemm_dxbc(&program, &info))
      return;
   sink_reset();
   arm_hook(3);
   reason = d3d12_shader_dxbc_translate(&program, &info, gemm_rs, &out);
   disarm_hook();
   CHECK(reason != NULL && strstr(reason, "aborted in convert") != NULL);
   CHECK(sink_find("bytecode=DXBC") != NULL);
   d3d12_shader_dxil_output_free(&out);
   sink_reset();
   reason = d3d12_shader_dxbc_translate(&program, &info, gemm_rs, &out);
   CHECK(reason == NULL);
   d3d12_shader_dxil_output_free(&out);
   printf("translate abort: parse, create and run are rejected, the next "
          "translation succeeds\n");
}

/* 落盘用例的临时目录：%TEMP%\d3d12_dxil_board_test-<进程号>\ 下的 dump 与
 * dump-dxbc，用例结束时删掉写出的文件与这三个目录。 */
static char tmp_root[MAX_PATH];
static char dump_dir[MAX_PATH];
static char dump_dxbc_dir[MAX_PATH];

static int
make_tmp_dirs(void)
{
   char base[MAX_PATH];
   DWORD n = GetTempPathA(sizeof(base), base);

   if (n == 0 || n >= sizeof(base))
      return 0;
   snprintf(tmp_root, sizeof(tmp_root), "%sd3d12_dxil_board_test-%lu", base,
            (unsigned long)GetCurrentProcessId());
   snprintf(dump_dir, sizeof(dump_dir), "%s\\dump", tmp_root);
   snprintf(dump_dxbc_dir, sizeof(dump_dxbc_dir), "%s\\dump-dxbc", tmp_root);
   CreateDirectoryA(tmp_root, NULL);
   CreateDirectoryA(dump_dir, NULL);
   CreateDirectoryA(dump_dxbc_dir, NULL);
   return GetFileAttributesA(dump_dir) != INVALID_FILE_ATTRIBUTES &&
          GetFileAttributesA(dump_dxbc_dir) != INVALID_FILE_ATTRIBUTES;
}

/* 删掉 dir 下的文件（没有子目录）与 dir 本身。 */
static void
remove_dir_files(const char *dir)
{
   char pattern[MAX_PATH];
   char path[MAX_PATH];
   WIN32_FIND_DATAA fd;
   HANDLE h;

   snprintf(pattern, sizeof(pattern), "%s\\*", dir);
   h = FindFirstFileA(pattern, &fd);
   if (h != INVALID_HANDLE_VALUE) {
      do {
         if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            snprintf(path, sizeof(path), "%s\\%s", dir, fd.cFileName);
            DeleteFileA(path);
         }
      } while (FindNextFileA(h, &fd));
      FindClose(h);
   }
   RemoveDirectoryA(dir);
}

static void
remove_tmp_dirs(void)
{
   remove_dir_files(dump_dir);
   remove_dir_files(dump_dxbc_dir);
   RemoveDirectoryA(tmp_root);
   CHECK(GetFileAttributesA(tmp_root) == INVALID_FILE_ATTRIBUTES);
}

int d3d12_board_test_cpp_abort(int *dtors, int *depth);

/* 中止跨过 C++ 栈帧（d3d12_dxil_board_test_cpp.cpp）：带局部对象往下两层后
 * assert(false)。核对拦截返回 1、进程继续、同一线程之后仍然译出 GEMM；析构的
 * 个数只记录。 */
static void
case_cpp_frames(void)
{
   struct d3d12_dxil_program program;
   struct d3d12_shader_dxil_output out;
   const char *reason;
   int dtors = -1;
   int depth = -1;

   CHECK(d3d12_board_test_cpp_abort(&dtors, &depth) == 1);
   CHECK(depth == 2);
   printf("C++ frames: abort two frames below the guard returns 1, %d of 3 "
          "local destructors ran (recorded only)\n", dtors);
   memset(&out, 0, sizeof(out));
   if (!read_gemm_dxil(&program))
      return;
   sink_reset();
   reason = d3d12_shader_dxil_translate(&program, gemm_rs, &out);
   CHECK(reason == NULL);
   CHECK(out.spirv != NULL && out.workgroup_x == 16);
   d3d12_shader_dxil_output_free(&out);
}

static void
case_dump_before_translate(void)
{
   struct d3d12_dxil_program program;
   struct d3d12_shader_info info;
   struct d3d12_shader_dxil_output out;
   static unsigned char filebuf[64 * 1024];
   char dxbc_path[MAX_PATH];
   char dxil_path[MAX_PATH];
   char spv_path[MAX_PATH];
   const char *written;
   const char *failed;
   const char *reason;
   size_t got = 0;

   memset(&out, 0, sizeof(out));
   if (!read_gemm_dxil(&program))
      return;
   CHECK(make_tmp_dirs());
   snprintf(dxil_path, sizeof(dxil_path), "%s\\d3d12umd-%lu-%s.dxil", dump_dir,
            (unsigned long)GetCurrentProcessId(), gemm_hash_hex);
   snprintf(spv_path, sizeof(spv_path), "%s\\d3d12umd-%lu-%s.spv", dump_dir,
            (unsigned long)GetCurrentProcessId(), gemm_hash_hex);

   SetEnvironmentVariableA("RK_D3D12_DUMP_SHADERS", "1");
   SetEnvironmentVariableA("RK_D3D12_DUMP_DIR", dump_dir);
   sink_reset();
   arm_hook(3);
   reason = d3d12_shader_dxil_translate(&program, gemm_rs, &out);
   disarm_hook();
   CHECK(reason != NULL);
   written = sink_find("DXIL program written to");
   failed = sink_find("convert failed: dxil_spv_result=");
   CHECK(written != NULL && failed != NULL && written < failed);
   CHECK(sink_find(dxil_path) != NULL);
   CHECK(read_file(dxil_path, filebuf, sizeof(filebuf), &got));
   CHECK(got == gemm_dxil_size);
   if (got == gemm_dxil_size)
      CHECK(memcmp(filebuf, gemm_dxil, got) == 0);
   CHECK(sink_find("SPIR-V not written") != NULL);
   CHECK(GetFileAttributesA(spv_path) == INVALID_FILE_ATTRIBUTES);
   d3d12_shader_dxil_output_free(&out);

   /* 翻译成功时 .spv 写进同一目录。 */
   sink_reset();
   reason = d3d12_shader_dxil_translate(&program, gemm_rs, &out);
   CHECK(reason == NULL);
   CHECK(read_file(spv_path, filebuf, sizeof(filebuf), &got));
   CHECK(out.spirv != NULL && got == out.spirv_size);
   if (out.spirv != NULL && got == out.spirv_size)
      CHECK(memcmp(filebuf, out.spirv, got) == 0);
   d3d12_shader_dxil_output_free(&out);

   /* DXBC 入口：转换一步中止时合成的容器（.dxbc）同样已在盘上。 */
   if (read_gemm_dxbc(&program, &info)) {
      snprintf(dxbc_path, sizeof(dxbc_path), "%s\\d3d12umd-%lu-%s.dxbc",
               dump_dxbc_dir, (unsigned long)GetCurrentProcessId(),
               gemm_hash_hex);
      SetEnvironmentVariableA("RK_D3D12_DUMP_DIR", dump_dxbc_dir);
      sink_reset();
      arm_hook(3);
      reason = d3d12_shader_dxbc_translate(&program, &info, gemm_rs, &out);
      disarm_hook();
      CHECK(reason != NULL);
      written = sink_find("DXBC container written to");
      failed = sink_find("convert failed: dxil_spv_result=");
      CHECK(written != NULL && failed != NULL && written < failed);
      CHECK(read_file(dxbc_path, filebuf, sizeof(filebuf), &got));
      CHECK(got > 32 && memcmp(filebuf, "DXBC", 4) == 0 &&
            memcmp(filebuf + 4, gemm_hash, sizeof(gemm_hash)) == 0);
      d3d12_shader_dxil_output_free(&out);
      sink_reset();
      reason = d3d12_shader_dxbc_translate(&program, &info, gemm_rs, &out);
      CHECK(reason == NULL);
      CHECK(sink_find("SPIR-V written to") != NULL);
      d3d12_shader_dxil_output_free(&out);
   }

   SetEnvironmentVariableA("RK_D3D12_DUMP_SHADERS", NULL);
   SetEnvironmentVariableA("RK_D3D12_DUMP_DIR", NULL);
   remove_tmp_dirs();
   printf("dump: the DXIL program and the DXBC container are written to "
          "RK_D3D12_DUMP_DIR before the translation; temporary directory "
          "removed\n");
}

int
main(int argc, char **argv)
{
   if (argc > 1)
      board_dir = argv[1];
   if (argc > 2)
      spv_out_dir = argv[2];
   d3d12_log_set_sink(sink_collect, NULL);
   SetEnvironmentVariableA("RK_D3D12_DUMP_SHADERS", NULL);
   SetEnvironmentVariableA("RK_D3D12_DUMP_DIR", NULL);
   d3d12_fake_backend_install();
   d3d12_fake_backend_set_writable_mapping(1);
   if (load_board_file("dml-gemm-4d9f51c9.dxil", gemm_dxil, sizeof(gemm_dxil),
                       &gemm_dxil_size, GEMM_DXIL_BYTES) &&
       load_board_file("dml-gemm-4d9f51c9.dxbc", gemm_dxbc, sizeof(gemm_dxbc),
                       &gemm_dxbc_size, GEMM_DXBC_BYTES)) {
      gemm_rs = create_gemm_root_signature();
      CHECK(gemm_rs != NULL);
      if (gemm_rs != NULL) {
         case_gemm_dxil();
         case_gemm_dxbc();
         case_guard();
         case_cpp_frames();
         case_translate_abort();
         case_dump_before_translate();
         d3d12_root_signature_destroy(make_device(), make_root_signature());
      }
   }
   CHECK(d3d12_root_signature_live_count() == 0);
   d3d12_log_set_sink(NULL, NULL);
   d3d12_fake_rt_test_device_release();
   printf("d3d12_dxil_board_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
