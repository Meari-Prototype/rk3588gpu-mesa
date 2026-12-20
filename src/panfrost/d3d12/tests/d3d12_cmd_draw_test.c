/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 输入装配与动态状态的单测（meson test，套件 d3d12，名称按被测模块的文档号；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口 pfnIaSetTopology（命令列表表下标 24）、pfnRsSetViewports（25）、
 * pfnRsSetScissorRects（26）、pfnOmSetBlendFactor（27）、pfnOmSetStencilRef
 * （28）、pfnIASetIndexBuffer（45）、pfnIASetVertexBuffers（46）与
 * pfnOMSetDepthBounds（51）经 d3d12_ddi_area_memory 与
 * d3d12_ddi_area_command_lists 装表之后调用，两类绘制
 * （pfnDrawInstanced 下标 2、pfnDrawIndexedInstanced 下标 3）还经描述符、管线、
 * 根签名与纹理四个区装表（用例要建根签名、状态对象、着色器与渲染目标的视图），
 * 与运行时走的是同一条路。设备、提交缓冲、命令池、录制器与命令列表都用假后端与假
 * 运行时建出；八个入口都只存状态不写命令缓冲（模块文档
 * rk3588gpu-win/docs/d3d12/draw/draws/testing.md 与 rk3588gpu-win/docs/d3d12/draw/dynamic-state/testing.md）。
 * 地址换算的缓冲用内存区建出的提交缓冲（假后端交回的地址从 TEST_GPU_ADDRESS
 * 起，缓冲建成时登记进设备的查找表）。用例与模块文档的"电脑上的检查"逐条
 * 对应：
 *   1. 按区填表：八项都非空；访问器在空指针与没有建出的对象上回空；没有存过
 *      参数的列表的状态是空（绘制一侧按全脏对待）。
 *   2. 拓扑：4 存为已设；0 记未设；表外的 100 与 0xFFFF 存原值（分类与拒绝
 *      在刷新与绘制一侧，规则头的逐值核对在 d3d12_draw_rules_test.c）。
 *   3. 索引缓冲：R16_UINT 与 R32_UINT 换成后端表的两个索引类型、偏移是地址
 *      减登记区间的起点；大小截到登记的区间之内；R8_UINT、UNKNOWN 与表外值
 *      照 vkd3d-proton 按 16 位绑定，写一行格式取值（只写第一次）；0 大小的
 *      视图、空视图与地址 0 解除；查不到的地址写一行原因、解除。
 *   4. 顶点缓冲：起始槽 0 的两个视图逐槽核对（缓冲、偏移、大小、步长）；起
 *      始槽 31 存最后一个槽；起始槽 32 写原因、忽略；起始槽 31 配个数 2 写原
 *      因、只存槽 31；起始槽 31 配个数 0xFFFFFFFF（32 位加法回绕的边界）写
 *      原因、只存槽 31；个数 0 什么也不存；数组为空写原因；地址 0 的视图与
 *      查不到的地址解除该槽。
 *   5. 视口：个数 1 存换算后的取值（Y 翻转、深度钳位、宽 0 写 1×0、高 0 与
 *      负高）；个数 2 存两个；个数 0 记未设；数组为空写原因。
 *   6. 裁剪框：个数 1 存折算后的偏移与宽高（倒置折 0、负坐标按补码存）；个
 *      数 2 存两个；个数 0 记未设；数组为空写原因。
 *   7. 混合系数与模板参考值：四个浮点照存；空指针写原因、已存的值不动；参
 *      考值照存。
 *   8. 刷新：状态没有分配按缺省（混合系数 1、1、1、1、模板参考值正反两面 0、
 *      深度偏移 0，视口与裁剪框没有可设的）；存四类后刷新逐类一次、参数与命
 *      令缓冲逐字段核对、脏位清掉；再刷新没有调用；只脏一类只发一类；个数 0
 *      的类不发。
 *   9. 脏位：只存拓扑时脏位只有拓扑一位；设管线状态把全部位都置上（置脏的
 *      那一处）；状态没有分配时设管线状态不分配状态。
 *  10. 状态门：已建（没有复位）、已关闭与没有建出的列表被拒，状态与后端都
 *      不动；复位把状态清零、写缺省（混合系数 1、1、1、1）、全部脏位置上、
 *      内存保留（同一指针）。
 *  11. 关闭：设置之后关闭成功（本入口不写命令缓冲，关闭的全局屏障照录）。
 *  12. 两类绘制按固定次序刷新：开通道、管线状态与两段着色器、拓扑
 *      与条带切断、顶点与索引缓冲、动态状态、只读 DSV 下的写入、图形根参数上
 *      传、录绘制，逐条核对参数（顶点数与实例数、首顶点与首实例、索引数与顶
 *      点偏移）。
 *  13. 重交记账：同一管线状态再画只录绘制；换管线状态重交两段着色器与图形状
 *      态并按脏位重刷；关闭时命令缓冲正常结束（`cmd:cmdbuf_end` 一次、状态是
 *      已关闭），复位取用新命令缓冲后记账清空。
 *  14. 个数为 0 的绘制什么也不做（顶点数或实例数任一为 0），之后一次真实绘制
 *      仍然录。
 *  15. 只读 DSV：深度与模板都只读时深度写关、模板写掩码为 0；换成可写 DSV
 *      时通道按绑定重开、写入按派生的值重设一次。
 *  16. 渲染目标格式与管线状态不符只写一行、仍然绘制（D3D12 规定为未定义），
 *      行里是管线状态声明的格式；没有像素着色器的管线状态不比对，声明与绑定
 *      不同时只在详细开关下写一行说明，同一管线状态只写一次。
 *  17. 拒绝：没有管线状态、不是图形管线状态、没有图形根签名、根签名摘要不
 *      符、拓扑未设、表外、与管线状态的拓扑类型不符（含补片拓扑配非细分管线
 *      状态、带邻接的线配三角形管线状态）、带邻接的拓扑而内部设备没有启用
 *      geometryShader、带索引绘制没有索引缓冲、视口个数 0、裁剪框个数 0、附
 *      件采样数不符；每一类都写原因、跳过、没有后端调用、列表留在录制态。
 *      带邻接的三角形列表与三角形带配三角形管线状态仍然绘制，拓扑以 Vulkan
 *      的 TRIANGLE_LIST_WITH_ADJACENCY（8）与 TRIANGLE_STRIP_WITH_ADJACENCY
 *      （9）交给后端。
 *  18. 后端失败：开通道失败按后端失败处理（报一次 HRESULT、列表进出错态、不
 *      录绘制）。
 *  19. 条带切断随索引格式重算：同一份管线状态（`IBStripCutValue` 是 0xFFFF、
 *      三角形带）先做非索引绘制（重启关、不写原因），再绑 16 位索引做带索引
 *      绘制（拓扑一步以 restart=true 再调一次）。
 *  20. 三段管线状态的绑定：设带几何段的管线状态后绘制一次，绑定记录的几何句柄
 *      等于对象的几何句柄，另外两段与两段管线状态的用例同口径。
 *  21. 视口与裁剪框的有效上限：设 16 个存 16 个、刷新交后端 16 个且第 16 个
 *      取值正确（后端记录只存前 4 项，第 16 个按状态核对）；设 17 个只存前 16
 *      个并写一行原因；假后端图形能力换成 multiViewport 未启用时设 2 个只存 1
 *      个，写一行含 multiViewport 的原因。
 *  22. 零绑定的绘制：管线状态的顶点着色器有两项用户输入而布局只提供第一项
 *      （寄存器 1 挂到零绑定槽 1），应用在槽 1 绑了缓冲时绘制把零绑定绑成设
 *      备级全零顶点缓冲（偏移 0、大小 D3D12_ZERO_VERTEX_BUFFER_SIZE、步长 0），
 *      槽 0 正常。
 *  23. 绘制前的属性格式与偏移替换及全零缓冲：引用到未绑定槽的属性在设图形状
 *      态之后、绑顶点缓冲之前经 cmd_set_vertex_attribute_formats 换成取零格式
 *      且字节偏移置 0，未绑定槽绑设备级全零顶点缓冲；替换集合不变时不再调、缩
 *      小时恢复原格式与原偏移（含超过全零缓冲大小的大 AlignedByteOffset）、管
 *      线状态重交之后重交一次；新建列表先调 pfnSetPipelineState 且不调
 *      pfnIASetVertexBuffers 直接绘制时，未绑定槽与零绑定槽同样绑上全零缓冲，
 *      同一管线紧接再画不重复绑定；覆盖开发板实测的 input_unbnd_vs 元素表；整
 *      数属性取 _UINT 的取零格式；零绑定以外的槽都绑上没有替换；后端替换失败、
 *      建设备时全零缓冲分配失败与绘制时设备缺全零缓冲各写一行原因并按失败处理。
 *  24. 细分管线状态的绘制：设带外壳与域的管线状态与 `3_CONTROL_POINT_PATCHLIST`
 *      后绘制一次，后端记录拓扑 10（补丁列表）、重启假、补丁控制点数 3、绑定
 *      的外壳与域句柄等于对象的；同一状态再画一次不重设控制点数；换成
 *      `4_CONTROL_POINT_PATCHLIST`（外壳声明 3）画一次：控制点数 4、写一行
 *      "the draw uses the topology" 的原因、绘制仍然录；三角列表配细分管线状
 *      态被跳过一次并写原因；Bundle 里设补丁拓扑后绘制，回放的记录与直接录制
 *      相同。
 *  25. 流输出：`pfnSOSetTargets` 只存状态、不调后端；带流输出的管线状态第一次
 *      绘制时绑四个槽（未绑的槽传空）并带计数缓冲开始，同一状态再画只录绘制；
 *      通道将关时结束在结束通道之前，结束用的是开始时的计数缓冲。换成没有流
 *      输出的管线状态时结束在绑着色器之前、之后不开始，换回来重新绑与重新开
 *      始。活动时设目标立即结束、下一次绘制按新绑定开始；`pViews` 为空解除这
 *      一段槽。越出四个槽、地址不对齐、地址查不到、`BufferFilledSizeLocation`
 *      为 0、大小越过堆末尾各写一行原因，截断后的大小到达后端。
 *  26. 深度偏移与参考值两面的刷新：换管线状态后的第一次绘制按管线状态的三值
 *      设一次、同一管线状态再画不设；全 0 的管线状态关开关；钳位单独非 0 时
 *      开关关；开发板实测的 DepthBias=-4194304（D3D9On12 把 -0.25 换算到 D24）
 *      按原值交、开关开；`pfnOmSetStencilRef` 交两面相同的值，复位后两面 0。
 *  27. 三个动态状态入口：`pfnOmSetFrontAndBackStencilRef` 存两面的值、
 *      `pfnRSSetDepthBias` 存三值与"设过"、`pfnIASetIndexBufferStripCutValue`
 *      存原值（表外取值写一次原因、照存）；`pfnSetPipelineState` 把两项"设过"
 *      清为假。
 *  28. 深度偏移与条带切断的列表值：`RSSetDepthBias` 之后取列表的值、再设同一
 *      个管线状态回到管线状态的值；条带切断按八行（管线状态
 *      值、列表值、拓扑、索引位宽 → 重启与不符），换管线状态清掉列表的值。
 *  29. 绘制时交出强制采样数：依次用 ForcedSampleCount 0、4、4、0 的管线状态在
 *      同一组渲染目标上绘制，开通道一次、因取值变化结束并重开两次（加载方式
 *      LOAD），假后端收到的取值是 4 与 0（0 与命令缓冲里已有的取值相同）。
 *  30. 深度范围：缺省、倒置原值、PSO 开关、无 DSV 的恒通过范围与完整绘制路径；
 *      复位回到 0/1，新增脏位是 0x100。
 *  31. 网格绘制（pfnDispatchMesh，下标 67）：九组组数（录一次、不发、拒绝）；
 *      录下的一次网格绘制三个组数原样交给后端，网格
 *      管线不设拓扑、不绑顶点与索引缓冲、不替换属性格式；非网格管线与没有管线
 *      状态各写原因丢弃；根参数上传的阶段掩码网格 0xdf、顶点 0x1f；谓词区间包住
 *      一次网格绘制。
 */
// 文档：D12-DRAW-DRAW

#include "d3d12_adapter.h"

#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_cmd_draw.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_cmd_rt.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_draw_rules.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_element_layout.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_format_support.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_pipeline_gfx.h"
#include "d3d12_policy.h"
#include "d3d12_resource.h"
#include "d3d12_root_signature.h"
#include "d3d12_shader.h"
#include "d3d12_state_objects.h"
#include "d3d12_texture.h"
#include "d3d12_texture_view.h"
#include "d3d12_va_map.h"

/* 拓扑换算的七个取值与 Vulkan 的 VkPrimitiveTopology 相对值逐项相等（点 0、
 * 线列表 1、线带 2、三角列表 3、三角带 4、三角扇 5、补丁列表 10）。本文件不引
 * Vulkan 头，按 include/vulkan/vulkan_core.h 的 VkPrimitiveTopology 定义写死
 * 核对（VK_PRIMITIVE_TOPOLOGY_POINT_LIST 到 VK_PRIMITIVE_TOPOLOGY_PATCH_LIST）。 */
_Static_assert(D3D12_DRAW_TOPOLOGY_VK_POINT_LIST == 0, "Vulkan point list is 0");
_Static_assert(D3D12_DRAW_TOPOLOGY_VK_LINE_LIST == 1, "Vulkan line list is 1");
_Static_assert(D3D12_DRAW_TOPOLOGY_VK_LINE_STRIP == 2, "Vulkan line strip is 2");
_Static_assert(D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_LIST == 3,
               "Vulkan triangle list is 3");
_Static_assert(D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_STRIP == 4,
               "Vulkan triangle strip is 4");
_Static_assert(D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_FAN == 5,
               "Vulkan triangle fan is 5");
_Static_assert(D3D12_DRAW_TOPOLOGY_VK_PATCH_LIST == 10,
               "Vulkan patch list is 10");

/* 放行门固定放行、能力回答的两个实验开关取缺省（d3d12_cmd_rt_test.c 同一
 * 写法）：OpenAdapter12 走真入口，不读这台电脑的开关与名单。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12cmddrawtest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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

/* ---- 日志收集（拒绝原因写在断言里核对） ------------------------------------ */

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

/* 一段文本在收集的日志里出现的次数（"同一原因只写第一次"的核对用）。 */
static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int count = 0;
   size_t n = strlen(sub);

   while ((p = strstr(p, sub)) != NULL) {
      count++;
      p += n;
   }
   return count;
}

/* 一段内存是不是全零（缓冲销毁后资源对象回到零值）。 */
static int
mem_is_zero(const void *mem, size_t size)
{
   const uint8_t *p = (const uint8_t *)mem;
   size_t i;

   for (i = 0; i < size; i++) {
      if (p[i] != 0)
         return 0;
   }
   return 1;
}

/* ---- 设备、适配器与表 ------------------------------------------------------ */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;
static D3D12DDIARG_OPENADAPTER open_args;

/* 运行时给的私有内存：一块提交缓冲的堆与资源、池、录制器与列表。列表内嵌根
 * 参数的三份状态与输入装配的状态指针，给足。 */
static uint64_t heap_mem[128];
/* 资源私有内存的测试缓冲：长度随 d3d12_resource_private_size() 变化（取 96 个 uint64_t）。 */
static uint64_t res_mem[96];
static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];
static uint64_t list_mem[320];

/* 假后端交回的地址堆起点（缓冲建成时把 [address, address+65536) 登记进查找
 * 表，与 d3d12_resource_test.c 的实测形状一致）。 */
#define TEST_GPU_ADDRESS 0x102000000ull
#define TEST_BUFFER_SIZE 65536u

/* 每个用例从空记录开始：日志按用例单独清空后核对原因行。 */
static void
prepare(void)
{
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_core_alloc_hr(&rt, S_OK);
   d3d12_fake_rt_set_core_deallocate_hr(&rt, S_OK);
   d3d12_fake_backend_fail_memory_import(S_OK);
   d3d12_fake_backend_fail_buffer_create(S_OK);
   sink_reset();
}

static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = &dev_mem;
   return hDevice;
}

static void
create_device(void)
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

   memset(&dev_mem, 0, sizeof(dev_mem));
   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = &rt;
   /* 开发板实测的 Interface 与 Version（模块文档 loading/device/）。 */
   args.Interface = 0x000C0050;
   args.Version = 0x006E0000;
   args.pKTCallbacks = &rt.kt_cbs;
   args.hDrvDevice.pDrvPrivate = &dev_mem;
   args.p12UMCallbacks_0062 = &rt.um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   if (FAILED(d3d12_device_create(open_args.hAdapter, &args))) {
      fprintf(stderr, "FAIL: cannot create the test device\n");
      fails++;
   }
}

static void
destroy_device(void)
{
   D3D12DDI_HDEVICE hDevice = make_device();

   d3d12_device_destroy(hDevice);
   rt.funcs.pfnCloseAdapter(open_args.hAdapter);
}

static void
setup_table(void)
{
   struct d3d12_ddi_tables table_list;

   memset(&core_table, 0, sizeof(core_table));
   memset(&cl_table, 0, sizeof(cl_table));
   memset(&table_list, 0, sizeof(table_list));
   table_list.device_core = &core_table;
   table_list.command_list = &cl_table;
   d3d12_ddi_area_memory(&table_list);
   d3d12_ddi_area_descriptors(&table_list);
   d3d12_ddi_area_pipelines(&table_list);
   d3d12_ddi_area_root_signature(&table_list);
   d3d12_ddi_area_textures(&table_list);
   d3d12_ddi_area_command_lists(&table_list);
}

/* ---- 提交缓冲 -------------------------------------------------------------- */

static const D3D12DDI_CLEAR_VALUES board_clear_values = {
   .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
   .Color = { 1.0f, 2.0f, 3.0f, 4.0f },
};

static HRESULT
create_buffer(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_mem, 0, sizeof(heap_mem));
   memset(res_mem, 0, sizeof(res_mem));
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = TEST_BUFFER_SIZE;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;
   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_BUFFER;
   desc.Width = TEST_BUFFER_SIZE;
   desc.Height = 1;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_UNKNOWN;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)(uintptr_t)0x40000741u;
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &desc, &board_clear_values,
      session, hResource);
}

static void
destroy_buffer(void)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hResource.pDrvPrivate = res_mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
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
   return core_table.pfnCreateCommandPool(make_device(), &args, hPool);
}

static void
destroy_pool(void)
{
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool_mem;
   core_table.pfnDestroyCommandPool(make_device(), hPool);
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
   return core_table.pfnCreateCommandRecorder(make_device(), &args, hRecorder);
}

static void
destroy_recorder(void)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;

   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   core_table.pfnDestroyCommandRecorder(make_device(), hRecorder);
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
   core_table.pfnCommandRecorderSetCommandPoolAsTarget(make_device(), hRecorder,
                                                       hPool);
}

static D3D12DDI_HCOMMANDLIST
list_handle(void)
{
   D3D12DDI_HCOMMANDLIST h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = list_mem;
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
   CHECK(core_table.pfnCreateCommandList(make_device(), &args, list_handle(),
                                         hRTList) == S_OK);
}

static void
destroy_list(void)
{
   core_table.pfnDestroyCommandList(make_device(), list_handle());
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

/* 列表当前的状态指针（const）。 */
static const struct d3d12_cmd_draw_state *
state_ptr(void)
{
   return d3d12_cmd_list_draw_state((const struct d3d12_cmd_list *)list_mem);
}

/* 列表当前的状态指针（可写，刷新用例交 d3d12_cmd_draw_flush_dynamic）。 */
static struct d3d12_cmd_draw_state *
state_rw_ptr(void)
{
   return d3d12_cmd_list_draw_state_rw((struct d3d12_cmd_list *)list_mem);
}

/* 状态是不是还没分配（存过参数之后不再是空）。 */
static int
state_absent(void)
{
   return state_ptr() == NULL;
}

/* 当前命令缓冲：复位取用时后端交回的那一个（最近一条取用记录）。
 * （d3d12_cmd_pass_test.c 的同名助手同一写法。） */
static void *
acquired_cmdbuf(void)
{
   int n = d3d12_fake_backend_cmd_call_count();
   int i;

   for (i = n - 1; i >= 0; i--) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call != NULL && strcmp(call->name, "cmd:cmdbuf_acquire") == 0)
         return call->cmdbuf;
   }
   return NULL;
}

/* 假后端绘制记录里某一项的条数（draw:set_viewports 等十五项的名字）。 */
static int
draw_count(const char *name)
{
   int n = d3d12_fake_backend_draw_call_count();
   int count = 0;
   int i;

   for (i = 0; i < n; i++) {
      const struct d3d12_fake_backend_draw_call *call =
         d3d12_fake_backend_draw_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         count++;
   }
   return count;
}

/* 假后端绘制记录里某一项的最近一条；没有时返回 NULL。 */
static const struct d3d12_fake_backend_draw_call *
draw_last(const char *name)
{
   int n = d3d12_fake_backend_draw_call_count();
   int i;

   for (i = n - 1; i >= 0; i--) {
      const struct d3d12_fake_backend_draw_call *call =
         d3d12_fake_backend_draw_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         return call;
   }
   return NULL;
}

/* ---- 用例 ------------------------------------------------------------------ */

static void
case_table_entry(void)
{
   CHECK(cl_table.pfnIaSetTopology != NULL);
   CHECK(cl_table.pfnRsSetViewports != NULL);
   CHECK(cl_table.pfnRsSetScissorRects != NULL);
   CHECK(cl_table.pfnOmSetBlendFactor != NULL);
   CHECK(cl_table.pfnOmSetStencilRef != NULL);
   CHECK(cl_table.pfnIASetIndexBuffer != NULL);
   CHECK(cl_table.pfnIASetVertexBuffers != NULL);
   CHECK(cl_table.pfnOMSetDepthBounds == d3d12_cmd_list_om_set_depth_bounds);
   /* 三个动态状态入口（70～72）由本模块装表。 */
   CHECK(cl_table.pfnOmSetFrontAndBackStencilRef ==
         d3d12_cmd_list_om_set_front_and_back_stencil_ref);
   CHECK(cl_table.pfnRSSetDepthBias == d3d12_cmd_list_rs_set_depth_bias);
   CHECK(cl_table.pfnIASetIndexBufferStripCutValue ==
         d3d12_cmd_list_ia_set_index_buffer_strip_cut_value);
   /* 访问器在空指针与没有建出的对象上回空。 */
   CHECK(d3d12_cmd_list_draw_state(NULL) == NULL);
   CHECK(d3d12_cmd_list_draw_state_rw(NULL) == NULL);
   {
      /* 没有建出的对象：一段清过零的私有内存（魔数不是建成值）。 */
      uint64_t bogus_mem[4];

      memset(bogus_mem, 0, sizeof(bogus_mem));
      CHECK(d3d12_cmd_list_draw_state((const struct d3d12_cmd_list *)
                                         bogus_mem) == NULL);
      CHECK(d3d12_cmd_list_draw_state_rw((struct d3d12_cmd_list *)bogus_mem) ==
            NULL);
   }
   /* 没有存过参数的列表的状态是空。 */
   CHECK(state_absent());
}

static void
case_topology(void)
{
   create_list();
   /* 已建（没有复位）被拒。 */
   cl_table.pfnIaSetTopology(list_handle(),
                             (D3D12DDI_PRIMITIVE_TOPOLOGY)4);
   CHECK(state_absent());

   reset_list();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)4);
   CHECK(state_ptr() != NULL);
   CHECK(state_ptr()->topology_set == true);
   CHECK(state_ptr()->topology == 4);
   CHECK(state_ptr()->dirty == D3D12_CMD_DRAW_DIRTY_TOPOLOGY);

   /* 0 是未定义：记未设。 */
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)0);
   CHECK(state_ptr()->topology_set == false);
   CHECK(state_ptr()->topology == 0);

   /* 表外的取值存原值（分类与拒绝在刷新与绘制一侧）。 */
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)100);
   CHECK(state_ptr()->topology_set == true);
   CHECK(state_ptr()->topology == 100);
   cl_table.pfnIaSetTopology(list_handle(),
                             (D3D12DDI_PRIMITIVE_TOPOLOGY)0xFFFF);
   CHECK(state_ptr()->topology == 0xFFFF);
   sink_reset();
   destroy_list();
}

static void
case_index_buffer(void)
{
   D3D12DDI_INDEX_BUFFER_VIEW view;

   create_list();
   reset_list();

   /* R16_UINT：偏移是地址减登记区间的起点，类型是后端表的 0。 */
   memset(&view, 0, sizeof(view));
   view.BufferLocation = TEST_GPU_ADDRESS + 16;
   view.SizeInBytes = 1024;
   view.Format = DXGI_FORMAT_R16_UINT;
   cl_table.pfnIASetIndexBuffer(list_handle(), &view);
   CHECK(state_ptr() != NULL);
   CHECK(state_ptr()->index_set == true);
   CHECK(state_ptr()->index_buffer != NULL);
   CHECK(state_ptr()->index_offset == 16);
   CHECK(state_ptr()->index_size == 1024);
   CHECK(state_ptr()->index_type == D3D12_DRAW_INDEX_TYPE_UINT16);
   CHECK((state_ptr()->dirty & D3D12_CMD_DRAW_DIRTY_INDEX_BUFFER) != 0);

   /* R32_UINT：类型是后端表的 1。 */
   view.Format = DXGI_FORMAT_R32_UINT;
   view.BufferLocation = TEST_GPU_ADDRESS;
   cl_table.pfnIASetIndexBuffer(list_handle(), &view);
   CHECK(state_ptr()->index_type == D3D12_DRAW_INDEX_TYPE_UINT32);
   CHECK(state_ptr()->index_offset == 0);

   /* 大小截到登记的区间之内：地址 65500 起 1024 字节，只剩 36 字节。 */
   view.Format = DXGI_FORMAT_R16_UINT;
   view.BufferLocation = TEST_GPU_ADDRESS + 65500;
   view.SizeInBytes = 1024;
   cl_table.pfnIASetIndexBuffer(list_handle(), &view);
   CHECK(state_ptr()->index_size == 36);

   /* 表外格式三组（R8_UINT、"未指定"的 UNKNOWN 与表外值 200）：照
    * vkd3d-proton 按 16 位绑定，第一次写一行格式取值，之后只计数。 */
   sink_reset();
   view.BufferLocation = TEST_GPU_ADDRESS;
   view.SizeInBytes = 512;
   view.Format = DXGI_FORMAT_R8_UINT;
   cl_table.pfnIASetIndexBuffer(list_handle(), &view);
   CHECK(sink_contains("pDesc->Format=62 is not DXGI_FORMAT_R16_UINT (57) or "
                       "DXGI_FORMAT_R32_UINT (42), the indices are read as "
                       "16-bit"));
   CHECK(state_ptr()->index_set == true);
   CHECK(state_ptr()->index_size == 512);
   CHECK(state_ptr()->index_type == D3D12_DRAW_INDEX_TYPE_UINT16);
   view.Format = DXGI_FORMAT_R32_UINT;
   cl_table.pfnIASetIndexBuffer(list_handle(), &view);
   CHECK(state_ptr()->index_type == D3D12_DRAW_INDEX_TYPE_UINT32);
   view.Format = DXGI_FORMAT_UNKNOWN;
   cl_table.pfnIASetIndexBuffer(list_handle(), &view);
   CHECK(state_ptr()->index_set == true);
   CHECK(state_ptr()->index_type == D3D12_DRAW_INDEX_TYPE_UINT16);
   view.Format = (DXGI_FORMAT)200;
   cl_table.pfnIASetIndexBuffer(list_handle(), &view);
   CHECK(state_ptr()->index_type == D3D12_DRAW_INDEX_TYPE_UINT16);
   CHECK(sink_count("the indices are read as 16-bit") == 1);

   /* 0 大小：照 vkd3d-proton 解除，随后的带索引绘制读不到前一个绑定。 */
   sink_reset();
   view.Format = DXGI_FORMAT_R16_UINT;
   view.SizeInBytes = 0;
   state_rw_ptr()->dirty = 0;
   cl_table.pfnIASetIndexBuffer(list_handle(), &view);
   CHECK(state_ptr()->index_set == false);
   CHECK(state_ptr()->index_buffer == NULL);
   CHECK(state_ptr()->index_size == 0);
   CHECK(state_ptr()->dirty == D3D12_CMD_DRAW_DIRTY_INDEX_BUFFER);
   CHECK(!sink_contains("rejected") && !sink_contains("ignored"));

   /* 再绑回一个有效视图，供下面的解除用例。 */
   view.SizeInBytes = 512;
   view.BufferLocation = TEST_GPU_ADDRESS;
   cl_table.pfnIASetIndexBuffer(list_handle(), &view);
   CHECK(state_ptr()->index_set == true);

   /* 空视图与地址 0：解除。 */
   cl_table.pfnIASetIndexBuffer(list_handle(), NULL);
   CHECK(state_ptr()->index_set == false);
   CHECK(state_ptr()->index_buffer == NULL);
   view.SizeInBytes = 512;
   view.BufferLocation = 0;
   cl_table.pfnIASetIndexBuffer(list_handle(), &view);
   CHECK(state_ptr()->index_set == false);

   /* 查不到的地址：写一行原因、解除。 */
   sink_reset();
   view.BufferLocation = TEST_GPU_ADDRESS + 131072;
   cl_table.pfnIASetIndexBuffer(list_handle(), &view);
   CHECK(sink_contains("is not inside any created buffer"));
   CHECK(state_ptr()->index_set == false);

   sink_reset();
   destroy_list();
}

static void
case_vertex_buffers(void)
{
   D3D12DDI_VERTEX_BUFFER_VIEW views[2];

   create_list();
   reset_list();

   /* 起始槽 0 的两个视图：逐槽核对缓冲、偏移、大小与步长。 */
   memset(views, 0, sizeof(views));
   views[0].BufferLocation = TEST_GPU_ADDRESS + 64;
   views[0].SizeInBytes = 2048;
   views[0].StrideInBytes = 20;
   views[1].BufferLocation = TEST_GPU_ADDRESS + 4096;
   views[1].SizeInBytes = 512;
   views[1].StrideInBytes = 32;
   cl_table.pfnIASetVertexBuffers(list_handle(), 0, 2, views);
   CHECK(state_ptr() != NULL);
   CHECK(state_ptr()->vb[0].buffer != NULL);
   CHECK(state_ptr()->vb[0].offset == 64);
   CHECK(state_ptr()->vb[0].size == 2048);
   CHECK(state_ptr()->vb[0].stride == 20);
   CHECK(state_ptr()->vb[1].buffer != NULL);
   CHECK(state_ptr()->vb[1].offset == 4096);
   CHECK(state_ptr()->vb[1].size == 512);
   CHECK(state_ptr()->vb[1].stride == 32);
   CHECK((state_ptr()->dirty & D3D12_CMD_DRAW_DIRTY_VERTEX_BUFFERS) != 0);

   /* 大小截到登记的区间之内：地址 65000 起 4096 字节，只剩 536 字节。 */
   views[0].BufferLocation = TEST_GPU_ADDRESS + 65000;
   views[0].SizeInBytes = 4096;
   cl_table.pfnIASetVertexBuffers(list_handle(), 0, 1, views);
   CHECK(state_ptr()->vb[0].size == 536);
   CHECK(state_ptr()->vb[0].stride == 20);

   /* 起始槽 31：存最后一个槽。 */
   cl_table.pfnIASetVertexBuffers(list_handle(), 31, 1, views);
   CHECK(state_ptr()->vb[31].buffer != NULL);
   CHECK(state_ptr()->vb[31].offset == 65000);
   CHECK(state_ptr()->vb[30].buffer == NULL);

   /* 起始槽 32 与个数越界：写原因；越界只存放进 32 槽的部分。 */
   sink_reset();
   cl_table.pfnIASetVertexBuffers(list_handle(), 32, 1, views);
   CHECK(sink_contains("is at or above the limit"));
   cl_table.pfnIASetVertexBuffers(list_handle(), 31, 2, views);
   CHECK(sink_contains("exceeds the limit"));
   CHECK(state_ptr()->vb[31].buffer != NULL);
   CHECK(state_ptr()->vb[31].offset == 65000);

   /* 起始槽 31 配个数的最大值 0xFFFFFFFF：32 位加法回绕（31 加 0xFFFFFFFF
    * 得 30），判定改按减法算不回绕，只存槽 31；按加法判时个数保持原值，循环
    * 逐槽读越出两个视图的数组。 */
   sink_reset();
   cl_table.pfnIASetVertexBuffers(list_handle(), 31, 0xFFFFFFFFu, views);
   CHECK(sink_contains("exceeds the limit"));
   CHECK(state_ptr()->vb[31].buffer != NULL);
   CHECK(state_ptr()->vb[31].offset == 65000);
   CHECK(state_ptr()->vb[30].buffer == NULL);

   /* 个数 0：什么也不存、不写原因。 */
   sink_reset();
   cl_table.pfnIASetVertexBuffers(list_handle(), 0, 0, NULL);
   CHECK(!sink_contains("rejected") && !sink_contains("invalid argument"));

   /* 数组为空但个数大于 0：写原因、状态不动。 */
   cl_table.pfnIASetVertexBuffers(list_handle(), 0, 1, NULL);
   CHECK(sink_contains("pViews is NULL"));
   CHECK(state_ptr()->vb[0].size == 536);

   /* 地址 0 与查不到的地址：该槽解除。 */
   sink_reset();
   views[1].BufferLocation = 0;
   cl_table.pfnIASetVertexBuffers(list_handle(), 0, 2, views);
   CHECK(state_ptr()->vb[0].buffer != NULL);
   CHECK(state_ptr()->vb[1].buffer == NULL);
   views[1].BufferLocation = TEST_GPU_ADDRESS + 131072;
   cl_table.pfnIASetVertexBuffers(list_handle(), 0, 2, views);
   CHECK(sink_contains("is not inside any created buffer"));
   CHECK(state_ptr()->vb[1].buffer == NULL);

   sink_reset();
   destroy_list();
}

/* ---- 动态状态四项 ---------------------------------------------------------- */

/* 视口：个数 1 存换算后的取值（Y 翻转、深度钳位）；宽 0 写 1×0；高 0 与负高
 * 按翻转；深度 NaN 归 0；个数 2、16 与 17 大于上限写一次原因、只存第一个；
 * 数组为空写原因、已存的值不动；个数 0 记未设。 */
static void
case_dynamic_viewports(void)
{
   D3D12DDI_VIEWPORT vps[2];

   create_list();
   reset_list();

   /* 个数 1：换算后的取值逐字段（y 取 TopLeftY 加 Height、高度取负，深度
    * 越出 [0, 1] 的钳进范围）。 */
   memset(vps, 0, sizeof(vps));
   vps[0].TopLeftX = 10.0f;
   vps[0].TopLeftY = 20.0f;
   vps[0].Width = 30.0f;
   vps[0].Height = 40.0f;
   vps[0].MinDepth = -0.5f;
   vps[0].MaxDepth = 1.5f;
   cl_table.pfnRsSetViewports(list_handle(), 1, vps);
   CHECK(state_ptr() != NULL);
   CHECK(state_ptr()->viewport_count == 1);
   CHECK(state_ptr()->viewport[0].x == 10.0f);
   CHECK(state_ptr()->viewport[0].y == 60.0f);
   CHECK(state_ptr()->viewport[0].width == 30.0f);
   CHECK(state_ptr()->viewport[0].height == -40.0f);
   CHECK(state_ptr()->viewport[0].min_depth == 0.0f);
   CHECK(state_ptr()->viewport[0].max_depth == 1.0f);
   CHECK(state_ptr()->dirty ==
         (D3D12_CMD_DRAW_DIRTY_VIEWPORTS | D3D12_CMD_DRAW_DIRTY_SCISSORS));

   /* 宽 0 写 1×0（照 VKD）。 */
   vps[0].Width = 0.0f;
   cl_table.pfnRsSetViewports(list_handle(), 1, vps);
   CHECK(state_ptr()->viewport[0].width == 1.0f);
   CHECK(state_ptr()->viewport[0].height == 0.0f);
   CHECK(state_ptr()->viewport[0].y == 60.0f);

   /* 高 0 与负高：y 取 TopLeftY 加 Height、高度取负（负高 y = 20 + (-40)）。 */
   vps[0].Width = 30.0f;
   vps[0].Height = 0.0f;
   cl_table.pfnRsSetViewports(list_handle(), 1, vps);
   CHECK(state_ptr()->viewport[0].y == 20.0f);
   CHECK(state_ptr()->viewport[0].height == 0.0f);
   vps[0].Height = -40.0f;
   cl_table.pfnRsSetViewports(list_handle(), 1, vps);
   CHECK(state_ptr()->viewport[0].y == -20.0f);
   CHECK(state_ptr()->viewport[0].height == 40.0f);

   /* 深度 NaN 归 0。 */
   vps[0].Height = 40.0f;
   vps[0].MinDepth = (float)NAN;
   vps[0].MaxDepth = (float)NAN;
   cl_table.pfnRsSetViewports(list_handle(), 1, vps);
   CHECK(state_ptr()->viewport[0].min_depth == 0.0f);
   CHECK(state_ptr()->viewport[0].max_depth == 0.0f);

   /* 个数 2：两个都存（有效上限的 16 与 17 个见 case_dynamic_viewport_limit）。 */
   vps[0].MinDepth = 0.0f;
   vps[0].MaxDepth = 1.0f;
   vps[1].TopLeftX = 99.0f;
   sink_reset();
   cl_table.pfnRsSetViewports(list_handle(), 2, vps);
   CHECK(!sink_contains("exceeds the limit"));
   CHECK(state_ptr()->viewport_count == 2);
   CHECK(state_ptr()->viewport[0].x == 10.0f);
   CHECK(state_ptr()->viewport[1].x == 99.0f);

   /* 数组为空但个数大于 0：写原因、忽略（已存的值不动）。 */
   sink_reset();
   cl_table.pfnRsSetViewports(list_handle(), 1, NULL);
   CHECK(sink_contains("pViewports is NULL"));
   CHECK(state_ptr()->viewport_count == 2);
   CHECK(state_ptr()->viewport[1].x == 99.0f);

   /* 个数 0：记未设，不写原因。 */
   sink_reset();
   cl_table.pfnRsSetViewports(list_handle(), 0, NULL);
   CHECK(!sink_contains("rejected") && !sink_contains("invalid argument"));
   CHECK(state_ptr()->viewport_count == 0);
   CHECK((state_ptr()->dirty & D3D12_CMD_DRAW_DIRTY_VIEWPORTS) != 0);

   sink_reset();
   destroy_list();
}

