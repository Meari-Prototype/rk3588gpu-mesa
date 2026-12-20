/*
 * PresentKit.cpp -- GPU 交帧（blit 模型）路径的拷贝程序：D3D 用户态驱动一侧的设备
 * 分配与登记。
 *
 * 拷贝程序本身（三个计算着色器变体的 NIR 与编译、SHADER_PROGRAM / LOCAL_STORAGE
 * 两个描述符、三段模板流的排版与登记载荷）在两个前端共用的
 * src/panfrost/lib/kmod/pan_present_kit.c，D3D12 用户态驱动用同一份。本文件做
 * 只属于 D3D 用户态驱动的几步：
 *   1. 认 panfrost 屏、取 gpu_id 与 CSIF 的两个寄存器数，交 pan_present_kit_compile
 *      核架构与 CSIF 并编译（不合格时不申请分配）；
 *   2. 经 D3DDDI 回调申请一段 16 KiB 的设备分配、映射进本进程的 GPU 地址空间并
 *      驻留，锁出 CPU 地址交给 pan_present_kit_layout 写入；
 *   3. PresentKit_RegisterOwner 按 pan_present_kit_fill_reg 填好的载荷经
 *      pfnEscapeCb 登记给交帧回调使用的上下文（Escape 0xC41，第 2 版）。
 * 任一步失败都写日志（对象、字段、取值），调用方（Device.cpp）放弃整个进程的
 * 拷贝程序：此后每次交帧都走 GDI 读回。
 *
 * 软件屏（softpipe）不建拷贝程序：PresentKit_Create 返回 NULL，交帧路径沿用 GDI
 * 读回。架构不是 v10 的 panfrost GPU 同样返回 NULL，原因写进日志。
 *
 * D3D9 前端（D3D9Resource.cpp）也用这套拷贝程序：每台 D3D9 设备第一次交 Blt 帧时
 * 建一套，经 PresentKit_RegisterOwner 登记给它交帧用的上下文，成功行带 owner=d3d9；
 * D3D10/11 一侧（Device.cpp）同样经它登记，成功行带 owner=d3d10。两个前端都在
 * 交帧上下文换了之后重新登记。
 *
 * SPDX-License-Identifier: MIT
 * 文档：D3D-PRES-BLT
 */

#include "DriverIncludes.h"
#include "Debug.h"
#include "PresentKit.h"
#include "PresentKitScreen.h"   /* 认 panfrost 屏的厂商串比对（与单测同源） */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stddef.h>
#include "rk3588gpu_wddm.h"   /* driver/ 经 -I 引入（frontends meson.build） */
#include "rk3588gpu_uapi.h"   /* 登记的载荷 RKG_PRESENT_BLT_REG 与 Escape 码 0xC41 */
#include "drm-uapi/panthor_drm.h"              /* CSIF 的 cs_reg_count / unpreserved_cs_reg_count */
#include "panfrost/lib/kmod/panthor_kmod.h"    /* panthor_kmod_get_csif_props（与内核同源） */
#include "panfrost/lib/kmod/pan_present_kit.h" /* 两个前端共用的拷贝程序 */

/* pan_screen.h 里的结构按架构展开；本文件只取 panfrost_device 的 kmod 一项。 */
#define PAN_ARCH 10
#include "genxml/gen_macros.h"
#include "panfrost/model/pan_model.h"
#include "gallium/drivers/panfrost/pan_screen.h"

/* 交帧用的运行时上下文句柄（panfrost 的组）。同一个函数是 DxgiFns.cpp 的交帧路
 * （DxgiFns.cpp 的 PresentCbSubmit 填 DXGIDDICB_PRESENT.hContext）用的那个，所以本
 * 驱动登记的就是交帧用的上下文。它在 driver_panfrost 里，PresentKit.cpp 只在
 * "编进 panfrost" 的构建里编译（frontends/d3d10umd/meson.build），与
 * targets/d3d10umd 给 DLL 链 driver_panfrost 的条件相同，所以这里不必像
 * DxgiFns.cpp 那样带 /alternatename 的空实现。 */
extern "C" void *panfrost_wddm_context_runtime_hcontext(struct pipe_context *pctx);

static_assert(PAN_PRESENT_KIT_ALLOC_BYTES % 4096u == 0u,
              "the kit allocation must be whole pages (SizeInPages = bytes / 4096)");

