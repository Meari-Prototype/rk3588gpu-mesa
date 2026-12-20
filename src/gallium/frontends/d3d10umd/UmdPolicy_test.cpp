/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UmdPolicy_test.cpp --
 *    UmdPolicy.h 纯逻辑的 PC 单测——拒绝名单的解析与判定（缺省放行、
 *    `*` / 进程名 / 总开关拦）、开关文件属性、日志采样与
 *    大小上限。带系统调用的读文件 / 查环境变量 / 写日志文件在 X3Smoke.cpp、
 *    Debug.cpp，留给上板。呈现路线（第 13 节）、映射失败的上报（第 14 节）。
 *    flip 模型 / 合成交换链的路线与 GDI 读回交不出去时的交代（第 15 节）。
 *    可扫描主表面的判定（第 16 节）。
 *    黑名单制的判定（第 2～10 节）——缺省放行；拒绝名单两处来源
 *    （环境变量先判）与来源的先后 env → file → legacy-env → legacy-file；旧允许
 *    名单的拒绝条目（`!name`、`!*`）照拦、放行条目被忽略（第 9d 节）；`*` 能拒掉
 *    dwm（恢复用的停用开关，第 5、9c 节）。不再有内置名单与 WSI 标记，
 *    对应用例按缺省放行（第 9～9c 节）。
 *    拷贝的子资源拆分与区域几何（子资源号拆级与层、源盒裁剪、目标偏移、2D 数组
 *    与多级），并原样传入开发板实际建过的资源（第 17 节）。
 *    D3D11.1 接口上报——开关三处的判定（各自打开、都不开、环境变量
 *    取值非 1）、GetSupportedVersions 的版本表（开关关 = 起点 6 项逐项相同、
 *    开 = 7 项只含 D3D11.1，11.0 的两个接口不报）、能力应答
 *    （D3D10_2DDICAPS_TYPE 的每个枚举值都传入一遍，未知类型照现有做法不答）（第 18 节）。
 *    11.x 常量缓冲的窗口——偏移 0、非 0、越界（含撑爆 32 位的乘
 *    法），个数 0、上限与钳到剩余长度，两样都不给（10.x 语义）、只给一样、
 *    没绑缓冲，并原样传入探针 d3d111_vs_cb1 实际绑的 first=16/num=16 与非 16
 *    常数倍的值（运行时在 API 层把后者整个丢掉，驱动侧的算法不依赖这条）
 *    （第 19 节）。
 *    DXGI 基础函数表的版本——DxgiTableFor 对 1.0～1.5 六档判法的
 *    代表点（10.1 / 11.0 / 11.1 接口、开发板 dwm 的产品版本 0x177a、退化
 *    Version、WDDM 1.3 / 2.0 / 2.1 / 2.2 / 2.6 与更高 major）与六张表的项数
 *    （第 20 节）。与真实 WDK 宏同判在 DxgiFns.cpp 用 static_assert 逐点核，
 *    这里测纯函数本身——单测不要 WDK 头。
 *    让出与收回未接时的应答——DxgiOfferReclaimReplyFor /
 *    DxgiReclaimDiscardedFor 的回执（S_OK、E_INVALIDARG）与 pDiscarded 逐个
 *    FALSE（第 20 节同）。
 *    11.1 光栅状态的强制采样数——0、1、4、8、16 与规范不允许的值（含 2），
 *    绑哪一份光栅变体与无附件帧缓冲的采样数，并原样传入开发板 dwm 送的 1（第 21 节）。
 *    BitBlt 模型交换链的 GPU 交帧——六项条件的选路与第一个不满足的
 *    原因、关闭开关三处的次序、拷贝程序未建好、Flip / 共享面不读开关，并原样传入
 *    开发板应用 BitBlt 窗口的 0x8/0xa0 与 dwm 的 Flip / 共享面（第 22 节）。
 *    GDI 读回接 R10G10B10A2——10 位缩 8 位的边界值（全 0、全 1、
 *    各通道单独最大、A 的四档、四舍五入），与 FormatTranslate 未映射格式的
 *    日志文本（传入名字表里没有的格式 200）（第 23 节）。
 *    GPU 交帧接 R10G10B10A2——格式族判定（接的五种与不接的六种，
 *    含开发板 Godot 兼容模式的原值）、选路三情况（变体就绪 / 没就绪 / 关闭开关）、
 *    转换参照函数对边界值与 R 通道 0～1023 全扫（BGRA 序与 Rgb10A2ToBgrx 逐值
 *    相同，RGBA 序只有第 0、2 字节对调）（第 24 节）。
 *    prepare_draw 换批时的三态复位——被跳过的绘制留下空批次时
 *    清掉旧值，已有绘制或计算任务时不动（第 25 节）。
 *    直接翻转的用户态询问 CheckDirectFlipSupportFor：按 rosumd 的条件（同尺寸、
 *    格式、修饰符、行距）与本驱动加的条件（分配、2D、单级单层单采样、能扫描、
 *    IMMEDIATE）逐项传入，底稿是开发板实测的 1920x1080 B8G8R8A8 交换链缓冲（第 24 节）。
 *    共享与主表面分配的分类 SharedAllocPlanFor：私有标志、Primary 位、源号换算
 *    与 NO_SCANOUT 的取值表，传入开发板实测的应用翻页交换链缓冲、dwm 的交换链
 *    缓冲与主表面、两种不能扫描的必需格式与 SDK 头的未定取值；
 *    DisplayableFormatOk 的报位判据（第 16 节）。
 *    CPU 映射不了的分配私有标志判法 AllocPrivCpuInvisible；DXGI Blt、拷贝式轮换
 *    与 hDst 呈现共用的拷法 SubresourceCopyRouteFor 与矩形 CopyClipRect（第 26 节）。
 *    共享路线的形状判定 SharedAllocShapeOk——
 *    三组组合逐项传入（保证可共享的 1 mip、1 层；ERS=1 的多 mip、多层
 *    与组合；不能共享的多重采样），gallium target 全表扫一遍，mip / 层数的
 *    上限与 0，并原样传入开发板 dwm 的共享面 1920x1080（1 mip、1 层，必须仍走
 *    共享路线）（第 27 节）。
 *    半虚拟化适配器的识别——查询成功 × Paravirtualized 0/1 四种
 *    组合、取不到时按宿主处理，与那一行日志的文本（宿主、来宾、三种失败原因、
 *    没给原因）（第 29 节）。
 *    开关的第四处来源（适配器键的 REG_DWORD）——读到的三种结果、
 *    值不存在、长度不对、类型不对、回调失败、回调缺失、请求换了一种键或一种查询
 *    类型、表格外的返回状态，两个查询类型枚举与返回状态枚举的每个取值都传入一遍
 *    （第 30 节）。
 *    逐个适配器按 'QKGR' 应答头认本 GPU——来宾里 Hyper-V 的
 *    显示适配器（type 0x10a）与本 GPU 两个适配器、只有一个、私有查询失败、
 *    类型查询失败、间接显示设备，以及 0x88760873（D3DDDIERR_INVALIDHANDLE）
 *    在打开中与打开后两种时机（第 29、30 节）。
 *    共享纹理的打开方目标还原 SharedOpenShapeOf——四组合
 *    （1 层 / 4 层 × 1 mip / 7 mip）逐个传入，逐项核目标、层数、mip 级数，并与
 *    创建方的口径对照；单 mip、单层的三个值照旧（第 31 节）。
 *    只取渲染侧——来宾三条适配器的开发板原值（0x10a 显示侧、
 *    0x181 渲染侧、0x105 不是本驱动）与宿主两条（0x10b 本驱动、0x105 不是），
 *    以及每适配器一行的 render/display 两位（第 29 节）。
 *    D3D9 打开适配器时从 UMDRIVERPRIVATE 的应答取适配器 LUID 的解析
 *    ParsePvQaiLuid：开发板实测的硬件事实、三种载荷长度、LUID 位、短缓冲、
 *    回调失败与非本驱动的应答（第 29b 节）。
 *    D11 工作流加：共享请求的不可共享组合判定 SharedRejectFor（第 28 节）；
 *    功能等级测试开关 Fl11SwitchIsOn——开关取值不设、1、0、true、" 1"、11，
 *    与回退开关、D3D11.1 接口开关的组合；3DPIPELINESUPPORT 的值（最高档
 *    10_1 / 11_0 / 11_1 / 12_x 与表外值；最高档为 10_1 时报 10_0 与 10_1
 *    两位（0x3），11_0 再加一位，11_1 及以上报四位）；3D 管线等级的
 *    取出 Extract3DPipelineLevel 与日志名——D3D11DDI_3DPIPELINELEVEL 每个值
 *    （0～8）的 Flags 原样输入，核存值与日志文本；11_x 判定 Is11PipelineLevel
 *    对 0～8 与表外值逐值（第 32 节）。
 *    D11-OPT 工作流加：接口档开关 RK_UMD_DDI——六个字面量（111、13、20、
 *    21、22、26）与不认识的取值，DdiLimitFromEnv 的判定与日志名，缺省 26 与
 *    三处关闭开关（环境变量 111、两处 rk_umd_ddi111.txt）的优先次序
 *    （EvaluateDdiLimit），接口档上限每档的条数与次序（111 时与起点 7 项逐项
 *    相同），与回退开关、D3D11.1 接口开关的组合（第 33 节）；WDDM 2.1 / 2.2
 *    的四类能力（154～157）与
 *    DataSize 比结构小的情形、以及 128～158 与 200 逐个输入时两个应答函数的
 *    范围（第 18 节）；运行时着色器缓存——类型 155 的运行时询问判据、接口档到
 *    版本的换算、应答的 DataSize 边界（含电脑实测的 4），以及会话切换的引用
 *    计数：空指针、重复设置、换掉与销毁（第 36 节）。
 *    缺省改档另加：两个关闭开关 FlLevelCapFor——退到 10_1 与退到 11_0
 *    各三处单独与组合的次序、来源，环境变量取值不设、0、1、空串、带空格、
 *    其它数字、true，以及上限接到 3DPIPELINESUPPORT 的值（第 37 节）。
 *    平铺池与平铺资源的判定加：平铺池与平铺资源的参数限制——TILED / TILE_POOL
 *    位、允许与禁止的杂项位和绑定位逐位、采样数、初始数据、判定次序，池大小
 *    的 64 KiB 对齐，以及开发板 dwm 的 MiscFlags=0x0 / BindFlags=0xa8 原值；管线
 *    等级门槛与多重采样查询的 Flags 分类（第 42 节）。
 *    平铺资源的上报加：类型 136 的 Tier 1 应答（平铺档 / 软件屏 / FL 11_0
 *    以下）、DataSize 比结构小的边界、128～158 与 200 逐个输入，以及
 *    FORMAT_SUPPORT_TILED 的格式判据——每种位宽与采样数、8 位 4 采样、128 位
 *    4 采样、BC 4 采样、96 位、含模板、视频、R1、一维与三维，真实输入用开发板
 *    GPU 号 0xa8670005 与纹理特性 0xc1ffff9e（第 43 节）。
 *    呈现入参 pDXGIContext 的形态：DXGI 表版本与取值到"D3DKMT_PRESENT 地址 / 不透明
 *    值 / 空"，原样传入开发板 1.2 表的地址与 1.5 表的序号 1、2、3；窗口不明时 LogonUI 与
 *    dwm 的共享面帧交 pfnPresentCb（SHARED_CB）、BitBlt 模型帧的选路；表版本、呈现
 *    标志、有无目的、空值与回退开关逐个输入，旧档的地址照旧落 GDI 读回（第 44 节）。
 *    pfnPresent1 的入参核对 CheckPresent1Args：开发板 dwm 的 1 个面与 LogonUI 的
 *    2 个面原样输入，另加面数 0、数组为空、某面句柄为空、脏矩形个数 1 与 4 带
 *    数组、个数 3 不带数组，以及核对次序与拒绝原因的名字（第 45 节）。
 *    pfnPresent1 的面怎样交 SubmitPresent1Surfaces：替身运行时照开发板实测，同一次
 *    调用里第二次交帧回调返回 E_INVALIDARG；LogonUI 的 2 个、3 个面与 dwm 的 1 个面
 *    只交第 0 个，其余只记录、结果取第 0 个面的；第 0 个面失败（E_INVALIDARG、
 *    设备移除、DXGI_DDI_ERR_UNSUPPORTED）与非零成功码原样返回；面数 0、8、100000
 *    与不给记录函数（第 46 节）。
 *    深度模板状态的变体 DsaVariantFor：是否绑 DSV、格式有无模板分量与只读标志
 *    0～3 的全部组合，另传入两位以外的位（第 47 节）。
 *    可显示的 NV12、YUY2 视频表面：格式可扫描表 VideoFormatScanoutOk、分配分类
 *    VideoAllocPlanFor 的四种视频格式 × 共享与不共享 × 三种描述形态逐格（分类、
 *    私有标志、Primary、源号换算、NO_SCANOUT），与 DisplayableFormatOk 对视频
 *    格式的报位（第 48 节）。
 *    YUY2 与 NV12 的视频格式能力位与 DXGI_FORMAT 名称表：功能等级 10.1 及以上
 *    设备对 YUY2（107）、NV12（103）、P010（104）、AYUV（100）在开发板实测参数
 *    下的格式能力值，以及 DxgiFormatName 对全部视频格式枚举与表外数值的返回字符串
 *    （第 49 节）。
 *    类型 128 的线程能力随线程开关：开 0x5（自由线程与命令列表构建版本 2）、
 *    关 0，单线程提示不改能力字，DataSize 放不下时不写（第 50 节）。
 *    呈现时长查询的转发：内核的三种应答（支持、目标不支持、Escape 失败）与信封
 *    被拒各一格，D3D11 与 D3D9 两个入口共用同一段判定；请求按开发板实测的源号 0
 *    与三个时长原样输入，原因码 0～5 的名字与表外取值（第 51 节）。
 *    多采样的 BitBlt 模型后备缓冲的选路：采样数 2、4、8、16 且没有 KMT 分配句柄时
 *    选 resolve_present_cb，0 与 1 照旧走 gpu_copy_present_cb；开发板实测的
 *    samples=4、MiscFlags=0x8、BindFlags=0xa0、184x161、
 *    DXGI_FORMAT_R8G8B8A8_UNORM_SRGB、1.6.1 表的不透明上下文原样输入，格式、
 *    关闭开关与拷贝程序三项照判，源的修饰符不查（第 53 节）。
 *    关键行的落盘口径：缺省每 1000 ms 最多落盘一次、逐行落盘的开关与估算值；
 *    成串的行按 D3D11 运行时建设备时 85 个格式的格式问答（425 行）传入（第 55 节）。
 *    dwm 桌面复制交换链的帧（MiscFlags=0x0、BindFlags=0xa8、不透明上下文）：AFBC 与
 *    FP16 两种源改走中转，不再落 GDI 读回回错；中转的落点格式与 DXGI 号、原因名
 *    （第 56 节，开发板实测）。
 *
 *    构建：src/panfrost/lib/kmod/meson.build（仅 x64 host，同 SharedSync_test.cpp
 *    与 RotateIdentity_test.cpp，原因见那里的注释）。
 * 文档：D3D
 */

#include "UmdPolicy.h"

/* 第 25 节的模拟批次：宏与生产代码共用，字段名与 panfrost_batch 相同；
 * 三态值按 util/u_tristate.h 的 U_TRISTATE_UNSET/NO/YES = 0/1/2 写。 */
#define U_TRISTATE_UNSET 0
#define U_TRISTATE_NO 1
#define U_TRISTATE_YES 2
#include "../../drivers/panfrost/PanDrawState.h"
#include "../../../rockchip/vcore/VideoFormat.h"
/* 第 49 节：视频格式能力位或上的多平面叠加位（OverlayFormatSupportBit） */
#include "MpoPresent.h"

#include <stdio.h>
#include <string.h>

/* 类型 128（D3D11DDICAPS_THREADING）的线程开关：驱动在取能力时用
 * d3d10umd_threading_enabled（Device.cpp）读环境变量与两处关闭文件；单测不做系统
 * 调用，用这里的值代替。缺省开，与驱动的缺省一致（ThreadPolicy.h 第二节）。
 * 第 50 节把它拨到关再拨回。 */
static bool g_threading_switch_on = true;

bool
d3d10umd_threading_enabled(const char *where)
{
   (void)where;
   return g_threading_switch_on;
}

using namespace d3d10umd_policy;

/* GPU 交帧 10 位转换变体的参照函数（第 24 节）。拷贝程序的转换变体
 * （pan_present_kit_nir.h 的 PRESENT_KIT_VARIANT_CONV10）把一个 R10G10B10A2 像素缩成
 * 8 位、按参数块偏移 48 的目的字节序写出；这里把着色器的式子写成纯函数作参照：
 * 缩位用 Rgb10A2ChannelTo8 同一条 round(v × 255 ÷ 1023)，A2 乘 85；order=BGRA 时
 * 结果应与 CPU 读回的 Rgb10A2ToBgrx 逐值相同。字节序取值与 pan_present_kit_nir.h 的
 * PRESENT_KIT_DST_ORDER_* 同值（那个头要 NIR，单测不包含它）。 */
static const unsigned PRESENT_ORDER_BGRA = 0u;
static const unsigned PRESENT_ORDER_RGBA = 1u;

static unsigned
PresentConv10To8(unsigned pixel, unsigned order)
{
   const unsigned r = Rgb10A2ChannelTo8(pixel & 0x3ffu);
   const unsigned g = Rgb10A2ChannelTo8((pixel >> 10) & 0x3ffu);
   const unsigned b = Rgb10A2ChannelTo8((pixel >> 20) & 0x3ffu);
   const unsigned a = ((pixel >> 30) & 0x3u) * 85u;

   if (order == PRESENT_ORDER_BGRA)
      return b | (g << 8) | (r << 16) | (a << 24);
   return r | (g << 8) | (b << 16) | (a << 24);
}

static int g_failures;
static unsigned g_checks;

#define CHECK(cond) \
   do { \
      ++g_checks; \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* 拒绝判定的速记：base 进程名，env / file 是拒绝名单两处（RK_UMD_DENY /
 * rk_umd_deny.txt），legacy_env / legacy_file 是旧允许名单两处（RK_UMD_ALLOW /
 * rk_umd_allow.txt），kill 是总开关。 */
static DenyResult
eval(const char *base, const char *env, const char *file,
     const char *legacy_env = NULL, const char *legacy_file = NULL,
     bool kill = false)
{
   return EvaluateDeny(base, env, file, legacy_env, legacy_file, kill);
}

static unsigned
items_of(const char *text)
{
   ListScan s = { false, false, false, false, 0, 0 };
   ScanList("x.exe", text, &s);
   return s.items;
}

/* 不带 '!' 的条目数（旧允许名单里被忽略的放行条目，X3Smoke 的说明行用） */
static unsigned
allow_items_of(const char *text)
{
   ListScan s = { false, false, false, false, 0, 0 };
   ScanList("x.exe", text, &s);
   return s.allow_items;
}

/* 呈现路线单测的一组输入：选路的静态输入（PresentRouteInputs）与 probe 按需查询的
 * 各项写在一起，Decide 把它拆成两份交 DecidePresentRoute。 */
struct RouteCase {
   bool hw;
   bool has_dst;
   bool flip;
   bool flipmodel_src;
   bool nocomp_switch;
   bool blt_model_src;
   bool has_window;
   bool window_unknown;
   bool shared_src;
   bool client_size_match;
   bool format_ok;
   bool format_stageable;   /* 格式不在三族、但中转能换算（PresentStageFormatFor 非 0） */
   bool src_afbc;
   bool kit_ready;
   bool gpu_switch_on;
   unsigned src_samples;   /* 源后备缓冲的采样数（0 与 1 都按单采样） */
   bool src_has_allocation;   /* 源有 KMT 分配句柄 */
};

/* probe 的各项被查询时置的位：核对"前面的条件已定出路线时不再查询后面的" */
enum {
   ASK_NOCOMP = 1u << 0,
   ASK_WINDOW = 1u << 1,
   ASK_SIZE = 1u << 2,
   ASK_FORMAT = 1u << 3,
   ASK_AFBC = 1u << 4,
   ASK_SWITCH = 1u << 5,
   ASK_KIT = 1u << 6,
   ASK_STAGE = 1u << 7,
};

class CaseProbe : public PresentRouteProbe {
public:
   explicit CaseProbe(const RouteCase &c_) : c(c_), asked(0) {}
   bool NocompSwitchOn() override { asked |= ASK_NOCOMP; return c.nocomp_switch; }
   bool HasWindow() override { asked |= ASK_WINDOW; return c.has_window; }
   bool ClientSizeMatch() override { asked |= ASK_SIZE; return c.client_size_match; }
   bool FormatOk() override { asked |= ASK_FORMAT; return c.format_ok; }
   bool FormatStageable() override { asked |= ASK_STAGE; return c.format_stageable; }
   bool SourceLinear() override { asked |= ASK_AFBC; return PresentBltGpuSourceOk(c.src_afbc); }
   bool GpuSwitchOn() override { asked |= ASK_SWITCH; return c.gpu_switch_on; }
   bool KitReady() override { asked |= ASK_KIT; return c.kit_ready; }

   const RouteCase &c;
   unsigned asked;
};

static PresentRouteDecision
Decide(const RouteCase &c, unsigned *asked = NULL)
{
   PresentRouteInputs in = {};
   in.hw = c.hw;
   in.has_dst = c.has_dst;
   in.flip = c.flip;
   in.flipmodel_src = c.flipmodel_src;
   in.blt_model_src = c.blt_model_src;
   in.window_unknown = c.window_unknown;
   in.shared_src = c.shared_src;
   in.src_samples = c.src_samples;
   in.src_has_allocation = c.src_has_allocation;
   CaseProbe probe(c);
   const PresentRouteDecision d = DecidePresentRoute(in, probe);
   if (asked)
      *asked = probe.asked;
   return d;
}

static GdiMissAction
GdiMiss(bool no_window, bool src_shared, bool nocomp_switch, unsigned *asked = NULL)
{
   RouteCase c = {};
   c.nocomp_switch = nocomp_switch;
   CaseProbe probe(c);
   const GdiMissAction a = DecideGdiMiss(no_window, src_shared, probe);
   if (asked)
      *asked = probe.asked;
   return a;
}

/* 呈现路线单测的底稿——硬件档、非 BitBlt 模型、关闭开关缺省开。各节只改自己
 * 关心的字段。 */
static RouteCase
BaseInputs()
{
   RouteCase in = {};
   in.hw = true;
   in.gpu_switch_on = true;
   return in;
}

/* 七项全满足的 BitBlt 模型帧（第 22 节的底稿）。 */
static RouteCase
GpuInputs()
{
   RouteCase in = BaseInputs();
   in.blt_model_src = true;
   in.has_window = true;
   in.client_size_match = true;
   in.format_ok = true;
   in.kit_ready = true;
   /* 单采样的窗口后备缓冲走共享与呈现路线，有 KMT 分配句柄 */
   in.src_samples = 1;
   in.src_has_allocation = true;
   return in;
}

/* 直接翻转询问单测的底稿：开发板实测的应用可显示缓冲（翻页模型交换链）——
 * B8G8R8A8_UNORM 1920x1080、单级单层单采样、行距 7680、线性。dwm 的交换链
 * 缓冲取同样的描述（开发板实测：BGRA8 1920x1080、行距 7680）。各用例只改
 * 自己关心的字段。 */
static DirectFlipResource
BaseFlipApp()
{
   DirectFlipResource r;
   memset(&r, 0, sizeof r);
   r.present = true;
   r.has_allocation = true;
   r.format = DXGI_FMT_B8G8R8A8_UNORM;
   r.width = 1920;
   r.height = 1080;
   r.pitch = 7680;
   r.mip_levels = 1;
   r.array_size = 1;
   r.samples = 1;
   r.target = DFLIP_TARGET_2D;
   r.modifier = 0;
   return r;
}

/* 第 36 节的会话回调计数：会话切换是纯逻辑，只通过回调改状态；这里数
 * AddRef / Release 的次数与最后一次的会话句柄。 */
struct SessionCallbackCount {
   unsigned addrefs;
   unsigned releases;
   void *last_addref;
   void *last_release;
};

static void
CountAddRef(void *context, void *rt_session)
{
   SessionCallbackCount *c = (SessionCallbackCount *)context;
   ++c->addrefs;
   c->last_addref = rt_session;
}

static void
CountRelease(void *context, void *rt_session)
{
   SessionCallbackCount *c = (SessionCallbackCount *)context;
   ++c->releases;
   c->last_release = rt_session;
}

/* 第 45 节的面数组：形状同 DXGI_DDI_ARG_PRESENTSURFACE（句柄是指针宽的整数，
 * 后跟子资源号）[SDK: um/dxgiddi.h]。 */
struct TestPresentSurface {
   uintptr_t hSurface;
   unsigned SubResourceIndex;
};

static bool
TestSurfaceIsNull(const void *surfaces, unsigned index)
{
   return ((const TestPresentSurface *)surfaces)[index].hSurface == 0;
}

/* 数出核对函数读了几个面：面数为 0 与数组为空时一个都不能读。 */
static unsigned g_surface_reads;

static bool
CountingSurfaceIsNull(const void *surfaces, unsigned index)
{
   ++g_surface_reads;
   return TestSurfaceIsNull(surfaces, index);
}

/* 第 46 节的替身运行时：记下交了哪几个面、记录了哪几个不交的面；第一次交帧
 * 回调返回 first_hr，之后每次返回 later_hr（开发板实测：同一次 pfnPresent1 里
 * 第一次回调 0x00000000，第二次 0x80070057）。 */
struct FakePresent1Runtime {
   uint32_t first_hr;
   uint32_t later_hr;
   unsigned submits;
   unsigned submitted[8];
   unsigned skips;
   unsigned skipped[8];
};

static uint32_t
FakePresent1Submit(void *context, unsigned index)
{
   FakePresent1Runtime *rt = (FakePresent1Runtime *)context;
   if (rt->submits < 8u)
      rt->submitted[rt->submits] = index;
   return rt->submits++ == 0 ? rt->first_hr : rt->later_hr;
}

static void
FakePresent1Skip(void *context, unsigned index)
{
   FakePresent1Runtime *rt = (FakePresent1Runtime *)context;
   if (rt->skips < 8u)
      rt->skipped[rt->skips] = index;
   rt->skips++;
}

static FakePresent1Runtime
BoardPresent1Runtime(void)
{
   FakePresent1Runtime rt;
   memset(&rt, 0, sizeof rt);
   rt.first_hr = 0x00000000u;
   rt.later_hr = 0x80070057u;
   return rt;
}


static void
test_deny_eval_core(void)
{
   /* 1. 开关文件属性（存在且不是目录 = 开） */
   CHECK(!SwitchAttrsEnabled(0xFFFFFFFFul));
   CHECK(!SwitchAttrsEnabled(0x10ul));
   CHECK(!SwitchAttrsEnabled(0x10ul | 0x20ul));
   CHECK(SwitchAttrsEnabled(0x80ul));
   CHECK(SwitchAttrsEnabled(0x20ul));
   CHECK(SwitchAttrsEnabled(0x01ul | 0x20ul));

   /* 2. 缺省放行：没有任何名单时一切进程放行；旧包的四项允许名单
    *    （开发板 rk_umd_allow.txt 原文）只剩被忽略的放行条目，不再放行或拦任何进程。 */
   {
      const char *pkg = "dwm.exe\r\nWUDFHost.exe\r\nmsedge.exe\r\nchrome.exe\r\n";
      DenyResult r = eval("dwm.exe", NULL, NULL, NULL, pkg);
      CHECK(r.accept && r.reason == DENY_OK_DEFAULT && r.source == DENY_SRC_NONE);
      CHECK(eval("WUDFHost.exe", NULL, NULL, NULL, pkg).accept);
      CHECK(eval("msedge.exe", NULL, NULL, NULL, pkg).accept);
      CHECK(eval("explorer.exe", NULL, NULL, NULL, pkg).accept);   /* 不在名单里也放行 */
      CHECK(eval("anything.exe", NULL, NULL).accept);              /* 没有任何名单：放行 */
      CHECK(eval("anything.exe", NULL, "", "", "").accept);
   }

   /* 3. 分隔与空白：';'、LF、CRLF、前后空格 / 制表符；带路径只比 basename */
   {
      const char *deny = "a.exe;b.exe";
      CHECK(!eval("a.exe", deny, NULL).accept);
      CHECK(!eval("b.exe", deny, NULL).accept);
      CHECK(eval("c.exe", deny, NULL).accept);                     /* 名单外的进程放行 */
      CHECK(!eval("b.exe", "  a.exe ;\t b.exe\t;", NULL).accept);
      CHECK(!eval("b.exe", NULL, "a.exe\nb.exe").accept);
      CHECK(!eval("b.exe", NULL, "a.exe\r\nb.exe\r\n").accept);
      CHECK(!eval("explorer.exe", NULL, "C:\\Windows\\explorer.exe").accept);
      CHECK(!eval("explorer.exe", NULL, "C:/Windows/explorer.exe").accept);
      CHECK(eval("explorer.exe", NULL, "C:\\Windows\\").accept);   /* 以分隔符结尾：没名字 */
      CHECK(eval("a.exe", NULL, ";;;").accept);
   }

   /* 4. 注释：条目开头的 '#' 整行作废（含后面的 ';'）；条目中间的 '#' 不是注释 */
   {
      const char *deny = "# comment only\n#b.exe\n  # indented b.exe\nreal.exe\n";
      CHECK(eval("b.exe", NULL, deny).accept);                     /* 注释里的名字不拦 */
      CHECK(!eval("real.exe", NULL, deny).accept);
      CHECK(eval("hidden.exe", NULL, "a.exe;# hidden.exe;more.exe").accept);   /* ';' 后的 '#' 吞到行尾 */
      CHECK(eval("more.exe", NULL, "a.exe;# hidden.exe;more.exe").accept);
      CHECK(!eval("more.exe", NULL, "# c\na.exe;# x\nmore.exe").accept);       /* 下一行不受影响 */
      CHECK(eval("a.exe", NULL, "a.exe # trailing").accept);       /* 条目里有 '#'：整串当名字，对不上（不拦） */
      CHECK(eval("*", NULL, "# *").accept);
      CHECK(eval("anything.exe", NULL, "# *\n").accept);           /* 注释里的 `*` 不生效 */
   }

   /* 5. 通配 `*`：拒绝所有进程，包括 dwm（恢复用的停用开关）；路径里的 `*` 不是
    *    通配；`!*` 是同一意思的旧写法 */
   {
      DenyResult r = eval("chrome.exe", NULL, "*\n");
      CHECK(!r.accept && r.reason == DENY_ALL && r.source == DENY_SRC_FILE);
      CHECK(eval("anything.exe", "*", NULL).reason == DENY_ALL);
      CHECK(strcmp(DenySourceName(eval("anything.exe", "*", NULL).source), "env") == 0);
      CHECK(eval("anything.exe", " * ", NULL).reason == DENY_ALL);
      CHECK(!eval("dwm.exe", NULL, "*").accept);                   /* dwm 也拒 */
      CHECK(eval("dwm.exe", NULL, "!*").reason == DENY_ALL);       /* `!*` 旧写法同效 */
      CHECK(eval("chrome.exe", NULL, "dir\\*").accept);
      CHECK(eval("chrome.exe", NULL, "*.exe").accept);
      /* `*` 排在进程名之前：两个都在时 reason 记 DENY_ALL */
      CHECK(eval("chrome.exe", NULL, "*\nchrome.exe\n").reason == DENY_ALL);
   }

   /* 6. 进程名条目：不带 '!' 与带 '!' 同效（旧写法沿用）；只拦点名的进程；
    *    不区分大小写、整名比较；环境变量先于文件（source 记 env） */
   {
      const char *deny = "explorer.exe\n! SearchHost.exe\n";
      DenyResult r = eval("explorer.exe", NULL, deny);
      CHECK(!r.accept && r.reason == DENY_BY_NAME && r.source == DENY_SRC_FILE);
      CHECK(!eval("EXPLORER.EXE", NULL, deny).accept);             /* 不区分大小写 */
      CHECK(!eval("SearchHost.exe", NULL, deny).accept);           /* '!' 后允许空白 */
      CHECK(eval("chrome.exe", NULL, deny).accept);                /* 其余进程正常放行 */
      CHECK(eval("msedge.exe", NULL, deny).accept);
      /* 写在两处：拒绝结果相同，来源记环境变量 */
      CHECK(!eval("chrome.exe", "!chrome.exe", "chrome.exe").accept);
      CHECK(eval("chrome.exe", "!chrome.exe", "chrome.exe").source == DENY_SRC_ENV);
      CHECK(!eval("chrome.exe", NULL, "!chrome.exe").accept);
      CHECK(eval("chrome.exe", NULL, "!chrome.exe").source == DENY_SRC_FILE);
      /* 顺序无关 */
      CHECK(!eval("chrome.exe", NULL, "!chrome.exe\nchrome.exe").accept);
      CHECK(!eval("C", NULL, "!\\C").accept);                      /* 带路径的拒绝条目只比 basename */
      CHECK(!eval("explorer.exe", NULL, "!C:\\Windows\\explorer.exe").accept);
      CHECK(eval("a.exe", NULL, "!").accept);                      /* 光杆 '!'：无效条目，不拦 */
      CHECK(eval("a.exe", NULL, "!\nb.exe").accept);               /* 跳过光杆 '!' 后下一行正常解析 */
      CHECK(!eval("b.exe", NULL, "!\nb.exe").accept);
      /* 整名比较，不是前缀 */
      CHECK(eval("wudfhost.exe.bak", NULL, "wudfhost.exe").accept);
      CHECK(eval("dwmhost.exe", NULL, "dwm.exe").accept);
   }

   /* 7. 拒绝来源的先后：同一步多处命中时 source 记先到的那处；
    *    env → file → legacy-env → legacy-file；`*` 一步整体先于进程名一步 */
   {
      CHECK(strcmp(DenySourceName(DENY_SRC_ENV), "env") == 0);
      CHECK(strcmp(DenySourceName(DENY_SRC_FILE), "file") == 0);
      CHECK(strcmp(DenySourceName(DENY_SRC_LEGACY_ENV), "legacy-env") == 0);
      CHECK(strcmp(DenySourceName(DENY_SRC_LEGACY_FILE), "legacy-file") == 0);
      CHECK(strcmp(DenySourceName(DENY_SRC_SWITCH), "switch") == 0);
      CHECK(eval("x.exe", "x.exe", "!x.exe", "!x.exe", "!x.exe").source == DENY_SRC_ENV);
      CHECK(eval("x.exe", NULL, "x.exe", "!x.exe", "!x.exe").source == DENY_SRC_FILE);
      CHECK(eval("x.exe", NULL, NULL, "!x.exe", "!x.exe").source == DENY_SRC_LEGACY_ENV);
      CHECK(eval("x.exe", NULL, NULL, NULL, "!x.exe").source == DENY_SRC_LEGACY_FILE);
      CHECK(eval("x.exe", "*", NULL, "!*", NULL).reason == DENY_ALL);
      CHECK(eval("x.exe", "*", NULL, "!*", NULL).source == DENY_SRC_ENV);
      CHECK(eval("x.exe", NULL, NULL, "!*", NULL).reason == DENY_ALL);
      CHECK(eval("x.exe", NULL, NULL, "!*", NULL).source == DENY_SRC_LEGACY_ENV);
      CHECK(eval("x.exe", NULL, NULL, NULL, "!*").source == DENY_SRC_LEGACY_FILE);
      /* `*` 整步在进程名之前：进程名来自更前的来源也轮不到 */
      CHECK(eval("x.exe", "x.exe", NULL, NULL, "!*").reason == DENY_ALL);
      CHECK(eval("x.exe", "x.exe", NULL, NULL, "!*").source == DENY_SRC_LEGACY_FILE);
   }
}

static void
test_deny_default_and_kill_switch(void)
{
   /* 8. 总开关（环境变量 / 开关文件的结果）：拒绝所有，压过一切；关掉即按名单判 */
   {
      DenyResult r = eval("dwm.exe", NULL, "*\ndwm.exe\n", NULL, NULL, true);
      CHECK(!r.accept && r.reason == DENY_KILL_SWITCH && r.source == DENY_SRC_SWITCH);
      CHECK(!eval("d3d11probe.exe", NULL, NULL, NULL, NULL, true).accept);
      CHECK(!eval("WUDFHost.exe", NULL, NULL, NULL, "WUDFHost.exe", true).accept);
      CHECK(eval("dwm.exe", NULL, "*\ndwm.exe\n").reason == DENY_ALL);
      CHECK(eval("dwm.exe", NULL, NULL, NULL, NULL, false).accept);
   }

   /* 9. 缺省放行：d3d11probe 等进程与一切进程一样，没有名单就放行；
    *    拒绝名单点名即拦 */
   {
      CHECK(eval("d3d11probe.exe", NULL, NULL).accept);
      CHECK(eval("D3D11Probe.EXE", NULL, NULL).accept);
      CHECK(!eval("d3d11probe.exe", "d3d11probe.exe", NULL).accept);
      CHECK(eval("d3d11probe2.exe", NULL, NULL).accept);
   }

   /* 9b. dxgiadaptercache.exe 缺省放行：没有名单放行；
    *     拒绝名单与 `*`、总开关拦它；名字整个对上才拦 */
   {
      CHECK(eval("dxgiadaptercache.exe", NULL, "dwm.exe\r\nWUDFHost.exe\r\n").accept);
      CHECK(eval("DXGIAdapterCache.exe", NULL, NULL).accept);
      CHECK(!eval("dxgiadaptercache.exe", NULL, "!dxgiadaptercache.exe").accept);
      CHECK(!eval("dxgiadaptercache.exe", "dxgiadaptercache.exe", "*").accept);
      CHECK(eval("dxgiadaptercache.exe", "dxgiadaptercache.exe", "*").reason == DENY_ALL);
      CHECK(!eval("dxgiadaptercache.exe", NULL, "*").accept);
      CHECK(!eval("dxgiadaptercache.exe", NULL, NULL, NULL, NULL, true).accept);
      CHECK(eval("dxgiadaptercache2.exe", NULL, "dxgiadaptercache.exe").accept);   /* 整名比较 */
      CHECK(eval("adaptercache.exe", NULL, "dxgiadaptercache.exe").accept);
   }

   /* 9c. dwm.exe 的用例：空名单放行；`*`、点名、总开关拦——
    *     恢复脚本 umd-off 写 `*` 靠的就是 `*` 拒 dwm 这一条。 */
   {
      CHECK(eval("dwm.exe", NULL, NULL).accept);
      CHECK(eval("DWM.EXE", NULL, "").accept);
      CHECK(eval("dwm.exe", NULL, "# umd-off\n").accept);          /* 只剩注释的文件不拦任何进程 */
      CHECK(!eval("dwm.exe", NULL, "dwm.exe").accept);
      CHECK(eval("dwm.exe", NULL, "dwm.exe").reason == DENY_BY_NAME);
      CHECK(!eval("dwm.exe", NULL, "!dwm.exe").accept);
      CHECK(!eval("dwm.exe", NULL, "*").accept);
      CHECK(eval("dwm.exe", NULL, "*").reason == DENY_ALL);
      CHECK(!eval("dwm.exe", NULL, NULL, NULL, "!dwm.exe").accept);
      CHECK(!eval("dwm.exe", NULL, NULL, NULL, NULL, true).accept);
   }

   /* 9d. 旧允许名单的兼容：RK_UMD_ALLOW 与
    *     rk_umd_allow.txt 照旧读，拒绝条目（`!name`、`!*`）照拦——来源记
    *     legacy-env / legacy-file；放行条目（进程名、`*`）被忽略。 */
   {
      /* 拒绝条目生效：开发板旧的恢复操作（写 `!*`）与点名拒绝都还拦得住 */
      CHECK(!eval("vkapp.exe", NULL, NULL, "!vkapp.exe", NULL).accept);
      CHECK(eval("vkapp.exe", NULL, NULL, "!vkapp.exe", NULL).reason == DENY_BY_NAME);
      CHECK(eval("vkapp.exe", NULL, NULL, "!vkapp.exe", NULL).source == DENY_SRC_LEGACY_ENV);
      CHECK(!eval("vkapp.exe", NULL, NULL, NULL, "!vkapp.exe").accept);
      CHECK(eval("vkapp.exe", NULL, NULL, NULL, "!vkapp.exe").source == DENY_SRC_LEGACY_FILE);
      CHECK(!eval("vkapp.exe", NULL, NULL, "!*", NULL).accept);
      CHECK(eval("vkapp.exe", NULL, NULL, "!*", NULL).reason == DENY_ALL);
      CHECK(!eval("dwm.exe", NULL, NULL, NULL, "!*").accept);
      /* 旧名单的拒绝条目与新名单同现：新名单那路先记（第 7 节的次序） */
      CHECK(!eval("vkapp.exe", "vkapp.exe", NULL, "!vkapp.exe", NULL).accept);
      CHECK(eval("vkapp.exe", "vkapp.exe", NULL, "!vkapp.exe", NULL).source == DENY_SRC_ENV);
      CHECK(!eval("vkapp.exe", NULL, NULL, "!vkapp.exe", "vkapp.exe").accept);
      CHECK(eval("vkapp.exe", NULL, NULL, "!vkapp.exe", "vkapp.exe").source == DENY_SRC_LEGACY_ENV);

      /* 放行条目被忽略：开发板真实形态——Godot 兼容模式设的
       * RK_UMD_ALLOW=Godot_v4.7.2-stable_windows_arm64.exe
，换驱动后这个写法不再有作用，
       * 该进程缺省本来就放行 */
      CHECK(eval("Godot_v4.7.2-stable_windows_arm64.exe", NULL, NULL,
                 "Godot_v4.7.2-stable_windows_arm64.exe", NULL).accept);
      CHECK(eval("vkapp.exe", NULL, NULL, "*", NULL).accept);
      CHECK(eval("vkapp.exe", NULL, NULL, NULL, "*").accept);
      /* 同一处旧名单里放行与拒绝条目混写：只有拒绝条目起作用 */
      CHECK(!eval("vkapp.exe", NULL, NULL, "vkapp.exe;other.exe;!vkapp.exe", NULL).accept);
      CHECK(eval("other.exe", NULL, NULL, "vkapp.exe;other.exe;!vkapp.exe", NULL).accept);
      /* 新名单没写它时，旧名单的拒绝条目照拦（兼容的目的） */
      CHECK(!eval("vkapp.exe", "x.exe", NULL, "!vkapp.exe", NULL).accept);
   }

   /* 10. 条目计数（日志 "denylist file …: N entries" 用）：空 / 注释 / 光杆分隔符
    *     不计；allow_items 是其中不带 '!' 的条目数（X3Smoke 的"旧名单放行条目被
    *     忽略"说明行用） */
   CHECK(items_of(NULL) == 0);
   CHECK(items_of("") == 0);
   CHECK(items_of("# only a comment\n") == 0);
   CHECK(items_of("dwm.exe\r\nWUDFHost.exe\r\n") == 2);
   CHECK(items_of("a;b;;c\n\n# d\n*\n!e.exe\n") == 5);
   CHECK(items_of("a.exe;# b;c\nd") == 2);                             /* '# b;c' 整段注释 */
   CHECK(allow_items_of("dwm.exe\r\nmsedge.exe\r\n") == 2);
   CHECK(allow_items_of("x.exe\n!*") == 1);
   CHECK(allow_items_of("!x.exe\n!*") == 0);
   CHECK(allow_items_of("*\nx.exe") == 2);
   CHECK(allow_items_of("y.exe\nz.exe") == 2);                         /* 别的进程名也算放行条目 */
   CHECK(allow_items_of(NULL) == 0 && allow_items_of("") == 0);
}

static void
test_deny_file_normalize(void)
{
   /* 10b. 文件原文规整：UTF-8 BOM 去掉、UTF-16LE 窄化，规整后正常解析；无 BOM 原样。
    *      用拒绝名单测：不规整时第一条带着 BOM 对不上，拦不住。 */
   {
      static const char text[] = "WUDFHost.exe\r\nmsedge.exe\r\n";
      const size_t tn = sizeof text - 1;
      char plain[64], bom8[64];
      unsigned char w16[128];

      memcpy(plain, text, tn);
      CHECK(NormalizeFileText(plain, tn) == tn && strcmp(plain, text) == 0);
      CHECK(!eval("WUDFHost.exe", NULL, plain).accept);

      memset(bom8, 0, sizeof bom8);
      memcpy(bom8, "\xEF\xBB\xBF", 3);
      memcpy(bom8 + 3, text, tn);
      CHECK(eval("WUDFHost.exe", NULL, bom8).accept);   /* 不规整：第一条带着 BOM 的三个字节，对不上 */
      CHECK(!eval("msedge.exe", NULL, bom8).accept);    /* 第二条不带 BOM，正常拦 */
      CHECK(NormalizeFileText(bom8, 3 + tn) == tn && strcmp(bom8, text) == 0);
      CHECK(!eval("WUDFHost.exe", NULL, bom8).accept && !eval("msedge.exe", NULL, bom8).accept);

      /* UTF-16LE：BOM + 逐字节补 0 */
      size_t wn = 0;
      w16[wn++] = 0xFF;
      w16[wn++] = 0xFE;
      for (size_t i = 0; i < tn; i++) {
         w16[wn++] = (unsigned char)text[i];
         w16[wn++] = 0;
      }
      CHECK(NormalizeFileText((char *)w16, wn) == tn && strcmp((char *)w16, text) == 0);
      CHECK(!eval("WUDFHost.exe", NULL, (char *)w16).accept);

      /* 末尾多一个非 ASCII 字（U+4E3B）：换成 '?'，前面的条目不受影响 */
      wn = 0;
      w16[wn++] = 0xFF;
      w16[wn++] = 0xFE;
      for (size_t i = 0; i < tn; i++) {
         w16[wn++] = (unsigned char)text[i];
         w16[wn++] = 0;
      }
      w16[wn++] = 0x3B;
      w16[wn++] = 0x4E;
      CHECK(NormalizeFileText((char *)w16, wn) == tn + 1 && ((char *)w16)[tn] == '?');
      CHECK(!eval("WUDFHost.exe", NULL, (char *)w16).accept);

      /* 边界：空 / 只有 BOM / 奇数字节的 UTF-16 */
      char e0[4] = "x";
      CHECK(NormalizeFileText(e0, 0) == 0 && e0[0] == '\0');
      char e1[8] = { (char)0xEF, (char)0xBB, (char)0xBF };
      CHECK(NormalizeFileText(e1, 3) == 0 && e1[0] == '\0');
      char e2[8] = { (char)0xFF, (char)0xFE, 'a' };
      CHECK(NormalizeFileText(e2, 3) == 0 && e2[0] == '\0');
   }
}

static void
test_log_sampling_and_cap(void)
{
   /* 11. 日志采样：前 3 次全打；详细每 60 次（旧口径）、缺省每 1024 次 */
   {
      unsigned hits_v = 0, hits_d = 0;
      for (unsigned n = 1; n <= 6000; n++) {
         if (SampleHit(n, true))
            hits_v++;
         if (SampleHit(n, false))
            hits_d++;
      }
      CHECK(hits_v == 3 + 100 - 0);   /* n=60,120,…,6000 共 100 次（含 n<=3 之外） */
      CHECK(hits_d == 3 + 5);         /* n=1024,2048,…,5120 共 5 次 */
      CHECK(SampleHit(1, false) && SampleHit(2, false) && SampleHit(3, false));
      CHECK(!SampleHit(4, false) && !SampleHit(60, false) && SampleHit(1024, false));
      CHECK(!SampleHit(4, true) && SampleHit(60, true) && SampleHit(120, true));
      unsigned c = 0;
      CHECK(SampleSlot(&c, false) && c == 1);
      CHECK(SampleSlot(&c, false) && SampleSlot(&c, false) && !SampleSlot(&c, false) && c == 4);
   }

   /* 12. 日志上限：缺省 1 MiB、详细 64 MiB；到顶写一次说明，其后丢弃；上限抬高后恢复 */
   {
      CHECK(LogCapBytes(false) == (1ull << 20));
      CHECK(LogCapBytes(true) == (64ull << 20));
      const unsigned long long cap = LogCapBytes(false);
      CHECK(CapDecide(0, 100, cap, false) == CAP_WRITE);
      CHECK(CapDecide(cap - 100, 100, cap, false) == CAP_WRITE);          /* 刚好顶满还能写 */
      CHECK(CapDecide(cap - 99, 100, cap, false) == CAP_WRITE_MARKER);    /* 差 1 字节：不写本行，写说明 */
      CHECK(CapDecide(cap + 50, 100, cap, true) == CAP_DROP);
      CHECK(CapDecide(cap + 50, 100, cap, false) == CAP_WRITE_MARKER);
      CHECK(CapDecide(cap + 50, 100, LogCapBytes(true), true) == CAP_WRITE);   /* 打开详细开关：上限抬高，恢复写 */
      CHECK(CapDecide(0, 0, 0, false) == CAP_WRITE);
   }
}

static void
test_present_route_basic(void)
{
   /* 13. 呈现路线的基础判定：软件档不变；有目的走 GPU 拷贝；
    *     Flip 帧（dwm 的路）不受开关影响；其余非 BitBlt 模型帧走 GDI 读回。
    *     GPU 交帧的六项条件在第 22 节。 */
   {
      /* 软件档：任何组合都是 flush_frontbuffer，reason 不是候选 */
      for (int m = 0; m < 16; m++) {
         RouteCase in = BaseInputs();
         in.hw = false;
         in.has_dst = (m & 1) != 0;
         in.flip = (m & 2) != 0;
         in.flipmodel_src = (m & 4) != 0;
         in.blt_model_src = (m & 8) != 0;
         in.has_window = in.client_size_match = in.format_ok = in.kit_ready = true;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_SW_FLUSH);
         CHECK(d.reason == PRESENT_GPU_REASON_NOT_CANDIDATE);
      }
      /* 有目的：GPU 拷到目的，Flip 与否都一样；不看 GPU 交帧条件 */
      for (int m = 0; m < 8; m++) {
         RouteCase in = BaseInputs();
         in.has_dst = true;
         in.flip = (m & 1) != 0;
         in.flipmodel_src = (m & 2) != 0;
         in.blt_model_src = (m & 4) != 0;
         in.has_window = in.client_size_match = in.format_ok = in.kit_ready = true;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_DST_COPY);
         CHECK(d.reason == PRESENT_GPU_REASON_NOT_CANDIDATE);
      }
      /* Flip、无目的：dwm 的路线，与源标志、关闭开关无关 */
      for (int m = 0; m < 8; m++) {
         RouteCase in = BaseInputs();
         in.flip = true;
         in.flipmodel_src = (m & 1) != 0;
         in.blt_model_src = (m & 2) != 0;
         in.gpu_switch_on = (m & 4) != 0;
         in.has_window = in.client_size_match = in.format_ok = in.kit_ready = true;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_FLIP_CB);
         CHECK(d.reason == PRESENT_GPU_REASON_NOT_CANDIDATE);
      }
      /* 硬件档、Blt、无目的、不是 flip 模型 / 合成交换链缓冲：GDI 读回；
       * 不是 BitBlt 模型后备缓冲时也不考虑 GPU 交帧，reason = not_blt_model */
      {
         RouteCase in = BaseInputs();
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_NOT_BLT_MODEL);
         in.nocomp_switch = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_GDI_READBACK);
      }
      /* path= 串：旧路线逐字不变，新路线 gpu_copy_present_cb */
      CHECK(strcmp(PresentRouteName(PRESENT_ROUTE_FLIP_CB), "flip_present_cb") == 0);
      CHECK(strcmp(PresentRouteName(PRESENT_ROUTE_GDI_READBACK), "gdi_readback") == 0);
      CHECK(strcmp(PresentRouteName(PRESENT_ROUTE_SW_FLUSH), "sw_flush_frontbuffer") == 0);
      CHECK(strcmp(PresentRouteName(PRESENT_ROUTE_DST_COPY), "gpu_blt") == 0);
      CHECK(strcmp(PresentRouteName(PRESENT_ROUTE_COMPOSE_CB), "compose_present_cb") == 0);
      CHECK(strcmp(PresentRouteName(PRESENT_ROUTE_GPU_COPY_CB), "gpu_copy_present_cb") == 0);
   }
}

static void
test_map_fail_report(void)
{
   /* 14. 映射失败的上报（dwm 在 UpdateSubresourceUP 的 assert(map) 上 abort）：
    *     参数 = (调用方, DONOTWAIT, 查之前已丢, 查之后已丢) */
   {
      /* 本次刚判出丢失：CheckDeviceLost 已报 DEVICEREMOVED，谁都不再报（只报一次） */
      CHECK(DecideMapFailReport(MAPCALL_RESOURCE_MAP, false, false, true) == MAPFAIL_REPORT_NOTHING);
      CHECK(DecideMapFailReport(MAPCALL_RESOURCE_MAP, true, false, true) == MAPFAIL_REPORT_NOTHING);
      CHECK(DecideMapFailReport(MAPCALL_UPDATE_UP, false, false, true) == MAPFAIL_REPORT_NOTHING);
      CHECK(DecideMapFailReport(MAPCALL_INITIAL_DATA, false, false, true) == MAPFAIL_REPORT_NOTHING);
      /* 此前已丢：Map 必须回 DEVICEREMOVED（不能让运行时拿未填的 pData，也不能报"还在画"
       * 让轮询方转不出来）；void 入口不再报 */
      CHECK(DecideMapFailReport(MAPCALL_RESOURCE_MAP, false, true, true) == MAPFAIL_REPORT_DEVICE_REMOVED);
      CHECK(DecideMapFailReport(MAPCALL_RESOURCE_MAP, true, true, true) == MAPFAIL_REPORT_DEVICE_REMOVED);
      CHECK(DecideMapFailReport(MAPCALL_UPDATE_UP, false, true, true) == MAPFAIL_REPORT_NOTHING);
      /* 初始数据写不进去即建资源失败：设备早已丢失报 DEVICEREMOVED */
      CHECK(DecideMapFailReport(MAPCALL_INITIAL_DATA, false, true, true) == MAPFAIL_REPORT_DEVICE_REMOVED);
      /* 没丢：Map 照旧（DONOTWAIT 报"还在画"，否则 E_FAIL）；void 入口只记日志 */
      CHECK(DecideMapFailReport(MAPCALL_RESOURCE_MAP, true, false, false) == MAPFAIL_REPORT_STILL_DRAWING);
      CHECK(DecideMapFailReport(MAPCALL_RESOURCE_MAP, false, false, false) == MAPFAIL_REPORT_E_FAIL);
      CHECK(DecideMapFailReport(MAPCALL_UPDATE_UP, false, false, false) == MAPFAIL_REPORT_NOTHING);
      /* 设备没丢：建资源报 E_OUTOFMEMORY 并回滚（不再把没写进初始数据的资源交出去） */
      CHECK(DecideMapFailReport(MAPCALL_INITIAL_DATA, false, false, false) == MAPFAIL_REPORT_OUT_OF_MEMORY);
      CHECK(DecideMapFailReport(MAPCALL_INITIAL_DATA, true, false, false) == MAPFAIL_REPORT_OUT_OF_MEMORY);
   }
}

static void
test_flip_model_present_fallback(void)
{
   /* 15. flip 模型 / 合成交换链的帧：按后备缓冲认（开发板实测的三种 MiscFlags / BindFlags），
    *     缺省走 COMPOSE_CB，回退开关开 = GDI 读回；Flip 帧与有目的的帧不受影响、不读开关 */
   {
      /* 开发板：Edge 合成交换链 / probe hwnd flip = 0x20002/0xa8；BitBlt 模型 0x8/0xa0；
       * dwm 与开始菜单 Blt 帧的源 0x2/0xa8；dwm 交 IDD 的 Flip 缓冲 0x0/0xa8 */
      CHECK(IsFlipModelBuffer(0x20002u, 0xa8u));
      CHECK(!IsFlipModelBuffer(0x8u, 0xa0u));
      CHECK(!IsFlipModelBuffer(0x2u, 0xa8u));
      CHECK(!IsFlipModelBuffer(0x0u, 0xa8u));
      CHECK(!IsFlipModelBuffer(0x20000u, 0xa8u));   /* 不共享：DWM 拿不到，不算 */
      CHECK(!IsFlipModelBuffer(0x20002u, 0x28u));   /* 没有 BIND_PRESENT：不是交换链缓冲 */
      CHECK(DDI_MISC_SHARED == 0x2u && DDI_MISC_DISPLAYABLE_SURFACE == 0x20000u && DDI_BIND_PRESENT == 0x80u);

      /* WrittenPrimaries 的判据：带 MISC_DISPLAYABLE_SURFACE，且分配置了 Primary。
       * 开发板实测应用的翻页模型 / 合成交换链缓冲 0x20002（vkswap 经 D3D11 呈现的那条链）
       * 进表；dwm 自己的交换链缓冲 0x0/0xa8、Blt 帧的源 0x2 不进；只带可显示位、
       * 不共享的主表面也进（不要求 SHARED）；其余位不影响。 */
      CHECK(IsWrittenPrimaryResource(0x20002u, true));
      CHECK(IsWrittenPrimaryResource(0x20000u, true));
      CHECK(IsWrittenPrimaryResource(0x20000u | 0x800u, true));
      CHECK(!IsWrittenPrimaryResource(0x0u, true));
      CHECK(!IsWrittenPrimaryResource(0x2u, true));
      CHECK(!IsWrittenPrimaryResource(0x8u, true));
      CHECK(!IsWrittenPrimaryResource(~0x20000u, true));
      /* 分配没置 Primary 时一律不进：dxgmms2 对这种句柄拒收整次提交
       * （STATUS_INVALID_PARAMETER，开发板上投屏因此全黑） */
      CHECK(!IsWrittenPrimaryResource(0x20002u, false));
      CHECK(!IsWrittenPrimaryResource(0x20000u, false));
      /* 与分配分类连起来核：输入取开发板 dwm 与应用的实测值，Primary 位取
       * SharedAllocPlanFor 的结论，与 CreateSharedResource 写进 ai.Flags.Primary 的同源。
       *   应用的翻页交换链缓冲：0x20002，描述 Flags 0x1 → Primary，进表；
       *   dwm 的主表面：0x20000，描述 Flags 0 → Primary，进表；
       *   dwm 为投屏显示器建的间接呈现缓冲：0x20002，描述 Flags 0x8 与 0x9
       *   （DXGI_DDI_PRIMARY_INDIRECT | OPTIONAL）→ 不置 Primary，不进表。 */
      {
         const SharedAllocInput app_flip = { true, 0x1u, 0u, 0x20002u, DXGI_FMT_B8G8R8A8_UNORM, true };
         const SharedAllocInput dwm_primary = { true, 0x0u, 0u, 0x20000u, DXGI_FMT_B8G8R8A8_UNORM, true };
         const SharedAllocInput indirect_first = { true, 0x8u, 0u, 0x20002u, DXGI_FMT_B8G8R8A8_UNORM, true };
         const SharedAllocInput indirect_rest = { true, 0x9u, 0u, 0x20002u, DXGI_FMT_B8G8R8A8_UNORM, true };
         CHECK(IsWrittenPrimaryResource(app_flip.misc_flags, SharedAllocPlanFor(app_flip).primary));
         CHECK(IsWrittenPrimaryResource(dwm_primary.misc_flags, SharedAllocPlanFor(dwm_primary).primary));
         CHECK(!IsWrittenPrimaryResource(indirect_first.misc_flags,
                                         SharedAllocPlanFor(indirect_first).primary));
         CHECK(!IsWrittenPrimaryResource(indirect_rest.misc_flags,
                                         SharedAllocPlanFor(indirect_rest).primary));
      }

      /* 缺省：Blt、无目的、flip 模型源 → COMPOSE_CB；GPU 交帧的条件不参与 */
      {
         RouteCase in = BaseInputs();
         in.flipmodel_src = true;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_COMPOSE_CB);
         CHECK(d.reason == PRESENT_GPU_REASON_NOT_CANDIDATE);
         /* 回退开关开：走 GDI 读回 */
         in.nocomp_switch = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_GDI_READBACK);
      }
      /* 非 flip 模型源、非 BitBlt 模型源：照旧 GDI 读回 */
      {
         RouteCase in = BaseInputs();
         CHECK(Decide(in).route == PRESENT_ROUTE_GDI_READBACK);
         in.nocomp_switch = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_GDI_READBACK);
      }
      /* Flip 帧（dwm 交 IDD）、有目的的帧、软件档：flip 模型源也不改路线 */
      {
         RouteCase in = BaseInputs();
         in.flip = true;
         in.flipmodel_src = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_FLIP_CB);
         in = BaseInputs();
         in.has_dst = true;
         in.flipmodel_src = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_DST_COPY);
         in = BaseInputs();
         in.hw = false;
         in.flipmodel_src = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_SW_FLUSH);
      }
      /* 开关只在会走 COMPOSE_CB 的帧上读 */
      {
         unsigned asked = 0;
         RouteCase in = BaseInputs();
         in.flipmodel_src = true;
         Decide(in, &asked);
         CHECK((asked & ASK_NOCOMP) != 0);
         in.flip = true;                        /* Flip 帧（dwm）不读 */
         Decide(in, &asked);
         CHECK((asked & ASK_NOCOMP) == 0);
         in = BaseInputs();
         in.has_dst = true;
         in.flipmodel_src = true;
         Decide(in, &asked);
         CHECK((asked & ASK_NOCOMP) == 0);
         in = BaseInputs();
         Decide(in, &asked);
         CHECK(asked == 0);
         in = BaseInputs();
         in.hw = false;
         in.flipmodel_src = true;
         Decide(in, &asked);
         CHECK(asked == 0);
         /* 不透明上下文的共享面不看回退开关 */
         in = BaseInputs();
         in.shared_src = true;
         in.window_unknown = true;
         in.nocomp_switch = true;
         CHECK(Decide(in, &asked).route == PRESENT_ROUTE_SHARED_CB);
         CHECK(asked == 0);
      }
      CHECK(strcmp(PresentRouteName(PRESENT_ROUTE_COMPOSE_CB), "compose_present_cb") == 0);

      /* GDI 读回交不出去：没窗口的共享面照旧 S_OK、不读开关；其余回错，开关开 = 改前的跳过 */
      CHECK(GdiMiss(true, true, false) == GDIMISS_OK_SHARED);
      CHECK(GdiMiss(true, true, true) == GDIMISS_OK_SHARED);
      {
         unsigned asked = 0;
         GdiMiss(true, true, true, &asked);
         CHECK(asked == 0);                     /* 没窗口的共享面不读开关 */
         GdiMiss(true, false, false, &asked);
         CHECK(asked == ASK_NOCOMP);
         GdiMiss(false, true, false, &asked);
         CHECK(asked == ASK_NOCOMP);
         GdiMiss(false, false, false, &asked);
         CHECK(asked == ASK_NOCOMP);
      }
      CHECK(GdiMiss(true, false, false) == GDIMISS_ERROR);
      CHECK(GdiMiss(true, false, true) == GDIMISS_OK_LEGACY);
      CHECK(GdiMiss(false, true, false) == GDIMISS_ERROR);      /* 有窗口但格式不支持 */
      CHECK(GdiMiss(false, false, false) == GDIMISS_ERROR);
      CHECK(GdiMiss(false, false, true) == GDIMISS_OK_LEGACY);

      /* 回退开关：缺省关；环境变量恰好 "1" 或两处文件任一在即开 */
      CHECK(!ProcessSwitchOn(NOCOMP_SWITCH, EvaluateProcessSwitch(NOCOMP_SWITCH, NULL, false, false)));
      CHECK(!ProcessSwitchOn(NOCOMP_SWITCH, EvaluateProcessSwitch(NOCOMP_SWITCH, "0", false, false)));
      CHECK(!ProcessSwitchOn(NOCOMP_SWITCH, EvaluateProcessSwitch(NOCOMP_SWITCH, "11", false, false)));
      CHECK(EvaluateProcessSwitch(NOCOMP_SWITCH, "1", false, false) == SWITCH_SOURCE_ENV);
      CHECK(ProcessSwitchOn(NOCOMP_SWITCH, SWITCH_SOURCE_ENV));
      CHECK(EvaluateProcessSwitch(NOCOMP_SWITCH, NULL, true, true) == SWITCH_SOURCE_FIXED_FILE);
      CHECK(EvaluateProcessSwitch(NOCOMP_SWITCH, NULL, false, true) == SWITCH_SOURCE_DLL_FILE);
      CHECK(ProcessSwitchOn(NOCOMP_SWITCH, SWITCH_SOURCE_DLL_FILE));

      CHECK(strcmp(D3D10UMD_NOCOMP_SWITCH_PATH, "C:\\rock5t\\rk_umd_nocomp.txt") == 0);
      CHECK(strcmp(D3D10UMD_NOCOMP_SWITCH_NAME, "rk_umd_nocomp.txt") == 0);
      CHECK(strcmp(D3D10UMD_NOCOMP_SWITCH_ENV, "RK_UMD_NOCOMP") == 0);
   }
}

static void
test_shared_alloc_plan(void)
{
   /* 16. 共享与主表面分配的分类 SharedAllocPlanFor（文件头第六节）。开发板原值：
    *     应用的翻页交换链缓冲 B8G8R8A8_UNORM 1920x1080、MiscFlags=0x20002、
    *     BindFlags=0xa8、pPrimaryDesc 非空（Flags 0x1 = DXGI_DDI_PRIMARY_OPTIONAL，
    *     VidPnSourceId 0 或 0xFFFFFFFF，开发板实测）；dwm 的交换链缓冲
    *     MiscFlags=0x0、BindFlags=0xa8、没有描述（开发板实测）；dwm 的主表面
    *     MiscFlags=0x20000（不共享）、带描述（开发板实测）；R16G16B16A16_FLOAT 与
    *     R10G10B10A2_UNORM 的 64x64 可显示纹理 misc 0x20002、bind 0xa0、描述 Flags 0x1
    *     （开发板实测）。 */
   {
      const unsigned DISP = DDI_MISC_SHARED | DDI_MISC_DISPLAYABLE_SURFACE;   /* 0x20002 */
      const unsigned OPTIONAL = 0x1u;
      SharedAllocInput in;
      SharedAllocPlan p;

      CHECK(DDI_PRIMARY_INDIRECT == 0x8u);

      /* 应用的翻页交换链缓冲：共享的显示候选，0x21，置 Primary，源号按原样写 0 */
      in = { true, OPTIONAL, 0u, DISP, DXGI_FMT_B8G8R8A8_UNORM, false };
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_DISPLAYABLE && p.priv_flags == 0x21u);
      CHECK(p.primary && p.vidpn_source_id == 0u && !p.source_id_replaced);
      CHECK(p.display_candidate && !p.no_scanout);
      /* 描述源号是运行库的无效回答 0xFFFFFFFF：改填 0 并记下改过 */
      in.primary_source_id = DDI_PRIMARY_SRC_ID_INVALID;
      p = SharedAllocPlanFor(in);
      CHECK(p.primary && p.vidpn_source_id == 0u && p.source_id_replaced);
      /* 有效的非 0 源号按原样写 */
      in.primary_source_id = 1u;
      p = SharedAllocPlanFor(in);
      CHECK(p.vidpn_source_id == 1u && !p.source_id_replaced);
      /* pPrimaryDesc->Flags 为 0 与 NONPREROTATED（0x2）结论相同 */
      in.primary_source_id = 0u;
      in.primary_flags = 0u;
      CHECK(SharedAllocPlanFor(in).primary);
      in.primary_flags = 0x2u;
      CHECK(SharedAllocPlanFor(in).primary);

      /* 换算格式不能扫描的两种必需格式：按普通共享建（私有标志 0），Primary 照置
       * （dxgkrnl 对带 SharedDisplayable 的建分配要求它），描述回 NO_SCANOUT */
      in = { true, OPTIONAL, 0u, DISP, DXGI_FMT_R16G16B16A16_FLOAT, false };
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_PLAIN && p.priv_flags == 0u);
      CHECK(p.primary && p.display_candidate && p.no_scanout);
      in.format = DXGI_FMT_R10G10B10A2_UNORM;
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_PLAIN && p.primary && p.no_scanout);
      /* R10G10B10A2_UNORM 按 AFBC 建时可扫描：进显示类，不回 NO_SCANOUT */
      in.afbc = true;
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_DISPLAYABLE && p.priv_flags == 0x21u && !p.no_scanout);

      /* 合成交换链的缓冲（可显示位、没有描述）：显示类，不置 Primary */
      in = { false, 0u, 0u, DISP, DXGI_FMT_B8G8R8A8_UNORM, false };
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_DISPLAYABLE && !p.primary && !p.no_scanout);
      CHECK(p.vidpn_source_id == 0u);

      /* dwm 的交换链缓冲：普通共享以外的路线都不进 */
      in = { false, 0u, 0u, 0x0u, DXGI_FMT_B8G8R8A8_UNORM, false };
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_PLAIN && p.priv_flags == 0u && !p.primary);
      CHECK(!p.display_candidate);
      /* dwm / DComp 的共享面（0x2，没有描述）：普通共享 */
      in.misc_flags = DDI_MISC_SHARED;
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_PLAIN && !p.primary);

      /* dwm 的主表面（不共享、带描述）：F_SCANOUT 并置 Primary */
      in = { true, OPTIONAL, 0u, 0x20000u, DXGI_FMT_B8G8R8A8_UNORM, false };
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_PRIMARY && p.priv_flags == 0x8u && p.primary);
      /* 不共享的主表面不看格式；格式不能扫描时回 NO_SCANOUT */
      in.format = DXGI_FMT_NV12;
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_PRIMARY && p.primary && p.no_scanout);

      /* 带描述的共享资源不带可显示位（接口低于 2.0 时运行时不设这一位）：按
       * rosumd 置 Primary，格式能扫描时进显示类 */
      in = { true, OPTIONAL, 0u, DDI_MISC_SHARED, DXGI_FMT_B8G8R8A8_UNORM, false };
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_DISPLAYABLE && p.primary && p.display_candidate);

      /* 间接呈现（INDIRECT）：不经扫描，不置 Primary；带可显示位时仍按显示类建 */
      in = { true, DDI_PRIMARY_INDIRECT, 0u, DISP, DXGI_FMT_B8G8R8A8_UNORM, false };
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_DISPLAYABLE && !p.primary);
      in.misc_flags = DDI_MISC_SHARED;
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_PLAIN && !p.primary && !p.display_candidate);
      in.misc_flags = 0u;
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_PLAIN && !p.primary);

      /* SDK 头的未定取值：描述 Flags 全 1（含 INDIRECT）、格式 UNKNOWN（0）、
       * MiscFlags 全 1（含 SHARED 与可显示位） */
      in = { true, 0xffffffffu, 0u, DISP, DXGI_FMT_B8G8R8A8_UNORM, false };
      CHECK(!SharedAllocPlanFor(in).primary);
      in = { true, OPTIONAL, 0u, DISP, 0u, false };
      p = SharedAllocPlanFor(in);
      CHECK(p.cls == SHARED_ALLOC_PLAIN && p.primary && p.no_scanout);
      in = { false, 0u, 0u, 0xffffffffu, DXGI_FMT_B8G8R8A8_UNORM, false };
      CHECK(SharedAllocPlanFor(in).cls == SHARED_ALLOC_DISPLAYABLE);

      /* 格式分档：六个 32 位 RGB 线性即可扫描，其余（含 10 位线性）按普通共享 */
      const unsigned scanout_ok[] = {
         DXGI_FMT_B8G8R8A8_UNORM, DXGI_FMT_B8G8R8X8_UNORM, DXGI_FMT_R8G8B8A8_UNORM,
         DXGI_FMT_B8G8R8A8_UNORM_SRGB, DXGI_FMT_B8G8R8X8_UNORM_SRGB,
         DXGI_FMT_R8G8B8A8_UNORM_SRGB,
      };
      const unsigned not_ok[] = {
         DXGI_FMT_NV12, DXGI_FMT_YUY2, DXGI_FMT_R10G10B10A2_UNORM,
         DXGI_FMT_R16G16B16A16_FLOAT, 2u /* R32G32B32A32_UINT */, 0u /* UNKNOWN */,
      };
      for (unsigned i = 0; i < sizeof scanout_ok / sizeof scanout_ok[0]; i++) {
         CHECK(FormatScanoutOkFor(scanout_ok[i], false));
         in = { true, OPTIONAL, 0u, DISP, scanout_ok[i], false };
         CHECK(SharedAllocPlanFor(in).cls == SHARED_ALLOC_DISPLAYABLE);
      }
      for (unsigned i = 0; i < sizeof not_ok / sizeof not_ok[0]; i++) {
         CHECK(!FormatScanoutOkFor(not_ok[i], false));
         in = { true, OPTIONAL, 0u, DISP, not_ok[i], false };
         p = SharedAllocPlanFor(in);
         CHECK(p.cls == SHARED_ALLOC_PLAIN && p.priv_flags == 0u && p.no_scanout);
      }
      CHECK(strcmp(SharedAllocClassName(SHARED_ALLOC_PLAIN), "plain") == 0);
      CHECK(strcmp(SharedAllocClassName(SHARED_ALLOC_PRIMARY), "primary") == 0);
      CHECK(strcmp(SharedAllocClassName(SHARED_ALLOC_DISPLAYABLE), "displayable") == 0);

      /* CheckFormatSupport 报可显示位的六种（开发板实测：不报时 10 与 24 的
       * 可显示纹理在运行库被按 E_OUTOFMEMORY 拒）：四种 RGB 与两种视频格式
       * NV12、YUY2（第 48 节核可显示视频表面的建法）；其余（含 P010、AYUV）
       * 不报 */
      CHECK(DisplayableFormatOk(DXGI_FMT_B8G8R8A8_UNORM));
      CHECK(DisplayableFormatOk(DXGI_FMT_R8G8B8A8_UNORM));
      CHECK(DisplayableFormatOk(DXGI_FMT_R16G16B16A16_FLOAT));
      CHECK(DisplayableFormatOk(DXGI_FMT_R10G10B10A2_UNORM));
      CHECK(!DisplayableFormatOk(DXGI_FMT_B8G8R8X8_UNORM));
      CHECK(!DisplayableFormatOk(DXGI_FMT_B8G8R8A8_UNORM_SRGB));
      CHECK(!DisplayableFormatOk(DXGI_FMT_B8G8R8X8_UNORM_SRGB));
      CHECK(!DisplayableFormatOk(DXGI_FMT_R8G8B8A8_UNORM_SRGB));
      CHECK(DisplayableFormatOk(DXGI_FMT_NV12));
      CHECK(DisplayableFormatOk(DXGI_FMT_YUY2));
      CHECK(!DisplayableFormatOk(DXGI_FMT_P010));
      CHECK(!DisplayableFormatOk(DXGI_FMT_AYUV));
      CHECK(!DisplayableFormatOk(0u));           /* DXGI_FORMAT_UNKNOWN */
      CHECK(!DisplayableFormatOk(0xffffffffu));  /* DXGI_FORMAT_FORCE_UINT */
   }
}

static void
test_copy_split_subresource(void)
{
   /* 17. 拷贝的子资源拆分（CopySplitSubresource）。资源拷贝本身只调驱动的
    *     resource_copy_region，不在前端选路。 */
   {
     /* 区域拷贝：子资源号拆级与层（mip 数 = last_level + 1）——多级与 2D 数组
       * 各传入一组 */
      {
         unsigned level, layer;
         CopySplitSubresource(0, 3, &level, &layer);
         CHECK(level == 0 && layer == 0);
         CopySplitSubresource(2, 3, &level, &layer);      /* 3 mip：末级 */
         CHECK(level == 2 && layer == 0);
         CopySplitSubresource(3, 3, &level, &layer);
         CHECK(level == 0 && layer == 1);
         CopySplitSubresource(5, 3, &level, &layer);      /* 3 层 × 3 mip：第 1 层第 2 级 */
         CHECK(level == 2 && layer == 1);
         CopySplitSubresource(1, 2, &level, &layer);      /* 2D 数组 4 层 × 2 mip */
         CHECK(level == 1 && layer == 0);
         CopySplitSubresource(7, 2, &level, &layer);
         CHECK(level == 1 && layer == 3);
      }
   }
}

static void
test_d3d11_switch_eval(void)
{
   /* 18. D3D11.1 接口上报——开关判定、版本
    *     表、能力应答。带系统调用的读取（X3Smoke.cpp 的 x3_d3d11_switch）不进
    *     本测，判定的次序与"恰好 0 / 1"在这里核。缺省开，只留关闭开关。 */
   {
      /* 18a. 开关判定：缺省开；回退开关最优先，其后三处任一处关即关，次序
       *      环境变量 → 固定路径 → DLL 同目录 */
      CHECK(strcmp(D3D10UMD_D3D11_SWITCH_ENV, "RK_UMD_D3D11") == 0);
      CHECK(strcmp(D3D10UMD_D3D11_OFF_SWITCH_PATH, "C:\\rock5t\\rk_umd_d3d11_off.txt") == 0);
      CHECK(strcmp(D3D10UMD_D3D11_OFF_SWITCH_NAME, "rk_umd_d3d11_off.txt") == 0);
      CHECK(strcmp(D3D10UMD_D3D11_LEGACY_ON_PATH, "C:\\rock5t\\rk_umd_d3d11.txt") == 0);
      CHECK(strcmp(D3D10UMD_D3D11_LEGACY_ON_NAME, "rk_umd_d3d11.txt") == 0);

      /* 都不设 = 缺省开 */
      CHECK(EvaluateD3D11Switch(false, NULL, false, false, false) == D3D11_SWITCH_ON_DEFAULT);
      CHECK(D3D11SwitchIsOn(D3D11_SWITCH_ON_DEFAULT));

      /* 三处各自关闭：哪一路关就关，来源记那一路 */
      CHECK(EvaluateD3D11Switch(false, "0", false, false, false) == D3D11_SWITCH_OFF_ENV);
      CHECK(EvaluateD3D11Switch(false, NULL, true, false, false) == D3D11_SWITCH_OFF_FIXED_FILE);
      CHECK(EvaluateD3D11Switch(false, NULL, false, true, false) == D3D11_SWITCH_OFF_DLL_FILE);
      CHECK(!D3D11SwitchIsOn(D3D11_SWITCH_OFF_ENV) && !D3D11SwitchIsOn(D3D11_SWITCH_OFF_FIXED_FILE) &&
            !D3D11SwitchIsOn(D3D11_SWITCH_OFF_DLL_FILE));

      /* 多处同关：环境变量最前，固定路径压过 DLL 同目录（日志写最前那一路） */
      CHECK(EvaluateD3D11Switch(false, "0", true, true, false) == D3D11_SWITCH_OFF_ENV);
      CHECK(EvaluateD3D11Switch(false, NULL, true, true, false) == D3D11_SWITCH_OFF_FIXED_FILE);

      /* 环境变量取 1：旧的打开写法，等同缺省开，不报错。开发板探针就是这样开的
 */
      CHECK(EvaluateD3D11Switch(false, "1", false, false, false) == D3D11_SWITCH_ON_LEGACY);
      CHECK(D3D11SwitchIsOn(D3D11_SWITCH_ON_LEGACY));
      /* 取 1 不压过关闭文件：文件在就关 */
      CHECK(EvaluateD3D11Switch(false, "1", true, false, false) == D3D11_SWITCH_OFF_FIXED_FILE);
      CHECK(EvaluateD3D11Switch(false, "1", false, true, false) == D3D11_SWITCH_OFF_DLL_FILE);

      /* 环境变量取其它值：不算关，也不算旧的打开写法，按缺省开；两处关闭文件
       * 在时仍由文件那一路关 */
      const char *other[] = { "", "yes", "no", "off", "false", "00", "0 ", " 0", "01",
                              "1 ", " 1", "10", "2", "on", NULL };
      for (size_t i = 0; i < sizeof other / sizeof other[0]; i++) {
         CHECK(EvaluateD3D11Switch(false, other[i], false, false, false) == D3D11_SWITCH_ON_DEFAULT);
         CHECK(EvaluateD3D11Switch(false, other[i], true, false, false) == D3D11_SWITCH_OFF_FIXED_FILE);
         CHECK(EvaluateD3D11Switch(false, other[i], false, true, false) == D3D11_SWITCH_OFF_DLL_FILE);
      }

      /* 旧的打开文件在场：等同缺省开，只换来源让日志注明它已不需要。开发板最近一轮
       * 用的就是固定路径的旧文件。关闭开关在时仍关 */
      CHECK(EvaluateD3D11Switch(false, NULL, false, false, true) == D3D11_SWITCH_ON_LEGACY);
      CHECK(EvaluateD3D11Switch(false, "1", false, false, true) == D3D11_SWITCH_ON_LEGACY);
      CHECK(EvaluateD3D11Switch(false, "0", false, false, true) == D3D11_SWITCH_OFF_ENV);
      CHECK(EvaluateD3D11Switch(false, NULL, true, false, true) == D3D11_SWITCH_OFF_FIXED_FILE);
      CHECK(EvaluateD3D11Switch(false, NULL, false, true, true) == D3D11_SWITCH_OFF_DLL_FILE);

      /* 回退开关 RK_UMD_FL100 开着（或进程内退路）：最优先，任何组合都判关 */
      const char *fb_env[] = { NULL, "0", "1", "yes" };
      for (size_t e = 0; e < sizeof fb_env / sizeof fb_env[0]; e++) {
         for (unsigned files = 0; files < 8; files++) {
            CHECK(EvaluateD3D11Switch(true, fb_env[e], (files & 1) != 0, (files & 2) != 0,
                                      (files & 4) != 0) == D3D11_SWITCH_OFF_FL100);
         }
      }
      CHECK(!D3D11SwitchIsOn(D3D11_SWITCH_OFF_FL100));

      /* EnvFlagIsZero 同样严格；这里只核开关用的 EnvFlagIsOne 与 EnvFlagIsZero 两个判定 */
      CHECK(EnvFlagIsOne("1"));
      CHECK(!EnvFlagIsOne(NULL) && !EnvFlagIsOne("") && !EnvFlagIsOne("1 ") &&
            !EnvFlagIsOne(" 1") && !EnvFlagIsOne("10") && !EnvFlagIsOne("yes"));
      CHECK(EnvFlagIsZero("0"));
      CHECK(!EnvFlagIsZero(NULL) && !EnvFlagIsZero("") && !EnvFlagIsZero("0 ") &&
            !EnvFlagIsZero(" 0") && !EnvFlagIsZero("00") && !EnvFlagIsZero("no") &&
            !EnvFlagIsZero("1"));
   }
}

static void
test_d3d11_version_table(void)
{
   {
      /* 18b. 版本表：开关关 = 起点的 6 项逐项相同（开发板原值）；
 */
      unsigned long long v[14];
      unsigned long long v_off[14];
      const unsigned n_off = SupportedDDIVersions(true, false, DDI_LIMIT_111, v);
      CHECK(n_off == 6);
      /* 起点列表另存一份：v 马上要被后面的调用覆盖，开列表前缀要回头对它比 */
      memcpy(v_off, v, n_off * sizeof v_off[0]);
      CHECK(v[0] == 0x000a000100040000ull && v[1] == 0x000a000600000000ull &&
            v[2] == 0x000a000900000000ull);
      CHECK(v[3] == 0x000a000200010000ull && v[4] == 0x000a000700000000ull &&
            v[5] == 0x000a000a00000000ull);

      /* 回退开关开（fl101 = false）= 10.0 的 3 项；d3d11 开着也不追加（回退优先） */
      CHECK(SupportedDDIVersions(false, false, DDI_LIMIT_111, v) == 3);
      CHECK(v[0] == 0x000a000100040000ull && v[1] == 0x000a000600000000ull &&
            v[2] == 0x000a000900000000ull);
      const unsigned n_fb = SupportedDDIVersions(false, true, DDI_LIMIT_111, v);
      CHECK(n_fb == 3);
      CHECK(v[0] == 0x000a000100040000ull && v[1] == 0x000a000600000000ull &&
            v[2] == 0x000a000900000000ull);

      /* 开关开 = 7 项：前 6 项不动，只追加 D3D11.1 一项；11.0 的两个接口
       * （0x000b000a、0x000b000b）不报：本驱动只实现 11.1 的设备函数表，11.0 表
       * 比它短 5 项、16 个槽的签名不同 [SDK: um/d3d10umddi.h 的
       * D3D11_1DDI_DEVICEFUNCS] */
      const unsigned n_on = SupportedDDIVersions(true, true, DDI_LIMIT_111, v);
      CHECK(n_on == 7);
      CHECK(v[0] == 0x000a000100040000ull && v[3] == 0x000a000200010000ull &&
            v[5] == 0x000a000a00000000ull);
      CHECK(v[6] == 0x000b000f00000000ull);
      CHECK((v[6] >> 32) == 0x000b000full);
      for (unsigned i = 0; i < n_on; i++) {
         CHECK((v[i] >> 32) != 0x000b000aull && (v[i] >> 32) != 0x000b000bull);
      }
      /* 开关开时的列表仍含起点的每一项（10.x 不被顶掉，运行时自己挑最高）：
       * v 此刻是开列表，前 n_off 项对另存的起点列表 v_off 逐项比 */
      for (unsigned i = 0; i < n_off; i++) {
         CHECK(v[i] == v_off[i]);
      }

      /* 18b'. 判定结果接到版本表。缺省开（含旧的打开写法）报开发板 dwm 那 9 项
 去掉 11.0 两项
       *       后的 7 项；三处关闭报 10.x 的 6 项；回退开关开着时是 10.0 的 3 项。 */
      {
         static const unsigned long long board_on[7] = {
            0x000a000100040000ull, 0x000a000600000000ull, 0x000a000900000000ull,
            0x000a000200010000ull, 0x000a000700000000ull, 0x000a000a00000000ull,
            0x000b000f00000000ull,
         };
         struct { D3D11SwitchSource src; unsigned want_n; } rows[] = {
            { EvaluateD3D11Switch(false, NULL, false, false, false), 7 },  /* 缺省 */
            { EvaluateD3D11Switch(false, "1", false, false, false), 7 },   /* 旧写法 env=1 */
            { EvaluateD3D11Switch(false, NULL, false, false, true), 7 },   /* 旧打开文件 */
            { EvaluateD3D11Switch(false, "0", false, false, false), 6 },   /* env=0 */
            { EvaluateD3D11Switch(false, NULL, true, false, false), 6 },   /* 固定路径关闭文件 */
            { EvaluateD3D11Switch(false, NULL, false, true, false), 6 },   /* DLL 同目录关闭文件 */
         };
         for (size_t r = 0; r < sizeof rows / sizeof rows[0]; r++) {
            unsigned long long got[14];
            const unsigned n = SupportedDDIVersions(
               true, D3D11SwitchIsOn(rows[r].src), DDI_LIMIT_111, got);
            CHECK(n == rows[r].want_n);
            for (unsigned i = 0; i < n && i < 7; i++) {
               CHECK(got[i] == board_on[i]);   /* 关时的 6 项就是开列表的前 6 项 */
            }
         }
         /* 回退开关开着：Adapter::fl101 为假，判定也为关，两者都只给 3 项 */
         const D3D11SwitchSource fb = EvaluateD3D11Switch(true, NULL, false, false, false);
         unsigned long long got_fb[14];
         CHECK(SupportedDDIVersions(false, D3D11SwitchIsOn(fb), DDI_LIMIT_111,
                                    got_fb) == 3);
         CHECK(got_fb[0] == board_on[0] && got_fb[1] == board_on[1] && got_fb[2] == board_on[2]);
      }
   }
}

static void
test_screen_kind(void)
{
   {
      /* 18e. 屏种类（ScreenKindFor）：RK_D3D10_SW 恰为 "1" 才是软件屏；同时
       *        RK_D3D10_FAKE_SCREEN 恰为 "pan10" 时按 pan10 仿真，能力按硬件回答 */
      CHECK(ScreenKindFor(NULL, NULL) == SCREEN_KIND_HARDWARE);
      CHECK(ScreenKindFor(NULL, "pan10") == SCREEN_KIND_HARDWARE);   /* 只设仿真不算 */
      CHECK(ScreenKindFor("0", NULL) == SCREEN_KIND_HARDWARE);
      CHECK(ScreenKindFor("", NULL) == SCREEN_KIND_HARDWARE);
      CHECK(ScreenKindFor("11", NULL) == SCREEN_KIND_HARDWARE);
      CHECK(ScreenKindFor("1 ", NULL) == SCREEN_KIND_HARDWARE);
      CHECK(ScreenKindFor("1", NULL) == SCREEN_KIND_SOFTWARE);
      CHECK(ScreenKindFor("1", "") == SCREEN_KIND_SOFTWARE);
      CHECK(ScreenKindFor("1", "pan1") == SCREEN_KIND_SOFTWARE);
      CHECK(ScreenKindFor("1", "pan10 ") == SCREEN_KIND_SOFTWARE);
      CHECK(ScreenKindFor("1", "PAN10") == SCREEN_KIND_SOFTWARE);
      CHECK(ScreenKindFor("1", "pan10") == SCREEN_KIND_PAN10_EMULATION);
      CHECK(ScreenKindAnswersAsHardware(SCREEN_KIND_HARDWARE));
      CHECK(ScreenKindAnswersAsHardware(SCREEN_KIND_PAN10_EMULATION));
      CHECK(!ScreenKindAnswersAsHardware(SCREEN_KIND_SOFTWARE));
      /* 类型 152：几何着色器模拟开着且屏按硬件回答才报 TRUE；软件屏即使
       * RK_GS 开着也回 FALSE（同类型 136）。 */
      CHECK(VpRtIndexFromAnyShaderSupported(true, SCREEN_KIND_HARDWARE));
      CHECK(VpRtIndexFromAnyShaderSupported(true, SCREEN_KIND_PAN10_EMULATION));
      CHECK(!VpRtIndexFromAnyShaderSupported(true, SCREEN_KIND_SOFTWARE));
      CHECK(!VpRtIndexFromAnyShaderSupported(false, SCREEN_KIND_HARDWARE));
      CHECK(!VpRtIndexFromAnyShaderSupported(false, SCREEN_KIND_SOFTWARE));
   }
}

static void
test_ddi_interface_pre11_1(void)
{
   {
      /* 18b''. CreateDevice 拒绝 11.1 之前的 11.x 接口（只实现 11.1 的表）：11.0
       *       （0x000b000a）、11.0_7（0x000b000b）与 11.1 RC（0x000b000e）拒；
       *       11.1（0x000b000f）与 WDDM 1.3 起的接口、10.x 接口照收 */
      CHECK(DdiInterfaceIsPre11_1(0x000b000au));
      CHECK(DdiInterfaceIsPre11_1(0x000b000bu));
      CHECK(DdiInterfaceIsPre11_1(0x000b000eu));
      CHECK(DdiInterfaceIsPre11_1(0x000b0000u));
      CHECK(!DdiInterfaceIsPre11_1(0x000b000fu));
      CHECK(!DdiInterfaceIsPre11_1(0x000b0010u));
      CHECK(!DdiInterfaceIsPre11_1(0x000b0027u));
      CHECK(!DdiInterfaceIsPre11_1(0x000a000au));
      CHECK(!DdiInterfaceIsPre11_1(0x000a0001u));
      CHECK(!DdiInterfaceIsPre11_1(0x000c0000u));
   }
}

static void
test_caps_answer_11_1(void)
{
   {
      /* 18c. 能力应答：把 D3D10_2DDICAPS_TYPE 的每个枚举值都传入一遍
       *      [SDK: um/d3d10umddi.h 的 D3D10_2DDICAPS_TYPE；头版本 25 时的全集（146/147 只在
       *      小于 6 的头里有，被 149/150 顶替）]，另传入空档（133、135）、比 128 小的
       *      旧值（0、127）、200 之后的（255）与极端值。开关关：一概不答（照现有
       *      做法回全 0）；开关开：只答 128/129/131/132/134/136/137 这七类。 */
      static const unsigned all_types[] = {
         128, 129, 130, 131, 132, 134, 136, 137, 143, 145,
         149, 150, 152, 153, 154, 155, 156, 157, 158, 200,
         0, 1, 127, 133, 135, 255, 256, 0x7fffffffu, 0xffffffffu,
      };
      unsigned words[D3D11_CAPS_MAX_WORDS];
      unsigned nwords;

      for (size_t i = 0; i < sizeof all_types / sizeof all_types[0]; i++) {
         const unsigned t = all_types[i];

         /* D3D11.1 接口开关关：全不答（含 128/129 这些 11.1 会答的类型） */
         CHECK(!D3D11CapsAnswer(t, false, false, words, &nwords));

         /* 接口开关开、最终最高档在 10_x：128/129/131/132/134/136/137 答，其余（含 130）不答 */
         const bool answered = D3D11CapsAnswer(t, true, false, words, &nwords);
         switch (t) {
         case 128:    /* 线程：开关开时报自由线程与命令列表构建版本 2（0x5；缺省开） */
            CHECK(answered && nwords == 1 && words[0] == 0x5u);
            break;
         case 129:    /* 着色器：最终最高档在 10_x 时全 0（不报双精度，也不暴露计算） */
            CHECK(answered && nwords == 1 && words[0] == 0);
            break;
         case 131:    /* 11.1 选项：逻辑运算与调试二进制 */
            CHECK(answered && nwords == 2 && words[0] == 1 && words[1] == 1);
            break;
         case 132:    /* 架构信息：分块渲染器 */
            CHECK(answered && nwords == 1 && words[0] == 1);
            break;
         case 134:    /* 最低精度：16 位 */
            CHECK(answered && nwords == 2 && words[0] == 2 && words[1] == 2);
            break;
         case 136:    /* WDDM 1.3 的 D3D11 选项：最终最高档在 10_x 时回 0（不报 Tier 1） */
            CHECK(answered && nwords == 1 && words[0] == 0);
            break;
         case 137:    /* WDDM 1.3 的标记：MARKER_TYPE_NONE（不支持时间戳标记） */
            CHECK(answered && nwords == 1 && words[0] == 0);
            break;
         default:
            CHECK(!answered);
            break;
         }
      }
      /* 类型常量与 SDK 枚举值一致（Adapter.cpp 另有 static_assert） */
      CHECK(CAPS_TYPE_THREADING == 128u && CAPS_TYPE_SHADER == 129u &&
            CAPS_TYPE_D3D11_OPTIONS == 131u && CAPS_TYPE_ARCHITECTURE_INFO == 132u &&
            CAPS_TYPE_SHADER_MIN_PRECISION == 134u && CAPS_TYPE_D3D11_OPTIONS1 == 136u &&
            CAPS_TYPE_MARKER == 137u);
      CHECK(D3D11_CAPS_MAX_WORDS == 2u);
   }
}

static void
test_caps_answer_wddm20(void)
{
   {
      /* 18d. WDDM 2.0 / 2.1 / 2.2 的新能力：143 可为 4/8 字节；类型 153 仅在空间
       * 足够时写 40；类型 155 在运行时询问时回 1（请求运行时着色器缓存），其余
       * 类型全零（154、156、157 是 2.1/2.2 的纹理布局与 swizzle 查询，本驱动回
       * 全 0：没有设备相关布局、不支持标准交错）。短缓冲与更大的结构都不应越过
       * 两个本地 DWORD；类型 156 在任何 DataSize 下都必须回答成功（运行时回错误
       * 码会把建设备判失败 0x887a0020）。 */
      {
         static const unsigned wddm20_types[] = {
            CAPS_TYPE_D3D11_OPTIONS2,
            CAPS_TYPE_MEMORY_ARCHITECTURE,
            CAPS_TYPE_TEXTURE_LAYOUT_SETS,
            CAPS_TYPE_TEXTURE_LAYOUT_OLD,
            CAPS_TYPE_TEXTURE_LAYOUT,
            CAPS_TYPE_SWIZZLE_PATTERN,
            CAPS_TYPE_WDDM20_RESERVED,
            CAPS_TYPE_D3D11_OPTIONS3,
            CAPS_TYPE_GPUVA_CAPS,
            CAPS_TYPE_TEXTURE_LAYOUT1,
            CAPS_TYPE_SHADERCACHE,
            CAPS_TYPE_TEXTURE_LAYOUT_2_2,
            CAPS_TYPE_SWIZZLE_PATTERN_2_2,
         };
         /* 0、3、4、8、12 是短缓冲与小结构；16 = sizeof(D3DWDDM2_2DDI_TEXTURE_
          * LAYOUT_CAPS)（类型 156 的应答结构，四个 32 位字段）；104 = sizeof(
          * D3DWDDM2_0DDI_SWIZZLE_PATTERN_DESC)（3×32 个 1 字节位项 + 8，类型 150），
          * 232 = sizeof(D3DWDDM2_2DDI_SWIZZLE_PATTERN_DESC)（7×32 个位项 + 2 个
          * UINT，类型 157），96 = sizeof(D3DWDDM2_0DDI_DEVICE_DEPENDENT_SWIZZLE_
          * LAYOUT_CAPS)（旧结构 3×32 个位项，类型 147）[SDK: um/d3d10umddi.h:
          * 7428-7431、:7482-7494、]；超过两个本地 DWORD 的按上限截。 */
         static const unsigned sizes[] = {0u, 3u, 4u, 8u, 12u, 16u, 96u, 104u, 232u};
         /* 电脑上 `-swdll` 的 2.6 设备实测：143、151、152、155 的 DataSize 是 4，
          * 156 是 16（`GetCaps: Type=… DataSize=…` 行）；两个值都在上面。 */

         for (size_t t = 0; t < sizeof wddm20_types / sizeof wddm20_types[0]; ++t) {
            for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; ++s) {
               unsigned words[WDDM20_CAPS_MAX_WORDS] = {0xffffffffu, 0xffffffffu};
               unsigned nwords = 0xffffffffu;
               const unsigned type = wddm20_types[t];
               const unsigned data_size = sizes[s];
               const bool answered = Wddm20CapsAnswer(type, data_size, true, true,
                                                      words, &nwords);
               CHECK(answered);

               unsigned expected_words = data_size / (unsigned)sizeof(unsigned);
               if (expected_words > WDDM20_CAPS_MAX_WORDS)
                  expected_words = WDDM20_CAPS_MAX_WORDS;
               if (type == CAPS_TYPE_GPUVA_CAPS)
                  expected_words = data_size >= sizeof(unsigned) ? 1u : 0u;
               CHECK(nwords == expected_words);
               if (type == CAPS_TYPE_GPUVA_CAPS && data_size >= sizeof(unsigned)) {
                  CHECK(words[0] == WDDM20_GPUVA_BITS_PER_RESOURCE);
                  CHECK(words[1] == 0u);
               } else if (type == CAPS_TYPE_MEMORY_ARCHITECTURE &&
                          data_size >= sizeof(unsigned)) {
                  /* 内存统一、缓存不一致：第一个字 UMA=1，第二个字
                   * CacheCoherent=0（DataSize 只放得下第一个字时只拷第一个）。 */
                  CHECK(words[0] == WDDM20_MEMORY_UMA);
                  CHECK(words[1] == WDDM20_MEMORY_CACHE_COHERENT);
               } else if (type == CAPS_TYPE_D3D11_OPTIONS3 &&
                          data_size >= sizeof(unsigned)) {
                  /* 类型 152 只有一个 BOOL：顶点、域、几何任一阶段写下标都可用
                   * （运行时判据见 VpRtIndexFromAnyShaderQueried）。 */
                  CHECK(words[0] == WDDM20_VP_RT_INDEX_FROM_ANY_SHADER);
                  CHECK(words[1] == 0u);
               } else if (type == CAPS_TYPE_SHADERCACHE &&
                          data_size >= sizeof(unsigned)) {
                  /* 类型 155 只有一个 BOOL：运行时询问时请求运行时着色器缓存
                   * （判据见 RuntimeShaderCacheQueried）。 */
                  CHECK(words[0] == WDDM22_RUNTIME_SHADER_CACHE);
                  CHECK(words[1] == 0u);
               } else {
                  CHECK(words[0] == 0u && words[1] == 0u);
               }
            }
         }

         /* 表外类型（142 空档、158 的 3.2 选项、200 的 D3D12 下降层文件名）不
          * 答：调用点保持 GetCaps 已清零的缓冲区并回 S_OK。 */
         unsigned words[WDDM20_CAPS_MAX_WORDS] = {0x12345678u, 0x87654321u};
         unsigned nwords = 9u;
         static const unsigned outside[] = {142u, 158u, 200u, 0u, 255u};
         for (size_t i = 0; i < sizeof outside / sizeof outside[0]; ++i) {
            CHECK(!Wddm20CapsAnswer(outside[i], 8u, true, true, words, &nwords));
            CHECK(nwords == 0u && words[0] == 0x12345678u &&
                  words[1] == 0x87654321u);
         }
         CHECK(CAPS_TYPE_D3D11_OPTIONS2 == 143u &&
               CAPS_TYPE_MEMORY_ARCHITECTURE == 145u &&
               CAPS_TYPE_TEXTURE_LAYOUT_SETS == 146u &&
               CAPS_TYPE_TEXTURE_LAYOUT_OLD == 147u &&
               CAPS_TYPE_TEXTURE_LAYOUT == 149u &&
               CAPS_TYPE_SWIZZLE_PATTERN == 150u &&
               CAPS_TYPE_WDDM20_RESERVED == 151u &&
               CAPS_TYPE_D3D11_OPTIONS3 == 152u && CAPS_TYPE_GPUVA_CAPS == 153u);
         CHECK(CAPS_TYPE_TEXTURE_LAYOUT1 == 154u &&
               CAPS_TYPE_SHADERCACHE == 155u &&
               CAPS_TYPE_TEXTURE_LAYOUT_2_2 == 156u &&
               CAPS_TYPE_SWIZZLE_PATTERN_2_2 == 157u);
         CHECK(WDDM20_GPUVA_BITS_PER_RESOURCE == 40u);
         CHECK(WDDM20_MEMORY_UMA == 1u && WDDM20_MEMORY_CACHE_COHERENT == 0u);
         CHECK(WDDM20_VP_RT_INDEX_FROM_ANY_SHADER == 1u);
         CHECK(WDDM22_RUNTIME_SHADER_CACHE == 1u);

         /* 128～158 与 200 逐个输入：两个纯函数的应答范围互不重叠。11.1 的
          * 七类（128/129/131/132/134/136/137）由 D3D11CapsAnswer 答，2.0 起的
          * 十三类（143/145/146/147/149/150/151/152/153/154/155/156/157）由
          * Wddm20CapsAnswer 答；其余空档与表外类型两边都不答，GetCaps 保持
          * 清零的缓冲区并回 S_OK（应答的 S_OK 在 Adapter.cpp 的调用点，单测
          * 核的是"不答"这一半）。 */
         for (unsigned t = 128u; t <= 158u; ++t) {
            unsigned words11[D3D11_CAPS_MAX_WORDS] = {0xdeadbeefu, 0xfeedfaceu};
            unsigned nwords11 = 7u;
            const bool a11 = D3D11CapsAnswer(t, true, false, words11, &nwords11);
            const bool want11 = t == 128u || t == 129u || t == 131u ||
                                t == 132u || t == 134u || t == 136u ||
                                t == 137u;
            CHECK(a11 == want11);

            unsigned words20[WDDM20_CAPS_MAX_WORDS] = {0xdeadbeefu, 0xfeedfaceu};
            unsigned nwords20 = 7u;
            const bool a20 = Wddm20CapsAnswer(t, 8u, true, true, words20, &nwords20);
            const bool want20 = t == CAPS_TYPE_D3D11_OPTIONS2 ||
                                t == CAPS_TYPE_MEMORY_ARCHITECTURE ||
                                t == CAPS_TYPE_TEXTURE_LAYOUT_SETS ||
                                t == CAPS_TYPE_TEXTURE_LAYOUT_OLD ||
                                t == CAPS_TYPE_TEXTURE_LAYOUT ||
                                t == CAPS_TYPE_SWIZZLE_PATTERN ||
                                t == CAPS_TYPE_WDDM20_RESERVED ||
                                t == CAPS_TYPE_D3D11_OPTIONS3 ||
                                t == CAPS_TYPE_GPUVA_CAPS ||
                                t == CAPS_TYPE_TEXTURE_LAYOUT1 ||
                                t == CAPS_TYPE_SHADERCACHE ||
                                t == CAPS_TYPE_TEXTURE_LAYOUT_2_2 ||
                                t == CAPS_TYPE_SWIZZLE_PATTERN_2_2;
            CHECK(a20 == want20);
            if (!a20) {
               CHECK(nwords20 == 0u && words20[0] == 0xdeadbeefu &&
                     words20[1] == 0xfeedfaceu);
            }
         }
         {
            unsigned words20[WDDM20_CAPS_MAX_WORDS] = {0xdeadbeefu, 0xfeedfaceu};
            unsigned nwords20 = 7u;
            CHECK(!Wddm20CapsAnswer(200u, 8u, true, true, words20, &nwords20));
            CHECK(nwords20 == 0u && words20[0] == 0xdeadbeefu &&
                  words20[1] == 0xfeedfaceu);
            CHECK(!D3D11CapsAnswer(200u, true, false, words20, &nwords20));
         }
      }
   }
}

static void
test_caps_answer_default_and_pipeline(void)
{
   {
   unsigned words[D3D11_CAPS_MAX_WORDS];
   unsigned nwords;
      /* 缺省开时 11.1 能力照"开关开"答（开发板 dwm 收到的原值
）；三处关闭与回退
       * 开关开着时一概不答 */
      {
         const D3D11SwitchSource def = EvaluateD3D11Switch(false, NULL, false, false, false);
         CHECK(D3D11CapsAnswer(131, D3D11SwitchIsOn(def), false, words, &nwords) &&
               nwords == 2 && words[0] == 1 && words[1] == 1);
         CHECK(D3D11CapsAnswer(134, D3D11SwitchIsOn(def), false, words, &nwords) &&
               nwords == 2 && words[0] == 2 && words[1] == 2);
         const D3D11SwitchSource offs[] = {
            EvaluateD3D11Switch(false, "0", false, false, false),
            EvaluateD3D11Switch(false, NULL, true, false, false),
            EvaluateD3D11Switch(false, NULL, false, true, false),
            EvaluateD3D11Switch(true, NULL, false, false, false),
         };
         for (size_t i = 0; i < sizeof offs / sizeof offs[0]; i++) {
            for (unsigned t = 128; t <= 137; t++) {
               if (t == 133 || t == 135)
                  continue;   /* 空档，本来就不答 */
               CHECK(!D3D11CapsAnswer(t, D3D11SwitchIsOn(offs[i]), false, words, &nwords));
            }
         }
      }

      /* 130 走 PipelineSupportCaps：值由回退开关与最终最高档定，最高档按第二十
       * 一节取 min(11_1, 关闭开关的上限, 预核结论)，测试开关只免预核（见第 32
       * 节的逐值表） */
      CHECK(PipelineSupportCaps(true, 1u) == 0x3u);
      CHECK(PipelineSupportCaps(false, 1u) == 0u);
   }
}

static void
test_cb_window(void)
{
   /* 19. 11.x 常量缓冲的窗口（文件头第九节）：pFirstConstant /
    *    pNumConstants 的单位是着色器常数（16 B），折成 pipe_constant_buffer 的
     *   buffer_offset / buffer_size。个数钳到剩余长度；偏移越界给空窗口并置
     *    out_of_range（调用点记原因日志）。缓冲尺寸取探针与 D3D11 的真实值：
     *    d3d11probe.c 的 d3d111_vs_cb1 用 64 槽 float4（1024 B）按 first=16/num=16
     *    绑定；D3D11 常量
     *    缓冲上限 4096 常数（64 KiB）。 */
   {
      /* 没绑缓冲：空窗口，不算越界（10.x 路径同值） */
      CbWindow w = CbWindowFor(false, 0, false, 0, false, 0);
      CHECK(w.offset == 0 && w.size == 0 && !w.out_of_range);

      /* 两样都不给 = 10.x 语义（整个缓冲），开关关的 10.x 路径走的就是这组值 */
      w = CbWindowFor(true, 1024, false, 0, false, 0);
      CHECK(w.offset == 0 && w.size == 1024 && !w.out_of_range);

      /* 偏移 0：first=0 与没给 first 同值；个数给多少是多少 */
      w = CbWindowFor(true, 1024, true, 0, true, 16);
      CHECK(w.offset == 0 && w.size == 256 && !w.out_of_range);

      /* 偏移非 0：探针 d3d111_vs_cb1 的实际绑定（first=16 num=16，1024 B 缓冲） */
      w = CbWindowFor(true, 1024, true, 16, true, 16);
      CHECK(w.offset == 256 && w.size == 256 && !w.out_of_range);

      /* 只给偏移不给个数：剩余整段 */
      w = CbWindowFor(true, 1024, true, 16, false, 0);
      CHECK(w.offset == 256 && w.size == 768 && !w.out_of_range);

      /* 只给个数不给偏移：从头数 */
      w = CbWindowFor(true, 1024, false, 0, true, 16);
      CHECK(w.offset == 0 && w.size == 256 && !w.out_of_range);

      /* 个数 0：空窗口，不算越界 */
      w = CbWindowFor(true, 1024, true, 16, true, 0);
      CHECK(w.offset == 256 && w.size == 0 && !w.out_of_range);

      /* 个数上限：D3D11 常量缓冲最大 4096 常数（64 KiB），整个缓冲装得下 */
      w = CbWindowFor(true, 4096 * 16, false, 0, true, 4096);
      CHECK(w.offset == 0 && w.size == 4096 * 16 && !w.out_of_range);

      /* 个数超过剩余长度：钳到剩余（first=48 num=17，末尾只剩 16 常数） */
      w = CbWindowFor(true, 1024, true, 48, true, 17);
      CHECK(w.offset == 768 && w.size == 256 && !w.out_of_range);

      /* 正好贴到缓冲末尾：不算越界 */
      w = CbWindowFor(true, 1024, true, 48, true, 16);
      CHECK(w.offset == 768 && w.size == 256 && !w.out_of_range);

      /* 偏移越界：first 起在缓冲末尾之外（= 末尾或再往后），空窗口并置位 */
      w = CbWindowFor(true, 1024, true, 64, true, 16);
      CHECK(w.offset == 0 && w.size == 0 && w.out_of_range);
      w = CbWindowFor(true, 1024, true, 65, true, 16);
      CHECK(w.size == 0 && w.out_of_range);

      /* 越界还要算得了撑爆 32 位的乘法：0x10000000 常数 × 16 = 2^32，先乘完
       * 再比会把偏移折回 0、误当整个缓冲——内部按 64 位算 */
      w = CbWindowFor(true, 1024, true, 0x10000000u, true, 16);
      CHECK(w.size == 0 && w.out_of_range);
      w = CbWindowFor(true, 4096 * 16, true, 0xffffffffu, false, 0);
      CHECK(w.size == 0 && w.out_of_range);

      /* 非 16 常数倍的值：运行时在 API 层把这类调用整个丢掉（探针实测，
       * graphics-probes README），DDI 侧照算不依赖那条规则 */
      w = CbWindowFor(true, 1024, true, 4, true, 1);
      CHECK(w.offset == 64 && w.size == 16 && !w.out_of_range);

      /* 常数 = 16 B 的字面量对齐（Shader.cpp 与 panfrost 的对齐要求都靠它） */
      CHECK(CB_CONSTANT_BYTES == 16u);
   }
}

static void
test_dxgi_table_version(void)
{
   /* 20. DXGI 基础函数表的版本（文件头第十节）：按表版本填 1.0～1.3。
    *     DxgiTableFor 是 WDK 判版本宏（IS_DXGI1_x_BASE_FUNCTIONS）的逐条转写，
    *     与真实宏同判在 DxgiFns.cpp 用 static_assert 核；这里测纯函数本身的
    *     代表点。Version 低 16 位是运行时产品版本——开发板 dwm 实测 0x177a
     *    （开发板实测，DxgiFns.cpp 的注释同值）。 */
   {
      /* 1.0：10.1 接口、Version 低 16 位 < 6009（GetSupportedVersions 报的低
       * 32 位 0x00010000 就是这种）；11.x 接口 < 9 同样只有 1.0 的 7 项 */
      CHECK(DxgiTableFor(0x000a0002, 0x00010000) == DXGI_TABLE_1_0);
      CHECK(DxgiTableFor(0x000b000a, 0x00020000) == DXGI_TABLE_1_0);

      /* 1.1（8 项，多 pfnResolveSharedResource）：10.x 接口看产品版本 ≥ 6009
       *（开发板 dwm 的 0x177a）；11.x 看 ≥ 9 */
      CHECK(DxgiTableFor(0x000a0002, 0x0001177a) == DXGI_TABLE_1_1);
      CHECK(DxgiTableFor(0x000a0002, 0x00011779) == DXGI_TABLE_1_1);
      CHECK(DxgiTableFor(0x000b000a, 0x0001177a) == DXGI_TABLE_1_1);
      /* 11.0_7：Version 低 16 位恰好贴线 9 也算 1.1（0x00020001 的低 16 位是
       * 1，按宏是 1.0——11.x 的判据看的是 Version 低 16 位，不是 build） */
      CHECK(DxgiTableFor(0x000b000b, 0x00020009) == DXGI_TABLE_1_1);
      CHECK(DxgiTableFor(0x000b000b, 0x00020001) == DXGI_TABLE_1_0);

      /* 1.2（15 项，多 Blt1 / 让出与收回 / 多平面叠加四槽）：判的是接口本身
       * 的 minor ≥ 14（11.1 RC 起），与 Version 无关——11.1 接口退化 Version
       * 也是 1.2；11.0（minor 10/11）到不了 */
      CHECK(DxgiTableFor(0x000b000e, 0x0001177a) == DXGI_TABLE_1_2);
      CHECK(DxgiTableFor(0x000b000f, 0x00000000) == DXGI_TABLE_1_2);
      CHECK(DxgiTableFor(0x000b000f, 0x0001177a) == DXGI_TABLE_1_2);
      CHECK(DxgiTableFor(0x000b000a, 0x0001177a) == DXGI_TABLE_1_1);

      /* 1.3（18 项，多 Present1 / CheckPresentDurationSupport）：接口 ≥ WDDM
       * 1.3（0x000b0010）才到，一直到 2.0 的前一档（0x000b001f）都是 1.3；
       * 更高 major 一样 */
      CHECK(DxgiTableFor(0x000b0010, 0x00010000) == DXGI_TABLE_1_3);
      CHECK(DxgiTableFor(0x000b001f, 0x00010000) == DXGI_TABLE_1_3);

      /* 1.4（21 项，多 TrimResidencySet / 叠加颜色空间核对 /
       * PresentMultiplaneOverlay1）：接口 ≥ WDDM 2.0（0x000b0020）、不到
       * 2.1（0x000b0022）。2.1 接口的 minor 是 34（0x22）、2.0 的 minor 是 32
       * （0x20）[SDK: um/d3d10umddi.h]。 */
      CHECK(DxgiTableFor(0x000b0020, 0x00010000) == DXGI_TABLE_1_4);
      CHECK(DxgiTableFor(0x000b0021, 0x00010000) == DXGI_TABLE_1_4);

      /* 1.5（22 项，让出槽换 OfferResources1、尾部加 ReclaimResources1）：
       * 接口 ≥ WDDM 2.1（0x000b0022），到 2.2（0x000b0023）且 Version 高 16 位
       * 小于 5 为止。 */
      CHECK(DxgiTableFor(0x000b0022, 0x00000000) == DXGI_TABLE_1_5);
      CHECK(DxgiTableFor(0x000b0022, 0x0001177a) == DXGI_TABLE_1_5);
      CHECK(DxgiTableFor(0x000b0022, 0xffff0000) == DXGI_TABLE_1_5);   /* 2.1 不看 Version */
      CHECK(DxgiTableFor(0x000b0023, 0x00020005) == DXGI_TABLE_1_5);
      CHECK(DxgiTableFor(0x000b0023, 0x00040000) == DXGI_TABLE_1_5);

      /* 1.6.1（22 项，与 1.5 同序，Present1 与 PresentMultiplaneOverlay1 带旋转
       * 提示）：IS_DXGI1_6_1_BASE_FUNCTIONS 的原文——接口大于 2.2，或等于 2.2 且
       * Version 高 16 位 ≥ 5 [SDK: um/d3d10umddi.h]。开发板实测的缺省
       * 2.6 接口 0x000b0027 是这一档。 */
      CHECK(DxgiTableFor(0x000b0023, 0x00050000) == DXGI_TABLE_1_6_1);
      CHECK(DxgiTableFor(0x000b0023, 0x0005177a) == DXGI_TABLE_1_6_1);
      CHECK(DxgiTableFor(0x000b0024, 0x00000000) == DXGI_TABLE_1_6_1);
      CHECK(DxgiTableFor(0x000b0027, 0x00020004) == DXGI_TABLE_1_6_1);
      CHECK(DxgiTableFor(0x000b0027, 0x00040000) == DXGI_TABLE_1_6_1);
      CHECK(DxgiTableFor(0x000c0000, 0x00000000) == DXGI_TABLE_1_6_1);

      /* 表项数与 dxgiddi.h 的六张表一致（结构体侧另有 DxgiFns.cpp 的
       * static_assert 按成员逐个核） */
      CHECK(DXGI_TABLE_ITEMS_1_0 == 7 && DXGI_TABLE_ITEMS_1_1 == 8 &&
            DXGI_TABLE_ITEMS_1_2 == 15 && DXGI_TABLE_ITEMS_1_3 == 18 &&
            DXGI_TABLE_ITEMS_1_4 == 21 && DXGI_TABLE_ITEMS_1_5 == 22 &&
            DXGI_TABLE_ITEMS_1_6_1 == 22);

      /* 日志行的表版本串六档都给得出；1.0 与 1.1 的表版本串与预期逐字相同
       *（"1.0"、"1.1 (pfnResolveSharedResource filled)"；开关关时按日志逐行相同判断） */
      for (int v = DXGI_TABLE_1_0; v <= DXGI_TABLE_1_6_1; v++) {
         CHECK(DxgiTableName((DxgiTableVersion)v) != NULL);
         CHECK(strcmp(DxgiTableName((DxgiTableVersion)v), "?") != 0);
      }
      CHECK(strcmp(DxgiTableName(DXGI_TABLE_1_0), "1.0") == 0);
      CHECK(strcmp(DxgiTableName(DXGI_TABLE_1_1),
                   "1.1 (pfnResolveSharedResource filled)") == 0);
      /* CreateDevice 行的判据是 "DXGI base table 1.4" / "1.5" 开头 */
      CHECK(strncmp(DxgiTableName(DXGI_TABLE_1_4), "1.4", 3) == 0);
      CHECK(strncmp(DxgiTableName(DXGI_TABLE_1_5), "1.5", 3) == 0);
      CHECK(strncmp(DxgiTableName(DXGI_TABLE_1_6_1), "1.6.1", 5) == 0);
      CHECK(strncmp(DxgiTableName(DXGI_TABLE_1_2), "1.2", 3) == 0);

      /* 让出与收回未接时的应答：DxgiFns.cpp 的 _OfferResources
       * / _ReclaimResources 照 UmdPolicy.h 的纯函数回——参数给了回 S_OK、
       * pDiscarded 逐个 FALSE（没让出过就没有内容被丢弃），参数没给回
       * E_INVALIDARG。写死的回执值与真实宏同判在 DxgiFns.cpp 用
       * static_assert，这里核值本身（单测不要 WDK 头）。这两个入口的边界
       * 按 SDK 头传入，尚未在开发板上验证 [SDK: um/dxgiddi.h 的 DXGI_DDI_BASE_FUNCTIONS]：
       * Resources 0（空数组）、1、多个（pDiscarded 按 Resources 个数给，
       * 越界下标不该发生、同 FALSE），Offer 的 Priority 不影响应答。 */
      CHECK(DXGI_REPLY_S_OK == 0);
      CHECK(DXGI_REPLY_E_INVALIDARG == (long)0x80070057);
      CHECK(DxgiOfferReclaimReplyFor(true) == DXGI_REPLY_S_OK);
      CHECK(DxgiOfferReclaimReplyFor(false) == DXGI_REPLY_E_INVALIDARG);
      for (unsigned r = 0; r <= 4; ++r) {
         for (unsigned i = 0; i <= r; ++i) {   /* 越界一项也核：同 FALSE */
            CHECK(!DxgiReclaimDiscardedFor(i, r));
         }
      }
   }
}

static void
test_forced_sample_count(void)
{
   /* 21. 11.1 光栅状态的强制采样数（文件头第十一节）：合法值按功能规范 3.5.6.1
    *     节是 0、1、4、8、16，2 与其余值拒；软件屏上大于 1 拒。不为 0 又绑 DSV
    *     或开深度测试是未定义的组合。SDK 的 D3D11_1_DDI_RASTERIZER_DESC 结构没有
    *     列取值 [SDK: um/d3d10umddi.h]，边界按 0～17 逐值传入，另传入 0xFFFFFFFF。 */
   {
      /* panfrost 屏：规范的五个取值收下，逐个核判定 */
      CHECK(ForcedSampleCountVerdictFor(0, false) == FSC_ACCEPT);
      CHECK(ForcedSampleCountVerdictFor(1, false) == FSC_ACCEPT_FORCED);
      CHECK(ForcedSampleCountVerdictFor(4, false) == FSC_ACCEPT_FORCED);
      CHECK(ForcedSampleCountVerdictFor(8, false) == FSC_ACCEPT_FORCED);
      CHECK(ForcedSampleCountVerdictFor(16, false) == FSC_ACCEPT_FORCED);
      /* 2 不是规范的取值；WARP 对 2 回 0x80070057
       * （rk3588gpu-win/docs/d3d11/validation/probe-fl/reference.md） */
      CHECK(ForcedSampleCountVerdictFor(2, false) == FSC_REJECT);
      CHECK(ForcedSampleCountVerdictFor(2, true) == FSC_REJECT);

      /* 0～17 逐值：只有 0、1、4、8、16 收 */
      for (unsigned v = 0; v <= 17; ++v) {
         const ForcedSampleCountVerdict got = ForcedSampleCountVerdictFor(v, false);
         const bool accepted = v == 0 || v == 1 || v == 4 || v == 8 || v == 16;
         CHECK((got != FSC_REJECT) == accepted);
      }
      CHECK(ForcedSampleCountVerdictFor(0xffffffffu, false) == FSC_REJECT);
      /* 大于 16 的值（运行时不该送）同样拒 */
      CHECK(ForcedSampleCountVerdictFor(32, false) == FSC_REJECT);
      CHECK(ForcedSampleCountVerdictFor(0x7fffffffu, false) == FSC_REJECT);

      /* 开发板 dwm 建光栅状态实际送的值：1，拒绝时 dwm 崩溃重启
       * 两种屏都收。 */
      const unsigned dwm_fsc = 1;
      CHECK(ForcedSampleCountVerdictFor(dwm_fsc, false) == FSC_ACCEPT_FORCED);
      CHECK(ForcedSampleCountVerdictFor(dwm_fsc, true) == FSC_ACCEPT_FORCED);

      /* 软件屏（softpipe / llvmpipe）：没有 panfrost 的强制采样数入口，
       * 0 与 1 收，大于 1 一律拒。 */
      CHECK(ForcedSampleCountVerdictFor(0, true) == FSC_ACCEPT);
      for (unsigned v = 2; v <= 17; ++v)
         CHECK(ForcedSampleCountVerdictFor(v, true) == FSC_REJECT);
      CHECK(ForcedSampleCountVerdictFor(0xffffffffu, true) == FSC_REJECT);

      /* constexpr：编译期可用（与 DxgiTableFor 同口径） */
      static_assert(ForcedSampleCountVerdictFor(1, false) == FSC_ACCEPT_FORCED,
                    "ForcedSampleCount=1 must be accepted");
      static_assert(ForcedSampleCountVerdictFor(2, false) == FSC_REJECT,
                    "ForcedSampleCount=2 is not a valid value");
      static_assert(ForcedSampleCountVerdictFor(16, false) == FSC_ACCEPT_FORCED,
                    "ForcedSampleCount=16 must be accepted on a panfrost screen");
      static_assert(ForcedSampleCountVerdictFor(16, true) == FSC_REJECT,
                    "ForcedSampleCount=16 must be rejected on a software screen");

      /* 与深度模板状态的组合：不为 0 时绑了深度模板视图或开了深度测试都是规格
       * 未定义的组合，四组输入的每一种都核；取值 0 无论绑什么都不算冲突。 */
      for (unsigned v = 0; v <= 17; ++v) {
         for (int dsv = 0; dsv <= 1; ++dsv) {
            for (int depth = 0; depth <= 1; ++depth) {
               const bool want = v != 0 && (dsv || depth);
               CHECK(ForceSampleCountDepthConflictFor(v, dsv != 0, depth != 0) == want);
            }
         }
      }
      CHECK(ForceSampleCountDepthConflictFor(0xffffffffu, true, true));
      CHECK(ForceSampleCountDepthConflictFor(0xffffffffu, false, false) == false);

      /* 开发板 dwm 送的 1：没有深度模板视图、深度测试关，不冲突；同一个取值绑了
       * DSV 就冲突。 */
      CHECK(ForceSampleCountDepthConflictFor(dwm_fsc, false, false) == false);
      CHECK(ForceSampleCountDepthConflictFor(dwm_fsc, true, false));

      static_assert(!ForceSampleCountDepthConflictFor(0, true, true),
                    "ForcedSampleCount=0 is never the undefined combination");
      static_assert(ForceSampleCountDepthConflictFor(1, true, false),
                    "ForcedSampleCount=1 with a depth-stencil view is undefined");
      static_assert(ForceSampleCountDepthConflictFor(16, false, true),
                    "ForcedSampleCount=16 with depth testing is undefined");

      /* 绑哪一份光栅变体。开发板实测的三项探针输入：tir_cov 与 uavonly_fsc 是
       * 强制采样数 4、帧缓冲 1 个采样（无附件时帧缓冲采样数取强制采样数，见下面
       * NoAttachmentSamplesFor）；fsc1_msaa 是强制采样数 1、4 倍目标，按功能规范
       * 3.5.6.2 节 SampleMask 要生效，用多重采样变体。dwm 送的 1 配单采样目标仍用
       * 单采样变体。采样数 0 与未列出的强制采样数（3、7、32、0xFFFFFFFF）各传入
       * 一遍。 */
      CHECK(!RasterizerUsesMultisampleVariant(0, 1));
      CHECK(RasterizerUsesMultisampleVariant(0, 4));
      CHECK(!RasterizerUsesMultisampleVariant(dwm_fsc, 1));
      CHECK(RasterizerUsesMultisampleVariant(1, 4));      /* fsc1_msaa */
      CHECK(RasterizerUsesMultisampleVariant(4, 1));      /* tir_cov */
      CHECK(RasterizerUsesMultisampleVariant(4, 4));      /* uavonly_fsc 无附件 */
      CHECK(RasterizerUsesMultisampleVariant(8, 1));
      CHECK(RasterizerUsesMultisampleVariant(16, 1));
      CHECK(!RasterizerUsesMultisampleVariant(1, 0));
      CHECK(!RasterizerUsesMultisampleVariant(0, 0));
      CHECK(RasterizerUsesMultisampleVariant(3, 1));
      CHECK(RasterizerUsesMultisampleVariant(7, 0));
      CHECK(RasterizerUsesMultisampleVariant(32, 1));
      CHECK(RasterizerUsesMultisampleVariant(0xffffffffu, 1));
      static_assert(RasterizerUsesMultisampleVariant(4, 1),
                    "ForcedSampleCount=4 on a single-sample target uses the multisample variant");
      static_assert(RasterizerUsesMultisampleVariant(1, 4),
                    "ForcedSampleCount=1 on a 4x target uses the multisample variant");
      static_assert(!RasterizerUsesMultisampleVariant(1, 1),
                    "ForcedSampleCount=1 on a single-sample target stays on the original variant");

      /* 无附件帧缓冲的采样数（功能规范 3.5.6.4 节）：0 与 1 都是单采样，4、8、16
       * 原样。uavonly_fsc 的 0 一档与 4 一档是开发板实测的两组输入。 */
      CHECK(NoAttachmentSamplesFor(0) == 1u);
      CHECK(NoAttachmentSamplesFor(1) == 1u);
      CHECK(NoAttachmentSamplesFor(4) == 4u);
      CHECK(NoAttachmentSamplesFor(8) == 8u);
      CHECK(NoAttachmentSamplesFor(16) == 16u);
      for (unsigned v = 0; v <= 17; ++v) {
         if (ForcedSampleCountVerdictFor(v, false) == FSC_REJECT)
            continue;
         CHECK(NoAttachmentSamplesFor(v) == (v > 1 ? v : 1u));
      }
      static_assert(NoAttachmentSamplesFor(0) == 1u,
                    "a no-attachment framebuffer without forced samples is single-sampled");

      /* 无附件帧缓冲的宽高按等级取最大渲染目标尺寸，各等级都非零。等级 0～8 与
       * 表外的 9、31 逐值；开发板上建过的两档是缺省的 10_1（1）与开关下的
       * 11_1（3）。 */
      static const unsigned extent_want[9] = {
         8192u, 8192u, 16384u, 16384u, 2048u, 2048u, 4096u, 16384u, 16384u,
      };
      for (unsigned level = 0; level < 9; ++level)
         CHECK(NoAttachmentFramebufferExtentFor(level) == extent_want[level]);
      CHECK(NoAttachmentFramebufferExtentFor(9u) == 8192u);
      CHECK(NoAttachmentFramebufferExtentFor(31u) == 8192u);
      CHECK(NoAttachmentFramebufferExtentFor(1u) == 8192u);
      CHECK(NoAttachmentFramebufferExtentFor(3u) == 16384u);
      static_assert(NoAttachmentFramebufferExtentFor(1u) != 0u,
                    "10_1 no-attachment framebuffers are not 0x0");

      /* 软件屏上做不到的两种光栅化（只写日志）。开发板对照的电脑软件屏：uavonly_fsc 的 0 一档读回全 0
       * （无附件且绑了 UAV，覆盖系统值是 0）；只解开渲染目标（UAV 也空）不拒绝，
       * 否则收尾解绑会拆设备。fsc1_msaa 建 4 倍目标时回 0x8007000e
       * （softpipe 不收 sample_count>1）。10_x 的空帧缓冲不在这条拒绝里。
       * 采样数 0、2、3、7、32 与颜色附件数 0、8 各输入一遍。 */
      CHECK(SoftwareRasterRejectFor(false, true, 0, false, 1, true) == SW_RASTER_OK);
      CHECK(SoftwareRasterRejectFor(false, true, 1, false, 4, false) == SW_RASTER_OK);
      CHECK(SoftwareRasterRejectFor(true, false, 0, false, 1, true) == SW_RASTER_OK);
      CHECK(SoftwareRasterRejectFor(true, true, 0, false, 0, false) == SW_RASTER_OK);
      CHECK(SoftwareRasterRejectFor(true, true, 0, false, 1, false) == SW_RASTER_OK);
      CHECK(SoftwareRasterRejectFor(true, true, 0, false, 0, true) == SW_RASTER_NO_ATTACHMENT);
      CHECK(SoftwareRasterRejectFor(true, true, 0, false, 1, true) == SW_RASTER_NO_ATTACHMENT);
      CHECK(SoftwareRasterRejectFor(true, true, 1, false, 1, true) == SW_RASTER_OK);
      CHECK(SoftwareRasterRejectFor(true, true, 0, true, 1, true) == SW_RASTER_OK);
      CHECK(SoftwareRasterRejectFor(true, true, 1, false, 4, false) == SW_RASTER_MULTISAMPLE);
      CHECK(SoftwareRasterRejectFor(true, true, 0, false, 4, true) == SW_RASTER_MULTISAMPLE);
      CHECK(SoftwareRasterRejectFor(true, true, 8, true, 2, false) == SW_RASTER_MULTISAMPLE);
      CHECK(SoftwareRasterRejectFor(true, true, 8, false, 3, true) == SW_RASTER_MULTISAMPLE);
      CHECK(SoftwareRasterRejectFor(true, true, 0, false, 7, true) == SW_RASTER_MULTISAMPLE);
      CHECK(SoftwareRasterRejectFor(true, false, 1, false, 32, false) == SW_RASTER_MULTISAMPLE);
      CHECK(SoftwareRasterRejectFor(true, true, 8, false, 0, true) == SW_RASTER_OK);
      static_assert(SoftwareRasterRejectFor(true, true, 0, false, 1, true) ==
                       SW_RASTER_NO_ATTACHMENT,
                    "a software screen rejects UAV-only rendering with no attachment");
      static_assert(SoftwareRasterRejectFor(true, true, 0, false, 1, false) ==
                       SW_RASTER_OK,
                    "unbinding render targets on a software screen is not a rejection");
      static_assert(SoftwareRasterRejectFor(true, true, 1, false, 4, false) ==
                       SW_RASTER_MULTISAMPLE,
                    "a software screen rejects a 4x framebuffer");
   }
}

static void
test_present_gpu_copy_route(void)
{
   /* 22. BitBlt 模型交换链的 GPU 交帧（文件头第十二节）：六项条件逐项传入、
    *     第一个不满足的原因、关闭开关三处的次序、拷贝程序没建好时不选；另传入开发板
    *     应用 BitBlt 窗口（0x8/0xa0）、dwm 的无窗口 Blt 帧（Flags=0x1、src=0x2/0xa8）
    *     与 Flip 帧（不读开关）。 */
   {
      /* 源标志的认法：开发板应用 BitBlt 窗口 0x8/0xa0；dwm 的共享面 0x2/0xa8、
       * flip 模型 / 合成交换链 0x20002/0xa8、不带 BIND_PRESENT 的都不是 */
      CHECK(IsBltModelBuffer(0x8u, 0xa0u));
      CHECK(!IsBltModelBuffer(0x2u, 0xa8u));
      CHECK(!IsBltModelBuffer(0x20002u, 0xa8u));
      CHECK(!IsBltModelBuffer(0x8u, 0x20u));

      /* 六项全满足：选 GPU 交帧（path 串与预期 `gpu_copy_present_cb` 逐字相同） */
      {
         PresentRouteDecision d = Decide(GpuInputs());
         CHECK(d.route == PRESENT_ROUTE_GPU_COPY_CB);
         CHECK(d.reason == PRESENT_GPU_OK);
         CHECK(strcmp(PresentRouteName(d.route), "gpu_copy_present_cb") == 0);
      }

      /* 逐项不满足：落 GDI 读回，reason 是第一个不满足的条件 */
      {
         RouteCase in = GpuInputs();
         in.blt_model_src = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_NOT_BLT_MODEL);
      }
      {
         RouteCase in = GpuInputs();
         in.has_window = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_NO_WINDOW);
      }
      {
         RouteCase in = GpuInputs();
         in.client_size_match = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_CLIENT_SIZE);
      }
      {
         RouteCase in = GpuInputs();
         in.format_ok = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_FORMAT);
      }
      {
         RouteCase in = GpuInputs();
         in.gpu_switch_on = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_SWITCH);
      }
      /* 拷贝程序没建成或登记失败（d3d10umd_present_kit 回 NULL）：不选新路线 */
      {
         RouteCase in = GpuInputs();
         in.kit_ready = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_KIT);
      }

      /* 次序：后面的条件为真或为假都不越过前面的；全部满足才选 */
      {
         RouteCase in = GpuInputs();
         in.has_window = false;
         in.client_size_match = false;
         in.format_ok = false;
         in.gpu_switch_on = false;
         in.kit_ready = false;
         CHECK(Decide(in).reason == PRESENT_GPU_REASON_NO_WINDOW);
         in = GpuInputs();
         in.client_size_match = false;
         in.format_ok = false;
         in.gpu_switch_on = false;
         in.kit_ready = false;
         CHECK(Decide(in).reason == PRESENT_GPU_REASON_CLIENT_SIZE);
         in = GpuInputs();
         in.format_ok = false;
         in.gpu_switch_on = false;
         in.kit_ready = false;
         CHECK(Decide(in).reason == PRESENT_GPU_REASON_FORMAT);
         in = GpuInputs();
         in.gpu_switch_on = false;
         in.kit_ready = false;
         CHECK(Decide(in).reason == PRESENT_GPU_REASON_SWITCH);
      }
   }
}

static void
test_present_gpu_switch_and_reasons(void)
{
   {
      /* 关闭开关的判定：环境变量 → 固定路径 → DLL 同目录，前面的赢；只有恰好 "0"
       * 算关，写错的值按缺省开 */
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, NULL, false, false) == SWITCH_SOURCE_DEFAULT);
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, "1", false, false) == SWITCH_SOURCE_DEFAULT);
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, "", false, false) == SWITCH_SOURCE_DEFAULT);
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, "00", false, false) == SWITCH_SOURCE_DEFAULT);
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, "0 ", false, false) == SWITCH_SOURCE_DEFAULT);
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, "0", false, false) == SWITCH_SOURCE_ENV);
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, "0", true, true) == SWITCH_SOURCE_ENV);
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, NULL, true, false) == SWITCH_SOURCE_FIXED_FILE);
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, "1", true, true) == SWITCH_SOURCE_FIXED_FILE);
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, NULL, false, true) == SWITCH_SOURCE_DLL_FILE);
      CHECK(ProcessSwitchOn(BLTGPU_SWITCH, SWITCH_SOURCE_DEFAULT));
      CHECK(!ProcessSwitchOn(BLTGPU_SWITCH, SWITCH_SOURCE_ENV));
      CHECK(!ProcessSwitchOn(BLTGPU_SWITCH, SWITCH_SOURCE_FIXED_FILE));
      CHECK(!ProcessSwitchOn(BLTGPU_SWITCH, SWITCH_SOURCE_DLL_FILE));
      CHECK(strcmp(D3D10UMD_BLTGPU_SWITCH_ENV, "RK_UMD_BLTGPU") == 0);
      CHECK(strcmp(D3D10UMD_BLTGPU_OFF_SWITCH_PATH,
                   "C:\\rock5t\\rk_umd_bltgpu_off.txt") == 0);
      CHECK(strcmp(D3D10UMD_BLTGPU_OFF_SWITCH_NAME, "rk_umd_bltgpu_off.txt") == 0);

      /* 开关只在可能走 GPU 交帧的帧上读：BitBlt 模型、无目的、非 Flip、硬件档 */
      {
         unsigned asked = 0;
         RouteCase in = GpuInputs();
         Decide(in, &asked);
         CHECK(asked == (ASK_WINDOW | ASK_SIZE | ASK_FORMAT | ASK_AFBC | ASK_SWITCH | ASK_KIT));
         in.flip = true;                        /* Flip 帧不读 */
         Decide(in, &asked);
         CHECK(asked == 0);
         in = GpuInputs();
         in.has_dst = true;
         Decide(in, &asked);
         CHECK(asked == 0);
         in = GpuInputs();
         in.blt_model_src = false;
         Decide(in, &asked);
         CHECK(asked == 0);
         in = GpuInputs();
         in.hw = false;
         Decide(in, &asked);
         CHECK(asked == 0);
         /* 窗口、尺寸、格式任一不满足就不读开关、不建拷贝程序 */
         in = GpuInputs();
         in.client_size_match = false;
         Decide(in, &asked);
         CHECK((asked & (ASK_SWITCH | ASK_KIT)) == 0);
         /* 开关关着时不建拷贝程序 */
         in = GpuInputs();
         in.gpu_switch_on = false;
         Decide(in, &asked);
         CHECK((asked & ASK_SWITCH) != 0 && (asked & ASK_KIT) == 0);
      }

      /* 源是 AFBC（格式在接的族里）：改走中转（第 56 节），不再落 GDI 读回；格式不符
       * （又换算不了）先于它；中转同样要开关开着、拷贝程序就绪，原因照写那两项 */
      {
         RouteCase in = GpuInputs();
         in.src_afbc = true;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_RESOLVE_CB);
         CHECK(d.reason == PRESENT_GPU_OK);
         CHECK(d.stage == PRESENT_STAGE_AFBC);
         in.format_ok = false;
         CHECK(Decide(in).reason == PRESENT_GPU_REASON_FORMAT);
         in = GpuInputs();
         in.src_afbc = true;
         in.gpu_switch_on = false;
         in.kit_ready = false;
         CHECK(Decide(in).route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(Decide(in).reason == PRESENT_GPU_REASON_SWITCH);
         in.gpu_switch_on = true;
         CHECK(Decide(in).reason == PRESENT_GPU_REASON_KIT);
         /* 直接交帧的帧不走中转 */
         CHECK(Decide(GpuInputs()).stage == PRESENT_STAGE_NONE);
      }

      /* 开发板原值：dwm 的无窗口 Blt 帧（Flags=0x1、src=0x2/0xa8）路线不变（GDI
       * 读回）；源是共享面，所以先按"不是 BitBlt 模型后备缓冲"落回。
 */
      {
         RouteCase in = BaseInputs();
         in.has_window = false;
         in.flip = false;
         in.flipmodel_src = IsFlipModelBuffer(0x2u, 0xa8u);
         in.blt_model_src = IsBltModelBuffer(0x2u, 0xa8u);
         in.client_size_match = false;
         in.format_ok = false;
         in.gpu_switch_on = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_NOT_BLT_MODEL);
      }
      /* dwm 的 Flip 帧（开发板 Flags=0x2、src=0x20000/0xa8）：关闭开关怎么设都是
       * FLIP_CB（根本不读开关） */
      {
         RouteCase in = BaseInputs();
         in.flip = true;
         in.has_window = false;
         in.flipmodel_src = IsFlipModelBuffer(0x20000u, 0xa8u);
         in.gpu_switch_on = false;
         CHECK(Decide(in).route == PRESENT_ROUTE_FLIP_CB);
         in.gpu_switch_on = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_FLIP_CB);
      }

      /* 每种原因都有日志串；OK 不是"原因"，总数枚举以 COUNT 收尾 */
      CHECK(strcmp(PresentGpuReasonName(PRESENT_GPU_OK), "gpu copy") == 0);
      CHECK(strcmp(PresentGpuReasonName(PRESENT_GPU_REASON_NOT_CANDIDATE),
                   "not a candidate for the gpu copy route") == 0);
      CHECK(strcmp(PresentGpuReasonName(PRESENT_GPU_REASON_NOT_BLT_MODEL),
                   "not a bitblt-model back buffer") == 0);
      CHECK(strcmp(PresentGpuReasonName(PRESENT_GPU_REASON_NO_WINDOW), "no window") == 0);
      CHECK(strcmp(PresentGpuReasonName(PRESENT_GPU_REASON_CLIENT_SIZE),
                   "back buffer size != client size") == 0);
      CHECK(strcmp(PresentGpuReasonName(PRESENT_GPU_REASON_FORMAT),
                   "format is not a B8G8R8A8/R8G8B8A8/R10G10B10A2 family") == 0);
      CHECK(strcmp(PresentGpuReasonName(PRESENT_GPU_REASON_SWITCH),
                   "RK_UMD_BLTGPU switch off") == 0);
      CHECK(strcmp(PresentGpuReasonName(PRESENT_GPU_REASON_AFBC_SOURCE),
                   "source is AFBC, the copy program reads linear memory") == 0);
      CHECK(strcmp(PresentGpuReasonName(PRESENT_GPU_REASON_KIT), "present kit not ready") == 0);
      CHECK((unsigned)PRESENT_GPU_REASON_COUNT == 9u);
   }
}

static void
test_gdi_readback_10bit(void)
{
   /* 23. GDI 读回的 10 位像素与 FormatTranslate 的格式号
    *    R10G10B10A2_UNORM 的后备缓冲走 GDI 读回时逐像素转成 32bpp BI_RGB。
    *    边界值：全 0、全 1、各通道单独最大、A 的四档。 */
   {
      /* 全 0：四个通道都是 0 */
      CHECK(Rgb10A2ToBgrx(0x00000000u) == 0x00000000u);
      /* 全 1：R=G=B=1023、A=3，转出来四个字节都是 0xFF */
      CHECK(Rgb10A2ToBgrx(0xFFFFFFFFu) == 0xFFFFFFFFu);
      /* 各通道单独最大：返回值低字节到高字节是 B,G,R,A */
      CHECK(Rgb10A2ToBgrx(0x000003FFu) == 0x00FF0000u);   /* 只有 R=1023 */
      CHECK(Rgb10A2ToBgrx(0x000FFC00u) == 0x0000FF00u);   /* 只有 G=1023 */
      CHECK(Rgb10A2ToBgrx(0x3FF00000u) == 0x000000FFu);   /* 只有 B=1023 */
      CHECK(Rgb10A2ToBgrx(0xC0000000u) == 0xFF000000u);   /* 只有 A=3 */
      /* RGB 全 1、A=0：DIB 的 X 字节是 0（A2=0 不写成不透明） */
      CHECK(Rgb10A2ToBgrx(0x3FFFFFFFu) == 0x00FFFFFFu);
      /* A 的另外两档：1 -> 0x55、2 -> 0xAA（乘 85） */
      CHECK(Rgb10A2ToBgrx(0x40000000u) == 0x55000000u);
      CHECK(Rgb10A2ToBgrx(0x80000000u) == 0xAA000000u);
      /* 四舍五入：R=1、2 缩到 0，R=3 缩到 1，R=512 缩到 128 */
      CHECK(Rgb10A2ToBgrx(0x00000001u) == 0x00000000u);
      CHECK(Rgb10A2ToBgrx(0x00000002u) == 0x00000000u);
      CHECK(Rgb10A2ToBgrx(0x00000003u) == 0x00010000u);
      CHECK(Rgb10A2ToBgrx(0x00000200u) == 0x00800000u);

      /* 格式号：名字表里没有的格式（200 不在 DXGI_FORMAT 与 FormatToName 的表里）
       * 在日志里写格式号。 */
      {
         char text[96];

         UnsupportedDxgiFormatText(text, sizeof text, 200u, "???");
         CHECK(strcmp(text, "unsupported DXGI format 200 (unknown)") == 0);
         /* 名字已知的格式：数字与名字都写。87 是开发板交换链的 B8G8R8A8_UNORM */
         UnsupportedDxgiFormatText(text, sizeof text, 87u, "DXGI_FORMAT_B8G8R8A8_UNORM");
         CHECK(strcmp(text, "unsupported DXGI format 87 (DXGI_FORMAT_B8G8R8A8_UNORM)") == 0);
         /* 名字指针为空也写 unknown；缓冲区很小也不越界 */
         UnsupportedDxgiFormatText(text, sizeof text, 90u, NULL);
         CHECK(strcmp(text, "unsupported DXGI format 90 (unknown)") == 0);
         UnsupportedDxgiFormatText(text, 8, 200u, "???");
         CHECK(text[7] == '\0');
      }
   }
}

static void
test_present_convert_10bit(void)
{
   /* 24. GPU 交帧接 10 位格式与转换变体的参照函数
    *    格式族判定（PresentBltGpuFormatOk）传入接的五种与不接的几种，并原样传入开发板
    *    Godot 兼容模式交换链的 R10G10B10A2_UNORM；选路对这一格式传入"变体就绪 /
    *    没就绪 / 关闭开关"三种情况；转换参照函数（PresentConv10To8）对第 23 节的
    *    全部边界值与 10 位通道全扫一遍，BGRA 序与 CPU 读回的 Rgb10A2ToBgrx 逐值
    *    相同，RGBA 序只有第 0、2 字节对调。 */
   {
      /* 格式族：接的五种（写死的号与 gallium 枚举同值，DxgiFns.cpp 有 static_assert） */
      CHECK(PresentBltGpuFormatOk(PRESENT_GPU_FMT_B8G8R8A8_UNORM));
      CHECK(PresentBltGpuFormatOk(PRESENT_GPU_FMT_B8G8R8A8_SRGB));
      CHECK(PresentBltGpuFormatOk(PRESENT_GPU_FMT_R8G8B8A8_UNORM));
      CHECK(PresentBltGpuFormatOk(PRESENT_GPU_FMT_R8G8B8A8_SRGB));
      CHECK(PresentBltGpuFormatOk(PRESENT_GPU_FMT_R10G10B10A2_UNORM));
      /* 开发板 Godot 兼容模式的后备缓冲就是这个格式（写死值原样传入）
 */
      CHECK(PRESENT_GPU_FMT_R10G10B10A2_UNORM == 114u);
      /* 不接的：NONE、R16G16B16A16_UNORM（60）、R8_UINT（73）、R10G10B10A2_UINT
       * （112，整数版不是 UNORM）、R11G11B10_FLOAT（124）、B5G6R5_UNORM（309） */
      CHECK(!PresentBltGpuFormatOk(0u));
      CHECK(!PresentBltGpuFormatOk(60u));
      CHECK(!PresentBltGpuFormatOk(73u));
      CHECK(!PresentBltGpuFormatOk(112u));
      CHECK(!PresentBltGpuFormatOk(124u));
      CHECK(!PresentBltGpuFormatOk(309u));

      /* 选路三情况：10 位帧、其余五项全满足 */
      {
         /* 变体就绪（拷贝程序三段都建好、第 2 版登记被收）：选 GPU 交帧 */
         RouteCase in = GpuInputs();
         in.format_ok = PresentBltGpuFormatOk(PRESENT_GPU_FMT_R10G10B10A2_UNORM);
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GPU_COPY_CB);
         CHECK(d.reason == PRESENT_GPU_OK);
      }
      {
         /* 没就绪（第三个变体建不成或登记被拒，d3d10umd_present_kit 回 NULL）：
          * GDI 读回，原因落在拷贝程序那一项 */
         RouteCase in = GpuInputs();
         in.format_ok = PresentBltGpuFormatOk(PRESENT_GPU_FMT_R10G10B10A2_UNORM);
         in.kit_ready = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_KIT);
      }
      {
         /* 关闭开关：GDI 读回，原因落在开关那一项（10 位帧不读格式以外的优待） */
         RouteCase in = GpuInputs();
         in.format_ok = PresentBltGpuFormatOk(PRESENT_GPU_FMT_R10G10B10A2_UNORM);
         in.gpu_switch_on = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_SWITCH);
      }

      /* 转换参照函数：第 23 节的边界值，BGRA 序与 CPU 读回逐值相同 */
      {
         const unsigned pixels[] = {
            0x00000000u, 0xFFFFFFFFu, 0x000003FFu, 0x000FFC00u, 0x3FF00000u,
            0xC0000000u, 0x3FFFFFFFu, 0x40000000u, 0x80000000u,
            0x00000001u, 0x00000002u, 0x00000003u, 0x00000200u,
         };
         for (unsigned i = 0; i < sizeof(pixels) / sizeof(pixels[0]); i++) {
            const unsigned cpu = Rgb10A2ToBgrx(pixels[i]);
            const unsigned bgra = PresentConv10To8(pixels[i], PRESENT_ORDER_BGRA);
            const unsigned rgba = PresentConv10To8(pixels[i], PRESENT_ORDER_RGBA);
            CHECK(bgra == cpu);
            /* RGBA 序 = BGRA 序对调第 0、2 字节（G、A 两字节不动） */
            CHECK(rgba == ((bgra & 0xff00ff00u) |
                           ((bgra & 0x000000ffu) << 16) |
                           ((bgra >> 16) & 0x000000ffu)));
         }
      }
      /* 10 位通道逐值：R 走 0～1023 全扫（G、B、A 固定），BGRA 序与 CPU 同算。
       * RGBA 序 = 对调 R、B 通道后再按 BGRA 序打包（新像素的 R 位放旧 B 的 100、
       * G 位的 512 不动、B 位放旧 R 的 r）。 */
      for (unsigned r = 0; r <= 1023u; r++) {
         const unsigned pixel = r | (512u << 10) | (100u << 20) | (2u << 30);
         CHECK(PresentConv10To8(pixel, PRESENT_ORDER_BGRA) == Rgb10A2ToBgrx(pixel));
         CHECK(PresentConv10To8(pixel, PRESENT_ORDER_RGBA) ==
               Rgb10A2ToBgrx((100u) | (512u << 10) | (r << 20) | (2u << 30)));
      }
      /* 字节序的取值与内核契约头同值（0 = BGRA、1 = RGBA），别的值按 RGBA 不用 */
      CHECK(PRESENT_ORDER_BGRA == 0u && PRESENT_ORDER_RGBA == 1u);
   }
}

static void
test_pan_draw_state_tristate(void)
{
   /* ---- 第 25 节：prepare_draw 换批时的三态复位 ---------------------
    * 开发板 Explorer 的 abort 解析到 pan_cmdstream.c 的 assert：旧批次被
    * 跳过的绘制留下相反的 tristate，且没有绘制或计算任务。这里输入触发该
    * 断言的计数与三态值；开发板日志未记各字段数值，不伪称它们来自日志。 */
   {
      struct mock_batch {
         unsigned draw_count, compute_count;
         unsigned line_smoothing, sprite_coord_origin, first_provoking_vertex;
      } b;

      /* draw_count=0、compute_count=0：批次可复用，三种旧值都清成 UNSET。 */
      b.draw_count = 0;
      b.compute_count = 0;
      b.line_smoothing = U_TRISTATE_YES;
      b.sprite_coord_origin = U_TRISTATE_NO;
      b.first_provoking_vertex = U_TRISTATE_YES;
      panfrost_reset_empty_batch_draw_state(&b);
      CHECK(b.line_smoothing == U_TRISTATE_UNSET);
      CHECK(b.sprite_coord_origin == U_TRISTATE_UNSET);
      CHECK(b.first_provoking_vertex == U_TRISTATE_UNSET);

      /* 反向组合也清：状态从 NO 变 YES 与从 YES 变 NO 都可能触发冲突。 */
      b.line_smoothing = U_TRISTATE_NO;
      b.sprite_coord_origin = U_TRISTATE_YES;
      b.first_provoking_vertex = U_TRISTATE_NO;
      panfrost_reset_empty_batch_draw_state(&b);
      CHECK(b.line_smoothing == U_TRISTATE_UNSET);
      CHECK(b.sprite_coord_origin == U_TRISTATE_UNSET);
      CHECK(b.first_provoking_vertex == U_TRISTATE_UNSET);

      /* 已有绘制任务：状态可能已编进任务，三个值都必须保留。 */
      b.draw_count = 1;
      b.line_smoothing = U_TRISTATE_NO;
      b.sprite_coord_origin = U_TRISTATE_YES;
      b.first_provoking_vertex = U_TRISTATE_NO;
      panfrost_reset_empty_batch_draw_state(&b);
      CHECK(b.line_smoothing == U_TRISTATE_NO);
      CHECK(b.sprite_coord_origin == U_TRISTATE_YES);
      CHECK(b.first_provoking_vertex == U_TRISTATE_NO);

      /* 只有计算任务同样不能动（几何着色器的软件变体会走计算派发）。 */
      b.draw_count = 0;
      b.compute_count = 1;
      panfrost_reset_empty_batch_draw_state(&b);
      CHECK(b.line_smoothing == U_TRISTATE_NO);
      CHECK(b.sprite_coord_origin == U_TRISTATE_YES);
      CHECK(b.first_provoking_vertex == U_TRISTATE_NO);
   }
}

static void
test_direct_flip(void)
{
   /* 24. 直接翻转的用户态询问（文件头第十三节）：CheckDirectFlipSupportFor 的
    *     条件逐项传入——两份都在、都有 KMT 分配、2D、单级单层单采样、同宽高、
    *     同格式、同修饰符、同行距（且非 0）、格式能扫描、不带 IMMEDIATE。 */
   {
      const DirectFlipResource app = BaseFlipApp();
      const DirectFlipResource dwm = BaseFlipApp();

      CHECK(DDI_CHECK_DIRECT_FLIP_IMMEDIATE == 0x1u);
      CHECK(DFLIP_TARGET_2D == 2u);

      /* 开发板实测的一对：回 TRUE */
      {
         DirectFlipDecision d = CheckDirectFlipSupportFor(app, dwm, 0);
         CHECK(d.supported && d.reason == DFLIP_OK);
      }
      /* 句柄与分配 */
      {
         DirectFlipResource a = app;
         a.present = false;
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).reason == DFLIP_NO_RESOURCE);
         CHECK(CheckDirectFlipSupportFor(dwm, a, 0).reason == DFLIP_NO_RESOURCE);
         a = app;
         a.has_allocation = false;
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).reason == DFLIP_NO_ALLOCATION);
         CHECK(CheckDirectFlipSupportFor(dwm, a, 0).reason == DFLIP_NO_ALLOCATION);
      }
      /* 维度：gallium target 0～8 只有 2D 过 */
      for (unsigned t = 0; t <= 8; t++) {
         DirectFlipResource a = app;
         a.target = t;
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).supported == (t == DFLIP_TARGET_2D));
         if (t != DFLIP_TARGET_2D)
            CHECK(CheckDirectFlipSupportFor(dwm, a, 0).reason == DFLIP_NOT_2D);
      }
      /* mip、层、采样（采样数 0 是 gallium 的"没有标记"，按单采样） */
      {
         DirectFlipResource a = app;
         a.mip_levels = 2;
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).reason == DFLIP_MIP);
         a = app;
         a.array_size = 2;
         CHECK(CheckDirectFlipSupportFor(dwm, a, 0).reason == DFLIP_ARRAY);
         a = app;
         a.samples = 4;
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).reason == DFLIP_SAMPLES);
         a.samples = 0;
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).supported);
      }
      /* 尺寸、格式、修饰符、行距：两份不同即拒，按 rosumd */
      {
         DirectFlipResource a = app;
         a.width = 1919;
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).reason == DFLIP_SIZE);
         a = app;
         a.height = 1081;
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).reason == DFLIP_SIZE);
         a = app;
         a.format = DXGI_FMT_B8G8R8A8_UNORM_SRGB;   /* 同族也算不同格式 */
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).reason == DFLIP_FORMAT);
         a = app;
         a.modifier = d3d10umd_afbc_primary::MODIFIER_AFBC;   /* 1920 宽两种布局行距都是 7680 */
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).reason == DFLIP_MODIFIER);
         a = app;
         a.pitch = 5632;
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).reason == DFLIP_PITCH);
         /* 两份都取不到行距（0）也不放行 */
         a = app;
         DirectFlipResource d = dwm;
         a.pitch = 0;
         d.pitch = 0;
         CHECK(CheckDirectFlipSupportFor(a, d, 0).reason == DFLIP_PITCH);
      }
      /* 能否扫描：10 位线性不能扫描（与共享分配分类同一判定），按 AFBC 建能扫描；
       * R16G16B16A16_FLOAT 不能扫描；R8G8B8A8_UNORM 线性能扫描 */
      {
         DirectFlipResource a = app, d = dwm;
         a.format = d.format = DXGI_FMT_R10G10B10A2_UNORM;
         CHECK(CheckDirectFlipSupportFor(a, d, 0).reason == DFLIP_NOT_SCANNABLE);
         a.modifier = d.modifier = d3d10umd_afbc_primary::MODIFIER_AFBC;
         CHECK(CheckDirectFlipSupportFor(a, d, 0).supported);
         a = app;
         d = dwm;
         a.format = d.format = DXGI_FMT_R16G16B16A16_FLOAT;
         a.pitch = d.pitch = 15360;
         CHECK(CheckDirectFlipSupportFor(a, d, 0).reason == DFLIP_NOT_SCANNABLE);
         a.format = d.format = DXGI_FMT_R8G8B8A8_UNORM;
         a.pitch = d.pitch = 7680;
         CHECK(CheckDirectFlipSupportFor(a, d, 0).supported);
         a.format = d.format = 0u;   /* DXGI_FORMAT_UNKNOWN */
         CHECK(CheckDirectFlipSupportFor(a, d, 0).reason == DFLIP_NOT_SCANNABLE);
      }
      /* AFBC 的一对（1366 宽：线性 256 字节对齐的行距 5632，AFBC 的 WSI 行距 5504） */
      {
         DirectFlipResource a = app, d = dwm;
         a.width = d.width = 1366;
         a.height = d.height = 768;
         a.modifier = d.modifier = d3d10umd_afbc_primary::MODIFIER_AFBC;
         a.pitch = d.pitch = 5504;
         CHECK(CheckDirectFlipSupportFor(a, d, 0).supported);
         d.modifier = 0;
         d.pitch = 5632;
         CHECK(CheckDirectFlipSupportFor(a, d, 0).reason == DFLIP_MODIFIER);
      }
      /* 查问标志：IMMEDIATE 拒，其余位不影响；未定取值全 1 含 IMMEDIATE */
      CHECK(CheckDirectFlipSupportFor(app, dwm, DDI_CHECK_DIRECT_FLIP_IMMEDIATE).reason ==
            DFLIP_IMMEDIATE);
      CHECK(CheckDirectFlipSupportFor(app, dwm, 0x2u).supported);
      CHECK(CheckDirectFlipSupportFor(app, dwm, 0xffffffffu).reason == DFLIP_IMMEDIATE);
      /* 原因串：每个取值都有、两两不同 */
      for (int r = 0; r < (int)DFLIP_REASON_COUNT; r++) {
         const char *name = DirectFlipReasonName((DirectFlipReason)r);
         CHECK(name != NULL && name[0] != '?');
         for (int j = 0; j < r; j++)
            CHECK(strcmp(name, DirectFlipReasonName((DirectFlipReason)j)) != 0);
      }
      CHECK(strcmp(DirectFlipReasonName(DFLIP_OK), "compatible") == 0);
      CHECK(strcmp(DirectFlipReasonName(DFLIP_REASON_COUNT), "?") == 0);
   }
}

static void
test_cpu_invisible_and_subresource_copy(void)
{
   /* 26. CPU 映射不了的分配与 DXGI Blt 的子资源拷贝（文件头第十四节）。分配私有
    *     标志的判法：F_SCANOUT 的主表面（独占全屏的那一块）与 0x21 并列判映射不了；
    *     拷法按格式、两边采样数与拉伸逐项传入（采样数 0/1/2/4/8/16）；矩形的全零、
    *     子矩形、越界与空矩形。 */
   {
      /* 私有标志：两位并列——F_NO_CPU_VISIBLE（创建方声明这块分配不映射，0x21 的
       * 共享可显示缓冲是常用的一种）与 F_SCANOUT（主表面）。 */
      CHECK(!AllocPrivCpuInvisible(0x0u));
      CHECK(AllocPrivCpuInvisible(DDI_PRIV_F_NO_CPU_VISIBLE));
      /* F_SCANOUT 单独：本驱动建主表面时写的就是这一位（0x8）；开发板实测，内核日志
       * 对这样的分配写 "scanout primary: segment 2 only, not cpu visible"，
       * D3DKMTLock2 对它回 0xC000000D（见 rk3588gpu-win/docs/d3d9/resources/blt/README.md 的
       * "CPU 映射不了的主表面"）。 */
      CHECK(AllocPrivCpuInvisible(DDI_PRIV_F_SCANOUT));
      CHECK(AllocPrivCpuInvisible(0x8u));
      /* 与 0x21 同时：0x29 是 F_SCANOUT | F_DISPLAYABLE | F_NO_CPU_VISIBLE */
      CHECK(AllocPrivCpuInvisible(DDI_PRIV_F_SCANOUT | DDI_PRIV_F_DISPLAYABLE |
                                  DDI_PRIV_F_NO_CPU_VISIBLE));
      CHECK(AllocPrivCpuInvisible(0x29u));
      CHECK(AllocPrivCpuInvisible(0x21u));
      /* 都没有：普通共享（0x20）与普通资源（0x0）都映射得了 */
      CHECK(!AllocPrivCpuInvisible(DDI_PRIV_F_DISPLAYABLE));
      CHECK(!AllocPrivCpuInvisible(0x20u));
      CHECK(AllocPrivCpuInvisible(0xFFFFFFFFu));
      /* 全 1 去掉这两位（0x1、0x8）才映射得了：判定只认这两位 */
      CHECK(!AllocPrivCpuInvisible(0xFFFFFFF6u));
      /* 接口档低于 3.0：内核照报 CpuVisible，判定不看档位（用户态查不到内核编译档，
       * 适配器私有应答里没有这一项），同一组标志仍判映射不了——此时只多一次 GPU
       * 中转，像素结果与 CPU 拷贝相同。这两位之外再加无关位，答案不变。 */
      CHECK(AllocPrivCpuInvisible(0x8u));
      CHECK(AllocPrivCpuInvisible(0x8u | 0x2u | 0x4u));
      CHECK(!AllocPrivCpuInvisible(0x2u | 0x4u));
      /* 只能放在扫描段（驻留宽限期固定 1 s）：可显示与不可 CPU 访问两位都带
       * （0x21），或带 F_SCANOUT（0x8）。单独带 F_NO_CPU_VISIBLE（0x1）或
       * F_DISPLAYABLE（0x20）的都可放段 1，不在此列。0x21、0x8、0x29 与 0x20
       * 的取值是开发板实测的私有标志。 */
      CHECK(AllocPrivScanoutOnly(0x21u));
      CHECK(AllocPrivScanoutOnly(DDI_PRIV_F_DISPLAYABLE |
                                 DDI_PRIV_F_NO_CPU_VISIBLE));
      CHECK(AllocPrivScanoutOnly(DDI_PRIV_F_SCANOUT));
      CHECK(AllocPrivScanoutOnly(0x8u));
      CHECK(!AllocPrivScanoutOnly(0x20u));
      CHECK(!AllocPrivScanoutOnly(DDI_PRIV_F_DISPLAYABLE));
      CHECK(!AllocPrivScanoutOnly(0x1u));
      CHECK(!AllocPrivScanoutOnly(DDI_PRIV_F_NO_CPU_VISIBLE));
      CHECK(!AllocPrivScanoutOnly(0x0u));
      CHECK(AllocPrivScanoutOnly(0x29u));
      /* 分类给出的私有标志：主表面 0x8、共享显示类 0x21 判映射不了，普通共享不 */
      {
         SharedAllocInput in = { true, 0x1u, 0u, 0x20000u, DXGI_FMT_B8G8R8A8_UNORM, false };
         CHECK(SharedAllocPlanFor(in).priv_flags == 0x8u);
         CHECK(AllocPrivCpuInvisible(SharedAllocPlanFor(in).priv_flags));
         in.misc_flags = DDI_MISC_SHARED | DDI_MISC_DISPLAYABLE_SURFACE;
         CHECK(AllocPrivCpuInvisible(SharedAllocPlanFor(in).priv_flags));
         in.misc_flags = DDI_MISC_SHARED;
         in.has_primary_desc = false;
         CHECK(!AllocPrivCpuInvisible(SharedAllocPlanFor(in).priv_flags));
      }

      /* DXGI Blt、拷贝式轮换与 hDst 呈现的拷法（SubresourceCopyRouteFor，文件头第十四节）。
       * 开发板原样：应用翻页交换链缓冲 256x256 B8G8R8A8 单采样、私有标志 0x21（开发板
       * 实测）拷进同格式 STAGING：原样拷贝，CPU 映射不了的一边由驱动处理。 */
      CHECK(SubresourceCopyRouteFor(true, 1, 1, false) == SUBCOPY_COPY_REGION);
      CHECK(SubresourceCopyRouteFor(true, 0, 0, false) == SUBCOPY_COPY_REGION);   /* 0 按 1 */
      CHECK(SubresourceCopyRouteFor(true, 0, 1, false) == SUBCOPY_COPY_REGION);
      /* 格式不同（UNORM 与 SRGB 也算不同）或拉伸：blit */
      CHECK(SubresourceCopyRouteFor(false, 1, 1, false) == SUBCOPY_BLIT);
      CHECK(SubresourceCopyRouteFor(true, 1, 1, true) == SUBCOPY_BLIT);
      CHECK(SubresourceCopyRouteFor(false, 0, 0, true) == SUBCOPY_BLIT);
      /* 源多采样、目的单采样：解析（Flags.Resolve 置不置都一样）；格式不同、拉伸照解析 */
      const unsigned ms[] = { 2, 4, 8, 16 };
      for (unsigned i = 0; i < sizeof ms / sizeof ms[0]; i++) {
         CHECK(SubresourceCopyRouteFor(true, ms[i], 1, false) == SUBCOPY_RESOLVE);
         CHECK(SubresourceCopyRouteFor(true, ms[i], 0, false) == SUBCOPY_RESOLVE);
         CHECK(SubresourceCopyRouteFor(false, ms[i], 1, true) == SUBCOPY_RESOLVE);
         /* 两边同采样数、同格式、不拉伸：原样拷 */
         CHECK(SubresourceCopyRouteFor(true, ms[i], ms[i], false) == SUBCOPY_COPY_REGION);
         /* 两边多采样又要转换或拉伸、目的多采样而源采样数不同：拒绝 */
         CHECK(SubresourceCopyRouteFor(false, ms[i], ms[i], false) == SUBCOPY_REFUSE_SAMPLES);
         CHECK(SubresourceCopyRouteFor(true, ms[i], ms[i], true) == SUBCOPY_REFUSE_SAMPLES);
         CHECK(SubresourceCopyRouteFor(true, 1, ms[i], false) == SUBCOPY_REFUSE_SAMPLES);
         CHECK(SubresourceCopyRouteFor(true, 0, ms[i], false) == SUBCOPY_REFUSE_SAMPLES);
      }
      CHECK(SubresourceCopyRouteFor(true, 4, 2, false) == SUBCOPY_REFUSE_SAMPLES);
      CHECK(strcmp(SubresourceCopyRouteName(SUBCOPY_COPY_REGION), "copy_region") == 0);
      CHECK(strcmp(SubresourceCopyRouteName(SUBCOPY_BLIT), "blit") == 0);
      CHECK(strcmp(SubresourceCopyRouteName(SUBCOPY_RESOLVE), "blit(resolve)") == 0);
      CHECK(strcmp(SubresourceCopyRouteName(SUBCOPY_REFUSE_SAMPLES), "refused(samples)") == 0);

      /* 矩形（CopyClipRect）：全零 = 整个子资源；其余截到子资源内；空矩形 */
      {
         CopySpan r = CopyClipRect(0, 0, 0, 0, 256, 256);
         CHECK(!r.empty && r.x0 == 0 && r.y0 == 0 && r.x1 == 256 && r.y1 == 256);
         /* Blt1 的源子矩形不在原点：原样保留起点 */
         r = CopyClipRect(64, 32, 192, 160, 256, 256);
         CHECK(!r.empty && r.x0 == 64 && r.y0 == 32 && r.x1 == 192 && r.y1 == 160);
         /* 越界的右下角截到子资源边界 */
         r = CopyClipRect(200, 200, 300, 400, 256, 256);
         CHECK(!r.empty && r.x1 == 256 && r.y1 == 256);
         /* 起点在边界外、左右相等、左大于右：都为空 */
         CHECK(CopyClipRect(256, 0, 300, 10, 256, 256).empty);
         CHECK(CopyClipRect(10, 10, 10, 20, 256, 256).empty);
         CHECK(CopyClipRect(20, 10, 10, 20, 256, 256).empty);
         /* 子资源本身为 0 宽（不会出现，仍判空） */
         CHECK(CopyClipRect(0, 0, 0, 0, 0, 16).empty);
         /* Edge 的 929x1004 后备缓冲整幅（开发板实测） */
         r = CopyClipRect(0, 0, 0, 0, 929, 1004);
         CHECK(!r.empty && r.x1 == 929 && r.y1 == 1004);
      }
   }
}

static void
test_shared_alloc_shape(void)
{
   /* 27. 共享路线的形状判定（SharedAllocShapeOk，文件头第十五节）。
    *     三组组合逐项传入：不问 ExtendedResourceSharing 都
    *     保证可共享的 1 mip、1 层；ERS=1 另外可共享的多 mip、多层与组合；即使
    *     ERS=1 也不能共享的多重采样（维度与格式、绑定、用法的拒绝另有用例，本函数
    *     只看形状）。并原样传入开发板 dwm 的共享面（1920x1080 B8G8R8A8、MiscFlags
    *     0x2、BindFlags 0xa8，1 mip、1 层）——必须仍走共享路线。 */
   {
      /* 保证可共享（第一组）：2D、1 mip、1 层、单采样。gallium 的采样数
       * 0 与 1 都是单采样（CreateResource 原判定 <= 1 同口径） */
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D, 1, 1, 1));
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D, 1, 1, 0));
      /* ERS=1 另外可共享（第二组）：探针 -sharex 的形状——7 mip、4 层、
       * 7x4；上限恰好取满（15 级 = D3D11_REQ_MIP_LEVELS、2048 层 =
       * D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION） */
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D, 7, 1, 1));
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D, 1, 4, 1));
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D, 7, 4, 1));
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D, SHARED_MAX_MIP_LEVELS, 1, 1));
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D, 1, SHARED_MAX_ARRAY_SIZE, 1));
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D, SHARED_MAX_MIP_LEVELS,
                               SHARED_MAX_ARRAY_SIZE, 1));
      /* 二维数组另编一个 target，一样收 */
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D_ARRAY, 7, 4, 1));
      /* 即使 ERS=1 也不能共享（第三组）里形状管得到的：多重采样 */
      CHECK(!SharedAllocShapeOk(SHARED_TARGET_2D, 1, 1, 2));
      CHECK(!SharedAllocShapeOk(SHARED_TARGET_2D, 1, 1, 4));
      CHECK(!SharedAllocShapeOk(SHARED_TARGET_2D, 1, 1, 8));
      CHECK(!SharedAllocShapeOk(SHARED_TARGET_2D, 1, 1, 16));
      /* 别的维度不收：gallium target 全表扫一遍，只有 2D 与 2D 数组过
       * （0 buffer、1 1D、3 3D、4 cube、5 rect、6 1D 数组、8 cube 数组） */
      for (unsigned t = 0; t <= 8; t++) {
         const bool ok = t == SHARED_TARGET_2D || t == SHARED_TARGET_2D_ARRAY;
         CHECK(SharedAllocShapeOk(t, 1, 1, 1) == ok);
      }
      /* 越界与 0：私有数据是跨进程来的，打开方拿同一判定当不可信输入的上限 */
      CHECK(!SharedAllocShapeOk(SHARED_TARGET_2D, 0, 1, 1));
      CHECK(!SharedAllocShapeOk(SHARED_TARGET_2D, 16, 1, 1));
      CHECK(!SharedAllocShapeOk(SHARED_TARGET_2D, 1, 0, 1));
      CHECK(!SharedAllocShapeOk(SHARED_TARGET_2D, 1, 2049, 1));
      /* 开发板原样：dwm 两分钟建 / 毁约 5.1 万次的共享面 1920x1080 B8G8R8A8、
       * MiscFlags=0x2、BindFlags=0xa8、1 mip、1 层、单采样
，此后必须仍走共享路线
       * （验收要点 1：单 mip、单层的共享路径逐位不变） */
      CHECK(SharedAllocShapeOk(SHARED_TARGET_2D, 1, 1, 1));
   }
}

static void
test_shared_reject_core(void)
{
   /* 28. 共享请求的不可共享组合判定（SharedRejectFor /
    *     SharedRejectText，文件头第十六节）。按单测要求逐位逐值输入：
    *     D3D10_DDI_RESOURCE_MISC_FLAG 与 D3D10_DDI_RESOURCE_BIND_FLAG 的每一位、
    *     D3D10_DDI_RESOURCE_USAGE 的每个取值（含枚举外取值）、YUV 十格式逐个、
    *     非 YUV 扩展格式 35 个逐个，另按原样传入开发板 dwm 的共享面与探针 -sharex
    *     的五个 reject 项。 */
   {
      const unsigned any2d = 3u;   /* D3D10DDIRESOURCE_TEXTURE2D [SDK: um/d3d10umddi.h] */
      const unsigned bgra8 = 87u;  /* DXGI_FORMAT_B8G8R8A8_UNORM [SDK: shared/dxgiformat.h] */

      /* 底稿 = 开发板 dwm 的共享面原样：MiscFlags 0x2、BindFlags 0xa8、DEFAULT、
       * 单采样、2D、B8G8R8A8（1920x1080）
——不拒，行为不变 */
      const SharedRejectInput dwm = { 0x2u, 0xa8u, 0u, 1u, any2d, bgra8 };
      CHECK(SharedRejectFor(dwm) == SHARED_REJECT_NONE);

      /* 开发板其余三类建资源的原样输入（来源，
       * 开发板实测）：
       * dwm 的交换链缓冲 0x0/0xa8（没带共享位）、应用 flip 模型缓冲
       * 0x20002/0xa8、BitBlt 模型缓冲 0x8/0xa0——都不拒 */
      const SharedRejectInput dwm_buf = { 0x0u, 0xa8u, 0u, 1u, any2d, bgra8 };
      CHECK(SharedRejectFor(dwm_buf) == SHARED_REJECT_NONE);
      const SharedRejectInput flip_buf = { 0x20002u, 0xa8u, 0u, 1u, any2d, bgra8 };
      CHECK(SharedRejectFor(flip_buf) == SHARED_REJECT_NONE);
      const SharedRejectInput blt_buf = { 0x8u, 0xa0u, 0u, 1u, any2d, bgra8 };
      CHECK(SharedRejectFor(blt_buf) == SHARED_REJECT_NONE);

      /* 不带共享标志的资源：组合再坏也回 NONE（
       * 行为不变）。最坏组合：CLAMP|RESTRICTED_CONTENT、DS|DECODER、STAGING、
       * 4x 采样、cube 维度、NV12 */
      {
         const SharedRejectInput worst = { 0x480u, 0x240u, 3u, 4u, 5u, 103u };
         CHECK(SharedRejectFor(worst) == SHARED_REJECT_NONE);
      }

      /* MISC 每一位 + SHARED，逐位输入（位值 [SDK: um/d3d10umddi.h 的 D3D10_DDI_RESOURCE_MISC_FLAG]）。
       * 拒绝集：TEXTURECUBE(0x4) / RESOURCE_CLAMP(0x80) / RESTRICTED_CONTENT(0x800)
       * / RESTRICT_SHARED_RESOURCE_DRIVER(0x1000) / HW_PROTECTED(0x10000) /
       * CONTAINS_HW_PROTECTED(0x40000)。其余位不拦：AUTO_GEN_MIP_MAP(0x1) 是
       * GenerateMips 组合（sharex_genmips）、SHARED_KEYEDMUTEX(0x100) 保留位当
       * 共享请求、DISCARD_ON_PRESENT / REMOTE / CROSS_ADAPTER / TILED / TILE_POOL
       * / NO_SHADER_ACCESS / PHYSICALLY_CONTIGUOUS 不在这两组清单（TILED /
       * TILE_POOL 等由 CreateResource11 的杂项位检查按旧口径拒）、三个缓冲位与
       * DISPLAYABLE(0x20000) 由形状判定与 dwm 缓冲在用。每一位另传入"去掉 SHARED"
       * 的变体：一律 NONE。 */
      {
         const struct { unsigned bit; SharedRejectReason want; } misc_bits[] = {
            { 0x1u, SHARED_REJECT_NONE },
            { 0x2u, SHARED_REJECT_NONE },
            { 0x4u, SHARED_REJECT_TEXTURECUBE },
            { 0x8u, SHARED_REJECT_NONE },
            { 0x10u, SHARED_REJECT_NONE },
            { 0x20u, SHARED_REJECT_NONE },
            { 0x40u, SHARED_REJECT_NONE },
            { 0x80u, SHARED_REJECT_RESOURCE_CLAMP },
            { 0x100u, SHARED_REJECT_NONE },
            /* 0x200 是保留给 D3D11_RESOURCE_MISC_GDI_COMPATIBLE 的位（位定义 [SDK:
             * um/d3d10umddi.h]），保证可共享组合的杂项位清单含它（第 4
             * 条），不拒 */
            { 0x200u, SHARED_REJECT_NONE },
            { 0x400u, SHARED_REJECT_NONE },
            { 0x800u, SHARED_REJECT_PROTECTED_CONTENT },
            { 0x1000u, SHARED_REJECT_PROTECTED_CONTENT },
            { 0x2000u, SHARED_REJECT_NONE },
            { 0x4000u, SHARED_REJECT_NONE },
            { 0x8000u, SHARED_REJECT_NONE },
            { 0x10000u, SHARED_REJECT_PROTECTED_CONTENT },
            { 0x20000u, SHARED_REJECT_NONE },
            { 0x40000u, SHARED_REJECT_PROTECTED_CONTENT },
            { 0x80000u, SHARED_REJECT_NONE },
            { 0x1000000u, SHARED_REJECT_NONE },
         };
         for (unsigned i = 0; i < sizeof(misc_bits) / sizeof(misc_bits[0]); i++) {
            SharedRejectInput in = dwm;
            in.misc_flags = 0x2u | misc_bits[i].bit;
            CHECK(SharedRejectFor(in) == misc_bits[i].want);
            SharedRejectInput nos = dwm;
            nos.misc_flags = misc_bits[i].bit == 0x2u ? 0u : misc_bits[i].bit;
            CHECK(SharedRejectFor(nos) == SHARED_REJECT_NONE);
         }
      }

       /* BIND 每一位 + SHARED，逐位输入（位值 [SDK: um/d3d10umddi.h 的 D3D10_DDI_RESOURCE_BIND_FLAG]）。
        * 拒绝集：DEPTH_STENCIL(0x40)。其余不拦——ERS=1 允许任意绑定组合（含只有
        * RT、没有绑定），UAV(0x100) 是 sharex_uav，DECODER(0x200) 可共享
        * （VideoResource.cpp 建解码纹理与解码缓冲）。每一位同样
        * 另传入"去掉 SHARED"的变体：一律 NONE。 */
       {
          const struct { unsigned bit; SharedRejectReason want; } bind_bits[] = {
             { 0x1u, SHARED_REJECT_NONE },
             { 0x2u, SHARED_REJECT_NONE },
             { 0x4u, SHARED_REJECT_NONE },
             { 0x8u, SHARED_REJECT_NONE },
             { 0x10u, SHARED_REJECT_NONE },
             { 0x20u, SHARED_REJECT_NONE },
             { 0x40u, SHARED_REJECT_DEPTH_STENCIL },
             { 0x80u, SHARED_REJECT_NONE },
             { 0x100u, SHARED_REJECT_NONE },
             { 0x200u, SHARED_REJECT_NONE },
            { 0x400u, SHARED_REJECT_NONE },
            { 0x800u, SHARED_REJECT_NONE },
         };
         for (unsigned i = 0; i < sizeof(bind_bits) / sizeof(bind_bits[0]); i++) {
            SharedRejectInput in = dwm;
            in.bind_flags = bind_bits[i].bit;
            CHECK(SharedRejectFor(in) == bind_bits[i].want);
            SharedRejectInput nos = in;
            nos.misc_flags = 0u;
            CHECK(SharedRejectFor(nos) == SHARED_REJECT_NONE);
         }
      }

      /* USAGE 每个取值（[SDK: um/d3d10umddi.h 的 D3D10_DDI_RESOURCE_USAGE]：DEFAULT / IMMUTABLE /
       * DYNAMIC / STAGING）+ 一个枚举外取值。可映射的三个拒（第三组），
       * 枚举外取值不是 DEFAULT，同拒（保守：运行时不该送）。 */
      {
         const struct { unsigned usage; SharedRejectReason want; } usages[] = {
            { 0u, SHARED_REJECT_NONE },
            { 1u, SHARED_REJECT_USAGE_MAPPABLE },
            { 2u, SHARED_REJECT_USAGE_MAPPABLE },
            { 3u, SHARED_REJECT_USAGE_MAPPABLE },
            { 4u, SHARED_REJECT_USAGE_MAPPABLE },
         };
         for (unsigned i = 0; i < sizeof(usages) / sizeof(usages[0]); i++) {
            SharedRejectInput in = dwm;
            in.usage = usages[i].usage;
            CHECK(SharedRejectFor(in) == usages[i].want);
         }
      }
   }
}

static void
test_shared_reject_formats_and_errors(void)
{
   {
      const unsigned any2d = 3u;   /* D3D10DDIRESOURCE_TEXTURE2D [SDK: um/d3d10umddi.h] */
      const unsigned bgra8 = 87u;  /* DXGI_FORMAT_B8G8R8A8_UNORM [SDK: shared/dxgiformat.h] */
      const unsigned rtsrv = 0x28u; /* D3D10_DDI_BIND_RENDER_TARGET | _SHADER_RESOURCE */
      const SharedRejectInput dwm = { 0x2u, 0xa8u, 0u, 1u, any2d, bgra8 };
       /* YUV 十格式逐个 + SHARED。四种视频格式
        * （AYUV 100、NV12 103、P010 104、YUY2 107）有 VideoResource.cpp 的建资源
        * 与打开路径，可共享，回 NONE；其余六种（Y410 101、Y416 102、P016 105、
        * Y210 108、Y216 109、NV11 110）仍回 YUV_FORMAT。同格式不带共享标志一律
        * NONE（走未映射格式检查的旧路径，行为不变）。值
        * [SDK: shared/dxgiformat.h 的 DXGI_FORMAT]。 */
       {
          const unsigned video_fmt[] = { 100u, 103u, 104u, 107u };
          for (unsigned i = 0; i < sizeof(video_fmt) / sizeof(video_fmt[0]); i++) {
             SharedRejectInput in = dwm;
             in.format = video_fmt[i];
             CHECK(SharedRejectFor(in) == SHARED_REJECT_NONE);
             SharedRejectInput nos = in;
             nos.misc_flags = 0u;
             CHECK(SharedRejectFor(nos) == SHARED_REJECT_NONE);
          }
          const unsigned yuv_rej[] = { 101u, 102u, 105u, 108u, 109u, 110u };
          for (unsigned i = 0; i < sizeof(yuv_rej) / sizeof(yuv_rej[0]); i++) {
             SharedRejectInput in = dwm;
             in.format = yuv_rej[i];
             CHECK(SharedRejectFor(in) == SHARED_REJECT_YUV_FORMAT);
             SharedRejectInput nos = in;
             nos.misc_flags = 0u;
             CHECK(SharedRejectFor(nos) == SHARED_REJECT_NONE);
          }
       }

       /* BIND_DECODER + SHARED + NV12（解码纹理的组合）：两者都
        * 放行——绑定位与视频格式都不拒。 */
       {
          const SharedRejectInput dec = { 0x2u, 0x200u, 0u, 1u, any2d, 103u };
          CHECK(SharedRejectFor(dec) == SHARED_REJECT_NONE);
       }

      /* 非 YUV 扩展格式 35 个逐个 + SHARED（探针 sharex_fmt_* 的 35 项，值
       * [SDK: shared/dxgiformat.h 的 DXGI_FORMAT]）——都不拒，都能走共享分配并被打开 */
      {
         const unsigned ext[] = {
            1u, 2u, 3u, 4u,                   /* R32G32B32A32_TYPELESS/FLOAT/UINT/SINT */
            9u, 10u, 11u, 12u, 13u, 14u,      /* R16G16B16A16_TYPELESS/FLOAT/UNORM/UINT/SNORM/SINT */
            25u,                              /* R10G10B10A2_UINT */
            27u, 28u, 29u, 30u, 31u, 32u,     /* R8G8B8A8_TYPELESS/UNORM/UNORM_SRGB/UINT/SNORM/SINT */
            90u, 92u,                         /* B8G8R8A8_TYPELESS / B8G8R8X8_TYPELESS */
            39u, 41u, 42u, 43u,               /* R32_TYPELESS/FLOAT/UINT/SINT */
            53u, 54u, 56u, 57u, 58u, 59u,     /* R16_TYPELESS/FLOAT/UNORM/UINT/SNORM/SINT */
            60u, 61u, 62u, 63u, 64u,          /* R8_TYPELESS/UNORM/UINT/SNORM/SINT */
            65u,                              /* A8_UNORM */
         };
         for (unsigned i = 0; i < sizeof(ext) / sizeof(ext[0]); i++) {
            SharedRejectInput in = dwm;
            in.bind_flags = 0u;   /* sharex_fmt_* 无绑定 */
            in.format = ext[i];
            CHECK(SharedRejectFor(in) == SHARED_REJECT_NONE);
         }
         CHECK(sizeof(ext) / sizeof(ext[0]) == 35u);
      }

      /* 保证可共享的组合（第一组）逐格式：RT|SRV、DEFAULT、MISC_SHARED，
       * 八个格式 [SDK: shared/dxgiformat.h 的 DXGI_FORMAT]——NONE */
      {
         const unsigned guaranteed[] = { 28u, 29u, 87u, 91u, 88u, 93u, 24u, 10u };
         for (unsigned i = 0; i < sizeof(guaranteed) / sizeof(guaranteed[0]); i++) {
            const SharedRejectInput in = { 0x2u, rtsrv, 0u, 1u, any2d, guaranteed[i] };
            CHECK(SharedRejectFor(in) == SHARED_REJECT_NONE);
         }
      }

      /* 探针 -sharex 的五个 reject 项按 DDI 层取值原样输入（d3d11probe.c 的
       * sharex_reject_* 表：misc 都带 MISC_SHARED；开发板判据见 rk3588gpu-win/docs/d3d-umd/resources/shared-resources/testing.md 的
       * -sharex 判据表——建资源一步失败） */
      {
         const SharedRejectInput ds = { 0x2u, 0x40u, 0u, 1u, any2d, 40u };
         CHECK(SharedRejectFor(ds) == SHARED_REJECT_DEPTH_STENCIL);
         const SharedRejectInput msaa = { 0x2u, rtsrv, 0u, 4u, any2d, 28u };
         CHECK(SharedRejectFor(msaa) == SHARED_REJECT_MULTISAMPLE);
         const SharedRejectInput clamp = { 0x82u, rtsrv, 0u, 1u, any2d, 28u };
         CHECK(SharedRejectFor(clamp) == SHARED_REJECT_RESOURCE_CLAMP);
         const SharedRejectInput usage = { 0x2u, 0x0u, 3u, 1u, any2d, 28u };
         CHECK(SharedRejectFor(usage) == SHARED_REJECT_USAGE_MAPPABLE);
         const SharedRejectInput cube_misc = { 0x6u, rtsrv, 0u, 1u, any2d, 28u };
         CHECK(SharedRejectFor(cube_misc) == SHARED_REJECT_TEXTURECUBE);
         const SharedRejectInput cube_dim = { 0x2u, rtsrv, 0u, 1u, 5u, 28u };
         CHECK(SharedRejectFor(cube_dim) == SHARED_REJECT_TEXTURECUBE);
      }

      /* 拒绝时经 pfnSetErrorCb 交出的错误码（SharedRejectDdiError）：
       * E_OUTOFMEMORY（0x8007000E），不是 E_INVALIDARG（0x80070057）也不是
       * DXGI_DDI_ERR_UNSUPPORTED（0x887B0002）：两者在开发板上都让运行时移除设备
       * （开发板实测共享深度纹理回 0x887a0005）。
       * 开发板原样输入：vkinterop -ext d3d11 的 fmt_d16_unorm，驱动日志
       * "CreateResource11: shared resource rejected: MiscFlags=0x2
       * BindFlags=0x40 Usage=0 SampleDesc.Count=1 Format=DXGI_FORMAT_D16_UNORM
       * (55)"（开发板实测）。另按多重采样与 DYNAMIC 用法各一例，其余各类与
       * 不拒的情形一并核对 */
      {
         const SharedRejectInput board_d16 = { 0x2u, 0x40u, 0u, 1u, any2d, 55u };
         CHECK(SharedRejectFor(board_d16) == SHARED_REJECT_DEPTH_STENCIL);
         CHECK(SharedRejectDdiError(SharedRejectFor(board_d16)) == 0x8007000Eu);
         CHECK(SharedRejectDdiError(SharedRejectFor(board_d16)) != 0x80070057u);
         CHECK(SharedRejectDdiError(SharedRejectFor(board_d16)) != 0x887B0002u);
         CHECK(DDI_ERR_UNSUPPORTED == 0x887B0002u);
         CHECK(DDI_E_OUTOFMEMORY == 0x8007000Eu);

         /* 多重采样：SampleDesc.Count = 4，其余同开发板的 RT/SRV 共享面 */
         const SharedRejectInput msaa4 = { 0x2u, rtsrv, 0u, 4u, any2d, 28u };
         CHECK(SharedRejectFor(msaa4) == SHARED_REJECT_MULTISAMPLE);
         CHECK(SharedRejectDdiError(SharedRejectFor(msaa4)) == 0x8007000Eu);

         /* DYNAMIC 用法（D3D10_DDI_USAGE_DYNAMIC = 2 [SDK: um/d3d10umddi.h]） */
         const SharedRejectInput dynamic = { 0x2u, 0x8u, 2u, 1u, any2d, 28u };
         CHECK(SharedRejectFor(dynamic) == SHARED_REJECT_USAGE_MAPPABLE);
         CHECK(SharedRejectDdiError(SharedRejectFor(dynamic)) == 0x8007000Eu);

         /* 每一类拒绝回同一个码，两个入口因此一致；不拒回 0 */
         for (int r = SHARED_REJECT_DEPTH_STENCIL;
              r <= SHARED_REJECT_PROTECTED_CONTENT; r++)
            CHECK(SharedRejectDdiError((SharedRejectReason)r) == 0x8007000Eu);
         CHECK(SharedRejectDdiError(SHARED_REJECT_NONE) == 0u);
         /* 同一组字段不带共享标志：不拒、不回错 */
         const SharedRejectInput d16_noshare = { 0x0u, 0x40u, 0u, 1u, any2d, 55u };
         CHECK(SharedRejectDdiError(SharedRejectFor(d16_noshare)) == 0u);
      }

      /* sharex_uav / sharex_genmips / sharex_nobind 的 DDI 取值（d3d11probe.c 的
       * sharex 表）：UAV|SRV、SHARED|AUTO_GEN_MIP_MAP、无绑定——都不拒 */
      {
         const SharedRejectInput uav = { 0x2u, 0x108u, 0u, 1u, any2d, 28u };
         CHECK(SharedRejectFor(uav) == SHARED_REJECT_NONE);
         const SharedRejectInput genmips = { 0x3u, rtsrv, 0u, 1u, any2d, 28u };
         CHECK(SharedRejectFor(genmips) == SHARED_REJECT_NONE);
         const SharedRejectInput nobind = { 0x2u, 0x0u, 0u, 1u, any2d, 28u };
         CHECK(SharedRejectFor(nobind) == SHARED_REJECT_NONE);
      }

       /* 一个请求命中几条时写排前面的规则（判定次序 = 枚举次序，日志一行只写
        * 一个原因）：DS 排最前，其后 CLAMP、用法、cube、YUV、受保护。 */
       {
          const SharedRejectInput all = { 0x482u, 0x240u, 3u, 4u, 5u, 110u };
          CHECK(SharedRejectFor(all) == SHARED_REJECT_DEPTH_STENCIL);
          const SharedRejectInput yuv_cube = { 0x6u, rtsrv, 0u, 1u, any2d, 110u };
          CHECK(SharedRejectFor(yuv_cube) == SHARED_REJECT_TEXTURECUBE);
          const SharedRejectInput yuv_only = { 0x2u, rtsrv, 0u, 1u, any2d, 110u };
          CHECK(SharedRejectFor(yuv_only) == SHARED_REJECT_YUV_FORMAT);
          /* 四种视频格式不再排在 cube 之后被 YUV 拦：带 cube 的 NV12 仍先回
           * cube，不带 cube 的 NV12 回 NONE。 */
          const SharedRejectInput nv12_cube = { 0x6u, rtsrv, 0u, 1u, any2d, 103u };
          CHECK(SharedRejectFor(nv12_cube) == SHARED_REJECT_TEXTURECUBE);
          const SharedRejectInput nv12_only = { 0x2u, rtsrv, 0u, 1u, any2d, 103u };
          CHECK(SharedRejectFor(nv12_only) == SHARED_REJECT_NONE);
       }

      /* 文本辅助：每个原因都给非空文本，NONE 之外不写 "none"；缓冲不够时安全
       * 截断（snprintf） */
      {
         for (int r = SHARED_REJECT_NONE; r <= SHARED_REJECT_PROTECTED_CONTENT; r++) {
            char buf[160];
            SharedRejectText(buf, sizeof buf, (SharedRejectReason)r);
            CHECK(buf[0] != 0);
            CHECK(r == SHARED_REJECT_NONE || strncmp(buf, "none", 4) != 0);
         }
         char small[8];
         SharedRejectText(small, sizeof small, SHARED_REJECT_DEPTH_STENCIL);
         CHECK(small[sizeof small - 1] == 0);
      }
   }
}

static void
test_pv_adapter_state(void)
{
   /* 29. 半虚拟化适配器的判定结果（文件头第十七节）：PvAdapterStateFor 对选择结果
    *     的全部组合（选中与否 × 类型查询成功与否 × Paravirtualized 0/1）逐个输入；
    *     没选中或类型不可读时按宿主处理。枚举失败的一行（PvAdapterScanFailLogText）
    *     按三种失败原文各传入一条。Paravirtualized 位到 true/false 的那一步在
    *     Adapter.cpp（要 SDK 的位字段），这里传入它的结果。 */
   {
      char text[384];

      CHECK(PV_ADAPTER_UNKNOWN == 0);   /* Adapter.cpp 的进程内值缺省就是它 */
      for (unsigned bits = 0; bits < 8; bits++) {
         PvAdapterSelection s = {false, 0, 3, false, false};
         s.found = (bits & 1u) != 0;
         s.type_ok = (bits & 2u) != 0;
         s.paravirtualized = (bits & 4u) != 0;
         const PvAdapterState want =
            !s.found || !s.type_ok ? PV_ADAPTER_UNKNOWN
                                   : s.paravirtualized ? PV_ADAPTER_GUEST : PV_ADAPTER_HOST;
         CHECK(PvAdapterStateFor(s) == want);
      }

      /* 枚举失败：写原因，按宿主处理。原因原文取自 Adapter.cpp 的三种失败（gdi32
       * 缺导出、枚举返回错、内存不够），这里各传入一条。 */
      PvAdapterScanFailLogText(text, sizeof text,
                               "gdi32 export D3DKMTQueryAdapterInfo is missing");
      CHECK(strncmp(text, "pv adapter: 0", 13) == 0);
      CHECK(strstr(text, "gdi32 export D3DKMTQueryAdapterInfo is missing") != NULL);
      CHECK(strstr(text, "treating this adapter as not paravirtualized") != NULL);
      PvAdapterScanFailLogText(text, sizeof text, "D3DKMTEnumAdapters2 nt=0xc000000d adapters=0");
      CHECK(strstr(text, "nt=0xc000000d") != NULL);
      PvAdapterScanFailLogText(text, sizeof text, "no memory for a list of 3 adapters");
      CHECK(strstr(text, "no memory for a list of 3 adapters") != NULL);
      /* 没给原因时写 "no reason recorded"，不留空括号 */
      PvAdapterScanFailLogText(text, sizeof text, "");
      CHECK(strstr(text, "no reason recorded") != NULL);
      PvAdapterScanFailLogText(text, sizeof text, NULL);
      CHECK(strstr(text, "no reason recorded") != NULL);
   }
}

static void
test_pv_adapter_entry(void)
{
   /* 29b. 逐个适配器认本 GPU（文件头第十七节）：按 kmod 的做法先
    *      排除间接显示设备，再按私有查询的应答头 'QKGR' 认。输入按开发板原值：
    *      来宾里不是本驱动的那一条 type=0x105（render=1、display=0、
    *      SoftwareDevice=1）；
    *      本 GPU 宿主上 type=0x10b，来宾里还应带
    *      Paravirtualized（bit 7 = 0x80）[SDK: shared/d3dkmthk.h 的 D3DKMT_ADAPTERTYPE]，
    *      所以传入 0x18b（= 0x10b + 0x80；来宾渲染侧的实际值是 0x181，见下面
    *      27c）。LUID 取开发板 d3d11probe 列出的第二个 RK3588 适配器
；不是本驱动那条的 LUID 开发板
    *      没单独取，传入 0 占位。 */
   {
      char text[384];
      PvAdapterEntry e[4];

      memset(e, 0, sizeof e);
      /* [0] 不是本驱动的那一条：类型可读，私有查询失败；LUID 0 = 占位 */
      e[0].luid_high = 0;
      e[0].luid_low = 0;
      e[0].sources = 1;
      e[0].type_nt = 0;
      e[0].type_value = 0x00000105u;
      e[0].indirect = false;
      e[0].paravirtualized = false;
      e[0].render_supported = true;
      e[0].display_supported = false;
      e[0].priv_nt = (long)0xC0000001L;   /* STATUS_UNSUCCESSFUL */
      CHECK(ClassifyPvAdapterEntry(e[0]) == PV_ENTRY_NOT_OURS);

      /* [1] 本 GPU：应答头 'QKGR'，Paravirtualized 置位，渲染位也置位 */
      e[1].luid_high = 0;
      e[1].luid_low = 0x0001f68du;
      e[1].sources = 0;
      e[1].type_nt = 0;
      e[1].type_value = 0x0000018bu;
      e[1].paravirtualized = true;
      e[1].render_supported = true;
      e[1].display_supported = true;
      e[1].priv_nt = 0;
      e[1].priv_magic = PV_ADAPTER_QKGR_MAGIC;
      CHECK(ClassifyPvAdapterEntry(e[1]) == PV_ENTRY_OURS);

      /* 两个适配器：跳过 Hyper-V，选本 GPU（下标 1），判来宾 */
      {
         const PvAdapterSelection s = SelectPvAdapter(e, 2);

         CHECK(s.found);
         CHECK(s.index == 1);
         CHECK(s.count == 2);
         CHECK(PvAdapterStateFor(s) == PV_ADAPTER_GUEST);
         PvAdapterEntryLogText(text, sizeof text, 0, e[0]);
         CHECK(strstr(text, "verdict=not ours") != NULL);
         CHECK(strstr(text, "luid=00000000:00000000") != NULL);
         PvAdapterEntryLogText(text, sizeof text, 1, e[1]);
         CHECK(strstr(text, "verdict=ours") != NULL);
         CHECK(strstr(text, "type=0x0000018b") != NULL);
         PvAdapterPickLogText(text, sizeof text, PV_ADAPTER_GUEST, s, e, "");
         CHECK(strstr(text, "pv adapter: 1") != NULL);
         CHECK(strstr(text, "selected adapter 1 of 2") != NULL);
         CHECK(strstr(text, "luid=00000000:0001f68d") != NULL);
         CHECK(strstr(text, "virtual machine") != NULL);
      }

      /* 只有一个适配器（宿主）：选中 0，Paravirtualized 清零判宿主。
       * 宿主 Mali 的开发板原值是 0x10b（render=1、display=1、PostDevice=1） */
      {
         e[0].type_value = 0x0000010bu;
         e[0].paravirtualized = false;
         e[0].display_supported = true;
         e[0].priv_nt = 0;
         e[0].priv_magic = PV_ADAPTER_QKGR_MAGIC;
         const PvAdapterSelection s = SelectPvAdapter(e, 1);

         CHECK(s.found);
         CHECK(s.index == 0);
         CHECK(PvAdapterStateFor(s) == PV_ADAPTER_HOST);
         PvAdapterPickLogText(text, sizeof text, PV_ADAPTER_HOST, s, e, "");
         CHECK(strstr(text, "pv adapter: 0") != NULL);
         CHECK(strstr(text, "selected adapter 0 of 1") != NULL);
         CHECK(strstr(text, "Value=0x0000010b") != NULL);
      }

      /* 私有查询失败：类型正常也不认，一个都不是本驱动时按宿主处理 */
      {
         e[0].priv_nt = (long)0xC0000001L;
         e[0].priv_magic = 0;
         const PvAdapterSelection s = SelectPvAdapter(e, 1);

         CHECK(!s.found);
         CHECK(PvAdapterStateFor(s) == PV_ADAPTER_UNKNOWN);
         PvAdapterEntryLogText(text, sizeof text, 0, e[0]);
         CHECK(strstr(text, "private query failed") != NULL);
         CHECK(strstr(text, "nt=0xc0000001") != NULL);
         PvAdapterPickLogText(text, sizeof text, PV_ADAPTER_UNKNOWN, s, e, "");
         CHECK(strstr(text, "none of 1 adapters is a render-capable adapter of ours") != NULL);
      }

      /* 类型查询失败：位域不可读，退回只按应答头认；认到了但 Paravirtualized
       * 未知，按宿主处理，日志写原因 */
      {
         e[0].type_nt = (long)0xC000000DL;   /* STATUS_INVALID_PARAMETER */
         e[0].type_value = 0;
         e[0].paravirtualized = false;
         e[0].priv_nt = 0;
         e[0].priv_magic = PV_ADAPTER_QKGR_MAGIC;
         const PvAdapterSelection s = SelectPvAdapter(e, 1);

         CHECK(s.found);
         CHECK(s.index == 0);
         CHECK(!s.type_ok);
         CHECK(PvAdapterStateFor(s) == PV_ADAPTER_UNKNOWN);
         PvAdapterEntryLogText(text, sizeof text, 0, e[0]);
         CHECK(strstr(text, "type query failed") != NULL);
         CHECK(strstr(text, "nt=0xc000000d") != NULL);
         CHECK(strstr(text, "verdict=ours") != NULL);
         PvAdapterPickLogText(text, sizeof text, PV_ADAPTER_UNKNOWN, s, e,
                              "nt=0xc000000d");
         CHECK(strstr(text, "by the 'QKGR' reply") != NULL);
         CHECK(strstr(text, "not paravirtualized") != NULL);
         /* 调用方没填 why 时（Adapter.cpp 只在枚举失败时填），文本用选中项的
          * 返回码补，不写 "no reason recorded" */
         PvAdapterPickLogText(text, sizeof text, PV_ADAPTER_UNKNOWN, s, e, "");
         CHECK(strstr(text, "the adapter type query failed: nt=0xc000000d") != NULL);
         CHECK(strstr(text, "no reason recorded") == NULL);
      }

      /* 间接显示设备：开发板虚拟显示器 type=0x342，私有查询也回 'QKGR'，
       * 按类型先排除 */
      {
         e[0].type_nt = 0;
         e[0].type_value = 0x00000342u;
         e[0].indirect = true;
         e[0].priv_nt = 0;
         e[0].priv_magic = PV_ADAPTER_QKGR_MAGIC;
         CHECK(ClassifyPvAdapterEntry(e[0]) == PV_ENTRY_INDIRECT);
         const PvAdapterSelection s = SelectPvAdapter(e, 1);

         CHECK(!s.found);
         CHECK(PvAdapterStateFor(s) == PV_ADAPTER_UNKNOWN);
         PvAdapterEntryLogText(text, sizeof text, 0, e[0]);
         CHECK(strstr(text, "verdict=indirect display device") != NULL);
         CHECK(strstr(text, "type=0x00000342") != NULL);
      }

      /* 枚举本身失败：写原因并按宿主处理 */
      PvAdapterScanFailLogText(text, sizeof text,
                               "gdi32 export D3DKMTEnumAdapters2 is missing");
      CHECK(strstr(text, "pv adapter: 0") != NULL);
      CHECK(strstr(text, "adapter scan failed") != NULL);
      CHECK(strstr(text, "D3DKMTEnumAdapters2 is missing") != NULL);
   }
}

static void
test_pv_adapter_render_side(void)
{
    /* 29c. 只取渲染侧（文件头第十七节）：来宾里三条适配器的原值
     *      逐条输入。类型值与应答头都按开发板原文：
     *      0x10a 显示侧（render=0 display=1）回 'QKGR'；0x181 渲染侧（render=1
     *      display=0，带 Paravirtualized）回 'QKGR'；0x105 不是本驱动
     *      （render=1 display=0 soft=1），应答头 magic=0x00000002
 的位与应答头见
     *。判据是选第 1 条（下标 1、
     *      LUID 0001f619）、来宾 pv adapter: 1、显示侧那一行 verdict=not ours。
     *      宿主上两条（0x10b 本驱动 render=1 display=1、0x105 不是）仍判 0。 */
   {
      char text[384];
      PvAdapterEntry e[3];

      memset(e, 0, sizeof e);
      /* [0] 显示侧：0x10a = bit1(DisplaySupported) + bit3(PostDevice) */
      e[0].luid_high = 0;
      e[0].luid_low = 0x0001f471u;
      e[0].sources = 0;
      e[0].type_nt = 0;
      e[0].type_value = 0x0000010au;
      e[0].render_supported = false;
      e[0].display_supported = true;
      e[0].priv_nt = 0;
      e[0].priv_magic = PV_ADAPTER_QKGR_MAGIC;
      /* [1] 渲染侧：0x181 = bit0(RenderSupported) + bit7(Paravirtualized) +
       * bit8(ACGSupported) */
      e[1].luid_high = 0;
      e[1].luid_low = 0x0001f619u;
      e[1].sources = 0;
      e[1].type_nt = 0;
      e[1].type_value = 0x00000181u;
      e[1].paravirtualized = true;
      e[1].render_supported = true;
      e[1].display_supported = false;
      e[1].priv_nt = 0;
      e[1].priv_magic = PV_ADAPTER_QKGR_MAGIC;
      /* [2] 不是本驱动：0x105 = bit0(RenderSupported) + bit2(SoftwareDevice) */
      e[2].luid_high = 0;
      e[2].luid_low = 0x0001f52au;
      e[2].sources = 0;
      e[2].type_nt = 0;
      e[2].type_value = 0x00000105u;
      e[2].render_supported = true;
      e[2].display_supported = false;
      e[2].priv_nt = 0;
      e[2].priv_magic = 0x00000002u;   /* 开发板原文：reply magic 0x00000002 */

      /* 逐条判定：显示侧不是"ours"，渲染侧是，第三条不是 */
      CHECK(ClassifyPvAdapterEntry(e[0]) == PV_ENTRY_OURS_DISPLAY);
      CHECK(ClassifyPvAdapterEntry(e[1]) == PV_ENTRY_OURS);
      CHECK(ClassifyPvAdapterEntry(e[2]) == PV_ENTRY_NOT_OURS);

      /* 三条一起选：跳过显示侧，取第 1 条，判来宾 */
      {
         const PvAdapterSelection s = SelectPvAdapter(e, 3);

         CHECK(s.found);
         CHECK(s.index == 1);
         CHECK(s.count == 3);
         CHECK(PvAdapterStateFor(s) == PV_ADAPTER_GUEST);

         PvAdapterEntryLogText(text, sizeof text, 0, e[0]);
         CHECK(strstr(text, "render=0 display=1") != NULL);
         CHECK(strstr(text, "verdict=not ours") != NULL);
         CHECK(strstr(text, "display side of our driver") != NULL);
         CHECK(strstr(text, "verdict=ours") == NULL);
         CHECK(strstr(text, "luid=00000000:0001f471") != NULL);

         PvAdapterEntryLogText(text, sizeof text, 1, e[1]);
         CHECK(strstr(text, "render=1 display=0") != NULL);
         CHECK(strstr(text, "verdict=ours ('QKGR' reply)") != NULL);
         CHECK(strstr(text, "luid=00000000:0001f619") != NULL);

         PvAdapterEntryLogText(text, sizeof text, 2, e[2]);
         CHECK(strstr(text, "type=0x00000105") != NULL);
         CHECK(strstr(text, "verdict=not ours (reply magic 0x00000002, not 'QKGR')") != NULL);

         PvAdapterPickLogText(text, sizeof text, PV_ADAPTER_GUEST, s, e, "");
         CHECK(strstr(text, "pv adapter: 1") != NULL);
         CHECK(strstr(text, "selected adapter 1 of 3") != NULL);
         CHECK(strstr(text, "luid=00000000:0001f619") != NULL);
         CHECK(strstr(text, "render=1 display=0") != NULL);
         CHECK(strstr(text, "Paravirtualized bit set") != NULL);
         CHECK(strstr(text, "Value=0x00000181") != NULL);
      }

      /* 只有显示侧一条时：没有渲染侧可交，按宿主处理，日志写原因 */
      {
         const PvAdapterSelection s = SelectPvAdapter(e, 1);

         CHECK(!s.found);
         CHECK(PvAdapterStateFor(s) == PV_ADAPTER_UNKNOWN);
         PvAdapterPickLogText(text, sizeof text, PV_ADAPTER_UNKNOWN, s, e, "");
         CHECK(strstr(text, "pv adapter: 0") != NULL);
         CHECK(strstr(text, "none of 1 adapters is a render-capable adapter of ours") != NULL);
      }

      /* 宿主两条：0x10b 本驱动（render=1 display=1、没有 Paravirtualized）、
       * 0x105 不是本驱动；取第 0 条，判宿主 */
      {
         PvAdapterEntry h[2];

         memset(h, 0, sizeof h);
         h[0].luid_low = 0x006fcb7fu;
         h[0].type_nt = 0;
         h[0].type_value = 0x0000010bu;
         h[0].render_supported = true;
         h[0].display_supported = true;
         h[0].priv_nt = 0;
         h[0].priv_magic = PV_ADAPTER_QKGR_MAGIC;
         h[1] = e[2];   /* Microsoft Basic Render Driver：0x105，不是本驱动 */
         const PvAdapterSelection s = SelectPvAdapter(h, 2);

         CHECK(s.found);
         CHECK(s.index == 0);
         CHECK(PvAdapterStateFor(s) == PV_ADAPTER_HOST);
         PvAdapterEntryLogText(text, sizeof text, 0, h[0]);
         CHECK(strstr(text, "render=1 display=1 verdict=ours ('QKGR' reply)") != NULL);
         PvAdapterPickLogText(text, sizeof text, PV_ADAPTER_HOST, s, h, "");
         CHECK(strstr(text, "pv adapter: 0") != NULL);
         CHECK(strstr(text, "selected adapter 0 of 2") != NULL);
         CHECK(strstr(text, "Paravirtualized bit clear") != NULL);
         CHECK(strstr(text, "Value=0x0000010b") != NULL);
      }

      /* 类型查询失败时两位不可读，写 render=? display=?；仍按应答头认渲染侧 */
      {
         e[1].type_nt = (long)0xC000000DL;   /* STATUS_INVALID_PARAMETER */
         e[1].type_value = 0;
         const PvAdapterSelection s = SelectPvAdapter(e, 2);

         CHECK(s.found);
         CHECK(s.index == 1);
         CHECK(PvAdapterStateFor(s) == PV_ADAPTER_UNKNOWN);
         PvAdapterEntryLogText(text, sizeof text, 1, e[1]);
         CHECK(strstr(text, "render=? display=? verdict=ours ('QKGR' reply)") != NULL);
      }
   }
}

static void
test_pv_qai_luid(void)
{
   /* 29b. D3D9 打开适配器时从 UMDRIVERPRIVATE 的 VERSION 应答取 LUID
    *      （ParsePvQaiLuid）。应答按契约头的布局拼：20 字节头（'QKGR'、版本 1、
    *      类型 1、PayloadSize）后接载荷，硬件事实在 172 起、flags 在 176、LUID 在
    *      188 与 192。GPU 号 0xA8670005、核掩码 0x50005 是开发板实测的寄存器值，
    *      flags 0x3 是启动设备之后内核报的取值；LUID 取上面第 29 节开发板来宾的
    *      0x0001f68d（宿主上每次开机都变，不另取）。载荷 152 是只认 struct
    *      rkgpu_version 的旧内核，168 是不带 LUID 的一版，缓冲 172 是旧的 D3D12
    *      用户态给的大小。 */
   {
      unsigned char reply[PV_QAI_LUID_REPLY_BYTES];
      auto put32 = [&](unsigned at, unsigned v) {
         reply[at] = (unsigned char)v;
         reply[at + 1] = (unsigned char)(v >> 8);
         reply[at + 2] = (unsigned char)(v >> 16);
         reply[at + 3] = (unsigned char)(v >> 24);
      };
      auto fill = [&](unsigned payload, unsigned flags) {
         memset(reply, 0, sizeof reply);
         put32(0, PV_ADAPTER_QKGR_MAGIC);
         reply[4] = 1;                       /* RKG_QAI_PRIV_VERSION */
         reply[6] = 1;                       /* RKG_QAI_VERSION */
         put32(PV_QAI_PAYLOAD_SIZE_AT, payload);
         memcpy(reply + 20 + 24, "panthor", 8);
         if (payload >= 168u) {
            put32(172, 0xA8670005u);          /* gpu_id */
            put32(PV_QAI_HW_FLAGS_AT, flags);
            put32(180, 0x00050005u);          /* shader_present 低 32 位 */
         }
         if (payload >= 176u) {
            put32(PV_QAI_LUID_LOW_AT, 0x0001f68du);
            put32(PV_QAI_LUID_HIGH_AT, 0u);
         }
      };

      fill(176u, 0x3u);
      PvQaiLuid r = ParsePvQaiLuid(0, reply, sizeof reply);
      CHECK(r.valid && r.reason == PV_LUID_OK);
      CHECK(r.low == 0x0001f68du && r.high == 0u);
      CHECK(r.payload == 176u && r.flags == 0x3u);

      /* HighPart 是有符号的 LONG：负数按 32 位原样带出 */
      put32(PV_QAI_LUID_HIGH_AT, 0xFFFFFFFFu);
      r = ParsePvQaiLuid(0, reply, sizeof reply);
      CHECK(r.valid && r.high == 0xFFFFFFFFu);

      /* LUID 位没置（启动设备之前）：硬件事实有效但没有 LUID */
      fill(176u, 0x1u);
      r = ParsePvQaiLuid(0, reply, sizeof reply);
      CHECK(!r.valid && r.reason == PV_LUID_NOT_SET && r.flags == 0x1u);
      fill(176u, 0x0u);
      r = ParsePvQaiLuid(0, reply, sizeof reply);
      CHECK(!r.valid && r.reason == PV_LUID_NOT_SET);

      /* 载荷 168（到硬件事实为止）与 152（旧内核）：没有 LUID */
      fill(168u, 0x3u);
      r = ParsePvQaiLuid(0, reply, sizeof reply);
      CHECK(!r.valid && r.reason == PV_LUID_SHORT && r.payload == 168u &&
            r.flags == 0x3u);
      fill(152u, 0u);
      r = ParsePvQaiLuid(0, reply, sizeof reply);
      CHECK(!r.valid && r.reason == PV_LUID_SHORT && r.flags == 0u);

      /* 缓冲只有 172 字节、回调失败、空指针、不是本驱动的应答 */
      fill(176u, 0x3u);
      r = ParsePvQaiLuid(0, reply, 172u);
      CHECK(!r.valid && r.reason == PV_LUID_SHORT);
      r = ParsePvQaiLuid((long)0x80004005L, reply, sizeof reply);   /* E_FAIL */
      CHECK(!r.valid && r.reason == PV_LUID_CALL_FAILED);
      r = ParsePvQaiLuid(0, NULL, sizeof reply);
      CHECK(!r.valid && r.reason == PV_LUID_CALL_FAILED);
      put32(0, 0u);
      r = ParsePvQaiLuid(0, reply, sizeof reply);
      CHECK(!r.valid && r.reason == PV_LUID_MAGIC && r.magic == 0u);

      CHECK(strcmp(PvQaiLuidReasonName(PV_LUID_OK), "ok") == 0);
      CHECK(strcmp(PvQaiLuidReasonName(PV_LUID_NOT_SET), "luid-flag-clear") == 0);
      CHECK(strcmp(PvQaiLuidReasonName(PV_LUID_REASON_COUNT), "unknown") == 0);
   }
}

static void
test_registry_switch(void)
{
   /* 30. 开关的第四处来源：宿主驱动的注册表（文件头第十八节）：
    *     读的结果只有"没设 / 开 / 关"三种，原因逐种传入一遍。两个查询类型枚举的
    *     每个取值都传入（SDK 头里 D3DDDI_QUERYADAPTERTYPE 三种、
    *     D3DDDI_QUERYREGISTRY_TYPE 四种），返回状态传入 0～3 与表格外的取值。
    *     Adapter.cpp 用 static_assert 对齐这些号；这里测纯函数本身。 */
   {
      char text[384];
      RegSwitchQuery q;

      /* 请求 = 适配器键 + 注册表查询，回调在、调用成功：值 1 开，其它值关 */
      memset(&q, 0, sizeof q);
      q.query_type = QUERY_REG_TYPE_ADAPTERKEY;
      q.adapter_query_type = QUERY_ADAPTER_TYPE_REGISTRY;
      q.cb_present = true;
      q.status = QUERY_REG_STATUS_SUCCESS;
      q.size = 4;
      q.dword = 1;
      CHECK(ParseAdapterRegistrySwitch(q).state == REG_SWITCH_ON);
      CHECK(ParseAdapterRegistrySwitch(q).why == REG_SWITCH_WHY_VALUE_ON);
      RegSwitchLogText(text, sizeof text, ParseAdapterRegistrySwitch(q));
      CHECK(strstr(text, "reg switch RK_UMD_FL100=1") != NULL);
      CHECK(strstr(text, "REG_DWORD") != NULL);

      q.dword = 0;
      CHECK(ParseAdapterRegistrySwitch(q).state == REG_SWITCH_OFF);
      CHECK(ParseAdapterRegistrySwitch(q).why == REG_SWITCH_WHY_VALUE_OTHER);
      RegSwitchLogText(text, sizeof text, ParseAdapterRegistrySwitch(q));
      CHECK(strstr(text, "reg switch RK_UMD_FL100=0") != NULL);
      CHECK(strstr(text, "no fallback requested") != NULL);
      /* 只认 1：2 与全 1 都不算开 */
      q.dword = 2;
      CHECK(ParseAdapterRegistrySwitch(q).state == REG_SWITCH_OFF);
      q.dword = 0xFFFFFFFFu;
      CHECK(ParseAdapterRegistrySwitch(q).state == REG_SWITCH_OFF);
      RegSwitchLogText(text, sizeof text, ParseAdapterRegistrySwitch(q));
      CHECK(strstr(text, "RK_UMD_FL100=4294967295") != NULL);

      /* 值不存在：系统回 FAIL、不给字节数 */
      q.size = 0;
      q.dword = 0;
      q.status = QUERY_REG_STATUS_FAIL;
      CHECK(ParseAdapterRegistrySwitch(q).state == REG_SWITCH_UNSET);
      CHECK(ParseAdapterRegistrySwitch(q).why == REG_SWITCH_WHY_NOT_FOUND);
      RegSwitchLogText(text, sizeof text, ParseAdapterRegistrySwitch(q));
      CHECK(strstr(text, "reg switch RK_UMD_FL100: not set") != NULL);
      CHECK(strstr(text, "no such value") != NULL);
      CHECK(strstr(text, "the three file sources decide") != NULL);

      /* 长度不对：成功但回执只有 2 字节（REG_EXPAND_SZ 的半个字、WORD 一类） */
      q.status = QUERY_REG_STATUS_SUCCESS;
      q.size = 2;
      CHECK(ParseAdapterRegistrySwitch(q).state == REG_SWITCH_UNSET);
      CHECK(ParseAdapterRegistrySwitch(q).why == REG_SWITCH_WHY_NOT_DWORD);
      RegSwitchLogText(text, sizeof text, ParseAdapterRegistrySwitch(q));
      CHECK(strstr(text, "not a 4-byte REG_DWORD: 2 bytes") != NULL);
      /* 长度 0 的成功回执同样不算 */
      q.size = 0;
      CHECK(ParseAdapterRegistrySwitch(q).why == REG_SWITCH_WHY_NOT_DWORD);

      /* 类型不对：存的是 REG_QWORD / REG_SZ 一类的长值，回执要 8 字节 */
      q.size = 8;
      q.status = QUERY_REG_STATUS_BUFFER_OVERFLOW;
      CHECK(ParseAdapterRegistrySwitch(q).state == REG_SWITCH_UNSET);
      CHECK(ParseAdapterRegistrySwitch(q).why == REG_SWITCH_WHY_NOT_DWORD);
      RegSwitchLogText(text, sizeof text, ParseAdapterRegistrySwitch(q));
      CHECK(strstr(text, "8 bytes") != NULL);
      /* BUFFER_OVERFLOW 但回执说 5 字节（奇数字节，不是 DWORD）同样 */
      q.size = 5;
      CHECK(ParseAdapterRegistrySwitch(q).why == REG_SWITCH_WHY_NOT_DWORD);

      /* 回调失败：HRESULT 为负，回执里的 Status 是调用方清零的，不看它 */
      q.status = QUERY_REG_STATUS_SUCCESS;
      q.size = 4;
      q.dword = 1;
      q.cb_hr = (long)0x80070057L;   /* E_INVALIDARG */
      CHECK(ParseAdapterRegistrySwitch(q).state == REG_SWITCH_UNSET);
      CHECK(ParseAdapterRegistrySwitch(q).why == REG_SWITCH_WHY_CALL_FAILED);
      RegSwitchLogText(text, sizeof text, ParseAdapterRegistrySwitch(q));
      CHECK(strstr(text, "pfnQueryAdapterInfoCb2 returned 0x80070057") != NULL);
      q.cb_hr = (long)0x80004005L;   /* E_FAIL */
      CHECK(ParseAdapterRegistrySwitch(q).why == REG_SWITCH_WHY_CALL_FAILED);
      /* S_OK 不是失败 */
      q.cb_hr = 0;
      CHECK(ParseAdapterRegistrySwitch(q).state == REG_SWITCH_ON);

      /* 0x88760873 = D3DDDIERR_INVALIDHANDLE [SDK: um/d3dumddi.h]。D3D11 运行时
       * 把内核的 STATUS_OBJECT_NAME_NOT_FOUND（0xC0000034，适配器键里没有这个值）
       * 与 STATUS_INVALID_HANDLE（0xC0000008）等几种失败都换成它交给驱动。
       * 驱动分不出是哪一种。开发板实测：值不存在时，探针进程打开适配器期间有一条
       * D3D11 JournalEntry Code=0xC0000034 Message=QueryAdapterInfo（按时刻对上打开期间
       * 这一次读 [推断]）；值设为 1 时，进程第一次打开适配器同样收到 0x88760873，后一次
       * 打开读到 =1。所以打开期间写 not read 并列出两种换算，打开返回后的重读仍是它
       * 才写 not set。文字要装得下 Adapter.cpp 的 384 字节缓冲（本节 text 同样大），
       * 末尾的子串查得到即未截断。 */
      q.cb_hr = (long)0x88760873L;
      q.after_open = false;
      CHECK(ParseAdapterRegistrySwitch(q).state == REG_SWITCH_UNSET);
      CHECK(ParseAdapterRegistrySwitch(q).why == REG_SWITCH_WHY_INVALID_HANDLE);
      RegSwitchLogText(text, sizeof text, ParseAdapterRegistrySwitch(q));
      CHECK(strstr(text, "reg switch RK_UMD_FL100: not read") != NULL);
      CHECK(strstr(text, "no such value") != NULL);
      CHECK(strstr(text, "0x88760873") != NULL);
      CHECK(strstr(text, "D3DDDIERR_INVALIDHANDLE") != NULL);
      CHECK(strstr(text, "STATUS_OBJECT_NAME_NOT_FOUND 0xC0000034") != NULL);
      CHECK(strstr(text, "STATUS_INVALID_HANDLE 0xC0000008") != NULL);
      CHECK(strstr(text, "read again after OpenAdapter returns") != NULL);
      CHECK(strstr(text, "not valid") == NULL);
      CHECK(strlen(text) < sizeof text - 1);
      q.after_open = true;
      CHECK(ParseAdapterRegistrySwitch(q).state == REG_SWITCH_UNSET);
      CHECK(ParseAdapterRegistrySwitch(q).why == REG_SWITCH_WHY_NO_VALUE_HANDLE);
      RegSwitchLogText(text, sizeof text, ParseAdapterRegistrySwitch(q));
      CHECK(strstr(text, "reg switch RK_UMD_FL100: not set") != NULL);
      CHECK(strstr(text, "no such value") != NULL);
      CHECK(strstr(text, "0x88760873") != NULL);
      CHECK(strstr(text, "STATUS_OBJECT_NAME_NOT_FOUND 0xC0000034") != NULL);
      CHECK(strstr(text, "after OpenAdapter returned") != NULL);
      CHECK(strstr(text, "the three file sources decide") != NULL);
      CHECK(strlen(text) < sizeof text - 1);
      /* 同一个错误码只在这一点上特判：值读到了照旧按值判 */
      q.cb_hr = 0;
      CHECK(ParseAdapterRegistrySwitch(q).state == REG_SWITCH_ON);
      q.after_open = false;

      /* 回调缺失：接口低于 2.4 的运行时不给这一项；回执全 0 也不能当成"值 0" */
      q.cb_present = false;
      q.status = 0;
      q.size = 0;
      q.dword = 0;
      CHECK(ParseAdapterRegistrySwitch(q).state == REG_SWITCH_UNSET);
      CHECK(ParseAdapterRegistrySwitch(q).why == REG_SWITCH_WHY_NO_CALLBACK);
      RegSwitchLogText(text, sizeof text, ParseAdapterRegistrySwitch(q));
      CHECK(strstr(text, "no pfnQueryAdapterInfoCb2") != NULL);
      CHECK(strstr(text, "WDDM 2.4") != NULL);

      /* 请求不是"适配器键 + 注册表查询"：四个键号、三个查询类型号都传入一遍 */
      q.cb_present = true;
      q.status = QUERY_REG_STATUS_SUCCESS;
      q.size = 4;
      q.dword = 1;
      const unsigned keys[] = {QUERY_REG_TYPE_SERVICEKEY, QUERY_REG_TYPE_ADAPTERKEY,
                               QUERY_REG_TYPE_DRIVERSTOREPATH,
                               QUERY_REG_TYPE_DRIVERIMAGEPATH};
      for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; i++) {
         q.query_type = keys[i];
         const RegSwitchRead r = ParseAdapterRegistrySwitch(q);
         if (keys[i] == QUERY_REG_TYPE_ADAPTERKEY) {
            CHECK(r.state == REG_SWITCH_ON);
         } else {
            CHECK(r.state == REG_SWITCH_UNSET);
            CHECK(r.why == REG_SWITCH_WHY_WRONG_QUERY);
         }
      }
      q.query_type = QUERY_REG_TYPE_ADAPTERKEY;
      const unsigned atypes[] = {QUERY_ADAPTER_TYPE_DRIVERPRIVATE,
                                 QUERY_ADAPTER_TYPE_REGISTRY,
                                 QUERY_ADAPTER_TYPE_APPBLOB};
      for (unsigned i = 0; i < sizeof atypes / sizeof atypes[0]; i++) {
         q.adapter_query_type = atypes[i];
         const RegSwitchRead r = ParseAdapterRegistrySwitch(q);
         if (atypes[i] == QUERY_ADAPTER_TYPE_REGISTRY) {
            CHECK(r.state == REG_SWITCH_ON);
         } else {
            CHECK(r.state == REG_SWITCH_UNSET);
            CHECK(r.why == REG_SWITCH_WHY_WRONG_QUERY);
         }
      }
      RegSwitchLogText(text, sizeof text, ParseAdapterRegistrySwitch(q));
      CHECK(strstr(text, "another key or another query type") != NULL);

      /* 返回状态：SDK 的 0～2 之外是 3（MAX）与表外值，都按没设处理 */
      q.query_type = QUERY_REG_TYPE_ADAPTERKEY;
      q.adapter_query_type = QUERY_ADAPTER_TYPE_REGISTRY;
      q.status = 3;
      CHECK(ParseAdapterRegistrySwitch(q).why == REG_SWITCH_WHY_STATUS);
      q.status = 0x7fffffffu;
      CHECK(ParseAdapterRegistrySwitch(q).why == REG_SWITCH_WHY_STATUS);
      CHECK(ParseAdapterRegistrySwitch(q).state == REG_SWITCH_UNSET);
      RegSwitchLogText(text, sizeof text, ParseAdapterRegistrySwitch(q));
      CHECK(strstr(text, "unexpected registry query status 2147483647") != NULL);

      /* 没读过（Adapter.cpp 的进程内值缺省）时也是没设，日志说明还没读 */
      RegSwitchRead none;
      memset(&none, 0, sizeof none);
      CHECK(none.state == REG_SWITCH_UNSET);
      CHECK(none.why == REG_SWITCH_WHY_NOT_READ);
      RegSwitchLogText(text, sizeof text, none);
      CHECK(strstr(text, "not read yet") != NULL);
   }
}

static void
test_shared_open_shape(void)
{
   /* 31. 共享纹理的打开方目标还原（SharedOpenShapeOf，文件头
    *     第十九节）。四组合 = 探针 -sharex 扩展项表（d3d11probe.c 的 sx_item
    *     ext[]）的四个形状：1 层 1 mip（sharex_base / sharex_uav）、1 层 7 mip
    *     （sharex_mips）、4 层 1 mip（sharex_array）、4 层 7 mip
    *     （sharex_mips_array）。
    *     开发板输入：纹理 64x64、格式 R8G8B8A8_UNORM（探针 RT_SIZE = 64、默认
    *     格式 r8g8b8a8_unorm），四项都带 MISC_SHARED、绑 RT|SRV；开发板
    *     sharex_array（4 层 1 mip）与 sharex_mips_array（4 层 7 mip）在子进程里
    *     触发 Resource.cpp 的 ResourceCopy 目标断言，sharex_mips（1 层 7 mip）通过——两边
    *     的目标都是 PIPE_TEXTURE_2D，一致
。 */
   {
      const struct {
         unsigned layers;
         unsigned mips;
         unsigned want_target;
      } cases[] = {
         { 1u, 1u, SHARED_TARGET_2D },
         { 1u, 7u, SHARED_TARGET_2D },
         { 4u, 1u, SHARED_TARGET_2D_ARRAY },
         { 4u, 7u, SHARED_TARGET_2D_ARRAY },
      };
      for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
         const SharedOpenShape s = SharedOpenShapeOf(cases[i].layers, cases[i].mips);
         CHECK(s.target == cases[i].want_target);
         CHECK(s.array_size == cases[i].layers);
         CHECK(s.last_level == cases[i].mips - 1);
         /* 口径对照：创建方（Resource.cpp 的 translate_texture_target 的二维分支：
          * 层数 > 1 → PIPE_TEXTURE_2D_ARRAY）按同一个层数给同一个目标。两边
          * 类型一致，ResourceCopy 的
          * assert(dst_resource->target == src_resource->target) 才不会再触发 */
         const unsigned creator_target =
            (cases[i].layers > 1) ? SHARED_TARGET_2D_ARRAY : SHARED_TARGET_2D;
         CHECK(s.target == creator_target);
      }

      /* 单 mip、单层：三个值与改前逐位相同（目标写死 PIPE_TEXTURE_2D、层数与
       * mip 级数照私有数据还原）——单 mip、单层的共享路径不变 */
      {
         const SharedOpenShape s = SharedOpenShapeOf(1u, 1u);
         CHECK(s.target == SHARED_TARGET_2D);
         CHECK(s.array_size == 1u);
         CHECK(s.last_level == 0u);
      }

      /* 越界与 0：私有数据是跨进程来的，kmod 的打开档已核层数 1..2048、mip
       * 1..15，到不了这里；纯函数给作为最后的处理值（层数 0 按单层、mip 0 按 0 级） */
      {
         const SharedOpenShape s = SharedOpenShapeOf(0u, 0u);
         CHECK(s.target == SHARED_TARGET_2D);
         CHECK(s.array_size == 0u);
         CHECK(s.last_level == 0u);
      }

      /* 上限边界：层数 2048（SHARED_MAX_ARRAY_SIZE）、mip 15
       * （SHARED_MAX_MIP_LEVELS）——目标照层数走，级数照数还原 */
      {
         const SharedOpenShape s =
            SharedOpenShapeOf(SHARED_MAX_ARRAY_SIZE, SHARED_MAX_MIP_LEVELS);
         CHECK(s.target == SHARED_TARGET_2D_ARRAY);
         CHECK(s.array_size == SHARED_MAX_ARRAY_SIZE);
         CHECK(s.last_level == SHARED_MAX_MIP_LEVELS - 1);
      }
   }
}

static void
test_fl11_switch_and_level(void)
{
   /* 32. 功能等级测试开关与等级取出（D11 工作流，文件头第二十节）：开关取值
    *     不设、1、0、true、" 1"、11；与回退开关（RK_UMD_FL100）开、D3D11.1 接口
    *     开关（RK_UMD_D3D11）关的组合；3DPIPELINESUPPORT 的值（最高档 10_1、
    *     11_0、11_1、12_x 与表外值）；129 着色器能力的计算位按最终最高档报，
    *     到 11_0 或 11_1 才报；D3D11DDI_3DPIPELINELEVEL 的每个值（0～8，含
    *     9_x 的 4～6 与 12_0、12_1 的 7、8）经取出函数后的存值与日志文本。
    *     缺省最高档 = min(11_1, 关闭开关的上限, 预核结论)，测试开关只免预核；
    *     最高档仍在 10_x 时 130 报 0x3、129 全 0（第 18 节的原值用例）。 */
   {
      /* 开关取值（Fl11SwitchIsOn(false, true, env)）：恰为 "1" 才开，EnvFlagIsOne
       * 的严格判法（不认 0、空串、true、带空格、其它数字、超长、未设） */
      CHECK(Fl11SwitchIsOn(false, true, "1"));
      CHECK(!Fl11SwitchIsOn(false, true, NULL));    /* 不设：缺省关 */
      CHECK(!Fl11SwitchIsOn(false, true, ""));      /* 空串 */
      CHECK(!Fl11SwitchIsOn(false, true, "0"));
      CHECK(!Fl11SwitchIsOn(false, true, "true"));
      CHECK(!Fl11SwitchIsOn(false, true, " 1"));    /* 前导空格 */
      CHECK(!Fl11SwitchIsOn(false, true, "1 "));    /* 尾随空格 */
      CHECK(!Fl11SwitchIsOn(false, true, "11"));    /* 其它取值 */
      CHECK(!Fl11SwitchIsOn(false, true, "1x"));

      /* 组合：回退开关最优先（RK_UMD_FL100 开着时 env=1 也不开）；D3D11.1 接口
       * 开关关着时同样不开。两道前置没过时环境变量的取值不影响结果。 */
      CHECK(!Fl11SwitchIsOn(true, true, "1"));
      CHECK(!Fl11SwitchIsOn(true, false, "1"));
      CHECK(!Fl11SwitchIsOn(false, false, "1"));
      CHECK(!Fl11SwitchIsOn(true, true, NULL));
      CHECK(!Fl11SwitchIsOn(true, false, NULL));
      CHECK(!Fl11SwitchIsOn(false, false, NULL));

      /* 3DPIPELINESUPPORT（GetCaps 130 类的值）：highest = 最高要报的档。
       * 最高档为 10_1 时报 10_0 与 10_1 两位（0x3）；11_0 加 1 << 2；11_1
       * 再加 1 << 3；12_x 及以上按 11_1 算（本驱动不报 12_x）；回退开关开着回 0。 */
      CHECK(PipelineSupportCaps(true, 0u) == 0x3u);   /* highest 低于 10_1：fl101 开着仍报两档 */
      CHECK(PipelineSupportCaps(true, 1u) == 0x3u);   /* 最高档 10_1：关闭开关退到 10_1 时 */
      CHECK(PipelineSupportCaps(true, 2u) == 0x7u);   /* 11_0 */
      CHECK(PipelineSupportCaps(true, 3u) == 0xFu);   /* 11_1：测试开关或预核到 11_1 时 */
      CHECK(PipelineSupportCaps(true, 4u) == 0xFu);   /* 9_1 的枚举值比 11_0 大，仍只报到 11_1 */
      CHECK(PipelineSupportCaps(true, 7u) == 0xFu);   /* 12_0 */
      CHECK(PipelineSupportCaps(true, 8u) == 0xFu);   /* 12_1 */
      CHECK(PipelineSupportCaps(true, 9u) == 0xFu);   /* 表外值 */
      CHECK(PipelineSupportCaps(false, 1u) == 0u);    /* 回退开关开着 */
      CHECK(PipelineSupportCaps(false, 3u) == 0u);

      /* 129（D3D11DDICAPS_SHADER）：最终最高档仍在 10_x 时全 0；到 11_0 或 11_1
       * 时报计算位——FL 11_x 的设备必须有计算，运行时拿这一位核，全 0 就不认
       * 11_x 设备（PC 实测；参照 ref/virtio-win-mesa 的 GetCaps 同位，MIT）。
       * 同一档还报模板参考值位（0x10）：11_x 的像素着色器可以写
       * SV_StencilRef；以及附加格式的有类型读位（0x20）：15 个成组格式与可选
       * 格式的有类型读可用。双精度照旧不报；D3D11.1 接口开关关着时不答。 */
      {
         unsigned w;
         unsigned nw;
         CHECK(D3D11CapsAnswer(129u, true, false, &w, &nw) && nw == 1 && w == 0u);
         CHECK(D3D11CapsAnswer(129u, true, true, &w, &nw) && nw == 1 &&
               w == (CAPS_SHADER_COMPUTE_4X | CAPS_SHADER_SPECIFIED_STENCIL_REF |
                     CAPS_SHADER_TYPED_UAV_LOAD_ADDITIONAL_FORMATS));
         CHECK(CAPS_SHADER_SPECIFIED_STENCIL_REF == 0x10u);
         CHECK(CAPS_SHADER_TYPED_UAV_LOAD_ADDITIONAL_FORMATS == 0x20u);
         CHECK(D3D11CapsAnswer(129u, false, true, &w, &nw) == false);
         CHECK(D3D11CapsAnswer(131u, true, true, &w, &nw) && nw == 2);   /* 其余类不受 fl11 影响 */
      }

      /* 等级取出与日志：0～8 每档把 Flags 原样输入（5 位等级摊在 0xCE 上，低 3
       * 位在 0xE 移 1 位、高 2 位在 0xC0 移 3 位 [SDK: um/d3d10umddi.h 的
       * D3D11DDI_EXTRACT_3DPIPELINELEVEL_FROM_FLAGS]；与 WDK 宏同判的 static_assert
       * 在 Device.cpp）。存值 = Device::pipeline_level 的写入值，日志文本 =
       * Fl3DPipelineLevelName。 */
      static const struct {
         unsigned flags;
         unsigned level;       /* 存值 */
         const char *name;     /* 日志文本 */
      } lv[9] = {
         { 0x00u, 0u, "10_0" },
         { 0x02u, 1u, "10_1" },
         { 0x04u, 2u, "11_0" },
         { 0x06u, 3u, "11_1" },
         { 0x08u, 4u, "9_1" },
         { 0x0Au, 5u, "9_2" },
         { 0x0Cu, 6u, "9_3" },
         { 0x0Eu, 7u, "12_0" },
         { 0x40u, 8u, "12_1" },
      };
      for (unsigned i = 0; i < sizeof lv / sizeof lv[0]; i++) {
         const unsigned got = Extract3DPipelineLevel(lv[i].flags);
         CHECK(got == lv[i].level);
         CHECK(Fl3DPipelineLevelName(got) == lv[i].name);   /* 字面量，比指针即可 */
      }
      /* 真实输入：电脑实测 11_0 设备的 Flags 是 0x00000004，11_1 设备是
       * 0x00000006（软件驱动模块的整链，见
       * rk3588gpu-win/docs/d3d11/fl11-1/reporting-11-1/testing.md）。名字与上面的逐值表同一份
       * 字面量。 */
      static const unsigned measured_flags[2] = { 0x00000004u, 0x00000006u };
      for (unsigned i = 0; i < 2; i++) {
         const unsigned got = Extract3DPipelineLevel(measured_flags[i]);
         CHECK(got == lv[2 + i].level);
         CHECK(Fl3DPipelineLevelName(got) == lv[2 + i].name);
      }

      /* 无关标志位不进等级：运行时还会送 SINGLE_THREADED 等位 */
      CHECK(Extract3DPipelineLevel(0x1Au) == 5u);   /* 0x10 在场 + 9_2 的 0x8|0x2 */
      CHECK(Extract3DPipelineLevel(0x50u) == 8u);   /* 0x10 在场 + 12_1 的 0x40 */
      CHECK(Extract3DPipelineLevel(0xFFFFFFFFu) == 31u);   /* 全 1：五个位都收 */
      /* 名字表没覆盖的取值回 "?"（日志行另带数值，不丢信息） */
      const char *const unknown_name = "?";
      CHECK(Fl3DPipelineLevelName(9u) == unknown_name);
      CHECK(Fl3DPipelineLevelName(31u) == unknown_name);

      /* 11_x 判定：0～8 逐值只有 11_0（2）与 11_1（3）为真。9_x 的枚举值比
       * 11_0 大、12_x 更大，逐值判断才不会把 9_x 判成 11_x。表外值不为真。 */
      for (unsigned level = 0; level <= 8; ++level)
         CHECK(Is11PipelineLevel(level) == (level == 2u || level == 3u));
      CHECK(!Is11PipelineLevel(9u));
      CHECK(!Is11PipelineLevel(31u));
      /* 真实输入：电脑实测 11_0 与 11_1 设备的 Flags 分别取出 2 与 3 */
      CHECK(Is11PipelineLevel(Extract3DPipelineLevel(0x00000004u)));
      CHECK(Is11PipelineLevel(Extract3DPipelineLevel(0x00000006u)));
      CHECK(!Is11PipelineLevel(Extract3DPipelineLevel(0x0u)));
      CHECK(!Is11PipelineLevel(Extract3DPipelineLevel(0x2u)));
      CHECK(!Is11PipelineLevel(Extract3DPipelineLevel(0x8u)));
   }
}

static void
test_ddi_limit_switch(void)
{
   /* 33. 接口档开关 RK_UMD_DDI（D11-OPT 工作流，文件头第二十一节）：
    *     六个字面量与不认识的取值逐个传入 DdiLimitFromEnv；缺省 26 与三处关闭
    *     开关的优先次序（EvaluateDdiLimit）；上限每档报出的条数与次序；与
    *     回退开关、D3D11.1 接口开关的组合；关闭开关命中时回到起点（接口档
     *     111）的 7 项。 */
   {
      /* 取值：恰为六个字面量才认；"111" 是有效取值（关闭开关，报 7 项）。
       * 其它取值按不设处理（缺省 26）且 invalid 为真。 */
      static const struct {
         const char *env;
         DdiLimit limit;
         bool invalid;
      } vals[] = {
         { NULL,   DDI_LIMIT_26,  false },   /* 不设：缺省 26 */
         { "",     DDI_LIMIT_26,  true },    /* 空串 */
         { "111",  DDI_LIMIT_111, false },
         { "13",   DDI_LIMIT_13,  false },
         { "20",   DDI_LIMIT_20,  false },
         { "21",   DDI_LIMIT_21,  false },
         { "22",   DDI_LIMIT_22,  false },
         { "26",   DDI_LIMIT_26,  false },
         { "0",    DDI_LIMIT_26,  true },
         { " 26",  DDI_LIMIT_26,  true },    /* 前导空格 */
         { "26 ",  DDI_LIMIT_26,  true },    /* 尾随空格 */
         { "260",  DDI_LIMIT_26,  true },    /* 多余字符 */
         { "1",    DDI_LIMIT_26,  true },
         { "13x",  DDI_LIMIT_26,  true },
         { "1111", DDI_LIMIT_26,  true },
      };
      for (size_t i = 0; i < sizeof vals / sizeof vals[0]; i++) {
         bool inv = false;
         const DdiLimit got = DdiLimitFromEnv(vals[i].env, &inv);
         CHECK(got == vals[i].limit);
         CHECK(inv == vals[i].invalid);
      }

      /* 关闭开关与优先次序：环境变量 → 固定路径 → DLL 同目录，前面的赢。
       * 环境变量选了一档时两处文件都不改结果；不认得时按不设处理，文件命中
       * 回 111，都没有时取缺省 26。 */
      {
         static const struct {
            const char *env;
            bool fixed_off;
            bool dll_off;
            DdiLimit want;
            bool want_invalid;
            DdiSwitchSource want_src;
         } rows[] = {
            { NULL,  false, false, DDI_LIMIT_26,  false, DDI_SWITCH_DEFAULT },
            { NULL,  true,  false, DDI_LIMIT_111, false, DDI_SWITCH_OFF_FIXED_FILE },
            { NULL,  false, true,  DDI_LIMIT_111, false, DDI_SWITCH_OFF_DLL_FILE },
            { NULL,  true,  true,  DDI_LIMIT_111, false, DDI_SWITCH_OFF_FIXED_FILE },
            { "26",  true,  true,  DDI_LIMIT_26,  false, DDI_SWITCH_ENV },
            { "13",  true,  true,  DDI_LIMIT_13,  false, DDI_SWITCH_ENV },
            { "111", false, false, DDI_LIMIT_111, false, DDI_SWITCH_ENV },
            { "111", true,  true,  DDI_LIMIT_111, false, DDI_SWITCH_ENV },
            { "0",   false, false, DDI_LIMIT_26,  true,  DDI_SWITCH_INVALID_ENV },
            { "0",   true,  false, DDI_LIMIT_111, true,  DDI_SWITCH_OFF_FIXED_FILE },
            { "0",   false, true,  DDI_LIMIT_111, true,  DDI_SWITCH_OFF_DLL_FILE },
            { "",    false, false, DDI_LIMIT_26,  true,  DDI_SWITCH_INVALID_ENV },
            { " 26", false, false, DDI_LIMIT_26,  true,  DDI_SWITCH_INVALID_ENV },
            { "260", false, false, DDI_LIMIT_26,  true,  DDI_SWITCH_INVALID_ENV },
         };
         for (size_t r = 0; r < sizeof rows / sizeof rows[0]; r++) {
            bool inv = false;
            DdiSwitchSource src = DDI_SWITCH_DEFAULT;
            const DdiLimit got = EvaluateDdiLimit(
               rows[r].env, rows[r].fixed_off, rows[r].dll_off, &inv, &src);
            CHECK(got == rows[r].want);
            CHECK(inv == rows[r].want_invalid);
            CHECK(src == rows[r].want_src);
         }
      }

      /* 日志名：开关行里写的原文。 */
      CHECK(strcmp(DdiLimitName(DDI_LIMIT_111), "111") == 0);
      CHECK(strcmp(DdiLimitName(DDI_LIMIT_13), "13") == 0);
      CHECK(strcmp(DdiLimitName(DDI_LIMIT_20), "20") == 0);
      CHECK(strcmp(DdiLimitName(DDI_LIMIT_21), "21") == 0);
      CHECK(strcmp(DdiLimitName(DDI_LIMIT_22), "22") == 0);
      CHECK(strcmp(DdiLimitName(DDI_LIMIT_26), "26") == 0);

      /* 版本表：上限每档的条数与次序。前 7 项与起点的开列表逐项相同；
       * 之后按档追加一项。 */
      static const unsigned long long head[7] = {
         0x000a000100040000ull, 0x000a000600000000ull, 0x000a000900000000ull,
         0x000a000200010000ull, 0x000a000700000000ull, 0x000a000a00000000ull,
         0x000b000f00000000ull,
      };
      /* 1.3、2.0、2.1、2.2、2.6 的五项，按追加次序（[SDK: um/d3d10umddi.h:
       * 7796-7800、:7805-7860、]；Adapter.cpp 用 static_assert
       * 对齐）。 */
      static const unsigned long long tail_in_order[5] = {
         0x000b001000010000ull, 0x000b002000090000ull,
         0x000b002200020000ull, 0x000b002300050000ull,
         0x000b002700040000ull,
      };
      static const struct {
         DdiLimit limit;
         unsigned want_n;          /* 报出的条数 */
      } tiers[] = {
         { DDI_LIMIT_111, 7 },
         { DDI_LIMIT_13, 8 },
         { DDI_LIMIT_20, 9 },
         { DDI_LIMIT_21, 10 },
         { DDI_LIMIT_22, 11 },
         { DDI_LIMIT_26, 12 },
      };
      for (size_t t = 0; t < sizeof tiers / sizeof tiers[0]; t++) {
         unsigned long long got[14];
         const unsigned n = SupportedDDIVersions(
            true, true, tiers[t].limit, got);
         CHECK(n == tiers[t].want_n);
         for (unsigned i = 0; i < 7; i++)
            CHECK(got[i] == head[i]);
         for (unsigned i = 0; i + 7 < n; i++)
            CHECK(got[7 + i] == tail_in_order[i]);
      }

      /* 类型 152 的运行时询问判据（反汇编，见 vp-rt-index/design.md）：接口序号
       * 大于 7，或序号为 7（2.0）且构建号不小于 7。本驱动报的六档里 2.0 是构建 9，
       * 2.1 起序号都大于 7，所以 2.0 现为真、1.3 及以下为假。另传入一个构建号 6 与
       * 7 的 2.0，核边界。 */
      {
         static const struct {
            unsigned long long version;
            bool want;
         } rows[] = {
            { DDI_SUPPORTED_D3D11_1, false },
            { DDI_SUPPORTED_D3DWDDM1_3, false },
            { DDI_SUPPORTED_D3DWDDM2_0, true },
            { DDI_SUPPORTED_D3DWDDM2_1, true },
            { DDI_SUPPORTED_D3DWDDM2_2, true },
            { DDI_SUPPORTED_D3DWDDM2_6, true },
            { 0x000b002000060000ull, false },   /* 2.0 构建 6：差一 */
            { 0x000b002000070000ull, true },    /* 2.0 构建 7：恰好满足 */
         };

         CHECK(DdiVersionRank(DDI_SUPPORTED_D3D11_1) == 5);
         CHECK(DdiVersionRank(DDI_SUPPORTED_D3DWDDM1_3) == 6);
         CHECK(DdiVersionRank(DDI_SUPPORTED_D3DWDDM2_0) == 7);
         CHECK(DdiVersionRank(DDI_SUPPORTED_D3DWDDM2_1) == 8);
         CHECK(DdiVersionRank(DDI_SUPPORTED_D3DWDDM2_2) == 10);
         CHECK(DdiVersionRank(DDI_SUPPORTED_D3DWDDM2_6) == 15);
         CHECK(DdiVersionBuild(DDI_SUPPORTED_D3DWDDM2_0) == 9);

         for (size_t r = 0; r < sizeof rows / sizeof rows[0]; r++)
            CHECK(VpRtIndexFromAnyShaderQueried(rows[r].version) == rows[r].want);
      }

      /* 回退开关开着：只有 10.0 的三项，任何上限都不追加；D3D11.1 接口开关
       * 关着：只报 10.x 的六项，任何上限都不追加。 */
      {
         unsigned long long got[14];
         CHECK(SupportedDDIVersions(false, true, DDI_LIMIT_26, got) == 3);
         CHECK(got[0] == head[0] && got[1] == head[1] && got[2] == head[2]);
         CHECK(SupportedDDIVersions(true, false, DDI_LIMIT_26, got) == 6);
         for (unsigned i = 0; i < 6; i++)
            CHECK(got[i] == head[i]);
      }

      /* 缺省 26：不设时报 12 项，前 7 项与起点相同，尾项按 1.3～2.6 追加；
       * 显式 111 是关闭开关，报 7 项，与起点逐项相同。 */
      {
         unsigned long long a[14], b[14];
         bool inv_a = true, inv_b = true;
         const DdiLimit la = DdiLimitFromEnv(NULL, &inv_a);
         const DdiLimit lb = DdiLimitFromEnv("111", &inv_b);
         CHECK(la == DDI_LIMIT_26 && lb == DDI_LIMIT_111);
         CHECK(!inv_a && !inv_b);
         CHECK(SupportedDDIVersions(true, true, la, a) == 12);
         CHECK(SupportedDDIVersions(true, true, lb, b) == 7);
         for (unsigned i = 0; i < 7; i++)
            CHECK(b[i] == head[i]);
         for (unsigned i = 0; i < 12; i++)
            CHECK(a[i] == (i < 7 ? head[i] : tail_in_order[i - 7]));
      }
   }
}

static void
test_mappable_default(void)
{
   /* 34. 带 CPU 访问标志的默认缓冲的建立判定（D11-OPT 工作流，文件头第二十五
    *     节）：MapFlags 的每个取值、Usage 的每个取值、维度、绑定位、MiscFlags
    *     与采样数逐值传入 MappableDefaultVerdictFor；真实输入取三份建资源参数：电脑上
    *     `-swdll 13` 运行 opt_map_buf 时运行时送的两份（SRV + CPU 写、UAV + CPU 读），
    *     以及开发板上 Edge 的 D3D11 后端送的一份（UAV + CPU 读写、带
    *     BUFFER_ALLOW_RAW_VIEWS）。 */
   {
      /* 真实输入（电脑实测，`-swdll 13` 的 opt_map_buf，驱动日志的
       * CreateResource11 行）：输入缓冲 Usage=0（DEFAULT）、BindFlags=0x8
       * （SHADER_RESOURCE）、MapFlags=0x1（CPU 写）、MiscFlags=0、维度 1
       * （BUFFER）、单采样；输出缓冲 BindFlags=0x100（UNORDERED_ACCESS）、
       * MapFlags=0x2（CPU 读）。两份都收下。 */
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, 1u, 1u, 0x1u) ==
            MAPPABLE_DEFAULT_OK);
      CHECK(MappableDefaultVerdictFor(0u, 0x100u, 0u, 1u, 1u, 0x2u) ==
            MAPPABLE_DEFAULT_OK);
      /* 真实输入（开发板实测，Edge 的 D3D11 后端建的缓冲）：Usage=0、
       * BindFlags=0x100（UNORDERED_ACCESS）、MiscFlags=0x20
       * （BUFFER_ALLOW_RAW_VIEWS）、MapFlags=0x3（CPU 读写）、维度 1
       * （BUFFER）、单采样。运行库把它交给驱动，驱动收下。 */
      CHECK(MappableDefaultVerdictFor(0u, 0x100u, 0x20u, 1u, 1u, 0x3u) ==
            MAPPABLE_DEFAULT_OK);
      /* 两个绑定位同时用、两个 CPU 访问位同时用也收下。 */
      CHECK(MappableDefaultVerdictFor(0u, 0x108u, 0u, 1u, 1u, 0x3u) ==
            MAPPABLE_DEFAULT_OK);
      /* 不带绑定位（只当拷贝源/目标）也收下：规则只限制"能用哪些位"。 */
      CHECK(MappableDefaultVerdictFor(0u, 0u, 0u, 1u, 1u, 0x3u) ==
            MAPPABLE_DEFAULT_OK);

      /* MapFlags 每个取值：0 表示不是这一类资源（走原路径），1/2/3 是 CPU 访问，
       * 表外位（4、0x80000000、全 1）里没有 CPU 访问位时同样不算。 */
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, 1u, 1u, 0u) ==
            MAPPABLE_DEFAULT_NONE);
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, 1u, 1u, 0x4u) ==
            MAPPABLE_DEFAULT_NONE);
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, 1u, 1u, 0x80000000u) ==
            MAPPABLE_DEFAULT_NONE);
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, 1u, 1u, 0xFFFFFFFFu) ==
            MAPPABLE_DEFAULT_OK);   /* 低两位在场 */

      /* Usage 每个取值：只有 DEFAULT（0）是这一类资源，IMMUTABLE / DYNAMIC /
       * STAGING 与表外值都走原路径（DYNAMIC、STAGING 本来就可映射）。 */
      for (unsigned usage = 0; usage <= 4; ++usage) {
         const MappableDefaultVerdict want =
            usage == 0u ? MAPPABLE_DEFAULT_OK : MAPPABLE_DEFAULT_NONE;
         CHECK(MappableDefaultVerdictFor(usage, 0x8u, 0u, 1u, 1u, 0x1u) == want);
      }
      CHECK(MappableDefaultVerdictFor(0xFFFFFFFFu, 0x8u, 0u, 1u, 1u, 0x1u) ==
            MAPPABLE_DEFAULT_NONE);

      /* 维度 0～6 与表外值：只有 BUFFER（1）收下，其余是拒绝（默认纹理的映射
       * 是 MapOnDefaultTextures，本驱动不报）。 */
      for (unsigned dim = 0; dim <= 6; ++dim) {
         const MappableDefaultVerdict want =
            dim == 1u ? MAPPABLE_DEFAULT_OK : MAPPABLE_DEFAULT_REJECT_DIMENSION;
         CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, dim, 1u, 0x1u) == want);
      }
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, 7u, 1u, 0x1u) ==
            MAPPABLE_DEFAULT_REJECT_DIMENSION);

      /* 绑定位逐位：SHADER_RESOURCE（0x8）与 UNORDERED_ACCESS（0x100）收下，
       * 其余每一位单独出现都拒。 */
      {
         static const unsigned other_binds[] = {
            0x1u, 0x2u, 0x4u, 0x10u, 0x20u, 0x40u, 0x80u, 0x200u,
            0x400u, 0x800u, 0x1000u, 0x8000u, 0x20000u, 0x40000u,
         };
         for (size_t i = 0; i < sizeof other_binds / sizeof other_binds[0]; ++i)
            CHECK(MappableDefaultVerdictFor(0u, other_binds[i], 0u, 1u, 1u, 0x1u) ==
                  MAPPABLE_DEFAULT_REJECT_BIND);
         /* 允许的两位与别的位混用同样拒。 */
         CHECK(MappableDefaultVerdictFor(0u, 0x8u | 0x40u, 0u, 1u, 1u, 0x1u) ==
               MAPPABLE_DEFAULT_REJECT_BIND);
         CHECK(MappableDefaultVerdictFor(0u, 0xFFFFFFFFu, 0u, 1u, 1u, 0x1u) ==
               MAPPABLE_DEFAULT_REJECT_BIND);
      }

      /* MiscFlags：功能规格放行 BUFFER_ALLOW_RAW_VIEWS（0x20）与
       * BUFFER_STRUCTURED（0x40），这两位单独出现都收下；其余位单独出现都拒。 */
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0x20u, 1u, 1u, 0x1u) ==
            MAPPABLE_DEFAULT_OK);
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0x40u, 1u, 1u, 0x1u) ==
            MAPPABLE_DEFAULT_OK);
      {
         static const unsigned misc_bits[] = {
            0x1u, 0x2u, 0x4u, 0x8u, 0x10u, 0x80u,
            0x100u, 0x200u, 0x400u, 0x800u, 0x1000u, 0x2000u,
            0x4000u, 0x8000u, 0x10000u, 0x20000u, 0x40000u, 0x80000u,
         };
         for (size_t i = 0; i < sizeof misc_bits / sizeof misc_bits[0]; ++i)
            CHECK(MappableDefaultVerdictFor(0u, 0x8u, misc_bits[i], 1u, 1u, 0x1u) ==
                  MAPPABLE_DEFAULT_REJECT_MISC);
         CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0xFFFFFFFFu, 1u, 1u, 0x1u) ==
               MAPPABLE_DEFAULT_REJECT_MISC);
      }

      /* 采样数：单采样（0 与 1）收下，2、4、8 与表外值拒。 */
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, 1u, 0u, 0x1u) ==
            MAPPABLE_DEFAULT_OK);
      for (unsigned n = 2; n <= 8; n *= 2)
         CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, 1u, n, 0x1u) ==
               MAPPABLE_DEFAULT_REJECT_SAMPLES);
      CHECK(MappableDefaultVerdictFor(0u, 0x8u, 0u, 1u, 0xFFFFFFFFu, 0x1u) ==
            MAPPABLE_DEFAULT_REJECT_SAMPLES);

      /* 判定次序：一个请求命中几条时写排在前面的那条（维度、MISC、绑定、
       * 采样）。 */
      CHECK(MappableDefaultVerdictFor(0u, 0x40u, 0x1u, 2u, 4u, 0x1u) ==
            MAPPABLE_DEFAULT_REJECT_DIMENSION);
      CHECK(MappableDefaultVerdictFor(0u, 0x40u, 0x1u, 1u, 4u, 0x1u) ==
            MAPPABLE_DEFAULT_REJECT_MISC);
      CHECK(MappableDefaultVerdictFor(0u, 0x40u, 0u, 1u, 4u, 0x1u) ==
            MAPPABLE_DEFAULT_REJECT_BIND);

      /* 拒绝文本逐条非空、且互不相同（日志按它写原因）。 */
      {
         static const MappableDefaultVerdict all[] = {
            MAPPABLE_DEFAULT_NONE, MAPPABLE_DEFAULT_OK,
            MAPPABLE_DEFAULT_REJECT_DIMENSION, MAPPABLE_DEFAULT_REJECT_BIND,
            MAPPABLE_DEFAULT_REJECT_MISC, MAPPABLE_DEFAULT_REJECT_SAMPLES,
         };
         char txt[sizeof all / sizeof all[0]][160];
         for (size_t i = 0; i < sizeof all / sizeof all[0]; ++i) {
            MappableDefaultVerdictText(txt[i], sizeof txt[i], all[i]);
            CHECK(txt[i][0] != '\0');
            for (size_t j = 0; j < i; ++j)
               CHECK(strcmp(txt[i], txt[j]) != 0);
         }
      }

      /* 类型常量与 DDI 值（Adapter.cpp 另有 static_assert）。 */
      CHECK(CAPS_TYPE_MEMORY_ARCHITECTURE == 145u);
      CHECK(DDI_MAP_CPU_ACCESS_WRITE == 0x1u && DDI_MAP_CPU_ACCESS_READ == 0x2u &&
            DDI_MAP_CPU_ACCESS_MASK == 0x3u);
      CHECK(DDI_BIND_SHADER_RESOURCE == 0x8u && DDI_BIND_UNORDERED_ACCESS == 0x100u);
      CHECK(DDI_DIMENSION_BUFFER == 1u);
   }
}

static void
test_texture_layout(void)
{
   /* 35. 默认纹理的布局判定与布局出参（D11-OPT 工作流，文件头第二十六节）：
    *     TextureLayout 的每个枚举值逐个输入；带 CPU 访问标志的默认纹理的绑定位、
    *     MISC 位与采样数；真实输入取开发板上 dwm 的 CreateResource（MiscFlags=0、
    *     BindFlags=0xa8）；线性布局的逐子资源出参与层步长；类型 156 的 DataSize
    *     比结构小时只写放得下的字数。 */
   {
      /* 真实输入（开发板实测，rk3588gpu-win/docs/d3d11/optional/uma-map-default/ 的
       * testing.md）：dwm 的 CreateResource 送 MiscFlags=0x0、BindFlags=0xa8
       * （SHADER_RESOURCE | RENDER_TARGET | PRESENT）、Usage=0、单采样、维度 3
       * （TEXTURE2D）。10.x 与 11.x 的接口没有 TextureLayout 字段，判定为
       * NONE，行为与改前相同；2.0 起的接口上运行时按应用的请求填 UNDEFINED。 */
      CHECK(TextureLayoutVerdictFor(DDI_TL_NOT_PRESENT, 0u, 0xa8u, 0x0u, 3u, 1u, 0u) ==
            TEXTURE_LAYOUT_NONE);
      CHECK(TextureLayoutVerdictFor(DDI_TL_UNDEFINED, 0u, 0xa8u, 0x0u, 3u, 1u, 0u) ==
            TEXTURE_LAYOUT_NONE);

      /* TextureLayout 的每个枚举值（含"未定"的 UNDEFINED）：ROW_MAJOR 建线性
       * 布局；UNDEFINED 不带 CPU 访问标志时照原路径；标准交错与设备相关布局
       * 拒绝；0～0x110 之间的表外值同样拒绝。 */
      CHECK(TextureLayoutVerdictFor(DDI_TL_UNDEFINED, 0u, 0u, 0u, 3u, 1u, 0u) ==
            TEXTURE_LAYOUT_NONE);
      CHECK(TextureLayoutVerdictFor(DDI_TL_ROW_MAJOR, 0u, 0u, 0u, 3u, 1u, 0u) ==
            TEXTURE_LAYOUT_LINEAR);
      CHECK(TextureLayoutVerdictFor(DDI_TL_STANDARD_SWIZZLE_64K_TILE, 0u, 0u, 0u, 3u, 1u, 0u) ==
            TEXTURE_LAYOUT_REJECT_SWIZZLE);
      CHECK(TextureLayoutVerdictFor(DDI_TL_DEVICE_DEPENDENT_0, 0u, 0u, 0u, 3u, 1u, 0u) ==
            TEXTURE_LAYOUT_REJECT_SWIZZLE);
      for (unsigned layout = 0; layout <= 0x110u; ++layout) {
         const TextureLayoutVerdict want =
            layout == DDI_TL_UNDEFINED ? TEXTURE_LAYOUT_NONE
            : layout == DDI_TL_ROW_MAJOR ? TEXTURE_LAYOUT_LINEAR
            : TEXTURE_LAYOUT_REJECT_SWIZZLE;
         CHECK(TextureLayoutVerdictFor(layout, 0u, 0u, 0u, 3u, 1u, 0u) == want);
      }
      CHECK(TextureLayoutVerdictFor(0xFFFFFFFFu, 0u, 0u, 0u, 3u, 1u, 0u) ==
            TEXTURE_LAYOUT_NONE);   /* 结构里没有这个字段 */
      CHECK(TextureLayoutVerdictFor(0xFFFFFFFEu, 0u, 0u, 0u, 3u, 1u, 0u) ==
            TEXTURE_LAYOUT_REJECT_SWIZZLE);

      /* 缓冲没有布局：判定为 NONE，走默认缓冲的规则（MappableDefaultVerdictFor）。 */
      CHECK(TextureLayoutVerdictFor(DDI_TL_ROW_MAJOR, 0u, 0x8u, 0u, 1u, 1u, 0x1u) ==
            TEXTURE_LAYOUT_NONE);

      /* 带 CPU 访问标志的默认纹理：电脑实测只有 BindFlags=0 能建
       * （CreateTexture2D1 上带任一绑定标志回 0x80070057，运行时自己拒绝）。 */
      CHECK(TextureLayoutVerdictFor(DDI_TL_ROW_MAJOR, 0u, 0u, 0u, 3u, 1u, 0x3u) ==
            TEXTURE_LAYOUT_LINEAR);
      CHECK(TextureLayoutVerdictFor(DDI_TL_UNDEFINED, 0u, 0u, 0u, 3u, 1u, 0x1u) ==
            TEXTURE_LAYOUT_STAGING);
      for (unsigned bit = 0; bit < 32; ++bit) {
         const unsigned bind = 1u << bit;
         CHECK(TextureLayoutVerdictFor(DDI_TL_ROW_MAJOR, 0u, bind, 0u, 3u, 1u, 0x1u) ==
               TEXTURE_LAYOUT_REJECT_CPU_BIND);
      }
      for (unsigned bit = 0; bit < 32; ++bit) {
         const unsigned misc = 1u << bit;
         CHECK(TextureLayoutVerdictFor(DDI_TL_ROW_MAJOR, 0u, 0u, misc, 3u, 1u, 0x1u) ==
               TEXTURE_LAYOUT_REJECT_CPU_MISC);
      }
      CHECK(TextureLayoutVerdictFor(DDI_TL_ROW_MAJOR, 0u, 0u, 0u, 3u, 2u, 0x1u) ==
            TEXTURE_LAYOUT_REJECT_CPU_SAMPLES);
      /* 判定次序：MISC、绑定、采样。 */
      CHECK(TextureLayoutVerdictFor(DDI_TL_ROW_MAJOR, 0u, 0x8u, 0x1u, 3u, 4u, 0x1u) ==
            TEXTURE_LAYOUT_REJECT_CPU_MISC);
      CHECK(TextureLayoutVerdictFor(DDI_TL_ROW_MAJOR, 0u, 0x8u, 0u, 3u, 4u, 0x1u) ==
            TEXTURE_LAYOUT_REJECT_CPU_BIND);
      /* 不带 CPU 访问标志时不查绑定、MISC 与采样数。 */
      CHECK(TextureLayoutVerdictFor(DDI_TL_ROW_MAJOR, 0u, 0x8u, 0x1u, 3u, 4u, 0u) ==
            TEXTURE_LAYOUT_LINEAR);

      /* 拒绝文本逐条非空、且互不相同（日志按它写原因）。 */
      {
         static const TextureLayoutVerdict all[] = {
            TEXTURE_LAYOUT_NONE, TEXTURE_LAYOUT_LINEAR, TEXTURE_LAYOUT_STAGING,
            TEXTURE_LAYOUT_REJECT_SWIZZLE, TEXTURE_LAYOUT_REJECT_CPU_MISC,
            TEXTURE_LAYOUT_REJECT_CPU_BIND, TEXTURE_LAYOUT_REJECT_CPU_SAMPLES,
         };
         char txt[sizeof all / sizeof all[0]][160];
         for (size_t i = 0; i < sizeof all / sizeof all[0]; ++i) {
            TextureLayoutVerdictText(txt[i], sizeof txt[i], all[i]);
            CHECK(txt[i][0] != '\0');
            for (size_t j = 0; j < i; ++j)
               CHECK(strcmp(txt[i], txt[j]) != 0);
         }
      }

      /* 线性布局的逐子资源出参：行距 64、高 16 的一级是 1024 字节；层步长由
       * panfrost 给（resource_get_param 的 PIPE_RESOURCE_PARAM_LAYER_STRIDE），
       * 这里按给定值算第 1 层的起点。 */
      {
         const SubresourceLayout l0 = LinearSubresourceLayout(0, 0, 64, 16, 0);
         CHECK(l0.base_offset == 0 && l0.row_pitch == 64 && l0.depth_pitch == 1024);
         const SubresourceLayout l1 = LinearSubresourceLayout(1, 0, 64, 16, 4096);
         CHECK(l1.base_offset == 4096 && l1.row_pitch == 64 &&
               l1.depth_pitch == 1024);
         /* 层步长不是本层大小时（panfrost 的层对齐）照给定值落位 */
         CHECK(LinearSubresourceLayout(2, 64, 32, 8, 65536).base_offset ==
               64u + 2u * 65536u);

         /* 压缩格式的深度步长按块高算：BC1/BC3 的块是 4×4 像素，BC1 256×256 的
          * 行距 512、256 像素折成 64 行块；BC3 512×256 的行距 2048、同样 64 行块。 */
         CHECK(LinearSubresourceLayout(0, 0, 512, 64, 0).depth_pitch == 32768);
         CHECK(LinearSubresourceLayout(0, 0, 2048, 64, 0).depth_pitch == 131072);
         /* 3D 纹理的一个 Z 切片：行距 256、高 64 */
         CHECK(LinearSubresourceLayout(0, 0, 256, 64, 0).depth_pitch == 16384);
      }

      /* 类型 156（D3DWDDM2_2DDI_TEXTURE_LAYOUT_CAPS，四个 32 位字）的 DataSize
       * 比结构小时只写放得下的字数，且全 0（没有设备相关布局、不支持标准
       * 交错）。DataSize 为 0 与 3 时一个字都不写。 */
      {
         static const unsigned sizes[] = { 0u, 3u, 4u, 8u, 12u, 16u, 20u };
         for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
            unsigned words[WDDM20_CAPS_MAX_WORDS] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
            unsigned n = 0;
            unsigned want = sizes[i] / (unsigned)sizeof(unsigned);
            if (want > WDDM20_CAPS_MAX_WORDS)
               want = WDDM20_CAPS_MAX_WORDS;
            CHECK(Wddm20CapsAnswer(CAPS_TYPE_TEXTURE_LAYOUT_2_2, sizes[i], true, true, words, &n));
            CHECK(n == want);
            for (unsigned w = 0; w < n; ++w)
               CHECK(words[w] == 0u);
         }
      }

      /* 常量与 DDI 值（Resource.cpp 另有 static_assert）。 */
      CHECK(DDI_TL_UNDEFINED == 0u && DDI_TL_ROW_MAJOR == 1u &&
            DDI_TL_STANDARD_SWIZZLE_64K_TILE == 3u &&
            DDI_TL_DEVICE_DEPENDENT_0 == 0x100u &&
            DDI_TL_NOT_PRESENT == 0xFFFFFFFFu);
   }
}

static void
test_wddm20_dropped_fields(void)
{
   /* WDDM 2.0 丢弃的字段逐个核验：非零平面、保守光栅化，以及落不到 3D 上下文上的刷新与
    * 查询均拒绝。ContextType 的 ALL（0）与 3D（1）收下：开发板实测 dwm 的 Flush 收到
    * ContextType=0；应用经 CreateQuery 建的流水线统计与按流输出查询在 2.6 档下按 0 被拒，
    * 回 E_OUTOFMEMORY。COMPUTE、COPY、VIDEO 与位组合要另外的引擎上下文。 */
   {
      CHECK(Wddm20PlaneSliceSupported(0u));
      CHECK(!Wddm20PlaneSliceSupported(1u));
      CHECK(!Wddm20PlaneSliceSupported(0xFFFFFFFFu));

      CHECK(Wddm20ConservativeRasterizationSupported(0u));
      CHECK(!Wddm20ConservativeRasterizationSupported(1u));
      CHECK(!Wddm20ConservativeRasterizationSupported(2u));
      CHECK(!Wddm20ConservativeRasterizationSupported(0xFFFFFFFFu));

      CHECK(WDDM20_CONTEXTTYPE_ALL == 0u && WDDM20_CONTEXTTYPE_3D == 1u &&
            WDDM20_CONTEXTTYPE_COMPUTE == 2u && WDDM20_CONTEXTTYPE_COPY == 4u &&
            WDDM20_CONTEXTTYPE_VIDEO == 8u);
      /* 每个枚举值与 0x00～0x1F 的全部组合（含未定义位 0x10）：清掉 3D、COMPUTE、COPY
       * 三位后为 0 即收；带 VIDEO 或未定义位拒绝 */
      for (unsigned v = 0u; v < 0x20u; ++v) {
         const bool want = (v & ~7u) == 0u;
         CHECK(Wddm20ContextTypeServed(v) == want);
         if (!want)
            CHECK(Wddm20ContextTypeRejectReason(v) != NULL);
      }
      CHECK(Wddm20ContextTypeServed(0u));   /* 开发板实测：FlushWddm2_0 的 ContextType=0 */
      CHECK(Wddm20ContextTypeServed(1u));
      CHECK(Wddm20ContextTypeServed(2u));
      CHECK(Wddm20ContextTypeServed(4u));
      CHECK(Wddm20ContextTypeServed(7u));
      CHECK(!Wddm20ContextTypeServed(8u));
      CHECK(!Wddm20ContextTypeServed(9u));
      CHECK(!Wddm20ContextTypeServed(0x10u));
      CHECK(!Wddm20ContextTypeServed(0xFFFFFFFFu));
      CHECK(strncmp(Wddm20ContextTypeRejectReason(8u), "the VIDEO", 9) == 0);

      /* 同步令牌：设备正常、有回调、有运行时上下文才交给运行时（Wait 的 GPU 等待由此排进）；
       * 三个条件逐一缺失时各有原因，设备丢失优先 */
      CHECK(SyncTokenPlan(false, true, true) == SYNC_TOKEN_TO_RUNTIME);
      CHECK(SyncTokenPlan(true, true, true) == SYNC_TOKEN_DEVICE_LOST);
      CHECK(SyncTokenPlan(true, false, false) == SYNC_TOKEN_DEVICE_LOST);
      CHECK(SyncTokenPlan(false, false, true) == SYNC_TOKEN_NO_CALLBACK);
      CHECK(SyncTokenPlan(false, false, false) == SYNC_TOKEN_NO_CALLBACK);
      CHECK(SyncTokenPlan(false, true, false) == SYNC_TOKEN_NO_CONTEXT);
      CHECK(strcmp(SyncTokenSkipReason(SYNC_TOKEN_TO_RUNTIME), "none") == 0);
      CHECK(strncmp(SyncTokenSkipReason(SYNC_TOKEN_DEVICE_LOST), "the device is lost", 18) == 0);
      CHECK(strstr(SyncTokenSkipReason(SYNC_TOKEN_NO_CALLBACK), "pfnAcquireResourceCb") != NULL);
      CHECK(strstr(SyncTokenSkipReason(SYNC_TOKEN_NO_CONTEXT), "runtime context") != NULL);
      CHECK(strncmp(Wddm20ContextTypeRejectReason(0x10u), "undefined", 9) == 0);
   }
}

static void
test_resource_dimension_caps(void)
{
   /* D3D10DDIRESOURCE_TYPE 的 WDK 值 1～6 全覆盖；该枚举无 0 成员，7 超出
    * 最后一项 BUFFEREX。DeviceFuncsWddm.cpp 用 static_assert 与真实 WDK 值对齐。 */
   {
      static const struct {
         unsigned dimension;
         bool shader_resource;
         bool render_target;
         bool unordered_access;
      } cases[] = {
         { WDDM20_RESOURCE_DIMENSION_BUFFER, true, true, true },
         { WDDM20_RESOURCE_DIMENSION_TEXTURE1D, true, true, true },
         { WDDM20_RESOURCE_DIMENSION_TEXTURE2D, true, true, true },
         { WDDM20_RESOURCE_DIMENSION_TEXTURE3D, true, true, true },
         { WDDM20_RESOURCE_DIMENSION_TEXTURECUBE, true, true, false },
         { WDDM20_RESOURCE_DIMENSION_BUFFEREX, true, false, false },
         { WDDM20_RESOURCE_DIMENSION_UNSPECIFIED, false, false, false },
         { WDDM20_RESOURCE_DIMENSION_OUT_OF_RANGE, false, false, false },
      };
      for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
         CHECK(Wddm20ShaderResourceDimensionSupported(cases[i].dimension) ==
               cases[i].shader_resource);
         CHECK(Wddm20RenderTargetDimensionSupported(cases[i].dimension) ==
               cases[i].render_target);
         CHECK(Wddm20UnorderedAccessDimensionSupported(cases[i].dimension) ==
               cases[i].unordered_access);
      }
   }
}

static void
test_shader_cache_caps(void)
{
   /* 36. 运行时着色器缓存（D11-OPT 工作流，文件头第二十七节）：类型 155 的
    *     运行时询问判据、接口档到版本的换算、应答的 DataSize 边界，以及会话
    *     切换的引用计数（空指针、重复设置、换掉与销毁）。 */
   {
      /* 36a. 询问判据：接口序号大于 9，或序号为 9 且构建号不小于 2。2.2 的
       *      构建号 0～5 逐个输入（构建号小于 5 时序号是 9，5 起是 10）；2.1
       *      及以下不询问；2.6 与表外版本按序号判。 */
      static const struct {
         unsigned long long version;
         bool queried;
      } ranks[] = {
         { DDI_SUPPORTED_D3D11_1, false },
         { DDI_SUPPORTED_D3DWDDM1_3, false },
         { DDI_SUPPORTED_D3DWDDM2_0, false },
         { DDI_SUPPORTED_D3DWDDM2_1, false },
         { 0x000b002300000000ull, false },   /* 2.2 构建 0：序号 9，构建号 < 2 */
         { 0x000b002300010000ull, false },   /* 2.2 构建 1 */
         { 0x000b002300020000ull, true },    /* 2.2 构建 2：序号 9，构建号 >= 2 */
         { 0x000b002300030000ull, true },
         { 0x000b002300040000ull, true },
         { DDI_SUPPORTED_D3DWDDM2_2, true }, /* 2.2 构建 5（本驱动报的）：序号 10 */
         { DDI_SUPPORTED_D3DWDDM2_6, true },
         { 0x000b002800000000ull, false },   /* 表外版本：序号 0，不询问 */
      };
      for (size_t i = 0; i < sizeof ranks / sizeof ranks[0]; ++i)
         CHECK(RuntimeShaderCacheQueried(ranks[i].version) == ranks[i].queried);

      /* 接口档到版本的换算：每一档的版本与 SupportedDDIVersions 的最后一项
       * 相同；类型 155 只在 2.2 与 2.6 两档询问。 */
      static const DdiLimit limits[] = {
         DDI_LIMIT_111, DDI_LIMIT_13, DDI_LIMIT_20, DDI_LIMIT_21,
         DDI_LIMIT_22, DDI_LIMIT_26,
      };
      for (size_t i = 0; i < sizeof limits / sizeof limits[0]; ++i) {
         unsigned long long versions[14];
         const unsigned n = SupportedDDIVersions(true, true, limits[i], versions);
         CHECK(n >= 1);
         CHECK(versions[n - 1] == DdiLimitVersion(limits[i]));
         CHECK(RuntimeShaderCacheQueried(DdiLimitVersion(limits[i])) ==
               (limits[i] >= DDI_LIMIT_22));
      }
      CHECK(DdiLimitVersion(DDI_LIMIT_111) == DDI_SUPPORTED_D3D11_1);
      CHECK(DdiLimitVersion(DDI_LIMIT_13) == DDI_SUPPORTED_D3DWDDM1_3);
      CHECK(DdiLimitVersion(DDI_LIMIT_20) == DDI_SUPPORTED_D3DWDDM2_0);
      CHECK(DdiLimitVersion(DDI_LIMIT_21) == DDI_SUPPORTED_D3DWDDM2_1);
      CHECK(DdiLimitVersion(DDI_LIMIT_22) == DDI_SUPPORTED_D3DWDDM2_2);
      CHECK(DdiLimitVersion(DDI_LIMIT_26) == DDI_SUPPORTED_D3DWDDM2_6);

      /* 36b. 类型 155 的应答：DataSize 为 0 与 3 时一个字都不写；4 写一个
       *      BOOL；8、12 按两个本地 DWORD 的上限截。询问时回 1，不询问时回 0。
       *      DataSize 4 是电脑上 `-swdll` 的 2.6 设备实测值（ddi-2-x/testing.md
       *      的 `GetCaps: Type=… DataSize=…` 行）。 */
      {
         static const unsigned sizes[] = { 0u, 3u, 4u, 8u, 12u };
         static const unsigned want_words[] = { 0u, 0u, 1u, 2u, 2u };
         for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
            unsigned words[WDDM20_CAPS_MAX_WORDS] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
            unsigned n = 0xFFFFFFFFu;

            CHECK(Wddm20CapsAnswer(CAPS_TYPE_SHADERCACHE, sizes[i], true, true,
                                   words, &n));
            CHECK(n == want_words[i]);
            if (n >= 1)
               CHECK(words[0] == WDDM22_RUNTIME_SHADER_CACHE);
            if (n >= 2)
               CHECK(words[1] == 0u);

            /* 运行时不询问（2.1 及以下）：回答 0。 */
            words[0] = 0xFFFFFFFFu;
            words[1] = 0xFFFFFFFFu;
            CHECK(Wddm20CapsAnswer(CAPS_TYPE_SHADERCACHE, sizes[i], false, true,
                                   words, &n));
            CHECK(n == want_words[i]);
            if (n >= 1)
               CHECK(words[0] == 0u);
         }
      }

      /* 36b2. 类型 152 按屏能力回答：几何着色器模拟开着（缺省）时 TRUE，RK_GS=0
       *       （屏只报 1 个视口、不报 vs_layer_viewport 与 tes_layer_viewport）时
       *       FALSE。字数与 DataSize 的关系两种情况相同；DataSize 4 是电脑上
       *       `-swdll` 的 2.6 设备实测值（同上）。这一位不影响其它类型的应答。 */
      {
         static const unsigned sizes[] = { 0u, 3u, 4u, 8u, 12u };
         static const unsigned want_words[] = { 0u, 0u, 1u, 2u, 2u };
         for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
            for (int on = 0; on <= 1; ++on) {
               unsigned words[WDDM20_CAPS_MAX_WORDS] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
               unsigned n = 0xFFFFFFFFu;

               CHECK(Wddm20CapsAnswer(CAPS_TYPE_D3D11_OPTIONS3, sizes[i], true,
                                      on != 0, words, &n));
               CHECK(n == want_words[i]);
               if (n >= 1)
                  CHECK(words[0] == (on ? WDDM20_VP_RT_INDEX_FROM_ANY_SHADER : 0u));
               if (n >= 2)
                  CHECK(words[1] == 0u);
            }
         }
         /* 关掉时其余类型的回答不变：153 仍写 40，145 仍是 UMA、155 仍请求缓存 */
         unsigned words[WDDM20_CAPS_MAX_WORDS] = { 0u, 0u };
         unsigned n = 0u;
         CHECK(Wddm20CapsAnswer(CAPS_TYPE_GPUVA_CAPS, 4u, true, false, words, &n));
         CHECK(n == 1u && words[0] == WDDM20_GPUVA_BITS_PER_RESOURCE);
         CHECK(Wddm20CapsAnswer(CAPS_TYPE_MEMORY_ARCHITECTURE, 8u, true, false,
                                words, &n));
         CHECK(n == 2u && words[0] == WDDM20_MEMORY_UMA &&
               words[1] == WDDM20_MEMORY_CACHE_COHERENT);
         CHECK(Wddm20CapsAnswer(CAPS_TYPE_SHADERCACHE, 4u, true, false, words, &n));
         CHECK(n == 1u && words[0] == WDDM22_RUNTIME_SHADER_CACHE);
      }

      /* 36c. 会话切换的引用计数：设为当前会话时 AddRef，换掉时 Release；
       *      同一个会话重复设置不再加引用；清空与销毁各放一次；回调为空时
       *      只改记录、不调用。句柄只要地址不同，内容不重要。 */
      {
         SessionCallbackCount count = { 0, 0, NULL, NULL };
         ShaderCacheCallbacks callbacks = { CountAddRef, CountRelease, &count };
         ShaderCacheCallbacks none = { NULL, NULL, NULL };
         ShaderCacheState state = { NULL };
         int session_a, session_b;

         /* 空回调：只改记录，不调用、不崩溃。 */
         ShaderCacheSetCurrent(&state, &session_a, &none);
         CHECK(state.current == &session_a);
         ShaderCacheSetCurrent(&state, NULL, &none);
         CHECK(state.current == NULL);

         /* 设为当前会话：AddRef 一次。 */
         ShaderCacheSetCurrent(&state, &session_a, &callbacks);
         CHECK(state.current == &session_a);
         CHECK(count.addrefs == 1 && count.releases == 0);
         CHECK(count.last_addref == &session_a);

         /* 重复设置同一个会话：不再加引用。 */
         ShaderCacheSetCurrent(&state, &session_a, &callbacks);
         CHECK(state.current == &session_a);
         CHECK(count.addrefs == 1 && count.releases == 0);

         /* 换一个会话：旧会话 Release，新会话 AddRef。 */
         ShaderCacheSetCurrent(&state, &session_b, &callbacks);
         CHECK(state.current == &session_b);
         CHECK(count.addrefs == 2 && count.releases == 1);
         CHECK(count.last_release == &session_a &&
               count.last_addref == &session_b);

         /* 清空：Release 当前会话。 */
         ShaderCacheSetCurrent(&state, NULL, &callbacks);
         CHECK(state.current == NULL);
         CHECK(count.addrefs == 2 && count.releases == 2);
         CHECK(count.last_release == &session_b);

         /* 已经是空：不再 Release。 */
         ShaderCacheSetCurrent(&state, NULL, &callbacks);
         CHECK(count.addrefs == 2 && count.releases == 2);

         /* 销毁一个不是当前会话的会话：不 Release。 */
         ShaderCacheSetCurrent(&state, &session_a, &callbacks);
         CHECK(count.addrefs == 3 && count.releases == 2);
         ShaderCacheForgetSession(&state, &session_b, &callbacks);
         CHECK(state.current == &session_a);
         CHECK(count.addrefs == 3 && count.releases == 2);

         /* 销毁当前会话：Release 并清空。 */
         ShaderCacheForgetSession(&state, &session_a, &callbacks);
         CHECK(state.current == NULL);
         CHECK(count.addrefs == 3 && count.releases == 3);
         CHECK(count.last_release == &session_a);

         /* 销毁已经清空的会话：不再 Release。 */
         ShaderCacheForgetSession(&state, &session_a, &callbacks);
         CHECK(count.addrefs == 3 && count.releases == 3);

         /* 空指针：会话句柄为 NULL 时按"没有会话"处理，不调回调。 */
         ShaderCacheSetCurrent(&state, NULL, &callbacks);
         CHECK(state.current == NULL);
         CHECK(count.addrefs == 3 && count.releases == 3);
      }
   }
}

static void
test_fl_level_cap_switches(void)
{
   /* 37. 缺省改档的两个关闭开关（文件头第二十八节）：退到 10_1 的三处、退到
    *     11_0 的三处、两个开关的先后，以及上限接到 3DPIPELINESUPPORT 的值。
    *     环境变量只认恰好 "0"（同 EnvFlagIsZero）；同一开关内 env → 固定路径
    *     → DLL 同目录；两个开关同时在场时取更低的一档（10_1 的那一处赢）。
    *     新开关尚未上板，dwm 的实际输入是环境变量改不了（NULL）、两处文件都不
    *     存在，按缺省 11_1 起算。 */
   {
      /* 缺省：两处文件都不存在、两个环境变量都不设 */
      FlLevelSwitchInputs in = { NULL, false, false, NULL, false, false };
      FlLevelCap cap = FlLevelCapFor(in);
      CHECK(cap.highest == 3u && cap.source == FL_CAP_SOURCE_DEFAULT);

      /* 退到 10_1：三处各自单独在场，来源与档值逐个核 */
      in = FlLevelSwitchInputs{ "0", false, false, NULL, false, false };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 1u && cap.source == FL_CAP_SOURCE_ENV_FL11);
      in = FlLevelSwitchInputs{ NULL, true, false, NULL, false, false };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 1u && cap.source == FL_CAP_SOURCE_FIXED_FL11);
      in = FlLevelSwitchInputs{ NULL, false, true, NULL, false, false };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 1u && cap.source == FL_CAP_SOURCE_DLL_FL11);

      /* 退到 11_0：三处各自单独在场 */
      in = FlLevelSwitchInputs{ NULL, false, false, "0", false, false };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 2u && cap.source == FL_CAP_SOURCE_ENV_FL111);
      in = FlLevelSwitchInputs{ NULL, false, false, NULL, true, false };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 2u && cap.source == FL_CAP_SOURCE_FIXED_FL111);
      in = FlLevelSwitchInputs{ NULL, false, false, NULL, false, true };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 2u && cap.source == FL_CAP_SOURCE_DLL_FL111);

      /* 同一开关内的次序：env 先于两处文件，固定路径先于 DLL 同目录 */
      in = FlLevelSwitchInputs{ "0", true, true, NULL, false, false };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 1u && cap.source == FL_CAP_SOURCE_ENV_FL11);
      in = FlLevelSwitchInputs{ NULL, true, true, NULL, false, false };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 1u && cap.source == FL_CAP_SOURCE_FIXED_FL11);
      in = FlLevelSwitchInputs{ NULL, false, false, "0", true, true };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 2u && cap.source == FL_CAP_SOURCE_ENV_FL111);
      in = FlLevelSwitchInputs{ NULL, false, false, NULL, true, true };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 2u && cap.source == FL_CAP_SOURCE_FIXED_FL111);

      /* 两个开关同时在场：取更低的一档，来源是起作用的那一处。退到 10_1 的
       * 一档先判，所以两个环境变量都是 "0" 时报 env RK_UMD_FL11；10_1 的
       * DLL 文件配 11_0 的环境变量同样报 10_1 的那一处 */
      in = FlLevelSwitchInputs{ "0", false, false, "0", false, false };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 1u && cap.source == FL_CAP_SOURCE_ENV_FL11);
      in = FlLevelSwitchInputs{ NULL, false, true, NULL, false, true };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 1u && cap.source == FL_CAP_SOURCE_DLL_FL11);
      in = FlLevelSwitchInputs{ NULL, true, false, "0", true, true };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 1u && cap.source == FL_CAP_SOURCE_FIXED_FL11);

      /* 环境变量的取值：只有恰好 "0" 才算关。空串、前后空格、"00"、true、
       * "110"、"1" 都按不设（RK_UMD_FL11=1 是测试开关，不是关闭开关）。 */
      static const char *const not_zero[] = {
         NULL, "", "1", " 0", "0 ", "00", "true", "110", "0x0",
      };
      for (unsigned i = 0; i < sizeof not_zero / sizeof not_zero[0]; ++i) {
         in = FlLevelSwitchInputs{ not_zero[i], false, false, NULL, false, false };
         cap = FlLevelCapFor(in);
         CHECK(cap.highest == 3u && cap.source == FL_CAP_SOURCE_DEFAULT);
         in = FlLevelSwitchInputs{ NULL, false, false, not_zero[i], false, false };
         cap = FlLevelCapFor(in);
         CHECK(cap.highest == 3u && cap.source == FL_CAP_SOURCE_DEFAULT);
      }
      /* 不认识的环境变量取值不挡住两处文件 */
      in = FlLevelSwitchInputs{ "1", false, true, NULL, false, false };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 1u && cap.source == FL_CAP_SOURCE_DLL_FL11);
      in = FlLevelSwitchInputs{ NULL, false, false, "1", false, true };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 2u && cap.source == FL_CAP_SOURCE_DLL_FL111);

      /* 来源串：日志用英文，逐值核 */
      static const struct {
         FlLevelCapSource source;
         const char *name;
      } names[] = {
         { FL_CAP_SOURCE_DEFAULT, "default" },
         { FL_CAP_SOURCE_ENV_FL11, "env RK_UMD_FL11=0" },
         { FL_CAP_SOURCE_ADAPTER_FL11, "adapter key RK_UMD_FL11=1" },
         { FL_CAP_SOURCE_FIXED_FL11, "file C:\\rock5t\\rk_umd_fl11_off.txt" },
         { FL_CAP_SOURCE_DLL_FL11,
           "file <DLL directory>\\rk_umd_fl11_off.txt" },
         { FL_CAP_SOURCE_ENV_FL111, "env RK_UMD_FL111=0" },
         { FL_CAP_SOURCE_ADAPTER_FL111, "adapter key RK_UMD_FL111=1" },
         { FL_CAP_SOURCE_FIXED_FL111, "file C:\\rock5t\\rk_umd_fl111_off.txt" },
         { FL_CAP_SOURCE_DLL_FL111,
           "file <DLL directory>\\rk_umd_fl111_off.txt" },
      };
      for (unsigned i = 0; i < sizeof names / sizeof names[0]; ++i) {
         CHECK(names[i].source == (FlLevelCapSource)i);
         CHECK(strcmp(FlLevelCapSourceName(names[i].source), names[i].name) == 0);
      }
      CHECK(strcmp(FlLevelCapSourceName((FlLevelCapSource)9u), "?") == 0);

      /* 上限接到 130 类的报告值：最高档为 10_1 时报 10_0 与 10_1 两位（0x3）、
       * 11_0 加 1 << 2、11_1 再加 1 << 3 */
      CHECK(PipelineSupportCaps(true, FlLevelCapFor(FlLevelSwitchInputs{
         "0", false, false, NULL, false, false }).highest) == 0x3u);
      CHECK(PipelineSupportCaps(true, FlLevelCapFor(FlLevelSwitchInputs{
         NULL, false, false, "0", false, false }).highest) == 0x7u);
      CHECK(PipelineSupportCaps(true, FlLevelCapFor(FlLevelSwitchInputs{
         NULL, false, false, NULL, false, false }).highest) == 0xFu);
   }
}

static void
test_tiled_resource_limits(void)
{
   /* 42. 平铺池与平铺资源的参数限制（D11-OPT-TILE，UmdPolicy.h 的
    *    TiledResourceVerdictFor / TilePoolVerdictFor）。逐位传入 MiscFlags 与
    *    BindFlags，再原样传入开发板 dwm 的建资源组合（MiscFlags=0x0、BindFlags=0xa8）
    *    加 TILED 位。 */
   {
      /* 允许的基本组合：二维纹理、DEFAULT、TILED、SRV、1 个采样、无初始数据 */
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_SHADER_RESOURCE, 1,
                                    false) == TILED_CREATE_OK);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURECUBE, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED | DDI_MISC_TEXTURECUBE,
                                    DDI_BIND_RENDER_TARGET, 4,
                                    false) == TILED_CREATE_OK);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED | DDI_MISC_BUFFER_STRUCTURED,
                                    DDI_BIND_UNORDERED_ACCESS, 1,
                                    false) == TILED_CREATE_OK);

      /* 维度：一维、三维拒绝；表外维度拒绝 */
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE1D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_SHADER_RESOURCE, 1,
                                    false) == TILED_CREATE_REJECT_DIMENSION);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE3D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_SHADER_RESOURCE, 1,
                                    false) == TILED_CREATE_REJECT_DIMENSION);
      CHECK(TiledResourceVerdictFor(0, DDI_USAGE_DEFAULT, DDI_MISC_TILED,
                                    DDI_BIND_SHADER_RESOURCE, 1,
                                    false) == TILED_CREATE_REJECT_DIMENSION);

      /* 用法：只有 DEFAULT */
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_IMMUTABLE,
                                    DDI_MISC_TILED, DDI_BIND_SHADER_RESOURCE, 1,
                                    false) == TILED_CREATE_REJECT_USAGE);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DYNAMIC,
                                    DDI_MISC_TILED, DDI_BIND_SHADER_RESOURCE, 1,
                                    false) == TILED_CREATE_REJECT_USAGE);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_STAGING,
                                    DDI_MISC_TILED, DDI_BIND_SHADER_RESOURCE, 1,
                                    false) == TILED_CREATE_REJECT_USAGE);

      /* 杂项位逐个：规格 5.9.2.3 允许的七个位（含 TILED 本身）都能加 */
      {
         const unsigned allowed[] = {
            DDI_MISC_AUTO_GEN_MIP_MAP, DDI_MISC_TEXTURECUBE,
            DDI_MISC_DRAWINDIRECT_ARGS, DDI_MISC_BUFFER_ALLOW_RAW_VIEWS,
            DDI_MISC_BUFFER_STRUCTURED, DDI_MISC_RESOURCE_CLAMP,
            DDI_MISC_TILED,
         };
         for (unsigned i = 0; i < sizeof allowed / sizeof allowed[0]; ++i) {
            CHECK(TiledResourceVerdictFor(
                     DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                     DDI_MISC_TILED | allowed[i],
                     DDI_BIND_SHADER_RESOURCE, 1,
                     false) == TILED_CREATE_OK);
         }
         /* 全部允许位一起加 */
         unsigned all = 0;
         for (unsigned i = 0; i < sizeof allowed / sizeof allowed[0]; ++i)
            all |= allowed[i];
         CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D,
                                       DDI_USAGE_DEFAULT, all,
                                       DDI_BIND_SHADER_RESOURCE | DDI_BIND_RENDER_TARGET |
                                          DDI_BIND_DEPTH_STENCIL |
                                          DDI_BIND_UNORDERED_ACCESS,
                                       1, false) == TILED_CREATE_OK);
      }

      /* 杂项位逐个：不允许的位。0x2 SHARED、0x8 DISCARD_ON_PRESENT、0x100
       * SHARED_KEYEDMUTEX、0x200 GDI_COMPATIBLE、0x400 REMOTE、0x800
       * RESTRICTED_CONTENT、0x1000 RESTRICT_SHARED_RESOURCE_DRIVER、0x2000
       * CROSS_ADAPTER、0x8000 TILE_POOL、0x10000 HW_PROTECTED、0x20000
       * DISPLAYABLE_SURFACE、0x40000 CONTAINS_HW_PROTECTED、0x80000
       * NO_SHADER_ACCESS、0x1000000 PHYSICALLY_CONTIGUOUS。 */
      {
         const unsigned forbidden[] = {
            0x00000002u, 0x00000008u, 0x00000100u, 0x00000200u, 0x00000400u,
            0x00000800u, 0x00001000u, 0x00002000u, 0x00008000u, 0x00010000u,
            0x00020000u, 0x00040000u, 0x00080000u, 0x01000000u,
         };
         for (unsigned i = 0; i < sizeof forbidden / sizeof forbidden[0]; ++i) {
            CHECK(TiledResourceVerdictFor(
                     DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                     DDI_MISC_TILED | forbidden[i],
                     DDI_BIND_SHADER_RESOURCE, 1,
                     false) == TILED_CREATE_REJECT_MISC);
         }
         /* 缺 TILED 位、只有别的位 */
         CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                       0, DDI_BIND_SHADER_RESOURCE, 1,
                                       false) == TILED_CREATE_REJECT_MISC);
         CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                       DDI_MISC_TEXTURECUBE,
                                       DDI_BIND_SHADER_RESOURCE, 1,
                                       false) == TILED_CREATE_REJECT_MISC);
      }

      /* 绑定位逐个：SRV、RTV、DSV、UAV 允许 */
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_SHADER_RESOURCE, 1,
                                    false) == TILED_CREATE_OK);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_RENDER_TARGET, 1,
                                    false) == TILED_CREATE_OK);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_DEPTH_STENCIL, 1,
                                    false) == TILED_CREATE_OK);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_UNORDERED_ACCESS, 1,
                                    false) == TILED_CREATE_OK);
      /* 顶点、索引、常量、流输出、PRESENT、解码、视频编码、捕获逐个拒绝 */
      {
         const unsigned forbidden[] = {
            0x00000001u, 0x00000002u, 0x00000004u, 0x00000010u, 0x00000080u,
            0x00000200u, 0x00000400u, 0x00000800u,
         };
         for (unsigned i = 0; i < sizeof forbidden / sizeof forbidden[0]; ++i) {
            CHECK(TiledResourceVerdictFor(
                     DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT, DDI_MISC_TILED,
                     DDI_BIND_SHADER_RESOURCE | forbidden[i], 1,
                     false) == TILED_CREATE_REJECT_BIND);
         }
      }

      /* 采样数：只有 1 与 4 */
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_RENDER_TARGET, 1,
                                    false) == TILED_CREATE_OK);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_RENDER_TARGET, 4,
                                    false) == TILED_CREATE_OK);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_RENDER_TARGET, 0,
                                    false) == TILED_CREATE_REJECT_SAMPLES);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_RENDER_TARGET, 2,
                                    false) == TILED_CREATE_REJECT_SAMPLES);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_RENDER_TARGET, 8,
                                    false) == TILED_CREATE_REJECT_SAMPLES);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_RENDER_TARGET, 3,
                                    false) == TILED_CREATE_REJECT_SAMPLES);

      /* 初始数据：平铺资源建时没有存储，不能带 */
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_SHADER_RESOURCE, 1,
                                    true) == TILED_CREATE_REJECT_INITIAL_DATA);

      /* 判定次序：一个请求命中几条时写排在前面的原因 */
      CHECK(TiledResourceVerdictFor(0, DDI_USAGE_STAGING, 0, 0, 2,
                                    true) == TILED_CREATE_REJECT_DIMENSION);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_STAGING,
                                    0, 0, 2,
                                    true) == TILED_CREATE_REJECT_USAGE);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    0, 0, 2,
                                    true) == TILED_CREATE_REJECT_MISC);
   }
}

static void
test_tiled_pool_and_pipeline(void)
{
   {
      /* 开发板 dwm 的实际建资源组合：MiscFlags=0x0、BindFlags=0xa8（共享交换链
       * 后备缓冲）。原样输入时缺 TILED 位判 REJECT_MISC；加 TILED 位后 0xa8
       * 里的 PRESENT（0x80）不在平铺允许集里，判 REJECT_BIND。 */
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    0x0u, 0xa8u, 1,
                                    false) == TILED_CREATE_REJECT_MISC);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, 0xa8u, 1,
                                    false) == TILED_CREATE_REJECT_BIND);
      /* 同一份 DDI 请求不带 TILED / TILE_POOL 位时不是平铺资源（Resource.cpp
       * 的分流判据）。 */
      CHECK((0x0u & (DDI_MISC_TILED | DDI_MISC_TILE_POOL)) == 0);

      /* 管线等级门槛：10_0 / 10_1 拒绝；11_0、11_1 与 12_x 收下；9_x 的枚举
       * 值比 11_x 大，逐值判断不比较大小。 */
      CHECK(!TiledResourcePipelineSupported(0));
      CHECK(!TiledResourcePipelineSupported(1));
      CHECK(TiledResourcePipelineSupported(2));
      CHECK(TiledResourcePipelineSupported(3));
      CHECK(!TiledResourcePipelineSupported(4));
      CHECK(!TiledResourcePipelineSupported(5));
      CHECK(!TiledResourcePipelineSupported(6));
      CHECK(TiledResourcePipelineSupported(7));
      CHECK(TiledResourcePipelineSupported(8));
      CHECK(!TiledResourcePipelineSupported(9));
      CHECK(!TiledResourcePipelineSupported(0xffu));

      /* 多重采样查询的 Flags：0 是普通查询，只有 TILED_RESOURCE 位（0x1）
       * 是平铺查询，其余取值都按未定义拒绝。 */
      CHECK(MultisampleFlagsVerdictFor(0) == MSAA_FLAGS_PLAIN);
      CHECK(MultisampleFlagsVerdictFor(DDI_MSAA_FLAGS_TILED) == MSAA_FLAGS_TILED);
      CHECK(MultisampleFlagsVerdictFor(0x2u) == MSAA_FLAGS_REJECT_UNDEFINED);
      CHECK(MultisampleFlagsVerdictFor(0x3u) == MSAA_FLAGS_REJECT_UNDEFINED);
      CHECK(MultisampleFlagsVerdictFor(0x4u) == MSAA_FLAGS_REJECT_UNDEFINED);
      CHECK(MultisampleFlagsVerdictFor(0x80000000u) ==
            MSAA_FLAGS_REJECT_UNDEFINED);

      /* 平铺池：缓冲、DEFAULT、TILE_POOL 位、无绑定、64 KiB 的整数倍 */
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL, 0, 0) == TILE_POOL_OK);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL, 0, 65536) == TILE_POOL_OK);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL, 0, 1024u * 1024u) == TILE_POOL_OK);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL, 0, 65535) == TILE_POOL_REJECT_SIZE);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL, 0, 65537) == TILE_POOL_REJECT_SIZE);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL, 0, 65536) ==
               TILE_POOL_REJECT_DIMENSION);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DYNAMIC,
                               DDI_MISC_TILE_POOL, 0, 65536) ==
               TILE_POOL_REJECT_USAGE);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT, 0, 0,
                               65536) == TILE_POOL_REJECT_MISC);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL | DDI_MISC_TILED, 0,
                               65536) == TILE_POOL_REJECT_MISC);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL | 0x2000u, 0,
                               65536) == TILE_POOL_REJECT_MISC);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL | DDI_MISC_SHARED, 0,
                               65536) == TILE_POOL_REJECT_SHARED);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL | DDI_MISC_SHARED_KEYEDMUTEX, 0,
                               65536) == TILE_POOL_REJECT_SHARED);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL | 0x800u, 0,
                               65536) == TILE_POOL_REJECT_MISC);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL, DDI_BIND_SHADER_RESOURCE,
                               65536) == TILE_POOL_REJECT_BIND);

      /* 平铺池调整大小：0 与 64 KiB 的整数倍合法；非整数倍与超过
       * 4 GiB - 1 拒绝。 */
      CHECK(TilePoolResizeVerdictFor(0) == TILE_POOL_RESIZE_OK);
      CHECK(TilePoolResizeVerdictFor(65536) == TILE_POOL_RESIZE_OK);
      CHECK(TilePoolResizeVerdictFor(0xffff0000u) == TILE_POOL_RESIZE_OK);
      CHECK(TilePoolResizeVerdictFor(65535) ==
            TILE_POOL_RESIZE_REJECT_ALIGNMENT);
      CHECK(TilePoolResizeVerdictFor(65537) ==
            TILE_POOL_RESIZE_REJECT_ALIGNMENT);
      CHECK(TilePoolResizeVerdictFor(0x100000000ull) ==
            TILE_POOL_RESIZE_REJECT_RANGE);
      CHECK(TilePoolResizeVerdictFor(0x100000000ull + 65536) ==
            TILE_POOL_RESIZE_REJECT_RANGE);
   }
}

static void
test_tiled_tier1_caps(void)
{
   /* 43. 平铺资源 Tier 1 的上报（D11-OPT-TILE）：类型 136 的应答、DataSize
    *    边界、FORMAT_SUPPORT_TILED 的格式判据。真实输入用开发板实测的 GPU 号
    *    0xa8670005（架构 10）与纹理特性 0xc1ffff9e（TileLayout_test.cpp 同源）。 */
   {
      unsigned words[D3D11_CAPS_MAX_WORDS];
      unsigned nwords;

      /* 43a. 类型 136：最终最高档不低于 11_0（第三个参数，调用点与 129 同一
       *      判定）且不是软件屏时报 Tier 1（0x1）；软件屏、最终最高档在 10_x、
       *      接口开关关都不报。
       *      运行时把回答 & 1 映射到 ClearViewAlsoSupportsDepthOnlyFormats，
       *      & 6 映射到 MinMaxFiltering：Tier 1 回答 0x1 时前者为 1、后者为 0。 */
      CHECK(CAPS_TILED_RESOURCES_TIER_1 == 0x1u);
      CHECK((CAPS_TILED_RESOURCES_TIER_1 & 1u) != 0u);
      CHECK((CAPS_TILED_RESOURCES_TIER_1 & 6u) == 0u);

      CHECK(D3D11CapsAnswer(CAPS_TYPE_D3D11_OPTIONS1, true, true, words,
                            &nwords, false));
      CHECK(nwords == 1u && words[0] == CAPS_TILED_RESOURCES_TIER_1);

      /* 软件屏：回 0。 */
      CHECK(D3D11CapsAnswer(CAPS_TYPE_D3D11_OPTIONS1, true, true, words,
                            &nwords, true));
      CHECK(nwords == 1u && words[0] == 0u);

      /* FL 11_0 以下：回 0。 */
      CHECK(D3D11CapsAnswer(CAPS_TYPE_D3D11_OPTIONS1, true, false, words,
                            &nwords, false));
      CHECK(nwords == 1u && words[0] == 0u);

      /* 接口开关关：不答，调用点保持 memset 的 0。 */
      CHECK(!D3D11CapsAnswer(CAPS_TYPE_D3D11_OPTIONS1, false, true, words,
                             &nwords, false));

      /* 类型 137 不变：MARKER_TYPE_NONE。 */
      CHECK(D3D11CapsAnswer(CAPS_TYPE_MARKER, true, true, words, &nwords, false));
      CHECK(nwords == 1u && words[0] == 0u);

      /* 43b. DataSize 比结构小：类型 136 的应答是一个 32 位字，DataSize 0～3
       *      不写，4 起写入。GetCaps 的拷贝条件由 CapsAnswerFitsDataSize 判。 */
      CHECK(!CapsAnswerFitsDataSize(0u, 1u));
      CHECK(!CapsAnswerFitsDataSize(1u, 1u));
      CHECK(!CapsAnswerFitsDataSize(3u, 1u));
      CHECK(CapsAnswerFitsDataSize(4u, 1u));
      CHECK(CapsAnswerFitsDataSize(8u, 1u));
      CHECK(!CapsAnswerFitsDataSize(4u, 2u));
      CHECK(CapsAnswerFitsDataSize(8u, 2u));

      /* 43c. 能力类型 128～158 与 200 逐个输入：136 由 D3D11CapsAnswer 答，
       *      其余按原分工；表外类型两边都不答，调用点保持清零的缓冲区。 */
      for (unsigned t = 128u; t <= 158u; ++t) {
         unsigned w11[D3D11_CAPS_MAX_WORDS] = {0xdeadbeefu, 0xfeedfaceu};
         unsigned n11 = 7u;
         const bool a11 = D3D11CapsAnswer(t, true, true, w11, &n11, false);
         const bool want11 = t == 128u || t == 129u || t == 131u ||
                             t == 132u || t == 134u || t == 136u ||
                             t == 137u;
         CHECK(a11 == want11);
         if (t == 136u)
            CHECK(n11 == 1u && w11[0] == CAPS_TILED_RESOURCES_TIER_1);
      }
      {
         unsigned w11[D3D11_CAPS_MAX_WORDS] = {0xdeadbeefu, 0xfeedfaceu};
         unsigned n11 = 7u;
         CHECK(!D3D11CapsAnswer(200u, true, true, w11, &n11, false));
         CHECK(n11 == 0u && w11[0] == 0xdeadbeefu && w11[1] == 0xfeedfaceu);
      }

      /* 43d. FORMAT_SUPPORT_TILED 的格式判据：每种位宽与采样数、非法组合。
       *      真实输入：开发板 Mali-G610 的 GPU 号 0xa8670005（架构 10）与纹理
       *      特性 0xc1ffff9e；BC1、BC7 在开发板存在。 */
      {
         const uint32_t board_gpu_id = 0xa8670005u;
         const uint32_t board_tex_features = 0xc1ffff9eu;
         const uint32_t board_arch = 10u;   /* pan_arch(0xa8670005) */
         CHECK(board_gpu_id == 0xa8670005u);
         CHECK(board_arch == 10u);
         static const struct {
            uint32_t dxgi;
            uint32_t samples;
            bool want;
         } cases[] = {
            /* 8 位：1 个采样可用；4 个采样一个资源块占 128 KiB，不报。 */
            { 61u, 1u, true },    /* R8_UNORM */
            { 61u, 4u, false },
            /* 16 位：1 与 4 个采样都可用。 */
            { 49u, 1u, true },    /* R8G8_UNORM */
            { 49u, 4u, true },
            /* 32 位：1 与 4 个采样都可用。 */
            { 28u, 1u, true },    /* R8G8B8A8_UNORM */
            { 28u, 4u, true },
            { 41u, 1u, true },    /* R32_FLOAT */
            { 41u, 4u, true },
            /* 64 位：1 与 4 个采样都可用。 */
            { 10u, 1u, true },    /* R16G16B16A16_FLOAT */
            { 10u, 4u, true },
            /* 128 位：1 个采样可用；4 个采样不支持。 */
            { 2u, 1u, true },     /* R32G32B32A32_FLOAT */
            { 2u, 4u, false },
            /* BC1：1 个采样可用；BC 没有多重采样版本。 */
            { 71u, 1u, true },    /* BC1_UNORM */
            { 71u, 4u, false },
            /* BC7：同上。 */
            { 98u, 1u, true },    /* BC7_UNORM */
            { 98u, 4u, false },
            /* 96 位、含模板、视频、R1、表外：都不报。 */
            { 6u, 1u, false },    /* R32G32B32_FLOAT（96 位） */
            { 19u, 1u, false },   /* R32G8X24_TYPELESS（含模板族） */
            { 44u, 1u, false },   /* R24G8_TYPELESS（含模板族） */
            { 103u, 1u, false },  /* NV12（视频） */
            { 66u, 1u, false },   /* R1_UNORM */
            { 115u, 1u, true },   /* B4G4R4A4_UNORM（16 位） */
            /* 采样数 0、2、3、8 不是 Tier 1 的组合。 */
            { 28u, 0u, false },
            { 28u, 2u, false },
            { 28u, 3u, false },
            { 28u, 8u, false },
         };
         for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            const d3d10umd_tile::FormatDesc desc =
               d3d10umd_tile::TileFormatForDxgi(cases[i].dxgi);
            const bool present =
               d3d10umd_tile::TiledFormatPresentOnGpu(
                  board_arch, board_tex_features, desc.format);
            CHECK(TiledFormatSupportBit(desc, cases[i].samples, present) ==
                  cases[i].want);
         }

         /* 屏不支持时一律不报。 */
         const d3d10umd_tile::FormatDesc rgba8 =
            d3d10umd_tile::TileFormatForDxgi(28u);
         CHECK(!TiledFormatSupportBit(rgba8, 1u, false));
         CHECK(!TiledFormatSupportBit(rgba8, 4u, false));

         /* 一维、三维纹理不是 Tier 1 的资源类型（TileShapeFor 拒绝），
          * 格式位只对二维纹理（含数组、立方）与缓冲有意义。 */
         d3d10umd_tile::TileShape shape;
         CHECK(d3d10umd_tile::TileShapeFor(d3d10umd_tile::RESOURCE_TEXTURE_1D,
                                           rgba8, 1u, &shape) ==
               d3d10umd_tile::TILE_SHAPE_REJECT_DIMENSION);
         CHECK(d3d10umd_tile::TileShapeFor(d3d10umd_tile::RESOURCE_TEXTURE_3D,
                                           rgba8, 1u, &shape) ==
               d3d10umd_tile::TILE_SHAPE_REJECT_DIMENSION);
      }
   }
}

static void
test_present_context_and_window_unknown(void)
{
   /* 44. 呈现入参 pDXGIContext 的形态（UmdPolicy.h 的 ClassifyPresentContext）与
    *     窗口不明时的选路。开发板实测：旧档（11.1 接口，Interface=0x000b000f
    *     Version=0x0000000a，1.2 表）dwm 收到 0x000000FD70CFD0E8；2.6 档
    *     （Interface=0x000b0027 Version=0x00040000，1.5 表）dwm 的叠加呈现依次收到
    *     1、2、3，LogonUI 的 Present1（两个面、hDst=0、Flags=0x1、源 0x2/0xa8）把它
    *     当地址读 hWindow 即访问冲突。 */
   {
      const DxgiTableVersion old_table = DxgiTableFor(0x000b000fu, 0x0000000au);
      const DxgiTableVersion new_table = DxgiTableFor(0x000b0027u, 0x00040000u);
      CHECK(old_table == DXGI_TABLE_1_2);
      CHECK(new_table == DXGI_TABLE_1_6_1);

      /* 开发板实测的四个值 */
      CHECK(ClassifyPresentContext(old_table, 0x000000FD70CFD0E8ull) ==
            PRESENT_CONTEXT_KMT_PRESENT);
      CHECK(ClassifyPresentContext(new_table, 1u) == PRESENT_CONTEXT_OPAQUE);
      CHECK(ClassifyPresentContext(new_table, 2u) == PRESENT_CONTEXT_OPAQUE);
      CHECK(ClassifyPresentContext(new_table, 3u) == PRESENT_CONTEXT_OPAQUE);

      /* 1.4 / 1.5 表上任何非零值都不解引用，地址样的值也一样 */
      CHECK(ClassifyPresentContext(new_table, 0x000000FD70CFD0E8ull) ==
            PRESENT_CONTEXT_OPAQUE);
      CHECK(ClassifyPresentContext(DXGI_TABLE_1_4, 0x000000FD70CFD0E8ull) ==
            PRESENT_CONTEXT_OPAQUE);
      CHECK(ClassifyPresentContext(DxgiTableFor(0x000b0020u, 0x00000009u), 1u) ==
            PRESENT_CONTEXT_OPAQUE);
      CHECK(ClassifyPresentContext(new_table, 0xFFFFFFFFFFFFFFFFull) ==
            PRESENT_CONTEXT_OPAQUE);

      /* 空值：每张表都是 NONE */
      for (unsigned t = DXGI_TABLE_1_0; t <= DXGI_TABLE_1_6_1; ++t) {
         CHECK(ClassifyPresentContext((DxgiTableVersion)t, 0u) == PRESENT_CONTEXT_NONE);
      }

      /* 1.0～1.3 表：用户态最低地址 0x10000 以下的非零值不是地址 */
      CHECK(ClassifyPresentContext(old_table, 1u) == PRESENT_CONTEXT_OPAQUE);
      CHECK(ClassifyPresentContext(old_table, 0xFFFFu) == PRESENT_CONTEXT_OPAQUE);
      CHECK(ClassifyPresentContext(old_table, 0x10000u) == PRESENT_CONTEXT_KMT_PRESENT);
      CHECK(ClassifyPresentContext(DXGI_TABLE_1_0, 0x000000FD70CFD0E8ull) ==
            PRESENT_CONTEXT_KMT_PRESENT);
      CHECK(ClassifyPresentContext(DXGI_TABLE_1_3, 0x000000FD70CFD0E8ull) ==
            PRESENT_CONTEXT_KMT_PRESENT);
      CHECK(ClassifyPresentContext(DXGI_TABLE_1_3, 2u) == PRESENT_CONTEXT_OPAQUE);

      CHECK(strcmp(PresentContextFormName(PRESENT_CONTEXT_NONE), "NULL") == 0);
      CHECK(strcmp(PresentContextFormName(PRESENT_CONTEXT_KMT_PRESENT),
                   "D3DKMT_PRESENT address") == 0);
      CHECK(strcmp(PresentContextFormName(PRESENT_CONTEXT_OPAQUE),
                   "opaque runtime value") == 0);

      /* LogonUI 与 dwm 的共享面帧：源 0x2/0xa8、hDst=0、Flags=0x1，不是 BitBlt 模型。
       * 开发板实测：2.6 档 dwm 的 Present1 依次收到 pDXGIContext 1、2、3，驱动没交
       * pfnPresentCb 时任务栏不出、新窗口不上屏。不透明上下文下这一帧交 pfnPresentCb
       * （SHARED_CB），不进 GPU 交帧的考虑范围。依据：pDXGIContext 原样交给交帧回调，
       * 目的分配为 0 时目的由运行时定 [SDK: um/dxgiddi.h 的 DXGI_DDI_ARG_PRESENT]。 */
      {
         RouteCase in = BaseInputs();
         in.flipmodel_src = IsFlipModelBuffer(0x2u, 0xa8u);
         in.blt_model_src = IsBltModelBuffer(0x2u, 0xa8u);
         in.shared_src = (0x2u & DDI_MISC_SHARED) != 0;
         CHECK(!in.flipmodel_src && !in.blt_model_src && in.shared_src);
         for (uint64_t v = 1; v <= 3; ++v) {
            in.window_unknown =
               ClassifyPresentContext(new_table, v) == PRESENT_CONTEXT_OPAQUE;
            PresentRouteDecision d = Decide(in);
            CHECK(d.route == PRESENT_ROUTE_SHARED_CB);
            CHECK(d.reason == PRESENT_GPU_REASON_NOT_CANDIDATE);
         }
         CHECK(strcmp(PresentRouteName(PRESENT_ROUTE_SHARED_CB), "shared_present_cb") == 0);

         /* 1.4 表（2.0 接口，Interface=0x000b0020 Version=0x00000009）同样不透明 */
         in.window_unknown =
            ClassifyPresentContext(DxgiTableFor(0x000b0020u, 0x00000009u), 1u) ==
            PRESENT_CONTEXT_OPAQUE;
         CHECK(Decide(in).route == PRESENT_ROUTE_SHARED_CB);
      }

      /* 旧档不变：1.2 表的内核呈现结构地址（开发板实测 dwm 收到 0x000000FD70CFD0E8，
       * 叠加呈现收到 0x000000DDE7CFCFE8）下共享面照旧落 GDI 读回，读回没有落点时按
       * "没窗口的共享面"回 S_OK（开发板实测：旧档 dwm 的 1024×832 共享面帧这样处理，
       * 屏幕正常）。 */
      {
         RouteCase in = BaseInputs();
         in.shared_src = true;
         const uint64_t addrs[] = { 0x000000FD70CFD0E8ull, 0x000000DDE7CFCFE8ull };
         for (unsigned i = 0; i < sizeof addrs / sizeof addrs[0]; ++i) {
            in.window_unknown =
               ClassifyPresentContext(old_table, addrs[i]) == PRESENT_CONTEXT_OPAQUE;
            CHECK(!in.window_unknown);
            PresentRouteDecision d = Decide(in);
            CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
            CHECK(d.reason == PRESENT_GPU_REASON_NOT_BLT_MODEL);
         }
         CHECK(GdiMiss(true, true, false) == GDIMISS_OK_SHARED);

         /* 运行时没给（空值）：任何表都不是不透明值，照旧落 GDI 读回 */
         for (unsigned t = DXGI_TABLE_1_0; t <= DXGI_TABLE_1_6_1; ++t) {
            in.window_unknown =
               ClassifyPresentContext((DxgiTableVersion)t, 0u) == PRESENT_CONTEXT_OPAQUE;
            CHECK(Decide(in).route == PRESENT_ROUTE_GDI_READBACK);
         }
      }

      /* 表版本逐个输入：地址样的值只在 1.4 / 1.5 表下改走 SHARED_CB；0x10000 以下的
       * 非零值在每张表上都不是地址，都走 SHARED_CB */
      {
         RouteCase in = BaseInputs();
         in.shared_src = true;
         for (unsigned t = DXGI_TABLE_1_0; t <= DXGI_TABLE_1_6_1; ++t) {
            const DxgiTableVersion table = (DxgiTableVersion)t;
            in.window_unknown = ClassifyPresentContext(table, 0x000000FD70CFD0E8ull) ==
                                PRESENT_CONTEXT_OPAQUE;
            CHECK(Decide(in).route ==
                  (t >= DXGI_TABLE_1_4 ? PRESENT_ROUTE_SHARED_CB : PRESENT_ROUTE_GDI_READBACK));
            in.window_unknown = ClassifyPresentContext(table, 3u) == PRESENT_CONTEXT_OPAQUE;
            CHECK(Decide(in).route == PRESENT_ROUTE_SHARED_CB);
         }
         /* WDDM 1.3 接口（Interface=0x000b0010 Version=0x00010000）是 1.3 表，地址照旧读 */
         in.window_unknown =
            ClassifyPresentContext(DxgiTableFor(0x000b0010u, 0x00010000u),
                                   0x000000FD70CFD0E8ull) == PRESENT_CONTEXT_OPAQUE;
         CHECK(Decide(in).route == PRESENT_ROUTE_GDI_READBACK);
      }

      /* 呈现标志逐值输入（DXGI_DDI_PRESENT_FLAGS [SDK: um/dxgiddi.h]）：只有 Flip
       * 位改路线；0（既不是 Blt 也不是 Flip 的未指定值）、Blt、AllowTearing、
       * NoScanoutTransform 都按非 Flip 走 SHARED_CB；带 Flip 位的走 FLIP_CB（开发板实测
       * dwm 交 IDD 的帧是 Flags=0x2、源 0x2/0xa8） */
      {
         const unsigned flags[] = { 0x0u, 0x1u, 0x2u, 0x3u, 0x10u, 0x40u, 0x12u };
         for (unsigned i = 0; i < sizeof flags / sizeof flags[0]; ++i) {
            RouteCase in = BaseInputs();
            in.shared_src = true;
            in.window_unknown = true;
            in.flip = (flags[i] & 0x2u) != 0;
            CHECK(Decide(in).route ==
                  (in.flip ? PRESENT_ROUTE_FLIP_CB : PRESENT_ROUTE_SHARED_CB));
         }
      }
   }
}

static void
test_present_route_window_unknown(void)
{
   {
      /* 有目的、软件档不改：共享面、不透明上下文、hDst 非零走 GPU 拷到目的；软件档
       * 照旧 flush_frontbuffer */
      {
         RouteCase in = BaseInputs();
         in.shared_src = true;
         in.window_unknown = true;
         in.has_dst = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_DST_COPY);
         in.has_dst = false;
         in.hw = false;
         CHECK(Decide(in).route == PRESENT_ROUTE_SW_FLUSH);
      }

      /* flip 模型 / 合成交换链（0x20002/0xa8）照旧走 COMPOSE_CB；回退开关开着时不改道
       * 到 SHARED_CB，按开关的约定落 GDI 读回 */
      {
         RouteCase in = BaseInputs();
         in.flipmodel_src = IsFlipModelBuffer(0x20002u, 0xa8u);
         in.shared_src = (0x20002u & DDI_MISC_SHARED) != 0;
         in.window_unknown = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_COMPOSE_CB);
         in.nocomp_switch = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_GDI_READBACK);
      }

      /* 共享面不看 BIND_PRESENT：0x2/0x28（渲染目标加着色器资源，不带 PRESENT）同样交
       * 回调；不共享又不是 BitBlt 模型（0x0/0x28）照旧落 GDI 读回，没窗口回
       * DXGI_DDI_ERR_UNSUPPORTED */
      {
         RouteCase in = BaseInputs();
         in.window_unknown = true;
         in.blt_model_src = IsBltModelBuffer(0x2u, 0x28u);
         in.shared_src = (0x2u & DDI_MISC_SHARED) != 0;
         CHECK(Decide(in).route == PRESENT_ROUTE_SHARED_CB);
         in.blt_model_src = IsBltModelBuffer(0x0u, 0x28u);
         in.shared_src = (0x0u & DDI_MISC_SHARED) != 0;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_NOT_BLT_MODEL);
         CHECK(GdiMiss(true, false, false) == GDIMISS_ERROR);
      }

      /* 窗口不明的 BitBlt 模型帧（开发板应用窗口的源 0x8/0xa0）：不判窗口与尺寸，
       * 其余三项照判 */
      {
         RouteCase in = GpuInputs();
         in.blt_model_src = IsBltModelBuffer(0x8u, 0xa0u);
         in.has_window = false;
         in.client_size_match = false;
         in.window_unknown = true;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GPU_COPY_CB);
         CHECK(d.reason == PRESENT_GPU_OK);

         in.format_ok = false;
         d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_FORMAT);

         in.format_ok = true;
         in.gpu_switch_on = false;
         d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_SWITCH);

         in.gpu_switch_on = true;
         in.kit_ready = false;
         d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_KIT);
      }

      /* 窗口已知（KMT_PRESENT）时两项照旧判：没窗口、尺寸不符各落 GDI 读回 */
      {
         RouteCase in = GpuInputs();
         in.has_window = false;
         CHECK(Decide(in).reason == PRESENT_GPU_REASON_NO_WINDOW);
         in = GpuInputs();
         in.client_size_match = false;
         CHECK(Decide(in).reason == PRESENT_GPU_REASON_CLIENT_SIZE);
      }

      /* Flip、有目的与合成交换链的帧不受 window_unknown 影响 */
      {
         RouteCase in = BaseInputs();
         in.window_unknown = true;
         in.flip = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_FLIP_CB);
         in = BaseInputs();
         in.window_unknown = true;
         in.has_dst = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_DST_COPY);
         in = BaseInputs();
         in.window_unknown = true;
         in.flipmodel_src = IsFlipModelBuffer(0x20002u, 0xa8u);
         CHECK(Decide(in).route == PRESENT_ROUTE_COMPOSE_CB);
      }
   }
}

static void
test_present1_args(void)
{
   /* 45. pfnPresent1 的入参核对（UmdPolicy.h 的 CheckPresent1Args）。开发板实测
    *     （2.6 接口，用户态驱动日志）：dwm 每次交 1 个面，LogonUI 一次交 2 个面，
    *     两者都是 hDst=0、dstSub=0、DirtyRects=0、Flags=0x1、FlipInterval=0。日志
    *     没有记面句柄与 pDirtyRects 的值，这里句柄取非零的代表值，脏矩形数组在
    *     个数为 0 时有与没有各输入一遍。 */
   {
      const TestPresentSurface dwm[1] = { { 0x1000u, 0u } };
      const TestPresentSurface logonui[2] = { { 0x1000u, 0u }, { 0x2000u, 0u } };

      /* 开发板实测：dwm，1 个面、DirtyRects=0 */
      for (unsigned has_array = 0; has_array <= 1; ++has_array) {
         const Present1ArgCheck c =
            CheckPresent1Args(dwm, 1u, TestSurfaceIsNull, has_array != 0, 0u);
         CHECK(c.verdict == PRESENT1_ARGS_OK);
         CHECK(c.surface == 0u);
      }

      /* 开发板实测：LogonUI，2 个面、DirtyRects=0。两个面都核对，核对通过。 */
      for (unsigned has_array = 0; has_array <= 1; ++has_array) {
         const Present1ArgCheck c =
            CheckPresent1Args(logonui, 2u, TestSurfaceIsNull, has_array != 0, 0u);
         CHECK(c.verdict == PRESENT1_ARGS_OK);
         CHECK(c.surface == 0u);
      }

      /* 核对把每个面都读一遍，次序是数组次序 */
      g_surface_reads = 0;
      CHECK(CheckPresent1Args(logonui, 2u, CountingSurfaceIsNull, false, 0u).verdict ==
            PRESENT1_ARGS_OK);
      CHECK(g_surface_reads == 2u);

      /* 面数为 0：有数组也无效，一个面都不读 */
      g_surface_reads = 0;
      {
         const Present1ArgCheck c =
            CheckPresent1Args(logonui, 0u, CountingSurfaceIsNull, false, 0u);
         CHECK(c.verdict == PRESENT1_ARGS_NO_SURFACES);
         CHECK(c.surface == 0u);
         CHECK(g_surface_reads == 0u);
      }

      /* 数组为空：面数写 0、1、2 与全 1 都无效，不按面数去读 */
      {
         const unsigned counts[] = { 0u, 1u, 2u, 0xFFFFFFFFu };
         g_surface_reads = 0;
         for (unsigned i = 0; i < sizeof counts / sizeof counts[0]; ++i) {
            const Present1ArgCheck c =
               CheckPresent1Args(NULL, counts[i], CountingSurfaceIsNull, false, 0u);
            CHECK(c.verdict == PRESENT1_ARGS_NO_SURFACE_ARRAY);
            CHECK(c.surface == 0u);
         }
         CHECK(g_surface_reads == 0u);
      }

      /* 第二个面句柄为空（LogonUI 的形态改一处）：整个调用无效，写回下标 1；
       * 第一个面为空写回 0；两个都空写回第一个 */
      {
         const TestPresentSurface second_null[2] = { { 0x1000u, 0u }, { 0u, 0u } };
         const TestPresentSurface first_null[2] = { { 0u, 0u }, { 0x2000u, 0u } };
         const TestPresentSurface both_null[2] = { { 0u, 0u }, { 0u, 0u } };
         const TestPresentSurface third_null[3] = {
            { 0x1000u, 0u }, { 0x2000u, 0u }, { 0u, 1u },
         };
         Present1ArgCheck c =
            CheckPresent1Args(second_null, 2u, TestSurfaceIsNull, false, 0u);
         CHECK(c.verdict == PRESENT1_ARGS_NULL_SURFACE);
         CHECK(c.surface == 1u);
         c = CheckPresent1Args(first_null, 2u, TestSurfaceIsNull, false, 0u);
         CHECK(c.verdict == PRESENT1_ARGS_NULL_SURFACE);
         CHECK(c.surface == 0u);
         c = CheckPresent1Args(both_null, 2u, TestSurfaceIsNull, false, 0u);
         CHECK(c.verdict == PRESENT1_ARGS_NULL_SURFACE);
         CHECK(c.surface == 0u);
         c = CheckPresent1Args(third_null, 3u, TestSurfaceIsNull, false, 0u);
         CHECK(c.verdict == PRESENT1_ARGS_NULL_SURFACE);
         CHECK(c.surface == 2u);
         /* 只交前一个面时第二个面的空句柄不在范围内 */
         c = CheckPresent1Args(second_null, 1u, TestSurfaceIsNull, false, 0u);
         CHECK(c.verdict == PRESENT1_ARGS_OK);
         /* 单个面句柄为空（dwm 的形态改一处） */
         c = CheckPresent1Args(both_null, 1u, TestSurfaceIsNull, false, 0u);
         CHECK(c.verdict == PRESENT1_ARGS_NULL_SURFACE);
         CHECK(c.surface == 0u);
      }

      /* 脏矩形：个数 1 与 4 带数组有效（只核对，不交出）；个数 3 不带数组无效 */
      {
         Present1ArgCheck c =
            CheckPresent1Args(dwm, 1u, TestSurfaceIsNull, true, 1u);
         CHECK(c.verdict == PRESENT1_ARGS_OK);
         c = CheckPresent1Args(logonui, 2u, TestSurfaceIsNull, true, 4u);
         CHECK(c.verdict == PRESENT1_ARGS_OK);
         c = CheckPresent1Args(dwm, 1u, TestSurfaceIsNull, false, 3u);
         CHECK(c.verdict == PRESENT1_ARGS_DIRTY_RECTS_WITHOUT_ARRAY);
         CHECK(c.surface == 0u);
         c = CheckPresent1Args(logonui, 2u, TestSurfaceIsNull, false, 3u);
         CHECK(c.verdict == PRESENT1_ARGS_DIRTY_RECTS_WITHOUT_ARRAY);
         c = CheckPresent1Args(dwm, 1u, TestSurfaceIsNull, false, 0xFFFFFFFFu);
         CHECK(c.verdict == PRESENT1_ARGS_DIRTY_RECTS_WITHOUT_ARRAY);
      }

      /* 不给读句柄的函数（D3D9 前端的用法：源句柄为 0 表示当前渲染目标 0）：
       * 句柄一项不核对，其余三项正常 */
      {
         const TestPresentSurface second_null[2] = { { 0x1000u, 0u }, { 0u, 0u } };
         CHECK(CheckPresent1Args(second_null, 2u, NULL, false, 0u).verdict ==
               PRESENT1_ARGS_OK);
         CHECK(CheckPresent1Args(NULL, 2u, NULL, false, 0u).verdict ==
               PRESENT1_ARGS_NO_SURFACE_ARRAY);
         CHECK(CheckPresent1Args(second_null, 0u, NULL, false, 0u).verdict ==
               PRESENT1_ARGS_NO_SURFACES);
         CHECK(CheckPresent1Args(second_null, 2u, NULL, false, 3u).verdict ==
               PRESENT1_ARGS_DIRTY_RECTS_WITHOUT_ARRAY);
      }

      /* 核对次序：面的问题先于脏矩形的问题报 */
      {
         const TestPresentSurface second_null[2] = { { 0x1000u, 0u }, { 0u, 0u } };
         CHECK(CheckPresent1Args(NULL, 0u, TestSurfaceIsNull, false, 3u).verdict ==
               PRESENT1_ARGS_NO_SURFACE_ARRAY);
         CHECK(CheckPresent1Args(dwm, 0u, TestSurfaceIsNull, false, 3u).verdict ==
               PRESENT1_ARGS_NO_SURFACES);
         CHECK(CheckPresent1Args(second_null, 2u, TestSurfaceIsNull, false, 3u).verdict ==
               PRESENT1_ARGS_NULL_SURFACE);
      }

      /* 拒绝行里 reason= 的取值 */
      CHECK(strcmp(Present1ArgVerdictName(PRESENT1_ARGS_OK), "ok") == 0);
      CHECK(strcmp(Present1ArgVerdictName(PRESENT1_ARGS_NO_SURFACE_ARRAY),
                   "no-surface-array") == 0);
      CHECK(strcmp(Present1ArgVerdictName(PRESENT1_ARGS_NO_SURFACES), "zero-surfaces") == 0);
      CHECK(strcmp(Present1ArgVerdictName(PRESENT1_ARGS_NULL_SURFACE), "null-surface") == 0);
      CHECK(strcmp(Present1ArgVerdictName(PRESENT1_ARGS_DIRTY_RECTS_WITHOUT_ARRAY),
                   "dirty-rects-without-array") == 0);

      /* 每面日志的节奏（Present1LogDue）。dwm 的形态：面数恒为 1，只有前 3 次
       * 与每 1024 次（缺省口径）写；第一次调用不算面数变化。 */
      {
         Present1LogState s = {};
         unsigned written = 0;
         for (unsigned n = 1; n <= 2048u; ++n) {
            const bool due = Present1LogDue(&s, 1u, false);
            CHECK(due == (n <= 3u || n % 1024u == 0));
            written += due ? 1u : 0u;
         }
         CHECK(written == 5u);
         CHECK(s.calls == 2048u);
         CHECK(s.changes == 0u);
         CHECK(s.last_surfaces == 1u);
      }

      /* LogonUI 的形态：若干次 1 个面之后变成 2 个面，变的那一次要写，接着
       * 面数不变的调用回到采样口径 */
      {
         Present1LogState s = {};
         for (unsigned n = 1; n <= 10u; ++n) {
            CHECK(Present1LogDue(&s, 1u, false) == (n <= 3u));
         }
         CHECK(Present1LogDue(&s, 2u, false) == true);
         CHECK(s.changes == 1u);
         CHECK(Present1LogDue(&s, 2u, false) == false);
         CHECK(Present1LogDue(&s, 1u, false) == true);
         CHECK(s.changes == 2u);
         CHECK(s.calls == 13u);
      }

      /* 每次调用面数都在 1 与 2 之间交替：变化只有前 3 次写，之后按采样口径 */
      {
         Present1LogState s = {};
         unsigned written = 0;
         for (unsigned n = 1; n <= 200u; ++n) {
            written += Present1LogDue(&s, 1u + (n & 1u), false) ? 1u : 0u;
         }
         /* 调用序号 1～3 按采样写；第 2、3 次同时是第 1、2 次变化；第 4 次是
          * 第 3 次变化，写；其后的变化要到第 1024 次才再写 */
         CHECK(written == 4u);
         CHECK(s.changes == 199u);
      }

      /* 详细口径每 60 次一次；失败的名额与前两种分开计 */
      {
         Present1LogState s = {};
         unsigned written = 0;
         for (unsigned n = 1; n <= 120u; ++n) {
            written += Present1LogDue(&s, 2u, true) ? 1u : 0u;
         }
         CHECK(written == 5u);
         CHECK(Present1LogFailureDue(&s, false) == true);
         CHECK(Present1LogFailureDue(&s, false) == true);
         CHECK(Present1LogFailureDue(&s, false) == true);
         CHECK(Present1LogFailureDue(&s, false) == false);
         CHECK(s.failures == 4u);
         CHECK(s.calls == 120u);
      }
   }
}

static void
test_present1_submit(void)
{
   /* 46. pfnPresent1 的面怎样交（UmdPolicy.h 的 SubmitPresent1Surfaces）。替身
    *     运行时照开发板实测：同一次调用里第一次交帧回调成功，第二次返回
    *     E_INVALIDARG（0x80070057）。只交第 0 个面，第 2 个面的失败不会发生。 */
   {
      /* 开发板实测：LogonUI，2 个面。第 2 个面若交会失败；只交第 0 个，
       * 第 1 个只记录，返回第 0 个面的 S_OK */
      {
         FakePresent1Runtime rt = BoardPresent1Runtime();
         const Present1Outcome o =
            SubmitPresent1Surfaces(2u, FakePresent1Submit, FakePresent1Skip, &rt);
         CHECK(o.hr == 0x00000000u);
         CHECK(o.presented == 1u);
         CHECK(o.not_presented == 1u);
         CHECK(rt.submits == 1u);
         CHECK(rt.submitted[0] == 0u);
         CHECK(rt.skips == 1u);
         CHECK(rt.skipped[0] == 1u);
      }

      /* 开发板实测：LogonUI 进程里第一次调用带 3 个面；第 1、2 个面按数组次序
       * 记录 */
      {
         FakePresent1Runtime rt = BoardPresent1Runtime();
         const Present1Outcome o =
            SubmitPresent1Surfaces(3u, FakePresent1Submit, FakePresent1Skip, &rt);
         CHECK(o.hr == 0x00000000u);
         CHECK(o.presented == 1u);
         CHECK(o.not_presented == 2u);
         CHECK(rt.submits == 1u);
         CHECK(rt.submitted[0] == 0u);
         CHECK(rt.skips == 2u);
         CHECK(rt.skipped[0] == 1u);
         CHECK(rt.skipped[1] == 2u);
      }

      /* 开发板实测：dwm，1 个面。交这一个面，没有记录的面，结果原样返回 */
      {
         FakePresent1Runtime rt = BoardPresent1Runtime();
         const Present1Outcome o =
            SubmitPresent1Surfaces(1u, FakePresent1Submit, FakePresent1Skip, &rt);
         CHECK(o.hr == 0x00000000u);
         CHECK(o.presented == 1u);
         CHECK(o.not_presented == 0u);
         CHECK(rt.submits == 1u);
         CHECK(rt.submitted[0] == 0u);
         CHECK(rt.skips == 0u);
      }

      /* 每帧一次的 dwm 形态连续 1000 次：每次只交一次回调，从不记录 */
      {
         FakePresent1Runtime rt = BoardPresent1Runtime();
         unsigned ok = 0;
         for (unsigned n = 0; n < 1000u; ++n) {
            rt.submits = 0;
            const Present1Outcome o =
               SubmitPresent1Surfaces(1u, FakePresent1Submit, FakePresent1Skip, &rt);
            ok += (o.hr == 0u && o.presented == 1u && rt.submits == 1u) ? 1u : 0u;
         }
         CHECK(ok == 1000u);
         CHECK(rt.skips == 0u);
      }

      /* 第 0 个面失败：返回那个码，交出 0 个面，其余的面照样只记录。面数 1、2
       * 各输入 E_INVALIDARG、设备移除 D3DDDIERR_DEVICEREMOVED（0x88760870）与
       * DXGI_DDI_ERR_UNSUPPORTED（0x887b0002） */
      {
         const uint32_t codes[] = { 0x80070057u, 0x88760870u, 0x887b0002u };
         for (unsigned c = 0; c < sizeof codes / sizeof codes[0]; ++c) {
            for (unsigned count = 1; count <= 2u; ++count) {
               FakePresent1Runtime rt = BoardPresent1Runtime();
               rt.first_hr = codes[c];
               const Present1Outcome o =
                  SubmitPresent1Surfaces(count, FakePresent1Submit, FakePresent1Skip, &rt);
               CHECK(o.hr == codes[c]);
               CHECK(o.presented == 0u);
               CHECK(o.not_presented == count - 1u);
               CHECK(rt.submits == 1u);
               CHECK(rt.skips == count - 1u);
            }
         }
      }

      /* 第 0 个面返回非零的成功码（S_FALSE 1、DXGI_STATUS_OCCLUDED 0x087a0001）：
       * 算交出，码原样返回 */
      {
         const uint32_t codes[] = { 0x00000001u, 0x087a0001u };
         for (unsigned c = 0; c < sizeof codes / sizeof codes[0]; ++c) {
            FakePresent1Runtime rt = BoardPresent1Runtime();
            rt.first_hr = codes[c];
            const Present1Outcome o =
               SubmitPresent1Surfaces(2u, FakePresent1Submit, FakePresent1Skip, &rt);
            CHECK(o.hr == codes[c]);
            CHECK(o.presented == 1u);
            CHECK(o.not_presented == 1u);
         }
      }

      /* 面数 0（入参核对已拒，不会到这里）：两个回调都不调 */
      {
         FakePresent1Runtime rt = BoardPresent1Runtime();
         const Present1Outcome o =
            SubmitPresent1Surfaces(0u, FakePresent1Submit, FakePresent1Skip, &rt);
         CHECK(o.hr == 0u);
         CHECK(o.presented == 0u);
         CHECK(o.not_presented == 0u);
         CHECK(rt.submits == 0u);
         CHECK(rt.skips == 0u);
      }

      /* 不给记录函数：只计数 */
      {
         FakePresent1Runtime rt = BoardPresent1Runtime();
         const Present1Outcome o =
            SubmitPresent1Surfaces(2u, FakePresent1Submit, NULL, &rt);
         CHECK(o.hr == 0u);
         CHECK(o.presented == 1u);
         CHECK(o.not_presented == 1u);
         CHECK(rt.submits == 1u);
         CHECK(rt.skips == 0u);
      }

      /* 面数取 8 与 100000 时也只交一次；记录的个数是面数减 1 */
      {
         FakePresent1Runtime rt = BoardPresent1Runtime();
         Present1Outcome o =
            SubmitPresent1Surfaces(8u, FakePresent1Submit, FakePresent1Skip, &rt);
         CHECK(o.not_presented == 7u);
         CHECK(rt.submits == 1u);
         CHECK(rt.skips == 7u);
         CHECK(rt.skipped[6] == 7u);
         rt = BoardPresent1Runtime();
         o = SubmitPresent1Surfaces(100000u, FakePresent1Submit, NULL, &rt);
         CHECK(o.hr == 0u);
         CHECK(o.not_presented == 99999u);
         CHECK(rt.submits == 1u);
      }
   }
}

static void
test_dsa_variant(void)
{
   /* 47. 深度模板状态的变体（UmdPolicy.h 的 DsaVariantFor）。只读 DSV 还没上过板，
    *     按 SDK 头的 D3D11_DDI_CREATE_DSV_FLAG 逐值传入 0～3，另传入两位以外的
    *     0x4、0xFFFFFFFF [SDK: um/d3d10umddi.h]。 */
   {
      CHECK(DSV_READ_ONLY_DEPTH == 0x1u);
      CHECK(DSV_READ_ONLY_STENCIL == 0x2u);
      for (unsigned ro = 0; ro <= 3u; ++ro) {
         /* 没绑 DSV：深度与模板都关，只读标志不适用 */
         CHECK(DsaVariantFor(false, false, ro) ==
               (unsigned)(DSA_STRIP_DEPTH | DSA_STRIP_STENCIL));
         CHECK(DsaVariantFor(false, true, ro) ==
               (unsigned)(DSA_STRIP_DEPTH | DSA_STRIP_STENCIL));
         /* 有模板分量的格式（D24S8 一类） */
         unsigned want = 0;
         if (ro & 1u) want |= DSA_DEPTH_READ_ONLY;
         if (ro & 2u) want |= DSA_STENCIL_READ_ONLY;
         CHECK(DsaVariantFor(true, true, ro) == want);
         /* 没有模板分量（D32_FLOAT 一类）：关模板，模板只读位无意义 */
         want = DSA_STRIP_STENCIL;
         if (ro & 1u) want |= DSA_DEPTH_READ_ONLY;
         CHECK(DsaVariantFor(true, false, ro) == want);
      }
      /* 普通 DSV（标志 0）与 10.x 的视图：原状态 */
      CHECK(DsaVariantFor(true, true, 0u) == 0u);
      /* 两位以外的位不影响结果 */
      CHECK(DsaVariantFor(true, true, 0x4u) == 0u);
      CHECK(DsaVariantFor(true, true, 0xffffffffu) ==
            (unsigned)(DSA_DEPTH_READ_ONLY | DSA_STENCIL_READ_ONLY));
      /* 编号都落在变体表内 */
      for (unsigned zs = 0; zs <= 1u; ++zs)
         for (unsigned st = 0; st <= 1u; ++st)
            for (unsigned ro = 0; ro <= 3u; ++ro)
               CHECK(DsaVariantFor(zs != 0, st != 0, ro) <
                     (unsigned)DSA_VARIANT_COUNT);
      static_assert(DsaVariantFor(true, true, DSV_READ_ONLY_DEPTH) ==
                       (unsigned)DSA_DEPTH_READ_ONLY,
                    "read-only depth keeps stencil writes");
   }
}

static void
test_displayable_video_alloc(void)
{
   /* 48. 可显示的视频表面（UmdPolicy.h 第六节的 VideoFormatScanoutOk、
    *     VideoAllocPlanFor 与 DisplayableFormatOk）。真实输入：共享可显示纹理的
    *     杂项位 0x20002、主表面描述的 Flags 0x1（DXGI_DDI_PRIMARY_OPTIONAL）与
    *     源号的两种取值 0 与 0xFFFFFFFF 都取自开发板实测（来源与第 16 节相同，
    *     见 rk3588gpu-win/docs/external/dxgkrnl/displayable.md 的"主表面描述的取值"一行）。
    *     可显示的 NV12、YUY2 表面还没有在开发板上建过，SDK 头里"未定/未指定"
    *     的取值（MiscFlags 全 1、描述 Flags 全 1、源号 0xFFFFFFFF、格式
    *     UNKNOWN 0）各传入一遍。 */
   {
      const unsigned DISP = DDI_MISC_SHARED | DDI_MISC_DISPLAYABLE_SURFACE;
      const unsigned OPTIONAL = 0x1u;
      const unsigned scanout[] = { DXGI_FMT_NV12, DXGI_FMT_YUY2 };
      const unsigned no_scan[] = { DXGI_FMT_P010, DXGI_FMT_AYUV };

      /* 格式表：内核的"格式可扫描"只收 NV12 与 YUY2，P010、AYUV 与视频格式以外
       * 的值一律不能 */
      CHECK(DXGI_FMT_AYUV == 100u && DXGI_FMT_P010 == 104u);
      CHECK(DXGI_FMT_NV12 == 103u && DXGI_FMT_YUY2 == 107u);
      for (unsigned i = 0; i < 2; ++i) {
         CHECK(VideoFormatScanoutOk(scanout[i]));
         CHECK(!VideoFormatScanoutOk(no_scan[i]));
      }
      CHECK(!VideoFormatScanoutOk(0u));
      CHECK(!VideoFormatScanoutOk(0xffffffffu));
      CHECK(!VideoFormatScanoutOk(DXGI_FMT_B8G8R8A8_UNORM));

      for (unsigned pass = 0; pass < 2; ++pass) {
         const unsigned *fmts = pass == 0 ? scanout : no_scan;
         const bool can = pass == 0;
         for (unsigned f = 0; f < 2; ++f) {
            const unsigned fmt = fmts[f];
            SharedAllocInput in;
            SharedAllocPlan p;

            /* 共享、可显示杂项位、直接描述：可扫描的进 0x21，其余按普通共享
             * （私有标志 0）并把描述标成 NO_SCANOUT */
            in = { true, OPTIONAL, 0u, DISP, fmt, false };
            p = VideoAllocPlanFor(in);
            CHECK(p.cls == (can ? SHARED_ALLOC_DISPLAYABLE : SHARED_ALLOC_PLAIN));
            CHECK(p.priv_flags == (can ? 0x21u : 0u));
            CHECK(p.primary && p.vidpn_source_id == 0u && !p.source_id_replaced);
            CHECK(p.display_candidate);
            CHECK(p.no_scanout == !can);
            /* 0x21 与 F_SCANOUT 的分配 CPU 映射不了，普通共享的能映射 */
            CHECK(AllocPrivCpuInvisible(p.priv_flags) == can);

            /* 描述源号是运行库的无效回答 0xFFFFFFFF：改填 0 并记下改过 */
            in.primary_source_id = DDI_PRIMARY_SRC_ID_INVALID;
            p = VideoAllocPlanFor(in);
            CHECK(p.primary && p.vidpn_source_id == 0u && p.source_id_replaced);
            /* 有效的非 0 源号按原样写 */
            in.primary_source_id = 1u;
            p = VideoAllocPlanFor(in);
            CHECK(p.vidpn_source_id == 1u && !p.source_id_replaced);

            /* 不共享、带直接描述：按主表面建（F_SCANOUT），不看格式；不能扫描
             * 的格式回 NO_SCANOUT */
            in = { true, OPTIONAL, 0u, 0x20000u, fmt, false };
            p = VideoAllocPlanFor(in);
            CHECK(p.cls == SHARED_ALLOC_PRIMARY && p.priv_flags == 0x8u);
            CHECK(p.primary && p.no_scanout == !can);
            CHECK(AllocPrivCpuInvisible(p.priv_flags));

            /* 共享、可显示杂项位、没有描述（合成交换链的后备缓冲）：可扫描的
             * 进 0x21，其余普通共享；都没有源号可填，不置 Primary */
            in = { false, 0u, 0u, DISP, fmt, false };
            p = VideoAllocPlanFor(in);
            CHECK(p.cls == (can ? SHARED_ALLOC_DISPLAYABLE : SHARED_ALLOC_PLAIN));
            CHECK(!p.primary && p.vidpn_source_id == 0u);
            CHECK(p.display_candidate && !p.no_scanout);

            /* 只有直接描述、不带可显示杂项位（接口低于 2.0 时的共享缓冲）：
             * 显示候选由描述给出，可扫描的进 0x21 */
            in = { true, OPTIONAL, 0u, DDI_MISC_SHARED, fmt, false };
            p = VideoAllocPlanFor(in);
            CHECK(p.cls == (can ? SHARED_ALLOC_DISPLAYABLE : SHARED_ALLOC_PLAIN));
            CHECK(p.primary && p.display_candidate);

            /* 间接呈现：不置 Primary，共享 + 可显示位时仍按显示类建 */
            in = { true, DDI_PRIMARY_INDIRECT, 0u, DISP, fmt, false };
            p = VideoAllocPlanFor(in);
            CHECK(!p.primary);
            CHECK(p.cls == (can ? SHARED_ALLOC_DISPLAYABLE : SHARED_ALLOC_PLAIN));

            /* 共享、既不带可显示位也没有描述（普通共享句柄）：按普通共享建，
             * 不是显示候选，也没有源号可填 */
            in = { false, 0u, 0u, DDI_MISC_SHARED, fmt, false };
            p = VideoAllocPlanFor(in);
            CHECK(p.cls == SHARED_ALLOC_PLAIN && p.priv_flags == 0u);
            CHECK(!p.primary && !p.display_candidate && !p.no_scanout);

            /* 不共享、只带可显示杂项位、没有描述：按普通分配建，不置 Primary
             * （Primary 只由直接主表面描述给出）。显示候选要求 SHARED 与
             * DISPLAYABLE_SURFACE 两位同时带（IsDisplayableResource），只有可显示
             * 位的资源不是候选，也没有 NO_SCANOUT 可回写 */
            in = { false, 0u, 0u, DDI_MISC_DISPLAYABLE_SURFACE, fmt, false };
            p = VideoAllocPlanFor(in);
            CHECK(p.cls == SHARED_ALLOC_PLAIN && p.priv_flags == 0u);
            CHECK(!p.primary && !p.display_candidate && !p.no_scanout);

            /* 不共享、没有描述、没有可显示位：普通分配 */
            in = { false, 0u, 0u, 0u, fmt, false };
            p = VideoAllocPlanFor(in);
            CHECK(p.cls == SHARED_ALLOC_PLAIN && p.priv_flags == 0u);
            CHECK(!p.primary && !p.display_candidate && !p.no_scanout);
         }
      }

      /* SDK 头的未定取值：描述 Flags 全 1（含 INDIRECT）、MiscFlags 全 1、
       * 格式 UNKNOWN 0。INDIRECT 时按间接呈现处理，不置 Primary */
      {
         SharedAllocInput in = { true, 0xffffffffu, 0u, DISP, DXGI_FMT_NV12, false };
         CHECK(!VideoAllocPlanFor(in).primary);
      }
      {
         SharedAllocInput in = { false, 0u, 0u, 0xffffffffu, DXGI_FMT_YUY2, false };
         SharedAllocPlan p = VideoAllocPlanFor(in);
         CHECK(p.cls == SHARED_ALLOC_DISPLAYABLE && p.priv_flags == 0x21u);
         CHECK(!p.primary);
      }
      {
         SharedAllocInput in = { true, OPTIONAL, 0u, DISP, 0u, false };
         SharedAllocPlan p = VideoAllocPlanFor(in);
         CHECK(p.cls == SHARED_ALLOC_PLAIN && p.primary && p.no_scanout);
      }

      /* 格式能力里的可显示位：NV12、YUY2 报；P010、AYUV 与其余视频格式不报；
       * 四种 RGB 照旧；UNKNOWN 与 FORCE_UINT 不报 */
      CHECK(DisplayableFormatOk(DXGI_FMT_NV12));
      CHECK(DisplayableFormatOk(DXGI_FMT_YUY2));
      CHECK(!DisplayableFormatOk(DXGI_FMT_P010));
      CHECK(!DisplayableFormatOk(DXGI_FMT_AYUV));
      CHECK(!DisplayableFormatOk(101u));   /* Y410 */
      CHECK(!DisplayableFormatOk(102u));   /* Y416 */
      CHECK(!DisplayableFormatOk(105u));   /* P016 */
      CHECK(!DisplayableFormatOk(108u));   /* Y210 */
      CHECK(!DisplayableFormatOk(109u));   /* Y216 */
      CHECK(!DisplayableFormatOk(110u));   /* NV11 */
      CHECK(DisplayableFormatOk(DXGI_FMT_B8G8R8A8_UNORM));
      CHECK(DisplayableFormatOk(DXGI_FMT_R8G8B8A8_UNORM));
      CHECK(DisplayableFormatOk(DXGI_FMT_R16G16B16A16_FLOAT));
      CHECK(DisplayableFormatOk(DXGI_FMT_R10G10B10A2_UNORM));
      CHECK(!DisplayableFormatOk(DXGI_FMT_B8G8R8X8_UNORM));
      CHECK(!DisplayableFormatOk(DXGI_FMT_B8G8R8A8_UNORM_SRGB));
      CHECK(!DisplayableFormatOk(0u));
      CHECK(!DisplayableFormatOk(0xffffffffu));
   }
}

static void
test_video_format_caps_and_format_names(void)
{
   /* 49. YUY2 与 NV12 的视频格式能力位与 DXGI_FORMAT 名称表。
    *     依据：um/d3d10umddi.h 的 D3D11_1DDI_FORMAT_SUPPORT_DECODER_OUTPUT（0x20）、
    *     D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT（0x40）、
    *     D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT（0x80），以及 um/d3d11.h 的
    *     D3D11_FORMAT_SUPPORT_* 对应位。功能等级 10_1 及以上设备（开发板实测 fl101=1）
    *     在 Device.cpp 的 CheckFormatSupportCaps 中对四种视频格式统一调用
    *     VideoFormat.h 的 vfmtCheckFormatSupportForDeviceWithYuy2：
    *       - 开发板实测（视频设备可用、VDPU381=1、RKJPEGD=0，报告 VP9 两个解码 profile、
    *         无接受 YUY2 的解码 profile，fmt=107 与 fmt=103）：YUY2 返回 0xC0
    *         （VP_OUTPUT | VP_INPUT），NV12 保持 0xE0（DECODER_OUTPUT | VP_OUTPUT | VP_INPUT）；
    *       - 视频设备同时报告 MJPEG/JPEG 4:2:2 解码 profile 时：YUY2 返回 0xE0；
    *       - 未报告任何解码 profile 时：NV12 与 YUY2 均返回 0xC0，P010 与 AYUV 保持 0x80。
    *     格式名：Format.cpp 的 FormatToName 直接调用 UmdPolicy.h 的 DxgiFormatName，
    *     覆盖 shared/dxgiformat.h 的视频格式枚举与未定义取值（UNKNOWN 0、FORCE_UINT
    *     0xFFFFFFFF、缺口值）。 */
   {
      /* 开发板实测输入：fmt=107（DXGI_FORMAT_YUY2）、fmt=103（DXGI_FORMAT_NV12），
       * 视频设备可用且报告解码 profile（decode_profile_reported=1），RKJPEGD=0 时
       * yuy2_profile_reported=0。 */
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(107u, 1, 0) == 0xC0u);
      CHECK((vfmtCheckFormatSupportForDeviceWithYuy2(107u, 1, 0) &
             (VID_FMT_SUPPORT_VP_OUTPUT | VID_FMT_SUPPORT_VP_INPUT)) ==
            (0x40u | 0x80u));
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(107u, 1, 1) == 0xE0u);
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(107u, 0, 0) == 0xC0u);

      /* NV12（103）保持 0xE0（未报告解码 profile 时 0xC0），P010（104）与 AYUV（100）不变 */
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(103u, 1, 0) == 0xE0u);
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(103u, 1, 1) == 0xE0u);
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(103u, 0, 0) == 0xC0u);
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(104u, 1, 0) == 0xA0u);
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(104u, 0, 0) == 0x80u);
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(100u, 1, 1) == 0x80u);
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(0u, 1, 1) == 0u);
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(0xffffffffu, 1, 1) == 0u);

      /* 11.x 设备、叠加开关开时，CheckFormatSupportCaps 的视频分支在返回前或上
       * MpoPresent.h 的 OverlayFormatSupportBit（D3D11_1DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY
       * 0x8000 [SDK: um/d3d10umddi.h]）：NV12、YUY2 带这一位，P010、AYUV 不带。
       * 开发板实测输入同上（NV12 0xE0、YUY2 0xC0）。 */
      {
         namespace mpo = d3d10umd_mpo;
         struct VideoCase {
            unsigned fmt;
            int decode_reported, yuy2_reported;
            unsigned on11;   /* 11.x 设备、开关开 */
         };
         static const VideoCase cases[] = {
            { 103u, 1, 0, 0x80E0u },   /* NV12，开发板实测输入 0xE0 */
            { 103u, 1, 1, 0x80E0u },
            { 103u, 0, 0, 0x80C0u },
            { 107u, 1, 0, 0x80C0u },   /* YUY2，开发板实测输入 0xC0 */
            { 107u, 1, 1, 0x80E0u },
            { 107u, 0, 0, 0x80C0u },
            { 104u, 1, 0, 0xA0u },     /* P010 不变 */
            { 104u, 0, 0, 0x80u },
            { 100u, 1, 1, 0x80u },     /* AYUV 不变 */
         };
         for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            const VideoCase &c = cases[i];
            const unsigned video =
               vfmtCheckFormatSupportForDeviceWithYuy2(c.fmt, c.decode_reported, c.yuy2_reported);
            CHECK((video | mpo::OverlayFormatSupportBit(true, true, c.fmt)) == c.on11);
            /* 10.x 设备或开关关：与没有这一位时逐位相同 */
            CHECK((video | mpo::OverlayFormatSupportBit(false, true, c.fmt)) == video);
            CHECK((video | mpo::OverlayFormatSupportBit(true, false, c.fmt)) == video);
            CHECK((video | mpo::OverlayFormatSupportBit(false, false, c.fmt)) == video);
         }
         /* 视频能力位与叠加位互不重叠：或上之后视频三位原样保留 */
         CHECK((mpo::FORMAT_SUPPORT_MULTIPLANE_OVERLAY &
                (VID_FMT_SUPPORT_DECODER_OUTPUT | VID_FMT_SUPPORT_VP_OUTPUT |
                 VID_FMT_SUPPORT_VP_INPUT)) == 0u);
      }

      /* DXGI_FORMAT 名称表（FormatToName 共用实现 DxgiFormatName） */
      CHECK(strcmp(DxgiFormatName(103u), "DXGI_FORMAT_NV12") == 0);
      CHECK(strcmp(DxgiFormatName(107u), "DXGI_FORMAT_YUY2") == 0);
      CHECK(strcmp(DxgiFormatName(100u), "DXGI_FORMAT_AYUV") == 0);
      CHECK(strcmp(DxgiFormatName(101u), "DXGI_FORMAT_Y410") == 0);
      CHECK(strcmp(DxgiFormatName(102u), "DXGI_FORMAT_Y416") == 0);
      CHECK(strcmp(DxgiFormatName(104u), "DXGI_FORMAT_P010") == 0);
      CHECK(strcmp(DxgiFormatName(105u), "DXGI_FORMAT_P016") == 0);
      CHECK(strcmp(DxgiFormatName(106u), "DXGI_FORMAT_420_OPAQUE") == 0);
      CHECK(strcmp(DxgiFormatName(108u), "DXGI_FORMAT_Y210") == 0);
      CHECK(strcmp(DxgiFormatName(109u), "DXGI_FORMAT_Y216") == 0);
      CHECK(strcmp(DxgiFormatName(110u), "DXGI_FORMAT_NV11") == 0);
      CHECK(strcmp(DxgiFormatName(111u), "DXGI_FORMAT_AI44") == 0);
      CHECK(strcmp(DxgiFormatName(112u), "DXGI_FORMAT_IA44") == 0);
      CHECK(strcmp(DxgiFormatName(113u), "DXGI_FORMAT_P8") == 0);
      CHECK(strcmp(DxgiFormatName(114u), "DXGI_FORMAT_A8P8") == 0);
      CHECK(strcmp(DxgiFormatName(115u), "DXGI_FORMAT_B4G4R4A4_UNORM") == 0);
      CHECK(strcmp(DxgiFormatName(130u), "DXGI_FORMAT_P208") == 0);
      CHECK(strcmp(DxgiFormatName(131u), "DXGI_FORMAT_V208") == 0);
      CHECK(strcmp(DxgiFormatName(132u), "DXGI_FORMAT_V408") == 0);
      CHECK(strcmp(DxgiFormatName(189u), "DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE") == 0);
      CHECK(strcmp(DxgiFormatName(190u), "DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE") == 0);
      CHECK(strcmp(DxgiFormatName(191u), "DXGI_FORMAT_A4B4G4R4_UNORM") == 0);
      /* 既有 RGB 与未定义数值核对 */
      CHECK(strcmp(DxgiFormatName(0u), "DXGI_FORMAT_UNKNOWN") == 0);
      CHECK(strcmp(DxgiFormatName(28u), "DXGI_FORMAT_R8G8B8A8_UNORM") == 0);
      CHECK(strcmp(DxgiFormatName(87u), "DXGI_FORMAT_B8G8R8A8_UNORM") == 0);
      CHECK(strcmp(DxgiFormatName(116u), "???") == 0);
      CHECK(strcmp(DxgiFormatName(129u), "???") == 0);
      CHECK(strcmp(DxgiFormatName(133u), "???") == 0);
      CHECK(strcmp(DxgiFormatName(188u), "???") == 0);
      CHECK(strcmp(DxgiFormatName(192u), "???") == 0);
      CHECK(strcmp(DxgiFormatName(200u), "???") == 0);
      CHECK(strcmp(DxgiFormatName(0xffffffffu), "???") == 0);

      char text[96];
      UnsupportedDxgiFormatText(text, sizeof text, 103u, DxgiFormatName(103u));
      CHECK(strcmp(text, "unsupported DXGI format 103 (DXGI_FORMAT_NV12)") == 0);
      UnsupportedDxgiFormatText(text, sizeof text, 107u, DxgiFormatName(107u));
      CHECK(strcmp(text, "unsupported DXGI format 107 (DXGI_FORMAT_YUY2)") == 0);
      UnsupportedDxgiFormatText(text, sizeof text, 200u, DxgiFormatName(200u));
      CHECK(strcmp(text, "unsupported DXGI format 200 (unknown)") == 0);
   }
}

static void
test_threading_caps(void)
{
   /* 50. 类型 128 的线程能力（UmdPolicy.h 的 CAPS_TYPE_THREADING 分支）：开关开时
    *    报 D3D11DDICAPS_FREETHREADED | D3D11DDICAPS_COMMANDLISTS_BUILD_2（0x5），
    *    关时报 0；运行时据此决定是否并发调创建入口、是否用驱动的命令列表。
    *    单线程提示不影响能力字（取能力时还没有设备，ThreadPolicy.h 第一节）。
    *    DataSize 的处理不变：应答仍是一个 32 位字，0～3 不写、4 起写入（第 43b 节）。 */
   {
      unsigned words[D3D11_CAPS_MAX_WORDS] = { 0xdeadbeefu, 0xfeedfaceu };
      unsigned nwords = 7u;

      CHECK(d3d10umd_thread::ThreadingCaps(true, false) == 0x5u);
      CHECK(d3d10umd_thread::ThreadingCaps(true, true) == 0x5u);
      CHECK(d3d10umd_thread::ThreadingCaps(false, false) == 0u);
      CHECK(d3d10umd_thread::ThreadingCaps(false, true) == 0u);

      g_threading_switch_on = true;
      CHECK(D3D11CapsAnswer(CAPS_TYPE_THREADING, true, false, words, &nwords));
      CHECK(nwords == 1u && words[0] == 0x5u);
      CHECK(!CapsAnswerFitsDataSize(0u, nwords));
      CHECK(!CapsAnswerFitsDataSize(3u, nwords));
      CHECK(CapsAnswerFitsDataSize(4u, nwords));
      CHECK(CapsAnswerFitsDataSize(8u, nwords));

      g_threading_switch_on = false;
      CHECK(D3D11CapsAnswer(CAPS_TYPE_THREADING, true, true, words, &nwords, false));
      CHECK(nwords == 1u && words[0] == 0u);
      /* 接口开关（d3d11）关着时照旧一概不答，与线程开关无关 */
      CHECK(!D3D11CapsAnswer(CAPS_TYPE_THREADING, false, false, words, &nwords));

      g_threading_switch_on = true;   /* 之后的用例按缺省开 */
   }
}

static void
test_present_duration(void)
{
   /* 51. 呈现时长查询的转发（UmdPolicy.h 的 PresentDurationAnswerFor）。D3D11 的
    *    _CheckPresentDurationSupport 与 D3D9 的 D3D9CheckPresentDurationSupport 用
    *    同一段判定：内核收下时两个最接近值原样写出，取不到时回答 0/0 并给原因串。
    *    应答按内核的三种情形各一格：支持（416593, 500000, 0）、本源目标不支持
    *    （0, 0, 原因码 2）、Escape 发不出去（返回码非 0）与信封被拒（status 非 0）。
    *    请求按开发板实测的源号 0 与三个时长 416667、417083、333333 原样输入，
    *    核对源号与时长没有被本层改动。 */
   {
      static const unsigned board_durations[] = { 416667u, 417083u, 333333u };
      PresentDurationRequest request;
      PresentDurationReply reply;
      PresentDurationAnswer answer;

      /* 51a. D3D11 一侧：请求源号 0 与三个开发板实测时长，应答为支持。 */
      for (unsigned i = 0; i < 3; ++i) {
         request.vidpn_source_id = 0;          /* 开发板实测 */
         request.desired = board_durations[i]; /* 开发板实测 */
         reply = {};
         reply.channel = PRESENT_DURATION_OK;
         reply.closest_smaller = 416593u;
         reply.closest_larger = 500000u;
         reply.reason = 0u;
         answer = PresentDurationAnswerFor(request, reply);
         CHECK(answer.source == 0);
         CHECK(answer.desired == board_durations[i]);
         CHECK(answer.closest_smaller == 416593u);
         CHECK(answer.closest_larger == 500000u);
         CHECK(strcmp(answer.reason_name, "ok") == 0);
      }

      /* 51b. D3D11 一侧：内核说本源的目标不支持可变刷新率（原因码 2）。 */
      request.vidpn_source_id = 0;
      request.desired = 416667u;
      reply = {};
      reply.channel = PRESENT_DURATION_OK;
      reply.reason = 2u;
      answer = PresentDurationAnswerFor(request, reply);
      CHECK(answer.closest_smaller == 0u);
      CHECK(answer.closest_larger == 0u);
      CHECK(strcmp(answer.reason_name, "target not capable") == 0);

      /* 51c. D3D11 一侧：Escape 发不出去（通道返回码 0xC000000D）与信封被拒
       *    （status 0xC000000D）：回答 0/0，原因串分开，返回码原样带回。 */
      reply = {};
      reply.channel = PRESENT_DURATION_SEND_FAILED;
      reply.nt = 0xC000000Du;
      answer = PresentDurationAnswerFor(request, reply);
      CHECK(answer.closest_smaller == 0u);
      CHECK(answer.closest_larger == 0u);
      CHECK(strcmp(answer.reason_name, "escape send failed") == 0);
      CHECK(answer.nt == 0xC000000Du);
      reply.channel = PRESENT_DURATION_REFUSED;
      reply.nt = 0u;
      reply.status = 0xC000000Du;
      answer = PresentDurationAnswerFor(request, reply);
      CHECK(answer.closest_smaller == 0u);
      CHECK(answer.closest_larger == 0u);
      CHECK(strcmp(answer.reason_name, "escape refused") == 0);
      CHECK(answer.status == 0xC000000Du);
      /* 软件屏：没有 WDDM kmod 设备。 */
      reply = {};
      reply.channel = PRESENT_DURATION_NO_DEVICE;
      answer = PresentDurationAnswerFor(request, reply);
      CHECK(answer.closest_smaller == 0u);
      CHECK(answer.closest_larger == 0u);
      CHECK(strcmp(answer.reason_name, "no wddm kmod device") == 0);

      /* 51d. D3D9 一侧用同一段判定，三个应答各一格；请求取开发板实测的源号 0，
       *    另带 DP 口的源号 2（本驱动有三个源）。 */
      request.vidpn_source_id = 0;
      request.desired = 417083u;
      reply = {};
      reply.channel = PRESENT_DURATION_OK;
      reply.closest_smaller = 416593u;
      reply.closest_larger = 500000u;
      reply.reason = 0u;
      answer = PresentDurationAnswerFor(request, reply);
      CHECK(answer.source == 0);
      CHECK(answer.desired == 417083u);
      CHECK(answer.closest_smaller == 416593u);
      CHECK(answer.closest_larger == 500000u);
      CHECK(strcmp(answer.reason_name, "ok") == 0);

      request.vidpn_source_id = 2;
      request.desired = 333333u;
      reply = {};
      reply.channel = PRESENT_DURATION_OK;
      reply.reason = 2u;
      answer = PresentDurationAnswerFor(request, reply);
      CHECK(answer.source == 2);
      CHECK(answer.desired == 333333u);
      CHECK(answer.closest_smaller == 0u);
      CHECK(answer.closest_larger == 0u);
      CHECK(strcmp(answer.reason_name, "target not capable") == 0);

      reply = {};
      reply.channel = PRESENT_DURATION_SEND_FAILED;
      reply.nt = 0xC000000Du;
      answer = PresentDurationAnswerFor(request, reply);
      CHECK(answer.closest_smaller == 0u);
      CHECK(answer.closest_larger == 0u);
      CHECK(strcmp(answer.reason_name, "escape send failed") == 0);

      /* 51e. 原因码的名字与内核的同值镜像：0～5 各一个，表外取值回 unknown。 */
      CHECK(strcmp(PresentDurationReasonName(0u), "ok") == 0);
      CHECK(strcmp(PresentDurationReasonName(1u), "duration max") == 0);
      CHECK(strcmp(PresentDurationReasonName(2u), "target not capable") == 0);
      CHECK(strcmp(PresentDurationReasonName(3u), "clone timings differ") == 0);
      CHECK(strcmp(PresentDurationReasonName(4u), "no nominal timing") == 0);
      CHECK(strcmp(PresentDurationReasonName(5u), "no reachable duration") == 0);
      CHECK(strcmp(PresentDurationReasonName(6u), "unknown") == 0);
   }
}

static void
test_present_subresource(void)
{
   /* 52. 交帧回调的子资源判定（PresentSubresourceOkFor）。参数次序：合成路线、源子资源号、
    * 目的子资源号、有无目的、源是否视频格式的纹理数组、层数、mip 级数。 */
   {
      const char *const no_field = "sub-resource index cannot be expressed by DXGIDDICB_PRESENT";
      const char *const not_video =
         "sub-resource index != 0 and the source is not a video texture array";
      const char *const range = "sub-resource index out of range";

      /* 52a. 子资源 0：各类源在各条路线上都能交，与路线、源的种类无关（flip 模型、
       * 合成交换链缓冲、共享面、BitBlt 模型都是单层非视频资源；视频数组的第 0 层同样）。 */
      for (unsigned compose = 0; compose < 2u; compose++) {
         CHECK(PresentSubresourceOkFor(compose != 0, 0u, 0u, false, false, 1u, 1u) == NULL);
         CHECK(PresentSubresourceOkFor(compose != 0, 0u, 0u, true, false, 1u, 1u) == NULL);
         CHECK(PresentSubresourceOkFor(compose != 0, 0u, 0u, false, true, 4u, 1u) == NULL);
         /* 没有目的时目的子资源号不参与判定。 */
         CHECK(PresentSubresourceOkFor(compose != 0, 0u, 7u, false, false, 1u, 1u) == NULL);
      }

      /* 52b. 合成路线、视频格式 4 层数组：层 0～3 能交，4 越界。 */
      for (unsigned k = 0; k < 4u; k++)
         CHECK(PresentSubresourceOkFor(true, k, 0u, false, true, 4u, 1u) == NULL);
      CHECK(strcmp(PresentSubresourceOkFor(true, 4u, 0u, false, true, 4u, 1u), range) == 0);
      CHECK(strcmp(PresentSubresourceOkFor(true, 0xffffffffu, 0u, false, true, 4u, 1u), range) == 0);
      /* 层数 × mip 级数是上界；乘积不按 32 位回绕。 */
      CHECK(PresentSubresourceOkFor(true, 7u, 0u, false, true, 4u, 2u) == NULL);
      CHECK(strcmp(PresentSubresourceOkFor(true, 8u, 0u, false, true, 4u, 2u), range) == 0);
      CHECK(PresentSubresourceOkFor(true, 5u, 0u, false, true, 0x10000u, 0x10000u) == NULL);

      /* 52c. 合成路线、普通 RGB 纹理的子资源 1：不交，原因写源的种类。 */
      CHECK(strcmp(PresentSubresourceOkFor(true, 1u, 0u, false, false, 1u, 1u), not_video) == 0);
      CHECK(strcmp(PresentSubresourceOkFor(true, 1u, 0u, false, false, 2u, 1u), not_video) == 0);

      /* 52d. 不是合成路线（Flip、BitBlt）：视频数组的层 1 也不交，原因与改前相同。 */
      CHECK(strcmp(PresentSubresourceOkFor(false, 1u, 0u, false, true, 4u, 1u), no_field) == 0);
      CHECK(strcmp(PresentSubresourceOkFor(false, 1u, 0u, false, false, 1u, 1u), no_field) == 0);

      /* 52e. 有目的且目的子资源号不为 0：不交，先于其余各条。 */
      CHECK(strcmp(PresentSubresourceOkFor(true, 0u, 1u, true, false, 1u, 1u), no_field) == 0);
      CHECK(strcmp(PresentSubresourceOkFor(true, 1u, 1u, true, true, 4u, 1u), no_field) == 0);
      CHECK(strcmp(PresentSubresourceOkFor(false, 0u, 1u, true, false, 1u, 1u), no_field) == 0);
      /* 有目的、目的子资源号为 0、合成路线的视频数组层 2：能交。 */
      CHECK(PresentSubresourceOkFor(true, 2u, 0u, true, true, 4u, 1u) == NULL);

      /* 52f. 开发板实测：d3d11probe -dswap 的第二次 PresentBuffer，合成路线，
       * srcSub=1 dstSub=0，没有目的，源是 NV12 960x540 的 4 层数组（MiscFlags=0x20002
       * BindFlags=0x288），单 mip。第一次是 srcSub=0。 */
      CHECK(PresentSubresourceOkFor(true, 0u, 0u, false, true, 4u, 1u) == NULL);
      CHECK(PresentSubresourceOkFor(true, 1u, 0u, false, true, 4u, 1u) == NULL);
   }
}

static void
test_present_resolve_route(void)
{
   /* 53. 多采样的 BitBlt 模型后备缓冲的选路（UmdPolicy.h 第十二节的
    *     PRESENT_ROUTE_RESOLVE_CB）。开发板实测（
    *     dt-umd-1440.log）：窗口后备缓冲 DXGI_FORMAT_R8G8B8A8_UNORM_SRGB、184x161、
    *     MiscFlags=0x8（DISCARD_ON_PRESENT）、BindFlags=0xa0（BIND_PRESENT |
    *     BIND_RENDER_TARGET）、samples=4，建成设备分配（hAllocation=0x0，没有 KMT
    *     分配句柄），且 pDXGIContext 不透明（DXGI 1.6.1 表，取不到窗口）。改前这一帧
    *     先选 gpu_copy_present_cb、交帧回调因没有分配句柄而跳过，最后回
    *     DXGI_DDI_ERR_UNSUPPORTED；改后选 resolve_present_cb：先解析进驱动自己的
    *     线性中转分配再交帧。 */
   {
      const char *resolve_name = "resolve_present_cb";
      const char *copy_name = "gpu_copy_present_cb";

      /* 53a. 开发板实测的那一帧：选解析路线，不再落 GDI 读回 */
      {
         RouteCase in = GpuInputs();
         in.window_unknown = true;   /* 1.6.1 表：pDXGIContext 不透明，没有窗口 */
         in.has_window = false;
         in.client_size_match = false;
         in.src_samples = 4;
         in.src_has_allocation = false;
         unsigned asked = 0;
         PresentRouteDecision d = Decide(in, &asked);
         CHECK(strcmp(PresentRouteName(d.route), resolve_name) == 0);
         CHECK(d.route != PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_OK);
         /* 不查源的修饰符：交给内核的是中转分配，解析走 GPU blit */
         CHECK((asked & ASK_AFBC) == 0);
         /* 格式、关闭开关与拷贝程序三项照查 */
         CHECK((asked & ASK_FORMAT) != 0);
         CHECK((asked & ASK_SWITCH) != 0);
         CHECK((asked & ASK_KIT) != 0);
      }

      /* 53b. 旧档（1.0～1.3 表）下窗口已知、尺寸也对得上：同样选解析路线 */
      {
         RouteCase in = GpuInputs();
         in.src_samples = 4;
         in.src_has_allocation = false;
         CHECK(strcmp(PresentRouteName(Decide(in).route), resolve_name) == 0);
      }

      /* 53c. 其余采样数：2、4、8、16 都选解析路线；0（未指定）与 1 按单采样，
       * 照旧选 gpu_copy_present_cb */
      {
         const unsigned multi[] = { 2u, 4u, 8u, 16u };
         for (unsigned k = 0; k < 4u; k++) {
            RouteCase in = GpuInputs();
            in.src_samples = multi[k];
            in.src_has_allocation = false;
            CHECK(strcmp(PresentRouteName(Decide(in).route), resolve_name) == 0);
         }
         RouteCase in = GpuInputs();
         in.src_samples = 0;
         in.src_has_allocation = false;
         CHECK(strcmp(PresentRouteName(Decide(in).route), copy_name) == 0);
         in.src_samples = 1;
         CHECK(strcmp(PresentRouteName(Decide(in).route), copy_name) == 0);
      }

      /* 53d. 单采样的现有呈现用例不变：有分配句柄时选 gpu_copy_present_cb；
       * 没有时也照旧选它（交帧回调在交的时候跳过，落 GDI 读回） */
      {
         RouteCase in = GpuInputs();
         CHECK(strcmp(PresentRouteName(Decide(in).route), copy_name) == 0);
         in.src_has_allocation = false;
         CHECK(strcmp(PresentRouteName(Decide(in).route), copy_name) == 0);
      }

      /* 53e. 格式不在接的族里：不管采样数都落 GDI 读回，原因是格式 */
      {
         RouteCase in = GpuInputs();
         in.src_samples = 4;
         in.src_has_allocation = false;
         in.format_ok = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_FORMAT);
      }

      /* 53f. 关闭开关关着、拷贝程序没建好：解析路线同样走不了 */
      {
         RouteCase in = GpuInputs();
         in.src_samples = 4;
         in.src_has_allocation = false;
         in.gpu_switch_on = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_SWITCH);

         in = GpuInputs();
         in.src_samples = 4;
         in.src_has_allocation = false;
         in.kit_ready = false;
         d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_KIT);
      }

      /* 53g. 本驱动里不存在的组合（多采样又带着分配句柄：共享路线只收单采样）：
       * 不选解析路线，照旧走 gpu_copy_present_cb，日志里能看到它拿到的分配句柄 */
      {
         RouteCase in = GpuInputs();
         in.src_samples = 4;
         in.src_has_allocation = true;
         CHECK(strcmp(PresentRouteName(Decide(in).route), copy_name) == 0);
      }

      /* 53h. 不是 BitBlt 模型后备缓冲的多采样帧：不进本节的判定 */
      {
         RouteCase in = GpuInputs();
         in.blt_model_src = false;
         in.src_samples = 4;
         in.src_has_allocation = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_NOT_BLT_MODEL);
      }
   }
}

static void
test_adapter_registry_switch(void)
{
   /* 54. 适配器键作开关来源（UmdPolicy.h 的 ADAPTER 来源）：排在环境变量之后、
    *     旧版本的固定路径文件之前；读到 1 即命中。 */
   {
      const ProcessSwitchSpec &sw = NOCOMP_SWITCH;
      CHECK(EvaluateProcessSwitch(sw, NULL, false, false, true) ==
            SWITCH_SOURCE_ADAPTER_KEY);
      CHECK(EvaluateProcessSwitch(sw, "1", true, true, true) == SWITCH_SOURCE_ENV);
      CHECK(EvaluateProcessSwitch(sw, NULL, true, true, true) ==
            SWITCH_SOURCE_ADAPTER_KEY);
      CHECK(ProcessSwitchOn(sw, SWITCH_SOURCE_ADAPTER_KEY));

      D3D11SwitchSource s =
         EvaluateD3D11Switch(false, NULL, false, false, false, true);
      CHECK(s == D3D11_SWITCH_OFF_ADAPTER_KEY && !D3D11SwitchIsOn(s));
      CHECK(EvaluateD3D11Switch(false, "0", false, false, false, true) ==
            D3D11_SWITCH_OFF_ENV);
      CHECK(EvaluateD3D11Switch(false, NULL, true, false, false, true) ==
            D3D11_SWITCH_OFF_ADAPTER_KEY);

      FlLevelSwitchInputs in = {};
      in.fl11_adapter_key = true;
      FlLevelCap cap = FlLevelCapFor(in);
      CHECK(cap.highest == 1u && cap.source == FL_CAP_SOURCE_ADAPTER_FL11);
      in = FlLevelSwitchInputs{};
      in.fl111_adapter_key = true;
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 2u && cap.source == FL_CAP_SOURCE_ADAPTER_FL111);
      CHECK(strcmp(FlLevelCapSourceName(FL_CAP_SOURCE_ADAPTER_FL11),
                   "adapter key RK_UMD_FL11=1") == 0);

      bool invalid = false;
      DdiSwitchSource src = DDI_SWITCH_DEFAULT;
      DdiLimit lim = EvaluateDdiLimit(NULL, false, false, &invalid, &src, true);
      CHECK(lim == DDI_LIMIT_111 && src == DDI_SWITCH_OFF_ADAPTER_KEY && !invalid);
      CHECK(EvaluateDdiLimit(NULL, true, false, &invalid, &src, true) ==
            DDI_LIMIT_111 && src == DDI_SWITCH_OFF_ADAPTER_KEY);
   }
}

static void
test_key_line_flush(void)
{
   /* 55. 关键行的落盘口径（UmdPolicy.h 的 KeyLineFlushDue、KeyFlushModeFor、
    *     KeyFlushEachEstimateMs）。时刻按 GetTickCount64 的毫秒传入：开机不久的小值
    *     与超过 32 位（开机 49.7 天以上）的值各一组。成串的行按 D3D11 运行时建设备
    *     时的格式问答传入：Device.cpp 注释记的 85 个格式，每格式 CheckFormatSupport
    *     一行、CheckMultisampleQualityLevels 的 2/4/8/16 采样各一行，共 425 行，
    *     分布在文件头之后 300 ms 内。 */
   {
      const unsigned long long bases[] = { 8425ull, 0x100000000ull + 123ull };

      for (unsigned b = 0; b < sizeof bases / sizeof bases[0]; b++) {
         const unsigned long long t0 = bases[b];

         /* 本进程还没落盘过：两种口径都落盘 */
         CHECK(KeyLineFlushDue(KEY_FLUSH_INTERVAL, false, t0, 0));
         CHECK(KeyLineFlushDue(KEY_FLUSH_EACH, false, t0, 0));
         /* 间隔内不落盘，满间隔（含恰好 1000 ms）落盘；逐行口径每行都落盘 */
         CHECK(!KeyLineFlushDue(KEY_FLUSH_INTERVAL, true, t0, t0));
         CHECK(!KeyLineFlushDue(KEY_FLUSH_INTERVAL, true, t0 + 999, t0));
         CHECK(KeyLineFlushDue(KEY_FLUSH_INTERVAL, true, t0 + 1000, t0));
         CHECK(KeyLineFlushDue(KEY_FLUSH_INTERVAL, true, t0 + 60000, t0));
         CHECK(KeyLineFlushDue(KEY_FLUSH_EACH, true, t0, t0));
         CHECK(KeyLineFlushDue(KEY_FLUSH_EACH, true, t0 + 1, t0));
         /* 时钟倒退按到期处理 */
         CHECK(KeyLineFlushDue(KEY_FLUSH_INTERVAL, true, t0 - 1, t0));

         /* 文件头落盘在 t0，其后 300 ms 内 425 行关键行，再隔 1.5 s 一行 */
         for (int m = 0; m < 2; m++) {
            const KeyFlushMode mode = m ? KEY_FLUSH_EACH : KEY_FLUSH_INTERVAL;
            unsigned long long last = t0;
            unsigned flushes = 0;

            for (unsigned i = 0; i < 425; i++) {
               const unsigned long long now = t0 + 1 + i * 300ull / 425ull;
               if (KeyLineFlushDue(mode, true, now, last)) {
                  flushes++;
                  last = now;
               }
            }
            CHECK(flushes == (m ? 425u : 0u));

            const unsigned long long later = t0 + 1 + 300 + 1500;
            CHECK(KeyLineFlushDue(mode, true, later, last));
         }

         /* 一串持续 3.5 s 的行（每 10 ms 一行）：缺省口径每 1000 ms 落盘一次 */
         {
            unsigned long long last = t0;
            unsigned flushes = 0;
            for (unsigned long long now = t0 + 10; now <= t0 + 3500; now += 10) {
               if (KeyLineFlushDue(KEY_FLUSH_INTERVAL, true, now, last)) {
                  flushes++;
                  last = now;
               }
            }
            CHECK(flushes == 3u);
         }
      }

      /* 开关：环境变量恰为 "each"，或开关文件存在且不是目录 */
      const unsigned long absent = 0xFFFFFFFFul;
      CHECK(KeyFlushModeFor(NULL, absent) == KEY_FLUSH_INTERVAL);
      CHECK(KeyFlushModeFor("each", absent) == KEY_FLUSH_EACH);
      CHECK(KeyFlushModeFor("EACH", absent) == KEY_FLUSH_INTERVAL);
      CHECK(KeyFlushModeFor("eachx", absent) == KEY_FLUSH_INTERVAL);
      CHECK(KeyFlushModeFor("eac", absent) == KEY_FLUSH_INTERVAL);
      CHECK(KeyFlushModeFor("", absent) == KEY_FLUSH_INTERVAL);
      CHECK(KeyFlushModeFor("1", absent) == KEY_FLUSH_INTERVAL);
      CHECK(KeyFlushModeFor(NULL, 0x20ul) == KEY_FLUSH_EACH);    /* 普通文件 */
      CHECK(KeyFlushModeFor(NULL, 0x80ul) == KEY_FLUSH_EACH);
      CHECK(KeyFlushModeFor(NULL, 0x10ul) == KEY_FLUSH_INTERVAL);  /* 同名目录不算 */
      CHECK(KeyFlushModeFor("0", 0x20ul) == KEY_FLUSH_EACH);

      CHECK(strcmp(KeyFlushModeName(KEY_FLUSH_INTERVAL), "at most once per 1000 ms") == 0);
      CHECK(strcmp(KeyFlushModeName(KEY_FLUSH_EACH), "after each key line") == 0);
      CHECK(strcmp(KeyFlushModeName((KeyFlushMode)7), "unknown") == 0);
      CHECK(LOG_KEY_FLUSH_INTERVAL_MS == 1000ull);

      /* 逐行落盘的估算：425 行、2 次落盘合计 71.529 ms，平均 35.7645 ms 一次，
       * 逐行约 15200 ms——与开发板实测 latest 一次的 15.2 s 空档同一量级时即判
       * 空档是逐行落盘。没落盘过时回 0；四舍五入到毫秒。 */
      CHECK(KeyFlushEachEstimateMs(425, 2, 71529) == 15200ull);
      CHECK(KeyFlushEachEstimateMs(425, 0, 0) == 0ull);
      CHECK(KeyFlushEachEstimateMs(0, 3, 9000) == 0ull);
      CHECK(KeyFlushEachEstimateMs(425, 425, 106250) == 106ull);   /* PC 实测平均 0.25 ms：106.25 ms */
      CHECK(KeyFlushEachEstimateMs(1, 1, 1499) == 1ull);
      CHECK(KeyFlushEachEstimateMs(1, 1, 1500) == 2ull);
   }
}

static void
test_present_stage_dda(void)
{
   /* 56. dwm 的桌面复制交换链的帧。开发板实测（第 30.0.1207.526
    *     包）：只建一次桌面复制，
    *     dwm 的桌面复制交换链交 Blt 帧，源 MiscFlags=0x0、BindFlags=0xa8，没有目的，
    *     1.6.1 表的不透明上下文。SDR 时它是 3840x2160 B8G8R8A8、按 AFBC 建（分配
    *     0x2023000 字节 = 线性的 0x1fa4000 加 AFBC 头 0x7f000；12-05 的包上同一块是
    *     1920x1080 线性 0x7e9000）；HDR 时是 FP16（DXGI 10）。改前两种都落 GDI 读回，
    *     没有窗口、不是共享面，回 DXGI_DDI_ERR_UNSUPPORTED（dwm 日志 "PresentMiss #1: no
    *     window, not a shared surface"），dwm 拆掉并重建设备，桌面复制 ACCESS_LOST。
    *     改后两种都走中转：AFBC 解压、FP16 换成 R10G10B10A2_UNORM，再交帧回调。 */
   {
      /* 56a. 源标志：不共享、带 BIND_PRESENT，按 BitBlt 模型后备缓冲认；不是 flip 模型 */
      CHECK(IsBltModelBuffer(0x0u, 0xa8u));
      CHECK(!IsFlipModelBuffer(0x0u, 0xa8u));

      RouteCase dda = BaseInputs();
      dda.blt_model_src = IsBltModelBuffer(0x0u, 0xa8u);
      dda.flipmodel_src = IsFlipModelBuffer(0x0u, 0xa8u);
      dda.shared_src = (0x0u & DDI_MISC_SHARED) != 0;
      dda.window_unknown = true;   /* 1.6.1 表：pDXGIContext 不透明 */
      dda.has_window = false;
      dda.client_size_match = false;
      dda.kit_ready = true;
      dda.src_samples = 1;
      dda.src_has_allocation = true;   /* 走自建共享分配建成，有 KMT 分配句柄 */
      const unsigned all_gpu = ASK_FORMAT | ASK_AFBC | ASK_SWITCH | ASK_KIT;

      /* 56b. SDR：B8G8R8A8 的 AFBC 源走中转，原因 AFBC；不问窗口、尺寸与换算 */
      {
         RouteCase in = dda;
         in.format_ok = PresentBltGpuFormatOk(PRESENT_GPU_FMT_B8G8R8A8_UNORM);
         in.src_afbc = true;
         unsigned asked = 0;
         PresentRouteDecision d = Decide(in, &asked);
         CHECK(d.route == PRESENT_ROUTE_RESOLVE_CB);
         CHECK(d.route != PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_OK);
         CHECK(d.stage == PRESENT_STAGE_AFBC);
         CHECK(strcmp(PresentRouteName(d.route), "resolve_present_cb") == 0);
         CHECK((asked & (ASK_WINDOW | ASK_SIZE | ASK_STAGE | ASK_NOCOMP)) == 0);
         CHECK((asked & all_gpu) == all_gpu);
         /* 内核没报 AFBC_OVL_SCANOUT 时它按线性建（12-05 的包）：照旧直接交帧 */
         in.src_afbc = false;
         d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GPU_COPY_CB);
         CHECK(d.stage == PRESENT_STAGE_NONE);
      }

      /* 56c. HDR：FP16 源走中转，原因格式；换算的 blit 一并解压，不查修饰符 */
      {
         RouteCase in = dda;
         in.format_ok = PresentBltGpuFormatOk(PRESENT_GPU_FMT_R16G16B16A16_FLOAT);
         in.format_stageable =
            PresentStageFormatFor(PRESENT_GPU_FMT_R16G16B16A16_FLOAT) != 0u;
         CHECK(!in.format_ok);
         CHECK(in.format_stageable);
         unsigned asked = 0;
         PresentRouteDecision d = Decide(in, &asked);
         CHECK(d.route == PRESENT_ROUTE_RESOLVE_CB);
         CHECK(d.reason == PRESENT_GPU_OK);
         CHECK(d.stage == PRESENT_STAGE_FORMAT);
         CHECK((asked & ASK_STAGE) != 0);
         CHECK((asked & ASK_AFBC) == 0);
         /* FP16 又是 AFBC：仍记格式（一次 blit 做完两件事） */
         in.src_afbc = true;
         CHECK(Decide(in).stage == PRESENT_STAGE_FORMAT);
      }

      /* 56d. 改前这一帧的落点：没有窗口、不是共享面、回退开关关着 → 回错。规则本身
       * 不变，走中转之后桌面复制的帧不再落到这里 */
      CHECK(GdiMiss(true, (0x0u & DDI_MISC_SHARED) != 0, false) == GDIMISS_ERROR);

      /* 56e. 换算不了的格式照旧按格式落 GDI 读回，不读开关、不建拷贝程序 */
      {
         RouteCase in = dda;
         in.format_ok = false;
         in.format_stageable = false;
         unsigned asked = 0;
         PresentRouteDecision d = Decide(in, &asked);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_FORMAT);
         CHECK(d.stage == PRESENT_STAGE_NONE);
         CHECK((asked & (ASK_SWITCH | ASK_KIT | ASK_AFBC)) == 0);
      }

      /* 56f. 中转同样要关闭开关没关、拷贝程序就绪：不满足时落 GDI 读回，原因照写 */
      {
         RouteCase in = dda;
         in.format_ok = true;
         in.src_afbc = true;
         in.gpu_switch_on = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_SWITCH);
         CHECK(d.stage == PRESENT_STAGE_NONE);
         in.gpu_switch_on = true;
         in.kit_ready = false;
         d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_KIT);
      }

      /* 56g. 多采样又要换算格式：原因记格式，同一次 blit 解析并换算 */
      {
         RouteCase in = dda;
         in.format_ok = false;
         in.format_stageable = true;
         in.src_samples = 4;
         in.src_has_allocation = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_RESOLVE_CB);
         CHECK(d.stage == PRESENT_STAGE_FORMAT);
         in.format_ok = true;
         CHECK(Decide(in).stage == PRESENT_STAGE_MULTISAMPLE);
      }

      /* 56h. 落点格式：三族原样（解析、解压不换格式）；FP16 换 R10G10B10A2_UNORM；
       * 别的格式没有落点。DXGI 号：不换格式时按原样写源（SRGB 写法保留），换了写 24 */
      CHECK(PresentStageFormatFor(PRESENT_GPU_FMT_B8G8R8A8_UNORM) == PRESENT_GPU_FMT_B8G8R8A8_UNORM);
      CHECK(PresentStageFormatFor(PRESENT_GPU_FMT_B8G8R8A8_SRGB) == PRESENT_GPU_FMT_B8G8R8A8_SRGB);
      CHECK(PresentStageFormatFor(PRESENT_GPU_FMT_R8G8B8A8_UNORM) == PRESENT_GPU_FMT_R8G8B8A8_UNORM);
      CHECK(PresentStageFormatFor(PRESENT_GPU_FMT_R8G8B8A8_SRGB) == PRESENT_GPU_FMT_R8G8B8A8_SRGB);
      CHECK(PresentStageFormatFor(PRESENT_GPU_FMT_R10G10B10A2_UNORM) ==
            PRESENT_GPU_FMT_R10G10B10A2_UNORM);
      CHECK(PresentStageFormatFor(PRESENT_GPU_FMT_R16G16B16A16_FLOAT) ==
            PRESENT_GPU_FMT_R10G10B10A2_UNORM);
      CHECK(PresentStageFormatFor(0u) == 0u);        /* PIPE_FORMAT_NONE */
      CHECK(PresentStageFormatFor(9999u) == 0u);     /* 表外取值 */
      CHECK(PresentBltGpuFormatOk(PresentStageFormatFor(PRESENT_GPU_FMT_R16G16B16A16_FLOAT)));
      CHECK(PresentStageDxgiFormatFor(PRESENT_GPU_FMT_B8G8R8A8_UNORM, 87u) == 87u);
      CHECK(PresentStageDxgiFormatFor(PRESENT_GPU_FMT_B8G8R8A8_SRGB, 91u) == 91u);
      CHECK(PresentStageDxgiFormatFor(PRESENT_GPU_FMT_R16G16B16A16_FLOAT, 10u) == 24u);
      CHECK(PRESENT_STAGE_DXGI_R10G10B10A2_UNORM == 24u);

      /* 56i. 原因名（日志 "PresentStage #n:" 与 "PresentResolve #n:" 行引用） */
      CHECK(strcmp(PresentStageCauseName(PRESENT_STAGE_NONE), "none") == 0);
      CHECK(strcmp(PresentStageCauseName(PRESENT_STAGE_FORMAT),
                   "format converted for the copy program") == 0);
      CHECK(strcmp(PresentStageCauseName(PRESENT_STAGE_MULTISAMPLE),
                   "multisampled source resolved") == 0);
      CHECK(strcmp(PresentStageCauseName(PRESENT_STAGE_AFBC),
                   "AFBC source decompressed to linear") == 0);
   }
}

int
main(void)
{
   test_deny_eval_core();
   test_deny_default_and_kill_switch();
   test_deny_file_normalize();
   test_log_sampling_and_cap();
   test_present_route_basic();
   test_map_fail_report();
   test_flip_model_present_fallback();
   test_shared_alloc_plan();
   test_copy_split_subresource();
   test_d3d11_switch_eval();
   test_d3d11_version_table();
   test_screen_kind();
   test_ddi_interface_pre11_1();
   test_caps_answer_11_1();
   test_caps_answer_wddm20();
   test_caps_answer_default_and_pipeline();
   test_cb_window();
   test_dxgi_table_version();
   test_forced_sample_count();
   test_present_gpu_copy_route();
   test_present_gpu_switch_and_reasons();
   test_gdi_readback_10bit();
   test_present_convert_10bit();
   test_pan_draw_state_tristate();
   test_direct_flip();
   test_cpu_invisible_and_subresource_copy();
   test_shared_alloc_shape();
   test_shared_reject_core();
   test_shared_reject_formats_and_errors();
   test_pv_adapter_state();
   test_pv_adapter_entry();
   test_pv_adapter_render_side();
   test_pv_qai_luid();
   test_registry_switch();
   test_shared_open_shape();
   test_fl11_switch_and_level();
   test_ddi_limit_switch();
   test_mappable_default();
   test_texture_layout();
   test_wddm20_dropped_fields();
   test_resource_dimension_caps();
   test_shader_cache_caps();
   test_fl_level_cap_switches();
   test_tiled_resource_limits();
   test_tiled_pool_and_pipeline();
   test_tiled_tier1_caps();
   test_present_context_and_window_unknown();
   test_present_route_window_unknown();
   test_present1_args();
   test_present1_submit();
   test_dsa_variant();
   test_displayable_video_alloc();
   test_video_format_caps_and_format_names();
   test_threading_caps();
   test_present_duration();
   test_present_subresource();
   test_present_resolve_route();
   test_adapter_registry_switch();
   test_key_line_flush();
   test_present_stage_dda();

   if (g_failures) {
      fprintf(stderr, "UmdPolicy_test: %d failure(s) in %u checks\n",
              g_failures, g_checks);
      return 1;
   }
   printf("UmdPolicy_test: all passed (%u checks)\n", g_checks);
   return 0;
}
