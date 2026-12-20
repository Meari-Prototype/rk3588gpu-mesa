/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 *共享栅栏（建可共享的 monitored fence、按 NT 句柄打开、导出 NT
 * 句柄）的 PC 单测（meson test，仅 x64 host）。
 *
 * 写法照 pan_wddm_kmod_vm_sync_test.c：假传输层记录收到的 D3DKMT 结构、按用例回
 * 给定的 NTSTATUS。本文件直接把 pan_wddm_fence.c 带进 TU——新增的两个 D3DKMT
 * 入口（D3DKMTShareObjects / D3DKMTOpenSyncObjectFromNtHandle2）没有进
 * pan_wddm_xport.h（本次改动范围只到 pan_wddm_fence.*），只能在这里把符号换名
 * 成假函数传入失败返回。换名后 d3dkmthk.h 声明的原型跟着改名，签名仍由编译器核对。
 *
 * 覆盖：
 *   1 老函数 pan_wddm_fence_create 传给 D3DKMT 的结构与改动前逐字相同（整结构
 *     memcmp，期望值按改动前的填法重建：NoGPUAccess=1、不共享）；
 *   2 可共享的建法多 Shared 与 NtSecuritySharing（Flags 0x83，同上整结构
 *     memcmp），失败行写全部入参；假函数按电脑上图形内核实测的规则拒绝无效组合；
 *   3 按 NT 句柄打开：hNtHandle/hDevice/Flags 都对，拿回 CPU 映射读当前值；
 *     建侧不带 NoGPUAccess 的栅栏按 =1 被拒后按 =0 打开一次，两次的标志依次
 *     为 0x80 与 0x0；两次都被拒时原因行写两次的返回码；开发板实测的 D3D12 共享
 *     栅栏按 =1 一次打开；
 *   3f 按名字打开：OpenNtHandleFromName 收到 GENERIC_ALL 与按本会话换成完整对象
 *     路径的 UNICODE_STRING，打开后关掉这次得到的 NT 句柄（打开失败也关；名字打
 *     不开时不打开）；
 *   4 导出：ShareObjects 收到 1 个对象、句柄、GENERIC_ALL、只填 Length 的匿名
 *     对象属性；不可共享的栅栏导出被拒；带安全属性、access 与名字的导出（导出
 *     Win32 信号量用）收到换成完整对象路径的 ObjectName 与 SecurityDescriptor，
 *     Attributes 恒为 0（留存的句柄不可继承）；
 *   5 每个新增的 D3DKMT 调用各传入一次失败返回，核对日志写了对象与返回值；
 *   6 回调传输（D3D 用户态驱动那条路）三项都拒绝，原因只写第一次；CPU 信号的结构：
 *     当前值小于要发的值、且要发的值不大于对象记账的已排队最大值时 Flags 只带
 *     AllowFenceRewind，否则为 0；
 *   6b2 看不到的排队值：不带标志被拒、当前值仍小于要发的值时带标志重发一次；
 *   6b3 已排队的值在受理之前执行又被倒回：登记的等待已到点、受理后的值小于已排队
 *     最大值时补发它，写一行原因；登记失败正常信号、写一行原因；
 *   6b4 不带标志被拒、重发前重读的记账大于要发的值：按 6b3 登记并补发；记账不更大
 *     时不登记；
 *   6b5 不带标志的补发被拒、重读的当前值仍小于已排队最大值：带标志再补发，写原因；
 *   6c GPU 信号的结构：二版结构带 Flags，规则同 CPU 信号；6c2 被拒时同样重发一次；
 *   6e 记账挂在对象上：33 个对象（同一个 CPU 映射）互不串扰，副本共用记账；
 *   7 建、CPU 信号、CPU 等待、GPU 等待、GPU 信号失败时，失败行写调用名、状态码与
 *     传入结构的全部字段（取值用开发板实测的那一组），同一调用点、同一状态码只写
 *     第一次，之后计数。
 *
 * 不在这里运行 fence 页异常的用例（那要 /EHa 单库，pan_wddm_kmod_vm_sync_test.c 有）。
 * 文档：UMC-KMOD-SYNC
 */

#define D3DKMTShareObjects                 test_D3DKMTShareObjects
#define D3DKMTOpenSyncObjectFromNtHandle2  test_D3DKMTOpenSyncObjectFromNtHandle2
/* 按名字打开也换名：记录收到的结构。换名写在 d3dkmthk.h 被解析之前，三个入口的
 * 签名由 SDK 原型核对。**不换 CloseHandle**：pan_wddm_fence.c 的 CPU 等待也关自己
 * 建的等待事件（real CloseHandle 要正常执行），按名字打开是否关掉交回的句柄由
 * 假函数交一个真实的 event 句柄、再用 WaitForSingleObject 核对（见 3f） */
#define D3DKMTOpenSyncObjectNtHandleFromName test_D3DKMTOpenSyncObjectNtHandleFromName

#include "pan_wddm_fence.c"

#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>   /* wcscmp：按名字的用例核对对象名 */

#define FAKE_HDEVICE     0x4321u
#define FAKE_HSYNCOBJECT 0x0777u
#define FAKE_HSYNCOBJECT_SHARED 0x0778u   /* 带 Shared 建出的栅栏，只有它能导出 */
#define FAKE_NT_HANDLE   ((void *)(uintptr_t)0x1111222233334444ull)
/* 建侧不带 NoGPUAccess 的栅栏的 NT 句柄（例如别的组件建的、映射了 GPU 地址的栅栏） */
#define FAKE_NT_HANDLE_GPU ((void *)(uintptr_t)0x1111222233335555ull)
#define FAKE_EXPORTED    ((HANDLE)(uintptr_t)0x5555666677778888ull)
/* 建侧带 GPU 地址的栅栏按 NoGPUAccess=0 打开时回的 GPU 映射 */
#define FAKE_GPU_VA      0x12345000ull

/*
 * 假函数按电脑上的图形内核实测的规则回状态码（探针程序直调 D3DKMT，电脑上五个
 * 适配器结果相同，规则在图形内核里，与显卡无关）：
 *   - 建 monitored fence：Flags 0x80 / 0x83 / 0x03 建成；0x82（NtSecuritySharing
 *     不带 Shared，开发板上失败的那一组）、0x02、0x81 回 STATUS_INVALID_PARAMETER；
 *   - D3DKMTShareObjects：对象属性传 NULL，或栅栏建时没带 Shared，回
 *     STATUS_INVALID_PARAMETER；
 *   - 按 NT 句柄打开：NoGPUAccess 与建侧不一致时回 STATUS_INVALID_PARAMETER。
 */
#define ST_INVALID_PARAMETER ((NTSTATUS)0xC000000D)

static bool
kernel_rejects_create_flags(D3DDDI_SYNCHRONIZATIONOBJECT_FLAGS f)
{
   if (f.NtSecuritySharing && !f.Shared)
      return true;
   if (f.Shared && f.NoGPUAccess && !f.NtSecuritySharing)
      return true;
   return false;
}

/* 按调用序号记录的环（取模），用例只看最近几次 */
#define FAKE_RING 16
#define SIG_RING(i) ((i) % FAKE_RING)

static struct {
   /* 假传输层收到的建/毁/CPU 信号 */
   D3DKMT_CREATESYNCHRONIZATIONOBJECT2 create2;
   unsigned create2_cnt;
   D3DKMT_DESTROYSYNCHRONIZATIONOBJECT destroy;
   unsigned destroy_cnt;
   NTSTATUS create2_nt;
   uint64_t signal_value;

   /* CPU 信号收到的结构（数组首项另抄，结构里只有指针）与要回的状态码 */
   D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU signal_cpu;
   D3DKMT_HANDLE signal_cpu_handle;
   unsigned signal_cpu_cnt;
   NTSTATUS signal_cpu_nt;
   /* 每次 CPU 信号的值与 Flags（按调用序号取模 FAKE_RING 存放，读 SIG_RING） */
   uint64_t signal_cpu_values[16];
   uint32_t signal_cpu_flags[16];
   /* true：按系统规则拒绝不带标志的信号（别处排着更大的值），回 0xC000000D */
   bool signal_cpu_reject_unflagged;
   /* 重放"已排队的值在受理之前执行"：带标志的那次信号先把 fence_mem 写成
    * race_exec（已排队的值执行了，登记过的等待到点时置事件），再写成要发的值
    * （系统倒回）；之后每次成功的信号把 fence_mem 写成要发的值 */
   bool signal_cpu_race;
   uint64_t race_exec;
   bool signal_cpu_writes;
   /* 只拒绝接下来这么多次不带标志的信号（每拒一次减一） */
   unsigned signal_cpu_reject_unflagged_n;
   /* 拒绝时重放"本进程另一个线程刚把更大的值排进了同一根栅栏"：把记账字改成
    * queue_hook_value（只做一次） */
   uint64_t *queue_hook;
   uint64_t queue_hook_value;

   /* CPU 等待登记的异步事件与等待点（补发的登记用） */
   HANDLE wait_cpu_event;
   uint64_t wait_cpu_value;
   unsigned wait_cpu_cnt;

   /* GPU 信号按系统规则拒绝不带标志的信号 */
   bool signal_gpu_reject_unflagged;
   uint32_t signal_gpu_flags[16];

   /* CPU 等待、GPU 等待、GPU 信号要回的状态码 */
   NTSTATUS wait_cpu_nt;
   NTSTATUS wait_gpu_nt;
   NTSTATUS signal_gpu_nt;

   /* GPU 等待收到的结构（旧式栅栏的标量值用例核对 union 的 FenceValue）与
    * 调用时的上下文句柄 */
   D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU wait_gpu_args;
   D3DKMT_HANDLE wait_gpu_handle;
   uint64_t wait_gpu_value;
   uint64_t wait_gpu_hcontext;
   unsigned wait_gpu_cnt;
   unsigned signal_gpu_cnt;
   /* true：union 是旧式栅栏的标量 FenceValue；false：监视栅栏的值数组指针。
    * 两者共用 union，假函数按调用方设的标志决定怎么读 */
   bool signal_gpu_scalar;