struct PresentKit
{
   bool ready;

   /* 映射与上传用；拆设备时用同一组回调释放 */
   const D3DDDI_DEVICECALLBACKS *cb;
   HANDLE hrt;
   D3DKMT_HANDLE paging_queue;
   D3DKMT_HANDLE paging_sync;
   volatile UINT64 *paging_cpu;
   D3DKMT_HANDLE alloc;
   D3DGPU_VIRTUAL_ADDRESS base_va;
   uint32_t alloc_size;

   struct pan_present_kit core;   /* 排版好的拷贝程序（共用部分写的） */
   HANDLE h_adapter;              /* Escape 回调的首参（OPENADAPTER 的 hRTAdapter） */
};

/* 共用部分的日志行写进本驱动的日志。 */
static void
pk_log(void *ctx, const char *line)
{
   (void)ctx;
   DebugPrintf("%s\n", line);
}

/* ------------------------------------------------------------------------ */
/* 设备分配：一段 VA + CPU 映射                                              */
/* ------------------------------------------------------------------------ */

struct pk_upload
{
   const D3DDDI_DEVICECALLBACKS *cb;
   HANDLE hrt;
   D3DKMT_HANDLE paging_queue;
   D3DKMT_HANDLE paging_sync;
   volatile UINT64 *paging_cpu;
};

static bool
pk_wait_paging(struct pk_upload *up, UINT64 value)
{
   D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w;
   HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
   DWORD wr;

   if (!ev) {
      DebugPrintf("present kit: CreateEvent failed gle=%lu\n",
                  (unsigned long)GetLastError());
      return false;
   }
   memset(&w, 0, sizeof w);
   w.ObjectCount = 1;
   w.ObjectHandleArray = &up->paging_sync;
   w.FenceValueArray = &value;
   w.hAsyncEvent = ev;
   if (FAILED(up->cb->pfnWaitForSynchronizationObjectFromCpuCb(up->hrt, &w))) {
      DebugPrintf("present kit: paging wait refused fence=%llu\n",
                  (unsigned long long)value);
      CloseHandle(ev);
      return false;
   }
   wr = WaitForSingleObject(ev, 10000);
   CloseHandle(ev);
   if (wr != WAIT_OBJECT_0) {
      DebugPrintf("present kit: paging fence %llu wait=%lu (timeout or failed)\n",
                  (unsigned long long)value, (unsigned long)wr);
      return false;
   }
   return true;
}

/* 拆拷贝程序的分配与分页队列。GPU 地址不显式释放：分配销毁时它的全部虚拟地址
 * 随之释放，用户态驱动不必解除映射 [参考: ext-src/windows-driver-docs/
 * windows-driver-docs-pr/display/per-process-gpu-virtual-address-spaces.md:16]。
 * 显式 FreeGpuVirtualAddress 会立即解除映射，而队列上可能还有此前交出、由内核
 * CALL 进这段地址的 Blt 呈现；Deallocate2 由系统延后到引用它的工作完成（功能规范
 * 6.4.2 节：销毁分配前先提交即可）。 */
static void
pk_paging_teardown(struct PresentKit *kit, const D3DDDI_DEVICECALLBACKS *cb,
                   HANDLE hrt)
{
   if (kit->alloc && cb->pfnDeallocate2Cb) {
      D3DDDICB_DEALLOCATE2 d;
      memset(&d, 0, sizeof d);
      d.hResource = NULL;
      d.NumAllocations = 1;
      d.HandleList = &kit->alloc;
      cb->pfnDeallocate2Cb(hrt, &d);
   }
   if (kit->paging_queue && cb->pfnDestroyPagingQueueCb) {
      D3DDDI_DESTROYPAGINGQUEUE dq;
      memset(&dq, 0, sizeof dq);
      dq.hPagingQueue = kit->paging_queue;
      cb->pfnDestroyPagingQueueCb(hrt, &dq);
   }
   kit->base_va = 0;
   kit->alloc = 0;
   kit->paging_queue = 0;
}

/* 申请一段 16 KiB 的设备分配（4 KiB 一页放不下三个变体）、映射出一个
 * GPU VA 并且驻留好；成功时 kit 里留下 alloc / base_va / paging_queue。 */
