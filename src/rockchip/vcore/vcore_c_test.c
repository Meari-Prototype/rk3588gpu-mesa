/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_c_test.c --
 *    vcore_c.h 的单测：本文件是 C 文件，由 C 编译器编（clang-cl 按 .c 编成 C），
 *    证明 D3D12 的 C 前端能按 C 用这四组入口。分组与期望取同一仓库里 C++ 一侧的
 *    单测：
 *      1. profile 计划：四种情形（C1 三单元齐、C2 av1 关、C7 VDPU381 缺、C8
 *         VideoEnable = 0，见本文件的 test_profile_plan）配开发板实测的 0xE08
 *         读数，两个专利开关都开与都关；
 *         VDPU121 的六行与 rkjpegd 的六行（表尾，库未就绪，422 两行另收 YUY2）。
 *      2. GUID：报出的 6 行与 D3D11 头里同名 GUID 的 16 字节逐字节相同。
 *      3. 专利开关：值不存在、0、1、2、0xFFFFFFFF 五种读数。
 *      4. 0xE08：请求的填写与四组开发板实测读数的取回，回填太短与通道失败的两种。
 *      5. 视频处理：9 种输入格式与 6 种输出格式的支持位、一个表外格式、最大输入路数。
 *      6. 格式布局：直接在 C 里包含 VideoFormat.h，算一次 NV12 1920×1080。
 *      7. 解码器堆的块大小之和：三组尺寸（H.264 1920×1088 NV12、HEVC Main10
 *         3840×2160 P010、AV1 1920×1080 NV12）与其余报出的行，期望由测试按同一组
 *         库函数（vcodec_layout、vcodec_hevc_layout、vcodec_vp9_layout、
 *         vcodec_av1_layout、vcodec_vdpu121_layout、vcodec_layout_colmv_size 与
 *         VideoFormat.h 的布局）逐块求和得出，与函数结果相同；各行的拒绝面与每
 *         表面号块数的上限。
 *      8. RGA3 与 IEP2：单元 7 的节点（引擎类型"视频处理"）与 VideoVpHw 开关的配合
 *         （vcore_c_rga3_available），以及单元 6 不落节点。
 *      9. 视频处理的能力与去隔行判定：get_caps_for 的两项速率转换、rate_caps_at
 *         的逐项取值与越界、deint_plan 的 IEP2 计划与退回 bob、iep2_available 的
 *         三项前提（与 C++ 一侧的结果相同）。
 *
 *    真实输入：0xE08 用开发板实测的读数（版本 1 两组：
 *    nodes1/VideoEnable0/Running0 与 nodes2/VideoEnable1/Running1；版本 2 两组：
 *    视频关 nodes1、视频开 nodes3），节点表按开发板内核的节点表取四种布局，
 *    取值与 VideoCaps_test.cpp 的 STATE_* 与 MAP_* 相同。
 *
 *    构建：src/rockchip/vcore/meson.build 的 rkvcore_c（仅 x64 host）。
 * 文档：VID-D11V-CORE
 */
#define INITGUID /* d3d11.h 的同名 GUID 取成数据，直接比 16 字节 */
#include <windows.h>
#include <d3d11.h>

#include "vcore_c.h"
#include "VideoFormat.h"
#include "VideoFormatLayout.h"
/* 寄存器库的公开头（C 头）：解码器堆的期望按同一组库函数逐块求和。 */
#include "vcodec_layout.h"
#include "vcodec_hevc.h"
#include "vcodec_vp9.h"
#include "vcodec_av1.h"
#include "vcodec_vdpu121.h"
/* 0xE08 的信封（rkgpu_esc_hdr）与出参（rkgpu_video_state）：开发板实测的读数按
 * 这块缓冲交给外壳，与 D3D11、D3D9 一侧同一份契约头。 */
#include "rk3588gpu_wddm.h"

#include <stdio.h>
#include <string.h>

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* ---- 1. profile 计划 ---- */

/* 开发板实测的版本 2 读数（104 字节）：视频关掉时 nodes1/VideoEnable0/Running0，
 * 打开 AV1 后 nodes3/VideoEnable1/Running1；与 VideoCaps_test.cpp 的 STATE_V2_OFF
 * 与 STATE_V2_AV1 相同。 */
static void
state_v2_off(struct VcoreCVideoState *st)
{
   memset(st, 0, sizeof *st);
   st->ok = 1;
   st->backfill = 104;
   st->size = 104;
   st->version = 2;
   st->nodes = 1;
   st->video_enable = 0;
   st->running = 0;
}

static void
state_v2_on(struct VcoreCVideoState *st)
{
   memset(st, 0, sizeof *st);
   st->ok = 1;
   st->backfill = 104;
   st->size = 104;
   st->version = 2;
   st->nodes = 3;
   st->video_enable = 1;
   st->running = 1;
}

/* 按开发板内核的节点表加节点（名字、引擎类型照内核报出的节点）：各单元起来了才
 * 有节点，节点序从 1 起连续编号。 */
static void
map_add(struct VcoreCNodeMap *m, const char *name, uint32_t engine_type, uint32_t ordinal)
{
   CHECK(vcore_c_node_map_add(m, name, engine_type, ordinal) == VCORE_C_NODE_ADD_TAKEN);
}

/* 报出的行数（plan 里 reported 为真的行按次序数）。 */
static uint32_t
count_reported(const struct VcoreCProfilePlan *p)
{
   uint32_t n = 0;

   for (uint32_t i = 0; i < (uint32_t)VCORE_C_CODEC_COUNT; ++i)
      if (p->rows[i].reported)
         ++n;
   return n;
}

/* 第 i 个报出的行是哪个编码格式（没报的跳过）。 */
static uint32_t
reported_at(const struct VcoreCProfilePlan *p, uint32_t index)
{
   uint32_t n = 0;

   for (uint32_t i = 0; i < (uint32_t)VCORE_C_CODEC_COUNT; ++i) {
      if (!p->rows[i].reported)
         continue;
      if (n == index)
         return i;
      ++n;
   }
   return (uint32_t)VCORE_C_CODEC_COUNT;
}

