/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * "绘制"一节的入口在内部逻辑设备上的用例，由 d3d12_panvk_device_test 在纹理
 * 用例之后、拆逻辑设备之前调用。照 d3d12_texture_panvk_cases.c 在导入的内存
 * 上建 64×64 的 R8G8B8A8_UNORM 与 D24_UNORM_S8_UINT 图像及视图（视图经纹理
 * 一节的建视图入口，附件视图与 RTV、DSV 记录里交出的对象同一条路），从命令
 * 一节取命令缓冲，只录不提交：提交归队列一节的用例。
 *
 * 渲染通道三项（D12-RT-PASS）的覆盖：三种录制次序，各结束一次命令缓冲（命令
 * 一节的结束入口回成功，通道的开与关配平）：
 *   1. 颜色与深度模板：颜色与深度按 LOAD_OP_CLEAR 开通道（模板挂上但不
 *      参与），通道内清两个矩形，结束。
 *   2. 只有深度：没有颜色附件，深度按 LOAD_OP_CLEAR 开通道，通道内清一个
 *      矩形，结束。
 *   3. 没有附件：没有附件开通道再结束，一次清也不录。
 *
 * 绑定图形两段与设图形状态（D12-DRAW-DRAW 的 PanVK 一侧）的覆盖：
 *   4. 内部管线状态：只有顶点、点拓扑、没有渲染目标、SampleMask=0（开发板
 *      实测的运行时内部图形管线，开发板环境；三种状态描
 *      述的取值没有实测，按 D3D12 的缺省），绑顶点一段、设状态、读回字段、
 *      结束命令缓冲。
 *   5. 顶点加像素：一个 R8G8B8A8_UNORM 渲染目标、三角形、背面剔除、深度测
 *      试开，绑两段、设状态、读回字段、结束命令缓冲。
 *   5c. 细分（D12-GTS-TESS）：顶点、外壳、域、片元四段一起编出（拓扑补丁
 *      列表），绑四段一次、设补丁控制点数 3 与 32 各一次、设一份带外壳与域段
 *      的图形状态一次（阶段描述成对、pTessellationState 非空），读回的补丁
 *      控制点数是最后一次设的值；设 0 与 33（上限 32 之外）各被拒绝一次，命令
 *      缓冲正常结束。
 *   5d. 强制采样数的覆盖掩码加宽（D12-GTS-GEOM）：同一对顶点与常量颜色片元
 *      段按三份编译状态各编一次——强制采样数 0 配一个 R8G8B8A8_UNORM 渲染
 *      目标（不加宽）、4 配一个（加宽）、4 配零个（不加宽）；再加 4 配一个
 *      自己写 SV_Coverage 的片元段（不加宽，保留着色器的覆盖输出）。判据是
 *      片元变体的 fs.writes_coverage 与编译摘要的 fragment_writes_coverage
 *      两项：加宽的变体按"着色器改写覆盖"置这一位。
 *   着色器用 d3d12_gfx_shader_compile_test.c 的 SPIR-V 输入：图形语料经翻译
 *   入口现译（翻译入口的日志走丢弃钩子，不写真实日志文件），经图形着色器
 *   一节的编译入口编出；外壳与域两段的 SPIR-V 在 d3d12_tess_spirv.h。深度
 *   写入是十二项动态状态之一，设状态不写它：用例 5 的状态深度写入为开
 *   （DepthWriteMask=ALL），读回仍是缺省的关——静态状态没有盖住命令缓冲的
 *   动态状态。
 *
 * 输入装配、动态状态与绘制（D12-DRAW-DRAW、D12-DRAW-DYN 的 PanVK 一侧）的
 * 覆盖：
 *   6. 在用例 5 的状态与着色器上录完整的一次：开通道（颜色附件 LOAD 进
 *      STORE 出）→ 绑两个顶点缓冲（第二个为空，D3D12 的解除槽位）→ 绑 16
 *      位索引缓冲 → 三角形带加重启 → 两个视口与两个裁剪框（视口 0 是 Y 翻
 *      转的形状：高度取负）→ 混合系数 → 模板参考值 → 只读的写入（深度写关、
 *      模板写掩码 0）→ 非索引与带索引绘制各一次 → 结束通道 → 结束命令缓冲。
 *      读回核对视口个数与视口 0 的值、拓扑与图元重启、深度写入与正反两面
 *      的模板写掩码——这些量都是设状态入口要求的十二项动态状态的一部分，设
 *      状态不写它们，读回交出的是绘制路径经本节入口设进命令缓冲的当前值。
 *      结束通道之后另逐条解包片元流，核对结束片元作业那几处延迟操作的等待
 *      掩码（rk3588gpu-win/docs/kmd/recovery/page-faults/design.md 第 13 节）：不含自己的信
 *      号槽，等下一个槽以外的全部迭代槽，分支前导先同步等下一个槽
 *      （check_frag_end_waits）。这一段按开着断言的构建录出：掩码含信号槽
 *      时 cs_defer 在结束通道处断言失败，整个用例程序退出。
 *   6b. 改写顶点属性的格式（D12-GSH-INPUT 的 PanVK 一侧）：两属性的图形状态
 *      上改位置号 1 的格式为 R32G32B32A32_SFLOAT 并读回（有效掩码仍是 0x3、
 *      位置号 0 不变），再改回 R32G32_SFLOAT 读回；掩码含有效掩码之外的位置
 *      号、格式是 VK_FORMAT_UNDEFINED 与掩码为 0 各拒一次且读回不变。之后通
 *      道内绑顶点缓冲、录一次绘制并结束命令缓冲（改写置了顶点输入的脏位，
 *      绘制按改后的格式重建顶点着色器的驱动集）。
 *
 * 不合法参数各一次：渲染通道三项的空指针；开通道的渲染区域为空、层数 0、
 * 颜色附件 9 个、个数 1 而颜色附件数组为空、多视图掩码 1 与 contents 标志；
 * 清除的个数 0 与两个数组为空。设状态与绑定的空指针；设状态的 renderPass
 * 非空、pNext 缺 VkPipelineRenderingCreateInfo、动态状态缺一项（十一项）、动
 * 态状态十二项里混进表外一项、个数 12 而动态状态数组为空、缺顶点段、缺光栅化
 * 描述；读回的输出为空。网格管线的绑定：网格加片元、任务加网格加片元两项各
 * 成功一次，网格与顶点、外壳、域、几何四种组合各拒一次。输入装配与动态状态
 * 十二项的空指针与命令缓冲空；绑顶点缓冲的个数 0、数组为空、起点加个数超出
 * 设备的绑定上限；绑索引缓冲的非
 * 空缓冲配 0 大小与表外索引类型；拓扑表外的枚举；视口的个数 0、数组为空、
 * 17 个超出容量、宽度为负；裁剪框的个数 0、数组为空、17 个超出容量（宽与
 * 高是无符号的，负面积传不进来）；混合系数数组为空；两类绘制的空指针。拒
 * 绝发生在录命令之前，同一张命令缓冲随后仍然结束。
 *
 * 后端表与转接（D12-RT-PASS、D12-DRAW-DRAW 的后端表）的覆盖：
 *   7. 真的后端表（d3d12_device_backend_panvk）在假 kmod 设备建出的内部逻辑
 *      设备上走一遍：设备对象只填内部逻辑设备，按前端结构开一次通道（一个
 *      颜色附件 LOAD 进 STORE 出、深度与模板两面各占一个附件、模板面只读）、
 *      通道内按矩形清附件、绑顶点与索引缓冲、设拓扑、视口、裁剪框、混合系
 *      数、模板参考值、写入、两类绘制、设谓词与一次间接绘制、清谓词与三种
 *      间接绘制（带索引与不带、有无计数缓冲四种各一次）、改状态的间接绘制
 *      （经后端表，补丁表一项递增常量）、补丁表一项索引缓冲的两遍间接绘制
 *      （带索引，录完复原索引缓冲状态与图元重启）、间接绘制的四个取值
 *      拒绝、结束通道、结束命令缓冲；绘制前经后端表的绑图形两段与设图形状态
 *      把着色器与状态交给命令缓冲；设备与内部逻辑设备为空时各入口拒绝，换算
 *      处的三类拒绝（渲染参数为空、颜色附件超过 8 槽、索引大小表外 2 与
 *      0xFFFFFFFF）也各一次；挂载条件用模板平面上的视图核（模板专用 DSV 的
 *      视图只有模板面）：视图非空而两面 attach 一假一真，只挂模板一面。
 *   8. 假的后端表（d3d12_fake_backend.c）：十五项收下的参数按原样到达（渲
 *      染参数逐字段、清除的附件与矩形、顶点与索引缓冲、拓扑、视口与裁剪框、
 *      混合系数、模板参考值、写入、两类绘制、两段着色器指针与图形管线状态
 *      摘要的指针与标量字段），开通道注入一次失败，调用次序记进步骤表；另核
 *      设谓词与间接绘制两项的参数、各注入一次失败与调用次序，以及改状态的间接
 *      绘制一项的参数、补丁表、空视图与失败注入；另核转接处把前端描述换成 PanVK
 *      一侧的换算，换算两次、图元重启开关一正一反。
 *   9. 管线状态的转接（D12-DRAW-DRAW）：真的后端表把第一段
 *      d3d12_pipeline_gfx_test.c 的两组参数（开发板实测的运行时内部图形管线：
 *      只有顶点、点拓扑、没有渲染目标；顶点加像素：三角形、一个
 *      R8G8B8A8_UNORM、一个绑定步长 20、两个属性；三种状态描述都取 D3D12 的
 *      缺省——实心、背面剔除、正面顺时针、深度测试与写入开、模板关、混合
 *      关）各设一次，读回核对剔除、填充、正面、深度测试、深度写入、附件 0
 *      的混合使能与采样数（两组的深度格式都是 UNKNOWN：运行时对没有深度
 *      附件格式的管线把静态深度测试按关，深度写入是动态状态、设状态不写，
 *      两组的读回都是关）；绑定两段与设状态各自空设备拒绝、摘要为空拒绝；
 *      渲染目标格式与深度格式表外（0xFFFFFFFF）换不出 Vulkan 格式，各拒绝
 *      一次返回 E_INVALIDARG；命令缓冲随后仍然结束。
 *
 * 纹理拷贝三项（D12-DRAW-TCOPY 的 PanVK 一侧、后端表与转接）的覆盖：
 *   10. PanVK 一侧：图像到缓冲、缓冲到图像、图像到图像各录一次；12 字节纹素
 *      格式（R32G32B32_SFLOAT）按行拆成四段再一次（每段一行、行距 0、缓冲偏移
 *      按对齐后的行距 1024 字节逐行递增），核 PanVK 一侧收下四段、命令缓冲正常
 *      结束。空指针、布局不是 GENERAL、aspect 两位、层数 0、区域个数 0 与区域
 *      数组为空各拒绝一次。
 *   11. 真的后端表：三项各录一次，12 字节格式的四段再一次（区域个数与次序
 *      原样交下去）；设备缺席三项各拒绝一次，区域个数 0 由 PanVK 一侧拒绝。
 *   12. 假后端：区域逐字段核对（缓冲偏移、行距、图像高度、aspect、mip、
 *      层范围、图像偏移与尺寸），图像之间的拷贝核两端的子资源与偏移；三项
 *      各注入一次失败，调用次序记进步骤表。
 *
 * 整张清颜色图像（D12-DRAW-TUCLR 的 PanVK 一侧与后端表）的覆盖：
 *   13. 真的后端表：64×64 的 R32_UINT 存储图像上整张清 {0xcafebabe,0,0,0}
 *      （子资源 mip 0、层 0 到 0），核后端表收下这次清除、命令缓冲仍然结束；
 *      设备没有内部逻辑设备与三个空参数（图像、清除值、范围）各拒绝一次。
 *      只录不提交：假 kmod 设备不执行命令流，图像内存只有 GPU 地址，像素
 *      读回在开发板探针 draw_uavclr 上判定。
 *
 * 返回失败数，0 表示全过。
 */
// 文档：D12-PVK-DEV

#include <string.h>
#include <stdint.h>
#include <stdio.h>

#include "panvk_d3d12.h"

/* 在包含带 windows.h 的前端头之前先包含 v10 命令缓冲头与设备头，用于单测读回
 * cmdbuf->state.gfx.vb.bufs[] 的真实 GPU 地址与大小以及物理、逻辑设备的健壮性特性。 */
#define PAN_ARCH 10
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wc23-extensions"
#include "panvk_physical_device.h"
#include "panvk_device.h"
#include "panvk_shader.h"
#include "csf/panvk_cmd_buffer.h"
#pragma clang diagnostic pop

/* 图形语料与翻译入口（d3d12_gfx_shader_compile_test.c 的同一输入）：语料的
 * 程序头与变体键在前端的头里，翻译实现在前端库里（链接行已带）。后端表的 cmd 与
 * shader 子表（d3d12_cmd_backend.h、d3d12_shader_backend.h）与假后端（d3d12_fake_backend.h）给场景 7 与 8；图形管线
 * 状态摘要（d3d12_pipeline_gfx.h）给场景 8 与 9 的设状态用例。 */
#include "d3d12_cmd_backend.h"
#include "d3d12_device.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_dxil_program.h"
#include "d3d12_fake_backend.h"
#include "d3d12_gfx_shader_key.h"
#include "d3d12_log.h"
#include "d3d12_pipeline_gfx.h"
#include "d3d12_shader_backend.h"
#include "d3d12_shader_dxil.h"
#include "d3d12_tess_spirv.h"

/* 后端各项的原型（深度模板格式的换算 d3d12_panvk_draw_dsv_formats 与真后端表
 * d3d12_device_backend_panvk）。 */
#include "d3d12_panvk_backend.h"

#include "util/macros.h"

static int failures;

#define CHECK(cond, what)                                                      \
   do {                                                                        \
      if (cond) {                                                              \
         printf("  ok   %s\n", what);                                          \
      } else {                                                                 \
         printf("  FAIL %s\n", what);                                          \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 导入的内存对象：8 MiB，按 64 KiB 对齐，属性位 DEVICE_LOCAL（假设备的
 * 内存类型 0 就是它）。两张 64×64 的图像放得下。 */
#define DRAW_MEM_SIZE ((uint64_t)8 * 1024 * 1024)
#define DRAW_MEM_ALIGN ((uint64_t)64 * 1024)
#define DRAW_MEM_PROPS 1u /* VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT */

#define DRAW_WIDTH 64
#define DRAW_HEIGHT 64

/* 12 字节纹素的图像比别的图宽一个纹素：65 纹素 × 12 字节 = 780 字节，按 256
 * 字节对齐后行距是 1024 字节，1024 不能被 12 整除，前端因此按行拆段。64 纹素
 * 时 768 字节已按 256 字节对齐、768/12 = 64 是整数，拆不出来。 */
#define TCOPY_WIDTH 65
#define TCOPY_ROW_PITCH 1024

static VkDeviceMemory draw_mem;
static uint64_t draw_mem_address;

/* 一张图像连着它的视图：视图的 aspect 由调用方给出（深度模板图像的两面
 * 一起看）。 */
struct draw_target {
   VkImage image;
   VkImageView view;
};

static bool
import_memory(struct panvk_device *ldev)
{
   VkResult result = panvk_d3d12_internal_memory_import(
      ldev, 0x10, (void *)(uintptr_t)0x20, DRAW_MEM_SIZE, DRAW_MEM_ALIGN,
      DRAW_MEM_PROPS, false, &draw_mem, &draw_mem_address, NULL);
   return result == VK_SUCCESS && draw_mem != VK_NULL_HANDLE &&
          draw_mem_address != 0;
}

static struct draw_target
make_target(struct panvk_device *ldev, const VkImageCreateInfo *ci,
            VkImageViewType view_type, uint32_t layer_count,
            VkImageAspectFlags aspects, const char *query_what,
            const char *image_what, const char *view_what)
{
   struct panvk_d3d12_image_info info;
   struct panvk_d3d12_image_view_params view_params;
   struct panvk_d3d12_image_view_descs descs;
   struct draw_target target = {VK_NULL_HANDLE, VK_NULL_HANDLE};
   VkResult result;

   result = panvk_d3d12_internal_image_query(ldev, ci,
                                             PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
                                             &info);
   CHECK(result == VK_SUCCESS, query_what);
   if (result != VK_SUCCESS)
      return target;

   {
      VkImage image = VK_NULL_HANDLE;
      uint64_t address = 0;

      result = panvk_d3d12_internal_image_create(
         ldev, ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, draw_mem, 0, &image,
         &address);
      CHECK(result == VK_SUCCESS && image != VK_NULL_HANDLE && address != 0,
            image_what);
      if (result != VK_SUCCESS)
         return target;
      target.image = image;
   }

   memset(&view_params, 0, sizeof(view_params));
   view_params.image = target.image;
   view_params.format = ci->format;
   view_params.type = view_type;
   view_params.aspects = aspects;
   view_params.level_count = 1;
   view_params.layer_count = layer_count;
   memset(&descs, 0, sizeof(descs));
   result = panvk_d3d12_internal_image_view_create(ldev, &view_params,
                                                   &target.view, &descs);
   CHECK(result == VK_SUCCESS && target.view != VK_NULL_HANDLE, view_what);
   if (result != VK_SUCCESS)
      target.view = VK_NULL_HANDLE;
   return target;
}

static void
drop_target(struct panvk_device *ldev, struct draw_target *target)
{
   if (target->view != VK_NULL_HANDLE)
      panvk_d3d12_internal_image_view_destroy(ldev, target->view);
   if (target->image != VK_NULL_HANDLE)
      panvk_d3d12_internal_image_destroy(ldev, target->image);
   target->image = VK_NULL_HANDLE;
   target->view = VK_NULL_HANDLE;
}

/* 只建图像、不建视图：纹理拷贝的源与目的不需要视图。用途位取两向传输，
 * 与已有的颜色图像同一条建法。宽度由调用方给出：12 字节纹素的那张要比别的
 * 图宽一个纹素，行距才不能被 12 整除。 */
static VkImage
make_copy_image(struct panvk_device *ldev, VkFormat format, uint32_t width,
                const char *query_what, const char *image_what)
{
   const VkImageCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = format,
      .extent = {width, DRAW_HEIGHT, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
   };
   struct panvk_d3d12_image_info info;
   VkImage image = VK_NULL_HANDLE;
   uint64_t address = 0;
   VkResult result;

   result = panvk_d3d12_internal_image_query(ldev, &ci,
                                             PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
                                             &info);
   CHECK(result == VK_SUCCESS, query_what);
   if (result != VK_SUCCESS)
      return VK_NULL_HANDLE;

   result = panvk_d3d12_internal_image_create(
      ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, draw_mem, 0, &image,
      &address);
   CHECK(result == VK_SUCCESS && image != VK_NULL_HANDLE && address != 0,
         image_what);
   if (result != VK_SUCCESS)
      return VK_NULL_HANDLE;
   return image;
}

/* 取一张正在录制的命令缓冲；失败时返回 NULL 并计一次。 */
static void *
acquire_cmdbuf(struct panvk_device *ldev, void *pool, const char *what)
{
   void *cmdbuf = NULL;

   VkResult result = panvk_d3d12_internal_cmdbuf_acquire(ldev, pool, NULL,
                                                         &cmdbuf);
   CHECK(result == VK_SUCCESS && cmdbuf != NULL, what);
   return result == VK_SUCCESS ? cmdbuf : NULL;
}

/* 命令流里已录的指令条数，三条子队列之和：真后端的入口没有调用计数器，录制前后各
 * 取一次这个数，增长即后端把命令录进了命令流。 */
static uint32_t
recorded_instr_count(struct panvk_cmd_buffer *cmdbuf)
{
   uint32_t total = 0;

   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++)
      total += panvk_get_cs_builder(cmdbuf, i)->cur_chunk.pos;

   return total;
}

/* 一条命令流指令若是带等待掩码与信号槽的延迟操作，取出这两项并返回 true。只认
 * 片元流结束片元作业那一段用到的五种：结束片元作业、同步对象的 32 位自增、64 位
 * 自增、32 位置值，以及刷缓存。 */
#define FRAG_ASYNC_CASE(op)                                                    \
   case MALI_CS_OPCODE_##op: {                                                 \
      pan_cast_and_unpack(&instr, CS_##op, I);                                 \
      *wait_mask = I.wait_mask;                                                \
      *signal_slot = I.signal_slot;                                            \
      return true;                                                             \
   }

static bool
frag_async_op(uint64_t instr, unsigned *opcode, uint32_t *wait_mask,
              unsigned *signal_slot)
{
   *opcode = (unsigned)(instr >> 56);
   switch (*opcode) {
   FRAG_ASYNC_CASE(FINISH_FRAGMENT)
   FRAG_ASYNC_CASE(SYNC_ADD32)
   FRAG_ASYNC_CASE(SYNC_ADD64)
   FRAG_ASYNC_CASE(SYNC_SET32)
   FRAG_ASYNC_CASE(FLUSH_CACHE2)
   default:
      return false;
   }
}

#undef FRAG_ASYNC_CASE

/* 结束渲染通道之后，逐条解包片元流当前这一块，核对结束片元作业那一段（驱动
 * issue_fragment_jobs 里的 cs_iter_sb_update）的等待掩码。这一段按下一个迭代槽
 * 分出 PANVK_SB_ITER_COUNT 个分支，每一支依次是：同步等下一个槽的 WAIT（分支
 * 前导）、结束片元作业（信号置下一个槽）、描述符环与片元同步对象的自增（信号置
 * DEFERRED_SYNC 槽）。cs_match 整段在一块里录完，只看当前这一块就够。
 *   1. 片元流里每一条延迟操作的等待掩码都不含它自己的信号槽：信号槽在等待开始
 *      之前就已加一，含它就是等自己（cs_defer 的断言）。
 *   2. 结束片元作业等全部迭代槽去掉下一个槽：当前槽与换槽之前用过的其余迭代
 *      槽都在掩码里。同一支里其后等迭代槽的延迟操作用同一个掩码。
 *   3. 结束片元作业之前最近一条等迭代槽的 WAIT 只等下一个槽：掩码去掉下一个槽
 *      不少等任何作业。
 *   4. 分支数是 PANVK_SB_ITER_COUNT，信号槽恰好是全部迭代槽各一次，每一支至少
 *      有一条等迭代槽的同步对象自增。
 * 迭代槽的掩码取自逻辑设备：假 kmod 返回 8 个记分板槽，与开发板实测的 Mali-G610
 * 相同（rk3588gpu-win/docs/external/mali-g610/board.md），迭代槽是 3～7 号，掩码 0xf8。 */
static void
check_frag_end_waits(struct panvk_device *ldev,
                     struct panvk_cmd_buffer *cmdbuf, const char *name)
{
   const struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_FRAGMENT);
   const uint64_t *instrs = b->cur_chunk.buffer.cpu;
   const uint32_t all_iters = ldev->csf.sb.all_iters_mask;
   /* 最近一条等迭代槽的 WAIT 等的那几个迭代槽，进入下一支时清零 */
   uint32_t iter_wait = 0;
   /* 当前这一支结束片元作业的等待掩码 */
   uint32_t branch_mask = 0;
   uint32_t signalled = 0;
   unsigned branches = 0, iter_syncs = 0;
   unsigned self_waits = 0, branch_mismatch = 0, preamble_mismatch = 0;
   char what[192];

   for (uint32_t i = 0; i < b->cur_chunk.pos; i++) {
      unsigned opcode, signal_slot;
      uint32_t wait_mask;

      if ((unsigned)(instrs[i] >> 56) == MALI_CS_OPCODE_WAIT) {
         pan_cast_and_unpack(&instrs[i], CS_WAIT, w);
         if (w.wait_mask & all_iters)
            iter_wait = w.wait_mask & all_iters;
         continue;
      }

      if (!frag_async_op(instrs[i], &opcode, &wait_mask, &signal_slot))
         continue;

      if (wait_mask & BITFIELD_BIT(signal_slot)) {
         if (self_waits == 0)
            printf("  frag stream instr %u: opcode %u waits 0x%x and signals "
                   "slot %u\n",
                   i, opcode, wait_mask, signal_slot);
         self_waits++;
      }

      if (opcode == MALI_CS_OPCODE_FINISH_FRAGMENT) {
         const uint32_t want = all_iters & ~BITFIELD_BIT(signal_slot);

         if (wait_mask != want || iter_wait != BITFIELD_BIT(signal_slot))
            printf("  frag stream instr %u: FINISH_FRAGMENT waits 0x%x (want "
                   "0x%x), signals slot %u, preceding iter WAIT 0x%x\n",
                   i, wait_mask, want, signal_slot, iter_wait);
         branch_mismatch += wait_mask != want;
         preamble_mismatch += iter_wait != BITFIELD_BIT(signal_slot);
         branches++;
         signalled |= BITFIELD_BIT(signal_slot);
         branch_mask = wait_mask;
         iter_wait = 0;
      } else if (branches > 0 && (wait_mask & all_iters) != 0) {
         if (wait_mask != branch_mask)
            printf("  frag stream instr %u: opcode %u waits 0x%x, its branch "
                   "waits 0x%x\n",
                   i, opcode, wait_mask, branch_mask);
         branch_mismatch += wait_mask != branch_mask;
         iter_syncs++;
      }
   }

   snprintf(what, sizeof(what),
            "%s: 8 scoreboard slots give iteration slots 3..7 (mask 0x%x)",
            name, all_iters);
   CHECK(all_iters == 0xf8, what);
   snprintf(what, sizeof(what),
            "%s: %u FINISH_FRAGMENT branches, signal slots 0x%x", name,
            branches, signalled);
   CHECK(branches == PANVK_SB_ITER_COUNT && signalled == all_iters, what);
   snprintf(what, sizeof(what),
            "%s: no deferred op in the fragment stream waits on its own "
            "signal slot (%u do)",
            name, self_waits);
   CHECK(self_waits == 0, what);
   snprintf(what, sizeof(what),
            "%s: each branch waits on every iteration slot but the next one "
            "(%u mismatch)",
            name, branch_mismatch);
   CHECK(branch_mismatch == 0, what);
   snprintf(what, sizeof(what),
            "%s: each branch first waits on the next slot alone (%u mismatch)",
            name, preamble_mismatch);
   CHECK(preamble_mismatch == 0, what);
   snprintf(what, sizeof(what),
            "%s: %u syncobj ops after FINISH_FRAGMENT wait on iteration slots",
            name, iter_syncs);
   CHECK(branches > 0 && iter_syncs >= branches, what);
}

/* 只建图像、不建视图：解析的源（多采样）与目的（单采样）不需要视图。
 * 尺寸取 64×64，采样数与用途由调用方给出。 */
static VkImage
make_resolve_image(struct panvk_device *ldev, VkFormat format,
                   VkSampleCountFlagBits samples, VkImageUsageFlags usage,
                   const char *what)
{
   const VkImageCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = format,
      .extent = {DRAW_WIDTH, DRAW_HEIGHT, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = samples,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = usage,
   };
   struct panvk_d3d12_image_info info;
   VkImage image = VK_NULL_HANDLE;
   uint64_t address = 0;
   VkResult result;

   result = panvk_d3d12_internal_image_query(ldev, &ci,
                                             PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
                                             &info);
   CHECK(result == VK_SUCCESS, what);
   if (result != VK_SUCCESS)
      return VK_NULL_HANDLE;

   result = panvk_d3d12_internal_image_create(
      ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, draw_mem, 0, &image,
      &address);
   CHECK(result == VK_SUCCESS && image != VK_NULL_HANDLE && address != 0,
         what);
   if (result != VK_SUCCESS)
      return VK_NULL_HANDLE;
   return image;
}

/* ==========================================================================
 * 以下为绑定图形两段与设图形状态的用例（D12-DRAW-DRAW 的 PanVK 一侧）。
 * ========================================================================== */

/* 图形语料没有实测的代码哈希（运行时总会交来 16 字节），传全 0，与
 * d3d12_gfx_shader_compile_test.c 相同。翻译入口的日志走丢弃钩子。 */
static const unsigned char draw_gfx_zero_hash[D3D12_DXIL_SHADER_HASH_BYTES] = { 0 };

/* 最小几何着色器：把输入的三角形原样输出（输出顶点位置取 gl_in[] 的
 * gl_Position，输出拓扑三角形条带、最多 3 个顶点）。SPIR-V 由 Vulkan SDK
 * 1.4.363.0 的 glslangValidator 编出（-V --target-env vulkan1.1），再用
 * spirv-opt --strip-debug 去掉调试名，共 932 字节（233 个字）。GLSL 如下：
 *
 *   #version 450
 *   layout(triangles) in;
 *   layout(triangle_strip, max_vertices = 3) out;
 *   void main()
 *   {
 *      for (int i = 0; i < 3; i++) {
 *         gl_Position = gl_in[i].gl_Position;
 *         EmitVertex();
 *      }
 *      EndPrimitive();
 *   }
 *
 * 与 d3d12_gfx_shader_compile_test.c 里的那一份同源（图形语料里还没有几何
 * 着色器，几何阶段由翻译库一侧补）；本文件单测绑定三段需要一份真码流。 */
static const uint32_t draw_gfx_gs_passthrough_spirv[] = {
   0x07230203u, 0x00010300u, 0x0008000bu, 0x0000002au,
   0x00000000u, 0x00020011u, 0x00000002u, 0x0006000bu,
   0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu,
   0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
   0x0007000fu, 0x00000003u, 0x00000004u, 0x6e69616du,
   0x00000000u, 0x0000001au, 0x0000001fu, 0x00030010u,
   0x00000004u, 0x00000016u, 0x00040010u, 0x00000004u,
   0x00000000u, 0x00000001u, 0x00030010u, 0x00000004u,
   0x0000001du, 0x00040010u, 0x00000004u, 0x0000001au,
   0x00000003u, 0x00030047u, 0x00000018u, 0x00000002u,
   0x00050048u, 0x00000018u, 0x00000000u, 0x0000000bu,
   0x00000000u, 0x00050048u, 0x00000018u, 0x00000001u,
   0x0000000bu, 0x00000001u, 0x00050048u, 0x00000018u,
   0x00000002u, 0x0000000bu, 0x00000003u, 0x00050048u,
   0x00000018u, 0x00000003u, 0x0000000bu, 0x00000004u,
   0x00030047u, 0x0000001bu, 0x00000002u, 0x00050048u,
   0x0000001bu, 0x00000000u, 0x0000000bu, 0x00000000u,
   0x00050048u, 0x0000001bu, 0x00000001u, 0x0000000bu,
   0x00000001u, 0x00050048u, 0x0000001bu, 0x00000002u,
   0x0000000bu, 0x00000003u, 0x00050048u, 0x0000001bu,
   0x00000003u, 0x0000000bu, 0x00000004u, 0x00020013u,
   0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u,
   0x00040015u, 0x00000006u, 0x00000020u, 0x00000001u,
   0x0004002bu, 0x00000006u, 0x00000009u, 0x00000000u,
   0x0004002bu, 0x00000006u, 0x00000010u, 0x00000003u,
   0x00020014u, 0x00000011u, 0x00030016u, 0x00000013u,
   0x00000020u, 0x00040017u, 0x00000014u, 0x00000013u,
   0x00000004u, 0x00040015u, 0x00000015u, 0x00000020u,
   0x00000000u, 0x0004002bu, 0x00000015u, 0x00000016u,
   0x00000001u, 0x0004001cu, 0x00000017u, 0x00000013u,
   0x00000016u, 0x0006001eu, 0x00000018u, 0x00000014u,
   0x00000013u, 0x00000017u, 0x00000017u, 0x00040020u,
   0x00000019u, 0x00000003u, 0x00000018u, 0x0004003bu,
   0x00000019u, 0x0000001au, 0x00000003u, 0x0006001eu,
   0x0000001bu, 0x00000014u, 0x00000013u, 0x00000017u,
   0x00000017u, 0x0004002bu, 0x00000015u, 0x0000001cu,
   0x00000003u, 0x0004001cu, 0x0000001du, 0x0000001bu,
   0x0000001cu, 0x00040020u, 0x0000001eu, 0x00000001u,
   0x0000001du, 0x0004003bu, 0x0000001eu, 0x0000001fu,
   0x00000001u, 0x00040020u, 0x00000021u, 0x00000001u,
   0x00000014u, 0x00040020u, 0x00000024u, 0x00000003u,
   0x00000014u, 0x0004002bu, 0x00000006u, 0x00000027u,
   0x00000001u, 0x00050036u, 0x00000002u, 0x00000004u,
   0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u,
   0x000200f9u, 0x0000000au, 0x000200f8u, 0x0000000au,
   0x000700f5u, 0x00000006u, 0x00000029u, 0x00000009u,
   0x00000005u, 0x00000028u, 0x0000000bu, 0x000500b1u,
   0x00000011u, 0x00000012u, 0x00000029u, 0x00000010u,
   0x000400f6u, 0x0000000cu, 0x0000000bu, 0x00000000u,
   0x000400fau, 0x00000012u, 0x0000000bu, 0x0000000cu,
   0x000200f8u, 0x0000000bu, 0x00060041u, 0x00000021u,
   0x00000022u, 0x0000001fu, 0x00000029u, 0x00000009u,
   0x0004003du, 0x00000014u, 0x00000023u, 0x00000022u,
   0x00050041u, 0x00000024u, 0x00000025u, 0x0000001au,
   0x00000009u, 0x0003003eu, 0x00000025u, 0x00000023u,
   0x000100dau, 0x00050080u, 0x00000006u, 0x00000028u,
   0x00000029u, 0x00000027u, 0x000200f9u, 0x0000000au,
   0x000200f8u, 0x0000000cu, 0x000100dbu, 0x000100fdu,
   0x00010038u,
};

static void
draw_gfx_log_discard(const char *line, void *user)
{
   (void)line;
   (void)user;
}

/* 数格式拒绝行的钩子：user 指向计数，只数带"has no Vulkan counterpart"
 * 的行（深度模板格式按取值只写第一次的核对）。 */
static void
draw_gfx_log_count_format(const char *line, void *user)
{
   if (strstr(line, "has no Vulkan counterpart") != NULL)
      (*(unsigned *)user)++;
}

/* 数设备检查拒绝行的钩子：user 指向计数，只数带"cannot use the internal
 * PanVK device"的行（d3d12_panvk_backend.h 的设备检查按入口只写第一次的
 * 核对）。 */
static void
draw_gfx_log_count_no_device(const char *line, void *user)
{
   if (strstr(line, "cannot use the internal PanVK device") != NULL)
      (*(unsigned *)user)++;
}

static bool
draw_gfx_layouts_built(const struct panvk_d3d12_binding_layouts *layouts)
{
   for (uint32_t i = 0; i < PANVK_D3D12_BINDING_LAYOUT_COUNT; i++) {
      if (layouts->set_layouts[i] == VK_NULL_HANDLE)
         return false;
   }
   return true;
}

/* 从语料译出顶点与可选的片元段，连同给定的外壳与域、几何段码流（可为空），经
 * 图形编译入口一起编出。入口名一律 main（翻译库统一写成 main）。外壳与域的
 * 输出句柄可以为 NULL（不关心这两段的调用方）；编译摘要经 info_out 取回，NULL
 * 表示不关心（失败时零值）。 */
