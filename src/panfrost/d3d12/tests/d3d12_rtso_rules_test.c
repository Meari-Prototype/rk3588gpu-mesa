/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 光追状态对象建立输入整理的单测（meson test，套件 d3d12，名称按被测模块的文档号；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_rtso_rules.h（header-only，不链接状态对象的建立入口）。用例与
 * 模块文档 rk3588gpu-win/docs/d3d12/advanced/raytracing/ 的 design.md、reference.md 逐条对应：
 *   1. 枚举取值与结构大小：子对象类型、状态对象类型、命中组类型、导出摘要标志、
 *      状态对象标志、管线标志的每个取值，与两版管线配置、子对象、建立参数的大小。
 *   2. 两个 DXR 样例的子对象组合各一例（D3D12RaytracingHelloWorld 与
 *      D3D12RaytracingSimpleLighting，按两份 .cpp 的建法构造 DDI 结构）：DXIL 库、
 *      命中组、着色器配置、局部根签名、全局根签名、管线配置与函数摘要各落到中立
 *      结构的对应表里。
 *   3. 每个子对象类型各一例，以及表外取值 7、8、12、0x100001 各一例（7 与 8 是
 *      API 一层才有的关联子对象，原因串与其余表外取值不同）。
 *   4. 状态对象类型 0、3、4 与表外取值 1：4 按未实现拒绝，1 按不合格拒绝。
 *   5. 命中组：三角形组带相交着色器、程序化组缺相交着色器、类型表外取值 2、
 *      名字为空。
 *   6. 着色器配置的属性 32 与 36；管线配置的深度 31 与 32；两版管线配置按适配器
 *      回答的光追层级与 DDI 构建号取：层级 1.0 一律按 _0054 读、Flags 不读也不拒，
 *      层级 1.1 时 0075 及以后的构建按 _0075 读、两个跳过图元的标志（0x100 与
 *      0x200）收下并记进 flags，两位同设（0x300）按不合格拒绝；DDI 枚举的第三位
 *      不透明度微图 0x400 是层级 1.2 的标志，同样收下并原值记进 flags，与任一位跳过
 *      标志同时置位仍收下；0x80000000 不是 DDI 的取值，按不合格拒绝并写出取值；集合
 *      配置标志 0x1、0x2
 *      收下并累加进 config_flags，0x4 在层级 1.0 下按层级 1.1 的内容拒绝。
 *   7. 集合里引用集合、节点掩码 2 与两个不一致的节点掩码、配置标志的每个取值（两个
 *      层级 1.0 的集合标志收下并累加；层级 1.1 下 0x4 收下并记进 allow_additions，
 *      0x5 累加两位，0x8 仍按不合格拒绝）。
 *   8. DXIL 库的两种形态：两种头都不是；容器的总大小（小于 32、超过 64 MiB、正好
 *      64 MiB）；程序形态以开发板实测的首个双字 0x00060063 收下并记下长度，程序长度
 *      小于 24 字节、正好 64 MiB、超过 64 MiB 与折成字节超过 32 位；空码流、导出表为
 *      空指针、每类上限 256 与 257 的拒绝。
 *   9. 导出与关联：两个样例的关联组合各一例（HelloWorld 的局部根签名在光线生成上，
 *      SimpleLighting 的在命中组与组内最近命中着色器上），每个导出对到它来自的库导出
 *      项或已有集合，命中组三个位置解析到导出。
 *  10. 关联的拒绝：摘要缺导出、一个导出关联两个不同的局部根签名、着色器配置取值
 *      不一致、管线配置的 Flags 取值不一致、关联到不能关联的子对象、命中组与组内着色器
 *      局部根签名不一致、命中组的导入名不在摘要里、导出不在任何库或集合里、未解析的
 *      导出在光追管线里、导出个数 257。
 *  11. 改名导出：ExportToRename 作库内名，Name 是新名。
 *  12. 运行时形态与三条开发板实测：HelloWorld 的命中组 MyHitGroup（子对象 1）不在
 *      摘要里，追加进导出表；探针 -rtp 的 rtp_hg0_chit 两次关联子对象 7，照收；管线配置
 *      按 _0075 与 _0054 两版交（层级 1.0 时 _0054 之后紧跟开发板实测的 0 与 0x287
 *      都收下、Flags 按 0；层级 1.1 时紧跟 0 收下、紧跟 0x287 拒绝，原因串与开发板上的
 *      那一行相同；0054 一档不读 Flags）；引用同一根
 *      签名对象的两个子对象不算冲突，不同对象拒绝；取值相同的第二份配置照收；命中组带
 *      SummaryFlags（头里三个取值各一遍）在光追管线里拒绝、集合里收下；追加命中组时
 *      导出表已满的拒绝。
 *  13. 名字拆分 "HG::anyhit"、"HG::closesthit"、"HG::intersection"、"HG::AnyHit"、
 *      "HG"、"::closesthit"、"HG::anyhitx"、空串、空指针与中文组名。
 *  14. 命中组各位置上的着色器阶段与位置相符与否，含没有填阶段的拒绝。
 *  15. 缺省管线栈大小的六个算例（48、16、240、128、720、144）与几个边界（没有着色
 *      器、只有可调用、深度 1～3 的最近命中项）。
 *
 * 输入说明：DXIL 库子对象的码流有开发板实测值，首个双字 0x00060063（用例 8）；用例
 * 12 输入三条开发板实测（命中组不在摘要里、同一子对象关联两次、层级 1.0 的同一进程
 * 两块适配器上管线配置第 4 字节起分别读出 0 与 0x287）；其余 DDI 输入取值按 WDK 头的枚举（um/d3d12umddi.h）与两个样例的建法
 * 给，并把每个枚举的每个取值与一个表外取值各输入一遍。
 */
// 文档：D12-ADV-RT

#include "d3d12_rtso_rules.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* 子对象类型的取值（D3D12DDI_STATE_SUBOBJECT_TYPE）。0、1、2、3、5、6、9、10、11
 * 与 DDI 独有的 0x100000 是本阶段的输入；4、12、25、27 是两层都跳过的取值，7、8
 * 是 API 一层才有的关联子对象。 */
_Static_assert((unsigned)D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG == 0,
               "the state object config subobject is 0");
_Static_assert((unsigned)D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE == 1,
               "the global root signature subobject is 1");
_Static_assert((unsigned)D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE == 2,
               "the local root signature subobject is 2");
_Static_assert((unsigned)D3D12DDI_STATE_SUBOBJECT_TYPE_NODE_MASK == 3,
               "the node mask subobject is 3");
_Static_assert((unsigned)D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY == 5,
               "the DXIL library subobject is 5");
_Static_assert((unsigned)D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION == 6,
               "the existing collection subobject is 6");
_Static_assert((unsigned)D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG == 9,
               "the raytracing shader config subobject is 9");
_Static_assert((unsigned)D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG == 10,
               "the raytracing pipeline config subobject is 10");
_Static_assert((unsigned)D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP == 11,
               "the hit group subobject is 11");
_Static_assert((unsigned)D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY == 0x100000,
               "the shader export summary subobject is 0x100000");
_Static_assert((unsigned)D3D12DDI_STATE_SUBOBJECT_TYPE_WORK_GRAPH == 13,
               "the work graph subobject is 13");
_Static_assert((unsigned)D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_SERIALIZED_ROOT_SIGNATURE == 31,
               "the local serialized root signature subobject is 31");

/* 状态对象类型。4 是通用程序与工作图用的可执行状态对象。 */
_Static_assert((unsigned)D3D12DDI_STATE_OBJECT_TYPE_COLLECTION == 0,
               "a collection state object is 0");
_Static_assert((unsigned)D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE == 3,
               "a raytracing pipeline state object is 3");
_Static_assert((unsigned)D3D12DDI_STATE_OBJECT_TYPE_EXECUTABLE == 4,
               "an executable state object is 4");

/* 命中组类型与导出摘要标志。 */
_Static_assert((unsigned)D3D12DDI_HIT_GROUP_TYPE_TRIANGLES == 0,
               "a triangle hit group is 0");
_Static_assert((unsigned)D3D12DDI_HIT_GROUP_TYPE_PROCEDURAL_PRIMITIVE == 1,
               "a procedural hit group is 1");
_Static_assert((unsigned)D3D12DDI_EXPORT_SUMMARY_FLAG_NONE == 0,
               "no export summary flags is 0");
_Static_assert((unsigned)D3D12DDI_EXPORT_SUMMARY_FLAG_UNRESOLVED_RESOURCE_BINDINGS == 1,
               "unresolved resource bindings is 1");
_Static_assert((unsigned)D3D12DDI_EXPORT_SUMMARY_FLAG_UNRESOLVED_FUNCTIONS == 2,
               "unresolved functions is 2");
_Static_assert((unsigned)D3D12DDI_EXPORT_SUMMARY_FLAG_UNRESOLVED_ASSOCIATIONS == 4,
               "unresolved associations is 4");

/* 状态对象标志、管线标志与两版管线配置的构建号边界。 */
_Static_assert((unsigned)D3D12DDI_STATE_OBJECT_FLAG_NONE == 0,
               "no state object flags is 0");
_Static_assert((unsigned)D3D12DDI_STATE_OBJECT_FLAG_ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS == 1,
               "allow local dependencies on external definitions is 1");
_Static_assert((unsigned)D3D12DDI_STATE_OBJECT_FLAG_ALLOW_EXTERNAL_DEPENDENCIES_ON_LOCAL_DEFINITIONS == 2,
               "allow external dependencies on local definitions is 2");
_Static_assert((unsigned)D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS == 4,
               "allow state object additions is 4");
_Static_assert((unsigned)D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE == 0,
               "no pipeline flags is 0");
_Static_assert((unsigned)D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_TRIANGLES == 0x100,
               "skip triangles is 0x100");
_Static_assert((unsigned)D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_PROCEDURAL_PRIMITIVES == 0x200,
               "skip procedural primitives is 0x200");
_Static_assert((unsigned)D3D12DDI_RAYTRACING_PIPELINE_FLAG_ALLOW_OPACITY_MICROMAPS_0110 == 0x400,
               "allow opacity micromaps is 0x400");
_Static_assert(D3D12DDI_BUILD_VERSION_0054 == 4, "the 0054 build version is 4");
_Static_assert(D3D12DDI_BUILD_VERSION_0075 == 5, "the 0075 build version is 5");
_Static_assert(D3D12DDI_BUILD_VERSION_0118 > D3D12DDI_BUILD_VERSION_0075,
               "the 0118 build version is above the 0075 build version");

/* 结构大小与偏移：两版管线配置只差 Flags 一项（两个结构都不含指针，两个架构
 * 上大小相同）。 */
_Static_assert(sizeof(D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0054) == 4,
               "the 0054 pipeline config is 4 bytes");
_Static_assert(sizeof(D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075) == 8,
               "the 0075 pipeline config is 8 bytes");
_Static_assert(offsetof(D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075, Flags) == 4,
               "the 0075 pipeline flags are at offset 4");
_Static_assert(sizeof(D3D12DDI_RAYTRACING_SHADER_CONFIG_0054) == 8,
               "the raytracing shader config is 8 bytes");
_Static_assert(offsetof(D3D12DDI_RAYTRACING_SHADER_CONFIG_0054, MaxAttributeSizeInBytes) == 4,
               "the attribute size is at offset 4");

/* 本头的常量：属性上限 32、深度上限 31 与读容器头用的两个值。 */
_Static_assert(D3D12_RTSO_MAX_ATTRIBUTE_SIZE == 32, "the attribute limit is 32");
_Static_assert(D3D12_RTSO_MAX_TRACE_RECURSION_DEPTH == 31,
               "the trace recursion depth limit is 31");
_Static_assert(D3D12_RTSO_CONTAINER_SIZE_OFFSET == 24,
               "the container size is at offset 24");
_Static_assert(D3D12_RTSO_PROGRAM_SIZE_OFFSET == 4,
               "the program size in dwords is at offset 4");
_Static_assert(D3D12_DXIL_BITCODE_HEADER_OFFSET == 8,
               "the program's DXIL magic is at offset 8");
_Static_assert(D3D12_DXBC_FOURCC == 0x43425844u, "the DXBC fourcc reads 0x43425844");
_Static_assert(D3D12_RTSO_MAX_LIBRARIES == 256, "at most 256 libraries are accepted");
_Static_assert(D3D12_RTSO_MAX_EXPORTS == 256, "at most 256 exports are accepted");
_Static_assert(D3D12_RTSO_NONE == 0xffffffffu, "the missing table index reads 0xffffffff");
_Static_assert(D3D12_RTSO_NONE != D3D12_RTSO_NO_SUBOBJECT ||
               D3D12_RTSO_NO_SUBOBJECT == 0xffffffffu,
               "the missing index and the missing subobject number are separate values");

/* 驱动与运行时谈定的构建号在开发板上是 0118 一档。 */
#define BOARD_DDI_BUILD D3D12DDI_BUILD_VERSION_0118

/* 适配器回答的光追层级只有 1.2 与 0 两种；校验覆盖三档：管线配置按 _0054 读的
 * 用例取层级 1.0（低于 1.1，与回答 0 时同一读法），按 _0075 读的用例取 1.1 与回答
 * 1.2 两种——判据是层级不低于 1.1，两档的读法与收下的标志相同。 */
#define TIER_1_0 ((unsigned)D3D12DDI_RAYTRACING_TIER_1_0)
#define TIER_1_1 ((unsigned)D3D12DDI_RAYTRACING_TIER_1_1)
#define TIER_1_2 ((unsigned)D3D12DDI_RAYTRACING_TIER_1_2)

/* run_args 交给 d3d12_rtso_parse 的光追层级。缺省取 1.0；管线配置 Flags 与状态对象
 * 配置的用例临时换成 1.1 与 1.2，用完换回。 */
static unsigned run_rt_tier = TIER_1_0;

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 中立结构约 30 KiB，用例共用一个。 */
static struct d3d12_rtso_desc desc;

/* 最小的 DXBC 容器头：只有头 32 字节有意义，魔数与总大小由用例写。 */
static unsigned char library_header[32];
static unsigned char library_other_header[32];

