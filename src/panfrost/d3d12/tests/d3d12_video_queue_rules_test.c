/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频队列的上下文组计划的单测（meson test，套件 d3d12；框架约定见模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_video_queue_rules.h（header-only，不链接 d3d12_queue.c）。
 * 用例按模块文档 video/d3d12-video/ 的设计表逐条对应：
 *   1. 五个单元都有节点（1、2、3、4、5）与三类都有能力：解码队列六项、编码队列
 *      两项、处理队列零项。
 *   2. 只有 VDPU381 与 VDPU981 有节点（1、2、3、0、0）：解码队列四项，与加入
 *      旧格式与 JPEG 的影子上下文之前逐项相同。
 *   3. 只有 VDPU381（1、0、0、0、0）：解码队列两项。
 *   4. 只有 VDPU121 与 RKJPEGD 有节点（0、0、0、1、2）：MAIN 落在 VDPU121，
 *      解码队列三项。
 *   5. 只有 RKJPEGD 有节点（0、0、0、0、1）：MAIN 落在 RKJPEGD，两项。
 *   6. AV1 关、旧格式开（1、0、0、3、0）：MAIN 在 VDPU381，三项。
 *   7. 只有 VDPU981 有节点：拒绝，原因 no decode unit has a node。
 *   8. 全 0：拒绝，原因同上。
 *   9. 五个单元都有节点而解码类没有能力：拒绝，原因 decode is not capable。
 *  10. 开发板实测的配置 A（1、2、0、3、4，VideoEnable、VideoAv1、VideoLegacy、
 *      VideoJpeg 都开，编码单元没有开关）：解码队列六项，MAIN 在 VDPU381。
 *  11. 编码队列的现有用例（节点序随开关变、单元号不变）与编码、处理两支的拒绝：
 *      编码单元没有节点、编码类没有能力、处理类有与没有能力各一次。
 *
 * 输入说明：第 10 组是开发板实测的取值（视频接口模块 platform.md 的"视频事实的
 * 读数"，E696 那次：VDPU381=1、VDPU981=2、VEPU580=0、VDPU121=3、RKJPEGD=4），
 * 其余组合来自 D3D11 一侧的开关配置（VideoEnable=0 时 VDPU121、RKJPEGD 从节点序
 * 1 起连续编号），不是凭空设想的数值；能力三家按 d3d12_video_classes 的三个
 * capable 位给。
 * 文档：VID-D12V
 */

#include "d3d12_video_queue_rules.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 单元号与计划容量的取值。数值不对时先在这里失败。 */
_Static_assert(D3D12_VIDEO_UNIT_VDPU381 == 1u, "VDPU381 is unit 1");
_Static_assert(D3D12_VIDEO_UNIT_VDPU981 == 2u, "VDPU981 is unit 2");
_Static_assert(D3D12_VIDEO_UNIT_VEPU580 == 3u, "VEPU580 is unit 3");
_Static_assert(D3D12_VIDEO_UNIT_VDPU121 == 4u, "VDPU121 is unit 4");
_Static_assert(D3D12_VIDEO_UNIT_RKJPEGD == 5u, "RKJPEGD is unit 5");
_Static_assert(D3D12_VIDEO_GROUP_PLAN_MAX == 6u, "the decode plan is the longest");
_Static_assert((unsigned)D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE == 0x10,
               "the video decode queue flag is 0x10");
_Static_assert((unsigned)D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS == 0x20,
               "the video process queue flag is 0x20");
_Static_assert((unsigned)D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE == 0x40,
               "the video encode queue flag is 0x40");

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 节点映射与三类能力：按五个单元的节点序给，其余项按"没有能力"处理。 */
static struct d3d12_video_node_map
make_nodes(uint32_t vdpu381, uint32_t vdpu981, uint32_t vepu580,
           uint32_t vdpu121, uint32_t rkjpegd)
{
   struct d3d12_video_node_map nodes;

   memset(&nodes, 0, sizeof(nodes));
   nodes.vdpu381 = vdpu381;
   nodes.vdpu981 = vdpu981;
   nodes.vepu580 = vepu580;
   nodes.vdpu121 = vdpu121;
   nodes.rkjpegd = rkjpegd;
   return nodes;
}