/* 裁剪框：RECT 折成非负的偏移与宽高（负坐标钳到 0 并缩短宽高、倒置折 0）；
 * 个数大于上限写一次原因、只存第一个；数组为空写原因；个数 0 记未设。 */
static void
case_dynamic_scissors(void)
{
   D3D12DDI_RECT rects[2];

   create_list();
   reset_list();

   /* 个数 1：负的上边钳到 0，高缩短成 max(0, 下) = 6（vkd3d-proton 的
    * RSSetScissorRects）。 */
   memset(rects, 0, sizeof(rects));
   rects[0].left = 5;
   rects[0].top = -4;
   rects[0].right = 25;
   rects[0].bottom = 6;
   cl_table.pfnRsSetScissorRects(list_handle(), 1, rects);
   CHECK(state_ptr() != NULL);
   CHECK(state_ptr()->scissor_count == 1);
   CHECK(state_ptr()->scissor[0].x == 5u);
   CHECK(state_ptr()->scissor[0].y == 0u);
   CHECK(state_ptr()->scissor[0].width == 20u);
   CHECK(state_ptr()->scissor[0].height == 6u);
   CHECK(state_ptr()->dirty == D3D12_CMD_DRAW_DIRTY_SCISSORS);

   /* 倒置（右小于左）折 0。 */
   rects[0].right = 3;
   cl_table.pfnRsSetScissorRects(list_handle(), 1, rects);
   CHECK(state_ptr()->scissor[0].width == 0u);
   CHECK(state_ptr()->scissor[0].height == 6u);

   /* 个数 2：两个都存（有效上限的 16 与 17 个见 case_dynamic_viewport_limit）。 */
   rects[0].right = 25;
   rects[1].left = 99;
   sink_reset();
   cl_table.pfnRsSetScissorRects(list_handle(), 2, rects);
   CHECK(!sink_contains("exceeds the limit"));
   CHECK(state_ptr()->scissor_count == 2);
   CHECK(state_ptr()->scissor[0].x == 5u);
   CHECK(state_ptr()->scissor[1].x == 99u);

   /* 数组为空但个数大于 0：写原因、忽略；个数 0 记未设。 */
   sink_reset();
   cl_table.pfnRsSetScissorRects(list_handle(), 1, NULL);
   CHECK(sink_contains("pRects is NULL"));
   CHECK(state_ptr()->scissor_count == 2);
   sink_reset();
   cl_table.pfnRsSetScissorRects(list_handle(), 0, NULL);
   CHECK(state_ptr()->scissor_count == 0);

   sink_reset();
   destroy_list();
}

/* 视口与裁剪框的有效上限：设 16 个存 16 个、刷新交后端 16 个；设 17 个只存前
 * 16 个并写一行原因；假后端图形能力换成 multiViewport 未启用时设 2 个只存 1 个。
 * 假后端的绘制记录只存前 4 项（D3D12_FAKE_BACKEND_DRAW_ITEMS），第 16 个的取值
 * 按状态核对。 */
static void
case_dynamic_viewport_limit(void)
{
   D3D12DDI_VIEWPORT vps[17];
   D3D12DDI_RECT rects[17];
   struct d3d12_gfx_caps caps;
   const struct d3d12_fake_backend_draw_call *call;
   void *cmdbuf;
   UINT i;

   create_list();
   reset_list();
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);

   memset(vps, 0, sizeof(vps));
   memset(rects, 0, sizeof(rects));
   for (i = 0; i < 16; i++) {
      vps[i].TopLeftX = (float)(i * 10u);
      vps[i].TopLeftY = 0.0f;
      vps[i].Width = 10.0f;
      vps[i].Height = 10.0f;
      vps[i].MinDepth = 0.0f;
      vps[i].MaxDepth = 1.0f;
      rects[i].left = (LONG)(i * 10u);
      rects[i].top = 0;
      rects[i].right = (LONG)(i * 10u + 10u);
      rects[i].bottom = 10;
   }

   /* 16 个：全部存下，刷新时后端收到 16 个；第 16 个换算后的取值按状态核对。 */
   sink_reset();
   cl_table.pfnRsSetViewports(list_handle(), 16, vps);
   cl_table.pfnRsSetScissorRects(list_handle(), 16, rects);
   CHECK(!sink_contains("exceeds the limit"));
   CHECK(state_ptr() != NULL);
   CHECK(state_ptr()->viewport_count == 16);
   CHECK(state_ptr()->scissor_count == 16);
   CHECK(state_ptr()->viewport[15].x == 150.0f);
   CHECK(state_ptr()->viewport[15].y == 10.0f);
   CHECK(state_ptr()->viewport[15].width == 10.0f);
   CHECK(state_ptr()->viewport[15].height == -10.0f);
   CHECK(state_ptr()->scissor[15].x == 150u);
   CHECK(state_ptr()->scissor[15].width == 10u);
   CHECK(d3d12_cmd_draw_flush_dynamic(state_rw_ptr(), list_handle(), &dev_mem,
                                      cmdbuf, 16384, 16384, NULL, false, false));
   call = draw_last("draw:set_viewports");
   CHECK(call != NULL && call->viewport_count == 16);
   CHECK(call->viewports[0][0] == 0.0f && call->viewports[3][0] == 30.0f);
   CHECK(call->viewports[0][1] == 10.0f && call->viewports[0][3] == -10.0f);
   call = draw_last("draw:set_scissors");
   CHECK(call != NULL && call->scissor_count == 16);
   CHECK(call->scissors[0][0] == 0u && call->scissors[3][0] == 30u);
   CHECK(call->scissors[0][2] == 10u && call->scissors[0][3] == 10u);

   /* 17 个：只存前 16 个，两个入口各写一行原因。 */
   vps[16].TopLeftX = 160.0f;
   vps[16].Width = 10.0f;
   vps[16].Height = 10.0f;
   vps[16].MaxDepth = 1.0f;
   rects[16].left = 160;
   rects[16].right = 170;
   rects[16].bottom = 10;
   sink_reset();
   cl_table.pfnRsSetViewports(list_handle(), 17, vps);
   cl_table.pfnRsSetScissorRects(list_handle(), 17, rects);
   CHECK(sink_count("Count=17 exceeds the limit 16") == 2);
   CHECK(state_ptr()->viewport_count == 16);
   CHECK(state_ptr()->scissor_count == 16);
   CHECK(state_ptr()->viewport[15].x == 150.0f);
   CHECK(state_ptr()->scissor[15].x == 150u);

   /* multiViewport 未启用：新列表的有效上限是 1，设 2 个只存 1 个，写一行含
    * multiViewport 的原因。 */
   destroy_list();
   caps = d3d12_fake_backend_default_gfx_caps();
   caps.multi_viewport = false;
   caps.max_viewports = 1u;
   d3d12_fake_backend_set_gfx_caps(&caps);
   create_list();
   reset_list();
   vps[0].TopLeftX = 5.0f;
   vps[1].TopLeftX = 6.0f;
   rects[0].left = 5;
   rects[1].left = 6;
   sink_reset();
   cl_table.pfnRsSetViewports(list_handle(), 2, vps);
   cl_table.pfnRsSetScissorRects(list_handle(), 2, rects);
   CHECK(sink_contains("multiViewport is not enabled"));
   CHECK(state_ptr()->viewport_count == 1);
   CHECK(state_ptr()->scissor_count == 1);
   CHECK(state_ptr()->viewport[0].x == 5.0f);
   CHECK(state_ptr()->scissor[0].x == 5u);
   d3d12_fake_backend_set_gfx_caps(NULL);
   sink_reset();
   destroy_list();
}

/* 混合系数与模板参考值：照存；空指针写原因、已存的值不动。 */
static void
case_dynamic_blend_stencil(void)
{
   FLOAT blend[4] = { 0.25f, -0.5f, 2.0f, 1.0f };

   create_list();
   reset_list();

   cl_table.pfnOmSetBlendFactor(list_handle(), blend);
   CHECK(state_ptr() != NULL);
   CHECK(state_ptr()->blend_constants[0] == 0.25f);
   CHECK(state_ptr()->blend_constants[1] == -0.5f);
   CHECK(state_ptr()->blend_constants[2] == 2.0f);
   CHECK(state_ptr()->blend_constants[3] == 1.0f);
   CHECK(state_ptr()->dirty == D3D12_CMD_DRAW_DIRTY_BLEND_CONSTANTS);

   /* 空指针：写原因、已存的值不动。 */
   sink_reset();
   cl_table.pfnOmSetBlendFactor(list_handle(), NULL);
   CHECK(sink_contains("pBlendFactor is NULL"));
   CHECK(state_ptr()->blend_constants[0] == 0.25f);

   /* 模板参考值照存（无值核对）。 */
   cl_table.pfnOmSetStencilRef(list_handle(), 7);
   CHECK(state_ptr()->stencil_ref_front == 7);
   CHECK(state_ptr()->stencil_ref_back == 7);
   CHECK(state_ptr()->dirty == (D3D12_CMD_DRAW_DIRTY_BLEND_CONSTANTS |
                                D3D12_CMD_DRAW_DIRTY_STENCIL_REFERENCE));
   cl_table.pfnOmSetStencilRef(list_handle(), 0xFFFFFFF0u);
   CHECK(state_ptr()->stencil_ref_front == 0xFFFFFFF0u);
   CHECK(state_ptr()->stencil_ref_back == 0xFFFFFFF0u);

   sink_reset();
   destroy_list();
}

/* 刷新：状态没有分配按缺省；存四类后逐类一次、参数与命令缓冲逐字段核对、
 * 脏位清掉；再刷新没有调用；只脏一类只发一类；个数 0 的类不发。 */
static void
case_dynamic_flush(void)
{
   D3D12DDI_VIEWPORT vps[1];
   D3D12DDI_RECT rects[1];
   FLOAT blend[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
   const struct d3d12_fake_backend_draw_call *call;
   void *cmdbuf;

   create_list();
   reset_list();
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);

   /* 状态没有分配（按全脏与缺省对待）：混合系数交 1、1、1、1、模板参考值
    * 交 0；视口个数 0 照 vkd3d-proton 设一个 1×1 的占位视口与一个空裁剪框。 */
   CHECK(d3d12_cmd_draw_flush_dynamic(NULL, list_handle(), &dev_mem, cmdbuf,
                                      16384, 16384, NULL, false, false));
   CHECK(draw_count("draw:set_viewports") == 1);
   CHECK(draw_count("draw:set_scissors") == 1);
   call = draw_last("draw:set_viewports");
   CHECK(call != NULL && call->viewport_count == 1);
   CHECK(call->viewports[0][0] == 0.0f && call->viewports[0][1] == 0.0f &&
         call->viewports[0][2] == 1.0f && call->viewports[0][3] == 1.0f &&
         call->viewports[0][4] == 0.0f && call->viewports[0][5] == 1.0f);
   call = draw_last("draw:set_scissors");
   CHECK(call != NULL && call->scissor_count == 1);
   CHECK(call->scissors[0][0] == 0u && call->scissors[0][1] == 0u &&
         call->scissors[0][2] == 0u && call->scissors[0][3] == 0u);
   CHECK(draw_count("draw:set_blend_constants") == 1);
   CHECK(draw_count("draw:set_stencil_reference") == 1);
   call = draw_last("draw:set_blend_constants");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->blend_constants[0] == 1.0f);
   CHECK(call->blend_constants[1] == 1.0f);
   CHECK(call->blend_constants[2] == 1.0f);
   CHECK(call->blend_constants[3] == 1.0f);
   call = draw_last("draw:set_stencil_reference");
   CHECK(call != NULL && call->stencil_reference_front == 0 &&
         call->stencil_reference_back == 0);
   /* 深度偏移：没有状态也没有管线状态的取值（pso_bias 为空），按三值 0 设一次。 */
   CHECK(draw_count("draw:set_depth_bias") == 1);
   call = draw_last("draw:set_depth_bias");
   CHECK(call != NULL && call->depth_bias_enable == false);
   CHECK(call->depth_bias_constant == 0.0f && call->depth_bias_clamp == 0.0f &&
         call->depth_bias_slope == 0.0f);
   CHECK(state_absent());

   /* 存四类后刷新：逐类一次，换算与原值逐字段，命令缓冲是当前那一个。 */
   memset(vps, 0, sizeof(vps));
   vps[0].TopLeftX = 10.0f;
   vps[0].TopLeftY = 20.0f;
   vps[0].Width = 30.0f;
   vps[0].Height = 40.0f;
   vps[0].MinDepth = 0.0f;
   vps[0].MaxDepth = 1.0f;
   memset(rects, 0, sizeof(rects));
   rects[0].left = 5;
   rects[0].top = 10;
   rects[0].right = 25;
   rects[0].bottom = 40;
   cl_table.pfnRsSetViewports(list_handle(), 1, vps);
   cl_table.pfnRsSetScissorRects(list_handle(), 1, rects);
   cl_table.pfnOmSetBlendFactor(list_handle(), blend);
   cl_table.pfnOmSetStencilRef(list_handle(), 7);
   sink_reset();
   CHECK(d3d12_cmd_draw_flush_dynamic(state_rw_ptr(), list_handle(), &dev_mem,
                                      cmdbuf, 16384, 16384, NULL, false, false));
   CHECK(sink_count("returned HRESULT") == 0);
   /* 后端调用是累计数：视口与裁剪框各含第一次刷新交的占位一次。 */
   CHECK(draw_count("draw:set_viewports") == 2);
   CHECK(draw_count("draw:set_scissors") == 2);
   CHECK(draw_count("draw:set_blend_constants") == 2);
   CHECK(draw_count("draw:set_stencil_reference") == 2);
   call = draw_last("draw:set_viewports");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->viewport_count == 1);
   CHECK(call->viewports[0][0] == 10.0f);
   CHECK(call->viewports[0][1] == 60.0f);
   CHECK(call->viewports[0][2] == 30.0f);
   CHECK(call->viewports[0][3] == -40.0f);
   CHECK(call->viewports[0][4] == 0.0f && call->viewports[0][5] == 1.0f);
   /* 裁剪框 (5, 10) 20×30 钳到视口 (10, 20) 30×40 之内：(10, 20) 15×20。 */
   call = draw_last("draw:set_scissors");
   CHECK(call != NULL && call->scissor_count == 1);
   CHECK(call->scissors[0][0] == 10u && call->scissors[0][1] == 20u);
   CHECK(call->scissors[0][2] == 15u && call->scissors[0][3] == 20u);
   call = draw_last("draw:set_blend_constants");
   CHECK(call != NULL && call->blend_constants[0] == 0.25f);
   call = draw_last("draw:set_stencil_reference");
   CHECK(call != NULL && call->stencil_reference_front == 7 &&
         call->stencil_reference_back == 7);
   CHECK(state_ptr()->dirty == 0);

   /* 再刷新：没有脏位，后端没有新的调用。 */
   sink_reset();
   CHECK(d3d12_cmd_draw_flush_dynamic(state_rw_ptr(), list_handle(), &dev_mem,
                                      cmdbuf, 16384, 16384, NULL, false, false));
   CHECK(draw_count("draw:set_viewports") == 2);
   CHECK(draw_count("draw:set_scissors") == 2);
   CHECK(draw_count("draw:set_blend_constants") == 2);
   CHECK(draw_count("draw:set_stencil_reference") == 2);

   /* 只脏混合系数一类：只发混合系数。 */
   cl_table.pfnOmSetBlendFactor(list_handle(), blend);
   sink_reset();
   CHECK(d3d12_cmd_draw_flush_dynamic(state_rw_ptr(), list_handle(), &dev_mem,
                                      cmdbuf, 16384, 16384, NULL, false, false));
   CHECK(draw_count("draw:set_viewports") == 2);
   CHECK(draw_count("draw:set_scissors") == 2);
   CHECK(draw_count("draw:set_blend_constants") == 3);
   CHECK(draw_count("draw:set_stencil_reference") == 2);

   /* 渲染区域变小（换了渲染目标）：裁剪框没有新设也重算一次，钳到 12×16。 */
   sink_reset();
   CHECK(d3d12_cmd_draw_flush_dynamic(state_rw_ptr(), list_handle(), &dev_mem,
                                      cmdbuf, 12, 16, NULL, false, false));
   CHECK(draw_count("draw:set_viewports") == 2);
   CHECK(draw_count("draw:set_scissors") == 3);
   call = draw_last("draw:set_scissors");
   CHECK(call != NULL && call->scissors[0][0] == 10u &&
         call->scissors[0][1] == 16u);
   CHECK(call->scissors[0][2] == 2u && call->scissors[0][3] == 0u);

   /* 只设视口：裁剪框随之重算（视口与裁剪框两个脏位都置上）。 */
   vps[0].TopLeftX = 0.0f;
   vps[0].TopLeftY = 0.0f;
   cl_table.pfnRsSetViewports(list_handle(), 1, vps);
   CHECK(state_ptr()->dirty ==
         (D3D12_CMD_DRAW_DIRTY_VIEWPORTS | D3D12_CMD_DRAW_DIRTY_SCISSORS));
   sink_reset();
   CHECK(d3d12_cmd_draw_flush_dynamic(state_rw_ptr(), list_handle(), &dev_mem,
                                      cmdbuf, 16384, 16384, NULL, false, false));
   CHECK(draw_count("draw:set_scissors") == 4);
   call = draw_last("draw:set_scissors");
   CHECK(call != NULL && call->scissors[0][0] == 5u &&
         call->scissors[0][1] == 10u);
   CHECK(call->scissors[0][2] == 20u && call->scissors[0][3] == 30u);

   /* 视口个数改成 0：设占位视口与空裁剪框各一次。 */
   cl_table.pfnRsSetViewports(list_handle(), 0, NULL);
   sink_reset();
   CHECK(d3d12_cmd_draw_flush_dynamic(state_rw_ptr(), list_handle(), &dev_mem,
                                      cmdbuf, 16384, 16384, NULL, false, false));
   CHECK(draw_count("draw:set_viewports") == 4);
   CHECK(draw_count("draw:set_scissors") == 5);
   call = draw_last("draw:set_viewports");
   CHECK(call != NULL && call->viewport_count == 1 &&
         call->viewports[0][2] == 1.0f && call->viewports[0][3] == 1.0f);
   call = draw_last("draw:set_scissors");
   CHECK(call != NULL && call->scissor_count == 1 &&
         call->scissors[0][2] == 0u && call->scissors[0][3] == 0u);

   sink_reset();
   destroy_list();
}

/* 深度范围：状态未分配时交缺省 0/1；已存值原样下发，成功才清脏；无 DSV 实际交
 * ±FLT_MAX；管线状态没开测试时既不下发也不清脏。 */
static void
case_dynamic_depth_bounds(void)
{
   const struct d3d12_fake_backend_draw_call *call;
   void *cmdbuf;

   create_list();
   reset_list();
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   d3d12_fake_backend_reset();
   CHECK(d3d12_cmd_draw_flush_dynamic(NULL, list_handle(), &dev_mem, cmdbuf,
                                      16384, 16384, NULL, true, true));
   CHECK(draw_count("draw:set_depth_bounds") == 1);
   call = draw_last("draw:set_depth_bounds");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->depth_bounds_min == 0.0f && call->depth_bounds_max == 1.0f);
   destroy_list();

   create_list();
   reset_list();
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   d3d12_fake_backend_reset();
   CHECK(cl_table.pfnOMSetDepthBounds != NULL);

   cl_table.pfnOMSetDepthBounds(list_handle(), 0.25f, 0.75f);
   CHECK(state_ptr() != NULL);
   CHECK(state_ptr()->depth_bounds_min == 0.25f);
   CHECK(state_ptr()->depth_bounds_max == 0.75f);
   CHECK(state_ptr()->dirty == D3D12_CMD_DRAW_DIRTY_DEPTH_BOUNDS);
   CHECK(d3d12_cmd_draw_flush_dynamic(state_rw_ptr(), list_handle(), &dev_mem,
                                      cmdbuf, 16384, 16384, NULL, true, true));
   CHECK(draw_count("draw:set_depth_bounds") == 1);
   call = draw_last("draw:set_depth_bounds");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->depth_bounds_min == 0.25f && call->depth_bounds_max == 0.75f);
   CHECK((state_ptr()->dirty & D3D12_CMD_DRAW_DIRTY_DEPTH_BOUNDS) == 0);

   CHECK(d3d12_cmd_draw_flush_dynamic(state_rw_ptr(), list_handle(), &dev_mem,
                                      cmdbuf, 16384, 16384, NULL, true, true));
   CHECK(draw_count("draw:set_depth_bounds") == 1);

   /* 倒置界限不交换、不钳位。 */
   cl_table.pfnOMSetDepthBounds(list_handle(), 0.75f, 0.25f);
   CHECK(d3d12_cmd_draw_flush_dynamic(state_rw_ptr(), list_handle(), &dev_mem,
                                      cmdbuf, 16384, 16384, NULL, true, true));
   CHECK(draw_count("draw:set_depth_bounds") == 2);
   call = draw_last("draw:set_depth_bounds");
   CHECK(call->depth_bounds_min == 0.75f && call->depth_bounds_max == 0.25f);

   /* 列表仍保存原值，但无 DSV 时交给后端的是恒通过范围。 */
   cl_table.pfnOMSetDepthBounds(list_handle(), 0.2f, 0.4f);
   CHECK(d3d12_cmd_draw_flush_dynamic(state_rw_ptr(), list_handle(), &dev_mem,
                                      cmdbuf, 16384, 16384, NULL, true, false));
   CHECK(draw_count("draw:set_depth_bounds") == 3);
   call = draw_last("draw:set_depth_bounds");
   CHECK(call->depth_bounds_min == -FLT_MAX && call->depth_bounds_max == FLT_MAX);
   CHECK(state_ptr()->depth_bounds_min == 0.2f &&
         state_ptr()->depth_bounds_max == 0.4f);

   cl_table.pfnOMSetDepthBounds(list_handle(), 0.6f, 0.8f);
   CHECK(d3d12_cmd_draw_flush_dynamic(state_rw_ptr(), list_handle(), &dev_mem,
                                      cmdbuf, 16384, 16384, NULL, false, true));
   CHECK(draw_count("draw:set_depth_bounds") == 3);
   CHECK((state_ptr()->dirty & D3D12_CMD_DRAW_DIRTY_DEPTH_BOUNDS) != 0);

   sink_reset();
   destroy_list();
}

static void
case_dirty(void)
{
   D3D12DDI_HPIPELINESTATE hPSO;

   /* 深度范围占用新增的 0x100 位，全部脏位是 0x1ff。 */
   CHECK(D3D12_CMD_DRAW_DIRTY_DEPTH_BIAS == 0x80u);
   CHECK(D3D12_CMD_DRAW_DIRTY_DEPTH_BOUNDS == 0x100u);
   CHECK(D3D12_CMD_DRAW_DIRTY_ALL == 0x1ffu);

   /* 状态没有分配时设管线状态不分配状态。 */
   create_list();
   reset_list();
   memset(&hPSO, 0, sizeof(hPSO));
   hPSO.pDrvPrivate = (void *)0x1234;
   cl_table.pfnSetPipelineState(list_handle(), hPSO);
   CHECK(state_absent());
   destroy_list();

   /* 只存拓扑时脏位只有拓扑一位；设管线状态把全部位都置上。 */
   create_list();
   reset_list();
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)4);
   CHECK(state_ptr()->dirty == D3D12_CMD_DRAW_DIRTY_TOPOLOGY);
   cl_table.pfnSetPipelineState(list_handle(), hPSO);
   CHECK(state_ptr()->dirty == D3D12_CMD_DRAW_DIRTY_ALL);
   /* 清管线状态（空句柄）也置脏。 */
   memset(&hPSO, 0, sizeof(hPSO));
   cl_table.pfnSetPipelineState(list_handle(), hPSO);
   CHECK(state_ptr()->dirty == D3D12_CMD_DRAW_DIRTY_ALL);
   destroy_list();

   sink_reset();
}

static void
case_state_gates(void)
{
   D3D12DDI_INDEX_BUFFER_VIEW view;

   memset(&view, 0, sizeof(view));
   view.BufferLocation = TEST_GPU_ADDRESS;
   view.SizeInBytes = 256;
   view.Format = DXGI_FORMAT_R16_UINT;

   /* 已关闭的列表被拒：先录一段再关闭。 */
   create_list();
   reset_list();
   cl_table.pfnIASetIndexBuffer(list_handle(), &view);
   CHECK(state_ptr() != NULL);
   close_list();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   sink_reset();
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)4);
   cl_table.pfnIASetIndexBuffer(list_handle(), &view);
   cl_table.pfnIASetVertexBuffers(list_handle(), 0, 1, NULL);
   cl_table.pfnRsSetViewports(list_handle(), 1, NULL);
   cl_table.pfnRsSetScissorRects(list_handle(), 1, NULL);
   cl_table.pfnOmSetBlendFactor(list_handle(), NULL);
   cl_table.pfnOmSetStencilRef(list_handle(), 1);
   CHECK(sink_contains("is closed, the call is rejected"));
   CHECK(state_ptr()->topology_set == false);
   CHECK(state_ptr()->index_size == 256);
   CHECK(state_ptr()->vb[0].buffer == NULL);

   /* 没有建出的列表被拒：销毁之后对象已拆。 */
   destroy_list();
   sink_reset();
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)4);
   cl_table.pfnIASetIndexBuffer(list_handle(), &view);
   cl_table.pfnIASetVertexBuffers(list_handle(), 0, 1, NULL);
   cl_table.pfnRsSetViewports(list_handle(), 1, NULL);
   cl_table.pfnRsSetScissorRects(list_handle(), 1, NULL);
   cl_table.pfnOmSetBlendFactor(list_handle(), NULL);
   cl_table.pfnOmSetStencilRef(list_handle(), 1);
   CHECK(sink_contains("was not created"));
   CHECK(state_absent());
   sink_reset();
}

static void
case_reset(void)
{
   D3D12DDI_VERTEX_BUFFER_VIEW view;
   D3D12DDI_VIEWPORT vp;
   FLOAT blend[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
   const struct d3d12_cmd_draw_state *before;

   create_list();
   reset_list();
   memset(&view, 0, sizeof(view));
   view.BufferLocation = TEST_GPU_ADDRESS;
   view.SizeInBytes = 128;
   view.StrideInBytes = 8;
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)2);
   cl_table.pfnIASetIndexBuffer(list_handle(), NULL);
   cl_table.pfnIASetVertexBuffers(list_handle(), 0, 1, &view);
   memset(&vp, 0, sizeof(vp));
   vp.Width = 8.0f;
   vp.Height = 8.0f;
   cl_table.pfnRsSetViewports(list_handle(), 1, &vp);
   cl_table.pfnOmSetBlendFactor(list_handle(), blend);
   cl_table.pfnOmSetStencilRef(list_handle(), 3);
   cl_table.pfnOMSetDepthBounds(list_handle(), 0.2f, 0.8f);
   before = state_ptr();
   CHECK(before != NULL);
   CHECK(before->topology_set == true);
   CHECK(before->viewport_count == 1);
   CHECK(before->blend_constants[0] == 0.0f);
   CHECK(before->stencil_ref_front == 3 && before->stencil_ref_back == 3);
   CHECK(before->depth_bounds_min == 0.2f && before->depth_bounds_max == 0.8f);

   /* 复位：状态清零、动态状态写缺省（视口与裁剪框个数 0、混合系数 1、1、1、
    * 1、深度范围 0 与 1、模板参考值 0）、全部脏位置上、内存保留（同一指针）。
    * 录制中的复位被转换表拒绝，先关闭再复位。 */
   close_list();
   reset_list();
   CHECK(state_ptr() == before);
   CHECK(state_ptr()->dirty == D3D12_CMD_DRAW_DIRTY_ALL);
   CHECK(state_ptr()->topology_set == false);
   CHECK(state_ptr()->index_set == false);
   CHECK(state_ptr()->vb[0].buffer == NULL);
   CHECK(state_ptr()->vb[0].stride == 0);
   CHECK(state_ptr()->viewport_count == 0);
   CHECK(state_ptr()->scissor_count == 0);
   CHECK(state_ptr()->stencil_ref_front == 0 &&
         state_ptr()->stencil_ref_back == 0);
   CHECK(state_ptr()->depth_bounds_min == 0.0f &&
         state_ptr()->depth_bounds_max == 1.0f);
   CHECK(state_ptr()->depth_bias_set == false);
   CHECK(state_ptr()->depth_bias_constant == 0.0f &&
         state_ptr()->depth_bias_clamp == 0.0f &&
         state_ptr()->depth_bias_slope == 0.0f);
   CHECK(state_ptr()->blend_constants[0] == 1.0f);
   CHECK(state_ptr()->blend_constants[1] == 1.0f);
   CHECK(state_ptr()->blend_constants[2] == 1.0f);
   CHECK(state_ptr()->blend_constants[3] == 1.0f);

   /* 销毁释放：状态指针清空。 */
   destroy_list();
   CHECK(state_absent());
   sink_reset();
}

/* ---- 两类绘制的公共对象 ---------------------------------------------------- */

/* 颜色、多重采样颜色、另一种颜色格式（格式不符的核对用）与深度模板四张纹理的
 * 堆与资源；RTV 堆四条、DSV 堆两条。纹理 64×64、一层、一级 mip：绘制用例只核
 * 刷新次序与拒绝，不看画出的内容。 */
static uint64_t rt_tex_heap[128];
static uint64_t rt_tex_res[96];
static uint64_t msaa_tex_heap[128];
static uint64_t msaa_tex_res[96];
static uint64_t bgra_tex_heap[128];
static uint64_t bgra_tex_res[96];
static uint64_t ds_tex_heap[128];
static uint64_t ds_tex_res[96];
/* 视图实例化的绘制用的分层颜色目标：8 层（c 例的层掩码 0x55 选到层 6，需要 7
 * 层）。RTV 堆的槽 3。 */
#define TEST_LAYERED_TARGET_LAYERS 8u
static uint64_t lay_tex_heap[128];
static uint64_t lay_tex_res[96];
/* 逐视图展开层号越界的绘制用的深层颜色目标：512 层，多于渲染通道的层数上限
 * D3D12_CMD_PASS_FB_MAX_LAYERS（256），通道开成 256 层。RTV 堆的槽 4。 */
#define TEST_DEEP_TARGET_LAYERS 512u
static uint64_t deep_tex_heap[128];
static uint64_t deep_tex_res[96];
static unsigned char *rtv_heap_mem;
static unsigned char *dsv_heap_mem;

#define TEST_RTV_HEAP_COUNT 5u
#define TEST_DSV_HEAP_COUNT 2u
#define TEST_TARGET_RESOURCE 0x40000741u

static D3D12DDIARG_CREATEHEAP_0001
target_heap_desc(D3D12DDI_HEAP_FLAGS flags)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ByteSize = TEST_BUFFER_SIZE;
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   desc.Flags = flags;
   desc.CreationNodeMask = 1;
   desc.VisibleNodeMask = 1;
   return desc;
}

static D3D12DDIARG_CREATERESOURCE_0109
target_texture_desc(DXGI_FORMAT format, unsigned flags, unsigned samples)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = 64;
   desc.Height = 64;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = format;
   desc.SampleDesc.Count = samples;
   desc.SampleDesc.Quality = 0;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)flags;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   return desc;
}

static HRESULT
create_target_texture(uint64_t *heap_mem, uint64_t *res_mem,
                      D3D12DDIARG_CREATERESOURCE_0109 desc)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      target_heap_desc(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES);
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_mem, 0, 128 * sizeof(uint64_t));
   memset(res_mem, 0, 64 * sizeof(uint64_t));
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)(uintptr_t)TEST_TARGET_RESOURCE;
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &desc, &board_clear_values,
      session, hResource);
}

static void
destroy_target_texture(uint64_t *heap_mem, uint64_t *res_mem)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hResource.pDrvPrivate = res_mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

static HRESULT
create_target_heap(D3D12DDI_DESCRIPTOR_HEAP_TYPE type, unsigned count,
                   unsigned char **out_mem)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc;
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   SIZE_T bytes;
   HRESULT hr;

   *out_mem = NULL;
   memset(&desc, 0, sizeof(desc));
   desc.Type = type;
   desc.NumDescriptors = count;
   desc.Flags = D3D12DDI_DESCRIPTOR_HEAP_FLAG_NONE;
   desc.NodeMask = 1;
   bytes = core_table.pfnCalcPrivateDescriptorHeapSize(make_device(), &desc);
   if (bytes == 0)
      return E_FAIL;
   *out_mem = (unsigned char *)calloc(1, bytes);
   if (*out_mem == NULL)
      return E_OUTOFMEMORY;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = *out_mem;
   hr = core_table.pfnCreateDescriptorHeap(make_device(), &desc, hHeap);
   if (FAILED(hr)) {
      free(*out_mem);
      *out_mem = NULL;
   }
   return hr;
}

static void
destroy_target_heap(unsigned char *mem)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;

   if (mem == NULL)
      return;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = mem;
   core_table.pfnDestroyDescriptorHeap(make_device(), hHeap);
   free(mem);
}

static D3D12DDI_CPU_DESCRIPTOR_HANDLE
heap_cpu_at(unsigned char *mem, uint32_t index)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE cpu;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&cpu, 0, sizeof(cpu));
   hHeap.pDrvPrivate = mem;
   cpu = core_table.pfnGetCPUDescriptorHandleForHeapStart(make_device(), hHeap);
   cpu.ptr += (SIZE_T)index * 64u;
   return cpu;
}

static D3D12DDI_CPU_DESCRIPTOR_HANDLE
rtv_cpu_at(uint32_t index)
{
   return heap_cpu_at(rtv_heap_mem, index);
}

static D3D12DDI_CPU_DESCRIPTOR_HANDLE
dsv_cpu_at(uint32_t index)
{
   return heap_cpu_at(dsv_heap_mem, index);
}

/* RTV 堆上的颜色视图：槽 0 是单采样 RT，槽 1 是四采样 RT，槽 2 是 BGRA8 的
 * RT，槽 3 是 8 层的单采样 RT（视图实例化的绘制用，ArraySize 取层数），槽 4 是
 * 512 层的单采样 RT（逐视图展开的层号越界用）。 */