   /* GPU 信号收到的二版结构（数组首项与上下文另抄，结构里只有
    * 指针）与调用时的上下文句柄 */
   D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 signal_gpu_args;
   D3DKMT_HANDLE signal_gpu_handle;
   uint64_t signal_gpu_value;
   uint64_t signal_gpu_hcontext;

   /* 假的 D3DKMTOpenSyncObjectFromNtHandle2 */
   D3DKMT_OPENSYNCOBJECTFROMNTHANDLE2 open2;
   unsigned open2_cnt;
   NTSTATUS open2_nt;            /* NoGPUAccess=1 那一次要回的状态码（0 = 按下面的规则） */
   NTSTATUS open2_nt_no_gpu;     /* NoGPUAccess=0 那一次要回的状态码 */
   uint32_t open2_flags_log[8];  /* 每次调用的 Flags.Value（前 8 次） */
   D3DKMT_HANDLE open2_handle;   /* 非 0 时交回它（开发板上的句柄），为 0 时交回
                                  * FAKE_HSYNCOBJECT */

   /* 假的 D3DKMTOpenSyncObjectNtHandleFromName */
   unsigned name_cnt;
   DWORD name_access;
   ULONG name_attrs_length;
   ULONG name_attrs_attributes;
   USHORT name_obj_length;
   USHORT name_obj_max_length;
   wchar_t name_text[64];
   HANDLE name_event;   /* 成功时交回的真实 event 句柄（打开方应关掉它） */
   NTSTATUS name_nt;

   /* 假的 D3DKMTShareObjects */
   unsigned share_cnt;
   UINT share_objects;
   D3DKMT_HANDLE share_handle;
   DWORD share_access;
   const void *share_attrs;
   OBJECT_ATTRIBUTES share_attrs_copy;   /* 指针指向调用方栈上，另抄一份 */
   ULONG share_obj_length;               /* ObjectName->Length（名字导出时有值） */
   wchar_t share_name_text[64];          /* ObjectName->Buffer 的文本副本 */
   const void *share_security;           /* ObjectAttributes.SecurityDescriptor */
   NTSTATUS share_nt;
} fake;

static uint64_t fence_mem;   /* 真内存：建出来的 fence 的 CPU VA */
static uint64_t open_mem;    /* 真内存：打开共享栅栏拿回的 CPU VA */

/* 假 KMT 传输：只填 fence 原语用到的四个入口。
 * 建的那一项在回填出参之后才记录——用例要整结构对，出参也是结构的一部分 */
static NTSTATUS
fake_create_sync2(void *ctx, D3DKMT_CREATESYNCHRONIZATIONOBJECT2 *args)
{
   (void)ctx;
   fake.create2_cnt++;
   if (fake.create2_nt != 0) {
      fake.create2 = *args;   /* 失败时只记入参 */
      return fake.create2_nt;
   }
   if (kernel_rejects_create_flags(args->Info.Flags)) {
      fake.create2 = *args;
      return ST_INVALID_PARAMETER;
   }
   args->hSyncObject = args->Info.Flags.Shared ? FAKE_HSYNCOBJECT_SHARED
                                               : FAKE_HSYNCOBJECT;
   args->Info.MonitoredFence.FenceValueCPUVirtualAddress = &fence_mem;
   args->Info.MonitoredFence.FenceValueGPUVirtualAddress = 0;
   fake.create2 = *args;
   return 0;
}

static NTSTATUS
fake_destroy_sync(void *ctx, D3DKMT_DESTROYSYNCHRONIZATIONOBJECT *args)
{
   (void)ctx;
   fake.destroy = *args;
   fake.destroy_cnt++;
   return 0;
}

static NTSTATUS
fake_signal_cpu(void *ctx, D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU *args)
{
   (void)ctx;
   fake.signal_value = args->FenceValueArray[0];
   fake.signal_cpu = *args;
   fake.signal_cpu_handle = args->ObjectHandleArray[0];
   fake.signal_cpu_values[fake.signal_cpu_cnt % FAKE_RING] = args->FenceValueArray[0];
   fake.signal_cpu_flags[fake.signal_cpu_cnt % FAKE_RING] = args->Flags.Value;
   fake.signal_cpu_cnt++;
   if (fake.signal_cpu_nt != 0)
      return fake.signal_cpu_nt;
   if (fake.signal_cpu_reject_unflagged && !args->Flags.AllowFenceRewind)
      return ST_INVALID_PARAMETER;
   if (fake.signal_cpu_reject_unflagged_n > 0 && !args->Flags.AllowFenceRewind) {
      fake.signal_cpu_reject_unflagged_n--;
      if (fake.queue_hook != NULL) {
         *fake.queue_hook = fake.queue_hook_value;
         fake.queue_hook = NULL;
      }
      return ST_INVALID_PARAMETER;
   }
   if (fake.signal_cpu_race && args->Flags.AllowFenceRewind) {
      fake.signal_cpu_race = false;
      fence_mem = fake.race_exec;
      if (fake.wait_cpu_event != NULL && fence_mem >= fake.wait_cpu_value)
         SetEvent(fake.wait_cpu_event);
   }
   if (fake.signal_cpu_writes)
      fence_mem = args->FenceValueArray[0];
   return 0;
}

static NTSTATUS
fake_wait_cpu(void *ctx, D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *args)
{
   (void)ctx;
   fake.wait_cpu_cnt++;
   fake.wait_cpu_event = args->hAsyncEvent;
   fake.wait_cpu_value = args->ObjectCount ? args->FenceValueArray[0] : 0;
   return fake.wait_cpu_nt;
}

static NTSTATUS
fake_wait_gpu(void *ctx, D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *args,
              uint64_t hcontext)
{
   (void)ctx;
   fake.wait_gpu_args = *args;
   fake.wait_gpu_handle = args->ObjectCount ? args->ObjectHandleArray[0] : 0;
   fake.wait_gpu_value = args->ObjectCount ? args->FenceValue : 0;
   fake.wait_gpu_hcontext = hcontext;
   fake.wait_gpu_cnt++;
   return fake.wait_gpu_nt;
}

static NTSTATUS
fake_signal_gpu(void *ctx, D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args,
                uint64_t hcontext)
{
   (void)ctx;
   fake.signal_gpu_args = *args;
   fake.signal_gpu_handle = args->ObjectCount ? args->ObjectHandleArray[0] : 0;
   fake.signal_gpu_value =
      args->ObjectCount
         ? (fake.signal_gpu_scalar ? fake.signal_gpu_args.FenceValue
                                   : args->MonitoredFenceValueArray[0])
         : 0;
   fake.signal_gpu_hcontext = hcontext;
   fake.signal_gpu_flags[fake.signal_gpu_cnt % FAKE_RING] = args->Flags.Value;
   fake.signal_gpu_cnt++;
   if (fake.signal_gpu_nt != 0)
      return fake.signal_gpu_nt;
   if (fake.signal_gpu_reject_unflagged && !args->Flags.AllowFenceRewind)
      return ST_INVALID_PARAMETER;
   return 0;
}

static const struct pan_wddm_xport fake_xport = {
   .create_synchronization_object2 = fake_create_sync2,
   .destroy_synchronization_object = fake_destroy_sync,
   .signal_synchronization_object_from_cpu = fake_signal_cpu,
   .wait_for_synchronization_object_from_cpu = fake_wait_cpu,
   .wait_for_synchronization_object_from_gpu = fake_wait_gpu,
   .signal_synchronization_object_from_gpu = fake_signal_gpu,
};

/* 换名的 SDK 入口。定义不带 static：换名后 d3dkmthk.h 已按新名给出 extern
 * 声明，签名由编译器核对 */
NTSTATUS APIENTRY
test_D3DKMTOpenSyncObjectFromNtHandle2(D3DKMT_OPENSYNCOBJECTFROMNTHANDLE2 *args)
{
   fake.open2 = *args;
   if (fake.open2_cnt < sizeof(fake.open2_flags_log) / sizeof(fake.open2_flags_log[0]))
      fake.open2_flags_log[fake.open2_cnt] = args->Flags.Value;
   fake.open2_cnt++;
   if (args->Flags.NoGPUAccess) {
      if (fake.open2_nt != 0)
         return fake.open2_nt;
      /* 电脑实测的规则：建侧不带 NoGPUAccess 的栅栏按 =1 打开被拒 */
      if (args->hNtHandle == FAKE_NT_HANDLE_GPU)
         return ST_INVALID_PARAMETER;
   } else if (fake.open2_nt_no_gpu != 0) {
      return fake.open2_nt_no_gpu;
   }
   args->hSyncObject =
      fake.open2_handle != 0 ? fake.open2_handle : FAKE_HSYNCOBJECT;
   args->MonitoredFence.FenceValueCPUVirtualAddress = &open_mem;
   /* 建侧带 GPU 地址的栅栏只有按 =0 打开时才回映射 */
   args->MonitoredFence.FenceValueGPUVirtualAddress =
      args->Flags.NoGPUAccess ? 0 : FAKE_GPU_VA;
   return 0;
}

/* 按名字打开：只回本进程的 NT 句柄，名字由 OBJECT_ATTRIBUTES 的 UNICODE_STRING 带。
 * 交回的句柄是一个真实的 event（打开方关掉它，测试用 WaitForSingleObject 核对）；
 * 结构里的指针指向调用方栈上，长度与文本另抄 */
NTSTATUS APIENTRY
test_D3DKMTOpenSyncObjectNtHandleFromName(D3DKMT_OPENSYNCOBJECTNTHANDLEFROMNAME *args)
{
   fake.name_cnt++;
   fake.name_access = args->dwDesiredAccess;
   fake.name_attrs_length = args->pObjAttrib ? args->pObjAttrib->Length : 0;
   fake.name_attrs_attributes = args->pObjAttrib ? args->pObjAttrib->Attributes : 0;
   fake.name_obj_length = 0;
   fake.name_obj_max_length = 0;
   fake.name_text[0] = 0;
   if (args->pObjAttrib && args->pObjAttrib->ObjectName) {
      const UNICODE_STRING *us = args->pObjAttrib->ObjectName;

      fake.name_obj_length = us->Length;
      fake.name_obj_max_length = us->MaximumLength;
      if (us->Buffer != NULL && us->Length / sizeof(wchar_t) <
          sizeof(fake.name_text) / sizeof(fake.name_text[0])) {
         memcpy(fake.name_text, us->Buffer, us->Length);
         fake.name_text[us->Length / sizeof(wchar_t)] = 0;
      }
   }
   if (fake.name_nt != 0)
      return fake.name_nt;
   /* 交一个真实的 event 句柄：打开方要关掉它，测试在 3f/3g 用 WaitForSingleObject 核对 */
   fake.name_event = CreateEventW(NULL, TRUE, FALSE, NULL);
   args->hNtHandle = fake.name_event;
   return 0;
}