static struct d3d12_video_classes
make_classes(int decode, int process, int encode)
{
   struct d3d12_video_classes classes;

   memset(&classes, 0, sizeof(classes));
   classes.decode_capable = decode;
   classes.process_capable = process;
   classes.encode_capable = encode;
   return classes;
}

/* 核对计划的一项：角色、节点序与单元号。项数不足时记一次失败。 */
static void
check_entry(const struct d3d12_video_group_plan *plan, unsigned i,
            enum d3d12_video_role role, uint32_t node, uint32_t unit)
{
   if (i >= plan->count) {
      fprintf(stderr, "entry %u is missing (count %u)\n", i, plan->count);
      fails++;
      return;
   }
   if (plan->entry[i].role != role || plan->entry[i].node != node ||
       plan->entry[i].unit != unit) {
      fprintf(stderr, "entry %u: role %d node %u unit %u, want role %d node %u "
              "unit %u\n", i, (int)plan->entry[i].role, plan->entry[i].node,
              plan->entry[i].unit, (int)role, node, unit);
      fails++;
   }
}

/* 组 1：五个单元都有节点（1、2、3、4、5），三类都有能力。 */
static void
case_all_units(void)
{
   struct d3d12_video_node_map nodes = make_nodes(1, 2, 3, 4, 5);
   struct d3d12_video_classes classes = make_classes(1, 1, 1);
   struct d3d12_video_group_plan plan;
   const char *reason = "unchanged";

   /* 解码：MAIN、AUX、SHADOW_MAIN、SHADOW_AUX、SHADOW_LEG、SHADOW_JPG。 */
   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, &nodes, &classes,
            &plan, &reason) == 1);
   CHECK(reason == NULL);
   CHECK(plan.count == 6);
   CHECK(plan.companion == 1);
   check_entry(&plan, 0, D3D12_VIDEO_ROLE_MAIN, 1, D3D12_VIDEO_UNIT_VDPU381);
   check_entry(&plan, 1, D3D12_VIDEO_ROLE_AUX, 2, D3D12_VIDEO_UNIT_VDPU981);
   check_entry(&plan, 2, D3D12_VIDEO_ROLE_SHADOW_MAIN, 1,
               D3D12_VIDEO_UNIT_VDPU381);
   check_entry(&plan, 3, D3D12_VIDEO_ROLE_SHADOW_AUX, 2,
               D3D12_VIDEO_UNIT_VDPU981);
   check_entry(&plan, 4, D3D12_VIDEO_ROLE_SHADOW_LEG, 4,
               D3D12_VIDEO_UNIT_VDPU121);
   check_entry(&plan, 5, D3D12_VIDEO_ROLE_SHADOW_JPG, 5,
               D3D12_VIDEO_UNIT_RKJPEGD);

   /* 编码：MAIN 与 SHADOW_MAIN 都在 VEPU580 的节点，要伴随队列。 */
   reason = "unchanged";
   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, &nodes, &classes,
            &plan, &reason) == 1);
   CHECK(reason == NULL);
   CHECK(plan.count == 2);
   CHECK(plan.companion == 1);
   check_entry(&plan, 0, D3D12_VIDEO_ROLE_MAIN, 3, D3D12_VIDEO_UNIT_VEPU580);
   check_entry(&plan, 1, D3D12_VIDEO_ROLE_SHADOW_MAIN, 3,
               D3D12_VIDEO_UNIT_VEPU580);

   /* 处理：没有上下文组，不要伴随队列（队列本身在节点 0）。 */
   reason = "unchanged";
   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS, &nodes, &classes,
            &plan, &reason) == 1);
   CHECK(reason == NULL);
   CHECK(plan.count == 0);
   CHECK(plan.companion == 0);
}

/* 组 2：只有 VDPU381 与 VDPU981 有节点（1、2、3、0、0），与加入两个新影子
 * 上下文之前的计划逐项相同。 */
