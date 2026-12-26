/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 着色器缓存与管线库的键、头的纯函数单测（meson test，套件 d3d12，名称按被测
 * 模块的文档号；框架约定见模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_cache_rules.h（header-only，不链接实现文件），键的段与头的
 * 字段按模块文档 rk3588gpu-win/docs/d3d12/cache/ 的设计写。用例：
 *   1. 段的偏移与两段总长：编译期断言钉住写在文档里的数字。
 *   2. 同一组输入拼两次键：逐字节相同；按偏移读回每一段，与输入相同。
 *   3. 依次只改一项：ShaderCodeHash、码流字节数、根签名哈希、变体键的各个字段、
 *      管线状态的填充模式、构建串、dxil-spirv 版本号；每次键都不同。计算着色器
 *      （没有变体键，也没有填充模式）另记一个阶段值，与图形键不同。
 *   3b. 深度范围测试与深度写两位（偏移 35 的 0x40 与 0x20）：开发板实测的管线
 *      状态（深度范围测试打开、深度写关闭）写 0x40，深度写改为打开后写 0x60；
 *      DSVFormat 为 UNKNOWN 与只有深度写为真时都不写；线框、加宽与两位全真时
 *      为 0xe1；只差深度范围一位的两份键不等；计算键不带这两位。
 *   4. 写头再校验：通过；值后面还有载荷时同样通过。
 *   5. 改魔数、改格式版本、改键长、改键的最后一字节、只给头的一部分、只给固定
 *      段：各返回对应的原因码；魔数与版本同时不符时返回魔数那一项（第一处）；
 *      换成另一份键时报键不符。
 *   6. 根签名布局的哈希：同一份布局稳定；参数的种类、可见性、推常量起点与双字数、
 *      三组联合体字段各改一处，参数次序、范围表的六项、范围个数、静态采样器的
 *      三项与摘要的五项各改一处，哈希都不同；空布局记 0。
 *   7. 库头：写与校验，条目数读回；魔数、版本、构建串、dxil 版本、架构、GPU
 *      号、变体号、保留位、条目数各改一处，各返回对应的原因码；截断、空指针与
 *      超出上限的写各核对一遍。
 *   8. 编译器标识：构建串等于 PACKAGE_VERSION，版本号等于翻译库的三个宏。
 *   9. 原因码的英文名：13 个码各有一项非空、互不相同且不是最后处理的串的名字。
 *  10. 配对记录：带记录写头再读回，种类与掩码逐字节往返（偏移 1896 与 1900、
 *      小端）；不带记录的写法写种类 0；种类越界时头校验仍然通过、配对判定报
 *      BAD_RECORD；第 3 版的
 *      条目（版本字为 3）按版本不符拒绝；元数据值同样带记录往返。
 *  11. 两段配对的纯函数：接口取 d3d12_gfx_shader_compile_test 在真后端编出的
 *      gfx_vs_uv_vertexid 与 gfx_ps_uv_linear、gfx_ps_uv_noperspective 两对打印的
 *      实值（顶点段写 0x00000002 即 VAR1、像素段读 0x00000002、noperspective
 *      掩码 0x0 与 0x2，VAR1 两边 32 位）。同一次编译的一对相容；按缺省像素段
 *      固化的顶点段配 noperspective 像素段判 NOPERSPECTIVE（0x0 对 0x2），反过来
 *      同样；种类 DYNAMIC 与 NONE 的顶点段配同一像素段相容；把共用槽的顶点段位宽
 *      改成 16 判 SLOT_WIDTH（槽号 1 与 16/32），像素段按 16 位读时同样；另加一个
 *      只有顶点段写的 16 位槽与判定无关；两个共用槽都不符时报槽号小的；槽 31 在
 *      判定之内；没有片元段时相容；空参数返回 NO_INPUT；种类越界返回 BAD_RECORD；
 *      掩码与位宽两处都不符时先报 NOPERSPECTIVE。
 *  12. 哪些图形管线状态按段存取（d3d12_cache_pso_stages_cacheable）：五项（几何
 *      段、外壳与域段、流输出、视图实例化、深度范围测试补空片元段）各单独为真时
 *      回假，全假时回真；五项的 32 种组合里只有全假那一种回真。
 *
 * 输入说明：ShaderCodeHash 与码流长度取开发板实测的一份——驱动日志里一份计算
 * 着色器的 848 字节与 16 字节哈希 29a4312707fb6d52260225ae95006af0（哈希同
 * d3d12_shader_compile_test.c 的 board_hash；两项只作键的输入，不对应语料里的
 * 程序）。
 * 顶点变体键取 d3d12_element_layout_test.c 的翻译用例（三个输入，位置号 0、1、
 * 2，掩码 0x7、0x1、0x1，分量类型 FLOAT32）。根签名布局取 d3d12_root_signature_test.c
 * 的典型签名（1_2 版，四个根参数各一类、两个描述符范围、一个静态采样器、13 个
 * 双字）。设备标识的几个数取开发板实测的 GPU 号 0xa8670005（架构号在高 4 位，
 * 即 v10）。
 */
// 文档：D12-CACH-SHC、D12-CACH-PLIB

#include "d3d12_adapter.h"

#include "d3d12_arch.h"
#include "d3d12_cache_rules.h"
#include "d3d12_gfx_shader_key.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 段的偏移与总长：与头文件注释里的表逐项相同。根签名的段仍是一个 64 位哈希（布局
 * 的字段进哈希、不进键），因此键的总长与各段偏移不随哈希覆盖的字段变化。 */
_Static_assert(D3D12_CACHE_HASH_BYTES == 16u, "the hash is 16 bytes");
_Static_assert(D3D12_CACHE_KEY_OFF_HASH == 0u, "hash at offset 0");
_Static_assert(D3D12_CACHE_KEY_OFF_CODE_SIZE == 16u, "code size at 16");
_Static_assert(D3D12_CACHE_KEY_OFF_RSIG_HASH == 24u, "rsig hash at 24");
_Static_assert(D3D12_CACHE_KEY_OFF_STAGE == 32u, "stage at 32");
_Static_assert(D3D12_CACHE_KEY_OFF_POINT_TOPOLOGY == 33u, "point at 33");
_Static_assert(D3D12_CACHE_KEY_OFF_DUAL_SOURCE == 34u, "dual source at 34");
_Static_assert(D3D12_CACHE_KEY_OFF_WIREFRAME == 35u, "wireframe at 35");
_Static_assert(D3D12_CACHE_KEY_OFF_SAMPLE_COUNT == 36u, "samples at 36");
_Static_assert(D3D12_CACHE_KEY_OFF_INPUT_COUNT == 40u, "input count at 40");
_Static_assert(D3D12_CACHE_KEY_OFF_INPUT == 44u, "input table at 44");
_Static_assert(D3D12_CACHE_KEY_OFF_OUTPUT_COUNT == 940u, "output count at 940");
_Static_assert(D3D12_CACHE_KEY_OFF_OUTPUT == 944u, "output table at 944");
_Static_assert(D3D12_CACHE_KEY_OFF_BUILD_ID == 1840u, "build id at 1840");
_Static_assert(D3D12_CACHE_KEY_OFF_DXIL_VERSION == 1872u,
               "dxil-spirv version at 1872");
_Static_assert(D3D12_CACHE_KEY_BYTES == 1884u, "the key is 1884 bytes");

_Static_assert(D3D12_CACHE_HEADER_OFF_MAGIC == 0u, "magic at 0");
_Static_assert(D3D12_CACHE_HEADER_OFF_VERSION == 4u, "version at 4");
_Static_assert(D3D12_CACHE_HEADER_OFF_KEY_LENGTH == 8u, "key length at 8");
_Static_assert(D3D12_CACHE_HEADER_OFF_KEY == 12u, "key at 12");
_Static_assert(D3D12_CACHE_HEADER_OFF_PAIR_KIND == 1896u, "pair kind at 1896");
_Static_assert(D3D12_CACHE_HEADER_OFF_PAIR_NOPERSPECTIVE == 1900u,
               "pair noperspective mask at 1900");
_Static_assert(D3D12_CACHE_HEADER_BYTES == 1904u, "the header is 1904 bytes");
_Static_assert(D3D12_CACHE_METADATA_BYTES == 1912u,
               "the 0118 metadata is the header plus 8 bytes");
_Static_assert(D3D12_CACHE_PAIR_NONE == 0u && D3D12_CACHE_PAIR_VERTEX_DYNAMIC == 1u &&
                  D3D12_CACHE_PAIR_VERTEX_FIXED == 2u,
               "pairing kinds 0, 1, 2");
_Static_assert(D3D12_CACHE_PAIR_SLOTS == 32u, "32 general varying slots");

_Static_assert(D3D12_CACHE_LIBRARY_HEADER_OFF_ARCH == 52u, "arch at 52");
_Static_assert(D3D12_CACHE_LIBRARY_HEADER_OFF_GPU_ID == 56u, "gpu id at 56");
_Static_assert(D3D12_CACHE_LIBRARY_HEADER_OFF_VARIANT == 60u,
               "variant at 60");
_Static_assert(D3D12_CACHE_LIBRARY_HEADER_OFF_ENTRY_COUNT == 68u,
               "entry count at 68");
