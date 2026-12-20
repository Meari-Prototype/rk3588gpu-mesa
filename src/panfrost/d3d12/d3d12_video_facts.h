/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 视频事实的对外接口（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * struct d3d12_video_facts 是适配器第一次被要视频能力（或扩展特性）时经 gdi32
 * 读出的一组读数，此后只读不改：节点映射、四个专利开关的读数、一次 0xE08 的
 * 读数与实验开关的取值，以及读到哪一步失败与原因。读不到的项按"没有"处理
 * （节点序 0、开关关、ok 假），不另设回退。
 *
 * 读取的实现与测试注入在 d3d12_video_facts.cpp（C++，要 d3dkmthk.h 与公共层
 * 的头）；适配器对象上的"只读一次"状态在 d3d12_adapter.c，经
 * d3d12_adapter_video_facts 取。本头按 C 与 C++ 都能包含。
 *
 * 文档：VID-D12V
 */

#ifndef D3D12_VIDEO_FACTS_H
#define D3D12_VIDEO_FACTS_H

#include <stddef.h>
#include <stdint.h>

#include "d3d12_video_rules.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 视频单元的个数与单元号（与 vcore_c.h 的 VcoreCVideoUnit 同值；公共层的单元号
 * 1～8，下标 = 单元号 - 1。单元 6 是编码单元、本驱动用户态不用，单元 7 是 RGA3、
 * 单元 8 是 IEP2）。 */
#define D3D12_VIDEO_UNIT_COUNT 8

/* 适配器键的五个开关：两个解码（VideoDecodeH264、VideoDecodeHevc）与三个编码
 * （VideoEncodeH264、VideoEncodeHevc、VideoEncodeH264Ltr），下标与
 * d3d12_video_rules.h 的 d3d12_video_switch_names 相同。kind 取 enum
 * d3d12_video_switch_kind（公共层 SwitchKind 的同值镜像），value 是读到的 DWORD
 * （kind 不是 ON / OFF_VALUE 时为 0）。缺省（没读到）kind = MISSING、value = 0，
 * 前两个编码开关与两个解码开关按关；VideoEncodeH264Ltr（下标 4）按开，见
 * d3d12_video_rules.h 的 d3d12_video_h264_ltr_switch_on。 */
struct d3d12_video_facts_switch {
   uint32_t kind;
   uint32_t value;
};

/* 一次视频事实的读数。字段分五组，次序即读取的次序。 */
struct d3d12_video_facts {
   /* 1. 节点映射：认出本 GPU 的 KMT 适配器后按节点序 1、2、3……查节点元数据
    * 得到。node_ordinal[单元号 - 1] 是该单元的节点序，0 = 没有该单元的节点；
    * nodes_read 为 0 表示没有发过查询（没有认出本 GPU、枚举失败），此时
    * node_ordinal 全 0、fail_step 是对应的一步。 */
   uint32_t node_ordinal[D3D12_VIDEO_UNIT_COUNT];
   uint32_t nodes_read;    /* 发过节点元数据查询 */
   uint32_t nodes_queried; /* 答复了的节点个数（节点序 1 起） */
   uint32_t nodes_stop_nt; /* 停下的那一次查询的返回值（查满 63 个为 0） */

   /* 2. 五个开关与视频处理硬件开关的读数与原因（原因即 kind，短词取公共层的
    * SwitchKindText）。 */
   struct d3d12_video_facts_switch sw[D3D12_VIDEO_SWITCH_COUNT];
   struct d3d12_video_facts_switch vp_hw;

   /* 3. 一次 0xE08 VIDEO_STATE 的读数。ok 为真表示通道与信封都成功且内核回填
    * 不少于版本 1 的出参长度，此时后五项是读数，否则全 0；nt、status 与
    * backfill 是读回时的原值。 */
   int      e08_ok;
   uint32_t e08_nt;
   uint32_t e08_status;
   uint32_t e08_backfill;
   uint32_t e08_size;
   uint32_t e08_version;
   uint32_t e08_nodes;
   uint32_t e08_video_enable;
   uint32_t e08_running;

   /* 4. 实验开关 RK_D3D12_VIDEO_CAPS：on 取 d3d12_video_caps_switch_from_text
    * 的结果；known 为 0 表示取值不被认出（按关，读的时候写一行原因）。 */
   int video_caps_on;
   int video_caps_known;

   /* 5. 读到哪一步失败与原因（程序输出的字符串用英文）：fail_step 取
    * "kmt-resolve"（gdi32 导出缺失）、"find-adapter"（没有认出本 GPU）、"e08"
    * （0xE08 读不到）或空串（没有失败）；fail_why 是那一步的原因行文。开关没
    * 读到不算失败：原因就是各开关的 kind。 */
   char fail_step[24];
   char fail_why[192];
};

/* 适配器对象上的视频事实：第一次被要时读一次（经 gdi32，写在读的时候也写一行
 * 汇总），之后只读不改。adapter 是 OpenAdapter12 建出的适配器对象
 * （hAdapter.pDrvPrivate）；为空时返回 NULL。适配器对象按引用计数活到最后一台
 * 设备销毁，返回的指针在适配器存活期间有效。 */
const struct d3d12_video_facts *
d3d12_adapter_video_facts(const void *adapter);

/* 读一次视频事实：认出本 GPU 的 KMT 适配器、查节点元数据、读四个开关、读
 * 0xE08、读实验开关，写一行汇总。out 不得为空。适配器对象经
 * d3d12_adapter_video_facts 调它（只读一次），单测直接调它传入假的 gdi32。 */
void
d3d12_video_facts_read(struct d3d12_video_facts *out);

/* ---- 以下只供单测（模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md），----
 * ---- 驱动代码不使用。 ------------------------------------------------------ */

/* 假 gdi32 的四个导出：读取不用 GetProcAddress 而用这份函数表（与 D3D9 的
 * D3D9VideoKmt 同一组导出）。传 NULL 恢复读真实的 gdi32。只存指针，测试是单
 * 线程的，不加锁。 */
struct d3d12_video_facts_kmt {
   void *enum_adapters2;      /* PFND3DKMT_ENUMADAPTERS2 */
   void *query_adapter_info;  /* PFND3DKMT_QUERYADAPTERINFO */
   void *escape;              /* PFND3DKMT_ESCAPE */
   void *close_adapter;       /* PFND3DKMT_CLOSEADAPTER */
};

void
d3d12_video_facts_set_test_kmt(const struct d3d12_video_facts_kmt *fns);

/* 实验开关的注入：设了（非 NULL）之后读它的原文代替环境变量
 * RK_D3D12_VIDEO_CAPS（空串按"未设"，这台电脑恰好设了它时单测也能隔离）；
 * 传 NULL 恢复读真实环境变量。 */
void
d3d12_video_facts_set_test_video_caps_env(const char *text);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_VIDEO_FACTS_H */
