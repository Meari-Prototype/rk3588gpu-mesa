/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 命令签名与间接执行的单测（meson test，套件 d3d12，名称按被测模块的文档号；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_indirect 装进设备核心表与命令列表表之后调用，与运行时
 * 走的是同一条路：命令签名的三项（设备核心表下标 71～73）与间接执行一项（命令
 * 列表表下标 16）。签名对象只是 CPU 一侧的数据：创建与销毁不调后端，因此签名
 * 一侧的用例用一份清零的结构建出，不需要假后端与假 kmod 设备。执行一侧的设备、
 * 缓冲、管线状态与命令列表用假后端与假运行时建出（模块文档
 * rk3588gpu-win/docs/d3d12/commands/dispatch-indirect/）。1088 经 d3d12_caps_get 查询，核对
 * 报 1_0。
 *
 * 用例与模块文档的"电脑上的检查"逐条对应：
 *   1. 按区填表：三个设备核心表项与命令列表表的间接执行一项非空；命令列表表
 *      其余项不被本区写入。
 *   2. 参数表：纯函数按全部 12 种参数类型算字节数（D3D12DDI_INDIRECT_ARGUMENT_TYPE_
 *      各类型的 DDI 结构大小），按紧密排布算每个参数的偏移与一条命令的字节数。
 *   3. 私有内存：参数为空时返回 0 并写一行原因；个数 1 与 3 时为对象头部加对应
 *      项数的参数表；个数超过上限时按上限算。
 *   4. 参数类型：头文件里定义的 0～11 逐个输入，五类动作参数（DRAW、DRAW_INDEXED、
 *      DISPATCH、DISPATCH_RAYS 与 DISPATCH_MESH）收下（光线追踪派发的步长按一条
 *      命令的 104 字节给足）；单个参数时没有动作参数，改列表状态的参数返回
 *      E_INVALIDARG（一条原因），表外取值（12、0x80000000、0xFFFFFFFF）返回
 *      E_INVALIDARG（另一条原因）。同一原因只写第一次，没有一条返回 E_NOTIMPL。
 *   5. ByteStride：只有一个 DISPATCH 时 0、8（小于 12）与 14（不是 4 的倍数）
 *      拒绝，12、16 收下，收下的步长经只读查询核对；同一原因只写第一次。
 *   6. 五类动作签名：DRAW、DRAW_INDEXED、DISPATCH、DISPATCH_RAYS 与 DISPATCH_MESH
 *      各建出一个，步长不小于一条命令且是 4 的倍数时收下，不足时拒绝；种类、动作
 *      参数、一条命令的字节数与参数表经只读查询核对（网格派发是图形签名、12 字节，
 *      光线追踪派发是光线追踪签名、104 字节、100 拒绝）。
 *   7. 参数个数：0 个与超过 128 个返回 E_INVALIDARG；两个动作参数返回 E_INVALIDARG；
 *      描述数组为空而个数非 0 返回 E_INVALIDARG。
 *   8. 动作参数的位置与缓冲参数：零个动作参数（只有顶点与索引缓冲、只有根视图）、
 *      动作不在最后、索引缓冲配非带索引绘制、派发签名带顶点缓冲各返回 E_INVALIDARG；
 *      改根参数的参数放在动作参数之前而没有带根签名时返回 E_INVALIDARG；光线追踪派发
 *      按派发一类收下（104 字节、计算根签名），它与网格派发都不带顶点与索引缓冲
 *      参数，网格派发仍按图形签名收下。
 *   9. 根签名与节点掩码：根签名为空与非空都收下，非空的句柄原样存下；节点掩码
 *      0、1 收下，2 拒绝。
 *  10. 建拆与日志：建成行（含种类与一条命令的字节数）与销毁行；销毁没有建出的
 *      对象只写一行原因；销毁之后再查询回未建出。
 *  11. 空参数：设备、私有内存各为空一次。
 *  12. 能力：1088 报 1_1（11），DataSize=4（开发板实测）收下，超出 DataSize 的
 *      字节不动；大小 0、8 拒绝。
 *  13. 没有计数缓冲：MaxCommandCount 0 什么也不做；1 条与多条按步长逐条展开，
 *      后端收到参数缓冲与各条的偏移；同一次录制里第二次不再重绑、不再上传。
 *  14. 有计数缓冲：内部计算着色器改写（绑内部着色器、推常量、派发各一次）、
 *      一条屏障（着色器写到间接读），之后重新绑应用的着色器与重传根参数，再从
 *      临时缓冲展开同样的条数（偏移按 12 字节递增）。
 *  15. 临时缓冲在池复位后复用：关闭、池复位、再复位列表之后，同一请求不再新建
 *      块，展开的条数与偏移相同。
 *  16. 拒绝：签名不是建出的对象、参数与计数缓冲的句柄为空、资源不是建出的缓冲、
 *      偏移不对齐、偏移加所需字节数越过 Width、64 位溢出（两个缓冲各一条）；都
 *      不录命令、不报列表错误。
 *  17. 图形签名：绘制、带索引绘制与带计数缓冲各录一次 cmd_draw_indirect，后端
 *      收到带索引、条数上限、步长与缓冲里的偏移；参数缓冲区间按
 *      (MaxCommandCount - 1) × 步长 + 一条命令的字节数核对（Width 越过边界时写
 *      原因、不录）；不派内部着色器、不结束通道；带索引绘制没有索引缓冲时由
 *      绘制前的核对拒绝；派发签名同一公式（Width 28 展开两次、27 拒绝）。
 *  18. 状态参数的排布：五种排布按 calc 第一节核对每个参数的偏移、字节数与一条命令
 *      的字节数（纯函数）；表项里的槽号、目的偏移与个数取到。
 *  19. 带状态参数的签名：五种排布各用一份相符的根签名建出，核对种类、动作参数的
 *      偏移、四个只读查询与参数表；compute 的步长 32、38 拒绝，36、40 收下，原因
 *      短语各一条；只改顶点与索引缓冲的签名不带根签名也收下。
 *  20. 状态参数的拒绝：不带根签名、下标越过根签名、类型不符、根常量的个数为 0 与
 *      范围、两个递增常量、两个索引缓冲、顶点槽 32 与重复槽各一条，字段、取值与
 *      短语逐个核；同一原因只写第一次；顶点槽 31 收下。
 *  21. 改列表状态的图形签名：补丁表按列表的图形根签名换算（根常量的每个字、根
 *      视图的低与高半、递增常量、顶点与索引缓冲），动作偏移、步长与区间取自
 *      calc 第二、八节；顶点槽只留管线状态引用到、且不是零绑定的槽；列表没有
 *      绑定索引缓冲时照样录；两个管线状态各给一遍图元重启的开关；执行之后一次
 *      普通带索引绘制重新绑顶点缓冲、索引缓冲与拓扑并重推推常量；根参数的类型
 *      不符、列表没有图形根签名各写原因、不录。
 *  22. 改列表状态的计算签名：补丁表按列表的计算根签名换算（根 UAV 的两个半与根
 *      常量的两个字，没有顶点与索引缓冲项），动作偏移与区间取自 calc 第二、八
 *      节；带计数缓冲时内部着色器从动作偏移起改写、展开的派发参数从临时缓冲按
 *      12 字节读，状态值仍从参数缓冲按签名步长读；执行之后计算绑定点的推常量置
 *      脏，下一次派发重新上传；列表没有计算根签名写原因、不录。
 *  23. 网格派发的间接执行：只含 DISPATCH_MESH 的图形签名在网格管线上录一次
 *      cmd_draw_mesh_indirect（步长 12、16、32 与条数、偏移原样交，0 条什么也不
 *      录），带计数缓冲时交 cmd_draw_mesh_indirect_count；两个缓冲的区间核对照旧；
 *      列表上是顶点管线时写原因、不录。
 *  24. 改状态的网格派发：根常量加 DISPATCH_MESH 的签名交一次
 *      cmd_draw_mesh_indirect_state，补丁表按 R1 换算、动作偏移 8、步长 20，带计数
 *      缓冲时两个缓冲原样交出；区间越过宽度、列表不是网格管线各写原因、不录；
 *      执行之后只把图形绑定点的推常量置脏。
 *  25. 光线追踪派发的间接执行（不改状态）：只含 DISPATCH_RAYS 的签名在
 *      SetPipelineState1 设的光追管线状态之后录后端的 cmd_trace_rays_indirect2，
 *      0 条什么也不录；1 条绑管线、设栈大小、派发各一次（参数缓冲与偏移 0）；
 *      同一次录制里再来 1 条只录派发（偏移 8）；步长 112、条数 3、偏移 16 时后端
 *      收到 16、128、240 三次，都没有内部着色器与屏障。
 *  26. 光线追踪派发的间接执行（带计数缓冲）：先经内部着色器 indirect_rays_count
 *      派发一次（临时缓冲按 3 × 104 字节分配），一条屏障把着色器写接到间接读与
 *      着色器读，之后重做光追准备（绑管线与设栈大小各一次），再从临时缓冲按 104
 *      字节递增录三次；执行之后列表上绑着的就是光追管线，直接派发不再重绑、不再
 *      设栈大小。
 *  27. 光线追踪派发的拒绝：列表没有设光追管线状态、设的是计算管线各写一行原因
 *      （含签名带 DISPATCH_RAYS 参数）、后端一次也不调；有谓词时区间开在状态核对
 *      之后、关在派发之后。
 *  28. 改根参数的间接光追派发：根常量加 DISPATCH_RAYS 的签名在光追管线状态之后交
 *      一次 cmd_trace_rays_indirect_state，补丁表按列表的计算根签名换算（两个根常量
 *      写进推常量 2、3）、动作偏移 8、步长 112；光追准备推的阶段位是六个光追阶段之
 *      或（0x3f00）；带计数缓冲时内部着色器把 2 × 104 字节改写进命令池的临时缓冲，
 *      动作参数按 104 字节从临时缓冲读、状态值仍按 112 字节从参数缓冲读；列表的计算
 *      根签名与签名不符时写一行原因、跳过整次执行；后端失败时列表进出错态。
 *  29. 改列表状态的光线追踪派发里的递增常量：根常量两个双字加一项递增常量（目的偏移
 *      2）与 DISPATCH_RAYS 的签名收下，补丁表三项——根常量的两个字写进推常量 2、3，
 *      递增常量一项的目的双字是 4（推常量起点 2 加目的偏移 2）、源偏移 8；条数 3 时
 *      后端一次收下整张表与步长 112，详细行写"incrementing constant set"；命令序号
 *      由 PanVK 逐条写进那一格（单测在 panvk_istat_test）。

 */
// 文档：D12-CMD-DINDR

#include "d3d12_adapter.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_cmd_draw.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_cmd_root.h"
#include "d3d12_cmd_signature.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_dxil_program.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_pipeline_gfx.h"
#include "d3d12_policy.h"
#include "d3d12_resource.h"
#include "d3d12_root_signature.h"
#include "d3d12_rt_state_object.h"
#include "d3d12_rtp_probe_lib.h"
#include "d3d12_shader.h"
#include "d3d12_state_objects.h"

/* 放行门固定放行、能力回答的两个实验开关取缺省（d3d12_cmd_dispatch_test.c 的
 * 写法）：OpenAdapter12 走真入口，不读这台电脑的开关与名单。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12indirecttest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
   NULL, NULL, NULL, NULL,
};
static const struct d3d12_caps_switches caps_defaults = { NULL, NULL };

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* ---- 日志收集器 ------------------------------------------------------------ */

static char sink_buf[64 * 1024];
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

/* 收集到的日志里子串出现的次数，用于核对"同一原因只写第一次"。 */
static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   size_t n = strlen(sub);
   int count = 0;

   while ((p = strstr(p, sub)) != NULL) {
      count++;
      p += n;
   }
   return count;
}

#define N_ELEMENTS(a) (sizeof(a) / sizeof((a)[0]))

/* ---- 设备、表与签名内存 ---------------------------------------------------- */

static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;

/* 签名对象的私有内存。对象字节数由 private_size 回答，这里给足并核对够用；
 * 每个用例用独立的一份，避免上一份的魔数影响本次的判断。带状态参数的签名最多
 * 7 项参数，对象头部加 7 个表项约 216 字节。 */
static uint64_t sig_mem[64];
static uint64_t sig_mem2[64];
static uint64_t sig_mem3[64];

/* 根签名句柄的 pDrvPrivate 用一个不对齐的地址：只核对原样存下，不解引用。 */
#define TEST_ROOT_SIGNATURE ((void *)(uintptr_t)0x4000C0DEu)

static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = &dev_mem;
   return hDevice;
}

static D3D12DDI_HCOMMANDSIGNATURE
make_signature(uint64_t *mem)
{
   D3D12DDI_HCOMMANDSIGNATURE hSignature;

   memset(&hSignature, 0, sizeof(hSignature));
   hSignature.pDrvPrivate = mem;
   return hSignature;
}

/* 装好 indirect 一区的表。设备核心表与命令列表表都先清零：本区写设备核心表的三
 * 项与命令列表表的间接执行一项，其余项仍是空。 */
static void
setup_table(void)
{
   struct d3d12_ddi_tables table_list;

   memset(&core_table, 0, sizeof(core_table));
   memset(&cl_table, 0, sizeof(cl_table));
   memset(&table_list, 0, sizeof(table_list));
   table_list.device_core = &core_table;
   table_list.command_list = &cl_table;
   d3d12_ddi_area_indirect(&table_list);
}

/* 一份只含一个 DISPATCH 的签名描述：步长 12、节点掩码 0、根签名为空。各用例只
 * 改自己要试的字段。desc 的生命周期由调用方给。 */
static D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001
make_args(D3D12DDI_INDIRECT_ARGUMENT_DESC *desc)
{
   D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args;

   memset(&args, 0, sizeof(args));
   memset(desc, 0, sizeof(*desc));
   desc->Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH;
   args.ByteStride = D3D12_INDIRECT_DISPATCH_ARGS_SIZE;
   args.NumArgumentDescs = 1;
   args.pArgumentDescs = desc;
   args.NodeMask = 0;
   return args;
}

/* 一份把调用方的描述数组原样装进描述结构的签名描述：步长与个数由调用方给，
 * 节点掩码 0、根签名为空。 */
static D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001
make_args_n(D3D12DDI_INDIRECT_ARGUMENT_DESC *desc, UINT count, UINT stride)
{
   D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args;

   memset(&args, 0, sizeof(args));
   args.ByteStride = stride;
   args.NumArgumentDescs = count;
   args.pArgumentDescs = desc;
   args.NodeMask = 0;
   return args;
}

static HRESULT
create_signature(uint64_t *mem,
                 const D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 *args)
{
   return core_table.pfnCreateCommandSignature(make_device(), args,
                                               make_signature(mem));
}

static void
destroy_signature(uint64_t *mem)
{
   core_table.pfnDestroyCommandSignature(make_device(), make_signature(mem));
}

/* ---- 改列表状态的签名：参数描述、根签名 ------------------------------------ */

/* 一个参数的类型与它用到的字段：顶点缓冲的槽号、根参数下标、目的偏移与 32 位值
 * 个数。用不到的字段写 0。 */
struct sig_arg {
   D3D12DDI_INDIRECT_ARGUMENT_TYPE type;
   uint32_t slot;
   uint32_t dest;
   uint32_t count;
};

/* 把一份简写的参数表填进 DDI 的描述数组（调用方给出数组与项数）。 */
static void
fill_args(D3D12DDI_INDIRECT_ARGUMENT_DESC *desc, const struct sig_arg *args,
          UINT count)
{
   UINT i;

   for (i = 0; i < count; i++) {
      memset(&desc[i], 0, sizeof(desc[i]));
      desc[i].Type = args[i].type;
      switch (args[i].type) {
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW:
         desc[i].VertexBuffer.Slot = args[i].slot;
         break;
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT:
         desc[i].Constant.RootParameterIndex = args[i].slot;
         desc[i].Constant.DestOffsetIn32BitValues = args[i].dest;
         desc[i].Constant.Num32BitValuesToSet = args[i].count;
         break;
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW:
         desc[i].ConstantBufferView.RootParameterIndex = args[i].slot;
         break;
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW:
         desc[i].ShaderResourceView.RootParameterIndex = args[i].slot;
         break;
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW:
         desc[i].UnorderedAccessView.RootParameterIndex = args[i].slot;
         break;
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT:
         desc[i].IncrementingConstant.RootParameterIndex = args[i].slot;
         desc[i].IncrementingConstant.DestOffsetIn32BitValues = args[i].dest;
         break;
      default:
         break;
      }
   }
}

/* 签名用例的根签名与它的私有内存。用例里的根签名没有静态采样器：建立与销毁不
 * 碰后端与按架构函数表，一份清零的设备就够。用例依次建一份、用完拆掉，共用这块
 * 内存。 */
#define SIG_RSIG_BYTES 4096

static unsigned char sig_rsig_mem[SIG_RSIG_BYTES];

static D3D12DDI_HROOTSIGNATURE
create_sig_rsig(const D3D12DDI_ROOT_PARAMETER_0013 *params, UINT count)
{
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   D3D12DDI_HROOTSIGNATURE h;

   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = count;
   desc.pRootParameters = params;
   desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &desc;
   args.NodeMask = 1;
   memset(sig_rsig_mem, 0, sizeof(sig_rsig_mem));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = sig_rsig_mem;
   CHECK(d3d12_root_signature_create(make_device(), &args, h) == S_OK);
   return h;
}

static void
destroy_sig_rsig(D3D12DDI_HROOTSIGNATURE h)
{
   d3d12_root_signature_destroy(make_device(), h);
}

/* 一个 32 位常量的根参数。 */
static void
rsig_constants(D3D12DDI_ROOT_PARAMETER_0013 *param, UINT num_values)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->Constants.Num32BitValues = num_values;
}

/* 一个根描述符的根参数（CBV、SRV 或 UAV）。 */
static void
rsig_descriptor(D3D12DDI_ROOT_PARAMETER_0013 *param,
                D3D12DDI_ROOT_PARAMETER_TYPE type)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = type;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
}

/* 五种排布各自的根签名：参数个数与类型和排布里的根参数相符，下标对得上。 */
static D3D12DDI_HROOTSIGNATURE
create_spec_rc_vb_rsig(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[7];
   UINT i;

   for (i = 0; i < N_ELEMENTS(params); i++)
      rsig_descriptor(&params[i], D3D12DDI_ROOT_PARAMETER_TYPE_CBV);
   rsig_constants(&params[2], 1);
   rsig_constants(&params[6], 1);
   return create_sig_rsig(params, N_ELEMENTS(params));
}

static D3D12DDI_HROOTSIGNATURE
create_views_rsig(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[3];

   rsig_descriptor(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_CBV);
   rsig_descriptor(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_SRV);
   rsig_descriptor(&params[2], D3D12DDI_ROOT_PARAMETER_TYPE_UAV);
   return create_sig_rsig(params, N_ELEMENTS(params));
}

static D3D12DDI_HROOTSIGNATURE
create_const_incr_rsig(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[2];

   rsig_descriptor(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_CBV);
   rsig_constants(&params[1], 2);
   return create_sig_rsig(params, N_ELEMENTS(params));
}

static D3D12DDI_HROOTSIGNATURE
create_compute_rsig(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[2];

   rsig_constants(&params[0], 4);
   rsig_descriptor(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV);
   return create_sig_rsig(params, N_ELEMENTS(params));
}

/* 核对用的根签名：参数 0 是 4 个根常量、1 是 CBV、2 是 SRV、3 是 UAV、4 与 5
 * 是 CBV、6 是 1 个根常量。拒绝用例按它的下标与类型选参数。 */
static D3D12DDI_HROOTSIGNATURE
create_described_rsig(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[7];

   rsig_constants(&params[0], 4);
   rsig_descriptor(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_CBV);
   rsig_descriptor(&params[2], D3D12DDI_ROOT_PARAMETER_TYPE_SRV);
   rsig_descriptor(&params[3], D3D12DDI_ROOT_PARAMETER_TYPE_UAV);
   rsig_descriptor(&params[4], D3D12DDI_ROOT_PARAMETER_TYPE_CBV);
   rsig_descriptor(&params[5], D3D12DDI_ROOT_PARAMETER_TYPE_CBV);
   rsig_constants(&params[6], 1);
   return create_sig_rsig(params, N_ELEMENTS(params));
}

/* 五种排布的参数表（calc 第一节）。 */
static const struct sig_arg spec_rc_vb_args[] = {
   { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT, 2, 0, 1 },
   { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT, 6, 0, 1 },
   { D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW, 3, 0, 0 },
   { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 0, 0, 0 },
};

static const struct sig_arg views_args[] = {
   { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW, 0, 0, 0 },
   { D3D12DDI_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW, 1, 0, 0 },
   { D3D12DDI_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW, 2, 0, 0 },
   { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED, 0, 0, 0 },
};

static const struct sig_arg ib_vb_args[] = {
   { D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW, 0, 0, 0 },
   { D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW, 0, 0, 0 },
   { D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW, 1, 0, 0 },
   { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED, 0, 0, 0 },
};

static const struct sig_arg const_incr_args[] = {
   { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT, 1, 0, 1 },
   { D3D12DDI_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT, 1, 1, 0 },
   { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 0, 0, 0 },
};

static const struct sig_arg compute_args[] = {
   { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT, 0, 0, 4 },
   { D3D12DDI_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW, 1, 0, 0 },
   { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH, 0, 0, 0 },
};

/* ---- 用例 ------------------------------------------------------------------ */

/* 用例 1：按区填表。三个设备核心表项与命令列表表的间接执行一项非空，其余项不被
 * 本区写入。 */
static void
case_area(void)
{
   setup_table();

   CHECK(core_table.pfnCalcPrivateCommandSignatureSize != NULL);
   CHECK(core_table.pfnCreateCommandSignature != NULL);
   CHECK(core_table.pfnDestroyCommandSignature != NULL);
   CHECK(cl_table.pfnExecuteIndirect == d3d12_cmd_list_execute_indirect);
   CHECK(cl_table.pfnCloseCommandList == NULL);
}

/* 用例 2：参数表。纯函数按全部 12 种参数类型算字节数，按紧密排布算每个参数的
 * 偏移与一条命令的字节数。 */
static void
case_layout(void)
{
   D3D12DDI_INDIRECT_ARGUMENT_DESC desc[4];
   struct d3d12_indirect_arg_entry entries[4];
   D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args;
   uint32_t command_bytes;
   size_t i;
   /* 每种参数类型在一个参数缓冲里的字节数。 */
   static const struct {
      unsigned type;
      uint32_t size;
   } sizes[] = {
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 16 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED, 20 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH, 12 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH, 12 },
      /* 四个着色器表：一个地址加长度的范围（16）加三份地址、长度与步长（每份
       * 24）加三张表的三个 UINT（12），共 100 字节，按 8 字节对齐为 104
       * （D3D12DDIARG_DISPATCH_RAYS_0054）。 */
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS, 104 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW, 16 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW, 16 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW, 8 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW, 8 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW, 8 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT, 0 },
   };

   setup_table();
   memset(desc, 0, sizeof(desc));

   for (i = 0; i < N_ELEMENTS(sizes); i++) {
      desc[0].Type = (D3D12DDI_INDIRECT_ARGUMENT_TYPE)sizes[i].type;
      CHECK(d3d12_indirect_arg_size(&desc[0]) == sizes[i].size);
   }

   /* 根常量的字节数是 32 位值个数的四倍。 */
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT;
   desc[0].Constant.Num32BitValuesToSet = 2;
   CHECK(d3d12_indirect_arg_size(&desc[0]) == 8);
   desc[0].Constant.Num32BitValuesToSet = 0;
   CHECK(d3d12_indirect_arg_size(&desc[0]) == 0);

   /* 表外取值不是参数类型，字节数为 0（建签名时由校验拒绝）。 */
   desc[0].Type = (D3D12DDI_INDIRECT_ARGUMENT_TYPE)12;
   CHECK(d3d12_indirect_arg_size(&desc[0]) == 0);

   /* [DRAW]：偏移 0、16 字节。 */
   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW;
   args = make_args_n(desc, 1, 16);
   d3d12_indirect_layout(&args, entries, &command_bytes);
   CHECK(entries[0].type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW);
   CHECK(entries[0].offset == 0);
   CHECK(entries[0].size == 16);
   CHECK(command_bytes == 16);

   /* [DRAW_INDEXED]：偏移 0、20 字节。 */
   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
   args = make_args_n(desc, 1, 20);
   d3d12_indirect_layout(&args, entries, &command_bytes);
   CHECK(entries[0].offset == 0);
   CHECK(entries[0].size == 20);
   CHECK(command_bytes == 20);

   /* [DISPATCH]：偏移 0、12 字节。 */
   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH;
   args = make_args_n(desc, 1, 12);
   d3d12_indirect_layout(&args, entries, &command_bytes);
   CHECK(entries[0].offset == 0);
   CHECK(entries[0].size == 12);
   CHECK(command_bytes == 12);

   /* [CONSTANT(2), VB, DRAW_INDEXED]：偏移 0、8、24，一条命令 44 字节。 */
   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT;
   desc[0].Constant.RootParameterIndex = 3;
   desc[0].Constant.DestOffsetIn32BitValues = 1;
   desc[0].Constant.Num32BitValuesToSet = 2;
   desc[1].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW;
   desc[1].VertexBuffer.Slot = 5;
   desc[2].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
   args = make_args_n(desc, 3, 44);
   d3d12_indirect_layout(&args, entries, &command_bytes);
   CHECK(entries[0].offset == 0 && entries[0].size == 8);
   CHECK(entries[0].slot == 3 && entries[0].dest_offset == 1 &&
         entries[0].count == 2);
   CHECK(entries[1].offset == 8 && entries[1].size == 16);
   CHECK(entries[1].slot == 5 && entries[1].dest_offset == 0);
   CHECK(entries[2].offset == 24 && entries[2].size == 20);
   CHECK(command_bytes == 44);

   /* [VB, VB, IB, DRAW_INDEXED]：偏移 0、16、32、48，一条命令 68 字节。 */
   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW;
   desc[0].VertexBuffer.Slot = 0;
   desc[1].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW;
   desc[1].VertexBuffer.Slot = 1;
   desc[2].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW;
   desc[3].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
   args = make_args_n(desc, 4, 68);
   d3d12_indirect_layout(&args, entries, &command_bytes);
   CHECK(entries[0].offset == 0 && entries[0].size == 16);
   CHECK(entries[1].offset == 16 && entries[1].size == 16);
   CHECK(entries[1].slot == 1);
   CHECK(entries[2].offset == 32 && entries[2].size == 16);
   CHECK(entries[3].offset == 48 && entries[3].size == 20);
   CHECK(command_bytes == 68);

   /* [CBV, DISPATCH]：偏移 0、8，一条命令 20 字节。根视图的槽号是根参数下标。 */
   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW;
   desc[0].ConstantBufferView.RootParameterIndex = 2;
   desc[1].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH;
   args = make_args_n(desc, 2, 20);
   d3d12_indirect_layout(&args, entries, &command_bytes);
   CHECK(entries[0].offset == 0 && entries[0].size == 8);
   CHECK(entries[0].slot == 2);
   CHECK(entries[1].offset == 8 && entries[1].size == 12);
   CHECK(command_bytes == 20);

   /* [CONSTANT(2), DISPATCH_RAYS]：偏移 0、8，一条命令 112 字节。 */
   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT;
   desc[0].Constant.RootParameterIndex = 0;
   desc[0].Constant.DestOffsetIn32BitValues = 1;
   desc[0].Constant.Num32BitValuesToSet = 2;
   desc[1].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS;
   args = make_args_n(desc, 2, 112);
   d3d12_indirect_layout(&args, entries, &command_bytes);
   CHECK(entries[0].offset == 0 && entries[0].size == 8);
   CHECK(entries[1].offset == 8 && entries[1].size == 104);
   CHECK(command_bytes == 112);

   /* [INCREMENTING_CONSTANT, DRAW]：递增常量不占参数缓冲，两项的偏移都是 0，
    * 一条命令 16 字节。 */
   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT;
   desc[0].IncrementingConstant.RootParameterIndex = 4;
   desc[0].IncrementingConstant.DestOffsetIn32BitValues = 2;
   desc[1].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW;
   args = make_args_n(desc, 2, 16);
   d3d12_indirect_layout(&args, entries, &command_bytes);
   CHECK(entries[0].offset == 0 && entries[0].size == 0);
   CHECK(entries[0].slot == 4 && entries[0].dest_offset == 2);
   CHECK(entries[1].offset == 0 && entries[1].size == 16);
   CHECK(command_bytes == 16);
}

