/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 视频能力回答（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：设备视频
 * 表的 pfnGetCaps 的分派与 56 类里解码、处理、运动估计、扩展命令、加密与内容
 * 保护、架构、编码各节的回答（含视频特性版本 44 新增的 47～56 十类）。
 *
 * 运行时经设备视频表（D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0）的 pfnGetCaps 查询视
 * 频能力，入参是 D3D12DDIARG_VIDEO_GETCAPS_0020（类型、pInfo、pData、DataSize）。
 * 本模块的做法（按 d3d12_caps.c 的分派）：
 * - 按 D3D12DDICAPS_TYPE_VIDEO_0020 的类型查回答表；表外类型返回 E_NOTIMPL，以类
 *   型号为原因键仅记录一次。枚举 0～56 中没有 17（头文件跳过），同样视为表外。
 * - 仅接受回答表列出的结构大小；同一类在头文件中有几版结构即接受几个大小，按大小
 *   区分版本。pData 为空或大小不符返回 E_INVALIDARG，行内写出类型、实际大小与可接
 *   受的大小。含输入的结构（NodeIndex、配置等在 pData 中）由回答函数先提取输入。
 * - 每类的回答函数只写 WDK 头标为 output 的字段（先清零再填写非零的字段），入参
 *   与调用方给的存储描述不改，同一结构可以直接再查一次；每类第一次
 *   回答输出一行关键行（类型、大小、回答摘要），详细开关打开时每次输出一行详细行。
 *   行文以 DDI 名 pfnGetCaps(video) 开头，与设备核心表的 pfnGetCaps 区分。
 * - 设备第一次视频查询（通过大小核对的那一次）读取视频事实（适配器上的只读缓存，
 *   d3d12_adapter_video_facts）并输出一行三类判定；判定为 d3d12_video_rules.h 的
 *   纯函数，profile 计划经 C 外壳 vcore_c.h 按事实计算。
 * - 56 类全部在本模块回答：FEATURE_AREA_SUPPORT（类型 19）、解码 11 类（0、1、
 *   2、3、4、8、10、11、12、18、28）、处理、运动估计、扩展命令、加密与内容保
 *   护、架构 19 类（5、6、7、9、29、20、21、30、22～27、13～16、46）与编码
 *   15 类（31～45），以及视频特性版本 44 新增的 47～56 十类（47、54、55 由旧类
 *   的回答推出，52、53 由现有处理能力的回答推出，48、49、50、51、56 回答不支持）。
 * - 解码的回答仅经 C 外壳取公共层（VideoCaps.h）的同一份：报告的 profile 与次序、
 *   每行的输出格式、尺寸上下界与解码器堆的块大小，不另写一份常数。解码类未报告
 *   （三类判定 decode_reported 为假）时各类仍然返回"不支持"；已报告但单个 profile
 *   未报告的行（开关关、节点不在等）或表外的 profile 同样填写"不支持"并输出原因行，
 *   均不返回错误码：运行时与 mesa 会在查 FEATURE_AREA 之外单独查询各类，返回错误码
 *   会使调用方将整条查询视为失败。
 * - 处理的回答经 C 外壳取公共层 VideoProcessorState.h 的同一份（格式表、能力、
 *   滤镜范围与转换核对）；处理类未报告（process_reported 为假）时
 *   PROCESS_SUPPORT 与 MAX_INPUT_STREAMS 仍然填写"不支持"（同一类未报告即填写
 *   不支持、不返回错误码），其余各类的回答不受判定影响。运动估计、扩展命令与
 *   加密、内容保护本驱动不实现：能力各填写 NONE 与 0 条（扩展命令与内容保护四类
 *   按设计返回 E_INVALIDARG 并输出原因，运行时将其视为无此类可查而非查询失败），
 *   架构的 IOCoherent 为 TRUE（内核将全部 CPU 可见堆含 READBACK/WRITE_BACK
 *   均以 MmWriteCombined 写合并映射，无 CPU 缓存脏行风险，兼容 Chromium/Edge
 *   在原生 ARM64 进程下直接将码流与解析元数据建在 READBACK 堆）。
 * - 编码 15 类的回答与建编码器、建堆、录制一帧共用 d3d12_video_enc_rules.h 的
 *   同一组纯函数判定（底层直接调用 src/rockchip/venc/ 的换算与布局入口，编译期
 *   断言两侧枚举相等），编码器堆的 L0 容量、不透明元数据与访问对齐经
 *   d3d12_video_enc_layout.h 统一定义。每个编码标准再按各自的开关区分（判定门槛
 *   为两个开关至少一个开启，报告之后 H.264 查 VideoEncodeH264、HEVC 查
 *   VideoEncodeHevc）；类未报告或标准未报告时按解码的同一规则填写"不支持"、不
 *   返回错误码。ENCODER_SUPPORT / ENCODER_SUPPORT1 逐项调用同一组单项判定汇总成
 *   ValidationFlags（码率模式与码率参数、GOP、编解码配置的描述与字段、分辨率、
 *   格式、帧内刷新、子区域方式、能否找到容纳清单各项的级别），GENERAL_SUPPORT_OK
 *   仅在全部通过时置位。全部通过时一并报告码率控制的四个支持位：重配置、逐块 QP
 *   调整、可调 QP 范围与起始 QP；0080_2 版报告重配置与逐块 QP 调整两位。SuggestedProfile 按请求的配置标志返回相配
 *   的档次（H.264 请求自适应 8×8 变换时返回 HIGH，其余返回 MAIN），SuggestedLevel
 *   对分辨率清单逐项按尺寸、帧率、码率与 DPB 求最低级别并取最高需求；0080_2 版
 *   的 TargetLevel 容纳不下清单某一项或 TargetProfile 与建议档次不同时置
 *   SUGGESTED_TARGET_PROFILE_OR_LEVEL_MISMATCH（0x400）。HEVC 的编码配置支持
 *   （类型 40）按输入语义核对（编码库接受 CTU 64 与深度 0/0，mesa 依次尝试的六组
 *   均不相合）；H.264 的同类型按输出语义填写（MAIN 报告 CABAC 与受限帧内预测，
 *   HIGH 另加 8×8 变换与去块方式 0～2）。
 *
 * 三类"已实现"常量在 d3d12_video_rules.h，三类都为 1（已实现），单测经
 * d3d12_video_caps_set_test_implemented 覆盖。
 *
 * 三类判定的对外入口是 d3d12_video_caps_classes：FEATURE_AREA_SUPPORT、
 * VIDEO 扩展特性与格式支持的视频位（d3d12_format_support.c）都读同一份判定，
 * 三处不各写一份门槛。
 *
 * 文档：VID-D12V
 */

#include "d3d12_video_caps.h"

#include <stdio.h>
#include <stddef.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_video_dec_post_rules.h"
#include "d3d12_video_enc_layout.h"
#include "d3d12_video_enc_rules.h"
#include "d3d12_video_facts.h"
#include "d3d12_video_lut_rules.h"
#include "d3d12_video_queue_rules.h"
#include "d3d12_video_rules.h"
#include "d3d12_video_vp.h"
#include "d3d12_vp_hw.h"

/* C 外壳：profile 计划与编码开关的判定（公共层 VideoCaps.h 的同一结论）。 */
#include "rockchip/vcore/vcore_c.h"

#define D3D12_VIDEO_CAPS_N_ELEMENTS(a) (sizeof(a) / sizeof((a)[0]))

/* ---- 解码后处理规则头的取值与 WDK 头相同 ------------------------------------ */

/* d3d12_video_dec_post_rules.h 不包含 DDI 头：直方图的分量号与分量位、转换与
 * 缩放的支持位、解码配置位与两个 DXGI 格式逐项核一次，与 d3d12umddi.h、dxgi.h
 * 的枚举同值。 */
_Static_assert((UINT)D3D12DDI_VIDEO_DECODE_HISTOGRAM_COMPONENT_0041_Y ==
                     D3D12_VIDEO_DEC_HIST_COMPONENT_Y &&
                  (UINT)D3D12DDI_VIDEO_DECODE_HISTOGRAM_COMPONENT_0041_U ==
                     D3D12_VIDEO_DEC_HIST_COMPONENT_U &&
                  (UINT)D3D12DDI_VIDEO_DECODE_HISTOGRAM_COMPONENT_0041_V ==
                     D3D12_VIDEO_DEC_HIST_COMPONENT_V &&
                  (UINT)D3D12DDI_VIDEO_DECODE_HISTOGRAM_COMPONENT_0041_A ==
                     D3D12_VIDEO_DEC_HIST_COMPONENT_A,
               "histogram component indexes match d3d12umddi.h");
_Static_assert((UINT)D3D12DDI_VIDEO_DECODE_HISTOGRAM_COMPONENT_FLAG_0041_Y ==
                     D3D12_VIDEO_DEC_HIST_FLAG_Y &&
                  (UINT)D3D12DDI_VIDEO_DECODE_HISTOGRAM_COMPONENT_FLAG_0041_U ==
                     D3D12_VIDEO_DEC_HIST_FLAG_U &&
                  (UINT)D3D12DDI_VIDEO_DECODE_HISTOGRAM_COMPONENT_FLAG_0041_V ==
                     D3D12_VIDEO_DEC_HIST_FLAG_V &&
                  (UINT)D3D12DDI_VIDEO_DECODE_HISTOGRAM_COMPONENT_FLAG_0041_A ==
                     D3D12_VIDEO_DEC_HIST_FLAG_A,
               "histogram component flags match d3d12umddi.h");
_Static_assert((UINT)D3D12DDI_VIDEO_DECODE_CONVERSION_SUPPORT_FLAG_0020_SUPPORTED ==
                     D3D12_VIDEO_DEC_CONV_SUPPORTED,
               "decode conversion support flag matches d3d12umddi.h");
_Static_assert((UINT)D3D12DDI_VIDEO_SCALE_SUPPORT_FLAG_0022_EVEN_DIMENSIONS_ONLY ==
                     D3D12_VIDEO_DEC_CONV_SCALE_EVEN_ONLY,
               "even-dimensions-only scale flag matches d3d12umddi.h");
_Static_assert((UINT)D3D12DDI_VIDEO_DECODE_CONFIGURATION_FLAG_0020_POST_PROCESSING_SUPPORTED ==
                     D3D12_VIDEO_DEC_CONFIG_POST_PROCESSING,
               "post-processing configuration flag matches d3d12umddi.h");
_Static_assert((UINT)DXGI_FORMAT_NV12 == D3D12_VIDEO_DEC_POST_FORMAT_NV12 &&
                  (UINT)DXGI_FORMAT_P010 == D3D12_VIDEO_DEC_POST_FORMAT_P010,
               "the two decoder output formats match dxgi.h");

/* ---- 三个"已实现"常量的单测覆盖 -------------------------------------------- */

/* 三个参数各取 0 或 1；负数表示按 d3d12_video_rules.h 的常量回答（三类都为 1）。 */
static int video_caps_test_implemented[3] = { -1, -1, -1 };

void
d3d12_video_caps_set_test_implemented(int decode, int process, int encode)
{
   video_caps_test_implemented[0] = decode;
   video_caps_test_implemented[1] = process;
   video_caps_test_implemented[2] = encode;
}

/* 三个"已实现"常量的生效值：单测覆盖优先，否则取常量。 */
int
d3d12_video_caps_implemented(enum d3d12_video_class which)
{
   int v = video_caps_test_implemented[which];

   if (v >= 0)
      return v;
   switch (which) {
   case D3D12_VIDEO_CLASS_DECODE: return D3D12_VIDEO_IMPLEMENTED_DECODE;
   case D3D12_VIDEO_CLASS_PROCESS: return D3D12_VIDEO_IMPLEMENTED_PROCESS;
   default: return D3D12_VIDEO_IMPLEMENTED_ENCODE;
   }
}

/* ---- 一次三类判定 ----------------------------------------------------------- */

/* 一台设备的三类判定结果。facts_read 为 0 表示没有取到事实（设备没有适配器），
 * 三类全假、计划没有报出的行。plan 是按事实算出的 profile 计划（12 行全量，含
 * 没报出的行与原因），解码各类的回答按它取报出的行、GUID、输出格式与原因。
 * enc_h264_on / enc_hevc_on 是两个编码开关的判定输入（判定门槛只要至少一个
 * 开；编码各类的回答再按标准各自的开关分）。video_version 是设备启用的视频扩展
 * 特性版本（没有启用记录时为 0），编码各类按它判 QP 图能否经运行时交到驱动
 * （d3d12_video_enc_rule_qpmap_usable）。 */
struct d3d12_video_verdict {
   struct d3d12_video_classes classes;
   struct VcoreCProfilePlan plan;
   int facts_read;
   int enc_h264_on;
   int enc_hevc_on;
   int enc_h264_ltr_on;
   int iep2_available;
   unsigned video_version;
};

/* 按设备上的视频事实算三类判定（判定本身是 d3d12_video_rules.h 的纯函数）：
 * - 事实经 d3d12_adapter_video_facts 取，适配器第一次被要时读一次，此后只读；
 * - profile 计划经 C 外壳按事实算（解码两开关、0xE08 读数与节点映射），全量 18
 *   行写进 out_plan；取 D3D12 的计划，MPEG-1 一行不报（D3D12 没有定义它，报出时
 *   运行时不交出视频设备）；
 * - 编码开关的开与关经 C 外壳的 vcore_c_switch_on（存在且为 1 才开），kind 为
 *   ON 或 OFF_VALUE 时开关的值存在；H.264 长期参考的开关不按这条走：它缺省开、
 *   只有显式的非 1 取值才关，见 d3d12_video_rules.h 的
 *   d3d12_video_h264_ltr_switch_on；
 * - "报出了收 YUY2 的解码 profile"按计划里报出的行的第二种输出格式取（JPEG 的
 *   4:2:2 两行）；
 * - 实验开关取事实里的取值（读事实时判定的）。
 * dev 为空或设备没有适配器时三类全假（假设备、扩展特性单测的设备对象）。
 * in 与 out 不得为空。 */
static void
video_classes_from_facts(const struct d3d12_video_facts *f,
                         struct VcoreCProfilePlan *out_plan,
                         struct d3d12_video_classes_in *in)
{
   struct VcoreCVideoState st;
   struct VcoreCNodeMap nodes;
   unsigned i;

   memset(in, 0, sizeof *in);
   memset(&st, 0, sizeof st);
   memset(&nodes, 0, sizeof nodes);

   st.ok = f->e08_ok;
   st.nt = f->e08_nt;
   st.status = f->e08_status;
   st.backfill = f->e08_backfill;
   st.size = f->e08_size;
   st.version = f->e08_version;
   st.nodes = f->e08_nodes;
   st.video_enable = f->e08_video_enable;
   st.running = f->e08_running;
   for (i = 0; i < D3D12_VIDEO_UNIT_COUNT; ++i)
      nodes.ordinal[i] = f->node_ordinal[i];

   /* profile 计划（判定的门槛在公共层 BuildProfilePlan：0xE08 读数可用、视频
    * 开、在运行、VDPU381 与该行单元的节点在、该行的开关开或没有开关）。 */
   vcore_c_build_profile_plan_d3d12(
      f->sw[0].kind == D3D12_VIDEO_SWITCH_ON ||
         f->sw[0].kind == D3D12_VIDEO_SWITCH_OFF_VALUE,
      f->sw[0].value,
      f->sw[1].kind == D3D12_VIDEO_SWITCH_ON ||
         f->sw[1].kind == D3D12_VIDEO_SWITCH_OFF_VALUE,
      f->sw[1].value,
      &st, &nodes, out_plan);

   in->decode_rows = out_plan->reported_count;
   in->e08_ok = f->e08_ok;
   in->e08_video_enable = f->e08_video_enable;
   in->e08_running = f->e08_running;
   in->vepu580_node = f->node_ordinal[VCORE_C_UNIT_VEPU580 - 1];
   in->enc_h264_on = vcore_c_switch_on(
      f->sw[2].kind == D3D12_VIDEO_SWITCH_ON ||
         f->sw[2].kind == D3D12_VIDEO_SWITCH_OFF_VALUE,
      f->sw[2].value);
   in->enc_hevc_on = vcore_c_switch_on(
      f->sw[3].kind == D3D12_VIDEO_SWITCH_ON ||
         f->sw[3].kind == D3D12_VIDEO_SWITCH_OFF_VALUE,
      f->sw[3].value);
   /* 计划里报出的行有没有收 YUY2 作解码输出的（JPEG 的 4:2:2 两行）：格式能力的
    * YUY2 解码输出位跟它走，运行时建视频设备时逐 profile 核对输出格式的格式能力
    * 因此看到一致的答案。 */
   for (i = 0; i < VCORE_C_CODEC_COUNT; ++i)
      if (out_plan->rows[i].reported &&
          out_plan->rows[i].output_format_alt == (uint32_t)DXGI_FORMAT_YUY2)
         in->decode_yuy2_reported = 1;
}

/* 设备的三类判定：取事实（首次取时适配器读一轮）、算判定，并给这台设备写一次
 * 三类判定的行（同一设备只写第一次，原因键带设备指针）。 */
static void
video_verdict_for_device(D3D12DDI_HDEVICE hDrvDevice,
                         struct d3d12_video_verdict *out)
{
   const struct d3d12_device *dev =
      (const struct d3d12_device *)hDrvDevice.pDrvPrivate;
   const struct d3d12_video_facts *f;
   struct d3d12_video_classes_in in;
   char key[64];

   memset(out, 0, sizeof *out);
   f = dev && dev->adapter ? d3d12_adapter_video_facts(dev->adapter) : NULL;
   memset(&in, 0, sizeof in);
   /* 有事实时照旧计算三类判定；没有事实（设备没有适配器）时不计算，报出位保持
    * 全假（假设备与扩展特性单测的设备对象）。处理的"有能力"恒真，但那是真实
    * 设备上的结论，不能据此让一个没有适配器的设备报出视频。 */
   if (f) {
      out->facts_read = 1;
      out->iep2_available =
         d3d12_vp_hw_available(f, D3D12_VIDEO_UNIT_IEP2) ? 1 : 0;
      out->enc_h264_ltr_on = d3d12_video_h264_ltr_switch_on(
         f->sw[D3D12_VIDEO_SW_ENC_H264_LTR].kind,
         f->sw[D3D12_VIDEO_SW_ENC_H264_LTR].value);
      video_classes_from_facts(f, &out->plan, &in);
      d3d12_video_classes_judge(
         &in, d3d12_video_caps_implemented(D3D12_VIDEO_CLASS_DECODE),
         d3d12_video_caps_implemented(D3D12_VIDEO_CLASS_PROCESS),
         d3d12_video_caps_implemented(D3D12_VIDEO_CLASS_ENCODE),
         f->video_caps_on, &out->classes);
   }
   out->enc_h264_on = in.enc_h264_on;
   out->enc_hevc_on = in.enc_hevc_on;
   out->video_version =
      dev ? (unsigned)dev->ext_feature_version[D3D12DDI_FEATURE_0020_VIDEO] : 0u;

   snprintf(key, sizeof key, "video verdict %p", hDrvDevice.pDrvPrivate);
   if (out->facts_read) {
      D3D12_LOG_ONCE(key,
                     "video: caps verdict device %p: decode=%u process=%u "
                     "encode=%u video-feature=%u (implemented %d/%d/%d, "
                     "experimental switch %u, facts read)",
                     hDrvDevice.pDrvPrivate,
                     (unsigned)out->classes.decode_reported,
                     (unsigned)out->classes.process_reported,
                     (unsigned)out->classes.encode_reported,
                     (unsigned)out->classes.video_feature,
                     d3d12_video_caps_implemented(D3D12_VIDEO_CLASS_DECODE),
                     d3d12_video_caps_implemented(D3D12_VIDEO_CLASS_PROCESS),
                     d3d12_video_caps_implemented(D3D12_VIDEO_CLASS_ENCODE),
                     (unsigned)f->video_caps_on);
   } else {
      D3D12_LOG_ONCE(key,
                     "video: caps verdict device %p: decode=0 process=0 "
                     "encode=0 video-feature=0 (the device has no adapter, "
                     "video facts not read)",
                     hDrvDevice.pDrvPrivate);
   }
}

/* 扩展特性登记表 VIDEO 一行的"本设备报不报"（d3d12_ext_features.c 调）。 */
int APIENTRY
d3d12_video_caps_video_feature_supported(D3D12DDI_HDEVICE hDevice)
{
   struct d3d12_video_verdict verdict;

   video_verdict_for_device(hDevice, &verdict);
   return verdict.classes.video_feature;
}

/* 本设备的三类判定：与 FEATURE_AREA 回答、VIDEO 扩展特性同一份（同一次判定的
 * 三个报出位与能力位）。设备第一次视频查询时已经算过的那一份由
 * video_verdict_for_device 按同一输入再算一遍给出；事实在适配器上只读一次，两次
 * 的输入相同、结果相同，判定行由日志模块按设备指针只写第一次。dev 为空时写一行
 * 原因，out 写全零。 */
void
d3d12_video_caps_classes(struct d3d12_device *dev,
                         struct d3d12_video_classes *out)
{
   struct d3d12_video_verdict verdict;
   D3D12DDI_HDEVICE hDevice;

   if (out == NULL)
      return;
   memset(out, 0, sizeof *out);
   if (dev == NULL) {
      D3D12_LOG_ONCE("video classes no device",
                     "video: caps classes: no device (device is NULL), answer "
                     "decode=0 process=0 encode=0");
      return;
   }

   hDevice.pDrvPrivate = dev;
   video_verdict_for_device(hDevice, &verdict);
   *out = verdict.classes;
}

/* ---- 各类的回答 -------------------------------------------------------------- */

/* 一类能力的回答：把回答写进 pData 的出参字段（入参不改，见下面
 * VIDEO_CAPS_CLEAR_OUTPUTS 的说明），并写一句摘要供日志用；NodeIndex 不为 0 之类
 * 由回答函数拒绝，拒绝时不写 pData。summary 至少 1 字节，
 * 始终写成 NUL 结尾。失败时回答函数自己写原因行。 */
typedef HRESULT (*d3d12_video_caps_answer_fn)(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
   const struct d3d12_video_verdict *verdict,
   char *summary, size_t summary_size);

/* 回答表的一行：类型、可收的各版结构大小与回答函数。 */
struct d3d12_video_caps_entry {
   D3D12DDICAPS_TYPE_VIDEO_0020 type;
   const UINT *data_sizes;
   unsigned data_size_count;
   d3d12_video_caps_answer_fn answer;
};

/* 各类回答只写出参：WDK 头 d3d12umddi.h 在每个能力结构里把字段标为 input 或
 * output，入参（NodeIndex、Codec、Profile、Level 等）与调用方给的存储描述
 * （DataSize 与指针、输出数组的指针）回答一律不改。调用方会用同一个结构连续再
 * 查（上游 mesa 对第 38 类连试四种模式、对 HEVC 第 40 类连试六组配置，只改一项
 * 入参），回答清掉入参时第二次查询读到的是 0 或空指针。
 *
 * 出参在结构里排在一段时，用这个宏把 first 到 last（含）一段清零，再写取值；
 * 出参只有一两项的回答直接赋值。first 与 last 是 type 的成员，first 在前：编译期
 * 断言核对次序，写反时长度会算成负数转成极大的 size_t，越界清零。 */
#define VIDEO_CAPS_CLEAR_OUTPUTS(type, data, first, last)                     \
   do {                                                                       \
      _Static_assert(offsetof(type, first) <= offsetof(type, last),           \
                     "VIDEO_CAPS_CLEAR_OUTPUTS: " #first                      \
                     " must not come after " #last);                          \
      memset((char *)(data) + offsetof(type, first), 0,                       \
             offsetof(type, last) + sizeof(((type *)0)->last) -               \
                offsetof(type, first));                                       \
   } while (0)

/* 19（FEATURE_AREA_SUPPORT）：三类判定的报出三位写进回答；输入只有 NodeIndex
 * （头文件的 *pInfo 为空，输入在结构里），本设备只有节点 0。 */
static HRESULT
answer_feature_area(D3D12DDI_HDEVICE hDrvDevice,
                    const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                    const struct d3d12_video_verdict *verdict,
                    char *summary, size_t summary_size)
{
   D3D12DDI_VIDEO_FEATURE_AREA_SUPPORT_DATA_0053 *data =
      (D3D12DDI_VIDEO_FEATURE_AREA_SUPPORT_DATA_0053 *)pArgs->pData;
   UINT node = data->NodeIndex;
   char key[D3D12_TYPE_KEY_LEN];

   (void)hDrvDevice;
   if (node != 0) {
      d3d12_type_key_format(key, sizeof(key),
                            (unsigned long)pArgs->Type, ":node");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps(video): invalid argument: Type=%lu "
                     "NodeIndex=%u, this device answers node 0 only, return "
                     "E_INVALIDARG (0x80070057)",
                     (unsigned long)pArgs->Type, (unsigned)node);
      return E_INVALIDARG;
   }
   data->VideoDecodeSupport =
      verdict->classes.decode_reported ? TRUE : FALSE;
   data->VideoProcessSupport =
      verdict->classes.process_reported ? TRUE : FALSE;
   data->VideoEncodeSupport =
      verdict->classes.encode_reported ? TRUE : FALSE;
   snprintf(summary, summary_size,
            "decode=%u process=%u encode=%u video-feature=%u",
            (unsigned)verdict->classes.decode_reported,
            (unsigned)verdict->classes.process_reported,
            (unsigned)verdict->classes.encode_reported,
            (unsigned)verdict->classes.video_feature);
   return S_OK;
}

/* ---- 解码 11 类（0、1、2、3、4、8、10、11、12、18、28） --------------------- */

/* D3D12DDI_VIDEO_DECODE_BITSTREAM_ENCRYPTION_NONE 的 16 字节（WDK 头
 * d3d12umddi.h 的 DEFINE_GUID 原值；与公共层 VideoCaps.h 的 DXVA_NoEncrypt
 * GUID_NO_ENCRYPT 同值）。只收这一种，其余加密 GUID 不支持。 */
static const GUID d3d12_video_decode_encryption_none = {
   0x1b81bed0, 0xa0c7, 0x11d3,
   { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 },
};

/* GUID 的文本（00112233-4455-6677-8899-AABBCCDDEEFF），原因行写对象用。 */
static const char *
video_guid_text(const GUID *g, char *buf, size_t cap)
{
   snprintf(buf, cap,
            "%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X",
            (unsigned long)g->Data1, (unsigned)g->Data2, (unsigned)g->Data3,
            (unsigned)g->Data4[0], (unsigned)g->Data4[1],
            (unsigned)g->Data4[2], (unsigned)g->Data4[3],
            (unsigned)g->Data4[4], (unsigned)g->Data4[5],
            (unsigned)g->Data4[6], (unsigned)g->Data4[7]);
   return buf;
}

/* profile 计划里 GUID 对应的行（行下标即编码格式号，vcore_c_dec_heap_bytes 的
 * codec 取它）；表外的 GUID 返回 NULL。 */
static const struct VcoreCProfileRow *
video_plan_row(const struct d3d12_video_verdict *verdict, const GUID *profile)
{
   unsigned i;

   for (i = 0; i < VCORE_C_CODEC_COUNT; ++i)
      if (memcmp(verdict->plan.rows[i].guid, profile, 16) == 0)
         return &verdict->plan.rows[i];
   return NULL;
}

/* 一行 profile 的输出格式表：主输出格式加第二种（0 = 只有主一种），数写 *count。 */
static void
video_row_formats(const struct VcoreCProfileRow *row, UINT formats[2],
                  unsigned *count)
{
   formats[0] = (UINT)row->output_format;
   formats[1] = (UINT)row->output_format_alt;
   *count = row->output_format_alt != 0u ? 2u : 1u;
}

/* 解码回答的 NodeIndex 核对：不为 0 返回 E_INVALIDARG 并写原因（同一类型只写
 * 第一次）。返回 0 继续。 */
static int
decode_node_ok(const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs, UINT node)
{
   char key[D3D12_TYPE_KEY_LEN];

   if (node == 0)
      return 1;
   d3d12_type_key_format(key, sizeof(key), (unsigned long)pArgs->Type, ":node");
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): invalid argument: Type=%lu "
                  "NodeIndex=%u, this device answers node 0 only, return "
                  "E_INVALIDARG (0x80070057)",
                  (unsigned long)pArgs->Type, (unsigned)node);
   return 0;
}

/* 解码回答的输出数组核对：个数为 0 或数组非空才算过，否则 E_INVALIDARG（同一
 * 类型只写第一次）。返回 0 继续。 */
static int
decode_output_array_ok(const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                       const void *array, UINT count, const char *field)
{
   char key[D3D12_TYPE_KEY_LEN];

   if (array != NULL || count == 0)
      return 1;
   d3d12_type_key_format(key, sizeof(key), (unsigned long)pArgs->Type,
                         ":null-array");
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): invalid argument: Type=%lu %s is NULL "
                  "with count %u, return E_INVALIDARG (0x80070057)",
                  (unsigned long)pArgs->Type, field, (unsigned)count);
   return 0;
}

/* 解码回答"不支持"的原因行：对象是类型、profile（GUID 文本）与原因短词，同一
 * 类型、profile 与原因只写第一次；extra 是行尾的取值文字（可为空串）。键里带
 * 类型：同一短词在不同类型里原因不同（第 0 类的 size 是解码尺寸不支持，第 8 类
 * 的 size 是按尺寸、格式与 DPB 算不出堆大小），不能互相吞掉。 */
static void
decode_unsupported_line(unsigned long type, const char *guid_text,
                        const char *reason, const char *extra)
{
   char key[128];

   snprintf(key, sizeof key, "decode %lu %s %s", type, guid_text, reason);
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): Type=%lu: decode profile %s not "
                  "supported (%s)%s",
                  type, guid_text, reason, extra ? extra : "");
}

