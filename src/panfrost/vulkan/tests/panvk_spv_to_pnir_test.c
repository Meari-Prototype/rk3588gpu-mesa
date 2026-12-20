/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * panvk_spv_to_pnir（电脑上造着色器转储的工具）的单测。
 *
 * 用法：panvk_spv_to_pnir_test <工作目录> <panvk_spv_to_pnir 程序的路径>
 *
 * 输入是下面内嵌的一份计算着色器 SPIR-V（三个存储缓冲、一组推常量、一个
 * specialization 常量、一个循环）。对它运行工具，核对：
 *
 * 1. 三份旁注（显式给绑定；改 specialization 常量并指定子组大小、绑定按 SPIR-V
 *    取；打开 robustBufferAccess）都编得出来，退出码 0，标准输出与 pipelines.txt
 *    各有三行。
 * 2. 二进制散列等于 EXPECT_HASH_* 两个值。这两个值是把计算管线的编译函数拆成
 *    "编译"与"上传"两步之前，用参照代码对同一份 SPIR-V、同样的旁注取的：
 *    散列不变即拆分没有改变驱动编出的二进制。第一份与第三份旁注的二进制相同，
 *    共用一个转储文件。
 * 3. 每个转储能读回重编，散列与文件名相同（工具写的转储与开发板写的走同一段
 *    代码，重放工具因此能逐字节重编），转储里的 GPU 号是本开发板的 0xa8670005
 *    （开发板实测，工具的缺省值）。
 * 4. 有问题的旁注被拒绝：SPIR-V 文件不存在、不影响计算着色器编译的特性名、
 *    没有 name 行，退出码 1，标准错误写出旁注、字段与取值。
 * 5. --device-info 写出的 GPU 号、子组大小、子组阶段（随几何开关）、图像 64 位
 *    原子与 16 位输入输出两项特性，以及扩展，含 VK_EXT_shader_long_vector。
 * 6. 长向量（码流在 long_vector/panvk_long_vector_spv.h，先按字节数与 CRC-32 核对
 *    数组与汇编结果相同）：8 个与 1024 个分量的着色器编得出来，二进制非空；
 *    1025 个分量的被拒绝，标准错误写出超过上限 1024。
 *    longVector 特性由编这两份着色器时标准错误没有 "Unsupported SPIR-V
 *    capability" 警告核对：物理设备不报告 longVector 时，前端不把 LongVectorEXT
 *    列入支持的能力，遇到它只写这条警告、照样编译，所以编得出来本身不能说明
 *    特性交到了前端。这条警告由 vtn_log 在未定义 NDEBUG 的构建中写到标准错误
 *    （debugoptimized 即如此）；定义了 NDEBUG 的构建不写，这项核对随之失效。
 *    maxVectorComponents 上限 1024 由 1024 个分量编得出来、
 *    1025 个分量报 "exceeds the target maximum 1024" 核对。
 *
 * 编译器或降低步骤有意改动、使这份着色器的二进制变化时，要更新两个期望散列。
 * 工作目录每次运行先清掉上一次的转储，再写本次的。
 */
// 文档：VK-CMD-SPV

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "panfrost/compiler/pan_nir_dump.h"
#include "util/detect_os.h"
#include "util/macros.h"
#include "util/crc32.h"
#include "util/os_file.h"
#include "util/u_dynarray.h"

#include "long_vector/panvk_long_vector_spv.h"

#if DETECT_OS_WINDOWS
#define PATH_SEP "\\"
#else
#define PATH_SEP "/"
#endif

/* 本开发板 Mali-G610（arch 10）的 GPU 号，开发板实测 */
#define GPU_ID_BOARD 0xa8670005u
/* 拆分之前的驱动代码编出的二进制的散列，取法见文件头的用例清单 */
#define EXPECT_HASH_DEFAULT 0x954be2f3585285acull
#define EXPECT_HASH_STRIDE8 0xa05e178885ae7ccdull

/*
 * 测试着色器，编译命令 glslc -fshader-stage=compute --target-env=vulkan1.2：
 *
 *    #version 450
 *    layout(local_size_x = 16) in;
 *    layout(constant_id = 0) const uint STRIDE = 4;
 *    layout(binding = 0) readonly buffer A { float a[]; };
 *    layout(binding = 1) readonly buffer B { float b[]; };
 *    layout(binding = 2) writeonly buffer D { float d[]; };
 *    layout(push_constant) uniform P { uint n; uint count; float scale; } p;
 *    void main()
 *    {
 *        uint i = gl_GlobalInvocationID.x;
 *        if (i >= p.n)
 *            return;
 *        float acc = 0.0;
 *        for (uint k = 0; k < p.count; k++)
 *            acc += a[i * STRIDE + k] * b[k];
 *        d[i] = acc * p.scale;
 *    }
 */
