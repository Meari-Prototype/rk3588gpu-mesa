/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 用户态驱动的适配器入口（模块文档 rk3588gpu-win/docs/d3d12/loading/adapter/
 * 与 rk3588gpu-win/docs/d3d12/loading/versions/）。
 *
 * D3D12 运行时按 UserModeDriverName 第 4 项装载 rk3588gpu_umd12.dll 后，取导出
 * OpenAdapter12 打开适配器（入口类型 PFND3D12DDI_OPENADAPTER）。流程（design.md
 * "OpenAdapter12 的流程"）：
 *   1. 参数校验：pOpenData、pAdapterCallbacks、pAdapterFuncs 任一为空返回
 *      E_INVALIDARG，在开关判定之前（不读开关、不访问回调表）；
 *   2. 放行门（开关与放行，模块文档 loading/policy/）：拒绝时返回 E_FAIL，
 *      日志由放行门写；
 *   3. 建适配器对象（堆上一块，hAdapter.pDrvPrivate 指向它），读一次 GPU 内核
 *      驱动的适配器私有信息；核对失败只写日志，仍然打开（运行时只为本项目的
 *      适配器装载本 DLL，私有信息只用于日志）；
 *   4. 读一次能力回答的开关：等级上限缺省 11_0，RK_D3D12_LEVEL 与两处
 *      rk_d3d12_fl11_off.txt 只向下压；RK_D3D12_COMPUTE_ONLY 定只计算回答，
 *      "1" 报真。再按逐项判定的结果定下最终等级（11_0、11_1、12_0 三档逐项
 *      判定，模块文档 rk3588gpu-win/docs/d3d12/loading/feature-level-11-1/），结果存进适配器
 *      对象（能力回答模块）；
 *   5. 填 8 个适配器函数（版本协商在 rk3588gpu-win/docs/d3d12/loading/versions/；能力回答归
 *      rk3588gpu-win/docs/d3d12/loading/caps/；填表入口归 rk3588gpu-win/docs/d3d12/loading/ddi-tables/；设备
 *      创建与销毁归 rk3588gpu-win/docs/d3d12/loading/device/），写一行关键行，注册分配日志的
 *      provider，返回 S_OK。
 * CloseAdapter 写关闭行并放掉运行时的引用；适配器对象按引用计数释放，存活
 * 的设备各持有一个引用（见 struct d3d12_adapter 的说明）；放掉最后一个引用、且
 * 进程里没有存活设备时写计数汇总（行首 summary CloseAdapter:）；释放时注销分配
 * 日志的 provider。
 *
 * 文档：D12-LOAD-ADPT
 */

#include "d3d12_adapter.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_ddi_tables.h"
#include "d3d12_ddi_version.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_shader_comment.h"
#include "d3d12_video_facts.h"

/* 适配器私有信息的应答头与载荷结构（GPU 内核驱动的共享契约头，模块文档
 * rk3588gpu-win/docs/kmd/uapi/adapter-private-info/；头目录由 meson.build 的 -I 给出）。 */
#include "rk3588gpu_uapi.h"
#include "rk3588gpu_wddm.h"

/* 两个前端共用的 AFBC 主表面规则（pan_wddm_display.h）把契约头的两位与载荷长度
 * 写成数值，这里与契约头核对。 */
#include "../win32_umd_common/pan_wddm_display.h"

/* 分配日志（provider Microsoft-Windows-D3DUmdLogging）的注册计数：本进程第一个
 * 适配器打开时注册、最后一个适配器对象释放时注销。纯 C 头，不含 Vulkan 与 kmod
 * 的私有结构；登记表与事件由 kmod 库的 pan_wddm_umdetw.c 实现。凡链接前端库的目标
 * 都经 d3d12/meson.build 的 d3d12_panvk_dev_link 链接 kmod 库，不另设空实现：漏链时
 * 链接期报未定义符号，不会静默丢掉分配日志。 */
#include "../lib/kmod/pan_wddm_umdetw.h"
#include "../lib/kmod/pan_wddm_keylog.h"

_Static_assert(PAN_WDDM_ADAPTER_HW_F_AFBC_KNOWN == RKGPU_ADAPTER_HW_F_AFBC_KNOWN &&
                  PAN_WDDM_ADAPTER_HW_F_AFBC_SCANOUT ==
                     RKGPU_ADAPTER_HW_F_AFBC_SCANOUT &&
                  PAN_WDDM_QAI_VERSION_BYTES_HW == RKG_QAI_VERSION_BYTES_HW,
               "pan_wddm_display.h AFBC report constants follow the contract");
_Static_assert(PAN_WDDM_ADAPTER_HW_F_AFBC_OVL_KNOWN ==
                     RKGPU_ADAPTER_HW_F_AFBC_OVL_KNOWN &&
                  PAN_WDDM_ADAPTER_HW_F_AFBC_OVL_SCANOUT ==
                     RKGPU_ADAPTER_HW_F_AFBC_OVL_SCANOUT &&
                  PAN_WDDM_ADAPTER_HW_AFBC_OVL_PORT_SHIFT ==
                     RKGPU_ADAPTER_HW_AFBC_OVL_PORT_SHIFT &&
                  PAN_WDDM_ADAPTER_HW_AFBC_OVL_PORT_MASK ==
                     RKGPU_ADAPTER_HW_AFBC_OVL_PORT_MASK &&
                  PAN_WDDM_ADAPTER_HW_AFBC_OVL_WIN_SHIFT ==
                     RKGPU_ADAPTER_HW_AFBC_OVL_WIN_SHIFT &&
                  PAN_WDDM_ADAPTER_HW_AFBC_OVL_WIN_MASK ==
                     RKGPU_ADAPTER_HW_AFBC_OVL_WIN_MASK,
               "pan_wddm_display.h application buffer AFBC report constants "
               "follow the contract");

/* 能力回答规则头不引契约头（header-only），历史缓冲的能力位在那里写成一个同值
 * 常量；这里与契约头核对。 */
