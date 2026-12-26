/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 编译器插件的插件对象、日志与两张函数表（模块文档
 * rk3588gpu-win/docs/d3d12/cache/compiler-plugin/）。
 *
 * 插件 DLL 只导出 D3D12OpenCompilerDDI（d3d12_plugin.c）。打开插件建一个插件对象，
 * 记下版本协商的结果与缓存回调表；编译设备在那之后的第一次能力或格式查询时建，
 * 插件对象销毁时拆，打开插件本身不建任何 GPU 环境（ShaderCompilerPlugin.md：插件必须能在没有
 * 适配器的机器上工作）。表类型 0（能力）与 1（编译）由填表入口装进调用方的内存。
 *
 * 日志：插件没有 D3D12 运行时的日志通道，自己写 %TEMP%\d3d12plugin-<进程号>.log。
 * 文件已在时与 d3d12_log.c 同一口径：第一行是本进程的 open 行（进程号与 start=
 * 进程创建时刻都相同，同一进程里插件 DLL 重新装载）才追加，否则（进程号复用）
 * 截断重写。开关与行格式照 d3d12_log.c：环境变量 RK_D3D12_VERBOSE 恰为 "1"，或
 * C:\rock5t\tmp\rk_d3d12_verbose.txt 存在且不是目录时打开详细行；关键行与错误行
 * 始终写。原因行按"同一原因只写第一次，之后只计数"写，汇总行在插件对象销毁时写。
 * 大小上限与余量也照 d3d12_log.c：关键行、详细行与汇总行写到上限（1 MiB，详细
 * 开关打开时 64 MiB）为止，open 行、开关变化行与原因行另有 256 KiB 余量；每行按
 * 当前上限重新判定，打开详细开关后恢复写入（d3d12_log_rules.h 的
 * d3d12_log_cap_decide）。
 * 前端共用的代码（编译设备、能力回答、格式与多重采样）仍经 d3d12_log 写
 * C:\rock5t\tmp\d3d12umd-<进程号>.log，那个目录在编译用的机器上可能不存在。
 *
 * 本接口只给插件内部与单测使用，是 C 接口。
 *
 * 文档：D12-CACH-PLUG
 */

#ifndef D3D12_PLUGIN_H
#define D3D12_PLUGIN_H

#include "d3d12_log.h"
#include "d3d12_plugin_ddi.h"

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_compile_device;

/* 插件 DLL 的唯一导出：建一个插件对象，交出五项函数。运行时的
 * 参数为空或函数表指针为空时返回 E_INVALIDARG 并写原因；对象分配失败时
 * E_OUTOFMEMORY。 */
HRESULT APIENTRY
D3D12OpenCompilerDDI(D3D12DDIARG_COMPILER_OPEN_DDI *pOpenDDIArg);

/* 插件对象的魔数：入口从 D3D12DDI_HCOMPILERDDI.pDrvPrivate 取回指针之后核它，
 * 不是本模块建的对象时写原因并拒绝，不去解引用一个来路不明的指针。 */
#define D3D12_PLUGIN_MAGIC 0x504c5547u /* "PLUG" */

/* 本插件报出的唯一版本（正式头的 D3D12DDI_COMPILER_SUPPORTED_0002，取值与拼法
 * 的核对见 d3d12_plugin_ddi.h）。 */
#define D3D12_PLUGIN_DDI_VERSION D3D12DDI_COMPILER_SUPPORTED_0002

/* 插件对象。逐项的生命期见上面的说明。 */
struct d3d12_plugin {
   unsigned magic;

   /* 版本协商的结果：pfnSetSelectedVersion 成功时记下，0 表示还没选。 */
   UINT64 plugin_ddi_version;
   UINT64 usermode_ddi_version;

   /* 缓存回调表（回调表类型 0）的副本。建编译器对象之前必须已设。 */
   D3D12DDI_COMPILER_CACHE_CALLBACKS cache_callbacks;
   int cache_callbacks_set;

