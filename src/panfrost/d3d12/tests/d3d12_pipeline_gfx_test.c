/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 图形管线状态的组装（meson test，套件 d3d12，名称按被测模块的文档号；框架约定
 * 见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码：d3d12_pipeline.c、d3d12_pipeline_gfx.c 与 d3d12_pipeline_area.c（静态库
 * d3d12umd_fe）。用例：
 *   1. 分路：只有顶点着色器时两个入口走图形路径（私有大小取图形对象），只有计算
 *      着色器时仍走计算路径；三个入口的类型与 DDI 原型一致。
 *   2. 开发板实测的内部图形管线：只有顶点着色器（vs_6_0、没有输入、一个
 *      SV_Position 输出）、三种 D3D12 缺省状态、SampleMask=0、点拓扑、没有渲染目标
 *      与深度、SampleDesc=1/0、NodeMask=1、没有输入布局。核对建成、建成行、摘要、
 *      存活计数与后端收到的状态子集。
 *   3. 顶点加常量颜色像素、一个 R8G8B8A8_UNORM 渲染目标、两个元素的输入布局
 *      （POSITION R32G32B32_FLOAT 与 TEXCOORD R32G32_FLOAT）、三角形拓扑。核对
 *      两段、渲染目标、顶点输入的三组数组与建成行。
 *   3c. 缺元素的用户输入挂零绑定：顶点着色器两项用户输入而布局只提供第一项，
 *      寄存器 1 挂到零绑定（最小的空槽 1），属性偏移 0、绑定步长 0，建成行的
 *      顶点输入一段写出 zero-binding=1；两用例（第 2、3 条）没有缺元素的输入，
 *      建成行写出 zero-binding=none。
 *   4. 两段编译失败：内存不足回 E_OUTOFMEMORY，其余回 E_FAIL；恢复之后同一份参数
 *      建成。
 *   5. 拒绝项：几何着色器与视图实例化回 E_NOTIMPL；补片拓扑而没有细分、几何段
 *      与流输出回 E_INVALIDARG（补丁没有去处）；
 *      外壳与域句柄不是建成的对象时按对象校验回 E_INVALIDARG；带 CBV 的像素着色器在根签名没有覆盖时按映射失败回
 *      E_INVALIDARG；渲染目标与深度格式不在格式表内、NumRenderTargets 越过 8、
 *      IBStripCutValue 越界、NodeMask=2、Flags 有未知位、输入布局与三种状态对象
 *      不是建成的对象、着色器与管线状态的根签名不同、计算与顶点着色器都给、都
 *      不给回 E_INVALIDARG；采样数 2（假后端的格式能力不报）与 3 回 E_NOTIMPL。
 *      逐项核对回码与原因串。顶层与四种状态对象的库引用不拒绝：
 *      指向建成的空库里的不存在下标，写一行原因后仍然建管线并建成。
 *   5c. 光栅化：两种 DepthClipEnable 下深度钳制都为真；线光栅化结构按拓扑与
 *      填充模式挂（线框三角形与线挂，实心三角形与点不挂）；平滑线建成。
 *   5d. 内部设备的图形能力：线框缺 fillModeNonSolid、逻辑运算缺 logicOp、两个
 *      不同的附件缺 independentBlend 时回 E_NOTIMPL。
 *   5e. 顶点输入到 32 个槽：32 个元素、槽 31 翻译成功；槽 32 被合法性规则拒绝
 *      并写出槽号与上限；槽 30、31 的两元素布局整条管线建成。
 *   5j. 顶点输入的格式能力与建管线一致：微软允许表里的 47 个格式各建一份单元素
 *      管线状态（假后端的缓冲特性含 VERTEX_BUFFER 时建成），表外的 29 回
 *      E_NOTIMPL 且有一行原因，没有元素字节数的 68、70 先按元素字节数回
 *      E_INVALIDARG 且有一行原因；缓冲特性不含 VERTEX_BUFFER 时 47 个都回
 *      E_NOTIMPL；经 d3d12_format_check_support 回答的 VERTEX_BUFFER 位与建成
 *      与否逐个相同。
 *   5f. 几何段：顶点、几何与像素三段建成，后端一次编译收到三段码流，对象记几何
 *      句柄与几何键，销毁时三段一起交回；图形能力不报 geometryShader 时回
 *      E_NOTIMPL 并写原因，只有外壳（细分阶段不成对）回 E_INVALIDARG；只有两段
 *      的管线状态保持不变（建成行写 gs=none hs=none ds=none，后端不收几何段）。
 *   5h. 外壳与域（D12-GTS-TESS）：顶点、外壳、域与像素四段建成（细分语料的
 *      patch_consts 一对），后端一次编译收四段码流与补片拓扑类型，对象记细分两
 *      位、外壳段读出的四个属性与两段的版本、哈希、键条数，销毁时四段一起交回；
 *      加几何段五段建成；建成行写 hs=、ds= 与 tess=；不查、不存缓存与管线库，
 *      同一原因只写一行；拒绝项：不成对、拓扑类型不是补片、图形能力不报
 *      tessellationShader、域不同、控制点数不同、点模式配几何三角输入。
 *   5g. 视口号按图形能力判定：几何段输出 SV_ViewportArrayIndex 在缺省能力下建成，
 *      multi_viewport 置假时回 E_NOTIMPL、同一拒绝只写一行；顶点段直接写视口号、
 *      没有几何段时在缺省能力下建成，shaderOutputViewportIndex 置假时回
 *      E_NOTIMPL。
 *   5i. 摘要的 writes_layer（最后一个光栅前阶段输出 SV_RenderTargetArrayIndex）：
 *      开发板实测的顶点输出签名（只有 SV_Position）为假；顶点段写层号、没有几
 *      何段为真；只写视口号的顶点段为假；几何段是最后一段、只写视口号为假。
 *   5b. 空附件、深度格式与多重采样（按 vkd3d-proton 不拒绝的输入）：UNKNOWN 与
 *      不能作附件的渲染目标格式当空附件，没有像素着色器时全部当空附件；
 *      R8G8B8A8_TYPELESS、B8G8R8X8_UNORM、R24G8_TYPELESS 在校验与编译两处取值
 *      相同；不能作深度模板目标的深度格式按没有深度附件；4 采样配三种 Quality。
 *   6. 计算管线状态经同一个入口仍建成，摘要与建成行与计算路径的用例同口径。
 *   7. 销毁：两段成对交回后端（没有像素着色器时片元段为空），存活管线状态数减一，
 *      再拆一次只写原因；着色器对象先于管线状态拆掉。
 *   8. DXBC 的两段建成管线（tests/dxbc 语料的 DDI 形式）：同形的一对（顶点只
 *      输出 SV_Position、像素输出常量颜色）、输出两个插值量的顶点加只读其中
 *      一项的像素、SM 5.1 的 DXBC 顶点加 DXIL 像素、写 SV_Depth 的 DXBC 像素。
 *      建成行按段写出各自的程序版本，DXBC 的段另写 bytecode=DXBC；位置号表的
 *      条数与 DXIL 的同形管线相同。
 *   9. 带 CBV 的像素着色器建成管线（原拒绝项改期望）：根签名带一个根 CBV
 *      b0（覆盖 gfx_ps_cbv 读的寄存器），两段着色器用同一个根签名建出，管线
 *      状态建成；推常量含根描述符的 2 个双字，后端收到的推常量字节数是 8。
 *   10. 像素段的五项摘要与两个输出选项：写深度而管线没有深度格式时照建；写
 *      覆盖、按采样执行各建一次并核对摘要与建成行；双源混合建成且像素键摘要
 *      与非双源不同；写模板参考值而 1004 报假时回 E_NOTIMPL、两段成对交回，
 *      报真时建成。
 *   11. 写内存的两个阶段：顶点段写内存而设备启用 vertexPipelineStoresAndAtomics
 *      时建成，摘要三项与建成行各一位；像素段写内存不因这一项拒绝；顶点段写
 *      内存而设备不报这一项时回 E_NOTIMPL、两段成对交回。
 *   12. 系统值检查：像素输入的 DDI 条目是 SV_RenderTargetArrayIndex、内部设备不报
 *      geometryShader 时回 E_NOTIMPL，写出条目、能力名与字段取值、不编译；四项能力
 *      都为真时建成。换成像素输入的 SV_ClipDistance 时建成。
 *   13. 强制采样数与无附件采样数：没有附件的管线按设备的无附件采样数上限判（Count
 *      取 16 与 8 都建成，光栅化采样数取这一组里的值，假后端的格式能力只报 1 与 4）；
 *      有附件时计划把强制采样数交给后端（取值 4 配单采样渲染目标时交出 4、加宽，
 *      像素段的缓存键偏移 35 的加宽位置一）；与深度测试、多重采样目标同用的规范
 *      未定义组合照建、原因只写一行；取值 2 按 0 且不再写 fsc 原因。
 *   14. 深度范围测试（D12-ADV）：没有像素着色器、DSV 是 D32 时后端收到打开的一位、
 *      深度写一位与格式号，补一份空片元着色器，摘要按有像素段建成、绘制时绑它，
 *      像素段没有可换用的缓存键；DSVFormat 为 UNKNOWN 时三项为假与 0、不补片元段；
 *      像素着色器带 [earlydepthstencil] 而深度写打开时摘要去掉提前深度测试并写一行
 *      原因；像素键的摘要随深度范围测试变化，顶点键不变。
 *
 * 输入说明：第 2 条按开发板实测的内部图形管线取参数（`RK_D3D12_LEVEL=11_0` 建设备
 * 时的 `pfnCalcPrivatePipelineStateSize` 与 `pfnCreatePipelineState`：hComputeShader
 * 为 NULL、hVertexShader 非空、其余阶段句柄为 NULL、SampleMask=0x00000000、
 * IBStripCutValue=0、PrimitiveTopologyType=1（点）、NumRenderTargets=0、
 * RTVFormats 全 0、DSVFormat=0、SampleDesc=1/0、NodeMask=0x1、
 * LibraryReference.hLibrary=NULL、ViewInstanceCount=0、Flags=0x0），顶点着色器
 * 用同形语料 `gfx_vs_position`（dxc 编出的同形程序，程序头 vs_6_0），三种状态取
 * D3D12 的缺省描述（CD3DX12_*_DESC(D3D12_DEFAULT) 的取值）。元素表的格式与语义
 * 按 SDK 头构造（开发板上内部图形管线的 hElementLayout 为空）；两元素布局的取值
 * 与开发板实测 draw_tri 一次调用的元素表相同（InputSlot=0、AlignedByteOffset=
 * 0/12、Format=6/16、InputSlotClass=0、InstanceDataStepRate=0、InputRegister=
 * 0/1，开发板实测）。
 *
 * 设备经假后端建出（PC 上没有本驱动的适配器），两段编译结果由假后端交回：顶点段
 * 2048 字节、片元段 1024 字节、共享内存各 0、顶点段不写点大小。翻译、阶段链接与
 * 顶点输入翻译走真的实现。日志走输出钩子（d3d12_log_set_sink），不写日志文件。
 * 文档：D12-PSO-GPSO
 */

#include "d3d12_ddi_areas.h"
#include "d3d12_arch.h"
#include "d3d12_cache_rules.h"
#include "d3d12_caps.h"
#include "d3d12_device.h"
#include "d3d12_dxbc_corpus.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_dxil_program.h"
#include "d3d12_element_layout.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_format_support.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_pipeline_gfx.h"
#include "d3d12_pipeline_library.h"
#include "d3d12_root_signature.h"
#include "d3d12_shader.h"
#include "d3d12_state_objects.h"

#include <stddef.h>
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

/* 着色器对象交来的程序哈希：运行时总会给 16 字节，这里用一组固定值，建成行按它
 * 写出。 */
static const unsigned char shader_hash[16] = {
   0xd4, 0xd9, 0x71, 0xd3, 0x37, 0x63, 0xaf, 0x7a,
   0x23, 0x54, 0xfa, 0x0e, 0x16, 0x14, 0xdc, 0x04,
};

/* ---- 日志收集器 ------------------------------------------------------------ */

static char sink_buf[256 * 1024];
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
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

/* 日志里出现 sub 的次数：用于核对同一条拒绝只写一次。 */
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

static void
reset_log(void)
{
   d3d12_log_reset_for_test();
   sink_reset();
}

/* ---- 设备、根签名与私有内存 ------------------------------------------------ */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;

static union {
   unsigned char bytes[4096];
   long long ll;
} rs_mem, rs_mem2, rs_mem_cbv, rs_mem_uav, rs_mem_so;

/* 管线状态的私有内存：图形对象的两份变体键不进对象，摘要约 2 KiB。 */
static _Alignas(16) unsigned char pso_mem[16384];

/* 着色器对象与三种状态对象、输入布局的私有内存。 */
static _Alignas(8) unsigned char shader_vs[8192];
static _Alignas(8) unsigned char shader_geometry[8192];
static _Alignas(8) unsigned char shader_ps[8192];
static _Alignas(16) unsigned char blend_mem[1024];
static _Alignas(16) unsigned char depth_stencil_mem[1024];
static _Alignas(16) unsigned char depth_off_mem[1024];
static _Alignas(16) unsigned char rasterizer_mem[1024];
static _Alignas(16) unsigned char layout_mem[4096];
static _Alignas(16) unsigned char layout_mem_bad[4096];
static _Alignas(8) unsigned char shader_extra[8192];
static _Alignas(8) unsigned char shader_cs[8192];
/* 流输出用例的带声明对象：顶点段两份（RasterizedStream 取 0 与"没有流送光栅化"）、
 * 几何段一份、域段一份。 */
/* 网格用例的网格、放大与像素着色器对象。 */
static _Alignas(8) unsigned char shader_mesh[8192];
static _Alignas(8) unsigned char shader_mesh2[8192];
static _Alignas(8) unsigned char shader_amp[8192];
static _Alignas(8) unsigned char shader_ps_mesh[8192];

static _Alignas(8) unsigned char shader_so[8192];
static _Alignas(8) unsigned char shader_so2[8192];
static _Alignas(8) unsigned char shader_so_gs[8192];
static _Alignas(8) unsigned char shader_so_ds[8192];
static _Alignas(16) unsigned char blend_dual_mem[1024];
/* 细分用例的外壳与域着色器对象（主对、四边形外壳、三角域段、32 控制点外壳、
 * 四边形域段、点输出外壳、点输出域段各一块）。 */
static _Alignas(8) unsigned char shader_hull[8192];
static _Alignas(8) unsigned char shader_domain[8192];
static _Alignas(8) unsigned char shader_hull_quad[8192];
static _Alignas(8) unsigned char shader_domain_tri[8192];
static _Alignas(8) unsigned char shader_hull_cp32[8192];
static _Alignas(8) unsigned char shader_domain_quad[8192];
static _Alignas(8) unsigned char shader_hull_pow2[8192];
static _Alignas(8) unsigned char shader_domain_pow2[8192];

/* 开发板实测的内部顶点着色器的签名：没有输入，一个 SV_Position 输出（系统值 1、
 * 寄存器 0、掩码 0xf）。两元素布局的输入签名是两个用户语义（寄存器 0 与 1）。 */
static D3D12DDIARG_SIGNATURE_ENTRY_0012 board_vs_out[1];
static D3D12DDIARG_SIGNATURE_ENTRY_0012 pos_in[2];

static D3D12DDI_HDEVICE
device_handle(void)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = &dev_mem;
   return h;
}

static unsigned
live_shaders(void)
{
   struct d3d12_device_live_counts counts;

   d3d12_device_live_objects(&dev_mem, &counts);
   return counts.shaders;
}

static unsigned
live_pipeline_states(void)
{
   struct d3d12_device_live_counts counts;

   d3d12_device_live_objects(&dev_mem, &counts);
   return counts.pipeline_states;
}

static void
create_device(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter;

   memset(&dev_mem, 0, sizeof(dev_mem));
   d3d12_fake_rt_init(&rt);
   d3d12_fake_backend_install();
   memset(&args, 0, sizeof(args));
   /* 运行时句柄借放 rt 自己：核心层回调经它取回模拟的运行时（d3d12_fake_rt.c）。 */
   args.hRTDevice.handle = &rt;
   args.Interface = 0xC0050; /* 开发板实测 */
   args.Version = 0x6E0000;  /* 开发板实测 */
   args.pKTCallbacks = &rt.kt_cbs;
   args.hDrvDevice.pDrvPrivate = &dev_mem;
   args.p12UMCallbacks_0062 = &rt.um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   memset(&hAdapter, 0, sizeof(hAdapter));
   hAdapter.pDrvPrivate = (void *)0x55667788;
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
}

/* 一个空根签名（1.2 版、0 个参数、0 个静态采样器、Flags=0、NodeMask=1），建在
 * 调用方给的私有内存上；返回建成的根签名句柄，内存由调用方持有。 */
static D3D12DDI_HROOTSIGNATURE
create_root_signature(unsigned char *memory)
{
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDI_HROOTSIGNATURE hRootSignature;
   SIZE_T size;

   memset(&desc, 0, sizeof(desc));
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &desc;
   args.NodeMask = 1;
   size = d3d12_root_signature_calc_private_size(device_handle(), &args);
   CHECK(size > 0 && size <= 4096);
   memset(memory, 0, 4096);
   memset(&hRootSignature, 0, sizeof(hRootSignature));
   hRootSignature.pDrvPrivate = memory;
   CHECK(d3d12_root_signature_create(device_handle(), &args, hRootSignature) ==
         S_OK);
   return hRootSignature;
}

/* 一张 UAV 表（u0、space0、1 个描述符、可见性 ALL）的 1.2 版根签名，建在
 * rs_mem_uav 上：写内存的像素着色器读写的 u0 由它覆盖。没有静态采样器，建立时
 * 不碰后端表的集合入口。 */
static D3D12DDI_HROOTSIGNATURE
create_root_signature_uav(void)
{
   D3D12DDI_DESCRIPTOR_RANGE_0013 range;
   D3D12DDI_ROOT_PARAMETER_0013 param;
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   D3D12DDI_HROOTSIGNATURE hRootSignature;
   SIZE_T size;

   memset(&range, 0, sizeof(range));
   range.RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV;
   range.NumDescriptors = 1;
   range.BaseShaderRegister = 0;
   range.RegisterSpace = 0;
   range.Flags = D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_NONE;
   range.OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   memset(&param, 0, sizeof(param));
   param.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   param.ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param.DescriptorTable.NumDescriptorRanges = 1;
   param.DescriptorTable.pDescriptorRanges = &range;
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 1;
   desc.pRootParameters = &param;
   desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &desc;
   args.NodeMask = 1;
   size = d3d12_root_signature_calc_private_size(device_handle(), &args);
   CHECK(size > 0 && size <= sizeof(rs_mem_uav.bytes));
   memset(rs_mem_uav.bytes, 0, sizeof(rs_mem_uav.bytes));
   memset(&hRootSignature, 0, sizeof(hRootSignature));
   hRootSignature.pDrvPrivate = rs_mem_uav.bytes;
   CHECK(d3d12_root_signature_create(device_handle(), &args, hRootSignature) ==
         S_OK);
   return hRootSignature;
}

/* 签名条目。 */
static void
signature_entry(D3D12DDIARG_SIGNATURE_ENTRY_0012 *entry, unsigned system_value,
                unsigned reg, unsigned mask)
{
   memset(entry, 0, sizeof(*entry));
   entry->SystemValue = (D3D10_SB_NAME)system_value;
   entry->Register = reg;
   entry->Mask = (BYTE)mask;
   entry->RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   entry->MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
}

/* 建一个顶点或像素着色器对象：kind 是程序头的种类（1 顶点、0 像素）。签名两组
 * 由调用方给，可以为空。对象自己复制签名条目，因此两组数组可以是栈上的。 */
static int
create_shader(unsigned kind, const struct d3d12_dxil_corpus_entry *entry,
              unsigned char *memory, D3D12DDI_HROOTSIGNATURE hRootSignature,
              D3D12DDIARG_SIGNATURE_ENTRY_0012 *inputs, unsigned input_count,
              D3D12DDIARG_SIGNATURE_ENTRY_0012 *outputs, unsigned output_count,
              D3D12DDI_HSHADER *out)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDI_HSHADER hShader;
   SIZE_T size;
   int errors_before = d3d12_fake_rt_error_count(&rt);

   memset(&sig, 0, sizeof(sig));
   sig.pInputSignature = inputs;
   sig.NumInputSignatureEntries = input_count;
   sig.pOutputSignature = outputs;
   sig.NumOutputSignatureEntries = output_count;

   memset(&args, 0, sizeof(args));
   args.hRootSignature = hRootSignature;
   args.pShaderCode = (const UINT *)entry->code;
   args.IOSignatures.Standard = &sig;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.LibraryReference.PipelineIndex = 0;
   memcpy(args.ShaderCodeHash.Hash, shader_hash, sizeof(shader_hash));

   size = d3d12_shader_calc_private_size(device_handle(), &args);
   if (size == 0 || size > 8192)
      return 0;
   memset(memory, 0, 8192);
   memset(&hShader, 0, sizeof(hShader));
   hShader.pDrvPrivate = memory;
   if (kind == D3D12_DXIL_SHADER_VERTEX)
      d3d12_shader_create_vertex(device_handle(), &args, hShader);
   else if (kind == D3D12_DXIL_SHADER_PIXEL)
      d3d12_shader_create_pixel(device_handle(), &args, hShader);
   else if (kind == D3D12_DXIL_SHADER_GEOMETRY)
      d3d12_shader_create_geometry(device_handle(), &args, hShader);
   else if (kind == D3D12_DXIL_SHADER_AMPLIFICATION)
      d3d12_shader_create_amplification(device_handle(), &args, hShader);
   else
      d3d12_shader_create_compute(device_handle(), &args, hShader);
   if (out != NULL)
      *out = hShader;
   return d3d12_fake_rt_error_count(&rt) == errors_before;
}

/* 建一个外壳（kind 3）或域（kind 4）着色器对象：签名三组由调用方给（输入、
 * 输出与补丁常量，DDI 的 IOSignatures.Tessellation），对象自己复制条目，因此
 * 三组数组可以是栈上的。其余与 create_shader 相同。 */
static int
create_tess_shader(unsigned kind, const struct d3d12_dxil_corpus_entry *entry,
                   unsigned char *memory, D3D12DDI_HROOTSIGNATURE hRootSignature,
                   D3D12DDIARG_SIGNATURE_ENTRY_0012 *inputs, unsigned input_count,
                   D3D12DDIARG_SIGNATURE_ENTRY_0012 *outputs,
                   unsigned output_count,
                   D3D12DDIARG_SIGNATURE_ENTRY_0012 *patch, unsigned patch_count,
                   D3D12DDI_HSHADER *out)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDIARG_TESSELLATION_IO_SIGNATURES tess;
   D3D12DDI_HSHADER hShader;
   SIZE_T size;
   int errors_before = d3d12_fake_rt_error_count(&rt);

   memset(&tess, 0, sizeof(tess));
   tess.pInputSignature = inputs;
   tess.NumInputSignatureEntries = input_count;
   tess.pOutputSignature = outputs;
   tess.NumOutputSignatureEntries = output_count;
   tess.pPatchConstantSignature = patch;
   tess.NumPatchConstantSignatureEntries = patch_count;

   memset(&args, 0, sizeof(args));
   args.hRootSignature = hRootSignature;
   args.pShaderCode = (const UINT *)entry->code;
   args.IOSignatures.Tessellation = &tess;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.LibraryReference.PipelineIndex = 0;
   memcpy(args.ShaderCodeHash.Hash, shader_hash, sizeof(shader_hash));

   size = d3d12_shader_calc_private_tessellation_size(device_handle(), &args);
   if (size == 0 || size > 8192)
      return 0;
   memset(memory, 0, 8192);
   memset(&hShader, 0, sizeof(hShader));
   hShader.pDrvPrivate = memory;
   if (kind == D3D12_DXIL_SHADER_HULL)
      d3d12_shader_create_hull(device_handle(), &args, hShader);
   else
      d3d12_shader_create_domain(device_handle(), &args, hShader);
   if (out != NULL)
      *out = hShader;
   return d3d12_fake_rt_error_count(&rt) == errors_before;
}

/* 建一个网格（kind 13）着色器对象：签名取 DDI 的 IOSignatures.Mesh，顶点输出组
 * 与图元输出组由调用方给（对象自己复制条目，数组可以是栈上的）。大小走
 * pfnCalcPrivateMeshShaderSize（两组行数之和不超过 32）。 */
static int
create_mesh_shader(const struct d3d12_dxil_corpus_entry *entry,
                   unsigned char *memory, D3D12DDI_HROOTSIGNATURE hRootSignature,
                   D3D12DDIARG_SIGNATURE_ENTRY_0012 *vertex_outputs,
                   unsigned vertex_output_count,
                   D3D12DDIARG_SIGNATURE_ENTRY_0012 *primitive_outputs,
                   unsigned primitive_output_count, D3D12DDI_HSHADER *out)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDIARG_MESH_IO_SIGNATURES sig;
   D3D12DDI_HSHADER hShader;
   SIZE_T size;
   int errors_before = d3d12_fake_rt_error_count(&rt);

   memset(&sig, 0, sizeof(sig));
   sig.pVertexOutputSignature = vertex_outputs;
   sig.NumVertexOutputSignatureEntries = vertex_output_count;
   sig.pPrimitiveOutputSignature = primitive_outputs;
   sig.NumPrimitiveOutputSignatureEntries = primitive_output_count;

   memset(&args, 0, sizeof(args));
   args.hRootSignature = hRootSignature;
   args.pShaderCode = (const UINT *)entry->code;
   args.IOSignatures.Mesh = &sig;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.LibraryReference.PipelineIndex = 0;
   memcpy(args.ShaderCodeHash.Hash, shader_hash, sizeof(shader_hash));

   size = d3d12_shader_calc_private_mesh_size(device_handle(), &args);
   if (size == 0 || size > 8192)
      return 0;
   memset(memory, 0, 8192);
   memset(&hShader, 0, sizeof(hShader));
   hShader.pDrvPrivate = memory;
   d3d12_shader_create_mesh(device_handle(), &args, hShader);
   if (out != NULL)
      *out = hShader;
   return d3d12_fake_rt_error_count(&rt) == errors_before;
}

/* ---- 三种 D3D12 缺省状态（CD3DX12_*_DESC(D3D12_DEFAULT) 的取值） ----------- */

static D3D12DDI_BLEND_DESC_0010
default_blend_desc(void)
{
   D3D12DDI_BLEND_DESC_0010 desc;
   unsigned i;

   memset(&desc, 0, sizeof(desc));
   for (i = 0; i < D3D12DDI_SIMULTANEOUS_RENDER_TARGET_COUNT; i++) {
      desc.RenderTarget[i].SrcBlend = 2;
      desc.RenderTarget[i].DestBlend = 1;
      desc.RenderTarget[i].BlendOp = 1;
      desc.RenderTarget[i].SrcBlendAlpha = 2;
      desc.RenderTarget[i].DestBlendAlpha = 1;
      desc.RenderTarget[i].BlendOpAlpha = 1;
      desc.RenderTarget[i].LogicOp = 4;
      desc.RenderTarget[i].RenderTargetWriteMask = 0xf;
   }
   return desc;
}

static D3D12DDI_DEPTH_STENCIL_DESC_0095
default_depth_stencil_desc(void)
{
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc;

   memset(&desc, 0, sizeof(desc));
   desc.DepthEnable = 1;
   desc.DepthWriteMask = 1;
   desc.DepthFunc = 2;
   desc.FrontFaceStencilReadMask = 0xff;
   desc.FrontFaceStencilWriteMask = 0xff;
   desc.FrontFace.StencilFailOp = 1;
   desc.FrontFace.StencilDepthFailOp = 1;
   desc.FrontFace.StencilPassOp = 1;
   desc.FrontFace.StencilFunc = 8;
   desc.BackFace.StencilFailOp = 1;
   desc.BackFace.StencilDepthFailOp = 1;
   desc.BackFace.StencilPassOp = 1;
   desc.BackFace.StencilFunc = 8;
   desc.BackFaceStencilReadMask = 0xff;
   desc.BackFaceStencilWriteMask = 0xff;
   return desc;
}

static D3D12DDI_RASTERIZER_DESC_0102
default_rasterizer_desc(void)
{
   D3D12DDI_RASTERIZER_DESC_0102 desc;

   memset(&desc, 0, sizeof(desc));
   desc.FillMode = 3;
   desc.CullMode = 3;
   desc.DepthClipEnable = 1;
   desc.LineRasterizationMode = 0;
   return desc;
}

/* 三种状态对象建在固定的私有内存上。 */
static D3D12DDI_HBLENDSTATE
create_blend_state(void)
{
   D3D12DDI_BLEND_DESC_0010 desc = default_blend_desc();
   D3D12DDI_HBLENDSTATE h;

   memset(blend_mem, 0, sizeof(blend_mem));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = blend_mem;
   CHECK(d3d12_blend_state_calc_private_size(device_handle(), &desc) > 0);
   d3d12_blend_state_create(device_handle(), &desc, h);
   return h;
}

/* 目标 0 用双源混合因子的混合状态：BlendEnable、SrcBlend 取 SRC1_COLOR，与
 * 「三个输出选项」里"双源混合"的识别条件一致。私有内存单独一份，不动 h_blend。 */
static D3D12DDI_HBLENDSTATE
create_dual_source_blend_state(void)
{
   D3D12DDI_BLEND_DESC_0010 desc = default_blend_desc();
   D3D12DDI_HBLENDSTATE h;

   desc.RenderTarget[0].BlendEnable = 1;
   desc.RenderTarget[0].SrcBlend = D3D12DDI_BLEND_SRC1_COLOR;
   memset(blend_dual_mem, 0, sizeof(blend_dual_mem));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = blend_dual_mem;
   CHECK(d3d12_blend_state_calc_private_size(device_handle(), &desc) > 0);
   d3d12_blend_state_create(device_handle(), &desc, h);
   return h;
}

static D3D12DDI_HDEPTHSTENCILSTATE
create_depth_stencil_state(void)
{
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc = default_depth_stencil_desc();
   D3D12DDI_HDEPTHSTENCILSTATE h;

   memset(depth_stencil_mem, 0, sizeof(depth_stencil_mem));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = depth_stencil_mem;
   CHECK(d3d12_depth_stencil_state_calc_private_size(device_handle(), &desc) >
         0);
   d3d12_depth_stencil_state_create(device_handle(), &desc, h);
   return h;
}

static D3D12DDI_HRASTERIZERSTATE
create_rasterizer_state(void)
{
   D3D12DDI_RASTERIZER_DESC_0102 desc = default_rasterizer_desc();
   D3D12DDI_HRASTERIZERSTATE h;

   memset(rasterizer_mem, 0, sizeof(rasterizer_mem));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = rasterizer_mem;
   CHECK(d3d12_rasterizer_state_calc_private_size(device_handle(), &desc) > 0);
   d3d12_rasterizer_state_create(device_handle(), &desc, h);
   return h;
}

/* 两个元素的输入布局：POSITION R32G32B32_FLOAT 在槽 0 偏移 0，寄存器 0；
 * TEXCOORD R32G32_FLOAT 在槽 0 偏移 12，寄存器 1。 */
static D3D12DDIARG_INPUT_ELEMENT_DESC two_elements[2];

static D3D12DDI_HELEMENTLAYOUT
create_element_layout(void)
{
   D3D12DDIARG_CREATEELEMENTLAYOUT_0010 args;
   D3D12DDI_HELEMENTLAYOUT h;

   memset(two_elements, 0, sizeof(two_elements));
   two_elements[0].InputSlot = 0;
   two_elements[0].AlignedByteOffset = 0;
   two_elements[0].Format = DXGI_FORMAT_R32G32B32_FLOAT;
   two_elements[0].InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   two_elements[0].InstanceDataStepRate = 0;
   two_elements[0].InputRegister = 0;
   two_elements[1].InputSlot = 0;
   two_elements[1].AlignedByteOffset = 12;
   two_elements[1].Format = DXGI_FORMAT_R32G32_FLOAT;
   two_elements[1].InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   two_elements[1].InstanceDataStepRate = 0;
   two_elements[1].InputRegister = 1;

   memset(&args, 0, sizeof(args));
   args.pVertexElements = two_elements;
   args.NumElements = 2;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   memset(layout_mem, 0, sizeof(layout_mem));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = layout_mem;
   CHECK(d3d12_element_layout_calc_private_size(device_handle(), &args) > 0);
   d3d12_element_layout_create(device_handle(), &args, h);
   return h;
}