static void
write_rtv(uint32_t index)
{
   D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 desc;
   uint64_t *res_mem = rt_tex_res;
   DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
   UINT layers = 1;

   if (index == 1) {
      res_mem = msaa_tex_res;
   } else if (index == 2) {
      res_mem = bgra_tex_res;
      format = DXGI_FORMAT_B8G8R8A8_UNORM;
   } else if (index == 3) {
      res_mem = lay_tex_res;
      layers = TEST_LAYERED_TARGET_LAYERS;
   } else if (index == 4) {
      res_mem = deep_tex_res;
      layers = TEST_DEEP_TARGET_LAYERS;
   }
   memset(&desc, 0, sizeof(desc));
   desc.hDrvResource.pDrvPrivate = res_mem;
   desc.Format = format;
   desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   desc.Tex2D.MipSlice = 0;
   desc.Tex2D.FirstArraySlice = 0;
   desc.Tex2D.ArraySize = layers;
   desc.Tex2D.PlaneSlice = 0;
   core_table.pfnCreateRenderTargetView(make_device(), &desc, rtv_cpu_at(index));
}

/* DSV 堆上的深度模板视图：槽 0 可写，槽 1 带两个只读标志。 */
static void
write_dsv(uint32_t index, int readonly)
{
   D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW desc;

   memset(&desc, 0, sizeof(desc));
   desc.hDrvResource.pDrvPrivate = ds_tex_res;
   desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
   desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   desc.Flags = (D3D12DDI_CREATE_DEPTH_STENCIL_VIEW_FLAGS)(
      readonly ? (D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH |
                  D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL)
               : D3D12DDI_CREATE_DSV_FLAG_NONE);
   desc.Tex2D.MipSlice = 0;
   desc.Tex2D.FirstArraySlice = 0;
   desc.Tex2D.ArraySize = 1;
   core_table.pfnCreateDepthStencilView(make_device(), &desc, dsv_cpu_at(index));
}

/* ---- 根签名、状态对象、着色器与图形管线状态 -------------------------------- */

/* 根签名一：一个根常量参数、四个双字（绘制前上传推常量用）；根签名二：空
 * （摘要不符的核对用）。 */
static unsigned char *gfx_rs_mem;
static unsigned char *gfx_rs_empty_mem;
static D3D12DDI_ROOT_PARAMETER_0013 gfx_rs_param[1];

static unsigned char *
create_root_signature_mem(unsigned dwords)
{
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   D3D12DDI_HROOTSIGNATURE h;
   unsigned char *mem;
   SIZE_T bytes;

   memset(gfx_rs_param, 0, sizeof(gfx_rs_param));
   gfx_rs_param[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   gfx_rs_param[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   gfx_rs_param[0].Constants.ShaderRegister = 0;
   gfx_rs_param[0].Constants.Num32BitValues = dwords;

   memset(&rs, 0, sizeof(rs));
   rs.NumParameters = dwords > 0 ? 1 : 0;
   rs.pRootParameters = dwords > 0 ? gfx_rs_param : NULL;
   rs.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &rs;
   args.NodeMask = 1;
   bytes = d3d12_root_signature_calc_private_size(make_device(), &args);
   CHECK(bytes > 0);
   mem = (unsigned char *)calloc(1, bytes == 0 ? 1 : bytes);
   CHECK(mem != NULL);
   if (mem == NULL)
      return NULL;
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   CHECK(d3d12_root_signature_create(make_device(), &args, h) == S_OK);
   return mem;
}

static void
destroy_root_signature_mem(unsigned char *mem)
{
   D3D12DDI_HROOTSIGNATURE h;

   if (mem == NULL)
      return;
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   d3d12_root_signature_destroy(make_device(), h);
   free(mem);
}

/* 三种状态对象的私有内存、输入布局、四份着色器与五个管线状态。 */
static _Alignas(16) unsigned char gfx_blend_mem[1024];
static _Alignas(16) unsigned char gfx_ds_mem[1024];
static _Alignas(16) unsigned char gfx_ds_stencil_mem[1024];
static _Alignas(16) unsigned char gfx_raster_mem[1024];
static _Alignas(16) unsigned char gfx_layout_mem[4096];
static _Alignas(8) unsigned char gfx_vs_mem[8192];
static _Alignas(8) unsigned char gfx_ps_mem[8192];
static _Alignas(8) unsigned char gfx_cs_mem[8192];
static _Alignas(8) unsigned char gfx_so_mem[8192];
/* 网格管线：网格段与像素段的着色器对象与一个管线状态。网格段的签名取 DDI 的
 * IOSignatures.Mesh（顶点输出组 SV_Position 与 COLOR0，图元输出组为空），像素段
 * 读 COLOR0（与 d3d12_pipeline_gfx_test.c 的网格用例同一份签名）。 */
static _Alignas(8) unsigned char gfx_ms_mem[8192];
static _Alignas(8) unsigned char gfx_ms_ps_mem[8192];
static D3D12DDIARG_SIGNATURE_ENTRY_0012 gfx_ms_out[2];
static D3D12DDIARG_SIGNATURE_ENTRY_0012 gfx_ms_ps_in[1];
static D3D12DDI_HSHADER gfx_ms;
static D3D12DDI_HSHADER gfx_ms_ps;
static D3D12DDI_HPIPELINESTATE pso_mesh;
static unsigned char *pso_mesh_mem;
static D3D12DDIARG_SIGNATURE_ENTRY_0012 gfx_vs_out[1];
static D3D12DDIARG_SIGNATURE_ENTRY_0012 gfx_pos_in[2];
/* 带流输出的着色器对象的输出签名与声明（用例 A：位置 0 与位置 1～3 的几个寄存
 * 器，两个步长 32 与 28）。 */
static D3D12DDIARG_SIGNATURE_ENTRY_0012 gfx_so_out[5];
static D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY gfx_so_decl[7];
static const uint32_t gfx_so_strides[2] = { 32, 28 };
static D3D12DDIARG_INPUT_ELEMENT_DESC gfx_elements[2];
static D3D12DDI_HBLENDSTATE gfx_blend;
static D3D12DDI_HDEPTHSTENCILSTATE gfx_ds;
static D3D12DDI_HDEPTHSTENCILSTATE gfx_ds_stencil;
static D3D12DDI_HRASTERIZERSTATE gfx_raster;
static D3D12DDI_HELEMENTLAYOUT gfx_layout;
static D3D12DDI_HSHADER gfx_vs;
static D3D12DDI_HSHADER gfx_ps;
static D3D12DDI_HSHADER gfx_so;
static D3D12DDI_HSHADER compute_shader;
static D3D12DDI_HPIPELINESTATE pso_gfx;
static D3D12DDI_HPIPELINESTATE pso_gfx2;
static D3D12DDI_HPIPELINESTATE pso_gfx_ds;
static D3D12DDI_HPIPELINESTATE pso_gfx_strip;
static D3D12DDI_HPIPELINESTATE pso_gfx_so;
static D3D12DDI_HPIPELINESTATE pso_compute;
static unsigned char *pso_gfx_mem;
static unsigned char *pso_gfx2_mem;
static unsigned char *pso_gfx_ds_mem;
static unsigned char *pso_gfx_strip_mem;
static unsigned char *pso_gfx_so_mem;
static unsigned char *pso_compute_mem;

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

/* 建一个顶点、像素、几何或计算着色器对象；签名两组由调用方给。 */
enum {
   TEST_SHADER_VERTEX = 0,
   TEST_SHADER_PIXEL,
   TEST_SHADER_GEOMETRY,
   TEST_SHADER_COMPUTE,
};

static D3D12DDI_HSHADER
create_gfx_shader(unsigned kind, const struct d3d12_dxil_corpus_entry *entry,
                  unsigned char *mem,
                  D3D12DDIARG_SIGNATURE_ENTRY_0012 *inputs, unsigned input_count,
                  D3D12DDIARG_SIGNATURE_ENTRY_0012 *outputs,
                  unsigned output_count)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDI_HROOTSIGNATURE hRs;
   D3D12DDI_HSHADER h;
   SIZE_T size;
   unsigned i;

   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = gfx_rs_mem;
   memset(&sig, 0, sizeof(sig));
   sig.pInputSignature = inputs;
   sig.NumInputSignatureEntries = input_count;
   sig.pOutputSignature = outputs;
   sig.NumOutputSignatureEntries = output_count;
   memset(&args, 0, sizeof(args));
   args.hRootSignature = hRs;
   args.pShaderCode = (const UINT *)entry->code;
   args.IOSignatures.Standard = &sig;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   for (i = 0; i < sizeof(args.ShaderCodeHash.Hash); i++)
      args.ShaderCodeHash.Hash[i] = (BYTE)(0x40u + i);
   size = d3d12_shader_calc_private_size(make_device(), &args);
   CHECK(size > 0 && size <= 8192);
   memset(mem, 0, 8192);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   if (kind == TEST_SHADER_VERTEX)
      d3d12_shader_create_vertex(make_device(), &args, h);
   else if (kind == TEST_SHADER_PIXEL)
      d3d12_shader_create_pixel(make_device(), &args, h);
   else if (kind == TEST_SHADER_GEOMETRY)
      d3d12_shader_create_geometry(make_device(), &args, h);
   else
      d3d12_shader_create_compute(make_device(), &args, h);
   return h;
}

/* 建一个外壳（hull 为真）或域着色器对象：签名三组由调用方给（输入、输出与
 * 补丁常量，DDI 的 IOSignatures.Tessellation），对象自己复制条目，因此三组
 * 数组可以是栈上的；根签名与 create_gfx_shader 同一份。 */
static D3D12DDI_HSHADER
create_tess_shader_obj(bool hull, const struct d3d12_dxil_corpus_entry *entry,
                       unsigned char *mem,
                       D3D12DDIARG_SIGNATURE_ENTRY_0012 *inputs,
                       unsigned input_count,
                       D3D12DDIARG_SIGNATURE_ENTRY_0012 *outputs,
                       unsigned output_count,
                       D3D12DDIARG_SIGNATURE_ENTRY_0012 *patch,
                       unsigned patch_count)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDIARG_TESSELLATION_IO_SIGNATURES tess;
   D3D12DDI_HROOTSIGNATURE hRs;
   D3D12DDI_HSHADER h;
   SIZE_T size;
   unsigned i;

   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = gfx_rs_mem;
   memset(&tess, 0, sizeof(tess));
   tess.pInputSignature = inputs;
   tess.NumInputSignatureEntries = input_count;
   tess.pOutputSignature = outputs;
   tess.NumOutputSignatureEntries = output_count;
   tess.pPatchConstantSignature = patch;
   tess.NumPatchConstantSignatureEntries = patch_count;
   memset(&args, 0, sizeof(args));
   args.hRootSignature = hRs;
   args.pShaderCode = (const UINT *)entry->code;
   args.IOSignatures.Tessellation = &tess;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   for (i = 0; i < sizeof(args.ShaderCodeHash.Hash); i++)
      args.ShaderCodeHash.Hash[i] = (BYTE)(0x40u + i);
   size = d3d12_shader_calc_private_tessellation_size(make_device(), &args);
   CHECK(size > 0 && size <= 8192);
   memset(mem, 0, 8192);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   if (hull)
      d3d12_shader_create_hull(make_device(), &args, h);
   else
      d3d12_shader_create_domain(make_device(), &args, h);
   return h;
}

/* 三个状态对象取 D3D12 的缺省描述（与图形管线状态的用例同一组取值）。 */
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

/* 一个图形管线状态。with_dsv 为真时格式取 D24_UNORM_S8_UINT（只读 DSV 的用例
 * 用它）；strip_cut 是管线状态的 IBStripCutValue（条带切断的用例用 0xFFFF）。
 * 其余与图形管线状态的用例同形：一个 R8G8B8A8_UNORM 渲染目标、三角形拓扑、
 * 两元素的输入布局（槽 0）。 */
static D3D12DDI_HPIPELINESTATE
create_gfx_pso_ps(unsigned char **mem_ptr, bool with_dsv, unsigned strip_cut,
                  D3D12DDI_HSHADER ps);

static D3D12DDI_HPIPELINESTATE
create_gfx_pso(unsigned char **mem_ptr, bool with_dsv, unsigned strip_cut)
{
   return create_gfx_pso_ps(mem_ptr, with_dsv, strip_cut, gfx_ps);
}

/* 建一个网格（kind 13）着色器对象：签名取 DDI 的 IOSignatures.Mesh，顶点输出组
 * 与图元输出组由调用方给（对象自己复制条目，数组可以是栈上的）。大小走
 * pfnCalcPrivateMeshShaderSize，入口是 d3d12_shader.c 的网格包装。 */
static D3D12DDI_HSHADER
create_mesh_shader(const struct d3d12_dxil_corpus_entry *entry,
                   unsigned char *mem,
                   D3D12DDIARG_SIGNATURE_ENTRY_0012 *vertex_outputs,
                   unsigned vertex_output_count,
                   D3D12DDIARG_SIGNATURE_ENTRY_0012 *primitive_outputs,
                   unsigned primitive_output_count)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDIARG_MESH_IO_SIGNATURES sig;
   D3D12DDI_HROOTSIGNATURE hRs;
   D3D12DDI_HSHADER h;
   SIZE_T size;
   unsigned i;

   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = gfx_rs_mem;
   memset(&sig, 0, sizeof(sig));
   sig.pVertexOutputSignature = vertex_outputs;
   sig.NumVertexOutputSignatureEntries = vertex_output_count;
   sig.pPrimitiveOutputSignature = primitive_outputs;
   sig.NumPrimitiveOutputSignatureEntries = primitive_output_count;
   memset(&args, 0, sizeof(args));
   args.hRootSignature = hRs;
   args.pShaderCode = (const UINT *)entry->code;
   args.IOSignatures.Mesh = &sig;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.LibraryReference.PipelineIndex = 0;
   for (i = 0; i < sizeof(args.ShaderCodeHash.Hash); i++)
      args.ShaderCodeHash.Hash[i] = (BYTE)(0x60u + i);
   size = d3d12_shader_calc_private_mesh_size(make_device(), &args);
   CHECK(size > 0 && size <= 8192);
   memset(mem, 0, 8192);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   d3d12_shader_create_mesh(make_device(), &args, h);
   return h;
}

/* 建一个网格管线状态：网格段与像素段由调用方给（像素段可为空），其余与
 * create_gfx_pso 同形。网格管线不读输入布局、IBStripCutValue 与
 * PrimitiveTopologyType，这里照填是建立入口接受的写法。 */
static D3D12DDI_HPIPELINESTATE
create_mesh_pso(unsigned char **mem_ptr, D3D12DDI_HSHADER ms,
                D3D12DDI_HSHADER ps)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   SIZE_T size = d3d12_pipeline_gfx_private_size();
   unsigned char *mem;

   CHECK(size > 0 && size <= 16384);
   mem = (unsigned char *)calloc(1, size == 0 ? 1 : size);
   CHECK(mem != NULL);
   *mem_ptr = mem;

   memset(&args, 0, sizeof(args));
   args.hMeshShader = ms;
   args.hPixelShader = ps;
   args.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   args.hBlendState = gfx_blend;
   args.SampleMask = 0;
   args.hRasterizerState = gfx_raster;
   args.hDepthStencilState = gfx_ds;
   args.hElementLayout = gfx_layout;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.SampleDesc.Quality = 0;
   args.NodeMask = 0x1;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.ViewInstancingDesc.ViewInstanceCount = 0;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;

   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   return hPso;
}

/* 与 create_gfx_pso 相同，像素着色器由调用方给；句柄为空表示没有像素着色器。 */
static D3D12DDI_HPIPELINESTATE
create_gfx_pso_ps(unsigned char **mem_ptr, bool with_dsv, unsigned strip_cut,
                  D3D12DDI_HSHADER ps)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   SIZE_T size = d3d12_pipeline_gfx_private_size();
   unsigned char *mem;

   CHECK(size > 0 && size <= 16384);
   mem = (unsigned char *)calloc(1, size == 0 ? 1 : size);
   CHECK(mem != NULL);
   *mem_ptr = mem;

   memset(&args, 0, sizeof(args));
   args.hVertexShader = gfx_vs;
   args.hPixelShader = ps;
   args.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   args.hBlendState = gfx_blend;
   args.SampleMask = 0;
   args.hRasterizerState = gfx_raster;
   args.hDepthStencilState = with_dsv ? gfx_ds_stencil : gfx_ds;
   args.hElementLayout = gfx_layout;
   args.IBStripCutValue =
      (D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE)strip_cut;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat =
      with_dsv ? DXGI_FORMAT_D24_UNORM_S8_UINT : DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.SampleDesc.Quality = 0;
   args.NodeMask = 0x1;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.ViewInstancingDesc.ViewInstanceCount = 0;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;

   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   return hPso;
}

/* 打开 DepthBoundsTestEnable、带 D24 DSV 格式的图形管线状态。深度模板状态对象
 * 由调用方提供的内存承载，并通过 ds_out 交回，便于用例收尾销毁。 */
static D3D12DDI_HPIPELINESTATE
create_gfx_pso_depth_bounds(unsigned char **mem_ptr, unsigned char *ds_mem,
                            D3D12DDI_HDEPTHSTENCILSTATE *ds_out)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc = default_depth_stencil_desc();
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   unsigned char *mem =
      (unsigned char *)calloc(1, d3d12_pipeline_gfx_private_size());

   CHECK(mem != NULL);
   *mem_ptr = mem;
   desc.DepthBoundsTestEnable = 1;
   memset(ds_mem, 0, 4096);
   memset(ds_out, 0, sizeof(*ds_out));
   ds_out->pDrvPrivate = ds_mem;
   CHECK(d3d12_depth_stencil_state_calc_private_size(make_device(), &desc) > 0 &&
         d3d12_depth_stencil_state_calc_private_size(make_device(), &desc) <=
            4096);
   d3d12_depth_stencil_state_create(make_device(), &desc, *ds_out);

   memset(&args, 0, sizeof(args));
   args.hVertexShader = gfx_vs;
   args.hPixelShader = gfx_ps;
   args.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   args.hBlendState = gfx_blend;
   args.hRasterizerState = gfx_raster;
   args.hDepthStencilState = *ds_out;
   args.hElementLayout = gfx_layout;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;

   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   return hPso;
}

/* 带视图实例化的图形管线状态：其余与 create_gfx_pso 相同，只填描述（个数、
 * 位置数组与标志）。位置数组由调用方给，建成之前有效即可。 */
static D3D12DDI_HPIPELINESTATE
create_gfx_pso_vinst(unsigned char **mem_ptr,
                     const D3D12DDI_VIEW_INSTANCE_LOCATION *locations,
                     unsigned count, unsigned flags)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   unsigned char *mem =
      (unsigned char *)calloc(1, d3d12_pipeline_gfx_private_size());

   CHECK(mem != NULL);
   *mem_ptr = mem;

   memset(&args, 0, sizeof(args));
   args.hVertexShader = gfx_vs;
   args.hPixelShader = gfx_ps;
   args.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   args.hBlendState = gfx_blend;
   args.SampleMask = 0;
   args.hRasterizerState = gfx_raster;
   args.hDepthStencilState = gfx_ds;
   args.hElementLayout = gfx_layout;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.SampleDesc.Quality = 0;
   args.NodeMask = 0x1;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.ViewInstancingDesc.ViewInstanceCount = count;
   args.ViewInstancingDesc.pViewInstanceLocations = locations;
   args.ViewInstancingDesc.Flags = (D3D12DDI_VIEW_INSTANCING_FLAGS)flags;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;

   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   return hPso;
}

/* 带深度偏移的图形管线状态：光栅化描述取缺省的一份并写入三个深度偏移值，其余
 * 与 create_gfx_pso 相同（一个 R8G8B8A8_UNORM 渲染目标、三角形拓扑、两元素的
 * 输入布局、没有深度模板附件）。raster_mem 由调用方给一段 4096 字节的内存，光栅
 * 化状态对象建在那里，调用方负责它在管线状态建成之前有效。 */
static D3D12DDI_HPIPELINESTATE
create_gfx_pso_depth_bias(unsigned char **mem_ptr, unsigned char *raster_mem,
                          float depth_bias, float depth_bias_clamp,
                          float slope_scaled_depth_bias)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_RASTERIZER_DESC_0102 desc = default_rasterizer_desc();
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   D3D12DDI_HRASTERIZERSTATE hRaster;
   unsigned char *mem =
      (unsigned char *)calloc(1, d3d12_pipeline_gfx_private_size());

   CHECK(mem != NULL);
   *mem_ptr = mem;

   desc.DepthBias = depth_bias;
   desc.DepthBiasClamp = depth_bias_clamp;
   desc.SlopeScaledDepthBias = slope_scaled_depth_bias;
   memset(raster_mem, 0, 4096);
   memset(&hRaster, 0, sizeof(hRaster));
   hRaster.pDrvPrivate = raster_mem;
   CHECK(d3d12_rasterizer_state_calc_private_size(make_device(), &desc) > 0 &&
         d3d12_rasterizer_state_calc_private_size(make_device(), &desc) <=
            4096);
   d3d12_rasterizer_state_create(make_device(), &desc, hRaster);

   memset(&args, 0, sizeof(args));
   args.hVertexShader = gfx_vs;
   args.hPixelShader = gfx_ps;
   args.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   args.hBlendState = gfx_blend;
   args.SampleMask = 0;
   args.hRasterizerState = hRaster;
   args.hDepthStencilState = gfx_ds;
   args.hElementLayout = gfx_layout;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;

   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   return hPso;
}

/* 带强制采样数的图形管线状态：光栅化描述取缺省的一份并把 ForcedSampleCount 写成
 * forced，采样描述的 Count 由调用方给；其余与 create_gfx_pso 相同（一个
 * R8G8B8A8_UNORM 渲染目标、三角形拓扑、两元素的输入布局、没有深度模板附件）。
 * raster_mem 由调用方给一段 4096 字节的内存，光栅化状态对象建在那里，调用方负责
 * 它在管线状态建成之前有效。 */
static D3D12DDI_HPIPELINESTATE
create_gfx_pso_forced(unsigned char **mem_ptr, unsigned char *raster_mem,
                      unsigned forced, unsigned sample_count)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_RASTERIZER_DESC_0102 desc = default_rasterizer_desc();
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   D3D12DDI_HRASTERIZERSTATE hRaster;
   unsigned char *mem =
      (unsigned char *)calloc(1, d3d12_pipeline_gfx_private_size());

   CHECK(mem != NULL);
   *mem_ptr = mem;

   desc.ForcedSampleCount = forced;
   memset(raster_mem, 0, 4096);
   memset(&hRaster, 0, sizeof(hRaster));
   hRaster.pDrvPrivate = raster_mem;
   CHECK(d3d12_rasterizer_state_calc_private_size(make_device(), &desc) > 0 &&
         d3d12_rasterizer_state_calc_private_size(make_device(), &desc) <= 4096);
   d3d12_rasterizer_state_create(make_device(), &desc, hRaster);

   memset(&args, 0, sizeof(args));
   args.hVertexShader = gfx_vs;
   args.hPixelShader = gfx_ps;
   args.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   args.hBlendState = gfx_blend;
   args.SampleMask = 0;
   args.hRasterizerState = hRaster;
   args.hDepthStencilState = gfx_ds;
   args.hElementLayout = gfx_layout;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = sample_count;
   args.SampleDesc.Quality = 0;
   args.NodeMask = 0x1;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;

   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   return hPso;
}

/* 建一个带流输出声明的着色器对象（顶点种类）：签名与声明由调用方给，对象自己复
 * 制它们，因此两组数组可以是栈上的。哈希与 create_gfx_shader 的相同——同一个顶点
 * 程序的两种放法不写"哈希不同"一行。 */
static D3D12DDI_HSHADER
create_so_shader(unsigned char *mem,
                 D3D12DDIARG_SIGNATURE_ENTRY_0012 *inputs, unsigned input_count,
                 D3D12DDIARG_SIGNATURE_ENTRY_0012 *outputs,
                 unsigned output_count,
                 const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *decl,
                 unsigned decl_count, const uint32_t *strides,
                 unsigned stride_count)
{
   D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 args;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   const struct d3d12_dxil_corpus_entry *entry =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION];
   D3D12DDI_HSHADER h;
   SIZE_T size;
   unsigned i;

   memset(&sig, 0, sizeof(sig));
   sig.pInputSignature = inputs;
   sig.NumInputSignatureEntries = input_count;
   sig.pOutputSignature = outputs;
   sig.NumOutputSignatureEntries = output_count;
   memset(&args, 0, sizeof(args));
   args.CreateShader.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   args.CreateShader.pShaderCode = (const UINT *)entry->code;
   args.CreateShader.IOSignatures.Standard = &sig;
   args.CreateShader.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   args.CreateShader.LibraryReference.hLibrary.pDrvPrivate = NULL;
   for (i = 0; i < sizeof(args.CreateShader.ShaderCodeHash.Hash); i++)
      args.CreateShader.ShaderCodeHash.Hash[i] = (BYTE)(0x40u + i);
   args.pOutputStreamDecl = decl;
   args.NumEntries = decl_count;
   args.BufferStridesInBytes = strides;
   args.NumStrides = stride_count;
   args.RasterizedStream = 0;
   size = d3d12_shader_calc_private_stream_output_size(make_device(), &args);
   CHECK(size > 0 && size <= 8192);
   memset(mem, 0, 8192);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   d3d12_shader_create_stream_output(make_device(), &args, h);
   return h;
}

/* 用例 A 的输出签名（5 条）与声明（7 条）：位置 0 整寄存器、寄存器 1 的两次半个
 * 寄存器、寄存器 2 的 .xyz、间隔条目与寄存器 3 的两次。取值与图形管线状态用例里
 * 的用例 A 相同。 */
static void
fill_so_case_a(D3D12DDIARG_SIGNATURE_ENTRY_0012 *sig,
               D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *decl)
{
   signature_entry(&sig[0], D3D12_SO_SV_POSITION, 0, 0xF);
   signature_entry(&sig[1], D3D12_SO_SV_USER, 1, 0x3);
   signature_entry(&sig[2], D3D12_SO_SV_USER, 1, 0xC);
   signature_entry(&sig[3], D3D12_SO_SV_USER, 2, 0x7);
   signature_entry(&sig[4], D3D12_SO_SV_USER, 3, 0xF);

   memset(decl, 0, 7 * sizeof(*decl));
   decl[0].Stream = 0;
   decl[0].OutputSlot = 0;
   decl[0].RegisterIndex = 0;
   decl[0].RegisterMask = 0xF;
   decl[1].Stream = 0;
   decl[1].OutputSlot = 0;
   decl[1].RegisterIndex = 1;
   decl[1].RegisterMask = 0xF;
   decl[2].Stream = 0;
   decl[2].OutputSlot = 1;
   decl[2].RegisterIndex = 2;
   decl[2].RegisterMask = 0x3;
   decl[3].Stream = 0;
   decl[3].OutputSlot = 1;
   decl[3].RegisterIndex = D3D12_SO_GAP_REGISTER;
   decl[3].RegisterMask = 0x3;
   decl[4].Stream = 0;
   decl[4].OutputSlot = 1;
   decl[4].RegisterIndex = 2;
   decl[4].RegisterMask = 0x4;
   decl[5].Stream = 0;
   decl[5].OutputSlot = 1;
   decl[5].RegisterIndex = 3;
   decl[5].RegisterMask = 0x8;
   decl[6].Stream = 0;
   decl[6].OutputSlot = 1;
   decl[6].RegisterIndex = 3;
   decl[6].RegisterMask = 0x1;
}

/* 带流输出的图形管线状态：带流输出的对象放在几何句柄里（种类是顶点，运行时对
 * "有流输出而没有几何着色器"的一种放法），顶点与像素段与 pso_gfx 相同。 */
static D3D12DDI_HPIPELINESTATE
create_so_pso(unsigned char **mem_ptr)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   struct d3d12_pipeline_gfx_stream_output so;
   unsigned char *mem;

   fill_so_case_a(gfx_so_out, gfx_so_decl);
   gfx_so = create_so_shader(gfx_so_mem, gfx_pos_in, 2, gfx_so_out, 5,
                             gfx_so_decl, 7, gfx_so_strides, 2);

   mem = (unsigned char *)calloc(1, d3d12_pipeline_gfx_private_size());
   CHECK(mem != NULL);
   *mem_ptr = mem;
   memset(&args, 0, sizeof(args));
   args.hVertexShader = gfx_vs;
   args.hGeometryShader = gfx_so;
   args.hPixelShader = gfx_ps;
   args.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   args.hBlendState = gfx_blend;
   args.SampleMask = 0;
   args.hRasterizerState = gfx_raster;
   args.hDepthStencilState = gfx_ds;
   args.hElementLayout = gfx_layout;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   /* 摘要：源阶段顶点、7 项、两个步长。没有流输出的管线状态回假。 */
   memset(&so, 0, sizeof(so));
   CHECK(d3d12_pipeline_gfx_stream_output(hPso.pDrvPrivate, &so));
   CHECK(so.stage == D3D12_SO_STAGE_VERTEX && so.item_count == 7);
   CHECK(so.strides[0] == 32 && so.strides[1] == 28);
   return hPso;
}

/* 计算管线状态（拒绝"不是图形管线状态"的用例用）。 */
static D3D12DDI_HPIPELINESTATE
create_compute_pso(unsigned char **mem_ptr){
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   unsigned char *mem;

   mem = (unsigned char *)calloc(1, 512);
   CHECK(mem != NULL);
   *mem_ptr = mem;
   memset(&args, 0, sizeof(args));
   args.hComputeShader = compute_shader;
   args.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   args.SampleMask = 0xffffffff;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.ViewInstancingDesc.ViewInstanceCount = 0;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   return hPso;
}

/* 图形管线状态的建立核对渲染目标与深度格式的附件特性位。假后端的缺省值不含
 * COLOR_ATTACHMENT，d3d12_fake_backend_reset 又把改过的值恢复成缺省；建图形管线
 * 状态之前（setup 与之后建管线状态的用例）按这一份取值设一次。 */
static void
set_pso_format_features(void)
{
   d3d12_fake_backend_set_format_features(
      D3D12_FAKE_BACKEND_FORMAT_OPTIMAL |
         D3D12_FORMAT_FEATURE_COLOR_ATTACHMENT |
         D3D12_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT,
      D3D12_FAKE_BACKEND_FORMAT_LINEAR, D3D12_FAKE_BACKEND_FORMAT_BUFFER,
      D3D12_FAKE_BACKEND_FORMAT_SAMPLES);
}

/* 建齐绘制用例要的对象。在设备建好之后调一次；纹理、描述符堆、根签名、三种
 * 状态对象、输入布局、三个着色器与四个管线状态都留到 main 的收尾拆。 */
static void
setup_graphics_resources(void)
{
   D3D12DDI_HDEVICE hDevice = make_device();
   D3D12DDI_HROOTSIGNATURE hRs;

   set_pso_format_features();

   CHECK(create_target_texture(
            rt_tex_heap, rt_tex_res,
            target_texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM,
                                D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET,
                                1)) == S_OK);
   CHECK(create_target_texture(
            msaa_tex_heap, msaa_tex_res,
            target_texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM,
                                D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET,
                                4)) == S_OK);
   CHECK(create_target_texture(
            bgra_tex_heap, bgra_tex_res,
            target_texture_desc(DXGI_FORMAT_B8G8R8A8_UNORM,
                                D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET,
                                1)) == S_OK);
   CHECK(create_target_texture(
            ds_tex_heap, ds_tex_res,
            target_texture_desc(DXGI_FORMAT_D24_UNORM_S8_UINT,
                                D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL,
                                1)) == S_OK);
   {
      D3D12DDIARG_CREATERESOURCE_0109 desc =
         target_texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM,
                             D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET, 1);

      desc.DepthOrArraySize = TEST_LAYERED_TARGET_LAYERS;
      CHECK(create_target_texture(lay_tex_heap, lay_tex_res, desc) == S_OK);
      desc.DepthOrArraySize = TEST_DEEP_TARGET_LAYERS;
      CHECK(create_target_texture(deep_tex_heap, deep_tex_res, desc) == S_OK);
   }
   CHECK(create_target_heap(D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV,
                            TEST_RTV_HEAP_COUNT, &rtv_heap_mem) == S_OK);
   CHECK(create_target_heap(D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV,
                            TEST_DSV_HEAP_COUNT, &dsv_heap_mem) == S_OK);
   write_rtv(0);
   write_rtv(1);
   write_rtv(2);
   write_rtv(3);
   write_rtv(4);
   write_dsv(0, 0);
   write_dsv(1, 1);

   gfx_rs_mem = create_root_signature_mem(4);
   gfx_rs_empty_mem = create_root_signature_mem(0);

   /* 开发板实测的顶点输出签名（一个 SV_Position）与两元素布局的输入签名。 */
   memset(gfx_vs_out, 0, sizeof(gfx_vs_out));
   signature_entry(&gfx_vs_out[0], 1, 0, 0xf);
   memset(gfx_pos_in, 0, sizeof(gfx_pos_in));
   signature_entry(&gfx_pos_in[0], 0, 0, 0x7);
   signature_entry(&gfx_pos_in[1], 0, 1, 0x3);

   gfx_vs = create_gfx_shader(TEST_SHADER_VERTEX,
                              &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                              gfx_vs_mem, gfx_pos_in, 2, gfx_vs_out, 1);
   gfx_ps = create_gfx_shader(TEST_SHADER_PIXEL,
                              &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                              gfx_ps_mem, NULL, 0, NULL, 0);
   compute_shader =
      create_gfx_shader(TEST_SHADER_COMPUTE,
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY],
                        gfx_cs_mem, NULL, 0, NULL, 0);

   /* 网格管线用的两段：网格段（顶点输出 SV_Position 与 COLOR0）与读 COLOR0 的
    * 像素段，签名与 d3d12_pipeline_gfx_test.c 的网格用例相同。 */
   memset(gfx_ms_out, 0, sizeof(gfx_ms_out));
   signature_entry(&gfx_ms_out[0], 1, 0, 0xf);
   signature_entry(&gfx_ms_out[1], 0, 1, 0xf);
   memset(gfx_ms_ps_in, 0, sizeof(gfx_ms_ps_in));
   signature_entry(&gfx_ms_ps_in[0], 0, 1, 0xf);
   gfx_ms = create_mesh_shader(
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_MS_TRI], gfx_ms_mem, gfx_ms_out, 2,
      NULL, 0);
   gfx_ms_ps = create_gfx_shader(
      TEST_SHADER_PIXEL, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_PS_MESH_COLOR],
      gfx_ms_ps_mem, gfx_ms_ps_in, 1, NULL, 0);

   memset(gfx_blend_mem, 0, sizeof(gfx_blend_mem));
   {
      D3D12DDI_BLEND_DESC_0010 desc = default_blend_desc();

      memset(&gfx_blend, 0, sizeof(gfx_blend));
      gfx_blend.pDrvPrivate = gfx_blend_mem;
      CHECK(d3d12_blend_state_calc_private_size(hDevice, &desc) > 0);
      d3d12_blend_state_create(hDevice, &desc, gfx_blend);
   }
   memset(gfx_ds_mem, 0, sizeof(gfx_ds_mem));
   {
      D3D12DDI_DEPTH_STENCIL_DESC_0095 desc = default_depth_stencil_desc();

      memset(&gfx_ds, 0, sizeof(gfx_ds));
      gfx_ds.pDrvPrivate = gfx_ds_mem;
      CHECK(d3d12_depth_stencil_state_calc_private_size(hDevice, &desc) > 0);
      d3d12_depth_stencil_state_create(hDevice, &desc, gfx_ds);
   }
   /* 模板测试开着的一份：只读 DSV 的用例用它（写掩码的派生值从 0xff 被只读
    * 标志压到 0，可写的那一次回到 0xff，两者能分开核对）。 */
   memset(gfx_ds_stencil_mem, 0, sizeof(gfx_ds_stencil_mem));
   {
      D3D12DDI_DEPTH_STENCIL_DESC_0095 desc = default_depth_stencil_desc();

      desc.StencilEnable = 1;
      memset(&gfx_ds_stencil, 0, sizeof(gfx_ds_stencil));
      gfx_ds_stencil.pDrvPrivate = gfx_ds_stencil_mem;
      CHECK(d3d12_depth_stencil_state_calc_private_size(hDevice, &desc) > 0);
      d3d12_depth_stencil_state_create(hDevice, &desc, gfx_ds_stencil);
   }
   memset(gfx_raster_mem, 0, sizeof(gfx_raster_mem));
   {
      D3D12DDI_RASTERIZER_DESC_0102 desc = default_rasterizer_desc();

      memset(&gfx_raster, 0, sizeof(gfx_raster));
      gfx_raster.pDrvPrivate = gfx_raster_mem;
      CHECK(d3d12_rasterizer_state_calc_private_size(hDevice, &desc) > 0);
      d3d12_rasterizer_state_create(hDevice, &desc, gfx_raster);
   }
   memset(gfx_elements, 0, sizeof(gfx_elements));
   gfx_elements[0].InputSlot = 0;
   gfx_elements[0].AlignedByteOffset = 0;
   gfx_elements[0].Format = DXGI_FORMAT_R32G32B32_FLOAT;
   gfx_elements[0].InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   gfx_elements[0].InputRegister = 0;
   gfx_elements[1].InputSlot = 0;
   gfx_elements[1].AlignedByteOffset = 12;
   gfx_elements[1].Format = DXGI_FORMAT_R32G32_FLOAT;
   gfx_elements[1].InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   gfx_elements[1].InputRegister = 1;
   {
      D3D12DDIARG_CREATEELEMENTLAYOUT_0010 args;

      memset(&args, 0, sizeof(args));
      args.pVertexElements = gfx_elements;
      args.NumElements = 2;
      args.LibraryReference.hLibrary.pDrvPrivate = NULL;
      memset(gfx_layout_mem, 0, sizeof(gfx_layout_mem));
      memset(&gfx_layout, 0, sizeof(gfx_layout));
      gfx_layout.pDrvPrivate = gfx_layout_mem;
      CHECK(d3d12_element_layout_calc_private_size(hDevice, &args) > 0);
      d3d12_element_layout_create(hDevice, &args, gfx_layout);
   }

   pso_gfx = create_gfx_pso(&pso_gfx_mem, false,
                            D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED);
   pso_gfx2 = create_gfx_pso(&pso_gfx2_mem, false,
                             D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED);
   pso_gfx_ds = create_gfx_pso(&pso_gfx_ds_mem, true,
                               D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED);
   pso_gfx_strip = create_gfx_pso(
      &pso_gfx_strip_mem, false,
      D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF);
   /* 带流输出的管线状态：源阶段是顶点，对象放在几何句柄里。 */
   pso_gfx_so = create_so_pso(&pso_gfx_so_mem);
   pso_compute = create_compute_pso(&pso_compute_mem);
   pso_mesh = create_mesh_pso(&pso_mesh_mem, gfx_ms, gfx_ms_ps);
   (void)hRs;
   sink_reset();
}

