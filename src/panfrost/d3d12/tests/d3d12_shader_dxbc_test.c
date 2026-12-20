/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DXBC 令牌流译成 SPIR-V 的单测（meson test，套件 d3d12，名称 D12-GSH-DBSPV）。
 *
 * 被测入口：计算阶段与图形阶段（顶点、像素）的翻译入口
 * （d3d12_shader_dxbc_translate、d3d12_shader_dxbc_translate_gfx），以及它们与
 * DXIL 入口共用的那一份实现（失败行、落盘）。用例：
 *   1. 七份 fxc 编出的计算语料在对应的根签名下译成功：cs_5_0 配空根签名；
 *      原始 UAV、结构化 SRV 加原始 UAV、类型化 UAV、4 个双字的根常量加原始
 *      UAV、根 CBV 加原始 UAV、SM 5.1 的资源空间 1。核对 SPIR-V 魔数、入口名
 *      main、阶段为计算、以及工作组三维与 DXIL 的同形语料相同。
 *   2. 失败行：DXBC 的失败行写出 bytecode=DXBC、SM 版本与哈希，原因串是映射
 *      函数的；翻译库自己报错时另写 translator 字段；同一阶段的第二次失败只
 *      计数不写行。
 *   3. 拒绝：资源空间不符（space1 的 UAV 配 space0 的根 UAV）、DXBC 程序交给
 *      DXIL 入口、DXIL 程序交给 DXBC 入口、种类不是计算（顶点令牌流）、令牌流
 *      被截断（长度越出可读范围）、令牌流字节数不是 4 的倍数（容器合成处拒绝）。
 *   4. 落盘：RK_D3D12_DUMP_SHADERS 恰为 1 时写出合成出来的容器（.dxbc）与
 *      SPIR-V；容器逐项核对（头、部件表、ISG1、OSG1、SHEX 与令牌流字节）。
 *   5. 图形阶段：同形的一对（顶点只输出 SV_Position、像素没有输入输出常量
 *      颜色）、输出两个插值量的顶点加只读其中一项的像素、SM 5.1 的顶点、写
 *      SV_Depth 的像素各译成功，位置号与分量号是合成签名里的寄存器与起始分量，
 *      与阶段链接算出的键相同；系统值检查按 DDI 签名条目与 DXIL 同一张表（像素
 *      输入 4 按 Geometry 能力判定：四项能力都为真时放行、缺 geometryShader 时
 *      拒绝；像素输出 23 拒绝，70 与 11 放行）；计算令牌流交给图形入口时拒绝。
 *   6. 几何阶段：gs_5_0（三角形原样输出）与顶点、像素三段链接后译成功，SPIR-V
 *      的执行模型是 Geometry，最大输出顶点数是 3。
 *   7. 外壳与域（D12-GTS-TESS）：hs_5_0（四边形域、分数偶、顺时针三角，含
 *      控制点阶段与分叉阶段）与 ds_5_0 各译成功，SPIR-V 的执行模型是
 *      TessellationControl 与 TessellationEvaluation，细分信息与 HLSL 属性
 *      相符；外壳经带 patch 的入口取出补丁位置偏移（控制点输出签名
 *      "寄存器 + 1"的最大值），域段交入同一个偏移，不交被拒绝并写一行原因；
 *      两份的对象（带补丁常量签名）合成容器的部件数是 4，PSG1 由补丁常量
 *      条目合成。
 *
 * 语料是 fxc（Windows SDK 10.0.26100.0）编出的真实容器与它的 DDI 形式
 * （tests/dxbc/gen_dxbc_corpus.py）。限制：开发板尚无 DXBC 着色器的实收参数，签名条目取语料按 fxc 输出转成的 DDI 形式。
 * 日志走输出钩子，不写真实日志文件。落盘目录是单测临时目录。
 * 文档：D12-GSH-DBSPV
 */

#include "d3d12_shader_dxbc.h"

#include "d3d12_dxbc_corpus.h"
#include "d3d12_dxbc_signature.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_shader.h"
#include "d3d12_shader_link.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 单测自己给的 ShaderCodeHash：容器头里的摘要也取它（翻译库解析时不核摘要，
 * 这里核对仓库里那一份是否原样写进容器）。限制：开发板尚无 DXBC 着色器的实收
 * 哈希。 */
static const unsigned char other_hash[D3D12_DXIL_SHADER_HASH_BYTES] = {
   0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe,
   0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef,
};

static const char other_hash_hex[] = "1032547698badcfe0123456789abcdef";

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

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int n = 0;
   size_t len = strlen(sub);

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += len;
   }
   return n;
}

#define PRIV_BYTES 8192
#define GUARD_BYTES 64
#define GUARD_BYTE 0xA5

static union {
   unsigned char bytes[PRIV_BYTES + GUARD_BYTES];
   void *p;
   long long ll;
   double d;
} priv;

static D3D12DDI_HROOTSIGNATURE
make_root_signature(void)
{
   D3D12DDI_HROOTSIGNATURE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = priv.bytes;
   return h;
}

static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = d3d12_fake_rt_test_device();
   return h;
}

static const struct d3d12_root_signature *
create_rs_from_params(D3D12DDI_ROOT_PARAMETER_0013 *params, UINT count)
{
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   SIZE_T n;

   memset(&rs, 0, sizeof(rs));
   rs.NumParameters = count;
   rs.pRootParameters = params;
   rs.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &rs;
   args.NodeMask = 1;

   memset(priv.bytes, GUARD_BYTE, sizeof(priv.bytes));
   n = d3d12_root_signature_calc_private_size(make_device(), &args);
   if (n == 0 || n > PRIV_BYTES)
      return NULL;
   if (d3d12_root_signature_create(make_device(), &args, make_root_signature()) !=
       S_OK)
      return NULL;
   return (const struct d3d12_root_signature *)priv.bytes;
}

static void
destroy_root_signature(void)
{
   d3d12_root_signature_destroy(make_device(), make_root_signature());
}

/* 一个根描述符参数（CBV、SRV 或 UAV），空间与寄存器由调用方给。 */
static void
root_descriptor_param(D3D12DDI_ROOT_PARAMETER_0013 *param,
                      D3D12DDI_ROOT_PARAMETER_TYPE type, UINT reg, UINT space)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = type;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->Descriptor.ShaderRegister = reg;
   param->Descriptor.RegisterSpace = space;
   param->Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
}

/* 一个根常量参数，占 dwords 个 32 位值。 */
static void
root_constants_param(D3D12DDI_ROOT_PARAMETER_0013 *param, UINT reg, UINT space,
                     UINT dwords)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->Constants.ShaderRegister = reg;
   param->Constants.RegisterSpace = space;
   param->Constants.Num32BitValues = dwords;
}

/* 一张只有一个视图范围的描述符表。 */
static void
table_param(D3D12DDI_ROOT_PARAMETER_0013 *param,
            D3D12DDI_DESCRIPTOR_RANGE_0013 *range,
            D3D12DDI_DESCRIPTOR_RANGE_TYPE type, UINT reg, UINT space)
{
   memset(range, 0, sizeof(*range));
   range->RangeType = type;
   range->NumDescriptors = 1;
   range->BaseShaderRegister = reg;
   range->RegisterSpace = space;
   range->Flags = D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_NONE;
   range->OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;

   memset(param, 0, sizeof(*param));
   param->ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->DescriptorTable.NumDescriptorRanges = 1;
   param->DescriptorTable.pDescriptorRanges = range;
}