_Static_assert(D3D12_CACHE_LIBRARY_HEADER_BYTES == 72u, "the library header is 72");

_Static_assert(D3D12_CACHE_STAGE_NONE == 0xFFu, "no-variant stage is 0xFF");
_Static_assert(D3D12_CACHE_IO_ENTRY_BYTES == 28u, "one io entry is 28 bytes");
_Static_assert(D3D12_CACHE_IO_BYTES == 896u, "one io table is 896 bytes");
_Static_assert(D3D12_CACHE_HEADER_MAGIC == 0x314B3244u, "magic is D2K1");
_Static_assert(D3D12_CACHE_LIBRARY_MAGIC == 0x314C3244u, "library magic is D2L1");
/* 格式版本第 6 版：图形的两段键在偏移 35 加了深度范围测试与"深度范围测试且深度写
 * 打开"两位，第 5 版的条目里没有这两位的取值，不能与新请求比对，一律按版本拒绝。 */
_Static_assert(D3D12_CACHE_FORMAT_VERSION == 6u, "the entry format is version 6");
/* 库条目里只放键的完整副本、不放条目头：键不变，库头版本不随配对记录加一。第 3
 * 版：条目内容加了段组成，不能按段存取的图形管线状态只记段组成、不存段。第 4
 * 版：只含几何、细分或流输出三位的条目按段存并带链接块，段组成新增网格位 0x20，
 * 键的偏移 35 加了深度范围测试两位。第 5 版：视图实例化、补空片元段与网格三类
 * 也按段存，条目头加变体数与 64 位条目校验和，链接块扩成 112 字节（视图实例化段
 * 44 字节），阶段号 13、14 有效。 */
_Static_assert(D3D12_CACHE_LIBRARY_VERSION == 5u, "the library format is version 5");

/* 根参数种类与图形阶段的取值：SDK 头的原值，本头的分派常量与之一致。 */
_Static_assert((unsigned)D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE == 0u,
               "descriptor table is 0");
_Static_assert((unsigned)D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS == 1u,
               "32-bit constants is 1");
_Static_assert((unsigned)D3D12DDI_ROOT_PARAMETER_TYPE_CBV == 2u, "CBV is 2");
_Static_assert((unsigned)D3D12DDI_ROOT_PARAMETER_TYPE_SRV == 3u, "SRV is 3");
_Static_assert((unsigned)D3D12DDI_ROOT_PARAMETER_TYPE_UAV == 4u, "UAV is 4");
_Static_assert(D3D12_CACHE_RSIG_PARAMETER_TABLE ==
                  (unsigned)D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
               "the table dispatch value is the DDI's");
_Static_assert(D3D12_CACHE_RSIG_PARAMETER_CONSTANTS ==
                  (unsigned)D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
               "the constants dispatch value is the DDI's");
_Static_assert(D3D12_CACHE_RSIG_PARAMETER_CBV ==
                  (unsigned)D3D12DDI_ROOT_PARAMETER_TYPE_CBV,
               "the CBV dispatch value is the DDI's");
_Static_assert(D3D12_CACHE_RSIG_PARAMETER_SRV ==
                  (unsigned)D3D12DDI_ROOT_PARAMETER_TYPE_SRV,
               "the SRV dispatch value is the DDI's");
_Static_assert(D3D12_CACHE_RSIG_PARAMETER_UAV ==
                  (unsigned)D3D12DDI_ROOT_PARAMETER_TYPE_UAV,
               "the UAV dispatch value is the DDI's");
_Static_assert(D3D12_CACHE_RSIG_MAX_PARAMETERS == 64u, "at most 64 parameters");
_Static_assert(D3D12_GFX_SHADER_PIXEL == 0, "the pixel stage is 0");
_Static_assert(D3D12_GFX_SHADER_VERTEX == 1, "the vertex stage is 1");

/* 编译器标识里的版本号个数：翻译库的版本号就是这三个 32 位数，取值由生成头
 * d3d12_dxil_spirv_version.h 的 D3D12_DXIL_SPV_API_VERSION_* 宏给出（构建时从翻译库头
 * dxil_spirv_c.h 取出，升级子项目时随之变化，不写死数值）。 */
_Static_assert(D3D12_CACHE_DXIL_VERSION_WORDS == 3u, "three version words");

/* 开发板实测的一份 ShaderCodeHash。 */
static const uint8_t board_hash[D3D12_CACHE_HASH_BYTES] = {
   0x29, 0xa4, 0x31, 0x27, 0x07, 0xfb, 0x6d, 0x52,
   0x26, 0x02, 0x25, 0xae, 0x95, 0x00, 0x6a, 0xf0,
};

/* 开发板日志里同一份计算着色器的码流长度。 */
#define BOARD_CS_BYTES 848u

/* 开发板实测的 GPU 号原值 0xa8670005：架构号在高 4 位（0xa，即 v10）。0x000C0050
 * 是 D3D12DDI 接口版本，不是 GPU 号。 */
#define BOARD_GPU_ID 0xa8670005u
#define BOARD_ARCH 10u

static int fails;

#define CHECK(cond)                                                           \
   do {                                                                       \
      if (!(cond)) {                                                          \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                   \
         fails++;                                                             \
      }                                                                       \
   } while (0)

/* 典型根签名：与 d3d12_root_signature_test.c 的 args_typical 同一份（1_2 版，四个
 * 根参数各一类、两个描述符范围、一个静态采样器）。参数里的推常量起点与双字数按
 * d3d12_root_signature 的下发规则算出：[2] CBV 起点 0、双字 2，[3] UAV
 * 起点 2、双字 2，[1] 根常量起点 4、双字 8，[0] 描述符表起点 12、双字 1，合计 13
 * 个双字。范围表按参数的声明次序扁平排：参数 0 的两个范围是 SRV 8 个与 SAMPLER
 * 2 个（表内起点 0 与 8，描述符总数 10）。 */
static const struct d3d12_cache_rsig_range typical_ranges[2] = {
   { D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 8u, 0u, 0u,
     D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_NONE, 0u },
   { D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER, 2u, 0u, 0u,
     D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_NONE, 8u },
};

static const struct d3d12_cache_rsig_parameter typical_params[4] = {
   {
      .type = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
      .visibility = D3D12DDI_SHADER_VISIBILITY_ALL,
      .push_constant_offset = 12u,
      .dwords = 1u,
      .u.table = { 2u, 0u, 10u },
   },
   {
      .type = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
      .visibility = D3D12DDI_SHADER_VISIBILITY_PIXEL,
      .push_constant_offset = 4u,
      .dwords = 8u,
      .u.constants = { 0u, 0u, 8u },
   },
   {
      .type = D3D12DDI_ROOT_PARAMETER_TYPE_CBV,
      .visibility = D3D12DDI_SHADER_VISIBILITY_VERTEX,
      .push_constant_offset = 0u,
      .dwords = 2u,
      .u.descriptor = { 0u, 0u, D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE },
   },
   {
      .type = D3D12DDI_ROOT_PARAMETER_TYPE_UAV,
      .visibility = D3D12DDI_SHADER_VISIBILITY_ALL,
      .push_constant_offset = 2u,
      .dwords = 2u,
      .u.descriptor = { 1u, 0u,
                        D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_DATA_VOLATILE },
   },
};

static const struct d3d12_cache_rsig_sampler typical_samplers[1] = {
   { 0u, 0u, D3D12DDI_SHADER_VISIBILITY_ALL },
};

static struct d3d12_cache_rsig_layout
typical_rsig(void)
{
   struct d3d12_cache_rsig_layout layout;

   memset(&layout, 0, sizeof(layout));
   layout.version = 0x3u; /* D3D12_RSIG_VERSION_1_2 的原值 */
   layout.node_mask = 1u;
   layout.flags = 0x1u; /* D3D12DDI_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT */
   layout.num_static_samplers = 1u;
   layout.push_constant_dwords = 13u;
   layout.num_parameters = 4u;
   layout.parameters = typical_params;
   layout.num_ranges = 2u;
   layout.ranges = typical_ranges;
   layout.samplers = typical_samplers;
   return layout;
}

/* 顶点阶段的变体键：d3d12_element_layout_test.c 的翻译用例。 */
static void
make_vertex_key(struct d3d12_gfx_shader_key *key)
{
   memset(key, 0, sizeof(*key));
   d3d12_gfx_shader_key_init(key, D3D12_GFX_SHADER_VERTEX, false);
   key->input_count = 3u;
   key->input[0].reg = 0u;
   key->input[0].mask = 0x7u;
   key->input[1].reg = 1u;
   key->input[1].mask = 0x1u;
   key->input[2].reg = 2u;
   key->input[2].mask = 0x1u;
   for (unsigned i = 0; i < 3u; i++) {
      key->input[i].register_component_type = 3u; /* D3D10_SB_REGISTER_COMPONENT_FLOAT32 */
      key->input[i].location = i;
   }
   key->output_count = 1u;
   key->output[0].system_value = 1u; /* D3D10_SB_NAME_POSITION */
   key->output[0].mask = 0xFu;
   key->output[0].register_component_type = 3u;
}