/* ---- 每个用例的公共部分 ---------------------------------------------------- */

static D3D12DDI_HROOTSIGNATURE h_rs;
static D3D12DDI_HBLENDSTATE h_blend;
static D3D12DDI_HDEPTHSTENCILSTATE h_ds;
static D3D12DDI_HRASTERIZERSTATE h_raster;
static D3D12DDI_HELEMENTLAYOUT h_layout;

static void
setup(void)
{
   d3d12_log_reset_for_test();
   d3d12_log_set_sink(sink_collect, NULL);
   sink_reset();
   memset(shader_vs, 0xcd, sizeof(shader_vs));
   memset(shader_ps, 0xcd, sizeof(shader_ps));
   memset(pso_mem, 0xcd, sizeof(pso_mem));
   memset(layout_mem_bad, 0xcd, sizeof(layout_mem_bad));
   memset(rs_mem2.bytes, 0, sizeof(rs_mem2.bytes));
   /* 开发板实测的顶点输出签名：一个 SV_Position，系统值 1、寄存器 0、掩码 0xf。 */
   memset(board_vs_out, 0, sizeof(board_vs_out));
   signature_entry(&board_vs_out[0], 1, 0, 0xf);
   /* 两元素布局的输入签名：两个用户语义（系统值 0），寄存器 0 掩码 0x7、寄存器 1
    * 掩码 0x3。 */
   memset(pos_in, 0, sizeof(pos_in));
   signature_entry(&pos_in[0], 0, 0, 0x7);
   signature_entry(&pos_in[1], 0, 1, 0x3);

   create_device();
   /* 假后端的格式特性位：把渲染目标与深度模板两位置真，格式校验走成功路径。
    * 拒绝格式的用例单独把这两项清掉。 */
   d3d12_fake_backend_set_format_features(
      D3D12_FAKE_BACKEND_FORMAT_OPTIMAL |
         D3D12_FORMAT_FEATURE_COLOR_ATTACHMENT |
         D3D12_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT,
      D3D12_FAKE_BACKEND_FORMAT_LINEAR, D3D12_FAKE_BACKEND_FORMAT_BUFFER,
      D3D12_FAKE_BACKEND_FORMAT_SAMPLES);
   h_rs = create_root_signature(rs_mem.bytes);
   h_blend = create_blend_state();
   h_ds = create_depth_stencil_state();
   h_raster = create_rasterizer_state();
   h_layout = create_element_layout();
   sink_reset();
}

static void
teardown(void)
{
   char want[256];

   CHECK(live_pipeline_states() == 0);
   CHECK(live_shaders() == 0);
   d3d12_element_layout_destroy(device_handle(), h_layout);
   d3d12_depth_stencil_state_destroy(device_handle(), h_ds);
   d3d12_rasterizer_state_destroy(device_handle(), h_raster);
   d3d12_blend_state_destroy(device_handle(), h_blend);
   d3d12_root_signature_destroy(device_handle(), h_rs);
   sink_reset();
   d3d12_device_destroy(device_handle());
   CHECK(d3d12_device_live_count() == 0);
   snprintf(want, sizeof(want),
            "unreleased after teardown: allocations=0, contexts=0, sync "
            "objects=0, shaders=0, pipeline states=0");
   CHECK(sink_contains(want));
}

/* 建一套图形管线状态的参数：所有字段按 D3D12 的缺省与调用方给的句柄填。 */
static D3D12DDIARG_CREATE_PIPELINE_STATE_0099
gfx_args(D3D12DDI_HSHADER hVertexShader, D3D12DDI_HSHADER hPixelShader)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;

   memset(&args, 0, sizeof(args));
   args.hVertexShader = hVertexShader;
   args.hPixelShader = hPixelShader;
   args.hRootSignature = h_rs;
   args.hBlendState = h_blend;
   args.SampleMask = 0;
   args.hRasterizerState = h_raster;
   args.hDepthStencilState = h_ds;
   args.hElementLayout.pDrvPrivate = NULL;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT;
   args.NumRenderTargets = 0;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.SampleDesc.Quality = 0;
   args.NodeMask = 0x1;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.ViewInstancingDesc.ViewInstanceCount = 0;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   return args;
}

static D3D12DDI_HPIPELINESTATE
pipeline_handle(void)
{
   D3D12DDI_HPIPELINESTATE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = pso_mem;
   return h;
}

static D3D12DDI_HRTPIPELINESTATE
rt_pipeline_handle(void)
{
   D3D12DDI_HRTPIPELINESTATE h;

   memset(&h, 0, sizeof(h));
   h.handle = (void *)0x1234;
   return h;
}

/* 按管线库模块的入口建一个空库，供库引用的用例当句柄用（库里没有
 * 条目）。内存由调用方给；用例结尾用 d3d12_pipeline_library_destroy 拆掉。 */
static D3D12DDI_HPIPELINELIBRARY
create_empty_library(unsigned char *memory, unsigned size)
{
   D3D12DDIARG_CREATE_PIPELINE_LIBRARY_0010 args;
   D3D12DDI_HPIPELINELIBRARY h;
   SIZE_T need;

   memset(&h, 0, sizeof(h));
   memset(&args, 0, sizeof(args));
   need = d3d12_pipeline_library_calc_private_size(device_handle(), &args);
   CHECK(need > 0 && need <= size);
   if (need == 0 || need > size)
      return h;
   memset(memory, 0, size);
   h.pDrvPrivate = memory;
   CHECK(d3d12_pipeline_library_create(device_handle(), &args, h) == S_OK);
   return h;
}

/* 开发板实测的内部图形管线：只有顶点着色器。 */
static int
create_board_vertex_shader(D3D12DDI_HSHADER *out)
{
   return create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                        shader_vs, h_rs, NULL, 0, board_vs_out, 1, out);
}

/* ---- 1. 分路 --------------------------------------------------------------- */

static void
case_route(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HSHADER hVs, hCs;
   D3D12DDI_HSHADER none;

   /* 三个入口的类型与 DDI 原型一致。 */
   {
      PFND3D12DDI_CALC_PRIVATE_PIPELINE_STATE_SIZE_0099 calc =
         d3d12_pipeline_calc_private_size;
      PFND3D12DDI_CREATE_PIPELINE_STATE_0099 create = d3d12_pipeline_create;
      PFND3D12DDI_DESTROY_PIPELINE_STATE destroy = d3d12_pipeline_destroy;

      CHECK(calc != NULL && create != NULL && destroy != NULL);
   }

   setup();
   CHECK(create_board_vertex_shader(&hVs));
   CHECK(create_shader(5, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hCs));
   memset(&none, 0, sizeof(none));

   /* 只有顶点着色器：私有大小取图形对象，比计算对象大。 */
   args = gfx_args(hVs, none);
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), &args) ==
         d3d12_pipeline_gfx_private_size());
   CHECK(d3d12_pipeline_gfx_private_size() > d3d12_pipeline_private_size());
   CHECK(d3d12_pipeline_gfx_private_size() <= sizeof(pso_mem));

   /* 只有计算着色器：私有大小仍是计算对象。 */
   memset(&args, 0, sizeof(args));
   args.hComputeShader = hCs;
   args.hRootSignature = h_rs;
   args.SampleMask = 0xffffffff;
   args.NodeMask = 1;
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), &args) ==
         d3d12_pipeline_private_size());

   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hCs);
   teardown();
}

/* ---- 2. 开发板实测的内部图形管线 ------------------------------------------- */

static void
case_internal_pipeline(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs;
   D3D12DDI_HSHADER hNoPixel;
   struct d3d12_pipeline_gfx_info info;
   struct d3d12_pipeline_gfx_info again;
   struct d3d12_pipeline_info compute_info;
   const struct d3d12_fake_backend_gfx_shader_call *compile;
   const struct d3d12_fake_backend_gfx_shader_call *destroy;
   char want[512];

   setup();
   memset(&hNoPixel, 0, sizeof(hNoPixel));
   CHECK(create_board_vertex_shader(&hVs));
   args = gfx_args(hVs, hNoPixel);

   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_pipeline_states() == 1);
   /* 两笔：本用例的顶点着色器对象一笔，假后端替两段编译结果合记的一笔。 */
   CHECK(live_shaders() == 2);

   /* 建成行：两段的代码字节数、位置号表、三种状态摘要、渲染目标、深度、采样、
    * 拓扑。点拓扑与没有像素着色器都在行里。 */
   CHECK(d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION].size > 0);
   snprintf(want, sizeof(want),
            "pfnCreatePipelineState: pipeline state %p created: graphics vs_6_0 "
            "(0x00010060) %u bytes, no pixel shader",
            (void *)pso_mem,
            d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION].size);
   CHECK(sink_contains(want));
   CHECK(sink_contains(", position table vs in=0 out=1 ps in=0 out=0 linked=0 "
                       "unwritten=0"));
   CHECK(sink_contains("blend logic="));
   if (!sink_contains("raster fill=3 cull=0x3 front=cw bias=0/0/0 line=0 "
                      "forced-samples=0"))
      printf("  DEBUG raster sink: %s\n", sink_buf);
   CHECK(sink_contains("raster fill=3 cull=0x3 front=cw bias=0/0/0 line=0 "
                       "forced-samples=0"));
   /* DSVFormat=UNKNOWN：没有深度模板附件，深度测试与写入按格式滤掉（描述的
    * DepthEnable=1、DepthWriteMask=1 不进管线），比较函数照描述换算。 */
   CHECK(sink_contains("depth test=0 write=0 compare=1"));
   CHECK(sink_contains("render targets 0: none, depth none, samples 1/0 mask "
                       "0x00000000, topology point(1), strip cut 0, vertex "
                       "input 0 bindings 0 attributes 0 divisors "
                       "zero-filled=0 zero-binding=none"));
   CHECK(sink_contains("shared 0/0 bytes, push 0 dwords, translate "));
   CHECK(!sink_contains("ddi stub"));

   /* 后端收到的状态子集：点拓扑、没有渲染目标、1 采样、alpha 转覆盖关、两段码流
    * 与码流里的入口名 main，没有片元段。 */
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 1);
   CHECK(d3d12_fake_backend_shader_call_count() == 0);
   compile = d3d12_fake_backend_gfx_shader_call(0);
   CHECK(compile != NULL && strcmp(compile->name, "gfx_shader:compile") == 0);
   CHECK(compile->vertex_spirv != NULL && compile->vertex_spirv_size > 0 &&
         compile->vertex_spirv_size % 4 == 0);
   CHECK(compile->vertex_entry_point != NULL &&
         strcmp(compile->vertex_entry_point, "main") == 0);
   CHECK(compile->geometry_spirv == NULL && compile->geometry_spirv_size == 0 &&
         compile->geometry_entry_point == NULL);
   CHECK(compile->fragment_spirv == NULL && compile->fragment_spirv_size == 0);
   CHECK(compile->fragment_entry_point == NULL);
   /* 没有细分段的管线：外壳与域两段照空交到后端。 */
   CHECK(compile->hull_spirv == NULL && compile->hull_spirv_size == 0 &&
            compile->hull_entry_point == NULL &&
            compile->domain_spirv == NULL && compile->domain_spirv_size == 0 &&
            compile->domain_entry_point == NULL);
   CHECK(compile->topology_type == D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT);
   CHECK(compile->render_target_count == 0);
   CHECK(compile->sample_count == 1);
   CHECK(!compile->alpha_to_coverage_enable);
   CHECK(compile->push_constant_size == 0);
   /* 本管线没有流输出：编译记录的流输出表为空。 */
   CHECK(!compile->has_so_plan && compile->so_item_count == 0);

   /* 摘要：程序版本与哈希、点拓扑、没有像素段、两段字节数、渲染目标与采样。 */
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.vertex_program_version == 0x00010060u);
   CHECK(info.pixel_program_version == 0);
   CHECK(memcmp(info.vertex_hash.Hash, shader_hash, sizeof(shader_hash)) == 0);
   CHECK(info.point_topology);
   CHECK(!info.has_pixel);
   CHECK(info.vertex_key_digest != 0);
   CHECK(info.vertex_binary_size == D3D12_FAKE_BACKEND_GFX_VERTEX_BINARY_SIZE);
   CHECK(info.fragment_binary_size == 0);
   CHECK(info.vertex_shared_size == 0);
   CHECK(!info.vertex_writes_point_size);
   CHECK(info.render_target_count == 0);
   CHECK(info.dsv_format == DXGI_FORMAT_UNKNOWN);
   CHECK(info.sample_count == 1 && info.sample_quality == 0);
   CHECK(info.sample_mask == 0);
   CHECK(info.topology_type == D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT);
   CHECK(info.ib_strip_cut_value ==
         D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED);
   CHECK(info.node_mask == 1);
   CHECK(info.flags == D3D12DDI_PIPELINE_STATE_FLAG_NONE);
   CHECK(info.vertex_input.attribute_count == 0);
   CHECK(info.vertex_input.binding_count == 0);
   CHECK(d3d12_pipeline_gfx_get_vertex_shader(pso_mem) == compile->vertex_handle);
   CHECK(d3d12_pipeline_gfx_get_fragment_shader(pso_mem) == NULL);
   /* 计算路径的查询不认图形对象。 */
   CHECK(!d3d12_pipeline_get_info((const struct d3d12_pipeline *)pso_mem,
                                  &compute_info));

   /* 哈希是着色器对象的 ShaderCodeHash，建成行里写的是它的十六进制。 */
   CHECK(sink_contains("vs_6_0 (0x00010060)"));

   /* 开发板实测的次序：管线状态建成之后立即拆着色器对象，随后改写它的内存。
    * 摘要不变，说明对象里没有指向着色器对象或运行时代码的指针。 */
   d3d12_shader_destroy(device_handle(), hVs);
   CHECK(live_shaders() == 1);
   memset(shader_vs, 0x5a, sizeof(shader_vs));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &again));
   CHECK(memcmp(&again, &info, sizeof(info)) == 0);

   /* 拆管线状态：两段成对交回，片元段为空。 */
   reset_log();
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 2);
   destroy = d3d12_fake_backend_gfx_shader_call(1);
   CHECK(destroy != NULL && strcmp(destroy->name, "gfx_shader:destroy") == 0);
   CHECK(destroy->vertex_handle == compile->vertex_handle);
   CHECK(destroy->fragment_handle == NULL);
   CHECK(!d3d12_pipeline_gfx_get_info(pso_mem, &again));
   CHECK(d3d12_pipeline_gfx_get_vertex_shader(pso_mem) == NULL);

   /* 再拆一次：对象头没有建成标记，只写原因，计数与后端调用不变。 */
   reset_log();
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(sink_contains("has no created marker"));
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 2);

   teardown();
}

/* ---- 3. 顶点加像素 --------------------------------------------------------- */

static void
case_vertex_pixel(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs, hPs;
   struct d3d12_pipeline_gfx_info info;
   const struct d3d12_fake_backend_gfx_shader_call *compile;

   setup();
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_vs, h_rs, pos_in, 2, board_vs_out, 1, &hVs));
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hPs));
   args = gfx_args(hVs, hPs);
   args.hElementLayout = h_layout;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;

   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(live_pipeline_states() == 1);
   CHECK(live_shaders() == 3); /* 两个着色器对象，编译结果合记一笔 */

   CHECK(sink_contains("ps_6_0 (0x00000060)"));
   CHECK(sink_contains("position table vs in=2 out=1 ps in=0 out=0 linked=0 "
                       "unwritten=0"));
   CHECK(sink_contains("render targets 1: 28, depth none, samples 1/0"));
   CHECK(sink_contains("topology triangle(3)"));
   CHECK(sink_contains("vertex input 1 bindings 2 attributes 0 divisors "
                       "zero-filled=0 zero-binding=none"));

   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 1);
   compile = d3d12_fake_backend_gfx_shader_call(0);
   CHECK(compile != NULL);
   CHECK(compile->fragment_spirv != NULL && compile->fragment_spirv_size > 0);
   CHECK(compile->fragment_entry_point != NULL &&
         strcmp(compile->fragment_entry_point, "main") == 0);
   CHECK(compile->topology_type == D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
   CHECK(compile->render_target_count == 1);
   CHECK(compile->render_target_formats[0] == DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(compile->sample_count == 1);

   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.has_pixel);
   CHECK(info.pixel_program_version == 0x00000060u);
   CHECK(info.pixel_key_digest != 0);
   CHECK(info.fragment_binary_size == D3D12_FAKE_BACKEND_GFX_FRAGMENT_BINARY_SIZE);
   CHECK(info.render_target_count == 1);
   CHECK(info.render_target_formats[0] == DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(info.vertex_input.binding_count == 1);
   CHECK(info.vertex_input.bindings[0].stride == 20);
   CHECK(info.vertex_input.attribute_count == 2);
   CHECK(info.vertex_input.attributes[0].location == 0);
   CHECK(info.vertex_input.attributes[0].offset == 0);
   CHECK(info.vertex_input.attributes[1].location == 1);
   CHECK(info.vertex_input.attributes[1].offset == 12);
   CHECK(info.vertex_input.zero_filled_inputs == 0);
   CHECK(info.blend.attachments[0].color_write_mask == 0xf);
   CHECK(!info.blend.alpha_to_coverage_enable);
   CHECK(info.raster.polygon_mode == D3D12_VK_POLYGON_MODE_FILL);
   CHECK(info.raster.cull_mode == D3D12_VK_CULL_MODE_BACK_BIT);
   /* DSVFormat=UNKNOWN：没有深度模板附件，深度测试按格式滤掉。 */
   CHECK(!info.depth_stencil.depth_test_enable);
   CHECK(d3d12_pipeline_gfx_get_fragment_shader(pso_mem) ==
         compile->fragment_handle);

   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 2);
   CHECK(d3d12_fake_backend_gfx_shader_call(1)->fragment_handle ==
         compile->fragment_handle);

   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hPs);
   teardown();
}

/* ---- 3c. 缺元素的用户输入挂零绑定 ------------------------------------------ */

/* 顶点着色器有两项用户输入（寄存器 0 与 1，掩码 0x7 与 0x3，FLOAT32），输入
 * 布局只提供第一项：寄存器 1 没有元素，挂到零绑定（槽 0 被元素占用，取最小的
 * 空槽 1）。属性偏移 0、格式按分量类型取 R32G32B32A32_SFLOAT，绑定条目步长 0、
 * 按顶点步进；建成行的顶点输入一段写出 zero-binding=1，取零格式就是属性自己的
 * 格式（取数 pipe 格式 R32G32B32_FLOAT 不是纯整数）。 */
static void
case_zero_binding(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDIARG_CREATEELEMENTLAYOUT_0010 layout_args;
   D3D12DDIARG_INPUT_ELEMENT_DESC one_element[1];
   D3D12DDI_HELEMENTLAYOUT hLayout;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs, hPs;
   struct d3d12_pipeline_gfx_info info;

   setup();
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_vs, h_rs, pos_in, 2, board_vs_out, 1, &hVs));
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hPs));

   /* 布局只提供寄存器 0；setup 建的两元素布局先拆，layout_mem 复用。 */
   memset(one_element, 0, sizeof(one_element));
   one_element[0].InputSlot = 0;
   one_element[0].AlignedByteOffset = 0;
   one_element[0].Format = DXGI_FORMAT_R32G32B32_FLOAT;
   one_element[0].InputSlotClass =
      D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   one_element[0].InstanceDataStepRate = 0;
   one_element[0].InputRegister = 0;
   memset(&layout_args, 0, sizeof(layout_args));
   layout_args.pVertexElements = one_element;
   layout_args.NumElements = 1;
   d3d12_element_layout_destroy(device_handle(), h_layout);
   memset(layout_mem, 0, sizeof(layout_mem));
   memset(&hLayout, 0, sizeof(hLayout));
   hLayout.pDrvPrivate = layout_mem;
   CHECK(d3d12_element_layout_calc_private_size(device_handle(),
                                                &layout_args) > 0);
   d3d12_element_layout_create(device_handle(), &layout_args, hLayout);
   h_layout = hLayout;

   args = gfx_args(hVs, hPs);
   args.hElementLayout = h_layout;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(live_pipeline_states() == 1);
   CHECK(sink_contains("vertex input 2 bindings 2 attributes 0 divisors "
                       "zero-filled=1 zero-binding=1"));

   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.vertex_input.binding_count == 2);
   CHECK(info.vertex_input.bindings[0].binding == 0);
   CHECK(info.vertex_input.bindings[0].stride == 12);
   CHECK(info.vertex_input.bindings[1].binding == 1);
   CHECK(info.vertex_input.bindings[1].stride == 0);
   CHECK(info.vertex_input.bindings[1].inputRate ==
         VK_VERTEX_INPUT_RATE_VERTEX);
   CHECK(info.vertex_input.attribute_count == 2);
   CHECK(info.vertex_input.attributes[0].location == 0);
   CHECK(info.vertex_input.attributes[0].binding == 0);
   CHECK(info.vertex_input.attributes[0].offset == 0);
   CHECK(info.vertex_input.attributes[1].location == 1);
   CHECK(info.vertex_input.attributes[1].binding == 1);
   CHECK(info.vertex_input.attributes[1].format ==
         VK_FORMAT_R32G32B32A32_SFLOAT);
   CHECK(info.vertex_input.attributes[1].offset == 0);
   CHECK(info.vertex_input.zero_binding == 1);
   CHECK(info.vertex_input.zero_filled_inputs == 1);
   CHECK(info.vertex_input.attribute_zero_formats[0] ==
         VK_FORMAT_R32G32B32A32_SFLOAT);
   CHECK(info.vertex_input.attribute_zero_formats[1] ==
         VK_FORMAT_R32G32B32A32_SFLOAT);

   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hPs);
   teardown();
}

/* ---- 3b. 开发板实测的独立混合描述 ------------------------------------------ */

/* 开发板实测的 pfnCreateBlendState 原值（探针 gfx_states 的 blend 一项）：
 * IndependentBlendEnable=1；RT[0] 开混合 5/6/1、2/1/1；RT[1] 开混合 2/2/1、2/2/5；
 * RT[2] 开混合 11/2/4、6/5/1；其余五项为缺省值。RT[2] 颜色 MIN、alpha ADD。
 * 管线状态要建成，详细开关打开时详细行逐个附件写出 Vulkan 的因子与运算。 */
static void
case_board_blend(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_BLEND_DESC_0010 desc = default_blend_desc();
   D3D12DDI_HSHADER hVs, hPs;
   char saved[64];
   DWORD saved_len;
   char want[512];

   setup();
   desc.IndependentBlendEnable = 1;
   desc.RenderTarget[0].BlendEnable = 1;
   desc.RenderTarget[0].SrcBlend = 5;
   desc.RenderTarget[0].DestBlend = 6;
   desc.RenderTarget[1].BlendEnable = 1;
   desc.RenderTarget[1].DestBlend = 2;
   desc.RenderTarget[1].DestBlendAlpha = 2;
   desc.RenderTarget[1].BlendOpAlpha = 5;
   desc.RenderTarget[2].BlendEnable = 1;
   desc.RenderTarget[2].SrcBlend = 11;
   desc.RenderTarget[2].DestBlend = 2;
   desc.RenderTarget[2].BlendOp = 4;
   desc.RenderTarget[2].SrcBlendAlpha = 6;
   desc.RenderTarget[2].DestBlendAlpha = 5;
   d3d12_blend_state_destroy(device_handle(), h_blend);
   memset(blend_mem, 0, sizeof(blend_mem));
   d3d12_blend_state_create(device_handle(), &desc, h_blend);

   CHECK(create_board_vertex_shader(&hVs));
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hPs));
   args = gfx_args(hVs, hPs);
   args.SampleMask = 0xffffffff;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   /* 三个渲染目标：混合只翻被使用的附件，详细行写出这三个。 */
   args.NumRenderTargets = 3;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.RTVFormats[1] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.RTVFormats[2] = DXGI_FORMAT_R8G8B8A8_UNORM;

   /* 详细开关按真实来源（环境变量 RK_D3D12_VERBOSE）打开，reset 之后重读。 */
   saved_len = GetEnvironmentVariableA("RK_D3D12_VERBOSE", saved, sizeof(saved));
   CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1") != 0);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_pipeline_states() == 1);
   CHECK(!sink_contains("rejected"));
   snprintf(want, sizeof(want),
            "pfnCreatePipelineState: pipeline state %p blend attachments "
            "(Vulkan values, 3 used, independent): RT[0] blend=1 "
            "color=6/7/op0 alpha=1/0/op0 mask=0xf, RT[1] blend=1 color=1/1/op0 "
            "alpha=1/1/op4 mask=0xf, RT[2] blend=1 color=14/1/op3 alpha=7/6/op0 "
            "mask=0xf",
            (void *)pso_mem);
   CHECK(sink_contains(want));
   CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE",
                                 saved_len > 0 && saved_len < sizeof(saved)
                                    ? saved
                                    : NULL) != 0);

   d3d12_pipeline_destroy(device_handle(), hPso);
   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hPs);
   teardown();
}

/* ---- 4. 像素段的五项摘要与两个输出选项 ------------------------------------- */

/* 同一个顶点着色器配上不同的像素着色器，改片元段摘要与混合状态各建一次：
 *   - 写深度而管线没有深度格式：照建，摘要与建成行写出写深度；
 *   - 写覆盖、按采样执行：摘要与建成行各写一位；
 *   - 双源混合：目标 0 用 SRC1 因子时建成，建成行 dual=1，像素键摘要与非双源
 *     不同；
 *   - 写模板参考值而 1004 不报这一项：回 E_NOTIMPL 并写原因，两段成对交回后端；
 *     1004 报这一项时建成。 */
static void
case_pixel_summary(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs, hPs;
   D3D12DDI_HBLENDSTATE hBlendDual;
   struct d3d12_pipeline_gfx_info info;
   uint64_t dual_digest;

   setup();

   /* 写深度、没有深度格式：照建。 */
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_vs, h_rs, NULL, 0, board_vs_out, 1, &hVs));
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_DEPTH],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hPs));
   d3d12_fake_backend_set_gfx_fragment_summary(true, false, false, false, false);
   args = gfx_args(hVs, hPs);
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_contains(", depth none, samples 1/0"));
   CHECK(sink_contains(", fragment depth=1 stencil=0 coverage=0 per-sample=0 "
                       "early-depth=0"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.fragment_writes_depth);
   CHECK(!info.fragment_writes_stencil && !info.fragment_writes_coverage);
   CHECK(!info.fragment_sample_shading && !info.fragment_early_fragment_tests);
   CHECK(info.dsv_format == DXGI_FORMAT_UNKNOWN);
   d3d12_pipeline_destroy(device_handle(), hPso);
   d3d12_shader_destroy(device_handle(), hPs);

   /* 写覆盖：摘要与建成行各一位。 */
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_COVERAGE],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hPs));
   d3d12_fake_backend_set_gfx_fragment_summary(false, false, true, false, false);
   args = gfx_args(hVs, hPs);
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_contains(", fragment depth=0 stencil=0 coverage=1 per-sample=0 "
                       "early-depth=0"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.fragment_writes_coverage);
   CHECK(!info.fragment_writes_depth);
   d3d12_pipeline_destroy(device_handle(), hPso);
   d3d12_shader_destroy(device_handle(), hPs);

   /* 按采样执行：本段管线只收 1 采样，摘要仍按编译结果单独记一位。 */
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_SAMPLEINDEX],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hPs));
   d3d12_fake_backend_set_gfx_fragment_summary(false, false, false, true, false);
   args = gfx_args(hVs, hPs);
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_contains(", fragment depth=0 stencil=0 coverage=0 per-sample=1 "
                       "early-depth=0"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.fragment_sample_shading);
   d3d12_pipeline_destroy(device_handle(), hPso);
   d3d12_shader_destroy(device_handle(), hPs);

   /* 双源混合：先按非双源建一次记下像素键摘要，再按双源建一次；两份键只差
    * dual_source_blending。 */
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_DUALSRC],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hPs));
   args = gfx_args(hVs, hPs);
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_contains("dual=0"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   dual_digest = info.pixel_key_digest;
   d3d12_pipeline_destroy(device_handle(), hPso);

   hBlendDual = create_dual_source_blend_state();
   args.hBlendState = hBlendDual;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_contains("dual=1"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.blend.dual_source);
   CHECK(info.pixel_key_digest != dual_digest);
   d3d12_pipeline_destroy(device_handle(), hPso);
   d3d12_blend_state_destroy(device_handle(), hBlendDual);
   d3d12_shader_destroy(device_handle(), hPs);

   /* 写模板参考值而 1004 报假：回 E_NOTIMPL，原因写出对象、字段与取值，两段
    * 成对交回后端（编译一笔、销毁一笔），设备上没有半个对象。 */
   CHECK(create_shader(0,
                       &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_STENCILREF],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hPs));
   d3d12_fake_backend_set_gfx_fragment_summary(false, true, false, false, false);
   args = gfx_args(hVs, hPs);
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   d3d12_caps_set_test_internal_flags(-1, 0);
   reset_log();
   {
      int calls_before = d3d12_fake_backend_gfx_shader_call_count();

      CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
            E_NOTIMPL);
      CHECK(sink_contains("writes SV_StencilRef (fragment_writes_stencil=1) but "
                          "capability 1004 ShaderSpecifiedStencilRef=FALSE"));
      CHECK(sink_contains("E_NOTIMPL (0x80004001) returned to the runtime"));
      CHECK(live_pipeline_states() == 0);
      CHECK(d3d12_fake_backend_gfx_shader_call_count() == calls_before + 2);
      CHECK(strcmp(d3d12_fake_backend_gfx_shader_call(calls_before + 1)->name,
                   "gfx_shader:destroy") == 0);
   }

   /* 1004 报真（缺省）：同一份参数建成，摘要与建成行写出写模板。 */
   d3d12_caps_set_test_internal_flags(-1, -1);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_contains(", fragment depth=0 stencil=1 coverage=0 per-sample=0 "
                       "early-depth=0"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.fragment_writes_stencil);
   d3d12_pipeline_destroy(device_handle(), hPso);

   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hPs);
   teardown();
}

/* ---- 4b. 写内存的两个阶段 -------------------------------------------------- */

/* 顶点段写内存（RWByteAddressBuffer 加原子加）、像素段写内存（RWTexture2D）：
 * 设备启用 vertexPipelineStoresAndAtomics 时照建，摘要三项与建成行各按后端交回
 * 的值；顶点段写内存而设备不报这一项时回 E_NOTIMPL，原因写出对象、特性名与报告
 * 值，两段成对交回；像素段写内存不因这一项拒绝。 */
static void
case_uav_stages(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs, hPs;
   D3D12DDI_HROOTSIGNATURE hRsUav;
   struct d3d12_pipeline_gfx_info info;

   setup();
   /* 像素段的 u0 由一张 UAV 表覆盖；顶点段不读资源，用同一个根签名。 */
   hRsUav = create_root_signature_uav();
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_vs, hRsUav, NULL, 0, board_vs_out, 1, &hVs));
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_UAV],
                       shader_ps, hRsUav, NULL, 0, NULL, 0, &hPs));
   args = gfx_args(hVs, hPs);
   args.hRootSignature = hRsUav;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;

   /* 顶点段写内存、特性报真：建成，摘要三项与建成行各一位。 */
   d3d12_fake_backend_set_gfx_vertex_summary(true, true, true, false);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_contains(", uav vertex=1 sw-variant=1 fragment=0"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.vertex_writes_memory);
   CHECK(info.vertex_software_variant);
   CHECK(!info.fragment_writes_memory);
   d3d12_pipeline_destroy(device_handle(), hPso);

   /* 像素段写内存、顶点段不写：特性报假也照建。 */
   d3d12_fake_backend_set_gfx_vertex_summary(false, false, false, true);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_contains(", uav vertex=0 sw-variant=0 fragment=1"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.fragment_writes_memory);
   CHECK(!info.vertex_writes_memory);
   CHECK(!info.vertex_software_variant);
   d3d12_pipeline_destroy(device_handle(), hPso);

   /* 顶点段写内存、特性报假：回 E_NOTIMPL，原因写出特性名与报告值，两段成对
    * 交回后端（编译一笔、销毁一笔），设备上没有半个对象。 */
   d3d12_fake_backend_set_gfx_vertex_summary(true, false, false, false);
   {
      int calls_before = d3d12_fake_backend_gfx_shader_call_count();

      reset_log();
      CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
            E_NOTIMPL);
      CHECK(sink_contains("writes memory (vertex_writes_memory=1) but the "
                          "internal device does not enable feature "
                          "vertexPipelineStoresAndAtomics (reported value "
                          "FALSE by the physical device)"));
      CHECK(sink_contains("E_NOTIMPL (0x80004001) returned to the runtime"));
      CHECK(live_pipeline_states() == 0);
      CHECK(d3d12_fake_backend_gfx_shader_call_count() == calls_before + 2);
      if (d3d12_fake_backend_gfx_shader_call(calls_before + 1) != NULL)
         CHECK(strcmp(d3d12_fake_backend_gfx_shader_call(calls_before + 1)->name,
                      "gfx_shader:destroy") == 0);
   }

   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hPs);
   d3d12_root_signature_destroy(device_handle(), hRsUav);
   teardown();
}