_Static_assert(D3D12_CAPS_KERNEL_CAP_HISTORY_BUFFER == RKGPU_CAP_HISTORY_BUFFER,
               "d3d12_caps_rules.h history buffer cap bit follows the contract");

/* 版本协商报告的版本由版本档表给出（d3d12_ddi_version.c、模块文档
 * rk3588gpu-win/docs/d3d12/loading/versions/）：版本档表有 0118～0110 九档，一档一行构建号与
 * 64 位版本值。
 * 开关 RK_D3D12_DDI_MAX 在打开适配器时读一次，生效上限记进适配器对象。 */

/* 私有信息应答缓冲的字节数：20 字节应答头加 168 字节载荷（struct rkgpu_version
 * 152 字节与其后的硬件事实 struct rkgpu_adapter_hw 16 字节）。GPU 内核驱动按调用方
 * 给的载荷空间回答：空间 168 时回到硬件事实为止；只认 152 字节载荷的旧内核仍回
 * 152（RKG_QAI_PRIV_PAYLOAD_OFFSET == 20，见契约头 rk3588gpu_wddm.h 第 7 节的
 * RkgpuQaiVersionBytes）。 */
#define D3D12_QAI_ANSWER_SIZE \
   ((size_t)RKG_QAI_PRIV_PAYLOAD_OFFSET + RKG_QAI_VERSION_BYTES_HW)
_Static_assert(D3D12_QAI_ANSWER_SIZE % 4 == 0, "qai_wire is an array of uint32_t");
_Static_assert(RKG_QAI_VERSION_HW_OFFSET == sizeof(struct rkgpu_version) &&
                  RKG_QAI_VERSION_BYTES_HW ==
                     RKG_QAI_VERSION_HW_OFFSET + sizeof(struct rkgpu_adapter_hw),
               "hardware facts follow struct rkgpu_version in the payload");

/* 适配器对象（design.md"适配器对象"表）：每次 OpenAdapter12 成功时分配一块，
 * 句柄 hAdapter.pDrvPrivate 指向它；对象之间不共享可变状态。
 *
 * 生存期按引用计数：OpenAdapter12 置 1（运行时持有的一个），pfnCreateDevice
 * 成功时加 1（设备持有的一个），pfnCloseAdapter 与 pfnDestroyDevice 各减 1，减到
 * 0 的那一方释放对象。运行时在每次 D3D12CreateDevice 结束时就调 CloseAdapter，
 * 设备此后仍在使用：建命令列表要读 ddi 里的表句柄（d3d12_adapter_command_list_table），
 * 计数保证这时对象仍在。设备可能在别的线程上销毁，计数用 Interlocked 操作；
 * 加 1 发生在 pfnCreateDevice 之内，运行时那时还持有自己的一个，计数不会先到 0。 */
struct d3d12_adapter {
   D3D12DDI_HRTADAPTER hRTAdapter; /* 运行时句柄 */
   D3DDDI_ADAPTERCALLBACKS cbs;    /* 运行时回调表的副本 */
   HRESULT qai_hr;                 /* 私有信息回调的返回值 */
   RKG_QAI_PRIV_HDR qai_hdr;       /* 应答头（从应答缓冲拷回） */
   struct rkgpu_version qai_ver;   /* 载荷副本（name / driver_version 供日志） */
   struct d3d12_caps_adapter_hw hw; /* 硬件事实（GPU 号与核掩码，能力回答用） */
   uint32_t qai_wire[D3D12_QAI_ANSWER_SIZE / 4]; /* 回调的输出缓冲（头 + 载荷） */
   volatile LONG refs;             /* 引用计数：运行时 1 个，每台存活设备 1 个 */
   /* 分配日志的 provider 已由本对象注册（1 = 已注册）。释放对象时按这一位决定
    * 是否注销，同一对象只注册、注销各一次。 */
   int umdetw_registered;
   struct d3d12_caps_switch_state caps; /* 打开时读一次的能力回答快照（开关与硬件事实） */
   struct d3d12_ddi_tables_state ddi;    /* 命令列表表的运行时表句柄与记下的档（填表时记下） */
   /* 版本协商的报告上限（版本档表与开关 RK_D3D12_DDI_MAX）：打开适配器时读
    * 一次，ddi_max_forced 为 1 表示开关生效、0 表示按不设处理（合法上限是
    * D3D12_DDI_BUILD_HIGHEST）。pfnGetSupportedVersions 只读这两项。 */
   UINT ddi_max;
   int ddi_max_forced;
   /* 视频事实（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：第一次被要视频能力或扩展特
    * 性时经 gdi32 读一次（video_facts_once 保证只读一次，读的时候写一行汇总），
    * 此后只读不改。没有要释放的东西：读取用的 KMT 适配器句柄读完即关，
    * CloseAdapter 不加清理。 */
   INIT_ONCE video_facts_once;
   struct d3d12_video_facts video_facts;
};

/* ---- 适配器对象的建立与释放 ----------------------------------------------- */

/* 建设备时要交给 kmod 设备的建立入口的两样东西：运行时适配器句柄与适配器回调
 * 表的副本。两者都在 OpenAdapter12 里填好，此后不变，因此只读。 */
void *
d3d12_adapter_rt_handle(const void *adapter)
{
   const struct d3d12_adapter *a = adapter;

   return a ? a->hRTAdapter.handle : NULL;
}

const D3DDDI_ADAPTERCALLBACKS *
d3d12_adapter_callbacks(const void *adapter)
{
   const struct d3d12_adapter *a = adapter;

   return a ? &a->cbs : NULL;
}

/* 命令列表表的运行时表句柄在 pfnFillDDITable 里按表号记进 a->ddi（填表逻辑归
 * d3d12_ddi_tables.c）；这里只读出。表号按记录区的个数核对，越界回空句柄。 */