/* 用例 3：私有内存。参数为空时返回 0 并写一行原因；个数 1 与 3 时为对象头部加
 * 对应项数的参数表；个数超过上限时按上限算；不随描述里的步长变化。 */
static void
case_private_size(void)
{
   D3D12DDI_INDIRECT_ARGUMENT_DESC desc;
   D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args;
   SIZE_T size;

   setup_table();
   d3d12_log_reset_for_test();
   sink_reset();
   CHECK(core_table.pfnCalcPrivateCommandSignatureSize(make_device(), NULL) ==
         0);
   CHECK(sink_contains("pfnCalcPrivateCommandSignatureSize: invalid argument: "
                       "pArgs is NULL, return 0"));

   args = make_args(&desc);
   size = core_table.pfnCalcPrivateCommandSignatureSize(make_device(), &args);
   CHECK(size == d3d12_cmd_signature_private_size(1));
   CHECK(size > 0);
   CHECK(size <= sizeof(sig_mem));

   /* 每一项参数表占同一份字节数：个数 3 比个数 1 多两项。 */
   CHECK(d3d12_cmd_signature_private_size(3) ==
         d3d12_cmd_signature_private_size(1) +
            2 * sizeof(struct d3d12_indirect_arg_entry));
   args.NumArgumentDescs = 3;
   CHECK(core_table.pfnCalcPrivateCommandSignatureSize(make_device(), &args) ==
         d3d12_cmd_signature_private_size(3));

   /* 个数超过上限（128）时按上限算：私有内存不随超出的个数增长。 */
   CHECK(d3d12_cmd_signature_private_size(129) ==
         d3d12_cmd_signature_private_size(128));
   args.NumArgumentDescs = 129;
   CHECK(core_table.pfnCalcPrivateCommandSignatureSize(make_device(), &args) ==
         d3d12_cmd_signature_private_size(128));

   args = make_args(&desc);
   args.ByteStride = 4096;
   CHECK(core_table.pfnCalcPrivateCommandSignatureSize(make_device(), &args) ==
         size);
}

/* 用例 4：参数类型。0～11 逐个输入，五类动作参数（绘制、带索引绘制、派发、光线
 * 追踪派发与网格派发）收下；单个参数时没有动作参数，改列表状态的参数返回
 * E_INVALIDARG；表外取值返回 E_INVALIDARG。同一原因只写第一次，没有一条返回
 * E_NOTIMPL。步长取 20，绘制与派发类都装得下，光线追踪派发按一条命令的 104 字节
 * 单独给足。 */
static void
case_argument_types(void)
{
   static const unsigned table[] = {
      0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
      12, 0x80000000u, 0xFFFFFFFFu,
   };
   D3D12DDI_INDIRECT_ARGUMENT_DESC desc;
   D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args;
   size_t i;

   setup_table();
   d3d12_log_reset_for_test();
   sink_reset();
   for (i = 0; i < N_ELEMENTS(table); i++) {
      unsigned type = table[i];
      HRESULT hr;

      args = make_args(&desc);
      /* 光线追踪派发的一条命令是 104 字节，其余动作参数是 12～20 字节：步长按
       * 各自的一条命令给足，只有动作参数的类型影响收下与否。 */
      args.ByteStride = type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS
                           ? (UINT)sizeof(D3D12DDIARG_DISPATCH_RAYS_0054)
                           : 20u;
      desc.Type = (D3D12DDI_INDIRECT_ARGUMENT_TYPE)type;
      hr = create_signature(sig_mem, &args);
      if (type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW ||
          type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED ||
          type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH ||
          type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS ||
          type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH) {
         CHECK(hr == S_OK);
         CHECK(d3d12_cmd_signature_is_created(
            (struct d3d12_cmd_signature *)sig_mem));
         destroy_signature(sig_mem);
      } else {
         /* 单个改列表状态的参数：没有动作参数；表外取值同样返回 E_INVALIDARG，
          * 原因不同。 */
         CHECK(hr == E_INVALIDARG);
         CHECK(!d3d12_cmd_signature_is_created(
            (struct d3d12_cmd_signature *)sig_mem));
      }
   }
   /* 两类原因各写一次（第一个取值的行），之后只计数。 */
   CHECK(sink_count("has no draw or dispatch argument desc") == 1);
   CHECK(sink_count("is not a D3D12DDI_INDIRECT_ARGUMENT_TYPE value") == 1);
   CHECK(sink_contains("NumArgumentDescs=1 (has no draw or dispatch argument "
                       "desc, the command signature desc must have exactly "
                       "one)"));
   CHECK(sink_contains("ArgumentDescs.Type=12 (is not a D3D12DDI_INDIRECT_"
                       "ARGUMENT_TYPE value"));
   CHECK(sink_contains("return HRESULT 0x80070057"));
   /* 11 种参数类型都收下或被状态参数一项拒绝，没有一条返回 E_NOTIMPL。 */
   CHECK(!sink_contains("0x80004001"));
}

/* 用例 5：ByteStride。0、8 小于 12，14 不是 4 的倍数，都拒绝；12、16 收下并
 * 经只读查询核对。同一原因只写第一次。 */
static void
case_byte_stride(void)
{
   static const struct {
      UINT stride;
      HRESULT hr;
   } rows[] = {
      { 0, E_INVALIDARG },
      { 8, E_INVALIDARG },
      { 12, S_OK },
      { 14, E_INVALIDARG },
      { 16, S_OK },
   };
   D3D12DDI_INDIRECT_ARGUMENT_DESC desc;
   D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args;
   size_t i;

   setup_table();
   d3d12_log_reset_for_test();
   sink_reset();
   for (i = 0; i < N_ELEMENTS(rows); i++) {
      HRESULT hr;

      args = make_args(&desc);
      args.ByteStride = rows[i].stride;
      hr = create_signature(sig_mem, &args);
      CHECK(hr == rows[i].hr);
      if (SUCCEEDED(hr)) {
         CHECK(d3d12_cmd_signature_byte_stride(
                  (struct d3d12_cmd_signature *)sig_mem) == rows[i].stride);
         CHECK(d3d12_cmd_signature_is_created(
                  (struct d3d12_cmd_signature *)sig_mem));
         destroy_signature(sig_mem);
      } else {
         CHECK(d3d12_cmd_signature_byte_stride(
                  (struct d3d12_cmd_signature *)sig_mem) == 0);
      }
   }
   CHECK(sink_count("ByteStride=0 (is smaller than 12)") == 1);
   CHECK(sink_count("is smaller than 12") == 1);
   CHECK(sink_count("ByteStride=14 (is not a multiple of 4)") == 1);
   /* 建成行第一次写关键行，之后的建成只在详细开关下写：本用例收下两次，因此
    * 收集到一行。 */
   CHECK(sink_count("created: byte stride ") == 1);
   CHECK(sink_contains("created: byte stride 12"));
}

/* 用例 6：五类动作签名。DRAW、DRAW_INDEXED、DISPATCH、DISPATCH_RAYS 与
 * DISPATCH_MESH 各建出一个，步长不小于一条命令且是 4 的倍数时收下，不足时拒绝；
 * 网格派发的种类是图形签名、一条命令 12 字节，光线追踪派发的是光线追踪签名、一条
 * 命令 104 字节。建出的对象经只读查询核对种类、动作参数的类型与偏移、
 * 一条命令的字节数、步长、参数个数与参数表（一条命令的字节数按动作参数的 DDI
 * 结构大小与紧密排布推出，网格派发 12 字节、光线追踪派发 104 字节）。 */
static void
case_action_signatures(void)
{
   D3D12DDI_INDIRECT_ARGUMENT_DESC desc;
   D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args;
   struct d3d12_indirect_arg_entry entry;
   const struct d3d12_cmd_signature *sig;
   size_t i;
   static const struct {
      unsigned type;
      UINT stride;
      uint32_t command_bytes;
      enum d3d12_cmd_signature_kind kind;
      HRESULT hr;
   } rows[] = {
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 16, 16,
        D3D12_CMD_SIGNATURE_KIND_GRAPHICS, S_OK },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 36, 16,
        D3D12_CMD_SIGNATURE_KIND_GRAPHICS, S_OK },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 12, 16,
        D3D12_CMD_SIGNATURE_KIND_GRAPHICS, E_INVALIDARG },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED, 20, 20,
        D3D12_CMD_SIGNATURE_KIND_GRAPHICS, S_OK },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED, 16, 20,
        D3D12_CMD_SIGNATURE_KIND_GRAPHICS, E_INVALIDARG },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH, 12, 12,
        D3D12_CMD_SIGNATURE_KIND_COMPUTE, S_OK },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH, 18, 12,
        D3D12_CMD_SIGNATURE_KIND_COMPUTE, E_INVALIDARG },
      /* 网格派发：参数三个组数（12 字节），签名是图形签名。 */
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH, 12, 12,
        D3D12_CMD_SIGNATURE_KIND_GRAPHICS, S_OK },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH, 16, 12,
        D3D12_CMD_SIGNATURE_KIND_GRAPHICS, S_OK },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH, 8, 12,
        D3D12_CMD_SIGNATURE_KIND_GRAPHICS, E_INVALIDARG },
      /* 光线追踪派发：一条命令是一份 104 字节的
       * D3D12DDIARG_DISPATCH_RAYS_0054，步长 104 收下、100 拒绝（小于一条
       * 命令）。 */
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS, 104, 104,
        D3D12_CMD_SIGNATURE_KIND_RAYTRACING, S_OK },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS, 100, 104,
        D3D12_CMD_SIGNATURE_KIND_RAYTRACING, E_INVALIDARG },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS, 112, 104,
        D3D12_CMD_SIGNATURE_KIND_RAYTRACING, S_OK },
   };

   setup_table();
   d3d12_log_reset_for_test();
   sink_reset();
   for (i = 0; i < N_ELEMENTS(rows); i++) {
      HRESULT hr;

      memset(&desc, 0, sizeof(desc));
      desc.Type = (D3D12DDI_INDIRECT_ARGUMENT_TYPE)rows[i].type;
      args = make_args_n(&desc, 1, rows[i].stride);
      hr = create_signature(sig_mem, &args);
      CHECK(hr == rows[i].hr);
      if (FAILED(hr))
         continue;

      sig = (const struct d3d12_cmd_signature *)sig_mem;
      CHECK(d3d12_cmd_signature_kind(sig) == rows[i].kind);
      CHECK(d3d12_cmd_signature_action_type(sig) == rows[i].type);
      CHECK(d3d12_cmd_signature_action_offset(sig) == 0);
      CHECK(d3d12_cmd_signature_command_bytes(sig) == rows[i].command_bytes);
      CHECK(d3d12_cmd_signature_byte_stride(sig) == rows[i].stride);
      CHECK(d3d12_cmd_signature_arg_count(sig) == 1);
      CHECK(d3d12_cmd_signature_arg(sig, 0, &entry));
      CHECK(entry.type == rows[i].type);
      CHECK(entry.offset == 0);
      CHECK(entry.size == rows[i].command_bytes);
      CHECK(entry.slot == 0 && entry.dest_offset == 0 && entry.count == 0);
      /* 越界的项不写 out。 */
      CHECK(!d3d12_cmd_signature_arg(sig, 1, &entry));
      destroy_signature(sig_mem);
   }
   /* 步长不足按动作参数给出短语；不是 4 的倍数另有一条。网格派的短语与派发同为
    * 12 字节。 */
   CHECK(sink_contains("ByteStride=12 (is smaller than 16)"));
   CHECK(sink_contains("ByteStride=16 (is smaller than 20)"));
   CHECK(sink_contains("ByteStride=18 (is not a multiple of 4)"));
   CHECK(sink_contains("ByteStride=8 (is smaller than 12)"));
   /* 光线追踪派发的步长不足：原因写出步长与一条命令的字节数（104）。 */
   CHECK(sink_contains("ByteStride=100 (is smaller than 104)"));

   /* 改根参数的光线追踪派发签名：CONSTANT(root 0, 目的 1, 两个 32 位值) 占 8
    * 字节、光线追踪派发 @8，一条命令 112 字节。 */
   {
      D3D12DDI_ROOT_PARAMETER_0013 params[1];
      D3D12DDI_INDIRECT_ARGUMENT_DESC descs[2];
      D3D12DDI_HROOTSIGNATURE hRsig;
      struct d3d12_cmd_signature *sig;

      rsig_constants(&params[0], 4);
      hRsig = create_sig_rsig(params, 1);
      memset(descs, 0, sizeof(descs));
      descs[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT;
      descs[0].Constant.RootParameterIndex = 0;
      descs[0].Constant.DestOffsetIn32BitValues = 1;
      descs[0].Constant.Num32BitValuesToSet = 2;
      descs[1].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS;
      args = make_args_n(descs, 2, 112);
      args.hRootSignature = hRsig;
      CHECK(create_signature(sig_mem, &args) == S_OK);
      sig = (struct d3d12_cmd_signature *)sig_mem;
      CHECK(d3d12_cmd_signature_kind(sig) ==
            D3D12_CMD_SIGNATURE_KIND_RAYTRACING);
      CHECK(d3d12_cmd_signature_changes_state(sig));
      CHECK(d3d12_cmd_signature_command_bytes(sig) == 112);
      CHECK(d3d12_cmd_signature_action_offset(sig) == 8);
      CHECK(d3d12_cmd_signature_action_type(sig) ==
            D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS);
      destroy_signature(sig_mem);
      destroy_sig_rsig(hRsig);
   }
}

/* 用例 7：参数个数与描述数组。0 个与超过 128 个返回 E_INVALIDARG；两个动作参数
 * 返回 E_INVALIDARG；描述数组为空而个数非 0 返回 E_INVALIDARG。 */
static void
case_argument_count(void)
{
   D3D12DDI_INDIRECT_ARGUMENT_DESC desc[2];
   D3D12DDI_INDIRECT_ARGUMENT_DESC many[129];
   D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args;
   size_t i;

   setup_table();
   d3d12_log_reset_for_test();
   sink_reset();

   /* 0 个参数。 */
   args = make_args(&desc[0]);
   args.NumArgumentDescs = 0;
   args.pArgumentDescs = NULL;
   CHECK(create_signature(sig_mem, &args) == E_INVALIDARG);
   CHECK(sink_contains("NumArgumentDescs=0 (has no argument desc)"));

   /* 个数非 0 而数组为空。 */
   args = make_args(&desc[0]);
   args.pArgumentDescs = NULL;
   CHECK(create_signature(sig_mem2, &args) == E_INVALIDARG);
   CHECK(sink_contains("pArgumentDescs=1 (is NULL)"));

   /* 两个动作参数。 */
   args = make_args(&desc[0]);
   desc[1].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH;
   args.NumArgumentDescs = 2;
   args.pArgumentDescs = desc;
   CHECK(create_signature(sig_mem, &args) == E_INVALIDARG);
   CHECK(sink_contains("NumArgumentDescs=2 (has more than one draw or "
                       "dispatch argument desc)"));
   CHECK(!d3d12_cmd_signature_is_created(
      (struct d3d12_cmd_signature *)sig_mem));

   /* 个数超过上限：129 项逐个填动作参数，个数一项先拒绝。 */
   memset(many, 0, sizeof(many));
   for (i = 0; i < N_ELEMENTS(many); i++)
      many[i].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH;
   args = make_args_n(many, (UINT)N_ELEMENTS(many), 12);
   CHECK(create_signature(sig_mem3, &args) == E_INVALIDARG);
   CHECK(sink_contains("NumArgumentDescs=129 (has more than 128 argument "
                       "descs)"));
   CHECK(!d3d12_cmd_signature_is_created(
      (struct d3d12_cmd_signature *)sig_mem3));
}

/* 用例 8：动作参数的位置与缓冲参数。零个动作参数（只有根视图、只有顶点与索引
 * 缓冲）、动作不在最后、索引缓冲配非带索引绘制、派发签名带顶点缓冲各返回
 * E_INVALIDARG；状态参数放在动作参数之前时，签名改根参数而没有根签名，返回
 * E_INVALIDARG 并写出 hRootSignature。光线追踪派发按派发一类收下：改根参数同样要
 * 求带根签名、不在最后与和顶点缓冲同用都拒，没有一条返回 E_NOTIMPL。 */
static void
case_action_rules(void)
{
   D3D12DDI_INDIRECT_ARGUMENT_DESC desc[3];
   D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args;

   setup_table();
   d3d12_log_reset_for_test();
   sink_reset();

   /* 动作参数不在最后：DRAW 之后还有顶点缓冲参数。 */
   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW;
   desc[1].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW;
   args = make_args_n(desc, 2, 32);
   CHECK(create_signature(sig_mem, &args) == E_INVALIDARG);
   CHECK(sink_contains("ArgumentDescs.Type=0 (is a draw or dispatch argument "
                       "that is not last)"));

   /* 索引缓冲参数要求动作是带索引绘制。 */
   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW;
   desc[1].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW;
   args = make_args_n(desc, 2, 32);
   CHECK(create_signature(sig_mem, &args) == E_INVALIDARG);
   CHECK(sink_contains("ArgumentDescs.Type=4 (is an index buffer argument but "
                       "the action is not DRAW_INDEXED)"));

   /* 派发签名不带顶点与索引缓冲。 */
   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW;
   desc[1].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH;
   args = make_args_n(desc, 2, 28);
   CHECK(create_signature(sig_mem, &args) == E_INVALIDARG);
   CHECK(sink_contains("ArgumentDescs.Type=3 (is a vertex or index buffer "
                       "argument in a dispatch signature)"));

   /* 改列表状态的参数放在动作参数之前：签名改根参数而没有带根签名，按这一条
    * 拒绝。 */
   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT;
   desc[0].Constant.Num32BitValuesToSet = 1;
   desc[1].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW;
   args = make_args_n(desc, 2, 32);
   CHECK(create_signature(sig_mem, &args) == E_INVALIDARG);
   CHECK(sink_count("changes a root argument but hRootSignature is NULL") == 1);
   CHECK(sink_contains("hRootSignature=0 (changes a root argument but "
                       "hRootSignature is NULL)"));

   /* 零个动作参数：只有根视图参数，返回 E_INVALIDARG，
    * 原因是签名没有绘制或派发参数。 */
   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW;
   args = make_args_n(desc, 1, 12);
   CHECK(create_signature(sig_mem2, &args) == E_INVALIDARG);
   CHECK(sink_contains("NumArgumentDescs=1 (has no draw or dispatch argument "
                       "desc, the command signature desc must have exactly "
                       "one)"));
   CHECK(!d3d12_cmd_signature_is_created(
      (struct d3d12_cmd_signature *)sig_mem2));

   /* 零个动作参数：两个顶点缓冲加一个索引缓冲，同样返回 E_INVALIDARG。 */
   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW;
   desc[1].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW;
   desc[2].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW;
   args = make_args_n(desc, 3, 48);
   CHECK(create_signature(sig_mem3, &args) == E_INVALIDARG);
   CHECK(sink_count("has no draw or dispatch argument desc") == 1);
   CHECK(!d3d12_cmd_signature_is_created(
      (struct d3d12_cmd_signature *)sig_mem3));

   /* 光线追踪派发改根参数时同样要求带根签名：步长 128 够一条 112 字节的命令，
    * 拒绝的原因是没有根签名。 */
   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT;
   desc[0].Constant.Num32BitValuesToSet = 1;
   desc[1].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS;
   args = make_args_n(desc, 2, 128);
   CHECK(create_signature(sig_mem3, &args) == E_INVALIDARG);
   CHECK(sink_contains("hRootSignature=0 (changes a root argument but "
                       "hRootSignature is NULL)"));
   CHECK(!d3d12_cmd_signature_is_created(
      (struct d3d12_cmd_signature *)sig_mem3));

   /* 光线追踪派发不在最后：前面还有一项改列表状态的参数。 */
   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS;
   desc[1].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW;
   args = make_args_n(desc, 2, 128);
   CHECK(create_signature(sig_mem3, &args) == E_INVALIDARG);
   /* 这一条原因的键是原因短语，前面的绘制一例已经写过（值 0），因此这里只核
    * 拒绝与不建对象。 */
   CHECK(sink_count("is a draw or dispatch argument that is not last") == 1);
   CHECK(!d3d12_cmd_signature_is_created(
      (struct d3d12_cmd_signature *)sig_mem3));

   /* 光线追踪派发与顶点缓冲参数同用：派发类动作的签名不带顶点与索引缓冲。 */
   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW;
   desc[1].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS;
   args = make_args_n(desc, 2, 120);
   CHECK(create_signature(sig_mem3, &args) == E_INVALIDARG);
   CHECK(sink_contains("ArgumentDescs.Type=3 (is a vertex or index buffer "
                       "argument in a dispatch signature)"));
   CHECK(!d3d12_cmd_signature_is_created(
      (struct d3d12_cmd_signature *)sig_mem3));

   /* 网格派发：按图形签名收下，但不带顶点与索引缓冲参数（网格管线没有输入
    * 装配），两项各拒绝一次。 */
   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW;
   desc[1].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;
   args = make_args_n(desc, 2, 28);
   CHECK(create_signature(sig_mem3, &args) == E_INVALIDARG);
   CHECK(sink_count("is a vertex or index buffer argument in a dispatch "
                    "signature") == 1);
   CHECK(sink_contains("ArgumentDescs.Type=3 (is a vertex or index buffer "
                       "argument in a dispatch signature)"));

   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW;
   desc[1].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;
   args = make_args_n(desc, 2, 28);
   CHECK(create_signature(sig_mem3, &args) == E_INVALIDARG);
   CHECK(sink_contains("ArgumentDescs.Type=4 (is an index buffer argument but "
                       "the action is not DRAW_INDEXED)"));
   CHECK(!d3d12_cmd_signature_is_created(
      (struct d3d12_cmd_signature *)sig_mem3));

   /* 网格派发的签名改根参数时同样要求带根签名。 */
   memset(desc, 0, sizeof(desc));
   desc[0].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT;
   desc[0].Constant.Num32BitValuesToSet = 1;
   desc[1].Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;
   args = make_args_n(desc, 2, 16);
   CHECK(create_signature(sig_mem3, &args) == E_INVALIDARG);
   CHECK(sink_contains("hRootSignature=0 (changes a root argument but "
                       "hRootSignature is NULL)"));
}

/* 用例：改列表状态的参数的排布。五种排布按 calc 第一节核对每个参数的偏移与字节
 * 数、一条命令的字节数（纯函数，不需要根签名）。 */
static void
case_state_layout(void)
{
   static const struct {
      const struct sig_arg *args;
      UINT count;
      uint32_t offsets[4];
      uint32_t sizes[4];
      uint32_t command_bytes;
   } rows[] = {
      { spec_rc_vb_args, 4, { 0, 4, 8, 24 }, { 4, 4, 16, 16 }, 40 },
      { views_args, 4, { 0, 8, 16, 24 }, { 8, 8, 8, 20 }, 44 },
      { ib_vb_args, 4, { 0, 16, 32, 48 }, { 16, 16, 16, 20 }, 68 },
      { const_incr_args, 3, { 0, 4, 4 }, { 4, 0, 16 }, 20 },
      { compute_args, 3, { 0, 16, 24 }, { 16, 8, 12 }, 36 },
   };
   size_t i;
   UINT j;

   for (i = 0; i < N_ELEMENTS(rows); i++) {
      D3D12DDI_INDIRECT_ARGUMENT_DESC desc[4];
      struct d3d12_indirect_arg_entry entries[4];
      D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args;
      uint32_t command_bytes = 0;

      fill_args(desc, rows[i].args, rows[i].count);
      args = make_args_n(desc, rows[i].count, 0);
      memset(entries, 0, sizeof(entries));
      d3d12_indirect_layout(&args, entries, &command_bytes);
      CHECK(command_bytes == rows[i].command_bytes);
      for (j = 0; j < rows[i].count; j++) {
         CHECK(entries[j].type == (uint32_t)rows[i].args[j].type);
         CHECK(entries[j].offset == rows[i].offsets[j]);
         CHECK(entries[j].size == rows[i].sizes[j]);
      }
   }

   /* 表项里除偏移与字节数以外的字段：根参数下标、目的偏移与个数取到；顶点缓冲
    * 的槽号取到；递增常量不占参数缓冲。 */
   {
      D3D12DDI_INDIRECT_ARGUMENT_DESC desc[4];
      struct d3d12_indirect_arg_entry entries[4];
      D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args;

      fill_args(desc, spec_rc_vb_args, 4);
      args = make_args_n(desc, 4, 0);
      d3d12_indirect_layout(&args, entries, NULL);
      CHECK(entries[0].slot == 2 && entries[0].dest_offset == 0 &&
            entries[0].count == 1);
      CHECK(entries[1].slot == 6);
      CHECK(entries[2].slot == 3);
      CHECK(entries[3].slot == 0 && entries[3].count == 0);

      fill_args(desc, const_incr_args, 3);
      args = make_args_n(desc, 3, 0);
      d3d12_indirect_layout(&args, entries, NULL);
      CHECK(entries[1].slot == 1 && entries[1].dest_offset == 1);
      CHECK(entries[1].size == 0);

      fill_args(desc, ib_vb_args, 4);
      args = make_args_n(desc, 4, 0);
      d3d12_indirect_layout(&args, entries, NULL);
      CHECK(entries[1].slot == 0 && entries[2].slot == 1);
   }
}

/* 用例：带状态参数的签名建出。五种排布各用一份与它相符的根签名建出，核对种类、
 * 动作参数的偏移、四个只读查询与参数表；compute 的步长 32、38 拒绝，36、40 收下；
 * 只改顶点与索引缓冲的签名不带根签名也收下（句柄不解引用）。 */
