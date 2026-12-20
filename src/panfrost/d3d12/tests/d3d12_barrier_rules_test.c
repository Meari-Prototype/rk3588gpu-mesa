/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 缓冲与全局屏障的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架
 * 约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 前半只 include d3d12_barrier_rules.h：D3D12DDI_RESOURCE_STATES 的每个状态位
 * 在图形列表（QueueFlags 0x1）上单独换算的期望值列成表逐个核对（加速结构状态
 * 是终身状态，不产生阶段与访问），再核 COMMON
 * （0）、GENERIC_READ 与两组组合（组合的期望由表逐位取并算出）；与着色器有关的
 * 三个状态位（顶点与常量缓冲、UNORDERED_ACCESS、非像素着色器资源）在计算列表
 * （开发板实测的 0x6，以及 0x2）与复制列表（0x4）上另列期望，其余状态位与队列
 * 无关（0x7、0x6、0x4 与 0x1 的结果相同）；拆分标志 0、1、2、3、4、8、5、6、
 * 0x10 与 0x80000000（未定取值）的判定逐个核对；UAV 屏障的两侧在 UNORDERED_
 * ACCESS 的换算之外另含加速结构的构建与拷贝阶段、加速结构的读写访问；组合
 * 容器不收录四个掩码都为空的一项。
 *
 * 后半经 d3d12_ddi_area_command_lists 装进命令列表表之后调用被测入口，与运行
 * 时走的是同一条路：pfnResourceBarrier（命令列表表 17）。设备用假后端与假运行
 * 时建出；转换的资源用提交缓冲与一张 64×64、4 级 mip、2 层、
 * R8G8B8A8_UNORM 的渲染目标纹理（8 个子资源）建出（模块文档
 * rk3588gpu-win/docs/d3d12/commands/buffer-barriers/testing.md）。用例与模块文档的"电脑上的
 * 检查"逐条对应：
 *   1. 按区填表：pfnResourceBarrier 非空；未实现的项（pfnDispatch）保持空。
 *   2. 转换：COPY_DEST→COPY_SOURCE 换算成 COPY 阶段的传输写→传输读；COMMON
 *      与 GENERIC_READ 的一对照字面期望核对。
 *   3. 一次调用只交一条屏障：两个转换项合成一条（掩码是两项的并），假后端只
 *      收到一次 cmd:barrier。
 *   4. UAV：资源为空与非空各一次，掩码相同：两侧都按 UNORDERED_ACCESS 换算。
 *      图形列表（0x1）含光栅化前的着色器、片元与计算着色器；计算列表（开发板
 *      实测的 0x6）只含计算着色器。
 *   5. 别名与区间：固定按全部阶段的内存写到读写；Type 4（未定取值）写一行
 *      原因、跳过，同一调用里其余项正常。
 *   6. 拆分标志：BEGIN_ONLY 什么也不做；END_ONLY 按完整屏障；3（BEGIN 与 END
 *      同置）与 0x10（未知位）写一行原因、跳过；4、8 按完整屏障（详细行记
 *      语义位）；BEGIN_ONLY 与完整屏障同一次调用时只合成完整屏障那项。
 *   7. 转换的资源：句柄为空与对象没有建出（本驱动无法创建对象时运行时能拿到的
 *      非空句柄）各写一次原因、不计入。纹理的转换按子资源判定：0、末个与
 *      0xFFFFFFFF 收下（掩码按状态换算），越界与 0xFFFFFFFE 写一行原因、
 *      跳过该项；纹理的别名与区间屏障与缓冲同规则、同掩码。
 *   8. Count 0 与 pBarriers 为空：Count 0 什么也不录；pBarriers 为空而 Count
 *      非 0 写一行原因、整次跳过。
 *   9. 状态转换表：已建（没有命令缓冲）与已关闭的列表各写一行原因、跳过，
 *      后端不被调到。
 *  10. 后端缺失：写一行原因、经 pfnSetCommandListErrorCb 报 E_FAIL 一次并进入
 *      出错态；出错态的屏障按"忽略"接受，不再报、后端不被调到。
 *  11. 加速结构状态的转换（两侧都是 0x400000）：不录屏障、不写原因；与合法项
 *      同一次调用时只合成合法那项。
 */
// 文档：D12-CMD-BBAR

#include "d3d12_adapter.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_barrier_rules.h"
#include "d3d12_cmd_dispatch.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_caps.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"

/* 放行门固定放行、能力回答的两个实验开关取缺省（d3d12_cmd_copy_test.c 同一
 * 写法）：OpenAdapter12 走真入口，不读这台电脑的开关与名单。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12cmdbbartest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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

static char sink_buf[128 * 1024];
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

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p++;
   }
   return n;
}

/* ---- 纯函数头：状态位的期望表 ----------------------------------------------- */

/* 每个状态位在图形列表（QueueFlags 0x1，队列的着色器阶段是光栅化前的着色器、
 * 片元与计算着色器）上单独换算的期望值，照 vkd3d-proton 的
 * vk_access_and_stage_flags_from_d3d12_resource_state（与 design.md"状态换算"
 * 一致）。表的全部状态位按位或应等于 D3D12_BARRIER_STATES_KNOWN（末尾核一遍，
 * 防漏列）。STREAM_OUT 按参考换成变换反馈的阶段与访问位；视频与着色率源按全部
 * 阶段与内存读写；加速结构状态是终身状态，本头不为它产生阶段与访问（表里为空，
 * 两侧都是它的转换因此不录屏障）。 */
static const struct {
   uint32_t state;
   uint64_t stages;
   uint64_t access;
} state_expect[] = {
   { D3D12DDI_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER,
     D3D12_CMD_STAGE_PRE_RASTERIZATION_SHADERS |
        D3D12_CMD_STAGE_FRAGMENT_SHADER | D3D12_CMD_STAGE_COMPUTE_SHADER |
        D3D12_CMD_STAGE_VERTEX_ATTRIBUTE_INPUT,
     D3D12_CMD_ACCESS_VERTEX_ATTRIBUTE_READ |
        D3D12_CMD_ACCESS_UNIFORM_READ | D3D12_CMD_ACCESS_SHADER_READ },
   { D3D12DDI_RESOURCE_STATE_INDEX_BUFFER,
     D3D12_CMD_STAGE_INDEX_INPUT,
     D3D12_CMD_ACCESS_INDEX_READ },
   { D3D12DDI_RESOURCE_STATE_RENDER_TARGET,
     D3D12_CMD_STAGE_COLOR_ATTACHMENT_OUTPUT,
     D3D12_CMD_ACCESS_COLOR_ATTACHMENT_READ |
        D3D12_CMD_ACCESS_COLOR_ATTACHMENT_WRITE },
   { D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS,
     D3D12_CMD_STAGE_PRE_RASTERIZATION_SHADERS |
        D3D12_CMD_STAGE_FRAGMENT_SHADER | D3D12_CMD_STAGE_COMPUTE_SHADER |
        D3D12_CMD_STAGE_CLEAR,
     D3D12_CMD_ACCESS_SHADER_READ | D3D12_CMD_ACCESS_SHADER_WRITE |
        D3D12_CMD_ACCESS_TRANSFER_WRITE },
   { D3D12DDI_RESOURCE_STATE_DEPTH_WRITE,
     D3D12_CMD_STAGE_EARLY_FRAGMENT_TESTS |
        D3D12_CMD_STAGE_LATE_FRAGMENT_TESTS,
     D3D12_CMD_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ |
        D3D12_CMD_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE },
   { D3D12DDI_RESOURCE_STATE_DEPTH_READ,
     D3D12_CMD_STAGE_EARLY_FRAGMENT_TESTS |
        D3D12_CMD_STAGE_LATE_FRAGMENT_TESTS,
     D3D12_CMD_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ },
   { D3D12DDI_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
     D3D12_CMD_STAGE_PRE_RASTERIZATION_SHADERS |
        D3D12_CMD_STAGE_COMPUTE_SHADER,
     D3D12_CMD_ACCESS_SHADER_READ },
   { D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
     D3D12_CMD_STAGE_FRAGMENT_SHADER,
     D3D12_CMD_ACCESS_SHADER_READ },
   { D3D12DDI_RESOURCE_STATE_STREAM_OUT,
     D3D12_CMD_STAGE_DRAW_INDIRECT | D3D12_CMD_STAGE_TRANSFORM_FEEDBACK,
     D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_WRITE |
        D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ |
        D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE },
   { D3D12DDI_RESOURCE_STATE_INDIRECT_ARGUMENT,
     D3D12_CMD_STAGE_DRAW_INDIRECT | D3D12_CMD_STAGE_COMPUTE_SHADER,
     D3D12_CMD_ACCESS_INDIRECT_COMMAND_READ | D3D12_CMD_ACCESS_SHADER_READ },
   { D3D12DDI_RESOURCE_STATE_COPY_DEST,
     D3D12_CMD_STAGE_COPY,
     D3D12_CMD_ACCESS_TRANSFER_WRITE },
   { D3D12DDI_RESOURCE_STATE_COPY_SOURCE,
     D3D12_CMD_STAGE_COPY,
     D3D12_CMD_ACCESS_TRANSFER_READ },
   { D3D12DDI_RESOURCE_STATE_RESOLVE_DEST,
     D3D12_CMD_STAGE_RESOLVE | D3D12_CMD_STAGE_COLOR_ATTACHMENT_OUTPUT,
     D3D12_CMD_ACCESS_TRANSFER_WRITE |
        D3D12_CMD_ACCESS_COLOR_ATTACHMENT_READ |
        D3D12_CMD_ACCESS_COLOR_ATTACHMENT_WRITE },
   { D3D12DDI_RESOURCE_STATE_RESOLVE_SOURCE,
     D3D12_CMD_STAGE_RESOLVE,
     D3D12_CMD_ACCESS_TRANSFER_READ },
   { D3D12DDI_RESOURCE_STATE_0020_VIDEO_DECODE_READ,
     D3D12_CMD_STAGE_ALL_COMMANDS,
     D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE },
   { D3D12DDI_RESOURCE_STATE_0020_VIDEO_DECODE_WRITE,
     D3D12_CMD_STAGE_ALL_COMMANDS,
     D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE },
   { D3D12DDI_RESOURCE_STATE_0020_VIDEO_PROCESS_READ,
     D3D12_CMD_STAGE_ALL_COMMANDS,
     D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE },
   { D3D12DDI_RESOURCE_STATE_0020_VIDEO_PROCESS_WRITE,
     D3D12_CMD_STAGE_ALL_COMMANDS,
     D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE },
   { D3D12DDI_RESOURCE_STATE_0060_VIDEO_ENCODE_READ,
     D3D12_CMD_STAGE_ALL_COMMANDS,
     D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE },
   { D3D12DDI_RESOURCE_STATE_0060_VIDEO_ENCODE_WRITE,
     D3D12_CMD_STAGE_ALL_COMMANDS,
     D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE },
   { D3D12DDI_RESOURCE_STATE_0062_SHADING_RATE_SOURCE,
     D3D12_CMD_STAGE_ALL_COMMANDS,
     D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE },
   { D3D12DDI_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
     D3D12_CMD_STAGE_NONE,
     D3D12_CMD_ACCESS_NONE },
};