static void
teardown_graphics_resources(void)
{
   d3d12_pipeline_destroy(make_device(), pso_compute);
   d3d12_pipeline_destroy(make_device(), pso_mesh);
   d3d12_pipeline_destroy(make_device(), pso_gfx_so);
   d3d12_pipeline_destroy(make_device(), pso_gfx_strip);
   d3d12_pipeline_destroy(make_device(), pso_gfx_ds);
   d3d12_pipeline_destroy(make_device(), pso_gfx2);
   d3d12_pipeline_destroy(make_device(), pso_gfx);
   free(pso_mesh_mem);
   free(pso_compute_mem);
   free(pso_gfx_so_mem);
   free(pso_gfx_strip_mem);
   free(pso_gfx_ds_mem);
   free(pso_gfx2_mem);
   free(pso_gfx_mem);
   d3d12_shader_destroy(make_device(), gfx_so);
   d3d12_shader_destroy(make_device(), gfx_ms_ps);
   d3d12_shader_destroy(make_device(), gfx_ms);
   d3d12_shader_destroy(make_device(), compute_shader);
   d3d12_shader_destroy(make_device(), gfx_ps);
   d3d12_shader_destroy(make_device(), gfx_vs);
   d3d12_element_layout_destroy(make_device(), gfx_layout);
   d3d12_rasterizer_state_destroy(make_device(), gfx_raster);
   d3d12_depth_stencil_state_destroy(make_device(), gfx_ds_stencil);
   d3d12_depth_stencil_state_destroy(make_device(), gfx_ds);
   d3d12_blend_state_destroy(make_device(), gfx_blend);
   destroy_root_signature_mem(gfx_rs_empty_mem);
   destroy_root_signature_mem(gfx_rs_mem);
   destroy_target_heap(dsv_heap_mem);
   destroy_target_heap(rtv_heap_mem);
   destroy_target_texture(ds_tex_heap, ds_tex_res);
   destroy_target_texture(deep_tex_heap, deep_tex_res);
   destroy_target_texture(lay_tex_heap, lay_tex_res);
   destroy_target_texture(bgra_tex_heap, bgra_tex_res);
   destroy_target_texture(msaa_tex_heap, msaa_tex_res);
   destroy_target_texture(rt_tex_heap, rt_tex_res);
   CHECK(mem_is_zero(rt_tex_res, sizeof(rt_tex_res)));
   CHECK(mem_is_zero(ds_tex_res, sizeof(ds_tex_res)));
   CHECK(mem_is_zero(lay_tex_res, sizeof(lay_tex_res)));
   CHECK(mem_is_zero(deep_tex_res, sizeof(deep_tex_res)));
   sink_reset();
}

/* ---- 绘制的状态设置 -------------------------------------------------------- */

/* 渲染目标：rt_count 个颜色槽（槽 i 是 RTV 堆的第 i 条）与可选的 DSV 槽。 */
static void
om_set(uint32_t rt_count, uint32_t dsv_index)
{
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[D3D12_CMD_RT_MAX_RENDER_TARGETS];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dsv;
   uint32_t i;

   for (i = 0; i < rt_count && i < D3D12_CMD_RT_MAX_RENDER_TARGETS; i++)
      rts[i] = rtv_cpu_at(i);
   memset(&dsv, 0, sizeof(dsv));
   if (dsv_index != UINT32_MAX)
      dsv = dsv_cpu_at(dsv_index);
   cl_table.pfnOMSetRenderTargets(
      list_handle(), rt_count,
      rt_count > 0 ? rts : NULL, FALSE,
      dsv_index != UINT32_MAX ? &dsv : NULL);
}

/* 视口与裁剪框各一个 64×64、混合系数 1、1、1、1、模板参考值 0。 */
static void
set_viewport_scissor_blend(void)
{
   D3D12DDI_VIEWPORT vp;
   D3D12DDI_RECT rect;
   FLOAT blend[4] = { 1.0f, 1.0f, 1.0f, 1.0f };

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

/* 顶点缓冲（槽 0 与槽 3，槽 3 不被两元素布局引用）与 16 位索引缓冲。 */
static D3D12DDI_INDEX_BUFFER_VIEW ib_view;

static void
set_vertex_index_buffers(void)
{
   D3D12DDI_VERTEX_BUFFER_VIEW views[2];

   memset(views, 0, sizeof(views));
   views[0].BufferLocation = TEST_GPU_ADDRESS;
   views[0].SizeInBytes = 4096;
   views[0].StrideInBytes = 20;
   views[1].BufferLocation = TEST_GPU_ADDRESS + 8192;
   views[1].SizeInBytes = 1024;
   views[1].StrideInBytes = 8;
   cl_table.pfnIASetVertexBuffers(list_handle(), 0, 1, &views[0]);
   cl_table.pfnIASetVertexBuffers(list_handle(), 3, 1, &views[1]);
   ib_view.BufferLocation = TEST_GPU_ADDRESS + 16384;
   ib_view.SizeInBytes = 1024;
   ib_view.Format = DXGI_FORMAT_R16_UINT;
   cl_table.pfnIASetIndexBuffer(list_handle(), &ib_view);
}

/* 一次合法的绘制前置：根签名与一个根常量、管线状态、拓扑（三角形列表）、顶
 * 点与索引缓冲、视口与裁剪框、混合系数与模板参考值、一个颜色渲染目标。 */
static void
begin_valid_draw(void)
{
   D3D12DDI_HROOTSIGNATURE hRs;

   create_list();
   reset_list();
   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = gfx_rs_mem;
   cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
   cl_table.pfnSetGraphicsRoot32BitConstant(list_handle(), 0, 0x12345678u, 0);
   cl_table.pfnSetPipelineState(list_handle(), pso_gfx);
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)4);
   set_vertex_index_buffers();
   set_viewport_scissor_blend();
   om_set(1, UINT32_MAX);
}

/* 与 begin_valid_draw 同一份前置，管线状态与颜色槽由调用方给（视图实例化的用例
 * 换自己的管线状态与分层目标的 RTV 槽）。建立与复位的后端记录照同一写法清掉。 */
static void *
begin_valid_draw_vinst(D3D12DDI_HPIPELINESTATE pso, uint32_t rtv_index)
{
   D3D12DDI_HROOTSIGNATURE hRs;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   void *cmdbuf;

   create_list();
   reset_list();
   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = gfx_rs_mem;
   cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
   cl_table.pfnSetGraphicsRoot32BitConstant(list_handle(), 0, 0x12345678u, 0);
   cl_table.pfnSetPipelineState(list_handle(), pso);
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)4);
   set_vertex_index_buffers();
   set_viewport_scissor_blend();
   rts[0] = rtv_cpu_at(rtv_index);
   cl_table.pfnOMSetRenderTargets(list_handle(), 1, rts, FALSE, NULL);
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   d3d12_fake_backend_reset();
   sink_reset();
   return cmdbuf;
}

/* 后端调用的次序（d3d12_fake_backend_step 的全序，含绘制与绑定的记录）。 */
static void
check_step(unsigned index, const char *want)
{
   const char *name = d3d12_fake_backend_step((int)index);

   CHECK(name != NULL && strcmp(name, want) == 0);
}

static void
check_steps(const char *const *want, unsigned count)
{
   unsigned i;

   CHECK(d3d12_fake_backend_step_count() == (int)count);
   for (i = 0; i < count; i++)
      check_step(i, want[i]);
}

/* 上一次绘制之后后端没有被调过（拒绝与空绘制的核对用）。 */
static void
check_no_backend_calls(void)
{
   CHECK(d3d12_fake_backend_step_count() == 0);
   CHECK(draw_count("draw:draw") == 0);
   CHECK(draw_count("draw:draw_indexed") == 0);
}

/* 后端总表名字序列的快照与两份快照的逐条核对（d3d12_cmd_bundle_test.c 的同
 * 名助手同一写法）：Bundle 回放与直接录制的次序核对用。 */
#define STEP_SNAPSHOT D3D12_FAKE_BACKEND_STEPS
struct draw_step_snapshot {
   const char *names[STEP_SNAPSHOT];
   int count;
};

static void
snapshot_steps(struct draw_step_snapshot *out)
{
   int n = d3d12_fake_backend_step_count();
   int i;

   memset(out, 0, sizeof(*out));
   out->count = n > STEP_SNAPSHOT ? STEP_SNAPSHOT : n;
   for (i = 0; i < out->count; i++)
      out->names[i] = d3d12_fake_backend_step(i);
}

static void
check_same_steps(const struct draw_step_snapshot *a,
                 const struct draw_step_snapshot *b)
{
   int i;

   if (a->count != b->count) {
      fprintf(stderr, "steps A (%d):", a->count);
      for (i = 0; i < a->count; i++)
         fprintf(stderr, " %s", a->names[i] ? a->names[i] : "(null)");
      fprintf(stderr, "\nsteps B (%d):", b->count);
      for (i = 0; i < b->count; i++)
         fprintf(stderr, " %s", b->names[i] ? b->names[i] : "(null)");
      fprintf(stderr, "\n");
   }
   CHECK(a->count == b->count);
   for (i = 0; i < a->count && i < b->count; i++)
      CHECK(a->names[i] != NULL && b->names[i] != NULL &&
            strcmp(a->names[i], b->names[i]) == 0);
}

/* ---- 两类绘制的用例 -------------------------------------------------------- */

/* 绑定记录的最近一条（推根常量等四项共用一份记录，按名字找）。 */
static const struct d3d12_fake_backend_bind_call *
bind_last(const char *name)
{
   int n = d3d12_fake_backend_bind_call_count();
   int i;

   for (i = n - 1; i >= 0; i--) {
      const struct d3d12_fake_backend_bind_call *call =
         d3d12_fake_backend_bind_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         return call;
   }
   return NULL;
}

/* 按合法前置建出状态，再清掉建立与复位的后端记录：绘制的调用次序从 0 起，
 * 命令缓冲指针先取下来（清记录之后取不到）。 */
static void *
begin_draw_recording(void)
{
   void *cmdbuf;

   begin_valid_draw();
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   d3d12_fake_backend_reset();
   sink_reset();
   return cmdbuf;
}

/* 绘制前的公共函数单独调用：成功时后端总表与一次 DrawInstanced 在录绘制之前的
 * 13 项逐条相同，不录绘制，脏位全清、交回的管线状态是设的那一份；带索引而没有
 * 索引缓冲时回假、写原因、不录任何命令、列表留在录制态。 */
static void
case_draw_prepare(void)
{
   static const char *const order[] = {
      "draw:begin_rendering",         "draw:bind_gfx_shaders",
      "draw:set_gfx_state",           "draw:set_topology",
      "draw:bind_vertex_buffers",     "draw:bind_index_buffer",
      "draw:set_viewports",           "draw:set_scissors",
      "draw:set_blend_constants",     "draw:set_stencil_reference",
      "draw:set_depth_bias",          "draw:set_depth_stencil_write",
      "bind:cmd_bind_heap_sets",      "bind:cmd_push_root",
   };
   void *cmdbuf = begin_draw_recording();
   const void *pipeline = NULL;

   CHECK(d3d12_cmd_draw_prepare(list_handle(), "pfnDrawInstanced",
                                (struct d3d12_cmd_list *)list_mem, &dev_mem,
                                cmdbuf, false, NULL, &pipeline) == true);
   check_steps(order, 14);
   CHECK(pipeline == pso_gfx.pDrvPrivate);
   CHECK(draw_count("draw:draw") == 0);
   CHECK(draw_count("draw:draw_indexed") == 0);
   CHECK(state_ptr()->dirty == 0);
   destroy_list();

   /* 带索引而没有索引缓冲：拒绝在前端，不录任何命令。 */
   cmdbuf = begin_draw_recording();
   cl_table.pfnIASetIndexBuffer(list_handle(), NULL);
   d3d12_fake_backend_reset();
   sink_reset();
   pipeline = NULL;
   CHECK(d3d12_cmd_draw_prepare(list_handle(), "pfnDrawIndexedInstanced",
                                (struct d3d12_cmd_list *)list_mem, &dev_mem,
                                cmdbuf, true, NULL, &pipeline) == false);
   CHECK(sink_contains("no index buffer is set"));
   check_no_backend_calls();
   CHECK(pipeline == NULL);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   destroy_list();
   sink_reset();
}

/* 一次非索引绘制的刷新次序与参数：开通道 → 管线状态与两段着色器 → 拓扑与条
 * 带切断 → 顶点缓冲 → 索引缓冲 → 动态状态一步 → 只读 DSV 下的写入 → 图形根
 * 参数上传 → 录绘制。每一项的入参逐字段核对。 */
static void
case_draw_instanced_order(void)
{
   static const char *const order[] = {
      "draw:begin_rendering",       "draw:bind_gfx_shaders",
      "draw:set_gfx_state",         "draw:set_topology",
      "draw:bind_vertex_buffers",   "draw:bind_index_buffer",
      "draw:set_viewports",         "draw:set_scissors",
      "draw:set_blend_constants",   "draw:set_stencil_reference",
      "draw:set_depth_bias",        "draw:set_depth_stencil_write",
      "bind:cmd_bind_heap_sets",    "bind:cmd_push_root",
      "draw:draw",
   };
   const struct d3d12_fake_backend_draw_call *call;
   const struct d3d12_fake_backend_bind_call *push;
   void *cmdbuf = begin_draw_recording();

   cl_table.pfnDrawInstanced(list_handle(), 3, 2, 7, 1);
   check_steps(order, 15);

   /* 开通道：一个颜色附件、没有深度模板、区域与层数取附件的尺寸。 */
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->color_count == 1 && call->color_views[0] != NULL);
   CHECK(call->depth_attach == false && call->stencil_attach == false);
   CHECK(call->area_width == 64 && call->area_height == 64);
   CHECK(call->layers == 1);

   /* 两段着色器是管线状态里的那两份；图形状态摘要的标量来自同一个管线状态。 */
   call = draw_last("draw:bind_gfx_shaders");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->vertex_shader ==
         d3d12_pipeline_gfx_get_vertex_shader(pso_gfx.pDrvPrivate));
   CHECK(call->geometry_shader == NULL);
   CHECK(call->fragment_shader ==
         d3d12_pipeline_gfx_get_fragment_shader(pso_gfx.pDrvPrivate));
   /* 没有细分段的管线：外壳与域两段照空交到后端。 */
   CHECK(call->hull_shader == NULL && call->domain_shader == NULL);
   call = draw_last("draw:set_gfx_state");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->gfx_render_target_count == 1);
   CHECK(call->gfx_sample_count == 1);
   CHECK(call->gfx_topology_type == D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
   CHECK(call->gfx_has_pixel == true);

   /* 拓扑：三角形列表换成 Vulkan 的 3，条带切断关着不重启。 */
   call = draw_last("draw:set_topology");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->topology == D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_LIST);
   CHECK(call->restart_enable == false);

   /* 顶点缓冲：只绑管线状态顶点输入引用到的槽 0（槽 3 设过但不被引用）。 */
   call = draw_last("draw:bind_vertex_buffers");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->vb_first == 0 && call->vb_count == 1);
   CHECK(call->buffers[0] != NULL);
   CHECK(call->vb_offsets[0] == 0);
   CHECK(call->vb_sizes[0] == 4096);
   CHECK(call->vb_strides[0] == 20);

   /* 索引缓冲：偏移是地址减登记区间的起点，16 位索引。 */
   call = draw_last("draw:bind_index_buffer");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->index_buffer != NULL);
   CHECK(call->index_offset == 16384);
   CHECK(call->index_size == 1024);
   CHECK(call->index_type == D3D12_DRAW_INDEX_TYPE_UINT16);

   /* 动态状态四项：视口按 Y 翻转、裁剪框照存、混合系数与模板参考值照交。 */
   call = draw_last("draw:set_viewports");
   CHECK(call != NULL && call->cmdbuf == cmdbuf && call->viewport_count == 1);
   CHECK(call->viewports[0][0] == 0.0f && call->viewports[0][1] == 64.0f);
   CHECK(call->viewports[0][2] == 64.0f && call->viewports[0][3] == -64.0f);
   CHECK(call->viewports[0][4] == 0.0f && call->viewports[0][5] == 1.0f);
   call = draw_last("draw:set_scissors");
   CHECK(call != NULL && call->cmdbuf == cmdbuf && call->scissor_count == 1);
   CHECK(call->scissors[0][0] == 0 && call->scissors[0][1] == 0);
   CHECK(call->scissors[0][2] == 64 && call->scissors[0][3] == 64);
   call = draw_last("draw:set_blend_constants");
   CHECK(call != NULL && call->blend_constants[0] == 1.0f);
   CHECK(call->blend_constants[3] == 1.0f);
   call = draw_last("draw:set_stencil_reference");
   CHECK(call != NULL && call->stencil_reference_front == 0 &&
         call->stencil_reference_back == 0);
   /* 深度偏移：管线状态的光栅化描述没有深度偏移、列表也没有设过，换管线状态
    * 之后的这一次刷新按管线状态的三值设：开关关、三个值 0。 */
   call = draw_last("draw:set_depth_bias");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->depth_bias_enable == false);
   CHECK(call->depth_bias_constant == 0.0f && call->depth_bias_clamp == 0.0f &&
         call->depth_bias_slope == 0.0f);

   /* 只读 DSV 下的写入：没有绑深度模板，取管线状态的深度写与模板掩码。这一
    * 份管线状态的 DSVFormat 是 UNKNOWN，深度测试与写入按格式滤掉（描述的
    * DepthWriteMask=1 不进管线），深度写为假；模板测试关着，掩码的派生值为 0。 */
   call = draw_last("draw:set_depth_stencil_write");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->depth_write_enable == false);
   CHECK(call->stencil_write_mask == 0);

   /* 图形根参数上传：一个根常量参数、四个双字。 */
   push = bind_last("bind:cmd_push_root");
   CHECK(push != NULL && push->dwords == 4);

   /* 录绘制：顶点数、实例数、首顶点与首实例。 */
   call = draw_last("draw:draw");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->draw_count == 3 && call->instance_count == 2);
   CHECK(call->first == 7 && call->first_instance == 1);

   /* 刷新完的状态：脏位清空、深度模板写入的记账立起、重交记账是这一份管线
    * 状态。 */
   CHECK(state_ptr()->dirty == 0);
   CHECK(state_ptr()->ds_write_set == true);
   CHECK(d3d12_cmd_list_gfx_bound((const struct d3d12_cmd_list *)list_mem) ==
         pso_gfx.pDrvPrivate);

   destroy_list();
   sink_reset();
}

/* 完整绘制路径的两类回归：PSO 先设、另一个动态状态入口触发懒分配时，首次绘制
 * 不发 OMSetDepthBounds 也必须交缺省 0/1；设过列表界限后，只解绑与绑返回 DSV，不切
 * PSO、不重发 OMSetDepthBounds，也必须依次交 ±FLT_MAX 与原列表界限。 */
static void
case_draw_depth_bounds(void)
{
   static _Alignas(16) unsigned char ds_mem[4096];
   D3D12DDI_HDEPTHSTENCILSTATE ds;
   D3D12DDI_HPIPELINESTATE pso;
   D3D12DDI_HROOTSIGNATURE hRs;
   const struct d3d12_fake_backend_draw_call *call;
   unsigned char *pso_mem = NULL;
   void *cmdbuf;

   pso = create_gfx_pso_depth_bounds(&pso_mem, ds_mem, &ds);

   /* PSO 已设置时才由模板参考值入口分配绘制状态，之后不再设深度范围。 */
   create_list();
   reset_list();
   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = gfx_rs_mem;
   cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
   cl_table.pfnSetGraphicsRoot32BitConstant(list_handle(), 0, 0x12345678u, 0);
   cl_table.pfnSetPipelineState(list_handle(), pso);
   CHECK(state_ptr() == NULL);
   cl_table.pfnOmSetStencilRef(list_handle(), 9);
   CHECK(state_ptr() != NULL);
   CHECK(state_ptr()->depth_bounds_min == 0.0f &&
         state_ptr()->depth_bounds_max == 1.0f);
   CHECK((state_ptr()->dirty & D3D12_CMD_DRAW_DIRTY_DEPTH_BOUNDS) != 0);
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)4);
   set_vertex_index_buffers();
   set_viewport_scissor_blend();
   om_set(1, 0);
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:draw") == 1);
   CHECK(draw_count("draw:set_depth_bounds") == 1);
   call = draw_last("draw:set_depth_bounds");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->depth_bounds_min == 0.0f && call->depth_bounds_max == 1.0f);
   destroy_list();

   /* 原列表界限只在这里设一次；后面的 DSV 解绑与绑回都不再重设界限或 PSO。 */
   cmdbuf = begin_draw_recording();
   cl_table.pfnSetPipelineState(list_handle(), pso);
   om_set(1, 0);
   cl_table.pfnOMSetDepthBounds(list_handle(), 0.125f, 0.875f);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);

   CHECK(draw_count("draw:draw") == 1);
   CHECK(draw_count("draw:set_depth_bounds") == 1);
   call = draw_last("draw:set_depth_bounds");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->depth_bounds_min == 0.125f &&
         call->depth_bounds_max == 0.875f);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL && call->depth_attach == true);
   CHECK((state_ptr()->dirty & D3D12_CMD_DRAW_DIRTY_DEPTH_BOUNDS) == 0);

   om_set(1, UINT32_MAX);
   d3d12_fake_backend_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:draw") == 1);
   CHECK(draw_count("draw:set_depth_bounds") == 1);
   call = draw_last("draw:set_depth_bounds");
   CHECK(call != NULL && call->depth_bounds_min == -FLT_MAX &&
         call->depth_bounds_max == FLT_MAX);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL && call->depth_attach == false);
   CHECK(state_ptr()->depth_bounds_min == 0.125f &&
         state_ptr()->depth_bounds_max == 0.875f);

   om_set(1, 0);
   d3d12_fake_backend_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:draw") == 1);
   CHECK(draw_count("draw:set_depth_bounds") == 1);
   call = draw_last("draw:set_depth_bounds");
   CHECK(call != NULL && call->depth_bounds_min == 0.125f &&
         call->depth_bounds_max == 0.875f);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL && call->depth_attach == true);
   CHECK(state_ptr()->depth_bounds_min == 0.125f &&
         state_ptr()->depth_bounds_max == 0.875f);

   destroy_list();
   d3d12_pipeline_destroy(make_device(), pso);
   d3d12_depth_stencil_state_destroy(make_device(), ds);
   free(pso_mem);
   sink_reset();
}

/* 视图实例化的两类绘制：不带实例掩码标志的管线恒用层掩码与第 0 份（掩码设置
 * 不影响它），带标志的按有效掩码选变体、按有效掩码开通道与交图形状态；掩码选
 * 不出视图、附件的层数不够时跳过这一次绘制。数值取自同一组取值。 */
static void
case_view_instancing_draw(void)
{
   /* a 例：两个视图到层 0、1，视口号都是 0（层掩码 0x3、视图号表 0x4）。c 例：
    * 四个视图到层 0、2、4、6，视口号 0～3（层掩码 0x55，带掩码标志、15 份变
    * 体）。 */
   static const D3D12DDI_VIEW_INSTANCE_LOCATION loc_a[2] = {
      { 0, 0 }, { 0, 1 }
   };
   static const D3D12DDI_VIEW_INSTANCE_LOCATION loc_c[4] = {
      { 0, 0 }, { 1, 2 }, { 2, 4 }, { 3, 6 }
   };
   unsigned char *mem_a = NULL;
   unsigned char *mem_c = NULL;
   D3D12DDI_HPIPELINESTATE pso_a = create_gfx_pso_vinst(
      &mem_a, loc_a, 2, D3D12DDI_VIEW_INSTANCING_FLAG_NONE);
   D3D12DDI_HPIPELINESTATE pso_c = create_gfx_pso_vinst(
      &mem_c, loc_c, 4,
      D3D12DDI_VIEW_INSTANCING_FLAG_ENABLE_VIEW_INSTANCE_MASKING);
   const struct d3d12_fake_backend_draw_call *call;
   int shaders;

   /* 8 层的附件、掩码 0（缺省）：一个视图都不选，跳过这次绘制；在开通道之前
    * 就判，后端一条都不录，列表不进出错态。 */
   begin_valid_draw_vinst(pso_c, 3);
   CHECK(state_ptr()->view_instance_mask == 0);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   check_no_backend_calls();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   /* 掩码 0x5（视图 0 与 2）→ 有效层掩码 0x11、变体下标 4；开通道与图形状态
    * 的视图掩码都是 0x11，五段着色器取第 4 份。 */
   cl_table.pfnSetViewInstanceMask(list_handle(), 0x5);
   CHECK(state_ptr()->view_instance_mask == 0x5u);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL && call->view_mask == 0x11u);
   call = draw_last("draw:set_gfx_state");
   CHECK(call != NULL && call->gfx_view_mask == 0x11u);
   call = draw_last("draw:bind_gfx_shaders");
   CHECK(call != NULL &&
         call->vertex_shader ==
            d3d12_pipeline_gfx_get_vertex_shader_variant(pso_c.pDrvPrivate, 4));
   CHECK(call != NULL &&
         call->fragment_shader ==
            d3d12_pipeline_gfx_get_fragment_shader_variant(pso_c.pDrvPrivate, 4));
   CHECK(d3d12_cmd_list_gfx_bound((const struct d3d12_cmd_list *)list_mem) ==
         pso_c.pDrvPrivate);
   CHECK(d3d12_cmd_list_gfx_variant((const struct d3d12_cmd_list *)list_mem) ==
         4);

   /* 掩码 0xffffffff：只看低 4 位（视图个数 4），有效层掩码 0x55、下标 14；通
    * 道的掩码不同，先结束再开（加载 LOAD），图形状态随新掩码重交。 */
   cl_table.pfnSetViewInstanceMask(list_handle(), 0xffffffffu);
   CHECK(state_ptr()->view_instance_mask == 0xffffffffu);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:end_rendering") == 1);
   CHECK(draw_count("draw:begin_rendering") == 2);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL && call->view_mask == 0x55u);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD);
   call = draw_last("draw:set_gfx_state");
   CHECK(call != NULL && call->gfx_view_mask == 0x55u);
   CHECK(d3d12_cmd_list_gfx_variant((const struct d3d12_cmd_list *)list_mem) ==
         14);

   /* 掩码换回 0x5：再一次结束并重开为 0x11。 */
   cl_table.pfnSetViewInstanceMask(list_handle(), 0x5);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:end_rendering") == 2);
   CHECK(draw_count("draw:begin_rendering") == 3);
   CHECK(draw_last("draw:begin_rendering")->view_mask == 0x11u);
   destroy_list();

   /* 附件的层数不够：1 层的渲染目标配 c 例的层掩码与掩码 0x5（需要 5 层）→
    * 写一行原因、跳过，后端一条都不录。 */
   begin_valid_draw_vinst(pso_c, 0);
   sink_reset();
   cl_table.pfnSetViewInstanceMask(list_handle(), 0x5);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   check_no_backend_calls();
   CHECK(sink_contains("view mask 0x00000011 needs 5 layer(s)"));
   CHECK(sink_contains("render target slot 0 has 1"));
   destroy_list();

   /* a 例不带掩码标志：有效掩码恒是层掩码 0x3、变体恒第 0 份；设掩码清掉重交记
    * 账与否都不影响——同一条管线连画两次不重交、不重开通道。 */
   begin_valid_draw_vinst(pso_a, 3);
   cl_table.pfnSetViewInstanceMask(list_handle(), 0xffffffffu);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_last("draw:begin_rendering")->view_mask == 0x3u);
   CHECK(draw_last("draw:set_gfx_state")->gfx_view_mask == 0x3u);
   CHECK(draw_last("draw:bind_gfx_shaders")->vertex_shader ==
         d3d12_pipeline_gfx_get_vertex_shader_variant(pso_a.pDrvPrivate, 0));
   CHECK(d3d12_cmd_list_gfx_variant((const struct d3d12_cmd_list *)list_mem) ==
         0);
   shaders = draw_count("draw:bind_gfx_shaders");
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:bind_gfx_shaders") == shaders);
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(draw_count("draw:end_rendering") == 0);

   /* 复位把掩码清 0（新命令缓冲里是缺省）。 */
   close_list();
   reset_list();
   CHECK(state_ptr()->view_instance_mask == 0);
   destroy_list();

   d3d12_pipeline_destroy(make_device(), pso_c);
   d3d12_pipeline_destroy(make_device(), pso_a);
   free(mem_c);
   free(mem_a);
   sink_reset();
}

/* 视图实例化的逐视图展开：三个视图、视图 0 与 2 到层 1、视图 1 到层 0（同一层号用
 * 两次，逐视图展开），带掩码标志。掩码 0b101 录两次绘制：通道与图形状态是单视图
 * （掩码 0），着色器依次是第 0 份与第 2 份；再画一次只换着色器、不重交图形状态。
 * 附件只有 1 层时层号 1 的两个视图越界，按规范画进 0 号层：绑它们层号 0 的一份
 * （视图 0 是下标 3、视图 2 是下标 4），写一行说明。 */
