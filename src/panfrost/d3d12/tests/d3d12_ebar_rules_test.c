/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 增强屏障规则头的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架
 * 约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 只 include d3d12_ebar_rules.h：同步到阶段、访问到访问的换算逐值核对（全部、
 * 无、拆分、四种着色、四个光线追踪同步位与两个访问位、视频、流输出的访问与
 * 补阶段、表外位），并按开发板实测的 pfnBarrier 两组组合（全局与缓冲）输入
 * 原文取值、核对四个输出；布局表逐值核对
 * （认识与内部布局、每个值的队列位），并按规格的队列表核对相容判定；拆分判定
 * 四种；子资源区间的单个下标、全部、三段展开与四种越界。最后把规格的两张表里的每个状态位（含 GENERIC_READ 组合位）按表换成增强屏障的同步
 * 与访问，经本头换算，与传统规则头对同一状态位、同一队列类型的换算逐位对照：
 * 本头的阶段与访问都包含传统的结果，多出的位打印出来备查。
 *
 * 有两类例外，单测打印但不判失败：
 *   1. 运行时内部才用的状态位（六个视频位与加速结构状态）在本驱动不会出现：
 *      本头对视频换成分类的零掩码，对加速结构状态换成计算着色器阶段与加速
 *      结构读；传统规则头对视频按全部阶段与内存读写、对加速结构状态不换算
 *      （终身状态），两者不可比。
 *   2. SHADING_RATE_SOURCE：规格表把它换成像素着色阶段，传统规则头把它与视频
 *      一起按保守缺省（全部阶段与内存读写）处理，因为本驱动的访问常量
 *      里没有着色率源的阶段与访问位。按规格表换算的结果一定更窄，与保守缺省的
 *      "全部阶段"没法比包含关系。这一状态位在本驱动也不会出现（命令列表表不装
 *      着色率源的入口），见 d3d12_ebar_rules.h 文件头。
 * STREAM_OUT 不在例外之列：本头与传统规则头都按参考换成变换反馈的阶段与访问
 * 位，这一行的访问位在合成屏障时补上变换反馈阶段（d3d12_barrier_rules.h 的
 * d3d12_barrier_stages_for_access），两者的结果可比。
 * 除这两类之外的每个状态位、两类队列都必须包含；不包含时打印状态位并算失败。
 */
// 文档：D12-X12-EBAR

#include "d3d12_ebar_rules.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                           \
   do {                                                                       \
      if (!(cond)) {                                                          \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                   \
         fails++;                                                             \
      }                                                                       \
   } while (0)

/* 列表的 QueueFlags：直接列表是 3D；计算列表取开发板实测的 0x6（COMPUTE 与
 * COPY 两位）；复制列表是 COPY。 */
#define TEST_DIRECT  ((D3D12DDI_COMMAND_QUEUE_FLAGS)D3D12DDI_COMMAND_QUEUE_FLAG_3D)
#define TEST_COMPUTE ((D3D12DDI_COMMAND_QUEUE_FLAGS)0x6u)
#define TEST_COPY    ((D3D12DDI_COMMAND_QUEUE_FLAGS)D3D12DDI_COMMAND_QUEUE_FLAG_COPY)

/* ---- 同步与访问 ------------------------------------------------------------- */