/* 与着色器有关的三个状态位在计算列表与复制列表上的期望值。计算列表的队列
 * 着色器阶段只有计算着色器，复制列表没有着色器阶段（参考在复制队列上同样只留
 * 访问位）；顶点属性输入只在图形列表上加。0x6 是开发板实测的计算列表
 * QueueFlags，0x2 与 0x4 是单一类型位。 */
static const struct {
   uint32_t state;
   unsigned queue_flags;
   uint64_t stages;
   uint64_t access;
} queue_expect[] = {
   { D3D12DDI_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, 0x6,
     D3D12_CMD_STAGE_COMPUTE_SHADER,
     D3D12_CMD_ACCESS_UNIFORM_READ | D3D12_CMD_ACCESS_SHADER_READ },
   { D3D12DDI_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, 0x2,
     D3D12_CMD_STAGE_COMPUTE_SHADER,
     D3D12_CMD_ACCESS_UNIFORM_READ | D3D12_CMD_ACCESS_SHADER_READ },
   { D3D12DDI_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, 0x4,
     D3D12_CMD_STAGE_NONE,
     D3D12_CMD_ACCESS_UNIFORM_READ | D3D12_CMD_ACCESS_SHADER_READ },
   { D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS, 0x6,
     D3D12_CMD_STAGE_COMPUTE_SHADER | D3D12_CMD_STAGE_CLEAR,
     D3D12_CMD_ACCESS_SHADER_READ | D3D12_CMD_ACCESS_SHADER_WRITE |
        D3D12_CMD_ACCESS_TRANSFER_WRITE },
   { D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS, 0x2,
     D3D12_CMD_STAGE_COMPUTE_SHADER | D3D12_CMD_STAGE_CLEAR,
     D3D12_CMD_ACCESS_SHADER_READ | D3D12_CMD_ACCESS_SHADER_WRITE |
        D3D12_CMD_ACCESS_TRANSFER_WRITE },
   { D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS, 0x4,
     D3D12_CMD_STAGE_CLEAR,
     D3D12_CMD_ACCESS_SHADER_READ | D3D12_CMD_ACCESS_SHADER_WRITE |
        D3D12_CMD_ACCESS_TRANSFER_WRITE },
   { D3D12DDI_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, 0x6,
     D3D12_CMD_STAGE_COMPUTE_SHADER, D3D12_CMD_ACCESS_SHADER_READ },
   { D3D12DDI_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, 0x2,
     D3D12_CMD_STAGE_COMPUTE_SHADER, D3D12_CMD_ACCESS_SHADER_READ },
   { D3D12DDI_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, 0x4,
     D3D12_CMD_STAGE_NONE, D3D12_CMD_ACCESS_SHADER_READ },
};

/* 表里按位找期望值；找不到回假。组合的期望由它逐位取并算出。 */
static int
state_expect_lookup(uint32_t bit, uint64_t *stages, uint64_t *access)
{
   unsigned i;

   for (i = 0; i < sizeof(state_expect) / sizeof(state_expect[0]); i++) {
      if (state_expect[i].state == bit) {
         *stages |= state_expect[i].stages;
         *access |= state_expect[i].access;
         return 1;
      }
   }
   return 0;
}

