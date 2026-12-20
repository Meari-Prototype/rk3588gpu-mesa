/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 视频队列的上下文组计划的纯函数（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 一条解码或编码队列要用几个上下文组成一组：主上下文、AUX 上下文、四个影子上下
 * 文（主、AUX、VDPU121、RKJPEGD），以及一条伴随队列；视频处理队列在节点映射不含
 * RGA3 与 IEP2 时没有上下文组（队列本身是节点 0 的 PanVK 队列），有可用节点时建
 * 伴随队列（为主）与对应硬件上下文。本头按队列类型、节点映射与三类判定的结果算出
 * 要建的上下文组（次序即建立次序），不做系统调用、不读模块状态；建队列的实现按
 * 计划建组，单测直接 include 本文件逐项核对计划。
 *
 * 节点映射的输入含七个节点序，不包含视频事实的头：适配器的视频事实
 * （d3d12_video_facts.h）由调用方取好后填进 struct d3d12_video_node_map。只有
 * 静态内联，C 与 C++ 都能包含（单测按 C 包含）。
 *
 * 文档：VID-D12V
 */

#ifndef D3D12_VIDEO_QUEUE_RULES_H
#define D3D12_VIDEO_QUEUE_RULES_H

#include <stddef.h>
#include <stdint.h>

#include "d3d12_queue_rules.h"
#include "d3d12_video_rules.h"

/* 视频单元号：契约头 rk3588gpu_wddm.h 的 RKG_VID_SUB_UNIT_VDPU381、_VDPU981、
 * _VEPU580、_VDPU121、_RKJPEGD、_RGA3、_IEP2 分别为 1～5 与 7～8，公共层
 * src/rockchip/vcore/vcore_c.h 与 VideoCaps.h 给出同值。本头是纯 C 规则头，不引
 * 内核契约头，也不引公共层的 C++ 头，故在此本地定义。单元号不随节点序变。 */
#define D3D12_VIDEO_UNIT_VDPU381 1u /* H.264、HEVC、VP9 解码 */
#define D3D12_VIDEO_UNIT_VDPU981 2u /* AV1 解码 */
#define D3D12_VIDEO_UNIT_VEPU580 3u /* 编码核 0 */
#define D3D12_VIDEO_UNIT_VDPU121 4u /* MPEG-1/2、MPEG-4、H.263、VP8 解码 */
#define D3D12_VIDEO_UNIT_RKJPEGD 5u /* JPEG 解码 */
#define D3D12_VIDEO_UNIT_RGA3    7u /* RGA3 视频处理缩放与格式转换 */
#define D3D12_VIDEO_UNIT_IEP2    8u /* IEP2 视频去隔行 */

/* 节点映射：解码、编码与视频处理单元的节点序，0 表示没有该单元的节点或开关未
 * 放行。开发板缺省解码、编码如 VDPU381=1、VDPU981=2、VEPU580=3；节点按起来了
 * 的单元从节点序 1 起连续编号，没起来的单元没有节点。 */
struct d3d12_video_node_map {
   uint32_t vdpu381;
   uint32_t vdpu981;
   uint32_t vepu580;
   uint32_t vdpu121;
   uint32_t rkjpegd;
   uint32_t rga3;
   uint32_t iep2;
};

/* 上下文组里一项的角色。前六项的顺序即建立次序，也是计划里出现的角色。伴随队列
 * 是一条 PanVK 队列，不是视频上下文：计划里用计划级的 companion 标志（struct
 * d3d12_video_group_plan 的 companion 字段）表示要建它，不占计划的一项；枚举里的
 * COMPANION 供执行与诊断按角色取名字，后端 group_create 建组时按那个标志建伴随
 * 队列。WORKER_QUEUE 同为一条 PanVK 队列，同样不占计划的一项：伴随队列建成之后
 * 由后端再建一条，供工作线程在任务里录、交、等 Mali 命令。 */