static const uint32_t dot_comp_spv[] = {
   0x07230203u, 0x00010500u, 0x000d000bu, 0x00000054u, 0x00000000u, 0x00020011u,
   0x00000001u, 0x0006000bu, 0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu,
   0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x000a000fu, 0x00000005u,
   0x00000004u, 0x6e69616du, 0x00000000u, 0x0000000bu, 0x00000014u, 0x00000030u,
   0x0000003cu, 0x00000048u, 0x00060010u, 0x00000004u, 0x00000011u, 0x00000010u,
   0x00000001u, 0x00000001u, 0x00030003u, 0x00000002u, 0x000001c2u, 0x000a0004u,
   0x475f4c47u, 0x4c474f4fu, 0x70635f45u, 0x74735f70u, 0x5f656c79u, 0x656e696cu,
   0x7269645fu, 0x69746365u, 0x00006576u, 0x00080004u, 0x475f4c47u, 0x4c474f4fu,
   0x6e695f45u, 0x64756c63u, 0x69645f65u, 0x74636572u, 0x00657669u, 0x00040005u,
   0x00000004u, 0x6e69616du, 0x00000000u, 0x00030005u, 0x00000008u, 0x00000069u,
   0x00080005u, 0x0000000bu, 0x475f6c67u, 0x61626f6cu, 0x766e496cu, 0x7461636fu,
   0x496e6f69u, 0x00000044u, 0x00030005u, 0x00000012u, 0x00000050u, 0x00040006u,
   0x00000012u, 0x00000000u, 0x0000006eu, 0x00050006u, 0x00000012u, 0x00000001u,
   0x6e756f63u, 0x00000074u, 0x00050006u, 0x00000012u, 0x00000002u, 0x6c616373u,
   0x00000065u, 0x00030005u, 0x00000014u, 0x00000070u, 0x00030005u, 0x00000020u,
   0x00636361u, 0x00030005u, 0x00000022u, 0x0000006bu, 0x00030005u, 0x0000002eu,
   0x00000041u, 0x00040006u, 0x0000002eu, 0x00000000u, 0x00000061u, 0x00030005u,
   0x00000030u, 0x00000000u, 0x00040005u, 0x00000032u, 0x49525453u, 0x00004544u,
   0x00030005u, 0x0000003au, 0x00000042u, 0x00040006u, 0x0000003au, 0x00000000u,
   0x00000062u, 0x00030005u, 0x0000003cu, 0x00000000u, 0x00030005u, 0x00000046u,
   0x00000044u, 0x00040006u, 0x00000046u, 0x00000000u, 0x00000064u, 0x00030005u,
   0x00000048u, 0x00000000u, 0x00040047u, 0x0000000bu, 0x0000000bu, 0x0000001cu,
   0x00030047u, 0x00000012u, 0x00000002u, 0x00050048u, 0x00000012u, 0x00000000u,
   0x00000023u, 0x00000000u, 0x00050048u, 0x00000012u, 0x00000001u, 0x00000023u,
   0x00000004u, 0x00050048u, 0x00000012u, 0x00000002u, 0x00000023u, 0x00000008u,
   0x00040047u, 0x0000002du, 0x00000006u, 0x00000004u, 0x00030047u, 0x0000002eu,
   0x00000002u, 0x00040048u, 0x0000002eu, 0x00000000u, 0x00000018u, 0x00050048u,
   0x0000002eu, 0x00000000u, 0x00000023u, 0x00000000u, 0x00030047u, 0x00000030u,
   0x00000018u, 0x00040047u, 0x00000030u, 0x00000021u, 0x00000000u, 0x00040047u,
   0x00000030u, 0x00000022u, 0x00000000u, 0x00040047u, 0x00000032u, 0x00000001u,
   0x00000000u, 0x00040047u, 0x00000039u, 0x00000006u, 0x00000004u, 0x00030047u,
   0x0000003au, 0x00000002u, 0x00040048u, 0x0000003au, 0x00000000u, 0x00000018u,
   0x00050048u, 0x0000003au, 0x00000000u, 0x00000023u, 0x00000000u, 0x00030047u,
   0x0000003cu, 0x00000018u, 0x00040047u, 0x0000003cu, 0x00000021u, 0x00000001u,
   0x00040047u, 0x0000003cu, 0x00000022u, 0x00000000u, 0x00040047u, 0x00000045u,
   0x00000006u, 0x00000004u, 0x00030047u, 0x00000046u, 0x00000002u, 0x00040048u,
   0x00000046u, 0x00000000u, 0x00000019u, 0x00050048u, 0x00000046u, 0x00000000u,
   0x00000023u, 0x00000000u, 0x00030047u, 0x00000048u, 0x00000019u, 0x00040047u,
   0x00000048u, 0x00000021u, 0x00000002u, 0x00040047u, 0x00000048u, 0x00000022u,
   0x00000000u, 0x00040047u, 0x00000053u, 0x0000000bu, 0x00000019u, 0x00020013u,
   0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00040015u, 0x00000006u,
   0x00000020u, 0x00000000u, 0x00040020u, 0x00000007u, 0x00000007u, 0x00000006u,
   0x00040017u, 0x00000009u, 0x00000006u, 0x00000003u, 0x00040020u, 0x0000000au,
   0x00000001u, 0x00000009u, 0x0004003bu, 0x0000000au, 0x0000000bu, 0x00000001u,
   0x0004002bu, 0x00000006u, 0x0000000cu, 0x00000000u, 0x00040020u, 0x0000000du,
   0x00000001u, 0x00000006u, 0x00030016u, 0x00000011u, 0x00000020u, 0x0005001eu,
   0x00000012u, 0x00000006u, 0x00000006u, 0x00000011u, 0x00040020u, 0x00000013u,
   0x00000009u, 0x00000012u, 0x0004003bu, 0x00000013u, 0x00000014u, 0x00000009u,
   0x00040015u, 0x00000015u, 0x00000020u, 0x00000001u, 0x0004002bu, 0x00000015u,
   0x00000016u, 0x00000000u, 0x00040020u, 0x00000017u, 0x00000009u, 0x00000006u,
   0x00020014u, 0x0000001au, 0x00040020u, 0x0000001fu, 0x00000007u, 0x00000011u,
   0x0004002bu, 0x00000011u, 0x00000021u, 0x00000000u, 0x0004002bu, 0x00000015u,
   0x00000029u, 0x00000001u, 0x0003001du, 0x0000002du, 0x00000011u, 0x0003001eu,
   0x0000002eu, 0x0000002du, 0x00040020u, 0x0000002fu, 0x0000000cu, 0x0000002eu,
   0x0004003bu, 0x0000002fu, 0x00000030u, 0x0000000cu, 0x00040032u, 0x00000006u,
   0x00000032u, 0x00000004u, 0x00040020u, 0x00000036u, 0x0000000cu, 0x00000011u,
   0x0003001du, 0x00000039u, 0x00000011u, 0x0003001eu, 0x0000003au, 0x00000039u,
   0x00040020u, 0x0000003bu, 0x0000000cu, 0x0000003au, 0x0004003bu, 0x0000003bu,
   0x0000003cu, 0x0000000cu, 0x0003001du, 0x00000045u, 0x00000011u, 0x0003001eu,
   0x00000046u, 0x00000045u, 0x00040020u, 0x00000047u, 0x0000000cu, 0x00000046u,
   0x0004003bu, 0x00000047u, 0x00000048u, 0x0000000cu, 0x0004002bu, 0x00000015u,
   0x0000004bu, 0x00000002u, 0x00040020u, 0x0000004cu, 0x00000009u, 0x00000011u,
   0x0004002bu, 0x00000006u, 0x00000051u, 0x00000010u, 0x0004002bu, 0x00000006u,
   0x00000052u, 0x00000001u, 0x0006002cu, 0x00000009u, 0x00000053u, 0x00000051u,
   0x00000052u, 0x00000052u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u,
   0x00000003u, 0x000200f8u, 0x00000005u, 0x0004003bu, 0x00000007u, 0x00000008u,
   0x00000007u, 0x0004003bu, 0x0000001fu, 0x00000020u, 0x00000007u, 0x0004003bu,
   0x00000007u, 0x00000022u, 0x00000007u, 0x00050041u, 0x0000000du, 0x0000000eu,
   0x0000000bu, 0x0000000cu, 0x0004003du, 0x00000006u, 0x0000000fu, 0x0000000eu,
   0x0003003eu, 0x00000008u, 0x0000000fu, 0x0004003du, 0x00000006u, 0x00000010u,
   0x00000008u, 0x00050041u, 0x00000017u, 0x00000018u, 0x00000014u, 0x00000016u,
   0x0004003du, 0x00000006u, 0x00000019u, 0x00000018u, 0x000500aeu, 0x0000001au,
   0x0000001bu, 0x00000010u, 0x00000019u, 0x000300f7u, 0x0000001du, 0x00000000u,
   0x000400fau, 0x0000001bu, 0x0000001cu, 0x0000001du, 0x000200f8u, 0x0000001cu,
   0x000100fdu, 0x000200f8u, 0x0000001du, 0x0003003eu, 0x00000020u, 0x00000021u,
   0x0003003eu, 0x00000022u, 0x0000000cu, 0x000200f9u, 0x00000023u, 0x000200f8u,
   0x00000023u, 0x000400f6u, 0x00000025u, 0x00000026u, 0x00000000u, 0x000200f9u,
   0x00000027u, 0x000200f8u, 0x00000027u, 0x0004003du, 0x00000006u, 0x00000028u,
   0x00000022u, 0x00050041u, 0x00000017u, 0x0000002au, 0x00000014u, 0x00000029u,
   0x0004003du, 0x00000006u, 0x0000002bu, 0x0000002au, 0x000500b0u, 0x0000001au,
   0x0000002cu, 0x00000028u, 0x0000002bu, 0x000400fau, 0x0000002cu, 0x00000024u,
   0x00000025u, 0x000200f8u, 0x00000024u, 0x0004003du, 0x00000006u, 0x00000031u,
   0x00000008u, 0x00050084u, 0x00000006u, 0x00000033u, 0x00000031u, 0x00000032u,
   0x0004003du, 0x00000006u, 0x00000034u, 0x00000022u, 0x00050080u, 0x00000006u,
   0x00000035u, 0x00000033u, 0x00000034u, 0x00060041u, 0x00000036u, 0x00000037u,
   0x00000030u, 0x00000016u, 0x00000035u, 0x0004003du, 0x00000011u, 0x00000038u,
   0x00000037u, 0x0004003du, 0x00000006u, 0x0000003du, 0x00000022u, 0x00060041u,
   0x00000036u, 0x0000003eu, 0x0000003cu, 0x00000016u, 0x0000003du, 0x0004003du,
   0x00000011u, 0x0000003fu, 0x0000003eu, 0x00050085u, 0x00000011u, 0x00000040u,
   0x00000038u, 0x0000003fu, 0x0004003du, 0x00000011u, 0x00000041u, 0x00000020u,
   0x00050081u, 0x00000011u, 0x00000042u, 0x00000041u, 0x00000040u, 0x0003003eu,
   0x00000020u, 0x00000042u, 0x000200f9u, 0x00000026u, 0x000200f8u, 0x00000026u,
   0x0004003du, 0x00000006u, 0x00000043u, 0x00000022u, 0x00050080u, 0x00000006u,
   0x00000044u, 0x00000043u, 0x00000029u, 0x0003003eu, 0x00000022u, 0x00000044u,
   0x000200f9u, 0x00000023u, 0x000200f8u, 0x00000025u, 0x0004003du, 0x00000006u,
   0x00000049u, 0x00000008u, 0x0004003du, 0x00000011u, 0x0000004au, 0x00000020u,
   0x00050041u, 0x0000004cu, 0x0000004du, 0x00000014u, 0x0000004bu, 0x0004003du,
   0x00000011u, 0x0000004eu, 0x0000004du, 0x00050085u, 0x00000011u, 0x0000004fu,
   0x0000004au, 0x0000004eu, 0x00060041u, 0x00000036u, 0x00000050u, 0x00000048u,
   0x00000016u, 0x00000049u, 0x0003003eu, 0x00000050u, 0x0000004fu, 0x000100fdu,
   0x00010038u,
};

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