static void
case_rules_state_bits(void)
{
   uint32_t known = 0;
   unsigned i;

   /* 每个状态位单独：换算与期望表一致；期望表的位合起来是已知位全集。 */
   for (i = 0; i < sizeof(state_expect) / sizeof(state_expect[0]); i++) {
      uint64_t stages = D3D12_CMD_STAGE_NONE;
      uint64_t access = D3D12_CMD_ACCESS_NONE;
      struct d3d12_cmd_rules_error err;

      CHECK(d3d12_barrier_states_convert(
         (D3D12DDI_RESOURCE_STATES)state_expect[i].state,
         D3D12DDI_COMMAND_QUEUE_FLAG_3D, "StateBefore", &err, &stages,
         &access) == 1);
      CHECK(stages == state_expect[i].stages);
      CHECK(access == state_expect[i].access);
      known |= state_expect[i].state;
   }
   CHECK(known == D3D12_BARRIER_STATES_KNOWN);

   /* COMMON（0）：全部阶段与内存读写。 */
   {
      uint64_t stages = D3D12_CMD_STAGE_NONE;
      uint64_t access = D3D12_CMD_ACCESS_NONE;
      struct d3d12_cmd_rules_error err;

      CHECK(d3d12_barrier_states_convert(D3D12DDI_RESOURCE_STATE_COMMON,
                                         D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                                         "StateBefore", &err, &stages,
                                         &access) == 1);
      CHECK(stages == D3D12_CMD_STAGE_ALL_COMMANDS);
      CHECK(access ==
            (D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE));
   }

   /* 组合：COPY_DEST | COPY_SOURCE 与 UNORDERED_ACCESS | COPY_DEST，期望由
    * 表逐位取并。 */
   {
      static const uint32_t combos[] = {
         D3D12DDI_RESOURCE_STATE_COPY_DEST | D3D12DDI_RESOURCE_STATE_COPY_SOURCE,
         D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS |
            D3D12DDI_RESOURCE_STATE_COPY_DEST,
      };
      unsigned c;

      for (c = 0; c < sizeof(combos) / sizeof(combos[0]); c++) {
         uint64_t stages = D3D12_CMD_STAGE_NONE;
         uint64_t access = D3D12_CMD_ACCESS_NONE;
         uint64_t want_stages = D3D12_CMD_STAGE_NONE;
         uint64_t want_access = D3D12_CMD_ACCESS_NONE;
         struct d3d12_cmd_rules_error err;
         uint32_t bits = combos[c];

         CHECK(d3d12_barrier_states_convert(
            (D3D12DDI_RESOURCE_STATES)combos[c], D3D12DDI_COMMAND_QUEUE_FLAG_3D,
            "StateBefore", &err, &stages, &access) == 1);
         while (bits != 0) {
            uint32_t bit = bits & (uint32_t)-(int32_t)bits;

            CHECK(state_expect_lookup(bit, &want_stages, &want_access));
            bits &= ~bit;
         }
         CHECK(stages == want_stages);
         CHECK(access == want_access);
      }
   }

   /* GENERIC_READ（SDK 的组合 0x1|0x2|0x40|0x80|0x200|0x800）：期望由表逐位
    * 取并；六个组成位现在都按具体阶段与访问换算，并集里没有全部阶段与内存
    * 读写。 */
   {
      uint64_t stages = D3D12_CMD_STAGE_NONE;
      uint64_t access = D3D12_CMD_ACCESS_NONE;
      uint64_t want_stages = D3D12_CMD_STAGE_NONE;
      uint64_t want_access = D3D12_CMD_ACCESS_NONE;
      struct d3d12_cmd_rules_error err;
      uint32_t bits = D3D12_BARRIER_STATE_GENERIC_READ;

      CHECK(bits == 0xac3u);
      CHECK(d3d12_barrier_states_convert(
         (D3D12DDI_RESOURCE_STATES)bits, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
         "StateBefore", &err, &stages, &access) == 1);
      while (bits != 0) {
         uint32_t bit = bits & (uint32_t)-(int32_t)bits;

         CHECK(state_expect_lookup(bit, &want_stages, &want_access));
         bits &= ~bit;
      }
      CHECK(stages == want_stages);
      CHECK(access == want_access);
      CHECK((stages & D3D12_CMD_STAGE_ALL_COMMANDS) == 0);
      CHECK((access & (D3D12_CMD_ACCESS_MEMORY_READ |
                       D3D12_CMD_ACCESS_MEMORY_WRITE)) == 0);
   }

   /* 图形状态的新掩码不含全部阶段与内存读写（收窄了）；STREAM_OUT 另按变换反馈
    * 换算，下面单独核精确位。 */
   {
      static const uint32_t graphics_states[] = {
         D3D12DDI_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER,
         D3D12DDI_RESOURCE_STATE_INDEX_BUFFER,
         D3D12DDI_RESOURCE_STATE_RENDER_TARGET,
         D3D12DDI_RESOURCE_STATE_DEPTH_WRITE,
         D3D12DDI_RESOURCE_STATE_DEPTH_READ,
         D3D12DDI_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
         D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
         D3D12DDI_RESOURCE_STATE_RESOLVE_DEST,
         D3D12DDI_RESOURCE_STATE_RESOLVE_SOURCE,
      };
      unsigned g;

      for (g = 0; g < sizeof(graphics_states) / sizeof(graphics_states[0]);
           g++) {
         uint64_t stages = D3D12_CMD_STAGE_NONE;
         uint64_t access = D3D12_CMD_ACCESS_NONE;
         struct d3d12_cmd_rules_error err;

         CHECK(d3d12_barrier_states_convert(
            (D3D12DDI_RESOURCE_STATES)graphics_states[g],
            D3D12DDI_COMMAND_QUEUE_FLAG_3D, "StateBefore", &err, &stages,
            &access) == 1);
         CHECK((stages & D3D12_CMD_STAGE_ALL_COMMANDS) == 0);
         CHECK((access & (D3D12_CMD_ACCESS_MEMORY_READ |
                          D3D12_CMD_ACCESS_MEMORY_WRITE)) == 0);
      }

      {
         uint64_t stages = D3D12_CMD_STAGE_NONE;
         uint64_t access = D3D12_CMD_ACCESS_NONE;
         struct d3d12_cmd_rules_error err;

         CHECK(d3d12_barrier_states_convert(D3D12DDI_RESOURCE_STATE_STREAM_OUT,
                                            D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                                            "StateBefore", &err, &stages,
                                            &access) == 1);
         CHECK(stages == (D3D12_CMD_STAGE_DRAW_INDIRECT |
                          D3D12_CMD_STAGE_TRANSFORM_FEEDBACK));
         CHECK(access == (D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_WRITE |
                          D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ |
                          D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE));
      }

      /* STREAM_OUT 与 COPY_SOURCE 组合：两组的阶段与访问取并。 */
      {
         uint64_t stages = D3D12_CMD_STAGE_NONE;
         uint64_t access = D3D12_CMD_ACCESS_NONE;
         struct d3d12_cmd_rules_error err;

         CHECK(d3d12_barrier_states_convert(
            D3D12DDI_RESOURCE_STATE_STREAM_OUT |
               D3D12DDI_RESOURCE_STATE_COPY_SOURCE,
            D3D12DDI_COMMAND_QUEUE_FLAG_3D, "StateBefore", &err, &stages,
            &access) == 1);
         CHECK(stages == (D3D12_CMD_STAGE_DRAW_INDIRECT |
                          D3D12_CMD_STAGE_TRANSFORM_FEEDBACK |
                          D3D12_CMD_STAGE_COPY));
         CHECK(access == (D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_WRITE |
                          D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ |
                          D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE |
                          D3D12_CMD_ACCESS_TRANSFER_READ));
      }

      /* 访问位补阶段：变换反馈的三位访问要求这一侧有变换反馈阶段；这一侧同步
       * 了顶点着色（阶段里有光栅化前的着色器）时另加间接绘制阶段。合成屏障时
       * 补，这里逐个核对。 */
      {
         CHECK(d3d12_barrier_stages_for_access(
                  D3D12_CMD_STAGE_PRE_RASTERIZATION_SHADERS,
                  D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_WRITE) ==
               (D3D12_CMD_STAGE_PRE_RASTERIZATION_SHADERS |
                D3D12_CMD_STAGE_TRANSFORM_FEEDBACK |
                D3D12_CMD_STAGE_DRAW_INDIRECT));
         CHECK(d3d12_barrier_stages_for_access(
                  D3D12_CMD_STAGE_PRE_RASTERIZATION_SHADERS |
                     D3D12_CMD_STAGE_FRAGMENT_SHADER,
                  D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ) ==
               (D3D12_CMD_STAGE_PRE_RASTERIZATION_SHADERS |
                D3D12_CMD_STAGE_FRAGMENT_SHADER |
                D3D12_CMD_STAGE_TRANSFORM_FEEDBACK |
                D3D12_CMD_STAGE_DRAW_INDIRECT));
         /* 没有同步顶点着色时只补变换反馈阶段。 */
         CHECK(d3d12_barrier_stages_for_access(
                  D3D12_CMD_STAGE_COPY,
                  D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE) ==
               (D3D12_CMD_STAGE_COPY | D3D12_CMD_STAGE_TRANSFORM_FEEDBACK));
         /* 没有这三位访问时原样返回。 */
         CHECK(d3d12_barrier_stages_for_access(
                  D3D12_CMD_STAGE_COPY, D3D12_CMD_ACCESS_TRANSFER_READ) ==
               D3D12_CMD_STAGE_COPY);
         /* 全阶段的阶段掩码里已有变换反馈，补两位不改变结果。 */
         CHECK(d3d12_barrier_stages_for_access(
                  D3D12_CMD_STAGE_ALL_COMMANDS,
                  D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_WRITE) ==
               D3D12_CMD_STAGE_ALL_COMMANDS);
      }
   }

   /* 加速结构状态：终身状态，本头不为它产生阶段与访问；两侧都是它的转换
    * 不进合成，全空的项也不计数。与一个合法的转换项同一次调用时只计入后者。 */
   {
      uint64_t stages = D3D12_CMD_STAGE_NONE;
      uint64_t access = D3D12_CMD_ACCESS_NONE;
      struct d3d12_cmd_rules_error err;
      struct d3d12_barrier_combine combine;

      CHECK(d3d12_barrier_states_convert(
         D3D12DDI_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
         D3D12DDI_COMMAND_QUEUE_FLAG_3D, "StateBefore", &err, &stages,
         &access) == 1);
      CHECK(stages == D3D12_CMD_STAGE_NONE);
      CHECK(access == D3D12_CMD_ACCESS_NONE);

      d3d12_barrier_combine_init(&combine);
      d3d12_barrier_combine_add(&combine, stages, access, stages, access);
      CHECK(combine.full_count == 0);
      CHECK(combine.src_stages == D3D12_CMD_STAGE_NONE);
      CHECK(combine.dst_access == D3D12_CMD_ACCESS_NONE);
      d3d12_barrier_combine_add(&combine, D3D12_CMD_STAGE_COPY,
                                D3D12_CMD_ACCESS_TRANSFER_WRITE,
                                D3D12_CMD_STAGE_COPY,
                                D3D12_CMD_ACCESS_TRANSFER_READ);
      CHECK(combine.full_count == 1);
      CHECK(combine.src_stages == D3D12_CMD_STAGE_COPY);
      CHECK(combine.dst_access == D3D12_CMD_ACCESS_TRANSFER_READ);
   }

   /* 未知位：0x80000000 与已知位全集之外的 0x02000000 都返回 0。 */
   {
      uint64_t stages = D3D12_CMD_STAGE_NONE;
      uint64_t access = D3D12_CMD_ACCESS_NONE;
      struct d3d12_cmd_rules_error err;

      CHECK(d3d12_barrier_states_convert(
         (D3D12DDI_RESOURCE_STATES)0x80000000u, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
         "StateBefore", &err, &stages, &access) == 0);
      CHECK(err.field != NULL && strcmp(err.field, "StateBefore") == 0);
      CHECK(err.value == 0x80000000u);
      CHECK(err.hr == E_INVALIDARG);
      CHECK(d3d12_barrier_states_convert(
         (D3D12DDI_RESOURCE_STATES)0x02000000u, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
         "StateAfter", &err, &stages, &access) == 0);
      CHECK(err.field != NULL && strcmp(err.field, "StateAfter") == 0);
   }

   /* 队列类型：与着色器有关的三个状态位按队列取阶段（queue_expect）；其余
    * 状态位与队列无关。QueueFlags 0x7（三类位都有）按最高类型位是图形列表，
    * 结果与 0x1 相同；没有类型位（0）时与复制列表相同（没有着色器阶段）。 */
   for (i = 0; i < sizeof(queue_expect) / sizeof(queue_expect[0]); i++) {
      uint64_t stages = D3D12_CMD_STAGE_NONE;
      uint64_t access = D3D12_CMD_ACCESS_NONE;

      CHECK(d3d12_barrier_states_convert(
         (D3D12DDI_RESOURCE_STATES)queue_expect[i].state,
         (D3D12DDI_COMMAND_QUEUE_FLAGS)queue_expect[i].queue_flags,
         "StateBefore", NULL, &stages, &access) == 1);
      CHECK(stages == queue_expect[i].stages);
      CHECK(access == queue_expect[i].access);
   }
   for (i = 0; i < sizeof(state_expect) / sizeof(state_expect[0]); i++) {
      static const unsigned flags[] = { 0x7, 0x6, 0x4, 0x0 };
      const uint32_t shader_states =
         D3D12DDI_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER |
         D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS |
         D3D12DDI_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      unsigned f;

      for (f = 0; f < sizeof(flags) / sizeof(flags[0]); f++) {
         uint64_t stages = D3D12_CMD_STAGE_NONE;
         uint64_t access = D3D12_CMD_ACCESS_NONE;
         uint64_t copy_stages = D3D12_CMD_STAGE_NONE;
         uint64_t copy_access = D3D12_CMD_ACCESS_NONE;

         if (flags[f] != 0x7 && (state_expect[i].state & shader_states) != 0) {
            /* 没有类型位与复制列表相同。 */
            if (flags[f] == 0x0) {
               CHECK(d3d12_barrier_states_convert(
                  (D3D12DDI_RESOURCE_STATES)state_expect[i].state,
                  (D3D12DDI_COMMAND_QUEUE_FLAGS)0x0, "StateBefore", NULL,
                  &stages, &access) == 1);
               CHECK(d3d12_barrier_states_convert(
                  (D3D12DDI_RESOURCE_STATES)state_expect[i].state,
                  D3D12DDI_COMMAND_QUEUE_FLAG_COPY, "StateBefore", NULL,
                  &copy_stages, &copy_access) == 1);
               CHECK(stages == copy_stages);
               CHECK(access == copy_access);
            }
            continue;
         }
         CHECK(d3d12_barrier_states_convert(
            (D3D12DDI_RESOURCE_STATES)state_expect[i].state,
            (D3D12DDI_COMMAND_QUEUE_FLAGS)flags[f], "StateBefore", NULL,
            &stages, &access) == 1);
         CHECK(stages == state_expect[i].stages);
         CHECK(access == state_expect[i].access);
      }
   }
}