enum d3d12_video_role {
   D3D12_VIDEO_ROLE_MAIN = 0,        /* 主上下文 */
   D3D12_VIDEO_ROLE_AUX = 1,         /* AUX 上下文（解码的 AV1 单元） */
   D3D12_VIDEO_ROLE_SHADOW_MAIN = 2, /* 主上下文的影子上下文 */
   D3D12_VIDEO_ROLE_SHADOW_AUX = 3,  /* AUX 上下文的影子上下文 */
   D3D12_VIDEO_ROLE_COMPANION = 4,   /* 伴随队列：一条 PanVK 队列 */
   /* 工作线程 W 专用的节点 0 计算队列：一条 PanVK 队列，只承载 W 在任务里录的
    * 命令缓冲。它不在计划里出现（与 COMPANION 一样由计划级的 companion 标志表示），
    * 不承载任何组栅栏：W 的完成只经这条队列自己的完成时间线由 W CPU 等，与其它
    * 时间线的先后全部靠 W 的 CPU 等。 */
   D3D12_VIDEO_ROLE_WORKER_QUEUE = 5,
   /* 旧格式（MPEG-1/2、MPEG-4、VP8）与 JPEG 的影子上下文：旧格式与 JPEG 的作业
    * 只在这两个单元的影子上提交，不建非影子的 AUX 式上下文（执行器不往它们直接
    * 提交）。两项各在对应单元有节点时才有。 */
   D3D12_VIDEO_ROLE_SHADOW_LEG = 6, /* VDPU121 的影子上下文 */
   D3D12_VIDEO_ROLE_SHADOW_JPG = 7, /* RKJPEGD 的影子上下文 */
   D3D12_VIDEO_ROLE_HW_RGA3 = 8,    /* 视频处理的 RGA3 上下文 */
   D3D12_VIDEO_ROLE_HW_IEP2 = 9,    /* 视频处理的 IEP2 上下文 */
};

/* 计划里的最大项数：解码最长六项，视频处理至多两项。 */
#define D3D12_VIDEO_GROUP_PLAN_MAX 6u

/* 计划里的一项：角色、节点序（1 起，不出现 0）与视频单元号。 */
struct d3d12_video_group_plan_entry {
   enum d3d12_video_role role;
   uint32_t node;
   uint32_t unit;
};

/* 一条视频队列的上下文组计划：条目数与次序即建立次序；companion 为真时还要建
 * 一条伴随队列；companion_main 为真时表示伴随队列为主（先于视频上下文建，不建
 * W 专用队列，只在 companion 为真时有意义）。count 为 0 且 companion 为假表示不
 * 需要上下文组。 */
struct d3d12_video_group_plan {
   uint32_t count;
   int companion;
   struct d3d12_video_group_plan_entry entry[D3D12_VIDEO_GROUP_PLAN_MAX];
   int companion_main;
};

/* 向计划追加一项。项数由各类的固定顺序决定，不超过 D3D12_VIDEO_GROUP_PLAN_MAX；
 * 超出的项不写入，count 不再增加。 */
static inline void
d3d12_video_group_plan_add(struct d3d12_video_group_plan *plan,
                           enum d3d12_video_role role, uint32_t node,
                           uint32_t unit)
{
   struct d3d12_video_group_plan_entry *entry;

   if (plan->count >= D3D12_VIDEO_GROUP_PLAN_MAX)
      return;
   entry = &plan->entry[plan->count++];
   entry->role = role;
   entry->node = node;
   entry->unit = unit;
}

/* 按队列类型算出上下文组计划：
 *   - 解码：MAIN（VDPU381、VDPU121、RKJPEGD 中第一个有节点的单元）、AUX
 *     （VDPU981 的节点，单元 2，VDPU981 与 VDPU381 都有节点时）、SHADOW_MAIN
 *     （VDPU381，有节点时）、SHADOW_AUX（VDPU981，AUX 在时）、SHADOW_LEG
 *     （VDPU121，有节点时）、SHADOW_JPG（RKJPEGD，有节点时），要伴随队列；
 *   - 编码：MAIN（VEPU580 的节点，单元 3）、SHADOW_MAIN（VEPU580），要伴随队列；
 *   - 处理：rga3 非 0 时追加 HW_RGA3，iep2 非 0 时追加 HW_IEP2，有条目时
 *     companion 与 companion_main 置 1；都没有时没有上下文组，队列本身是节点 0
 *     的 PanVK 队列。
 * 收下返回 1，plan 填好、reason 置 NULL；拒绝返回 0，plan 清零，reason（非 NULL
 * 时）写出原因短语。拒绝的次序：三个可作 MAIN 的解码单元都没有节点、该类没有
 * 能力。queue_type 取 d3d12_queue_flags_type 的结果；带附带位（例如解码位加
 * 计算位）也按视频类算，视频位多于一个时不在三类之内。 */