static void
case_state_create(void)
{
   static const struct {
      const struct sig_arg *args;
      UINT count;
      UINT stride;
      D3D12DDI_HROOTSIGNATURE (*make_rsig)(void);
      enum d3d12_cmd_signature_kind kind;
      uint32_t action_offset;
      uint32_t command_bytes;
      uint32_t vb_mask;
      bool has_index_buffer;
      bool has_incrementing_constant;
      HRESULT hr;
   } rows[] = {
      { spec_rc_vb_args, 4, 40, create_spec_rc_vb_rsig,
        D3D12_CMD_SIGNATURE_KIND_GRAPHICS, 24, 40, 1u << 3, false, false, S_OK },
      { views_args, 4, 44, create_views_rsig,
        D3D12_CMD_SIGNATURE_KIND_GRAPHICS, 24, 44, 0, false, false, S_OK },
      { ib_vb_args, 4, 68, NULL, D3D12_CMD_SIGNATURE_KIND_GRAPHICS, 48, 68,
        (1u << 0) | (1u << 1), true, false, S_OK },
      { const_incr_args, 3, 20, create_const_incr_rsig,
        D3D12_CMD_SIGNATURE_KIND_GRAPHICS, 4, 20, 0, false, true, S_OK },
      { compute_args, 3, 36, create_compute_rsig,
        D3D12_CMD_SIGNATURE_KIND_COMPUTE, 24, 36, 0, false, false, S_OK },
      { compute_args, 3, 32, create_compute_rsig,
        D3D12_CMD_SIGNATURE_KIND_COMPUTE, 24, 36, 0, false, false,
        E_INVALIDARG },
      { compute_args, 3, 38, create_compute_rsig,
        D3D12_CMD_SIGNATURE_KIND_COMPUTE, 24, 36, 0, false, false,
        E_INVALIDARG },
      { compute_args, 3, 40, create_compute_rsig,
        D3D12_CMD_SIGNATURE_KIND_COMPUTE, 24, 36, 0, false, false, S_OK },
   };
   size_t i;

   setup_table();
   sink_reset();

   for (i = 0; i < N_ELEMENTS(rows); i++) {
      D3D12DDI_INDIRECT_ARGUMENT_DESC desc[4];
      D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args;
      D3D12DDI_HROOTSIGNATURE h;
      struct d3d12_indirect_arg_entry entry;
      const struct d3d12_cmd_signature *sig;
      HRESULT hr;
      UINT j;

      fill_args(desc, rows[i].args, rows[i].count);
      args = make_args_n(desc, rows[i].count, rows[i].stride);
      memset(&h, 0, sizeof(h));
      if (rows[i].make_rsig != NULL) {
         h = rows[i].make_rsig();
         args.hRootSignature = h;
      } else {
         /* 只改顶点与索引缓冲的绑定：根签名不参与校验，给一个不解引用的句柄。 */
         args.hRootSignature.pDrvPrivate = TEST_ROOT_SIGNATURE;
      }

      memset(sig_mem, 0, sizeof(sig_mem));
      hr = create_signature(sig_mem, &args);
      CHECK(hr == rows[i].hr);
      sig = (const struct d3d12_cmd_signature *)sig_mem;
      if (SUCCEEDED(hr)) {
         CHECK(d3d12_cmd_signature_kind(sig) == rows[i].kind);
         CHECK(d3d12_cmd_signature_action_offset(sig) == rows[i].action_offset);
         CHECK(d3d12_cmd_signature_command_bytes(sig) == rows[i].command_bytes);
         CHECK(d3d12_cmd_signature_byte_stride(sig) == rows[i].stride);
         CHECK(d3d12_cmd_signature_changes_state(sig));
         CHECK(d3d12_cmd_signature_vb_slot_mask(sig) == rows[i].vb_mask);
         CHECK(d3d12_cmd_signature_has_index_buffer(sig) ==
               rows[i].has_index_buffer);
         CHECK(d3d12_cmd_signature_has_incrementing_constant(sig) ==
               rows[i].has_incrementing_constant);
         CHECK(d3d12_cmd_signature_arg_count(sig) == rows[i].count);
         for (j = 0; j < rows[i].count; j++) {
            CHECK(d3d12_cmd_signature_arg(sig, j, &entry));
            CHECK(entry.type == (uint32_t)rows[i].args[j].type);
         }
         destroy_signature(sig_mem);
      } else {
         /* 拒绝时对象没有建出：四个查询都回"没有"。 */
         CHECK(!d3d12_cmd_signature_is_created(sig));
         CHECK(!d3d12_cmd_signature_changes_state(sig));
         CHECK(d3d12_cmd_signature_vb_slot_mask(sig) == 0);
         CHECK(!d3d12_cmd_signature_has_index_buffer(sig));
         CHECK(!d3d12_cmd_signature_has_incrementing_constant(sig));
      }
      if (rows[i].make_rsig != NULL)
         destroy_sig_rsig(h);
   }

   /* 只有动作参数的签名不改状态，四个查询都回"没有"。 */
   {
      D3D12DDI_INDIRECT_ARGUMENT_DESC desc;
      D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args = make_args(&desc);
      const struct d3d12_cmd_signature *sig;

      CHECK(create_signature(sig_mem, &args) == S_OK);
      sig = (const struct d3d12_cmd_signature *)sig_mem;
      CHECK(!d3d12_cmd_signature_changes_state(sig));
      CHECK(d3d12_cmd_signature_vb_slot_mask(sig) == 0);
      CHECK(!d3d12_cmd_signature_has_index_buffer(sig));
      CHECK(!d3d12_cmd_signature_has_incrementing_constant(sig));
      destroy_signature(sig_mem);
   }

   /* 带状态参数时步长不足写固定短语；不是 4 的倍数另有一条。建成行带状态参数的
    * 个数（第一份是 spec_rc_vb，3 项）。 */
   CHECK(sink_contains("ByteStride=32 (is smaller than the command bytes)"));
   CHECK(sink_count("is smaller than the command bytes") == 1);
   CHECK(sink_contains("ByteStride=38 (is not a multiple of 4)"));
   CHECK(sink_count("state arguments ") == 1);
   CHECK(sink_contains("state arguments 3"));
}

/* 用例：带状态参数的签名拒绝。第 7 步的六类各一条，字段、取值与原因短语逐个核；
 * 同一原因只写第一次；顶点槽 31 收下。 */
static void
case_state_rejects(void)
{
   D3D12DDI_HROOTSIGNATURE hRsig = create_described_rsig();
   D3D12DDI_INDIRECT_ARGUMENT_DESC desc[3];
   D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args;

   sink_reset();

   /* 一、改根参数而没有根签名。 */
   {
      static const struct sig_arg row[] = {
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT, 0, 0, 1 },
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 0, 0, 0 },
      };

      fill_args(desc, row, 2);
      args = make_args_n(desc, 2, 32);
      CHECK(create_signature(sig_mem, &args) == E_INVALIDARG);
      CHECK(!d3d12_cmd_signature_is_created(
         (struct d3d12_cmd_signature *)sig_mem));
      CHECK(sink_contains("hRootSignature=0 (changes a root argument but "
                          "hRootSignature is NULL)"));
   }

   /* 二、根参数下标越过根签名（根签名有 7 个参数）。 */
   {
      static const struct sig_arg row[] = {
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT, 7, 0, 1 },
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 0, 0, 0 },
      };

      fill_args(desc, row, 2);
      args = make_args_n(desc, 2, 32);
      args.hRootSignature = hRsig;
      CHECK(create_signature(sig_mem, &args) == E_INVALIDARG);
      CHECK(sink_contains("Constant.RootParameterIndex=7 (is beyond the root "
                          "signature)"));
   }

   /* 三、根参数类型不符：CBV 指向根常量（参数 0），根常量指向 SRV（参数 2）。
    * 同一原因只写第一次。 */
   {
      static const struct sig_arg row[] = {
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW, 0, 0, 0 },
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 0, 0, 0 },
      };
      static const struct sig_arg row2[] = {
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT, 2, 0, 1 },
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 0, 0, 0 },
      };

      fill_args(desc, row, 2);
      args = make_args_n(desc, 2, 32);
      args.hRootSignature = hRsig;
      CHECK(create_signature(sig_mem, &args) == E_INVALIDARG);
      CHECK(sink_contains("ConstantBufferView.RootParameterIndex=0 (does not "
                          "match the root parameter type)"));

      fill_args(desc, row2, 2);
      args = make_args_n(desc, 2, 32);
      args.hRootSignature = hRsig;
      CHECK(create_signature(sig_mem2, &args) == E_INVALIDARG);
      CHECK(sink_count("does not match the root parameter type") == 1);
   }

   /* 四、根常量的 32 位值个数为 0；目的偏移加个数越过该根参数（参数 6 只有 1
    * 个字）；递增常量的目的偏移不小于个数。 */
   {
      static const struct sig_arg zero[] = {
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT, 6, 0, 0 },
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 0, 0, 0 },
      };
      static const struct sig_arg beyond[] = {
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT, 6, 1, 1 },
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 0, 0, 0 },
      };
      static const struct sig_arg incr_beyond[] = {
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT, 6, 1, 0 },
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 0, 0, 0 },
      };

      fill_args(desc, zero, 2);
      args = make_args_n(desc, 2, 32);
      args.hRootSignature = hRsig;
      CHECK(create_signature(sig_mem, &args) == E_INVALIDARG);
      CHECK(sink_contains("Constant.Num32BitValuesToSet=0 (is 0)"));

      /* 递增常量的目的偏移不小于根参数的个数：先写这一条（与根常量越界同一短语，
       * 同一原因只写第一次）。 */
      fill_args(desc, incr_beyond, 2);
      args = make_args_n(desc, 2, 32);
      args.hRootSignature = hRsig;
      CHECK(create_signature(sig_mem, &args) == E_INVALIDARG);
      CHECK(sink_contains("IncrementingConstant.DestOffsetIn32BitValues=1 (is "
                          "beyond the root constants)"));

      /* 根常量的目的偏移加个数越过该根参数：同样拒绝，不另写一行。 */
      fill_args(desc, beyond, 2);
      args = make_args_n(desc, 2, 32);
      args.hRootSignature = hRsig;
      CHECK(create_signature(sig_mem, &args) == E_INVALIDARG);
      CHECK(sink_count("is beyond the root constants") == 1);
   }

   /* 五、第二个递增常量与第二个索引缓冲。 */
   {
      static const struct sig_arg two_incr[] = {
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT, 6, 0, 0 },
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT, 6, 0, 0 },
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 0, 0, 0 },
      };
      static const struct sig_arg two_ib[] = {
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW, 0, 0, 0 },
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW, 0, 0, 0 },
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED, 0, 0, 0 },
      };

      fill_args(desc, two_incr, 3);
      args = make_args_n(desc, 3, 32);
      args.hRootSignature = hRsig;
      CHECK(create_signature(sig_mem, &args) == E_INVALIDARG);
      CHECK(sink_contains("ArgumentDescs.Type=11 (has more than one "
                          "incrementing constant)"));

      fill_args(desc, two_ib, 3);
      args = make_args_n(desc, 3, 60);
      CHECK(create_signature(sig_mem, &args) == E_INVALIDARG);
      CHECK(sink_contains("ArgumentDescs.Type=4 (has more than one index "
                          "buffer argument)"));
   }

   /* 六、顶点槽不小于 32；同一个槽出现两次；槽 31 收下（不改根参数，不带根
    * 签名）。 */
   {
      static const struct sig_arg slot32[] = {
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW, 32, 0, 0 },
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 0, 0, 0 },
      };
      static const struct sig_arg slot31[] = {
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW, 31, 0, 0 },
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 0, 0, 0 },
      };
      static const struct sig_arg twice[] = {
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW, 3, 0, 0 },
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW, 3, 0, 0 },
         { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 0, 0, 0 },
      };

      fill_args(desc, slot32, 2);
      args = make_args_n(desc, 2, 32);
      CHECK(create_signature(sig_mem, &args) == E_INVALIDARG);
      CHECK(sink_contains("VertexBuffer.Slot=32 (is not below 32)"));

      fill_args(desc, slot31, 2);
      args = make_args_n(desc, 2, 32);
      CHECK(create_signature(sig_mem, &args) == S_OK);
      CHECK(d3d12_cmd_signature_vb_slot_mask(
               (struct d3d12_cmd_signature *)sig_mem) == (1u << 31));
      destroy_signature(sig_mem);

      fill_args(desc, twice, 3);
      args = make_args_n(desc, 3, 48);
      CHECK(create_signature(sig_mem, &args) == E_INVALIDARG);
      CHECK(sink_contains("VertexBuffer.Slot=3 (binds a vertex buffer slot "
                          "twice)"));
   }

   destroy_sig_rsig(hRsig);
}

/* 用例 9：根签名与节点掩码。根签名为空与非空都收下，非空的句柄原样存下；
 * 节点掩码 0、1 收下，2 拒绝。 */
static void
case_root_signature_and_node_mask(void)
{
   D3D12DDI_INDIRECT_ARGUMENT_DESC desc;
   D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args;

   setup_table();
   d3d12_log_reset_for_test();
   sink_reset();

   args = make_args(&desc);
   CHECK(create_signature(sig_mem, &args) == S_OK);
   CHECK(d3d12_cmd_signature_root_signature(
            (struct d3d12_cmd_signature *)sig_mem) == NULL);
   destroy_signature(sig_mem);

   args.hRootSignature.pDrvPrivate = TEST_ROOT_SIGNATURE;
   CHECK(create_signature(sig_mem2, &args) == S_OK);
   CHECK(d3d12_cmd_signature_root_signature(
            (struct d3d12_cmd_signature *)sig_mem2) == TEST_ROOT_SIGNATURE);
   destroy_signature(sig_mem2);

   args = make_args(&desc);
   args.NodeMask = 0;
   CHECK(create_signature(sig_mem3, &args) == S_OK);
   destroy_signature(sig_mem3);
   args.NodeMask = 1;
   CHECK(create_signature(sig_mem3, &args) == S_OK);
   destroy_signature(sig_mem3);
   args.NodeMask = 2;
   CHECK(create_signature(sig_mem3, &args) == E_INVALIDARG);
   CHECK(sink_contains("NodeMask=2 (is not 0 or 1)"));
}

/* 用例 10：建拆与日志。建成行、销毁行、销毁没有建出的对象；销毁之后再查询
 * 回未建出。 */
static void
case_create_destroy(void)
{
   D3D12DDI_INDIRECT_ARGUMENT_DESC desc;
   D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args;
   char line[160];

   setup_table();
   sink_reset();

   args = make_args(&desc);
   CHECK(create_signature(sig_mem, &args) == S_OK);
   CHECK(d3d12_cmd_signature_is_created(
      (struct d3d12_cmd_signature *)sig_mem));
   /* 建成行带种类与一条命令的字节数：DISPATCH 的签名是计算签名、一条命令 12
    * 字节；销毁行照旧写步长。 */
   snprintf(line, sizeof(line),
            "pfnCreateCommandSignature: command signature %p created: byte "
            "stride 12, command bytes 12, kind compute, root signature %p",
            (void *)sig_mem, (void *)NULL);
   CHECK(sink_contains(line));
   destroy_signature(sig_mem);
   CHECK(!d3d12_cmd_signature_is_created(
      (struct d3d12_cmd_signature *)sig_mem));
   snprintf(line, sizeof(line),
            "pfnDestroyCommandSignature: command signature %p destroyed: "
            "byte stride 12", (void *)sig_mem);
   CHECK(sink_contains(line));

   /* 再拆一次：对象已经清掉，只写一行原因，不改内存。拆一份从来没有建出的
    * 内存（全零）走同一条原因：同一原因只写第一次，收集到的仍是一行。 */
   destroy_signature(sig_mem);
   CHECK(sink_contains("was not created (magic 0x00000000)"));

   memset(sig_mem2, 0, sizeof(sig_mem2));
   destroy_signature(sig_mem2);
   CHECK(sink_count("was not created (magic 0x00000000)") == 1);
}

/* 用例 11：空参数。设备与私有内存各为空一次。 */
static void
case_null_args(void)
{
   D3D12DDI_INDIRECT_ARGUMENT_DESC desc;
   D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args;
   D3D12DDI_HDEVICE hDevice_null;
   D3D12DDI_HCOMMANDSIGNATURE hSignature_null;

   setup_table();
   d3d12_log_reset_for_test();
   sink_reset();
   args = make_args(&desc);

   memset(&hDevice_null, 0, sizeof(hDevice_null));
   CHECK(core_table.pfnCreateCommandSignature(hDevice_null, &args,
                                              make_signature(sig_mem)) ==
         E_INVALIDARG);
   CHECK(sink_contains("pfnCreateCommandSignature: invalid argument: hDevice "
                       "is NULL, return E_INVALIDARG"));

   memset(&hSignature_null, 0, sizeof(hSignature_null));
   CHECK(core_table.pfnCreateCommandSignature(make_device(), &args,
                                              hSignature_null) ==
         E_INVALIDARG);
   CHECK(sink_contains("hSignature.pDrvPrivate is NULL, return E_INVALIDARG"));

   /* 拆设备为空的一份：只写一行原因，不访问对象。 */
   core_table.pfnDestroyCommandSignature(hDevice_null,
                                         make_signature(sig_mem));
   CHECK(sink_contains("pfnDestroyCommandSignature: invalid argument: hDevice "
                       "is NULL"));
}

/* 用例 12：1088 报 1_1。DataSize=4（开发板实测）收下；超出 DataSize 的字节不
 * 动；大小 0、8 拒绝。 */
static void
case_caps_1088(void)
{
   static const UINT bad[] = { 0, 8 };
   unsigned char buf[8];
   D3D12DDIARG_GETCAPS caps;
   size_t i;

   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   memset(&caps, 0, sizeof(caps));
   caps.Type = D3D12DDICAPS_TYPE_OPTIONS_0110;
   caps.pData = buf;
   caps.DataSize = sizeof(D3D12DDI_OPTIONS_DATA_0110);
   CHECK(d3d12_caps_get(NULL, &caps) == S_OK);
   CHECK(((D3D12DDI_OPTIONS_DATA_0110 *)buf)->ExecuteIndirectTier ==
         D3D12DDI_EXECUTE_INDIRECT_TIER_1_1);
   CHECK(((D3D12DDI_OPTIONS_DATA_0110 *)buf)->ExecuteIndirectTier !=
         D3D12DDI_EXECUTE_INDIRECT_TIER_1_0);
   CHECK(buf[sizeof(D3D12DDI_OPTIONS_DATA_0110)] == 0xAA);
   CHECK(sink_contains("Type=1088 DataSize=4 "
                       "answer=ExecuteIndirectTier=11 (1_1)"));

   for (i = 0; i < N_ELEMENTS(bad); i++) {
      memset(buf, 0xAA, sizeof(buf));
      caps.DataSize = bad[i];
      CHECK(d3d12_caps_get(NULL, &caps) == E_INVALIDARG);
      CHECK(buf[0] == 0xAA);
   }
   CHECK(sink_contains("accepted DataSize=4"));
}

/* ---- 执行一侧：设备、缓冲、管线状态与列表 --------------------------------- */

static struct d3d12_fake_rt rt;
static struct d3d12_device exec_dev_mem;
static D3D12DDIARG_OPENADAPTER open_args;

/* 两个缓冲各一块堆与资源；池、录制器与列表各一块（列表内嵌根参数的两份状态，
 * 给足）。 */
static uint64_t arg_heap_mem[64];
/* 资源私有内存的测试缓冲：长度随 d3d12_resource_private_size() 变化（取 96 个 uint64_t）。 */
static uint64_t arg_res_mem[96];
/* 光线追踪派发的参数缓冲比上面这一对长：3 条步长 112 字节的命令读到最后一个
 * 字节是 328，用 256 字节的缓冲会被区间核对拒绝。 */
static uint64_t rays_heap_mem[64];
static uint64_t rays_res_mem[160];
static uint64_t count_heap_mem[64];
static uint64_t count_res_mem[96];
static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];
static uint64_t list_mem[320];

/* 根签名、着色器与管线状态的私有内存。 */
static _Alignas(8) unsigned char er_sig_mem[4096];
static _Alignas(8) unsigned char e_shader_mem[4096];
static _Alignas(8) unsigned char e_pso_mem[256];

/* 两个缓冲的 Width：参数缓冲与计数缓冲都用 256 字节，越界的用例按它算。 */
#define EXEC_BUFFER_WIDTH 256u
#define EXEC_RAYS_BUFFER_WIDTH 1024u
#define TEST_RT_RESOURCE 0x40000741u

/* 缓冲带着非空清除值建出（与内存一区的用例同一写法）。 */
static const D3D12DDI_CLEAR_VALUES exec_clear_values = {
   .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
   .Color = { 1.0f, 2.0f, 3.0f, 4.0f },
};

/* 开发板实测的哈希（与翻译单测同一份）。 */
static const unsigned char board_hash[D3D12_DXIL_SHADER_HASH_BYTES] = {
   0x29, 0xa4, 0x31, 0x27, 0x07, 0xfb, 0x6d, 0x52,
   0x26, 0x02, 0x25, 0xae, 0x95, 0x00, 0x6a, 0xf0,
};

static D3D12DDI_HDEVICE
exec_make_device(void)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = &exec_dev_mem;
   return hDevice;
}

static void
exec_create_device(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;

   d3d12_fake_rt_init(&rt);
   d3d12_fake_backend_install();

   memset(&open_args, 0, sizeof(open_args));
   if (FAILED(d3d12_fake_rt_open(&rt, &open_args))) {
      fprintf(stderr, "FAIL: cannot open the test adapter\n");
      fails++;
      return;
   }

   memset(&exec_dev_mem, 0, sizeof(exec_dev_mem));
   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = &rt;
   /* 开发板实测的 Interface 与 Version（模块文档 loading/device/）。 */
   args.Interface = 0x000C0050;
   args.Version = 0x006E0000;
   args.pKTCallbacks = &rt.kt_cbs;
   args.hDrvDevice.pDrvPrivate = &exec_dev_mem;
   args.p12UMCallbacks_0062 = &rt.um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   if (FAILED(d3d12_device_create(open_args.hAdapter, &args))) {
      fprintf(stderr, "FAIL: cannot create the test device\n");
      fails++;
   }
}

static void
exec_destroy_device(void)
{
   D3D12DDI_HDEVICE hDevice = exec_make_device();

   d3d12_device_destroy(hDevice);
   rt.funcs.pfnCloseAdapter(open_args.hAdapter);
}

/* 内存一区、命令列表一区与 indirect 一区：缓冲、池、列表、签名与间接执行都要
 * 走真的表项。 */
static void
setup_exec_table(void)
{
   struct d3d12_ddi_tables table_list;

   memset(&core_table, 0, sizeof(core_table));
   memset(&cl_table, 0, sizeof(cl_table));
   memset(&table_list, 0, sizeof(table_list));
   table_list.device_core = &core_table;
   table_list.command_list = &cl_table;
   d3d12_ddi_area_memory(&table_list);
   d3d12_ddi_area_pipelines(&table_list);
   d3d12_ddi_area_command_lists(&table_list);
   d3d12_ddi_area_indirect(&table_list);
}

static HRESULT
create_buffer(uint64_t *heap_mem, uint64_t *res_mem, UINT64 width)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_mem, 0, 64 * sizeof(uint64_t));
   memset(res_mem, 0, 64 * sizeof(uint64_t));

   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = 65536;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = D3D12DDI_RT_BUFFER;
   resource_desc.Width = width;
   resource_desc.Height = 1;
   resource_desc.DepthOrArraySize = 1;
   resource_desc.MipLevels = 1;
   resource_desc.Format = DXGI_FORMAT_UNKNOWN;
   resource_desc.SampleDesc.Count = 1;
   resource_desc.SampleDesc.Quality = 0;
   resource_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   resource_desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   resource_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(
      exec_make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc,
      &exec_clear_values, session, hResource);
}

static void
destroy_buffer(uint64_t *heap_mem, uint64_t *res_mem)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hResource.pDrvPrivate = res_mem;
   core_table.pfnDestroyHeapAndResource(exec_make_device(), hHeap, hResource);
}

static D3D12DDI_HRESOURCE
resource_handle(uint64_t *res_mem)
{
   D3D12DDI_HRESOURCE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = res_mem;
   return h;
}

static D3D12DDI_HRESOURCE
resource_none(void)
{
   D3D12DDI_HRESOURCE h;

   memset(&h, 0, sizeof(h));
   return h;
}

/* 一次间接执行的放置：资源句柄加偏移。资源句柄为空时表示没有计数缓冲。 */
static D3D12DDIARG_BUFFER_PLACEMENT
placement(D3D12DDI_HRESOURCE resource, uint64_t offset)
{
   D3D12DDIARG_BUFFER_PLACEMENT p;

   memset(&p, 0, sizeof(p));
   p.BaseAddress.UMD.hResource = resource;
   p.BaseAddress.UMD.Offset = offset;
   return p;
}

static D3D12DDI_HCOMMANDSIGNATURE
exec_signature_handle(uint64_t *mem)
{
   D3D12DDI_HCOMMANDSIGNATURE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   return h;
}

/* 按步长与动作参数的类型建一份单动作签名。 */
static HRESULT
exec_create_signature_type(uint64_t *mem, UINT stride, unsigned type)
{
   D3D12DDI_INDIRECT_ARGUMENT_DESC desc;
   D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args;

   memset(&desc, 0, sizeof(desc));
   desc.Type = (D3D12DDI_INDIRECT_ARGUMENT_TYPE)type;
   memset(&args, 0, sizeof(args));
   args.ByteStride = stride;
   args.NumArgumentDescs = 1;
   args.pArgumentDescs = &desc;
   args.NodeMask = 0;
   memset(mem, 0, 16 * sizeof(uint64_t));
   return core_table.pfnCreateCommandSignature(exec_make_device(), &args,
                                               exec_signature_handle(mem));
}

/* 按步长建一份只含 DISPATCH 的签名。 */
static HRESULT
exec_create_signature(uint64_t *mem, UINT stride)
{
   return exec_create_signature_type(mem, stride,
                                     D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH);
}

/* ---- 池、录制器与列表 ------------------------------------------------------ */

static HRESULT
create_pool(void)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 args;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   memset(pool_mem, 0, sizeof(pool_mem));
   memset(&args, 0, sizeof(args));
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool_mem;
   return core_table.pfnCreateCommandPool(exec_make_device(), &args, hPool);
}

static HRESULT
create_recorder(void)
{
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 args;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;

   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(&args, 0, sizeof(args));
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   return core_table.pfnCreateCommandRecorder(exec_make_device(), &args,
                                              hRecorder);
}

static void
set_recorder_target(void)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool_mem;
   core_table.pfnCommandRecorderSetCommandPoolAsTarget(exec_make_device(),
                                                       hRecorder, hPool);
}

static D3D12DDI_HCOMMANDLIST
list_handle(void)
{
   D3D12DDI_HCOMMANDLIST h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = list_mem;
   return h;
}

static D3D12DDI_HCOMMANDPOOL_0040
pool_handle(void)
{
   D3D12DDI_HCOMMANDPOOL_0040 h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = pool_mem;
   return h;
}

static void
create_list(void)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   memset(list_mem, 0, sizeof(list_mem));
   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   args.ID = 1;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = &rt;
   CHECK(core_table.pfnCreateCommandList(exec_make_device(), &args,
                                         list_handle(), hRTList) == S_OK);
}

static void
destroy_list(void)
{
   core_table.pfnDestroyCommandList(exec_make_device(), list_handle());
}

static void
reset_list(void)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;

   memset(&args, 0, sizeof(args));
   args.hDrvCommandRecorder.pDrvPrivate = recorder_mem;
   cl_table.pfnResetCommandList(list_handle(), &args);
}

static void
close_list(void)
{
   cl_table.pfnCloseCommandList(list_handle());
}

static void
begin_recording(void)
{
   CHECK(create_pool() == S_OK);
   CHECK(create_recorder() == S_OK);
   set_recorder_target();
   create_list();
   reset_list();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
}

static void
end_recording(void)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;

   destroy_list();
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   core_table.pfnDestroyCommandRecorder(exec_make_device(), hRecorder);
   core_table.pfnDestroyCommandPool(exec_make_device(), pool_handle());
}

/* ---- 根签名、着色器与管线状态 ---------------------------------------------- */

static D3D12DDI_HROOTSIGNATURE
exec_rsig_handle(void)
{
   D3D12DDI_HROOTSIGNATURE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = er_sig_mem;
   return h;
}

/* 根常量四个字加根 UAV 的根签名：语料 cs_root_constants 读 b0 的四个字。 */
static D3D12DDI_HROOTSIGNATURE
create_root_signature(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;

   memset(&params[0], 0, sizeof(params[0]));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[0].Constants.ShaderRegister = 0;
   params[0].Constants.RegisterSpace = 0;
   params[0].Constants.Num32BitValues = 4;

   memset(&params[1], 0, sizeof(params[1]));
   params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[1].Descriptor.ShaderRegister = 0;
   params[1].Descriptor.RegisterSpace = 0;
   params[1].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;

   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 2;
   desc.pRootParameters = params;
   desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;

   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &desc;
   args.NodeMask = 1;
   memset(er_sig_mem, 0, sizeof(er_sig_mem));
   CHECK(d3d12_root_signature_create(exec_make_device(), &args,
                                     exec_rsig_handle()) == S_OK);
   return exec_rsig_handle();
}

static D3D12DDI_HPIPELINESTATE
exec_pso_handle(void)
{
   D3D12DDI_HPIPELINESTATE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = e_pso_mem;
   return h;
}

/* 用语料 cs_root_constants 与根签名建出计算管线状态。 */
static D3D12DDI_HPIPELINESTATE
create_pipeline(D3D12DDI_HROOTSIGNATURE hRootSignature)
{
   D3D12DDIARG_CREATE_SHADER_0026 shader_args;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HSHADER hShader;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   const struct d3d12_dxil_corpus_entry *entry =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS];

   memset(&sig, 0, sizeof(sig));
   memset(&shader_args, 0, sizeof(shader_args));
   shader_args.pShaderCode = (const UINT *)entry->code;
   shader_args.IOSignatures.Standard = &sig;
   shader_args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   memcpy(shader_args.ShaderCodeHash.Hash, board_hash, sizeof(board_hash));
   memset(e_shader_mem, 0, sizeof(e_shader_mem));
   memset(&hShader, 0, sizeof(hShader));
   hShader.pDrvPrivate = e_shader_mem;
   d3d12_shader_create_compute(exec_make_device(), &shader_args, hShader);

   memset(&args, 0, sizeof(args));
   args.hComputeShader = hShader;
   args.hRootSignature = hRootSignature;
   args.SampleMask = 0xffffffff; /* 开发板实测 */
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1; /* 开发板实测 */
   args.NodeMask = 0x1;       /* 开发板实测 */
   args.ViewInstancingDesc.ViewInstanceCount = 0;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   memset(e_pso_mem, 0, sizeof(e_pso_mem));
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(exec_make_device(), &args, exec_pso_handle(),
                               hRtPso) == S_OK);
   return exec_pso_handle();
}

static void
destroy_pipeline(void)
{
   d3d12_pipeline_destroy(exec_make_device(), exec_pso_handle());
}

static void
destroy_shader(void)
{
   D3D12DDI_HSHADER h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = e_shader_mem;
   d3d12_shader_destroy(exec_make_device(), h);
}

