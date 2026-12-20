/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DXBC 容器合成的单测（meson test，套件 d3d12，名称
 * D12-GSH-DXBC (container)）。
 *
 * 被测代码：d3d12_dxbc_container.c 的合成函数，签名部件取
 * d3d12_dxbc_signature.c。用例：
 *   1. 二十二份 fxc 语料：令牌流加 DDI 条目合成的签名部件装进 DXBC 容器，
 *      交 dxil_spv_parse_dxil_blob 解析成功，阶段（像素 0→PIXEL、顶点 1→
 *      VERTEX、计算 5→COMPUTE）与入口名 main 正确；合成容器里的程序数据
 *      部件与 fxc 原容器的 SHEX 部件逐字节相同；经
 *      d3d12_dxbc_program_read 认返回 DXBC 且令牌流与语料相同；头里的摘要
 *      与 DDI 给的 ShaderCodeHash 相同；容器版本 1.0、部件数 3。
 *   2. 外壳阶段的 PSG1：部件进容器（部件数 4），读回字段与输入相同；
 *      hash 为 NULL 时摘要写 16 个 0。
 *   3. 合成容器的拒绝：令牌流为空、不足 8 字节、不是 4 的倍数、超过上限；
 *      两组签名为空、部件字节数不足 16 或不是 4 的倍数；PSG1 为空却有
 *      字节数、有指针却 0 字节；种类 6 以上、主版本 3 与 6；容量不足。
 *
 * 语料是 fxc（Windows SDK 10.0.26100.0）编出的真实容器与它的 DDI 形式
 * （tests/dxbc/gen_dxbc_corpus.py）。DXBC 着色器的参数按头文件与
 * d3d12TokenizedProgramFormat.hpp 的取值输入。
 * 文档：D12-GSH-DXBC
 */

#include "d3d12_dxbc_container.h"
#include "d3d12_dxbc_corpus.h"
#include "d3d12_dxbc_program.h"
#include "dxil_spirv_c.h"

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

static unsigned
rd32(const unsigned char *p)
{
   unsigned v;

   memcpy(&v, p, sizeof(v));
   return v;
}

static void
wr32(unsigned char *p, unsigned v)
{
   memcpy(p, &v, sizeof(v));
}

static int
reason_has(const char *reason, const char *part)
{
   return reason != NULL && strstr(reason, part) != NULL;
}

/* 在容器（fxc 原容器或合成容器）的部分表里找第一个标签相符的部分，返返回
 * 部分数据起点与数据字节数。 */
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

/* 版本令牌种类到翻译库阶段的对照：0 像素、1 顶点、2 几何、5 计算。 */
static dxil_spv_shader_stage
kind_to_stage(unsigned kind)
{
   switch (kind) {
   case 0u:
      return DXIL_SPV_STAGE_PIXEL;
   case 1u:
      return DXIL_SPV_STAGE_VERTEX;
   case 2u:
      return DXIL_SPV_STAGE_GEOMETRY;
   case 3u:
      return DXIL_SPV_STAGE_HULL;
   case 4u:
      return DXIL_SPV_STAGE_DOMAIN;
   default:
      return DXIL_SPV_STAGE_COMPUTE;
   }
}

/* DDI 给的 ShaderCodeHash（任取 16 字节；DDI 字段是
 * D3D12DDI_SHADERCACHE_HASH 的 16 字节数组）。 */
static const unsigned char ddi_hash[D3D12_DXBC_CONTAINER_HASH_SIZE] = {
   0x8d, 0x9e, 0x41, 0xc7, 0x2b, 0x5a, 0x93, 0x04,
   0xe6, 0x11, 0xd8, 0x70, 0x3c, 0xaf, 0x25, 0x66,
};

/* ---- 1. 语料：合成容器、解析、程序数据部件 ---------------------------------- */