/* 拆分标志：0、1、2、3、4、5、6、8、0x10 与 0x80000000（未定取值）。 */
static void
case_rules_flags(void)
{
   static const struct {
      uint32_t flags;
      enum d3d12_barrier_item_action action;
      const char *reason;
   } cases[] = {
      { 0x0, D3D12_BARRIER_ITEM_FULL, NULL },
      { 0x1, D3D12_BARRIER_ITEM_SKIP, NULL },
      { 0x2, D3D12_BARRIER_ITEM_FULL, NULL },
      { 0x3, D3D12_BARRIER_ITEM_REJECT, "combines BEGIN_ONLY and END_ONLY" },
      { 0x4, D3D12_BARRIER_ITEM_FULL, NULL },
      { 0x5, D3D12_BARRIER_ITEM_SKIP, NULL }, /* BEGIN_ONLY 压过语义位 */
      { 0x6, D3D12_BARRIER_ITEM_FULL, NULL },
      { 0x8, D3D12_BARRIER_ITEM_FULL, NULL },
      { 0x10, D3D12_BARRIER_ITEM_REJECT, "has unknown bits" },
      { 0x80000000u, D3D12_BARRIER_ITEM_REJECT, "has unknown bits" },
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      struct d3d12_cmd_rules_error err;
      enum d3d12_barrier_item_action action;

      memset(&err, 0, sizeof(err));
      action = d3d12_barrier_flags_plan(
         (D3D12DDI_RESOURCE_BARRIER_FLAGS)cases[i].flags, &err);
      CHECK(action == cases[i].action);
      if (cases[i].action == D3D12_BARRIER_ITEM_REJECT) {
         CHECK(err.field != NULL && strcmp(err.field, "Flags") == 0);
         CHECK(err.reason != NULL &&
               strcmp(err.reason, cases[i].reason) == 0);
         CHECK(err.value == cases[i].flags);
         CHECK(err.hr == E_INVALIDARG);
      }
   }

   /* 合成容器：init 清零；add 按位或并计数。 */
   {
      struct d3d12_barrier_combine combine;

      d3d12_barrier_combine_init(&combine);
      CHECK(combine.full_count == 0);
      CHECK(combine.src_stages == 0 && combine.dst_access == 0);
      d3d12_barrier_combine_add(&combine, 0x1, 0x2, 0x4, 0x8);
      d3d12_barrier_combine_add(&combine, 0x10, 0x20, 0x40, 0x80);
      CHECK(combine.full_count == 2);
      CHECK(combine.src_stages == (0x1 | 0x10));
      CHECK(combine.src_access == (0x2 | 0x20));
      CHECK(combine.dst_stages == (0x4 | 0x40));
      CHECK(combine.dst_access == (0x8 | 0x80));
   }
}

/* 转换屏障的子资源下标：0xFFFFFFFF 与小于子资源个数的值收下，其余写一行原因
 * （字段、取值、原因串与 HRESULT）。子资源个数按 0、1、8 与 64 位的大值各
 * 输入一遍。 */
static void
case_rules_subresource(void)
{
   static const struct {
      uint32_t subresource;
      uint64_t count;
      int accepted;
   } cases[] = {
      { 0, 8, 1 },
      { 7, 8, 1 },
      { 8, 8, 0 },
      { 0xFFFFFFFEu, 8, 0 },
      { 0xFFFFFFFFu, 8, 1 },
      { 0xFFFFFFFFu, 0, 1 },          /* 全部子资源与个数无关 */
      { 0, 0, 0 },                    /* 没有子资源的资源 */
      { 0, 1, 1 },
      { 1, 1, 0 },
      { 0xFFFFFFFEu, 0xFFFFFFFFull, 1 },
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      struct d3d12_cmd_rules_error err;
      int accepted;

      memset(&err, 0, sizeof(err));
      accepted = d3d12_barrier_subresource_plan(cases[i].subresource,
                                                cases[i].count, &err);
      CHECK(accepted == cases[i].accepted);
      if (!accepted) {
         CHECK(err.field != NULL && strcmp(err.field, "Subresource") == 0);
         CHECK(err.value == cases[i].subresource);
         CHECK(err.reason != NULL);
         CHECK(err.hr == E_INVALIDARG);
      }
   }
}

/* ---- 设备、适配器与表 ------------------------------------------------------ */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_fill_target;
static D3D12DDIARG_OPENADAPTER open_args;

/* 建出设备之后三类对象里的分配数（假后端把内部逻辑设备记作一个分配）。每个
 * 提交缓冲的堆加 1，拆掉后回到基线。 */
static UINT baseline_allocations;

static uint64_t heap_mem_dst[64];
static uint64_t heap_mem_src[64];
/* 资源私有内存的测试缓冲：长度随 d3d12_resource_private_size() 变化（取 96 个 uint64_t）。 */
static uint64_t res_mem_dst[96];
static uint64_t res_mem_src[96];
static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];
/* 列表对象内嵌根参数的两份状态（d3d12_cmd_root.h），私有内存给足。 */
static uint64_t list_mem[320];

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
   D3D12DDI_HRTTABLE hrt_table;
   struct d3d12_device_live_counts live;

   d3d12_fake_rt_init(&rt);
   d3d12_fake_backend_install();

   memset(&open_args, 0, sizeof(open_args));
   if (FAILED(d3d12_fake_rt_open(&rt, &open_args))) {
      fprintf(stderr, "FAIL: cannot open the test adapter\n");
      fails++;
      return;
   }

   memset(&hrt_table, 0, sizeof(hrt_table));
   hrt_table.handle = (void *)0xA11CE5u;
   {
      HRESULT hr = rt.funcs.pfnFillDDITable(
         open_args.hAdapter, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D,
         &cl_fill_target, sizeof(cl_fill_target), 0, hrt_table);

      if (FAILED(hr)) {
         fprintf(stderr, "FAIL: cannot fill the command list table\n");
         fails++;
      }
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
   d3d12_device_live_objects(&dev_mem, &live);
   baseline_allocations = live.allocations;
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
   d3d12_ddi_area_command_lists(&table_list);
}

/* ---- 缓冲、池、录制器与列表的辅助（d3d12_cmd_copy_test.c 同一写法） --------- */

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
   resource_desc.CreateAtVirtualAddress = 0;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)0x40000741u;
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(make_device(), &heap_desc, hHeap,
                                              hRTHeap, &resource_desc, NULL,
                                              session, hResource);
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
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* ---- 纹理（转换屏障的子资源判定要用） -------------------------------------- */

#define TEST_IMAGE_SIZE 65536ull
#define TEST_RT_RESOURCE 0x40000741u

/* 64×64、4 级 mip、2 层、R8G8B8A8_UNORM 的渲染目标纹理：子资源 8 个
 * （4 级 mip × 2 层 × 1 个平面）。 */
static uint64_t tex_heap_mem[128];
static uint64_t tex_res_mem[96];

static HRESULT
create_texture(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(tex_heap_mem, 0, sizeof(tex_heap_mem));
   memset(tex_res_mem, 0, sizeof(tex_res_mem));

   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = TEST_IMAGE_SIZE;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   resource_desc.Width = 64;
   resource_desc.Height = 64;
   resource_desc.DepthOrArraySize = 2;
   resource_desc.MipLevels = 4;
   resource_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   resource_desc.SampleDesc.Count = 1;
   resource_desc.SampleDesc.Quality = 0;
   resource_desc.Layout = D3D12DDI_TL_UNDEFINED;
   resource_desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   resource_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = tex_heap_mem;
   hRTHeap.handle = (void *)(uintptr_t)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = tex_res_mem;
   return core_table.pfnCreateHeapAndResource(make_device(), &heap_desc, hHeap,
                                              hRTHeap, &resource_desc, NULL,
                                              session, hResource);
}

static void
destroy_texture(void)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = tex_heap_mem;
   hResource.pDrvPrivate = tex_res_mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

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

/* 下一次建列表用的 QueueFlags：缺省是图形列表；UAV 一组临时改为开发板实测的
 * 计算列表取值 0x6，用完改回。 */
static D3D12DDI_COMMAND_QUEUE_FLAGS list_queue_flags =
   D3D12DDI_COMMAND_QUEUE_FLAG_3D;

static HRESULT
create_list(uint64_t *mem)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   memset(mem, 0, 64 * sizeof(uint64_t));
   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   args.QueueFlags = list_queue_flags;
   args.ID = 1;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = &rt;
   return core_table.pfnCreateCommandList(make_device(), &args, hList, hRTList);
}

static void
destroy_list(uint64_t *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   core_table.pfnDestroyCommandList(make_device(), hList);
}

static void
reset_list(uint64_t *mem)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;

   memset(&args, 0, sizeof(args));
   args.hDrvCommandRecorder.pDrvPrivate = recorder_mem;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnResetCommandList(hList, &args);
}

static void
close_list(uint64_t *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnCloseCommandList(hList);
}

/* 建池、录制器与列表并复位列表：回到录制态。 */
static void
begin_recording(uint64_t *mem)
{
   CHECK(create_pool() == S_OK);
   CHECK(create_recorder() == S_OK);
   set_recorder_target();
   CHECK(create_list(mem) == S_OK);
   reset_list(mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
}

static void
end_recording(uint64_t *mem)
{
   destroy_list(mem);
   {
      D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
      D3D12DDI_HCOMMANDPOOL_0040 hPool;
      D3D12DDI_HDEVICE hDevice = make_device();

      memset(&hRecorder, 0, sizeof(hRecorder));
      hRecorder.pDrvPrivate = recorder_mem;
      core_table.pfnDestroyCommandRecorder(hDevice, hRecorder);
      memset(&hPool, 0, sizeof(hPool));
      hPool.pDrvPrivate = pool_mem;
      core_table.pfnDestroyCommandPool(hDevice, hPool);
   }
}

/* ---- 屏障入口的调用辅助 ---------------------------------------------------- */

static D3D12DDIARG_RESOURCE_BARRIER_0022
transition_barrier(D3D12DDI_HRESOURCE hResource,
                   D3D12DDI_RESOURCE_STATES before,
                   D3D12DDI_RESOURCE_STATES after,
                   D3D12DDI_RESOURCE_BARRIER_FLAGS flags)
{
   D3D12DDIARG_RESOURCE_BARRIER_0022 barrier;

   memset(&barrier, 0, sizeof(barrier));
   barrier.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION;
   barrier.Flags = flags;
   barrier.Transition.hResource = hResource;
   barrier.Transition.Subresource = 0;
   barrier.Transition.StateBefore = before;
   barrier.Transition.StateAfter = after;
   return barrier;
}

static D3D12DDIARG_RESOURCE_BARRIER_0022
typed_barrier(D3D12DDI_RESOURCE_BARRIER_TYPE type,
              D3D12DDI_RESOURCE_BARRIER_FLAGS flags, void *resource_private)
{
   D3D12DDIARG_RESOURCE_BARRIER_0022 barrier;

   memset(&barrier, 0, sizeof(barrier));
   barrier.Type = type;
   barrier.Flags = flags;
   barrier.UAV.hResource.pDrvPrivate = resource_private;
   return barrier;
}

static void
call_barrier(uint64_t *mem, UINT count,
             const D3D12DDIARG_RESOURCE_BARRIER_0022 *barriers)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnResourceBarrier(hList, count, barriers);
}