   /* 编译设备：第一次查能力或格式时建。建立失败时记下返回码，此后直接回答同一个
    * 失败，不再重试（云编译机上没有 GPU 时每次重试都白花一次建立与拆的开销）。 */
   int compile_device_tried;
   HRESULT compile_device_error;
   struct d3d12_compile_device *compile_device;

   /* 打开插件时收到的运行时句柄，只进日志与回调参数。 */
   D3D12DDI_HRTCOMPILERDDI hRTCompilerDDI;
};

/* 原因的种类。同一原因只写第一次（带对象、字段与取值），之后只计数，插件对象销毁
 * 时写出计数大于 1 的汇总。新增原因加在末尾，名字表与它逐项对应。 */
enum d3d12_plugin_reason {
   D3D12_PLUGIN_REASON_OPEN_ARGS = 0,
   D3D12_PLUGIN_REASON_OPEN_MEMORY,
   D3D12_PLUGIN_REASON_HANDLE,
   D3D12_PLUGIN_REASON_VERSION_UNKNOWN,
   D3D12_PLUGIN_REASON_VERSION_NOT_SELECTED,
   D3D12_PLUGIN_REASON_TABLE_NULL,
   D3D12_PLUGIN_REASON_TABLE_TYPE,
   D3D12_PLUGIN_REASON_TABLE_SIZE,
   D3D12_PLUGIN_REASON_CALLBACK_NULL,
   D3D12_PLUGIN_REASON_CALLBACK_TYPE,
   D3D12_PLUGIN_REASON_CALLBACK_SIZE,
   D3D12_PLUGIN_REASON_CALLBACK_FUNCS,
   D3D12_PLUGIN_REASON_DEVICE,
   D3D12_PLUGIN_REASON_TARGET_NULL,
   D3D12_PLUGIN_REASON_TARGET_FAMILY,
   D3D12_PLUGIN_REASON_TARGET_ABI,
   D3D12_PLUGIN_REASON_CAPS_NULL,
   D3D12_PLUGIN_REASON_CAPS_TYPE,
   D3D12_PLUGIN_REASON_FAMILY_NULL,
   D3D12_PLUGIN_REASON_FAMILY_INDEX,
   D3D12_PLUGIN_REASON_ABI_COUNT_NULL,
   D3D12_PLUGIN_REASON_ABI_BUFFER_SMALL,
   D3D12_PLUGIN_REASON_VERSION_OUTPUT_NULL,
   D3D12_PLUGIN_REASON_FORMAT_OUTPUT_NULL,
   D3D12_PLUGIN_REASON_COMPILER_ARGS,
   D3D12_PLUGIN_REASON_COMPILER_HANDLE,
   D3D12_PLUGIN_REASON_COMPILER_FAMILY,
   D3D12_PLUGIN_REASON_CACHE_NOT_SET,
   D3D12_PLUGIN_REASON_COMPILER_DEVICE,
   D3D12_PLUGIN_REASON_COMPILE_ARGS,
   D3D12_PLUGIN_REASON_COMPILE_ROUTE,
   D3D12_PLUGIN_REASON_COMPILE_FAILED,
   D3D12_PLUGIN_REASON_COMPILE_SESSION,
   D3D12_PLUGIN_REASON_COMPILE_FLAGS,
   D3D12_PLUGIN_REASON_COMPILE_QUERY,
   D3D12_PLUGIN_REASON_COMPILE_STORE,
   D3D12_PLUGIN_REASON_COMPILE_KEYS,
   D3D12_PLUGIN_REASON_STATE_OBJECT_SIZE,
   D3D12_PLUGIN_REASON_STATE_OBJECT_CREATE,
   D3D12_PLUGIN_REASON_STATE_OBJECT_ADD_SIZE,
   D3D12_PLUGIN_REASON_STATE_OBJECT_ADD,
   D3D12_PLUGIN_REASON_COUNT
};

/* 插件日志 open 行正文的开头，其后依次是进程号与 " start=<进程创建时刻>"
 * （d3d12_log_process_start）。打开日志文件时按它认第一行
 * （d3d12_log_rules.h 的 d3d12_log_head_is_open_of）。 */