static bool
draw_gfx_compile(struct panvk_device *ldev,
                 const struct panvk_d3d12_binding_layouts *layouts,
                 const struct d3d12_dxil_corpus_entry *vs_entry,
                 const struct d3d12_dxil_corpus_entry *ps_entry,
                 bool point_topology, const struct panvk_d3d12_gfx_state *state,
                 const void *hs_spirv, size_t hs_spirv_size,
                 const void *tes_spirv, size_t tes_spirv_size,
                 const void *gs_spirv, size_t gs_spirv_size,
                 struct panvk_shader **vs_out, struct panvk_shader **hs_out,
                 struct panvk_shader **tes_out, struct panvk_shader **gs_out,
                 struct panvk_shader **ps_out,
                 struct panvk_d3d12_gfx_shader_info *info_out,
                 const char *what)
{
   struct d3d12_dxil_program prog;
   struct d3d12_gfx_shader_key key;
   struct d3d12_shader_dxil_output vs, ps;
   struct panvk_d3d12_gfx_shader_info shader_info = {0};
   struct panvk_shader *hull_out = NULL;
   struct panvk_shader *domain_out = NULL;
   struct panvk_shader *geometry_out = NULL;
   const char *reason;
   VkResult result;

   *vs_out = NULL;
   *ps_out = NULL;
   if (gs_out != NULL)
      *gs_out = NULL;

   d3d12_gfx_shader_key_init(&key, D3D12_GFX_SHADER_VERTEX, point_topology);
   reason = d3d12_dxil_program_read(vs_entry->code, vs_entry->size,
                                    vs_entry->kind, draw_gfx_zero_hash, &prog);
   if (reason != NULL) {
      printf("  FAIL %s: vertex corpus read %s: %s\n", what, vs_entry->name,
             reason);
      failures++;
      return false;
   }
   /* 两个像素输出选项与生产调用相同，从变体键取。 */
   reason = d3d12_shader_dxil_translate_gfx(&prog, NULL,
                                            key.dual_source_blending,
                                            key.sample_count, &vs);
   if (reason != NULL || vs.spirv == NULL) {
      printf("  FAIL %s: vertex translate %s: %s\n", what, vs_entry->name,
             reason != NULL ? reason : "(no SPIR-V)");
      d3d12_shader_dxil_output_free(&vs);
      failures++;
      return false;
   }

   memset(&ps, 0, sizeof(ps));
   if (ps_entry != NULL) {
      d3d12_gfx_shader_key_init(&key, D3D12_GFX_SHADER_PIXEL, point_topology);
      reason = d3d12_dxil_program_read(ps_entry->code, ps_entry->size,
                                       ps_entry->kind, draw_gfx_zero_hash,
                                       &prog);
      if (reason != NULL) {
         printf("  FAIL %s: fragment corpus read %s: %s\n", what,
                ps_entry->name, reason);
         d3d12_shader_dxil_output_free(&vs);
         failures++;
         return false;
      }
      reason = d3d12_shader_dxil_translate_gfx(&prog, NULL,
                                               key.dual_source_blending,
                                               key.sample_count, &ps);
      if (reason != NULL || ps.spirv == NULL) {
         printf("  FAIL %s: fragment translate %s: %s\n", what, ps_entry->name,
                reason != NULL ? reason : "(no SPIR-V)");
         d3d12_shader_dxil_output_free(&vs);
         d3d12_shader_dxil_output_free(&ps);
         failures++;
         return false;
      }
   }

   result = panvk_d3d12_internal_gfx_shader_compile(ldev, vs.spirv,
      vs.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0, NULL, NULL,
      0, NULL, hs_spirv, hs_spirv_size,
      hs_spirv != NULL ? D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT : NULL, tes_spirv,
      tes_spirv_size,
      tes_spirv != NULL ? D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT : NULL, gs_spirv,
      gs_spirv_size,
      gs_spirv != NULL ? D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT : NULL, ps.spirv,
      ps.spirv_size,
      ps_entry != NULL ? D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT : NULL, layouts,
      0, state, NULL, 0, NULL, 0, NULL, false, vs_out, NULL, NULL, &hull_out,
      &domain_out, &geometry_out, ps_out, &shader_info);

   d3d12_shader_dxil_output_free(&vs);
   d3d12_shader_dxil_output_free(&ps);

   if (hs_out != NULL)
      *hs_out = hull_out;
   if (tes_out != NULL)
      *tes_out = domain_out;
   if (gs_out != NULL)
      *gs_out = geometry_out;
   if (info_out != NULL)
      *info_out = shader_info;

   CHECK(result == VK_SUCCESS && *vs_out != NULL &&
         (gs_out == NULL || gs_spirv == NULL || *gs_out != NULL) &&
         (ps_entry == NULL || *ps_out != NULL), what);
   return result == VK_SUCCESS && *vs_out != NULL;
}

/* 十二项动态状态：按 panvk_d3d12.h 的说明逐项写出，作为期望；两侧共用的清单
 * PANVK_D3D12_GFX_DYNAMIC_STATES 在 d3d12_draw_panvk_cases 开头与它逐项比对。 */
static const VkDynamicState draw_gfx_dynamic_states_shared[] = {
   PANVK_D3D12_GFX_DYNAMIC_STATES
};
static const VkDynamicState draw_gfx_dynamic_states_twelve[12] = {
   VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT,
   VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,
   VK_DYNAMIC_STATE_BLEND_CONSTANTS,
   VK_DYNAMIC_STATE_STENCIL_REFERENCE,
   VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
   VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
   VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE,
   VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
   VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
   VK_DYNAMIC_STATE_PATCH_CONTROL_POINTS_EXT,
   VK_DYNAMIC_STATE_DEPTH_BIAS,
   VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
};

/* 缺一项：十一项，少 STENCIL_WRITE_MASK。 */
static const VkDynamicState draw_gfx_dynamic_states_missing[11] = {
   VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT,
   VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,
   VK_DYNAMIC_STATE_BLEND_CONSTANTS,
   VK_DYNAMIC_STATE_STENCIL_REFERENCE,
   VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
   VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
   VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE,
   VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
   VK_DYNAMIC_STATE_PATCH_CONTROL_POINTS_EXT,
   VK_DYNAMIC_STATE_DEPTH_BIAS,
   VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
};

/* 仍是十二项但混进表外一项：DEPTH_WRITE_ENABLE 换成 DEPTH_TEST_ENABLE，十二项
 * 集不齐。 */
static const VkDynamicState draw_gfx_dynamic_states_extra[12] = {
   VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT,
   VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,
   VK_DYNAMIC_STATE_BLEND_CONSTANTS,
   VK_DYNAMIC_STATE_STENCIL_REFERENCE,
   VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
   VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
   VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE,
   VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
   VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
   VK_DYNAMIC_STATE_PATCH_CONTROL_POINTS_EXT,
   VK_DYNAMIC_STATE_DEPTH_BIAS,
   VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
};

/* 个数 12 配空的动态状态数组：列不出十二项中的任何一项，核对处拦下（逐项
 * 核对要读数组，空数组会解引用空指针）。 */
static const VkPipelineDynamicStateCreateInfo draw_gfx_dyn_null_array = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
   .dynamicStateCount = 12,
   .pDynamicStates = NULL,
};

/* 两个CreateInfo 的公共件放静态区（结构较大）：模块指针为空，填状态只读
 * pStages 的 stage 一位。取值取 D3D12 的缺省与开发板实测
 * 的内部图形管线参数（只有顶点、点拓扑、NumRenderTargets=0、SampleMask=0、
 * SampleDesc=1/0；三种状态描述的取值没有实测）。 */
static const VkPipelineShaderStageCreateInfo draw_gfx_stage_vs = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
   .stage = VK_SHADER_STAGE_VERTEX_BIT,
   .pName = "main",
};
static const VkPipelineShaderStageCreateInfo draw_gfx_stages_vs_fs[2] = {
   {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .stage = VK_SHADER_STAGE_VERTEX_BIT,
      .pName = "main",
   },
   {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
      .pName = "main",
   },
};
static const VkPipelineShaderStageCreateInfo draw_gfx_stages_fs_only[1] = {
   {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
      .pName = "main",
   },
};
static const VkPipelineVertexInputStateCreateInfo draw_gfx_vi_empty = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
};

/* 两属性的顶点输入（改写属性格式的用例用）：一个绑定步长 20、位置号 0 是
 * R32G32B32_SFLOAT（偏移 0）、位置号 1 是 R32G32_SFLOAT（偏移 12），取值与
 * 管线状态转接用例的 table_info_vertex_pixel 相同。 */
static const VkVertexInputBindingDescription draw_gfx_vaf_binding = {
   .binding = 0,
   .stride = 20,
   .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
};
static const VkVertexInputAttributeDescription draw_gfx_vaf_attrs[2] = {
   {.location = 0, .binding = 0, .format = VK_FORMAT_R32G32B32_SFLOAT,
    .offset = 0},
   {.location = 1, .binding = 0, .format = VK_FORMAT_R32G32_SFLOAT,
    .offset = 12},
};
static const VkPipelineVertexInputStateCreateInfo draw_gfx_vaf_vi = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
   .vertexBindingDescriptionCount = 1,
   .pVertexBindingDescriptions = &draw_gfx_vaf_binding,
   .vertexAttributeDescriptionCount = 2,
   .pVertexAttributeDescriptions = draw_gfx_vaf_attrs,
};
static const VkPipelineInputAssemblyStateCreateInfo draw_gfx_ia_point = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
   .topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
};
static const VkPipelineInputAssemblyStateCreateInfo draw_gfx_ia_triangle = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
   .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
};
static const VkPipelineViewportStateCreateInfo draw_gfx_vp_none = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
};
static const VkPipelineRasterizationStateCreateInfo draw_gfx_rs_internal = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
   .polygonMode = VK_POLYGON_MODE_FILL,
   .cullMode = VK_CULL_MODE_NONE,
   .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
   .lineWidth = 1.0f,
};
static const VkPipelineRasterizationStateCreateInfo draw_gfx_rs_cull_back = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
   .polygonMode = VK_POLYGON_MODE_FILL,
   .cullMode = VK_CULL_MODE_BACK_BIT,
   .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
   .lineWidth = 1.0f,
};
static const uint32_t draw_gfx_sample_mask_zero = 0;
static const VkPipelineMultisampleStateCreateInfo draw_gfx_ms_internal = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
   .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
   .pSampleMask = &draw_gfx_sample_mask_zero,
};
static const VkPipelineMultisampleStateCreateInfo draw_gfx_ms_plain = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
   .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
};
static const VkPipelineDepthStencilStateCreateInfo draw_gfx_ds_off = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
   .depthTestEnable = VK_FALSE,
   .depthWriteEnable = VK_FALSE,
   .depthCompareOp = VK_COMPARE_OP_LESS,
};
static const VkPipelineDepthStencilStateCreateInfo draw_gfx_ds_on = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
   .depthTestEnable = VK_TRUE,
   .depthWriteEnable = VK_TRUE,
   .depthCompareOp = VK_COMPARE_OP_LESS,
};
static const VkPipelineColorBlendAttachmentState draw_gfx_cb_att = {
   .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
   .dstColorBlendFactor = VK_BLEND_FACTOR_ZERO,
   .colorBlendOp = VK_BLEND_OP_ADD,
   .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
   .dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO,
   .alphaBlendOp = VK_BLEND_OP_ADD,
   .colorWriteMask = 0xfu,
};
static const VkPipelineColorBlendStateCreateInfo draw_gfx_cb_no_att = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
   .attachmentCount = 0,
   .blendConstants = {0.0f, 0.0f, 0.0f, 0.0f},
};
static const VkPipelineColorBlendStateCreateInfo draw_gfx_cb_one_att = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
   .attachmentCount = 1,
   .pAttachments = &draw_gfx_cb_att,
   .blendConstants = {0.0f, 0.0f, 0.0f, 0.0f},
};
static const VkFormat draw_gfx_rt_format = VK_FORMAT_R8G8B8A8_UNORM;
static const VkPipelineRenderingCreateInfo draw_gfx_rendering_no_att = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
};
static const VkPipelineRenderingCreateInfo draw_gfx_rendering_color = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
   .colorAttachmentCount = 1,
   .pColorAttachmentFormats = &draw_gfx_rt_format,
   /* 深度测试开的管线要带深度附件格式：运行时填状态对没有深度附件格式的
    * 管线把深度测试按关处理（动态渲染下未用附件的语义）。前端把管线状态
    * 的 DSV 格式按平面拆进这里，深度测试开的用例照这个口径带 D32_FLOAT。 */
   .depthAttachmentFormat = VK_FORMAT_D32_SFLOAT,
};
static const VkPipelineDynamicStateCreateInfo draw_gfx_dyn_twelve = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
   .dynamicStateCount = 12,
   .pDynamicStates = draw_gfx_dynamic_states_twelve,
};
static const VkPipelineDynamicStateCreateInfo draw_gfx_dyn_missing = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
   .dynamicStateCount = 11,
   .pDynamicStates = draw_gfx_dynamic_states_missing,
};
static const VkPipelineDynamicStateCreateInfo draw_gfx_dyn_extra = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
   .dynamicStateCount = 12,
   .pDynamicStates = draw_gfx_dynamic_states_extra,
};
static const VkGraphicsPipelineCreateInfo draw_gfx_info_internal = {
   .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
   .pNext = &draw_gfx_rendering_no_att,
   .stageCount = 1,
   .pStages = &draw_gfx_stage_vs,
   .pVertexInputState = &draw_gfx_vi_empty,
   .pInputAssemblyState = &draw_gfx_ia_point,
   .pViewportState = &draw_gfx_vp_none,
   .pRasterizationState = &draw_gfx_rs_internal,
   .pMultisampleState = &draw_gfx_ms_internal,
   .pDepthStencilState = &draw_gfx_ds_off,
   .pColorBlendState = &draw_gfx_cb_no_att,
   .pDynamicState = &draw_gfx_dyn_twelve,
   .layout = VK_NULL_HANDLE,
   .renderPass = VK_NULL_HANDLE,
};
static const VkGraphicsPipelineCreateInfo draw_gfx_info_color = {
   .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
   .pNext = &draw_gfx_rendering_color,
   .stageCount = 2,
   .pStages = draw_gfx_stages_vs_fs,
   .pVertexInputState = &draw_gfx_vi_empty,
   .pInputAssemblyState = &draw_gfx_ia_triangle,
   .pViewportState = &draw_gfx_vp_none,
   .pRasterizationState = &draw_gfx_rs_cull_back,
   .pMultisampleState = &draw_gfx_ms_plain,
   .pDepthStencilState = &draw_gfx_ds_on,
   .pColorBlendState = &draw_gfx_cb_one_att,
   .pDynamicState = &draw_gfx_dyn_twelve,
   .layout = VK_NULL_HANDLE,
   .renderPass = VK_NULL_HANDLE,
};

/* 细分管线的阶段与状态描述：顶点、外壳、域、片元四段（外壳与域成对），细分
 * 状态带 4 个补丁控制点（补丁控制点数是动态状态，这个静态值不被读取；规则
 * 要求大于 0，取外壳声明的输入控制点数），输入装配是补丁列表。其余描述与
 * draw_gfx_info_color 相同（一个 R8G8B8A8_UNORM 渲染目标、三角形几何在域段
 * 之后由细分输出）。 */
static const VkPipelineShaderStageCreateInfo draw_gfx_stages_tess[4] = {
   {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .stage = VK_SHADER_STAGE_VERTEX_BIT,
      .pName = "main",
   },
   {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .stage = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
      .pName = "main",
   },
   {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .stage = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
      .pName = "main",
   },
   {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
      .pName = "main",
   },
};
static const VkPipelineInputAssemblyStateCreateInfo draw_gfx_ia_patch = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
   .topology = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST,
};
static const VkPipelineTessellationStateCreateInfo draw_gfx_tess_state4 = {
   .sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO,
   .patchControlPoints = 4,
};
static const VkGraphicsPipelineCreateInfo draw_gfx_info_tess = {
   .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
   .pNext = &draw_gfx_rendering_color,
   .stageCount = 4,
   .pStages = draw_gfx_stages_tess,
   .pVertexInputState = &draw_gfx_vi_empty,
   .pInputAssemblyState = &draw_gfx_ia_patch,
   .pTessellationState = &draw_gfx_tess_state4,
   .pViewportState = &draw_gfx_vp_none,
   .pRasterizationState = &draw_gfx_rs_cull_back,
   .pMultisampleState = &draw_gfx_ms_plain,
   .pDepthStencilState = &draw_gfx_ds_on,
   .pColorBlendState = &draw_gfx_cb_one_att,
   .pDynamicState = &draw_gfx_dyn_twelve,
   .layout = VK_NULL_HANDLE,
   .renderPass = VK_NULL_HANDLE,
};

/* 设一次状态并读回核对。 */
static void
draw_gfx_set_and_read(struct panvk_device *ldev, void *cmdbuf,
                      const VkGraphicsPipelineCreateInfo *info,
                      VkCullModeFlags cull, VkPolygonMode fill,
                      VkFrontFace front, bool depth_test, bool depth_write,
                      const char *what)
{
   struct panvk_d3d12_gfx_state_info got;

   CHECK(panvk_d3d12_internal_cmd_set_gfx_state(ldev, cmdbuf, info) ==
            VK_SUCCESS,
         what);
   CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, cmdbuf, &got),
         "the gfx state reads back");
   CHECK(got.cull_mode == cull && got.fill_mode == fill &&
            got.front_face == front,
         "cull mode, fill mode and front face read back");
   CHECK(got.depth_test_enable == depth_test,
         "the depth test enable reads back");
   CHECK(got.depth_write_enable == depth_write,
         "the depth write enable reads back (dynamic, set by the draw path)");
   CHECK(got.color_blend_enable_0 == false,
         "attachment 0 blend enable reads back false");
   CHECK(got.rasterization_samples == VK_SAMPLE_COUNT_1_BIT,
         "one rasterization sample reads back");
}

/* ==========================================================================
 * 以下为管线状态的转接用例（D12-DRAW-DRAW 的后端表，场景 8 与 9）。两种
 * 图形管线状态摘要的取值取第一段 d3d12_pipeline_gfx_test.c 的两组参数：三种
 * 状态描述都取 D3D12 的缺省（实心填充、背面剔除、正面顺时针、深度测试与
 * 写入开、模板关、混合关、写掩码全开、线光栅化缺省、深度裁剪开），镜像
 * 结构的取值与它断言的相同。
 * ========================================================================== */

/* 三种状态描述的缺省值（CD3DX12_*_DESC(D3D12_DEFAULT) 翻出的镜像结构）。 */
static void
table_fill_default_states(struct d3d12_pipeline_gfx_info *info)
{
   memset(info, 0, sizeof(*info));

   info->blend.logic_op_enable = false;
   info->blend.logic_op = D3D12_VK_LOGIC_OP_NO_OP;
   info->blend.attachment_count = D3D12_BLEND_VK_ATTACHMENT_COUNT;
   for (uint32_t i = 0; i < D3D12_BLEND_VK_ATTACHMENT_COUNT; i++) {
      info->blend.attachments[i] = (struct d3d12_vk_blend_attachment){
         .blend_enable = false,
         .src_color_blend_factor = D3D12_VK_BLEND_FACTOR_ONE,
         .dst_color_blend_factor = D3D12_VK_BLEND_FACTOR_ZERO,
         .color_blend_op = D3D12_VK_BLEND_OP_ADD,
         .src_alpha_blend_factor = D3D12_VK_BLEND_FACTOR_ONE,
         .dst_alpha_blend_factor = D3D12_VK_BLEND_FACTOR_ZERO,
         .alpha_blend_op = D3D12_VK_BLEND_OP_ADD,
         .color_write_mask = D3D12_VK_COLOR_COMPONENT_ALL_BITS,
      };
   }
   info->blend.alpha_to_coverage_enable = false;

   info->raster = (struct d3d12_vk_raster_state){
      .polygon_mode = D3D12_VK_POLYGON_MODE_FILL,
      .cull_mode = D3D12_VK_CULL_MODE_BACK_BIT,
      .front_face = D3D12_VK_FRONT_FACE_CLOCKWISE,
      .depth_clamp_enable = true,
      .depth_clip_enable = true,
      .depth_clip_state = true,
      .rasterizer_discard_enable = false,
      .depth_bias_enable = false,
      .depth_bias_constant_factor = 0.0f,
      .depth_bias_clamp = 0.0f,
      .depth_bias_slope_factor = 0.0f,
      .line_width = 1.0f,
      .line_rasterization_mode = D3D12_VK_LINE_RASTERIZATION_MODE_DEFAULT,
      .line_rasterization_state = false,
      .conservative_rasterization_mode =
         D3D12_VK_CONSERVATIVE_RASTERIZATION_MODE_NONE,
      .forced_sample_count = 0,
      .scissor_enable = false,
   };

   /* DepthEnable=1、DepthWriteMask=ALL、DepthFunc=LESS（2）；模板关的两面
    * 用 KEEP 运算与 ALWAYS 比较表达"不写模板"，读写掩码保留 0xff。 */
   info->depth_stencil = (struct d3d12_vk_depth_stencil_state){
      .depth_test_enable = true,
      .depth_write_enable = true,
      .depth_compare_op = D3D12_VK_COMPARE_OP_LESS,
      .depth_bounds_test_enable = false,
      .min_depth_bounds = 0.0f,
      .max_depth_bounds = 1.0f,
      .stencil_test_enable = false,
      .front = {.fail_op = D3D12_VK_STENCIL_OP_KEEP,
                .pass_op = D3D12_VK_STENCIL_OP_KEEP,
                .depth_fail_op = D3D12_VK_STENCIL_OP_KEEP,
                .compare_op = D3D12_VK_COMPARE_OP_ALWAYS,
                .compare_mask = 0xffu,
                .write_mask = 0xffu},
      .back = {.fail_op = D3D12_VK_STENCIL_OP_KEEP,
               .pass_op = D3D12_VK_STENCIL_OP_KEEP,
               .depth_fail_op = D3D12_VK_STENCIL_OP_KEEP,
               .compare_op = D3D12_VK_COMPARE_OP_ALWAYS,
               .compare_mask = 0xffu,
               .write_mask = 0xffu},
      .stencil_reference_dynamic = false,
   };

   info->sample_count = 1;
   info->sample_quality = 0;
   info->sample_mask = 0;
   info->rasterization_samples = 1;
   info->ib_strip_cut_value = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   info->flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   info->node_mask = 1;
   info->push_constant_dwords = 0;
}

/* 第一组：开发板实测的运行时内部图形管线——只有顶点、点拓扑、没有渲染
 * 目标（d3d12_pipeline_gfx_test.c 的 case_internal_pipeline 断言的取值）。 */
static void
table_info_internal(struct d3d12_pipeline_gfx_info *info)
{
   table_fill_default_states(info);
   info->has_pixel = false;
   info->point_topology = true;
   info->topology_type = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT;
   info->dsv_format = DXGI_FORMAT_UNKNOWN;
   info->render_target_count = 0;
}

/* 第二组：顶点加像素——三角形、一个 R8G8B8A8_UNORM 渲染目标、一个绑定
 * 步长 20、两个属性（R32G32B32 在偏移 0、R32G32 在偏移 12；位置号取寄存器
 * 号 0 与 1；d3d12_pipeline_gfx_test.c 的 case_vertex_pixel 断言的取值）。 */
static void
table_info_vertex_pixel(struct d3d12_pipeline_gfx_info *info)
{
   table_fill_default_states(info);
   info->has_pixel = true;
   info->point_topology = false;
   info->topology_type = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   info->dsv_format = DXGI_FORMAT_UNKNOWN;
   info->render_target_count = 1;
   info->render_target_formats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   info->vertex_input.binding_count = 1;
   info->vertex_input.bindings[0] =
      (VkVertexInputBindingDescription){.binding = 0,
                                        .stride = 20,
                                        .inputRate = VK_VERTEX_INPUT_RATE_VERTEX};
   info->vertex_input.attribute_count = 2;
   info->vertex_input.attributes[0] = (VkVertexInputAttributeDescription){
      .location = 0, .binding = 0, .format = VK_FORMAT_R32G32B32_SFLOAT,
      .offset = 0};
   info->vertex_input.attributes[1] = (VkVertexInputAttributeDescription){
      .location = 1, .binding = 0, .format = VK_FORMAT_R32G32_SFLOAT,
      .offset = 12};
   info->vertex_input.divisor_count = 0;
   info->vertex_input.zero_filled_inputs = 0;
}

/* 解析的 PanVK 一侧（D12-RT-RSLV）：4 采样的 R8G8B8A8_UNORM 解析到单采样
 * 图像，四种方式各录一次、整数格式取 MIN 录一次；十一种不合法参数各拒一次。
 * 拒绝发生在录命令之前，同一张命令缓冲随后仍然结束。 */
static void
resolve_image_cases(struct panvk_device *ldev)
{
   printf("  -- D12-RT-RSLV resolve image (PanVK side) --\n");

   VkImage ms = make_resolve_image(
      ldev, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_4_BIT,
      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
         VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
      "multisampled color image created for the resolve cases");
   VkImage ss = make_resolve_image(
      ldev, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT,
      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      "single-sampled color image created for the resolve cases");
   VkImage ms_uint = make_resolve_image(
      ldev, VK_FORMAT_R32_UINT, VK_SAMPLE_COUNT_4_BIT,
      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
         VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
      "multisampled uint image created for the resolve cases");
   VkImage ss_uint = make_resolve_image(
      ldev, VK_FORMAT_R32_UINT, VK_SAMPLE_COUNT_1_BIT,
      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      "single-sampled uint image created for the resolve cases");

   void *pool = NULL;
   VkResult result = panvk_d3d12_internal_cmd_pool_create(ldev, &pool);
   CHECK(result == VK_SUCCESS && pool != NULL,
         "command pool created for the resolve cases");
   void *cmdbuf =
      acquire_cmdbuf(ldev, pool, "command buffer acquired for the resolve cases");

   VkImageResolve2 region = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_RESOLVE_2,
      .srcSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                         .mipLevel = 0,
                         .baseArrayLayer = 0,
                         .layerCount = 1},
      .dstSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                         .mipLevel = 0,
                         .baseArrayLayer = 0,
                         .layerCount = 1},
      .extent = {DRAW_WIDTH, DRAW_HEIGHT, 1},
   };
   const VkResolveImageInfo2 base_info = {
      .sType = VK_STRUCTURE_TYPE_RESOLVE_IMAGE_INFO_2,
      .srcImage = ms,
      .srcImageLayout = VK_IMAGE_LAYOUT_GENERAL,
      .dstImage = ss,
      .dstImageLayout = VK_IMAGE_LAYOUT_GENERAL,
      .regionCount = 1,
      .pRegions = &region,
   };
   /* 方式结构：各用例改字段后挂到 info.pNext 上，没有方式结构时置 NULL。 */
   VkResolveImageModeInfoKHR mode = {
      .sType = VK_STRUCTURE_TYPE_RESOLVE_IMAGE_MODE_INFO_KHR,
      .flags = 0,
      .resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT,
      .stencilResolveMode = VK_RESOLVE_MODE_NONE,
   };
   VkResolveImageInfo2 info = base_info;

   CHECK(panvk_d3d12_internal_cmd_resolve_image(ldev, cmdbuf, &info) ==
            VK_SUCCESS,
         "case 1: resolve without a mode struct recorded");

   info.pNext = &mode;
   CHECK(panvk_d3d12_internal_cmd_resolve_image(ldev, cmdbuf, &info) ==
            VK_SUCCESS,
         "case 2: resolve with AVERAGE recorded");

   mode.resolveMode = VK_RESOLVE_MODE_MIN_BIT;
   CHECK(panvk_d3d12_internal_cmd_resolve_image(ldev, cmdbuf, &info) ==
            VK_SUCCESS,
         "case 3: resolve with MIN recorded");

   mode.resolveMode = VK_RESOLVE_MODE_MAX_BIT;
   CHECK(panvk_d3d12_internal_cmd_resolve_image(ldev, cmdbuf, &info) ==
            VK_SUCCESS,
         "case 4: resolve with MAX recorded");

   mode.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
   mode.flags = VK_RESOLVE_IMAGE_SKIP_TRANSFER_FUNCTION_BIT_KHR;
   CHECK(panvk_d3d12_internal_cmd_resolve_image(ldev, cmdbuf, &info) ==
            VK_SUCCESS,
         "case 5: resolve with SAMPLE_ZERO and a skipped transfer function "
         "recorded");

   info.srcImage = ms_uint;
   info.dstImage = ss_uint;
   mode.resolveMode = VK_RESOLVE_MODE_MIN_BIT;
   mode.flags = 0;
   CHECK(panvk_d3d12_internal_cmd_resolve_image(ldev, cmdbuf, &info) ==
            VK_SUCCESS,
         "case 6: resolve of an integer format with MIN recorded");

   info = base_info;
   CHECK(panvk_d3d12_internal_cmd_resolve_image(ldev, cmdbuf, NULL) ==
            VK_ERROR_INITIALIZATION_FAILED,
         "case 7: resolve rejects a null info");

   info.dstImage = VK_NULL_HANDLE;
   CHECK(panvk_d3d12_internal_cmd_resolve_image(ldev, cmdbuf, &info) ==
            VK_ERROR_INITIALIZATION_FAILED,
         "case 8: resolve rejects a null destination image");
   info = base_info;

   info.srcImageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
   CHECK(panvk_d3d12_internal_cmd_resolve_image(ldev, cmdbuf, &info) ==
            VK_ERROR_INITIALIZATION_FAILED,
         "case 9: resolve rejects the undefined layout");
   info = base_info;

   info.regionCount = 0;
   CHECK(panvk_d3d12_internal_cmd_resolve_image(ldev, cmdbuf, &info) ==
            VK_ERROR_INITIALIZATION_FAILED,
         "case 10: resolve rejects a zero region count");
   info = base_info;

   region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
   CHECK(panvk_d3d12_internal_cmd_resolve_image(ldev, cmdbuf, &info) ==
            VK_ERROR_INITIALIZATION_FAILED,
         "case 11: resolve rejects a destination aspect other than the "
         "source aspect");
   region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;

   region.srcSubresource.layerCount = 0;
   CHECK(panvk_d3d12_internal_cmd_resolve_image(ldev, cmdbuf, &info) ==
            VK_ERROR_INITIALIZATION_FAILED,
         "case 12: resolve rejects a zero source layer count");
   region.srcSubresource.layerCount = 1;

   info.srcImage = ss;
   CHECK(panvk_d3d12_internal_cmd_resolve_image(ldev, cmdbuf, &info) ==
            VK_ERROR_INITIALIZATION_FAILED,
         "case 13: resolve rejects a single-sampled source image");
   info = base_info;

   info.dstImage = ms;
   CHECK(panvk_d3d12_internal_cmd_resolve_image(ldev, cmdbuf, &info) ==
            VK_ERROR_INITIALIZATION_FAILED,
         "case 14: resolve rejects a multisampled destination image");
   info = base_info;

   mode.resolveMode = 0x10; /* VK_RESOLVE_MODE_EXTERNAL_FORMAT_DOWNSAMPLE */
   info.pNext = &mode;
   CHECK(panvk_d3d12_internal_cmd_resolve_image(ldev, cmdbuf, &info) ==
            VK_ERROR_INITIALIZATION_FAILED,
         "case 15: resolve rejects an unknown resolve mode");
   info = base_info;

   mode.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
   mode.flags = VK_RESOLVE_IMAGE_ENABLE_TRANSFER_FUNCTION_BIT_KHR;
   info.pNext = &mode;
   CHECK(panvk_d3d12_internal_cmd_resolve_image(ldev, cmdbuf, &info) ==
            VK_ERROR_INITIALIZATION_FAILED,
         "case 16: resolve rejects an enabled transfer function flag");
   info = base_info;

   mode.flags = 0;
   info.srcImage = ms_uint;
   info.dstImage = ss_uint;
   info.pNext = &mode;
   CHECK(panvk_d3d12_internal_cmd_resolve_image(ldev, cmdbuf, &info) ==
            VK_ERROR_INITIALIZATION_FAILED,
         "case 17: resolve rejects averaging an integer format");
   info = base_info;

   CHECK(panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf) == VK_SUCCESS,
         "case 18: command buffer ends after the resolve cases");

   if (pool != NULL)
      panvk_d3d12_internal_cmd_pool_destroy(ldev, pool);
   if (ms != VK_NULL_HANDLE)
      panvk_d3d12_internal_image_destroy(ldev, ms);
   if (ss != VK_NULL_HANDLE)
      panvk_d3d12_internal_image_destroy(ldev, ss);
   if (ms_uint != VK_NULL_HANDLE)
      panvk_d3d12_internal_image_destroy(ldev, ms_uint);
   if (ss_uint != VK_NULL_HANDLE)
      panvk_d3d12_internal_image_destroy(ldev, ss_uint);
}

/* 解析经后端表（D12-RT-RSLV 的转接）。真的后端表把前端结构换成
 * VkResolveImageInfo2 挂 VkResolveImageModeInfoKHR 录一次成功，设备与内部逻辑
 * 设备缺席各拒绝一次，区域为空由换算处拒绝，源层数 0 由 PanVK 一侧拒绝；命令
 * 缓冲随后仍然结束。假的后端表逐字段核对两个图像、区域的 11 个字段、两种方式
 * 与转换位原样到达，注入失败与空区域各记一条。 */
static void
resolve_backend_cases(struct panvk_device *ldev)
{
   /* 真的后端表：设备对象只填内部逻辑设备，命令缓冲经后端表的建池与取用取。 */
   {
      extern const struct d3d12_device_backend d3d12_device_backend_panvk;
      const struct d3d12_device_backend *backend =
         &d3d12_device_backend_panvk;
      struct d3d12_draw_image_resolve r = {
         .src_aspects = D3D12_IMAGE_ASPECT_COLOR,
         .src_mip_level = 0,
         .src_base_array_layer = 0,
         .src_layer_count = 1,
         .src_offset = {0, 0, 0},
         .dst_aspects = D3D12_IMAGE_ASPECT_COLOR,
         .dst_mip_level = 0,
         .dst_base_array_layer = 0,
         .dst_layer_count = 1,
         .dst_offset = {0, 0, 0},
         .extent = {DRAW_WIDTH, DRAW_HEIGHT, 1},
         .mode = D3D12_DRAW_RESOLVE_MODE_AVERAGE,
         .stencil_mode = D3D12_DRAW_RESOLVE_MODE_NONE,
         .flags = 0,
      };
      VkImage ms = make_resolve_image(
         ldev, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_4_BIT,
         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
         "multisampled color image created for the resolve backend cases");
      VkImage ss = make_resolve_image(
         ldev, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT,
         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
         "single-sampled color image created for the resolve backend cases");
      struct d3d12_device table_dev = { 0 };
      struct d3d12_device table_no_logical = { 0 };
      void *table_pool = NULL;
      void *table_cmdbuf = NULL;
      HRESULT hr;

      printf("  -- D12-RT-RSLV backend table (panvk) --\n");

      hr = backend->cmd->cmd_resolve_image(NULL, NULL, NULL, NULL, &r);
      CHECK(hr == E_FAIL,
            "backend cmd_resolve_image rejects a NULL device");
      hr = backend->cmd->cmd_resolve_image(&table_no_logical, NULL, NULL, NULL, &r);
      CHECK(hr == E_FAIL,
            "backend cmd_resolve_image rejects a device without a logical "
            "device");

      table_dev.logical_device = ldev;
      hr = backend->cmd->cmd_pool_create(&table_dev, &table_pool);
      CHECK(hr == S_OK && table_pool != NULL,
            "backend cmd_pool_create built a pool for the resolve cases");
      if (hr == S_OK && table_pool != NULL) {
         hr = backend->cmd->cmdbuf_acquire(&table_dev, table_pool, NULL,
                                      &table_cmdbuf);
         CHECK(hr == S_OK && table_cmdbuf != NULL,
               "backend cmdbuf_acquire handed out a command buffer for the "
               "resolve cases");
      }
      if (table_cmdbuf != NULL && ms != VK_NULL_HANDLE &&
          ss != VK_NULL_HANDLE) {
         hr = backend->cmd->cmd_resolve_image(&table_dev, table_cmdbuf,
                                         (void *)ms, (void *)ss, NULL);
         CHECK(hr == E_INVALIDARG,
               "backend cmd_resolve_image rejects a NULL region");
         hr = backend->cmd->cmd_resolve_image(&table_dev, table_cmdbuf,
                                         (void *)ms, (void *)ss, &r);
         CHECK(hr == S_OK, "backend cmd_resolve_image recorded the resolve");
         r.mode = D3D12_DRAW_RESOLVE_MODE_MAX;
         hr = backend->cmd->cmd_resolve_image(&table_dev, table_cmdbuf,
                                         (void *)ms, (void *)ss, &r);
         CHECK(hr == S_OK,
               "backend cmd_resolve_image recorded the resolve with MAX");
         r.src_layer_count = 0;
         hr = backend->cmd->cmd_resolve_image(&table_dev, table_cmdbuf,
                                         (void *)ms, (void *)ss, &r);
         CHECK(hr == E_FAIL,
               "backend cmd_resolve_image rejects a zero source layer count "
               "on the PanVK side");

         hr = backend->cmd->cmdbuf_end(&table_dev, table_cmdbuf);
         CHECK(hr == S_OK,
               "backend cmdbuf_end ended the recording after the resolve "
               "cases");
      }
      if (table_pool != NULL)
         backend->cmd->cmd_pool_destroy(&table_dev, table_pool);
      if (ms != VK_NULL_HANDLE)
         panvk_d3d12_internal_image_destroy(ldev, ms);
      if (ss != VK_NULL_HANDLE)
         panvk_d3d12_internal_image_destroy(ldev, ss);
   }

   /* 假的后端表：参数逐字段核对。假后端不读设备，设备对象取零值即可。 */
   {
      const struct d3d12_device_backend *backend = d3d12_fake_backend_table();
      const struct d3d12_draw_image_resolve r = {
         .src_aspects = D3D12_IMAGE_ASPECT_DEPTH,
         .src_mip_level = 1,
         .src_base_array_layer = 2,
         .src_layer_count = 1,
         .src_offset = {4, 5, 0},
         .dst_aspects = D3D12_IMAGE_ASPECT_DEPTH,
         .dst_mip_level = 0,
         .dst_base_array_layer = 3,
         .dst_layer_count = 1,
         .dst_offset = {6, 7, 0},
         .extent = {16, 8, 1},
         .mode = D3D12_DRAW_RESOLVE_MODE_MIN,
         .stencil_mode = D3D12_DRAW_RESOLVE_MODE_NONE,
         .flags = D3D12_DRAW_RESOLVE_SKIP_TRANSFER_FUNCTION,
      };
      struct d3d12_device fake_dev = { 0 };
      void *fake_cmdbuf = (void *)(uintptr_t)0x2501;
      void *fake_src_image = (void *)(uintptr_t)0x2502;
      void *fake_dst_image = (void *)(uintptr_t)0x2503;
      const struct d3d12_fake_backend_draw_call *rec;
      HRESULT hr;

      printf("  -- D12-RT-RSLV backend table (fake) --\n");
      d3d12_fake_backend_reset();

      hr = backend->cmd->cmd_resolve_image(&fake_dev, fake_cmdbuf, fake_src_image,
                                      fake_dst_image, &r);
      rec = d3d12_fake_backend_draw_call(0);
      CHECK(hr == S_OK && rec != NULL &&
               strcmp(rec->name, "draw:resolve_image") == 0 &&
               rec->cmdbuf == fake_cmdbuf &&
               rec->resolve_src_image == fake_src_image &&
               rec->resolve_dst_image == fake_dst_image &&
               rec->resolve_region.aspects == D3D12_IMAGE_ASPECT_DEPTH &&
               rec->resolve_region.mip_level == 1 &&
               rec->resolve_region.base_layer == 2 &&
               rec->resolve_region.layer_count == 1 &&
               rec->resolve_region.offset[0] == 4 &&
               rec->resolve_region.offset[1] == 5 &&
               rec->resolve_region.offset[2] == 0 &&
               rec->resolve_region.dst_aspects == D3D12_IMAGE_ASPECT_DEPTH &&
               rec->resolve_region.dst_mip_level == 0 &&
               rec->resolve_region.dst_base_layer == 3 &&
               rec->resolve_region.dst_layer_count == 1 &&
               rec->resolve_region.dst_offset[0] == 6 &&
               rec->resolve_region.dst_offset[1] == 7 &&
               rec->resolve_region.dst_offset[2] == 0 &&
               rec->resolve_region.extent[0] == 16 &&
               rec->resolve_region.extent[1] == 8 &&
               rec->resolve_region.extent[2] == 1 &&
               rec->resolve_mode == D3D12_DRAW_RESOLVE_MODE_MIN &&
               rec->resolve_mode == 4 &&
               rec->resolve_stencil_mode == D3D12_DRAW_RESOLVE_MODE_NONE &&
               rec->resolve_stencil_mode == 0 &&
               rec->resolve_flags ==
                  D3D12_DRAW_RESOLVE_SKIP_TRANSFER_FUNCTION &&
               rec->resolve_flags == 1,
            "fake cmd_resolve_image received both images, the region, the "
            "modes and the flags unchanged");

      d3d12_fake_backend_fail_cmd_resolve_image(E_FAIL);
      hr = backend->cmd->cmd_resolve_image(&fake_dev, fake_cmdbuf, fake_src_image,
                                      fake_dst_image, &r);
      CHECK(hr == E_FAIL && d3d12_fake_backend_draw_call_count() == 2,
            "fake cmd_resolve_image returns the injected failure and still "
            "records the call");

      d3d12_fake_backend_fail_cmd_resolve_image(S_OK);
      hr = backend->cmd->cmd_resolve_image(&fake_dev, fake_cmdbuf, fake_src_image,
                                      fake_dst_image, NULL);
      CHECK(hr == E_INVALIDARG &&
               d3d12_fake_backend_draw_call(2) != NULL &&
               strcmp(d3d12_fake_backend_draw_call(2)->name,
                      "draw:resolve_image") == 0,
            "fake cmd_resolve_image rejects a NULL region and still records "
            "the name");
   }
}

