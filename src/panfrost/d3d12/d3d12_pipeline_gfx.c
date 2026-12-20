/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 图形管线状态的组装（模块文档
 * rk3588gpu-win/docs/d3d12/gfx-pipelines/graphics-pso/）。对象内容、所有权与返回码见
 * d3d12_pipeline_gfx.h。
 *
 * 创建是同步的，五步按次序做：
 *   1. 校验参数结构、各段对象（顶点、成对的外壳与域、可选的几何与可选的像素
 *      五段着色器、三种状态、输入布局）、格式、采样与拓扑
 *      （d3d12_pipeline_gfx_check，两个入口共用）；外壳与域的成对与拓扑类型由
 *      d3d12_tess_check_stages 判（d3d12_tess_rules.h）；补片类型而没有外壳与
 *      域段（未细分的补丁）要有几何段或流输出（d3d12_tess_check_patch_consumer），
 *      几何段的输入在翻译之后按 d3d12_tess_check_geometry_patch 与拓扑类型核对；
 *   2. 各段程序读一次头，按 DDI 的签名算各段变体键
 *      （d3d12_shader_link_gfx_stages，链接次序顶点→外壳→域→几何→像素），顶点
 *      的输入表由元素表加输入签名填（d3d12_element_layout_vertex_key_inputs）；
 *   3. 三种状态对象翻成 Vulkan 状态（d3d12_blend_vk.c 等三个纯函数），元素表加
 *      顶点键翻成 Vulkan 顶点输入（d3d12_vertex_input_translate）；
 *   4. 五段按顶点、外壳、域、几何、像素的次序各译一份 SPIR-V（DXIL 走
 *      d3d12_shader_dxil_translate_gfx_caps_patch，DXBC 走
 *      d3d12_shader_dxbc_translate_gfx_patch；外壳段翻完取出补丁位置偏移交给
 *      域段），资源按根签名映射，映射失败按翻译失败返回 E_INVALIDARG；按"本驱动
 *      未报的能力"拒绝的系统值在翻译前按 DDI 签名条目与内部设备的图形能力判定
 *      （d3d12_shader_dxil_check_gfx_sysvals），返回 E_NOTIMPL；
 *   5. 后端表的 gfx_shader_compile 把各段一起编译并链接，交回各段的不透明指针与
 *      摘要。带视图实例化的管线状态按变体逐个调它：翻译结果与变体无关（只译一
 *      次），各变体只差编译的视图掩码（层掩码的一个非空子集）与图形状态里的
 *      视图掩码（D12-X12-VINST，规则见 d3d12_vinst_rules.h）。
 *
 * 有几何段时要求内部设备的图形能力报 geometryShader（gfx_caps.geometry_shader），
 * 有外壳与域段时要求报 tessellationShader（gfx_caps.tessellation_shader），不报
 * 时在翻译之前返回 E_NOTIMPL：几何段由 PanVK 编成计算作业，外壳与域两段的编译与
 * 细分链归 tessellationShader，特性没启用时编不出，绘制也拿不到输出。
 *
 * 有外壳与域段时在全部译出之后按 d3d12_tess_check_compat 判两段一致（域、控制
 * 点数、输出拓扑）与几何段输入图元相容（几何段的输入图元从译出的 SPIR-V 读，
 * d3d12_tess_geometry_input_from_spirv）；域段的输入控制点数按外壳段的输出填
 * （d3d12_shader_dxil.h 的判定契约，DXBC 一路翻译库写的是占位 32）。这样的管线
 * 状态不进运行时着色器缓存，管线库按条目换用；编译状态的拓扑类型是补片（4），
 * 后端按它换成 PATCH_LIST。
 *
 * 深度范围测试（D12-ADV）：图形管线状态打开了 DepthBoundsTestEnable 且有深度附件
 * 格式（DSVFormat 不是 UNKNOWN）时，像素键的 depth_bounds 为真，后端给片元段编
 * 一份带序言的变体（序言按动态状态的两个界限丢弃不通过的样本，见
 * panvk_d3d12_gfx_shader.c）；缓存键偏移 35 另记 0x40（深度范围测试）与 0x20
 * （深度范围测试且深度写打开，只在 0x40 置位时出现），图形的两段键都带；前一项
 * 取"深度范围测试打开且光栅化没有被流输出丢弃"，后一项再与深度写打开相与。这时
 * 没有应用的像素着色器也请求一份只有序言的空片元着色器，本条管线状态因此按有像素
 * 段建成并绑它。这份程序不进运行时着色器缓存；管线库把它与其余各段一起按段存，像素
 * 段用码流字节数为 0 的合成键，载入时按段组成 0x10、阶段表与各段的键比对，相符就
 * 换用已编好的空片元段、不翻译不编译。像素段被流输出的 RasterizedStream=0 丢弃时
 * 不补：这条管线的光栅化整个关闭，没有序言要运行。深度写打开而片元段声明提前深度测试
 * 时，编译结果去掉提前深度测试，摘要的 dropped 位记真，这里按管线状态写一行原因
 * （对象、DepthWriteMask 与原因）。
 *
 * 编译成功之后、写对象之前按摘要判两件事，都为 `E_NOTIMPL`：顶点段写内存而内部
 * 设备没有启用 `vertexPipelineStoresAndAtomics`（绘制不能改走计算路径，副作用会
 * 多执行一次）；像素段写模板参考值而 1004 不报这一项。两者都先成对交回各段编译
 * 结果再返回。
 *
 * 失败按相反次序收尾：翻译之后的结果由 d3d12_shader_dxil_output_free 放掉；编译
 * 失败时后端不交出对象；本文件除了对象本身没有别的分配。设备上因此不会留下半个
 * 对象。
 *
 * 编译入口需要 VkFormat 与 VkPrimitiveTopology，本文件存的是 D3D12 的原值，换算
 * 在后端一侧做（d3d12_shader_panvk.c）：前端库不带格式换算的依赖，与顶点输入翻译
 * 编进 PanVK 一侧的静态库是同一个理由。
 *
 * 着色器缓存（模块文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/）：所有校验与
 * 状态翻译之后、翻译之前按 d3d12_cache_rules.h 的两份键查运行时的缓存。两段都命中
 * 时用反序列化交回的两段、跳过翻译与链接编译，摘要由后端表的 gfx_shader_cache_info
 * 一项取回；任一段未命中时两段仍然一起译与编（一段的二进制是针对另一段链接编出
 * 的，不能混用）。两段都命中时先判配对（d3d12_cache_rules.h 的
 * d3d12_cache_pair_check：顶点段固化的 noperspective 掩码与像素段的相同，两段
 * 都用到的 varying 槽分量位宽相同），不相容写一行原因、按未命中重编。两段之后的
 * 校验都过了才各存一次，顶点段的条目头带配对记录（掩码取自一起编的片元段）。缓存未启用或任一缓存失败都按
 * 未命中处理，编译路径与接入之前逐条相同；两段的键副本在创建时存进对象（堆上，
 * 销毁时释放），供管线库取用。
 *
 * 管线库：运行时的顶层 LibraryReference 非空时按库句柄与 PipelineIndex 取一条
 * 图形条目（管线库的条目格式）。第 5 版起全部段组成都查库：段组成为 0 的两段条目、
 * 只含几何、细分、流输出三位的多段条目、视图实例化、深度范围测试补出的空片元段与
 * 网格（含放大段）都按段存。判定次序是段组成、阶段表、链接块的比对字段（第 5 版的
 * 拓扑类型、流输出表与 44 字节视图段）、条目头的变体数等于本次的实际份数、各段的
 * 键逐字节相同、几何补丁（只有几何段、没有细分时）、按份反序列化 V × S 段、逐份
 * 读七段摘要；全部相符才跳过翻译与链接编译。任一处不符写一行原因（库句柄、下标、
 * 字段与两边的取值），照普通建管线译与编；失败路径把已反序列化的各份全部交回后端。
 * 命中时只有翻译才得到的六项派生状态从链接块还原（视图实例化取最后一份的摘要）。
 * 段组成为 0 时命中行与第 4 版逐字相同，带视图实例化时在阶段名之后写
 * with N variant(s)；建成行在流输出段与视图段之后、位置号表之前写
 * ", pipeline library hit in N us"（从取条目到读回摘要的耗时）。三种状态对象与
 * 输入布局里的 LibraryReference 只写一行原因后照收：管线库只存管线状态，没有这些
 * 子状态对象的条目（不伪造成命中）。
 *
 * 流输出：管线状态的参数结构没有流输出字段，声明随带流输出的着色器对象交来。
 * 校验（两个入口共用）在三个着色器句柄里找带流输出的那一份定源阶段，创建时按内部
 * 设备的变换反馈能力校验声明、算流输出表并交给编译（d3d12_so_rules.h 的三个函数）。
 * 没有应用的几何段时运行时可能把顶点或域程序的字节码连同声明放在几何句柄里，
 * 顶点段与域段因此取那个对象。RasterizedStream 决定光栅化：为"没有流送光栅化"时
 * 去掉片元段并置 rasterizerDiscardEnable，为 1～3 时交光栅化流号。带流输出的管线
 * 状态不进运行时着色器缓存（原因行写 stream output present），管线库按条目换用
 * （链接块记流输出表）。源阶段是域段时表按域段的输出签名算，PanVK 一侧对它施加
 * （最后一个光栅化前的阶段是域段）。
 *
 * 视图实例化（模块文档 rk3588gpu-win/docs/d3d12/cmd-12x/view-instancing/）：规则头
 * （d3d12_vinst_rules.h）按 D3D12DDI_VIEW_INSTANCING_DESC 出层掩码、视图号表与
 * 视口表，校验一侧与建立一侧共用同一份计划。多视图路径带实例掩码标志时按层掩码的
 * 全部非空子集各编一份（最多 15 份），不带时编一份（视图掩码就是层掩码）；逐视图
 * 展开（带几何段或外壳与域段、同一层号用两次、层号不小于 8）每个视图编一份单视图
 * 的着色器，层号非 0 的视图另编一份层号 0 的（层号越出通道层数时绘制绑它）。每份
 * 的参数由 d3d12_vinst_variant_params 出。对象里存摘要与各份的各段（七段里在场的
 * 那几段；网格加视图实例化时是放大、网格、像素三段），绘制一侧按变体下标取
 * （d3d12_pipeline_gfx_get_*_shader_variant）。带视图实例化的管线状态不进运行时
 * 着色器缓存（原因行写 view instancing present，写明运行时缓存不收、管线库按份
 * 存）；管线库按份存各段的键与序列化字节，并另存 44 字节的视图段，建管线状态时按
 * 视图段、变体数与各段的键比对，命中时按份反序列化、逐份读七段摘要，不翻译不编译。
 * 与流输出同时出现时返回 E_NOTIMPL（视图实例化规范没有写流输出按视图怎样写入），
 * 任一阶段是 DXBC 着色器时同样返回 E_NOTIMPL（DXBC 的翻译入口不收视图实例化选项）。
 *
 * 文档：D12-PSO-GPSO
 */

#include "d3d12_pipeline_gfx.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_device.h"
#include "d3d12_dxil_program.h"
#include "d3d12_format.h"
#include "d3d12_format_support.h"
#include "d3d12_log.h"
#include "d3d12_shader_dxbc.h"
#include "d3d12_shader_dxil.h"
#include "d3d12_shader_link.h"
#include "d3d12_shader_cache.h"
#include "d3d12_so_rules.h"
#include "d3d12_pipeline_library.h"

/* PanVK 一侧的反序列化入口（定义在 vulkan/panvk_d3d12_shader_cache.c）。前端不
 * 包含 Vulkan 头，按调用形状另声明一次，与 d3d12_shader_cache.c 的写法相同：
 * 设备与着色器按 void * 传，返回码是 VkResult（32 位枚举），成功是 0。没有编
 * PanVK 驱动时（D3D12_WITH_PANVK_DEVICE 为假）它不存在，调用处按失败处理。 */
#ifdef D3D12_WITH_PANVK_DEVICE
int32_t
panvk_d3d12_shader_deserialize(void *device, const void *data, size_t size,
                               void **out_shader);
#endif

/* PanVK 一侧的每图元像素输入（panvk_d3d12.h）：后端表的图形编译只按指针使用
 * 它，本文件按同一布局构造。d3d12_device.h 已前置声明这个标签，这里补全定义，
 * 不引 PanVK 的头。 */
struct panvk_d3d12_gfx_primitive_input {
   uint32_t location;
   uint32_t mask;
};

/* 一份视图实例化变体的各段着色器对象（拆对象时成对交回后端）。不带视图实例化
 * 的管线状态只有第 0 份，与接入视图实例化之前逐条相同。网格管线用 mesh 与 task
 * 两段，顶点管线用 vertex；两套互斥。 */
struct d3d12_pipeline_gfx_variant {
   void *vertex;
   void *task;
   void *mesh;
   void *hull;
   void *domain;
   void *geometry;
   void *fragment;
};

/* 建成的对象。头部第一个字段是建成标记，销毁入口按它选路径。 */
struct d3d12_pipeline_gfx {
   unsigned magic;
   struct d3d12_device *device; /* 存活管线状态计数的归属 */
   /* 视图实例化变体：variant_count 与实际编出的份数相同（不带视图实例化时 1，
    * 带实例掩码标志时是层掩码的非空子集个数，最多 15），只填前这么多份。各份
    * 只有视图掩码不同，两张表与其余参数相同。 */
   unsigned variant_count;
   struct d3d12_pipeline_gfx_variant variant[D3D12_VINST_MAX_VARIANTS];
   struct d3d12_pipeline_gfx_info info;
   /* 着色器缓存：各段创建时存下的键（七块，各 1884 字节，在堆上，销毁时释放）。
    * 次序见下面的 D3D12_PIPELINE_GFX_KEY_* 常量：0 顶点、1 像素保持原义，2 外壳、
    * 3 域、4 几何、5 网格、6 放大。管线库存条目与按引用取条目时经
    * d3d12_pipeline_gfx_get_library_key 取用；运行时着色器缓存与编译器插件仍只按
    * d3d12_pipeline_gfx_get_cache_key 取顶点与像素两块，网格管线的两段与补出的
    * 空片元段不经过它。 */
   struct d3d12_cache_key *cache_keys;
   /* 段组成含几何、细分、流输出、视图实例化、补空片元段或网格任一项时建管线分配
    * 的链接记录（d3d12_cache_link.h）：管线级的比对字段与只有翻译才得到的派生
    * 字段。其余管线状态没有，指针为空。 */
   struct d3d12_cache_link *cache_link;
};

/* cache_keys 的下标。0 与 1 是两段条目时的原义（编译器插件只取这两块），2～4
 * 给多段条目，5、6 给网格与放大段（只由管线库存条目取用）。 */
#define D3D12_PIPELINE_GFX_KEY_VERTEX 0u
#define D3D12_PIPELINE_GFX_KEY_PIXEL 1u
#define D3D12_PIPELINE_GFX_KEY_HULL 2u
#define D3D12_PIPELINE_GFX_KEY_DOMAIN 3u
#define D3D12_PIPELINE_GFX_KEY_GEOMETRY 4u
#define D3D12_PIPELINE_GFX_KEY_MESH 5u
#define D3D12_PIPELINE_GFX_KEY_AMPLIFICATION 6u
#define D3D12_PIPELINE_GFX_KEY_COUNT 7u

_Static_assert(D3D12_CACHE_LINK_MAX_ITEMS == D3D12_SO_MAX_ENTRIES,
               "the link block holds as many stream output items as the plan");

SIZE_T
d3d12_pipeline_gfx_private_size(void)
{
   return sizeof(struct d3d12_pipeline_gfx);
}

/* 把已编出的各份着色器成对交回后端（失败路径与拆对象共用）。count 是份数；
 * 后端没有销毁入口时写一行原因（key 区分是哪一条路径，同一路径只写一次），
 * GPU 内存留着。 */
static void
gfx_release_shaders(struct d3d12_device *dev, void *memory,
                    const struct d3d12_pipeline_gfx_variant *shaders,
                    unsigned count, const char *key, const char *what)
{
   unsigned i;

   if (dev->backend != NULL && dev->backend->gfx_shader_destroy != NULL) {
      for (i = 0; i < count; i++) {
         if (shaders[i].vertex == NULL && shaders[i].task == NULL &&
             shaders[i].mesh == NULL && shaders[i].hull == NULL &&
             shaders[i].domain == NULL && shaders[i].geometry == NULL &&
             shaders[i].fragment == NULL)
            continue;
         dev->backend->gfx_shader_destroy(dev, shaders[i].vertex, shaders[i].task,
            shaders[i].mesh, shaders[i].hull, shaders[i].domain,
            shaders[i].geometry, shaders[i].fragment);
      }
      return;
   }
   d3d12_log_once("pfnCreatePipelineState", key,
                  "pfnCreatePipelineState: pipeline state %p cannot release "
                  "the %u compiled variant(s) %s: the backend of device %p has "
                  "no graphics shader destroy entry, the GPU memory stays "
                  "allocated",
                  memory, count, what, (void *)dev);
}

/* 一份变体键的摘要：按整份键的字节算 FNV-1a 64 位。键在算之前由
 * d3d12_gfx_shader_key_init 清零，没用的表项因此是确定的 0，摘要可重复。 */
static uint64_t
gfx_key_digest(const struct d3d12_gfx_shader_key *key)
{
   const unsigned char *bytes = (const unsigned char *)key;
   uint64_t digest = 0xcbf29ce484222325ull;
   size_t i;

   for (i = 0; i < sizeof(*key); i++) {
      digest ^= (uint64_t)bytes[i];
      digest *= 0x100000001b3ull;
   }
   return digest;
}

/* 最后一个光栅前阶段的输出签名里有没有 SV_RenderTargetArrayIndex（摘要的
 * writes_layer）：网格管线取网格段，其余有几何段取几何段、有细分段取域段、否则
 * 取顶点段。SystemValue 是 D3D10_SB_NAME，4 是 RENDER_TARGET_ARRAY_INDEX（与
 * d3d12_so_rules.h 的 D3D12_SO_SV_LAYER 同值）。 */
static bool
gfx_last_stage_writes_layer(const struct d3d12_pipeline_gfx_checked *checked)
{
   const struct d3d12_shader_info *last =
      checked->has_mesh           ? &checked->mesh
      : checked->has_geometry     ? &checked->geometry
      : checked->has_tessellation ? &checked->domain
                                  : &checked->vertex;
   unsigned i;

   if (last->output_signature == NULL)
      return false;
   for (i = 0; i < last->output_count; i++) {
      if ((unsigned)last->output_signature[i].SystemValue == D3D12_SO_SV_LAYER)
         return true;
   }
   return false;
}

/* 拓扑类型的文本，用于建成行。 */
static const char *
gfx_topology_text(unsigned topology_type)
{
   switch (topology_type) {
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED:
      return "undefined(0)";
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT:
      return "point(1)";
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_LINE:
      return "line(2)";
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE:
      return "triangle(3)";
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH:
      return "patch(4)";
   default:
      return "out of enum";
   }
}

/* 细分属性的文本，用于建成行的 tess= 段与拒绝行。划分没有 2 的幂一项
 * （dxil-spirv 把 2 的幂发成 SpacingEqual，读成整数）。 */
static const char *
gfx_tess_domain_text(enum d3d12_tess_domain domain)
{
   switch (domain) {
   case D3D12_TESS_DOMAIN_TRI:
      return "tri";
   case D3D12_TESS_DOMAIN_QUAD:
      return "quad";
   case D3D12_TESS_DOMAIN_ISOLINE:
      return "isoline";
   default:
      return "unspecified";
   }
}

static const char *
gfx_tess_partitioning_text(enum d3d12_tess_partitioning partitioning)
{
   switch (partitioning) {
   case D3D12_TESS_PARTITIONING_INTEGER:
      return "integer";
   case D3D12_TESS_PARTITIONING_FRACTIONAL_ODD:
      return "fractional_odd";
   case D3D12_TESS_PARTITIONING_FRACTIONAL_EVEN:
      return "fractional_even";
   default:
      return "unspecified";
   }
}

static const char *
gfx_tess_output_text(enum d3d12_tess_output_topology output)
{
   switch (output) {
   case D3D12_TESS_OUTPUT_POINTS:
      return "point";
   case D3D12_TESS_OUTPUT_LINE:
      return "line";
   case D3D12_TESS_OUTPUT_TRIANGLE_CW:
      return "triangle_cw";
   case D3D12_TESS_OUTPUT_TRIANGLE_CCW:
      return "triangle_ccw";
   default:
      return "unspecified";
   }
}

/* d3d12_tess_check_stages 与 d3d12_tess_check_patch_consumer 的拒绝说明：按结果
 * 码写出字段与取值。 */
static void
gfx_tess_stages_reason(char *reason, size_t reason_size,
                       const struct d3d12_tess_check_result *result,
                       unsigned topology_type, const char *handles)
{
   switch (result->code) {
   case D3D12_TESS_CHECK_UNPAIRED_STAGE:
      snprintf(reason, reason_size,
               "exactly one of the hull and domain shaders is set (%s), the "
               "presence of both a Hull Shader and a Domain Shader enables "
               "tessellation and a single stage is undefined",
               handles);
      break;
   case D3D12_TESS_CHECK_TOPOLOGY_NOT_PATCH:
      snprintf(reason, reason_size,
               "hull and domain shaders are set but PrimitiveTopologyType=%u "
               "is not patch (4), a tessellating pipeline state needs the "
               "patch topology type",
               topology_type);
      break;
   case D3D12_TESS_CHECK_PATCH_WITHOUT_TESS:
      snprintf(reason, reason_size,
               "PrimitiveTopologyType=%u (patch) without the hull and domain "
               "stages needs a geometry shader or stream output; an "
               "untessellated patch that reaches the rasterizer is undefined "
               "(D3D11.3 functional specification 11.8.1.3)",
               topology_type);
      break;
   default:
      snprintf(reason, reason_size, "tessellation stage check failed (%d)",
               (int)result->code);
      break;
   }
}

/* d3d12_tess_check_compat 的拒绝说明：写出判定的字段与外壳、域两段及几何段的
 * 取值。 */
static void
gfx_tess_compat_reason(char *reason, size_t reason_size,
                       const struct d3d12_tess_check_result *result,
                       const struct d3d12_tess_stage_info *hull,
                       const struct d3d12_tess_stage_info *domain,
                       enum d3d12_tess_geometry_input geometry_input)
{
   snprintf(reason, reason_size,
            "%s: hull domain=%s partitioning=%s output=%s output control "
            "points=%u input control points=%u, domain domain=%s input "
            "control points=%u, geometry input primitive=%u",
            result->field, gfx_tess_domain_text(hull->domain),
            gfx_tess_partitioning_text(hull->partitioning),
            gfx_tess_output_text(hull->output), hull->output_control_points,
            hull->input_control_points, gfx_tess_domain_text(domain->domain),
            domain->input_control_points, (unsigned)geometry_input);
}

/* 建成之后的一行详细行：逐个被使用的附件写出 Vulkan 的混合开关、颜色与 alpha 的
 * 源因子、目的因子与运算（VkBlendFactor、VkBlendOp 的数值）及写掩码。建成行装不下
 * 这些字段，单独成行。 */
static void
gfx_log_blend_attachments(const struct d3d12_pipeline_gfx *pso,
                          const struct d3d12_vk_color_blend_state *blend)
{
   char line[768];
   size_t used;
   unsigned count;
   unsigned i;

   if (!d3d12_log_verbose_enabled())
      return;
   count = blend->attachment_count;
   used = (size_t)snprintf(line, sizeof(line),
                           "pfnCreatePipelineState: pipeline state %p blend "
                           "attachments (Vulkan values, %u used, %s):",
                           (const void *)pso, count,
                           blend->independent_blend_enable ? "independent"
                                                           : "all from RT[0]");
   for (i = 0; i < count && used < sizeof(line); i++) {
      const struct d3d12_vk_blend_attachment *att = &blend->attachments[i];

      used += (size_t)snprintf(
         line + used, sizeof(line) - used,
         "%s RT[%u] blend=%u color=%u/%u/op%u alpha=%u/%u/op%u mask=0x%x",
         i == 0 ? "" : ",", i, (unsigned)att->blend_enable,
         (unsigned)att->src_color_blend_factor,
         (unsigned)att->dst_color_blend_factor, (unsigned)att->color_blend_op,
         (unsigned)att->src_alpha_blend_factor,
         (unsigned)att->dst_alpha_blend_factor, (unsigned)att->alpha_blend_op,
         att->color_write_mask);
   }
   d3d12_log_verbose("%s", line);
}

/* 一个格式的能力：后端表的 format_features 交回的三组特性位。dev 为空、后端表或
 * 这一项缺席时返回假，调用方只判有没有 Vulkan 格式。 */
static bool
gfx_format_features(struct d3d12_device *dev, enum pipe_format pipe,
                    struct d3d12_format_features *out)
{
   memset(out, 0, sizeof(*out));
   if (dev == NULL || dev->backend == NULL ||
       dev->backend->format_features == NULL)
      return false;
   return dev->backend->format_features(dev, (uint32_t)pipe, out) == S_OK;
}

/* 一个渲染目标格式的去向，按 vkd3d-proton 的渲染目标循环（libs/vkd3d/state.c）：
 * UNKNOWN、在表内而不能作颜色附件（d3d12_format_rtv_pipe 返回 NONE，或格式能力
 * 没有颜色附件位）的格式当作空附件，只有格式不在表内才是参数错误。原因：运行时
 * 对这些格式不校验，开发板实测建管线状态被拒时设备被移除。 */
enum gfx_rt_class {
   GFX_RT_LIVE,
   GFX_RT_NULL,
   GFX_RT_INVALID,
};

/* index 是渲染目标序号，只进说明。why 收空附件或拒绝的说明。换算只经
 * d3d12_format_rtv_pipe：着色器编译与绘制两处用同一个函数（后端的
 * d3d12_panvk_rtv_vk_format）。 */
static enum gfx_rt_class
gfx_color_format(struct d3d12_device *dev, unsigned index, DXGI_FORMAT format,
                 char *why, size_t why_size)
{
   struct d3d12_format_features features;
   enum pipe_format pipe;
   bool listed;

   if (format == DXGI_FORMAT_UNKNOWN)
      return GFX_RT_NULL;
   pipe = d3d12_format_rtv_pipe(format, &listed);
   if (!listed) {
      snprintf(why, why_size,
               "render target %u format %u is not a DXGI format this driver "
               "knows",
               index, (unsigned)format);
      return GFX_RT_INVALID;
   }
   if (pipe == PIPE_FORMAT_NONE) {
      snprintf(why, why_size,
               "render target %u format %u has no color format, it is treated "
               "as a null attachment",
               index, (unsigned)format);
      return GFX_RT_NULL;
   }
   if (gfx_format_features(dev, pipe, &features) &&
       (features.optimal_tiling & D3D12_FORMAT_FEATURE_COLOR_ATTACHMENT) == 0) {
      snprintf(why, why_size,
               "render target %u format %u is not supported as a render target "
               "(pipe format %u, optimal tiling features 0x%llx), it is treated "
               "as a null attachment",
               index, (unsigned)format, (unsigned)pipe,
               (unsigned long long)features.optimal_tiling);
      return GFX_RT_NULL;
   }
   return GFX_RT_LIVE;
}

/* 深度格式的去向，按 vkd3d-proton 的深度格式一段：换算只经 d3d12_format_dsv
 * （绘制一侧与深度偏移的单位用同一个结果，dsv 交出它）。在表内而不能作深度模板
 * 目标、或格式能力没有深度模板附件位的格式按没有深度模板附件处理（dsv 交出
 * UNKNOWN 的回答）；格式不在表内返回 GFX_RT_INVALID，调用方只在深度格式用得上时
 * 把它当参数错误。 */
static enum gfx_rt_class
gfx_depth_format(struct d3d12_device *dev, DXGI_FORMAT format,
                 struct d3d12_format_dsv_info *dsv, char *why,
                 size_t why_size)
{
   struct d3d12_format_features features;

   if (!d3d12_format_dsv(format, dsv)) {
      snprintf(why, why_size,
               "depth format %u is not a DXGI format this driver knows",
               (unsigned)format);
      return GFX_RT_INVALID;
   }
   if (format == DXGI_FORMAT_UNKNOWN)
      return GFX_RT_NULL;
   if (dsv->pipe == PIPE_FORMAT_NONE) {
      snprintf(why, why_size,
               "depth format %u is not bindable as a depth stencil target, it "
               "is treated as no depth stencil attachment",
               (unsigned)format);
      d3d12_format_dsv(DXGI_FORMAT_UNKNOWN, dsv);
      return GFX_RT_NULL;
   }
   if (gfx_format_features(dev, dsv->pipe, &features) &&
       (features.optimal_tiling & D3D12_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT) ==
          0) {
      snprintf(why, why_size,
               "depth format %u is not supported as a depth stencil target "
               "(pipe format %u, optimal tiling features 0x%llx), it is treated "
               "as no depth stencil attachment",
               (unsigned)format, (unsigned)dsv->pipe,
               (unsigned long long)features.optimal_tiling);
      d3d12_format_dsv(DXGI_FORMAT_UNKNOWN, dsv);
      return GFX_RT_NULL;
   }
   return GFX_RT_LIVE;
}

/* 采样数能不能用：1 恒可；2、4、8、16 要附件格式或设备的无附件上限支持。有非空附件
 * 时看每个附件格式在这一采样数下有没有质量档（d3d12_format_check_multisample_quality_levels，
 * 与运行时查到的回答同一个函数，例如 v10 没有 2 采样）。没有颜色渲染目标也没有深度
 * 模板附件时按无附件渲染的采样数上限判（d3d12_fsc_rules.h 的
 * d3d12_fsc_no_attachment_sample_counts）：Vulkan 的光栅化采样数必须等于管线定下的
 * 采样数，没有附件时由这个上限定，不走格式能力——按某个颜色格式判会拒绝设备支持的
 * 档（例如 16）。上限取 0（架构没有实测值）时退回格式能力的回答，与本项接入之前
 * 相同。不满足时写出格式与采样数，或写出设备上限与架构。 */
static bool
gfx_sample_count_supported(struct d3d12_device *dev,
                           const struct d3d12_pipeline_gfx_checked *out,
                           unsigned live_render_targets, unsigned count,
                           char *why, size_t why_size)
{
   D3D12DDI_HDEVICE hdev;
   DXGI_FORMAT formats[D3D12_PIPELINE_GFX_RENDER_TARGETS + 1];
   unsigned n = 0;
   unsigned i;

   if (count == 1)
      return true;
   if (count != 2 && count != 4 && count != 8 && count != 16) {
      snprintf(why, why_size,
               "SampleDesc.Count=%u is not 1, 2, 4, 8 or 16", count);
      return false;
   }
   if (live_render_targets == 0 && out->dsv_format == DXGI_FORMAT_UNKNOWN) {
      struct d3d12_caps_adapter_hw hw;
      unsigned arch = 0;
      unsigned mask;

      if (dev->backend != NULL && dev->backend->adapter_hw != NULL &&
          dev->backend->adapter_hw(dev, &hw) && hw.valid)
         arch = d3d12_arch_from_gpu_id(hw.gpu_id);
      mask = d3d12_fsc_no_attachment_sample_counts(arch);
      if (mask != 0) {
         if ((mask & count) != 0)
            return true;
         snprintf(why, why_size,
                  "SampleDesc.Count=%u is not in the sample counts a pipeline "
                  "state without render targets and a depth stencil view "
                  "supports (framebufferNoAttachmentsSampleCounts=0x%x, "
                  "architecture %u)",
                  count, mask, arch);
         return false;
      }
   }
   for (i = 0; i < out->render_target_count; i++) {
      if (out->render_target_formats[i] != DXGI_FORMAT_UNKNOWN)
         formats[n++] = out->render_target_formats[i];
   }
   if (out->dsv_format != DXGI_FORMAT_UNKNOWN)
      formats[n++] = out->dsv_format;
   if (n == 0)
      formats[n++] = DXGI_FORMAT_R8G8B8A8_UNORM;

   memset(&hdev, 0, sizeof(hdev));
   hdev.pDrvPrivate = dev;
   for (i = 0; i < n; i++) {
      UINT levels = 0;

      d3d12_format_check_multisample_quality_levels(
         hdev, formats[i], count, D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE,
         &levels);
      if (levels == 0) {
         snprintf(why, why_size,
                  "SampleDesc.Count=%u is not supported for format %u (no "
                  "multisample quality level)",
                  count, (unsigned)formats[i]);
         return false;
      }
   }
   return true;
}

/* 两个句柄里的程序是不是同一份代码：运行时给的哈希有 128 位，路由结构只带 64 位，
 * 取前 8 字节比较（同一份代码的哈希相同，不同代码在前 8 字节上相同的概率可以忽略）。 */
static uint64_t
gfx_so_code_hash(const D3D12DDI_SHADERCACHE_HASH *hash)
{
   uint64_t value;

   memcpy(&value, hash->Hash, sizeof(value));
   return value;
}

