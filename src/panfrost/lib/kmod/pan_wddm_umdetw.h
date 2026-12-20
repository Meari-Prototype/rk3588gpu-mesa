/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D12-INTG-ETW、UMC-KMOD-DEV

/*
 * rk3588gpu-win：D3D 用户态驱动的分配日志——provider
 * Microsoft-Windows-D3DUmdLogging 的注册计数、开关回调、全进程登记表、
 * 事件 1/2/3 与 rundown 的接口。
 *
 * 依据： 、（U1）、 第 1、8 条；
 * rk3588gpu-win/docs/kmd/diagnostics/etw/design.md"用户态驱动的分配日志"；
 * 系统规则 rk3588gpu-win/docs/external/d3d-runtime/README.md"用户态驱动的分配日志"。
 *
 * 不 include WDK 头（umdetw.h、umdprovider.h 都不拷进 mesa 树——本驱动要开源），
 * 也不 include SDK 的 evntprov.h：描述符按 umdetw.h 的值自写，负载按
 * umdprovider.h 的六个 EVENT_DATA_DESCRIPTOR 自写，ETW 入口与两个结构按 SDK
 * evntprov.h 的 ABI 誊写（写法同 pan_wddm_xport_d3dddi.c 誊写 D3DDDI 回调表）。
 * 这样 C17 能编、三个架构共用一份，也不把 Evntprov.h 的全局名带进这个 DLL。
 *
 * 这一层只提供登记表与事件。kmod 的分配挂点（建、导入、释放分配时调
 * pan_wddm_umdetw_map / _unmap / _relabel）接在 pan_wddm_kmod.c 的 wddm_bo_alloc /
 * wddm_bo_free / pan_wddm_kmod_bo_import / wddm_bo_set_label；register 与 unregister
 * 由前端在首个适配器打开、最后一个关闭时调（d3d10umd 的 Adapter.cpp、
 * d3d12_adapter.c）。记录本体嵌在 kmod 的 BO 里。
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef _WIN32

#ifdef __cplusplus
extern "C" {
#endif

/*
 * ETW 入口的调用约定：SDK 用 EVNTAPI = __stdcall [SDK: shared/evntprov.h]。
 * x86 上是真 stdcall（AdvAPI32.Lib 里的符号名是 _EventRegister@16 / _EventWrite@20
 * x64 与 arm64 上编译器忽略它。
 */
#define PAN_UMDETW_API __stdcall

/* ------------------------------------------------------------------------
 * provider 与事件描述符的取值
 * ------------------------------------------------------------------------ */

/* provider GUID a688ee40-d8d9-4736-b6f9-6b74935ba3b1
 * [SDK: um/umdetw.h；同一值见 um/umdprovider.h] */
#define PAN_UMDETW_GUID_D1 0xa688ee40u
#define PAN_UMDETW_GUID_D2 0xd8d9u
#define PAN_UMDETW_GUID_D3 0x4736u
#define PAN_UMDETW_GUID_D4 { 0xb6, 0xf9, 0x6b, 0x74, 0x93, 0x5b, 0xa3, 0xb1 }

/* 通道 0x10 [SDK: um/umdetw.h]；通道位 0x8000000000000000
 * [SDK: um/umdetw.h] */
#define PAN_UMDETW_CHANNEL         0x10u
#define PAN_UMDETW_CHANNEL_KEYWORD 0x8000000000000000ull

/* 任务 1 = MapAllocation [SDK: um/umdetw.h] */
#define PAN_UMDETW_TASK_MAP        0x1u

/* 关键字 0x1 = MAPPING_KEYWORD [SDK: um/umdetw.h]。开关回调只看它：
 * 会话的 any 关键字含这一位（或没设关键字）才写真事件。 */
#define PAN_UMDETW_KEYWORD_MAPPING 0x1ull

/* 三个事件共用：关键字 = 通道位 | MAPPING_KEYWORD
 * [SDK: um/umdetw.h；rk3588gpu-win/docs/external/d3d-runtime/README.md"事件"] */
#define PAN_UMDETW_EVENT_KEYWORD \
   (PAN_UMDETW_CHANNEL_KEYWORD | PAN_UMDETW_KEYWORD_MAPPING)

/* 事件号 = EVENT_DESCRIPTOR.Id [SDK: um/umdetw.h] */
#define PAN_UMDETW_EVENT_MAP       0x1u
#define PAN_UMDETW_EVENT_RUNDOWN   0x2u
#define PAN_UMDETW_EVENT_UNMAP     0x3u

/* 事件号对应的 opcode [SDK: um/umdetw.h]：1 Start、3 DC_Start、2 Stop */
#define PAN_UMDETW_OPCODE_START    0x1u
#define PAN_UMDETW_OPCODE_STOP     0x2u
#define PAN_UMDETW_OPCODE_DC_START 0x3u