/* 整张清颜色图像经真的后端表（D12-DRAW-TUCLR 的 PanVK 一侧）：64×64 的
 * R32_UINT 存储图像，整张清 {0xcafebabe,0,0,0}，子资源 mip 0、层 0 到 0。
 *
 * 只录不提交：内部逻辑设备建在假 kmod 设备上，提交不执行命令流，图像内存只有
 * GPU 地址、没有主机映射，读不到像素。这里核后端表收下这次清除、换算处的三个
 * 空参数拒绝与命令缓冲仍然结束；像素读回（每个像素 0xcafebabe）在开发板探针
 * draw_uavclr 上判定。 */
static void
clear_color_image_backend_cases(struct panvk_device *ldev)
{
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
   const VkImageCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R32_UINT,
      .extent = {DRAW_WIDTH, DRAW_HEIGHT, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
               VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
   };
   const uint32_t clear_value[4] = {0xcafebabeu, 0u, 0u, 0u};
   const struct d3d12_draw_image_range range = {
      .aspects = D3D12_IMAGE_ASPECT_COLOR,
      .mip_level = 0,
      .level_count = 1,
      .base_array_layer = 0,
      .layer_count = 1,
   };
   struct panvk_d3d12_image_info info;
   struct d3d12_device dev = { 0 };
   struct d3d12_device no_logical = { 0 };
   VkImage image = VK_NULL_HANDLE;
   uint64_t address = 0;
   void *pool = NULL;
   void *cmdbuf = NULL;
   VkResult result;
   HRESULT hr;

   printf("  -- D12-DRAW-TUCLR backend table (panvk) --\n");

   memset(&info, 0, sizeof(info));
   result = panvk_d3d12_internal_image_query(
      ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, &info);
   CHECK(result == VK_SUCCESS,
         "uav clear: the 64x64 R32_UINT storage image is queryable");
   if (result == VK_SUCCESS) {
      result = panvk_d3d12_internal_image_create(
         ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, draw_mem, 0, &image,
         &address);
      CHECK(result == VK_SUCCESS && image != VK_NULL_HANDLE && address != 0,
            "uav clear: the 64x64 R32_UINT storage image is created");
      if (result != VK_SUCCESS)
         image = VK_NULL_HANDLE;
   }

   /* 设备没有内部逻辑设备：换算处拒绝并返回 E_FAIL。 */
   hr = backend->cmd->cmd_clear_color_image(&no_logical, NULL, (void *)image,
                                       D3D12_DRAW_IMAGE_LAYOUT_GENERAL,
                                       clear_value, &range);
   CHECK(hr == E_FAIL,
         "backend cmd_clear_color_image rejects a device without a logical "
         "device");

   if (image != VK_NULL_HANDLE) {
      dev.logical_device = ldev;
      hr = backend->cmd->cmd_pool_create(&dev, &pool);
      CHECK(hr == S_OK && pool != NULL,
            "uav clear: a pool is built for the whole-image clear");
      if (hr == S_OK && pool != NULL) {
         hr = backend->cmd->cmdbuf_acquire(&dev, pool, NULL, &cmdbuf);
         CHECK(hr == S_OK && cmdbuf != NULL,
               "uav clear: a command buffer is acquired");
      }
      if (cmdbuf != NULL) {
         /* 换算处的三个空参数：图像、清除值、子资源范围。 */
         hr = backend->cmd->cmd_clear_color_image(&dev, cmdbuf, NULL,
                                             D3D12_DRAW_IMAGE_LAYOUT_GENERAL,
                                             clear_value, &range);
         CHECK(hr == E_INVALIDARG,
               "backend cmd_clear_color_image rejects a null image");
         hr = backend->cmd->cmd_clear_color_image(&dev, cmdbuf, (void *)image,
                                             D3D12_DRAW_IMAGE_LAYOUT_GENERAL,
                                             NULL, &range);
         CHECK(hr == E_INVALIDARG,
               "backend cmd_clear_color_image rejects a null clear value");
         hr = backend->cmd->cmd_clear_color_image(&dev, cmdbuf, (void *)image,
                                             D3D12_DRAW_IMAGE_LAYOUT_GENERAL,
                                             clear_value, NULL);
         CHECK(hr == E_INVALIDARG,
               "backend cmd_clear_color_image rejects a null range");
         hr = backend->cmd->cmd_clear_color_image(&dev, cmdbuf, (void *)image,
                                             D3D12_DRAW_IMAGE_LAYOUT_GENERAL,
                                             clear_value, &range);
         CHECK(hr == S_OK,
               "backend cmd_clear_color_image records the whole-image clear "
               "of 0xcafebabe");
         CHECK(backend->cmd->cmdbuf_end(&dev, cmdbuf) == S_OK,
               "the command buffer ends after the whole-image clear");
      }
      if (pool != NULL)
         backend->cmd->cmd_pool_destroy(&dev, pool);
      panvk_d3d12_internal_image_destroy(ldev, image);
   }
}

/* 谓词与间接绘制两项经假后端：参数按原样到达、失败注入各一次、调用次序记进
 * 步骤表。假后端不读设备，设备对象取零值即可；两个缓冲取哨兵指针，记录里只存
 * 指针本身。 */
static void
indirect_fake_cases(void)
{
   const struct d3d12_device_backend *backend = d3d12_fake_backend_table();
   struct d3d12_device fake_dev = { 0 };
   void *fake_cmdbuf = (void *)(uintptr_t)0x2300;
   void *fake_buffer = (void *)(uintptr_t)0x2301;
   void *fake_count = (void *)(uintptr_t)0x2302;
   static const char *const names[] = {
      "cmd:set_predicate", "cmd:set_predicate",    "draw:draw_indirect",
      "draw:draw_indirect", "cmd:set_predicate",   "draw:draw_indirect",
   };
   HRESULT hr;

   printf("  -- D12-PVK-API backend table (fake): predicate and indirect draw "
          "--\n");
   d3d12_fake_backend_reset();

   /* 设谓词：缓冲、偏移与覆盖位按原样到达。 */
   hr = backend->cmd->cmd_set_predicate(&fake_dev, fake_cmdbuf, fake_buffer, 24, true);
   CHECK(hr == S_OK && d3d12_fake_backend_cmd_call(0) != NULL &&
            strcmp(d3d12_fake_backend_cmd_call(0)->name, "cmd:set_predicate") ==
               0 &&
            d3d12_fake_backend_cmd_call(0)->cmdbuf == fake_cmdbuf &&
            d3d12_fake_backend_cmd_call(0)->predicate_buffer == fake_buffer &&
            d3d12_fake_backend_cmd_call(0)->predicate_offset == 24 &&
            d3d12_fake_backend_cmd_call(0)->predicate_cover_meta,
         "fake cmd_set_predicate received the buffer, offset and cover_meta");

   /* 清谓词：空缓冲、偏移 0 与覆盖位假。 */
   hr = backend->cmd->cmd_set_predicate(&fake_dev, fake_cmdbuf, NULL, 0, false);
   CHECK(hr == S_OK && d3d12_fake_backend_cmd_call(1) != NULL &&
            d3d12_fake_backend_cmd_call(1)->cmdbuf == fake_cmdbuf &&
            d3d12_fake_backend_cmd_call(1)->predicate_buffer == NULL &&
            d3d12_fake_backend_cmd_call(1)->predicate_offset == 0 &&
            !d3d12_fake_backend_cmd_call(1)->predicate_cover_meta,
         "fake cmd_set_predicate received the clear");

   /* 间接绘制：带索引、有计数缓冲，两个缓冲与四个取值按原样到达。 */
   hr = backend->cmd->cmd_draw_indirect(&fake_dev, fake_cmdbuf, true, fake_buffer, 32,
                                   fake_count, 40, 4, 20);
   CHECK(hr == S_OK && d3d12_fake_backend_draw_call(0) != NULL &&
            strcmp(d3d12_fake_backend_draw_call(0)->name, "draw:draw_indirect") ==
               0 &&
            d3d12_fake_backend_draw_call(0)->cmdbuf == fake_cmdbuf &&
            d3d12_fake_backend_draw_call(0)->indirect_indexed &&
            d3d12_fake_backend_draw_call(0)->indirect_buffer == fake_buffer &&
            d3d12_fake_backend_draw_call(0)->indirect_offset == 32 &&
            d3d12_fake_backend_draw_call(0)->indirect_count_buffer ==
               fake_count &&
            d3d12_fake_backend_draw_call(0)->indirect_count_offset == 40 &&
            d3d12_fake_backend_draw_call(0)->indirect_max_count == 4 &&
            d3d12_fake_backend_draw_call(0)->indirect_stride == 20,
         "fake cmd_draw_indirect received both buffers and the four values");

   /* 不带索引、没有计数缓冲：计数缓冲记空，条数 1 与步长 16 照记。 */
   hr = backend->cmd->cmd_draw_indirect(&fake_dev, fake_cmdbuf, false, fake_buffer, 8,
                                   NULL, 0, 1, 16);
   CHECK(hr == S_OK && d3d12_fake_backend_draw_call(1) != NULL &&
            !d3d12_fake_backend_draw_call(1)->indirect_indexed &&
            d3d12_fake_backend_draw_call(1)->indirect_buffer == fake_buffer &&
            d3d12_fake_backend_draw_call(1)->indirect_offset == 8 &&
            d3d12_fake_backend_draw_call(1)->indirect_count_buffer == NULL &&
            d3d12_fake_backend_draw_call(1)->indirect_count_offset == 0 &&
            d3d12_fake_backend_draw_call(1)->indirect_max_count == 1 &&
            d3d12_fake_backend_draw_call(1)->indirect_stride == 16,
         "fake cmd_draw_indirect received the non-indexed draw without a count "
         "buffer");

   /* 失败注入：两项各返回注入的 HRESULT，失败那一次也各记一条。 */
   d3d12_fake_backend_fail_cmd_set_predicate(E_OUTOFMEMORY);
   hr = backend->cmd->cmd_set_predicate(&fake_dev, fake_cmdbuf, fake_buffer, 0, false);
   CHECK(hr == E_OUTOFMEMORY,
         "fake cmd_set_predicate returns the injected failure");
   d3d12_fake_backend_fail_cmd_set_predicate(S_OK);
   d3d12_fake_backend_fail_cmd_draw_indirect(E_FAIL);
   hr = backend->cmd->cmd_draw_indirect(&fake_dev, fake_cmdbuf, false, fake_buffer, 0,
                                   NULL, 0, 1, 16);
   CHECK(hr == E_FAIL, "fake cmd_draw_indirect returns the injected failure");
   d3d12_fake_backend_fail_cmd_draw_indirect(S_OK);

   CHECK(d3d12_fake_backend_cmd_call_count() == 3,
         "the fake backend recorded three predicate calls");
   CHECK(d3d12_fake_backend_draw_call_count() == 3,
         "the fake backend recorded three indirect draws");

   /* 调用次序：两项在步骤表里按下标排列。 */
   {
      bool order_ok = d3d12_fake_backend_step_count() >= (int)ARRAY_SIZE(names);

      for (unsigned i = 0; order_ok && i < ARRAY_SIZE(names); i++) {
         const char *step = d3d12_fake_backend_step((int)i);

         if (step == NULL || strcmp(step, names[i]) != 0)
            order_ok = false;
      }
      CHECK(order_ok,
            "the predicate and indirect draw entries record the call order in "
            "the step table");
   }
}

/* 改状态的间接绘制一项经假后端：全部标量参数与补丁表逐项核对（两项：顶点缓冲与
 * 根常量），图元重启两项、空视图与取零格式照记，失败注入一次。假后端不读设备，
 * 设备对象取零值即可；缓冲取哨兵指针，记录里只存指针本身。 */
static void
istat_fake_cases(void)
{
   const struct d3d12_device_backend *backend = d3d12_fake_backend_table();
   struct d3d12_device fake_dev = { 0 };
   void *fake_cmdbuf = (void *)(uintptr_t)0x2500;
   void *fake_buffer = (void *)(uintptr_t)0x2501;
   void *fake_count = (void *)(uintptr_t)0x2502;
   void *fake_zero_vb = (void *)(uintptr_t)0x2503;
   static const struct d3d12_istat_op ops[2] = {
      {.kind = D3D12_ISTAT_VB, .src_offset = 16, .dst = 2},
      {.kind = D3D12_ISTAT_PUSH32, .src_offset = 32, .dst = 4},
   };
   struct d3d12_istat_desc desc = {
      .op_count = 2,
      .ops = ops,
      .restart16 = false,
      .restart32 = true,
      .zero_vb = fake_zero_vb,
      .zero_vb_size = 64,
   };
   const struct d3d12_fake_backend_draw_call *rec;
   HRESULT hr;
   bool same;

   printf("  -- backend table (fake): indirect draw with state --\n");
   d3d12_fake_backend_reset();
   for (unsigned i = 0; i < D3D12_ISTAT_ZERO_FORMAT_COUNT; i++)
      desc.zero_formats[i] = 0x40u + i;

   /* 带索引、有计数缓冲：两个缓冲、六个标量与补丁表按原样到达。 */
   hr = backend->cmd->cmd_draw_indirect_state(&fake_dev, fake_cmdbuf, true,
                                         fake_buffer, 32, 48, 20, 4, fake_count,
                                         8, &desc);
   rec = d3d12_fake_backend_draw_call(0);
   CHECK(hr == S_OK && rec != NULL &&
            strcmp(rec->name, "draw:draw_indirect_state") == 0 &&
            rec->cmdbuf == fake_cmdbuf && rec->istat_indexed &&
            rec->istat_buffer == fake_buffer && rec->istat_offset == 32 &&
            rec->istat_stride == 48 && rec->istat_action_offset == 20 &&
            rec->istat_max_count == 4 &&
            rec->istat_count_buffer == fake_count &&
            rec->istat_count_offset == 8 && rec->istat.op_count == 2 &&
            !rec->istat.restart16 && rec->istat.restart32 &&
            rec->istat.zero_vb == fake_zero_vb &&
            rec->istat.zero_vb_size == 64,
         "fake cmd_draw_indirect_state received both buffers and the values");

   same = rec != NULL;
   for (unsigned i = 0; same && i < 2; i++) {
      same = rec->istat.ops[i].kind == ops[i].kind &&
             rec->istat.ops[i].src_offset == ops[i].src_offset &&
             rec->istat.ops[i].dst == ops[i].dst &&
             rec->istat.ops[i].reserved == ops[i].reserved;
   }
   CHECK(same, "fake cmd_draw_indirect_state copied both patch items");

   same = rec != NULL;
   for (unsigned i = 0; same && i < D3D12_ISTAT_ZERO_FORMAT_COUNT; i++)
      same = rec->istat.zero_formats[i] == desc.zero_formats[i];
   CHECK(same, "fake cmd_draw_indirect_state copied the zero formats");

   /* 失败注入：返回注入的 HRESULT，失败那一次也记一条。 */
   d3d12_fake_backend_fail_cmd_draw_indirect_state(E_FAIL);
   hr = backend->cmd->cmd_draw_indirect_state(&fake_dev, fake_cmdbuf, false,
                                         fake_buffer, 0, 16, 16, 1, NULL, 0,
                                         &desc);
   CHECK(hr == E_FAIL && d3d12_fake_backend_draw_call_count() == 2 &&
            d3d12_fake_backend_draw_call(1) != NULL,
         "fake cmd_draw_indirect_state records and honours the injected "
         "failure");
   d3d12_fake_backend_fail_cmd_draw_indirect_state(S_OK);
}

/* 转接处的换算（d3d12_panvk_istat_desc）逐字段核对：绘制与派发两项经真的
 * 后端表时，前端的补丁描述都由它换成 PanVK 一侧的一份。两份描述不要求布局
 * 相同，字段按字段名一一对应只能在这里核对，因此每个字段取互不相同的值。
 * 两个图元重启开关都是 bool，一次换算里不能同时取互不相同的非零值，因此换算
 * 两次，两个开关一正一反：删掉换算里任一开关的赋值，或者把两个开关互相接错，
 * 都有一处核对失败。
 * 32 位目标上 zero_vb 由 4 字节的不透明指针换成 8 字节的 VkBuffer：按布局
 * 整体照搬时其后的 zero_vb_size 与 zero_formats 错位，这里核对得出来。补丁
 * 项数组按指针整体转交，换算前后是同一个地址。 */
static void
istat_desc_convert_cases(void)
{
   static const struct d3d12_istat_op conv_ops[3] = {
      {.kind = D3D12_ISTAT_INCR, .dst = 1},
      {.kind = D3D12_ISTAT_PUSH32, .src_offset = 4, .dst = 2},
      {.kind = D3D12_ISTAT_VB, .src_offset = 16, .dst = 3},
   };
   struct d3d12_istat_desc desc = {
      .op_count = 3,
      .ops = conv_ops,
      .restart16 = true,
      .restart32 = false,
      .zero_vb = (void *)(uintptr_t)0x2603,
      .zero_vb_size = 64,
   };
   struct panvk_d3d12_istat_desc vk_desc;
   bool same;

   printf("  -- patch description conversion\n");

   for (unsigned i = 0; i < D3D12_ISTAT_ZERO_FORMAT_COUNT; i++)
      desc.zero_formats[i] = 0x50u + i;

   /* 第一次：16 位那一遍的开关开，32 位那一遍的关。 */
   vk_desc = d3d12_panvk_istat_desc(&desc);
   CHECK(vk_desc.restart16 && !vk_desc.restart32,
         "the first conversion copies restart16 on and restart32 off");

   same = vk_desc.op_count == 3 &&
          (const void *)vk_desc.ops == (const void *)conv_ops &&
          vk_desc.zero_vb == (VkBuffer)0x2603u &&
          vk_desc.zero_vb_size == 64;
   for (unsigned i = 0; same && i < PANVK_D3D12_ISTAT_ZERO_FORMAT_COUNT; i++)
      same = vk_desc.zero_formats[i] == 0x50u + i;
   CHECK(same, "the first conversion copies the other fields");

   /* 第二次：两个开关反过来。删掉换算里 restart32 的赋值时，目的字段留在 0，
    * 第一次照样通过，这里失败。 */
   desc.restart16 = false;
   desc.restart32 = true;
   vk_desc = d3d12_panvk_istat_desc(&desc);
   CHECK(!vk_desc.restart16 && vk_desc.restart32,
         "the second conversion copies restart16 off and restart32 on");

   same = vk_desc.op_count == 3 &&
          (const void *)vk_desc.ops == (const void *)conv_ops &&
          vk_desc.zero_vb == (VkBuffer)0x2603u &&
          vk_desc.zero_vb_size == 64;
   for (unsigned i = 0; same && i < PANVK_D3D12_ISTAT_ZERO_FORMAT_COUNT; i++)
      same = vk_desc.zero_formats[i] == 0x50u + i;
   CHECK(same, "the second conversion copies the other fields");
}