/* 样例与用例共用的描述块，只在用它的用例里赋值。 */
static D3D12DDI_STATE_OBJECT_CONFIG_0054 object_config;
static D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 global_rs;
static D3D12DDI_LOCAL_ROOT_SIGNATURE_0054 local_rs;
static D3D12DDI_LOCAL_ROOT_SIGNATURE_0054 local_rs_other;
static D3D12DDI_NODE_MASK_0054 node_mask;
static D3D12DDI_DXIL_LIBRARY_DESC_0054 library;
static D3D12DDI_DXIL_LIBRARY_DESC_0054 library_other;
static D3D12DDI_EXPORT_DESC_0054 exports[4];
static D3D12DDI_EXPORT_DESC_0054 exports_other[2];
static D3D12DDI_EXPORT_DESC_0054 collection_export[1];
static D3D12DDI_EXISTING_COLLECTION_DESC_0054 collection;
static D3D12DDI_HIT_GROUP_DESC_0054 hit_group;
static D3D12DDI_RAYTRACING_SHADER_CONFIG_0054 shader_config;
static D3D12DDI_RAYTRACING_SHADER_CONFIG_0054 shader_config_other;
static D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0054 pipeline_config_0054;
static D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075 pipeline_config_0075;
/* 第二份管线配置：递归深度与第一份相同、Flags 不同，用来核对配置一致的比较项。 */
static D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075 pipeline_config_other;
static D3D12DDI_FUNCTION_SUMMARY_0054 summary;
static D3D12DDI_FUNCTION_SUMMARY_NODE_0054 summary_nodes[8];

/* 导出个数上限的用例：257 个结点，只用来核对上限，名字不需要各不相同。 */
static D3D12DDI_FUNCTION_SUMMARY_NODE_0054 many_nodes[257];

/* 句柄背衬：句柄只用来核对交回的指针，本头不查对象表。 */
static int global_rs_object;
static int local_rs_object;
static int local_rs_other_object;
static int collection_object;

static void
init_library_header(unsigned char *header, unsigned fourcc, unsigned size)
{
   memset(header, 0, D3D12_DXBC_HEADER_SIZE);
   memcpy(header, &fourcc, sizeof(fourcc));
   memcpy(header + D3D12_RTSO_CONTAINER_SIZE_OFFSET, &size, sizeof(size));
}

static void
init_library(unsigned fourcc, unsigned size)
{
   init_library_header(library_header, fourcc, size);
}

/* 程序形态的头：程序版本、以双字计的长度、第 8 字节起的 'DXIL'、DXIL 版本、位码偏移与
 * 位码大小（DxilProgramHeader 的布局）。规则头只读前 12 字节，后三项照探针库的 DXIL
 * 部分填（DXIL 版本 0x103、位码从位码头起第 16 字节开始、长度为程序长度减 24）。 */
static void
init_program(unsigned version, unsigned dwords, unsigned magic)
{
   const unsigned dxil_version = 0x00000103u;
   const unsigned bitcode_offset = 16u;
   const unsigned bitcode_size = dwords >= 6u ? (dwords - 6u) * 4u : 0u;

   memset(library_header, 0, sizeof(library_header));
   memcpy(library_header, &version, sizeof(version));
   memcpy(library_header + D3D12_RTSO_PROGRAM_SIZE_OFFSET, &dwords, sizeof(dwords));
   memcpy(library_header + D3D12_DXIL_BITCODE_HEADER_OFFSET, &magic, sizeof(magic));
   memcpy(library_header + 12, &dxil_version, sizeof(dxil_version));
   memcpy(library_header + 16, &bitcode_offset, sizeof(bitcode_offset));
   memcpy(library_header + 20, &bitcode_size, sizeof(bitcode_size));
}

/* 建一份可用的 DXIL 库描述：容器头写 'DXBC' 与 64 字节总大小，导出表给三项。 */
static void
init_library_desc(unsigned export_count)
{
   init_library(D3D12_DXBC_FOURCC, 64);
   exports[0].Name = L"RayGen";
   exports[0].ExportToRename = NULL;
   exports[0].Flags = D3D12DDI_EXPORT_FLAG_NONE;
   exports[1].Name = L"RayClosestHit";
   exports[1].ExportToRename = NULL;
   exports[1].Flags = D3D12DDI_EXPORT_FLAG_NONE;
   exports[2].Name = L"RayMiss";
   exports[2].ExportToRename = NULL;
   exports[2].Flags = D3D12DDI_EXPORT_FLAG_NONE;
   exports[3].Name = L"HitGroup";
   exports[3].ExportToRename = NULL;
   exports[3].Flags = D3D12DDI_EXPORT_FLAG_NONE;
   library.pDXILLibrary = (const UINT *)library_header;
   library.NumExports = export_count;
   library.pExports = exports;
}

static void
init_common_descs(void)
{
   object_config.Flags = D3D12DDI_STATE_OBJECT_FLAG_NONE;

   global_rs.hGlobalRootSignature.pDrvPrivate = &global_rs_object;
   local_rs.hLocalRootSignature.pDrvPrivate = &local_rs_object;
   local_rs_other.hLocalRootSignature.pDrvPrivate = &local_rs_other_object;

   node_mask.NodeMask = 0;

   init_library_desc(3);

   collection.hExistingCollection.pDrvPrivate = &collection_object;
   collection.NumExports = 0;
   collection.pExports = NULL;

   hit_group.HitGroupExport = L"HitGroup";
   hit_group.Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   hit_group.AnyHitShaderImport = NULL;
   hit_group.ClosestHitShaderImport = L"RayClosestHit";
   hit_group.IntersectionShaderImport = NULL;
   hit_group.SummaryFlags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;

   shader_config.MaxPayloadSizeInBytes = 16;
   shader_config.MaxAttributeSizeInBytes = 8;

   shader_config_other.MaxPayloadSizeInBytes = 32;
   shader_config_other.MaxAttributeSizeInBytes = 0;

   pipeline_config_0054.MaxTraceRecursionDepth = 1;

   pipeline_config_0075.MaxTraceRecursionDepth = 1;
   pipeline_config_0075.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE;

   pipeline_config_other.MaxTraceRecursionDepth = 1;
   pipeline_config_other.Flags =
      D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_PROCEDURAL_PRIMITIVES;

   memset(summary_nodes, 0, sizeof(summary_nodes));
   memset(&summary, 0, sizeof(summary));
}

/* 用给定的子对象表调用被测入口。 */
static int
run_args(struct d3d12_rtso_result *result, D3D12DDI_STATE_OBJECT_TYPE type,
         unsigned count, D3D12DDI_STATE_SUBOBJECT_0054 *subs, unsigned ddi_build)
{
   D3D12DDIARG_CREATE_STATE_OBJECT_0054 args;

   args.Type = type;
   args.NumSubobjects = count;
   args.pSubobjects = subs;
   return d3d12_rtso_parse(&args, ddi_build, run_rt_tier, &desc, result);
}

/* 只含一个子对象的调用。 */
static int
run_one(struct d3d12_rtso_result *result, D3D12DDI_STATE_OBJECT_TYPE type,
        D3D12DDI_STATE_SUBOBJECT_0054 *sub, unsigned ddi_build)
{
   return run_args(result, type, 1, sub, ddi_build);
}

/* 状态对象类型 0、3、4 与表外取值 1，以及建立参数本身的两种不合格。 */
static void
case_state_object_types(void)
{
   struct d3d12_rtso_result res;
   D3D12DDIARG_CREATE_STATE_OBJECT_0054 args;

   CHECK(run_args(&res, D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 0, NULL,
                  BOARD_DDI_BUILD) == 1);
   CHECK(res.reason == NULL);
   CHECK(res.code == D3D12_RTSO_OK);
   CHECK(desc.type == D3D12DDI_STATE_OBJECT_TYPE_COLLECTION);
   CHECK(desc.library_count == 0);
   CHECK(desc.summary == NULL);

   CHECK(run_args(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 0, NULL,
                  BOARD_DDI_BUILD) == 1);
   CHECK(desc.type == D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE);

   /* 4：可执行状态对象（通用程序与工作图），本阶段不收。 */
   memset(&desc, 0x5a, sizeof(desc));
   CHECK(run_args(&res, D3D12DDI_STATE_OBJECT_TYPE_EXECUTABLE, 0, NULL,
                  BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_NOTIMPL);
   CHECK(res.subobject == NULL);
   CHECK(res.subobject_index == D3D12_RTSO_NO_SUBOBJECT);
   CHECK(res.reason != NULL);
   CHECK(strstr(res.reason, "state object type 4") != NULL);
   CHECK(strstr(res.reason, "executable state object") != NULL);
   CHECK(strstr(res.reason, "not implemented") != NULL);
   /* 拒绝时不写中立结构：仍是调用前填的 0x5a。 */
   CHECK((unsigned)desc.type == 0x5a5a5a5au);

   /* 表外取值 1（API 一层的 DXIL 库一类取值在 DDI 的状态对象类型里不存在）。 */
   CHECK(run_args(&res, (D3D12DDI_STATE_OBJECT_TYPE)1, 0, NULL,
                  BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "state object type 1") != NULL);
   CHECK(strstr(res.reason, "not a state object type") != NULL);

   /* 空参数。 */
   memset(&res, 0, sizeof(res));
   CHECK(d3d12_rtso_parse(NULL, BOARD_DDI_BUILD, TIER_1_0, &desc, &res) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(res.reason != NULL);
   CHECK(strstr(res.reason, "NULL") != NULL);

   /* 有子对象个数却没有子对象表。 */
   args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   args.NumSubobjects = 2;
   args.pSubobjects = NULL;
   CHECK(d3d12_rtso_parse(&args, BOARD_DDI_BUILD, TIER_1_0, &desc, &res) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "NumSubobjects 2") != NULL);
   CHECK(strstr(res.reason, "pSubobjects") != NULL);
}

/* 两个 DXR 样例的子对象组合。两份 .cpp 的建法相同，只有局部根签名关联的导出
 * 不同：HelloWorld 关联光线生成着色器，SimpleLighting 关联命中组。关联在 DDI
 * 一层落在函数摘要的结点里，本用例照此构造。 */
static void
case_samples(void)
{
   struct d3d12_rtso_result res;
   D3D12DDI_STATE_SUBOBJECT_0054 subs[7];
   const D3D12DDI_STATE_SUBOBJECT_0054 *raygen_subs[1];
   const D3D12DDI_STATE_SUBOBJECT_0054 *none_subs[1];
   unsigned i;

   init_common_descs();

   /* 0 DXIL 库、1 命中组、2 着色器配置、3 局部根签名、4 全局根签名、
    * 5 管线配置、6 函数摘要。 */
   subs[0].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY;
   subs[0].pDesc = &library;
   subs[1].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP;
   subs[1].pDesc = &hit_group;
   subs[2].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG;
   subs[2].pDesc = &shader_config;
   subs[3].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE;
   subs[3].pDesc = &local_rs;
   subs[4].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE;
   subs[4].pDesc = &global_rs;
   subs[5].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG;
   subs[5].pDesc = &pipeline_config_0075;
   subs[6].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY;
   subs[6].pDesc = &summary;

   /* 四个导出：光线生成、最近命中、未命中、命中组。HelloWorld 把局部根签名关联
    * 到光线生成，SimpleLighting 关联到命中组。 */
   summary_nodes[0].ExportNameUnmangled = L"RayGen";
   summary_nodes[0].ExportNameMangled = L"?RayGen@@YAXXZ";
   summary_nodes[1].ExportNameUnmangled = L"RayClosestHit";
   summary_nodes[1].ExportNameMangled = L"?RayClosestHit@@YAXXZ";
   summary_nodes[2].ExportNameUnmangled = L"RayMiss";
   summary_nodes[2].ExportNameMangled = L"?RayMiss@@YAXXZ";
   summary_nodes[3].ExportNameUnmangled = L"HitGroup";
   summary_nodes[3].ExportNameMangled = L"HitGroup";
   for (i = 0; i < 4; i++)
      summary_nodes[i].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;

   raygen_subs[0] = &subs[3];
   none_subs[0] = NULL;

   summary.NumExportedFunctions = 4;
   summary.pSummaries = summary_nodes;
   summary.OverallFlags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;

   /* HelloWorld：局部根签名关联到光线生成着色器。 */
   summary_nodes[0].NumAssociatedSubobjects = 1;
   summary_nodes[0].ppAssociatedSubobjects = raygen_subs;
   summary_nodes[1].NumAssociatedSubobjects = 0;
   summary_nodes[1].ppAssociatedSubobjects = none_subs;
   summary_nodes[2].NumAssociatedSubobjects = 0;
   summary_nodes[2].ppAssociatedSubobjects = none_subs;
   summary_nodes[3].NumAssociatedSubobjects = 0;
   summary_nodes[3].ppAssociatedSubobjects = none_subs;

   CHECK(run_args(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 7,
                  subs, BOARD_DDI_BUILD) == 1);
   CHECK(res.reason == NULL);
   CHECK(desc.library_count == 1);
   CHECK(desc.libraries[0].subobject == &subs[0]);
   CHECK(desc.libraries[0].blob == library_header);
   CHECK(desc.libraries[0].size == 64);
   CHECK(desc.libraries[0].export_count == 3);
   CHECK(desc.libraries[0].exports == exports);
   CHECK(desc.hit_group_count == 1);
   CHECK(desc.hit_groups[0].subobject == &subs[1]);
   CHECK(desc.hit_groups[0].desc == &hit_group);
   CHECK(desc.hit_groups[0].desc->Type == D3D12DDI_HIT_GROUP_TYPE_TRIANGLES);
   CHECK(desc.hit_groups[0].desc->IntersectionShaderImport == NULL);
   CHECK(desc.has_shader_config);
   CHECK(desc.shader_config.subobject == &subs[2]);
   CHECK(desc.shader_config.payload_size == 16);
   CHECK(desc.shader_config.attribute_size == 8);
   CHECK(desc.local_root_signature_count == 1);
   CHECK(desc.local_root_signatures[0].subobject == &subs[3]);
   CHECK(desc.local_root_signatures[0].subobject_index == 3);
   CHECK(desc.local_root_signatures[0].handle.pDrvPrivate == &local_rs_object);
   CHECK(desc.global_root_signature_count == 1);
   CHECK(desc.global_root_signatures[0].subobject_index == 4);
   CHECK(desc.global_root_signatures[0].handle.pDrvPrivate == &global_rs_object);
   CHECK(desc.has_pipeline_config);
   CHECK(desc.pipeline_config.max_trace_recursion_depth == 1);
   /* 缺省层级 1.0：管线配置按 _0054 读，不读 Flags。 */
   CHECK(!desc.pipeline_config.has_flags);
   CHECK(desc.pipeline_config.flags == 0);
   CHECK(desc.summary == &summary);
   CHECK(desc.summary->NumExportedFunctions == 4);
   CHECK(desc.collection_count == 0);
   CHECK(desc.hit_groups[0].subobject_index == 1);

   /* SimpleLighting：局部根签名关联到命中组。 */
   summary_nodes[0].NumAssociatedSubobjects = 0;
   summary_nodes[0].ppAssociatedSubobjects = none_subs;
   summary_nodes[3].NumAssociatedSubobjects = 1;
   summary_nodes[3].ppAssociatedSubobjects = raygen_subs;

   CHECK(run_args(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 7,
                  subs, BOARD_DDI_BUILD) == 1);
   CHECK(desc.library_count == 1);
   CHECK(desc.hit_group_count == 1);
   CHECK(desc.summary == &summary);
   CHECK(desc.summary->pSummaries[3].NumAssociatedSubobjects == 1);
   CHECK(desc.summary->pSummaries[3].ppAssociatedSubobjects[0] ==
         desc.local_root_signatures[0].subobject);
   CHECK(desc.summary->pSummaries[0].NumAssociatedSubobjects == 0);

   /* 两个样例都不带配置子对象与节点掩码。 */
   CHECK(desc.has_node_mask == false);
   CHECK((unsigned)desc.config_flags == 0);
}

/* 每个子对象类型各一例，以及表外取值。 */
static void
case_subobject_types(void)
{
   struct d3d12_rtso_result res;
   D3D12DDI_STATE_SUBOBJECT_0054 sub;

   init_common_descs();

   /* 0 状态对象配置。 */
   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG;
   sub.pDesc = &object_config;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(res.reason == NULL);

   /* 1 全局根签名。 */
   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE;
   sub.pDesc = &global_rs;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.global_root_signature_count == 1);
   CHECK(desc.local_root_signature_count == 0);

   /* 2 局部根签名。 */
   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE;
   sub.pDesc = &local_rs;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.local_root_signature_count == 1);
   CHECK(desc.global_root_signature_count == 0);

   /* 3 节点掩码。 */
   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_NODE_MASK;
   sub.pDesc = &node_mask;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.has_node_mask);
   CHECK(desc.node_mask == 0);

   /* 5 DXIL 库。 */
   init_library_desc(0);
   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY;
   sub.pDesc = &library;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.library_count == 1);
   CHECK(desc.libraries[0].export_count == 0);
   CHECK(desc.libraries[0].exports == exports);

   /* 6 已有集合（只在可执行状态对象里收）。 */
   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION;
   sub.pDesc = &collection;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.collection_count == 1);
   CHECK(desc.collections[0].handle.pDrvPrivate == &collection_object);
   CHECK(desc.collections[0].export_count == 0);

   /* 9 着色器配置。 */
   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG;
   sub.pDesc = &shader_config;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.has_shader_config);

   /* 10 管线配置：层级 1.0 按 _0054 读；层级 1.1 时 0118 档按 _0075 读。 */
   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG;
   sub.pDesc = &pipeline_config_0075;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.has_pipeline_config);
   CHECK(!desc.pipeline_config.has_flags);
   run_rt_tier = TIER_1_1;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.pipeline_config.has_flags);
   run_rt_tier = TIER_1_0;

   /* 11 命中组。 */
   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP;
   sub.pDesc = &hit_group;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.hit_group_count == 1);

   /* 0x100000 函数摘要（导出个数 0 时摘要表可以为空）。 */
   summary.NumExportedFunctions = 0;
   summary.pSummaries = NULL;
   summary.OverallFlags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY;
   sub.pDesc = &summary;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.summary == &summary);

   /* 7 与 8：API 一层才有的两种关联子对象，原因串写明运行时把它折算进摘要。 */
   sub.Type = (D3D12DDI_STATE_SUBOBJECT_TYPE)7;
   sub.pDesc = &local_rs;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(res.subobject == &sub);
   CHECK(res.subobject_index == 0);
   CHECK(strstr(res.reason, "type 7") != NULL);
   CHECK(strstr(res.reason, "API-only") != NULL);
   CHECK(strstr(res.reason, "shader export summary") != NULL);

   sub.Type = (D3D12DDI_STATE_SUBOBJECT_TYPE)8;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "type 8") != NULL);
   CHECK(strstr(res.reason, "API-only") != NULL);

   /* 12：API 一层的 RAYTRACING_PIPELINE_CONFIG1，DDI 一层没有这个取值。 */
   sub.Type = (D3D12DDI_STATE_SUBOBJECT_TYPE)12;
   sub.pDesc = &pipeline_config_0075;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "type 0xc") != NULL);
   CHECK(strstr(res.reason, "not a raytracing state subobject type") != NULL);

   /* 0x100001：摘要之后的下一个取值。 */
   sub.Type = (D3D12DDI_STATE_SUBOBJECT_TYPE)0x100001;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "type 0x100001") != NULL);

   /* 13 与 31：图形与可执行状态对象的子对象。 */
   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_WORK_GRAPH;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "graphics or executable") != NULL);

   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_SERIALIZED_ROOT_SIGNATURE;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "type 31") != NULL);
}