static void
test_profile_plan(void)
{
   struct VcoreCNodeMap c1, c2, c7;
   struct VcoreCVideoState on, off;
   struct VcoreCProfilePlan p;

   /* C1 vdec0+av1+enc（开发板缺省）：VDPU381 在节点 1、VDPU981 在节点 2、
    * VEPU580 在节点 3。 */
   memset(&c1, 0, sizeof c1);
   map_add(&c1, "VDPU381", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 1);
   map_add(&c1, "VDPU981", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 2);
   map_add(&c1, "VEPU580", VCORE_C_ENGINE_TYPE_VIDEO_ENCODE, 3);
   CHECK(vcore_c_codec_node_ordinal(&c1, VCORE_C_CODEC_H264) == 1);
   CHECK(vcore_c_codec_node_ordinal(&c1, VCORE_C_CODEC_AV1_MAIN) == 2);
   CHECK(vcore_c_codec_node_ordinal(&c1, VCORE_C_CODEC_VP9_PROFILE0) == 1);

   /* C2 av1 off、enc on：VEPU580 前移到节点 2。 */
   memset(&c2, 0, sizeof c2);
   map_add(&c2, "VDPU381", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 1);
   map_add(&c2, "VEPU580", VCORE_C_ENGINE_TYPE_VIDEO_ENCODE, 2);
   CHECK(vcore_c_codec_node_ordinal(&c2, VCORE_C_CODEC_AV1_MAIN) == 0);
   CHECK(vcore_c_codec_node_ordinal(&c2, VCORE_C_CODEC_H264) == 1);

   /* C7 vdec0 的上电链失败、av1 与 enc 起来：VDPU381 没有节点，编码节点是 1。 */
   memset(&c7, 0, sizeof c7);
   map_add(&c7, "VDPU981", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 1);
   map_add(&c7, "VEPU580", VCORE_C_ENGINE_TYPE_VIDEO_ENCODE, 2);
   CHECK(vcore_c_codec_node_ordinal(&c7, VCORE_C_CODEC_H264) == 0);

   state_v2_on(&on);
   state_v2_off(&off);

   /* C1，两开关都开：报 6 行（H.264、HEVC Main、HEVC Main10、VP9 Profile 0、
    * Profile 2、AV1 Main），次序即 profile 表的次序。 */
   vcore_c_build_profile_plan(1, 1, 1, 1, &on, &c1, &p);
   CHECK(p.reported_count == 6);
   CHECK(count_reported(&p) == 6);
   CHECK(reported_at(&p, 0) == VCORE_C_CODEC_H264);
   CHECK(reported_at(&p, 1) == VCORE_C_CODEC_HEVC_MAIN);
   CHECK(reported_at(&p, 2) == VCORE_C_CODEC_HEVC_MAIN10);
   CHECK(reported_at(&p, 3) == VCORE_C_CODEC_VP9_PROFILE0);
   CHECK(reported_at(&p, 4) == VCORE_C_CODEC_VP9_PROFILE2);
   CHECK(reported_at(&p, 5) == VCORE_C_CODEC_AV1_MAIN);

   /* C1，两开关都关：报 3 行（VP9 两行与 AV1 Main 没有专利开关），H.264 与 HEVC 两行
    * 的原因是 switch-off。 */
   vcore_c_build_profile_plan(0, 0, 0, 0, &on, &c1, &p);
   CHECK(p.reported_count == 3);
   CHECK(reported_at(&p, 0) == VCORE_C_CODEC_VP9_PROFILE0);
   CHECK(reported_at(&p, 1) == VCORE_C_CODEC_VP9_PROFILE2);
   CHECK(reported_at(&p, 2) == VCORE_C_CODEC_AV1_MAIN);
   CHECK(p.rows[VCORE_C_CODEC_H264].status == VCORE_C_ROW_SWITCH_OFF);
   CHECK(strcmp(p.rows[VCORE_C_CODEC_H264].reason, "switch-off") == 0);
   CHECK(p.rows[VCORE_C_CODEC_HEVC_MAIN].status == VCORE_C_ROW_SWITCH_OFF);

   /* C2，两开关都开：报 5 行（没有 AV1，VDPU981 没有节点），AV1 行的原因是
    * node-unavailable。 */
   vcore_c_build_profile_plan(1, 1, 1, 1, &on, &c2, &p);
   CHECK(p.reported_count == 5);
   CHECK(reported_at(&p, 4) == VCORE_C_CODEC_VP9_PROFILE2);
   CHECK(p.rows[VCORE_C_CODEC_AV1_MAIN].reported == 0);
   CHECK(p.rows[VCORE_C_CODEC_AV1_MAIN].status == VCORE_C_ROW_NODE_UNAVAILABLE);
   CHECK(strcmp(p.rows[VCORE_C_CODEC_AV1_MAIN].reason, "node-unavailable") == 0);

   /* C7（VDPU381 没有节点）与 C8（VideoEnable = 0）：一行都不报。 */
   vcore_c_build_profile_plan(1, 1, 1, 1, &on, &c7, &p);
   CHECK(p.reported_count == 0 && count_reported(&p) == 0);
   CHECK(p.rows[VCORE_C_CODEC_H264].status == VCORE_C_ROW_NODE_UNAVAILABLE);
   vcore_c_build_profile_plan(1, 1, 1, 1, &off, &c1, &p);
   CHECK(p.reported_count == 0 && count_reported(&p) == 0);
   CHECK(p.rows[VCORE_C_CODEC_H264].status == VCORE_C_ROW_NODE_UNAVAILABLE);

   /* VDPU121 的六行：库与两个接口的接线已就绪，报出与否按本单元有没有节点——
    * 五个单元都起来时十二行都报（前六行次序不变、六行旧格式按表序在后）；只起来
    * 前三个单元时六行不报，原因是 node-unavailable。 */
   {
      struct VcoreCNodeMap all5, first3;

      memset(&all5, 0, sizeof all5);
      map_add(&all5, "VDPU381", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 1);
      map_add(&all5, "VDPU981", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 2);
      map_add(&all5, "VEPU580", VCORE_C_ENGINE_TYPE_VIDEO_ENCODE, 3);
      map_add(&all5, "VDPU121", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 4);
      map_add(&all5, "RKJPEGD", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 5);

      memset(&first3, 0, sizeof first3);
      map_add(&first3, "VDPU381", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 1);
      map_add(&first3, "VDPU981", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 2);
      map_add(&first3, "VEPU580", VCORE_C_ENGINE_TYPE_VIDEO_ENCODE, 3);

      vcore_c_build_profile_plan(1, 1, 1, 1, &on, &all5, &p);
      CHECK(p.reported_count == 18);
      for (uint32_t i = (uint32_t)VCORE_C_CODEC_MPEG2; i <= (uint32_t)VCORE_C_CODEC_VP8; ++i) {
         CHECK(p.rows[i].reported == 1);
         CHECK(p.rows[i].status == VCORE_C_ROW_REPORTED);
         CHECK(strcmp(p.rows[i].reason, "reported") == 0);
      }
      CHECK(p.rows[VCORE_C_CODEC_MPEG2].unit == (uint32_t)VCORE_C_UNIT_VDPU121);
      CHECK(p.rows[VCORE_C_CODEC_VP8].unit == (uint32_t)VCORE_C_UNIT_VDPU121);
      /* 报出的次序：前六行与起点相同，六个旧格式按表序在后，六个 JPEG 行在表尾。 */
      for (uint32_t i = 0; i < 6; ++i)
         CHECK(reported_at(&p, i) == i);
      CHECK(reported_at(&p, 6) == VCORE_C_CODEC_MPEG2);
      CHECK(reported_at(&p, 11) == VCORE_C_CODEC_VP8);

      /* rkjpegd 的六行：表尾、单元 RKJPEGD、输出格式 NV12（422 两行另收 YUY2）；
       * 库与 D3D11 的接线都已就绪，本单元有节点时随表序报出。 */
      CHECK((uint32_t)VCORE_C_CODEC_COUNT == 18);
      CHECK((uint32_t)VCORE_C_ROW_D3D9_UNSUPPORTED == 5);
      {
         static const char *const jpeg_enc[6] = {
            "MJPEG 4:2:0", "MJPEG 4:2:2", "MJPEG 4:4:4",
            "JPEG 4:2:0", "JPEG 4:2:2", "JPEG 4:4:4",
         };

         for (uint32_t i = (uint32_t)VCORE_C_CODEC_MJPEG_420;
              i < (uint32_t)VCORE_C_CODEC_COUNT; ++i) {
            const uint32_t k = i - (uint32_t)VCORE_C_CODEC_MJPEG_420;

            CHECK(p.rows[i].reported == 1);
            CHECK(p.rows[i].status == VCORE_C_ROW_REPORTED);
            CHECK(strcmp(p.rows[i].reason, "reported") == 0);
            CHECK(p.rows[i].unit == (uint32_t)VCORE_C_UNIT_RKJPEGD);
            CHECK(strcmp(p.rows[i].enc, jpeg_enc[k]) == 0);
            CHECK(p.rows[i].output_format == 103u);
            CHECK(p.rows[i].output_format_alt ==
                  ((k == 1u || k == 4u) ? 107u : 0u));
            CHECK(reported_at(&p, 12 + k) == i);
         }
      }

      /* 同一组入参的 D3D12 计划：只有 MPEG-1 一行不同（不报、d3d12-unsupported），
       * 其余 17 行逐字段相同；没有 VDPU121 的节点时两份计划相同。 */
      {
         struct VcoreCProfilePlan p12, a3, b3;

         vcore_c_build_profile_plan_d3d12(1, 1, 1, 1, &on, &all5, &p12);
         CHECK(p12.reported_count == 17);
         CHECK(count_reported(&p12) == 17);
         CHECK((uint32_t)VCORE_C_ROW_D3D12_UNSUPPORTED == 6);
         for (uint32_t i = 0; i < (uint32_t)VCORE_C_CODEC_COUNT; ++i) {
            CHECK(memcmp(p12.rows[i].guid, p.rows[i].guid, 16) == 0);
            CHECK(p12.rows[i].output_format == p.rows[i].output_format);
            CHECK(p12.rows[i].output_format_alt == p.rows[i].output_format_alt);
            if (i == (uint32_t)VCORE_C_CODEC_MPEG1) {
               CHECK(p12.rows[i].reported == 0);
               CHECK(p12.rows[i].status == VCORE_C_ROW_D3D12_UNSUPPORTED);
               CHECK(strcmp(p12.rows[i].reason, "d3d12-unsupported") == 0);
            } else {
               CHECK(p12.rows[i].reported == 1);
               CHECK(p12.rows[i].status == VCORE_C_ROW_REPORTED);
            }
         }
         memset(&a3, 0, sizeof a3);
         memset(&b3, 0, sizeof b3);
         vcore_c_build_profile_plan(1, 1, 1, 1, &on, &first3, &a3);
         vcore_c_build_profile_plan_d3d12(1, 1, 1, 1, &on, &first3, &b3);
         CHECK(b3.reported_count == a3.reported_count);
         CHECK(b3.rows[VCORE_C_CODEC_MPEG1].status == VCORE_C_ROW_NODE_UNAVAILABLE);
      }

      /* 只起来前三个单元时六行的编码名、GUID 与单元号不变（本单元没有节点，
       * 状态 node-unavailable、不报）；JPEG 六行同理。 */
      {
         struct VcoreCProfilePlan p3;
         vcore_c_build_profile_plan(1, 1, 1, 1, &on, &first3, &p3);
         CHECK(p3.reported_count == 6);
         for (uint32_t i = (uint32_t)VCORE_C_CODEC_MPEG2; i <= (uint32_t)VCORE_C_CODEC_VP8; ++i) {
            CHECK(p3.rows[i].reported == 0);
            CHECK(p3.rows[i].status == VCORE_C_ROW_NODE_UNAVAILABLE);
            CHECK(strcmp(p3.rows[i].reason, "node-unavailable") == 0);
            CHECK(strcmp(p3.rows[i].enc, p.rows[i].enc) == 0);
            CHECK(memcmp(p3.rows[i].guid, p.rows[i].guid, 16) == 0);
            CHECK(p3.rows[i].unit == p.rows[i].unit);
         }
         for (uint32_t i = (uint32_t)VCORE_C_CODEC_MJPEG_420;
              i < (uint32_t)VCORE_C_CODEC_COUNT; ++i) {
            CHECK(p3.rows[i].reported == 0);
            CHECK(p3.rows[i].status == VCORE_C_ROW_NODE_UNAVAILABLE);
            CHECK(strcmp(p3.rows[i].reason, "node-unavailable") == 0);
            CHECK(memcmp(p3.rows[i].guid, p.rows[i].guid, 16) == 0);
         }
      }
   }
}