D3D12DDI_HRTTABLE
d3d12_adapter_command_list_table(const void *adapter, unsigned num)
{
   const struct d3d12_adapter *a = adapter;
   D3D12DDI_HRTTABLE empty;

   memset(&empty, 0, sizeof(empty));
   if (!a || num >= D3D12_DDI_COMMAND_LIST_TABLE_COUNT)
      return empty;
   return a->ddi.command_list[num];
}

/* 三张视频命令列表表的运行时表句柄同样在 pfnFillDDITable 里按表类型记进
 * a->ddi；这里只按列表的队列类型读出。表号只收 0，填表一侧已核对。 */
D3D12DDI_HRTTABLE
d3d12_adapter_video_list_table(const void *adapter,
                               D3D12DDI_COMMAND_QUEUE_FLAGS queue_type)
{
   const struct d3d12_adapter *a = adapter;
   D3D12DDI_HRTTABLE empty;

   memset(&empty, 0, sizeof(empty));
   if (!a)
      return empty;
   switch ((unsigned)queue_type) {
   case D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE:
      return a->ddi.video_decode_list;
   case D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS:
      return a->ddi.video_process_list;
   case D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE:
      return a->ddi.video_encode_list;
   default:
      return empty;
   }
}

/* 视频扩展特性（VIDEO，特性 2）的启用版本也记进 a->ddi：填表按它取五张视频表
 * 的结构与期望大小。同一适配器上后一次与前一次不同时写一行，取后一次；相同时
 * 不写。VIDEO 按设备启用，一个适配器上建多台设备时以后一次为准（与 build 的
 * 记法同一口径）。adapter 为空时不记。 */
void
d3d12_adapter_record_video_feature_version(const void *adapter, UINT version)
{
   struct d3d12_adapter *a = (struct d3d12_adapter *)adapter;

   if (a == NULL || a->ddi.video_feature_version == version)
      return;
   d3d12_log("adapter %p VIDEO feature version: recorded %u (previous %u)",
             (void *)a, version, a->ddi.video_feature_version);
   a->ddi.video_feature_version = version;
}

/* 内核 VERSION 载荷的能力位：应答可用（回调成功、魔数是 'QKGR'、载荷长度是 152
 * 或 168，与 d3d12_adapter_query_kmd 的核对相同）时取 a->qai_ver.caps，否则 0。
 * 历史缓冲的能力位是契约头的 RKGPU_CAP_HISTORY_BUFFER，能力回答规则头里的同值
 * 常量由本文件上方的编译期断言核对。 */
static uint64_t
d3d12_adapter_kernel_caps(const struct d3d12_adapter *a)
{
   if (FAILED(a->qai_hr) || a->qai_hdr.Magic != RKG_QAI_PRIV_MAGIC)
      return 0ull;
   if (a->qai_hdr.PayloadSize != RKG_QAI_VERSION_BYTES_V1 &&
       a->qai_hdr.PayloadSize != RKG_QAI_VERSION_BYTES_HW)
      return 0ull;
   return (uint64_t)a->qai_ver.caps;
}

/* 硬件事实取能力回答快照里的那一份（a->caps.hw，OpenAdapter12 从 a->hw 拷入），
 * 保证建设备时的核对与 pfnGetCaps 读的是同一个值。 */
bool
d3d12_adapter_hw(const void *adapter, struct d3d12_caps_adapter_hw *out)
{
   const struct d3d12_adapter *a = adapter;

   if (!a) {
      memset(out, 0, sizeof(*out));
      return false;
   }
   *out = a->caps.hw;
   return out->valid != 0;
}

/* 本适配器是否打开标记（能力 1071 的同一判定）：取能力回答快照里的标记开关
 * RK_D3D12_MARKERS 与内核能力位，两者一起交给纯函数 d3d12_caps_batched_markers。
 * 命令列表按它在带 ENABLE_MARKERS 的列表上建历史缓冲，提交时带标记数据。
 * adapter 为空时返回 false。 */
bool
d3d12_adapter_batched_markers(const void *adapter)
{
   const struct d3d12_adapter *a = adapter;

   if (!a)
      return false;
   return d3d12_caps_batched_markers(&a->caps, a->caps.kernel_caps) != 0;
}

/* 视频事实的只读一次：第一次被要时经 gdi32 读一次（d3d12_video_facts.cpp 的
 * d3d12_video_facts_read，读的时候写一行汇总），此后只读不改。几个线程同时第
 * 一次取用时由 INIT_ONCE 串行，后到的等第一个读完（与 d3d10umd Adapter.cpp 的
 * AdapterPvKmtResolveOnce 同一写法）；适配器对象分配时清零，INIT_ONCE 清零即
 * 是未触发状态。 */
static BOOL CALLBACK
video_facts_once(PINIT_ONCE once, PVOID param, PVOID *context)
{
   struct d3d12_adapter *a = (struct d3d12_adapter *)param;

   (void)once;
   (void)context;
   d3d12_video_facts_read(&a->video_facts);
   return TRUE;
}

/* 适配器对象上的视频事实（声明与结构在 d3d12_video_facts.h）：首次调用读一次
 * 并写进适配器对象（备忘录式的惰性读取），之后只读。适配器对象按引用计数活
 * 到最后一台设备销毁，返回的指针在适配器存活期间有效。adapter 为空时返回
 * NULL。 */
const struct d3d12_video_facts *
d3d12_adapter_video_facts(const void *adapter)
{
   struct d3d12_adapter *a = (struct d3d12_adapter *)adapter;

   if (!a)
      return NULL;
   InitOnceExecuteOnce(&a->video_facts_once, video_facts_once, a, NULL);
   return &a->video_facts;
}