/* 描述指针为空、第二份摘要，以及两处不合格的序号。 */
static void
case_bad_subobjects(void)
{
   struct d3d12_rtso_result res;
   D3D12DDI_STATE_SUBOBJECT_0054 subs[2];

   init_common_descs();

   /* 子对象的描述指针为空。 */
   subs[0].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY;
   subs[0].pDesc = NULL;
   CHECK(run_args(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 1,
                  subs, BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(res.subobject == &subs[0]);
   CHECK(res.subobject_index == 0);
   CHECK(strstr(res.reason, "subobject 0") != NULL);
   CHECK(strstr(res.reason, "NULL pDesc") != NULL);
   CHECK(strstr(res.reason, "type 0x5") != NULL);

   /* 第二份函数摘要：序号与指针都指到第二个子对象。 */
   summary.NumExportedFunctions = 0;
   summary.pSummaries = NULL;
   subs[0].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY;
   subs[0].pDesc = &summary;
   subs[1] = subs[0];
   CHECK(run_args(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 2,
                  subs, BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(res.subobject == &subs[1]);
   CHECK(res.subobject_index == 1);
   CHECK(strstr(res.reason, "second shader export summary") != NULL);

   /* 摘要的导出表为空指针而个数不为 0。 */
   summary.NumExportedFunctions = 1;
   summary.pSummaries = NULL;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &subs[0],
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "NumExportedFunctions 1") != NULL);

   /* 两份全局根签名都收下，第二份的序号是 1。 */
   subs[0].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE;
   subs[0].pDesc = &global_rs;
   subs[1] = subs[0];
   CHECK(run_args(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 2,
                  subs, BOARD_DDI_BUILD) == 1);
   CHECK(desc.global_root_signature_count == 2);
   CHECK(desc.global_root_signatures[1].subobject_index == 1);
   CHECK(desc.global_root_signatures[1].subobject == &subs[1]);
}

/* 命中组的类型与相交着色器。 */
static void
case_hit_groups(void)
{
   struct d3d12_rtso_result res;
   D3D12DDI_STATE_SUBOBJECT_0054 sub;

   init_common_descs();
   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP;
   sub.pDesc = &hit_group;

   /* 0 三角形组不带相交着色器：收下。 */
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.hit_group_count == 1);

   /* 1 程序化组带相交着色器：收下。 */
   hit_group.Type = D3D12DDI_HIT_GROUP_TYPE_PROCEDURAL_PRIMITIVE;
   hit_group.IntersectionShaderImport = L"RayIntersection";
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.hit_groups[0].desc->Type ==
         D3D12DDI_HIT_GROUP_TYPE_PROCEDURAL_PRIMITIVE);

   /* 2 表外类型。 */
   hit_group.Type = (D3D12DDI_HIT_GROUP_TYPE)2;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "Type 2") != NULL);
   CHECK(strstr(res.reason, "not a hit group type") != NULL);

   /* 三角形组带相交着色器。 */
   hit_group.Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "triangle hit group") != NULL);
   CHECK(strstr(res.reason, "cannot have one") != NULL);

   /* 程序化组缺相交着色器。 */
   hit_group.Type = D3D12DDI_HIT_GROUP_TYPE_PROCEDURAL_PRIMITIVE;
   hit_group.IntersectionShaderImport = NULL;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "procedural hit group") != NULL);
   CHECK(strstr(res.reason, "needs one") != NULL);

   /* 名字为空。 */
   hit_group.Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   hit_group.HitGroupExport = NULL;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "NULL HitGroupExport") != NULL);
}

/* 着色器配置的属性与管线配置的深度、两版管线配置。 */
static void
case_configs(void)
{
   struct d3d12_rtso_result res;
   D3D12DDI_STATE_SUBOBJECT_0054 sub;

   init_common_descs();
   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG;
   sub.pDesc = &shader_config;

   /* 属性 32 是上限，36 拒绝；载荷没有上限。 */
   shader_config.MaxAttributeSizeInBytes = 32;
   shader_config.MaxPayloadSizeInBytes = 4096;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.shader_config.attribute_size == 32);
   CHECK(desc.shader_config.payload_size == 4096);

   shader_config.MaxAttributeSizeInBytes = 36;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "MaxAttributeSizeInBytes 36") != NULL);
   CHECK(strstr(res.reason, "32-byte limit") != NULL);

   /* 深度 31 是上限，32 拒绝。 */
   shader_config.MaxAttributeSizeInBytes = 8;
   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG;
   sub.pDesc = &pipeline_config_0075;
   pipeline_config_0075.MaxTraceRecursionDepth = 31;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.pipeline_config.max_trace_recursion_depth == 31);

   pipeline_config_0075.MaxTraceRecursionDepth = 32;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "MaxTraceRecursionDepth 32") != NULL);
   CHECK(strstr(res.reason, "limit of 31") != NULL);

   /* 层级 1.1 时 0075 及以后的构建按带 Flags 的那版读，更早的按 4 字节的那版；层级
    * 1.0 与 0 一律按 4 字节的那版读。 */
   CHECK(d3d12_rtso_pipeline_config_has_flags(D3D12DDI_BUILD_VERSION_0054,
                                              TIER_1_1) == false);
   CHECK(d3d12_rtso_pipeline_config_has_flags(D3D12DDI_BUILD_VERSION_0075,
                                              TIER_1_1) == true);
   CHECK(d3d12_rtso_pipeline_config_has_flags(D3D12DDI_BUILD_VERSION_0118,
                                              TIER_1_1) == true);
   /* 适配器回答 1.2 时同 1.1：判据是层级不低于 1.1。 */
   CHECK(d3d12_rtso_pipeline_config_has_flags(D3D12DDI_BUILD_VERSION_0054,
                                              TIER_1_2) == false);
   CHECK(d3d12_rtso_pipeline_config_has_flags(D3D12DDI_BUILD_VERSION_0075,
                                              TIER_1_2) == true);
   CHECK(d3d12_rtso_pipeline_config_has_flags(D3D12DDI_BUILD_VERSION_0118,
                                              TIER_1_2) == true);
   CHECK(d3d12_rtso_pipeline_config_has_flags(D3D12DDI_BUILD_VERSION_0075,
                                              TIER_1_0) == false);
   CHECK(d3d12_rtso_pipeline_config_has_flags(D3D12DDI_BUILD_VERSION_0118,
                                              TIER_1_0) == false);
   CHECK(d3d12_rtso_pipeline_config_has_flags(
            D3D12DDI_BUILD_VERSION_0118,
            (unsigned)D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED) == false);

   pipeline_config_0054.MaxTraceRecursionDepth = 2;
   sub.pDesc = &pipeline_config_0054;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 D3D12DDI_BUILD_VERSION_0054) == 1);
   CHECK(desc.has_pipeline_config);
   CHECK(desc.pipeline_config.has_flags == false);
   CHECK(desc.pipeline_config.flags == 0);
   CHECK(desc.pipeline_config.max_trace_recursion_depth == 2);

   /* 层级 1.0 不读 Flags：同一个 8 字节结构里写了 SKIP_TRIANGLES 也收下，标志按 0。 */
   pipeline_config_0075.MaxTraceRecursionDepth = 1;
   pipeline_config_0075.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_TRIANGLES;
   sub.pDesc = &pipeline_config_0075;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(!desc.pipeline_config.has_flags);
   CHECK(desc.pipeline_config.flags == 0);

   /* 层级 1.1：两个跳过图元的标志（DDI 只定义了这两位）收下并记进 flags。 */
   run_rt_tier = TIER_1_1;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(res.reason == NULL);
   CHECK(desc.pipeline_config.flags ==
         (unsigned)D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_TRIANGLES);

   pipeline_config_0075.Flags =
      D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.pipeline_config.flags ==
         (unsigned)D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_PROCEDURAL_PRIMITIVES);

   /* 两位同设互斥（等同于给每一次 TraceRay 都同时上两个互相排斥的光线标志）。 */
   pipeline_config_0075.Flags =
      (D3D12DDI_RAYTRACING_PIPELINE_FLAGS)(
         D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_TRIANGLES |
         D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_PROCEDURAL_PRIMITIVES);
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "Flags 0x300") != NULL);
   CHECK(strstr(res.reason, "mutually exclusive") != NULL);

   /* 不透明度微图 0x400 在 DDI 的枚举里（ALLOW_OPACITY_MICROMAPS_0110），是层级
    * 1.2 的标志：按名字收下，原值保留在 flags 里（换成 Vulkan 的 bit 24 由状态的建立
    * 入口做，不在这一层换）。 */
   pipeline_config_0075.Flags =
      D3D12DDI_RAYTRACING_PIPELINE_FLAG_ALLOW_OPACITY_MICROMAPS_0110;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(res.reason == NULL);
   CHECK(desc.pipeline_config.has_flags);
   CHECK(desc.pipeline_config.flags ==
         (unsigned)D3D12DDI_RAYTRACING_PIPELINE_FLAG_ALLOW_OPACITY_MICROMAPS_0110);
   CHECK(desc.pipeline_config.flags == 0x400u);

   /* 0x400 与两个跳过图元标志各同时置位：三个标志互不排斥，都收下，flags 保留两位
    * 的原值。 */
   pipeline_config_0075.Flags = (D3D12DDI_RAYTRACING_PIPELINE_FLAGS)(
      D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_TRIANGLES |
      D3D12DDI_RAYTRACING_PIPELINE_FLAG_ALLOW_OPACITY_MICROMAPS_0110);
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(res.reason == NULL);
   CHECK(desc.pipeline_config.flags == 0x500u);
   pipeline_config_0075.Flags = (D3D12DDI_RAYTRACING_PIPELINE_FLAGS)(
      D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_PROCEDURAL_PRIMITIVES |
      D3D12DDI_RAYTRACING_PIPELINE_FLAG_ALLOW_OPACITY_MICROMAPS_0110);
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(res.reason == NULL);
   CHECK(desc.pipeline_config.flags == 0x600u);

   /* 三位全设：0x400 不参与互斥判定，两个跳过图元的标志仍然互斥，按不合格拒绝（原因
    * 与只设两位时同一条）。 */
   pipeline_config_0075.Flags = (D3D12DDI_RAYTRACING_PIPELINE_FLAGS)(
      D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_TRIANGLES |
      D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_PROCEDURAL_PRIMITIVES |
      D3D12DDI_RAYTRACING_PIPELINE_FLAG_ALLOW_OPACITY_MICROMAPS_0110);
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "Flags 0x700") != NULL);
   CHECK(strstr(res.reason, "SKIP_TRIANGLES 0x100") != NULL);
   CHECK(strstr(res.reason, "SKIP_PROCEDURAL_PRIMITIVES 0x200") != NULL);
   CHECK(strstr(res.reason, "mutually exclusive") != NULL);

   /* 三位之外的位不是 DDI 的取值：0x80000000 按不合格拒绝，原因逐位名列出三位
    * （含 ALLOW_OPACITY_MICROMAPS_0110 0x400）。 */
   pipeline_config_0075.Flags = (D3D12DDI_RAYTRACING_PIPELINE_FLAGS)0x80000000u;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "Flags 0x80000000") != NULL);
   CHECK(strstr(res.reason, "not raytracing pipeline flags") != NULL);
   CHECK(strstr(res.reason, "ALLOW_OPACITY_MICROMAPS_0110 0x400") != NULL);

   /* 0x400 之外的表外位与 0x400 同时置位同样拒绝：0x80000000 | 0x400。 */
   pipeline_config_0075.Flags = (D3D12DDI_RAYTRACING_PIPELINE_FLAGS)(
      0x80000000u |
      (unsigned)D3D12DDI_RAYTRACING_PIPELINE_FLAG_ALLOW_OPACITY_MICROMAPS_0110);
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "Flags 0x80000400") != NULL);
   CHECK(strstr(res.reason, "not raytracing pipeline flags") != NULL);

   /* Flags 为 0 同样收下（开发板实测：层级 1.1 下 24 行子对象第 4 字节起的双字都是
    * 0x00000000）。 */
   pipeline_config_0075.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.pipeline_config.flags == 0);

   /* 适配器回答层级 1.2 时同 1.1：按 _0075 读、三位都收下，0x400 照原值保留。 */
   run_rt_tier = TIER_1_2;
   pipeline_config_0075.MaxTraceRecursionDepth = 1;
   pipeline_config_0075.Flags =
      D3D12DDI_RAYTRACING_PIPELINE_FLAG_ALLOW_OPACITY_MICROMAPS_0110;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(res.reason == NULL);
   CHECK(desc.pipeline_config.has_flags);
   CHECK(desc.pipeline_config.flags == 0x400u);

   run_rt_tier = TIER_1_0;
   pipeline_config_0075.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE;
}