static void
case_view_instancing_per_view(void)
{
   static const D3D12DDI_VIEW_INSTANCE_LOCATION loc[3] = {
      { 0, 1 }, { 0, 0 }, { 0, 1 }
   };
   unsigned char *mem = NULL;
   D3D12DDI_HPIPELINESTATE pso = create_gfx_pso_vinst(
      &mem, loc, 3, D3D12DDI_VIEW_INSTANCING_FLAG_ENABLE_VIEW_INSTANCE_MASKING);
   const struct d3d12_fake_backend_draw_call *call;
   int binds;
   int states;

   begin_valid_draw_vinst(pso, 3);
   cl_table.pfnSetViewInstanceMask(list_handle(), 0x5);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:draw") == 2);
   CHECK(draw_count("draw:bind_gfx_shaders") == 2);
   CHECK(draw_count("draw:set_gfx_state") == 1);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL && call->view_mask == 0u);
   call = draw_last("draw:set_gfx_state");
   CHECK(call != NULL && call->gfx_view_mask == 0u);
   call = draw_last("draw:bind_gfx_shaders");
   CHECK(call != NULL &&
         call->vertex_shader ==
            d3d12_pipeline_gfx_get_vertex_shader_variant(pso.pDrvPrivate, 2));
   CHECK(d3d12_cmd_list_gfx_variant((const struct d3d12_cmd_list *)list_mem) ==
         2);
   CHECK(state_ptr()->view_loop_count == 2);
   CHECK(state_ptr()->view_loop_next == 2);

   /* 再画一次：同一份管线状态只换回第 0 份着色器，不重交图形状态。 */
   binds = draw_count("draw:bind_gfx_shaders");
   states = draw_count("draw:set_gfx_state");
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:draw") == 4);
   CHECK(draw_count("draw:bind_gfx_shaders") == binds + 2);
   CHECK(draw_count("draw:set_gfx_state") == states);

   /* 掩码 0x2 只画视图 1；掩码 0 一个都不画。 */
   cl_table.pfnSetViewInstanceMask(list_handle(), 0x2);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:draw") == 5);
   CHECK(d3d12_cmd_list_gfx_variant((const struct d3d12_cmd_list *)list_mem) ==
         1);
   cl_table.pfnSetViewInstanceMask(list_handle(), 0x0);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:draw") == 5);
   destroy_list();

   /* 1 层的附件：视图 0 与 2 的层号 1 越出通道的 1 层，正常绘制进 0 号层：两次绘制，
    * 着色器依次是下标 3 与 4（层号 0 的两份），写一行说明，列表不进出错态。视图 1
    * 的层号 0 不越界，掩码 0x7 时三次绘制依次绑下标 3、1、4。 */
   begin_valid_draw_vinst(pso, 0);
   cl_table.pfnSetViewInstanceMask(list_handle(), 0x5);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:draw") == 2);
   CHECK(draw_count("draw:bind_gfx_shaders") == 2);
   CHECK(draw_last("draw:begin_rendering")->view_mask == 0u);
   CHECK(draw_last("draw:bind_gfx_shaders")->vertex_shader ==
         d3d12_pipeline_gfx_get_vertex_shader_variant(pso.pDrvPrivate, 4));
   CHECK(d3d12_cmd_list_gfx_variant((const struct d3d12_cmd_list *)list_mem) ==
         4);
   CHECK(sink_contains("view 0 of pipeline state"));
   CHECK(sink_contains("has RenderTargetArrayIndex 1 but the render pass has "
                       "1 layer(s), this view is drawn into layer 0"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   cl_table.pfnSetViewInstanceMask(list_handle(), 0x7);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:draw") == 5);
   CHECK(state_ptr()->view_loop_count == 3);
   CHECK(state_ptr()->view_loop_variant[0] == 3 &&
         state_ptr()->view_loop_variant[1] == 1 &&
         state_ptr()->view_loop_variant[2] == 4);
   destroy_list();

   d3d12_pipeline_destroy(make_device(), pso);
   free(mem);
   sink_reset();
}

/* 逐视图展开的层号不小于 8 与越过通道层数上限：512 层的附件上通道开成 256 层
 * （D3D12_CMD_PASS_FB_MAX_LAYERS，Mali 的层号输出只取低 8 位）。视图 0 到层 8、
 * 视图 1 到层 300、视图 2 到层 255：层 8 与 255 在通道之内，各绑自己的一份（下标 0、
 * 2）；层 300 不小于 256，按规范画进 0 号层，绑视图 1 层号 0 的一份（三个视图之后的
 * 第二份，下标 4），而不是让硬件把 300 截成 44。 */
static void
case_view_instancing_per_view_deep(void)
{
   static const D3D12DDI_VIEW_INSTANCE_LOCATION loc[3] = {
      { 0, 8 }, { 0, 300 }, { 0, 255 }
   };
   unsigned char *mem = NULL;
   D3D12DDI_HPIPELINESTATE pso =
      create_gfx_pso_vinst(&mem, loc, 3, D3D12DDI_VIEW_INSTANCING_FLAG_NONE);
   struct d3d12_vinst_state vinst;

   CHECK(d3d12_pipeline_gfx_view_instancing(pso.pDrvPrivate, &vinst));
   CHECK(vinst.per_view && d3d12_vinst_compiled_variants(&vinst) == 6u);

   begin_valid_draw_vinst(pso, 4);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:draw") == 3);
   CHECK(draw_count("draw:bind_gfx_shaders") == 3);
   CHECK(draw_count("draw:set_gfx_state") == 1);
   CHECK(draw_last("draw:begin_rendering")->layers == 256u);
   CHECK(draw_last("draw:begin_rendering")->view_mask == 0u);
   CHECK(state_ptr()->view_loop_count == 3);
   CHECK(state_ptr()->view_loop_variant[0] == 0 &&
         state_ptr()->view_loop_variant[1] == 4 &&
         state_ptr()->view_loop_variant[2] == 2);
   CHECK(draw_last("draw:bind_gfx_shaders")->vertex_shader ==
         d3d12_pipeline_gfx_get_vertex_shader_variant(pso.pDrvPrivate, 2));
   CHECK(sink_contains("view 1 of pipeline state"));
   CHECK(sink_contains("has RenderTargetArrayIndex 300 but the render pass has "
                       "256 layer(s), this view is drawn into layer 0"));
   CHECK(!sink_contains("RenderTargetArrayIndex 8 but"));
   CHECK(!sink_contains("RenderTargetArrayIndex 255 but"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   destroy_list();

   /* 8 层的附件：层 8、300、255 都不小于 8，三个视图都绑层号 0 的一份（下标 3、4、
    * 5）。 */
   begin_valid_draw_vinst(pso, 3);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:draw") == 3);
   CHECK(draw_last("draw:begin_rendering")->layers == 8u);
   CHECK(state_ptr()->view_loop_variant[0] == 3 &&
         state_ptr()->view_loop_variant[1] == 4 &&
         state_ptr()->view_loop_variant[2] == 5);
   destroy_list();

   d3d12_pipeline_destroy(make_device(), pso);
   free(mem);
   sink_reset();
}

static void
case_depth_bias(void)
{
   static _Alignas(8) unsigned char raster_mem[4096];
   unsigned char *pso_bias_mem = NULL;
   unsigned char *pso_zero_mem = NULL;
   unsigned char *pso_clamp_mem = NULL;
   unsigned char *pso_board_mem = NULL;
   D3D12DDI_HPIPELINESTATE hPsoBias, hPsoZero, hPsoClamp, hPsoBoard;
   const struct d3d12_fake_backend_draw_call *call;
   void *cmdbuf = begin_draw_recording();

   /* 管线状态 DepthBias=2.0、SlopeScaledDepthBias=1.5、DepthBiasClamp=0.25：
    * 换管线状态之后的第一次绘制按管线状态的三值设一次，开关开；同一管线状态再
    * 画一次不再设。 */
   hPsoBias = create_gfx_pso_depth_bias(&pso_bias_mem, raster_mem, 2.0f, 0.25f,
                                        1.5f);
   cl_table.pfnSetPipelineState(list_handle(), hPsoBias);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:set_depth_bias") == 1);
   call = draw_last("draw:set_depth_bias");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->depth_bias_enable == true);
   CHECK(call->depth_bias_constant == 2.0f);
   CHECK(call->depth_bias_clamp == 0.25f);
   CHECK(call->depth_bias_slope == 1.5f);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:set_depth_bias") == 1);

   /* 换全 0 的管线状态再画：再设一次，开关关、三值 0。 */
   hPsoZero = create_gfx_pso_depth_bias(&pso_zero_mem, raster_mem, 0.0f, 0.0f,
                                        0.0f);
   cl_table.pfnSetPipelineState(list_handle(), hPsoZero);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:set_depth_bias") == 2);
   call = draw_last("draw:set_depth_bias");
   CHECK(call != NULL && call->depth_bias_enable == false);
   CHECK(call->depth_bias_constant == 0.0f && call->depth_bias_clamp == 0.0f &&
         call->depth_bias_slope == 0.0f);

   /* 钳位单独非 0 而常数项与斜率项为 0：开关关。 */
   hPsoClamp = create_gfx_pso_depth_bias(&pso_clamp_mem, raster_mem, 0.0f, 0.5f,
                                         0.0f);
   cl_table.pfnSetPipelineState(list_handle(), hPsoClamp);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:set_depth_bias") == 3);
   call = draw_last("draw:set_depth_bias");
   CHECK(call != NULL && call->depth_bias_enable == false);
   CHECK(call->depth_bias_clamp == 0.5f &&
         call->depth_bias_constant == 0.0f && call->depth_bias_slope == 0.0f);

   /* 开发板实测（D3D9On12 深度偏移相）：D3DRS_DEPTHBIAS=-0.25 在 D24 深度缓冲上
    * 换算成 DepthBias=-4194304（-0.25 × 2^24），DepthBiasClamp=0、
    * SlopeScaledDepthBias=0。常数项按原值交、开关开，不钳位不换算。假后端的绘制
    * 记录只存前 40 条，先清记录再核。 */
   hPsoBoard = create_gfx_pso_depth_bias(&pso_board_mem, raster_mem,
                                         -4194304.0f, 0.0f, 0.0f);
   cl_table.pfnSetPipelineState(list_handle(), hPsoBoard);
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:set_depth_bias") == 1);
   call = draw_last("draw:set_depth_bias");
   CHECK(call != NULL && call->depth_bias_enable == true);
   CHECK(call->depth_bias_constant == -4194304.0f &&
         call->depth_bias_clamp == 0.0f && call->depth_bias_slope == 0.0f);

   /* 模板参考值：OMSetStencilRef 写两面相同的值，刷新交两面 7。 */
   cl_table.pfnOmSetStencilRef(list_handle(), 7);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   call = draw_last("draw:set_stencil_reference");
   CHECK(call != NULL && call->stencil_reference_front == 7 &&
         call->stencil_reference_back == 7);

   /* 复位取用新命令缓冲：模板参考值回到 0，两面都是 0。 */
   destroy_list();
   cmdbuf = begin_draw_recording();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   call = draw_last("draw:set_stencil_reference");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->stencil_reference_front == 0 &&
         call->stencil_reference_back == 0);
   /* 新命令缓冲里深度偏移还没有设过：按选中的管线状态（pso_gfx 全 0）设一次。 */
   CHECK(draw_count("draw:set_depth_bias") == 1);
   call = draw_last("draw:set_depth_bias");
   CHECK(call != NULL && call->depth_bias_enable == false);

   d3d12_pipeline_destroy(make_device(), hPsoBoard);
   d3d12_pipeline_destroy(make_device(), hPsoClamp);
   d3d12_pipeline_destroy(make_device(), hPsoZero);
   d3d12_pipeline_destroy(make_device(), hPsoBias);
   free(pso_board_mem);
   free(pso_clamp_mem);
   free(pso_zero_mem);
   free(pso_bias_mem);
   destroy_list();
   sink_reset();
}

/* 绘制时交出强制采样数（管线状态的 plan.forced）：同一组渲染目标上依次用
 * ForcedSampleCount 0、4、4、0 绘制（开发板实测的建管线入参，渲染目标是单采样），
 * 通道开始一次、因取值变化结束并重开两次（重开的加载方式 LOAD、附件同一组），
 * 假后端收到的取值是 4 与 0。 */
static void
case_forced_sample_count_draw(void)
{
   static _Alignas(8) unsigned char raster_zero[4096];
   static _Alignas(8) unsigned char raster_four[4096];
   unsigned char *pso_zero_mem = NULL;
   unsigned char *pso_four_mem = NULL;
   D3D12DDI_HPIPELINESTATE hPsoZero, hPsoFour;
   const struct d3d12_fake_backend_draw_call *call;
   uint32_t handed[8];
   void *cmdbuf;
   int n;
   int i;

   set_pso_format_features();
   hPsoZero = create_gfx_pso_forced(&pso_zero_mem, raster_zero, 0, 1);
   hPsoFour = create_gfx_pso_forced(&pso_four_mem, raster_four, 4, 1);
   {
      /* 两条管线状态的计划：单采样渲染目标、没有深度模板附件，取值照给（4 时
       * 片元段按加宽的覆盖掩码编）。 */
      struct d3d12_pipeline_gfx_info info;
      D3D12DDI_RASTERIZER_DESC_0102 rd;

      CHECK(d3d12_rasterizer_state_get_desc(
         (const struct d3d12_rasterizer_state *)raster_four, &rd));
      CHECK(rd.ForcedSampleCount == 4);
      CHECK(d3d12_pipeline_gfx_get_info(pso_zero_mem, &info));
      CHECK(info.fsc.forced == 0 && !info.fsc.widen);
      CHECK(d3d12_pipeline_gfx_get_info(pso_four_mem, &info));
      CHECK(info.fsc.forced == 4 && info.fsc.widen);
   }
   cmdbuf = begin_draw_recording();

   /* 取值 0：与命令缓冲里已有的取值相同（不强制），不下发；开一个通道。 */
   cl_table.pfnSetPipelineState(list_handle(), hPsoZero);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(draw_count("draw:end_rendering") == 0);
   CHECK(d3d12_fake_backend_last_forced_sample_count() == 0);

   /* 取值 4：结束当前通道，以加载方式重开同一组附件，再下发 4。 */
   cl_table.pfnSetPipelineState(list_handle(), hPsoFour);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:begin_rendering") == 2);
   CHECK(draw_count("draw:end_rendering") == 1);
   CHECK(d3d12_fake_backend_last_forced_sample_count() == 4);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->color_count == 1 && call->color_views[0] != NULL);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(call->depth_attach == false && call->stencil_attach == false);
   CHECK(call->area_width == 64 && call->area_height == 64);

   /* 同一份管线状态再画一次：不切分、不重复下发。 */
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:begin_rendering") == 2);
   CHECK(draw_count("draw:end_rendering") == 1);

   /* 换回 0：再切分一次，重开的加载方式仍是 LOAD。 */
   cl_table.pfnSetPipelineState(list_handle(), hPsoZero);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:begin_rendering") == 3);
   CHECK(draw_count("draw:end_rendering") == 2);
   CHECK(d3d12_fake_backend_last_forced_sample_count() == 0);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL && call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD);

   /* 下发的取值 4、0：0 与命令缓冲里已有的取值相同，不重复下发。 */
   n = 0;
   for (i = 0; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *cmd =
         d3d12_fake_backend_cmd_call(i);

      if (cmd != NULL && strcmp(cmd->name, "cmd:set_forced_sample_count") == 0 &&
          n < (int)(sizeof(handed) / sizeof(handed[0])))
         handed[n++] = cmd->forced_sample_count;
   }
   CHECK(n == 2);
   CHECK(handed[0] == 4 && handed[1] == 0);

   d3d12_pipeline_destroy(make_device(), hPsoFour);
   d3d12_pipeline_destroy(make_device(), hPsoZero);
   free(pso_four_mem);
   free(pso_zero_mem);
   destroy_list();
   sink_reset();
}

/* 深度偏移的往返：管线状态 A（DepthBias=1.0）→ RSSetDepthBias(3.0, 0, 0) →
 * 绘制取列表的值 (1, 3.0, 0, 0) → 再设同一个管线状态 A → 绘制回到管线状态的
 * 值 (1, 1.0, 0, 0)。 */
static void
case_depth_bias_round_trip(void)
{
   static _Alignas(8) unsigned char raster_mem[4096];
   unsigned char *pso_mem = NULL;
   D3D12DDI_HPIPELINESTATE hPsoA;
   const struct d3d12_fake_backend_draw_call *call;

   begin_draw_recording();
   hPsoA = create_gfx_pso_depth_bias(&pso_mem, raster_mem, 1.0f, 0.0f, 0.0f);
   cl_table.pfnSetPipelineState(list_handle(), hPsoA);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:set_depth_bias") == 1);
   call = draw_last("draw:set_depth_bias");
   CHECK(call != NULL && call->depth_bias_enable == true);
   CHECK(call->depth_bias_constant == 1.0f && call->depth_bias_clamp == 0.0f &&
         call->depth_bias_slope == 0.0f);

   /* RSSetDepthBias 设过之后取列表的值。 */
   cl_table.pfnRSSetDepthBias(list_handle(), 3.0f, 0.0f, 0.0f);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:set_depth_bias") == 2);
   call = draw_last("draw:set_depth_bias");
   CHECK(call != NULL && call->depth_bias_enable == true);
   CHECK(call->depth_bias_constant == 3.0f && call->depth_bias_clamp == 0.0f &&
         call->depth_bias_slope == 0.0f);

   /* 再设同一个管线状态：列表的"设过"清掉，回到管线状态的值。 */
   cl_table.pfnSetPipelineState(list_handle(), hPsoA);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:set_depth_bias") == 3);
   call = draw_last("draw:set_depth_bias");
   CHECK(call != NULL && call->depth_bias_enable == true);
   CHECK(call->depth_bias_constant == 1.0f && call->depth_bias_clamp == 0.0f &&
         call->depth_bias_slope == 0.0f);

   d3d12_pipeline_destroy(make_device(), hPsoA);
   free(pso_mem);
   destroy_list();
   sink_reset();
}

/* 正反两面的模板参考值：pfnOmSetFrontAndBackStencilRef(1, 2) 之后绘制交 1/2；
 * 随后 pfnOmSetStencilRef(4) 写两面相同的 4。 */
static void
case_stencil_reference_two_faces(void)
{
   const struct d3d12_fake_backend_draw_call *call;

   begin_draw_recording();
   cl_table.pfnOmSetFrontAndBackStencilRef(list_handle(), 1, 2);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:set_stencil_reference") == 1);
   call = draw_last("draw:set_stencil_reference");
   CHECK(call != NULL && call->stencil_reference_front == 1 &&
         call->stencil_reference_back == 2);

   cl_table.pfnOmSetStencilRef(list_handle(), 4);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:set_stencil_reference") == 2);
   call = draw_last("draw:set_stencil_reference");
   CHECK(call != NULL && call->stencil_reference_front == 4 &&
         call->stencil_reference_back == 4);

   destroy_list();
   sink_reset();
}

/* 三个动态状态入口只存状态：两面的参考值、深度偏移的三值与"设过"、条带切断的
 * 原值与"设过"；浮点不核（NaN 照交）；表外的条带切断值写一次原因、照存；
 * pfnSetPipelineState 把两项"设过"清为假。 */
static void
case_dynamic_extra_entries(void)
{
   D3D12DDI_HPIPELINESTATE hPso;

   create_list();
   reset_list();

   /* 正反两面各存一份，置模板参考值脏位。 */
   cl_table.pfnOmSetFrontAndBackStencilRef(list_handle(), 1, 2);
   CHECK(state_ptr() != NULL);
   CHECK(state_ptr()->stencil_ref_front == 1);
   CHECK(state_ptr()->stencil_ref_back == 2);
   CHECK(state_ptr()->dirty == D3D12_CMD_DRAW_DIRTY_STENCIL_REFERENCE);

   /* 深度偏移：浮点不核，NaN 照交。 */
   cl_table.pfnRSSetDepthBias(list_handle(), NAN, 0.0f, 0.0f);
   CHECK(state_ptr()->depth_bias_set == true);
   CHECK(isnan(state_ptr()->depth_bias_constant));
   CHECK(state_ptr()->dirty == (D3D12_CMD_DRAW_DIRTY_STENCIL_REFERENCE |
                                D3D12_CMD_DRAW_DIRTY_DEPTH_BIAS));
   cl_table.pfnRSSetDepthBias(list_handle(), 5.0f, 0.25f, 1.5f);
   CHECK(state_ptr()->depth_bias_constant == 5.0f);
   CHECK(state_ptr()->depth_bias_clamp == 0.25f);
   CHECK(state_ptr()->depth_bias_slope == 1.5f);

   /* 条带切断：值照存、"设过"立起、置拓扑脏位。 */
   cl_table.pfnIASetIndexBufferStripCutValue(
      list_handle(), D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF);
   CHECK(state_ptr()->strip_cut_set == true);
   CHECK(state_ptr()->strip_cut_value ==
         (uint32_t)D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF);
   CHECK(state_ptr()->dirty == (D3D12_CMD_DRAW_DIRTY_STENCIL_REFERENCE |
                                D3D12_CMD_DRAW_DIRTY_DEPTH_BIAS |
                                D3D12_CMD_DRAW_DIRTY_TOPOLOGY));

   /* 表外的取值（3 与 7）：写一次原因、照存。 */
   sink_reset();
   cl_table.pfnIASetIndexBufferStripCutValue(
      list_handle(), (D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE)3);
   CHECK(state_ptr()->strip_cut_value == 3);
   CHECK(sink_count("is outside the table") == 1);
   cl_table.pfnIASetIndexBufferStripCutValue(
      list_handle(), (D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE)7);
   CHECK(state_ptr()->strip_cut_value == 7);
   CHECK(sink_count("is outside the table") == 1);

   /* 换管线状态：两项"设过"清为假、值留着，脏位全部置上。 */
   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = (void *)(uintptr_t)0x1000;
   cl_table.pfnSetPipelineState(list_handle(), hPso);
   CHECK(state_ptr()->depth_bias_set == false);
   CHECK(state_ptr()->strip_cut_set == false);
   CHECK(state_ptr()->strip_cut_value == 7);
   CHECK(state_ptr()->dirty == D3D12_CMD_DRAW_DIRTY_ALL);

   destroy_list();
   sink_reset();
}

/* 条带切断的动态值："strip cut"的八行逐行。每行换一份管线状态
 * （清掉列表的"设过"），按行选列表值、拓扑与索引位宽，带索引绘制之后核对后端
 * set_topology 的重启与原因行。 */
static void
case_strip_cut_dynamic(void)
{
   static const struct {
      unsigned pso_strip; /* 管线状态的 IBStripCutValue（0、1、2） */
      int list_value;     /* pfnIASetIndexBufferStripCutValue 的值，-1 不调 */
      unsigned topology;  /* 5 三角带、4 三角列表 */
      unsigned index_bits; /* 索引位宽 16 或 32 */
      bool restart;
      bool mismatch;
   } rows[] = {
      { 0, -1, 5, 16, false, false },
      { 0, 1, 5, 16, true, false },
      { 1, 0, 5, 16, false, false },
      { 1, -1, 5, 16, true, false },
      { 2, 1, 5, 32, false, true },
      { 0, 2, 5, 32, true, false },
      { 1, 1, 4, 16, false, true },
      { 0, 3, 5, 16, false, true },
   };
   unsigned char *pso_mem[3] = { NULL, NULL, NULL };
   D3D12DDI_HPIPELINESTATE pso[3];
   const struct d3d12_fake_backend_draw_call *call;
   unsigned i;

   begin_draw_recording();
   pso[0] = create_gfx_pso(
      &pso_mem[0], false, D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED);
   pso[1] = create_gfx_pso(
      &pso_mem[1], false, D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF);
   pso[2] = create_gfx_pso(
      &pso_mem[2], false, D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFFFFFF);

   for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
      /* 每行先换管线状态：清掉上一行设过的列表值。 */
      cl_table.pfnSetPipelineState(list_handle(), pso[rows[i].pso_strip]);
      if (rows[i].list_value >= 0) {
         cl_table.pfnIASetIndexBufferStripCutValue(
            list_handle(),
            (D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE)rows[i].list_value);
      }
      cl_table.pfnIaSetTopology(list_handle(),
                                (D3D12DDI_PRIMITIVE_TOPOLOGY)rows[i].topology);
      ib_view.BufferLocation = TEST_GPU_ADDRESS + 16384;
      ib_view.SizeInBytes = 1024;
      ib_view.Format = rows[i].index_bits == 16 ? DXGI_FORMAT_R16_UINT
                                               : DXGI_FORMAT_R32_UINT;
      cl_table.pfnIASetIndexBuffer(list_handle(), &ib_view);

      sink_reset();
      d3d12_fake_backend_reset();
      cl_table.pfnDrawIndexedInstanced(list_handle(), 6, 1, 0, 0, 0);
      CHECK(draw_count("draw:draw_indexed") == 1);
      call = draw_last("draw:set_topology");
      CHECK(call != NULL);
      CHECK(call->topology == (rows[i].topology == 5
                                  ? D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_STRIP
                                  : D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_LIST));
      CHECK(call->restart_enable == rows[i].restart);
      /* "值或格式不符"写一次原因（同一入口同一原因，每行只写一次）。 */
      CHECK(sink_count("primitive restart stays off") ==
            (rows[i].mismatch ? 1 : 0));
   }

   for (i = 0; i < 3; i++) {
      d3d12_pipeline_destroy(make_device(), pso[i]);
      free(pso_mem[i]);
   }
   destroy_list();
   sink_reset();
}

/* 缺元素的用户输入的绘制：管线状态的顶点着色器有两项用户输入（pso_gfx 用的
 * 那一份 gfx_vs），输入布局只提供第一项（寄存器 0），寄存器 1 挂到零绑定
 * （槽 0 被元素占用，取最小的空槽 1）。应用在槽 1 也绑了一个缓冲，绘制时零
 * 绑定一律绑设备级全零顶点缓冲（偏移 0、大小 D3D12_ZERO_VERTEX_BUFFER_SIZE、
 * 步长 0），与应用绑了什么无关；槽 0 仍然按应用的绑定绑。没有缺元素的管线状
 * 态（pso_gfx）的绑定记录由 case_draw_instanced_order 核对，与当前实现一致。 */
static void
case_draw_zero_binding_buffer(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDIARG_CREATEELEMENTLAYOUT_0010 layout_args;
   D3D12DDIARG_INPUT_ELEMENT_DESC one_element[1];
   static _Alignas(16) unsigned char zb_layout_mem[4096];
   D3D12DDI_HELEMENTLAYOUT hZbLayout;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   unsigned char *pso_mem;
   D3D12DDI_VERTEX_BUFFER_VIEW views[2];
   D3D12DDI_HROOTSIGNATURE hRs;
   const struct d3d12_fake_backend_draw_call *call;
   struct d3d12_pipeline_gfx_info info;
   void *cmdbuf;
   int i;
   int bound_slot0 = 0;
   int bound_slot1 = 0;

   /* 布局只提供寄存器 0；顶点着色器与 pso_gfx 的相同（两项用户输入）。 */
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
   memset(zb_layout_mem, 0, sizeof(zb_layout_mem));
   memset(&hZbLayout, 0, sizeof(hZbLayout));
   hZbLayout.pDrvPrivate = zb_layout_mem;
   CHECK(d3d12_element_layout_calc_private_size(make_device(), &layout_args) >
         0);
   d3d12_element_layout_create(make_device(), &layout_args, hZbLayout);

   pso_mem = (unsigned char *)calloc(1, d3d12_pipeline_gfx_private_size());
   CHECK(pso_mem != NULL);
   memset(&args, 0, sizeof(args));
   args.hVertexShader = gfx_vs;
   args.hPixelShader = gfx_ps;
   args.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   args.hBlendState = gfx_blend;
   args.SampleMask = 0;
   args.hRasterizerState = gfx_raster;
   args.hDepthStencilState = gfx_ds;
   args.hElementLayout = hZbLayout;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = pso_mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.vertex_input.zero_binding == 1);
   CHECK(info.vertex_input.zero_filled_inputs == 1);
   CHECK(info.vertex_input.binding_count == 2);
   CHECK(info.vertex_input.bindings[0].binding == 0);
   CHECK(info.vertex_input.bindings[1].binding == 1);
   CHECK(info.vertex_input.attributes[1].binding == 1);

   /* 绘制前置与 case_draw_instanced_order 同形，管线状态换成这一份；槽 1 也
    * 绑一个真实的缓冲。 */
   create_list();
   reset_list();
   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = gfx_rs_mem;
   cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
   cl_table.pfnSetGraphicsRoot32BitConstant(list_handle(), 0, 0x12345678u, 0);
   cl_table.pfnSetPipelineState(list_handle(), hPso);
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)4);
   memset(views, 0, sizeof(views));
   views[0].BufferLocation = TEST_GPU_ADDRESS;
   views[0].SizeInBytes = 4096;
   views[0].StrideInBytes = 20;
   views[1].BufferLocation = TEST_GPU_ADDRESS + 8192;
   views[1].SizeInBytes = 1024;
   views[1].StrideInBytes = 8;
   cl_table.pfnIASetVertexBuffers(list_handle(), 0, 2, views);
   set_viewport_scissor_blend();
   om_set(1, UINT32_MAX);
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   d3d12_fake_backend_reset();
   sink_reset();

   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:draw") == 1);

   /* 顶点缓冲逐槽绑两次（管线状态引用槽 0 与零绑定槽 1）：槽 0 正常，槽 1
    * 绑设备级全零顶点缓冲。 */
   for (i = 0; i < d3d12_fake_backend_draw_call_count(); i++) {
      call = d3d12_fake_backend_draw_call(i);
      if (call == NULL || strcmp(call->name, "draw:bind_vertex_buffers") != 0)
         continue;
      CHECK(call->cmdbuf == cmdbuf);
      CHECK(call->vb_count == 1);
      if (call->vb_first == 0) {
         bound_slot0++;
         CHECK(call->buffers[0] != NULL);
         CHECK(call->buffers[0] != d3d12_fake_backend_zero_vertex_buffer());
         CHECK(call->vb_offsets[0] == 0);
         CHECK(call->vb_sizes[0] == 4096);
         CHECK(call->vb_strides[0] == 20);
      } else if (call->vb_first == 1) {
         bound_slot1++;
         CHECK(call->buffers[0] == d3d12_fake_backend_zero_vertex_buffer());
         CHECK(call->vb_offsets[0] == 0);
         CHECK(call->vb_sizes[0] == D3D12_ZERO_VERTEX_BUFFER_SIZE);
         CHECK(call->vb_strides[0] == 0);
      }
   }
   CHECK(bound_slot0 == 1 && bound_slot1 == 1);

   d3d12_pipeline_destroy(make_device(), hPso);
   d3d12_element_layout_destroy(make_device(), hZbLayout);
   free(pso_mem);
   destroy_list();
   sink_reset();
}

/* ---- 绘制前的属性格式替换 ---------------------------------------------------- */

/* 用调用方给的元素表建一份输入布局与用它的图形管线状态（属性格式替换的用例
 * 用）：其余参数与 create_gfx_pso 同形（一个 R8G8B8A8_UNORM 渲染目标、三角形
 * 拓扑、条带切断关、两段着色器是 gfx_vs 与 gfx_ps）。layout_mem 是布局的私有
 * 内存（4096 字节、清过零），管线状态的私有内存从这里 calloc，成功后经
 * hLayout 与 hPso 交回句柄；调用方用 d3d12_element_layout_destroy、
 * d3d12_pipeline_destroy 与 free 拆。 */
static void
create_gfx_pso_with_elements(const D3D12DDIARG_INPUT_ELEMENT_DESC *elements,
                             unsigned element_count, unsigned char *layout_mem,
                             unsigned char **pso_mem,
                             D3D12DDI_HELEMENTLAYOUT *hLayout,
                             D3D12DDI_HPIPELINESTATE *hPso)
{
   D3D12DDIARG_CREATEELEMENTLAYOUT_0010 layout_args;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HRTPIPELINESTATE hRtPso;

   memset(&layout_args, 0, sizeof(layout_args));
   layout_args.pVertexElements = elements;
   layout_args.NumElements = element_count;
   layout_args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   memset(layout_mem, 0, 4096);
   memset(hLayout, 0, sizeof(*hLayout));
   hLayout->pDrvPrivate = layout_mem;
   CHECK(d3d12_element_layout_calc_private_size(make_device(), &layout_args) >
         0);
   d3d12_element_layout_create(make_device(), &layout_args, *hLayout);

   *pso_mem = (unsigned char *)calloc(1, d3d12_pipeline_gfx_private_size());
   CHECK(*pso_mem != NULL);
   memset(&args, 0, sizeof(args));
   args.hVertexShader = gfx_vs;
   args.hPixelShader = gfx_ps;
   args.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   args.hBlendState = gfx_blend;
   args.SampleMask = 0;
   args.hRasterizerState = gfx_raster;
   args.hDepthStencilState = gfx_ds;
   args.hElementLayout = *hLayout;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   memset(hPso, 0, sizeof(*hPso));
   hPso->pDrvPrivate = *pso_mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, *hPso, hRtPso) == S_OK);
}

/* 属性格式替换的一份布局与绘制前置：位置号 0 在槽 0（R32G32B32_FLOAT）、位置
 * 号 1 在槽 2（R32G32_FLOAT）；只绑槽 0，槽 2 留空。取零格式是
 * VK_FORMAT_R32G32B32A32_SFLOAT（109），槽 2 的元素原格式是
 * VK_FORMAT_R32G32_SFLOAT（103）（本文件不引 Vulkan 头，按
 * include/vulkan/vulkan_core.h 写死核对）。 */
static void
case_draw_attribute_format_replacement(void)
{
   static _Alignas(16) unsigned char layout_mem[4096];
   static _Alignas(16) unsigned char layout2_mem[4096];
   D3D12DDIARG_INPUT_ELEMENT_DESC elems[2];
   D3D12DDI_HELEMENTLAYOUT hLayout, hLayout2;
   D3D12DDI_HPIPELINESTATE hPso, hPso2;
   unsigned char *pso_mem = NULL;
   unsigned char *pso2_mem = NULL;
   struct d3d12_pipeline_gfx_info info;
   D3D12DDI_VERTEX_BUFFER_VIEW views[2];
   D3D12DDI_HROOTSIGNATURE hRs;
   const struct d3d12_fake_backend_draw_call *call;
   void *cmdbuf;
   int base;

   /* 位置号 0 在槽 0、位置号 1 在槽 2 的布局；顶点着色器与 pso_gfx 的相同
    * （两项用户输入，寄存器 0 与 1）。 */
   memset(elems, 0, sizeof(elems));
   elems[0].InputSlot = 0;
   elems[0].AlignedByteOffset = 0;
   elems[0].Format = DXGI_FORMAT_R32G32B32_FLOAT;
   elems[0].InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   elems[0].InputRegister = 0;
   elems[1].InputSlot = 2;
   elems[1].AlignedByteOffset = 0;
   elems[1].Format = DXGI_FORMAT_R32G32_FLOAT;
   elems[1].InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   elems[1].InputRegister = 1;
   create_gfx_pso_with_elements(elems, 2, layout_mem, &pso_mem, &hLayout,
                                &hPso);
   /* 同一份布局的第二份管线状态（管线状态重交的核对用）。 */
   create_gfx_pso_with_elements(elems, 2, layout2_mem, &pso2_mem, &hLayout2,
                                &hPso2);
   CHECK(pso2_mem != pso_mem);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.vertex_input.attribute_count == 2);
   CHECK(info.vertex_input.attributes[0].location == 0);
   CHECK(info.vertex_input.attributes[0].binding == 0);
   CHECK(info.vertex_input.attributes[1].location == 1);
   CHECK(info.vertex_input.attributes[1].binding == 2);
   CHECK((uint32_t)info.vertex_input.attributes[1].format == 103);
   CHECK((uint32_t)info.vertex_input.attribute_zero_formats[1] == 109);

   /* 绘制前置：只绑槽 0，槽 2（位置号 1 的元素引用的槽）留空。 */
   create_list();
   reset_list();
   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = gfx_rs_mem;
   cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
   cl_table.pfnSetGraphicsRoot32BitConstant(list_handle(), 0, 0x12345678u, 0);
   cl_table.pfnSetPipelineState(list_handle(), hPso);
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)4);
   memset(views, 0, sizeof(views));
   views[0].BufferLocation = TEST_GPU_ADDRESS;
   views[0].SizeInBytes = 4096;
   views[0].StrideInBytes = 20;
   cl_table.pfnIASetVertexBuffers(list_handle(), 0, 1, &views[0]);
   set_viewport_scissor_blend();
   om_set(1, UINT32_MAX);
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   d3d12_fake_backend_reset();
   sink_reset();

   /* 1. 仅绑槽 0 的绘制：替换一次，槽 2 上位置号 1 的属性换成取零格式；次序
    * 在设图形状态之后、绑顶点缓冲之前（引用到的槽 0 与槽 2 各绑一次）。 */
   {
      static const char *const order[] = {
         "draw:begin_rendering",         "draw:bind_gfx_shaders",
         "draw:set_gfx_state",           "draw:set_vertex_attribute_formats",
         "draw:set_topology",            "draw:bind_vertex_buffers",
         "draw:bind_vertex_buffers",     "draw:set_viewports",
         "draw:set_scissors",            "draw:set_blend_constants",
         "draw:set_stencil_reference",   "draw:set_depth_bias",
         "draw:set_depth_stencil_write", "bind:cmd_bind_heap_sets",
         "bind:cmd_push_root",           "draw:draw",
      };

      cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
      check_steps(order, 16);
   }
   CHECK(draw_count("draw:set_vertex_attribute_formats") == 1);
   call = draw_last("draw:set_vertex_attribute_formats");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->vaf_location_mask == 0x2);
   CHECK(call->vaf_formats[1] == 109);
   CHECK(call->vaf_offsets[1] == 0);
   /* 绑顶点缓冲的两条记录在替换之后（次序已由上面的总表核对）：槽 0 正常，
    * 槽 2 没有绑定按设备级全零顶点缓冲绑。 */
   {
      int bound_slot0 = 0;
      int bound_slot2 = 0;
      int i;

      for (i = 0; i < d3d12_fake_backend_draw_call_count(); i++) {
         call = d3d12_fake_backend_draw_call(i);
         if (call == NULL ||
             strcmp(call->name, "draw:bind_vertex_buffers") != 0)
            continue;
         CHECK(call->vb_count == 1);
         if (call->vb_first == 0) {
            bound_slot0++;
            CHECK(call->buffers[0] != NULL);
            CHECK(call->buffers[0] != d3d12_fake_backend_zero_vertex_buffer());
            CHECK(call->vb_sizes[0] == 4096);
         } else if (call->vb_first == 2) {
            bound_slot2++;
            CHECK(call->buffers[0] == d3d12_fake_backend_zero_vertex_buffer());
            CHECK(call->vb_offsets[0] == 0 &&
                  call->vb_sizes[0] == D3D12_ZERO_VERTEX_BUFFER_SIZE &&
                  call->vb_strides[0] == 0);
         }
      }
      CHECK(bound_slot0 == 1 && bound_slot2 == 1);
   }

   /* 2. 不改绑定再绘制：替换集合与已交的相同，没有新的替换记录。 */
   base = d3d12_fake_backend_step_count();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(d3d12_fake_backend_step_count() == base + 1);
   check_step(base, "draw:draw");
   CHECK(draw_count("draw:set_vertex_attribute_formats") == 1);

   /* 3. 绑上槽 2 再绘制：替换集合缩小为空，一次替换把位置号 1 换回原格式
    * （103）。 */
   views[1].BufferLocation = TEST_GPU_ADDRESS + 8192;
   views[1].SizeInBytes = 1024;
   views[1].StrideInBytes = 8;
   cl_table.pfnIASetVertexBuffers(list_handle(), 2, 1, &views[1]);
   sink_reset();
   base = d3d12_fake_backend_step_count();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(d3d12_fake_backend_step_count() == base + 4);
   check_step(base + 0, "draw:set_vertex_attribute_formats");
   check_step(base + 3, "draw:draw");
   call = draw_last("draw:set_vertex_attribute_formats");
   CHECK(call != NULL && call->vaf_location_mask == 0x2);
   CHECK(call->vaf_formats[1] == 103);

   /* 4. 再解除槽 2（地址为 0 的视图）再绘制：位置号 1 又换成取零格式。 */
   memset(&views[1], 0, sizeof(views[1]));
   cl_table.pfnIASetVertexBuffers(list_handle(), 2, 1, &views[1]);
   sink_reset();
   base = d3d12_fake_backend_step_count();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(d3d12_fake_backend_step_count() == base + 4);
   check_step(base + 0, "draw:set_vertex_attribute_formats");
   check_step(base + 3, "draw:draw");
   call = draw_last("draw:set_vertex_attribute_formats");
   CHECK(call != NULL && call->vaf_location_mask == 0x2);
   CHECK(call->vaf_formats[1] == 109);
   CHECK(draw_count("draw:set_vertex_attribute_formats") == 3);

   /* 5. 换一份同布局的管线状态、槽 2 仍未绑：图形状态重交把命令缓冲里的属性
    * 格式按管线状态重写，替换在设图形状态之后又有一次。 */
   cl_table.pfnSetPipelineState(list_handle(), hPso2);
   sink_reset();
   base = d3d12_fake_backend_step_count();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(d3d12_fake_backend_step_count() == base + 12);
   check_step(base + 0, "draw:bind_gfx_shaders");
   check_step(base + 1, "draw:set_gfx_state");
   check_step(base + 2, "draw:set_vertex_attribute_formats");
   check_step(base + 3, "draw:set_topology");
   check_step(base + 4, "draw:bind_vertex_buffers");
   check_step(base + 11, "draw:draw");
   call = draw_last("draw:set_vertex_attribute_formats");
   CHECK(call != NULL && call->vaf_location_mask == 0x2);
   CHECK(call->vaf_formats[1] == 109);

   d3d12_pipeline_destroy(make_device(), hPso2);
   d3d12_pipeline_destroy(make_device(), hPso);
   d3d12_element_layout_destroy(make_device(), hLayout2);
   d3d12_element_layout_destroy(make_device(), hLayout);
   free(pso2_mem);
   free(pso_mem);
   destroy_list();
   sink_reset();
}