/* ---- 5. 两段编译失败 ------------------------------------------------------- */

static void
case_compile_failed(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs;

   setup();
   CHECK(create_board_vertex_shader(&hVs));
   args = gfx_args(hVs, (D3D12DDI_HSHADER){0});

   d3d12_fake_backend_fail_gfx_shader_compile(E_OUTOFMEMORY);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_OUTOFMEMORY);
   CHECK(sink_contains("pfnCreatePipelineState: graphics compile failed: the "
                       "shader compiler returned 0x8007000e"));
   CHECK(sink_contains("return E_OUTOFMEMORY (0x8007000e)"));
   CHECK(live_pipeline_states() == 0);

   /* 内部设备缺这段着色器要的能力：编译回 E_NOTIMPL，原样交回运行时。 */
   d3d12_fake_backend_fail_gfx_shader_compile(E_NOTIMPL);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_NOTIMPL);
   CHECK(sink_contains("pfnCreatePipelineState: graphics compile failed: the "
                       "shader compiler returned 0x80004001"));
   CHECK(sink_contains("return E_NOTIMPL (0x80004001)"));
   CHECK(live_pipeline_states() == 0);

   d3d12_fake_backend_fail_gfx_shader_compile(E_FAIL);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == E_FAIL);
   CHECK(sink_contains("return E_FAIL (0x80004005)"));
   CHECK(live_pipeline_states() == 0);

   /* 恢复成功路径：同一份参数建成，失败的三次没有留下东西。 */
   d3d12_fake_backend_fail_gfx_shader_compile(S_OK);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(live_pipeline_states() == 1);
   d3d12_pipeline_destroy(device_handle(), hPso);

   d3d12_shader_destroy(device_handle(), hVs);
   teardown();
}

/* ---- 6. 拒绝项 ------------------------------------------------------------- */

/* 建一次：核回码与原因串，另外核私有内存回答 0 与计数不变。 */
static void
expect_reject(D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args, HRESULT want,
              const char *reason_part)
{
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();

   reset_log();
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), args) == 0);
   CHECK(sink_contains(reason_part));
   if (!sink_contains(reason_part))
      printf("  DEBUG calc sink: %s\n", sink_buf);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), args, hPso, hRTPso) == want);
   CHECK(sink_contains(reason_part));
   if (!sink_contains(reason_part))
      printf("  DEBUG create sink: %s\n", sink_buf);
   CHECK(live_pipeline_states() == 0);
}

static void
case_rejections(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HSHADER hVs, hPsCbv, hCs, hNone;
   void *stage = (void *)(UINT_PTR)0x0000028087195000ull;

   memset(&hNone, 0, sizeof(hNone));
   setup();
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_vs, h_rs, pos_in, 2, board_vs_out, 1, &hVs));
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CBV],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hPsCbv));
   CHECK(create_shader(5, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY],
                       shader_cs, h_rs, NULL, 0, NULL, 0, &hCs));

   /* 计算与顶点着色器都给、都没有：分路拒绝。 */
   args = gfx_args(hVs, hNone);
   args.hComputeShader = hCs;
   expect_reject(&args, E_INVALIDARG, "are both set");
   args = gfx_args(hNone, hNone);
   expect_reject(&args, E_INVALIDARG, "neither hComputeShader nor hVertexShader "
                                      "is set");

   /* 网格段与顶点段同用：回 E_INVALIDARG，原因写出两个句柄（网格管线的三种建成、
    * 四种拒绝见 case_mesh）。几何段已接入（见 case_geometry），几何句柄在这里不
    * 拒绝；外壳与域已接入（见 case_tessellation），种类不符的对象按对象校验回
    * E_INVALIDARG（顶点着色器当外壳句柄，种类 1 不是 3）。 */
   /* 视图实例化已接入（见 case_view_instancing）：个数 1 而位置数组为空，规则
    * 头回 E_INVALIDARG（原先整项回 E_NOTIMPL），原因仍写出个数与数组。 */
   args = gfx_args(hVs, hNone);
   args.ViewInstancingDesc.ViewInstanceCount = 1;
   expect_reject(&args, E_INVALIDARG, "ViewInstanceCount=1");
   expect_reject(&args, E_INVALIDARG, "the location array is NULL");
   args = gfx_args(hVs, hNone);
   args.hDomainShader = hCs;
   args.hHullShader = hVs;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   expect_reject(&args, E_INVALIDARG, "hHullShader=");
   args = gfx_args(hVs, hNone);
   args.hMeshShader.pDrvPrivate = stage;
   args.hAmplificationShader.pDrvPrivate = stage;
   expect_reject(&args, E_INVALIDARG, "hMeshShader=");

   /* 补片拓扑而没有细分、几何段与流输出：补丁没有去处，回 E_INVALIDARG（未细分
    * 的补丁送几何段与流输出见 case_untessellated_patch）。 */
   args = gfx_args(hVs, hNone);
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   expect_reject(&args, E_INVALIDARG, "needs a geometry shader or stream "
                                      "output");

   /* 带 CBV 的像素着色器、空根签名：资源不再预先拒绝，映射失败按翻译失败
    * 处理，回 E_INVALIDARG（与计算路径相同），原因写出类别与寄存器。 */
   args = gfx_args(hVs, hPsCbv);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, pipeline_handle(),
                               rt_pipeline_handle()) == E_INVALIDARG);
   CHECK(sink_contains("translate failed:"));
   CHECK(sink_contains("class=CBV"));
   CHECK(sink_contains("no root parameter covers it"));
   CHECK(sink_contains("E_INVALIDARG (0x80070057)"));
   CHECK(live_pipeline_states() == 0);

   /* 格式不在表内：渲染目标与深度格式各一项，回 E_INVALIDARG。在表内而不能作
    * 附件的格式不拒绝，见 case_null_attachments。 */
   args = gfx_args(hVs, hPsCbv);
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R1_UNORM;
   expect_reject(&args, E_INVALIDARG, "render target 0 format 66 is not a DXGI "
                                      "format this driver knows");
   args = gfx_args(hVs, hNone);
   args.DSVFormat = (DXGI_FORMAT)0x7fffffff;
   expect_reject(&args, E_INVALIDARG, "depth format 2147483647 is not a DXGI "
                                      "format this driver knows");


   /* 采样数：假后端的格式能力只报 1 与 4 采样（D3D12_FAKE_BACKEND_FORMAT_SAMPLES
    * 是 0x5），2 采样与表外的 3 回 E_NOTIMPL。没有附件的管线按设备的无附件采样数
    * 上限判（假后端的适配器硬件事实是架构 10，上限 0x1d），有附件时报格式与采样
    * 数。 */
   args = gfx_args(hVs, hNone);
   args.SampleDesc.Count = 2;
   expect_reject(&args, E_NOTIMPL,
                 "SampleDesc.Count=2 is not in the sample counts a pipeline "
                 "state without render targets and a depth stencil view "
                 "supports (framebufferNoAttachmentsSampleCounts=0x1d, "
                 "architecture 10)");
   args = gfx_args(hVs, hPsCbv);
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.SampleDesc.Count = 2;
   expect_reject(&args, E_NOTIMPL, "SampleDesc.Count=2 is not supported for "
                                   "format 28");
   args = gfx_args(hVs, hNone);
   args.SampleDesc.Count = 3;
   expect_reject(&args, E_NOTIMPL, "SampleDesc.Count=3 is not 1, 2, 4, 8 or "
                                   "16");

   /* NumRenderTargets、IBStripCutValue 越界，NodeMask 与 Flags。 */
   args = gfx_args(hVs, hNone);
   args.NumRenderTargets = 9;
   expect_reject(&args, E_INVALIDARG, "NumRenderTargets=9 exceeds the 8 render "
                                      "targets of D3D12");
   args = gfx_args(hVs, hNone);
   args.IBStripCutValue = (D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE)3;
   expect_reject(&args, E_INVALIDARG, "IBStripCutValue=3 is outside the three "
                                      "values");
   args = gfx_args(hVs, hNone);
   args.NodeMask = 2;
   expect_reject(&args, E_INVALIDARG, "NodeMask=0x2 is not 0 or 1");
   args = gfx_args(hVs, hNone);
   args.Flags = (D3D12DDI_PIPELINE_STATE_FLAGS)0x10;
   expect_reject(&args, E_INVALIDARG, "Flags=0x10 has bits outside the known "
                                      "0xc");

   /* 句柄不是建成的对象：输入布局、三种状态对象各一项。 */
   {
      D3D12DDI_HELEMENTLAYOUT bad;

      memset(&bad, 0, sizeof(bad));
      bad.pDrvPrivate = layout_mem_bad;
      args = gfx_args(hVs, hNone);
      args.hElementLayout = bad;
      expect_reject(&args, E_INVALIDARG, "is not a created element layout "
                                         "object");
   }
   {
      D3D12DDI_HBLENDSTATE bad;

      memset(&bad, 0, sizeof(bad));
      bad.pDrvPrivate = layout_mem_bad;
      args = gfx_args(hVs, hNone);
      args.hBlendState = bad;
      expect_reject(&args, E_INVALIDARG, "is not a created blend state object");
   }
   {
      D3D12DDI_HRASTERIZERSTATE bad;

      memset(&bad, 0, sizeof(bad));
      bad.pDrvPrivate = layout_mem_bad;
      args = gfx_args(hVs, hNone);
      args.hRasterizerState = bad;
      expect_reject(&args, E_INVALIDARG, "is not a created rasterizer state "
                                         "object");
   }
   {
      D3D12DDI_HDEPTHSTENCILSTATE bad;

      memset(&bad, 0, sizeof(bad));
      bad.pDrvPrivate = layout_mem_bad;
      args = gfx_args(hVs, hNone);
      args.hDepthStencilState = bad;
      expect_reject(&args, E_INVALIDARG, "is not a created depth stencil state "
                                         "object");
   }

   /* 根签名不同：着色器用另一个根签名建出。 */
   {
      D3D12DDI_HROOTSIGNATURE hRs2 = create_root_signature(rs_mem2.bytes);
      D3D12DDI_HSHADER hVs2;

      CHECK(create_shader(1,
                          &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                          shader_extra, hRs2, NULL, 0, board_vs_out, 1, &hVs2));
      args = gfx_args(hVs2, hNone);
      expect_reject(&args, E_INVALIDARG, "differs from the root signature the "
                                         "shaders were created with");
      /* 不同时另写一行三个句柄，供开发板判定运行时交的是哪一个根签名。 */
      CHECK(sink_contains("root signature differs: pipeline state "
                          "hRootSignature="));
      {
         char want[128];

         snprintf(want, sizeof(want),
                  ", pixel shader hRootSignature=%p", (void *)NULL);
         CHECK(sink_contains(want));
      }
      d3d12_shader_destroy(device_handle(), hVs2);
      d3d12_root_signature_destroy(device_handle(), hRs2);
   }

   /* 顶点句柄不是建成的着色器对象、像素句柄种类不符各一项。 */
   {
      D3D12DDI_HSHADER bad;

      memset(&bad, 0, sizeof(bad));
      bad.pDrvPrivate = layout_mem_bad;
      args = gfx_args(bad, hNone);
      expect_reject(&args, E_INVALIDARG, "is not a created shader object");
   }
   args = gfx_args(hVs, hPsCbv);
   args.hComputeShader.pDrvPrivate = NULL;
   /* 像素句柄装的是像素对象，种类相符；这里换成顶点对象核对种类检查。 */
   args.hPixelShader = hVs;
   expect_reject(&args, E_INVALIDARG, "needs kind 0");

   /* 所有拒绝都没有调两段编译。 */
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 0);
   CHECK(d3d12_fake_backend_shader_call_count() == 0);
   CHECK(live_pipeline_states() == 0);

   /* 同一表外深度格式，深度、模板、深度范围测试都关且没有深度偏移：按 vkd3d-proton
    * 不看 DSVFormat，按没有深度模板附件建成，并写出原值。 */
   {
      D3D12DDI_DEPTH_STENCIL_DESC_0095 off = default_depth_stencil_desc();
      D3D12DDI_HDEPTHSTENCILSTATE h_off;
      struct d3d12_pipeline_gfx_info info;

      off.DepthEnable = 0;
      off.DepthWriteMask = 0;
      memset(depth_off_mem, 0, sizeof(depth_off_mem));
      memset(&h_off, 0, sizeof(h_off));
      h_off.pDrvPrivate = depth_off_mem;
      CHECK(d3d12_depth_stencil_state_calc_private_size(device_handle(), &off) >
            0);
      d3d12_depth_stencil_state_create(device_handle(), &off, h_off);
      args = gfx_args(hVs, hNone);
      args.hDepthStencilState = h_off;
      args.DSVFormat = (DXGI_FORMAT)0x7fffffff;
      reset_log();
      CHECK(d3d12_pipeline_create(device_handle(), &args, pipeline_handle(),
                                  rt_pipeline_handle()) == S_OK);
      CHECK(sink_contains("depth format 2147483647 is not a DXGI format this "
                          "driver knows; the depth, stencil and depth bounds "
                          "tests and depth bias are off"));
      CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
      CHECK(info.dsv_format == DXGI_FORMAT_UNKNOWN);
      d3d12_pipeline_destroy(device_handle(), pipeline_handle());
      d3d12_depth_stencil_state_destroy(device_handle(), h_off);
      CHECK(live_pipeline_states() == 0);
   }

   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hPsCbv);
   d3d12_shader_destroy(device_handle(), hCs);
   teardown();
}

/* ---- 6a. 库引用 ------------------------------------------------------------ */

/* 顶层与四种状态对象的库引用都不再拒绝：指向建成的空库里的不存在下标，写一行
 * 原因后仍然建管线并建成。单独一个用例：拒绝那一组末尾"所有拒绝都没有调两段编译"
 * 的计数断言与这里的成功编译互不相干（每组的 setup 会重置假后端）。 */
static void
case_library_references(void)
{
   static _Alignas(16) unsigned char lib_mem[1024];
   static _Alignas(16) unsigned char blend_obj_mem[1024];
   static _Alignas(16) unsigned char raster_obj_mem[1024];
   static _Alignas(16) unsigned char ds_obj_mem[1024];
   static _Alignas(16) unsigned char layout_obj_mem[4096];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINELIBRARY hLibrary;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HSHADER hVs, hVsIn, hNone;
   D3D12DDI_BLEND_DESC_0010 desc;
   D3D12DDI_RASTERIZER_DESC_0102 raster_desc;
   D3D12DDI_DEPTH_STENCIL_DESC_0095 ds_desc;
   D3D12DDIARG_CREATEELEMENTLAYOUT_0010 la;
   D3D12DDI_HBLENDSTATE hb;
   D3D12DDI_HRASTERIZERSTATE hr;
   D3D12DDI_HDEPTHSTENCILSTATE hd;
   D3D12DDI_HELEMENTLAYOUT hl;
   unsigned compiles_before;

   memset(&hNone, 0, sizeof(hNone));
   setup();
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_vs, h_rs, NULL, 0, board_vs_out, 1, &hVs));
   /* 输入布局的用例要一份带两个输入签名的顶点着色器（与元素表对得上）。 */
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_ps, h_rs, pos_in, 2, board_vs_out, 1, &hVsIn));
   hLibrary = create_empty_library(lib_mem, sizeof(lib_mem));

   /* 顶层 LibraryReference：库里没有下标 7，写一行原因（库句柄、下标、哪一段与
    * 键前 8 字节），照普通建管线编译一次并建成。 */
   args = gfx_args(hVs, hNone);
   args.LibraryReference.hLibrary = hLibrary;
   args.LibraryReference.PipelineIndex = 7;
   reset_log();
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), &args) ==
         d3d12_pipeline_gfx_private_size());
   reset_log();
   compiles_before = d3d12_fake_backend_gfx_shader_call_count();
   hPso = pipeline_handle();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso,
                               rt_pipeline_handle()) == S_OK);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == compiles_before + 1);
   CHECK(sink_contains("PipelineIndex 7 not used: the library stores no "
                       "entry"));
   CHECK(sink_contains("the stages are translated and compiled"));
   CHECK(!sink_contains("pipeline library hit"));
   CHECK(live_pipeline_states() == 1);
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);

   /* 混合状态。 */
   desc = default_blend_desc();
   desc.LibraryReference.hLibrary = hLibrary;
   desc.LibraryReference.PipelineIndex = 7;
   memset(&hb, 0, sizeof(hb));
   hb.pDrvPrivate = blend_obj_mem;
   CHECK(d3d12_blend_state_calc_private_size(device_handle(), &desc) > 0 &&
         d3d12_blend_state_calc_private_size(device_handle(), &desc) <=
            sizeof(blend_obj_mem));
   d3d12_blend_state_create(device_handle(), &desc, hb);
   args = gfx_args(hVs, hNone);
   args.hBlendState = hb;
   reset_log();
   hPso = pipeline_handle();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso,
                               rt_pipeline_handle()) == S_OK);
   CHECK(sink_contains("hBlendState=") && sink_contains("PipelineIndex=7"));
   CHECK(!sink_contains("pipeline library hit"));
   CHECK(live_pipeline_states() == 1);
   d3d12_pipeline_destroy(device_handle(), hPso);

   /* 光栅化状态。 */
   raster_desc = default_rasterizer_desc();
   raster_desc.LibraryReference.hLibrary = hLibrary;
   raster_desc.LibraryReference.PipelineIndex = 8;
   memset(&hr, 0, sizeof(hr));
   hr.pDrvPrivate = raster_obj_mem;
   CHECK(d3d12_rasterizer_state_calc_private_size(device_handle(), &raster_desc) >
            0 &&
         d3d12_rasterizer_state_calc_private_size(device_handle(), &raster_desc) <=
            sizeof(raster_obj_mem));
   d3d12_rasterizer_state_create(device_handle(), &raster_desc, hr);
   args = gfx_args(hVs, hNone);
   args.hRasterizerState = hr;
   reset_log();
   hPso = pipeline_handle();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso,
                               rt_pipeline_handle()) == S_OK);
   CHECK(sink_contains("hRasterizerState=") && sink_contains("PipelineIndex=8"));
   CHECK(!sink_contains("pipeline library hit"));
   CHECK(live_pipeline_states() == 1);
   d3d12_pipeline_destroy(device_handle(), hPso);

   /* 深度模板状态。 */
   ds_desc = default_depth_stencil_desc();
   ds_desc.LibraryReference.hLibrary = hLibrary;
   ds_desc.LibraryReference.PipelineIndex = 9;
   memset(&hd, 0, sizeof(hd));
   hd.pDrvPrivate = ds_obj_mem;
   CHECK(d3d12_depth_stencil_state_calc_private_size(device_handle(), &ds_desc) >
            0 &&
         d3d12_depth_stencil_state_calc_private_size(device_handle(), &ds_desc) <=
            sizeof(ds_obj_mem));
   d3d12_depth_stencil_state_create(device_handle(), &ds_desc, hd);
   args = gfx_args(hVs, hNone);
   args.hDepthStencilState = hd;
   reset_log();
   hPso = pipeline_handle();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso,
                               rt_pipeline_handle()) == S_OK);
   CHECK(sink_contains("hDepthStencilState=") &&
         sink_contains("PipelineIndex=9"));
   CHECK(!sink_contains("pipeline library hit"));
   CHECK(live_pipeline_states() == 1);
   d3d12_pipeline_destroy(device_handle(), hPso);

   /* 输入布局。 */
   memset(&la, 0, sizeof(la));
   la.pVertexElements = two_elements;
   la.NumElements = 2;
   la.LibraryReference.hLibrary = hLibrary;
   la.LibraryReference.PipelineIndex = 2;
   CHECK(d3d12_element_layout_calc_private_size(device_handle(), &la) >
            0 &&
         d3d12_element_layout_calc_private_size(device_handle(), &la) <=
            sizeof(layout_obj_mem));
   memset(&hl, 0, sizeof(hl));
   hl.pDrvPrivate = layout_obj_mem;
   d3d12_element_layout_create(device_handle(), &la, hl);
   args = gfx_args(hVsIn, hNone);
   args.hElementLayout = hl;
   reset_log();
   hPso = pipeline_handle();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso,
                               rt_pipeline_handle()) == S_OK);
   CHECK(sink_contains("hElementLayout=") && sink_contains("PipelineIndex=2"));
   CHECK(!sink_contains("pipeline library hit"));
   CHECK(live_pipeline_states() == 1);
   d3d12_pipeline_destroy(device_handle(), hPso);

   d3d12_blend_state_destroy(device_handle(), hb);
   d3d12_rasterizer_state_destroy(device_handle(), hr);
   d3d12_depth_stencil_state_destroy(device_handle(), hd);
   d3d12_element_layout_destroy(device_handle(), hl);
   d3d12_pipeline_library_destroy(device_handle(), hLibrary);
   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hVsIn);
   teardown();
}

/* ---- 6b. 空附件、深度格式与多重采样 ------------------------------------------ */

/* 建一次并要求成功，返回编译调用的记录（假后端的最后一次 gfx_shader:compile）。 */
static const struct d3d12_fake_backend_gfx_shader_call *
build_ok(D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
         struct d3d12_pipeline_gfx_info *info)
{
   const struct d3d12_fake_backend_gfx_shader_call *call = NULL;
   int i;

   reset_log();
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), args) > 0);
   CHECK(d3d12_pipeline_create(device_handle(), args, pipeline_handle(),
                               rt_pipeline_handle()) == S_OK);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, info));
   for (i = d3d12_fake_backend_gfx_shader_call_count() - 1; i >= 0; i--) {
      call = d3d12_fake_backend_gfx_shader_call(i);
      if (strcmp(call->name, "gfx_shader:compile") == 0)
         break;
      call = NULL;
   }
   CHECK(call != NULL);
   return call;
}

/* 按 vkd3d-proton 的渲染目标与深度格式两段（libs/vkd3d/state.c）：
 *   - RTVFormats={UNKNOWN, R8G8B8A8_UNORM}：槽 0 是空附件，个数仍是 2；
 *   - 没有像素着色器、RTVFormats[0]=BC1_UNORM（开发板 gfx_reject/rt_format 一项）：
 *     建成，槽 0 当空附件；RTVFormats[0]=R8G8B8A8_UNORM（开发板实测 28）：声明的
 *     格式记 28，改记的格式是 UNKNOWN；
 *   - 有像素着色器、RTVFormats[0]=D32_FLOAT：在表内而没有颜色格式，当空附件；
 *   - 颜色附件位被清掉的 R8G8B8A8_UNORM：当空附件；
 *   - R8G8B8A8_TYPELESS、B8G8R8X8_UNORM：建成，编译收到的是同一个取值，空附件
 *     掩码为 0；R24G8_TYPELESS 作渲染目标没有颜色附件位，当空附件；
 *   - DSVFormat=R32G32B32A32_FLOAT：按没有深度模板附件建成；R24G8_TYPELESS 作
 *     DSV：深度与模板两面；
 *   - SampleDesc.Count=4，Quality 取 0、0xFFFFFFFF、0xFFFFFFFE：建成，编译与摘要
 *     的采样数是 4。 */
static void
case_null_attachments(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   const struct d3d12_fake_backend_gfx_shader_call *call;
   struct d3d12_pipeline_gfx_info info;
   D3D12DDI_HSHADER hVs, hPs, hNone;
   static const unsigned qualities[] = { 0u, 0xffffffffu, 0xfffffffeu };
   unsigned q;

   memset(&hNone, 0, sizeof(hNone));
   setup();
   CHECK(create_board_vertex_shader(&hVs));
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hPs));

   args = gfx_args(hVs, hPs);
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 2;
   args.RTVFormats[0] = DXGI_FORMAT_UNKNOWN;
   args.RTVFormats[1] = DXGI_FORMAT_R8G8B8A8_UNORM;
   call = build_ok(&args, &info);
   CHECK(info.render_target_count == 2);
   CHECK(info.null_attachment_mask == 0x1);
   CHECK(info.render_target_formats[0] == DXGI_FORMAT_UNKNOWN);
   CHECK(info.render_target_formats[1] == DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(info.declared_render_target_formats[0] == DXGI_FORMAT_UNKNOWN);
   CHECK(info.declared_render_target_formats[1] == DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(info.blend.attachments[0].color_write_mask == 0);
   CHECK(call != NULL && call->render_target_count == 2 &&
         call->render_target_formats[0] == DXGI_FORMAT_UNKNOWN &&
         call->render_target_formats[1] == DXGI_FORMAT_R8G8B8A8_UNORM);
   d3d12_pipeline_destroy(device_handle(), pipeline_handle());

   /* 没有像素着色器：BC1_UNORM 照建，槽 0 当空附件。 */
   args = gfx_args(hVs, hNone);
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_BC1_UNORM;
   call = build_ok(&args, &info);
   CHECK(info.null_attachment_mask == 0x1);
   CHECK(info.declared_render_target_formats[0] == DXGI_FORMAT_BC1_UNORM);
   CHECK(call != NULL && call->render_target_formats[0] == DXGI_FORMAT_UNKNOWN);
   d3d12_pipeline_destroy(device_handle(), pipeline_handle());

   /* 没有像素着色器（开发板实测：NumRenderTargets=1、RTVFormats[0]=28）：声明的
    * 格式原样记 28，改记的格式是 UNKNOWN，空附件掩码 0x1，编译收到 UNKNOWN。 */
   args = gfx_args(hVs, hNone);
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   call = build_ok(&args, &info);
   CHECK(info.render_target_count == 1);
   CHECK(info.declared_render_target_formats[0] == DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(info.render_target_formats[0] == DXGI_FORMAT_UNKNOWN);
   CHECK(info.null_attachment_mask == 0x1);
   CHECK(call != NULL && call->render_target_formats[0] == DXGI_FORMAT_UNKNOWN);
   d3d12_pipeline_destroy(device_handle(), pipeline_handle());

   /* 有像素着色器：D32_FLOAT 没有颜色格式（在表内），当空附件并写一行。 */
   args = gfx_args(hVs, hPs);
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_D32_FLOAT;
   call = build_ok(&args, &info);
   CHECK(info.null_attachment_mask == 0x1);
   CHECK(sink_contains("render target 0 format 40 has no color format, it is "
                       "treated as a null attachment"));
   d3d12_pipeline_destroy(device_handle(), pipeline_handle());

   /* 颜色附件位被清掉：当空附件。随后恢复特性位。 */
   d3d12_fake_backend_set_format_features(
      D3D12_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT, 0, 0,
      D3D12_FAKE_BACKEND_FORMAT_SAMPLES);
   args = gfx_args(hVs, hPs);
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   call = build_ok(&args, &info);
   CHECK(info.null_attachment_mask == 0x1);
   CHECK(sink_contains("is not supported as a render target"));
   d3d12_pipeline_destroy(device_handle(), pipeline_handle());
   d3d12_fake_backend_set_format_features(
      D3D12_FAKE_BACKEND_FORMAT_OPTIMAL |
         D3D12_FORMAT_FEATURE_COLOR_ATTACHMENT |
         D3D12_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT,
      D3D12_FAKE_BACKEND_FORMAT_LINEAR, D3D12_FAKE_BACKEND_FORMAT_BUFFER,
      D3D12_FAKE_BACKEND_FORMAT_SAMPLES);

   /* 三种格式在校验与编译两处得到同一结果（绘制一侧的同一核对在
    * d3d12_draw_panvk_cases.c，经 d3d12_panvk_rtv_vk_format）。假后端的格式能力
    * 对所有格式报同一组位，R24G8_TYPELESS 因此按能作颜色附件交下，真后端上没有
    * 颜色附件位，按空附件处理。 */
   args = gfx_args(hVs, hPs);
   args.NumRenderTargets = 3;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_TYPELESS;
   args.RTVFormats[1] = DXGI_FORMAT_B8G8R8X8_UNORM;
   args.RTVFormats[2] = DXGI_FORMAT_R24G8_TYPELESS;
   args.DSVFormat = DXGI_FORMAT_R24G8_TYPELESS;
   call = build_ok(&args, &info);
   CHECK(info.null_attachment_mask == 0);
   CHECK(call != NULL &&
         call->render_target_formats[0] == DXGI_FORMAT_R8G8B8A8_TYPELESS &&
         call->render_target_formats[1] == DXGI_FORMAT_B8G8R8X8_UNORM &&
         call->render_target_formats[2] == DXGI_FORMAT_R24G8_TYPELESS);
   CHECK(info.dsv_format == DXGI_FORMAT_R24G8_TYPELESS);
   d3d12_pipeline_destroy(device_handle(), pipeline_handle());

   /* 深度格式不能作深度模板目标：按没有深度模板附件建成，深度测试关掉。 */
   args = gfx_args(hVs, hNone);
   args.DSVFormat = DXGI_FORMAT_R32G32B32A32_FLOAT;
   call = build_ok(&args, &info);
   CHECK(info.dsv_format == DXGI_FORMAT_UNKNOWN);
   CHECK(info.depth_stencil.depth_test_enable == false);
   CHECK(sink_contains("depth format 2 is not bindable as a depth stencil "
                       "target, it is treated as no depth stencil attachment"));
   d3d12_pipeline_destroy(device_handle(), pipeline_handle());

   /* 4 采样，三种 Quality：都建成，Quality 不校验。 */
   for (q = 0; q < sizeof(qualities) / sizeof(qualities[0]); q++) {
      args = gfx_args(hVs, hPs);
      args.NumRenderTargets = 1;
      args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
      args.SampleDesc.Count = 4;
      args.SampleDesc.Quality = qualities[q];
      call = build_ok(&args, &info);
      CHECK(info.sample_count == 4 && info.sample_quality == qualities[q]);
      CHECK(call != NULL && call->sample_count == 4);
      d3d12_pipeline_destroy(device_handle(), pipeline_handle());
   }

   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hPs);
   teardown();
}

/* ---- 6c. 光栅化：深度钳制与线光栅化结构 ------------------------------------ */

/* 换一个光栅化状态对象（私有内存同一块）。 */
static void
replace_rasterizer(const D3D12DDI_RASTERIZER_DESC_0102 *desc)
{
   d3d12_rasterizer_state_destroy(device_handle(), h_raster);
   memset(rasterizer_mem, 0, sizeof(rasterizer_mem));
   d3d12_rasterizer_state_create(device_handle(), desc, h_raster);
}

/* 按 vkd3d-proton：两种 DepthClipEnable 下深度钳制都为真；线光栅化结构在拓扑
 * 是线、或拓扑是三角形而填充模式是线框时挂，实心三角形与点不挂；
 * ALPHA_ANTIALIASED 的三角形与线管线都建成（退回缺省线）。
 * 交给后端编译的 wireframe 一位：FillMode 为 WIREFRAME（2）时为真，SOLID（3）与
 * D3D12DDI_FILL_MODE 之外的取值 0、4（翻译退回 FILL）时为假。 */
static void
case_line_state(void)
{
   static const struct {
      unsigned fill;
      unsigned line_mode;
      unsigned depth_clip;
      unsigned topology;
      bool line_state;
   } cases[] = {
      { 3, 0, 1, D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, false },
      { 3, 0, 0, D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, false },
      { 2, 3, 1, D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, true },
      { 2, 0, 1, D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED, true },
      { 3, 2, 1, D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_LINE, true },
      { 3, 0, 1, D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT, false },
      { 3, 1, 1, D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, false },
      { 3, 1, 1, D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_LINE, true },
      { 0, 0, 1, D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, false },
      { 4, 0, 1, D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, false },
   };
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   struct d3d12_pipeline_gfx_info info;
   D3D12DDI_HSHADER hVs, hNone;
   unsigned i;

   memset(&hNone, 0, sizeof(hNone));
   setup();
   CHECK(create_board_vertex_shader(&hVs));
   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      D3D12DDI_RASTERIZER_DESC_0102 desc = default_rasterizer_desc();

      desc.FillMode = (D3D12DDI_FILL_MODE)cases[i].fill;
      desc.LineRasterizationMode =
         (D3D12DDI_LINE_RASTERIZATION_MODE)cases[i].line_mode;
      desc.DepthClipEnable = cases[i].depth_clip;
      replace_rasterizer(&desc);
      args = gfx_args(hVs, hNone);
      args.PrimitiveTopologyType =
         (D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE)cases[i].topology;
      build_ok(&args, &info);
      {
         const int n = d3d12_fake_backend_gfx_shader_call_count();
         const struct d3d12_fake_backend_gfx_shader_call *compile =
            n > 0 ? d3d12_fake_backend_gfx_shader_call(n - 1) : NULL;

         CHECK(compile != NULL &&
               strcmp(compile->name, "gfx_shader:compile") == 0 &&
               compile->wireframe == (cases[i].fill == 2));
      }
      CHECK(info.raster.depth_clamp_enable == true);
      CHECK(info.raster.depth_clip_enable == (cases[i].depth_clip != 0));
      CHECK(info.raster.line_rasterization_state == cases[i].line_state);
      if (cases[i].line_mode == 1)
         CHECK(info.raster.line_rasterization_mode ==
               D3D12_VK_LINE_RASTERIZATION_MODE_DEFAULT);
      d3d12_pipeline_destroy(device_handle(), pipeline_handle());
   }
   d3d12_shader_destroy(device_handle(), hVs);
   teardown();
}