/* 关句柄：按名字打开里只有一处 CloseHandle，数次数就够 */

NTSTATUS APIENTRY
test_D3DKMTShareObjects(UINT cObjects, const D3DKMT_HANDLE *hObjects,
                        POBJECT_ATTRIBUTES pObjectAttributes,
                        DWORD dwDesiredAccess, HANDLE *phSharedNtHandle)
{
   fake.share_cnt++;
   fake.share_objects = cObjects;
   fake.share_handle = hObjects ? hObjects[0] : 0;
   fake.share_attrs = pObjectAttributes;
   fake.share_attrs_copy = pObjectAttributes ? *pObjectAttributes
                                             : (OBJECT_ATTRIBUTES){0};
   fake.share_obj_length = 0;
   fake.share_name_text[0] = 0;
   fake.share_security = pObjectAttributes ? pObjectAttributes->SecurityDescriptor
                                           : NULL;
   if (pObjectAttributes && pObjectAttributes->ObjectName) {
      const UNICODE_STRING *us = pObjectAttributes->ObjectName;

      fake.share_obj_length = us->Length;
      if (us->Buffer != NULL && us->Length / sizeof(wchar_t) <
          sizeof(fake.share_name_text) / sizeof(fake.share_name_text[0])) {
         memcpy(fake.share_name_text, us->Buffer, us->Length);
         fake.share_name_text[us->Length / sizeof(wchar_t)] = 0;
      }
   }
   fake.share_access = dwDesiredAccess;
   if (fake.share_nt != 0)
      return fake.share_nt;
   if (pObjectAttributes == NULL || hObjects == NULL ||
       hObjects[0] != FAKE_HSYNCOBJECT_SHARED)
      return ST_INVALID_PARAMETER;
   *phSharedNtHandle = FAKE_EXPORTED;
   return 0;
}

/* 日志抓取：mesa 的文件 logger 写 stderr（util/log.c），把 fd 2 换到临时文件 */
static FILE *cap_file;
static int cap_saved_fd = -1;
static char cap_buf[4096];

static void
cap_begin(void)
{
   fflush(stderr);
   cap_saved_fd = _dup(_fileno(stderr));
   cap_file = tmpfile();
   if (cap_file == NULL || cap_saved_fd < 0) {
      fprintf(stdout, "log capture setup failed\n");
      exit(1);
   }
   _dup2(_fileno(cap_file), _fileno(stderr));
}

static const char *
cap_end(void)
{
   size_t n;

   fflush(stderr);
   _dup2(cap_saved_fd, _fileno(stderr));
   _close(cap_saved_fd);
   cap_saved_fd = -1;

   fseek(cap_file, 0, SEEK_SET);
   n = fread(cap_buf, 1, sizeof(cap_buf) - 1, cap_file);
   cap_buf[n] = 0;
   fclose(cap_file);
   cap_file = NULL;
   return cap_buf;
}

/* 日志里有没有这段子串（失败用例：核对写了对象与返回值） */
static bool
cap_has(const char *s)
{
   return strstr(cap_buf, s) != NULL;
}

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