/* 整数属性在未绑定槽上：取零格式取纯无符号整数的
 * VK_FORMAT_R32G32B32A32_UINT（107）。 */
static void
case_draw_attribute_format_zero_int(void)
{
   static _Alignas(16) unsigned char layout_mem[4096];
   D3D12DDIARG_INPUT_ELEMENT_DESC elems[2];
   D3D12DDI_HELEMENTLAYOUT hLayout;
   D3D12DDI_HPIPELINESTATE hPso;
   unsigned char *pso_mem = NULL;
   struct d3d12_pipeline_gfx_info info;
   D3D12DDI_VERTEX_BUFFER_VIEW view;
   D3D12DDI_HROOTSIGNATURE hRs;
   const struct d3d12_fake_backend_draw_call *call;
   void *cmdbuf;

   memset(elems, 0, sizeof(elems));
   elems[0].InputSlot = 0;
   elems[0].AlignedByteOffset = 0;
   elems[0].Format = DXGI_FORMAT_R32G32B32_FLOAT;
   elems[0].InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   elems[0].InputRegister = 0;
   elems[1].InputSlot = 2;
   elems[1].AlignedByteOffset = 0;
   elems[1].Format = DXGI_FORMAT_R32G32_UINT;
   elems[1].InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   elems[1].InputRegister = 1;
   create_gfx_pso_with_elements(elems, 2, layout_mem, &pso_mem, &hLayout,
                                &hPso);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK((uint32_t)info.vertex_input.attribute_zero_formats[1] == 107);

   create_list();
   reset_list();
   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = gfx_rs_mem;
   cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
   cl_table.pfnSetGraphicsRoot32BitConstant(list_handle(), 0, 0x12345678u, 0);
   cl_table.pfnSetPipelineState(list_handle(), hPso);
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)4);
   memset(&view, 0, sizeof(view));
   view.BufferLocation = TEST_GPU_ADDRESS;
   view.SizeInBytes = 4096;
   view.StrideInBytes = 20;
   cl_table.pfnIASetVertexBuffers(list_handle(), 0, 1, &view);
   set_viewport_scissor_blend();
   om_set(1, UINT32_MAX);
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   d3d12_fake_backend_reset();
   sink_reset();

   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:draw") == 1);
   CHECK(draw_count("draw:set_vertex_attribute_formats") == 1);
   call = draw_last("draw:set_vertex_attribute_formats");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->vaf_location_mask == 0x2);
   CHECK(call->vaf_formats[1] == 107);

   d3d12_pipeline_destroy(make_device(), hPso);
   d3d12_element_layout_destroy(make_device(), hLayout);
   free(pso_mem);
   destroy_list();
   sink_reset();
}

/* 零绑定的管线状态、零绑定以外的槽都绑上：没有替换记录（零绑定上的属性一律
 * 绑空缓冲并按自己的格式取零，其它属性引用的槽都绑着）。 */
static void
case_draw_attribute_format_zero_binding_bound(void)
{
   static _Alignas(16) unsigned char layout_mem[4096];
   D3D12DDIARG_INPUT_ELEMENT_DESC elems[1];
   D3D12DDI_HELEMENTLAYOUT hLayout;
   D3D12DDI_HPIPELINESTATE hPso;
   unsigned char *pso_mem = NULL;
   struct d3d12_pipeline_gfx_info info;
   D3D12DDI_VERTEX_BUFFER_VIEW views[2];
   D3D12DDI_HROOTSIGNATURE hRs;

   /* 布局只提供寄存器 0（顶点着色器的两项用户输入，寄存器 1 挂到零绑定槽
    * 1，与 case_draw_zero_binding_buffer 的管线状态同一份布局）。 */
   memset(elems, 0, sizeof(elems));
   elems[0].InputSlot = 0;
   elems[0].AlignedByteOffset = 0;
   elems[0].Format = DXGI_FORMAT_R32G32B32_FLOAT;
   elems[0].InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   elems[0].InputRegister = 0;
   create_gfx_pso_with_elements(elems, 1, layout_mem, &pso_mem, &hLayout,
                                &hPso);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.vertex_input.zero_binding == 1);

   create_list();
   reset_list();
   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = gfx_rs_mem;
   cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
   cl_table.pfnSetGraphicsRoot32BitConstant(list_handle(), 0, 0x12345678u, 0);
   cl_table.pfnSetPipelineState(list_handle(), hPso);
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)4);
   memset(views, 0, sizeof(views));
   views[0].BufferLocation = TEST_GPU_ADDRESS;
   views[0].SizeInBytes = 4096;
   views[0].StrideInBytes = 20;
   views[1].BufferLocation = TEST_GPU_ADDRESS + 8192;
   views[1].SizeInBytes = 1024;
   views[1].StrideInBytes = 8;
   cl_table.pfnIASetVertexBuffers(list_handle(), 0, 2, views);
   set_viewport_scissor_blend();
   om_set(1, UINT32_MAX);
   d3d12_fake_backend_reset();
   sink_reset();

   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:draw") == 1);
   CHECK(draw_count("draw:set_vertex_attribute_formats") == 0);

   d3d12_pipeline_destroy(make_device(), hPso);
   d3d12_element_layout_destroy(make_device(), hLayout);
   free(pso_mem);
   destroy_list();
   sink_reset();
}

/* 后端的属性格式替换这一项注入失败：写一行原因、按后端失败处理（报一次
 * HRESULT、列表进出错态、不录绘制）。 */
static void
case_draw_attribute_format_backend_failed(void)
{
   static _Alignas(16) unsigned char layout_mem[4096];
   D3D12DDIARG_INPUT_ELEMENT_DESC elems[2];
   D3D12DDI_HELEMENTLAYOUT hLayout;
   D3D12DDI_HPIPELINESTATE hPso;
   unsigned char *pso_mem = NULL;
   D3D12DDI_VERTEX_BUFFER_VIEW view;
   D3D12DDI_HROOTSIGNATURE hRs;
   const struct d3d12_fake_rt_cmdlist_cb *cb;
   int errors_at;

   memset(elems, 0, sizeof(elems));
   elems[0].InputSlot = 0;
   elems[0].AlignedByteOffset = 0;
   elems[0].Format = DXGI_FORMAT_R32G32B32_FLOAT;
   elems[0].InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   elems[0].InputRegister = 0;
   elems[1].InputSlot = 2;
   elems[1].AlignedByteOffset = 0;
   elems[1].Format = DXGI_FORMAT_R32G32_FLOAT;
   elems[1].InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   elems[1].InputRegister = 1;
   create_gfx_pso_with_elements(elems, 2, layout_mem, &pso_mem, &hLayout,
                                &hPso);

   create_list();
   reset_list();
   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = gfx_rs_mem;
   cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
   cl_table.pfnSetGraphicsRoot32BitConstant(list_handle(), 0, 0x12345678u, 0);
   cl_table.pfnSetPipelineState(list_handle(), hPso);
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)4);
   memset(&view, 0, sizeof(view));
   view.BufferLocation = TEST_GPU_ADDRESS;
   view.SizeInBytes = 4096;
   view.StrideInBytes = 20;
   cl_table.pfnIASetVertexBuffers(list_handle(), 0, 1, &view);
   set_viewport_scissor_blend();
   om_set(1, UINT32_MAX);
   d3d12_fake_backend_reset();
   sink_reset();
   errors_at = d3d12_fake_rt_cmdlist_count(&rt);
   d3d12_fake_backend_fail_cmd_set_vertex_attribute_formats(E_FAIL);

   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == errors_at + 1);
   cb = d3d12_fake_rt_cmdlist(&rt, errors_at);
   CHECK(cb != NULL && cb->hr == (HRESULT)E_FAIL);
   CHECK(sink_contains(
      "cmd_set_vertex_attribute_formats returned HRESULT 0x80004005"));
   CHECK(draw_count("draw:draw") == 0);

   d3d12_fake_backend_fail_cmd_set_vertex_attribute_formats(S_OK);
   d3d12_pipeline_destroy(make_device(), hPso);
   d3d12_element_layout_destroy(make_device(), hLayout);
   free(pso_mem);
   destroy_list();
   sink_reset();
}

/* 开发板实测的未绑定槽元素表与大 AlignedByteOffset 边界：
 * 第一段输入开发板实测的 input_unbnd_vs 元素表——elements=2、slots=0x00000005：
 *   element[0]: InputSlot=0, AlignedByteOffset=0, Format=6, InputSlotClass=0,
 *               InstanceDataStepRate=0, InputRegister=0
 *   element[1]: InputSlot=2, AlignedByteOffset=0, Format=6, InputSlotClass=0,
 *               InstanceDataStepRate=0, InputRegister=1
 * 核对槽 2 未绑 → 绑上 → 再解除三步的格式替换（109 → 106 → 109）与全零缓冲绑定。
 * 第二段把槽 2 上元素的 AlignedByteOffset 设为 8192（远超全零缓冲的 64 字节）：
 * 未绑定时属性偏移被改写为 0（取数落在全零缓冲 [0, 16) 内），槽重新绑上后原格式
 * （106）与原偏移（8192）一并恢复，再次解绑又回到偏移 0。
 * 第三段核对新建命令列表（draw_state 尚未分配）先调 pfnSetPipelineState、全程不
 * 调 pfnIASetVertexBuffers 即直接 pfnDrawInstanced：分别覆盖全部引用槽从未绑定
 * 的未绑定槽管线（hBoardPso，槽 0 与槽 2）与零绑定管线（纯零绑定槽 0，以及未绑
 * 定槽 0 配零绑定槽 1），引用到的未绑定槽与零绑定槽均绑到设备级全零顶点缓冲（偏
 * 移 0、大小 64、步长 0），且同一管线紧接着第二次绘制不重复绑定。 */
static void
case_draw_unbound_board_and_large_offset(void)
{
   static _Alignas(16) unsigned char board_layout_mem[4096];
   static _Alignas(16) unsigned char offset_layout_mem[4096];
   static _Alignas(16) unsigned char zero_only_layout_mem[4096];
   static _Alignas(16) unsigned char zero_mixed_layout_mem[4096];
   D3D12DDIARG_INPUT_ELEMENT_DESC board_elems[2];
   D3D12DDIARG_INPUT_ELEMENT_DESC offset_elems[2];
   D3D12DDI_HELEMENTLAYOUT hBoardLayout, hOffsetLayout;
   D3D12DDI_HELEMENTLAYOUT hZeroOnlyLayout, hZeroMixedLayout;
   D3D12DDI_HPIPELINESTATE hBoardPso, hOffsetPso;
   D3D12DDI_HPIPELINESTATE hZeroOnlyPso, hZeroMixedPso;
   unsigned char *board_pso_mem = NULL;
   unsigned char *offset_pso_mem = NULL;
   unsigned char *zero_only_pso_mem = NULL;
   unsigned char *zero_mixed_pso_mem = NULL;
   struct d3d12_pipeline_gfx_info info;
   D3D12DDI_VERTEX_BUFFER_VIEW views[2];
   D3D12DDI_HROOTSIGNATURE hRs;
   const struct d3d12_fake_backend_draw_call *call;

   memset(board_elems, 0, sizeof(board_elems));
   board_elems[0].InputSlot = 0;
   board_elems[0].AlignedByteOffset = 0;
   board_elems[0].Format = (DXGI_FORMAT)6; /* DXGI_FORMAT_R32G32B32_FLOAT */
   board_elems[0].InputSlotClass = (D3D12DDI_INPUT_CLASSIFICATION)0;
   board_elems[0].InstanceDataStepRate = 0;
   board_elems[0].InputRegister = 0;
   board_elems[1].InputSlot = 2;
   board_elems[1].AlignedByteOffset = 0;
   board_elems[1].Format = (DXGI_FORMAT)6; /* DXGI_FORMAT_R32G32B32_FLOAT */
   board_elems[1].InputSlotClass = (D3D12DDI_INPUT_CLASSIFICATION)0;
   board_elems[1].InstanceDataStepRate = 0;
   board_elems[1].InputRegister = 1;
   create_gfx_pso_with_elements(board_elems, 2, board_layout_mem,
                                &board_pso_mem, &hBoardLayout, &hBoardPso);

   memcpy(offset_elems, board_elems, sizeof(offset_elems));
   offset_elems[1].AlignedByteOffset = 8192;
   create_gfx_pso_with_elements(offset_elems, 2, offset_layout_mem,
                                &offset_pso_mem, &hOffsetLayout, &hOffsetPso);

   create_gfx_pso_with_elements(NULL, 0, zero_only_layout_mem,
                                &zero_only_pso_mem, &hZeroOnlyLayout,
                                &hZeroOnlyPso);
   CHECK(d3d12_pipeline_gfx_get_info(zero_only_pso_mem, &info));
   CHECK(info.vertex_input.zero_binding == 0 &&
         info.vertex_input.binding_count == 1);

   create_gfx_pso_with_elements(board_elems, 1, zero_mixed_layout_mem,
                                &zero_mixed_pso_mem, &hZeroMixedLayout,
                                &hZeroMixedPso);
   CHECK(d3d12_pipeline_gfx_get_info(zero_mixed_pso_mem, &info));
   CHECK(info.vertex_input.zero_binding == 1 &&
         info.vertex_input.binding_count == 2);

   create_list();
   reset_list();
   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = gfx_rs_mem;
   cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
   cl_table.pfnSetGraphicsRoot32BitConstant(list_handle(), 0, 0x12345678u, 0);
   cl_table.pfnSetPipelineState(list_handle(), hBoardPso);
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)4);
   memset(views, 0, sizeof(views));
   views[0].BufferLocation = TEST_GPU_ADDRESS;
   views[0].SizeInBytes = 4096;
   views[0].StrideInBytes = 12;
   cl_table.pfnIASetVertexBuffers(list_handle(), 0, 1, &views[0]);
   set_viewport_scissor_blend();
   om_set(1, UINT32_MAX);
   d3d12_fake_backend_reset();
   sink_reset();

   /* 开发板实测布局：槽 2 未绑 → 绑上 → 再解除。 */
   cl_table.pfnDrawInstanced(list_handle(), 1, 1, 0, 0);
   call = draw_last("draw:set_vertex_attribute_formats");
   CHECK(call != NULL && call->vaf_location_mask == 0x2);
   CHECK(call->vaf_formats[1] == 109 && call->vaf_offsets[1] == 0);
   call = draw_last("draw:bind_vertex_buffers");
   CHECK(call != NULL && call->vb_first == 2);
   CHECK(call->buffers[0] == d3d12_fake_backend_zero_vertex_buffer());
   CHECK(call->vb_offsets[0] == 0 &&
         call->vb_sizes[0] == D3D12_ZERO_VERTEX_BUFFER_SIZE &&
         call->vb_strides[0] == 0);

   views[1].BufferLocation = TEST_GPU_ADDRESS + 4096;
   views[1].SizeInBytes = 4096;
   views[1].StrideInBytes = 12;
   cl_table.pfnIASetVertexBuffers(list_handle(), 2, 1, &views[1]);
   d3d12_fake_backend_reset();
   cl_table.pfnDrawInstanced(list_handle(), 1, 1, 0, 0);
   call = draw_last("draw:set_vertex_attribute_formats");
   CHECK(call != NULL && call->vaf_location_mask == 0x2);
   CHECK(call->vaf_formats[1] == 106 && call->vaf_offsets[1] == 0);
   call = draw_last("draw:bind_vertex_buffers");
   CHECK(call != NULL && call->vb_first == 2);
   CHECK(call->buffers[0] != NULL &&
         call->buffers[0] != d3d12_fake_backend_zero_vertex_buffer());
   CHECK(call->vb_offsets[0] == 4096 && call->vb_sizes[0] == 4096 &&
         call->vb_strides[0] == 12);

   memset(&views[1], 0, sizeof(views[1]));
   cl_table.pfnIASetVertexBuffers(list_handle(), 2, 1, &views[1]);
   d3d12_fake_backend_reset();
   cl_table.pfnDrawInstanced(list_handle(), 1, 1, 0, 0);
   call = draw_last("draw:set_vertex_attribute_formats");
   CHECK(call != NULL && call->vaf_location_mask == 0x2);
   CHECK(call->vaf_formats[1] == 109 && call->vaf_offsets[1] == 0);
   call = draw_last("draw:bind_vertex_buffers");
   CHECK(call != NULL && call->vb_first == 2);
   CHECK(call->buffers[0] == d3d12_fake_backend_zero_vertex_buffer());

   /* 大 AlignedByteOffset = 8192：未绑时偏移改写为 0，绑上后恢复 8192，再解绑又返回 0。 */
   cl_table.pfnSetPipelineState(list_handle(), hOffsetPso);
   d3d12_fake_backend_reset();
   cl_table.pfnDrawInstanced(list_handle(), 1, 1, 0, 0);
   call = draw_last("draw:set_vertex_attribute_formats");
   CHECK(call != NULL && call->vaf_location_mask == 0x2);
   CHECK(call->vaf_formats[1] == 109 && call->vaf_offsets[1] == 0);
   call = draw_last("draw:bind_vertex_buffers");
   CHECK(call != NULL && call->vb_first == 2);
   CHECK(call->buffers[0] == d3d12_fake_backend_zero_vertex_buffer());
   CHECK(call->vb_offsets[0] == 0 &&
         call->vb_sizes[0] == D3D12_ZERO_VERTEX_BUFFER_SIZE &&
         call->vb_strides[0] == 0);

   views[1].BufferLocation = TEST_GPU_ADDRESS + 4096;
   views[1].SizeInBytes = 16384;
   views[1].StrideInBytes = 16;
   cl_table.pfnIASetVertexBuffers(list_handle(), 2, 1, &views[1]);
   d3d12_fake_backend_reset();
   cl_table.pfnDrawInstanced(list_handle(), 1, 1, 0, 0);
   call = draw_last("draw:set_vertex_attribute_formats");
   CHECK(call != NULL && call->vaf_location_mask == 0x2);
   CHECK(call->vaf_formats[1] == 106 && call->vaf_offsets[1] == 8192);
   call = draw_last("draw:bind_vertex_buffers");
   CHECK(call != NULL && call->vb_first == 2);
   CHECK(call->buffers[0] != d3d12_fake_backend_zero_vertex_buffer());
   CHECK(call->vb_offsets[0] == 4096 && call->vb_sizes[0] == 16384 &&
         call->vb_strides[0] == 16);

   memset(&views[1], 0, sizeof(views[1]));
   cl_table.pfnIASetVertexBuffers(list_handle(), 2, 1, &views[1]);
   d3d12_fake_backend_reset();
   cl_table.pfnDrawInstanced(list_handle(), 1, 1, 0, 0);
   call = draw_last("draw:set_vertex_attribute_formats");
   CHECK(call != NULL && call->vaf_location_mask == 0x2);
   CHECK(call->vaf_formats[1] == 109 && call->vaf_offsets[1] == 0);
   destroy_list();

   /* 3a. 新建命令列表先调 pfnSetPipelineState（此时 draw_state 未分配）、全程不
    * 调 pfnIASetVertexBuffers 即直接绘制全部引用槽从未绑定的管线（hBoardPso：
    * 槽 0 与槽 2）：两个未绑定槽均绑到全零顶点缓冲，紧接第二次绘制不重复绑定。 */
   {
      int bound_slot0 = 0;
      int bound_slot2 = 0;
      int base;
      int i;

      create_list();
      reset_list();
      CHECK(state_absent());
      cl_table.pfnSetPipelineState(list_handle(), hBoardPso);
      CHECK(state_absent());
      cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
      cl_table.pfnSetGraphicsRoot32BitConstant(list_handle(), 0, 0x12345678u,
                                               0);
      cl_table.pfnIaSetTopology(list_handle(),
                                (D3D12DDI_PRIMITIVE_TOPOLOGY)4);
      set_viewport_scissor_blend();
      om_set(1, UINT32_MAX);
      CHECK((state_ptr()->dirty & D3D12_CMD_DRAW_DIRTY_VERTEX_BUFFERS) == 0);
      d3d12_fake_backend_reset();
      sink_reset();

      cl_table.pfnDrawInstanced(list_handle(), 1, 1, 0, 0);
      CHECK(draw_count("draw:draw") == 1);
      CHECK(draw_count("draw:set_vertex_attribute_formats") == 1);
      call = draw_last("draw:set_vertex_attribute_formats");
      CHECK(call != NULL && call->vaf_location_mask == 0x3);
      CHECK(call->vaf_formats[0] == 109 && call->vaf_offsets[0] == 0);
      CHECK(call->vaf_formats[1] == 109 && call->vaf_offsets[1] == 0);
      CHECK(draw_count("draw:bind_vertex_buffers") == 2);
      for (i = 0; i < d3d12_fake_backend_draw_call_count(); i++) {
         call = d3d12_fake_backend_draw_call(i);
         if (call == NULL ||
             strcmp(call->name, "draw:bind_vertex_buffers") != 0)
            continue;
         CHECK(call->vb_count == 1);
         CHECK(call->buffers[0] == d3d12_fake_backend_zero_vertex_buffer());
         CHECK(call->vb_offsets[0] == 0 &&
               call->vb_sizes[0] == D3D12_ZERO_VERTEX_BUFFER_SIZE &&
               call->vb_strides[0] == 0);
         if (call->vb_first == 0)
            bound_slot0++;
         else if (call->vb_first == 2)
            bound_slot2++;
      }
      CHECK(bound_slot0 == 1 && bound_slot2 == 1);

      base = d3d12_fake_backend_step_count();
      cl_table.pfnDrawInstanced(list_handle(), 1, 1, 0, 0);
      CHECK(d3d12_fake_backend_step_count() == base + 1);
      check_step(base, "draw:draw");
      CHECK(draw_count("draw:bind_vertex_buffers") == 2);
      CHECK(draw_count("draw:set_vertex_attribute_formats") == 1);
      destroy_list();
   }

   /* 3b. 新建命令列表先调 pfnSetPipelineState、不调 pfnIASetVertexBuffers 直接绘
    * 制纯零绑定管线（hZeroOnlyPso：零绑定槽 0）：零绑定槽绑到全零顶点缓冲，紧接
    * 第二次绘制不重复绑定。 */
   {
      int base;

      create_list();
      reset_list();
      CHECK(state_absent());
      cl_table.pfnSetPipelineState(list_handle(), hZeroOnlyPso);
      CHECK(state_absent());
      cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
      cl_table.pfnSetGraphicsRoot32BitConstant(list_handle(), 0, 0x12345678u,
                                               0);
      cl_table.pfnIaSetTopology(list_handle(),
                                (D3D12DDI_PRIMITIVE_TOPOLOGY)4);
      set_viewport_scissor_blend();
      om_set(1, UINT32_MAX);
      CHECK((state_ptr()->dirty & D3D12_CMD_DRAW_DIRTY_VERTEX_BUFFERS) == 0);
      d3d12_fake_backend_reset();
      sink_reset();

      cl_table.pfnDrawInstanced(list_handle(), 1, 1, 0, 0);
      CHECK(draw_count("draw:draw") == 1);
      CHECK(draw_count("draw:set_vertex_attribute_formats") == 0);
      CHECK(draw_count("draw:bind_vertex_buffers") == 1);
      call = draw_last("draw:bind_vertex_buffers");
      CHECK(call != NULL && call->vb_first == 0 && call->vb_count == 1);
      CHECK(call->buffers[0] == d3d12_fake_backend_zero_vertex_buffer());
      CHECK(call->vb_offsets[0] == 0 &&
            call->vb_sizes[0] == D3D12_ZERO_VERTEX_BUFFER_SIZE &&
            call->vb_strides[0] == 0);

      base = d3d12_fake_backend_step_count();
      cl_table.pfnDrawInstanced(list_handle(), 1, 1, 0, 0);
      CHECK(d3d12_fake_backend_step_count() == base + 1);
      check_step(base, "draw:draw");
      CHECK(draw_count("draw:bind_vertex_buffers") == 1);
      destroy_list();
   }

   /* 3c. 新建命令列表先调 pfnSetPipelineState、不调 pfnIASetVertexBuffers 直接绘
    * 制同时含未绑定槽（槽 0）与零绑定槽（槽 1）的管线（hZeroMixedPso）：两槽均绑
    * 到全零顶点缓冲，紧接第二次绘制不重复绑定。 */
   {
      int bound_slot0 = 0;
      int bound_slot1 = 0;
      int base;
      int i;

      create_list();
      reset_list();
      CHECK(state_absent());
      cl_table.pfnSetPipelineState(list_handle(), hZeroMixedPso);
      CHECK(state_absent());
      cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
      cl_table.pfnSetGraphicsRoot32BitConstant(list_handle(), 0, 0x12345678u,
                                               0);
      cl_table.pfnIaSetTopology(list_handle(),
                                (D3D12DDI_PRIMITIVE_TOPOLOGY)4);
      set_viewport_scissor_blend();
      om_set(1, UINT32_MAX);
      CHECK((state_ptr()->dirty & D3D12_CMD_DRAW_DIRTY_VERTEX_BUFFERS) == 0);
      d3d12_fake_backend_reset();
      sink_reset();

      cl_table.pfnDrawInstanced(list_handle(), 1, 1, 0, 0);
      CHECK(draw_count("draw:draw") == 1);
      CHECK(draw_count("draw:set_vertex_attribute_formats") == 1);
      call = draw_last("draw:set_vertex_attribute_formats");
      CHECK(call != NULL && call->vaf_location_mask == 0x1);
      CHECK(call->vaf_formats[0] == 109 && call->vaf_offsets[0] == 0);
      CHECK(draw_count("draw:bind_vertex_buffers") == 2);
      for (i = 0; i < d3d12_fake_backend_draw_call_count(); i++) {
         call = d3d12_fake_backend_draw_call(i);
         if (call == NULL ||
             strcmp(call->name, "draw:bind_vertex_buffers") != 0)
            continue;
         CHECK(call->vb_count == 1);
         CHECK(call->buffers[0] == d3d12_fake_backend_zero_vertex_buffer());
         CHECK(call->vb_offsets[0] == 0 &&
               call->vb_sizes[0] == D3D12_ZERO_VERTEX_BUFFER_SIZE &&
               call->vb_strides[0] == 0);
         if (call->vb_first == 0)
            bound_slot0++;
         else if (call->vb_first == 1)
            bound_slot1++;
      }
      CHECK(bound_slot0 == 1 && bound_slot1 == 1);

      base = d3d12_fake_backend_step_count();
      cl_table.pfnDrawInstanced(list_handle(), 1, 1, 0, 0);
      CHECK(d3d12_fake_backend_step_count() == base + 1);
      check_step(base, "draw:draw");
      CHECK(draw_count("draw:bind_vertex_buffers") == 2);
      destroy_list();
   }

   d3d12_pipeline_destroy(make_device(), hZeroMixedPso);
   d3d12_pipeline_destroy(make_device(), hZeroOnlyPso);
   d3d12_pipeline_destroy(make_device(), hOffsetPso);
   d3d12_pipeline_destroy(make_device(), hBoardPso);
   d3d12_element_layout_destroy(make_device(), hZeroMixedLayout);
   d3d12_element_layout_destroy(make_device(), hZeroOnlyLayout);
   d3d12_element_layout_destroy(make_device(), hOffsetLayout);
   d3d12_element_layout_destroy(make_device(), hBoardLayout);
   free(zero_mixed_pso_mem);
   free(zero_only_pso_mem);
   free(offset_pso_mem);
   free(board_pso_mem);
   sink_reset();
}

/* 开发板实测 input_oob 的越界绘制：单元素布局在输入槽 1（Format=6
 * R32G32B32_FLOAT、AlignedByteOffset=0、InputSlotClass=0、
 * InstanceDataStepRate=0、InputRegister=0），顶点输入签名两条（寄存器 0 用户
 * 条目与寄存器 1 的 SV_VertexID，无缺元素零绑定），点拓扑。分别按视图
 * SizeInBytes=24（仅够 2 个顶点）与 SizeInBytes=48（够 4 个顶点）、
 * StrideInBytes=12 录制 DrawInstanced(4, 1, 0, 0)：越界绘制的后端调用序列与
 * 正常绑定非越界绘制逐条完全一致，不调用 cmd_set_vertex_attribute_formats，
 * 槽 1 原样绑定应用缓冲（越界时 size=24, stride=12），不绑定设备级全零缓冲。 */
static void
case_draw_oob_board(void)
{
   static _Alignas(16) unsigned char oob_vs_mem[8192];
   static _Alignas(16) unsigned char oob_layout_mem[4096];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 oob_in[2];
   D3D12DDIARG_INPUT_ELEMENT_DESC oob_elem;
   D3D12DDIARG_CREATEELEMENTLAYOUT_0010 layout_args;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 pso_args;
   D3D12DDI_HSHADER hOobVs;
   D3D12DDI_HELEMENTLAYOUT hOobLayout;
   D3D12DDI_HPIPELINESTATE hOobPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   D3D12DDI_HROOTSIGNATURE hRs;
   D3D12DDI_VERTEX_BUFFER_VIEW view;
   struct d3d12_pipeline_gfx_info info;
   unsigned char *oob_pso_mem = NULL;
   char inbounds_steps[64][64];
   int inbounds_step_count;
   const struct d3d12_fake_backend_draw_call *call;
   int i;

   memset(oob_in, 0, sizeof(oob_in));
   oob_in[0].SystemValue = (D3D10_SB_NAME)0;
   oob_in[0].Register = 0;
   oob_in[0].Mask = 0xf;
   oob_in[0].RegisterComponentType = (D3D10_SB_REGISTER_COMPONENT_TYPE)3;
   oob_in[0].MinPrecision = (D3D11_SB_OPERAND_MIN_PRECISION)0;
   oob_in[1].SystemValue = (D3D10_SB_NAME)6; /* D3D10_SB_NAME_VERTEX_ID */
   oob_in[1].Register = 1;
   oob_in[1].Mask = 0x1;
   oob_in[1].RegisterComponentType = (D3D10_SB_REGISTER_COMPONENT_TYPE)1;
   oob_in[1].MinPrecision = (D3D11_SB_OPERAND_MIN_PRECISION)0;

   hOobVs = create_gfx_shader(
      TEST_SHADER_VERTEX, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
      oob_vs_mem, oob_in, 2, gfx_vs_out, 1);

   memset(&oob_elem, 0, sizeof(oob_elem));
   oob_elem.InputSlot = 1;
   oob_elem.AlignedByteOffset = 0;
   oob_elem.Format = (DXGI_FORMAT)6; /* DXGI_FORMAT_R32G32B32_FLOAT */
   oob_elem.InputSlotClass = (D3D12DDI_INPUT_CLASSIFICATION)0;
   oob_elem.InstanceDataStepRate = 0;
   oob_elem.InputRegister = 0;

   memset(&layout_args, 0, sizeof(layout_args));
   layout_args.pVertexElements = &oob_elem;
   layout_args.NumElements = 1;
   memset(oob_layout_mem, 0, sizeof(oob_layout_mem));
   memset(&hOobLayout, 0, sizeof(hOobLayout));
   hOobLayout.pDrvPrivate = oob_layout_mem;
   CHECK(d3d12_element_layout_calc_private_size(make_device(), &layout_args) >
         0);
   d3d12_element_layout_create(make_device(), &layout_args, hOobLayout);

   oob_pso_mem = (unsigned char *)calloc(1, d3d12_pipeline_gfx_private_size());
   CHECK(oob_pso_mem != NULL);
   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = gfx_rs_mem;
   memset(&pso_args, 0, sizeof(pso_args));
   pso_args.hVertexShader = hOobVs;
   pso_args.hPixelShader = gfx_ps;
   pso_args.hRootSignature = hRs;
   pso_args.hBlendState = gfx_blend;
   pso_args.SampleMask = 0xffffffffu;
   pso_args.hRasterizerState = gfx_raster;
   pso_args.hDepthStencilState = gfx_ds;
   pso_args.hElementLayout = hOobLayout;
   pso_args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   pso_args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT;
   pso_args.NumRenderTargets = 1;
   pso_args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   pso_args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   pso_args.SampleDesc.Count = 1;
   pso_args.NodeMask = 0x1;
   pso_args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   memset(&hOobPso, 0, sizeof(hOobPso));
   hOobPso.pDrvPrivate = oob_pso_mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x5678;
   CHECK(d3d12_pipeline_create(make_device(), &pso_args, hOobPso, hRtPso) ==
         S_OK);
   CHECK(d3d12_pipeline_gfx_get_info(oob_pso_mem, &info));
   CHECK(info.vertex_input.binding_count == 1 &&
         info.vertex_input.bindings[0].binding == 1 &&
         info.vertex_input.bindings[0].stride == 12 &&
         info.vertex_input.attribute_count == 1 &&
         info.vertex_input.attributes[0].location == 0 &&
         info.vertex_input.attributes[0].binding == 1 &&
         info.vertex_input.attributes[0].format == 106 &&
         info.vertex_input.attributes[0].offset == 0 &&
         info.vertex_input.zero_binding == D3D12_VERTEX_INPUT_NO_ZERO_BINDING);

   /* 先录制正常非越界绘制（SizeInBytes=48），记下完整的后端调用序列。 */
   memset(inbounds_steps, 0, sizeof(inbounds_steps));
   create_list();
   reset_list();
   cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
   cl_table.pfnSetGraphicsRoot32BitConstant(list_handle(), 0, 0x12345678u, 0);
   cl_table.pfnSetPipelineState(list_handle(), hOobPso);
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)1);
   memset(&view, 0, sizeof(view));
   view.BufferLocation = TEST_GPU_ADDRESS;
   view.SizeInBytes = 48;
   view.StrideInBytes = 12;
   cl_table.pfnIASetVertexBuffers(list_handle(), 1, 1, &view);
   set_viewport_scissor_blend();
   om_set(1, UINT32_MAX);
   d3d12_fake_backend_reset();
   sink_reset();

   cl_table.pfnDrawInstanced(list_handle(), 4, 1, 0, 0);
   inbounds_step_count = d3d12_fake_backend_step_count();
   CHECK(inbounds_step_count > 0 && inbounds_step_count <= 64);
   for (i = 0; i < inbounds_step_count && i < 64; i++) {
      const char *s = d3d12_fake_backend_step(i);

      snprintf(inbounds_steps[i], sizeof(inbounds_steps[i]), "%s",
               s != NULL ? s : "");
   }
   CHECK(draw_count("draw:set_vertex_attribute_formats") == 0);
   CHECK(draw_count("draw:bind_vertex_buffers") == 1);
   destroy_list();

   /* 再录制开发板实测的越界绘制（SizeInBytes=24, StrideInBytes=12, Draw 4x1）。 */
   create_list();
   reset_list();
   cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
   cl_table.pfnSetGraphicsRoot32BitConstant(list_handle(), 0, 0x12345678u, 0);
   cl_table.pfnSetPipelineState(list_handle(), hOobPso);
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)1);
   view.BufferLocation = TEST_GPU_ADDRESS;
   view.SizeInBytes = 24;
   view.StrideInBytes = 12;
   cl_table.pfnIASetVertexBuffers(list_handle(), 1, 1, &view);
   set_viewport_scissor_blend();
   om_set(1, UINT32_MAX);
   d3d12_fake_backend_reset();
   sink_reset();

   cl_table.pfnDrawInstanced(list_handle(), 4, 1, 0, 0);
   CHECK(d3d12_fake_backend_step_count() == inbounds_step_count);
   for (i = 0; i < inbounds_step_count && i < 64; i++)
      check_step(i, inbounds_steps[i]);
   CHECK(draw_count("draw:set_vertex_attribute_formats") == 0);
   CHECK(draw_count("draw:bind_vertex_buffers") == 1);
   call = draw_last("draw:bind_vertex_buffers");
   CHECK(call != NULL && call->vb_first == 1 && call->vb_count == 1);
   CHECK(call->buffers[0] != NULL &&
         call->buffers[0] != d3d12_fake_backend_zero_vertex_buffer());
   CHECK(call->vb_offsets[0] == 0 && call->vb_sizes[0] == 24 &&
         call->vb_strides[0] == 12);
   call = draw_last("draw:draw");
   CHECK(call != NULL && call->draw_count == 4 && call->instance_count == 1 &&
         call->first == 0 && call->first_instance == 0);
   destroy_list();

   d3d12_pipeline_destroy(make_device(), hOobPso);
   d3d12_element_layout_destroy(make_device(), hOobLayout);
   d3d12_shader_destroy(make_device(), hOobVs);
   free(oob_pso_mem);
   sink_reset();
}