/* 语料加一份着色器对象的内容：计算着色器只收令牌流与两组（0 项的）签名条目。 */
static void
corpus_info(const struct d3d12_dxbc_corpus_entry *entry,
            const unsigned char *hash, struct d3d12_shader_info *info)
{
   memset(info, 0, sizeof(*info));
   info->kind = entry->kind;
   info->program_version = entry->program_version;
   info->bytecode = D3D12_DXBC_BYTECODE_DXBC;
   info->code = entry->token;
   info->code_size = entry->token_size;
   info->input_count = entry->input_count;
   info->input_signature = entry->input_signature;
   info->output_count = entry->output_count;
   info->output_signature = entry->output_signature;
   memcpy(info->hash.Hash, hash, D3D12_DXIL_SHADER_HASH_BYTES);
}

static int
read_program(const struct d3d12_dxbc_corpus_entry *entry,
             const unsigned char *hash, struct d3d12_dxil_program *program)
{
   const char *reason;

   memset(program, 0, sizeof(*program));
   reason = d3d12_dxil_program_read(entry->token, entry->token_size,
                                    D3D12_DXIL_SHADER_COMPUTE, hash, program);
   if (reason != NULL) {
      fprintf(stderr, "FAIL read %s: %s\n", entry->name, reason);
      fails++;
      return 0;
   }
   return 1;
}

static unsigned
spirv_magic(const void *spirv)
{
   unsigned magic;

   memcpy(&magic, spirv, sizeof(magic));
   return magic;
}

/* ---- 1. 七份计算语料在对应的根签名下译成功 -------------------------------- */

/* 每份语料配对的根签名与 DXIL 的同形语料。根签名的参数在栈上，建好之后由
 * create_rs_from_params 复制进私有内存。 */
static const struct d3d12_root_signature *
root_for_corpus(enum d3d12_dxbc_corpus_id id)
{
   static D3D12DDI_ROOT_PARAMETER_0013 params[2];
   static D3D12DDI_DESCRIPTOR_RANGE_0013 range;

   switch (id) {
   case D3D12_DXBC_CORPUS_CS_5_0:
      /* 没有资源，空根签名。 */
      return NULL;
   case D3D12_DXBC_CORPUS_CS_5_0_UAV_RAW:
      root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
      return create_rs_from_params(params, 1);
   case D3D12_DXBC_CORPUS_CS_5_0_STRUCTURED:
      /* 结构化 SRV 走描述符表，原始 UAV 走根描述符。 */
      table_param(&params[0], &range, D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0);
      root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
      return create_rs_from_params(params, 2);
   case D3D12_DXBC_CORPUS_CS_5_0_TYPED:
      table_param(&params[0], &range, D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0);
      return create_rs_from_params(params, 1);
   case D3D12_DXBC_CORPUS_CS_5_0_ROOT_CONSTANTS:
      /* 常量缓冲按 4 个双字的根常量。 */
      root_constants_param(&params[0], 0, 0, 4);
      root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
      return create_rs_from_params(params, 2);
   case D3D12_DXBC_CORPUS_CS_5_0_ROOT_CBV:
      root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_CBV, 0, 0);
      root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
      return create_rs_from_params(params, 2);
   case D3D12_DXBC_CORPUS_CS_5_1_SPACE1:
      /* SM 5.1 的资源空间 1：根 UAV 与根 CBV 都按空间 1 匹配。 */
      root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 1);
      root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_CBV, 0, 1);
      return create_rs_from_params(params, 2);
   default:
      return NULL;
   }
}

static void
case_corpus(void)
{
   static const struct {
      enum d3d12_dxbc_corpus_id dxbc;
      enum d3d12_dxil_corpus_id dxil;
   } pairs[] = {
      { D3D12_DXBC_CORPUS_CS_5_0, D3D12_DXIL_CORPUS_CS_EMPTY },
      { D3D12_DXBC_CORPUS_CS_5_0_UAV_RAW, D3D12_DXIL_CORPUS_CS_ROOT_UAV_RAW },
      { D3D12_DXBC_CORPUS_CS_5_0_STRUCTURED,
        D3D12_DXIL_CORPUS_CS_TABLE_STRUCTURED },
      { D3D12_DXBC_CORPUS_CS_5_0_TYPED, D3D12_DXIL_CORPUS_CS_TABLE_TYPED },
      { D3D12_DXBC_CORPUS_CS_5_0_ROOT_CONSTANTS,
        D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS },
      { D3D12_DXBC_CORPUS_CS_5_0_ROOT_CBV, D3D12_DXIL_CORPUS_CS_ROOT_CBV },
      { D3D12_DXBC_CORPUS_CS_5_1_SPACE1, D3D12_DXIL_CORPUS_CS_ROOT_UAV_RAW },
   };
   unsigned i;

   for (i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
      const struct d3d12_dxbc_corpus_entry *entry =
         &d3d12_dxbc_corpus[pairs[i].dxbc];
      const struct d3d12_dxil_corpus_entry *dxil =
         &d3d12_dxil_corpus[pairs[i].dxil];
      const struct d3d12_root_signature *root = root_for_corpus(pairs[i].dxbc);
      struct d3d12_shader_info info;
      struct d3d12_dxil_program program;
      struct d3d12_shader_dxil_output out;
      const char *reason;

      sink_reset();
      memset(&out, 0, sizeof(out));
      corpus_info(entry, other_hash, &info);
      if (!read_program(entry, other_hash, &program)) {
         if (root != NULL)
            destroy_root_signature();
         continue;
      }
      reason = d3d12_shader_dxbc_translate(&program, &info, root, &out);
      if (reason != NULL || out.reason[0] != '\0' || out.spirv == NULL ||
          out.entry_point == NULL) {
         fprintf(stderr, "FAIL translate %s: %s\n%s", entry->name,
                 reason != NULL ? reason : "(null)", sink_buf);
         fails++;
         d3d12_shader_dxil_output_free(&out);
         if (root != NULL)
            destroy_root_signature();
         continue;
      }
      CHECK(out.spirv_size >= 20 && (out.spirv_size % 4) == 0);
      CHECK(spirv_magic(out.spirv) == 0x07230203u);
      CHECK(strcmp(out.entry_point, "main") == 0);
      CHECK(out.stage == D3D12_DXIL_SHADER_COMPUTE);
      /* 工作组与 DXIL 的同形语料相同（numthreads 相同）。 */
      CHECK(out.workgroup_x == dxil->workgroup_x);
      CHECK(out.workgroup_y == dxil->workgroup_y);
      CHECK(out.workgroup_z == dxil->workgroup_z);
      printf("corpus %s: entry=%s workgroup=%ux%ux%u spirv=%u\n", entry->name,
             out.entry_point, out.workgroup_x, out.workgroup_y,
             out.workgroup_z, (unsigned)out.spirv_size);
      d3d12_shader_dxil_output_free(&out);
      if (root != NULL)
         destroy_root_signature();
   }
   CHECK(d3d12_root_signature_live_count() == 0);
}

/* ---- 2. 失败行 -------------------------------------------------------------- */

