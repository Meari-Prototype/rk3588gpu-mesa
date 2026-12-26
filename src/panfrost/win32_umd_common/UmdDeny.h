/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UmdDeny.h --
 *    职责：拒绝名单、日志口径与每进程开关判定。
 *    D3D10/11 前端（经 d3d10umd 的 UmdDeny.h 转发头与 UmdPolicy.h）与 D3D12 前端
 *    （src/panfrost/d3d12/d3d12_policy.cpp）共用；只依赖标准头与同目录的
 *    UmdSwitch.h。C++ 专用（命名空间 d3d10umd_policy）。
 * 文档：D3D
 */
#pragma once

#ifndef WIN32_UMD_COMMON_UMD_DENY_H
#define WIN32_UMD_COMMON_UMD_DENY_H

#include <stddef.h>

#include "UmdSwitch.h"

namespace d3d10umd_policy {

/* 开关文件路径 */
#define D3D10UMD_OFF_SWITCH_PATH "C:\\rock5t\\rk_umd_off.txt"
#define D3D10UMD_VERBOSE_SWITCH_PATH "C:\\rock5t\\tmp\\rk_umd_verbose.txt"
/* 关键行逐行落盘的开关：环境变量恰为 "each"，或这个文件存在 */
#define D3D10UMD_LOG_FLUSH_SWITCH_ENV "RK_UMD_LOG_FLUSH"
#define D3D10UMD_LOG_FLUSH_EACH_PATH "C:\\rock5t\\tmp\\rk_umd_log_flush_each.txt"
#define D3D10UMD_OFF_SWITCH_NAME "rk_umd_off.txt"

/* ---- 拒绝名单（缺省放行） ------------------------ */

/* 拒绝结果的来源（REFUSE 行的 deny: 串）。次序 = EvaluateDeny 报来源的先后：
 * 环境变量先判；新名单先于旧名单。 */
enum DenySource {
   DENY_SRC_NONE = 0,
   DENY_SRC_ENV,          /* 环境变量 RK_UMD_DENY */
   DENY_SRC_FILE,         /* DLL 同目录 rk_umd_deny.txt */
   DENY_SRC_LEGACY_ENV,   /* 旧环境变量 RK_UMD_ALLOW 里的 `!name` / `!*` */
   DENY_SRC_LEGACY_FILE,  /* 旧文件 rk_umd_allow.txt 里的 `!name` / `!*` */
   DENY_SRC_SWITCH,       /* 总开关（RK_UMD_OFF=1 / rk_umd_off.txt） */
};

enum DenyReason {
   DENY_OK_DEFAULT = 0,   /* 都没命中：放行（缺省放行） */
   DENY_ALL,              /* 拒绝名单里有 `*`：拒绝所有进程，包括 dwm（停用开关） */
   DENY_BY_NAME,          /* 拒绝名单里有该进程名 */
   DENY_KILL_SWITCH,      /* 总开关（环境变量 / 开关文件） */
};

struct DenyResult {
   bool accept;
   DenyReason reason;
   DenySource source;     /* 拒绝时命中的来源；放行为 DENY_SRC_NONE */
};

/* REFUSE 行的 deny: 串（DENY_SRC_NONE 不是来源，占位让 -Wswitch 替新枚举把关） */
inline const char *
DenySourceName(DenySource s)
{
   switch (s) {
   case DENY_SRC_NONE: break;
   case DENY_SRC_ENV: return "env";
   case DENY_SRC_FILE: return "file";
   case DENY_SRC_LEGACY_ENV: return "legacy-env";
   case DENY_SRC_LEGACY_FILE: return "legacy-file";
   case DENY_SRC_SWITCH: return "switch";
   }
   return "?";
}

/* ASCII 不区分大小写比较 [b, b+blen) 与 NUL 结尾的 s */
inline bool
NameEq(const char *b, size_t blen, const char *s)
{
   size_t i = 0;
   for (; i < blen; i++) {
      char x = b[i], y = s[i];
      if (y == '\0')
         return false;
      if (x >= 'A' && x <= 'Z')
         x = (char)(x - 'A' + 'a');
      if (y >= 'A' && y <= 'Z')
         y = (char)(y - 'A' + 'a');
      if (x != y)
         return false;
   }
   return s[i] == '\0';
}

struct ListScan {
   bool deny_all;     /* 有 `!*`（带 '!' 的通配条目） */
   bool deny_name;    /* 有 `!<base>` */
   bool allow_name;   /* 有 `<base>` */
   bool wildcard;     /* 有 `*` */
   unsigned items;    /* 有效条目数（注释 / 空条目不计；日志用） */
   unsigned allow_items;  /* 其中不带 '!' 的条目数（拒绝名单里等同拒绝；旧允许
                           * 名单里是被忽略的放行条目，X3Smoke 报一行用） */
};

/* 扫描一段名单文本（env 或文件原文），base 是进程名。条目的拆分、注释、basename
 * 规则见文件头。deny 位（deny_all / deny_name）只由带 '!' 的条目置；不带 '!' 的
 * 条目置 allow_name / wildcard。拒绝名单里两类都算拒绝（EvaluateDeny 合并），
 * 旧允许名单里只认 deny 位。text 可为 NULL。 */
inline void
ScanList(const char *base, const char *text, ListScan *out)
{
   const char *p = text;

   if (!text)
      return;
   while (*p) {
      /* 一个条目：到 ';' 或换行为止 */
      const char *s = p;
      while (*p && *p != ';' && *p != '\r' && *p != '\n')
         p++;
      const char *e = p;
      const char sep = *p;
      if (*p)
         p++;

      while (s < e && (*s == ' ' || *s == '\t'))
         s++;
      while (e > s && (e[-1] == ' ' || e[-1] == '\t'))
         e--;
      if (s == e)
         continue;
      if (*s == '#') {
         /* 注释：这一行余下的部分都不要（含后面的 ';'） */
         if (sep != '\r' && sep != '\n') {
            while (*p && *p != '\r' && *p != '\n')
               p++;
         }
         continue;
      }

      bool deny = false;
      if (*s == '!') {
         deny = true;
         s++;
         while (s < e && (*s == ' ' || *s == '\t'))
            s++;
         if (s == e)
            continue;
      }

      /* basename：最后一个 '\' 或 '/' 之后 */
      const char *b = s;
      for (const char *q = s; q < e; q++) {
         if (*q == '\\' || *q == '/')
            b = q + 1;
      }
      if (b == e)
         continue;   /* 以分隔符结尾的路径：没有名字 */

      out->items++;
      if (e - b == 1 && *b == '*' && b == s) {
         if (deny)
            out->deny_all = true;
         else {
            out->wildcard = true;
            out->allow_items++;
         }
      } else if (NameEq(b, (size_t)(e - b), base)) {
         if (deny)
            out->deny_name = true;
         else {
            out->allow_name = true;
            out->allow_items++;
         }
      } else if (!deny) {
         out->allow_items++;   /* 别的进程名：旧允许名单里同样是被忽略的放行条目 */
      }
   }
}

/* 拒绝判定（纯逻辑，进单测；系统侧取输入在 X3Smoke.cpp）。deny_env / deny_file
 * 是拒绝名单两处的原文（RK_UMD_DENY / rk_umd_deny.txt，可为 NULL）；legacy_env /
 * legacy_file 是旧允许名单两处的原文（RK_UMD_ALLOW / rk_umd_allow.txt，只认其中
 * 的 `!name` / `!*`，放行条目被忽略）；kill_switch 是总开关的结果；base 是进程
 * exe 的 basename。
 * 次序：总开关 → `*`（拒绝一切，含 dwm）→ 进程名 → 放行。拒绝名单里不带 '!'
 * 的条目与带 '!' 的同效（旧写法沿用）；旧允许名单里只有带 '!' 的条目起作用。
 * 同一步多处命中时来源记先到的那处：env → file → legacy-env → legacy-file。 */
inline DenyResult
EvaluateDeny(const char *base, const char *deny_env, const char *deny_file,
             const char *legacy_env, const char *legacy_file, bool kill_switch)
{
   DenyResult r = { true, DENY_OK_DEFAULT, DENY_SRC_NONE };
   ListScan denv = { false, false, false, false, 0, 0 };
   ListScan dfile = { false, false, false, false, 0, 0 };
   ListScan lenv = { false, false, false, false, 0, 0 };
   ListScan lfile = { false, false, false, false, 0, 0 };

   if (kill_switch) {
      r.accept = false;
      r.reason = DENY_KILL_SWITCH;
      r.source = DENY_SRC_SWITCH;
      return r;
   }
   ScanList(base, deny_env, &denv);
   ScanList(base, deny_file, &dfile);
   ScanList(base, legacy_env, &lenv);
   ScanList(base, legacy_file, &lfile);

   if (denv.deny_all || denv.wildcard) {
      r.accept = false; r.reason = DENY_ALL; r.source = DENY_SRC_ENV;
      return r;
   }
   if (dfile.deny_all || dfile.wildcard) {
      r.accept = false; r.reason = DENY_ALL; r.source = DENY_SRC_FILE;
      return r;
   }
   if (lenv.deny_all) {
      r.accept = false; r.reason = DENY_ALL; r.source = DENY_SRC_LEGACY_ENV;
      return r;
   }
   if (lfile.deny_all) {
      r.accept = false; r.reason = DENY_ALL; r.source = DENY_SRC_LEGACY_FILE;
      return r;
   }
   if (denv.deny_name || denv.allow_name) {
      r.accept = false; r.reason = DENY_BY_NAME; r.source = DENY_SRC_ENV;
      return r;
   }
   if (dfile.deny_name || dfile.allow_name) {
      r.accept = false; r.reason = DENY_BY_NAME; r.source = DENY_SRC_FILE;
      return r;
   }
   if (lenv.deny_name) {
      r.accept = false; r.reason = DENY_BY_NAME; r.source = DENY_SRC_LEGACY_ENV;
      return r;
   }
   if (lfile.deny_name) {
      r.accept = false; r.reason = DENY_BY_NAME; r.source = DENY_SRC_LEGACY_FILE;
      return r;
   }
   return r;   /* 都没命中：放行 */
}

/* 名单文件原文规整，防写文件的工具带 BOM / 用 UTF-16：去掉 UTF-8 BOM；UTF-16LE
 * （FF FE 开头，Windows PowerShell 5 的 Out-File 缺省）窄化成 ASCII，非 ASCII
 * 字符换 '?'。buf 里有 n 个有效字节、容量至少 n + 1；规整后补 NUL，返回新长度。 */
inline size_t
NormalizeFileText(char *buf, size_t n)
{
   const unsigned char *u = (const unsigned char *)buf;

   if (n >= 3 && u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) {
      for (size_t i = 3; i < n; i++)
         buf[i - 3] = buf[i];
      n -= 3;
   } else if (n >= 2 && u[0] == 0xFF && u[1] == 0xFE) {
      size_t w = (n - 2) / 2;
      for (size_t i = 0; i < w; i++) {
         unsigned char lo = u[2 + 2 * i], hi = u[3 + 2 * i];
         buf[i] = (hi == 0 && lo < 0x80) ? (char)lo : '?';
      }
      n = w;
   }
   buf[n] = '\0';
   return n;
}

/* ---- 日志口径 ------------------------------------------------------------ */

static const unsigned long long LOG_CAP_DEFAULT = 1ull << 20;    /* 1 MiB */
static const unsigned long long LOG_CAP_VERBOSE = 64ull << 20;   /* 64 MiB */
static const unsigned LOG_VERBOSE_RECHECK_MS = 5000;

inline unsigned long long
LogCapBytes(bool verbose)
{
   return verbose ? LOG_CAP_VERBOSE : LOG_CAP_DEFAULT;
}

/* 采样口径：第 n 次（从 1 起）调用要不要打：前 3 次全打，之后详细每 60 次、
 * 缺省每 1024 次一次 */
inline bool
SampleHit(unsigned n, bool verbose)
{
   return n <= 3 || (n % (verbose ? 60u : 1024u)) == 0;
}

/* 限频计数器 + 采样：调用点放一个 static unsigned */
inline bool
SampleSlot(unsigned *counter, bool verbose)
{
   return SampleHit(++*counter, verbose);
}

enum CapAction {
   CAP_WRITE,          /* 照写 */
   CAP_WRITE_MARKER,   /* 本行不写，改写一行"到顶"说明（只一次），其后的行丢弃 */
   CAP_DROP,           /* 丢弃 */
};

/* 文件已有 used 字节，要追加 len 字节；cap 是当前上限（开关变了会变），
 * marker_written 是"到顶说明"是否已写过。到点前总是照写（开关打开使上限抬高后
 * 恢复写入）。 */
inline CapAction
CapDecide(unsigned long long used, size_t len, unsigned long long cap,
          bool marker_written)
{
   if (used + len <= cap)
      return CAP_WRITE;
   return marker_written ? CAP_DROP : CAP_WRITE_MARKER;
}

/* 关键行的落盘口径。WriteFile 写进的是系统缓存，由系统定期写回磁盘；
 * FlushFileBuffers 把这个文件缓存着的内容立即写到设备上，"逐次写之后都调用时
 * 效率低" [网页: https://learn.microsoft.com/windows/win32/api/fileapi/nf-fileapi-flushfilebuffers
 * 的 Remarks 第 1、2 段]。D3D11 运行时建设备时逐格式问 CheckFormatSupport、逐
 * （格式、采样数）问 CheckMultisampleQualityLevels，每个（格式）与（格式、2/4/8/16
 * 采样）第一次的答复各写一行关键行（Device.cpp 的 FormatLogFirst）。按 Device.cpp
 * CheckMultisampleQualityLevels 注释记的 85 个格式算，10.1 及以上的设备在进程里
 * 第一次建时约 85 + 85 × 4 = 425 行，逐行落盘就是 425 次同步写盘；这一段正落在
 * 开发板实测 vkCreateSwapchainKHR 第一条链 7.47～15.2 s 的用户态空档里。
 *
 * 缺省口径（KEY_FLUSH_INTERVAL）：距上次落盘满 LOG_KEY_FLUSH_INTERVAL_MS 的关键行
 * 写完即落盘（连同其前留在缓存里的行），不满的只写不刷。彼此相隔超过间隔的零星
 * 关键行与改前一样写完即落盘；成串的行每个间隔最多落盘一次，串尾不满一个间隔
 * 的行等下一次落盘或系统写回，整机蓝屏时可能丢。排查蓝屏时打开逐行落盘
 * （KEY_FLUSH_EACH，开关见 KeyFlushModeFor）。 */
enum KeyFlushMode {
   KEY_FLUSH_INTERVAL = 0,
   KEY_FLUSH_EACH,
};

static const unsigned long long LOG_KEY_FLUSH_INTERVAL_MS = 1000;

/* 这一行关键行写完要不要落盘。flushed_before 为假（本进程还没落盘过）时要；
 * 时刻取 GetTickCount64 的毫秒。时钟倒退（now_ms 小于 last_flush_ms）按到期处理：
 * 宁可多落盘一次，不让后面的行一直不落盘。 */
inline bool
KeyLineFlushDue(KeyFlushMode mode, bool flushed_before,
                unsigned long long now_ms, unsigned long long last_flush_ms)
{
   if (mode == KEY_FLUSH_EACH || !flushed_before || now_ms < last_flush_ms)
      return true;
   return now_ms - last_flush_ms >= LOG_KEY_FLUSH_INTERVAL_MS;
}

/* 逐行落盘的开关：环境变量 RK_UMD_LOG_FLUSH 恰为 "each"（env_value 为 NULL 表示
 * 没设），或开关文件存在且不是目录（file_attrs 是 GetFileAttributesA 的返回值，
 * 按 SwitchAttrsEnabled 判）。别的取值按没设处理，口径不变。 */
inline KeyFlushMode
KeyFlushModeFor(const char *env_value, unsigned long file_attrs)
{
   if (env_value != NULL && env_value[0] == 'e' && env_value[1] == 'a' &&
       env_value[2] == 'c' && env_value[3] == 'h' && env_value[4] == '\0')
      return KEY_FLUSH_EACH;
   return SwitchAttrsEnabled(file_attrs) ? KEY_FLUSH_EACH : KEY_FLUSH_INTERVAL;
}

/* 日志里的口径名（英文：日志经 ssh 传回） */
inline const char *
KeyFlushModeName(KeyFlushMode mode)
{
   switch (mode) {
   case KEY_FLUSH_INTERVAL:
      return "at most once per 1000 ms";
   case KEY_FLUSH_EACH:
      return "after each key line";
   }
   return "unknown";
}

/* 落盘统计行里的估算：本进程到现在的关键行如果逐行落盘，按实测的平均每次
 * 落盘用时要花多少毫秒（key_lines × flush_us / flushes / 1000，四舍五入）。
 * 用来判开发板改口径前的空档是不是逐行落盘：估算值与当时的空档相当即是。
 * 还没落盘过（flushes 为 0）时没有平均值，返回 0。 */
inline unsigned long long
KeyFlushEachEstimateMs(unsigned long long key_lines, unsigned long long flushes,
                       unsigned long long flush_us)
{
   if (flushes == 0)
      return 0;
   return (key_lines * flush_us / flushes + 500) / 1000;
}

/* ---- 每进程读一次的开关 ------------------------------------------------------
 * 合成交换链的回退开关、BitBlt 模型 GPU 交帧的关闭开关与多平面叠加的关闭开关
 * 写法相同：环境变量 → 适配器键的 REG_DWORD → 旧固定路径文件 → DLL 同目录文件，
 * 前面的一处先命中；每进程第一次需要时读一次（DxgiFns.cpp 的 ReadProcessSwitch），
 * 开与关都写一行。这些读取都在打开返回后的呈现/建设备路径上，适配器键读得到。
 * 环境变量只认恰好一个字符的值（例如 "0"；"00"、"0 "、空串都不算），写错的值按
 * 缺省处理，避免把功能悄悄改掉。文件存在且不是目录才算（SwitchAttrsEnabled）。 */
enum SwitchSource {
   SWITCH_SOURCE_DEFAULT = 0,   /* 各处都没设：缺省 */
   SWITCH_SOURCE_ENV,           /* 环境变量恰好是 env_value */
   SWITCH_SOURCE_ADAPTER_KEY,   /* 适配器键里的 REG_DWORD，恰为 1 */
   SWITCH_SOURCE_FIXED_FILE,    /* 旧版本的固定路径文件（恢复手段） */
   SWITCH_SOURCE_DLL_FILE,      /* DLL 同目录的文件 */
};

struct ProcessSwitchSpec {
   const char *name;         /* 日志里的开关名 */
   const char *env;          /* 环境变量名 */
   char env_value;           /* 环境变量恰好是这个字符时离开缺省 */
   const char *fixed_path;   /* 旧版本的固定路径开关文件（只在适配器键没设时读） */
   const wchar_t *reg_name;  /* 适配器键里的 REG_DWORD 值名，恰为 1 时命中 */
   const char *dll_name;     /* DLL 同目录的开关文件名 */
   bool default_on;          /* 各处都没设时开着还是关着 */
};

/* env_read = 环境变量原文（没设、空串或超长给 NULL）；adapter_on = 适配器键里的值恰为 1；
 * fixed_exists / dll_exists = 两处文件存在且不是目录。次序：环境变量 → 适配器键 →
 * 旧版本的固定路径文件 → DLL 同目录文件。适配器键是设置的位置；旧文件排在其后，只作
 * 升级前的设置在升级后继续有效的恢复路径。 */
inline SwitchSource
EvaluateProcessSwitch(const ProcessSwitchSpec &spec, const char *env_read,
                      bool fixed_exists, bool dll_exists, bool adapter_on = false)
{
   if (env_read != NULL && env_read[0] == spec.env_value && env_read[1] == '\0')
      return SWITCH_SOURCE_ENV;
   if (adapter_on)
      return SWITCH_SOURCE_ADAPTER_KEY;
   if (fixed_exists)
      return SWITCH_SOURCE_FIXED_FILE;
   if (dll_exists)
      return SWITCH_SOURCE_DLL_FILE;
   return SWITCH_SOURCE_DEFAULT;
}

/* 任何一处命中都把开关拨到缺省的反面 */
inline bool
ProcessSwitchOn(const ProcessSwitchSpec &spec, SwitchSource source)
{
   return (source == SWITCH_SOURCE_DEFAULT) == spec.default_on;
}

} /* namespace d3d10umd_policy */

#endif /* WIN32_UMD_COMMON_UMD_DENY_H */