/* 解码类没报出（三类判定 decode_reported 为假）的原因行：整个类只写第一次。
 * 返回 1 表示没报出（调用方按"不支持"回答）。 */
static int
decode_class_not_reported(const struct d3d12_video_verdict *verdict,
                          unsigned long type)
{
   char key[D3D12_TYPE_KEY_LEN];

   if (verdict->classes.decode_reported)
      return 0;
   d3d12_type_key_format(key, sizeof(key), type, ":not-reported");
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): Type=%lu: video decode not reported "
                  "(the class verdict is decode=0), answer not supported",
                  type);
   return 1;
}

/* 0（DECODE_SUPPORT）。支持 = profile 在计划里且报出、加密只收 NONE、隔行只收
 * NONE（逐行）、DecodeFormat 是该行的输出格式、尺寸在库的范围内；支持时
 * DecodeTier 1，ConfigurationFlags 置 HEIGHT_ALIGNMENT_MULTIPLE_32_REQUIRED 与
 * POST_PROCESSING_SUPPORTED 两位（前者因为 VideoFormat.h 的解码布局按 64 行
 * 对齐，64 > 16，NV12 与 P010 相同；后者表示解码之后可以按转换参数做直方图与
 * 格式转换，应用据此给出转换参数与直方图缓冲）；
 * REFERENCE_ONLY_ALLOCATIONS_REQUIRED 不置（Tier 1 参考帧在应用的纹理数组里，
 * 不要求只供参考的分配）。FrameRate 与 BitRate 不参与判定：像素率的核对在
 * D3D11 一侧的 QUERY_DECODER_CAPS（公共层 DecoderCapsForProfile）。不支持的
 * profile 写一行原因（profile 与原因短词）后仍然返回 S_OK、SupportFlags 0、
 * DecodeTier 0。 */
static HRESULT
answer_decode_support(D3D12DDI_HDEVICE hDrvDevice,
                      const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                      const struct d3d12_video_verdict *verdict,
                      char *summary, size_t summary_size)
{
   D3D12DDI_VIDEO_DECODE_SUPPORT_DATA_0020 *data =
      (D3D12DDI_VIDEO_DECODE_SUPPORT_DATA_0020 *)pArgs->pData;
   const UINT node = data->NodeIndex;
   const GUID profile = data->Configuration.DecodeProfile;
   const GUID encryption = data->Configuration.BitstreamEncryption;
   const UINT interlace = (UINT)data->Configuration.InterlaceType;
   const UINT width = data->Width;
   const UINT height = data->Height;
   const UINT format = (UINT)data->DecodeFormat;
   char guid[48], extra[96];
   unsigned long type = (unsigned long)pArgs->Type;
   const struct VcoreCProfileRow *row = NULL;
   UINT formats[2];
   unsigned format_count = 0, codec = 0;
   const char *reason = NULL;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, node))
      return E_INVALIDARG;
   VIDEO_CAPS_CLEAR_OUTPUTS(D3D12DDI_VIDEO_DECODE_SUPPORT_DATA_0020, data,
                            SupportFlags, DecodeTier);

   if (decode_class_not_reported(verdict, type)) {
      reason = "not-reported";
   } else if ((row = video_plan_row(verdict, &profile)) == NULL) {
      reason = "profile-not-in-table";
   } else if (!row->reported) {
      reason = row->reason;
   } else if (memcmp(&encryption, &d3d12_video_decode_encryption_none,
                     sizeof(GUID)) != 0) {
      reason = "encryption";
   } else if (interlace != (UINT)D3D12DDI_VIDEO_CODED_INTERLACE_TYPE_0020_NONE) {
      reason = "interlace";
   } else {
      codec = (unsigned)(row - verdict->plan.rows);
      video_row_formats(row, formats, &format_count);
      if (format != formats[0] &&
          (format_count < 2u || format != formats[1])) {
         reason = "decode-format";
      } else if (!vcore_c_decoder_size_supported(codec, width, height)) {
         reason = "size";
      }
   }

   if (reason != NULL) {
      video_guid_text(&profile, guid, sizeof guid);
      extra[0] = '\0';
      if (strcmp(reason, "encryption") == 0) {
         char enc[48];

         video_guid_text(&encryption, enc, sizeof enc);
         snprintf(extra, sizeof extra, " BitstreamEncryption=%s", enc);
      } else if (strcmp(reason, "interlace") == 0) {
         snprintf(extra, sizeof extra, " InterlaceType=%u", interlace);
      } else if (strcmp(reason, "decode-format") == 0) {
         snprintf(extra, sizeof extra, " DecodeFormat=%u", format);
      } else if (strcmp(reason, "size") == 0) {
         snprintf(extra, sizeof extra, " %ux%u", width, height);
      }
      decode_unsupported_line(type, guid, reason, extra);
      snprintf(summary, summary_size, "support=0 (%s)", reason);
      return S_OK;
   }

   data->SupportFlags = D3D12DDI_VIDEO_DECODE_SUPPORT_FLAG_0020_SUPPORTED;
   data->ConfigurationFlags =
      (D3D12DDI_VIDEO_DECODE_CONFIGURATION_FLAGS_0020)
         (D3D12DDI_VIDEO_DECODE_CONFIGURATION_FLAG_0020_HEIGHT_ALIGNMENT_MULTIPLE_32_REQUIRED |
          D3D12DDI_VIDEO_DECODE_CONFIGURATION_FLAG_0020_POST_PROCESSING_SUPPORTED);
   data->DecodeTier = D3D12DDI_VIDEO_DECODE_TIER_0020_1;
   snprintf(summary, summary_size, "support=1 tier=1 flags=0x%x %ux%u fmt=%u",
            (unsigned)data->ConfigurationFlags, width, height, format);
   return S_OK;
}

/* 1（DECODE_PROFILES）的清单来源：第 index 个报出的行的下标（次序即 profile 表
 * 的次序）；越界返回 VCORE_C_CODEC_COUNT。 */
static unsigned
decode_reported_row(const struct d3d12_video_verdict *verdict, unsigned index)
{
   unsigned i, n = 0;

   for (i = 0; i < VCORE_C_CODEC_COUNT; ++i) {
      if (!verdict->plan.rows[i].reported)
         continue;
      if (n == index)
         return i;
      ++n;
   }
   return VCORE_C_CODEC_COUNT;
}

/* 1（DECODE_PROFILES）：报出的 profile 按计划次序写进 pProfiles，最多
 * ProfileCount 项（运行时按 PROFILE_COUNT 的答复给个数）。 */
static HRESULT
answer_decode_profiles(D3D12DDI_HDEVICE hDrvDevice,
                       const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                       const struct d3d12_video_verdict *verdict,
                       char *summary, size_t summary_size)
{
   D3D12DDI_VIDEO_DECODE_PROFILES_DATA_0020 *data =
      (D3D12DDI_VIDEO_DECODE_PROFILES_DATA_0020 *)pArgs->pData;
   const UINT node = data->NodeIndex;
   const UINT count = data->ProfileCount;
   GUID *const out = data->pProfiles;
   unsigned reported, written, i;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, node))
      return E_INVALIDARG;
   if (!decode_output_array_ok(pArgs, out, count, "pProfiles"))
      return E_INVALIDARG;

   reported = verdict->classes.decode_reported ? verdict->plan.reported_count
                                               : 0u;
   written = (unsigned)count < reported ? (unsigned)count : reported;
   for (i = 0; i < written; ++i) {
      memcpy(&out[i], verdict->plan.rows[decode_reported_row(verdict, i)].guid,
             16);
   }
   /* 类没报出时写一次原因行（整个类只写第一次）；清单仍然按 0 项回答。 */
   (void)decode_class_not_reported(verdict, (unsigned long)pArgs->Type);
   snprintf(summary, summary_size, "profiles=%u (count %u, reported %u)",
            written, (unsigned)count, reported);
   return S_OK;
}

/* 2（DECODE_FORMATS）：profile 报出时写该行的输出格式（AV1 两项 NV12、P010，
 * 其余一项），最多 FormatCount 项；没报出的 profile 一项不写并写一行原因。 */
static HRESULT
answer_decode_formats(D3D12DDI_HDEVICE hDrvDevice,
                      const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                      const struct d3d12_video_verdict *verdict,
                      char *summary, size_t summary_size)
{
   D3D12DDI_VIDEO_DECODE_FORMATS_DATA_0020 *data =
      (D3D12DDI_VIDEO_DECODE_FORMATS_DATA_0020 *)pArgs->pData;
   const UINT node = data->NodeIndex;
   const GUID profile = data->Configuration.DecodeProfile;
   const UINT count = data->FormatCount;
   DXGI_FORMAT *const out = data->pOutputFormats;
   unsigned long type = (unsigned long)pArgs->Type;
   char guid[48];
   const struct VcoreCProfileRow *row;
   UINT formats[2];
   unsigned format_count = 0, written, i;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, node))
      return E_INVALIDARG;
   if (!decode_output_array_ok(pArgs, out, count, "pOutputFormats"))
      return E_INVALIDARG;

   row = video_plan_row(verdict, &profile);
   if (verdict->classes.decode_reported && row != NULL && row->reported) {
      video_row_formats(row, formats, &format_count);
   } else if (!decode_class_not_reported(verdict, type)) {
      video_guid_text(&profile, guid, sizeof guid);
      decode_unsupported_line(type, guid,
                              row ? row->reason : "profile-not-in-table", "");
   }

   written = (unsigned)count < format_count ? (unsigned)count : format_count;
   for (i = 0; i < written; ++i)
      out[i] = (DXGI_FORMAT)formats[i];
   snprintf(summary, summary_size, "formats=%u (count %u)", written,
            (unsigned)count);
   return S_OK;
}

/* 3（DECODE_CONVERSION_SUPPORT）：解码时转换的能力。profile 报出、DecodeSample
 * 的格式是该 profile 的输出格式、尺寸在库的范围内，且输入与输出的格式都是 NV12
 * 或 P010（解码原生输出只有这两种）、两侧的格式与颜色空间经共用的格式对判定时
 * 答支持：SupportFlags 置 SUPPORTED；ScaleSupport 报最小 2×2、最大是解码尺寸，
 * Flags 为 EVEN_DIMENSIONS_ONLY（NV12 与 P010 的色度按 2×2 取样，输出宽高须为
 * 偶数）。
 * 不支持时全 0 并写一行原因（输入的格式、颜色空间与尺寸，输出的格式与颜色空间、
 * 帧率与码率）。FrameRate 与 BitRate 不参与判定：转换在 Mali 上做，不受解码单元
 * 的码率与实时性限制。判定次序取 d3d12_video_dec_post_rules.h 的
 * d3d12_video_dec_conv_check：输入的格式（decode-format）→ 输出的格式
 * （output-format）→ 颜色空间 → 输出尺寸 → 放大；与录制一帧时的核对同一来源。 */
static HRESULT
answer_decode_conversion(D3D12DDI_HDEVICE hDrvDevice,
                         const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                         const struct d3d12_video_verdict *verdict,
                         char *summary, size_t summary_size)
{
   D3D12DDI_VIDEO_DECODE_CONVERSION_SUPPORT_DATA_0032 *data =
      (D3D12DDI_VIDEO_DECODE_CONVERSION_SUPPORT_DATA_0032 *)pArgs->pData;
   const UINT node = data->NodeIndex;
   const GUID profile = data->Configuration.DecodeProfile;
   const UINT in_format = (UINT)data->DecodeSample.Format.Format;
   const UINT in_color_space = (UINT)data->DecodeSample.Format.ColorSpace;
   const UINT decode_width = data->DecodeSample.Width;
   const UINT decode_height = data->DecodeSample.Height;
   const UINT out_format = (UINT)data->OutputFormat.Format;
   const UINT out_color_space = (UINT)data->OutputFormat.ColorSpace;
   const UINT rate_num = data->FrameRate.Numerator;
   const UINT rate_den = data->FrameRate.Denominator;
   const UINT bit_rate = data->BitRate;
   unsigned long type = (unsigned long)pArgs->Type;
   const struct VcoreCProfileRow *row = NULL;
   char guid[48], extra[160];
   UINT formats[2];
   unsigned format_count = 0, codec = 0;
   const char *reason = NULL;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, node))
      return E_INVALIDARG;
   VIDEO_CAPS_CLEAR_OUTPUTS(D3D12DDI_VIDEO_DECODE_CONVERSION_SUPPORT_DATA_0032,
                            data, SupportFlags, ScaleSupport);

   if (decode_class_not_reported(verdict, type)) {
      reason = D3D12_VIDEO_DEC_POST_WHY_PROFILE;
   } else if ((row = video_plan_row(verdict, &profile)) == NULL ||
              !row->reported) {
      reason = D3D12_VIDEO_DEC_POST_WHY_PROFILE;
   } else {
      codec = (unsigned)(row - verdict->plan.rows);
      video_row_formats(row, formats, &format_count);
      if (in_format != formats[0] &&
          (format_count < 2u || in_format != formats[1])) {
         reason = D3D12_VIDEO_DEC_POST_WHY_FORMAT;
      } else if (!vcore_c_decoder_size_supported(codec, decode_width,
                                                 decode_height)) {
         reason = D3D12_VIDEO_DEC_POST_WHY_SIZE;
      } else {
         /* 两侧的格式对与颜色空间由共用判定给出结论，本类的拒绝次序仍由
          * d3d12_video_dec_conv_check 保证：输入的格式先于输出格式与颜色空间。
          * 能力查询的入参没有输出尺寸，按解码尺寸取偶作代表（本驱动只收偶数
          * 输出），这一步只核"存在合法的输出尺寸"。 */
         const uint32_t scale_w = decode_width & ~1u;
         const uint32_t scale_h = decode_height & ~1u;
         const char *pair_why = NULL;

         (void)d3d12_video_process_pair_check(
            in_format, in_color_space, out_format, out_color_space, decode_width,
            decode_height, 0, &pair_why);
         (void)d3d12_video_dec_conv_check(in_format, out_format, pair_why,
                                          decode_width, decode_height, scale_w,
                                          scale_h, &reason);
      }
   }

   if (reason != NULL) {
      video_guid_text(&profile, guid, sizeof guid);
      snprintf(extra, sizeof extra,
               " DecodeFormat=%u DecodeColorSpace=%u %ux%u OutputFormat=%u "
               "OutputColorSpace=%u FrameRate=%u/%u BitRate=%u",
               in_format, in_color_space, decode_width, decode_height,
               out_format, out_color_space, rate_num, rate_den, bit_rate);
      decode_unsupported_line(type, guid, reason, extra);
      snprintf(summary, summary_size, "conversion=0x0 (%s)", reason);
      return S_OK;
   }

   data->SupportFlags =
      D3D12DDI_VIDEO_DECODE_CONVERSION_SUPPORT_FLAG_0020_SUPPORTED;
   data->ScaleSupport.OutputSizeRange.MinWidth = D3D12_VIDEO_DEC_CONV_MIN_SIZE;
   data->ScaleSupport.OutputSizeRange.MinHeight = D3D12_VIDEO_DEC_CONV_MIN_SIZE;
   data->ScaleSupport.OutputSizeRange.MaxWidth = decode_width;
   data->ScaleSupport.OutputSizeRange.MaxHeight = decode_height;
   data->ScaleSupport.Flags =
      D3D12DDI_VIDEO_SCALE_SUPPORT_FLAG_0022_EVEN_DIMENSIONS_ONLY;
   snprintf(summary, summary_size,
            "conversion=0x%x range=%ux%u..%ux%u flags=0x%x",
            (unsigned)data->SupportFlags, D3D12_VIDEO_DEC_CONV_MIN_SIZE,
            D3D12_VIDEO_DEC_CONV_MIN_SIZE, decode_width, decode_height,
            (unsigned)data->ScaleSupport.Flags);
   return S_OK;
}

/* 4（DECODE_BITSTREAM_ENCRYPTION_SCHEMES）：profile 报出时写一项
 * D3D12DDI_VIDEO_DECODE_BITSTREAM_ENCRYPTION_NONE，最多 EncryptionSchemeCount
 * 项；没报出的 profile 一项不写并写一行原因。 */
static HRESULT
answer_decode_schemes(D3D12DDI_HDEVICE hDrvDevice,
                      const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                      const struct d3d12_video_verdict *verdict,
                      char *summary, size_t summary_size)
{
   D3D12DDI_VIDEO_DECODE_BITSTREAM_ENCRYPTION_SCHEMES_DATA_0020 *data =
      (D3D12DDI_VIDEO_DECODE_BITSTREAM_ENCRYPTION_SCHEMES_DATA_0020 *)
         pArgs->pData;
   const UINT node = data->NodeIndex;
   const GUID profile = data->DecodeProfile;
   const UINT count = data->EncryptionSchemeCount;
   GUID *const out = data->pEncryptionSchemes;
   unsigned long type = (unsigned long)pArgs->Type;
   char guid[48];
   const struct VcoreCProfileRow *row;
   unsigned written = 0;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, node))
      return E_INVALIDARG;
   if (!decode_output_array_ok(pArgs, out, count, "pEncryptionSchemes"))
      return E_INVALIDARG;

   row = video_plan_row(verdict, &profile);
   if (verdict->classes.decode_reported && row != NULL && row->reported) {
      if (count > 0u) {
         memcpy(out, &d3d12_video_decode_encryption_none, sizeof(GUID));
         written = 1;
      }
   } else if (!decode_class_not_reported(verdict, type)) {
      video_guid_text(&profile, guid, sizeof guid);
      decode_unsupported_line(type, guid,
                              row ? row->reason : "profile-not-in-table", "");
   }
   snprintf(summary, summary_size, "schemes=%u (count %u)", written,
            (unsigned)count);
   return S_OK;
}

/* 8（DECODER_HEAP_SIZE）两版结构的公共视图。WDK 头 d3d12umddi.h 里 _0033 与 _0072
 * 同大小：八字段的堆描述之后，_0033 是补齐到 UINT64 的 4 个补齐字节，_0072 在同一
 * 位置是 BOOL Protected，L0/L1 偏移相同。DataSize 分不出版本，版本由设备启用的
 * 视频扩展特性版本决定：头文件把 _0072 登记在 D3D12DDI_FEATURE_VERSION_VIDEO_0072_0
 * 一节，早于它的版本（0033_0～0063_0）传 _0033。_0033 的补齐字节调用方不一定清零，
 * 按旧版答时一律不读 Protected，按不受保护处理（video_caps_struct_before_0072）。 */
typedef struct d3d12_video_decoder_heap_size_view {
   UINT NodeMask;
   D3D12DDI_VIDEO_DECODE_CONFIGURATION_0020 Configuration;
   UINT DecodeWidth;
   UINT DecodeHeight;
   DXGI_FORMAT Format;
   DXGI_RATIONAL FrameRate;
   UINT BitRate;
   UINT MaxDecodePictureBufferCount;
   BOOL Protected;
   UINT64 MemoryPoolL0Size;
   UINT64 MemoryPoolL1Size;
} d3d12_video_decoder_heap_size_view;

_Static_assert(sizeof(d3d12_video_decoder_heap_size_view) ==
                  sizeof(D3D12DDI_VIDEO_DECODER_HEAP_SIZE_DATA_0033) &&
               sizeof(d3d12_video_decoder_heap_size_view) ==
                  sizeof(D3D12DDI_VIDEO_DECODER_HEAP_SIZE_DATA_0072),
               "the two DECODER_HEAP_SIZE struct versions are the same size "
               "and layout");
_Static_assert(offsetof(d3d12_video_decoder_heap_size_view, Protected) ==
                  sizeof(D3D12DDIARG_CREATE_VIDEO_DECODER_HEAP_0033) &&
               offsetof(d3d12_video_decoder_heap_size_view,
                        MemoryPoolL0Size) ==
                  offsetof(D3D12DDI_VIDEO_DECODER_HEAP_SIZE_DATA_0033,
                           MemoryPoolL0Size) &&
               offsetof(d3d12_video_decoder_heap_size_view,
                        MemoryPoolL0Size) ==
                  offsetof(D3D12DDI_VIDEO_DECODER_HEAP_SIZE_DATA_0072,
                           MemoryPoolL0Size),
               "Protected of _0072 sits on the padding after the _0033 heap "
               "desc, and L0 has the same offset in both versions");

/* 第 8 类（DECODER_HEAP_SIZE）与第 9 类（PROCESSOR_SIZE）是否按没有 Protected 的
 * 旧版结构回答。两类的 _0072 版都在旧版入参之后的补齐字节处加了 BOOL Protected，
 * 64 位下新旧两版同大小，DataSize 分不出版本。设备启用的视频扩展特性版本不为 0
 * 且早于 D3D12DDI_FEATURE_VERSION_VIDEO_0072_0 时是旧版（第 8 类 _0033，第 9 类
 * _0032 或 _0043），返回 1，调用方不读 Protected 所在的字节，按不受保护回答；每个
 * 类型第一次这样回答时写一行，写出类型、启用的版本与界限。没有启用记录（0）时
 * 按本驱动唯一可报的版本（0099_0，晚于 0072_0）回答，返回 0，按 _0072 读 Protected。 */
static int
video_caps_struct_before_0072(D3D12DDI_HDEVICE hDrvDevice, unsigned long type)
{
   const struct d3d12_device *dev =
      (const struct d3d12_device *)hDrvDevice.pDrvPrivate;
   char key[D3D12_TYPE_KEY_LEN];
   UINT32 version;

   if (dev == NULL)
      return 0;
   version = dev->ext_feature_version[D3D12DDI_FEATURE_0020_VIDEO];
   if (version == 0u || version >= D3D12DDI_FEATURE_VERSION_VIDEO_0072_0)
      return 0;
   d3d12_type_key_format(key, sizeof(key), type, ":pre-0072");
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): Type=%lu: enabled video feature version "
                  "%u is older than D3D12DDI_FEATURE_VERSION_VIDEO_0072_0 (%u), "
                  "struct has no Protected field, padding not read, answer as "
                  "not protected",
                  type, (unsigned)version,
                  (unsigned)D3D12DDI_FEATURE_VERSION_VIDEO_0072_0);
   return 1;
}

/* 8（DECODER_HEAP_SIZE）：profile 报出且输出格式是该行的格式时，解码器堆的块
 * 大小之和经 C 外壳 vcore_c_dec_heap_bytes 取（VideoCoreDecBuild 各块的同一份
 * 块清单），只答 L0、L1 为 0（本驱动没有分开的显存池）；Protected 为真的堆与
 * 没报出的 profile、不是该行输出格式、被布局层拒绝的尺寸都答 L0 = 0 并写一行
 * 原因。NodeMask 只收 0（缺省）与 1（节点 0）。 */
static HRESULT
answer_decoder_heap_size(D3D12DDI_HDEVICE hDrvDevice,
                         const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                         const struct d3d12_video_verdict *verdict,
                         char *summary, size_t summary_size)
{
   d3d12_video_decoder_heap_size_view *const data =
      (d3d12_video_decoder_heap_size_view *)pArgs->pData;
   const UINT node_mask = data->NodeMask;
   const GUID profile = data->Configuration.DecodeProfile;
   const UINT width = data->DecodeWidth;
   const UINT height = data->DecodeHeight;
   const UINT format = (UINT)data->Format;
   const UINT max_dpb = data->MaxDecodePictureBufferCount;
   char key[D3D12_TYPE_KEY_LEN], guid[48], extra[96];
   unsigned long type = (unsigned long)pArgs->Type;
   const struct VcoreCProfileRow *row;
   UINT formats[2];
   unsigned format_count = 0, codec;
   UINT64 l0 = 0, l1 = 0;
   const char *reason = NULL;
   int protected_heap;

   if (node_mask != 0u && node_mask != 1u) {
      d3d12_type_key_format(key, sizeof(key), type, ":node");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps(video): invalid argument: Type=%lu "
                     "NodeMask=%u, this device answers node 0 only, return "
                     "E_INVALIDARG (0x80070057)",
                     type, (unsigned)node_mask);
      return E_INVALIDARG;
   }

   protected_heap = !video_caps_struct_before_0072(hDrvDevice, type) &&
                    data->Protected != FALSE;
   if (protected_heap) {
      reason = "protected";
   } else if (decode_class_not_reported(verdict, type)) {
      reason = "not-reported";
   } else if ((row = video_plan_row(verdict, &profile)) == NULL) {
      reason = "profile-not-in-table";
   } else if (!row->reported) {
      reason = row->reason;
   } else {
      codec = (unsigned)(row - verdict->plan.rows);
      video_row_formats(row, formats, &format_count);
      if (format != formats[0] &&
          (format_count < 2u || format != formats[1])) {
         reason = "decode-format";
      } else {
         uint64_t bytes = 0;

         if (vcore_c_dec_heap_bytes(codec, width, height, format, max_dpb,
                                    &bytes) == 0) {
            l0 = bytes;
         } else {
            reason = "size";
         }
      }
   }

   if (reason != NULL) {
      video_guid_text(&profile, guid, sizeof guid);
      extra[0] = '\0';
      if (strcmp(reason, "protected") == 0) {
         snprintf(extra, sizeof extra, " Protected=1");
      } else if (strcmp(reason, "decode-format") == 0) {
         snprintf(extra, sizeof extra, " Format=%u", format);
      } else if (strcmp(reason, "size") == 0) {
         snprintf(extra, sizeof extra, " %ux%u Format=%u DPB=%u", width,
                  height, format, max_dpb);
      }
      decode_unsupported_line(type, guid, reason, extra);
   }
   data->MemoryPoolL0Size = l0;
   data->MemoryPoolL1Size = l1;
   snprintf(summary, summary_size, "l0=%llu l1=%llu protected=%d",
            (unsigned long long)l0, (unsigned long long)l1, protected_heap);
   return S_OK;
}

/* 10（DECODE_PROFILE_COUNT）：解码报出时是计划报出的行数，没报出是 0。 */
static HRESULT
answer_decode_profile_count(D3D12DDI_HDEVICE hDrvDevice,
                            const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                            const struct d3d12_video_verdict *verdict,
                            char *summary, size_t summary_size)
{
   D3D12DDI_VIDEO_DECODE_PROFILE_COUNT_DATA_0032 *data =
      (D3D12DDI_VIDEO_DECODE_PROFILE_COUNT_DATA_0032 *)pArgs->pData;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   decode_class_not_reported(verdict, (unsigned long)pArgs->Type);
   data->ProfileCount = verdict->classes.decode_reported
                           ? verdict->plan.reported_count
                           : 0u;
   snprintf(summary, summary_size, "profile-count=%u",
            (unsigned)data->ProfileCount);
   return S_OK;
}

/* 11（DECODE_FORMAT_COUNT）：profile 报出时是该行的输出格式数（AV1 两项，其余
 * 一项），没报出的 profile 答 0 并写一行原因。 */
static HRESULT
answer_decode_format_count(D3D12DDI_HDEVICE hDrvDevice,
                           const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                           const struct d3d12_video_verdict *verdict,
                           char *summary, size_t summary_size)
{
   D3D12DDI_VIDEO_DECODE_FORMAT_COUNT_DATA_0032 *data =
      (D3D12DDI_VIDEO_DECODE_FORMAT_COUNT_DATA_0032 *)pArgs->pData;
   const GUID profile = data->Configuration.DecodeProfile;
   unsigned long type = (unsigned long)pArgs->Type;
   char guid[48];
   const struct VcoreCProfileRow *row;
   UINT formats[2];
   unsigned format_count = 0;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;

   row = video_plan_row(verdict, &profile);
   if (verdict->classes.decode_reported && row != NULL && row->reported) {
      video_row_formats(row, formats, &format_count);
   } else if (!decode_class_not_reported(verdict, type)) {
      video_guid_text(&profile, guid, sizeof guid);
      decode_unsupported_line(type, guid,
                              row ? row->reason : "profile-not-in-table", "");
   }
   data->FormatCount = (UINT)format_count;
   snprintf(summary, summary_size, "format-count=%u", format_count);
   return S_OK;
}

/* 12（DECODE_BITSTREAM_ENCRYPTION_SCHEME_COUNT）：profile 报出时 1 项（只有
 * NONE），没报出答 0 并写一行原因。 */
static HRESULT
answer_decode_scheme_count(D3D12DDI_HDEVICE hDrvDevice,
                           const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                           const struct d3d12_video_verdict *verdict,
                           char *summary, size_t summary_size)
{
   D3D12DDI_VIDEO_DECODE_BITSTREAM_ENCRYPTION_SCHEME_COUNT_DATA_0032 *data =
      (D3D12DDI_VIDEO_DECODE_BITSTREAM_ENCRYPTION_SCHEME_COUNT_DATA_0032 *)
         pArgs->pData;
   const GUID profile = data->DecodeProfile;
   unsigned long type = (unsigned long)pArgs->Type;
   char guid[48];
   const struct VcoreCProfileRow *row;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   data->BitstreamEncryptionSchemeCount = 0u;

   row = video_plan_row(verdict, &profile);
   if (verdict->classes.decode_reported && row != NULL && row->reported) {
      data->BitstreamEncryptionSchemeCount = 1u;
   } else if (!decode_class_not_reported(verdict, type)) {
      video_guid_text(&profile, guid, sizeof guid);
      decode_unsupported_line(type, guid,
                              row ? row->reason : "profile-not-in-table", "");
   }
   snprintf(summary, summary_size, "scheme-count=%u",
            (unsigned)data->BitstreamEncryptionSchemeCount);
   return S_OK;
}