/* 放掉一个引用；放掉的是最后一个时写一行并释放对象。where 是放引用的入口名
 * （CloseAdapter 或 pfnDestroyDevice），写进释放行。分配日志的 provider 由本
 * 对象注册过时在释放之前注销：注销要等正在运行的开关回调结束，对象此后不再被
 * 访问。
 *
 * 计数汇总也在这里写（design.md"CloseAdapter"）：放掉的是最后一个引用、且进程里
 * 已没有存活设备时，先写汇总再写释放行。存活设备数在 d3d12_device_destroy 里先
 * 减，pfnDestroyDevice 之后才放适配器引用，设备一侧放最后一个引用时读到的已是
 * 减过的数。判定按适配器对象：几个适配器都没有存活设备时各写一份全量汇总。
 * 汇总的名字一律是 "CloseAdapter"（行首 summary CloseAdapter:），不管放最后一个
 * 引用的是 CloseAdapter 还是 pfnDestroyDevice：模块文档与开发板判据都按这个名字
 * 读适配器汇总。以前每次 CloseAdapter 都写，游戏进程里每建拆一台临时设备就把
 * 整张登记表重写一遍（文明 6 一局 20 次、占 1 MiB 日志的八分之一，
 * ISS-D12-LOAD-LOG-T557）。 */
static void
d3d12_adapter_release(struct d3d12_adapter *a, const char *where)
{
   if (InterlockedDecrement(&a->refs) == 0) {
      if (d3d12_device_live_count() == 0) {
         d3d12_log_summary("CloseAdapter");
         /* rk3588gpu-win（UMC-KMOD.T564）：关键级独立通道的收尾 totals（当前秒桶
          * 也在这里倾出）；环形缓冲只在设备移除或显式收尾时倾出，这里不重复。 */
         pan_wddm_keylog_summary("CloseAdapter", 0);
      }
      d3d12_log("%s: adapter %p released (last reference)", where, (void *)a);
      if (a->umdetw_registered) {
         pan_wddm_umdetw_unregister();
         d3d12_log_verbose("adapter %p: allocation logging provider "
                           "Microsoft-Windows-D3DUmdLogging unregistered "
                           "(register count %u)",
                           (void *)a,
                           (unsigned)pan_wddm_umdetw_register_count());
      }
      HeapFree(GetProcessHeap(), 0, a);
   }
}

/* 读一次适配器私有信息（design.md"适配器私有信息"）：输出缓冲 20 字节应答头
 * 加 168 字节载荷，调用前清零；回调没有请求头时 GPU 内核驱动回答 VERSION
 * 子类型。核对回调返回成功、魔数 'QKGR'（0x514B4752）、载荷长度 152 或 168，
 * 任一不符写一行说明（每种原因只写第一次），适配器仍然打开。载荷 168 且
 * flags 带 RKGPU_ADAPTER_HW_F_VALID 时取出 GPU 号与核掩码进 a->hw；否则 a->hw
 * 记无效并写一行原因，能力回答按"没有硬件事实"回答。硬件事实在应答缓冲的
 * 偏移 172，不按 8 对齐，按字节拷出。 */
static void
d3d12_adapter_query_kmd(struct d3d12_adapter *a)
{
   D3DDDICB_QUERYADAPTERINFO qai;

   memset(a->qai_wire, 0, sizeof(a->qai_wire));
   memset(&a->qai_hdr, 0, sizeof(a->qai_hdr));
   memset(&a->qai_ver, 0, sizeof(a->qai_ver));
   memset(&a->hw, 0, sizeof(a->hw));
   a->qai_hr = E_FAIL;

   if (!a->cbs.pfnQueryAdapterInfoCb) {
      D3D12_LOG_ONCE("kmd qai no callback",
                     "OpenAdapter12: kmd private info unusable: hr=0x%08x "
                     "magic=0x%08x payload=%u (want 0x514B4752, 152 or 168)",
                     (unsigned)a->qai_hr, 0u, 0u);
      return;
   }
   qai.pPrivateDriverData = a->qai_wire;
   qai.PrivateDriverDataSize = (UINT)D3D12_QAI_ANSWER_SIZE;
   a->qai_hr = a->cbs.pfnQueryAdapterInfoCb(a->hRTAdapter.handle, &qai);
   memcpy(&a->qai_hdr, a->qai_wire, sizeof(a->qai_hdr));
   /* 偏移按字节算（RKG_QAI_PRIV_PAYLOAD_OFFSET 是字节数），qai_wire 本身是
    * uint32_t 数组，先转成字节指针再取载荷。 */
   memcpy(&a->qai_ver,
          (const unsigned char *)a->qai_wire + RKG_QAI_PRIV_PAYLOAD_OFFSET,
          sizeof(a->qai_ver));
   /* 字符串保险：契约里 name / driver_version 是 NUL 结尾，异常应答不读越界。 */
   a->qai_ver.name[sizeof(a->qai_ver.name) - 1] = '\0';
   a->qai_ver.driver_version[sizeof(a->qai_ver.driver_version) - 1] = '\0';

   if (FAILED(a->qai_hr)) {
      D3D12_LOG_ONCE("kmd qai failed",
                     "OpenAdapter12: kmd private info unusable: hr=0x%08x "
                     "magic=0x%08x payload=%u (want 0x514B4752, 152 or 168)",
                     (unsigned)a->qai_hr, (unsigned)a->qai_hdr.Magic,
                     (unsigned)a->qai_hdr.PayloadSize);
      return;
   }
   if (a->qai_hdr.Magic != RKG_QAI_PRIV_MAGIC) {
      D3D12_LOG_ONCE("kmd qai magic",
                     "OpenAdapter12: kmd private info unusable: hr=0x%08x "
                     "magic=0x%08x payload=%u (want 0x514B4752, 152 or 168)",
                     (unsigned)a->qai_hr, (unsigned)a->qai_hdr.Magic,
                     (unsigned)a->qai_hdr.PayloadSize);
      return;
   }
   if (a->qai_hdr.PayloadSize != RKG_QAI_VERSION_BYTES_V1 &&
       a->qai_hdr.PayloadSize != RKG_QAI_VERSION_BYTES_HW) {
      D3D12_LOG_ONCE("kmd qai payload",
                     "OpenAdapter12: kmd private info unusable: hr=0x%08x "
                     "magic=0x%08x payload=%u (want 0x514B4752, 152 or 168)",
                     (unsigned)a->qai_hr, (unsigned)a->qai_hdr.Magic,
                     (unsigned)a->qai_hdr.PayloadSize);
      return;
   }
   if (a->qai_hdr.PayloadSize >= RKG_QAI_VERSION_BYTES_HW) {
      struct rkgpu_adapter_hw hw;

      memcpy(&hw,
             (const unsigned char *)a->qai_wire + RKG_QAI_PRIV_PAYLOAD_OFFSET +
                RKG_QAI_VERSION_HW_OFFSET,
             sizeof(hw));
      if (hw.flags & RKGPU_ADAPTER_HW_F_VALID) {
         a->hw.valid = 1;
         a->hw.gpu_id = hw.gpu_id;
         a->hw.shader_present = hw.shader_present;
         return;
      }
      D3D12_LOG_ONCE("kmd qai hw invalid",
                     "OpenAdapter12: kmd private info has no hardware facts: "
                     "payload=%u flags=0x%08x (RKGPU_ADAPTER_HW_F_VALID 0x1 is "
                     "clear: the device has not started), caps use no GPU id "
                     "and no shader core mask",
                     (unsigned)a->qai_hdr.PayloadSize, (unsigned)hw.flags);
      return;
   }
   D3D12_LOG_ONCE("kmd qai no hw",
                  "OpenAdapter12: kmd private info has no hardware facts: "
                  "payload=%u (the kernel driver answers only struct "
                  "rkgpu_version, want 168), caps use no GPU id and no "
                  "shader core mask",
                  (unsigned)a->qai_hdr.PayloadSize);
}