static bool
pk_upload_open(struct PresentKit *kit, const D3DDDI_DEVICECALLBACKS *cb,
               HANDLE hrt)
{
   struct pk_upload up;
   D3DDDICB_CREATEPAGINGQUEUE pq;
   D3DDDICB_ALLOCATE a;
   D3DDDI_ALLOCATIONINFO2 ai;
   D3DDDI_MAPGPUVIRTUALADDRESS m;
   D3DDDI_MAKERESIDENT mr;
   RKG_ALLOC_PRIV2 priv;
   D3DKMT_HANDLE list[1];
   HRESULT hr;

   if (!cb->pfnCreatePagingQueueCb || !cb->pfnAllocateCb ||
       !cb->pfnMapGpuVirtualAddressCb || !cb->pfnMakeResidentCb ||
       !cb->pfnLock2Cb || !cb->pfnUnlock2Cb ||
       !cb->pfnDeallocate2Cb || !cb->pfnWaitForSynchronizationObjectFromCpuCb) {
      DebugPrintf("present kit: a WDDM2 callback is NULL (alloc/map/resident/lock)\n");
      return false;
   }

   memset(&pq, 0, sizeof pq);
   pq.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
   pq.PhysicalAdapterIndex = 0;
   hr = cb->pfnCreatePagingQueueCb(hrt, &pq);
   if (FAILED(hr) || !pq.hPagingQueue) {
      DebugPrintf("present kit: pfnCreatePagingQueueCb hr=0x%08lx\n",
                  (unsigned long)hr);
      return false;
   }
   kit->paging_queue = pq.hPagingQueue;
   kit->paging_sync = pq.hSyncObject;
   kit->paging_cpu = (volatile UINT64 *)pq.FenceValueCPUVirtualAddress;

   memset(&priv, 0, sizeof priv);
   priv.Base.Magic = RKG_ALLOC_PRIV_MAGIC;
   priv.Base.Version = (uint16_t)RKG_ALLOC_PRIV_VERSION_2;
   priv.Base.Label = ((uint64_t)GetCurrentProcessId() << 32) | 0x424C5400ull; /* 'BLT' */
   priv.Size = PAN_PRESENT_KIT_ALLOC_BYTES;
   memset(&ai, 0, sizeof ai);
   ai.pPrivateDriverData = &priv;
   ai.PrivateDriverDataSize = (UINT)sizeof priv;
   memset(&a, 0, sizeof a);
   a.hResource = NULL;
   a.NumAllocations = 1;
   a.pAllocationInfo2 = &ai;
   hr = cb->pfnAllocateCb(hrt, &a);
   if (FAILED(hr) || !ai.hAllocation) {
      DebugPrintf("present kit: pfnAllocateCb hr=0x%08lx size=%u\n",
                  (unsigned long)hr, PAN_PRESENT_KIT_ALLOC_BYTES);
      pk_paging_teardown(kit, cb, hrt);
      return false;
   }
   kit->alloc = ai.hAllocation;
   kit->alloc_size = PAN_PRESENT_KIT_ALLOC_BYTES;

   memset(&m, 0, sizeof m);
   m.hPagingQueue = kit->paging_queue;
   m.hAllocation = kit->alloc;
   m.SizeInPages = PAN_PRESENT_KIT_ALLOC_BYTES / 4096;
   m.Protection.Write = 1;
   m.Protection.Execute = 1;   /* 代码段要从这里取 */
   hr = cb->pfnMapGpuVirtualAddressCb(hrt, &m);
   if ((FAILED(hr) && hr != E_PENDING) || !m.VirtualAddress) {
      DebugPrintf("present kit: pfnMapGpuVirtualAddressCb hr=0x%08lx pages=%u\n",
                  (unsigned long)hr, m.SizeInPages);
      pk_paging_teardown(kit, cb, hrt);
      return false;
   }
   kit->base_va = m.VirtualAddress;

   memset(&mr, 0, sizeof mr);
   list[0] = kit->alloc;
   mr.hPagingQueue = kit->paging_queue;
   mr.NumAllocations = 1;
   mr.AllocationList = list;
   hr = cb->pfnMakeResidentCb(hrt, &mr);
   if (FAILED(hr) && hr != E_PENDING) {
      DebugPrintf("present kit: pfnMakeResidentCb hr=0x%08lx\n", (unsigned long)hr);
      pk_paging_teardown(kit, cb, hrt);
      return false;
   }

   up.cb = cb;
   up.hrt = hrt;
   up.paging_queue = kit->paging_queue;
   up.paging_sync = kit->paging_sync;
   up.paging_cpu = kit->paging_cpu;
   if (mr.PagingFenceValue && !pk_wait_paging(&up, mr.PagingFenceValue)) {
      pk_paging_teardown(kit, cb, hrt);
      return false;
   }
   if (m.PagingFenceValue > mr.PagingFenceValue &&
       !pk_wait_paging(&up, m.PagingFenceValue)) {
      pk_paging_teardown(kit, cb, hrt);
      return false;
   }
   return true;
}