/* ---- 6d. 内部设备的图形能力 ------------------------------------------------- */

/* 假后端的图形能力换成缺一项的一组：线框缺 fillModeNonSolid、逻辑运算缺 logicOp、
 * 独立混合缺 independentBlend 时建管线状态回 E_NOTIMPL 并写原因；后端没有这一项
 * 时回 E_FAIL。缺能力而没有用到的写法照建。 */
static void
case_gfx_caps(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   struct d3d12_pipeline_gfx_info info;
   struct d3d12_gfx_caps caps;
   D3D12DDI_HSHADER hVs, hPs, hNone;

   memset(&hNone, 0, sizeof(hNone));
   setup();
   CHECK(create_board_vertex_shader(&hVs));
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hPs));

   /* 线框：缺 fillModeNonSolid 时拒绝，实心照建。 */
   caps = d3d12_fake_backend_default_gfx_caps();
   caps.fill_mode_non_solid = false;
   d3d12_fake_backend_set_gfx_caps(&caps);
   {
      D3D12DDI_RASTERIZER_DESC_0102 desc = default_rasterizer_desc();

      desc.FillMode = D3D12DDI_FILL_MODE_WIREFRAME;
      replace_rasterizer(&desc);
      args = gfx_args(hVs, hNone);
      args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
      reset_log();
      CHECK(d3d12_pipeline_create(device_handle(), &args, pipeline_handle(),
                                  rt_pipeline_handle()) == E_NOTIMPL);
      CHECK(sink_contains("needs the fillModeNonSolid feature"));
      CHECK(live_pipeline_states() == 0);
      desc.FillMode = D3D12DDI_FILL_MODE_SOLID;
      replace_rasterizer(&desc);
      build_ok(&args, &info);
      d3d12_pipeline_destroy(device_handle(), pipeline_handle());
   }

   /* 逻辑运算：缺 logicOp 时拒绝。 */
   caps = d3d12_fake_backend_default_gfx_caps();
   caps.logic_op = false;
   d3d12_fake_backend_set_gfx_caps(&caps);
   {
      D3D12DDI_BLEND_DESC_0010 desc = default_blend_desc();

      desc.RenderTarget[0].LogicOpEnable = 1;
      d3d12_blend_state_destroy(device_handle(), h_blend);
      memset(blend_mem, 0, sizeof(blend_mem));
      d3d12_blend_state_create(device_handle(), &desc, h_blend);
      args = gfx_args(hVs, hPs);
      args.NumRenderTargets = 1;
      args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UINT;
      reset_log();
      CHECK(d3d12_pipeline_create(device_handle(), &args, pipeline_handle(),
                                  rt_pipeline_handle()) == E_NOTIMPL);
      CHECK(sink_contains("needs the logicOp feature"));
   }

   /* 独立混合：缺 independentBlend 时两个附件不同拒绝。 */
   caps = d3d12_fake_backend_default_gfx_caps();
   caps.independent_blend = false;
   d3d12_fake_backend_set_gfx_caps(&caps);
   {
      D3D12DDI_BLEND_DESC_0010 desc = default_blend_desc();

      desc.IndependentBlendEnable = 1;
      desc.RenderTarget[1].BlendEnable = 1;
      desc.RenderTarget[1].SrcBlend = 5;
      d3d12_blend_state_destroy(device_handle(), h_blend);
      memset(blend_mem, 0, sizeof(blend_mem));
      d3d12_blend_state_create(device_handle(), &desc, h_blend);
      args = gfx_args(hVs, hPs);
      args.NumRenderTargets = 2;
      args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
      args.RTVFormats[1] = DXGI_FORMAT_R8G8B8A8_UNORM;
      reset_log();
      CHECK(d3d12_pipeline_create(device_handle(), &args, pipeline_handle(),
                                  rt_pipeline_handle()) == E_NOTIMPL);
      CHECK(sink_contains("needs the independentBlend feature"));
   }
   d3d12_fake_backend_set_gfx_caps(NULL);
   CHECK(live_pipeline_states() == 0);

   /* 后端表没有图形能力一项：回 E_FAIL 并写原因，不调编译。表换成一份去掉这一项
    * 的副本，用完换回。 */
   {
      const struct d3d12_device_backend *saved = dev_mem.backend;
      struct d3d12_device_backend no_caps = *saved;
      int before = d3d12_fake_backend_gfx_shader_call_count();
      D3D12DDI_RASTERIZER_DESC_0102 desc = default_rasterizer_desc();

      replace_rasterizer(&desc);
      no_caps.gfx_caps = NULL;
      dev_mem.backend = &no_caps;
      args = gfx_args(hVs, hNone);
      reset_log();
      CHECK(d3d12_pipeline_create(device_handle(), &args, pipeline_handle(),
                                  rt_pipeline_handle()) == E_FAIL);
      CHECK(sink_contains("has no graphics capabilities"));
      CHECK(sink_contains("gfx_caps entry missing"));
      CHECK(d3d12_fake_backend_gfx_shader_call_count() == before);
      CHECK(live_pipeline_states() == 0);
      dev_mem.backend = saved;
   }

   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hPs);
   teardown();
}

/* ---- 6e. 顶点输入到 32 个槽与 32 个属性 ------------------------------------ */

/* D3D12 的输入装配有 32 个槽（D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT）、顶点
 * 着色器有 32 个输入寄存器（D3D12_VS_INPUT_REGISTER_COUNT）。能力取假后端的缺省值
 * （PanVK 在 v10 上报的 32 个绑定与 32 个属性）：
 *   - 32 个元素、槽 0～31 各一个、寄存器 0～31：翻成 32 条绑定与 32 条属性，
 *     绑定号即槽号；
 *   - 用到槽 32 的元素表：合法性规则拒绝，原因写出槽号与上限；
 *   - 两个元素放在槽 30 与 31 的输入布局：整条图形管线状态建成，两条绑定的
 *     绑定号是 30 与 31。 */
static void
case_vertex_input_32(void)
{
   D3D12DDIARG_INPUT_ELEMENT_DESC elements[32];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[32];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDIARG_CREATEELEMENTLAYOUT_0010 layout_args;
   struct d3d12_gfx_caps caps = d3d12_fake_backend_default_gfx_caps();
   struct d3d12_vk_vertex_input out;
   struct d3d12_pipeline_gfx_info info;
   D3D12DDI_HELEMENTLAYOUT hLayout;
   D3D12DDI_HSHADER hVs, hNone;
   char reason[D3D12_ELEMENT_LAYOUT_REASON_MAX];
   unsigned i;

   memset(&hNone, 0, sizeof(hNone));
   setup();
   memset(elements, 0, sizeof(elements));
   memset(signature, 0, sizeof(signature));
   for (i = 0; i < 32; i++) {
      elements[i].InputSlot = i;
      elements[i].AlignedByteOffset = 0;
      elements[i].Format = DXGI_FORMAT_R32_FLOAT;
      elements[i].InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
      elements[i].InputRegister = i;
      signature_entry(&signature[i], 0, i, 0x1);
   }
   CHECK(caps.vertex_input.max_bindings == 32 &&
         caps.vertex_input.max_attributes == 32);
   CHECK(d3d12_vertex_input_translate(elements, 32, signature, 32, NULL,
                                      0xffffffffu, &caps.vertex_input,
                                      &out) == NULL);
   CHECK(out.binding_count == 32 && out.attribute_count == 32);
   CHECK(out.bindings[31].binding == 31);
   CHECK(out.attributes[31].location == 31 && out.attributes[31].binding == 31);

   /* 槽 32：越过 D3D12 的 32 个槽。 */
   elements[0].InputSlot = 32;
   reason[0] = '\0';
   CHECK(d3d12_element_layout_validate(elements, 1, reason, sizeof(reason)) !=
         NULL);
   CHECK(strstr(reason, "elements[0].InputSlot=32 is not below 32") != NULL);
   elements[0].InputSlot = 0;

   /* 整条管线：两元素布局放在槽 30 与 31。 */
   memset(two_elements, 0, sizeof(two_elements));
   two_elements[0].InputSlot = 30;
   two_elements[0].Format = DXGI_FORMAT_R32G32B32_FLOAT;
   two_elements[0].InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   two_elements[0].InputRegister = 0;
   two_elements[1].InputSlot = 31;
   two_elements[1].Format = DXGI_FORMAT_R32G32_FLOAT;
   two_elements[1].InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   two_elements[1].InputRegister = 1;
   memset(&layout_args, 0, sizeof(layout_args));
   layout_args.pVertexElements = two_elements;
   layout_args.NumElements = 2;
   d3d12_element_layout_destroy(device_handle(), h_layout);
   memset(layout_mem, 0, sizeof(layout_mem));
   memset(&hLayout, 0, sizeof(hLayout));
   hLayout.pDrvPrivate = layout_mem;
   d3d12_element_layout_create(device_handle(), &layout_args, hLayout);
   h_layout = hLayout;

   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_vs, h_rs, pos_in, 2, board_vs_out, 1, &hVs));
   args = gfx_args(hVs, hNone);
   args.hElementLayout = h_layout;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   build_ok(&args, &info);
   CHECK(info.vertex_input.binding_count == 2);
   CHECK(info.vertex_input.bindings[0].binding == 30 &&
         info.vertex_input.bindings[1].binding == 31);
   CHECK(info.vertex_input.attribute_count == 2);
   d3d12_pipeline_destroy(device_handle(), pipeline_handle());
   d3d12_shader_destroy(device_handle(), hVs);
   teardown();
}

/* ---- 6f. 顶点输入格式能力与建管线一致 --------------------------------------- */

/* 微软格式支持表 Input Assembler Vertex Buffer 一行允许的 47 个取值（FL11_0 与
 * FL12_0 两份一致：44 个 required 加 B5G6R5_UNORM、B5G5R5A1_UNORM、B4G4R4A4_UNORM
 * 3 个 optional），按 DXGI 取值升序；另五个不在允许表里的取值（29
 * R8G8B8A8_UNORM_SRGB、65 A8_UNORM、67 R9G9B9E5_SHAREDEXP、68
 * R8G8_B8G8_UNORM、70 BC1_TYPELESS）。建管线时被读取元素的顶点缓冲能力逐元素
 * 经 d3d12_format_vertex_buffer_supported 算掩码，与 pfnCheckFormatSupport 的
 * VERTEX_BUFFER 位同一判定：
 *   - 假后端的缓冲特性含 VERTEX_BUFFER（D3D12_FAKE_BACKEND_FORMAT_BUFFER 是
 *     0x40）时，47 个允许格式各建一份单元素管线状态都 S_OK，29、65、67 三份各
 *     回 E_NOTIMPL 且各有一行原因（三份都有元素字节数而取数格式不在允许表，
 *     能力位为 0）；
 *   - 68 与 70 没有元素字节数（格式表没有 68 的行，70 是无类型行），元素字节
 *     数先于能力位判，两份各回 E_INVALIDARG 且有一行原因，与特性位无关；
 *   - 缓冲特性不含 VERTEX_BUFFER 时 47 个都 E_NOTIMPL；
 *   - 同一组格式经 d3d12_format_check_support 回答的 VERTEX_BUFFER 位与建成
 *     与否逐个相同。 */
static const DXGI_FORMAT vertex_input_ok_formats[] = {
   DXGI_FORMAT_R32G32B32A32_FLOAT,
   DXGI_FORMAT_R32G32B32A32_UINT,
   DXGI_FORMAT_R32G32B32A32_SINT,
   DXGI_FORMAT_R32G32B32_FLOAT,
   DXGI_FORMAT_R32G32B32_UINT,
   DXGI_FORMAT_R32G32B32_SINT,
   DXGI_FORMAT_R16G16B16A16_FLOAT,
   DXGI_FORMAT_R16G16B16A16_UNORM,
   DXGI_FORMAT_R16G16B16A16_UINT,
   DXGI_FORMAT_R16G16B16A16_SNORM,
   DXGI_FORMAT_R16G16B16A16_SINT,
   DXGI_FORMAT_R32G32_FLOAT,
   DXGI_FORMAT_R32G32_UINT,
   DXGI_FORMAT_R32G32_SINT,
   DXGI_FORMAT_R10G10B10A2_UNORM,
   DXGI_FORMAT_R10G10B10A2_UINT,
   DXGI_FORMAT_R11G11B10_FLOAT,
   DXGI_FORMAT_R8G8B8A8_UNORM,
   DXGI_FORMAT_R8G8B8A8_UINT,
   DXGI_FORMAT_R8G8B8A8_SNORM,
   DXGI_FORMAT_R8G8B8A8_SINT,
   DXGI_FORMAT_R16G16_FLOAT,
   DXGI_FORMAT_R16G16_UNORM,
   DXGI_FORMAT_R16G16_UINT,
   DXGI_FORMAT_R16G16_SNORM,
   DXGI_FORMAT_R16G16_SINT,
   DXGI_FORMAT_R32_FLOAT,
   DXGI_FORMAT_R32_UINT,
   DXGI_FORMAT_R32_SINT,
   DXGI_FORMAT_R8G8_UNORM,
   DXGI_FORMAT_R8G8_UINT,
   DXGI_FORMAT_R8G8_SNORM,
   DXGI_FORMAT_R8G8_SINT,
   DXGI_FORMAT_R16_FLOAT,
   DXGI_FORMAT_R16_UNORM,
   DXGI_FORMAT_R16_UINT,
   DXGI_FORMAT_R16_SNORM,
   DXGI_FORMAT_R16_SINT,
   DXGI_FORMAT_R8_UNORM,
   DXGI_FORMAT_R8_UINT,
   DXGI_FORMAT_R8_SNORM,
   DXGI_FORMAT_R8_SINT,
   DXGI_FORMAT_B5G6R5_UNORM,
   DXGI_FORMAT_B5G5R5A1_UNORM,
   DXGI_FORMAT_B8G8R8A8_UNORM,
   DXGI_FORMAT_B8G8R8X8_UNORM,
   DXGI_FORMAT_B4G4R4A4_UNORM,
};

/* 不在允许表里、但有元素字节数的取值：元素字节检查通过，取数格式不在允许表，
 * 能力位为 0，建管线回 E_NOTIMPL（各有一行原因）。 */
static const DXGI_FORMAT vertex_input_bad_formats[] = {
   DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
   DXGI_FORMAT_A8_UNORM,
   DXGI_FORMAT_R9G9B9E5_SHAREDEXP,
};

/* 没有元素字节数的取值（R8G8_B8G8_UNORM 在格式表里没有行，BC1_TYPELESS 是
 * 无类型行）：元素字节数先于顶点缓冲能力位判，被读取元素同样以 E_INVALIDARG
 * 一类拒绝。 */
static const DXGI_FORMAT vertex_input_nobyte_formats[] = {
   DXGI_FORMAT_R8G8_B8G8_UNORM,
   DXGI_FORMAT_BC1_TYPELESS,
};

/* 建一份单元素管线状态：格式 f 放在槽 0、寄存器 0，返回建管线的返回码。每份
 * 布局用同一块私有内存先后建成，建成即拆。 */
static HRESULT
build_one_element_pipeline(D3D12DDI_HSHADER hVs, DXGI_FORMAT f)
{
   D3D12DDIARG_INPUT_ELEMENT_DESC elements[1];
   D3D12DDIARG_CREATEELEMENTLAYOUT_0010 layout_args;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HELEMENTLAYOUT hLayout;
   D3D12DDI_HSHADER hNone;
   HRESULT hr;

   memset(&hNone, 0, sizeof(hNone));
   memset(elements, 0, sizeof(elements));
   elements[0].InputSlot = 0;
   elements[0].AlignedByteOffset = 0;
   elements[0].Format = f;
   elements[0].InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   elements[0].InstanceDataStepRate = 0;
   elements[0].InputRegister = 0;
   memset(&layout_args, 0, sizeof(layout_args));
   layout_args.pVertexElements = elements;
   layout_args.NumElements = 1;
   d3d12_element_layout_destroy(device_handle(), h_layout);
   memset(layout_mem, 0, sizeof(layout_mem));
   memset(&hLayout, 0, sizeof(hLayout));
   hLayout.pDrvPrivate = layout_mem;
   d3d12_element_layout_create(device_handle(), &layout_args, hLayout);
   h_layout = hLayout;

   args = gfx_args(hVs, hNone);
   args.hElementLayout = h_layout;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   reset_log();
   hr = d3d12_pipeline_create(device_handle(), &args, pipeline_handle(),
                              rt_pipeline_handle());
   if (hr == S_OK)
      d3d12_pipeline_destroy(device_handle(), pipeline_handle());
   return hr;
}

/* pfnCheckFormatSupport 的 VERTEX_BUFFER 位。建管线用的测试设备的适配器是假的
 * 指针（create_device 里的 0x55667788，只建管线不读适配器），这里另用一台只带
 * 后端表与架构表、没有适配器的静态设备查支持位（同 d3d12_format_support_test
 * 的做法），三类视频判定按没有硬件事实回答。 */
static UINT
vertex_buffer_bit_of(DXGI_FORMAT f)
{
   static struct d3d12_device fmt_dev;
   static D3D12DDI_HDEVICE h;
   UINT bits = 0;

   memset(&fmt_dev, 0, sizeof(fmt_dev));
   fmt_dev.backend = d3d12_fake_backend_table();
   fmt_dev.arch_funcs = d3d12_arch_get(D3D12_ARCH_V10);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = &fmt_dev;
   d3d12_format_check_support(h, f, &bits);
   return bits;
}

/* 一组格式的两处核对：建管线的返回码按 want 逐个相同（拒绝的各有一行 reason
 * 原因），check_support 的 VERTEX_BUFFER 位与建成与否逐个相同，失败时打印
 * 格式取值。 */
static void
check_vertex_input_formats(D3D12DDI_HSHADER hVs, const DXGI_FORMAT *formats,
                           unsigned count, HRESULT want, const char *phase,
                           const char *reason)
{
   unsigned i;

   for (i = 0; i < count; i++) {
      bool vb_bit, built;
      HRESULT hr;

      hr = build_one_element_pipeline(hVs, formats[i]);
      if (hr != want) {
         printf("  format %u (phase %s): pipeline hr 0x%08lx, want 0x%08lx\n",
                (unsigned)formats[i], phase, (unsigned long)hr,
                (unsigned long)want);
      }
      CHECK(hr == want);
      if (FAILED(want))
         CHECK(sink_contains(reason));
      vb_bit = (vertex_buffer_bit_of(formats[i]) &
                D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER) != 0;
      built = hr == S_OK;
      if (vb_bit != built) {
         printf("  format %u (phase %s): check_support vertex buffer %d, "
                "pipeline hr 0x%08lx\n",
                (unsigned)formats[i], phase, vb_bit ? 1 : 0,
                (unsigned long)hr);
      }
      CHECK(vb_bit == built);
   }
}

static void
case_vertex_input_format_caps(void)
{
   D3D12DDI_HSHADER hVs;

   setup();
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_vs, h_rs, pos_in, 2, board_vs_out, 1, &hVs));

   /* 假后端的缓冲特性含 VERTEX_BUFFER：允许的 47 个建成，表外的 29、65、67 各
    * 拒绝，没有元素字节数的 68、70 以 E_INVALIDARG 一类拒绝（字节检查先于能力
    * 位）。 */
   check_vertex_input_formats(hVs, vertex_input_ok_formats,
                              sizeof(vertex_input_ok_formats) /
                                 sizeof(vertex_input_ok_formats[0]),
                              S_OK, "vertex buffer supported", NULL);
   check_vertex_input_formats(hVs, vertex_input_bad_formats,
                              sizeof(vertex_input_bad_formats) /
                                 sizeof(vertex_input_bad_formats[0]),
                              E_NOTIMPL, "vertex buffer supported",
                              "D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER");
   check_vertex_input_formats(hVs, vertex_input_nobyte_formats,
                              sizeof(vertex_input_nobyte_formats) /
                                 sizeof(vertex_input_nobyte_formats[0]),
                              E_INVALIDARG, "vertex buffer supported",
                              "has no element byte count");

   /* 缓冲特性不含 VERTEX_BUFFER：允许的 47 个都拒绝，两处回答仍一致。 */
   d3d12_fake_backend_set_format_features(
      D3D12_FAKE_BACKEND_FORMAT_OPTIMAL |
         D3D12_FORMAT_FEATURE_COLOR_ATTACHMENT |
         D3D12_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT,
      D3D12_FAKE_BACKEND_FORMAT_LINEAR, 0, D3D12_FAKE_BACKEND_FORMAT_SAMPLES);
   check_vertex_input_formats(hVs, vertex_input_ok_formats,
                              sizeof(vertex_input_ok_formats) /
                                 sizeof(vertex_input_ok_formats[0]),
                              E_NOTIMPL, "no vertex buffer feature",
                              "D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER");

   /* 恢复缺省特性位，着色器对象交回。 */
   d3d12_fake_backend_set_format_features(
      D3D12_FAKE_BACKEND_FORMAT_OPTIMAL |
         D3D12_FORMAT_FEATURE_COLOR_ATTACHMENT |
         D3D12_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT,
      D3D12_FAKE_BACKEND_FORMAT_LINEAR, D3D12_FAKE_BACKEND_FORMAT_BUFFER,
      D3D12_FAKE_BACKEND_FORMAT_SAMPLES);
   d3d12_shader_destroy(device_handle(), hVs);
   teardown();
   printf("vertex input caps: %u allowed formats and %u outside the table "
          "match the VERTEX_BUFFER bit\n",
          (unsigned)(sizeof(vertex_input_ok_formats) /
                     sizeof(vertex_input_ok_formats[0])),
          (unsigned)(sizeof(vertex_input_bad_formats) /
                        sizeof(vertex_input_bad_formats[0]) +
                     sizeof(vertex_input_nobyte_formats) /
                        sizeof(vertex_input_nobyte_formats[0])));
}

/* ---- 7. 计算路径经同一入口 -------------------------------------------------- */

static void
case_compute_still_builds(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hCs;
   struct d3d12_pipeline_info info;

   setup();
   CHECK(create_shader(5, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY],
                       shader_vs, h_rs, NULL, 0, NULL, 0, &hCs));
   memset(&args, 0, sizeof(args));
   args.hComputeShader = hCs;
   args.hRootSignature = h_rs;
   args.SampleMask = 0xffffffff;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.NodeMask = 1;

   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_contains("created: CS sm 6.0, hash"));
   CHECK(live_pipeline_states() == 1);
   CHECK(d3d12_fake_backend_shader_call_count() == 1);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 0);
   CHECK(d3d12_pipeline_get_info((const struct d3d12_pipeline *)pso_mem, &info));
   CHECK(info.program_version == 0x00050060u);
   CHECK(info.workgroup[0] == 8 && info.workgroup[1] == 8 &&
         info.workgroup[2] == 1);
   CHECK(info.shared_size == 1024);

   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   d3d12_shader_destroy(device_handle(), hCs);
   teardown();
}

/* ---- 8. DXBC 的两段建成管线 ------------------------------------------------- */

/* 用 DXBC 语料的 DDI 形式（令牌流与语料保存的签名条目）建一个顶点或像素着色器
 * 对象。成功返回 1，失败返回 0。 */
static int
create_shader_dxbc(unsigned kind, const struct d3d12_dxbc_corpus_entry *entry,
                   unsigned char *memory, D3D12DDI_HROOTSIGNATURE hRootSignature,
                   D3D12DDI_HSHADER *out)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 inputs[4];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 outputs[4];
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDI_HSHADER hShader;
   SIZE_T size;
   int errors_before = d3d12_fake_rt_error_count(&rt);

   memset(inputs, 0, sizeof(inputs));
   memset(outputs, 0, sizeof(outputs));
   if (entry->input_count > 0)
      memcpy(inputs, entry->input_signature,
             entry->input_count * sizeof(D3D12DDIARG_SIGNATURE_ENTRY_0012));
   if (entry->output_count > 0)
      memcpy(outputs, entry->output_signature,
             entry->output_count * sizeof(D3D12DDIARG_SIGNATURE_ENTRY_0012));
   memset(&sig, 0, sizeof(sig));
   sig.pInputSignature = inputs;
   sig.NumInputSignatureEntries = entry->input_count;
   sig.pOutputSignature = outputs;
   sig.NumOutputSignatureEntries = entry->output_count;

   memset(&args, 0, sizeof(args));
   args.hRootSignature = hRootSignature;
   args.pShaderCode = (const UINT *)entry->token;
   args.IOSignatures.Standard = &sig;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.LibraryReference.PipelineIndex = 0;
   memcpy(args.ShaderCodeHash.Hash, shader_hash, sizeof(shader_hash));

   size = d3d12_shader_calc_private_size(device_handle(), &args);
   if (size == 0 || size > 8192)
      return 0;
   memset(memory, 0, 8192);
   memset(&hShader, 0, sizeof(hShader));
   hShader.pDrvPrivate = memory;
   if (kind == D3D12_DXIL_SHADER_VERTEX)
      d3d12_shader_create_vertex(device_handle(), &args, hShader);
   else if (kind == D3D12_DXIL_SHADER_PIXEL)
      d3d12_shader_create_pixel(device_handle(), &args, hShader);
   else if (kind == D3D12_DXIL_SHADER_GEOMETRY)
      d3d12_shader_create_geometry(device_handle(), &args, hShader);
   else
      return 0;
   if (out != NULL)
      *out = hShader;
   return d3d12_fake_rt_error_count(&rt) == errors_before;
}

/* 同形的一对：顶点只输出 SV_Position，像素没有输入、输出常量颜色。两段都是
 * DXBC，各按自己的字节码种类翻译，建成行写出 bytecode=DXBC 与 SM 版本。 */
static void
case_dxbc_same_shape(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs, hPs;
   struct d3d12_pipeline_gfx_info info;
   const struct d3d12_fake_backend_gfx_shader_call *compile;

   setup();
   CHECK(create_shader_dxbc(D3D12_DXIL_SHADER_VERTEX,
                            &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_VS_5_0],
                            shader_vs, h_rs, &hVs));
   CHECK(create_shader_dxbc(D3D12_DXIL_SHADER_PIXEL,
                            &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_PS_5_0_CONST],
                            shader_ps, h_rs, &hPs));
   args = gfx_args(hVs, hPs);

   reset_log();
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), &args) > 0);
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_pipeline_states() == 1);
   CHECK(sink_contains("created: graphics vs_5_0 (0x00010050) bytecode=DXBC "
                       "64 bytes, ps_5_0 (0x00000050) bytecode=DXBC 60 bytes"));
   CHECK(sink_contains("position table vs in=0 out=1 ps in=0 out=0 linked=0 "
                       "unwritten=0"));

   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 1);
   compile = d3d12_fake_backend_gfx_shader_call(0);
   CHECK(compile != NULL);
   CHECK(compile->vertex_spirv != NULL && compile->vertex_spirv_size > 0);
   CHECK(compile->fragment_spirv != NULL && compile->fragment_spirv_size > 0);
   CHECK(compile->fragment_entry_point != NULL &&
         strcmp(compile->fragment_entry_point, "main") == 0);

   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.has_pixel);
   CHECK(info.vertex_program_version == 0x00010050u);
   CHECK(info.pixel_program_version == 0x00000050u);
   CHECK(info.vertex_key_outputs == 1);
   CHECK(info.pixel_key_inputs == 0);

   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hPs);
   teardown();
}

/* 输出两个插值量的顶点加只读其中一项的像素：位置号表按寄存器与分量对位，与
 * DXIL 的同形管线相同（3 项输出、3 项输入、对上 2 项）。 */
static void
case_dxbc_interp_two(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs, hPs;
   struct d3d12_pipeline_gfx_info info;

   setup();
   CHECK(create_shader_dxbc(
      D3D12_DXIL_SHADER_VERTEX,
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_VS_5_0_INTERP_TWO], shader_vs, h_rs,
      &hVs));
   CHECK(create_shader_dxbc(
      D3D12_DXIL_SHADER_PIXEL,
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_PS_5_0_READ_ONE], shader_ps, h_rs,
      &hPs));
   args = gfx_args(hVs, hPs);

   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_contains("position table vs in=0 out=3 ps in=3 out=0 linked=2 "
                       "unwritten=0"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.vertex_key_outputs == 3);
   CHECK(info.pixel_key_inputs == 3);
   CHECK(info.linked_inputs == 2);
   CHECK(info.unwritten_inputs == 0);
   printf("dxbc pipeline: two interpolants, one read, linked=%u\n",
          info.linked_inputs);

   d3d12_pipeline_destroy(device_handle(), hPso);
   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hPs);
   teardown();
}

/* ---- 6h. 几何段 ------------------------------------------------------------- */

/* 三段（顶点、几何与像素）建成：后端的一次编译收到三段的码流与入口名，对象记下
 * 几何句柄与三段摘要，销毁时三段一起交回；图形能力不报 geometryShader 时回
 * E_NOTIMPL 并写原因，外壳句柄非空（域段没有）回 E_INVALIDARG；只有两段的管线
 * 状态保持不变。语料用 DXBC 的三份：vs_5_0_interp_two 的输出与 gs_5_0 的输入
 * 对位，gs_5_0 的输出与 ps_5_0_read_one 的输入对位。 */