/* 集合里引用集合、节点掩码与配置标志。 */
static void
case_collection_and_flags(void)
{
   struct d3d12_rtso_result res;
   D3D12DDI_STATE_SUBOBJECT_0054 sub;
   D3D12DDI_STATE_SUBOBJECT_0054 subs[2];
   D3D12DDI_STATE_OBJECT_CONFIG_0054 config_a;
   D3D12DDI_STATE_OBJECT_CONFIG_0054 config_b;

   init_common_descs();

   /* 集合里引用集合：拒绝。 */
   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION;
   sub.pDesc = &collection;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "collection cannot be made out of collections") != NULL);

   /* 同一个子对象在光追管线里收下。 */
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.collection_count == 1);

   /* 集合子对象的导出表为空指针而个数不为 0。 */
   collection.NumExports = 2;
   collection.pExports = NULL;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "NumExports 2") != NULL);

   /* 节点掩码 0 与 1 收下，2 拒绝；两个不一致的掩码拒绝。 */
   collection.NumExports = 0;
   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_NODE_MASK;
   sub.pDesc = &node_mask;
   node_mask.NodeMask = 1;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.has_node_mask);
   CHECK(desc.node_mask == 1);

   node_mask.NodeMask = 2;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "NodeMask 2") != NULL);
   CHECK(strstr(res.reason, "accepts 0 and 1") != NULL);

   node_mask.NodeMask = 0;
   subs[0].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_NODE_MASK;
   subs[0].pDesc = &node_mask;
   subs[1] = subs[0];
   CHECK(run_args(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 2,
                  subs, BOARD_DDI_BUILD) == 1);
   CHECK(desc.node_mask == 0);

   /* 配置标志：0、0x1 与 0x2 收下并累加进 config_flags（0x2 是层级 1.0 就有的
    * 集合标志，是否真正支持由建立集合的一侧判断），0x4（层级 1.1 的
    * AddToStateObject）与 0x5 按层级 1.1 的内容拒绝，0x8 按不合格拒绝。 */
   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG;
   sub.pDesc = &object_config;

   object_config.Flags = D3D12DDI_STATE_OBJECT_FLAG_NONE;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK((unsigned)desc.config_flags == 0);

   object_config.Flags =
      D3D12DDI_STATE_OBJECT_FLAG_ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK((unsigned)desc.config_flags == 1);

   /* 0x2 收下并累加进 config_flags：它表示集合的导出可以被容器状态对象的其余
    * 部分调用，是层级 1.0 的集合标志。 */
   object_config.Flags =
      D3D12DDI_STATE_OBJECT_FLAG_ALLOW_EXTERNAL_DEPENDENCIES_ON_LOCAL_DEFINITIONS;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(res.reason == NULL);
   CHECK(res.code == D3D12_RTSO_OK);
   CHECK((unsigned)desc.config_flags == 2);

   /* 两个集合标志同时给时按位累加。 */
   object_config.Flags = (D3D12DDI_STATE_OBJECT_FLAGS)0x3;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK((unsigned)desc.config_flags == 3);

   /* 两个配置子对象各带一位，结果是两位之和。 */
   config_a.Flags =
      D3D12DDI_STATE_OBJECT_FLAG_ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS;
   config_b.Flags =
      D3D12DDI_STATE_OBJECT_FLAG_ALLOW_EXTERNAL_DEPENDENCIES_ON_LOCAL_DEFINITIONS;
   subs[0].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG;
   subs[0].pDesc = &config_a;
   subs[1].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG;
   subs[1].pDesc = &config_b;
   CHECK(run_args(&res, D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 2, subs,
                  BOARD_DDI_BUILD) == 1);
   CHECK((unsigned)desc.config_flags == 3);

   object_config.Flags = D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_NOTIMPL);
   CHECK(strstr(res.reason, "ALLOW_STATE_OBJECT_ADDITIONS") != NULL);
   CHECK(strstr(res.reason, "tier 1.1") != NULL);
   CHECK(strstr(res.reason, "the adapter answers tier 10") != NULL);

   /* 0x5 = 0x1 | 0x4：层级 1.0 的一位加上层级 1.1 的一位，仍按层级 1.1 拒绝。 */
   object_config.Flags = (D3D12DDI_STATE_OBJECT_FLAGS)0x5;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_NOTIMPL);
   CHECK(strstr(res.reason, "Flags 0x5") != NULL);
   CHECK(strstr(res.reason, "ALLOW_STATE_OBJECT_ADDITIONS") != NULL);

   object_config.Flags = (D3D12DDI_STATE_OBJECT_FLAGS)0x8;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "Flags 0x8") != NULL);
   CHECK(strstr(res.reason, "not state object flags") != NULL);

   /* 层级 1.1：0x4 收下并记进 allow_additions（光追管线与集合都收，含义由建立的
    * 一侧区分）；0x5 同样收下，config_flags 累加两位；0x8 仍按不合格拒绝。 */
   run_rt_tier = TIER_1_1;
   object_config.Flags = D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(res.reason == NULL);
   CHECK((unsigned)desc.config_flags == 4);
   CHECK(desc.allow_additions);

   object_config.Flags = (D3D12DDI_STATE_OBJECT_FLAGS)0x5;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK((unsigned)desc.config_flags == 5);
   CHECK(desc.allow_additions);

   /* 不带这一位的配置子对象不置 allow_additions。 */
   object_config.Flags =
      D3D12DDI_STATE_OBJECT_FLAG_ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK((unsigned)desc.config_flags == 1);
   CHECK(!desc.allow_additions);

   object_config.Flags = (D3D12DDI_STATE_OBJECT_FLAGS)0x8;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "Flags 0x8") != NULL);

   /* 适配器回答层级 1.2（后端报告光追管线时的缺省回答）时与 1.1 相同：0x4 收下并
    * 记进 allow_additions，0x8 仍按不合格拒绝——判据是层级不低于 1.1。 */
   run_rt_tier = TIER_1_2;
   object_config.Flags = D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(res.reason == NULL);
   CHECK((unsigned)desc.config_flags == 4);
   CHECK(desc.allow_additions);
   object_config.Flags = (D3D12DDI_STATE_OBJECT_FLAGS)0x8;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   run_rt_tier = TIER_1_0;

   /* 两份掩码值相同的情形与导出摘要标志的透传。 */
   init_common_descs();
   summary_nodes[0].ExportNameUnmangled = L"RayGen";
   summary_nodes[0].ExportNameMangled = L"?RayGen@@YAXXZ";
   summary_nodes[0].NumAssociatedSubobjects = 0;
   summary_nodes[0].ppAssociatedSubobjects = NULL;
   summary_nodes[0].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_UNRESOLVED_RESOURCE_BINDINGS;
   summary_nodes[1] = summary_nodes[0];
   summary_nodes[1].ExportNameUnmangled = L"RayMiss";
   summary_nodes[1].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_UNRESOLVED_FUNCTIONS;
   summary_nodes[2] = summary_nodes[0];
   summary_nodes[2].ExportNameUnmangled = L"RayClosestHit";
   summary_nodes[2].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_UNRESOLVED_ASSOCIATIONS;
   summary_nodes[3] = summary_nodes[0];
   summary_nodes[3].ExportNameUnmangled = L"HitGroup";
   summary_nodes[3].Flags = (D3D12DDI_EXPORT_SUMMARY_FLAGS)0x8;
   summary.NumExportedFunctions = 4;
   summary.pSummaries = summary_nodes;
   summary.OverallFlags = (D3D12DDI_EXPORT_SUMMARY_FLAGS)0xf;

   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY;
   sub.pDesc = &summary;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.summary->NumExportedFunctions == 4);
   CHECK((unsigned)desc.summary->pSummaries[0].Flags == 1);
   CHECK((unsigned)desc.summary->pSummaries[1].Flags == 2);
   CHECK((unsigned)desc.summary->pSummaries[2].Flags == 4);
   CHECK((unsigned)desc.summary->pSummaries[3].Flags == 8);
   CHECK((unsigned)desc.summary->OverallFlags == 0xf);
}