static void
write_file(const char *dir, const char *name, const void *data, size_t size)
{
   char path[1024];

   snprintf(path, sizeof(path), "%s" PATH_SEP "%s", dir, name);
   FILE *fp = fopen(path, "wb");
   CHECK(fp != NULL, "cannot write %s", path);
   if (fp) {
      CHECK(fwrite(data, 1, size, fp) == size, "short write to %s", path);
      fclose(fp);
   }
}

static void
write_text(const char *dir, const char *name, const char *text)
{
   write_file(dir, name, text, strlen(text));
}

static char *
read_text(const char *dir, const char *name)
{
   char path[1024];
   size_t size;

   snprintf(path, sizeof(path), "%s" PATH_SEP "%s", dir, name);
   return os_read_file(path, &size);
}

/* 按 dir/index.txt 里记的散列删掉上一次的转储，再删两份清单。编译器的改动会让
 * 散列变化，旧转储留着就会混进本次的清单 */
static void
remove_old_dumps(const char *dir)
{
   char path[1024];
   char *index = read_text(dir, "index.txt");

   snprintf(path, sizeof(path), "%s" PATH_SEP "pipelines.txt", dir);
   remove(path);
   if (!index)
      return;
   snprintf(path, sizeof(path), "%s" PATH_SEP "index.txt", dir);
   remove(path);

   for (const char *line = index; line[0];) {
      snprintf(path, sizeof(path), "%s" PATH_SEP "%016" PRIx64 ".pnir", dir,
               (uint64_t)strtoull(line, NULL, 16));
      remove(path);

      const char *end = strchr(line, '\n');
      if (!end)
         break;
      line = end + 1;
   }
   free(index);
}