/* 像素阶段的变体键：一个 SV_Target0 输出、双源混合与 4 倍采样。 */
static void
make_pixel_key(struct d3d12_gfx_shader_key *key)
{
   memset(key, 0, sizeof(*key));
   d3d12_gfx_shader_key_init(key, D3D12_GFX_SHADER_PIXEL, false);
   key->dual_source_blending = true;
   key->sample_count = 4u;
   key->input_count = 1u;
   key->input[0].system_value = 1u; /* D3D10_SB_NAME_POSITION */
   key->input[0].mask = 0xFu;
   key->input[0].register_component_type = 3u;
   key->output_count = 1u;
   key->output[0].mask = 0xFu;
   key->output[0].register_component_type = 3u;
}

/* 拼一份以顶点键为变体键的入参，再按用例替换一项。 */
static struct d3d12_cache_key_input
vertex_input(const struct d3d12_gfx_shader_key *gfx_key,
             uint64_t rsig_hash)
{
   struct d3d12_cache_key_input in;

   memset(&in, 0, sizeof(in));
   memcpy(in.shader_code_hash, board_hash, sizeof(in.shader_code_hash));
   in.bytecode_size = BOARD_CS_BYTES;
   in.root_signature_hash = rsig_hash;
   in.gfx_key = gfx_key;
   d3d12_cache_compiler_id_init(&in.compiler);
   return in;
}

/* 组 1：同一组输入拼两次键，并按偏移读回每一段。 */
static void
case_key_stable(void)
{
   struct d3d12_gfx_shader_key gfx;
   struct d3d12_cache_key_input in;
   struct d3d12_cache_key a, b;
   struct d3d12_cache_rsig_layout rsig = typical_rsig();
   uint64_t rsig_hash = d3d12_cache_rsig_hash(&rsig);

   make_vertex_key(&gfx);
   in = vertex_input(&gfx, rsig_hash);
   d3d12_cache_key_make(&a, &in);
   d3d12_cache_key_make(&b, &in);

   CHECK(d3d12_cache_key_equal(&a, &b));
   CHECK(memcmp(a.bytes, b.bytes, D3D12_CACHE_KEY_BYTES) == 0);

   /* 每一段按文档里的偏移读回。 */
   CHECK(memcmp(a.bytes + D3D12_CACHE_KEY_OFF_HASH, board_hash,
                sizeof(board_hash)) == 0);
   CHECK(d3d12_cache_read_u64(a.bytes + D3D12_CACHE_KEY_OFF_CODE_SIZE) ==
         BOARD_CS_BYTES);
   CHECK(d3d12_cache_read_u64(a.bytes + D3D12_CACHE_KEY_OFF_RSIG_HASH) ==
         rsig_hash);
   CHECK(a.bytes[D3D12_CACHE_KEY_OFF_STAGE] == D3D12_GFX_SHADER_VERTEX);
   CHECK(a.bytes[D3D12_CACHE_KEY_OFF_POINT_TOPOLOGY] == 0u);
   CHECK(a.bytes[D3D12_CACHE_KEY_OFF_DUAL_SOURCE] == 0u);
   CHECK(a.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 0u);
   CHECK(d3d12_cache_read_u32(a.bytes + D3D12_CACHE_KEY_OFF_SAMPLE_COUNT) == 0u);
   CHECK(d3d12_cache_read_u32(a.bytes + D3D12_CACHE_KEY_OFF_INPUT_COUNT) == 3u);
   CHECK(d3d12_cache_read_u32(a.bytes + D3D12_CACHE_KEY_OFF_INPUT + 8) == 0x7u);
   CHECK(d3d12_cache_read_u32(a.bytes + D3D12_CACHE_KEY_OFF_OUTPUT_COUNT) == 1u);
   CHECK(d3d12_cache_read_u32(a.bytes + D3D12_CACHE_KEY_OFF_OUTPUT) == 1u);
   CHECK(memcmp(a.bytes + D3D12_CACHE_KEY_OFF_BUILD_ID, PACKAGE_VERSION,
                strlen(PACKAGE_VERSION)) == 0);
   CHECK(d3d12_cache_read_u32(a.bytes + D3D12_CACHE_KEY_OFF_DXIL_VERSION) ==
         D3D12_DXIL_SPV_API_VERSION_MAJOR);
   CHECK(d3d12_cache_read_u32(a.bytes + D3D12_CACHE_KEY_OFF_DXIL_VERSION + 4) ==
         D3D12_DXIL_SPV_API_VERSION_MINOR);
   CHECK(d3d12_cache_read_u32(a.bytes + D3D12_CACHE_KEY_OFF_DXIL_VERSION + 8) ==
         D3D12_DXIL_SPV_API_VERSION_PATCH);

   /* 像素键同样稳定，且与顶点键不同。 */
   make_pixel_key(&gfx);
   in = vertex_input(&gfx, rsig_hash);
   d3d12_cache_key_make(&b, &in);
   d3d12_cache_key_make(&a, &in);
   CHECK(d3d12_cache_key_equal(&a, &b));
   CHECK(a.bytes[D3D12_CACHE_KEY_OFF_STAGE] == D3D12_GFX_SHADER_PIXEL);
   CHECK(a.bytes[D3D12_CACHE_KEY_OFF_DUAL_SOURCE] == 1u);
   CHECK(d3d12_cache_read_u32(a.bytes + D3D12_CACHE_KEY_OFF_SAMPLE_COUNT) == 4u);
}

/* 组 2：依次只改一项，键都不同。返回改后的键，逐项与基准比对。 */
static void
case_key_parts(void)
{
   struct d3d12_gfx_shader_key gfx, base_gfx;
   struct d3d12_cache_key_input in, base_in;
   struct d3d12_cache_key base, key, pixel_base;
   struct d3d12_cache_rsig_layout rsig = typical_rsig();
   uint64_t rsig_hash = d3d12_cache_rsig_hash(&rsig);

   make_vertex_key(&base_gfx);
   base_in = vertex_input(&base_gfx, rsig_hash);
   d3d12_cache_key_make(&base, &base_in);

   /* ShaderCodeHash 的最后一个字节。 */
   in = base_in;
   in.shader_code_hash[D3D12_CACHE_HASH_BYTES - 1] ^= 0x01u;
   d3d12_cache_key_make(&key, &in);
   CHECK(!d3d12_cache_key_equal(&base, &key));

   /* 码流字节数。 */
   in = base_in;
   in.bytecode_size = BOARD_CS_BYTES + 1u;
   d3d12_cache_key_make(&key, &in);
   CHECK(!d3d12_cache_key_equal(&base, &key));

   /* 根签名布局的哈希。 */
   in = base_in;
   in.root_signature_hash ^= 1ull;
   d3d12_cache_key_make(&key, &in);
   CHECK(!d3d12_cache_key_equal(&base, &key));

   /* 变体键的每个字段。 */
   gfx = base_gfx;
   gfx.stage = D3D12_GFX_SHADER_PIXEL;
   in = base_in;
   in.gfx_key = &gfx;
   d3d12_cache_key_make(&key, &in);
   CHECK(!d3d12_cache_key_equal(&base, &key));

   gfx = base_gfx;
   gfx.point_topology = true;
   in.gfx_key = &gfx;
   d3d12_cache_key_make(&key, &in);
   CHECK(!d3d12_cache_key_equal(&base, &key));

   gfx = base_gfx;
   gfx.dual_source_blending = true;
   d3d12_cache_key_make(&key, &in);
   CHECK(!d3d12_cache_key_equal(&base, &key));

   /* 填充模式：线框与实心的键不同，字节在偏移 35。顶点段与像素段都带这一位
    * （两段一起链接编出，同一条管线状态的两份键按同一组状态比对）。 */
   in = base_in;
   in.wireframe = true;
   d3d12_cache_key_make(&key, &in);
   CHECK(!d3d12_cache_key_equal(&base, &key));
   CHECK(key.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 1u);

   /* 像素段同样带这一位，另用一份像素基准，不改上面的顶点基准 base（后面几段
    * 仍按顶点键比对）。 */
   make_pixel_key(&gfx);
   in = vertex_input(&gfx, rsig_hash);
   d3d12_cache_key_make(&pixel_base, &in);
   CHECK(pixel_base.bytes[D3D12_CACHE_KEY_OFF_STAGE] == D3D12_GFX_SHADER_PIXEL);
   CHECK(pixel_base.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 0u);
   in.wireframe = true;
   d3d12_cache_key_make(&key, &in);
   CHECK(!d3d12_cache_key_equal(&pixel_base, &key));
   CHECK(key.bytes[D3D12_CACHE_KEY_OFF_STAGE] == D3D12_GFX_SHADER_PIXEL);
   CHECK(key.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 1u);

   /* 计算着色器没有填充模式一项，wireframe 为真也写成 0。 */
   in = vertex_input(&base_gfx, rsig_hash);
   in.gfx_key = NULL;
   in.wireframe = true;
   d3d12_cache_key_make(&key, &in);
   CHECK(key.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 0u);

   /* 覆盖掩码加宽：同一组输入下翻转这一位，键不同，多出的位在偏移 35 的高位。
    * 不加宽时这一字节仍是填充模式的原值（上面两条已核 0 与 1），键长与各段偏移
    * 不因这一位改变。 */
   in = vertex_input(&base_gfx, rsig_hash);
   in.widen_coverage = true;
   d3d12_cache_key_make(&key, &in);
   CHECK(!d3d12_cache_key_equal(&base, &key));
   CHECK(key.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] ==
         (uint8_t)D3D12_CACHE_KEY_FLAG_WIDEN_COVERAGE);
   /* 线框与加宽同用：低位是填充模式，高位是加宽。 */
   in.wireframe = true;
   d3d12_cache_key_make(&key, &in);
   CHECK(key.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] ==
         (uint8_t)(1u | D3D12_CACHE_KEY_FLAG_WIDEN_COVERAGE));
   CHECK(D3D12_CACHE_KEY_BYTES == 1884u);
   CHECK(D3D12_CACHE_KEY_OFF_WIREFRAME == 35u);
   CHECK(D3D12_CACHE_KEY_OFF_SAMPLE_COUNT == 36u);

   /* 变体键的比较也带上这一位：两份键只差加宽一位时不等。 */
   {
      struct d3d12_gfx_shader_key a, b;

      make_pixel_key(&a);
      b = a;
      b.widen_coverage = true;
      CHECK(!d3d12_gfx_shader_key_equal(&a, &b));
      b.widen_coverage = false;
      CHECK(d3d12_gfx_shader_key_equal(&a, &b));
   }

   /* 后面几段仍按顶点键比对。 */
   gfx = base_gfx;
   in = base_in;
   in.gfx_key = &gfx;

   gfx = base_gfx;
   gfx.sample_count = 2u;
   d3d12_cache_key_make(&key, &in);
   CHECK(!d3d12_cache_key_equal(&base, &key));

   gfx = base_gfx;
   gfx.input_count = 2u;
   d3d12_cache_key_make(&key, &in);
   CHECK(!d3d12_cache_key_equal(&base, &key));

   gfx = base_gfx;
   gfx.input[0].mask = 0x3u;
   d3d12_cache_key_make(&key, &in);
   CHECK(!d3d12_cache_key_equal(&base, &key));

   gfx = base_gfx;
   gfx.input[1].min_precision = 1u;
   d3d12_cache_key_make(&key, &in);
   CHECK(!d3d12_cache_key_equal(&base, &key));

   gfx = base_gfx;
   gfx.output[0].location = 1u;
   d3d12_cache_key_make(&key, &in);
   CHECK(!d3d12_cache_key_equal(&base, &key));

   gfx = base_gfx;
   gfx.output_count = 0u;
   d3d12_cache_key_make(&key, &in);
   CHECK(!d3d12_cache_key_equal(&base, &key));

   /* 计算着色器：没有变体键，阶段记 0xFF。 */
   in = base_in;
   in.gfx_key = NULL;
   d3d12_cache_key_make(&key, &in);
   CHECK(!d3d12_cache_key_equal(&base, &key));
   CHECK(key.bytes[D3D12_CACHE_KEY_OFF_STAGE] == D3D12_CACHE_STAGE_NONE);

   /* 构建串。 */
   in = base_in;
   in.compiler.build_id[5] = '9';
   d3d12_cache_key_make(&key, &in);
   CHECK(!d3d12_cache_key_equal(&base, &key));

   /* dxil-spirv 的修订号。 */
   in = base_in;
   in.compiler.dxil_spirv_version[2] = D3D12_DXIL_SPV_API_VERSION_PATCH + 1u;
   d3d12_cache_key_make(&key, &in);
   CHECK(!d3d12_cache_key_equal(&base, &key));

   /* 空入参：全 0 的键，与任何真实键都不同。 */
   d3d12_cache_key_make(&key, NULL);
   CHECK(!d3d12_cache_key_equal(&base, &key));
   CHECK(key.bytes[D3D12_CACHE_KEY_OFF_STAGE] == 0u);
}