static void
expect_reject(const char *title, const struct d3d12_dxbc_corpus_entry *entry,
              const struct d3d12_root_signature *root, const char *part,
              const char *sm)
{
   struct d3d12_shader_info info;
   struct d3d12_dxil_program program;
   struct d3d12_shader_dxil_output out;
   const char *reason;

   sink_reset();
   memset(&out, 0, sizeof(out));
   corpus_info(entry, other_hash, &info);
   if (!read_program(entry, other_hash, &program))
      return;
   reason = d3d12_shader_dxbc_translate(&program, &info, root, &out);
   if (reason == NULL || out.spirv != NULL || out.entry_point != NULL ||
       strstr(reason, part) == NULL || !sink_contains("failed") ||
       !sink_contains("bytecode=DXBC") ||
       !sink_contains(sm) ||
       !sink_contains("translator=") ||
       !sink_contains(other_hash_hex)) {
      fprintf(stderr, "FAIL reject %s: reason '%s'\n%s", title,
              reason != NULL ? reason : "(null)", sink_buf);
      fails++;
   }
   d3d12_shader_dxil_output_free(&out);
   printf("%s: rejected, %s\n", title, part);
}

static void
case_failure_line(void)
{
   const struct d3d12_dxbc_corpus_entry *uav =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_CS_5_0_UAV_RAW];
   const struct d3d12_dxbc_corpus_entry *space1 =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_CS_5_1_SPACE1];
   const struct d3d12_dxbc_corpus_entry *empty =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_CS_5_0];
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   const struct d3d12_root_signature *root;
   struct d3d12_shader_info info;
   struct d3d12_dxil_program program;
   struct d3d12_shader_dxil_output out;
   const char *reason;

   /* 原始 UAV 配空根签名：原因来自映射函数，行里写出 bytecode 与 SM 版本；
    * 翻译库这时没有报错，translator 写 (none)。 */
   expect_reject("no root signature", uav, NULL, "root signature=NULL",
                 "sm=5_0");
   if (!sink_contains("translator=")) {
      fprintf(stderr, "FAIL translator field: %s\n", sink_buf);
      fails++;
   }

   /* 同一阶段的第二次失败只计数：不再写行，原因串照样回给调用方。清空日志
    * 计数会把"同一阶段只写第一次"的记账一起清掉，所以两次调用之间不清。 */
   {
      size_t before = sink_len;

      memset(&out, 0, sizeof(out));
      corpus_info(uav, other_hash, &info);
      if (read_program(uav, other_hash, &program)) {
         reason = d3d12_shader_dxbc_translate(&program, &info, NULL, &out);
         CHECK(reason != NULL);
         CHECK(sink_len == before);
         d3d12_shader_dxil_output_free(&out);
      }
   }

   /* SM 5.1 的空间 1 配空间 0 的根 UAV：原因写出命中的空间与寄存器。 */
   root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root != NULL) {
      expect_reject("space mismatch", space1, root, "space=1", "sm=5_1");
      destroy_root_signature();
   }

   /* 翻译库自己报错：只有版本令牌与长度两个双字的令牌流合成得了容器，解析时
    * 翻译库报"SHEX 部分太小"，行里另写 translator 字段。 */
   sink_reset();
   memset(&out, 0, sizeof(out));
   memset(&program, 0, sizeof(program));
   corpus_info(uav, other_hash, &info);
   if (read_program(uav, other_hash, &program)) {
      struct d3d12_dxil_program truncated = program;

      truncated.token_size = 8;
      program = truncated;
      root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
      root = create_rs_from_params(params, 1);
      CHECK(root != NULL);
      if (root != NULL) {
         reason = d3d12_shader_dxbc_translate(&program, &info, root, &out);
         if (reason == NULL || !sink_contains("bytecode=DXBC") ||
             !sink_contains("reason=") ||
             !sink_contains("translator=SHEX chunk too small")) {
            fprintf(stderr, "FAIL truncated token: %s\n%s",
                    reason != NULL ? reason : "(null)", sink_buf);
            fails++;
         } else {
            printf("truncated token: rejected, %s\n", reason);
         }
         d3d12_shader_dxil_output_free(&out);
         destroy_root_signature();
      }
   }

   /* 空计算着色器（没有资源）配空根签名译成功，用来确认上面几次失败没有把
    * 同一阶段的行写满：这一份不写失败行。 */
   sink_reset();
   memset(&out, 0, sizeof(out));
   corpus_info(empty, other_hash, &info);
   if (read_program(empty, other_hash, &program)) {
      reason = d3d12_shader_dxbc_translate(&program, &info, NULL, &out);
      CHECK(reason == NULL);
      CHECK(!sink_contains("bytecode=DXBC"));
      d3d12_shader_dxil_output_free(&out);
   }
}

/* ---- 3. 拒绝：入口与程序对不上、种类不符、令牌流被截断 -------------------- */

static void
case_entry_checks(void)
{
   const struct d3d12_dxbc_corpus_entry *empty =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_CS_5_0];
   const struct d3d12_dxbc_corpus_entry *vs =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_VS_5_0];
   const struct d3d12_dxil_corpus_entry *dxil =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   struct d3d12_shader_info info;
   struct d3d12_dxil_program program;
   struct d3d12_shader_dxil_output out;
   const char *reason;

   /* DXBC 程序交给 DXIL 的计算入口：没有签名条目，合成不了容器。 */
   sink_reset();
   memset(&out, 0, sizeof(out));
   corpus_info(empty, other_hash, &info);
   if (read_program(empty, other_hash, &program)) {
      reason = d3d12_shader_dxil_translate(&program, NULL, &out);
      CHECK(reason != NULL &&
            strstr(reason, "shader signatures are not available") != NULL);
      CHECK(sink_contains("bytecode=DXBC"));
      d3d12_shader_dxil_output_free(&out);
      printf("dxil entry with DXBC: rejected, %s\n",
             reason != NULL ? reason : "(null)");
   }

   /* DXIL 程序交给 DXBC 入口。 */
   sink_reset();
   memset(&out, 0, sizeof(out));
   corpus_info(empty, other_hash, &info);
   CHECK(d3d12_dxil_program_read(dxil->code, dxil->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &program) == NULL);
   reason = d3d12_shader_dxbc_translate(&program, &info, NULL, &out);
   CHECK(reason != NULL &&
         strstr(reason, "the DXBC entry takes DXBC token streams") != NULL);
   CHECK(!sink_contains("bytecode=DXBC"));
   d3d12_shader_dxil_output_free(&out);
   printf("dxbc entry with DXIL: rejected, %s\n",
          reason != NULL ? reason : "(null)");

   /* 顶点令牌流交给 DXBC 的计算入口：种类不是 5。读程序时按顶点种类读。 */
   sink_reset();
   memset(&out, 0, sizeof(out));
   corpus_info(vs, other_hash, &info);
   CHECK(d3d12_dxil_program_read(vs->token, vs->token_size,
                                 D3D12_DXIL_SHADER_VERTEX, other_hash,
                                 &program) == NULL);
   program.kind = D3D12_DXIL_SHADER_VERTEX;
   reason = d3d12_shader_dxbc_translate(&program, &info, NULL, &out);
   CHECK(reason != NULL && strstr(reason, "is not compute (5)") != NULL);
   CHECK(sink_contains("bytecode=DXBC"));
   d3d12_shader_dxil_output_free(&out);
   printf("vertex token in the compute entry: rejected, %s\n",
          reason != NULL ? reason : "(null)");

   /* 顶点令牌流按计算种类读：识别的入口种类核对拒绝。 */
   sink_reset();
   reason = d3d12_dxil_program_read(vs->token, vs->token_size,
                                    D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                    &program);
   CHECK(reason != NULL && strstr(reason, "does not match entry kind") != NULL);
   printf("vertex token read as compute: rejected, %s\n",
          reason != NULL ? reason : "(null)");

   /* 截断的令牌流：头里声明的长度越出可读范围，识别处拒绝。 */
   sink_reset();
   reason = d3d12_dxil_program_read(empty->token,
                                    empty->token_size - 4u,
                                    D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                    &program);
   CHECK(reason != NULL && strstr(reason, "exceeds the readable memory") != NULL);
   printf("truncated token: rejected, %s\n", reason != NULL ? reason : "(null)");

   /* 字节数不是 4 的倍数：容器合成处拒绝，翻译入口的失败行仍写 DXBC 的两项。 */
   sink_reset();
   memset(&out, 0, sizeof(out));
   corpus_info(empty, other_hash, &info);
   if (read_program(empty, other_hash, &program)) {
      program.token_size = 10;
      reason = d3d12_shader_dxbc_translate(&program, &info, NULL, &out);
      CHECK(reason != NULL && strstr(reason, "not a multiple of 4") != NULL);
      CHECK(sink_contains("bytecode=DXBC") && sink_contains("sm=5_0"));
      d3d12_shader_dxil_output_free(&out);
      printf("token size 10: rejected, %s\n",
             reason != NULL ? reason : "(null)");
   }

   /* 签名条目数与指针不符：合成容器处拒绝。 */
   sink_reset();
   memset(&out, 0, sizeof(out));
   corpus_info(empty, other_hash, &info);
   if (read_program(empty, other_hash, &program)) {
      info.input_count = 1;
      info.input_signature = NULL;
      reason = d3d12_shader_dxbc_translate(&program, &info, NULL, &out);
      CHECK(reason != NULL && strstr(reason, "signature entries are NULL") != NULL);
      d3d12_shader_dxil_output_free(&out);
      printf("missing signature entries: rejected, %s\n",
             reason != NULL ? reason : "(null)");
   }
}