static void
case_sync(void)
{
   uint32_t unknown, video;
   uint64_t stages;
   uint64_t compute_only;

   unknown = 0xdeadbeefu;
   video = 0xdeadbeefu;
   stages = d3d12_ebar_sync_stages(D3D12DDI_BARRIER_SYNC_ALL, TEST_DIRECT,
                                   &unknown, &video);
   CHECK(stages == D3D12_CMD_STAGE_ALL_COMMANDS);
   CHECK(unknown == 0);
   CHECK(video == 0);

   stages = d3d12_ebar_sync_stages(D3D12DDI_BARRIER_SYNC_NONE, TEST_DIRECT,
                                   &unknown, &video);
   CHECK(stages == D3D12_CMD_STAGE_NONE);

   stages = d3d12_ebar_sync_stages(D3D12DDI_BARRIER_SYNC_SPLIT, TEST_DIRECT,
                                   &unknown, &video);
   CHECK(stages == D3D12_CMD_STAGE_ALL_COMMANDS);

   /* 计算列表上的计算着色：只有计算着色器。 */
   stages = d3d12_ebar_sync_stages(D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING,
                                   TEST_COMPUTE, &unknown, &video);
   compute_only = stages;
   CHECK((stages & D3D12_CMD_STAGE_COMPUTE_SHADER) != 0);
   CHECK((stages & D3D12_CMD_STAGE_FRAGMENT_SHADER) == 0);

   /* 全部着色按队列的着色器阶段取：计算列表与队列的着色器阶段相等；直接列表
    * 上有片元着色器。 */
   stages = d3d12_ebar_sync_stages(D3D12DDI_BARRIER_SYNC_ALL_SHADING,
                                   TEST_COMPUTE, &unknown, &video);
   CHECK(stages == d3d12_barrier_queue_shader_stages(TEST_COMPUTE));
   stages = d3d12_ebar_sync_stages(D3D12DDI_BARRIER_SYNC_ALL_SHADING,
                                   TEST_DIRECT, &unknown, &video);
   CHECK((stages & D3D12_CMD_STAGE_FRAGMENT_SHADER) != 0);

   /* 非像素着色在直接列表上不拍照元着色器，含计算着色器。 */
   stages = d3d12_ebar_sync_stages(D3D12DDI_BARRIER_SYNC_NON_PIXEL_SHADING,
                                   TEST_DIRECT, &unknown, &video);
   CHECK((stages & D3D12_CMD_STAGE_FRAGMENT_SHADER) == 0);
   CHECK((stages & D3D12_CMD_STAGE_COMPUTE_SHADER) != 0);

   /* 四个光线追踪同步位逐个换算：RAYTRACING 换成计算着色器阶段（第一阶段没有
    * 光追着色器，内联光线查询在计算着色器里做）；BUILD 与 COPY 各换成加速结构
    * 的构建与拷贝阶段；EMIT 换成加速结构的拷贝阶段加传输的 COPY 阶段（构建后
    * 信息由 GPU 拷贝写）。unknown 与 video 两个输出都为 0。 */
   unknown = 0xdeadbeefu;
   video = 0xdeadbeefu;
   stages = d3d12_ebar_sync_stages(D3D12DDI_BARRIER_SYNC_RAYTRACING,
                                   TEST_COMPUTE, &unknown, &video);
   CHECK(stages == D3D12_CMD_STAGE_COMPUTE_SHADER);
   CHECK(unknown == 0);
   CHECK(video == 0);

   unknown = 0xdeadbeefu;
   video = 0xdeadbeefu;
   stages = d3d12_ebar_sync_stages(
      D3D12DDI_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE,
      TEST_COMPUTE, &unknown, &video);
   CHECK(stages == D3D12_CMD_STAGE_ACCELERATION_STRUCTURE_BUILD);
   CHECK(unknown == 0);
   CHECK(video == 0);

   unknown = 0xdeadbeefu;
   video = 0xdeadbeefu;
   stages = d3d12_ebar_sync_stages(
      D3D12DDI_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE,
      TEST_COMPUTE, &unknown, &video);
   CHECK(stages == D3D12_CMD_STAGE_ACCELERATION_STRUCTURE_COPY);
   CHECK(unknown == 0);
   CHECK(video == 0);

   unknown = 0xdeadbeefu;
   video = 0xdeadbeefu;
   stages = d3d12_ebar_sync_stages(
      D3D12DDI_BARRIER_SYNC_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO,
      TEST_COMPUTE, &unknown, &video);
   CHECK(stages == (D3D12_CMD_STAGE_ACCELERATION_STRUCTURE_COPY |
                    D3D12_CMD_STAGE_COPY));
   CHECK(unknown == 0);
   CHECK(video == 0);

   /* 构建位与计算着色同置：比只有计算着色多出构建阶段，两个输出为 0（逐位
    * 掩码与只算计算着色的那一行比）。 */
   unknown = 0xdeadbeefu;
   video = 0xdeadbeefu;
   stages = d3d12_ebar_sync_stages(
      D3D12DDI_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE |
         (uint32_t)D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING,
      TEST_COMPUTE, &unknown, &video);
   CHECK(stages ==
         (compute_only | D3D12_CMD_STAGE_ACCELERATION_STRUCTURE_BUILD));
   CHECK(unknown == 0);
   CHECK(video == 0);

   /* 传统 UAV 屏障换来的组合（全部着色与三个加速结构同步位同置）：阶段含
    * 加速结构的构建与拷贝阶段，另补清除阶段（d3d12_ebar_rules.h 文件头）。 */
   unknown = 0xdeadbeefu;
   video = 0xdeadbeefu;
   stages = d3d12_ebar_sync_stages(
      D3D12DDI_BARRIER_SYNC_ALL_SHADING |
         D3D12DDI_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE |
         D3D12DDI_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE |
         D3D12DDI_BARRIER_SYNC_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO,
      TEST_DIRECT, &unknown, &video);
   CHECK((stages & D3D12_CMD_STAGE_ACCELERATION_STRUCTURE_BUILD) != 0);
   CHECK((stages & D3D12_CMD_STAGE_ACCELERATION_STRUCTURE_COPY) != 0);
   CHECK((stages & D3D12_CMD_STAGE_COPY) != 0);
   CHECK((stages & D3D12_CMD_STAGE_CLEAR) != 0);
   CHECK((stages & D3D12_CMD_STAGE_FRAGMENT_SHADER) != 0);
   CHECK(unknown == 0);
   CHECK(video == 0);

   /* 视频同步：换成 0，视频位写进 out_video。 */
   unknown = 0xdeadbeefu;
   video = 0xdeadbeefu;
   stages = d3d12_ebar_sync_stages(D3D12DDI_BARRIER_SYNC_VIDEO_DECODE,
                                   TEST_DIRECT, &unknown, &video);
   CHECK(stages == D3D12_CMD_STAGE_NONE);
   CHECK(unknown == 0);
   CHECK(video == 0x100000u);

   /* 表外的位：整项按全部阶段，原值写进 out_unknown。 */
   unknown = 0xdeadbeefu;
   video = 0xdeadbeefu;
   stages = d3d12_ebar_sync_stages(0x00010000u, TEST_DIRECT, &unknown, &video);
   CHECK(stages == D3D12_CMD_STAGE_ALL_COMMANDS);
   CHECK(unknown == 0x00010000u);
   CHECK(video == 0);

   /* 输出可以为空：只取阶段。 */
   stages = d3d12_ebar_sync_stages(D3D12DDI_BARRIER_SYNC_COPY, TEST_COPY,
                                   NULL, NULL);
   CHECK(stages == D3D12_CMD_STAGE_COPY);
}

