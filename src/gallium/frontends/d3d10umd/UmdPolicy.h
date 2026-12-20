/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UmdPolicy.h --
 *    放行策略与日志口径的纯逻辑（PC 单测 UmdPolicy_test.cpp，
 *    不依赖 windows.h / D3D / gallium；带系统调用的部分在 X3Smoke.cpp 与
 *    Debug.cpp）。
 * 文档：D3D
 *
 *    一、拒绝名单（OpenAdapter 的进程放行门）
 *    缺省放行所有进程，只有拒绝名单里的
 *    进程被拒（返回 E_FAIL）。条目以 ';' 或换行分隔；条目开头（去掉空白后）的 '#'
 *    把该行余下部分整行当注释；条目只比 basename（容忍带路径写法），不区分大小写：
 *      name.exe    拒绝该进程（`!name.exe` 沿用旧写法，同效）
 *      *           拒绝所有进程，包括 dwm（`!*` 同效）。这一条是恢复用的停用
 *                  开关，作用与允许名单制下的 `!*` 相同。
 *    拒绝名单的来源有两处，环境变量先判：
 *      环境变量 RK_UMD_DENY；DLL 同目录的 rk_umd_deny.txt（dwm 来自 winlogon，
 *      设不了环境变量，靠文件）。
 *    旧允许名单照旧读，但只认其中的拒绝条目（`!进程名`、`!*`），作用分别等同
 *    于拒绝名单里的进程名与 `*`（来源记 legacy-env / legacy-file）；放行条目
 *    （进程名、`*`）不再有作用，X3Smoke 对它记一行说明。目的：开发板旧的恢复
 *    操作（写 `!*`）与测试脚本里的 RK_UMD_ALLOW=... 不因换驱动失效或误拦。
 *    总开关（拒绝一切）的实际来源有两处：环境变量 RK_UMD_OFF=1，和文件
 *    C:\rock5t\rk_umd_off.txt（或 DLL 同目录的 rk_umd_off.txt）存在——恢复时
 *    ssh 上去建 / 删一个文件即可。适配器键的 REG_DWORD RK_UMD_OFF=1 不构成来源：
 *    总开关的判定点是进程放行门，只在 OpenAdapter 期间调用，此刻适配器键查询回
 *    0x88760873（D3DDDIERR_INVALIDHANDLE；开发板实测值设了也读不到），X3Smoke.cpp
 *    的 x3_kill_switch 那一次查询只能读到"没设"，其后才看两处文件。总开关只挡
 *    "新打开适配器"的进程：已经在用我们适配器的进程（dwm 等）要重启才生效。
 *    判定次序：总开关 → 拒绝名单里有 `*` → 拒绝名单里有该进程名 → 都没命中
 *    （放行）。拒绝来源的先后（日志写先命中的那处）：env → file → legacy-env
 *    → legacy-file。
 *    名单之外没有别的放行条件：没有内置的默认名单，也不认调用方设的标记；
 *    vulkan_panfrost.dll 的 WSI 建 D3D11 设备时与其它进程按同一判定放行。
 *
 *    二、日志口径
 *    缺省只写错误与限频的关键行；详细（每个 DDI 入口一行等）由开关打开，
 *    开关文件 C:\rock5t\tmp\rk_umd_verbose.txt（存在即开，进程内每 5 s 复核一次，
 *    不用重启 dwm）或环境变量 RK_UMD_VERBOSE=1。每个日志文件有大小上限：
 *    缺省 1 MiB，详细 64 MiB；到顶后写一行说明、其后的行丢弃（崩溃现场不受限）。
 *    采样口径：前 3 条全打，之后详细每 60 条一条（旧口径）、缺省每 1024 条一条。
 *    关键行（DebugPrintf）的落盘（FlushFileBuffers；蓝屏时系统缓存里还没写回的
 *    行会丢）缺省每 LOG_KEY_FLUSH_INTERVAL_MS 最多一次：距上次落盘满这个间隔的
 *    关键行写完即落盘，不满的只写不刷（KeyLineFlushDue）。逐行落盘的开关是环境
 *    变量 RK_UMD_LOG_FLUSH=each 或开关文件 C:\rock5t\tmp\rk_umd_log_flush_each.txt，
 *    与详细开关同一次复核（每 5 s）。详细行不刷（口径与上限不变）。
 *
 *    三、呈现路线（含 GPU 交帧）
 *    Blt 类呈现（hDst ≠ 0 的 GPU 拷贝帧、hDst = 0 的 Blt 帧）缺省不调
 *    pfnPresentCb：运行时把它变成 D3DKMTPresent(RedirectedBlt)，dxgkrnl 要在应用的
 *    上下文上取 DMA 缓冲，要求 GPU 内核驱动做 blt，而 GPU 内核驱动不做 blt。
 *    hDst = 0 的 Blt 帧退返回 GDI 读回。Flip 帧（dwm 的路）不受影响。
 *    BitBlt 模型后备缓冲（不共享、带 BIND_PRESENT）、有窗口、后备缓冲
 *    尺寸等于客户区、格式是 B8G8R8A8 / R8G8B8A8 两族、拷贝程序已建好并登记、
 *    关闭开关没设时，改走 GPU 交帧（PRESENT_ROUTE_GPU_COPY_CB，path 串
 *    gpu_copy_present_cb）：仍交 pfnPresentCb，内核按上下文里的登记在应用自己的
 *    队列上执行拷贝流。其余帧照旧。私有数据到不了 DxgkDdiPresent（开发板实测
 *    priv 0），交帧改由上下文里的登记完成。关闭开关见第十二节。
 *
 *    四、特性级别上报
 *    缺省报 D3D10.0 + D3D10.1 两套 DDI。D3D11 运行时按这两套 DDI 与 GetCaps 的
 *    3DPIPELINESUPPORT 定级：第二段起缺省最高档 = min(11_1, 关闭开关的上限,
 *    预核结论)，不再是固定的 10_1。回退开关（次序见第十八节：
 *    环境变量 RK_UMD_FL100=1 → 适配器键的 REG_DWORD RK_UMD_FL100=1 → 旧固定
 *    路径 C:\rock5t\rk_umd_fl100.txt → DLL 同目录的 rk_umd_fl100.txt，任一命中 =
 *    只报 10.0（FL 10_0、不报 MSAA））。
 *    每次 OpenAdapter 读一次、记在适配器上；打开期间适配器键读不到，
 *    GetSupportedVersions 在运行时收下适配器后再读一次并重记（GetSupportedVersions
 *    与 CreateDevice 同口径），所以改注册表或放删文件后 restart-device / 重开 dwm
 *    就生效，不必重装、不必重启。
 *
 *    五、flip 模型与合成交换链的交帧
 *    hwnd 的 flip 模型（FLIP_SEQUENTIAL / FLIP_DISCARD）和 CreateSwapChainForComposition
 *    的交换链，到 _Present 时与 BitBlt 模型一样是 Flags.Blt、hDst = 0（开发板实测），分不开；
 *    分得开的是后备缓冲：运行时给它们带 MISC_SHARED | MISC_DISPLAYABLE_SURFACE（0x20002），
 *    BitBlt 模型是 MISC_DISCARD_ON_PRESENT（0x8），dwm / DComp 表面的共享面只有 SHARED（0x2）。
 *    这类缓冲（IsFlipModelBuffer）的帧交 pfnPresentCb（PRESENT_ROUTE_COMPOSE_CB），由运行时
 *    交给 DWM 合成；交不出去时有窗口退 GDI 读回，没窗口回错。没有窗口、又不是共享面的 Blt
 *    帧交不出去，返回 DXGI_DDI_ERR_UNSUPPORTED（改前是静默跳过）；共享面（dwm / DComp 表面）
 *    没窗口照旧返回 S_OK（内容由 DWM 经共享句柄读，改前即如此）。pDXGIContext 不透明
 *    （DXGI 1.4 / 1.5 表）时共享面的帧不走这一条：交 pfnPresentCb（PRESENT_ROUTE_SHARED_CB，
 *    见 ClassifyPresentContext 的注释）。回退开关：环境变量
 *    RK_UMD_NOCOMP=1、适配器键的 REG_DWORD RK_UMD_NOCOMP=1、
 *    C:\rock5t\rk_umd_nocomp.txt 或 DLL 同目录 rk_umd_nocomp.txt，任一在 =
 *    改前的路线（全部 Blt 帧走 GDI 读回、没窗口跳过并返回 S_OK）。每进程第一次需要时读一次，
 *    重开应用就生效。dwm 的 Flip 帧（Flags.Flip）不受影响、不读开关。
 *
 *    六、共享与主表面分配的分类
 *    走自建共享分配的资源（CreateSharedResource）的 D3DDDI_ALLOCATIONINFO2.Flags.
 *    Primary、VidPnSourceId、分配私有标志与主表面描述的 NO_SCANOUT 回写由纯函数
 *    SharedAllocPlanFor 一次给出（PC 单测第 16 节）：带非间接主表面描述即置
 *    Primary（rosumd 的规则）；源号照抄描述，0xFFFFFFFF 改填 0；私有标志按
 *    "是否共享 × 是否显示候选 × 格式能否扫描"取 F_SCANOUT、F_DISPLAYABLE |
 *    F_NO_CPU_VISIBLE 或 0。视频格式资源（NV12、P010、YUY2、AYUV）走同一条规则，
 *    格式能否扫描改按视频格式的表（VideoAllocPlanFor、VideoFormatScanoutOk）。
 *    规则与依据写在该函数前的注释。没有开关。
 *
 *    七、资源拷贝
 *    ResourceCopy / ResourceCopyRegion（CopyResource 与 CopySubresourceRegion）
 *    按 gallium 的分工只调驱动的 pipe->resource_copy_region，前端不选路：功能
 *    规范 5.6.2 要求原样拷贝、不做格式转换，同一 TYPELESS 族内的格式互拷由驱动
 *    按同字节数的视图处理；CPU 映射不了的资源、AFBC 与平铺资源也由驱动经暂存
 *    资源或 GPU 拷贝处理。拷贝排在上下文时间线上，不做 CPU 屏障。两边都是视频
 *    格式纹理时按平面拆开走 VideoResource.cpp。DXGI 的 Blt 允许格式转换与拉伸，
 *    另走 DxgiFns.cpp 的子资源拷贝。
 *
 *    八、D3D11.1 接口上报（缺省开）
 *    开关 RK_UMD_D3D11 打开时，GetSupportedVersions 在 10.0/10.1 六项之后追加
 *    D3D11.1 一项（11.0 的两个接口不报，只实现 11.1 的设备函数表；接口表是本
 *    文件的纯函数 SupportedDDIVersions，
 *    值写死、Adapter.cpp 用 static_assert 对齐 WDK 头；D11-OPT 起再往后的
 *    1.3～2.6 由 RK_UMD_DDI 决定，见第二十一节）；GetCaps 按
 *    D3D11CapsAnswer 答 11.1 新增的能力类型。功能等级按第二十八节：最高档 =
 *    min(11_1, 两个关闭开关的上限, 预核结论)，回退开关最优先；130 类
 *    按最终最高档报，129 类在最终最高档到 11_0 或 11_1 时报计算位。
 *    开关开着时 dwm、Edge 与两轮回归都在开发板通过，因此缺省开，只留
 *    关闭开关（EvaluateD3D11Switch）：环境变量 RK_UMD_D3D11 恰好为 "0"、
 *    适配器键的 REG_DWORD RK_UMD_D3D11=1、C:\rock5t\rk_umd_d3d11_off.txt、
 *    DLL 同目录的 rk_umd_d3d11_off.txt，任一处关即关，次序环境变量 → 适配器键
 *    → 旧固定路径 → DLL 同目录。适配器键在 OpenAdapter 期间读不到（0x88760873，
 *    见第十八节）；GetSupportedVersions 在打开返回后重判适配器结论，那时读得到
 *    （GetCaps 用这份结论）。旧的打开写法（RK_UMD_D3D11=1、
 *    rk_umd_d3d11.txt）等同缺省，不报错，日志注明它已不需要。回退开关
 *    最优先：它开着或运行时拒过 10.1 设备（进程内退路）时判为关——回退就是整段
 *    回到 10.0 的老行为，版本表不追加、11.1 能力也不答。读取函数（X3Smoke.cpp）
 *    开与关都写一行日志，写明缺省开或是哪一处关的。
 *
 *    九、11.x 常量缓冲的窗口
 *    11.1 签名的 *SetConstantBuffers 多了 pFirstConstant / pNumConstants 两个
 *    数组（单位是着色器常数，一个 16 字节）。窗口（字节偏移与长度）是本文件
 *    的纯函数 CbWindowFor（PC 单测第 19 节），Shader.cpp 接到 pipe_constant_buffer
 *    的 buffer_offset / buffer_size。D3D11 运行时在 API 层把 first / num 非 16
 *    常数（256 字节）倍数的调用整个丢掉（graphics-probes README 的实测），
 *    DDI 侧只会收到 16 的倍数——纯函数对任何值都算得出结果，不依赖这条规则。
 *    偏移越界（first*16 超过缓冲）按运行时的约定不该出现，出现时给空窗口，
 *    调用点按"拒绝要写原因"记日志。
 *
 *    十、DXGI 基础函数表的版本
 *    CreateDevice 时运行时按所选 D3D 接口给一张 DXGI 基础函数表（DXGI_DDI_
 *    BASE_ARGS 的 union 共用一块内存，1.0 的 7 项、1.1 的 8 项、1.2 的 15 项、
 *    1.3 的 18 项、1.4 的 21 项、1.5 的 22 项）。填到哪一版是 WDK 的
 *    IS_DXGI1_x_BASE_FUNCTIONS 宏定的，抽成纯函数 DxgiTableFor（PC 单测第 20
 *    节）；DxgiFns.cpp 用 static_assert 拿真实 WDK 宏在代表性 Interface/Version
 *    上同判。判错表版本 = 运行时按没填的槽调用 → dwm 起不来（工作流高风险项），
 *    所以逐点核。1.2 表的让出与收回（资源级）由 _OfferResources / _ReclaimResources
 *    调 panfrost 的资源级入口；panfrost 没编入的构建与软件屏按没接应答（返回 S_OK、
 *    收回的 pDiscarded 逐个 FALSE），回执抽成纯函数 DxgiOfferReclaimReplyFor /
 *    DxgiReclaimDiscardedFor（单测同节）。1.5 表把让出换成带 Flags 的 …1 版本、收回换成
 *    逐项结果的 …1 版本；两张表的五个新入口逐项见 DxgiFns.cpp 的实现注释。
 *    1.4 / 1.5 的门槛按 WDK 宏的原文：1.4 起于 WDDM 2.0 接口（0x000b0020），
 *    1.5 起于 WDDM 2.1 接口（0x000b0022，宏用的是 minor 34 的接口值）。
 *
 *    十一、11.1 光栅状态的强制采样数
 *    D3D11_1_DDI_RASTERIZER_DESC 比 10.x 多一个 ForcedSampleCount，收与拒按
 *    功能规范 3.5.6.1 节：合法值是 0、1、4、8、16，0 = 不强制，即 10.x 的行为
 *    [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm:1197-1199]。
 *    大于 0 时按该采样数的标准图样光栅化，与渲染目标的采样数无关；1 可以配
 *    任意采样数的渲染目标，大于 1 时渲染目标只能单采样（同上 :1214-1236）。
 *    判定是纯函数 ForcedSampleCountVerdictFor（取值与是否软件屏两个参数，PC
 *    单测第 21 节）。软件屏没有 panfrost 的私有入口，大于 1 的取值在那里拒绝；
 *    1 在软件屏上收下：软件屏不收多重采样资源，单采样目标与无附件帧缓冲上 1 与
 *    0 结果相同。收下的取值记在光栅状态上，panfrost 屏上原样交私有入口
 *    panfrost_rasterizer_set_force_samples（Rasterizer.cpp）。绑哪一份光栅变体由
 *    RasterizerUsesMultisampleVariant 决定：强制采样数大于 1 或帧缓冲多重采样时
 *    用 multisample = 1 的变体，应用的 SampleMask 才进绘制描述符。
 *    只绑可读写资源时无附件帧缓冲的采样数取强制采样数（0 按 1），宽高与层数见
 *    NoAttachmentFramebufferExtentFor（采样数见同上 :1262-1273）。
 *    不为 0 又绑了深度模板视图或开了深度测试是规格未定义的组合，判定是同一节
 *    的 ForceSampleCountDepthConflictFor。软件屏上的多重采样目标与无附件绘制由
 *    SoftwareRasterRejectFor 给出结论，只用于写日志：SetRenderTargets 是不允许
 *    报错的绑定入口。
 *    1 必须收：D3D11 选项里的
 *    MultisampleRTVWithForcedSampleCountOne 由运行时按 11.1 接口自己置真（DDI
 *    的选项结构只有两项，见 D3D11CapsAnswer），运行时不在 10_1 设备上挡 1，
 *    dwm 建的光栅状态就带 1，拒了 dwm 崩溃重启。
 *
 *    十二、blit 模型交换链的 GPU 交帧
 *    选路是纯函数 DecidePresentRoute（PC 单测第 22 节），全部条件只在那里判，
 *    要调系统的输入经 PresentRouteProbe 按判定次序查询：有窗口；源是 BitBlt
 *    模型后备缓冲（不共享、带 BIND_PRESENT）；后备缓冲尺寸等于窗口客户区；格式
 *    在接的族里（PresentBltGpuFormatOk：B8G8R8A8 / R8G8B8A8 两族与
 *    R10G10B10A2）；源不是 AFBC；关闭开关没设；拷贝程序已建好并登记给交帧用的
 *    上下文（PresentKit.h 的 d3d10umd_present_kit 回非空）。七项全满足才选
 *    PRESENT_ROUTE_GPU_COPY_CB，否则照旧 GDI 读回 / COMPOSE_CB / FLIP_CB。
 *    关闭开关（B′ 做法第 5 条）：环境变量 RK_UMD_BLTGPU 恰好为 "0"、适配器键的
 *    REG_DWORD RK_UMD_BLTGPU=1、旧固定路径 C:\rock5t\rk_umd_bltgpu_off.txt、DLL
 *    同目录的 rk_umd_bltgpu_off.txt，任一处在即关；缺省开。每进程第一次遇到可能
 *    走 GPU 交帧的帧时读一次（此时已过 OpenAdapter，适配器键读得到）；关着就不
 *    建也不登记拷贝程序，整进程走 GDI 读回。Flip 帧与不是 BitBlt 模型后备缓冲
 *    的帧不读它。
 *    日志：Present 行的 path= 写路线；没选 GPU 的帧每种原因第一次写全（窗口、
 *    客户区与后备缓冲尺寸、格式与修饰符、开关、拷贝程序状态），之后只计数；
 *    设备销毁打一行总数（DxgiFns.cpp 的 d3d10umd_present_gpu_report_totals）。
 *    交帧回调的结果原样作为 _Present 的返回值；回调回错时 GPU 交帧与合成路线
 *    退 GDI 读回（读回交出了这一帧），设备移除的错不退、直接回给运行时。
 *    多重采样的后备缓冲走另一条路（PRESENT_ROUTE_RESOLVE_CB，PC 单测第 53
 *    节）：内核的 Blt 类呈现由登记过的拷贝程序按线性内存读源，宽高、行距与格式
 *    取自分配的表面记录；多采样分配的样本交错，交出去只会得到错的画面。这类
 *    资源也拿不到 KMT 分配句柄——共享与呈现路线只收单采样（SharedAllocShapeOk），
 *    它照旧建成设备分配，于是交帧回调交不出去。因此驱动先把源解析进自己的一份
 *    线性中转分配，再交那份分配的句柄：解析是 GPU blit，中转分配是设备分配、
 *    带 RKG_SURF_PRIV 表面描述，与 D3D12 用户态驱动的 Blt 呈现中转资源同一做法。
 *    格式、关闭开关与拷贝程序三项照判，源是不是 AFBC 不必判——交给内核的是
 *    中转分配。没有窗口时这条路是这一帧唯一能出画面的路。
 *    同一条中转路线另收两种单采样的源（PresentStageCause）：一是 AFBC 的源——
 *    内核按线性写像素，AFBC 表面返回 RKG_DISP_PBLT_E_TILED；二是格式不在拷贝程序
 *    接的三族、但能由 GPU blit 换进其中一族的源（PresentStageFormatFor：
 *    R16G16B16A16_FLOAT 换成 R10G10B10A2_UNORM，按数值换算、截到 0～1，不做色彩
 *    空间换算）。这两种源以前落 GDI 读回，窗口不明时 GDI 也没有落点，第十五节的
 *    DecideGdiMiss 返回 DXGI_DDI_ERR_UNSUPPORTED。dwm 的桌面复制交换链（CDDASwapChain，
 *    MiscFlags 0、BindFlags 0xa8，Blt 帧、没有目的、1.6.1 表的不透明上下文）正是
 *    这一类：内核报告每个口的第一层叠加窗口都是 Cluster 窗口（AFBC_OVL_SCANOUT）
 *    时它按 AFBC 建，系统开着 HDR 时它是 FP16。dwm 收到这个错就拆掉并重建 D3D
 *    设备，两个源各黑一轮，桌面复制随之 ACCESS_LOST（开发板实测）。
 *
 *    十三、直接翻转的用户态询问
 *    dwm 经 11.1 表的 pfnCheckDirectFlipSupport 拿两份资源问"能否不拷贝直接
 *    翻转"：hResource1 是应用的交换链资源，hResource2 是 dwm 的交换链资源
 *    [网页: https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/
 *    d3d10umddi/nc-d3d10umddi-pfnd3d11_1ddi_checkdirectflipsupport]。判定是
 *    纯函数 CheckDirectFlipSupportFor（PC 单测第 24 节），调用点只取字段、
 *    按结果设 *pSupported 并写日志。条件按 rosumd 比两份资源的尺寸、格式、
 *    修饰符与行距（两种修饰符都取 resource_get_param 的 STRIDE），另加两份都有
 *    KMT 分配、单级单层单采样 2D、格式在这种布局下能扫描（与第六节的分配分类
 *    同一条判定）、不要求立即翻页。返回 FALSE 时日志写第一个不符的项与两份资源
 *    的取值。
 *    格式能力（CheckFormatSupport）对必须支持的可显示格式里本驱动能建的四种
 *    RGB 与 NV12、YUY2 报 DISPLAYABLE 位（DisplayableFormatOk）——运行库在调 CreateResource
 *    之前按它判这个格式能不能带 SHARED_DISPLAYABLE，不报时请求在校验层按
 *    E_OUTOFMEMORY 拒。
 *
 *    十四、DXGI Blt、拷贝式轮换与 hDst 呈现的子资源拷贝
 *    DXGI 的 Blt / Blt1、拷贝式轮换（RotateByCopy）与 hDst 呈现的拷贝共用
 *    DxgiFns.cpp 的 CopySubresourceForPresent，拷法由纯函数
 *    SubresourceCopyRouteFor 给出（PC 单测第 26 节）：同格式、同采样数、不拉伸用
 *    resource_copy_region；格式不同或拉伸用 pipe->blit（DXGI Blt 允许格式转换
 *    与拉伸）；源多采样、目的单采样用 pipe->blit 解析。CPU 映射不了的分配、AFBC
 *    与平铺资源由驱动的 resource_copy_region 处理，前端不另选路。源矩形取自
 *    DXGI_DDI_ARG_BLT1（Blt 与另两处取整个源子资源）。CopyResource 与
 *    CopySubresourceRegion 不走这里。
 *
 *    十五、共享资源的形状判定
 *    CreateResource 的分流条件里"什么形状的资源走自建共享分配"抽成纯函数
 *    SharedAllocShapeOk（PC 单测第 27 节）：二维（PIPE_TEXTURE_2D 与
 *    PIPE_TEXTURE_2D_ARRAY）、单采样、mip 1..15、层数 1..2048——D3D11.1 扩展
 *    资源共享（ExtendedResourceSharing）允许多 mip、多层的二维纹理，panfrost
 *    的线性隐式布局对它们算得出两进程一致的布局（pan_layout.c / pan_mod.c 的
 *    隐式路线是纯函数）。多重采样与别的维度不收，照旧退回设备分配；带共享
 *    标志但驱动做不到的组合（深度模板、RESOURCE_CLAMP、可映射用法、
 *    TEXTURECUBE）按 DDI 回错。
 *
 *    十六、共享请求的不可共享组合判定
 *    带共享标志（MISC_SHARED，或保留位 SHARED_KEYEDMUTEX——CreateResource11
 *    把它折叠成 SHARED 前先经过这里的判定）、但属于"即使 ExtendedResourceSharing
 *    = 1 也不能共享"或范围外的组合，CreateResource 经 pfnSetErrorCb 交
 *    E_OUTOFMEMORY 并写一行原因（Microsoft Learn "Direct3D 11.1
 *    Features" 的 "Extended support for shared Texture2D resources"；范围外一组是
 *    任务单"起点"第 5 条）。回码由 SharedRejectDdiError 给出：CreateResource 的
 *    DDI 只允许 E_OUTOFMEMORY、D3DDDIERR_DEVICEREMOVED，另允许
 *    DXGI_DDI_ERR_UNSUPPORTED 但只在 BltDXGI 的 Remarks 所述的情形
 *    [参考: ext-src/windows-driver-docs-ddi/wdk-ddi-src/content/d3d10umddi/
 *    nc-d3d10umddi-pfnd3d11ddi_createresource.md:81]，运行时把其余错误（包括
 *    E_INVALIDARG）当作致命错误、故意让设备丢失 [参考: ext-src/windows-driver-docs/
 *    windows-driver-docs-pr/display/handling-errors.md:15-17]。开发板实测：共享
 *    深度纹理的拒绝交 DXGI_DDI_ERR_UNSUPPORTED 时，运行时返回 0x887a0005
 *    （DXGI_ERROR_DEVICE_REMOVED）并移除设备，这一情形不在运行时把它当作非致命的
 *    范围里。因此一律交 E_OUTOFMEMORY：它是 CreateResource 无条件允许的拒绝码，
 *    应用收到的是建资源失败而不是设备移除。判定抽成
 *    SharedRejectFor（PC 单测第 28 节），CreateResource 与 CreateResource11 两个
 *    入口都过这一道：11.1 表的 TEXTURECUBE / RESOURCE_CLAMP 位若不先拦，会被
 *    CreateResource11 的杂项位检查先按 E_OUTOFMEMORY 拒，共享请求要先写清不可共享
 *    的原因行；10.0 / 10.1 表直接调 CreateResource，不经过
 *    CreateResource11。
 *    拒的组合：BIND_DEPTH_STENCIL、多重采样（SampleDesc.Count > 1）、
 *    MISC_RESOURCE_CLAMP、可映射用法（IMMUTABLE / DYNAMIC / STAGING）、
  *    MISC_TEXTURECUBE（或维度是 TEXTURECUBE）、六种 YUV（NV12、P010、YUY2、
  *    AYUV 四种视频格式与 BIND_DECODER 不拒）、
  *    受保护内容一组（RESTRICTED_CONTENT、RESTRICT_SHARED_RESOURCE_DRIVER、
 *    HW_PROTECTED、CONTAINS_HW_PROTECTED）。扩展格式（非 YUV 的 35 种）与
 *    BIND_UNORDERED_ACCESS / MISC_GENERATE_MIPS / 无绑定不拦——形状过得了
 *    SharedAllocShapeOk 就走自建共享分配（放宽的判据本来就不看绑定与格式）。
 *    不带共享标志的资源判定直接返回 NONE，行为与改前一致。
 *
 *    十七、半虚拟化适配器的识别（按应答头认本 GPU，只取渲染侧）
 *    打开适配器时枚举所有适配器，逐个认是不是本驱动，再读选中那个适配器的
 *    Paravirtualized 位。认法照 GPU 内核驱动 Windows 后端的 pan_wddm_kmod_adapter_verdict
 *    （pan_wddm_kmod.c）：先查
 *    KMTQAITYPE_ADAPTERTYPE [SDK: shared/d3dkmthk.h]，查询成功且
 *    IndirectDisplayDevice 置位的适配器一律排除；其余适配器查
 *    KMTQAITYPE_UMDRIVERPRIVATE，应答头 Magic 等于 'QKGR'
 *    （RKG_QAI_PRIV_MAGIC，driver/rk3588gpu_wddm.h §7）的是本驱动。本驱动回
 *    'QKGR' 但 RenderSupported=0 且类型值非 0 的是显示侧，跳过；有多条本驱动时
 *    取第一条渲染侧的。来宾里系统把同一块 GPU 报成两条适配器：0x10a 是显示侧
 *    （RenderSupported=0、DisplaySupported=1），0x181 是渲染侧（带
 *    Paravirtualized 位，bit 7）（开发板实测）。选渲染侧那条才读得到
 *    D3DKMT_ADAPTERTYPE 的 Paravirtualized 位 [SDK: shared/d3dkmthk.h]。
 *    "枚举到的第一个带显示源的适配器"不再使用：来宾里带显示源的是显示侧
 *    0x10a，会认错 （开发板实测）。
 *    判定 ClassifyPvAdapterEntry 与选法 SelectPvAdapter 是本文件的纯函数（PC
 *    单测第 29 节）；Adapter.cpp 只取数、写日志、关句柄。渲染侧一个都没有时按
 *    宿主处理并在日志里写原因。来宾里没有要跳过的路径——放行表里用户态
 *    驱动实际要发的六个 Escape（0xC00、0xC04、0xC0A、0xC0B、0xC0C、0xC41）全被
 *    放行，其余码用户态驱动不发（虚拟机进程的 Escape 取舍见
 *    rk3588gpu-win/docs/virtualization/kmd-pv/escape-policy）。
 *
 *    十八、开关的适配器键来源：宿主驱动的注册表
 *    开关链在环境变量之后多读一处：经 pfnQueryAdapterInfoCb2 的注册表查询读
 *    适配器键（D3DDDI_QUERYREGISTRY_ADAPTERKEY）里的 REG_DWORD（值名与同名环境
 *    变量一致：RK_UMD_FL100、RK_UMD_D3D11、RK_UMD_FL11、RK_UMD_FL111、
 *    RK_UMD_DDI111、RK_UMD_NOCOMP、RK_UMD_BLTGPU），恰为 1 即命中
 *    [SDK: um/d3dumddi.h、shared/d3dukmdt.h]。回退开关的次序是环境变量 →
 *    适配器键 → 旧固定路径文件 → DLL 同目录文件，前面的赢（其余开关同一次序）；
 *    适配器键是设置的位置，旧文件排在后面只作恢复路径。宿主与来宾走同一条路：
 *    来宾里这一项由宿主一侧的驱动实例回答 （未上板验证）[推断]，所以来宾里不用放
 *    开关文件。只读 REG_DWORD，取值 1 = 打开，其它值或缺省 = 按没设处理。
 *    OpenAdapter 里的第一次查询常常返回 0x88760873（D3DDDIERR_INVALIDHANDLE
 *    [SDK: um/d3dumddi.h]）：这时句柄还不能用于适配器键查询，开关链在打开期间
 *    读到的是"没设"，回去看旧文件。本驱动在 GetSupportedVersions 里再读一次
 *    （运行时已经收下适配器），这次读到值就按它重判并重记适配器的结论；仍是
 *    0x88760873 时按"适配器键没有这个值"写 not set。开发板依据：同一个进程、
 *    同一个查询，值存在时回成功，值不存在时只返回 0x88760873
 *    （开发板实测）。
 *    解析 ParseAdapterRegistrySwitch 是本文件的纯函数（PC 单测第 30 节），输入
 *    带一个 after_open 位区分两次查询；没给回调、其它调用失败、值不存在、
 *    长度不是 4 字节都按没设处理，各写一行原因。
 *    唯一的例外是总开关 RK_UMD_OFF：它只在 OpenAdapter 的放行门上判，那里适配器键
 *    读不到（0x88760873），所以适配器键不构成总开关的来源，实际仍以环境变量与两处
 *    文件为准。
 *
 *    十九、共享纹理的打开方目标还原
 *    打开方（OpenResource）照资源级私有数据 RKG_SURF_PRIV 还原模板时，目标要照
 *    层数还原：层数 > 1 的二维纹理在 gallium 里是 PIPE_TEXTURE_2D_ARRAY，与创建方
 *    （CreateResource 的 translate_texture_target：D3D10DDIRESOURCE_TEXTURE2D 且
 *    ArraySize > 1 → PIPE_TEXTURE_2D_ARRAY）同口径。改前打开方把目标写死成
 *    PIPE_TEXTURE_2D，两边类型不一致，ResourceCopy 的
 *    assert(dst_resource->target == src_resource->target) 触发
 *    （开发板实测）。
 *    还原抽成纯函数 SharedOpenShapeOf（PC 单测第 31 节）：目标、层数、mip 级数
 *    三样一起给。单 mip、单层还原出的三个值与改前逐位相同，布局仍走显式路线；
 *    多层走隐式模板布局路线，panfrost 对 PIPE_TEXTURE_2D 与 PIPE_TEXTURE_2D_ARRAY
 *    取同一维度（MALI_TEXTURE_DIMENSION_2D，pan_resource.c 的
 *    panfrost_translate_texture_dimension），算出的总大小不变。
 *
 *    二十、功能等级测试开关 RK_UMD_FL11（D11 工作流，文件头第四节续）
 *    进程环境变量 RK_UMD_FL11 恰为 "1"（EnvFlagIsOne），且回退开关没开、
 *    D3D11.1 接口开关开着时，GetCaps 的 D3D11DDICAPS_3DPIPELINESUPPORT 报到
 *    11_1：10_0 | 10_1 | 11_0 | 11_1 = 0xF（D3D11DDI_3DPIPELINELEVEL_11_0 = 2、
 *    D3D11_1DDI_3DPIPELINELEVEL_11_1 = 3 [SDK: um/d3d10umddi.h]，
 *    编码 1 << level），运行时据此给 FL 11_1。判定是本文件的纯函数
 *    Fl11SwitchIsOn（PC 单测第 32 节）；取输入与日志在 X3Smoke.cpp
 *    （d3d10umd_fl11_enabled）。只认进程环境变量、不认文件：dwm 的环境变量
 *    改不了，正好不受影响——开关只给探针这类进程用。测试开关只免预核（照
 *    最终最高档上报，见第二十八节）；开关不设时按缺省改档报告，最高档 =
 *    min(11_1, 关闭开关的上限, 预核结论)。
 *    建设备侧：CreateDevice 用纯函数 Extract3DPipelineLevel 从 Flags 取出运行时
 *    选中的 3D 管线等级存进 Device::pipeline_level（对齐 WDK 的
 *    D3D11DDI_EXTRACT_3DPIPELINELEVEL_FROM_FLAGS，Device.cpp 用 static_assert
 *    逐点核），每次写等级行与来源，接口行的 FL 也按它写；等级名
 *    Fl3DPipelineLevelName 覆盖 10_0～12_1，11_1 在其中。取值不是恰为 "1"
 *    （0、true、" 1"、11 等）一律按缺省关。D3D11DDICAPS_SHADER（129）的计算位
 *    CAPS_SHADER_COMPUTE_4X 按最终最高档报：到 11_0 或 11_1 时报（FL 11_x 的
 *    设备必须有计算，运行时拿 129 类的这一位核，全 0 就不认 11_x 设备（PC
 *    实测 + virtio-win-mesa 参照同位）；最终最高档仍在 10_x 时全 0，不向 10_1
 *    档暴露计算。Mali 没有 FP64，双精度照旧不报。最终最高档到 11_0 或 11_1 时
 *    还报模板参考值位 CAPS_SHADER_SPECIFIED_STENCIL_REF（0x10）：11_x 设备的像素
 *    着色器可以写 SV_StencilRef（翻译落成 TGSI 的 STENCIL 语义输出），运行时
 *    的 PSSpecifiedStencilRefSupported 在等级 11_1、接口 2.0 起读这一位。
 *    同一档还报附加格式的有类型读位 CAPS_SHADER_TYPED_UAV_LOAD_ADDITIONAL_FORMATS
 *    （0x20）：15 个成组格式与可选格式的有类型读可用（D11-OPT-TUAV），运行时
 *    的 TypedUAVLoadAdditionalFormats 在等级 11_0、接口 2.0 起读这一位。
 *
 *    二十一、接口档开关 RK_UMD_DDI（D11-OPT）
 *    进程环境变量 RK_UMD_DDI 只认六个字面量：111、13、20、21、22、26。它决定
 *    GetSupportedVersions 报到哪一档（SupportedDDIVersions 的 limit 参数），
 *    判定次序接在 D3D11.1 接口开关之后：回退开关开着只报 10.0，D3D11.1 接口
 *    开关关着只报 10.x，两者都满足时才在 11.1 之后按上限追加 1.3～2.6 各项。
 *    缺省是 26：报 12 项，dwm 与全部 D3D10/11 程序都走 2.6 接口。
 *    回到 111 的四处来源按 D3D11.1 接口关闭开关的读法与优先次序：环境变量
 *    RK_UMD_DDI=111、适配器键的 REG_DWORD RK_UMD_DDI111=1、旧固定路径
 *    C:\rock5t\rk_umd_ddi111.txt、DLL 同目录的 rk_umd_ddi111.txt；前面的赢，
 *    任一处命中即回到 111（报 7 项，只到 11.1）。
 *    其它取值（0、空串、" 26"、260 等）按不设处理（继续看关闭文件，都没有时
 *    取缺省 26），并限频写一行原因。解析与判定是本文件的纯函数
 *    DdiLimitFromEnv、EvaluateDdiLimit（PC 单测第 33 节），取环境变量、适配器键、
 *    两处文件与日志在 X3Smoke.cpp（d3d10umd_ddi_limit）。版本值仍写死，
 *    Adapter.cpp 用 static_assert 对齐新增的 1.3～2.6 五项。上限只抬高上报的
 *    最高项，低档各项照旧全部列出（运行时自己挑最高）。
 *
 *    二十二、WDDM 1.3 设备函数表（D11-OPT）
 *    1.3 一档的设备函数表（`D3DWDDM1_3DDI_DEVICEFUNCS`）在 11.1 表（本构建编入
 *    155 项；任务单与模块文档的 157 把 `#ifdef D3D10PSGP` 的两个光栅化专用槽也
 *    算上了，本构建没有它们）之后追加 9 项（平铺资源的 7 项与两个标记入口），
 *    前 155 项同名同序同偏移；两个槽换签名：`pfnCheckMultisampleQualityLevels`（多一个 `Flags`）与
 *    `pfnRelocateDeviceFuncs`（参数是 1.3 表的指针）。填表入口是 DeviceFuncsWddm.cpp
 *    的 `FillDeviceFuncsWddm1_3`：先调 `FillDeviceFuncs11_1` 填前部，再覆盖这两个
 *    槽并补 9 个新槽，不把旧函数强转进新槽。前部同序由该文件的
 *    `static_assert(offsetof)` 逐组核对，项数由 `sizeof` 核对；接口值写死在下面
 *    （`DDI_INTERFACE_WDDM1_3`、`DDI_INTERFACE_WDDM2_0`），Device.cpp 用
 *    `static_assert` 对齐 WDK 头。9 个新槽里 7 个平铺入口都已接上（UpdateTileMappings、
 *    CopyTileMappings、CopyTiles、UpdateTiles、TiledResourceBarrier、GetMipPacking、
 *    ResizeTilePool，含各自的拒绝路径）；两个标记入口（SetMarker、SetMarkerMode）
 *    记日志后不做事。能力类型 136
 *    在平铺档上报 Tier 1（见第二十三节），137 回 `NONE`。两者的应答
 *    `DataSize` 是 4 字节，`GetCaps` 放不下时不写，行为见第二十三节。换签名的
 *    `CheckMultisampleQualityLevels`
 *    适配函数在 `Flags` 为 0 时转 10.x 实现，带 `TILED_RESOURCE` 位时按平铺
 *    资源的 1 与 4 个采样回答。建设备只在本适配器的 D3D11.1 开关开着、
 *    `RK_UMD_DDI` 的上限不低于 13 时收 1.3 接口；2.0 及更高的三张表见第二十四节。
 *
 *    二十三、WDDM 1.3 的两类能力应答（D11-OPT）
 *    类型 136（`D3DWDDM1_3DDICAPS_D3D11_OPTIONS1`）的结构只有
 *    `TiledResourcesSupportFlags` 一项（`D3DWDDM1_3DDI_D3D11_OPTIONS_DATA1`），
 *    平铺档回 `D3DWDDM1_3DDI_TILED_RESOURCES_TIER_1_SUPPORTED`（0x1），不报
 *    Tier 2；软件屏（`RK_D3D10_SW=1`）与 FL 11_0 以下返回 0。类型 137
 *    （`D3DWDDM1_3DDICAPS_MARKER`）的应答是 `D3DWDDM1_3DDI_MARKER_TYPE`，本驱动回
 *    `NONE`（0）。类型 136 报 Tier 1 时，运行时在
 *    `D3D11_FEATURE_DATA_D3D11_OPTIONS1` 里把 `TiledResourcesTier` 与
 *    `ClearViewAlsoSupportsDepthOnlyFormats` 填 1，`MinMaxFiltering` 仍为 0
 *    （Tier 2 才报）；应答由纯函数 `D3D11CapsAnswer` 给出（PC 单测第 18、43 节），
 *    `Adapter.cpp` 用 `static_assert` 对齐 WDK 枚举值。格式的
 *    `FORMAT_SUPPORT_TILED` 位由 `TiledFormatSupportBit` 判，见
 *    `rk3588gpu-win/docs/d3d11/optional/tiled-objects/`。
 *
 *    二十四、WDDM 2.1、2.2、2.6 三档的设备函数表与能力应答（D11-OPT）
 *    三张表在前一张之后逐档追加，前部同序：
 *      - 2.1 表（`D3DWDDM2_1DDI_DEVICEFUNCS`）在 2.0 表的 168 项之后加 2 项
 *        （`pfnAcquireResource`、`pfnReleaseResource`），`pfnRelocateDeviceFuncs`
 *        换成 2.1 表的指针；
 *      - 2.2 表（`D3DWDDM2_2DDI_DEVICEFUNCS`）再加 4 项着色器缓存会话入口，重定位
 *        入口换成 2.2 表的指针；
 *      - 2.6 表（`D3DWDDM2_6DDI_DEVICEFUNCS`）再加 2 项扫描输出入口，重定位入口
 *        换成 2.6 表的指针。
 *    填表入口是 DeviceFuncsWddm.cpp 的 `FillDeviceFuncsWddm2_1`、`2_2`、`2_6`，
 *    每个先调前一张的填表入口再补新槽；前部同序与整表项数由该文件的
 *    `static_assert(offsetof/sizeof)` 核对。两项 2.1 入口是 WDDM 2.1 的同步令牌：
 *    运行时把 ID3D11DeviceContext4::Wait 与呈现批处理交成它们，入口先交出此前的工作，
 *    再经 `pfnAcquireResourceCb` / `pfnReleaseResourceCb` 把令牌和本设备的渲染上下文交给
 *    运行时（判定在 `SyncTokenPlan`）；4 项着色器缓存入口见下面第二十七节；2 项扫描
 *    输出入口回不支持（`pfnQueryScanoutCaps` 的 `pFlags` 填 0，
 *    `pfnPrepareScanoutTransformation` 记原因后不做事）。2.2 与 2.6 的核心层回调
 *    结构在 2.0 的前部之后追加着色器缓存与扫描输出查询的回调；本驱动用到
 *    `pfnSetErrorCb` 与着色器缓存的取值、存值、`AddRef`、`Release` 四个回调，
 *    共五项。
 *    能力类型 154～157 与 2.0 的各类型同走 `Wddm20CapsAnswer`：154 是逐布局查询、
 *    155 是着色器缓存、156 是纹理布局、157 是逐 swizzle 模式查询。154、156、157
 *    回全 0（没有设备相关布局、不支持标准 64 KiB 交错）；155 在运行时询问时回
 *    `WDDM22_RUNTIME_SHADER_CACHE`。类型 156 必须回 `S_OK`：运行时
 *    在接口 2.2 起的建设备里询问它，回错误码会把建设备判成失败（`0x887a0020`）。
 *    `GetCaps` 已按 `DataSize` 清零，回答的字数按 `DataSize` 截，`DataSize` 比
 *    结构小时没有越界写的路径。`Adapter.cpp` 用 `static_assert` 对齐这四个
 *    类型值与 2.1/2.2/2.6 的接口值。
 *
 *    二十五、统一内存与带 CPU 访问标志的默认资源（D11-OPT）
 *    类型 145（`D3DWDDM2_0DDICAPS_MEMORY_ARCHITECTURE`）的结构是
 *    `{BOOL UMA; BOOL CacheCoherent;}`，本驱动回 `UMA=TRUE`、
 *    `CacheCoherent=FALSE`：GPU 与 CPU 共用同一份物理内存，但 GPU 的写要经
 *    缓存维护才对 CPU 可见（依据见 `rk3588gpu-win/docs/d3d11/optional/uma-map-default/`）。
 *    应答由 `Wddm20CapsAnswer` 给出（PC 单测第 18 节）。
 *    D3D11.1 的 `MapOnDefaultBuffers` 由运行时按接口档自己置 1，驱动要做的是
 *    收下带 CPU 访问标志的默认缓冲：运行时把 CPU 访问放在
 *    `D3D11DDIARG_CREATERESOURCE::MapFlags`（`D3D10_DDI_CPU_ACCESS`）里，
 *    `Usage` 仍是 `D3D10_DDI_USAGE_DEFAULT`。规则按 D3D11.3 功能规格 5.6.1.3
 *    与微软文档的 "Mappable default buffers"：只能绑 `SHADER_RESOURCE` 与
 *    `UNORDERED_ACCESS`、`MISC` 位只放行 `BUFFER_ALLOW_RAW_VIEWS` 与
 *    `BUFFER_STRUCTURED`、只能是单采样缓冲。判定是纯函数
 *    `MappableDefaultVerdictFor`（PC 单测第 34 节），`Resource.cpp` 的
 *    `CreateResource11` 按它收下或写原因拒绝。
 *    映射仍走 `ResourceMap`，没有新增入口，也没有改它的行为：默认资源上的
 *    CPU 访问要等 GPU 的写落地、并让 CPU 的写排在后面的绘制之前，次序由
 *    gallium 的映射入口负责（panfrost 按 BO 等；`DONOTWAIT` 时不阻塞）。
 *
 *    二十六、默认纹理的布局（D11-OPT）
 *    `D3D11DDIARG_CREATERESOURCE::TextureLayout` 只在接口不低于 2.0 时存在
 *    （结构里的版本宏，`[SDK: um/d3d10umddi.h]`）。低接口下运行时传的
 *    结构没有这个字段，不能读：2.0 起的设备函数表用 `CreateResource11Wddm2_0`
 *    读它（`DeviceFuncsWddm.cpp` 的 `FillDeviceFuncsWddm2_0` 覆盖
 *    `pfnCreateResource`），11.x 与 10.x 的表走 `CreateResource11` /
 *    `CreateResource`，不读。
 *    `ROW_MAJOR`（1）建线性布局：`resource_create_with_modifiers` 指定
 *    `DRM_FORMAT_MOD_LINEAR`，行距由 panfrost 的线性布局给出。
 *    `UNDEFINED`（0）带 CPU 访问标志时照原路径建，映射走 panfrost 现有的暂存
 *    副本；不带 CPU 访问标志时与改前逐行相同。标准 64 KiB 交错（3）与设备相关
 *    布局（0x100 起）不报（类型 156 回全 0），回 `E_OUTOFMEMORY` 并写原因。
 *    带 CPU 访问标志的默认纹理只收不带绑定标志、不带 MISC 位、单采样的请求
 *    （电脑实测：带任一绑定标志时运行时自己回 `0x80070057`）。判定是纯函数
 *    `TextureLayoutVerdictFor`（PC 单测第 35 节）。
 *    `pfnGetResourceLayout` 按 panfrost 的布局回答：线性资源报 `ROW_MAJOR` 与
 *    逐子资源的 `BaseOffset` / `RowPitch` / `DepthPitch`（`resource_get_param`
 *    的 OFFSET / STRIDE），其余报 `UNDEFINED` 与全 0。分配句柄取资源上记的
 *    KMT 句柄（共享路线才有；设备分配的资源为 0）。
 *
 *    二十七、运行时着色器缓存（D11-OPT）
 *    能力类型 155（`D3DWDDM2_2DDICAPS_SHADERCACHE`）的结构是一个 BOOL
 *    `RequestRuntimeShaderCache`。本驱动返回 TRUE，运行时据此打开运行时着色器缓存
 *    并创建缓存会话。运行时的询问判据是接口序号大于 9，或序号为 9 且构建号不小于
 *    2（`RuntimeShaderCacheQueried`）：本驱动报的 2.2 是构建 5（序号 10）、2.6 是
 *    序号 15，两档都询问；2.1 及以下不询问，`GetCaps` 对类型 155 的回答保持 0。
 *    会话入口在 `ShaderCache.cpp`：私有区只存运行时的会话句柄
 *    （`D3DWDDM2_2DDI_HRTCACHESESSION`），当前会话记在设备上
 *    （`Device::shader_cache`）。把会话设为当前会话时调
 *    `pfnShaderCacheAddRefCb` 延长运行时缓存的寿命，换掉或销毁时调
 *    `pfnShaderCacheReleaseCb`；同一个会话重复设置不再加引用，两个回调为空
 *    （2.2 的早期构建号没有这两项）时只改记录。状态切换是纯函数
 *    `ShaderCacheSetCurrent` / `ShaderCacheForgetSession`（PC 单测第 36 节）；
 *    缓存键与序列化在后续小节接上。
 *
 *    二十八、缺省改档与两个关闭开关
 *    缺省不再只报 10_1：最高档 = min(11_1, 两个关闭开关给的上限, 预核结论)。
 *    预核结论由 FlLimitCheck.h 的 PrecheckHighest 给出，回退开关与 D3D11.1
 *    接口关闭在里面最优先。两个关闭开关各有四处来源，读法与读的时机同第八节的
 *    D3D11.1 接口开关：GetCaps 的类型 129、130 每次现读；CreateDevice 按适配
 *    器记一次（本适配器第一个 CreateDevice 记在适配器上）。放或删关闭文件后，
 *    进程重开适配器才生效。
 *    退到 10_1 是环境变量 RK_UMD_FL11 恰好 "0"、适配器键的 REG_DWORD
 *    RK_UMD_FL11=1、C:\rock5t\rk_umd_fl11_off.txt、DLL 同目录的
 *    rk_umd_fl11_off.txt；退到 11_0 是环境变量 RK_UMD_FL111 恰好 "0"、适配器键
 *    的 REG_DWORD RK_UMD_FL111=1、C:\rock5t\rk_umd_fl111_off.txt、DLL 同目录的
 *    rk_umd_fl111_off.txt。
 *    环境变量的其它取值按不设处理（同第八节"恰好 0 才算关"的口径）；同一开关
 *    内 env → 适配器键 → 旧固定路径 → DLL 同目录，前面的赢；两个开关同时在场
 *    时取更低的一档，日志写起作用的那一处。
 *    RK_UMD_FL11 的 "1" 仍是测试开关（Fl11SwitchIsOn）：照报到 11_1，预核与
 *    整套核对只写日志、不拒。测试开关只免预核，关闭开关的上限仍压着它——恢复
 *    时写下的关闭文件不会被探针进程的测试开关绕过。
 *    判定是纯函数 FlLevelCapFor（PC 单测第 37 节），系统侧读值在 X3Smoke.cpp。
 *
 *    二十九、平铺池与平铺资源的建立判定（D11-OPT）
 *    平铺池与平铺资源的参数按规格 5.9.2.3、5.9.2.4 逐项拒绝：维度、用法、
 *    杂项位、绑定位、采样数、初始数据、池大小；块形状、打包 mip 与一个池块的
 *    字节上限在 `TileLayout.h`。判定是纯函数 `TiledResourceVerdictFor` /
 *    `TilePoolVerdictFor`（PC 单测第 42 节），建立入口在 `Resource.cpp`。
 */