/* 绘制时设备对象缺失 zero_vertex_buffer 的处理：写出原因行，按后端失败处理
 * （列表进出错态、报一次 E_FAIL、不录绘制）。建设备时全零缓冲分配失败的用例见
 * 主设备销毁之后的 case_device_zero_vertex_buffer_alloc_failure（假后端的各步
 * 建成标志是进程内单份静态状态，不能在主设备存活期间另建第二台设备）。 */
static void
case_draw_zero_vertex_buffer_missing(void)
{
   static _Alignas(16) unsigned char layout_mem[4096];
   D3D12DDIARG_INPUT_ELEMENT_DESC elems[2];
   D3D12DDI_HELEMENTLAYOUT hLayout;
   D3D12DDI_HPIPELINESTATE hPso;
   unsigned char *pso_mem = NULL;
   D3D12DDI_VERTEX_BUFFER_VIEW view;
   D3D12DDI_HROOTSIGNATURE hRs;
   const struct d3d12_fake_rt_cmdlist_cb *cb;
   void *saved_zero_vb;
   int errors_at;

   memset(elems, 0, sizeof(elems));
   elems[0].InputSlot = 0;
   elems[0].AlignedByteOffset = 0;
   elems[0].Format = (DXGI_FORMAT)6;
   elems[0].InputSlotClass = (D3D12DDI_INPUT_CLASSIFICATION)0;
   elems[0].InputRegister = 0;
   elems[1].InputSlot = 2;
   elems[1].AlignedByteOffset = 0;
   elems[1].Format = (DXGI_FORMAT)6;
   elems[1].InputSlotClass = (D3D12DDI_INPUT_CLASSIFICATION)0;
   elems[1].InputRegister = 1;
   create_gfx_pso_with_elements(elems, 2, layout_mem, &pso_mem, &hLayout,
                                &hPso);

   create_list();
   reset_list();
   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = gfx_rs_mem;
   cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
   cl_table.pfnSetGraphicsRoot32BitConstant(list_handle(), 0, 0x12345678u, 0);
   cl_table.pfnSetPipelineState(list_handle(), hPso);
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)4);
   memset(&view, 0, sizeof(view));
   view.BufferLocation = TEST_GPU_ADDRESS;
   view.SizeInBytes = 4096;
   view.StrideInBytes = 12;
   cl_table.pfnIASetVertexBuffers(list_handle(), 0, 1, &view);
   set_viewport_scissor_blend();
   om_set(1, UINT32_MAX);
   d3d12_fake_backend_reset();
   sink_reset();

   saved_zero_vb = dev_mem.zero_vertex_buffer;
   dev_mem.zero_vertex_buffer = NULL;
   errors_at = d3d12_fake_rt_cmdlist_count(&rt);

   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == errors_at + 1);
   cb = d3d12_fake_rt_cmdlist(&rt, errors_at);
   CHECK(cb != NULL && cb->hr == (HRESULT)E_FAIL);
   CHECK(sink_contains("has no zero vertex buffer"));
   CHECK(draw_count("draw:draw") == 0);

   dev_mem.zero_vertex_buffer = saved_zero_vb;
   d3d12_pipeline_destroy(make_device(), hPso);
   d3d12_element_layout_destroy(make_device(), hLayout);
   free(pso_mem);
   destroy_list();
   sink_reset();
}

/* 建设备时全零顶点缓冲分配失败：返回 E_OUTOFMEMORY，写出原因行（对象、大小 64、
 * 返回码），已建的前三步按逆序拆干净，不调 fake_buffer_create，存活设备归 0。 */
static void
case_device_zero_vertex_buffer_alloc_failure(void)
{
   D3D12DDIARG_OPENADAPTER local_open;
   struct d3d12_device tmp_dev;
   D3D12DDIARG_CREATEDEVICE_0109 dev_args;

   memset(&local_open, 0, sizeof(local_open));
   CHECK(SUCCEEDED(d3d12_fake_rt_open(&rt, &local_open)));
   d3d12_fake_backend_reset();
   sink_reset();
   d3d12_fake_backend_fail_zero_vertex_buffer_create(E_OUTOFMEMORY);
   memset(&tmp_dev, 0, sizeof(tmp_dev));
   memset(&dev_args, 0, sizeof(dev_args));
   dev_args.hRTDevice.handle = &rt;
   dev_args.Interface = 0x000C0050;
   dev_args.Version = 0x006E0000;
   dev_args.pKTCallbacks = &rt.kt_cbs;
   dev_args.hDrvDevice.pDrvPrivate = &tmp_dev;
   dev_args.p12UMCallbacks_0062 = &rt.um_cbs;
   dev_args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   CHECK(d3d12_device_create(local_open.hAdapter, &dev_args) == E_OUTOFMEMORY);
   CHECK(tmp_dev.logical_device == NULL && tmp_dev.zero_vertex_buffer == NULL);
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
   CHECK(d3d12_device_live_count() == 0);
   CHECK(sink_contains("zero vertex buffer") && sink_contains("64") &&
         sink_contains("0x8007000e"));
   d3d12_fake_backend_fail_zero_vertex_buffer_create(S_OK);
   local_open.pAdapterFuncs->pfnCloseAdapter(local_open.hAdapter);
   sink_reset();
}

/* ---- 三段图形管线状态的绑定 ------------------------------------------------- */

/* 设三段的管线状态后绘制一次：绑定记录的几何句柄等于对象的几何句柄，另外两段
 * 与两段管线状态的用例同口径。几何段是可空的一条，只有两段的管线状态仍交空
 * （case_draw_instanced_order 核对）。 */
static void
case_draw_bind_geometry(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   D3D12DDI_HSHADER hGs;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[1];
   static _Alignas(8) unsigned char gs_mem[8192];
   unsigned char *pso_mem;
   const struct d3d12_fake_backend_draw_call *call;
   void *cmdbuf;

   /* 几何着色器：输入与输出都用开发板实测的顶点输出形（一个 SV_Position），
    * 只用来核对绑定传的是对象里的几何句柄。 */
   signature_entry(&sig[0], 1, 0, 0xf);
   hGs = create_gfx_shader(
      TEST_SHADER_GEOMETRY,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_PASSTHROUGH], gs_mem, sig, 1,
      sig, 1);
   CHECK(hGs.pDrvPrivate != NULL);

   pso_mem = (unsigned char *)calloc(1, d3d12_pipeline_gfx_private_size());
   CHECK(pso_mem != NULL);
   memset(&args, 0, sizeof(args));
   args.hVertexShader = gfx_vs;
   args.hGeometryShader = hGs;
   args.hPixelShader = gfx_ps;
   args.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   args.hBlendState = gfx_blend;
   args.SampleMask = 0;
   args.hRasterizerState = gfx_raster;
   args.hDepthStencilState = gfx_ds;
   args.hElementLayout = gfx_layout;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = pso_mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   CHECK(d3d12_pipeline_gfx_get_geometry_shader(pso_mem) != NULL);

   cmdbuf = begin_draw_recording();
   cl_table.pfnSetPipelineState(list_handle(), hPso);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);

   call = draw_last("draw:bind_gfx_shaders");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->vertex_shader ==
         d3d12_pipeline_gfx_get_vertex_shader(hPso.pDrvPrivate));
   CHECK(call->geometry_shader != NULL);
   CHECK(call->geometry_shader ==
         d3d12_pipeline_gfx_get_geometry_shader(hPso.pDrvPrivate));
   CHECK(call->fragment_shader ==
         d3d12_pipeline_gfx_get_fragment_shader(hPso.pDrvPrivate));
   printf("draw bind: geometry shader %p bound to the command buffer\n",
          call->geometry_shader);

   d3d12_pipeline_destroy(make_device(), hPso);
   d3d12_shader_destroy(make_device(), hGs);
   free(pso_mem);
   destroy_list();
   sink_reset();
}

/* 未细分的补丁作几何段输入（gfx_gs_patch3，InputPatch<VSOut, 3>）：管线状态的拓扑
 * 类型是补片、没有外壳与域段。设 3_CONTROL_POINT_PATCHLIST（35）绘制：拓扑交补丁
 * 列表、控制点数 3、绘制照录，不写外壳控制点数不符的一行；换 4_CONTROL_POINT_
 * PATCHLIST（36）：与几何段的输入补丁大小不符，跳过并写原因，后端不收调用。 */
static void
case_draw_geometry_patch(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   D3D12DDI_HSHADER hGs;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[1];
   static _Alignas(8) unsigned char gs_mem[8192];
   unsigned char *pso_mem;
   const struct d3d12_fake_backend_draw_call *call;
   struct d3d12_pipeline_gfx_info info;

   signature_entry(&sig[0], 1, 0, 0xf);
   hGs = create_gfx_shader(
      TEST_SHADER_GEOMETRY, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_PATCH3],
      gs_mem, sig, 1, sig, 1);
   CHECK(hGs.pDrvPrivate != NULL);

   pso_mem = (unsigned char *)calloc(1, d3d12_pipeline_gfx_private_size());
   CHECK(pso_mem != NULL);
   memset(&args, 0, sizeof(args));
   args.hVertexShader = gfx_vs;
   args.hGeometryShader = hGs;
   args.hPixelShader = gfx_ps;
   args.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   args.hBlendState = gfx_blend;
   args.SampleMask = 0;
   args.hRasterizerState = gfx_raster;
   args.hDepthStencilState = gfx_ds;
   args.hElementLayout = gfx_layout;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = pso_mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(info.geometry_patch_vertices == 3 && !info.has_tessellation);

   begin_draw_recording();
   cl_table.pfnSetPipelineState(list_handle(), hPso);
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)35);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 6, 1, 0, 0);
   call = draw_last("draw:set_topology");
   CHECK(call != NULL && call->topology == D3D12_DRAW_TOPOLOGY_VK_PATCH_LIST);
   call = draw_last("draw:set_patch_control_points");
   CHECK(call != NULL && call->patch_control_points == 3);
   call = draw_last("draw:bind_gfx_shaders");
   CHECK(call != NULL && call->geometry_shader ==
                            d3d12_pipeline_gfx_get_geometry_shader(pso_mem));
   CHECK(draw_count("draw:draw") == 1);
   CHECK(!sink_contains("the hull shader declares"));
   CHECK(!sink_contains("the draw is skipped"));

   d3d12_fake_backend_reset();
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)36);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 8, 1, 0, 0);
   CHECK(sink_contains("topology 36 has 4 control points but the geometry "
                       "shader of pipeline state"));
   CHECK(sink_contains("takes a patch of 3 control points, the draw is "
                       "skipped"));
   check_no_backend_calls();
   destroy_list();

   d3d12_pipeline_destroy(make_device(), hPso);
   d3d12_shader_destroy(make_device(), hGs);
   free(pso_mem);
   sink_reset();
}

/* 未细分的补丁直送流输出（D3D11.3 功能规范 11.8.1.2）：带流输出的顶点程序放在几何
 * 句柄里（与 create_so_pso 同一份对象），没有几何段，管线状态的拓扑类型是补片。设
 * 3_CONTROL_POINT_PATCHLIST（35）绘制：不跳过，拓扑交补丁列表、控制点数 3，绘制照
 * 录；没有几何段时不核补丁大小，不写"takes a patch of"一行。 */
static void
case_draw_so_patch(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   unsigned char *pso_mem;
   const struct d3d12_fake_backend_draw_call *call;
   struct d3d12_pipeline_gfx_info info;

   pso_mem = (unsigned char *)calloc(1, d3d12_pipeline_gfx_private_size());
   CHECK(pso_mem != NULL);
   memset(&args, 0, sizeof(args));
   args.hVertexShader = gfx_vs;
   args.hGeometryShader = gfx_so;
   args.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   args.hBlendState = gfx_blend;
   args.SampleMask = 0;
   args.hRasterizerState = gfx_raster;
   args.hDepthStencilState = gfx_ds;
   args.hElementLayout = gfx_layout;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = pso_mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   CHECK(d3d12_pipeline_gfx_get_info(pso_mem, &info));
   CHECK(!info.has_geometry && !info.has_tessellation &&
         info.geometry_patch_vertices == 0 &&
         info.topology_type == D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH);

   begin_draw_recording();
   cl_table.pfnSetPipelineState(list_handle(), hPso);
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)35);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 6, 1, 0, 0);
   call = draw_last("draw:set_topology");
   CHECK(call != NULL && call->topology == D3D12_DRAW_TOPOLOGY_VK_PATCH_LIST);
   call = draw_last("draw:set_patch_control_points");
   CHECK(call != NULL && call->patch_control_points == 3);
   CHECK(draw_count("draw:draw") == 1);
   CHECK(!sink_contains("takes a patch of"));
   CHECK(!sink_contains("the draw is skipped"));
   destroy_list();

   d3d12_pipeline_destroy(make_device(), hPso);
   free(pso_mem);
   sink_reset();
}

/* ---- 细分管线状态的绘制 ------------------------------------------------------ */

/* 签名系统值（D3D10_SB_NAME 的取值，d3d12_pipeline_gfx_test.c 同一组）：
 * SV_TessFactor 三角域 13、SV_InsideTessFactor 三角域 14。 */
#define TEST_SV_TESS_FACTOR_TRI 13u
#define TEST_SV_INSIDE_TESS_FACTOR_TRI 14u

/* 细分管线状态的绘制（细分语料对 gfx_hs/gfx_ds_patch_consts，外壳声明 3 个输入
 * 控制点）：设细分管线状态与 3_CONTROL_POINT_PATCHLIST（35）后绘制一次，后端
 * 记录拓扑 10（补丁列表）、重启假、补丁控制点数 3、绑定的外壳与域句柄等于对
 * 象的；同一状态再画一次不重设控制点数；换成 4_CONTROL_POINT_PATCHLIST（36，
 * 外壳声明 3）画一次：控制点数 4、写一行"the draw uses the topology"的原因、
 * 绘制仍然录；三角列表配细分管线状态被跳过一次并写原因；Bundle 里设补丁拓扑
 * 后绘制，回放的记录与直接录制相同。 */
static void
case_draw_tessellation(void)
{
   /* 签名与 d3d12_pipeline_gfx_test.c 的 tess_signatures_init 同一组：外壳的
    * 输入两个控制点分量、输出三个；补丁常量六个（三角域的四个因子加两个用户
    * 分量）；域段多交一个视口号；像素段读两个控制点分量。 */
   D3D12DDIARG_SIGNATURE_ENTRY_0012 cp_two[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 cp_three[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 patch_tri[6];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ds_out[3];
   static _Alignas(8) unsigned char vs_patch_mem[8192];
   static _Alignas(8) unsigned char hs_mem[8192];
   static _Alignas(8) unsigned char ds_mem[8192];
   static _Alignas(8) unsigned char ps_read_mem[8192];
   static const char *const order[] = {
      "draw:begin_rendering",          "draw:bind_gfx_shaders",
      "draw:set_gfx_state",            "draw:set_topology",
      "draw:set_patch_control_points", "draw:bind_index_buffer",
      "draw:set_viewports",            "draw:set_scissors",
      "draw:set_blend_constants",      "draw:set_stencil_reference",
      "draw:set_depth_bias",           "draw:set_depth_stencil_write",
      "bind:cmd_bind_heap_sets",       "bind:cmd_push_root",
      "draw:draw",
   };
   D3D12DDI_HSHADER hVsPatch, hHs, hDs, hPs;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   unsigned char *pso_mem;
   const struct d3d12_fake_backend_draw_call *call;
   struct draw_step_snapshot direct_snap, bundle_snap;
   void *cmdbuf;
   int base;

   signature_entry(&cp_two[0], 1 /* SV_Position */, 0, 0xf);
   signature_entry(&cp_two[1], 0 /* TEXCOORD0 */, 1, 0x3);
   cp_three[0] = cp_two[0];
   cp_three[1] = cp_two[1];
   signature_entry(&cp_three[2], 0 /* TEXCOORD1 */, 2, 0xf);
   signature_entry(&patch_tri[0], TEST_SV_TESS_FACTOR_TRI, 0, 0x8);
   signature_entry(&patch_tri[1], 0 /* USER0 */, 0, 0x1);
   signature_entry(&patch_tri[2], 0 /* USER1 */, 0, 0x2);
   signature_entry(&patch_tri[3], TEST_SV_TESS_FACTOR_TRI, 1, 0x8);
   signature_entry(&patch_tri[4], TEST_SV_TESS_FACTOR_TRI, 2, 0x8);
   signature_entry(&patch_tri[5], TEST_SV_INSIDE_TESS_FACTOR_TRI, 3, 0x1);
   ds_out[0] = cp_two[0];
   ds_out[1] = cp_two[1];
   signature_entry(&ds_out[2], 5 /* SV_ViewportArrayIndex */, 2, 0x1);

   hVsPatch = create_gfx_shader(
      TEST_SHADER_VERTEX, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_PATCH],
      vs_patch_mem, NULL, 0, cp_two, 2);
   hHs = create_tess_shader_obj(
      true, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_HS_PATCH_CONSTS], hs_mem,
      cp_two, 2, cp_three, 3, patch_tri, 6);
   hDs = create_tess_shader_obj(
      false, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_PATCH_CONSTS], ds_mem,
      cp_three, 3, ds_out, 3, patch_tri, 6);
   hPs = create_gfx_shader(TEST_SHADER_PIXEL,
                           &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_READ_ONE],
                           ps_read_mem, cp_two, 2, NULL, 0);
   CHECK(hVsPatch.pDrvPrivate != NULL);
   CHECK(hHs.pDrvPrivate != NULL);
   CHECK(hDs.pDrvPrivate != NULL);
   CHECK(hPs.pDrvPrivate != NULL);

   /* 四段（顶点、外壳、域、像素）管线状态，拓扑类型是补片；外壳与域句柄非空。
    * 顶点段不带输入布局（语料的顶点段没有输入签名）。 */
   pso_mem = (unsigned char *)calloc(1, d3d12_pipeline_gfx_private_size());
   CHECK(pso_mem != NULL);
   memset(&args, 0, sizeof(args));
   args.hVertexShader = hVsPatch;
   args.hHullShader = hHs;
   args.hDomainShader = hDs;
   args.hPixelShader = hPs;
   args.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   args.hBlendState = gfx_blend;
   args.SampleMask = 0;
   args.hRasterizerState = gfx_raster;
   args.hDepthStencilState = gfx_ds;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.ViewInstancingDesc.ViewInstanceCount = 0;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = pso_mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   CHECK(d3d12_pipeline_gfx_get_hull_shader(pso_mem) != NULL);
   CHECK(d3d12_pipeline_gfx_get_domain_shader(pso_mem) != NULL);

   /* 设细分管线状态与 35（3 个控制点）后绘制一次：次序是 15 项（顶点缓冲不被
    * 这份管线状态引用，没有 bind_vertex_buffers 一项）。 */
   cmdbuf = begin_draw_recording();
   cl_table.pfnSetPipelineState(list_handle(), hPso);
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)35);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   check_steps(order, 15);

   call = draw_last("draw:bind_gfx_shaders");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->vertex_shader ==
         d3d12_pipeline_gfx_get_vertex_shader(hPso.pDrvPrivate));
   CHECK(call->hull_shader ==
         d3d12_pipeline_gfx_get_hull_shader(hPso.pDrvPrivate));
   CHECK(call->domain_shader ==
         d3d12_pipeline_gfx_get_domain_shader(hPso.pDrvPrivate));
   CHECK(call->geometry_shader == NULL);
   CHECK(call->fragment_shader ==
         d3d12_pipeline_gfx_get_fragment_shader(hPso.pDrvPrivate));
   call = draw_last("draw:set_topology");
   CHECK(call != NULL && call->topology == D3D12_DRAW_TOPOLOGY_VK_PATCH_LIST);
   CHECK(call != NULL && call->restart_enable == false);
   call = draw_last("draw:set_patch_control_points");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call != NULL && call->patch_control_points == 3);
   CHECK(draw_count("draw:set_patch_control_points") == 1);
   CHECK(!sink_contains("the draw uses the topology"));
   CHECK(draw_count("draw:draw") == 1);
   snapshot_steps(&direct_snap);

   /* 同一状态再画一次：全部记账命中，只录绘制，控制点数不重设。 */
   base = d3d12_fake_backend_step_count();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(d3d12_fake_backend_step_count() == base + 1);
   check_step(base, "draw:draw");
   CHECK(draw_count("draw:set_patch_control_points") == 1);
   CHECK(draw_count("draw:draw") == 2);

   /* 换 36（4 个控制点，外壳声明 3）：重设控制点数 4，写一次原因，绘制正常。 */
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)36);
   sink_reset();
   base = d3d12_fake_backend_step_count();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(d3d12_fake_backend_step_count() == base + 3);
   check_step(base + 0, "draw:set_topology");
   check_step(base + 1, "draw:set_patch_control_points");
   check_step(base + 2, "draw:draw");
   call = draw_last("draw:set_patch_control_points");
   CHECK(call != NULL && call->patch_control_points == 4);
   CHECK(sink_contains("topology 36 has 4 control points, the hull shader "
                       "declares 3; the draw uses the topology"));
   CHECK(sink_count("the draw uses the topology") == 1);
   CHECK(draw_count("draw:draw") == 3);

   /* 三角列表配细分管线状态：类型不符的跳过。 */
   d3d12_fake_backend_reset();
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)4);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(sink_contains("declares topology type"));
   check_no_backend_calls();
   destroy_list();

   /* Bundle 里设细分管线状态、补丁拓扑与一次绘制：新直接列表做同一段前置之
    * 后回放，后端次序与直接录制相同，拓扑、控制点数与各段句柄也相同。 */
   {
      static uint64_t bundle_mem[256];
      D3D12DDIARG_CREATE_COMMAND_LIST_0040 list_args;
      D3D12DDI_HRTCOMMANDLIST hRTList;
      D3D12DDI_HCOMMANDLIST hBundle;
      int recorded;

      memset(bundle_mem, 0, sizeof(bundle_mem));
      memset(&list_args, 0, sizeof(list_args));
      list_args.Type = D3D12DDI_COMMAND_LIST_TYPE_BUNDLE;
      list_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
      list_args.ID = 2;
      memset(&hBundle, 0, sizeof(hBundle));
      hBundle.pDrvPrivate = bundle_mem;
      memset(&hRTList, 0, sizeof(hRTList));
      hRTList.handle = &rt;
      CHECK(core_table.pfnCreateCommandList(make_device(), &list_args, hBundle,
                                            hRTList) == S_OK);
      {
         D3D12DDIARG_RESETCOMMANDLIST_0040 reset_args;

         memset(&reset_args, 0, sizeof(reset_args));
         reset_args.hDrvCommandRecorder.pDrvPrivate = recorder_mem;
         cl_table.pfnResetCommandList(hBundle, &reset_args);
      }
      recorded = d3d12_fake_backend_step_count();
      cl_table.pfnSetPipelineState(hBundle, hPso);
      cl_table.pfnIaSetTopology(hBundle, (D3D12DDI_PRIMITIVE_TOPOLOGY)35);
      cl_table.pfnDrawInstanced(hBundle, 3, 1, 0, 0);
      /* 录制只落进 Bundle：后端没有新的调用。 */
      CHECK(d3d12_fake_backend_step_count() == recorded);
      cl_table.pfnCloseCommandList(hBundle);

      begin_valid_draw();
      d3d12_fake_backend_reset();
      sink_reset();
      cl_table.pfnExecuteBundle(list_handle(), hBundle);
      snapshot_steps(&bundle_snap);
      check_same_steps(&direct_snap, &bundle_snap);
      call = draw_last("draw:bind_gfx_shaders");
      CHECK(call != NULL &&
            call->hull_shader ==
               d3d12_pipeline_gfx_get_hull_shader(hPso.pDrvPrivate));
      CHECK(call != NULL &&
            call->domain_shader ==
               d3d12_pipeline_gfx_get_domain_shader(hPso.pDrvPrivate));
      call = draw_last("draw:set_topology");
      CHECK(call != NULL &&
            call->topology == D3D12_DRAW_TOPOLOGY_VK_PATCH_LIST &&
            call->restart_enable == false);
      call = draw_last("draw:set_patch_control_points");
      CHECK(call != NULL && call->patch_control_points == 3);
      CHECK(draw_count("draw:draw") == 1);
      CHECK(!sink_contains("the draw is skipped"));

      core_table.pfnDestroyCommandList(make_device(), hBundle);
   }

   d3d12_pipeline_destroy(make_device(), hPso);
   d3d12_shader_destroy(make_device(), hVsPatch);
   d3d12_shader_destroy(make_device(), hHs);
   d3d12_shader_destroy(make_device(), hDs);
   d3d12_shader_destroy(make_device(), hPs);
   free(pso_mem);
   destroy_list();
   sink_reset();
}

/* 重交记账：同一管线状态再画只录绘制；换管线状态重交两段着色器与图形状态并
 * 按脏位重刷；复位取用新命令缓冲之后记账清空。 */
static void
case_draw_reuse_and_repipeline(void)
{
   void *cmdbuf;
   int base;

   begin_valid_draw();
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   d3d12_fake_backend_reset();
   sink_reset();

   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:draw") == 1);
   CHECK(draw_count("draw:bind_gfx_shaders") == 1);
   base = d3d12_fake_backend_step_count();

   /* 同一管线状态：管线状态、拓扑与绑定都没有脏位，只录绘制。 */
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(d3d12_fake_backend_step_count() == base + 1);
   check_step(base, "draw:draw");
   CHECK(draw_count("draw:bind_gfx_shaders") == 1);
   CHECK(draw_count("draw:set_depth_stencil_write") == 1);

   /* 换管线状态：置脏全部位（拓扑、顶点与索引缓冲、动态状态），两段着色器与
    * 图形状态按重交记账重交；深度模板写入的值没变，不再设。 */
   cl_table.pfnSetPipelineState(list_handle(), pso_gfx2);
   base = d3d12_fake_backend_step_count();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(d3d12_fake_backend_step_count() == base + 11);
   check_step(base + 0, "draw:bind_gfx_shaders");
   check_step(base + 1, "draw:set_gfx_state");
   check_step(base + 2, "draw:set_topology");
   check_step(base + 3, "draw:bind_vertex_buffers");
   check_step(base + 4, "draw:bind_index_buffer");
   check_step(base + 5, "draw:set_viewports");
   check_step(base + 6, "draw:set_scissors");
   check_step(base + 7, "draw:set_blend_constants");
   check_step(base + 8, "draw:set_stencil_reference");
   check_step(base + 9, "draw:set_depth_bias");
   check_step(base + 10, "draw:draw");
   CHECK(draw_count("draw:set_depth_stencil_write") == 1);
   CHECK(d3d12_cmd_list_gfx_bound((const struct d3d12_cmd_list *)list_mem) ==
         pso_gfx2.pDrvPrivate);

   /* 关闭：命令缓冲正常结束（"单测要求"的"一致"一条）。结束失败时列表进入
    * 出错态，因此状态是已关闭即结束成功；后端另收到一次结束，命令缓冲是取用
    * 的那一个。 */
   close_list();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   {
      const struct d3d12_fake_backend_cmd_call *end =
         d3d12_fake_backend_cmd_call(d3d12_fake_backend_cmd_call_count() - 1);

      CHECK(end != NULL && strcmp(end->name, "cmd:cmdbuf_end") == 0);
      CHECK(end != NULL && end->cmdbuf == cmdbuf);
   }

   /* 复位取用新命令缓冲：新缓冲里没有绑定与状态，记账清空。 */
   reset_list();
   CHECK(d3d12_cmd_list_gfx_bound((const struct d3d12_cmd_list *)list_mem) ==
         NULL);
   destroy_list();
   sink_reset();
}

/* 带索引绘制的次序与非索引绘制相同，最后一项是带索引的绘制，五个参数逐项
 * 核对（首索引与带符号的顶点偏移）。 */
static void
case_draw_indexed(void)
{
   static const char *const order[] = {
      "draw:begin_rendering",         "draw:bind_gfx_shaders",
      "draw:set_gfx_state",           "draw:set_topology",
      "draw:bind_vertex_buffers",     "draw:bind_index_buffer",
      "draw:set_viewports",           "draw:set_scissors",
      "draw:set_blend_constants",     "draw:set_stencil_reference",
      "draw:set_depth_bias",          "draw:set_depth_stencil_write",
      "bind:cmd_bind_heap_sets",      "bind:cmd_push_root",
      "draw:draw_indexed",
   };
   const struct d3d12_fake_backend_draw_call *call;
   void *cmdbuf = begin_draw_recording();

   cl_table.pfnDrawIndexedInstanced(list_handle(), 6, 2, 5, -3, 1);
   check_steps(order, 15);
   call = draw_last("draw:draw_indexed");
   CHECK(call != NULL && call->cmdbuf == cmdbuf);
   CHECK(call->draw_count == 6 && call->instance_count == 2);
   CHECK(call->first == 5 && call->vertex_offset == -3);
   CHECK(call->first_instance == 1);
   CHECK(draw_count("draw:draw") == 0);

   destroy_list();
   sink_reset();
}

/* 条带切断随索引格式重算：同一份管线状态（IBStripCutValue 是 0xFFFF、三角形
 * 带）先做非索引绘制，重启关、不写"0-bit indices"一类的原因；再绑 16 位索引
 * 做带索引绘制，拓扑一步以 restart=true 再调一次。 */
static void
case_draw_strip_cut_recompute(void)
{
   D3D12DDI_HROOTSIGNATURE hRs;
   D3D12DDI_VERTEX_BUFFER_VIEW view;
   const struct d3d12_fake_backend_draw_call *call;

   create_list();
   reset_list();
   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = gfx_rs_mem;
   cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
   cl_table.pfnSetPipelineState(list_handle(), pso_gfx_strip);
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)5);
   memset(&view, 0, sizeof(view));
   view.BufferLocation = TEST_GPU_ADDRESS;
   view.SizeInBytes = 4096;
   view.StrideInBytes = 20;
   cl_table.pfnIASetVertexBuffers(list_handle(), 0, 1, &view);
   set_viewport_scissor_blend();
   om_set(1, UINT32_MAX);
   d3d12_fake_backend_reset();
   sink_reset();

   /* 非索引绘制：没有索引缓冲，重启关；条带切断按关处理不是"不符"，不写原因。 */
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:draw") == 1);
   call = draw_last("draw:set_topology");
   CHECK(call != NULL && call->topology == D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_STRIP);
   CHECK(call->restart_enable == false);
   CHECK(!sink_contains("cannot use it"));
   CHECK(!sink_contains("0-bit"));

   /* 绑 16 位索引再做带索引绘制：索引缓冲脏位使拓扑一步重算，重启打开。 */
   ib_view.BufferLocation = TEST_GPU_ADDRESS + 16384;
   ib_view.SizeInBytes = 1024;
   ib_view.Format = DXGI_FORMAT_R16_UINT;
   cl_table.pfnIASetIndexBuffer(list_handle(), &ib_view);
   cl_table.pfnDrawIndexedInstanced(list_handle(), 6, 1, 0, 0, 0);
   CHECK(draw_count("draw:set_topology") == 2);
   call = draw_last("draw:set_topology");
   CHECK(call != NULL && call->topology == D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_STRIP);
   CHECK(call->restart_enable == true);
   CHECK(!sink_contains("cannot use it"));
   CHECK(draw_count("draw:draw_indexed") == 1);

   destroy_list();
   sink_reset();
}

/* 个数为 0 的绘制什么也不做（顶点数或索引数与实例数任一为 0），不是拒绝：
 * 之后一次真实绘制仍然录，列表留在录制态。 */
static void
case_draw_zero_count(void)
{
   begin_draw_recording();

   cl_table.pfnDrawInstanced(list_handle(), 0, 2, 0, 0);
   check_no_backend_calls();
   cl_table.pfnDrawIndexedInstanced(list_handle(), 3, 0, 0, 0, 0);
   check_no_backend_calls();
   CHECK(!sink_contains("the draw is skipped"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:draw") == 1);

   destroy_list();
   sink_reset();
}

/* 只读 DSV：深度与模板都只读时深度写关、模板写掩码为 0。换成可写 DSV 时通
 * 道按绑定重开、写入按派生的值重设一次。 */
static void
case_draw_read_only_depth(void)
{
   const struct d3d12_fake_backend_draw_call *call;
   int base;

   begin_valid_draw();
   cl_table.pfnSetPipelineState(list_handle(), pso_gfx_ds);
   om_set(1, 1);
   CHECK(acquired_cmdbuf() != NULL);
   d3d12_fake_backend_reset();
   sink_reset();

   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL && call->depth_attach == true);
   CHECK(call->depth_read_only == true && call->stencil_read_only == true);
   call = draw_last("draw:set_depth_stencil_write");
   CHECK(call != NULL && call->depth_write_enable == false);
   CHECK(call->stencil_write_mask == 0);
   CHECK(draw_count("draw:draw") == 1);

   /* 换成可写 DSV（槽 0）：通道先结束再按新绑定开，写入重设一次。 */
   base = d3d12_fake_backend_step_count();
   om_set(1, 0);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   /* 结束旧通道之后紧跟附件写入屏障，再开新通道（d3d12_cmd_pass.h 的
    * d3d12_cmd_pass_end_sync_masks）。 */
   CHECK(d3d12_fake_backend_step_count() == base + 5);
   check_step(base + 0, "draw:end_rendering");
   check_step(base + 1, "cmd:barrier");
   check_step(base + 2, "draw:begin_rendering");
   check_step(base + 3, "draw:set_depth_stencil_write");
   check_step(base + 4, "draw:draw");
   call = draw_last("draw:set_depth_stencil_write");
   CHECK(call != NULL && call->depth_write_enable == true);
   CHECK(call->stencil_write_mask == 0xff);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL && call->depth_read_only == false);

   destroy_list();
   sink_reset();
}

/* 渲染目标的格式与管线状态不符：D3D12 规定为未定义，只写一行原因、仍然绘
 * 制（不是拒绝）。行里写的是管线状态在 DDI 上声明的格式。 */
static void
case_draw_render_target_format(void)
{
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rt;

   begin_draw_recording();
   /* RTV 槽 2 是 BGRA8（87），管线状态声明 R8G8B8A8_UNORM（28）。 */
   rt = rtv_cpu_at(2);
   cl_table.pfnOMSetRenderTargets(list_handle(), 1, &rt, FALSE, NULL);
   sink_reset();

   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(sink_contains("render target slot 0 has format 87 but pipeline state"));
   CHECK(sink_contains("declares format 28, the contents are undefined"));
   CHECK(draw_count("draw:draw") == 1);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   destroy_list();
   sink_reset();
}

/* 没有像素着色器的管线状态（开发板实测：NumRenderTargets=1、RTVFormats[0]=28、
 * 没有像素着色器，绑定的渲染目标格式 28）：管线状态里声明的格式是 28，改记的
 * 格式是 UNKNOWN、空附件掩码 0x1；绑定格式 28 时不写格式不符行。绑定 BGRA8
 * （87）时也不比对：详细开关关闭时不写任何格式行；打开时写一行详细说明，同一
 * 管线状态两次绘制只写一次。 */
