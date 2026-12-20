/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UmdAdapter.h --
 *    职责：半虚拟化适配器判定、LUID 解析、适配器认领与适配器键注册表开关。
 */
#pragma once

#ifndef D3D10UMD_UMD_ADAPTER_H
#define D3D10UMD_UMD_ADAPTER_H

#include <stddef.h>
#include <stdio.h>

#include "AfbcPrimary.h"
#include "UmdCaps.h"

namespace d3d10umd_policy {

/* ---- 半虚拟化适配器的判定结果（文件头第十七节，单测第 29 节） -------------
 * 选中的本 GPU 适配器的 D3DKMT_ADAPTERTYPE（KMTQAITYPE_ADAPTERTYPE）的
 * Paravirtualized 位，由下面的 PvAdapterStateFor 从选择结果算出。没选中或类型
 * 查询没成功时按"不是半虚拟化"处理（PV_ADAPTER_UNKNOWN）：放行表里用户态要发的
 * 六个 Escape 全放行，来宾里没有要跳过的路径，认错只影响日志。按 SDK 的位字段
 * 取位，本文件不写死位号——位字段只有编译带 SDK 头的 Adapter.cpp 才有。 */
enum PvAdapterState
{
   PV_ADAPTER_UNKNOWN = 0,   /* 没选中或类型查询没成功：按宿主处理。取 0 是为了让
                                Adapter.cpp 的进程内值（清零的静态量）缺省就是它 */
   PV_ADAPTER_HOST = 1,      /* 类型查询成功，Paravirtualized = 0 */
   PV_ADAPTER_GUEST = 2,     /* 类型查询成功，Paravirtualized = 1 */
};

/* ---- 逐个适配器认本驱动（只取渲染侧；文件头第十七节，
 * 单测第 29 节） -------------------------------------------------------
 * 输入是 Adapter.cpp 从 D3DKMTEnumAdapters2 与两次 KMT 查询收来的值。
 * 判法与 kmod 的 pan_wddm_kmod_adapter_verdict 逐条相同：类型查询成功且
 * IndirectDisplayDevice 置位的一律排除（间接显示设备的私有查询也回 'QKGR'）；
 * 其余按私有查询的应答头认，本驱动回 'QKGR' 时再看渲染位——类型可读、类型值
 * 非 0、RenderSupported=0 的是本 GPU 在来宾里的显示侧，跳过。类型查询失败时
 * 位域不可读，退回只按应答头认（与 kmod 的退回做法一致）。
 * 'QKGR' 是 driver/rk3588gpu_wddm.h §7 的 RKG_QAI_PRIV_MAGIC，Adapter.cpp 用
 * static_assert 对齐；渲染位与显示位由 Adapter.cpp 按 SDK 的位字段取，本文件
 * 不写死位号。 */
static const unsigned PV_ADAPTER_QKGR_MAGIC = 0x514B4752u;   /* 'QKGR' */

struct PvAdapterEntry
{
   unsigned luid_high;
   unsigned luid_low;
   unsigned sources;          /* D3DKMT_ADAPTERINFO.NumOfSources */
   long type_nt;              /* KMTQAITYPE_ADAPTERTYPE 的返回码，0 = 成功 */
   unsigned type_value;       /* D3DKMT_ADAPTERTYPE.Value 原值 */
   bool indirect;             /* D3DKMT_ADAPTERTYPE.IndirectDisplayDevice */
   bool paravirtualized;      /* D3DKMT_ADAPTERTYPE.Paravirtualized */
   bool render_supported;     /* D3DKMT_ADAPTERTYPE.RenderSupported */
   bool display_supported;    /* D3DKMT_ADAPTERTYPE.DisplaySupported */
   long priv_nt;              /* KMTQAITYPE_UMDRIVERPRIVATE 的返回码 */
   unsigned priv_magic;       /* 应答头的 Magic */
};

enum PvAdapterVerdict
{
   PV_ENTRY_NOT_OURS = 0,       /* 没有本驱动的应答头 */
   PV_ENTRY_OURS = 1,           /* 本驱动，不是间接显示设备，也不是显示侧 */
   PV_ENTRY_INDIRECT = 2,       /* 间接显示设备：不看应答头，一律排除 */
   PV_ENTRY_OURS_DISPLAY = 3,   /* 本驱动的显示侧：回 'QKGR' 但 RenderSupported=0 */
};

inline PvAdapterVerdict
ClassifyPvAdapterEntry(const PvAdapterEntry &e)
{
   if (e.type_nt == 0 && e.indirect)
      return PV_ENTRY_INDIRECT;
   if (e.priv_nt == 0 && e.priv_magic == PV_ADAPTER_QKGR_MAGIC) {
      if (e.type_nt == 0 && e.type_value != 0 && !e.render_supported)
         return PV_ENTRY_OURS_DISPLAY;
      return PV_ENTRY_OURS;
   }
   return PV_ENTRY_NOT_OURS;
}

/* ---- D3D9 打开适配器时从私有应答取适配器的 LUID（单测第 29 节） ----------
 * D3D9 的适配器回调给不出 LUID，运行时打开的那台适配器的 LUID 只能由内核驱动在
 * UMDRIVERPRIVATE 的应答里带出：VERSION 子类型的载荷是 struct rkgpu_qai_version
 * （176 字节），LUID 在载荷末尾 8 字节。缓冲给 20 + 176 = 196 字节时内核回整个
 * 结构；载荷不足 176（内核或缓冲是旧的一种，只返回 152 或 168）时没有 LUID；硬件
 * 事实的 flags 没有 LUID 位时（启动设备之前系统还没给出 LUID）两个字段为 0。
 * 偏移按应答缓冲的字节数写（载荷从 20 起，不按 8 对齐，按字节拷出）；与契约头
 * driver/rk3588gpu_wddm.h 第 7 节、rk3588gpu_uapi.h 第 5 节的对应由 D3D9Adapter.cpp
 * 用 static_assert 核对，本文件不包含契约头。 */
static const unsigned PV_QAI_LUID_REPLY_BYTES = 196u;  /* 20 + RKG_QAI_VERSION_BYTES：VERSION 应答的整缓冲，D3D9 取 LUID 与 OpenAdapter 取 AFBC 报告共用 */
static const unsigned PV_QAI_PAYLOAD_SIZE_AT = 12u;    /* RKG_QAI_PRIV_HDR.PayloadSize */
static const unsigned PV_QAI_PAYLOAD_LUID = 176u;      /* RKG_QAI_VERSION_BYTES */
static const unsigned PV_QAI_HW_FLAGS_AT = 176u;       /* 20 + 152 + rkgpu_adapter_hw.flags */
static const unsigned PV_QAI_LUID_LOW_AT = 188u;       /* 20 + RKG_QAI_VERSION_LUID_OFFSET */
static const unsigned PV_QAI_LUID_HIGH_AT = 192u;      /* luid_low 之后 4 字节 */
static const unsigned PV_QAI_HW_F_LUID = 0x2u;         /* RKGPU_ADAPTER_HW_F_LUID */

enum PvQaiLuidReason
{
   PV_LUID_OK = 0,
   PV_LUID_NO_CALLBACK = 1,   /* 运行时的适配器回调表里没有 pfnQueryAdapterInfoCb */
   PV_LUID_CALL_FAILED = 2,   /* 回调返回失败 */
   PV_LUID_MAGIC = 3,         /* 应答头不是 'QKGR'：不是本驱动的应答 */
   PV_LUID_SHORT = 4,         /* 载荷不足 176 字节：内核没有带 LUID */
   PV_LUID_NOT_SET = 5,       /* flags 没有 LUID 位：内核还没拿到 LUID */
   PV_LUID_REASON_COUNT
};

struct PvQaiLuid
{
   bool     valid;
   unsigned reason;    /* PvQaiLuidReason */
   unsigned magic;     /* 应答头的 Magic */
   unsigned payload;   /* 应答头的 PayloadSize */
   unsigned flags;     /* 硬件事实的 flags（载荷不足 168 时为 0） */
   unsigned high;      /* LUID 的 HighPart（按无符号写出） */
   unsigned low;       /* LUID 的 LowPart */
};

inline unsigned
PvQaiReadU32(const unsigned char *p)
{
   return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) |
          ((unsigned)p[3] << 24);
}