/* 流输出的源阶段与取字节码的句柄在日志里的写法：vs、gs、ds；没有流输出时 none。 */
static const char *
gfx_so_stage_text(enum d3d12_so_stage stage)
{
   switch (stage) {
   case D3D12_SO_STAGE_VERTEX:
      return "vs";
   case D3D12_SO_STAGE_GEOMETRY:
      return "gs";
   case D3D12_SO_STAGE_DOMAIN:
      return "ds";
   default:
      return "none";
   }
}

static const char *
gfx_so_carrier_text(enum d3d12_so_carrier carrier)
{
   switch (carrier) {
   case D3D12_SO_CARRIER_VERTEX:
      return "vs";
   case D3D12_SO_CARRIER_GEOMETRY:
      return "gs";
   case D3D12_SO_CARRIER_GEOMETRY_NULL:
      return "gs-null";
   case D3D12_SO_CARRIER_DOMAIN:
      return "ds";
   default:
      return "none";
   }
}

/* 取内部逻辑设备的图形能力：后端不在、没有 gfx_caps 入口或它回假时为假。两个
 * 入口（校验与建立）用同一份。 */
static bool
gfx_caps_read(struct d3d12_device *dev, struct d3d12_gfx_caps *out)
{
   return dev != NULL && dev->backend != NULL &&
          dev->backend->gfx_caps != NULL && dev->backend->gfx_caps(dev, out);
}


/* d3d12_pipeline_gfx_check 的四个校验段，按原次序逐段调用。入口负责清零 out 与置
 * 初始去重键；每段把 reason、*key 填成与拆分之前逐字相同的文本，任一段失败即返回，
 * 后面的段不再执行（校验顺序与返回码严格不变）。 */
static HRESULT
gfx_check_args(const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
               struct d3d12_pipeline_gfx_checked *out, char *reason,
               size_t reason_size, const char **key)
{
   char handles[192];
   unsigned i;
   HRESULT hr;

   if (args == NULL) {
      snprintf(reason, reason_size, "pArgs is NULL");
      return E_INVALIDARG;
   }

   /* 库引用、NodeMask 与 Flags 三项与计算路径共用一份判断。 */
   hr = d3d12_pipeline_check_common(args, reason, reason_size, key);
   if (hr != S_OK)
      return hr;

   /* 管线组成的判定（MeshShader.md 的管线状态一节、背景知识第 3 条）：
    *   - 有网格段时不得另有顶点、外壳、域或几何段，也不得有流输出声明（声明只能
    *     挂在顶点、几何、域三个句柄上，这三个句柄因此都得为空）；否则回
    *     E_INVALIDARG，原因写出各句柄。
    *   - 只有放大段、没有网格段：返回 E_INVALIDARG（放大段只与网格段一起编译）。
    *   - 其余组合照顶点管线的判定。
    * 网格管线不读输入布局、IBStripCutValue 与 PrimitiveTopologyType 的点线三角
    * 之分：MeshShader.md 的管线状态一节只明文规定索引缓冲与输入布局不得在管线
    * 状态里给出，后两项没有规定，按"网格管线不读"处理 [推断]。 */
   out->has_mesh = args->hMeshShader.pDrvPrivate != NULL;
   out->has_amplification = args->hAmplificationShader.pDrvPrivate != NULL;
   *key = "graphics stages";
   if (out->has_amplification && !out->has_mesh) {
      d3d12_pipeline_shader_handles(args, false, handles, sizeof(handles));
      snprintf(reason, reason_size,
               "%s set, an amplification (task) stage is only compiled together "
               "with a mesh stage, no mesh shader is given",
               handles);
      return E_INVALIDARG;
   }
   if (out->has_mesh) {
      const struct {
         const char *name;
         const void *handle;
      } so_handles[] = {
         { "hVertexShader", args->hVertexShader.pDrvPrivate },
         { "hGeometryShader", args->hGeometryShader.pDrvPrivate },
         { "hDomainShader", args->hDomainShader.pDrvPrivate },
      };

      for (i = 0; i < sizeof(so_handles) / sizeof(so_handles[0]); i++) {
         struct d3d12_shader_stream_output stream_output;

         if (so_handles[i].handle != NULL &&
             d3d12_shader_get_stream_output(
                (const struct d3d12_shader *)so_handles[i].handle,
                &stream_output) &&
             stream_output.entry_count != 0) {
            d3d12_pipeline_shader_handles(args, true, handles, sizeof(handles));
            snprintf(reason, reason_size,
                     "%s: %s=%p carries %u stream output declaration(s), a mesh "
                     "pipeline has no stream output stage",
                     handles, so_handles[i].name, so_handles[i].handle,
                     stream_output.entry_count);
            return E_INVALIDARG;
         }
      }
      if (args->hVertexShader.pDrvPrivate != NULL ||
          args->hHullShader.pDrvPrivate != NULL ||
          args->hDomainShader.pDrvPrivate != NULL ||
          args->hGeometryShader.pDrvPrivate != NULL) {
         d3d12_pipeline_shader_handles(args, true, handles, sizeof(handles));
         snprintf(reason, reason_size,
                  "%s set with hMeshShader=%p, a mesh pipeline takes a mesh "
                  "stage, an optional amplification stage and an optional pixel "
                  "stage, and no vertex, hull, domain or geometry stage",
                  handles, args->hMeshShader.pDrvPrivate);
         return E_INVALIDARG;
      }

      *key = "mesh shader object";
      if (!d3d12_shader_get_info(args->hMeshShader.pDrvPrivate, &out->mesh)) {
         snprintf(reason, reason_size,
                  "hMeshShader=%p is not a created shader object (creation was "
                  "rejected, the handle is not a shader, or the object was "
                  "already destroyed)",
                  args->hMeshShader.pDrvPrivate);
         return E_INVALIDARG;
      }
      if (out->mesh.kind != D3D12_DXIL_SHADER_MESH) {
         snprintf(reason, reason_size,
                  "hMeshShader=%p holds a shader of kind %u (program "
                  "version=0x%08x), a mesh pipeline state needs kind 13",
                  args->hMeshShader.pDrvPrivate, out->mesh.kind,
                  out->mesh.program_version);
         return E_INVALIDARG;
      }
      if (out->has_amplification) {
         *key = "amplification shader object";
         if (!d3d12_shader_get_info(args->hAmplificationShader.pDrvPrivate,
                                    &out->amplification)) {
            snprintf(reason, reason_size,
                     "hAmplificationShader=%p is not a created shader object "
                     "(creation was rejected, the handle is not a shader, or "
                     "the object was already destroyed)",
                     args->hAmplificationShader.pDrvPrivate);
            return E_INVALIDARG;
         }
         if (out->amplification.kind != D3D12_DXIL_SHADER_AMPLIFICATION) {
            snprintf(reason, reason_size,
                     "hAmplificationShader=%p holds a shader of kind %u "
                     "(program version=0x%08x), a mesh pipeline state needs "
                     "kind 14 there",
                     args->hAmplificationShader.pDrvPrivate,
                     out->amplification.kind,
                     out->amplification.program_version);
            return E_INVALIDARG;
         }
      }
   } else {
      /* 细分阶段的成对与拓扑类型（d3d12_tess_check_stages）。网格管线没有外壳、
       * 域与拓扑类型可读，整段跳过。 */
      *key = "tess stages";
      {
         struct d3d12_tess_check_result tess = d3d12_tess_check_stages(
            args->hHullShader.pDrvPrivate != NULL,
            args->hDomainShader.pDrvPrivate != NULL,
            (unsigned)args->PrimitiveTopologyType);

         if (tess.code != D3D12_TESS_CHECK_OK) {
            if (tess.code == D3D12_TESS_CHECK_UNPAIRED_STAGE)
               d3d12_pipeline_shader_handles(args, false, handles,
                                             sizeof(handles));
            gfx_tess_stages_reason(reason, reason_size, &tess,
                                   (unsigned)args->PrimitiveTopologyType,
                                   handles);
            return tess.hr;
         }
      }
   }
   *key = "root signature";
   if (args->hRootSignature.pDrvPrivate == NULL) {
      snprintf(reason, reason_size,
               "hRootSignature is NULL, a graphics pipeline state needs the "
               "root signature the shaders were created with");
      return E_INVALIDARG;
   }

   /* 拓扑类型与索引缓冲的裁剪值：网格管线不读这两项（拓扑由网格段的输出决定，
    * 网格绘制也不绑索引缓冲），不判取值。顶点管线照原样判。 */
   if (!out->has_mesh) {
      /* 补片与细分段的搭配已由 d3d12_tess_check_stages 判过（上一段），这里只拒
       * 表外取值。0（未指定）按三角形列表处理，运行时的内部图形管线交的是 1
       * （点）。 */
      *key = "topology type";
      switch ((unsigned)args->PrimitiveTopologyType) {
      case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED:
      case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT:
      case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_LINE:
      case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE:
      case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH:
         break;
      default:
         snprintf(reason, reason_size,
                  "PrimitiveTopologyType=%u is outside the five values of "
                  "D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE",
                  (unsigned)args->PrimitiveTopologyType);
         return E_INVALIDARG;
      }

      *key = "strip cut";
      if ((unsigned)args->IBStripCutValue >
          (unsigned)D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFFFFFF) {
         snprintf(reason, reason_size,
                  "IBStripCutValue=%u is outside the three values (0 disabled, "
                  "1 0xffff, 2 0xffffffff)",
                  (unsigned)args->IBStripCutValue);
         return E_INVALIDARG;
      }
   }

   *key = "render targets";
   if (args->NumRenderTargets > D3D12_PIPELINE_GFX_RENDER_TARGETS) {
      snprintf(reason, reason_size,
               "NumRenderTargets=%u exceeds the %u render targets of D3D12",
               (unsigned)args->NumRenderTargets,
               D3D12_PIPELINE_GFX_RENDER_TARGETS);
      return E_INVALIDARG;
   }
   return S_OK;
}

/* 四类着色器对象的建成校验、流输出路由与未细分补丁的消费者校验。 */
static HRESULT
gfx_check_shader_objects(
   const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
   struct d3d12_pipeline_gfx_checked *out, char *reason, size_t reason_size,
   const char **key)
{
   /* 顶点管线的顶点段必须建成；网格管线没有顶点段（网格与放大两段已在上面取
    * 出），这一句跳过。句柄不对或种类不符时拒绝，原因写出句柄、种类与期望的
    * 种类。 */
   if (!out->has_mesh) {
      *key = "vertex shader object";
      if (!d3d12_shader_get_info(args->hVertexShader.pDrvPrivate, &out->vertex)) {
         snprintf(reason, reason_size,
                  "hVertexShader=%p is not a created shader object (creation was "
                  "rejected, the handle is not a shader, or the object was "
                  "already destroyed)",
                  args->hVertexShader.pDrvPrivate);
         return E_INVALIDARG;
      }
      if (out->vertex.kind != D3D12_DXIL_SHADER_VERTEX) {
         snprintf(reason, reason_size,
                  "hVertexShader=%p holds a shader of kind %u (program "
                  "version=0x%08x), a graphics pipeline state needs kind 1",
                  args->hVertexShader.pDrvPrivate, out->vertex.kind,
                  out->vertex.program_version);
         return E_INVALIDARG;
      }
   }

   /* 着色器对象收 DXIL 与 DXBC 两种字节码，两段各按自己的字节码种类翻译
    * （gfx_translate 分路）：DXBC 的签名条目与令牌流都在对象里。 */
   out->has_pixel = args->hPixelShader.pDrvPrivate != NULL;
   if (out->has_pixel) {
      *key = "pixel shader object";
      if (!d3d12_shader_get_info(args->hPixelShader.pDrvPrivate, &out->pixel)) {
         snprintf(reason, reason_size,
                  "hPixelShader=%p is not a created shader object (creation was "
                  "rejected, the handle is not a shader, or the object was "
                  "already destroyed)",
                  args->hPixelShader.pDrvPrivate);
         return E_INVALIDARG;
      }
      if (out->pixel.kind != D3D12_DXIL_SHADER_PIXEL) {
         snprintf(reason, reason_size,
                  "hPixelShader=%p holds a shader of kind %u (program "
                  "version=0x%08x), a graphics pipeline state needs kind 0",
                  args->hPixelShader.pDrvPrivate, out->pixel.kind,
                  out->pixel.program_version);
         return E_INVALIDARG;
      }
   }

   /* 有几何句柄时须是建成的对象。种类 2 是几何段。带流输出的无程序对象和带
    * 流输出的顶点或域程序也可放在几何句柄，源阶段由 d3d12_so_route 选定。 */
   out->has_geometry =
      !out->has_mesh && args->hGeometryShader.pDrvPrivate != NULL;
   if (out->has_geometry) {
      *key = "geometry shader object";
      if (!d3d12_shader_get_info(args->hGeometryShader.pDrvPrivate,
                                 &out->geometry)) {
         snprintf(reason, reason_size,
                  "hGeometryShader=%p is not a created shader object (creation "
                  "was rejected, the handle is not a shader, or the object was "
                  "already destroyed)",
                  args->hGeometryShader.pDrvPrivate);
         return E_INVALIDARG;
      }
      if (out->geometry.kind != D3D12_DXIL_SHADER_GEOMETRY) {
         struct d3d12_shader_stream_output stream_output;

         if ((out->geometry.kind != D3D12_DXIL_SHADER_VERTEX &&
              out->geometry.kind != D3D12_DXIL_SHADER_DOMAIN &&
              out->geometry.kind != D3D12_SHADER_KIND_NO_PROGRAM) ||
             !d3d12_shader_get_stream_output(
                (const struct d3d12_shader *)args->hGeometryShader.pDrvPrivate,
                &stream_output)) {
            snprintf(reason, reason_size,
                     "hGeometryShader=%p holds a shader of kind %u (program "
                     "version=0x%08x), a graphics pipeline state needs kind 2 "
                     "there, or a stream output object with vertex, domain or "
                     "no program when there is no geometry stage",
                     args->hGeometryShader.pDrvPrivate, out->geometry.kind,
                     out->geometry.program_version);
            return E_INVALIDARG;
         }
         out->has_geometry = false;
      }
   }

   /* 外壳与域成对（d3d12_tess_check_stages 已保证），各须是建成的外壳（种类 3）
    * 与域（种类 4）着色器对象，照几何段的写法。 */
   out->has_tessellation = args->hHullShader.pDrvPrivate != NULL;
   if (out->has_tessellation) {
      *key = "hull shader object";
      if (!d3d12_shader_get_info(args->hHullShader.pDrvPrivate, &out->hull)) {
         snprintf(reason, reason_size,
                  "hHullShader=%p is not a created shader object (creation was "
                  "rejected, the handle is not a shader, or the object was "
                  "already destroyed)",
                  args->hHullShader.pDrvPrivate);
         return E_INVALIDARG;
      }
      if (out->hull.kind != D3D12_DXIL_SHADER_HULL) {
         snprintf(reason, reason_size,
                  "hHullShader=%p holds a shader of kind %u (program "
                  "version=0x%08x), a graphics pipeline state needs kind 3",
                  args->hHullShader.pDrvPrivate, out->hull.kind,
                  out->hull.program_version);
         return E_INVALIDARG;
      }
      *key = "domain shader object";
      if (!d3d12_shader_get_info(args->hDomainShader.pDrvPrivate,
                                 &out->domain)) {
         snprintf(reason, reason_size,
                  "hDomainShader=%p is not a created shader object (creation "
                  "was rejected, the handle is not a shader, or the object was "
                  "already destroyed)",
                  args->hDomainShader.pDrvPrivate);
         return E_INVALIDARG;
      }
      if (out->domain.kind != D3D12_DXIL_SHADER_DOMAIN) {
         snprintf(reason, reason_size,
                  "hDomainShader=%p holds a shader of kind %u (program "
                  "version=0x%08x), a graphics pipeline state needs kind 4",
                  args->hDomainShader.pDrvPrivate, out->domain.kind,
                  out->domain.program_version);
         return E_INVALIDARG;
      }
   }

   /* d3d12_so_route 在顶点、几何、域三个句柄中确定声明的位置与源阶段。
    * 流输出只能加在最后一个光栅化前的阶段。 */
   *key = "stream output route";
   {
      struct d3d12_so_route_input route_input[3];
      struct d3d12_so_route_result route;
      struct d3d12_shader_stream_output stream_output;
      HRESULT hr;

      memset(route_input, 0, sizeof(route_input));
      route_input[0].present = args->hVertexShader.pDrvPrivate != NULL;
      route_input[1].present = args->hGeometryShader.pDrvPrivate != NULL;
      route_input[2].present = args->hDomainShader.pDrvPrivate != NULL;
      route_input[0].stage = (enum d3d12_so_stage)out->vertex.kind;
      route_input[1].stage = (enum d3d12_so_stage)out->geometry.kind;
      route_input[2].stage = (enum d3d12_so_stage)out->domain.kind;
      route_input[0].code_hash = gfx_so_code_hash(&out->vertex.hash);
      route_input[1].code_hash = gfx_so_code_hash(&out->geometry.hash);
      route_input[2].code_hash = gfx_so_code_hash(&out->domain.hash);
      route_input[0].stream_output =
         route_input[0].present &&
         d3d12_shader_get_stream_output(
            (const struct d3d12_shader *)args->hVertexShader.pDrvPrivate,
            &stream_output);
      route_input[1].stream_output =
         route_input[1].present &&
         d3d12_shader_get_stream_output(
            (const struct d3d12_shader *)args->hGeometryShader.pDrvPrivate,
            &stream_output);
      route_input[2].stream_output =
         route_input[2].present &&
         d3d12_shader_get_stream_output(
            (const struct d3d12_shader *)args->hDomainShader.pDrvPrivate,
            &stream_output);

      hr = d3d12_so_route(route_input, &route);
      if (hr != S_OK) {
         snprintf(reason, reason_size,
                  "stream output in the vertex, geometry and domain handles "
                  "(%p, %p, %p) of kinds %u, %u and %u: %s",
                  args->hVertexShader.pDrvPrivate,
                  args->hGeometryShader.pDrvPrivate,
                  args->hDomainShader.pDrvPrivate, out->vertex.kind,
                  out->geometry.kind, out->domain.kind,
                  route.why != NULL ? route.why
                                    : "the placement is not supported");
         return hr;
      }
      out->stream_output_stage = route.stage;
      out->stream_output_carrier = route.carrier;
      out->stream_output_hash_mismatch = route.hash_mismatch;
      out->stream_output_entries = 0;
      if (route.carrier != D3D12_SO_CARRIER_NONE) {
         const void *const carriers[3] = { args->hVertexShader.pDrvPrivate,
                                           args->hGeometryShader.pDrvPrivate,
                                           args->hDomainShader.pDrvPrivate };
         const void *carrier =
            route.carrier == D3D12_SO_CARRIER_GEOMETRY_NULL
               ? args->hGeometryShader.pDrvPrivate
               : carriers[route.carrier];

         if (d3d12_shader_get_stream_output(
                (const struct d3d12_shader *)carrier, &stream_output))
            out->stream_output_entries = stream_output.entry_count;
      }

      /* 源阶段是域段时管线必须真的带着域段：没有外壳与域两段时表无处施加，
       * 按参数不合法拒绝并写出三个句柄。 */
      if (out->stream_output_stage == D3D12_SO_STAGE_DOMAIN &&
          !out->has_tessellation) {
         snprintf(reason, reason_size,
                  "hGeometryShader=%p holds a domain shader with stream output "
                  "while hHullShader=%p and hDomainShader=%p are empty, so the "
                  "pipeline state has no domain stage to write stream output",
                  args->hGeometryShader.pDrvPrivate,
                  args->hHullShader.pDrvPrivate,
                  args->hDomainShader.pDrvPrivate);
         return E_INVALIDARG;
      }
   }

   /* 未细分的补丁（补片类型而没有外壳与域段）要有去处：几何段或流输出（D3D11.3
    * 功能规范 11.8.1，d3d12_tess_check_patch_consumer）。几何段的输入是不是补丁
    * 要到翻译之后才知道，在建立一侧核（d3d12_tess_check_geometry_patch）。流输出
    * 按声明条数非 0 算：带流输出的句柄声明 0 条时不写任何输出，与 PanVK 编译入口
    * "变换反馈表条数大于 0"的判法相同。 */
   *key = "untessellated patch";
   if (!out->has_mesh) {
      struct d3d12_tess_check_result tess = d3d12_tess_check_patch_consumer(
         out->has_tessellation, out->has_geometry,
         out->stream_output_entries != 0,
         (unsigned)args->PrimitiveTopologyType);

      if (tess.code != D3D12_TESS_CHECK_OK) {
         gfx_tess_stages_reason(reason, reason_size, &tess,
                                (unsigned)args->PrimitiveTopologyType, "");
         return tess.hr;
      }
   }
   return S_OK;
}

/* 视图实例化计划（d3d12_vinst_rules，含网格管线的多视图限制）与各段根签名一致性。 */
static HRESULT
gfx_check_view_instancing(struct d3d12_device *dev,
                          const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                          struct d3d12_pipeline_gfx_checked *out, char *reason,
                          size_t reason_size, const char **key)
{
   const struct d3d12_shader_info *pixel = &out->pixel;
   char handles[192];

   /* 视图实例化：按 d3d12_vinst_rules.h 的判定次序出计划（个数、位置数组、标志
    * 与内部设备的多视图能力）。位置数组的这一份计划交给建立一侧：它按计划的
    * 摘要决定要不要按变体编、存摘要与各份着色器。能力取不到时说明后端或逻辑
    * 设备不在，写原因返回 E_FAIL（与建立一侧取能力那一段同一口径）。 */
   *key = "view instancing";
   {
      struct d3d12_vinst_request request;
      HRESULT vinst_hr;

      memset(&request, 0, sizeof(request));
      request.view_instance_count =
         (unsigned)args->ViewInstancingDesc.ViewInstanceCount;
      request.locations = args->ViewInstancingDesc.pViewInstanceLocations;
      request.flags = (uint32_t)args->ViewInstancingDesc.Flags;
      /* 两段存在标志取着色器对象校验之后的取值：几何句柄只带流输出声明时
       * has_geometry 为假，按句柄判会把这种管线误拒成"带几何段的多视图"。 */
      request.has_geometry = out->has_geometry;
      request.has_tessellation = out->has_tessellation;
      if (request.view_instance_count != 0) {
         struct d3d12_gfx_caps gfx_caps;

         if (!gfx_caps_read(dev, &gfx_caps)) {
            snprintf(reason, reason_size,
                     "ViewInstanceCount=%u pViewInstanceLocations=%p "
                     "Flags=0x%x needs the graphics capabilities of device %p "
                     "(backend %p, gfx_caps entry %s or it failed), the view "
                     "instancing declaration cannot be judged",
                     request.view_instance_count,
                     (const void *)request.locations, request.flags,
                     (void *)dev, (const void *)dev->backend,
                     dev->backend != NULL && dev->backend->gfx_caps != NULL
                        ? "present"
                        : "missing");
            return E_FAIL;
         }
         request.caps.multiview = gfx_caps.multiview;
         request.caps.max_multiview_view_count =
            gfx_caps.max_multiview_view_count;
         request.caps.multiview_geometry_shader =
            gfx_caps.multiview_geometry_shader;
         request.caps.multiview_tessellation_shader =
            gfx_caps.multiview_tessellation_shader;
         request.caps.shader_output_viewport_index =
            gfx_caps.shader_output_viewport_index;
         request.caps.multi_viewport = gfx_caps.multi_viewport;
         request.caps.shader_output_layer = gfx_caps.shader_output_layer;
      }
      vinst_hr = d3d12_vinst_plan_make(&request, &out->view_instancing);
      if (vinst_hr != S_OK) {
         /* 原因写出个数、各位置、标志与第一条错误（字段、视图下标与取值）。 */
         char locations_text[D3D12_PIPELINE_GFX_REASON_MAX];
         size_t loc_used = 0;
         unsigned v;

         locations_text[0] = '\0';
         for (v = 0; request.locations != NULL &&
                     v < request.view_instance_count &&
                     v < D3D12_VINST_MAX_VIEWS;
              v++) {
            loc_used += (size_t)snprintf(
               locations_text + loc_used, sizeof(locations_text) - loc_used,
               "%s[%u] vp=%u rt=%u", v == 0 ? "" : ", ", v,
               (unsigned)request.locations[v].ViewportArrayIndex,
               (unsigned)request.locations[v].RenderTargetArrayIndex);
         }
         snprintf(reason, reason_size,
                  "ViewInstanceCount=%u pViewInstanceLocations=%p Flags=0x%x "
                  "locations %s: view %u %s=%u, %s, %s (0x%08x)",
                  request.view_instance_count, (const void *)request.locations,
                  request.flags,
                  request.locations == NULL ? "(none)" : locations_text,
                  out->view_instancing.reject.index,
                  out->view_instancing.reject.field,
                  out->view_instancing.reject.value,
                  out->view_instancing.reject.why,
                  vinst_hr == E_NOTIMPL ? "E_NOTIMPL" : "E_INVALIDARG",
                  (unsigned)vinst_hr);
         return vinst_hr;
      }

      /* 网格管线的视图实例化只能走 view_mask 的多视图路径：逐视图展开给每份
       * 编译交一个非 0 的层号，网格段没有固定的层号写（内部编译入口按
       * state->layer != 0 拒绝网格段），因此计划选到 per_view 时返回 E_INVALIDARG。
       *
       * 多视图路径要求内部设备启用了 multiviewMeshShader。前端取不到这一位，
       * 按 PanVK 启用它的同一组条件判：meshShader（有网格段即需要）、multiview、
       * shaderOutputViewportIndex 与 multiViewport 都启用（panvk_d3d12_device.c
       * 的 multiviewMeshShader 收口）。gfx_caps 没有 meshShader 与前一项的入口，
       * 网格管线能编译本身就说明 meshShader 已启用 [推断]。 */
      if (out->has_mesh && out->view_instancing.state.view_count != 0) {
         struct d3d12_gfx_caps caps;

         if (out->view_instancing.state.per_view) {
            d3d12_pipeline_shader_handles(args, true, handles, sizeof(handles));
            snprintf(reason, reason_size,
                     "%s: ViewInstanceCount=%u (layer mask 0x%x, per view %u) "
                     "is drawn per view (%s), a mesh pipeline is compiled once "
                     "per view through the multiview path and cannot write a "
                     "fixed layer, E_INVALIDARG (0x80070057)",
                     handles, out->view_instancing.state.view_count,
                     out->view_instancing.state.layer_mask,
                     (unsigned)out->view_instancing.state.per_view,
                     out->view_instancing.per_view_why != NULL
                        ? out->view_instancing.per_view_why
                        : "the plan chose per-view expansion");
            return E_INVALIDARG;
         }
         memset(&caps, 0, sizeof(caps));
         if (!gfx_caps_read(dev, &caps) || !caps.multiview ||
             !caps.shader_output_viewport_index || !caps.multi_viewport) {
            d3d12_pipeline_shader_handles(args, true, handles, sizeof(handles));
            snprintf(reason, reason_size,
                     "%s: ViewInstanceCount=%u needs multiviewMeshShader, the "
                     "internal device enables it only with meshShader, multiview "
                     "(%d), shaderOutputViewportIndex (%d) and multiViewport "
                     "(%d) all enabled, E_INVALIDARG (0x80070057)",
                     handles, out->view_instancing.state.view_count,
                     (int)caps.multiview, (int)caps.shader_output_viewport_index,
                     (int)caps.multi_viewport);
            return E_INVALIDARG;
         }
      }
   }

   /* 各段着色器的根签名必须与管线状态的同一个：D3D12 要求着色器与管线状态用同一
    * 个根签名建出，换成另一个会让推常量与描述符布局对不上。计算路径与
    * vkd3d-proton 只用管线状态的根签名；运行时建着色器时交的是哪一个根签名（例如
    * 根签名嵌在着色器里、管线状态另给一个内容相同的对象时）没有参考，只能上板
    * 定论：比较照旧，不同时另写一行各段句柄，供开发板判定。 */
   *key = "root signature mismatch";
   {
      bool differs;

      if (out->has_mesh) {
         differs = out->mesh.root_signature.pDrvPrivate !=
            args->hRootSignature.pDrvPrivate ||
            (out->has_amplification &&
             out->amplification.root_signature.pDrvPrivate != args->hRootSignature.pDrvPrivate) ||
            (out->has_pixel &&
             pixel->root_signature.pDrvPrivate !=
                args->hRootSignature.pDrvPrivate);
      } else {
         differs = out->vertex.root_signature.pDrvPrivate !=
            args->hRootSignature.pDrvPrivate ||
            (out->has_tessellation &&
             (out->hull.root_signature.pDrvPrivate !=
                 args->hRootSignature.pDrvPrivate ||
              out->domain.root_signature.pDrvPrivate !=
                 args->hRootSignature.pDrvPrivate)) ||
            (args->hGeometryShader.pDrvPrivate != NULL &&
             out->geometry.root_signature.pDrvPrivate !=
                args->hRootSignature.pDrvPrivate) ||
            (out->has_pixel &&
             pixel->root_signature.pDrvPrivate !=
                args->hRootSignature.pDrvPrivate);
      }
      if (differs) {
         if (out->has_mesh) {
            d3d12_log_once(
               "pfnCreatePipelineState", "root signature differs",
               "pfnCreatePipelineState: root signature differs: pipeline state "
               "hRootSignature=%p, mesh shader hRootSignature=%p, amplification "
               "shader hRootSignature=%p, pixel shader hRootSignature=%p",
               args->hRootSignature.pDrvPrivate,
               out->mesh.root_signature.pDrvPrivate,
               out->has_amplification
                  ? out->amplification.root_signature.pDrvPrivate
                  : NULL,
               out->has_pixel ? pixel->root_signature.pDrvPrivate : NULL);
            snprintf(reason, reason_size,
                     "hRootSignature=%p differs from the root signature the "
                     "shaders were created with (hMeshShader=%p, "
                     "hAmplificationShader=%p, hPixelShader=%p), a pipeline "
                     "state and its shaders share one root signature",
                     args->hRootSignature.pDrvPrivate,
                     out->mesh.root_signature.pDrvPrivate,
                     out->has_amplification
                        ? out->amplification.root_signature.pDrvPrivate
                        : NULL,
                     out->has_pixel ? pixel->root_signature.pDrvPrivate : NULL);
         } else {
            d3d12_log_once(
               "pfnCreatePipelineState", "root signature differs",
               "pfnCreatePipelineState: root signature differs: pipeline state "
               "hRootSignature=%p, vertex shader hRootSignature=%p, hull shader "
               "hRootSignature=%p, domain shader hRootSignature=%p, geometry "
               "shader hRootSignature=%p, pixel shader hRootSignature=%p",
               args->hRootSignature.pDrvPrivate,
               out->vertex.root_signature.pDrvPrivate,
               out->has_tessellation ? out->hull.root_signature.pDrvPrivate
                                     : NULL,
               out->has_tessellation ? out->domain.root_signature.pDrvPrivate
                                     : NULL,
               args->hGeometryShader.pDrvPrivate != NULL
                  ? out->geometry.root_signature.pDrvPrivate
                  : NULL,
               out->has_pixel ? pixel->root_signature.pDrvPrivate : NULL);
            snprintf(reason, reason_size,
                     "hRootSignature=%p differs from the root signature the "
                     "shaders were created with (hVertexShader=%p, "
                     "hHullShader=%p, hDomainShader=%p, hGeometryShader=%p, "
                     "hPixelShader=%p), a pipeline state and its shaders share "
                     "one root signature",
                     args->hRootSignature.pDrvPrivate,
                     out->vertex.root_signature.pDrvPrivate,
                     out->has_tessellation
                        ? out->hull.root_signature.pDrvPrivate
                        : NULL,
                     out->has_tessellation
                        ? out->domain.root_signature.pDrvPrivate
                        : NULL,
                     args->hGeometryShader.pDrvPrivate != NULL
                        ? out->geometry.root_signature.pDrvPrivate
                        : NULL,
                     out->has_pixel ? pixel->root_signature.pDrvPrivate : NULL);
         }
         return E_INVALIDARG;
      }
   }
   return S_OK;
}

/* 三种状态对象与元素布局、子状态对象的库引用、渲染目标与深度格式、采样描述与
 * 强制采样数计划，以及摘要用的收尾字段。 */
