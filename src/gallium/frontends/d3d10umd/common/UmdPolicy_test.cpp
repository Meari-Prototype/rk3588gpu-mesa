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
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host，同 SharedSync_test.cpp
 *    与 RotateIdentity_test.cpp，原因见那里的注释）。
 *    本文件保留骨架核心（名单/日志/半虚拟化/开关/落盘与 main），
 *    其余用例拆至 UmdPolicyPresent_test.cpp、UmdPolicyCaps_test.cpp、
 *    UmdPolicyResource_test.cpp，共用声明在 UmdPolicy_test_priv.h。
 * 文档：D3D
 */

#include "UmdPolicy_test_priv.h"

/* 类型 128（D3D11DDICAPS_THREADING）的线程开关：驱动在取能力时用
 * d3d10umd_threading_enabled（Device.cpp）读环境变量与两处关闭文件；单测不做系统
 * 调用，用这里的值代替。缺省开，与驱动的缺省一致（ThreadPolicy.h 第二节）。
 * 第 50 节把它拨到关再拨回。 */
bool g_threading_switch_on = true;

bool
d3d10umd_threading_enabled(const char *where)
{
   (void)where;
   return g_threading_switch_on;
}

int g_failures;
unsigned g_checks;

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

void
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

void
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

void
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

void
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

void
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

void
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

void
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

void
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

void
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

void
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

void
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