/* 解析一次 VERSION 子类型的私有应答。hr 是回调的返回值（负数为失败）；reply 是
 * 应答缓冲，size 是它的字节数（不足 PV_QAI_LUID_REPLY_BYTES 时按载荷不足处理）。
 * 判定次序：回调成功、魔数、载荷长度、LUID 位。纯函数。 */
inline PvQaiLuid
ParsePvQaiLuid(long hr, const unsigned char *reply, size_t size)
{
   PvQaiLuid r = { false, PV_LUID_OK, 0u, 0u, 0u, 0u, 0u };

   if (hr < 0 || reply == NULL) {
      r.reason = PV_LUID_CALL_FAILED;
      return r;
   }
   if (size < (size_t)PV_QAI_LUID_REPLY_BYTES) {
      r.reason = PV_LUID_SHORT;
      return r;
   }
   r.magic = PvQaiReadU32(reply);
   r.payload = PvQaiReadU32(reply + PV_QAI_PAYLOAD_SIZE_AT);
   if (r.magic != PV_ADAPTER_QKGR_MAGIC) {
      r.reason = PV_LUID_MAGIC;
      return r;
   }
   if (r.payload >= 168u)
      r.flags = PvQaiReadU32(reply + PV_QAI_HW_FLAGS_AT);
   if (r.payload < PV_QAI_PAYLOAD_LUID) {
      r.reason = PV_LUID_SHORT;
      return r;
   }
   if ((r.flags & PV_QAI_HW_F_LUID) == 0u) {
      r.reason = PV_LUID_NOT_SET;
      return r;
   }
   r.low = PvQaiReadU32(reply + PV_QAI_LUID_LOW_AT);
   r.high = PvQaiReadU32(reply + PV_QAI_LUID_HIGH_AT);
   r.valid = true;
   r.reason = PV_LUID_OK;
   return r;
}