/* 运行工具：args 是程序名之后的整段参数。标准输出与标准错误读进 *out 与 *err
 * （调用者 free），返回退出码 */
static int
run_tool(const char *tool, const char *dir, const char *args, const char *tag,
         char **out, char **err)
{
   char cmd[4096], out_name[64], err_name[64];

   snprintf(out_name, sizeof(out_name), "%s.out", tag);
   snprintf(err_name, sizeof(err_name), "%s.err", tag);
   /* Windows 的命令解释器会去掉整条命令最外面的一对引号，所以再包一层 */
   snprintf(cmd, sizeof(cmd),
            DETECT_OS_WINDOWS
               ? "\"\"%s\" %s > \"%s" PATH_SEP "%s\" 2> \"%s" PATH_SEP "%s\"\""
               : "\"%s\" %s > \"%s" PATH_SEP "%s\" 2> \"%s" PATH_SEP "%s\"",
            tool, args, dir, out_name, dir, err_name);

   int status = system(cmd);
#if !DETECT_OS_WINDOWS
   status = (status >> 8) & 0xff;
#endif

   *out = read_text(dir, out_name);
   *err = read_text(dir, err_name);
   CHECK(*out && *err, "%s: cannot read the tool's output files", tag);
   return status;
}

static unsigned
count_lines(const char *text)
{
   unsigned n = 0;

   for (const char *c = text; text && *c; c++)
      n += *c == '\n';
   return n;
}