/* 进程内一份：最近一次打开适配器时内核报告的 AFBC 扫描能力（打包格式见
 * d3d12_adapter.h 的 d3d12_adapter_afbc_qai）。写用 InterlockedExchange64、读用
 * InterlockedCompareExchange64。 */
static volatile LONG64 d3d12_adapter_afbc_state;

unsigned long long
d3d12_adapter_afbc_qai(void)
{
   return (unsigned long long)InterlockedCompareExchange64(
      &d3d12_adapter_afbc_state, 0, 0);
}

/* 把这次私有信息应答里的 AFBC 报告打包写进进程内状态，与 D3D 用户态驱动的
 * AdapterQueryAfbcScanout 同口径：应答可用按"回调成功且魔数是 'QKGR'"判，hw.flags
 * 只在 PayloadSize 不小于 168 时读。应答不可用的原因已由 d3d12_adapter_query_kmd
 * 写出，这里不再写行。 */
static void
d3d12_adapter_store_afbc(const struct d3d12_adapter *a)
{
   const bool qai_ok = SUCCEEDED(a->qai_hr) &&
                       a->qai_hdr.Magic == RKG_QAI_PRIV_MAGIC;
   const unsigned payload = (unsigned)a->qai_hdr.PayloadSize;
   unsigned flags = 0;
   unsigned long long packed;

   if (qai_ok && payload >= RKG_QAI_VERSION_BYTES_HW) {
      struct rkgpu_adapter_hw hw;

      memcpy(&hw,
             (const unsigned char *)a->qai_wire + RKG_QAI_PRIV_PAYLOAD_OFFSET +
                RKG_QAI_VERSION_HW_OFFSET,
             sizeof(hw));
      flags = (unsigned)hw.flags;
   }
   packed = (qai_ok ? (1ull << 40) : 0ull) |
            ((unsigned long long)(payload & 0xFFu) << 32) |
            (unsigned long long)flags;
   InterlockedExchange64(&d3d12_adapter_afbc_state, (LONG64)packed);
}

/* 进程内一份：最近一次打开适配器时算出的光追层级（取值与口径见 d3d12_adapter.h
 * 的 d3d12_adapter_rt_tier）。写用 InterlockedExchange、读用
 * InterlockedCompareExchange。 */
static volatile LONG d3d12_adapter_rt_tier_state;

unsigned
d3d12_adapter_rt_tier(void)
{
   return (unsigned)InterlockedCompareExchange(&d3d12_adapter_rt_tier_state, 0, 0);
}

/* 按 pfnGetCaps 回答 1006 的 RaytracingTier 的同一函数与同一输入（a->caps 里的 PanVK
 * 光追开关与硬件事实）算出层级，写进进程内状态。在硬件事实拷进 a->caps 之后调用。 */
static void
d3d12_adapter_store_rt_tier(const struct d3d12_adapter *a)
{
   struct d3d12_caps_rt_result rt;

   d3d12_caps_rt_for_adapter(&a->caps.hw, !a->caps.rt_pipeline_off, &rt);
   InterlockedExchange(&d3d12_adapter_rt_tier_state, (LONG)rt.tier);
}

/* ---- 8 个适配器函数-------------------------------------------------------- */

/* 建设备时运行时选的档记进适配器对象（d3d12_ddi_tables_state 的 build），供
 * 填表按档取期望大小与结构。同一适配器上后一次与前一次不同时写一行，取后
 * 一次；相同时不写。hAdapter 为空或 pArgs 为空时不记。 */
static void
d3d12_adapter_record_ddi_build(struct d3d12_adapter *a, UINT interface_version,
                               UINT version)
{
   const struct d3d12_ddi_build_row *row;

   if (a == NULL)
      return;
   row = d3d12_ddi_version_find(interface_version, version);
   if (row == NULL || a->ddi.build == row->build)
      return;
   d3d12_log("adapter %p DDI build: recorded %u (previous %u)",
             (void *)a, row->build, a->ddi.build);
   a->ddi.build = row->build;
}

/* 设备创建归设备模块（d3d12_device.c、rk3588gpu-win/docs/d3d12/loading/device/）：大小与
 * 校验在那里，这里只转交；版本在表里时把这一档记进适配器对象。 */