static void
case_draw_render_target_format_no_pixel(void)
{
   D3D12DDI_HSHADER no_ps;
   D3D12DDI_HPIPELINESTATE pso;
   unsigned char *pso_mem = NULL;
   struct d3d12_pipeline_gfx_info info;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rt;

   memset(&no_ps, 0, sizeof(no_ps));
   pso = create_gfx_pso_ps(&pso_mem, false,
                           D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED,
                           no_ps);
   CHECK(d3d12_pipeline_gfx_get_info(pso.pDrvPrivate, &info));
   CHECK(!info.has_pixel);
   CHECK(info.render_target_count == 1);
   CHECK(info.declared_render_target_formats[0] ==
         DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(info.render_target_formats[0] == DXGI_FORMAT_UNKNOWN);
   CHECK(info.null_attachment_mask == 0x1);

   /* 绑定格式与声明相同（开发板实测 28 与 28）：不写格式行。 */
   begin_draw_recording();
   cl_table.pfnSetPipelineState(list_handle(), pso);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(!sink_contains("declares format"));
   CHECK(!sink_contains("the formats are not compared"));
   CHECK(draw_count("draw:draw") == 1);
   destroy_list();

   /* 绑定 BGRA8、详细开关关闭：不比对、不写格式行。 */
   begin_draw_recording();
   cl_table.pfnSetPipelineState(list_handle(), pso);
   rt = rtv_cpu_at(2);
   cl_table.pfnOMSetRenderTargets(list_handle(), 1, &rt, FALSE, NULL);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(!sink_contains("declares format"));
   CHECK(draw_count("draw:draw") == 1);
   destroy_list();

   /* 详细开关打开：写一行详细说明（两边的格式），同一管线状态只写一次。 */
   CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1") != 0);
   begin_draw_recording();
   cl_table.pfnSetPipelineState(list_handle(), pso);
   rt = rtv_cpu_at(2);
   cl_table.pfnOMSetRenderTargets(list_handle(), 1, &rt, FALSE, NULL);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(sink_count("render target slot 0 has format 87 and pipeline state") ==
         1);
   CHECK(sink_count("declares format 28, the pipeline state has no pixel "
                    "shader and does not write render targets, the formats "
                    "are not compared") == 1);
   CHECK(!sink_contains("the contents are undefined"));
   CHECK(draw_count("draw:draw") == 2);
   destroy_list();
   CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE", NULL) != 0);

   d3d12_pipeline_destroy(make_device(), pso);
   free(pso_mem);
   sink_reset();
}

/* 每一类拒绝：写原因、跳过、没有后端调用、列表留在录制态（不进错误态）。
 * 每类都从一次合法的前置开始，只改被核的那一项。 */
static void
case_draw_rejections(void)
{
   D3D12DDI_HROOTSIGNATURE hRs;

   /* 没有管线状态。 */
   begin_draw_recording();
   cl_table.pfnSetPipelineState(list_handle(), (D3D12DDI_HPIPELINESTATE){ 0 });
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(sink_contains("no pipeline state is set"));
   check_no_backend_calls();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   destroy_list();

   /* 不是建成的图形管线状态（计算管线状态）。 */
   begin_draw_recording();
   cl_table.pfnSetPipelineState(list_handle(), pso_compute);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(sink_contains("is not a created graphics pipeline state"));
   check_no_backend_calls();
   destroy_list();

   /* 没有图形根签名（设了管线状态之后取消）。 */
   begin_draw_recording();
   memset(&hRs, 0, sizeof(hRs));
   cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(sink_contains("no graphics root signature is set"));
   check_no_backend_calls();
   destroy_list();

   /* 根签名摘要不符：列表上是空的根签名，管线状态带四个双字的根常量。 */
   begin_draw_recording();
   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = gfx_rs_empty_mem;
   cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(sink_contains("does not match the pipeline state"));
   check_no_backend_calls();
   destroy_list();

   /* 拓扑未设。 */
   begin_draw_recording();
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)0);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(sink_contains("no topology is set"));
   check_no_backend_calls();
   destroy_list();

   /* 带邻接的三角形列表（12）与三角形带（13）配三角形管线状态：仍然绘制，拓扑
    * 换成 Vulkan 的 TRIANGLE_LIST_WITH_ADJACENCY（8）与
    * TRIANGLE_STRIP_WITH_ADJACENCY（9），没有跳过的原因行。 */
   {
      static const unsigned topo[2] = { 12u, 13u };
      static const unsigned vk[2] = {
         D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_LIST_WITH_ADJACENCY,
         D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_STRIP_WITH_ADJACENCY,
      };
      const struct d3d12_fake_backend_draw_call *call;

      for (unsigned t = 0; t < 2; t++) {
         begin_draw_recording();
         cl_table.pfnIaSetTopology(list_handle(),
                                   (D3D12DDI_PRIMITIVE_TOPOLOGY)topo[t]);
         sink_reset();
         d3d12_fake_backend_reset();
         cl_table.pfnDrawInstanced(list_handle(), 6, 1, 0, 0);
         CHECK(draw_count("draw:draw") == 1);
         call = draw_last("draw:set_topology");
         CHECK(call != NULL && call->topology == vk[t]);
         CHECK(call != NULL && call->restart_enable == false);
         CHECK(!sink_contains("the draw is skipped"));
         destroy_list();
      }
   }

   /* 带邻接的线列表（10）配三角形管线状态：类型不符的跳过，原因写出线类。 */
   begin_draw_recording();
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)10);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 4, 1, 0, 0);
   CHECK(sink_contains("topology 10 is a line topology"));
   CHECK(sink_contains("declares topology type"));
   check_no_backend_calls();
   destroy_list();

   /* 带邻接的三角形列表而内部设备没有启用 geometryShader：写出字段与取值、
    * 跳过（Vulkan 只在启用 geometryShader 时允许带邻接的拓扑）。图形能力在列表的
    * 绘制状态上取一次（设视口时），因此在建列表之前就让假后端报 geometryShader 为
    * 假；begin_draw_recording 里的假后端复位清掉这个开关，之后再置一次。 */
   d3d12_fake_backend_set_gfx_caps_no_geometry(true);
   begin_draw_recording();
   d3d12_fake_backend_set_gfx_caps_no_geometry(true);
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)12);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 6, 1, 0, 0);
   CHECK(sink_contains("topology 12 has adjacency"));
   CHECK(sink_contains("geometryShader=FALSE"));
   check_no_backend_calls();
   d3d12_fake_backend_set_gfx_caps_no_geometry(false);
   destroy_list();

   /* 补片拓扑配非细分管线状态：类型不符的跳过（细分管线状态的绘制用例
    * case_draw_tessellation 核对补片配细分管线仍然绘制）。 */
   begin_draw_recording();
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)33);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(sink_contains("declares topology type"));
   check_no_backend_calls();
   destroy_list();

   /* 表外的拓扑取值。 */
   begin_draw_recording();
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)100);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(sink_contains("outside the primitive topology table"));
   check_no_backend_calls();
   destroy_list();

   /* 拓扑与管线状态声明的类型不符（点列表对三角形的管线状态）。 */
   begin_draw_recording();
   cl_table.pfnIaSetTopology(list_handle(), (D3D12DDI_PRIMITIVE_TOPOLOGY)1);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(sink_contains("declares topology type"));
   check_no_backend_calls();
   destroy_list();

   /* 带索引绘制没有索引缓冲。 */
   begin_draw_recording();
   cl_table.pfnIASetIndexBuffer(list_handle(), NULL);
   sink_reset();
   cl_table.pfnDrawIndexedInstanced(list_handle(), 3, 1, 0, 0, 0);
   CHECK(sink_contains("no index buffer is set"));
   check_no_backend_calls();
   destroy_list();

   /* 视口个数 0 与裁剪框个数 0 不跳过绘制（vkd3d-proton 的写法：占位视口与
    * 空裁剪框，光栅化不产生片元，顶点一侧仍然执行）。 */
   begin_draw_recording();
   cl_table.pfnRsSetViewports(list_handle(), 0, NULL);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:draw") == 1);
   {
      const struct d3d12_fake_backend_draw_call *vp =
         draw_last("draw:set_scissors");

      CHECK(vp != NULL && vp->scissor_count == 1 && vp->scissors[0][2] == 0u &&
            vp->scissors[0][3] == 0u);
   }
   destroy_list();

   begin_draw_recording();
   cl_table.pfnRsSetScissorRects(list_handle(), 0, NULL);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_count("draw:draw") == 1);
   {
      const struct d3d12_fake_backend_draw_call *sc =
         draw_last("draw:set_scissors");

      CHECK(sc != NULL && sc->scissor_count == 1 && sc->scissors[0][2] == 0u &&
            sc->scissors[0][3] == 0u);
   }
   destroy_list();

   /* 附件的采样数与管线状态不符（槽 1 是四采样的渲染目标）。 */
   begin_draw_recording();
   om_set(2, UINT32_MAX);
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(sink_contains("has sample count"));
   check_no_backend_calls();
   destroy_list();

   sink_reset();
}

/* 后端失败：开通道失败按后端失败处理（报一次 HRESULT、列表进出错态、不录绘
 * 制）。 */
static void
case_draw_backend_failure(void)
{
   const struct d3d12_fake_rt_cmdlist_cb *cb;
   int errors_at;

   begin_draw_recording();
   errors_at = d3d12_fake_rt_cmdlist_count(&rt);
   d3d12_fake_backend_fail_cmd_begin_rendering(E_FAIL);
   sink_reset();

   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == errors_at + 1);
   cb = d3d12_fake_rt_cmdlist(&rt, errors_at);
   CHECK(cb != NULL && cb->hr == (HRESULT)E_FAIL);
   CHECK(sink_contains("cmd_begin_rendering returned HRESULT 0x80004005"));
   CHECK(draw_count("draw:draw") == 0);

   d3d12_fake_backend_fail_cmd_begin_rendering(S_OK);
   destroy_list();
   sink_reset();
}

/* ---- 流输出与变换反馈 ------------------------------------------------------ */

/* 列表上的流输出状态（d3d12_cmd_so.h）：用例核对槽与是否活动。 */
static struct d3d12_cmd_so_state *
so_state(void)
{
   return d3d12_cmd_list_so_state_rw(list_handle(), NULL);
}

/* 一个捕获窗口视图：窗口的地址与大小、填充大小所在的地址。 */
static D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW
so_view(uint64_t buffer, uint64_t size, uint64_t filled)
{
   D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW view;

   memset(&view, 0, sizeof(view));
   view.BufferLocation = buffer;
   view.SizeInBytes = size;
   view.BufferFilledSizeLocation = filled;
   return view;
}

/* 假后端命令表里某一项的条数与最近一条。 */
static int
cmd_call_count_named(const char *name)
{
   int n = d3d12_fake_backend_cmd_call_count();
   int count = 0;
   int i;

   for (i = 0; i < n; i++) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         count++;
   }
   return count;
}

static const struct d3d12_fake_backend_cmd_call *
cmd_call_last(const char *name)
{
   int n = d3d12_fake_backend_cmd_call_count();
   int i;

   for (i = n - 1; i >= 0; i--) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         return call;
   }
   return NULL;
}

/* 从 base 起第 nth（从 0 起）个名为 name 的步骤的下标；没有时返回 -1。 */
static int
step_from(int base, const char *name, int nth)
{
   int i;

   for (i = base; i < d3d12_fake_backend_step_count(); i++) {
      const char *step = d3d12_fake_backend_step(i);

      if (step != NULL && strcmp(step, name) == 0) {
         if (nth == 0)
            return i;
         nth--;
      }
   }
   return -1;
}

/* 堆里一个地址换成的后端缓冲与其中的偏移。 */
static void *
so_heap_buffer(uint64_t address, uint64_t *out_offset)
{
   void *buffer = NULL;
   uint64_t offset = 0;
   uint64_t size = 0;

   CHECK(d3d12_va_map_lookup(&dev_mem.va_map, address, &buffer, &offset, &size));
   if (out_offset != NULL)
      *out_offset = offset;
   return buffer;
}

/* 带流输出的绘制：设目标只存状态；第一次绘制绑四个槽（未绑的槽传空）并带计数
 * 缓冲开始，同一状态再画只录绘制；关闭时结束在结束通道之前，结束用的是开始时的
 * 计数缓冲。 */
static void
case_stream_output_draw(void)
{
   static const char *const order[] = {
      "draw:begin_rendering",         "draw:bind_gfx_shaders",
      "draw:set_gfx_state",           "cmd:bind_xfb_buffers",
      "cmd:begin_xfb",                "draw:set_topology",
      "draw:bind_vertex_buffers",     "draw:bind_index_buffer",
      "draw:set_viewports",           "draw:set_scissors",
      "draw:set_blend_constants",     "draw:set_stencil_reference",
      "draw:set_depth_bias",          "draw:set_depth_stencil_write",
      "bind:cmd_bind_heap_sets",      "bind:cmd_push_root",
      "draw:draw",
   };
   D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW view;
   const struct d3d12_fake_backend_cmd_call *bind, *begin, *end;
   void *heap_buffer;
   uint64_t heap_offset = 0;
   void *cmdbuf;
   int base;
   int end_at, close_at;

   CHECK(cl_table.pfnSOSetTargets != NULL);
   begin_valid_draw();
   cl_table.pfnSetPipelineState(list_handle(), pso_gfx_so);
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   d3d12_fake_backend_reset();
   sink_reset();

   /* 设目标只存状态：不写命令缓冲。 */
   view = so_view(TEST_GPU_ADDRESS, 96, TEST_GPU_ADDRESS + 4096);
   cl_table.pfnSOSetTargets(list_handle(), 0, 1, &view);
   CHECK(d3d12_fake_backend_step_count() == 0);
   heap_buffer = so_heap_buffer(TEST_GPU_ADDRESS, &heap_offset);
   CHECK(so_state() != NULL && so_state()->slots[0].buffer == heap_buffer);
   CHECK(so_state() != NULL && so_state()->slots[0].size == 96);
   CHECK(so_state() != NULL && !so_state()->active);

   /* 第一次绘制：绑四个槽并带计数缓冲开始，随后仍然刷新与录绘制。 */
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   check_steps(order, 17);
   bind = cmd_call_last("cmd:bind_xfb_buffers");
   CHECK(bind != NULL && bind->cmdbuf == cmdbuf);
   CHECK(bind != NULL && bind->xfb_slots[0] == heap_buffer &&
         bind->xfb_offsets[0] == heap_offset && bind->xfb_sizes[0] == 96);
   CHECK(bind != NULL && bind->xfb_slots[1] == NULL && bind->xfb_sizes[1] == 0);
   CHECK(bind != NULL && bind->xfb_slots[2] == NULL &&
         bind->xfb_slots[3] == NULL);
   begin = cmd_call_last("cmd:begin_xfb");
   CHECK(begin != NULL && begin->cmdbuf == cmdbuf);
   CHECK(begin != NULL && begin->xfb_slots[0] == heap_buffer &&
         begin->xfb_offsets[0] == 4096);
   CHECK(begin != NULL && begin->xfb_slots[1] == NULL &&
         begin->xfb_offsets[1] == 0);
   CHECK(so_state() != NULL && so_state()->active);

   /* 同一管线状态再画：活动期内不再绑、不再开始，只录绘制。 */
   base = d3d12_fake_backend_step_count();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(d3d12_fake_backend_step_count() == base + 1);
   check_step(base, "draw:draw");
   CHECK(cmd_call_count_named("cmd:bind_xfb_buffers") == 1);
   CHECK(cmd_call_count_named("cmd:begin_xfb") == 1);

   /* 关闭：结束在结束通道之前，结束交的是开始时的计数缓冲。 */
   base = d3d12_fake_backend_step_count();
   close_list();
   end_at = step_from(base, "cmd:end_xfb", 0);
   close_at = step_from(base, "draw:end_rendering", 0);
   CHECK(end_at >= 0 && close_at >= 0 && end_at < close_at);
   end = cmd_call_last("cmd:end_xfb");
   CHECK(end != NULL && end->cmdbuf == cmdbuf);
   CHECK(end != NULL && end->xfb_slots[0] == heap_buffer &&
         end->xfb_offsets[0] == 4096);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);

   destroy_list();
   sink_reset();
}

/* 换管线状态：换到没有流输出的管线状态时结束在绑着色器之前、之后不再开始；换
 * 回来重新绑与重新开始。 */
static void
case_stream_output_pipeline_change(void)
{
   D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW view;
   void *cmdbuf;
   int base;

   begin_valid_draw();
   cl_table.pfnSetPipelineState(list_handle(), pso_gfx_so);
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   d3d12_fake_backend_reset();
   sink_reset();

   view = so_view(TEST_GPU_ADDRESS, 96, TEST_GPU_ADDRESS + 4096);
   cl_table.pfnSOSetTargets(list_handle(), 0, 1, &view);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(so_state() != NULL && so_state()->active);
   CHECK(cmd_call_count_named("cmd:begin_xfb") == 1);

   /* 没有流输出的管线状态：结束在前、绑着色器在后，之后不开始。 */
   cl_table.pfnSetPipelineState(list_handle(), pso_gfx);
   base = d3d12_fake_backend_step_count();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   check_step(base, "cmd:end_xfb");
   check_step(base + 1, "draw:bind_gfx_shaders");
   CHECK(step_from(base, "cmd:begin_xfb", 0) < 0);
   CHECK(cmd_call_count_named("cmd:end_xfb") == 1);
   CHECK(cmd_call_count_named("cmd:begin_xfb") == 1);
   CHECK(so_state() != NULL && !so_state()->active);

   /* 换回带流输出的管线状态：重新绑、重新开始。 */
   cl_table.pfnSetPipelineState(list_handle(), pso_gfx_so);
   base = d3d12_fake_backend_step_count();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   check_step(base, "draw:bind_gfx_shaders");
   check_step(base + 1, "draw:set_gfx_state");
   check_step(base + 2, "cmd:bind_xfb_buffers");
   check_step(base + 3, "cmd:begin_xfb");
   CHECK(cmd_call_count_named("cmd:bind_xfb_buffers") == 2);
   CHECK(cmd_call_count_named("cmd:begin_xfb") == 2);

   /* 关闭：结束一次，仍在结束通道之前。 */
   base = d3d12_fake_backend_step_count();
   close_list();
   CHECK(step_from(base, "cmd:end_xfb", 0) >= 0);
   CHECK(step_from(base, "cmd:end_xfb", 0) <
         step_from(base, "draw:end_rendering", 0));
   CHECK(cmd_call_count_named("cmd:end_xfb") == 2);
   destroy_list();
   sink_reset();
}

/* 活动时设目标与解除绑定：活动时设目标立即结束，下一次绘制按新绑定开始；
 * pViews 为空解除这一段槽，下一次开始时该槽为空。 */
static void
case_stream_output_rebind(void)
{
   D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW view;
   const struct d3d12_fake_backend_cmd_call *bind, *begin;
   void *heap_buffer;
   uint64_t heap_offset = 0;
   int base;

   begin_valid_draw();
   cl_table.pfnSetPipelineState(list_handle(), pso_gfx_so);
   d3d12_fake_backend_reset();
   sink_reset();

   view = so_view(TEST_GPU_ADDRESS, 96, TEST_GPU_ADDRESS + 4096);
   cl_table.pfnSOSetTargets(list_handle(), 0, 1, &view);
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(so_state() != NULL && so_state()->active);

   /* 活动时设槽 2：立即结束，状态改为未活动。 */
   view = so_view(TEST_GPU_ADDRESS + 32768, 512, TEST_GPU_ADDRESS + 8192);
   base = d3d12_fake_backend_step_count();
   cl_table.pfnSOSetTargets(list_handle(), 2, 1, &view);
   CHECK(d3d12_fake_backend_step_count() == base + 1);
   check_step(base, "cmd:end_xfb");
   CHECK(so_state() != NULL && !so_state()->active);

   /* 下一次绘制按新绑定开始：槽 0 仍是 96、槽 2 是 512。 */
   heap_buffer = so_heap_buffer(TEST_GPU_ADDRESS, &heap_offset);
   base = d3d12_fake_backend_step_count();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(d3d12_fake_backend_step_count() == base + 3);
   check_step(base, "cmd:bind_xfb_buffers");
   check_step(base + 1, "cmd:begin_xfb");
   check_step(base + 2, "draw:draw");
   bind = cmd_call_last("cmd:bind_xfb_buffers");
   CHECK(bind != NULL && bind->xfb_slots[0] == heap_buffer &&
         bind->xfb_offsets[0] == heap_offset && bind->xfb_sizes[0] == 96);
   CHECK(bind != NULL && bind->xfb_offsets[2] == 32768 &&
         bind->xfb_sizes[2] == 512);
   begin = cmd_call_last("cmd:begin_xfb");
   CHECK(begin != NULL && begin->xfb_offsets[0] == 4096 &&
         begin->xfb_offsets[2] == 8192);

   /* pViews 为空：解除槽 0 与 1，活动的变换反馈先结束。 */
   base = d3d12_fake_backend_step_count();
   cl_table.pfnSOSetTargets(list_handle(), 0, 2, NULL);
   CHECK(d3d12_fake_backend_step_count() == base + 1);
   check_step(base, "cmd:end_xfb");
   CHECK(so_state() != NULL && so_state()->slots[0].buffer == NULL);
   CHECK(so_state() != NULL && so_state()->slots[1].buffer == NULL);
   CHECK(so_state() != NULL && so_state()->slots[2].buffer != NULL);

   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   bind = cmd_call_last("cmd:bind_xfb_buffers");
   CHECK(bind != NULL && bind->xfb_slots[0] == NULL && bind->xfb_sizes[0] == 0);
   CHECK(bind != NULL && bind->xfb_slots[1] == NULL && bind->xfb_sizes[1] == 0);
   CHECK(bind != NULL && bind->xfb_slots[2] != NULL &&
         bind->xfb_sizes[2] == 512);
   CHECK(cmd_call_count_named("cmd:begin_xfb") == 3);

   close_list();
   CHECK(cmd_call_count_named("cmd:end_xfb") == 3);
   destroy_list();
   sink_reset();
}

/* 设目标的拒绝、截断与解除：越界、地址不对齐、地址查不到、填充大小为 0、大小越
 * 过堆末尾各写一行原因；空视图解除槽的绑定；截断后的大小到达后端。 */
static void
case_stream_output_target_checks(void)
{
   D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW view;
   const struct d3d12_fake_backend_cmd_call *bind;

   begin_valid_draw();
   d3d12_fake_backend_reset();
   sink_reset();

   /* 越出四个槽：写原因、整次忽略，这条列表上不留下流输出状态。 */
   view = so_view(TEST_GPU_ADDRESS, 96, TEST_GPU_ADDRESS + 4096);
   cl_table.pfnSOSetTargets(list_handle(), 3, 2, &view);
   CHECK(sink_contains("does not fit the 4 stream output buffer slots"));
   CHECK(d3d12_fake_backend_step_count() == 0);
   CHECK(so_state() == NULL);
   cl_table.pfnSOSetTargets(list_handle(), 4, 1, &view);
   CHECK(so_state() == NULL);

   /* 地址不是 4 的倍数：写原因、解除绑定。 */
   sink_reset();
   view = so_view(TEST_GPU_ADDRESS + 2, 96, TEST_GPU_ADDRESS + 4096);
   cl_table.pfnSOSetTargets(list_handle(), 0, 1, &view);
   CHECK(sink_contains("is not a multiple of 4 bytes"));
   CHECK(so_state() != NULL && so_state()->slots[0].buffer == NULL);

   /* 地址不在任何建成的缓冲里：写原因、解除绑定。 */
   sink_reset();
   view = so_view(0x4000000000ull, 96, TEST_GPU_ADDRESS + 4096);
   cl_table.pfnSOSetTargets(list_handle(), 0, 1, &view);
   CHECK(sink_contains("is not inside any created buffer"));
   CHECK(so_state() != NULL && so_state()->slots[0].buffer == NULL);

   /* 填充大小为 0：写原因，槽绑上但不带计数缓冲（从 0 写、结束不写回）。 */
   sink_reset();
   view = so_view(TEST_GPU_ADDRESS, 96, 0);
   cl_table.pfnSOSetTargets(list_handle(), 0, 1, &view);
   CHECK(sink_contains("BufferFilledSizeLocation is 0"));
   CHECK(so_state() != NULL && so_state()->slots[0].buffer != NULL &&
         so_state()->slots[0].counter == NULL);

   /* 大小越过堆末尾：截到剩余字节数并写一行原因。 */
   sink_reset();
   view = so_view(TEST_GPU_ADDRESS + TEST_BUFFER_SIZE - 32, 64,
                  TEST_GPU_ADDRESS + 4096);
   cl_table.pfnSOSetTargets(list_handle(), 1, 1, &view);
   CHECK(sink_contains("is cut to 32 bytes"));
   CHECK(so_state() != NULL && so_state()->slots[1].size == 32);

   /* 空视图：地址与大小都是 0，是应用解除一个槽的绑定的标准输入。槽上原有的绑定
    * 清掉，不写原因。 */
   sink_reset();
   view = so_view(0, 0, 0);
   cl_table.pfnSOSetTargets(list_handle(), 0, 1, &view);
   CHECK(so_state() != NULL && so_state()->slots[0].buffer == NULL &&
         so_state()->slots[0].size == 0);
   CHECK(!sink_contains("ignored") && !sink_contains("rejected"));

   /* 绘制一次：后端收到的是截断后的大小，解开的槽传空句柄与大小 0。 */
   cl_table.pfnSetPipelineState(list_handle(), pso_gfx_so);
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   bind = cmd_call_last("cmd:bind_xfb_buffers");
   CHECK(bind != NULL && bind->xfb_slots[0] == NULL &&
         bind->xfb_sizes[0] == 0);
   CHECK(bind != NULL && bind->xfb_sizes[1] == 32);
   CHECK(cmd_call_count_named("cmd:begin_xfb") == 1);

   close_list();
   destroy_list();
   sink_reset();
}

/* 网格绘制的前置：与 begin_valid_draw 同一份（根签名、一个根常量、视口与裁剪框、
 * 一个颜色渲染目标），管线状态换成网格管线；不设拓扑、顶点缓冲与索引缓冲（网格
 * 管线不读它们）。建立与复位之后清掉后端记录与日志，再取命令缓冲。 */
static void *
begin_mesh_draw(void)
{
   D3D12DDI_HROOTSIGNATURE hRs;

   create_list();
   reset_list();
   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = gfx_rs_mem;
   cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
   cl_table.pfnSetGraphicsRoot32BitConstant(list_handle(), 0, 0x12345678u, 0);
   cl_table.pfnSetPipelineState(list_handle(), pso_mesh);
   set_viewport_scissor_blend();
   om_set(1, UINT32_MAX);
   d3d12_fake_backend_reset();
   sink_reset();
   return acquired_cmdbuf();
}

/* 网格绘制（pfnDispatchMesh，命令列表表下标 67）：
 *   1. 九组组数：1 录一次、0 不发、-1 写原因
 *      拒绝。拒绝有两种：任一维超过 65535，或三维之积超过 2^22；原因串写出三个
 *      组数与乘积值，乘积值一并断言。录下的一次网格绘制三个组数原样交给后端，
 *      网格管线不设拓扑、不绑顶点与索引缓冲、不替换属性格式。
 *   2. 非网格管线与没有管线状态：各写原因丢弃（判定在组数之前）。
 *   3. 根参数上传的阶段掩码：网格管线 0xdf，顶点管线 0x1f。
 *   4. 谓词区间：谓词开着时一次网格绘制的录制两侧各一次 cmd_set_predicate（先有
 *      缓冲与偏移，后为空），区间包住这次绘制；值由 GPU 在执行时读，前端不判。
 */
static void
case_mesh_dispatch(void)
{
   static const struct {
      uint32_t x, y, z;
      int expected; /* 1 录一次；0 不发；-1 写原因拒绝（维度或乘积超限） */
   } groups[] = {
      { 1, 1, 1, 1 },       { 0, 1, 1, 0 },      { 65535, 1, 1, 1 },
      { 65536, 1, 1, -1 },  { 2048, 2048, 1, 1 }, { 2048, 2049, 1, -1 },
      { 4, 2, 3, 1 },       { 64, 64, 1024, 1 }, { 64, 64, 1025, -1 },
   };
   unsigned i;

   for (i = 0; i < sizeof(groups) / sizeof(groups[0]); i++) {
      char coords[64];
      const struct d3d12_fake_backend_draw_call *rec;
      const struct d3d12_fake_backend_bind_call *root;

      begin_mesh_draw();
      cl_table.pfnDispatchMesh(list_handle(), groups[i].x, groups[i].y,
                               groups[i].z);

      if (groups[i].expected > 0) {
         CHECK(draw_count("draw:draw_mesh") == 1);
         rec = draw_last("draw:draw_mesh");
         CHECK(rec != NULL && rec->mesh_group_count[0] == groups[i].x &&
               rec->mesh_group_count[1] == groups[i].y &&
               rec->mesh_group_count[2] == groups[i].z &&
               rec->cmdbuf != NULL);
         /* 网格管线：绑定交空顶点段、空放大段、网格段与像素段。 */
         rec = draw_last("draw:bind_gfx_shaders");
         CHECK(rec != NULL && rec->vertex_shader == NULL &&
               rec->task_shader == NULL && rec->mesh_shader != NULL &&
               rec->fragment_shader != NULL);
         /* 输入装配、顶点缓冲与索引缓冲都不经后端。 */
         CHECK(draw_count("draw:set_topology") == 0);
         CHECK(draw_count("draw:bind_vertex_buffers") == 0);
         CHECK(draw_count("draw:bind_index_buffer") == 0);
         CHECK(draw_count("draw:set_vertex_attribute_formats") == 0);
         /* 根参数上传的阶段掩码对放大与网格两段可见。 */
         root = bind_last("bind:cmd_bind_heap_sets");
         CHECK(root != NULL && root->stages == 0xdfu);
         root = bind_last("bind:cmd_push_root");
         CHECK(root != NULL && root->stages == 0xdfu);
      } else if (groups[i].expected == 0) {
         /* 任一维为 0：不发，不是拒绝（不写原因、也不开后端调用）。 */
         CHECK(draw_count("draw:draw_mesh") == 0);
         CHECK(draw_count("draw:begin_rendering") == 0);
         CHECK(!sink_contains("outside the limits"));
      } else {
         /* 超限：写原因丢弃，三个数与乘积值在行里。 */
         CHECK(draw_count("draw:draw_mesh") == 0);
         CHECK(sink_contains("outside the limits"));
         snprintf(coords, sizeof(coords), "(%u, %u, %u)", groups[i].x,
                  groups[i].y, groups[i].z);
         CHECK(sink_contains(coords));
         snprintf(coords, sizeof(coords), "(product %llu)",
                  (unsigned long long)groups[i].x * groups[i].y * groups[i].z);
         CHECK(sink_contains(coords));
      }
      destroy_list();
   }

   /* 非网格管线：写原因丢弃，不录网格绘制，也不录普通绘制。 */
   begin_draw_recording();
   cl_table.pfnDispatchMesh(list_handle(), 1, 1, 1);
   CHECK(draw_count("draw:draw_mesh") == 0);
   CHECK(sink_contains("has no mesh shader"));
   CHECK(draw_count("draw:draw") == 0);
   destroy_list();

   /* 没有管线状态：写原因丢弃（判定在组数之前）。 */
   create_list();
   reset_list();
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnDispatchMesh(list_handle(), 1, 1, 1);
   CHECK(draw_count("draw:draw_mesh") == 0);
   CHECK(sink_contains("no created graphics pipeline state"));
   destroy_list();

   /* 顶点管线的根参数上传仍是 0x1f。 */
   {
      const struct d3d12_fake_backend_bind_call *root;

      begin_draw_recording();
      cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
      CHECK(draw_count("draw:draw") == 1);
      root = bind_last("bind:cmd_bind_heap_sets");
      CHECK(root != NULL && root->stages == 0x1fu);
      destroy_list();
   }

   /* 谓词区间包住一次网格绘制：先有缓冲与偏移、后为空。 */
   {
      struct d3d12_cmd_predicate *predicate;
      const struct d3d12_fake_backend_cmd_call *first = NULL;
      const struct d3d12_fake_backend_cmd_call *second = NULL;
      int n, k;

      begin_mesh_draw();
      predicate =
         d3d12_cmd_list_predicate_rw((struct d3d12_cmd_list *)list_mem);
      CHECK(predicate != NULL);
      if (predicate != NULL) {
         predicate->active = true;
         predicate->buffer = (void *)(uintptr_t)0x5000;
         predicate->offset = 8;
      }
      sink_reset();
      d3d12_fake_backend_reset();
      cl_table.pfnDispatchMesh(list_handle(), 2, 2, 1);
      CHECK(draw_count("draw:draw_mesh") == 1);
      n = d3d12_fake_backend_cmd_call_count();
      for (k = 0; k < n; k++) {
         const struct d3d12_fake_backend_cmd_call *call =
            d3d12_fake_backend_cmd_call(k);

         if (call == NULL || strcmp(call->name, "cmd:set_predicate") != 0)
            continue;
         if (first == NULL)
            first = call;
         else if (second == NULL)
            second = call;
      }
      CHECK(first != NULL && first->predicate_buffer == (void *)(uintptr_t)0x5000 &&
            first->predicate_offset == 8);
      CHECK(second != NULL && second->predicate_buffer == NULL &&
            second->predicate_offset == 0);
      if (predicate != NULL) {
         predicate->active = false;
         predicate->buffer = NULL;
         predicate->offset = 0;
      }
      destroy_list();
   }
   sink_reset();
}

/* 网格管线的回归：全新命令列表上只设根签名、根常量与网格管线，IA/RS/OM 的
 * 入口都没调过，绘制状态还没有分配。DispatchMesh 的绘制准备必须自己分配状态，
 * 不能按空指针写视图循环的两个字段；这一次仍然录下一次网格绘制，也不写"没有
 * 拓扑"一类原因（网格管线不读拓扑）。 */
static void
case_mesh_dispatch_without_draw_state(void)
{
   D3D12DDI_HROOTSIGNATURE hRs;
   const struct d3d12_fake_backend_draw_call *rec;

   create_list();
   reset_list();
   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = gfx_rs_mem;
   cl_table.pfnSetGraphicsRootSignature(list_handle(), hRs);
   cl_table.pfnSetGraphicsRoot32BitConstant(list_handle(), 0, 0x12345678u, 0);
   cl_table.pfnSetPipelineState(list_handle(), pso_mesh);
   CHECK(state_absent());
   d3d12_fake_backend_reset();
   sink_reset();

   cl_table.pfnDispatchMesh(list_handle(), 2, 1, 1);
   CHECK(state_ptr() != NULL);
   CHECK(draw_count("draw:draw_mesh") == 1);
   rec = draw_last("draw:draw_mesh");
   CHECK(rec != NULL && rec->mesh_group_count[0] == 2 &&
         rec->mesh_group_count[1] == 1 && rec->mesh_group_count[2] == 1);
   rec = draw_last("draw:bind_gfx_shaders");
   CHECK(rec != NULL && rec->vertex_shader == NULL &&
         rec->mesh_shader != NULL && rec->fragment_shader != NULL);
   CHECK(!sink_contains("draw without topology"));
   destroy_list();
   sink_reset();
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   create_device();
   setup_table();
   prepare();

   CHECK(create_buffer() == S_OK);
   /* 池与录制器建一次，各用例里的建列表与复位共用（d3d12_cmd_rt_test.c 的
    * begin_recording 同一写法，只是池与录制器不在每个用例里重建）。 */
   CHECK(create_pool() == S_OK);
   CHECK(create_recorder() == S_OK);
   set_recorder_target();
   setup_graphics_resources();

   case_table_entry();
   case_topology();
   case_index_buffer();
   case_vertex_buffers();
   case_dynamic_viewports();
   case_dynamic_scissors();
   case_dynamic_blend_stencil();
   case_dynamic_flush();
   case_dynamic_depth_bounds();
   case_view_instancing_draw();
   case_view_instancing_per_view();
   case_view_instancing_per_view_deep();
   case_depth_bias();
   case_forced_sample_count_draw();
   case_depth_bias_round_trip();
   case_stencil_reference_two_faces();
   case_dynamic_extra_entries();
   case_strip_cut_dynamic();
   case_dirty();
   case_state_gates();
   case_reset();
   case_draw_prepare();
   case_draw_instanced_order();
   case_draw_depth_bounds();
   case_draw_zero_binding_buffer();
   case_draw_attribute_format_replacement();
   case_draw_attribute_format_zero_int();
   case_draw_attribute_format_zero_binding_bound();
   case_draw_attribute_format_backend_failed();
   case_draw_unbound_board_and_large_offset();
   case_draw_oob_board();
   case_draw_zero_vertex_buffer_missing();
   case_draw_bind_geometry();
   case_draw_geometry_patch();
   case_draw_so_patch();
   case_draw_tessellation();
   case_draw_reuse_and_repipeline();
   case_draw_indexed();
   case_draw_strip_cut_recompute();
   case_draw_zero_count();
   case_draw_read_only_depth();
   case_draw_render_target_format();
   case_draw_render_target_format_no_pixel();
   case_draw_rejections();
   case_mesh_dispatch();
   case_mesh_dispatch_without_draw_state();
   case_draw_backend_failure();
   case_stream_output_draw();
   case_stream_output_pipeline_change();
   case_stream_output_rebind();
   case_stream_output_target_checks();
   case_dynamic_viewport_limit();

   teardown_graphics_resources();
   destroy_recorder();
   destroy_pool();
   destroy_buffer();
   CHECK(mem_is_zero(res_mem, sizeof(res_mem)));

   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0, shaders=0, pipeline states=0"));
   CHECK(d3d12_device_live_count() == 0);
   case_device_zero_vertex_buffer_alloc_failure();

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_cmd_draw_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