/* 清单（工具的标准输出或 pipelines.txt）里要有一行"散列 字节数 名字" */
static void
check_pipeline_line(const char *what, const char *text, uint64_t hash,
                    const char *name)
{
   char prefix[32], suffix[128];

   snprintf(prefix, sizeof(prefix), "%016" PRIx64 " ", hash);
   snprintf(suffix, sizeof(suffix), " %s", name);
   const size_t prefix_len = strlen(prefix), suffix_len = strlen(suffix);

   bool found = false;
   for (const char *line = text; line && line[0];) {
      const char *end = strchr(line, '\n');
      if (!end)
         break;
      /* 以文本方式写的文件在 Windows 上行尾是回车加换行 */
      size_t len = (size_t)(end - line);
      if (len > 0 && line[len - 1] == '\r')
         len--;
      if (len >= prefix_len + suffix_len &&
          strncmp(line, prefix, prefix_len) == 0 &&
          strncmp(line + len - suffix_len, suffix, suffix_len) == 0)
         found = true;
      line = end + 1;
   }
   CHECK(found, "%s: no line \"%s<size>%s\"", what, prefix, suffix);
}

/* 读回一个转储并重编：散列须与文件名相同 */
static void
check_replay(const char *dir, uint64_t hash)
{
   char name[64], path[1024], err[256] = "";
   size_t size = 0;

   snprintf(name, sizeof(name), "%016" PRIx64 ".pnir", hash);
   snprintf(path, sizeof(path), "%s" PATH_SEP "%s", dir, name);
   char *data = os_read_file(path, &size);
   CHECK(data != NULL, "%s: dump file is missing", name);
   if (!data)
      return;

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_nir_replay r;
   const bool ok =
      pan_nir_dump_replay(data, size, &binary, &r, err, sizeof(err));

   CHECK(ok, "%s: replay rejected the dump: %s", name, err);
   if (ok) {
      CHECK(r.hash == hash,
            "%s: replay hash is %016" PRIx64 ", want the file name", name,
            r.hash);
      CHECK(r.gpu_id == GPU_ID_BOARD, "%s: gpu_id=0x%08x, want 0x%08x", name,
            r.gpu_id, GPU_ID_BOARD);
      CHECK(r.stage == MESA_SHADER_COMPUTE, "%s: stage=%d, want compute", name,
            (int)r.stage);
      CHECK(r.info.stats.valhall.loops == 1, "%s: %u loop(s), want 1", name,
            r.info.stats.valhall.loops);
      printf("panvk_spv_to_pnir: replay %s name=%s bytes=%zu match\n", name,
             r.name, r.bin_size);
   }

   util_dynarray_fini(&binary);
   free(data);
}

/* 核对内嵌的长向量码流：字节数与 CRC-32 等于头文件记下的汇编结果，码流声明
 * LongVectorEXT 能力，并有一条分量数为 components 的 OpTypeVector */