inline const char *
PvQaiLuidReasonName(unsigned reason)
{
   switch (reason) {
   case PV_LUID_OK:          return "ok";
   case PV_LUID_NO_CALLBACK: return "no-callback";
   case PV_LUID_CALL_FAILED: return "call-failed";
   case PV_LUID_MAGIC:       return "not-qkgr";
   case PV_LUID_SHORT:       return "no-luid-in-payload";
   case PV_LUID_NOT_SET:     return "luid-flag-clear";
   default:                  return "unknown";
   }
}

/* 选法：按枚举顺序取第一个渲染侧的本驱动适配器（显示侧与间接显示设备都不选，
 * 后面还有渲染侧时继续找）。取到后它自己的两位就是答案。
 * type_nt 非 0 时位域不可读：仍按应答头选中（与 kmod 的退回做法一致），
 * 但 Paravirtualized 未知，按宿主处理。 */
struct PvAdapterSelection
{
   bool found;
   unsigned index;
   unsigned count;
   bool type_ok;
   bool paravirtualized;
};

inline PvAdapterSelection
SelectPvAdapter(const PvAdapterEntry *entries, unsigned count)
{
   PvAdapterSelection s = {false, 0, count, false, false};

   if (!entries)
      return s;
   for (unsigned i = 0; i < count; i++) {
      if (ClassifyPvAdapterEntry(entries[i]) == PV_ENTRY_OURS) {
         s.found = true;
         s.index = i;
         s.type_ok = entries[i].type_nt == 0;
         s.paravirtualized = entries[i].type_nt == 0 && entries[i].paravirtualized;
         break;
      }
   }
   return s;
}