#ifndef D3D10UMD_UMD_POLICY_H
#define D3D10UMD_UMD_POLICY_H

/* size_t 与 NULL 也从这里来；格式日志文本用 snprintf。
 * D11-OPT-UMA：布局出参用 uint64_t（pfnGetResourceLayout 的字段是 UINT64）。 */
#include <stdint.h>
#include <stdio.h>
/* AFBC 资源种类的编译期核对（AfbcResourceKind 不能由 bool 隐式换来）用 std::is_convertible。 */
#include <type_traits>

/* 平铺格式的 FORMAT_SUPPORT_TILED 判据用 TileLayout.h 的
 * FormatDesc 与 TileBlockFitsPoolBlock（同一目录的纯逻辑头，不依赖 WDK 与
 * gallium）。 */
#include "TileLayout.h"
/* 可扫描格式里 R10G10B10A2_UNORM 只有按 AFBC 建才可扫描，判定与
 * 修饰符常量在 AfbcPrimary.h（纯头，单测 d3d10umd_afbc_primary）。 */
#include "AfbcPrimary.h"
/* 架构信息、最低精度与标记三类的取值与 D3D9 一侧共用（ArchCaps.h）。 */
#include "ArchCaps.h"
/* 类型 128（D3D11DDICAPS_THREADING）的能力字与开关判定在 ThreadPolicy.h（同样
 * 是纯逻辑头，不依赖 Windows 头、WDK 头与 gallium）。 */
#include "ThreadPolicy.h"

/* 按依赖次序包含 6 个域头（UmdPolicy.h 保留为轻量聚合转发头） */
#include "UmdCaps.h"
#include "UmdDeny.h"
#include "UmdPresent.h"
#include "UmdResPolicy.h"
#include "UmdFormatNames.h"
#include "UmdAdapter.h"

#endif /* D3D10UMD_UMD_POLICY_H */