static void
destroy_root_signature(void)
{
   d3d12_root_signature_destroy(exec_make_device(), exec_rsig_handle());
}

/* ---- 绘制一侧的对象：零参数根签名、顶点着色器、三种状态对象与一个没有渲染
 * 目标的图形管线状态 ------------------------------------------------
 *
 * 间接绘制的图形一支要过绘制前的全部核对：一份建出的图形管线状态、与它同摘要的
 * 根签名、已设的拓扑与（带索引绘制时）一个登记过地址的索引缓冲。这里按绘制单测
 * 的同一组对象建出最小的一份：没有渲染目标与深度附件（开通道时按空附件）、没有
 * 输入布局（绘制前不绑顶点缓冲）。 */

static _Alignas(8) unsigned char eg_rsig_mem[4096];
static _Alignas(8) unsigned char eg_vs_mem[8192];
static _Alignas(16) unsigned char eg_blend_mem[1024];
static _Alignas(16) unsigned char eg_ds_mem[1024];
static _Alignas(16) unsigned char eg_raster_mem[1024];
static _Alignas(8) unsigned char eg_pso_mem[16384];
static D3D12DDI_HBLENDSTATE exec_gfx_blend;
static D3D12DDI_HDEPTHSTENCILSTATE exec_gfx_ds;
static D3D12DDI_HRASTERIZERSTATE exec_gfx_raster;
static D3D12DDI_HSHADER exec_gfx_vs;
static D3D12DDI_HPIPELINESTATE exec_gfx_pso;

static D3D12DDI_HROOTSIGNATURE
exec_gfx_rsig_handle(void)
{
   D3D12DDI_HROOTSIGNATURE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = eg_rsig_mem;
   return h;
}

/* 零参数的图形根签名：动作参数不改根参数，绘制前的核对只比较根签名摘要与管线
 * 状态，因此空的一份就够。 */
static void
create_gfx_root_signature(void)
{
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;

   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 0;
   desc.pRootParameters = NULL;
   desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &desc;
   args.NodeMask = 1;
   memset(eg_rsig_mem, 0, sizeof(eg_rsig_mem));
   CHECK(d3d12_root_signature_create(exec_make_device(), &args,
                                     exec_gfx_rsig_handle()) == S_OK);
}

/* 顶点着色器：签名条目为空（管线状态没有输入布局）。 */
static void
create_gfx_vertex_shader(void)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   const struct d3d12_dxil_corpus_entry *entry =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION];
   SIZE_T size;

   memset(&args, 0, sizeof(args));
   args.hRootSignature = exec_gfx_rsig_handle();
   args.pShaderCode = (const UINT *)entry->code;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   memcpy(args.ShaderCodeHash.Hash, board_hash, sizeof(board_hash));
   size = d3d12_shader_calc_private_size(exec_make_device(), &args);
   CHECK(size > 0 && size <= sizeof(eg_vs_mem));
   memset(eg_vs_mem, 0, sizeof(eg_vs_mem));
   memset(&exec_gfx_vs, 0, sizeof(exec_gfx_vs));
   exec_gfx_vs.pDrvPrivate = eg_vs_mem;
   d3d12_shader_create_vertex(exec_make_device(), &args, exec_gfx_vs);
}

/* 三个状态对象取 D3D12 的缺省描述。深度与模板都关：没有深度模板附件的管线状态
 * 不读 DSVFormat。 */
static void
create_gfx_states(void)
{
   D3D12DDI_BLEND_DESC_0010 blend;
   D3D12DDI_DEPTH_STENCIL_DESC_0095 ds;
   D3D12DDI_RASTERIZER_DESC_0102 raster;
   unsigned i;

   memset(&blend, 0, sizeof(blend));
   for (i = 0; i < D3D12DDI_SIMULTANEOUS_RENDER_TARGET_COUNT; i++) {
      blend.RenderTarget[i].SrcBlend = 2;
      blend.RenderTarget[i].DestBlend = 1;
      blend.RenderTarget[i].BlendOp = 1;
      blend.RenderTarget[i].SrcBlendAlpha = 2;
      blend.RenderTarget[i].DestBlendAlpha = 1;
      blend.RenderTarget[i].BlendOpAlpha = 1;
      blend.RenderTarget[i].LogicOp = 4;
      blend.RenderTarget[i].RenderTargetWriteMask = 0xf;
   }
   memset(&ds, 0, sizeof(ds));
   memset(&raster, 0, sizeof(raster));
   raster.FillMode = 3;
   raster.CullMode = 3;
   raster.DepthClipEnable = 1;

   memset(eg_blend_mem, 0, sizeof(eg_blend_mem));
   memset(&exec_gfx_blend, 0, sizeof(exec_gfx_blend));
   exec_gfx_blend.pDrvPrivate = eg_blend_mem;
   CHECK(d3d12_blend_state_calc_private_size(exec_make_device(), &blend) > 0);
   d3d12_blend_state_create(exec_make_device(), &blend, exec_gfx_blend);

   memset(eg_ds_mem, 0, sizeof(eg_ds_mem));
   memset(&exec_gfx_ds, 0, sizeof(exec_gfx_ds));
   exec_gfx_ds.pDrvPrivate = eg_ds_mem;
   CHECK(d3d12_depth_stencil_state_calc_private_size(exec_make_device(), &ds) > 0);
   d3d12_depth_stencil_state_create(exec_make_device(), &ds, exec_gfx_ds);

   memset(eg_raster_mem, 0, sizeof(eg_raster_mem));
   memset(&exec_gfx_raster, 0, sizeof(exec_gfx_raster));
   exec_gfx_raster.pDrvPrivate = eg_raster_mem;
   CHECK(d3d12_rasterizer_state_calc_private_size(exec_make_device(), &raster) >
         0);
   d3d12_rasterizer_state_create(exec_make_device(), &raster, exec_gfx_raster);
}

/* 图形管线状态：一个顶点着色器、三角形拓扑、没有渲染目标与深度附件。 */
static void
create_gfx_pipeline(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   SIZE_T size = d3d12_pipeline_gfx_private_size();

   CHECK(size > 0 && size <= sizeof(eg_pso_mem));
   memset(&args, 0, sizeof(args));
   args.hVertexShader = exec_gfx_vs;
   args.hRootSignature = exec_gfx_rsig_handle();
   args.hBlendState = exec_gfx_blend;
   args.SampleMask = 0xffffffff;
   args.hRasterizerState = exec_gfx_raster;
   args.hDepthStencilState = exec_gfx_ds;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 0;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   memset(eg_pso_mem, 0, sizeof(eg_pso_mem));
   memset(&exec_gfx_pso, 0, sizeof(exec_gfx_pso));
   exec_gfx_pso.pDrvPrivate = eg_pso_mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(exec_make_device(), &args, exec_gfx_pso,
                               hRtPso) == S_OK);
}


/* ---- 网格管线：网格派发的间接绘制与改状态的网格派发要用 --------------------
 *
 * 网格派发执行的是网格管线，绘制前的核对按管线状态的网格段跳过输入装配。这里建
 * 两个网格管线状态：一份用零参数的图形根签名（不改状态的签名），一份用 R1（改
 * 状态的签名，补丁表按 R1 换算）。网格段用语料 ms_tri，顶点输出组是 SV_Position
 * 与 COLOR0，图元输出组为空；没有像素段、渲染目标与深度附件。
 */

static _Alignas(8) unsigned char exec_mesh_shader_mem[8192];
static _Alignas(8) unsigned char exec_mesh_shader_rs_mem[8192];
static _Alignas(16) unsigned char exec_mesh_pso_mem[16384];
static _Alignas(16) unsigned char exec_mesh_pso_rs_mem[16384];
static D3D12DDIARG_SIGNATURE_ENTRY_0012 exec_mesh_out[2];
static D3D12DDI_HSHADER exec_mesh_shader;
static D3D12DDI_HSHADER exec_mesh_shader_rs;
static D3D12DDI_HPIPELINESTATE exec_mesh_pso;
static D3D12DDI_HPIPELINESTATE exec_mesh_pso_rs;

/* 网格着色器对象：签名取 DDI 的 IOSignatures.Mesh，大小走网格段的大小入口。 */
static D3D12DDI_HSHADER
exec_create_mesh_shader(D3D12DDI_HROOTSIGNATURE hRs, unsigned char *mem,
                        D3D12DDI_HSHADER *out)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDIARG_MESH_IO_SIGNATURES sig;
   const struct d3d12_dxil_corpus_entry *entry =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_MS_TRI];
   SIZE_T size;
   unsigned i;

   memset(exec_mesh_out, 0, sizeof(exec_mesh_out));
   exec_mesh_out[0].SystemValue = (D3D10_SB_NAME)1; /* SV_Position */
   exec_mesh_out[0].Mask = 0xf;
   exec_mesh_out[1].Register = 1; /* COLOR0 */
   exec_mesh_out[1].Mask = 0xf;
   for (i = 0; i < N_ELEMENTS(exec_mesh_out); i++) {
      exec_mesh_out[i].RegisterComponentType =
         D3D10_SB_REGISTER_COMPONENT_FLOAT32;
      exec_mesh_out[i].MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   }
   memset(&sig, 0, sizeof(sig));
   sig.pVertexOutputSignature = exec_mesh_out;
   sig.NumVertexOutputSignatureEntries = N_ELEMENTS(exec_mesh_out);

   memset(&args, 0, sizeof(args));
   args.hRootSignature = hRs;
   args.pShaderCode = (const UINT *)entry->code;
   args.IOSignatures.Mesh = &sig;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   memcpy(args.ShaderCodeHash.Hash, board_hash, sizeof(board_hash));
   size = d3d12_shader_calc_private_mesh_size(exec_make_device(), &args);
   CHECK(size > 0 && size <= 8192);
   memset(mem, 0, 8192);
   memset(out, 0, sizeof(*out));
   out->pDrvPrivate = mem;
   d3d12_shader_create_mesh(exec_make_device(), &args, *out);
   return *out;
}

/* 网格管线状态：网格段与调用方给的根签名，没有像素段与渲染目标。 */
static D3D12DDI_HPIPELINESTATE
exec_create_mesh_pso(D3D12DDI_HSHADER ms, D3D12DDI_HROOTSIGNATURE hRs,
                     unsigned char *mem, D3D12DDI_HPIPELINESTATE *out)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   struct d3d12_pipeline_gfx_info info;
   SIZE_T size = d3d12_pipeline_gfx_private_size();

   CHECK(size > 0 && size <= 16384);
   memset(&args, 0, sizeof(args));
   args.hMeshShader = ms;
   args.hRootSignature = hRs;
   args.hBlendState = exec_gfx_blend;
   args.SampleMask = 0xffffffff;
   args.hRasterizerState = exec_gfx_raster;
   args.hDepthStencilState = exec_gfx_ds;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 0;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   memset(mem, 0, 16384);
   memset(out, 0, sizeof(*out));
   out->pDrvPrivate = mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(exec_make_device(), &args, *out, hRtPso) ==
         S_OK);
   CHECK(d3d12_pipeline_gfx_get_info(mem, &info) && info.has_mesh);
   return *out;
}

/* 两个网格着色器与两个网格管线状态：零参数根签名的一份与调用方给的根签名（R1，
 * 改状态的签名用）的一份。两份着色器与管线状态各用一块私有内存。 */
static void
create_mesh_objects(D3D12DDI_HROOTSIGNATURE hStateRsig)
{
   exec_create_mesh_shader(exec_gfx_rsig_handle(), exec_mesh_shader_mem,
                           &exec_mesh_shader);
   exec_create_mesh_shader(hStateRsig, exec_mesh_shader_rs_mem,
                           &exec_mesh_shader_rs);
   exec_create_mesh_pso(exec_mesh_shader, exec_gfx_rsig_handle(),
                        exec_mesh_pso_mem, &exec_mesh_pso);
   exec_create_mesh_pso(exec_mesh_shader_rs, hStateRsig, exec_mesh_pso_rs_mem,
                        &exec_mesh_pso_rs);
}

static void
destroy_mesh_objects(void)
{
   d3d12_pipeline_destroy(exec_make_device(), exec_mesh_pso_rs);
   d3d12_pipeline_destroy(exec_make_device(), exec_mesh_pso);
   d3d12_shader_destroy(exec_make_device(), exec_mesh_shader_rs);
   d3d12_shader_destroy(exec_make_device(), exec_mesh_shader);
}

/* 列表上设网格管线状态与同一份图形根签名，并按绘制前的动态状态设视口、裁剪框、
 * 混合系数与模板参考值：网格派发的绘制前核对按它通过（不读拓扑、顶点与索引缓冲）。 */
static void
exec_set_mesh_state(D3D12DDI_HPIPELINESTATE hPso,
                    D3D12DDI_HROOTSIGNATURE hRsig)
{
   D3D12DDI_VIEWPORT vp;
   D3D12DDI_RECT rect;
   const FLOAT blend[4] = { 1.0f, 1.0f, 1.0f, 1.0f };

   cl_table.pfnSetPipelineState(list_handle(), hPso);
   cl_table.pfnSetGraphicsRootSignature(list_handle(), hRsig);
   memset(&vp, 0, sizeof(vp));
   vp.Width = 64.0f;
   vp.Height = 64.0f;
   vp.MaxDepth = 1.0f;
   cl_table.pfnRsSetViewports(list_handle(), 1, &vp);
   memset(&rect, 0, sizeof(rect));
   rect.right = 64;
   rect.bottom = 64;
   cl_table.pfnRsSetScissorRects(list_handle(), 1, &rect);
   cl_table.pfnOmSetBlendFactor(list_handle(), blend);
   cl_table.pfnOmSetStencilRef(list_handle(), 0);
}

static void
destroy_gfx_objects(void)
{
   d3d12_pipeline_destroy(exec_make_device(), exec_gfx_pso);
   d3d12_shader_destroy(exec_make_device(), exec_gfx_vs);
   d3d12_blend_state_destroy(exec_make_device(), exec_gfx_blend);
   d3d12_depth_stencil_state_destroy(exec_make_device(), exec_gfx_ds);
   d3d12_rasterizer_state_destroy(exec_make_device(), exec_gfx_raster);
   d3d12_root_signature_destroy(exec_make_device(), exec_gfx_rsig_handle());
}

/* 列表上设图形管线状态、同一份根签名与三角形拓扑，并绑一个索引缓冲：图形签名
 * 的绘制前核对按它全部通过。 */
static void
set_gfx_draw_state(void)
{
   D3D12DDI_INDEX_BUFFER_VIEW view;

   cl_table.pfnSetPipelineState(list_handle(), exec_gfx_pso);
   cl_table.pfnSetGraphicsRootSignature(list_handle(), exec_gfx_rsig_handle());
   cl_table.pfnIaSetTopology(list_handle(),
                             D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

   memset(&view, 0, sizeof(view));
   view.BufferLocation =
      d3d12_resource_address((const struct d3d12_resource *)arg_res_mem);
   view.SizeInBytes = 16;
   view.Format = DXGI_FORMAT_R16_UINT;
   cl_table.pfnIASetIndexBuffer(list_handle(), &view);
}

/* 列表上设管线状态、根签名与四个根常量：之后的上传与绑定才是可核对的。 */
static void
set_compute_state(D3D12DDI_HROOTSIGNATURE hRsig,
                  D3D12DDI_HPIPELINESTATE hPso)
{
   const UINT constants[4] = { 11, 12, 13, 14 };

   cl_table.pfnSetPipelineState(list_handle(), hPso);
   cl_table.pfnSetComputeRootSignature(list_handle(), hRsig);
   cl_table.pfnSetComputeRoot32BitConstants(list_handle(), 0, 4, constants, 0);
}

/* ---- 后端调用的计数 -------------------------------------------------------- */

static int cmd_mark;
static int bind_mark;

static void
mark_now(void)
{
   cmd_mark = d3d12_fake_backend_cmd_call_count();
   bind_mark = d3d12_fake_backend_bind_call_count();
}

static int
cmd_count_since(const char *name)
{
   int n = d3d12_fake_backend_cmd_call_count();
   int i;
   int count = 0;

   for (i = cmd_mark; i < n; i++) {
      const struct d3d12_fake_backend_cmd_call *rec =
         d3d12_fake_backend_cmd_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         count++;
   }
   return count;
}

static const struct d3d12_fake_backend_cmd_call *
cmd_nth_since(const char *name, int nth)
{
   int n = d3d12_fake_backend_cmd_call_count();
   int i;
   int seen = 0;

   for (i = cmd_mark; i < n; i++) {
      const struct d3d12_fake_backend_cmd_call *rec =
         d3d12_fake_backend_cmd_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0) {
         if (seen == nth)
            return rec;
         seen++;
      }
   }
   return NULL;
}

static int
bind_count_since(const char *name)
{
   int n = d3d12_fake_backend_bind_call_count();
   int i;
   int count = 0;

   for (i = bind_mark; i < n; i++) {
      const struct d3d12_fake_backend_bind_call *rec =
         d3d12_fake_backend_bind_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         count++;
   }
   return count;
}

/* 自 mark_now 起的第 nth 条某一项的绑定调用（按名字筛）。 */
static const struct d3d12_fake_backend_bind_call *
bind_nth_since(const char *name, int nth)
{
   int n = d3d12_fake_backend_bind_call_count();
   int i;
   int seen = 0;

   for (i = bind_mark; i < n; i++) {
      const struct d3d12_fake_backend_bind_call *rec =
         d3d12_fake_backend_bind_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0) {
         if (seen == nth)
            return rec;
         seen++;
      }
   }
   return NULL;
}

/* 列表错误回调收到的错误条数（选表回调的记录 table 非空、hr 为 S_OK，不计入）。 */
static int
list_error_count(void)
{
   int n = d3d12_fake_rt_cmdlist_count(&rt);
   int i;
   int count = 0;

   for (i = 0; i < n; i++) {
      const struct d3d12_fake_rt_cmdlist_cb *rec = d3d12_fake_rt_cmdlist(&rt, i);

      if (rec != NULL && rec->table == NULL && rec->hr != S_OK)
         count++;
   }
   return count;
}

static struct d3d12_cmd_pool *
list_pool(void)
{
   return d3d12_cmd_list_pool((struct d3d12_cmd_list *)list_mem);
}

/* 绘制一侧的调用记录（cmd_draw_indirect 记在"绘制"一节的表里）。 */
static int draw_mark;

static void
mark_draw_now(void)
{
   draw_mark = d3d12_fake_backend_draw_call_count();
}

static int
draw_count_since(const char *name)
{
   int n = d3d12_fake_backend_draw_call_count();
   int i;
   int count = 0;

   for (i = draw_mark; i < n; i++) {
      const struct d3d12_fake_backend_draw_call *rec =
         d3d12_fake_backend_draw_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         count++;
   }
   return count;
}

static const struct d3d12_fake_backend_draw_call *
draw_nth_since(const char *name, int nth)
{
   int n = d3d12_fake_backend_draw_call_count();
   int i;
   int seen = 0;

   for (i = draw_mark; i < n; i++) {
      const struct d3d12_fake_backend_draw_call *rec =
         d3d12_fake_backend_draw_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0) {
         if (seen == nth)
            return rec;
         seen++;
      }
   }
   return NULL;
}

/* ---- 用例 13：没有计数缓冲 ------------------------------------------------ */

static void
case_exec_no_count(D3D12DDI_HROOTSIGNATURE hRsig, D3D12DDI_HPIPELINESTATE hPso)
{
   uint64_t sig12_mem[16];
   uint64_t sig16_mem[16];
   void *arg_backend;
   D3D12DDI_HCOMMANDSIGNATURE hSig12;
   D3D12DDI_HCOMMANDSIGNATURE hSig16;
   D3D12DDIARG_BUFFER_PLACEMENT arg0;
   const struct d3d12_fake_backend_cmd_call *rec;
   int i;

   d3d12_fake_backend_reset();
   CHECK(exec_create_signature(sig12_mem, 12) == S_OK);
   CHECK(exec_create_signature(sig16_mem, 16) == S_OK);
   hSig12 = exec_signature_handle(sig12_mem);
   hSig16 = exec_signature_handle(sig16_mem);
   arg_backend = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)arg_res_mem, NULL);
   CHECK(arg_backend != NULL);

   begin_recording();
   set_compute_state(hRsig, hPso);

   /* 0 条命令什么也不做：不绑定、不推常量、不录派发。 */
   mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig12, 0, placement(resource_none(), 0),
                               placement(resource_none(), 0));
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 0);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);
   CHECK(d3d12_cmd_list_compute_bound((struct d3d12_cmd_list *)list_mem) == NULL);

   /* 1 条：第一次上传根参数并绑定编译结果，录一次间接派发（参数缓冲、偏移 0）。 */
   arg0 = placement(resource_handle(arg_res_mem), 0);
   mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig12, 1, arg0,
                               placement(resource_none(), 0));
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 1);
   rec = cmd_nth_since("cmd:dispatch_indirect", 0);
   CHECK(rec != NULL && rec->dst_buffer == arg_backend && rec->offset == 0);
   CHECK(d3d12_cmd_list_compute_bound((struct d3d12_cmd_list *)list_mem) ==
         (const void *)e_pso_mem);

   /* 同一次录制里再来 1 条：根参数不脏、绑定还在，只有间接派发。 */
   mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig12, 1, arg0,
                               placement(resource_none(), 0));
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 1);

   /* 步长 16、3 条、参数缓冲偏移 32：各条的偏移按步长递增。 */
   mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig16, 3,
                               placement(resource_handle(arg_res_mem), 32),
                               placement(resource_none(), 0));
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 3);
   for (i = 0; i < 3; i++) {
      rec = cmd_nth_since("cmd:dispatch_indirect", i);
      CHECK(rec != NULL && rec->dst_buffer == arg_backend &&
            rec->offset == 32 + (uint64_t)i * 16);
   }

   /* 步长 12、4 条、偏移 12：偏移按 12 递增到 48。 */
   mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig12, 4,
                               placement(resource_handle(arg_res_mem), 12),
                               placement(resource_none(), 0));
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 4);
   for (i = 0; i < 4; i++) {
      rec = cmd_nth_since("cmd:dispatch_indirect", i);
      CHECK(rec != NULL && rec->dst_buffer == arg_backend &&
            rec->offset == 12 + (uint64_t)i * 12);
   }
   CHECK(list_error_count() == 0);

   end_recording();
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSig16);
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSig12);
}

/* ---- 用例 14：有计数缓冲 -------------------------------------------------- */

static void
case_exec_with_count(D3D12DDI_HROOTSIGNATURE hRsig,
                     D3D12DDI_HPIPELINESTATE hPso)
{
   uint64_t sig_mem[16];
   D3D12DDI_HCOMMANDSIGNATURE hSig;
   void *scratch;
   uint64_t scratch_offset;
   const struct d3d12_fake_backend_cmd_call *rec;
   const struct d3d12_fake_backend_cmd_call *barrier;
   int i;

   d3d12_fake_backend_reset();
   CHECK(exec_create_signature(sig_mem, 12) == S_OK);
   hSig = exec_signature_handle(sig_mem);

   begin_recording();
   set_compute_state(hRsig, hPso);

   mark_now();
   cl_table.pfnExecuteIndirect(
      list_handle(), hSig, 4, placement(resource_handle(arg_res_mem), 4),
      placement(resource_handle(count_res_mem), 8));

   /* 内部计算着色器：绑内部着色器、推常量、派发各一次。 */
   CHECK(cmd_count_since("cmd:bind_compute_shader") >= 1);
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") >= 1);
   /* 一条屏障：着色器写到间接读。 */
   CHECK(cmd_count_since("cmd:barrier") == 1);
   barrier = cmd_nth_since("cmd:barrier", 0);
   CHECK(barrier != NULL);
   CHECK(barrier->src_stages == D3D12_CMD_STAGE_COMPUTE_SHADER);
   CHECK(barrier->src_access == D3D12_CMD_ACCESS_SHADER_WRITE);
   CHECK(barrier->dst_stages == D3D12_CMD_STAGE_DRAW_INDIRECT);
   CHECK(barrier->dst_access == D3D12_CMD_ACCESS_INDIRECT_COMMAND_READ);
   /* 改写之后重新绑应用的着色器、重传根参数（内部着色器清空了记账、作废了
    * 状态），因此绑定与推常量各两次。 */
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 2);
   CHECK(bind_count_since("bind:cmd_push_root") == 2);
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 4);
   /* 临时缓冲：一次分配，展开的条从它读，偏移按 12 字节递增。 */
   CHECK(d3d12_cmd_pool_scratch_block_count(list_pool()) == 1);
   CHECK(d3d12_cmd_pool_scratch_bytes(list_pool()) == 4 * 12);
   rec = cmd_nth_since("cmd:dispatch_indirect", 0);
   CHECK(rec != NULL);
   scratch = rec->dst_buffer;
   scratch_offset = rec->offset;
   for (i = 0; i < 4; i++) {
      rec = cmd_nth_since("cmd:dispatch_indirect", i);
      CHECK(rec != NULL && rec->dst_buffer == scratch &&
            rec->offset == scratch_offset + (uint64_t)i * 12);
   }
   CHECK(list_error_count() == 0);

   /* 这一步之后绑着的是应用的着色器：随后的直接派发不再重绑、不再传根参数。 */
   mark_now();
   cl_table.pfnDispatch(list_handle(), 1, 1, 1);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);
   CHECK(cmd_count_since("cmd:dispatch") == 1);

   end_recording();
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSig);
}

/* ---- 用例 15：临时缓冲在池复位后复用 -------------------------------------- */

static void
case_exec_scratch_reuse(D3D12DDI_HROOTSIGNATURE hRsig,
                        D3D12DDI_HPIPELINESTATE hPso)
{
   uint64_t sig_mem[16];
   D3D12DDI_HCOMMANDSIGNATURE hSig;
   void *scratch;
   uint64_t scratch_offset;
   const struct d3d12_fake_backend_cmd_call *rec;

   d3d12_fake_backend_reset();
   CHECK(exec_create_signature(sig_mem, 12) == S_OK);
   hSig = exec_signature_handle(sig_mem);

   begin_recording();
   set_compute_state(hRsig, hPso);
   mark_now();
   cl_table.pfnExecuteIndirect(
      list_handle(), hSig, 4, placement(resource_handle(arg_res_mem), 0),
      placement(resource_handle(count_res_mem), 0));
   CHECK(d3d12_cmd_pool_scratch_block_count(list_pool()) == 1);
   CHECK(d3d12_cmd_pool_scratch_bytes(list_pool()) == 4 * 12);
   rec = cmd_nth_since("cmd:dispatch_indirect", 0);
   scratch = rec == NULL ? NULL : rec->dst_buffer;
   scratch_offset = rec == NULL ? 0 : rec->offset;

   /* 关闭、池复位、再复位列表：临时缓冲回到起点，同一请求复用同一块。 */
   close_list();
   core_table.pfnResetCommandPool(exec_make_device(), pool_handle());
   CHECK(d3d12_cmd_pool_scratch_bytes(list_pool()) == 0);
   reset_list();
   set_compute_state(hRsig, hPso);

   mark_now();
   cl_table.pfnExecuteIndirect(
      list_handle(), hSig, 4, placement(resource_handle(arg_res_mem), 0),
      placement(resource_handle(count_res_mem), 0));
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 4);
   CHECK(d3d12_cmd_pool_scratch_block_count(list_pool()) == 1);
   CHECK(d3d12_cmd_pool_scratch_bytes(list_pool()) == 4 * 12);
   rec = cmd_nth_since("cmd:dispatch_indirect", 0);
   CHECK(rec != NULL && rec->dst_buffer == scratch &&
         rec->offset == scratch_offset);
   CHECK(list_error_count() == 0);

   end_recording();
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSig);
}

/* ---- 用例 16：拒绝 -------------------------------------------------------- */