/* 18（DECODE_HISTOGRAM）：直方图的能力。profile 报出（与类 1、2 同一条判定）、
 * DecodeFormat 是该 profile 的输出格式、直方图支持这种格式（NV12 与 P010）、Width
 * 与 Height 在 DECODE_SUPPORT 的尺寸界内时，按 d3d12_video_dec_post_rules.h 回答
 * 分量位 0x7、分箱 256、计数位深 32；否则三个出参为 0 并写一行原因（profile、
 * format、size 三个短词，带输入的格式与尺寸）。profile 的输出格式里有一种
 * （MJPEG 与 JPEG 的 4:2:2 行收 YUY2）直方图不支持，这种情况同样按 format 写
 * 原因，不退化成没有原因的 0。直方图取解码的原生输出（转换之前）的可见区，256
 * 个分箱对 8 位样本是逐值一箱、对 10 位样本是每 4 个码值一箱；能力查询的入参是
 * 解码一侧的 profile、尺寸与格式，不含转换的输出。 */
static HRESULT
answer_decode_histogram(D3D12DDI_HDEVICE hDrvDevice,
                        const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                        const struct d3d12_video_verdict *verdict,
                        char *summary, size_t summary_size)
{
   D3D12DDI_VIDEO_DECODE_HISTOGRAM_DATA_0041 *data =
      (D3D12DDI_VIDEO_DECODE_HISTOGRAM_DATA_0041 *)pArgs->pData;
   const UINT node = data->NodeIndex;
   const GUID profile = data->DecodeProfile;
   const UINT width = data->Width;
   const UINT height = data->Height;
   const UINT format = (UINT)data->DecodeFormat;
   unsigned long type = (unsigned long)pArgs->Type;
   const struct VcoreCProfileRow *row = NULL;
   char guid[48], extra[96];
   UINT formats[2], components = 0u, bins = 0u, bits = 0u;
   unsigned format_count = 0, codec = 0;
   const char *reason = NULL;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, node))
      return E_INVALIDARG;
   VIDEO_CAPS_CLEAR_OUTPUTS(D3D12DDI_VIDEO_DECODE_HISTOGRAM_DATA_0041, data,
                            Components, CounterBitDepth);

   if (decode_class_not_reported(verdict, type)) {
      reason = D3D12_VIDEO_DEC_POST_WHY_PROFILE;
   } else if ((row = video_plan_row(verdict, &profile)) == NULL ||
              !row->reported) {
      reason = D3D12_VIDEO_DEC_POST_WHY_PROFILE;
   } else {
      codec = (unsigned)(row - verdict->plan.rows);
      video_row_formats(row, formats, &format_count);
      if (format != formats[0] &&
          (format_count < 2u || format != formats[1])) {
         reason = D3D12_VIDEO_DEC_POST_WHY_FORMAT;
      } else if (!d3d12_video_dec_hist_caps(format, NULL, NULL, NULL)) {
         /* 是该 profile 的输出格式之一，但直方图不支持这种格式（例如 MJPEG
          * 4:2:2 行的 YUY2）：按 format 写原因。 */
         reason = D3D12_VIDEO_DEC_POST_WHY_FORMAT;
      } else if (!vcore_c_decoder_size_supported(codec, width, height)) {
         reason = D3D12_VIDEO_DEC_POST_WHY_SIZE;
      }
   }

   if (reason != NULL) {
      video_guid_text(&profile, guid, sizeof guid);
      snprintf(extra, sizeof extra, " DecodeFormat=%u %ux%u", format, width,
               height);
      decode_unsupported_line(type, guid, reason, extra);
      snprintf(summary, summary_size, "histogram=none (%s)", reason);
      return S_OK;
   }

   d3d12_video_dec_hist_caps(format, &components, &bins, &bits);
   data->Components =
      (D3D12DDI_VIDEO_DECODE_HISTOGRAM_COMPONENT_FLAGS_0041)components;
   data->BinCount = bins;
   data->CounterBitDepth = bits;
   snprintf(summary, summary_size, "histogram=0x%x/%u/%u",
            (unsigned)data->Components, (unsigned)data->BinCount,
            (unsigned)data->CounterBitDepth);
   return S_OK;
}

/* 28（DECODE_PROTECTED_RESOURCES）：不支持（SupportFlags = NONE）。第一次查询
 * 写一行。 */
static HRESULT
answer_decode_protected(D3D12DDI_HDEVICE hDrvDevice,
                        const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                        const struct d3d12_video_verdict *verdict,
                        char *summary, size_t summary_size)
{
   D3D12DDI_VIDEO_DECODE_PROTECTED_RESOURCES_DATA_0072 *data =
      (D3D12DDI_VIDEO_DECODE_PROTECTED_RESOURCES_DATA_0072 *)pArgs->pData;
   char key[D3D12_TYPE_KEY_LEN];

   (void)hDrvDevice;
   (void)verdict;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   data->SupportFlags = D3D12DDI_VIDEO_PROTECTED_RESOURCE_SUPPORT_FLAG_0072_NONE;
   d3d12_type_key_format(key, sizeof(key), (unsigned long)pArgs->Type,
                         ":none");
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): Type=%lu: decode protected resources "
                  "not supported (SupportFlags=0)",
                  (unsigned long)pArgs->Type);
   snprintf(summary, summary_size, "%s", "protected=none");
   return S_OK;
}

/* ---- 处理 5 类（5、6、7、9、29） --------------------------------------------- */

/* 处理类没报出（三类判定 process_reported 为假）的原因行：整个类只写第一次。
 * 返回 1 表示没报出（调用方按"不支持"回答）。 */
static int
process_class_not_reported(const struct d3d12_video_verdict *verdict,
                           unsigned long type)
{
   char key[D3D12_TYPE_KEY_LEN];

   if (verdict->classes.process_reported)
      return 0;
   d3d12_type_key_format(key, sizeof(key), type, ":not-reported");
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): Type=%lu: video process not reported "
                  "(the class verdict is process=0), answer not supported",
                  type);
   return 1;
}

/* 处理回答"不支持"的原因行：对象是输入输出样本（原因短词与行尾的取值），同一
 * 类型与原因只写第一次；extra 是行尾的取值文字（可为空串）。 */
static void
process_unsupported_line(unsigned long type, const char *reason,
                         const char *extra)
{
   char key[64];

   snprintf(key, sizeof key, "process %lu %s", type, reason);
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): Type=%lu: process sample not supported "
                  "(%s)%s",
                  type, reason, extra ? extra : "");
}

/* D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT 的位（C 外壳的 VcoreCFormatInfo
 * 同一读法）：0x1 可作输入、0x2 可作输出。 */
enum { VIDEO_PROC_FORMAT_INPUT = 0x1u, VIDEO_PROC_FORMAT_OUTPUT = 0x2u };

/* 输入输出样本的格式对判定（声明在 d3d12_video_vp.h）：PROCESS_SUPPORT 的回答
 * 与建处理器的核对都调它。次序与原因短词：输入格式可作输入、输出格式可作输出、
 * 两侧都不是立体、两侧颜色空间与各自格式的类型相符（vcore_c_vp_check_conversion：
 * 矩阵、范围、原色与传输特性由绘制的颜色管线换算，这里只核方向与两侧类型）、
 * 宽高在 1～D3D12_VIDEO_PROCESS_MAX_SIZE。 */
int
d3d12_video_process_pair_check(uint32_t in_format, uint32_t in_color_space,
                               uint32_t out_format, uint32_t out_color_space,
                               uint32_t width, uint32_t height, int stereo,
                               const char **why)
{
   *why = NULL;
   if (!(vcore_c_vp_format_support_bits(in_format) & VIDEO_PROC_FORMAT_INPUT)) {
      *why = "input-format";
      return 0;
   }
   if (!(vcore_c_vp_format_support_bits(out_format) & VIDEO_PROC_FORMAT_OUTPUT)) {
      *why = "output-format";
      return 0;
   }
   if (stereo) {
      *why = "stereo";
      return 0;
   }
   if (!vcore_c_vp_check_conversion(in_format, in_color_space, out_format,
                                   out_color_space)) {
      *why = "color-space";
      return 0;
   }
   if (width == 0u || height == 0u || width > D3D12_VIDEO_PROCESS_MAX_SIZE ||
       height > D3D12_VIDEO_PROCESS_MAX_SIZE) {
      *why = "size";
      return 0;
   }
   return 1;
}

/* 第 5 类（PROCESS_SUPPORT）与 52（PROCESS_SUPPORT1）共用本函数，两处答复
 * 因此相同。输入输出格式按公共层格式表的方向位、颜色空间与转换经 C 外壳的
 * vcore_c_vp_check_conversion（矩阵、范围、原色与传输特性由绘制的颜色管线
 * 换算，这里只核方向与两侧类型）、尺寸在 1～D3D12_VIDEO_PROCESS_MAX_SIZE
 * （纹理边长上限）、立体格式只收 MONO（不报立体）时答支持。输入的隔行类型
 * 与帧率不参与判定：bob 能按场处理，帧率转换不报。回答里：特性位只有
 * ALPHA_FILL、ALPHA_BLENDING、ROTATION、FLIP；去隔行在 IEP2 可用、输入为
 * NV12 且宽高不超过 1920x1088 时答 BOB | CUSTOM，其余答 BOB；自动处理不报；
 * 滤镜只有亮度、对比度、色调、饱和度四项（范围经 vcore_c_vp_get_filter_range
 * 取，不支持的滤镜项不写）；缩放任意（上下界取规则头的常量与 1）。不支持的
 * 输入输出组合写一行原因后仍然返回 S_OK、SupportFlags 0。PROCESS_SUPPORT1 的
 * CUSTOM 输入以 lut_custom 非 0 说明输入颜色空间是代入的，原因行里同时写出
 * 原值与代入值。 */
static HRESULT
process_support_answer(D3D12DDI_HDEVICE hDrvDevice,
                       const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                       const struct d3d12_video_verdict *verdict,
                       char *summary, size_t summary_size, int lut_custom)
{
   D3D12DDI_VIDEO_PROCESS_SUPPORT_DATA_0032 *data =
      (D3D12DDI_VIDEO_PROCESS_SUPPORT_DATA_0032 *)pArgs->pData;
   const UINT node = data->NodeIndex;
   const UINT width = data->InputSample.Width;
   const UINT height = data->InputSample.Height;
   const UINT in_format = (UINT)data->InputSample.Format.Format;
   const UINT in_color_space = (UINT)data->InputSample.Format.ColorSpace;
   const UINT out_format = (UINT)data->OutputFormat.Format;
   const UINT out_color_space = (UINT)data->OutputFormat.ColorSpace;
   const UINT in_stereo = (UINT)data->InputStereoFormat;
   const UINT out_stereo = (UINT)data->OutputStereoFormat;
   unsigned long type = (unsigned long)pArgs->Type;
   char extra[96];
   const char *reason = NULL;
   unsigned i;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, node))
      return E_INVALIDARG;
   VIDEO_CAPS_CLEAR_OUTPUTS(D3D12DDI_VIDEO_PROCESS_SUPPORT_DATA_0032, data,
                            SupportFlags, FilterRangeSupport);

   if (process_class_not_reported(verdict, type)) {
      reason = "not-reported";
   } else {
      /* 支持与拒绝都按共用判定的结论，拒绝时它把原因写进 reason。 */
      d3d12_video_process_pair_check(
         in_format, in_color_space, out_format, out_color_space, width, height,
         in_stereo != (UINT)D3D12DDI_VIDEO_FRAME_STEREO_FORMAT_0020_MONO ||
            out_stereo != (UINT)D3D12DDI_VIDEO_FRAME_STEREO_FORMAT_0020_MONO,
         &reason);
   }

   if (reason != NULL) {
      extra[0] = '\0';
      if (strcmp(reason, "input-format") == 0) {
         snprintf(extra, sizeof extra, " InputFormat=%u", in_format);
      } else if (strcmp(reason, "output-format") == 0) {
         snprintf(extra, sizeof extra, " OutputFormat=%u", out_format);
      } else if (strcmp(reason, "stereo") == 0) {
         snprintf(extra, sizeof extra,
                  " InputStereoFormat=%u OutputStereoFormat=%u", in_stereo,
                  out_stereo);
      } else if (strcmp(reason, "color-space") == 0) {
         if (lut_custom) {
            /* 类 52 的 CUSTOM 输入：输入一侧按复合级的输出空间判，原值仍是
             * CUSTOM。两个取值都写进原因行。 */
            snprintf(extra, sizeof extra,
                     " InputColorSpace=CUSTOM(0xFFFFFFFF) "
                     "InputColorSpace3DLUTOutput=%u OutputColorSpace=%u",
                     in_color_space, out_color_space);
         } else {
            snprintf(extra, sizeof extra,
                     " InputColorSpace=%u OutputColorSpace=%u", in_color_space,
                     out_color_space);
         }
      } else if (strcmp(reason, "size") == 0) {
         snprintf(extra, sizeof extra, " %ux%u", width, height);
      }
      process_unsupported_line(type, reason, extra);
      snprintf(summary, summary_size, "support=0 (%s)", reason);
      return S_OK;
   }

   /* 滤镜范围：逐项向公共层要，支持的项写进回答，其余项保持清零。 */
   for (i = 0; i < (unsigned)D3D12DDI_VIDEO_PROCESS_MAX_FILTERS_0020; ++i) {
      struct VcoreCFilterRange r;

      vcore_c_vp_get_filter_range((UINT)i, &r);
      if (r.supported) {
         data->FilterRangeSupport[i].Minimum = (INT)r.minimum;
         data->FilterRangeSupport[i].Maximum = (INT)r.maximum;
         data->FilterRangeSupport[i].Default = (INT)r.def;
         data->FilterRangeSupport[i].Multiplier = r.multiplier;
      }
   }

   data->SupportFlags = D3D12DDI_VIDEO_PROCESS_SUPPORT_FLAG_0022_SUPPORTED;
   data->ScaleSupport.OutputSizeRange.MaxWidth = D3D12_VIDEO_PROCESS_MAX_SIZE;
   data->ScaleSupport.OutputSizeRange.MaxHeight = D3D12_VIDEO_PROCESS_MAX_SIZE;
   data->ScaleSupport.OutputSizeRange.MinWidth = 1u;
   data->ScaleSupport.OutputSizeRange.MinHeight = 1u;
   data->ScaleSupport.Flags = D3D12DDI_VIDEO_SCALE_SUPPORT_FLAG_0022_NONE;
   data->FeatureSupport =
      D3D12DDI_VIDEO_PROCESS_FEATURE_SUPPORT_FLAG_0020_ALPHA_FILL |
      D3D12DDI_VIDEO_PROCESS_FEATURE_SUPPORT_FLAG_0020_ALPHA_BLENDING |
      D3D12DDI_VIDEO_PROCESS_FEATURE_SUPPORT_FLAG_0020_ROTATION |
      D3D12DDI_VIDEO_PROCESS_FEATURE_SUPPORT_FLAG_0020_FLIP;
   data->DeinterlaceSupport = D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_BOB;
   if (verdict->iep2_available && in_format == (UINT)DXGI_FORMAT_NV12 &&
       width <= 1920u && height <= 1088u) {
      /* 仅当 IEP2 硬件可用、输入为 NV12 且尺寸不超过 1920x1088 时报出
       * CUSTOM；第 5 类与 PROCESS_SUPPORT1 都经此处保持一致。 */
      data->DeinterlaceSupport =
         (D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAGS_0020)(
            (UINT)data->DeinterlaceSupport |
            (UINT)D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_CUSTOM);
   }
   data->FilterSupport =
      D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_BRIGHTNESS |
      D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_CONTRAST |
      D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_HUE |
      D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_SATURATION;
   snprintf(summary, summary_size,
            "support=1 feat=0x%x deint=0x%x filters=0x%x scale=%ux%u %ux%u",
            (unsigned)data->FeatureSupport, (unsigned)data->DeinterlaceSupport,
            (unsigned)data->FilterSupport,
            (unsigned)data->ScaleSupport.OutputSizeRange.MaxWidth,
            (unsigned)data->ScaleSupport.OutputSizeRange.MaxHeight, width,
            height);
   return S_OK;
}

/* 5（PROCESS_SUPPORT）的入口：输入一侧就是应用给的值。 */
static HRESULT
answer_process_support(D3D12DDI_HDEVICE hDrvDevice,
                       const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                       const struct d3d12_video_verdict *verdict,
                       char *summary, size_t summary_size)
{
   return process_support_answer(hDrvDevice, pArgs, verdict, summary,
                                 summary_size, 0);
}

/* 6（PROCESS_MAX_INPUT_STREAMS）：公共层能力里的最大输入路数（kMaxStreams）；
 * 类没报出时答 0。mesa 建处理器时先查这一项（查询回错误码才算致命，答 0 继续）。 */
static HRESULT
answer_process_max_streams(D3D12DDI_HDEVICE hDrvDevice,
                           const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                           const struct d3d12_video_verdict *verdict,
                           char *summary, size_t summary_size)
{
   D3D12DDI_VIDEO_PROCESS_MAX_INPUT_STREAMS_DATA_0020 *data =
      (D3D12DDI_VIDEO_PROCESS_MAX_INPUT_STREAMS_DATA_0020 *)pArgs->pData;
   struct VcoreCVpCaps caps;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   process_class_not_reported(verdict, (unsigned long)pArgs->Type);
   vcore_c_vp_get_caps(&caps);
   data->MaxInputStreams =
      verdict->classes.process_reported ? caps.max_input_streams : 0u;
   snprintf(summary, summary_size, "max-input-streams=%u",
            (unsigned)data->MaxInputStreams);
   return S_OK;
}

/* 7（PROCESS_REFERENCE_INFO）：入参 DeinterlaceMode 含 CUSTOM 位且 IEP2 可用
 * 时过去帧与将来帧都回答 1；其余情形回答 0、0。含 CUSTOM 位而 IEP2 不可用时
 * 写一行去重日志说明原因。入参其余字段（滤波、特性位、帧率与自动处理）不参与
 * 判定，也不改写。 */
static HRESULT
answer_process_reference_info(D3D12DDI_HDEVICE hDrvDevice,
                              const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                              const struct d3d12_video_verdict *verdict,
                              char *summary, size_t summary_size)
{
   D3D12DDI_VIDEO_PROCESS_REFERENCE_INFO_DATA_0020 *data =
      (D3D12DDI_VIDEO_PROCESS_REFERENCE_INFO_DATA_0020 *)pArgs->pData;
   const UINT mode = (UINT)data->DeinterlaceMode;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   if ((mode & (UINT)D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_CUSTOM) !=
       0u) {
      if (verdict->iep2_available) {
         data->PastFrames = 1u;
         data->FutureFrames = 1u;
      } else {
         D3D12_LOG_ONCE(
            "process-ref custom iep2-unavailable",
            "pfnGetCaps(video): Type=7 DeinterlaceMode=0x%x: IEP2 is "
            "unavailable, report PastFrames=0 FutureFrames=0",
            (unsigned)mode);
         data->PastFrames = 0u;
         data->FutureFrames = 0u;
      }
   } else {
      data->PastFrames = 0u;
      data->FutureFrames = 0u;
   }
   snprintf(summary, summary_size, "past=%u future=%u",
            (unsigned)data->PastFrames, (unsigned)data->FutureFrames);
   return S_OK;
}

/* 9（PROCESSOR_SIZE）三版结构的公共视图。WDK 头 d3d12umddi.h 里 _0032 与 _0043
 * 的入参是处理器描述（NodeMask、OutputStream、pInputStreams、NumInputStreams）
 * 一个成员，两版只差 pInputStreams 指向的输入流描述的版本，布局相同；_0072 把这
 * 四段展开，之后加 BOOL Protected。64 位下处理器描述含指针、按 8 字节对齐，以
 * UINT NumInputStreams 结尾，描述末尾有 4 个尾部补齐字节；_0072 的 Protected 正
 * 落在这 4 个字节上，三版同大小，DataSize 分不出版本。版本按设备
 * 启用的视频扩展特性版本认：头文件把 _0072 登记在 0072_0 一节，早于它的版本传
 * _0032（0032_0～0041_1）或 _0043（0043_0～0063_0）。旧版的补齐字节调用方不一定
 * 清零，按旧版答时不读 Protected，按不受保护处理（video_caps_struct_before_0072）。
 * 32 位下指针是 4 字节，处理器描述按 4 字节对齐、没有尾部补齐字节，_0032 与
 * _0043 的两个 UINT64 出参紧接在描述之后、整块比 _0072 小 8 字节，DataSize
 * 分得出版本，这两版另走下面函数开头的一支，本视图只对应 _0072。 */
typedef struct d3d12_video_processor_size_view {
   UINT NodeMask;
   D3D12DDI_VIDEO_PROCESS_OUTPUT_STREAM_DESC_0032 OutputStream;
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 *pInputStreams;
   UINT NumInputStreams;
   BOOL Protected;
   UINT64 MemoryPoolL0Size;
   UINT64 MemoryPoolL1Size;
} d3d12_video_processor_size_view;

_Static_assert(sizeof(d3d12_video_processor_size_view) ==
                  sizeof(D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0072),
               "the common view matches the _0072 PROCESSOR_SIZE struct");
_Static_assert(sizeof(D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0032) ==
                  sizeof(D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0043),
               "the _0032 and _0043 PROCESSOR_SIZE structs are the same size");
#if !defined(_M_IX86)
/* 64 位：_0072 的 Protected 紧接在旧版处理器描述的 NumInputStreams 之后，占住
 * 描述末尾的 4 个尾部补齐字节（Protected 之后正好是描述的结尾）；三版的 L0 同
 * 偏移。 */
_Static_assert(offsetof(d3d12_video_processor_size_view, Protected) ==
                     offsetof(D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0032,
                              NumInputStreams) +
                        sizeof(UINT) &&
                  offsetof(d3d12_video_processor_size_view, Protected) ==
                     offsetof(D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0043,
                              NumInputStreams) +
                        sizeof(UINT) &&
                  offsetof(d3d12_video_processor_size_view, Protected) +
                        sizeof(BOOL) ==
                     sizeof(D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0032) &&
                  sizeof(D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0032) ==
                     sizeof(D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0043) &&
                  offsetof(D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0032,
                           MemoryPoolL0Size) ==
                     offsetof(D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0043,
                              MemoryPoolL0Size) &&
                  offsetof(d3d12_video_processor_size_view,
                           MemoryPoolL0Size) ==
                     offsetof(D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0032,
                              MemoryPoolL0Size) &&
                  offsetof(d3d12_video_processor_size_view,
                           MemoryPoolL0Size) ==
                     offsetof(D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0072,
                              MemoryPoolL0Size),
               "on 64-bit Protected of _0072 sits on the tail padding of the "
               "_0032/_0043 processor desc, and L0 has the same offset in all "
               "three versions");
#endif
#if defined(_M_IX86)
/* 32 位下 _0032/_0043 与 _0072 的大小必须不同：下面的分流按 DataSize 认版本，两版
 * 同大小时整个 _0072 会被静默当成 _0032 读，两个 UINT64 出参写在前移 8 字节的位
 * 置上。64 位下三版同大小，分流只落在一支里，不需要这条。 */
_Static_assert(sizeof(D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0072) !=
                  sizeof(D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0032),
               "on 32-bit the _0072 PROCESSOR_SIZE struct is larger than _0032");
#endif

/* 9（PROCESSOR_SIZE）：处理器对象没有常量块（每帧参数录进命令缓冲），L0 与 L1
 * 都答 d3d12_video_rules.h 的 D3D12_VIDEO_PROCESSOR_CONST_BLOCK_BYTES（本包
 * 0）；Protected 的处理器与受保护资源一样不报，答 0 并写一行原因（旧版
 * _0032/_0043 没有 Protected，按不受保护回答）。NodeMask 只收 0（缺省）与 1
 * （节点 0）。 */
static HRESULT
answer_processor_size(D3D12DDI_HDEVICE hDrvDevice,
                      const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                      const struct d3d12_video_verdict *verdict,
                      char *summary, size_t summary_size)
{
#if defined(_M_IX86)
   /* 32 位下 _0032 与 _0043 的整块比 _0072 小 8 字节、出参前移 8 字节（见上面
    * 视图的注释），按运行时给的 DataSize 分开读写；这一支没有 Protected 一项，
    * 两项 L0、L1 都答常量块大小。 */
   if (pArgs->DataSize == sizeof(D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0032)) {
      D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0032 *const data32 =
         (D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0032 *)pArgs->pData;
      const UINT node_mask32 = data32->VideoProcessorDesc.NodeMask;
      const UINT64 bytes32 = (UINT64)D3D12_VIDEO_PROCESSOR_CONST_BLOCK_BYTES;
      char key32[D3D12_TYPE_KEY_LEN];

      (void)hDrvDevice;
      (void)verdict;
      if (node_mask32 != 0u && node_mask32 != 1u) {
         d3d12_type_key_format(key32, sizeof(key32),
                               (unsigned long)pArgs->Type, ":node");
         D3D12_LOG_ONCE(key32,
                        "pfnGetCaps(video): invalid argument: Type=%lu "
                        "NodeMask=%u, this device answers node 0 only, return "
                        "E_INVALIDARG (0x80070057)",
                        (unsigned long)pArgs->Type, (unsigned)node_mask32);
         return E_INVALIDARG;
      }
      data32->MemoryPoolL0Size = bytes32;
      data32->MemoryPoolL1Size = bytes32;
      snprintf(summary, summary_size, "l0=%llu l1=%llu protected=%d",
               (unsigned long long)data32->MemoryPoolL0Size,
               (unsigned long long)data32->MemoryPoolL1Size, 0);
      return S_OK;
   }
#endif
   d3d12_video_processor_size_view *const data =
      (d3d12_video_processor_size_view *)pArgs->pData;
   const UINT node_mask = data->NodeMask;
   char key[D3D12_TYPE_KEY_LEN];
   UINT64 bytes = (UINT64)D3D12_VIDEO_PROCESSOR_CONST_BLOCK_BYTES;
   int protected_stream;

   (void)verdict;
   if (node_mask != 0u && node_mask != 1u) {
      d3d12_type_key_format(key, sizeof(key),
                            (unsigned long)pArgs->Type, ":node");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps(video): invalid argument: Type=%lu "
                     "NodeMask=%u, this device answers node 0 only, return "
                     "E_INVALIDARG (0x80070057)",
                     (unsigned long)pArgs->Type, (unsigned)node_mask);
      return E_INVALIDARG;
   }
   /* 64 位下旧版 _0032/_0043 在 Protected 的位置上是补齐字节，按启用的版本认出
    * 旧版时不读。 */
   protected_stream =
      !video_caps_struct_before_0072(hDrvDevice, (unsigned long)pArgs->Type) &&
      data->Protected != FALSE;
   if (protected_stream) {
      d3d12_type_key_format(key, sizeof(key),
                            (unsigned long)pArgs->Type, ":protected");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps(video): Type=%lu: protected video processor "
                     "not supported (Protected=1), answer L0=0 L1=0",
                     (unsigned long)pArgs->Type);
   }
   data->MemoryPoolL0Size = bytes;
   data->MemoryPoolL1Size = bytes;
   snprintf(summary, summary_size, "l0=%llu l1=%llu protected=%d",
            (unsigned long long)data->MemoryPoolL0Size,
            (unsigned long long)data->MemoryPoolL1Size, protected_stream);
   return S_OK;
}

/* 29（PROCESS_PROTECTED_RESOURCES）：不支持（SupportFlags = NONE）。第一次查询
 * 写一行。 */
static HRESULT
answer_process_protected(D3D12DDI_HDEVICE hDrvDevice,
                         const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                         const struct d3d12_video_verdict *verdict,
                         char *summary, size_t summary_size)
{
   D3D12DDI_VIDEO_PROCESS_PROTECTED_RESOURCES_DATA_0072 *data =
      (D3D12DDI_VIDEO_PROCESS_PROTECTED_RESOURCES_DATA_0072 *)pArgs->pData;
   char key[D3D12_TYPE_KEY_LEN];

   (void)hDrvDevice;
   (void)verdict;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   data->SupportFlags = D3D12DDI_VIDEO_PROTECTED_RESOURCE_SUPPORT_FLAG_0072_NONE;
   d3d12_type_key_format(key, sizeof(key), (unsigned long)pArgs->Type,
                         ":none");
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): Type=%lu: process protected resources "
                  "not supported (SupportFlags=0)",
                  (unsigned long)pArgs->Type);
   snprintf(summary, summary_size, "%s", "protected=none");
   return S_OK;
}

/* ---- 运动估计 3 类（20、21、30） ---------------------------------------------- */

/* MOTION_ESTIMATOR（20）两版结构的公共头部：NodeIndex 与 InputFormat 在两版里
 * 同偏移，是全部入参；头部之后到结构末尾（DataSize）都是出参（位字段与
 * SizeRange），回答把这一段清零，不按版本写。 */
typedef struct d3d12_video_motion_estimator_head {
   UINT NodeIndex;
   DXGI_FORMAT InputFormat;
} d3d12_video_motion_estimator_head;

_Static_assert(offsetof(D3D12DDI_VIDEO_MOTION_ESTIMATOR_DATA_0053,
                        InputFormat) == 4 &&
                  offsetof(D3D12DDI_VIDEO_MOTION_ESTIMATOR_DATA_0060,
                           InputFormat) == 4 &&
                  offsetof(D3D12DDI_VIDEO_MOTION_ESTIMATOR_DATA_0053,
                           BlockSizeFlags) ==
                     sizeof(d3d12_video_motion_estimator_head) &&
                  offsetof(D3D12DDI_VIDEO_MOTION_ESTIMATOR_DATA_0060,
                           BlockSizeFlags) ==
                     sizeof(d3d12_video_motion_estimator_head),
               "the two MOTION_ESTIMATOR struct versions share the same "
               "head and the outputs follow it");

/* MOTION_ESTIMATOR_SIZE（21）两版结构的公共头部：NodeMask 与 InputFormat 同
 * 偏移；四个池大小出参在两版里同偏移（_0060 少一项 DifferencesMetric，由对齐
 * 补齐），回答只清这四项，不按版本写。 */