/* ---- 2. GUID ---- */

static void
test_guids(void)
{
   struct VcoreCNodeMap c1;
   struct VcoreCVideoState on;
   struct VcoreCProfilePlan p;
   static const GUID *const want[6] = {
      &D3D11_DECODER_PROFILE_H264_VLD_NOFGT,
      &D3D11_DECODER_PROFILE_HEVC_VLD_MAIN,
      &D3D11_DECODER_PROFILE_HEVC_VLD_MAIN10,
      &D3D11_DECODER_PROFILE_VP9_VLD_PROFILE0,
      &D3D11_DECODER_PROFILE_VP9_VLD_10BIT_PROFILE2,
      &D3D11_DECODER_PROFILE_AV1_VLD_PROFILE0,
   };

   memset(&c1, 0, sizeof c1);
   map_add(&c1, "VDPU381", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 1);
   map_add(&c1, "VDPU981", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 2);
   map_add(&c1, "VEPU580", VCORE_C_ENGINE_TYPE_VIDEO_ENCODE, 3);
   state_v2_on(&on);

   vcore_c_build_profile_plan(1, 1, 1, 1, &on, &c1, &p);
   CHECK(p.reported_count == 6);

   /* C1 两开关都开时报出的 6 行，16 字节与 D3D11 头里的同名 GUID 逐字节相同
    * （D3D11 的这几种 profile GUID 与 D3D12 的同名宏同值）。 */
   for (uint32_t i = 0; i < 6; ++i) {
      const uint32_t codec = reported_at(&p, i);

      CHECK(codec < (uint32_t)VCORE_C_CODEC_COUNT);
      if (codec >= (uint32_t)VCORE_C_CODEC_COUNT)
         continue;
      CHECK(memcmp(p.rows[codec].guid, want[i], 16) == 0);
      CHECK(((const GUID *)p.rows[codec].guid)->Data1 == want[i]->Data1);
   }

   /* rkjpegd 的六行（不报也带着 GUID）：16 字节与 D3D11 头里的同名 GUID 逐字节
    * 相同，MJPEG_VLD_4444 不在表里。 */
   {
      static const GUID *const jpeg_want[6] = {
         &D3D11_DECODER_PROFILE_MJPEG_VLD_420,
         &D3D11_DECODER_PROFILE_MJPEG_VLD_422,
         &D3D11_DECODER_PROFILE_MJPEG_VLD_444,
         &D3D11_DECODER_PROFILE_JPEG_VLD_420,
         &D3D11_DECODER_PROFILE_JPEG_VLD_422,
         &D3D11_DECODER_PROFILE_JPEG_VLD_444,
      };

      for (uint32_t k = 0; k < 6; ++k) {
         const uint32_t codec = (uint32_t)VCORE_C_CODEC_MJPEG_420 + k;

         CHECK(memcmp(p.rows[codec].guid, jpeg_want[k], 16) == 0);
      }
      /* 4:4:4 的四分量 profile 不报：18 行里没有这一条 GUID。 */
      for (uint32_t i = 0; i < (uint32_t)VCORE_C_CODEC_COUNT; ++i)
         CHECK(memcmp(p.rows[i].guid,
                      &D3D11_DECODER_PROFILE_MJPEG_VLD_4444, 16) != 0);
   }

   /* 主输出格式与第二种输出格式：HEVC Main10 与 VP9 Profile 2 是 P010，
    * H.264 与 AV1 Main 收 NV12 与 P010 两种（H.264 没有 High10 的 GUID，
    * 10 位码流经同一行报 P010）。 */
   CHECK(p.rows[VCORE_C_CODEC_H264].output_format == 103u);
   CHECK(p.rows[VCORE_C_CODEC_H264].output_format_alt == 104u);
   CHECK(p.rows[VCORE_C_CODEC_HEVC_MAIN10].output_format == 104u);
   CHECK(p.rows[VCORE_C_CODEC_VP9_PROFILE2].output_format == 104u);
   CHECK(p.rows[VCORE_C_CODEC_AV1_MAIN].output_format == 103u);
   CHECK(p.rows[VCORE_C_CODEC_AV1_MAIN].output_format_alt == 104u);
   CHECK(strcmp(p.rows[VCORE_C_CODEC_H264].enc, "H.264") == 0);
   CHECK(strcmp(p.rows[VCORE_C_CODEC_AV1_MAIN].enc, "AV1 Main") == 0);
}

/* ---- 3. 专利开关 ---- */

static void
test_switches(void)
{
   /* 值名。 */
   CHECK(strcmp(vcore_c_switch_name(VCORE_C_SWITCH_H264_IDX), "VideoDecodeH264") == 0);
   CHECK(strcmp(vcore_c_switch_name(VCORE_C_SWITCH_HEVC_IDX), "VideoDecodeHevc") == 0);

   /* 只有"存在且为 1"开：值不存在、0、2、0xFFFFFFFF 都按关。 */
   CHECK(vcore_c_switch_on(1, 1u) == 1);
   CHECK(vcore_c_switch_on(0, 1u) == 0);
   CHECK(vcore_c_switch_on(1, 0u) == 0);
   CHECK(vcore_c_switch_on(1, 2u) == 0);
   CHECK(vcore_c_switch_on(1, 0xFFFFFFFFu) == 0);

   /* 与 profile 计划一致：H.264 开关读成 0xFFFFFFFF 时 H.264 行不报，原因是
    * switch-off。 */
   {
      struct VcoreCNodeMap m;
      struct VcoreCVideoState st;
      struct VcoreCProfilePlan p;

      memset(&m, 0, sizeof m);
      map_add(&m, "VDPU381", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 1);
      state_v2_off(&st);
      vcore_c_build_profile_plan(1, 0xFFFFFFFFu, 1, 0xFFFFFFFFu, &st, &m, &p);
      CHECK(p.reported_count == 0);
      CHECK(p.rows[VCORE_C_CODEC_H264].status == VCORE_C_ROW_NODE_UNAVAILABLE);
   }
}