/* ------------------------------------------------------------------------ */
/* 对外接口                                                                  */
/* ------------------------------------------------------------------------ */

static bool
pk_screen_is_panfrost(struct pipe_screen *screen)
{
   const char *vendor;

   if (!screen || !screen->get_device_vendor) {
      DebugPrintf("present kit: screen=%p get_device_vendor=%s; the present path "
                  "keeps GDI readback\n", (void *)screen,
                  (screen && screen->get_device_vendor) ? "set" : "NULL");
      return false;
   }
   vendor = screen->get_device_vendor(screen);
   if (!ScreenVendorIsPanfrost(vendor)) {
      DebugPrintf("present kit: screen vendor %s is not panfrost; the present path "
                  "keeps GDI readback\n", vendor ? vendor : "(null)");
      return false;
   }
   return true;
}

struct PresentKit *
PresentKit_Create(struct pipe_screen *screen, const D3DDDI_DEVICECALLBACKS *cb,
                  HANDLE hDevice)
{
   struct PresentKit *kit;
   struct pan_present_kit_program *program;
   struct panfrost_device *dev;
   const struct drm_panthor_csif_info *csif;
   D3DDDICB_LOCK2 lk;
   D3DDDICB_UNLOCK2 un;
   HRESULT hr;
   uint32_t gpu_id;
   bool built;

   if (!pk_screen_is_panfrost(screen))
      return NULL;   /* 原因由 pk_screen_is_panfrost 写出 */
   if (!cb) {
      DebugPrintf("present kit: no D3DDDI_DEVICECALLBACKS (cb=NULL, screen=%p); "
                  "not building the copy program\n", (void *)screen);
      return NULL;
   }

   dev = pan_device(screen);
   gpu_id = dev->kmod.dev->props.gpu_id;

   /* 参数指针的寄存器号由共用部分按 CSIF 的两个数算，与内核同源。 */
   csif = panthor_kmod_get_csif_props(dev->kmod.dev);
   if (!csif) {
      DebugPrintf("present kit: dev=%p gave no CSIF props (cs_reg_count unknown); "
                  "not building the copy program\n", (void *)dev->kmod.dev);
      return NULL;
   }

   /* 先核架构与 CSIF、编译三个变体，再申请分配：不合格时不建分页队列、不申请、
    * 不驻留，原因行就是共用部分写的那一行（例如 gpu_id=… is arch …）。 */
   program = pan_present_kit_compile(gpu_id, csif->cs_reg_count,
                                     csif->unpreserved_cs_reg_count, pk_log,
                                     NULL);
   if (!program)
      return NULL;

   kit = (struct PresentKit *)calloc(1, sizeof *kit);
   if (!kit) {
      DebugPrintf("present kit: calloc(%u B) for struct PresentKit returned NULL; "
                  "not building the copy program\n", (unsigned)sizeof *kit);
      pan_present_kit_program_free(program);
      return NULL;
   }
   kit->cb = cb;
   kit->hrt = hDevice;

   if (!pk_upload_open(kit, cb, hDevice)) {
      pan_present_kit_program_free(program);
      PresentKit_Destroy(kit);
      return NULL;
   }

   /* 锁出 CPU 地址，由共用部分排版并写入代码、描述符与模板流。 */
   memset(&lk, 0, sizeof lk);
   lk.hAllocation = kit->alloc;
   hr = cb->pfnLock2Cb(hDevice, &lk);
   if (FAILED(hr) || !lk.pData) {
      DebugPrintf("present kit: pfnLock2Cb hr=0x%08lx\n", (unsigned long)hr);
      pan_present_kit_program_free(program);
      PresentKit_Destroy(kit);
      return NULL;
   }
   built = pan_present_kit_layout(program, kit->base_va, lk.pData,
                                  kit->alloc_size, &kit->core, pk_log, NULL);
   pan_present_kit_program_free(program);
   memset(&un, 0, sizeof un);
   un.hAllocation = kit->alloc;
   cb->pfnUnlock2Cb(hDevice, &un);
   if (!built) {
      PresentKit_Destroy(kit);
      return NULL;
   }

   kit->ready = true;
   return kit;
}