static void
case_geometry(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs, hGs, hPs, hNone;
   struct d3d12_pipeline_gfx_info info;
   const struct d3d12_fake_backend_gfx_shader_call *compile;
   const struct d3d12_fake_backend_gfx_shader_call *destroy;
   void *geometry_shader;

   memset(&hNone, 0, sizeof(hNone));
   setup();
   CHECK(create_shader_dxbc(
      D3D12_DXIL_SHADER_VERTEX,
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_VS_5_0_INTERP_TWO], shader_vs, h_rs,
      &hVs));
   CHECK(create_shader_dxbc(D3D12_DXIL_SHADER_GEOMETRY,
                            &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_GS_5_0],
                            shader_geometry, h_rs, &hGs));
   CHECK(create_shader_dxbc(
      D3D12_DXIL_SHADER_PIXEL,
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_PS_5_0_READ_ONE], shader_ps, h_rs,
      &hPs));
   args = gfx_args(hVs, hPs);
   args.hGeometryShader = hGs;

   /* 三段建成：一次编译、三段码流、三段入口名。 */
   reset_log();
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), &args) > 0);
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_pipeline_states() == 1);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 1);
   compile = d3d12_fake_backend_gfx_shader_call(0);
   CHECK(compile != NULL && strcmp(compile->name, "gfx_shader:compile") == 0);
   CHECK(compile->vertex_spirv != NULL && compile->vertex_spirv_size > 0);
   CHECK(compile->geometry_spirv != NULL && compile->geometry_spirv_size > 0 &&
         compile->geometry_spirv_size % 4 == 0);
   CHECK(compile->fragment_spirv != NULL && compile->fragment_spirv_size > 0);
   CHECK(compile->geometry_entry_point != NULL &&
         strcmp(compile->geometry_entry_point, "main") == 0);
   CHECK(compile->geometry_handle != NULL);

   /* 对象记下几何句柄与三段摘要；几何键的条数按几何的输入输出，两段对位各 2 项。 */
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.has_geometry);
   CHECK(info.geometry_program_version == 0x00020050u);
   CHECK(info.geometry_key_inputs == 3);
   CHECK(info.geometry_key_outputs == 3);
   CHECK(info.vertex_key_outputs == 3);
   CHECK(info.pixel_key_inputs == 3);
   CHECK(info.linked_inputs == 2 && info.unwritten_inputs == 0);
   CHECK(info.linked_geometry_inputs == 2 &&
         info.unwritten_geometry_inputs == 0);
   CHECK(info.geometry_key_digest != 0);
   CHECK(info.geometry_key_digest != info.vertex_key_digest);
   geometry_shader = d3d12_pipeline_gfx_get_geometry_shader(pso_mem);
   CHECK(geometry_shader == compile->geometry_handle);
   CHECK(sink_contains("created: graphics vs_5_0 (0x00010050) bytecode=DXBC "));
   CHECK(sink_contains("bytes, ps_5_0 (0x00000050) bytecode=DXBC "));
   CHECK(sink_contains("bytes, gs=d4d971d33763af7a2354fa0e1614dc04"));
   CHECK(sink_contains("position table vs in=0 out=3 ps in=3 out=0 linked=2 "
                       "unwritten=0"));

   /* 销毁：三段一起交回，几何句柄与编译交回的是同一个。 */
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 2);
   destroy = d3d12_fake_backend_gfx_shader_call(1);
   CHECK(destroy != NULL && strcmp(destroy->name, "gfx_shader:destroy") == 0);
   CHECK(destroy->vertex_handle == compile->vertex_handle);
   CHECK(destroy->geometry_handle == compile->geometry_handle);
   CHECK(destroy->fragment_handle == compile->fragment_handle);

   /* 图形能力不报 geometryShader：回 E_NOTIMPL，原因写出几何句柄、字段与取值，
    * 不调编译。 */
   d3d12_fake_backend_set_gfx_caps_no_geometry(true);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_NOTIMPL);
   CHECK(sink_contains("hGeometryShader="));
   CHECK(sink_contains("geometryShader=FALSE in gfx_caps"));
   CHECK(sink_contains("E_NOTIMPL (0x80004001)"));
   CHECK(live_pipeline_states() == 0);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 2);
   d3d12_fake_backend_set_gfx_caps_no_geometry(false);

   /* 只有外壳（域段没有）：细分阶段不成对回 E_INVALIDARG（外壳与域已接入，见
    * case_tessellation；不成对的组合回 E_INVALIDARG）。 */
   args.hHullShader.pDrvPrivate = (void *)(UINT_PTR)0x0000028087195000ull;
   expect_reject(&args, E_INVALIDARG,
                 "exactly one of the hull and domain shaders is set");
   args.hHullShader.pDrvPrivate = NULL;

   /* 只有两段的管线状态：建成行写 gs=none，后端不收几何段。 */
   args = gfx_args(hVs, hPs);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(live_pipeline_states() == 1);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(!info.has_geometry);
   CHECK(info.geometry_key_inputs == 0 && info.geometry_key_outputs == 0);
   CHECK(d3d12_pipeline_gfx_get_geometry_shader(pso_mem) == NULL);
   CHECK(sink_contains(", gs=none"));
   CHECK(sink_contains("position table vs in=0 out=3 ps in=3 out=0 linked=2 "
                       "unwritten=0"));
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 3);
   compile = d3d12_fake_backend_gfx_shader_call(2);
   CHECK(compile != NULL && strcmp(compile->name, "gfx_shader:compile") == 0);
   CHECK(compile->geometry_spirv == NULL && compile->geometry_spirv_size == 0 &&
         compile->geometry_entry_point == NULL);
   CHECK(compile->geometry_handle == NULL);
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);

   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hGs);
   d3d12_shader_destroy(device_handle(), hPs);
   teardown();
}

/* ---- 6i. 视口号与层号按内部设备的图形能力判定 -------------------------------- */

/* 管线状态走到系统值检查的两条路径：
 *   - 几何段的输出写 SV_ViewportArrayIndex（输出签名第三项，开发板实测的寄存器 2、
 *     掩码 0x1）：假后端的缺省能力四项都为真时建成，日志没有系统值拒绝行；
 *     multi_viewport 置假时回 E_NOTIMPL，原因写出译出的能力、缺的字段与四项取值，
 *     连建两次只写一行；
 *   - 顶点段直接写视口号、没有几何段：缺省能力建成，shaderOutputViewportIndex 置假
 *     时回 E_NOTIMPL。 */
static void
case_viewport_index(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 gs_in[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 gs_out[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vp_out[2];
   D3D12DDI_HSHADER hVs, hGs, hVsVp, hNone;
   struct d3d12_pipeline_gfx_info info;
   struct d3d12_gfx_caps caps;

   memset(&hNone, 0, sizeof(hNone));
   setup();

   /* 三段对位的签名：顶点段输出三项（位置与两个插值量），几何段的输入取前两项，
   * 输出三项、第三项是视口号。 */
   memset(vs_out, 0, sizeof(vs_out));
   signature_entry(&vs_out[0], 1, 0, 0xf);
   signature_entry(&vs_out[1], 0, 1, 0x3);
   signature_entry(&vs_out[2], 0, 2, 0xc);
   memset(gs_in, 0, sizeof(gs_in));
   signature_entry(&gs_in[0], 1, 0, 0xf);
   signature_entry(&gs_in[1], 0, 1, 0x3);
   memset(gs_out, 0, sizeof(gs_out));
   signature_entry(&gs_out[0], 1, 0, 0xf);
   signature_entry(&gs_out[1], 0, 1, 0x3);
   signature_entry(&gs_out[2], 5, 2, 0x1);
   memset(vp_out, 0, sizeof(vp_out));
   signature_entry(&vp_out[0], 1, 0, 0xf);
   signature_entry(&vp_out[1], 5, 1, 0x1);

   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_INTERP_TWO],
                       shader_vs, h_rs, NULL, 0, vs_out, 3, &hVs));
   CHECK(create_shader(2, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_VIEWPORT],
                       shader_geometry, h_rs, gs_in, 2, gs_out, 3, &hGs));
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_VIEWPORT],
                       shader_extra, h_rs, NULL, 0, vp_out, 2, &hVsVp));

   /* 几何段写视口号：缺省能力建成。 */
   args = gfx_args(hVs, hNone);
   args.hGeometryShader = hGs;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   build_ok(&args, &info);
   CHECK(sink_contains("gs="));
   CHECK(!sink_contains("rejected: graphics shader"));
   d3d12_pipeline_destroy(device_handle(), pipeline_handle());
   CHECK(live_pipeline_states() == 0);

   /* multi_viewport 置假：回 E_NOTIMPL，原因写出能力名、字段与取值；连建两次只写
    * 一行。 */
   caps = d3d12_fake_backend_default_gfx_caps();
   caps.multi_viewport = false;
   d3d12_fake_backend_set_gfx_caps(&caps);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, pipeline_handle(),
                               rt_pipeline_handle()) == E_NOTIMPL);
   CHECK(sink_contains("has SystemValue=5 (SV_ViewportArrayIndex)"));
   CHECK(sink_contains("declares MultiViewport"));
   CHECK(sink_contains("multiViewport=0"));
   CHECK(d3d12_pipeline_create(device_handle(), &args, pipeline_handle(),
                               rt_pipeline_handle()) == E_NOTIMPL);
   CHECK(sink_count("rejected: graphics shader") == 1);
   CHECK(live_pipeline_states() == 0);
   d3d12_fake_backend_set_gfx_caps(NULL);

   /* 顶点段直接写视口号、没有几何段：缺省能力建成。 */
   args = gfx_args(hVsVp, hNone);
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   build_ok(&args, &info);
   CHECK(!sink_contains("rejected: graphics shader"));
   d3d12_pipeline_destroy(device_handle(), pipeline_handle());
   CHECK(live_pipeline_states() == 0);

   /* shaderOutputViewportIndex 置假：回 E_NOTIMPL，原因写出 ShaderViewportIndexLayerEXT
    * 与 shaderOutputViewportIndex=0。 */
   caps = d3d12_fake_backend_default_gfx_caps();
   caps.shader_output_viewport_index = false;
   d3d12_fake_backend_set_gfx_caps(&caps);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, pipeline_handle(),
                               rt_pipeline_handle()) == E_NOTIMPL);
   CHECK(sink_contains("declares MultiViewport and ShaderViewportIndexLayerEXT"));
   CHECK(sink_contains("shaderOutputViewportIndex=0"));
   CHECK(live_pipeline_states() == 0);
   d3d12_fake_backend_set_gfx_caps(NULL);

   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hGs);
   d3d12_shader_destroy(device_handle(), hVsVp);
   teardown();
}

/* 摘要的 writes_layer：最后一个光栅前阶段的输出签名里有
 * SV_RenderTargetArrayIndex（SystemValue 4）时为真。
 *   - 开发板实测的顶点输出签名（只有 SV_Position）：假；
 *   - 顶点段写层号（gfx_vs_layer，输出 SV_Position 与层号）、没有几何段：真；
 *   - 顶点段不写层号、几何段写视口号不写层号（gfx_gs_viewport）：假；
 *   - 只写视口号的顶点段（gfx_vs_viewport）：假；
 *   - 顶点段写层号（gfx_vs_layer）、几何段不写层号（gfx_gs_viewport）：假，
 *     即结果取最后一个光栅前阶段，不取顶点段。
 * 没有"几何段写层号为真"一例：DXIL 语料中没有写 SV_RenderTargetArrayIndex 的
 * 几何着色器，只改输出签名、不改字节码会使签名与字节码不符。 */
static void
case_writes_layer(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 layer_out[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vp_out[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 gs_in[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 gs_out[3];
   D3D12DDI_HSHADER hVs, hGs, hNone;
   struct d3d12_pipeline_gfx_info info;

   memset(&hNone, 0, sizeof(hNone));
   setup();
   memset(layer_out, 0, sizeof(layer_out));
   signature_entry(&layer_out[0], 1, 0, 0xf);
   signature_entry(&layer_out[1], 4, 1, 0x1);
   memset(vp_out, 0, sizeof(vp_out));
   signature_entry(&vp_out[0], 1, 0, 0xf);
   signature_entry(&vp_out[1], 5, 1, 0x1);
   memset(vs_out, 0, sizeof(vs_out));
   signature_entry(&vs_out[0], 1, 0, 0xf);
   signature_entry(&vs_out[1], 0, 1, 0x3);
   signature_entry(&vs_out[2], 0, 2, 0xc);
   memset(gs_in, 0, sizeof(gs_in));
   signature_entry(&gs_in[0], 1, 0, 0xf);
   signature_entry(&gs_in[1], 0, 1, 0x3);
   memset(gs_out, 0, sizeof(gs_out));
   signature_entry(&gs_out[0], 1, 0, 0xf);
   signature_entry(&gs_out[1], 0, 1, 0x3);
   signature_entry(&gs_out[2], 5, 2, 0x1);

   /* 开发板实测的顶点输出签名：不写层号。 */
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_vs, h_rs, pos_in, 2, board_vs_out, 1, &hVs));
   args = gfx_args(hVs, hNone);
   args.hElementLayout = h_layout;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   build_ok(&args, &info);
   CHECK(!info.writes_layer);
   d3d12_pipeline_destroy(device_handle(), pipeline_handle());
   d3d12_shader_destroy(device_handle(), hVs);

   /* 顶点段写层号、没有几何段：真。 */
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_LAYER],
                       shader_vs, h_rs, NULL, 0, layer_out, 2, &hVs));
   args = gfx_args(hVs, hNone);
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   build_ok(&args, &info);
   CHECK(info.writes_layer);
   d3d12_pipeline_destroy(device_handle(), pipeline_handle());
   d3d12_shader_destroy(device_handle(), hVs);

   /* 只写视口号的顶点段：假。 */
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_VIEWPORT],
                       shader_vs, h_rs, NULL, 0, vp_out, 2, &hVs));
   args = gfx_args(hVs, hNone);
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   build_ok(&args, &info);
   CHECK(!info.writes_layer);
   d3d12_pipeline_destroy(device_handle(), pipeline_handle());
   d3d12_shader_destroy(device_handle(), hVs);

   /* 几何段是最后一个光栅前阶段、只写视口号：假。 */
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_INTERP_TWO],
                       shader_vs, h_rs, NULL, 0, vs_out, 3, &hVs));
   CHECK(create_shader(2, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_VIEWPORT],
                       shader_geometry, h_rs, gs_in, 2, gs_out, 3, &hGs));
   args = gfx_args(hVs, hNone);
   args.hGeometryShader = hGs;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   build_ok(&args, &info);
   CHECK(info.has_geometry && !info.writes_layer);
   d3d12_pipeline_destroy(device_handle(), pipeline_handle());
   CHECK(live_pipeline_states() == 0);
   d3d12_shader_destroy(device_handle(), hVs);

   /* 顶点段写层号、几何段不写层号：取最后一个光栅前阶段（几何段），为假。
    * 几何段读的 TEXCOORD0 顶点段没写，只计未写，不影响建成。 */
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_LAYER],
                       shader_vs, h_rs, NULL, 0, layer_out, 2, &hVs));
   args = gfx_args(hVs, hNone);
   args.hGeometryShader = hGs;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   build_ok(&args, &info);
   CHECK(info.has_geometry && !info.writes_layer);
   d3d12_pipeline_destroy(device_handle(), pipeline_handle());
   CHECK(live_pipeline_states() == 0);

   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hGs);
   teardown();
}

/* SM 5.1 的 DXBC 顶点加 DXIL 像素：两段各按自己的字节码种类翻译，建成行只给
 * DXBC 的那一段写 bytecode=DXBC。 */
static void
case_dxbc_vs_dxil_ps(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs, hPs;
   const struct d3d12_fake_backend_gfx_shader_call *compile;

   setup();
   CHECK(create_shader_dxbc(D3D12_DXIL_SHADER_VERTEX,
                            &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_VS_5_1],
                            shader_vs, h_rs, &hVs));
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hPs));
   args = gfx_args(hVs, hPs);

   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_contains("created: graphics vs_5_1 (0x00010051) bytecode=DXBC "
                       "64 bytes, ps_6_0 (0x00000060)"));
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 1);
   compile = d3d12_fake_backend_gfx_shader_call(0);
   CHECK(compile != NULL);
   CHECK(compile->vertex_spirv != NULL && compile->vertex_spirv_size > 0);
   CHECK(compile->fragment_spirv != NULL && compile->fragment_spirv_size > 0);

   d3d12_pipeline_destroy(device_handle(), hPso);
   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hPs);
   teardown();
}

/* 写 SV_Depth 的 DXBC 像素：oDepth 由声明扫描认出，按白名单放行并译成
 * FragDepth；管线没有深度格式时照建。 */
static void
case_dxbc_depth_ps(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs, hPs;
   const struct d3d12_fake_backend_gfx_shader_call *compile;

   setup();
   d3d12_fake_backend_set_gfx_fragment_summary(true, false, false, false, false);
   CHECK(create_shader_dxbc(D3D12_DXIL_SHADER_VERTEX,
                            &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_VS_5_0],
                            shader_vs, h_rs, &hVs));
   CHECK(create_shader_dxbc(D3D12_DXIL_SHADER_PIXEL,
                            &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_PS_5_0_DEPTH],
                            shader_ps, h_rs, &hPs));
   args = gfx_args(hVs, hPs);

   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_contains("fragment depth=1 stencil=0 coverage=0 per-sample=0 "
                       "early-depth=0"));
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 1);
   compile = d3d12_fake_backend_gfx_shader_call(0);
   CHECK(compile != NULL);
   CHECK(compile->fragment_spirv != NULL && compile->fragment_spirv_size > 0);
   printf("dxbc depth: SV_Depth accepted, fragment SPIR-V %u bytes\n",
          (unsigned)compile->fragment_spirv_size);

   d3d12_pipeline_destroy(device_handle(), hPso);
   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hPs);
   teardown();
}

/* ---- 9. 带 CBV 的像素着色器建成管线 ----------------------------------------- */

/* 一个根 CBV b0（space0、ALL）的 1.2 版根签名，建在 rs_mem_cbv 上。 */
static D3D12DDI_HROOTSIGNATURE
create_root_signature_cbv(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 param;
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   D3D12DDI_HROOTSIGNATURE hRootSignature;
   SIZE_T size;

   memset(&param, 0, sizeof(param));
   param.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   param.ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param.Descriptor.ShaderRegister = 0;
   param.Descriptor.RegisterSpace = 0;
   param.Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 1;
   desc.pRootParameters = &param;
   desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &desc;
   args.NodeMask = 1;
   size = d3d12_root_signature_calc_private_size(device_handle(), &args);
   CHECK(size > 0 && size <= sizeof(rs_mem_cbv.bytes));
   memset(rs_mem_cbv.bytes, 0, sizeof(rs_mem_cbv.bytes));
   memset(&hRootSignature, 0, sizeof(hRootSignature));
   hRootSignature.pDrvPrivate = rs_mem_cbv.bytes;
   CHECK(d3d12_root_signature_create(device_handle(), &args, hRootSignature) ==
         S_OK);
   return hRootSignature;
}

/* 带 CBV 的像素着色器建成管线（原拒绝项改期望）：根 CBV 覆盖 gfx_ps_cbv 读的
 * b0，两段用同一个根签名建出。根描述符占推常量开头的 2 个双字，后端收到的
 * 推常量字节数是 8。 */
static void
case_pixel_cbv_pipeline(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HROOTSIGNATURE hRsCbv;
   D3D12DDI_HSHADER hVs, hPs;
   struct d3d12_pipeline_gfx_info info;
   const struct d3d12_fake_backend_gfx_shader_call *compile;

   setup();
   hRsCbv = create_root_signature_cbv();
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_vs, hRsCbv, NULL, 0, board_vs_out, 1, &hVs));
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CBV],
                       shader_ps, hRsCbv, NULL, 0, NULL, 0, &hPs));
   args = gfx_args(hVs, hPs);
   args.hRootSignature = hRsCbv;

   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_pipeline_states() == 1);
   CHECK(sink_contains("created: graphics vs_6_0 (0x00010060)"));
   CHECK(sink_contains("push 2 dwords"));
   CHECK(!sink_contains("remap failed"));

   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 1);
   compile = d3d12_fake_backend_gfx_shader_call(0);
   CHECK(compile != NULL);
   CHECK(compile->vertex_spirv != NULL && compile->vertex_spirv_size > 0);
   CHECK(compile->fragment_spirv != NULL && compile->fragment_spirv_size > 0);
   CHECK(compile->push_constant_size == 8);

   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.has_pixel);
   CHECK(info.root_signature.num_parameters == 1);
   CHECK(info.push_constant_dwords == 2);

   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hPs);
   d3d12_root_signature_destroy(device_handle(), hRsCbv);
   teardown();
}

/* 系统值检查在图形管线状态里：像素输入的 DDI 条目是 SV_RenderTargetArrayIndex
 * （SystemValue=4）时按翻译库要声明的 Geometry 能力判定。内部设备不报 geometryShader
 * 时回 E_NOTIMPL，原因写出条目、取值、能力名与字段取值，不翻译、不编译；四项能力
 * 都为真时仍然建成。同一对着色器把这一项换成像素输入的 SV_ClipDistance
 * （SystemValue=2，D3D 允许像素着色器读裁剪距离）时也仍然建成。 */
static void
case_pixel_sysval_check(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ps_in[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[2];
   D3D12DDI_HSHADER hVs, hPs;
   struct d3d12_gfx_caps caps;

   setup();
   signature_entry(&vs_out[0], 1, 0, 0xf);
   signature_entry(&vs_out[1], 2, 1, 0x1);
   signature_entry(&ps_in[0], 1, 0, 0xf);
   signature_entry(&ps_in[1], 4, 1, 0x1);
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_vs, h_rs, pos_in, 2, vs_out, 2, &hVs));
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                       shader_ps, h_rs, ps_in, 2, NULL, 0, &hPs));
   args = gfx_args(hVs, hPs);

   /* 缺 geometryShader：回 E_NOTIMPL，不翻译、不编译。 */
   caps = d3d12_fake_backend_default_gfx_caps();
   caps.geometry_shader = false;
   d3d12_fake_backend_set_gfx_caps(&caps);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_NOTIMPL);
   CHECK(sink_contains("pixel shader input signature entry 1 (register 1, "
                       "mask 0x1) has SystemValue=4 (SV_RenderTargetArrayIndex)"));
   CHECK(sink_contains("declares Geometry"));
   CHECK(sink_contains("geometryShader=0"));
   CHECK(sink_contains("E_NOTIMPL (0x80004001) returned to the runtime"));
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 0);
   CHECK(live_pipeline_states() == 0);
   d3d12_fake_backend_set_gfx_caps(NULL);

   /* 四项能力都为真：建成，日志没有拒绝行。 */
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(!sink_contains("rejected: graphics shader"));
   CHECK(live_pipeline_states() == 1);
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);

   /* 换成像素输入的 SV_ClipDistance：建成。 */
   d3d12_shader_destroy(device_handle(), hPs);
   signature_entry(&ps_in[1], 2, 1, 0x1);
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                       shader_ps, h_rs, ps_in, 2, NULL, 0, &hPs));
   args = gfx_args(hVs, hPs);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(live_pipeline_states() == 1);
   d3d12_pipeline_destroy(device_handle(), hPso);
   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hPs);
   teardown();
}

/* ---- 5h. 外壳与域（D12-GTS-TESS）：判定、翻译次序、五段编译与建成行 --------- */

/* 细分因子的系统值号（d3dcommon.h 的 D3D_NAME）：三角域 13/14，四边形域 11/12。 */
#define SV_TESS_FACTOR_TRI 13u
#define SV_INSIDE_TESS_FACTOR_TRI 14u
#define SV_TESS_FACTOR_QUAD 11u
#define SV_INSIDE_TESS_FACTOR_QUAD 12u

/* 语料对的 DDI 签名条目，与 d3d12_shader_link_test.c 同源（三角域一对逐项取自
 * dxc -dumpbin 对语料程序本身的输出；四边形域一对按同一布局排）。控制点两组：
 * SV_Position 在寄存器 0 的 xyzw、TEXCOORD0 在寄存器 1 的 xy、TEXCOORD1 在寄存
 * 器 2 的 xyzw（dxc 对 float4 才占新的一行）。补丁常量（三角域）一组六条：
 * SV_TessFactor 三条各占寄存器 0～2 的 w、SV_InsideTessFactor 在寄存器 3 的 x、
 * 两个用户量 USER0、USER1 塞在寄存器 0 的 x 与 y；四边形域一组八条：四条边因子
 * 各占寄存器 0～3 的 w、两个内因子在寄存器 4 与 5 的 x、两个用户量同上。外壳是
 * 补丁常量输出，域是补丁常量输入。 */
static D3D12DDIARG_SIGNATURE_ENTRY_0012 tess_cp_two[2];
static D3D12DDIARG_SIGNATURE_ENTRY_0012 tess_cp_three[3];
static D3D12DDIARG_SIGNATURE_ENTRY_0012 tess_patch_tri[6];
static D3D12DDIARG_SIGNATURE_ENTRY_0012 tess_patch_quad[8];
static D3D12DDIARG_SIGNATURE_ENTRY_0012 tess_ds_out[3];
static D3D12DDIARG_SIGNATURE_ENTRY_0012 tess_pos_one[1];
static D3D12DDIARG_SIGNATURE_ENTRY_0012 tess_pow2_ds_out[2];

/* 一份细分语料对的签名表。 */
static void
tess_signatures_init(void)
{
   signature_entry(&tess_cp_two[0], 1 /* SV_Position */, 0, 0xf);
   signature_entry(&tess_cp_two[1], 0 /* TEXCOORD0 */, 1, 0x3);
   tess_cp_three[0] = tess_cp_two[0];
   tess_cp_three[1] = tess_cp_two[1];
   signature_entry(&tess_cp_three[2], 0 /* TEXCOORD1 */, 2, 0xf);
   signature_entry(&tess_patch_tri[0], SV_TESS_FACTOR_TRI, 0, 0x8);
   signature_entry(&tess_patch_tri[1], 0 /* USER0 */, 0, 0x1);
   signature_entry(&tess_patch_tri[2], 0 /* USER1 */, 0, 0x2);
   signature_entry(&tess_patch_tri[3], SV_TESS_FACTOR_TRI, 1, 0x8);
   signature_entry(&tess_patch_tri[4], SV_TESS_FACTOR_TRI, 2, 0x8);
   signature_entry(&tess_patch_tri[5], SV_INSIDE_TESS_FACTOR_TRI, 3, 0x1);
   signature_entry(&tess_patch_quad[0], SV_TESS_FACTOR_QUAD, 0, 0x8);
   signature_entry(&tess_patch_quad[1], 0 /* USER0 */, 0, 0x1);
   signature_entry(&tess_patch_quad[2], 0 /* USER1 */, 0, 0x2);
   signature_entry(&tess_patch_quad[3], SV_TESS_FACTOR_QUAD, 1, 0x8);
   signature_entry(&tess_patch_quad[4], SV_TESS_FACTOR_QUAD, 2, 0x8);
   signature_entry(&tess_patch_quad[5], SV_TESS_FACTOR_QUAD, 3, 0x8);
   signature_entry(&tess_patch_quad[6], SV_INSIDE_TESS_FACTOR_QUAD, 4, 0x1);
   signature_entry(&tess_patch_quad[7], SV_INSIDE_TESS_FACTOR_QUAD, 5, 0x1);
   /* 域段的输出：SV_Position、TEXCOORD0 与 SV_ViewportArrayIndex（系统值 5、
    * 寄存器 2 的 x，语料的域段写视口号）。 */
   tess_ds_out[0] = tess_cp_two[0];
   tess_ds_out[1] = tess_cp_two[1];
   signature_entry(&tess_ds_out[2], 5 /* SV_ViewportArrayIndex */, 2, 0x1);
   signature_entry(&tess_pos_one[0], 1 /* SV_Position */, 0, 0xf);
   tess_pow2_ds_out[0] = tess_pos_one[0];
   signature_entry(&tess_pow2_ds_out[1], 5 /* SV_ViewportArrayIndex */, 1, 0x1);
}