typedef struct d3d12_video_motion_estimator_size_head {
   UINT NodeMask;
   DXGI_FORMAT InputFormat;
} d3d12_video_motion_estimator_size_head;

_Static_assert(offsetof(D3D12DDI_VIDEO_MOTION_ESTIMATOR_SIZE_DATA_0053,
                        InputFormat) == 4 &&
                  offsetof(D3D12DDI_VIDEO_MOTION_ESTIMATOR_SIZE_DATA_0060,
                           InputFormat) == 4 &&
                  offsetof(D3D12DDI_VIDEO_MOTION_ESTIMATOR_SIZE_DATA_0053,
                           MotionEstimatorMemoryPoolL0Size) ==
                     offsetof(D3D12DDI_VIDEO_MOTION_ESTIMATOR_SIZE_DATA_0060,
                              MotionEstimatorMemoryPoolL0Size) &&
                  sizeof(D3D12DDI_VIDEO_MOTION_ESTIMATOR_SIZE_DATA_0053) ==
                     sizeof(D3D12DDI_VIDEO_MOTION_ESTIMATOR_SIZE_DATA_0060),
               "the two MOTION_ESTIMATOR_SIZE struct versions share the same "
               "head and the same pool size offsets");

/* 20（MOTION_ESTIMATOR）：不支持（规范第 186、192 行一带：不支持时各位 NONE、
 * SizeRange 全 0）。第一次查询写一行。 */
static HRESULT
answer_motion_estimator(D3D12DDI_HDEVICE hDrvDevice,
                        const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                        const struct d3d12_video_verdict *verdict,
                        char *summary, size_t summary_size)
{
   d3d12_video_motion_estimator_head *const data =
      (d3d12_video_motion_estimator_head *)pArgs->pData;
   char key[D3D12_TYPE_KEY_LEN];

   (void)hDrvDevice;
   (void)verdict;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   memset((char *)pArgs->pData + sizeof(*data), 0,
          pArgs->DataSize - sizeof(*data));
   d3d12_type_key_format(key, sizeof(key), (unsigned long)pArgs->Type,
                         ":none");
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): Type=%lu: motion estimation not "
                  "supported (BlockSizeFlags=0 PrecisionFlags=0 "
                  "DifferencesMetricFlags=0 SizeRange=0)",
                  (unsigned long)pArgs->Type);
   snprintf(summary, summary_size, "%s", "motion-estimator=none");
   return S_OK;
}

/* 21（MOTION_ESTIMATOR_SIZE）：不支持，四个池大小都是 0。NodeMask 只收
 * 0（缺省）与 1（节点 0）。 */
static HRESULT
answer_motion_estimator_size(D3D12DDI_HDEVICE hDrvDevice,
                             const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                             const struct d3d12_video_verdict *verdict,
                             char *summary, size_t summary_size)
{
   d3d12_video_motion_estimator_size_head *const data =
      (d3d12_video_motion_estimator_size_head *)pArgs->pData;
   char key[D3D12_TYPE_KEY_LEN];

   (void)hDrvDevice;
   (void)verdict;
   if (data->NodeMask != 0u && data->NodeMask != 1u) {
      d3d12_type_key_format(key, sizeof(key),
                            (unsigned long)pArgs->Type, ":node");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps(video): invalid argument: Type=%lu "
                     "NodeMask=%u, this device answers node 0 only, return "
                     "E_INVALIDARG (0x80070057)",
                     (unsigned long)pArgs->Type, (unsigned)data->NodeMask);
      return E_INVALIDARG;
   }
   VIDEO_CAPS_CLEAR_OUTPUTS(D3D12DDI_VIDEO_MOTION_ESTIMATOR_SIZE_DATA_0053,
                            pArgs->pData, MotionEstimatorMemoryPoolL0Size,
                            MotionVectorHeapMemoryPoolL1Size);
   d3d12_type_key_format(key, sizeof(key), (unsigned long)pArgs->Type,
                         ":none");
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): Type=%lu: motion estimator size not "
                  "supported (all four pool sizes 0)",
                  (unsigned long)pArgs->Type);
   snprintf(summary, summary_size, "%s", "motion-estimator-size=0");
   return S_OK;
}

/* 30（MOTION_ESTIMATOR_PROTECTED_RESOURCES）：不支持（SupportFlags = NONE）。
 * 第一次查询写一行。 */
static HRESULT
answer_me_protected(D3D12DDI_HDEVICE hDrvDevice,
                    const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                    const struct d3d12_video_verdict *verdict,
                    char *summary, size_t summary_size)
{
   D3D12DDI_VIDEO_MOTION_ESTIMATOR_PROTECTED_RESOURCES_DATA_0072 *data =
      (D3D12DDI_VIDEO_MOTION_ESTIMATOR_PROTECTED_RESOURCES_DATA_0072 *)
         pArgs->pData;
   char key[D3D12_TYPE_KEY_LEN];

   (void)hDrvDevice;
   (void)verdict;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   data->SupportFlags = D3D12DDI_VIDEO_PROTECTED_RESOURCE_SUPPORT_FLAG_0072_NONE;
   d3d12_type_key_format(key, sizeof(key), (unsigned long)pArgs->Type,
                         ":none");
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): Type=%lu: motion estimator protected "
                  "resources not supported (SupportFlags=0)",
                  (unsigned long)pArgs->Type);
   snprintf(summary, summary_size, "%s", "protected=none");
   return S_OK;
}

/* ---- 视频扩展命令 6 类（22～27） ---------------------------------------------- */

/* 22（EXTENSION_COMMAND_COUNT）：0 条（本驱动没有视频扩展命令）。第一次查询
 * 写一行。 */
static HRESULT
answer_ext_cmd_count(D3D12DDI_HDEVICE hDrvDevice,
                     const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                     const struct d3d12_video_verdict *verdict,
                     char *summary, size_t summary_size)
{
   D3D12DDI_VIDEO_EXTENSION_COMMAND_COUNT_DATA_0063 *data =
      (D3D12DDI_VIDEO_EXTENSION_COMMAND_COUNT_DATA_0063 *)pArgs->pData;
   char key[D3D12_TYPE_KEY_LEN];

   (void)hDrvDevice;
   (void)verdict;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   data->CommandCount = 0u;
   d3d12_type_key_format(key, sizeof(key), (unsigned long)pArgs->Type,
                         ":none");
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): Type=%lu: no video extension commands "
                  "(CommandCount=0)",
                  (unsigned long)pArgs->Type);
   snprintf(summary, summary_size, "%s", "ext-commands=0");
   return S_OK;
}

/* 23～27（EXTENSION_COMMANDS、PARAMETER_COUNT、PARAMETERS、CAPS、SIZE）：没有
 * 扩展命令可查，返回 E_INVALIDARG 并写一行原因（同一类型只写第一次）。不写
 * pData：没有回答，调用方的缓冲保持原样。 */
static HRESULT
answer_ext_cmds_unavailable(D3D12DDI_HDEVICE hDrvDevice,
                            const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                            const struct d3d12_video_verdict *verdict,
                            char *summary, size_t summary_size)
{
   char key[D3D12_TYPE_KEY_LEN];

   (void)hDrvDevice;
   (void)verdict;
   d3d12_type_key_format(key, sizeof(key), (unsigned long)pArgs->Type,
                         ":none");
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): Type=%lu DataSize=%u: no video "
                  "extension commands to query (CommandCount is 0), return "
                  "E_INVALIDARG (0x80070057)",
                  (unsigned long)pArgs->Type, (unsigned)pArgs->DataSize);
   snprintf(summary, summary_size, "%s", "no extension commands");
   return E_INVALIDARG;
}

/* ---- 加密会话与内容保护 4 类（13～16） ---------------------------------------- */

/* 13～16（CRYPTO_SESSION_SUPPORT、CONTENT_PROTECTION_SYSTEM_COUNT、
 * CONTENT_PROTECTION_SYSTEM_SUPPORT、CRYPTO_SESSION_TRANSFORM_SUPPORT）：本
 * 驱动不报内容保护特性（扩展特性登记表没有
 * D3D12DDI_FEATURE_0030_CONTENT_PROTECTION_RESOURCES），收到时返回 E_INVALIDARG
 * 并写一行原因（同一类型只写第一次）。不写 pData。 */
static HRESULT
answer_crypto_unavailable(D3D12DDI_HDEVICE hDrvDevice,
                          const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                          const struct d3d12_video_verdict *verdict,
                          char *summary, size_t summary_size)
{
   char key[D3D12_TYPE_KEY_LEN];

   (void)hDrvDevice;
   (void)verdict;
   d3d12_type_key_format(key, sizeof(key), (unsigned long)pArgs->Type,
                         ":none");
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): Type=%lu DataSize=%u: content "
                  "protection not reported (the extended feature table has "
                  "no CONTENT_PROTECTION row), return E_INVALIDARG "
                  "(0x80070057)",
                  (unsigned long)pArgs->Type, (unsigned)pArgs->DataSize);
   snprintf(summary, summary_size, "%s", "content protection not reported");
   return E_INVALIDARG;
}

/* ---- 架构 1 类（46） ----------------------------------------------------------- */

/* 46（ARCHITECTURE）：虽然视频单元经 IOMMU 访问内存、硬件总线无 CPU 缓存监听，
 * 但本驱动内核（driver/gem.c）将包括 READBACK / WRITE_BACK 在内的全部 CPU 可见
 * 堆均以写合并（MmWriteCombined、无 CPU 缓存）映射，CPU 读回不经缓存、不存在脏
 * 缓存行风险（与 D3D12Core.dll 对 x64 进程直接写入 IOCoherent = TRUE 同一安全
 * 前提）；另一方面 Chromium/Edge 的 D3D12VideoEncoderWrapper 将码流与解析元数据
 * 缓冲直接建在 D3D12_HEAP_TYPE_READBACK 堆上，在原生 ARM64 进程下若本项返回
 * FALSE，D3D12Core.dll 会在 EncodeFrame / ResolveEncoderOutputMetadata 校验里以
 * E_INVALIDARG 拒收并令命令列表 Close() 失败（D3D12VEA error 32）。三个架构实体
 * 均返回 IOCoherent = TRUE；将来若内核对 READBACK / WRITE_BACK 启用真正的 CPU
 * 可缓存映射，须同步补齐缓存维护或回退本项。首次查询输出一行日志。 */
static HRESULT
answer_architecture(D3D12DDI_HDEVICE hDrvDevice,
                    const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                    const struct d3d12_video_verdict *verdict,
                    char *summary, size_t summary_size)
{
   D3D12DDICAPS_TYPE_VIDEO_ARCHITECTURE_DATA_0098 *data =
      (D3D12DDICAPS_TYPE_VIDEO_ARCHITECTURE_DATA_0098 *)pArgs->pData;
   char key[D3D12_TYPE_KEY_LEN];

   (void)hDrvDevice;
   (void)verdict;
   data->IOCoherent = TRUE;
   d3d12_type_key_format(key, sizeof(key), (unsigned long)pArgs->Type,
                         ":io-coherent");
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): Type=%lu: architecture IOCoherent="
                  "TRUE (all CPU-visible heaps are mapped write-combined)",
                  (unsigned long)pArgs->Type);
   snprintf(summary, summary_size, "%s", "io-coherent=1");
   return S_OK;
}

/* ---- 编码 15 类（31～45） ----------------------------------------------------- */

/* 编码库 venc_d3d12.h 的取值常量与 WDK 头的枚举逐项相等：库在没有 WDK 头的档
 * （编码探针、普通单测档）里也要编，枚举值在库里另定，两边由这里的编译期断言
 * 锁住（编码实现包同样断言）。 */
_Static_assert((int)D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_MAIN ==
                  (int)VENC_D3D12_H264_PROFILE_MAIN,
               "H.264 profile values match the encoder library");
_Static_assert((int)D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH ==
                  (int)VENC_D3D12_H264_PROFILE_HIGH,
               "H.264 profile values match the encoder library");
_Static_assert((int)D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH_10 ==
                  (int)VENC_D3D12_H264_PROFILE_HIGH_10,
               "H.264 profile values match the encoder library");
_Static_assert((int)D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080_MAIN ==
                  (int)VENC_D3D12_HEVC_PROFILE_MAIN,
               "HEVC profile values match the encoder library");
_Static_assert((int)D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080_MAIN10 ==
                  (int)VENC_D3D12_HEVC_PROFILE_MAIN10,
               "HEVC profile values match the encoder library");
_Static_assert((int)D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_1 ==
                  (int)VENC_D3D12_H264_LEVEL_1 &&
                  (int)D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_52 ==
                     (int)VENC_D3D12_H264_LEVEL_52,
               "H.264 level values match the encoder library");
_Static_assert((int)D3D12DDI_VIDEO_ENCODER_LEVELS_HEVC_0080_1 ==
                  (int)VENC_D3D12_HEVC_LEVEL_1 &&
                  (int)D3D12DDI_VIDEO_ENCODER_LEVELS_HEVC_0080_6 ==
                     (int)VENC_D3D12_HEVC_LEVEL_6,
               "HEVC level values match the encoder library");
_Static_assert((int)D3D12DDI_VIDEO_ENCODER_TIER_HEVC_0080_MAIN ==
                  (int)VENC_D3D12_HEVC_TIER_MAIN,
               "HEVC tier values match the encoder library");
_Static_assert((int)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_ABSOLUTE_QP_MAP ==
                     (int)VENC_D3D12_RC_ABSOLUTE_QP_MAP &&
                  (int)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CQP ==
                     (int)VENC_D3D12_RC_CQP &&
                  (int)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CBR ==
                     (int)VENC_D3D12_RC_CBR &&
                  (int)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_VBR ==
                     (int)VENC_D3D12_RC_VBR &&
                  (int)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_QVBR ==
                     (int)VENC_D3D12_RC_QVBR,
               "rate control mode values match the encoder library");
_Static_assert((int)D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080_FULL_FRAME ==
                  (int)VENC_D3D12_SUBREGION_FULL_FRAME,
               "subregion layout values match the encoder library");
_Static_assert((int)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0080_CUSIZE_8x8 ==
                     (int)VENC_D3D12_HEVC_CU_8X8 &&
                  (int)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0080_CUSIZE_64x64 ==
                     (int)VENC_D3D12_HEVC_CU_64X64 &&
                  (int)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_TUSIZE_0082_0_4x4 ==
                     (int)VENC_D3D12_HEVC_TU_4X4 &&
                  (int)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_TUSIZE_0082_0_32x32 ==
                     (int)VENC_D3D12_HEVC_TU_32X32,
               "HEVC CU/TU values match the encoder library");
_Static_assert((int)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_FLAG_USE_CONSTRAINED_INTRAPREDICTION_0080 ==
                     (int)VENC_D3D12_H264_FLAG_CONSTRAINED_INTRAPREDICTION &&
                  (int)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_FLAG_USE_ADAPTIVE_8x8_TRANSFORM_0080 ==
                     (int)VENC_D3D12_H264_FLAG_ADAPTIVE_8X8_TRANSFORM &&
                  (int)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_FLAG_ENABLE_CABAC_ENCODING_0080 ==
                     (int)VENC_D3D12_H264_FLAG_CABAC_ENCODING,
               "H.264 configuration flag values match the encoder library");
_Static_assert(D3D12_VIDEO_ENC_CODEC_H264 ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264 &&
               D3D12_VIDEO_ENC_CODEC_HEVC ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_0080_HEVC,
               "codec values match the encoder library");
_Static_assert(D3D12_VIDEO_ENC_FORMAT_NV12 == (unsigned)DXGI_FORMAT_NV12 &&
               D3D12_VIDEO_ENC_INTRA_REFRESH_NONE ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_NONE_0080,
               "NV12 format and intra refresh values match the DDI");
_Static_assert(D3D12_VIDEO_ENC_RC_FLAG_QP_RANGE ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_ENABLE_QP_RANGE &&
               D3D12_VIDEO_ENC_RC_FLAG_INITIAL_QP ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_ENABLE_INITIAL_QP &&
               D3D12_VIDEO_ENC_RC_FLAG_DELTA_QP ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_ENABLE_DELTA_QP,
               "rate control flag values match the DDI");
_Static_assert(D3D12_VIDEO_ENC_SUPPORT_OK_0082 ==
                  ((unsigned)D3D12DDI_VIDEO_ENCODER_SUPPORT_FLAG_0082_0_GENERAL_SUPPORT_OK |
                   (unsigned)D3D12DDI_VIDEO_ENCODER_SUPPORT_FLAG_0082_0_RATE_CONTROL_RECONFIGURATION_AVAILABLE |
                   (unsigned)D3D12DDI_VIDEO_ENCODER_SUPPORT_FLAG_0082_0_RATE_CONTROL_DELTA_QP_AVAILABLE |
                   (unsigned)D3D12DDI_VIDEO_ENCODER_SUPPORT_FLAG_0082_0_RATE_CONTROL_ADJUSTABLE_QP_RANGE_AVAILABLE |
                   (unsigned)D3D12DDI_VIDEO_ENCODER_SUPPORT_FLAG_0082_0_RATE_CONTROL_INITIAL_QP_AVAILABLE) &&
               D3D12_VIDEO_ENC_SUPPORT_OK_0080 ==
                  ((unsigned)D3D12DDI_VIDEO_ENCODER_SUPPORT_FLAG_0080_GENERAL_SUPPORT_OK |
                   (unsigned)D3D12DDI_VIDEO_ENCODER_SUPPORT_FLAG_0080_RATE_CONTROL_RECONFIGURATION_AVAILABLE |
                   (unsigned)D3D12DDI_VIDEO_ENCODER_SUPPORT_FLAG_0080_2_RATE_CONTROL_DELTA_QP_AVAILABLE),
               "encoder support flag masks match the DDI");
_Static_assert(D3D12_VIDEO_ENC_SUPPORT_DELTA_QP ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_SUPPORT_FLAG_0082_0_RATE_CONTROL_DELTA_QP_AVAILABLE &&
               D3D12_VIDEO_ENC_QPMAP_MIN_VIDEO_VERSION ==
                  (unsigned)D3D12DDI_FEATURE_VERSION_VIDEO_0110_0 &&
               D3D12_VIDEO_ENC_ABS_QPMAP_PARAMS_BYTES ==
                  sizeof(D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_ABSOLUTE_QP_MAP_0096),
               "QP map support bit, minimum video feature version and "
               "absolute QP map parameter size match the DDI");
_Static_assert(D3D12_VIDEO_ENC_VALID_CODEC ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAG_0082_0_CODEC_NOT_SUPPORTED &&
               D3D12_VIDEO_ENC_VALID_PROFILE ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAG_0080_PROFILE_NOT_SUPPORTED &&
               D3D12_VIDEO_ENC_VALID_LEVEL ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAG_0080_LEVEL_NOT_SUPPORTED &&
               D3D12_VIDEO_ENC_VALID_FORMAT ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAG_0082_0_INPUT_FORMAT_NOT_SUPPORTED &&
               D3D12_VIDEO_ENC_VALID_CONFIG ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAG_0082_0_CODEC_CONFIGURATION_NOT_SUPPORTED &&
               D3D12_VIDEO_ENC_VALID_RC_MODE ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAG_0082_0_RATE_CONTROL_MODE_NOT_SUPPORTED &&
               D3D12_VIDEO_ENC_VALID_RC_CONFIG ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAG_0082_0_RATE_CONTROL_CONFIGURATION_NOT_SUPPORTED &&
               D3D12_VIDEO_ENC_VALID_INTRA_REFRESH ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAG_0082_0_INTRA_REFRESH_MODE_NOT_SUPPORTED &&
               D3D12_VIDEO_ENC_VALID_SUBREGION_MODE ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAG_0082_0_SUBREGION_LAYOUT_MODE_NOT_SUPPORTED &&
               D3D12_VIDEO_ENC_VALID_RESOLUTION ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAG_0082_0_RESOLUTION_NOT_SUPPORTED_IN_LIST &&
               D3D12_VIDEO_ENC_VALID_GOP ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAG_0082_0_GOP_STRUCTURE_NOT_SUPPORTED &&
               D3D12_VIDEO_ENC_VALID_TARGET_MISMATCH ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAG_0080_SUGGESTED_TARGET_PROFILE_OR_LEVEL_MISMATCH,
               "encoder validation flag values match the DDI");

/* 规则头的分辨率项与 DDI 的分辨率描述同布局，综合查询直接把 DDI 清单交给规则头。 */
_Static_assert(sizeof(struct d3d12_video_enc_resolution) ==
                     sizeof(D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080) &&
                  offsetof(struct d3d12_video_enc_resolution, width) ==
                     offsetof(D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080,
                              Width) &&
                  offsetof(struct d3d12_video_enc_resolution, height) ==
                     offsetof(D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080,
                              Height),
               "the rules resolution entry has the DDI resolution layout");

/* 编码回答"不支持"的原因行：对象是类型、原因短词与行尾的取值文字（可为空
 * 串），同一类型与原因只写第一次。类没报出的原因短词与各类相同（not-
 * reported），由 encode_codec_reason 统一给。 */
static void
encode_unsupported_line(unsigned long type, const char *reason,
                        const char *extra)
{
   char key[96];

   snprintf(key, sizeof key, "encode %lu %s", type, reason);
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): Type=%lu: encode query not supported "
                  "(%s)%s",
                  type, reason, extra ? extra : "");
}

/* 编码类没报出（三类判定 encode_reported 为假）的原因行：整个类只写第一次。
 * 返回 1 表示没报出（调用方按"不支持"回答）。 */
static int
encode_class_not_reported(const struct d3d12_video_verdict *verdict,
                          unsigned long type)
{
   char key[D3D12_TYPE_KEY_LEN];

   if (verdict->classes.encode_reported)
      return 0;
   d3d12_type_key_format(key, sizeof(key), type, ":not-reported");
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): Type=%lu: video encode not reported "
                  "(the class verdict is encode=0), answer not supported",
                  type);
   return 1;
}

static const char *
encode_codec_reason(const struct d3d12_video_verdict *verdict, unsigned codec)
{
   return d3d12_video_enc_rule_codec(verdict->classes.encode_reported,
                                     verdict->enc_h264_on,
                                     verdict->enc_hevc_on, codec);
}

/* PROFILE_DESC_0080_2 的 profile 枚举值：按编码标准取指针所指的值。标准不在
 * 两种里、指针为空或 DataSize 不等于该标准 profile 的大小返回 -1。 */
static int
encode_profile_value(unsigned codec,
                     const D3D12DDI_VIDEO_ENCODER_PROFILE_DESC_0080_2 *desc)
{
   if (codec == D3D12_VIDEO_ENC_CODEC_H264) {
      if (desc->DataSize != sizeof(D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080) ||
          desc->pH264Profile == NULL)
         return -1;
      return (int)*desc->pH264Profile;
   }
   if (codec == D3D12_VIDEO_ENC_CODEC_HEVC) {
      if (desc->DataSize != sizeof(D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080) ||
          desc->pHEVCProfile == NULL)
         return -1;
      return (int)*desc->pHEVCProfile;
   }
   return -1;
}

/* LEVEL_SETTING_0080_2 的读数：H.264 项是 4 字节的枚举，HEVC 项是 8 字节的
 * {Level, Tier}。返回 0 并写 level 与 tier（H.264 的 tier 写 0），标准不在两种
 * 里、指针为空或 DataSize 不符返回 -1。 */
static int
encode_level_read(unsigned codec,
                  const D3D12DDI_VIDEO_ENCODER_LEVEL_SETTING_0080_2 *setting,
                  unsigned *level, unsigned *tier)
{
   *level = 0;
   *tier = 0;
   if (codec == D3D12_VIDEO_ENC_CODEC_H264) {
      if (setting->DataSize !=
              sizeof(D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080) ||
          setting->pH264LevelSetting == NULL)
         return -1;
      *level = (unsigned)*setting->pH264LevelSetting;
      return 0;
   }
   if (codec == D3D12_VIDEO_ENC_CODEC_HEVC) {
      if (setting->DataSize !=
              sizeof(
                 D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080) ||
          setting->pHEVCLevelSetting == NULL)
         return -1;
      *level = (unsigned)setting->pHEVCLevelSetting->Level;
      *tier = (unsigned)setting->pHEVCLevelSetting->Tier;
      return 0;
   }
   return -1;
}

/* LEVEL_SETTING_0080_2 的写法：经调用方指着的存储写 level 与 tier（调用方在
 * 查询前把指针与 DataSize 装好，回答不改这两项，只经指针写值）。标准不在两种
 * 里、指针为空或 DataSize 不符返回 -1，写成功返回 0。 */
static int
encode_level_write(unsigned codec,
                   D3D12DDI_VIDEO_ENCODER_LEVEL_SETTING_0080_2 *setting,
                   unsigned level, unsigned tier)
{
   void *ptr = setting->pH264LevelSetting;
   UINT size = setting->DataSize;

   if (codec == D3D12_VIDEO_ENC_CODEC_H264) {
      if (size != sizeof(D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080) ||
          ptr == NULL)
         return -1;
      *(D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 *)ptr =
         (D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080)level;
      return 0;
   }
   if (codec == D3D12_VIDEO_ENC_CODEC_HEVC) {
      D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080 *hevc;

      if (size !=
              sizeof(D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080) ||
          ptr == NULL)
         return -1;
      hevc = (D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080 *)ptr;
      hevc->Level = (D3D12DDI_VIDEO_ENCODER_LEVELS_HEVC_0080)level;
      hevc->Tier = (D3D12DDI_VIDEO_ENCODER_TIER_HEVC_0080)tier;
      return 0;
   }
   return -1;
}

/* 从 D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_0080_2 抽取码率参数；返回模式对应的
 * ConfigParams 描述（非空指针与结构大小）是否相符。ABSOLUTE_QP_MAP 没有常数 QP，
 * 参数描述按 d3d12_video_enc_rule_abs_qpmap_params 判（与录制同一条规则）。 */
static int
encode_rc_extract(const D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_0080_2 *src,
                  struct d3d12_video_enc_cmd_rc *dst)
{
   memset(dst, 0, sizeof(*dst));
   dst->mode = (unsigned)src->Mode;
   dst->flags = (unsigned)src->Flags;
   dst->config_bytes = src->ConfigParams.DataSize;
   dst->frame_rate_numerator = src->TargetFrameRate.Numerator;
   dst->frame_rate_denominator = src->TargetFrameRate.Denominator;

   switch (dst->mode) {
   case VENC_D3D12_RC_ABSOLUTE_QP_MAP:
      return d3d12_video_enc_rule_abs_qpmap_params(
         dst->config_bytes,
         src->ConfigParams.pConfiguration_AbsoluteQPMap != NULL);
   case VENC_D3D12_RC_CQP: {
      const D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CQP_0080 *cqp =
         src->ConfigParams.pConfiguration_CQP;

      if (cqp == NULL || src->ConfigParams.DataSize != sizeof(*cqp))
         return 0;
      dst->cqp_intra = cqp->ConstantQP_FullIntracodedFrame;
      dst->cqp_inter = cqp->ConstantQP_InterPredictedFrame_PrevRefOnly;
      dst->cqp_bidir = cqp->ConstantQP_InterPredictedFrame_BiDirectionalRef;
      return 1;
   }
   case VENC_D3D12_RC_CBR: {
      const D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CBR_0080 *cbr =
         src->ConfigParams.pConfiguration_CBR;

      if (cbr == NULL || src->ConfigParams.DataSize != sizeof(*cbr))
         return 0;
      dst->initial_qp = cbr->InitialQP;
      dst->min_qp = cbr->MinQP;
      dst->max_qp = cbr->MaxQP;
      dst->max_frame_bits = cbr->MaxFrameBitSize;
      dst->target_bit_rate = cbr->TargetBitRate;
      dst->vbv_capacity = cbr->VBVCapacity;
      dst->initial_vbv_fullness = cbr->InitialVBVFullness;
      return 1;
   }
   case VENC_D3D12_RC_VBR: {
      const D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_VBR_0080 *vbr =
         src->ConfigParams.pConfiguration_VBR;

      if (vbr == NULL || src->ConfigParams.DataSize != sizeof(*vbr))
         return 0;
      dst->initial_qp = vbr->InitialQP;
      dst->min_qp = vbr->MinQP;
      dst->max_qp = vbr->MaxQP;
      dst->max_frame_bits = vbr->MaxFrameBitSize;
      dst->target_bit_rate = vbr->TargetAvgBitRate;
      dst->peak_bit_rate = vbr->PeakBitRate;
      dst->vbv_capacity = vbr->VBVCapacity;
      dst->initial_vbv_fullness = vbr->InitialVBVFullness;
      return 1;
   }
   default:
      return 0;
   }
}

/* 31（ENCODER_CODEC）：类报出且该标准的开关开才支持；H.264 与 HEVC 之外的标
 * 准（AV1 等）不支持。 */
static HRESULT
answer_encoder_codec(D3D12DDI_HDEVICE hDrvDevice,
                     const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                     const struct d3d12_video_verdict *verdict,
                     char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_CODEC_DATA_0080 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_CODEC_DATA_0080 *)pArgs->pData;
   const unsigned codec = (unsigned)data->Codec;
   char extra[96];
   const char *reason;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   data->IsSupported = FALSE;

   reason = encode_codec_reason(verdict, codec);
   (void)encode_class_not_reported(verdict, (unsigned long)pArgs->Type);
   if (reason != NULL) {
      snprintf(extra, sizeof extra, " Codec=%u", codec);
      encode_unsupported_line((unsigned long)pArgs->Type, reason, extra);
      snprintf(summary, summary_size, "codec=%u support=0 (%s)", codec,
               reason);
      return S_OK;
   }
   data->IsSupported = TRUE;
   snprintf(summary, summary_size, "codec=%u support=1", codec);
   return S_OK;
}