static void
case_access(void)
{
   uint32_t unknown, video;
   bool mixed;
   uint64_t flags;
   uint64_t shader_read;
   uint64_t uav;

   unknown = 0xdeadbeefu;
   video = 0xdeadbeefu;
   mixed = true;
   flags = d3d12_ebar_access_flags(D3D12DDI_BARRIER_ACCESS_COMMON,
                                   &unknown, &video, &mixed);
   CHECK(flags == (D3D12_CMD_ACCESS_MEMORY_READ |
                   D3D12_CMD_ACCESS_MEMORY_WRITE));
   CHECK(unknown == 0);
   CHECK(video == 0);
   CHECK(!mixed);

   mixed = true;
   flags = d3d12_ebar_access_flags(D3D12DDI_BARRIER_ACCESS_NO_ACCESS,
                                   &unknown, &video, &mixed);
   CHECK(flags == D3D12_CMD_ACCESS_NONE);
   CHECK(!mixed);

   /* NO_ACCESS 与着色器资源同置：等于只有着色器资源，混置标志为真。 */
   shader_read = d3d12_ebar_access_flags(D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
                                         &unknown, &video, &mixed);
   mixed = false;
   flags = d3d12_ebar_access_flags(
      D3D12DDI_BARRIER_ACCESS_NO_ACCESS |
         (uint32_t)D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      &unknown, &video, &mixed);
   CHECK(flags == shader_read);
   CHECK(mixed);

   /* 两个光线追踪访问位逐个换算：读换成加速结构读，写换成加速结构写。 */
   unknown = 0xdeadbeefu;
   video = 0xdeadbeefu;
   flags = d3d12_ebar_access_flags(
      D3D12DDI_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ,
      &unknown, &video, &mixed);
   CHECK(flags == D3D12_CMD_ACCESS_ACCELERATION_STRUCTURE_READ);
   CHECK(unknown == 0);
   CHECK(video == 0);
   CHECK(!mixed);

   unknown = 0xdeadbeefu;
   video = 0xdeadbeefu;
   flags = d3d12_ebar_access_flags(
      D3D12DDI_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE,
      &unknown, &video, &mixed);
   CHECK(flags == D3D12_CMD_ACCESS_ACCELERATION_STRUCTURE_WRITE);
   CHECK(unknown == 0);
   CHECK(video == 0);

   flags = d3d12_ebar_access_flags(
      D3D12DDI_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ |
         D3D12DDI_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE,
      &unknown, &video, &mixed);
   CHECK(flags == (D3D12_CMD_ACCESS_ACCELERATION_STRUCTURE_READ |
                   D3D12_CMD_ACCESS_ACCELERATION_STRUCTURE_WRITE));

   /* 加速结构读与无序访问同置：等于只有无序访问再加加速结构读，两个输出
    * 为 0。 */
   uav = d3d12_ebar_access_flags(
      D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS, &unknown, &video, &mixed);
   unknown = 0xdeadbeefu;
   video = 0xdeadbeefu;
   flags = d3d12_ebar_access_flags(
      D3D12DDI_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ |
         (uint32_t)D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS,
      &unknown, &video, &mixed);
   CHECK(flags == (uav | D3D12_CMD_ACCESS_ACCELERATION_STRUCTURE_READ));
   CHECK(unknown == 0);
   CHECK(video == 0);

   /* 表外的位：按内存读写，原值写进 out_unknown。 */
   unknown = 0xdeadbeefu;
   video = 0xdeadbeefu;
   flags = d3d12_ebar_access_flags(0x00800000u, &unknown, &video, &mixed);
   CHECK(flags == (D3D12_CMD_ACCESS_MEMORY_READ |
                   D3D12_CMD_ACCESS_MEMORY_WRITE));
   CHECK(unknown == 0x00800000u);
   CHECK(video == 0);

   /* 六个视频位：换成 0，写进 out_video。 */
   flags = d3d12_ebar_access_flags(
      D3D12DDI_BARRIER_ACCESS_VIDEO_DECODE_READ | D3D12DDI_BARRIER_ACCESS_VIDEO_DECODE_WRITE |
      D3D12DDI_BARRIER_ACCESS_VIDEO_PROCESS_READ | D3D12DDI_BARRIER_ACCESS_VIDEO_PROCESS_WRITE |
      D3D12DDI_BARRIER_ACCESS_VIDEO_ENCODE_READ | D3D12DDI_BARRIER_ACCESS_VIDEO_ENCODE_WRITE,
      &unknown, &video, &mixed);
   CHECK(flags == D3D12_CMD_ACCESS_NONE);
   CHECK(video == D3D12_EBAR_ACCESS_VIDEO);
   CHECK(unknown == 0);

   /* 流输出的访问：变换反馈的三位，不再按内存读写。 */
   flags = d3d12_ebar_access_flags(D3D12DDI_BARRIER_ACCESS_STREAM_OUTPUT,
                                   &unknown, &video, &mixed);
   CHECK(flags == (D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_WRITE |
                   D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ |
                   D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE));
   CHECK(unknown == 0);
   CHECK(video == 0);
}

/* ---- 开发板实测的 pfnBarrier 组合 ------------------------------------------- */

/* 下面两行取自开发板实测的 pfnBarrier 组合（探针的 UAV 屏障由运行时换成
 * pfnBarrier，运行时不再调 pfnResourceBarrier）：全局一项 SyncBefore 与
 * SyncAfter 都是 0x180d000、AccessBefore 与 AccessAfter 都是 0xc010；缓冲一项
 * 源侧同步 0x180d000、访问 0x10，目的侧同步 0x200、访问 0x800。两行的同步都是
 * 全部着色（0x1000）、构建后信息（0x4000）、UAV 清除（0x8000）、加速结构构建
 * （0x800000）与拷贝（0x1000000）五个位，换算结果因此含加速结构的构建与拷贝
 * 阶段，构建后信息另带传输的 COPY 阶段；全局一项的访问是加速结构的读、写与
 * 无序访问三位。列表按原文的换算结果取 direct（3D）：原文的阶段含片元着色器。
 *
 * 期望值按本头的换算函数写死：全局一项的阶段为光栅化前的着色器、片元与计算
 * 三个着色阶段、顶点属性输入、清除、全部传输、加速结构的构建与拷贝两个阶段与
 * 传输的 COPY 阶段，访问为着色器读、着色器写、传输写与两个加速结构访问；缓冲
 * 一项的源侧与全局一项相同，目的侧只有传输的 COPY 阶段与传输读。 */