/* 负载的 Usage 位 [rk3588gpu-win/docs/external/d3d-runtime/README.md"事件"；umdprovider.h]：
 * 位 0 Packed、位 1 Renamed、位 2～15 保留、位 16～31 驱动自用 */
#define PAN_UMDETW_USAGE_PACKED  0x1u
#define PAN_UMDETW_USAGE_RENAMED 0x2u

/* 负载的 Semantic（内部用途）[rk3588gpu-win/docs/external/d3d-runtime/README.md"事件"；
 * umdprovider.h]：0 = D3D 资源，1～4 系统定义，5～0xFFFF 驱动自定 */
#define PAN_UMDETW_SEMANTIC_NONE             0u
#define PAN_UMDETW_SEMANTIC_DMA_BUFFER       1u
#define PAN_UMDETW_SEMANTIC_UPLOAD_STAGING   2u
#define PAN_UMDETW_SEMANTIC_DOWNLOAD_STAGING 3u
#define PAN_UMDETW_SEMANTIC_CONTEXT_SAVE     4u
#define PAN_UMDETW_SEMANTIC_DRIVER_OTHER_MIN 5u
#define PAN_UMDETW_SEMANTIC_DRIVER_OTHER_MAX 0xFFFFu

/* rk3588gpu-win：驱动自定的取值，与 rk3588gpu-win/docs/kmd/diagnostics/etw/design.md
 * "内部分配的用途"表逐行对应（取值范围 5～0xFFFF 由系统规定） */
#define PAN_UMDETW_SEMANTIC_BO_CACHE         5u   /* BO 缓存 */
#define PAN_UMDETW_SEMANTIC_TILER_HEAP       6u   /* tiler 堆 */
#define PAN_UMDETW_SEMANTIC_INTERNAL_OTHER   7u   /* 其它内部（池、临时 BO） */
#define PAN_UMDETW_SEMANTIC_RESOURCE_UNOWNED 8u   /* 资源还没设属主 */

/* 负载总长 [rk3588gpu-win/docs/external/d3d-runtime/README.md"事件"：40 字节紧排] */
#define PAN_UMDETW_PAYLOAD_SIZE 40u

/* ------------------------------------------------------------------------
 * ETW 的 ABI 镜像（只给本模块与单测用；同一 TU 不要再 include evntprov.h，
 * 两边的结构类型名不同，参数类型会对不上）
 * ------------------------------------------------------------------------ */

/* Windows 的 GUID 布局：Data1 u32、Data2 u16、Data3 u16、Data4[8] */
struct pan_umdetw_guid {
   uint32_t d1;
   uint16_t d2;
   uint16_t d3;
   uint8_t d4[8];
};

/* EVENT_DESCRIPTOR 的镜像，七个字段与 SDK 相同 [SDK: shared/evntprov.h] */
struct pan_umdetw_event_desc {
   uint16_t id;
   uint8_t version;
   uint8_t channel;
   uint8_t level;
   uint8_t opcode;
   uint16_t task;
   uint64_t keyword;
};

/* EVENT_DATA_DESCRIPTOR 的镜像，三个字段与 SDK 相同
 * [SDK: shared/evntprov.h] */
struct pan_umdetw_data_desc {
   uint64_t ptr;
   uint32_t size;
   uint32_t reserved;
};

/* 开关回调的签名 = PENABLECALLBACK [SDK: shared/evntprov.h] */
typedef void (PAN_UMDETW_API *pan_umdetw_enable_cb)(
   const struct pan_umdetw_guid *source_id, uint32_t is_enabled, uint8_t level,
   uint64_t match_any_keyword, uint64_t match_all_keyword,
   const void *filter_data, void *callback_context);

/* 开关回调的 is_enabled 取值 [SDK: shared/evntprov.h] */
#define PAN_UMDETW_CONTROL_DISABLE_PROVIDER 0u
#define PAN_UMDETW_CONTROL_ENABLE_PROVIDER  1u
#define PAN_UMDETW_CONTROL_CAPTURE_STATE    2u

/* ETW 入口（advapi32）。签名照 [SDK: shared/evntprov.h、554-558、
 * 676-683]；REGHANDLE 是 8 字节 [同文件:171]。
 *
 * 只给定义 PAN_UMDETW_IMPL 的 TU（实现 .c 与单测）看：公开头要给
 * pan_wddm_kmod.c 用，那个 TU 已经 include <windows.h>，同一 TU 间接拉进
 * evntprov.h 时这三条声明与 SDK 的参数类型不同，会冲突。公开头只留登记表与
 * 注册的接口。 */
#ifdef PAN_UMDETW_IMPL
uint32_t PAN_UMDETW_API
EventRegister(const struct pan_umdetw_guid *provider_id,
              pan_umdetw_enable_cb enable_callback,
              const void *callback_context, uint64_t *reg_handle);

