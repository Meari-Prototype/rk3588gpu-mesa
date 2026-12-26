/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * ThreadPolicy.h --
 *    自由线程与延迟上下文的纯逻辑：能力字、开关的来源与取值、上下文本地句柄的
 *    大小表、录制流的块分配、延迟上下文上 Map 的切片规则与延迟上下文的状态机。
 *
 *    本文件不依赖 WDK 头、Windows 头与 gallium，也不读全局状态；PC 单测直接
 *    #include（src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_thread_policy）。SDK
 *    的取值在这里写成字面量并注明出处；含 d3d10umddi.h 的编译单元应另用
 *    static_assert 与 SDK 的枚举逐项对照，本文件不做这件事。
 *
 *    一、能力字（GetCaps 的类型 128）
 *    开关开时报自由线程与命令列表构建版本 2（0x5），关时报 0。报出这两个位之后
 *    运行时会并发调用建设备、打开、销毁与 CalcPrivate 一类入口，并在
 *    FinishCommandList 时调驱动的命令列表建立入口；报 0 时运行时自己串行化并
 *    模拟命令列表，驱动一侧的 13 个命令列表与延迟上下文槽位不被调用。
 *    single_threaded_hint 是运行时建设备时 Flags 带的单线程位（0x10）：它只决定
 *    装不装加锁的转发，不改变能力字——GetCaps 在建设备之前询问，那时还没有设备，
 *    运行时也不会在同一设备上并发。所以能力字只看开关。
 *
 *    二、开关
 *    来源与优先次序照多平面叠加开关：环境变量 RK_UMD_THREADING 恰好为 "0" 关，
 *    C:\rock5t\rk_umd_threading_off.txt 在即关，DLL 同目录的同名文件在即关；三处
 *    都没命中时缺省开。环境变量只认恰好一个字符，写错的值按没设处理，避免把
 *    功能悄悄改掉。读取与判定实现在 Device.cpp 的 d3d10umd_threading_enabled：
 *    每次询问都重读环境变量与两处文件，不缓存取值；日志只有进程内第一次那一
 *    行，写明命中处与取值。本文件只放判定。
 *    开关关时能力字返回 0，建设备不装加锁的转发，行为与没有这套能力时相同。
 *
 *    三、上下文本地句柄的大小
 *    句柄类型 0～19 共 20 项，本地句柄里只写立即上下文对象的指针，所以每一项的
 *    驱动私有区就是一个指针。CheckDeferredContextHandleSizes 一次报全 20 项，
 *    CalcDeferredContextHandleSize 逐个回答；表外的类型不回答并给出原因，调用点
 *    把类型号与原因写进日志。
 *
 *    四、录制流的块分配
 *    录制流按块分配，共用块 64 KiB。一条记录放不下当前块时新开一块，并把当前块
 *    视为用完——延迟上下文在此时调一次分摊处理回调（pfnPerformAmortizedProcessingCb），
 *    让运行时处理到期的资源与对象。单条记录大于共用块时不占共用块，单独开一块，
 *    长度为请求大小向上对齐 16；这条记录写完后该块即视为用完，下一条记录另开共用块。
 *    当前块还没写过任何内容时不调回调：没有"用完一块"可言。
 *
 *    五、延迟上下文上的 Map
 *    延迟上下文上只收动态资源的 WRITE_DISCARD 与 NO_OVERWRITE [参考:
 *    ext-src/windows-driver-docs/.../mapping-on-deferred-contexts.md]。WRITE_DISCARD
 *    在录制流里分一段新切片；NO_OVERWRITE 复用本命令列表里该子资源上一次的切片，
 *    没有上一次时拒绝（运行时保证每条命令列表里首次 Map 是 WRITE_DISCARD，这里的
 *    拒绝用于挡住违反该约定的调用）。非动态资源与其余映射类型一律拒绝。切片的
 *    长度按子资源大小向上对齐 16。
 *
 *    六、延迟上下文的状态机
 *    只有两种状态：录制中（Recording）与已结束（Finished）。
 *    - 命令列表建立入口（CreateCommandList、RecycleCreateCommandList）把录制流交给
 *      命令列表，录制中 → 已结束；已结束的上下文不能再建命令列表。运行时随后只关闭
 *      本地句柄并回收或销毁上下文 [参考: ext-src/windows-driver-docs/
 *      windows-driver-docs-pr/display/supporting-command-lists.md:37-43]。
 *    - 放弃入口（AbandonCommandList）丢掉录制流，上下文回到录制中，任何状态下都
 *      合法。依据：放弃之后运行时还要在这个上下文上"unbinds handles from the
 *      deferred context one by one"，再关闭本地句柄、回收或销毁 [参考: 同上
 *      supporting-command-lists.md:45-55]，解绑经的是各个状态设置入口，必须仍然
 *      收下；放弃"can apply state into whatever the driver prefers" [参考:
 *      ext-src/windows-driver-docs-ddi/wdk-ddi-src/content/d3d10umddi/
 *      nc-d3d10umddi-pfnd3d11ddi_abandoncommandlist.md:68]；驱动报错引起的放弃
 *      （"local context removal"）之后"The application continues to determine that
 *      it is recording a command list" [参考: ext-src/windows-driver-docs/
 *      windows-driver-docs-pr/display/using-context-local-ddi-handles.md:71]。
 *      开发板实测：运行时建好延迟上下文后紧接着调一次 AbandonCommandList，随后发
 *      SetBlendState、SetDepthStencilState、SetRasterizerState、六个阶段的
 *      SetSamplers 与 SetRenderTargets。把放弃当作终止态会拒收这些调用。
 *    - RecycleCreateDeferredContext 在任何状态下都合法，清空后回到录制中。WDK 页
 *      只说它"must clear out the pipeline state for the deferred context" [参考:
 *      ext-src/windows-driver-docs/windows-driver-docs-pr/display/
 *      introduction-to-deferred-contexts.md:38]，没有限定之前的状态；放弃之后上下文
 *      已回到录制中，运行时接着回收，所以录制中也必须能回收。
 *    唯一的非法转移是已结束时再建命令列表：状态不变，调用点把状态、事件与原因写进
 *    日志。
 * 文档：D11-OPT-THRD
 */