static void
case_board_pfn_barrier(void)
{
   struct d3d12_barrier_combine combine;
   uint32_t unknown, video;
   bool mixed;
   uint64_t src_stages, src_access, dst_stages, dst_access;

   /* 全局一项：两侧相同。 */
   unknown = 0xdeadbeefu;
   video = 0xdeadbeefu;
   mixed = true;
   src_stages = d3d12_ebar_sync_stages(0x180d000u, TEST_DIRECT, &unknown,
                                       &video);
   src_access = d3d12_ebar_access_flags(0xc010u, &unknown, &video, &mixed);
   CHECK(unknown == 0);
   CHECK(video == 0);
   CHECK(!mixed);
   /* 构建与拷贝两个阶段、加速结构读与写两个访问都出现在结果里；COPY 阶段由
    * 构建后信息一位带来。 */
   CHECK((src_stages & D3D12_CMD_STAGE_ACCELERATION_STRUCTURE_BUILD) != 0);
   CHECK((src_stages & D3D12_CMD_STAGE_ACCELERATION_STRUCTURE_COPY) != 0);
   CHECK((src_stages & D3D12_CMD_STAGE_COPY) != 0);
   CHECK((src_access & D3D12_CMD_ACCESS_ACCELERATION_STRUCTURE_READ) != 0);
   CHECK((src_access & D3D12_CMD_ACCESS_ACCELERATION_STRUCTURE_WRITE) != 0);

   d3d12_barrier_combine_init(&combine);
   d3d12_barrier_combine_add(&combine, src_stages, src_access, src_stages,
                             src_access);
   CHECK(combine.src_stages == 0x6912001880ull);
   CHECK(combine.src_access == 0x601060ull);
   CHECK(combine.dst_stages == 0x6912001880ull);
   CHECK(combine.dst_access == 0x601060ull);
   CHECK(combine.full_count == 1);

   /* 缓冲一项：源侧的同步与全局一项相同、访问只有无序访问，目的侧是传输读。 */
   unknown = 0xdeadbeefu;
   video = 0xdeadbeefu;
   mixed = true;
   src_stages = d3d12_ebar_sync_stages(0x180d000u, TEST_DIRECT, &unknown,
                                       &video);
   src_access = d3d12_ebar_access_flags(0x10u, &unknown, &video, &mixed);
   CHECK(unknown == 0);
   CHECK(video == 0);
   CHECK(!mixed);
   dst_stages = d3d12_ebar_sync_stages(0x200u, TEST_DIRECT, &unknown, &video);
   dst_access = d3d12_ebar_access_flags(0x800u, &unknown, &video, &mixed);
   CHECK(unknown == 0);
   CHECK(video == 0);
   CHECK(!mixed);

   d3d12_barrier_combine_init(&combine);
   d3d12_barrier_combine_add(&combine, src_stages, src_access, dst_stages,
                             dst_access);
   CHECK(combine.src_stages == 0x6912001880ull);
   CHECK(combine.src_access == 0x1060ull);
   CHECK(combine.dst_stages == 0x100000000ull);
   CHECK(combine.dst_access == 0x800ull);
   CHECK(combine.full_count == 1);
}

/* ---- 流输出的访问补阶段 ----------------------------------------------------- */

/* ACCESS_STREAM_OUTPUT 配三种同步：访问换成变换反馈的三位，合成屏障之后阶段里
 * 有变换反馈阶段；同步点了顶点着色（顶点着色、全部着色）时另有间接绘制阶段，
 * 全部阶段已经是全部命令、不变。合成在 d3d12_barrier_combine_add 里做，这里经
 * 同一个函数核对驱动的结果。 */
static void
case_stream_output(void)
{
   static const struct {
      uint32_t sync;
      uint64_t stages;
   } table[] = {
      { D3D12DDI_BARRIER_SYNC_VERTEX_SHADING,
        D3D12_CMD_STAGE_PRE_RASTERIZATION_SHADERS |
           D3D12_CMD_STAGE_VERTEX_ATTRIBUTE_INPUT |
           D3D12_CMD_STAGE_TRANSFORM_FEEDBACK |
           D3D12_CMD_STAGE_DRAW_INDIRECT },
      { D3D12DDI_BARRIER_SYNC_ALL_SHADING,
        D3D12_CMD_STAGE_PRE_RASTERIZATION_SHADERS |
           D3D12_CMD_STAGE_FRAGMENT_SHADER |
           D3D12_CMD_STAGE_COMPUTE_SHADER |
           D3D12_CMD_STAGE_VERTEX_ATTRIBUTE_INPUT |
           D3D12_CMD_STAGE_TRANSFORM_FEEDBACK |
           D3D12_CMD_STAGE_DRAW_INDIRECT },
      { D3D12DDI_BARRIER_SYNC_ALL, D3D12_CMD_STAGE_ALL_COMMANDS },
   };
   const uint64_t want_access =
      D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_WRITE |
      D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ |
      D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE;
   unsigned i;

   for (i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
      struct d3d12_barrier_combine combine;
      uint32_t unknown, video;
      bool mixed;
      uint64_t stages, access;

      unknown = 0xdeadbeefu;
      video = 0xdeadbeefu;
      mixed = true;
      stages = d3d12_ebar_sync_stages(table[i].sync, TEST_DIRECT, &unknown,
                                      &video);
      access = d3d12_ebar_access_flags(D3D12DDI_BARRIER_ACCESS_STREAM_OUTPUT,
                                       &unknown, &video, &mixed);
      CHECK(unknown == 0);
      CHECK(video == 0);
      CHECK(!mixed);
      CHECK(access == want_access);

      d3d12_barrier_combine_init(&combine);
      d3d12_barrier_combine_add(&combine, D3D12_CMD_STAGE_NONE,
                                D3D12_CMD_ACCESS_NONE, stages, access);
      CHECK(combine.dst_stages == table[i].stages);
      CHECK(combine.dst_access == want_access);
      /* 源一侧没有流输出的访问位：原样并进，不补阶段。 */
      CHECK(combine.src_stages == D3D12_CMD_STAGE_NONE);
      CHECK(combine.src_access == D3D12_CMD_ACCESS_NONE);
      CHECK(combine.full_count == 1);
   }
}