/* DXIL 库的两种形态（容器与程序）、空码流、导出表与上限。 */
static void
case_libraries(void)
{
   struct d3d12_rtso_result res;
   D3D12DDI_STATE_SUBOBJECT_0054 sub;
   D3D12DDI_STATE_SUBOBJECT_0054 limit_subs[257];
   D3D12DDI_DXIL_LIBRARY_DESC_0054 many;
   unsigned i;

   init_common_descs();
   sub.Type = D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY;
   sub.pDesc = &library;

   /* 两种头都不是：首个双字是 'DXIL'（不是 'DXBC'），第 8 字节起是 0（不是程序头的
    * 'DXIL'）。原因写出首个双字与第 8 字节的双字，长度无从读起。 */
   init_library(D3D12_DXIL_FOURCC, 64);
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(res.subobject == &sub && res.subobject_index == 0);
   CHECK(strstr(res.reason, "is neither a DXBC container nor a DXIL program") !=
         NULL);
   CHECK(strstr(res.reason, "first dword 0x4c495844") != NULL);
   CHECK(strstr(res.reason, "dword at byte 8 0x00000000") != NULL);
   CHECK(strstr(res.reason, "length unknown") != NULL);

   /* 容器形态：总大小小于 32 字节的头。原因写出形态、首个双字与长度。 */
   init_library(D3D12_DXBC_FOURCC, 16);
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "is a DXBC container (first dword 0x43425844) of "
                            "16 bytes") != NULL);
   CHECK(strstr(res.reason, "smaller than its 32-byte header") != NULL);

   /* 容器形态：总大小超过 64 MiB。 */
   init_library(D3D12_DXBC_FOURCC, D3D12_RTSO_LIBRARY_MAX + 1u);
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "of 67108865 bytes") != NULL);
   CHECK(strstr(res.reason, "above the 67108864-byte limit") != NULL);

   /* 容器形态：上限 64 MiB 本身收下。 */
   init_library(D3D12_DXBC_FOURCC, D3D12_RTSO_LIBRARY_MAX);
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.libraries[0].form == D3D12_RTSO_LIBRARY_CONTAINER);
   CHECK(desc.libraries[0].size == D3D12_RTSO_LIBRARY_MAX);

   /* 程序形态，开发板实测：运行时交给 DXIL_LIBRARY 子对象的码流首个双字是
    * 0x00060063（种类 6 的库、着色器模型 6.3）。其余几项取探针库 rtp_lib 的 DXIL
    * 部分：以双字计的长度 1930（7720 字节）、第 8 字节起 'DXIL'。收下后形态记为程序，
    * 长度是 7720 字节，码流指针原样。 */
   init_program(0x00060063u, 1930u, D3D12_DXIL_FOURCC);
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(res.reason == NULL);
   CHECK(desc.library_count == 1);
   CHECK(desc.libraries[0].form == D3D12_RTSO_LIBRARY_PROGRAM);
   CHECK(desc.libraries[0].blob == library_header);
   CHECK(desc.libraries[0].size == 7720u);
   CHECK(desc.libraries[0].subobject_index == 0);

   /* 程序形态：只有 24 字节程序头的最短程序（6 个双字）收下。 */
   init_program(0x00060063u, 6u, D3D12_DXIL_FOURCC);
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.libraries[0].size == 24u);

   /* 程序形态：长度 5 个双字（20 字节），小于 24 字节的程序头。 */
   init_program(0x00060063u, 5u, D3D12_DXIL_FOURCC);
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "DXIL library subobject 0 is a DXIL program (first "
                            "dword 0x00060063) of 20 bytes, smaller than its "
                            "24-byte header") != NULL);

   /* 程序形态：长度 0 个双字。 */
   init_program(0x00060063u, 0u, D3D12_DXIL_FOURCC);
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(strstr(res.reason, "of 0 bytes, smaller than its 24-byte header") != NULL);

   /* 程序形态：长度正好 64 MiB（16777216 个双字）收下，多一个双字拒绝。 */
   init_program(0x00060063u, D3D12_RTSO_LIBRARY_MAX / 4u, D3D12_DXIL_FOURCC);
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.libraries[0].size == D3D12_RTSO_LIBRARY_MAX);
   init_program(0x00060063u, D3D12_RTSO_LIBRARY_MAX / 4u + 1u, D3D12_DXIL_FOURCC);
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(strstr(res.reason, "is a DXIL program (first dword 0x00060063) of "
                            "67108868 bytes, above the 67108864-byte limit") !=
         NULL);

   /* 程序形态：长度字段为 0xffffffff 个双字，折成字节超过 32 位，原因里的长度按 64 位
    * 写出，不回绕成小数。 */
   init_program(0x00060063u, 0xffffffffu, D3D12_DXIL_FOURCC);
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(strstr(res.reason, "of 17179869180 bytes, above the 67108864-byte "
                            "limit") != NULL);

   /* 程序形态的种类不在本头核对：种类 5（计算）的程序头照样收下，种类由翻译时的
    * d3d12_dxil_program_read 按库的种类 6 拒绝，两种形态同一处。 */
   init_program(0x00050065u, 1930u, D3D12_DXIL_FOURCC);
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 1);
   CHECK(desc.libraries[0].form == D3D12_RTSO_LIBRARY_PROGRAM);

   /* 空码流、导出表为空指针。 */
   init_library_desc(3);
   library.pDXILLibrary = NULL;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "NULL pDXILLibrary") != NULL);

   init_library_desc(3);
   library.pExports = NULL;
   CHECK(run_one(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, &sub,
                 BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "NumExports 3") != NULL);
   CHECK(strstr(res.reason, "NULL pExports") != NULL);

   /* 每类 256 的上限：256 份收下，第 257 份拒绝并写出序号与上限。 */
   init_library_desc(0);
   many.pDXILLibrary = (const UINT *)library_header;
   many.NumExports = 0;
   many.pExports = NULL;
   for (i = 0; i < 257; i++) {
      limit_subs[i].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY;
      limit_subs[i].pDesc = &many;
   }

   CHECK(run_args(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 256,
                  limit_subs, BOARD_DDI_BUILD) == 1);
   CHECK(desc.library_count == 256);
   CHECK(desc.libraries[255].subobject_index == 255);

   CHECK(run_args(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 257,
                  limit_subs, BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(res.subobject == &limit_subs[256]);
   CHECK(res.subobject_index == 256);
   CHECK(strstr(res.reason, "is library 257") != NULL);
   CHECK(strstr(res.reason, "at most 256") != NULL);
}

/* ---- 导出与关联 ---- */

/* 子对象表按下面的序号放，用例按需传个数：样例用前七个，拒绝用例另加第二份局部根
 * 签名、第二份着色器配置、已有集合与第二份 DXIL 库。 */
#define SUB_LIBRARY 0u
#define SUB_HIT_GROUP 1u
#define SUB_SHADER_CONFIG 2u
#define SUB_LOCAL_RS 3u
#define SUB_GLOBAL_RS 4u
#define SUB_PIPELINE_CONFIG 5u
#define SUB_SUMMARY 6u
#define SUB_LOCAL_RS_OTHER 7u
#define SUB_SHADER_CONFIG_OTHER 8u
#define SUB_COLLECTION 9u
#define SUB_LIBRARY_OTHER 10u
#define SUB_PIPELINE_CONFIG_OTHER 11u

/* 两个样例的子对象组合：DXIL 库、命中组、着色器配置、局部根签名、全局根签名、管线
 * 配置、函数摘要，与两份 .cpp 的建法相同。第二份 DXIL 库默认不带导出表。 */
static void
init_case_subobjects(D3D12DDI_STATE_SUBOBJECT_0054 *subs)
{
   init_library_header(library_other_header, D3D12_DXBC_FOURCC, 64);
   library_other.pDXILLibrary = (const UINT *)library_other_header;
   library_other.NumExports = 0;
   library_other.pExports = NULL;

   subs[SUB_LIBRARY].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY;
   subs[SUB_LIBRARY].pDesc = &library;
   subs[SUB_HIT_GROUP].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP;
   subs[SUB_HIT_GROUP].pDesc = &hit_group;
   subs[SUB_SHADER_CONFIG].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG;
   subs[SUB_SHADER_CONFIG].pDesc = &shader_config;
   subs[SUB_LOCAL_RS].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE;
   subs[SUB_LOCAL_RS].pDesc = &local_rs;
   subs[SUB_GLOBAL_RS].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE;
   subs[SUB_GLOBAL_RS].pDesc = &global_rs;
   subs[SUB_PIPELINE_CONFIG].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG;
   subs[SUB_PIPELINE_CONFIG].pDesc = &pipeline_config_0075;
   subs[SUB_SUMMARY].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY;
   subs[SUB_SUMMARY].pDesc = &summary;
   subs[SUB_LOCAL_RS_OTHER].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE;
   subs[SUB_LOCAL_RS_OTHER].pDesc = &local_rs_other;
   subs[SUB_SHADER_CONFIG_OTHER].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG;
   subs[SUB_SHADER_CONFIG_OTHER].pDesc = &shader_config_other;
   subs[SUB_COLLECTION].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION;
   subs[SUB_COLLECTION].pDesc = &collection;
   subs[SUB_LIBRARY_OTHER].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY;
   subs[SUB_LIBRARY_OTHER].pDesc = &library_other;
   subs[SUB_PIPELINE_CONFIG_OTHER].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG;
   subs[SUB_PIPELINE_CONFIG_OTHER].pDesc = &pipeline_config_other;
}

/* 摘要的四个导出：光线生成、最近命中、未命中、命中组。命中组不是 DXIL 函数，修饰名
 * 与未修饰名相同。 */
static void
init_sample_nodes(void)
{
   unsigned i;

   memset(summary_nodes, 0, sizeof(summary_nodes));
   summary_nodes[0].ExportNameUnmangled = L"RayGen";
   summary_nodes[0].ExportNameMangled = L"?RayGen@@YAXXZ";
   summary_nodes[1].ExportNameUnmangled = L"RayClosestHit";
   summary_nodes[1].ExportNameMangled = L"?RayClosestHit@@YAXXZ";
   summary_nodes[2].ExportNameUnmangled = L"RayMiss";
   summary_nodes[2].ExportNameMangled = L"?RayMiss@@YAXXZ";
   summary_nodes[3].ExportNameUnmangled = L"HitGroup";
   summary_nodes[3].ExportNameMangled = L"HitGroup";
   for (i = 0; i < 4; i++)
      summary_nodes[i].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   summary.NumExportedFunctions = 4;
   summary.pSummaries = summary_nodes;
   summary.OverallFlags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
}

/* 三项通用关联：着色器配置、管线配置、全局根签名；光线生成另加局部根签名。关联数组
 * 由 assoc_plain、assoc_raygen 两个全局数组交给摘要结点，指向用例里的子对象表。 */
static const D3D12DDI_STATE_SUBOBJECT_0054 *assoc_plain[3];
static const D3D12DDI_STATE_SUBOBJECT_0054 *assoc_raygen[4];

static void
init_sample_assoc(const D3D12DDI_STATE_SUBOBJECT_0054 *subs)
{
   assoc_plain[0] = &subs[SUB_SHADER_CONFIG];
   assoc_plain[1] = &subs[SUB_PIPELINE_CONFIG];
   assoc_plain[2] = &subs[SUB_GLOBAL_RS];
   assoc_raygen[0] = &subs[SUB_LOCAL_RS];
   assoc_raygen[1] = &subs[SUB_SHADER_CONFIG];
   assoc_raygen[2] = &subs[SUB_PIPELINE_CONFIG];
   assoc_raygen[3] = &subs[SUB_GLOBAL_RS];
}

/* 四个导出都挂三项通用关联，光线生成另挂局部根签名（HelloWorld 的组合）。 */
static void
init_sample_assoc_plain(void)
{
   unsigned i;

   for (i = 0; i < 4; i++) {
      summary_nodes[i].NumAssociatedSubobjects = 3;
      summary_nodes[i].ppAssociatedSubobjects = assoc_plain;
   }
   summary_nodes[0].NumAssociatedSubobjects = 4;
   summary_nodes[0].ppAssociatedSubobjects = assoc_raygen;
}

/* 解析加关联一次运行完。 */
static int
run_sample(struct d3d12_rtso_result *result, D3D12DDI_STATE_OBJECT_TYPE type,
           unsigned count, D3D12DDI_STATE_SUBOBJECT_0054 *subs)
{
   if (!run_args(result, type, count, subs, BOARD_DDI_BUILD))
      return 0;
   return d3d12_rtso_export_assoc(&desc, result);
}

/* 两个样例的关联组合：HelloWorld 把局部根签名关联到光线生成，SimpleLighting 关联到
 * 命中组（运行时把它一并折到组内的最近命中着色器上）。 */
static void
case_export_assoc(void)
{
   struct d3d12_rtso_result res;
   D3D12DDI_STATE_SUBOBJECT_0054 subs[12];

   init_common_descs();
   init_case_subobjects(subs);
   init_sample_nodes();
   init_sample_assoc(subs);
   init_sample_assoc_plain();

   /* HelloWorld：命中组与未命中没有关联的局部根签名。 */
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 7,
                    subs) == 1);
   CHECK(res.reason == NULL);
   CHECK(res.code == D3D12_RTSO_OK);
   CHECK(desc.export_count == 4);
   CHECK(d3d12_rtso_wide_equal(desc.exports[0].name, L"RayGen"));
   CHECK(d3d12_rtso_wide_equal(desc.exports[0].mangled, L"?RayGen@@YAXXZ"));
   CHECK(desc.exports[0].local_root_signature == 0);
   CHECK(desc.exports[0].global_root_signature == 0);
   CHECK(desc.exports[0].has_shader_config);
   CHECK(desc.exports[0].has_pipeline_config);
   CHECK(desc.exports[0].library == 0);
   CHECK(desc.exports[0].library_export == &exports[0]);
   CHECK(desc.exports[0].collection == D3D12_RTSO_NONE);
   CHECK(desc.exports[0].stage == D3D12_RTSO_STAGE_UNKNOWN);
   CHECK(desc.exports[1].local_root_signature == D3D12_RTSO_NONE);
   CHECK(desc.exports[2].local_root_signature == D3D12_RTSO_NONE);
   CHECK(desc.exports[1].library == 0);
   CHECK(desc.exports[1].library_export == &exports[1]);
   CHECK(desc.exports[2].library_export == &exports[2]);
   /* 命中组的导出由 HIT_GROUP 子对象定义，不在库的导出表里。 */
   CHECK(desc.exports[3].library == D3D12_RTSO_NONE);
   CHECK(desc.exports[3].library_export == NULL);
   CHECK(desc.exports[3].collection == D3D12_RTSO_NONE);
   CHECK(desc.hit_groups[0].export_index == 3);
   CHECK(desc.hit_groups[0].closest_hit == 1);
   CHECK(desc.hit_groups[0].any_hit == D3D12_RTSO_NONE);
   CHECK(desc.hit_groups[0].intersection == D3D12_RTSO_NONE);

   /* SimpleLighting：局部根签名关联到命中组，组内的最近命中着色器同样是这一份。 */
   summary_nodes[0].NumAssociatedSubobjects = 3;
   summary_nodes[0].ppAssociatedSubobjects = assoc_plain;
   summary_nodes[1].NumAssociatedSubobjects = 4;
   summary_nodes[1].ppAssociatedSubobjects = assoc_raygen;
   summary_nodes[3].NumAssociatedSubobjects = 4;
   summary_nodes[3].ppAssociatedSubobjects = assoc_raygen;

   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 7,
                    subs) == 1);
   CHECK(res.reason == NULL);
   CHECK(desc.exports[3].local_root_signature == 0);
   CHECK(desc.exports[1].local_root_signature == 0);
   CHECK(desc.hit_groups[0].export_index == 3);
   CHECK(desc.hit_groups[0].closest_hit == 1);

   /* 命中组自己没有关联而组内着色器关联同一份局部根签名：收下，判据取组内着色器。 */
   summary_nodes[3].NumAssociatedSubobjects = 3;
   summary_nodes[3].ppAssociatedSubobjects = assoc_plain;
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 7,
                    subs) == 1);
   CHECK(res.reason == NULL);
   CHECK(desc.exports[3].local_root_signature == D3D12_RTSO_NONE);
   CHECK(desc.exports[1].local_root_signature == 0);
   CHECK(desc.hit_groups[0].closest_hit == 1);

   /* 集合可以带未解析的导出：关联照收，留给引用它的光追管线。 */
   init_sample_nodes();
   init_sample_assoc_plain();
   summary_nodes[1].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_UNRESOLVED_FUNCTIONS;
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 7, subs) == 1);
   CHECK(res.reason == NULL);
   CHECK(desc.export_count == 4);

   /* 光追管线的导出来自已有集合时按集合的导出表认（子对象表加上集合）。 */
   init_common_descs();
   init_case_subobjects(subs);
   init_sample_nodes();
   init_sample_assoc(subs);
   init_sample_assoc_plain();
   summary_nodes[4].ExportNameUnmangled = L"MissFromCollection";
   summary_nodes[4].ExportNameMangled = L"MissFromCollection";
   summary_nodes[4].NumAssociatedSubobjects = 3;
   summary_nodes[4].ppAssociatedSubobjects = assoc_plain;
   summary.NumExportedFunctions = 5;
   collection_export[0].Name = L"MissFromCollection";
   collection_export[0].ExportToRename = NULL;
   collection_export[0].Flags = D3D12DDI_EXPORT_FLAG_NONE;
   collection.NumExports = 1;
   collection.pExports = collection_export;

   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 10,
                    subs) == 1);
   CHECK(res.reason == NULL);
   CHECK(desc.exports[4].collection == 0);
   CHECK(desc.exports[4].library == D3D12_RTSO_NONE);
   CHECK(desc.exports[4].library_export == NULL);

   /* 集合的导出表为 0（全部导出都被交出）时认不出名字，但仍然接受。 */
   collection.NumExports = 0;
   collection.pExports = NULL;
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 10,
                    subs) == 1);
   CHECK(desc.exports[4].collection == 0);

   /* 库的导出表为 0 时导出名就是库内名，三个函数挂在库上。 */
   summary.NumExportedFunctions = 4;
   library.NumExports = 0;
   library.pExports = NULL;
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 7,
                    subs) == 1);
   CHECK(desc.exports[0].library == 0);
   CHECK(desc.exports[0].library_export == NULL);
   CHECK(desc.exports[2].library == 0);

   /* 没有摘要子对象时导出表为空；没有命中组时不影响其他子对象。 */
   init_common_descs();
   init_case_subobjects(subs);
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 1, subs) == 1);
   CHECK(res.reason == NULL);
   CHECK(desc.export_count == 0);
}