/* ---- 4. 0xE08 ---- */

/* 把一组读数照内核的做法填进出参：Size 与 Version 原样，五项读数的前三项与后两项。 */
static void
e08_fill(uint64_t *buf, uint32_t size, uint32_t version, uint32_t nodes,
         uint32_t video_enable, uint32_t running, uint32_t backfill)
{
   rkgpu_esc_hdr *h = (rkgpu_esc_hdr *)buf;
   rkgpu_video_state *vs = (rkgpu_video_state *)((uint8_t *)buf + RKGPU_ESC_ARGS_OFFSET);

   vs->Size = size;
   vs->Version = version;
   vs->Nodes = nodes;
   vs->VideoEnable = video_enable;
   vs->Running = running;
   h->args_size = backfill;
   h->status = 0;
}

static void
test_e08(void)
{
   uint64_t buf[VCORE_C_E08_BUF_WORDS];
   struct VcoreCVideoState st;

   /* 请求的填写：信封头公开级、只读、入参 0 字节，出参从偏移 32 起。 */
   memset(buf, 0xA5, sizeof buf);
   vcore_c_e08_request(buf);
   {
      const rkgpu_esc_hdr *h = (const rkgpu_esc_hdr *)buf;

      CHECK(h->magic == RKGPU_ESC_MAGIC);
      CHECK(h->abi == RKGPU_WDDM_ABI_VERSION);
      CHECK(h->code == RKGPU_ESC_VIDEO_STATE);
      CHECK(h->args_size == 0u);
      CHECK(h->status == 0);
      CHECK(h->user_tag == 0u);
      CHECK(h->total_size == (uint32_t)sizeof buf);
      CHECK(h->total_size == (uint32_t)VCORE_C_E08_BUF_BYTES);
   }

   /* 版本 1 的两组开发板实测读数：通道与信封成功、回填 64。 */
   e08_fill(buf, 64, 1, 1, 0, 0, 64);
   vcore_c_e08_reply(buf, 0u, &st);
   CHECK(st.ok == 1);
   CHECK(st.size == 64u && st.version == 1u && st.nodes == 1u);
   CHECK(st.video_enable == 0u && st.running == 0u);
   CHECK(st.backfill == 64u && st.nt == 0u && st.status == 0u);

   e08_fill(buf, 64, 1, 2, 1, 1, 64);
   vcore_c_e08_reply(buf, 0u, &st);
   CHECK(st.ok == 1);
   CHECK(st.size == 64u && st.version == 1u && st.nodes == 2u);
   CHECK(st.video_enable == 1u && st.running == 1u);

   /* 版本 2 的两组：视频关（nodes1、VideoEnable0、Running0）与视频开（nodes3、
    * VideoEnable1、Running1），回填 104。 */
   e08_fill(buf, 104, 2, 1, 0, 0, 104);
   vcore_c_e08_reply(buf, 0u, &st);
   CHECK(st.ok == 1);
   CHECK(st.size == 104u && st.version == 2u && st.nodes == 1u);
   CHECK(st.video_enable == 0u && st.running == 0u);

   e08_fill(buf, 104, 2, 3, 1, 1, 104);
   vcore_c_e08_reply(buf, 0u, &st);
   CHECK(st.ok == 1);
   CHECK(st.size == 104u && st.version == 2u && st.nodes == 3u);
   CHECK(st.video_enable == 1u && st.running == 1u);

   /* 契约头当前版本的整份出参放得进请求缓冲：内核按缓冲容量回当前版本
    * （RKGPU_VIDEO_STATE_VERSION，sizeof(rkgpu_video_state) 字节）时写回不越过缓冲。
    * 开发板实测的版本 7 读数（Size 1048、Version 7、Nodes 5，视频开）与版本 8 读数
    * （Size 1240、Version 8、Nodes 2，视频开）是容量只够这两版的调用方收到的档，
    * 也是驱动早于版本 10 时本缓冲收到的档，同样照收。 */
   CHECK(sizeof buf >= RKGPU_ESC_ARGS_OFFSET + sizeof(rkgpu_video_state));
   e08_fill(buf, (uint32_t)sizeof(rkgpu_video_state), RKGPU_VIDEO_STATE_VERSION, 5, 1, 1,
            (uint32_t)sizeof(rkgpu_video_state));
   vcore_c_e08_reply(buf, 0u, &st);
   CHECK(st.ok == 1);
   CHECK(st.size == (uint32_t)sizeof(rkgpu_video_state) &&
         st.version == RKGPU_VIDEO_STATE_VERSION && st.nodes == 5u);
   CHECK(st.backfill == (uint32_t)sizeof(rkgpu_video_state));

   e08_fill(buf, RKGPU_VIDEO_STATE_SIZE_V7, RKGPU_VIDEO_STATE_VERSION_7, 5, 1, 1,
            RKGPU_VIDEO_STATE_SIZE_V7);
   vcore_c_e08_reply(buf, 0u, &st);
   CHECK(st.ok == 1);
   CHECK(st.size == 1048u && st.version == 7u && st.nodes == 5u);
   CHECK(st.video_enable == 1u && st.running == 1u);

   e08_fill(buf, RKGPU_VIDEO_STATE_SIZE_V8, RKGPU_VIDEO_STATE_VERSION_8, 2, 1, 1,
            RKGPU_VIDEO_STATE_SIZE_V8);
   vcore_c_e08_reply(buf, 0u, &st);
   CHECK(st.ok == 1);
   CHECK(st.size == 1240u && st.version == 8u && st.nodes == 2u);
   CHECK(st.video_enable == 1u && st.running == 1u);
   CHECK(st.backfill == 1240u);

   /* 内核早于版本 10 时的回退：驱动回版本 9 的 1352 字节（RGA3 两段与节点段的版本），
    * 读数只取前五项，照样能读。 */
   e08_fill(buf, RKGPU_VIDEO_STATE_SIZE_V9, RKGPU_VIDEO_STATE_VERSION_9, 3, 1, 0,
            RKGPU_VIDEO_STATE_SIZE_V9);
   vcore_c_e08_reply(buf, 0u, &st);
   CHECK(st.ok == 1);
   CHECK(st.size == 1352u && st.version == 9u && st.nodes == 3u);
   CHECK(st.video_enable == 1u && st.running == 0u);
   CHECK(st.backfill == 1352u);

   /* 当前版本的长度与版本号：缓冲字节数等于信封头加版本 10 的出参。 */
   CHECK(RKGPU_VIDEO_STATE_VERSION == 10u);
   CHECK(sizeof(rkgpu_video_state) == RKGPU_VIDEO_STATE_SIZE_V10);
   CHECK((uint32_t)VCORE_C_E08_BUF_BYTES == RKGPU_ESC_ARGS_OFFSET + RKGPU_VIDEO_STATE_SIZE_V10);

   /* 回填太短（60 字节，不足版本 1 的 64）：不认这份读数，五项全 0。 */
   e08_fill(buf, 64, 1, 2, 1, 1, 60);
   vcore_c_e08_reply(buf, 0u, &st);
   CHECK(st.ok == 0);
   CHECK(st.size == 0u && st.version == 0u && st.nodes == 0u);
   CHECK(st.video_enable == 0u && st.running == 0u);
   CHECK(st.backfill == 60u);

   /* 通道失败（nt 非 0）：同上，nt 原样带出。 */
   e08_fill(buf, 104, 2, 3, 1, 1, 104);
   vcore_c_e08_reply(buf, 0x80004005u, &st);
   CHECK(st.ok == 0);
   CHECK(st.nt == 0x80004005u);
   CHECK(st.size == 0u && st.version == 0u && st.nodes == 0u);
   CHECK(st.video_enable == 0u && st.running == 0u);

   /* 信封 status 非 0：同样不认。 */
   e08_fill(buf, 104, 2, 3, 1, 1, 104);
   ((rkgpu_esc_hdr *)buf)->status = 0x80000005;
   vcore_c_e08_reply(buf, 0u, &st);
   CHECK(st.ok == 0);
   CHECK(st.status == 0x80000005u);
   CHECK(st.nodes == 0u);

   /* 汇总行：读数与两个列表都由外壳拼，0xE08 读不到时写 read-failed 与两个原值。
    * 没报出的一侧按 18 行取容量：每行都写最长的原因短词时 629 字符，1,024 字节放
    * 得下（与 D3D11、D3D9 两处的汇总行同一口径）。 */
   {
      char reported[256], not_reported[1024], line[1600];
      struct VcoreCNodeMap m;
      struct VcoreCProfilePlan p;
      struct VcoreCCapsSummary sum;

      memset(&m, 0, sizeof m);
      map_add(&m, "VDPU381", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 1);
      map_add(&m, "VDPU981", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 2);
      map_add(&m, "VEPU580", VCORE_C_ENGINE_TYPE_VIDEO_ENCODE, 3);
      e08_fill(buf, 104, 2, 3, 1, 1, 104);
      vcore_c_e08_reply(buf, 0u, &st);
      vcore_c_build_profile_plan(1, 1, 1, 1, &st, &m, &p);
      vcore_c_caps_lists(&p, reported, sizeof reported, not_reported,
                        sizeof not_reported);
      CHECK(strcmp(reported, "H.264;HEVC Main;HEVC Main10;VP9 Profile 0;"
                             "VP9 Profile 2;AV1 Main") == 0);
      CHECK(strcmp(not_reported, "MPEG-2:node-unavailable;MPEG-1:node-unavailable;"
                                 "MPEG-2 and 1:node-unavailable;"
                                 "MPEG-4 Part 2 Simple:node-unavailable;"
                                 "MPEG-4 Part 2 Advanced Simple:node-unavailable;VP8:node-unavailable;"
                                 "MJPEG 4:2:0:node-unavailable;MJPEG 4:2:2:node-unavailable;"
                                 "MJPEG 4:4:4:node-unavailable;JPEG 4:2:0:node-unavailable;"
                                 "JPEG 4:2:2:node-unavailable;JPEG 4:4:4:node-unavailable") == 0);

      memset(&sum, 0, sizeof sum);
      sum.h264_switch = vcore_c_switch_name(VCORE_C_SWITCH_H264_IDX);
      sum.h264_value = 1u;
      sum.hevc_switch = vcore_c_switch_name(VCORE_C_SWITCH_HEVC_IDX);
      sum.hevc_value = 1u;
      sum.e08_ok = st.ok;
      sum.size = st.size;
      sum.version = st.version;
      sum.nodes = st.nodes;
      sum.video_enable = st.video_enable;
      sum.running = st.running;
      sum.node_map = "node-map VDPU381=1 VDPU981=2 VEPU580=3 VDPU121=0 RKJPEGD=0 "
                     "queried=3 stop-nt=0x00000000";
      sum.reported = reported;
      sum.not_reported = not_reported;
      {
         static const char prefix[] =
            "video: caps summary h264-switch=VideoDecodeH264(1) "
            "hevc-switch=VideoDecodeHevc(1) e08=read size=104 ver=2 "
            "nodes=3 video-enable=1 running=1 ";
         CHECK(vcore_c_caps_summary_line(&sum, line, sizeof line) > 0);
         CHECK(strncmp(line, prefix, sizeof prefix - 1) == 0);
      }

      sum.e08_ok = 0;
      sum.e08_nt = 0x80004005u;
      sum.e08_status = 0x80000005u;
      CHECK(vcore_c_caps_summary_line(&sum, line, sizeof line) > 0);
      CHECK(strstr(line, "e08=read-failed e08-nt=0x80004005 "
                         "e08-status=0x80000005") != NULL);
   }
}