/* 32（ENCODER_PROFILE_LEVEL）：profile 经规则纯函数核对；支持时向调用方指向的
 * 存储写入最小与最大的 level（H.264 枚举 0～16，HEVC 枚举 0～10 且 tier MAIN）。
 * 不支持的档次返回 S_OK 且填写 IsSupported=FALSE，Min/MaxSupportedLevel 的描述按
 * 调用方原值保留。 */
static HRESULT
answer_encoder_profile_level(D3D12DDI_HDEVICE hDrvDevice,
                             const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                             const struct d3d12_video_verdict *verdict,
                             char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_PROFILE_LEVEL_DATA_0080_2 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_PROFILE_LEVEL_DATA_0080_2 *)pArgs->pData;
   D3D12DDI_VIDEO_ENCODER_LEVEL_SETTING_0080_2 *const minlvl =
      &data->MinSupportedLevel;
   D3D12DDI_VIDEO_ENCODER_LEVEL_SETTING_0080_2 *const maxlvl =
      &data->MaxSupportedLevel;
   const unsigned codec = (unsigned)data->Codec;
   const int profile = encode_profile_value(codec, &data->Profile);
   const int is_h264 = codec == D3D12_VIDEO_ENC_CODEC_H264;
   const unsigned min_level = is_h264 ? (unsigned)VENC_D3D12_H264_LEVEL_1
                                      : (unsigned)VENC_D3D12_HEVC_LEVEL_1;
   const unsigned max_level = is_h264 ? D3D12_VIDEO_ENC_H264_LEVEL_MAX
                                      : D3D12_VIDEO_ENC_HEVC_LEVEL_MAX;
   char extra[96];
   const char *reason;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   data->IsSupported = FALSE;

   reason = encode_codec_reason(verdict, codec);
   (void)encode_class_not_reported(verdict, (unsigned long)pArgs->Type);
   if (reason == NULL && !d3d12_video_enc_rule_profile(codec, profile, NULL))
      reason = "profile";
   if (reason == NULL &&
       (encode_level_write(codec, minlvl, min_level, 0u) != 0 ||
        encode_level_write(codec, maxlvl, max_level,
                           (unsigned)VENC_D3D12_HEVC_TIER_MAIN) != 0))
      reason = "level";
   if (reason != NULL) {
      snprintf(extra, sizeof extra, " Codec=%u Profile=%d", codec, profile);
      encode_unsupported_line((unsigned long)pArgs->Type, reason, extra);
      (void)encode_level_write(codec, minlvl, min_level, 0u);
      (void)encode_level_write(codec, maxlvl, max_level,
                               (unsigned)VENC_D3D12_HEVC_TIER_MAIN);
      snprintf(summary, summary_size, "profile-level support=0 (%s)", reason);
      return S_OK;
   }
   data->IsSupported = TRUE;
   snprintf(summary, summary_size, "profile=%d support=1", profile);
   return S_OK;
}

/* 本驱动报的分辨率比例项数：分辨率范围是一段连续区间，不按比例分段。第 33 类
 * 回答这个数，第 34 类只收与它相等的 ResolutionRatiosCount。 */
#define D3D12_VIDEO_ENC_RESOLUTION_RATIOS_COUNT 0u

/* 33（ENCODER_OUTPUT_RESOLUTION_RATIOS_COUNT）：D3D12_VIDEO_ENC_RESOLUTION_
 * RATIOS_COUNT（0）项。 */
static HRESULT
answer_encoder_ratios_count(D3D12DDI_HDEVICE hDrvDevice,
                            const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                            const struct d3d12_video_verdict *verdict,
                            char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_OUTPUT_RESOLUTION_RATIOS_COUNT_DATA_0080_2 *
      data =
      (D3D12DDICAPS_VIDEO_ENCODER_OUTPUT_RESOLUTION_RATIOS_COUNT_DATA_0080_2 *)
         pArgs->pData;
   const unsigned codec = (unsigned)data->Codec;
   char extra[96];
   const char *reason;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   data->ResolutionRatiosCount = D3D12_VIDEO_ENC_RESOLUTION_RATIOS_COUNT;

   reason = encode_codec_reason(verdict, codec);
   (void)encode_class_not_reported(verdict, (unsigned long)pArgs->Type);
   if (reason != NULL) {
      snprintf(extra, sizeof extra, " Codec=%u", codec);
      encode_unsupported_line((unsigned long)pArgs->Type, reason, extra);
   }
   snprintf(summary, summary_size, "ratios=%u codec=%u (%s)",
            D3D12_VIDEO_ENC_RESOLUTION_RATIOS_COUNT, codec,
            reason ? reason : "supported");
   return S_OK;
}

/* 34（ENCODER_OUTPUT_RESOLUTION）：分辨率范围答库布局检查的同一组上下界
 * （64×64～4096×2304），宽高的倍数要求是 2。ResolutionRatiosCount 是入参，编码
 * 规范要求它等于第 33 类回答的项数（本驱动 0 项）；不等时返回 E_INVALIDARG，不写
 * 任何出参，也不写 pResolutionRatios 指着的数组。 */
static HRESULT
answer_encoder_output_resolution(D3D12DDI_HDEVICE hDrvDevice,
                                 const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                                 const struct d3d12_video_verdict *verdict,
                                 char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_OUTPUT_RESOLUTION_DATA_0080_2 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_OUTPUT_RESOLUTION_DATA_0080_2 *)pArgs->pData;
   const unsigned codec = (unsigned)data->Codec;
   const UINT count = data->ResolutionRatiosCount;
   char key[D3D12_TYPE_KEY_LEN], extra[96];
   const char *reason;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   if (count != D3D12_VIDEO_ENC_RESOLUTION_RATIOS_COUNT) {
      d3d12_type_key_format(key, sizeof(key), (unsigned long)pArgs->Type,
                            ":ratios-count");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps(video): invalid argument: Type=%lu Codec=%u "
                     "ResolutionRatiosCount=%u, Type 33 answers %u ratios and "
                     "the two counts must match, return E_INVALIDARG "
                     "(0x80070057)",
                     (unsigned long)pArgs->Type, codec, (unsigned)count,
                     D3D12_VIDEO_ENC_RESOLUTION_RATIOS_COUNT);
      snprintf(summary, summary_size, "resolution ratios count %u invalid",
               (unsigned)count);
      return E_INVALIDARG;
   }
   VIDEO_CAPS_CLEAR_OUTPUTS(
      D3D12DDICAPS_VIDEO_ENCODER_OUTPUT_RESOLUTION_DATA_0080_2, data,
      IsSupported, ResolutionHeightMultipleRequirement);

   reason = encode_codec_reason(verdict, codec);
   (void)encode_class_not_reported(verdict, (unsigned long)pArgs->Type);
   if (reason != NULL) {
      snprintf(extra, sizeof extra, " Codec=%u", codec);
      encode_unsupported_line((unsigned long)pArgs->Type, reason, extra);
      snprintf(summary, summary_size, "resolution support=0 (%s)", reason);
      return S_OK;
   }
   data->IsSupported = TRUE;
   data->MinResolutionSupported.Width = VENC_H264_MIN_DIM;
   data->MinResolutionSupported.Height = VENC_H264_MIN_DIM;
   data->MaxResolutionSupported.Width = VENC_H264_MAX_WIDTH;
   data->MaxResolutionSupported.Height = VENC_H264_MAX_HEIGHT;
   data->ResolutionWidthMultipleRequirement = 2u;
   data->ResolutionHeightMultipleRequirement = 2u;
   snprintf(summary, summary_size,
            "resolution %ux%u..%ux%u multiple 2",
            (unsigned)data->MinResolutionSupported.Width,
            (unsigned)data->MinResolutionSupported.Height,
            (unsigned)data->MaxResolutionSupported.Width,
            (unsigned)data->MaxResolutionSupported.Height);
   return S_OK;
}

/* 35（ENCODER_INPUT_FORMAT）：仅接受 NV12。 */
static HRESULT
answer_encoder_input_format(D3D12DDI_HDEVICE hDrvDevice,
                            const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                            const struct d3d12_video_verdict *verdict,
                            char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_INPUT_FORMAT_DATA_0080_2 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_INPUT_FORMAT_DATA_0080_2 *)pArgs->pData;
   const unsigned codec = (unsigned)data->Codec;
   const int profile = encode_profile_value(codec, &data->Profile);
   const UINT format = (UINT)data->Format;
   char extra[96];
   const char *reason;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   data->IsSupported = FALSE;

   reason = encode_codec_reason(verdict, codec);
   (void)encode_class_not_reported(verdict, (unsigned long)pArgs->Type);
   if (reason == NULL && !d3d12_video_enc_rule_profile(codec, profile, NULL))
      reason = "profile";
   if (reason == NULL && !d3d12_video_enc_rule_input_format(format))
      reason = "format";
   if (reason != NULL) {
      snprintf(extra, sizeof extra, " Codec=%u Format=%u", codec, format);
      encode_unsupported_line((unsigned long)pArgs->Type, reason, extra);
      snprintf(summary, summary_size, "input-format support=0 (%s)", reason);
      return S_OK;
   }
   data->IsSupported = TRUE;
   snprintf(summary, summary_size, "input-format=%u support=1", format);
   return S_OK;
}

/* 36（ENCODER_RATE_CONTROL_MODE）：经 d3d12_video_enc_rule_rc_mode 判；
 * ABSOLUTE_QP_MAP 另按 d3d12_video_enc_rule_qpmap_usable 判，QP 图不能经运行时交到
 * 驱动时回不支持，原因行写出启用的视频特性版本与界限。 */
static HRESULT
answer_encoder_rc_mode(D3D12DDI_HDEVICE hDrvDevice,
                       const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                       const struct d3d12_video_verdict *verdict,
                       char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_RATE_CONTROL_MODE_DATA_0080 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_RATE_CONTROL_MODE_DATA_0080 *)pArgs->pData;
   const unsigned codec = (unsigned)data->Codec;
   const unsigned mode = (unsigned)data->RateControlMode;
   char extra[160];
   const char *reason;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   data->IsSupported = FALSE;

   reason = encode_codec_reason(verdict, codec);
   (void)encode_class_not_reported(verdict, (unsigned long)pArgs->Type);
   if (reason == NULL && !d3d12_video_enc_rule_rc_mode(mode, NULL))
      reason = "rate-control-mode";
   if (reason == NULL && mode == VENC_D3D12_RC_ABSOLUTE_QP_MAP &&
       !d3d12_video_enc_rule_qpmap_usable(verdict->video_version)) {
      reason = "qp-map-video-version";
      snprintf(extra, sizeof extra,
               " Codec=%u RateControlMode=%u video feature version %u is "
               "below %u, the runtime rejects QP maps before the driver",
               codec, mode, verdict->video_version,
               D3D12_VIDEO_ENC_QPMAP_MIN_VIDEO_VERSION);
      encode_unsupported_line((unsigned long)pArgs->Type, reason, extra);
      snprintf(summary, summary_size, "rc-mode support=0 (%s)", reason);
      return S_OK;
   }
   if (reason != NULL) {
      snprintf(extra, sizeof extra, " Codec=%u RateControlMode=%u", codec,
               mode);
      encode_unsupported_line((unsigned long)pArgs->Type, reason, extra);
      snprintf(summary, summary_size, "rc-mode support=0 (%s)", reason);
      return S_OK;
   }
   data->IsSupported = TRUE;
   snprintf(summary, summary_size, "rc-mode=%u support=1", mode);
   return S_OK;
}

/* 第 37、38 类的 Level 入参核对：编码规范把这两类的 Level 列为要检查的入参。
 * 描述按该标准读得出（encode_level_read），且 level 与 tier 在第 32 类回答的
 * 范围之内时返回 1；判定是 d3d12_video_enc_rule_level，与第 39 类、建堆和综合查询
 * 的目标级别同一份（编码库的级别上限与第 32 类回答的 MaxSupportedLevel 是同一
 * 常量）。通过时返回 NULL；不通过时回原因短词（描述读不出为 "level-desc"，取值
 * 超出范围为 "level"，两种原因分开只写一次），并把对象、字段与取值写进 extra。 */
static const char *
encode_level_input_reason(
   unsigned codec, const D3D12DDI_VIDEO_ENCODER_LEVEL_SETTING_0080_2 *setting,
   char *extra, size_t extra_size)
{
   unsigned level = 0, tier = 0;

   if (encode_level_read(codec, setting, &level, &tier) != 0) {
      snprintf(extra, extra_size,
               " Codec=%u Level desc invalid (DataSize=%u pointer=%s)", codec,
               (unsigned)setting->DataSize,
               setting->pH264LevelSetting != NULL ? "non-NULL" : "NULL");
      return "level-desc";
   }
   if (!d3d12_video_enc_rule_level(codec, level, tier, NULL)) {
      snprintf(extra, extra_size,
               " Codec=%u Level=%u Tier=%u, the supported range is %u..%u "
               "(Type 32)",
               codec, level, tier,
               codec == D3D12_VIDEO_ENC_CODEC_H264
                  ? (unsigned)VENC_D3D12_H264_LEVEL_1
                  : (unsigned)VENC_D3D12_HEVC_LEVEL_1,
               codec == D3D12_VIDEO_ENC_CODEC_H264
                  ? D3D12_VIDEO_ENC_H264_LEVEL_MAX
                  : D3D12_VIDEO_ENC_HEVC_LEVEL_MAX);
      return "level";
   }
   return NULL;
}

/* 37（ENCODER_INTRA_REFRESH_MODE）：先核 codec、profile 与 Level 入参，再按模式
 * 判定，仅接受 NONE。 */
static HRESULT
answer_encoder_intra_refresh(D3D12DDI_HDEVICE hDrvDevice,
                             const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                             const struct d3d12_video_verdict *verdict,
                             char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_INTRA_REFRESH_MODE_DATA_0080_2 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_INTRA_REFRESH_MODE_DATA_0080_2 *)pArgs->pData;
   const unsigned codec = (unsigned)data->Codec;
   const int profile = encode_profile_value(codec, &data->Profile);
   const unsigned mode = (unsigned)data->IntraRefreshMode;
   char extra[128];
   const char *reason;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   data->IsSupported = FALSE;

   snprintf(extra, sizeof extra, " Codec=%u IntraRefreshMode=%u", codec, mode);
   reason = encode_codec_reason(verdict, codec);
   (void)encode_class_not_reported(verdict, (unsigned long)pArgs->Type);
   if (reason == NULL && !d3d12_video_enc_rule_profile(codec, profile, NULL))
      reason = "profile";
   if (reason == NULL)
      reason = encode_level_input_reason(codec, &data->Level, extra,
                                         sizeof extra);
   if (reason == NULL && !d3d12_video_enc_rule_intra_refresh(mode))
      reason = "intra-refresh";
   if (reason != NULL) {
      encode_unsupported_line((unsigned long)pArgs->Type, reason, extra);
      snprintf(summary, summary_size, "intra-refresh support=0 (%s)", reason);
      return S_OK;
   }
   data->IsSupported = TRUE;
   snprintf(summary, summary_size, "intra-refresh=%u support=1", mode);
   return S_OK;
}

/* 38（ENCODER_FRAME_SUBREGION_LAYOUT_MODE）：先核 codec、profile 与 Level 入参，
 * 再按模式判定，仅接受 FULL_FRAME。 */
static HRESULT
answer_encoder_subregion_mode(D3D12DDI_HDEVICE hDrvDevice,
                              const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                              const struct d3d12_video_verdict *verdict,
                              char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_DATA_0080_2 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_DATA_0080_2 *)
         pArgs->pData;
   const unsigned codec = (unsigned)data->Codec;
   const int profile = encode_profile_value(codec, &data->Profile);
   const unsigned mode = (unsigned)data->SubregionMode;
   char extra[128];
   const char *reason;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   data->IsSupported = FALSE;

   snprintf(extra, sizeof extra, " Codec=%u SubregionMode=%u", codec, mode);
   reason = encode_codec_reason(verdict, codec);
   (void)encode_class_not_reported(verdict, (unsigned long)pArgs->Type);
   if (reason == NULL && !d3d12_video_enc_rule_profile(codec, profile, NULL))
      reason = "profile";
   if (reason == NULL)
      reason = encode_level_input_reason(codec, &data->Level, extra,
                                         sizeof extra);
   if (reason == NULL && !d3d12_video_enc_rule_subregion_mode(mode))
      reason = "subregion";
   if (reason != NULL) {
      encode_unsupported_line((unsigned long)pArgs->Type, reason, extra);
      snprintf(summary, summary_size, "subregion support=0 (%s)", reason);
      return S_OK;
   }
   data->IsSupported = TRUE;
   snprintf(summary, summary_size, "subregion=%u support=1", mode);
   return S_OK;
}

/* 39（ENCODER_HEAP_SIZE）：堆描述经 d3d12_video_enc_rule_heap 核对（与
 * pfnCreateVideoEncoderHeap 同一函数、同一结论），通过时 L0 容量取它算出的
 * d3d12_video_enc_heap_bytes（含输入副本面、H.264 POC 类型 2 暂存、16 槽元数据与
 * 临时重建帧区）。HeapDesc 是入参，回答只写 IsSupported 与两个容量，不改 HeapDesc。 */
static HRESULT
answer_encoder_heap_size(D3D12DDI_HDEVICE hDrvDevice,
                         const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                         const struct d3d12_video_verdict *verdict,
                         char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_HEAP_SIZE_DATA_0080_2 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_HEAP_SIZE_DATA_0080_2 *)pArgs->pData;
   const UINT node_mask = data->HeapDesc.NodeMask;
   const unsigned codec = (unsigned)data->HeapDesc.EncodeCodec;
   struct d3d12_video_enc_heap_in in;
   struct d3d12_video_enc_heap_out out;
   char key[D3D12_TYPE_KEY_LEN], extra[160];
   const char *reason = NULL;

   (void)hDrvDevice;
   if (node_mask != 0u && node_mask != 1u) {
      d3d12_type_key_format(key, sizeof(key),
                            (unsigned long)pArgs->Type, ":node");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps(video): invalid argument: Type=%lu "
                     "NodeMask=%u, this device answers node 0 only, return "
                     "E_INVALIDARG (0x80070057)",
                     (unsigned long)pArgs->Type, (unsigned)node_mask);
      return E_INVALIDARG;
   }
   data->IsSupported = FALSE;
   data->MemoryPoolL0Size = 0;
   data->MemoryPoolL1Size = 0;

   memset(&in, 0, sizeof in);
   in.codec = codec;
   in.flags = (unsigned)data->HeapDesc.Flags;
   in.profile = encode_profile_value(codec, &data->HeapDesc.EncodeProfile);
   in.level_desc_ok = encode_level_read(codec, &data->HeapDesc.EncodeLevel,
                                        &in.level, &in.tier) == 0;
   in.resolution_count = (unsigned)data->HeapDesc.ResolutionsListCount;
   in.resolutions = (const struct d3d12_video_enc_resolution *)
                       data->HeapDesc.pResolutionList;

   reason = encode_codec_reason(verdict, codec);
   (void)encode_class_not_reported(verdict, (unsigned long)pArgs->Type);
   if (reason != NULL) {
      snprintf(extra, sizeof extra, " Codec=%u", codec);
   } else {
      switch (d3d12_video_enc_rule_heap(&in, &out)) {
      case D3D12_VIDEO_ENC_HEAP_OK:
         break;
      case D3D12_VIDEO_ENC_HEAP_REJ_CODEC:
         reason = "codec";
         snprintf(extra, sizeof extra, " Codec=%u", codec);
         break;
      case D3D12_VIDEO_ENC_HEAP_REJ_FLAGS:
         reason = "flags";
         snprintf(extra, sizeof extra,
                  " HeapDesc.Flags=0x%x, the only encoder heap flag value is "
                  "NONE (0)",
                  in.flags);
         break;
      case D3D12_VIDEO_ENC_HEAP_REJ_PROFILE:
         reason = "profile";
         snprintf(extra, sizeof extra, " Codec=%u Profile=%d", codec,
                  in.profile);
         break;
      case D3D12_VIDEO_ENC_HEAP_REJ_LEVEL:
         if (!in.level_desc_ok) {
            reason = "level-desc";
            snprintf(extra, sizeof extra,
                     " Codec=%u EncodeLevel desc does not match the codec "
                     "(DataSize=%u)",
                     codec, (unsigned)data->HeapDesc.EncodeLevel.DataSize);
         } else {
            reason = "level";
            snprintf(extra, sizeof extra, " Codec=%u Level=%u Tier=%u", codec,
                     in.level, in.tier);
         }
         break;
      case D3D12_VIDEO_ENC_HEAP_REJ_COUNT:
         reason = "resolution-count";
         snprintf(extra, sizeof extra,
                  " ResolutionsListCount=%u, this driver does not report "
                  "RESOLUTION_RECONFIGURATION_AVAILABLE and takes exactly one "
                  "resolution",
                  in.resolution_count);
         break;
      case D3D12_VIDEO_ENC_HEAP_REJ_LIST:
         reason = "resolution-list";
         snprintf(extra, sizeof extra,
                  " ResolutionsListCount=%u pResolutionList=NULL",
                  in.resolution_count);
         break;
      case D3D12_VIDEO_ENC_HEAP_REJ_LEVEL_SIZE:
         reason = "level-for-resolution";
         if (out.min_level == D3D12_VIDEO_ENC_HEAP_NO_LEVEL)
            snprintf(extra, sizeof extra,
                     " Codec=%u Level=%u %ux%u, no supported level holds "
                     "this frame size",
                     codec, in.level, out.width, out.height);
         else
            snprintf(extra, sizeof extra,
                     " Codec=%u Level=%u %ux%u, the frame size needs level "
                     "%u or higher",
                     codec, in.level, out.width, out.height, out.min_level);
         break;
      default:
         reason = "resolution";
         snprintf(extra, sizeof extra, " Codec=%u %ux%u", codec, out.width,
                  out.height);
         break;
      }
   }

   if (reason != NULL) {
      encode_unsupported_line((unsigned long)pArgs->Type, reason, extra);
      snprintf(summary, summary_size, "heap support=0 (%s)", reason);
      return S_OK;
   }
   data->IsSupported = TRUE;
   data->MemoryPoolL0Size = out.bytes;
   data->MemoryPoolL1Size = 0;
   snprintf(summary, summary_size, "heap l0=%llu %ux%u",
            (unsigned long long)out.bytes, out.width, out.height);
   return S_OK;
}

/* 40（ENCODER_CODEC_CONFIGURATION_SUPPORT）：H.264 按出参语义报告支持的配置位与
 * 去块方式；HEVC 按入参加出参语义经 d3d12_video_enc_rule_hevc_config 核对并将
 * 支持位写回子结构。结构本身只写 IsSupported，Codec、Profile 与
 * CodecSupportLimits 的 DataSize 与指针不改（上游 mesa 对 HEVC 用同一结构连试
 * 六组配置，每次只改指针指着的那一组）。 */
static HRESULT
answer_encoder_codec_config(D3D12DDI_HDEVICE hDrvDevice,
                            const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                            const struct d3d12_video_verdict *verdict,
                            char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_DATA_0080_2 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_DATA_0080_2 *)
         pArgs->pData;
   const unsigned codec = (unsigned)data->Codec;
   const int profile = encode_profile_value(codec, &data->Profile);
   void *const limits = data->CodecSupportLimits.pH264Support;
   const UINT limits_size = data->CodecSupportLimits.DataSize;
   char extra[128];
   const char *reason = NULL;
   /* 调用方带入的 HEVC 支持位：只有 HEVC 的两种子结构有这一字段，原因行只在
    * has_in_support 为真时写出它。 */
   unsigned in_support = 0u;
   int has_in_support = 0;
   int supported = 0;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   data->IsSupported = FALSE;

   reason = encode_codec_reason(verdict, codec);
   (void)encode_class_not_reported(verdict, (unsigned long)pArgs->Type);
   if (reason == NULL && !d3d12_video_enc_rule_profile(codec, profile, NULL))
      reason = "profile";

   if (reason == NULL && codec == D3D12_VIDEO_ENC_CODEC_H264) {
      if (limits_size != sizeof(D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_H264_0080_1) ||
          limits == NULL) {
         reason = "limits";
      } else {
         D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_H264_0082_0 *out =
            (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_H264_0082_0 *)
               limits;

         out->SupportFlags =
            profile == (int)VENC_D3D12_H264_PROFILE_HIGH
               ? (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_H264_FLAGS_0080)
                    D3D12_VIDEO_ENC_H264_CFG_SUPPORT_HIGH
               : (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_H264_FLAGS_0080)
                    D3D12_VIDEO_ENC_H264_CFG_SUPPORT_MAIN;
         out->DisableDeblockingFilterSupportedModes =
            (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_SLICES_DEBLOCKING_MODE_FLAGS_0082_0)
               D3D12_VIDEO_ENC_H264_DEBLOCK_MODES;
         supported = 1;
      }
   } else if (reason == NULL && codec == D3D12_VIDEO_ENC_CODEC_HEVC) {
      if (limits_size ==
             sizeof(D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_HEVC_0082_0) &&
          limits != NULL) {
         D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_HEVC_0082_0 *req =
            (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_HEVC_0082_0 *)
               limits;

         in_support = (unsigned)req->SupportFlags;
         has_in_support = 1;
         /* 入参的支持位分两步判：非对称运动分割的"要求"（0x20）是已知但不支持的位
          * ——规范把它定义成"恒开"，而本驱动的 USE_ASYMETRIC_MOTION_PARTITION 按应用
          * 请求取 0 或 1，报它就是不实答复（见 d3d12_video_enc_rules.h），所以按不支持
          * 回答并写 am-required；其余收下的位（0x98）之外按 support-flags 拒。 */
         if ((in_support & D3D12_VIDEO_ENC_HEVC_CFG_REQUIRED_0082) != 0u) {
            reason = "am-required";
         } else if ((in_support & ~D3D12_VIDEO_ENC_HEVC_CFG_SUPPORT_0082) != 0u) {
            reason = "support-flags";
         } else if (!d3d12_video_enc_rule_hevc_config(
                       (unsigned)profile, 0u, D3D12_VIDEO_ENC_HEVC_CFG_MASK_0082,
                       (unsigned)req->MinLumaCodingUnitSize,
                       (unsigned)req->MaxLumaCodingUnitSize,
                       (unsigned)req->MinLumaTransformUnitSize,
                       (unsigned)req->MaxLumaTransformUnitSize,
                       req->max_transform_hierarchy_depth_inter,
                       req->max_transform_hierarchy_depth_intra, NULL)) {
            reason = "configuration";
         } else {
            req->SupportFlags =
               (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_HEVC_FLAGS_0082_0)
                  D3D12_VIDEO_ENC_HEVC_CFG_SUPPORT_0082;
            supported = 1;
         }
      } else if (limits_size ==
                    sizeof(
                       D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_HEVC_0080_1) &&
                 limits != NULL) {
         D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_HEVC_0080_1 *req =
            (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_HEVC_0080_1 *)
               limits;

         in_support = (unsigned)req->SupportFlags;
         has_in_support = 1;
         if (in_support != 0u ||
             !d3d12_video_enc_rule_hevc_config(
                (unsigned)profile, 0u, D3D12_VIDEO_ENC_HEVC_CFG_MASK_0080,
                (unsigned)req->MinLumaCodingUnitSize,
                (unsigned)req->MaxLumaCodingUnitSize,
                (unsigned)VENC_D3D12_HEVC_TU_4X4,
                (unsigned)VENC_D3D12_HEVC_TU_32X32,
                VENC_H265_MAX_TR_DEPTH, VENC_H265_MAX_TR_DEPTH, NULL))
            reason = "configuration";
         if (reason == NULL)
            supported = 1;
      } else {
         reason = "limits";
      }
   }

   if (reason != NULL) {
      if (has_in_support)
         snprintf(extra, sizeof extra,
                  " Codec=%u Profile=%d Limits=%u SupportFlags=0x%x", codec,
                  profile, (unsigned)limits_size, in_support);
      else
         snprintf(extra, sizeof extra, " Codec=%u Profile=%d Limits=%u", codec,
                  profile, (unsigned)limits_size);
      encode_unsupported_line((unsigned long)pArgs->Type, reason, extra);
   }
   data->IsSupported = supported ? TRUE : FALSE;
   snprintf(summary, summary_size, "codec-config support=%d (%s)",
            supported ? 1 : 0, reason ? reason : "ok");
   return S_OK;
}

/* 综合查询的拒绝原因日志：对 d3d12_video_enc_rule_support_judge 判出的不通过位逐位
 * 输出一行（同一类型与原因仅输出第一次）。 */