inline PvAdapterState
PvAdapterStateFor(const PvAdapterSelection &s)
{
   if (!s.found || !s.type_ok)
      return PV_ADAPTER_UNKNOWN;
   return s.paravirtualized ? PV_ADAPTER_GUEST : PV_ADAPTER_HOST;
}

/* 枚举里一个适配器的一行。type 后面先写 render/display 两位，再写 verdict 与
 * 原因：上板按 LUID 与 verdict 找"选中了哪一个、另外几个为什么没选"，按两位
 * 核对判定用的是哪条规则。类型查询失败时两位不可读，写 render=? display=?。 */
inline int
PvAdapterEntryLogText(char *buf, size_t len, unsigned index, const PvAdapterEntry &e)
{
   const unsigned long type_nt = (unsigned long)e.type_nt;
   const unsigned long priv_nt = (unsigned long)e.priv_nt;
   const char *render = e.type_nt == 0 ? (e.render_supported ? "1" : "0") : "?";
   const char *display = e.type_nt == 0 ? (e.display_supported ? "1" : "0") : "?";

   switch (ClassifyPvAdapterEntry(e)) {
   case PV_ENTRY_INDIRECT:
      return snprintf(buf, len, "pv adapter scan: [%u] luid=%08x:%08x sources=%u "
                      "type=0x%08x render=%s display=%s verdict=indirect display device "
                      "(IndirectDisplayDevice=1); the private reply is not trusted",
                      index, e.luid_high, e.luid_low, e.sources, e.type_value,
                      render, display);
   case PV_ENTRY_OURS_DISPLAY:
      return snprintf(buf, len, "pv adapter scan: [%u] luid=%08x:%08x sources=%u "
                      "type=0x%08x render=%s display=%s verdict=not ours (display side "
                      "of our driver: 'QKGR' reply, RenderSupported=0); skipped, only a "
                      "render-capable adapter of ours is used",
                      index, e.luid_high, e.luid_low, e.sources, e.type_value,
                      render, display);
   case PV_ENTRY_OURS:
      if (e.type_nt != 0) {
         return snprintf(buf, len, "pv adapter scan: [%u] luid=%08x:%08x sources=%u "
                         "type query failed (nt=0x%08lx) render=? display=? "
                         "verdict=ours ('QKGR' reply); "
                         "the Paravirtualized bit is unknown",
                         index, e.luid_high, e.luid_low, e.sources, type_nt);
      }
      return snprintf(buf, len, "pv adapter scan: [%u] luid=%08x:%08x sources=%u "
                      "type=0x%08x render=%s display=%s verdict=ours ('QKGR' reply)",
                      index, e.luid_high, e.luid_low, e.sources, e.type_value,
                      render, display);
   default:
      if (e.priv_nt != 0) {
         return snprintf(buf, len, "pv adapter scan: [%u] luid=%08x:%08x sources=%u "
                         "type=0x%08x render=%s display=%s verdict=not ours (private "
                         "query failed, nt=0x%08lx)", index, e.luid_high, e.luid_low,
                         e.sources, e.type_value, render, display, priv_nt);
      }
      return snprintf(buf, len, "pv adapter scan: [%u] luid=%08x:%08x sources=%u "
                      "type=0x%08x render=%s display=%s verdict=not ours (reply magic "
                      "0x%08x, not 'QKGR')",
                      index, e.luid_high, e.luid_low, e.sources, e.type_value,
                      render, display, e.priv_magic);
   }
}

/* 最终选了哪个的一行。上板判据认开头的 "pv adapter: 0" / "pv adapter: 1"；
 * 后面写选中的下标、LUID、渲染位与依据。没选中时写枚举个数与原因。 */