static void
case_exec_rejects(D3D12DDI_HROOTSIGNATURE hRsig, D3D12DDI_HPIPELINESTATE hPso)
{
   uint64_t sig_mem[16];
   uint64_t zero_sig_mem[16];
   /* 全零的资源私有内存（没有建出的资源）：长度按 d3d12_resource_private_size
    * 取，判定建出与否时读到的字段都在其中。 */
   uint64_t zero_res_mem[96];
   D3D12DDI_HCOMMANDSIGNATURE hSig;
   D3D12DDIARG_BUFFER_PLACEMENT arg;

   d3d12_fake_backend_reset();
   CHECK(exec_create_signature(sig_mem, 12) == S_OK);
   hSig = exec_signature_handle(sig_mem);
   memset(zero_sig_mem, 0, sizeof(zero_sig_mem));
   memset(zero_res_mem, 0, sizeof(zero_res_mem));
   d3d12_log_reset_for_test();
   sink_reset();
   begin_recording();
   set_compute_state(hRsig, hPso);

   /* 签名不是建出的对象：写原因、不录命令。 */
   mark_now();
   cl_table.pfnExecuteIndirect(
      list_handle(), exec_signature_handle(zero_sig_mem), 1,
      placement(resource_handle(arg_res_mem), 0),
      placement(resource_none(), 0));
   CHECK(sink_contains("is not a created command signature"));
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 0);

   /* 图形签名（DRAW）：走间接绘制的一支，绘制前的核对发现列表上设的是计算管线
    * 状态，写一行原因跳过，不录命令。 */
   CHECK(exec_create_signature_type(
            zero_sig_mem, 16, D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW) == S_OK);
   mark_now();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(
      list_handle(), exec_signature_handle(zero_sig_mem), 1,
      placement(resource_handle(arg_res_mem), 0),
      placement(resource_none(), 0));
   CHECK(sink_contains("is not a created graphics pipeline state, the draw is "
                       "skipped"));
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 0);
   CHECK(draw_count_since("draw:draw_indirect") == 0);
   core_table.pfnDestroyCommandSignature(exec_make_device(),
                                         exec_signature_handle(zero_sig_mem));

   /* 参数缓冲句柄为空。 */
   mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig, 1, placement(resource_none(), 0),
                               placement(resource_none(), 0));
   CHECK(sink_contains("ArgumentBuffer resource handle is NULL"));
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 0);

   /* 参数缓冲的资源没有建出。 */
   mark_now();
   cl_table.pfnExecuteIndirect(
      list_handle(), hSig, 1, placement(resource_handle(zero_res_mem), 0),
      placement(resource_none(), 0));
   CHECK(sink_contains("ArgumentBuffer resource "));
   CHECK(sink_contains("is not a created resource"));
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 0);

   /* 参数缓冲偏移不对齐（2 字节）。 */
   mark_now();
   cl_table.pfnExecuteIndirect(
      list_handle(), hSig, 1, placement(resource_handle(arg_res_mem), 2),
      placement(resource_none(), 0));
   CHECK(sink_contains("ArgumentBuffer offset=2 is not 4-byte aligned"));
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 0);

   /* 参数缓冲越界：偏移 248 加 12 字节越过 Width 256。 */
   mark_now();
   cl_table.pfnExecuteIndirect(
      list_handle(), hSig, 1, placement(resource_handle(arg_res_mem), 248),
      placement(resource_none(), 0));
   CHECK(sink_contains("ArgumentBuffer offset=248 plus 12 bytes ends at 260, "
                       "beyond the resource Width=256"));
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 0);

   /* 参数缓冲 64 位溢出：偏移 0xFFFFFFFFFFFFFFFC 加 12 字节回绕。 */
   mark_now();
   cl_table.pfnExecuteIndirect(
      list_handle(), hSig, 1,
      placement(resource_handle(arg_res_mem), 0xFFFFFFFFFFFFFFFCull),
      placement(resource_none(), 0));
   CHECK(sink_contains("ArgumentBuffer offset=18446744073709551612 plus 12 bytes "
                       "overflows"));
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 0);

   /* 计数缓冲偏移不对齐（6 字节）。 */
   mark_now();
   arg = placement(resource_handle(arg_res_mem), 0);
   cl_table.pfnExecuteIndirect(
      list_handle(), hSig, 1, arg, placement(resource_handle(count_res_mem), 6));
   CHECK(sink_contains("CountBuffer offset=6 is not 4-byte aligned"));
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 0);

   /* 计数缓冲越界：偏移 256 加 4 字节越过 Width 256。 */
   mark_now();
   cl_table.pfnExecuteIndirect(
      list_handle(), hSig, 1, arg, placement(resource_handle(count_res_mem), 256));
   CHECK(sink_contains("CountBuffer offset=256 plus 4 bytes ends at 260, "
                       "beyond the resource Width=256"));
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 0);

   /* 计数缓冲 64 位溢出：偏移 0xFFFFFFFFFFFFFFFC 加 4 字节回绕。 */
   mark_now();
   cl_table.pfnExecuteIndirect(
      list_handle(), hSig, 1, arg,
      placement(resource_handle(count_res_mem), 0xFFFFFFFFFFFFFFFCull));
   CHECK(sink_contains("CountBuffer offset=18446744073709551612 plus 4 bytes "
                       "overflows"));
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 0);

   CHECK(list_error_count() == 0);
   end_recording();
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSig);
}

/* ---- 改列表状态的图形签名：根签名 R1、顶点输入与两个管线状态 ----------------
 *
 * R1 是
 * [TABLE(rp0), CONSTANT(rp1, 4), CBV(rp2), UAV(rp3)]，推常量共 9 个双字：CBV 在
 * 0、UAV 在 2、根常量在 4～7、描述符表在 8。管线状态的顶点输入引用槽 0 与槽 2，
 * 顶点着色器的第三个输入没有元素，落在零绑定槽 1（取没有被占用的最小槽号）。 */

static _Alignas(8) unsigned char istat_rsig_mem[4096];
static _Alignas(8) unsigned char istat_rsig_cbv_mem[4096];
static _Alignas(8) unsigned char istat_vs_mem[8192];
static _Alignas(16) unsigned char istat_layout_mem[4096];
static _Alignas(8) unsigned char istat_pso_mem[3][16384];
static D3D12DDIARG_SIGNATURE_ENTRY_0012 istat_vs_in[3];
static D3D12DDIARG_SIGNATURE_ENTRY_0012 istat_vs_out[1];
static D3D12DDIARG_INPUT_ELEMENT_DESC istat_elements[2];
static D3D12DDI_HELEMENTLAYOUT istat_layout;
static D3D12DDI_HSHADER istat_vs;
static D3D12DDI_HPIPELINESTATE istat_pso[3];
static D3D12DDI_HROOTSIGNATURE istat_rsig;
static D3D12DDI_HROOTSIGNATURE istat_rsig_cbv;

static D3D12DDI_HROOTSIGNATURE
istat_rsig_handle(unsigned char *mem)
{
   D3D12DDI_HROOTSIGNATURE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   return h;
}

/* 四个根参数的图形根签名。rp1_is_cbv 为真时参数 1 是一个根 CBV（类型不符的用例
 * 用它：签名要 32 位常量），否则是 4 个根常量（R1）。 */
static void
istat_create_root_signature(unsigned char *mem, bool rp1_is_cbv)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[4];
   D3D12DDI_DESCRIPTOR_RANGE_0013 range;
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;

   memset(&range, 0, sizeof(range));
   range.RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   range.NumDescriptors = 1;
   range.BaseShaderRegister = 0;
   range.RegisterSpace = 0;
   range.Flags = D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_NONE;
   range.OffsetInDescriptorsFromTableStart = 0;

   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[0].DescriptorTable.NumDescriptorRanges = 1;
   params[0].DescriptorTable.pDescriptorRanges = &range;
   if (rp1_is_cbv)
      rsig_descriptor(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_CBV);
   else
      rsig_constants(&params[1], 4);
   rsig_descriptor(&params[2], D3D12DDI_ROOT_PARAMETER_TYPE_CBV);
   rsig_descriptor(&params[3], D3D12DDI_ROOT_PARAMETER_TYPE_UAV);

   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 4;
   desc.pRootParameters = params;
   desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &desc;
   args.NodeMask = 1;
   memset(mem, 0, sizeof(istat_rsig_mem));
   CHECK(d3d12_root_signature_create(exec_make_device(), &args,
                                     istat_rsig_handle(mem)) == S_OK);
}

/* 三个输入寄存器的顶点着色器：寄存器 0 与 1 的掩码按元素表，寄存器 2 没有元素。 */
static void
istat_create_vertex_shader(void)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   const struct d3d12_dxil_corpus_entry *entry =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION];
   SIZE_T size;
   unsigned i;

   memset(istat_vs_in, 0, sizeof(istat_vs_in));
   istat_vs_in[0].Mask = 0x7;
   istat_vs_in[1].Register = 1;
   istat_vs_in[1].Mask = 0x3;
   istat_vs_in[2].Register = 2;
   istat_vs_in[2].Mask = 0xf;
   for (i = 0; i < N_ELEMENTS(istat_vs_in); i++) {
      istat_vs_in[i].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
      istat_vs_in[i].MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   }
   memset(istat_vs_out, 0, sizeof(istat_vs_out));
   istat_vs_out[0].SystemValue = (D3D10_SB_NAME)1; /* SV_Position */
   istat_vs_out[0].Mask = 0xf;
   istat_vs_out[0].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   istat_vs_out[0].MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;

   memset(&sig, 0, sizeof(sig));
   sig.pInputSignature = istat_vs_in;
   sig.NumInputSignatureEntries = N_ELEMENTS(istat_vs_in);
   sig.pOutputSignature = istat_vs_out;
   sig.NumOutputSignatureEntries = N_ELEMENTS(istat_vs_out);
   memset(&args, 0, sizeof(args));
   args.hRootSignature = istat_rsig;
   args.pShaderCode = (const UINT *)entry->code;
   args.IOSignatures.Standard = &sig;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   memcpy(args.ShaderCodeHash.Hash, board_hash, sizeof(board_hash));
   size = d3d12_shader_calc_private_size(exec_make_device(), &args);
   CHECK(size > 0 && size <= sizeof(istat_vs_mem));
   memset(istat_vs_mem, 0, sizeof(istat_vs_mem));
   memset(&istat_vs, 0, sizeof(istat_vs));
   istat_vs.pDrvPrivate = istat_vs_mem;
   d3d12_shader_create_vertex(exec_make_device(), &args, istat_vs);
}

/* 两个元素的输入布局：槽 0 的寄存器 0 与槽 2 的寄存器 1，都是 R32G32B32_FLOAT
 * （格式号 6，与开发板实测的元素表同一取值）；取零格式是 R32G32B32A32_SFLOAT
 * （VkFormat 109，与绘制单测的同一元素相同）。 */
static void
istat_create_element_layout(void)
{
   D3D12DDIARG_CREATEELEMENTLAYOUT_0010 args;

   memset(istat_elements, 0, sizeof(istat_elements));
   istat_elements[0].InputSlot = 0;
   istat_elements[0].AlignedByteOffset = 0;
   istat_elements[0].Format = DXGI_FORMAT_R32G32B32_FLOAT;
   istat_elements[0].InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   istat_elements[0].InputRegister = 0;
   istat_elements[1].InputSlot = 2;
   istat_elements[1].AlignedByteOffset = 0;
   istat_elements[1].Format = DXGI_FORMAT_R32G32B32_FLOAT;
   istat_elements[1].InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   istat_elements[1].InputRegister = 1;

   memset(&args, 0, sizeof(args));
   args.pVertexElements = istat_elements;
   args.NumElements = N_ELEMENTS(istat_elements);
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   memset(istat_layout_mem, 0, sizeof(istat_layout_mem));
   memset(&istat_layout, 0, sizeof(istat_layout));
   istat_layout.pDrvPrivate = istat_layout_mem;
   CHECK(d3d12_element_layout_calc_private_size(exec_make_device(), &args) > 0);
   d3d12_element_layout_create(exec_make_device(), &args, istat_layout);
}

/* 一个图形管线状态：与 R1 同摘要的根签名、上面那份顶点输入、三角形拓扑。
 * strip_cut 是两个用例的差别：0xFFFF 与 0xFFFFFFFF 各算出一遍的图元重启。
 * vi_count 非 0 时带视图实例化（位置取 vi）。 */
static void
istat_create_pipeline_vi(unsigned index, unsigned strip_cut,
                         const D3D12DDI_VIEW_INSTANCE_LOCATION *vi,
                         unsigned vi_count)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   SIZE_T size = d3d12_pipeline_gfx_private_size();

   CHECK(index < N_ELEMENTS(istat_pso));
   CHECK(size > 0 && size <= sizeof(istat_pso_mem[index]));
   memset(&args, 0, sizeof(args));
   args.hVertexShader = istat_vs;
   args.hRootSignature = istat_rsig;
   args.hBlendState = exec_gfx_blend;
   args.SampleMask = 0xffffffff;
   args.hRasterizerState = exec_gfx_raster;
   args.hDepthStencilState = exec_gfx_ds;
   args.hElementLayout = istat_layout;
   args.IBStripCutValue = (D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE)strip_cut;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 0;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.ViewInstancingDesc.ViewInstanceCount = vi_count;
   args.ViewInstancingDesc.pViewInstanceLocations = vi;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   memset(istat_pso_mem[index], 0, sizeof(istat_pso_mem[index]));
   memset(&istat_pso[index], 0, sizeof(istat_pso[index]));
   istat_pso[index].pDrvPrivate = istat_pso_mem[index];
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(exec_make_device(), &args, istat_pso[index],
                               hRtPso) == S_OK);
}

static void
istat_create_pipeline(unsigned index, unsigned strip_cut)
{
   istat_create_pipeline_vi(index, strip_cut, NULL, 0);
}

static void
istat_create_objects(void)
{
   /* 第 3 份：两个视图同在层 0（同一层号用两次），逐视图展开。 */
   static const D3D12DDI_VIEW_INSTANCE_LOCATION same_layer[2] = {
      { 0, 0 }, { 1, 0 }
   };

   istat_create_root_signature(istat_rsig_mem, false);
   istat_create_root_signature(istat_rsig_cbv_mem, true);
   istat_rsig = istat_rsig_handle(istat_rsig_mem);
   istat_rsig_cbv = istat_rsig_handle(istat_rsig_cbv_mem);
   istat_create_vertex_shader();
   istat_create_element_layout();
   istat_create_pipeline(0, D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF);
   istat_create_pipeline(1, D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFFFFFF);
   istat_create_pipeline_vi(2, D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF,
                            same_layer, 2);
}

static void
istat_destroy_objects(void)
{
   d3d12_pipeline_destroy(exec_make_device(), istat_pso[2]);
   d3d12_pipeline_destroy(exec_make_device(), istat_pso[1]);
   d3d12_pipeline_destroy(exec_make_device(), istat_pso[0]);
   d3d12_element_layout_destroy(exec_make_device(), istat_layout);
   d3d12_shader_destroy(exec_make_device(), istat_vs);
   d3d12_root_signature_destroy(exec_make_device(), istat_rsig_cbv);
   d3d12_root_signature_destroy(exec_make_device(), istat_rsig);
}

/* 五块参数缓冲：S1 的两块（Width 128 收下、127 拒绝）、S2 的一块（32）、S3 的两块
 * （232 收下、231 拒绝），以及 S4 的两块（60 收下、59 拒绝）。 */
static uint64_t istat_heap_mem[7][64];
static uint64_t istat_res_mem[7][96];
static const UINT64 istat_buffer_widths[7] = { 128, 127, 32, 232, 231, 60, 59 };

static D3D12DDI_HRESOURCE
istat_resource(unsigned index)
{
   return resource_handle(istat_res_mem[index]);
}

/* 按一份简写的参数表、步长与根签名建签名：建出的对象按调用方给的内存持有。 */
static D3D12DDI_HCOMMANDSIGNATURE
istat_signature(uint64_t *mem, const struct sig_arg *row, UINT count, UINT stride,
                D3D12DDI_HROOTSIGNATURE hRsig)
{
   D3D12DDI_INDIRECT_ARGUMENT_DESC desc[8];
   D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args;

   fill_args(desc, row, count);
   args = make_args_n(desc, count, stride);
   args.hRootSignature = hRsig;
   memset(mem, 0, 48 * sizeof(uint64_t));
   CHECK(core_table.pfnCreateCommandSignature(exec_make_device(), &args,
                                              exec_signature_handle(mem)) ==
         S_OK);
   return exec_signature_handle(mem);
}

/* 列表上的绘制状态：管线状态、R1、三角形带拓扑，可选绑一个索引缓冲（16 位）。 */
static void
istat_set_draw_state(D3D12DDI_HPIPELINESTATE hPso,
                     D3D12DDI_PRIMITIVE_TOPOLOGY topology, bool index_buffer)
{
   D3D12DDI_INDEX_BUFFER_VIEW view;

   cl_table.pfnSetPipelineState(list_handle(), hPso);
   cl_table.pfnSetGraphicsRootSignature(list_handle(), istat_rsig);
   cl_table.pfnIaSetTopology(list_handle(), topology);
   memset(&view, 0, sizeof(view));
   if (index_buffer) {
      view.BufferLocation =
         d3d12_resource_address((const struct d3d12_resource *)arg_res_mem);
      view.SizeInBytes = 16;
      view.Format = DXGI_FORMAT_R16_UINT;
   }
   cl_table.pfnIASetIndexBuffer(list_handle(), index_buffer ? &view : NULL);
}

/* 一项补丁表：种类、源偏移与目的。 */
static void
check_istat_op(const struct d3d12_fake_backend_istat_record *rec, unsigned index,
               uint32_t kind, uint32_t src_offset, uint32_t dst)
{
   CHECK(index < rec->op_count);
   if (index >= rec->op_count)
      return;
   CHECK(rec->ops[index].kind == kind);
   CHECK(rec->ops[index].src_offset == src_offset);
   CHECK(rec->ops[index].dst == dst);
   CHECK(rec->ops[index].reserved == 0);
}

/* ---- 用例：改列表状态的图形签名的执行 -------------------------------------- */

/* S1 在 R1 上：补丁表四项（根常量的两个字与根 UAV 的两个半）、动作偏移 16；步长
 * 48、Max 3 时区间 128 字节，Width 128 收下、127 写原因不录。S2 的根 CBV 与递增
 * 常量。S3 的索引缓冲、槽 2 的顶点缓冲与一个根常量；列表没有绑定索引缓冲时照样
 * 录；两个管线状态各给一遍图元重启的开关。执行之后再来一次普通带索引绘制：顶点
 * 缓冲、索引缓冲与拓扑重新绑，推常量重新推送（第 9 条）。 */
static void
case_exec_state_draw(void)
{
   static const struct sig_arg s1_row[] = {
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT, 1, 1, 2 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW, 3, 0, 0 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 0, 0, 0 },
   };
   static const struct sig_arg s2_row[] = {
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW, 2, 0, 0 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT, 1, 3, 0 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED, 0, 0, 0 },
   };
   static const struct sig_arg s3_row[] = {
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW, 0, 0, 0 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW, 2, 0, 0 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT, 1, 0, 1 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED, 0, 0, 0 },
   };
   uint64_t s1_mem[48];
   uint64_t s2_mem[48];
   uint64_t s3_mem[48];
   D3D12DDI_HCOMMANDSIGNATURE hS1;
   D3D12DDI_HCOMMANDSIGNATURE hS2;
   D3D12DDI_HCOMMANDSIGNATURE hS3;
   const struct d3d12_fake_backend_draw_call *rec;
   void *buffer0;
   void *buffer3;
   uint64_t base0;
   uint64_t base3;

   d3d12_fake_backend_reset();
   hS1 = istat_signature(s1_mem, s1_row, N_ELEMENTS(s1_row), 48, istat_rsig);
   hS2 = istat_signature(s2_mem, s2_row, N_ELEMENTS(s2_row), 28, istat_rsig);
   hS3 = istat_signature(s3_mem, s3_row, N_ELEMENTS(s3_row), 56, istat_rsig);

   buffer0 = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)istat_res_mem[0], &base0);
   buffer3 = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)istat_res_mem[3], &base3);
   CHECK(buffer0 != NULL && buffer3 != NULL);

   begin_recording();
   istat_set_draw_state(istat_pso[0],
                        D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, true);

   /* S1（calc 第二节）：根常量第 1、2 个字写进推常量 5、6，根 UAV 的低、高半写进
    * 2、3；步长 48、Max 3、Width 128 的区间是 2 × 48 + 32 = 128 字节。 */
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hS1, 3,
                              placement(istat_resource(0), 0),
                              placement(resource_none(), 0));
   CHECK(draw_count_since("draw:draw_indirect_state") == 1);
   rec = draw_nth_since("draw:draw_indirect_state", 0);
   CHECK(rec != NULL && !rec->istat_indexed);
   CHECK(rec != NULL && rec->istat_buffer == buffer0 &&
         rec->istat_offset == base0);
   CHECK(rec != NULL && rec->istat_stride == 48 &&
         rec->istat_action_offset == 16 && rec->istat_max_count == 3);
   CHECK(rec != NULL && rec->istat_count_buffer == NULL);
   CHECK(rec != NULL && rec->istat.op_count == 4);
   if (rec != NULL) {
      check_istat_op(&rec->istat, 0, D3D12_ISTAT_PUSH32, 0, 5);
      check_istat_op(&rec->istat, 1, D3D12_ISTAT_PUSH32, 4, 6);
      check_istat_op(&rec->istat, 2, D3D12_ISTAT_PUSH32, 8, 2);
      check_istat_op(&rec->istat, 3, D3D12_ISTAT_PUSH32, 12, 3);
      /* 空视图取设备级全零顶点缓冲；没有顶点缓冲项时不填取零格式。图元重启按
       * 管线状态的 0xFFFF 与三角形带算出 16 位那一遍。 */
      CHECK(rec->istat.zero_vb == d3d12_fake_backend_zero_vertex_buffer());
      CHECK(rec->istat.zero_vb_size == D3D12_ZERO_VERTEX_BUFFER_SIZE);
      CHECK(rec->istat.restart16 && !rec->istat.restart32);
      CHECK(rec->istat.zero_formats[0] == 0 && rec->istat.zero_formats[1] == 0);
   }
   CHECK(list_error_count() == 0);

   /* 同一组取值换成 Width 127：区间越过宽度，写原因、不录。 */
   d3d12_fake_backend_reset();
   sink_reset();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hS1, 3,
                              placement(istat_resource(1), 0),
                              placement(resource_none(), 0));
   CHECK(sink_contains("ArgumentBuffer offset=0 plus 128 bytes ends at 128, "
                       "beyond the resource Width=127"));
   CHECK(draw_count_since("draw:draw_indirect_state") == 0);

   /* S2（calc 第二节）：根 CBV 的低、高半写进 0、1，递增常量写进 4 + 3 = 7；
    * 动作参数是带索引绘制，偏移 8、步长 28。 */
   d3d12_fake_backend_reset();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hS2, 1,
                              placement(istat_resource(2), 0),
                              placement(resource_none(), 0));
   CHECK(draw_count_since("draw:draw_indirect_state") == 1);
   rec = draw_nth_since("draw:draw_indirect_state", 0);
   CHECK(rec != NULL && rec->istat_indexed);
   CHECK(rec != NULL && rec->istat_stride == 28 &&
         rec->istat_action_offset == 8 && rec->istat_max_count == 1);
   CHECK(rec != NULL && rec->istat.op_count == 3);
   if (rec != NULL) {
      check_istat_op(&rec->istat, 0, D3D12_ISTAT_PUSH32, 0, 0);
      check_istat_op(&rec->istat, 1, D3D12_ISTAT_PUSH32, 4, 1);
      check_istat_op(&rec->istat, 2, D3D12_ISTAT_INCR, 8, 7);
   }

   /* S3（calc 第二节）：索引缓冲一项、槽 2 的顶点缓冲一项、根常量写进 4；步长
    * 56、Max 4、偏移 8 的区间是 8 + 3 × 56 + 56 = 232 字节。顶点缓冲项带上槽 2 的
    * 取零格式（位置号 1 的元素是 R32G32B32A32_SFLOAT）。 */
   d3d12_fake_backend_reset();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hS3, 4,
                              placement(istat_resource(3), 8),
                              placement(resource_none(), 0));
   CHECK(draw_count_since("draw:draw_indirect_state") == 1);
   rec = draw_nth_since("draw:draw_indirect_state", 0);
   CHECK(rec != NULL && rec->istat_indexed);
   CHECK(rec != NULL && rec->istat_buffer == buffer3 &&
         rec->istat_offset == base3 + 8);
   CHECK(rec != NULL && rec->istat_stride == 56 &&
         rec->istat_action_offset == 36 && rec->istat_max_count == 4);
   CHECK(rec != NULL && rec->istat.op_count == 3);
   if (rec != NULL) {
      check_istat_op(&rec->istat, 0, D3D12_ISTAT_IB, 0, 0);
      check_istat_op(&rec->istat, 1, D3D12_ISTAT_VB, 16, 2);
      check_istat_op(&rec->istat, 2, D3D12_ISTAT_PUSH32, 32, 4);
      CHECK(rec->istat.zero_formats[1] == 109);
      CHECK(rec->istat.zero_formats[0] == 0);
   }

   /* 执行之后再来一次普通带索引绘制：三个脏位置过，顶点缓冲（槽 0、槽 2 与零绑定
    * 槽 1）、索引缓冲与拓扑重新绑，推常量重新推送。 */
   d3d12_fake_backend_reset();
   mark_now();
   mark_draw_now();
   cl_table.pfnDrawIndexedInstanced(list_handle(), 3, 1, 0, 0, 0);
   CHECK(draw_count_since("draw:draw_indexed") == 1);
   CHECK(draw_count_since("draw:bind_vertex_buffers") == 3);
   CHECK(draw_count_since("draw:bind_index_buffer") == 1);
   CHECK(draw_count_since("draw:set_topology") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);

   /* 列表上没有绑定索引缓冲：签名带索引缓冲参数，带索引绘制照样录。 */
   cl_table.pfnIASetIndexBuffer(list_handle(), NULL);
   d3d12_fake_backend_reset();
   sink_reset();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hS3, 4,
                              placement(istat_resource(3), 8),
                              placement(resource_none(), 0));
   CHECK(!sink_contains("no index buffer is set"));
   CHECK(draw_count_since("draw:draw_indirect_state") == 1);

   /* 换成 0xFFFFFFFF 的管线状态：32 位那一遍的图元重启打开。 */
   cl_table.pfnSetPipelineState(list_handle(), istat_pso[1]);
   d3d12_fake_backend_reset();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hS3, 4,
                              placement(istat_resource(3), 8),
                              placement(resource_none(), 0));
   CHECK(draw_count_since("draw:draw_indirect_state") == 1);
   rec = draw_nth_since("draw:draw_indirect_state", 0);
   CHECK(rec != NULL && !rec->istat.restart16 && rec->istat.restart32);

   /* 同一组取值换成 Width 231：区间越过宽度，写原因、不录。 */
   d3d12_fake_backend_reset();
   sink_reset();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hS3, 4,
                              placement(istat_resource(4), 8),
                              placement(resource_none(), 0));
   CHECK(sink_contains("ArgumentBuffer offset=8 plus 224 bytes ends at 232, "
                       "beyond the resource Width=231"));
   CHECK(draw_count_since("draw:draw_indirect_state") == 0);

   CHECK(list_error_count() == 0);
   end_recording();

   core_table.pfnDestroyCommandSignature(exec_make_device(), hS3);
   core_table.pfnDestroyCommandSignature(exec_make_device(), hS2);
   core_table.pfnDestroyCommandSignature(exec_make_device(), hS1);
}

/* ---- 用例：改列表状态的图形签名的补丁表过滤与拒绝 -------------------------- */

/* 签名改的槽不在顶点输入里（槽 3）、或是零绑定（槽 1）：补丁表里没有它，只剩槽 2
 * 的那一项。列表没有图形根签名、根参数的类型与签名不符：写原因、不录。 */