/* 假后端记录里最后一笔；没有记录时返回 NULL。 */
static const struct d3d12_fake_backend_cmd_call *
last_cmd_call(void)
{
   int n = d3d12_fake_backend_cmd_call_count();

   return n > 0 ? d3d12_fake_backend_cmd_call(n - 1) : NULL;
}

/* 核对最后一笔记录是这次的全局屏障：名字与四个掩码。 */
static void
check_last_barrier(uint64_t src_stages, uint64_t src_access,
                   uint64_t dst_stages, uint64_t dst_access)
{
   const struct d3d12_fake_backend_cmd_call *rec = last_cmd_call();

   CHECK(rec != NULL && strcmp(rec->name, "cmd:barrier") == 0);
   CHECK(rec != NULL && rec->src_stages == src_stages);
   CHECK(rec != NULL && rec->src_access == src_access);
   CHECK(rec != NULL && rec->dst_stages == dst_stages);
   CHECK(rec != NULL && rec->dst_access == dst_access);
}

/* ---- 用例 ------------------------------------------------------------------ */

static void
case_table_entries(void)
{
   CHECK(cl_table.pfnResourceBarrier != NULL);
   /* 未实现的项保持桩之外的原样（零表上未被区覆盖即为空）；派发（下标 4）
    * 归派发入口，非空。 */
   CHECK(cl_table.pfnDispatch == d3d12_cmd_list_dispatch);
}

/* 转换：COPY_DEST→COPY_SOURCE 与 COMMON、GENERIC_READ 的一对，掩码照字面
 * 期望到达后端。 */
static void
case_transition_masks(void)
{
   D3D12DDI_HRESOURCE hDst;
   D3D12DDI_HRESOURCE hSrc;
   D3D12DDIARG_RESOURCE_BARRIER_0022 barriers[2];
   int n;

   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   CHECK(create_buffer(heap_mem_src, res_mem_src, 65536) == S_OK);
   memset(&hDst, 0, sizeof(hDst));
   hDst.pDrvPrivate = res_mem_dst;
   memset(&hSrc, 0, sizeof(hSrc));
   hSrc.pDrvPrivate = res_mem_src;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   /* COPY_DEST→COPY_SOURCE：COPY 阶段的传输写→传输读。 */
   barriers[0] =
      transition_barrier(hDst, D3D12DDI_RESOURCE_STATE_COPY_DEST,
                         D3D12DDI_RESOURCE_STATE_COPY_SOURCE,
                         D3D12DDI_RESOURCE_BARRIER_FLAG_NONE);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_barrier(D3D12_CMD_STAGE_COPY, D3D12_CMD_ACCESS_TRANSFER_WRITE,
                      D3D12_CMD_STAGE_COPY, D3D12_CMD_ACCESS_TRANSFER_READ);

   /* COMMON→COPY_DEST：源按全部阶段与内存读写（COMMON 的规定），目的按
    * COPY 的传输写。 */
   sink_reset();
   barriers[0] =
      transition_barrier(hDst, D3D12DDI_RESOURCE_STATE_COMMON,
                         D3D12DDI_RESOURCE_STATE_COPY_DEST,
                         D3D12DDI_RESOURCE_BARRIER_FLAG_NONE);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 2);
   check_last_barrier(D3D12_CMD_STAGE_ALL_COMMANDS,
                      D3D12_CMD_ACCESS_MEMORY_READ |
                         D3D12_CMD_ACCESS_MEMORY_WRITE,
                      D3D12_CMD_STAGE_COPY, D3D12_CMD_ACCESS_TRANSFER_WRITE);

   /* GENERIC_READ→COPY_DEST（图形列表）：六个组成位逐位换算取并——顶点与
    * 常量缓冲（队列的着色器阶段加顶点属性输入）、索引缓冲（索引输入）、非像素
    * 与像素着色器资源（光栅化之前与计算、片元）、间接参数（间接读加计算读）与
    * 拷贝源（传输读）。 */
   sink_reset();
   barriers[0] = transition_barrier(
      hDst, (D3D12DDI_RESOURCE_STATES)D3D12_BARRIER_STATE_GENERIC_READ,
      D3D12DDI_RESOURCE_STATE_COPY_DEST, D3D12DDI_RESOURCE_BARRIER_FLAG_NONE);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 3);
   check_last_barrier(
      D3D12_CMD_STAGE_VERTEX_ATTRIBUTE_INPUT |
         D3D12_CMD_STAGE_COMPUTE_SHADER | D3D12_CMD_STAGE_INDEX_INPUT |
         D3D12_CMD_STAGE_PRE_RASTERIZATION_SHADERS |
         D3D12_CMD_STAGE_FRAGMENT_SHADER | D3D12_CMD_STAGE_DRAW_INDIRECT |
         D3D12_CMD_STAGE_COPY,
      D3D12_CMD_ACCESS_VERTEX_ATTRIBUTE_READ | D3D12_CMD_ACCESS_UNIFORM_READ |
         D3D12_CMD_ACCESS_SHADER_READ | D3D12_CMD_ACCESS_INDEX_READ |
         D3D12_CMD_ACCESS_INDIRECT_COMMAND_READ |
         D3D12_CMD_ACCESS_TRANSFER_READ,
      D3D12_CMD_STAGE_COPY, D3D12_CMD_ACCESS_TRANSFER_WRITE);

   /* 未知状态位：写一行原因、跳过该项、不录屏障；随后的合法转换正常。 */
   sink_reset();
   barriers[0] =
      transition_barrier(hDst, (D3D12DDI_RESOURCE_STATES)0x80000000u,
                         D3D12DDI_RESOURCE_STATE_COPY_SOURCE,
                         D3D12DDI_RESOURCE_BARRIER_FLAG_NONE);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 3);
   CHECK(sink_contains("StateBefore=0x80000000"));
   CHECK(sink_contains("has unknown state bits"));

   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_buffer(heap_mem_src, res_mem_src);
}

/* 一次调用只交一条屏障：两个转换项合成一条，掩码是两项的并；假后端只收到
 * 一次 cmd:barrier。 */