/* ---- 布局表 ----------------------------------------------------------------- */

/* 期望表按规格的队列表逐行写（不抄规则头）：每个布局认识与否、是否
 * 内部布局、哪些队列类型可用。视频队列的三位在本驱动的列表上没有，只出现在
 * 布局表里。VIDEO_QUEUE_COMMON 与 UNDEFINED 不在规格的队列表里，按规则头文件
 * 头写的两条推断记。 */
static const struct {
   uint32_t layout;
   bool legacy;
   uint8_t queue_mask;
} layout_expect[] = {
   { 0xFFFFFFFFu, false, 0x3Fu }, /* UNDEFINED */
   { D3D12DDI_BARRIER_LAYOUT_COMMON, false, 0x3Fu },
   { D3D12DDI_BARRIER_LAYOUT_GENERIC_READ, false, 0x03u },
   { D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET, false, 0x01u },
   { D3D12DDI_BARRIER_LAYOUT_UNORDERED_ACCESS, false, 0x03u },
   { D3D12DDI_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE, false, 0x01u },
   { D3D12DDI_BARRIER_LAYOUT_DEPTH_STENCIL_READ, false, 0x01u },
   { D3D12DDI_BARRIER_LAYOUT_SHADER_RESOURCE, false, 0x03u },
   { D3D12DDI_BARRIER_LAYOUT_COPY_SOURCE, false, 0x03u },
   { D3D12DDI_BARRIER_LAYOUT_COPY_DEST, false, 0x03u },
   { D3D12DDI_BARRIER_LAYOUT_RESOLVE_SOURCE, false, 0x01u },
   { D3D12DDI_BARRIER_LAYOUT_RESOLVE_DEST, false, 0x01u },
   { D3D12DDI_BARRIER_LAYOUT_SHADING_RATE_SOURCE, false, 0x01u },
   { D3D12DDI_BARRIER_LAYOUT_VIDEO_DECODE_READ, false, 0x08u },
   { D3D12DDI_BARRIER_LAYOUT_VIDEO_DECODE_WRITE, false, 0x08u },
   { D3D12DDI_BARRIER_LAYOUT_VIDEO_PROCESS_READ, false, 0x10u },
   { D3D12DDI_BARRIER_LAYOUT_VIDEO_PROCESS_WRITE, false, 0x10u },
   { D3D12DDI_BARRIER_LAYOUT_VIDEO_ENCODE_READ, false, 0x20u },
   { D3D12DDI_BARRIER_LAYOUT_VIDEO_ENCODE_WRITE, false, 0x20u },
   { D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_COMMON, false, 0x01u },
   { D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ, false, 0x01u },
   { D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_UNORDERED_ACCESS, false, 0x01u },
   { D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_SHADER_RESOURCE, false, 0x01u },
   { D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_SOURCE, false, 0x01u },
   { D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_DEST, false, 0x01u },
   { D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_COMMON, false, 0x02u },
   { D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_GENERIC_READ, false, 0x02u },
   { D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_UNORDERED_ACCESS, false, 0x02u },
   { D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_SHADER_RESOURCE, false, 0x02u },
   { D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_COPY_SOURCE, false, 0x02u },
   { D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_COPY_DEST, false, 0x02u },
   { D3D12DDI_BARRIER_LAYOUT_VIDEO_QUEUE_COMMON, false, 0x38u },
   /* 内部布局五个：任何队列都收下。WDK 头里这一项的取值是 31（不是 33），
    * 0x80000000～0x80000003 是另外四个。 */
   { D3D12DDI_BARRIER_LAYOUT_LEGACY_DIRECT_QUEUE_GENERIC_READ_COMPUTE_QUEUE_ACCESSIBLE,
     true, 0x3Fu },
   { 0x80000000u, true, 0x3Fu }, /* LEGACY_COPY_SOURCE */
   { 0x80000001u, true, 0x3Fu }, /* LEGACY_COPY_DEST */
   { 0x80000002u, true, 0x3Fu }, /* LEGACY_SHADER_RESOURCE */
   { 0x80000003u, true, 0x3Fu }, /* LEGACY_PIXEL_SHADER_RESOURCE */
};

static void
case_layout_table(void)
{
   struct d3d12_ebar_layout_info info;
   unsigned i, legacy_count = 0;

   for (i = 0; i < sizeof(layout_expect) / sizeof(layout_expect[0]); i++) {
      d3d12_ebar_layout_info(layout_expect[i].layout, &info);
      CHECK(info.known);
      CHECK(info.legacy == layout_expect[i].legacy);
      CHECK(info.queue_mask == layout_expect[i].queue_mask);
      if (info.legacy)
         legacy_count++;
   }
   CHECK(legacy_count == 5);

   /* PRESENT 与 COMMON 同值（0），按同一行处理；UNDEFINED 是 0xffffffff。 */
   CHECK((uint32_t)D3D12DDI_BARRIER_LAYOUT_PRESENT ==
         (uint32_t)D3D12DDI_BARRIER_LAYOUT_COMMON);
   CHECK((uint32_t)D3D12DDI_BARRIER_LAYOUT_UNDEFINED == 0xFFFFFFFFu);

   /* 0x1f 之后的取值、0x80000004 与最大值：都不认识。32 与 33 是枚举里没有
    * 的取值（WDK 头的内部布局在 31），一并不认识。 */
   {
      const uint32_t unknown_layouts[] = { 32u, 33u, 34u, 0x80000004u, 0x7FFFFFFFu };

      for (i = 0; i < sizeof(unknown_layouts) / sizeof(unknown_layouts[0]); i++) {
         d3d12_ebar_layout_info(unknown_layouts[i], &info);
         CHECK(!info.known);
         CHECK(!info.legacy);
         CHECK(info.queue_mask == 0);
      }
   }
}