/* ---- 5. 视频处理 ---- */

static void
test_video_processor(void)
{
   /* 9 种输入格式与 6 种输出格式的支持位（与 VideoProcessorState_test.cpp 的格式表
    * 同一取值；0x1 输入、0x2 输出）。 */
   static const struct {
      uint32_t    dxgi;
      const char *name;
      uint32_t    support;
   } rows[] = {
      { 103u, "NV12", 3u },            /* DxgiNv12 */
      { 104u, "P010", 1u },            /* DxgiP010 */
      { 107u, "YUY2", 1u },            /* DxgiYuy2 */
      { 100u, "AYUV", 1u },            /* DxgiAyuv */
      { 87u, "B8G8R8A8_UNORM", 3u },   /* DxgiB8G8R8A8Unorm */
      { 88u, "B8G8R8X8_UNORM", 3u },   /* DxgiB8G8R8X8Unorm */
      { 28u, "R8G8B8A8_UNORM", 3u },   /* DxgiR8G8B8A8Unorm */
      { 24u, "R10G10B10A2_UNORM", 3u },/* DxgiR10G10B10A2Unorm */
      { 10u, "R16G16B16A16_FLOAT", 3u }, /* DxgiR16G16B16A16Float */
   };
   const uint32_t kFormatInput = 0x1u, kFormatOutput = 0x2u;

   for (uint32_t i = 0; i < sizeof rows / sizeof rows[0]; ++i) {
      struct VcoreCFormatInfo info;

      memset(&info, 0, sizeof info);
      CHECK(vcore_c_vp_find_format(rows[i].dxgi, &info) == 1);
      CHECK(info.dxgi == rows[i].dxgi);
      CHECK(strcmp(info.name, rows[i].name) == 0);
      CHECK(info.support == rows[i].support);
      CHECK(vcore_c_vp_format_support_bits(rows[i].dxgi) == rows[i].support);
      if (i >= 4) {
         /* 五种 RGB 都是不压缩的输入兼输出，范围类别按定点或浮点。 */
         CHECK(info.packed == 1);
         CHECK(info.is_yuv == 0);
         CHECK((info.support & kFormatOutput) != 0);
      }
      if (i == 0 || i == 1) {
         CHECK(info.is_yuv == 1 && info.packed == 0);
         CHECK(strcmp(info.byte_order, "") == 0);
      }
   }

   /* 输出 6 种：NV12 与五种 RGB；P010、YUY2、AYUV 只作输入。 */
   CHECK((vcore_c_vp_format_support_bits(103u) & kFormatOutput) != 0);
   CHECK(vcore_c_vp_format_support_bits(104u) == kFormatInput);
   CHECK(vcore_c_vp_format_support_bits(107u) == kFormatInput);
   CHECK(vcore_c_vp_format_support_bits(100u) == kFormatInput);

   /* 表外格式一个（0 与 29 都不在表里）：查不到，支持位 0。 */
   {
      struct VcoreCFormatInfo info;

      memset(&info, 0, sizeof info);
      CHECK(vcore_c_vp_find_format(0u, &info) == 0);
      CHECK(vcore_c_vp_format_support_bits(0u) == 0u);
      CHECK(vcore_c_vp_find_format(29u, &info) == 0);
      CHECK(vcore_c_vp_format_support_bits(29u) == 0u);
   }

   /* 能力：最大输入路数 8（与 VideoProcessorState_test.cpp 的 GetCaps 相同）。 */
   {
      struct VcoreCVpCaps caps;

      memset(&caps, 0, sizeof caps);
      vcore_c_vp_get_caps(&caps);
      CHECK(caps.max_input_streams == 8u);
      CHECK(caps.max_stream_states == 8u);
      CHECK(caps.device_caps == 0x1Cu);
      CHECK(caps.feature_caps == 0x2C1u);
      CHECK(caps.filter_caps == 0xFu);
      CHECK(caps.rate_conversion_caps_count == 1u);
   }

   /* 亮度滤镜的范围（-100～100、缺省 0、乘数 0.01）；降噪不报。 */
   {
      struct VcoreCFilterRange r;

      memset(&r, 0, sizeof r);
      vcore_c_vp_get_filter_range(0u /* kFilterIndexBrightness */, &r);
      CHECK(r.supported == 1);
      CHECK(r.minimum == -100 && r.maximum == 100 && r.def == 0);
      CHECK(r.multiplier > 0.0099f && r.multiplier < 0.0101f);
      vcore_c_vp_get_filter_range(4u /* kFilterIndexNoiseReduction */, &r);
      CHECK(r.supported == 0);
      CHECK(r.minimum == 0 && r.maximum == 0 && r.def == 0 && r.multiplier == 0.0f);
   }

   /* 颜色空间：0 是 RGB 全范围 G22 P709。 */
   {
      struct VcoreCColorSpace cs;

      memset(&cs, 0, sizeof cs);
      vcore_c_vp_map_dxgi_color_space(0u, &cs);
      CHECK(cs.valid == 1 && cs.is_yuv == 0);
      CHECK(cs.range == 2u /* kVlRangeFull */);
      CHECK(cs.reason == 0u /* kColorSpaceOk */);
   }

   /* 转换核对：NV12 的 YCbCr 色彩空间画到 BGRA 的 RGB 全范围，支持；同一侧格式与
    * 色彩空间类型不符时不支持。 */
   CHECK(vcore_c_vp_check_conversion(103u, 8u, 87u, 0u) == 1);
   CHECK(vcore_c_vp_check_conversion(103u, 12u, 87u, 12u) == 0);
}