static HRESULT
gfx_check_states_and_formats(
   struct d3d12_device *dev,
   const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
   struct d3d12_pipeline_gfx_checked *out, char *reason, size_t reason_size,
   const char **key)
{
   unsigned i;

   d3d12_root_signature_get_layout(args->hRootSignature.pDrvPrivate,
                                   &out->root_signature);
   /* 三种状态对象：图形管线状态要求三个都在，且都是建成的对象。 */
   *key = "blend state object";
   if (!d3d12_blend_state_get_desc(args->hBlendState.pDrvPrivate, &out->blend)) {
      snprintf(reason, reason_size,
               "hBlendState=%p is not a created blend state object, a graphics "
               "pipeline state needs one",
               args->hBlendState.pDrvPrivate);
      return E_INVALIDARG;
   }
   *key = "rasterizer state object";
   if (!d3d12_rasterizer_state_get_desc(args->hRasterizerState.pDrvPrivate,
                                        &out->rasterizer)) {
      snprintf(reason, reason_size,
               "hRasterizerState=%p is not a created rasterizer state object, a "
               "graphics pipeline state needs one",
               args->hRasterizerState.pDrvPrivate);
      return E_INVALIDARG;
   }
   *key = "depth stencil state object";
   if (!d3d12_depth_stencil_state_get_desc(args->hDepthStencilState.pDrvPrivate,
                                           &out->depth_stencil)) {
      snprintf(reason, reason_size,
               "hDepthStencilState=%p is not a created depth stencil state "
               "object, a graphics pipeline state needs one",
               args->hDepthStencilState.pDrvPrivate);
      return E_INVALIDARG;
   }

   /* 输入布局可以没有（开发板实测的内部图形管线 hElementLayout=NULL），有句柄
    * 时须是建成的对象。网格管线不读输入布局（MeshShader.md 的管线状态一节），
    * 有句柄也不查、不复制。 */
   *key = "element layout object";
   if (!out->has_mesh && args->hElementLayout.pDrvPrivate != NULL &&
       !d3d12_element_layout_get_info(args->hElementLayout.pDrvPrivate,
                                      &out->elements)) {
      snprintf(reason, reason_size,
               "hElementLayout=%p is not a created element layout object",
               args->hElementLayout.pDrvPrivate);
      return E_INVALIDARG;
   }

   /* 四种对象建立时不判库引用，原样存在对象里。本驱动的管线库只存管线状态
    * （每条是一条管线状态的着色器），不存这些子状态对象：引用取不到时写一行原因
    * （对象、库句柄与下标），图形管线状态照普通建管线继续。这一步不拒绝，也不
    * 伪造成命中。 */
   *key = "state object library";
   {
      const struct {
         const char *name;
         const char *log_key;
         const void *object;
         const D3D12DDI_LIBRARY_REFERENCE_0010 *library;
      } refs[] = {
         { "hBlendState", "blend state library", args->hBlendState.pDrvPrivate,
           &out->blend.LibraryReference },
         { "hRasterizerState", "rasterizer state library",
           args->hRasterizerState.pDrvPrivate, &out->rasterizer.LibraryReference },
         { "hDepthStencilState", "depth stencil state library",
           args->hDepthStencilState.pDrvPrivate,
           &out->depth_stencil.LibraryReference },
         { "hElementLayout", "element layout library",
           args->hElementLayout.pDrvPrivate, &out->elements.library },
      };

      for (i = 0; i < sizeof(refs) / sizeof(refs[0]); i++) {
         if (refs[i].library->hLibrary.pDrvPrivate == NULL)
            continue;
         d3d12_log_once("pfnCreatePipelineState", refs[i].log_key,
                        "pfnCreatePipelineState: %s=%p has "
                        "LibraryReference.hLibrary=%p PipelineIndex=%u, but the "
                        "pipeline library stores pipeline states only and has no "
                        "entry for this state object; the graphics pipeline state "
                        "is built from the state object's own copy",
                        refs[i].name, refs[i].object,
                        refs[i].library->hLibrary.pDrvPrivate,
                        (unsigned)refs[i].library->PipelineIndex);
      }
   }

   /* 渲染目标与深度格式：只查用到的几项，未用到的槽不读。 */
   /* 渲染目标格式：个数照 NumRenderTargets（渲染通道里绑的附件个数要与管线的
    * 一致），用不上的槽记成 UNKNOWN（空附件）。没有像素着色器时全部当空附件
    * （vkd3d-proton 的做法：没有像素着色器时不访问渲染目标，应用可能留着与管线
    * 不符的格式）。render_target_formats 存的是去向定下之后的格式，编译与绘制按
    * 它换算；declared_render_target_formats 原样存应用声明的格式，绘制时的格式
    * 比对用它。空附件的第一条说明存进 null_note，由建立入口写一行。 */
   *key = "render target format";
   out->render_target_count = args->NumRenderTargets;
   for (i = 0; i < out->render_target_count; i++) {
      char why[192];
      enum gfx_rt_class rt_class;

      why[0] = '\0';
      out->declared_render_target_formats[i] = args->RTVFormats[i];
      out->render_target_formats[i] = args->RTVFormats[i];
      if (!out->has_pixel) {
         out->render_target_formats[i] = DXGI_FORMAT_UNKNOWN;
         out->null_attachment_mask |= 1u << i;
         continue;
      }
      rt_class = gfx_color_format(dev, i, args->RTVFormats[i], why, sizeof(why));
      if (rt_class == GFX_RT_INVALID) {
         snprintf(reason, reason_size, "%s", why);
         return E_INVALIDARG;
      }
      if (rt_class == GFX_RT_NULL) {
         out->render_target_formats[i] = DXGI_FORMAT_UNKNOWN;
         out->null_attachment_mask |= 1u << i;
         if (why[0] != '\0' && out->null_note[0] == '\0')
            snprintf(out->null_note, sizeof(out->null_note), "%s", why);
      }
   }
   /* 深度格式只在用得上时才判是否合法，按 vkd3d-proton：深度测试、模板测试、
    * 深度范围测试都关、也没有深度偏移（DepthBias、SlopeScaledDepthBias 与动态
    * 深度偏移标志）时，它不看 DSVFormat [参考: ext-src/vkd3d-proton/libs/vkd3d/
    * state.c:5655-5694]。这时表外的取值按没有深度模板附件处理并写一行说明，不回
    * E_INVALIDARG（拒绝会使运行时移除设备）。 */
   *key = "depth format";
   out->dsv_format = args->DSVFormat;
   {
      const bool dsv_used =
         out->depth_stencil.DepthEnable || out->depth_stencil.StencilEnable ||
         out->depth_stencil.DepthBoundsTestEnable ||
         out->rasterizer.DepthBias != 0.0f ||
         out->rasterizer.SlopeScaledDepthBias != 0.0f ||
         ((unsigned)args->Flags &
          (unsigned)D3D12DDI_PIPELINE_STATE_FLAG_DYNAMIC_DEPTH_BIAS) != 0;
      char why[192];

      why[0] = '\0';
      switch (gfx_depth_format(dev, args->DSVFormat, &out->dsv, why,
                               sizeof(why))) {
      case GFX_RT_INVALID:
         if (dsv_used) {
            snprintf(reason, reason_size, "%s", why);
            return E_INVALIDARG;
         }
         d3d12_format_dsv(DXGI_FORMAT_UNKNOWN, &out->dsv);
         out->dsv_format = DXGI_FORMAT_UNKNOWN;
         if (out->null_note[0] == '\0')
            snprintf(out->null_note, sizeof(out->null_note),
                     "%s; the depth, stencil and depth bounds tests and depth "
                     "bias are off, it is treated as no depth stencil "
                     "attachment",
                     why);
         break;
      case GFX_RT_NULL:
         out->dsv_format = DXGI_FORMAT_UNKNOWN;
         if (why[0] != '\0' && out->null_note[0] == '\0')
            snprintf(out->null_note, sizeof(out->null_note), "%s", why);
         break;
      case GFX_RT_LIVE:
         break;
      }
   }

   /* 采样描述：Count 取 0 时按 1（未指定）。采样数按格式能力或无附件的设备上限收
    * （gfx_sample_count_supported），不满足时返回 E_NOTIMPL：取值合法，是本驱动缺
    * 这一档。Quality 按 vkd3d-proton 不校验（多于 1 采样时它只写一行忽略），标准
    * 样式 0xFFFFFFFF 与中心样式 0xFFFFFFFE 同样照收；原值记进摘要。 */
   *key = "sample description";
   out->sample_count = args->SampleDesc.Count == 0 ? 1u
                                                   : (unsigned)args->SampleDesc.Count;
   out->sample_quality = (unsigned)args->SampleDesc.Quality;
   {
      unsigned live_render_targets = 0;
      char why[192];

      for (i = 0; i < out->render_target_count; i++) {
         if (out->render_target_formats[i] != DXGI_FORMAT_UNKNOWN)
            live_render_targets++;
      }
      if (!gfx_sample_count_supported(dev, out, live_render_targets,
                                      out->sample_count, why, sizeof(why))) {
         snprintf(reason, reason_size, "%s (Quality=%u)", why,
                  out->sample_quality);
         return E_NOTIMPL;
      }

      /* 强制采样数与无附件采样数的计划（d3d12_fsc_rules.h）。片元段自己写不写
       * SV_Coverage 只有编译之后才知道（编译摘要的 fragment_writes_coverage 把
       * "自己写"与"加宽"都记成真），这里按不写传入：计划的 widen 是加宽请求，
       * 与进着色器缓存键的一位相同；实际加宽由后端的编译入口按片元的 NIR 判
       * （着色器自己写覆盖时不加宽）。 */
      d3d12_fsc_decide((unsigned)out->rasterizer.ForcedSampleCount,
                       out->sample_count, live_render_targets,
                       out->dsv_format != DXGI_FORMAT_UNKNOWN,
                       out->depth_stencil.DepthEnable ||
                          out->depth_stencil.StencilEnable,
                       false, &out->fsc);
   }

   out->sample_mask = (unsigned)args->SampleMask;
   out->topology_type = (unsigned)args->PrimitiveTopologyType;
   out->ib_strip_cut_value = (unsigned)args->IBStripCutValue;
   out->flags = args->Flags;
   out->node_mask = (unsigned)args->NodeMask;
   /* 点拓扑进两份变体键：D3D 没有点大小，顶点的这一变体与其余不同。网格管线不读
    * PrimitiveTopologyType（拓扑由网格段的输出决定），这一位置假。 */
   out->point_topology =
      !out->has_mesh &&
      args->PrimitiveTopologyType == D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT;
   return S_OK;
}

HRESULT
d3d12_pipeline_gfx_check(struct d3d12_device *dev,
                         const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                         struct d3d12_pipeline_gfx_checked *out, char *reason,
                         size_t reason_size, const char **key)
{
   struct d3d12_pipeline_gfx_checked local;
   HRESULT hr;

   if (out == NULL)
      out = &local;
   memset(out, 0, sizeof(*out));
   reason[0] = '\0';
   *key = "arguments";

   hr = gfx_check_args(args, out, reason, reason_size, key);
   if (hr != S_OK)
      return hr;
   hr = gfx_check_shader_objects(args, out, reason, reason_size, key);
   if (hr != S_OK)
      return hr;
   hr = gfx_check_view_instancing(dev, args, out, reason, reason_size, key);
   if (hr != S_OK)
      return hr;
   hr = gfx_check_states_and_formats(dev, args, out, reason, reason_size, key);
   if (hr != S_OK)
      return hr;

   *key = NULL;
   return S_OK;
}



/* 一段着色器译成 SPIR-V。翻译之前先按 DDI 签名条目与内部设备的图形能力查系统值：
 * 本驱动未报的能力所需的几项返回 E_NOTIMPL（原因写出条目、取值、译出要声明的能力与
 * 缺的字段）。翻译失败时写一行原因并按 unsupported 选返回码：程序不是图形五阶段
 * 返回 E_NOTIMPL，其余——包括资源映射失败——返回 E_INVALIDARG，返回码与原因的口径同
 * 计算路径（d3d12_pipeline.c 的翻译失败）。各段各按着色器对象的字节码种类选入口：
 * DXIL 用 d3d12_shader_dxil_translate_gfx_caps（多带设备上判定的着色器能力，决定
 * 三个按能力打开的翻译选项），DXBC 用 d3d12_shader_dxbc_translate_gfx（多带对象里
 * 的签名条目，合成容器要用；不带能力）。外壳（kind 3）与域（kind 4）两段走带补丁
 * 位置偏移的入口（D12-GTS-TESS）：外壳段不交偏移、翻完经 patch_location_offset_out
 * 取出，域段交入 patch_location_offset_in。gfx_caps 是 pfnCreatePipelineState 已
 * 取到的内部设备图形能力，系统值检查与三种状态的翻译读同一份。stage_name 是
 * "vertex"、"hull"、"domain"、"geometry" 或 "pixel"，只进日志。 */
static HRESULT
gfx_translate(const struct d3d12_shader_info *shader, unsigned kind,
              const struct d3d12_root_signature *root_signature,
              const struct d3d12_gfx_shader_key *key,
              const struct d3d12_shader_caps *caps,
              const struct d3d12_gfx_caps *gfx_caps, const char *stage_name,
              void *memory, unsigned patch_location_offset_in,
              unsigned *patch_location_offset_out,
              const struct d3d12_shader_dxil_view_instancing *vi,
              struct d3d12_shader_dxil_output *out)
{
   struct d3d12_dxil_program program;
   const char *reason;
   const char *sysval_key;
   char sysval_reason[D3D12_SHADER_DXIL_REASON_MAX];
   char hash[33];
   bool tess_stage = kind == D3D12_DXIL_SHADER_HULL ||
                     kind == D3D12_DXIL_SHADER_DOMAIN;

   d3d12_pipeline_hash_text(&shader->hash, hash, sizeof(hash));
   reason = d3d12_shader_dxil_check_gfx_sysvals(shader, gfx_caps, sysval_reason,
                                                sizeof(sysval_reason),
                                                &sysval_key);
   if (reason != NULL) {
      d3d12_log_once("pfnCreatePipelineState", sysval_key,
                     "pfnCreatePipelineState: graphics pipeline state %p "
                     "rejected: %s, %s shader hash %s, E_NOTIMPL (0x80004001) "
                     "returned to the runtime; nothing is translated",
                     memory, reason, stage_name, hash);
      return E_NOTIMPL;
   }
   reason = d3d12_dxil_program_read(shader->code, shader->code_size, kind,
                                    shader->hash.Hash, &program);
   if (reason != NULL) {
      d3d12_log_once("pfnCreatePipelineState", "translate failed: program",
                     "pfnCreatePipelineState: translate failed: %s, pipeline "
                     "state %p, %s shader, hash %s, E_INVALIDARG (0x80070057) "
                     "returned to the runtime",
                     reason, memory, stage_name, hash);
      return E_INVALIDARG;
   }

   if (tess_stage) {
      /* 外壳与域走带 patch 的入口（D12-GTS-TESS）：DXIL 一路带着色器能力，DXBC
      * 一路不带（合成容器的签名条目在着色器对象里）。 */
      if (shader->bytecode == D3D12_DXBC_BYTECODE_DXBC) {
         reason = d3d12_shader_dxbc_translate_gfx_patch(
            &program, shader, root_signature, key->dual_source_blending,
            key->sample_count, patch_location_offset_in,
            patch_location_offset_out, out);
      } else {
         reason = d3d12_shader_dxil_translate_gfx_caps_patch(
            &program, root_signature, caps, key->dual_source_blending,
            key->sample_count, patch_location_offset_in,
            patch_location_offset_out, vi, out);
      }
   } else if (shader->bytecode == D3D12_DXBC_BYTECODE_DXBC) {
      reason = d3d12_shader_dxbc_translate_gfx(
         &program, shader, root_signature, key->dual_source_blending,
         key->sample_count, out);
   } else {
      reason = d3d12_shader_dxil_translate_gfx_caps(
         &program, root_signature, caps, key->dual_source_blending,
         key->sample_count, vi, out);
   }
   if (reason == NULL)
      return S_OK;

   /* unsupported 为真表示本段不做（程序不是图形五阶段），返回 E_NOTIMPL；
    * 其余是参数组合的错误，资源映射失败也走这一支。 */
   d3d12_log_once("pfnCreatePipelineState",
                  out->unsupported ? "graphics shader unsupported"
                                   : "translate failed: graphics",
                  "pfnCreatePipelineState: translate failed: %s, pipeline "
                  "state %p, %s shader, hash %s, %s (0x%08x) returned to the "
                  "runtime",
                  reason, memory, stage_name, hash,
                  out->unsupported ? "E_NOTIMPL" : "E_INVALIDARG",
                  (unsigned)(out->unsupported ? E_NOTIMPL : E_INVALIDARG));
   return out->unsupported ? E_NOTIMPL : E_INVALIDARG;
}

/* 从读回（反序列化）的各段着色器取回编译摘要：经后端表的 gfx_shader_cache_info
 * 一项，前端不读 PanVK 的着色器结构（两段的二进制与共享内存、有没有片元段、
 * 写点大小与写内存的各位、片元段的五项，都由反序列化时写回着色器对象的
 * pan_shader_info 与变体重算）。多段条目命中时五段都有，两段条目只有顶点与像素
 * （任务、网格、外壳、域、几何传空）；网格管线条目交任务、网格与像素，顶点段
 * 传空。后端表或这一项缺席、或后端交回失败时写一行原因（同一原因只写第一次）
 * 并返回假，调用方按未命中处理。 */
static bool
pipeline_gfx_cached_shader_info(struct d3d12_device *dev, void *vertex_shader,
                                void *task_shader, void *mesh_shader,
                                void *hull_shader, void *domain_shader,
                                void *geometry_shader, void *fragment_shader,
                                struct d3d12_device_gfx_shader_info *out)
{
   if (dev == NULL || dev->backend == NULL ||
       dev->backend->gfx_shader_cache_info == NULL) {
      d3d12_log_once("pfnCreatePipelineState",
                     "shader cache: no graphics summary entry",
                     "pfnCreatePipelineState: device %p cannot read the summary "
                     "of the cached graphics shaders vertex %p, task %p, mesh "
                     "%p, hull %p, domain %p, geometry %p, fragment %p "
                     "(backend %p, gfx_shader_cache_info entry %s); the entries "
                     "are treated as a cache miss",
                     (void *)dev, vertex_shader, task_shader, mesh_shader,
                     hull_shader, domain_shader, geometry_shader,
                     fragment_shader,
                     (const void *)dev->backend,
                     dev->backend != NULL &&
                            dev->backend->gfx_shader_cache_info != NULL
                        ? "present"
                        : "missing");
      return false;
   }
   if (dev->backend->gfx_shader_cache_info(
          dev, vertex_shader, task_shader, mesh_shader, hull_shader,
          domain_shader, geometry_shader, fragment_shader, out) != S_OK) {
      d3d12_log_once("pfnCreatePipelineState",
                     "shader cache: graphics summary failed",
                     "pfnCreatePipelineState: device %p cannot read the summary "
                     "of the cached graphics shaders vertex %p, task %p, mesh "
                     "%p, hull %p, domain %p, geometry %p, fragment %p; the "
                     "entries are treated as a cache miss",
                     (void *)dev, vertex_shader, task_shader, mesh_shader,
                     hull_shader, domain_shader, geometry_shader,
                     fragment_shader);
      return false;
   }
   return true;
}

/* 取一对着色器对象的接口（后端表的 gfx_shader_pair_interface）。后端表或这一项
 * 缺席、或后端交回失败时写一行原因（同一原因只写第一次）并返回假。when 写在原因
 * 行里，说明是存缓存还是查缓存时取的。 */
static bool
pipeline_gfx_pair_interface(struct d3d12_device *dev, void *pso,
                            void *vertex_shader, void *fragment_shader,
                            const char *when,
                            struct d3d12_cache_stage_interface *out)
{
   if (dev == NULL || dev->backend == NULL ||
       dev->backend->gfx_shader_pair_interface == NULL) {
      d3d12_log_once("pfnCreatePipelineState",
                     "shader cache: no pair interface entry",
                     "pfnCreatePipelineState: graphics pipeline state %p "
                     "cannot read the interface of the shaders %p/%p %s "
                     "(backend %p, gfx_shader_pair_interface entry %s); the "
                     "two stages are not taken from or put into the shader "
                     "cache",
                     pso, vertex_shader, fragment_shader, when,
                     dev != NULL ? (const void *)dev->backend : NULL,
                     dev != NULL && dev->backend != NULL &&
                            dev->backend->gfx_shader_pair_interface != NULL
                        ? "present"
                        : "missing");
      return false;
   }
   if (dev->backend->gfx_shader_pair_interface(dev, vertex_shader,
                                               fragment_shader, out) != S_OK) {
      d3d12_log_once("pfnCreatePipelineState",
                     "shader cache: pair interface failed",
                     "pfnCreatePipelineState: graphics pipeline state %p "
                     "cannot read the interface of the shaders %p/%p %s; the "
                     "two stages are not taken from or put into the shader "
                     "cache",
                     pso, vertex_shader, fragment_shader, when);
      return false;
   }
   return true;
}

/* 一对一起编出的着色器对象里顶点段的配对记录：有片元段时片元段的 noperspective
 * 掩码已固化进顶点段（种类 FIXED，掩码取片元段的），没有时顶点段在绘制时读掩码
 * （种类 DYNAMIC，掩码 0）。用户态驱动存缓存与编译器插件存值都由这里取记录，两
 * 处的规则因此相同。取不到接口时返回假（原因行由 pipeline_gfx_pair_interface
 * 写）。
 *
 * 两段若是从缓存命中、经配对判定换用的一对，这里给出的记录仍可用：FIXED 的
 * 顶点段已判定掩码等于这个片元段的；DYNAMIC 的顶点段被记成 FIXED 只会让以后与
 * 掩码不同的像素段判成不符而重编，不会放过错配。 */
static bool
pipeline_gfx_vertex_pair_record(struct d3d12_device *dev, void *pso,
                                void *vertex_shader, void *fragment_shader,
                                const char *when,
                                struct d3d12_cache_pair_record *out)
{
   struct d3d12_cache_stage_interface iface;

   memset(&iface, 0, sizeof(iface));
   if (!pipeline_gfx_pair_interface(dev, pso, vertex_shader, fragment_shader,
                                    when, &iface))
      return false;
   out->kind = fragment_shader != NULL ? D3D12_CACHE_PAIR_VERTEX_FIXED
                                       : D3D12_CACHE_PAIR_VERTEX_DYNAMIC;
   out->noperspective =
      fragment_shader != NULL ? iface.pixel_noperspective : 0u;
   return true;
}

/* 两段都从运行时的缓存命中时判它们能否配成一对（d3d12_cache_rules.h 的
 * d3d12_cache_pair_check）：两段各按自己的键存取，键里只有本段的签名表，命中的
 * 顶点段可能是与另一个像素段一起编出的。相容返回真。不相容、或取不到接口时写一行
 * 原因（管线状态、两段键的前 8 字节、原因码、槽号与两边取值；同一原因码只写第一
 * 次）并返回假，调用方放掉两段、按未命中仍然一起译与编。凡返回假，两段已计的命中
 * 都经 d3d12_shader_cache_note_hits_discarded 移到未命中，汇总行的命中数只含真正
 * 换用的段。pair_mismatches 只计 NOPERSPECTIVE 与 SLOT_WIDTH 两类：它表示"两段
 * 判定为不相容"；取不到接口（后端缺项或失败）、NO_INPUT（入参为空）与
 * BAD_RECORD（记录损坏）是没能判定，不是两段不配，不计入。用户态驱动与编译器
 * 插件写的顶点段条目都带种类 DYNAMIC 或 FIXED 的记录；记录是种类 NONE（写入方
 * 没有记配对）时 noperspective 一步无从核对，写一行原因后按位宽一步的结果定。 */
static bool
pipeline_gfx_cache_pair_ok(struct d3d12_device *dev, void *pso,
                           void *vertex_shader, void *fragment_shader,
                           const struct d3d12_cache_pair_record *vertex_record,
                           const char *vertex_key_text,
                           const char *pixel_key_text)
{
   struct d3d12_cache_stage_interface iface;
   struct d3d12_cache_pair_result r;
   /* 调用方已计的命中次数：没有像素段时只查了顶点段。 */
   const unsigned stage_hits = fragment_shader != NULL ? 2u : 1u;

   memset(&iface, 0, sizeof(iface));
   if (!pipeline_gfx_pair_interface(dev, pso, vertex_shader, fragment_shader,
                                    "after both stages were cache hits",
                                    &iface)) {
      d3d12_shader_cache_note_hits_discarded(dev, stage_hits, false);
      return false;
   }

   if (vertex_record->kind == D3D12_CACHE_PAIR_NONE && iface.has_pixel) {
      d3d12_log_once("pfnCreatePipelineState",
                     "shader cache: vertex entry without pairing record",
                     "pfnCreatePipelineState: graphics pipeline state %p: the "
                     "cached vertex stage (key %s) carries no pairing record "
                     "(pairing kind 0, the writer of the entry did not "
                     "record the pairing), so its noperspective "
                     "mask cannot be compared with the pixel stage (key %s, "
                     "noperspective 0x%x); only the varying widths are "
                     "checked",
                     pso, vertex_key_text, pixel_key_text,
                     iface.pixel_noperspective);
   }

   r = d3d12_cache_pair_check(vertex_record, &iface);
   switch (r.check) {
   case D3D12_CACHE_PAIR_OK:
      return true;
   case D3D12_CACHE_PAIR_NOPERSPECTIVE:
      d3d12_log_once("pfnCreatePipelineState",
                     "shader cache: pair mismatch NOPERSPECTIVE",
                     "pfnCreatePipelineState: graphics pipeline state %p: the "
                     "cached vertex stage (key %s) and pixel stage (key %s) do "
                     "not pair: NOPERSPECTIVE, noperspective vertex 0x%x pixel "
                     "0x%x (the vertex stage was compiled with another pixel "
                     "stage); treated as a cache miss, both stages are "
                     "translated and compiled together",
                     pso, vertex_key_text, pixel_key_text, r.vertex_value,
                     r.pixel_value);
      d3d12_shader_cache_note_hits_discarded(dev, stage_hits, true);
      return false;
   case D3D12_CACHE_PAIR_SLOT_WIDTH:
      d3d12_log_once("pfnCreatePipelineState",
                     "shader cache: pair mismatch SLOT_WIDTH",
                     "pfnCreatePipelineState: graphics pipeline state %p: the "
                     "cached vertex stage (key %s) and pixel stage (key %s) do "
                     "not pair: SLOT_WIDTH, slot VAR%u vertex %u-bit pixel "
                     "%u-bit; treated as a cache miss, both stages are "
                     "translated and compiled together",
                     pso, vertex_key_text, pixel_key_text, r.slot,
                     r.vertex_value, r.pixel_value);
      d3d12_shader_cache_note_hits_discarded(dev, stage_hits, true);
      return false;
   case D3D12_CACHE_PAIR_BAD_RECORD:
      d3d12_log_once("pfnCreatePipelineState",
                     "shader cache: pair record BAD_RECORD",
                     "pfnCreatePipelineState: graphics pipeline state %p: the "
                     "pairing record of the cached vertex stage (key %s, pixel "
                     "stage key %s) has pairing kind %u (0x%x), not one of 0 "
                     "(none), 1 (dynamic mask) or 2 (fixed mask), noperspective "
                     "0x%x; BAD_RECORD, the entry is damaged or from another "
                     "format, treated as a cache miss, both stages are "
                     "translated and compiled together",
                     pso, vertex_key_text, pixel_key_text, r.vertex_value,
                     r.vertex_value, vertex_record->noperspective);
      d3d12_shader_cache_note_hits_discarded(dev, stage_hits, false);
      return false;
   case D3D12_CACHE_PAIR_NO_INPUT:
   default:
      d3d12_log_once("pfnCreatePipelineState",
                     "shader cache: pair check failed",
                     "pfnCreatePipelineState: graphics pipeline state %p: the "
                     "pairing check of the cached stages (keys %s/%s) returned "
                     "%s (%u), slot %u, vertex value 0x%x, pixel value 0x%x "
                     "(vertex record %p, pairing kind %u); treated as a cache "
                     "miss, both stages are translated and compiled together",
                     pso, vertex_key_text, pixel_key_text,
                     d3d12_cache_pair_check_name(r.check), (unsigned)r.check,
                     r.slot, r.vertex_value, r.pixel_value,
                     (const void *)vertex_record,
                     vertex_record != NULL ? vertex_record->kind : 0u);
      d3d12_shader_cache_note_hits_discarded(dev, stage_hits, false);
      return false;
   }
}

/* 链接块的比对字段：拓扑类型与流输出表。存条目的那一份与查库时请求侧的那一份都由
 * 这里填，两处的取值因此逐项相同；派生字段由调用方另填（构建时从摘要来，比对时
 * 不参与）。 */
static void
gfx_link_fill_comparison(struct d3d12_cache_link *link, unsigned topology_type,
                         bool has_stream_output, unsigned stream_output_stage,
                         const struct d3d12_so_desc *so_desc,
                         const struct d3d12_so_plan *so_plan)
{
   unsigned k;

   link->topology_type = topology_type;
   if (!has_stream_output)
      return;
   link->stream_output_stage = stream_output_stage;
   link->rasterized_stream = so_desc->rasterized_stream;
   link->so_item_count = so_plan->count;
   for (k = 0; k < D3D12_CACHE_LINK_SO_STRIDES; k++)
      link->so_strides[k] = so_plan->strides[k];
   link->clip_distance_count = so_plan->clip_count;
   link->cull_distance_count = so_plan->cull_count;
   for (k = 0; k < so_plan->count; k++) {
      const struct d3d12_so_plan_item *item = &so_plan->items[k];

      link->so_items[k].offset = item->offset;
      link->so_items[k].index = item->index;
      link->so_items[k].buffer = item->buffer;
      link->so_items[k].stream = item->stream;
      link->so_items[k].target = (uint8_t)item->target;
      link->so_items[k].first_component = item->first_component;
      link->so_items[k].count = item->count;
   }
}

/* 阶段名的文本与以 + 相接的阶段表文本（命中行与原因行用）。 */
static const char *
gfx_stage_text(unsigned stage)
{
   switch (stage) {
   case D3D12_GFX_SHADER_VERTEX:
      return "vertex";
   case D3D12_GFX_SHADER_HULL:
      return "hull";
   case D3D12_GFX_SHADER_DOMAIN:
      return "domain";
   case D3D12_GFX_SHADER_GEOMETRY:
      return "geometry";
   case D3D12_GFX_SHADER_MESH:
      return "mesh";
   case D3D12_GFX_SHADER_TASK:
      return "amplification";
   case D3D12_GFX_SHADER_PIXEL:
      return "pixel";
   default:
      return "unknown";
   }
}

static void
gfx_stage_names_text(char *out, size_t size, const unsigned *stages,
                     unsigned count)
{
   size_t used = 0;
   unsigned i;

   if (size == 0)
      return;
   out[0] = '\0';
   for (i = 0; i < count && i < D3D12_CACHE_LINK_MAX_STAGES; i++) {
      const int written = snprintf(out + used, size - used, "%s%s",
                                   i == 0 ? "" : "+",
                                   gfx_stage_text(stages[i]));

      if (written < 0 || (size_t)written >= size - used)
         break;
      used += (size_t)written;
   }
}

/* 链接块里第一处不同的比对字段与两边的取值。先按 d3d12_cache_link_compare_v5 取
 * 字段名（第 4 版各项之后接视图实例化段，次序与读校验相同），再按字段名写出两边
 * 的取值（流输出的步长与表项写出第一处不同的那一项；四个层号一起写成
 * "0/1/0/0"）。相同返回 NULL。 */