/* 组 3b：深度范围测试与深度写两位（偏移 35 的 0x40 与 0x20）。输入取开发板实测
 * 的管线状态（rk3588gpu-win/docs/d3d12/advanced/depth-bounds/testing.md 的 depth test=1、
 * write=0、compare=7、bounds=1，深度模板视图 Z32_FLOAT、单采样）：深度范围测试
 * 打开、深度写关闭时写 0x40；深度写改为打开时多出 0x20。两位由建管线时算出的
 * 两个布尔交给拼键函数，第二位只在第一位为真时才写。 */
static void
case_depth_bounds_flags(void)
{
   struct d3d12_gfx_shader_key gfx;
   struct d3d12_cache_key_input in;
   struct d3d12_cache_key bounds, write_only, without, key;

   make_pixel_key(&gfx);
   in = vertex_input(&gfx, 0u);

   /* 开发板实测：深度范围测试打开、深度写关闭。 */
   in.depth_bounds = true;
   in.depth_bounds_depth_write = false;
   d3d12_cache_key_make(&bounds, &in);
   CHECK(bounds.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] ==
         (uint8_t)D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS);
   CHECK(D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS == 0x40u);
   CHECK(D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS_WRITE == 0x20u);

   /* 同一组输入改深度写为打开：多出 0x20。 */
   in.depth_bounds_depth_write = true;
   d3d12_cache_key_make(&key, &in);
   CHECK(key.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] ==
         (uint8_t)(D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS |
                   D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS_WRITE));

   /* 两份键只差深度范围测试这一位（深度写都关闭）：不相等。 */
   in.depth_bounds = false;
   in.depth_bounds_depth_write = false;
   d3d12_cache_key_make(&without, &in);
   CHECK(!d3d12_cache_key_equal(&bounds, &without));

   /* DSVFormat 为 UNKNOWN（SDK 的"未定"取值）时深度范围测试为假：两位都不写。 */
   CHECK(without.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 0u);

   /* 只有深度写为真（没有深度范围测试）：0x20 只在 0x40 置位时出现，键里写 0。 */
   in.depth_bounds = false;
   in.depth_bounds_depth_write = true;
   d3d12_cache_key_make(&write_only, &in);
   CHECK(write_only.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 0u);

   /* 线框、加宽与深度范围测试两位全真：0x01 | 0x80 | 0x40 | 0x20 = 0xe1。 */
   in = vertex_input(&gfx, 0u);
   in.wireframe = true;
   in.widen_coverage = true;
   in.depth_bounds = true;
   in.depth_bounds_depth_write = true;
   d3d12_cache_key_make(&key, &in);
   CHECK(key.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 0xe1u);

   /* 计算着色器的键没有这两位：gfx_key 为空时两位为真也写 0。 */
   in = vertex_input(&gfx, 0u);
   in.gfx_key = NULL;
   in.wireframe = true;
   in.depth_bounds = true;
   in.depth_bounds_depth_write = true;
   d3d12_cache_key_make(&key, &in);
   CHECK(key.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 0u);
}

/* 组 3：小端与定宽的读写。 */
static void
case_little_endian(void)
{
   uint8_t buf[8];
   struct d3d12_cache_key key;

   memset(buf, 0xAA, sizeof(buf));
   d3d12_cache_write_u32(buf, 0x12345678u);
   CHECK(buf[0] == 0x78u && buf[1] == 0x56u && buf[2] == 0x34u &&
         buf[3] == 0x12u);
   CHECK(d3d12_cache_read_u32(buf) == 0x12345678u);

   d3d12_cache_write_u64(buf, 0x0123456789abcdefull);
   CHECK(buf[0] == 0xefu && buf[1] == 0xcdu && buf[2] == 0xabu &&
         buf[3] == 0x89u && buf[4] == 0x67u && buf[5] == 0x45u &&
         buf[6] == 0x23u && buf[7] == 0x01u);
   CHECK(d3d12_cache_read_u64(buf) == 0x0123456789abcdefull);

   /* 64 位长度按两个字写：0x100000000 写成后 4 字节为 1。 */
   d3d12_cache_write_u64(buf, 0x0000000100000000ull);
   CHECK(d3d12_cache_read_u32(buf) == 0u);
   CHECK(d3d12_cache_read_u32(buf + 4) == 1u);

   /* 键里没有随主机对齐的填充：先填 0xFF 再拼空入参，整份键全 0。 */
   memset(&key, 0xFF, sizeof(key));
   d3d12_cache_key_make(&key, NULL);
   CHECK(key.bytes[0] == 0u);
   CHECK(key.bytes[D3D12_CACHE_KEY_BYTES - 1u] == 0u);
}