uint32_t PAN_UMDETW_API
EventUnregister(uint64_t reg_handle);

uint32_t PAN_UMDETW_API
EventWrite(uint64_t reg_handle, const struct pan_umdetw_event_desc *event_desc,
           uint32_t data_count, const struct pan_umdetw_data_desc *data);
#endif /* PAN_UMDETW_IMPL */

/* ------------------------------------------------------------------------
 * 登记表
 * ------------------------------------------------------------------------ */

/*
 * 一条登记记录 = 一个现存映射（资源或内部用途占用的一段内核分配）。
 *  把它嵌进 pan_wddm_kmod_bo（每个 BO 一条），记录的生命周期跟着 BO；
 * 本模块只管表与事件，不分配记录。
 *
 * 字段就是负载的六个字段：解除映射与 rundown 都按记录里的值写，保证"解除时
 * 传与建立时相同的参数"[rk3588gpu-win/docs/external/d3d-runtime/README.md"事件"]。链表指针
 * 只在模块的锁里改，调用方不要碰。
 */
struct pan_wddm_umdetw_rec {
   uint64_t h_d3d;   /* D3D 资源句柄（CreateResource 的 hResource）内部分配 0 */
   uint64_t h_dxg;   /* 内核分配句柄（BO 的 WDDM 分配句柄） */
   uint64_t offset;  /* 资源在分配里的起点；本驱动一个 BO 一个分配，恒 0 */
   uint64_t size;    /* 资源在分配里占的字节数 */
   uint32_t usage;   /* PAN_UMDETW_USAGE_* 位 */
   uint32_t semantic;/* PAN_UMDETW_SEMANTIC_* */

   struct pan_wddm_umdetw_rec *next;
   struct pan_wddm_umdetw_rec **pprev;
   bool linked;
};

/*
 * 注册计数（用）0→1 时 EventRegister，1→0 时 EventUnregister。
 * 可以多次嵌套；多余的 unregister 只记一行日志。句柄直接由 ETW 填，注册期间
 * 就到达的开关回调也拿得到它。
 */
void
pan_wddm_umdetw_register(void);

void
pan_wddm_umdetw_unregister(void);

/* 当前注册计数（单测与诊断用） */
uint32_t
pan_wddm_umdetw_register_count(void);

/* provider 是否开着（一个原子标志；关着时写事件的路径只判它） */
bool
pan_wddm_umdetw_enabled(void);

/* 当前现存映射数（单测与诊断用） */
uint32_t
pan_wddm_umdetw_live_count(void);

/*
 * 记录初始化：清零（未登记状态）。嵌进 BO 时在 BO 建好后调一次。
 * 记录没登记时 map/unmap/relabel 里只有 map 生效，unmap/relabel 什么都不做。
 */
void
pan_wddm_umdetw_rec_init(struct pan_wddm_umdetw_rec *rec);

/*
 * 建立映射并打事件 1（provider 没开时只登记、不拼负载）。参数就是负载的六个
 * 字段。只用于新建分配：每段分配建成后调一次，已登记的记录再调会触发 assert
 * （一条记录只能进表一次）。设属主、改标签走 pan_wddm_umdetw_relabel。
 */
void
pan_wddm_umdetw_map(struct pan_wddm_umdetw_rec *rec, uint64_t h_d3d,
                    uint64_t h_dxg, uint64_t offset, uint64_t size,
                    uint32_t usage, uint32_t semantic);

/*
 * 读一条记录的属主（最近一次 map / relabel 报出去的 hD3DAllocation）。没登记
 * 返回 0。改标签时要用它决定 Semantic 恒 0 还是按标签取，所以在登记表的锁里
 * 读——调用方不用自己拿锁。
 */
uint64_t
pan_wddm_umdetw_rec_owner(const struct pan_wddm_umdetw_rec *rec);

/* 解除映射：先按记录里的值打事件 3，再从表里摘掉（释放 BO、销毁资源时调） */
void
pan_wddm_umdetw_unmap(struct pan_wddm_umdetw_rec *rec);

/*
 * 改属主 / Usage / Semantic：三者有变化时打"事件 3（旧值）+ 事件 1（新值）"，
 * 没变化什么都不打（rk3588gpu-win/docs/kmd/diagnostics/etw/design.md"登记表"）。
 * 重命名时调用方把 usage 带上 PAN_UMDETW_USAGE_RENAMED。
 */
void
pan_wddm_umdetw_relabel(struct pan_wddm_umdetw_rec *rec, uint64_t h_d3d,
                        uint32_t usage, uint32_t semantic);

/*
 * rundown：持登记表锁遍历现存记录，每条打一次事件 2。开关回调收到
 * CAPTURE_STATE 时调它，与建删分配互斥——期间既不丢事件也不重复。单测直接调。
 */
void
pan_wddm_umdetw_rundown(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* _WIN32 */