static void
case_exec_state_filters(void)
{
   static const struct sig_arg vb_row[] = {
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW, 1, 0, 0 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW, 3, 0, 0 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW, 2, 0, 0 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 0, 0, 0 },
   };
   static const struct sig_arg constant_row[] = {
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT, 1, 0, 1 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 0, 0, 0 },
   };
   uint64_t vb_mem[48];
   uint64_t constant_mem[48];
   D3D12DDI_HCOMMANDSIGNATURE hVb;
   D3D12DDI_HCOMMANDSIGNATURE hConstant;
   const struct d3d12_fake_backend_draw_call *rec;
   int draws_before;

   d3d12_fake_backend_reset();
   hVb = istat_signature(vb_mem, vb_row, N_ELEMENTS(vb_row), 64, istat_rsig);
   hConstant = istat_signature(constant_mem, constant_row,
                               N_ELEMENTS(constant_row), 32, istat_rsig);

   begin_recording();
   istat_set_draw_state(istat_pso[0], D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
                        false);

   /* 槽 1（零绑定）与槽 3（没有元素）不进表；槽 2 的那一项源偏移 32。 */
   sink_reset();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hVb, 1,
                              placement(istat_resource(0), 0),
                              placement(resource_none(), 0));
   CHECK(draw_count_since("draw:draw_indirect_state") == 1);
   rec = draw_nth_since("draw:draw_indirect_state", 0);
   CHECK(rec != NULL && rec->istat.op_count == 1);
   if (rec != NULL) {
      check_istat_op(&rec->istat, 0, D3D12_ISTAT_VB, 32, 2);
      CHECK(rec->istat.zero_formats[1] == 109);
   }

   /* 被签名改写的槽 2 不走取零格式替换：属性格式替换的掩码只有未绑定槽 0 的
    * 属性位置号 0，位置号 1 不在其中（改写的槽由 PanVK 一侧按每条命令的视图改写
    * 格式与偏移，绘制前准备的覆盖参数把它按"已绑定"处理）。 */
   rec = draw_nth_since("draw:set_vertex_attribute_formats", 0);
   CHECK(rec != NULL && rec->vaf_location_mask == 0x1);
   CHECK(rec != NULL && rec->vaf_formats[0] == 109 && rec->vaf_offsets[0] == 0);

   /* 列表的根参数 1 是根 CBV，签名要 32 位常量：写原因、不录。 */
   cl_table.pfnSetGraphicsRootSignature(list_handle(), istat_rsig_cbv);
   d3d12_fake_backend_reset();
   sink_reset();
   mark_draw_now();
   draws_before = draw_count_since("draw:draw_indirect_state");
   cl_table.pfnExecuteIndirect(list_handle(), hConstant, 1,
                              placement(istat_resource(2), 0),
                              placement(resource_none(), 0));
   CHECK(sink_contains("changes graphics root parameter 1 as 32BIT_CONSTANTS, "
                       "the list's graphics root signature"));
   CHECK(sink_contains("has CBV"));
   CHECK(draw_count_since("draw:draw_indirect_state") == draws_before);

   /* 列表没有图形根签名：写原因、不录。 */
   close_list();
   reset_list();
   cl_table.pfnSetPipelineState(list_handle(), istat_pso[0]);
   cl_table.pfnIaSetTopology(list_handle(), D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   d3d12_fake_backend_reset();
   sink_reset();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hConstant, 1,
                              placement(istat_resource(2), 0),
                              placement(resource_none(), 0));
   CHECK(sink_contains("the list has no graphics root signature"));
   CHECK(draw_count_since("draw:draw_indirect_state") == 0);
   CHECK(list_error_count() == 0);

   end_recording();
   core_table.pfnDestroyCommandSignature(exec_make_device(), hConstant);
   core_table.pfnDestroyCommandSignature(exec_make_device(), hVb);
}

/* ---- 用例：改列表状态的计算签名的执行 -------------------------------------- */

/* 计算根签名 R2（calc 第二节）：[UAV(rp0), CONSTANT(rp1, 2)]，推常量共 4 个双字：
 * UAV 在 0、根常量在 2。它与一份同摘要的计算管线状态配成一对，计算准备的四项核对
 * 才通过。着色器用语料里那份计算的码流：假后端不编译它，根签名只要求列表与管线
 * 状态相符。 */
static _Alignas(8) unsigned char istat_cs_rsig_mem[4096];
static _Alignas(8) unsigned char istat_cs_shader_mem[4096];
static _Alignas(8) unsigned char istat_cs_pso_mem[256];
static D3D12DDI_HROOTSIGNATURE istat_cs_rsig;
static D3D12DDI_HPIPELINESTATE istat_cs_pso;

static void
istat_create_dispatch_objects(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 rs_args;
   D3D12DDIARG_CREATE_SHADER_0026 shader_args;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HSHADER hShader;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   const struct d3d12_dxil_corpus_entry *entry =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS];

   memset(params, 0, sizeof(params));
   rsig_descriptor(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV);
   rsig_constants(&params[1], 2);
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 2;
   desc.pRootParameters = params;
   desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&rs_args, 0, sizeof(rs_args));
   rs_args.Version = D3D12_RSIG_VERSION_1_2;
   rs_args.pRootSignature_1_2 = &desc;
   rs_args.NodeMask = 1;
   memset(istat_cs_rsig_mem, 0, sizeof(istat_cs_rsig_mem));
   istat_cs_rsig = istat_rsig_handle(istat_cs_rsig_mem);
   CHECK(d3d12_root_signature_create(exec_make_device(), &rs_args,
                                     istat_cs_rsig) == S_OK);

   memset(&sig, 0, sizeof(sig));
   memset(&shader_args, 0, sizeof(shader_args));
   shader_args.hRootSignature = istat_cs_rsig;
   shader_args.pShaderCode = (const UINT *)entry->code;
   shader_args.IOSignatures.Standard = &sig;
   shader_args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   memcpy(shader_args.ShaderCodeHash.Hash, board_hash, sizeof(board_hash));
   memset(istat_cs_shader_mem, 0, sizeof(istat_cs_shader_mem));
   memset(&hShader, 0, sizeof(hShader));
   hShader.pDrvPrivate = istat_cs_shader_mem;
   d3d12_shader_create_compute(exec_make_device(), &shader_args, hShader);

   memset(&args, 0, sizeof(args));
   args.hComputeShader = hShader;
   args.hRootSignature = istat_cs_rsig;
   args.SampleMask = 0xffffffff; /* 开发板实测 */
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1; /* 开发板实测 */
   args.NodeMask = 0x1;       /* 开发板实测 */
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   memset(istat_cs_pso_mem, 0, sizeof(istat_cs_pso_mem));
   memset(&istat_cs_pso, 0, sizeof(istat_cs_pso));
   istat_cs_pso.pDrvPrivate = istat_cs_pso_mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(exec_make_device(), &args, istat_cs_pso,
                               hRtPso) == S_OK);
}

static void
istat_destroy_dispatch_objects(void)
{
   D3D12DDI_HSHADER hShader;

   d3d12_pipeline_destroy(exec_make_device(), istat_cs_pso);
   memset(&hShader, 0, sizeof(hShader));
   hShader.pDrvPrivate = istat_cs_shader_mem;
   d3d12_shader_destroy(exec_make_device(), hShader);
   d3d12_root_signature_destroy(exec_make_device(), istat_cs_rsig);
}

/* 列表上设 R2 的计算管线状态与根签名，再设 rp1 的两个根常量。 */
static void
istat_set_dispatch_state(void)
{
   const UINT constants[2] = { 31, 32 };

   cl_table.pfnSetPipelineState(list_handle(), istat_cs_pso);
   cl_table.pfnSetComputeRootSignature(list_handle(), istat_cs_rsig);
   cl_table.pfnSetComputeRoot32BitConstants(list_handle(), 1, 2, constants, 0);
}

/* S4（calc 第二、八节）：根 UAV 的低、高半写进推常量 0、1，根常量的两个字写进 2、
 * 3；动作偏移 16、步长 28、Max 2、偏移 4 时区间 56 字节、止于 60，Width 60 收下、
 * 59 写原因。带计数缓冲时内部着色器按计数把派发参数改写进临时缓冲（起点是命令
 * 起点加动作偏移），展开的派发参数从临时缓冲按 12 字节读，补丁表的状态值仍从参数
 * 缓冲按 28 字节读。执行之后计算绑定点的推常量置脏，下一次派发重新上传。 */
static void
case_exec_state_dispatch(void)
{
   static const struct sig_arg s4_row[] = {
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW, 0, 0, 0 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT, 1, 0, 2 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH, 0, 0, 0 },
   };
   uint64_t s4_mem[48];
   D3D12DDI_HCOMMANDSIGNATURE hS4;
   const struct d3d12_fake_backend_cmd_call *rec;
   const struct d3d12_root_state *root_state;
   void *buffer;
   uint64_t base;
   uint64_t arg_address;

   d3d12_fake_backend_reset();
   hS4 = istat_signature(s4_mem, s4_row, N_ELEMENTS(s4_row), 28, istat_cs_rsig);

   buffer = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)istat_res_mem[5], &base);
   CHECK(buffer != NULL);
   arg_address =
      d3d12_resource_address((const struct d3d12_resource *)istat_res_mem[5]);

   begin_recording();
   istat_set_dispatch_state();

   /* 没有计数缓冲：派发参数取参数缓冲里每条命令的动作参数（偏移 4 加 16），状态
    * 值取命令起点（偏移 4）。 */
   mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hS4, 2,
                               placement(istat_resource(5), 4),
                               placement(resource_none(), 0));
   CHECK(cmd_count_since("cmd:dispatch_indirect_state") == 1);
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 0);
   rec = cmd_nth_since("cmd:dispatch_indirect_state", 0);
   CHECK(rec != NULL && rec->istat_args_buffer == buffer);
   CHECK(rec != NULL && rec->istat_args_offset == base + 4 + 16 &&
         rec->istat_args_stride == 28);
   CHECK(rec != NULL && rec->istat_buffer == buffer &&
         rec->istat_offset == base + 4 && rec->istat_stride == 28);
   CHECK(rec != NULL && rec->istat_max_count == 2);
   CHECK(rec != NULL && rec->istat.op_count == 4);
   if (rec != NULL) {
      check_istat_op(&rec->istat, 0, D3D12_ISTAT_PUSH32, 0, 0);
      check_istat_op(&rec->istat, 1, D3D12_ISTAT_PUSH32, 4, 1);
      check_istat_op(&rec->istat, 2, D3D12_ISTAT_PUSH32, 8, 2);
      check_istat_op(&rec->istat, 3, D3D12_ISTAT_PUSH32, 12, 3);
      /* 计算签名没有顶点与索引缓冲项：空视图与图元重启的参数不填。 */
      CHECK(rec->istat.zero_vb == NULL && rec->istat.zero_vb_size == 0);
      CHECK(!rec->istat.restart16 && !rec->istat.restart32);
   }
   CHECK(list_error_count() == 0);

   /* 之后计算绑定点的推常量置脏：下一次派发重新上传一次推常量。 */
   root_state = d3d12_cmd_list_root_state(
      (const struct d3d12_cmd_list *)list_mem);
   CHECK(root_state != NULL &&
         (root_state->dirty & D3D12_ROOT_DIRTY_PUSH) != 0);
   mark_now();
   cl_table.pfnDispatch(list_handle(), 1, 1, 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);

   /* 同一组取值换成 Width 59：56 字节从偏移 4 起止于 60，越过宽度，写原因、不录。 */
   d3d12_fake_backend_reset();
   sink_reset();
   mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hS4, 2,
                               placement(istat_resource(6), 4),
                               placement(resource_none(), 0));
   CHECK(sink_contains("ArgumentBuffer offset=4 plus 56 bytes ends at 60, "
                       "beyond the resource Width=59"));
   CHECK(cmd_count_since("cmd:dispatch_indirect_state") == 0);

   /* 带计数缓冲：内部着色器改写一次、一条屏障，展开的派发参数从临时缓冲按 12 字节
    * 读，状态值仍从参数缓冲按 28 字节读。详细开关打开时核内部着色器读的参数起点
    * （缓冲地址加偏移 4 加动作偏移 16）。 */
   {
      char saved_verbose[16];
      DWORD saved_n = GetEnvironmentVariableA("RK_D3D12_VERBOSE", saved_verbose,
                                              sizeof(saved_verbose));
      int had_verbose = saved_n > 0 && saved_n < sizeof(saved_verbose);
      char expected[160];

      CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1") != 0);
      d3d12_log_reset_for_test();
      sink_reset();
      mark_now();
      cl_table.pfnExecuteIndirect(
         list_handle(), hS4, 2, placement(istat_resource(5), 4),
         placement(resource_handle(count_res_mem), 0));
      CHECK(cmd_count_since("cmd:dispatch") == 1);
      CHECK(cmd_count_since("cmd:barrier") == 1);
      CHECK(cmd_count_since("cmd:dispatch_indirect_state") == 1);
      rec = cmd_nth_since("cmd:dispatch_indirect_state", 0);
      /* 假后端给所有缓冲同一个句柄，两个来源的差别只能按偏移与步长核：派发参数取
       * 临时缓冲（块内第一个分配，偏移 0；步长 12），状态值取参数缓冲（起点
       * base + 4，步长 28）。 */
      CHECK(rec != NULL && rec->istat_args_offset == 0 &&
            rec->istat_args_stride == 12);
      CHECK(rec != NULL && rec->istat_buffer == buffer &&
            rec->istat_offset == base + 4 && rec->istat_stride == 28 &&
            rec->istat_max_count == 2);
      CHECK(rec != NULL && rec->istat.op_count == 4);
      CHECK(d3d12_cmd_pool_scratch_block_count(list_pool()) == 1);
      CHECK(d3d12_cmd_pool_scratch_bytes(list_pool()) == 2 * 12);
      snprintf(expected, sizeof(expected),
               "the count rewrite reads the dispatch arguments of 2 command(s) "
               "at 0x%016llx",
               (unsigned long long)(arg_address + 4 + 16));
      CHECK(sink_contains(expected));
      CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE",
                                    had_verbose ? saved_verbose : NULL) != 0);
      d3d12_log_reset_for_test();
   }

   /* 列表没有计算根签名：计算准备写原因、不录派发。 */
   close_list();
   reset_list();
   cl_table.pfnSetPipelineState(list_handle(), istat_cs_pso);
   d3d12_fake_backend_reset();
   sink_reset();
   mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hS4, 2,
                               placement(istat_resource(5), 4),
                               placement(resource_none(), 0));
   CHECK(sink_contains("no root signature is set"));
   CHECK(cmd_count_since("cmd:dispatch_indirect_state") == 0);
   CHECK(list_error_count() == 0);

   end_recording();
   core_table.pfnDestroyCommandSignature(exec_make_device(), hS4);
}

/* ---- 用例 17：图形签名的间接执行与区间 ------------------------------------ */

/* 七个宽度各异的参数缓冲：区间按 (MaxCommandCount - 1) × 步长 + 一条命令的字节数
 * 核对，边界两侧各一个。 */
static uint64_t draw_heap_mem[7][64];
static uint64_t draw_res_mem[7][96];
static const UINT64 draw_buffer_widths[7] = { 100, 99, 76, 75, 16, 28, 27 };

static D3D12DDI_HRESOURCE
draw_resource(unsigned index)
{
   return resource_handle(draw_res_mem[index]);
}

static void *
draw_backend(unsigned index, uint64_t *out_base)
{
   return d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)draw_res_mem[index], out_base);
}

static void
case_exec_draw_signature(D3D12DDI_HROOTSIGNATURE hRsig,
                         D3D12DDI_HPIPELINESTATE hPso)
{
   uint64_t sig_mem[5][16];
   D3D12DDI_HCOMMANDSIGNATURE hSigIndexed;
   D3D12DDI_HCOMMANDSIGNATURE hSigDraw20;
   D3D12DDI_HCOMMANDSIGNATURE hSigDraw48;
   D3D12DDI_HCOMMANDSIGNATURE hSigDrawCount;
   D3D12DDI_HCOMMANDSIGNATURE hSigDispatch16;
   const struct d3d12_fake_backend_draw_call *rec;
   void *buffer0;
   void *buffer2;
   void *count_backend;
   uint64_t base0;
   uint64_t base2;
   uint64_t count_base;
   unsigned i;

   d3d12_fake_backend_reset();
   for (i = 0; i < N_ELEMENTS(draw_buffer_widths); i++)
      CHECK(create_buffer(draw_heap_mem[i], draw_res_mem[i],
                          draw_buffer_widths[i]) == S_OK);

   CHECK(exec_create_signature_type(
            sig_mem[0], 36, D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED) ==
         S_OK);
   CHECK(exec_create_signature_type(
            sig_mem[1], 20, D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW) == S_OK);
   CHECK(exec_create_signature_type(
            sig_mem[2], 48, D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW) == S_OK);
   CHECK(exec_create_signature_type(
            sig_mem[3], 20, D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW) == S_OK);
   CHECK(exec_create_signature_type(
            sig_mem[4], 16, D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH) == S_OK);
   hSigIndexed = exec_signature_handle(sig_mem[0]);
   hSigDraw20 = exec_signature_handle(sig_mem[1]);
   hSigDraw48 = exec_signature_handle(sig_mem[2]);
   hSigDrawCount = exec_signature_handle(sig_mem[3]);
   hSigDispatch16 = exec_signature_handle(sig_mem[4]);

   buffer0 = draw_backend(0, &base0);
   buffer2 = draw_backend(2, &base2);
   count_backend = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)count_res_mem, &count_base);
   CHECK(buffer0 != NULL && buffer2 != NULL && count_backend != NULL);

   begin_recording();
   set_gfx_draw_state();
   sink_reset();

   /* DRAW_INDEXED、Max=3、步长 36、偏移 8、Width=100：区间是
    * (3 - 1) × 36 + 20 = 92 字节，8 + 92 = 100 正好够，录一次间接绘制。 */
   mark_now();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSigIndexed, 3,
                               placement(draw_resource(0), 8),
                               placement(resource_none(), 0));
   CHECK(draw_count_since("draw:draw_indirect") == 1);
   rec = draw_nth_since("draw:draw_indirect", 0);
   CHECK(rec != NULL && rec->indirect_indexed);
   CHECK(rec != NULL && rec->indirect_max_count == 3 &&
         rec->indirect_stride == 36);
   CHECK(rec != NULL && rec->indirect_buffer == buffer0 &&
         rec->indirect_offset == base0 + 8);
   CHECK(rec != NULL && rec->indirect_count_buffer == NULL);

   /* 同一组取值换成 Width=99：区间越过宽度，写原因、不录。 */
   sink_reset();
   mark_now();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSigIndexed, 3,
                               placement(draw_resource(1), 8),
                               placement(resource_none(), 0));
   CHECK(sink_contains("ArgumentBuffer offset=8 plus 92 bytes ends at 100, "
                       "beyond the resource Width=99"));
   CHECK(draw_count_since("draw:draw_indirect") == 0);

   /* DRAW、Max=4、步长 20、Width=76：区间是 3 × 20 + 16 = 76 字节，正好够。 */
   mark_now();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSigDraw20, 4,
                               placement(draw_resource(2), 0),
                               placement(resource_none(), 0));
   CHECK(draw_count_since("draw:draw_indirect") == 1);
   rec = draw_nth_since("draw:draw_indirect", 0);
   CHECK(rec != NULL && !rec->indirect_indexed);
   CHECK(rec != NULL && rec->indirect_max_count == 4 &&
         rec->indirect_stride == 20);
   CHECK(rec != NULL && rec->indirect_buffer == buffer2 &&
         rec->indirect_offset == base2);

   /* Width=75：区间越过宽度，写原因、不录。 */
   sink_reset();
   mark_now();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSigDraw20, 4,
                               placement(draw_resource(3), 0),
                               placement(resource_none(), 0));
   CHECK(sink_contains("ArgumentBuffer offset=0 plus 76 bytes ends at 76, "
                       "beyond the resource Width=75"));
   CHECK(draw_count_since("draw:draw_indirect") == 0);

   /* DRAW、Max=1、步长 48、Width=16：一条命令只要 16 字节，步长不参与。 */
   mark_now();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSigDraw48, 1,
                               placement(draw_resource(4), 0),
                               placement(resource_none(), 0));
   CHECK(draw_count_since("draw:draw_indirect") == 1);
   rec = draw_nth_since("draw:draw_indirect", 0);
   CHECK(rec != NULL && rec->indirect_max_count == 1 &&
         rec->indirect_stride == 48);

   /* 带计数缓冲：计数缓冲与偏移原样交给后端；图形一支不派内部着色器、不结束
    * 通道。 */
   mark_now();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSigDrawCount, 2,
                               placement(draw_resource(0), 0),
                               placement(resource_handle(count_res_mem), 8));
   CHECK(draw_count_since("draw:draw_indirect") == 1);
   rec = draw_nth_since("draw:draw_indirect", 0);
   CHECK(rec != NULL && rec->indirect_count_buffer == count_backend &&
         rec->indirect_count_offset == count_base + 8);
   CHECK(rec != NULL && rec->indirect_max_count == 2 &&
         rec->indirect_stride == 20);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(draw_count_since("draw:end_rendering") == 0);

   /* 计数缓冲偏移 256 加 4 字节越过 Width 256。 */
   sink_reset();
   mark_now();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSigDrawCount, 2,
                               placement(draw_resource(0), 0),
                               placement(resource_handle(count_res_mem), 256));
   CHECK(sink_contains("CountBuffer offset=256 plus 4 bytes ends at 260, "
                       "beyond the resource Width=256"));
   CHECK(draw_count_since("draw:draw_indirect") == 0);

   /* 参数缓冲偏移 0xFFFFFFFFFFFFFFFC 加 36 字节回绕。 */
   sink_reset();
   mark_now();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(
      list_handle(), hSigDraw20, 2,
      placement(draw_resource(0), 0xFFFFFFFFFFFFFFFCull),
      placement(resource_none(), 0));
   CHECK(sink_contains("ArgumentBuffer offset=18446744073709551612 plus 36 "
                       "bytes overflows"));
   CHECK(draw_count_since("draw:draw_indirect") == 0);

   /* 带索引绘制没有索引缓冲：绘制前的核对拒绝，不录。 */
   cl_table.pfnIASetIndexBuffer(list_handle(), NULL);
   sink_reset();
   mark_now();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSigIndexed, 1,
                               placement(draw_resource(0), 0),
                               placement(resource_none(), 0));
   CHECK(sink_contains("the draw is indexed but no index buffer is set"));
   CHECK(draw_count_since("draw:draw_indirect") == 0);

   /* 派发签名同一公式：Max=2、步长 16、Width=28 时区间是 16 + 12 = 28 字节，
    * 展开两次；Width=27 时拒绝。 */
   set_compute_state(hRsig, hPso);
   mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSigDispatch16, 2,
                               placement(draw_resource(5), 0),
                               placement(resource_none(), 0));
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 2);

   sink_reset();
   mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSigDispatch16, 2,
                               placement(draw_resource(6), 0),
                               placement(resource_none(), 0));
   CHECK(sink_contains("ArgumentBuffer offset=0 plus 28 bytes ends at 28, "
                       "beyond the resource Width=27"));
   CHECK(cmd_count_since("cmd:dispatch_indirect") == 0);

   CHECK(list_error_count() == 0);
   end_recording();
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSigDispatch16);
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSigDrawCount);
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSigDraw48);
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSigDraw20);
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSigIndexed);
   for (i = 0; i < N_ELEMENTS(draw_buffer_widths); i++)
      destroy_buffer(draw_heap_mem[i], draw_res_mem[i]);
}
/* ---- 用例：未细分的补丁仍然间接绘制 ----------------------------------------- */

static _Alignas(8) unsigned char eg_patch_gs_mem[8192];
static _Alignas(8) unsigned char eg_patch_pso_mem[16384];

/* 管线状态的拓扑类型是补丁、没有外壳与域段（gfx_gs_patch3 以 3 控制点补丁为几何段
 * 输入，没有像素段与渲染目标）：PanVK 的间接绘制由 GPU 上的 setup 内核按每个补丁的
 * 控制点数算图元数。DRAW 与 DRAW_INDEXED 两种签名都仍然录一次间接绘制，不写跳过的
 * 原因，不进出错态；同一列表换回三角形管线状态后同样仍然录。 */
static void
case_exec_untessellated_patch(void)
{
   D3D12DDIARG_CREATE_SHADER_0026 sargs;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 pos;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HSHADER hGs;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   D3D12DDI_HCOMMANDSIGNATURE hDraw, hIndexed;
   struct d3d12_pipeline_gfx_info info;
   uint64_t draw_mem[16], indexed_mem[16];
   const struct d3d12_dxil_corpus_entry *entry =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_PATCH3];
   /* 出错态的记录跨用例累计，只核本用例新增的 */
   const int errors_before = list_error_count();

   memset(&pos, 0, sizeof(pos));
   pos.SystemValue = (D3D10_SB_NAME)1; /* 位置 */
   pos.Register = 0;
   pos.Mask = 0xf;
   pos.RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   pos.MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   memset(&sig, 0, sizeof(sig));
   sig.pInputSignature = &pos;
   sig.NumInputSignatureEntries = 1;
   sig.pOutputSignature = &pos;
   sig.NumOutputSignatureEntries = 1;
   memset(&sargs, 0, sizeof(sargs));
   sargs.hRootSignature = exec_gfx_rsig_handle();
   sargs.pShaderCode = (const UINT *)entry->code;
   sargs.IOSignatures.Standard = &sig;
   sargs.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   memcpy(sargs.ShaderCodeHash.Hash, board_hash, sizeof(board_hash));
   CHECK(d3d12_shader_calc_private_size(exec_make_device(), &sargs) <=
         sizeof(eg_patch_gs_mem));
   memset(eg_patch_gs_mem, 0, sizeof(eg_patch_gs_mem));
   memset(&hGs, 0, sizeof(hGs));
   hGs.pDrvPrivate = eg_patch_gs_mem;
   d3d12_shader_create_geometry(exec_make_device(), &sargs, hGs);

   memset(&args, 0, sizeof(args));
   args.hVertexShader = exec_gfx_vs;
   args.hGeometryShader = hGs;
   args.hRootSignature = exec_gfx_rsig_handle();
   args.hBlendState = exec_gfx_blend;
   args.SampleMask = 0xffffffff;
   args.hRasterizerState = exec_gfx_raster;
   args.hDepthStencilState = exec_gfx_ds;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   args.NumRenderTargets = 0;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   CHECK(d3d12_pipeline_gfx_private_size() <= sizeof(eg_patch_pso_mem));
   memset(eg_patch_pso_mem, 0, sizeof(eg_patch_pso_mem));
   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = eg_patch_pso_mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(exec_make_device(), &args, hPso, hRtPso) == S_OK);
   CHECK(d3d12_pipeline_gfx_get_info(eg_patch_pso_mem, &info));
   CHECK(info.geometry_patch_vertices == 3 && !info.has_tessellation);

   d3d12_fake_backend_reset();
   CHECK(exec_create_signature_type(draw_mem, 20,
                                    D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW) ==
         S_OK);
   CHECK(exec_create_signature_type(
            indexed_mem, 20, D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED) ==
         S_OK);
   hDraw = exec_signature_handle(draw_mem);
   hIndexed = exec_signature_handle(indexed_mem);

   begin_recording();
   set_gfx_draw_state();
   cl_table.pfnSetPipelineState(list_handle(), hPso);
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)35);

   sink_reset();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hDraw, 2,
                               placement(resource_handle(arg_res_mem), 0),
                               placement(resource_none(), 0));
   CHECK(!sink_contains("is skipped"));
   CHECK(draw_count_since("draw:draw_indirect") == 1);
   CHECK(draw_count_since("draw:draw") == 0);

   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hIndexed, 1,
                               placement(resource_handle(arg_res_mem), 0),
                               placement(resource_none(), 0));
   CHECK(draw_count_since("draw:draw_indirect") == 1);

   /* 换回三角形管线状态：同一签名仍然录一次间接绘制。 */
   cl_table.pfnSetPipelineState(list_handle(), exec_gfx_pso);
   cl_table.pfnIaSetTopology(list_handle(),
                             D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hDraw, 2,
                               placement(resource_handle(arg_res_mem), 0),
                               placement(resource_none(), 0));
   CHECK(draw_count_since("draw:draw_indirect") == 1);
   CHECK(list_error_count() == errors_before);
   end_recording();

   core_table.pfnDestroyCommandSignature(exec_make_device(), hIndexed);
   core_table.pfnDestroyCommandSignature(exec_make_device(), hDraw);
   d3d12_pipeline_destroy(exec_make_device(), hPso);
   d3d12_shader_destroy(exec_make_device(), hGs);
}

/* ---- 用例：视图实例化逐视图展开的间接执行 ---------------------------------- */

/* 从全序记录的第 from 步起，名字为 name 的第 nth 步的下标；没有时返回 -1。 */
static int
step_index(const char *name, int from, int nth)
{
   int n = d3d12_fake_backend_step_count();
   int i;

   for (i = from; i < n; i++) {
      const char *step = d3d12_fake_backend_step(i);

      if (step != NULL && strcmp(step, name) == 0 && nth-- == 0)
         return i;
   }
   return -1;
}

/* 一次间接执行在谓词区间里的次序：第 0 步设谓词在第一次 action 之前，第二次设谓词
 * （清掉）在第二次 action 之后，两次 action 之间换一次着色器（第二个视图）。 */