/* 关联与名字的拒绝，以及改名导出。 */
static void
case_export_rejections(void)
{
   struct d3d12_rtso_result res;
   D3D12DDI_STATE_SUBOBJECT_0054 subs[12];
   const D3D12DDI_STATE_SUBOBJECT_0054 *two_lrs[2];
   const D3D12DDI_STATE_SUBOBJECT_0054 *one[1];
   const D3D12DDI_STATE_SUBOBJECT_0054 *other_lrs[4];
   unsigned i;

   /* 摘要缺导出：库交出的名字在摘要里没有结点。 */
   init_common_descs();
   init_case_subobjects(subs);
   init_sample_nodes();
   init_sample_assoc(subs);
   init_sample_assoc_plain();
   exports[1].Name = L"RayAnyHit";
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 7,
                    subs) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "\"RayAnyHit\"") != NULL);
   CHECK(strstr(res.reason, "is not in the function summary") != NULL);
   CHECK(strstr(res.reason, "DXIL library subobject 0") != NULL);

   /* 一个导出关联了两个同类子对象：两个局部根签名、两个着色器配置。 */
   init_common_descs();
   init_case_subobjects(subs);
   init_sample_nodes();
   init_sample_assoc(subs);
   init_sample_assoc_plain();
   two_lrs[0] = &subs[SUB_LOCAL_RS];
   two_lrs[1] = &subs[SUB_LOCAL_RS_OTHER];
   summary_nodes[0].NumAssociatedSubobjects = 2;
   summary_nodes[0].ppAssociatedSubobjects = two_lrs;
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 8,
                    subs) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "\"RayGen\"") != NULL);
   CHECK(strstr(res.reason, "two local root signatures") != NULL);
   CHECK(strstr(res.reason, "subobject 3 and 7") != NULL);

   two_lrs[0] = &subs[SUB_SHADER_CONFIG];
   two_lrs[1] = &subs[SUB_SHADER_CONFIG_OTHER];
   summary_nodes[0].NumAssociatedSubobjects = 3;
   summary_nodes[0].ppAssociatedSubobjects = assoc_raygen;
   summary_nodes[1].NumAssociatedSubobjects = 2;
   summary_nodes[1].ppAssociatedSubobjects = two_lrs;
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 9,
                    subs) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "\"RayClosestHit\"") != NULL);
   /* 两份着色器配置按取值比：第二份（载荷 32、属性 0）与状态对象的那一份（16、8）
    * 不同，按不一致拒绝。 */
   CHECK(strstr(res.reason, "uses a shader config subobject (max payload 32, "
                            "max attribute 0)") != NULL);
   CHECK(strstr(res.reason, "have to match") != NULL);

   /* 着色器配置与管线配置在整个状态对象里一致：不一致时拒绝。 */
   one[0] = &subs[SUB_SHADER_CONFIG_OTHER];
   summary_nodes[1].NumAssociatedSubobjects = 1;
   summary_nodes[1].ppAssociatedSubobjects = one;
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 9,
                    subs) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "max payload 32") != NULL);
   CHECK(strstr(res.reason, "subobject 2") != NULL);
   CHECK(strstr(res.reason, "max payload 16") != NULL);

   one[0] = &subs[SUB_HIT_GROUP];
   summary_nodes[1].NumAssociatedSubobjects = 1;
   summary_nodes[1].ppAssociatedSubobjects = one;
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 9,
                    subs) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "type 0xb") != NULL);
   CHECK(strstr(res.reason, "cannot be associated with an export") != NULL);

   /* 未解析的导出只能在集合里。 */
   init_common_descs();
   init_case_subobjects(subs);
   init_sample_nodes();
   init_sample_assoc(subs);
   init_sample_assoc_plain();
   summary_nodes[2].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_UNRESOLVED_ASSOCIATIONS;
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 7,
                    subs) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "\"RayMiss\"") != NULL);
   CHECK(strstr(res.reason, "unresolved flags 0x4") != NULL);
   CHECK(strstr(res.reason, "only allowed in a collection") != NULL);

   /* 改名导出：ExportToRename 是库内名，Name 是新名，摘要按新名对上。 */
   init_common_descs();
   init_case_subobjects(subs);
   init_sample_nodes();
   init_sample_assoc(subs);
   init_sample_assoc_plain();
   exports[0].Name = L"RayGenRenamed";
   exports[0].ExportToRename = L"?RayGen@@YAXXZ";
   summary_nodes[0].ExportNameUnmangled = L"RayGenRenamed";
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 7,
                    subs) == 1);
   CHECK(res.reason == NULL);
   CHECK(desc.exports[0].library_export == &exports[0]);
   CHECK(desc.exports[0].library_export->ExportToRename != NULL);
   CHECK(d3d12_rtso_wide_equal(
      d3d12_rtso_library_name(desc.exports[0].library_export),
      L"?RayGen@@YAXXZ"));

   /* 同一个导出名出现在两个库里：拒绝并写出两个库的序号。 */
   init_common_descs();
   init_case_subobjects(subs);
   init_sample_nodes();
   init_sample_assoc(subs);
   init_sample_assoc_plain();
   exports_other[0].Name = L"RayGen";
   exports_other[0].ExportToRename = NULL;
   exports_other[0].Flags = D3D12DDI_EXPORT_FLAG_NONE;
   library_other.NumExports = 1;
   library_other.pExports = exports_other;
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 11,
                    subs) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "\"RayGen\"") != NULL);
   CHECK(strstr(res.reason, "DXIL library subobject 10") != NULL);
   CHECK(strstr(res.reason, "have to be unique") != NULL);

   /* 命中组与组内着色器的局部根签名不一致：拒绝并写出两份子对象的序号。 */
   init_common_descs();
   init_case_subobjects(subs);
   init_sample_nodes();
   init_sample_assoc(subs);
   init_sample_assoc_plain();
   summary_nodes[3].NumAssociatedSubobjects = 4;
   summary_nodes[3].ppAssociatedSubobjects = assoc_raygen;
   other_lrs[0] = &subs[SUB_LOCAL_RS_OTHER];
   other_lrs[1] = &subs[SUB_SHADER_CONFIG];
   other_lrs[2] = &subs[SUB_PIPELINE_CONFIG];
   other_lrs[3] = &subs[SUB_GLOBAL_RS];
   summary_nodes[1].NumAssociatedSubobjects = 4;
   summary_nodes[1].ppAssociatedSubobjects = other_lrs;
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 8,
                    subs) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(res.subobject == &subs[SUB_HIT_GROUP]);
   CHECK(res.subobject_index == SUB_HIT_GROUP);
   CHECK(strstr(res.reason, "\"HitGroup\"") != NULL);
   CHECK(strstr(res.reason, "\"RayClosestHit\"") != NULL);
   CHECK(strstr(res.reason, "closesthit") != NULL);
   CHECK(strstr(res.reason, "local root signature subobject 7") != NULL);
   CHECK(strstr(res.reason, "local root signature subobject 3") != NULL);

   /* 命中组自己没有局部根签名时，组内两个着色器之间也必须一致。 */
   init_common_descs();
   init_case_subobjects(subs);
   init_sample_nodes();
   init_sample_assoc(subs);
   init_sample_assoc_plain();
   hit_group.AnyHitShaderImport = L"RayMiss";
   summary_nodes[1].NumAssociatedSubobjects = 4;
   summary_nodes[1].ppAssociatedSubobjects = assoc_raygen;
   summary_nodes[2].NumAssociatedSubobjects = 4;
   summary_nodes[2].ppAssociatedSubobjects = other_lrs;
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 8,
                    subs) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(res.subobject == &subs[SUB_HIT_GROUP]);
   CHECK(strstr(res.reason, "\"RayClosestHit\"") != NULL);
   CHECK(strstr(res.reason, "closesthit shader") != NULL);
   CHECK(strstr(res.reason, "local root signature subobject 3") != NULL);
   CHECK(strstr(res.reason, "local root signature subobject 7") != NULL);

   /* 摘要里的导出不在任何库或集合里。 */
   init_common_descs();
   init_case_subobjects(subs);
   init_sample_nodes();
   init_sample_assoc(subs);
   init_sample_assoc_plain();
   summary_nodes[4].ExportNameUnmangled = L"UnknownExport";
   summary_nodes[4].ExportNameMangled = L"UnknownExport";
   summary_nodes[4].NumAssociatedSubobjects = 0;
   summary_nodes[4].ppAssociatedSubobjects = NULL;
   summary.NumExportedFunctions = 5;
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 7,
                    subs) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "\"UnknownExport\"") != NULL);
   CHECK(strstr(res.reason, "not in any DXIL library or existing collection") != NULL);

   /* 命中组的导入名在摘要里找不到：光追管线里拒绝，集合里收下。 */
   init_common_descs();
   init_case_subobjects(subs);
   init_sample_nodes();
   init_sample_assoc(subs);
   init_sample_assoc_plain();
   hit_group.ClosestHitShaderImport = L"MissingShader";
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 7,
                    subs) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "\"MissingShader\"") != NULL);
   CHECK(strstr(res.reason, "closesthit shader") != NULL);

   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 7, subs) == 1);
   CHECK(res.reason == NULL);
   CHECK(desc.hit_groups[0].closest_hit == D3D12_RTSO_NONE);

   /* 没有摘要子对象而命中组要导入着色器：拒绝。 */
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 6,
                    subs) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "not in the function summary") != NULL);

   /* 管线配置的 Flags 也是配置一致的一项：一个导出关联的第二份管线配置递归深度与
    * 状态对象的那一份相同、Flags 不同（0x100 与 0x200）时拒绝。层级 1.0 下两版结构
    * 都按 _0054 读，Flags 不读也不比，同一组子对象照收。 */
   init_common_descs();
   init_case_subobjects(subs);
   init_sample_nodes();
   init_sample_assoc(subs);
   init_sample_assoc_plain();
   pipeline_config_0075.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_TRIANGLES;
   one[0] = &subs[SUB_PIPELINE_CONFIG_OTHER];
   summary_nodes[1].NumAssociatedSubobjects = 1;
   summary_nodes[1].ppAssociatedSubobjects = one;
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 12,
                    subs) == 1);
   CHECK(res.reason == NULL);

   run_rt_tier = TIER_1_1;
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 12,
                    subs) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(res.subobject == NULL);
   CHECK(strstr(res.reason, "\"RayClosestHit\"") != NULL);
   CHECK(strstr(res.reason, "Flags 0x200") != NULL);
   CHECK(strstr(res.reason, "pipeline config is subobject 5 with Flags 0x100") !=
         NULL);
   CHECK(strstr(res.reason, "have to match") != NULL);
   run_rt_tier = TIER_1_0;

   /* 导出个数上限：256 收下，257 拒绝。 */
   for (i = 0; i < 257; i++) {
      many_nodes[i].ExportNameUnmangled = L"RayGen";
      many_nodes[i].ExportNameMangled = L"?RayGen@@YAXXZ";
   }
   summary.NumExportedFunctions = 257;
   summary.pSummaries = many_nodes;
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 7,
                    subs) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "lists 257 exports") != NULL);
   CHECK(strstr(res.reason, "at most 256") != NULL);
}

/* ---- 运行时形态 ----
 *
 * 运行时交来的形态与上面按 API 写法拼的组合有两处不同：函数摘要只列着色器导出，
 * 不列命中组（规范 Raytracing.md 9605-9607 行）；命中组上的关联折到组内着色器的
 * 结点上，着色器自己另有同一份关联时结点里就有两次。三条开发板实测：
 *   - HelloWorld：命中组 MyHitGroup（子对象 1）不在函数摘要里；
 *   - 探针 -rtp：rtp_hg0_chit 的关联里同一个局部根签名子对象 7 出现两次；
 *   - 层级 1.0 的探针进程：驱动按 _0075 读时，类型 0xa 的子对象 5 第 4 字节起在第一块
 *     适配器上读出 0、在第二块上读出 0x287。
 * 探针的子对象次序照 d3d12probe 的 rtp_so：0 库、1～3 三个命中组、4 着色器配置、
 * 5 管线配置、6 全局根签名、7 局部根签名（与开发板实测的序号 5、7 相同），8 函数
 * 摘要；9 是第二份局部根签名（设想值，只在个别用例里列进数组）。 */
#define PROBE_SUBOBJECTS 10u
#define PROBE_SUB_SHADER_CONFIG 4u
#define PROBE_SUB_PIPELINE_CONFIG 5u
#define PROBE_SUB_GLOBAL_RS 6u
#define PROBE_SUB_LOCAL_RS 7u
#define PROBE_SUB_SUMMARY 8u
#define PROBE_SUB_LOCAL_RS_SECOND 9u
#define PROBE_NODES 9u
#define PROBE_ASSOC_MAX 6u

static D3D12DDI_STATE_SUBOBJECT_0054 probe_subs[PROBE_SUBOBJECTS];
static D3D12DDI_DXIL_LIBRARY_DESC_0054 probe_library;
static D3D12DDI_HIT_GROUP_DESC_0054 probe_hit_groups[3];
static D3D12DDI_RAYTRACING_SHADER_CONFIG_0054 probe_shader_config;
static D3D12DDI_LOCAL_ROOT_SIGNATURE_0054 probe_local_rs_second;
static D3D12DDI_FUNCTION_SUMMARY_NODE_0054 probe_nodes[PROBE_NODES];
static const D3D12DDI_STATE_SUBOBJECT_0054 *probe_assoc[PROBE_NODES][PROBE_ASSOC_MAX];
static D3D12DDI_FUNCTION_SUMMARY_0054 probe_summary;

/* 管线配置的两版：_0075 是整个 8 字节；_0054 只有前 4 字节，next 是紧跟在它后面的
 * 4 字节——运行时交 _0054 而驱动按 _0075 读时，Flags 读到的就是 next。 */
static struct {
   D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0054 config;
   UINT next;
} probe_pipeline_config_0054;
static D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075 probe_pipeline_config_0075;

_Static_assert(sizeof(probe_pipeline_config_0054) == 8,
               "the 0054 pipeline config is followed directly by the next dword");

/* 摘要里的九个着色器导出（探针库 rtp_lib 的 DXIL 函数）与关联。全部关联着色器
 * 配置、管线配置与全局根签名；五个命中组着色器另关联局部根签名 7，rtp_hg0_chit
 * 两次（开发板实测）。 */