static void
case_vdpu381_vdpu981(void)
{
   struct d3d12_video_node_map nodes = make_nodes(1, 2, 3, 0, 0);
   struct d3d12_video_classes classes = make_classes(1, 1, 1);
   struct d3d12_video_group_plan plan;
   const char *reason = "unchanged";

   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, &nodes, &classes,
            &plan, &reason) == 1);
   CHECK(reason == NULL);
   CHECK(plan.count == 4);
   CHECK(plan.companion == 1);
   check_entry(&plan, 0, D3D12_VIDEO_ROLE_MAIN, 1, D3D12_VIDEO_UNIT_VDPU381);
   check_entry(&plan, 1, D3D12_VIDEO_ROLE_AUX, 2, D3D12_VIDEO_UNIT_VDPU981);
   check_entry(&plan, 2, D3D12_VIDEO_ROLE_SHADOW_MAIN, 1,
               D3D12_VIDEO_UNIT_VDPU381);
   check_entry(&plan, 3, D3D12_VIDEO_ROLE_SHADOW_AUX, 2,
               D3D12_VIDEO_UNIT_VDPU981);
}

/* 组 3：只有 VDPU381（1、0、0、0、0）。 */
static void
case_vdpu381_only(void)
{
   struct d3d12_video_node_map nodes = make_nodes(1, 0, 0, 0, 0);
   struct d3d12_video_classes classes = make_classes(1, 1, 1);
   struct d3d12_video_group_plan plan;
   const char *reason = "unchanged";

   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, &nodes, &classes,
            &plan, &reason) == 1);
   CHECK(reason == NULL);
   CHECK(plan.count == 2);
   CHECK(plan.companion == 1);
   check_entry(&plan, 0, D3D12_VIDEO_ROLE_MAIN, 1, D3D12_VIDEO_UNIT_VDPU381);
   check_entry(&plan, 1, D3D12_VIDEO_ROLE_SHADOW_MAIN, 1,
               D3D12_VIDEO_UNIT_VDPU381);
}

/* 组 4：VDPU381 关、旧格式与 JPEG 开（VDPU121=1、RKJPEGD=2）：MAIN 落在
 * VDPU121，旧格式与 JPEG 各有一个影子上下文。 */
static void
case_vdpu121_rkjpegd(void)
{
   struct d3d12_video_node_map nodes = make_nodes(0, 0, 0, 1, 2);
   struct d3d12_video_classes classes = make_classes(1, 1, 1);
   struct d3d12_video_group_plan plan;
   const char *reason = "unchanged";

   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, &nodes, &classes,
            &plan, &reason) == 1);
   CHECK(reason == NULL);
   CHECK(plan.count == 3);
   CHECK(plan.companion == 1);
   check_entry(&plan, 0, D3D12_VIDEO_ROLE_MAIN, 1, D3D12_VIDEO_UNIT_VDPU121);
   check_entry(&plan, 1, D3D12_VIDEO_ROLE_SHADOW_LEG, 1,
               D3D12_VIDEO_UNIT_VDPU121);
   check_entry(&plan, 2, D3D12_VIDEO_ROLE_SHADOW_JPG, 2,
               D3D12_VIDEO_UNIT_RKJPEGD);
}

/* 组 5：只有 RKJPEGD 的节点（0、0、0、0、1）：MAIN 落在 RKJPEGD。 */
static void
case_rkjpegd_only(void)
{
   struct d3d12_video_node_map nodes = make_nodes(0, 0, 0, 0, 1);
   struct d3d12_video_classes classes = make_classes(1, 1, 1);
   struct d3d12_video_group_plan plan;
   const char *reason = "unchanged";

   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, &nodes, &classes,
            &plan, &reason) == 1);
   CHECK(reason == NULL);
   CHECK(plan.count == 2);
   CHECK(plan.companion == 1);
   check_entry(&plan, 0, D3D12_VIDEO_ROLE_MAIN, 1, D3D12_VIDEO_UNIT_RKJPEGD);
   check_entry(&plan, 1, D3D12_VIDEO_ROLE_SHADOW_JPG, 1,
               D3D12_VIDEO_UNIT_RKJPEGD);
}