static void
case_layout_queue(void)
{
   /* 与列表的队列类型不符。 */
   CHECK(!d3d12_ebar_layout_queue_ok(D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET,
                                     TEST_COMPUTE));
   CHECK(!d3d12_ebar_layout_queue_ok(D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_COMMON,
                                     TEST_DIRECT));
   CHECK(!d3d12_ebar_layout_queue_ok(D3D12DDI_BARRIER_LAYOUT_SHADER_RESOURCE,
                                     TEST_COPY));
   CHECK(!d3d12_ebar_layout_queue_ok(D3D12DDI_BARRIER_LAYOUT_VIDEO_DECODE_READ,
                                     TEST_DIRECT));

   /* 相符：内部布局任何队列、公共布局在复制列表、计算队列的公共布局。 */
   CHECK(d3d12_ebar_layout_queue_ok(
      D3D12DDI_BARRIER_LAYOUT_LEGACY_PIXEL_SHADER_RESOURCE, TEST_COMPUTE));
   CHECK(d3d12_ebar_layout_queue_ok(
      D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_DEST, TEST_COPY));
   CHECK(d3d12_ebar_layout_queue_ok(D3D12DDI_BARRIER_LAYOUT_COMMON, TEST_COPY));
   CHECK(d3d12_ebar_layout_queue_ok(
      D3D12DDI_BARRIER_LAYOUT_LEGACY_DIRECT_QUEUE_GENERIC_READ_COMPUTE_QUEUE_ACCESSIBLE,
      TEST_COMPUTE));

   /* 没有类型位的 QueueFlags 回假。 */
   CHECK(!d3d12_ebar_layout_queue_ok(D3D12DDI_BARRIER_LAYOUT_COMMON,
                                     (D3D12DDI_COMMAND_QUEUE_FLAGS)0));
}

/* ---- 拆分 ------------------------------------------------------------------- */

static void
case_split(void)
{
   CHECK(d3d12_ebar_split_plan(D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING,
                               D3D12DDI_BARRIER_SYNC_SPLIT) ==
         D3D12_EBAR_SPLIT_BEGIN);
   CHECK(d3d12_ebar_split_plan(D3D12DDI_BARRIER_SYNC_SPLIT,
                               D3D12DDI_BARRIER_SYNC_PIXEL_SHADING) ==
         D3D12_EBAR_SPLIT_END);
   CHECK(d3d12_ebar_split_plan(D3D12DDI_BARRIER_SYNC_SPLIT,
                               D3D12DDI_BARRIER_SYNC_SPLIT) ==
         D3D12_EBAR_SPLIT_INVALID);
   CHECK(d3d12_ebar_split_plan(D3D12DDI_BARRIER_SYNC_ALL,
                               D3D12DDI_BARRIER_SYNC_ALL) ==
         D3D12_EBAR_SPLIT_NONE);
}

/* ---- 子资源区间 ------------------------------------------------------------- */

static void
range_case(uint32_t index, uint32_t mips, uint32_t first_layer,
           uint32_t slices, uint32_t first_plane, uint32_t planes,
           int expect_ok, const char *expect_field, bool expect_all,
           bool expect_single, uint32_t expect_index, unsigned expect_count)
{
   D3D12DDI_BARRIER_SUBRESOURCE_RANGE_0088 r;
   struct d3d12_ebar_range range;
   const char *field;

   r.IndexOrFirstMipLevel = index;
   r.NumMipLevels = mips;
   r.FirstArraySlice = first_layer;
   r.NumArraySlices = slices;
   r.FirstPlane = first_plane;
   r.NumPlanes = planes;

   field = NULL;
   CHECK(d3d12_ebar_subresource_range(&r, 4, 2, 1, &range, &field) == expect_ok);
   if (!expect_ok) {
      CHECK(field != NULL && expect_field != NULL &&
            strcmp(field, expect_field) == 0);
      return;
   }
   CHECK(field == NULL);
   CHECK(range.all == expect_all);
   CHECK(range.single == expect_single);
   if (expect_single)
      CHECK(range.index == expect_index);
   CHECK(range.mip_count * range.layer_count * range.plane_count ==
         expect_count);
}

static void
case_range(void)
{
   /* 4 级 mip、2 层、1 个平面（共 8 个子资源）。 */
   range_case(0xFFFFFFFFu, 0, 0, 0, 0, 0, 1, NULL, true, false, 0, 8);
   range_case(5, 0, 0, 0, 0, 0, 1, NULL, false, true, 5, 1);
   range_case(8, 0, 0, 0, 0, 0, 0, "IndexOrFirstMipLevel", false, false, 0, 0);
   range_case(1, 2, 0, 2, 0, 1, 1, NULL, false, false, 0, 4);
   range_case(3, 2, 0, 1, 0, 1, 0, "NumMipLevels", false, false, 0, 0);
   range_case(0, 1, 1, 2, 0, 1, 0, "NumArraySlices", false, false, 0, 0);
   range_case(0, 1, 0, 1, 1, 1, 0, "NumPlanes", false, false, 0, 0);
   range_case(0, 1, 0, 0, 0, 1, 0, "NumArraySlices", false, false, 0, 0);
}

/* ---- 与状态位换算的对照 ----------------------------------------------------- */

/* 三条对照：规格表的同步与访问两列、传统一侧是否按保守缺省处理、以及不判失败
 * 的理由（文件头）。 */