static void
case_one_barrier_per_call(void)
{
   D3D12DDI_HRESOURCE hDst;
   D3D12DDI_HRESOURCE hSrc;
   D3D12DDIARG_RESOURCE_BARRIER_0022 barriers[2];
   int n;

   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   CHECK(create_buffer(heap_mem_src, res_mem_src, 65536) == S_OK);
   memset(&hDst, 0, sizeof(hDst));
   hDst.pDrvPrivate = res_mem_dst;
   memset(&hSrc, 0, sizeof(hSrc));
   hSrc.pDrvPrivate = res_mem_src;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   barriers[0] =
      transition_barrier(hDst, D3D12DDI_RESOURCE_STATE_COPY_DEST,
                         D3D12DDI_RESOURCE_STATE_COPY_SOURCE,
                         D3D12DDI_RESOURCE_BARRIER_FLAG_NONE);
   barriers[1] =
      transition_barrier(hSrc, D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS,
                         D3D12DDI_RESOURCE_STATE_COPY_DEST,
                         D3D12DDI_RESOURCE_BARRIER_FLAG_NONE);
   call_barrier(list_mem, 2, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   /* 列表是图形列表：UNORDERED_ACCESS 一侧取图形队列的着色器阶段加 CLEAR。 */
   check_last_barrier(
      D3D12_CMD_STAGE_COPY |
         (D3D12_CMD_STAGE_PRE_RASTERIZATION_SHADERS |
          D3D12_CMD_STAGE_FRAGMENT_SHADER | D3D12_CMD_STAGE_COMPUTE_SHADER |
          D3D12_CMD_STAGE_CLEAR),
      D3D12_CMD_ACCESS_TRANSFER_WRITE |
         (D3D12_CMD_ACCESS_SHADER_READ | D3D12_CMD_ACCESS_SHADER_WRITE),
      D3D12_CMD_STAGE_COPY,
      D3D12_CMD_ACCESS_TRANSFER_WRITE | D3D12_CMD_ACCESS_TRANSFER_READ);

   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_buffer(heap_mem_src, res_mem_src);
}

/* UAV 屏障两侧与 UNORDERED_ACCESS 状态转换的掩码。转换按状态位换算：图形列表
 * （0x1）上是队列的着色器阶段（光栅化前的着色器、片元与计算着色器）加 CLEAR；
 * 计算列表（0x6）上只有计算着色器加 CLEAR。像素着色器写 UAV 之后的 UAV 屏障
 * 因此等片元着色器。UAV 屏障（d3d12_barrier_uav_masks）在两侧的同一组掩码之上
 * 另加加速结构的构建与拷贝阶段与加速结构的读写访问（加速结构不能转换状态，
 * 只能经 UAV 屏障同步）。 */
#define UAV_ACCELERATION_STRUCTURE_STAGES                                     \
   (D3D12_CMD_STAGE_ACCELERATION_STRUCTURE_BUILD |                            \
    D3D12_CMD_STAGE_ACCELERATION_STRUCTURE_COPY)
#define UAV_ACCELERATION_STRUCTURE_ACCESS                                     \
   (D3D12_CMD_ACCESS_ACCELERATION_STRUCTURE_READ |                            \
    D3D12_CMD_ACCESS_ACCELERATION_STRUCTURE_WRITE)
#define UAV_GFX_STAGES                                                       \
   (D3D12_CMD_STAGE_PRE_RASTERIZATION_SHADERS |                              \
    D3D12_CMD_STAGE_FRAGMENT_SHADER | D3D12_CMD_STAGE_COMPUTE_SHADER |       \
    D3D12_CMD_STAGE_CLEAR)
#define UAV_COMPUTE_STAGES                                                   \
   (D3D12_CMD_STAGE_COMPUTE_SHADER | D3D12_CMD_STAGE_CLEAR)
#define UAV_ACCESS                                                           \
   (D3D12_CMD_ACCESS_SHADER_READ | D3D12_CMD_ACCESS_SHADER_WRITE |           \
    D3D12_CMD_ACCESS_TRANSFER_WRITE)
#define UAV_BARRIER_GFX_STAGES                                               \
   (UAV_GFX_STAGES | UAV_ACCELERATION_STRUCTURE_STAGES)
#define UAV_BARRIER_COMPUTE_STAGES                                           \
   (UAV_COMPUTE_STAGES | UAV_ACCELERATION_STRUCTURE_STAGES)
#define UAV_BARRIER_ACCESS                                                   \
   (UAV_ACCESS | UAV_ACCELERATION_STRUCTURE_ACCESS)

/* UAV 屏障的纯函数：两侧都按 UNORDERED_ACCESS 换算，另加加速结构的构建与
 * 拷贝阶段、加速结构的读写访问；两侧相同；图形与计算列表的着色器阶段随队列
 * 变化，加速结构的两阶段与两访问与队列无关。 */
static void
case_uav_masks(void)
{
   uint64_t src_stages, src_access, dst_stages, dst_access;
   struct d3d12_barrier_combine combine;

   src_stages = D3D12_CMD_STAGE_NONE;
   src_access = D3D12_CMD_ACCESS_NONE;
   dst_stages = D3D12_CMD_STAGE_NONE;
   dst_access = D3D12_CMD_ACCESS_NONE;
   d3d12_barrier_uav_masks(D3D12DDI_COMMAND_QUEUE_FLAG_3D, &src_stages,
                           &src_access, &dst_stages, &dst_access);
   CHECK(src_stages == UAV_BARRIER_GFX_STAGES);
   CHECK(dst_stages == UAV_BARRIER_GFX_STAGES);
   CHECK(src_access == UAV_BARRIER_ACCESS);
   CHECK(dst_access == UAV_BARRIER_ACCESS);

   /* 计算列表（开发板实测的 QueueFlags 0x6）：只有计算着色器加 CLEAR，加速
    * 结构的两阶段照在。 */
   src_stages = D3D12_CMD_STAGE_NONE;
   src_access = D3D12_CMD_ACCESS_NONE;
   dst_stages = D3D12_CMD_STAGE_NONE;
   dst_access = D3D12_CMD_ACCESS_NONE;
   d3d12_barrier_uav_masks((D3D12DDI_COMMAND_QUEUE_FLAGS)0x6u, &src_stages,
                           &src_access, &dst_stages, &dst_access);
   CHECK(src_stages == UAV_BARRIER_COMPUTE_STAGES);
   CHECK(dst_stages == UAV_BARRIER_COMPUTE_STAGES);
   CHECK(src_access == UAV_BARRIER_ACCESS);
   CHECK(dst_access == UAV_BARRIER_ACCESS);
   CHECK((src_stages & UAV_ACCELERATION_STRUCTURE_STAGES) ==
         UAV_ACCELERATION_STRUCTURE_STAGES);
   CHECK((src_access & UAV_ACCELERATION_STRUCTURE_ACCESS) ==
         UAV_ACCELERATION_STRUCTURE_ACCESS);

   /* 两侧都不是空掩码：进合成时计入一项。 */
   d3d12_barrier_combine_init(&combine);
   d3d12_barrier_combine_add(&combine, src_stages, src_access, dst_stages,
                             dst_access);
   CHECK(combine.full_count == 1);
   CHECK(combine.src_stages == UAV_BARRIER_COMPUTE_STAGES);
   CHECK(combine.src_access == UAV_BARRIER_ACCESS);
}

/* UAV：资源为空与非空各一次，掩码相同；图形列表与计算列表（开发板实测的
 * QueueFlags 0x6）各录一次。 */
static void
case_uav_barrier(void)
{
   D3D12DDI_HRESOURCE hDst;
   D3D12DDIARG_RESOURCE_BARRIER_0022 barriers[1];
   int n;

   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   memset(&hDst, 0, sizeof(hDst));
   hDst.pDrvPrivate = res_mem_dst;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   /* 资源为空（冲刷全部着色器写的常见形）。 */
   barriers[0] = typed_barrier(D3D12DDI_RESOURCE_BARRIER_TYPE_UAV,
                               D3D12DDI_RESOURCE_BARRIER_FLAG_NONE, NULL);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_barrier(UAV_BARRIER_GFX_STAGES, UAV_BARRIER_ACCESS,
                      UAV_BARRIER_GFX_STAGES, UAV_BARRIER_ACCESS);

   /* 资源非空：同一个掩码，资源只是提示。 */
   barriers[0] = typed_barrier(D3D12DDI_RESOURCE_BARRIER_TYPE_UAV,
                               D3D12DDI_RESOURCE_BARRIER_FLAG_NONE,
                               res_mem_dst);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 2);
   check_last_barrier(UAV_BARRIER_GFX_STAGES, UAV_BARRIER_ACCESS,
                      UAV_BARRIER_GFX_STAGES, UAV_BARRIER_ACCESS);
   end_recording(list_mem);

   /* 计算列表：只含计算着色器。转换 UNORDERED_ACCESS→NON_PIXEL_SHADER_RESOURCE
    * 同样随队列变化。 */
   list_queue_flags = (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6;
   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   n = d3d12_fake_backend_cmd_call_count();
   barriers[0] = typed_barrier(D3D12DDI_RESOURCE_BARRIER_TYPE_UAV,
                               D3D12DDI_RESOURCE_BARRIER_FLAG_NONE, NULL);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_barrier(UAV_BARRIER_COMPUTE_STAGES, UAV_BARRIER_ACCESS,
                      UAV_BARRIER_COMPUTE_STAGES, UAV_BARRIER_ACCESS);
   barriers[0] =
      transition_barrier(hDst, D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS,
                         D3D12DDI_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                         D3D12DDI_RESOURCE_BARRIER_FLAG_NONE);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 2);
   check_last_barrier(UAV_COMPUTE_STAGES, UAV_ACCESS,
                      D3D12_CMD_STAGE_COMPUTE_SHADER,
                      D3D12_CMD_ACCESS_SHADER_READ);
   end_recording(list_mem);
   list_queue_flags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;

   /* 图形列表上的同一个转换：目的含光栅化前的着色器。 */
   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   n = d3d12_fake_backend_cmd_call_count();
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_barrier(UAV_GFX_STAGES, UAV_ACCESS,
                      D3D12_CMD_STAGE_PRE_RASTERIZATION_SHADERS |
                         D3D12_CMD_STAGE_COMPUTE_SHADER,
                      D3D12_CMD_ACCESS_SHADER_READ);
   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
}

/* 加速结构状态的转换：缓冲终身处在这一状态、不再转换，两侧相同时什么也不录、
 * 也不写拒绝行；与一个合法的转换同一次调用时只合成合法那项（开发板实测的
 * 加速结构缓冲以这个状态建成，运行时转给驱动的只有 UAV 屏障）。 */
static void
case_acceleration_structure_state(void)
{
   D3D12DDI_HRESOURCE hDst;
   D3D12DDI_HRESOURCE hSrc;
   D3D12DDIARG_RESOURCE_BARRIER_0022 barriers[2];
   int n;

   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   CHECK(create_buffer(heap_mem_src, res_mem_src, 65536) == S_OK);
   memset(&hDst, 0, sizeof(hDst));
   hDst.pDrvPrivate = res_mem_dst;
   memset(&hSrc, 0, sizeof(hSrc));
   hSrc.pDrvPrivate = res_mem_src;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   barriers[0] = transition_barrier(
      hDst, D3D12DDI_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
      D3D12DDI_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
      D3D12DDI_RESOURCE_BARRIER_FLAG_NONE);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(!sink_contains("pfnResourceBarrier:"));

   barriers[0] = transition_barrier(
      hDst, D3D12DDI_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
      D3D12DDI_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
      D3D12DDI_RESOURCE_BARRIER_FLAG_NONE);
   barriers[1] =
      transition_barrier(hSrc, D3D12DDI_RESOURCE_STATE_COPY_DEST,
                         D3D12DDI_RESOURCE_STATE_COPY_SOURCE,
                         D3D12DDI_RESOURCE_BARRIER_FLAG_NONE);
   call_barrier(list_mem, 2, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_barrier(D3D12_CMD_STAGE_COPY, D3D12_CMD_ACCESS_TRANSFER_WRITE,
                      D3D12_CMD_STAGE_COPY, D3D12_CMD_ACCESS_TRANSFER_READ);

   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_buffer(heap_mem_src, res_mem_src);
}

/* 别名与区间：固定按全部阶段的内存写到读写；Type 4（未定取值）写一行原因、
 * 跳过该项，同一调用里其余项仍然合成。 */
static void
case_aliasing_ranged_types(void)
{
   D3D12DDI_HRESOURCE hDst;
   D3D12DDIARG_RESOURCE_BARRIER_0022 barriers[2];
   int n;

   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   memset(&hDst, 0, sizeof(hDst));
   hDst.pDrvPrivate = res_mem_dst;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   barriers[0] = typed_barrier(D3D12DDI_RESOURCE_BARRIER_TYPE_ALIASING,
                               D3D12DDI_RESOURCE_BARRIER_FLAG_NONE, res_mem_dst);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_barrier(D3D12_BARRIER_ALL_SRC_STAGES, D3D12_BARRIER_ALL_SRC_ACCESS,
                      D3D12_BARRIER_ALL_DST_STAGES,
                      D3D12_BARRIER_ALL_DST_ACCESS);

   barriers[0] = typed_barrier(D3D12DDI_RESOURCE_BARRIER_TYPE_0022_RANGED,
                               D3D12DDI_RESOURCE_BARRIER_FLAG_NONE, res_mem_dst);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 2);
   check_last_barrier(D3D12_BARRIER_ALL_SRC_STAGES, D3D12_BARRIER_ALL_SRC_ACCESS,
                      D3D12_BARRIER_ALL_DST_STAGES,
                      D3D12_BARRIER_ALL_DST_ACCESS);

   /* Type 4：写一行原因、跳过该项。 */
   sink_reset();
   barriers[0] = typed_barrier((D3D12DDI_RESOURCE_BARRIER_TYPE)4,
                               D3D12DDI_RESOURCE_BARRIER_FLAG_NONE, res_mem_dst);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 2);
   CHECK(sink_contains("Type=4 is not one of "
                       "D3D12DDI_RESOURCE_BARRIER_TYPE"));

   /* Type 4 与合法项同一次调用：只有合法项计入。 */
   barriers[0] = typed_barrier((D3D12DDI_RESOURCE_BARRIER_TYPE)4,
                               D3D12DDI_RESOURCE_BARRIER_FLAG_NONE, res_mem_dst);
   barriers[1] = typed_barrier(D3D12DDI_RESOURCE_BARRIER_TYPE_UAV,
                               D3D12DDI_RESOURCE_BARRIER_FLAG_NONE, NULL);
   call_barrier(list_mem, 2, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 3);
   check_last_barrier(UAV_BARRIER_GFX_STAGES, UAV_BARRIER_ACCESS,
                      UAV_BARRIER_GFX_STAGES, UAV_BARRIER_ACCESS);

   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
}