/* ---- 4. 落盘：合成出来的容器 ------------------------------------------------ */

/* 调试转储目录：相对当前工作目录，只在这组落盘用例里用。 */
#define DUMP_DIR "d12_dxbc_dump"

static unsigned
rd32(const unsigned char *p)
{
   unsigned v;

   memcpy(&v, p, sizeof(v));
   return v;
}

static int
read_file(const char *path, unsigned char *buf, size_t cap, size_t *got)
{
   HANDLE file;
   LARGE_INTEGER sz;
   DWORD n = 0;

   file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                      FILE_ATTRIBUTE_NORMAL, NULL);
   if (file == INVALID_HANDLE_VALUE)
      return 0;
   if (!GetFileSizeEx(file, &sz) || sz.QuadPart < 0 ||
       (unsigned long long)sz.QuadPart > cap) {
      CloseHandle(file);
      return 0;
   }
   if (sz.QuadPart > 0 &&
       (!ReadFile(file, buf, (DWORD)sz.QuadPart, &n, NULL) ||
        n != (DWORD)sz.QuadPart)) {
      CloseHandle(file);
      return 0;
   }
   CloseHandle(file);
   *got = n;
   return 1;
}

/* 在容器的部分表里找第一个标签相符的部分，返回部分数据起点与数据字节数。 */
static const unsigned char *
container_part(const unsigned char *container, unsigned fourcc,
               unsigned *payload_size)
{
   unsigned count = rd32(container + 28);
   unsigned i;

   for (i = 0; i < count; i++) {
      unsigned off = rd32(container + 32 + 4u * i);

      if (rd32(container + off) != fourcc)
         continue;
      *payload_size = rd32(container + off + 4);
      return container + off + 8;
   }
   return NULL;
}

static void
case_dump(void)
{
   const struct d3d12_dxbc_corpus_entry *uav =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_CS_5_0_UAV_RAW];
   D3D12DDI_ROOT_PARAMETER_0013 params[1];
   const struct d3d12_root_signature *root;
   struct d3d12_shader_info info;
   struct d3d12_dxil_program program;
   struct d3d12_shader_dxil_output out;
   char suffix[48];
   char path[MAX_PATH];
   char spv_path[MAX_PATH];
   static unsigned char filebuf[64 * 1024];
   size_t got = 0;
   unsigned part_size = 0;
   const unsigned char *part;
   size_t want;

   CreateDirectoryA(DUMP_DIR, NULL);
   d3d12_log_set_test_side_dir(DUMP_DIR);

   snprintf(suffix, sizeof(suffix), "%s.dxbc", other_hash_hex);
   CHECK(d3d12_log_side_path(path, sizeof(path), suffix) > 0);
   snprintf(suffix, sizeof(suffix), "%s.spv", other_hash_hex);
   CHECK(d3d12_log_side_path(spv_path, sizeof(spv_path), suffix) > 0);
   DeleteFileA(path);
   DeleteFileA(spv_path);

   SetEnvironmentVariableA("RK_D3D12_DUMP_SHADERS", "1");
   sink_reset();
   memset(&out, 0, sizeof(out));
   corpus_info(uav, other_hash, &info);
   root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root != NULL && read_program(uav, other_hash, &program)) {
      CHECK(d3d12_shader_dxbc_translate(&program, &info, root, &out) == NULL);
      CHECK(sink_contains("DXBC container written to"));
      CHECK(sink_contains("SPIR-V written to"));
      CHECK(read_file(path, filebuf, sizeof(filebuf), &got));
      /* 容器：头 32 字节、三份部件的偏移表、ISG1 与 OSG1 两份空部件（各 16
       * 字节）、程序数据部分（8 字节部件头加令牌流）。 */
      want = 32u + 3u * 4u + 16u + 16u + 8u + uav->token_size;
      CHECK(got == want);
      if (got == want) {
         CHECK(memcmp(filebuf, "DXBC", 4) == 0);
         CHECK(memcmp(filebuf + 4, other_hash, D3D12_DXIL_SHADER_HASH_BYTES) ==
               0);
         CHECK(rd32(filebuf + 24) == (unsigned)got);
         CHECK(rd32(filebuf + 28) == 3u);
         part = container_part(filebuf, D3D12_ISG1_FOURCC, &part_size);
         CHECK(part != NULL && part_size == 8u && rd32(part) == 0u);
         part = container_part(filebuf, D3D12_OSG1_FOURCC, &part_size);
         CHECK(part != NULL && part_size == 8u && rd32(part) == 0u);
         part = container_part(filebuf, D3D12_SHEX_FOURCC, &part_size);
         CHECK(part != NULL && part_size == uav->token_size);
         if (part != NULL && part_size == uav->token_size)
            CHECK(memcmp(part, uav->token, uav->token_size) == 0);
      }
      if (out.spirv != NULL) {
         CHECK(read_file(spv_path, filebuf, sizeof(filebuf), &got));
         CHECK(got == out.spirv_size);
         if (got == out.spirv_size)
            CHECK(memcmp(filebuf, out.spirv, got) == 0);
      }
      printf("dump: container %u bytes, SPIR-V %u bytes\n",
             (unsigned)want, (unsigned)out.spirv_size);
      d3d12_shader_dxil_output_free(&out);
      destroy_root_signature();
   }
   DeleteFileA(path);
   DeleteFileA(spv_path);
   SetEnvironmentVariableA("RK_D3D12_DUMP_SHADERS", NULL);
   d3d12_log_set_test_side_dir(NULL);
}