int
main(void)
{
   /* 假设备：KMT 传输（xctx 恒 NULL，pan_wddm_xport.h）+ 假传输表。
    * fence 原语只读 xport / xctx / hDevice，够用 */
   struct pan_wddm_kmod_dev wdev = {
      .xport = &fake_xport,
      .xctx = NULL,
      .hDevice = FAKE_HDEVICE,
   };
   struct pan_wddm_kmod_dev cdev = {
      .xport = &pan_wddm_xport_d3dddi,   /* 回调传输（D3D 用户态驱动） */
      .xctx = (void *)1,
      .hDevice = FAKE_HDEVICE,
   };
   struct pan_kmod_dev *dev = &wdev.base;
   struct pan_kmod_dev *cb_dev = &cdev.base;
   struct pan_wddm_fence fence, opened;
   D3DKMT_CREATESYNCHRONIZATIONOBJECT2 expect2;
   void *nt = NULL;
   int ret;
   unsigned fails = 0;

   /* 1. 老函数：整结构与改动前的填法逐字相同（hDevice / Type /
    *    NoGPUAccess=1 / 不共享 / 初值；出参由假传输回填） */
   ret = pan_wddm_fence_create(dev, 42, &fence);
   CHECK(ret == 0 && fake.create2_cnt == 1);
   CHECK(fence.handle == FAKE_HSYNCOBJECT);
   CHECK(fence.cpu_va == (volatile uint64_t *)&fence_mem);
   CHECK(fence.gpu_va == 0);

   expect2 = (D3DKMT_CREATESYNCHRONIZATIONOBJECT2){0};
   expect2.hDevice = FAKE_HDEVICE;
   expect2.Info.Type = D3DDDI_MONITORED_FENCE;
   expect2.Info.Flags.NoGPUAccess = 1;
   expect2.Info.MonitoredFence.InitialFenceValue = 42;
   expect2.hSyncObject = FAKE_HSYNCOBJECT;
   expect2.Info.MonitoredFence.FenceValueCPUVirtualAddress = &fence_mem;
   expect2.Info.MonitoredFence.FenceValueGPUVirtualAddress = 0;
   CHECK(memcmp(&fake.create2, &expect2, sizeof(expect2)) == 0);

   /* 2. 可共享的建法：多 Shared 与 NtSecuritySharing（Flags 0x83），其余逐字相同。
    *    初值 0 是开发板实测（信号量建时的初值）；假函数按电脑实测的规则拒绝 0x82，
    *    只带 NtSecuritySharing 的旧填法在这里失败 */
   fence = (struct pan_wddm_fence){0};
   ret = pan_wddm_fence_create_shared(dev, 0, &fence);
   CHECK(ret == 0 && fake.create2_cnt == 2);
   CHECK(fence.handle == FAKE_HSYNCOBJECT_SHARED);
   CHECK(fence.cpu_va == (volatile uint64_t *)&fence_mem);
   CHECK(fake.create2.Info.Flags.Value == 0x83);
   CHECK(fake.create2.Info.Flags.Shared == 1);
   CHECK(fake.create2.Info.Flags.NtSecuritySharing == 1);
   CHECK(fake.create2.Info.Flags.NoGPUAccess == 1);
   expect2.Info.Flags.Shared = 1;
   expect2.Info.Flags.NtSecuritySharing = 1;
   expect2.Info.MonitoredFence.InitialFenceValue = 0;
   expect2.hSyncObject = FAKE_HSYNCOBJECT_SHARED;
   CHECK(memcmp(&fake.create2, &expect2, sizeof(expect2)) == 0);
   /* 初值照传（非 0 的一项） */
   ret = pan_wddm_fence_create_shared(dev, 7, &fence);
   CHECK(ret == 0 && fake.create2_cnt == 3);
   CHECK(fake.create2.Info.MonitoredFence.InitialFenceValue == 7);
   CHECK(fake.create2.Info.Flags.Value == 0x83);

   /* 2a. 假函数的规则本身：开发板上失败的 0x82 被拒，0x80 / 0x83 / 0x03 建成 */
   {
      static const struct {
         uint32_t flags;
         bool rejected;
      } rules[] = {
         { 0x80, false }, { 0x82, true }, { 0x83, false },
         { 0x03, false }, { 0x02, true }, { 0x81, true },
      };

      for (unsigned i = 0; i < sizeof(rules) / sizeof(rules[0]); i++) {
         D3DDDI_SYNCHRONIZATIONOBJECT_FLAGS f = { .Value = rules[i].flags };
         CHECK(kernel_rejects_create_flags(f) == rules[i].rejected);
      }
   }

   /* 2b. 建失败：开发板实测的返回 STATUS_INVALID_PARAMETER（0xC000000D）、初值 0。
    *     日志写全部入参字段 */
   fake.create2_nt = (NTSTATUS)0xC000000D;
   fence = (struct pan_wddm_fence){0};
   cap_begin();
   ret = pan_wddm_fence_create_shared(dev, 0, &fence);
   cap_end();
   CHECK(ret == -1 && fake.create2_cnt == 4);
   CHECK(cap_has("pan_wddm_fence_create_shared failed: nt=0xC000000D "
                 "hDevice=0x4321 Type=5 Flags=0x83 InitialFenceValue=0 "
                 "hSyncObject=0x0"));
   fake.create2_nt = 0;

   /* 3. 按 NT 句柄打开：结构字段与 CPU 映射 */
   ret = pan_wddm_fence_open_shared(dev, FAKE_NT_HANDLE, &opened);
   CHECK(ret == 0 && fake.open2_cnt == 1);
   CHECK(fake.open2.hNtHandle == FAKE_NT_HANDLE);
   CHECK(fake.open2.hDevice == FAKE_HDEVICE);
   CHECK(fake.open2.Flags.NoGPUAccess == 1);
   CHECK(fake.open2.Flags.NtSecuritySharing == 0);
   CHECK(opened.handle == FAKE_HSYNCOBJECT);
   CHECK(opened.gpu_va == 0);
   /* 导入侧记账要用当前值（gallium 的 sem_next = 当前值 + 1） */
   CHECK(pan_wddm_fence_read(&opened) == 0);
   open_mem = 5;
   ret = pan_wddm_fence_open_shared(dev, FAKE_NT_HANDLE, &opened);
   CHECK(ret == 0 && pan_wddm_fence_read(&opened) == 5);

   /* 3b. 打开失败（STATUS_OBJECT_NAME_NOT_FOUND 0xC0000034） */
   fake.open2_nt = (NTSTATUS)0xC0000034;
   cap_begin();
   ret = pan_wddm_fence_open_shared(dev, FAKE_NT_HANDLE, &opened);
   cap_end();
   CHECK(ret == -1);
   CHECK(cap_has("D3DKMT_OpenSyncObjectFromNtHandle2 failed"));
   CHECK(cap_has("0xC0000034"));
   fake.open2_nt = 0;

   /* 3c. 空句柄：只写原因，不进内核 */
   cap_begin();
   ret = pan_wddm_fence_open_shared(dev, NULL, &opened);
   cap_end();
   CHECK(ret == -1 && fake.open2_cnt == 3);
   CHECK(cap_has("nt_handle is NULL"));

   /* 3d. 建侧不带 NoGPUAccess 的栅栏（例如 D3D 运行时建的共享栅栏）：按电脑实测，
    *     NoGPUAccess=1 打开被拒（0xC000000D），按 =0 再打开一次即成功；两次都进
    *     内核，标志依次为 0x80 与 0x0，GPU 映射记进 out->gpu_va */
   cap_begin();
   ret = pan_wddm_fence_open_shared(dev, FAKE_NT_HANDLE_GPU, &opened);
   cap_end();
   CHECK(ret == 0 && fake.open2_cnt == 5);
   CHECK(fake.open2_flags_log[3] == 0x80);
   CHECK(fake.open2_flags_log[4] == 0x0);
   CHECK(fake.open2.Flags.NoGPUAccess == 0);
   CHECK(opened.handle == FAKE_HSYNCOBJECT);
   CHECK(opened.gpu_va == FAKE_GPU_VA);
   CHECK(!cap_has("failed"));   /* 第一次被拒不是失败，不写行 */

   /* 3e. 两种标志都被拒：写一行原因，含两次的返回码 */
   fake.open2_nt = ST_INVALID_PARAMETER;
   fake.open2_nt_no_gpu = ST_INVALID_PARAMETER;
   cap_begin();
   ret = pan_wddm_fence_open_shared(dev, FAKE_NT_HANDLE, &opened);
   cap_end();
   CHECK(ret == -1 && fake.open2_cnt == 7);
   CHECK(cap_has("D3DKMT_OpenSyncObjectFromNtHandle2 failed"));
   CHECK(cap_has("nt_nogpu(Flags=0x80)=0xC000000D"));
   CHECK(cap_has("nt_gpuaccess(Flags=0x0)=0xC000000D"));
   CHECK(cap_has("NoGPUAccess must match"));
   fake.open2_nt = 0;
   fake.open2_nt_no_gpu = 0;

   /* 3e2. 开发板实测的 D3D12 共享栅栏（硬件调度关闭）：运行时建的栅栏不映射 GPU
    *      地址，按 NoGPUAccess=1 一次打开即回 0，交回句柄 0xC0002180，CPU 映射指向
    *      初值 0（建成行 fence value 0x0），GPU 地址 0；按 =0 那一次回 0xC000000D，
    *      不应被调用 */
   {
      static const D3DKMT_HANDLE board_handle = 0xC0002180u;
      unsigned open_before = fake.open2_cnt;
      unsigned destroy_before = fake.destroy_cnt;

      fake.open2_handle = board_handle;
      fake.open2_nt_no_gpu = ST_INVALID_PARAMETER;
      open_mem = 0;
      cap_begin();
      ret = pan_wddm_fence_open_shared(dev, FAKE_NT_HANDLE, &opened);
      cap_end();
      CHECK(ret == 0 && fake.open2_cnt == open_before + 1);
      CHECK(fake.open2.Flags.Value == 0x80);
      CHECK(fake.open2.hDevice == FAKE_HDEVICE);
      CHECK(fake.open2.hNtHandle == FAKE_NT_HANDLE);
      CHECK(opened.handle == board_handle);
      CHECK(opened.gpu_va == 0);
      CHECK(pan_wddm_fence_read(&opened) == 0);
      CHECK(opened.queued_max != NULL);
      CHECK(pan_wddm_fence_submitted_max(&opened) == 0);
      CHECK(!cap_has("D3DKMT_OpenSyncObjectFromNtHandle2 failed"));
      /* 销毁走的是同一个原语：交回内核的是这次打开得到的句柄 */
      CHECK(pan_wddm_fence_destroy(dev, &opened) == 0);
      CHECK(fake.destroy_cnt == destroy_before + 1 &&
            fake.destroy.hSyncObject == board_handle);
      fake.open2_handle = 0;
      fake.open2_nt_no_gpu = 0;
   }

   /* 3f. 按名字打开：OpenNtHandleFromName 收到 GENERIC_ALL 与按本会话换成的完整
    *     对象路径（长度按 wchar_t 字节数、MaximumLength 多一个结束符），之后按句柄
    *     打开，结束前关掉这次得到的 NT 句柄。期望路径按本机这个进程的会话号算：
    *     会话 0 为 \BaseNamedObjects\<名字>，会话 n 为
    *     \Sessions\<n>\BaseNamedObjects\<名字> */
   {
      static const wchar_t name[] = L"Local\\vk-sem-test";
      wchar_t want[96];
      DWORD session = 0;

      CHECK(ProcessIdToSessionId(GetCurrentProcessId(), &session));
      if (session == 0)
         swprintf(want, 96, L"\\BaseNamedObjects\\%ls", name);
      else
         swprintf(want, 96, L"\\Sessions\\%lu\\BaseNamedObjects\\%ls",
                  (unsigned long)session, name);

      ret = pan_wddm_fence_open_shared_by_name(dev, name, &opened);
      CHECK(ret == 0 && fake.name_cnt == 1);
      CHECK(fake.name_access == GENERIC_ALL);
      CHECK(fake.name_attrs_length == sizeof(OBJECT_ATTRIBUTES));
      CHECK(fake.name_attrs_attributes == 0);
      CHECK(fake.name_obj_length == wcslen(want) * sizeof(wchar_t));
      CHECK(fake.name_obj_max_length == fake.name_obj_length + sizeof(wchar_t));
      CHECK(wcscmp(fake.name_text, want) == 0);
      CHECK(fake.open2_cnt == 9);
      CHECK(fake.open2.hNtHandle == fake.name_event);
      /* 这次交回的 event 句柄已被打开方关掉：再等它回 WAIT_FAILED（无效句柄） */
      CHECK(fake.name_event != NULL);
      CHECK(WaitForSingleObject(fake.name_event, 0) == WAIT_FAILED);

      /* 3g. 名字拿到了句柄、但两种标志都打不开：仍关掉句柄，原因行写两次的返回码。
       *     第二次的返回码换一个（ACCESS_DENIED），绕开"同一原因只写第一次"的去重 */
      fake.open2_nt = ST_INVALID_PARAMETER;
      fake.open2_nt_no_gpu = (NTSTATUS)0xC0000022;
      cap_begin();
      ret = pan_wddm_fence_open_shared_by_name(dev, name, &opened);
      /* 先在这里核句柄已关：cap_end 里的 fclose 可能复用这个句柄值 */
      CHECK(WaitForSingleObject(fake.name_event, 0) == WAIT_FAILED);
      cap_end();
      CHECK(ret == -1 && fake.name_cnt == 2 && fake.open2_cnt == 11);
      CHECK(cap_has("nt_nogpu(Flags=0x80)=0xC000000D"));
      CHECK(cap_has("nt_gpuaccess(Flags=0x0)=0xC0000022"));
      fake.open2_nt = 0;
      fake.open2_nt_no_gpu = 0;

      /* 3h. 名字打不开：写原因（名字与返回码），不调打开、不交回句柄 */
      fake.name_nt = (NTSTATUS)0xC0000034;
      cap_begin();
      ret = pan_wddm_fence_open_shared_by_name(dev, name, &opened);
      cap_end();
      CHECK(ret == -1 && fake.name_cnt == 3 && fake.open2_cnt == 11);
      CHECK(cap_has("D3DKMTOpenSyncObjectNtHandleFromName failed: name=Local\\vk-sem-test"));
      CHECK(cap_has("BaseNamedObjects\\Local\\vk-sem-test"));
      CHECK(cap_has("0xC0000034"));
      fake.name_nt = 0;

      /* 3i. 空名字：只写原因，不进内核 */
      cap_begin();
      ret = pan_wddm_fence_open_shared_by_name(dev, NULL, &opened);
      cap_end();
      CHECK(ret == -1 && fake.name_cnt == 3);
      CHECK(cap_has("name is empty"));
   }

   /* 4. 导出：ShareObjects 收到 1 个对象、可共享栅栏的句柄、读写全权，对象属性
    *    是只填 Length 的匿名结构（传 NULL 时电脑实测回 0xC000000D） */
   CHECK(pan_wddm_fence_create_shared(dev, 0, &fence) == 0);
   ret = pan_wddm_fence_export_nt_handle(dev, &fence, &nt);
   CHECK(ret == 0 && fake.share_cnt == 1);
   CHECK(fake.share_objects == 1);
   CHECK(fake.share_handle == fence.handle);
   CHECK(fake.share_handle == FAKE_HSYNCOBJECT_SHARED);
   CHECK(fake.share_access == GENERIC_ALL);
   CHECK(fake.share_attrs != NULL);
   CHECK(fake.share_attrs_copy.Length == sizeof(OBJECT_ATTRIBUTES));
   CHECK(fake.share_attrs_copy.RootDirectory == NULL);
   CHECK(fake.share_attrs_copy.ObjectName == NULL);
   CHECK(fake.share_attrs_copy.Attributes == 0);
   CHECK(fake.share_attrs_copy.SecurityDescriptor == NULL);
   CHECK(fake.share_attrs_copy.SecurityQualityOfService == NULL);
   CHECK(nt == FAKE_EXPORTED);

   /* 4a. 不可共享的栅栏（pan_wddm_fence_create 建的）导出被拒：日志写对象属性与原因 */
   {
      struct pan_wddm_fence plain;

      CHECK(pan_wddm_fence_create(dev, 0, &plain) == 0);
      nt = NULL;
      cap_begin();
      ret = pan_wddm_fence_export_nt_handle(dev, &plain, &nt);
      cap_end();
      CHECK(ret == -1 && nt == NULL && fake.share_cnt == 2);
      CHECK(cap_has("D3DKMTShareObjects failed: hSyncObject=1911 nt=0xC000000D "
                    "cObjects=1 ObjectAttributes.Length="));
      CHECK(cap_has("dwDesiredAccess=0x10000000"));
      CHECK(cap_has("Shared+NtSecuritySharing"));
   }

   /* 4b. 导出失败（STATUS_ACCESS_DENIED 0xC0000022）：日志写句柄与返回值 */
   fake.share_nt = (NTSTATUS)0xC0000022;
   nt = NULL;
   cap_begin();
   ret = pan_wddm_fence_export_nt_handle(dev, &fence, &nt);
   cap_end();
   CHECK(ret == -1 && nt == NULL);
   CHECK(cap_has("D3DKMTShareObjects failed"));
   CHECK(cap_has("0xC0000022"));
   CHECK(cap_has("NtSecuritySharing"));
   fake.share_nt = 0;

   /* 4c. 句柄 0（没建或已毁）：拒绝并写原因，不进内核 */
   {
      struct pan_wddm_fence dead = {0};
      unsigned before = fake.share_cnt;

      cap_begin();
      ret = pan_wddm_fence_export_nt_handle(dev, &dead, &nt);
      cap_end();
      CHECK(ret == -1 && fake.share_cnt == before);
      CHECK(cap_has("fence handle is 0"));
   }

   /* 4d. 带安全属性、access 与名字的导出（Win32 信号量导出用）：ShareObjects 收到
    *     access 原值、ObjectName 的 UNICODE_STRING（按本会话换成的完整对象路径，
    *     长度按 wchar_t 字节数）与安全描述符；Attributes 恒为 0，bInheritHandle 为真
    *     时也不置 OBJ_INHERIT（导出的句柄由调用方留存，继承位只给交给应用的副本）；
    *     access 为 0 时取 GENERIC_ALL；
    *     撞名（STATUS_OBJECT_NAME_COLLISION）回失败并写原因 */
   {
      static const wchar_t name[] = L"Local\\vk-sem-export";
      SECURITY_ATTRIBUTES sa = { .nLength = sizeof(sa), .lpSecurityDescriptor = (void *)0x1 };
      unsigned before = fake.share_cnt;
      wchar_t want[96];
      DWORD session = 0;

      CHECK(ProcessIdToSessionId(GetCurrentProcessId(), &session));
      if (session == 0)
         swprintf(want, 96, L"\\BaseNamedObjects\\%ls", name);
      else
         swprintf(want, 96, L"\\Sessions\\%lu\\BaseNamedObjects\\%ls",
                  (unsigned long)session, name);

      nt = NULL;
      ret = pan_wddm_fence_export_nt_handle_ex(dev, &fence, &sa, 0x40000000 /* GENERIC_WRITE */,
                                                name, &nt);
      CHECK(ret == 0 && nt == FAKE_EXPORTED);
      CHECK(fake.share_cnt == before + 1);
      CHECK(fake.share_handle == FAKE_HSYNCOBJECT_SHARED);
      CHECK(fake.share_access == 0x40000000);
      CHECK(fake.share_obj_length == wcslen(want) * sizeof(wchar_t));
      CHECK(wcscmp(fake.share_name_text, want) == 0);
      CHECK(fake.share_security == sa.lpSecurityDescriptor);
      CHECK(fake.share_attrs_copy.Attributes == 0);   /* bInheritHandle 为假 */

      sa.bInheritHandle = TRUE;
      nt = NULL;
      ret = pan_wddm_fence_export_nt_handle_ex(dev, &fence, &sa, 0, name, &nt);
      CHECK(ret == 0 && nt == FAKE_EXPORTED);
      /* 留存的句柄不可继承：bInheritHandle 为真也不置 OBJ_INHERIT（0x2） */
      CHECK(fake.share_attrs_copy.Attributes == 0);
      CHECK(fake.share_security == sa.lpSecurityDescriptor);
      sa.bInheritHandle = FALSE;

      nt = NULL;
      ret = pan_wddm_fence_export_nt_handle_ex(dev, &fence, NULL, 0, NULL, &nt);
      CHECK(ret == 0 && nt == FAKE_EXPORTED);
      CHECK(fake.share_access == GENERIC_ALL);
      CHECK(fake.share_obj_length == 0);
      CHECK(fake.share_security == NULL);
      CHECK(fake.share_attrs_copy.Attributes == 0);   /* 安全属性为空 */

      /* 撞名：同名对象已存在 [SDK: shared/ntstatus.h 的
       * STATUS_OBJECT_NAME_COLLISION 0xC0000035]，回失败、不交句柄，失败行写
       * 返回码与名字 */
      fake.share_nt = (NTSTATUS)0xC0000035;
      nt = NULL;
      cap_begin();
      ret = pan_wddm_fence_export_nt_handle_ex(dev, &fence, &sa, 0, name, &nt);
      cap_end();
      CHECK(ret != 0 && nt == NULL);
      CHECK(cap_has("nt=0xC0000035"));
      CHECK(cap_has("name=Local\\vk-sem-export"));
      fake.share_nt = 0;

      /* 失败行写名字、安全描述符、access 与返回码 */
      fake.share_nt = (NTSTATUS)0xC0000022;
      nt = NULL;
      cap_begin();
      ret = pan_wddm_fence_export_nt_handle_ex(dev, &fence, &sa, 0, name, &nt);
      cap_end();
      CHECK(ret == -1 && nt == NULL);
      CHECK(cap_has("name=Local\\vk-sem-export"));
      CHECK(cap_has("BaseNamedObjects\\Local\\vk-sem-export"));
      CHECK(cap_has("dwDesiredAccess=0x10000000"));
      CHECK(cap_has("0xC0000022"));
      fake.share_nt = 0;
   }

   /* 5. 回调传输（D3D 用户态驱动那条路）三项都拒绝，原因只写第一次 */
   cap_begin();
   ret = pan_wddm_fence_create_shared(cb_dev, 0, &fence);
   cap_end();
   CHECK(ret == -1 && fake.create2_cnt == 6);   /* 不进内核 */
   CHECK(cap_has("pan_wddm_fence_create_shared refused"));
   CHECK(cap_has("KMT transport"));

   {
      unsigned open_before = fake.open2_cnt;

      cap_begin();
      ret = pan_wddm_fence_open_shared(cb_dev, FAKE_NT_HANDLE, &opened);
      cap_end();
      CHECK(ret == -1 && fake.open2_cnt == open_before);
      CHECK(!cap_has("refused"));   /* 同一原因不重复写 */
   }

   {
      unsigned share_before = fake.share_cnt;

      cap_begin();
      ret = pan_wddm_fence_export_nt_handle(cb_dev, &fence, &nt);
      cap_end();
      CHECK(ret == -1 && fake.share_cnt == share_before);
      CHECK(!cap_has("refused"));
   }

   /* 6. 共享栅栏与普通栅栏同一套等/信号原语：值照传、句柄照用 */
   CHECK(pan_wddm_fence_signal_from_cpu(dev, &fence, 3) == 0);
   CHECK(fake.signal_value == 3);
   CHECK(pan_wddm_fence_destroy(dev, &fence) == 0);
   /* 3e2 已销毁一次打开得到的栅栏，这里是第二次 */
   CHECK(fake.destroy_cnt == 2 && fake.destroy.hSyncObject == fence.handle);

   /* 6b. CPU 信号的结构。开发板实测的那一次：时间线 0x40004A80 已执行到 141，同一
    *     上下文排着"等 228、发 274"，主机发 228。系统按已排队的 274 拒绝不带标志的
    *     信号。对象记账里有 274（本驱动排进去的）时：当前值小于 228 即只带
    *     AllowFenceRewind（0x4），一次调用；要发的值不大于当前值（正好 228、300、TDR
    *     饱和值）时 Flags 为 0，系统按原规则处理；要发的值大于记账值（排队里没有更大
    *     的值）时 Flags 为 0。按句柄临时拼出的快照不记账，系统不拒绝时 Flags 为 0 */
   {
      static const struct {
         uint64_t current;
         uint64_t value;
         uint32_t flags;
      } cases[] = {
         { 141, 228, 0x4 }, { 0, 228, 0x4 }, { 227, 228, 0x4 },
         { 228, 228, 0x0 }, { 300, 228, 0x0 }, { UINT64_MAX, 228, 0x0 },
         { 141, 275, 0x0 },
      };
      struct pan_wddm_fence tl;
      uint64_t adhoc_mem;
      struct pan_wddm_fence adhoc = { .handle = 0x40004A80u, .cpu_va = &adhoc_mem };

      CHECK(pan_wddm_fence_create(dev, 0, &tl) == 0 && tl.queued_max != NULL);
      fence_mem = 141;
      CHECK(pan_wddm_fence_signal_from_gpu(dev, 0x40002E00u, &tl, 274) == 0);
      CHECK(pan_wddm_fence_submitted_max(&tl) == 274);
      for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
         unsigned before = fake.signal_cpu_cnt;

         fence_mem = cases[i].current;
         fake.signal_cpu = (D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU){0};
         CHECK(pan_wddm_fence_signal_from_cpu(dev, &tl, cases[i].value) == 0);
         CHECK(fake.signal_cpu_cnt == before + 1);
         CHECK(fake.signal_cpu.hDevice == FAKE_HDEVICE);
         CHECK(fake.signal_cpu.ObjectCount == 1);
         CHECK(fake.signal_cpu_handle == FAKE_HSYNCOBJECT);
         CHECK(fake.signal_value == cases[i].value);
         CHECK(fake.signal_cpu.Flags.Value == cases[i].flags);
         CHECK(fake.signal_cpu.Flags.AllowFenceRewind == (cases[i].flags ? 1u : 0u));
      }
      /* 主机发的值同样记账（最后一次 275 大于 274） */
      CHECK(pan_wddm_fence_submitted_max(&tl) == 275);
      CHECK(pan_wddm_fence_destroy(dev, &tl) == 0);

      adhoc_mem = 141;
      CHECK(pan_wddm_fence_signal_from_cpu(dev, &adhoc, 228) == 0);
      CHECK(fake.signal_cpu.Flags.Value == 0x0);
      CHECK(pan_wddm_fence_submitted_max(&adhoc) == 0);
   }

   /* 6b2. 看不到的排队值（共享、导入的对象上别处排进去的值；快照不记账）：系统拒绝
    *      不带标志的信号（0xC000000D）、重读的当前值仍小于要发的值时，带标志重发一次，
    *      不写失败行。当前值已不小于要发的值时不重发的一项放在第 7 项之后（失败行
    *      按调用点去重，放在前面会占掉第 7 项要核对的第一行） */
   {
      uint64_t adhoc_mem = 141;
      struct pan_wddm_fence adhoc = { .handle = 0x40004A80u, .cpu_va = &adhoc_mem };
      unsigned before = fake.signal_cpu_cnt;

      fake.signal_cpu_reject_unflagged = true;
      cap_begin();
      ret = pan_wddm_fence_signal_from_cpu(dev, &adhoc, 228);
      cap_end();
      CHECK(ret == 0 && fake.signal_cpu_cnt == before + 2);
      CHECK(fake.signal_cpu_flags[SIG_RING(before)] == 0x0 &&
            fake.signal_cpu_flags[SIG_RING(before + 1)] == 0x4);
      CHECK(fake.signal_cpu_values[SIG_RING(before)] == 228 &&
            fake.signal_cpu_values[SIG_RING(before + 1)] == 228);
      CHECK(cap_buf[0] == 0);
      fake.signal_cpu_reject_unflagged = false;
   }

   /* 6b3. 已排队的值在受理之前执行又被倒回：受理前读到 141、已排队 274；带标志之前
    *      登记"到 274"的等待，假系统在受理这次信号时先让 274 执行（事件置位）、再倒回
    *      到 228。受理后读到 228 小于 274 → 不带标志补发 274，写一行原因。对照：不出现
    *      窗口时只有一次信号、没有原因行；登记失败时正常信号、写一行原因 */
   {
      struct pan_wddm_fence tl;
      unsigned before;

      CHECK(pan_wddm_fence_create(dev, 0, &tl) == 0);
      fence_mem = 141;
      CHECK(pan_wddm_fence_signal_from_gpu(dev, 0x40002E00u, &tl, 274) == 0);

      fake.wait_cpu_event = NULL;
      fake.wait_cpu_cnt = 0;
      fake.signal_cpu_race = true;
      fake.race_exec = 274;
      fake.signal_cpu_writes = true;
      before = fake.signal_cpu_cnt;
      cap_begin();
      ret = pan_wddm_fence_signal_from_cpu(dev, &tl, 228);
      cap_end();
      CHECK(ret == 0);
      CHECK(fake.wait_cpu_cnt == 1 && fake.wait_cpu_value == 274);
      CHECK(fake.signal_cpu_cnt == before + 2);
      CHECK(fake.signal_cpu_values[SIG_RING(before)] == 228 &&
            fake.signal_cpu_flags[SIG_RING(before)] == 0x4);
      CHECK(fake.signal_cpu_values[SIG_RING(before + 1)] == 274 &&
            fake.signal_cpu_flags[SIG_RING(before + 1)] == 0x0);
      CHECK(fence_mem == 274);
      CHECK(cap_has("host signal 228 on fence 0x777 rewound an executed value: "
                    "current before=141 after=228, the queued value 274 executed "
                    "before the signal took effect; signaled 274 again "
                    "(nt=0x00000000 Flags=0x0)"));

      /* 窗口里没有执行：事件不置位，只有一次信号 */
      CHECK(pan_wddm_fence_signal_from_gpu(dev, 0x40002E00u, &tl, 500) == 0);
      fence_mem = 300;
      fake.wait_cpu_event = NULL;
      before = fake.signal_cpu_cnt;
      cap_begin();
      ret = pan_wddm_fence_signal_from_cpu(dev, &tl, 400);
      cap_end();
      CHECK(ret == 0 && fake.signal_cpu_cnt == before + 1);
      CHECK(fake.wait_cpu_value == 500);
      CHECK(fake.signal_cpu_flags[SIG_RING(before)] == 0x4 && fence_mem == 400);
      CHECK(cap_buf[0] == 0);

      /* 登记失败：正常带标志信号，写一行原因 */
      CHECK(pan_wddm_fence_signal_from_gpu(dev, 0x40002E00u, &tl, 700) == 0);
      fence_mem = 400;
      fake.wait_cpu_nt = (NTSTATUS)0xC0000017;
      before = fake.signal_cpu_cnt;
      cap_begin();
      ret = pan_wddm_fence_signal_from_cpu(dev, &tl, 600);
      cap_end();
      CHECK(ret == 0 && fake.signal_cpu_cnt == before + 1);
      CHECK(fake.signal_cpu_flags[SIG_RING(before)] == 0x4);
      CHECK(cap_has("host signal on fence 0x777: cannot watch the queued value "
                    "700 (event=ok, nt=0xC0000017)"));
      fake.wait_cpu_nt = 0;
      fake.signal_cpu_writes = false;
      CHECK(pan_wddm_fence_destroy(dev, &tl) == 0);
   }

   /* 6b4. 不带标志被拒、重发之前记账变大：第一次读记账时还没有更大的值（当前 141、
    *      记账 0，不带标志发 228）；系统拒绝时本进程另一个线程刚排了 500（假系统在
    *      拒绝时把记账改成 500）。重发前重读记账 500 大于 228：按第 3 条登记"到 500"
    *      的等待再带标志重发；假系统受理时先让 500 执行、再倒回到 228，受理后补发
    *      500（不带标志，这次受理）。补发行是第二次出现，按次数写 */
   {
      struct pan_wddm_fence tl;
      unsigned before;

      CHECK(pan_wddm_fence_create(dev, 0, &tl) == 0);
      fence_mem = 141;
      fake.wait_cpu_event = NULL;
      fake.wait_cpu_cnt = 0;
      fake.signal_cpu_reject_unflagged_n = 1;
      fake.queue_hook = tl.queued_max;
      fake.queue_hook_value = 500;
      fake.signal_cpu_race = true;
      fake.race_exec = 500;
      fake.signal_cpu_writes = true;
      before = fake.signal_cpu_cnt;
      cap_begin();
      ret = pan_wddm_fence_signal_from_cpu(dev, &tl, 228);
      cap_end();
      CHECK(ret == 0);
      CHECK(fake.signal_cpu_cnt == before + 3);
      CHECK(fake.signal_cpu_values[SIG_RING(before)] == 228 &&
            fake.signal_cpu_flags[SIG_RING(before)] == 0x0);
      CHECK(fake.signal_cpu_values[SIG_RING(before + 1)] == 228 &&
            fake.signal_cpu_flags[SIG_RING(before + 1)] == 0x4);
      CHECK(fake.signal_cpu_values[SIG_RING(before + 2)] == 500 &&
            fake.signal_cpu_flags[SIG_RING(before + 2)] == 0x0);
      CHECK(fake.wait_cpu_cnt == 1 && fake.wait_cpu_value == 500);
      CHECK(fence_mem == 500);
      CHECK(cap_has("host signal rewound an executed value, 2 times so far "
                    "(last: fence 0x777 queued 500 nt=0x00000000)"));

      /* 对照：重发前记账没有更大的值（别的进程排的值看不到）时不登记 */
      fake.signal_cpu_race = false;
      fake.wait_cpu_event = NULL;
      fake.wait_cpu_cnt = 0;
      fake.signal_cpu_reject_unflagged_n = 1;
      fake.queue_hook = NULL;
      before = fake.signal_cpu_cnt;
      fence_mem = 600;
      ret = pan_wddm_fence_signal_from_cpu(dev, &tl, 700);
      CHECK(ret == 0 && fake.signal_cpu_cnt == before + 2);
      CHECK(fake.signal_cpu_flags[SIG_RING(before + 1)] == 0x4);
      CHECK(fake.wait_cpu_cnt == 0);
      fake.signal_cpu_race = false;
      fake.signal_cpu_writes = false;
      CHECK(pan_wddm_fence_destroy(dev, &tl) == 0);
   }

   /* 6b5. 补发被拒：倒回之后又有更大的值排进去（它的提交可能正等着被倒回的
    *      274），不带标志的补发回 0xC000000D。重读当前值 228 仍小于 274：带标志
    *      再补发 274，写一行原因（含两次的返回码） */
   {
      struct pan_wddm_fence tl;
      unsigned before;

      CHECK(pan_wddm_fence_create(dev, 0, &tl) == 0);
      fence_mem = 141;
      CHECK(pan_wddm_fence_signal_from_gpu(dev, 0x40002E00u, &tl, 274) == 0);
      fake.wait_cpu_event = NULL;
      fake.wait_cpu_cnt = 0;
      fake.signal_cpu_race = true;
      fake.race_exec = 274;
      fake.signal_cpu_writes = true;
      fake.signal_cpu_reject_unflagged_n = 1;
      before = fake.signal_cpu_cnt;
      cap_begin();
      ret = pan_wddm_fence_signal_from_cpu(dev, &tl, 228);
      cap_end();
      CHECK(ret == 0);
      CHECK(fake.signal_cpu_cnt == before + 3);
      CHECK(fake.signal_cpu_values[SIG_RING(before)] == 228 &&
            fake.signal_cpu_flags[SIG_RING(before)] == 0x4);
      CHECK(fake.signal_cpu_values[SIG_RING(before + 1)] == 274 &&
            fake.signal_cpu_flags[SIG_RING(before + 1)] == 0x0);
      CHECK(fake.signal_cpu_values[SIG_RING(before + 2)] == 274 &&
            fake.signal_cpu_flags[SIG_RING(before + 2)] == 0x4);
      CHECK(fence_mem == 274);
      CHECK(cap_has("repair signal 274 on fence 0x777 was refused without "
                    "AllowFenceRewind (nt=0xC000000D): a larger value was "
                    "queued after it and may wait for 274; current=228, "
                    "signaled it again with AllowFenceRewind "
                    "(nt=0x00000000 Flags=0x4) (1 times)"));
      fake.signal_cpu_race = false;
      fake.signal_cpu_writes = false;
      fake.signal_cpu_reject_unflagged_n = 0;
      CHECK(pan_wddm_fence_destroy(dev, &tl) == 0);
   }

   /* 6c. GPU 信号的结构：二版结构带 Flags，规则同 CPU 信号。取值照 6b 的开发板
    *     实测：已执行到 141、同一根时间线排过"等 228、发 274"——另一上下文在 GPU 上
    *     发 228，一版结构被系统拒绝（电脑实测）。排 274 时排队里没有更大的值，Flags
    *     为 0；发 228 时当前值 141 小于 228、不大于记账的 274，带 AllowFenceRewind；
    *     当前值已到点（含 TDR 饱和值）时不带 */
   {
      struct pan_wddm_fence tl;

      CHECK(pan_wddm_fence_create(dev, 0, &tl) == 0);
      fence_mem = 141;
      CHECK(pan_wddm_fence_signal_from_gpu(dev, 0x40002E00u, &tl, 274) == 0);
      CHECK(fake.signal_gpu_hcontext == 0x40002E00u);
      CHECK(fake.signal_gpu_args.BroadcastContextCount == 1);
      CHECK(fake.signal_gpu_args.Flags.Value == 0x0);
      CHECK(fake.signal_gpu_args.Flags.AllowFenceRewind == 0u);

      CHECK(pan_wddm_fence_signal_from_gpu(dev, 0x40002E00u, &tl, 228) == 0);
      CHECK(fake.signal_gpu_args.ObjectCount == 1);
      CHECK(fake.signal_gpu_handle == FAKE_HSYNCOBJECT);
      CHECK(fake.signal_gpu_value == 228);
      CHECK(fake.signal_gpu_args.Flags.Value == 0x4);
      CHECK(fake.signal_gpu_args.Flags.AllowFenceRewind == 1u);

      fence_mem = 228;
      CHECK(pan_wddm_fence_signal_from_gpu(dev, 0x40002E00u, &tl, 228) == 0);
      CHECK(fake.signal_gpu_args.Flags.Value == 0x0);

      fence_mem = UINT64_MAX;
      CHECK(pan_wddm_fence_signal_from_gpu(dev, 0x40002E00u, &tl, 228) == 0);
      CHECK(fake.signal_gpu_args.Flags.Value == 0x0);
      CHECK(pan_wddm_fence_destroy(dev, &tl) == 0);
   }

   /* 6c2. GPU 信号遇到看不到的排队值：不带标志被拒、当前值仍小于要发的值时带标志
    *      重发一次 */
   {
      uint64_t adhoc_mem = 141;
      struct pan_wddm_fence adhoc = { .handle = 0x40004A80u, .cpu_va = &adhoc_mem };
      unsigned before = fake.signal_gpu_cnt;

      fake.signal_gpu_reject_unflagged = true;
      cap_begin();
      ret = pan_wddm_fence_signal_from_gpu(dev, 0x40002E00u, &adhoc, 228);
      cap_end();
      CHECK(ret == 0 && fake.signal_gpu_cnt == before + 2);
      CHECK(fake.signal_gpu_flags[SIG_RING(before)] == 0x0 &&
            fake.signal_gpu_flags[SIG_RING(before + 1)] == 0x4);
      CHECK(cap_buf[0] == 0);
      fake.signal_gpu_reject_unflagged = false;
   }

   /* 6e. 记账挂在对象上：33 个对象（多于原先进程级表的 32 槽）交替记账，第 1 个
    *     对象的值不丢、互不串扰。假系统给所有对象同一个 CPU 映射（fence_mem），按
    *     映射地址记账会把它们混成一个；按值拷贝的副本与原对象共用一份记账 */
   {
      struct pan_wddm_fence many[33];
      struct pan_wddm_fence copy;
      bool ok = true;

      fence_mem = 0;
      for (unsigned i = 0; i < 33; i++)
         CHECK(pan_wddm_fence_create(dev, 0, &many[i]) == 0);
      for (unsigned round = 0; round < 2; round++) {
         for (unsigned i = 0; i < 33; i++)
            CHECK(pan_wddm_fence_signal_from_gpu(dev, 0x40002E00u, &many[i],
                                                 1000 + 100 * round + i) == 0);
      }
      for (unsigned i = 0; i < 33; i++)
         ok &= pan_wddm_fence_submitted_max(&many[i]) == 1100 + i;
      CHECK(ok);
      CHECK(pan_wddm_fence_submitted_max(&many[0]) == 1100);

      copy = many[0];
      CHECK(pan_wddm_fence_signal_from_cpu(dev, &copy, 1500) == 0);
      CHECK(pan_wddm_fence_submitted_max(&many[0]) == 1500);
      CHECK(pan_wddm_fence_submitted_max(&many[1]) == 1101);
      /* 更小的值不把记账往回拉 */
      CHECK(pan_wddm_fence_signal_from_gpu(dev, 0x40002E00u, &many[0], 1200) == 0);
      CHECK(pan_wddm_fence_submitted_max(&copy) == 1500);
      for (unsigned i = 0; i < 33; i++)
         CHECK(pan_wddm_fence_destroy(dev, &many[i]) == 0);
   }

   /* 7. 失败行：五个调用各输入一次 STATUS_INVALID_PARAMETER（0xC000000D），核对
    *    调用名与结构字段。对象与取值是开发板实测的那一组：时间线 0x40004A80 已执行到
    *    141、主机发 228；分页栅栏 0x40002BC0 在 7525、等 7527；上下文 0x40002E00；
    *    队列内部时间线 0x400062C0 在 0、等 2 */
   {
      uint64_t tl_mem = 141, pg_mem = 7525, q_mem = 0;
      struct pan_wddm_fence tl = { .handle = 0x40004A80u, .cpu_va = &tl_mem };
      struct pan_wddm_fence pg = { .handle = 0x40002BC0u, .cpu_va = &pg_mem };
      struct pan_wddm_fence q = { .handle = 0x400062C0u, .cpu_va = &q_mem };
      struct pan_wddm_fence both[2] = { pg, tl };
      uint64_t both_vals[2] = { 7527, 228 };
      uint64_t two = 2;

      fake.create2_nt = (NTSTATUS)0xC000000D;
      cap_begin();
      ret = pan_wddm_fence_create(dev, 0, &fence);
      cap_end();
      CHECK(ret == -1);
      CHECK(cap_has("D3DKMTCreateSynchronizationObject2 failed: nt=0xC000000D "
                    "hDevice=0x4321 Type=5 Flags=0x80 InitialFenceValue=0 "
                    "hSyncObject=0x0"));
      CHECK(!cap_has("D3DKMT call failed"));   /* 不再写只有状态码的通用行 */
      fake.create2_nt = 0;

      fake.signal_cpu_nt = (NTSTATUS)0xC000000D;
      cap_begin();
      ret = pan_wddm_fence_signal_from_cpu(dev, &tl, 228);
      cap_end();
      CHECK(ret == -1);
      CHECK(cap_has("D3DKMTSignalSynchronizationObjectFromCpu failed: nt=0xC000000D "
                    "hDevice=0x4321 ObjectCount=1 ObjectHandleArray=[0x40004A80] "
                    "FenceValueArray=[228] current=[141] Flags=0x4"));

      /* 同一调用点、同一状态码：第 2、3 次不写完整的行，第 2 次写累计次数 */
      cap_begin();
      ret = pan_wddm_fence_signal_from_cpu(dev, &tl, 228);
      cap_end();
      CHECK(ret == -1);
      CHECK(!cap_has("ObjectHandleArray"));
      CHECK(cap_has("D3DKMTSignalSynchronizationObjectFromCpu failed again: "
                    "nt=0xC000000D, 2 times so far"));
      cap_begin();
      ret = pan_wddm_fence_signal_from_cpu(dev, &tl, 228);
      cap_end();
      CHECK(ret == -1 && cap_buf[0] == 0);   /* 第 3 次什么都不写 */
      cap_begin();
      ret = pan_wddm_fence_signal_from_cpu(dev, &tl, 228);
      cap_end();
      CHECK(cap_has("4 times so far"));

      /* 同一调用点换一个状态码（STATUS_ACCESS_DENIED）：照写完整的行 */
      fake.signal_cpu_nt = (NTSTATUS)0xC0000022;
      cap_begin();
      ret = pan_wddm_fence_signal_from_cpu(dev, &tl, 228);
      cap_end();
      CHECK(cap_has("FromCpu failed: nt=0xC0000022 hDevice=0x4321"));
      fake.signal_cpu_nt = 0;

      fake.wait_cpu_nt = (NTSTATUS)0xC000000D;
      cap_begin();
      ret = pan_wddm_fence_wait_from_cpu(dev, 1, &q, &two, false, OS_TIMEOUT_INFINITE);
      cap_end();
      CHECK(ret == -1);
      CHECK(cap_has("D3DKMTWaitForSynchronizationObjectFromCpu failed: nt=0xC000000D "
                    "hDevice=0x4321 ObjectCount=1 ObjectHandleArray=[0x400062C0] "
                    "FenceValueArray=[2] current=[0] hAsyncEvent="));
      CHECK(cap_has(" Flags=0x0"));
      fake.wait_cpu_nt = 0;

      fake.wait_gpu_nt = (NTSTATUS)0xC000000D;
      cap_begin();
      ret = pan_wddm_fence_wait_from_gpu(dev, 0x40002E00u, 2, both, both_vals);
      cap_end();
      CHECK(ret == -1);
      CHECK(cap_has("D3DKMTWaitForSynchronizationObjectFromGpu failed: nt=0xC000000D "
                    "hContext=0x40002E00 ObjectCount=2 "
                    "ObjectHandleArray=[0x40002BC0,0x40004A80] "
                    "MonitoredFenceValueArray=[7527,228] current=[7525,141]"));
      fake.wait_gpu_nt = 0;

      /* 等 0 的点被跳过：数组里只剩非 0 的那一个，当前值仍对得上 */
      {
         uint64_t skip_vals[2] = { 0, 228 };

         fake.wait_gpu_nt = (NTSTATUS)0xC0000022;
         cap_begin();
         ret = pan_wddm_fence_wait_from_gpu(dev, 0x40002E00u, 2, both, skip_vals);
         cap_end();
         CHECK(cap_has("ObjectCount=1 ObjectHandleArray=[0x40004A80] "
                       "MonitoredFenceValueArray=[228] current=[141]"));
         fake.wait_gpu_nt = 0;
      }

      /* 0xC000000D 时按重试规则带标志重发一次，失败行写最后一次的 Flags */
      fake.signal_gpu_nt = (NTSTATUS)0xC000000D;
      cap_begin();
      ret = pan_wddm_fence_signal_from_gpu(dev, 0x40002E00u, &tl, 274);
      cap_end();
      CHECK(ret == -1);
      CHECK(cap_has("D3DKMTSignalSynchronizationObjectFromGpu2 failed: nt=0xC000000D "
                    "hContext=0x40002E00 BroadcastContextCount=1 "
                    "ObjectCount=1 ObjectHandleArray=[0x40004A80] "
                    "MonitoredFenceValueArray=[274] current=[141] Flags=0x4"));
      fake.signal_gpu_nt = 0;

      /* 设备移除（0xC00002B6）仍折成 -ENODEV，失败行照写一次 */
      fake.signal_gpu_nt = (NTSTATUS)0xC00002B6;
      cap_begin();
      ret = pan_wddm_fence_signal_from_gpu(dev, 0x40002E00u, &tl, 274);
      cap_end();
      CHECK(ret == -ENODEV);
      CHECK(cap_has("FromGpu2 failed: nt=0xC00002B6"));
      fake.signal_gpu_nt = 0;
   }

   /* 7b. 6b2 的另一半：系统拒绝不带标志的信号，而重读的当前值（300）已不小于要发的
    *     值（228）——不重发，按失败返回（只有一次调用、Flags 为 0；失败行由第 7 项
    *     之后的计数行承担） */
   {
      uint64_t adhoc_mem = 300;
      struct pan_wddm_fence adhoc = { .handle = 0x40004A80u, .cpu_va = &adhoc_mem };
      unsigned before = fake.signal_cpu_cnt;

      fake.signal_cpu_reject_unflagged = true;
      cap_begin();
      ret = pan_wddm_fence_signal_from_cpu(dev, &adhoc, 228);
      cap_end();
      CHECK(ret == -1 && fake.signal_cpu_cnt == before + 1);
      CHECK(fake.signal_cpu_flags[SIG_RING(before)] == 0x0);
      fake.signal_cpu_reject_unflagged = false;
   }

   /* 8. 旧式栅栏（D3DDDI_FENCE）的 GPU 等与信号：union 填标量 FenceValue。
    *    开发板实测的同步对象句柄与取得值；上下文句柄取探针的组号 */
   {
      const D3DKMT_HANDLE h = 0x400037C0u;
      const uint64_t hctx = 0x40002E00u;

      fake.signal_gpu_scalar = true;

      fake.wait_gpu_cnt = 0;
      ret = pan_wddm_fence_wait_legacy_from_gpu(dev, hctx, h, 1);
      CHECK(ret == 0 && fake.wait_gpu_cnt == 1);
      CHECK(fake.wait_gpu_args.ObjectCount == 1);
      CHECK(fake.wait_gpu_handle == h);
      CHECK(fake.wait_gpu_args.FenceValue == 1);
      CHECK(fake.wait_gpu_hcontext == hctx);

      /* 等 0 是 no-op：不调内核 */
      fake.wait_gpu_cnt = 0;
      ret = pan_wddm_fence_wait_legacy_from_gpu(dev, hctx, h, 0);
      CHECK(ret == 0 && fake.wait_gpu_cnt == 0);

      fake.signal_gpu_cnt = 0;
      ret = pan_wddm_fence_signal_legacy_from_gpu(dev, hctx, h, 2);
      CHECK(ret == 0 && fake.signal_gpu_cnt == 1);
      CHECK(fake.signal_gpu_args.ObjectCount == 1);
      CHECK(fake.signal_gpu_args.BroadcastContextCount == 1);
      CHECK(fake.signal_gpu_handle == h);
      CHECK(fake.signal_gpu_args.FenceValue == 2);
      CHECK(fake.signal_gpu_args.Flags.Value == 0);
      CHECK(fake.signal_gpu_hcontext == hctx);

      /* 等待失败：原因行写调用名、nt、hContext、对象句柄与 FenceValue；
       * 同一调用点第二次只写计数行 */
      fake.wait_gpu_nt = (NTSTATUS)0xC000000D;
      cap_begin();
      ret = pan_wddm_fence_wait_legacy_from_gpu(dev, hctx, h, 1);
      cap_end();
      CHECK(ret == -1);
      CHECK(cap_has("D3DKMTWaitForSynchronizationObjectFromGpu failed: "
                    "nt=0xC000000D hContext=0x40002E00 ObjectCount=1 "
                    "ObjectHandleArray=[0x400037C0] FenceValue=1"));
      cap_begin();
      ret = pan_wddm_fence_wait_legacy_from_gpu(dev, hctx, h, 1);
      cap_end();
      CHECK(!cap_has("hContext=0x40002E00"));
      fake.wait_gpu_nt = 0;

      /* 信号失败：同上 */
      fake.signal_gpu_nt = (NTSTATUS)0xC000000D;
      cap_begin();
      ret = pan_wddm_fence_signal_legacy_from_gpu(dev, hctx, h, 1);
      cap_end();
      CHECK(ret == -1);
      CHECK(cap_has("D3DKMTSignalSynchronizationObjectFromGpu2 failed: "
                    "nt=0xC000000D hContext=0x40002E00 BroadcastContextCount=1 "
                    "ObjectCount=1 ObjectHandleArray=[0x400037C0] "
                    "FenceValue=1 Flags=0x0"));
      fake.signal_gpu_nt = 0;

      /* 硬件调度打开：两条原语都不调内核、回 -1，原因行写硬件队列 */
      pan_wddm_kmod_hw_sch_set(&wdev, PAN_WDDM_HW_SCH_ENABLED);
      CHECK(pan_wddm_fence_hw_sch_enabled(dev));
      fake.wait_gpu_cnt = 0;
      fake.signal_gpu_cnt = 0;
      cap_begin();
      ret = pan_wddm_fence_wait_legacy_from_gpu(dev, hctx, h, 1);
      CHECK(ret == -1 && fake.wait_gpu_cnt == 0);
      ret = pan_wddm_fence_signal_legacy_from_gpu(dev, hctx, h, 2);
      CHECK(ret == -1 && fake.signal_gpu_cnt == 0);
      cap_end();
      CHECK(cap_has("uses hardware queues"));
      pan_wddm_kmod_hw_sch_set(&wdev, PAN_WDDM_HW_SCH_UNDETERMINED);

      /* 只读查询：ENABLED 为真；DISABLED、PROBING、UNDETERMINED 都为假 */
      CHECK(!pan_wddm_fence_hw_sch_enabled(dev));
      pan_wddm_kmod_hw_sch_set(&wdev, PAN_WDDM_HW_SCH_ENABLED);
      CHECK(pan_wddm_fence_hw_sch_enabled(dev));
      pan_wddm_kmod_hw_sch_set(&wdev, PAN_WDDM_HW_SCH_DISABLED);
      CHECK(!pan_wddm_fence_hw_sch_enabled(dev));
      pan_wddm_kmod_hw_sch_set(&wdev, PAN_WDDM_HW_SCH_PROBING);
      CHECK(!pan_wddm_fence_hw_sch_enabled(dev));
      pan_wddm_kmod_hw_sch_set(&wdev, PAN_WDDM_HW_SCH_UNDETERMINED);
      CHECK(!pan_wddm_fence_hw_sch_enabled(dev));
      fake.signal_gpu_scalar = false;
   }

   /* 9. fence_rewind_retry_objects：批量信号被拒（STATUS_INVALID_PARAMETER）且
    *    未带 AllowFenceRewind 时，任意一个对象的当前值小于要发的值就要求带标志
    *    重发整批；带标志、其它状态码、全部对象已到点或 count=0 都返回 false。
    *    当前基线里它是只读判据（不改动、不截断传进来的数组）。 */
   {
      uint64_t vals_current[3] = { 10, 5, 7 };
      uint64_t vals_target[3] = { 10, 5, 7 };
      struct pan_wddm_fence objs[3] = {
         { .handle = 0x11, .cpu_va = &vals_current[0] },
         { .handle = 0x22, .cpu_va = &vals_current[1] },
         { .handle = 0x33, .cpu_va = &vals_current[2] },
      };
      struct pan_wddm_fence before[3];

      memcpy(before, objs, sizeof(objs));

      /* 非 INVALID_PARAMETER 一律不重试 */
      CHECK(!fence_rewind_retry_objects((NTSTATUS)0xC0000022, false, 3,
                                        objs, vals_target));
      CHECK(!fence_rewind_retry_objects(0, false, 3, objs, vals_target));
      CHECK(!fence_rewind_retry_objects((NTSTATUS)0xC0000001, false, 3,
                                        objs, vals_target));
      /* 已带标志不重试（即使仍有对象没到点） */
      vals_target[1] = 8;
      CHECK(!fence_rewind_retry_objects(ST_INVALID_PARAMETER, true, 3,
                                        objs, vals_target));
      /* 第一个对象已到点、第二个没到点：扫完整批，返回 true */
      CHECK(fence_rewind_retry_objects(ST_INVALID_PARAMETER, false, 3,
                                       objs, vals_target));
      /* 只有最后一个对象没到点：同样返回 true */
      vals_target[1] = 5;
      vals_target[2] = 8;
      CHECK(fence_rewind_retry_objects(ST_INVALID_PARAMETER, false, 3,
                                       objs, vals_target));
      /* 全部当前值 >= 目标值（含相等边界）：返回 false */
      vals_target[2] = 7;
      CHECK(!fence_rewind_retry_objects(ST_INVALID_PARAMETER, false, 3,
                                        objs, vals_target));
      /* 第一个就小于目标值：返回 true */
      vals_target[0] = 11;
      CHECK(fence_rewind_retry_objects(ST_INVALID_PARAMETER, false, 3,
                                       objs, vals_target));
      /* count=0：不发任何重试 */
      CHECK(!fence_rewind_retry_objects(ST_INVALID_PARAMETER, false, 0,
                                        objs, vals_target));
      /* 只读判据不改动传入的对象数组 */
      CHECK(memcmp(before, objs, sizeof(objs)) == 0);
   }

   if (fails)
      fprintf(stderr, "pan_wddm_fence_share_test: %u failure(s)\n", fails);
   else
      fprintf(stderr, "pan_wddm_fence_share_test: all checks passed\n");
   return fails ? 1 : 0;
}