/* 组 6：AV1 关、旧格式开（VDPU381=1、VDPU981=0、VDPU121=3）。 */
static void
case_av1_off_legacy_on(void)
{
   struct d3d12_video_node_map nodes = make_nodes(1, 0, 0, 3, 0);
   struct d3d12_video_classes classes = make_classes(1, 1, 1);
   struct d3d12_video_group_plan plan;
   const char *reason = "unchanged";

   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, &nodes, &classes,
            &plan, &reason) == 1);
   CHECK(reason == NULL);
   CHECK(plan.count == 3);
   CHECK(plan.companion == 1);
   check_entry(&plan, 0, D3D12_VIDEO_ROLE_MAIN, 1, D3D12_VIDEO_UNIT_VDPU381);
   check_entry(&plan, 1, D3D12_VIDEO_ROLE_SHADOW_MAIN, 1,
               D3D12_VIDEO_UNIT_VDPU381);
   check_entry(&plan, 2, D3D12_VIDEO_ROLE_SHADOW_LEG, 3,
               D3D12_VIDEO_UNIT_VDPU121);
}

/* 组 10：开发板实测的配置 A（VDPU381=1、VDPU981=2、VEPU580=0、VDPU121=3、
 * RKJPEGD=4，四个解码开关都开、编码单元没有开）。
 *
 * 限制：配置 B（VideoEnable = 0、VideoLegacy = 1、VideoJpeg = 1）的节点映射
 * 尚无开发板实测，预期 VDPU121 = 1、RKJPEGD = 2；按本例的形状补
 * 一组，期望三项 MAIN(1,4)、SHADOW_LEG(1,4)、SHADOW_JPG(2,5)（与组 4 的映射相同）。 */
static void
case_board_config_a(void)
{
   struct d3d12_video_node_map nodes = make_nodes(1, 2, 0, 3, 4);
   struct d3d12_video_classes classes = make_classes(1, 1, 0);
   struct d3d12_video_group_plan plan;
   const char *reason = "unchanged";

   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, &nodes, &classes,
            &plan, &reason) == 1);
   CHECK(reason == NULL);
   CHECK(plan.count == 6);
   CHECK(plan.companion == 1);
   check_entry(&plan, 0, D3D12_VIDEO_ROLE_MAIN, 1, D3D12_VIDEO_UNIT_VDPU381);
   check_entry(&plan, 1, D3D12_VIDEO_ROLE_AUX, 2, D3D12_VIDEO_UNIT_VDPU981);
   check_entry(&plan, 2, D3D12_VIDEO_ROLE_SHADOW_MAIN, 1,
               D3D12_VIDEO_UNIT_VDPU381);
   check_entry(&plan, 3, D3D12_VIDEO_ROLE_SHADOW_AUX, 2,
               D3D12_VIDEO_UNIT_VDPU981);
   check_entry(&plan, 4, D3D12_VIDEO_ROLE_SHADOW_LEG, 3,
               D3D12_VIDEO_UNIT_VDPU121);
   check_entry(&plan, 5, D3D12_VIDEO_ROLE_SHADOW_JPG, 4,
               D3D12_VIDEO_UNIT_RKJPEGD);

   /* 这一配置下 VEPU580 没有节点：编码队列照旧按节点不在拒绝。 */
   reason = "unchanged";
   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, &nodes, &classes,
            &plan, &reason) == 0);
   CHECK(reason != NULL && strcmp(reason, "VEPU580 has no node") == 0);
}

/* 组 11：编码队列的现有用例（节点序随开关变、单元号不变）。 */
static void
case_encode(void)
{
   struct d3d12_video_node_map defaults = make_nodes(1, 2, 3, 4, 5);
   struct d3d12_video_node_map av1_off = make_nodes(1, 0, 2, 0, 0);
   struct d3d12_video_classes classes = make_classes(1, 1, 1);
   struct d3d12_video_group_plan plan;
   const char *reason = "unchanged";

   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, &defaults, &classes,
            &plan, &reason) == 1);
   CHECK(reason == NULL);
   CHECK(plan.count == 2);
   CHECK(plan.companion == 1);
   check_entry(&plan, 0, D3D12_VIDEO_ROLE_MAIN, 3, D3D12_VIDEO_UNIT_VEPU580);
   check_entry(&plan, 1, D3D12_VIDEO_ROLE_SHADOW_MAIN, 3,
               D3D12_VIDEO_UNIT_VEPU580);

   reason = "unchanged";
   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, &av1_off, &classes,
            &plan, &reason) == 1);
   CHECK(reason == NULL);
   CHECK(plan.count == 2);
   CHECK(plan.companion == 1);
   check_entry(&plan, 0, D3D12_VIDEO_ROLE_MAIN, 2, D3D12_VIDEO_UNIT_VEPU580);
   check_entry(&plan, 1, D3D12_VIDEO_ROLE_SHADOW_MAIN, 2,
               D3D12_VIDEO_UNIT_VEPU580);
}

