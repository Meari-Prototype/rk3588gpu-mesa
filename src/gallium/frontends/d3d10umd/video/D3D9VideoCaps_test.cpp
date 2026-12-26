/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9VideoCaps_test.cpp --
 *    D3D9 视频能力纯逻辑（D3D9VideoCaps.h）的 PC 单测。二十六组输入：
 *      1. 视频类 D3DDDICAPS_TYPE 的分流表：26 个类型（14～33、36～41）逐个
 *         点名，34（Gamma）与 35（叠加）不在表里，组名与分组的归属逐值核对。
 *      2. 类型记号位与返回值常量：26 个视频类型的记号位在界内、两两不同，同一
 *         类型只写第一次（与 D3D9WarnOncef 的 InterlockedCompareExchange 同一
 *         口径仿真）。四组的回答见第 7～13 组（解码）、第 14～20 组（视频处理
 *         与扩展设备）与第 21 组（DXVA-HD）。
 *      3. 四种视频格式（NV12、P010、YUY2、AYUV）的格式表行与 FORMATOP 位：位
 *         依据逐位核对，四种都只报像素尺寸与离屏表面（0x5000），纹理与两种渲染
 *         目标都不报，显示模式、3D 加速、叠加与平面也不报。
 *      4. 四种格式的平面别名：与 D3D11 一侧同一套（亮度 R8/R16、色度
 *         R8G8/R16G16、两种打包格式一个 R8G8B8A8）。
 *      5. VIDEO_STATE 的门槛：版本 2、3、4、5 与过短的出参逐个输入，另输入
 *         开发板实测的五项读数（正常上电 Size 104、Version 2、Nodes 3、
 *         VideoEnable 1、Running 1；VideoEnable = 0 时 Nodes 1、Running 0；
 *         版本 1 的内核回填 64 字节、Nodes 2）。
 *      6. 一次读数的汇总行（公共层 VideoCore.h 的拼法）：正常读数与读失败两行
 *         的字段逐个核对；两个列表按开发板实测读数拼出，容量不够时截断。
 *      7. 解码目标格式：D3D9 的 FOURCC 与 D3D11 的 DXGI 值互换；六个 profile
 *         各报几种输出格式（8 位 NV12、10 位 P010、AV1 两种）与写出的字节。
 *      8. 压缩缓冲的两套编号：DXVA 1～9 与 D3DDDIFORMAT 150～158 互换，两端
 *         边界之外回 0。
 *      9. 压缩缓冲的建法：宽度即字节数、高 1、Pool 取 STAGINGMEM；十二种格式 ×
 *         两种尺寸 × 每一类缓冲，字节数取 D3D11 一侧同一组函数，写出四个 UINT
 *         逐值核对；VDPU121 的六行已按格式回答（MPEG 系四类、VP8 三类），类型
 *         在 DXVA 编号 1～7 里。
 *     10. 解码配置：三个加密 GUID 是 DXVA_NoEncrypt、ConfigBitstreamRaw 为
 *         H.264 的 2 与其余格式的 1、其余字段为 0；按 DXVADDI_CONFIGPICTUREDECODE
 *         的字段次序核对整 100 字节。
 *     11. 八个类型的出参长度：计数一类 4 字节、列表一类 行数 × 元素字节数。
 *     12. 带 GUID 的六类的入参核对：七个原因按次序取第一个不成立的。
 *     13. 组合：两个专利开关开与关、AV1 节点有与无、视频不可用，报出的 GUID
 *         表与 D3D11 一侧同一个计划逐项相同。
 *     14. 视频处理设备 GUID：逐行与 bob 两个的 16 字节、按字节比对；改一位、
 *         全 0（GUID 未定）与空指针都不认。
 *     15. 渲染目标格式（6 种）与子流格式（9 种）的表、可用作主流的四种视频
 *         格式；未定值与 RGB 格式不受理。
 *     16. DXVADDI_VIDEOPROCESSORCAPS 的九个字段与 36 字节出参：参考帧数 0、
 *         ProcAmp 四项、九个操作位、降噪与细节增强不报；逐行与 bob 的去隔行
 *         技术不同。
 *     17. ProcAmp 四项的 16.16 定点范围与出参字节；未定（PROCAMP_NONE）、多位
 *         与越界位不受理。
 *     18. 滤镜属性 12 个序号的名字与越界值；12 个都属降噪与细节增强。
 *     19. 入参核对的八个原因按次序取第一个不成立的、filter-unsupported 一项；
 *         十二个类型的出参长度；扩展设备三类（计数 0、列表与能力拒绝）。
 *     20. 真实输入：把四个结构的判定项逐个输入，含六个子枚举的未定值、
 *         D3DDDIFMT_UNKNOWN、PROCAMP_NONE、滤镜 0 与 13、GUID 改一位。
 *     21. DXVA-HD 六类的出参：`Caps3` 只多 `D3DCAPS3_DXVAHD` 一位；设备能力
 *         44 字节（三个换算位、alpha 填充与旋转、四个滤镜、8 路输入）；输入
 *         6 种与输出 2 种格式；两个处理器 36 字节（GUID、过去与将来帧数 0、
 *         自定帧率 0、逐行与 bob 的去隔行技术）；自定帧率 0 项；四个 ProcAmp
 *         滤镜的 16 字节范围与七个序号。
 *     22. 两个专利开关的 D3DKMT 读数换算（RegSwitchReadFromKmt）：逐行输入
 *         nt、status、size、dword，键里没有值 0xC0000034 归 missing、类型不符
 *         0xC000000D 归 wrong-type、其余非 0 的 nt 归 call-failed（hr 带原
 *         值）；nt = 0 时按回执状态判（读到 1 与别的值、缓冲不够、回执失败、
 *         SDK 之外的状态）。
 *
 *     23. 节点映射（D3D9 一侧）：两组内核节点表——VideoAv1=1、VideoEnc=1（节点
 *         1 VDPU381、2 VDPU981、3 VEPU580）与 VideoAv1=0、VideoEnc=1（节点 1
 *         VDPU381、2 VEPU580）——按节点元数据记下映射，走 D3D9 的计划与解码组的
 *         GUID 表：后一组时 AV1 不报。第 5、6、13 组的读数各配同一台内核的节点映射。
 *     24. VDPU121 的六行：DECODE_PROFILE_MAX 等于 18；VideoAv1=1、VideoEnc=1（映射
 *         1 2 3 0 0）下解码组的 GUID 与次序与起点相同、六行状态 node-unavailable；
 *         VDPU121 有节点（映射 1 2 3 4 0）时十二行都报出，前六行次序不变、六个
 *         旧格式按表序在后，解码组十二个 GUID；JPEG 六行报库未就绪，按 d3d9 列
 *         过滤后不报出，霍夫曼表的 DXVA 编号 10 换算不出格式：
 *         CompressedFormatOfDxvaType(10) 为 0，DecodeBufferDescOf(10, 2176) 的
 *         格式、宽高与 Pool 都为 0；汇总行的两个列表依次写出各行的名字与原因，
 *         行长不超过汇总行的缓冲。
 *     25. 自适应去隔行的第三张表：第三个设备（驱动自定的 GUID）在 IEP2 可用时
 *         列进隔行的设备列表、能力报过去 1、将来 1、0xC0，其余字段同 bob 设备；
 *         不可用时与起点逐字段相同（列表与能力都不变，原有用例不改即过）。
 *         DXVA-HD 的处理器计数 2 → 3、GETVPCAPS 的项数与出参字节、第三个处理器
 *         的 GUID 与过去 1、将来 1、ProcessorCaps 0xE 逐字核对。
 *     26. D3D11 一侧的开关读数（ParseAdapterRegistrySwitch 的七种结果）经
 *         VideoCapsWire.h 的 SwitchKindFromRead 换成种类，以及 VideoVpHw 读到 0、
 *         读到 1、键里没值、回调缺失四种的放行判定；W1-9 自
 *         rockchip/vcore/VideoCaps_test.cpp 搬来。
 *
 *    真实输入：第 5 组的五项读数取开发板实测；第 9
 *    组的 320×240 取开发板实测的向量尺寸；第 14～21 组的枚举与边界取 SDK 头
 *    （每个枚举的未定/未指定值各输入一遍）。视频处理与 DXVA-HD 尚无开发板读数
 *    与探针实测，不另造。DXVA-HD 的六个
 *    能力类型没有"未定"一类的取值：滤镜序号 0 是最靠前的合法值，7 与更大值
 *    （含 0xffffffff）是越界值，两组都输入一遍。第 22 组的 nt=0xC0000034
 *    （键里没有值）与 nt=0xC000000D（按字符串类型查 REG_DWORD 值）取开发板
 *    实测，size=4、dword=1 的读到行同。
 *
 *    编译：只包含纯逻辑头、VideoCaps.h（门槛与 profile 表在公共层）、
 *    VideoCapsWire.h（开关读数 → 种类）与 VideoCore.h（汇总行的拼法，只用其中的
 *    内联函数），不链接驱动；meson test 名 d3d10umd_d3d9_video_caps。
 * 文档：VID-D9V-DEC
 */
#include <windows.h>

#include "D3D9VideoCaps.h"
#include "VideoCaps.h"
#include "VideoCapsWire.h"
#include "VideoCore.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

using namespace d3d10umd_d9vcaps;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* D3D9WarnOncef 的记号逻辑原样：InterlockedCompareExchange 单线程下等价于
 * "是 0 才置 1 并返回真"。 */
static bool
WarnOnce(volatile LONG *logged)
{
   return InterlockedCompareExchange(logged, 1, 0) == 0;
}

/* 开发板的一项 VIDEO_STATE 读数换成门槛判定要的五项。 */
static d3d10umd_vidcaps::VideoState
state(uint32_t size, uint32_t version, uint32_t nodes, uint32_t video_enable,
      uint32_t running, uint32_t backfill)
{
   return d3d10umd_vidcaps::VideoStateFromE08(true, size, version, nodes,
                                              video_enable, running, backfill);
}

/* 按出参的字节取一个 UINT（出参缓冲按字节写，不假定对齐）。 */
static uint32_t
word_at(const void *p)
{
   uint32_t v;

   memcpy(&v, p, sizeof v);
   return v;
}

/* 与 VideoCaps.cpp 的 ReadAdapterSwitch 同一条请求构造（适配器键 +
 * REG_DWORD）。after_open：VideoCaps.cpp 恒传 true（CreateDevice 在
 * OpenAdapter 返回之后）；false 那段是"打开途中"的对照。第 26 组用。 */
static ::d3d10umd_policy::RegSwitchRead
wire_switch_read(bool after_open, unsigned cb_hr, unsigned status, unsigned size,
                 unsigned dword)
{
   ::d3d10umd_policy::RegSwitchQuery q;
   memset(&q, 0, sizeof q);
   q.query_type = 1;         /* D3DDDI_QUERYREGISTRY_ADAPTERKEY */
   q.adapter_query_type = 1; /* D3DDDI_QUERYADAPTERTYPE_QUERYREGISTRY */
   q.cb_present = true;
   q.after_open = after_open;
   q.cb_hr = (long)cb_hr;
   q.status = status;
   q.size = size;
   q.dword = dword;
   return ::d3d10umd_policy::ParseAdapterRegistrySwitch(q);
}

static ::d3d10umd_policy::RegSwitchRead
wire_switch_read_nocb(void)
{
   ::d3d10umd_policy::RegSwitchQuery q;
   memset(&q, 0, sizeof q);
   q.cb_present = false;
   q.after_open = true;
   return ::d3d10umd_policy::ParseAdapterRegistrySwitch(q);
}