inline int
PvAdapterPickLogText(char *buf, size_t len, PvAdapterState state,
                     const PvAdapterSelection &s, const PvAdapterEntry *entries,
                     const char *why)
{
   const PvAdapterEntry *e = entries != NULL && s.found ? &entries[s.index] : NULL;

   if (state == PV_ADAPTER_GUEST && e != NULL) {
      return snprintf(buf, len, "pv adapter: 1 (selected adapter %u of %u, "
                      "luid=%08x:%08x, render=%u display=%u, Paravirtualized bit set, "
                      "KMTQAITYPE_ADAPTERTYPE Value=0x%08x): this process runs in "
                      "a virtual machine", s.index, s.count, e->luid_high,
                      e->luid_low, (unsigned)e->render_supported,
                      (unsigned)e->display_supported, e->type_value);
   }
   if (state == PV_ADAPTER_HOST && e != NULL) {
      return snprintf(buf, len, "pv adapter: 0 (selected adapter %u of %u, "
                      "luid=%08x:%08x, render=%u display=%u, Paravirtualized bit clear, "
                      "KMTQAITYPE_ADAPTERTYPE Value=0x%08x)", s.index, s.count,
                      e->luid_high, e->luid_low, (unsigned)e->render_supported,
                      (unsigned)e->display_supported, e->type_value);
   }
   if (e != NULL) {
      /* 选中项的 type_nt 只在类型查询失败时非 0；调用方（Adapter.cpp）只在
       * 枚举失败时填 why，所以空串时用这一项的返回码补，日志不留
       * "no reason recorded"。 */
      char nt_why[32];

      if (why == NULL || why[0] == '\0') {
         snprintf(nt_why, sizeof nt_why, "nt=0x%08lx", (unsigned long)e->type_nt);
         why = nt_why;
      }
      return snprintf(buf, len, "pv adapter: 0 (selected adapter %u of %u, "
                      "luid=%08x:%08x, by the 'QKGR' reply; the adapter type "
                      "query failed: %s; treating this adapter as not "
                      "paravirtualized)", s.index, s.count, e->luid_high,
                      e->luid_low, why);
   }
   return snprintf(buf, len, "pv adapter: 0 (none of %u adapters is a render-capable "
                   "adapter of ours%s); treating this adapter as not paravirtualized",
                   s.count, why != NULL && why[0] != '\0' ? why : "");
}

/* 枚举本身失败（缺 gdi32 导出、枚举返回错、内存不够）时的一行。 */
inline int
PvAdapterScanFailLogText(char *buf, size_t len, const char *why)
{
   return snprintf(buf, len, "pv adapter: 0 (adapter scan failed: %s); treating "
                   "this adapter as not paravirtualized",
                   why != NULL && why[0] != '\0' ? why : "no reason recorded");
}

/* ---- 开关的适配器键来源：适配器键里的 REG_DWORD（文件头第十八节，
 * 单测第 30 节） ----------------------------------------------------------
 * 输入是这次注册表查询的请求与回执：查询的两种类型号、回调在不在、调用的
 * HRESULT、回执的 Status / OutputValueSize / OutputDword。两个枚举号在这里写死
 * 是为了让本文件不引 SDK 头（单测不带 WDK）；取值由 Adapter.cpp 用
 * static_assert 对齐 SDK。判定只看"适配器键 + 注册表查询"这一种请求：
 * 别的键、别的查询类型都是程序写错，按没设处理并写原因。 */
static const unsigned QUERY_REG_TYPE_SERVICEKEY = 0u;
static const unsigned QUERY_REG_TYPE_ADAPTERKEY = 1u;
static const unsigned QUERY_REG_TYPE_DRIVERSTOREPATH = 2u;
static const unsigned QUERY_REG_TYPE_DRIVERIMAGEPATH = 3u;

static const unsigned QUERY_ADAPTER_TYPE_DRIVERPRIVATE = 0u;
static const unsigned QUERY_ADAPTER_TYPE_REGISTRY = 1u;
static const unsigned QUERY_ADAPTER_TYPE_APPBLOB = 2u;

/* D3DDDI_QUERYREGISTRY_STATUS。值比请求的 4 字节长时返回 BUFFER_OVERFLOW，
 * OutputValueSize 写需要的字节数；值不存在或类型与请求不符时返回 FAIL。 */