/* ---- 5. 图形阶段：顶点与像素 ------------------------------------------------ */

#define SPIRV_OP_DECORATE 71u
#define SPIRV_OP_ENTRY_POINT 15u
#define SPIRV_OP_EXECUTION_MODE 16u
#define SPIRV_DECORATION_BUILTIN 11u
#define SPIRV_DECORATION_LOCATION 30u
#define SPIRV_DECORATION_COMPONENT 31u
#define SPIRV_BUILTIN_POSITION 0u
#define SPIRV_BUILTIN_FRAG_DEPTH 22u
#define SPIRV_EXECUTION_MODEL_GEOMETRY 3u
#define SPIRV_EXEC_OUTPUT_VERTICES 26u

/* 指令流里有没有一条把某个变量标成某个 decoration 取值的 OpDecorate。 */
static int
spirv_has_decoration(const void *spirv, size_t size, unsigned decoration,
                     unsigned value)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned opcode = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (opcode == SPIRV_OP_DECORATE && wc >= 4 &&
          words[i + 2] == decoration && words[i + 3] == value)
         return 1;
      i += wc;
   }
   return 0;
}

/* OpEntryPoint 的执行模型是否为 model（几何阶段是 3）。 */
static int
spirv_has_execution_model(const void *spirv, size_t size, unsigned model)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned opcode = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (opcode == SPIRV_OP_ENTRY_POINT && wc >= 3 && words[i + 1] == model)
         return 1;
      i += wc;
   }
   return 0;
}

/* 指令流里有没有一条 OpExecutionMode 声明 mode、第一项立即数是 value。 */
static int
spirv_has_execution_mode_value(const void *spirv, size_t size, unsigned mode,
                               unsigned value)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned opcode = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (opcode == SPIRV_OP_EXECUTION_MODE && wc >= 4 &&
          words[i + 2] == mode && words[i + 3] == value)
         return 1;
      i += wc;
   }
   return 0;
}

/* 语料加一份着色器对象的内容，再读一次程序：kind 是入口要求的种类。 */
static int
gfx_read(const struct d3d12_dxbc_corpus_entry *entry, unsigned kind,
         struct d3d12_shader_info *info, struct d3d12_dxil_program *program)
{
   const char *reason;

   corpus_info(entry, other_hash, info);
   reason = d3d12_dxil_program_read(entry->token, entry->token_size, kind,
                                    other_hash, program);
   if (reason != NULL) {
      fprintf(stderr, "FAIL read %s: %s\n", entry->name, reason);
      fails++;
      return 0;
   }
   return 1;
}

/* 译一份图形阶段的 DXBC 着色器，像素的两个输出选项取键里的值。失败时记一行
 * 并返回假。 */
static int
gfx_translate(const struct d3d12_dxbc_corpus_entry *entry, unsigned kind,
              const struct d3d12_gfx_shader_key *key,
              struct d3d12_shader_dxil_output *out)
{
   struct d3d12_shader_info info;
   struct d3d12_dxil_program program;
   const char *reason;

   memset(out, 0, sizeof(*out));
   if (!gfx_read(entry, kind, &info, &program))
      return 0;
   reason = d3d12_shader_dxbc_translate_gfx(
      &program, &info, NULL, key->dual_source_blending, key->sample_count,
      out);
   if (reason != NULL) {
      fprintf(stderr, "FAIL translate %s: %s\n%s", entry->name, reason,
              sink_buf);
      fails++;
      d3d12_shader_dxil_output_free(out);
      return 0;
   }
   return 1;
}

/* 同形的一对：顶点只输出 SV_Position，像素没有输入、输出常量颜色。 */
static void
case_gfx_same_shape(void)
{
   const struct d3d12_dxbc_corpus_entry *vs =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_VS_5_0];
   const struct d3d12_dxbc_corpus_entry *ps =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_PS_5_0_CONST];
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_link_result link;
   struct d3d12_shader_dxil_output out;

   corpus_info(vs, other_hash, &vs_info);
   corpus_info(ps, other_hash, &ps_info);
   sink_reset();
   CHECK(d3d12_shader_link_gfx(&vs_info, &ps_info, true, &link) == NULL);
   CHECK(link.vertex.output_count == 1);
   CHECK(link.pixel.input_count == 0);
   CHECK(link.vertex.output[0].system_value == 1u);

   if (gfx_translate(vs, D3D12_DXIL_SHADER_VERTEX, &link.vertex, &out)) {
      CHECK(out.spirv_size >= 20 && (out.spirv_size % 4) == 0);
      CHECK(spirv_magic(out.spirv) == 0x07230203u);
      CHECK(strcmp(out.entry_point, "main") == 0);
      CHECK(out.stage == D3D12_DXIL_SHADER_VERTEX);
      CHECK(out.workgroup_x == 0 && out.workgroup_y == 0 &&
            out.workgroup_z == 0);
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_BUILTIN,
                                 SPIRV_BUILTIN_POSITION));
      printf("gfx vs_5_0: SV_Position is the Position builtin, spirv=%u\n",
             (unsigned)out.spirv_size);
   }
   d3d12_shader_dxil_output_free(&out);

   if (gfx_translate(ps, D3D12_DXIL_SHADER_PIXEL, &link.pixel, &out)) {
      CHECK(out.stage == D3D12_DXIL_SHADER_PIXEL);
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_LOCATION, 0));
      printf("gfx ps_5_0_const: SV_Target0 at location 0, spirv=%u\n",
             (unsigned)out.spirv_size);
   }
   d3d12_shader_dxil_output_free(&out);
}

/* 输出两个插值量的顶点加只读其中一项的像素：位置号与分量号两侧相同，译出的
 * SPIR-V 里同样是寄存器 1 的分量 0 与 2。 */
static void
case_gfx_interpolants(void)
{
   const struct d3d12_dxbc_corpus_entry *vs =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_VS_5_0_INTERP_TWO];
   const struct d3d12_dxbc_corpus_entry *ps =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_PS_5_0_READ_ONE];
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_link_result link;
   struct d3d12_shader_dxil_output out;

   corpus_info(vs, other_hash, &vs_info);
   corpus_info(ps, other_hash, &ps_info);
   sink_reset();
   CHECK(d3d12_shader_link_gfx(&vs_info, &ps_info, false, &link) == NULL);
   CHECK(link.vertex.output_count == 3);
   CHECK(link.pixel.input_count == 3);
   CHECK(link.linked_inputs == 2);
   CHECK(link.unwritten_inputs == 0);
   CHECK(link.vertex.output[1].location == 1 && link.vertex.output[1].component == 0);
   CHECK(link.vertex.output[2].location == 1 && link.vertex.output[2].component == 2);
   CHECK(link.pixel.input[1].location == 1 && link.pixel.input[1].component == 0);
   CHECK(link.pixel.input[2].location == 1 && link.pixel.input[2].component == 2);

   if (gfx_translate(vs, D3D12_DXIL_SHADER_VERTEX, &link.vertex, &out)) {
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_LOCATION, 1));
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_COMPONENT, 2));
      printf("gfx interpolants: vertex writes location 1 components 0 and 2\n");
   }
   d3d12_shader_dxil_output_free(&out);

   if (gfx_translate(ps, D3D12_DXIL_SHADER_PIXEL, &link.pixel, &out)) {
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_LOCATION, 1));
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_COMPONENT, 2));
      printf("gfx interpolants: pixel reads location 1 components 0 and 2\n");
   }
   d3d12_shader_dxil_output_free(&out);
}