static const char *
gfx_link_difference(const struct d3d12_cache_link *request,
                    const struct d3d12_cache_link *entry, char *entry_text,
                    size_t entry_size, char *request_text,
                    size_t request_size)
{
   const char *field = d3d12_cache_link_compare_v5(request, entry);
   unsigned i;

   if (field == NULL)
      return NULL;
   if (strcmp(field, D3D12_CACHE_LINK_FIELD_TOPOLOGY) == 0) {
      snprintf(entry_text, entry_size, "%u", entry->topology_type);
      snprintf(request_text, request_size, "%u", request->topology_type);
   } else if (strcmp(field, D3D12_CACHE_LINK_FIELD_SO_SOURCE_STAGE) == 0) {
      snprintf(entry_text, entry_size, "%u", entry->stream_output_stage);
      snprintf(request_text, request_size, "%u", request->stream_output_stage);
   } else if (strcmp(field, D3D12_CACHE_LINK_FIELD_RASTERIZED_STREAM) == 0) {
      snprintf(entry_text, entry_size, "0x%x", entry->rasterized_stream);
      snprintf(request_text, request_size, "0x%x", request->rasterized_stream);
   } else if (strcmp(field, D3D12_CACHE_LINK_FIELD_SO_ITEM_COUNT) == 0) {
      snprintf(entry_text, entry_size, "%u", entry->so_item_count);
      snprintf(request_text, request_size, "%u", request->so_item_count);
   } else if (strcmp(field, D3D12_CACHE_LINK_FIELD_SO_STRIDE) == 0) {
      for (i = 0; i < D3D12_CACHE_LINK_SO_STRIDES; i++) {
         if (request->so_strides[i] != entry->so_strides[i])
            break;
      }
      snprintf(entry_text, entry_size, "%u", entry->so_strides[i]);
      snprintf(request_text, request_size, "%u", request->so_strides[i]);
   } else if (strcmp(field, D3D12_CACHE_LINK_FIELD_CLIP_COUNT) == 0) {
      snprintf(entry_text, entry_size, "%u", entry->clip_distance_count);
      snprintf(request_text, request_size, "%u", request->clip_distance_count);
   } else if (strcmp(field, D3D12_CACHE_LINK_FIELD_CULL_COUNT) == 0) {
      snprintf(entry_text, entry_size, "%u", entry->cull_distance_count);
      snprintf(request_text, request_size, "%u", request->cull_distance_count);
   } else if (strcmp(field, D3D12_CACHE_LINK_FIELD_VIEW_COUNT) == 0) {
      snprintf(entry_text, entry_size, "%u", entry->view_count);
      snprintf(request_text, request_size, "%u", request->view_count);
   } else if (strcmp(field, D3D12_CACHE_LINK_FIELD_VIEW_INSTANCE_MASKING) == 0) {
      snprintf(entry_text, entry_size, "%u", entry->mask_enabled);
      snprintf(request_text, request_size, "%u", request->mask_enabled);
   } else if (strcmp(field, D3D12_CACHE_LINK_FIELD_PER_VIEW) == 0) {
      snprintf(entry_text, entry_size, "%u", entry->per_view);
      snprintf(request_text, request_size, "%u", request->per_view);
   } else if (strcmp(field, D3D12_CACHE_LINK_FIELD_LAYER_MASK) == 0) {
      snprintf(entry_text, entry_size, "0x%x", entry->layer_mask);
      snprintf(request_text, request_size, "0x%x", request->layer_mask);
   } else if (strcmp(field, D3D12_CACHE_LINK_FIELD_VIEW_INDEX_TABLE) == 0) {
      snprintf(entry_text, entry_size, "0x%x", entry->view_index_to_view_id);
      snprintf(request_text, request_size, "0x%x",
               request->view_index_to_view_id);
   } else if (strcmp(field, D3D12_CACHE_LINK_FIELD_VIEWPORT_TABLE) == 0) {
      snprintf(entry_text, entry_size, "0x%08x", entry->view_id_to_viewport);
      snprintf(request_text, request_size, "0x%08x",
               request->view_id_to_viewport);
   } else if (strcmp(field, D3D12_CACHE_LINK_FIELD_VIEWPORT_OUTPUT) == 0) {
      snprintf(entry_text, entry_size, "%u", entry->viewport_output);
      snprintf(request_text, request_size, "%u", request->viewport_output);
   } else if (strcmp(field, D3D12_CACHE_LINK_FIELD_VIEW_LAYER) == 0) {
      snprintf(entry_text, entry_size, "%u/%u/%u/%u",
               entry->view_layers[0], entry->view_layers[1],
               entry->view_layers[2], entry->view_layers[3]);
      snprintf(request_text, request_size, "%u/%u/%u/%u",
               request->view_layers[0], request->view_layers[1],
               request->view_layers[2], request->view_layers[3]);
   } else {
      /* 流输出表项：写出第一处不同的那一项的七个字段。 */
      for (i = 0; i < request->so_item_count; i++) {
         const struct d3d12_cache_link_so_item *a = &request->so_items[i];
         const struct d3d12_cache_link_so_item *b = &entry->so_items[i];

         if (a->offset != b->offset || a->index != b->index ||
             a->buffer != b->buffer || a->stream != b->stream ||
             a->target != b->target || a->first_component != b->first_component ||
             a->count != b->count)
            break;
      }
      snprintf(entry_text, entry_size,
               "item %u offset %u index %u buffer %u stream %u target %u first "
               "%u count %u",
               i, entry->so_items[i].offset,
               (unsigned)entry->so_items[i].index,
               (unsigned)entry->so_items[i].buffer,
               (unsigned)entry->so_items[i].stream,
               (unsigned)entry->so_items[i].target,
               (unsigned)entry->so_items[i].first_component,
               (unsigned)entry->so_items[i].count);
      snprintf(request_text, request_size,
               "item %u offset %u index %u buffer %u stream %u target %u first "
               "%u count %u",
               i, request->so_items[i].offset,
               (unsigned)request->so_items[i].index,
               (unsigned)request->so_items[i].buffer,
               (unsigned)request->so_items[i].stream,
               (unsigned)request->so_items[i].target,
               (unsigned)request->so_items[i].first_component,
               (unsigned)request->so_items[i].count);
   }
   return field;
}

/* 一份变体里某一段的编译结果槽：反序列化按阶段表写进这里。不认的阶段返回 NULL。 */
static void **
gfx_library_stage_slot(struct d3d12_pipeline_gfx_variant *variant,
                       unsigned stage)
{
   switch (stage) {
   case D3D12_GFX_SHADER_VERTEX:
      return &variant->vertex;
   case D3D12_GFX_SHADER_TASK:
      return &variant->task;
   case D3D12_GFX_SHADER_MESH:
      return &variant->mesh;
   case D3D12_GFX_SHADER_HULL:
      return &variant->hull;
   case D3D12_GFX_SHADER_DOMAIN:
      return &variant->domain;
   case D3D12_GFX_SHADER_GEOMETRY:
      return &variant->geometry;
   case D3D12_GFX_SHADER_PIXEL:
      return &variant->fragment;
   default:
      return NULL;
   }
}

/* 建图形管线时按运行时的顶层 LibraryReference 从管线库换用整条图形管线状态的各段
 * 与各份：条目与本次的段组成、阶段表与链接块的比对字段相符，条目头的变体数与本次
 * 实际份数相等，各段的键逐字节相同，V × S 段都反序列化成功、每一份的摘要都读得
 * 回，才换用。任一处不符写一行原因（库句柄、下标、字段与两边的取值）并按未命中
 * 编译，不返回错误（依据见 rk3588gpu-win/docs/d3d12/cache/pipeline-library/platform.md：运行时已
 * 比对描述，驱动侧不符按未命中）。库句柄为空时不写原因。
 *
 * 次序与设计"建管线时的判定次序"第 3～10 步相同：取条目、段组成、阶段表、链接块
 * （第 5 版的比对次序，之后核变体数）、各段的键、几何补丁（只有几何段、没有细分
 * 时）、按份反序列化、每一份的摘要（取最后一份的）。第 11 步的命中行与派生字段由
 * 调用方写。一份失败时把已反序列化的全部份（含正在写的那一份）经
 * gfx_release_shaders 交回后端。 */
static bool
pipeline_gfx_library_shaders(
   struct d3d12_device *dev, void *memory,
   const D3D12DDI_LIBRARY_REFERENCE_0010 *ref, unsigned composition,
   const unsigned *stage_table, unsigned stage_count,
   const struct d3d12_cache_key *const *keys,
   const struct d3d12_cache_link *request_link, unsigned variant_count,
   struct d3d12_pipeline_gfx_variant *out_variants,
   struct d3d12_device_gfx_shader_info *out_info,
   struct d3d12_cache_link *out_link)
{
   struct d3d12_pipeline_library_entry_info entry;
   const void *library = ref->hLibrary.pDrvPrivate;
   char entry_value[192], request_value[192];
   char entry_key_text[D3D12_PIPELINE_CACHE_KEY_TEXT_MAX];
   char request_key_text[D3D12_PIPELINE_CACHE_KEY_TEXT_MAX];
   char entry_stages[96], request_stages[96];
   char log_key[64];
   const char *field;
   unsigned i, v;
   int32_t result;

   if (library == NULL)
      return false;

   if (!d3d12_pipeline_library_get_entry(library, ref->PipelineIndex, &entry)) {
      d3d12_log_once("pfnCreatePipelineState", "pipeline library: no entry",
                     "pfnCreatePipelineState: graphics pipeline state %p: "
                     "pipeline library %p PipelineIndex %u not used: the library "
                     "stores no entry at this index (%u entries); the stages are "
                     "translated and compiled",
                     memory, library, (unsigned)ref->PipelineIndex,
                     d3d12_pipeline_library_entry_count(library));
      return false;
   }

   if (entry.composition != composition) {
      d3d12_log_once("pfnCreatePipelineState",
                     "pipeline library: stage composition",
                     "pfnCreatePipelineState: graphics pipeline state %p: "
                     "pipeline library %p PipelineIndex %u not used: stage "
                     "composition differs (entry 0x%x, request 0x%x); the stages "
                     "are translated and compiled",
                     memory, library, (unsigned)ref->PipelineIndex,
                     entry.composition, composition);
      return false;
   }

   if (entry.stage_count != stage_count) {
      entry_stages[0] = '\0';
      for (i = 0; i < entry.stage_count && i < D3D12_CACHE_LINK_MAX_STAGES; i++) {
         const size_t used = strlen(entry_stages);
         snprintf(entry_stages + used, sizeof(entry_stages) - used, "%s%s",
                  i == 0 ? "" : "+", gfx_stage_text(entry.stages[i].stage));
      }
      gfx_stage_names_text(request_stages, sizeof(request_stages), stage_table,
                           stage_count);
      d3d12_log_once("pfnCreatePipelineState", "pipeline library: stage table",
                     "pfnCreatePipelineState: graphics pipeline state %p: "
                     "pipeline library %p PipelineIndex %u not used: stage table "
                     "differs (entry %u stages: %s, request %u stages: %s); the "
                     "stages are translated and compiled",
                     memory, library, (unsigned)ref->PipelineIndex,
                     entry.stage_count, entry_stages, stage_count,
                     request_stages);
      return false;
   }
   for (i = 0; i < stage_count; i++) {
      if (entry.stages[i].stage != stage_table[i]) {
         entry_stages[0] = '\0';
         for (unsigned k = 0;
              k < entry.stage_count && k < D3D12_CACHE_LINK_MAX_STAGES; k++) {
            const size_t used = strlen(entry_stages);
            snprintf(entry_stages + used, sizeof(entry_stages) - used, "%s%s",
                     k == 0 ? "" : "+", gfx_stage_text(entry.stages[k].stage));
         }
         gfx_stage_names_text(request_stages, sizeof(request_stages),
                              stage_table, stage_count);
         d3d12_log_once("pfnCreatePipelineState",
                        "pipeline library: stage table",
                        "pfnCreatePipelineState: graphics pipeline state %p: "
                        "pipeline library %p PipelineIndex %u not used: stage "
                        "table differs (entry %s, request %s); the stages are "
                        "translated and compiled",
                        memory, library, (unsigned)ref->PipelineIndex,
                        entry_stages, request_stages);
         return false;
      }
   }

   /* 段组成非 0 的条目另存一块链接块：按第 5 版的次序比比对字段（第 4 版的各项
    * 之后接视图实例化段），派生字段不比。 */
   if (composition != 0) {
      if (entry.link == NULL) {
         d3d12_log_once("pfnCreatePipelineState",
                        "pipeline library: link block",
                        "pfnCreatePipelineState: graphics pipeline state %p: "
                        "pipeline library %p PipelineIndex %u not used: link "
                        "block differs (entry none, request present); the stages "
                        "are translated and compiled",
                        memory, library, (unsigned)ref->PipelineIndex);
         return false;
      }
      field = gfx_link_difference(request_link, entry.link, entry_value,
                                  sizeof(entry_value), request_value,
                                  sizeof(request_value));
      if (field != NULL) {
         snprintf(log_key, sizeof(log_key), "pipeline library: link field %s",
                  field);
         d3d12_log_once("pfnCreatePipelineState", log_key,
                        "pfnCreatePipelineState: graphics pipeline state %p: "
                        "pipeline library %p PipelineIndex %u not used: %s "
                        "differs (entry %s, request %s); the stages are "
                        "translated and compiled",
                        memory, library, (unsigned)ref->PipelineIndex, field,
                        entry_value, request_value);
         return false;
      }
   }

   /* 条目头的变体数必须等于本次的实际份数（读校验已保证它与视图段自洽，这里再核
    * 一次，防止条目与请求方对同一份视图段得出不同的份数）。 */
   if (entry.variant_count != variant_count) {
      d3d12_log_once("pfnCreatePipelineState",
                     "pipeline library: variant count",
                     "pfnCreatePipelineState: graphics pipeline state %p: "
                     "pipeline library %p PipelineIndex %u not used: variant "
                     "count differs (entry %u, request %u); the stages are "
                     "translated and compiled",
                     memory, library, (unsigned)ref->PipelineIndex,
                     entry.variant_count, variant_count);
      return false;
   }

   /* 各段的键按阶段表次序逐字节比对（含合成像素键与网格、放大键）；第一处不同
    * 写阶段名与两边键的前 8 字节。 */
   for (i = 0; i < stage_count; i++) {
      d3d12_pipeline_cache_key_text(entry.stages[i].key, entry_key_text,
                                    sizeof(entry_key_text));
      d3d12_pipeline_cache_key_text(keys[i], request_key_text,
                                    sizeof(request_key_text));
      if (!d3d12_cache_key_equal(entry.stages[i].key, keys[i])) {
         snprintf(log_key, sizeof(log_key), "pipeline library: stage key %s",
                  gfx_stage_text(stage_table[i]));
         d3d12_log_once("pfnCreatePipelineState", log_key,
                        "pfnCreatePipelineState: graphics pipeline state %p: "
                        "pipeline library %p PipelineIndex %u not used: stage %s "
                        "key %s does not match the entry key %s; the stages are "
                        "translated and compiled",
                        memory, library, (unsigned)ref->PipelineIndex,
                        gfx_stage_text(stage_table[i]), request_key_text,
                        entry_key_text);
         return false;
      }
   }

   /* 只有几何段、没有细分时，链接块里的补丁控制点数与本次的拓扑类型要相符。读校验
    * 已保证条目一侧自洽，这一步让命中路径与未命中路径对同一组输入给出相同的拒绝
    * 结论（翻译之后的原路径同样按 d3d12_tess_check_geometry_patch 判）。 */
   if ((composition & D3D12_PIPELINE_LIBRARY_COMPOSITION_GEOMETRY) != 0 &&
       (composition & D3D12_PIPELINE_LIBRARY_COMPOSITION_TESSELLATION) == 0) {
      const struct d3d12_tess_check_result tess =
         d3d12_tess_check_geometry_patch(
            false, entry.link->geometry_patch_vertices,
            request_link->topology_type);

      if (tess.code != D3D12_TESS_CHECK_OK) {
         d3d12_log_once("pfnCreatePipelineState",
                        "pipeline library: geometry patch",
                        "pfnCreatePipelineState: graphics pipeline state %p: "
                        "pipeline library %p PipelineIndex %u not used: %s "
                        "differs (entry %u patch control points, request "
                        "topology type %u); the stages are translated and "
                        "compiled",
                        memory, library, (unsigned)ref->PipelineIndex, tess.field,
                        entry.link->geometry_patch_vertices,
                        request_link->topology_type);
         return false;
      }
   }

   /* 按份、按阶段表反序列化。第 0 份用条目的各段记录；第 1 份起用
    * d3d12_pipeline_library_get_variant_stage 取。任一段失败时把已反序列化的各份
    * （含正在写的那一份）交回后端。 */
   for (v = 0; v < variant_count; v++) {
      for (i = 0; i < stage_count; i++) {
         void **target = gfx_library_stage_slot(&out_variants[v], stage_table[i]);
         const void *payload;
         size_t payload_size;

         if (v == 0) {
            payload = entry.stages[i].data;
            payload_size = entry.stages[i].size;
         } else {
            struct d3d12_pipeline_library_variant_stage variant_stage;

            if (!d3d12_pipeline_library_get_variant_stage(
                   library, ref->PipelineIndex, v, i, &variant_stage) ||
                variant_stage.stage != stage_table[i]) {
               d3d12_log_once("pfnCreatePipelineState",
                              "pipeline library: variant table",
                              "pfnCreatePipelineState: graphics pipeline state "
                              "%p: pipeline library %p PipelineIndex %u not "
                              "used: variant table differs (variant %u stage %u "
                              "is missing, the entry stores %u variant(s) of %u "
                              "stage(s)); the stages are translated and "
                              "compiled",
                              memory, library, (unsigned)ref->PipelineIndex, v, i,
                              entry.variant_count, stage_count);
               gfx_release_shaders(dev, memory, out_variants, v + 1u,
                                   "no graphics shader destroy",
                                   "after the variant table mismatch");
               return false;
            }
            payload = variant_stage.data;
            payload_size = variant_stage.size;
         }
#ifdef D3D12_WITH_PANVK_DEVICE
         result = target != NULL ?
                     panvk_d3d12_shader_deserialize(dev->logical_device,
                                                    payload, payload_size,
                                                    target) :
                     1;
#else
         result = 1; /* 本档没有 PanVK 一侧，与反序列化失败同样处理 */
#endif
         if (result != 0 || target == NULL || *target == NULL) {
            snprintf(log_key, sizeof(log_key), "pipeline library: deserialize %s",
                     gfx_stage_text(stage_table[i]));
            d3d12_log_once("pfnCreatePipelineState", log_key,
                           "pfnCreatePipelineState: graphics pipeline state %p: "
                           "pipeline library %p PipelineIndex %u not used: stage "
                           "%s payload %zu bytes of variant %u did not "
                           "deserialize (VkResult %d), device %p; the stages are "
                           "translated and compiled",
                           memory, library, (unsigned)ref->PipelineIndex,
                           gfx_stage_text(stage_table[i]), payload_size, v,
                           (int)result, (void *)dev);
            gfx_release_shaders(dev, memory, out_variants, v + 1u,
                                "no graphics shader destroy",
                                "after the deserialize failure");
            return false;
         }
      }
   }

   /* 第 10 步：每一份调七段的摘要入口并核各对象的阶段（网格管线交放大、网格与
    * 像素，顶点管线交顶点与其余各段）。失败时已反序列化的全部份交回。摘要取最后
    * 一份的，与未命中路径按变体编时留下的那一份相同。 */
   for (v = 0; v < variant_count; v++) {
      if (!pipeline_gfx_cached_shader_info(
             dev, out_variants[v].vertex, out_variants[v].task,
             out_variants[v].mesh, out_variants[v].hull,
             out_variants[v].domain, out_variants[v].geometry,
             out_variants[v].fragment, out_info)) {
         d3d12_log_once("pfnCreatePipelineState",
                        "pipeline library: shader summary",
                        "pfnCreatePipelineState: graphics pipeline state %p: "
                        "pipeline library %p PipelineIndex %u not used: the "
                        "summary of variant %u (%u stages) is unavailable; the "
                        "stages are translated and compiled",
                        memory, library, (unsigned)ref->PipelineIndex, v,
                        stage_count);
         gfx_release_shaders(dev, memory, out_variants, variant_count,
                             "no graphics shader destroy",
                             "after the summary is unavailable");
         return false;
      }
   }

   if (composition != 0 && entry.link != NULL) {
      memset(out_link, 0, sizeof(*out_link));
      *out_link = *entry.link;
   }
   return true;
}


/* d3d12_pipeline_gfx_create 各阶段的局部上下文：原来散在函数体的中间键、状态与
 * 资源句柄都放在这里，阶段函数只收一个指针（避免二十几个参数的列表）。生命周期与
 * 原函数局部变量相同，全在栈上；跨阶段的字符串缓冲区、哈希文本、耗时与标志都保留
 * 原来的类型与初值，清零一次后由各段按原次序填写。 */
struct gfx_create_ctx {
   struct d3d12_device *dev;
   const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args;
   void *memory;
   D3D12DDI_HRTPIPELINESTATE hRTPipelineState;
   struct d3d12_pipeline_gfx *pso;

   struct d3d12_pipeline_gfx_checked checked;
   struct d3d12_shader_link_result link;
   struct d3d12_shader_link_gfx_stages_input link_input;
   struct d3d12_shader_dxil_output vertex_spirv;
   struct d3d12_shader_dxil_output task_spirv;
   struct d3d12_shader_dxil_output mesh_spirv;
   struct d3d12_shader_dxil_output hull_spirv;
   struct d3d12_shader_dxil_output domain_spirv;
   struct d3d12_shader_dxil_output geometry_spirv;
   struct d3d12_shader_dxil_output pixel_spirv;
   /* 网格管线的像素段按图元取值的输入（阶段链接的 primitive_inputs 位图），只在
    * 编译调用期间有效。 */
   struct panvk_d3d12_gfx_primitive_input primitive_inputs[32];
   unsigned primitive_input_count;
   struct d3d12_vk_color_blend_state blend;
   struct d3d12_vk_raster_state raster;
   struct d3d12_vk_depth_stencil_state depth_stencil;
   struct d3d12_vk_vertex_input vertex_input;
   struct d3d12_gfx_caps gfx_caps;
   struct d3d12_device_gfx_shader_info compiled;
   struct d3d12_cache_key vertex_cache_key;
   struct d3d12_cache_key pixel_cache_key;
   struct d3d12_cache_key hull_cache_key;
   struct d3d12_cache_key domain_cache_key;
   struct d3d12_cache_key geometry_cache_key;
   struct d3d12_cache_key mesh_cache_key;
   struct d3d12_cache_key amplification_cache_key;
   struct d3d12_cache_key_input key_input;
   struct d3d12_cache_key *cache_keys_store;
   /* 多段条目的链接记录：段组成含几何、细分、流输出、视图实例化、补空片元段或网格
    * 任一位时在堆上分配一份（见 gfx_finish）。 */
   struct d3d12_cache_link *cache_link_store;
   struct d3d12_so_desc so_desc;
   struct d3d12_so_plan so_plan;
   struct d3d12_shader_stream_output so_stream;
   const struct d3d12_root_signature *root_signature;
   /* 各变体的五段编译结果：不带视图实例化时只用第 0 份。 */
   struct d3d12_pipeline_gfx_variant variants[D3D12_VINST_MAX_VARIANTS];
   struct d3d12_gfx_view_instancing vi;
   struct d3d12_shader_dxil_view_instancing vi_spec;
   struct d3d12_vinst_state vinst;
   uint64_t t0, t1, t1_translate, t2;
   char reason_text[D3D12_PIPELINE_GFX_REASON_MAX];
   char library_hit_text[48];
   char vertex_hash[33], task_hash[33], mesh_hash[33], hull_hash[33],
      domain_hash[33], geometry_hash[33], pixel_hash[33];
   char vertex_key_text[D3D12_PIPELINE_CACHE_KEY_TEXT_MAX];
   char pixel_key_text[D3D12_PIPELINE_CACHE_KEY_TEXT_MAX];
   bool cache_usable;
   bool cache_hit;
   bool library_hit;
   /* 管线库命中且段组成非 0 时，条目的链接块拷在这里，六项派生字段在填摘要处按
    * library_link_used 从这里还原（命中时翻译被跳过）。 */
   struct d3d12_cache_link library_link;
   bool library_link_used;
   bool wireframe;
   bool depth_bounds;
   bool depth_write_enable;
   /* 应用是否给了像素着色器（在流输出的 RasterizedStream=0 丢弃之前记下）与
    * "深度范围测试要补一份空片元着色器"（只有真正没有像素着色器、光栅化也没有
    * 被丢弃时为真）。 */
   bool app_has_pixel;
   bool depth_bounds_empty_pixel;
   bool stages_cacheable;
   bool has_stream_output;
   bool stream_output_discard;
   /* 几何段输入补丁的控制点数（未细分的补丁作几何段输入），其余为 0。 */
   unsigned geometry_patch_vertices;
   /* 交给后端的采样数：无附件的管线取计划定下的无附件采样数，其余取 SampleDesc.Count。 */
   unsigned rasterization_samples;
   bool view_instancing;
   unsigned variant_count;
};

static void
gfx_create_ctx_init(struct gfx_create_ctx *ctx, struct d3d12_device *dev,
                    const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                    void *memory, D3D12DDI_HRTPIPELINESTATE hRTPipelineState)
{
   memset(ctx, 0, sizeof(*ctx));
   ctx->dev = dev;
   ctx->args = args;
   ctx->memory = memory;
   ctx->hRTPipelineState = hRTPipelineState;
   ctx->pso = memory;
   /* 不带视图实例化时只有第 0 份（d3d12_vinst_compiled_variants 会再定最终份数）。 */
   ctx->variant_count = 1;
}

/* 翻译出的各段 SPIR-V 的统一释放出口（d3d12_shader_dxil_output_free 对清零的槽
 * 是空操作）：原先每条错误路径按已译出的子集逐个释放，这里一次释放全部七段，结果
 * 相同。 */
static void
gfx_release_translated(struct gfx_create_ctx *ctx)
{
   d3d12_shader_dxil_output_free(&ctx->vertex_spirv);
   d3d12_shader_dxil_output_free(&ctx->task_spirv);
   d3d12_shader_dxil_output_free(&ctx->mesh_spirv);
   d3d12_shader_dxil_output_free(&ctx->hull_spirv);
   d3d12_shader_dxil_output_free(&ctx->domain_spirv);
   d3d12_shader_dxil_output_free(&ctx->geometry_spirv);
   d3d12_shader_dxil_output_free(&ctx->pixel_spirv);
}


/* 阶段 1：校验入口与后续诊断行、视图实例化计划、各段哈希文本、流输出承载句柄的
 * 兼容取代码、阶段链接与网格管线的每图元像素输入（原 L2445-2693）。校验拒绝时写
 * 原拒绝行并返回其 HRESULT；链接失败写原行并返回 E_INVALIDARG。 */

static HRESULT
gfx_resolve_stages(struct gfx_create_ctx *ctx)
{
   const char *reason;
   const char *key;
   HRESULT hr;
   unsigned i;

   hr = d3d12_pipeline_gfx_check(ctx->dev, ctx->args, &ctx->checked, ctx->reason_text,
                                 sizeof(ctx->reason_text), &key);
   if (hr != S_OK) {
      d3d12_log_once("pfnCreatePipelineState", key,
                     "pfnCreatePipelineState: graphics pipeline state %p "
                     "rejected: %s, device %p, hVertexShader=%p, "
                     "hPixelShader=%p, hRootSignature=%p, return 0x%08x; "
                     "nothing is translated and no count changes",
                     (void *)ctx->pso, ctx->reason_text, (void *)ctx->dev,
                     ctx->args->hVertexShader.pDrvPrivate,
                     ctx->args->hPixelShader.pDrvPrivate,
                     ctx->args->hRootSignature.pDrvPrivate, (unsigned)hr);
      return hr;
   }
   if (ctx->checked.null_note[0] != '\0')
      d3d12_log_once("pfnCreatePipelineState", "null attachment",
                     "pfnCreatePipelineState: graphics pipeline state %p: %s "
                     "(null attachment mask 0x%x); the pipeline state is built",
                     (void *)ctx->pso, ctx->checked.null_note,
                     ctx->checked.null_attachment_mask);
   if (ctx->checked.sample_count > 1 && ctx->checked.sample_quality != 0)
      d3d12_log_once("pfnCreatePipelineState", "sample quality",
                     "pfnCreatePipelineState: graphics pipeline state %p: "
                     "SampleDesc.Count=%u Quality=0x%x, the quality is ignored "
                     "(Vulkan has no quality level)",
                     (void *)ctx->pso, ctx->checked.sample_count, ctx->checked.sample_quality);
   if (ctx->checked.fsc.note[0] != '\0') {
      /* 规范未定义的组合：照计划画（强制采样数按 0 或照给），每进程每种原因写
       * 一行，写出对象、字段与取值。两种原因各一个去重键：多重采样渲染目标那一条
       * 把强制采样数按 0 处理（计划里 forced 为 0），深度模板那一条照给（非 0）。 */
      d3d12_log_once("pfnCreatePipelineState",
                     ctx->checked.fsc.forced == 0
                        ? "fsc: undefined with a multisample target"
                        : "fsc: undefined with a depth stencil view or test",
                     "pfnCreatePipelineState: graphics pipeline state %p: %s; "
                     "the pipeline state is built",
                     (void *)ctx->pso, ctx->checked.fsc.note);
   }
   /* 交给后端的采样数取这次管线的光栅化采样数：没有附件的管线由计划定下（Vulkan
    * 的光栅化采样数必须等于管线定的采样数），有附件时就是 SampleDesc.Count。 */
   ctx->rasterization_samples = ctx->checked.fsc.no_attachment_samples != 0
                              ? ctx->checked.fsc.no_attachment_samples
                              : ctx->checked.sample_count;

   /* 视图实例化：校验一侧出的计划在 checked 里。计划过的管线按变体逐个编，翻译
    * 选项与变体无关（多视图路径层掩码取整份，各变体只差图形状态与编译的视图掩码；
    * 逐视图展开各份只差两个特化常量与层号）；不做视图实例化的管线编一份，vi_spec
    * 保持全 0、各翻译入口收空。 */
   ctx->view_instancing = ctx->checked.view_instancing.state.view_count != 0;
   ctx->vinst = ctx->checked.view_instancing.state;
   ctx->variant_count = d3d12_vinst_compiled_variants(&ctx->vinst);
   if (ctx->checked.view_instancing.unknown_flags != 0)
      d3d12_log_once("pfnCreatePipelineState",
                     "view instancing: unknown flags",
                     "pfnCreatePipelineState: graphics pipeline state %p: "
                     "ViewInstancingDesc.Flags=0x%x has bits outside "
                     "ENABLE_VIEW_INSTANCE_MASKING (0x1), namely 0x%x; the bits "
                     "are ignored and the pipeline state is built",
                     (void *)ctx->pso, ctx->vinst.flags,
                     ctx->checked.view_instancing.unknown_flags);
   if (ctx->view_instancing) {
      ctx->vi_spec.view_mask = ctx->vinst.layer_mask;
      ctx->vi_spec.view_index_to_view_id = ctx->vinst.view_index_to_view_id;
      ctx->vi_spec.view_id_to_viewport = ctx->vinst.view_id_to_viewport;
      ctx->vi_spec.viewport_output = ctx->vinst.viewport_output;
      ctx->vi_spec.per_view = ctx->vinst.per_view;
      ctx->vi_spec.has_geometry = ctx->checked.has_geometry;
      ctx->vi_spec.has_domain = ctx->checked.has_tessellation;
   }

   if (ctx->checked.has_mesh) {
      d3d12_pipeline_hash_text(&ctx->checked.mesh.hash, ctx->mesh_hash,
                               sizeof(ctx->mesh_hash));
      if (ctx->checked.has_amplification)
         d3d12_pipeline_hash_text(&ctx->checked.amplification.hash, ctx->task_hash,
                                  sizeof(ctx->task_hash));
   } else {
      d3d12_pipeline_hash_text(&ctx->checked.vertex.hash, ctx->vertex_hash,
                               sizeof(ctx->vertex_hash));
   }
   if (ctx->checked.has_tessellation) {
      d3d12_pipeline_hash_text(&ctx->checked.hull.hash, ctx->hull_hash, sizeof(ctx->hull_hash));
      d3d12_pipeline_hash_text(&ctx->checked.domain.hash, ctx->domain_hash,
                               sizeof(ctx->domain_hash));
   }
   d3d12_pipeline_hash_text(&ctx->checked.geometry.hash, ctx->geometry_hash,
                            sizeof(ctx->geometry_hash));
   d3d12_pipeline_hash_text(&ctx->checked.pixel.hash, ctx->pixel_hash, sizeof(ctx->pixel_hash));

   /* 兼容几何句柄带顶点程序的放法：顶点段的字节码、签名与哈希取带声明的对象。
    * 如果几何句柄只带声明，顶点段保留自己的程序与签名。 */
   if (ctx->checked.stream_output_stage == D3D12_SO_STAGE_VERTEX &&
       ctx->checked.stream_output_carrier == D3D12_SO_CARRIER_GEOMETRY) {
      if (ctx->checked.stream_output_hash_mismatch)
         d3d12_log_once("pfnCreatePipelineState", "stream output: vertex code",
                        "pfnCreatePipelineState: graphics pipeline state %p: "
                        "hVertexShader=%p (hash %s) and hGeometryShader=%p (hash "
                        "%s) hold different code while the geometry handle holds "
                        "the stream output object; its code, signature and hash "
                        "are taken for the vertex stage and the pipeline state is "
                        "built",
                        (void *)ctx->pso, ctx->args->hVertexShader.pDrvPrivate, ctx->vertex_hash,
                        ctx->args->hGeometryShader.pDrvPrivate, ctx->geometry_hash);
      ctx->checked.vertex = ctx->checked.geometry;
      d3d12_pipeline_hash_text(&ctx->checked.vertex.hash, ctx->vertex_hash,
                               sizeof(ctx->vertex_hash));
   }

   /* 几何句柄带域程序时同样取它。只带声明时，域段保留自己的程序与签名。 */
   if (ctx->checked.stream_output_stage == D3D12_SO_STAGE_DOMAIN &&
       ctx->checked.stream_output_carrier == D3D12_SO_CARRIER_GEOMETRY) {
      if (ctx->checked.stream_output_hash_mismatch)
         d3d12_log_once("pfnCreatePipelineState", "stream output: domain code",
                        "pfnCreatePipelineState: graphics pipeline state %p: "
                        "hDomainShader=%p (hash %s) and hGeometryShader=%p (hash "
                        "%s) hold different code while the geometry handle holds "
                        "the stream output object; its code, signature and hash "
                        "are taken for the domain stage and the pipeline state is "
                        "built",
                        (void *)ctx->pso, ctx->args->hDomainShader.pDrvPrivate, ctx->domain_hash,
                        ctx->args->hGeometryShader.pDrvPrivate, ctx->geometry_hash);
      ctx->checked.domain = ctx->checked.geometry;
      d3d12_pipeline_hash_text(&ctx->checked.domain.hash, ctx->domain_hash,
                               sizeof(ctx->domain_hash));
   }

   /* 两个旗标只记录：动态深度偏移与动态裁剪值由命令列表给出（D12-DRAW），
    * 着色器的两位（跟踪、关优化）在着色器对象上同样记下后忽略。 */
   if (((unsigned)ctx->checked.flags & 0xcu) != 0) {
      d3d12_log_once("pfnCreatePipelineState", "graphics flags",
                     "pfnCreatePipelineState: graphics pipeline state %p "
                     "Flags=0x%x (dynamic depth bias 0x4, dynamic index buffer "
                     "strip cut 0x8), the bits are recorded in the pipeline "
                     "state; the values themselves come from the command list",
                     (void *)ctx->pso, (unsigned)ctx->checked.flags);
   }
   if (ctx->checked.vertex.flags != 0 || ctx->checked.mesh.flags != 0 ||
       ctx->checked.amplification.flags != 0 || ctx->checked.pixel.flags != 0) {
      d3d12_log_once("pfnCreatePipelineState", "shader flags",
                     "pfnCreatePipelineState: graphics pipeline state %p: "
                     "shader Flags=0x%x/0x%x (known flags are 0x1 shader "
                     "tracing and 0x2 disable optimization), the flags are "
                     "recorded and ignored",
                     (void *)ctx->pso,
                     (unsigned)(ctx->checked.has_mesh ? ctx->checked.mesh.flags
                                                 : ctx->checked.vertex.flags),
                     (unsigned)(ctx->checked.has_amplification
                                   ? ctx->checked.amplification.flags
                                   : ctx->checked.pixel.flags));
   }

   ctx->root_signature = ctx->args->hRootSignature.pDrvPrivate;

   /* 各段变体键：五段链接（d3d12_shader_link_gfx_stages，次序顶点→外壳→域→
    * 几何→像素）。顶点键的输入表由元素表与输入签名填，位置号与阶段链接给顶点
    * 的输出位置号同一规则；没有输入布局时表为空，翻译用缺省位置号。几何键只在
    * 有几何着色器时填，外壳键与域键只在有细分段时填，缺席的阶段键为空。 */
   ctx->link_input.vertex = ctx->checked.has_mesh ? NULL : &ctx->checked.vertex;
   ctx->link_input.task =
      ctx->checked.has_amplification ? &ctx->checked.amplification : NULL;
   ctx->link_input.mesh = ctx->checked.has_mesh ? &ctx->checked.mesh : NULL;
   ctx->link_input.hull = ctx->checked.has_tessellation ? &ctx->checked.hull : NULL;
   ctx->link_input.domain = ctx->checked.has_tessellation ? &ctx->checked.domain : NULL;
   ctx->link_input.geometry = ctx->checked.has_geometry ? &ctx->checked.geometry : NULL;
   ctx->link_input.pixel = ctx->checked.has_pixel ? &ctx->checked.pixel : NULL;
   ctx->link_input.point_topology = ctx->checked.point_topology;
   reason = d3d12_shader_link_gfx_stages(&ctx->link_input, &ctx->link);
   if (reason != NULL) {
      hr = E_INVALIDARG;
      d3d12_log_once("pfnCreatePipelineState", "graphics link failed",
                     "pfnCreatePipelineState: graphics pipeline state %p "
                     "rejected: %s, device %p, vertex hash %s, hull hash %s, "
                     "domain hash %s, geometry hash %s, pixel hash %s, return "
                     "0x%08x; nothing is translated and no count changes",
                     (void *)ctx->pso, reason, (void *)ctx->dev, ctx->vertex_hash,
                     ctx->checked.has_tessellation ? ctx->hull_hash : "(none)",
                     ctx->checked.has_tessellation ? ctx->domain_hash : "(none)",
                     ctx->checked.has_geometry ? ctx->geometry_hash : "(none)",
                     ctx->checked.has_pixel ? ctx->pixel_hash : "(none)", (unsigned)hr);
      return hr;
   }
   if (!ctx->checked.has_mesh)
      ctx->link.vertex.input_count = d3d12_element_layout_vertex_key_inputs(
         ctx->checked.vertex.input_signature, ctx->checked.vertex.input_count,
         ctx->link.vertex.input, D3D12_GFX_SHADER_KEY_MAX_IO);

   /* 网格管线的每图元像素输入：阶段链接把像素段输入里对到网格段图元输出组的
    * 项记在 primitive_inputs 的位图里，第 i 位对应 pixel.input_signature[i]。
    * 系统值（SV_PrimitiveID 一类）也占一位，但它的位置号与掩码不是寄存器直连的
    * 那两项（0 与原始掩码），照搬会把位置 0 的单分量输入误标；这张表只收用户
    * 语义的项，系统值由 PanVK 的内建变量提供。 */
   if (ctx->checked.has_mesh && ctx->checked.has_pixel) {
      for (i = 0; i < ctx->checked.pixel.input_count &&
                  ctx->primitive_input_count <
                     sizeof(ctx->primitive_inputs) / sizeof(ctx->primitive_inputs[0]);
           i++) {
         const D3D12DDIARG_SIGNATURE_ENTRY_0012 *entry =
            &ctx->checked.pixel.input_signature[i];

         if ((ctx->link.primitive_inputs & (1u << i)) == 0 ||
             (unsigned)entry->SystemValue != 0)
            continue;
         ctx->primitive_inputs[ctx->primitive_input_count].location =
            (uint32_t)entry->Register;
         ctx->primitive_inputs[ctx->primitive_input_count].mask =
            (uint32_t)entry->Mask & 0xfu;
         ctx->primitive_input_count++;
      }
   }
   return S_OK;
}
/* 缓存键的早期准备（原 L2695-2732，必须在能力读取、流输出校验与状态翻译之前执行，
 * 以保持 "no root signature hash" 日志与 cache_usable 判定的原时机）：填充模式、
 * 覆盖加宽、根签名布局哈希与运行时缓存开关。 */