static void
case_tessellation(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs, hHs, hDs, hGs, hPs;
   D3D12DDI_HSHADER hHsQuad, hDsTri, hHsCp32, hDsQuad, hHsPow2, hDsPow2;
   struct d3d12_pipeline_gfx_info info;
   const struct d3d12_fake_backend_gfx_shader_call *compile;
   const struct d3d12_fake_backend_gfx_shader_call *destroy;
   struct d3d12_gfx_caps caps;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 gs_in[3];
   char want[512];

   tess_signatures_init();
   setup();
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_PATCH],
                       shader_vs, h_rs, NULL, 0, tess_cp_two, 2, &hVs));
   CHECK(create_tess_shader(
      D3D12_DXIL_SHADER_HULL,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_HS_PATCH_CONSTS], shader_hull,
      h_rs, tess_cp_two, 2, tess_cp_three, 3, tess_patch_tri, 6, &hHs));
   CHECK(create_tess_shader(
      D3D12_DXIL_SHADER_DOMAIN,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_PATCH_CONSTS], shader_domain,
      h_rs, tess_cp_three, 3, tess_ds_out, 3, tess_patch_tri, 6, &hDs));
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_READ_ONE],
                       shader_ps, h_rs, tess_cp_two, 2, NULL, 0, &hPs));
   CHECK(create_tess_shader(
      D3D12_DXIL_SHADER_HULL,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_HS_QUAD_FODD_CCW],
      shader_hull_quad, h_rs, tess_cp_two, 2, tess_cp_two, 2, tess_patch_quad,
      8, &hHsQuad));
   CHECK(create_tess_shader(
      D3D12_DXIL_SHADER_DOMAIN,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_TRI_INTEGER_CW],
      shader_domain_tri, h_rs, tess_cp_two, 2, tess_ds_out, 3, tess_patch_tri,
      6, &hDsTri));
   CHECK(create_tess_shader(
      D3D12_DXIL_SHADER_HULL, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_HS_CP32],
      shader_hull_cp32, h_rs, tess_cp_two, 2, tess_cp_two, 2, tess_patch_quad,
      8, &hHsCp32));
   CHECK(create_tess_shader(
      D3D12_DXIL_SHADER_DOMAIN,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_QUAD_FODD_CCW],
      shader_domain_quad, h_rs, tess_cp_two, 2, tess_ds_out, 3,
      tess_patch_quad, 8, &hDsQuad));
   CHECK(create_tess_shader(
      D3D12_DXIL_SHADER_HULL,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_HS_TRI_POW2_POINT],
      shader_hull_pow2, h_rs, tess_cp_two, 2, tess_pos_one, 1, tess_patch_tri,
      6, &hHsPow2));
   CHECK(create_tess_shader(
      D3D12_DXIL_SHADER_DOMAIN,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_TRI_POW2_POINT],
      shader_domain_pow2, h_rs, tess_pos_one, 1, tess_pow2_ds_out, 2,
      tess_patch_tri, 6, &hDsPow2));

   /* 四段（顶点、外壳、域、像素）建成：拓扑类型是补片，后端一次编译收四段码流
    * （没有几何段），外壳与域句柄非空。 */
   args = gfx_args(hVs, hPs);
   args.hHullShader = hHs;
   args.hDomainShader = hDs;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   reset_log();
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), &args) ==
         d3d12_pipeline_gfx_private_size());
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_pipeline_states() == 1);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 1);
   compile = d3d12_fake_backend_gfx_shader_call(0);
   CHECK(compile != NULL && strcmp(compile->name, "gfx_shader:compile") == 0);
   CHECK(compile->vertex_spirv != NULL && compile->vertex_spirv_size > 0);
   CHECK(compile->hull_spirv != NULL && compile->hull_spirv_size > 0 &&
         compile->hull_spirv_size % 4 == 0);
   CHECK(compile->hull_entry_point != NULL &&
         strcmp(compile->hull_entry_point, "main") == 0);
   CHECK(compile->domain_spirv != NULL && compile->domain_spirv_size > 0);
   CHECK(compile->domain_entry_point != NULL &&
         strcmp(compile->domain_entry_point, "main") == 0);
   CHECK(compile->geometry_spirv == NULL && compile->geometry_spirv_size == 0 &&
         compile->geometry_entry_point == NULL);
   CHECK(compile->fragment_spirv != NULL && compile->fragment_spirv_size > 0);
   CHECK(compile->hull_handle != NULL && compile->domain_handle != NULL);
   CHECK(compile->topology_type == D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH);

   /* 摘要：细分两位与外壳段读出的四个属性、两段程序版本与哈希、两份键的条数。 */
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.has_tessellation);
   CHECK(info.hull_input_control_points == 3);
   CHECK(info.tess_domain == D3D12_TESS_DOMAIN_TRI);
   CHECK(info.tess_partitioning == D3D12_TESS_PARTITIONING_INTEGER);
   CHECK(info.tess_output_topology == D3D12_TESS_OUTPUT_TRIANGLE_CW);
   CHECK(info.tess_output_control_points == 3);
   CHECK(info.hull_program_version == 0x00030060u);
   CHECK(info.domain_program_version == 0x00040060u);
   CHECK(memcmp(info.hull_hash.Hash, shader_hash, sizeof(shader_hash)) == 0);
   CHECK(memcmp(info.domain_hash.Hash, shader_hash, sizeof(shader_hash)) == 0);
   CHECK(info.hull_key_inputs == 2 && info.hull_key_outputs == 3);
   CHECK(info.domain_key_inputs == 3 && info.domain_key_outputs == 3);
   CHECK(info.hull_key_digest != 0 && info.domain_key_digest != 0);
   CHECK(info.hull_key_digest != info.domain_key_digest);
   CHECK(!info.has_geometry);
   CHECK(d3d12_pipeline_gfx_get_hull_shader(pso_mem) == compile->hull_handle);
   CHECK(d3d12_pipeline_gfx_get_domain_shader(pso_mem) ==
         compile->domain_handle);

   /* 建成行：gs=none、hs= 与 ds= 两段散列、tess= 一段（三角/整数/顺时针/3/3）。
    * 细分管线不查缓存：没有命中与未命中行，不进缓存的原因写一行。 */
   snprintf(want, sizeof(want), ", gs=none, hs=%s ds=%s, tess=tri/integer/"
                                "triangle_cw/3/3",
            "d4d971d33763af7a2354fa0e1614dc04",
            "d4d971d33763af7a2354fa0e1614dc04");
   CHECK(sink_contains(want));
   CHECK(!sink_contains("shader cache hit") && !sink_contains("shader cache "
                                                              "miss"));
   CHECK(sink_contains("tessellation stages present (hull shader hash "
                       "d4d971d33763af7a2354fa0e1614dc04"));

   /* 销毁：四段一起交回，外壳与域句柄与编译交出的是同一个。 */
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 2);
   destroy = d3d12_fake_backend_gfx_shader_call(1);
   CHECK(destroy != NULL && strcmp(destroy->name, "gfx_shader:destroy") == 0);
   CHECK(destroy->vertex_handle == compile->vertex_handle);
   CHECK(destroy->hull_handle == compile->hull_handle);
   CHECK(destroy->domain_handle == compile->domain_handle);
   CHECK(destroy->fragment_handle == compile->fragment_handle);

   /* 同一份参数再建一次：不进缓存的原因只写一次（同一原因第二次起只计数）。 */
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_count("tessellation stages present") == 1);
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);

   /* 加几何段五段建成：域输出对几何输入，几何输出对像素输入。几何读的
    * TEXCOORD1（寄存器 1 的 zw）域段没写（域输出寄存器 1 只有 xy），计一次
    * 未写；像素读的两项域段都写。几何段的输入与输出同形：SV_Position、
    * TEXCOORD0 与 TEXCOORD1。 */
   signature_entry(&gs_in[0], 1 /* SV_Position */, 0, 0xf);
   signature_entry(&gs_in[1], 0 /* TEXCOORD0 */, 1, 0x3);
   signature_entry(&gs_in[2], 0 /* TEXCOORD1 */, 1, 0xc);
   CHECK(create_shader(2, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_PASSTHROUGH],
                       shader_geometry, h_rs, gs_in, 3, gs_in, 3, &hGs));
   args.hGeometryShader = hGs;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(live_pipeline_states() == 1);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.has_tessellation && info.has_geometry && info.has_pixel);
   /* 统计只计用户语义：SV_Position 是系统值不计入，几何读的 TEXCOORD1 没有
    * 域段输出计一次未写。 */
   CHECK(info.linked_geometry_inputs == 1 && info.unwritten_geometry_inputs == 1);
   CHECK(info.linked_inputs == 1 && info.unwritten_inputs == 0);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 5);
   compile = d3d12_fake_backend_gfx_shader_call(4);
   CHECK(compile != NULL && compile->hull_spirv != NULL &&
         compile->domain_spirv != NULL && compile->geometry_spirv != NULL &&
         compile->fragment_spirv != NULL);
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);

   /* 拒绝，各写一行原因（算私有内存与建管线两次都拒）。 */
   /* 只有外壳：细分阶段不成对回 E_INVALIDARG。 */
   args = gfx_args(hVs, hPs);
   args.hHullShader = hHs;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   expect_reject(&args, E_INVALIDARG,
                 "exactly one of the hull and domain shaders is set");
   CHECK(sink_contains("hHullShader="));

   /* 有外壳与域段而拓扑类型是三角形：回 E_INVALIDARG。 */
   args = gfx_args(hVs, hPs);
   args.hHullShader = hHs;
   args.hDomainShader = hDs;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   expect_reject(&args, E_INVALIDARG, "PrimitiveTopologyType=3 is not patch "
                                      "(4)");

   /* 内部设备不报 tessellationShader：回 E_NOTIMPL，不翻译、不编译。 */
   args = gfx_args(hVs, hPs);
   args.hHullShader = hHs;
   args.hDomainShader = hDs;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   caps = d3d12_fake_backend_default_gfx_caps();
   caps.tessellation_shader = false;
   d3d12_fake_backend_set_gfx_caps(&caps);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_NOTIMPL);
   CHECK(sink_contains("tessellationShader=FALSE in gfx_caps"));
   CHECK(sink_contains("hHullShader="));
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 6);
   CHECK(live_pipeline_states() == 0);
   d3d12_fake_backend_set_gfx_caps(NULL);

   /* 域不同（外壳四边形配域三角）：翻译全部成功之后判，回 E_INVALIDARG；同一
    * 原因第二次建只计数不写行。 */
   args = gfx_args(hVs, hPs);
   args.hHullShader = hHsQuad;
   args.hDomainShader = hDsTri;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_INVALIDARG);
   CHECK(sink_contains("hull and domain stages are incompatible: domain:"));
   CHECK(sink_contains("hull domain=quad"));
   CHECK(sink_contains("domain domain=tri"));
   CHECK(live_pipeline_states() == 0);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 6);
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_INVALIDARG);
   CHECK(sink_count("hull and domain stages are incompatible") == 1);

   /* 控制点数不同（外壳 32 个输出配声明 4 个输入的域段）：回 E_INVALIDARG。 */
   args.hHullShader = hHsCp32;
   args.hDomainShader = hDsQuad;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_INVALIDARG);
   CHECK(sink_contains("hull and domain stages are incompatible: control point "
                       "count:"));
   CHECK(sink_contains("output control points=32"));
   CHECK(sink_contains("input control points=4"));
   CHECK(live_pipeline_states() == 0);

   /* 点模式配几何三角输入（点输出的细分管线接三角形输入的几何段）：回
    * E_INVALIDARG。 */
   args = gfx_args(hVs, hPs);
   args.hHullShader = hHsPow2;
   args.hDomainShader = hDsPow2;
   args.hGeometryShader = hGs;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_INVALIDARG);
   CHECK(sink_contains("hull and domain stages are incompatible: geometry input "
                       "primitive:"));
   CHECK(live_pipeline_states() == 0);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 6);

   /* 开发板上的进程在建细分管线之前，格式支持的答复行已登记了两千多个键
    * （pfnCheckMultisampleQualityLevels 每个格式、采样数与标志一个键，开发板
    * 实测 1,924 个），不进缓存的原因行随后每建一条管线写一行（开发板实测 64
    * 行）。这里按同样的键形状先登记 3,000 个键，再建两条四段细分管线：原因行
    * 仍只写一行。 */
   args = gfx_args(hVs, hPs);
   args.hHullShader = hHs;
   args.hDomainShader = hDs;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   reset_log();
   {
      char key[32];
      unsigned k;

      for (k = 0; k < 3000; k++) {
         snprintf(key, sizeof(key), "%u:%u:0", k / 5u, 1u << (k % 5u));
         (void)d3d12_log_count("pfnCheckMultisampleQualityLevels", key);
      }
      for (k = 0; k < 2; k++) {
         CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
               S_OK);
         d3d12_pipeline_destroy(device_handle(), hPso);
      }
   }
   CHECK(sink_count("tessellation stages present") == 1);
   CHECK(live_pipeline_states() == 0);

   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hHs);
   d3d12_shader_destroy(device_handle(), hDs);
   d3d12_shader_destroy(device_handle(), hPs);
   d3d12_shader_destroy(device_handle(), hGs);
   d3d12_shader_destroy(device_handle(), hHsQuad);
   d3d12_shader_destroy(device_handle(), hDsTri);
   d3d12_shader_destroy(device_handle(), hHsCp32);
   d3d12_shader_destroy(device_handle(), hDsQuad);
   d3d12_shader_destroy(device_handle(), hHsPow2);
   d3d12_shader_destroy(device_handle(), hDsPow2);
   teardown();
}

/* ---- 6g. 流输出 ------------------------------------------------------------- */

/* 流输出表一项的期望值（缓冲、字节偏移、槽、流与分量掩码），按 D3D12DDIARG_
 * STREAM_OUTPUT_DECLARATION_ENTRY 的字段与下文三个用例的声明按缓冲累计推出。 */
struct so_item_expect {
   uint8_t buffer;
   uint8_t stream;
   uint32_t offset;
   enum d3d12_so_target target;
   uint16_t index;
   uint8_t first_component;
   uint8_t count;
};

static const struct so_item_expect so_expect_a[7] = {
   { 0, 0, 0, D3D12_SO_TARGET_POSITION, 0, 0, 4 },
   { 0, 0, 16, D3D12_SO_TARGET_GENERIC, 1, 0, 2 },
   { 0, 0, 24, D3D12_SO_TARGET_GENERIC, 1, 2, 2 },
   { 1, 0, 0, D3D12_SO_TARGET_GENERIC, 2, 0, 2 },
   { 1, 0, 16, D3D12_SO_TARGET_GENERIC, 2, 2, 1 },
   { 1, 0, 20, D3D12_SO_TARGET_GENERIC, 3, 3, 1 },
   { 1, 0, 24, D3D12_SO_TARGET_GENERIC, 3, 0, 1 },
};

static const struct so_item_expect so_expect_b[3] = {
   { 0, 0, 0, D3D12_SO_TARGET_GENERIC, 1, 0, 4 },
   { 1, 1, 0, D3D12_SO_TARGET_GENERIC, 2, 0, 4 },
   { 1, 1, 16, D3D12_SO_TARGET_GENERIC, 3, 0, 2 },
};

static const uint32_t so_strides_a[4] = { 32, 28, 0, 0 };
static const uint32_t so_strides_b[4] = { 16, 24, 0, 0 };
static const uint32_t so_strides_c[4] = { 20, 0, 0, 0 };

/* "没有流送光栅化"的取值，与 WDK d3d12umddi.h 的 D3D12_SO_NO_RASTERIZED_STREAM
 * 相同（前端关掉了那组常量的守卫，这里不能用那个名字）。 */
#define SO_TEST_NO_RASTERIZED_STREAM 0xffffffffu

/* 签名条目带流号：几何段的第 s 条流用它对上签名。 */
static void
so_signature_entry(D3D12DDIARG_SIGNATURE_ENTRY_0012 *entry, unsigned system_value,
                   unsigned reg, unsigned mask, unsigned stream)
{
   signature_entry(entry, system_value, reg, mask);
   entry->Stream = (BYTE)stream;
}

static void
so_declaration_entry(D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *entry,
                     unsigned stream, unsigned slot, unsigned reg, unsigned mask)
{
   entry->Stream = (BYTE)stream;
   entry->OutputSlot = (BYTE)slot;
   entry->RegisterIndex = reg;
   entry->RegisterMask = (BYTE)mask;
}

/* 用例 A：顶点段一条流，整寄存器、半个寄存器的两次、间隔条目与同一寄存器的换序
 * （7 条声明，步长 32 与 28）。 */
static void
so_fill_case_a(D3D12DDIARG_SIGNATURE_ENTRY_0012 *sig,
               D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *decl)
{
   so_signature_entry(&sig[0], D3D12_SO_SV_POSITION, 0, 0xF, 0);
   so_signature_entry(&sig[1], D3D12_SO_SV_USER, 1, 0x3, 0);
   so_signature_entry(&sig[2], D3D12_SO_SV_USER, 1, 0xC, 0);
   so_signature_entry(&sig[3], D3D12_SO_SV_USER, 2, 0x7, 0);
   so_signature_entry(&sig[4], D3D12_SO_SV_USER, 3, 0xF, 0);

   so_declaration_entry(&decl[0], 0, 0, 0, 0xF);
   so_declaration_entry(&decl[1], 0, 0, 1, 0xF);
   so_declaration_entry(&decl[2], 0, 1, 2, 0x3);
   so_declaration_entry(&decl[3], 0, 1, D3D12_SO_GAP_REGISTER, 0x3);
   so_declaration_entry(&decl[4], 0, 1, 2, 0x4);
   so_declaration_entry(&decl[5], 0, 1, 3, 0x8);
   so_declaration_entry(&decl[6], 0, 1, 3, 0x1);
}

/* 用例 B：几何段两条流，签名各流的行数 2 与 2（行偏移 0、2、4、4）。 */
static void
so_fill_case_b(D3D12DDIARG_SIGNATURE_ENTRY_0012 *sig,
               D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *decl)
{
   so_signature_entry(&sig[0], D3D12_SO_SV_POSITION, 0, 0xF, 0);
   so_signature_entry(&sig[1], D3D12_SO_SV_USER, 1, 0xF, 0);
   so_signature_entry(&sig[2], D3D12_SO_SV_USER, 0, 0xF, 1);
   so_signature_entry(&sig[3], D3D12_SO_SV_USER, 1, 0x3, 1);

   so_declaration_entry(&decl[0], 0, 0, 1, 0xF);
   so_declaration_entry(&decl[1], 1, 1, 0, 0xF);
   so_declaration_entry(&decl[2], 1, 1, 1, 0x3);
}

/* 用例 C：顶点段 5 个裁剪距离与 1 个剔除距离，加层号。 */
static void
so_fill_case_c(D3D12DDIARG_SIGNATURE_ENTRY_0012 *sig,
               D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *decl)
{
   so_signature_entry(&sig[0], D3D12_SO_SV_POSITION, 0, 0xF, 0);
   so_signature_entry(&sig[1], D3D12_SO_SV_CLIP_DISTANCE, 1, 0xF, 0);
   so_signature_entry(&sig[2], D3D12_SO_SV_CLIP_DISTANCE, 2, 0x1, 0);
   so_signature_entry(&sig[3], D3D12_SO_SV_CULL_DISTANCE, 2, 0x2, 0);
   so_signature_entry(&sig[4], D3D12_SO_SV_LAYER, 3, 0x1, 0);

   so_declaration_entry(&decl[0], 0, 0, 2, 0x1);
   so_declaration_entry(&decl[1], 0, 0, 2, 0x2);
   so_declaration_entry(&decl[2], 0, 0, 1, 0xC);
   so_declaration_entry(&decl[3], 0, 0, 3, 0x1);
}

/* 建一个带流输出声明的对象。entry 为空时建无程序对象。 */
static int
create_so_shader(unsigned kind, const struct d3d12_dxil_corpus_entry *entry,
                 unsigned char *memory, D3D12DDI_HROOTSIGNATURE hRootSignature,
                 D3D12DDIARG_SIGNATURE_ENTRY_0012 *inputs, unsigned input_count,
                 D3D12DDIARG_SIGNATURE_ENTRY_0012 *outputs, unsigned output_count,
                 D3D12DDIARG_SIGNATURE_ENTRY_0012 *patch, unsigned patch_count,
                 const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *decl,
                 unsigned decl_count, const uint32_t *strides,
                 unsigned stride_count, uint32_t rasterized_stream,
                 D3D12DDI_HSHADER *out)
{
   D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 args;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDIARG_TESSELLATION_IO_SIGNATURES tess;
   D3D12DDI_HSHADER hShader;
   SIZE_T size;
   int errors_before = d3d12_fake_rt_error_count(&rt);

   memset(&sig, 0, sizeof(sig));
   sig.pInputSignature = inputs;
   sig.NumInputSignatureEntries = input_count;
   sig.pOutputSignature = outputs;
   sig.NumOutputSignatureEntries = output_count;
   memset(&tess, 0, sizeof(tess));
   tess.pInputSignature = inputs;
   tess.NumInputSignatureEntries = input_count;
   tess.pOutputSignature = outputs;
   tess.NumOutputSignatureEntries = output_count;
   tess.pPatchConstantSignature = patch;
   tess.NumPatchConstantSignatureEntries = patch_count;

   memset(&args, 0, sizeof(args));
   args.CreateShader.hRootSignature = hRootSignature;
   args.CreateShader.pShaderCode = entry != NULL ? (const UINT *)entry->code
                                                  : NULL;
   if (kind == D3D12_DXIL_SHADER_DOMAIN)
      args.CreateShader.IOSignatures.Tessellation = &tess;
   else
      args.CreateShader.IOSignatures.Standard = &sig;
   args.CreateShader.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   args.CreateShader.LibraryReference.hLibrary.pDrvPrivate = NULL;
   memcpy(args.CreateShader.ShaderCodeHash.Hash, shader_hash,
          sizeof(shader_hash));
   args.pOutputStreamDecl = decl;
   args.NumEntries = decl_count;
   args.BufferStridesInBytes = strides;
   args.NumStrides = stride_count;
   args.RasterizedStream = rasterized_stream;

   size = d3d12_shader_calc_private_stream_output_size(device_handle(), &args);
   if (size == 0 || size > 8192)
      return 0;
   memset(memory, 0, 8192);
   memset(&hShader, 0, sizeof(hShader));
   hShader.pDrvPrivate = memory;
   d3d12_shader_create_stream_output(device_handle(), &args, hShader);
   if (out != NULL)
      *out = hShader;
   return d3d12_fake_rt_error_count(&rt) == errors_before;
}

/* 提交表里最近的一次图形编译（销毁的调用记录也在同一张表里）。 */
static const struct d3d12_fake_backend_gfx_shader_call *
last_gfx_compile(void)
{
   int i;

   for (i = (int)d3d12_fake_backend_gfx_shader_call_count() - 1; i >= 0; i--) {
      const struct d3d12_fake_backend_gfx_shader_call *call =
         d3d12_fake_backend_gfx_shader_call(i);

      if (call != NULL && strcmp(call->name, "gfx_shader:compile") == 0)
         return call;
   }
   return NULL;
}

/* 最近一次编译收到的流输出表：项数、逐项字段、四个步长、裁剪与剔除个数。 */
static void
check_so_plan(const struct so_item_expect *want, unsigned count,
              const uint32_t *strides, unsigned clip_count, unsigned cull_count)
{
   const struct d3d12_fake_backend_gfx_shader_call *compile = last_gfx_compile();
   unsigned i;

   CHECK(compile != NULL);
   if (compile == NULL)
      return;
   CHECK(compile->has_so_plan);
   CHECK(compile->so_item_count == count);
   for (i = 0; i < count && i < compile->so_item_count; i++) {
      const struct d3d12_so_plan_item *item = &compile->so_items[i];

      CHECK(item->buffer == want[i].buffer);
      CHECK(item->stream == want[i].stream);
      CHECK(item->offset == want[i].offset);
      CHECK(item->target == want[i].target);
      CHECK(item->index == want[i].index);
      CHECK(item->first_component == want[i].first_component);
      CHECK(item->count == want[i].count);
   }
   for (i = 0; i < 4; i++)
      CHECK(compile->so_strides[i] == strides[i]);
   CHECK(compile->so_clip_count == clip_count);
   CHECK(compile->so_cull_count == cull_count);
}

/* 建一次并核拒绝：私有大小仍然回答（校验在创建里，与几何段、细分段的缺能力一项
 * 同一做法），创建回 want 并写原因，计数不变。 */
static void
expect_create_reject(D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args, HRESULT want,
                     const char *reason_part)
{
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();

   reset_log();
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), args) > 0);
   CHECK(d3d12_pipeline_create(device_handle(), args, hPso, hRTPso) == want);
   CHECK(sink_contains(reason_part));
   if (!sink_contains(reason_part))
      printf("  DEBUG create sink: %s\n", sink_buf);
   CHECK(live_pipeline_states() == 0);
}

/* 带 ALLOW_STREAM_OUTPUT 的空根签名（1.2 版、0 个参数），建在 rs_mem_so 上。 */
static D3D12DDI_HROOTSIGNATURE
create_root_signature_stream_output(void)
{
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDI_HROOTSIGNATURE hRootSignature;
   SIZE_T size;

   memset(&desc, 0, sizeof(desc));
   desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_ALLOW_STREAM_OUTPUT;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &desc;
   args.NodeMask = 1;
   size = d3d12_root_signature_calc_private_size(device_handle(), &args);
   CHECK(size > 0 && size <= sizeof(rs_mem_so.bytes));
   memset(rs_mem_so.bytes, 0, sizeof(rs_mem_so.bytes));
   memset(&hRootSignature, 0, sizeof(hRootSignature));
   hRootSignature.pDrvPrivate = rs_mem_so.bytes;
   CHECK(d3d12_root_signature_create(device_handle(), &args, hRootSignature) ==
         S_OK);
   return hRootSignature;
}

/* 顶点段的流输出：对象放在几何句柄（没有应用的几何段）与放在顶点句柄两种放法都
 * 建成，编译收到用例 A 的 7 项表，几何段为空。缓存与根签名缺标志两条原因行各只写
 * 第一次。 */
static void
case_stream_output_vertex(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs, hPs, hSo, hNone;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[5];
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[7];
   struct d3d12_pipeline_gfx_info info;
   struct d3d12_pipeline_gfx_stream_output so_out;
   const struct d3d12_fake_backend_gfx_shader_call *compile;

   memset(&hNone, 0, sizeof(hNone));
   setup();
   so_fill_case_a(sig, decl);
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_vs, h_rs, NULL, 0, board_vs_out, 1, &hVs));
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hPs));
   CHECK(create_so_shader(
      1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], shader_so, h_rs,
      pos_in, 2, sig, 5, NULL, 0, decl, 7, so_strides_a, 2, 0, &hSo));

   /* 放法 1：带流输出的对象放在几何句柄里，种类是顶点。 */
   args = gfx_args(hVs, hPs);
   args.hGeometryShader = hSo;
   reset_log();
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), &args) > 0);
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_pipeline_states() == 1);
   CHECK(sink_contains(", so=vs items=7 strides=32,28,0,0 rasterized=0 "
                       "carrier=gs"));
   CHECK(sink_contains("stream output present (7 entries, source stage vs"));
   CHECK(sink_contains("lacks D3D12_ROOT_SIGNATURE_FLAG_ALLOW_STREAM_OUTPUT "
                       "(0x40); the pipeline state is built"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(!info.has_geometry);
   CHECK(info.has_pixel);
   CHECK(info.stream_output_items == 7);
   CHECK(info.stream_output_stage == D3D12_SO_STAGE_VERTEX);
   CHECK(info.stream_output_strides[0] == 32 &&
         info.stream_output_strides[1] == 28 &&
         info.stream_output_strides[2] == 0);
   CHECK(d3d12_pipeline_gfx_stream_output(pso_mem, &so_out));
   CHECK(so_out.stage == D3D12_SO_STAGE_VERTEX && so_out.item_count == 7);
   CHECK(so_out.strides[0] == 32 && so_out.strides[1] == 28);
   compile = last_gfx_compile();
   CHECK(compile != NULL);
   CHECK(compile != NULL && compile->geometry_spirv == NULL &&
         compile->geometry_entry_point == NULL);
   CHECK(compile != NULL && compile->fragment_spirv != NULL);
   check_so_plan(so_expect_a, 7, so_strides_a, 0, 0);
   d3d12_pipeline_destroy(device_handle(), hPso);

   /* 放法 2：对象放在顶点句柄里，几何句柄为空。两条原因行都不写第二次。 */
   args = gfx_args(hSo, hNone);
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_contains(", so=vs items=7 strides=32,28,0,0 rasterized=0 "
                       "carrier=vs"));
   CHECK(sink_count("stream output present (7 entries") == 1);
   CHECK(sink_count("lacks D3D12_ROOT_SIGNATURE_FLAG_ALLOW_STREAM_OUTPUT") == 1);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(!info.has_geometry && !info.has_pixel);
   CHECK(info.stream_output_items == 7);
   CHECK(d3d12_pipeline_gfx_stream_output(pso_mem, &so_out));
   CHECK(so_out.item_count == 7);
   compile = last_gfx_compile();
   CHECK(compile != NULL && compile->geometry_spirv == NULL);
   check_so_plan(so_expect_a, 7, so_strides_a, 0, 0);

   d3d12_pipeline_destroy(device_handle(), hPso);
   d3d12_shader_destroy(device_handle(), hSo);
   d3d12_shader_destroy(device_handle(), hPs);
   d3d12_shader_destroy(device_handle(), hVs);
   teardown();
}

static D3D12DDI_VIEW_INSTANCE_LOCATION vinst_location(uint32_t viewport,
                                                     uint32_t layer);

/* 未细分的补丁（D3D11.3 功能规范 11.8.1）：补片类型、没有外壳与域段。
 *   - 补丁输入的几何段（gs_5_0_patch3）：建成，编译收补片类型与控制点数 3，对象
 *     记下控制点数供绘制核对；同一管线配视图实例化时逐视图的每一份都带 3；
 *   - 只有流输出（顶点段带声明，放在几何句柄里）：建成，编译收补片类型与控制点数 0；
 *   - 既没有几何段也没有流输出、或流输出声明 0 条：算私有内存与建管线两次都回
 *     E_INVALIDARG；
 *   - 补片类型配三角形输入的几何段、三角形类型配补丁输入的几何段：翻译之后回
 *     E_INVALIDARG，各段交回、不编译。 */
static void
case_untessellated_patch(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs, hGsPatch, hGsTri, hPs, hSo, hSoVs, hNone;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[5];
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[7];
   struct d3d12_pipeline_gfx_info info;
   const struct d3d12_fake_backend_gfx_shader_call *compile;
   unsigned calls;

   memset(&hNone, 0, sizeof(hNone));
   setup();
   CHECK(create_shader_dxbc(
      D3D12_DXIL_SHADER_VERTEX,
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_VS_5_0_INTERP_TWO], shader_vs, h_rs,
      &hVs));
   CHECK(create_shader_dxbc(D3D12_DXIL_SHADER_GEOMETRY,
                            &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_GS_5_0_PATCH3],
                            shader_geometry, h_rs, &hGsPatch));
   CHECK(create_shader_dxbc(D3D12_DXIL_SHADER_GEOMETRY,
                            &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_GS_5_0],
                            shader_so_gs, h_rs, &hGsTri));
   CHECK(create_shader_dxbc(
      D3D12_DXIL_SHADER_PIXEL,
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_PS_5_0_READ_ONE], shader_ps, h_rs,
      &hPs));

   /* 补丁输入的几何段：建成，控制点数 3 随编译交后端、存进对象。 */
   args = gfx_args(hVs, hPs);
   args.hGeometryShader = hGsPatch;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   reset_log();
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), &args) > 0);
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(live_pipeline_states() == 1);
   compile = last_gfx_compile();
   CHECK(compile != NULL && compile->geometry_spirv != NULL &&
         compile->topology_type == D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH &&
         compile->geometry_patch_vertices == 3);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.has_geometry && !info.has_tessellation);
   CHECK(info.geometry_patch_vertices == 3);
   CHECK(info.topology_type == D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH);
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);

   /* 补丁输入的几何段配视图实例化（两个视图到层 0、1）：带几何段的视图实例化按
    * 逐视图展开，每个视图编一份单视图的着色器。补丁输入在每一份里都一样，逻辑上
    * 能画：建成，每一份编译都带控制点数 3，对象记下 3。DXBC 的翻译入口不收视图
    * 实例化，这里用 DXIL 的一组（gfx_vs_interp_two 与 gfx_gs_patch3，没有像素段：
    * 运行时对补丁拓扑配光栅化的管线状态以 E_INVALIDARG 拒绝）。 */
   {
      D3D12DDI_VIEW_INSTANCE_LOCATION locations[2];
      D3D12DDIARG_SIGNATURE_ENTRY_0012 vi_io[3];
      D3D12DDI_HSHADER hVsD, hGsD;
      struct d3d12_vinst_state vinst;
      unsigned base, n, compiles = 0, with_patch = 0;

      signature_entry(&vi_io[0], 1 /* SV_Position */, 0, 0xf);
      signature_entry(&vi_io[1], 0 /* TEXCOORD0 */, 1, 0x3);
      signature_entry(&vi_io[2], 0 /* TEXCOORD1 */, 1, 0xc);
      CHECK(create_shader(
         1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_INTERP_TWO],
         shader_extra, h_rs, NULL, 0, vi_io, 3, &hVsD));
      CHECK(create_shader(2, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_PATCH3],
                          shader_so, h_rs, vi_io, 3, vi_io, 3, &hGsD));
      memset(locations, 0, sizeof(locations));
      locations[0] = vinst_location(0, 0);
      locations[1] = vinst_location(0, 1);
      args = gfx_args(hVsD, hNone);
      args.hGeometryShader = hGsD;
      args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
      args.ViewInstancingDesc.ViewInstanceCount = 2;
      args.ViewInstancingDesc.pViewInstanceLocations = locations;
      args.ViewInstancingDesc.Flags = D3D12DDI_VIEW_INSTANCING_FLAG_NONE;
      base = d3d12_fake_backend_gfx_shader_call_count();
      reset_log();
      CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
      CHECK(live_pipeline_states() == 1);
      n = d3d12_fake_backend_gfx_shader_call_count();
      for (unsigned i = base; i < n; i++) {
         compile = d3d12_fake_backend_gfx_shader_call(i);
         if (compile == NULL || strcmp(compile->name, "gfx_shader:compile") != 0)
            continue;
         compiles++;
         if (compile->geometry_spirv != NULL &&
             compile->topology_type == D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH &&
             compile->geometry_patch_vertices == 3 &&
             compile->has_view_instancing)
            with_patch++;
      }
      CHECK(compiles >= 2 && with_patch == compiles);
      CHECK(d3d12_pipeline_gfx_view_instancing(pso_mem, &vinst));
      CHECK(vinst.per_view);
      CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
      CHECK(info.geometry_patch_vertices == 3 &&
            info.view_instancing_variants == compiles);
      d3d12_pipeline_destroy(device_handle(), hPso);
      CHECK(live_pipeline_states() == 0);
      d3d12_shader_destroy(device_handle(), hGsD);
      d3d12_shader_destroy(device_handle(), hVsD);
   }

   /* 补丁直送流输出：顶点段带声明，没有几何段；控制点数交 0。 */
   so_fill_case_a(sig, decl);
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_extra, h_rs, NULL, 0, board_vs_out, 1, &hSoVs));
   CHECK(create_so_shader(
      1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], shader_so, h_rs,
      pos_in, 2, sig, 5, NULL, 0, decl, 7, so_strides_a, 2, 0, &hSo));
   args = gfx_args(hSoVs, hNone);
   args.hGeometryShader = hSo;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   reset_log();
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), &args) > 0);
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   compile = last_gfx_compile();
   CHECK(compile != NULL && compile->geometry_spirv == NULL &&
         compile->topology_type == D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH &&
         compile->geometry_patch_vertices == 0);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(!info.has_geometry && info.stream_output_items == 7 &&
         info.geometry_patch_vertices == 0);
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);

   /* 既没有几何段也没有流输出：补丁到达光栅化，回 E_INVALIDARG。 */
   args = gfx_args(hVs, hPs);
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   expect_reject(&args, E_INVALIDARG,
                 "without the hull and domain stages needs a geometry shader "
                 "or stream output");

   /* 几何句柄里是带流输出的顶点程序、但声明 0 条，没有几何段：流输出不写任何
    * 输出，补丁仍没有去处，回 E_INVALIDARG（与 PanVK 编译入口按变换反馈表条数
    * 大于 0 判的口径相同）。 */
   d3d12_shader_destroy(device_handle(), hSo);
   CHECK(create_so_shader(
      1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], shader_so, h_rs,
      pos_in, 2, sig, 5, NULL, 0, NULL, 0, so_strides_a, 0, 0, &hSo));
   args = gfx_args(hSoVs, hNone);
   args.hGeometryShader = hSo;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   expect_reject(&args, E_INVALIDARG,
                 "without the hull and domain stages needs a geometry shader "
                 "or stream output");

   /* 补片类型配三角形输入的几何段、三角形类型配补丁输入的几何段：翻译之后拒绝，
    * 不调编译。 */
   calls = d3d12_fake_backend_gfx_shader_call_count();
   args = gfx_args(hVs, hPs);
   args.hGeometryShader = hGsTri;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_INVALIDARG);
   CHECK(sink_contains("geometry input primitive: PrimitiveTopologyType=4"));
   CHECK(sink_contains("(not a patch)"));
   args.hGeometryShader = hGsPatch;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_INVALIDARG);
   CHECK(sink_contains("a patch of 3 control points"));
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == calls);
   CHECK(live_pipeline_states() == 0);

   d3d12_shader_destroy(device_handle(), hSo);
   d3d12_shader_destroy(device_handle(), hSoVs);
   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hGsPatch);
   d3d12_shader_destroy(device_handle(), hGsTri);
   d3d12_shader_destroy(device_handle(), hPs);
   teardown();
}

/* 几何段的流输出（用例 B）：表施加在几何段，两条流各写一个缓冲，行偏移 0、2、4、
 * 4。 */