/* 几何阶段的 DXBC：gs_5_0 的输入与 vs_5_0_interp_two 的输出、输出与
 * ps_5_0_read_one 的输入对位。三段链接之后译出几何段，SPIR-V 的执行模型是
 * Geometry，最大输出顶点数是 3（HLSL 的 maxvertexcount(3)）。 */
static void
case_gfx_geometry(void)
{
   const struct d3d12_dxbc_corpus_entry *gs =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_GS_5_0];
   const struct d3d12_dxbc_corpus_entry *vs =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_VS_5_0_INTERP_TWO];
   const struct d3d12_dxbc_corpus_entry *ps =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_PS_5_0_READ_ONE];
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info gs_info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_link_result link;
   struct d3d12_shader_dxil_output out;

   corpus_info(vs, other_hash, &vs_info);
   corpus_info(gs, other_hash, &gs_info);
   corpus_info(ps, other_hash, &ps_info);
   sink_reset();
   CHECK(d3d12_shader_link_gfx_with_geometry(&vs_info, &gs_info, &ps_info, false,
                                             &link) == NULL);
   CHECK(link.has_geometry);
   CHECK(link.geometry.input_count == 3);
   CHECK(link.geometry.output_count == 3);
   CHECK(link.linked_geometry_inputs == 2);
   CHECK(link.unwritten_geometry_inputs == 0);
   CHECK(link.linked_inputs == 2);
   CHECK(link.unwritten_inputs == 0);

   if (gfx_translate(gs, D3D12_DXIL_SHADER_GEOMETRY, &link.geometry, &out)) {
      CHECK(out.stage == D3D12_DXIL_SHADER_GEOMETRY);
      CHECK(!out.unsupported);
      CHECK(strcmp(out.entry_point, "main") == 0);
      CHECK(spirv_has_execution_model(out.spirv, out.spirv_size,
                                      SPIRV_EXECUTION_MODEL_GEOMETRY));
      CHECK(spirv_has_execution_mode_value(out.spirv, out.spirv_size,
                                           SPIRV_EXEC_OUTPUT_VERTICES, 3u));
      printf("gfx gs_5_0: translated as geometry, OutputVertices=3, spirv=%u\n",
             (unsigned)out.spirv_size);
   }
   d3d12_shader_dxil_output_free(&out);
}

/* 以未细分的 3 控制点补丁为输入的 DXBC 几何段（gs_5_0_patch3，dcl_inputprimitive
 * patch3）：翻译库（打过本项目的补丁）把 dxbc-spirv 的补丁输入换成 DXIL 的
 * ControlPointPatch3，SPIR-V 不写输入图元的执行模式，翻译结果的
 * geometry_patch_vertices 是 3。签名形状与 gs_5_0 相同，按同样的三段链接。 */
static void
case_gfx_geometry_patch(void)
{
   const struct d3d12_dxbc_corpus_entry *gs =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_GS_5_0_PATCH3];
   const struct d3d12_dxbc_corpus_entry *vs =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_VS_5_0_INTERP_TWO];
   const struct d3d12_dxbc_corpus_entry *ps =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_PS_5_0_READ_ONE];
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info gs_info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_link_result link;
   struct d3d12_shader_dxil_output out;
   enum d3d12_tess_geometry_input input = D3D12_TESS_GEO_INPUT_POINTS;

   corpus_info(vs, other_hash, &vs_info);
   corpus_info(gs, other_hash, &gs_info);
   corpus_info(ps, other_hash, &ps_info);
   sink_reset();
   CHECK(d3d12_shader_link_gfx_with_geometry(&vs_info, &gs_info, &ps_info, false,
                                             &link) == NULL);
   CHECK(link.has_geometry);

   if (gfx_translate(gs, D3D12_DXIL_SHADER_GEOMETRY, &link.geometry, &out)) {
      CHECK(out.stage == D3D12_DXIL_SHADER_GEOMETRY);
      CHECK(spirv_has_execution_model(out.spirv, out.spirv_size,
                                      SPIRV_EXECUTION_MODEL_GEOMETRY));
      CHECK(spirv_has_execution_mode_value(out.spirv, out.spirv_size,
                                           SPIRV_EXEC_OUTPUT_VERTICES, 3u));
      CHECK(d3d12_tess_geometry_input_from_spirv(out.spirv, out.spirv_size,
                                                 &input) == D3D12_TESS_INFO_OK);
      CHECK(input == D3D12_TESS_GEO_INPUT_UNKNOWN);
      CHECK(out.geometry_patch_vertices == 3);
      printf("gfx gs_5_0_patch3: translated as geometry with a patch of %u "
             "control points, spirv=%u\n",
             out.geometry_patch_vertices, (unsigned)out.spirv_size);
   }
   d3d12_shader_dxil_output_free(&out);

   /* 三角形输入的 gs_5_0 不是补丁：控制点数记 0。 */
   gs = &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_GS_5_0];
   corpus_info(gs, other_hash, &gs_info);
   CHECK(d3d12_shader_link_gfx_with_geometry(&vs_info, &gs_info, &ps_info, false,
                                             &link) == NULL);
   if (gfx_translate(gs, D3D12_DXIL_SHADER_GEOMETRY, &link.geometry, &out))
      CHECK(out.geometry_patch_vertices == 0);
   d3d12_shader_dxil_output_free(&out);
}

/* SM 5.1 的顶点与写 SV_Depth 的像素：两段各译一次。 */
static void
case_gfx_vertex_5_1_and_depth(void)
{
   const struct d3d12_dxbc_corpus_entry *vs =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_VS_5_1];
   const struct d3d12_dxbc_corpus_entry *depth =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_PS_5_0_DEPTH];
   struct d3d12_shader_info info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_link_result link;
   struct d3d12_shader_dxil_output out;

   corpus_info(vs, other_hash, &info);
   corpus_info(depth, other_hash, &ps_info);
   sink_reset();
   CHECK(d3d12_shader_link_gfx(&info, &ps_info, false, &link) == NULL);

   if (gfx_translate(vs, D3D12_DXIL_SHADER_VERTEX, &link.vertex, &out)) {
      CHECK(out.stage == D3D12_DXIL_SHADER_VERTEX);
      printf("gfx vs_5_1: translated, spirv=%u\n", (unsigned)out.spirv_size);
   }
   d3d12_shader_dxil_output_free(&out);

   /* SV_Depth 输出是 Vulkan 的 FragDepth 内建变量，不经位置号。 */
   if (gfx_translate(depth, D3D12_DXIL_SHADER_PIXEL, &link.pixel, &out)) {
      CHECK(out.stage == D3D12_DXIL_SHADER_PIXEL);
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_BUILTIN,
                                 SPIRV_BUILTIN_FRAG_DEPTH));
      printf("gfx ps_5_0_depth: SV_Depth is the FragDepth builtin\n");
   }
   d3d12_shader_dxil_output_free(&out);
}