static SIZE_T APIENTRY
pfnCalcPrivateDeviceSize(D3D12DDI_HADAPTER hAdapter,
                         CONST D3D12DDIARG_CALCPRIVATEDEVICESIZE *pArgs)
{
   struct d3d12_adapter *a = (struct d3d12_adapter *)hAdapter.pDrvPrivate;

   if (pArgs != NULL && a != NULL)
      d3d12_adapter_record_ddi_build(a, pArgs->Interface, pArgs->Version);
   return d3d12_device_calc_private_size(pArgs);
}

/* 设备创建归设备模块。函数指针在 D3D12DDI_ADAPTERFUNCS 里是版本无关的 0003
 * 签名；协商到 0110 时运行时按 0109 版参数调用（0109 在尾部追加保留地址范围，
 * 前缀一致，rk3588gpu-win/docs/d3d12/loading/adapter/README.md），这里把参数转成 0109 交给
 * d3d12_device_create。版本核对在设备模块按版本档表做（不在表里时回
 * E_INVALIDARG，不读尾部字段），所以按 0003 版参数调用也不会越界 [推断]。
 * 版本在表里时这一档同时记进适配器对象（填表按它取期望大小）。
 * 设备建成后适配器对象加一个引用（设备存的 dev->adapter 指向它）；建设备失败
 * 时不加，运行时不会对失败的设备调 pfnDestroyDevice。 */
static HRESULT APIENTRY
pfnCreateDevice(D3D12DDI_HADAPTER hAdapter,
                CONST D3D12DDIARG_CREATEDEVICE_0003 *pArgs)
{
   struct d3d12_adapter *a = (struct d3d12_adapter *)hAdapter.pDrvPrivate;
   HRESULT hr;

   if (pArgs != NULL)
      d3d12_adapter_record_ddi_build(a, pArgs->Interface, pArgs->Version);
   hr = d3d12_device_create(
      hAdapter, (const D3D12DDIARG_CREATEDEVICE_0109 *)pArgs);

   if (SUCCEEDED(hr) && a != NULL)
      InterlockedIncrement(&a->refs);
   return hr;
}

/* 写关闭行并放掉运行时的引用（design.md"CloseAdapter"）；句柄为空时写一行
 * 错误行，返回 E_INVALIDARG。关闭行写出进程内存活的设备数与放掉之后的引用数：
 * 运行时在 D3D12CreateDevice 结束时就关闭适配器，此后设备仍在使用，引用数不为 0
 * 时对象留到最后一台设备销毁时释放。计数汇总不在这里直接写，由放掉最后一个
 * 引用的一方在 d3d12_adapter_release 里写（进程里没有存活设备时）。 */