static void
check_long_vector_spv(const char *name, const uint32_t *words, size_t size,
                      size_t expect_bytes, uint32_t expect_crc32,
                      unsigned components)
{
   CHECK(size == expect_bytes, "%s: %zu bytes, want %zu", name, size,
         expect_bytes);
   /* util_hash_crc32 不做最后的取反，取反后才是标准 CRC-32 */
   const uint32_t crc = ~util_hash_crc32(words, size);
   CHECK(crc == expect_crc32, "%s: crc32 0x%08x, want 0x%08x", name, crc,
         expect_crc32);

   /* SPIR-V 指令的第一个字：高 16 位是字数，低 16 位是操作码。头 5 个字是
    * 文件头。OpCapability 为 17，OpTypeVector 为 23（结果、分量类型、分量数）。
    * LongVectorEXT 为 5425。 */
   const size_t count = size / 4;
   bool has_cap = false, has_vector = false;
   for (size_t i = 5; i < count;) {
      const unsigned op = words[i] & 0xffff, wc = words[i] >> 16;
      if (wc == 0 || i + wc > count)
         break;
      if (op == 17 && wc == 2 && words[i + 1] == 5425)
         has_cap = true;
      if (op == 23 && wc == 4 && words[i + 3] == components)
         has_vector = true;
      i += wc;
   }
   CHECK(words[0] == 0x07230203u, "%s: magic 0x%08x", name, words[0]);
   CHECK(has_cap, "%s: no OpCapability LongVectorEXT", name);
   CHECK(has_vector, "%s: no OpTypeVector with %u components", name,
         components);
}

/* 清单里名为 name 的一行写的二进制字节数；没有这一行时返回 0 */
static unsigned long
pipeline_bytes(const char *text, const char *name)
{
   const size_t name_len = strlen(name);

   for (const char *line = text; line && line[0];) {
      const char *end = strchr(line, '\n');
      if (!end)
         break;
      size_t len = (size_t)(end - line);
      if (len > 0 && line[len - 1] == '\r')
         len--;
      /* 一行是"散列 字节数 名字"：散列 16 个十六进制字符 */
      if (len > 18 + name_len && line[16] == ' ' &&
          line[len - name_len - 1] == ' ' &&
          strncmp(line + len - name_len, name, name_len) == 0)
         return strtoul(line + 17, NULL, 10);
      line = end + 1;
   }
   return 0;
}

/* 6：长向量。8 与 1024 个分量编得出来，1025 个分量被拒绝 */
static void
test_long_vector(const char *dir, const char *tool)
{
   char lv_dir[1024], args[2048], *out, *err;

   check_long_vector_spv("lv8", lv8_spv, sizeof(lv8_spv), LV8_SPV_BYTES,
                         LV8_SPV_CRC32, LV8_SPV_COMPONENTS);
   check_long_vector_spv("lv1024", lv1024_spv, sizeof(lv1024_spv),
                         LV1024_SPV_BYTES, LV1024_SPV_CRC32,
                         LV1024_SPV_COMPONENTS);
   check_long_vector_spv("lv1025", lv1025_spv, sizeof(lv1025_spv),
                         LV1025_SPV_BYTES, LV1025_SPV_CRC32,
                         LV1025_SPV_COMPONENTS);

   /* 单独一个子目录：上面几条用例的清单行数不受影响 */
   snprintf(lv_dir, sizeof(lv_dir), "%s" PATH_SEP "long_vector", dir);
   os_mkdir(lv_dir, 0755);
   remove_old_dumps(lv_dir);

   write_file(lv_dir, "lv8.spv", lv8_spv, sizeof(lv8_spv));
   write_file(lv_dir, "lv1024.spv", lv1024_spv, sizeof(lv1024_spv));
   write_file(lv_dir, "lv1025.spv", lv1025_spv, sizeof(lv1025_spv));
   write_text(lv_dir, "lv8.note", "name lv8\nspv lv8.spv\nbuffers 0 1\n");
   write_text(lv_dir, "lv1024.note",
              "name lv1024\nspv lv1024.spv\nbuffers 0 1\n");
   write_text(lv_dir, "lv1025.note",
              "name lv1025\nspv lv1025.spv\nbuffers 0 1\n");

   snprintf(args, sizeof(args),
            "--out \"%s\" \"%s" PATH_SEP "lv8.note\" \"%s" PATH_SEP
            "lv1024.note\"",
            lv_dir, lv_dir, lv_dir);
   int status = run_tool(tool, lv_dir, args, "lv_good", &out, &err);
   CHECK(status == 0, "long vector notes: exit code %d, want 0; stderr: %s",
         status, err ? err : "");
   /* 前端遇到支持集之外的能力只警告、照样打开，所以编得出来不能说明 longVector
    * 交到了前端；没有这条警告才能说明 */
   CHECK(err && strstr(err, "Unsupported SPIR-V capability") == NULL,
         "long vector notes: stderr has \"Unsupported SPIR-V capability\", "
         "longVector did not reach the SPIR-V front end; stderr: %s",
         err ? err : "");
   CHECK(count_lines(out) == 2,
         "long vector notes: %u line(s) on stdout, want 2", count_lines(out));
   static const char *const good[] = {"lv8", "lv1024"};
   for (unsigned i = 0; i < ARRAY_SIZE(good); i++) {
      const unsigned long bytes = pipeline_bytes(out, good[i]);
      CHECK(bytes > 0, "%s: no line with a non-empty binary on stdout",
            good[i]);
      printf("panvk_spv_to_pnir: long vector %s binary=%lu bytes\n", good[i],
             bytes);
   }
   free(out);
   free(err);

   char *pipelines = read_text(lv_dir, "pipelines.txt");
   CHECK(count_lines(pipelines) == 2,
         "long vector pipelines.txt: %u line(s), want 2",
         count_lines(pipelines));
   for (unsigned i = 0; i < ARRAY_SIZE(good); i++) {
      CHECK(pipeline_bytes(pipelines, good[i]) > 0,
            "long vector pipelines.txt: no line for %s", good[i]);
   }
   free(pipelines);

   snprintf(args, sizeof(args), "--out \"%s\" \"%s" PATH_SEP "lv1025.note\"",
            lv_dir, lv_dir);
   status = run_tool(tool, lv_dir, args, "lv_bad", &out, &err);
   CHECK(status == 1, "lv1025: exit code %d, want 1", status);
   CHECK(count_lines(out) == 0, "lv1025: %u line(s) on stdout, want 0",
         count_lines(out));
   static const char *const reasons[] = {
      "Vector component count 1025 exceeds the target maximum 1024",
      "lv1025.note spirv to nir failed: spv=",
   };
   for (unsigned i = 0; i < ARRAY_SIZE(reasons); i++) {
      CHECK(err && strstr(err, reasons[i]) != NULL,
            "lv1025: stderr has no \"%s\"; stderr: %s", reasons[i],
            err ? err : "");
   }
   free(out);
   free(err);

   pipelines = read_text(lv_dir, "pipelines.txt");
   CHECK(count_lines(pipelines) == 2,
         "long vector pipelines.txt: %u line(s) after lv1025, want 2",
         count_lines(pipelines));
   free(pipelines);
}