enum compare_kind {
   COMPARE_EXACT = 0,
   COMPARE_LEGACY_DEFAULT,
   COMPARE_NO_MODULE,
};

/* 规格的两张表逐行抄成同步与访问两个掩码；COMMON 的访问是
 * D3D12_BARRIER_ACCESS_COMMON（0）。GENERIC_READ 一行是六个只读状态位的组合，
 * 同步与访问按表逐位取并。 */
static const struct {
   uint32_t state;
   uint32_t sync;
   uint32_t access;
   enum compare_kind kind;
} state_rows[] = {
   { D3D12DDI_RESOURCE_STATE_COMMON,
     D3D12DDI_BARRIER_SYNC_ALL, D3D12DDI_BARRIER_ACCESS_COMMON,
     COMPARE_EXACT },
   { D3D12DDI_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER,
     D3D12DDI_BARRIER_SYNC_ALL_SHADING,
     D3D12DDI_BARRIER_ACCESS_VERTEX_BUFFER | D3D12DDI_BARRIER_ACCESS_CONSTANT_BUFFER,
     COMPARE_EXACT },
   { D3D12DDI_RESOURCE_STATE_INDEX_BUFFER,
     D3D12DDI_BARRIER_SYNC_INDEX_INPUT, D3D12DDI_BARRIER_ACCESS_INDEX_BUFFER,
     COMPARE_EXACT },
   { D3D12DDI_RESOURCE_STATE_RENDER_TARGET,
     D3D12DDI_BARRIER_SYNC_RENDER_TARGET, D3D12DDI_BARRIER_ACCESS_RENDER_TARGET,
     COMPARE_EXACT },
   { D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS,
     D3D12DDI_BARRIER_SYNC_ALL_SHADING |
        D3D12DDI_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE |
        D3D12DDI_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE |
        D3D12DDI_BARRIER_SYNC_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO,
     D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS,
     COMPARE_EXACT },
   { D3D12DDI_RESOURCE_STATE_DEPTH_WRITE,
     D3D12DDI_BARRIER_SYNC_DEPTH_STENCIL,
     D3D12DDI_BARRIER_ACCESS_DEPTH_STENCIL_WRITE,
     COMPARE_EXACT },
   { D3D12DDI_RESOURCE_STATE_DEPTH_READ,
     D3D12DDI_BARRIER_SYNC_DEPTH_STENCIL,
     D3D12DDI_BARRIER_ACCESS_DEPTH_STENCIL_READ,
     COMPARE_EXACT },
   { D3D12DDI_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
     D3D12DDI_BARRIER_SYNC_NON_PIXEL_SHADING,
     D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE, COMPARE_EXACT },
   { D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
     D3D12DDI_BARRIER_SYNC_PIXEL_SHADING,
     D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE, COMPARE_EXACT },
   { D3D12DDI_RESOURCE_STATE_STREAM_OUT,
     D3D12DDI_BARRIER_SYNC_VERTEX_SHADING,
     D3D12DDI_BARRIER_ACCESS_STREAM_OUTPUT, COMPARE_EXACT },
   { D3D12DDI_RESOURCE_STATE_INDIRECT_ARGUMENT,
     D3D12DDI_BARRIER_SYNC_EXECUTE_INDIRECT,
     D3D12DDI_BARRIER_ACCESS_INDIRECT_ARGUMENT, COMPARE_EXACT },
   { D3D12DDI_RESOURCE_STATE_COPY_DEST,
     D3D12DDI_BARRIER_SYNC_COPY, D3D12DDI_BARRIER_ACCESS_COPY_DEST,
     COMPARE_EXACT },
   { D3D12DDI_RESOURCE_STATE_COPY_SOURCE,
     D3D12DDI_BARRIER_SYNC_COPY, D3D12DDI_BARRIER_ACCESS_COPY_SOURCE,
     COMPARE_EXACT },
   { D3D12DDI_RESOURCE_STATE_RESOLVE_DEST,
     D3D12DDI_BARRIER_SYNC_RESOLVE, D3D12DDI_BARRIER_ACCESS_RESOLVE_DEST,
     COMPARE_EXACT },
   { D3D12DDI_RESOURCE_STATE_RESOLVE_SOURCE,
     D3D12DDI_BARRIER_SYNC_RESOLVE, D3D12DDI_BARRIER_ACCESS_RESOLVE_SOURCE,
     COMPARE_EXACT },
   { D3D12DDI_RESOURCE_STATE_0020_VIDEO_DECODE_READ,
     D3D12DDI_BARRIER_SYNC_VIDEO_DECODE,
     D3D12DDI_BARRIER_ACCESS_VIDEO_DECODE_READ, COMPARE_NO_MODULE },
   { D3D12DDI_RESOURCE_STATE_0020_VIDEO_DECODE_WRITE,
     D3D12DDI_BARRIER_SYNC_VIDEO_DECODE,
     D3D12DDI_BARRIER_ACCESS_VIDEO_DECODE_WRITE, COMPARE_NO_MODULE },
   { D3D12DDI_RESOURCE_STATE_0020_VIDEO_PROCESS_READ,
     D3D12DDI_BARRIER_SYNC_VIDEO_PROCESS,
     D3D12DDI_BARRIER_ACCESS_VIDEO_PROCESS_READ, COMPARE_NO_MODULE },
   { D3D12DDI_RESOURCE_STATE_0020_VIDEO_PROCESS_WRITE,
     D3D12DDI_BARRIER_SYNC_VIDEO_PROCESS,
     D3D12DDI_BARRIER_ACCESS_VIDEO_PROCESS_WRITE, COMPARE_NO_MODULE },
   { D3D12DDI_RESOURCE_STATE_0060_VIDEO_ENCODE_READ,
     D3D12DDI_BARRIER_SYNC_VIDEO_ENCODE,
     D3D12DDI_BARRIER_ACCESS_VIDEO_ENCODE_READ, COMPARE_NO_MODULE },
   { D3D12DDI_RESOURCE_STATE_0060_VIDEO_ENCODE_WRITE,
     D3D12DDI_BARRIER_SYNC_VIDEO_ENCODE,
     D3D12DDI_BARRIER_ACCESS_VIDEO_ENCODE_WRITE, COMPARE_NO_MODULE },
   { D3D12DDI_RESOURCE_STATE_0062_SHADING_RATE_SOURCE,
     D3D12DDI_BARRIER_SYNC_PIXEL_SHADING,
     D3D12DDI_BARRIER_ACCESS_SHADING_RATE_SOURCE, COMPARE_LEGACY_DEFAULT },
   /* 加速结构状态是终身状态，本头换成计算着色器阶段与加速结构读；传统规则头
    * 不为它产生阶段与访问（两侧为空），这一行只打印多出的位。 */
   { D3D12DDI_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
     D3D12DDI_BARRIER_SYNC_RAYTRACING,
     D3D12DDI_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ,
     COMPARE_NO_MODULE },
   /* 只读状态的组合 GENERIC_READ（SDK 的 0x1|0x2|0x40|0x80|0x200|0x800）：
    * 六个状态位各取表里的同步与访问再取并。 */
   { D3D12_BARRIER_STATE_GENERIC_READ,
     D3D12DDI_BARRIER_SYNC_ALL_SHADING | D3D12DDI_BARRIER_SYNC_INDEX_INPUT |
        D3D12DDI_BARRIER_SYNC_NON_PIXEL_SHADING |
        D3D12DDI_BARRIER_SYNC_PIXEL_SHADING |
        D3D12DDI_BARRIER_SYNC_EXECUTE_INDIRECT |
        D3D12DDI_BARRIER_SYNC_COPY,
     D3D12DDI_BARRIER_ACCESS_VERTEX_BUFFER |
        D3D12DDI_BARRIER_ACCESS_CONSTANT_BUFFER |
        D3D12DDI_BARRIER_ACCESS_INDEX_BUFFER |
        D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE |
        D3D12DDI_BARRIER_ACCESS_INDIRECT_ARGUMENT |
        D3D12DDI_BARRIER_ACCESS_COPY_SOURCE,
     COMPARE_EXACT },
};