static void
case_stream_output_geometry(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs, hNone, hGs, hPs;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[4];
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[3];
   struct d3d12_pipeline_gfx_info info;
   struct d3d12_pipeline_gfx_stream_output so_out;
   const struct d3d12_fake_backend_gfx_shader_call *compile;

   memset(&hNone, 0, sizeof(hNone));
   setup();
   so_fill_case_b(sig, decl);
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_vs, h_rs, NULL, 0, board_vs_out, 1, &hVs));
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hPs));
   CHECK(create_so_shader(
      2, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_PASSTHROUGH], shader_so_gs,
      h_rs, board_vs_out, 1, sig, 4, NULL, 0, decl, 3, so_strides_b, 2, 0, &hGs));

   args = gfx_args(hVs, hPs);
   args.hGeometryShader = hGs;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_pipeline_states() == 1);
   CHECK(sink_contains(", so=gs items=3 strides=16,24,0,0 rasterized=0 "
                       "carrier=gs"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.has_geometry);
   CHECK(info.stream_output_items == 3);
   CHECK(info.stream_output_stage == D3D12_SO_STAGE_GEOMETRY);
   CHECK(d3d12_pipeline_gfx_stream_output(pso_mem, &so_out));
   CHECK(so_out.stage == D3D12_SO_STAGE_GEOMETRY && so_out.item_count == 3);
   compile = last_gfx_compile();
   CHECK(compile != NULL && compile->geometry_spirv != NULL);
   /* 缓冲 0 只由流 0 写、缓冲 1 只由流 1 写（逐项核 buffer 与 stream 两字段）。 */
   check_so_plan(so_expect_b, 3, so_strides_b, 0, 0);
   CHECK(compile != NULL && compile->so_items[0].buffer == 0 &&
         compile->so_items[0].stream == 0);
   CHECK(compile != NULL && compile->so_items[1].buffer == 1 &&
         compile->so_items[1].stream == 1);

   d3d12_pipeline_destroy(device_handle(), hPso);
   d3d12_shader_destroy(device_handle(), hGs);
   d3d12_shader_destroy(device_handle(), hPs);
   d3d12_shader_destroy(device_handle(), hVs);
   teardown();
}

/* 域段的流输出：顶点、外壳、域、像素四段，带声明的域程序（声明取用例 A 的形状，
 * 签名按域段构造）放在域句柄或几何句柄里，两种放法都建成，表施加在域段（建成行
 * so=ds）。再加一个带声明的几何段时源阶段是几何段，表施加在几何段。 */
static void
case_stream_output_domain(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs, hHs, hDs, hPs, hDsSo, hGsSo, hNone;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[5];
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[7];
   struct d3d12_pipeline_gfx_info info;
   struct d3d12_pipeline_gfx_stream_output so_out;
   const struct d3d12_fake_backend_gfx_shader_call *compile;

   memset(&hNone, 0, sizeof(hNone));
   tess_signatures_init();
   setup();
   so_fill_case_a(sig, decl);
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_PATCH],
                       shader_vs, h_rs, NULL, 0, tess_cp_two, 2, &hVs));
   CHECK(create_tess_shader(
      D3D12_DXIL_SHADER_HULL,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_HS_PATCH_CONSTS], shader_hull,
      h_rs, tess_cp_two, 2, tess_cp_three, 3, tess_patch_tri, 6, &hHs));
   CHECK(create_tess_shader(
      D3D12_DXIL_SHADER_DOMAIN,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_PATCH_CONSTS], shader_domain,
      h_rs, tess_cp_three, 3, tess_ds_out, 3, tess_patch_tri, 6, &hDs));
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_READ_ONE],
                       shader_ps, h_rs, tess_cp_two, 2, NULL, 0, &hPs));
   /* 带声明的域程序：输入与控制点签名按域段构造，输出签名用用例 A 的五个条目
    * （位置、同一寄存器的两次半掩码、两个用户量）。 */
   CHECK(create_so_shader(
      4, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_PATCH_CONSTS], shader_so_ds,
      h_rs, tess_cp_three, 3, sig, 5, tess_patch_tri, 6, decl, 7, so_strides_a,
      2, 0, &hDsSo));

   /* 放法 1：对象放在域句柄里。 */
   args = gfx_args(hVs, hPs);
   args.hHullShader = hHs;
   args.hDomainShader = hDsSo;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_pipeline_states() == 1);
   CHECK(sink_contains(", so=ds items=7 strides=32,28,0,0 rasterized=0 "
                       "carrier=ds"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.has_tessellation && !info.has_geometry && info.has_pixel);
   CHECK(info.stream_output_items == 7);
   CHECK(info.stream_output_stage == D3D12_SO_STAGE_DOMAIN);
   CHECK(d3d12_pipeline_gfx_stream_output(pso_mem, &so_out));
   CHECK(so_out.stage == D3D12_SO_STAGE_DOMAIN && so_out.item_count == 7);
   compile = last_gfx_compile();
   CHECK(compile != NULL && compile->domain_spirv != NULL &&
         compile->geometry_spirv == NULL);
   check_so_plan(so_expect_a, 7, so_strides_a, 0, 0);
   d3d12_pipeline_destroy(device_handle(), hPso);

   /* 放法 2：对象放在几何句柄里，域句柄是同一段程序（同一个散列，不写两份代码
    * 不同的原因行）。 */
   args = gfx_args(hVs, hPs);
   args.hHullShader = hHs;
   args.hDomainShader = hDs;
   args.hGeometryShader = hDsSo;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(sink_contains(", so=ds items=7 strides=32,28,0,0 rasterized=0 "
                       "carrier=gs"));
   CHECK(!sink_contains("stream output: domain code"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.has_tessellation && !info.has_geometry);
   CHECK(info.stream_output_stage == D3D12_SO_STAGE_DOMAIN);
   compile = last_gfx_compile();
   CHECK(compile != NULL && compile->domain_spirv != NULL &&
         compile->geometry_spirv == NULL);
   check_so_plan(so_expect_a, 7, so_strides_a, 0, 0);
   d3d12_pipeline_destroy(device_handle(), hPso);

   /* 放法 3：再加一个带声明的几何段。源阶段是几何段，表按几何段的输出签名算并
    * 施加在几何段，域段照编。 */
   CHECK(create_so_shader(
      2, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_PASSTHROUGH], shader_so_gs,
      h_rs, tess_ds_out, 3, sig, 5, NULL, 0, decl, 7, so_strides_a, 2, 0, &hGsSo));
   args = gfx_args(hVs, hPs);
   args.hHullShader = hHs;
   args.hDomainShader = hDs;
   args.hGeometryShader = hGsSo;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(sink_contains(", so=gs items=7 strides=32,28,0,0 rasterized=0 "
                       "carrier=gs"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.has_tessellation && info.has_geometry);
   CHECK(info.stream_output_stage == D3D12_SO_STAGE_GEOMETRY);
   compile = last_gfx_compile();
   CHECK(compile != NULL && compile->domain_spirv != NULL &&
         compile->geometry_spirv != NULL);
   check_so_plan(so_expect_a, 7, so_strides_a, 0, 0);
   d3d12_pipeline_destroy(device_handle(), hPso);

   d3d12_shader_destroy(device_handle(), hGsSo);
   d3d12_shader_destroy(device_handle(), hDsSo);
   d3d12_shader_destroy(device_handle(), hPs);
   d3d12_shader_destroy(device_handle(), hDs);
   d3d12_shader_destroy(device_handle(), hHs);
   d3d12_shader_destroy(device_handle(), hVs);
   teardown();
}

static void
case_stream_output_no_program(void)
{
   /* 声明取自探针的 gts_so_vs 与 gts_so_ds。 */
   static const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl_vs[] = {
      { 0, 0, 0, 0x3 },
      { 0, 0, D3D12_SO_GAP_REGISTER, 0x1 },
      { 0, 0, 1, 0xe },
   };
   static const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl_ds[] = {
      { 0, 0, 1, 0xf },
   };
   static const uint32_t strides_vs[4] = { 24 };
   static const uint32_t strides_ds[4] = { 16 };
   static const struct so_item_expect expect_vs[] = {
      { 0, 0, 0, D3D12_SO_TARGET_POSITION, 0, 0, 2 },
      { 0, 0, 12, D3D12_SO_TARGET_GENERIC, 1, 1, 3 },
   };
   static const struct so_item_expect expect_ds[] = {
      { 0, 0, 0, D3D12_SO_TARGET_GENERIC, 1, 0, 4 },
   };
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 outputs[2];
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs, hHs, hDs, hPs, hVsSo, hDsSo;
   struct d3d12_pipeline_gfx_info info;
   const struct d3d12_fake_backend_gfx_shader_call *compile;

   setup();
   tess_signatures_init();
   signature_entry(&outputs[0], D3D12_SO_SV_POSITION, 0, 0xf);
   signature_entry(&outputs[1], D3D12_SO_SV_USER, 1, 0xf);
   CHECK(create_shader(D3D12_DXIL_SHADER_VERTEX,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_PATCH],
      shader_vs, h_rs, NULL, 0, outputs, 2, &hVs));
   CHECK(create_shader(D3D12_DXIL_SHADER_PIXEL,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
      shader_ps, h_rs, NULL, 0, NULL, 0, &hPs));
   /* 开发板实测：空程序、Flags=0x0，输入与输出均为这两个签名条目。 */
   CHECK(create_so_shader(D3D12_SHADER_KIND_NO_PROGRAM, NULL, shader_so, h_rs,
      outputs, 2, outputs, 2, NULL, 0, decl_vs, 3, strides_vs, 1, 0, &hVsSo));
   args = gfx_args(hVs, hPs);
   args.hGeometryShader = hVsSo;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_contains("so=vs items=2 strides=24,0,0,0 rasterized=0 "
                       "carrier=gs-null"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.stream_output_stage == D3D12_SO_STAGE_VERTEX && !info.has_geometry);
   compile = last_gfx_compile();
   CHECK(compile != NULL && compile->vertex_spirv != NULL &&
         compile->domain_spirv == NULL && compile->geometry_spirv == NULL &&
         compile->fragment_spirv != NULL);
   check_so_plan(expect_vs, 2, strides_vs, 0, 0);
   d3d12_pipeline_destroy(device_handle(), hPso);

   /* 域段的 TEXCOORD0 是完整寄存器。声明对象不给输出签名，核对建管线时
    * 用的是域程序自己的输出签名。 */
   d3d12_shader_destroy(device_handle(), hVs);
   CHECK(create_shader(D3D12_DXIL_SHADER_VERTEX,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_PATCH],
      shader_vs, h_rs, NULL, 0, tess_cp_two, 2, &hVs));
   CHECK(create_tess_shader(D3D12_DXIL_SHADER_HULL,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_HS_PATCH_CONSTS], shader_hull,
      h_rs, tess_cp_two, 2, tess_cp_three, 3, tess_patch_tri, 6, &hHs));
   CHECK(create_tess_shader(D3D12_DXIL_SHADER_DOMAIN,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_PATCH_CONSTS], shader_domain,
      h_rs, tess_cp_three, 3, outputs, 2, tess_patch_tri, 6, &hDs));
   CHECK(create_so_shader(D3D12_SHADER_KIND_NO_PROGRAM, NULL, shader_so_ds,
      h_rs, outputs, 2, NULL, 0, NULL, 0, decl_ds, 1, strides_ds, 1, 0, &hDsSo));
   args.hVertexShader = hVs;
   args.hHullShader = hHs;
   args.hDomainShader = hDs;
   args.hGeometryShader = hDsSo;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_contains("so=ds items=1 strides=16,0,0,0 rasterized=0 "
                       "carrier=gs-null"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.stream_output_stage == D3D12_SO_STAGE_DOMAIN &&
         info.has_tessellation && !info.has_geometry);
   compile = last_gfx_compile();
   CHECK(compile != NULL && compile->hull_spirv != NULL &&
         compile->domain_spirv != NULL && compile->geometry_spirv == NULL &&
         compile->fragment_spirv != NULL);
   check_so_plan(expect_ds, 1, strides_ds, 0, 0);
   d3d12_pipeline_destroy(device_handle(), hPso);

   d3d12_shader_destroy(device_handle(), hDsSo);
   d3d12_shader_destroy(device_handle(), hDs);
   d3d12_shader_destroy(device_handle(), hHs);
   d3d12_shader_destroy(device_handle(), hVsSo);
   d3d12_shader_destroy(device_handle(), hPs);
   d3d12_shader_destroy(device_handle(), hVs);
   teardown();
}

/* RasterizedStream：为"没有流送光栅化"时丢弃光栅化、不编片元段并写一行原因；
 * 为 2 时光栅化流号交 2。 */
static void
case_stream_output_rasterization(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs, hPs, hSoNone, hSoTwo, hNone;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[5];
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[7];
   struct d3d12_pipeline_gfx_info info;
   const struct d3d12_fake_backend_gfx_shader_call *compile;

   memset(&hNone, 0, sizeof(hNone));
   setup();
   so_fill_case_a(sig, decl);
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_vs, h_rs, NULL, 0, board_vs_out, 1, &hVs));
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hPs));
   CHECK(create_so_shader(
      1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], shader_so, h_rs,
      pos_in, 2, sig, 5, NULL, 0, decl, 7, so_strides_a, 2,
      SO_TEST_NO_RASTERIZED_STREAM, &hSoNone));
   CHECK(create_so_shader(
      1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], shader_so2, h_rs,
      pos_in, 2, sig, 5, NULL, 0, decl, 7, so_strides_a, 2, 2, &hSoTwo));

   /* 没有流送光栅化：片元段为空、光栅化丢弃、像素段写一行原因。 */
   args = gfx_args(hSoNone, hPs);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_contains(", so=vs items=7 strides=32,28,0,0 rasterized=none "
                       "carrier=vs"));
   CHECK(sink_contains("RasterizedStream=0xffffffff sends no stream to "
                       "rasterization"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(!info.has_pixel);
   CHECK(info.raster.rasterizer_discard_enable);
   CHECK(info.raster.rasterization_stream == 0);
   compile = last_gfx_compile();
   CHECK(compile != NULL && compile->fragment_spirv == NULL &&
         compile->fragment_entry_point == NULL);
   CHECK(compile != NULL && compile->fragment_handle == NULL);
   d3d12_pipeline_destroy(device_handle(), hPso);

   /* 送去光栅化的流 2：光栅化不丢弃、流号 2，片元段照编。 */
   args = gfx_args(hSoTwo, hPs);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_contains(", so=vs items=7 strides=32,28,0,0 rasterized=2 "
                       "carrier=vs"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.has_pixel);
   CHECK(!info.raster.rasterizer_discard_enable);
   CHECK(info.raster.rasterization_stream == 2);
   compile = last_gfx_compile();
   CHECK(compile != NULL && compile->fragment_spirv != NULL);

   d3d12_pipeline_destroy(device_handle(), hPso);
   d3d12_shader_destroy(device_handle(), hSoTwo);
   d3d12_shader_destroy(device_handle(), hSoNone);
   d3d12_shader_destroy(device_handle(), hPs);
   d3d12_shader_destroy(device_handle(), hVs);
   teardown();
}

/* 拒绝：用例 C 的声明配 16 的步长（末尾偏移 20 越界）、内部设备不启用变换反馈、
 * 两个句柄都带流输出、域源而没有细分段。 */
static void
case_stream_output_rejections(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HSHADER hVs, hSo, hSoTwo, hDs, hNone;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[5];
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[4];
   struct d3d12_gfx_caps caps;
   static const uint32_t short_strides[4] = { 16, 0, 0, 0 };

   memset(&hNone, 0, sizeof(hNone));
   setup();
   so_fill_case_c(sig, decl);
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_vs, h_rs, NULL, 0, board_vs_out, 1, &hVs));
   CHECK(create_so_shader(
      1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], shader_so, h_rs,
      pos_in, 2, sig, 5, NULL, 0, decl, 4, short_strides, 1, 0, &hSo));

   /* 步长 16 放不下声明的末尾偏移 20：E_INVALIDARG，原因行写出条目号、字段、取值
    * 与四个缓冲的末尾偏移。 */
   args = gfx_args(hVs, hNone);
   args.hGeometryShader = hSo;
   expect_create_reject(&args, E_INVALIDARG, "entry 0 BufferStridesInBytes=16");
   CHECK(sink_contains("the declaration writes past the end of the buffer "
                       "stride"));
   CHECK(sink_contains("buffer end offsets 20/0/0/0"));
   CHECK(sink_contains("E_INVALIDARG (0x80070057) returned"));

   /* 同一份声明换成 20 的步长建成（用例 C 的裁剪、剔除与层号）。 */
   CHECK(create_so_shader(
      1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], shader_so2, h_rs,
      pos_in, 2, sig, 5, NULL, 0, decl, 4, so_strides_c, 1, 0, &hSoTwo));
   args = gfx_args(hSoTwo, hNone);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, pipeline_handle(),
                              rt_pipeline_handle()) == S_OK);
   {
      const struct so_item_expect expect_c[4] = {
         { 0, 0, 0, D3D12_SO_TARGET_CLIP_DISTANCE, 4, 0, 1 },
         { 0, 0, 4, D3D12_SO_TARGET_CULL_DISTANCE, 5, 1, 1 },
         { 0, 0, 8, D3D12_SO_TARGET_CLIP_DISTANCE, 2, 2, 2 },
         { 0, 0, 16, D3D12_SO_TARGET_LAYER, 0, 0, 1 },
      };

      check_so_plan(expect_c, 4, so_strides_c, 5, 1);
   }
   d3d12_pipeline_destroy(device_handle(), pipeline_handle());

   /* 内部设备不报变换反馈：E_NOTIMPL，原因写出能力名与取值。 */
   caps = d3d12_fake_backend_default_gfx_caps();
   caps.transform_feedback = false;
   d3d12_fake_backend_set_gfx_caps(&caps);
   args = gfx_args(hVs, hNone);
   args.hGeometryShader = hSoTwo;
   expect_create_reject(&args, E_NOTIMPL, "transformFeedback=0");
   CHECK(sink_contains("transform feedback is not enabled"));
   d3d12_fake_backend_set_gfx_caps(NULL);

   /* 两个句柄都带流输出：校验（两个入口共用）就拒绝。 */
   args = gfx_args(hSoTwo, hNone);
   args.hGeometryShader = hSo;
   expect_reject(&args, E_INVALIDARG,
                 "stream output is declared by more than one shader");
   CHECK(sink_contains("the vertex, geometry and domain handles"));

   /* 域源而没有外壳与域两段：域程序带声明放在几何句柄里，两个细分句柄为空，
    * 没有可写流输出的域阶段，回 E_INVALIDARG 并写出三个句柄。 */
   CHECK(create_so_shader(
      4, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_TRI_INTEGER_CW],
      shader_so_ds, h_rs, pos_in, 2, sig, 5, NULL, 0, decl, 4, so_strides_c, 1,
      0, &hDs));
   args = gfx_args(hVs, hNone);
   args.hGeometryShader = hDs;
   expect_reject(&args, E_INVALIDARG,
                 "the pipeline state has no domain stage to write stream output");
   CHECK(sink_contains("hGeometryShader=") && sink_contains("hHullShader="));

   d3d12_shader_destroy(device_handle(), hDs);
   d3d12_shader_destroy(device_handle(), hSoTwo);
   d3d12_shader_destroy(device_handle(), hSo);
   d3d12_shader_destroy(device_handle(), hVs);
   teardown();
}

/* 带流输出的管线状态带一个库引用：完全不查库，照普通建管线译与编，编译记录的表与
 * 用例 A 逐项相同。本档的单测不接 PanVK 一侧的序列化，库只能建成空的（往里加条目
 * 回 E_FAIL），因此"不查库"按两件事核对：给的下标 0 在空库里不存在，一旦查库必然
 * 写 "…PipelineIndex=0 has no entry in the N-entry library…" 与键前 8 字节；这一
 * 行与命中行都没有出现，即证明分支未进入。 */
static void
case_stream_output_library(void)
{
   static _Alignas(16) unsigned char lib_mem[1024];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HPIPELINELIBRARY hLibrary;
   D3D12DDI_HSHADER hSo, hNone;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[5];
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[7];
   struct d3d12_pipeline_gfx_stream_output so_out;
   unsigned compiles_before;

   memset(&hNone, 0, sizeof(hNone));
   setup();
   so_fill_case_a(sig, decl);
   CHECK(create_so_shader(
      1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], shader_so, h_rs,
      pos_in, 2, sig, 5, NULL, 0, decl, 7, so_strides_a, 2, 0, &hSo));
   hLibrary = create_empty_library(lib_mem, sizeof(lib_mem));

   args = gfx_args(hSo, hNone);
   args.LibraryReference.hLibrary = hLibrary;
   args.LibraryReference.PipelineIndex = 0;
   reset_log();
   compiles_before = d3d12_fake_backend_gfx_shader_call_count();
   hPso = pipeline_handle();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso,
                               rt_pipeline_handle()) == S_OK);
   /* 译与编照走：一次图形编译，表与用例 A 逐项相同。 */
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == compiles_before + 1);
   CHECK(sink_contains("stream output present (7 entries"));
   check_so_plan(so_expect_a, 7, so_strides_a, 0, 0);
   /* 库没有命中，也没有查库：查库未命中时写的原因行是 "…PipelineIndex=0 has no
    * entry in the N-entry library…"（没有库条目与键前 8 字节）。 */
   CHECK(!sink_contains("pipeline library hit"));
   CHECK(!sink_contains("has no entry in the"));
   CHECK(!sink_contains("PipelineIndex=0"));
   CHECK(d3d12_pipeline_gfx_stream_output(pso_mem, &so_out));
   CHECK(so_out.item_count == 7 && so_out.stage == D3D12_SO_STAGE_VERTEX);
   CHECK(live_pipeline_states() == 1);

   d3d12_pipeline_destroy(device_handle(), hPso);
   d3d12_pipeline_library_destroy(device_handle(), hLibrary);
   d3d12_shader_destroy(device_handle(), hSo);
   teardown();
}

/* 根签名带 ALLOW_STREAM_OUTPUT：建成，不写缺标志那一行。 */
static void
case_stream_output_root_flag(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hSo, hNone;
   D3D12DDI_HROOTSIGNATURE hRs;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[5];
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[7];

   memset(&hNone, 0, sizeof(hNone));
   setup();
   so_fill_case_a(sig, decl);
   hRs = create_root_signature_stream_output();
   CHECK(create_so_shader(
      1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], shader_so, hRs,
      pos_in, 2, sig, 5, NULL, 0, decl, 7, so_strides_a, 2, 0, &hSo));

   args = gfx_args(hSo, hNone);
   args.hRootSignature = hRs;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_contains("so=vs items=7"));
   CHECK(!sink_contains("lacks D3D12_ROOT_SIGNATURE_FLAG_ALLOW_STREAM_OUTPUT"));

   d3d12_pipeline_destroy(device_handle(), hPso);
   d3d12_shader_destroy(device_handle(), hSo);
   d3d12_root_signature_destroy(device_handle(), hRs);
   teardown();
}

/* ---- 10. 视图实例化 --------------------------------------------------------- */

/* 一条视图实例化位置：视口号与层号，次序同 D3D12DDI_VIEW_INSTANCE_LOCATION 的
 * 字段次序。 */
static D3D12DDI_VIEW_INSTANCE_LOCATION
vinst_location(uint32_t viewport, uint32_t layer)
{
   D3D12DDI_VIEW_INSTANCE_LOCATION location;

   location.ViewportArrayIndex = viewport;
   location.RenderTargetArrayIndex = layer;
   return location;
}

/* 建管线状态收视图实例化（D12-X12-VINST）：规则头的计划、按变体编、对象里的摘要
 * 与各份、缓存与管线库的排除、与流输出同时出现的拒绝。期望值按
 * 规则头的计划与视图实例化参数推得。 */
static void
case_view_instancing(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_VIEW_INSTANCE_LOCATION locations[2];
   D3D12DDI_HSHADER hVs, hPs;
   struct d3d12_pipeline_gfx_info info;
   struct d3d12_vinst_state vinst;
   const struct d3d12_fake_backend_gfx_shader_call *compile;
   void *variant0;
   unsigned base;

   memset(&locations, 0, sizeof(locations));
   setup();
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_vs, h_rs, pos_in, 2, board_vs_out, 1, &hVs));
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hPs));
   args = gfx_args(hVs, hPs);
   args.hElementLayout = h_layout;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;

   /* a 例不带掩码标志：两个视图到层 0、1，视口号都是 0 → 编一份，视图掩码是层
    * 掩码 0x3，视图号表 0x4、视口表 0。 */
   locations[0] = vinst_location(0, 0);
   locations[1] = vinst_location(0, 1);
   args.ViewInstancingDesc.ViewInstanceCount = 2;
   args.ViewInstancingDesc.pViewInstanceLocations = locations;
   args.ViewInstancingDesc.Flags = D3D12DDI_VIEW_INSTANCING_FLAG_NONE;

   reset_log();
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), &args) ==
         d3d12_pipeline_gfx_private_size());
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_pipeline_states() == 1);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 1);
   compile = d3d12_fake_backend_gfx_shader_call(0);
   CHECK(compile != NULL && compile->has_view_instancing);
   CHECK(compile->vi_view_mask == 0x3u);
   CHECK(compile->vi_view_index_to_view_id == 0x4u);
   CHECK(compile->vi_view_id_to_viewport == 0u);
   CHECK(!compile->vi_viewport_output);
   CHECK(sink_contains(", vinst views=2 mask=0x3 id=0x4 vp=0x00000000 "
                       "vp-out=0 variants=1"));
   /* 带视图实例化的管线状态不进运行时着色器缓存，管线库按份存段并按条目换用
    * （查库由 d3d12_pipeline_library_test 覆盖）；原因行写 view instancing present。 */
   CHECK(sink_contains("view instancing present (2 views, layer mask 0x3"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.view_instancing.view_count == 2);
   CHECK(info.view_instancing.layer_mask == 0x3u);
   CHECK(info.view_instancing.view_index_to_view_id == 0x4u);
   CHECK(info.view_instancing.view_id_to_viewport == 0u);
   CHECK(!info.view_instancing.mask_enabled);
   CHECK(!info.view_instancing.viewport_output);
   CHECK(info.view_instancing.variant_count == 3u);
   CHECK(info.view_instancing_variants == 1u);
   CHECK(d3d12_pipeline_gfx_view_instancing(pso_mem, &vinst));
   CHECK(vinst.layer_mask == 0x3u);
   /* 不带掩码标志：有效掩码不读命令列表的实例掩码，恒为层掩码。 */
   CHECK(d3d12_vinst_effective_mask(&vinst, 0) == 0x3u);
   /* 只有一份：越界写一行原因并交第 0 份。 */
   variant0 = d3d12_pipeline_gfx_get_vertex_shader(pso_mem);
   CHECK(variant0 == d3d12_pipeline_gfx_get_vertex_shader_variant(pso_mem, 0));
   CHECK(d3d12_pipeline_gfx_get_fragment_shader_variant(pso_mem, 0) ==
         compile->fragment_handle);
   CHECK(d3d12_pipeline_gfx_get_vertex_shader_variant(pso_mem, 2) == variant0);
   CHECK(sink_contains("variant 2 vertex shader asked for but the pipeline "
                       "state holds 1 variant(s); variant 0 is returned"));
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);

   /* 带掩码标志：按层掩码 0x3 的全部非空子集编三份，三次编译的掩码依次是
    * 0x1、0x2、0x3（calc-out 第二节）。 */
   args.ViewInstancingDesc.Flags =
      D3D12DDI_VIEW_INSTANCING_FLAG_ENABLE_VIEW_INSTANCE_MASKING;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_pipeline_states() == 1);
   /* 次序：第 0 条是第一次的编译、第 1 条是它的销毁、第 2～4 条是三次编译。 */
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 5);
   compile = d3d12_fake_backend_gfx_shader_call(2);
   CHECK(compile != NULL && compile->has_view_instancing);
   CHECK(compile->vi_view_mask == 0x1u);
   CHECK(compile->vi_view_index_to_view_id == 0x4u);
   compile = d3d12_fake_backend_gfx_shader_call(3);
   CHECK(compile != NULL && compile->vi_view_mask == 0x2u);
   compile = d3d12_fake_backend_gfx_shader_call(4);
   CHECK(compile != NULL && compile->vi_view_mask == 0x3u);
   CHECK(sink_contains(", vinst views=2 mask=0x3 id=0x4 vp=0x00000000 "
                       "vp-out=0 variants=3"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.view_instancing.mask_enabled);
   CHECK(info.view_instancing_variants == 3u);
   /* 带掩码标志：有效掩码按实例掩码的低两位选视图（实例掩码 0x2 选视图 1，
    * 视图 1 在层 1）。 */
   CHECK(d3d12_pipeline_gfx_view_instancing(pso_mem, &vinst));
   CHECK(d3d12_vinst_effective_mask(&vinst, 0x2u) == 0x2u);
   CHECK(d3d12_vinst_variant_index(vinst.layer_mask,
                                   d3d12_vinst_effective_mask(&vinst, 0x2u)) ==
         1u);
   CHECK(d3d12_vinst_effective_mask(&vinst, 0x0u) == 0x0u);
   /* 三份都交回后端：拆对象时记三条销毁。 */
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 8);
   CHECK(d3d12_fake_backend_gfx_shader_call(5) != NULL &&
         strcmp(d3d12_fake_backend_gfx_shader_call(5)->name,
                "gfx_shader:destroy") == 0);
   CHECK(d3d12_fake_backend_gfx_shader_call(7) != NULL &&
         strcmp(d3d12_fake_backend_gfx_shader_call(7)->name,
                "gfx_shader:destroy") == 0);

   /* 同一层号用两次（d 例，视口 0 与 1）：收下、逐视图展开，每个视图编一份单视图
    * 的着色器（视图掩码 0），号 1 依次是视图号 0、1，视口表取整份，层号都是 0；
    * 建成行之外另有一行逐视图展开的原因。 */
   locations[0] = vinst_location(0, 0);
   locations[1] = vinst_location(1, 0);
   base = d3d12_fake_backend_gfx_shader_call_count();
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == base + 2);
   compile = d3d12_fake_backend_gfx_shader_call(base);
   CHECK(compile != NULL && compile->has_view_instancing);
   CHECK(compile->vi_view_mask == 0u && compile->vi_view_index_to_view_id == 0u);
   CHECK(compile->vi_view_id_to_viewport == 0x00000100u);
   CHECK(compile->vi_viewport_output && compile->vi_layer == 0u);
   compile = d3d12_fake_backend_gfx_shader_call(base + 1);
   CHECK(compile != NULL && compile->vi_view_mask == 0u);
   CHECK(compile->vi_view_index_to_view_id == 1u && compile->vi_layer == 0u);
   CHECK(sink_contains(", vinst views=2 mask=0x0 id=0x0 vp=0x00000100 "
                       "vp-out=1 variants=2"));
   CHECK(sink_contains("view instancing drawn per view (2 draws per draw), "
                       "layers 0/0/0/0, 0 layer-0 fallback variant(s): the "
                       "same render target array index is used for two "
                       "views"));
   CHECK(d3d12_pipeline_gfx_view_instancing(pso_mem, &vinst));
   CHECK(vinst.per_view && vinst.mask_enabled);
   CHECK(d3d12_vinst_loop_views(&vinst, 0x2u) == 0x2u);
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);

   /* 层号 8（e 例）：不小于 min(maxMultiviewViewCount, 8)，逐视图展开，第一份写层
    * 号 8；层号非 0，另编一份层号 0 的（层号越出通道层数时绘制绑它，视图号相同）。 */
   locations[0] = vinst_location(0, 8);
   args.ViewInstancingDesc.ViewInstanceCount = 1;
   base = d3d12_fake_backend_gfx_shader_call_count();
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == base + 2);
   compile = d3d12_fake_backend_gfx_shader_call(base);
   CHECK(compile != NULL && compile->vi_view_mask == 0u &&
         compile->vi_layer == 8u);
   compile = d3d12_fake_backend_gfx_shader_call(base + 1);
   CHECK(compile != NULL && compile->vi_view_mask == 0u &&
         compile->vi_layer == 0u && compile->vi_view_index_to_view_id == 0u);
   CHECK(sink_contains("layers 8/0/0/0, 1 layer-0 fallback variant(s)"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.view_instancing_variants == 2u);
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);

   /* 层号 300 与 0xFFFFFFFF（规范的位置是 32 位无符号数，层号没有上限）：照样收，
    * 各编自己层号的一份与层号 0 的一份。 */
   locations[0] = vinst_location(0, 300);
   locations[1] = vinst_location(0, 0xffffffffu);
   args.ViewInstancingDesc.ViewInstanceCount = 2;
   base = d3d12_fake_backend_gfx_shader_call_count();
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == base + 4);
   compile = d3d12_fake_backend_gfx_shader_call(base + 1);
   CHECK(compile != NULL && compile->vi_layer == 0xffffffffu &&
         compile->vi_view_index_to_view_id == 1u);
   compile = d3d12_fake_backend_gfx_shader_call(base + 3);
   CHECK(compile != NULL && compile->vi_layer == 0u &&
         compile->vi_view_index_to_view_id == 1u);
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   args.ViewInstancingDesc.ViewInstanceCount = 1;

   /* 不带视图实例化的管线状态交给后端的参数与不带视图实例化参数时相同：没有视图实例化参数的
    * 副本，建成行没有 vinst 段。 */
   args = gfx_args(hVs, hPs);
   args.hElementLayout = h_layout;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() >= 1);
   compile =
      d3d12_fake_backend_gfx_shader_call(
         d3d12_fake_backend_gfx_shader_call_count() - 1);
   CHECK(compile != NULL && strcmp(compile->name, "gfx_shader:compile") == 0);
   CHECK(!compile->has_view_instancing);
   CHECK(!sink_contains("vinst views="));
   CHECK(!sink_contains("view instancing present"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.view_instancing.view_count == 0);
   CHECK(info.view_instancing_variants == 1u);
   CHECK(!d3d12_pipeline_gfx_view_instancing(pso_mem, &vinst));
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);

   /* 与流输出同时出现：回 E_NOTIMPL（PanVK 的变换反馈与多视图同用没有核实），
    * 这时还没有翻译与编译。 */
   {
      D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[5];
      D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[7];
      D3D12DDI_HSHADER hSo;

      memset(sig, 0, sizeof(sig));
      memset(decl, 0, sizeof(decl));
      so_fill_case_a(sig, decl);
      CHECK(create_so_shader(
         1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], shader_so,
         h_rs, pos_in, 2, sig, 5, NULL, 0, decl, 7, so_strides_a, 2, 0, &hSo));
      locations[0] = vinst_location(0, 0);
      locations[1] = vinst_location(0, 1);
      args = gfx_args(hVs, hPs);
      args.hGeometryShader = hSo;
      args.ViewInstancingDesc.ViewInstanceCount = 2;
      args.ViewInstancingDesc.pViewInstanceLocations = locations;
      args.ViewInstancingDesc.Flags = D3D12DDI_VIEW_INSTANCING_FLAG_NONE;
      reset_log();
      CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
            E_NOTIMPL);
      CHECK(sink_contains("stream output"));
      CHECK(sink_contains("E_NOTIMPL (0x80004001)"));
      CHECK(live_pipeline_states() == 0);
      d3d12_shader_destroy(device_handle(), hSo);
   }

   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hPs);
   teardown();
}