static const unsigned QUERY_REG_STATUS_SUCCESS = 0u;
static const unsigned QUERY_REG_STATUS_BUFFER_OVERFLOW = 1u;
static const unsigned QUERY_REG_STATUS_FAIL = 2u;

/* 读的结果：state 只有"没设 / 开 / 关"三种，why 说明是哪一种原因。 */
enum RegSwitchState
{
   REG_SWITCH_UNSET = 0,   /* 没读到值：按没设处理。取 0 是为了让清零分配的适配器
                              记录（Adapter::fl100_registry）缺省就是它 */
   REG_SWITCH_ON = 1,      /* 读到 REG_DWORD = 1 */
   REG_SWITCH_OFF = 2,     /* 读到 REG_DWORD，取值不是 1 */
};

enum RegSwitchWhy
{
   REG_SWITCH_WHY_NOT_READ = 0,   /* 还没读（适配器记录的缺省） */
   REG_SWITCH_WHY_VALUE_ON = 1,   /* 值 = 1 */
   REG_SWITCH_WHY_VALUE_OTHER = 2,/* 值不是 1 */
   REG_SWITCH_WHY_NO_CALLBACK = 3,/* 运行时没给 pfnQueryAdapterInfoCb2 */
   REG_SWITCH_WHY_CALL_FAILED = 4,/* 回调自己回失败 */
   REG_SWITCH_WHY_WRONG_QUERY = 5,/* 请求不是"适配器键 + 注册表查询" */
   REG_SWITCH_WHY_NOT_FOUND = 6,  /* 值不存在，或系统报它与 REG_DWORD 不符 */
   REG_SWITCH_WHY_NOT_DWORD = 7,  /* 值不是 4 字节 */
   REG_SWITCH_WHY_STATUS = 8,     /* Status 是 SDK 之外的取值 */
   REG_SWITCH_WHY_INVALID_HANDLE = 9,  /* OpenAdapter 时返回 INVALIDHANDLE：值不存在或此时
                                          读不到，打开返回后再读一次 */
   REG_SWITCH_WHY_NO_VALUE_HANDLE = 10,/* 打开返回后再查仍是 INVALIDHANDLE：键里没这个值 */
};

struct RegSwitchRead
{
   unsigned state;   /* RegSwitchState */
   unsigned why;     /* RegSwitchWhy */
   unsigned size;    /* 回执的 OutputValueSize（字节） */
   unsigned dword;   /* 回执的 OutputDword，只在读到 4 字节时有意义 */
   unsigned status;  /* 回执的 D3DDDI_QUERYREGISTRY_STATUS */
   unsigned hr;      /* 回调的 HRESULT 原值 */
};

/* 一次注册表查询的请求与回执。Adapter.cpp 按实际送出的值与收到的回执填。 */
struct RegSwitchQuery
{
   unsigned query_type;          /* D3DDDI_QUERYREGISTRY_TYPE */
   unsigned adapter_query_type;  /* D3DDDI_QUERYADAPTERTYPE */
   bool cb_present;              /* 运行时的回调表里有没有 pfnQueryAdapterInfoCb2 */
   bool after_open;              /* true = OpenAdapter 返回后的重读 */
   long cb_hr;                   /* 调用的 HRESULT；没调用时给 0 */
   unsigned status;              /* D3DDDI_QUERYREGISTRY_STATUS */
   unsigned size;                /* OutputValueSize */
   unsigned dword;               /* OutputDword */
};