static HRESULT
gfx_cache_prepare(struct gfx_create_ctx *ctx)
{
   uint64_t rsig_hash;

   /* 着色器缓存：两段的键在查缓存之前先拼好。六部分按 d3d12_cache_rules.h 的
    * 次序：ShaderCodeHash 与字节码长度各段取自自己的着色器对象，根签名布局的
    * 哈希按全量布局算（两段共用），图形阶段的变体键取阶段链接填好的那两份（顶点
    * 的输入表已按元素表补上），编译器标识取本档的构建串与翻译库版本。布局的哈希
    * 算不出来（分配失败）时键仍按哈希 0 拼出并存进对象（只供同一进程内的比对），
    * 但不查缓存、不存缓存。 */
   /* 填充模式在光栅化描述里是静态的，先在这里定下并记进两段键：线框时后端编译
    * 入口为顶点段多编一份多边形模式的软件变体（panvk_d3d12_gfx_shader.c 的
    * wireframe）；内部设备没有启用 geometryShader 时实心填充不编这份变体，两份
    * 序列化字节因此不同。像素段本身不因填充模式改变，键也带这一位：同一条图形
    * 条目的两段按同一组管线状态成对换用。 */
   ctx->wireframe = ctx->checked.rasterizer.FillMode == D3D12DDI_FILL_MODE_WIREFRAME;
   memset(&ctx->key_input, 0, sizeof(ctx->key_input));
   d3d12_cache_compiler_id_init(&ctx->key_input.compiler);
   ctx->key_input.wireframe = ctx->wireframe;
   /* 覆盖掩码加宽与填充模式同理进两段的键：加宽只改片元段的二进制，两条键仍按同一
    * 组管线状态成对拼出与成对换用（见上面填充模式一段）。这一位只由管线状态的计划
    * 给出：强制采样数大于 1、有颜色渲染目标、片元段不自己写覆盖。 */
   ctx->key_input.widen_coverage = ctx->checked.fsc.widen;
   {
      bool hash_ok = d3d12_pipeline_cache_root_signature_hash(ctx->root_signature,
                                                              &rsig_hash);

      if (hash_ok)
         ctx->key_input.root_signature_hash = rsig_hash;
      else
         d3d12_log_once("pfnCreatePipelineState",
                        "shader cache: no root signature hash",
                        "pfnCreatePipelineState: graphics pipeline state %p: "
                        "the root signature %p layout cannot be hashed (out of "
                        "memory), the shader cache is skipped for this "
                        "creation; the pipeline state is translated and "
                        "compiled as before",
                        (void *)ctx->pso, (void *)ctx->root_signature);
      /* 资源管理器没启用缓存时不查也不存，也不写命中与未命中行：编译路径与
       * 接入缓存之前逐条相同（两段的键仍拼出并存进对象，供管线库比对）。 */
      ctx->cache_usable = hash_ok && ctx->dev->shader_cache_enabled;
   }
   return S_OK;
}
/* 阶段 2：内部设备图形能力读取（取不到返回 E_FAIL）、流输出声明的路由/变换反馈
 * 校验与表计划、视图实例化与流输出/DXBC/网格逐视图、几何与细分能力要求（原
 * L2734-3000）。所有拒绝行与返回码照原样。 */

static HRESULT
gfx_validate_so_vi(struct gfx_create_ctx *ctx)
{
   HRESULT hr;
   unsigned i;

   /* 内部设备的图形能力：翻译据此判线框、深度钳制与裁剪、逻辑运算、独立混合、
    * 双源、线光栅化与顶点输入的上限。取不到时说明后端或逻辑设备不在，写原因回
    * E_FAIL。 */
   if (!gfx_caps_read(ctx->dev, &ctx->gfx_caps)) {
      d3d12_log_once("pfnCreatePipelineState", "no graphics caps",
                     "pfnCreatePipelineState: graphics pipeline state %p "
                     "rejected: device %p has no graphics capabilities (backend "
                     "%p, gfx_caps entry %s or it failed), E_FAIL (0x80004005) "
                     "returned to the runtime",
                     (void *)ctx->pso, (void *)ctx->dev, (const void *)ctx->dev->backend,
                     ctx->dev->backend != NULL && ctx->dev->backend->gfx_caps != NULL
                        ? "present"
                        : "missing");
      return E_FAIL;
   }

   /* 取声明和源阶段的输出签名，按设备的变换反馈能力校验并换算流输出表。
    * 声明不合格返回 E_INVALIDARG，能力不足返回 E_NOTIMPL。 */
   if (ctx->checked.stream_output_stage != 0) {
      const D3D12DDI_HSHADER *const carriers[3] = { &ctx->args->hVertexShader,
                                                   &ctx->args->hGeometryShader,
                                                   &ctx->args->hDomainShader };
      const void *carrier =
         ctx->checked.stream_output_carrier == D3D12_SO_CARRIER_GEOMETRY_NULL
            ? ctx->args->hGeometryShader.pDrvPrivate
            : carriers[ctx->checked.stream_output_carrier]->pDrvPrivate;
      const struct d3d12_shader_info *source;
      const D3D12DDIARG_SIGNATURE_ENTRY_0012 *signature;
      struct d3d12_so_limits limits;
      struct d3d12_so_reject reject;
      unsigned signature_count;
      char so_key[96];

      if (!d3d12_shader_get_stream_output(carrier, &ctx->so_stream)) {
         d3d12_log_once("pfnCreatePipelineState", "stream output: no segment",
                        "pfnCreatePipelineState: graphics pipeline state %p: the "
                        "shader object %p the route chose no longer carries the "
                        "stream output declarations, E_INVALIDARG (0x80070057) "
                        "returned to the runtime",
                        (void *)ctx->pso, carrier);
         return E_INVALIDARG;
      }
      ctx->so_desc.entries = ctx->so_stream.entries;
      ctx->so_desc.entry_count = ctx->so_stream.entry_count;
      ctx->so_desc.stride_count = ctx->so_stream.stride_count;
      for (i = 0; i < D3D12_SO_MAX_BUFFERS; i++)
         ctx->so_desc.strides[i] = ctx->so_stream.stride[i];
      ctx->so_desc.rasterized_stream = ctx->so_stream.rasterized_stream;

      if (ctx->checked.stream_output_stage == D3D12_SO_STAGE_VERTEX) {
         source = &ctx->checked.vertex;
      } else if (ctx->checked.stream_output_stage == D3D12_SO_STAGE_GEOMETRY) {
         source = &ctx->checked.geometry;
      } else {
         source = &ctx->checked.domain;
      }
      signature = source->output_signature;
      signature_count = source->output_count;

      /* 有外壳与域段时最后一个光栅化前的阶段是域段：流输出必须加在域段（加在顶点
       * 段时 Vulkan 的变换反馈会写在细分之后的阶段上，捕获不到正确的位置）。 */
      if (ctx->checked.stream_output_stage == D3D12_SO_STAGE_VERTEX &&
          ctx->checked.has_tessellation) {
         d3d12_log_once("pfnCreatePipelineState",
                        "stream output: before the tessellation stages",
                        "pfnCreatePipelineState: graphics pipeline state %p: "
                        "hGeometryShader=%p holds a stream output vertex shader "
                        "but hHullShader=%p and hDomainShader=%p are set; stream "
                        "output has to be added to the last stage before "
                        "rasterization, E_INVALIDARG (0x80070057) returned to the "
                        "runtime; nothing is translated",
                        (void *)ctx->pso, ctx->args->hGeometryShader.pDrvPrivate,
                        ctx->args->hHullShader.pDrvPrivate,
                        ctx->args->hDomainShader.pDrvPrivate);
         return E_INVALIDARG;
      }

      memset(&limits, 0, sizeof(limits));
      limits.transform_feedback = ctx->gfx_caps.transform_feedback;
      limits.geometry_streams = ctx->gfx_caps.geometry_streams;
      limits.rasterization_stream_select =
         ctx->gfx_caps.xfb_rasterization_stream_select;
      limits.max_streams = ctx->gfx_caps.max_xfb_streams;
      limits.max_buffers = ctx->gfx_caps.max_xfb_buffers;
      limits.max_buffer_data_size = ctx->gfx_caps.max_xfb_buffer_data_size;
      limits.max_stream_data_size = ctx->gfx_caps.max_xfb_stream_data_size;
      limits.max_buffer_data_stride = ctx->gfx_caps.max_xfb_buffer_data_stride;

      memset(&reject, 0, sizeof(reject));
      hr = d3d12_so_validate(&ctx->so_desc, ctx->checked.stream_output_stage, signature,
                             signature_count, &limits, &reject);
      if (hr != S_OK) {
         /* 同一份声明只写一次：键带字段、条目号与取值，另一份不合格的声明另写一行。 */
         snprintf(so_key, sizeof(so_key), "stream output %s %u %u",
                  reject.field != NULL ? reject.field : "?", reject.entry,
                  reject.value);
         d3d12_log_once(
            "pfnCreatePipelineState", so_key,
            "pfnCreatePipelineState: pipeline state %p: stream output entry %u "
            "%s=%u: %s (declarations %u, strides %u, buffer end offsets "
            "%u/%u/%u/%u, stage %u, carrier %s), %s (0x%08x) returned to the "
            "runtime; nothing is translated",
            (void *)ctx->pso, reject.entry,
            reject.field != NULL ? reject.field : "?", reject.value,
            reject.why != NULL ? reject.why : "-", ctx->so_desc.entry_count,
            ctx->so_desc.stride_count, d3d12_so_buffer_bytes(&ctx->so_desc, 0),
            d3d12_so_buffer_bytes(&ctx->so_desc, 1),
            d3d12_so_buffer_bytes(&ctx->so_desc, 2),
            d3d12_so_buffer_bytes(&ctx->so_desc, 3),
            (unsigned)ctx->checked.stream_output_stage,
            gfx_so_carrier_text(ctx->checked.stream_output_carrier),
            hr == E_NOTIMPL ? "E_NOTIMPL" : "E_INVALIDARG", (unsigned)hr);
         return hr;
      }

      if (!d3d12_so_plan_build(&ctx->so_desc, ctx->checked.stream_output_stage, signature,
                               signature_count, &ctx->so_plan)) {
         /* 表算不出来时 d3d12_so_plan_build 不回报名具体哪一项：失败前算出的项数
          * 记在 so_plan.count，再按声明逐条重算前缀，找出第一条加进去就失败的那一
          * 条，写出它的条目号与四个字段、已算出的项数与四个缓冲的末尾偏移。 */
         struct d3d12_so_desc prefix = ctx->so_desc;
         const unsigned items_done = ctx->so_plan.count;
         unsigned bad_entry = 0, k;

         for (k = 1; k <= ctx->so_desc.entry_count; k++) {
            prefix.entry_count = k;
            if (!d3d12_so_plan_build(&prefix, ctx->checked.stream_output_stage,
                                     signature, signature_count, &ctx->so_plan)) {
               bad_entry = k - 1;
               break;
            }
         }
         {
            const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *bad =
               &ctx->so_desc.entries[bad_entry];

            d3d12_log_once(
               "pfnCreatePipelineState", "stream output: plan",
               "pfnCreatePipelineState: graphics pipeline state %p: the stream "
               "output table cannot be built at item %u: declaration %u "
               "Stream=%u OutputSlot=%u RegisterIndex=0x%x RegisterMask=0x%x "
               "(%u items made, %u declarations, strides %u, buffer end offsets "
               "%u/%u/%u/%u, stage %u), E_INVALIDARG (0x80070057) returned to "
               "the runtime; nothing is translated",
               (void *)ctx->pso, items_done, bad_entry, bad->Stream, bad->OutputSlot,
               (unsigned)bad->RegisterIndex, (unsigned)bad->RegisterMask,
               items_done, ctx->so_desc.entry_count, ctx->so_desc.stride_count,
               d3d12_so_buffer_bytes(&ctx->so_desc, 0),
               d3d12_so_buffer_bytes(&ctx->so_desc, 1),
               d3d12_so_buffer_bytes(&ctx->so_desc, 2),
               d3d12_so_buffer_bytes(&ctx->so_desc, 3),
               (unsigned)ctx->checked.stream_output_stage);
         }
         return E_INVALIDARG;
      }
      ctx->has_stream_output = ctx->so_plan.count != 0;
      ctx->stream_output_discard =
         ctx->has_stream_output &&
         d3d12_so_rasterizer_discard(ctx->so_desc.rasterized_stream);

      /* 根签名缺允许流输出的那一位置时只写一行原因、不拒绝：本驱动不为这一位预留
       * 任何资源（与 vkd3d-proton 不同，它返回 E_INVALIDARG）。 */
      if (ctx->has_stream_output &&
          ((unsigned)ctx->checked.root_signature.flags &
           (unsigned)D3D12DDI_ROOT_SIGNATURE_FLAG_ALLOW_STREAM_OUTPUT) == 0)
         d3d12_log_once("pfnCreatePipelineState",
                        "stream output: root signature flag",
                        "pfnCreatePipelineState: graphics pipeline state %p: "
                        "hRootSignature=%p Flags=0x%x lacks "
                        "D3D12_ROOT_SIGNATURE_FLAG_ALLOW_STREAM_OUTPUT (0x%x); "
                        "the pipeline state is built because this driver "
                        "reserves no resource for the flag",
                        (void *)ctx->pso, ctx->args->hRootSignature.pDrvPrivate,
                        (unsigned)ctx->checked.root_signature.flags,
                        (unsigned)D3D12DDI_ROOT_SIGNATURE_FLAG_ALLOW_STREAM_OUTPUT);
   }

   /* 视图实例化与流输出同时出现：视图实例化规范没有写流输出按视图怎样写入
    * [参考: ext-src/DirectX-Specs/d3d/ViewInstancing.md]（全文没有流输出一节），
    * PanVK 的变换反馈与多视图同用也没有核实 [推断]；逐视图展开时每个视图各录一次
    * 绘制，流输出会按视图重复写入。两条路径都返回 E_NOTIMPL。这时还没有翻译与编译，
    * 不留半个对象。 */
   if (ctx->view_instancing && ctx->has_stream_output) {
      d3d12_log_once("pfnCreatePipelineState", "stream output: view instancing",
                     "pfnCreatePipelineState: graphics pipeline state %p "
                     "rejected: ViewInstanceCount=%u (layer mask 0x%x, per "
                     "view %u) and stream output (%u entries, source stage %s) "
                     "are both present, the view instancing specification does "
                     "not define stream output per view and the internal "
                     "device has no verified path for it, E_NOTIMPL "
                     "(0x80004001) returned to the runtime; nothing is "
                     "translated",
                     (void *)ctx->pso, ctx->vinst.view_count, ctx->vinst.layer_mask,
                     (unsigned)ctx->vinst.per_view, ctx->so_plan.count,
                     gfx_so_stage_text(ctx->checked.stream_output_stage));
      return E_NOTIMPL;
   }

   /* 视图实例化与 DXBC 着色器同时出现：视图实例化的翻译选项只加在 DXIL 的四个
    * 图形入口（d3d12_shader_dxil.h），DXBC 的两个图形入口的转交方
    * （d3d12_shader_dxbc.c）不收这个参数；不设选项时层号与视图号都译不出来，
    * 因此返回 E_NOTIMPL 而不是仍然建。五个图形阶段都核（外壳、域与几何段在管线状态
    * 带它们时核），原因写第一个 DXBC 阶段。 */
   if (ctx->view_instancing) {
      const struct {
         const char *name;
         bool present;
         const struct d3d12_shader_info *shader;
      } stages[] = {
         { "vertex", !ctx->checked.has_mesh, &ctx->checked.vertex },
         { "mesh", ctx->checked.has_mesh, &ctx->checked.mesh },
         { "amplification", ctx->checked.has_amplification, &ctx->checked.amplification },
         { "hull", ctx->checked.has_tessellation, &ctx->checked.hull },
         { "domain", ctx->checked.has_tessellation, &ctx->checked.domain },
         { "geometry", ctx->checked.has_geometry, &ctx->checked.geometry },
         { "pixel", ctx->checked.has_pixel, &ctx->checked.pixel },
      };

      for (i = 0; i < sizeof(stages) / sizeof(stages[0]); i++) {
         if (stages[i].present &&
             stages[i].shader->bytecode == D3D12_DXBC_BYTECODE_DXBC) {
            d3d12_log_once("pfnCreatePipelineState",
                           "view instancing: dxbc shaders",
                           "pfnCreatePipelineState: graphics pipeline state "
                           "%p rejected: ViewInstanceCount=%u (layer mask "
                           "0x%x, per view %u) with a DXBC %s shader (program "
                           "version=0x%08x), the DXBC translation entry takes "
                           "no view instancing option, E_NOTIMPL (0x80004001) "
                           "returned to the runtime; nothing is translated",
                           (void *)ctx->pso, ctx->vinst.view_count, ctx->vinst.layer_mask,
                           (unsigned)ctx->vinst.per_view, stages[i].name,
                           (unsigned)stages[i].shader->program_version);
            return E_NOTIMPL;
         }
      }
   }

   /* 有几何段时内部设备要报 geometryShader：PanVK 把几何段编成计算作业，特性没
    * 启用时编不出，绘制也拿不到几何段的输出。原因写出几何句柄与程序哈希、字段与
    * 取值。 */
   if (ctx->checked.has_geometry && !ctx->gfx_caps.geometry_shader) {
      d3d12_log_once("pfnCreatePipelineState", "geometry unsupported",
                     "pfnCreatePipelineState: graphics pipeline state %p "
                     "rejected: hGeometryShader=%p (geometry shader hash %s) is "
                     "set but the internal device reports geometryShader=FALSE "
                     "in gfx_caps, E_NOTIMPL (0x80004001) returned to the "
                     "runtime; nothing is translated",
                     (void *)ctx->pso, ctx->args->hGeometryShader.pDrvPrivate,
                     ctx->geometry_hash);
      return E_NOTIMPL;
   }

   /* 有外壳与域段时内部设备要报 tessellationShader（细分判定第 3 项）：外壳的
    * 计算程序、细分器与域段的变体都归这一特性，没启用时编不出细分链。原因写出
    * 外壳与域句柄与外壳程序哈希、字段与取值（照几何段一项）。 */
   if (ctx->checked.has_tessellation && !ctx->gfx_caps.tessellation_shader) {
      d3d12_log_once("pfnCreatePipelineState", "tessellation unsupported",
                     "pfnCreatePipelineState: graphics pipeline state %p "
                     "rejected: hHullShader=%p (hull shader hash %s) and "
                     "hDomainShader=%p are set but the internal device reports "
                     "tessellationShader=FALSE in gfx_caps, E_NOTIMPL "
                     "(0x80004001) returned to the runtime; nothing is "
                     "translated",
                     (void *)ctx->pso, ctx->args->hHullShader.pDrvPrivate, ctx->hull_hash,
                     ctx->args->hDomainShader.pDrvPrivate);
      return E_NOTIMPL;
   }
   return S_OK;
}
/* 阶段 3：固定功能状态翻译（混合、光栅化、深度模板，原 L3002-3155）、流输出丢弃
 * 像素段、深度范围测试补空片元段的判定，以及元素表加顶点键翻成 Vulkan 顶点输入
 * （原 L3216-3247）。翻不了的组合按 unsupported 选 E_NOTIMPL/E_INVALIDARG。 */

static HRESULT
gfx_translate_states(struct gfx_create_ctx *ctx)
{
   uint32_t vertex_buffer_ok;
   const char *reason;
   HRESULT hr;
   unsigned i;

   /* 三种状态翻成 Vulkan 状态。翻不了的组合与缺能力的项由各自的纯函数写原因，
    * 这里按 unsupported 选返回码。 */
   reason = d3d12_blend_vk_translate(&ctx->checked.blend, ctx->checked.render_target_count,
                                     ctx->checked.null_attachment_mask, &ctx->gfx_caps,
                                     &ctx->blend);
   if (reason != NULL) {
      hr = ctx->blend.unsupported ? E_NOTIMPL : E_INVALIDARG;
      d3d12_log_once("pfnCreatePipelineState", "blend state",
                     "pfnCreatePipelineState: graphics pipeline state %p "
                     "rejected: blend state translate failed: %s, return "
                     "0x%08x",
                     (void *)ctx->pso, reason, (unsigned)hr);
      return hr;
   }
   if (ctx->blend.note[0] != '\0')
      d3d12_log_once("pfnCreatePipelineState", "blend value out of enum",
                     "pfnCreatePipelineState: graphics pipeline state %p: blend "
                     "state %p: %s; the pipeline state is built",
                     (void *)ctx->pso, ctx->args->hBlendState.pDrvPrivate, ctx->blend.note);

   /* 像素变体键的三个输出选项由管线状态填：双源混合（混合状态翻译交出的
    * dual_source），光栅器的采样数（SampleDesc.Count，取 0 时已按 1），覆盖掩码的
    * 加宽（计划的 widen，只用于比对两份管线状态能否共用编译结果，不交给翻译入口）。
    * 深度范围测试（DepthBoundsTestEnable 非 0 且 DSVFormat 不是 UNKNOWN；DSV 格式
    * 已按"用得上才判"的口径定稿，UNKNOWN 表示没有深度模板附件）。顶点键不带这四项，
    * 保持键初始化时的 0。双源混合、采样数与深度范围测试随键交给像素段的翻译入口（
    * 图形阶段编译的"输出选项"）。两段的缓存键在深度写定下之后一起拼（见下面）。 */
   ctx->link.pixel.dual_source_blending = ctx->blend.dual_source;
   ctx->link.pixel.sample_count = ctx->checked.sample_count;
   ctx->link.pixel.widen_coverage = ctx->checked.fsc.widen;
   /* 深度范围测试的键值：图形管线状态打开了 DepthBoundsTestEnable 且有深度附件。 */
   ctx->depth_bounds = ctx->checked.depth_stencil.DepthBoundsTestEnable != 0 &&
                  ctx->checked.dsv_format != (uint32_t)DXGI_FORMAT_UNKNOWN;
   ctx->link.pixel.depth_bounds = ctx->depth_bounds;
   reason = d3d12_rasterizer_vk_translate(&ctx->checked.rasterizer,
                                          ctx->checked.dsv.depth_bias_unit, &ctx->gfx_caps,
                                          &ctx->raster);
   if (reason != NULL) {
      hr = ctx->raster.unsupported ? E_NOTIMPL : E_INVALIDARG;
      d3d12_log_once("pfnCreatePipelineState", "rasterizer state",
                     "pfnCreatePipelineState: graphics pipeline state %p "
                     "rejected: rasterizer state translate failed: %s, return "
                     "0x%08x",
                     (void *)ctx->pso, reason, (unsigned)hr);
      return hr;
   }
   if (ctx->raster.note[0] != '\0')
      d3d12_log_once("pfnCreatePipelineState", "rasterizer fallback",
                     "pfnCreatePipelineState: graphics pipeline state %p: "
                     "rasterizer state %p: %s; the pipeline state is built",
                     (void *)ctx->pso, ctx->args->hRasterizerState.pDrvPrivate,
                     ctx->raster.note);
   /* 线光栅化结构的挂载条件按 vkd3d-proton（state.c 的几何输出判定）：画的是线，
    * 或画三角形而填充模式是线框。拓扑类型 0（未指定）按三角形。点与其余情形不挂：
    * 非缺省的线光栅化方式会影响三角形的光栅化。内部设备没有启用
    * VK_KHR_line_rasterization（两项线特性都为假）时不挂，vkd3d-proton 同样以扩展
    * 为条件。 */
   ctx->raster.line_rasterization_state =
      (ctx->gfx_caps.rectangular_lines || ctx->gfx_caps.bresenham_lines) &&
      (ctx->checked.topology_type == D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_LINE ||
       ((ctx->checked.topology_type == D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE ||
         ctx->checked.topology_type == D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED) &&
        ctx->raster.polygon_mode == D3D12_VK_POLYGON_MODE_LINE));

   /* 流输出与光栅化：RasterizedStream 为"没有流送光栅化"时丢弃光栅化、不编片元段
    * （与 vkd3d-proton 相同），有像素着色器时写一行原因；为 1～3 时光栅化流号交
    * VkPipelineRasterizationStateStreamCreateInfoEXT，0 时不挂那个结构。片元段去掉
    * 之后摘要里的 has_pixel 随之为假：绘制一侧不为它绑片元着色器。
    *
    * 先把"应用是否给了像素着色器"记下来：下面判断要不要为深度范围测试补一份空
    * 片元着色器时按它，不按丢弃之后的 checked.has_pixel（被丢弃的像素段不是"应用
    * 没有像素着色器"）。 */
   ctx->app_has_pixel = ctx->checked.has_pixel;
   if (ctx->has_stream_output) {
      if (ctx->stream_output_discard) {
         ctx->raster.rasterizer_discard_enable = true;
         if (ctx->checked.has_pixel)
            d3d12_log_once("pfnCreatePipelineState",
                           "stream output: pixel stage dropped",
                           "pfnCreatePipelineState: graphics pipeline state %p: "
                           "hPixelShader=%p (pixel shader hash %s) is not "
                           "compiled: RasterizedStream=0x%x sends no stream to "
                           "rasterization, the pipeline state drops the pixel "
                           "stage and sets rasterizerDiscardEnable",
                           (void *)ctx->pso, ctx->args->hPixelShader.pDrvPrivate,
                           ctx->pixel_hash, ctx->so_desc.rasterized_stream);
         ctx->checked.has_pixel = false;
      } else {
         ctx->raster.rasterization_stream =
            d3d12_so_rasterization_stream(ctx->so_desc.rasterized_stream);
      }
   }
   reason = d3d12_depth_stencil_vk_translate(&ctx->checked.depth_stencil,
                                             &ctx->depth_stencil);
   if (reason != NULL) {
      hr = ctx->depth_stencil.unsupported ? E_NOTIMPL : E_INVALIDARG;
      d3d12_log_once("pfnCreatePipelineState", "depth stencil state",
                     "pfnCreatePipelineState: graphics pipeline state %p "
                     "rejected: depth stencil state translate failed: %s, "
                     "return 0x%08x",
                     (void *)ctx->pso, reason, (unsigned)hr);
      return hr;
   }
   if (ctx->depth_stencil.note[0] != '\0')
      d3d12_log_once("pfnCreatePipelineState", "depth stencil value out of enum",
                     "pfnCreatePipelineState: graphics pipeline state %p: depth "
                     "stencil state %p: %s; the pipeline state is built",
                     (void *)ctx->pso, ctx->args->hDepthStencilState.pDrvPrivate,
                     ctx->depth_stencil.note);
   /* 深度模板格式没有的面不测：按格式的 aspect 滤掉无关的测试取自 vkd3d-proton
    * [参考: ext-src/vkd3d-proton/libs/vkd3d/state.c:5634-5650]。没有深度模板附件
    * （DSVFormat 为 UNKNOWN 或按空附件处理）时本驱动一并关掉深度与模板测试；
    * vkd3d-proton 对 UNKNOWN 不做这一过滤，但没有深度模板附件时 Vulkan 的深度与
    * 模板测试本来就不做 [参考: ext-src/vulkan-docs/chapters/fragops.adoc:1842]，
    * 两者结果相同。 */
   if (!ctx->checked.dsv.depth) {
      ctx->depth_stencil.depth_test_enable = false;
      ctx->depth_stencil.depth_write_enable = false;
   }
   /* 深度写是否打开（DepthEnable 与 DepthWriteMask 的 ALL 位都为真，且有深度
    * 附件）；序言按它决定去不去掉片元段的提前深度测试。 */
   ctx->depth_write_enable = ctx->depth_stencil.depth_write_enable;
   /* 深度范围测试而应用没有像素着色器、光栅化也没有被流输出的 RasterizedStream=0
    * 丢弃：后端补一份只有序言的空片元着色器（序言按界限丢弃不通过的样本）。这份
    * 程序不在运行时的着色器缓存里，也不用管线库：缓存与库的条目按两段成对换用，
    * 一条只有顶点段的条目换回来时没有这份序言（库查用按 depth_bounds_empty_pixel
    * 跳过）。像素段被丢弃的管线状态不补：这条管线的光栅化整个关闭，没有序言要运行。 */
   if (ctx->depth_bounds && !ctx->app_has_pixel && !ctx->stream_output_discard) {
      ctx->depth_bounds_empty_pixel = true;
      d3d12_log_once("pfnCreatePipelineState",
                     "depth bounds: no pixel shader",
                     "pfnCreatePipelineState: graphics pipeline state %p: "
                     "DepthBoundsTestEnable=1 and DSVFormat=%u with no pixel "
                     "shader; a shader that checks the depth bounds is compiled "
                     "for the pixel stage, the shader cache is not used (the "
                     "pipeline library stores the synthetic pixel stage by "
                     "entry)",
                     (void *)ctx->pso, (unsigned)ctx->checked.dsv_format);
   }
   if (!ctx->checked.dsv.stencil) {
      ctx->depth_stencil.stencil_test_enable = false;
      ctx->depth_stencil.stencil_reference_dynamic = false;
   }
   /* FrontEnable 与 BackEnable 的语义没有参考：开着模板而任一面的开关为 0 时写出
    * 原值，现行的处理（该面按 KEEP 与 ALWAYS）由开发板上的实收值定论。 */
   if (ctx->depth_stencil.face_flag_off)
      d3d12_log_once("pfnCreatePipelineState", "stencil face flag off",
                     "pfnCreatePipelineState: graphics pipeline state %p: depth "
                     "stencil state %p has StencilEnable=1, FrontEnable=%u, "
                     "BackEnable=%u; the face with flag 0 is translated as "
                     "KEEP/KEEP/KEEP and ALWAYS (does not write stencil)",
                     (void *)ctx->pso, ctx->args->hDepthStencilState.pDrvPrivate,
                     (unsigned)ctx->checked.depth_stencil.FrontEnable,
                     (unsigned)ctx->checked.depth_stencil.BackEnable);
   /* 元素表加顶点键翻成 Vulkan 顶点输入。实现的能力取内部设备的图形能力（物理
    * 设备的 maxVertexInputBindings 等，v9 起 32 个绑定与 32 个属性）。被读取
    * 元素的顶点缓冲格式能力在建管线这一处逐元素问 d3d12_format_vertex_buffer_
    * supported，第 i 位是元素 i 的回答，与 pfnCheckFormatSupport 的 VERTEX_
    * BUFFER 位同源；元素数越过 32 时位不够记，合法性规则先拒绝，掩码保持 0；
    * 没有输入布局时掩码为 0。 */
   memset(&ctx->vertex_input, 0, sizeof(ctx->vertex_input));
   if (!ctx->checked.has_mesh) {
      vertex_buffer_ok = 0;
      if (ctx->checked.elements.count <= D3D12_VERTEX_INPUT_MAX_SLOTS) {
         for (i = 0; i < ctx->checked.elements.count; i++) {
            if (d3d12_format_vertex_buffer_supported(
                   ctx->dev, ctx->checked.elements.elements[i].Format,
                   "pfnCreatePipelineState"))
               vertex_buffer_ok |= 1u << i;
         }
      }
      reason = d3d12_vertex_input_translate(
         ctx->checked.elements.elements, ctx->checked.elements.count,
         ctx->checked.vertex.input_signature, ctx->checked.vertex.input_count,
         &ctx->link.vertex, vertex_buffer_ok, &ctx->gfx_caps.vertex_input,
         &ctx->vertex_input);
      if (reason != NULL) {
         hr = ctx->vertex_input.unsupported ? E_NOTIMPL : E_INVALIDARG;
         d3d12_log_once("pfnCreatePipelineState", "vertex input",
                        "pfnCreatePipelineState: graphics pipeline state %p "
                        "rejected: vertex input translate failed: %s, return "
                        "0x%08x",
                        (void *)ctx->pso, reason, (unsigned)hr);
         return hr;
      }
   }
   return S_OK;
}
/* 阶段 4：各段缓存键（顶点/像素与多段条目用的外壳、域、几何、网格、放大，以及补
 * 空片元段的合成键）、不进运行时缓存的各原因行与可缓存判定（原 L3157-3214、
 * L3249-3330）。键在状态翻译定稿深度写之后拼，保持原执行时机。 */