static void
check_view_loop_steps(int from, const char *action)
{
   const int pred_begin = step_index("cmd:set_predicate", from, 0);
   const int pred_end = step_index("cmd:set_predicate", from, 1);
   const int first = step_index(action, from, 0);
   const int second = step_index(action, from, 1);
   const int rebind = step_index("draw:bind_gfx_shaders", first, 0);

   CHECK(pred_begin >= 0 && first > pred_begin);
   CHECK(second > first && pred_end > second);
   CHECK(rebind > first && rebind < second);
   CHECK(step_index(action, from, 2) == -1);
   CHECK(step_index("cmd:set_predicate", from, 2) == -1);
}

/* 视图实例化逐视图展开（两个视图同在层 0）的两种图形签名：整张参数缓冲按视图各执行
 * 一遍（规范允许按视图循环整个间接执行），第二遍之前只换着色器（第 1 份）；谓词区间
 * 只开关一次、包住两遍。换视图失败时按后端失败处理、不写成功行。 */
static void
case_exec_view_instancing(void)
{
   static const struct sig_arg s1_row[] = {
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT, 1, 1, 2 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW, 3, 0, 0 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW, 0, 0, 0 },
   };
   uint64_t s1_mem[48];
   uint64_t draw_mem[16];
   D3D12DDI_HCOMMANDSIGNATURE hS1;
   D3D12DDI_HCOMMANDSIGNATURE hDraw;
   struct d3d12_cmd_predicate *predicate;
   struct d3d12_vinst_state vinst;
   const struct d3d12_fake_backend_draw_call *rec;
   int from;

   CHECK(d3d12_pipeline_gfx_view_instancing(istat_pso_mem[2], &vinst));
   CHECK(vinst.per_view && vinst.view_count == 2);

   d3d12_fake_backend_reset();
   hS1 = istat_signature(s1_mem, s1_row, N_ELEMENTS(s1_row), 48, istat_rsig);
   CHECK(exec_create_signature_type(draw_mem, 20,
                                    D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW) ==
         S_OK);
   hDraw = exec_signature_handle(draw_mem);

   begin_recording();
   istat_set_draw_state(istat_pso[2], D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
                        false);
   /* 谓词直接设进列表（读写指针留给单测）：区间函数只看 active、缓冲与偏移。 */
   predicate = d3d12_cmd_list_predicate_rw((struct d3d12_cmd_list *)list_mem);
   CHECK(predicate != NULL);
   predicate->active = true;
   predicate->buffer = (void *)(uintptr_t)0x5150u;
   predicate->offset = 0;

   /* 不改状态的签名：两次 cmd_draw_indirect，参数缓冲相同。 */
   mark_draw_now();
   from = d3d12_fake_backend_step_count();
   cl_table.pfnExecuteIndirect(list_handle(), hDraw, 3,
                               placement(istat_resource(0), 0),
                               placement(resource_none(), 0));
   CHECK(draw_count_since("draw:draw_indirect") == 2);
   CHECK(draw_nth_since("draw:draw_indirect", 0)->indirect_offset ==
         draw_nth_since("draw:draw_indirect", 1)->indirect_offset);
   check_view_loop_steps(from, "draw:draw_indirect");
   rec = draw_nth_since("draw:bind_gfx_shaders", 1);
   CHECK(rec != NULL &&
         rec->vertex_shader ==
            d3d12_pipeline_gfx_get_vertex_shader_variant(istat_pso_mem[2], 1));

   /* 改状态的签名：两次 cmd_draw_indirect_state，补丁表相同。 */
   mark_draw_now();
   from = d3d12_fake_backend_step_count();
   cl_table.pfnExecuteIndirect(list_handle(), hS1, 3,
                               placement(istat_resource(0), 0),
                               placement(resource_none(), 0));
   CHECK(draw_count_since("draw:draw_indirect_state") == 2);
   CHECK(draw_nth_since("draw:draw_indirect_state", 0)->istat.op_count == 4);
   CHECK(draw_nth_since("draw:draw_indirect_state", 1)->istat.op_count == 4);
   check_view_loop_steps(from, "draw:draw_indirect_state");
   CHECK(list_error_count() == 0);

   /* 改状态的签名，第二个视图换着色器失败：第一遍已录，按后端失败处理（列表进
    * 出错态），不写"commands executed"成功行；谓词区间照样关掉。 */
   sink_reset();
   mark_draw_now();
   from = d3d12_fake_backend_step_count();
   d3d12_fake_backend_fail_cmd_bind_gfx_shaders(1, E_FAIL);
   cl_table.pfnExecuteIndirect(list_handle(), hS1, 3,
                               placement(istat_resource(0), 0),
                               placement(resource_none(), 0));
   CHECK(draw_count_since("draw:draw_indirect_state") == 1);
   CHECK(step_index("cmd:set_predicate", from, 1) >
         step_index("draw:draw_indirect_state", from, 0));
   CHECK(sink_contains("backend cmd_bind_gfx_shaders returned HRESULT "
                       "0x80004005"));
   CHECK(!sink_contains("commands executed with state arguments"));
   CHECK(list_error_count() == 1);
   d3d12_fake_backend_fail_cmd_bind_gfx_shaders(0, S_OK);

   predicate->active = false;
   end_recording();
   core_table.pfnDestroyCommandSignature(exec_make_device(), hDraw);
   core_table.pfnDestroyCommandSignature(exec_make_device(), hS1);
}

/* ---- 用例：网格派发的间接执行（不改状态）----------------------------------- */

/* 只含 DISPATCH_MESH 的图形签名在网格管线上录一次网格的间接绘制：步长取签名的
 * ByteStride、条数与偏移原样交给后端（四种取值）；
 * 带计数缓冲时交带计数的入口；0 条什么也不录；列表上不是网格管线时写原因、不录。 */
static void
case_exec_mesh_signature(void)
{
   uint64_t sig12_mem[16];
   uint64_t sig16_mem[16];
   uint64_t sig32_mem[16];
   D3D12DDI_HCOMMANDSIGNATURE hSig12;
   D3D12DDI_HCOMMANDSIGNATURE hSig16;
   D3D12DDI_HCOMMANDSIGNATURE hSig32;
   const struct d3d12_fake_backend_draw_call *rec;
   void *arg_backend;
   uint64_t arg_base;
   void *count_backend;
   uint64_t count_base;
   /* 出错态的记录跨用例累计，只核本用例新增的。 */
   const int errors_before = list_error_count();

   d3d12_fake_backend_reset();
   CHECK(exec_create_signature_type(
            sig12_mem, 12, D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH) ==
         S_OK);
   CHECK(exec_create_signature_type(
            sig16_mem, 16, D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH) ==
         S_OK);
   CHECK(exec_create_signature_type(
            sig32_mem, 32, D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH) ==
         S_OK);
   hSig12 = exec_signature_handle(sig12_mem);
   hSig16 = exec_signature_handle(sig16_mem);
   hSig32 = exec_signature_handle(sig32_mem);

   arg_backend = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)arg_res_mem, &arg_base);
   count_backend = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)count_res_mem, &count_base);
   CHECK(arg_backend != NULL && count_backend != NULL);

   begin_recording();
   exec_set_mesh_state(exec_mesh_pso, exec_gfx_rsig_handle());
   sink_reset();

   /* 步长 12、3 条、偏移 0：一条命令 12 字节，区间 2 × 12 + 12 = 36 字节。 */
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig12, 3,
                               placement(resource_handle(arg_res_mem), 0),
                               placement(resource_none(), 0));
   CHECK(draw_count_since("draw:draw_mesh_indirect") == 1);
   rec = draw_nth_since("draw:draw_mesh_indirect", 0);
   CHECK(rec != NULL && rec->mesh_indirect_buffer == arg_backend &&
         rec->mesh_indirect_offset == arg_base);
   CHECK(rec != NULL && rec->mesh_indirect_max_count == 3 &&
         rec->mesh_indirect_stride == 12);
   /* 网格签名不落绘制的入口，也不派内部着色器。 */
   CHECK(draw_count_since("draw:draw_indirect") == 0);
   CHECK(cmd_count_since("cmd:dispatch") == 0);

   /* 步长 16、3 条：记录偏移 0、16、32 由 GPU 按步长算；参数缓冲的区间 2 × 16 +
    * 12 = 44 字节。 */
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig16, 3,
                               placement(resource_handle(arg_res_mem), 0),
                               placement(resource_none(), 0));
   CHECK(draw_count_since("draw:draw_mesh_indirect") == 1);
   rec = draw_nth_since("draw:draw_mesh_indirect", 0);
   CHECK(rec != NULL && rec->mesh_indirect_max_count == 3 &&
         rec->mesh_indirect_stride == 16);

   /* 步长 32、2 条：记录偏移 0、32；区间 32 + 12 = 44 字节。 */
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig32, 2,
                               placement(resource_handle(arg_res_mem), 8),
                               placement(resource_none(), 0));
   CHECK(draw_count_since("draw:draw_mesh_indirect") == 1);
   rec = draw_nth_since("draw:draw_mesh_indirect", 0);
   CHECK(rec != NULL && rec->mesh_indirect_offset == arg_base + 8 &&
         rec->mesh_indirect_max_count == 2 &&
         rec->mesh_indirect_stride == 32);

   /* 带计数缓冲：条数上限、步长与两个缓冲原样交给带计数的网格入口。 */
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig12, 3,
                               placement(resource_handle(arg_res_mem), 0),
                               placement(resource_handle(count_res_mem), 4));
   CHECK(draw_count_since("draw:draw_mesh_indirect_count") == 1);
   rec = draw_nth_since("draw:draw_mesh_indirect_count", 0);
   CHECK(rec != NULL && rec->mesh_indirect_buffer == arg_backend &&
         rec->mesh_indirect_offset == arg_base);
   CHECK(rec != NULL && rec->mesh_indirect_count_buffer == count_backend &&
         rec->mesh_indirect_count_offset == count_base + 4);
   CHECK(rec != NULL && rec->mesh_indirect_max_count == 3 &&
         rec->mesh_indirect_stride == 12);
   CHECK(draw_count_since("draw:draw_mesh_indirect") == 0);
   CHECK(cmd_count_since("cmd:dispatch") == 0);

   /* 0 条命令什么也不录（空记录）。 */
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig12, 0,
                               placement(resource_handle(arg_res_mem), 0),
                               placement(resource_none(), 0));
   CHECK(draw_count_since("draw:draw_mesh_indirect") == 0);

   /* 参数缓冲区间越过宽度：Width 256、偏移 248、步长 12、2 条要 12 + 12 = 24
    * 字节，248 + 24 = 272 越过宽度，写原因、不录。 */
   sink_reset();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig12, 2,
                               placement(resource_handle(arg_res_mem), 248),
                               placement(resource_none(), 0));
   CHECK(sink_contains("ArgumentBuffer offset=248 plus 24 bytes ends at 272, "
                       "beyond the resource Width=256"));
   CHECK(draw_count_since("draw:draw_mesh_indirect") == 0);

   /* 计数缓冲偏移 256 加 4 字节越过 Width 256。 */
   sink_reset();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig12, 1,
                               placement(resource_handle(arg_res_mem), 0),
                               placement(resource_handle(count_res_mem), 256));
   CHECK(sink_contains("CountBuffer offset=256 plus 4 bytes ends at 260, "
                       "beyond the resource Width=256"));
   CHECK(draw_count_since("draw:draw_mesh_indirect_count") == 0);

   /* 列表上是顶点管线：网格派发要网格管线，写原因、不录。 */
   cl_table.pfnSetPipelineState(list_handle(), exec_gfx_pso);
   sink_reset();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig12, 1,
                               placement(resource_handle(arg_res_mem), 0),
                               placement(resource_none(), 0));
   CHECK(sink_contains("has no mesh shader; a DISPATCH_MESH command signature "
                       "needs a mesh pipeline"));
   CHECK(draw_count_since("draw:draw_mesh_indirect") == 0);
   CHECK(list_error_count() == errors_before);

   end_recording();
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSig32);
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSig16);
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSig12);
}

/* ---- 用例：改状态的网格派发 ------------------------------------------------- */

/* 根常量加 DISPATCH_MESH 的签名在网格管线上交一次 cmd_draw_mesh_indirect_state：
 * 补丁表按 R1 换算（根常量的两个字写进推常量 5、6），动作偏移 8、步长 20；带计数
 * 缓冲时两个缓冲原样交出；区间越过宽度、列表不是网格管线各写原因、不录；执行之后
 * 只把图形绑定点的推常量置脏（网格管线不读顶点缓冲、索引缓冲与拓扑）。 */
static void
case_exec_mesh_state(void)
{
   static const struct sig_arg row[] = {
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT, 1, 1, 2 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH, 0, 0, 0 },
   };
   uint64_t sig_mem[48];
   D3D12DDI_HCOMMANDSIGNATURE hSig;
   const struct d3d12_fake_backend_draw_call *rec;
   struct d3d12_cmd_draw_state *draw_state;
   struct d3d12_root_state *root_state;
   void *buffer;
   uint64_t base;
   void *count_backend;
   uint64_t count_base;
   const int errors_before = list_error_count();

   d3d12_fake_backend_reset();
   hSig = istat_signature(sig_mem, row, N_ELEMENTS(row), 20, istat_rsig);
   CHECK(d3d12_cmd_signature_kind(
            (const struct d3d12_cmd_signature *)sig_mem) ==
         D3D12_CMD_SIGNATURE_KIND_GRAPHICS);
   CHECK(d3d12_cmd_signature_command_bytes(
            (const struct d3d12_cmd_signature *)sig_mem) == 20);
   buffer = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)istat_res_mem[0], &base);
   count_backend = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)count_res_mem, &count_base);
   CHECK(buffer != NULL && count_backend != NULL);

   begin_recording();
   exec_set_mesh_state(exec_mesh_pso_rs, istat_rsig);
   sink_reset();

   /* 2 条命令、步长 20、偏移 0：区间 20 + 20 = 40 字节（Width 128 收下）。 */
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig, 2,
                               placement(istat_resource(0), 0),
                               placement(resource_none(), 0));
   CHECK(draw_count_since("draw:draw_mesh_indirect_state") == 1);
   rec = draw_nth_since("draw:draw_mesh_indirect_state", 0);
   CHECK(rec != NULL && rec->istat_buffer == buffer &&
         rec->istat_offset == base);
   CHECK(rec != NULL && rec->istat_stride == 20 &&
         rec->istat_action_offset == 8 && rec->istat_max_count == 2);
   CHECK(rec != NULL && rec->istat_count_buffer == NULL);
   CHECK(rec != NULL && rec->istat.op_count == 2);
   if (rec != NULL) {
      check_istat_op(&rec->istat, 0, D3D12_ISTAT_PUSH32, 0, 5);
      check_istat_op(&rec->istat, 1, D3D12_ISTAT_PUSH32, 4, 6);
   }
   /* 网格签名没有顶点与索引缓冲项：取零格式全 0，也没有索引两遍。 */
   CHECK(rec != NULL && rec->istat.zero_formats[0] == 0 &&
         rec->istat.zero_formats[1] == 0);
   CHECK(draw_count_since("draw:draw_mesh_indirect") == 0);
   CHECK(cmd_count_since("cmd:dispatch") == 0);

   /* 带计数缓冲：两个缓冲与偏移原样交出。这一次的绘制前准备不再重交图形状态
    * （管线与变体没变），执行之后的置脏只有图形绑定点的推常量：顶点缓冲、索引
    * 缓冲与拓扑三个位置都不置（网格管线不读它们）。 */
   draw_state = d3d12_cmd_list_draw_state_rw((struct d3d12_cmd_list *)list_mem);
   root_state =
      d3d12_cmd_list_gfx_root_state_rw((struct d3d12_cmd_list *)list_mem);
   CHECK(draw_state != NULL && root_state != NULL);
   if (draw_state != NULL)
      draw_state->dirty = 0;
   if (root_state != NULL)
      root_state->dirty = 0;

   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig, 2,
                               placement(istat_resource(0), 0),
                               placement(resource_handle(count_res_mem), 8));
   CHECK(draw_count_since("draw:draw_mesh_indirect_state") == 1);
   rec = draw_nth_since("draw:draw_mesh_indirect_state", 0);
   CHECK(rec != NULL && rec->istat_count_buffer == count_backend &&
         rec->istat_count_offset == count_base + 8);
   CHECK(draw_state != NULL &&
         (draw_state->dirty & (D3D12_CMD_DRAW_DIRTY_TOPOLOGY |
                               D3D12_CMD_DRAW_DIRTY_INDEX_BUFFER |
                               D3D12_CMD_DRAW_DIRTY_VERTEX_BUFFERS)) == 0);
   CHECK(root_state != NULL &&
         (root_state->dirty & D3D12_ROOT_DIRTY_PUSH) != 0);

   /* 区间越过宽度：Width 59 的缓冲、4 条命令要 3 × 20 + 20 = 80 字节。 */
   sink_reset();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig, 4,
                               placement(istat_resource(6), 0),
                               placement(resource_none(), 0));
   CHECK(sink_contains("ArgumentBuffer offset=0 plus 80 bytes ends at 80, "
                       "beyond the resource Width=59"));
   CHECK(draw_count_since("draw:draw_mesh_indirect_state") == 0);

   /* 列表上是顶点管线：网格派发要网格管线，写原因、不录。 */
   cl_table.pfnSetPipelineState(list_handle(), istat_pso[0]);
   sink_reset();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig, 2,
                               placement(istat_resource(0), 0),
                               placement(resource_none(), 0));
   CHECK(sink_contains("has no mesh shader; a DISPATCH_MESH command signature "
                       "needs a mesh pipeline"));
   CHECK(draw_count_since("draw:draw_mesh_indirect_state") == 0);
   CHECK(list_error_count() == errors_before);

   /* 后端失败：写一行原因、按录制中的失败处理（列表进出错态）。放在最后：出错
    * 之后的调用不再录命令、不再写原因。网格管线的状态要重新设回：上一段换成了
    * 顶点管线。 */
   exec_set_mesh_state(exec_mesh_pso_rs, istat_rsig);
   d3d12_fake_backend_fail_cmd_draw_mesh_indirect_state(E_FAIL);
   sink_reset();
   mark_draw_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig, 2,
                               placement(istat_resource(0), 0),
                               placement(resource_none(), 0));
   CHECK(sink_contains("backend cmd_draw_mesh_indirect_state returned HRESULT "
                       "0x80004005"));
   CHECK(draw_count_since("draw:draw_mesh_indirect_state") == 1);
   CHECK(list_error_count() == errors_before + 1);
   d3d12_fake_backend_fail_cmd_draw_mesh_indirect_state(S_OK);

   end_recording();
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSig);
}

/* ---- 光追一节的调用记录（命令三项记在"光追管线"一节的表里） ---------------- */

static int rt_mark;

static void
rt_mark_now(void)
{
   rt_mark = d3d12_fake_backend_rt_pipeline_call_count();
}

static int
rt_count_since(const char *name)
{
   int n = d3d12_fake_backend_rt_pipeline_call_count();
   int i;
   int count = 0;

   for (i = rt_mark; i < n; i++) {
      const struct d3d12_fake_backend_rt_pipeline_call *rec =
         d3d12_fake_backend_rt_pipeline_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         count++;
   }
   return count;
}

static const struct d3d12_fake_backend_rt_pipeline_call *
rt_nth_since(const char *name, int nth)
{
   int n = d3d12_fake_backend_rt_pipeline_call_count();
   int i;
   int seen = 0;

   for (i = rt_mark; i < n; i++) {
      const struct d3d12_fake_backend_rt_pipeline_call *rec =
         d3d12_fake_backend_rt_pipeline_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0) {
         if (seen == nth)
            return rec;
         seen++;
      }
   }
   return NULL;
}

/* ---- 光线追踪派发的对象：全局与局部根签名、状态对象 ------------------------
 *
 * 间接光追派发要求列表的当前管线状态是 pfnSetPipelineState1 设的光追管线状态对象，
 * 因此这里建一份最小可用的：探针库 d3d12_rtp_probe_lib.h 的容器全文（lib_6_3、十一
 * 个导出，与 d3d12_rt_state_object_test.c 同一份字节）、全局根签名（根常量 b0 三个
 * 双字、根 SRV t2、一项 UAV 的 u0）、局部根签名（根常量 b1 一个双字）、着色器配置、
 * 管线配置（递归深度 2）、一个三角形命中组 HG0 与四个导出的摘要。建与拆与
 * d3d12_cmd_rays_test.c 的同一份组合相同。
 */

#define RAYS_RSIG_BYTES 4096
#define RAYS_SUBOBJECTS 7
#define RAYS_NODES 4

static _Alignas(8) unsigned char rays_global_mem[RAYS_RSIG_BYTES];
static _Alignas(8) unsigned char rays_local_mem[RAYS_RSIG_BYTES];
static uint64_t rays_so_mem[64];

static D3D12DDI_HROOTSIGNATURE
rays_rsig_handle(unsigned char *mem)
{
   D3D12DDI_HROOTSIGNATURE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   return h;
}

static void
rays_constants_param(D3D12DDI_ROOT_PARAMETER_0013 *param, UINT reg, UINT space,
                     UINT dwords)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->Constants.ShaderRegister = reg;
   param->Constants.RegisterSpace = space;
   param->Constants.Num32BitValues = dwords;
}

static void
rays_srv_param(D3D12DDI_ROOT_PARAMETER_0013 *param, UINT reg, UINT space)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_SRV;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->Descriptor.ShaderRegister = reg;
   param->Descriptor.RegisterSpace = space;
   param->Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
}

static void
rays_uav_table_param(D3D12DDI_ROOT_PARAMETER_0013 *param,
                     D3D12DDI_DESCRIPTOR_RANGE_0013 *range, UINT reg)
{
   memset(range, 0, sizeof(*range));
   range->RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV;
   range->NumDescriptors = 1;
   range->BaseShaderRegister = reg;
   range->RegisterSpace = 0;
   range->Flags = D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_NONE;
   range->OffsetInDescriptorsFromTableStart = 0;

   memset(param, 0, sizeof(*param));
   param->ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->DescriptorTable.NumDescriptorRanges = 1;
   param->DescriptorTable.pDescriptorRanges = range;
}

static void
rays_create_rsig(D3D12DDI_ROOT_PARAMETER_0013 *params, UINT count,
                 D3D12DDI_ROOT_SIGNATURE_FLAGS flags, unsigned char *mem)
{
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;

   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = count;
   desc.pRootParameters = params;
   desc.Flags = flags;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &desc;
   args.NodeMask = 1;
   memset(mem, 0, RAYS_RSIG_BYTES);
   CHECK(d3d12_root_signature_create(exec_make_device(), &args,
                                     rays_rsig_handle(mem)) == S_OK);
}

/* 一份子对象数组、它指向的描述与函数摘要。关联子对象按指针列出，指针指向子对象
 * 数组里的元素（运行时的做法相同）。 */
struct rays_build {
   D3D12DDI_STATE_SUBOBJECT_0054 subobjects[RAYS_SUBOBJECTS];
   D3D12DDI_DXIL_LIBRARY_DESC_0054 library;
   D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 global_rs;
   D3D12DDI_LOCAL_ROOT_SIGNATURE_0054 local_rs;
   D3D12DDI_RAYTRACING_SHADER_CONFIG_0054 shader_config;
   D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075 pipeline_config;
   D3D12DDI_HIT_GROUP_DESC_0054 hit_group;
   D3D12DDI_FUNCTION_SUMMARY_NODE_0054 nodes[RAYS_NODES];
   const D3D12DDI_STATE_SUBOBJECT_0054 *node_assoc[RAYS_NODES][2];
   D3D12DDI_FUNCTION_SUMMARY_0054 summary;
   D3D12DDIARG_CREATE_STATE_OBJECT_0054 args;
};

static struct rays_build rays_build;

/* 组合：一份 DXIL 库（NumExports 0，库里的全部函数都被交出）、全局与局部根签名、
 * 着色器配置（载荷 36 字节、属性 8 字节）、管线配置（深度 2）、一个三角形命中组
 * 与函数摘要（四个导出：光线生成、一个未命中、一个最近命中与命中组本身）。 */
static void
rays_build_state_object(void)
{
   static const struct {
      const wchar_t *name;
      const wchar_t *mangled;
      int has_local;
   } nodes[RAYS_NODES] = {
      { L"rtp_raygen", L"?rtp_raygen@@YAXXZ", 0 },
      { L"rtp_miss0", L"?rtp_miss0@@YAXURtpPayload@@@Z", 0 },
      { L"rtp_hg0_chit",
        L"?rtp_hg0_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
        1 },
      { L"HG0", NULL, 1 },
   };
   const unsigned global_index = 1;
   const unsigned local_index = 2;
   unsigned i;

   memset(&rays_build, 0, sizeof(rays_build));

   rays_build.library.pDXILLibrary = (const UINT *)rtp_probe_container;
   rays_build.library.NumExports = 0;
   rays_build.library.pExports = NULL;
   rays_build.subobjects[0].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY;
   rays_build.subobjects[0].pDesc = &rays_build.library;

   rays_build.global_rs.hGlobalRootSignature =
      rays_rsig_handle(rays_global_mem);
   rays_build.subobjects[global_index].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE;
   rays_build.subobjects[global_index].pDesc = &rays_build.global_rs;

   rays_build.local_rs.hLocalRootSignature = rays_rsig_handle(rays_local_mem);
   rays_build.subobjects[local_index].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE;
   rays_build.subobjects[local_index].pDesc = &rays_build.local_rs;

   rays_build.shader_config.MaxPayloadSizeInBytes = 36;
   rays_build.shader_config.MaxAttributeSizeInBytes = 8;
   rays_build.subobjects[3].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG;
   rays_build.subobjects[3].pDesc = &rays_build.shader_config;

   rays_build.pipeline_config.MaxTraceRecursionDepth = 2;
   rays_build.pipeline_config.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE;
   rays_build.subobjects[4].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG;
   rays_build.subobjects[4].pDesc = &rays_build.pipeline_config;

   rays_build.hit_group.HitGroupExport = L"HG0";
   rays_build.hit_group.Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   rays_build.hit_group.AnyHitShaderImport = NULL;
   rays_build.hit_group.ClosestHitShaderImport = L"rtp_hg0_chit";
   rays_build.hit_group.IntersectionShaderImport = NULL;
   rays_build.subobjects[5].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP;
   rays_build.subobjects[5].pDesc = &rays_build.hit_group;

   for (i = 0; i < RAYS_NODES; i++) {
      rays_build.nodes[i].ExportNameUnmangled = nodes[i].name;
      rays_build.nodes[i].ExportNameMangled = nodes[i].mangled;
      rays_build.nodes[i].NumAssociatedSubobjects = nodes[i].has_local ? 2u : 1u;
      rays_build.node_assoc[i][0] = &rays_build.subobjects[global_index];
      rays_build.node_assoc[i][1] = &rays_build.subobjects[local_index];
      rays_build.nodes[i].ppAssociatedSubobjects = rays_build.node_assoc[i];
      rays_build.nodes[i].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   }
   rays_build.summary.NumExportedFunctions = RAYS_NODES;
   rays_build.summary.pSummaries = rays_build.nodes;
   rays_build.summary.OverallFlags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   rays_build.subobjects[6].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY;
   rays_build.subobjects[6].pDesc = &rays_build.summary;

   rays_build.args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   rays_build.args.NumSubobjects = RAYS_SUBOBJECTS;
   rays_build.args.pSubobjects = rays_build.subobjects;
}