static void
case_corpus_containers(void)
{
   unsigned i;

   for (i = 0; i < D3D12_DXBC_CORPUS_COUNT; i++) {
      const struct d3d12_dxbc_corpus_entry *e = &d3d12_dxbc_corpus[i];
      unsigned char isg[D3D12_DXBC_SIGNATURE_MAX_SIZE];
      unsigned char osg[D3D12_DXBC_SIGNATURE_MAX_SIZE];
      unsigned char buf[4096];
      struct d3d12_dxbc_signature_result sig;
      struct d3d12_dxbc_container_result cont;
      struct d3d12_dxbc_container_build build;
      struct d3d12_dxbc_program prog;
      const unsigned char *fxc_code;
      const unsigned char *synth_code;
      unsigned fxc_code_size;
      unsigned synth_code_size;
      size_t size;
      dxil_spv_parsed_blob blob;
      dxil_spv_result rc;
      unsigned entry_count;
      const char *entry_name;
      dxil_spv_shader_stage stage;

      /* 两组签名部件：DDI 条目合成 ISG1 与 OSG1。 */
      unsigned isg_size;
      unsigned osg_size;

      CHECK(d3d12_dxbc_signature_write(e->input_signature, e->input_count,
                                       D3D12_ISG1_FOURCC, e->kind, isg,
                                       sizeof(isg), &sig) == 0);
      CHECK(sig.reason == NULL);
      isg_size = (unsigned)sig.size;
      CHECK(d3d12_dxbc_signature_write(e->output_signature, e->output_count,
                                       D3D12_OSG1_FOURCC, e->kind, osg,
                                       sizeof(osg), &sig) == 0);
      CHECK(sig.reason == NULL);
      osg_size = (unsigned)sig.size;

      build.token = e->token;
      build.token_size = e->token_size;
      build.input_signature = isg;
      build.input_signature_size = isg_size;
      build.output_signature = osg;
      build.output_signature_size = osg_size;
      build.patch_signature = NULL;
      build.patch_signature_size = 0u;
      build.hash = ddi_hash;
      /* 先用大容量写出得到总字节数，再按容量边界各写一次。 */
      CHECK(d3d12_dxbc_container_write(&build, buf, sizeof(buf), &cont) == 0);
      CHECK(cont.reason == NULL);
      size = cont.size;
      CHECK(size == 32u + 4u * 3u + isg_size + osg_size + 8u + e->token_size);
      CHECK(d3d12_dxbc_container_write(&build, buf, size, &cont) == 0);
      CHECK(cont.size == size);
      CHECK(d3d12_dxbc_container_write(&build, buf, size - 1u, &cont) != 0);
      CHECK(reason_has(cont.reason, "capacity is"));

      /* 头：FourCC、摘要、主次版本、部件数 3。 */
      CHECK(memcmp(buf, "DXBC", 4) == 0);
      CHECK(memcmp(buf + 4, ddi_hash, sizeof(ddi_hash)) == 0);
      CHECK(buf[20] == 1u && buf[22] == 0u);
      CHECK(rd32(buf + 28) == 3u);

      /* 程序数据部件与 fxc 原容器的 SHEX 部件逐字节相同。 */
      fxc_code = container_part(e->container, D3D12_SHEX_FOURCC,
                                &fxc_code_size);
      if (fxc_code == NULL)
         fxc_code = container_part(e->container, D3D12_SHDR_FOURCC,
                                   &fxc_code_size);
      synth_code = container_part(buf, D3D12_SHEX_FOURCC, &synth_code_size);
      if (synth_code == NULL)
         synth_code = container_part(buf, D3D12_SHDR_FOURCC, &synth_code_size);
      CHECK(fxc_code != NULL && synth_code != NULL);
      CHECK(fxc_code_size == synth_code_size);
      CHECK(memcmp(fxc_code, synth_code, fxc_code_size) == 0);

      /* 合成容器经识别认返回 DXBC，令牌流与语料相同。 */
      CHECK(d3d12_dxbc_program_read(buf, size, &prog) == NULL);
      CHECK(prog.bytecode == D3D12_DXBC_BYTECODE_DXBC);
      CHECK(prog.kind == e->kind);
      CHECK(prog.code_size == e->token_size);
      CHECK(memcmp(prog.token, e->token, e->token_size) == 0);

      /* 交翻译库的 DXBC 入口：解析成功，阶段与入口正确。 */
      rc = dxil_spv_parse_dxil_blob(buf, size, &blob);
      if (rc != DXIL_SPV_SUCCESS) {
         fprintf(stderr, "FAIL corpus %s: dxil_spv_parse_dxil_blob rc=%d\n",
                 e->name, (int)rc);
         fails++;
         continue;
      }
      CHECK(dxil_spv_parsed_blob_get_num_entry_points(blob, &entry_count) ==
            DXIL_SPV_SUCCESS);
      CHECK(entry_count == 1u);
      CHECK(dxil_spv_parsed_blob_get_entry_point_name(blob, 0, &entry_name) ==
            DXIL_SPV_SUCCESS);
      CHECK(entry_name != NULL && strcmp(entry_name, "main") == 0);
      stage = dxil_spv_parsed_blob_get_shader_stage(blob);
      CHECK(stage == kind_to_stage(e->kind));
      dxil_spv_parsed_blob_free(blob);
   }
   printf("corpus: %u containers synthesized, dxil_spv_parse_dxil_blob ok\n",
          (unsigned)D3D12_DXBC_CORPUS_COUNT);
}