static void
encode_support_log_bits(unsigned long type,
                        const struct d3d12_video_enc_support_in *in,
                        const struct d3d12_video_enc_support_out *out)
{
   char extra[160];
   const unsigned b = out->raw_bits;

   (void)encode_class_not_reported(
      &(const struct d3d12_video_verdict){
         .classes = { .encode_reported = in->encode_reported },
      },
      type);
   if ((b & D3D12_VIDEO_ENC_VALID_CODEC) != 0u && out->codec_reason != NULL) {
      snprintf(extra, sizeof extra, " Codec=%u", in->codec);
      encode_unsupported_line(type, out->codec_reason, extra);
   }
   if ((b & D3D12_VIDEO_ENC_VALID_PROFILE) != 0u) {
      snprintf(extra, sizeof extra, " Codec=%u Profile=%d", in->codec,
               in->target_profile);
      encode_unsupported_line(type, "profile", extra);
   }
   if ((b & D3D12_VIDEO_ENC_VALID_LEVEL) != 0u) {
      if (!in->target_level_desc_ok) {
         snprintf(extra, sizeof extra,
                  " Codec=%u TargetLevel desc does not match the codec",
                  in->codec);
         encode_unsupported_line(type, "level-desc", extra);
      } else {
         snprintf(extra, sizeof extra, " Codec=%u Level=%u Tier=%u",
                  in->codec, in->target_level, in->target_tier);
         encode_unsupported_line(type, "level", extra);
      }
   }
   if ((b & D3D12_VIDEO_ENC_VALID_FORMAT) != 0u) {
      snprintf(extra, sizeof extra, " Format=%u", in->input_format);
      encode_unsupported_line(type, "format", extra);
   }
   if ((b & D3D12_VIDEO_ENC_VALID_CONFIG) != 0u) {
      if (in->codec == D3D12_VIDEO_ENC_CODEC_HEVC)
         snprintf(extra, sizeof extra,
                  " Config desc=%d flags=0x%x CU=%u..%u TU=%u..%u depth=%u/%u",
                  in->config_desc_ok, in->config_flags, in->hevc_min_cu,
                  in->hevc_max_cu, in->hevc_min_tu, in->hevc_max_tu,
                  in->hevc_depth_inter, in->hevc_depth_intra);
      else
         snprintf(extra, sizeof extra,
                  " Config desc=%d flags=0x%x direct=%u deblock=%u",
                  in->config_desc_ok, in->config_flags, in->h264_direct_mode,
                  in->h264_deblock_mode);
      encode_unsupported_line(type, "configuration", extra);
   }
   /* QP 图不能经运行时交到驱动而拒的 ABSOLUTE_QP_MAP 与 ENABLE_DELTA_QP 另用一个原因
    * 短词，行里写出启用的视频特性版本与界限。 */
   if (!in->qpmap_usable &&
       ((b & D3D12_VIDEO_ENC_VALID_RC_MODE) != 0u ||
        (b & D3D12_VIDEO_ENC_VALID_RC_CONFIG) != 0u) &&
       (in->rc.mode == VENC_D3D12_RC_ABSOLUTE_QP_MAP ||
        (in->rc.flags & D3D12_VIDEO_ENC_RC_FLAG_DELTA_QP) != 0u)) {
      snprintf(extra, sizeof extra,
               " RateControl mode=%u flags=0x%x, video feature version %u is "
               "below %u, the runtime rejects QP maps before the driver",
               in->rc.mode, in->rc.flags, in->video_version,
               D3D12_VIDEO_ENC_QPMAP_MIN_VIDEO_VERSION);
      encode_unsupported_line(type, "qp-map-video-version", extra);
   } else if ((b & D3D12_VIDEO_ENC_VALID_RC_MODE) != 0u) {
      snprintf(extra, sizeof extra, " RateControlMode=%u", in->rc.mode);
      encode_unsupported_line(type, "rate-control-mode", extra);
   }
   if ((b & D3D12_VIDEO_ENC_VALID_RC_CONFIG) != 0u &&
       (in->qpmap_usable ||
        (in->rc.flags & D3D12_VIDEO_ENC_RC_FLAG_DELTA_QP) == 0u)) {
      /* 码率参数被 venc_rc_check_config 拒时写出原因码名、字段名与取值，并带上当时
       * 核对的宽高与下限：读日志就能看出是哪一项、差多少，不必再猜。其余拒法
       * （缺参数结构、QP 图的版本限制）没有这些细节，仍写原来那一行。 */
      if (out->rc_err.Code != VENC_RC_OK && out->rc_err.Field != NULL)
         snprintf(extra, sizeof extra,
                  " RateControl mode=%u flags=0x%x bytes=%u, rate control %s "
                  "at %s=%llu (width %u, height %u, floor VENC_RC_BPS_MIN %u)",
                  in->rc.mode, in->rc.flags, in->rc.config_bytes,
                  venc_rc_reason_name(out->rc_err.Code), out->rc_err.Field,
                  (unsigned long long)out->rc_err.Value, out->rc_width,
                  out->rc_height, VENC_RC_BPS_MIN);
      else
         snprintf(extra, sizeof extra,
                  " RateControl mode=%u flags=0x%x bytes=%u", in->rc.mode,
                  in->rc.flags, in->rc.config_bytes);
      encode_unsupported_line(type, "rate-control-config", extra);
   }
   if ((b & D3D12_VIDEO_ENC_VALID_INTRA_REFRESH) != 0u) {
      snprintf(extra, sizeof extra, " IntraRefresh=%u", in->intra_refresh);
      encode_unsupported_line(type, "intra-refresh", extra);
   }
   if ((b & D3D12_VIDEO_ENC_VALID_SUBREGION_MODE) != 0u) {
      snprintf(extra, sizeof extra, " Subregion=%u", in->subregion_mode);
      encode_unsupported_line(type, "subregion", extra);
   }
   if ((b & D3D12_VIDEO_ENC_VALID_RESOLUTION) != 0u) {
      if (in->resolution_count == 0u || in->resolutions == NULL) {
         snprintf(extra, sizeof extra,
                  " ResolutionList=empty ResolutionsListCount=%u "
                  "pResolutionList=%s",
                  in->resolution_count, in->resolutions ? "non-NULL" : "NULL");
         encode_unsupported_line(type, "resolution-list", extra);
      } else {
         snprintf(extra, sizeof extra, " Resolution=%ux%u", out->bad_width,
                  out->bad_height);
         encode_unsupported_line(type, "resolution", extra);
      }
   }
   if ((b & D3D12_VIDEO_ENC_VALID_NO_LEVEL) != 0u) {
      snprintf(extra, sizeof extra,
               " no level up to %u fits Resolution=%ux%u FrameRate=%u/%u "
               "BitRate=%llu DPB=%u",
               in->codec == D3D12_VIDEO_ENC_CODEC_H264
                  ? D3D12_VIDEO_ENC_H264_LEVEL_MAX
                  : D3D12_VIDEO_ENC_HEVC_LEVEL_MAX,
               out->no_level_width, out->no_level_height, out->level_fps_num,
               out->level_fps_den, (unsigned long long)out->level_bit_rate,
               in->dpb_frames);
      encode_unsupported_line(type, "level-for-rate", extra);
   }
   if ((b & D3D12_VIDEO_ENC_VALID_TARGET_MISMATCH) != 0u) {
      snprintf(extra, sizeof extra,
               " TargetProfile=%d SuggestedProfile=%u TargetLevel=%u "
               "SuggestedLevel=%u",
               in->target_profile, out->suggested_profile, in->target_level,
               out->suggested_level);
      encode_unsupported_line(type, "target-profile-or-level", extra);
   }
   if ((b & D3D12_VIDEO_ENC_VALID_GOP) != 0u) {
      snprintf(extra, sizeof extra,
               " GOP desc=%d GOPLength=%u PPicturePeriod=%u poc=%u l2fn=%u "
               "l2poc=%u",
               in->gop_desc_ok, in->gop_length, in->gop_p_period,
               in->gop_poc_type,
               in->gop_log2_fn_m4, in->gop_log2_poc_m4);
      encode_unsupported_line(type, "gop", extra);
   }
}

/* 综合查询的 DPB 说明行：MaxReferenceFramesInDPB 大于 MaxDPBCapacity 时写一行
 * （同一类型、同一取值仅写第一次，之后仅计数）。这个输入不判支持，原因见
 * d3d12_video_enc_rules.h 的 MaxDPBCapacity 常量；行里写出两个取值，读日志时能
 * 看出驱动收到了多大的 DPB、硬件的上限是多少。 */
static void
encode_support_dpb_line(unsigned long type, unsigned codec,
                        const struct d3d12_video_verdict *verdict,
                        UINT max_ref_frames_in_dpb)
{
   const unsigned max_dpb =
      d3d12_video_enc_rule_max_dpb_capacity(codec, verdict->enc_h264_ltr_on);
   char key[96];

   if (max_ref_frames_in_dpb <= max_dpb)
      return;
   snprintf(key, sizeof key, "encode %lu dpb-above-capacity %u/%u", type,
            (unsigned)max_ref_frames_in_dpb, max_dpb);
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): Type=%lu: MaxReferenceFramesInDPB=%u is "
                  "above MaxDPBCapacity=%u reported by Type 42; this input is "
                  "not a support criterion, the limit of one L0 entry per "
                  "frame is checked when EncodeFrame is recorded",
                  type, (unsigned)max_ref_frames_in_dpb, max_dpb);
}

/* 建议档与每分辨率限制的写法（41 的三版与 45 共用）：建议 profile 与建议 level
 * 直接取 d3d12_video_enc_rule_support_judge 的出参；pResolutionDependentSupport
 * 是与分辨率清单等长的数组（d3d12video.h 的 D3D12_FEATURE_DATA_VIDEO_ENCODER_SUPPORT
 * 说明），逐项写一帧一片与块大小常量。各出参指针为空或大小不符时跳过那一项。 */
static void
encode_support_suggested_write(
   unsigned codec, const struct d3d12_video_enc_support_out *out,
   void *sug_profile, UINT sug_profile_size, void *sug_level,
   UINT sug_level_size,
   D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0080_2 *res_dep,
   UINT res_count)
{
   const int is_h264 = codec == D3D12_VIDEO_ENC_CODEC_H264;
   UINT i;

   if (sug_profile != NULL &&
       sug_profile_size ==
          (is_h264 ? sizeof(D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080)
                   : sizeof(D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080))) {
      if (is_h264)
         *(D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 *)sug_profile =
            (D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080)out->suggested_profile;
      else
         *(D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 *)sug_profile =
            (D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080)out->suggested_profile;
   }
   if (sug_level != NULL &&
       sug_level_size ==
          (is_h264 ? sizeof(D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080)
                   : sizeof(
                      D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080))) {
      if (is_h264) {
         *(D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 *)sug_level =
            (D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080)out->suggested_level;
      } else {
         D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080 *lvl =
            (D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080 *)
               sug_level;

         lvl->Level =
            (D3D12DDI_VIDEO_ENCODER_LEVELS_HEVC_0080)out->suggested_level;
         lvl->Tier =
            (D3D12DDI_VIDEO_ENCODER_TIER_HEVC_0080)out->suggested_tier;
      }
   }
   for (i = 0; res_dep != NULL && i < res_count; ++i) {
      res_dep[i].MaxSubregionsNumber = 1u;
      res_dep[i].MaxIntraRefreshFrameDuration = 0u;
      res_dep[i].SubregionBlockPixelsSize =
         is_h264 ? D3D12_VIDEO_ENC_SUBREGION_BLOCK_H264
                 : D3D12_VIDEO_ENC_SUBREGION_BLOCK_HEVC;
      res_dep[i].QPMapRegionPixelsSize = out->qpmap_region_pixels;
   }
}

/* 41（ENCODER_SUPPORT）_0082_0 与 _0083_0 的公共视图：两版结构同大小同布局。 */
typedef struct d3d12_video_enc_support_view {
   UINT NodeIndex;
   D3D12DDI_VIDEO_ENCODER_CODEC_0080 Codec;
   DXGI_FORMAT InputFormat;
   D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_0082_0 CodecConfiguration;
   D3D12DDI_VIDEO_ENCODER_SEQUENCE_GOP_STRUCTURE_0082_0 CodecGopSequence;
   D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_0080_2 RateControl;
   D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_0080 IntraRefresh;
   D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080 SubregionFrameEncoding;
   UINT ResolutionsListCount;
   const D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 *pResolutionList;
   UINT MaxDPBCapacity;
   D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAGS_0082_0 ValidationFlags;
   D3D12DDI_VIDEO_ENCODER_SUPPORT_FLAGS_0082_0 SupportFlags;
   D3D12DDI_VIDEO_ENCODER_PROFILE_DESC_0080_2 SuggestedProfile;
   D3D12DDI_VIDEO_ENCODER_LEVEL_SETTING_0080_2 SuggestedLevel;
   D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0080_2 *pResolutionDependentSupport;
} d3d12_video_enc_support_view;

_Static_assert(sizeof(d3d12_video_enc_support_view) ==
                     sizeof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0082_0) &&
                  sizeof(d3d12_video_enc_support_view) ==
                     sizeof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0083_0),
               "the _0082_0 and _0083_0 ENCODER_SUPPORT struct versions are "
               "the same size and layout");

/* _0080_2 版的综合查询：把全部输入抽进 d3d12_video_enc_support_in，经同一份
 * d3d12_video_enc_rule_support_judge 判定。结构里只写 ValidationFlags 与
 * SupportFlags，建议档与每分辨率限制经调用方给的指针写；入参与各描述不改。 */
static HRESULT
answer_encoder_support_0080(D3D12DDI_HDEVICE hDrvDevice,
                            const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                            const struct d3d12_video_verdict *verdict,
                            char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0080_2 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0080_2 *)pArgs->pData;
   D3D12DDI_VIDEO_ENCODER_PROFILE_DESC_0080_2 sug_profile =
      data->SuggestedProfile;
   D3D12DDI_VIDEO_ENCODER_LEVEL_SETTING_0080_2 sug_level = data->SuggestedLevel;
   D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0080_2 *res_dep =
      data->pResolutionDependentSupport;
   const UINT res_count = data->ResolutionsListCount;
   struct d3d12_video_enc_support_in in;
   struct d3d12_video_enc_support_out out;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;

   memset(&in, 0, sizeof in);
   in.encode_reported = verdict->classes.encode_reported;
   in.enc_h264_on = verdict->enc_h264_on;
   in.enc_hevc_on = verdict->enc_hevc_on;
   in.codec = (unsigned)data->Codec;
   in.has_target_profile = 1;
   in.target_profile = encode_profile_value(in.codec, &data->TargetProfile);
   in.has_target_level = 1;
   in.target_level_desc_ok =
      encode_level_read(in.codec, &data->TargetLevel, &in.target_level,
                        &in.target_tier) == 0;
   in.input_format = (unsigned)data->InputFormat;
   if (in.codec == D3D12_VIDEO_ENC_CODEC_H264) {
      if (data->CodecConfiguration.DataSize ==
             sizeof(D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0080_2) &&
          data->CodecConfiguration.pH264Config != NULL) {
         in.config_desc_ok = 1;
         in.config_flags =
            (unsigned)data->CodecConfiguration.pH264Config->ConfigurationFlags;
         in.h264_direct_mode =
            (unsigned)data->CodecConfiguration.pH264Config->DirectModeConfig;
         in.has_gop = 1;
         in.gop_desc_ok = 1;
         in.gop_p_period = 1u;
         in.gop_poc_type =
            data->CodecConfiguration.pH264Config->pic_order_cnt_type;
         in.gop_log2_fn_m4 =
            data->CodecConfiguration.pH264Config->log2_max_frame_num_minus4;
         in.gop_log2_poc_m4 =
            data->CodecConfiguration.pH264Config->log2_max_pic_order_cnt_lsb_minus4;
      }
   } else if (in.codec == D3D12_VIDEO_ENC_CODEC_HEVC) {
      in.hevc_flag_mask = D3D12_VIDEO_ENC_HEVC_CFG_MASK_0080;
      if (data->CodecConfiguration.DataSize ==
             sizeof(D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0080_2) &&
          data->CodecConfiguration.pHEVCConfig != NULL) {
         in.config_desc_ok = 1;
         in.config_flags =
            (unsigned)data->CodecConfiguration.pHEVCConfig->ConfigurationFlags;
         in.hevc_min_cu =
            (unsigned)data->CodecConfiguration.pHEVCConfig->MinLumaCodingUnitSize;
         in.hevc_max_cu =
            (unsigned)data->CodecConfiguration.pHEVCConfig->MaxLumaCodingUnitSize;
         in.hevc_min_tu = (unsigned)VENC_D3D12_HEVC_TU_4X4;
         in.hevc_max_tu = (unsigned)VENC_D3D12_HEVC_TU_32X32;
         in.hevc_depth_inter = VENC_H265_MAX_TR_DEPTH;
         in.hevc_depth_intra = VENC_H265_MAX_TR_DEPTH;
      }
   }
   in.rc_allow_qp_flags = 0;
   in.rc_params_ok = encode_rc_extract(&data->RateControl, &in.rc);
   in.video_version = verdict->video_version;
   in.qpmap_usable = d3d12_video_enc_rule_qpmap_usable(in.video_version);
   in.intra_refresh = (unsigned)data->IntraRefresh;
   in.subregion_mode = (unsigned)data->SubregionFrameEncoding;
   in.resolutions =
      (const struct d3d12_video_enc_resolution *)data->pResolutionList;
   in.resolution_count = (unsigned)res_count;

   d3d12_video_enc_rule_support_judge(&in, &out);
   encode_support_log_bits((unsigned long)pArgs->Type, &in, &out);

   data->ValidationFlags =
      (D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAGS_0080)out.validation_flags_0080;
   data->SupportFlags =
      (D3D12DDI_VIDEO_ENCODER_SUPPORT_FLAGS_0080)out.support_flags_0080;
   encode_support_suggested_write(
      in.codec, &out, sug_profile.pH264Profile, sug_profile.DataSize,
      sug_level.pH264LevelSetting, sug_level.DataSize, res_dep, res_count);
   snprintf(summary, summary_size, "support flags=0x%x validation=0x%x",
            (unsigned)data->SupportFlags, (unsigned)data->ValidationFlags);
   return S_OK;
}

/* _0082_0、_0083_0 与 _0096（SUPPORT1）公共头部的输入抽取。分辨率清单是调用方
 * 的数组，in 只保存指针与项数；公共视图的 MaxDPBCapacity
 * 在 _0083_0 与 _0096 里名为 MaxReferenceFramesInDPB，位置与含义相同。 */
static void
encode_support_view_fill(struct d3d12_video_enc_support_in *in,
                         const struct d3d12_video_verdict *verdict,
                         const d3d12_video_enc_support_view *data)
{
   memset(in, 0, sizeof(*in));
   in->encode_reported = verdict->classes.encode_reported;
   in->enc_h264_on = verdict->enc_h264_on;
   in->enc_hevc_on = verdict->enc_hevc_on;
   in->codec = (unsigned)data->Codec;
   in->input_format = (unsigned)data->InputFormat;
   in->rc_allow_qp_flags = 1;
   in->rc_params_ok = encode_rc_extract(&data->RateControl, &in->rc);
   in->video_version = verdict->video_version;
   in->qpmap_usable = d3d12_video_enc_rule_qpmap_usable(in->video_version);
   in->intra_refresh = (unsigned)data->IntraRefresh;
   in->subregion_mode = (unsigned)data->SubregionFrameEncoding;
   in->has_gop = 1;

   if (in->codec == D3D12_VIDEO_ENC_CODEC_H264) {
      if (data->CodecConfiguration.DataSize ==
             sizeof(D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0082_0) &&
          data->CodecConfiguration.pH264Config != NULL) {
         in->config_desc_ok = 1;
         in->config_flags =
            (unsigned)data->CodecConfiguration.pH264Config->ConfigurationFlags;
         in->h264_direct_mode =
            (unsigned)data->CodecConfiguration.pH264Config->DirectModeConfig;
         in->h264_deblock_mode = (unsigned)
            data->CodecConfiguration.pH264Config->DisableDeblockingFilterConfig;
      }
      if (data->CodecGopSequence.DataSize ==
             sizeof(
                D3D12DDI_VIDEO_ENCODER_SEQUENCE_GOP_STRUCTURE_H264_0082_0) &&
          data->CodecGopSequence.pH264GroupOfPictures != NULL) {
         in->gop_desc_ok = 1;
         in->gop_length =
            data->CodecGopSequence.pH264GroupOfPictures->GOPLength;
         in->gop_p_period =
            data->CodecGopSequence.pH264GroupOfPictures->PPicturePeriod;
         in->gop_poc_type =
            data->CodecGopSequence.pH264GroupOfPictures->pic_order_cnt_type;
         in->gop_log2_fn_m4 =
            data->CodecGopSequence.pH264GroupOfPictures->log2_max_frame_num_minus4;
         in->gop_log2_poc_m4 =
            data->CodecGopSequence.pH264GroupOfPictures->log2_max_pic_order_cnt_lsb_minus4;
      }
   } else if (in->codec == D3D12_VIDEO_ENC_CODEC_HEVC) {
      in->hevc_flag_mask = D3D12_VIDEO_ENC_HEVC_CFG_MASK_0082;
      if (data->CodecConfiguration.DataSize ==
             sizeof(D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0082_0) &&
          data->CodecConfiguration.pHEVCConfig != NULL) {
         in->config_desc_ok = 1;
         in->config_flags =
            (unsigned)data->CodecConfiguration.pHEVCConfig->ConfigurationFlags;
         in->hevc_min_cu =
            (unsigned)data->CodecConfiguration.pHEVCConfig->MinLumaCodingUnitSize;
         in->hevc_max_cu =
            (unsigned)data->CodecConfiguration.pHEVCConfig->MaxLumaCodingUnitSize;
         in->hevc_min_tu =
            (unsigned)data->CodecConfiguration.pHEVCConfig->MinLumaTransformUnitSize;
         in->hevc_max_tu =
            (unsigned)data->CodecConfiguration.pHEVCConfig->MaxLumaTransformUnitSize;
         in->hevc_depth_inter =
            data->CodecConfiguration.pHEVCConfig->max_transform_hierarchy_depth_inter;
         in->hevc_depth_intra =
            data->CodecConfiguration.pHEVCConfig->max_transform_hierarchy_depth_intra;
      }
      if (data->CodecGopSequence.DataSize ==
             sizeof(
                D3D12DDI_VIDEO_ENCODER_SEQUENCE_GOP_STRUCTURE_HEVC_0082_0) &&
          data->CodecGopSequence.pHEVCGroupOfPictures != NULL) {
         in->gop_desc_ok = 1;
         in->gop_length =
            data->CodecGopSequence.pHEVCGroupOfPictures->GOPLength;
         in->gop_p_period =
            data->CodecGopSequence.pHEVCGroupOfPictures->PPicturePeriod;
         in->gop_log2_poc_m4 =
            data->CodecGopSequence.pHEVCGroupOfPictures->log2_max_pic_order_cnt_lsb_minus4;
      }
   }

   in->resolutions =
      (const struct d3d12_video_enc_resolution *)data->pResolutionList;
   in->resolution_count = (unsigned)data->ResolutionsListCount;
   in->dpb_frames = (unsigned)data->MaxDPBCapacity;
}

/* 41（ENCODER_SUPPORT）按 DataSize 分派：_0080_2 一版，_0082_0 与 _0083_0 共用
 * 公共视图。 */
static HRESULT
answer_encoder_support(D3D12DDI_HDEVICE hDrvDevice,
                       const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                       const struct d3d12_video_verdict *verdict,
                       char *summary, size_t summary_size)
{
   if (pArgs->DataSize ==
       sizeof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0080_2))
      return answer_encoder_support_0080(hDrvDevice, pArgs, verdict, summary,
                                         summary_size);

   {
      d3d12_video_enc_support_view *const data =
         (d3d12_video_enc_support_view *)pArgs->pData;
      struct d3d12_video_enc_support_in in;
      struct d3d12_video_enc_support_out out;
      D3D12DDI_VIDEO_ENCODER_PROFILE_DESC_0080_2 sug_profile =
         data->SuggestedProfile;
      D3D12DDI_VIDEO_ENCODER_LEVEL_SETTING_0080_2 sug_level =
         data->SuggestedLevel;
      D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0080_2 *res_dep =
         data->pResolutionDependentSupport;
      const UINT dpb = data->MaxDPBCapacity;
      const UINT res_count = data->ResolutionsListCount;

      if (!decode_node_ok(pArgs, data->NodeIndex))
         return E_INVALIDARG;
      encode_support_view_fill(&in, verdict, data);
      d3d12_video_enc_rule_support_judge(&in, &out);
      encode_support_log_bits((unsigned long)pArgs->Type, &in, &out);
      encode_support_dpb_line((unsigned long)pArgs->Type, in.codec, verdict,
                              dpb);

      data->ValidationFlags =
         (D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAGS_0082_0)
            out.validation_flags_0082;
      data->SupportFlags =
         (D3D12DDI_VIDEO_ENCODER_SUPPORT_FLAGS_0082_0)out.support_flags_0082;
      encode_support_suggested_write(
         in.codec, &out, sug_profile.pH264Profile, sug_profile.DataSize,
         sug_level.pH264LevelSetting, sug_level.DataSize, res_dep, res_count);
      snprintf(summary, summary_size,
               "support flags=0x%x validation=0x%x dpb=%u",
               (unsigned)data->SupportFlags, (unsigned)data->ValidationFlags,
               (unsigned)dpb);
   }
   return S_OK;
}

/* 42（ENCODER_CODEC_PICTURE_CONTROL_SUPPORT）：五项上限取规则头常量，经
 * PictureSupport 的指针写；结构本身只写 IsSupported，PictureSupport 的 DataSize
 * 与指针不改。 */
static HRESULT
answer_encoder_pic_ctrl_support(D3D12DDI_HDEVICE hDrvDevice,
                                const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                                const struct d3d12_video_verdict *verdict,
                                char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT_DATA_0080_2 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT_DATA_0080_2 *)
         pArgs->pData;
   const unsigned codec = (unsigned)data->Codec;
   const int profile = encode_profile_value(codec, &data->Profile);
   void *const pic = data->PictureSupport.pH264Support;
   const UINT pic_size = data->PictureSupport.DataSize;
   char extra[96];
   const char *reason = NULL;
   int supported = 0;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   data->IsSupported = FALSE;
   /* PictureSupport 指着的结构是出参：描述合法时先清零，不支持的回答也写全出参，
    * 调用方预填的内容不残留。 */
   if (pic != NULL &&
       pic_size == sizeof(D3D12DDI_VIDEO_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT_H264_0080_2))
      memset(pic, 0, pic_size);

   reason = encode_codec_reason(verdict, codec);
   (void)encode_class_not_reported(verdict, (unsigned long)pArgs->Type);
   if (reason == NULL && !d3d12_video_enc_rule_profile(codec, profile, NULL))
      reason = "profile";
   if (reason == NULL) {
      if (pic != NULL &&
          pic_size == sizeof(D3D12DDI_VIDEO_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT_H264_0080_2)) {
         D3D12DDI_VIDEO_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT_H264_0080_2 *out =
            (D3D12DDI_VIDEO_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT_H264_0080_2 *)
               pic;
         const unsigned max_ltr = d3d12_video_enc_rule_max_ltr_refs(
            codec, verdict->enc_h264_ltr_on);
         const unsigned max_dpb = d3d12_video_enc_rule_max_dpb_capacity(
            codec, verdict->enc_h264_ltr_on);

         out->MaxL0ReferencesForP = D3D12_VIDEO_ENC_MAX_L0_REFS_FOR_P;
         out->MaxL0ReferencesForB = D3D12_VIDEO_ENC_MAX_L0_REFS_FOR_B;
         out->MaxL1ReferencesForB = D3D12_VIDEO_ENC_MAX_L1_REFS_FOR_B;
         out->MaxLongTermReferences = max_ltr;
         out->MaxDPBCapacity = max_dpb;
         supported = 1;
      } else {
         reason = "picture-control";
      }
   }
   if (reason != NULL) {
      snprintf(extra, sizeof extra, " Codec=%u Profile=%d", codec, profile);
      encode_unsupported_line((unsigned long)pArgs->Type, reason, extra);
   }
   data->IsSupported = supported ? TRUE : FALSE;
   snprintf(summary, summary_size, "picture-control support=%d l0=%u dpb=%u ltr=%u",
            supported ? 1 : 0,
            supported ? D3D12_VIDEO_ENC_MAX_L0_REFS_FOR_P : 0u,
            supported ? d3d12_video_enc_rule_max_dpb_capacity(
                           codec, verdict->enc_h264_ltr_on)
                      : 0u,
            supported ? d3d12_video_enc_rule_max_ltr_refs(
                           codec, verdict->enc_h264_ltr_on)
                      : 0u);
   return S_OK;
}

/* 43（ENCODER_RESOURCE_REQUIREMENTS）：对齐与元数据大小取布局头常量，支持与否经
 * 同一组原子判定核对。 */
static HRESULT
answer_encoder_resource_requirements(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
   const struct d3d12_video_verdict *verdict,
   char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS_DATA_0080_2 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS_DATA_0080_2 *)
         pArgs->pData;
   const unsigned codec = (unsigned)data->Codec;
   const int profile = encode_profile_value(codec, &data->Profile);
   const unsigned format = (unsigned)data->InputFormat;
   const unsigned width = data->PictureTargetResolution.Width;
   const unsigned height = data->PictureTargetResolution.Height;
   char extra[96];
   const char *reason;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;

   reason = encode_codec_reason(verdict, codec);
   (void)encode_class_not_reported(verdict, (unsigned long)pArgs->Type);
   if (reason == NULL && !d3d12_video_enc_rule_profile(codec, profile, NULL))
      reason = "profile";
   if (reason == NULL && !d3d12_video_enc_rule_input_format(format))
      reason = "format";
   if (reason == NULL &&
       !d3d12_video_enc_rule_resolution(codec, profile, width, height))
      reason = "resolution";
   if (reason != NULL) {
      snprintf(extra, sizeof extra, " Codec=%u Format=%u %ux%u", codec,
               format, width, height);
      encode_unsupported_line((unsigned long)pArgs->Type, reason, extra);
   }
   data->CompressedBitstreamBufferAccessAlignment =
      (UINT)D3D12_VIDEO_ENC_BITSTREAM_ALIGN;
   data->EncoderMetadataBufferAccessAlignment =
      (UINT)D3D12_VIDEO_ENC_METADATA_ALIGN;
   data->MaxEncoderOutputMetadataBufferSize =
      (UINT)sizeof(struct d3d12_video_enc_metadata);
   data->IsSupported = reason == NULL ? TRUE : FALSE;
   snprintf(summary, summary_size,
            "resource align=%u/%u metadata=%u bytes (%s)",
            (unsigned)data->CompressedBitstreamBufferAccessAlignment,
            (unsigned)data->EncoderMetadataBufferAccessAlignment,
            (unsigned)data->MaxEncoderOutputMetadataBufferSize,
            reason ? reason : "supported");
   return S_OK;
}