int
main(int argc, char **argv)
{
   if (argc < 3) {
      printf("usage: panvk_spv_to_pnir_test <work dir> <panvk_spv_to_pnir>\n");
      return 2;
   }

   const char *dir = argv[1];
   const char *tool = argv[2];
   char args[2048], *out, *err;

   /* 断言中止时已检查的用例仍要显示出来 */
   setvbuf(stdout, NULL, _IONBF, 0);
   glsl_type_singleton_init_or_ref();

   os_mkdir(dir, 0755);
   remove_old_dumps(dir);

   write_file(dir, "dot.spv", dot_comp_spv, sizeof(dot_comp_spv));
   write_text(dir, "dot.note", "name unit_dot\nspv dot.spv\nbuffers 0 3\n");
   write_text(dir, "stride8.note",
              "# bindings come from the SPIR-V\n"
              "name unit_dot_stride8\nspv dot.spv\nspec 0 8\nsubgroup 16\n");
   write_text(dir, "robust.note",
              "name unit_dot_robust\nspv dot.spv\n"
              "feature robustBufferAccess 1\n");
   write_text(dir, "bad_spv.note", "name bad_spv\nspv missing.spv\n");
   write_text(dir, "bad_feature.note",
              "name bad_feature\nspv dot.spv\nfeature geometryShader 1\n");
   write_text(dir, "bad_noname.note", "spv dot.spv\n");

   /* 1～3：三份好的旁注 */
   snprintf(args, sizeof(args),
            "--out \"%s\" \"%s" PATH_SEP "dot.note\" \"%s" PATH_SEP
            "stride8.note\" \"%s" PATH_SEP "robust.note\"",
            dir, dir, dir, dir);
   int status = run_tool(tool, dir, args, "good", &out, &err);
   CHECK(status == 0, "good notes: exit code %d, want 0; stderr: %s", status,
         err ? err : "");
   CHECK(count_lines(out) == 3, "good notes: %u line(s) on stdout, want 3",
         count_lines(out));
   check_pipeline_line("stdout", out, EXPECT_HASH_DEFAULT, "unit_dot");
   check_pipeline_line("stdout", out, EXPECT_HASH_STRIDE8, "unit_dot_stride8");
   check_pipeline_line("stdout", out, EXPECT_HASH_DEFAULT, "unit_dot_robust");
   free(out);
   free(err);

   char *pipelines = read_text(dir, "pipelines.txt");
   CHECK(count_lines(pipelines) == 3, "pipelines.txt: %u line(s), want 3",
         count_lines(pipelines));
   check_pipeline_line("pipelines.txt", pipelines, EXPECT_HASH_DEFAULT,
                       "unit_dot");
   check_pipeline_line("pipelines.txt", pipelines, EXPECT_HASH_STRIDE8,
                       "unit_dot_stride8");
   check_pipeline_line("pipelines.txt", pipelines, EXPECT_HASH_DEFAULT,
                       "unit_dot_robust");
   free(pipelines);

   /* 两个不同的二进制，index.txt 两行：同一个二进制只记第一次 */
   char *index = read_text(dir, "index.txt");
   CHECK(count_lines(index) == 2, "index.txt: %u line(s), want 2",
         count_lines(index));
   CHECK(index && strstr(index, "\tunit_dot\t") != NULL,
         "index.txt: no row named unit_dot");
   free(index);

   check_replay(dir, EXPECT_HASH_DEFAULT);
   check_replay(dir, EXPECT_HASH_STRIDE8);

   /* 4：被拒绝的旁注。三份一起给，工具逐份写原因后继续 */
   snprintf(args, sizeof(args),
            "--out \"%s\" \"%s" PATH_SEP "bad_spv.note\" \"%s" PATH_SEP
            "bad_feature.note\" \"%s" PATH_SEP "bad_noname.note\"",
            dir, dir, dir, dir);
   status = run_tool(tool, dir, args, "bad", &out, &err);
   CHECK(status == 1, "bad notes: exit code %d, want 1", status);
   CHECK(count_lines(out) == 0, "bad notes: %u line(s) on stdout, want 0",
         count_lines(out));
   static const char *const reasons[] = {
      "bad_spv.note cannot open spv=",
      "bad_feature.note line=3 feature=geometryShader",
      "bad_noname.note line=0 no name line",
   };
   for (unsigned i = 0; i < ARRAY_SIZE(reasons); i++) {
      CHECK(err && strstr(err, reasons[i]) != NULL,
            "bad notes: stderr has no \"%s\"; stderr: %s", reasons[i],
            err ? err : "");
   }
   pipelines = read_text(dir, "pipelines.txt");
   CHECK(count_lines(pipelines) == 3,
         "pipelines.txt: %u line(s) after the rejected notes, want 3",
         count_lines(pipelines));
   free(pipelines);
   free(out);
   free(err);

   /* 5：设备信息 */
   status = run_tool(tool, dir, "--device-info", "info", &out, &err);
   CHECK(status == 0, "--device-info: exit code %d, want 0", status);
   CHECK(out && strstr(out, "gpu_id 0xa8670005") != NULL,
         "--device-info: no \"gpu_id 0xa8670005\" line");
   CHECK(out && strstr(out, "property subgroupSize 16") != NULL,
         "--device-info: no \"property subgroupSize 16\" line");
   CHECK(out && strstr(out, "extension VK_KHR_shader_float16_int8 ") != NULL,
         "--device-info: no VK_KHR_shader_float16_int8 extension line");
   CHECK(out && strstr(out, "feature shaderImageInt64Atomics 1") != NULL,
         "--device-info: no \"feature shaderImageInt64Atomics 1\" line");
   CHECK(out && strstr(out, "feature storageInputOutput16 1") != NULL,
         "--device-info: no \"feature storageInputOutput16 1\" line");

   /* 子组阶段随几何开关（工具进程继承本进程的环境）：开关打开时是顶点、外壳、
    * 域、几何、片元与计算（63），RK_VK_GS=0 时只有片元与计算（48）。
    * 网格开关缺省打开，只有 RK_VK_MESH 的取值正好是 "0" 才关闭，并且要几何开关
    * 打开（panvk_mesh_caps.h 的 panvk_mesh_shader_enabled）；网格开关打开时另加
    * 任务与网格两个阶段（0x40 与 0x80）。两个开关都不设时是 255，RK_VK_MESH=0 时
    * 是 63，RK_VK_GS=0 时不论 RK_VK_MESH 取值都是 48。工具的假设备是 v10。 */
   {
      const char *gs_env = getenv("RK_VK_GS");
      const char *mesh_env = getenv("RK_VK_MESH");
      const bool gs_on = gs_env == NULL || strcmp(gs_env, "0") != 0;
      const bool mesh_on =
         gs_on && (mesh_env == NULL || strcmp(mesh_env, "0") != 0);
      const unsigned want_stages =
         0x30u | (gs_on ? 0x0fu : 0u) | (mesh_on ? 0xc0u : 0u);
      char want_line[64];

      snprintf(want_line, sizeof(want_line),
               "property subgroupSupportedStages %u", want_stages);
      CHECK(out && strstr(out, want_line) != NULL,
            "--device-info: no \"property subgroupSupportedStages %u\" line "
            "(RK_VK_GS=%s, RK_VK_MESH=%s)",
            want_stages, gs_env ? gs_env : "unset",
            mesh_env ? mesh_env : "unset");
   }
   CHECK(out && strstr(out, "extension VK_EXT_shader_long_vector ") != NULL,
         "--device-info: no VK_EXT_shader_long_vector extension line");
   free(out);
   free(err);

   test_long_vector(dir, tool);

   glsl_type_singleton_decref();
   if (failures) {
      printf("panvk_spv_to_pnir: %d check(s) failed\n", failures);
      return 1;
   }

   printf("panvk_spv_to_pnir: all checks passed\n");
   return 0;
}