/* 组 4：写头、校验，值后面还有载荷。 */
static void
case_header_accept(void)
{
   struct d3d12_gfx_shader_key gfx;
   struct d3d12_cache_key_input in;
   struct d3d12_cache_key key;
   struct d3d12_cache_rsig_layout rsig = typical_rsig();
   uint8_t value[D3D12_CACHE_HEADER_BYTES + 64];

   make_vertex_key(&gfx);
   in = vertex_input(&gfx, d3d12_cache_rsig_hash(&rsig));
   d3d12_cache_key_make(&key, &in);

   memset(value, 0xCD, sizeof(value));
   CHECK(d3d12_cache_header_write(value, sizeof(value), &key) ==
         D3D12_CACHE_HEADER_BYTES);
   CHECK(d3d12_cache_read_u32(value + D3D12_CACHE_HEADER_OFF_MAGIC) ==
         D3D12_CACHE_HEADER_MAGIC);
   CHECK(d3d12_cache_read_u32(value + D3D12_CACHE_HEADER_OFF_VERSION) ==
         D3D12_CACHE_FORMAT_VERSION);
   CHECK(d3d12_cache_read_u32(value + D3D12_CACHE_HEADER_OFF_KEY_LENGTH) ==
         D3D12_CACHE_KEY_BYTES);
   CHECK(memcmp(value + D3D12_CACHE_HEADER_OFF_KEY, key.bytes,
                D3D12_CACHE_KEY_BYTES) == 0);
   CHECK(value[D3D12_CACHE_HEADER_BYTES] == 0xCDu); /* 载荷没被写 */

   CHECK(d3d12_cache_header_check(value, D3D12_CACHE_HEADER_BYTES, &key) ==
         D3D12_CACHE_CHECK_OK);
   CHECK(d3d12_cache_header_check(value, sizeof(value), &key) ==
         D3D12_CACHE_CHECK_OK);
}

/* 组 5：头与键的各处不符，返回第一处的原因码。 */
static void
case_header_reject(void)
{
   struct d3d12_gfx_shader_key gfx;
   struct d3d12_cache_key_input in;
   struct d3d12_cache_key key, other;
   struct d3d12_cache_rsig_layout rsig = typical_rsig();
   uint8_t value[D3D12_CACHE_HEADER_BYTES];
   uint8_t half[D3D12_CACHE_HEADER_BYTES];

   make_vertex_key(&gfx);
   in = vertex_input(&gfx, d3d12_cache_rsig_hash(&rsig));
   d3d12_cache_key_make(&key, &in);
   CHECK(d3d12_cache_header_write(value, sizeof(value), &key) ==
         D3D12_CACHE_HEADER_BYTES);
   memcpy(half, value, sizeof(half));

   d3d12_cache_write_u32(value + D3D12_CACHE_HEADER_OFF_MAGIC, 0u);
   CHECK(d3d12_cache_header_check(value, sizeof(value), &key) ==
         D3D12_CACHE_CHECK_BAD_MAGIC);

   /* 魔数与版本同时不符：第一处是魔数。 */
   d3d12_cache_write_u32(value + D3D12_CACHE_HEADER_OFF_VERSION,
                         D3D12_CACHE_FORMAT_VERSION + 1u);
   CHECK(d3d12_cache_header_check(value, sizeof(value), &key) ==
         D3D12_CACHE_CHECK_BAD_MAGIC);

   memcpy(value, half, sizeof(value));
   d3d12_cache_write_u32(value + D3D12_CACHE_HEADER_OFF_VERSION,
                         D3D12_CACHE_FORMAT_VERSION + 1u);
   CHECK(d3d12_cache_header_check(value, sizeof(value), &key) ==
         D3D12_CACHE_CHECK_BAD_VERSION);

   memcpy(value, half, sizeof(value));
   d3d12_cache_write_u32(value + D3D12_CACHE_HEADER_OFF_KEY_LENGTH,
                         D3D12_CACHE_KEY_BYTES - 4u);
   CHECK(d3d12_cache_header_check(value, sizeof(value), &key) ==
         D3D12_CACHE_CHECK_BAD_KEY_LENGTH);

   memcpy(value, half, sizeof(value));
   value[D3D12_CACHE_HEADER_OFF_PAIR_KIND - 1] ^= 0x01u; /* 键的最后一字节 */
   CHECK(d3d12_cache_header_check(value, sizeof(value), &key) ==
         D3D12_CACHE_CHECK_KEY_MISMATCH);

   /* 只给头的一部分：键的副本被截断。 */
   CHECK(d3d12_cache_header_check(half, D3D12_CACHE_HEADER_BYTES / 2u, &key) ==
         D3D12_CACHE_CHECK_SHORT_KEY);
   CHECK(d3d12_cache_header_check(half, D3D12_CACHE_HEADER_BYTES - 12u, &key) ==
         D3D12_CACHE_CHECK_SHORT_KEY);
   CHECK(d3d12_cache_header_check(half, D3D12_CACHE_HEADER_BYTES - 8u, &key) ==
         D3D12_CACHE_CHECK_SHORT_KEY);

   /* 只给固定段：固定段满时缺键的副本，再短就连固定段都不满。 */
   CHECK(d3d12_cache_header_check(half, 12u, &key) ==
         D3D12_CACHE_CHECK_SHORT_KEY);
   CHECK(d3d12_cache_header_check(half, 8u, &key) ==
         D3D12_CACHE_CHECK_SHORT_HEADER);
   CHECK(d3d12_cache_header_check(half, 4u, &key) ==
         D3D12_CACHE_CHECK_SHORT_HEADER);
   CHECK(d3d12_cache_header_check(half, 0u, &key) ==
         D3D12_CACHE_CHECK_SHORT_HEADER);

   /* 另一份键（同一份变体键、换了 ShaderCodeHash）报键不符。 */
   in.shader_code_hash[0] ^= 0x01u;
   d3d12_cache_key_make(&other, &in);
   CHECK(d3d12_cache_header_check(half, sizeof(half), &other) ==
         D3D12_CACHE_CHECK_KEY_MISMATCH);

   /* 空指针与写不下。 */
   CHECK(d3d12_cache_header_check(NULL, sizeof(half), &key) ==
         D3D12_CACHE_CHECK_NO_DATA);
   CHECK(d3d12_cache_header_check(half, sizeof(half), NULL) ==
         D3D12_CACHE_CHECK_NO_KEY);
   CHECK(d3d12_cache_header_write(NULL, sizeof(half), &key) == 0u);
   CHECK(d3d12_cache_header_write(half, D3D12_CACHE_HEADER_BYTES - 1u, &key) ==
         0u);
   CHECK(d3d12_cache_header_write(half, sizeof(half), NULL) == 0u);
}

/* 组 6：根签名布局的哈希。基准是典型根签名；下面每一项只改一处，哈希都必须
 * 不同（参数的种类、可见性、推常量起点与双字数、三组联合体字段，范围表的六项，
 * 静态采样器的三项，摘要的七项，以及参数的次序）。 */
static void
case_rsig_hash(void)
{
   struct d3d12_cache_rsig_layout layout = typical_rsig();
   struct d3d12_cache_rsig_parameter params[4];
   struct d3d12_cache_rsig_range ranges[2];
   struct d3d12_cache_rsig_sampler samplers[1];
   uint64_t h, again;

   h = d3d12_cache_rsig_hash(&layout);
   again = d3d12_cache_rsig_hash(&layout);
   CHECK(h == again);
   CHECK(h != 0ull);

   /* 改参数的次序：同样四个参数，CBV 与 UAV 互换。 */
   memcpy(params, typical_params, sizeof(params));
   params[2] = typical_params[3];
   params[3] = typical_params[2];
   layout.parameters = params;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   layout.parameters = typical_params;

   /* 描述符表参数的三项。 */
   memcpy(params, typical_params, sizeof(params));
   layout.parameters = params;
   params[0].u.table.num_ranges = 1u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   memcpy(params, typical_params, sizeof(params));
   params[0].u.table.first_range = 1u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   memcpy(params, typical_params, sizeof(params));
   params[0].u.table.num_descriptors = 9u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);

   /* 根常量参数的三项。 */
   memcpy(params, typical_params, sizeof(params));
   params[1].u.constants.shader_register = 1u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   memcpy(params, typical_params, sizeof(params));
   params[1].u.constants.register_space = 1u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   memcpy(params, typical_params, sizeof(params));
   params[1].u.constants.num_32bit_values = 4u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);

   /* 根描述符参数的三项（用 UAV 那一个）。 */
   memcpy(params, typical_params, sizeof(params));
   params[3].u.descriptor.shader_register = 2u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   memcpy(params, typical_params, sizeof(params));
   params[3].u.descriptor.register_space = 1u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   memcpy(params, typical_params, sizeof(params));
   params[3].u.descriptor.flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);

   /* 参数的种类、可见性、推常量起点与双字数。 */
   memcpy(params, typical_params, sizeof(params));
   params[0].type = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   memcpy(params, typical_params, sizeof(params));
   params[0].visibility = D3D12DDI_SHADER_VISIBILITY_PIXEL;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   memcpy(params, typical_params, sizeof(params));
   params[0].push_constant_offset = 11u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   memcpy(params, typical_params, sizeof(params));
   params[0].dwords = 2u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   layout.parameters = typical_params;

   /* 范围表的六项。 */
   memcpy(ranges, typical_ranges, sizeof(ranges));
   layout.ranges = ranges;
   ranges[0].type = D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   memcpy(ranges, typical_ranges, sizeof(ranges));
   ranges[0].num_descriptors = 4u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   memcpy(ranges, typical_ranges, sizeof(ranges));
   ranges[0].base_shader_register = 2u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   memcpy(ranges, typical_ranges, sizeof(ranges));
   ranges[1].register_space = 1u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   memcpy(ranges, typical_ranges, sizeof(ranges));
   ranges[1].flags = D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_DATA_VOLATILE;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   memcpy(ranges, typical_ranges, sizeof(ranges));
   ranges[1].table_offset = 9u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   layout.ranges = typical_ranges;

   /* 范围个数与静态采样器个数。 */
   layout.num_ranges = 1u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   layout.num_ranges = 2u;

   /* 静态采样器的三项。 */
   memcpy(samplers, typical_samplers, sizeof(samplers));
   layout.samplers = samplers;
   samplers[0].shader_register = 1u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   memcpy(samplers, typical_samplers, sizeof(samplers));
   samplers[0].register_space = 1u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   memcpy(samplers, typical_samplers, sizeof(samplers));
   samplers[0].visibility = D3D12DDI_SHADER_VISIBILITY_PIXEL;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   layout.samplers = typical_samplers;

   /* 摘要的其余五项。 */
   layout.version = 0x2u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   layout.version = 0x3u;
   layout.node_mask = 0u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   layout.node_mask = 1u;
   layout.flags = 0u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   layout.flags = 0x1u;
   layout.num_static_samplers = 0u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   layout.num_static_samplers = 1u;
   layout.push_constant_dwords = 12u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   layout.push_constant_dwords = 13u;
   layout.num_parameters = 3u;
   CHECK(d3d12_cache_rsig_hash(&layout) != h);
   layout.num_parameters = 4u;

   /* 空布局记 0。 */
   CHECK(d3d12_cache_rsig_hash(NULL) == 0ull);
}