/* 44（ENCODER_FRAME_SUBREGION_LAYOUT_CONFIG）：仅含 AV1 瓦片一档，H.264 与 HEVC
 * 均不支持，填写 IsSupported = FALSE；CodecSupport 为入参加出参描述，DataSize 与
 * 指针不改。 */
static HRESULT
answer_encoder_subregion_config(D3D12DDI_HDEVICE hDrvDevice,
                                const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                                const struct d3d12_video_verdict *verdict,
                                char *summary, size_t summary_size)
{
   D3D12DDI_FEATURE_DATA_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_CONFIG_0095 *data =
      (D3D12DDI_FEATURE_DATA_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_CONFIG_0095 *)
         pArgs->pData;
   const unsigned codec = (unsigned)data->Codec;
   char extra[96];

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   data->IsSupported = FALSE;
   (void)encode_class_not_reported(verdict, (unsigned long)pArgs->Type);
   snprintf(extra, sizeof extra, " Codec=%u", codec);
   encode_unsupported_line((unsigned long)pArgs->Type, "codec", extra);
   snprintf(summary, summary_size, "%s", "subregion-config support=0 (codec)");
   return S_OK;
}

/* 45（ENCODER_SUPPORT1）：与 _0083_0 共用同一份 encode_support_view_fill 与
 * d3d12_video_enc_rule_support_judge；结构里只写 ValidationFlags、SupportFlags
 * 与 MaxQualityVsSpeed（0），SubregionFrameEncodingData 等入参不改。 */
static HRESULT
answer_encoder_support1(D3D12DDI_HDEVICE hDrvDevice,
                        const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                        const struct d3d12_video_verdict *verdict,
                        char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_SUPPORT1_DATA_0096 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_SUPPORT1_DATA_0096 *)pArgs->pData;
   const d3d12_video_enc_support_view *const head =
      (const d3d12_video_enc_support_view *)pArgs->pData;
   struct d3d12_video_enc_support_in in;
   struct d3d12_video_enc_support_out out;
   D3D12DDI_VIDEO_ENCODER_PROFILE_DESC_0080_2 sug_profile =
      data->SuggestedProfile;
   D3D12DDI_VIDEO_ENCODER_LEVEL_SETTING_0080_2 sug_level = data->SuggestedLevel;
   D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0080_2 *res_dep =
      data->pResolutionDependentSupport;
   const UINT dpb = data->MaxReferenceFramesInDPB;
   const UINT res_count = data->ResolutionsListCount;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, head->NodeIndex))
      return E_INVALIDARG;
   encode_support_view_fill(&in, verdict, head);
   d3d12_video_enc_rule_support_judge(&in, &out);
   encode_support_log_bits((unsigned long)pArgs->Type, &in, &out);
   encode_support_dpb_line((unsigned long)pArgs->Type, in.codec, verdict, dpb);

   data->ValidationFlags =
      (D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAGS_0082_0)
         out.validation_flags_0082;
   data->SupportFlags =
      (D3D12DDI_VIDEO_ENCODER_SUPPORT_FLAGS_0083_0)out.support_flags_0082;
   data->MaxQualityVsSpeed = 0u;
   encode_support_suggested_write(
      in.codec, &out, sug_profile.pH264Profile, sug_profile.DataSize,
      sug_level.pH264LevelSetting, sug_level.DataSize, res_dep, res_count);
   snprintf(summary, summary_size,
            "support1 flags=0x%x validation=0x%x dpb=%u",
            (unsigned)data->SupportFlags, (unsigned)data->ValidationFlags,
            (unsigned)dpb);
   return S_OK;
}

/* ---- 47～56 类：随视频特性版本 44 增加的十类 ------------------------------- */

/* 47（ENCODER_RESOURCE_REQUIREMENTS1）与旧类 43 的关系：前九个字段（到
 * MaxEncoderOutputMetadataBufferSize）与 43 的结构逐字段同偏移、同含义，其后追加
 * OptionalMetadata（入参，请求哪些统计元数据）、CodecConfiguration（入参）与六项
 * 出参。前九个字段交给 43 的回答函数写；本驱动一种统计元数据也不产出，请求不是
 * NONE 时写原因并回答 IsSupported=FALSE，六项出参全 0。两个入参不改。 */
_Static_assert(offsetof(D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS1_DATA_0102,
                        NodeIndex) ==
                  offsetof(D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS_DATA_0080_2,
                           NodeIndex) &&
               offsetof(D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS1_DATA_0102,
                        MaxEncoderOutputMetadataBufferSize) ==
                  offsetof(D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS_DATA_0080_2,
                           MaxEncoderOutputMetadataBufferSize) &&
               offsetof(D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS1_DATA_0102,
                        OptionalMetadata) ==
                  offsetof(D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS_DATA_0080_2,
                           MaxEncoderOutputMetadataBufferSize) +
                     sizeof(UINT),
               "the first nine fields of RESOURCE_REQUIREMENTS1 match the "
               "legacy RESOURCE_REQUIREMENTS struct");

static HRESULT
answer_encoder_resource_requirements1(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
   const struct d3d12_video_verdict *verdict,
   char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS1_DATA_0102 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS1_DATA_0102 *)pArgs->pData;
   const UINT optional = (UINT)data->OptionalMetadata;
   char extra[96];
   HRESULT hr;

   hr = answer_encoder_resource_requirements(hDrvDevice, pArgs, verdict, summary,
                                             summary_size);
   if (hr != S_OK)
      return hr;
   VIDEO_CAPS_CLEAR_OUTPUTS(
      D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS1_DATA_0102, data,
      EncoderOutputMetadataQPMapTextureDimensions,
      EncoderOutputMetadataSubregionsPSNRResolvedMetadataBufferSize);
   if (optional !=
       (UINT)D3D12DDI_VIDEO_ENCODER_OPTIONAL_METADATA_ENABLE_FLAG_0102_0_NONE) {
      snprintf(extra, sizeof extra,
               " OptionalMetadata=0x%x, this driver reports NONE only", optional);
      encode_unsupported_line((unsigned long)pArgs->Type, "optional-metadata",
                              extra);
      data->IsSupported = FALSE;
      snprintf(summary, summary_size,
               "resource1 support=0 (optional-metadata 0x%x)", optional);
      return S_OK;
   }
   snprintf(summary, summary_size,
            "resource1 align=%u/%u metadata=%u bytes (same as type 43)",
            (unsigned)data->CompressedBitstreamBufferAccessAlignment,
            (unsigned)data->EncoderMetadataBufferAccessAlignment,
            (unsigned)data->MaxEncoderOutputMetadataBufferSize);
   return S_OK;
}

/* 54（ENCODER_SUPPORT2）与旧类 45 的关系：到 MaxQualityVsSpeed 为止与 45 的结构同
 * 偏移同含义，其后追加 QPMap、DirtyRegions、MotionSearch、FrameAnalysis 四项入参
 * （每项各带 Enabled 与配置），每分辨率限制的数组元素换成 _0107 版（前四个字段与
 * 45 的元素相同，其后四项是这四项特性的每分辨率出参）。前一段按 45 的回答
 * 计算；取 CPU 缓冲的 QP 图不论 Enabled 都照 45 回答，其余三项与取 GPU 纹理的
 * QP 图 Enabled 时本驱动不支持，SupportFlags 返回 NONE、ValidationFlags 置对应的位
 * 并写原因；新加的限制字段一律写 0。
 * 运行时只在协商的视频特性版本不低于 0110_0 时把这一类交给驱动，更低的版本由运行时
 * 自行回答（见 d3d12_video_enc_rule_qpmap_usable）。 */
_Static_assert(offsetof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT2_DATA_0107, NodeIndex) ==
                  offsetof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT1_DATA_0096,
                           NodeIndex) &&
               offsetof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT2_DATA_0107,
                        MaxReferenceFramesInDPB) ==
                  offsetof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT1_DATA_0096,
                           MaxReferenceFramesInDPB) &&
               offsetof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT2_DATA_0107,
                        pResolutionDependentSupport) ==
                  offsetof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT1_DATA_0096,
                           pResolutionDependentSupport) &&
               offsetof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT2_DATA_0107,
                        MaxQualityVsSpeed) ==
                  offsetof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT1_DATA_0096,
                           MaxQualityVsSpeed) &&
               offsetof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT2_DATA_0107, QPMap) ==
                  offsetof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT2_DATA_0107,
                           MaxQualityVsSpeed) +
                     sizeof(UINT),
               "the fields of ENCODER_SUPPORT2 up to MaxQualityVsSpeed match "
               "ENCODER_SUPPORT1");
_Static_assert(offsetof(D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0107,
                        QPMap) ==
                  sizeof(D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0080_2),
               "the first four fields of the _0107 resolution limits match "
               "the _0080_2 struct");

static HRESULT
answer_encoder_support2(D3D12DDI_HDEVICE hDrvDevice,
                        const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                        const struct d3d12_video_verdict *verdict,
                        char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_SUPPORT2_DATA_0107 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_SUPPORT2_DATA_0107 *)pArgs->pData;
   const d3d12_video_enc_support_view *const head =
      (const d3d12_video_enc_support_view *)pArgs->pData;
   D3D12DDI_VIDEO_ENCODER_PROFILE_DESC_0080_2 sug_profile = data->SuggestedProfile;
   D3D12DDI_VIDEO_ENCODER_LEVEL_SETTING_0080_2 sug_level = data->SuggestedLevel;
   D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0107 *res_dep =
      data->pResolutionDependentSupport;
   const UINT dpb = data->MaxReferenceFramesInDPB;
   const UINT res_count = data->ResolutionsListCount;
   unsigned extra_bits = 0u;
   struct d3d12_video_enc_support_in in;
   struct d3d12_video_enc_support_out out;
   char extra[224];
   unsigned i;

   (void)hDrvDevice;
   if (!decode_node_ok(pArgs, head->NodeIndex))
      return E_INVALIDARG;
   encode_support_view_fill(&in, verdict, head);
   d3d12_video_enc_rule_support_judge(&in, &out);
   encode_support_log_bits((unsigned long)pArgs->Type, &in, &out);
   encode_support_dpb_line((unsigned long)pArgs->Type, in.codec, verdict, dpb);

   data->ValidationFlags =
      (D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAGS_0082_0)
         out.validation_flags_0082;
   data->SupportFlags =
      (D3D12DDI_VIDEO_ENCODER_SUPPORT_FLAGS_0083_0)out.support_flags_0082;
   data->MaxQualityVsSpeed = 0u;
   /* 建议档只写一次；每分辨率限制的第一个四个字段按 _0107 的步长逐项写，不能把
    * 整个数组按 _0080_2 的步长交给同一个循环（_0107 的元素比 _0080_2 大）。其后
    * 的四项由 48、49、50、56 类报告，本驱动一律不支持，逐项写 0。 */
   encode_support_suggested_write(in.codec, &out, sug_profile.pH264Profile,
                                  sug_profile.DataSize,
                                  sug_level.pH264LevelSetting, sug_level.DataSize,
                                  NULL, 0);
   for (i = 0; res_dep != NULL && i < res_count; ++i) {
      encode_support_suggested_write(
         in.codec, &out, NULL, 0, NULL, 0,
         (D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0080_2 *)&res_dep[i],
         1u);
      VIDEO_CAPS_CLEAR_OUTPUTS(
         D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0107, &res_dep[i],
         QPMap, FrameAnalysis);
   }
   /* 四项输入图。QP 图取 CPU 缓冲（pRateControlQPMap）时与 SUPPORT1 的语义相同：
    * 支持位与每分辨率的块边长不看 Enabled，照上面的判定写（规范 SUPPORT2 一节的
    * Remarks）。取 GPU 纹理的 QP 图、脏区域、运动搜索与帧分析本驱动不支持：Enabled
    * 时 SupportFlags 返回 NONE，ValidationFlags 在上面的判定位之外置对应的位。 */
   if (data->QPMap.Enabled &&
       data->QPMap.MapSource != D3D12DDI_VIDEO_ENCODER_INPUT_MAP_SOURCE_0103_CPU_BUFFER)
      extra_bits |=
         (unsigned)D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAG_0107_QPMAP_NOT_SUPPORTED;
   if (data->DirtyRegions.Enabled)
      extra_bits |= (unsigned)
         D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAG_0107_DIRTY_REGIONS_NOT_SUPPORTED;
   if (data->MotionSearch.Enabled)
      extra_bits |= (unsigned)
         D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAG_0107_MOTION_SEARCH_NOT_SUPPORTED;
   if (data->FrameAnalysis.Enabled)
      extra_bits |= (unsigned)
         D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAG_0110_FRAME_ANALYSIS_NOT_SUPPORTED;
   if (extra_bits != 0u) {
      snprintf(extra, sizeof extra,
               " QPMap.Enabled=%u QPMap.MapSource=%u DirtyRegions.Enabled=%u "
               "MotionSearch.Enabled=%u FrameAnalysis.Enabled=%u, only the "
               "CPU buffer QP map is supported, ValidationFlags|=0x%x",
               (unsigned)data->QPMap.Enabled, (unsigned)data->QPMap.MapSource,
               (unsigned)data->DirtyRegions.Enabled,
               (unsigned)data->MotionSearch.Enabled,
               (unsigned)data->FrameAnalysis.Enabled, extra_bits);
      encode_unsupported_line((unsigned long)pArgs->Type, "input-map", extra);
      data->SupportFlags = (D3D12DDI_VIDEO_ENCODER_SUPPORT_FLAGS_0083_0)0;
      data->ValidationFlags = (D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAGS_0082_0)(
         out.validation_flags_0082 | extra_bits);
      snprintf(summary, summary_size,
               "support2 flags=0x0 validation=0x%x (input-map)",
               (unsigned)data->ValidationFlags);
      return S_OK;
   }
   snprintf(summary, summary_size,
            "support2 flags=0x%x validation=0x%x dpb=%u",
            (unsigned)data->SupportFlags, (unsigned)data->ValidationFlags,
            (unsigned)dpb);
   return S_OK;
}

/* 55（ENCODER_HEAP_SIZE1）与旧类 39 的关系：堆描述换成 _0110_0 版，在原描述之后
 * 追加 Pow2DownscaleFactor（帧分析降采样的倍数，入参）。倍数为 0 时照 39 的回答
 * 写；不是 0 时本驱动不支持帧分析，写原因并回答 IsSupported=FALSE、两个池容量 0。 */
_Static_assert(offsetof(D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0110_0,
                        Pow2DownscaleFactor) ==
                  sizeof(D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2),
               "the _0110_0 encoder heap description adds Pow2DownscaleFactor "
               "after the _0080_2 description");

static HRESULT
answer_encoder_heap_size1(D3D12DDI_HDEVICE hDrvDevice,
                          const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                          const struct d3d12_video_verdict *verdict,
                          char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_HEAP_SIZE_DATA_0110_0 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_HEAP_SIZE_DATA_0110_0 *)pArgs->pData;
   const UINT node_mask = data->HeapDesc.NodeMask;
   const UINT pow2 = data->HeapDesc.Pow2DownscaleFactor;
   char key[D3D12_TYPE_KEY_LEN], extra[128];

   (void)hDrvDevice;
   if (node_mask != 0u && node_mask != 1u) {
      d3d12_type_key_format(key, sizeof(key), (unsigned long)pArgs->Type,
                            ":node");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps(video): invalid argument: Type=%lu "
                     "NodeMask=%u, this device answers node 0 only, return "
                     "E_INVALIDARG (0x80070057)",
                     (unsigned long)pArgs->Type, (unsigned)node_mask);
      return E_INVALIDARG;
   }
   if (pow2 != 0u) {
      data->IsSupported = FALSE;
      data->MemoryPoolL0Size = 0;
      data->MemoryPoolL1Size = 0;
      snprintf(extra, sizeof extra,
               " Pow2DownscaleFactor=%u is not the default (0), the frame "
               "analysis downscale is not supported by this driver",
               (unsigned)pow2);
      encode_unsupported_line((unsigned long)pArgs->Type, "frame-analysis",
                              extra);
      snprintf(summary, summary_size, "heap1 support=0 (frame-analysis %u)",
               (unsigned)pow2);
      return S_OK;
   }
   /* 堆描述多出的 Pow2DownscaleFactor 让出参整体后移，不能把新结构直接交给旧类
    * 的回答函数。把描述的旧长度前缀抄进一个 _0080_2 的局部结构、经同一函数得出
    * 回答，再写进新版结构的出参位置。 */
   {
      D3D12DDICAPS_VIDEO_ENCODER_HEAP_SIZE_DATA_0080_2 tmp;
      D3D12DDIARG_VIDEO_GETCAPS_0020 tmp_args = *pArgs;
      HRESULT hr;

      memset(&tmp, 0, sizeof tmp);
      memcpy(&tmp.HeapDesc, &data->HeapDesc,
             sizeof(D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2));
      tmp_args.pData = &tmp;
      tmp_args.DataSize = (UINT)sizeof tmp;
      hr = answer_encoder_heap_size(hDrvDevice, &tmp_args, verdict, summary,
                                    summary_size);
      if (hr != S_OK)
         return hr;
      data->IsSupported = tmp.IsSupported;
      data->MemoryPoolL0Size = tmp.MemoryPoolL0Size;
      data->MemoryPoolL1Size = tmp.MemoryPoolL1Size;
      return S_OK;
   }
}

/* 52（PROCESS_SUPPORT1）与旧类 5 的关系：到 FilterRangeSupport 为止与 5 的结构同
 * 偏移同含义，其后追加 SupportLUT（前三个字段是入参，后四个是出参）。旧字段交给
 * 5 的回答函数写；查找表只在输入颜色空间是 CUSTOM 时回答（d3d12video.h 的查找表），其
 * 余情况四个出参为 0、Flags 是 NONE。
 *
 * CUSTOM 时输入流没有已定义的颜色空间，共用判定里输入一侧换成复合级之后的值：
 * 颜色空间取 ColorSpace3DLUTOutput，格式取 Format3DLUT（该空间是 YCbCr 时取
 * AYUV 作类型核对）；另外先核两张表的格式，不合时整组不支持、原因行写出那一项。
 */
_Static_assert(offsetof(D3D12DDI_VIDEO_PROCESS_SUPPORT1_DATA_0106, SupportLUT) ==
                  sizeof(D3D12DDI_VIDEO_PROCESS_SUPPORT_DATA_0032),
               "the fields of PROCESS_SUPPORT1 up to FilterRangeSupport match "
               "PROCESS_SUPPORT");

/* 查找表不支持的原因行：对象是能力类型与流号，字段是短词、取值是那一项的值；
 * 同一类型与字段只写第一次。 */
static void
process_lut_unsupported_line(unsigned long type, unsigned stream,
                             const char *field, const char *value)
{
   char key[64];

   snprintf(key, sizeof key, "process %lu %s", type, field);
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): Type=%lu: LUT compound not supported "
                  "(field=%s value=%s stream=%u), SupportFlags=NONE",
                  type, field, value, stream);
}

static HRESULT
answer_process_support1(D3D12DDI_HDEVICE hDrvDevice,
                        const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                        const struct d3d12_video_verdict *verdict,
                        char *summary, size_t summary_size)
{
   D3D12DDI_VIDEO_PROCESS_SUPPORT1_DATA_0106 *data =
      (D3D12DDI_VIDEO_PROCESS_SUPPORT1_DATA_0106 *)pArgs->pData;
   D3D12DDI_VIDEO_PROCESS_SUPPORT_DATA_0032 head;
   D3D12DDIARG_VIDEO_GETCAPS_0020 head_args = *pArgs;
   struct d3d12_video_lut_config_view lut;
   const unsigned long type = (unsigned long)pArgs->Type;
   const int custom =
      (uint32_t)data->InputSample.Format.ColorSpace ==
      D3D12_VIDEO_LUT_CUSTOM_COLOR_SPACE;
   char head_summary[160];
   char lut_value[64];
   const char *lut_why = NULL;
   uint32_t pair_format;
   uint32_t pair_color_space;
   HRESULT hr;

   /* 到 FilterRangeSupport 为止的字段按类 5 回答：布局相同，构造一份 _0032 版
    * 的输入交给同一个函数，回答抄回。查找表的四个出参先清零，三个入参不改。 */
   memset(&head, 0, sizeof head);
   memcpy(&head, data, sizeof head);
   VIDEO_CAPS_CLEAR_OUTPUTS(D3D12DDI_VIDEO_PROCESS_SUPPORT1_DATA_0106, data,
                            SupportLUT.Flags, SupportLUT.Dimension3DLUTFlags);

   memset(&lut, 0, sizeof lut);
   lut.ConfigFlags = D3D12_VIDEO_LUT_CONFIG_ENABLE;
   lut.Format1DLUT = (uint32_t)data->SupportLUT.Format1DLUT;
   lut.Format3DLUT = (uint32_t)data->SupportLUT.Format3DLUT;
   lut.ColorSpace3DLUTOutput = (uint32_t)data->SupportLUT.ColorSpace3DLUTOutput;
   if (custom) {
      /* 输入是 CUSTOM 时只有复合级一条路：表的格式不合即整组不支持（原因行在
       * 共用判定之前写出）。 */
      if (!d3d12_video_lut_format_ok(lut.Format1DLUT)) {
         snprintf(lut_value, sizeof lut_value, "%u", (unsigned)lut.Format1DLUT);
         lut_why = D3D12_VIDEO_LUT_WHY_FORMAT_1D;
      } else if (!d3d12_video_lut_format_ok(lut.Format3DLUT)) {
         snprintf(lut_value, sizeof lut_value, "%u", (unsigned)lut.Format3DLUT);
         lut_why = D3D12_VIDEO_LUT_WHY_FORMAT_3D;
      }
      if (lut_why != NULL) {
         VIDEO_CAPS_CLEAR_OUTPUTS(D3D12DDI_VIDEO_PROCESS_SUPPORT1_DATA_0106,
                                  data, SupportFlags, FilterRangeSupport);
         process_lut_unsupported_line(type, 0, lut_why, lut_value);
         snprintf(summary, summary_size,
                  "support1-process support=0 (%s) lut=none", lut_why);
         return S_OK;
      }
      /* 输入一侧换成复合级之后的值（d3d12video.h 的查找表：CUSTOM 时才走复合级）：
       * 颜色空间取 ColorSpace3DLUTOutput，格式取 Format3DLUT；该空间是 YCbCr
       * 时输入格式取 AYUV。原始输入颜色空间不改，留给下一次查询。 */
      d3d12_video_lut_pair_input(lut.Format3DLUT, lut.ColorSpace3DLUTOutput,
                                 &pair_format, &pair_color_space);
      head.InputSample.Format.Format = (DXGI_FORMAT)pair_format;
      head.InputSample.Format.ColorSpace =
         (DXGI_COLOR_SPACE_TYPE)pair_color_space;
   }

   head_args.pData = &head;
   head_args.DataSize = (UINT)sizeof head;
   hr = process_support_answer(hDrvDevice, &head_args, verdict, summary,
                               summary_size, custom ? 1 : 0);
   if (hr != S_OK)
      return hr;
   snprintf(head_summary, sizeof head_summary, "%s", summary);
   /* 只抄回答的出参：入参（含 CUSTOM 时换过的输入颜色空间）不改，原样留给下一次
    * 查询与调用方。 */
   memcpy((char *)data +
             offsetof(D3D12DDI_VIDEO_PROCESS_SUPPORT1_DATA_0106, SupportFlags),
          (const char *)&head +
             offsetof(D3D12DDI_VIDEO_PROCESS_SUPPORT_DATA_0032, SupportFlags),
          sizeof head -
             offsetof(D3D12DDI_VIDEO_PROCESS_SUPPORT_DATA_0032, SupportFlags));

   if (custom &&
       data->SupportFlags ==
          D3D12DDI_VIDEO_PROCESS_SUPPORT_FLAG_0022_SUPPORTED) {
      data->SupportLUT.Flags =
         (D3D12DDI_VIDEO_PROCESS_LUT_SUPPORT_FLAGS_0111_0)
            D3D12_VIDEO_LUT_SUPPORT_FLAGS;
      data->SupportLUT.Native1DLUTSize = D3D12_VIDEO_LUT_NATIVE_1D_SIZE;
      data->SupportLUT.Interpolation3DLUTFlags =
         (D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_SUPPORT_FLAGS_0106)
            D3D12_VIDEO_LUT_INTERP_FLAGS;
      data->SupportLUT.Dimension3DLUTFlags =
         (D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_SUPPORT_FLAGS_0106)
            D3D12_VIDEO_LUT_DIM_FLAGS;
      snprintf(summary, summary_size, "support1-process %s lut=0x%x/%u/0x%x/0x%x",
               head_summary, (unsigned)data->SupportLUT.Flags,
               (unsigned)data->SupportLUT.Native1DLUTSize,
               (unsigned)data->SupportLUT.Interpolation3DLUTFlags,
               (unsigned)data->SupportLUT.Dimension3DLUTFlags);
   } else {
      snprintf(summary, summary_size, "support1-process %s lut=none",
               head_summary);
   }
   return S_OK;
}

/* 53（PROCESSOR_SIZE2）与旧类 9 的关系：处理器描述换成 _0106 版（输入流描述多出
 * 表尾的 ConfigurationLUT），NodeMask、OutputStream、指针、NumInputStreams、
 * Protected 与两个池容量的偏移都不变。回答与 9 相同；两版结构同大小同布局由编译期
 * 断言核对。每路的查找表配置另核一次（与建立入口同一个函数）：CUSTOM 的流必须开
 * ENABLE 且配置有效，其余流必须不带任何位；不合返回 E_INVALIDARG 并写原因。路数
 * 超出私有区能放的份数时不逐路查：建立入口先按 stream-count 拒绝。 */
_Static_assert(sizeof(D3D12DDI_VIDEO_PROCESSOR_SIZE2_DATA_0106) ==
                  sizeof(D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0072),
               "the _0106 PROCESSOR_SIZE2 struct keeps the _0072 layout");
_Static_assert(offsetof(D3D12DDI_VIDEO_PROCESSOR_SIZE2_DATA_0106,
                        MemoryPoolL0Size) ==
                  offsetof(D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0072,
                           MemoryPoolL0Size),
               "the _0106 PROCESSOR_SIZE2 struct keeps the _0072 output "
               "offsets");

static HRESULT
answer_processor_size2(D3D12DDI_HDEVICE hDrvDevice,
                       const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                       const struct d3d12_video_verdict *verdict,
                       char *summary, size_t summary_size)
{
   D3D12DDI_VIDEO_PROCESSOR_SIZE2_DATA_0106 *data =
      (D3D12DDI_VIDEO_PROCESSOR_SIZE2_DATA_0106 *)pArgs->pData;
   struct d3d12_video_lut_config_view lut;
   const unsigned long type = (unsigned long)pArgs->Type;
   const char *why = NULL;
   char why_value[64];
   HRESULT hr;
   unsigned i;

   hr = answer_processor_size(hDrvDevice, pArgs, verdict, summary,
                              summary_size);
   if (hr != S_OK)
      return hr;
   if (data->pInputStreams == NULL ||
       data->NumInputStreams > D3D12_VIDEO_VP_MAX_STREAMS)
      return S_OK;
   for (i = 0; i < data->NumInputStreams; i++) {
      d3d12_video_vp_lut_view(&lut,
                              &data->pInputStreams[i].ConfigurationLUT);
      if (d3d12_video_vp_lut_stream_check(
             (uint32_t)data->pInputStreams[i].ColorSpace, &lut, &why, why_value,
             sizeof why_value))
         continue;
      {
         char key[64];

         snprintf(key, sizeof key, "process %lu %s", type, why);
         D3D12_LOG_ONCE(key,
                        "pfnGetCaps(video): Type=%lu: video processor LUT "
                        "configuration is invalid: stream=%u field=%s "
                        "value=%s, return E_INVALIDARG (0x80070057)",
                        type, i, why, why_value);
      }
      return E_INVALIDARG;
   }
   return S_OK;
}

/* 47～56 里本驱动不实现的能力类的原因行：对象是类型号，说明这一类的回答按不
 * 支持，字段与取值由调用方给；同一类只写第一次。 */
static void
video_caps_class_unsupported_line(unsigned long type, const char *field,
                                  const char *value)
{
   char key[D3D12_TYPE_KEY_LEN];

   d3d12_type_key_format(key, sizeof(key), type, ":class");
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps(video): Type=%lu: not supported by this driver "
                  "(this capability class is not implemented), %s=%s",
                  type, field, value);
}

/* 48（ENCODER_QPMAP_INPUT）：QP 图输入不支持，IsSupported=FALSE，其后三项出参 0。 */
static HRESULT
answer_encoder_qpmap_input(D3D12DDI_HDEVICE hDrvDevice,
                           const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                           const struct d3d12_video_verdict *verdict,
                           char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_QPMAP_INPUT_0103 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_QPMAP_INPUT_0103 *)pArgs->pData;

   (void)hDrvDevice;
   (void)verdict;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   VIDEO_CAPS_CLEAR_OUTPUTS(D3D12DDICAPS_VIDEO_ENCODER_QPMAP_INPUT_0103, data,
                            IsSupported, BlockSize);
   data->IsSupported = FALSE;
   video_caps_class_unsupported_line((unsigned long)pArgs->Type, "IsSupported",
                                     "FALSE");
   snprintf(summary, summary_size, "%s",
            "qpmap-input support=0 (not implemented)");
   return S_OK;
}