static HRESULT APIENTRY
pfnCloseAdapter(D3D12DDI_HADAPTER hAdapter)
{
   struct d3d12_adapter *a = (struct d3d12_adapter *)hAdapter.pDrvPrivate;

   if (!a) {
      D3D12_LOG_ONCE("null adapter handle",
                     "CloseAdapter: invalid argument: hAdapter is NULL, "
                     "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   /* 关闭行先写：计数到 0 时 d3d12_adapter_release 随即释放对象。关闭行写的
    * 是关闭之前的设备引用数（总引用数减去运行时的一个），并发销毁设备时只是
    * 日志里的近似值。 */
   d3d12_log("CloseAdapter: adapter %p closed, live=%ld, device references=%ld",
             (void *)a, d3d12_device_live_count(),
             (long)InterlockedCompareExchange(&a->refs, 0, 0) - 1);
   d3d12_adapter_release(a, "CloseAdapter");
   return S_OK;
}

/* 版本协商（rk3588gpu-win/docs/d3d12/loading/versions/README.md 的两次调用约定）：第一次
 * 数组为空，回个数；第二次数组不够长时回
 * HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) 且不写数组，够长时写入并回
 * 个数。报告的档由版本档表给出，上限取打开适配器时读的开关
 * （RK_D3D12_DDI_MAX）。每次调用写一行详细行（入参个数与返回值），第一次
 * 成功调用另写一行关键行（个数、生效上限、来源与全部版本值）。 */
static HRESULT APIENTRY
pfnGetSupportedVersions(D3D12DDI_HADAPTER hAdapter, UINT32 *puEntries,
                        UINT64 *pSupportedDDIInterfaceVersions)
{
   const struct d3d12_adapter *a =
      (const struct d3d12_adapter *)hAdapter.pDrvPrivate;
   const UINT max_build = a != NULL ? a->ddi_max : D3D12_DDI_BUILD_HIGHEST;
   const int forced = a != NULL ? a->ddi_max_forced : 0;
   UINT64 versions[16];
   UINT32 count;
   UINT32 in_entries;
   HRESULT hr;

   if (!puEntries) {
      D3D12_LOG_ONCE("null puEntries",
                     "pfnGetSupportedVersions: invalid argument: puEntries is "
                     "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   count = (UINT32)d3d12_ddi_version_reported(max_build, NULL, 0);
   if (count > (UINT32)(sizeof(versions) / sizeof(versions[0])))
      count = (UINT32)(sizeof(versions) / sizeof(versions[0]));
   d3d12_ddi_version_reported(max_build, versions, (unsigned)count);
   in_entries = *puEntries;
   if (pSupportedDDIInterfaceVersions && in_entries < count) {
      hr = HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
   } else {
      *puEntries = count;
      if (pSupportedDDIInterfaceVersions) {
         memcpy(pSupportedDDIInterfaceVersions, versions,
                (size_t)count * sizeof(versions[0]));
      }
      hr = S_OK;
      {
         /* 关键行按档表写出全部版本值（新的在前）。缓冲按表的上限给够：
          * 每项最宽 18 字符加分隔。 */
         char list[16 * 20];
         size_t used = 0;
         unsigned i;

         for (i = 0; i < count; i++) {
            int n;

            n = snprintf(list + used, sizeof(list) - used,
                         i == 0 ? "0x%016llx" : ", 0x%016llx",
                         (unsigned long long)versions[i]);
            if (n < 0 || (size_t)n >= sizeof(list) - used)
               break;
            used += (size_t)n;
         }
         D3D12_LOG_ONCE("supported versions",
                        "pfnGetSupportedVersions: supported %u DDI versions "
                        "(max %u, source %s): %s",
                        (unsigned)count, (unsigned)max_build,
                        forced ? "RK_D3D12_DDI_MAX" : "default", list);
      }
   }
   d3d12_log_verbose("pfnGetSupportedVersions: in *puEntries=%u, ret=0x%08x",
                     (unsigned)in_entries, (unsigned)hr);
   return hr;
}

/* 能力回答归能力回答模块（d3d12_caps.c、rk3588gpu-win/docs/d3d12/loading/caps/）：开关在
 * OpenAdapter12 放行之后读过一次，这里只交出适配器对象里的快照。句柄为空时
 * 写一行错误行，返回 E_INVALIDARG。 */
static HRESULT APIENTRY
pfnGetCaps(D3D12DDI_HADAPTER hAdapter, CONST D3D12DDIARG_GETCAPS *pCaps)
{
   const struct d3d12_adapter *a =
      (const struct d3d12_adapter *)hAdapter.pDrvPrivate;

   if (!a) {
      D3D12_LOG_ONCE("null hAdapter",
                     "pfnGetCaps: invalid argument: hAdapter is NULL, return "
                     "E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   return d3d12_caps_get(&a->caps, pCaps);
}

/* 可选表归函数表模块（d3d12_ddi_tables.c、rk3588gpu-win/docs/d3d12/loading/ddi-tables/）：
 * 返回 0 张表，*puEntries 置 0；入口参数为空的检查也在那里。 */
static HRESULT APIENTRY
pfnGetOptionalDDITables(D3D12DDI_HADAPTER hAdapter, UINT32 *puEntries,
                        D3D12DDI_TABLE_REQUEST *pRequests)
{
   (void)hAdapter;
   return d3d12_ddi_tables_get_optional(puEntries, pRequests);
}

/* 填表归函数表模块：适配器对象里记命令列表表的运行时表句柄，逻辑在
 * d3d12_ddi_tables_fill。句柄为空时写一行错误行，返回 E_INVALIDARG。 */
static HRESULT APIENTRY
pfnFillDDITable(D3D12DDI_HADAPTER hAdapter, D3D12DDI_TABLE_TYPE tableType,
                VOID *pTable, SIZE_T tableSize, UINT uTableNum,
                D3D12DDI_HRTTABLE hTable)
{
   struct d3d12_adapter *a = (struct d3d12_adapter *)hAdapter.pDrvPrivate;

   if (!a) {
      D3D12_LOG_ONCE("null hAdapter",
                     "pfnFillDDITable: invalid argument: hAdapter is NULL, "
                     "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   return d3d12_ddi_tables_fill(&a->ddi, tableType, pTable, tableSize,
                                uTableNum, hTable);
}

/* 设备销毁归设备模块：释放保留地址范围的副本、存活设备数减一与日志都在
 * d3d12_device_destroy。销毁之后放掉设备持有的适配器引用：适配器指针在销毁
 * 之前从设备对象里取出，拆除过程中设备仍可以经它取东西。句柄为空时
 * d3d12_device_destroy 写错误行，这里不放引用。 */
static VOID APIENTRY
pfnDestroyDevice(D3D12DDI_HDEVICE hDevice)
{
   const struct d3d12_device *dev =
      (const struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_adapter *a =
      dev != NULL ? (struct d3d12_adapter *)dev->adapter : NULL;

   d3d12_device_destroy(hDevice);
   if (a != NULL)
      d3d12_adapter_release(a, "pfnDestroyDevice");
}

/* 适配器打开关键行的标记一项，三种写法：
 *   1. 标记打开时写 "1"；
 *   2. 开关 RK_D3D12_MARKERS 为 "0" 时写 "0 (env RK_D3D12_MARKERS=0)"（只有
 *      "0" 能关，缺省打开，因此原文就是 0）；
 *   3. 开关打开但内核能力位没有历史缓冲时写
 *      "0 (kernel caps 0x<十六进制> without history buffer)"。
 * 开发板判据按这三种写法读这一行，判断 1071 的回答该是真是假。buf 不得为空。 */
static void
d3d12_adapter_key_markers(const struct d3d12_adapter *a, char *buf, size_t size)
{
   if (!a->caps.markers) {
      snprintf(buf, size, "0 (env RK_D3D12_MARKERS=0)");
   } else if (!d3d12_caps_batched_markers(&a->caps, a->caps.kernel_caps)) {
      snprintf(buf, size, "0 (kernel caps 0x%llx without history buffer)",
               (unsigned long long)a->caps.kernel_caps);
   } else {
      snprintf(buf, size, "1");
   }
}

/* ---- 导出入口 -------------------------------------------------------------- */

HRESULT APIENTRY
OpenAdapter12(D3D12DDIARG_OPENADAPTER *pOpenData)
{
   struct d3d12_adapter *a;
   bool shader_asm;
   char markers_text[96];

   /* 参数校验在一切判定之前：三个指针为空属于调用方错误，直接返回 E_INVALIDARG，
    * 不读开关、不解引用回调表。拒绝按"只写一次再计数"写出对象、字段与取值。 */
   if (!pOpenData) {
      D3D12_LOG_ONCE("null pOpenData",
                     "open adapter: pOpenData is NULL, return E_INVALIDARG "
                     "(0x80070057)");
      return E_INVALIDARG;
   }
   if (!pOpenData->pAdapterCallbacks) {
      D3D12_LOG_ONCE("null pAdapterCallbacks",
                     "open adapter: pOpenData->pAdapterCallbacks is NULL, "
                     "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (!pOpenData->pAdapterFuncs) {
      D3D12_LOG_ONCE("null pAdapterFuncs",
                     "open adapter: pOpenData->pAdapterFuncs is NULL, "
                     "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }

   /* 开关与放行（模块文档 loading/policy/）：每次调用重读开关与名单并判定，
    * 拒绝的行（ACCEPT / REFUSE）由放行门写出。拒绝时返回 E_FAIL，不访问运行
    * 时的回调表。 */
   if (!d3d12_policy_gate())
      return E_FAIL;

   a = (struct d3d12_adapter *)HeapAlloc(GetProcessHeap(), 0, sizeof(*a));
   if (!a) {
      D3D12_LOG_ONCE("out of memory",
                     "OpenAdapter12: out of memory for the adapter object "
                     "(%lu bytes)",
                     (unsigned long)sizeof(*a));
      return E_OUTOFMEMORY;
   }
   memset(a, 0, sizeof(*a));
   a->refs = 1;
   a->hRTAdapter = pOpenData->hRTAdapter;
   a->cbs = *pOpenData->pAdapterCallbacks;
   d3d12_adapter_query_kmd(a);
   d3d12_adapter_store_afbc(a);
   d3d12_caps_read_switches(&a->caps);
   a->caps.hw = a->hw;
   /* 内核能力位：VERSION 应答可用时取载荷的 caps，否则 0。标记的合成判定与
    * 1071 的回答都按这一份。 */
   a->caps.kernel_caps = d3d12_adapter_kernel_caps(a);
   /* 逐项判定要用硬件事实，最终等级在 hw 填好之后算一次：三档结论各写一行，
    * 最终一行写出逐项最高档、开关原文与截断后的等级。此后 1007、1074、1006 与
    * 1082 的自检都按 a->caps.level 回答。 */
   d3d12_caps_level_decide(&a->caps);
   /* 光追层级按同一份快照算一次，交给光追状态对象的校验（d3d12_adapter_rt_tier）。 */
   d3d12_adapter_store_rt_tier(a);
   /* 版本协商的上限开关读一次（RK_D3D12_DDI_MAX；非法取值在这里写一行
    * 原因）。生效值随适配器对象活到最后一个设备销毁。 */
   a->ddi_max = d3d12_ddi_version_max_from_env(&a->ddi_max_forced);

   /* 着色器注释的反汇编开关（RK_D3D12_SHADER_ASM）读一次，存进本进程的快照；
    * PanVK 一侧建管线状态时读它决定要不要带捕获标志。同一个进程的适配器来自
    * 同一台机器，按最后一次打开记一份（与 d3d12_adapter_afbc_qai 同一口径）。 */
   shader_asm = d3d12_shader_comment_read_asm_switch();
   d3d12_shader_comment_set_asm_capture(shader_asm);

   pOpenData->pAdapterFuncs->pfnCalcPrivateDeviceSize = pfnCalcPrivateDeviceSize;
   pOpenData->pAdapterFuncs->pfnCreateDevice = pfnCreateDevice;
   pOpenData->pAdapterFuncs->pfnCloseAdapter = pfnCloseAdapter;
   pOpenData->pAdapterFuncs->pfnGetSupportedVersions = pfnGetSupportedVersions;
   pOpenData->pAdapterFuncs->pfnGetCaps = pfnGetCaps;
   pOpenData->pAdapterFuncs->pfnGetOptionalDDITables = pfnGetOptionalDDITables;
   pOpenData->pAdapterFuncs->pfnFillDDITable = pfnFillDDITable;
   pOpenData->pAdapterFuncs->pfnDestroyDevice = pfnDestroyDevice;
   pOpenData->hAdapter.pDrvPrivate = a;

   /* 关键行（每次打开一行）：运行时句柄、私有信息的结果、驱动版本串、能力回答
    * 的等级上限来源与最终等级、两个实验开关（RK_D3D12_LEVEL 的上限来源、
    * RK_D3D12_COMPUTE_ONLY 定只计算回答）与着色器注释的反汇编开关
    * （RK_D3D12_SHADER_ASM）的生效值，标记开关与内核能力位的合成判定
    * （markers=，三种写法见 d3d12_adapter_key_markers），以及 1006 回答的光线追踪
    * 层级。等级一律带来源（source=default / env 原文 / file 固定写法），开发板上
    * 从这一行确认缺省 11_0 与关闭文件是否被读到。 */
   d3d12_adapter_key_markers(a, markers_text, sizeof(markers_text));
   d3d12_log("OpenAdapter12: adapter %p opened, hRTAdapter=%p, "
             "kmd qai hr=0x%08x magic=0x%08x payload=%u, kmd \"%s\" \"%s\", "
             "gpu_id=0x%08x cores=0x%llx valid=%d, "
             "caps level=%s source=%s compute_only=%d shader_asm=%d rt=%u "
             "markers=%s",
             (void *)a, a->hRTAdapter.handle, (unsigned)a->qai_hr,
             (unsigned)a->qai_hdr.Magic, (unsigned)a->qai_hdr.PayloadSize,
             a->qai_ver.name, a->qai_ver.driver_version,
             (unsigned)a->hw.gpu_id, (unsigned long long)a->hw.shader_present,
             a->hw.valid,
             d3d12_caps_level_name((unsigned)a->caps.level),
             a->caps.level_source,
             a->caps.compute_only, shader_asm ? 1 : 0,
             d3d12_adapter_rt_tier(), markers_text);

   /* 注册分配日志的 provider（打开适配器是最后一步，此后没有失败路径，不需要
    * 撤回）。register 由 kmod 库按进程计数：本进程第一个适配器打开时这一次是
    * 0→1，写一行关键行；同一进程再打开适配器只计数，不写行。 */
   pan_wddm_umdetw_register();
   a->umdetw_registered = 1;
   if (pan_wddm_umdetw_register_count() == 1) {
      d3d12_log("OpenAdapter12: allocation logging provider "
                "Microsoft-Windows-D3DUmdLogging registered (register count %u)",
                (unsigned)pan_wddm_umdetw_register_count());
   }
   return S_OK;
}