/* 组 7：管线库的头。 */
static void
case_library_header(void)
{
   struct d3d12_cache_compiler_id compiler;
   struct d3d12_cache_device_id device;
   struct d3d12_cache_library_header out;
   uint8_t value[D3D12_CACHE_LIBRARY_HEADER_BYTES];
   uint8_t base[D3D12_CACHE_LIBRARY_HEADER_BYTES];

   d3d12_cache_compiler_id_init(&compiler);
   memset(&device, 0, sizeof(device));
   /* 架构号与 GPU 号相符：开发板的 0xa8670005 高 4 位是 0xa，即 v10。 */
   CHECK(d3d12_arch_from_gpu_id(BOARD_GPU_ID) == BOARD_ARCH);
   device.arch = BOARD_ARCH;
   device.gpu_id = BOARD_GPU_ID;
   device.variant = 0u;

   memset(value, 0xAB, sizeof(value));
   CHECK(d3d12_cache_library_header_write(value, sizeof(value), &compiler,
                                          &device, 2u) ==
         D3D12_CACHE_LIBRARY_HEADER_BYTES);
   CHECK(d3d12_cache_read_u32(value + D3D12_CACHE_LIBRARY_HEADER_OFF_MAGIC) ==
         D3D12_CACHE_LIBRARY_MAGIC);
   CHECK(d3d12_cache_read_u32(value + D3D12_CACHE_LIBRARY_HEADER_OFF_ARCH) ==
         BOARD_ARCH);
   CHECK(d3d12_cache_read_u32(value + D3D12_CACHE_LIBRARY_HEADER_OFF_GPU_ID) ==
         BOARD_GPU_ID);
   CHECK(d3d12_cache_read_u32(
            value + D3D12_CACHE_LIBRARY_HEADER_OFF_ENTRY_COUNT) == 2u);

   memset(&out, 0xFF, sizeof(out));
   CHECK(d3d12_cache_library_header_check(value, sizeof(value), &compiler,
                                         &device, &out) ==
         D3D12_CACHE_CHECK_OK);
   CHECK(out.entry_count == 2u);
   CHECK(d3d12_cache_library_header_check(value, sizeof(value), &compiler,
                                         &device, NULL) ==
         D3D12_CACHE_CHECK_OK);
   memcpy(base, value, sizeof(base));

   /* 魔数与版本。 */
   d3d12_cache_write_u32(value + D3D12_CACHE_LIBRARY_HEADER_OFF_MAGIC, 0u);
   CHECK(d3d12_cache_library_header_check(value, sizeof(value), &compiler,
                                         &device, NULL) ==
         D3D12_CACHE_CHECK_BAD_MAGIC);
   memcpy(value, base, sizeof(value));
   d3d12_cache_write_u32(value + D3D12_CACHE_LIBRARY_HEADER_OFF_VERSION,
                         D3D12_CACHE_LIBRARY_VERSION + 1u);
   CHECK(d3d12_cache_library_header_check(value, sizeof(value), &compiler,
                                         &device, NULL) ==
         D3D12_CACHE_CHECK_BAD_VERSION);

   /* 编译器标识：构建串与 dxil 版本各一处。 */
   memcpy(value, base, sizeof(value));
   value[D3D12_CACHE_LIBRARY_HEADER_OFF_BUILD_ID] = '0';
   CHECK(d3d12_cache_library_header_check(value, sizeof(value), &compiler,
                                         &device, NULL) ==
         D3D12_CACHE_CHECK_BAD_COMPILER);
   memcpy(value, base, sizeof(value));
   d3d12_cache_write_u32(value + D3D12_CACHE_LIBRARY_HEADER_OFF_DXIL_VERSION + 4,
                         D3D12_DXIL_SPV_API_VERSION_MINOR + 1u);
   CHECK(d3d12_cache_library_header_check(value, sizeof(value), &compiler,
                                         &device, NULL) ==
         D3D12_CACHE_CHECK_BAD_COMPILER);

   /* 设备标识：架构、GPU 号、变体号与保留位各一处。 */
   memcpy(value, base, sizeof(value));
   d3d12_cache_write_u32(value + D3D12_CACHE_LIBRARY_HEADER_OFF_ARCH,
                         BOARD_ARCH + 2u);
   CHECK(d3d12_cache_library_header_check(value, sizeof(value), &compiler,
                                         &device, NULL) ==
         D3D12_CACHE_CHECK_BAD_DEVICE);
   memcpy(value, base, sizeof(value));
   d3d12_cache_write_u32(value + D3D12_CACHE_LIBRARY_HEADER_OFF_GPU_ID,
                         BOARD_GPU_ID + 1u);
   CHECK(d3d12_cache_library_header_check(value, sizeof(value), &compiler,
                                         &device, NULL) ==
         D3D12_CACHE_CHECK_BAD_DEVICE);
   memcpy(value, base, sizeof(value));
   d3d12_cache_write_u32(value + D3D12_CACHE_LIBRARY_HEADER_OFF_VARIANT, 1u);
   CHECK(d3d12_cache_library_header_check(value, sizeof(value), &compiler,
                                         &device, NULL) ==
         D3D12_CACHE_CHECK_BAD_DEVICE);
   memcpy(value, base, sizeof(value));
   d3d12_cache_write_u32(value + D3D12_CACHE_LIBRARY_HEADER_OFF_RESERVED, 1u);
   CHECK(d3d12_cache_library_header_check(value, sizeof(value), &compiler,
                                         &device, NULL) ==
         D3D12_CACHE_CHECK_BAD_DEVICE);

   /* 条目数超过上限。 */
   memcpy(value, base, sizeof(value));
   d3d12_cache_write_u32(value + D3D12_CACHE_LIBRARY_HEADER_OFF_ENTRY_COUNT,
                         D3D12_CACHE_LIBRARY_MAX_ENTRIES + 1u);
   CHECK(d3d12_cache_library_header_check(value, sizeof(value), &compiler,
                                         &device, NULL) ==
         D3D12_CACHE_CHECK_BAD_ENTRY_COUNT);

   /* 截断、空指针与写不下。 */
   CHECK(d3d12_cache_library_header_check(base,
                                          D3D12_CACHE_LIBRARY_HEADER_BYTES - 1u,
                                          &compiler, &device, NULL) ==
         D3D12_CACHE_CHECK_SHORT_HEADER);
   CHECK(d3d12_cache_library_header_check(NULL, sizeof(base), &compiler,
                                         &device, NULL) ==
         D3D12_CACHE_CHECK_NO_DATA);
   CHECK(d3d12_cache_library_header_check(base, sizeof(base), NULL, &device,
                                          NULL) ==
         D3D12_CACHE_CHECK_NO_IDENTITY);
   CHECK(d3d12_cache_library_header_check(base, sizeof(base), &compiler, NULL,
                                          NULL) ==
         D3D12_CACHE_CHECK_NO_IDENTITY);
   CHECK(d3d12_cache_library_header_write(base,
                                          D3D12_CACHE_LIBRARY_HEADER_BYTES - 1u,
                                          &compiler, &device, 1u) == 0u);
   CHECK(d3d12_cache_library_header_write(base, sizeof(base), &compiler, &device,
                                          D3D12_CACHE_LIBRARY_MAX_ENTRIES + 1u)
         == 0u);
   CHECK(d3d12_cache_library_header_write(base, sizeof(base), NULL, &device, 1u)
         == 0u);
}

/* 组 8：编译器标识的取值。 */
static void
case_compiler_id(void)
{
   struct d3d12_cache_compiler_id id;

   d3d12_cache_compiler_id_init(&id);
   /* 构建串就是 mesa 的版本串（VERSION 文件的内容）；尾部为 0。 */
   CHECK(strlen(PACKAGE_VERSION) < D3D12_CACHE_BUILD_ID_BYTES);
   CHECK(memcmp(id.build_id, PACKAGE_VERSION, strlen(PACKAGE_VERSION)) == 0);
   CHECK(id.build_id[strlen(PACKAGE_VERSION)] == 0u);
   CHECK(strcmp((const char *)id.build_id, PACKAGE_VERSION) == 0);
   CHECK(id.dxil_spirv_version[0] == D3D12_DXIL_SPV_API_VERSION_MAJOR);
   CHECK(id.dxil_spirv_version[1] == D3D12_DXIL_SPV_API_VERSION_MINOR);
   CHECK(id.dxil_spirv_version[2] == D3D12_DXIL_SPV_API_VERSION_PATCH);
   d3d12_cache_compiler_id_init(NULL); /* 不崩溃 */
}