/* ---- 6. 格式布局 ---- */

static void
test_format_layout(void)
{
   /* VideoFormat.h 在 C 里直接包含：NV12 1920×1080、带 BIND_DECODER、一层。期望与
    * VideoFormat_test.cpp 的 test_nv12_decoder_1920x1080 相同。 */
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_NV12);
   struct VfmtLayout l;

   CHECK(info != NULL);
   if (!info)
      return;
   vfmtComputeLayout(info, 1920, 1080, 1, 1, &l);

   CHECK(l.row_pitch == 2048u);                        /* align(1920, 256) */
   CHECK(l.aligned_height == 1088u);                   /* align(1080, 64) */
   CHECK(l.plane_offset[1] == 2048ull * 1088ull);      /* 亮度 2228224 */
   CHECK(l.slice_size == 3342336ull);                  /* 亮度 + 色度，已按 4096 对齐 */
   CHECK(l.total_size == 3342336ull);
}

/* ---- 7. 解码器堆的块大小之和 ---- */

/* 码流块的长度：与 VideoCaps.h 的 BitstreamBufferSize 同一算式（那份头是 C++，
 * 本文件按 C 编不能包含；两处不一致时下面的期望与函数结果对不上）。 */
static uint32_t
heap_test_bitstream_bytes(uint32_t width, uint32_t height)
{
   const uint64_t aligned_height = ((uint64_t)height + 15u) / 16u * 16u;
   const uint64_t native = ((uint64_t)width * aligned_height * 152u + 99u) / 100u;
   const uint64_t floor2mib = 2ull * 1024ull * 1024ull;
   const uint64_t base = native > floor2mib ? native : floor2mib;

   return (uint32_t)(((base + 65535u) / 65536u) * 65536u);
}

/* 10 位输出的紧凑参考面：与实现同一取值（VideoFormat.h 的 P010 解码布局，整块
 * 按 4096 对齐）。 */
static uint64_t
heap_test_compact_ref(uint32_t width, uint32_t height)
{
   struct VfmtLayout s;

   vfmtComputeLayout(vfmtGetInfo(DXGIF_P010), width, height, 1, 1, &s);
   return vfmtAlignUp(s.compact_pitch * s.aligned_height +
                         s.compact_pitch * (s.aligned_height / 2u),
                      4096);
}

/* H.264：行缓冲、四个作业槽（码流与私有表）、每表面号的 colmv（帧、场两种布局
 * 取大，按 4096 对齐）。 */
static uint64_t
heap_test_expect_h264(uint32_t w, uint32_t h, uint32_t dpb)
{
   VCODEC_LAYOUT L;
   VCODEC_LAYOUT_ERROR e;
   const uint32_t sl = heap_test_bitstream_bytes(w, h);
   const uint64_t field_colmv = vcodec_layout_colmv_size(w, h, 16u, 0u);
   uint64_t per, total;

   CHECK(vcodec_layout(w, h, (w + 15u) & ~15u, 1u, sl, &L, &e) ==
         VCODEC_LAYOUT_OK);
   per = L.ColmvSize > field_colmv ? L.ColmvSize : field_colmv;
   total = L.RcbSize + (L.StreamSize + (uint64_t)L.Priv.Size) * 4u;
   total += (uint64_t)dpb * vfmtAlignUp(per, 4096);
   return total;
}

/* HEVC：块大小按 ComputeBlockSizes 的同一做法（宽高按 64 取整，colmv 取 CTB 16、
 * 32、64 三种布局中最大的一份，其余三块取布局的值）；Main10 另加每表面号的紧凑
 * 参考面。 */
static uint64_t
heap_test_expect_hevc(uint32_t w, uint32_t h, uint32_t depth, uint32_t dpb,
                      int compact)
{
   const uint32_t aw = (w + 63u) & ~63u;
   const uint32_t ah = (h + 63u) & ~63u;
   const uint32_t byte_width =
      depth == 10u ? (uint32_t)(((uint64_t)aw * 10u + 7u) / 8u) : aw;
   const uint32_t stride = (byte_width + 63u) & ~63u;
   const uint32_t sl = heap_test_bitstream_bytes(w, h);
   static const uint32_t ctbs[3] = { 16u, 32u, 64u };
   uint64_t colmv = 0, rcb = 0, stream = 0, priv = 0, total;
   uint32_t k;

   for (k = 0; k < 3u; ++k) {
      VCODEC_HEVC_LAYOUT L;
      VCODEC_LAYOUT_ERROR e;

      CHECK(vcodec_hevc_layout(aw, ah, depth, ctbs[k], stride, ah, sl, &L,
                               &e) == VCODEC_HEVC_LAYOUT_OK);
      if (L.ColmvSize > colmv)
         colmv = L.ColmvSize;
      rcb = L.RcbSize;
      stream = L.StreamSize;
      priv = L.Priv.Size;
   }
   total = rcb + (stream + priv) * 4u +
           (uint64_t)dpb * vfmtAlignUp(colmv, 4096);
   if (compact)
      total += (uint64_t)dpb * heap_test_compact_ref(w, h);
   return total;
}

/* VP9：行距与对齐高取解码纹理的布局（10 位取 P010 紧凑区的行距）；四个作业槽只
 * 有码流块，另建上下文块、段图块与每作业槽一份的每帧块；Profile 2 另加紧凑参考
 * 面。 */
static uint64_t
heap_test_expect_vp9(uint32_t w, uint32_t h, uint32_t depth, uint32_t dpb,
                     int compact)
{
   const int ten = depth == 10u;
   struct VfmtLayout s;
   VCODEC_VP9_LAYOUT L;
   VCODEC_LAYOUT_ERROR e;
   const uint32_t sl = heap_test_bitstream_bytes(w, h);
   uint64_t total;

   vfmtComputeLayout(vfmtGetInfo(ten ? DXGIF_P010 : DXGIF_NV12), w, h, 1, 1,
                     &s);
   CHECK(vcodec_vp9_layout(w, h, depth,
                           (uint32_t)(ten ? s.compact_pitch : s.row_pitch),
                           s.aligned_height, sl, &L, &e) ==
         VCODEC_VP9_LAYOUT_OK);
   total = L.RcbSize + L.StreamSize * 4u +
           (uint64_t)dpb * vfmtAlignUp(L.ColmvSize, 4096);
   total += L.CtxSize + L.SegMapSize + L.PerFrameSize * 4u;
   if (compact)
      total += (uint64_t)dpb * heap_test_compact_ref(w, h);
   return total;
}

/* AV1：四个作业槽各一块码流块（码流长度取 BitstreamBufferSize 同式），解码器级
 * 块与每作业块，每纹理号的内部参考面与一份 CDF 副本。 */