/* 49（ENCODER_DIRTY_REGIONS）：脏区域输入不支持，SupportFlags=NONE，偏好排序 0。 */
static HRESULT
answer_encoder_dirty_regions(D3D12DDI_HDEVICE hDrvDevice,
                             const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                             const struct d3d12_video_verdict *verdict,
                             char *summary, size_t summary_size)
{
   D3D12DDICAPS_ENCODER_DIRTY_REGIONS_0103 *data =
      (D3D12DDICAPS_ENCODER_DIRTY_REGIONS_0103 *)pArgs->pData;

   (void)hDrvDevice;
   (void)verdict;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   VIDEO_CAPS_CLEAR_OUTPUTS(D3D12DDICAPS_ENCODER_DIRTY_REGIONS_0103, data,
                            SupportFlags, MapSourcePreferenceRanking);
   data->SupportFlags =
      (D3D12DDI_VIDEO_ENCODER_DIRTY_REGIONS_SUPPORT_FLAGS_0104)
         D3D12DDI_VIDEO_ENCODER_DIRTY_REGIONS_SUPPORT_FLAG_0104_NONE;
   video_caps_class_unsupported_line((unsigned long)pArgs->Type, "SupportFlags",
                                     "NONE");
   snprintf(summary, summary_size, "%s",
            "dirty-regions support=0 (not implemented)");
   return S_OK;
}

/* 50（ENCODER_MOTION_SEARCH）：运动搜索不支持，SupportFlags=NONE，其后五项出参 0。 */
static HRESULT
answer_encoder_motion_search(D3D12DDI_HDEVICE hDrvDevice,
                             const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
                             const struct d3d12_video_verdict *verdict,
                             char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_MOTION_SEARCH_0107 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_MOTION_SEARCH_0107 *)pArgs->pData;

   (void)hDrvDevice;
   (void)verdict;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   VIDEO_CAPS_CLEAR_OUTPUTS(D3D12DDICAPS_VIDEO_ENCODER_MOTION_SEARCH_0107, data,
                            SupportFlags, MotionUnitPrecisionSupport);
   data->SupportFlags =
      (D3D12DDI_VIDEO_ENCODER_MOTION_SEARCH_SUPPORT_FLAGS_0107)
         D3D12DDI_VIDEO_ENCODER_MOTION_SEARCH_SUPPORT_FLAG_0107_NONE;
   video_caps_class_unsupported_line((unsigned long)pArgs->Type, "SupportFlags",
                                     "NONE");
   snprintf(summary, summary_size, "%s",
            "motion-search support=0 (not implemented)");
   return S_OK;
}

/* 51（ENCODER_RESOLVE_INPUT_PARAM_LAYOUT）：输入映射的布局解析不支持，
 * IsSupported=FALSE，最大缓冲分配大小 0。 */
static HRESULT
answer_encoder_resolve_input_layout(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
   const struct d3d12_video_verdict *verdict,
   char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT_0103 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT_0103 *)pArgs->pData;

   (void)hDrvDevice;
   (void)verdict;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   VIDEO_CAPS_CLEAR_OUTPUTS(
      D3D12DDICAPS_VIDEO_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT_0103, data,
      IsSupported, MaxResolvedBufferAllocationSize);
   data->IsSupported = FALSE;
   video_caps_class_unsupported_line((unsigned long)pArgs->Type, "IsSupported",
                                     "FALSE");
   snprintf(summary, summary_size, "%s",
            "resolve-layout support=0 (not implemented)");
   return S_OK;
}

/* 56（ENCODER_RATE_CONTROL_FRAME_ANALYSIS）：帧分析的码率控制不支持，
 * SupportFlags=NONE（结构里只有这一项出参，其余是入参）。 */
static HRESULT
answer_encoder_rc_frame_analysis(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs,
   const struct d3d12_video_verdict *verdict,
   char *summary, size_t summary_size)
{
   D3D12DDICAPS_VIDEO_ENCODER_RATE_CONTROL_FRAME_ANALYSIS_DATA_0110_0 *data =
      (D3D12DDICAPS_VIDEO_ENCODER_RATE_CONTROL_FRAME_ANALYSIS_DATA_0110_0 *)
         pArgs->pData;

   (void)hDrvDevice;
   (void)verdict;
   if (!decode_node_ok(pArgs, data->NodeIndex))
      return E_INVALIDARG;
   data->SupportFlags =
      (D3D12DDICAPS_VIDEO_ENCODER_RATE_CONTROL_FRAME_ANALYSIS_SUPPORT_FLAGS_0110_0)
         D3D12DDICAPS_VIDEO_ENCODER_RATE_CONTROL_FRAME_ANALYSIS_SUPPORT_FLAG_0110_0_NONE;
   video_caps_class_unsupported_line((unsigned long)pArgs->Type, "SupportFlags",
                                     "NONE");
   snprintf(summary, summary_size, "%s",
            "frame-analysis support=0 (not implemented)");
   return S_OK;
}

/* ---- 可收的结构大小与回答表 -------------------------------------------------- */

/* 每类在 WDK 头（10.0.26100 的 d3d12umddi.h）里的各版数据结构；同一类有几版就
 * 收几个大小，按大小认版本。44（ENCODER_FRAME_SUBREGION_LAYOUT_CONFIG）的数据
 * 结构是 FEATURE_DATA 版（头文件里没有 *_TYPE_VIDEO_*_DATA_ 命名的那一份）。 */
static const UINT vsz_decode_support[] = {
   sizeof(D3D12DDI_VIDEO_DECODE_SUPPORT_DATA_0020),
};
static const UINT vsz_decode_profiles[] = {
   sizeof(D3D12DDI_VIDEO_DECODE_PROFILES_DATA_0020),
};
static const UINT vsz_decode_formats[] = {
   sizeof(D3D12DDI_VIDEO_DECODE_FORMATS_DATA_0020),
};
static const UINT vsz_decode_conversion[] = {
   sizeof(D3D12DDI_VIDEO_DECODE_CONVERSION_SUPPORT_DATA_0032),
};
static const UINT vsz_decode_bes[] = {
   sizeof(D3D12DDI_VIDEO_DECODE_BITSTREAM_ENCRYPTION_SCHEMES_DATA_0020),
};
static const UINT vsz_process_support[] = {
   sizeof(D3D12DDI_VIDEO_PROCESS_SUPPORT_DATA_0032),
};
static const UINT vsz_process_max_streams[] = {
   sizeof(D3D12DDI_VIDEO_PROCESS_MAX_INPUT_STREAMS_DATA_0020),
};
static const UINT vsz_process_reference_info[] = {
   sizeof(D3D12DDI_VIDEO_PROCESS_REFERENCE_INFO_DATA_0020),
};
static const UINT vsz_decoder_heap_size[] = {
   sizeof(D3D12DDI_VIDEO_DECODER_HEAP_SIZE_DATA_0033),
   sizeof(D3D12DDI_VIDEO_DECODER_HEAP_SIZE_DATA_0072),
};
static const UINT vsz_processor_size[] = {
   sizeof(D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0032),
   sizeof(D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0043),
   sizeof(D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0072),
};
static const UINT vsz_decode_profile_count[] = {
   sizeof(D3D12DDI_VIDEO_DECODE_PROFILE_COUNT_DATA_0032),
};
static const UINT vsz_decode_format_count[] = {
   sizeof(D3D12DDI_VIDEO_DECODE_FORMAT_COUNT_DATA_0032),
};
static const UINT vsz_decode_bes_count[] = {
   sizeof(D3D12DDI_VIDEO_DECODE_BITSTREAM_ENCRYPTION_SCHEME_COUNT_DATA_0032),
};
static const UINT vsz_crypto_session_support[] = {
   sizeof(D3D12DDI_VIDEO_CRYPTO_SESSION_SUPPORT_DATA_0030),
};
static const UINT vsz_cp_system_count[] = {
   sizeof(D3D12DDI_VIDEO_CONTENT_PROTECTION_SYSTEM_COUNT_DATA_0030),
};
static const UINT vsz_cp_system_support[] = {
   sizeof(D3D12DDI_VIDEO_CONTENT_PROTECTION_SYSTEM_SUPPORT_DATA_0030),
};
static const UINT vsz_crypto_transform_support[] = {
   sizeof(D3D12DDI_VIDEO_CRYPTO_SESSION_TRANSFORM_SUPPORT_DATA_0030),
};
static const UINT vsz_decode_histogram[] = {
   sizeof(D3D12DDI_VIDEO_DECODE_HISTOGRAM_DATA_0041),
};
static const UINT vsz_feature_area[] = {
   sizeof(D3D12DDI_VIDEO_FEATURE_AREA_SUPPORT_DATA_0053),
};
static const UINT vsz_motion_estimator[] = {
   sizeof(D3D12DDI_VIDEO_MOTION_ESTIMATOR_DATA_0053),
   sizeof(D3D12DDI_VIDEO_MOTION_ESTIMATOR_DATA_0060),
};
static const UINT vsz_motion_estimator_size[] = {
   sizeof(D3D12DDI_VIDEO_MOTION_ESTIMATOR_SIZE_DATA_0053),
   sizeof(D3D12DDI_VIDEO_MOTION_ESTIMATOR_SIZE_DATA_0060),
};
static const UINT vsz_ext_cmd_count[] = {
   sizeof(D3D12DDI_VIDEO_EXTENSION_COMMAND_COUNT_DATA_0063),
};
static const UINT vsz_ext_cmds[] = {
   sizeof(D3D12DDI_VIDEO_EXTENSION_COMMANDS_DATA_0063),
};
static const UINT vsz_ext_param_count[] = {
   sizeof(D3D12DDI_VIDEO_EXTENSION_COMMAND_PARAMETER_COUNT_DATA_0063),
};
static const UINT vsz_ext_params[] = {
   sizeof(D3D12DDI_VIDEO_EXTENSION_COMMAND_PARAMETERS_DATA_0063),
};
static const UINT vsz_ext_caps[] = {
   sizeof(D3D12DDI_VIDEO_EXTENSION_COMMAND_CAPS_DATA_0063),
};
static const UINT vsz_ext_size[] = {
   sizeof(D3D12DDI_VIDEO_EXTENSION_COMMAND_SIZE_DATA_0063),
};
static const UINT vsz_decode_protected[] = {
   sizeof(D3D12DDI_VIDEO_DECODE_PROTECTED_RESOURCES_DATA_0072),
};
static const UINT vsz_process_protected[] = {
   sizeof(D3D12DDI_VIDEO_PROCESS_PROTECTED_RESOURCES_DATA_0072),
};
static const UINT vsz_me_protected[] = {
   sizeof(D3D12DDI_VIDEO_MOTION_ESTIMATOR_PROTECTED_RESOURCES_DATA_0072),
};
static const UINT vsz_enc_codec[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_CODEC_DATA_0080),
};
static const UINT vsz_enc_profile_level[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_PROFILE_LEVEL_DATA_0080_2),
};
static const UINT vsz_enc_ratios_count[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_OUTPUT_RESOLUTION_RATIOS_COUNT_DATA_0080_2),
};
static const UINT vsz_enc_output_resolution[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_OUTPUT_RESOLUTION_DATA_0080_2),
};
static const UINT vsz_enc_input_format[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_INPUT_FORMAT_DATA_0080_2),
};
static const UINT vsz_enc_rc_mode[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_RATE_CONTROL_MODE_DATA_0080),
};
static const UINT vsz_enc_intra_refresh[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_INTRA_REFRESH_MODE_DATA_0080_2),
};
static const UINT vsz_enc_subregion_mode[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_DATA_0080_2),
};
static const UINT vsz_enc_heap_size[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_HEAP_SIZE_DATA_0080_2),
};
static const UINT vsz_enc_codec_cfg_support[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_DATA_0080_2),
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_DATA_0082_0),
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_DATA_0083_0),
};
static const UINT vsz_enc_support[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0080_2),
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0082_0),
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0083_0),
};
static const UINT vsz_enc_pic_ctrl_support[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT_DATA_0080_2),
};
static const UINT vsz_enc_res_requirements[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS_DATA_0080_2),
};
static const UINT vsz_enc_subregion_config[] = {
   sizeof(D3D12DDI_FEATURE_DATA_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_CONFIG_0095),
};
static const UINT vsz_enc_support1[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT1_DATA_0096),
};
static const UINT vsz_architecture[] = {
   sizeof(D3D12DDICAPS_TYPE_VIDEO_ARCHITECTURE_DATA_0098),
};
/* 视频特性版本 44 增加的十类。47、48、50、51、54、55、56 各一版；49 的类名不带
 * VIDEO（头文件的 D3D12DDICAPS_ENCODER_DIRTY_REGIONS_0103）。 */
static const UINT vsz_enc_res_requirements1[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS1_DATA_0102),
};
static const UINT vsz_enc_qpmap_input[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_QPMAP_INPUT_0103),
};
static const UINT vsz_enc_dirty_regions[] = {
   sizeof(D3D12DDICAPS_ENCODER_DIRTY_REGIONS_0103),
};
static const UINT vsz_enc_motion_search[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_MOTION_SEARCH_0107),
};
static const UINT vsz_enc_resolve_layout[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT_0103),
};
static const UINT vsz_process_support1[] = {
   sizeof(D3D12DDI_VIDEO_PROCESS_SUPPORT1_DATA_0106),
};
static const UINT vsz_processor_size2[] = {
   sizeof(D3D12DDI_VIDEO_PROCESSOR_SIZE2_DATA_0106),
};
static const UINT vsz_enc_support2[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT2_DATA_0107),
};
static const UINT vsz_enc_heap_size1[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_HEAP_SIZE_DATA_0110_0),
};
static const UINT vsz_enc_frame_analysis[] = {
   sizeof(D3D12DDICAPS_VIDEO_ENCODER_RATE_CONTROL_FRAME_ANALYSIS_DATA_0110_0),
};

/* 56 类的回答表：按类型值升序（头文件的枚举没有 17）。解码、处理、运动估计、
 * 扩展命令、加密与内容保护、架构、编码与视频特性版本 44 新增的十类都已回答。 */
static const struct d3d12_video_caps_entry d3d12_video_caps_answers[] = {
   /* 解码能力 11 类（本包回答）。 */
   { D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_SUPPORT, vsz_decode_support,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_decode_support), answer_decode_support },
   { D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_PROFILES, vsz_decode_profiles,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_decode_profiles),
     answer_decode_profiles },
   { D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_FORMATS, vsz_decode_formats,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_decode_formats), answer_decode_formats },
   { D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_CONVERSION_SUPPORT,
     vsz_decode_conversion,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_decode_conversion),
     answer_decode_conversion },
   { D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_BITSTREAM_ENCRYPTION_SCHEMES,
     vsz_decode_bes, D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_decode_bes),
     answer_decode_schemes },
   /* 处理能力 5 类（本包回答：支持判定按公共层格式表与转换核对）。 */
   { D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_SUPPORT, vsz_process_support,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_process_support),
     answer_process_support },
   { D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_MAX_INPUT_STREAMS,
     vsz_process_max_streams,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_process_max_streams),
     answer_process_max_streams },
   { D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_REFERENCE_INFO,
     vsz_process_reference_info,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_process_reference_info),
     answer_process_reference_info },
   /* DECODER_HEAP_SIZE（解码器堆的大小经 C 外壳的 vcore_c_dec_heap_bytes 取）。 */
   { D3D12DDICAPS_TYPE_VIDEO_0032_DECODER_HEAP_SIZE, vsz_decoder_heap_size,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_decoder_heap_size),
     answer_decoder_heap_size },
   /* PROCESSOR_SIZE（处理器没有常量块，L0、L1 都答规则头的常量）。 */
   { D3D12DDICAPS_TYPE_VIDEO_0032_PROCESSOR_SIZE, vsz_processor_size,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_processor_size),
     answer_processor_size },
   /* 三个解码计数（本包回答）。 */
   { D3D12DDICAPS_TYPE_VIDEO_0032_DECODE_PROFILE_COUNT,
     vsz_decode_profile_count,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_decode_profile_count),
     answer_decode_profile_count },
   { D3D12DDICAPS_TYPE_VIDEO_0032_DECODE_FORMAT_COUNT,
     vsz_decode_format_count,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_decode_format_count),
     answer_decode_format_count },
   { D3D12DDICAPS_TYPE_VIDEO_0032_DECODE_BITSTREAM_ENCRYPTION_SCHEME_COUNT,
     vsz_decode_bes_count,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_decode_bes_count),
     answer_decode_scheme_count },
   /* 加密与内容保护 4 类（不报内容保护特性，返回 E_INVALIDARG 并写原因）。 */
   { D3D12DDICAPS_TYPE_VIDEO_0032_CRYPTO_SESSION_SUPPORT,
     vsz_crypto_session_support,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_crypto_session_support),
     answer_crypto_unavailable },
   { D3D12DDICAPS_TYPE_VIDEO_0032_CONTENT_PROTECTION_SYSTEM_COUNT,
     vsz_cp_system_count,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_cp_system_count),
     answer_crypto_unavailable },
   { D3D12DDICAPS_TYPE_VIDEO_0032_CONTENT_PROTECTION_SYSTEM_SUPPORT,
     vsz_cp_system_support,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_cp_system_support),
     answer_crypto_unavailable },
   { D3D12DDICAPS_TYPE_VIDEO_0032_CRYPTO_SESSION_TRANSFORM_SUPPORT,
     vsz_crypto_transform_support,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_crypto_transform_support),
     answer_crypto_unavailable },
   /* DECODE_HISTOGRAM（本包回答）。 */
   { D3D12DDICAPS_TYPE_VIDEO_0040_DECODE_HISTOGRAM, vsz_decode_histogram,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_decode_histogram),
     answer_decode_histogram },
   /* FEATURE_AREA_SUPPORT（本包回答的一类）。 */
   { D3D12DDICAPS_TYPE_VIDEO_0053_FEATURE_AREA_SUPPORT, vsz_feature_area,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_feature_area), answer_feature_area },
   /* 运动估计 3 类（本包回答：NONE 与全 0）。 */
   { D3D12DDICAPS_TYPE_VIDEO_0053_MOTION_ESTIMATOR, vsz_motion_estimator,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_motion_estimator),
     answer_motion_estimator },
   { D3D12DDICAPS_TYPE_VIDEO_0053_MOTION_ESTIMATOR_SIZE,
     vsz_motion_estimator_size,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_motion_estimator_size),
     answer_motion_estimator_size },
   /* 视频扩展命令 6 类（COUNT 答 0 条，其余五类返回 E_INVALIDARG 并写原因）。 */
   { D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_COUNT,
     vsz_ext_cmd_count, D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_ext_cmd_count),
     answer_ext_cmd_count },
   { D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMANDS, vsz_ext_cmds,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_ext_cmds),
     answer_ext_cmds_unavailable },
   { D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_PARAMETER_COUNT,
     vsz_ext_param_count,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_ext_param_count),
     answer_ext_cmds_unavailable },
   { D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_PARAMETERS,
     vsz_ext_params, D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_ext_params),
     answer_ext_cmds_unavailable },
   { D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_CAPS, vsz_ext_caps,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_ext_caps),
     answer_ext_cmds_unavailable },
   { D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_SIZE, vsz_ext_size,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_ext_size),
     answer_ext_cmds_unavailable },
   /* 解码的受保护资源（本包回答）。 */
   { D3D12DDICAPS_TYPE_VIDEO_0072_DECODE_PROTECTED_RESOURCES,
     vsz_decode_protected,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_decode_protected),
     answer_decode_protected },
   /* 处理与运动估计的受保护资源（本包回答：NONE）。 */
   { D3D12DDICAPS_TYPE_VIDEO_0072_PROCESS_PROTECTED_RESOURCES,
     vsz_process_protected,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_process_protected),
     answer_process_protected },
   { D3D12DDICAPS_TYPE_VIDEO_0072_MOTION_ESTIMATOR_PROTECTED_RESOURCES,
     vsz_me_protected,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_me_protected), answer_me_protected },
   /* 编码能力 15 类（本节回答）。 */
   { D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC, vsz_enc_codec,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_codec), answer_encoder_codec },
   { D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_PROFILE_LEVEL,
     vsz_enc_profile_level,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_profile_level),
     answer_encoder_profile_level },
   { D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_OUTPUT_RESOLUTION_RATIOS_COUNT,
     vsz_enc_ratios_count,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_ratios_count),
     answer_encoder_ratios_count },
   { D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_OUTPUT_RESOLUTION,
     vsz_enc_output_resolution,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_output_resolution),
     answer_encoder_output_resolution },
   { D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_INPUT_FORMAT,
     vsz_enc_input_format,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_input_format),
     answer_encoder_input_format },
   { D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_RATE_CONTROL_MODE,
     vsz_enc_rc_mode, D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_rc_mode),
     answer_encoder_rc_mode },
   { D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_INTRA_REFRESH_MODE,
     vsz_enc_intra_refresh,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_intra_refresh),
     answer_encoder_intra_refresh },
   { D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_FRAME_SUBREGION_LAYOUT_MODE,
     vsz_enc_subregion_mode,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_subregion_mode),
     answer_encoder_subregion_mode },
   /* ENCODER_HEAP_SIZE（编码器堆的 L0 容量经 d3d12_video_enc_heap_bytes 汇总）。 */
   { D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_HEAP_SIZE, vsz_enc_heap_size,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_heap_size),
     answer_encoder_heap_size },
   { D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC_CONFIGURATION_SUPPORT,
     vsz_enc_codec_cfg_support,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_codec_cfg_support),
     answer_encoder_codec_config },
   /* ENCODER_SUPPORT（三版结构在回答函数里按大小分派）。 */
   { D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_SUPPORT, vsz_enc_support,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_support),
     answer_encoder_support },
   { D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT,
     vsz_enc_pic_ctrl_support,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_pic_ctrl_support),
     answer_encoder_pic_ctrl_support },
   { D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_RESOURCE_REQUIREMENTS,
     vsz_enc_res_requirements,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_res_requirements),
     answer_encoder_resource_requirements },
   { D3D12DDICAPS_TYPE_VIDEO_0095_ENCODER_FRAME_SUBREGION_LAYOUT_CONFIG,
     vsz_enc_subregion_config,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_subregion_config),
     answer_encoder_subregion_config },
   /* ENCODER_SUPPORT1（_0083_0 的输入加两项新参数）。 */
   { D3D12DDICAPS_TYPE_VIDEO_0096_ENCODER_SUPPORT1, vsz_enc_support1,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_support1),
     answer_encoder_support1 },
   /* 架构 1 类（本包回答：IOCoherent TRUE）。 */
   { D3D12DDICAPS_TYPE_VIDEO_0098_ARCHITECTURE, vsz_architecture,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_architecture), answer_architecture },
   /* 视频特性版本 44 新增的十类（47～56）。47、54、55 由旧类的回答推出，52、53
    * 由现有处理能力的回答推出；48、49、50、51、56 回答不支持并写一行原因。 */
   { D3D12DDICAPS_TYPE_VIDEO_0102_ENCODER_RESOURCE_REQUIREMENTS1,
     vsz_enc_res_requirements1,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_res_requirements1),
     answer_encoder_resource_requirements1 },
   { D3D12DDICAPS_TYPE_VIDEO_0103_ENCODER_QPMAP_INPUT, vsz_enc_qpmap_input,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_qpmap_input),
     answer_encoder_qpmap_input },
   { D3D12DDICAPS_TYPE_VIDEO_0103_ENCODER_DIRTY_REGIONS, vsz_enc_dirty_regions,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_dirty_regions),
     answer_encoder_dirty_regions },
   { D3D12DDICAPS_TYPE_VIDEO_0107_ENCODER_MOTION_SEARCH, vsz_enc_motion_search,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_motion_search),
     answer_encoder_motion_search },
   { D3D12DDICAPS_TYPE_VIDEO_0103_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT,
     vsz_enc_resolve_layout,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_resolve_layout),
     answer_encoder_resolve_input_layout },
   { D3D12DDICAPS_TYPE_VIDEO_0106_PROCESS_SUPPORT1, vsz_process_support1,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_process_support1),
     answer_process_support1 },
   { D3D12DDICAPS_TYPE_VIDEO_0106_PROCESSOR_SIZE2, vsz_processor_size2,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_processor_size2),
     answer_processor_size2 },
   { D3D12DDICAPS_TYPE_VIDEO_0107_ENCODER_SUPPORT2, vsz_enc_support2,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_support2),
     answer_encoder_support2 },
   { D3D12DDICAPS_TYPE_VIDEO_0110_ENCODER_HEAP_SIZE1, vsz_enc_heap_size1,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_heap_size1),
     answer_encoder_heap_size1 },
   { D3D12DDICAPS_TYPE_VIDEO_0110_ENCODER_RATE_CONTROL_FRAME_ANALYSIS,
     vsz_enc_frame_analysis,
     D3D12_VIDEO_CAPS_N_ELEMENTS(vsz_enc_frame_analysis),
     answer_encoder_rc_frame_analysis },
};

/* 56 类的回答表：56 个类型各一次（头文件的枚举 0～56 里没有 17）。 */
_Static_assert(sizeof(d3d12_video_caps_answers) /
                     sizeof(d3d12_video_caps_answers[0]) == 56,
               "the video caps answer table covers the 56 D3D12DDICAPS_TYPE_"
               "VIDEO_0020 values");

static const struct d3d12_video_caps_entry *
video_caps_find(D3D12DDICAPS_TYPE_VIDEO_0020 type)
{
   size_t i;

   for (i = 0; i < D3D12_VIDEO_CAPS_N_ELEMENTS(d3d12_video_caps_answers);
        i++) {
      if (d3d12_video_caps_answers[i].type == type)
         return &d3d12_video_caps_answers[i];
   }
   return NULL;
}

/* DataSize 是不是该类型在回答表里列出的某一版结构大小。 */
static int
video_caps_size_accepted(const struct d3d12_video_caps_entry *entry,
                         UINT data_size)
{
   unsigned i;

   for (i = 0; i < entry->data_size_count; i++) {
      if (entry->data_sizes[i] == data_size)
         return 1;
   }
   return 0;
}

/* 可收的大小写成逗号分隔的列表，供错误行使用。 */
static void
video_caps_sizes_text(const struct d3d12_video_caps_entry *entry, char *out,
                      size_t out_size)
{
   size_t used = 0;
   unsigned i;

   out[0] = '\0';
   for (i = 0; i < entry->data_size_count && used < out_size; i++) {
      int n = snprintf(out + used, out_size - used, i == 0 ? "%u" : ",%u",
                       (unsigned)entry->data_sizes[i]);

      if (n < 0 || (size_t)n >= out_size - used)
         break;
      used += (size_t)n;
   }
}

/* ---- pfnGetCaps 的实现 ------------------------------------------------------- */

HRESULT APIENTRY
d3d12_video_caps_getcaps(D3D12DDI_HDEVICE hDrvDevice,
                         const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs)
{
   const struct d3d12_video_caps_entry *entry;
   struct d3d12_video_verdict verdict;
   /* 41 号（ENCODER_SUPPORT）的摘要最长约 120 字节。 */
   char summary[192];
   char accepted[96];
   char key[D3D12_TYPE_KEY_LEN];
   unsigned long type;
   const char *pdata_text;
   HRESULT hr;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("video null pArgs",
                     "pfnGetCaps(video): invalid argument: pArgs is NULL, "
                     "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (hDrvDevice.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("video null device",
                     "pfnGetCaps(video): invalid argument: hDrvDevice is "
                     "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }

   type = (unsigned long)pArgs->Type;
   pdata_text = pArgs->pData ? "non-NULL" : "NULL";
   entry = video_caps_find(pArgs->Type);
   if (entry == NULL) {
      d3d12_type_key_format(key, sizeof(key), type, ":unsupported");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps(video): unsupported Type=%lu DataSize=%u "
                     "pData=%s (not in the video answer table), return "
                     "E_NOTIMPL (0x80004001)",
                     type, (unsigned)pArgs->DataSize, pdata_text);
      d3d12_log_verbose("pfnGetCaps(video): Type=%lu DataSize=%u pData=%s, "
                        "ret=0x%08x (unsupported)",
                        type, (unsigned)pArgs->DataSize, pdata_text,
                        (unsigned)E_NOTIMPL);
      return E_NOTIMPL;
   }

   if (pArgs->pData == NULL ||
       !video_caps_size_accepted(entry, pArgs->DataSize)) {
      video_caps_sizes_text(entry, accepted, sizeof(accepted));
      d3d12_type_key_format(key, sizeof(key), type, ":invalid");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps(video): invalid argument: Type=%lu "
                     "DataSize=%u pData=%s (accepted DataSize=%s), return "
                     "E_INVALIDARG (0x80070057)",
                     type, (unsigned)pArgs->DataSize, pdata_text, accepted);
      d3d12_log_verbose("pfnGetCaps(video): Type=%lu DataSize=%u pData=%s, "
                        "ret=0x%08x (size or pointer)",
                        type, (unsigned)pArgs->DataSize, pdata_text,
                        (unsigned)E_INVALIDARG);
      return E_INVALIDARG;
   }

   /* 设备第一次视频查询（通过大小核对的那一次）取视频事实并写一行三类判定；
    * 事实挂在适配器上，同一适配器的多台设备只读一轮。 */
   video_verdict_for_device(hDrvDevice, &verdict);

   summary[0] = '\0';
   hr = entry->answer(hDrvDevice, pArgs, &verdict, summary, sizeof(summary));
   if (FAILED(hr)) {
      /* 失败的回答（扩展命令与内容保护的 E_INVALIDARG）有自己的原因行，不再
       * 写一行失败。 */
   } else {
      d3d12_type_key_format(key, sizeof(key), type, ":answer");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps(video): Type=%lu DataSize=%u answer=%s",
                     type, (unsigned)pArgs->DataSize, summary);
   }
   d3d12_log_verbose("pfnGetCaps(video): Type=%lu DataSize=%u pData=%s, "
                     "ret=0x%08x answer=\"%s\"",
                     type, (unsigned)pArgs->DataSize, pdata_text,
                     (unsigned)hr, summary);
   return hr;
}