void
PresentKit_Destroy(struct PresentKit *kit)
{
   if (!kit)
      return;
   /* 释放顺序：分配 → 分页队列（GPU 地址随分配释放）。 */
   if (kit->cb)
      pk_paging_teardown(kit, kit->cb, kit->hrt);
   if (kit->base_va)
      DebugPrintf("present kit: destroy left va=0x%llx unreleased\n",
                  (unsigned long long)kit->base_va);
   free(kit);
}

/* ------------------------------------------------------------------------ */
/* 登记：三段模板流交给交帧用的上下文（Escape 0xC41，第 2 版）   */
/* ------------------------------------------------------------------------ */

/* 登记载荷的入参（信封 32 B + RKG_PRESENT_BLT_REG 48 B = 80 B，8 对齐）。 */
struct pk_reg_req
{
   rkgpu_esc_hdr hdr;
   RKG_PRESENT_BLT_REG reg;
};

/* D3D9 前端按 WIN7 档编，传进 PresentKit_Create 的回调表是到 WDDM2_1_2 块
 * （pfnReclaimAllocations3Cb）为止的前缀副本（D3D9Device::rt_callbacks）。本文件读
 * 的回调必须都落在这段前缀里，否则 D3D9 那一侧读到的是副本之外的内存。 */
#define PRESENT_KIT_CB_PREFIX_END \
   (offsetof(D3DDDI_DEVICECALLBACKS, pfnReclaimAllocations3Cb) + sizeof(void *))