/* ---- 2. 外壳阶段的 PSG1 与 NULL 摘要 ---------------------------------------- */

static void
case_patch_signature_container(void)
{
   const struct d3d12_dxbc_corpus_entry *e = &d3d12_dxbc_corpus[1]; /* vs_5_0 */
   unsigned char isg[64];
   unsigned char osg[64];
   unsigned char psg[D3D12_DXBC_SIGNATURE_MAX_SIZE];
   unsigned char buf[4096];
   struct d3d12_dxbc_signature_result sig;
   struct d3d12_dxbc_container_result cont;
   struct d3d12_dxbc_container_build build;
   struct d3d12_dxbc_sig_entry entries[4];
   struct d3d12_dxbc_signature_result read;
   const unsigned char *chunk;
   unsigned isg_size;
   unsigned osg_size;
   unsigned psg_size;
   unsigned chunk_size;
   unsigned count;

   /* 外壳阶段（种类 3）的 patch constant 部件：用 vs_5_0 的输出条目合成，
    * 容器只核对部件进得去、读得回。 */
   CHECK(d3d12_dxbc_signature_write(e->input_signature, e->input_count,
                                    D3D12_ISG1_FOURCC, e->kind, isg,
                                    sizeof(isg), &sig) == 0);
   isg_size = (unsigned)sig.size;
   CHECK(d3d12_dxbc_signature_write(e->output_signature, e->output_count,
                                    D3D12_OSG1_FOURCC, e->kind, osg,
                                    sizeof(osg), &sig) == 0);
   osg_size = (unsigned)sig.size;
   CHECK(d3d12_dxbc_signature_write(e->output_signature, e->output_count,
                                    D3D12_PSG1_FOURCC, 3u, psg, sizeof(psg),
                                    &sig) == 0);
   psg_size = (unsigned)sig.size;

   build.token = e->token;
   build.token_size = e->token_size;
   build.input_signature = isg;
   build.input_signature_size = isg_size;
   build.output_signature = osg;
   build.output_signature_size = osg_size;
   build.patch_signature = psg;
   build.patch_signature_size = psg_size;
   build.hash = NULL;
   CHECK(d3d12_dxbc_container_write(&build, buf, sizeof(buf), &cont) == 0);
   CHECK(cont.reason == NULL);
   CHECK(rd32(buf + 28) == 4u);
   CHECK(cont.size == 32u + 4u * 4u + isg_size + osg_size + psg_size + 8u +
                        e->token_size);

   /* hash 为 NULL：摘要 16 个 0。 */
   CHECK(memcmp(buf + 4, "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 16) == 0);

   /* PSG1 部件读回：条目与字段与输入相同。container_part 交的是部件数据
    * 的起点与数据字节数（部件头里的数据大小），部件头 8 字节在它之前。 */
   chunk = container_part(buf, D3D12_PSG1_FOURCC, &chunk_size);
   CHECK(chunk != NULL);
   CHECK(chunk_size == psg_size - 8u);
   memset(entries, 0, sizeof(entries));
   CHECK(d3d12_dxbc_signature_read(chunk - 8u, chunk_size + 8u, entries, 4u,
                                   &count, &read) == 0);
   CHECK(read.reason == NULL && count == e->output_count);
   CHECK(entries[0].system_value == 1u && entries[0].register_index == 0 &&
         strcmp(entries[0].name, "SV_Position") == 0);
   printf("patch signature: PSG1 in container, NULL hash zeros ok\n");
}

/* ---- 3. 合成容器的拒绝 ------------------------------------------------------ */

static void
case_container_rejects(void)
{
   const struct d3d12_dxbc_corpus_entry *e = &d3d12_dxbc_corpus[2]; /* ps_5_0 */
   unsigned char token[64];
   unsigned char sig_chunk[64];
   unsigned char buf[4096];
   struct d3d12_dxbc_container_result cont;
   struct d3d12_dxbc_container_build build;
   unsigned version;

   memcpy(token, e->token, e->token_size);
   memcpy(sig_chunk, "\x49\x53\x47\x31\x10\x00\x00\x00\x00\x00\x00\x00\x08\x00"
                     "\x00\x00",
          16);

   memset(&build, 0, sizeof(build));
   build.token = e->token;
   build.token_size = e->token_size;
   build.input_signature = sig_chunk;
   build.input_signature_size = 16u;
   build.output_signature = sig_chunk;
   build.output_signature_size = 16u;
   build.hash = ddi_hash;

   /* 令牌流为空、不足 8 字节、不是 4 的倍数、超过上限。 */
   {
      struct d3d12_dxbc_container_build bad = build;

      bad.token = NULL;
      CHECK(d3d12_dxbc_container_write(&bad, buf, sizeof(buf), &cont) != 0);
      CHECK(reason_has(cont.reason, "token stream is NULL"));

      bad = build;
      bad.token = token;
      bad.token_size = 4u;
      CHECK(d3d12_dxbc_container_write(&bad, buf, sizeof(buf), &cont) != 0);
      CHECK(reason_has(cont.reason, "smaller than the 8-byte"));

      bad.token_size = 10u;
      CHECK(d3d12_dxbc_container_write(&bad, buf, sizeof(buf), &cont) != 0);
      CHECK(reason_has(cont.reason, "not a multiple of 4"));

      bad.token_size = D3D12_DXBC_CONTAINER_TOKEN_MAX + 4u;
      CHECK(d3d12_dxbc_container_write(&bad, buf, sizeof(buf), &cont) != 0);
      CHECK(reason_has(cont.reason, "above the"));
   }

   /* 两组签名为空；部件字节数不足 16 或不是 4 的倍数。 */
   {
      struct d3d12_dxbc_container_build bad = build;

      bad.input_signature = NULL;
      CHECK(d3d12_dxbc_container_write(&bad, buf, sizeof(buf), &cont) != 0);
      CHECK(reason_has(cont.reason, "signature chunk is NULL"));

      bad = build;
      bad.input_signature_size = 8u;
      CHECK(d3d12_dxbc_container_write(&bad, buf, sizeof(buf), &cont) != 0);
      CHECK(reason_has(cont.reason, "input signature chunk is 8 bytes"));

      bad.input_signature_size = 16u;
      bad.output_signature_size = 10u;
      CHECK(d3d12_dxbc_container_write(&bad, buf, sizeof(buf), &cont) != 0);
      CHECK(reason_has(cont.reason, "output signature chunk is 10 bytes"));
   }

   /* PSG1：为空却有字节数、有指针却 0 字节、字节数不是 4 的倍数。 */
   {
      struct d3d12_dxbc_container_build bad = build;

      bad.patch_signature_size = 32u;
      CHECK(d3d12_dxbc_container_write(&bad, buf, sizeof(buf), &cont) != 0);
      CHECK(reason_has(cont.reason, "patch constant signature chunk is NULL"));

      bad.patch_signature = sig_chunk;
      bad.patch_signature_size = 0u;
      CHECK(d3d12_dxbc_container_write(&bad, buf, sizeof(buf), &cont) != 0);
      CHECK(reason_has(cont.reason, "patch constant signature chunk has 0"));

      bad.patch_signature_size = 18u;
      CHECK(d3d12_dxbc_container_write(&bad, buf, sizeof(buf), &cont) != 0);
      CHECK(reason_has(cont.reason, "patch constant signature chunk is 18"));
   }

   /* 种类 6 以上、主版本 3 与 6。 */
   version = rd32(e->token);
   wr32(token, (6u << 16) | (version & 0xffffu));
   {
      struct d3d12_dxbc_container_build bad = build;

      bad.token = token;
      CHECK(d3d12_dxbc_container_write(&bad, buf, sizeof(buf), &cont) != 0);
      CHECK(reason_has(cont.reason, "is outside 0 (pixel) to 5"));

      wr32(token, (version & 0xffff0000u) | 0x0060u); /* 主版本 6 */
      CHECK(d3d12_dxbc_container_write(&bad, buf, sizeof(buf), &cont) != 0);
      CHECK(reason_has(cont.reason, "is not 4 or 5"));

      wr32(token, (version & 0xffff0000u) | 0x0030u); /* 主版本 3 */
      CHECK(d3d12_dxbc_container_write(&bad, buf, sizeof(buf), &cont) != 0);
      CHECK(reason_has(cont.reason, "is not 4 or 5"));
   }

   /* in 与 result 为空指针：返回 -1，不写结果。 */
   CHECK(d3d12_dxbc_container_write(NULL, buf, sizeof(buf), &cont) != 0);
   CHECK(d3d12_dxbc_container_write(&build, buf, sizeof(buf), NULL) != 0);
   printf("container rejects: token, signature chunks, kind, major, capacity ok\n");
}

int
main(void)
{
   case_corpus_containers();
   case_patch_signature_container();
   case_container_rejects();
   if (fails != 0) {
      fprintf(stderr, "d3d12_dxbc_container_test: %d failures\n", fails);
      return 1;
   }
   printf("d3d12_dxbc_container_test: ok\n");
   return 0;
}