#define D3D12_PLUGIN_LOG_OPEN_PREFIX "d3d12plugin log open pid="

/* 日志四入口（d3d12_plugin.c）。前两个是常规行：关键行始终写，详细行只在详细
 * 开关打开时写。第三个按原因种类只写第一次，之后只计数。第四个写计数汇总，没有
 * 计数大于 1 的原因时不写。 */
void d3d12_plugin_log(const char *fmt, ...);
void d3d12_plugin_log_verbose(const char *fmt, ...);
void d3d12_plugin_log_reason(enum d3d12_plugin_reason id, const char *fmt, ...);
void d3d12_plugin_log_summary(void);

/* 从 D3D12DDI_HCOMPILERDDI 取回插件对象并核魔数（d3d12_plugin.c）：不是本模块建的
 * 对象时写一行原因并返回 NULL。能力表的七个入口与编译表的入口都经它取插件对象。 */
struct d3d12_plugin *
d3d12_plugin_from_handle(D3D12DDI_HCOMPILERDDI hCompilerDDI, const char *entry);

/* 第一次需要时建编译设备：建过一次之后直接交出同一个对象；建失败时回答记下的
 * 返回码并写一行原因。p 或 out 为空时返回 E_INVALIDARG。 */
HRESULT
d3d12_plugin_compile_device(struct d3d12_plugin *p,
                            struct d3d12_compile_device **out);

/* 能力表七项（d3d12_plugin_caps.c）。table 不得为空，大小由填表入口核过。 */
void
d3d12_plugin_caps_install(D3D12DDI_COMPILER_CAPABILITIES_FUNCS *table);

/* 编译表九项（plugin/d3d12_plugin_compile.c）。table 不得为空，大小由填表入口核过。 */
void
d3d12_plugin_compiler_install(D3D12DDI_COMPILER_FUNCS *table);

/* 编译器对象的魔数：pfnDestroyCompiler 与 pfnCompilePipelineState 从
 * D3D12DDI_HCOMPILER.pDrvPrivate 取回指针之后核它（这两个入口只收编译器句柄，
 * 插件对象从对象里的指针取）。 */
#define D3D12_PLUGIN_COMPILER_MAGIC 0x4c504d43u /* "CMPL" */

/* 编译器对象：一个对象一台编译设备（PLUG 的"一个编译器对象一台编译设备"，同一
 * 对象不并发使用 [推断]）。对象的私有内存由运行时按 pfnCalcPrivateCompilerSize
 * 的回答给，因此本结构必须能放进那个大小。对象里的插件指针只在运行时按"先拆
 * 编译器对象、后拆插件对象"的次序使用时有效 [推断]。 */
struct d3d12_plugin_compiler {
   unsigned magic;
   struct d3d12_plugin *plugin;
   struct d3d12_compile_device *compile_device;
};

/* 以下四项只供单测（框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md），
 * 驱动代码不使用。sink 设了之后每行交给它，不再写 %TEMP% 下的文件；传 NULL 恢复。
 * reset 关文件、清计数、钩子、两个上限标记、单测上限与单测余量，用例从"第一次
 * 写日志"开始；它也清 sink，所以另外三项要在 reset 之后调用。
 * set_test_cap 设单测上限与余量（字节），各自 0 恢复缺省（1 MiB 或 64 MiB、
 * 256 KiB）；单测上限只在详细开关关闭时生效。expire_recheck 把详细开关的复核
 * 时刻拨到已到期，下一次写日志立即重读开关（第一次写日志时复核时刻被置成
 * 当前）。 */
void
d3d12_plugin_log_set_sink_for_test(d3d12_log_sink_fn sink, void *user);
void
d3d12_plugin_log_reset_for_test(void);
void
d3d12_plugin_log_set_test_cap_for_test(size_t cap, size_t reserve);
void
d3d12_plugin_log_expire_recheck_for_test(void);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_PLUGIN_H */