/* 拆分标志：BEGIN_ONLY 什么也不做；END_ONLY 按完整屏障；3（BEGIN 与 END 同
 * 置）与 0x10（未知位）写一行原因、跳过；4、8 按完整屏障；BEGIN_ONLY 与完
 * 整屏障同一次调用时只合成完整屏障那项。 */
static void
case_split_flags(void)
{
   D3D12DDI_HRESOURCE hDst;
   D3D12DDI_HRESOURCE hSrc;
   D3D12DDIARG_RESOURCE_BARRIER_0022 barriers[2];
   int n;

   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   CHECK(create_buffer(heap_mem_src, res_mem_src, 65536) == S_OK);
   memset(&hDst, 0, sizeof(hDst));
   hDst.pDrvPrivate = res_mem_dst;
   memset(&hSrc, 0, sizeof(hSrc));
   hSrc.pDrvPrivate = res_mem_src;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   /* BEGIN_ONLY：什么也不做（后端不被调到，也不写拒绝行）。 */
   barriers[0] = transition_barrier(
      hDst, D3D12DDI_RESOURCE_STATE_COPY_DEST, D3D12DDI_RESOURCE_STATE_COMMON,
      D3D12DDI_RESOURCE_BARRIER_FLAG_BEGIN_ONLY);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(!sink_contains("the barrier is skipped"));

   /* END_ONLY：按完整屏障做。 */
   barriers[0] = transition_barrier(
      hDst, D3D12DDI_RESOURCE_STATE_COMMON, D3D12DDI_RESOURCE_STATE_COPY_DEST,
      D3D12DDI_RESOURCE_BARRIER_FLAG_END_ONLY);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_barrier(D3D12_CMD_STAGE_ALL_COMMANDS,
                      D3D12_CMD_ACCESS_MEMORY_READ |
                         D3D12_CMD_ACCESS_MEMORY_WRITE,
                      D3D12_CMD_STAGE_COPY, D3D12_CMD_ACCESS_TRANSFER_WRITE);

   /* 3：BEGIN 与 END 同置，写一行原因、跳过。 */
   sink_reset();
   barriers[0] = transition_barrier(
      hDst, D3D12DDI_RESOURCE_STATE_COPY_DEST, D3D12DDI_RESOURCE_STATE_COPY_SOURCE,
      (D3D12DDI_RESOURCE_BARRIER_FLAGS)0x3);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   CHECK(sink_contains("Flags=0x3 combines BEGIN_ONLY and END_ONLY"));

   /* 0x10：未知位，写一行原因、跳过。 */
   sink_reset();
   barriers[0] = transition_barrier(
      hDst, D3D12DDI_RESOURCE_STATE_COPY_DEST, D3D12DDI_RESOURCE_STATE_COPY_SOURCE,
      (D3D12DDI_RESOURCE_BARRIER_FLAGS)0x10);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   CHECK(sink_contains("Flags=0x10 has unknown bits"));

   /* 4 与 8（ATOMIC_COPY、ALIASING 语义位）：记下、按完整屏障做。 */
   barriers[0] = transition_barrier(
      hDst, D3D12DDI_RESOURCE_STATE_COPY_DEST, D3D12DDI_RESOURCE_STATE_COPY_SOURCE,
      D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ATOMIC_COPY);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 2);
   check_last_barrier(D3D12_CMD_STAGE_COPY, D3D12_CMD_ACCESS_TRANSFER_WRITE,
                      D3D12_CMD_STAGE_COPY, D3D12_CMD_ACCESS_TRANSFER_READ);

   barriers[0] = transition_barrier(
      hDst, D3D12DDI_RESOURCE_STATE_COPY_DEST, D3D12DDI_RESOURCE_STATE_COPY_SOURCE,
      D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ALIASING);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 3);
   check_last_barrier(D3D12_CMD_STAGE_COPY, D3D12_CMD_ACCESS_TRANSFER_WRITE,
                      D3D12_CMD_STAGE_COPY, D3D12_CMD_ACCESS_TRANSFER_READ);

   /* BEGIN_ONLY 与完整屏障同一次调用：只合成完整屏障那项，掩码不并入
    * BEGIN_ONLY 的。 */
   barriers[0] = transition_barrier(
      hDst, D3D12DDI_RESOURCE_STATE_COPY_DEST, D3D12DDI_RESOURCE_STATE_COMMON,
      D3D12DDI_RESOURCE_BARRIER_FLAG_BEGIN_ONLY);
   barriers[1] = transition_barrier(
      hSrc, D3D12DDI_RESOURCE_STATE_COPY_SOURCE, D3D12DDI_RESOURCE_STATE_COMMON,
      D3D12DDI_RESOURCE_BARRIER_FLAG_NONE);
   call_barrier(list_mem, 2, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 4);
   check_last_barrier(D3D12_CMD_STAGE_COPY, D3D12_CMD_ACCESS_TRANSFER_READ,
                      D3D12_CMD_STAGE_ALL_COMMANDS,
                      D3D12_CMD_ACCESS_MEMORY_READ |
                         D3D12_CMD_ACCESS_MEMORY_WRITE);

   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_buffer(heap_mem_src, res_mem_src);
}

/* 转换的资源：句柄为空与对象没有建出各写一次原因、不计入。原因每设备只写一
 * 次，之后只在详细开关下写。 */
static void
case_transition_not_created(void)
{
   D3D12DDI_HRESOURCE hNone;
   D3D12DDI_HRESOURCE hUncreated;
   D3D12DDI_HRESOURCE hDst;
   D3D12DDIARG_RESOURCE_BARRIER_0022 barriers[1];
   uint64_t uncreated_mem[64];
   int n;

   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   memset(&hNone, 0, sizeof(hNone));
   memset(uncreated_mem, 0, sizeof(uncreated_mem));
   memset(&hUncreated, 0, sizeof(hUncreated));
   hUncreated.pDrvPrivate = uncreated_mem;
   memset(&hDst, 0, sizeof(hDst));
   hDst.pDrvPrivate = res_mem_dst;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   /* 句柄为空：第一次写原因。注意 sink_reset 会把"只写一次"的计数一起清掉，
    * 两次触发要在同一个窗口里核。 */
   barriers[0] = transition_barrier(hNone, D3D12DDI_RESOURCE_STATE_COPY_DEST,
                                    D3D12DDI_RESOURCE_STATE_COPY_SOURCE,
                                    D3D12DDI_RESOURCE_BARRIER_FLAG_NONE);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_count("is not a created resource") == 1);

   /* 对象没有建出：第二次，同一原因只计数，不再写全行（同一个窗口，不清
    * 计数）。 */
   barriers[0] = transition_barrier(hUncreated, D3D12DDI_RESOURCE_STATE_COPY_DEST,
                                    D3D12DDI_RESOURCE_STATE_COPY_SOURCE,
                                    D3D12DDI_RESOURCE_BARRIER_FLAG_NONE);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_count("is not a created resource") == 1);

   /* 合法的转换仍然录：跳过不影响同一次录制里的后续调用。 */
   barriers[0] = transition_barrier(hDst, D3D12DDI_RESOURCE_STATE_COPY_DEST,
                                    D3D12DDI_RESOURCE_STATE_COPY_SOURCE,
                                    D3D12DDI_RESOURCE_BARRIER_FLAG_NONE);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_barrier(D3D12_CMD_STAGE_COPY, D3D12_CMD_ACCESS_TRANSFER_WRITE,
                      D3D12_CMD_STAGE_COPY, D3D12_CMD_ACCESS_TRANSFER_READ);

   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
}

/* 纹理的转换：子资源 0、末个（7）与 0xFFFFFFFF 收下，掩码按状态换算；越界
 * （8）与 0xFFFFFFFE 写一行原因、跳过该项；拆分标志对纹理同规则；别名与区间
 * 屏障对纹理与缓冲同掩码。纹理是 64×64、4 级 mip、2 层，子资源 8 个。 */