/* 组 9：原因码的英文名。13 个码与英文名一一对应：每个都有非空且互不相同的名，
 * 且都不是最后处理的串（漏写一个分支时名字落到最后处理的串，这里就会失败）。 */
static void
case_check_names(void)
{
   static const enum d3d12_cache_check codes[] = {
      D3D12_CACHE_CHECK_OK,
      D3D12_CACHE_CHECK_NO_DATA,
      D3D12_CACHE_CHECK_NO_KEY,
      D3D12_CACHE_CHECK_NO_IDENTITY,
      D3D12_CACHE_CHECK_SHORT_HEADER,
      D3D12_CACHE_CHECK_BAD_MAGIC,
      D3D12_CACHE_CHECK_BAD_VERSION,
      D3D12_CACHE_CHECK_BAD_KEY_LENGTH,
      D3D12_CACHE_CHECK_SHORT_KEY,
      D3D12_CACHE_CHECK_KEY_MISMATCH,
      D3D12_CACHE_CHECK_BAD_COMPILER,
      D3D12_CACHE_CHECK_BAD_DEVICE,
      D3D12_CACHE_CHECK_BAD_ENTRY_COUNT,
   };
   unsigned i, j;

   CHECK(sizeof(codes) / sizeof(codes[0]) == 13u);
   for (i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
      const char *name = d3d12_cache_check_name(codes[i]);

      CHECK(name != NULL);
      CHECK(name != NULL && name[0] != '\0');
      CHECK(name != NULL && strcmp(name, "unknown check result") != 0);
      for (j = i + 1; j < sizeof(codes) / sizeof(codes[0]); j++) {
         CHECK(strcmp(name, d3d12_cache_check_name(codes[j])) != 0);
      }
   }
   /* 成功码的名字就是 "ok"；表外取值落到最后处理的串，不崩溃。 */
   CHECK(strcmp(d3d12_cache_check_name(D3D12_CACHE_CHECK_OK), "ok") == 0);
   CHECK(d3d12_cache_check_name((enum d3d12_cache_check)13) != NULL);
}

/* 组 10：配对记录在条目头与元数据里的写与读回。 */
static void
case_pair_record(void)
{
   struct d3d12_gfx_shader_key gfx;
   struct d3d12_cache_key_input in;
   struct d3d12_cache_key key;
   struct d3d12_cache_rsig_layout rsig = typical_rsig();
   struct d3d12_cache_pair_record record, back;
   uint8_t value[D3D12_CACHE_HEADER_BYTES + 16];
   uint8_t metadata[D3D12_CACHE_METADATA_BYTES];

   make_vertex_key(&gfx);
   in = vertex_input(&gfx, d3d12_cache_rsig_hash(&rsig));
   d3d12_cache_key_make(&key, &in);

   /* 种类 FIXED、掩码 0x2（gfx_ps_uv_noperspective 的实值）：逐字节小端。 */
   record.kind = D3D12_CACHE_PAIR_VERTEX_FIXED;
   record.noperspective = 0x2u;
   memset(value, 0xCD, sizeof(value));
   CHECK(d3d12_cache_header_write_pair(value, sizeof(value), &key, &record) ==
         D3D12_CACHE_HEADER_BYTES);
   CHECK(value[1896] == 2u && value[1897] == 0u && value[1898] == 0u &&
         value[1899] == 0u);
   CHECK(value[1900] == 2u && value[1901] == 0u && value[1902] == 0u &&
         value[1903] == 0u);
   CHECK(value[D3D12_CACHE_HEADER_BYTES] == 0xCDu); /* 载荷没被写 */
   CHECK(d3d12_cache_header_check(value, sizeof(value), &key) ==
         D3D12_CACHE_CHECK_OK);
   memset(&back, 0xEE, sizeof(back));
   CHECK(d3d12_cache_header_read_pair(value, sizeof(value), &back));
   CHECK(back.kind == D3D12_CACHE_PAIR_VERTEX_FIXED && back.noperspective == 0x2u);

   /* 掩码取高位：四个字节都按小端写出。 */
   record.kind = D3D12_CACHE_PAIR_VERTEX_FIXED;
   record.noperspective = 0x80010203u;
   CHECK(d3d12_cache_header_write_pair(value, sizeof(value), &key, &record) ==
         D3D12_CACHE_HEADER_BYTES);
   CHECK(value[1900] == 0x03u && value[1901] == 0x02u && value[1902] == 0x01u &&
         value[1903] == 0x80u);
   CHECK(d3d12_cache_header_read_pair(value, sizeof(value), &back) &&
         back.noperspective == 0x80010203u);

   /* 种类 DYNAMIC。 */
   record.kind = D3D12_CACHE_PAIR_VERTEX_DYNAMIC;
   record.noperspective = 0u;
   CHECK(d3d12_cache_header_write_pair(value, sizeof(value), &key, &record) ==
         D3D12_CACHE_HEADER_BYTES);
   CHECK(d3d12_cache_header_read_pair(value, sizeof(value), &back) &&
         back.kind == D3D12_CACHE_PAIR_VERTEX_DYNAMIC &&
         back.noperspective == 0u);

   /* 不带记录的写法：种类 0、掩码 0。 */
   memset(value, 0xCD, sizeof(value));
   CHECK(d3d12_cache_header_write(value, sizeof(value), &key) ==
         D3D12_CACHE_HEADER_BYTES);
   CHECK(d3d12_cache_read_u32(value + 1896) == D3D12_CACHE_PAIR_NONE &&
         d3d12_cache_read_u32(value + 1900) == 0u);
   CHECK(d3d12_cache_header_read_pair(value, sizeof(value), &back) &&
         back.kind == D3D12_CACHE_PAIR_NONE);

   /* 种类越界：头校验只核键，仍然通过；读回原值，由配对判定报 BAD_RECORD
    * （组 11）。 */
   d3d12_cache_write_u32(value + D3D12_CACHE_HEADER_OFF_PAIR_KIND, 3u);
   CHECK(d3d12_cache_header_check(value, sizeof(value), &key) ==
         D3D12_CACHE_CHECK_OK);
   CHECK(d3d12_cache_header_read_pair(value, sizeof(value), &back) &&
         back.kind == 3u);

   /* 第 3 版的条目：版本字为 3，按版本不符拒绝（不读旧格式）。 */
   CHECK(d3d12_cache_header_write(value, sizeof(value), &key) ==
         D3D12_CACHE_HEADER_BYTES);
   d3d12_cache_write_u32(value + D3D12_CACHE_HEADER_OFF_VERSION, 3u);
   CHECK(d3d12_cache_header_check(value, sizeof(value), &key) ==
         D3D12_CACHE_CHECK_BAD_VERSION);

   /* 记录被截断：头放不下时报 SHORT_KEY，读回写出种类 0 并返回假。 */
   CHECK(d3d12_cache_header_write(value, sizeof(value), &key) ==
         D3D12_CACHE_HEADER_BYTES);
   CHECK(d3d12_cache_header_check(value, D3D12_CACHE_HEADER_BYTES - 4u, &key) ==
         D3D12_CACHE_CHECK_SHORT_KEY);
   back.kind = 7u;
   CHECK(!d3d12_cache_header_read_pair(value, D3D12_CACHE_HEADER_BYTES - 1u,
                                       &back) &&
         back.kind == D3D12_CACHE_PAIR_NONE);
   CHECK(!d3d12_cache_header_read_pair(NULL, sizeof(value), &back));
   CHECK(!d3d12_cache_header_read_pair(value, sizeof(value), NULL));

   /* 元数据值：同一份记录往返，编译器版本接在头之后。 */
   record.kind = D3D12_CACHE_PAIR_VERTEX_FIXED;
   record.noperspective = 0x2u;
   CHECK(d3d12_cache_metadata_write_pair(metadata, sizeof(metadata), &key,
                                         &record, 0x001E0000046504B0ull) ==
         D3D12_CACHE_METADATA_BYTES);
   CHECK(d3d12_cache_metadata_check(metadata, sizeof(metadata), &key,
                                    0x001E0000046504B0ull) ==
         D3D12_CACHE_CHECK_OK);
   CHECK(d3d12_cache_header_read_pair(metadata, sizeof(metadata), &back) &&
         back.kind == D3D12_CACHE_PAIR_VERTEX_FIXED &&
         back.noperspective == 0x2u);
   CHECK(d3d12_cache_metadata_write(metadata, sizeof(metadata), &key,
                                    0x001E0000046504B0ull) ==
         D3D12_CACHE_METADATA_BYTES);
   CHECK(d3d12_cache_header_read_pair(metadata, sizeof(metadata), &back) &&
         back.kind == D3D12_CACHE_PAIR_NONE);
}