static void
gfx_cache_keys(struct gfx_create_ctx *ctx)
{
   /* 各段的缓存键在深度写定下之后一起拼：键里的输出选项（双源混合、采样数、覆盖
    * 掩码加宽、深度范围测试与深度写）都在这时定稿，提前拼出的键会把它们恒写成 0，
    * 只改其中一项的另一份管线就会误命中。深度范围测试的两位图形的各段都带，理由与
    * 填充模式相同：各段在同一次链接编译里编出，同一条图形条目的各段按同一组管线
    * 状态成对换用。顶点段按 0 译，但键仍带这两个管线级参数。查缓存与查库之前没有
    * 别处读这几份键。网格管线也拼网格与放大两份键（阶段字节 13、14）：这两份只由
    * 管线库存条目取用，运行时的着色器缓存与编译器插件仍不收网格段。补空片元段的
    * 像素段拼一份合成键：没有应用的码流，ShaderCodeHash 全 0、码流字节数 0，其余
    * 与应用像素段同法；运行时的缓存键仍不给。各段都用同一份 key_input、只换
    * ShaderCodeHash 与变体键，管线级参数因此处处相同。流输出把顶点或域程序放在
    * 几何句柄里时按 checked 里实际的阶段拼：这种情况下 checked.vertex 或
    * checked.domain 已取那个对象的码流（见上面两段）。 */
   ctx->key_input.depth_bounds = ctx->depth_bounds && !ctx->stream_output_discard;
   ctx->key_input.depth_bounds_depth_write =
      ctx->key_input.depth_bounds && ctx->depth_write_enable;
   if (!ctx->checked.has_mesh) {
      d3d12_shader_cache_key_input(&ctx->checked.vertex, &ctx->key_input);
      ctx->key_input.gfx_key = &ctx->link.vertex;
      d3d12_cache_key_make(&ctx->vertex_cache_key, &ctx->key_input);
      d3d12_pipeline_cache_key_text(&ctx->vertex_cache_key, ctx->vertex_key_text,
                                    sizeof(ctx->vertex_key_text));
      if (ctx->checked.has_tessellation) {
         d3d12_shader_cache_key_input(&ctx->checked.hull, &ctx->key_input);
         ctx->key_input.gfx_key = &ctx->link.hull;
         d3d12_cache_key_make(&ctx->hull_cache_key, &ctx->key_input);
         d3d12_shader_cache_key_input(&ctx->checked.domain, &ctx->key_input);
         ctx->key_input.gfx_key = &ctx->link.domain;
         d3d12_cache_key_make(&ctx->domain_cache_key, &ctx->key_input);
      }
      if (ctx->checked.has_geometry) {
         d3d12_shader_cache_key_input(&ctx->checked.geometry, &ctx->key_input);
         ctx->key_input.gfx_key = &ctx->link.geometry;
         d3d12_cache_key_make(&ctx->geometry_cache_key, &ctx->key_input);
      }
   } else {
      d3d12_shader_cache_key_input(&ctx->checked.mesh, &ctx->key_input);
      ctx->key_input.gfx_key = &ctx->link.mesh;
      d3d12_cache_key_make(&ctx->mesh_cache_key, &ctx->key_input);
      if (ctx->checked.has_amplification) {
         d3d12_shader_cache_key_input(&ctx->checked.amplification, &ctx->key_input);
         ctx->key_input.gfx_key = &ctx->link.task;
         d3d12_cache_key_make(&ctx->amplification_cache_key, &ctx->key_input);
      }
   }
   if (ctx->checked.has_pixel) {
      d3d12_shader_cache_key_input(&ctx->checked.pixel, &ctx->key_input);
      ctx->key_input.gfx_key = &ctx->link.pixel;
      d3d12_cache_key_make(&ctx->pixel_cache_key, &ctx->key_input);
      d3d12_pipeline_cache_key_text(&ctx->pixel_cache_key, ctx->pixel_key_text,
                                    sizeof(ctx->pixel_key_text));
   } else if (ctx->depth_bounds_empty_pixel) {
      /* 补出的空片元段没有应用的码流：合成键，码流字节数 0 唯一标出"后端补的
       * 段"（应用的像素着色器码流不可能是 0 字节）。 */
      memset(ctx->key_input.shader_code_hash, 0, sizeof(ctx->key_input.shader_code_hash));
      ctx->key_input.bytecode_size = 0;
      ctx->key_input.gfx_key = &ctx->link.pixel;
      d3d12_cache_key_make(&ctx->pixel_cache_key, &ctx->key_input);
   }
   /* 网格管线不进运行时着色器缓存（缓存规则头不认识网格段）；管线库按段存网格与
    * 放大段并按条目换用（见下面的查库）。第一次遇到时写一行原因。 */
   if (ctx->checked.has_mesh) {
      d3d12_log_once("pfnCreatePipelineState",
                     "mesh stage: no cache or library",
                     "pfnCreatePipelineState: graphics pipeline state %p: mesh "
                     "stage present (mesh shader hash %s, amplification shader "
                     "hash %s): the shader cache is not used (the pipeline "
                     "library stores these stages by entry), the mesh, "
                     "amplification and pixel stages are translated and "
                     "compiled together",
                     (void *)ctx->pso, ctx->mesh_hash,
                     ctx->checked.has_amplification ? ctx->task_hash : "none");
   }
   /* 有几何段的管线状态不进运行时着色器缓存：缓存的键按段拼，整条管线的流输出表
    * 不进键。管线库另存链接块，按条目换用（见下面的查库）。第一次遇到时写一行
    * 原因。 */
   if (ctx->checked.has_geometry) {
      d3d12_log_once("pfnCreatePipelineState",
                     "geometry stage: no cache or library",
                     "pfnCreatePipelineState: graphics pipeline state %p: "
                     "geometry stage present (geometry shader hash %s): the "
                     "shader cache is not used (the pipeline library stores "
                     "these stages by entry), the vertex, geometry and pixel "
                     "stages are translated and compiled together",
                     (void *)ctx->pso, ctx->geometry_hash);
   }
   /* 带流输出的管线状态同样不进运行时着色器缓存：缓存的键不含流输出声明与流输出
    * 表，同一份着色器带与不带流输出编出的二进制不同。原因串照几何段那一行写。 */
   if (ctx->has_stream_output) {
      d3d12_log_once("pfnCreatePipelineState",
                     "stream output: no cache or library",
                     "pfnCreatePipelineState: graphics pipeline state %p: "
                     "stream output present (%u entries, source stage %s, "
                     "strides %u/%u/%u/%u): the shader cache is not used (the "
                     "pipeline library stores these stages by entry), the stages "
                     "are translated and compiled with the stream output table",
                     (void *)ctx->pso, ctx->so_plan.count,
                     gfx_so_stage_text(ctx->checked.stream_output_stage),
                     ctx->so_plan.strides[0], ctx->so_plan.strides[1], ctx->so_plan.strides[2],
                     ctx->so_plan.strides[3]);
   }
   /* 有外壳与域段的管线状态同样不进运行时着色器缓存：键按段拼，细则见上两行。
    * 原因串照几何段那一行写。 */
   if (ctx->checked.has_tessellation) {
      d3d12_log_once("pfnCreatePipelineState",
                     "tessellation stages: no cache or library",
                     "pfnCreatePipelineState: graphics pipeline state %p: "
                     "tessellation stages present (hull shader hash %s, domain "
                     "shader hash %s): the shader cache is not used (the "
                     "pipeline library stores these stages by entry), the "
                     "vertex, hull, domain, geometry and pixel stages are "
                     "translated and compiled together",
                     (void *)ctx->pso, ctx->hull_hash, ctx->domain_hash);
   }
   /* 带视图实例化的管线状态不进运行时着色器缓存：缓存的键与值按一段一份存，同一
    * 份着色器在不同视图掩码下编出的二进制不同。管线库按份存段并按条目换用（见下面
    * 的查库）。原因串照几何段那一行写。 */
   if (ctx->view_instancing) {
      d3d12_log_once("pfnCreatePipelineState",
                     "view instancing: no cache or library",
                     "pfnCreatePipelineState: graphics pipeline state %p: "
                     "view instancing present (%u views, layer mask 0x%x, "
                     "view index table 0x%x, viewport table 0x%08x, %u "
                     "variants): the shader cache is not used (the pipeline "
                     "library stores these stages by entry and per variant), "
                     "the stages are translated once and compiled per variant",
                     (void *)ctx->pso, ctx->vinst.view_count, ctx->vinst.layer_mask,
                     ctx->vinst.view_index_to_view_id, ctx->vinst.view_id_to_viewport,
                     ctx->variant_count);
   }
   /* 着色器缓存仍按 d3d12_cache_pso_stages_cacheable 判：几何、细分、流输出、视图
    * 实例化与深度范围测试补空片元段五项任一为真时不查不存。编译器插件按同一个
    * 函数决定不存这类管线状态的段条目，两边的条件因此逐项相同。 */
   ctx->stages_cacheable = d3d12_cache_pso_stages_cacheable(
      ctx->checked.has_geometry, ctx->checked.has_tessellation, ctx->has_stream_output,
      ctx->view_instancing, ctx->depth_bounds_empty_pixel);
   /* 网格管线不在上面五项里（缓存规则头不认识网格段），这里单独关掉。 */
   if (ctx->checked.has_mesh)
      ctx->stages_cacheable = false;
   if (!ctx->stages_cacheable)
      ctx->cache_usable = false;
}
/* 阶段 5：运行时的顶层 LibraryReference 从管线库取图形条目换用（原 L3332-3454）。
 * 任一处不符写原原因行、按未命中继续；命中时记 library_hit/library_link 与耗时
 * 文本。 */

static void
gfx_library_lookup(struct gfx_create_ctx *ctx)
{
   uint64_t t_library0, t_library1, library_us;
   unsigned i;

   /* 管线库：运行时的顶层 LibraryReference 指向库里的一条图形条目。第 5 版起全部
    * 段组成都查：顶点系、几何、细分、流输出、视图实例化、深度范围测试补出的空片元
    * 段与网格（含放大段）都按段存，视图实例化另按份存。视图实例化加流输出、视图
    * 实例化加 DXBC 与网格加逐视图展开在查库之前已返回错误。条目与本次的段组成、
    * 阶段表、链接块的比对字段、变体数与各段的键都相符，各份都反序列化成功且每一
    * 份的摘要都读得回，才换用；否则写一行原因并按未命中编译（不返回错误：运行时
    * 已比对描述，见模块文档 platform.md）。 */
   if (ctx->args->LibraryReference.hLibrary.pDrvPrivate != NULL) {
      unsigned library_stage_table[D3D12_CACHE_LINK_MAX_STAGES];
      const struct d3d12_cache_key *library_keys[D3D12_CACHE_LINK_MAX_STAGES];
      struct d3d12_cache_link library_request;
      unsigned library_composition = 0;
      unsigned library_stage_count;
      /* 请求侧的像素段：应用的像素着色器，或深度范围测试补出的空片元段。后者在
       * 未命中路径上由后端补编，条目里按段存。 */
      const bool library_has_pixel = ctx->checked.has_pixel || ctx->depth_bounds_empty_pixel;
      char hit_stages[96];
      char variant_text[32];

      if (ctx->checked.has_geometry)
         library_composition |= D3D12_PIPELINE_LIBRARY_COMPOSITION_GEOMETRY;
      if (ctx->checked.has_tessellation)
         library_composition |= D3D12_PIPELINE_LIBRARY_COMPOSITION_TESSELLATION;
      if (ctx->has_stream_output)
         library_composition |= D3D12_PIPELINE_LIBRARY_COMPOSITION_STREAM_OUTPUT;
      if (ctx->view_instancing)
         library_composition |= D3D12_PIPELINE_LIBRARY_COMPOSITION_VIEW_INSTANCING;
      if (ctx->depth_bounds_empty_pixel)
         library_composition |=
            D3D12_PIPELINE_LIBRARY_COMPOSITION_DEPTH_BOUNDS_EMPTY_PIXEL;
      if (ctx->checked.has_mesh)
         library_composition |= D3D12_PIPELINE_LIBRARY_COMPOSITION_MESH;

      /* 阶段表取第 5 版（网格系是 [放大 14]、网格 13、[像素 0]）。 */
      library_stage_count = d3d12_cache_library_stage_table_v5(
         library_composition, ctx->checked.has_amplification, library_has_pixel,
         library_stage_table);
      if (library_stage_count != 0) {
         for (i = 0; i < library_stage_count; i++) {
            switch (library_stage_table[i]) {
            case D3D12_GFX_SHADER_VERTEX:
               library_keys[i] = &ctx->vertex_cache_key;
               break;
            case D3D12_GFX_SHADER_TASK:
               library_keys[i] = &ctx->amplification_cache_key;
               break;
            case D3D12_GFX_SHADER_MESH:
               library_keys[i] = &ctx->mesh_cache_key;
               break;
            case D3D12_GFX_SHADER_HULL:
               library_keys[i] = &ctx->hull_cache_key;
               break;
            case D3D12_GFX_SHADER_DOMAIN:
               library_keys[i] = &ctx->domain_cache_key;
               break;
            case D3D12_GFX_SHADER_GEOMETRY:
               library_keys[i] = &ctx->geometry_cache_key;
               break;
            default:
               library_keys[i] = &ctx->pixel_cache_key;
               break;
            }
         }

         /* 请求侧的链接块与存条目时那一份同源：拓扑类型与流输出表由描述算出，翻译
          * 之前就有；网格管线的拓扑类型写 0（网格不读拓扑）；视图实例化段照本次
          * 计划填；派生字段为 0，比对时不用。 */
         memset(&library_request, 0, sizeof(library_request));
         gfx_link_fill_comparison(
            &library_request, ctx->checked.has_mesh ? 0u : ctx->checked.topology_type,
            ctx->has_stream_output, ctx->checked.stream_output_stage, &ctx->so_desc, &ctx->so_plan);
         if (ctx->view_instancing) {
            library_request.view_count = ctx->vinst.view_count;
            library_request.mask_enabled = ctx->vinst.mask_enabled ? 1u : 0u;
            library_request.per_view = ctx->vinst.per_view ? 1u : 0u;
            library_request.layer_mask = ctx->vinst.layer_mask;
            library_request.view_index_to_view_id = ctx->vinst.view_index_to_view_id;
            library_request.view_id_to_viewport = ctx->vinst.view_id_to_viewport;
            library_request.viewport_output = ctx->vinst.viewport_output ? 1u : 0u;
            memcpy(library_request.view_layers, ctx->vinst.view_layers,
                   sizeof(library_request.view_layers));
         }
         memset(&ctx->library_link, 0, sizeof(ctx->library_link));
         t_library0 = d3d12_pipeline_now();
         if (pipeline_gfx_library_shaders(
                ctx->dev, ctx->pso, &ctx->args->LibraryReference, library_composition,
                library_stage_table, library_stage_count, library_keys,
                &library_request, ctx->variant_count, ctx->variants, &ctx->compiled,
                &ctx->library_link)) {
            t_library1 = d3d12_pipeline_now();
            library_us = d3d12_pipeline_us(t_library0, t_library1);
            if (library_composition != 0) {
               gfx_stage_names_text(hit_stages, sizeof(hit_stages),
                                    library_stage_table, library_stage_count);
               variant_text[0] = '\0';
               /* 视图实例化的命中行在阶段名之后写份数（不带 0x8 时与第 4 版
                * 逐字相同）。 */
               if ((library_composition &
                    D3D12_PIPELINE_LIBRARY_COMPOSITION_VIEW_INSTANCING) != 0)
                  snprintf(variant_text, sizeof(variant_text),
                           " with %u variant(s)", ctx->variant_count);
               d3d12_log("pipeline library hit: stage composition 0x%x, topology "
                         "type %u, stages %s%s",
                         library_composition,
                         ctx->checked.has_mesh ? 0u : ctx->checked.topology_type,
                         hit_stages, variant_text);
               /* 命中时翻译被跳过：六项派生字段只有链接块这一个来源，填摘要处按
                * library_link_used 从这里取。 */
               ctx->library_link_used = true;
            } else {
               d3d12_log("pipeline library hit: stage vertex key %s, stage pixel key "
                         "%s",
                         ctx->vertex_key_text,
                         ctx->checked.has_pixel ? ctx->pixel_key_text : "(none)");
            }
            snprintf(ctx->library_hit_text, sizeof(ctx->library_hit_text),
                     ", pipeline library hit in %llu us",
                     (unsigned long long)library_us);
            ctx->cache_hit = true;
            ctx->library_hit = true;
         }
      }
   }
}
/* 阶段 6：查运行时的着色器缓存（两段都命中才换用，原 L3456-3572）；未命中时
 * 各段翻译（原 L3574-3678）、几何补丁与细分一致性校验（原 L3680-3761）、按变体
 * 编译（原 L3763-3931），以及编译结果的两项能力拒绝（原 L3933-3972）。全部错误
 * 路径的 SPIR-V 释放统一走 gfx_release_translated，已编出的各份仍经
 * gfx_release_shaders 成对交回后端。 */