/* 组 7、8、9 与编码、处理两支的现有拒绝与接受：没有可作 MAIN 的解码单元、
 * 解码类没有能力；编码单元没有节点、编码类没有能力；处理类有与没有能力各一次。 */
static void
case_reject(void)
{
   struct d3d12_video_node_map none = make_nodes(0, 0, 0, 0, 0);
   struct d3d12_video_node_map vdpu981_only = make_nodes(0, 2, 0, 0, 0);
   struct d3d12_video_node_map all = make_nodes(1, 2, 3, 4, 5);
   struct d3d12_video_classes decode_off = make_classes(0, 1, 1);
   struct d3d12_video_classes all_capable = make_classes(1, 1, 1);
   struct d3d12_video_classes no_encode = make_classes(1, 1, 0);
   struct d3d12_video_classes process_only = make_classes(0, 1, 0);
   struct d3d12_video_classes process_off = make_classes(1, 0, 1);
   struct d3d12_video_group_plan plan;
   const char *reason = "unchanged";

   /* 只有 VDPU981 的节点：它不是可作 MAIN 的单元（AV1 的主单元是 VDPU381）。 */
   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, &vdpu981_only,
            &decode_off, &plan, &reason) == 0);
   CHECK(reason != NULL && strcmp(reason, "no decode unit has a node") == 0);
   CHECK(plan.count == 0);
   CHECK(plan.companion == 0);

   /* 三个可作 MAIN 的单元都没有节点：原因写在节点上，不写在能力上。 */
   reason = "unchanged";
   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, &none, &decode_off,
            &plan, &reason) == 0);
   CHECK(reason != NULL && strcmp(reason, "no decode unit has a node") == 0);
   CHECK(plan.count == 0);
   CHECK(plan.companion == 0);

   /* 节点都在、解码类没有能力：原因写在能力上。 */
   reason = "unchanged";
   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, &all, &decode_off,
            &plan, &reason) == 0);
   CHECK(reason != NULL && strcmp(reason, "decode is not capable") == 0);
   CHECK(plan.count == 0);
   CHECK(plan.companion == 0);

   /* 编码单元没有节点：原因写在节点上，能力开着也一样拒绝。 */
   reason = "unchanged";
   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, &none,
            &all_capable, &plan, &reason) == 0);
   CHECK(reason != NULL && strcmp(reason, "VEPU580 has no node") == 0);
   CHECK(plan.count == 0);
   CHECK(plan.companion == 0);

   /* 节点都在、编码类没有能力：原因写在能力上。 */
   reason = "unchanged";
   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, &all, &no_encode,
            &plan, &reason) == 0);
   CHECK(reason != NULL && strcmp(reason, "encode is not capable") == 0);
   CHECK(plan.count == 0);
   CHECK(plan.companion == 0);

   /* 处理队列不看节点：有节点、没有节点都收下零项，不要伴随队列。 */
   reason = "unchanged";
   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS, &none,
            &process_only, &plan, &reason) == 1);
   CHECK(reason == NULL);
   CHECK(plan.count == 0);
   CHECK(plan.companion == 0);

   reason = "unchanged";
   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS, &all,
            &process_only, &plan, &reason) == 1);
   CHECK(reason == NULL);
   CHECK(plan.count == 0);
   CHECK(plan.companion == 0);

   /* 处理类没有能力：拒绝。 */
   reason = "unchanged";
   CHECK(d3d12_video_group_plan_build(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS, &all,
            &process_off, &plan, &reason) == 0);
   CHECK(reason != NULL && strcmp(reason, "process is not capable") == 0);
   CHECK(plan.count == 0);
   CHECK(plan.companion == 0);
}

int
main(void)
{
   case_all_units();
   case_vdpu381_vdpu981();
   case_vdpu381_only();
   case_vdpu121_rkjpegd();
   case_rkjpegd_only();
   case_av1_off_legacy_on();
   case_board_config_a();
   case_encode();
   case_reject();

   printf("d3d12_video_queue_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