/* ---- 7. 外壳与域（D12-GTS-TESS） --------------------------------------------- */

#define SPIRV_EXEC_MODEL_TESS_CONTROL 1u
#define SPIRV_EXEC_MODEL_TESS_EVALUATION 2u

/* fxc 的外壳（hs_5_0，四边形域、分数偶、顺时针三角，含控制点阶段与分叉阶段）
 * 与域段（ds_5_0）：外壳经带 patch 的入口译出并取出补丁位置偏移，域段交入
 * 同一个偏移。两份对象带补丁常量签名（fxc 的 PCSG 条目），合成容器的部件数
 * 是 4。细分信息按译出的执行模式核对。 */
static void
case_gfx_tess(void)
{
   const struct d3d12_dxbc_corpus_entry *hs =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_HS_5_0];
   const struct d3d12_dxbc_corpus_entry *ds =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_DS_5_0];
   struct d3d12_shader_info hs_info;
   struct d3d12_shader_info ds_info;
   struct d3d12_dxil_program hs_prog;
   struct d3d12_dxil_program ds_prog;
   struct d3d12_shader_dxil_output out;
   const char *reason;
   unsigned offset = 0;

   /* 外壳：三组签名条目（补丁常量一组是 fxc 的 PCSG），合成容器的部件数是 4，
    * PSG1 部件与 d3d12_dxbc_signature_write 对同一组条目的产出逐字节相同。 */
   if (gfx_read(hs, D3D12_DXIL_SHADER_HULL, &hs_info, &hs_prog)) {
      void *bytes = NULL;
      unsigned size = 0;
      char why[512];
      unsigned char patch_part[D3D12_DXBC_SIGNATURE_MAX_SIZE];
      struct d3d12_dxbc_signature_result sig;
      unsigned part_size = 0;
      const unsigned char *part;

      hs_info.patch_signature = d3d12_dxbc_corpus_hs_5_0_patch;
      hs_info.patch_count = d3d12_dxbc_corpus_hs_5_0_patch_count;

      CHECK(d3d12_shader_dxbc_build(&hs_prog, &hs_info, &bytes, &size, why,
                                    sizeof(why)) == 0);
      if (bytes != NULL) {
         CHECK(rd32(bytes + 28) == 4u);
         CHECK(d3d12_dxbc_signature_write(hs_info.patch_signature,
                                          hs_info.patch_count,
                                          D3D12_PSG1_FOURCC,
                                          D3D12_DXIL_SHADER_HULL, patch_part,
                                          sizeof(patch_part), &sig) == 0);
         /* container_part 交回的是部件头之后的数据，sig.size 含 8 字节部件头。 */
         part = container_part(bytes, D3D12_PSG1_FOURCC, &part_size);
         CHECK(part != NULL && part_size + 8u == (unsigned)sig.size);
         if (part != NULL && part_size + 8u == (unsigned)sig.size)
            CHECK(memcmp(part, patch_part + 8, part_size) == 0);
         d3d12_shader_dxbc_free(bytes);
      }

      sink_reset();
      memset(&out, 0, sizeof(out));
      reason = d3d12_shader_dxbc_translate_gfx_patch(
         &hs_prog, &hs_info, NULL, false, 0u,
         D3D12_SHADER_DXIL_PATCH_OFFSET_NONE, &offset, &out);
      if (reason != NULL || out.spirv == NULL) {
         fprintf(stderr, "FAIL translate hull %s: %s\n%s", hs->name,
                 reason != NULL ? reason : "(null)", sink_buf);
         fails++;
         d3d12_shader_dxil_output_free(&out);
      } else {
         CHECK(out.stage == D3D12_DXIL_SHADER_HULL);
         CHECK(!out.unsupported);
         CHECK(strcmp(out.entry_point, "main") == 0);
         CHECK(spirv_has_execution_model(out.spirv, out.spirv_size,
                                         SPIRV_EXEC_MODEL_TESS_CONTROL));
         CHECK(offset == 2u);
         CHECK(out.tess.stage == D3D12_TESS_STAGE_HULL);
         CHECK(out.tess.domain == D3D12_TESS_DOMAIN_QUAD);
         CHECK(out.tess.partitioning ==
               D3D12_TESS_PARTITIONING_FRACTIONAL_EVEN);
         CHECK(out.tess.output == D3D12_TESS_OUTPUT_TRIANGLE_CW);
         CHECK(out.tess.output_control_points == 4u);
         CHECK(out.tess.input_control_points == 4u);
         printf("gfx hs_5_0: translated as hull, offset=%u in=%u out=%u, "
                "spirv=%u\n", offset, out.tess.input_control_points,
                out.tess.output_control_points, (unsigned)out.spirv_size);
         d3d12_shader_dxil_output_free(&out);
      }
   }

   /* 域段：交入外壳段取出的补丁位置偏移。域段只发域执行模式，输出控制点数
    * 读 0，输入控制点数是外壳段的输出控制点数。 */
   if (gfx_read(ds, D3D12_DXIL_SHADER_DOMAIN, &ds_info, &ds_prog)) {
      ds_info.patch_signature = d3d12_dxbc_corpus_ds_5_0_patch;
      ds_info.patch_count = d3d12_dxbc_corpus_ds_5_0_patch_count;

      sink_reset();
      memset(&out, 0, sizeof(out));
      reason = d3d12_shader_dxbc_translate_gfx_patch(
         &ds_prog, &ds_info, NULL, false, 0u, offset, NULL, &out);
      if (reason != NULL || out.spirv == NULL) {
         fprintf(stderr, "FAIL translate domain %s: %s\n%s", ds->name,
                 reason != NULL ? reason : "(null)", sink_buf);
         fails++;
         d3d12_shader_dxil_output_free(&out);
      } else {
         CHECK(out.stage == D3D12_DXIL_SHADER_DOMAIN);
         CHECK(!out.unsupported);
         CHECK(spirv_has_execution_model(out.spirv, out.spirv_size,
                                         SPIRV_EXEC_MODEL_TESS_EVALUATION));
         CHECK(out.tess.stage == D3D12_TESS_STAGE_DOMAIN);
         CHECK(out.tess.domain == D3D12_TESS_DOMAIN_QUAD);
         CHECK(out.tess.partitioning == D3D12_TESS_PARTITIONING_UNSPECIFIED);
         CHECK(out.tess.output == D3D12_TESS_OUTPUT_UNSPECIFIED);
         CHECK(out.tess.output_control_points == 0u);
         /* 输入控制点数是翻译库 DXBC 前端的占位值：dxil-spirv 的
          * module_dxbc_ir.cpp 合成 DSState 元数据时写死 32（注释
          * "somewhat irrelevant"）。真实的域段输入控制点数由调用方按外壳段
          * 的输出控制点数填（d3d12_tess_check_compat 的契约，vkd3d-proton
          * 同样取外壳段的元数据）；DXIL 一路 dxc 写进 DSState 的值是真实的。 */
         CHECK(out.tess.input_control_points == 32u);
         printf("gfx ds_5_0: translated as domain, in=%u (library "
                "placeholder), spirv=%u\n", out.tess.input_control_points,
                (unsigned)out.spirv_size);
         d3d12_shader_dxil_output_free(&out);
      }

      /* 域段不交补丁位置偏移：拒绝并写一行原因，同一份第二次只计数。两次
       * 调用之间不清日志计数。 */
      {
         int call;

         sink_reset();
         for (call = 0; call < 2; call++) {
            memset(&out, 0, sizeof(out));
            reason = d3d12_shader_dxbc_translate_gfx_patch(
               &ds_prog, &ds_info, NULL, false, 0u,
               D3D12_SHADER_DXIL_PATCH_OFFSET_NONE, NULL, &out);
            CHECK(reason != NULL && reason == out.reason);
            CHECK(out.spirv == NULL && out.entry_point == NULL);
            CHECK(reason != NULL &&
                  strstr(reason, "patch_location_offset_in") != NULL);
            CHECK(reason != NULL &&
                  strstr(reason, "must be translated first") != NULL);
            CHECK(sink_count("must be translated first") == 1);
            d3d12_shader_dxil_output_free(&out);
         }
         printf("gfx ds_5_0 without offset: rejected with one log line\n");
      }
   }
}