#ifndef D3D10UMD_THREAD_POLICY_H
#define D3D10UMD_THREAD_POLICY_H

/* 只用 NULL 与基本类型；不引入 Windows 头、WDK 头与 gallium 头。 */
#include <stddef.h>

namespace d3d10umd_thread {

/* ---- 能力字 ---------------------------------------------------------------- */

/* D3D11DDICAPS_THREADING 的两位 [SDK: um/d3d10umddi.h 的 D3D11DDI_THREADING_CAPS：
 * FREETHREADED = 0x1、COMMANDLISTS = 0x2、COMMANDLISTS_BUILD_2 = 0x4]。0x2 是旧的
 * 构建版本 1 的位，报它要求运行时不发回收一类的入口；本驱动的录制、执行与回收按
 * 构建版本 2 实现，所以报 0x4 而不报 0x2。 */
static const unsigned CAPS_FREETHREADED = 0x1u;
static const unsigned CAPS_COMMANDLISTS = 0x2u;
static const unsigned CAPS_COMMANDLISTS_BUILD_2 = 0x4u;

/* 建设备时 Flags 的单线程位 [SDK: um/d3d10umddi.h 的
 * D3D11DDI_CREATEDEVICE_FLAG_SINGLETHREADED = 0x10]。带这一位的设备上运行时保证
 * 不并发调用、也不建延迟上下文，驱动不装加锁的转发。 */
static const unsigned CREATEDEVICE_FLAG_SINGLETHREADED = 0x10u;

/* enabled 是开关的取值，single_threaded_hint 是运行时建设备时给的单线程位。
 * 能力字只看 enabled；单线程位在建设备时另行决定装不装转发（见文件头第一节）。 */
inline unsigned
ThreadingCaps(bool enabled, bool single_threaded_hint)
{
   (void)single_threaded_hint;
   return enabled ? (CAPS_FREETHREADED | CAPS_COMMANDLISTS_BUILD_2) : 0u;
}

/* ---- 上下文本地句柄的大小 -------------------------------------------------- */

/* 句柄类型的项数 [SDK: um/d3d10umddi.h 的 D3D11DDI_HANDLETYPE]：0 是
 * D3D10DDI_HT_RESOURCE，19 是 D3DWDDM2_2DDI_HT_CACHESESSION。视频的六项（13～18）
 * 与着色器缓存会话一项（19）在旧的头版本里条件编译掉，本驱动按 2.6 档的头回答，
 * 一律按 20 项报。 */
static const unsigned HANDLE_TYPE_COUNT = 20u;

struct HandleSize {
   unsigned type;   /* 句柄类型号（D3D11DDI_HANDLETYPE 的取值） */
   unsigned size;   /* 驱动私有区的字节数 */
};

/* 写满 20 项，返回项数。ptr_size 是驱动所在架构的指针大小（ARM64 与 x64 为 8，
 * x86 为 4）。 */
inline unsigned
HandleSizeTable(unsigned ptr_size, HandleSize *out)
{
   for (unsigned i = 0; i < HANDLE_TYPE_COUNT; ++i) {
      out[i].type = i;
      out[i].size = ptr_size;
   }
   return HANDLE_TYPE_COUNT;
}

struct HandleSizeAnswer {
   unsigned size;       /* 0 表示不回答 */
   const char *reason;  /* "ok" 或拒绝原因 */
};

/* 单个句柄类型的回答。表外的类型返回 0，原因串说明是类型号越界。 */
inline HandleSizeAnswer
CalcDcHandleSize(unsigned type, unsigned ptr_size)
{
   HandleSizeAnswer answer = { 0u, "unknown deferred-context handle type" };

   if (type < HANDLE_TYPE_COUNT) {
      answer.size = ptr_size;
      answer.reason = "ok";
   }
   return answer;
}

/* ---- 录制流的块分配 -------------------------------------------------------- */

/* 共用块的字节数。64 KiB 使一块的三类记录（状态设置、绘制、拷贝）在几千条以内
 * 用完，既不会一块迟迟不结束（分摊回调不及时），也不会让换块的开销占去可观的
 * 比例。 */
static const unsigned ARENA_BLOCK_BYTES = 64u * 1024u;
/* 块与切片的对齐：16 字节，x64 与 ARM64 的最宽向量访问粒度。 */
static const unsigned ARENA_ALIGN = 16u;

struct ArenaPlan {
   bool open_block;                /* 是否新开一块 */
   bool call_amortized;            /* 换块时是否调一次分摊处理回调 */
   unsigned long long block_bytes; /* 新开块的字节数（对齐 16）；不新开时为 0 */
   unsigned long long offset;      /* 本条记录在所在块里的偏移 */
};

/* used 是当前共用块已用的字节数（刚换过块为 0），request 是这条记录的大小。
 * 当前块放得下时记录接在 used 之后；放不下时新开一块，返回新块的大小。
 * 单条记录大于共用块时单独开一块，不占共用块（见文件头第四节）。 */
inline ArenaPlan
PlanArena(unsigned long long used, unsigned long long request)
{
   ArenaPlan plan = { false, false, 0ull, used };

   if (request > (unsigned long long)ARENA_BLOCK_BYTES) {
      plan.open_block = true;
      plan.call_amortized = used > 0;
      plan.block_bytes = (request + (ARENA_ALIGN - 1)) &
                         ~(unsigned long long)(ARENA_ALIGN - 1);
      plan.offset = 0;
      return plan;
   }

   /* 减法而不加法：used 接近 64 位上限时相加会回绕。 */
   if (used <= (unsigned long long)ARENA_BLOCK_BYTES &&
       request <= (unsigned long long)ARENA_BLOCK_BYTES - used)
      return plan;

   plan.open_block = true;
   plan.call_amortized = used > 0;
   plan.block_bytes = ARENA_BLOCK_BYTES;
   plan.offset = 0;
   return plan;
}

/* ---- 延迟上下文上的 Map ---------------------------------------------------- */

/* 映射类型 [SDK: um/d3d10umddi.h 的 D3D10_DDI_MAP：READ = 1、WRITE = 2、
 * READWRITE = 3、WRITE_DISCARD = 4、WRITE_NOOVERWRITE = 5]。 */
static const unsigned MAP_READ = 1u;
static const unsigned MAP_WRITE = 2u;
static const unsigned MAP_READWRITE = 3u;
static const unsigned MAP_WRITE_DISCARD = 4u;
static const unsigned MAP_WRITE_NOOVERWRITE = 5u;

enum DcMapAction {
   DC_MAP_NEW_SLICE = 0,   /* 在录制流里分一段新切片 */
   DC_MAP_REUSE_SLICE,     /* 复用本命令列表里该子资源上一次的切片 */
   DC_MAP_REJECT,          /* 拒绝 */
};

struct DcMapAnswer {
   DcMapAction action;
   const char *reason;   /* "ok" 或拒绝原因 */
};

/* map_type 是 D3D10_DDI_MAP 的取值，is_dynamic 是资源在建设备时被标为动态，
 * has_previous_slice 是本命令列表里该子资源已经分过一段切片。 */
inline DcMapAnswer
DcMapRule(unsigned map_type, bool is_dynamic, bool has_previous_slice)
{
   DcMapAnswer answer = { DC_MAP_REJECT, "not-dynamic" };

   /* 先判动态：非动态资源上的任何映射在延迟上下文上都不支持，这是最根本的
    * 一条，改了映射类型也解决不了。 */
   if (!is_dynamic)
      return answer;

   if (map_type == MAP_WRITE_DISCARD) {
      answer.action = DC_MAP_NEW_SLICE;
      answer.reason = "ok";
      return answer;
   }
   if (map_type == MAP_WRITE_NOOVERWRITE) {
      if (!has_previous_slice) {
         answer.reason = "no-overwrite-before-discard";
         return answer;
      }
      answer.action = DC_MAP_REUSE_SLICE;
      answer.reason = "ok";
      return answer;
   }

   answer.reason = "map-type";
   return answer;
}

/* ---- 延迟上下文的状态机 ---------------------------------------------------- */

enum DcState {
   DC_STATE_RECORDING = 0,   /* 可以录制（新建、放弃或回收重建之后） */
   DC_STATE_FINISHED,        /* 命令列表建立入口已把录制流交给命令列表 */
};

enum DcEvent {
   DC_EVENT_CREATE_COMMAND_LIST = 0,
   DC_EVENT_ABANDON_COMMAND_LIST,
   DC_EVENT_RECYCLE_CREATE_DEFERRED_CONTEXT,
   DC_EVENT_COUNT,
};

struct DcStateAnswer {
   DcState next;      /* 非法转移时为当前状态 */
   bool legal;
   const char *reason;   /* "ok" 或拒绝原因 */
};

inline const char *
DcStateName(DcState state)
{
   switch (state) {
   case DC_STATE_RECORDING:
      return "recording";
   case DC_STATE_FINISHED:
      return "finished";
   default:
      return "?";
   }
}

inline const char *
DcEventName(DcEvent event)
{
   switch (event) {
   case DC_EVENT_CREATE_COMMAND_LIST:
      return "CreateCommandList";
   case DC_EVENT_ABANDON_COMMAND_LIST:
      return "AbandonCommandList";
   case DC_EVENT_RECYCLE_CREATE_DEFERRED_CONTEXT:
      return "RecycleCreateDeferredContext";
   default:
      return "?";
   }
}

/* 转移规则见文件头第六节。 */
inline DcStateAnswer
DcStateTransition(DcState state, DcEvent event)
{
   DcStateAnswer answer = { state, false, "" };

   if (state != DC_STATE_RECORDING && state != DC_STATE_FINISHED) {
      answer.reason = "unknown-state";
      return answer;
   }

   switch (event) {
   case DC_EVENT_CREATE_COMMAND_LIST:
      if (state == DC_STATE_RECORDING) {
         answer.next = DC_STATE_FINISHED;
         answer.legal = true;
         answer.reason = "ok";
      } else {
         answer.reason = "create-command-list-needs-recording";
      }
      break;
   case DC_EVENT_ABANDON_COMMAND_LIST:
   case DC_EVENT_RECYCLE_CREATE_DEFERRED_CONTEXT:
      answer.next = DC_STATE_RECORDING;
      answer.legal = true;
      answer.reason = "ok";
      break;
   default:
      answer.reason = "unknown-event";
      break;
   }
   return answer;
}

/* ---- 开关 ------------------------------------------------------------------ */

#define D3D10UMD_THREADING_SWITCH_ENV "RK_UMD_THREADING"
#define D3D10UMD_THREADING_OFF_SWITCH_PATH "C:\\rock5t\\rk_umd_threading_off.txt"
#define D3D10UMD_THREADING_OFF_SWITCH_NAME "rk_umd_threading_off.txt"

enum ThreadingSwitchSource {
   THREADING_SWITCH_DEFAULT = 0,  /* 三处都没设：缺省 */
   THREADING_SWITCH_ENV,          /* 环境变量恰好为 env_value */
   THREADING_SWITCH_FIXED_FILE,   /* 固定路径的关闭文件 */
   THREADING_SWITCH_DLL_FILE,     /* DLL 同目录的关闭文件 */
};

struct ThreadingSwitchSpec {
   const char *name;         /* 日志里的开关名 */
   const char *env;          /* 环境变量名 */
   char env_value;           /* 环境变量恰好是这个字符时离开缺省 */
   const char *fixed_path;   /* 固定路径的关闭文件 */
   const char *dll_name;     /* DLL 同目录的关闭文件名 */
   bool default_on;          /* 三处都没设时开着还是关着 */
};

/* 自由线程与命令列表的开关：缺省开，任一处写 "0" 或文件在场即关。 */
static const ThreadingSwitchSpec THREADING_SWITCH = {
   "threading", D3D10UMD_THREADING_SWITCH_ENV, '0',
   D3D10UMD_THREADING_OFF_SWITCH_PATH, D3D10UMD_THREADING_OFF_SWITCH_NAME, true,
};

/* env_read 是环境变量的原文（没设、空串或超长给 NULL）；fixed_exists 与
 * dll_exists 是两处文件存在且不是目录。前面的一处先命中。 */
inline ThreadingSwitchSource
EvaluateThreadingSwitch(const ThreadingSwitchSpec &spec, const char *env_read,
                        bool fixed_exists, bool dll_exists)
{
   if (env_read != NULL && env_read[0] == spec.env_value &&
       env_read[1] == '\0')
      return THREADING_SWITCH_ENV;
   if (fixed_exists)
      return THREADING_SWITCH_FIXED_FILE;
   if (dll_exists)
      return THREADING_SWITCH_DLL_FILE;
   return THREADING_SWITCH_DEFAULT;
}

/* 任何一处命中都把开关拨到缺省的反面。 */
inline bool
ThreadingSwitchIsOn(const ThreadingSwitchSpec &spec, ThreadingSwitchSource source)
{
   return (source == THREADING_SWITCH_DEFAULT) == spec.default_on;
}

inline const char *
ThreadingSwitchSourceName(ThreadingSwitchSource source)
{
   switch (source) {
   case THREADING_SWITCH_ENV:
      return "env";
   case THREADING_SWITCH_FIXED_FILE:
      return "fixed-file";
   case THREADING_SWITCH_DLL_FILE:
      return "dll-file";
   default:
      return "default";
   }
}

} /* namespace d3d10umd_thread */

/* 读取开关的取值。实现在 Device.cpp：每次调用重读环境变量与两处关闭文件、不
 * 缓存；日志只有进程内第一次那一行，写明命中处与取值，where 是首次调用的调用点
 * 名字。本文件只放判定与描述。 */
bool d3d10umd_threading_enabled(const char *where);

#endif /* D3D10UMD_THREAD_POLICY_H */