static void
init_probe_runtime(int pipeline_config_0054, UINT next)
{
   static const struct {
      const wchar_t *name;
      const wchar_t *mangled;
      unsigned local_count;
   } nodes[PROBE_NODES] = {
      { L"rtp_raygen", L"?rtp_raygen@@YAXXZ", 0 },
      { L"rtp_miss0", L"?rtp_miss0@@YAXURtpPayload@@@Z", 0 },
      { L"rtp_miss1", L"?rtp_miss1@@YAXURtpPayload@@@Z", 0 },
      { L"rtp_hg0_chit", L"?rtp_hg0_chit@@YAXXZ", 2 },
      { L"rtp_hg1_ahit", L"?rtp_hg1_ahit@@YAXXZ", 1 },
      { L"rtp_hg1_chit", L"?rtp_hg1_chit@@YAXXZ", 1 },
      { L"rtp_hg2_isec", L"?rtp_hg2_isec@@YAXXZ", 1 },
      { L"rtp_hg2_chit", L"?rtp_hg2_chit@@YAXXZ", 1 },
      { L"rtp_call", L"?rtp_call@@YAXURtpCallData@@@Z", 0 },
   };
   unsigned i, k;

   init_common_descs();
   init_library(D3D12_DXBC_FOURCC, 64);
   probe_library.pDXILLibrary = (const UINT *)library_header;
   probe_library.NumExports = 0;
   probe_library.pExports = NULL;

   memset(probe_hit_groups, 0, sizeof(probe_hit_groups));
   probe_hit_groups[0].HitGroupExport = L"HG0";
   probe_hit_groups[0].Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   probe_hit_groups[0].ClosestHitShaderImport = L"rtp_hg0_chit";
   probe_hit_groups[1].HitGroupExport = L"HG1";
   probe_hit_groups[1].Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   probe_hit_groups[1].AnyHitShaderImport = L"rtp_hg1_ahit";
   probe_hit_groups[1].ClosestHitShaderImport = L"rtp_hg1_chit";
   probe_hit_groups[2].HitGroupExport = L"HG2";
   probe_hit_groups[2].Type = D3D12DDI_HIT_GROUP_TYPE_PROCEDURAL_PRIMITIVE;
   probe_hit_groups[2].IntersectionShaderImport = L"rtp_hg2_isec";
   probe_hit_groups[2].ClosestHitShaderImport = L"rtp_hg2_chit";

   /* 探针的着色器配置：载荷 36 字节、属性 8 字节；管线配置深度 2。 */
   probe_shader_config.MaxPayloadSizeInBytes = 36;
   probe_shader_config.MaxAttributeSizeInBytes = 8;
   probe_pipeline_config_0054.config.MaxTraceRecursionDepth = 2;
   probe_pipeline_config_0054.next = next;
   probe_pipeline_config_0075.MaxTraceRecursionDepth = 2;
   probe_pipeline_config_0075.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE;
   probe_local_rs_second.hLocalRootSignature.pDrvPrivate = &local_rs_object;

   memset(probe_subs, 0, sizeof(probe_subs));
   probe_subs[0].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY;
   probe_subs[0].pDesc = &probe_library;
   for (i = 0; i < 3; i++) {
      probe_subs[1 + i].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP;
      probe_subs[1 + i].pDesc = &probe_hit_groups[i];
   }
   probe_subs[PROBE_SUB_SHADER_CONFIG].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG;
   probe_subs[PROBE_SUB_SHADER_CONFIG].pDesc = &probe_shader_config;
   probe_subs[PROBE_SUB_PIPELINE_CONFIG].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG;
   probe_subs[PROBE_SUB_PIPELINE_CONFIG].pDesc =
      pipeline_config_0054 ? (const void *)&probe_pipeline_config_0054
                           : (const void *)&probe_pipeline_config_0075;
   probe_subs[PROBE_SUB_GLOBAL_RS].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE;
   probe_subs[PROBE_SUB_GLOBAL_RS].pDesc = &global_rs;
   probe_subs[PROBE_SUB_LOCAL_RS].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE;
   probe_subs[PROBE_SUB_LOCAL_RS].pDesc = &local_rs;
   probe_subs[PROBE_SUB_SUMMARY].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY;
   probe_subs[PROBE_SUB_SUMMARY].pDesc = &probe_summary;
   probe_subs[PROBE_SUB_LOCAL_RS_SECOND].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE;
   probe_subs[PROBE_SUB_LOCAL_RS_SECOND].pDesc = &probe_local_rs_second;

   memset(probe_nodes, 0, sizeof(probe_nodes));
   for (i = 0; i < PROBE_NODES; i++) {
      unsigned n = 0;

      probe_assoc[i][n++] = &probe_subs[PROBE_SUB_SHADER_CONFIG];
      probe_assoc[i][n++] = &probe_subs[PROBE_SUB_PIPELINE_CONFIG];
      probe_assoc[i][n++] = &probe_subs[PROBE_SUB_GLOBAL_RS];
      for (k = 0; k < nodes[i].local_count; k++)
         probe_assoc[i][n++] = &probe_subs[PROBE_SUB_LOCAL_RS];
      probe_nodes[i].ExportNameUnmangled = nodes[i].name;
      probe_nodes[i].ExportNameMangled = nodes[i].mangled;
      probe_nodes[i].NumAssociatedSubobjects = n;
      probe_nodes[i].ppAssociatedSubobjects = probe_assoc[i];
      probe_nodes[i].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   }
   probe_summary.NumExportedFunctions = PROBE_NODES;
   probe_summary.pSummaries = probe_nodes;
   probe_summary.OverallFlags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
}

/* 探针形态解析加关联一次运行完：count 个子对象（9 不含第二份局部根签名）。 */
static int
run_probe(struct d3d12_rtso_result *result, D3D12DDI_STATE_OBJECT_TYPE type,
          unsigned count, unsigned ddi_build)
{
   if (!run_args(result, type, count, probe_subs, ddi_build))
      return 0;
   return d3d12_rtso_export_assoc(&desc, result);
}

static void
case_runtime_form(void)
{
   static const D3D12DDI_EXPORT_SUMMARY_FLAGS summary_flags[3] = {
      D3D12DDI_EXPORT_SUMMARY_FLAG_UNRESOLVED_RESOURCE_BINDINGS,
      D3D12DDI_EXPORT_SUMMARY_FLAG_UNRESOLVED_FUNCTIONS,
      D3D12DDI_EXPORT_SUMMARY_FLAG_UNRESOLVED_ASSOCIATIONS,
   };
   struct d3d12_rtso_result res;
   D3D12DDI_STATE_SUBOBJECT_0054 subs[12];
   const wchar_t *ref_names[12];
   unsigned ref_local[12];
   unsigned ref_count;
   unsigned i, k;

   /* HelloWorld（开发板实测：命中组 MyHitGroup 是子对象 1，不在摘要里）：库按
    * DefineExport 列出三个导出，摘要三个结点，局部根签名只在光线生成上。子对象次序
    * 照 API 一层的写法去掉关联子对象：库、命中组、着色器配置、局部根签名、全局根签名、
    * 管线配置、摘要 [推断: 运行时保持其余子对象的次序]。 */
   init_common_descs();
   init_case_subobjects(subs);
   exports[0].Name = L"MyRaygenShader";
   exports[1].Name = L"MyClosestHitShader";
   exports[2].Name = L"MyMissShader";
   hit_group.HitGroupExport = L"MyHitGroup";
   hit_group.ClosestHitShaderImport = L"MyClosestHitShader";
   init_sample_assoc(subs);
   init_sample_assoc_plain();
   summary_nodes[0].ExportNameUnmangled = L"MyRaygenShader";
   summary_nodes[0].ExportNameMangled = L"?MyRaygenShader@@YAXXZ";
   summary_nodes[1].ExportNameUnmangled = L"MyClosestHitShader";
   summary_nodes[1].ExportNameMangled = L"?MyClosestHitShader@@YAXURayPayload@@UMyAttributes@@@Z";
   summary_nodes[2].ExportNameUnmangled = L"MyMissShader";
   summary_nodes[2].ExportNameMangled = L"?MyMissShader@@YAXURayPayload@@@Z";
   summary.NumExportedFunctions = 3;
   summary.pSummaries = summary_nodes;
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 7,
                    subs) == 1);
   CHECK(res.reason == NULL);
   CHECK(desc.export_count == 4);
   CHECK(desc.hit_groups[0].subobject_index == 1);
   CHECK(desc.hit_groups[0].export_index == 3);
   CHECK(desc.hit_groups[0].closest_hit == 1);
   CHECK(d3d12_rtso_wide_equal(desc.exports[3].name, L"MyHitGroup"));
   CHECK(desc.exports[3].node == NULL);
   CHECK(desc.exports[3].mangled == NULL);
   CHECK(desc.exports[3].local_root_signature == D3D12_RTSO_NONE);
   CHECK(desc.exports[3].global_root_signature == D3D12_RTSO_NONE);
   CHECK(desc.exports[3].library == D3D12_RTSO_NONE);
   CHECK(desc.exports[3].collection == D3D12_RTSO_NONE);
   CHECK(desc.exports[0].local_root_signature == 0);
   CHECK(desc.exports[0].library_export == &exports[0]);
   CHECK(desc.exports[1].local_root_signature == D3D12_RTSO_NONE);

   /* 探针 -rtp，管线配置按 _0075 交：命中组不在摘要里，三个命中组追加在九个导出之后；
    * rtp_hg0_chit 的同一个局部根签名子对象 7 出现两次（开发板实测）照收。 */
   init_probe_runtime(0, 0);
   CHECK(run_probe(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 9,
                   BOARD_DDI_BUILD) == 1);
   CHECK(res.reason == NULL);
   CHECK(probe_nodes[3].NumAssociatedSubobjects == 5);
   CHECK(probe_nodes[3].ppAssociatedSubobjects[3] == &probe_subs[7]);
   CHECK(probe_nodes[3].ppAssociatedSubobjects[4] == &probe_subs[7]);
   CHECK(desc.export_count == 12);
   CHECK(desc.local_root_signature_count == 1);
   CHECK(desc.exports[3].local_root_signature == 0);
   CHECK(desc.exports[3].has_shader_config && desc.exports[3].has_pipeline_config);
   CHECK(desc.exports[0].local_root_signature == D3D12_RTSO_NONE);
   for (i = 0; i < 3; i++) {
      CHECK(desc.hit_groups[i].subobject_index == 1 + i);
      CHECK(desc.hit_groups[i].export_index == 9 + i);
      CHECK(desc.exports[9 + i].node == NULL);
      CHECK(d3d12_rtso_wide_equal(desc.exports[9 + i].name,
                                  probe_hit_groups[i].HitGroupExport));
   }
   CHECK(desc.hit_groups[0].closest_hit == 3);
   CHECK(desc.hit_groups[1].any_hit == 4 && desc.hit_groups[1].closest_hit == 5);
   CHECK(desc.hit_groups[2].intersection == 6 &&
         desc.hit_groups[2].closest_hit == 7);
   /* 缺省层级 1.0：管线配置按 _0054 读，不读 Flags。 */
   CHECK(!desc.pipeline_config.has_flags && desc.pipeline_config.flags == 0);
   CHECK(desc.pipeline_config.max_trace_recursion_depth == 2);
   /* 记下这份导出表，下面层级 1.0 的两例与它逐项比。 */
   ref_count = desc.export_count;
   for (i = 0; i < ref_count && i < 12; i++) {
      ref_names[i] = desc.exports[i].name;
      ref_local[i] = desc.exports[i].local_root_signature;
   }

   /* 层级 1.0，管线配置按 _0054 交，紧跟的 4 字节为 0（开发板实测：层级 1.0 的探针
    * 进程在第一块适配器上读出 0）：按 _0054 读，收下，导出表与上面相同。
    * 层级 1.0，紧跟的 4 字节为 0x287（开发板实测：同一进程在第二块适配器上读出
    * 0x287）：同样按 _0054 读，不读那 4 字节，也不以 Flags 拒绝，Flags 按 0。 */
   for (k = 0; k < 2; k++) {
      init_probe_runtime(1, k == 0 ? 0u : 0x287u);
      CHECK(run_probe(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 9,
                      BOARD_DDI_BUILD) == 1);
      CHECK(res.reason == NULL);
      CHECK(desc.has_pipeline_config);
      CHECK(desc.pipeline_config.subobject_index == PROBE_SUB_PIPELINE_CONFIG);
      CHECK(desc.pipeline_config.max_trace_recursion_depth == 2);
      CHECK(!desc.pipeline_config.has_flags);
      CHECK(desc.pipeline_config.flags == 0);
      CHECK(desc.export_count == ref_count);
      for (i = 0; i < ref_count && i < 12; i++) {
         CHECK(d3d12_rtso_wide_equal(desc.exports[i].name, ref_names[i]));
         CHECK(desc.exports[i].local_root_signature == ref_local[i]);
         CHECK(desc.exports[i].has_pipeline_config == (i < 9));
      }
      for (i = 0; i < 3; i++)
         CHECK(desc.hit_groups[i].export_index == 9 + i);
   }

   /* 层级 1.1（只由测试开关回答）：0118 档维持按 _0075 读。紧跟的 4 字节为 0 时
    * 读到 Flags 0，收下（开发板实测：层级 1.1 下两个架构 24 行子对象的这个双字都是
    * 0）；为 0x287 时读出 Flags 0x287，含 DDI 定义之外的位，按不合格拒绝并写出取值。 */
   run_rt_tier = TIER_1_1;
   init_probe_runtime(1, 0);
   CHECK(run_probe(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 9,
                   BOARD_DDI_BUILD) == 1);
   CHECK(res.reason == NULL);
   CHECK(desc.pipeline_config.has_flags && desc.pipeline_config.flags == 0);
   CHECK(desc.export_count == ref_count);

   init_probe_runtime(1, 0x287u);
   CHECK(run_probe(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 9,
                   BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(res.subobject_index == 5);
   CHECK(res.subobject == &probe_subs[5]);
   CHECK(strcmp(res.reason, "pipeline config subobject 5 has Flags 0x287, which "
                            "are not raytracing pipeline flags; the DDI flags "
                            "are SKIP_TRIANGLES 0x100, "
                            "SKIP_PROCEDURAL_PRIMITIVES 0x200 and "
                            "ALLOW_OPACITY_MICROMAPS_0110 0x400") == 0);

   /* 层级 1.1 而 0054 一档：按 _0054 读，同一份输入收下。 */
   CHECK(run_probe(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 9,
                   D3D12DDI_BUILD_VERSION_0054) == 1);
   CHECK(res.reason == NULL);
   CHECK(!desc.pipeline_config.has_flags);
   run_rt_tier = TIER_1_0;

   /* 引用同一个根签名对象的第二个局部根签名子对象（子对象 9）落在同一个导出上：定义
    * 相同，不算冲突。 */
   init_probe_runtime(0, 0);
   probe_assoc[3][4] = &probe_subs[PROBE_SUB_LOCAL_RS_SECOND];
   CHECK(run_probe(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 10,
                   BOARD_DDI_BUILD) == 1);
   CHECK(res.reason == NULL);
   CHECK(desc.exports[3].local_root_signature == 0);

   /* 它引用另一个根签名对象：两个不同的定义，按冲突拒绝，原因写出两个子对象与两个
    * 对象地址。 */
   probe_local_rs_second.hLocalRootSignature.pDrvPrivate = &local_rs_other_object;
   CHECK(run_probe(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 10,
                   BOARD_DDI_BUILD) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(strstr(res.reason, "\"rtp_hg0_chit\"") != NULL);
   CHECK(strstr(res.reason, "two local root signatures (subobject 7 and 9)") != NULL);
   CHECK(strstr(res.reason, "different root signature objects") != NULL);

   /* 组内两个着色器分别关联子对象 7 与引用同一对象的子对象 9：命中组的判据按定义比，
    * 收下。 */
   init_probe_runtime(0, 0);
   probe_nodes[4].NumAssociatedSubobjects = 4;
   probe_assoc[4][3] = &probe_subs[PROBE_SUB_LOCAL_RS_SECOND];
   CHECK(run_probe(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 10,
                   BOARD_DDI_BUILD) == 1);
   CHECK(res.reason == NULL);
   CHECK(desc.exports[4].local_root_signature == 1);
   CHECK(desc.exports[5].local_root_signature == 0);

   /* 第二份取值相同的着色器配置与管线配置（子对象 4、5 之外另一份）关联到同一个导出：
    * 取值一致，照收。 */
   init_common_descs();
   init_case_subobjects(subs);
   init_sample_nodes();
   init_sample_assoc(subs);
   init_sample_assoc_plain();
   shader_config_other.MaxPayloadSizeInBytes = 16;
   shader_config_other.MaxAttributeSizeInBytes = 8;
   {
      static const D3D12DDI_STATE_SUBOBJECT_0054 *same_configs[5];

      same_configs[0] = &subs[SUB_SHADER_CONFIG];
      same_configs[1] = &subs[SUB_SHADER_CONFIG_OTHER];
      same_configs[2] = &subs[SUB_PIPELINE_CONFIG];
      same_configs[3] = &subs[SUB_PIPELINE_CONFIG];
      same_configs[4] = &subs[SUB_GLOBAL_RS];
      summary_nodes[2].NumAssociatedSubobjects = 5;
      summary_nodes[2].ppAssociatedSubobjects = same_configs;
      CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 9,
                       subs) == 1);
      CHECK(res.reason == NULL);
      CHECK(desc.exports[2].has_shader_config && desc.exports[2].has_pipeline_config);
   }

   /* 命中组的 SummaryFlags（头里的三个取值各一遍）：光追管线里拒绝并写出命中组、子对象
    * 与取值；集合里收下。 */
   for (i = 0; i < 3; i++) {
      char expected[64];

      init_probe_runtime(0, 0);
      probe_hit_groups[1].SummaryFlags = summary_flags[i];
      CHECK(run_probe(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 9,
                      BOARD_DDI_BUILD) == 0);
      CHECK(res.code == D3D12_RTSO_INVALIDARG);
      CHECK(res.subobject_index == 2);
      snprintf(expected, sizeof(expected), "SummaryFlags 0x%x",
               (unsigned)summary_flags[i]);
      CHECK(strstr(res.reason, expected) != NULL);
      CHECK(strstr(res.reason, "\"HG1\" (subobject 2)") != NULL);
      CHECK(strstr(res.reason, "only allowed in a collection") != NULL);
      CHECK(run_probe(&res, D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 9,
                      BOARD_DDI_BUILD) == 1);
      CHECK(res.reason == NULL);
      CHECK(desc.hit_groups[1].export_index == 10);
   }

   /* 追加命中组时导出表已满（摘要 256 个结点）：拒绝并写出名字、个数与上限。 */
   init_common_descs();
   init_case_subobjects(subs);
   library.NumExports = 0;
   library.pExports = NULL;
   for (i = 0; i < 256; i++) {
      many_nodes[i].ExportNameUnmangled = L"RayClosestHit";
      many_nodes[i].ExportNameMangled = L"?RayClosestHit@@YAXXZ";
      many_nodes[i].NumAssociatedSubobjects = 0;
      many_nodes[i].ppAssociatedSubobjects = NULL;
      many_nodes[i].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   }
   summary.NumExportedFunctions = 256;
   summary.pSummaries = many_nodes;
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 7,
                    subs) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(res.subobject_index == SUB_HIT_GROUP);
   CHECK(strstr(res.reason, "\"HitGroup\" of subobject 1 would be export 257") !=
         NULL);
   CHECK(strstr(res.reason, "at most 256") != NULL);
}

