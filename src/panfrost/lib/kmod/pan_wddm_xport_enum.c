/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VRT-LNX-DXG

/*
 * 两段式适配器枚举，KMT 传输（Windows 档）与 dxcore 传输（Linux 来宾档）共用。
 * 两个传输只负责取得 D3DKMTEnumAdapters3 与 D3DKMTEnumAdapters2 的函数指针
 * （KMT 传输经 GetProcAddress 与导入库，dxcore 传输经 dlsym），其余步骤与失败
 * 日志都在这里，两边的行为与日志因此一致。
 *
 * 每一种导出的流程：第一段（sizing）调用的 pAdapters 为 NULL，取适配器个数；
 * 按个数分配数组后，第二段（fill）调用填表。第二段之后 NumAdapters 是实际写入
 * 个数，按 pan_wddm_kmod_enum_size 截掉第一段多算的尾部清零项。
 *
 * 先用 D3DKMTEnumAdapters3，Filter 置 IncludeComputeOnly 与 IncludeDisplayOnly：
 * 计算专用（MCDM）与显示专用适配器不在 D3DKMTEnumAdapters2 的枚举结果里。
 * 该导出不存在、任一段失败或没有给出适配器时，改用 D3DKMTEnumAdapters2。
 * D3DKMTEnumAdapters2 任一段失败或没有给出适配器时，整个枚举失败。
 *
 * 第一段允许的返回值：0、STATUS_BUFFER_TOO_SMALL（0xC0000023）与
 * STATUS_BUFFER_OVERFLOW（0x80000005），三者都按"NumAdapters 已写入"处理。
 * 第二段只接受 0：两段之间适配器增加时，第二段回 STATUS_BUFFER_TOO_SMALL，
 * 按失败处理，不重试。
 *
 * 失败写一行原因：传输名、对象（enum_adapters）、导出名、段（sizing 或
 * fill）、NTSTATUS 与 NumAdapters，以及接下来的处理（改用 EnumAdapters2 或
 * 枚举失败）。同一原因只在第一次写出，其后只计数；计数用原子操作，多个线程
 * 同时枚举时不丢计数、不重复写首行。
 */

#include "pan_wddm_abi.h"

#ifdef PAN_WDDM

#include <stdlib.h>
#include <string.h>

#include "util/log.h"
#include "util/u_atomic.h"

#include "pan_wddm_xport.h"

#define ENUM_STATUS_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023L)
#define ENUM_STATUS_BUFFER_OVERFLOW  ((NTSTATUS)0x80000005L)

/* 失败原因的种类。每种一个计数器：第一次写全文，其后只计数。 */
enum enum_reason {
   ENUM_REASON_E3_SIZING,
   ENUM_REASON_E3_FILL,
   ENUM_REASON_E2_SIZING,
   ENUM_REASON_E2_FILL,
   ENUM_REASON_ALLOC,
   ENUM_REASON_COUNT,
};

static unsigned enum_reason_logs[ENUM_REASON_COUNT];

static bool
enum_sizing_ok(NTSTATUS nt)
{
   return nt == 0 || nt == ENUM_STATUS_BUFFER_TOO_SMALL ||
          nt == ENUM_STATUS_BUFFER_OVERFLOW;
}

static void
enum_log_failure(enum enum_reason reason, const char *xport,
                 const char *export_name, const char *step, NTSTATUS nt,
                 ULONG num_adapters, const char *action)
{
   if (p_atomic_inc_return(&enum_reason_logs[reason]) != 1)
      return;
   mesa_loge("pan_wddm_xport_%s: object=enum_adapters export=%s step=%s "
             "nt=0x%08X num_adapters=%u action=%s; count follows",
             xport, export_name, step, (unsigned)nt, (unsigned)num_adapters,
             action);
}

static D3DKMT_ADAPTERINFO *
enum_alloc(const char *xport, const char *export_name, ULONG count)
{
   D3DKMT_ADAPTERINFO *adapters =
      (D3DKMT_ADAPTERINFO *)calloc(count, sizeof(*adapters));

   if (adapters == NULL &&
       p_atomic_inc_return(&enum_reason_logs[ENUM_REASON_ALLOC]) == 1) {
      mesa_loge("pan_wddm_xport_%s: object=enum_adapters export=%s "
                "field=calloc value=NULL count=%u action=fail; count follows",
                xport, export_name, (unsigned)count);
   }
   return adapters;
}

int
pan_wddm_xport_enum_adapters(const char *xport,
                             pan_wddm_enum_adapters3_fn enum3,
                             pan_wddm_enum_adapters2_fn enum2,
                             D3DKMT_ADAPTERINFO **out_adapters,
                             ULONG *out_count)
{
   D3DKMT_ADAPTERINFO *adapters;
   ULONG count;
   NTSTATUS nt;

   *out_adapters = NULL;
   *out_count = 0;

   if (enum3 != NULL) {
      D3DKMT_ENUMADAPTERS3 e3;

      memset(&e3, 0, sizeof(e3));
      e3.Filter.IncludeComputeOnly = 1;
      e3.Filter.IncludeDisplayOnly = 1;
      nt = enum3(&e3);
      if (!enum_sizing_ok(nt) || e3.NumAdapters == 0) {
         enum_log_failure(ENUM_REASON_E3_SIZING, xport, "D3DKMTEnumAdapters3",
                          "sizing", nt, e3.NumAdapters,
                          "fallback-D3DKMTEnumAdapters2");
      } else {
         count = e3.NumAdapters;
         adapters = enum_alloc(xport, "D3DKMTEnumAdapters3", count);
         if (adapters == NULL)
            return -1;
         e3.pAdapters = adapters;
         nt = enum3(&e3);
         if (nt == 0) {
            *out_adapters = adapters;
            *out_count = pan_wddm_kmod_enum_size(count, e3.NumAdapters);
            return 0;
         }
         free(adapters);
         enum_log_failure(ENUM_REASON_E3_FILL, xport, "D3DKMTEnumAdapters3",
                          "fill", nt, e3.NumAdapters,
                          "fallback-D3DKMTEnumAdapters2");
      }
   }

   D3DKMT_ENUMADAPTERS2 e2;

   memset(&e2, 0, sizeof(e2));
   nt = enum2(&e2);
   if (!enum_sizing_ok(nt) || e2.NumAdapters == 0) {
      enum_log_failure(ENUM_REASON_E2_SIZING, xport, "D3DKMTEnumAdapters2",
                       "sizing", nt, e2.NumAdapters, "fail");
      return -1;
   }
   count = e2.NumAdapters;
   adapters = enum_alloc(xport, "D3DKMTEnumAdapters2", count);
   if (adapters == NULL)
      return -1;
   e2.pAdapters = adapters;
   nt = enum2(&e2);
   if (nt != 0) {
      free(adapters);
      enum_log_failure(ENUM_REASON_E2_FILL, xport, "D3DKMTEnumAdapters2",
                       "fill", nt, e2.NumAdapters, "fail");
      return -1;
   }
   *out_adapters = adapters;
   *out_count = pan_wddm_kmod_enum_size(count, e2.NumAdapters);
   return 0;
}

#endif /* PAN_WDDM */