inline RegSwitchRead
ParseAdapterRegistrySwitch(const RegSwitchQuery &q)
{
   RegSwitchRead r;

   r.state = REG_SWITCH_UNSET;
   r.size = q.size;
   r.dword = q.dword;
   r.status = q.status;
   r.hr = (unsigned)q.cb_hr;
   /* 次序：没回调 → 调用失败 → 请求不是我们要的那一种 → 回执的状态。回调缺失
    * 与调用失败时回执里的 Status 是调用方 memset 的 0，不能拿来判。 */
   if (!q.cb_present) {
      r.why = REG_SWITCH_WHY_NO_CALLBACK;
      return r;
   }
   if (((unsigned)q.cb_hr & 0x80000000u) != 0) {
      /* 0x88760873 = D3DDDIERR_INVALIDHANDLE [SDK: um/d3dumddi.h]。D3D11 运行时
       * （d3d11.dll 的 CUMDAdapter::NTStatusToHResult）把内核查询的几种失败换成这
       * 一个码交给驱动，其中有 STATUS_OBJECT_NAME_NOT_FOUND（0xC0000034，适配器键里
       * 没有这个值）与 STATUS_INVALID_HANDLE（0xC0000008）[SDK: shared/ntstatus.h]。
       * 内核的注册表查询带 RTL_QUERY_REGISTRY_REQUIRED，值不存在时就回
       * 0xC0000034。驱动只看得到换算后的码，分不出是哪一种：
       *   - 开发板实测（值不存在）：探针进程打开适配器期间有一条 D3D11 JournalEntry
       *     Code=0xC0000034 Message=QueryAdapterInfo，按时刻对上打开期间这一次读
       *     [推断]；
       *   - 开发板实测（值设为 1）：进程第一次打开适配器同样收到 0x88760873，同一进程
       *     后一次打开读到 =1，那一次的内核原码没有记录。
       * 所以打开期间收到它记 INVALID_HANDLE（日志写 not read 与两种换算），等
       * GetSupportedVersions 在打开返回后再读一次；那一次仍是它时记 NO_VALUE_HANDLE
       * （日志写 not set）：值存在时打开返回后的查询回成功（开发板实测）。 */
      if ((unsigned)q.cb_hr == 0x88760873u)
         r.why = q.after_open ? REG_SWITCH_WHY_NO_VALUE_HANDLE
                              : REG_SWITCH_WHY_INVALID_HANDLE;
      else
         r.why = REG_SWITCH_WHY_CALL_FAILED;
      return r;
   }
   if (q.adapter_query_type != QUERY_ADAPTER_TYPE_REGISTRY ||
       q.query_type != QUERY_REG_TYPE_ADAPTERKEY) {
      r.why = REG_SWITCH_WHY_WRONG_QUERY;
      return r;
   }
   if (q.status == QUERY_REG_STATUS_SUCCESS && q.size == 4) {
      if (q.dword == 1) {
         r.state = REG_SWITCH_ON;
         r.why = REG_SWITCH_WHY_VALUE_ON;
      } else {
         r.state = REG_SWITCH_OFF;
         r.why = REG_SWITCH_WHY_VALUE_OTHER;
      }
      return r;
   }
   if (q.status == QUERY_REG_STATUS_SUCCESS || q.status == QUERY_REG_STATUS_BUFFER_OVERFLOW) {
      /* 长度不是 4：这个值不是 REG_DWORD。类型不对也只有这一个信号——回执只给
       * 字节数，不给注册表类型。 */
      r.why = REG_SWITCH_WHY_NOT_DWORD;
      return r;
   }
   if (q.status == QUERY_REG_STATUS_FAIL) {
      r.why = REG_SWITCH_WHY_NOT_FOUND;
      return r;
   }
   r.why = REG_SWITCH_WHY_STATUS;
   return r;
}

/* 这一次读的日志文本（OpenAdapter 每次写一行）。开头固定 "reg switch
 * <值名>"，上板按它找这一行；没设时写原因，后面的判定回到旧文件来源。
 * 返回写进 buf 的长度（不含结尾 0）；buf 不够时按 snprintf 截断。 */