static HRESULT
gfx_compile_stages(struct gfx_create_ctx *ctx)
{
   HRESULT hr;
   unsigned variant;

   /* 缓存接入点：翻译之前查两段。两段都命中才跳过翻译与编译；只命中一段不能
    * 混用——两段的二进制是在同一次调用里链接编出的——那份命中的结果交回后端，
    * 仍然译与编两段。管线库已经交回各段时不再查运行时的缓存。 */
   if (ctx->cache_usable && !ctx->library_hit) {
      void *hit_vertex = NULL;
      void *hit_pixel = NULL;
      struct d3d12_cache_pair_record vertex_record;
      bool vertex_hit, pixel_hit = !ctx->checked.has_pixel;

      vertex_hit = d3d12_shader_cache_lookup_paired(
         ctx->dev, ctx->hRTPipelineState, &ctx->vertex_cache_key, &hit_vertex, &vertex_record);
      d3d12_log("shader cache %s: stage vertex key %s",
                vertex_hit ? "hit" : "miss", ctx->vertex_key_text);
      if (ctx->checked.has_pixel) {
         pixel_hit = d3d12_shader_cache_lookup(ctx->dev, ctx->hRTPipelineState,
                                               &ctx->pixel_cache_key, &hit_pixel);
         d3d12_log("shader cache %s: stage pixel key %s",
                   pixel_hit ? "hit" : "miss", ctx->pixel_key_text);
      }

      if (vertex_hit && pixel_hit) {
         struct d3d12_device_gfx_shader_info hit_compiled;
         bool use_hit = false;

         /* 先判两段能否配对，再取摘要：不相容的一对与取不到摘要的一对同样放掉、
          * 仍然编两段。两条路各把已计的命中移到未命中一次：配对不过时由
          * pipeline_gfx_cache_pair_ok 在它的失败路径上移；配对通过而取不到摘要
          * 时在这里移，不计配对不符（两段相容，只是摘要读不回）。命中次数与配对
          * 一侧同算：没有像素段时只查了顶点段。 */
         memset(&hit_compiled, 0, sizeof(hit_compiled));
         if (pipeline_gfx_cache_pair_ok(ctx->dev, ctx->pso, hit_vertex, hit_pixel,
                                        &vertex_record, ctx->vertex_key_text,
                                        ctx->checked.has_pixel ? ctx->pixel_key_text
                                                          : "(none)")) {
            use_hit = pipeline_gfx_cached_shader_info(ctx->dev, hit_vertex, NULL,
                                                      NULL, NULL, NULL, NULL,
                                                      hit_pixel, &hit_compiled);
            if (!use_hit)
               d3d12_shader_cache_note_hits_discarded(
                  ctx->dev, hit_pixel != NULL ? 2u : 1u, false);
         }
         /* 放掉的两段（配对不过、没能判定或取不到摘要）在 0118 版上各调一次未用
          * 回调：值查验通过、却没有用上。在这里调而不在
          * pipeline_gfx_cache_pair_ok 与 d3d12_shader_cache_note_hits_discarded
          * 里调：两段的键与运行时句柄只在这一层齐全，几条放弃的路都汇到这里，
          * 每份值只调一次。 */
         if (!use_hit) {
            d3d12_shader_cache_note_value_unused(ctx->dev, ctx->hRTPipelineState,
                                                 &ctx->vertex_cache_key);
            if (hit_pixel != NULL)
               d3d12_shader_cache_note_value_unused(ctx->dev, ctx->hRTPipelineState,
                                                    &ctx->pixel_cache_key);
         }
         if (use_hit) {
            ctx->variants[0].vertex = hit_vertex;
            ctx->variants[0].fragment = hit_pixel;
            ctx->compiled = hit_compiled;
            ctx->cache_hit = true;
         } else if (ctx->dev->backend != NULL &&
                    ctx->dev->backend->gfx_shader_destroy != NULL) {
            ctx->dev->backend->gfx_shader_destroy(ctx->dev, hit_vertex, NULL, NULL, NULL,
               NULL, NULL, hit_pixel);
         } else {
            d3d12_log_once("pfnCreatePipelineState",
                           "no graphics shader destroy",
                           "pfnCreatePipelineState: graphics pipeline state %p "
                           "cannot release the cached shaders %p/%p after the "
                           "summary is unavailable: the backend of device %p "
                           "has no graphics shader destroy entry, the GPU "
                           "memory stays allocated",
                           (void *)ctx->pso, hit_vertex, hit_pixel, (void *)ctx->dev);
         }
      } else {
         /* 只命中一段（另一段未命中或这一段回调失败）：交回命中的那些，仍然
          * 编两段。这一行说明两段必须成对换用的理由。没有像素段时 pixel_hit
          * 只是"无需查"的初值，不是一次命中：走到这里说明顶点段未命中，没有
          * 命中可交回。两段都命中走上一支，所以这里至多一段命中。 */
         const bool one_stage_hit =
            vertex_hit || (ctx->checked.has_pixel && pixel_hit);

         if (one_stage_hit) {
            /* 查询时已计的那一次命中没有换用，这一段随另一段重编：移到未命中，
             * 汇总行的命中数只含真正换用的着色器。不计配对不符：两段没有一起
             * 命中，配对无从判定。 */
            d3d12_shader_cache_note_hits_discarded(ctx->dev, 1u, false);
            /* 命中的那一段的值同样没有用上：0118 版调一次未用回调。未命中的另
             * 一段已在查缓存时调过（没有这个键或查验失败），这里不再调。 */
            d3d12_shader_cache_note_value_unused(
               ctx->dev, ctx->hRTPipelineState,
               vertex_hit ? &ctx->vertex_cache_key : &ctx->pixel_cache_key);
            d3d12_log_once("pfnCreatePipelineState",
                           "shader cache: one stage hit",
                           "pfnCreatePipelineState: graphics pipeline state %p: "
                           "only %s of the two stages was a cache hit; the two "
                           "stages are linked together, so both are translated "
                           "and compiled again and the hit entries are "
                           "released",
                           (void *)ctx->pso,
                           vertex_hit && !pixel_hit ? "the vertex stage"
                                                    : "the pixel stage");
            if (ctx->dev->backend != NULL &&
                ctx->dev->backend->gfx_shader_destroy != NULL) {
               ctx->dev->backend->gfx_shader_destroy(ctx->dev, hit_vertex, NULL, NULL,
                  NULL, NULL, NULL, hit_pixel);
            } else {
               d3d12_log_once("pfnCreatePipelineState",
                              "no graphics shader destroy",
                              "pfnCreatePipelineState: graphics pipeline state "
                              "%p cannot release the cached shaders %p/%p "
                              "after the one-stage hit: the backend of device "
                              "%p has no graphics shader destroy entry, the "
                              "GPU memory stays allocated",
                              (void *)ctx->pso, hit_vertex, hit_pixel, (void *)ctx->dev);
            }
         }
      }
   }

   if (!ctx->cache_hit) {
      /* 各段各译一份 SPIR-V：顶点必有，外壳、域、几何与像素段只在有对应着色器
       * 时译。次序照 vkd3d-proton：顶点、外壳、域、几何、像素。外壳段翻完取出
       * 补丁位置偏移（翻译库按控制点输出签名自动算），交给域段的翻译；后一段
       * 失败时放掉前面已译的结果。 */
      unsigned patch_location_offset = 0;
      const struct d3d12_shader_dxil_view_instancing *vi_arg =
         ctx->view_instancing ? &ctx->vi_spec : NULL;

      ctx->t0 = d3d12_pipeline_now();
      if (ctx->checked.has_mesh) {
         /* 网格管线：先放大段（可选）、再网格段、最后像素段，与阶段链接同序。
          * 后一段失败时放掉前面已译的结果。 */
         if (ctx->checked.has_amplification) {
            hr = gfx_translate(&ctx->checked.amplification,
                               D3D12_DXIL_SHADER_AMPLIFICATION, ctx->root_signature,
                               &ctx->link.task, d3d12_device_shader_caps(ctx->dev),
                               &ctx->gfx_caps, "amplification", (void *)ctx->pso,
                               D3D12_SHADER_DXIL_PATCH_OFFSET_NONE, NULL,
                               vi_arg, &ctx->task_spirv);
            if (hr != S_OK)
               return hr;
         }
         hr = gfx_translate(&ctx->checked.mesh, D3D12_DXIL_SHADER_MESH,
                            ctx->root_signature, &ctx->link.mesh,
                            d3d12_device_shader_caps(ctx->dev), &ctx->gfx_caps, "mesh",
                            (void *)ctx->pso, D3D12_SHADER_DXIL_PATCH_OFFSET_NONE,
                            NULL, vi_arg, &ctx->mesh_spirv);
         if (hr != S_OK) {
            gfx_release_translated(ctx);
            return hr;
         }
         if (ctx->checked.has_pixel) {
            hr = gfx_translate(&ctx->checked.pixel, D3D12_DXIL_SHADER_PIXEL,
                               ctx->root_signature, &ctx->link.pixel,
                               d3d12_device_shader_caps(ctx->dev), &ctx->gfx_caps,
                               "pixel", (void *)ctx->pso,
                               D3D12_SHADER_DXIL_PATCH_OFFSET_NONE, NULL,
                               vi_arg, &ctx->pixel_spirv);
            if (hr != S_OK) {
               gfx_release_translated(ctx);
               return hr;
            }
         }
      } else {
         hr = gfx_translate(&ctx->checked.vertex, D3D12_DXIL_SHADER_VERTEX,
                            ctx->root_signature, &ctx->link.vertex,
                            d3d12_device_shader_caps(ctx->dev), &ctx->gfx_caps, "vertex",
                            (void *)ctx->pso, D3D12_SHADER_DXIL_PATCH_OFFSET_NONE,
                            NULL, vi_arg, &ctx->vertex_spirv);
         if (hr != S_OK)
            return hr;
         if (ctx->checked.has_tessellation) {
            hr = gfx_translate(&ctx->checked.hull, D3D12_DXIL_SHADER_HULL,
                               ctx->root_signature, &ctx->link.hull,
                               d3d12_device_shader_caps(ctx->dev), &ctx->gfx_caps, "hull",
                               (void *)ctx->pso, D3D12_SHADER_DXIL_PATCH_OFFSET_NONE,
                               &patch_location_offset, vi_arg, &ctx->hull_spirv);
            if (hr != S_OK) {
               gfx_release_translated(ctx);
               return hr;
            }
            hr = gfx_translate(&ctx->checked.domain, D3D12_DXIL_SHADER_DOMAIN,
                               ctx->root_signature, &ctx->link.domain,
                               d3d12_device_shader_caps(ctx->dev), &ctx->gfx_caps,
                               "domain", (void *)ctx->pso, patch_location_offset,
                               NULL, vi_arg, &ctx->domain_spirv);
            if (hr != S_OK) {
               gfx_release_translated(ctx);
               return hr;
            }
         }
         if (ctx->checked.has_geometry) {
            hr = gfx_translate(&ctx->checked.geometry, D3D12_DXIL_SHADER_GEOMETRY,
                               ctx->root_signature, &ctx->link.geometry,
                               d3d12_device_shader_caps(ctx->dev), &ctx->gfx_caps,
                               "geometry", (void *)ctx->pso,
                               D3D12_SHADER_DXIL_PATCH_OFFSET_NONE, NULL,
                               vi_arg, &ctx->geometry_spirv);
            if (hr != S_OK) {
               gfx_release_translated(ctx);
               return hr;
            }
         }
         if (ctx->checked.has_pixel) {
            hr = gfx_translate(&ctx->checked.pixel, D3D12_DXIL_SHADER_PIXEL,
                               ctx->root_signature, &ctx->link.pixel,
                               d3d12_device_shader_caps(ctx->dev), &ctx->gfx_caps,
                               "pixel", (void *)ctx->pso,
                               D3D12_SHADER_DXIL_PATCH_OFFSET_NONE, NULL,
                               vi_arg, &ctx->pixel_spirv);
            if (hr != S_OK) {
               gfx_release_translated(ctx);
               return hr;
            }
         }
      }
      ctx->t1_translate = d3d12_pipeline_now();

      /* 没有细分时几何段的输入与拓扑类型相符（d3d12_tess_check_geometry_patch）：
       * 拓扑类型是补丁当且仅当几何段以补丁为输入。控制点数随编译交后端，存进
       * 管线状态供绘制核对拓扑。 */
      if (ctx->checked.has_geometry && !ctx->checked.has_tessellation) {
         struct d3d12_tess_check_result tess = d3d12_tess_check_geometry_patch(
            ctx->checked.has_tessellation, ctx->geometry_spirv.geometry_patch_vertices,
            ctx->checked.topology_type);

         if (tess.code != D3D12_TESS_CHECK_OK) {
            d3d12_log_once(
               "pfnCreatePipelineState", "geometry patch input",
               "pfnCreatePipelineState: graphics pipeline state %p rejected: "
               "%s: PrimitiveTopologyType=%u, the geometry shader (hash %s) "
               "takes %s%u%s; a patch topology type needs a geometry input "
               "patch and any other type needs a non-patch input, "
               "E_INVALIDARG (0x80070057) returned to the runtime; the "
               "translated stages are released",
               (void *)ctx->pso, tess.field, ctx->checked.topology_type, ctx->geometry_hash,
               ctx->geometry_spirv.geometry_patch_vertices ? "a patch of " : "",
               ctx->geometry_spirv.geometry_patch_vertices,
               ctx->geometry_spirv.geometry_patch_vertices ? " control points"
                                                      : " (not a patch)");
            gfx_release_translated(ctx);
            return tess.hr;
         }
         ctx->geometry_patch_vertices = ctx->geometry_spirv.geometry_patch_vertices;
      }

      /* 细分一致性（细分判定第 5、6 项，d3d12_tess_check_compat）：外壳与域的
       * 域一致、外壳的输出控制点数与域的输入控制点数一致、输出拓扑与域相容、
       * 几何段的输入图元与细分输出相容。域段的输入控制点数在 DXBC 一路按外壳
       * 段的输出填（d3d12_shader_dxil.h 的判定契约：翻译库的 DXBC 前端写占位
       * 32）；DXIL 一路翻译库读出的就是域段自己声明的真值，直接比对（配对的
       * 两段本就相等，不成对的组合据此外壳输出与域声明的输入判不同）。几何段
       * 的输入图元从译出的 SPIR-V 读。不满足时按判定结果回码，已译的结果按
       * 相反次序放掉。 */
      if (ctx->checked.has_tessellation) {
         struct d3d12_tess_check_result tess;
         enum d3d12_tess_geometry_input geometry_input =
            D3D12_TESS_GEO_INPUT_UNKNOWN;
         enum d3d12_tess_info_result read_result = D3D12_TESS_INFO_OK;

         if (ctx->checked.domain.bytecode == D3D12_DXBC_BYTECODE_DXBC)
            ctx->domain_spirv.tess.input_control_points =
               ctx->hull_spirv.tess.output_control_points;
         if (ctx->checked.has_geometry) {
            read_result = d3d12_tess_geometry_input_from_spirv(
               ctx->geometry_spirv.spirv, ctx->geometry_spirv.spirv_size,
               &geometry_input);
         }
         tess = d3d12_tess_check_compat(&ctx->hull_spirv.tess, &ctx->domain_spirv.tess,
                                        ctx->checked.has_geometry, geometry_input);
         if (tess.code != D3D12_TESS_CHECK_OK) {
            char compat_reason[D3D12_PIPELINE_GFX_REASON_MAX];

            gfx_tess_compat_reason(compat_reason, sizeof(compat_reason), &tess,
                                   &ctx->hull_spirv.tess, &ctx->domain_spirv.tess,
                                   geometry_input);
            d3d12_log_once(
               "pfnCreatePipelineState", "tess stages incompatible",
               "pfnCreatePipelineState: graphics pipeline state %p rejected: "
               "hull and domain stages are incompatible: %s%s, hull hash %s, "
               "domain hash %s, %s (0x%08x) returned to the runtime; the "
               "translated stages are released",
               (void *)ctx->pso, compat_reason,
               read_result != D3D12_TESS_INFO_OK
                  ? " (the geometry input primitive could not be read from "
                    "the translated SPIR-V)"
                  : "",
               ctx->hull_hash, ctx->domain_hash,
               tess.hr == E_NOTIMPL ? "E_NOTIMPL" : "E_INVALIDARG",
               (unsigned)tess.hr);
            gfx_release_translated(ctx);
            return tess.hr;
         }
      }

      if (ctx->dev->backend == NULL || ctx->dev->backend->gfx_shader_compile == NULL) {
         d3d12_log_once("pfnCreatePipelineState", "no graphics compiler",
                        "pfnCreatePipelineState: device %p has no graphics shader "
                        "compiler (backend is %p), graphics pipeline state %p, "
                        "vertex SPIR-V %llu bytes, hull SPIR-V %llu bytes, "
                        "domain SPIR-V %llu bytes, geometry SPIR-V %llu bytes, "
                        "pixel SPIR-V %llu bytes, E_FAIL (0x80004005) returned "
                        "to the runtime",
                        (void *)ctx->dev, (const void *)ctx->dev->backend, (void *)ctx->pso,
                        (unsigned long long)ctx->vertex_spirv.spirv_size,
                        (unsigned long long)ctx->hull_spirv.spirv_size,
                        (unsigned long long)ctx->domain_spirv.spirv_size,
                        (unsigned long long)ctx->geometry_spirv.spirv_size,
                        (unsigned long long)ctx->pixel_spirv.spirv_size);
         gfx_release_translated(ctx);
         return E_FAIL;
      }

      ctx->t1 = d3d12_pipeline_now();
      /* 按变体逐个编：不带视图实例化时循环一次、vi_ptr 为空；
       * 带时每份的参数由规则头按变体下标出（d3d12_vinst_variant_params：多视图
       * 路径只差视图掩码，逐视图展开每个视图一份、层号非 0 的视图另加层号 0 的一份）。
       * 某一份编失败时把已编出的各份
       * 成对交回后端。 */
      for (variant = 0; variant < ctx->variant_count; variant++) {
         const struct d3d12_gfx_view_instancing *vi_ptr = NULL;

         if (ctx->view_instancing) {
            struct d3d12_vinst_variant params;

            d3d12_vinst_variant_params(&ctx->vinst, variant, &params);
            memset(&ctx->vi, 0, sizeof(ctx->vi));
            ctx->vi.view_mask = params.view_mask;
            ctx->vi.view_index_to_view_id = params.view_index_to_view_id;
            ctx->vi.view_id_to_viewport = params.view_id_to_viewport;
            ctx->vi.viewport_output = params.viewport_output;
            ctx->vi.layer = params.layer;
            vi_ptr = &ctx->vi;
         }
         hr = ctx->dev->backend->gfx_shader_compile(ctx->dev,
            ctx->checked.has_mesh ? NULL : ctx->vertex_spirv.spirv,
            ctx->checked.has_mesh ? 0 : ctx->vertex_spirv.spirv_size,
            ctx->checked.has_mesh ? NULL : D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT,
            /* 网格管线另交放大段与网格段；顶点管线两项都为空。 */
            ctx->checked.has_amplification ? ctx->task_spirv.spirv : NULL,
            ctx->checked.has_amplification ? ctx->task_spirv.spirv_size : 0,
            ctx->checked.has_amplification ? D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT : NULL,
            ctx->checked.has_mesh ? ctx->mesh_spirv.spirv : NULL,
            ctx->checked.has_mesh ? ctx->mesh_spirv.spirv_size : 0,
            ctx->checked.has_mesh ? D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT : NULL,
            /* 没有细分段时外壳与域两段传空，后端交回的外壳与域句柄也为空。 */
            ctx->checked.has_tessellation ? ctx->hull_spirv.spirv : NULL,
            ctx->checked.has_tessellation ? ctx->hull_spirv.spirv_size : 0,
            ctx->checked.has_tessellation ? D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT : NULL,
            ctx->checked.has_tessellation ? ctx->domain_spirv.spirv : NULL,
            ctx->checked.has_tessellation ? ctx->domain_spirv.spirv_size : 0,
            ctx->checked.has_tessellation ? D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT : NULL,
            /* 没有几何段时几何段的三项传空，后端交回的几何句柄也为空。 */
            ctx->checked.has_geometry ? ctx->geometry_spirv.spirv : NULL,
            ctx->checked.has_geometry ? ctx->geometry_spirv.spirv_size : 0,
            ctx->checked.has_geometry ? D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT : NULL,
            ctx->checked.has_pixel ? ctx->pixel_spirv.spirv : NULL,
            ctx->checked.has_pixel ? ctx->pixel_spirv.spirv_size : 0,
            ctx->checked.has_pixel ? D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT : NULL,
            ctx->checked.root_signature.push_constant_dwords * 4u,
            /* 细分管线的拓扑类型是补片（d3d12_tess_check_stages 已保证），后端按
             * 它换成 PATCH_LIST；网格管线不读拓扑类型，传 0（UNDEFINED）；其余
             * 管线传原值。 */
            ctx->checked.has_mesh
               ? 0u
               : ctx->checked.has_tessellation
                    ? (uint32_t)D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH
                    : ctx->checked.topology_type,
            /* 未细分的补丁作几何段输入时的控制点数，其余管线为 0。 */
            ctx->geometry_patch_vertices,
            (const uint32_t *)ctx->checked.render_target_formats,
            ctx->checked.render_target_count, ctx->rasterization_samples,
            ctx->checked.fsc.forced, ctx->blend.alpha_to_coverage_enable, ctx->wireframe,
            /* 流输出表：没有流输出时传空，编译路径与没有这个参数时逐条相同。 */
            ctx->has_stream_output ? &ctx->so_plan : NULL,
            /* 视图实例化参数：不带视图实例化时传空，编译路径。 */
            vi_ptr,
            /* 深度范围测试的三项：是否打开、深度写是否打开、DSV 的 D3D12 格式号
             * （后端按它们给片元段加序言或补空片元着色器）。光栅化被流输出丢弃
             * 的管线状态没有片元段要运行序言，第一位传假。 */
            ctx->depth_bounds && !ctx->stream_output_discard,
            ctx->depth_write_enable, (uint32_t)ctx->checked.dsv_format,
            /* 网格管线的每图元像素输入；顶点管线传空与 0。 */
            ctx->primitive_input_count != 0 ? ctx->primitive_inputs : NULL,
            ctx->primitive_input_count,
            &ctx->variants[variant].vertex, &ctx->variants[variant].task,
            &ctx->variants[variant].mesh, &ctx->variants[variant].hull,
            &ctx->variants[variant].domain, &ctx->variants[variant].geometry,
            &ctx->variants[variant].fragment, &ctx->compiled);
         if (hr != S_OK)
            break;
      }
      /* 深度范围测试并打开深度写时，序言要读本片元写之前的已存深度，像素段因此
       * 去掉了 [earlydepthstencil]（后端在编译时去掉，见
       * panvk_d3d12_gfx_shader.c）。这里按管线状态写一行原因：每条管线状态第一次。
       * 原因行写出对象、字段与取值。 */
      if (ctx->compiled.fragment_early_fragment_tests_dropped) {
         char drop_key[64];

         snprintf(drop_key, sizeof(drop_key), "depth bounds early depth %p",
                  (void *)ctx->pso);
         d3d12_log_once("pfnCreatePipelineState", drop_key,
                        "pfnCreatePipelineState: graphics pipeline state %p: "
                        "DepthBoundsTestEnable=1, DepthWriteMask=%u: depth "
                        "bounds reads the stored depth before this fragment's "
                        "write; the pixel shader is compiled without "
                        "early_fragment_tests, the depth test runs after the "
                        "pixel shader",
                        (void *)ctx->pso,
                        (unsigned)ctx->checked.depth_stencil.DepthWriteMask);
      }
      ctx->t2 = d3d12_pipeline_now();
      if (hr != S_OK) {
         d3d12_log_once("pfnCreatePipelineState", "graphics compile failed",
                        "pfnCreatePipelineState: graphics compile failed: the "
                        "shader compiler returned 0x%08x, pipeline state %p, "
                        "vertex hash %s, hull hash %s, domain hash %s, geometry "
                        "hash %s, pixel hash %s, SPIR-V "
                        "%llu+%llu+%llu+%llu+%llu bytes, push %u dwords, compile %llu us, "
                        "variant %u of %u (view mask 0x%x), "
                        "return %s (0x%08x)",
                        (unsigned)hr, (void *)ctx->pso, ctx->vertex_hash,
                        ctx->checked.has_tessellation ? ctx->hull_hash : "(none)",
                        ctx->checked.has_tessellation ? ctx->domain_hash : "(none)",
                        ctx->checked.has_geometry ? ctx->geometry_hash : "(none)",
                        ctx->checked.has_pixel ? ctx->pixel_hash : "(none)",
                        (unsigned long long)ctx->vertex_spirv.spirv_size,
                        (unsigned long long)ctx->hull_spirv.spirv_size,
                        (unsigned long long)ctx->domain_spirv.spirv_size,
                        (unsigned long long)ctx->geometry_spirv.spirv_size,
                        (unsigned long long)ctx->pixel_spirv.spirv_size,
                        ctx->checked.root_signature.push_constant_dwords,
                        (unsigned long long)d3d12_pipeline_us(ctx->t1, ctx->t2),
                        variant, ctx->variant_count,
                        ctx->view_instancing ? ctx->vi.view_mask : 0u,
                        d3d12_pipeline_compile_hr_name(hr),
                        (unsigned)d3d12_pipeline_compile_hr(hr));
         gfx_release_translated(ctx);
         /* 失败的那一份后端不交回句柄，只交回前面编出的各份。 */
         gfx_release_shaders(ctx->dev, ctx->pso, ctx->variants, variant,
                             "no graphics shader destroy",
                             "after a variant failed to compile");
         return d3d12_pipeline_compile_hr(hr);
      }
      gfx_release_translated(ctx);
   }

   /* 顶点段写内存，而内部设备没有启用 vertexPipelineStoresAndAtomics（物理设备
    * 不报这一项，例如打开几何着色器的开关关掉时）时返回 E_NOTIMPL：绘制一侧靠
    * PanVK 把写内存的顶点阶段改走软件变体，特性没启用时软件变体不编、绘制也不
    * 改路，v10 的硬件顶点着色为无效索引投机执行，副作用会多执行一次。摘要里的
    * 写内存一位来自编译，特性一位是编译所用设备的启用特性，各段编译结果已经
    * 拿到，成对交回后端再返回，设备上不留半个对象。像素着色器写内存照建：片元
    * 段本来就按硬件执行，PanVK 的片元段写内存不需要这套改路。 */
   if (ctx->compiled.vertex_writes_memory && !ctx->compiled.vertex_stores_and_atomics) {
      d3d12_log_once("pfnCreatePipelineState", "vertex uav unsupported",
                     "pfnCreatePipelineState: graphics pipeline state %p "
                     "rejected: vertex shader hash %s writes memory "
                     "(vertex_writes_memory=1) but the internal device does not "
                     "enable feature vertexPipelineStoresAndAtomics (reported "
                     "value FALSE by the physical device), E_NOTIMPL "
                     "(0x80004001) returned to the runtime",
                     (void *)ctx->pso, ctx->vertex_hash);
      gfx_release_shaders(ctx->dev, ctx->pso, ctx->variants, ctx->variant_count,
                          "no graphics shader destroy",
                          "after the vertex uav rejection");
      return E_NOTIMPL;
   }

   /* 像素着色器写模板参考值，而 1004 不报这一项时返回 E_NOTIMPL：运行时会先按
    * 1004 的回答决定应用的写法，两边不一致时建成也画不对。各段编译结果已经拿到
    * （摘要里的写模板一位来自编译），成对交回后端再返回，设备上不留半个对象。
    * 写深度不在这里判：管线没有深度格式时照建，D3D12 允许输出被丢弃。 */
   if (ctx->checked.has_pixel && ctx->compiled.fragment_writes_stencil &&
       !d3d12_caps_shader_stencil_ref_supported()) {
      d3d12_log_once("pfnCreatePipelineState", "stencil ref unsupported",
                     "pfnCreatePipelineState: graphics pipeline state %p "
                     "rejected: pixel shader hash %s writes SV_StencilRef "
                     "(fragment_writes_stencil=1) but capability 1004 "
                     "ShaderSpecifiedStencilRef=FALSE, E_NOTIMPL (0x80004001) "
                     "returned to the runtime",
                     (void *)ctx->pso, ctx->pixel_hash);
      gfx_release_shaders(ctx->dev, ctx->pso, ctx->variants, ctx->variant_count,
                          "no graphics shader destroy",
                          "after the stencil ref rejection");
      return E_NOTIMPL;
   }
   return S_OK;
}

/* 阶段 7：存运行时着色器缓存（原 L3974-3993）、各段键副本与链接记录的分配
 * （原 L3995-4090）、清零并填建成对象与摘要（原 L4092-4263），最后写建成行、混合
 * 附件详细行并返回 S_OK（原 L4265-4475）。分配失败时先释放已分配键块与已编出
 * 的着色器再返回 E_OUTOFMEMORY。 */