static void
case_texture_transition(void)
{
   D3D12DDI_HRESOURCE hTex;
   D3D12DDIARG_RESOURCE_BARRIER_0022 barriers[2];
   int n;

   CHECK(create_texture() == S_OK);
   memset(&hTex, 0, sizeof(hTex));
   hTex.pDrvPrivate = tex_res_mem;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   /* 子资源 0：RENDER_TARGET→PIXEL_SHADER_RESOURCE，颜色附件输出到片元着色器。 */
   barriers[0] =
      transition_barrier(hTex, D3D12DDI_RESOURCE_STATE_RENDER_TARGET,
                         D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                         D3D12DDI_RESOURCE_BARRIER_FLAG_NONE);
   barriers[0].Transition.Subresource = 0;
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_barrier(D3D12_CMD_STAGE_COLOR_ATTACHMENT_OUTPUT,
                      D3D12_CMD_ACCESS_COLOR_ATTACHMENT_READ |
                         D3D12_CMD_ACCESS_COLOR_ATTACHMENT_WRITE,
                      D3D12_CMD_STAGE_FRAGMENT_SHADER,
                      D3D12_CMD_ACCESS_SHADER_READ);

   /* 末个子资源 7：同一对掩码。 */
   barriers[0] =
      transition_barrier(hTex, D3D12DDI_RESOURCE_STATE_RENDER_TARGET,
                         D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                         D3D12DDI_RESOURCE_BARRIER_FLAG_NONE);
   barriers[0].Transition.Subresource = 7;
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 2);
   check_last_barrier(D3D12_CMD_STAGE_COLOR_ATTACHMENT_OUTPUT,
                      D3D12_CMD_ACCESS_COLOR_ATTACHMENT_READ |
                         D3D12_CMD_ACCESS_COLOR_ATTACHMENT_WRITE,
                      D3D12_CMD_STAGE_FRAGMENT_SHADER,
                      D3D12_CMD_ACCESS_SHADER_READ);

   /* 0xFFFFFFFF：全部子资源，同一对掩码。 */
   barriers[0] =
      transition_barrier(hTex, D3D12DDI_RESOURCE_STATE_RENDER_TARGET,
                         D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                         D3D12DDI_RESOURCE_BARRIER_FLAG_NONE);
   barriers[0].Transition.Subresource =
      D3D12_BARRIER_ALL_SUBRESOURCES;
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 3);
   check_last_barrier(D3D12_CMD_STAGE_COLOR_ATTACHMENT_OUTPUT,
                      D3D12_CMD_ACCESS_COLOR_ATTACHMENT_READ |
                         D3D12_CMD_ACCESS_COLOR_ATTACHMENT_WRITE,
                      D3D12_CMD_STAGE_FRAGMENT_SHADER,
                      D3D12_CMD_ACCESS_SHADER_READ);

   /* 越界 8：写一行原因、跳过该项，后端不被调到。 */
   sink_reset();
   barriers[0] =
      transition_barrier(hTex, D3D12DDI_RESOURCE_STATE_RENDER_TARGET,
                         D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                         D3D12DDI_RESOURCE_BARRIER_FLAG_NONE);
   barriers[0].Transition.Subresource = 8;
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 3);
   CHECK(sink_contains("Subresource=0x8 is not 0xffffffff and not below the "
                       "subresource count (8 subresource(s))"));

   /* 0xFFFFFFFE：不是全部子资源的标记，也越界，写一行原因、跳过。 */
   sink_reset();
   barriers[0] =
      transition_barrier(hTex, D3D12DDI_RESOURCE_STATE_RENDER_TARGET,
                         D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                         D3D12DDI_RESOURCE_BARRIER_FLAG_NONE);
   barriers[0].Transition.Subresource = 0xFFFFFFFEu;
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 3);
   CHECK(sink_contains("Subresource=0xfffffffe"));

   /* 拆分标志：BEGIN_ONLY 什么也不做，END_ONLY 按完整屏障。 */
   barriers[0] =
      transition_barrier(hTex, D3D12DDI_RESOURCE_STATE_RENDER_TARGET,
                         D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                         D3D12DDI_RESOURCE_BARRIER_FLAG_BEGIN_ONLY);
   barriers[0].Transition.Subresource =
      D3D12_BARRIER_ALL_SUBRESOURCES;
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 3);

   barriers[0] =
      transition_barrier(hTex, D3D12DDI_RESOURCE_STATE_RENDER_TARGET,
                         D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                         D3D12DDI_RESOURCE_BARRIER_FLAG_END_ONLY);
   barriers[0].Transition.Subresource =
      D3D12_BARRIER_ALL_SUBRESOURCES;
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 4);
   check_last_barrier(D3D12_CMD_STAGE_COLOR_ATTACHMENT_OUTPUT,
                      D3D12_CMD_ACCESS_COLOR_ATTACHMENT_READ |
                         D3D12_CMD_ACCESS_COLOR_ATTACHMENT_WRITE,
                      D3D12_CMD_STAGE_FRAGMENT_SHADER,
                      D3D12_CMD_ACCESS_SHADER_READ);

   /* 别名与区间：纹理与缓冲同掩码（全部阶段的内存写到读写）。 */
   barriers[0] = typed_barrier(D3D12DDI_RESOURCE_BARRIER_TYPE_ALIASING,
                               D3D12DDI_RESOURCE_BARRIER_FLAG_NONE, tex_res_mem);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 5);
   check_last_barrier(D3D12_BARRIER_ALL_SRC_STAGES, D3D12_BARRIER_ALL_SRC_ACCESS,
                      D3D12_BARRIER_ALL_DST_STAGES,
                      D3D12_BARRIER_ALL_DST_ACCESS);

   barriers[0] = typed_barrier(D3D12DDI_RESOURCE_BARRIER_TYPE_0022_RANGED,
                               D3D12DDI_RESOURCE_BARRIER_FLAG_NONE, tex_res_mem);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 6);
   check_last_barrier(D3D12_BARRIER_ALL_SRC_STAGES, D3D12_BARRIER_ALL_SRC_ACCESS,
                      D3D12_BARRIER_ALL_DST_STAGES,
                      D3D12_BARRIER_ALL_DST_ACCESS);

   end_recording(list_mem);
   destroy_texture();
}

/* Count 0 与 pBarriers 为空：Count 0 什么也不录；pBarriers 为空而 Count 非 0
 * 写一行原因、整次跳过。 */
static void
case_count_zero_and_null(void)
{
   D3D12DDI_HRESOURCE hDst;
   D3D12DDIARG_RESOURCE_BARRIER_0022 barriers[1];
   int n;

   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   memset(&hDst, 0, sizeof(hDst));
   hDst.pDrvPrivate = res_mem_dst;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   call_barrier(list_mem, 0, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(!sink_contains("the call is skipped"));

   sink_reset();
   call_barrier(list_mem, 1, NULL);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("pBarriers is NULL but Count=1"));

   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
}

/* 状态转换表：已建与已关闭的列表拒绝，后端不被调到。 */
static void
case_state_gates(void)
{
   D3D12DDI_HRESOURCE hDst;
   D3D12DDIARG_RESOURCE_BARRIER_0022 barriers[1];
   int n;

   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   memset(&hDst, 0, sizeof(hDst));
   hDst.pDrvPrivate = res_mem_dst;
   barriers[0] = typed_barrier(D3D12DDI_RESOURCE_BARRIER_TYPE_UAV,
                               D3D12DDI_RESOURCE_BARRIER_FLAG_NONE, NULL);

   /* 已建：第一次复位之前没有命令缓冲。 */
   CHECK(create_pool() == S_OK);
   CHECK(create_recorder() == S_OK);
   set_recorder_target();
   CHECK(create_list(list_mem) == S_OK);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("is created, the call is rejected"));

   /* 已关闭：复位取用、关闭的全局屏障与结束命令缓冲各记一笔，屏障不被调到。 */
   sink_reset();
   reset_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   close_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 3);

   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 3);
   CHECK(sink_contains("is closed, the call is rejected"));

   destroy_list(list_mem);
   {
      D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
      D3D12DDI_HCOMMANDPOOL_0040 hPool;
      D3D12DDI_HDEVICE hDevice = make_device();

      memset(&hRecorder, 0, sizeof(hRecorder));
      hRecorder.pDrvPrivate = recorder_mem;
      core_table.pfnDestroyCommandRecorder(hDevice, hRecorder);
      memset(&hPool, 0, sizeof(hPool));
      hPool.pDrvPrivate = pool_mem;
      core_table.pfnDestroyCommandPool(hDevice, hPool);
   }
   destroy_buffer(heap_mem_dst, res_mem_dst);
}

/* 后端缺失：报 E_FAIL 一次并进入出错态；出错态的屏障按"忽略"接受，不再报、
 * 后端不被调到。 */
static void
case_backend_missing(void)
{
   const struct d3d12_device_backend *saved_backend = dev_mem.backend;
   D3D12DDIARG_RESOURCE_BARRIER_0022 barriers[1];
   int cb_at;
   int n;

   barriers[0] = typed_barrier(D3D12DDI_RESOURCE_BARRIER_TYPE_UAV,
                               D3D12DDI_RESOURCE_BARRIER_FLAG_NONE, NULL);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   d3d12_fake_rt_reset_records(&rt);
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);

   dev_mem.backend = NULL;
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("no command barrier backend"));
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at)->hr == E_FAIL);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);

   /* 出错态：同一原因不再报、不写行、后端不被调到（报一次的口径）。 */
   sink_reset();
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(!sink_contains("no command barrier backend"));

   /* 换回假表：列表已在出错态，销毁是唯一的出路。 */
   dev_mem.backend = saved_backend;
   end_recording(list_mem);
}

/* 全部用例走完之后分配数回到基线。 */
static void
case_allocations_balanced(void)
{
   struct d3d12_device_live_counts live;

   d3d12_device_live_objects(&dev_mem, &live);
   CHECK(live.allocations == baseline_allocations);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);

   /* 前半只测纯函数头，不建设备。 */
   case_rules_state_bits();
   case_rules_flags();
   case_rules_subresource();
   case_uav_masks();

   create_device();
   setup_table();

   case_table_entries();
   case_transition_masks();
   case_one_barrier_per_call();
   case_uav_barrier();
   case_acceleration_structure_state();
   case_aliasing_ranged_types();
   case_split_flags();
   case_transition_not_created();
   case_texture_transition();
   case_count_zero_and_null();
   case_state_gates();
   case_backend_missing();
   case_allocations_balanced();

   destroy_device();

   if (fails != 0) {
      fprintf(stderr, "d3d12_barrier_rules_test: %d check(s) failed\n", fails);
      return 1;
   }
   printf("d3d12_barrier_rules_test: ok\n");
   return 0;
}