/* ---- 11. 强制采样数与无附件采样数 ------------------------------------------ */

/* 一条图形管线状态的计划与交给后端的两个取值。没有附件时按设备的无附件采样数上限
 * 判：Count=16 与 8 建成（假后端的格式能力只报 1 与 4，按格式判会拒绝），光栅化
 * 采样数是这一组里的值。有附件时计划把强制采样数交给后端：取值 4 配一个单采样渲染
 * 目标时交出 4、加宽覆盖掩码，两段缓存键的偏移 35 高位置一；与深度测试、多重采样
 * 目标同用的规范未定义组合照建，计划按 0 或照给，每种原因只写一行；取值 2 不合法，
 * 光栅化状态翻译按 0 写一行，计划里不再写。 */
static void
case_forced_sample_count(void)
{
   static _Alignas(16) unsigned char raster_mem[1024];
   static _Alignas(16) unsigned char raster_bad_mem[1024];
   static _Alignas(16) unsigned char ds_off_mem[1024];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs, hPs, hNone;
   D3D12DDI_RASTERIZER_DESC_0102 raster_desc;
   D3D12DDI_DEPTH_STENCIL_DESC_0095 ds_desc;
   D3D12DDI_HRASTERIZERSTATE hRaster, hRasterBad;
   D3D12DDI_HDEPTHSTENCILSTATE hDsOff;
   struct d3d12_pipeline_gfx_info info;
   struct d3d12_cache_key key_plain, key_widen;
   uint64_t plain_digest;
   const struct d3d12_fake_backend_gfx_shader_call *compile;

   memset(&hNone, 0, sizeof(hNone));
   setup();
   CHECK(create_shader(1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_vs, h_rs, NULL, 0, board_vs_out, 1, &hVs));
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hPs));

   /* 深度与模板测试都关的深度模板状态：强制采样数与深度模板同用是规范未定义的
    * 组合，要核加宽时须用它（setup 的缺省状态开着深度测试）。 */
   ds_desc = default_depth_stencil_desc();
   ds_desc.DepthEnable = 0;
   ds_desc.DepthWriteMask = 0;
   ds_desc.StencilEnable = 0;
   memset(ds_off_mem, 0, sizeof(ds_off_mem));
   memset(&hDsOff, 0, sizeof(hDsOff));
   hDsOff.pDrvPrivate = ds_off_mem;
   CHECK(d3d12_depth_stencil_state_calc_private_size(device_handle(), &ds_desc) >
         0);
   d3d12_depth_stencil_state_create(device_handle(), &ds_desc, hDsOff);

   /* 强制采样数 4 与 2 的光栅化状态：私有内存各一份，不动 setup 的 h_raster。 */
   raster_desc = default_rasterizer_desc();
   raster_desc.ForcedSampleCount = 4;
   memset(raster_mem, 0, sizeof(raster_mem));
   memset(&hRaster, 0, sizeof(hRaster));
   hRaster.pDrvPrivate = raster_mem;
   CHECK(d3d12_rasterizer_state_calc_private_size(device_handle(), &raster_desc) >
         0);
   d3d12_rasterizer_state_create(device_handle(), &raster_desc, hRaster);
   raster_desc.ForcedSampleCount = 2;
   memset(raster_bad_mem, 0, sizeof(raster_bad_mem));
   memset(&hRasterBad, 0, sizeof(hRasterBad));
   hRasterBad.pDrvPrivate = raster_bad_mem;
   CHECK(d3d12_rasterizer_state_calc_private_size(device_handle(), &raster_desc) >
         0);
   d3d12_rasterizer_state_create(device_handle(), &raster_desc, hRasterBad);

   /* 没有附件、Count=16：建成，光栅化采样数是 16，不强制、不加宽。 */
   args = gfx_args(hVs, hNone);
   args.SampleDesc.Count = 16;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.fsc.forced == 0);
   CHECK(info.fsc.no_attachment_samples == 16);
   CHECK(!info.fsc.widen);
   CHECK(info.fsc.note[0] == '\0');
   compile = d3d12_fake_backend_gfx_shader_call(
      d3d12_fake_backend_gfx_shader_call_count() - 1);
   CHECK(compile != NULL && compile->sample_count == 16);
   CHECK(compile != NULL && compile->forced_sample_count == 0);
   CHECK(sink_contains("fsc-forced=0 fsc-widen=0 fsc-no-attach=16"));
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);

   /* 没有附件、Count=8：同样建成。 */
   args = gfx_args(hVs, hNone);
   args.SampleDesc.Count = 8;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.fsc.forced == 0);
   CHECK(info.fsc.no_attachment_samples == 8);
   compile = d3d12_fake_backend_gfx_shader_call(
      d3d12_fake_backend_gfx_shader_call_count() - 1);
   CHECK(compile != NULL && compile->sample_count == 8);
   CHECK(info.rasterization_samples == 8);
   CHECK(info.sample_count == 8);
   d3d12_pipeline_destroy(device_handle(), hPso);

   /* 开发板实测的 uavonly_fsc_4/8/16：有像素着色器、ForcedSampleCount 取 4、8、16、
    * SampleDesc.Count=1、NumRenderTargets=0、DSVFormat=UNKNOWN、
    * SampleMask=0xffffffff。计划不强制、无附件采样数等于取值；管线信息的光栅化
    * 采样数与交给编译的采样数是同一个取值，sample_count 保持 SampleDesc.Count 的 1。
    * 对照 noout_samples_4：取值 0、SampleDesc.Count=4、无附件，光栅化采样数 4。 */
   {
      static _Alignas(16) unsigned char raster_uav_mem[3][1024];
      static const unsigned uav_forced[3] = {4u, 8u, 16u};
      char line[96];
      unsigned n;

      for (n = 0; n < 3; n++) {
         D3D12DDI_HRASTERIZERSTATE hRasterUav;

         raster_desc = default_rasterizer_desc();
         raster_desc.ForcedSampleCount = uav_forced[n];
         memset(raster_uav_mem[n], 0, sizeof(raster_uav_mem[n]));
         memset(&hRasterUav, 0, sizeof(hRasterUav));
         hRasterUav.pDrvPrivate = raster_uav_mem[n];
         CHECK(d3d12_rasterizer_state_calc_private_size(device_handle(),
                                                        &raster_desc) > 0);
         d3d12_rasterizer_state_create(device_handle(), &raster_desc,
                                       hRasterUav);

         args = gfx_args(hVs, hPs);
         args.hRasterizerState = hRasterUav;
         args.hDepthStencilState = hDsOff;
         args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
         args.SampleMask = 0xffffffffu;
         reset_log();
         CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
               S_OK);
         CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
         CHECK(info.fsc.forced == 0);
         CHECK(info.fsc.no_attachment_samples == uav_forced[n]);
         CHECK(!info.fsc.widen);
         CHECK(info.sample_count == 1);
         CHECK(info.rasterization_samples == uav_forced[n]);
         compile = d3d12_fake_backend_gfx_shader_call(
            d3d12_fake_backend_gfx_shader_call_count() - 1);
         CHECK(compile != NULL && compile->sample_count == uav_forced[n]);
         CHECK(compile != NULL && compile->forced_sample_count == 0);
         snprintf(line, sizeof(line),
                  "forced-samples=%u fsc-forced=0 fsc-widen=0 fsc-no-attach=%u",
                  uav_forced[n], uav_forced[n]);
         CHECK(sink_contains(line));
         d3d12_pipeline_destroy(device_handle(), hPso);
      }

      args = gfx_args(hVs, hPs);
      args.hDepthStencilState = hDsOff;
      args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
      args.SampleMask = 0xffffffffu;
      args.SampleDesc.Count = 4;
      reset_log();
      CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
      CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
      CHECK(info.fsc.forced == 0);
      CHECK(info.fsc.no_attachment_samples == 4);
      CHECK(info.sample_count == 4);
      CHECK(info.rasterization_samples == 4);
      CHECK(sink_contains("forced-samples=0 fsc-forced=0 fsc-widen=0 "
                          "fsc-no-attach=4"));
      d3d12_pipeline_destroy(device_handle(), hPso);
      CHECK(live_pipeline_states() == 0);
   }

   /* 取值 0 配一个单采样渲染目标：计划全 0，像素段的缓存键偏移 35 是 0。 */
   args = gfx_args(hVs, hPs);
   args.hDepthStencilState = hDsOff;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.fsc.forced == 0);
   CHECK(info.fsc.no_attachment_samples == 0);
   CHECK(!info.fsc.widen);
   CHECK(info.fsc.note[0] == '\0');
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso_mem, 0, &key_plain));
   CHECK(key_plain.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 0u);
   plain_digest = info.pixel_key_digest;
   d3d12_pipeline_destroy(device_handle(), hPso);

   /* 强制采样数 4 配同一个单采样渲染目标：计划交出 4 并加宽，编译收到 4，像素段的
    * 缓存键偏移 35 的加宽位置一。 */
   args.hRasterizerState = hRaster;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.fsc.forced == 4);
   CHECK(info.fsc.no_attachment_samples == 0);
   CHECK(info.fsc.widen);
   CHECK(info.fsc.note[0] == '\0');
   /* 有附件：光栅化采样数是 SampleDesc.Count 的 1，不取强制采样数。 */
   CHECK(info.rasterization_samples == 1);
   CHECK(info.sample_count == 1);
   compile = d3d12_fake_backend_gfx_shader_call(
      d3d12_fake_backend_gfx_shader_call_count() - 1);
   CHECK(compile != NULL && compile->sample_count == 1);
   CHECK(compile != NULL && compile->forced_sample_count == 4);
   CHECK(sink_contains("fsc-forced=4 fsc-widen=1 fsc-no-attach=0"));
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso_mem, 0, &key_widen));
   CHECK((key_widen.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] &
          D3D12_CACHE_KEY_FLAG_WIDEN_COVERAGE) != 0u);
   CHECK(memcmp(key_plain.bytes, key_widen.bytes, D3D12_CACHE_KEY_BYTES) != 0);
   /* 像素段的变体键摘要同样带上加宽一位（link 的像素键进摘要）。 */
   CHECK(info.pixel_key_digest != plain_digest);
   d3d12_pipeline_destroy(device_handle(), hPso);

   /* 强制采样数 4 与深度测试同用：规范未定义，照建、照给 4、照加宽（片元段按
    * 大于 1 与颜色渲染目标个数加宽），原因一行。 */
   args.hDepthStencilState = h_ds;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.fsc.forced == 4);
   CHECK(info.fsc.widen);
   CHECK(info.fsc.note[0] != '\0');
   CHECK(sink_count("ForcedSampleCount=4 with a depth-stencil view or "
                    "depth/stencil test is undefined, drawing anyway") == 1);
   d3d12_pipeline_destroy(device_handle(), hPso);

   /* 强制采样数 4 配多重采样渲染目标（Count=4）：规范未定义，按 0，原因一行。 */
   args.hDepthStencilState = hDsOff;
   args.SampleDesc.Count = 4;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.fsc.forced == 0);
   CHECK(!info.fsc.widen);
   CHECK(sink_count("ForcedSampleCount=4 with SampleDesc.Count=4 is undefined, "
                    "ForcedSampleCount ignored") == 1);
   d3d12_pipeline_destroy(device_handle(), hPso);

   /* 取值 2 不合法：光栅化状态的翻译按 0 并写一行原因，计划按 0、不再写。 */
   args = gfx_args(hVs, hPs);
   args.hDepthStencilState = hDsOff;
   args.hRasterizerState = hRasterBad;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.fsc.forced == 0);
   CHECK(!info.fsc.widen);
   CHECK(info.fsc.note[0] == '\0');
   CHECK(sink_contains("ForcedSampleCount=2 is not 0, 1, 4, 8 or 16"));
   CHECK(!sink_contains("ForcedSampleCount=2 with"));
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);

   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hPs);
   teardown();
}

/* ---- 12. 深度范围测试（D12-ADV） -------------------------------------------- */

/* 打开 DepthBoundsTestEnable 的深度模板状态，建在单独的内存上（不动 h_ds）。
 * write 为假时 DepthWriteMask 取 ZERO。 */
static D3D12DDI_HDEPTHSTENCILSTATE
create_depth_bounds_state(bool write)
{
   static _Alignas(16) unsigned char bounds_mem[1024];
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc = default_depth_stencil_desc();
   D3D12DDI_HDEPTHSTENCILSTATE h;

   desc.DepthBoundsTestEnable = 1;
   desc.DepthWriteMask = write ? 1 : 0;
   memset(bounds_mem, 0, sizeof(bounds_mem));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = bounds_mem;
   CHECK(d3d12_depth_stencil_state_calc_private_size(device_handle(), &desc) > 0);
   d3d12_depth_stencil_state_create(device_handle(), &desc, h);
   return h;
}

static void
case_depth_bounds_pso(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hVs, hPs, hNone;
   D3D12DDI_HDEPTHSTENCILSTATE hBounds;
   struct d3d12_pipeline_gfx_info info, plain;
   struct d3d12_cache_key key;
   struct d3d12_cache_key plain_vertex_key, plain_pixel_key;
   struct d3d12_cache_key bounds_vertex_key, bounds_pixel_key;
   const struct d3d12_fake_backend_gfx_shader_call *compile;

   setup();
   memset(&hNone, 0, sizeof(hNone));
   CHECK(create_board_vertex_shader(&hVs));

   /* 1. 没有像素着色器、DSV 是 D32：后端补一份只有序言的空片元着色器，三项参数
    * 按管线状态交下去；摘要按有像素段建成，绘制时绑它。这份程序不进运行时着色器
    * 缓存：像素段没有应用的缓存键；管线库按段存这一份（合成键的字节数 0）。 */
   hBounds = create_depth_bounds_state(true);
   args = gfx_args(hVs, hNone);
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.hDepthStencilState = hBounds;
   args.DSVFormat = DXGI_FORMAT_D32_FLOAT;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 1);
   compile = d3d12_fake_backend_gfx_shader_call(0);
   CHECK(compile != NULL && compile->depth_bounds &&
         compile->depth_write_enable &&
         compile->depth_format == (uint32_t)DXGI_FORMAT_D32_FLOAT);
   CHECK(compile->fragment_entry_point == NULL);
   CHECK(sink_contains("DepthBoundsTestEnable=1 and DSVFormat=40 with no pixel "
                       "shader; a shader that checks the depth bounds is compiled"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.has_pixel && info.dsv_format == DXGI_FORMAT_D32_FLOAT);
   CHECK(info.depth_stencil.depth_bounds_test_enable);
   CHECK(info.depth_stencil.depth_write_enable);
   CHECK(info.pixel_program_version == 0);
   CHECK(d3d12_pipeline_gfx_get_fragment_shader(pso_mem) ==
         compile->fragment_handle);
   CHECK(!d3d12_pipeline_gfx_get_cache_key(pso_mem, D3D12_GFX_SHADER_PIXEL, &key));
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   CHECK(d3d12_fake_backend_gfx_shader_call(1)->fragment_handle ==
         compile->fragment_handle);
   d3d12_depth_stencil_state_destroy(device_handle(), hBounds);

   /* 2. 同一个状态而没有深度附件（DSVFormat 为 UNKNOWN）：深度范围测试不进管线，
    * 三项参数为假与 0，没有像素着色器时也不补片元段。 */
   hBounds = create_depth_bounds_state(true);
   args = gfx_args(hVs, hNone);
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.hDepthStencilState = hBounds;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   compile = d3d12_fake_backend_gfx_shader_call(
      d3d12_fake_backend_gfx_shader_call_count() - 1);
   CHECK(compile != NULL && !compile->depth_bounds && compile->depth_format == 0);
   CHECK(!sink_contains("a shader that checks the depth bounds is compiled"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(!info.has_pixel && info.dsv_format == DXGI_FORMAT_UNKNOWN);
   CHECK(d3d12_pipeline_gfx_get_fragment_shader(pso_mem) == NULL);
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   d3d12_depth_stencil_state_destroy(device_handle(), hBounds);

   /* 3. 带 [earlydepthstencil] 的像素着色器、深度写打开：编译摘要去掉提前深度
    * 测试，并写一行原因（对象、DepthWriteMask 与原因）。 */
   hBounds = create_depth_bounds_state(true);
   CHECK(create_shader(0,
                       &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_EARLYDEPTH],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hPs));
   d3d12_fake_backend_set_gfx_fragment_summary(false, false, false, false, true);
   args = gfx_args(hVs, hPs);
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.hDepthStencilState = hBounds;
   args.DSVFormat = DXGI_FORMAT_D32_FLOAT;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(sink_contains("DepthWriteMask=1: depth bounds reads the stored depth "
                       "before this fragment's write; the pixel shader is "
                       "compiled without early_fragment_tests"));
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(!info.fragment_early_fragment_tests);
   CHECK(info.has_pixel);
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   d3d12_depth_stencil_state_destroy(device_handle(), hBounds);
   d3d12_shader_destroy(device_handle(), hPs);
   d3d12_fake_backend_set_gfx_fragment_summary(false, false, false, false,
                                               false);

   /* 4. 像素变体键带上深度范围测试：与没有它、其余相同的管线状态相比，像素键的
    * 摘要不同，顶点键的摘要相同。 */
   CHECK(create_shader(0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                       shader_ps, h_rs, NULL, 0, NULL, 0, &hPs));
   args = gfx_args(hVs, hPs);
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.hDepthStencilState = h_ds;
   args.DSVFormat = DXGI_FORMAT_D32_FLOAT;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &plain));
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso_mem, D3D12_GFX_SHADER_VERTEX,
                                          &plain_vertex_key));
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso_mem, D3D12_GFX_SHADER_PIXEL,
                                          &plain_pixel_key));
   CHECK(plain_vertex_key.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 0u);
   CHECK(plain_pixel_key.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 0u);
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);

   hBounds = create_depth_bounds_state(true);
   args.hDepthStencilState = hBounds;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.pixel_key_digest != plain.pixel_key_digest);
   CHECK(info.vertex_key_digest == plain.vertex_key_digest);
   /* 缓存键（不是变体键的摘要）在偏移 35 带深度范围测试与深度写两位：同一组
    * 着色器、只改 DepthBoundsTestEnable 的两条管线状态，两段的键都不同，第二条
    * 不会命中第一条存下的条目。深度写打开时为 0x40 | 0x20。 */
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso_mem, D3D12_GFX_SHADER_VERTEX,
                                          &bounds_vertex_key));
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso_mem, D3D12_GFX_SHADER_PIXEL,
                                          &bounds_pixel_key));
   CHECK(bounds_vertex_key.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] ==
         (uint8_t)(D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS |
                   D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS_WRITE));
   CHECK(bounds_pixel_key.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] ==
         (uint8_t)(D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS |
                   D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS_WRITE));
   CHECK(!d3d12_cache_key_equal(&plain_vertex_key, &bounds_vertex_key));
   CHECK(!d3d12_cache_key_equal(&plain_pixel_key, &bounds_pixel_key));
   CHECK(d3d12_fake_backend_gfx_shader_call(
            d3d12_fake_backend_gfx_shader_call_count() - 1)
            ->depth_bounds);
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   d3d12_depth_stencil_state_destroy(device_handle(), hBounds);
   d3d12_shader_destroy(device_handle(), hPs);

   d3d12_shader_destroy(device_handle(), hVs);
   teardown();
}

/* 网格管线：网格加像素、放大加网格加像素、只有网格三种建成；
 * 网格加顶点、网格加几何、只有放大、网格带流输出声明、网格的和视图实例化走进
 * 逐视图展开五种回 E_INVALIDARG；带网格段的管线不查、不存缓存与管线库，同一
 * 原因只写一行。 */
static void
case_mesh(void)
{
   const struct d3d12_dxil_corpus_entry *ms_tri =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_MS_TRI];
   const struct d3d12_dxil_corpus_entry *ms_payload =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_MS_PAYLOAD];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hMesh, hMesh2, hAmp, hPs, hVs, hSo;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vertex_out[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 primitive_out[1];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ps_in[1];
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl;
   uint32_t strides[1];
   D3D12DDI_HSHADER hNone;
   const struct d3d12_fake_backend_gfx_shader_call *compile, *destroy;
   struct d3d12_pipeline_gfx_info info;

   memset(&hNone, 0, sizeof(hNone));
   setup();

   /* 网格段的顶点输出组（SV_Position、COLOR0）与图元输出组（SV_PrimitiveID，
    * 不占寄存器）；像素段读 COLOR0（寄存器 1）。 */
   signature_entry(&vertex_out[0], 1, 0, 0xf);
   signature_entry(&vertex_out[1], 0, 1, 0xf);
   signature_entry(&primitive_out[0], 7, 0xffffffffu, 0);
   signature_entry(&ps_in[0], 0, 1, 0xf);

   CHECK(create_mesh_shader(ms_tri, shader_mesh, h_rs, vertex_out, 2, NULL, 0,
                            &hMesh));
   CHECK(create_mesh_shader(ms_payload, shader_mesh2, h_rs, vertex_out, 2, NULL,
                            0, &hMesh2));
   CHECK(create_shader(D3D12_DXIL_SHADER_AMPLIFICATION,
                       &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_AS_BASIC],
                       shader_amp, h_rs, NULL, 0, NULL, 0, &hAmp));
   CHECK(create_shader(D3D12_DXIL_SHADER_PIXEL,
                       &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_PS_MESH_COLOR],
                       shader_ps_mesh, h_rs, ps_in, 1, NULL, 0, &hPs));
   CHECK(create_shader(D3D12_DXIL_SHADER_VERTEX,
                       &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                       shader_vs, h_rs, NULL, 0, board_vs_out, 1, &hVs));
   memset(&decl, 0, sizeof(decl));
   decl.Stream = 0;
   decl.OutputSlot = 0;
   decl.RegisterIndex = 1;
   decl.RegisterMask = 0xf;
   strides[0] = 4;
   CHECK(create_so_shader(D3D12_SHADER_KIND_NO_PROGRAM, NULL, shader_so, h_rs,
                          NULL, 0, NULL, 0, NULL, 0, &decl, 1, strides, 1, 0,
                          &hSo));

   /* 1. 网格 + 像素：建成，后端收到网格段与片元段，没有顶点段；对象记网格段
    * 与两位标志，按段取网格段指针。 */
   args = gfx_args(hNone, hPs);
   args.hMeshShader = hMesh;
   reset_log();
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), &args) > 0);
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(live_pipeline_states() == 1);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.has_mesh && !info.has_amplification && info.has_pixel);
   CHECK(info.mesh_program_version != 0 && info.vertex_program_version == 0);
   CHECK(d3d12_pipeline_gfx_has_mesh(pso_mem));
   CHECK(d3d12_pipeline_gfx_get_vertex_shader(pso_mem) == NULL);
   CHECK(d3d12_pipeline_gfx_get_mesh_shader(pso_mem) != NULL);
   CHECK(d3d12_pipeline_gfx_get_task_shader(pso_mem) == NULL);
   CHECK(d3d12_pipeline_gfx_get_fragment_shader(pso_mem) != NULL);
   CHECK(!d3d12_pipeline_gfx_get_cache_key(pso_mem, D3D12_GFX_SHADER_VERTEX,
                                           &(struct d3d12_cache_key){0}));
   CHECK(!d3d12_pipeline_gfx_get_cache_key(pso_mem, D3D12_GFX_SHADER_PIXEL,
                                           &(struct d3d12_cache_key){0}));
   compile = last_gfx_compile();
   CHECK(compile != NULL);
   if (compile != NULL) {
      CHECK(compile->vertex_spirv == NULL && compile->mesh_spirv != NULL);
      CHECK(compile->task_spirv == NULL && compile->fragment_spirv != NULL);
      CHECK(compile->mesh_handle != NULL && compile->vertex_handle == NULL);
      CHECK(compile->primitive_input_count == 0);
   }
   CHECK(sink_contains("mesh stage present (mesh shader hash"));
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   destroy = d3d12_fake_backend_gfx_shader_call(
      d3d12_fake_backend_gfx_shader_call_count() - 1);
   CHECK(destroy != NULL && destroy->mesh_handle != NULL &&
         destroy->vertex_handle == NULL);

   /* 2. 放大 + 网格 + 像素：放大段与网格段都译、都编；后端收到两段码流。 */
   args = gfx_args(hNone, hPs);
   args.hMeshShader = hMesh2;
   args.hAmplificationShader = hAmp;
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.has_mesh && info.has_amplification);
   CHECK(d3d12_pipeline_gfx_get_task_shader(pso_mem) != NULL);
   compile = last_gfx_compile();
   CHECK(compile != NULL);
   if (compile != NULL)
      CHECK(compile->task_spirv != NULL && compile->mesh_spirv != NULL &&
            compile->task_handle != NULL);
   CHECK(sink_count("mesh stage present (mesh shader hash") == 1);
   d3d12_pipeline_destroy(device_handle(), hPso);

   /* 3. 只有网格（没有像素段）：建成，片元段为空。 */
   args = gfx_args(hNone, hNone);
   args.hMeshShader = hMesh;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.has_mesh && !info.has_pixel);
   compile = last_gfx_compile();
   CHECK(compile != NULL && compile->fragment_spirv == NULL);
   d3d12_pipeline_destroy(device_handle(), hPso);

   /* 4. 网格 + 顶点：回 E_INVALIDARG，原因写出两个句柄。 */
   args = gfx_args(hVs, hNone);
   args.hMeshShader = hMesh;
   expect_reject(&args, E_INVALIDARG, "hMeshShader=");
   expect_reject(&args, E_INVALIDARG, "hVertexShader=");

   /* 5. 网格 + 几何：回 E_INVALIDARG，原因写出几何句柄（几何对象是顶点对象，
    * 在句柄组合这一步就拒绝，不查种类）。 */
   args = gfx_args(hNone, hNone);
   args.hMeshShader = hMesh;
   args.hGeometryShader = hVs;
   expect_reject(&args, E_INVALIDARG, "hGeometryShader=");

   /* 6. 只有放大段、没有网格段：回 E_INVALIDARG。 */
   args = gfx_args(hNone, hNone);
   args.hAmplificationShader = hAmp;
   expect_reject(&args, E_INVALIDARG, "only compiled together with a mesh stage");

   /* 7. 网格 + 流输出声明：回 E_INVALIDARG，原因写出声明的条数。 */
   args = gfx_args(hNone, hNone);
   args.hMeshShader = hMesh;
   args.hGeometryShader = hSo;
   expect_reject(&args, E_INVALIDARG, "stream output declaration");

   /* 8. 网格 + 视图实例化而计划走进逐视图展开（两个视图用同一层号）：回
    * E_INVALIDARG，网格管线只走多视图路径。 */
   {
      static D3D12DDI_VIEW_INSTANCE_LOCATION locations[2] = {
         { 0, 0 }, { 0, 0 },
      };

      args = gfx_args(hNone, hNone);
      args.hMeshShader = hMesh;
      args.ViewInstancingDesc.ViewInstanceCount = 2;
      args.ViewInstancingDesc.pViewInstanceLocations = locations;
      expect_reject(&args, E_INVALIDARG, "drawn per view");
   }

   CHECK(live_pipeline_states() == 0);
   /* 以上拒绝都没有调图形编译（第 1～3 次建成各调一次，已随销毁清掉计数之外的
    * 调用都在前面核过）。 */
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 6);

   d3d12_shader_destroy(device_handle(), hSo);
   d3d12_shader_destroy(device_handle(), hVs);
   d3d12_shader_destroy(device_handle(), hPs);
   d3d12_shader_destroy(device_handle(), hAmp);
   d3d12_shader_destroy(device_handle(), hMesh2);
   d3d12_shader_destroy(device_handle(), hMesh);
   teardown();
}

/* 网格管线状态进库：第 5 版起网格也按段存，要经 PanVK 一侧序列化各段。本测试用假
 * 后端，各段的"着色器对象"不是 PanVK 对象，交进序列化会在 vk_object 的类型断言里
 * 中止，因此这一例不在本文件里存入。网格条目的存入、读校验与往返由
 * d3d12_pipeline_library_test（真后端）覆盖。 */


int
main(void)
{
   case_route();
   case_internal_pipeline();
   case_vertex_pixel();
   case_zero_binding();
   case_board_blend();
   case_pixel_summary();
   case_uav_stages();
   case_compile_failed();
   case_rejections();
   case_library_references();
   case_null_attachments();
   case_line_state();
   case_forced_sample_count();
   case_gfx_caps();
   case_vertex_input_32();
   case_vertex_input_format_caps();
   case_compute_still_builds();
   case_dxbc_same_shape();
   case_dxbc_interp_two();
   case_geometry();
   case_untessellated_patch();
   case_viewport_index();
   case_writes_layer();
   case_dxbc_vs_dxil_ps();
   case_dxbc_depth_ps();
   case_pixel_cbv_pipeline();
   case_pixel_sysval_check();
   case_tessellation();
   case_mesh();
   /* 网格管线状态进库由 d3d12_pipeline_library_test（真后端）覆盖；本文件的假后端
    * 不能提供 PanVK 序列化用的着色器对象。 */
   case_stream_output_vertex();
   case_stream_output_geometry();
   case_stream_output_domain();
   case_stream_output_no_program();
   case_stream_output_rasterization();
   case_stream_output_rejections();
   case_stream_output_root_flag();
   case_stream_output_library();
   case_view_instancing();
   case_depth_bounds_pso();

   d3d12_log_set_sink(NULL, NULL);
   d3d12_log_reset_for_test();
   printf("d3d12_pipeline_gfx_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