/* 建两份根签名与一份光追状态对象，交回状态对象句柄。 */
static D3D12DDI_HSTATEOBJECT_0054
create_rays_objects(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 global_params[3];
   D3D12DDI_DESCRIPTOR_RANGE_0013 global_range;
   D3D12DDI_ROOT_PARAMETER_0013 local_params[1];
   D3D12DDI_HSTATEOBJECT_0054 h;

   rays_constants_param(&global_params[0], 0, 0, 3);
   rays_srv_param(&global_params[1], 2, 0);
   rays_uav_table_param(&global_params[2], &global_range, 0);
   rays_create_rsig(global_params, 3, D3D12DDI_ROOT_SIGNATURE_FLAG_NONE,
                    rays_global_mem);

   rays_constants_param(&local_params[0], 1, 0, 1);
   rays_create_rsig(local_params, 1,
                    D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE,
                    rays_local_mem);

   rays_build_state_object();
   CHECK(d3d12_rt_state_object_private_size() <= sizeof(rays_so_mem));
   memset(rays_so_mem, 0, sizeof(rays_so_mem));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = rays_so_mem;
   CHECK(core_table.pfnCreateStateObject(exec_make_device(), &rays_build.args, h,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   return h;
}

static void
destroy_rays_objects(D3D12DDI_HSTATEOBJECT_0054 h)
{
   core_table.pfnDestroyStateObject(exec_make_device(), h);
   d3d12_root_signature_destroy(exec_make_device(),
                                rays_rsig_handle(rays_local_mem));
   d3d12_root_signature_destroy(exec_make_device(),
                                rays_rsig_handle(rays_global_mem));
}

/* ---- 用例：光线追踪派发的间接执行（不改状态）------------------------------- */

/* 只含 DISPATCH_RAYS 的签名在光追管线状态之后逐条录后端的 cmd_trace_rays_indirect2：
 * 条数与偏移按签名的 ByteStride 递增，参数缓冲偏移先加到起点上；没有计数缓冲时
 * 不录内部改写、不录屏障；MaxCommandCount 为 0 时什么也不录。数值取自期望值文件
 * ExecuteIndirect 一节（命令 104 字节）。 */
static void
case_exec_rays_no_count(D3D12DDI_HSTATEOBJECT_0054 hStateObject,
                        D3D12DDI_HROOTSIGNATURE hRsig)
{
   uint64_t sig104_mem[16];
   uint64_t sig112_mem[16];
   D3D12DDI_HCOMMANDSIGNATURE hSig104;
   D3D12DDI_HCOMMANDSIGNATURE hSig112;
   void *arg_backend;
   int i;
   /* 前面的用例（改列表状态的签名被拒等）已经向列表报过错，这里按基数核对。 */
   const int errors_before = list_error_count();

   d3d12_fake_backend_reset();
   CHECK(exec_create_signature_type(sig104_mem, 104,
                                    D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS) ==
         S_OK);
   CHECK(exec_create_signature_type(sig112_mem, 112,
                                    D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS) ==
         S_OK);
   hSig104 = exec_signature_handle(sig104_mem);
   hSig112 = exec_signature_handle(sig112_mem);
   arg_backend = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)rays_res_mem, NULL);
   CHECK(arg_backend != NULL);

   begin_recording();
   cl_table.pfnSetComputeRootSignature(list_handle(), hRsig);
   cl_table.pfnSetPipelineState1(list_handle(), hStateObject);

   /* 0 条命令什么也不做：不绑管线、不设栈大小、不录派发。 */
   mark_now();
   rt_mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig104, 0,
                               placement(resource_none(), 0),
                               placement(resource_none(), 0));
   CHECK(rt_count_since("rt:cmd_trace_rays_indirect2") == 0);
   CHECK(rt_count_since("rt:cmd_bind_rt_pipeline") == 0);
   CHECK(cmd_count_since("cmd:dispatch") == 0);

   /* 1 条、步长 104、参数缓冲偏移 0：一次绑管线、一次设栈大小、一次间接光追
    * 派发（参数缓冲、偏移 0）。 */
   mark_now();
   rt_mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig104, 1,
                               placement(resource_handle(rays_res_mem), 0),
                               placement(resource_none(), 0));
   CHECK(rt_count_since("rt:cmd_bind_rt_pipeline") == 1);
   CHECK(rt_count_since("rt:cmd_set_rt_stack_size") == 1);
   CHECK(rt_count_since("rt:cmd_trace_rays_indirect2") == 1);
   {
      const struct d3d12_fake_backend_rt_pipeline_call *rec =
         rt_nth_since("rt:cmd_trace_rays_indirect2", 0);

      CHECK(rec != NULL && rec->indirect_buffer == arg_backend &&
            rec->indirect_offset == 0);
   }
   CHECK(rt_count_since("rt:cmd_trace_rays") == 0);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(cmd_count_since("cmd:barrier") == 0);

   /* 同一次录制里再来 1 条：管线与栈大小都还在，只有间接派发。 */
   mark_now();
   rt_mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig104, 1,
                               placement(resource_handle(rays_res_mem), 8),
                               placement(resource_none(), 0));
   CHECK(rt_count_since("rt:cmd_bind_rt_pipeline") == 0);
   CHECK(rt_count_since("rt:cmd_set_rt_stack_size") == 0);
   CHECK(rt_count_since("rt:cmd_trace_rays_indirect2") == 1);
   {
      const struct d3d12_fake_backend_rt_pipeline_call *rec =
         rt_nth_since("rt:cmd_trace_rays_indirect2", 0);

      CHECK(rec != NULL && rec->indirect_buffer == arg_backend &&
            rec->indirect_offset == 8);
   }

   /* 3 条、步长 112、参数缓冲偏移 16：偏移是 16 + i × 112，即 16、128、240。 */
   mark_now();
   rt_mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig112, 3,
                               placement(resource_handle(rays_res_mem), 16),
                               placement(resource_none(), 0));
   CHECK(rt_count_since("rt:cmd_trace_rays_indirect2") == 3);
   for (i = 0; i < 3; i++) {
      const struct d3d12_fake_backend_rt_pipeline_call *rec =
         rt_nth_since("rt:cmd_trace_rays_indirect2", i);

      CHECK(rec != NULL && rec->indirect_buffer == arg_backend &&
            rec->indirect_offset == 16 + (uint64_t)i * 112);
   }
   CHECK(list_error_count() == errors_before);

   end_recording();
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSig112);
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSig104);
}

/* ---- 用例：光线追踪派发的间接执行（有计数缓冲）----------------------------- */

/* 带计数缓冲时先经内部计算着色器 indirect_rays_count 把前 min(计数, 条数) 条命令
 * 整份（104 字节）改写进命令池的临时缓冲，一条屏障（计算写 → 计算读与间接读），
 * 随后重做光追准备（内部着色器绑过自己的管线、作废过根参数状态），再逐条从临时
 * 缓冲录间接光追派发。 */
static void
case_exec_rays_with_count(D3D12DDI_HSTATEOBJECT_0054 hStateObject,
                          D3D12DDI_HROOTSIGNATURE hRsig)
{
   uint64_t sig_mem[16];
   D3D12DDI_HCOMMANDSIGNATURE hSig;
   const struct d3d12_fake_backend_rt_pipeline_call *rec;
   const struct d3d12_fake_backend_cmd_call *barrier;
   void *scratch;
   uint64_t scratch_offset;
   int i;
   /* 与上一例同理：前面的用例已经向列表报过错，这里按基数核对。 */
   const int errors_before = list_error_count();

   d3d12_fake_backend_reset();
   CHECK(exec_create_signature_type(sig_mem, 104,
                                    D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS) ==
         S_OK);
   hSig = exec_signature_handle(sig_mem);

   begin_recording();
   cl_table.pfnSetComputeRootSignature(list_handle(), hRsig);
   cl_table.pfnSetPipelineState1(list_handle(), hStateObject);

   mark_now();
   rt_mark_now();
   cl_table.pfnExecuteIndirect(
      list_handle(), hSig, 3, placement(resource_handle(rays_res_mem), 0),
      placement(resource_handle(count_res_mem), 4));

   /* 内部着色器：一次派发；一条屏障：着色器写到间接读与着色器读。 */
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   barrier = NULL;
   CHECK(cmd_count_since("cmd:barrier") == 1);
   barrier = cmd_nth_since("cmd:barrier", 0);
   CHECK(barrier != NULL);
   if (barrier != NULL) {
      CHECK(barrier->src_stages == D3D12_CMD_STAGE_COMPUTE_SHADER);
      CHECK(barrier->src_access == D3D12_CMD_ACCESS_SHADER_WRITE);
      CHECK(barrier->dst_stages ==
            (D3D12_CMD_STAGE_DRAW_INDIRECT | D3D12_CMD_STAGE_COMPUTE_SHADER));
      CHECK(barrier->dst_access ==
            (D3D12_CMD_ACCESS_INDIRECT_COMMAND_READ |
             D3D12_CMD_ACCESS_SHADER_READ));
   }

   /* 临时缓冲：一次分配、每条 104 字节；展开的三条都从它读，偏移按 104 递增。 */
   CHECK(d3d12_cmd_pool_scratch_block_count(list_pool()) == 1);
   CHECK(d3d12_cmd_pool_scratch_bytes(list_pool()) == 3 * 104);
   CHECK(rt_count_since("rt:cmd_trace_rays_indirect2") == 3);
   rec = rt_nth_since("rt:cmd_trace_rays_indirect2", 0);
   CHECK(rec != NULL);
   scratch = rec == NULL ? NULL : rec->indirect_buffer;
   scratch_offset = rec == NULL ? 0 : rec->indirect_offset;
   for (i = 0; i < 3; i++) {
      rec = rt_nth_since("rt:cmd_trace_rays_indirect2", i);

      CHECK(rec != NULL && rec->indirect_buffer == scratch &&
            rec->indirect_offset == scratch_offset + (uint64_t)i * 104);
   }
   /* 改写之后重做光追准备：绑管线与设栈大小各一次。 */
   CHECK(rt_count_since("rt:cmd_bind_rt_pipeline") == 1);
   CHECK(rt_count_since("rt:cmd_set_rt_stack_size") == 1);
   CHECK(list_error_count() == errors_before);

   /* 这一步之后绑着的是光追管线：随后的直接光追派发不再重绑、不再设栈大小。 */
   {
      struct rays_probe_desc {
         D3D12DDIARG_DISPATCH_RAYS_0054 desc;
      } probe;

      memset(&probe, 0, sizeof(probe));
      probe.desc.RayGenerationShaderRecord.StartAddress = 0x10000;
      probe.desc.RayGenerationShaderRecord.SizeInBytes = 64;
      probe.desc.MissShaderTable.StartAddress = 0x10000;
      probe.desc.MissShaderTable.SizeInBytes = 64;
      probe.desc.MissShaderTable.StrideInBytes = 32;
      probe.desc.HitGroupTable.StartAddress = 0x10000;
      probe.desc.HitGroupTable.SizeInBytes = 64;
      probe.desc.HitGroupTable.StrideInBytes = 32;
      probe.desc.Width = 4;
      probe.desc.Height = 4;
      probe.desc.Depth = 1;
      rt_mark_now();
      cl_table.pfnDispatchRays(list_handle(), &probe.desc);
      CHECK(rt_count_since("rt:cmd_trace_rays") == 1);
      CHECK(rt_count_since("rt:cmd_bind_rt_pipeline") == 0);
      CHECK(rt_count_since("rt:cmd_set_rt_stack_size") == 0);
   }

   end_recording();
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSig);
}

/* ---- 用例：光线追踪派发的拒绝 ---------------------------------------------- */

/* 列表的当前管线状态不是光追管线（没有设、设的是计算管线状态）时写一行原因、不调
 * 后端；有谓词时谓词区间开在状态核对之后、关在派发之后。 */
static void
case_exec_rays_rejects(D3D12DDI_HSTATEOBJECT_0054 hStateObject,
                       D3D12DDI_HROOTSIGNATURE hRsig,
                       D3D12DDI_HPIPELINESTATE hPso)
{
   uint64_t sig_mem[16];
   D3D12DDI_HCOMMANDSIGNATURE hSig;
   struct d3d12_cmd_predicate *predicate;
   int from;
   int pred_begin;
   int pred_end;
   int first;

   d3d12_fake_backend_reset();
   CHECK(exec_create_signature_type(sig_mem, 104,
                                    D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS) ==
         S_OK);
   hSig = exec_signature_handle(sig_mem);

   begin_recording();
   cl_table.pfnSetComputeRootSignature(list_handle(), hRsig);

   /* 没有设管线状态：写一行原因（含签名的 DISPATCH_RAYS 参数），后端一次也不调。 */
   sink_reset();
   mark_now();
   rt_mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig, 1,
                               placement(resource_handle(rays_res_mem), 0),
                               placement(resource_none(), 0));
   CHECK(rt_count_since("rt:cmd_trace_rays_indirect2") == 0);
   CHECK(rt_count_since("rt:cmd_bind_rt_pipeline") == 0);
   CHECK(sink_contains("is not a ray tracing pipeline state object"));
   CHECK(sink_contains("the command signature has a DISPATCH_RAYS argument"));

   /* 设的是计算管线状态：同样写原因、不录。 */
   sink_reset();
   cl_table.pfnSetPipelineState(list_handle(), hPso);
   mark_now();
   rt_mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig, 1,
                               placement(resource_handle(rays_res_mem), 0),
                               placement(resource_none(), 0));
   CHECK(rt_count_since("rt:cmd_trace_rays_indirect2") == 0);
   CHECK(sink_contains("is not a ray tracing pipeline state object"));

   /* 有谓词：区间开在状态核对之后、关在派发之后。上一步设的是计算管线状态，这里
    * 设回光追管线状态。 */
   cl_table.pfnSetPipelineState1(list_handle(), hStateObject);
   predicate = d3d12_cmd_list_predicate_rw((struct d3d12_cmd_list *)list_mem);
   CHECK(predicate != NULL);
   predicate->active = true;
   predicate->buffer = (void *)(uintptr_t)0x5150u;
   predicate->offset = 0;
   mark_now();
   rt_mark_now();
   from = d3d12_fake_backend_step_count();
   cl_table.pfnExecuteIndirect(list_handle(), hSig, 1,
                               placement(resource_handle(rays_res_mem), 0),
                               placement(resource_none(), 0));
   CHECK(rt_count_since("rt:cmd_trace_rays_indirect2") == 1);
   pred_begin = step_index("cmd:set_predicate", from, 0);
   first = step_index("rt:cmd_trace_rays_indirect2", from, 0);
   pred_end = step_index("cmd:set_predicate", from, 1);
   CHECK(pred_begin >= 0 && first > pred_begin);
   CHECK(pred_end > first);
   CHECK(step_index("cmd:set_predicate", from, 2) == -1);
   predicate->active = false;

   end_recording();
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSig);
}

/* ---- 用例：改根参数的间接光追派发 ------------------------------------------ */

/* 根常量加 DISPATCH_RAYS 的签名在光追管线状态之后交一次
 * cmd:trace_rays_indirect_state：补丁表按列表的计算根签名换算（两个根常量写进推常量
 * 2、3：推常量区先放根描述符的两个双字，根常量从 2 起），动作参数取参数缓冲里每条命令
 * 的动作参数（起点加动作偏移 8）、状态值取命令起点、步长 112；光追准备先把计算根参数按六个光追阶段之或推一次，再绑一次管线、设
 * 一次栈大小。带计数缓冲时内部着色器把 2 × 104 字节改写进命令池的临时缓冲，动作参数
 * 从临时缓冲按 104 字节读、状态值仍从参数缓冲按 112 字节读。列表的计算根签名与签名
 * 不符时写一行原因、跳过整次执行；后端失败时进入出错态（放在最后：出错之后的调用
 * 不再录命令）。 */
static void
case_exec_rays_state(D3D12DDI_HSTATEOBJECT_0054 hStateObject,
                     D3D12DDI_HROOTSIGNATURE hRsig)
{
   static const struct sig_arg row[] = {
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT, 0, 0, 2 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS, 0, 0, 0 },
   };
   uint64_t sig_mem[48];
   D3D12DDI_HCOMMANDSIGNATURE hSig;
   const struct d3d12_fake_backend_cmd_call *rec;
   const struct d3d12_fake_backend_bind_call *push;
   void *buffer;
   uint64_t base;
   /* 前面的用例已经向列表报过错，这里按基数核对。 */
   const int errors_before = list_error_count();

   d3d12_fake_backend_reset();
   hSig = istat_signature(sig_mem, row, N_ELEMENTS(row), 112, hRsig);

   buffer = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)rays_res_mem, &base);
   CHECK(buffer != NULL);

   begin_recording();
   cl_table.pfnSetComputeRootSignature(list_handle(), hRsig);
   cl_table.pfnSetPipelineState1(list_handle(), hStateObject);

   /* 两条命令、偏移 0：动作参数的起点是 0 + 8，状态值的起点是 0；两者步长都是 112。 */
   mark_now();
   rt_mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig, 2,
                               placement(resource_handle(rays_res_mem), 0),
                               placement(resource_none(), 0));
   CHECK(cmd_count_since("cmd:trace_rays_indirect_state") == 1);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(cmd_count_since("cmd:barrier") == 0);
   CHECK(rt_count_since("rt:cmd_trace_rays_indirect2") == 0);
   CHECK(rt_count_since("rt:cmd_bind_rt_pipeline") == 1);
   CHECK(rt_count_since("rt:cmd_set_rt_stack_size") == 1);
   rec = cmd_nth_since("cmd:trace_rays_indirect_state", 0);
   CHECK(rec != NULL && rec->istat_args_buffer == buffer);
   CHECK(rec != NULL && rec->istat_args_offset == base + 8 &&
         rec->istat_args_stride == 112);
   CHECK(rec != NULL && rec->istat_buffer == buffer &&
         rec->istat_offset == base && rec->istat_stride == 112 &&
         rec->istat_max_count == 2);
   CHECK(rec != NULL && rec->istat.op_count == 2);
   if (rec != NULL) {
      check_istat_op(&rec->istat, 0, D3D12_ISTAT_PUSH32, 0, 2);
      check_istat_op(&rec->istat, 1, D3D12_ISTAT_PUSH32, 4, 3);
      /* 光追派发的签名没有顶点与索引缓冲项：空视图与图元重启的参数不填。 */
      CHECK(rec->istat.zero_vb == NULL && rec->istat.zero_vb_size == 0);
      CHECK(!rec->istat.restart16 && !rec->istat.restart32);
   }

   /* 光追准备推的是六个光追阶段之或（0x3f00）：两个根常量对光追阶段可见。 */
   push = bind_nth_since("bind:cmd_push_root", 0);
   CHECK(push != NULL && push->stages == 0x00003f00u);
   CHECK(list_error_count() == errors_before);

   /* 带计数缓冲：内部着色器改写一次、一条屏障，之后动作参数取临时缓冲（块里第一个
    * 分配，偏移 0、步长 104），状态值仍取参数缓冲（起点 base + 4、步长 112）。 */
   mark_now();
   rt_mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig, 2,
                               placement(resource_handle(rays_res_mem), 4),
                               placement(resource_handle(count_res_mem), 0));
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   CHECK(cmd_count_since("cmd:barrier") == 1);
   CHECK(cmd_count_since("cmd:trace_rays_indirect_state") == 1);
   rec = cmd_nth_since("cmd:trace_rays_indirect_state", 0);
   CHECK(rec != NULL && rec->istat_args_offset == 0 &&
         rec->istat_args_stride == 104);
   CHECK(rec != NULL && rec->istat_buffer == buffer &&
         rec->istat_offset == base + 4 && rec->istat_stride == 112 &&
         rec->istat_max_count == 2);
   CHECK(d3d12_cmd_pool_scratch_block_count(list_pool()) == 1);
   CHECK(d3d12_cmd_pool_scratch_bytes(list_pool()) == 2 * 104);
   CHECK(list_error_count() == errors_before);

   /* 列表的计算根签名与签名不符：签名按根常量改根参数 0，列表的根签名在那里是 UAV，
    * 写一行原因、跳过整次执行。 */
   cl_table.pfnSetComputeRootSignature(list_handle(), istat_cs_rsig);
   d3d12_fake_backend_reset();
   sink_reset();
   mark_now();
   rt_mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig, 2,
                               placement(resource_handle(rays_res_mem), 0),
                               placement(resource_none(), 0));
   CHECK(cmd_count_since("cmd:trace_rays_indirect_state") == 0);
   CHECK(sink_contains("changes compute root parameter 0 as"));
   CHECK(sink_contains("the indirect execution is skipped"));
   CHECK(list_error_count() == errors_before);

   /* 后端失败：写一行原因、按录制中的失败处理（列表进出错态）。放在最后：出错之后
    * 的调用不再录命令、不再写原因。 */
   cl_table.pfnSetComputeRootSignature(list_handle(), hRsig);
   d3d12_fake_backend_fail_cmd_trace_rays_indirect_state(E_OUTOFMEMORY);
   sink_reset();
   mark_now();
   rt_mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig, 2,
                               placement(resource_handle(rays_res_mem), 0),
                               placement(resource_none(), 0));
   CHECK(sink_contains("backend cmd_trace_rays_indirect_state returned "
                       "HRESULT 0x8007000e"));
   CHECK(cmd_count_since("cmd:trace_rays_indirect_state") == 1);
   CHECK(list_error_count() == errors_before + 1);
   d3d12_fake_backend_fail_cmd_trace_rays_indirect_state(S_OK);

   end_recording();
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSig);
}

/* 递增常量一项：根常量的两个双字加一项递增常量（目的偏移 2）与 DISPATCH_RAYS，步长
 * 112。补丁表三项——根常量写进推常量 2、3，递增常量一项目的双字 4（推常量起点 2 加
 * 目的偏移 2）、源偏移取它落到的动作参数起点 8（它不占参数缓冲）。条数 3 时后端一次
 * 收下整张表与步长，命令序号由 PanVK 逐条写进那一格（panvk_istat_test 核 0、1、2 的
 * 逐条取值）。 */
static void
case_exec_rays_incr(D3D12DDI_HSTATEOBJECT_0054 hStateObject,
                    D3D12DDI_HROOTSIGNATURE hRsig)
{
   static const struct sig_arg row[] = {
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT, 0, 0, 2 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT, 0, 2, 0 },
      { D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS, 0, 0, 0 },
   };
   uint64_t sig_mem[48];
   D3D12DDI_HCOMMANDSIGNATURE hSig;
   const struct d3d12_fake_backend_cmd_call *rec;
   const struct d3d12_fake_backend_bind_call *push;
   void *buffer;
   uint64_t base;
   const int errors_before = list_error_count();

   d3d12_fake_backend_reset();
   hSig = istat_signature(sig_mem, row, N_ELEMENTS(row), 112, hRsig);

   buffer = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)rays_res_mem, &base);
   CHECK(buffer != NULL);

   begin_recording();
   cl_table.pfnSetComputeRootSignature(list_handle(), hRsig);
   cl_table.pfnSetPipelineState1(list_handle(), hStateObject);

   /* 三条命令：递增常量一项收下，不动作为派发的落点（后端仍只收一次表与条数）。 */
   mark_now();
   rt_mark_now();
   cl_table.pfnExecuteIndirect(list_handle(), hSig, 3,
                               placement(resource_handle(rays_res_mem), 0),
                               placement(resource_none(), 0));
   CHECK(cmd_count_since("cmd:trace_rays_indirect_state") == 1);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(rt_count_since("rt:cmd_trace_rays_indirect2") == 0);
   rec = cmd_nth_since("cmd:trace_rays_indirect_state", 0);
   CHECK(rec != NULL && rec->istat_args_offset == base + 8 &&
         rec->istat_args_stride == 112);
   CHECK(rec != NULL && rec->istat_buffer == buffer &&
         rec->istat_offset == base && rec->istat_stride == 112 &&
         rec->istat_max_count == 3);
   CHECK(rec != NULL && rec->istat.op_count == 3);
   if (rec != NULL) {
      check_istat_op(&rec->istat, 0, D3D12_ISTAT_PUSH32, 0, 2);
      check_istat_op(&rec->istat, 1, D3D12_ISTAT_PUSH32, 4, 3);
      check_istat_op(&rec->istat, 2, D3D12_ISTAT_INCR, 8, 4);
      /* 光追派发的签名没有顶点与索引缓冲项。 */
      CHECK(rec->istat.zero_vb == NULL && rec->istat.zero_vb_size == 0);
      CHECK(!rec->istat.restart16 && !rec->istat.restart32);
   }

   /* 递增常量随根常量一起对六个光追阶段可见：光追准备推的阶段位是 0x3f00。 */
   push = bind_nth_since("bind:cmd_push_root", 0);
   CHECK(push != NULL && push->stages == 0x00003f00u);
   CHECK(list_error_count() == errors_before);

   /* 详细行写条数、推常量字的个数与有无递增常量。 */
   {
      char saved_verbose[16];
      DWORD saved_n = GetEnvironmentVariableA("RK_D3D12_VERBOSE", saved_verbose,
                                              sizeof(saved_verbose));
      int had_verbose = saved_n > 0 && saved_n < sizeof(saved_verbose);

      CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1") != 0);
      d3d12_log_reset_for_test();
      sink_reset();
      mark_now();
      rt_mark_now();
      cl_table.pfnExecuteIndirect(list_handle(), hSig, 3,
                                 placement(resource_handle(rays_res_mem), 0),
                                 placement(resource_none(), 0));
      CHECK(sink_contains("3 ray dispatch command(s) executed with state "
                          "arguments: 2 push words, incrementing constant "
                          "set"));
      CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE",
                                    had_verbose ? saved_verbose : NULL) != 0);
      d3d12_log_reset_for_test();
   }

   /* 表外的一例（目的偏移越界）由签名的拒绝一支判；这里核收下之后列表没有报错。 */
   CHECK(list_error_count() == errors_before);

   end_recording();
   core_table.pfnDestroyCommandSignature(exec_make_device(), hSig);
}

static void
case_execution(void)
{
   D3D12DDI_HROOTSIGNATURE hRsig;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HSTATEOBJECT_0054 hStateObject;
   unsigned i;

   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   exec_create_device();
   setup_exec_table();

   CHECK(create_buffer(arg_heap_mem, arg_res_mem, EXEC_BUFFER_WIDTH) == S_OK);
   CHECK(create_buffer(rays_heap_mem, rays_res_mem,
                       EXEC_RAYS_BUFFER_WIDTH) == S_OK);
   CHECK(create_buffer(count_heap_mem, count_res_mem, EXEC_BUFFER_WIDTH) == S_OK);
   for (i = 0; i < N_ELEMENTS(istat_buffer_widths); i++)
      CHECK(create_buffer(istat_heap_mem[i], istat_res_mem[i],
                          istat_buffer_widths[i]) == S_OK);

   hRsig = create_root_signature();
   hPso = create_pipeline(hRsig);

   /* 间接绘制的图形一支要一份真实的绘制状态。 */
   create_gfx_root_signature();
   create_gfx_vertex_shader();
   create_gfx_states();
   create_gfx_pipeline();

   /* 改列表状态的图形签名要一份带根参数与顶点输入的图形管线状态。 */
   istat_create_objects();

   /* 网格派发的间接执行要两份网格管线状态（零参数根签名与 R1 各一份）。 */
   create_mesh_objects(istat_rsig);

   /* 改列表状态的计算签名要一份计算根签名与同摘要的计算管线状态。 */
   istat_create_dispatch_objects();

   /* 间接光追派发要一份光追管线状态对象（探针库与两份根签名在上面建出）。 */
   hStateObject = create_rays_objects();

   case_exec_no_count(hRsig, hPso);
   case_exec_with_count(hRsig, hPso);
   case_exec_scratch_reuse(hRsig, hPso);
   case_exec_rejects(hRsig, hPso);
   case_exec_state_draw();
   case_exec_state_filters();
   case_exec_state_dispatch();
   case_exec_draw_signature(hRsig, hPso);
   case_exec_view_instancing();
   case_exec_untessellated_patch();
   case_exec_mesh_signature();
   case_exec_mesh_state();
   case_exec_rays_no_count(hStateObject, hRsig);
   case_exec_rays_with_count(hStateObject, hRsig);
   case_exec_rays_rejects(hStateObject, hRsig, hPso);
   case_exec_rays_state(hStateObject, hRsig);
   case_exec_rays_incr(hStateObject, hRsig);

   destroy_rays_objects(hStateObject);
   istat_destroy_dispatch_objects();
   istat_destroy_objects();
   destroy_mesh_objects();
   destroy_gfx_objects();
   destroy_pipeline();
   destroy_shader();
   destroy_root_signature();
   for (i = 0; i < N_ELEMENTS(istat_buffer_widths); i++)
      destroy_buffer(istat_heap_mem[i], istat_res_mem[i]);
   destroy_buffer(count_heap_mem, count_res_mem);
   destroy_buffer(rays_heap_mem, rays_res_mem);
   destroy_buffer(arg_heap_mem, arg_res_mem);
   exec_destroy_device();

   /* 建拆配平：设备上的着色器与管线状态计数归零。 */
   CHECK(exec_dev_mem.live[D3D12_DEVICE_LIVE_SHADER] == 0);
   CHECK(exec_dev_mem.live[D3D12_DEVICE_LIVE_PIPELINE_STATE] == 0);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   memset(&dev_mem, 0, sizeof(dev_mem));

   case_area();
   case_layout();
   case_private_size();
   case_argument_types();
   case_byte_stride();
   case_action_signatures();
   case_argument_count();
   case_action_rules();
   case_state_layout();
   case_state_create();
   case_state_rejects();
   case_root_signature_and_node_mask();
   case_create_destroy();
   case_null_args();
   case_caps_1088();
   case_execution();

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_indirect_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