static const char *
compare_kind_name(enum compare_kind kind)
{
   switch (kind) {
   case COMPARE_LEGACY_DEFAULT:
      return "legacy conservative default";
   case COMPARE_NO_MODULE:
      return "module not supported";
   default:
      return "exact";
   }
}

static void
case_legacy_compare(void)
{
   const D3D12DDI_COMMAND_QUEUE_FLAGS queues[] = { TEST_DIRECT, TEST_COMPUTE };
   unsigned i, q;

   for (i = 0; i < sizeof(state_rows) / sizeof(state_rows[0]); i++) {
      for (q = 0; q < sizeof(queues) / sizeof(queues[0]); q++) {
         uint32_t unknown, video;
         bool mixed;
         uint64_t ebar_stages, ebar_access;
         uint64_t legacy_stages = 0, legacy_access = 0;
         uint64_t extra_stages, extra_access;
         uint64_t missing_stages, missing_access;

         unknown = 0xdeadbeefu;
         video = 0xdeadbeefu;
         mixed = true;
         ebar_stages = d3d12_ebar_sync_stages(state_rows[i].sync, queues[q],
                                               &unknown, &video);
         ebar_access = d3d12_ebar_access_flags(state_rows[i].access, &unknown,
                                               &video, &mixed);
         /* 流输出的访问位在合成屏障时补上变换反馈阶段（驱动在
          * d3d12_barrier_combine_add 里补），这里照做之后与传统规则头
          * 比较。 */
         ebar_stages =
            d3d12_barrier_stages_for_access(ebar_stages, ebar_access);

         /* 传统规则头对同一状态位（组合位按位展开）与同一队列的换算。 */
         CHECK(d3d12_barrier_states_convert(
                  (D3D12DDI_RESOURCE_STATES)state_rows[i].state, queues[q],
                  "states", NULL, &legacy_stages, &legacy_access) == 1);

         extra_stages = ebar_stages & ~legacy_stages;
         extra_access = ebar_access & ~legacy_access;
         missing_stages = legacy_stages & ~ebar_stages;
         missing_access = legacy_access & ~ebar_access;

         if (extra_stages != 0 || extra_access != 0) {
            printf("ebar extra: state=0x%08x queue=0x%x "
                   "stages=0x%016llx access=0x%016llx\n",
                   (unsigned)state_rows[i].state, (unsigned)queues[q],
                   (unsigned long long)extra_stages,
                   (unsigned long long)extra_access);
         }
         if (missing_stages != 0 || missing_access != 0) {
            if (state_rows[i].kind == COMPARE_EXACT) {
               printf("ebar missing: state=0x%08x queue=0x%x "
                      "stages=0x%016llx access=0x%016llx\n",
                      (unsigned)state_rows[i].state, (unsigned)queues[q],
                      (unsigned long long)missing_stages,
                      (unsigned long long)missing_access);
               fails++;
            } else {
               printf("ebar legacy wider (%s): state=0x%08x queue=0x%x "
                      "stages=0x%016llx access=0x%016llx\n",
                      compare_kind_name(state_rows[i].kind),
                      (unsigned)state_rows[i].state, (unsigned)queues[q],
                      (unsigned long long)missing_stages,
                      (unsigned long long)missing_access);
            }
         }
      }
   }
}

int
main(void)
{
   case_sync();
   case_access();
   case_board_pfn_barrier();
   case_stream_output();
   case_layout_table();
   case_layout_queue();
   case_split();
   case_range();
   case_legacy_compare();

   printf("d3d12_ebar_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