static uint64_t
heap_test_expect_av1(uint32_t w, uint32_t h, uint32_t dxgi, uint32_t dpb)
{
   const uint32_t depth = dxgi == DXGIF_P010 ? 10u : 8u;
   const uint32_t cols_min = (w + 63u) / 64u;
   const uint32_t cols = cols_min == 0u ? 1u
                        : (cols_min > 64u ? 64u : cols_min);
   struct VfmtLayout s;
   VCODEC_AV1_LAYOUT L;
   VCODEC_LAYOUT_ERROR e;
   const uint32_t sl = heap_test_bitstream_bytes(w, h);

   vfmtComputeLayout(vfmtGetInfo(dxgi), w, h, 1, 1, &s);
   CHECK(vcodec_av1_layout(w, h, depth, cols,
                           dxgi == DXGIF_P010 ? VCODEC_AV1_PP_FORMAT_P010
                                              : VCODEC_AV1_PP_FORMAT_NV12,
                           (uint32_t)s.row_pitch, s.aligned_height, sl, &L,
                           &e) == VCODEC_AV1_LAYOUT_OK);
   return (uint64_t)sl * 4u + L.Dec.Size + L.Job.Size +
          (uint64_t)dpb * (L.Ref.Size + (uint64_t)VCODEC_AV1_CDF_COPY_SIZE);
}

/* 旧格式：辅助块 × 4 + 码流块 × 4 + 解码器级块 + 128 × FrameSize（上界；原生缓冲
 * 按 DXVA 表面号懒建，不按 DPB）。分段图只有 VP8 用、直接模式缓冲只有 MPEG-4 的
 * 两个 profile 用；辅助块一档 4,096 字节（VideoLegacyState.h 的 LEGACY_AUX_SIZE，
 * 那份头是 C++，本文件按 C 编不能包含）。 */
static uint64_t
heap_test_expect_legacy(uint32_t codec, uint32_t w, uint32_t h)
{
   VCODEC_VDPU121_LAYOUT L;
   const uint32_t sl = heap_test_bitstream_bytes(w, h);
   uint64_t total;

   CHECK(vcodec_vdpu121_layout(w, h, &L) == VCODEC_VDPU121_OK);
   total = ((uint64_t)sl + 4096u) * 4u;
   if (codec == VCORE_C_CODEC_VP8)
      total += L.SegmapSize;
   if (codec == VCORE_C_CODEC_MPEG4_SP || codec == VCORE_C_CODEC_MPEG4_ASP)
      total += L.DirectMvSize;
   return total + (uint64_t)VCODEC_VDPU121_MAX_SURFACES * L.FrameSize;
}

static void
test_decoder_heap_bytes(void)
{
   uint64_t got = 0;

   /* 单测 8 的三组输入（H.264 1920×1088 NV12、DPB 17；HEVC Main10 3840×2160
    * P010、DPB 17；AV1 1920×1080 NV12、DPB 10）：期望由同一组库函数逐块求和，
    * 与函数结果相同。 */
   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_H264, 1920u, 1088u, DXGIF_NV12,
                                17u, &got) == 0);
   CHECK(got == heap_test_expect_h264(1920u, 1088u, 17u));

   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_HEVC_MAIN10, 3840u, 2160u,
                                DXGIF_P010, 17u, &got) == 0);
   CHECK(got == heap_test_expect_hevc(3840u, 2160u, 10u, 17u, 1));

   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_AV1_MAIN, 1920u, 1080u,
                                DXGIF_NV12, 10u, &got) == 0);
   CHECK(got == heap_test_expect_av1(1920u, 1080u, DXGIF_NV12, 10u));

   /* 其余报出的行：HEVC Main（无紧凑参考面）、VP9 两个 profile（Profile 2 有）、
    * AV1 的 P010 输出（后处理器直接写 P010，没有紧凑参考面）。 */
   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_HEVC_MAIN, 1920u, 1080u,
                                DXGIF_NV12, 8u, &got) == 0);
   CHECK(got == heap_test_expect_hevc(1920u, 1080u, 8u, 8u, 0));

   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_VP9_PROFILE0, 1920u, 1080u,
                                DXGIF_NV12, 8u, &got) == 0);
   CHECK(got == heap_test_expect_vp9(1920u, 1080u, 8u, 8u, 0));

   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_VP9_PROFILE2, 2560u, 1440u,
                                DXGIF_P010, 8u, &got) == 0);
   CHECK(got == heap_test_expect_vp9(2560u, 1440u, 10u, 8u, 1));

   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_AV1_MAIN, 1920u, 1080u,
                                DXGIF_P010, 10u, &got) == 0);
   CHECK(got == heap_test_expect_av1(1920u, 1080u, DXGIF_P010, 10u));

   /* MaxDecodePictureBufferCount 按 DXVA 表面号的空间（128）取上限：超出与 0 都
    * 是同一份每表面号的块数口径。 */
   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_H264, 1920u, 1088u, DXGIF_NV12,
                                200u, &got) == 0);
   CHECK(got == heap_test_expect_h264(1920u, 1088u, 128u));
   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_HEVC_MAIN10, 3840u, 2160u,
                                DXGIF_P010, 0u, &got) == 0);
   CHECK(got == heap_test_expect_hevc(3840u, 2160u, 10u, 0u, 1));

   /* 应答面（旧格式）：辅助块 × 4 + 码流块 × 4 + 解码器级块 + 128 × FrameSize
    * （上界），与 vcore_decode_legacy_test.cpp 的堆大小用例同口径。 */
   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_MPEG2, 1920u, 1080u, DXGIF_NV12,
                                8u, &got) == 0);
   CHECK(got == heap_test_expect_legacy(VCORE_C_CODEC_MPEG2, 1920u, 1080u));
   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_MPEG1, 1920u, 1080u, DXGIF_NV12,
                                8u, &got) == 0);
   CHECK(got == heap_test_expect_legacy(VCORE_C_CODEC_MPEG1, 1920u, 1080u));
   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_MPEG2AND1, 1920u, 1080u, DXGIF_NV12,
                                8u, &got) == 0);
   CHECK(got == heap_test_expect_legacy(VCORE_C_CODEC_MPEG2AND1, 1920u, 1080u));
   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_MPEG4_SP, 1920u, 1080u, DXGIF_NV12,
                                8u, &got) == 0);
   CHECK(got == heap_test_expect_legacy(VCORE_C_CODEC_MPEG4_SP, 1920u, 1080u));
   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_MPEG4_ASP, 1920u, 1080u, DXGIF_NV12,
                                8u, &got) == 0);
   CHECK(got == heap_test_expect_legacy(VCORE_C_CODEC_MPEG4_ASP, 1920u, 1080u));
   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_VP8, 1920u, 1080u, DXGIF_NV12,
                                8u, &got) == 0);
   CHECK(got == heap_test_expect_legacy(VCORE_C_CODEC_VP8, 1920u, 1080u));

   /* 拒绝面：输出格式不是 AV1 收的两种。 */
   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_AV1_MAIN, 1920u, 1080u, DXGIF_YUY2,
                                8u, &got) != 0);
   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_H264, 1920u, 1080u, 9999u, 8u,
                                &got) == 0);
   /* H.264 的块与输出格式无关（布局与紧凑参考面都不看它），正常答和。 */
   CHECK(got == heap_test_expect_h264(1920u, 1080u, 8u));
}

/* ---- 8. RGA3：单元 7 的节点与视频处理开关 ---- */

/* 单元号：VEPU121 是 6、RGA3 是 7、IEP2 是 8，按单元的数组因此 8 项。RGA3 的节点只在
 * 引擎类型"视频处理"（4）时收；VideoVpHw 的读数只有"读到 DWORD 且值为 0"时不允许
 * 交 RGA3（VideoCaps.h 的 VpHwAllowed）。开关读数的 kind 取 VideoCaps.h 的
 * SWITCH_KIND_*：0 on、1 off-value、2 missing、3 wrong-type。 */