inline int
RegSwitchLogText(char *buf, size_t len, const RegSwitchRead &r)
{
   switch (r.why) {
   case REG_SWITCH_WHY_VALUE_ON:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      "=1 (adapter key, REG_DWORD): report the D3D10.0 DDI only");
   case REG_SWITCH_WHY_VALUE_OTHER:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      "=%u (adapter key, REG_DWORD): no fallback requested", r.dword);
   case REG_SWITCH_WHY_NO_CALLBACK:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      ": not read (the runtime gave no pfnQueryAdapterInfoCb2, DDI "
                      "older than WDDM 2.4); the three file sources decide");
   case REG_SWITCH_WHY_CALL_FAILED:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      ": not read (pfnQueryAdapterInfoCb2 returned 0x%08x); the "
                      "three file sources decide", r.hr);
   case REG_SWITCH_WHY_INVALID_HANDLE:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      ": not read (pfnQueryAdapterInfoCb2 returned 0x88760873, "
                      "D3DDDIERR_INVALIDHANDLE: the D3D11 runtime's code for "
                      "STATUS_OBJECT_NAME_NOT_FOUND 0xC0000034, no such value in the "
                      "adapter key, and for STATUS_INVALID_HANDLE 0xC0000008, see its "
                      "QueryAdapterInfo journal entry); the three file sources "
                      "decide, read again after OpenAdapter returns");
   case REG_SWITCH_WHY_NO_VALUE_HANDLE:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      ": not set (pfnQueryAdapterInfoCb2 returned 0x88760873, "
                      "D3DDDIERR_INVALIDHANDLE, again after OpenAdapter returned: "
                      "the D3D11 runtime's code for STATUS_OBJECT_NAME_NOT_FOUND "
                      "0xC0000034, no such value in the adapter key); the three file "
                      "sources decide");
   case REG_SWITCH_WHY_WRONG_QUERY:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      ": not read (the query asked for another key or another query "
                      "type); the three file sources decide");
   case REG_SWITCH_WHY_NOT_FOUND:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      ": not set (the adapter key has no such value, or the runtime "
                      "reports its type as not REG_DWORD); the three file sources "
                      "decide");
   case REG_SWITCH_WHY_NOT_DWORD:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      ": not set (the value is not a 4-byte REG_DWORD: %u bytes); "
                      "the three file sources decide", r.size);
   case REG_SWITCH_WHY_STATUS:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      ": not set (unexpected registry query status %u); the three "
                      "file sources decide", r.status);
   default:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      ": not read yet; the three file sources decide");
   }
}

} /* namespace d3d10umd_policy */

/* ---- 半虚拟化适配器的识别（Adapter.cpp 定义） -----------------------------
 * 最近一次 OpenAdapter 查到的结果（PvAdapterState），按进程记一个值、互锁读写：
 * 半虚拟化是这个 Windows 实例的属性，一个进程里的适配器都来自同一台机器。
 * UmdPolicy_test.cpp 不引用这个入口。开关的适配器键来源（REG_DWORD）
 * 不在这里：读到的值存在适配器上（State.h 的 Adapter::fl100_registry），开关链
 *（X3Smoke.h）经参数收它。 */
unsigned d3d10umd_adapter_pv(void);

/* ---- 内核对 AFBC 扫描能力的报告（Adapter.cpp 定义） ------------------------
 * 最近一次 OpenAdapter 从 UMDRIVERPRIVATE 的 VERSION 应答读到的打包值：bit 40 =
 * qai_ok（应答认出是本驱动的 'QKGR' 应答），bit 39..32 = 应答头的 PayloadSize，
 * bit 31..0 = 硬件事实的 hw.flags。适配器私有的报告按进程记一份：一个进程里的
 * 适配器来自同一台机器；再次打开适配器时覆盖（重启 GPU 设备后 dwm 重开适配器，
 * 内核的答案跟着桌面窗口更新）。没人打开过适配器时全 0（qai_ok = 0，按内核没有
 * 报告处理）。读的人把整个值交 AfbcPrimaryWanted 拆（拆法在同一份：Resource.cpp）。
 * UmdPolicy_test.cpp 不引用这个入口。 */
unsigned long long d3d10umd_adapter_afbc_qai(void);

#endif /* D3D10UMD_UMD_ADAPTER_H */