static inline int
d3d12_video_group_plan_build(D3D12DDI_COMMAND_QUEUE_FLAGS queue_type,
                             const struct d3d12_video_node_map *nodes,
                             const struct d3d12_video_classes *classes,
                             struct d3d12_video_group_plan *plan,
                             const char **reason)
{
   unsigned video;

   if (reason != NULL)
      *reason = NULL;
   if (plan == NULL) {
      if (reason != NULL)
         *reason = "plan is NULL";
      return 0;
   }
   plan->count = 0;
   plan->companion = 0;
   plan->companion_main = 0;
   if (nodes == NULL) {
      if (reason != NULL)
         *reason = "nodes is NULL";
      return 0;
   }
   if (classes == NULL) {
      if (reason != NULL)
         *reason = "classes is NULL";
      return 0;
   }

   video = (unsigned)queue_type & D3D12_QUEUE_FLAGS_VIDEO;

   if (video == D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE) {
      /* MAIN 只承载段起点 P 与"等 X"两步，任何一个解码单元的上下文都能承载：
       * 取 VDPU381、VDPU121、RKJPEGD 中第一个有节点的单元，使 VDPU381 关掉而
       * 旧格式或 JPEG 开着时也能建出解码队列。拒绝时不往计划里写任何一项。 */
      uint32_t main_node = 0, main_unit = 0;

      if (nodes->vdpu381 != 0) {
         main_node = nodes->vdpu381;
         main_unit = D3D12_VIDEO_UNIT_VDPU381;
      } else if (nodes->vdpu121 != 0) {
         main_node = nodes->vdpu121;
         main_unit = D3D12_VIDEO_UNIT_VDPU121;
      } else if (nodes->rkjpegd != 0) {
         main_node = nodes->rkjpegd;
         main_unit = D3D12_VIDEO_UNIT_RKJPEGD;
      }
      if (main_node == 0) {
         if (reason != NULL)
            *reason = "no decode unit has a node";
         return 0;
      }
      if (!classes->decode_capable) {
         if (reason != NULL)
            *reason = "decode is not capable";
         return 0;
      }
      d3d12_video_group_plan_add(plan, D3D12_VIDEO_ROLE_MAIN, main_node,
                                 main_unit);
      /* AUX 与 SHADOW_AUX 是 AV1 的接力上下文：AV1 的主单元是 VDPU381，只有
       * VDPU981 时 AV1 不报，建它的上下文没有用处。 */
      if (nodes->vdpu981 != 0 && nodes->vdpu381 != 0)
         d3d12_video_group_plan_add(plan, D3D12_VIDEO_ROLE_AUX, nodes->vdpu981,
                                    D3D12_VIDEO_UNIT_VDPU981);
      if (nodes->vdpu381 != 0)
         d3d12_video_group_plan_add(plan, D3D12_VIDEO_ROLE_SHADOW_MAIN,
                                    nodes->vdpu381, D3D12_VIDEO_UNIT_VDPU381);
      if (nodes->vdpu981 != 0 && nodes->vdpu381 != 0)
         d3d12_video_group_plan_add(plan, D3D12_VIDEO_ROLE_SHADOW_AUX,
                                    nodes->vdpu981, D3D12_VIDEO_UNIT_VDPU981);
      if (nodes->vdpu121 != 0)
         d3d12_video_group_plan_add(plan, D3D12_VIDEO_ROLE_SHADOW_LEG,
                                    nodes->vdpu121, D3D12_VIDEO_UNIT_VDPU121);
      if (nodes->rkjpegd != 0)
         d3d12_video_group_plan_add(plan, D3D12_VIDEO_ROLE_SHADOW_JPG,
                                    nodes->rkjpegd, D3D12_VIDEO_UNIT_RKJPEGD);
      plan->companion = 1;
      return 1;
   }

   if (video == D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE) {
      if (nodes->vepu580 == 0) {
         if (reason != NULL)
            *reason = "VEPU580 has no node";
         return 0;
      }
      if (!classes->encode_capable) {
         if (reason != NULL)
            *reason = "encode is not capable";
         return 0;
      }
      d3d12_video_group_plan_add(plan, D3D12_VIDEO_ROLE_MAIN, nodes->vepu580,
                                 D3D12_VIDEO_UNIT_VEPU580);
      d3d12_video_group_plan_add(plan, D3D12_VIDEO_ROLE_SHADOW_MAIN,
                                 nodes->vepu580, D3D12_VIDEO_UNIT_VEPU580);
      plan->companion = 1;
      return 1;
   }

   if (video == D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS) {
      if (!classes->process_capable) {
         if (reason != NULL)
            *reason = "process is not capable";
         return 0;
      }
      if (nodes->rga3 != 0)
         d3d12_video_group_plan_add(plan, D3D12_VIDEO_ROLE_HW_RGA3,
                                    nodes->rga3, D3D12_VIDEO_UNIT_RGA3);
      if (nodes->iep2 != 0)
         d3d12_video_group_plan_add(plan, D3D12_VIDEO_ROLE_HW_IEP2,
                                    nodes->iep2, D3D12_VIDEO_UNIT_IEP2);
      if (plan->count > 0) {
         plan->companion = 1;
         plan->companion_main = 1;
      }
      return 1;
   }

   if (reason != NULL)
      *reason = "is not one of the three video queue types";
   return 0;
}

#endif /* D3D12_VIDEO_QUEUE_RULES_H */