#define PRESENT_KIT_CB_IN_PREFIX(m) \
   static_assert(offsetof(D3DDDI_DEVICECALLBACKS, m) + sizeof(void *) <= \
                    PRESENT_KIT_CB_PREFIX_END, \
                 #m " must be inside the WDDM2_1_2 callback prefix the D3D9 front end passes")
PRESENT_KIT_CB_IN_PREFIX(pfnAllocateCb);
PRESENT_KIT_CB_IN_PREFIX(pfnEscapeCb);
PRESENT_KIT_CB_IN_PREFIX(pfnMakeResidentCb);
PRESENT_KIT_CB_IN_PREFIX(pfnWaitForSynchronizationObjectFromCpuCb);
PRESENT_KIT_CB_IN_PREFIX(pfnCreatePagingQueueCb);
PRESENT_KIT_CB_IN_PREFIX(pfnDestroyPagingQueueCb);
PRESENT_KIT_CB_IN_PREFIX(pfnLock2Cb);
PRESENT_KIT_CB_IN_PREFIX(pfnUnlock2Cb);
PRESENT_KIT_CB_IN_PREFIX(pfnMapGpuVirtualAddressCb);
PRESENT_KIT_CB_IN_PREFIX(pfnDeallocate2Cb);

/* 把三段模板流的地址与长度交给 hContext 这个上下文。第 2 版载荷：转换模板流只登
 * 长度（Reserved 字段），地址由内核按 SwapVa + align64(SwapSize) 派生。hAdapter 是
 * pfnEscapeCb 的首参（OPENADAPTER 给的 hRTAdapter），pipe 是交帧用的 pipe
 * 上下文，句柄从它取。成功返回 true；失败写原因（对象、字段、取值）并返回 false，
 * 调用方决定这个进程怎么退（D3D10/11 退返回 GDI 读回）。 */
bool
PresentKit_RegisterOwner(struct PresentKit *kit, HANDLE hAdapter,
                         struct pipe_context *pipe, const char *owner,
                         void **out_context)
{
   struct pk_reg_req req;
   D3DDDICB_ESCAPE esc;
   HANDLE hctx;
   HRESULT hr;
   const char *why = NULL;

   if (!kit || !kit->ready) {
      DebugPrintf("present kit: register: kit=%p ready=%u (no copy program was "
                  "built); the present path keeps gdi_readback\n", (void *)kit,
                  kit && kit->ready ? 1u : 0u);
      return false;
   }
   if (!kit->cb || !kit->cb->pfnEscapeCb) {
      DebugPrintf("present kit: register: cb=%p pfnEscapeCb=%s; the present path "
                  "keeps gdi_readback\n", (const void *)kit->cb,
                  (kit->cb && kit->cb->pfnEscapeCb) ? "set" : "NULL");
      return false;
   }
   hctx = panfrost_wddm_context_runtime_hcontext(pipe);
   if (!hctx) {
      /* 交帧用的句柄取不到：登记无从谈起，也不能登记到别的上下文 */
      DebugPrintf("present kit: register: no runtime hContext for pipe=%p (the "
                  "present callback would have the same value); the present path "
                  "keeps gdi_readback\n", (void *)pipe);
      return false;
   }

   memset(&req, 0, sizeof req);
   req.hdr.magic = RKGPU_ESC_MAGIC;
   req.hdr.abi = RKGPU_WDDM_ABI_VERSION;
   req.hdr.total_size = (uint32_t)sizeof req;
   req.hdr.args_size = (uint32_t)sizeof req.reg;
   req.hdr.status = 0;
   req.hdr.code = RKGPU_FN_PRESENT_BLT_REG;
   req.hdr.user_tag = 0;

   /* 载荷由共用部分按排版填好，并先核内核会核的几条（长度上限、VA 非 0、派生地址
    * 与排版一致）；不成立就不发 Escape，原因与内核日志里的字段名一致。 */
   why = pan_present_kit_fill_reg(&kit->core, &req.reg);
   if (why) {
      DebugPrintf("present kit: register refused: %s: template %llx/%u swap %llx/%u "
                  "conv %llx/%u (limit %u); the present path keeps gdi_readback\n",
                  why,
                  (unsigned long long)req.reg.TemplateVa, req.reg.TemplateSize,
                  (unsigned long long)req.reg.SwapVa, req.reg.SwapSize,
                  (unsigned long long)kit->core.tpl[2].va, req.reg.Reserved,
                  RKG_PRESENT_BLT_TEMPLATE_MAX);
      return false;
   }

   memset(&esc, 0, sizeof esc);
   esc.hDevice = (HANDLE)kit->hrt;
   esc.Flags.HardwareAccess = 0;   /* 0xC41 是渲染级 Level 0 */
   esc.pPrivateDriverData = &req;
   esc.PrivateDriverDataSize = (UINT)sizeof req;
   esc.hContext = hctx;

   kit->h_adapter = hAdapter;
   hr = kit->cb->pfnEscapeCb(hAdapter, &esc);
   if (FAILED(hr)) {
      DebugPrintf("present kit: register FAILED: escape 0x%03x (device=%p context=%p) "
                  "hr=0x%08lx, envelope status=0x%08x; the whole process falls back "
                  "to gdi_readback\n", RKGPU_FN_PRESENT_BLT_REG, (void *)kit->hrt,
                  (void *)hctx, (unsigned long)hr, (unsigned)req.hdr.status);
      return false;
   }
   if (req.hdr.status != 0) {
      DebugPrintf("present kit: register FAILED: escape 0x%03x (device=%p context=%p) "
                  "returned status=0x%08x (the kernel refused the registration); the "
                  "whole process falls back to gdi_readback\n",
                  RKGPU_FN_PRESENT_BLT_REG, (void *)kit->hrt, (void *)hctx,
                  (unsigned)req.hdr.status);
      return false;
   }

   /* owner 为空（D3D10/11）时行尾不加东西，与不带 owner 的行逐字相同 */
   DebugPrintf("present kit: registered with context=%p device=%p version=%u "
               "template=%llx/%u swap=%llx/%u conv=%llx/%u group=%u src_fmt=%u%s%s\n",
               (void *)hctx, (void *)kit->hrt, (unsigned)req.reg.Version,
               (unsigned long long)req.reg.TemplateVa, req.reg.TemplateSize,
               (unsigned long long)req.reg.SwapVa, req.reg.SwapSize,
               (unsigned long long)kit->core.tpl[2].va, req.reg.Reserved,
               req.reg.GroupSize, (unsigned)req.reg.SrcFormat,
               owner ? " owner=" : "", owner ? owner : "");
   if (out_context)
      *out_context = (void *)hctx;
   return true;
}