int
d3d12_draw_panvk_cases(struct panvk_device *ldev)
{
   printf("D12-RT-PASS: rendering entries on the internal device\n");

   CHECK(sizeof(draw_gfx_dynamic_states_shared) ==
               sizeof(draw_gfx_dynamic_states_twelve) &&
            memcmp(draw_gfx_dynamic_states_shared,
                   draw_gfx_dynamic_states_twelve,
                   sizeof(draw_gfx_dynamic_states_twelve)) == 0,
         "the shared dynamic state list names the twelve states in order");

   if (!import_memory(ldev)) {
      CHECK(false, "memory imported for the rendering cases");
      printf("RESULT %s\n", failures == 0 ? "PASS" : "FAIL");
      return failures;
   }

   /* 两张 64×64 的图像与视图：颜色 R8G8B8A8_UNORM，深度模板 D24_UNORM_S8_UINT。 */
   const VkImageCreateInfo color_ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = {DRAW_WIDTH, DRAW_HEIGHT, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
               VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
   };
   const VkImageCreateInfo ds_ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_D24_UNORM_S8_UINT,
      .extent = {DRAW_WIDTH, DRAW_HEIGHT, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
   };
   struct draw_target color =
      make_target(ldev, &color_ci, VK_IMAGE_VIEW_TYPE_2D, 1,
                  VK_IMAGE_ASPECT_COLOR_BIT,
                  "color image query answers size and planes",
                  "color image created and bound",
                  "color view built");
   struct draw_target depth =
      make_target(ldev, &ds_ci, VK_IMAGE_VIEW_TYPE_2D, 1,
                  VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
                  "depth-stencil image query answers two planes",
                  "depth-stencil image created and bound",
                  "depth-stencil view built");

   /* 两层的颜色图像与 2D_ARRAY 视图：多视图通道（视图掩码 0x3）的开通道用例
    * 要用它，附件的层数因此不小于掩码的最高位加 1。 */
   const VkImageCreateInfo layered_ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = {DRAW_WIDTH, DRAW_HEIGHT, 1},
      .mipLevels = 1,
      .arrayLayers = 2,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
   };
   struct draw_target layered =
      make_target(ldev, &layered_ci, VK_IMAGE_VIEW_TYPE_2D_ARRAY, 2,
                  VK_IMAGE_ASPECT_COLOR_BIT,
                  "two-layer color image query answers size and planes",
                  "two-layer color image created and bound",
                  "two-layer color 2D_ARRAY view built");

    /* 纹理拷贝的两张图：图像之间的拷贝的目的（与颜色图同格式、同宽），以及
     * 12 字节纹素格式（R32G32B32_SFLOAT，65 纹素 × 12 字节 = 780 字节，按 256
     * 字节对齐后行距 1024 字节，1024 不能被 12 整除，按行拆段）的源。两张都
     * 不需要视图。 */
    VkImage copy_dst = make_copy_image(ldev, VK_FORMAT_R8G8B8A8_UNORM,
                                       DRAW_WIDTH,
                                       "copy destination image query answers size",
                                       "copy destination image created and bound");
    VkImage twelve = make_copy_image(ldev, VK_FORMAT_R32G32B32_SFLOAT,
                                     TCOPY_WIDTH,
                                     "12-byte format image query answers size",
                                     "12-byte format image created and bound");

   void *pool = NULL;
   VkResult result = panvk_d3d12_internal_cmd_pool_create(ldev, &pool);
   CHECK(result == VK_SUCCESS && pool != NULL,
         "command pool created for the rendering cases");

   /* 场景 1：颜色与深度模板两个附件按 LOAD_OP_CLEAR 开通道，通道内清两个
    * 矩形，结束；命令缓冲结束回成功。深度与模板按本机头文件的动态渲染形式
    * 分成两个附件（pDepthAttachment 与 pStencilAttachment，各自的加载与
    * 存储），模板不参与。 */
   if (pool != NULL && color.view != VK_NULL_HANDLE &&
       depth.view != VK_NULL_HANDLE) {
      const VkRenderingAttachmentInfo color_att = {
         .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
         .imageView = color.view,
         .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .clearValue.color.float32 = {1.0f, 0.0f, 0.0f, 1.0f},
      };
      const VkRenderingAttachmentInfo depth_att = {
         .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
         .imageView = depth.view,
         .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .clearValue.depthStencil.depth = 0.5f,
      };
      const VkRenderingAttachmentInfo stencil_att = {
         .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
         .imageView = depth.view,
         .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
         .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      };
      const VkRenderingInfo info = {
         .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
         .renderArea = {.extent = {DRAW_WIDTH, DRAW_HEIGHT}},
         .layerCount = 1,
         .colorAttachmentCount = 1,
         .pColorAttachments = &color_att,
         .pDepthAttachment = &depth_att,
         .pStencilAttachment = &stencil_att,
      };
      const VkClearAttachment clear = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .colorAttachment = 0,
         .clearValue.color.float32 = {0.0f, 0.0f, 1.0f, 1.0f},
      };
      const VkClearRect rects[2] = {
         {.rect = {.extent = {DRAW_WIDTH / 2, DRAW_HEIGHT / 2}},
          .layerCount = 1},
         {.rect = {.offset = {DRAW_WIDTH / 2, DRAW_HEIGHT / 2},
                   .extent = {DRAW_WIDTH / 2, DRAW_HEIGHT / 2}},
          .layerCount = 1},
      };
      void *cmdbuf = acquire_cmdbuf(ldev, pool,
                                    "command buffer acquired for case 1");

      if (cmdbuf != NULL) {
         CHECK(panvk_d3d12_internal_cmd_begin_rendering(ldev, cmdbuf,
                                                        &info) == VK_SUCCESS,
               "case 1: channel opened with LOAD_OP_CLEAR on color and depth");
         CHECK(panvk_d3d12_internal_cmd_clear_attachments(
                  ldev, cmdbuf, 1, &clear, 2, rects) == VK_SUCCESS,
               "case 1: two rects cleared inside the channel");
         CHECK(panvk_d3d12_internal_cmd_end_rendering(ldev, cmdbuf) ==
                  VK_SUCCESS,
               "case 1: channel closed");
         CHECK(panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf) == VK_SUCCESS,
               "case 1: command buffer ends");
      }
   }

   /* 场景 1b：两层图像上的多视图通道。视图掩码 0x3 在 v10 的 maxMultiviewViewCount
    * （8）之内且 multiview 已启用，开通道放行（附件层数不小于掩码的最高位加 1，
    * 由调用方保证）；最高位等于 8 的掩码 0x100 越界，拒绝并写一行原因。 */
   if (pool != NULL && layered.view != VK_NULL_HANDLE) {
      const VkRenderingAttachmentInfo layered_att = {
         .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
         .imageView = layered.view,
         .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
         .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      };
      VkRenderingInfo view_mask_info = {
         .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
         .renderArea = {.extent = {DRAW_WIDTH, DRAW_HEIGHT}},
         .layerCount = 2,
         .viewMask = 0x3,
         .colorAttachmentCount = 1,
         .pColorAttachments = &layered_att,
      };
      void *cmdbuf = acquire_cmdbuf(
         ldev, pool, "command buffer acquired for the multiview channel case");

      if (cmdbuf != NULL) {
         CHECK(panvk_d3d12_internal_cmd_begin_rendering(ldev, cmdbuf,
                                                        &view_mask_info) ==
                  VK_SUCCESS,
               "case 1b: the multiview channel opens with view mask 0x3 on the "
               "two-layer target");
         CHECK(panvk_d3d12_internal_cmd_end_rendering(ldev, cmdbuf) ==
                  VK_SUCCESS,
               "case 1b: the multiview channel closes");
         view_mask_info.viewMask = 0x100;
         CHECK(panvk_d3d12_internal_cmd_begin_rendering(ldev, cmdbuf,
                                                        &view_mask_info) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "case 1b: view mask 0x100 is rejected (bit 8 is not below "
               "maxMultiviewViewCount 8)");
         CHECK(panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf) == VK_SUCCESS,
               "case 1b: command buffer ends");
      }
   }

   /* 场景 2：只有深度，没有颜色附件，也没有模板附件；通道内清一个矩形。 */
   if (pool != NULL && depth.view != VK_NULL_HANDLE) {
      const VkRenderingAttachmentInfo depth_att = {
         .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
         .imageView = depth.view,
         .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .clearValue.depthStencil.depth = 1.0f,
      };
      const VkRenderingInfo info = {
         .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
         .renderArea = {.extent = {DRAW_WIDTH, DRAW_HEIGHT}},
         .layerCount = 1,
         .colorAttachmentCount = 0,
         .pDepthAttachment = &depth_att,
      };
      const VkClearAttachment clear = {
         .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
         .clearValue.depthStencil.depth = 0.25f,
      };
      const VkClearRect rects[1] = {
         {.rect = {.extent = {DRAW_WIDTH, DRAW_HEIGHT}}, .layerCount = 1},
      };
      void *cmdbuf = acquire_cmdbuf(ldev, pool,
                                    "command buffer acquired for case 2");

      if (cmdbuf != NULL) {
         CHECK(panvk_d3d12_internal_cmd_begin_rendering(ldev, cmdbuf,
                                                        &info) == VK_SUCCESS,
               "case 2: channel opened on the depth attachment only");
         CHECK(panvk_d3d12_internal_cmd_clear_attachments(
                  ldev, cmdbuf, 1, &clear, 1, rects) == VK_SUCCESS,
               "case 2: one depth rect cleared inside the channel");
         CHECK(panvk_d3d12_internal_cmd_end_rendering(ldev, cmdbuf) ==
                  VK_SUCCESS,
               "case 2: channel closed");
         CHECK(panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf) == VK_SUCCESS,
               "case 2: command buffer ends");
      }
   }

   /* 场景 3：没有附件，开通道再结束，一次清也不录。 */
   if (pool != NULL) {
      const VkRenderingInfo info = {
         .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
         .renderArea = {.extent = {DRAW_WIDTH, DRAW_HEIGHT}},
         .layerCount = 1,
      };
      void *cmdbuf = acquire_cmdbuf(ldev, pool,
                                    "command buffer acquired for case 3");

      if (cmdbuf != NULL) {
         CHECK(panvk_d3d12_internal_cmd_begin_rendering(ldev, cmdbuf,
                                                        &info) == VK_SUCCESS,
               "case 3: channel opened without attachments");
         CHECK(panvk_d3d12_internal_cmd_end_rendering(ldev, cmdbuf) ==
                  VK_SUCCESS,
               "case 3: channel closed");
         CHECK(panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf) == VK_SUCCESS,
               "case 3: command buffer ends");
      }
   }

   /* 场景 3b：变换反馈——在渲染通道内绑四个流输出槽（第 2 槽没有缓冲、第 0 槽的
    * 捕获窗口 96 字节）、带两个计数缓冲开始、结束，命令缓冲正常结束。计数偏移
    * 不是 4 的倍数时开始拒一次（拒绝发生在调分发表之前，随后仍然开始与结束）。 */
   if (pool != NULL && draw_mem != VK_NULL_HANDLE &&
       color.view != VK_NULL_HANDLE) {
      const uint64_t xfb_offset = (uint64_t)7 * 1024 * 1024;
      const uint64_t xfb_size = 4096;
      VkBuffer xfb_buffers[3] = {VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
      VkBuffer counter_buffers[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
      uint64_t address = 0;
      bool built = true;

      for (uint32_t i = 0; i < 3 && built; i++)
         built = panvk_d3d12_internal_buffer_create(
                    ldev, draw_mem, xfb_offset + i * xfb_size, xfb_size,
                    &xfb_buffers[i], &address) == VK_SUCCESS;
      for (uint32_t i = 0; i < 2 && built; i++)
         built = panvk_d3d12_internal_buffer_create(
                    ldev, draw_mem, xfb_offset + (3 + i) * xfb_size, xfb_size,
                    &counter_buffers[i], &address) == VK_SUCCESS;
      CHECK(built, "case 3b: stream output and counter buffers created");

      if (built) {
         const VkRenderingAttachmentInfo color_att = {
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = color.view,
            .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         };
         const VkRenderingInfo info = {
            .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
            .renderArea = {.extent = {DRAW_WIDTH, DRAW_HEIGHT}},
            .layerCount = 1,
            .colorAttachmentCount = 1,
            .pColorAttachments = &color_att,
         };
         /* 四个槽：第 0、1、3 槽有缓冲，第 2 槽传空；第 0 槽的捕获窗口取 96 字节，
          * 其余按缓冲大小。 */
         const VkBuffer slots[4] = {xfb_buffers[0], xfb_buffers[1],
                                    VK_NULL_HANDLE, xfb_buffers[2]};
         const uint64_t offsets[4] = {0, 0, 0, 0};
         const uint64_t sizes[4] = {96, xfb_size, 0, xfb_size};
         const VkBuffer counters[4] = {counter_buffers[0], counter_buffers[1],
                                       VK_NULL_HANDLE, VK_NULL_HANDLE};
         const uint64_t counter_offsets[4] = {0, 0, 0, 0};
         const uint64_t bad_counter_offsets[4] = {2, 0, 0, 0};
         void *cmdbuf = acquire_cmdbuf(ldev, pool,
                                       "command buffer acquired for case 3b");

         if (cmdbuf != NULL) {
            CHECK(panvk_d3d12_internal_cmd_begin_rendering(ldev, cmdbuf,
                                                           &info) == VK_SUCCESS,
                  "case 3b: channel opened on the color attachment");
            CHECK(panvk_d3d12_internal_cmd_bind_xfb_buffers(
                     ldev, cmdbuf, slots, offsets, sizes) == VK_SUCCESS,
                  "case 3b: four stream output slots bound (slot 2 empty, slot 0 "
                  "window 96 bytes)");
            CHECK(panvk_d3d12_internal_cmd_begin_xfb(ldev, cmdbuf, counters,
                                                     bad_counter_offsets) ==
                     VK_ERROR_INITIALIZATION_FAILED,
                  "case 3b: begin_xfb rejects a counter offset that is not a "
                  "multiple of 4");
            CHECK(panvk_d3d12_internal_cmd_begin_xfb(ldev, cmdbuf, counters,
                                                     counter_offsets) ==
                     VK_SUCCESS,
                  "case 3b: transform feedback begins with two counter buffers");
            CHECK(panvk_d3d12_internal_cmd_end_xfb(ldev, cmdbuf, counters,
                                                   counter_offsets) == VK_SUCCESS,
                  "case 3b: transform feedback ends and writes the counters "
                  "back");
            CHECK(panvk_d3d12_internal_cmd_end_rendering(ldev, cmdbuf) ==
                     VK_SUCCESS,
                  "case 3b: channel closed");
            CHECK(panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf) == VK_SUCCESS,
                  "case 3b: command buffer ends");
         }
      }

      for (uint32_t i = 0; i < 3; i++)
         panvk_d3d12_internal_buffer_destroy(ldev, xfb_buffers[i]);
      for (uint32_t i = 0; i < 2; i++)
         panvk_d3d12_internal_buffer_destroy(ldev, counter_buffers[i]);
   }

   /* 不合法参数各一次：拒绝发生在录命令之前，同一张命令缓冲随后仍然结束。 */
   if (pool != NULL) {
      const VkRenderingAttachmentInfo nine[9] = {
         {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO},
      };
      const VkClearAttachment clear = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .clearValue.color.float32 = {0.0f, 0.0f, 0.0f, 0.0f},
      };
      const VkClearRect rects[1] = {
         {.rect = {.extent = {DRAW_WIDTH, DRAW_HEIGHT}}, .layerCount = 1},
      };
      const VkRenderingInfo base = {
         .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
         .renderArea = {.extent = {DRAW_WIDTH, DRAW_HEIGHT}},
         .layerCount = 1,
         .colorAttachmentCount = 1,
         .pColorAttachments = nine,
      };
      VkRenderingInfo bad;
      void *cmdbuf = acquire_cmdbuf(ldev, pool,
                                    "command buffer acquired for the "
                                    "rejections");

      if (cmdbuf != NULL) {
         CHECK(panvk_d3d12_internal_cmd_begin_rendering(NULL, cmdbuf, &base) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "begin rendering rejects a null device");
         CHECK(panvk_d3d12_internal_cmd_begin_rendering(ldev, NULL, &base) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "begin rendering rejects a null command buffer");
         CHECK(panvk_d3d12_internal_cmd_begin_rendering(ldev, cmdbuf, NULL) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "begin rendering rejects a null rendering info");

         bad = base;
         bad.renderArea.extent.width = 0;
         CHECK(panvk_d3d12_internal_cmd_begin_rendering(ldev, cmdbuf, &bad) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "begin rendering rejects an empty render area");
         bad = base;
         bad.layerCount = 0;
         CHECK(panvk_d3d12_internal_cmd_begin_rendering(ldev, cmdbuf, &bad) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "begin rendering rejects a zero layer count");
         bad = base;
         bad.colorAttachmentCount = 9;
         CHECK(panvk_d3d12_internal_cmd_begin_rendering(ldev, cmdbuf, &bad) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "begin rendering rejects nine color attachments");
         bad = base;
         bad.pColorAttachments = NULL;
         CHECK(panvk_d3d12_internal_cmd_begin_rendering(ldev, cmdbuf, &bad) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "begin rendering rejects a non-zero color attachment count "
               "with a null array");
         bad = base;
         bad.viewMask = 0x100;
         CHECK(panvk_d3d12_internal_cmd_begin_rendering(ldev, cmdbuf, &bad) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "begin rendering rejects a view mask above the device limit");
         bad = base;
         bad.flags = VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT;
         CHECK(panvk_d3d12_internal_cmd_begin_rendering(ldev, cmdbuf, &bad) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "begin rendering rejects the render-pass contents flag");

         CHECK(panvk_d3d12_internal_cmd_end_rendering(NULL, cmdbuf) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "end rendering rejects a null device");
         CHECK(panvk_d3d12_internal_cmd_end_rendering(ldev, NULL) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "end rendering rejects a null command buffer");

         CHECK(panvk_d3d12_internal_cmd_clear_attachments(
                  NULL, cmdbuf, 1, &clear, 1, rects) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "clear attachments rejects a null device");
         CHECK(panvk_d3d12_internal_cmd_clear_attachments(
                  ldev, NULL, 1, &clear, 1, rects) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "clear attachments rejects a null command buffer");
         CHECK(panvk_d3d12_internal_cmd_clear_attachments(
                  ldev, cmdbuf, 0, &clear, 1, rects) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "clear attachments rejects a zero attachment count");
         CHECK(panvk_d3d12_internal_cmd_clear_attachments(
                  ldev, cmdbuf, 1, NULL, 1, rects) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "clear attachments rejects a null attachment array");
         CHECK(panvk_d3d12_internal_cmd_clear_attachments(
                  ldev, cmdbuf, 1, &clear, 0, rects) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "clear attachments rejects a zero rect count");
         CHECK(panvk_d3d12_internal_cmd_clear_attachments(
                  ldev, cmdbuf, 1, &clear, 1, NULL) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "clear attachments rejects a null rect array");

         CHECK(panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf) == VK_SUCCESS,
               "the command buffer still ends after the rejections");
      }
   }

   if (pool != NULL)
      panvk_d3d12_internal_cmd_pool_destroy(ldev, pool);

   /* ===== 绑定图形两段与设图形状态（D12-DRAW-DRAW 的 PanVK 一侧） ===== */
   printf("D12-DRAW-DRAW: gfx shader bind and state entries on the internal "
          "device\n");

   /* 翻译入口的日志走丢弃钩子：语料译码的行不进真实日志文件（与
    * d3d12_gfx_shader_compile_test.c 相同）。 */
   d3d12_log_set_sink(draw_gfx_log_discard, NULL);

   struct panvk_d3d12_binding_layouts gfx_layouts;
   memset(&gfx_layouts, 0, sizeof(gfx_layouts));
   VkResult gfx_result = panvk_d3d12_internal_binding_layouts_create(
      ldev, &gfx_layouts);
   CHECK(gfx_result == VK_SUCCESS && draw_gfx_layouts_built(&gfx_layouts),
         "four binding layouts created for the draw cases");

   /* 两套编译状态照 d3d12_gfx_shader_compile_test.c 的两组：内部管线（只有
    * 顶点、点拓扑、没有渲染目标）与顶点加常量颜色像素（三角形、一个
    * R8G8B8A8_UNORM）。 */
   static const struct panvk_d3d12_gfx_state draw_gfx_state_point = {
      .topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
   };
   static const struct panvk_d3d12_gfx_state draw_gfx_state_tri = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = {VK_FORMAT_R8G8B8A8_UNORM},
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
   };
   /* 细分两段的编译状态：外壳与域给出时拓扑必须是补丁列表。 */
   static const struct panvk_d3d12_gfx_state draw_gfx_state_patch = {
      .topology = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST,
      .render_target_count = 1,
      .render_target_formats = {VK_FORMAT_R8G8B8A8_UNORM},
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
   };
   struct panvk_shader *vs_point = NULL, *ps_point = NULL;
   struct panvk_shader *vs_tri = NULL, *ps_tri = NULL;
   bool shaders_ok = false;

   if (draw_gfx_layouts_built(&gfx_layouts)) {
      shaders_ok = draw_gfx_compile(
         ldev, &gfx_layouts, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
         NULL, true, &draw_gfx_state_point, NULL, 0, NULL, 0, NULL, 0,
         &vs_point, NULL, NULL, NULL, &ps_point, NULL,
         "the vertex-only shaders compile for the draw cases");
      if (shaders_ok)
         shaders_ok = draw_gfx_compile(
            ldev, &gfx_layouts,
            &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
            &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false,
            &draw_gfx_state_tri, NULL, 0, NULL, 0, NULL, 0, &vs_tri, NULL,
            NULL, NULL, &ps_tri, NULL,
            "the vertex and constant-color fragment compile and link for the "
            "draw cases");

      /* 强制采样数的编译用例：取值 0、取值 4 配一个非空颜色渲染目标、取值 4 配
       * 零个渲染目标三条，外加取值 4 配一个自己写 SV_Coverage 的片元段。判据是
       * 编译结果里片元变体的 fs.writes_coverage 与摘要的 fragment_writes_coverage
       * 两项：加宽的变体按"着色器改写覆盖"置这一位，绘制描述符的
       * shader_modifies_coverage 由它决定。自己写覆盖的那条不加宽（lowering 保留
       * 客户端的覆盖语义），这一位由着色器自己的输出置上。 */
      static const struct {
         struct panvk_d3d12_gfx_state state;
         const struct d3d12_dxil_corpus_entry *ps;
         bool writes_coverage;
         const char *what;
      } forced_cases[] = {
         {{.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
           .render_target_count = 1,
           .render_target_formats = {VK_FORMAT_R8G8B8A8_UNORM},
           .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
           .forced_sample_count = 0},
          &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
          false,
          "ForcedSampleCount 0 with one render target does not widen coverage"},
         {{.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
           .render_target_count = 1,
           .render_target_formats = {VK_FORMAT_R8G8B8A8_UNORM},
           .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
           .forced_sample_count = 4},
          &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
          true,
          "ForcedSampleCount 4 with one render target widens coverage"},
         {{.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
           .render_target_count = 0,
           .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
           .forced_sample_count = 4},
          &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
          false,
          "ForcedSampleCount 4 without a render target does not widen coverage"},
         {{.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
           .render_target_count = 1,
           .render_target_formats = {VK_FORMAT_R8G8B8A8_UNORM},
           .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
           .forced_sample_count = 4},
          &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_COVERAGE],
          true,
          "ForcedSampleCount 4 with a shader that writes SV_Coverage keeps the "
          "shader's coverage output"},
      };
      unsigned i;

      for (i = 0; i < ARRAY_SIZE(forced_cases); i++) {
         struct panvk_shader *vs = NULL, *ps = NULL;
         struct panvk_d3d12_gfx_shader_info info;
         const struct panvk_shader_variant *variant;

         memset(&info, 0, sizeof(info));
         if (!draw_gfx_compile(
                ldev, &gfx_layouts,
                &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                forced_cases[i].ps, false,
                &forced_cases[i].state, NULL, 0, NULL, 0, NULL, 0, &vs, NULL,
                NULL, NULL, &ps, &info, forced_cases[i].what))
            continue;

         variant = panvk_shader_hw_variant(ps);
         printf("  info %s: writes_coverage=%u (expected %u)\n",
                forced_cases[i].what,
                variant != NULL ? variant->info.fs.writes_coverage : 0,
                forced_cases[i].writes_coverage);
         CHECK(variant != NULL &&
                  variant->info.fs.writes_coverage ==
                     forced_cases[i].writes_coverage,
               forced_cases[i].what);
         CHECK(info.fragment_writes_coverage == forced_cases[i].writes_coverage,
               forced_cases[i].what);
         panvk_d3d12_internal_gfx_shader_destroy(ldev, vs, NULL, NULL, NULL,
            NULL, NULL, ps);
      }
   }

   void *gfx_pool = NULL;
   gfx_result = panvk_d3d12_internal_cmd_pool_create(ldev, &gfx_pool);
   CHECK(gfx_result == VK_SUCCESS && gfx_pool != NULL,
         "command pool created for the draw cases");

   /* 顶点与索引缓冲：放内存对象的后段，避开前段两张图像占用的偏移。建缓冲
    * 入口要求大小按 64 KiB 取整、偏移按 64 KiB 对齐、offset 加 size 不超出
    * 内存对象。 */
   const uint64_t draw_buf_offset = (uint64_t)6 * 1024 * 1024;
   const uint64_t draw_buf_size = (uint64_t)64 * 1024;
   VkBuffer draw_vb = VK_NULL_HANDLE, draw_ib = VK_NULL_HANDLE;
   uint64_t draw_vb_address = 0, draw_ib_address = 0;

   if (draw_mem != VK_NULL_HANDLE) {
      gfx_result = panvk_d3d12_internal_buffer_create(
         ldev, draw_mem, draw_buf_offset, draw_buf_size, &draw_vb,
         &draw_vb_address);
      CHECK(gfx_result == VK_SUCCESS && draw_vb != VK_NULL_HANDLE &&
               draw_vb_address != 0,
            "vertex buffer created for the draw cases");
      gfx_result = panvk_d3d12_internal_buffer_create(
         ldev, draw_mem, draw_buf_offset, draw_buf_size, &draw_ib,
         &draw_ib_address);
      CHECK(gfx_result == VK_SUCCESS && draw_ib != VK_NULL_HANDLE &&
               draw_ib_address != 0,
            "index buffer created for the draw cases");
   }

   /* 场景 4：内部管线的状态——绑顶点一段（其余为空）、设状态、读回字段、
    * 结束。状态是开发板实测的运行时内部图形管线：只有顶点、点拓扑、没有
    * 渲染目标、SampleMask=0；剔除、填充与正面取缺省。深度写入是十二项动态
    * 状态之一，设状态不写它，读回是缺省的关。 */
   if (gfx_pool != NULL && vs_point != NULL) {
      void *cmdbuf = acquire_cmdbuf(
         ldev, gfx_pool, "command buffer acquired for the internal pipeline");

      if (cmdbuf != NULL) {
         CHECK(panvk_d3d12_internal_cmd_bind_gfx_shaders(ldev, cmdbuf,
                                                         vs_point, NULL, NULL,
                                                         NULL, NULL, NULL,
                                                         NULL) == VK_SUCCESS,
               "case 4: the vertex-only shaders bound");
         draw_gfx_set_and_read(ldev, cmdbuf, &draw_gfx_info_internal,
                               VK_CULL_MODE_NONE, VK_POLYGON_MODE_FILL,
                               VK_FRONT_FACE_COUNTER_CLOCKWISE, false, false,
                               "case 4: the internal-pipeline state set");
         CHECK(panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf) == VK_SUCCESS,
               "case 4: command buffer ends");
      }
   }

   /* 场景 5：顶点加像素、一个 R8G8B8A8_UNORM、三角形、背面剔除、深度测试开。
    * 深度测试开的管线带 D32_FLOAT 的深度附件格式（运行时对没有深度附件格式
    * 的管线把深度测试按关处理；前端把管线状态的 DSV 格式按平面拆进渲染
    * 信息）。深度写入在状态里为开（DepthWriteMask=ALL），但它是十二项动态状态
    * 之一：读回仍是缺省的关——静态状态没有盖住命令缓冲的动态状态。 */
   if (gfx_pool != NULL && vs_tri != NULL && ps_tri != NULL) {
      void *cmdbuf = acquire_cmdbuf(
         ldev, gfx_pool,
         "command buffer acquired for the vertex-and-fragment pipeline");

      if (cmdbuf != NULL) {
         CHECK(panvk_d3d12_internal_cmd_bind_gfx_shaders(ldev, cmdbuf, vs_tri,
                                                         NULL, NULL, NULL, NULL,
                                                         NULL,
                                                         ps_tri) ==
                  VK_SUCCESS,
               "case 5: the vertex and fragment shaders bound");
         draw_gfx_set_and_read(ldev, cmdbuf, &draw_gfx_info_color,
                               VK_CULL_MODE_BACK_BIT, VK_POLYGON_MODE_FILL,
                               VK_FRONT_FACE_COUNTER_CLOCKWISE, true, false,
                               "case 5: the vertex-and-fragment state set");
         CHECK(panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf) == VK_SUCCESS,
               "case 5: command buffer ends");
      }
   }

   /* 场景 5b（D12-GTS 的几何段）：顶点、几何、片元三段各编一次并一起绑定。几何
    * 段是本文件里的最小直通几何着色器 SPIR-V（图形语料里还没有几何段）。绑定的
    * 写法与 Vulkan 运行时相同：一次调用交全部支持的阶段，几何一项这次非空。
    * 只核对绑定成功与命令缓冲正常结束。 */
   if (gfx_pool != NULL && draw_gfx_layouts_built(&gfx_layouts) &&
       vs_tri != NULL && ps_tri != NULL) {
      struct panvk_shader *vs_gs = NULL, *gs_gs = NULL, *ps_gs = NULL;
      const bool compiled = draw_gfx_compile(
         ldev, &gfx_layouts,
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false,
         &draw_gfx_state_tri, NULL, 0, NULL, 0,
         draw_gfx_gs_passthrough_spirv, sizeof(draw_gfx_gs_passthrough_spirv),
         &vs_gs, NULL, NULL, &gs_gs, &ps_gs, NULL,
         "the vertex, geometry and constant-color fragment compile for the "
         "three-stage bind");

      if (compiled) {
         void *cmdbuf = acquire_cmdbuf(
            ldev, gfx_pool,
            "command buffer acquired for the three-stage bind");

         if (cmdbuf != NULL) {
            CHECK(panvk_d3d12_internal_cmd_bind_gfx_shaders(
                     ldev, cmdbuf, vs_gs, NULL, NULL, NULL, NULL, gs_gs,
                     ps_gs) == VK_SUCCESS,
                  "case 5b: the vertex, geometry and fragment shaders bound");
            CHECK(panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf) == VK_SUCCESS,
                  "case 5b: command buffer ends");
         }
      }
      panvk_d3d12_internal_gfx_shader_destroy(ldev, vs_gs, NULL, NULL, NULL,
         NULL, gs_gs, ps_gs);
   }

   /* 不合法参数各一次：拒绝发生在录命令之前，同一张命令缓冲随后仍然结束。 */
   if (gfx_pool != NULL && vs_tri != NULL) {
      void *cmdbuf = acquire_cmdbuf(ldev, gfx_pool,
                                    "command buffer acquired for the draw "
                                    "rejections");

      if (cmdbuf != NULL) {
         CHECK(panvk_d3d12_internal_cmd_bind_gfx_shaders(
                  NULL, cmdbuf, vs_tri, NULL, NULL, NULL, NULL, NULL,
                  ps_tri) == VK_ERROR_INITIALIZATION_FAILED,
               "bind gfx shaders rejects a null device");
         CHECK(panvk_d3d12_internal_cmd_bind_gfx_shaders(
                  ldev, NULL, vs_tri, NULL, NULL, NULL, NULL, NULL,
                  ps_tri) == VK_ERROR_INITIALIZATION_FAILED,
               "bind gfx shaders rejects a null command buffer");
         CHECK(panvk_d3d12_internal_cmd_bind_gfx_shaders(
                  ldev, cmdbuf, NULL, NULL, NULL, NULL, NULL, NULL,
                  ps_tri) == VK_ERROR_INITIALIZATION_FAILED,
               "bind gfx shaders rejects a null vertex and mesh shader");
         CHECK(panvk_d3d12_internal_cmd_bind_gfx_shaders(
                  ldev, cmdbuf, vs_tri, NULL, NULL, NULL, NULL, NULL,
                  NULL) == VK_SUCCESS,
               "bind gfx shaders accepts the vertex-only bind without the "
               "tessellation pair");
         CHECK(panvk_d3d12_internal_cmd_bind_gfx_shaders(
                  ldev, cmdbuf, vs_tri, NULL, NULL, vs_tri, NULL, NULL,
                  ps_tri) == VK_ERROR_INITIALIZATION_FAILED,
               "bind gfx shaders rejects a hull shader without the domain "
               "shader");
         CHECK(panvk_d3d12_internal_cmd_bind_gfx_shaders(
                  ldev, cmdbuf, vs_tri, NULL, NULL, NULL, vs_tri, NULL,
                  ps_tri) == VK_ERROR_INITIALIZATION_FAILED,
               "bind gfx shaders rejects a domain shader without the hull "
               "shader");
         /* 网格管线的正面绑定：顶点段为空、网格段非空、片元段给出，任务段可空。
          * 绑定入口只把各段对象记进命令缓冲、不解引用，网格段与任务段借用同一份
          * 顶点着色器对象占位，这里只核绑定成立。 */
         CHECK(panvk_d3d12_internal_cmd_bind_gfx_shaders(
                  ldev, cmdbuf, NULL, NULL, vs_tri, NULL, NULL, NULL,
                  ps_tri) == VK_SUCCESS,
               "bind gfx shaders accepts a mesh and fragment bind without a "
               "task shader");
         CHECK(panvk_d3d12_internal_cmd_bind_gfx_shaders(
                  ldev, cmdbuf, NULL, vs_tri, vs_tri, NULL, NULL, NULL,
                  ps_tri) == VK_SUCCESS,
               "bind gfx shaders accepts a task, mesh and fragment bind");
         CHECK(panvk_d3d12_internal_cmd_bind_gfx_shaders(
                  ldev, cmdbuf, vs_tri, NULL, vs_tri, NULL, NULL, NULL,
                  ps_tri) == VK_ERROR_INITIALIZATION_FAILED,
               "bind gfx shaders rejects a mesh shader together with a vertex "
               "shader");
         CHECK(panvk_d3d12_internal_cmd_bind_gfx_shaders(
                  ldev, cmdbuf, NULL, NULL, vs_tri, vs_tri, NULL, NULL,
                  ps_tri) == VK_ERROR_INITIALIZATION_FAILED,
               "bind gfx shaders rejects a mesh shader together with a hull "
               "shader");
         CHECK(panvk_d3d12_internal_cmd_bind_gfx_shaders(
                  ldev, cmdbuf, NULL, NULL, vs_tri, NULL, vs_tri, NULL,
                  ps_tri) == VK_ERROR_INITIALIZATION_FAILED,
               "bind gfx shaders rejects a mesh shader together with a domain "
               "shader");
         CHECK(panvk_d3d12_internal_cmd_bind_gfx_shaders(
                  ldev, cmdbuf, NULL, NULL, vs_tri, NULL, NULL, vs_tri,
                  ps_tri) == VK_ERROR_INITIALIZATION_FAILED,
               "bind gfx shaders rejects a mesh shader together with a "
               "geometry shader");
         CHECK(panvk_d3d12_internal_cmd_bind_gfx_shaders(
                  ldev, cmdbuf, vs_tri, vs_tri, NULL, NULL, NULL, NULL,
                  ps_tri) == VK_ERROR_INITIALIZATION_FAILED,
               "bind gfx shaders rejects a task shader without a mesh "
               "shader");

         CHECK(panvk_d3d12_internal_cmd_set_gfx_state(
                  NULL, cmdbuf, &draw_gfx_info_internal) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set gfx state rejects a null device");
         CHECK(panvk_d3d12_internal_cmd_set_gfx_state(
                  ldev, NULL, &draw_gfx_info_internal) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set gfx state rejects a null command buffer");
         CHECK(panvk_d3d12_internal_cmd_set_gfx_state(ldev, cmdbuf, NULL) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set gfx state rejects a null create info");

         VkGraphicsPipelineCreateInfo bad = draw_gfx_info_internal;
         bad.renderPass = (VkRenderPass)(uintptr_t)1;
         CHECK(panvk_d3d12_internal_cmd_set_gfx_state(ldev, cmdbuf, &bad) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set gfx state rejects a non-empty renderPass");
         bad = draw_gfx_info_internal;
         bad.pNext = NULL;
         CHECK(panvk_d3d12_internal_cmd_set_gfx_state(ldev, cmdbuf, &bad) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set gfx state rejects a create info without "
               "VkPipelineRenderingCreateInfo");
         bad = draw_gfx_info_internal;
         bad.pDynamicState = &draw_gfx_dyn_missing;
         CHECK(panvk_d3d12_internal_cmd_set_gfx_state(ldev, cmdbuf, &bad) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set gfx state rejects a dynamic state list missing one of "
               "the twelve");
         bad = draw_gfx_info_internal;
         bad.pDynamicState = &draw_gfx_dyn_extra;
         CHECK(panvk_d3d12_internal_cmd_set_gfx_state(ldev, cmdbuf, &bad) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set gfx state rejects a dynamic state list naming a state "
               "outside the twelve");
         bad = draw_gfx_info_internal;
         bad.pDynamicState = &draw_gfx_dyn_null_array;
         CHECK(panvk_d3d12_internal_cmd_set_gfx_state(ldev, cmdbuf, &bad) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set gfx state rejects a twelve dynamic state count with a "
               "null array");
         bad = draw_gfx_info_color;
         bad.pStages = draw_gfx_stages_fs_only;
         CHECK(panvk_d3d12_internal_cmd_set_gfx_state(ldev, cmdbuf, &bad) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set gfx state rejects a create info without the vertex "
               "stage");
         bad = draw_gfx_info_color;
         bad.pRasterizationState = NULL;
         CHECK(panvk_d3d12_internal_cmd_set_gfx_state(ldev, cmdbuf, &bad) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set gfx state rejects a null rasterization state");

         struct panvk_d3d12_gfx_state_info got;
         CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(NULL, cmdbuf,
                                                           &got) == false,
               "gfx state read-back rejects a null device");
         CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, NULL, &got) ==
                  false,
               "gfx state read-back rejects a null command buffer");
         CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, cmdbuf,
                                                           NULL) == false,
               "gfx state read-back rejects a null output");

         CHECK(panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf) == VK_SUCCESS,
               "the command buffer still ends after the draw rejections");
      }
   }

   /* ===== 输入装配、动态状态与绘制（D12-DRAW-DRAW、D12-DRAW-DYN 的 PanVK
    * 一侧） ===== */

   /* 场景 6：在用例 5 的状态与着色器上录完整的一次绘制。视口 0 是 Y 翻转的
    * 形状（高度取负，y 取 TopLeftY 加 Height）；第二个顶点缓冲为空（D3D12
    * 的地址为 0 的槽位解除）；写入按只读 DSV 压住（深度写关、模板写掩码 0）。
    * 读回核对视口、拓扑与写掩码落在命令缓冲的动态状态上。 */
   if (gfx_pool != NULL && vs_tri != NULL && ps_tri != NULL &&
       color.view != VK_NULL_HANDLE && draw_vb != VK_NULL_HANDLE &&
       draw_ib != VK_NULL_HANDLE) {
      const VkRenderingAttachmentInfo color_att = {
         .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
         .imageView = color.view,
         .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
         .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      };
      const VkRenderingInfo info = {
         .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
         .renderArea = {.extent = {DRAW_WIDTH, DRAW_HEIGHT}},
         .layerCount = 1,
         .colorAttachmentCount = 1,
         .pColorAttachments = &color_att,
      };
      const VkBuffer vbs[2] = {draw_vb, VK_NULL_HANDLE};
      const VkDeviceSize vb_offsets[2] = {0, 0};
      const VkDeviceSize vb_sizes[2] = {draw_buf_size, 0};
      const VkDeviceSize vb_strides[2] = {16, 0};
      const VkViewport vps[2] = {
         {.x = 10.0f, .y = 100.0f, .width = 40.0f, .height = -60.0f,
          .minDepth = 0.0f, .maxDepth = 1.0f},
         {.x = 50.0f, .y = 20.0f, .width = 14.0f, .height = 44.0f,
          .minDepth = 0.0f, .maxDepth = 1.0f},
      };
      const VkRect2D scs[2] = {
         {.offset = {10, 10}, .extent = {30, 30}},
         {.offset = {40, 40}, .extent = {24, 24}},
      };
      const float blend[4] = {0.5f, 0.5f, 0.5f, 0.5f};
      void *cmdbuf = acquire_cmdbuf(
         ldev, gfx_pool,
         "command buffer acquired for the input-assembly case");

      if (cmdbuf != NULL) {
         struct panvk_d3d12_gfx_state_info got;

         memset(&got, 0, sizeof(got));
         CHECK(panvk_d3d12_internal_cmd_bind_gfx_shaders(ldev, cmdbuf, vs_tri,
                                                         NULL, NULL, NULL, NULL,
                                                         NULL,
                                                         ps_tri) ==
                  VK_SUCCESS,
               "case 6: the vertex and fragment shaders bound");
         CHECK(panvk_d3d12_internal_cmd_set_gfx_state(ldev, cmdbuf,
                                                      &draw_gfx_info_color) ==
                  VK_SUCCESS,
               "case 6: the pipeline state set");
         CHECK(panvk_d3d12_internal_cmd_begin_rendering(ldev, cmdbuf,
                                                        &info) == VK_SUCCESS,
               "case 6: channel opened on the color target");
         CHECK(panvk_d3d12_internal_cmd_bind_vertex_buffers(
                  ldev, cmdbuf, 0, 2, vbs, vb_offsets, vb_sizes,
                  vb_strides) == VK_SUCCESS,
               "case 6: two vertex buffers bound, the second empty");
         CHECK(panvk_d3d12_internal_cmd_bind_index_buffer(
                  ldev, cmdbuf, draw_ib, 0, draw_buf_size,
                  VK_INDEX_TYPE_UINT16) == VK_SUCCESS,
               "case 6: the 16-bit index buffer bound");
         CHECK(panvk_d3d12_internal_cmd_set_topology(
                  ldev, cmdbuf, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
                  VK_TRUE) == VK_SUCCESS,
               "case 6: triangle strip with restart set");
         CHECK(panvk_d3d12_internal_cmd_set_viewports(ldev, cmdbuf, 2,
                                                      vps) == VK_SUCCESS,
               "case 6: two viewports set");
         CHECK(panvk_d3d12_internal_cmd_set_scissors(ldev, cmdbuf, 2, scs) ==
                  VK_SUCCESS,
               "case 6: two scissors set");
         CHECK(panvk_d3d12_internal_cmd_set_blend_constants(ldev, cmdbuf,
                                                            blend) ==
                  VK_SUCCESS,
               "case 6: blend constants set");
         CHECK(panvk_d3d12_internal_cmd_set_stencil_reference(ldev, cmdbuf, 3,
                                                              3) == VK_SUCCESS,
               "case 6: stencil reference set (both faces equal)");
         CHECK(panvk_d3d12_internal_cmd_set_depth_stencil_write(
                  ldev, cmdbuf, VK_FALSE, 0) == VK_SUCCESS,
               "case 6: depth write off with a zero stencil write mask set");
         CHECK(panvk_d3d12_internal_cmd_draw(ldev, cmdbuf, 3, 1, 0, 0) ==
                  VK_SUCCESS,
               "case 6: the draw recorded");
         CHECK(panvk_d3d12_internal_cmd_draw_indexed(ldev, cmdbuf, 6, 1, 0, 0,
                                                     0) == VK_SUCCESS,
               "case 6: the indexed draw recorded");
         CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, cmdbuf,
                                                           &got),
               "case 6: the gfx state reads back");
         CHECK(got.viewport_count == 2 && got.viewport_0.x == 10.0f &&
                  got.viewport_0.y == 100.0f && got.viewport_0.width == 40.0f &&
                  got.viewport_0.height == -60.0f &&
                  got.viewport_0.minDepth == 0.0f &&
                  got.viewport_0.maxDepth == 1.0f,
               "case 6: two viewports read back with the first intact");
         CHECK(got.topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP &&
                  got.primitive_restart_enable == VK_TRUE,
               "case 6: triangle strip with restart reads back");
         CHECK(got.depth_write_enable == false &&
                  got.stencil_write_mask_front == 0 &&
                  got.stencil_write_mask_back == 0,
               "case 6: the read-only depth write and stencil write masks "
               "read back");
         CHECK(got.stencil_reference_front == 3 &&
                  got.stencil_reference_back == 3 &&
                  !got.depth_bias_enable &&
                  got.depth_bias_constant_factor == 0.0f &&
                  got.depth_bias_clamp == 0.0f &&
                  got.depth_bias_slope_factor == 0.0f,
               "case 6: the single stencil reference reads back on both faces "
               "and the depth bias is off");
         /* 正反两面的参考值与深度偏移的四项：各设一次、读回一次；复位之后
          * 读回缺省值。 */
         CHECK(panvk_d3d12_internal_cmd_set_stencil_reference(ldev, cmdbuf, 3,
                                                              5) == VK_SUCCESS,
               "case 6: different stencil references on the two faces set");
         CHECK(panvk_d3d12_internal_cmd_set_depth_bias(ldev, cmdbuf, VK_TRUE,
                                                       2.0f, 0.25f,
                                                       1.5f) == VK_SUCCESS,
               "case 6: depth bias (enable 1, constant 2.0, clamp 0.25, slope "
               "1.5) set");
         memset(&got, 0, sizeof(got));
         CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, cmdbuf, &got) &&
                  got.stencil_reference_front == 3 &&
                  got.stencil_reference_back == 5 &&
                  got.depth_bias_enable &&
                  got.depth_bias_constant_factor == 2.0f &&
                  got.depth_bias_clamp == 0.25f &&
                  got.depth_bias_slope_factor == 1.5f,
               "case 6: the two stencil references and the depth bias read "
               "back");
         CHECK(panvk_d3d12_internal_cmd_set_stencil_reference(ldev, cmdbuf, 7,
                                                              7) == VK_SUCCESS,
               "case 6: the same stencil reference on the two faces set");
         CHECK(panvk_d3d12_internal_cmd_set_depth_bias(ldev, cmdbuf, VK_FALSE,
                                                       0.0f, 0.0f,
                                                       0.0f) == VK_SUCCESS,
               "case 6: depth bias reset to (0, 0, 0, 0)");
         memset(&got, 0, sizeof(got));
         CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, cmdbuf, &got) &&
                  got.stencil_reference_front == 7 &&
                  got.stencil_reference_back == 7 && !got.depth_bias_enable &&
                  got.depth_bias_constant_factor == 0.0f &&
                  got.depth_bias_clamp == 0.0f &&
                  got.depth_bias_slope_factor == 0.0f,
               "case 6: the reset stencil reference and depth bias read back");
         CHECK(panvk_d3d12_internal_cmd_end_rendering(ldev, cmdbuf) ==
                  VK_SUCCESS,
               "case 6: channel closed");
         check_frag_end_waits(ldev, cmdbuf, "case 6");
         CHECK(panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf) == VK_SUCCESS,
               "case 6: command buffer ends");
      }
   }

   /* ===== 细分（D12-GTS-TESS 的 PanVK 一侧）：绑四段、设补丁控制点数与带
    * 外壳与域段的图形状态 ===== */

   /* 场景 5c：顶点、外壳、域、片元四段一起编出（拓扑补丁列表），绑四段一次；
    * 设补丁控制点数 3 与 32 各一次，读回的补丁控制点数是最后一次设的值；设
    * 一份带外壳与域段的图形状态一次（阶段描述成对、pTessellationState 非空），
    * 命令缓冲正常结束。设 0 与 33（上限 32 之外）各被拒绝一次；外壳与域只绑
    * 一段的两种各被拒绝一次（在前面的拒绝用例里）。 */
   if (gfx_pool != NULL && draw_gfx_layouts_built(&gfx_layouts)) {
      struct panvk_shader *vs_te = NULL, *hs_te = NULL, *tes_te = NULL,
                          *ps_te = NULL;
      const bool compiled = draw_gfx_compile(
         ldev, &gfx_layouts,
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false,
         &draw_gfx_state_patch, hs_quad_spv, sizeof(hs_quad_spv), tes_quad_spv,
         sizeof(tes_quad_spv), NULL, 0, &vs_te, &hs_te, &tes_te, NULL, &ps_te,
         NULL,
         "the vertex, hull, domain and constant-color fragment compile for "
         "the tessellation bind");

      if (compiled) {
         void *cmdbuf = acquire_cmdbuf(
            ldev, gfx_pool,
            "command buffer acquired for the tessellation case");

         if (cmdbuf != NULL) {
            struct panvk_d3d12_gfx_state_info got;

            memset(&got, 0, sizeof(got));
            CHECK(panvk_d3d12_internal_cmd_bind_gfx_shaders(
                     ldev, cmdbuf, vs_te, NULL, NULL, hs_te, tes_te, NULL,
                     ps_te) == VK_SUCCESS,
                  "case 5c: the vertex, hull, domain and fragment shaders "
                  "bound");
            CHECK(panvk_d3d12_internal_cmd_set_patch_control_points(
                     ldev, cmdbuf, 3) == VK_SUCCESS,
                  "case 5c: 3 patch control points set");
            CHECK(panvk_d3d12_internal_cmd_set_patch_control_points(
                     ldev, cmdbuf, 32) == VK_SUCCESS,
                  "case 5c: 32 patch control points set");
            CHECK(panvk_d3d12_internal_cmd_set_gfx_state(
                     ldev, cmdbuf, &draw_gfx_info_tess) == VK_SUCCESS,
                  "case 5c: the tessellating pipeline state set");
            CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, cmdbuf,
                                                              &got),
                  "case 5c: the gfx state reads back");
            CHECK(got.patch_control_points == 32,
                  "case 5c: the last set patch control point count reads "
                  "back");
            CHECK(panvk_d3d12_internal_cmd_set_patch_control_points(
                     ldev, cmdbuf, 0) == VK_ERROR_INITIALIZATION_FAILED,
                  "case 5c: zero patch control points are rejected");
            CHECK(panvk_d3d12_internal_cmd_set_patch_control_points(
                     ldev, cmdbuf, 33) == VK_ERROR_INITIALIZATION_FAILED,
                  "case 5c: 33 patch control points are rejected");
            CHECK(panvk_d3d12_internal_cmd_set_patch_control_points(
                     NULL, cmdbuf, 4) == VK_ERROR_INITIALIZATION_FAILED,
                  "case 5c: set patch control points rejects a null device");
            CHECK(panvk_d3d12_internal_cmd_set_patch_control_points(
                     ldev, NULL, 4) == VK_ERROR_INITIALIZATION_FAILED,
                  "case 5c: set patch control points rejects a null command "
                  "buffer");

            /* 同一份细分语料经前端表再走一遍：五段一起编译（拓扑类型补片经
             * d3d12_panvk_gfx_topology 换成补丁列表）与设补丁控制点数（新表项）。
             * 表设备登记一套自己的内部绑定布局，编译用完即收回；录制的命令缓冲
             * 与上面共用，随后一起结束。 */
            {
               extern const struct d3d12_device_backend d3d12_device_backend_panvk;
               const struct d3d12_device_backend *table_backend =
                  &d3d12_device_backend_panvk;
               struct d3d12_device table_dev = { 0 };
               struct d3d12_dxil_program prog;
               struct d3d12_gfx_shader_key key;
               struct d3d12_shader_dxil_output vs_spv, ps_spv;
               struct d3d12_device_gfx_shader_info table_info;
               void *tvs = NULL, *ths = NULL, *tdes = NULL, *tgs = NULL,
                    *tps = NULL;
               const char *reason;
               HRESULT hr;

               table_dev.logical_device = ldev;
               CHECK(table_backend->binding_layouts_create(&table_dev) == S_OK,
                     "case 5c: the table device built its four binding layouts");

               reason = NULL;
               memset(&vs_spv, 0, sizeof(vs_spv));
               memset(&ps_spv, 0, sizeof(ps_spv));
               d3d12_gfx_shader_key_init(&key, D3D12_GFX_SHADER_VERTEX, false);
               if (d3d12_dxil_program_read(
                      d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION].code,
                      d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION].size,
                      D3D12_DXIL_SHADER_VERTEX, draw_gfx_zero_hash,
                      &prog) != NULL)
                  reason = "vertex corpus read";
               if (reason == NULL &&
                   d3d12_shader_dxil_translate_gfx(
                      &prog, NULL, key.dual_source_blending, key.sample_count,
                      &vs_spv) != NULL)
                  reason = "vertex translate";
               if (reason == NULL) {
                  d3d12_gfx_shader_key_init(&key, D3D12_GFX_SHADER_PIXEL,
                                            false);
                  if (d3d12_dxil_program_read(
                         d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT]
                            .code,
                         d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT]
                            .size,
                         D3D12_DXIL_SHADER_PIXEL, draw_gfx_zero_hash,
                         &prog) != NULL)
                     reason = "fragment corpus read";
                  else if (d3d12_shader_dxil_translate_gfx(
                              &prog, NULL, key.dual_source_blending,
                              key.sample_count, &ps_spv) != NULL)
                     reason = "fragment translate";
               }
               CHECK(reason == NULL && vs_spv.spirv != NULL && ps_spv.spirv,
                     "case 5c: the corpus translated for the table compile");

               hr = table_backend->shader->gfx_shader_compile(&table_dev, vs_spv.spirv,
                  vs_spv.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL,
                  0, NULL, NULL, 0, NULL, hs_quad_spv, sizeof(hs_quad_spv),
                  D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, tes_quad_spv,
                  sizeof(tes_quad_spv), D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT,
                  /* 几何段不给：四段（顶点、外壳、域、片元）的细分管线。 */
                  NULL, 0,
                  NULL, ps_spv.spirv, ps_spv.spirv_size,
                  D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, 0,
                  D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH, 0, NULL, 0, 1, 0,
                  false, false, NULL, NULL, false, false, 0, NULL, 0, &tvs,
                  NULL, NULL, &ths, &tdes, &tgs, &tps, &table_info);
               CHECK(hr == S_OK && tvs != NULL && ths != NULL && tdes != NULL &&
                        tgs == NULL && tps != NULL,
                     "case 5c: the table compiled the vertex, hull, domain and "
                     "fragment stages together");

               CHECK(table_backend->cmd->cmd_set_patch_control_points(
                        &table_dev, cmdbuf, 4) == S_OK,
                     "case 5c: 4 patch control points set via the backend "
                     "table");

               table_backend->shader->gfx_shader_destroy(&table_dev, tvs, NULL, NULL,
                  ths, tdes, tgs, tps);
               table_backend->binding_layouts_destroy(&table_dev);
               d3d12_shader_dxil_output_free(&vs_spv);
               d3d12_shader_dxil_output_free(&ps_spv);
            }

            CHECK(panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf) == VK_SUCCESS,
                  "case 5c: command buffer ends");
         }
      }
      panvk_d3d12_internal_gfx_shader_destroy(ldev, vs_te, NULL, NULL, hs_te,
         tes_te, NULL, ps_te);
   }

   /* 不合法参数各一次：拒绝发生在录命令之前，同一张命令缓冲随后仍然结束。 */
   if (gfx_pool != NULL && draw_vb != VK_NULL_HANDLE &&
       draw_ib != VK_NULL_HANDLE) {
      const VkBuffer one_vb[1] = {draw_vb};
      const VkDeviceSize one_offset[1] = {0};
      const VkDeviceSize one_size[1] = {draw_buf_size};
      const VkDeviceSize one_stride[1] = {16};
      const VkViewport vps[2] = {
         {.x = 10.0f, .y = 100.0f, .width = 40.0f, .height = -60.0f,
          .minDepth = 0.0f, .maxDepth = 1.0f},
         {.x = 50.0f, .y = 20.0f, .width = 14.0f, .height = 44.0f,
          .minDepth = 0.0f, .maxDepth = 1.0f},
      };
      const VkRect2D scs[2] = {
         {.offset = {10, 10}, .extent = {30, 30}},
         {.offset = {40, 40}, .extent = {24, 24}},
      };
      const float blend[4] = {0.5f, 0.5f, 0.5f, 0.5f};
      void *cmdbuf = acquire_cmdbuf(
         ldev, gfx_pool,
         "command buffer acquired for the input-assembly rejections");

      if (cmdbuf != NULL) {
         CHECK(panvk_d3d12_internal_cmd_bind_vertex_buffers(
                  NULL, cmdbuf, 0, 1, one_vb, one_offset, one_size,
                  one_stride) == VK_ERROR_INITIALIZATION_FAILED,
               "bind vertex buffers rejects a null device");
         CHECK(panvk_d3d12_internal_cmd_bind_vertex_buffers(
                  ldev, NULL, 0, 1, one_vb, one_offset, one_size,
                  one_stride) == VK_ERROR_INITIALIZATION_FAILED,
               "bind vertex buffers rejects a null command buffer");
         CHECK(panvk_d3d12_internal_cmd_bind_vertex_buffers(
                  ldev, cmdbuf, 0, 0, one_vb, one_offset, one_size,
                  one_stride) == VK_ERROR_INITIALIZATION_FAILED,
               "bind vertex buffers rejects a zero count");
         CHECK(panvk_d3d12_internal_cmd_bind_vertex_buffers(
                  ldev, cmdbuf, 0, 1, NULL, one_offset, one_size,
                  one_stride) == VK_ERROR_INITIALIZATION_FAILED,
               "bind vertex buffers rejects a null buffer array");
         /* 上限取物理设备报告的 maxVertexInputBindings（经图形能力查询读，
          * v9 起 32，见 PanVK 的 MAX_VBS）：第一个绑定号等于上限时越界。 */
         {
            struct panvk_d3d12_gfx_caps caps;

            memset(&caps, 0, sizeof(caps));
            CHECK(panvk_d3d12_internal_gfx_caps(ldev, &caps) &&
                     caps.max_vertex_input_bindings == 32,
                  "the device reports 32 vertex input bindings");
            CHECK(panvk_d3d12_internal_cmd_bind_vertex_buffers(
                     ldev, cmdbuf, caps.max_vertex_input_bindings, 1, one_vb,
                     one_offset, one_size,
                     one_stride) == VK_ERROR_INITIALIZATION_FAILED,
                  "bind vertex buffers rejects a first binding past the "
                  "device limit");
         }

         CHECK(panvk_d3d12_internal_cmd_bind_index_buffer(
                  NULL, cmdbuf, draw_ib, 0, draw_buf_size,
                  VK_INDEX_TYPE_UINT16) == VK_ERROR_INITIALIZATION_FAILED,
               "bind index buffer rejects a null device");
         CHECK(panvk_d3d12_internal_cmd_bind_index_buffer(
                  ldev, NULL, draw_ib, 0, draw_buf_size,
                  VK_INDEX_TYPE_UINT16) == VK_ERROR_INITIALIZATION_FAILED,
               "bind index buffer rejects a null command buffer");
         /* 索引类型与大小、视口的取值由前端换算与合法化，PanVK 入口只核空指
          * 针、个数与容量（panvk_d3d12_draw.c 的文件头注释），不再有取值
          * 的拒绝用例。 */

         CHECK(panvk_d3d12_internal_cmd_set_topology(
                  NULL, cmdbuf, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
                  VK_TRUE) == VK_ERROR_INITIALIZATION_FAILED,
               "set topology rejects a null device");
         CHECK(panvk_d3d12_internal_cmd_set_topology(
                  ldev, NULL, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
                  VK_TRUE) == VK_ERROR_INITIALIZATION_FAILED,
               "set topology rejects a null command buffer");
         CHECK(panvk_d3d12_internal_cmd_set_topology(
                  ldev, cmdbuf, (VkPrimitiveTopology)0xffffffffu, VK_TRUE) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set topology rejects a topology outside the enum");

         CHECK(panvk_d3d12_internal_cmd_set_viewports(
                  NULL, cmdbuf, 2, vps) == VK_ERROR_INITIALIZATION_FAILED,
               "set viewports rejects a null device");
         CHECK(panvk_d3d12_internal_cmd_set_viewports(
                  ldev, NULL, 2, vps) == VK_ERROR_INITIALIZATION_FAILED,
               "set viewports rejects a null command buffer");
         CHECK(panvk_d3d12_internal_cmd_set_viewports(ldev, cmdbuf, 0, vps) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set viewports rejects a zero count");
         CHECK(panvk_d3d12_internal_cmd_set_viewports(
                  ldev, cmdbuf, 2, NULL) == VK_ERROR_INITIALIZATION_FAILED,
               "set viewports rejects a null array");
         CHECK(panvk_d3d12_internal_cmd_set_viewports(ldev, cmdbuf, 17, vps) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set viewports rejects seventeen viewports");

         CHECK(panvk_d3d12_internal_cmd_set_scissors(
                  NULL, cmdbuf, 2, scs) == VK_ERROR_INITIALIZATION_FAILED,
               "set scissors rejects a null device");
         CHECK(panvk_d3d12_internal_cmd_set_scissors(
                  ldev, NULL, 2, scs) == VK_ERROR_INITIALIZATION_FAILED,
               "set scissors rejects a null command buffer");
         CHECK(panvk_d3d12_internal_cmd_set_scissors(ldev, cmdbuf, 0, scs) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set scissors rejects a zero count");
         CHECK(panvk_d3d12_internal_cmd_set_scissors(ldev, cmdbuf, 2, NULL) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set scissors rejects a null array");
         CHECK(panvk_d3d12_internal_cmd_set_scissors(ldev, cmdbuf, 17, scs) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set scissors rejects seventeen scissors");

         CHECK(panvk_d3d12_internal_cmd_set_blend_constants(
                  NULL, cmdbuf, blend) == VK_ERROR_INITIALIZATION_FAILED,
               "set blend constants rejects a null device");
         CHECK(panvk_d3d12_internal_cmd_set_blend_constants(
                  ldev, NULL, blend) == VK_ERROR_INITIALIZATION_FAILED,
               "set blend constants rejects a null command buffer");
         CHECK(panvk_d3d12_internal_cmd_set_blend_constants(
                  ldev, cmdbuf, NULL) == VK_ERROR_INITIALIZATION_FAILED,
               "set blend constants rejects a null array");

         CHECK(panvk_d3d12_internal_cmd_set_stencil_reference(NULL, cmdbuf, 3,
                                                              3) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set stencil reference rejects a null device");
         CHECK(panvk_d3d12_internal_cmd_set_stencil_reference(ldev, NULL, 3,
                                                              3) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set stencil reference rejects a null command buffer");

         CHECK(panvk_d3d12_internal_cmd_set_depth_bias(
                  NULL, cmdbuf, VK_FALSE, 0.0f, 0.0f, 0.0f) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set depth bias rejects a null device");
         CHECK(panvk_d3d12_internal_cmd_set_depth_bias(
                  ldev, NULL, VK_FALSE, 0.0f, 0.0f, 0.0f) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set depth bias rejects a null command buffer");

         CHECK(panvk_d3d12_internal_cmd_set_depth_stencil_write(
                  NULL, cmdbuf, VK_FALSE, 0) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set depth-stencil write rejects a null device");
         CHECK(panvk_d3d12_internal_cmd_set_depth_stencil_write(
                  ldev, NULL, VK_FALSE, 0) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "set depth-stencil write rejects a null command buffer");

         CHECK(panvk_d3d12_internal_cmd_draw(NULL, cmdbuf, 3, 1, 0, 0) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "draw rejects a null device");
         CHECK(panvk_d3d12_internal_cmd_draw(ldev, NULL, 3, 1, 0, 0) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "draw rejects a null command buffer");

         CHECK(panvk_d3d12_internal_cmd_draw_indexed(NULL, cmdbuf, 6, 1, 0, 0,
                                                     0) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "draw indexed rejects a null device");
         CHECK(panvk_d3d12_internal_cmd_draw_indexed(ldev, NULL, 6, 1, 0, 0,
                                                     0) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "draw indexed rejects a null command buffer");

         CHECK(panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf) == VK_SUCCESS,
               "the command buffer still ends after the input-assembly "
               "rejections");
      }
   }

   /* 改写顶点属性的格式与字节偏移：在两属性的图形状态（draw_gfx_vaf_vi：位置
    * 号 0 是 R32G32B32_SFLOAT 偏移 0、位置号 1 是 R32G32_SFLOAT 偏移 12、都绑
    * 在绑定 0）上把位置号 1 的格式改成 R32G32B32A32_SFLOAT、偏移改成 0 并读回
    * （属性的有效掩码仍是两位的 0x3，位置号 0 不变），再改回 R32G32_SFLOAT 与
    * 偏移 12 读回；拒绝四种各一次：空偏移数组、掩码含有效掩码之外的位置号 5、
    * 格式是 VK_FORMAT_UNDEFINED、掩码为 0，各写一行原因且读回不变。之后在通道
    * 内绑顶点缓冲、录一次绘制并结束命令缓冲：改写置了顶点输入的脏位，绘制路径
    * 按改后的格式与偏移重建顶点着色器的驱动集，录制不得断言失败。 */
   if (gfx_pool != NULL && vs_tri != NULL && ps_tri != NULL &&
       color.view != VK_NULL_HANDLE && draw_vb != VK_NULL_HANDLE) {
      /* 按位置号下标的格式与偏移数组：改写只看掩码里的位置号，掩码之外的项不读
       * （这里仍写上，数组不留没交代的项）。 */
      const VkFormat vaf_formats[32] = {
         [0] = VK_FORMAT_R32G32B32_SFLOAT,
         [1] = VK_FORMAT_R32G32B32A32_SFLOAT,
      };
      const uint32_t vaf_offsets_zero[32] = {
         [0] = 0,
         [1] = 0,
      };
      const VkFormat vaf_back_formats[32] = {
         [0] = VK_FORMAT_R32G32B32_SFLOAT,
         [1] = VK_FORMAT_R32G32_SFLOAT,
      };
      const uint32_t vaf_back_offsets[32] = {
         [0] = 0,
         [1] = 12,
      };
      const VkBuffer vaf_vbs[1] = {draw_vb};
      const VkDeviceSize vaf_offsets[1] = {0};
      const VkDeviceSize vaf_sizes[1] = {draw_buf_size};
      const VkDeviceSize vaf_strides[1] = {20};
      VkGraphicsPipelineCreateInfo vaf_info = draw_gfx_info_color;
      void *cmdbuf = acquire_cmdbuf(
         ldev, gfx_pool, "command buffer acquired for the attribute-format "
                         "rewrite case");

      if (cmdbuf != NULL) {
         struct panvk_d3d12_gfx_state_info got;
         /* 掩码之外的项不读：全 0（VK_FORMAT_UNDEFINED）即可，位置号 5 的
          * 拒绝给一个非空格式，位置号 1 的拒绝保持 UNDEFINED。 */
         VkFormat vaf_bad[32] = {0};
         uint32_t vaf_bad_offsets[32] = {0};

         vaf_info.pVertexInputState = &draw_gfx_vaf_vi;

         CHECK(panvk_d3d12_internal_cmd_bind_gfx_shaders(ldev, cmdbuf, vs_tri,
                                                         NULL, NULL, NULL, NULL,
                                                         NULL,
                                                         ps_tri) ==
                  VK_SUCCESS,
               "attribute formats: the vertex and fragment shaders bound");
         CHECK(panvk_d3d12_internal_cmd_set_gfx_state(ldev, cmdbuf,
                                                      &vaf_info) == VK_SUCCESS,
               "attribute formats: the two-attribute graphics state set");

         CHECK(panvk_d3d12_internal_cmd_set_vertex_attribute_formats(
                  ldev, cmdbuf, 1u << 1, vaf_formats, vaf_offsets_zero) ==
                  VK_SUCCESS,
               "attribute formats: location 1 rewritten to "
               "R32G32B32A32_SFLOAT at offset 0");
         CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, cmdbuf,
                                                           &got),
               "attribute formats: the state reads back after the rewrite");
         CHECK(got.vi_attributes_valid == 0x3u &&
                  got.vi_formats[1] == VK_FORMAT_R32G32B32A32_SFLOAT &&
                  got.vi_formats[1] == 109 && got.vi_offsets[1] == 0 &&
                  got.vi_formats[0] == VK_FORMAT_R32G32B32_SFLOAT &&
                  got.vi_formats[0] == 106 && got.vi_offsets[0] == 0,
               "attribute formats: valid mask 0x3 with location 1 at 109 "
               "offset 0 and location 0 at 106 offset 0");

         CHECK(panvk_d3d12_internal_cmd_set_vertex_attribute_formats(
                  ldev, cmdbuf, 1u << 1, vaf_back_formats, vaf_back_offsets) ==
                  VK_SUCCESS,
               "attribute formats: location 1 rewritten back to "
               "R32G32_SFLOAT at offset 12");
         CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, cmdbuf,
                                                           &got) &&
                  got.vi_attributes_valid == 0x3u &&
                  got.vi_formats[1] == VK_FORMAT_R32G32_SFLOAT &&
                  got.vi_formats[1] == 103 && got.vi_offsets[1] == 12,
               "attribute formats: location 1 reads back 103 offset 12 after "
               "the rewrite back");

         /* 拒绝都发生在改写之前：四种各拒一次，读回的掩码、格式与偏移不变。 */
         CHECK(panvk_d3d12_internal_cmd_set_vertex_attribute_formats(
                  ldev, cmdbuf, 1u << 1, vaf_formats, NULL) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "attribute formats: rejects a null offset array");
         vaf_bad[5] = VK_FORMAT_R8_UNORM;
         CHECK(panvk_d3d12_internal_cmd_set_vertex_attribute_formats(
                  ldev, cmdbuf, 1u << 5, vaf_bad, vaf_bad_offsets) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "attribute formats: rejects a location outside the valid mask");
         CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, cmdbuf,
                                                           &got) &&
                  got.vi_attributes_valid == 0x3u &&
                  got.vi_formats[1] == VK_FORMAT_R32G32_SFLOAT &&
                  got.vi_offsets[1] == 12 &&
                  got.vi_formats[0] == VK_FORMAT_R32G32B32_SFLOAT,
               "attribute formats: the read-back is unchanged after the "
               "invalid-location rejection");

         CHECK(panvk_d3d12_internal_cmd_set_vertex_attribute_formats(
                  ldev, cmdbuf, 1u << 1, vaf_bad, vaf_bad_offsets) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "attribute formats: rejects VK_FORMAT_UNDEFINED");
         CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, cmdbuf,
                                                           &got) &&
                  got.vi_attributes_valid == 0x3u &&
                  got.vi_formats[1] == VK_FORMAT_R32G32_SFLOAT &&
                  got.vi_offsets[1] == 12,
               "attribute formats: the read-back is unchanged after the "
               "undefined-format rejection");

         CHECK(panvk_d3d12_internal_cmd_set_vertex_attribute_formats(
                  ldev, cmdbuf, 0, vaf_bad, vaf_bad_offsets) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "attribute formats: rejects a zero location mask");
         CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, cmdbuf,
                                                           &got) &&
                  got.vi_attributes_valid == 0x3u &&
                  got.vi_formats[1] == VK_FORMAT_R32G32_SFLOAT &&
                  got.vi_offsets[1] == 12,
               "attribute formats: the read-back is unchanged after the "
               "zero-mask rejection");

         {
            const VkRenderingAttachmentInfo vaf_color_att = {
               .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
               .imageView = color.view,
               .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
               .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
               .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            };
            const VkRenderingInfo vaf_render = {
               .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
               .renderArea = {.extent = {DRAW_WIDTH, DRAW_HEIGHT}},
               .layerCount = 1,
               .colorAttachmentCount = 1,
               .pColorAttachments = &vaf_color_att,
            };

            CHECK(panvk_d3d12_internal_cmd_begin_rendering(
                     ldev, cmdbuf, &vaf_render) == VK_SUCCESS,
                  "attribute formats: channel opened");
            CHECK(panvk_d3d12_internal_cmd_bind_vertex_buffers(
                     ldev, cmdbuf, 0, 1, vaf_vbs, vaf_offsets, vaf_sizes,
                     vaf_strides) == VK_SUCCESS,
                  "attribute formats: the vertex buffer bound");
            CHECK(panvk_d3d12_internal_cmd_draw(ldev, cmdbuf, 3, 1, 0, 0) ==
                     VK_SUCCESS,
                  "attribute formats: the draw recorded with the rewritten "
                  "formats");
            CHECK(panvk_d3d12_internal_cmd_end_rendering(ldev, cmdbuf) ==
                     VK_SUCCESS,
                  "attribute formats: channel closed");
         }

         CHECK(panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf) == VK_SUCCESS,
               "attribute formats: command buffer ends");
      }
   }

   /* 设备级全零顶点缓冲与真后端未绑定槽/重绑录制：
    * 1. 全零缓冲入口拒绝空参数；建出后与真后端表配合录制两属性布局（槽 0 与槽 2，
    *    照开发板实测的 input_unbnd_vs 槽位与格式，槽 2 原元素偏移设大值 4096）。
    * 2. 槽 2 未绑定：经后端表改写位置号 1 为 R32G32B32A32_SFLOAT 与偏移 0，槽 2
    *    绑全零顶点缓冲（偏移 0、大小 64、步长 0）；读回动态状态与命令缓冲的
    *    state.gfx.vb.bufs[2]，确认 address 非 0、size >= 16、stride 为 0，不落入
    *    address == 0 && size == 0 的空描述符分支，随后录一次绘制不断言、不崩溃。
    * 3. 槽 2 重新绑上真实缓冲：恢复原格式 R32G32B32_SFLOAT 与原偏移 4096，绑回
    *    draw_vb（步长 12），读回核对后再录一次绘制并正常结束命令缓冲。 */
   if (gfx_pool != NULL && vs_tri != NULL && ps_tri != NULL &&
       color.view != VK_NULL_HANDLE && draw_vb != VK_NULL_HANDLE) {
      const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
      VkBuffer zero_vb = VK_NULL_HANDLE;

      CHECK(panvk_d3d12_internal_zero_vertex_buffer_create(NULL, &zero_vb) ==
               VK_ERROR_INITIALIZATION_FAILED &&
               panvk_d3d12_internal_zero_vertex_buffer_create(ldev, NULL) ==
                  VK_ERROR_INITIALIZATION_FAILED,
            "zero vertex buffer: rejects NULL device or output pointer");
      CHECK(panvk_d3d12_internal_zero_vertex_buffer_create(ldev, &zero_vb) ==
               VK_SUCCESS &&
               zero_vb != VK_NULL_HANDLE,
            "zero vertex buffer: allocated on the internal logical device");

      if (zero_vb != VK_NULL_HANDLE) {
         struct d3d12_device table_dev;
         struct d3d12_pipeline_gfx_info unbnd_info;
         const struct d3d12_draw_viewport vp = {
            .x = 0.0f,
            .y = (float)DRAW_HEIGHT,
            .width = (float)DRAW_WIDTH,
            .height = -(float)DRAW_HEIGHT,
            .min_depth = 0.0f,
            .max_depth = 1.0f,
         };
         const struct d3d12_draw_scissor sc = {
            .x = 0, .y = 0, .width = DRAW_WIDTH, .height = DRAW_HEIGHT};
         struct d3d12_draw_render_params rparams;
         const uint32_t zero_formats[32] = {
            [0] = (uint32_t)VK_FORMAT_R32G32B32_SFLOAT,
            [1] = (uint32_t)VK_FORMAT_R32G32B32A32_SFLOAT,
         };
         const uint32_t zero_offsets[32] = {[0] = 0, [1] = 0};
         const uint32_t restore_formats[32] = {
            [0] = (uint32_t)VK_FORMAT_R32G32B32_SFLOAT,
            [1] = (uint32_t)VK_FORMAT_R32G32B32_SFLOAT,
         };
         const uint32_t restore_offsets[32] = {[0] = 0, [1] = 4096};
         void *cmdbuf = acquire_cmdbuf(
            ldev, gfx_pool, "command buffer acquired for the unbound-slot "
                            "zero-buffer case");

         memset(&table_dev, 0, sizeof(table_dev));
         table_dev.logical_device = ldev;
         table_dev.zero_vertex_buffer = D3D12_PANVK_FROM_VK(zero_vb);

         table_info_vertex_pixel(&unbnd_info);
         unbnd_info.vertex_input.binding_count = 2;
         unbnd_info.vertex_input.bindings[0] =
            (VkVertexInputBindingDescription){
               .binding = 0,
               .stride = 12,
               .inputRate = VK_VERTEX_INPUT_RATE_VERTEX};
         unbnd_info.vertex_input.bindings[1] =
            (VkVertexInputBindingDescription){
               .binding = 2,
               .stride = 4108,
               .inputRate = VK_VERTEX_INPUT_RATE_VERTEX};
         unbnd_info.vertex_input.attribute_count = 2;
         unbnd_info.vertex_input.attributes[0] =
            (VkVertexInputAttributeDescription){
               .location = 0,
               .binding = 0,
               .format = VK_FORMAT_R32G32B32_SFLOAT,
               .offset = 0};
         unbnd_info.vertex_input.attributes[1] =
            (VkVertexInputAttributeDescription){
               .location = 1,
               .binding = 2,
               .format = VK_FORMAT_R32G32B32_SFLOAT,
               .offset = 4096};

         memset(&rparams, 0, sizeof(rparams));
         rparams.area_width = DRAW_WIDTH;
         rparams.area_height = DRAW_HEIGHT;
         rparams.layer_count = 1;
         rparams.color_count = 1;
         rparams.color[0].view = D3D12_PANVK_FROM_VK(color.view);
         rparams.color[0].load_op = D3D12_DRAW_LOAD_OP_LOAD;

         if (cmdbuf != NULL) {
            VK_FROM_HANDLE(panvk_cmd_buffer, panvk_cmd,
                           (VkCommandBuffer)cmdbuf);
            struct panvk_d3d12_gfx_state_info got;
            void *vb0 = D3D12_PANVK_FROM_VK(draw_vb);
            void *vb_zero = table_dev.zero_vertex_buffer;
            uint64_t off0 = 0;
            uint64_t size_vb = draw_buf_size;
            uint64_t size_zero = D3D12_ZERO_VERTEX_BUFFER_SIZE;
            uint64_t stride12 = 12;
            uint64_t stride0 = 0;

            CHECK(backend->cmd->cmd_begin_rendering(&table_dev, cmdbuf, &rparams) ==
                     S_OK,
                  "zero vertex buffer: rendering pass opened");
            CHECK(backend->cmd->cmd_bind_gfx_shaders(&table_dev, cmdbuf, vs_tri,
                                                NULL, NULL, NULL, NULL, NULL,
                                                ps_tri) == S_OK &&
                     backend->cmd->cmd_set_gfx_state(&table_dev, cmdbuf,
                                                &unbnd_info, 0) == S_OK,
                  "zero vertex buffer: graphics shaders and two-slot state set");
            CHECK(backend->cmd->cmd_set_topology(
                     &table_dev, cmdbuf,
                     (uint32_t)VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                     false) == S_OK &&
                     backend->cmd->cmd_set_viewports(&table_dev, cmdbuf, 1, &vp) ==
                        S_OK &&
                     backend->cmd->cmd_set_scissors(&table_dev, cmdbuf, 1, &sc) ==
                        S_OK &&
                     backend->cmd->cmd_set_depth_stencil_write(&table_dev, cmdbuf,
                                                          false, 0) == S_OK,
                  "zero vertex buffer: dynamic states set");

            /* 第 1 次绘制：槽 2 未绑定，改写格式为 109、偏移为 0，绑全零缓冲。 */
            CHECK(backend->cmd->cmd_set_vertex_attribute_formats(
                     &table_dev, cmdbuf, 1u << 1, zero_formats,
                     zero_offsets) == S_OK,
                  "zero vertex buffer: unbound slot 2 attribute rewritten");
            CHECK(backend->cmd->cmd_bind_vertex_buffers(
                     &table_dev, cmdbuf, 0, 1, &vb0, &off0, &size_vb,
                     &stride12) == S_OK &&
                     backend->cmd->cmd_bind_vertex_buffers(
                        &table_dev, cmdbuf, 2, 1, &vb_zero, &off0, &size_zero,
                        &stride0) == S_OK,
                  "zero vertex buffer: slot 0 bound to vb and slot 2 bound to "
                  "zero buffer");
            CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, cmdbuf,
                                                              &got) &&
                     got.vi_formats[1] == VK_FORMAT_R32G32B32A32_SFLOAT &&
                     got.vi_offsets[1] == 0 && got.vi_binding_strides[2] == 0,
                  "zero vertex buffer: dynamic VI has 4-component format, "
                  "offset 0 and stride 0");
            CHECK(panvk_cmd->state.gfx.vb.bufs[2].address != 0 &&
                     panvk_cmd->state.gfx.vb.bufs[2].size ==
                        D3D12_ZERO_VERTEX_BUFFER_SIZE &&
                     panvk_cmd->state.gfx.vb.bufs[2].size >= 16,
                  "zero vertex buffer: cmdbuf state.gfx.vb.bufs[2] has "
                  "non-zero address and size >= 16 (no NULL_DESCRIPTOR)");
            CHECK(backend->cmd->cmd_draw(&table_dev, cmdbuf, 3, 1, 0, 0) == S_OK,
                  "zero vertex buffer: unbound-slot draw recorded");

            /* 第 2 次绘制：槽 2 重新绑定，恢复原格式与原偏移 4096，绑真实缓冲。 */
            CHECK(backend->cmd->cmd_set_vertex_attribute_formats(
                     &table_dev, cmdbuf, 1u << 1, restore_formats,
                     restore_offsets) == S_OK &&
                     backend->cmd->cmd_bind_vertex_buffers(
                        &table_dev, cmdbuf, 2, 1, &vb0, &off0, &size_vb,
                        &stride12) == S_OK,
                  "zero vertex buffer: slot 2 rebound and format/offset "
                  "restored");
            CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, cmdbuf,
                                                              &got) &&
                     got.vi_formats[1] == VK_FORMAT_R32G32B32_SFLOAT &&
                     got.vi_offsets[1] == 4096 &&
                     got.vi_binding_strides[2] == 12 &&
                     panvk_cmd->state.gfx.vb.bufs[2].address ==
                        panvk_cmd->state.gfx.vb.bufs[0].address &&
                     panvk_cmd->state.gfx.vb.bufs[2].size == draw_buf_size,
                  "zero vertex buffer: rebound slot 2 reads back original "
                  "format, offset 4096, stride 12 and real buffer address");
            CHECK(backend->cmd->cmd_draw(&table_dev, cmdbuf, 3, 1, 0, 0) == S_OK &&
                     backend->cmd->cmd_end_rendering(&table_dev, cmdbuf) == S_OK &&
                     panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf) ==
                        VK_SUCCESS,
                  "zero vertex buffer: rebound draw recorded and command "
                  "buffer ends");
         }

         panvk_d3d12_internal_zero_vertex_buffer_destroy(ldev, zero_vb);
         panvk_d3d12_internal_zero_vertex_buffer_destroy(ldev, VK_NULL_HANDLE);
         panvk_d3d12_internal_zero_vertex_buffer_destroy(NULL, zero_vb);
      }
   }

   /* 开发板实测 input_oob 的真后端越界绘制与 v10 健壮访问特性核对：
    * 1. v10 物理设备报告 robustBufferAccess 为真、robustBufferAccess2 为假（PanVK
    *    仅在 PAN_ARCH >= 11 报告 robustBufferAccess2）；内部逻辑设备启用
    *    nullDescriptor，而 robustBufferAccess2 为假（robustBufferAccess 不在 77 项
    *    启用名单内，PanVK 对顶点输入越界仅由硬件 Buffer 描述符的 Size 拦截并返回全 0）。
    * 2. 按开发板实测的 input_oob 输入（单元素在槽 1、Format=6 R32G32B32_FLOAT、
    *    AlignedByteOffset=0、InputSlotClass=0、InstanceDataStepRate=0、
    *    InputRegister=0；两条输入签名为寄存器 0 用户条目与寄存器 1 的 SV_VertexID）
    *    翻出顶点输入状态，在槽 1 绑定 SizeInBytes=24、StrideInBytes=12 的真实缓冲，
    *    录制 DrawInstanced(4, 1, 0, 0)（后两个顶点越界）不断言、不崩溃；读回核对
    *    cmdbuf->state.gfx.vb.bufs[1].size == 24（非零真实地址、未绑全零缓冲）且动态
    *    属性格式保持 VK_FORMAT_R32G32B32_SFLOAT（槽已绑定，不触发未绑定槽格式替换）。 */
   if (gfx_pool != NULL && vs_tri != NULL && ps_tri != NULL &&
       color.view != VK_NULL_HANDLE && draw_vb != VK_NULL_HANDLE) {
      const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
      const D3D12DDIARG_INPUT_ELEMENT_DESC oob_elem = {
         .InputSlot = 1,
         .AlignedByteOffset = 0,
         .Format = (DXGI_FORMAT)6, /* DXGI_FORMAT_R32G32B32_FLOAT */
         .InputSlotClass = (D3D12DDI_INPUT_CLASSIFICATION)0,
         .InstanceDataStepRate = 0,
         .InputRegister = 0,
      };
      const D3D12DDIARG_SIGNATURE_ENTRY_0012 oob_sig[2] = {
         {
            .SystemValue = (D3D10_SB_NAME)0,
            .Register = 0,
            .Mask = 0xf,
            .RegisterComponentType = (D3D10_SB_REGISTER_COMPONENT_TYPE)3,
            .MinPrecision = (D3D11_SB_OPERAND_MIN_PRECISION)0,
         },
         {
            .SystemValue = (D3D10_SB_NAME)6, /* D3D10_SB_NAME_VERTEX_ID */
            .Register = 1,
            .Mask = 0x1,
            .RegisterComponentType = (D3D10_SB_REGISTER_COMPONENT_TYPE)1,
            .MinPrecision = (D3D11_SB_OPERAND_MIN_PRECISION)0,
         },
      };
      const struct d3d12_draw_viewport vp = {
         .x = 0.0f,
         .y = (float)DRAW_HEIGHT,
         .width = (float)DRAW_WIDTH,
         .height = -(float)DRAW_HEIGHT,
         .min_depth = 0.0f,
         .max_depth = 1.0f,
      };
      const struct d3d12_draw_scissor sc = {
         .x = 0, .y = 0, .width = DRAW_WIDTH, .height = DRAW_HEIGHT};
      struct d3d12_device table_dev;
      struct d3d12_gfx_caps gfx_caps;
      struct d3d12_pipeline_gfx_info oob_info;
      struct d3d12_draw_render_params rparams;
      void *cmdbuf;

      CHECK(ldev->vk.physical->supported_features.robustBufferAccess &&
               !ldev->vk.physical->supported_features.robustBufferAccess2,
            "vertex oob: v10 physical device reports robustBufferAccess=true "
            "and robustBufferAccess2=false");
      CHECK(ldev->vk.enabled_features.nullDescriptor &&
               !ldev->vk.enabled_features.robustBufferAccess2 &&
               !ldev->vk.enabled_features.robustBufferAccess,
            "vertex oob: v10 internal logical device has nullDescriptor=true "
            "and robustBufferAccess2=false (robustBufferAccess not on wishlist)");

      memset(&table_dev, 0, sizeof(table_dev));
      table_dev.logical_device = ldev;
      memset(&gfx_caps, 0, sizeof(gfx_caps));
      CHECK(backend->gfx_caps(&table_dev, &gfx_caps),
            "vertex oob: gfx_caps queried from the internal logical device");

      table_info_vertex_pixel(&oob_info);
      oob_info.point_topology = true;
      oob_info.topology_type = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT;
      CHECK(d3d12_vertex_input_translate(&oob_elem, 1, oob_sig, 2, NULL, 0x1u,
                                         &gfx_caps.vertex_input,
                                         &oob_info.vertex_input) == NULL &&
               oob_info.vertex_input.binding_count == 1 &&
               oob_info.vertex_input.bindings[0].binding == 1 &&
               oob_info.vertex_input.bindings[0].stride == 12 &&
               oob_info.vertex_input.attribute_count == 1 &&
               oob_info.vertex_input.attributes[0].location == 0 &&
               oob_info.vertex_input.attributes[0].binding == 1 &&
               oob_info.vertex_input.attributes[0].format ==
                  VK_FORMAT_R32G32B32_SFLOAT &&
               oob_info.vertex_input.attributes[0].offset == 0 &&
               oob_info.vertex_input.zero_binding ==
                  D3D12_VERTEX_INPUT_NO_ZERO_BINDING,
            "vertex oob: board input_oob layout translates to slot 1 stride 12 "
            "and VK_FORMAT_R32G32B32_SFLOAT without zero binding");

      memset(&rparams, 0, sizeof(rparams));
      rparams.area_width = DRAW_WIDTH;
      rparams.area_height = DRAW_HEIGHT;
      rparams.layer_count = 1;
      rparams.color_count = 1;
      rparams.color[0].view = D3D12_PANVK_FROM_VK(color.view);
      rparams.color[0].load_op = D3D12_DRAW_LOAD_OP_LOAD;

      cmdbuf = acquire_cmdbuf(ldev, gfx_pool,
                              "command buffer acquired for the board input_oob "
                              "out-of-bounds draw case");
      if (cmdbuf != NULL) {
         VK_FROM_HANDLE(panvk_cmd_buffer, panvk_cmd, (VkCommandBuffer)cmdbuf);
         const struct vk_dynamic_graphics_state *dyn =
            &panvk_cmd->vk.dynamic_graphics_state;
         struct panvk_d3d12_gfx_state_info got;
         void *vb1 = D3D12_PANVK_FROM_VK(draw_vb);
         uint64_t off0 = 0;
         uint64_t size24 = 24;
         uint64_t stride12 = 12;

         CHECK(backend->cmd->cmd_begin_rendering(&table_dev, cmdbuf, &rparams) ==
                  S_OK &&
                  backend->cmd->cmd_bind_gfx_shaders(&table_dev, cmdbuf, vs_tri,
                                                NULL, NULL, NULL, NULL, NULL,
                                                ps_tri) == S_OK &&
                  backend->cmd->cmd_set_gfx_state(&table_dev, cmdbuf,
                                             &oob_info, 0) == S_OK &&
                  backend->cmd->cmd_set_topology(
                     &table_dev, cmdbuf,
                     (uint32_t)VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
                     false) == S_OK &&
                  backend->cmd->cmd_set_viewports(&table_dev, cmdbuf, 1, &vp) ==
                     S_OK &&
                  backend->cmd->cmd_set_scissors(&table_dev, cmdbuf, 1, &sc) ==
                     S_OK &&
                  backend->cmd->cmd_set_depth_stencil_write(&table_dev, cmdbuf,
                                                       false, 0) == S_OK,
               "vertex oob: pass, shaders, board input_oob state and dynamic "
               "states set");
         CHECK(backend->cmd->cmd_bind_vertex_buffers(&table_dev, cmdbuf, 1, 1, &vb1,
                                                &off0, &size24,
                                                &stride12) == S_OK,
               "vertex oob: slot 1 bound with SizeInBytes=24 and "
               "StrideInBytes=12");
         CHECK(backend->cmd->cmd_draw(&table_dev, cmdbuf, 4, 1, 0, 0) == S_OK,
               "vertex oob: DrawInstanced(4, 1, 0, 0) recorded without "
               "assertion");
         CHECK(panvk_cmd->state.gfx.vb.bufs[1].address != 0 &&
                  panvk_cmd->state.gfx.vb.bufs[1].size == 24,
               "vertex oob: cmdbuf->state.gfx.vb.bufs[1] has non-zero address "
               "and exact size 24 (not zero buffer, no NULL_DESCRIPTOR)");
         CHECK(dyn->vi != NULL && dyn->vi->bindings_valid == (1u << 1) &&
                  dyn->vi->attributes_valid == (1u << 0) &&
                  dyn->vi->attributes[0].binding == 1 &&
                  dyn->vi->attributes[0].format == VK_FORMAT_R32G32B32_SFLOAT &&
                  dyn->vi->attributes[0].offset == 0 &&
                  dyn->vi_binding_strides[1] == 12 &&
                  panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, cmdbuf,
                                                              &got) &&
                  got.vi_formats[0] == VK_FORMAT_R32G32B32_SFLOAT &&
                  got.vi_offsets[0] == 0 && got.vi_binding_strides[1] == 12,
               "vertex oob: dyn->vi->attributes[0].format stays "
               "VK_FORMAT_R32G32B32_SFLOAT with offset 0 and stride 12");
         CHECK(backend->cmd->cmd_end_rendering(&table_dev, cmdbuf) == S_OK &&
                  panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf) == VK_SUCCESS,
               "vertex oob: rendering pass and command buffer end cleanly");
      }
   }

   /* 场景 10：纹理拷贝三项的 PanVK 一侧（D12-DRAW-TCOPY）。图像到缓冲、缓冲
    * 到图像、图像到图像各录一次；12 字节纹素格式（R32G32B32_SFLOAT）按行拆成
    * 四段再录一次（每段一行、行距 0 按图像宽度紧凑排布，缓冲偏移按对齐后的
    * 行距 1024 字节逐行递增）——拆行规则在前端（随后的拷贝），这里核 PanVK
    * 一侧收到的是四段、命令缓冲正常结束。不合法参数各一次：空指针、图像布局
    * 不是 GENERAL、aspect 两位、层数 0、区域个数 0 与区域数组为空。拒绝发生在
    * 录命令之前，同一张命令缓冲随后仍然结束。 */
   if (gfx_pool != NULL && color.image != VK_NULL_HANDLE &&
       copy_dst != VK_NULL_HANDLE && twelve != VK_NULL_HANDLE &&
       draw_vb != VK_NULL_HANDLE) {
      const VkBufferImageCopy2 one_region = {
         .sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2,
         .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                              .mipLevel = 0,
                              .baseArrayLayer = 0,
                              .layerCount = 1},
         .imageExtent = {DRAW_WIDTH, DRAW_HEIGHT, 1},
      };
      const VkCopyImageToBufferInfo2 to_buffer = {
         .sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2,
         .srcImage = color.image,
         .srcImageLayout = VK_IMAGE_LAYOUT_GENERAL,
         .dstBuffer = draw_vb,
         .regionCount = 1,
         .pRegions = &one_region,
      };
      const VkCopyBufferToImageInfo2 to_image = {
         .sType = VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2,
         .srcBuffer = draw_vb,
         .dstImage = color.image,
         .dstImageLayout = VK_IMAGE_LAYOUT_GENERAL,
         .regionCount = 1,
         .pRegions = &one_region,
      };
      const VkImageCopy2 image_region = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_COPY_2,
         .srcSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                            .layerCount = 1},
         .dstSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                            .layerCount = 1},
         .extent = {DRAW_WIDTH, DRAW_HEIGHT, 1},
      };
      const VkCopyImageInfo2 image_copy = {
         .sType = VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2,
         .srcImage = color.image,
         .srcImageLayout = VK_IMAGE_LAYOUT_GENERAL,
         .dstImage = copy_dst,
         .dstImageLayout = VK_IMAGE_LAYOUT_GENERAL,
         .regionCount = 1,
         .pRegions = &image_region,
      };
      VkBufferImageCopy2 twelve_rows[4];
      VkCopyImageToBufferInfo2 twelve_copy = {
         .sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2,
         .srcImage = twelve,
         .srcImageLayout = VK_IMAGE_LAYOUT_GENERAL,
         .dstBuffer = draw_vb,
         .regionCount = ARRAY_SIZE(twelve_rows),
         .pRegions = twelve_rows,
      };
      void *cmdbuf =
         acquire_cmdbuf(ldev, gfx_pool,
                        "command buffer acquired for the texture copy cases");

      for (uint32_t i = 0; i < ARRAY_SIZE(twelve_rows); i++) {
         twelve_rows[i] = (VkBufferImageCopy2){
            .sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2,
            .bufferOffset = (uint64_t)i * TCOPY_ROW_PITCH,
            .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                 .layerCount = 1},
            .imageOffset = {.y = (int32_t)i},
            .imageExtent = {TCOPY_WIDTH, 1, 1},
         };
      }

      if (cmdbuf != NULL) {
         CHECK(panvk_d3d12_internal_cmd_copy_image_to_buffer(ldev, cmdbuf,
                                                             &to_buffer) ==
                  VK_SUCCESS,
               "case 10: image to buffer recorded");
         CHECK(panvk_d3d12_internal_cmd_copy_buffer_to_image(ldev, cmdbuf,
                                                             &to_image) ==
                  VK_SUCCESS,
               "case 10: buffer to image recorded");
         CHECK(panvk_d3d12_internal_cmd_copy_image(ldev, cmdbuf, &image_copy) ==
                  VK_SUCCESS,
               "case 10: image to image recorded");
         CHECK(panvk_d3d12_internal_cmd_copy_image_to_buffer(
                  ldev, cmdbuf, &twelve_copy) == VK_SUCCESS,
               "case 10: four one-row segments of a 12-byte format recorded");

         /* 空指针与取值不合条件各一次。 */
         CHECK(panvk_d3d12_internal_cmd_copy_image_to_buffer(ldev, cmdbuf,
                                                             NULL) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "case 10: image to buffer rejects a null info");
         CHECK(panvk_d3d12_internal_cmd_copy_buffer_to_image(ldev, cmdbuf,
                                                             NULL) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "case 10: buffer to image rejects a null info");
         CHECK(panvk_d3d12_internal_cmd_copy_image(ldev, cmdbuf, NULL) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "case 10: image to image rejects a null info");
         {
            VkCopyImageToBufferInfo2 bad = to_buffer;

            bad.srcImage = VK_NULL_HANDLE;
            CHECK(panvk_d3d12_internal_cmd_copy_image_to_buffer(ldev, cmdbuf,
                                                                &bad) ==
                     VK_ERROR_INITIALIZATION_FAILED,
                  "case 10: image to buffer rejects a null source image");
            bad = to_buffer;
            bad.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            CHECK(panvk_d3d12_internal_cmd_copy_image_to_buffer(ldev, cmdbuf,
                                                                &bad) ==
                     VK_ERROR_INITIALIZATION_FAILED,
                  "case 10: image to buffer rejects a layout other than "
                  "GENERAL");
            bad = to_buffer;
            bad.srcImageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            CHECK(panvk_d3d12_internal_cmd_copy_image_to_buffer(ldev, cmdbuf,
                                                                &bad) ==
                     VK_ERROR_INITIALIZATION_FAILED,
                  "case 10: image to buffer rejects the undefined layout");
            bad = to_buffer;
            bad.regionCount = 0;
            CHECK(panvk_d3d12_internal_cmd_copy_image_to_buffer(ldev, cmdbuf,
                                                                &bad) ==
                     VK_ERROR_INITIALIZATION_FAILED,
                  "case 10: image to buffer rejects a zero region count");
            bad = to_buffer;
            bad.pRegions = NULL;
            CHECK(panvk_d3d12_internal_cmd_copy_image_to_buffer(ldev, cmdbuf,
                                                                &bad) ==
                     VK_ERROR_INITIALIZATION_FAILED,
                  "case 10: image to buffer rejects a null region array");
         }
         {
            VkBufferImageCopy2 bad_region = one_region;
            VkCopyBufferToImageInfo2 bad = to_image;

            bad_region.imageSubresource.aspectMask =
               VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
            bad.pRegions = &bad_region;
            CHECK(panvk_d3d12_internal_cmd_copy_buffer_to_image(ldev, cmdbuf,
                                                                &bad) ==
                     VK_ERROR_INITIALIZATION_FAILED,
                  "case 10: buffer to image rejects two aspect bits in a "
                  "region");
            bad_region = one_region;
            bad_region.imageSubresource.layerCount = 0;
            CHECK(panvk_d3d12_internal_cmd_copy_buffer_to_image(ldev, cmdbuf,
                                                                &bad) ==
                     VK_ERROR_INITIALIZATION_FAILED,
                  "case 10: buffer to image rejects a zero layer count");
            bad = to_image;
            bad.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            CHECK(panvk_d3d12_internal_cmd_copy_buffer_to_image(ldev, cmdbuf,
                                                                &bad) ==
                     VK_ERROR_INITIALIZATION_FAILED,
                  "case 10: buffer to image rejects a layout other than "
                  "GENERAL");
         }
         {
            VkImageCopy2 bad_region = image_region;
            VkCopyImageInfo2 bad = image_copy;

            bad_region.dstSubresource.aspectMask = 0;
            bad.pRegions = &bad_region;
            CHECK(panvk_d3d12_internal_cmd_copy_image(ldev, cmdbuf, &bad) ==
                     VK_ERROR_INITIALIZATION_FAILED,
                  "case 10: image to image rejects a zero destination aspect");
            bad = image_copy;
            bad.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            CHECK(panvk_d3d12_internal_cmd_copy_image(ldev, cmdbuf, &bad) ==
                     VK_ERROR_INITIALIZATION_FAILED,
                  "case 10: image to image rejects a destination layout other "
                  "than GENERAL");
         }

         CHECK(panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf) == VK_SUCCESS,
               "case 10: the command buffer ends after the texture copy cases");
      }
   }

   /* ===== 后端表与转接（D12-RT-PASS、D12-DRAW-DRAW 的后端表） ===== */

   /* 场景 7：经真的后端表（d3d12_device_backend_panvk）在假 kmod 设备建出的
    * 内部逻辑设备上走一遍。设备对象只填内部逻辑设备，与命令用例经后端表建
    * 池的写法一致（d3d12_cmd_panvk_cases.c）。渲染参数是一个颜色附件 LOAD 进
    * STORE 出加深度模板两面各占一个附件（模板面只读：换算按它取只读布局）、
    * Y 翻转形状的视口与倒折前的裁剪框按前端换算好的取值交。换算处的三类
    * 拒绝（渲染参数为空、颜色附件超过 8 槽、索引大小表外）发生在录命令之前，
    * 同一张命令缓冲随后仍然走完整的一遍。挂载条件在走完一遍之后核：模板
    * 平面上的视图配两面 attach 一假一真，只挂模板一面。绘制前经后端表的绑
    * 图形两段与设图形状态把着色器与状态交给命令缓冲（PanVK 一侧的绘制入口
    * 按前端已拒为前提，不核管线状态，没有管线状态就画会解引用空指针）。 */
   if (gfx_pool != NULL && vs_tri != NULL && ps_tri != NULL &&
       color.view != VK_NULL_HANDLE && depth.view != VK_NULL_HANDLE &&
       draw_vb != VK_NULL_HANDLE && draw_ib != VK_NULL_HANDLE) {
      extern const struct d3d12_device_backend d3d12_device_backend_panvk;
      const struct d3d12_device_backend *backend =
         &d3d12_device_backend_panvk;
      const struct d3d12_draw_render_params render = {
         .color = {
            {.view = (void *)color.view, .load_op = D3D12_DRAW_LOAD_OP_LOAD,
             .clear_value = {0.0f, 0.0f, 0.0f, 0.0f}},
         },
         .color_count = 1,
         .depth_stencil_view = (void *)depth.view,
         .depth = {.attach = true, .read_only = false,
                   .load_op = D3D12_DRAW_LOAD_OP_LOAD, .clear_depth = 0.5f},
         .stencil = {.attach = true, .read_only = true,
                     .load_op = D3D12_DRAW_LOAD_OP_LOAD, .clear_stencil = 1},
         .area_width = DRAW_WIDTH,
         .area_height = DRAW_HEIGHT,
         .layer_count = 1,
      };
      const struct d3d12_draw_clear_attachment clears[1] = {{
         .aspects = D3D12_IMAGE_ASPECT_COLOR,
         .color_attachment = 0,
         .color = {0.0f, 0.0f, 1.0f, 1.0f},
      }};
      const struct d3d12_draw_clear_rect clear_rects[2] = {
         {.width = DRAW_WIDTH / 2, .height = DRAW_HEIGHT / 2, .layer_count = 1},
         {.x = DRAW_WIDTH / 2, .y = DRAW_HEIGHT / 2,
          .width = DRAW_WIDTH / 2, .height = DRAW_HEIGHT / 2, .layer_count = 1},
      };
      const void *table_vbs[2] = {D3D12_PANVK_FROM_VK(draw_vb), NULL};
      const uint64_t table_offsets[2] = {0, 0};
      const uint64_t table_sizes[2] = {draw_buf_size, 0};
      const uint64_t table_strides[2] = {16, 0};
      const struct d3d12_draw_viewport table_viewports[1] = {{
         .x = 0.0f, .y = 64.0f, .width = 64.0f, .height = -64.0f,
         .min_depth = 0.0f, .max_depth = 1.0f,
      }};
      const struct d3d12_draw_scissor table_scissors[1] = {{
         .width = DRAW_WIDTH, .height = DRAW_HEIGHT,
      }};
      const float table_blend[4] = {1.0f, 1.0f, 1.0f, 1.0f};
      struct d3d12_device table_dev = { 0 };
      struct d3d12_device table_no_logical = { 0 };
      void *table_pool = NULL;
      void *table_cmdbuf = NULL;
      HRESULT hr;

      printf("  -- D12-RT-PASS / D12-DRAW-DRAW backend table (panvk) --\n");

      /* 设备或内部逻辑设备为空：十七个有返回值的入口各拒绝一次并返回
       * E_FAIL，原因由转接写出（走丢弃钩子，不进真实日志文件）。 */
      hr = backend->cmd->cmd_begin_rendering(NULL, NULL, &render);
      CHECK(hr == E_FAIL, "backend cmd_begin_rendering rejects a NULL device");
      hr = backend->cmd->cmd_end_rendering(&table_no_logical, NULL);
      CHECK(hr == E_FAIL,
            "backend cmd_end_rendering rejects a device without a logical "
            "device");
      hr = backend->cmd->cmd_clear_attachments(&table_no_logical, NULL, 1, clears,
                                          1, clear_rects);
      CHECK(hr == E_FAIL,
            "backend cmd_clear_attachments rejects a device without a "
            "logical device");
      hr = backend->cmd->cmd_bind_vertex_buffers(&table_no_logical, NULL, 0, 1,
                                            (void *const *)table_vbs,
                                            table_offsets, table_sizes,
                                            table_strides);
      CHECK(hr == E_FAIL,
            "backend cmd_bind_vertex_buffers rejects a device without a "
            "logical device");
      hr = backend->cmd->cmd_bind_index_buffer(&table_no_logical, NULL,
                                          (void *)draw_ib, 0, draw_buf_size,
                                          D3D12_DRAW_INDEX_TYPE_UINT16);
      CHECK(hr == E_FAIL,
            "backend cmd_bind_index_buffer rejects a device without a "
            "logical device");
      hr = backend->cmd->cmd_set_topology(&table_no_logical, NULL,
                                     VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                                     false);
      CHECK(hr == E_FAIL,
            "backend cmd_set_topology rejects a device without a logical "
            "device");
      hr = backend->cmd->cmd_set_viewports(&table_no_logical, NULL, 1,
                                      table_viewports);
      CHECK(hr == E_FAIL,
            "backend cmd_set_viewports rejects a device without a logical "
            "device");
      hr = backend->cmd->cmd_set_scissors(&table_no_logical, NULL, 1,
                                     table_scissors);
      CHECK(hr == E_FAIL,
            "backend cmd_set_scissors rejects a device without a logical "
            "device");
      hr = backend->cmd->cmd_set_blend_constants(&table_no_logical, NULL,
                                            table_blend);
      CHECK(hr == E_FAIL,
            "backend cmd_set_blend_constants rejects a device without a "
            "logical device");
      hr = backend->cmd->cmd_set_stencil_reference(&table_no_logical, NULL, 3, 3);
      CHECK(hr == E_FAIL,
            "backend cmd_set_stencil_reference rejects a device without a "
            "logical device");
      hr = backend->cmd->cmd_set_depth_stencil_write(&table_no_logical, NULL, true,
                                                0xffu);
      CHECK(hr == E_FAIL,
            "backend cmd_set_depth_stencil_write rejects a device without a "
            "logical device");
      hr = backend->cmd->cmd_draw(&table_no_logical, NULL, 3, 1, 0, 0);
      CHECK(hr == E_FAIL,
            "backend cmd_draw rejects a device without a logical device");
      hr = backend->cmd->cmd_draw_indexed(&table_no_logical, NULL, 6, 1, 0, 0, 0);
      CHECK(hr == E_FAIL,
            "backend cmd_draw_indexed rejects a device without a logical "
            "device");
      hr = backend->cmd->cmd_bind_gfx_shaders(&table_no_logical, NULL, NULL, NULL,
                                         NULL, NULL, NULL, NULL, NULL);
      CHECK(hr == E_FAIL,
            "backend cmd_bind_gfx_shaders rejects a device without a logical "
            "device");
      hr = backend->cmd->cmd_set_gfx_state(&table_no_logical, NULL, NULL, 0);
      CHECK(hr == E_FAIL,
            "backend cmd_set_gfx_state rejects a device without a logical "
            "device");
      hr = backend->cmd->cmd_set_predicate(&table_no_logical, NULL, NULL, 0, false);
      CHECK(hr == E_FAIL,
            "backend cmd_set_predicate rejects a device without a logical "
            "device");
      hr = backend->cmd->cmd_draw_indirect(NULL, NULL, true, NULL, 0, NULL, 0, 1, 20);
      CHECK(hr == E_FAIL, "backend cmd_draw_indirect rejects a NULL device");
      hr = backend->cmd->cmd_draw_indirect(&table_no_logical, NULL, false, NULL, 0,
                                      NULL, 0, 1, 16);
      CHECK(hr == E_FAIL,
            "backend cmd_draw_indirect rejects a device without a logical "
            "device");

      /* 设备检查的去重按入口计：内存、命令两节的三个入口（单测之前没有在缺
       * 逻辑设备时调用过）各拒两次，每个入口写一行，共三行；同一入口的第二次
       * 只计数。先清空日志模块的去重登记表：之前各用例的登记可能已占满
       * 登记表，占满之后每次都写行。 */
      {
         unsigned device_lines = 0;

         d3d12_log_reset_for_test();
         d3d12_log_set_sink(draw_gfx_log_count_no_device, &device_lines);
         for (unsigned round = 0; round < 2; round++) {
            CHECK(backend->memory_unmap(&table_no_logical, NULL) == E_FAIL,
                  "backend memory_unmap rejects a device without a logical "
                  "device");
            CHECK(backend->memory_reclaim(&table_no_logical, NULL) == E_FAIL,
                  "backend memory_reclaim rejects a device without a "
                  "logical device");
            CHECK(backend->cmd->cmd_dispatch_indirect(&table_no_logical, NULL, NULL,
                                                 0) == E_FAIL,
                  "backend cmd_dispatch_indirect rejects a device without a "
                  "logical device");
         }
         d3d12_log_set_sink(draw_gfx_log_discard, NULL);
         CHECK(device_lines == 3,
               "the missing-device line is written once per entry (three "
               "entries rejected twice give three lines)");
      }

      /* 走一遍：开通道、清两个矩形、绑顶点与索引缓冲、设拓扑、视口、裁剪
       * 框、混合系数、模板参考值、写入、两类绘制、结束通道、结束命令缓冲。
       * 命令缓冲经命令一节的入口取用与结束（真后端表自己的取用入口）。 */
      table_dev.logical_device = ldev;
      hr = backend->cmd->cmd_pool_create(&table_dev, &table_pool);
      CHECK(hr == S_OK && table_pool != NULL,
            "backend cmd_pool_create built a pool for the draw walkthrough");
      if (hr == S_OK && table_pool != NULL) {
         hr = backend->cmd->cmdbuf_acquire(&table_dev, table_pool, NULL,
                                      &table_cmdbuf);
         CHECK(hr == S_OK && table_cmdbuf != NULL,
               "backend cmdbuf_acquire handed out a command buffer");
      }
      if (table_cmdbuf != NULL) {
         /* 换算处的三类拒绝：渲染参数为空、颜色附件超过 8 槽、索引大小表外
          * （两个表外取值 2 与 0xFFFFFFFF 各输一遍）。都发生在录命令之前，
          * 同一张命令缓冲随后仍然走下面的完整一遍。 */
         const struct d3d12_draw_render_params too_many_colors = {
            .color_count = 9,
         };

         hr = backend->cmd->cmd_begin_rendering(&table_dev, table_cmdbuf, NULL);
         CHECK(hr == E_FAIL,
               "backend cmd_begin_rendering rejects null render params");
         hr = backend->cmd->cmd_begin_rendering(&table_dev, table_cmdbuf,
                                           &too_many_colors);
         CHECK(hr == E_FAIL,
               "backend cmd_begin_rendering rejects nine color attachments");
         hr = backend->cmd->cmd_bind_index_buffer(&table_dev, table_cmdbuf,
                                             (void *)draw_ib, 0,
                                             draw_buf_size, 2);
         CHECK(hr == E_FAIL,
               "backend cmd_bind_index_buffer rejects the out-of-table index "
               "type 2");
         hr = backend->cmd->cmd_bind_index_buffer(&table_dev, table_cmdbuf,
                                             (void *)draw_ib, 0,
                                             draw_buf_size, 0xffffffffu);
         CHECK(hr == E_FAIL,
               "backend cmd_bind_index_buffer rejects the out-of-table index "
               "type 0xffffffff");

         CHECK(backend->cmd->cmd_bind_gfx_shaders(&table_dev, table_cmdbuf, vs_tri,
                                             NULL, NULL, NULL, NULL, NULL,
                                             ps_tri) == S_OK,
               "walkthrough: the shaders bound via the backend table");
         /* 摘要与第二组相同（顶点加像素：三角形、一个 R8G8B8A8_UNORM、背面
          * 剔除、深度测试开）。 */
         {
            struct d3d12_pipeline_gfx_info walk_info;

            table_info_vertex_pixel(&walk_info);
            CHECK(backend->cmd->cmd_set_gfx_state(&table_dev, table_cmdbuf,
                                             &walk_info, 0) == S_OK,
                  "walkthrough: the pipeline state set via the backend table");
         }
         hr = backend->cmd->cmd_begin_rendering(&table_dev, table_cmdbuf, &render);
         CHECK(hr == S_OK, "backend cmd_begin_rendering opened the channel");
         hr = backend->cmd->cmd_clear_attachments(&table_dev, table_cmdbuf, 1,
                                             clears, 2, clear_rects);
         CHECK(hr == S_OK,
               "backend cmd_clear_attachments cleared inside the channel");
         hr = backend->cmd->cmd_bind_vertex_buffers(
            &table_dev, table_cmdbuf, 0, 2, (void *const *)table_vbs,
            table_offsets, table_sizes, table_strides);
         CHECK(hr == S_OK, "backend cmd_bind_vertex_buffers recorded the binds");
         /* 句柄数组逐个换算到 32 项的局部数组：前端的调用（d3d12_cmd_draw.c 的
          * 刷新段）每次只交一个槽，33 个超出 D3D12 的槽数，转接写原因拒绝，
          * 不交给 PanVK。 */
         {
            void *many_vbs[33] = {0};
            uint64_t many_zero[33] = {0};

            hr = backend->cmd->cmd_bind_vertex_buffers(
               &table_dev, table_cmdbuf, 0, 33, many_vbs, many_zero,
               many_zero, many_zero);
            CHECK(hr == E_FAIL,
                  "backend cmd_bind_vertex_buffers rejects 33 vertex buffers "
                  "(more than the 32 D3D12 slots)");
         }
         hr = backend->cmd->cmd_bind_index_buffer(
            &table_dev, table_cmdbuf, (void *)draw_ib, 0, draw_buf_size,
            D3D12_DRAW_INDEX_TYPE_UINT16);
         CHECK(hr == S_OK, "backend cmd_bind_index_buffer recorded the bind");
         hr = backend->cmd->cmd_set_topology(&table_dev, table_cmdbuf,
                                        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
                                        true);
         CHECK(hr == S_OK, "backend cmd_set_topology recorded the topology");
         hr = backend->cmd->cmd_set_viewports(&table_dev, table_cmdbuf, 1,
                                         table_viewports);
         CHECK(hr == S_OK, "backend cmd_set_viewports recorded the viewport");
         hr = backend->cmd->cmd_set_scissors(&table_dev, table_cmdbuf, 1,
                                        table_scissors);
         CHECK(hr == S_OK, "backend cmd_set_scissors recorded the scissor");
         hr = backend->cmd->cmd_set_blend_constants(&table_dev, table_cmdbuf,
                                               table_blend);
         CHECK(hr == S_OK,
               "backend cmd_set_blend_constants recorded the constants");
         hr = backend->cmd->cmd_set_stencil_reference(&table_dev, table_cmdbuf, 3,
                                                 3);
         CHECK(hr == S_OK,
               "backend cmd_set_stencil_reference recorded the reference");
         hr = backend->cmd->cmd_set_depth_bias(&table_dev, table_cmdbuf, true, 2.0f,
                                          0.25f, 1.5f);
         CHECK(hr == S_OK,
               "backend cmd_set_depth_bias recorded the bias");
         hr = backend->cmd->cmd_set_depth_stencil_write(&table_dev, table_cmdbuf,
                                                   false, 0);
         CHECK(hr == S_OK,
               "backend cmd_set_depth_stencil_write recorded the write");
         hr = backend->cmd->cmd_draw(&table_dev, table_cmdbuf, 3, 1, 0, 0);
         CHECK(hr == S_OK, "backend cmd_draw recorded the draw");
         hr = backend->cmd->cmd_draw_indexed(&table_dev, table_cmdbuf, 6, 1, 0, 0,
                                        0);
         CHECK(hr == S_OK, "backend cmd_draw_indexed recorded the draw");
         /* 画后读回的深度偏移四项与交下去的一致（真后端：设状态入口要求的
          * 十二项动态状态合成之后，深度偏移是命令缓冲的动态状态）。 */
         {
            struct panvk_d3d12_gfx_state_info bias_got;

            memset(&bias_got, 0, sizeof(bias_got));
            CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(
                     ldev, table_cmdbuf, &bias_got) &&
                     bias_got.depth_bias_enable &&
                     bias_got.depth_bias_constant_factor == 2.0f &&
                     bias_got.depth_bias_clamp == 0.25f &&
                     bias_got.depth_bias_slope_factor == 1.5f,
                  "the depth bias set through the backend table reads back "
                  "after the draws");
         }

         /* 谓词与间接绘制（本节的这两项）：设谓词后录一次间接绘制（谓词开着
          * 时命令流多一段按谓词跳过的包装），清谓词，再按带不带索引、有没有
          * 计数缓冲四种各录一次。 */
         hr = backend->cmd->cmd_set_predicate(&table_dev, table_cmdbuf,
                                         (void *)draw_vb, 8, false);
         CHECK(hr == S_OK,
               "walkthrough: the predicate set via the backend table");
         hr = backend->cmd->cmd_draw_indirect(&table_dev, table_cmdbuf, false,
                                         (void *)draw_vb, 0, NULL, 0, 1, 16);
         CHECK(hr == S_OK,
               "walkthrough: a non-indexed indirect draw recorded with the "
               "predicate set");
         hr = backend->cmd->cmd_set_predicate(&table_dev, table_cmdbuf, NULL, 0,
                                         false);
         CHECK(hr == S_OK, "walkthrough: the predicate cleared");
         hr = backend->cmd->cmd_draw_indirect(&table_dev, table_cmdbuf, true,
                                         (void *)draw_vb, 0, NULL, 0, 1, 20);
         CHECK(hr == S_OK, "walkthrough: an indexed indirect draw recorded");
         hr = backend->cmd->cmd_draw_indirect(&table_dev, table_cmdbuf, true,
                                         (void *)draw_vb, 0, (void *)draw_vb, 8,
                                         4, 20);
         CHECK(hr == S_OK,
               "walkthrough: a counted indexed indirect draw recorded");
         hr = backend->cmd->cmd_draw_indirect(&table_dev, table_cmdbuf, false,
                                         (void *)draw_vb, 0, (void *)draw_vb, 8,
                                         4, 16);
         CHECK(hr == S_OK,
               "walkthrough: a counted non-indexed indirect draw recorded");

         /* 间接执行的绘制入口（签名带一个递增常量与一个推常量字）：推一个已知的
          * 推常量字 0，不带与带计数缓冲各录一次 3 条命令，录完之后那个字回到原值，
          * 命令流变长，间接执行的状态清掉。推常量项 src_offset 4、dst 1 是合法取值：
          * 4 是 4 的倍数，加 4 字节不越过步长 32；dst 1 在 64 个双字之内。取值与
          * 递增常量那一项分开，补丁表两项互不重叠。另核步长 18、src_offset 越过
          * 步长、dst 64 与不带索引却带索引缓冲项各拒绝一次。 */
         {
            static const struct panvk_d3d12_istat_op patch_ops[2] = {
               {.kind = PANVK_D3D12_ISTAT_INCR, .src_offset = 0, .dst = 0},
               {.kind = PANVK_D3D12_ISTAT_PUSH32, .src_offset = 4, .dst = 1},
            };
            static const struct panvk_d3d12_istat_desc desc = {
               .op_count = 2,
               .ops = patch_ops,
            };
            const uint32_t original = 0x0badc0deu;
            VkDescriptorSet sets[4] = {VK_NULL_HANDLE, VK_NULL_HANDLE,
                                       VK_NULL_HANDLE, VK_NULL_HANDLE};
            struct panvk_cmd_buffer *cmd = table_cmdbuf;
            uint32_t instrs_before;
            uint32_t push = 0;
            VkResult is_result;

            is_result = panvk_d3d12_internal_cmd_push_root(
               ldev, (VkCommandBuffer)table_cmdbuf, VK_SHADER_STAGE_ALL_GRAPHICS,
               &original, sizeof(original));
            CHECK(is_result == VK_SUCCESS,
                  "walkthrough: push constant word 0 set before the indirect "
                  "state draws");

            instrs_before = recorded_instr_count(cmd);

            is_result = panvk_d3d12_internal_cmd_draw_indirect_state(
               ldev, table_cmdbuf, false, draw_vb, 0, 32, 16, 3,
               VK_NULL_HANDLE, 0, &desc);
            CHECK(is_result == VK_SUCCESS,
                  "walkthrough: three indirect state draws without a count "
                  "buffer recorded");

            is_result = panvk_d3d12_internal_cmd_draw_indirect_state(
               ldev, table_cmdbuf, false, draw_vb, 0, 32, 16, 3,
               draw_vb, 8, &desc);
            CHECK(is_result == VK_SUCCESS,
                  "walkthrough: three counted indirect state draws recorded");

            CHECK(recorded_instr_count(cmd) > instrs_before,
                  "walkthrough: the indirect state draws added instructions to "
                  "the command stream");
            CHECK(!cmd->state.istat.active && cmd->state.istat.desc == NULL,
                  "walkthrough: the indirect state is cleared after the whole "
                  "command was recorded");

            CHECK(panvk_d3d12_internal_cmd_gfx_bindings_for_test(
                     ldev, (VkCommandBuffer)table_cmdbuf, sets, &push,
                     sizeof(push)),
                  "walkthrough: graphics bindings read back after the indirect "
                  "state draws");
            CHECK(push == original,
                  "walkthrough: push constant word 0 is back to its original "
                  "value");
            if (push != original)
               printf("       got 0x%08x, want 0x%08x\n", push, original);

            is_result = panvk_d3d12_internal_cmd_draw_indirect_state(
               ldev, table_cmdbuf, false, draw_vb, 0, 18, 16, 3,
               VK_NULL_HANDLE, 0, &desc);
            CHECK(is_result == VK_ERROR_INITIALIZATION_FAILED,
                  "backend cmd_draw_indirect_state rejects the stride 18");

            {
               const struct panvk_d3d12_istat_op past_stride = {
                  .kind = PANVK_D3D12_ISTAT_PUSH32,
                  .src_offset = 32,
                  .dst = 1,
               };
               const struct panvk_d3d12_istat_desc bad_src = {
                  .op_count = 1,
                  .ops = &past_stride,
               };

               is_result = panvk_d3d12_internal_cmd_draw_indirect_state(
                  ldev, table_cmdbuf, false, draw_vb, 0, 32, 16, 3,
                  VK_NULL_HANDLE, 0, &bad_src);
               CHECK(is_result == VK_ERROR_INITIALIZATION_FAILED,
                     "backend cmd_draw_indirect_state rejects a src_offset "
                     "past the stride");
            }

            {
               const struct panvk_d3d12_istat_op past_dwords = {
                  .kind = PANVK_D3D12_ISTAT_INCR,
                  .src_offset = 0,
                  .dst = 64,
               };
               const struct panvk_d3d12_istat_desc bad_dst = {
                  .op_count = 1,
                  .ops = &past_dwords,
               };

               is_result = panvk_d3d12_internal_cmd_draw_indirect_state(
                  ldev, table_cmdbuf, false, draw_vb, 0, 32, 16, 3,
                  VK_NULL_HANDLE, 0, &bad_dst);
               CHECK(is_result == VK_ERROR_INITIALIZATION_FAILED,
                     "backend cmd_draw_indirect_state rejects the push constant "
                     "dword 64");
            }

            {
               const struct panvk_d3d12_istat_op index_buffer = {
                  .kind = PANVK_D3D12_ISTAT_IB,
                  .src_offset = 0,
               };
               const struct panvk_d3d12_istat_desc bad_index = {
                  .op_count = 1,
                  .ops = &index_buffer,
               };

               is_result = panvk_d3d12_internal_cmd_draw_indirect_state(
                  ldev, table_cmdbuf, false, draw_vb, 0, 32, 16, 3,
                  VK_NULL_HANDLE, 0, &bad_index);
               CHECK(is_result == VK_ERROR_INITIALIZATION_FAILED,
                     "backend cmd_draw_indirect_state rejects an index buffer "
                     "argument without an indexed draw");
            }
         }

         /* 同一组再经真的后端表走一遍：前端结构（d3d12_device.h 的
          * struct d3d12_istat_desc）由转接处逐字段换成 PanVK 一侧的一份，返回成功；
          * 步长 18 由 PanVK 一侧按对齐拒绝，折算成 E_FAIL。 */
         {
            static const struct d3d12_istat_op istat_incrementing = {
               .kind = D3D12_ISTAT_INCR,
               .src_offset = 0,
               .dst = 0,
            };
            static const struct d3d12_istat_desc istat_desc = {
               .op_count = 1,
               .ops = &istat_incrementing,
            };

            hr = backend->cmd->cmd_draw_indirect_state(
               &table_dev, table_cmdbuf, false, (void *)draw_vb, 0, 32, 16, 3,
               NULL, 0, &istat_desc);
            CHECK(hr == S_OK,
                  "walkthrough: backend cmd_draw_indirect_state recorded three "
                  "draws");
            hr = backend->cmd->cmd_draw_indirect_state(
               &table_dev, table_cmdbuf, false, (void *)draw_vb, 0, 18, 16, 3,
               NULL, 0, &istat_desc);
            CHECK(hr == E_FAIL,
                  "walkthrough: backend cmd_draw_indirect_state rejects the "
                  "stride 18");
         }

         /* 四个取值各拒绝一次：步长 18（不是 4 的倍数）、不带索引而条数 2 时
          * 步长 12（小于 VkDrawIndirectCommand 的 16 字节）、参数偏移 2、计数
          * 偏移 6。拒绝在录命令之前返回，各写一行原因。 */
         hr = backend->cmd->cmd_draw_indirect(&table_dev, table_cmdbuf, false,
                                         (void *)draw_vb, 0, NULL, 0, 4, 18);
         CHECK(hr == E_FAIL, "backend cmd_draw_indirect rejects the stride 18");
         hr = backend->cmd->cmd_draw_indirect(&table_dev, table_cmdbuf, false,
                                         (void *)draw_vb, 0, NULL, 0, 2, 12);
         CHECK(hr == E_FAIL,
               "backend cmd_draw_indirect rejects the stride 12 below one "
               "non-indexed command");
         hr = backend->cmd->cmd_draw_indirect(&table_dev, table_cmdbuf, true,
                                         (void *)draw_vb, 2, NULL, 0, 1, 20);
         CHECK(hr == E_FAIL, "backend cmd_draw_indirect rejects the offset 2");
         hr = backend->cmd->cmd_draw_indirect(&table_dev, table_cmdbuf, true,
                                         (void *)draw_vb, 0, (void *)draw_vb, 6,
                                         1, 20);
         CHECK(hr == E_FAIL,
               "backend cmd_draw_indirect rejects the count offset 6");

          /* 补丁表里一项索引缓冲（IB）。一条命令的字节数是 36：索引缓冲视图 16
           * 字节在步长的后 16 字节（项偏移 20），带索引的绘制参数 20 字节在偏移 0，
           * 两者不重叠且都在步长之内。逐条展开处对每条命令录两遍（第 0 遍 16 位
           * 索引、图元重启取 restart16；第 1 遍 32 位、取 restart32），两遍各自
           * 设命令缓冲的索引缓冲占位与图元重启。不带索引缓冲项时只录一遍，这条分岔
           * 只有本用例走到。不带与带计数缓冲各录一次 2 条命令，两轮的
           * restart16/restart32 一正一反，两遍的重启取值都被录制走到。 */
          {
             static const struct panvk_d3d12_istat_op index_ops[1] = {
                {.kind = PANVK_D3D12_ISTAT_IB, .src_offset = 20},
             };
             /* 第 0 遍 16 位索引、重启关；第 1 遍 32 位索引、重启开。 */
             static const struct panvk_d3d12_istat_desc index_desc_32_on = {
                .op_count = 1,
                .ops = index_ops,
                .restart16 = false,
                .restart32 = true,
             };
             /* 反过来：第 0 遍重启开、第 1 遍关。两轮合起来覆盖两遍的重启两个
              * 取值。 */
             static const struct panvk_d3d12_istat_desc index_desc_16_on = {
                .op_count = 1,
                .ops = index_ops,
                .restart16 = true,
                .restart32 = false,
             };
             /* 一条命令 36 字节：索引缓冲视图 16 加带索引的绘制参数 20。 */
             const uint32_t index_stride = 36;
             /* 录制前写进命令缓冲的哨兵值：地址取绑定的索引缓冲往后 0x40、字节数
              * 0x200、索引字节数 2、图元重启开。四项都与两遍设的值不同，录完之后
              * 有一项没复原就能看出来。 */
             const uint64_t index_addr_saved = draw_ib_address + 0x40;
             const uint64_t index_size_saved = 0x200;
             const uint8_t index_bytes_saved = 2;
             struct panvk_cmd_buffer *cmd = table_cmdbuf;
             uint32_t instrs_before;
             VkResult is_result;

             cmd->state.gfx.ib.dev_addr = index_addr_saved;
             cmd->state.gfx.ib.size = index_size_saved;
             cmd->state.gfx.ib.index_size = index_bytes_saved;
             cmd->vk.dynamic_graphics_state.ia.primitive_restart_enable = VK_TRUE;

             instrs_before = recorded_instr_count(cmd);

             is_result = panvk_d3d12_internal_cmd_draw_indirect_state(
                ldev, table_cmdbuf, true, draw_vb, 0, index_stride, 0, 2,
                VK_NULL_HANDLE, 0, &index_desc_32_on);
             CHECK(is_result == VK_SUCCESS,
                   "walkthrough: two indexed indirect state draws with an index "
                   "buffer argument and no count buffer recorded");

             is_result = panvk_d3d12_internal_cmd_draw_indirect_state(
                ldev, table_cmdbuf, true, draw_vb, 0, index_stride, 0, 2,
                draw_vb, 8, &index_desc_16_on);
             CHECK(is_result == VK_SUCCESS,
                   "walkthrough: two counted indexed indirect state draws with an "
                   "index buffer argument recorded");

             CHECK(recorded_instr_count(cmd) > instrs_before,
                   "walkthrough: the indexed indirect state draws added "
                   "instructions to the command stream");

             /* 索引缓冲状态与图元重启的复原：两条命令各录两遍，每遍都设过占位与
              * 重启值；录完必须回到调用前的值，之后的绘制才按应用绑定的索引缓冲与
              * 重启开关走。删掉驱动里的复原，这三项与下一项都留在最后一遍的值上。 */
             CHECK(cmd->state.gfx.ib.dev_addr == index_addr_saved &&
                      cmd->state.gfx.ib.size == index_size_saved &&
                      cmd->state.gfx.ib.index_size == index_bytes_saved,
                   "walkthrough: the index buffer state is back to the values set "
                   "before the recording");
             if (cmd->state.gfx.ib.dev_addr != index_addr_saved ||
                 cmd->state.gfx.ib.size != index_size_saved ||
                 cmd->state.gfx.ib.index_size != index_bytes_saved)
                printf("       got address 0x%016llx size 0x%llx index bytes %u, "
                       "want 0x%016llx size 0x%llx index bytes %u\n",
                       (unsigned long long)cmd->state.gfx.ib.dev_addr,
                       (unsigned long long)cmd->state.gfx.ib.size,
                       (unsigned)cmd->state.gfx.ib.index_size,
                       (unsigned long long)index_addr_saved,
                       (unsigned long long)index_size_saved,
                       (unsigned)index_bytes_saved);

             CHECK(cmd->vk.dynamic_graphics_state.ia.primitive_restart_enable ==
                      VK_TRUE,
                   "walkthrough: primitive restart is back to the value set "
                   "before the recording");
             if (cmd->vk.dynamic_graphics_state.ia.primitive_restart_enable !=
                 VK_TRUE)
                printf("       got primitive restart %u, want %u\n",
                       (unsigned)cmd->vk.dynamic_graphics_state.ia
                          .primitive_restart_enable,
                       (unsigned)VK_TRUE);

             /* 两遍的重启取值都被录制走到：两轮的 restart16/restart32 各是一正一
              * 反，且两轮相反，16 位与 32 位的开、关四个组合都在。 */
             CHECK(index_desc_32_on.restart16 != index_desc_32_on.restart32 &&
                      index_desc_16_on.restart16 != index_desc_16_on.restart32 &&
                      index_desc_32_on.restart16 == index_desc_16_on.restart32,
                   "walkthrough: the two recording rounds covered both primitive "
                   "restart values of the two index buffer passes");
          }

         hr = backend->cmd->cmd_end_rendering(&table_dev, table_cmdbuf);
         CHECK(hr == S_OK, "backend cmd_end_rendering closed the channel");

         /* 挂载条件：模板专用 DSV 的视图只有模板平面。视图非空而两面 attach
          * 一假一真（深度不挂、模板挂）时换算只把模板一面换进 VkRenderingInfo；
          * 深度一面若仍挂，PanVK 一侧建渲染状态按视图的 aspect 断言拦下
          * （单测构建带断言），走不到这里的成功返回。 */
         {
            struct panvk_d3d12_image_view_params view_params;
            struct panvk_d3d12_image_view_descs descs;
            VkImageView stencil_view = VK_NULL_HANDLE;

            memset(&view_params, 0, sizeof(view_params));
            view_params.image = depth.image;
            view_params.format = VK_FORMAT_D24_UNORM_S8_UINT;
            view_params.type = VK_IMAGE_VIEW_TYPE_2D;
            view_params.aspects = VK_IMAGE_ASPECT_STENCIL_BIT;
            view_params.level_count = 1;
            view_params.layer_count = 1;
            memset(&descs, 0, sizeof(descs));
            result = panvk_d3d12_internal_image_view_create(
               ldev, &view_params, &stencil_view, &descs);
            CHECK(result == VK_SUCCESS && stencil_view != VK_NULL_HANDLE,
                  "stencil-only view built for the single-face mount case");

            if (stencil_view != VK_NULL_HANDLE) {
               const struct d3d12_draw_render_params render_stencil = {
                  .color_count = 0,
                  .depth_stencil_view = (void *)stencil_view,
                  .depth = {.attach = false, .read_only = false,
                            .load_op = D3D12_DRAW_LOAD_OP_LOAD},
                  .stencil = {.attach = true, .read_only = false,
                              .load_op = D3D12_DRAW_LOAD_OP_LOAD},
                  .area_width = DRAW_WIDTH,
                  .area_height = DRAW_HEIGHT,
                  .layer_count = 1,
               };

               hr = backend->cmd->cmd_begin_rendering(&table_dev, table_cmdbuf,
                                                 &render_stencil);
               CHECK(hr == S_OK,
                     "backend cmd_begin_rendering mounts the stencil face "
                     "only when the depth attach flag is false");
               hr = backend->cmd->cmd_end_rendering(&table_dev, table_cmdbuf);
               CHECK(hr == S_OK,
                     "backend cmd_end_rendering closed the single-face "
                     "channel");

               panvk_d3d12_internal_image_view_destroy(ldev, stencil_view);
            }
         }

         hr = backend->cmd->cmdbuf_end(&table_dev, table_cmdbuf);
         CHECK(hr == S_OK, "backend cmdbuf_end ended the recording");
      }
      if (table_pool != NULL)
         backend->cmd->cmd_pool_destroy(&table_dev, table_pool);
   }

   /* 场景 8：经假后端核对十三项收下的参数按原样到达、开通道注入一次失败、
   * 调用次序记进步骤表。假后端不读设备，设备对象取零值即可。 */
   {
      const struct d3d12_device_backend *backend = d3d12_fake_backend_table();
      const struct d3d12_draw_render_params render = {
         .color = {
            {.view = (void *)(uintptr_t)0x2101,
             .load_op = D3D12_DRAW_LOAD_OP_CLEAR,
             .clear_value = {0.25f, 0.5f, 0.75f, 1.0f}},
            {.view = (void *)(uintptr_t)0x2102,
             .load_op = D3D12_DRAW_LOAD_OP_DONT_CARE},
         },
         .color_count = 2,
         .depth_stencil_view = (void *)(uintptr_t)0x2103,
         .depth = {.attach = true, .read_only = false,
                   .load_op = D3D12_DRAW_LOAD_OP_CLEAR, .clear_depth = 1.0f},
         .stencil = {.attach = true, .read_only = true,
                     .load_op = D3D12_DRAW_LOAD_OP_NONE, .clear_stencil = 3},
         .area_x = 4,
         .area_y = 6,
         .area_width = 60,
         .area_height = 28,
         .layer_count = 2,
      };
      const struct d3d12_draw_clear_attachment clears[2] = {
         {.aspects = D3D12_IMAGE_ASPECT_COLOR, .color_attachment = 1,
          .color = {1.0f, 0.0f, 0.0f, 1.0f}},
         {.aspects = D3D12_IMAGE_ASPECT_DEPTH | D3D12_IMAGE_ASPECT_STENCIL,
          .depth = 0.75f, .stencil = 7},
      };
      const struct d3d12_draw_clear_rect clear_rects[2] = {
         {.x = 1, .y = 2, .width = 3, .height = 4, .base_layer = 5,
          .layer_count = 6},
         {.x = 7, .y = 8, .width = 9, .height = 10, .base_layer = 11,
          .layer_count = 12},
      };
      const void *fake_vbs[2] = {(void *)(uintptr_t)0x2201,
                                 (void *)(uintptr_t)0x2202};
      const uint64_t fake_offsets[2] = {16, 32};
      const uint64_t fake_sizes[2] = {256, 512};
      const uint64_t fake_strides[2] = {8, 12};
      const struct d3d12_draw_viewport fake_viewports[2] = {
         {.x = 0.0f, .y = 64.0f, .width = 64.0f, .height = -64.0f,
          .min_depth = 0.1f, .max_depth = 0.9f},
         {.x = 10.0f, .y = 20.0f, .width = 30.0f, .height = 40.0f,
          .min_depth = 0.0f, .max_depth = 1.0f},
      };
      const struct d3d12_draw_scissor fake_scissors[2] = {
         {.x = 1, .y = 2, .width = 3, .height = 4},
         {.x = 5, .y = 6, .width = 7, .height = 8},
      };
      const float fake_blend[4] = {0.1f, 0.2f, 0.3f, 0.4f};
      struct d3d12_device fake_dev = { 0 };
      void *fake_cmdbuf = (void *)(uintptr_t)0x2300;
      HRESULT hr;

      printf("  -- D12-RT-PASS / D12-DRAW-DRAW backend table (fake) --\n");
      d3d12_fake_backend_reset();

      hr = backend->cmd->cmd_begin_rendering(&fake_dev, fake_cmdbuf, &render);
      CHECK(hr == S_OK && d3d12_fake_backend_draw_call(0) != NULL &&
               d3d12_fake_backend_draw_call(0)->cmdbuf == fake_cmdbuf &&
               d3d12_fake_backend_draw_call(0)->color_count == 2 &&
               d3d12_fake_backend_draw_call(0)->color_views[0] ==
                  (void *)(uintptr_t)0x2101 &&
               d3d12_fake_backend_draw_call(0)->color_load_ops[0] ==
                  D3D12_DRAW_LOAD_OP_CLEAR &&
               d3d12_fake_backend_draw_call(0)->color_clears[0][0] == 0.25f &&
               d3d12_fake_backend_draw_call(0)->color_clears[0][3] == 1.0f &&
               d3d12_fake_backend_draw_call(0)->color_views[1] ==
                  (void *)(uintptr_t)0x2102 &&
               d3d12_fake_backend_draw_call(0)->color_load_ops[1] ==
                  D3D12_DRAW_LOAD_OP_DONT_CARE &&
               d3d12_fake_backend_draw_call(0)->depth_stencil_view ==
                  (void *)(uintptr_t)0x2103 &&
               d3d12_fake_backend_draw_call(0)->depth_attach &&
               !d3d12_fake_backend_draw_call(0)->depth_read_only &&
               d3d12_fake_backend_draw_call(0)->depth_load_op ==
                  D3D12_DRAW_LOAD_OP_CLEAR &&
               d3d12_fake_backend_draw_call(0)->depth_clear == 1.0f &&
               d3d12_fake_backend_draw_call(0)->stencil_attach &&
               d3d12_fake_backend_draw_call(0)->stencil_read_only &&
               d3d12_fake_backend_draw_call(0)->stencil_load_op ==
                  D3D12_DRAW_LOAD_OP_NONE &&
               d3d12_fake_backend_draw_call(0)->stencil_clear == 3 &&
               d3d12_fake_backend_draw_call(0)->area_x == 4 &&
               d3d12_fake_backend_draw_call(0)->area_y == 6 &&
               d3d12_fake_backend_draw_call(0)->area_width == 60 &&
               d3d12_fake_backend_draw_call(0)->area_height == 28 &&
               d3d12_fake_backend_draw_call(0)->layers == 2,
            "fake cmd_begin_rendering received the render params unchanged");

      hr = backend->cmd->cmd_end_rendering(&fake_dev, fake_cmdbuf);
      CHECK(hr == S_OK && d3d12_fake_backend_draw_call(1) != NULL &&
               d3d12_fake_backend_draw_call(1)->cmdbuf == fake_cmdbuf,
            "fake cmd_end_rendering received the command buffer");

      hr = backend->cmd->cmd_clear_attachments(&fake_dev, fake_cmdbuf, 2, clears,
                                          2, clear_rects);
      CHECK(hr == S_OK && d3d12_fake_backend_draw_call(2) != NULL &&
               d3d12_fake_backend_draw_call(2)->attachment_count == 2 &&
               d3d12_fake_backend_draw_call(2)->aspects[0] ==
                  D3D12_IMAGE_ASPECT_COLOR &&
               d3d12_fake_backend_draw_call(2)->clear_slots[0] == 1 &&
               d3d12_fake_backend_draw_call(2)->aspects[1] ==
                  (D3D12_IMAGE_ASPECT_DEPTH |
                   D3D12_IMAGE_ASPECT_STENCIL) &&
               d3d12_fake_backend_draw_call(2)->rect_count == 2 &&
               d3d12_fake_backend_draw_call(2)->rects[0][0] == 1 &&
               d3d12_fake_backend_draw_call(2)->rects[0][2] == 3 &&
               d3d12_fake_backend_draw_call(2)->rects[0][4] == 5 &&
               d3d12_fake_backend_draw_call(2)->rects[0][5] == 6 &&
               d3d12_fake_backend_draw_call(2)->rects[1][1] == 8 &&
               d3d12_fake_backend_draw_call(2)->rects[1][3] == 10,
            "fake cmd_clear_attachments received the attachments and rects");

      hr = backend->cmd->cmd_bind_vertex_buffers(
         &fake_dev, fake_cmdbuf, 1, 2, (void *const *)fake_vbs, fake_offsets,
         fake_sizes, fake_strides);
      CHECK(hr == S_OK && d3d12_fake_backend_draw_call(3) != NULL &&
               d3d12_fake_backend_draw_call(3)->vb_first == 1 &&
               d3d12_fake_backend_draw_call(3)->vb_count == 2 &&
               d3d12_fake_backend_draw_call(3)->buffers[0] ==
                  (void *)(uintptr_t)0x2201 &&
               d3d12_fake_backend_draw_call(3)->buffers[1] ==
                  (void *)(uintptr_t)0x2202 &&
               d3d12_fake_backend_draw_call(3)->vb_offsets[0] == 16 &&
               d3d12_fake_backend_draw_call(3)->vb_sizes[1] == 512 &&
               d3d12_fake_backend_draw_call(3)->vb_strides[1] == 12,
            "fake cmd_bind_vertex_buffers received the slots unchanged");

      hr = backend->cmd->cmd_bind_index_buffer(
         &fake_dev, fake_cmdbuf, (void *)(uintptr_t)0x2203, 4, 128,
         D3D12_DRAW_INDEX_TYPE_UINT32);
      CHECK(hr == S_OK && d3d12_fake_backend_draw_call(4) != NULL &&
               d3d12_fake_backend_draw_call(4)->index_buffer ==
                  (void *)(uintptr_t)0x2203 &&
               d3d12_fake_backend_draw_call(4)->index_offset == 4 &&
               d3d12_fake_backend_draw_call(4)->index_size == 128 &&
               d3d12_fake_backend_draw_call(4)->index_type ==
                  D3D12_DRAW_INDEX_TYPE_UINT32,
            "fake cmd_bind_index_buffer received the bind unchanged");

      hr = backend->cmd->cmd_set_topology(&fake_dev, fake_cmdbuf,
                                     VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
                                     true);
      CHECK(hr == S_OK && d3d12_fake_backend_draw_call(5) != NULL &&
               d3d12_fake_backend_draw_call(5)->topology ==
                  VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP &&
               d3d12_fake_backend_draw_call(5)->restart_enable,
            "fake cmd_set_topology received the topology and restart");

      hr = backend->cmd->cmd_set_viewports(&fake_dev, fake_cmdbuf, 2,
                                      fake_viewports);
      CHECK(hr == S_OK && d3d12_fake_backend_draw_call(6) != NULL &&
               d3d12_fake_backend_draw_call(6)->viewport_count == 2 &&
               d3d12_fake_backend_draw_call(6)->viewports[0][0] == 0.0f &&
               d3d12_fake_backend_draw_call(6)->viewports[0][1] == 64.0f &&
               d3d12_fake_backend_draw_call(6)->viewports[0][3] == -64.0f &&
               d3d12_fake_backend_draw_call(6)->viewports[0][4] == 0.1f &&
               d3d12_fake_backend_draw_call(6)->viewports[0][5] == 0.9f &&
               d3d12_fake_backend_draw_call(6)->viewports[1][2] == 30.0f,
            "fake cmd_set_viewports received the viewports unchanged");

      hr = backend->cmd->cmd_set_scissors(&fake_dev, fake_cmdbuf, 2, fake_scissors);
      CHECK(hr == S_OK && d3d12_fake_backend_draw_call(7) != NULL &&
               d3d12_fake_backend_draw_call(7)->scissor_count == 2 &&
               d3d12_fake_backend_draw_call(7)->scissors[0][0] == 1 &&
               d3d12_fake_backend_draw_call(7)->scissors[0][3] == 4 &&
               d3d12_fake_backend_draw_call(7)->scissors[1][2] == 7,
            "fake cmd_set_scissors received the scissors unchanged");

      hr = backend->cmd->cmd_set_blend_constants(&fake_dev, fake_cmdbuf, fake_blend);
      CHECK(hr == S_OK && d3d12_fake_backend_draw_call(8) != NULL &&
               d3d12_fake_backend_draw_call(8)->blend_constants[0] == 0.1f &&
               d3d12_fake_backend_draw_call(8)->blend_constants[3] == 0.4f,
            "fake cmd_set_blend_constants received the constants");

      hr = backend->cmd->cmd_set_stencil_reference(&fake_dev, fake_cmdbuf, 42, 43);
      CHECK(hr == S_OK && d3d12_fake_backend_draw_call(9) != NULL &&
               d3d12_fake_backend_draw_call(9)->stencil_reference_front == 42 &&
               d3d12_fake_backend_draw_call(9)->stencil_reference_back == 43,
            "fake cmd_set_stencil_reference received both references");

      hr = backend->cmd->cmd_set_depth_stencil_write(&fake_dev, fake_cmdbuf, true,
                                                0xffu);
      CHECK(hr == S_OK && d3d12_fake_backend_draw_call(10) != NULL &&
               d3d12_fake_backend_draw_call(10)->depth_write_enable &&
               d3d12_fake_backend_draw_call(10)->stencil_write_mask == 0xffu,
            "fake cmd_set_depth_stencil_write received the write");

      hr = backend->cmd->cmd_draw(&fake_dev, fake_cmdbuf, 3, 2, 1, 5);
      CHECK(hr == S_OK && d3d12_fake_backend_draw_call(11) != NULL &&
               d3d12_fake_backend_draw_call(11)->draw_count == 3 &&
               d3d12_fake_backend_draw_call(11)->instance_count == 2 &&
               d3d12_fake_backend_draw_call(11)->first == 1 &&
               d3d12_fake_backend_draw_call(11)->first_instance == 5,
            "fake cmd_draw received the counts unchanged");

      hr = backend->cmd->cmd_draw_indexed(&fake_dev, fake_cmdbuf, 6, 1, 2, -4, 5);
      CHECK(hr == S_OK && d3d12_fake_backend_draw_call(12) != NULL &&
               d3d12_fake_backend_draw_call(12)->draw_count == 6 &&
               d3d12_fake_backend_draw_call(12)->instance_count == 1 &&
               d3d12_fake_backend_draw_call(12)->first == 2 &&
               d3d12_fake_backend_draw_call(12)->vertex_offset == -4 &&
               d3d12_fake_backend_draw_call(12)->first_instance == 5,
            "fake cmd_draw_indexed received the counts unchanged");

      /* 绑图形两段：两段指针照记（哨兵值核对，不解引用）；几何段传空（几何段
       * 的编出与绑定由场景 5b 单独核对）。 */
      hr = backend->cmd->cmd_bind_gfx_shaders(&fake_dev, fake_cmdbuf,
                                         (void *)(uintptr_t)0x2401, NULL, NULL,
                                         NULL, NULL, NULL,
                                         (void *)(uintptr_t)0x2402);
      CHECK(hr == S_OK && d3d12_fake_backend_draw_call(13) != NULL &&
               d3d12_fake_backend_draw_call(13)->cmdbuf == fake_cmdbuf &&
               d3d12_fake_backend_draw_call(13)->vertex_shader ==
                  (void *)(uintptr_t)0x2401 &&
               d3d12_fake_backend_draw_call(13)->task_shader == NULL &&
               d3d12_fake_backend_draw_call(13)->mesh_shader == NULL &&
               d3d12_fake_backend_draw_call(13)->hull_shader == NULL &&
               d3d12_fake_backend_draw_call(13)->fragment_shader ==
                  (void *)(uintptr_t)0x2402,
            "fake cmd_bind_gfx_shaders received the two shaders unchanged");

      /* 设图形状态：摘要按指针核对（换算处不改它），标量字段是交下的那
       * 一份。 */
      {
         struct d3d12_pipeline_gfx_info fake_info;

         table_info_vertex_pixel(&fake_info);
         hr = backend->cmd->cmd_set_gfx_state(&fake_dev, fake_cmdbuf, &fake_info, 0);
         CHECK(hr == S_OK && d3d12_fake_backend_draw_call(14) != NULL &&
                  d3d12_fake_backend_draw_call(14)->cmdbuf == fake_cmdbuf &&
                  d3d12_fake_backend_draw_call(14)->gfx_info == &fake_info &&
                  d3d12_fake_backend_draw_call(14)->gfx_render_target_count ==
                     1 &&
                  d3d12_fake_backend_draw_call(14)->gfx_sample_count == 1 &&
                  d3d12_fake_backend_draw_call(14)->gfx_topology_type ==
                     D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE &&
                  d3d12_fake_backend_draw_call(14)->gfx_has_pixel,
               "fake cmd_set_gfx_state received the pipeline state info");
      }

      /* 开通道注入失败：回注入的 HRESULT，失败这一次也记一条。 */
      d3d12_fake_backend_fail_cmd_begin_rendering(E_FAIL);
      hr = backend->cmd->cmd_begin_rendering(&fake_dev, fake_cmdbuf, &render);
      CHECK(hr == E_FAIL && d3d12_fake_backend_draw_call(15) != NULL,
            "fake cmd_begin_rendering honours the injected failure");
      d3d12_fake_backend_fail_cmd_begin_rendering(S_OK);

      /* 调用次序：十五项的名字按调用次序排在步骤表里，注入失败的开通道
       * 是最后一条。复位之后的步骤表从 0 起，前 16 条就是这里的调用。 */
      {
         static const char *const names[] = {
            "draw:begin_rendering", "draw:end_rendering",
            "draw:clear_attachments",   "draw:bind_vertex_buffers",
            "draw:bind_index_buffer",   "draw:set_topology",
            "draw:set_viewports",       "draw:set_scissors",
            "draw:set_blend_constants", "draw:set_stencil_reference",
            "draw:set_depth_stencil_write", "draw:draw",
            "draw:draw_indexed",        "draw:bind_gfx_shaders",
            "draw:set_gfx_state",       "draw:begin_rendering",
         };
         bool order_ok =
            d3d12_fake_backend_step_count() >= (int)ARRAY_SIZE(names);

         for (unsigned i = 0; order_ok && i < ARRAY_SIZE(names); i++) {
            const char *step = d3d12_fake_backend_step((int)i);

            if (step == NULL || strcmp(step, names[i]) != 0)
               order_ok = false;
         }
         CHECK(order_ok,
               "the draw entries record the call order in the step table");
      }
   }

   /* 场景 9：管线状态的转接（D12-DRAW-DRAW）。真的后端表把第一段
    * d3d12_pipeline_gfx_test.c 的两组参数各设一次并读回核对（两组的深度格式
    * 都是 UNKNOWN：运行时对没有深度附件格式的管线把静态深度测试按关，深度
    * 写入是十二项动态状态之一、设状态不写，读回都是关）；设备缺席与摘要为空
    * 各拒绝一次；渲染目标格式与深度格式表外（0xFFFFFFFF）换不出 Vulkan 格式，
    * 各拒绝一次返回 E_INVALIDARG。深度模板格式的换算四种深度格式各核一次
    * VkFormat 与两个面，不是深度模板格式的取值拒绝并核对拒绝行按格式取值
    * 只写第一次；再以开发板实测的 draw_depth 管线状态（DSVFormat=40）与带
    * 模板测试的 DSVFormat=45 各设一次并读回深度测试为开。拒绝发生在录命令
    * 之前，同一张命令缓冲随后仍然结束。原因走丢弃钩子，不进真实日志文件。 */
   {
      extern const struct d3d12_device_backend d3d12_device_backend_panvk;
      const struct d3d12_device_backend *backend =
         &d3d12_device_backend_panvk;
      struct d3d12_device table_dev = { 0 };
      struct d3d12_device table_no_logical = { 0 };
      struct d3d12_pipeline_gfx_info info;
      struct panvk_d3d12_gfx_state_info got;
      void *table_pool = NULL;
      void *table_cmdbuf = NULL;
      HRESULT hr;

      printf("  -- D12-DRAW-DRAW pipeline state via the backend table "
             "(panvk) --\n");

      /* 设备缺席的拒绝：设备核对在前，命令缓冲与摘要还轮不到核。 */
      hr = backend->cmd->cmd_bind_gfx_shaders(NULL, NULL, NULL, NULL, NULL, NULL,
                                         NULL, NULL, NULL);
      CHECK(hr == E_FAIL,
            "backend cmd_bind_gfx_shaders rejects a NULL device");
      hr = backend->cmd->cmd_set_gfx_state(NULL, NULL, NULL, 0);
      CHECK(hr == E_FAIL, "backend cmd_set_gfx_state rejects a NULL device");
      hr = backend->cmd->cmd_set_gfx_state(&table_no_logical, NULL, NULL, 0);
      CHECK(hr == E_FAIL,
            "backend cmd_set_gfx_state rejects a device without a logical "
            "device");

      /* 设备就位之后核格式换算不出的拒绝：渲染目标格式与深度格式表外各
       * 一次，返回 E_INVALIDARG（0x80070057）。 */
      table_dev.logical_device = ldev;
      table_info_vertex_pixel(&info);
      info.render_target_formats[0] = (DXGI_FORMAT)0xffffffffu;
      hr = backend->cmd->cmd_set_gfx_state(&table_dev, NULL, &info, 0);
      CHECK(hr == E_INVALIDARG,
            "backend cmd_set_gfx_state rejects an out-of-table render target "
            "format with E_INVALIDARG");
      table_info_internal(&info);
      info.dsv_format = (DXGI_FORMAT)0xffffffffu;
      hr = backend->cmd->cmd_set_gfx_state(&table_dev, NULL, &info, 0);
      CHECK(hr == E_INVALIDARG,
            "backend cmd_set_gfx_state rejects an out-of-table DSV format "
            "with E_INVALIDARG");

      /* 深度模板格式的换算：四种深度格式各换一次，核对 VkFormat 与深度、
       * 模板两个面（与建深度模板视图同一张表）；UNKNOWN 两面都空；不是深度
       * 模板格式的取值（R8G8B8A8_UNORM 28，换得出 VkFormat 但没有深度面）
       * 与表外值拒绝。拒绝行按格式取值只写第一次：28 拒绝两次只写一行，
       * 再换 R8G8_UNORM（49）另写一行。 */
      {
         static const struct {
            DXGI_FORMAT dxgi;
            VkFormat depth;
            VkFormat stencil;
            const char *what;
         } dsv_cases[] = {
            {DXGI_FORMAT_D16_UNORM, VK_FORMAT_D16_UNORM, VK_FORMAT_UNDEFINED,
             "DSV format 55 (D16_UNORM) converts to D16_UNORM, depth only"},
            {DXGI_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT,
             VK_FORMAT_D24_UNORM_S8_UINT,
             "DSV format 45 (D24_UNORM_S8_UINT) converts to "
             "D24_UNORM_S8_UINT, depth and stencil"},
            {DXGI_FORMAT_D32_FLOAT, VK_FORMAT_D32_SFLOAT, VK_FORMAT_UNDEFINED,
             "DSV format 40 (D32_FLOAT, board draw_depth) converts to "
             "D32_SFLOAT, depth only"},
            {DXGI_FORMAT_D32_FLOAT_S8X24_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT,
             VK_FORMAT_D32_SFLOAT_S8_UINT,
             "DSV format 20 (D32_FLOAT_S8X24_UINT) converts to "
             "D32_SFLOAT_S8_UINT, depth and stencil"},
            {DXGI_FORMAT_UNKNOWN, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED,
             "DSV format 0 (UNKNOWN) leaves both aspects empty"},
         };
         unsigned rejected_lines = 0;
         VkFormat depth;
         VkFormat stencil;

         for (uint32_t c = 0; c < ARRAY_SIZE(dsv_cases); c++) {
            depth = VK_FORMAT_MAX_ENUM;
            stencil = VK_FORMAT_MAX_ENUM;
            hr = d3d12_panvk_draw_dsv_formats((uint32_t)dsv_cases[c].dxgi,
                                              &depth, &stencil);
            CHECK(hr == S_OK && depth == dsv_cases[c].depth &&
                     stencil == dsv_cases[c].stencil,
                  dsv_cases[c].what);
         }

         /* 与 vkd3d-proton 的 vkd3d_depth_stencil_formats（libs/vkd3d/utils.c）
          * 逐项对照：VkFormat 与深度、模板两个面相同。无类型母格式与只开一面的
          * 视图格式也换得出（建管线状态时的校验与这里同一个函数）。 */
         {
            static const struct {
               DXGI_FORMAT dxgi;
               VkFormat depth;
               VkFormat stencil;
            } vkd3d_ds[] = {
               {DXGI_FORMAT_R32G8X24_TYPELESS, VK_FORMAT_D32_SFLOAT_S8_UINT,
                VK_FORMAT_D32_SFLOAT_S8_UINT},
               {DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS,
                VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_UNDEFINED},
               {DXGI_FORMAT_X32_TYPELESS_G8X24_UINT, VK_FORMAT_UNDEFINED,
                VK_FORMAT_D32_SFLOAT_S8_UINT},
               {DXGI_FORMAT_R32_TYPELESS, VK_FORMAT_D32_SFLOAT,
                VK_FORMAT_UNDEFINED},
               {DXGI_FORMAT_R32_FLOAT, VK_FORMAT_D32_SFLOAT, VK_FORMAT_UNDEFINED},
               {DXGI_FORMAT_R24G8_TYPELESS, VK_FORMAT_D24_UNORM_S8_UINT,
                VK_FORMAT_D24_UNORM_S8_UINT},
               {DXGI_FORMAT_R24_UNORM_X8_TYPELESS, VK_FORMAT_D24_UNORM_S8_UINT,
                VK_FORMAT_UNDEFINED},
               {DXGI_FORMAT_X24_TYPELESS_G8_UINT, VK_FORMAT_UNDEFINED,
                VK_FORMAT_D24_UNORM_S8_UINT},
               {DXGI_FORMAT_R16_TYPELESS, VK_FORMAT_D16_UNORM,
                VK_FORMAT_UNDEFINED},
               {DXGI_FORMAT_R16_UNORM, VK_FORMAT_D16_UNORM, VK_FORMAT_UNDEFINED},
            };

            for (uint32_t c = 0; c < ARRAY_SIZE(vkd3d_ds); c++) {
               depth = VK_FORMAT_MAX_ENUM;
               stencil = VK_FORMAT_MAX_ENUM;
               hr = d3d12_panvk_draw_dsv_formats((uint32_t)vkd3d_ds[c].dxgi,
                                                 &depth, &stencil);
               CHECK(hr == S_OK && depth == vkd3d_ds[c].depth &&
                        stencil == vkd3d_ds[c].stencil,
                     "DSV format converts like vkd3d_depth_stencil_formats");
            }
         }

         /* 渲染目标格式与 vkd3d-proton 的 vkd3d_formats 对照：编译与设状态两处
          * 都经 d3d12_panvk_rtv_vk_format。B8G8R8X8 两项取 B8G8R8A8，A4B4G4R4 取
          * R4G4B4A4_UNORM_PACK16，BC1 取带 alpha 的 RGBA 块，R8G8B8A8_TYPELESS 取
          * 族内代表 R8G8B8A8_UNORM；R24G8_TYPELESS 交出深度格式（没有颜色附件
          * 特性，前端按空附件处理）；UNKNOWN 是空附件。 */
         {
            static const struct {
               DXGI_FORMAT dxgi;
               VkFormat vk;
            } vkd3d_rt[] = {
               {DXGI_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM},
               {DXGI_FORMAT_R8G8B8A8_TYPELESS, VK_FORMAT_R8G8B8A8_UNORM},
               {DXGI_FORMAT_B8G8R8X8_UNORM, VK_FORMAT_B8G8R8A8_UNORM},
               {DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, VK_FORMAT_B8G8R8A8_SRGB},
               {DXGI_FORMAT_B8G8R8X8_TYPELESS, VK_FORMAT_B8G8R8A8_UNORM},
               {DXGI_FORMAT_A4B4G4R4_UNORM, VK_FORMAT_R4G4B4A4_UNORM_PACK16},
               {DXGI_FORMAT_B4G4R4A4_UNORM, VK_FORMAT_A4R4G4B4_UNORM_PACK16},
               {DXGI_FORMAT_B5G6R5_UNORM, VK_FORMAT_R5G6B5_UNORM_PACK16},
               {DXGI_FORMAT_B5G5R5A1_UNORM, VK_FORMAT_A1R5G5B5_UNORM_PACK16},
               {DXGI_FORMAT_R10G10B10A2_UNORM, VK_FORMAT_A2B10G10R10_UNORM_PACK32},
               {DXGI_FORMAT_R11G11B10_FLOAT, VK_FORMAT_B10G11R11_UFLOAT_PACK32},
               {DXGI_FORMAT_R9G9B9E5_SHAREDEXP, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32},
               {DXGI_FORMAT_A8_UNORM, VK_FORMAT_A8_UNORM_KHR},
               {DXGI_FORMAT_BC1_UNORM, VK_FORMAT_BC1_RGBA_UNORM_BLOCK},
               {DXGI_FORMAT_BC1_UNORM_SRGB, VK_FORMAT_BC1_RGBA_SRGB_BLOCK},
               {DXGI_FORMAT_R24G8_TYPELESS, VK_FORMAT_D24_UNORM_S8_UINT},
               {DXGI_FORMAT_UNKNOWN, VK_FORMAT_UNDEFINED},
            };

            for (uint32_t c = 0; c < ARRAY_SIZE(vkd3d_rt); c++)
               CHECK(d3d12_panvk_rtv_vk_format((uint32_t)vkd3d_rt[c].dxgi) ==
                        vkd3d_rt[c].vk,
                     "render target format converts like vkd3d_formats");
         }

         /* 采样数：编译与设状态共用的换算收 1、2、4、8、16（多重采样按格式能力
          * 放开后的五档），其余返回 0。 */
         CHECK(d3d12_panvk_sample_count(1) == VK_SAMPLE_COUNT_1_BIT &&
                  d3d12_panvk_sample_count(2) == VK_SAMPLE_COUNT_2_BIT &&
                  d3d12_panvk_sample_count(4) == VK_SAMPLE_COUNT_4_BIT &&
                  d3d12_panvk_sample_count(8) == VK_SAMPLE_COUNT_8_BIT &&
                  d3d12_panvk_sample_count(16) == VK_SAMPLE_COUNT_16_BIT,
               "sample counts 1, 2, 4, 8 and 16 convert to their Vulkan bits");
         CHECK(d3d12_panvk_sample_count(0) == 0 &&
                  d3d12_panvk_sample_count(3) == 0 &&
                  d3d12_panvk_sample_count(32) == 0,
               "sample counts 0, 3 and 32 convert to 0");

         d3d12_log_set_sink(draw_gfx_log_count_format, &rejected_lines);
         depth = VK_FORMAT_MAX_ENUM;
         stencil = VK_FORMAT_MAX_ENUM;
         hr = d3d12_panvk_draw_dsv_formats(DXGI_FORMAT_R8G8B8A8_UNORM, &depth,
                                           &stencil);
         CHECK(hr == E_INVALIDARG && depth == VK_FORMAT_UNDEFINED &&
                  stencil == VK_FORMAT_UNDEFINED,
               "DSV format 28 (R8G8B8A8_UNORM, no depth aspect) is rejected "
               "with E_INVALIDARG and both aspects empty");
         hr = d3d12_panvk_draw_dsv_formats(DXGI_FORMAT_R8G8B8A8_UNORM, &depth,
                                           &stencil);
         CHECK(hr == E_INVALIDARG,
               "DSV format 28 is rejected again with E_INVALIDARG");
         hr = d3d12_panvk_draw_dsv_formats(DXGI_FORMAT_R8G8_UNORM, &depth,
                                           &stencil);
         CHECK(hr == E_INVALIDARG,
               "DSV format 49 (R8G8_UNORM) is rejected with E_INVALIDARG");
         d3d12_log_set_sink(draw_gfx_log_discard, NULL);
         CHECK(rejected_lines == 2,
               "the DSV rejection line is written once per format value "
               "(28 twice and 49 once give two lines)");
      }

      /* 两组参数各交一次：绑两段与设状态经真后端表，读回核对。 */
      hr = backend->cmd->cmd_pool_create(&table_dev, &table_pool);
      CHECK(hr == S_OK && table_pool != NULL,
            "backend cmd_pool_create built a pool for the pipeline state "
            "cases");
      if (hr == S_OK && table_pool != NULL) {
         hr = backend->cmd->cmdbuf_acquire(&table_dev, table_pool, NULL,
                                      &table_cmdbuf);
         CHECK(hr == S_OK && table_cmdbuf != NULL,
               "backend cmdbuf_acquire handed out a command buffer for the "
               "pipeline state cases");
      }
      if (table_cmdbuf != NULL) {
         hr = backend->cmd->cmd_set_gfx_state(&table_dev, table_cmdbuf, NULL, 0);
         CHECK(hr == E_FAIL,
               "backend cmd_set_gfx_state rejects a NULL pipeline state info");

         /* 第一组：内部管线——只有顶点、点拓扑、没有渲染目标。剔除、填充
          * 与正面取 D3D12 缺省（背面剔除、实心、顺时针）；深度格式 UNKNOWN
          * 使运行时把静态深度测试按关。 */
         table_info_internal(&info);
         hr = backend->cmd->cmd_bind_gfx_shaders(&table_dev, table_cmdbuf, vs_point,
                                            NULL, NULL, NULL, NULL, NULL,
                                            NULL);
         CHECK(hr == S_OK,
               "the vertex-only shaders bound via the backend table");
         hr = backend->cmd->cmd_set_gfx_state(&table_dev, table_cmdbuf, &info, 0);
         CHECK(hr == S_OK,
               "the internal-pipeline info set via the backend table");
         memset(&got, 0, sizeof(got));
         CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, table_cmdbuf,
                                                           &got),
               "the internal-pipeline state reads back");
         CHECK(got.cull_mode == VK_CULL_MODE_BACK_BIT &&
                  got.fill_mode == VK_POLYGON_MODE_FILL &&
                  got.front_face == VK_FRONT_FACE_CLOCKWISE,
               "the internal pipeline reads back the default cull, fill and "
               "front face");
         CHECK(got.depth_test_enable == false && got.depth_write_enable == false,
               "the internal pipeline reads back the depth test off (no depth "
               "attachment format) and the depth write default");
         CHECK(got.color_blend_enable_0 == false &&
                  got.rasterization_samples == VK_SAMPLE_COUNT_1_BIT,
               "the internal pipeline reads back no blending and one sample");

         /* 第二组：顶点加像素——三角形、一个 R8G8B8A8_UNORM、两个属性。 */
         table_info_vertex_pixel(&info);
         hr = backend->cmd->cmd_bind_gfx_shaders(&table_dev, table_cmdbuf, vs_tri,
                                            NULL, NULL, NULL, NULL, NULL,
                                            ps_tri);
         CHECK(hr == S_OK,
               "the vertex and fragment shaders bound via the backend table");
         hr = backend->cmd->cmd_set_gfx_state(&table_dev, table_cmdbuf, &info, 0);
         CHECK(hr == S_OK,
               "the vertex-and-fragment info set via the backend table");
         memset(&got, 0, sizeof(got));
         CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, table_cmdbuf,
                                                           &got),
               "the vertex-and-fragment state reads back");
         CHECK(got.cull_mode == VK_CULL_MODE_BACK_BIT &&
                  got.fill_mode == VK_POLYGON_MODE_FILL &&
                  got.front_face == VK_FRONT_FACE_CLOCKWISE,
               "the vertex-and-fragment pipeline reads back the default "
               "cull, fill and front face");
         CHECK(got.depth_test_enable == false && got.depth_write_enable == false,
               "the vertex-and-fragment pipeline reads back the depth test "
               "off (no depth attachment format) and the depth write default");
         CHECK(got.color_blend_enable_0 == false &&
                  got.rasterization_samples == VK_SAMPLE_COUNT_1_BIT,
               "the vertex-and-fragment pipeline reads back no blending and "
               "one sample");

         /* 第三组：开发板实测的 draw_depth 管线状态——DepthEnable=1、
          * DepthWriteMask=1、DepthFunc=2（LESS）、一个渲染目标格式 28
          * （R8G8B8A8_UNORM）、DSVFormat=40（D32_FLOAT）。深度格式换得出
          * 时渲染信息带深度附件格式，读回的静态深度测试是开。 */
         table_info_vertex_pixel(&info);
         info.dsv_format = DXGI_FORMAT_D32_FLOAT;
         hr = backend->cmd->cmd_set_gfx_state(&table_dev, table_cmdbuf, &info, 0);
         CHECK(hr == S_OK,
               "the board draw_depth info (DSV format 40) set via the "
               "backend table");
         memset(&got, 0, sizeof(got));
         CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, table_cmdbuf,
                                                           &got),
               "the draw_depth state reads back");
         CHECK(got.depth_test_enable == true,
               "the draw_depth pipeline reads back the depth test on (D32 "
               "depth attachment format)");

         /* 第四组：DSVFormat=45（D24_UNORM_S8_UINT）带模板测试：两面
          * 比较 ALWAYS、通过时 REPLACE，读写掩码 0xff。 */
         table_info_vertex_pixel(&info);
         info.dsv_format = DXGI_FORMAT_D24_UNORM_S8_UINT;
         info.depth_stencil.stencil_test_enable = true;
         info.depth_stencil.front.pass_op = D3D12_VK_STENCIL_OP_REPLACE;
         info.depth_stencil.back.pass_op = D3D12_VK_STENCIL_OP_REPLACE;
         hr = backend->cmd->cmd_set_gfx_state(&table_dev, table_cmdbuf, &info, 0);
         CHECK(hr == S_OK,
               "the stencil-test info (DSV format 45) set via the backend "
               "table");
         memset(&got, 0, sizeof(got));
         CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, table_cmdbuf,
                                                           &got),
               "the stencil-test state reads back");
         CHECK(got.depth_test_enable == true,
               "the stencil-test pipeline reads back the depth test on (D24S8 "
               "depth attachment format)");

         /* 第五组：流输出——不光栅化（RasterizedStream 取"没有流送光栅化"，
          * 前端那一刻带上来的摘要没有片元段并置 rasterizer_discard_enable）与送去
          * 光栅化的流 1。两次设状态都成功，剔除、填充与正面照缺省，命令缓冲仍然
          * 结束。 */
         table_info_vertex_pixel(&info);
         info.has_pixel = false;
         info.raster.rasterizer_discard_enable = true;
         hr = backend->cmd->cmd_set_gfx_state(&table_dev, table_cmdbuf, &info, 0);
         CHECK(hr == S_OK,
               "the stream output info without rasterization (discard) set via "
               "the backend table");
         table_info_vertex_pixel(&info);
         info.raster.rasterization_stream = 1;
         hr = backend->cmd->cmd_set_gfx_state(&table_dev, table_cmdbuf, &info, 0);
         CHECK(hr == S_OK,
               "the stream output info with rasterization stream 1 set via the "
               "backend table");
         memset(&got, 0, sizeof(got));
         CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(ldev, table_cmdbuf,
                                                           &got),
               "the stream output state reads back");
         CHECK(got.cull_mode == VK_CULL_MODE_BACK_BIT &&
                  got.fill_mode == VK_POLYGON_MODE_FILL &&
                  got.front_face == VK_FRONT_FACE_CLOCKWISE,
               "the stream output pipeline keeps the default cull, fill and "
               "front face");

         /* 第六组：光栅化采样数。开发板实测的 uavonly_fsc_4/8/16 管线状态：
          * ForcedSampleCount 取 4、8、16，SampleDesc.Count=1，NumRenderTargets=0，
          * DSVFormat=UNKNOWN，SampleMask=0xffffffff；建立入口记下的计划是
          * forced=0、无附件采样数等于取值，光栅化采样数等于取值。设状态交给后端
          * 的 rasterizationSamples 必须是这个取值，不是 SampleDesc.Count 的 1。
          * 对照：noout_samples_4（取值 0、SampleDesc.Count=4、无附件）同样读回 4；
          * 有附件的管线（取值 4、一个单采样渲染目标）读回 1。 */
         {
            static const struct {
               unsigned forced;
               unsigned sample_count;
               unsigned render_targets;
               unsigned rasterization_samples;
               VkSampleCountFlagBits expected;
               const char *what;
            } raster_cases[] = {
               {4, 1, 0, 4, VK_SAMPLE_COUNT_4_BIT,
                "uavonly_fsc_4 (ForcedSampleCount 4, no attachment) sets 4 "
                "rasterization samples"},
               {8, 1, 0, 8, VK_SAMPLE_COUNT_8_BIT,
                "uavonly_fsc_8 (ForcedSampleCount 8, no attachment) sets 8 "
                "rasterization samples"},
               {16, 1, 0, 16, VK_SAMPLE_COUNT_16_BIT,
                "uavonly_fsc_16 (ForcedSampleCount 16, no attachment) sets 16 "
                "rasterization samples"},
               {0, 4, 0, 4, VK_SAMPLE_COUNT_4_BIT,
                "noout_samples_4 (SampleDesc.Count 4, no attachment) sets 4 "
                "rasterization samples"},
               {4, 1, 1, 1, VK_SAMPLE_COUNT_1_BIT,
                "ForcedSampleCount 4 with one single-sample render target sets "
                "1 rasterization sample"},
            };
            unsigned c;

            for (c = 0; c < ARRAY_SIZE(raster_cases); c++) {
               table_info_vertex_pixel(&info);
               info.render_target_count = raster_cases[c].render_targets;
               if (raster_cases[c].render_targets == 0)
                  info.render_target_formats[0] = DXGI_FORMAT_UNKNOWN;
               info.sample_count = raster_cases[c].sample_count;
               info.sample_mask = 0xffffffffu;
               info.raster.forced_sample_count = raster_cases[c].forced;
               info.fsc.forced = raster_cases[c].render_targets != 0
                                    ? raster_cases[c].forced
                                    : 0;
               info.fsc.no_attachment_samples =
                  raster_cases[c].render_targets == 0
                     ? raster_cases[c].rasterization_samples
                     : 0;
               info.fsc.widen = raster_cases[c].render_targets != 0 &&
                                raster_cases[c].forced > 1;
               info.rasterization_samples =
                  raster_cases[c].rasterization_samples;
               hr = backend->cmd->cmd_set_gfx_state(&table_dev, table_cmdbuf, &info,
                                               0);
               CHECK(hr == S_OK, raster_cases[c].what);
               memset(&got, 0, sizeof(got));
               CHECK(panvk_d3d12_internal_cmd_gfx_state_for_test(
                        ldev, table_cmdbuf, &got),
                     "the rasterization sample state reads back");
               printf("  info %s: rasterization_samples=%u (expected %u)\n",
                      raster_cases[c].what, (unsigned)got.rasterization_samples,
                      (unsigned)raster_cases[c].expected);
               CHECK(got.rasterization_samples == raster_cases[c].expected,
                     raster_cases[c].what);
            }
         }

         hr = backend->cmd->cmdbuf_end(&table_dev, table_cmdbuf);
         CHECK(hr == S_OK,
               "backend cmdbuf_end ended the recording after the pipeline "
               "state cases");
      }
      if (table_pool != NULL)
         backend->cmd->cmd_pool_destroy(&table_dev, table_pool);
   }

   /* 场景 11：纹理拷贝三项经真的后端表（D12-DRAW-TCOPY 的转接）。前端结构
    * 按换算好的取值交：图像到缓冲、缓冲到图像、图像到图像各一次；12 字节
    * 纹素格式按行拆成四段再一次，区域个数与次序原样交下去（换算处不合并、
    * 不拆分）。设备与内部逻辑设备为空时三项各拒绝一次；区域个数 0 配空数组
    * 由 PanVK 一侧写原因拒绝。命令缓冲随后仍然结束。 */
   if (color.image != VK_NULL_HANDLE && copy_dst != VK_NULL_HANDLE &&
       twelve != VK_NULL_HANDLE && draw_vb != VK_NULL_HANDLE) {
      extern const struct d3d12_device_backend d3d12_device_backend_panvk;
      const struct d3d12_device_backend *backend =
         &d3d12_device_backend_panvk;
      const struct d3d12_draw_image_copy_region table_region = {
         .buffer_offset = 0,
         .buffer_row_length = 0,
         .buffer_image_height = 0,
         .aspects = D3D12_IMAGE_ASPECT_COLOR,
         .mip_level = 0,
         .base_array_layer = 0,
         .layer_count = 1,
         .image_offset = {0, 0, 0},
         .image_extent = {DRAW_WIDTH, DRAW_HEIGHT, 1},
      };
      const struct d3d12_draw_image_copy table_image_copy = {
         .src_aspects = D3D12_IMAGE_ASPECT_COLOR,
         .src_mip_level = 0,
         .src_base_array_layer = 0,
         .src_layer_count = 1,
         .src_offset = {0, 0, 0},
         .dst_aspects = D3D12_IMAGE_ASPECT_COLOR,
         .dst_mip_level = 0,
         .dst_base_array_layer = 0,
         .dst_layer_count = 1,
         .dst_offset = {0, 0, 0},
         .extent = {DRAW_WIDTH, DRAW_HEIGHT, 1},
      };
      struct d3d12_draw_image_copy_region table_rows[4];
      struct d3d12_device table_dev = { 0 };
      struct d3d12_device table_no_logical = { 0 };
      void *table_pool = NULL;
      void *table_cmdbuf = NULL;
      HRESULT hr;

      printf("  -- D12-DRAW-TCOPY backend table (panvk) --\n");

      hr = backend->cmd->cmd_copy_image_to_buffer(NULL, NULL, NULL, NULL, 1,
                                             &table_region);
      CHECK(hr == E_FAIL,
            "backend cmd_copy_image_to_buffer rejects a NULL device");
      hr = backend->cmd->cmd_copy_buffer_to_image(&table_no_logical, NULL, NULL,
                                             NULL, 1, &table_region);
      CHECK(hr == E_FAIL,
            "backend cmd_copy_buffer_to_image rejects a device without a "
            "logical device");
      hr = backend->cmd->cmd_copy_image(&table_no_logical, NULL, NULL, NULL, 1,
                                   &table_image_copy);
      CHECK(hr == E_FAIL,
            "backend cmd_copy_image rejects a device without a logical device");

      for (uint32_t i = 0; i < ARRAY_SIZE(table_rows); i++) {
         table_rows[i] = table_region;
         table_rows[i].buffer_offset = (uint64_t)i * TCOPY_ROW_PITCH;
         table_rows[i].image_offset[1] = (int32_t)i;
         table_rows[i].image_extent[0] = TCOPY_WIDTH;
         table_rows[i].image_extent[1] = 1;
      }

      table_dev.logical_device = ldev;
      hr = backend->cmd->cmd_pool_create(&table_dev, &table_pool);
      CHECK(hr == S_OK && table_pool != NULL,
            "backend cmd_pool_create built a pool for the texture copy cases");
      if (hr == S_OK && table_pool != NULL) {
         hr = backend->cmd->cmdbuf_acquire(&table_dev, table_pool, NULL,
                                      &table_cmdbuf);
         CHECK(hr == S_OK && table_cmdbuf != NULL,
               "backend cmdbuf_acquire handed out a command buffer for the "
               "texture copy cases");
      }
      if (table_cmdbuf != NULL) {
         hr = backend->cmd->cmd_copy_image_to_buffer(&table_dev, table_cmdbuf,
                                                (void *)color.image,
                                                (void *)draw_vb, 1,
                                                &table_region);
         CHECK(hr == S_OK,
               "backend cmd_copy_image_to_buffer recorded the copy");
         hr = backend->cmd->cmd_copy_buffer_to_image(&table_dev, table_cmdbuf,
                                                (void *)draw_vb,
                                                (void *)color.image, 1,
                                                &table_region);
         CHECK(hr == S_OK,
               "backend cmd_copy_buffer_to_image recorded the copy");
         hr = backend->cmd->cmd_copy_image(&table_dev, table_cmdbuf,
                                      (void *)color.image, (void *)copy_dst, 1,
                                      &table_image_copy);
         CHECK(hr == S_OK, "backend cmd_copy_image recorded the copy");
         hr = backend->cmd->cmd_copy_image_to_buffer(
            &table_dev, table_cmdbuf, (void *)twelve, (void *)draw_vb,
            ARRAY_SIZE(table_rows), table_rows);
         CHECK(hr == S_OK,
               "backend cmd_copy_image_to_buffer recorded four one-row "
               "segments without merging them");
         hr = backend->cmd->cmd_copy_image_to_buffer(&table_dev, table_cmdbuf,
                                                (void *)color.image,
                                                (void *)draw_vb, 0, NULL);
         CHECK(hr == E_FAIL,
               "backend cmd_copy_image_to_buffer rejects a zero region count");

         hr = backend->cmd->cmdbuf_end(&table_dev, table_cmdbuf);
         CHECK(hr == S_OK,
               "backend cmdbuf_end ended the recording after the texture copy "
               "cases");
      }
      if (table_pool != NULL)
         backend->cmd->cmd_pool_destroy(&table_dev, table_pool);
   }

   /* 场景 12：纹理拷贝三项经假后端核对参数、次序与失败注入。假后端不读设备，
    * 设备对象取零值即可；区域取两项，逐字段核对到达的区域个数、缓冲偏移、
    * 行距、图像高度、aspect、mip、层范围、图像偏移与尺寸，图像之间的拷贝另
    * 核两端的子资源与偏移。 */
   {
      const struct d3d12_device_backend *backend = d3d12_fake_backend_table();
      const struct d3d12_draw_image_copy_region fake_regions[2] = {
         {.buffer_offset = 0,
          .buffer_row_length = 64,
          .buffer_image_height = 2,
          .aspects = D3D12_IMAGE_ASPECT_COLOR,
          .mip_level = 1,
          .base_array_layer = 2,
          .layer_count = 3,
          .image_offset = {4, 5, 0},
          .image_extent = {16, 8, 1}},
         {.buffer_offset = 768,
          .buffer_row_length = 0,
          .buffer_image_height = 0,
          .aspects = D3D12_IMAGE_ASPECT_DEPTH,
          .mip_level = 0,
          .base_array_layer = 0,
          .layer_count = 1,
          .image_offset = {0, 1, 0},
          .image_extent = {64, 1, 1}},
      };
      const struct d3d12_draw_image_copy fake_image_copy = {
         .src_aspects = D3D12_IMAGE_ASPECT_COLOR,
         .src_mip_level = 0,
         .src_base_array_layer = 1,
         .src_layer_count = 2,
         .src_offset = {1, 2, 0},
         .dst_aspects = D3D12_IMAGE_ASPECT_COLOR,
         .dst_mip_level = 2,
         .dst_base_array_layer = 3,
         .dst_layer_count = 1,
         .dst_offset = {7, 8, 0},
         .extent = {32, 16, 1},
      };
      struct d3d12_device fake_dev = { 0 };
      void *fake_cmdbuf = (void *)(uintptr_t)0x2400;
      void *fake_image = (void *)(uintptr_t)0x2401;
      void *fake_buffer = (void *)(uintptr_t)0x2402;
      void *fake_dst_image = (void *)(uintptr_t)0x2403;
      HRESULT hr;

      printf("  -- D12-DRAW-TCOPY backend table (fake) --\n");
      d3d12_fake_backend_reset();

      hr = backend->cmd->cmd_copy_image_to_buffer(&fake_dev, fake_cmdbuf,
                                             fake_image, fake_buffer, 2,
                                             fake_regions);
      CHECK(hr == S_OK && d3d12_fake_backend_draw_call(0) != NULL &&
               strcmp(d3d12_fake_backend_draw_call(0)->name,
                      "draw:copy_image_to_buffer") == 0 &&
               d3d12_fake_backend_draw_call(0)->cmdbuf == fake_cmdbuf &&
               d3d12_fake_backend_draw_call(0)->copy_src_image == fake_image &&
               d3d12_fake_backend_draw_call(0)->copy_buffer == fake_buffer &&
               d3d12_fake_backend_draw_call(0)->copy_region_count == 2 &&
               d3d12_fake_backend_draw_call(0)->copy_regions[0].buffer_offset ==
                  0 &&
               d3d12_fake_backend_draw_call(0)->copy_regions[0].row_length ==
                  64 &&
               d3d12_fake_backend_draw_call(0)->copy_regions[0].image_height ==
                  2 &&
               d3d12_fake_backend_draw_call(0)->copy_regions[0].aspects ==
                  D3D12_IMAGE_ASPECT_COLOR &&
               d3d12_fake_backend_draw_call(0)->copy_regions[0].mip_level == 1 &&
               d3d12_fake_backend_draw_call(0)->copy_regions[0].base_layer == 2 &&
               d3d12_fake_backend_draw_call(0)->copy_regions[0].layer_count ==
                  3 &&
               d3d12_fake_backend_draw_call(0)->copy_regions[0].offset[0] == 4 &&
               d3d12_fake_backend_draw_call(0)->copy_regions[0].offset[1] == 5 &&
               d3d12_fake_backend_draw_call(0)->copy_regions[0].extent[0] ==
                  16 &&
               d3d12_fake_backend_draw_call(0)->copy_regions[0].extent[1] == 8 &&
               d3d12_fake_backend_draw_call(0)->copy_regions[1].buffer_offset ==
                  768 &&
               d3d12_fake_backend_draw_call(0)->copy_regions[1].row_length ==
                  0 &&
               d3d12_fake_backend_draw_call(0)->copy_regions[1].aspects ==
                  D3D12_IMAGE_ASPECT_DEPTH &&
               d3d12_fake_backend_draw_call(0)->copy_regions[1].layer_count ==
                  1 &&
               d3d12_fake_backend_draw_call(0)->copy_regions[1].offset[1] == 1 &&
               d3d12_fake_backend_draw_call(0)->copy_regions[1].extent[0] == 64 &&
               d3d12_fake_backend_draw_call(0)->copy_regions[1].extent[1] == 1,
            "fake cmd_copy_image_to_buffer received the regions unchanged");

      hr = backend->cmd->cmd_copy_buffer_to_image(&fake_dev, fake_cmdbuf,
                                             fake_buffer, fake_dst_image, 1,
                                             fake_regions);
      CHECK(hr == S_OK && d3d12_fake_backend_draw_call(1) != NULL &&
               strcmp(d3d12_fake_backend_draw_call(1)->name,
                      "draw:copy_buffer_to_image") == 0 &&
               d3d12_fake_backend_draw_call(1)->copy_buffer == fake_buffer &&
               d3d12_fake_backend_draw_call(1)->copy_dst_image ==
                  fake_dst_image &&
               d3d12_fake_backend_draw_call(1)->copy_region_count == 1 &&
               d3d12_fake_backend_draw_call(1)->copy_regions[0].buffer_offset ==
                  0 &&
               d3d12_fake_backend_draw_call(1)->copy_regions[0].row_length ==
                  64,
            "fake cmd_copy_buffer_to_image received the region unchanged");

      hr = backend->cmd->cmd_copy_image(&fake_dev, fake_cmdbuf, fake_image,
                                   fake_dst_image, 1, &fake_image_copy);
      CHECK(hr == S_OK && d3d12_fake_backend_draw_call(2) != NULL &&
               strcmp(d3d12_fake_backend_draw_call(2)->name,
                      "draw:copy_image") == 0 &&
               d3d12_fake_backend_draw_call(2)->copy_src_image == fake_image &&
               d3d12_fake_backend_draw_call(2)->copy_dst_image ==
                  fake_dst_image &&
               d3d12_fake_backend_draw_call(2)->copy_region_count == 1 &&
               d3d12_fake_backend_draw_call(2)->copy_regions[0].aspects ==
                  D3D12_IMAGE_ASPECT_COLOR &&
               d3d12_fake_backend_draw_call(2)->copy_regions[0].mip_level == 0 &&
               d3d12_fake_backend_draw_call(2)->copy_regions[0].base_layer == 1 &&
               d3d12_fake_backend_draw_call(2)->copy_regions[0].layer_count ==
                  2 &&
               d3d12_fake_backend_draw_call(2)->copy_regions[0].offset[0] == 1 &&
               d3d12_fake_backend_draw_call(2)->copy_regions[0].offset[1] == 2 &&
               d3d12_fake_backend_draw_call(2)->copy_regions[0].dst_mip_level ==
                  2 &&
               d3d12_fake_backend_draw_call(2)->copy_regions[0].dst_base_layer ==
                  3 &&
               d3d12_fake_backend_draw_call(2)->copy_regions[0]
                     .dst_layer_count == 1 &&
               d3d12_fake_backend_draw_call(2)->copy_regions[0].dst_offset[0] ==
                  7 &&
               d3d12_fake_backend_draw_call(2)->copy_regions[0].dst_offset[1] ==
                  8 &&
               d3d12_fake_backend_draw_call(2)->copy_regions[0].extent[0] == 32 &&
               d3d12_fake_backend_draw_call(2)->copy_regions[0].extent[1] == 16,
            "fake cmd_copy_image received both subresources unchanged");

      /* 失败注入：三项各返回注入的 HRESULT，仍各记一条。 */
      d3d12_fake_backend_fail_cmd_copy_image_to_buffer(E_FAIL);
      hr = backend->cmd->cmd_copy_image_to_buffer(&fake_dev, fake_cmdbuf,
                                             fake_image, fake_buffer, 1,
                                             fake_regions);
      CHECK(hr == E_FAIL,
            "fake cmd_copy_image_to_buffer returns the injected failure");
      d3d12_fake_backend_fail_cmd_copy_buffer_to_image(E_OUTOFMEMORY);
      hr = backend->cmd->cmd_copy_buffer_to_image(&fake_dev, fake_cmdbuf,
                                             fake_buffer, fake_dst_image, 1,
                                             fake_regions);
      CHECK(hr == E_OUTOFMEMORY,
            "fake cmd_copy_buffer_to_image returns the injected failure");
      d3d12_fake_backend_fail_cmd_copy_image(E_FAIL);
      hr = backend->cmd->cmd_copy_image(&fake_dev, fake_cmdbuf, fake_image,
                                   fake_dst_image, 1, &fake_image_copy);
      CHECK(hr == E_FAIL,
            "fake cmd_copy_image returns the injected failure");
      CHECK(d3d12_fake_backend_draw_call_count() == 6,
            "the three copy entries recorded three successful and three "
            "injected calls");

      {
         static const char *const names[] = {
            "draw:copy_image_to_buffer", "draw:copy_buffer_to_image",
            "draw:copy_image",           "draw:copy_image_to_buffer",
            "draw:copy_buffer_to_image", "draw:copy_image",
         };
         bool order_ok =
            d3d12_fake_backend_step_count() >= (int)ARRAY_SIZE(names);

         for (unsigned i = 0; order_ok && i < ARRAY_SIZE(names); i++) {
            const char *step = d3d12_fake_backend_step((int)i);

            if (step == NULL || strcmp(step, names[i]) != 0)
               order_ok = false;
         }
         CHECK(order_ok,
               "the texture copy entries record the call order in the step "
               "table");
      }

      /* 失败注入恢复成功路径，后面的拆除不受影响。 */
      d3d12_fake_backend_fail_cmd_copy_image_to_buffer(S_OK);
      d3d12_fake_backend_fail_cmd_copy_buffer_to_image(S_OK);
      d3d12_fake_backend_fail_cmd_copy_image(S_OK);
   }

   /* 谓词与间接绘制两项经假后端：参数、失败注入与调用次序。 */
   indirect_fake_cases();

   /* 改状态的间接绘制一项经假后端：参数、补丁表与失败注入。 */
   istat_fake_cases();

   /* 转接处把前端描述换成 PanVK 一侧：逐字段核对，换算两次。 */
   istat_desc_convert_cases();

   /* 整张清颜色图像经真的后端表：此时 draw_mem 还没有释放。 */
   clear_color_image_backend_cases(ldev);

   /* 解析的 PanVK 一侧：此时 draw_mem 还没有释放，四张用例图像都绑在它上面。 */
   resolve_image_cases(ldev);

   /* 解析经后端表：同样绑在 draw_mem 上，两张用例图像在函数里建拆。 */
   resolve_backend_cases(ldev);

   if (gfx_pool != NULL)
      panvk_d3d12_internal_cmd_pool_destroy(ldev, gfx_pool);

   if (vs_point != NULL)
      panvk_d3d12_internal_gfx_shader_destroy(ldev, vs_point, NULL, NULL, NULL,
         NULL, NULL, ps_point);
   if (vs_tri != NULL)
      panvk_d3d12_internal_gfx_shader_destroy(ldev, vs_tri, NULL, NULL, NULL,
         NULL, NULL, ps_tri);
   if (draw_gfx_layouts_built(&gfx_layouts))
      panvk_d3d12_internal_binding_layouts_destroy(ldev, &gfx_layouts);

   if (draw_vb != VK_NULL_HANDLE)
      panvk_d3d12_internal_buffer_destroy(ldev, draw_vb);
   if (draw_ib != VK_NULL_HANDLE)
      panvk_d3d12_internal_buffer_destroy(ldev, draw_ib);

   drop_target(ldev, &color);
   drop_target(ldev, &depth);
   drop_target(ldev, &layered);
   if (twelve != VK_NULL_HANDLE)
      panvk_d3d12_internal_image_destroy(ldev, twelve);
   if (copy_dst != VK_NULL_HANDLE)
      panvk_d3d12_internal_image_destroy(ldev, copy_dst);
   panvk_d3d12_internal_memory_free(ldev, draw_mem);
   draw_mem = VK_NULL_HANDLE;

   printf("RESULT %s\n", failures == 0 ? "PASS" : "FAIL");
   return failures;
}