static void
test_rga3(void)
{
   struct VcoreCNodeMap m;

   CHECK((uint32_t)VCORE_C_UNIT_COUNT == 8u);
   CHECK((uint32_t)VCORE_C_UNIT_VEPU121 == 6u);
   CHECK((uint32_t)VCORE_C_UNIT_RGA3 == 7u);
   CHECK((uint32_t)VCORE_C_UNIT_IEP2 == 8u);
   CHECK((uint32_t)VCORE_C_ENGINE_TYPE_VIDEO_PROCESSING == 4u);

   /* 节点映射 1 2 3 0 0 0 3：RGA3 在节点序 3，单元 6 没有节点。 */
   memset(&m, 0, sizeof m);
   map_add(&m, "VDPU381", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 1);
   map_add(&m, "VDPU981", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 2);
   map_add(&m, "VEPU580", VCORE_C_ENGINE_TYPE_VIDEO_ENCODE, 3);
   CHECK(vcore_c_node_map_add(&m, "RGA3",
                              VCORE_C_ENGINE_TYPE_VIDEO_PROCESSING, 3) ==
         VCORE_C_NODE_ADD_TAKEN);
   {
      struct VcoreCNodeMap none;

      memset(&none, 0, sizeof none);
      CHECK(vcore_c_node_map_add(&none, "RGA3", VCORE_C_ENGINE_TYPE_OTHER, 3) ==
            VCORE_C_NODE_ADD_TYPE_MISMATCH);
      CHECK(vcore_c_node_map_add(&none, "RGA3",
                                 VCORE_C_ENGINE_TYPE_VIDEO_ENCODE, 3) ==
            VCORE_C_NODE_ADD_TYPE_MISMATCH);
   }

   /* 单元 7 的节点序与开关的配合。 */
   CHECK(vcore_c_rga3_available(&m, 2, 0u) == 1);   /* missing + 0：允许 */
   CHECK(vcore_c_rga3_available(&m, 1, 2u) == 1);   /* off-value 2：允许 */
   CHECK(vcore_c_rga3_available(&m, 0, 1u) == 1);   /* on：允许 */
   CHECK(vcore_c_rga3_available(&m, 1, 0u) == 0);   /* off-value 0：不允许 */
   CHECK(vcore_c_rga3_available(&m, 3, 0u) == 1);   /* wrong-type：允许 */
   {
      struct VcoreCNodeMap no_rga3;

      memset(&no_rga3, 0, sizeof no_rga3);
      map_add(&no_rga3, "VDPU381", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 1);
      CHECK(vcore_c_rga3_available(&no_rga3, 2, 0u) == 0);
   }
   CHECK(vcore_c_rga3_available(0, 2, 0u) == 0);
}

/* ---- 9. 视频处理的能力、去隔行判定与 IEP2 可用判定 ---- */

/* 与 C++ 一侧（VideoProcessorState_test.cpp、VideoCaps_test.cpp）同值：
 *   get_caps_for：hw 为 0 时与 get_caps 逐字段相同，hw 非 0 时速率转换计数 2；
 *   rate_caps_at：hw 为 0 只有第 0 项 bob（0、0、0x2）；hw 非 0 第 0 项自适应
 *     （1、1、0xE）、第 1 项 bob；越界回 0 并清零；
 *   deint_plan：顶场优先、输出帧号 0 的自适应计划（过去 2、将来 1、NV12
 *     1920 × 1080）→ IEP2，use_dst 0、场序 0、past_index 1、future_index 0、
 *     base 不按场取样；过去帧 0 → 退回 bob（refs-missing），base 按场取样取顶场；
 *   iep2_available：开发板实测的版本 2 读数（104 字节）配单元 8 的节点序 3 → 真；
 *     读数不被认（版本 1 却是 104 字节）、没有单元 8 的节点、VideoVpHw 读到 0 → 假。 */
static void
test_vp_deint_entries(void)
{
   struct VcoreCVpCaps c0, c1;
   struct VcoreCRateCaps r;
   struct VcoreCDeintRequest in;
   struct VcoreCDeintPlan plan;
   struct VcoreCVideoState st;
   struct VcoreCNodeMap m;

   vcore_c_vp_get_caps_for(0, &c0);
   vcore_c_vp_get_caps(&c1);
   CHECK(c0.device_caps == c1.device_caps);
   CHECK(c0.feature_caps == c1.feature_caps);
   CHECK(c0.filter_caps == c1.filter_caps);
   CHECK(c0.input_format_caps == c1.input_format_caps);
   CHECK(c0.auto_stream_caps == c1.auto_stream_caps);
   CHECK(c0.stereo_caps == c1.stereo_caps);
   CHECK(c0.rate_conversion_caps_count == 1);
   CHECK(c0.max_input_streams == c1.max_input_streams);
   CHECK(c0.max_stream_states == c1.max_stream_states);
   vcore_c_vp_get_caps_for(1, &c1);
   CHECK(c1.rate_conversion_caps_count == 2);

   CHECK(vcore_c_vp_rate_caps_at(0u, 0, &r) == 1);
   CHECK(r.past_frames == 0u && r.future_frames == 0u && r.conversion_caps == 0x2u);
   CHECK(r.itelecine_caps == 0u && r.custom_rate_count == 0u);
   CHECK(vcore_c_vp_rate_caps_at(1u, 0, &r) == 0);
   CHECK(r.past_frames == 0u && r.conversion_caps == 0u);
   CHECK(vcore_c_vp_rate_caps_at(0u, 1, &r) == 1);
   CHECK(r.past_frames == 1u && r.future_frames == 1u && r.conversion_caps == 0xEu);
   CHECK(vcore_c_vp_rate_caps_at(1u, 1, &r) == 1);
   CHECK(r.past_frames == 0u && r.future_frames == 0u && r.conversion_caps == 0x2u);
   CHECK(vcore_c_vp_rate_caps_at(2u, 1, &r) == 0);
   CHECK(r.past_frames == 0u && r.conversion_caps == 0u);

   memset(&in, 0, sizeof in);
   in.kind = (uint32_t)VCORE_C_DEINT_KIND_ADAPTIVE;
   in.frame_format = 1u; /* 顶场优先 */
   in.output_index = 0u;
   in.past_frames = 2u;
   in.future_frames = 1u;
   in.input_format = 103u; /* DXGI_FORMAT_NV12 */
   in.width = 1920u;
   in.height = 1080u;
   in.hw_available = 1;
   vcore_c_vp_deint_plan(&in, &plan);
   CHECK(plan.base_valid == 1 && plan.base_status == 0u);
   CHECK(plan.base_interlaced == 0 && plan.base_mode == 0u);
   CHECK(plan.use_iep2 == 1);
   CHECK(plan.field_order == 0u && plan.use_dst == 0u);
   CHECK(plan.past_index == 1u && plan.future_index == 0u);
   CHECK(plan.fallback == (uint32_t)VCORE_C_FALLBACK_NONE);

   in.past_frames = 0u;
   vcore_c_vp_deint_plan(&in, &plan);
   CHECK(plan.use_iep2 == 0);
   CHECK(plan.fallback == (uint32_t)VCORE_C_FALLBACK_REFS_MISSING);
   CHECK(plan.base_interlaced == 1 && plan.base_mode == 2u);

   state_v2_on(&st);
   memset(&m, 0, sizeof m);
   map_add(&m, "VDPU381", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 1);
   map_add(&m, "IEP2", VCORE_C_ENGINE_TYPE_VIDEO_PROCESSING, 3);
   CHECK(vcore_c_iep2_available(&st, &m, 2, 0u) == 1); /* missing + 0：允许 */
   CHECK(vcore_c_iep2_available(&st, &m, 1, 2u) == 1); /* off-value 2：允许 */
   CHECK(vcore_c_iep2_available(&st, &m, 1, 0u) == 0); /* off-value 0：不允许 */
   {
      struct VcoreCVideoState bad = st;
      struct VcoreCNodeMap nomap;

      bad.version = 1u; /* 版本 1 却是 104 字节：读数不被认 */
      CHECK(vcore_c_iep2_available(&bad, &m, 2, 0u) == 0);
      memset(&nomap, 0, sizeof nomap);
      map_add(&nomap, "VDPU381", VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 1);
      CHECK(vcore_c_iep2_available(&st, &nomap, 2, 0u) == 0);
      CHECK(vcore_c_iep2_available(&st, 0, 2, 0u) == 0);
      CHECK(vcore_c_iep2_available(0, &m, 2, 0u) == 0);
   }
}

int
main(void)
{
   test_profile_plan();
   test_guids();
   test_switches();
   test_e08();
   test_video_processor();
   test_format_layout();
   test_decoder_heap_bytes();
   test_rga3();
   test_vp_deint_entries();

   if (g_failures) {
      printf("rkvcore_c: %d check(s) failed\n", g_failures);
      return 1;
   }
   printf("rkvcore_c: all checks passed\n");
   return 0;
}