/* 宽字符名的前 length 个字符是不是 expected（拆出来的组名不是独立的串）。 */
static int
wide_prefix_equals(const wchar_t *text, unsigned length, const wchar_t *expected)
{
   unsigned i;

   if (text == NULL)
      return expected == NULL;
   for (i = 0; i < length; i++) {
      if (expected[i] == L'\0' || text[i] != expected[i])
         return 0;
   }
   return expected[length] == L'\0';
}

/* 名字拆分与宽字符转 UTF-8。 */
static void
case_split_names(void)
{
   struct d3d12_rtso_split split;
   char text[16];

   d3d12_rtso_split_name(L"HG::anyhit", &split);
   CHECK(wide_prefix_equals(split.group, split.group_length, L"HG"));
   CHECK(split.kind == D3D12_RTSO_NAME_ANY_HIT);

   d3d12_rtso_split_name(L"HG::closesthit", &split);
   CHECK(wide_prefix_equals(split.group, split.group_length, L"HG"));
   CHECK(split.kind == D3D12_RTSO_NAME_CLOSEST_HIT);

   d3d12_rtso_split_name(L"HG::intersection", &split);
   CHECK(split.kind == D3D12_RTSO_NAME_INTERSECTION);

   /* 大小写不符按未知。 */
   d3d12_rtso_split_name(L"HG::AnyHit", &split);
   CHECK(wide_prefix_equals(split.group, split.group_length, L"HG"));
   CHECK(split.kind == D3D12_RTSO_NAME_UNKNOWN);

   /* 不带后缀：整串是组名，角色名未知。 */
   d3d12_rtso_split_name(L"HG", &split);
   CHECK(wide_prefix_equals(split.group, split.group_length, L"HG"));
   CHECK(split.kind == D3D12_RTSO_NAME_UNKNOWN);

   /* 组名为空。 */
   d3d12_rtso_split_name(L"::closesthit", &split);
   CHECK(split.group_length == 0);
   CHECK(split.kind == D3D12_RTSO_NAME_UNKNOWN);

   /* 后缀多一个字符也算未知。 */
   d3d12_rtso_split_name(L"HG::anyhitx", &split);
   CHECK(split.kind == D3D12_RTSO_NAME_UNKNOWN);

   /* 空名字与空指针。 */
   d3d12_rtso_split_name(L"", &split);
   CHECK(split.group_length == 0);
   CHECK(split.kind == D3D12_RTSO_NAME_UNKNOWN);
   d3d12_rtso_split_name(NULL, &split);
   CHECK(split.group == NULL);
   CHECK(split.kind == D3D12_RTSO_NAME_UNKNOWN);

   /* 中文组名：宽字符按 UTF-8 写出三个字节。 */
   d3d12_rtso_split_name(L"组::closesthit", &split);
   CHECK(wide_prefix_equals(split.group, split.group_length, L"组"));
   CHECK(split.kind == D3D12_RTSO_NAME_CLOSEST_HIT);
   CHECK(d3d12_rtso_utf8_from_wide(L"组", text, sizeof(text)) == 3);
   CHECK(memcmp(text, "\xe7\xbb\x84", 3) == 0);
   /* 放不下时截断在码位边界上，结尾仍是 0。 */
   CHECK(d3d12_rtso_utf8_from_wide(L"组", text, 3) == 0);
   CHECK(text[0] == '\0');
   CHECK(d3d12_rtso_utf8_from_wide(L"a组", text, 4) == 1);
   CHECK(memcmp(text, "a", 2) == 0);
}

/* 命中组各位置上的着色器阶段。 */
static void
case_export_stages(void)
{
   struct d3d12_rtso_result res;
   D3D12DDI_STATE_SUBOBJECT_0054 subs[12];

   init_common_descs();
   init_case_subobjects(subs);
   init_sample_nodes();
   init_sample_assoc(subs);
   init_sample_assoc_plain();
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 7,
                    subs) == 1);

   /* 调用方经翻译库查到的阶段。 */
   desc.exports[0].stage = D3D12_RTSO_STAGE_RAYGEN;
   desc.exports[1].stage = D3D12_RTSO_STAGE_CLOSEST_HIT;
   desc.exports[2].stage = D3D12_RTSO_STAGE_MISS;
   desc.exports[3].stage = D3D12_RTSO_STAGE_UNKNOWN;
   CHECK(d3d12_rtso_check_export_stages(&desc, &res) == 1);
   CHECK(res.reason == NULL);

   /* 最近命中位置上的着色器是任意命中阶段：拒绝。 */
   desc.exports[1].stage = D3D12_RTSO_STAGE_ANY_HIT;
   CHECK(d3d12_rtso_check_export_stages(&desc, &res) == 0);
   CHECK(res.code == D3D12_RTSO_INVALIDARG);
   CHECK(res.subobject == &subs[SUB_HIT_GROUP]);
   CHECK(res.subobject_index == SUB_HIT_GROUP);
   CHECK(strstr(res.reason, "\"HitGroup\"") != NULL);
   CHECK(strstr(res.reason, "\"RayClosestHit\"") != NULL);
   CHECK(strstr(res.reason, "closesthit shader") != NULL);
   CHECK(strstr(res.reason, "stage is anyhit") != NULL);

   /* 阶段没有填：拒绝并写 unknown。 */
   desc.exports[1].stage = D3D12_RTSO_STAGE_UNKNOWN;
   CHECK(d3d12_rtso_check_export_stages(&desc, &res) == 0);
   CHECK(strstr(res.reason, "stage is unknown") != NULL);

   /* 程序化命中组的相交着色器位置。 */
   init_common_descs();
   init_case_subobjects(subs);
   init_sample_nodes();
   init_sample_assoc(subs);
   init_sample_assoc_plain();
   hit_group.Type = D3D12DDI_HIT_GROUP_TYPE_PROCEDURAL_PRIMITIVE;
   hit_group.IntersectionShaderImport = L"RayMiss";
   CHECK(run_sample(&res, D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 7,
                    subs) == 1);
   CHECK(desc.hit_groups[0].intersection == 2);
   desc.exports[1].stage = D3D12_RTSO_STAGE_CLOSEST_HIT;
   desc.exports[2].stage = D3D12_RTSO_STAGE_INTERSECTION;
   CHECK(d3d12_rtso_check_export_stages(&desc, &res) == 1);
   desc.exports[2].stage = D3D12_RTSO_STAGE_MISS;
   CHECK(d3d12_rtso_check_export_stages(&desc, &res) == 0);
   CHECK(strstr(res.reason, "intersection shader") != NULL);
   CHECK(strstr(res.reason, "stage is miss") != NULL);
}

/* 缺省管线栈大小的六个算例（expect 的同一节，规范第 2650～2708 行的公式）、深度为 0
 * 与上限的关系，以及没有着色器时的 0。参数次序：光线生成、未命中、可调用、最近命中、
 * 任意命中、相交的栈大小最大值，最后是最大递归深度。 */
static void
case_default_stack_size(void)
{
   /* RGS=16 CHS=32 MS=16 IS=0 AHS=0 CS=0 depth=1 -> 48。 */
   CHECK(d3d12_rtso_default_stack_size(16, 16, 0, 32, 0, 0, 1) == 48);
   /* 同上 depth=0 -> 只有光线生成的 16（相交与任意命中的那一项不乘）。 */
   CHECK(d3d12_rtso_default_stack_size(16, 16, 0, 32, 0, 0, 0) == 16);
   /* RGS=48 CHS=64 MS=16 IS=8 AHS=8 CS=32 depth=2 -> 240。 */
   CHECK(d3d12_rtso_default_stack_size(48, 16, 32, 64, 8, 8, 2) == 240);
   /* RGS=0 CHS=0 MS=0 IS=64 AHS=64 CS=0 depth=1 -> 128（相交加任意命中比最近命中
    * 与未命中都大）。 */
   CHECK(d3d12_rtso_default_stack_size(0, 0, 0, 0, 64, 64, 1) == 128);
   /* RGS=32 CHS=16 MS=16 IS=0 AHS=0 CS=96 depth=31 -> 720（可调用的栈大小算两倍，
    * 深度 31 是规范的上限）。 */
   CHECK(d3d12_rtso_default_stack_size(32, 16, 96, 16, 0, 0, 31) == 720);
   /* RGS=16 CHS=48 MS=16 IS=0 AHS=0 CS=16 depth=2 -> 144。 */
   CHECK(d3d12_rtso_default_stack_size(16, 16, 16, 48, 0, 0, 2) == 144);

   /* 一个着色器都没有的管线：0。只有可调用着色器时算两倍。 */
   CHECK(d3d12_rtso_default_stack_size(0, 0, 0, 0, 0, 0, 0) == 0);
   CHECK(d3d12_rtso_default_stack_size(0, 0, 0, 0, 0, 0, 31) == 0);
   CHECK(d3d12_rtso_default_stack_size(0, 0, 24, 0, 0, 0, 1) == 48);
   /* 最近命中与未命中的那一项在深度 2 才出现（乘以 depth - 1）。 */
   CHECK(d3d12_rtso_default_stack_size(0, 0, 0, 7, 0, 0, 1) == 7);
   CHECK(d3d12_rtso_default_stack_size(0, 0, 0, 7, 0, 0, 2) == 14);
   CHECK(d3d12_rtso_default_stack_size(0, 0, 0, 7, 0, 0, 3) == 21);
   printf("default stack size: 6 cases from the expected values, 48 16 240 128 "
          "720 144\n");
}

int
main(void)
{
   case_state_object_types();
   case_samples();
   case_subobject_types();
   case_bad_subobjects();
   case_hit_groups();
   case_configs();
   case_collection_and_flags();
   case_libraries();
   case_export_assoc();
   case_export_rejections();
   case_runtime_form();
   case_split_names();
   case_export_stages();
   case_default_stack_size();

   printf("d3d12_rtso_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