static HRESULT
gfx_finish(struct gfx_create_ctx *ctx)
{
   char line[2048];
   char rasterized_text[8];
   size_t used;
   unsigned i;

   /* 着色器缓存：未命中时，两段的所有校验都过了才各存一次。存失败只写一行
    * 原因，不影响建成。 */
   if (ctx->cache_usable && !ctx->cache_hit) {
      struct d3d12_cache_pair_record vertex_record;

      /* 顶点段的配对记录取自同一次编译的片元段（pipeline_gfx_vertex_pair_record）。
       * 取不到接口时两段都不存：没有记录的顶点段条目无从判配对，只存像素段也只
       * 会造成"只命中一段"。 */
      if (pipeline_gfx_vertex_pair_record(ctx->dev, ctx->pso, ctx->variants[0].vertex,
                                          ctx->variants[0].fragment,
                                          "before the cache store",
                                          &vertex_record)) {
         d3d12_shader_cache_store_paired(ctx->dev, ctx->hRTPipelineState,
                                         &ctx->vertex_cache_key, ctx->variants[0].vertex,
                                         &vertex_record);
         if (ctx->checked.has_pixel)
            d3d12_shader_cache_store(ctx->dev, ctx->hRTPipelineState, &ctx->pixel_cache_key,
                                     ctx->variants[0].fragment);
      }
   }

   /* 各段键的副本存进对象（堆上，局部的键在返回前失效）：七块，缺席的段写全 0。
    * 分配失败时不建对象，先成对交回编译结果：与"内存不足返回 E_OUTOFMEMORY"同一
    * 口径。网格管线也存键（网格 5、放大 6 两块只由管线库存条目取用）；运行时的
    * 着色器缓存与编译器插件按 d3d12_pipeline_gfx_get_cache_key 仍取不到网格管线的
    * 段。补空片元段的合成像素键存进像素一块，缓存键入口按程序版本 0 仍回假。 */
   {
      ctx->cache_keys_store = HeapAlloc(GetProcessHeap(), 0,
                                   sizeof(*ctx->cache_keys_store) *
                                      D3D12_PIPELINE_GFX_KEY_COUNT);
      if (ctx->cache_keys_store == NULL) {
         gfx_release_shaders(ctx->dev, ctx->pso, ctx->variants, ctx->variant_count,
                             "no graphics shader destroy",
                             "after the cache key allocation failed");
         d3d12_log_once("pfnCreatePipelineState", "no cache key memory",
                        "pfnCreatePipelineState: graphics pipeline state %p "
                        "cannot allocate the %llu-byte cache keys, the compiled "
                        "shaders are released, E_OUTOFMEMORY (0x8007000e) "
                        "returned to the runtime; no count changes",
                        (void *)ctx->pso,
                        (unsigned long long)(sizeof(*ctx->cache_keys_store) *
                                             D3D12_PIPELINE_GFX_KEY_COUNT));
         return E_OUTOFMEMORY;
      }
      memset(ctx->cache_keys_store, 0,
             sizeof(*ctx->cache_keys_store) * D3D12_PIPELINE_GFX_KEY_COUNT);
      if (!ctx->checked.has_mesh) {
         ctx->cache_keys_store[D3D12_PIPELINE_GFX_KEY_VERTEX] = ctx->vertex_cache_key;
         if (ctx->checked.has_tessellation) {
            ctx->cache_keys_store[D3D12_PIPELINE_GFX_KEY_HULL] = ctx->hull_cache_key;
            ctx->cache_keys_store[D3D12_PIPELINE_GFX_KEY_DOMAIN] = ctx->domain_cache_key;
         }
         if (ctx->checked.has_geometry) {
            ctx->cache_keys_store[D3D12_PIPELINE_GFX_KEY_GEOMETRY] =
               ctx->geometry_cache_key;
         }
      } else {
         ctx->cache_keys_store[D3D12_PIPELINE_GFX_KEY_MESH] = ctx->mesh_cache_key;
         if (ctx->checked.has_amplification) {
            ctx->cache_keys_store[D3D12_PIPELINE_GFX_KEY_AMPLIFICATION] =
               ctx->amplification_cache_key;
         }
      }
      if (ctx->checked.has_pixel || ctx->depth_bounds_empty_pixel)
         ctx->cache_keys_store[D3D12_PIPELINE_GFX_KEY_PIXEL] = ctx->pixel_cache_key;
   }

   /* 链接记录：段组成含几何、细分、流输出、视图实例化、补空片元段或网格任一位时
    * 分配一份（与段组成非 0 的判据相同，见 d3d12_pipeline_library.c 的
    * library_gfx_composition）。分配放在编译成功之后：这之前的所有失败出口都不必
    * 释放它，之后只有本处的分配失败一个出口。比对字段这时都已由描述校验与流输出
    * 表算定，视图实例化段由计划给出；派生字段在下面填摘要处与 pso->info 的同名字段
    * 一起写。网格管线的拓扑类型写 0（网格不读拓扑类型）。 */
   if (ctx->checked.has_geometry || ctx->checked.has_tessellation || ctx->has_stream_output ||
       ctx->view_instancing || ctx->depth_bounds_empty_pixel || ctx->checked.has_mesh) {
      ctx->cache_link_store = HeapAlloc(GetProcessHeap(), 0,
                                   sizeof(*ctx->cache_link_store));
      if (ctx->cache_link_store == NULL) {
         if (ctx->cache_keys_store != NULL) {
            HeapFree(GetProcessHeap(), 0, ctx->cache_keys_store);
            ctx->cache_keys_store = NULL;
         }
         gfx_release_shaders(ctx->dev, ctx->pso, ctx->variants, ctx->variant_count,
                             "no graphics shader destroy",
                             "after the link block allocation failed");
         d3d12_log_once("pfnCreatePipelineState", "no link block memory",
                        "pfnCreatePipelineState: graphics pipeline state %p "
                        "cannot allocate the %llu-byte link block (geometry %u, "
                        "tessellation %u, stream output %u, view instancing %u, "
                        "depth bounds empty pixel %u, mesh %u), the compiled "
                        "shaders are released, E_OUTOFMEMORY (0x8007000e) "
                        "returned to the runtime; no count changes",
                        (void *)ctx->pso,
                        (unsigned long long)sizeof(*ctx->cache_link_store),
                        ctx->checked.has_geometry, ctx->checked.has_tessellation,
                        ctx->has_stream_output, ctx->view_instancing,
                        ctx->depth_bounds_empty_pixel, ctx->checked.has_mesh);
         return E_OUTOFMEMORY;
      }
      memset(ctx->cache_link_store, 0, sizeof(*ctx->cache_link_store));
      gfx_link_fill_comparison(ctx->cache_link_store,
                               ctx->checked.has_mesh ? 0u : ctx->checked.topology_type,
                               ctx->has_stream_output, ctx->checked.stream_output_stage,
                               &ctx->so_desc, &ctx->so_plan);
      /* 视图实例化段全是比对字段，照本次计划写；不带视图实例化时保持全 0。 */
      if (ctx->view_instancing) {
         ctx->cache_link_store->view_count = ctx->vinst.view_count;
         ctx->cache_link_store->mask_enabled = ctx->vinst.mask_enabled ? 1u : 0u;
         ctx->cache_link_store->per_view = ctx->vinst.per_view ? 1u : 0u;
         ctx->cache_link_store->layer_mask = ctx->vinst.layer_mask;
         ctx->cache_link_store->view_index_to_view_id = ctx->vinst.view_index_to_view_id;
         ctx->cache_link_store->view_id_to_viewport = ctx->vinst.view_id_to_viewport;
         ctx->cache_link_store->viewport_output = ctx->vinst.viewport_output ? 1u : 0u;
         memcpy(ctx->cache_link_store->view_layers, ctx->vinst.view_layers,
                sizeof(ctx->cache_link_store->view_layers));
      }
   }

   /* 编译结果拿到了：清零对象、记下各段与摘要。私有内存由运行时给，大小是
    * pfnCalcPrivatePipelineStateSize 的返回值。 */
   memset(ctx->pso, 0, d3d12_pipeline_gfx_private_size());
   ctx->pso->magic = D3D12_PIPELINE_GFX_MAGIC;
   ctx->pso->cache_keys = ctx->cache_keys_store;
   ctx->pso->cache_link = ctx->cache_link_store;
   ctx->pso->device = ctx->dev;
   ctx->pso->variant_count = ctx->variant_count;
   for (i = 0; i < ctx->variant_count; i++)
      ctx->pso->variant[i] = ctx->variants[i];

   /* 顶点管线记顶点段的两项；网格管线没有顶点段，顶点两项为 0，网格与放大两段
    * 的版本与哈希另记。 */
   ctx->pso->info.vertex_program_version =
      ctx->checked.has_mesh ? 0 : ctx->checked.vertex.program_version;
   ctx->pso->info.mesh_program_version =
      ctx->checked.has_mesh ? ctx->checked.mesh.program_version : 0;
   ctx->pso->info.amplification_program_version =
      ctx->checked.has_amplification ? ctx->checked.amplification.program_version : 0;
   ctx->pso->info.hull_program_version =
      ctx->checked.has_tessellation ? ctx->checked.hull.program_version : 0;
   ctx->pso->info.domain_program_version =
      ctx->checked.has_tessellation ? ctx->checked.domain.program_version : 0;
   ctx->pso->info.geometry_program_version =
      ctx->checked.has_geometry ? ctx->checked.geometry.program_version : 0;
   ctx->pso->info.pixel_program_version =
      ctx->checked.has_pixel ? ctx->checked.pixel.program_version : 0;
   if (!ctx->checked.has_mesh)
      ctx->pso->info.vertex_hash = ctx->checked.vertex.hash;
   ctx->pso->info.mesh_hash = ctx->checked.mesh.hash;
   ctx->pso->info.amplification_hash = ctx->checked.amplification.hash;
   ctx->pso->info.hull_hash = ctx->checked.hull.hash;
   ctx->pso->info.domain_hash = ctx->checked.domain.hash;
   ctx->pso->info.geometry_hash = ctx->checked.geometry.hash;
   ctx->pso->info.pixel_hash = ctx->checked.pixel.hash;
   if (!ctx->checked.has_mesh) {
      ctx->pso->info.vertex_key_digest = gfx_key_digest(&ctx->link.vertex);
      ctx->pso->info.vertex_key_inputs = ctx->link.vertex.input_count;
      ctx->pso->info.vertex_key_outputs = ctx->link.vertex.output_count;
   }
   ctx->pso->info.hull_key_digest = gfx_key_digest(&ctx->link.hull);
   ctx->pso->info.domain_key_digest = gfx_key_digest(&ctx->link.domain);
   ctx->pso->info.geometry_key_digest = gfx_key_digest(&ctx->link.geometry);
   ctx->pso->info.pixel_key_digest = gfx_key_digest(&ctx->link.pixel);
   ctx->pso->info.point_topology = ctx->checked.point_topology;
   ctx->pso->info.hull_key_inputs = ctx->link.hull.input_count;
   ctx->pso->info.hull_key_outputs = ctx->link.hull.output_count;
   ctx->pso->info.domain_key_inputs = ctx->link.domain.input_count;
   ctx->pso->info.domain_key_outputs = ctx->link.domain.output_count;
   ctx->pso->info.geometry_key_inputs = ctx->link.geometry.input_count;
   ctx->pso->info.geometry_key_outputs = ctx->link.geometry.output_count;
   ctx->pso->info.pixel_key_inputs = ctx->link.pixel.input_count;
   ctx->pso->info.pixel_key_outputs = ctx->link.pixel.output_count;
   ctx->pso->info.linked_inputs = ctx->link.linked_inputs;
   ctx->pso->info.unwritten_inputs = ctx->link.unwritten_inputs;
   ctx->pso->info.linked_geometry_inputs = ctx->link.linked_geometry_inputs;
   ctx->pso->info.unwritten_geometry_inputs = ctx->link.unwritten_geometry_inputs;
   ctx->pso->info.has_geometry = ctx->checked.has_geometry;
   ctx->pso->info.has_mesh = ctx->checked.has_mesh;
   ctx->pso->info.has_amplification = ctx->checked.has_amplification;
   /* 深度范围测试而没有像素着色器：后端补编了一份只有序言的空片元着色器（见
    * 上面的编译参数）。这条管线状态按有像素段建成，绘制时绑它；应用的
    * 颜色输出签名仍按没有像素着色器处理（pixel_program_version 为 0）。 */
   ctx->pso->info.has_pixel =
      ctx->checked.has_pixel || (ctx->depth_bounds && ctx->compiled.has_fragment);
   /* 流输出摘要：项数、源阶段与四个步长。没有流输出时项数与源阶段为 0、步长全 0。 */
   ctx->pso->info.stream_output_items = ctx->has_stream_output ? ctx->so_plan.count : 0u;
   ctx->pso->info.stream_output_stage =
      ctx->has_stream_output ? ctx->checked.stream_output_stage : 0;
   memcpy(ctx->pso->info.stream_output_strides, ctx->so_plan.strides,
          sizeof(ctx->pso->info.stream_output_strides));
   /* 细分摘要：has_tessellation 与输入控制点数是绘制与设图形状态要用的两位
    * （D12-DRAW）；四个属性从外壳段译出的 SPIR-V 读出，建成行的 tess= 段按它
    * 们写。 */
   ctx->pso->info.has_tessellation = ctx->checked.has_tessellation;
   ctx->pso->info.writes_layer = gfx_last_stage_writes_layer(&ctx->checked);
   /* 六项派生字段只有翻译才得到。命中多段条目时翻译被跳过，它们从链接块还原；
    * 其余路径从翻译结果取。两处同源：链接记录的这六项在下面按 pso->info 写，
    * 条目里存的因此就是这里写进摘要的值。 */
   ctx->pso->info.geometry_patch_vertices =
      ctx->library_link_used ? ctx->library_link.geometry_patch_vertices
                        : ctx->geometry_patch_vertices;
   ctx->pso->info.hull_input_control_points =
      ctx->checked.has_tessellation
         ? (ctx->library_link_used ? ctx->library_link.hull_input_control_points
                              : ctx->hull_spirv.tess.input_control_points)
         : 0u;
   ctx->pso->info.tess_domain =
      ctx->checked.has_tessellation
         ? (ctx->library_link_used
               ? (enum d3d12_tess_domain)ctx->library_link.tess_domain
               : ctx->hull_spirv.tess.domain)
         : D3D12_TESS_DOMAIN_UNSPECIFIED;
   ctx->pso->info.tess_partitioning =
      ctx->checked.has_tessellation
         ? (ctx->library_link_used
               ? (enum d3d12_tess_partitioning)ctx->library_link.tess_partitioning
               : ctx->hull_spirv.tess.partitioning)
         : D3D12_TESS_PARTITIONING_UNSPECIFIED;
   ctx->pso->info.tess_output_topology =
      ctx->checked.has_tessellation
         ? (ctx->library_link_used
               ? (enum d3d12_tess_output_topology)ctx->library_link.tess_output_topology
               : ctx->hull_spirv.tess.output)
         : D3D12_TESS_OUTPUT_UNSPECIFIED;
   ctx->pso->info.tess_output_control_points =
      ctx->checked.has_tessellation
         ? (ctx->library_link_used ? ctx->library_link.tess_output_control_points
                              : ctx->hull_spirv.tess.output_control_points)
         : 0u;
   /* 链接记录的派生字段与摘要同源：命中时翻译被跳过，这六项只能从链接块还原，
    * 因此两处必须逐项相同（写在这里而不另算一遍）。其余管线状态没有链接记录。 */
   if (ctx->pso->cache_link != NULL) {
      ctx->pso->cache_link->geometry_patch_vertices =
         ctx->pso->info.geometry_patch_vertices;
      ctx->pso->cache_link->hull_input_control_points =
         ctx->pso->info.hull_input_control_points;
      ctx->pso->cache_link->tess_output_control_points =
         ctx->pso->info.tess_output_control_points;
      ctx->pso->cache_link->tess_domain = (uint32_t)ctx->pso->info.tess_domain;
      ctx->pso->cache_link->tess_partitioning =
         (uint32_t)ctx->pso->info.tess_partitioning;
      ctx->pso->cache_link->tess_output_topology =
         (uint32_t)ctx->pso->info.tess_output_topology;
   }
   ctx->pso->info.vertex_writes_point_size = ctx->compiled.vertex_writes_point_size;
   ctx->pso->info.vertex_binary_size = ctx->compiled.vertex_binary_size;
   ctx->pso->info.fragment_binary_size = ctx->compiled.fragment_binary_size;
   ctx->pso->info.vertex_shared_size = ctx->compiled.vertex_shared_size;
   ctx->pso->info.fragment_shared_size = ctx->compiled.fragment_shared_size;
   ctx->pso->info.vertex_writes_memory = ctx->compiled.vertex_writes_memory;
   ctx->pso->info.vertex_software_variant = ctx->compiled.vertex_software_variant;
   ctx->pso->info.fragment_writes_memory = ctx->compiled.fragment_writes_memory;
   ctx->pso->info.fragment_writes_depth = ctx->compiled.fragment_writes_depth;
   ctx->pso->info.fragment_writes_stencil = ctx->compiled.fragment_writes_stencil;
   ctx->pso->info.fragment_writes_coverage = ctx->compiled.fragment_writes_coverage;
   ctx->pso->info.fragment_sample_shading = ctx->compiled.fragment_sample_shading;
   ctx->pso->info.fragment_early_fragment_tests =
      ctx->compiled.fragment_early_fragment_tests;
   ctx->pso->info.blend = ctx->blend;
   ctx->pso->info.raster = ctx->raster;
   ctx->pso->info.depth_stencil = ctx->depth_stencil;
   ctx->pso->info.vertex_input = ctx->vertex_input;
   ctx->pso->info.render_target_count = ctx->checked.render_target_count;
   ctx->pso->info.null_attachment_mask = ctx->checked.null_attachment_mask;
   memcpy(ctx->pso->info.render_target_formats, ctx->checked.render_target_formats,
          sizeof(ctx->pso->info.render_target_formats));
   memcpy(ctx->pso->info.declared_render_target_formats,
          ctx->checked.declared_render_target_formats,
          sizeof(ctx->pso->info.declared_render_target_formats));
   ctx->pso->info.dsv_format = ctx->checked.dsv_format;
   ctx->pso->info.sample_count = ctx->checked.sample_count;
   ctx->pso->info.sample_quality = ctx->checked.sample_quality;
   ctx->pso->info.sample_mask = ctx->checked.sample_mask;
   ctx->pso->info.rasterization_samples = ctx->rasterization_samples;
   ctx->pso->info.fsc = ctx->checked.fsc;
   ctx->pso->info.topology_type = ctx->checked.topology_type;
   ctx->pso->info.ib_strip_cut_value = ctx->checked.ib_strip_cut_value;
   ctx->pso->info.flags = ctx->checked.flags;
   ctx->pso->info.node_mask = ctx->checked.node_mask;
   ctx->pso->info.push_constant_dwords = ctx->checked.root_signature.push_constant_dwords;
   ctx->pso->info.root_signature = (struct d3d12_pipeline_root_signature){
      .version = ctx->checked.root_signature.version,
      .num_parameters = ctx->checked.root_signature.num_parameters,
      .num_static_samplers = ctx->checked.root_signature.num_static_samplers,
      .push_constant_dwords = ctx->checked.root_signature.push_constant_dwords,
   };
   /* 视图实例化摘要与实际编出的份数：绘制一侧按它算有效层掩码与变体下标，不
    * 做视图实例化的管线摘要全 0、份数 1。 */
   ctx->pso->info.view_instancing = ctx->vinst;
   ctx->pso->info.view_instancing_variants = ctx->variant_count;
   d3d12_device_live_add(ctx->dev, D3D12_DEVICE_LIVE_PIPELINE_STATE, 1);

   /* 建成行：顶点与像素段的程序版本与代码字节数、几何段程序的散列（没有几何段写
    * none）、顶点与像素两份位置号表的条数、三种状态的摘要、写内存的三项、片元段
    * 的五项、渲染目标与深度格式、采样与掩码、拓扑类型。几何键的条数在摘要里。
    * 程序版本的文本按版本令牌写出（DXIL 是 vs_6_0、ps_6_0，DXBC 是 vs_5_0 一类），
    * DXBC 的段另写 bytecode=DXBC（与着色器对象的建成行同一写法）。 */
   {
      char vertex_text[16];
      char pixel_text[16];
      char mesh_text[16];
      char amplification_text[16];

      if (ctx->checked.has_mesh) {
         /* 网格管线的建成行：先写网格段与放大段（没有放大段写 none），其余各段
          * 与顶点管线同一写法。 */
         d3d12_trace_program_text(ctx->pso->info.mesh_program_version, mesh_text,
                                  sizeof(mesh_text));
         if (ctx->checked.has_amplification)
            d3d12_trace_program_text(ctx->pso->info.amplification_program_version,
                                     amplification_text,
                                     sizeof(amplification_text));
         used = (size_t)snprintf(
            line, sizeof(line),
            "pfnCreatePipelineState: pipeline state %p created: graphics mesh "
            "ms=%s (0x%08x) %u bytes, as=%s, ",
            (void *)ctx->pso, mesh_text, ctx->pso->info.mesh_program_version,
            ctx->checked.mesh.code_size,
            ctx->checked.has_amplification ? amplification_text : "none");
      } else {
         d3d12_trace_program_text(ctx->pso->info.vertex_program_version, vertex_text,
                                  sizeof(vertex_text));
         used = (size_t)snprintf(
            line, sizeof(line),
            "pfnCreatePipelineState: pipeline state %p created: graphics %s "
            "(0x%08x)%s %u bytes, ",
            (void *)ctx->pso, vertex_text, ctx->pso->info.vertex_program_version,
            ctx->checked.vertex.bytecode == D3D12_DXBC_BYTECODE_DXBC ? " bytecode=DXBC"
                                                                : "",
            ctx->checked.vertex.code_size);
      }
      if (ctx->checked.has_pixel) {
         d3d12_trace_program_text(ctx->pso->info.pixel_program_version, pixel_text,
                                  sizeof(pixel_text));
         used += (size_t)snprintf(
            line + used, sizeof(line) - used, "%s (0x%08x)%s %u bytes",
            pixel_text, ctx->pso->info.pixel_program_version,
            ctx->checked.pixel.bytecode == D3D12_DXBC_BYTECODE_DXBC ? " bytecode=DXBC"
                                                               : "",
            ctx->checked.pixel.code_size);
      } else {
         used += (size_t)snprintf(line + used, sizeof(line) - used,
                                  "no pixel shader");
      }
      /* 几何段一段：有几何着色器时写它的程序散列（与各段拒绝行里的 shader hash
       * 同一份），没有时写 none。外壳与域两段同样各写散列或 none；有细分段时
       * 另写 tess= 一段（域/划分/输出拓扑/输入控制点/输出控制点，外壳段译出的
       * 属性）。 */
      used += (size_t)snprintf(line + used, sizeof(line) - used, ", gs=%s",
                               ctx->checked.has_geometry ? ctx->geometry_hash : "none");
      used += (size_t)snprintf(
         line + used, sizeof(line) - used, ", hs=%s ds=%s",
         ctx->checked.has_tessellation ? ctx->hull_hash : "none",
         ctx->checked.has_tessellation ? ctx->domain_hash : "none");
   }
   if (ctx->checked.has_tessellation) {
      used += (size_t)snprintf(
         line + used, sizeof(line) - used, ", tess=%s/%s/%s/%u/%u",
         gfx_tess_domain_text(ctx->pso->info.tess_domain),
         gfx_tess_partitioning_text(ctx->pso->info.tess_partitioning),
         gfx_tess_output_text(ctx->pso->info.tess_output_topology),
         ctx->pso->info.hull_input_control_points,
         ctx->pso->info.tess_output_control_points);
   }
   /* carrier 记录声明所在的句柄。gs-null 表示几何句柄只提供声明，
    * so 另记实际捕获输出的阶段。 */
   if (!ctx->has_stream_output || ctx->stream_output_discard) {
      snprintf(rasterized_text, sizeof(rasterized_text), "none");
   } else {
      snprintf(rasterized_text, sizeof(rasterized_text), "%u",
               d3d12_so_rasterization_stream(ctx->so_desc.rasterized_stream));
   }
   used += (size_t)snprintf(
      line + used, sizeof(line) - used,
      ", so=%s items=%u strides=%u,%u,%u,%u rasterized=%s carrier=%s",
      ctx->has_stream_output ? gfx_so_stage_text(ctx->checked.stream_output_stage) : "none",
      ctx->has_stream_output ? ctx->so_plan.count : 0u, ctx->so_plan.strides[0],
      ctx->so_plan.strides[1], ctx->so_plan.strides[2], ctx->so_plan.strides[3],
      rasterized_text,
      ctx->has_stream_output ? gfx_so_carrier_text(ctx->checked.stream_output_carrier)
                        : "none");
   /* 视图实例化一段：个数、层掩码、两张表、要不要写视口号与变体份数。不做视图
    * 实例化的管线不写这一段，建成行。 */
   if (ctx->view_instancing) {
      used += (size_t)snprintf(
         line + used, sizeof(line) - used,
         ", vinst views=%u mask=0x%x id=0x%x vp=0x%08x vp-out=%u variants=%u",
         ctx->vinst.view_count, ctx->vinst.layer_mask, ctx->vinst.view_index_to_view_id,
         ctx->vinst.view_id_to_viewport, (unsigned)ctx->vinst.viewport_output,
         ctx->variant_count);
      /* 逐视图展开另写一行：各视图的层号、层号 0 的另编份数与走这条路径的原因
       * （建成行的长度不变，多视图路径的建成行）。 */
      if (ctx->vinst.per_view)
         d3d12_log("pfnCreatePipelineState: graphics pipeline state %p: view "
                   "instancing drawn per view (%u draws per draw), layers "
                   "%u/%u/%u/%u, %u layer-0 fallback variant(s): %s",
                   (void *)ctx->pso, ctx->vinst.view_count, ctx->vinst.view_layers[0],
                   ctx->vinst.view_layers[1], ctx->vinst.view_layers[2],
                   ctx->vinst.view_layers[3], d3d12_vinst_zero_layer_views(&ctx->vinst),
                   ctx->checked.view_instancing.per_view_why);
   }
   /* 库命中与耗时：放在这一段的中间而不放在行末，因为建成行有 D3D12_LOG_LINE_MAX
    * 的字节上限，网格加视图实例化的整行在行末加这一段会被截掉（日志规则不改）。
    * 文本仍是 ", pipeline library hit in <微秒> us"，查条目到读摘要的总耗时。 */
   if (ctx->library_hit)
      used += (size_t)snprintf(line + used, sizeof(line) - used, "%s",
                               ctx->library_hit_text);
   used += (size_t)snprintf(
      line + used, sizeof(line) - used,
      ", position table vs in=%u out=%u ps in=%u out=%u linked=%u "
      "unwritten=%u, blend logic=%u/%u a2c=%u independent=%u dual=%u "
      "rt0-blend=%u mask=0x%x",
      ctx->pso->info.vertex_key_inputs, ctx->pso->info.vertex_key_outputs,
      ctx->pso->info.pixel_key_inputs, ctx->pso->info.pixel_key_outputs,
      ctx->pso->info.linked_inputs, ctx->pso->info.unwritten_inputs,
      (unsigned)ctx->blend.logic_op_enable, (unsigned)ctx->blend.logic_op,
      (unsigned)ctx->blend.alpha_to_coverage_enable,
      (unsigned)ctx->blend.independent_blend_enable, (unsigned)ctx->blend.dual_source,
      (unsigned)ctx->blend.attachments[0].blend_enable,
      ctx->blend.attachments[0].color_write_mask);
   used += (size_t)snprintf(
      line + used, sizeof(line) - used,
      ", raster fill=%u cull=0x%x front=%s bias=%g/%g/%g line=%u "
      "forced-samples=%u fsc-forced=%u fsc-widen=%u fsc-no-attach=%u",
      ctx->raster.summary.fill_mode, ctx->raster.summary.cull_mode,
      ctx->raster.summary.front_counter_clockwise ? "ccw" : "cw",
      (double)ctx->raster.summary.depth_bias, (double)ctx->raster.summary.depth_bias_clamp,
      (double)ctx->raster.summary.slope_scaled_depth_bias,
      ctx->raster.summary.line_rasterization_mode, ctx->raster.summary.forced_sample_count,
      ctx->checked.fsc.forced, (unsigned)ctx->checked.fsc.widen,
      ctx->checked.fsc.no_attachment_samples);
   used += (size_t)snprintf(
      line + used, sizeof(line) - used,
      ", depth test=%u write=%u compare=%u bounds=%u stencil test=%u "
      "front=%u/mask 0x%x back=%u/mask 0x%x",
      (unsigned)ctx->depth_stencil.depth_test_enable,
      (unsigned)ctx->depth_stencil.depth_write_enable,
      (unsigned)ctx->depth_stencil.depth_compare_op,
      (unsigned)ctx->depth_stencil.depth_bounds_test_enable,
      (unsigned)ctx->depth_stencil.stencil_test_enable,
      (unsigned)ctx->depth_stencil.front.compare_op, ctx->depth_stencil.front.write_mask,
      (unsigned)ctx->depth_stencil.back.compare_op, ctx->depth_stencil.back.write_mask);
   used += (size_t)snprintf(
      line + used, sizeof(line) - used,
      ", uav vertex=%u sw-variant=%u fragment=%u",
      (unsigned)ctx->pso->info.vertex_writes_memory,
      (unsigned)ctx->pso->info.vertex_software_variant,
      (unsigned)ctx->pso->info.fragment_writes_memory);
   used += (size_t)snprintf(
      line + used, sizeof(line) - used,
      ", fragment depth=%u stencil=%u coverage=%u per-sample=%u early-depth=%u",
      (unsigned)ctx->pso->info.fragment_writes_depth,
      (unsigned)ctx->pso->info.fragment_writes_stencil,
      (unsigned)ctx->pso->info.fragment_writes_coverage,
      (unsigned)ctx->pso->info.fragment_sample_shading,
      (unsigned)ctx->pso->info.fragment_early_fragment_tests);
   used += (size_t)snprintf(line + used, sizeof(line) - used,
                            ", render targets %u:",
                            ctx->checked.render_target_count);
   for (i = 0; i < ctx->checked.render_target_count; i++) {
      used += (size_t)snprintf(line + used, sizeof(line) - used, "%s%u",
                               i == 0 ? " " : ",",
                               (unsigned)ctx->checked.render_target_formats[i]);
   }
   if (ctx->checked.render_target_count == 0)
      used += (size_t)snprintf(line + used, sizeof(line) - used, " none");
   if (ctx->checked.dsv_format == DXGI_FORMAT_UNKNOWN) {
      used += (size_t)snprintf(line + used, sizeof(line) - used,
                               ", depth none");
   } else {
      used += (size_t)snprintf(line + used, sizeof(line) - used, ", depth %u",
                               (unsigned)ctx->checked.dsv_format);
   }
   {
      char zero_binding_text[16];

      /* 顶点输入一段的末尾写出零绑定的槽号；没有缺元素的输入（或没挂上）写
       * none。 */
      if (ctx->vertex_input.zero_binding == D3D12_VERTEX_INPUT_NO_ZERO_BINDING)
         snprintf(zero_binding_text, sizeof(zero_binding_text), "none");
      else
         snprintf(zero_binding_text, sizeof(zero_binding_text), "%u",
                  (unsigned)ctx->vertex_input.zero_binding);
      snprintf(
         line + used, sizeof(line) - used,
         ", samples %u/%u mask 0x%08x, topology %s, strip cut %u, vertex input "
         "%u bindings %u attributes %u divisors zero-filled=%u "
         "zero-binding=%s, shared %u/%u bytes, push %u dwords, translate %llu "
         "us, compile %llu us%s",
         ctx->checked.sample_count, ctx->checked.sample_quality, ctx->checked.sample_mask,
         gfx_topology_text(ctx->checked.topology_type), ctx->checked.ib_strip_cut_value,
         ctx->vertex_input.binding_count, ctx->vertex_input.attribute_count,
         ctx->vertex_input.divisor_count, ctx->vertex_input.zero_filled_inputs,
         zero_binding_text, ctx->compiled.vertex_shared_size,
         ctx->compiled.fragment_shared_size,
         ctx->checked.root_signature.push_constant_dwords,
         (unsigned long long)d3d12_pipeline_us(ctx->t0, ctx->t1_translate),
         (unsigned long long)d3d12_pipeline_us(ctx->t1, ctx->t2),
         ctx->cache_hit && !ctx->library_hit ? ", shader cache hit" : "");
   }
   d3d12_log("%s", line);
   gfx_log_blend_attachments(ctx->pso, &ctx->blend);
   return S_OK;
}

/* 图形管线状态的创建入口：严格按原次序的七步流水线（加一步早期缓存准备，原因见
 * gfx_cache_prepare）。各阶段自己完成该段的错误返回与资源清理；校验/译/编失败时
 * 不留半个对象。 */
HRESULT
d3d12_pipeline_gfx_create(struct d3d12_device *dev,
                          const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                          void *memory,
                          D3D12DDI_HRTPIPELINESTATE hRTPipelineState)
{
   struct gfx_create_ctx ctx;
   HRESULT hr;

   gfx_create_ctx_init(&ctx, dev, args, memory, hRTPipelineState);

   /* 1. 着色器段、变体键与诊断 */
   hr = gfx_resolve_stages(&ctx);
   if (hr != S_OK)
      return hr;
   /* 2. 缓存键早期准备（根签名哈希、线框/加宽位与运行时缓存开关） */
   hr = gfx_cache_prepare(&ctx);
   if (hr != S_OK)
      return hr;
   /* 3. 流输出、视图实例化与能力校验 */
   hr = gfx_validate_so_vi(&ctx);
   if (hr != S_OK)
      return hr;
   /* 4. 固定功能状态与顶点输入翻译 */
   hr = gfx_translate_states(&ctx);
   if (hr != S_OK)
      return hr;
   /* 5. 各段缓存键与可缓存判定 */
   gfx_cache_keys(&ctx);
   /* 6. 管线库查找 */
   gfx_library_lookup(&ctx);
   /* 7. 着色器翻译与编译（含运行时缓存查找与编译结果校验） */
   hr = gfx_compile_stages(&ctx);
   if (hr != S_OK)
      return hr;
   /* 8. 存缓存、摘要与建成行 */
   return gfx_finish(&ctx);
}



void
d3d12_pipeline_gfx_destroy(struct d3d12_device *dev, void *memory)
{
   struct d3d12_pipeline_gfx *pso = memory;

   (void)dev;
   /* 各份的各段成对交回：它们持有内部逻辑设备上的 GPU 内存，是不可逆的那一步。
    * 份数在建成时定下（不带视图实例化时 1）。 */
   if (pso->device != NULL && pso->device->backend != NULL &&
       pso->device->backend->gfx_shader_destroy != NULL) {
      unsigned i;

      for (i = 0; i < pso->variant_count; i++) {
         struct d3d12_pipeline_gfx_variant *shader = &pso->variant[i];

         if (shader->vertex == NULL && shader->task == NULL &&
             shader->mesh == NULL && shader->hull == NULL &&
             shader->domain == NULL && shader->geometry == NULL &&
             shader->fragment == NULL)
            continue;
         pso->device->backend->gfx_shader_destroy(pso->device, shader->vertex,
            shader->task, shader->mesh, shader->hull, shader->domain,
            shader->geometry, shader->fragment);
         memset(shader, 0, sizeof(*shader));
      }
   } else if (pso->variant_count != 0) {
      d3d12_log_once("pfnDestroyPipelineState", "no graphics shader destroy",
                     "pfnDestroyPipelineState: graphics pipeline state %p "
                     "cannot release the %u variant(s) of compiled shaders: the "
                     "backend of device %p has no graphics shader destroy "
                     "entry, the GPU memory stays allocated",
                     (void *)pso, pso->variant_count, (void *)pso->device);
   }
   pso->variant_count = 0;
   /* 各段键的副本是本对象自己的分配，与着色器无关，随后释放。 */
   if (pso->cache_keys != NULL) {
      HeapFree(GetProcessHeap(), 0, pso->cache_keys);
      pso->cache_keys = NULL;
   }
   if (pso->cache_link != NULL) {
      HeapFree(GetProcessHeap(), 0, pso->cache_link);
      pso->cache_link = NULL;
   }
   d3d12_device_live_remove(pso->device, D3D12_DEVICE_LIVE_PIPELINE_STATE, 1);
   pso->magic = 0;
}

bool
d3d12_pipeline_gfx_get_info(const void *memory,
                            struct d3d12_pipeline_gfx_info *out)
{
   const struct d3d12_pipeline_gfx *pso = memory;

   if (pso == NULL || out == NULL || pso->magic != D3D12_PIPELINE_GFX_MAGIC)
      return false;
   *out = pso->info;
   return true;
}

void *
d3d12_pipeline_gfx_get_vertex_shader(const void *memory)
{
   return d3d12_pipeline_gfx_get_vertex_shader_variant(memory, 0);
}

void *
d3d12_pipeline_gfx_get_task_shader(const void *memory)
{
   return d3d12_pipeline_gfx_get_task_shader_variant(memory, 0);
}

void *
d3d12_pipeline_gfx_get_mesh_shader(const void *memory)
{
   return d3d12_pipeline_gfx_get_mesh_shader_variant(memory, 0);
}

void *
d3d12_pipeline_gfx_get_hull_shader(const void *memory)
{
   return d3d12_pipeline_gfx_get_hull_shader_variant(memory, 0);
}

void *
d3d12_pipeline_gfx_get_domain_shader(const void *memory)
{
   return d3d12_pipeline_gfx_get_domain_shader_variant(memory, 0);
}

void *
d3d12_pipeline_gfx_get_geometry_shader(const void *memory)
{
   return d3d12_pipeline_gfx_get_geometry_shader_variant(memory, 0);
}

void *
d3d12_pipeline_gfx_get_fragment_shader(const void *memory)
{
   return d3d12_pipeline_gfx_get_fragment_shader_variant(memory, 0);
}

/* 变体下标定到对象里的一份：越界时写一行原因（只写第一次）并退回第 0 份。
 * 越界说明绘制一侧算出的下标与这条管线的层掩码不一致，退回第 0 份至少让这一
 * 次绘制的视图掩码与编译的掩码有交集，不整批丢弃。 */
static const struct d3d12_pipeline_gfx_variant *
gfx_variant_at(const void *memory, unsigned variant, const char *stage)
{
   const struct d3d12_pipeline_gfx *pso = memory;

   if (pso == NULL || pso->magic != D3D12_PIPELINE_GFX_MAGIC)
      return NULL;
   if (variant < pso->variant_count)
      return &pso->variant[variant];
   d3d12_log_once("d3d12_pipeline_gfx_get_shader", stage,
                  "graphics pipeline state %p: variant %u %s asked for but the "
                  "pipeline state holds %u variant(s); variant 0 is returned",
                  (void *)pso, variant, stage, pso->variant_count);
   return &pso->variant[0];
}

void *
d3d12_pipeline_gfx_get_vertex_shader_variant(const void *memory,
                                             unsigned variant)
{
   const struct d3d12_pipeline_gfx_variant *shader =
      gfx_variant_at(memory, variant, "vertex shader");

   return shader != NULL ? shader->vertex : NULL;
}

void *
d3d12_pipeline_gfx_get_task_shader_variant(const void *memory,
                                           unsigned variant)
{
   const struct d3d12_pipeline_gfx_variant *shader =
      gfx_variant_at(memory, variant, "task shader");

   return shader != NULL ? shader->task : NULL;
}

void *
d3d12_pipeline_gfx_get_mesh_shader_variant(const void *memory,
                                           unsigned variant)
{
   const struct d3d12_pipeline_gfx_variant *shader =
      gfx_variant_at(memory, variant, "mesh shader");

   return shader != NULL ? shader->mesh : NULL;
}

void *
d3d12_pipeline_gfx_get_hull_shader_variant(const void *memory,
                                           unsigned variant)
{
   const struct d3d12_pipeline_gfx_variant *shader =
      gfx_variant_at(memory, variant, "hull shader");

   return shader != NULL ? shader->hull : NULL;
}

void *
d3d12_pipeline_gfx_get_domain_shader_variant(const void *memory,
                                             unsigned variant)
{
   const struct d3d12_pipeline_gfx_variant *shader =
      gfx_variant_at(memory, variant, "domain shader");

   return shader != NULL ? shader->domain : NULL;
}

void *
d3d12_pipeline_gfx_get_geometry_shader_variant(const void *memory,
                                               unsigned variant)
{
   const struct d3d12_pipeline_gfx_variant *shader =
      gfx_variant_at(memory, variant, "geometry shader");

   return shader != NULL ? shader->geometry : NULL;
}

void *
d3d12_pipeline_gfx_get_fragment_shader_variant(const void *memory,
                                               unsigned variant)
{
   const struct d3d12_pipeline_gfx_variant *shader =
      gfx_variant_at(memory, variant, "fragment shader");

   return shader != NULL ? shader->fragment : NULL;
}

bool
d3d12_pipeline_gfx_view_instancing(const void *memory,
                                   struct d3d12_vinst_state *out)
{
   const struct d3d12_pipeline_gfx *pso = memory;

   if (pso == NULL || out == NULL || pso->magic != D3D12_PIPELINE_GFX_MAGIC)
      return false;
   *out = pso->info.view_instancing;
   return out->view_count != 0;
}

bool
d3d12_pipeline_gfx_get_cache_key(const void *memory, unsigned stage,
                                 struct d3d12_cache_key *out)
{
   const struct d3d12_pipeline_gfx *pso = memory;
   unsigned index;

   if (pso == NULL || out == NULL || pso->magic != D3D12_PIPELINE_GFX_MAGIC ||
       pso->cache_keys == NULL)
      return false;
   /* 网格管线不进运行时的着色器缓存与编译器插件：网格管线的两段键只由管线库的
    * 取键入口给出，这里一律回假。 */
   if (pso->info.has_mesh)
      return false;
   switch (stage) {
   case D3D12_GFX_SHADER_VERTEX:
      index = D3D12_PIPELINE_GFX_KEY_VERTEX;
      break;
   case D3D12_GFX_SHADER_PIXEL:
      /* 深度范围测试补编的空片元着色器没有应用的程序版本（为 0），也不进缓存
       * 与管线库：这条管线状态没有应用可以按段引用的像素着色器。 */
      if (!pso->info.has_pixel || pso->info.pixel_program_version == 0)
         return false;
      index = D3D12_PIPELINE_GFX_KEY_PIXEL;
      break;
   case D3D12_GFX_SHADER_HULL:
      if (!pso->info.has_tessellation)
         return false;
      index = D3D12_PIPELINE_GFX_KEY_HULL;
      break;
   case D3D12_GFX_SHADER_DOMAIN:
      if (!pso->info.has_tessellation)
         return false;
      index = D3D12_PIPELINE_GFX_KEY_DOMAIN;
      break;
   case D3D12_GFX_SHADER_GEOMETRY:
      if (!pso->info.has_geometry)
         return false;
      index = D3D12_PIPELINE_GFX_KEY_GEOMETRY;
      break;
   default:
      return false;
   }
   *out = pso->cache_keys[index];
   return true;
}

bool
d3d12_pipeline_gfx_get_library_key(const void *memory, unsigned stage,
                                   struct d3d12_cache_key *out)
{
   const struct d3d12_pipeline_gfx *pso = memory;
   unsigned index;

   if (pso == NULL || out == NULL || pso->magic != D3D12_PIPELINE_GFX_MAGIC ||
       pso->cache_keys == NULL)
      return false;
   switch (stage) {
   case D3D12_GFX_SHADER_VERTEX:
      if (pso->info.has_mesh)
         return false;
      index = D3D12_PIPELINE_GFX_KEY_VERTEX;
      break;
   case D3D12_GFX_SHADER_TASK:
      if (!pso->info.has_amplification)
         return false;
      index = D3D12_PIPELINE_GFX_KEY_AMPLIFICATION;
      break;
   case D3D12_GFX_SHADER_MESH:
      if (!pso->info.has_mesh)
         return false;
      index = D3D12_PIPELINE_GFX_KEY_MESH;
      break;
   case D3D12_GFX_SHADER_PIXEL:
      /* 补空片元段的合成键也在这里给出（has_pixel 为真、程序版本为 0）；
       * d3d12_pipeline_gfx_get_cache_key 对同一段回假。 */
      if (!pso->info.has_pixel)
         return false;
      index = D3D12_PIPELINE_GFX_KEY_PIXEL;
      break;
   case D3D12_GFX_SHADER_HULL:
      if (!pso->info.has_tessellation)
         return false;
      index = D3D12_PIPELINE_GFX_KEY_HULL;
      break;
   case D3D12_GFX_SHADER_DOMAIN:
      if (!pso->info.has_tessellation)
         return false;
      index = D3D12_PIPELINE_GFX_KEY_DOMAIN;
      break;
   case D3D12_GFX_SHADER_GEOMETRY:
      if (!pso->info.has_geometry)
         return false;
      index = D3D12_PIPELINE_GFX_KEY_GEOMETRY;
      break;
   default:
      return false;
   }
   *out = pso->cache_keys[index];
   return true;
}

bool
d3d12_pipeline_gfx_get_link(const void *memory, struct d3d12_cache_link *out)
{
   const struct d3d12_pipeline_gfx *pso = memory;

   if (pso == NULL || out == NULL || pso->magic != D3D12_PIPELINE_GFX_MAGIC ||
       pso->cache_link == NULL)
      return false;
   memcpy(out, pso->cache_link, sizeof(*out));
   return true;
}

void *
d3d12_pipeline_gfx_get_stage_shader_variant(const void *memory,
                                            unsigned variant, unsigned stage)
{
   const struct d3d12_pipeline_gfx *pso = memory;

   if (pso == NULL || pso->magic != D3D12_PIPELINE_GFX_MAGIC)
      return NULL;
   /* 下标不小于这条管线实际编出的份数时回空并写一行原因（只写第一次）：管线库按
    * 份取段时这表示条目头的变体数与对象不符，与绘制一侧"退回第 0 份"的取舍不同，
    * 这里不能拿错份的二进制冒充。 */
   if (variant >= pso->variant_count) {
      d3d12_log_once("d3d12_pipeline_gfx_get_stage_shader_variant",
                     "stage variant out of range",
                     "graphics pipeline state %p: variant %u of stage %u asked "
                     "for but the pipeline state holds %u variant(s); no stage "
                     "object is returned",
                     (void *)pso, variant, stage, pso->variant_count);
      return NULL;
   }
   switch (stage) {
   case D3D12_GFX_SHADER_VERTEX:
      return pso->variant[variant].vertex;
   case D3D12_GFX_SHADER_TASK:
      return pso->variant[variant].task;
   case D3D12_GFX_SHADER_MESH:
      return pso->variant[variant].mesh;
   case D3D12_GFX_SHADER_HULL:
      return pso->variant[variant].hull;
   case D3D12_GFX_SHADER_DOMAIN:
      return pso->variant[variant].domain;
   case D3D12_GFX_SHADER_GEOMETRY:
      return pso->variant[variant].geometry;
   case D3D12_GFX_SHADER_PIXEL:
      return pso->variant[variant].fragment;
   default:
      return NULL;
   }
}

void *
d3d12_pipeline_gfx_get_stage_shader(const void *memory, unsigned stage)
{
   return d3d12_pipeline_gfx_get_stage_shader_variant(memory, 0, stage);
}

bool
d3d12_pipeline_gfx_get_vertex_pair_record(const void *memory,
                                          struct d3d12_cache_pair_record *out)
{
   const struct d3d12_pipeline_gfx *pso = memory;

   if (pso == NULL || out == NULL || pso->magic != D3D12_PIPELINE_GFX_MAGIC ||
       pso->variant[0].vertex == NULL)
      return false;
   return pipeline_gfx_vertex_pair_record(
      pso->device, (void *)pso, pso->variant[0].vertex,
      pso->variant[0].fragment, "when the vertex pairing record is read",
      out);
}

bool
d3d12_pipeline_gfx_has_pixel(const void *memory)
{
   const struct d3d12_pipeline_gfx *pso = memory;

   if (pso == NULL || pso->magic != D3D12_PIPELINE_GFX_MAGIC)
      return false;
   return pso->info.has_pixel;
}

bool
d3d12_pipeline_gfx_has_mesh(const void *memory)
{
   const struct d3d12_pipeline_gfx *pso = memory;

   if (pso == NULL || pso->magic != D3D12_PIPELINE_GFX_MAGIC)
      return false;
   return pso->info.has_mesh;
}

bool
d3d12_pipeline_gfx_stream_output(
   const void *memory, struct d3d12_pipeline_gfx_stream_output *out)
{
   const struct d3d12_pipeline_gfx *pso = memory;

   if (pso == NULL || out == NULL || pso->magic != D3D12_PIPELINE_GFX_MAGIC)
      return false;
   out->stage = pso->info.stream_output_stage;
   out->item_count = pso->info.stream_output_items;
   memcpy(out->strides, pso->info.stream_output_strides,
          sizeof(out->strides));
   return pso->info.stream_output_items != 0;
}