int
main(void)
{
   /* 1. 视频类型分流表：26 个视频类类型逐个点名，组归属逐值核对。 */
   {
      CHECK(VIDEO_TYPE_COUNT == 26);

      for (unsigned type = 1; type <= 51; ++type) {
         const bool is_video = (type >= 14 && type <= 33) ||
                               (type >= 36 && type <= 41);
         const VideoTypeRow *row = VideoTypeRowOf(type);

         CHECK((row != 0) == is_video);
         if (!row)
            continue;
         CHECK(row->type == type);
         CHECK(row->name != 0 && row->name[0] != '\0');

         const unsigned group = type <= 21   ? VGROUP_DECODE
                                : type <= 30 ? VGROUP_VP
                                : type <= 33 ? VGROUP_EXTENSION
                                             : VGROUP_HD;
         CHECK(row->group == group);

         }

      /* 点名几个边界：34（Gamma，由 D3D9Caps.h 回答）与 35（叠加支持）不是
       * 视频类；0 与越界值都不在表里。 */
      CHECK(VideoTypeRowOf(34) == 0 && VideoTypeRowOf(35) == 0);
      CHECK(VideoTypeRowOf(13) == 0 && VideoTypeRowOf(42) == 0);
      CHECK(VideoTypeRowOf(0) == 0 && VideoTypeRowOf(0xffffffffu) == 0);

      CHECK(strcmp(VideoTypeRowOf(14)->name, "GETDECODEGUIDCOUNT") == 0);
      CHECK(strcmp(VideoTypeRowOf(21)->name, "GETDECODECONFIGURATIONS") == 0);
      CHECK(strcmp(VideoTypeRowOf(30)->name, "FILTERPROPERTYRANGE") == 0);
      CHECK(strcmp(VideoTypeRowOf(31)->name, "GETEXTENSIONGUIDCOUNT") == 0);
      CHECK(strcmp(VideoTypeRowOf(36)->name, "DXVAHD_GETVPDEVCAPS") == 0);
      CHECK(strcmp(VideoTypeRowOf(41)->name, "DXVAHD_GETVPFILTERRANGE") == 0);

      /* 组名两两不同、覆盖四个组。 */
      CHECK(strcmp(VideoGroupName(VGROUP_DECODE), "decode") == 0);
      CHECK(strcmp(VideoGroupName(VGROUP_VP), "video-process") == 0);
      CHECK(strcmp(VideoGroupName(VGROUP_EXTENSION), "extension") == 0);
      CHECK(strcmp(VideoGroupName(VGROUP_HD), "dxvahd") == 0);
      CHECK(strcmp(VideoGroupName(VGROUP_NONE), "none") == 0);

      /* 名字两两不同（按类型逐个与其余比）。 */
      for (unsigned i = 0; i < VIDEO_TYPE_COUNT; ++i)
         for (unsigned j = i + 1; j < VIDEO_TYPE_COUNT; ++j)
            CHECK(strcmp(VIDEO_TYPES[i].name, VIDEO_TYPES[j].name) != 0);
   }

   /* 2. 类型记号位与返回值常量：26 个视频类型的记号位在界内、两两不同，同一
    * 类型只写第一次。 */
   {
      /* 返回值按 SDK 的数值 [SDK: shared/winerror.h]：E_NOTIMPL 与
       * E_INVALIDARG。 */
      CHECK(VID_E_NOTIMPL == (long)0x80004001L);
      CHECK(VID_E_INVALIDARG == (long)0x80070057L);
      CHECK(VIDEO_MIN_OUT_SIZE == 4u);

      volatile LONG slots[d3d10umd_d9caps::TYPE_LOG_SLOTS] = {};
      unsigned logged = 0;

      for (unsigned round = 0; round < 2; ++round) {
         for (unsigned i = 0; i < VIDEO_TYPE_COUNT; ++i) {
            const unsigned slot =
               d3d10umd_d9caps::TypeLogSlot(VIDEO_TYPES[i].type);

            CHECK(slot < d3d10umd_d9caps::TYPE_LOG_SLOTS);
            if (WarnOnce(&slots[slot]))
               ++logged;
         }
      }
      /* 26 个类型各占一个记号位：两两不同（否则计数会少），第二次不再记。 */
      CHECK(logged == VIDEO_TYPE_COUNT);
   }

   /* 3. 格式表四行与 FORMATOP 位。 */
   {
      CHECK(VIDEO_FORMAT_COUNT == 4);
      CHECK(VideoFormats[0].d3d9 == FMT_NV12);
      CHECK(VideoFormats[1].d3d9 == FMT_P010);
      CHECK(VideoFormats[2].d3d9 == FMT_YUY2);
      CHECK(VideoFormats[3].d3d9 == FMT_AYUV);

      /* FOURCC 值：[SDK: shared/d3dukmdt.h 的 D3DDDIFORMAT 一带] 只给 YUY2 的名字。 */
      CHECK(FMT_NV12 == d3d10umd_d9caps::FourCC('N', 'V', '1', '2'));
      CHECK(FMT_P010 == d3d10umd_d9caps::FourCC('P', '0', '1', '0'));
      CHECK(FMT_YUY2 == d3d10umd_d9caps::FourCC('Y', 'U', 'Y', '2'));
      CHECK(FMT_AYUV == d3d10umd_d9caps::FourCC('A', 'Y', 'U', 'V'));

      /* 第 0 个平面的别名：亮度平面或打包格式的那一个平面。 */
      CHECK(VideoFormats[0].pipe == PIPE_FORMAT_R8_UNORM);
      CHECK(VideoFormats[1].pipe == PIPE_FORMAT_R16_UNORM);
      CHECK(VideoFormats[2].pipe == PIPE_FORMAT_R8G8B8A8_UNORM);
      CHECK(VideoFormats[3].pipe == PIPE_FORMAT_R8G8B8A8_UNORM);

      const unsigned texture = d3d10umd_d9caps::OP_TEXTURE;
      const unsigned rt = d3d10umd_d9caps::OP_OFFSCREEN_RENDERTARGET;
      const unsigned same = d3d10umd_d9caps::OP_SAME_FORMAT_RENDERTARGET;
      const unsigned pixelsize = d3d10umd_d9caps::OP_PIXELSIZE;
      const unsigned plain = d3d10umd_d9caps::OP_OFFSCREENPLAIN;

      /* 四种格式一样：只有像素尺寸与离屏表面两位。解码目标、视频处理的输入与
       * 输出都按离屏表面建，程序 Lock 它们；解码目标不靠渲染目标位。这一组与
       * D3D9Caps.h 的 WARP 口径 AYUV、YUY2 两行相同（0x5000）。 */
      CHECK((pixelsize | plain) == 0x00005000u);
      for (unsigned i = 0; i < VIDEO_FORMAT_COUNT; ++i)
         CHECK(VideoFormatOperations(VideoFormats[i].d3d9) ==
               (pixelsize | plain));

      /* 四种都不报纹理、两种渲染目标、显示模式、3D 加速、叠加、平面与 alpha
       * 组：视频格式只按离屏表面用，不走 3D 的纹理与渲染路径，也不作扫描输出。
       * 0x04000000 是 FORMATOP_OVERLAY、0x02000000 是 FORMATOP_PLANAR
       * [SDK: um/d3dumddi.h 的 FORMATOP_*]。 */
      const unsigned forbidden = texture | rt | same |
                                 d3d10umd_d9caps::OP_DISPLAYMODE |
                                 d3d10umd_d9caps::OP_3DACCELERATION |
                                 0x04000000u |   /* FORMATOP_OVERLAY */
                                 0x02000000u |   /* FORMATOP_PLANAR */
                                 0x00080000u |   /* MEMBEROFGROUP_ARGB */
                                 0x00002000u;    /* FORMATOP_CONVERT_TO_ARGB */
      for (unsigned i = 0; i < VIDEO_FORMAT_COUNT; ++i)
         CHECK((VideoFormatOperations(VideoFormats[i].d3d9) & forbidden) == 0);

      /* 位依据表：每一位只出现一次、名字与依据非空。四种格式都不报的七位
       * （纹理、两种渲染目标、显示模式、3D 加速、平面、换到 ARGB）之外，每一位
       * 至少为一种格式报出。FORMATOP_CONVERT_TO_ARGB 的值取 [SDK:
       * um/d3dumddi.h FORMATOP_CONVERT_TO_ARGB]。 */
      const unsigned all_false = texture | rt | same |
                                 d3d10umd_d9caps::OP_DISPLAYMODE |
                                 d3d10umd_d9caps::OP_3DACCELERATION |
                                 0x02000000u |  /* FORMATOP_PLANAR */
                                 0x00002000u;   /* FORMATOP_CONVERT_TO_ARGB */
      for (unsigned i = 0; i < VIDEO_FORMAT_BIT_COUNT; ++i) {
         const VideoFormatBitWhy &row = VIDEO_FORMAT_BITS[i];
         const bool any = row.nv12 || row.p010 || row.yuy2 || row.ayuv;

         CHECK(row.bit != 0);
         CHECK((row.bit & (row.bit - 1u)) == 0);   /* 单个位 */
         CHECK(row.name != 0 && row.name[0] != '\0');
         CHECK(row.why != 0 && row.why[0] != '\0');
         CHECK(any == ((row.bit & all_false) == 0));
         for (unsigned j = i + 1; j < VIDEO_FORMAT_BIT_COUNT; ++j)
            CHECK(VIDEO_FORMAT_BITS[j].bit != row.bit);
      }

      /* 不是这四种格式时没有位，也判为"不是视频格式"。 */
      CHECK(VideoFormatOperations(0) == 0);
      CHECK(VideoFormatOperations(d3d10umd_d9caps::FMT_X8R8G8B8) == 0);
      CHECK(VideoFormatIs(FMT_NV12) && VideoFormatIs(FMT_P010));
      CHECK(VideoFormatIs(FMT_YUY2) && VideoFormatIs(FMT_AYUV));
      CHECK(!VideoFormatIs(0));
      CHECK(!VideoFormatIs(d3d10umd_d9caps::FMT_A8R8G8B8));

      /* 与 D3D9Caps.h 的两行一致：同一格式值、同一套 FOURCC。 */
      CHECK(FMT_AYUV == d3d10umd_d9caps::FMT_AYUV);
      CHECK(FMT_YUY2 == d3d10umd_d9caps::FMT_YUY2);
   }

   /* 4. 平面别名：与 D3D11 一侧 video_plane_format 同一套。 */
   {
      CHECK(VideoFormatPlanePipe(FMT_NV12, 0) == PIPE_FORMAT_R8_UNORM);
      CHECK(VideoFormatPlanePipe(FMT_NV12, 1) == PIPE_FORMAT_R8G8_UNORM);
      CHECK(VideoFormatPlanePipe(FMT_NV12, 2) == PIPE_FORMAT_NONE);

      CHECK(VideoFormatPlanePipe(FMT_P010, 0) == PIPE_FORMAT_R16_UNORM);
      CHECK(VideoFormatPlanePipe(FMT_P010, 1) == PIPE_FORMAT_R16G16_UNORM);
      CHECK(VideoFormatPlanePipe(FMT_P010, 2) == PIPE_FORMAT_NONE);

      CHECK(VideoFormatPlanePipe(FMT_YUY2, 0) == PIPE_FORMAT_R8G8B8A8_UNORM);
      CHECK(VideoFormatPlanePipe(FMT_YUY2, 1) == PIPE_FORMAT_NONE);
      CHECK(VideoFormatPlanePipe(FMT_AYUV, 0) == PIPE_FORMAT_R8G8B8A8_UNORM);
      CHECK(VideoFormatPlanePipe(FMT_AYUV, 1) == PIPE_FORMAT_NONE);

      CHECK(VideoFormatPlanePipe(0, 0) == PIPE_FORMAT_NONE);
      CHECK(VideoFormatPlanePipe(d3d10umd_d9caps::FMT_A8R8G8B8, 0) ==
            PIPE_FORMAT_NONE);

      /* D3D9FormatToPipe 取的就是这一处：第 0 个平面非空，第 1 个平面另有
       * 别名（两种平面格式）。 */
      for (unsigned i = 0; i < VIDEO_FORMAT_COUNT; ++i) {
         CHECK(VideoFormatPlanePipe(VideoFormats[i].d3d9, 0) ==
               VideoFormats[i].pipe);
      }
   }

   /* 5. VIDEO_STATE 的门槛：开发板实测的读数加上版本与回填长度的边界。节点映射
    * 取与读数同一台内核的节点表（Nodes 3：VDPU381 在 1、VDPU981 在 2；Nodes 2：
    * 只有 VDPU381；Nodes 1：没有视频节点）。 */
   {
      using namespace d3d10umd_vidcaps;
      const VideoNodeMap m3 = { { 1, 2, 0, 0, 0 } };
      const VideoNodeMap m2 = { { 1, 0, 0, 0, 0 } };
      const VideoNodeMap m1 = { { 0, 0, 0, 0, 0 } };

      /* 开发板：视频运行，节点 1 与节点 2 都报（Size 104、Version 2、
       * Nodes 3、VideoEnable 1、Running 1）。 */
      {
         const VideoState s = state(104u, 2u, 3u, 1u, 1u, 104u);
         CHECK(VideoStateAbiOk(s));
         CHECK(CodecNodeAvailable(s, m3, CODEC_H264));
         CHECK(CodecNodeAvailable(s, m3, CODEC_HEVC_MAIN));
         CHECK(CodecNodeAvailable(s, m3, CODEC_AV1_MAIN));
      }

      /* 开发板：VideoEnable = 0 时内核不上电，Nodes 1、Running 0，任何节点都
       * 不可用。 */
      {
         const VideoState s = state(104u, 2u, 1u, 0u, 0u, 104u);
         CHECK(VideoStateAbiOk(s));
         CHECK(!CodecNodeAvailable(s, m1, CODEC_H264));
         CHECK(!CodecNodeAvailable(s, m1, CODEC_AV1_MAIN));
      }

      /* 开发板：版本 1 的内核回填 64 字节、报 Nodes 2（Node 1 可用，AV1 不报）。 */
      {
         const VideoState s = state(64u, 1u, 2u, 1u, 1u, 64u);
         CHECK(VideoStateAbiOk(s));
         CHECK(DecoderAvailable(s, m2));
         CHECK(!CodecNodeAvailable(s, m2, CODEC_AV1_MAIN));
      }

      /* 版本 2 但 AV1 上电失败：Nodes 2，节点 1 可用、AV1 不报。 */
      {
         const VideoState s = state(104u, 2u, 2u, 1u, 1u, 104u);
         CHECK(DecoderAvailable(s, m2));
         CHECK(!CodecNodeAvailable(s, m2, CODEC_AV1_MAIN));
      }

      /* 版本 2、3、4、5：出参不小于 104 字节都认（以后的版本只在末尾追加），
       * 五项读数照用。版本 5 的出参已经加长时同样认。 */
      for (uint32_t version = 2u; version <= 5u; ++version) {
         const VideoState s = state(104u, version, 3u, 1u, 1u, 104u);
         CHECK(VideoStateAbiOk(s));
         CHECK(DecoderAvailable(s, m3));
         CHECK(CodecNodeAvailable(s, m3, CODEC_AV1_MAIN));
      }
      for (uint32_t version = 2u; version <= 5u; ++version) {
         const VideoState s = state(144u, version, 3u, 1u, 1u, 144u);
         CHECK(VideoStateAbiOk(s));
         CHECK(CodecNodeAvailable(s, m3, CODEC_AV1_MAIN));
      }

      /* 不符合的四种：版本 0、版本 1 却不是 64 字节、版本 2 及以上不足 104
       * 字节、过短的出参（回填 63 字节，读数按全 0 进来）。 */
      CHECK(!VideoStateAbiOk(state(104u, 0u, 3u, 1u, 1u, 104u)));
      CHECK(!VideoStateAbiOk(state(104u, 1u, 3u, 1u, 1u, 104u)));
      CHECK(VideoStateAbiOk(state(64u, 1u, 3u, 1u, 1u, 64u)));
      CHECK(!VideoStateAbiOk(state(100u, 2u, 3u, 1u, 1u, 100u)));
      {
         const VideoState s = state(104u, 2u, 3u, 1u, 1u, 63u);
         CHECK(!VideoStateAbiOk(s));
         CHECK(s.Size == 0u && s.Version == 0u && s.Nodes == 0u);
         CHECK(!DecoderAvailable(s, m3));
      }
      /* 读失败（通道或信封失败）一律全 0：五项与节点判定都回不满足。 */
      {
         const VideoState s = VideoStateFromE08(false, 104u, 2u, 3u, 1u, 1u,
                                                104u);
         CHECK(!VideoStateAbiOk(s));
         CHECK(!DecoderAvailable(s, m3));
         CHECK(!CodecNodeAvailable(s, m3, CODEC_AV1_MAIN));
      }
   }

   /* 6. 一次读数的汇总行：字段与行形（公共层 VideoCore.h 的拼法，D3D11 与 D3D9
    * 两侧同一份）。 */
   {
      VideoCoreCapsSummary s;
      char line[512];

      memset(&s, 0, sizeof s);
      s.h264_switch = "on";
      s.h264_value = 1u;
      s.hevc_switch = "on";
      s.hevc_value = 1u;
      s.e08_ok = true;
      s.size = 104u;
      s.version = 2u;
      s.nodes = 3u;
      s.video_enable = 1u;
      s.running = 1u;
      s.node_map = "node-map VDPU381=1 VDPU981=2 VEPU580=3 VDPU121=0 RKJPEGD=0 "
                   "queried=3 stop-nt=0xc000000d";
      s.reported = "H.264;AV1 Main";
      s.not_reported = "HEVC Main:switch-off";
      VideoCoreCapsSummaryLine(s, line, sizeof line);
      CHECK(strstr(line, "video: caps summary h264-switch=on(1)") == line);
      CHECK(strstr(line, "e08=read") != 0);
      CHECK(strstr(line, "size=104 ver=2 nodes=3 video-enable=1 running=1") != 0);
      CHECK(strstr(line, "running=1 node-map VDPU381=1 VDPU981=2 VEPU580=3 VDPU121=0 "
                         "RKJPEGD=0 queried=3 stop-nt=0xc000000d reported=[") != 0);
      CHECK(strstr(line, "node1=") == 0 && strstr(line, "node2=") == 0);
      CHECK(strstr(line, "reported=[H.264;AV1 Main]") != 0);
      CHECK(strstr(line, "not-reported=[HEVC Main:switch-off]") != 0);

      /* 读失败：写 read-failed 与两个原值，读数照写（全 0）。 */
      memset(&s, 0, sizeof s);
      s.h264_switch = "missing";
      s.hevc_switch = "not-read";
      s.e08_ok = false;
      s.e08_nt = 0x80004005u;
      s.e08_status = 0x00000000u;
      VideoCoreCapsSummaryLine(s, line, sizeof line);
      CHECK(strstr(line, "h264-switch=missing(0) hevc-switch=not-read(0)") != 0);
      CHECK(strstr(line, "e08=read-failed e08-nt=0x80004005 "
                         "e08-status=0x00000000") != 0);
      CHECK(strstr(line, "size=0 ver=0 nodes=0 video-enable=0 running=0") != 0);
      /* 节点映射一段没有给出时写 not-read。 */
      CHECK(strstr(line, "running=0 node-map not-read (not given) reported=[") != 0);
      CHECK(strstr(line, "reported=[] not-reported=[]") != 0);

      /* cap 为 0 时不写缓冲。 */
      line[0] = 'x';
      VideoCoreCapsSummaryLine(s, line, 0);
      CHECK(line[0] == 'x');

      /* 两个列表：开发板实测的五项读数（Size 104、Version 2、Nodes 3、
       * VideoEnable 1、Running 1），H.264 开关为 1、HEVC 开关为 0。 */
      using namespace d3d10umd_vidcaps;
      const VideoState st = VideoStateFromE08(true, 104u, 2u, 3u, 1u, 1u, 104u);
      const VideoNodeMap m3 = { { 1, 2, 0, 0, 0 } };
      const ProfilePlan plan = BuildProfilePlan(true, 1u, true, 0u, st, m3);
      char reported[256], not_reported[1024];
      VideoCoreCapsLists(plan, reported, sizeof reported, not_reported,
                         sizeof not_reported);
      CHECK(strcmp(reported, "H.264;VP9 Profile 0;VP9 Profile 2;AV1 Main") == 0);
      CHECK(strcmp(not_reported,
                   "HEVC Main:switch-off;HEVC Main10:switch-off;"
                   "MPEG-2:node-unavailable;MPEG-1:node-unavailable;"
                   "MPEG-2 and 1:node-unavailable;"
                   "MPEG-4 Part 2 Simple:node-unavailable;"
                   "MPEG-4 Part 2 Advanced Simple:node-unavailable;VP8:node-unavailable;"
                   "MJPEG 4:2:0:node-unavailable;MJPEG 4:2:2:node-unavailable;"
                   "MJPEG 4:4:4:node-unavailable;JPEG 4:2:0:node-unavailable;"
                   "JPEG 4:2:2:node-unavailable;JPEG 4:4:4:node-unavailable") == 0);

      /* 容量不够：截断处以 0 结尾，之后的项不再写。 */
      char small[8];
      VideoCoreCapsLists(plan, small, sizeof small, not_reported,
                         sizeof not_reported);
      CHECK(strcmp(small, "H.264;V") == 0);
   }

   /* 7. 解码目标格式：D3D9 的 FOURCC 与 D3D11 的 DXGI 值互换，每个 profile 报
    * 几种输出格式（8 位 NV12、10 位 P010、AV1 两种）。 */
   {
      using namespace d3d10umd_vidcaps;

      CHECK(DXGI_OUTPUT_NV12 == 103u && DXGI_OUTPUT_P010 == 104u);
      CHECK(DecodeTargetDxgiOf(FMT_NV12) == DXGI_OUTPUT_NV12);
      CHECK(DecodeTargetDxgiOf(FMT_P010) == DXGI_OUTPUT_P010);
      CHECK(DecodeTargetDxgiOf(FMT_YUY2) == 0u);
      CHECK(DecodeTargetDxgiOf(FMT_AYUV) == 0u);
      CHECK(DecodeTargetDxgiOf(0) == 0u);
      CHECK(DecodeTargetFormatOf(DXGI_OUTPUT_NV12) == FMT_NV12);
      CHECK(DecodeTargetFormatOf(DXGI_OUTPUT_P010) == FMT_P010);
      CHECK(DecodeTargetFormatOf(0) == 0u);
      CHECK(DecodeTargetFormatOf(107u) == 0u);   /* DXGI_FORMAT_YUY2 */

      /* 十八个 profile 的输出格式：个数与次序（8 位 NV12 在前），每个都与 D3D11
       * 一侧 ProfileAcceptsOutput 的回答逐项相同。 */
      for (int i = 0; i < CODEC_COUNT; ++i) {
         const ProfileRow &row = PROFILE_TABLE[i];
         DecodeProfileRow d;
         uint32_t out[2] = { 0xdeadbeefu, 0xdeadbeefu };

         memset(&d, 0, sizeof d);
         memcpy(d.guid, &row.guid, sizeof d.guid);
         d.nv12 = ProfileAcceptsOutput(row, DXGI_OUTPUT_NV12);
         d.p010 = ProfileAcceptsOutput(row, DXGI_OUTPUT_P010);

         CHECK(DecodeRowFormatCount(d) ==
               (uint32_t)d.nv12 + (uint32_t)d.p010);
         CHECK(DecodeRowFormatAt(d, 0) ==
               (d.nv12 ? FMT_NV12 : FMT_P010));
         if (d.nv12 && d.p010) {
            CHECK(DecodeRowFormatAt(d, 1) == FMT_P010);
            CHECK(DecodeRowFormatCount(d) == 2u);
         } else {
            CHECK(DecodeRowFormatAt(d, 1) == 0u);
            CHECK(DecodeRowFormatCount(d) == 1u);
         }

         DecodeRowWriteFormats(d, out);
         CHECK(out[0] == DecodeRowFormatAt(d, 0));
         if (DecodeRowFormatCount(d) == 2u)
            CHECK(out[1] == FMT_P010);
         else
            CHECK(out[1] == 0xdeadbeefu);   /* 只写一项 */

         /* 输出格式与 profile 表一致：H.264、HEVC Main、VP9 profile 0 报 NV12；
          * HEVC Main10、VP9 profile 2 报 P010；AV1 两种都报。 */
         CHECK(d.nv12 == (row.outputFormat == OUTPUT_FORMAT_NV12 ||
                          row.outputFormatAlt == OUTPUT_FORMAT_NV12));
         CHECK(d.p010 == (row.outputFormat == OUTPUT_FORMAT_P010 ||
                          row.outputFormatAlt == OUTPUT_FORMAT_P010));
      }
   }

   /* 8. 压缩缓冲的两套编号：DXVA 编号 1～9 与 D3DDDIFORMAT 150～158 互换，
    * 两端的边界之外不为空。 */
   {
      CHECK(D3D9_COMPBUFFER_BASE == 150u && DXVA_COMPBUFFER_MAX == 9u);
      for (uint32_t type = 1; type <= DXVA_COMPBUFFER_MAX; ++type) {
         const uint32_t format = CompressedFormatOfDxvaType(type);

         CHECK(format == 149u + type);
         CHECK(DxvaTypeOfCompressedFormat(format) == type);
      }
      CHECK(CompressedFormatOfDxvaType(0) == 0u);
      CHECK(CompressedFormatOfDxvaType(DXVA_COMPBUFFER_MAX + 1u) == 0u);
      CHECK(DxvaTypeOfCompressedFormat(149) == 0u);
      CHECK(DxvaTypeOfCompressedFormat(159) == 0u);
      CHECK(DxvaTypeOfCompressedFormat(0) == 0u);
      /* 四种用到的缓冲在 SDK 头里的名字（D3D9Adapter.cpp 对 D3DDDIFMT 的四个
       * static_assert 把它们锁住）。 */
      CHECK(CompressedFormatOfDxvaType(1) == 150u);
      CHECK(CompressedFormatOfDxvaType(5) == 154u);
      CHECK(CompressedFormatOfDxvaType(6) == 155u);
      CHECK(CompressedFormatOfDxvaType(7) == 156u);
   }

   /* 9. 压缩缓冲的建法：宽度即字节数、高 1、Pool 取 STAGINGMEM；字节数取
    * D3D11 一侧同一组函数（DecoderBufferSize）。 */
   {
      using namespace d3d10umd_vidcaps;

      CHECK(D3D9_POOL_STAGINGMEM == 5u);
      /* 320×240 取开发板实测的向量尺寸；1920×1080 取常见的高清尺寸。 */
      struct { uint32_t width, height; } sizes[] = {
         { 320u, 240u }, { 1920u, 1080u },
      };
      for (unsigned s = 0; s < sizeof sizes / sizeof sizes[0]; ++s) {
         for (int c = 0; c < CODEC_COUNT; ++c) {
            const ProfileRow &row = PROFILE_TABLE[c];
            const uint32_t n = DecoderBufferTypeCountForCodec(row.codec);

            /* JPEG 六行不在 D3D9 一侧报出（ProfileRow::d3d9 为假）。它的霍夫曼表
             * 在 DXVA 编号里是 10，而 D3DDDIFMT 的压缩缓冲止于 158（编号 9），
             * 换算不出来：建压缩缓冲时格式为 0，提交路径按不支持的格式拒。 */
            if (!row.d3d9) {
               CHECK(DecoderBufferSize(row.codec, BUFFER_HUFFMAN_TABLE,
                                       1920u, 1080u) == 2176u);
               CHECK(CompressedFormatOfDxvaType(BUFFER_HUFFMAN_TABLE) == 0u);
               CHECK(CompressedFormatOfDxvaType(10u) == 0u);
               {
                  const DecodeBufferDesc d = DecodeBufferDescOf(10u, 2176u);

                  CHECK(d.format == 0u && d.width == 0u);
                  CHECK(d.height == 0u && d.pool == 0u);
               }
               continue;
            }

            /* 类型个数：MPEG 系（H.264、HEVC 与 VDPU121 的五种 MPEG 系旧格式）
             * 四类，VP9、AV1 与 VP8 三类。VDPU121 的六行报出与否只差 libReady
             * 一列，缓冲信息已按格式回答，D3D9 与 D3D11 走同一组函数。 */
            CHECK(n == ((CodecIsVdpu121(row.codec) && row.codec != CODEC_VP8) ||
                        CodecIsHevc(row.codec) || row.codec == CODEC_H264
                        ? 4u : 3u));
            if (CodecIsVdpu121(row.codec)) {
               /* 旧格式的类型在 DXVA 编号 1～7 里（1 图像参数、5 量化矩阵、
                * 6 片控制、7 码流）：D3DDDIFORMAT 换算落在 SDK 有名字的
                * 150～156 上；DXVA2 的缓冲类型比 D3D11 的 DDI 值小 1
                * [SDK: um/dxva2api.h 的 DXVA2 缓冲类型]，本驱动的 D3D9 编号再统一加 149。 */
               for (uint32_t i = 0; i < n; ++i) {
                  const uint32_t t = DecoderBufferTypeAt(row.codec, i);
                  CHECK(t >= 1u && t <= 7u);
               }
            }
            for (uint32_t i = 0; i < n; ++i) {
               const BufferInfo info = DecoderBufferInfo(row.codec, i, sizes[s].width,
                                                         sizes[s].height);
               const DecodeBufferDesc d = DecodeBufferDescOf(info.type, info.size);
               uint32_t out[4] = { 0, 0, 0, 0 };

               CHECK(d.format == CompressedFormatOfDxvaType(info.type));
               CHECK(d.width == info.size);
               CHECK(d.height == 1u);
               CHECK(d.pool == D3D9_POOL_STAGINGMEM);
               CHECK(info.size != 0u);

               DecodeWriteBufferDesc(d, out);
               CHECK(out[0] == d.format && out[1] == d.width);
               CHECK(out[2] == 1u && out[3] == D3D9_POOL_STAGINGMEM);
            }
            /* 越界的索引：三项都为 0，不产出条目。 */
            {
               const DecodeBufferDesc d = DecodeBufferDescOf(0u, 0u);

               CHECK(d.format == 0u && d.width == 0u);
               CHECK(d.height == 0u && d.pool == 0u);
            }
         }
      }
   }

   /* 10. 解码配置：三个加密 GUID 取 D3D11 一侧同一个 DXVA_NoEncrypt，
    * ConfigBitstreamRaw 取同一函数（H.264 为 2，HEVC、VP9、AV1 为 1），其余
    * 十一项与两个 USHORT 为 0。字节镜像按 DXVADDI_CONFIGPICTUREDECODE 的次序
    * 核对：48 字节 GUID、12 个 4 字节字、2 个 2 字节。 */
   {
      using namespace d3d10umd_vidcaps;

      CHECK(DECODE_ELEM_CONFIG == 100u);
      CHECK(DECODE_ELEM_GUID == 16u && DECODE_ELEM_FORMAT == 4u);
      CHECK(DECODE_ELEM_BUFFER_INFO == 16u && DECODE_ELEM_COUNT == 4u);

      uint8_t noencrypt[16];
      memcpy(noencrypt, &GUID_NO_ENCRYPT, sizeof noencrypt);
      /* DXVA_NoEncrypt 的字节镜像：1b81bed0-a0c7-11d3-b984-00c04f2e73c5 的小端排列。 */
      CHECK(noencrypt[0] == 0xd0 && noencrypt[1] == 0xbe &&
            noencrypt[2] == 0x81 && noencrypt[3] == 0x1b);

      for (int i = 0; i < CODEC_COUNT; ++i) {
         const ProfileRow &row = PROFILE_TABLE[i];
         ProfilePlan plan;
         DecodeConfig conf;
         uint8_t out[DECODE_ELEM_CONFIG];

         memset(&plan, 0, sizeof plan);
         plan.reportedCount = 1u;
         plan.reportedGuids[0] = row.guid;

         const DecoderConfigSpec spec = DecoderConfigSpecForProfile(row.guid, plan);
         uint8_t guid[3][16];

         memcpy(guid[0], &spec.guidConfigBitstreamEncryption, sizeof guid[0]);
         memcpy(guid[1], &spec.guidConfigMBcontrolEncryption, sizeof guid[1]);
         memcpy(guid[2], &spec.guidConfigResidDiffEncryption, sizeof guid[2]);
         conf = DecodeConfigOf(guid, spec.configBitstreamRaw);
         DecodeWriteConfig(conf, out);

         /* 三个 GUID 都是 DXVA_NoEncrypt。 */
         for (unsigned k = 0; k < 3; ++k)
            CHECK(memcmp(out + k * 16u, noencrypt, sizeof noencrypt) == 0);
         const uint32_t *words = (const uint32_t *)(out + 48);
         const uint16_t *halves = (const uint16_t *)(out + 96);

         CHECK(words[0] == ConfigBitstreamRawForCodec(row.codec));
         /* H.264 是 2（短片格式），其余九种格式（HEVC、VP9、AV1 与 VDPU121 的六
          * 种旧格式）都是 1。 */
         CHECK(words[0] == (row.codec == CODEC_H264 ? 2u : 1u));
         for (unsigned k = 1; k < 12; ++k)
            CHECK(words[k] == 0u);
         CHECK(halves[0] == 0u && halves[1] == 0u);
      }
   }

   /* 11. 八个类型的出参长度：计数一类 4 字节，列表一类 行数 × 元素字节数；
    * 不在解码组里的类型回 0。 */
   {
      CHECK(DecodeOutSize(VID_GETDECODEGUIDCOUNT, 0) == 4u);
      CHECK(DecodeOutSize(VID_GETDECODEGUIDS, 6) == 6u * 16u);
      CHECK(DecodeOutSize(VID_GETDECODEGUIDS, 0) == 0u);
      CHECK(DecodeOutSize(VID_GETDECODERTFORMATCOUNT, 5) == 4u);
      CHECK(DecodeOutSize(VID_GETDECODERTFORMATS, 2) == 8u);
      CHECK(DecodeOutSize(VID_GETDECODECOMPRESSEDBUFFERINFOCOUNT, 5) == 4u);
      CHECK(DecodeOutSize(VID_GETDECODECOMPRESSEDBUFFERINFO, 4) == 64u);
      CHECK(DecodeOutSize(VID_GETDECODECONFIGURATIONCOUNT, 5) == 4u);
      CHECK(DecodeOutSize(VID_GETDECODECONFIGURATIONS, 1) == 100u);
      CHECK(DecodeOutSize(VID_GETDECODECONFIGURATIONS, 0) == 0u);
      CHECK(DecodeOutSize(VID_GETEXTENSIONGUIDCOUNT, 1) == 0u);
      CHECK(DecodeOutSize(VID_GETVIDEOPROCESSORDEVICEGUIDCOUNT, 1) == 0u);
      CHECK(DecodeOutSize(VID_DXVAHD_GETVPDEVCAPS, 1) == 0u);
   }

   /* 12. 带 GUID 的六类的入参核对：七个原因按次序取第一个不成立的。几何一项
    * 只在该类型要核时判（check_geometry，18、19 两类）。 */
   {
      DecodeInputCheck c;

      CHECK(DECODE_OK == 0u && DECODE_BAD_GEOMETRY == 6u);
      for (unsigned v = 0; v <= DECODE_BAD_GEOMETRY; ++v)
         CHECK(DecodeVerdictName(v)[0] != '\0');

      CHECK(strcmp(DecodeVerdictName(DECODE_OK), "ok") == 0);
      CHECK(strcmp(DecodeVerdictName(DECODE_NO_INFO), "no-info") == 0);
      CHECK(strcmp(DecodeVerdictName(DECODE_NO_GUID), "no-guid") == 0);
      CHECK(strcmp(DecodeVerdictName(DECODE_UNKNOWN_GUID), "unknown-guid") == 0);
      CHECK(strcmp(DecodeVerdictName(DECODE_NOT_REPORTED), "not-reported") == 0);
      CHECK(strcmp(DecodeVerdictName(DECODE_BAD_FORMAT), "format") == 0);
      CHECK(strcmp(DecodeVerdictName(DECODE_BAD_GEOMETRY), "geometry") == 0);

      memset(&c, 0, sizeof c);
      CHECK(DecodeInputVerdict(c) == DECODE_NO_INFO);
      c.info = true;
      CHECK(DecodeInputVerdict(c) == DECODE_NO_GUID);
      c.guid = true;
      CHECK(DecodeInputVerdict(c) == DECODE_UNKNOWN_GUID);
      c.known = true;
      CHECK(DecodeInputVerdict(c) == DECODE_NOT_REPORTED);
      c.reported = true;
      CHECK(DecodeInputVerdict(c) == DECODE_BAD_FORMAT);
      c.format_ok = true;
      c.check_geometry = true;
      CHECK(DecodeInputVerdict(c) == DECODE_BAD_GEOMETRY);
      /* 20、21 两类不核几何：宽高为 0 也放行。 */
      c.check_geometry = false;
      CHECK(DecodeInputVerdict(c) == DECODE_OK);
      c.check_geometry = true;
      c.geometry_ok = true;
      CHECK(DecodeInputVerdict(c) == DECODE_OK);

      /* 前一项不成立时，后面填什么都是前面的原因。 */
      memset(&c, 0, sizeof c);
      c.info = false;
      c.guid = c.known = c.reported = c.format_ok = c.geometry_ok = true;
      c.check_geometry = true;
      CHECK(DecodeInputVerdict(c) == DECODE_NO_INFO);
   }

   /* 13. 组合：两个专利开关开与关、AV1 节点有与无、视频不可用，报出的 GUID 表
    * （D3D9 侧看到的就是这份）与 D3D11 一侧同一个计划逐项相同。 */
   {
      using namespace d3d10umd_vidcaps;

      /* 开发板实测：Size 104、Version 2、Nodes 3、VideoEnable 1、Running 1。 */
      const VideoState up = state(104u, 2u, 3u, 1u, 1u, 104u);
      /* AV1 上电失败或开关 VideoAv1 为 0：Nodes 2。 */
      const VideoState no_av1 = state(104u, 2u, 2u, 1u, 1u, 104u);
      /* VideoEnable = 0：Nodes 1、Running 0。 */
      const VideoState off = state(104u, 2u, 1u, 0u, 0u, 104u);
      /* 与三组读数同一台内核的节点映射。 */
      const VideoNodeMap m_up = { { 1, 2, 0, 0, 0 } };
      const VideoNodeMap m_no_av1 = { { 1, 0, 0, 0, 0 } };
      const VideoNodeMap m_off = { { 0, 0, 0, 0, 0 } };

      /* 两个开关都开时节点 1 的三行（H.264、HEVC Main、HEVC Main10）与节点 2 的
       * AV1 全报；关掉哪个开关就少它管的两行/一行；Nodes 2 时 AV1 不报；
       * VideoEnable = 0 时一行都不报。 */
      struct {
         const VideoState *st;
         const VideoNodeMap *map;
         bool h264, hevc;
         uint32_t want;
      } cases[] = {
         { &up,     &m_up,     true,  true,  6u },
         { &up,     &m_up,     false, false, 3u },
         { &up,     &m_up,     true,  false, 4u },
         { &up,     &m_up,     false, true,  5u },
         { &no_av1, &m_no_av1, true,  true,  5u },
         { &no_av1, &m_no_av1, false, false, 2u },
         { &off,    &m_off,    true,  true,  0u },
      };
      for (unsigned k = 0; k < sizeof cases / sizeof cases[0]; ++k) {
         const ProfilePlan plan = BuildProfilePlan(cases[k].h264, 1u, cases[k].hevc,
                                                   1u, *cases[k].st, *cases[k].map);

         CHECK(ProfileCount(plan) == cases[k].want);

         /* 每行的 GUID 取自 profile 表；报出的次序与表的次序一致，GUID 的 16 字节
          * 与表里的值逐字节相同。 */
         int expect = 0;
         for (int i = 0; i < CODEC_COUNT; ++i) {
            CHECK(GuidEqual(plan.rows[i].guid, PROFILE_TABLE[i].guid));
            if (!plan.rows[i].reported)
               continue;
            CHECK(GuidEqual(plan.reportedGuids[expect], PROFILE_TABLE[i].guid));
            CHECK(memcmp(&plan.reportedGuids[expect], &PROFILE_TABLE[i].guid,
                         DECODE_ELEM_GUID) == 0);
            ++expect;
         }
         CHECK((uint32_t)expect == cases[k].want);
      }

      /* 一个都不报时（视频不可用）计数为 0，列表一项不写。 */
      {
         const ProfilePlan plan = BuildProfilePlan(true, 1u, true, 1u, off, m_off);

         CHECK(ProfileCount(plan) == 0u);
         CHECK(DecodeOutSize(VID_GETDECODEGUIDS, ProfileCount(plan)) == 0u);
      }

      /* 开关的读数不是 1（开发板上的 0、2、0xFFFFFFFF 都按关）：只有读到 1 才开，
       * 两个开关互不影响。 */
      {
         const ProfilePlan zero = BuildProfilePlan(true, 0u, true, 0u, up, m_up);
         const ProfilePlan other = BuildProfilePlan(true, 2u, true, 0xffffffffu, up, m_up);
         const ProfilePlan only_hevc = BuildProfilePlan(true, 2u, true, 1u, up, m_up);

         /* H.264 与 HEVC 两行不报，剩 VP9 profile 0、profile 2 与 AV1。 */
         CHECK(ProfileCount(zero) == 3u && ProfileCount(other) == 3u);
         CHECK(!zero.rows[CODEC_H264].reported);
         CHECK(zero.rows[CODEC_VP9_PROFILE0].reported);
         CHECK(zero.rows[CODEC_AV1_MAIN].reported);

         /* H.264 关、HEVC 开：HEVC 两行在，H.264 不在。 */
         CHECK(ProfileCount(only_hevc) == 5u);
         CHECK(!only_hevc.rows[CODEC_H264].reported);
         CHECK(only_hevc.rows[CODEC_HEVC_MAIN].reported);
         CHECK(only_hevc.rows[CODEC_HEVC_MAIN10].reported);
      }
   }

   /* 14. 视频处理设备 GUID：两个，逐字节核对；比对按 16 字节，改一位、全 0
    * （GUID 未定）与空指针都不认。 */
   {
      static const uint8_t progressive[16] = {
         0xc9, 0xa0, 0x54, 0x5a, 0xec, 0xc7, 0xd9, 0x4b,
         0x8e, 0xde, 0xf3, 0xc7, 0x5d, 0xc4, 0x39, 0x3b,
      };
      static const uint8_t bob[16] = {
         0x6e, 0xa3, 0x5a, 0x33, 0x84, 0x78, 0xa4, 0x43,
         0x9c, 0x91, 0x7f, 0x87, 0xfa, 0xf3, 0xe3, 0x7e,
      };
      /* 第三个是驱动自定的自适应去隔行设备（本驱动定下的
       * 0x6b32540e-9374-4d2d-8282-b2131946187e）。 */
      static const uint8_t adaptive[16] = {
         0x0e, 0x54, 0x32, 0x6b, 0x74, 0x93, 0x2d, 0x4d,
         0x82, 0x82, 0xb2, 0x13, 0x19, 0x46, 0x18, 0x7e,
      };
      uint8_t bad[16];
      uint8_t zero[16];

      /* [SDK: um/d3dumddi.h 的 DXVADDI_VideoProcProgressiveDevice 与 DXVADDI_VideoProcBobDevice]：
       *   DXVADDI_VideoProcProgressiveDevice 0x5a54a0c9-0xc7ec-0x4bd9-8ede-f3c75dc4393b
       *   DXVADDI_VideoProcBobDevice         0x335aa36e-0x7884-0x43a4-9c91-7f87faf3e37e
       * 内存布局：Data1 低字节在前，Data2、Data3 各 2 字节低字节在前，Data4 原样。 */
      CHECK(VP_DEVICE_COUNT == 3);
      CHECK(VpDeviceGuidAt(0) != 0 && VpDeviceGuidAt(1) != 0 &&
            VpDeviceGuidAt(2) != 0);
      CHECK(memcmp(VpDeviceGuidAt(0), progressive, 16) == 0);
      CHECK(memcmp(VpDeviceGuidAt(1), bob, 16) == 0);
      CHECK(memcmp(VpDeviceGuidAt(2), adaptive, 16) == 0);
      CHECK(VpDeviceGuidAt(3) == 0 && VpDeviceGuidAt(0xffffffffu) == 0);

      CHECK(VpGuidIs(progressive, 0) && !VpGuidIs(progressive, 1));
      CHECK(VpGuidIs(bob, 1) && !VpGuidIs(bob, 0));
      CHECK(VpGuidIs(adaptive, 2) && !VpGuidIs(adaptive, 1));
      CHECK(VpGuidIndex(progressive) == 0);
      CHECK(VpGuidIndex(bob) == 1);
      CHECK(VpGuidIndex(adaptive) == 2);

      memcpy(bad, progressive, 16);
      bad[15] ^= 0x01;
      CHECK(VpGuidIndex(bad) == -1);
      memcpy(bad, bob, 16);
      bad[0] ^= 0x80;
      CHECK(VpGuidIndex(bad) == -1);
      memcpy(bad, adaptive, 16);
      bad[7] ^= 0x40;
      CHECK(VpGuidIndex(bad) == -1);

      memset(zero, 0, sizeof zero);
      CHECK(VpGuidIndex(zero) == -1);
      CHECK(VpGuidIndex(0) == -1);

      /* 设备 GUID 列表按视频描述的样本格式：DXVA2_SampleFormat 的八个取值
       * 逐一输入（0 未定、1 前一帧、2 逐行、3/4 交错、5/6 单场、7 子流）。
       * IEP2 不可用时隔行的四个只列 bob；其余列逐行与 bob（按质量从高到低）。
       * IEP2 可用时隔行的四个列自适应与 bob（自适应在前），逐行的三个仍列逐行与
       * bob 两个（逐行内容不需要去隔行）。 */
      for (uint32_t sf = 0; sf <= 7u; ++sf) {
         unsigned dev[VP_DEVICE_COUNT] = { 9u, 9u, 9u };
         const unsigned n = VpDeviceListFor(sf, dev);
         if (sf >= 3u && sf <= 6u) {
            CHECK(n == 1u && dev[0] == 1u);
            CHECK(VpDeviceListFor(sf, dev, true) == 2u && dev[0] == 2u &&
                  dev[1] == 1u);
         } else {
            CHECK(n == 2u && dev[0] == 0u && dev[1] == 1u);
            CHECK(VpDeviceListFor(sf, dev, true) == 2u && dev[0] == 0u &&
                  dev[1] == 1u);
         }
      }
   }

   /* 15. 渲染目标格式与子流格式的表：与 D3D11 视频处理器的输出、输入格式表
    * 同一组；四种视频格式是可用作主流的格式，RGB 只作子流。 */
   {
      CHECK(VpRtFormatCount() == 6);
      CHECK(VpRtFormatAt(0) == d3d10umd_d9caps::FMT_A8R8G8B8);
      CHECK(VpRtFormatAt(1) == d3d10umd_d9caps::FMT_X8R8G8B8);
      CHECK(VpRtFormatAt(2) == d3d10umd_d9caps::FMT_A8B8G8R8);
      CHECK(VpRtFormatAt(3) == d3d10umd_d9caps::FMT_A2B10G10R10);
      CHECK(VpRtFormatAt(4) == d3d10umd_d9caps::FMT_A16B16G16R16F);
      CHECK(VpRtFormatAt(5) == FMT_NV12);
      CHECK(VpRtFormatAt(6) == 0u);

      CHECK(VpRtFormatIndex(d3d10umd_d9caps::FMT_A8R8G8B8) == 0);
      CHECK(VpRtFormatIndex(d3d10umd_d9caps::FMT_A16B16G16R16F) == 4);
      CHECK(VpRtFormatIndex(FMT_NV12) == 5);
      /* 未定（0）、R5G6B5（23）与 P010 都不在表里。 */
      CHECK(VpRtFormatIndex(0u) == -1);
      CHECK(VpRtFormatIndex(23u) == -1);
      CHECK(VpRtFormatIndex(FMT_P010) == -1);

      CHECK(VpSubStreamFormatCount() == 9);
      CHECK(VpSubStreamFormatAt(0) == d3d10umd_d9caps::FMT_A16B16G16R16F);
      CHECK(VpSubStreamFormatAt(1) == d3d10umd_d9caps::FMT_A2B10G10R10);
      CHECK(VpSubStreamFormatAt(2) == d3d10umd_d9caps::FMT_A8B8G8R8);
      CHECK(VpSubStreamFormatAt(3) == d3d10umd_d9caps::FMT_A8R8G8B8);
      CHECK(VpSubStreamFormatAt(4) == d3d10umd_d9caps::FMT_X8R8G8B8);
      CHECK(VpSubStreamFormatAt(5) == FMT_AYUV);
      CHECK(VpSubStreamFormatAt(6) == FMT_NV12);
      CHECK(VpSubStreamFormatAt(7) == FMT_P010);
      CHECK(VpSubStreamFormatAt(8) == FMT_YUY2);
      CHECK(VpSubStreamFormatAt(9) == 0u);

      /* 主流只收四种视频格式；未定（0）与 RGB 格式都不收。 */
      CHECK(VpFormatAccepted(FMT_NV12) && VpFormatAccepted(FMT_P010));
      CHECK(VpFormatAccepted(FMT_YUY2) && VpFormatAccepted(FMT_AYUV));
      CHECK(!VpFormatAccepted(0u));
      CHECK(!VpFormatAccepted(d3d10umd_d9caps::FMT_A8R8G8B8));
      CHECK(!VpFormatAccepted(d3d10umd_d9caps::FMT_A16B16G16R16F));
      CHECK(!VpFormatAccepted(23u));   /* R5G6B5 */
      CHECK(!VpFormatAccepted(0xffffffffu));
   }

   /* 16. DXVADDI_VIDEOPROCESSORCAPS 的九个字段：参考帧数 0、ProcAmp 四项、九个
    * 操作位、降噪与细节增强不报；逐行设备不报去隔行，bob 设备报按行垂直拉伸。
    * 出参按字节写，36 字节。 */
   {
      CHECK(VP_OPERATIONS == 0x000001ffu);
      CHECK(VP_OP_YUV2RGB == 0x0001u && VP_OP_STRETCHX == 0x0002u);
      CHECK(VP_OP_STRETCHY == 0x0004u && VP_OP_ALPHABLEND == 0x0008u);
      CHECK(VP_OP_SUBRECTS == 0x0010u && VP_OP_SUBSTREAMS == 0x0020u);
      CHECK(VP_OP_SUBSTREAMSEXTENDED == 0x0040u);
      CHECK(VP_OP_YUV2RGBEXTENDED == 0x0080u);
      CHECK(VP_OP_ALPHABLENDEXTENDED == 0x0100u);
      /* 收缩、降噪、细节增强、平面 alpha、线性缩放、gamma 补偿与保持原始场
       * 数据（0x0200～0x8000）不报。 */
      CHECK((VP_OPERATIONS & 0x0000fe00u) == 0u);

      CHECK(VP_PROCAMP_CAPS == 0x0000000fu);
      CHECK(VP_PROCAMP_BRIGHTNESS == 0x0001u &&
            VP_PROCAMP_CONTRAST == 0x0002u &&
            VP_PROCAMP_HUE == 0x0004u &&
            VP_PROCAMP_SATURATION == 0x0008u);
      CHECK(VP_DEINTERLACE_NONE == 0x0000u);
      CHECK(VP_DEINTERLACE_BOBVERTICALSTRETCH == 0x0002u);
      CHECK(VP_NOISE_UNSUPPORTED == 0u && VP_DETAIL_UNSUPPORTED == 0u);
      CHECK(D3D9_POOL_VIDEOMEMORY == 2u);
      CHECK(VP_ELEM_CAPS == 36u);

      const VpCaps prog = VpCapsOf(0, d3d10umd_d9caps::FMT_A8R8G8B8);
      const VpCaps bob = VpCapsOf(1, d3d10umd_d9caps::FMT_A16B16G16R16F);

      CHECK(prog.input_pool == 2u);
      CHECK(prog.forward_ref_samples == 0u);
      CHECK(prog.backward_ref_samples == 0u);
      CHECK(prog.output_format == d3d10umd_d9caps::FMT_A8R8G8B8);
      CHECK(prog.deinterlace_technology == VP_DEINTERLACE_NONE);
      CHECK(prog.procamp_control_caps == VP_PROCAMP_CAPS);
      CHECK(prog.video_processor_operations == VP_OPERATIONS);
      CHECK(prog.noise_filter_technology == 0u);
      CHECK(prog.detail_filter_technology == 0u);

      CHECK(bob.output_format == d3d10umd_d9caps::FMT_A16B16G16R16F);
      CHECK(bob.deinterlace_technology == VP_DEINTERLACE_BOBVERTICALSTRETCH);

      /* 六种渲染目标都报九个操作位与九种子流格式：NV12 目标上绘制层先把各层
       * 合成到 RGB 中间表面再写两个平面，多路与 alpha 混合同样生效。 */
      const VpCaps yuv = VpCapsOf(0, FMT_NV12);
      CHECK(VP_OPERATIONS == 0x000001ffu);
      CHECK(yuv.video_processor_operations == VP_OPERATIONS);
      CHECK(VpSubStreamFormatCountFor(FMT_NV12) == 9u);
      for (unsigned i = 0; i < VpRtFormatCount(); ++i) {
         CHECK(VpCapsOf(1, VpRtFormatAt(i)).video_processor_operations ==
               VP_OPERATIONS);
         CHECK(VpSubStreamFormatCountFor(VpRtFormatAt(i)) == 9u);
      }
      CHECK(VpRtFormatAt(VpRtFormatCount() - 1u) == FMT_NV12);

      /* 格式表由 D3D11 的格式表生成：每一项的 DXGI 值在 D3D11 一侧带相应的
       * 支持位，配对表与 D3D9 一侧的换算（VpDxgiFormatOf）同一份。 */
      for (unsigned i = 0; i < VpRtFormatCount(); ++i) {
         const uint32_t dxgi = VpDxgiOfD3d9(VpRtFormatAt(i));
         CHECK(dxgi != 0u);
         CHECK((d3d10umd_vidvp::FormatSupportBits(dxgi) &
                d3d10umd_vidvp::kFormatOutput) != 0u);
      }
      for (unsigned i = 0; i < VpSubStreamFormatCount(); ++i) {
         const uint32_t dxgi = VpDxgiOfD3d9(VpSubStreamFormatAt(i));
         CHECK(dxgi == d3d10umd_vidvp::FormatTableAt(i)->dxgi);
      }
      CHECK(VpDxgiOfD3d9(23u) == 0u);

      uint8_t bytes[VP_ELEM_CAPS];

      VpWriteCaps(bob, bytes);
      CHECK(((const uint32_t *)bytes)[0] == 2u);
      CHECK(((const uint32_t *)bytes)[1] == 0u);
      CHECK(((const uint32_t *)bytes)[2] == 0u);
      CHECK(((const uint32_t *)bytes)[3] ==
            d3d10umd_d9caps::FMT_A16B16G16R16F);
      CHECK(((const uint32_t *)bytes)[4] == VP_DEINTERLACE_BOBVERTICALSTRETCH);
      CHECK(((const uint32_t *)bytes)[5] == VP_PROCAMP_CAPS);
      CHECK(((const uint32_t *)bytes)[6] == VP_OPERATIONS);
      CHECK(((const uint32_t *)bytes)[7] == 0u);
      CHECK(((const uint32_t *)bytes)[8] == 0u);
   }

   /* 17. ProcAmp 的四项范围：16.16 定点，取值与 D3D11 视频处理器同一组。 */
   {
      CHECK(VpProcAmpIndex(VP_PROCAMP_BRIGHTNESS) == 0);
      CHECK(VpProcAmpIndex(VP_PROCAMP_CONTRAST) == 1);
      CHECK(VpProcAmpIndex(VP_PROCAMP_HUE) == 2);
      CHECK(VpProcAmpIndex(VP_PROCAMP_SATURATION) == 3);
      /* 未定（DXVADDI_PROCAMP_NONE = 0）、多位与越界值都不认。 */
      CHECK(VpProcAmpIndex(0u) == -1);
      CHECK(VpProcAmpIndex(0x00000003u) == -1);
      CHECK(VpProcAmpIndex(0x00000010u) == -1);
      CHECK(VpProcAmpIndex(0xffffffffu) == -1);

      CHECK(VpFixed(1, 0) == 0x00010000);
      CHECK(VpFixed(-1, 0) == (int32_t)0xffff0000u);
      CHECK(VP_ELEM_RANGE == 16u);

      const VpValueRange brightness = VpProcAmpRange(0);
      const VpValueRange contrast = VpProcAmpRange(1);
      const VpValueRange hue = VpProcAmpRange(2);
      const VpValueRange saturation = VpProcAmpRange(3);
      const VpValueRange none = VpProcAmpRange(4);

      CHECK(brightness.min_value == VpFixed(-1, 0));
      CHECK(brightness.max_value == VpFixed(1, 0));
      CHECK(brightness.default_value == 0);
      CHECK(brightness.step_size == 655);

      CHECK(contrast.min_value == 0 && contrast.default_value == VpFixed(1, 0));
      CHECK(contrast.max_value == VpFixed(2, 0));
      CHECK(contrast.step_size == 655);

      CHECK(hue.min_value == VpFixed(-180, 0));
      CHECK(hue.max_value == VpFixed(180, 0));
      CHECK(hue.default_value == 0 && hue.step_size == VpFixed(1, 0));

      CHECK(saturation.min_value == 0);
      CHECK(saturation.max_value == VpFixed(2, 0));
      CHECK(saturation.default_value == VpFixed(1, 0));
      CHECK(saturation.step_size == 655);

      CHECK(none.min_value == 0 && none.max_value == 0);
      CHECK(none.default_value == 0 && none.step_size == 0);

      uint8_t bytes[VP_ELEM_RANGE];

      VpWriteRange(hue, bytes);
      CHECK(((const uint32_t *)bytes)[0] == (uint32_t)VpFixed(-180, 0));
      CHECK(((const uint32_t *)bytes)[1] == (uint32_t)VpFixed(180, 0));
      CHECK(((const uint32_t *)bytes)[2] == 0u);
      CHECK(((const uint32_t *)bytes)[3] == (uint32_t)VpFixed(1, 0));
   }

   /* 18. 滤镜属性：12 个序号全部属降噪与细节增强，本驱动不报告；序号越界与
    * 未定（0）另算一类。 */
   {
      CHECK(VP_FILTER_SETTING_MIN == 1u && VP_FILTER_SETTING_MAX == 12u);
      CHECK(VpFilterSettingIndex(0u) == -1);
      CHECK(VpFilterSettingIndex(13u) == -1);
      CHECK(VpFilterSettingIndex(0xffffffffu) == -1);
      for (uint32_t s = 1; s <= 12; ++s) {
         CHECK(VpFilterSettingIndex(s) == (int)s - 1);
         CHECK(VpFilterSettingName(s)[0] != '\0');
      }
      CHECK(strcmp(VpFilterSettingName(1), "noise-luma-level") == 0);
      CHECK(strcmp(VpFilterSettingName(6), "noise-chroma-radius") == 0);
      CHECK(strcmp(VpFilterSettingName(7), "detail-luma-level") == 0);
      CHECK(strcmp(VpFilterSettingName(12), "detail-chroma-radius") == 0);
      CHECK(strcmp(VpFilterSettingName(0), "out-of-range") == 0);
      CHECK(strcmp(VpFilterSettingName(13), "out-of-range") == 0);
   }

   /* 19. 入参核对：八个原因按次序取第一个不成立的；滤镜一项在序号合法时给
    * filter-unsupported。出参长度逐类型核对。 */
   {
      VpInputCheck c;

      CHECK(VP_OK == 0u && VP_FILTER_UNSUPPORTED == 8u);
      for (unsigned v = 0; v <= VP_FILTER_UNSUPPORTED; ++v)
         CHECK(VpVerdictName(v)[0] != '\0');
      CHECK(strcmp(VpVerdictName(VP_OK), "ok") == 0);
      CHECK(strcmp(VpVerdictName(VP_NO_INFO), "no-info") == 0);
      CHECK(strcmp(VpVerdictName(VP_NO_GUID), "no-guid") == 0);
      CHECK(strcmp(VpVerdictName(VP_UNKNOWN_GUID), "unknown-guid") == 0);
      CHECK(strcmp(VpVerdictName(VP_BAD_FORMAT), "format") == 0);
      CHECK(strcmp(VpVerdictName(VP_BAD_RT_FORMAT), "rt-format") == 0);
      CHECK(strcmp(VpVerdictName(VP_BAD_PROCAMP), "procamp") == 0);
      CHECK(strcmp(VpVerdictName(VP_BAD_FILTER), "filter-index") == 0);
      CHECK(strcmp(VpVerdictName(VP_FILTER_UNSUPPORTED),
                   "filter-unsupported") == 0);

      memset(&c, 0, sizeof c);
      CHECK(VpInputVerdict(c) == VP_NO_INFO);
      c.info = true;
      CHECK(VpInputVerdict(c) == VP_NO_GUID);
      c.guid = true;
      CHECK(VpInputVerdict(c) == VP_UNKNOWN_GUID);
      c.known = true;
      CHECK(VpInputVerdict(c) == VP_BAD_FORMAT);
      c.format_ok = true;
      CHECK(VpInputVerdict(c) == VP_OK);
      c.check_rt = true;
      CHECK(VpInputVerdict(c) == VP_BAD_RT_FORMAT);
      c.rt_ok = true;
      CHECK(VpInputVerdict(c) == VP_OK);
      c.check_procamp = true;
      CHECK(VpInputVerdict(c) == VP_BAD_PROCAMP);
      c.procamp_ok = true;
      CHECK(VpInputVerdict(c) == VP_OK);
      c.check_filter = true;
      CHECK(VpInputVerdict(c) == VP_BAD_FILTER);
      c.filter_ok = true;
      CHECK(VpInputVerdict(c) == VP_FILTER_UNSUPPORTED);

      /* 前一项不成立时后面的填什么都取前面的原因。 */
      memset(&c, 0, sizeof c);
      c.guid = c.known = c.format_ok = c.rt_ok = true;
      c.procamp_ok = c.filter_ok = true;
      c.check_rt = c.check_procamp = c.check_filter = true;
      CHECK(VpInputVerdict(c) == VP_NO_INFO);

      CHECK(VpOutSize(VID_GETVIDEOPROCESSORDEVICEGUIDCOUNT, 0) == 4u);
      CHECK(VpOutSize(VID_GETVIDEOPROCESSORDEVICEGUIDS, 2) == 32u);
      CHECK(VpOutSize(VID_GETVIDEOPROCESSORRTFORMATCOUNT, 0) == 4u);
      CHECK(VpOutSize(VID_GETVIDEOPROCESSORRTFORMATS, 6) == 24u);
      CHECK(VpOutSize(VID_GETVIDEOPROCESSORRTSUBSTREAMFORMATCOUNT, 0) == 4u);
      CHECK(VpOutSize(VID_GETVIDEOPROCESSORRTSUBSTREAMFORMATS, 9) == 36u);
      CHECK(VpOutSize(VID_GETVIDEOPROCESSORCAPS, 1) == 36u);
      CHECK(VpOutSize(VID_GETPROCAMPRANGE, 1) == 16u);
      CHECK(VpOutSize(VID_FILTERPROPERTYRANGE, 1) == 16u);
      CHECK(VpOutSize(VID_GETEXTENSIONGUIDCOUNT, 0) == 4u);
      CHECK(VpOutSize(VID_GETEXTENSIONGUIDS, 0) == 0u);
      CHECK(VpOutSize(VID_GETEXTENSIONCAPS, 0) == 0u);
      CHECK(VpOutSize(VID_GETDECODEGUIDCOUNT, 0) == 0u);
      CHECK(VpOutSize(42u, 0) == 0u);

      /* 扩展设备三类：GUID 数回 0；列表与能力按原因拒绝。 */
      CHECK(VpExtensionAnswerFor(VID_GETEXTENSIONGUIDCOUNT) ==
            VP_EXTENSION_COUNT_ZERO);
      CHECK(VpExtensionAnswerFor(VID_GETEXTENSIONGUIDS) ==
            VP_EXTENSION_REJECT);
      CHECK(VpExtensionAnswerFor(VID_GETEXTENSIONCAPS) ==
            VP_EXTENSION_REJECT);
      CHECK(VP_EXTENSION_COUNT_ZERO != VP_EXTENSION_REJECT);
   }

   /* 20. 真实输入：把四个结构的判定项逐个输入。合法的一组（NV12 主流 +
    * A8R8G8B8 目标 + 亮度）判 ok；其余是"未定""未指定"的取值
    * （VideoDesc 各枚举的 Unknown 都是 0、D3DDDIFMT_UNKNOWN、PROCAMP_NONE、
    * DXVADDI_SampleUnknown）与边界，逐项给出原因。 */
   {
      VpInputCheck c;

      /* 合法的一组：逐行设备 + NV12 + A8R8G8B8 + 亮度；扩展格式的六段全填
       * 未定值（SDK 头里六个枚举的 Unknown 都是 0）。 */
      memset(&c, 0, sizeof c);
      c.info = true;
      c.guid = true;
      c.known = VpGuidIndex(VpDeviceGuidAt(0)) >= 0;
      c.format_ok = VpFormatAccepted(FMT_NV12);
      c.check_rt = true;
      c.rt_ok = VpRtFormatIndex(d3d10umd_d9caps::FMT_A8R8G8B8) >= 0;
      c.check_procamp = true;
      c.procamp_ok = VpProcAmpIndex(VP_PROCAMP_BRIGHTNESS) >= 0;
      CHECK(VpInputVerdict(c) == VP_OK);

      /* DXVADDI_EXTENDEDFORMAT 的未定组合不影响判定：SampleFormat 0
       * （DXVADDI_SampleUnknown）、VideoChromaSubsampling 0、NominalRange 0、
       * VideoTransferMatrix 0、VideoLighting 0、VideoPrimaries 0、
       * VideoTransferFunction 0 —— 六个子枚举的未定值合起来整个 DWORD 是 0。
       * 入口只取 VideoDesc.Format，不读扩展格式，原因见 D3D9VideoCaps.h 第 6
       * 节（判定只看格式与目标格式）。 */

      /* 未定的视频描述格式（D3DDDIFMT_UNKNOWN = 0）：format。 */
      c.format_ok = VpFormatAccepted(0u);
      CHECK(VpInputVerdict(c) == VP_BAD_FORMAT);
      c.format_ok = true;

      /* 未定的目标格式（0）与 R5G6B5（23）：rt-format。 */
      c.rt_ok = VpRtFormatIndex(0u) >= 0;
      CHECK(VpInputVerdict(c) == VP_BAD_RT_FORMAT);
      c.rt_ok = VpRtFormatIndex(23u) >= 0;
      CHECK(VpInputVerdict(c) == VP_BAD_RT_FORMAT);
      c.rt_ok = true;

      /* 未定的 ProcAmp 位（DXVADDI_PROCAMP_NONE = 0）与多位：procamp。 */
      c.procamp_ok = VpProcAmpIndex(0u) >= 0;
      CHECK(VpInputVerdict(c) == VP_BAD_PROCAMP);
      c.procamp_ok = VpProcAmpIndex(0x00000003u) >= 0;
      CHECK(VpInputVerdict(c) == VP_BAD_PROCAMP);
      c.procamp_ok = true;

      /* 滤镜：1～12 都按 filter-unsupported（降噪与细节增强不报告），0 与 13
       * 按 filter-index。 */
      c.check_procamp = false;
      c.check_filter = true;
      for (uint32_t s = 1; s <= 12; ++s) {
         c.filter_ok = VpFilterSettingIndex(s) >= 0;
         CHECK(VpInputVerdict(c) == VP_FILTER_UNSUPPORTED);
      }
      c.filter_ok = VpFilterSettingIndex(0u) >= 0;
      CHECK(VpInputVerdict(c) == VP_BAD_FILTER);
      c.filter_ok = VpFilterSettingIndex(13u) >= 0;
      CHECK(VpInputVerdict(c) == VP_BAD_FILTER);

      /* 设备 GUID 换成 bob 的第 16 个字节改一位：unknown-guid。 */
      {
         uint8_t bad[16];

         memcpy(bad, VpDeviceGuidAt(1), 16);
         bad[8] ^= 0x40;
         c.known = VpGuidIndex(bad) >= 0;
         CHECK(VpInputVerdict(c) == VP_UNKNOWN_GUID);
      }
   }

   /* 21. DXVA-HD 六类：Caps3 的 DXVAHD 位、设备能力 44 字节、输入 6 种与输出
    * 2 种格式、两个处理器（逐行与 bob）36 字节、自定帧率 0 项、四个 ProcAmp
    * 滤镜的 16 字节范围与七个序号。 */
   {
      /* Caps3：D3D9FillCaps 的原值 0x3a0 去掉 LINEAR_TO_SRGB（0x80）= 0x320
       * （ALPHA_FULLSCREEN_FLIP_OR_DISCARD 0x20、COPY_TO_VIDMEM 0x100、
       * COPY_TO_SYSTEMMEM 0x200）[SDK: shared/d3d9caps.h 的 D3DCAPS3_*]，加
       * D3DCAPS3_DXVAHD 后是 0x720：与置位之前只差这一位。 */
      const unsigned caps3_base = 0x000003a0u & ~0x00000080u;
      const unsigned caps3_now = VideoCaps3WithDxvaHd(caps3_base);

      CHECK(VID_CAPS3_DXVAHD == 0x00000400u);
      CHECK(caps3_base == 0x00000320u);
      CHECK(caps3_now == 0x00000720u);
      CHECK((caps3_now & ~caps3_base) == VID_CAPS3_DXVAHD);
      CHECK((caps3_now ^ caps3_base) == VID_CAPS3_DXVAHD);
      CHECK((caps3_now & ~VID_CAPS3_DXVAHD) == caps3_base);
      CHECK(VideoCaps3WithDxvaHd(caps3_now) == caps3_now);   /* 幂等 */

      /* 设备能力：十一个 UINT，44 字节。 */
      const HdDeviceCaps dc = HdDeviceCapsOf();
      uint32_t raw[11];

      CHECK(HD_ELEM_DEVICE_CAPS == 44 && sizeof raw == 44);
      HdWriteDeviceCaps(dc, raw);
      CHECK(raw[0] == 0u);                   /* Reserved */
      CHECK(raw[1] == 0x0000001cu);          /* RGB 范围、矩阵、标称范围 */
      CHECK((raw[1] & 0x00000001u) == 0u);   /* LINEAR_SPACE 不报 */
      CHECK((raw[1] & 0x00000002u) == 0u);   /* xvYCC 不报 */
      CHECK(raw[2] == 0x00000011u);          /* alpha 填充与旋转 */
      CHECK(raw[3] == 0x0000000fu);          /* ProcAmp 四项 */
      CHECK(raw[4] == 0u);                   /* 输入格式的额外能力不报 */
      CHECK(raw[5] == 2u);                   /* D3DDDIPOOL_VIDEOMEMORY */
      CHECK(raw[6] == 6u);                   /* 输出格式 6 种 */
      CHECK(raw[7] == 6u);                   /* 输入格式 6 种 */
      CHECK(raw[8] == 2u);                   /* 两个处理器 */
      CHECK(raw[9] == 8u);                   /* 8 路输入流 */
      CHECK(raw[10] == 8u);                  /* 8 项流状态 */
      CHECK(dc.output_format_count == HdOutputFormatCount());
      CHECK(dc.input_format_count == HdInputFormatCount());
      CHECK(dc.video_processor_count == HD_PROCESSOR_COUNT);

      /* 输入与输出格式：输入是四种视频格式与 A8R8G8B8、X8R8G8B8；输出与
       * DXVA2 的渲染目标格式同一组六种。 */
      CHECK(HdInputFormatCount() == 6);
      CHECK(HdInputFormatAt(0) == FMT_NV12 && HdInputFormatAt(1) == FMT_P010);
      CHECK(HdInputFormatAt(2) == FMT_YUY2 && HdInputFormatAt(3) == FMT_AYUV);
      CHECK(HdInputFormatAt(4) == d3d10umd_d9caps::FMT_A8R8G8B8);
      CHECK(HdInputFormatAt(5) == d3d10umd_d9caps::FMT_X8R8G8B8);
      CHECK(HdInputFormatAt(6) == 0u);
      CHECK(HdOutputFormatCount() == 6);
      CHECK(HdOutputFormatAt(0) == d3d10umd_d9caps::FMT_A8R8G8B8);
      CHECK(HdOutputFormatAt(1) == d3d10umd_d9caps::FMT_X8R8G8B8);
      CHECK(HdOutputFormatAt(2) == d3d10umd_d9caps::FMT_A8B8G8R8);
      CHECK(HdOutputFormatAt(3) == d3d10umd_d9caps::FMT_A2B10G10R10);
      CHECK(HdOutputFormatAt(4) == d3d10umd_d9caps::FMT_A16B16G16R16F);
      CHECK(HdOutputFormatAt(5) == FMT_NV12);
      CHECK(HdOutputFormatAt(6) == 0u);
      for (unsigned i = 0; i < HdOutputFormatCount(); ++i)
         CHECK(HdOutputFormatAt(i) == VpRtFormatAt(i));

      /* 格式列表按每项 4 字节写出（37、38 两类的出参）。 */
      {
         uint32_t list[6];

         memset(list, 0xff, sizeof list);
         for (unsigned i = 0; i < HdInputFormatCount(); ++i)
            HdWriteFormat(HdInputFormatAt(i),
                          (uint8_t *)list + (size_t)i * HD_ELEM_FORMAT);
         for (unsigned i = 0; i < HdInputFormatCount(); ++i)
            CHECK(list[i] == HdInputFormatAt(i));
      }

      /* 两个处理器：36 字节，GUID 与视频处理设备同一对，过去与将来帧数 0，
       * 逆电视电影与自定帧率 0；逐行的去隔行技术 0，bob 报按行垂直拉伸。 */
      CHECK(HD_ELEM_VP_CAPS == 36);
      CHECK(HD_PROCESSOR_COUNT == 2u);
      for (unsigned i = 0; i < HD_PROCESSOR_COUNT; ++i) {
         const HdVpCaps c = HdVpCapsOf(i);
         uint8_t raw_vp[36];

         CHECK(memcmp(c.guid, VpDeviceGuidAt(i), 16) == 0);
         CHECK(c.past_frames == 0u && c.future_frames == 0u);
         CHECK(c.itelecine_caps == 0u && c.custom_rate_count == 0u);
         CHECK(c.processor_caps == (i == 1u ? 0x00000002u : 0u));
         HdWriteVpCaps(c, raw_vp);
         CHECK(memcmp(raw_vp, VpDeviceGuidAt(i), 16) == 0);
         CHECK(word_at(raw_vp + 16) == 0u);              /* PastFrames */
         CHECK(word_at(raw_vp + 20) == 0u);              /* FutureFrames */
         CHECK(word_at(raw_vp + 24) == c.processor_caps);
         CHECK(word_at(raw_vp + 28) == 0u);              /* ITelecineCaps */
         CHECK(word_at(raw_vp + 32) == 0u);              /* CustomRateCount */
      }

      /* 处理器序号越界：GUID 全 0、其余为 0。 */
      {
         const HdVpCaps c = HdVpCapsOf(HD_PROCESSOR_COUNT);

         for (unsigned i = 0; i < 16; ++i)
            CHECK(c.guid[i] == 0u);
         CHECK(c.processor_caps == 0u && c.custom_rate_count == 0u);
      }

      /* 自定帧率：两个处理器都是 0 项，出参 0 字节。 */
      CHECK(HdItemCount(VID_DXVAHD_GETVPCUSTOMRATES) == 0u);
      CHECK(HdOutSize(VID_DXVAHD_GETVPCUSTOMRATES, 0) == 0u);

      /* 四个 ProcAmp 滤镜的范围：三个 INT 加乘数的位型，16 字节。 */
      CHECK(HD_ELEM_FILTER_RANGE == 16);
      {
         struct Case {
            uint32_t filter;
            int32_t  minimum;
            int32_t  maximum;
            int32_t  def;
            uint32_t mult_bits;
            float    mult;
         };
         static const Case cases[] = {
            { HD_FILTER_BRIGHTNESS, -128, 128, 0,   0x3c000000u, 0.0078125f },
            { HD_FILTER_CONTRAST,   0,    256, 128, 0x3c000000u, 0.0078125f },
            { HD_FILTER_HUE,        -180, 180, 0,   0x3f800000u, 1.0f },
            { HD_FILTER_SATURATION, 0,    256, 128, 0x3c000000u, 0.0078125f },
         };

         for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            const HdFilterRange r = HdFilterRangeOf(cases[i].filter);
            uint32_t raw_r[4];
            float mult;

            CHECK(r.minimum == cases[i].minimum);
            CHECK(r.maximum == cases[i].maximum);
            CHECK(r.default_value == cases[i].def);
            CHECK(r.multiplier_bits == cases[i].mult_bits);
            memcpy(&mult, &r.multiplier_bits, sizeof mult);
            CHECK(mult == cases[i].mult);
            HdWriteFilterRange(r, raw_r);
            CHECK(raw_r[0] == (uint32_t)cases[i].minimum);
            CHECK(raw_r[1] == (uint32_t)cases[i].maximum);
            CHECK(raw_r[2] == (uint32_t)cases[i].def);
            CHECK(raw_r[3] == cases[i].mult_bits);
         }
      }

      /* 不报的三种滤镜与越界序号：四个值全 0。 */
      for (uint32_t f = 4u; f <= 8u; ++f) {
         const HdFilterRange r = HdFilterRangeOf(f);

         CHECK(r.minimum == 0 && r.maximum == 0 && r.default_value == 0);
         CHECK(r.multiplier_bits == 0u);
      }

      /* 滤镜序号的核对：0～3 报，4～6 不支持，7 与更大值越界。 */
      for (uint32_t f = 0; f <= 3u; ++f)
         CHECK(HdFilterVerdictOf(f) == HD_FILTER_OK);
      for (uint32_t f = 4u; f <= 6u; ++f)
         CHECK(HdFilterVerdictOf(f) == HD_FILTER_UNSUPPORTED);
      CHECK(HdFilterVerdictOf(7u) == HD_FILTER_INDEX);
      CHECK(HdFilterVerdictOf(0xffffffffu) == HD_FILTER_INDEX);
      CHECK(strcmp(HdFilterName(0u), "brightness") == 0);
      CHECK(strcmp(HdFilterName(3u), "saturation") == 0);
      CHECK(strcmp(HdFilterName(4u), "noise-reduction") == 0);
      CHECK(strcmp(HdFilterName(6u), "anamorphic-scaling") == 0);
      CHECK(strcmp(HdFilterName(7u), "out-of-range") == 0);
      CHECK(strcmp(HdFilterVerdictName(HD_FILTER_OK), "ok") == 0);
      CHECK(strcmp(HdFilterVerdictName(HD_FILTER_INDEX), "filter-index") == 0);
      CHECK(strcmp(HdFilterVerdictName(HD_FILTER_UNSUPPORTED),
                   "filter-unsupported") == 0);

      /* 六个类型的项数与出参长度。 */
      CHECK(HdItemCount(VID_DXVAHD_GETVPDEVCAPS) == 1u);
      CHECK(HdItemCount(VID_DXVAHD_GETVPOUTPUTFORMATS) == 6u);
      CHECK(HdItemCount(VID_DXVAHD_GETVPINPUTFORMATS) == 6u);
      CHECK(HdItemCount(VID_DXVAHD_GETVPCAPS) == 2u);
      CHECK(HdItemCount(VID_DXVAHD_GETVPFILTERRANGE) == 1u);
      CHECK(HdItemCount(42u) == 0u);
      CHECK(HdOutSize(VID_DXVAHD_GETVPDEVCAPS, 1) == 44u);
      CHECK(HdOutSize(VID_DXVAHD_GETVPOUTPUTFORMATS, 6) == 24u);
      CHECK(HdOutSize(VID_DXVAHD_GETVPINPUTFORMATS, 6) == 24u);
      CHECK(HdOutSize(VID_DXVAHD_GETVPCAPS, 2) == 72u);
      CHECK(HdOutSize(VID_DXVAHD_GETVPFILTERRANGE, 1) == 16u);
      CHECK(HdOutSize(42u, 0) == 0u);
   }

   /* 22. 两个专利开关的 D3DKMT 读数换算（RegSwitchReadFromKmt）：逐行输入
    * nt、status、size、dword，核对 SwitchKindFromRead 的种类、读到时的值与
    * hr 原值。 */
   {
      struct KmtRow {
         long     nt;     /* D3DKMTQueryAdapterInfo 的返回值 */
         unsigned status; /* 回执的 D3DDDI_QUERYREGISTRY_STATUS */
         unsigned size;   /* 回执的 OutputValueSize */
         unsigned dword;  /* 回执的 OutputDword */
         int      kind;   /* SwitchKindFromRead 的期望 */
         uint32_t value;  /* on 与 off-value 时的期望取值 */
         unsigned hr;     /* call-failed 时的期望 hr（其余种类回执原值） */
      };
      static const KmtRow rows[] = {
         /* 开发板实测：适配器键里没有这个值（REG_SZ 与 REG_MULTI_SZ 两种
          * 请求相同），vkregprobe 读到 nt=0xC0000034、status=SUCCESS(0)、
          * output_size=0。 */
         { (long)0xC0000034L, 0u, 0u, 0u,
           d3d10umd_vidcaps::SWITCH_KIND_MISSING, 0u, 0xC0000034u },
         /* 开发板实测：值是 REG_DWORD、按字符串类型查，vkregprobe 读到
          * nt=0xC000000D（类型不符）。 */
         { (long)0xC000000DL, 0u, 0u, 0u,
           d3d10umd_vidcaps::SWITCH_KIND_WRONG_TYPE, 0u, 0xC000000Du },
         /* 开发板实测：两个开关写成 1 之后读到 on（size 4、dword 1）。 */
         { 0L, 0u, 4u, 1u, d3d10umd_vidcaps::SWITCH_KIND_ON, 1u, 0u },
         { 0L, 0u, 4u, 0u, d3d10umd_vidcaps::SWITCH_KIND_OFF_VALUE, 0u, 0u },
         { 0L, 0u, 4u, 7u, d3d10umd_vidcaps::SWITCH_KIND_OFF_VALUE, 7u, 0u },
         /* 缓冲不够：回执状态 1（BUFFER_OVERFLOW），值比 4 字节长，不是
          * REG_DWORD。 */
         { 0L, 1u, 8u, 0u,
           d3d10umd_vidcaps::SWITCH_KIND_WRONG_TYPE, 0u, 0u },
         /* 回执状态 2（FAIL）：键里没有这个值。 */
         { 0L, 2u, 0u, 0u,
           d3d10umd_vidcaps::SWITCH_KIND_MISSING, 0u, 0u },
         /* SDK 之外的回执状态（D3DDDI_QUERYREGISTRY_STATUS_MAX = 3 起都是）。 */
         { 0L, 3u, 0u, 0u,
           d3d10umd_vidcaps::SWITCH_KIND_BAD_STATUS, 0u, 0u },
         /* 其余非 0 的 nt 一律调用失败，hr 带原值。 */
         { (long)0xC0000001L, 0u, 0u, 0u,
           d3d10umd_vidcaps::SWITCH_KIND_CALL_FAILED, 0u, 0xC0000001u },
         /* 告警级的 NTSTATUS 同列（D3DKMTQueryAdapterInfo 失败不回成功级码，
          * 防御的一支）。 */
         { (long)0x80000005L, 0u, 0u, 0u,
           d3d10umd_vidcaps::SWITCH_KIND_CALL_FAILED, 0u, 0x80000005u },
      };

      for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); ++i) {
         const d3d10umd_policy::RegSwitchRead r =
            RegSwitchReadFromKmt(rows[i].nt, rows[i].status, rows[i].size,
                                 rows[i].dword);
         const int kind = d3d10umd_vidcaps::SwitchKindFromRead(r);

         CHECK(kind == rows[i].kind);
         CHECK(d3d10umd_vidcaps::SwitchValueFromKind(kind, r.dword) ==
               rows[i].value);
         CHECK(r.hr == rows[i].hr);
         CHECK(r.status == rows[i].status);
         CHECK(r.size == rows[i].size);
         CHECK(r.dword == rows[i].dword);
      }

      /* 没读到的种类不参与"读到"判定（present 为假），state 不带 ON/OFF。 */
      const d3d10umd_policy::RegSwitchRead missing =
         RegSwitchReadFromKmt((long)0xC0000034L, 0u, 0u, 0u);

      CHECK(missing.state == d3d10umd_policy::REG_SWITCH_UNSET);
      CHECK(!d3d10umd_vidcaps::SwitchPresentFromKind(
         d3d10umd_vidcaps::SwitchKindFromRead(missing)));
   }

   /* 23. 节点映射（D3D9 一侧）：两组内核节点表，按节点元数据记下映射，走 D3D9 的
    * 计划与解码组的 GUID 表。c1 是 VideoAv1=1、VideoEnc=1：节点 1 VDPU381、
    * 2 VDPU981、3 VEPU580；c2 是 VideoAv1=0、VideoEnc=1：节点 1 VDPU381、
    * 2 VEPU580（编码节点前移到 2）。结论与 D3D11 一侧相同：c2 时 AV1 不报（同一
    * 读数 Nodes 3 下按节点数判会误报 AV1）。名字逐字取契约头的 RKG_VID_NODE_NAME_STR_*。 */
   {
      using namespace d3d10umd_vidcaps;
      struct Node { uint32_t ordinal; const char *name; uint32_t type; };
      const Node c1[] = { { 0, "Mali-G610 CSF", 1u }, { 1, RKG_VID_NODE_NAME_STR_VDPU381, 2u },
                          { 2, RKG_VID_NODE_NAME_STR_VDPU981, 2u },
                          { 3, RKG_VID_NODE_NAME_STR_VEPU580, 3u } };
      const Node c2[] = { { 0, "Mali-G610 CSF", 1u }, { 1, RKG_VID_NODE_NAME_STR_VDPU381, 2u },
                          { 2, RKG_VID_NODE_NAME_STR_VEPU580, 3u } };
      VideoNodeMap m1 = VideoNodeMapEmpty();
      VideoNodeMap m2 = VideoNodeMapEmpty();

      for (unsigned i = 0; i < sizeof c1 / sizeof c1[0]; ++i)
         VideoNodeMapAdd(&m1, c1[i].name, c1[i].type, c1[i].ordinal);
      for (unsigned i = 0; i < sizeof c2 / sizeof c2[0]; ++i)
         VideoNodeMapAdd(&m2, c2[i].name, c2[i].type, c2[i].ordinal);
      CHECK(m1.ordinal[0] == 1u && m1.ordinal[1] == 2u && m1.ordinal[2] == 3u &&
            m1.ordinal[3] == 0u && m1.ordinal[4] == 0u);
      CHECK(m2.ordinal[0] == 1u && m2.ordinal[1] == 0u && m2.ordinal[2] == 2u &&
            m2.ordinal[3] == 0u && m2.ordinal[4] == 0u);
      CHECK(VideoNodeOrdinal(m1, RKG_VID_SUB_UNIT_VDPU981) == 2u);
      CHECK(VideoNodeOrdinal(m2, RKG_VID_SUB_UNIT_VEPU580) == 2u);

      /* 开发板读数形（版本 5、264 字节），c1 的 Nodes 4、c2 的 Nodes 3。 */
      const VideoState s1 = state(264u, 5u, 4u, 1u, 1u, 264u);
      const VideoState s2 = state(264u, 5u, 3u, 1u, 1u, 264u);
      const ProfilePlan p1 = BuildProfilePlan(true, 1u, true, 1u, s1, m1);
      const ProfilePlan p2 = BuildProfilePlan(true, 1u, true, 1u, s2, m2);

      CHECK(ProfileCount(p1) == 6u);
      CHECK(DecodeOutSize(VID_GETDECODEGUIDS, ProfileCount(p1)) == 6u * DECODE_ELEM_GUID);
      CHECK(ProfileCount(p2) == 5u);
      CHECK(DecodeOutSize(VID_GETDECODEGUIDS, ProfileCount(p2)) == 5u * DECODE_ELEM_GUID);
      CHECK(!p2.rows[CODEC_AV1_MAIN].reported);
      CHECK(p2.rows[CODEC_AV1_MAIN].status == ROW_NODE_UNAVAILABLE);
      CHECK(p2.rows[CODEC_VP9_PROFILE2].reported);
      for (uint32_t i = 0; i < ProfileCount(p2); ++i)
         CHECK(!GuidEqual(*ProfileAt(p2, i), PROFILE_TABLE[CODEC_AV1_MAIN].guid));
      /* 解码组：AV1 的 GUID 在 c2 下不在报出的表里（16～21 类回 not-reported）。 */
      CHECK(DecoderConfigCount(PROFILE_TABLE[CODEC_AV1_MAIN].guid, p2) == 0u);
      CHECK(DecoderConfigCount(PROFILE_TABLE[CODEC_AV1_MAIN].guid, p1) == 1u);
   }

   /* 24. VDPU121 的六行：表长 12，库与接线已就绪，报出与否按 CodecNodeAvailable。
    * VideoAv1=1、VideoEnc=1（开发板现行设置：节点 1 VDPU381、2 VDPU981、3 VEPU580，
    * 映射 1 2 3 0 0）下解码组报出的 GUID 与次序与起点相同，即
    * H.264、HEVC Main、HEVC Main10、VP9 profile 0、VP9 profile 2、AV1 Main 六个，
    * 六行状态 node-unavailable（本单元没有节点）。VDPU121 有节点时（映射
    * 1 2 3 4 0）十二行都报出，前六行次序不变、六个旧格式按表序在后，解码组十二个
    * GUID。汇总行的列表按 D3D9VideoCaps.cpp 与 VideoCaps.cpp 的缓冲（256、512、
    * 1280）拼。 */
   {
      using namespace d3d10umd_vidcaps;
      static const uint32_t want_a[6] = {
         0x1b81be68u, 0x5b11d51bu, 0x107af0e0u, 0x463707f8u, 0xa4c749efu, 0xb8be4ccbu,
      };
      static const uint32_t want_legacy_a[6] = {
         0xee27417fu, 0x6f3ec719u, 0x86695f12u, 0xefd64d74u, 0xed418a9fu, 0x90b899eau,
      };
      const VideoNodeMap c1 = { { 1u, 2u, 3u, 0u, 0u } };
      const VideoNodeMap c4 = { { 1u, 2u, 3u, 4u, 0u } };
      const VideoState s1 = state(264u, 5u, 4u, 1u, 1u, 264u);
      const ProfilePlan p1 = BuildProfilePlan(true, 1u, true, 1u, s1, c1);
      const ProfilePlan p4 = BuildProfilePlan(true, 1u, true, 1u, s1, c4);

      CHECK(DECODE_PROFILE_MAX == 18);
      CHECK(ProfileCount(p1) == 6u);
      CHECK(DecodeOutSize(VID_GETDECODEGUIDS, ProfileCount(p1)) == 6u * DECODE_ELEM_GUID);
      for (uint32_t i = 0; i < 6u; ++i)
         CHECK(ProfileAt(p1, i) != 0 && ProfileAt(p1, i)->a == want_a[i]);
      for (int c = CODEC_MPEG2; c <= CODEC_VP8; ++c) {
         CHECK(p1.rows[c].status == ROW_NODE_UNAVAILABLE);
         CHECK(DecoderConfigCount(PROFILE_TABLE[c].guid, p1) == 0u);
      }

      char reported[256], not_reported[1024], line[1600];
      VideoCoreCapsLists(p1, reported, sizeof reported, not_reported,
                         sizeof not_reported);
      CHECK(strcmp(reported, "H.264;HEVC Main;HEVC Main10;VP9 Profile 0;"
                             "VP9 Profile 2;AV1 Main") == 0);
      CHECK(strcmp(not_reported, "MPEG-2:node-unavailable;MPEG-1:node-unavailable;"
                                 "MPEG-2 and 1:node-unavailable;"
                                 "MPEG-4 Part 2 Simple:node-unavailable;"
                                 "MPEG-4 Part 2 Advanced Simple:node-unavailable;"
                                 "VP8:node-unavailable;"
                                 "MJPEG 4:2:0:node-unavailable;"
                                 "MJPEG 4:2:2:node-unavailable;"
                                 "MJPEG 4:4:4:node-unavailable;"
                                 "JPEG 4:2:0:node-unavailable;"
                                 "JPEG 4:2:2:node-unavailable;"
                                 "JPEG 4:4:4:node-unavailable") == 0);

      /* VDPU121 的节点在（映射 1 2 3 4 0）：十二行都报出，前六行次序不变，六个
        * 旧格式按表序在后，解码组十二个 GUID（出参大小按十二项）。 */
      CHECK(ProfileCount(p4) == 12u);
      CHECK(DecodeOutSize(VID_GETDECODEGUIDS, ProfileCount(p4)) == 12u * DECODE_ELEM_GUID);
      for (uint32_t i = 0; i < 6u; ++i)
         CHECK(ProfileAt(p4, i) != 0 && ProfileAt(p4, i)->a == want_a[i]);
      for (int k = 0; k < 6; ++k)
         CHECK(ProfileAt(p4, 6u + (uint32_t)k) != 0 &&
               ProfileAt(p4, 6u + (uint32_t)k)->a == want_legacy_a[k]);
      for (int c = CODEC_MPEG2; c <= CODEC_VP8; ++c) {
         CHECK(p4.rows[c].reported && p4.rows[c].status == ROW_REPORTED);
         CHECK(DecoderConfigCount(PROFILE_TABLE[c].guid, p4) == 1u);
      }
      /* JPEG 六行在真实读数下报 node-unavailable（RKJPEGD 没有节点），不在这两组
       * 里。 */
      for (int c = CODEC_MJPEG_420; c < CODEC_COUNT; ++c) {
         CHECK(!p4.rows[c].reported && p4.rows[c].status == ROW_NODE_UNAVAILABLE);
         CHECK(DecoderConfigCount(PROFILE_TABLE[c].guid, p4) == 0u);
      }
      VideoCoreCapsLists(p4, reported, sizeof reported, not_reported,
                         sizeof not_reported);
      CHECK(strcmp(reported, "H.264;HEVC Main;HEVC Main10;VP9 Profile 0;"
                             "VP9 Profile 2;AV1 Main;MPEG-2;MPEG-1;"
                             "MPEG-2 and 1;MPEG-4 Part 2 Simple;"
                             "MPEG-4 Part 2 Advanced Simple;VP8") == 0);
      /* 十二行都报出；没报的一侧只剩 JPEG 六行（RKJPEGD 没有节点；D3D9 一侧按
       * d3d9 列过滤之后这六行也不报）。 */
      CHECK(strcmp(not_reported,
                   "MJPEG 4:2:0:node-unavailable;MJPEG 4:2:2:node-unavailable;"
                   "MJPEG 4:4:4:node-unavailable;JPEG 4:2:0:node-unavailable;"
                   "JPEG 4:2:2:node-unavailable;JPEG 4:4:4:node-unavailable") == 0);

      /* 最长的情形：十八行都节点不可用，不报的列表写满十八项
       * 也放得下，整行不截断。 */
      const VideoNodeMap none = VideoNodeMapEmpty();
      const ProfilePlan p0 = BuildProfilePlan(true, 1u, true, 1u, s1, none);
      VideoCoreCapsLists(p0, reported, sizeof reported, not_reported,
                         sizeof not_reported);
      CHECK(reported[0] == 0);
      CHECK(strlen(not_reported) + 1u < sizeof not_reported);
      CHECK(strstr(not_reported, "AV1 Main:node-unavailable;MPEG-2:node-unavailable;") != NULL);
      CHECK(strstr(not_reported, ";VP8:node-unavailable") != NULL);
      VideoCoreCapsSummary sum;
      memset(&sum, 0, sizeof sum);
      sum.h264_switch = "on";
      sum.h264_value = 1u;
      sum.hevc_switch = "on";
      sum.hevc_value = 1u;
      sum.e08_ok = false;   /* 读失败一支多两项，行最长 */
      sum.e08_nt = 0xC000000Du;
      sum.e08_status = 0xFFFFFFFFu;
      sum.node_map = "node-map VDPU381=4294967295 VDPU981=4294967295 VEPU580=4294967295 "
                     "VDPU121=4294967295 RKJPEGD=4294967295 queried=4294967295 "
                     "stop-nt=0xffffffff";
      sum.reported = reported;
      sum.not_reported = not_reported;
      const int n = VideoCoreCapsSummaryLine(sum, line, sizeof line);
      CHECK(n > 0 && (size_t)n + 1u < sizeof line);
      CHECK(strstr(line, "not-reported=[H.264:node-unavailable;") != NULL);
      CHECK(strstr(line, "JPEG 4:4:4:node-unavailable]") != NULL);
   }

   /* 25. 自适应去隔行（IEP2）的第三张表：第三个设备与 DXVA-HD 第三个处理器在
    * IEP2 可用时报出，不可用时三张表与起点逐字段相同。设备下标 2 = 自适应
    * （与 D3D9VideoCaps.h 的注释同一口径），DXVA-HD 的处理器计数 2 或 3、
    * GETVPCAPS 的项数与出参字节随之。 */
   {
      const VpCaps bob = VpCapsOf(1u, FMT_NV12);
      const VpCaps third_off = VpCapsOf(2u, FMT_NV12);
      const VpCaps third_on = VpCapsOf(2u, FMT_NV12, true);

      /* IEP2 不可用：第三个设备不在列表里，能力不报参考帧（与起点逐字段相同）。 */
      CHECK(third_off.forward_ref_samples == 0u);
      CHECK(third_off.backward_ref_samples == 0u);
      CHECK(third_off.deinterlace_technology == VP_DEINTERLACE_NONE);
      CHECK(bob.forward_ref_samples == 0u);
      CHECK(bob.backward_ref_samples == 0u);
      CHECK(bob.deinterlace_technology == VP_DEINTERLACE_BOBVERTICALSTRETCH);

      /* IEP2 可用：过去 1、将来 1、0xC0（PIXELADAPTIVE | MOTIONVECTORSTEERED），其余
       * 字段同 bob 设备。 */
      CHECK(VP_DEINTERLACE_ADAPTIVE == 0x00C0u);
      CHECK(third_on.forward_ref_samples == 1u);
      CHECK(third_on.backward_ref_samples == 1u);
      CHECK(third_on.deinterlace_technology == 0x00C0u);
      CHECK(third_on.input_pool == bob.input_pool);
      CHECK(third_on.procamp_control_caps == bob.procamp_control_caps);
      CHECK(third_on.video_processor_operations == bob.video_processor_operations);
      CHECK(third_on.noise_filter_technology == bob.noise_filter_technology);
      CHECK(third_on.detail_filter_technology == bob.detail_filter_technology);
      CHECK(third_on.output_format == bob.output_format);

      /* 36 字节出参按原值写：参考帧数与去隔行技术两项逐字核对。 */
      {
         uint32_t raw[9];

         memset(raw, 0, sizeof raw);
         VpWriteCaps(third_on, raw);
         CHECK(raw[1] == 1u && raw[2] == 1u);
         CHECK(raw[4] == 0x00C0u);
      }

      /* DXVA-HD：处理器计数与 GETVPCAPS 的项数随之；第三个处理器过去 1、将来 1、
       * ProcessorCaps 0xE（BOB | ADAPTIVE | MOTION_COMPENSATION）。 */
      CHECK(HdProcessorCount() == 2u);
      CHECK(HdProcessorCount(true) == 3u);
      CHECK(HD_PROCESSOR_COUNT_MAX == 3u);
      CHECK(HdItemCount(VID_DXVAHD_GETVPCAPS) == 2u);
      CHECK(HdItemCount(VID_DXVAHD_GETVPCAPS, true) == 3u);
      CHECK(HdOutSize(VID_DXVAHD_GETVPCAPS, 3) == 3u * HD_ELEM_VP_CAPS);
      CHECK(HdDeviceCapsOf().video_processor_count == 2u);
      CHECK(HdDeviceCapsOf(true).video_processor_count == 3u);
      CHECK(HD_PROC_DEINTERLACE_ADAPTIVE == 0x000Eu);

      const HdVpCaps c2 = HdVpCapsOf(2u, true);
      uint8_t raw3[3][36];

      memset(raw3, 0, sizeof raw3);
      CHECK(memcmp(c2.guid, VpDeviceGuidAt(2), 16) == 0);
      CHECK(c2.past_frames == 1u && c2.future_frames == 1u);
      CHECK(c2.processor_caps == 0x0000000Eu);
      CHECK(c2.itelecine_caps == 0u && c2.custom_rate_count == 0u);
      for (unsigned i = 0; i < 3u; ++i)
         HdWriteVpCaps(HdVpCapsOf(i, true), raw3[i]);
      CHECK(memcmp(raw3[2], VpDeviceGuidAt(2), 16) == 0);
      CHECK(word_at(raw3[2] + 16) == 1u);              /* PastFrames */
      CHECK(word_at(raw3[2] + 20) == 1u);              /* FutureFrames */
      CHECK(word_at(raw3[2] + 24) == 0x0000000Eu);     /* ProcessorCaps */
      CHECK(word_at(raw3[2] + 28) == 0u);              /* ITelecineCaps */
      CHECK(word_at(raw3[2] + 32) == 0u);              /* CustomRateCount */
      CHECK(HdVpCapsOf(3u, true).processor_caps == 0u);/* 越界 */
      CHECK(HdProcessorCapsOf(0u) == 0u);
      CHECK(HdProcessorCapsOf(1u) == 0x00000002u);
      CHECK(HdProcessorCapsOf(2u) == 0x0000000Eu);
      CHECK(HdProcessorCapsOf(3u) == 0u);
   }

   /* 26. D3D11 一侧的开关读数 → 种类（VideoCapsWire.h 的 SwitchKindFromRead）：
    * ParseAdapterRegistrySwitch 的七种结果逐个换算；VideoVpHw 一次读数换成种类
    * 与值再判放行（读到 0 关、读到 1 开、没有这个值开、回调缺失开）。种类 →
    * 计划的一段留在 rockchip/vcore/VideoCaps_test.cpp（W1-9 拆分）。 */
   {
      const ::d3d10umd_policy::RegSwitchRead on     = wire_switch_read(true, 0, 0, 4, 1);
      const ::d3d10umd_policy::RegSwitchRead other  = wire_switch_read(true, 0, 0, 4, 2);
      const ::d3d10umd_policy::RegSwitchRead miss   = wire_switch_read(true, 0, 2, 0, 0);
      const ::d3d10umd_policy::RegSwitchRead badtyp = wire_switch_read(true, 0, 0, 8, 0);
      const ::d3d10umd_policy::RegSwitchRead nocb   = wire_switch_read_nocb();
      /* 打开途中回 INVALIDHANDLE = 时机未到；接线读数发生在打开之后，同一个码
       * 按"键里没这个值"记（开发板证据，Adapter.cpp 同口径）——两种都按关。 */
      const ::d3d10umd_policy::RegSwitchRead notready = wire_switch_read(false, 0x88760873u, 0, 0, 0);
      const ::d3d10umd_policy::RegSwitchRead noval_after = wire_switch_read(true, 0x88760873u, 0, 0, 0);

      CHECK(d3d10umd_vidcaps::SwitchKindFromRead(on)     == d3d10umd_vidcaps::SWITCH_KIND_ON);
      CHECK(d3d10umd_vidcaps::SwitchKindFromRead(other)  == d3d10umd_vidcaps::SWITCH_KIND_OFF_VALUE);
      CHECK(d3d10umd_vidcaps::SwitchKindFromRead(miss)   == d3d10umd_vidcaps::SWITCH_KIND_MISSING);
      CHECK(d3d10umd_vidcaps::SwitchKindFromRead(badtyp) == d3d10umd_vidcaps::SWITCH_KIND_WRONG_TYPE);
      CHECK(d3d10umd_vidcaps::SwitchKindFromRead(nocb)   == d3d10umd_vidcaps::SWITCH_KIND_NO_CALLBACK);
      CHECK(d3d10umd_vidcaps::SwitchKindFromRead(notready) == d3d10umd_vidcaps::SWITCH_KIND_NOT_READY); /* 时机未到 */
      CHECK(d3d10umd_vidcaps::SwitchKindFromRead(noval_after) == d3d10umd_vidcaps::SWITCH_KIND_MISSING);

      /* VideoVpHw 端到端：一次读数的结果换成 kind 与值再判（读到 0 关、读到 1 开、
       * 没有这个值开）。 */
      CHECK(d3d10umd_vidcaps::VpHwAllowed(d3d10umd_vidcaps::SwitchKindFromRead(
               wire_switch_read(true, 0, 0, 4, 0)), 0u) ==
            false); /* 读到 0：关 */
      CHECK(d3d10umd_vidcaps::VpHwAllowed(d3d10umd_vidcaps::SwitchKindFromRead(
               wire_switch_read(true, 0, 0, 4, 1)), 1u) ==
            true);  /* 读到 1：开 */
      CHECK(d3d10umd_vidcaps::VpHwAllowed(d3d10umd_vidcaps::SwitchKindFromRead(
               wire_switch_read(true, 0, 2, 0, 0)), 0u) ==
            true);  /* 键里没这个值：开 */
      CHECK(d3d10umd_vidcaps::VpHwAllowed(d3d10umd_vidcaps::SwitchKindFromRead(
               wire_switch_read_nocb()), 0u) == true);
   }

   if (g_failures) {
      fprintf(stderr, "d3d9 video caps: %d check(s) failed\n", g_failures);
      return 1;
   }
   printf("d3d9 video caps: all checks passed\n");
   return 0;
}