/* 真后端编出的接口（d3d12_gfx_shader_compile_test 的 "info pair" 行）：
 * gfx_vs_uv_vertexid 写 VAR1（0x00000002），gfx_ps_uv_linear 与
 * gfx_ps_uv_noperspective 读 VAR1（0x00000002），两边 32 位；两份像素段的
 * noperspective 掩码分别是 0x0 与 0x2。 */
static struct d3d12_cache_stage_interface
compiled_uv_pair_interface(uint32_t pixel_noperspective)
{
   struct d3d12_cache_stage_interface iface;

   memset(&iface, 0, sizeof(iface));
   iface.vertex_written = 0x00000002u;
   iface.vertex_bits[1] = 32u;
   iface.pixel_read = 0x00000002u;
   iface.pixel_bits[1] = 32u;
   iface.pixel_noperspective = pixel_noperspective;
   iface.has_pixel = true;
   return iface;
}

/* 组 11：两段配对的纯函数。 */
static void
case_pair_check(void)
{
   struct d3d12_cache_stage_interface lin = compiled_uv_pair_interface(0x0u);
   struct d3d12_cache_stage_interface nop = compiled_uv_pair_interface(0x2u);
   struct d3d12_cache_stage_interface iface;
   struct d3d12_cache_pair_record fixed_lin = {
      D3D12_CACHE_PAIR_VERTEX_FIXED, 0x0u };
   struct d3d12_cache_pair_record fixed_nop = {
      D3D12_CACHE_PAIR_VERTEX_FIXED, 0x2u };
   struct d3d12_cache_pair_record dynamic = {
      D3D12_CACHE_PAIR_VERTEX_DYNAMIC, 0x0u };
   struct d3d12_cache_pair_record none = { D3D12_CACHE_PAIR_NONE, 0x0u };
   struct d3d12_cache_pair_result r;

   /* 同一次编译的两对：相容。 */
   r = d3d12_cache_pair_check(&fixed_lin, &lin);
   CHECK(r.check == D3D12_CACHE_PAIR_OK);
   r = d3d12_cache_pair_check(&fixed_nop, &nop);
   CHECK(r.check == D3D12_CACHE_PAIR_OK);

   /* 按缺省像素段固化的顶点段配 noperspective 像素段，与反过来。 */
   r = d3d12_cache_pair_check(&fixed_lin, &nop);
   CHECK(r.check == D3D12_CACHE_PAIR_NOPERSPECTIVE && r.vertex_value == 0x0u &&
         r.pixel_value == 0x2u && r.slot == 0u);
   r = d3d12_cache_pair_check(&fixed_nop, &lin);
   CHECK(r.check == D3D12_CACHE_PAIR_NOPERSPECTIVE && r.vertex_value == 0x2u &&
         r.pixel_value == 0x0u);

   /* 没有固化掩码与没有记录的顶点段：这一步相容。 */
   r = d3d12_cache_pair_check(&dynamic, &nop);
   CHECK(r.check == D3D12_CACHE_PAIR_OK);
   r = d3d12_cache_pair_check(&none, &nop);
   CHECK(r.check == D3D12_CACHE_PAIR_OK);

   /* 共用槽 VAR1 的顶点段改成 16 位：SLOT_WIDTH，槽号 1、16/32。 */
   iface = lin;
   iface.vertex_bits[1] = 16u;
   r = d3d12_cache_pair_check(&fixed_lin, &iface);
   CHECK(r.check == D3D12_CACHE_PAIR_SLOT_WIDTH && r.slot == 1u &&
         r.vertex_value == 16u && r.pixel_value == 32u);
   /* 反过来：像素段按 16 位读、顶点段写 32 位。 */
   iface = lin;
   iface.pixel_bits[1] = 16u;
   r = d3d12_cache_pair_check(&dynamic, &iface);
   CHECK(r.check == D3D12_CACHE_PAIR_SLOT_WIDTH && r.slot == 1u &&
         r.vertex_value == 32u && r.pixel_value == 16u);
   /* 另加一个只有顶点段写的 16 位槽 VAR2：像素段不读，与判定无关。 */
   iface = lin;
   iface.vertex_written |= 0x00000004u;
   iface.vertex_bits[2] = 16u;
   r = d3d12_cache_pair_check(&fixed_lin, &iface);
   CHECK(r.check == D3D12_CACHE_PAIR_OK);
   /* 两个共用槽都不符时报槽号小的一个。 */
   iface = lin;
   iface.vertex_written = 0x00000006u;
   iface.pixel_read = 0x00000006u;
   iface.pixel_bits[2] = 32u;
   iface.vertex_bits[1] = 16u;
   iface.vertex_bits[2] = 16u;
   r = d3d12_cache_pair_check(&fixed_lin, &iface);
   CHECK(r.check == D3D12_CACHE_PAIR_SLOT_WIDTH && r.slot == 1u);
   /* 掩码与位宽都不符：先报 NOPERSPECTIVE。 */
   iface = nop;
   iface.vertex_bits[1] = 16u;
   r = d3d12_cache_pair_check(&fixed_lin, &iface);
   CHECK(r.check == D3D12_CACHE_PAIR_NOPERSPECTIVE);
   /* 槽 31 也在判定之内。 */
   iface = lin;
   iface.vertex_written |= 0x80000000u;
   iface.pixel_read |= 0x80000000u;
   iface.vertex_bits[31] = 16u;
   iface.pixel_bits[31] = 32u;
   r = d3d12_cache_pair_check(&fixed_lin, &iface);
   CHECK(r.check == D3D12_CACHE_PAIR_SLOT_WIDTH && r.slot == 31u);

   /* 没有片元段：掩码与位宽都不看。 */
   iface = nop;
   iface.has_pixel = false;
   iface.vertex_bits[1] = 16u;
   r = d3d12_cache_pair_check(&fixed_lin, &iface);
   CHECK(r.check == D3D12_CACHE_PAIR_OK);

   /* 种类越界（读回的记录损坏）：BAD_RECORD，顶点一项是种类。 */
   {
      struct d3d12_cache_pair_record bad = { 3u, 0x0u };

      r = d3d12_cache_pair_check(&bad, &lin);
      CHECK(r.check == D3D12_CACHE_PAIR_BAD_RECORD && r.vertex_value == 3u);
      bad.kind = 0xFFFFFFFFu;
      r = d3d12_cache_pair_check(&bad, &lin);
      CHECK(r.check == D3D12_CACHE_PAIR_BAD_RECORD);
   }

   /* 空参数。 */
   r = d3d12_cache_pair_check(NULL, &lin);
   CHECK(r.check == D3D12_CACHE_PAIR_NO_INPUT);
   r = d3d12_cache_pair_check(&fixed_lin, NULL);
   CHECK(r.check == D3D12_CACHE_PAIR_NO_INPUT);

   /* 原因码的英文名：日志行用的两个名字与表外取值。 */
   CHECK(strcmp(d3d12_cache_pair_check_name(D3D12_CACHE_PAIR_NOPERSPECTIVE),
                "NOPERSPECTIVE") == 0);
   CHECK(strcmp(d3d12_cache_pair_check_name(D3D12_CACHE_PAIR_SLOT_WIDTH),
                "SLOT_WIDTH") == 0);
   CHECK(strcmp(d3d12_cache_pair_check_name(D3D12_CACHE_PAIR_OK), "ok") == 0);
   CHECK(strcmp(d3d12_cache_pair_check_name(D3D12_CACHE_PAIR_BAD_RECORD),
                "BAD_RECORD") == 0);
   CHECK(strcmp(d3d12_cache_pair_check_name((enum d3d12_cache_pair_check)9),
                "unknown pair check result") == 0);
}

/* 五项各单独为真时回假，全假时回真；32 种组合逐一核对只有全假回真。 */
static void
case_stages_cacheable(void)
{
   unsigned m;

   CHECK(d3d12_cache_pso_stages_cacheable(false, false, false, false, false));
   CHECK(!d3d12_cache_pso_stages_cacheable(true, false, false, false, false));
   CHECK(!d3d12_cache_pso_stages_cacheable(false, true, false, false, false));
   CHECK(!d3d12_cache_pso_stages_cacheable(false, false, true, false, false));
   CHECK(!d3d12_cache_pso_stages_cacheable(false, false, false, true, false));
   CHECK(!d3d12_cache_pso_stages_cacheable(false, false, false, false, true));
   for (m = 0; m < 32u; m++) {
      bool ok = d3d12_cache_pso_stages_cacheable(
         (m & 1u) != 0, (m & 2u) != 0, (m & 4u) != 0, (m & 8u) != 0,
         (m & 16u) != 0);

      if (ok != (m == 0u)) {
         fprintf(stderr, "FAIL: stage flags 0x%02x give cacheable=%d\n", m,
                 ok ? 1 : 0);
         fails++;
      }
   }
}

int
main(void)
{
   case_key_stable();
   case_key_parts();
   case_depth_bounds_flags();
   case_little_endian();
   case_header_accept();
   case_header_reject();
   case_rsig_hash();
   case_library_header();
   case_compiler_id();
   case_check_names();
   case_pair_record();
   case_pair_check();
   case_stages_cacheable();

   printf("d3d12_cache_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