/* 系统值检查：按 DDI 签名条目的 SystemValue 判定，与 DXIL 同一张表，由图形管线
 * 状态在翻译之前调用。像素输入的 SV_RenderTargetArrayIndex（4）按翻译库要声明的
 * Geometry 能力判定：四项能力都为真时放行，缺 geometryShader 时拒绝并写出取值、
 * 名字、能力名与字段取值。像素输出的 SV_Barycentrics（23）无条件拒绝；像素输出取
 * 70（fxc 不会写出的取值，旧的白名单当作 SV_InnerCoverage）与细分因子（11）不在
 * 拒绝表里，放行（不进签名的系统值由 PanVK 编译入口按 SPIR-V 能力核对）；放行的
 * 深度输出仍然译出；计算令牌流交给图形入口时按种类拒绝。签名条目由单测改写，
 * 令牌流不变。 */
static void
case_gfx_system_values(void)
{
   static const struct {
      int output;
      unsigned system_value;
      const char *name; /* 非空表示四项能力都为真时也被拒绝 */
   } cases[] = {
      { 0, 4, NULL }, /* 像素输入：四项能力都为真时放行 */
      { 1, 23, "SV_Barycentrics" },
      { 1, 70, NULL },
      { 0, 11, NULL },
   };
   const struct d3d12_dxbc_corpus_entry *ps =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_PS_5_0];
   struct d3d12_shader_info info;
   struct d3d12_dxil_program program;
   struct d3d12_shader_dxil_output out;
   struct d3d12_gfx_caps caps;
   char why[D3D12_SHADER_DXIL_REASON_MAX];
   const char *key;
   const char *reason;
   unsigned i;

   /* 开发板实测的内部设备图形能力：四项都是 1。 */
   memset(&caps, 0, sizeof(caps));
   caps.geometry_shader = true;
   caps.multi_viewport = true;
   caps.shader_output_viewport_index = true;
   caps.shader_output_layer = true;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      D3D12DDIARG_SIGNATURE_ENTRY_0012 entries[1];

      if (!gfx_read(ps, D3D12_DXIL_SHADER_PIXEL, &info, &program))
         continue;
      if (cases[i].output) {
         entries[0] = ps->output_signature[0];
         info.output_signature = entries;
         info.output_count = 1;
      } else {
         entries[0] = ps->input_signature[0];
         info.input_signature = entries;
         info.input_count = 1;
      }
      entries[0].SystemValue = (D3D10_SB_NAME)cases[i].system_value;
      key = "unset";
      reason = d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, why,
                                                   sizeof(why), &key);
      if (cases[i].name != NULL) {
         CHECK(reason != NULL && key != NULL);
         CHECK(reason != NULL && strstr(reason, cases[i].name) != NULL);
      } else {
         CHECK(reason == NULL && key == NULL);
      }
      printf("gfx system value %u: %s\n", cases[i].system_value,
             reason != NULL ? reason : "accepted");
   }

   /* 视口号与层号按能力判定：像素输入的 SV_RenderTargetArrayIndex 在四项都为真时
    * 放行（上面那一项），缺 geometryShader 时拒绝，原因写出能力名与字段取值。 */
   {
      D3D12DDIARG_SIGNATURE_ENTRY_0012 entries[1];

      if (gfx_read(ps, D3D12_DXIL_SHADER_PIXEL, &info, &program)) {
         entries[0] = ps->input_signature[0];
         entries[0].SystemValue = (D3D10_SB_NAME)4;
         info.input_signature = entries;
         info.input_count = 1;
         caps.geometry_shader = false;
         key = "unset";
         reason = d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, why,
                                                      sizeof(why), &key);
         CHECK(reason != NULL && key != NULL);
         CHECK(reason != NULL &&
               strstr(reason, "SystemValue=4 (SV_RenderTargetArrayIndex)") !=
                  NULL);
         CHECK(reason != NULL && strstr(reason, "Geometry") != NULL);
         CHECK(reason != NULL && strstr(reason, "geometryShader=0") != NULL);
         printf("gfx system value 4 without geometryShader: %s\n", reason);
         caps.geometry_shader = true;
      }
   }

   /* 放行的深度输出：ps_5_0_depth 仍然译出。 */
   {
      const struct d3d12_dxbc_corpus_entry *depth =
         &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_PS_5_0_DEPTH];

      sink_reset();
      if (gfx_read(depth, D3D12_DXIL_SHADER_PIXEL, &info, &program)) {
         CHECK(d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, why,
                                                   sizeof(why), &key) == NULL);
         memset(&out, 0, sizeof(out));
         reason = d3d12_shader_dxbc_translate_gfx(&program, &info, NULL, false,
                                                  0, &out);
         CHECK(reason == NULL);
         d3d12_shader_dxil_output_free(&out);
      }
   }

   /* 计算令牌流交给图形入口：种类不是像素与顶点。 */
   {
      const struct d3d12_dxbc_corpus_entry *cs =
         &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_CS_5_0];

      sink_reset();
      if (gfx_read(cs, D3D12_DXIL_SHADER_COMPUTE, &info, &program)) {
         memset(&out, 0, sizeof(out));
         reason = d3d12_shader_dxbc_translate_gfx(&program, &info, NULL, false,
                                                  0, &out);
         CHECK(reason != NULL);
         CHECK(out.unsupported);
         CHECK(strstr(reason, "is not built by this segment") != NULL);
         printf("gfx entry with a compute token: rejected, %s\n",
                reason != NULL ? reason : "(null)");
         d3d12_shader_dxil_output_free(&out);
      }
   }
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   SetEnvironmentVariableA("RK_D3D12_DUMP_SHADERS", NULL);
   d3d12_fake_backend_install();
   d3d12_fake_backend_set_writable_mapping(1);
   case_corpus();
   case_failure_line();
   case_entry_checks();
   case_dump();
   case_gfx_same_shape();
   case_gfx_interpolants();
   case_gfx_vertex_5_1_and_depth();
   case_gfx_geometry();
   case_gfx_geometry_patch();
   case_gfx_tess();
   case_gfx_system_values();
   CHECK(d3d12_root_signature_live_count() == 0);
   d3d12_log_set_sink(NULL, NULL);
   d3d12_fake_rt_test_device_release();
   d3d12_log_set_test_side_dir(NULL);
   SetEnvironmentVariableA("RK_D3D12_DUMP_SHADERS", NULL);
   printf("d3d12_shader_dxbc_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
