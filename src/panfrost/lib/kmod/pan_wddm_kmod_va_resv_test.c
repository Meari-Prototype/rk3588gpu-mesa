/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 自管 GPU VA 区间向 VidMm 预留的 PC 单测（meson test，仅 x64 host）。
 * 用真的 pan_wddm_kmod.c / pan_kmod.c（链 libpankmod_lib），传输层换成下面这张
 * 假表。假表演一个进程在一个适配器上的 GPU 地址空间（VidMm 那一侧）：区间有
 * "预留"与"映射"两种，两个 kmod 设备共用它，靠 xctx 区分是谁调的。rk3588gpu-win
 *  起预留进程级共用（同一进程、同一适配器上所有不带 AUTO_VA 的 VM 一份），
 * 假 VidMm 也准备两个实例：两个适配器各一张地址空间、各一份预留。
 *
 * 开发板的事：vkswap 在会话 1 运行，Vulkan 逻辑设备先按显式地址映射了堆顶的
 * 一批 BO；随后 WSI 在同一进程建 D3D11 设备，D3D 用户态驱动按 BaseAddress 0
 * 映射，VidMm 把它的 11 块小分配放进了 Vulkan 堆里一个还没用到的空洞
 * [0xFFF00000, 0xFFF1D000)；交换链图像导入被拒、退回软件路径后，Vulkan 的
 * 命令流池按显式地址要 0xFFF1C000 起 64 KiB，D3DKMTMapGpuVirtualAddress 回
 * 0xC0000001。
 *
 * 同进程第二个逻辑设备（ 的由头）：CTS 的 Win32 平台层先建 OpenGL 上下文，
 * zink 因此先建一个 PanVK 设备并占住预留；测试自己的设备预留 [1 GiB, 4 GiB)
 * 失败（0xC0000001），之后两个设备按显式地址映射到同一段互相覆盖，释放时
 * 0xC000000D。
 *
 * 假 VidMm 的自动选址照开发板的落点推出 [推断]：先在已有页表（有映射的 2 MiB
 * 叶表）里按地址从低到高找第一个放得下的空洞，找不到再从 0x10000 起找最低的
 * 空洞。这条规则按原样重放开发板的序列，得到的地址与开发板逐个相同：11 块小分配
 * 落在 0xFFF00000～0xFFF1C000，三张 1920x1061 纹理落在 0x10200000、0x109C6000、
 * 0x1118C000。
 *
 * 假 VidMm 的释放规则取自开发板实验（驱动包，会话 0）
：
 *   - 地址空间由"块"组成：一块预留，或一块不在预留里的独立映射。映射落在
 *     预留里时不成块，只是预留里的一段。
 *   - Free 按块释放：BaseAddress 必须是某块的起点，整块放掉，Size 不核对；
 *     不是块的起点回 0xC000000D。所以预留里的映射按自己的地址 Free 回
 *     0xC000000D（开发板 vkinterop、vkswap 退出时的失败），按预留起点 Free
 *     会把整段预留连同里面的映射一起放掉。
 *   - 按 NoAccess、hAllocation 0 映射预留里的一段：回 0，这一段仍属预留。
 *   - 往预留里已有映射的地方再映射：接受，替换原映射。
 *   - 预留的起点要 64 KiB 对齐，否则 0xC000000D；区间不空闲回 0xC0000001。
 *
 * 映射地址的折算：开发板序列的地址是旧实现（整段一个堆）打出来的。 起
 * 每个逻辑设备的堆是分到的子区间，PanVK 的 util_vma_heap 从自己区间的顶部
 * 往下分配，测试按"距堆顶的偏移"把开发板地址折算进子区间，序列的相对布局
 * 不变；不预留（折算回到原区间）与区间不匹配的旧路径折算是恒等，开发板地址
 * 按原样输入。堆区间用 pan_wddm_kmod_vm_explicit_va_range 取回，与 PanVK
 * 建逻辑设备后的取法相同。
 *
 * 覆盖：
 *   0. 假 VidMm 按原样重放开发板实验，回码与开发板逐条相同。
 *   1. 不预留：重放开发板的序列，D3D 的小分配落进 Vulkan 堆的
 *      空洞，Vulkan 映射 0xFFF1C000 失败——与开发板相同；UNMAP 走 Free。
 *   2. 整窗预留：第一个逻辑设备的 VM 建立时把 [4 GiB, 8 GiB)
 *      整窗向 VidMm 预留，堆是 [4 GiB + 32 MiB, 8 GiB)；同一序列下 D3D 的分配
 *      全部落在 1 GiB 以下，Vulkan 的每一次映射都成功，两个设备不重叠。
 *   3. 整窗里的 UNMAP（开发板 vkswap 退出时失败的 0xFFFD0000）：不调 Free，按
 *      NoAccess 重新映射；这一段仍是预留，D3D 的自动映射不落进来，Vulkan
 *      再映射照样成功。
 *   4. 开发板 vkinterop 的映射序列，释放 0xFFF60000（开发板失败的那一次）与导入
 *      纹理 0xFFFA0000 都成功；VM 销毁时按窗口起点 Free 整窗，里面漏下的映射
 *      一起放掉。
 *   5. UNMAP 的地址正好是堆起点（窗起点 + 32 MiB）：预留与别的映射都还在，
 *      窗下界的 32 MiB 仍是预留。
 *   6. 往整窗里映射一段不被接受：唯一的 VM 第一次映射失败时放掉整窗、重试成功，
 *      本进程此后退回 [1 GiB, 4 GiB)；之后 UNMAP 走 Free。
 *   6b. 唯一的 VM 第一次映射因内存不足失败（STATUS_NO_MEMORY、
 *      STATUS_GRAPHICS_NO_VIDEO_MEMORY 各一次）：不放整窗、不记退路，失败正常
 *      上报，原因行每个进程只写一次；内存不足消失后下一次映射落在整窗里，
 *      同进程之后的逻辑设备仍取第一窗。
 *   7. 同进程第二个逻辑设备（ 起共用一个池）：取下一个整窗 [8 GiB,
 *      12 GiB)，两个设备的堆不重叠；两个设备交错映射与解除，一个设备解除的
 *      地址不影响另一个设备的映射；后建的先销毁、先建的先销毁都不放预留，
 *      最后一个销毁时把两个窗都放掉，同进程下一个逻辑设备能再预留第一窗。
 *   8. 窗口分尽：64 个 VM 用掉 64 个整窗，第 65 个建 VM 失败；全部销毁后整段
 *      放掉，回收后再来一个设备又分到第一窗。
 *   8b. 开发板一致性测试的 9 个逻辑设备（缺省设备加 8 个线程各一个）各取一窗，
 *      前 8 窗的地址与开发板日志相同，第 9 个取 [36 GiB, 40 GiB)；接着开到 64 个，
 *      最高一窗止于 260 GiB，不出前 512 GiB；第 65、66 个失败而原因只写一次；
 *      销毁中间一个之后，新设备复用同一窗、不再向 VidMm 预留。
 *   9. 两个适配器：各自的池各预留各放，互不影响。
 *   10. 第一次映射失败时还有别的 VM 在用：不放预留、失败正常上报；别的 VM
 *       销毁后剩一个 VM，再失败才放掉整窗并重试。
 *   11. 请求区间不再作池的键：同一适配器上带不同请求区间建的 VM 仍用同一个池
 *       的下一窗（PanVK 在退路前后请求的区间不同）。
 *   12. VidMm 拒绝 4 GiB 以上的预留：退回 [1 GiB, 4 GiB) 的预留也失败时照旧
 *       不预留，映射正常，UNMAP 走 Free。
 *   13. 开发板 llama.cpp 的用量在一个整窗里都不失败（ 的由头）：
 *       llama-completion（已用 0x9AD570C0 后要 0x980000 的线程栈池）与
 *        的两组用量（llama-bench、Ollama）都映射成功。
 *   14. 4 GiB 以上的预留失败时退回：整段预留 [1 GiB, 4 GiB)，
 *       第一个设备按定值分到 2.5 GiB，用户 VA 区间两边都回到 [1 GiB, 4 GiB)。
 *   14b. 退路的整段分给 6 个逻辑设备后分完：之后每一次建 VM 都失败（不照建
 *       一个堆为整段、与已分子区间重叠的 VM），原因行只写一次，不再重新预留；
 *       销毁一个设备后，下一个设备复用它放回的子区间。
 *   15. 整窗里第一次显式映射失败时同样退回 [1 GiB, 4 GiB)：本进程之后建的逻辑
 *       设备走整段预留与切分。
 *   16. 回调传输的运行时设备没有 LUID（0）：地址池与退路记录用运行时适配器句柄
 *       作键。同一个句柄上的设备共用一份池，换了句柄各取第一窗；LUID 非 0 时
 *       LUID 优先（KMT 传输仍是按 LUID 分池）。
 *   17. 运行时没有给预留回调（PAN_WDDM_NT_ENTRY_ABSENT）：不预留、不进
 *       [1 GiB, 4 GiB) 的退路、建 VM 仍然成功；回调恢复后同一个键仍从第一窗起
 *       预留，池没有留下。
 *   18. 只有 GPU 地址的分配（平铺资源的身份分配）：按资源由 VidMm 选址预留一段、
 *       建一块不建 CPU 映射的分配，两段不重叠，销毁时按预留起点整段放掉；
 *       预留失败、传输没有预留入口或运行时的预留回调为 NULL
 *       （PAN_WDDM_NT_ENTRY_ABSENT）时不建分配。
 *   19. 设备移除（整卡复位）之后的收尾：开发板上解除映射回 0xC00002B6 的那
 *       一段按原样输入，UNMAP 返回 0、原因行每个设备只写一次；设备没有移除时
 *       0xC000000D 仍返回 -1；销毁 BO、VM 与设备不失败；移除后的映射失败与
 *       预留失败不使本进程退回 [1 GiB, 4 GiB)。
 * 文档：UMC-KMOD-DEV
 */

#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <windows.h>

#include "util/macros.h"   /* ARRAY_SIZE */

#include "pan_kmod.h"
#include "pan_wddm_kmod.h"
#include "pan_wddm_xport.h"

#define VK_VA_START   0x40000000ull
#define VK_VA_END     0x100000000ull
#define PAGE          4096ull
#define PT_SPAN       0x200000ull       /* 一张叶表覆盖 2 MiB */
#define LOW_START     0x10000ull        /* VidMm 自动选址的下界（开发板最低落点） */

/* 整窗：第一窗从 4 GiB 起，每窗 4 GiB，下界 32 MiB 不用 */
#define WIN_SIZE      0x100000000ull
#define WIN_BASE      0x100000000ull
#define WIN_BOTTOM    0x2000000ull
#define WIN(i)        (WIN_BASE + (uint64_t)(i) * WIN_SIZE)
#define WIN_END(i)    (WIN(i) + WIN_SIZE)
#define WIN_HEAP(i)   (WIN(i) + WIN_BOTTOM)
#define WIN_MAX       64u
/* 整窗都要落在前 512 GiB（GPU 页表根表的第 0 项）里，见 pan_wddm_kmod.c 的
 * PAN_WDDM_VA_WINDOW_LIMIT */
#define WIN_LIMIT     (512ull << 30)
#define WIN_SLOTS     ((WIN_LIMIT - WIN_BASE) / WIN_SIZE)   /* 127 */

/* PanVK 的堆下界（panvk_vX_device.c 的 PANVK_VA_RESERVE_BOTTOM） */
#define PANVK_BOTTOM  0x2000000ull

/* KMD 在建进程时预留的 [2 MiB, 258 MiB)，用户模式不能映射 */
#define KMD_RESV_START 0x200000ull
#define KMD_RESV_END   0x10200000ull

/* 开发板原值 */
#define NT_UNSUCCESSFUL       ((NTSTATUS)0xC0000001L)
#define NT_INVALID_PARAMETER  ((NTSTATUS)0xC000000DL)
/* 设备移除后内核调用的回码 [开发板实测: 整卡复位后 Unlock2 与 NoAccess 映射都回
 * 0xC00002B6] */
#define NT_DEVICE_REMOVED     ((NTSTATUS)0xC00002B6L)

#define RESV_ALIGN    0x10000ull        /* 预留起点的对齐 */

/* 设备的 xctx：假表据此知道是哪个适配器的地址空间、是谁调的 */
#define OWNER_VK    1
#define OWNER_VK2   4
/* 同进程里另一个用户态驱动（自己的地址池表，本池看不见），或同一驱动里记账键
 * 不同的另一份池 */
#define OWNER_OTHER 5
#define OWNER_D3D   2
#define OWNER_KMD   3

struct fake_vidmm;

struct fake_ctx {
   struct fake_vidmm *v;
   int owner;
   uint64_t adapter;   /* 运行时适配器句柄：LUID 为 0 时作地址池的键 */
};

/* RESV、MAP 是块；SUB 是预留里的一段映射，不成块 */
enum fake_kind { KIND_RESV = 1, KIND_MAP = 2, KIND_SUB = 4 };

struct fake_range {
   uint64_t start, end;
   int kind;
   int owner;
};

struct fake_vidmm {
   struct fake_range r[512];
   unsigned n;

   /* 可编程 */
   bool map_into_resv;          /* 往预留区里按显式地址映射是否被接受 */
   NTSTATUS reserve_nt;         /* 非 0：预留一律回这个值 */
   bool reserve_high_fails;     /* 4 GiB 以上的整窗预留回 0xC0000001 */
   bool reserve_absent;         /* 运行时没有给预留回调：回 PAN_WDDM_NT_ENTRY_ABSENT */
   bool removed;                /* 设备已移除：每个入口都回 0xC00002B6，地址空间不变 */
   unsigned removed_after;      /* 非 0：第 removed_after 次之后的预留起置 removed */
   NTSTATUS noaccess_nt;        /* 非 0：NoAccess 映射一律回这个值 */
   NTSTATUS map_nt;             /* 非 0：普通映射（不是 NoAccess）一律回这个值，地址空间不变 */

   /* 记录 */
   unsigned reserve_calls, free_calls, map_calls, noaccess_calls;
   unsigned free_rejects;       /* Free 回 0xC000000D 的次数 */
   uint64_t last_reserve_base, last_reserve_size;
   uint64_t last_free_base, last_free_size;
   uint64_t last_noaccess_base, last_noaccess_pages;
};

/* 两个适配器各一张地址空间 */
static struct fake_vidmm V0, V1;

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* ---- 数一行日志写了几次 --------------------------------------------------
 *
 * 驱动的日志写到标准错误。把标准错误的文件描述符暂时指到临时文件，结束时指
 * 回去，数出含 needle 的行数，并把这一段日志原样补写到标准错误（测试日志里
 * 仍然看得到）。打不开临时文件时 begin 回 false，调用方记一次失败 */
static int stderr_saved_fd = -1;
static char stderr_capture_path[600];

static bool
stderr_capture_begin(void)
{
   const char *tmp = getenv("TEMP");
   int fd;

   snprintf(stderr_capture_path, sizeof(stderr_capture_path),
            "%s\\pan_wddm_kmod_va_resv_test_%d.log", tmp ? tmp : ".",
            (int)_getpid());
   fflush(stderr);
   fd = _open(stderr_capture_path, _O_CREAT | _O_TRUNC | _O_WRONLY,
              _S_IREAD | _S_IWRITE);
   if (fd < 0)
      return false;
   stderr_saved_fd = _dup(_fileno(stderr));
   _dup2(fd, _fileno(stderr));
   _close(fd);
   return true;
}

static unsigned
stderr_capture_end(const char *needle)
{
   char line[1024];
   unsigned hits = 0;
   FILE *f;

   fflush(stderr);
   _dup2(stderr_saved_fd, _fileno(stderr));
   _close(stderr_saved_fd);
   stderr_saved_fd = -1;

   f = fopen(stderr_capture_path, "r");
   if (!f)
      return 0;
   while (fgets(line, sizeof(line), f)) {
      if (strstr(line, needle))
         hits++;
      fputs(line, stderr);
   }
   fclose(f);
   remove(stderr_capture_path);
   return hits;
}

/* ---- 假 VidMm 的地址空间 ---------------------------------------------- */

static void
vidmm_reset(struct fake_vidmm *v)
{
   memset(v, 0, sizeof(*v));
   v->map_into_resv = true;
   v->r[0] = (struct fake_range){ KMD_RESV_START, KMD_RESV_END, KIND_RESV,
                                  OWNER_KMD };
   v->n = 1;
}

static void
vidmm_add(struct fake_vidmm *v, uint64_t start, uint64_t end, int kind, int owner)
{
   if (v->n >= ARRAY_SIZE(v->r)) {
      fprintf(stderr, "FAIL: fake range table full\n");
      fails++;
      return;
   }
   v->r[v->n++] = (struct fake_range){ start, end, kind, owner };
}

/* 有没有区间（kinds 位掩码里的种类）与 [start, end) 重叠 */
static bool
vidmm_overlaps(struct fake_vidmm *v, uint64_t start, uint64_t end, int kinds)
{
   for (unsigned i = 0; i < v->n; i++) {
      if ((v->r[i].kind & kinds) && v->r[i].start < end && start < v->r[i].end)
         return true;
   }
   return false;
}

/* [start, end) 是否整段落在同一块用户预留里；返回那块的下标，没有回 -1 */
static int
vidmm_resv_holding(struct fake_vidmm *v, uint64_t start, uint64_t end)
{
   for (unsigned i = 0; i < v->n; i++) {
      if (v->r[i].kind == KIND_RESV && v->r[i].owner != OWNER_KMD &&
          v->r[i].start <= start && end <= v->r[i].end)
         return (int)i;
   }
   return -1;
}

/* 从 kinds 种类的区间里挖掉 [start, end)，跨界的区间切成两段 */
static void
vidmm_carve(struct fake_vidmm *v, uint64_t start, uint64_t end, int kinds)
{
   for (unsigned i = 0; i < v->n;) {
      struct fake_range x = v->r[i];

      if (!(x.kind & kinds) || x.owner == OWNER_KMD || x.end <= start ||
          end <= x.start) {
         i++;
         continue;
      }
      v->r[i] = v->r[--v->n];
      if (x.start < start)
         vidmm_add(v, x.start, start, x.kind, x.owner);
      if (end < x.end)
         vidmm_add(v, end, x.end, x.kind, x.owner);
   }
}

/* 自动选址：先在有映射的叶表里找，再从低到高找 [推断，见文件头]。预留与
 * 预留里的映射都不选 */
static uint64_t
vidmm_auto_pick(struct fake_vidmm *v, uint64_t size)
{
   const int busy = KIND_RESV | KIND_MAP | KIND_SUB;
   uint64_t best_table = UINT64_MAX;
   uint64_t best = 0;

   for (unsigned i = 0; i < v->n; i++) {
      if (!(v->r[i].kind & (KIND_MAP | KIND_SUB)))
         continue;
      for (uint64_t t = v->r[i].start & ~(PT_SPAN - 1); t < v->r[i].end;
           t += PT_SPAN) {
         if (t >= best_table)
            break;
         for (uint64_t a = t; a + size <= t + PT_SPAN; a += PAGE) {
            if (!vidmm_overlaps(v, a, a + size, busy)) {
               best_table = t;
               best = a;
               break;
            }
         }
      }
   }
   if (best)
      return best;

   for (uint64_t a = LOW_START; a + size <= (1ull << 40); a += PAGE) {
      if (!vidmm_overlaps(v, a, a + size, busy))
         return a;
   }
   return 0;
}

/* 映射（独立的或预留里的）回映射者，只是预留回 -预留者，空闲回 0 */
static int
vidmm_owner_at(struct fake_vidmm *v, uint64_t va)
{
   for (unsigned i = 0; i < v->n; i++) {
      if ((v->r[i].kind & (KIND_MAP | KIND_SUB)) && v->r[i].start <= va &&
          va < v->r[i].end)
         return v->r[i].owner;
   }
   for (unsigned i = 0; i < v->n; i++) {
      if (v->r[i].start <= va && va < v->r[i].end)
         return -v->r[i].owner;
   }
   return 0;
}

/* 某个设备还有几段映射 */
static unsigned
vidmm_map_count(struct fake_vidmm *v, int owner)
{
   unsigned n = 0;

   for (unsigned i = 0; i < v->n; i++) {
      if ((v->r[i].kind & (KIND_MAP | KIND_SUB)) && v->r[i].owner == owner)
         n++;
   }
   return n;
}

/* 所有设备的映射有没有重叠（假表里映射不会互相覆盖；这里再查一遍区间表） */
static bool
vidmm_maps_disjoint(struct fake_vidmm *v)
{
   const int maps = KIND_MAP | KIND_SUB;

   for (unsigned i = 0; i < v->n; i++) {
      for (unsigned j = i + 1; j < v->n; j++) {
         if ((v->r[i].kind & maps) && (v->r[j].kind & maps) &&
             v->r[i].start < v->r[j].end && v->r[j].start < v->r[i].end)
            return false;
      }
   }
   return true;
}

/* 有没有落在 [start, end) 里的映射，映射者是 owner */
static bool
vidmm_mapped_in(struct fake_vidmm *v, int owner, uint64_t start, uint64_t end)
{
   for (unsigned i = 0; i < v->n; i++) {
      if ((v->r[i].kind & (KIND_MAP | KIND_SUB)) && v->r[i].owner == owner &&
          v->r[i].start < end && start < v->r[i].end)
         return true;
   }
   return false;
}

/* ---- 假传输表 ----------------------------------------------------------- */

static UINT64 paging_mem;

static NTSTATUS
fake_escape(void *ctx, D3DKMT_ESCAPE *args, uint64_t hcontext)
{
   (void)args; (void)hcontext;
   /* 设备已移除时 Escape 与别的入口一样回 0xC00002B6：设备移除的查询入口靠它
    * 得知移除 */
   if (((struct fake_ctx *)ctx)->v->removed)
      return NT_DEVICE_REMOVED;
   return 0;   /* DEV_QUERY：buf 全 0 = status 0 = 成功 */
}

static NTSTATUS
fake_create_pq(void *ctx, D3DKMT_CREATEPAGINGQUEUE *args)
{
   (void)ctx;
   args->hPagingQueue = 0x51;
   args->hSyncObject = 0x52;
   args->FenceValueCPUVirtualAddress = &paging_mem;
   return 0;
}

static NTSTATUS
fake_destroy_pq(void *ctx, D3DDDI_DESTROYPAGINGQUEUE *args)
{
   (void)args;
   return ((struct fake_ctx *)ctx)->v->removed ? NT_DEVICE_REMOVED : 0;
}

static NTSTATUS
fake_make_resident(void *ctx, D3DDDI_MAKERESIDENT *args)
{
   if (((struct fake_ctx *)ctx)->v->removed)
      return NT_DEVICE_REMOVED;
   args->PagingFenceValue = 0;
   return 0;
}

/* CPU 映射：假表给一块固定的内存，内容不影响地址空间的记账 */
static char fake_cpu_map[PAGE];
static unsigned fake_unlock_removed;   /* Unlock2 回 0xC00002B6 的次数 */

static NTSTATUS
fake_lock2(void *ctx, D3DKMT_LOCK2 *args)
{
   if (((struct fake_ctx *)ctx)->v->removed)
      return NT_DEVICE_REMOVED;
   args->pData = fake_cpu_map;
   return 0;
}

static NTSTATUS
fake_unlock2(void *ctx, D3DKMT_UNLOCK2 *args)
{
   (void)args;
   if (((struct fake_ctx *)ctx)->v->removed) {
      fake_unlock_removed++;
      return NT_DEVICE_REMOVED;
   }
   return 0;
}

/* 分配：只有 GPU 地址的 BO 会走 create_allocation2 / destroy_allocation2。
 * 假 VidMm 只记录调用与句柄，分配的大小与内容不影响地址空间的记账 */
static D3DKMT_HANDLE fake_next_alloc = 0x9100;
static unsigned fake_alloc_creates;
static unsigned fake_alloc_destroys;

static NTSTATUS
fake_create_allocation2(void *ctx, D3DKMT_CREATEALLOCATION *args)
{
   (void)ctx;

   fake_alloc_creates++;
   for (UINT i = 0; i < args->NumAllocations; i++)
      args->pAllocationInfo2[i].hAllocation = fake_next_alloc++;
   return 0;
}

static NTSTATUS
fake_destroy_allocation2(void *ctx, D3DKMT_DESTROYALLOCATION2 *args,
                         uint64_t h_rt_resource)
{
   (void)ctx;
   (void)args;
   (void)h_rt_resource;

   fake_alloc_destroys++;
   return 0;
}

static NTSTATUS
fake_reserve(void *ctx, D3DDDI_RESERVEGPUVIRTUALADDRESS *args)
{
   struct fake_ctx *c = ctx;
   struct fake_vidmm *v = c->v;
   uint64_t start = args->BaseAddress;
   uint64_t end;

   /* 传输层发现运行时的预留回调为 NULL 时不会走到 VidMm：只回这个码 */
   if (v->reserve_absent)
      return PAN_WDDM_NT_ENTRY_ABSENT;

   v->reserve_calls++;
   v->last_reserve_base = args->BaseAddress;
   v->last_reserve_size = args->Size;
   if (v->removed_after && v->reserve_calls > v->removed_after)
      v->removed = true;
   if (v->removed)
      return NT_DEVICE_REMOVED;
   if (v->reserve_nt)
      return v->reserve_nt;
   /* 只在 4 GiB 以上的整窗上失败（ 的退路用它触发） */
   if (v->reserve_high_fails && start >= WIN_BASE)
      return NT_UNSUCCESSFUL;
   /* 显式起点不按 64 KiB 对齐回 0xC000000D，区间不空闲回 0xC0000001
。起点 0 = 由 VidMm 选址（平铺资源的
    * 身份分配按资源预留）；假表按自动选址规则挑一个空闲段，挑不到回
    * 0xC0000001。开发板上的选址结果由 `-UpdateVa` 与平铺资源探针核 */
   if (args->Size == 0)
      return NT_INVALID_PARAMETER;
   if (!start) {
      start = vidmm_auto_pick(v, args->Size);
      if (!start)
         return NT_UNSUCCESSFUL;
   } else if (start & (RESV_ALIGN - 1)) {
      return NT_INVALID_PARAMETER;
   }
   end = start + args->Size;
   if (vidmm_overlaps(v, start, end, KIND_RESV | KIND_MAP | KIND_SUB))
      return NT_UNSUCCESSFUL;
   vidmm_add(v, start, end, KIND_RESV, c->owner);
   args->VirtualAddress = start;
   return 0;
}

static NTSTATUS
fake_map(void *ctx, D3DDDI_MAPGPUVIRTUALADDRESS *args)
{
   struct fake_ctx *c = ctx;
   struct fake_vidmm *v = c->v;
   const uint64_t size = (uint64_t)args->SizeInPages * PAGE;
   uint64_t start = args->BaseAddress;
   const int owner = c->owner;

   /* NoAccess：预留里的一段放回 Invalid 态，仍属预留；开发板回 0、分页 fence 0
。预留以外的用法开发板没测，
    * kmod 也不用，假表一律拒绝 */
   if (args->Protection.NoAccess) {
      v->noaccess_calls++;
      v->last_noaccess_base = start;
      v->last_noaccess_pages = args->SizeInPages;
      if (v->removed)
         return NT_DEVICE_REMOVED;
      if (v->noaccess_nt)
         return v->noaccess_nt;
      if (!start || args->hAllocation || vidmm_resv_holding(v, start, start + size) < 0)
         return NT_INVALID_PARAMETER;
      vidmm_carve(v, start, start + size, KIND_SUB);
      args->VirtualAddress = start;
      args->PagingFenceValue = 0;
      return 0;
   }

   v->map_calls++;
   if (v->removed)
      return NT_DEVICE_REMOVED;
   if (v->map_nt)
      return v->map_nt;
   if (!start) {
      start = vidmm_auto_pick(v, size);
      if (!start)
         return NT_UNSUCCESSFUL;
      vidmm_add(v, start, start + size, KIND_MAP, owner);
   } else if (vidmm_overlaps(v, start, start + size, KIND_MAP)) {
      /* 开发板：显式地址撞上已有的独立映射回 0xC0000001 */
      return NT_UNSUCCESSFUL;
   } else if (vidmm_overlaps(v, start, start + size, KIND_RESV)) {
      /* 预留里的映射不成块；盖在预留里已有的映射上时替换它 */
      if (!v->map_into_resv || vidmm_resv_holding(v, start, start + size) < 0)
         return NT_INVALID_PARAMETER;
      vidmm_carve(v, start, start + size, KIND_SUB);
      vidmm_add(v, start, start + size, KIND_SUB, owner);
   } else {
      vidmm_add(v, start, start + size, KIND_MAP, owner);
   }
   args->VirtualAddress = start;
   args->PagingFenceValue = 0;
   return 0;
}

/* 非 NULL 时下一次 Free 先置这个事件、再停 FREE_PAUSE_MS 毫秒（只一次） */
static HANDLE free_pause_event;
#define FREE_PAUSE_MS 300

/* Free 按块释放：BaseAddress 是某块的起点就整块放掉（预留连同里面的映射），
 * Size 不核对；否则回 0xC000000D  */
static NTSTATUS
fake_free(void *ctx, D3DKMT_FREEGPUVIRTUALADDRESS *args)
{
   struct fake_vidmm *v = ((struct fake_ctx *)ctx)->v;

   /* 并发用例的停顿点：销毁最后一个逻辑设备的线程走到这里时还拿着地址池的
    * 锁。通知另一个线程开始建逻辑设备，再停一段时间让它走到等锁的位置 */
   if (free_pause_event) {
      HANDLE ev = free_pause_event;

      free_pause_event = NULL;
      SetEvent(ev);
      Sleep(FREE_PAUSE_MS);
   }

   v->free_calls++;
   v->last_free_base = args->BaseAddress;
   v->last_free_size = args->Size;
   if (v->removed)
      return NT_DEVICE_REMOVED;
   for (unsigned i = 0; i < v->n; i++) {
      struct fake_range x = v->r[i];

      if (!(x.kind & (KIND_RESV | KIND_MAP)) || x.owner == OWNER_KMD ||
          x.start != args->BaseAddress)
         continue;
      if (x.kind == KIND_RESV)
         vidmm_carve(v, x.start, x.end, KIND_SUB);
      vidmm_carve(v, x.start, x.end, x.kind);
      return 0;
   }
   v->free_rejects++;
   return NT_INVALID_PARAMETER;
}

static struct pan_wddm_xport xp;

static void
xp_fill(bool with_reserve)
{
   memset(&xp, 0, sizeof(xp));
   xp.escape = fake_escape;
   xp.create_paging_queue = fake_create_pq;
   xp.destroy_paging_queue = fake_destroy_pq;
   xp.make_resident = fake_make_resident;
   xp.lock2 = fake_lock2;
   xp.unlock2 = fake_unlock2;
   xp.map_gpu_virtual_address = fake_map;
   xp.free_gpu_virtual_address = fake_free;
   xp.reserve_gpu_virtual_address = with_reserve ? fake_reserve : NULL;
   xp.create_allocation2 = fake_create_allocation2;
   xp.destroy_allocation2 = fake_destroy_allocation2;
}

static void *
test_zalloc(const struct pan_kmod_allocator *a, size_t size, bool transient)
{
   (void)a; (void)transient;
   return calloc(1, size);
}

static void
test_free(const struct pan_kmod_allocator *a, void *ptr)
{
   (void)a;
   free(ptr);
}

static const struct pan_kmod_allocator test_allocator = {
   .zalloc = test_zalloc,
   .free = test_free,
};

/* ---- 设备与映射助手 ------------------------------------------------------ */

/* 两个适配器的 LUID（真 LUID 不为 0）。退路一旦走过就按 LUID 记在进程里，
 * 后面每一组退路的用例各用一个新的 LUID，避免互相影响 */
#define LUID_A   0x0000000100000002ull
#define LUID_B   0x0000000100000005ull
#define LUID_C   0x0000000100000003ull
#define LUID_D   0x0000000100000004ull
#define LUID_E   0x0000000100000006ull
#define LUID_F   0x0000000100000007ull
#define LUID_G   0x0000000100000008ull
#define LUID_H   0x0000000100000009ull
#define LUID_I   0x000000010000000aull
#define LUID_J   0x000000010000000bull
#define LUID_K   0x000000010000000cull
#define LUID_L   0x000000010000000dull
#define LUID_M   0x000000010000000eull
#define LUID_N   0x000000010000000full
#define LUID_O   0x0000000100000010ull
/* 数据窗用例专用（与 test_window_busy_elsewhere 的 LUID_P/Q/R 错开，避免共用
 * 进程级退路记录与池） */
#define LUID_DA  0x0000000100000101ull
#define LUID_DB  0x0000000100000102ull
#define LUID_DC  0x0000000100000103ull
#define LUID_DD  0x0000000100000104ull
#define LUID_DE  0x0000000100000105ull
#define LUID_DF  0x0000000100000106ull

static struct fake_ctx ctx_pool[8];
static unsigned ctx_n;

static struct fake_ctx *
ctx_take(struct fake_vidmm *v, int owner)
{
   struct fake_ctx *c = &ctx_pool[ctx_n++ % ARRAY_SIZE(ctx_pool)];

   c->v = v;
   c->owner = owner;
   c->adapter = 0;
   return c;
}

static struct fake_ctx *
ctx_take_key(struct fake_vidmm *v, int owner, uint64_t adapter)
{
   struct fake_ctx *c = ctx_take(v, owner);

   c->adapter = adapter;
   return c;
}

/* 传输层的记账键：回调传输的运行时设备没有 LUID，用运行时适配器句柄 */
static uint64_t
fake_va_share_key(void *ctx)
{
   const struct fake_ctx *c = ctx;

   return c->adapter;
}

/* 一个 PanVK 逻辑设备：一个 kmod 设备 + 一个不带 AUTO_VA 的 VM。heap_* 是
 * pan_wddm_kmod_vm_explicit_va_range 取回的堆区间，与 panvk_vX_device.c 的
 * 取法相同 */
struct vkdev {
   struct pan_kmod_dev *dev;
   struct pan_kmod_vm *vm;
   uint64_t heap_start, heap_end;
};

static void
vkdev_close(struct vkdev *k)
{
   if (k->vm)
      pan_kmod_vm_destroy(k->vm);
   if (k->dev)
      pan_kmod_dev_destroy(k->dev);
   memset(k, 0, sizeof(*k));
}

/* ctx 由调用方给：同时活着的设备多于 ctx_pool 的项数时，调用方用自己的数组，
 * 避免环形复用把还在用的一项改掉 */
static bool
vkdev_open_ctx(struct vkdev *k, struct fake_ctx *ctx, uint64_t luid)
{
   uint64_t start, size;

   memset(k, 0, sizeof(*k));
   k->dev = pan_wddm_kmod_dev_create_with_xport(&xp, ctx, 0, 0, luid, 0,
                                                &test_allocator);
   CHECK(k->dev != NULL);
   if (!k->dev)
      return false;

   /* PanVK 的取法：区间取自 kmod 报的可用 VA 区间，下界 clamp 到 32 MiB
    * 不带 AUTO_VA，建完再从 VM 取回实际分到的堆区间 */
   {
      const struct pan_kmod_va_range r =
         pan_kmod_dev_query_user_va_range(k->dev);

      start = MAX2(r.start, PANVK_BOTTOM);
      size = r.start + r.size - start;
   }
   k->vm = pan_kmod_vm_create(k->dev, 0, start, size);
   if (!k->vm) {
      CHECK(k->vm != NULL);
      pan_kmod_dev_destroy(k->dev);
      k->dev = NULL;
      return false;
   }

   pan_wddm_kmod_vm_explicit_va_range(k->vm, &start, &size);
   k->heap_start = start;
   k->heap_end = start + size;
   CHECK(k->heap_end > k->heap_start);
   return true;
}

static bool
vkdev_open_key(struct vkdev *k, struct fake_vidmm *v, int owner, uint64_t luid,
               uint64_t adapter)
{
   return vkdev_open_ctx(k, ctx_take_key(v, owner, adapter), luid);
}

static bool
vkdev_open(struct vkdev *k, struct fake_vidmm *v, int owner, uint64_t luid)
{
   return vkdev_open_key(k, v, owner, luid, 0);
}

struct proc {
   struct vkdev k1;              /* 第一个 Vulkan 逻辑设备 */
   struct pan_kmod_dev *d3d_dev;
   struct pan_kmod_vm *d3d_vm;
   uint32_t next_handle;
};

static struct pan_kmod_bo *
new_bo(struct proc *p, struct pan_kmod_dev *dev, uint64_t pages)
{
   return pan_kmod_bo_import_wddm(dev, p->next_handle++, pages * PAGE, false,
                                  NULL, 0);
}

/* 开发板地址折算进本设备的堆：保持距堆顶的偏移（见文件头） */
static uint64_t
heap_va(const struct vkdev *k, uint64_t board_va)
{
   return k->heap_end - (VK_VA_END - board_va);
}

static int
vk_map_va(struct proc *p, const struct vkdev *k, uint64_t va, uint64_t pages,
          struct pan_kmod_bo **out)
{
   struct pan_kmod_bo *bo = new_bo(p, k->dev, pages);
   struct pan_kmod_vm_op op = {
      .type = PAN_KMOD_VM_OP_TYPE_MAP,
      .va = { .start = va, .size = pages * PAGE },
      .map = { .bo = bo, .bo_offset = 0 },
   };
   int ret = pan_kmod_vm_bind(k->vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1);

   if (out)
      *out = bo;
   else
      pan_kmod_bo_put(bo);   /* 映射留在假地址空间里，BO 对象本测试不再用 */
   return ret;
}

static int
vk_map(struct proc *p, const struct vkdev *k, uint64_t board_va, uint64_t pages,
       struct pan_kmod_bo **out)
{
   return vk_map_va(p, k, heap_va(k, board_va), pages, out);
}

static int
vm_unmap_va(struct pan_kmod_vm *vm, uint64_t va, uint64_t pages)
{
   struct pan_kmod_vm_op op = {
      .type = PAN_KMOD_VM_OP_TYPE_UNMAP,
      .va = { .start = va, .size = pages * PAGE },
   };

   return pan_kmod_vm_bind(vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1);
}

static int
vk_unmap(struct proc *p, const struct vkdev *k, uint64_t board_va, uint64_t pages)
{
   struct pan_kmod_vm_op op = {
      .type = PAN_KMOD_VM_OP_TYPE_UNMAP,
      .va = { .start = heap_va(k, board_va), .size = pages * PAGE },
   };

   return pan_kmod_vm_bind(k->vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1);
}

static uint64_t
d3d_map(struct proc *p, uint64_t pages)
{
   struct pan_kmod_bo *bo = new_bo(p, p->d3d_dev, pages);
   struct pan_kmod_vm_op op = {
      .type = PAN_KMOD_VM_OP_TYPE_MAP,
      .va = { .start = PAN_KMOD_VM_MAP_AUTO_VA, .size = pages * PAGE },
      .map = { .bo = bo, .bo_offset = 0 },
   };
   int ret = pan_kmod_vm_bind(p->d3d_vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1);

   pan_kmod_bo_put(bo);
   return ret ? 0 : op.va.start;
}

static void
proc_open_luid(struct proc *p, uint64_t luid)
{
   memset(p, 0, sizeof(*p));
   p->next_handle = 0x1000;
   CHECK(vkdev_open(&p->k1, &V0, OWNER_VK, luid));
   p->d3d_dev = pan_wddm_kmod_dev_create_with_xport(&xp, ctx_take(&V0, OWNER_D3D),
                                                    0, 0, luid, 0,
                                                    &test_allocator);
   CHECK(p->d3d_dev != NULL);
}

static void
proc_open(struct proc *p)
{
   proc_open_luid(p, LUID_A);
}

/* D3D 用户态驱动的 VM 带 AUTO_VA，按 BaseAddress 0 映射 */
static void
proc_open_d3d(struct proc *p)
{
   p->d3d_vm = pan_kmod_vm_create(p->d3d_dev, PAN_KMOD_VM_FLAG_AUTO_VA, 0, 0);
   CHECK(p->d3d_vm != NULL);
}

static void
proc_close(struct proc *p)
{
   if (p->d3d_vm)
      pan_kmod_vm_destroy(p->d3d_vm);
   vkdev_close(&p->k1);
   if (p->d3d_dev)
      pan_kmod_dev_destroy(p->d3d_dev);
   memset(p, 0, sizeof(*p));
}

/* ---- 开发板的序列 ----------------------------------------------------------- */

struct va_pages {
   uint64_t va, pages;
};

/* Vulkan 逻辑设备建好后、WSI 建 D3D11 设备前的映射
 */
static const struct va_pages board_vk_before[] = {
   { 0xfffff000, 1 },  { 0xffffb000, 4 },   { 0xffff7000, 4 },
   { 0xffff5000, 2 },  { 0xfffe4000, 17 },  { 0xfffe0000, 4 },
   { 0xffe80000, 128 }, { 0xffe00000, 128 }, /* 环形缓冲的两段 */
   { 0xff400000, 2560 },
};

/* WSI 的 D3D11 设备的 11 块小分配（页数），开发板依次落在 0xFFF00000～0xFFF1C000
 */
static const uint64_t board_d3d_small[] = { 1, 1, 1, 1, 4, 1, 16, 1, 1, 1, 1 };
static const uint64_t board_d3d_small_va[] = {
   0xfff00000, 0xfff01000, 0xfff02000, 0xfff03000, 0xfff04000, 0xfff08000,
   0xfff09000, 0xfff19000, 0xfff1a000, 0xfff1b000, 0xfff1c000,
};

/* 合成交换链的两个后备缓冲与 WSI 的共享纹理，各 0x7C6000 字节（1990 页），
 * 开发板落在 0x10200000、0x109C6000、0x1118C000
 */
#define BOARD_TEX_PAGES 1990
static const uint64_t board_d3d_tex_va[] = { 0x10200000, 0x109c6000, 0x1118c000 };

/* 退回软件路径后 Vulkan 的映射，最后一个 0xFFF1C000 在开发板失败
 */
static const struct va_pages board_vk_after[] = {
   { 0xfec00000, 1990 }, { 0xfe400000, 2042 }, { 0xfffd0000, 16 },
   { 0xfffc0000, 16 },   { 0xfffbc000, 4 },    { 0xfffac000, 16 },
   { 0xfff9c000, 16 },   { 0xfdc00000, 1990 }, { 0xfd400000, 2042 },
   { 0xfff8c000, 16 },   { 0xfff7c000, 16 },   { 0xfff6c000, 16 },
   { 0xfff5c000, 16 },   { 0xfff4c000, 16 },   { 0xfff3c000, 16 },
   { 0xfff2c000, 16 },
};
#define BOARD_FAIL_VA 0xfff1c000ull

/* 驱动包 1552 的 vkswap 退出时释放失败的命令流池块，16 页；它在上面的序列里
 */
#define BOARD_VKSWAP_FREE_VA 0xfffd0000ull

/* 驱动包 1552 的 vkinterop：Vulkan 逻辑设备的映射，环形缓冲两段、2560 页的池按
 * 叶表分 5 次写；0xFFFA0000 是导入的 256x256 共享纹理，0xFFF60000 是主机侧暂存
 * 缓冲，释放它时开发板回 0xC000000D  */
static const struct va_pages board_vkinterop[] = {
   { 0xfffff000, 1 },   { 0xffffb000, 4 },   { 0xffff7000, 4 },
   { 0xffff5000, 2 },   { 0xfffe4000, 17 },  { 0xfffe0000, 4 },
   { 0xffe00000, 128 }, { 0xffe80000, 128 }, { 0xff400000, 2560 },
   { 0xfffa0000, 64 },  { 0xfff60000, 64 },  { 0xfff50000, 16 },
   { 0xfff40000, 16 },  { 0xfff30000, 16 },  { 0xfff2c000, 4 },
   { 0xfff1c000, 16 },
};
#define BOARD_VKINTEROP_FREE_VA    0xfff60000ull
#define BOARD_VKINTEROP_IMPORT_VA  0xfffa0000ull

/* 重放到"退回软件路径"之前。返回 D3D 第一块小分配的地址 */
static uint64_t
replay_until_fallback(struct proc *p, bool expect_board_va)
{
   uint64_t first = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(board_vk_before); i++)
      CHECK(vk_map(p, &p->k1, board_vk_before[i].va, board_vk_before[i].pages,
                   NULL) == 0);

   proc_open_d3d(p);
   for (unsigned i = 0; i < ARRAY_SIZE(board_d3d_small); i++) {
      uint64_t va = d3d_map(p, board_d3d_small[i]);

      CHECK(va != 0);
      if (i == 0)
         first = va;
      if (expect_board_va)
         CHECK(va == board_d3d_small_va[i]);
   }
   for (unsigned i = 0; i < ARRAY_SIZE(board_d3d_tex_va); i++) {
      uint64_t va = d3d_map(p, BOARD_TEX_PAGES);

      CHECK(va != 0);
      if (expect_board_va)
         CHECK(va == board_d3d_tex_va[i]);
   }
   return first;
}

/* ---- 0. 开发板实验 vafree 按原样重放到假 VidMm 上 -------------------------- */

static struct fake_ctx raw_ctx = { &V0, OWNER_VK };

static NTSTATUS
raw_reserve(uint64_t base, uint64_t size)
{
   D3DDDI_RESERVEGPUVIRTUALADDRESS r;

   memset(&r, 0, sizeof(r));
   r.BaseAddress = base;
   r.Size = size;
   r.ReservationType = D3DDDIGPUVIRTUALADDRESS_RESERVE_NO_ACCESS;
   return fake_reserve(&raw_ctx, &r);
}

static NTSTATUS
raw_map(uint64_t base, uint64_t pages, bool no_access)
{
   D3DDDI_MAPGPUVIRTUALADDRESS m;

   memset(&m, 0, sizeof(m));
   m.BaseAddress = base;
   m.SizeInPages = pages;
   if (no_access) {
      m.Protection.NoAccess = 1;
   } else {
      m.hAllocation = 0x77;
      m.Protection.Write = 1;
   }
   return fake_map(&raw_ctx, &m);
}

static NTSTATUS
raw_free(uint64_t base, uint64_t size)
{
   D3DKMT_FREEGPUVIRTUALADDRESS f;
   struct fake_ctx c = { &V0, OWNER_VK };

   memset(&f, 0, sizeof(f));
   f.BaseAddress = base;
   f.Size = size;
   return fake_free(&c, &f);
}

/* 每一步的期望值是开发板那一行的 nt；"探测"一步在开发板是按 BaseAddress 预留，
 * 区间不空闲回 0xC0000001 */
static void
replay_board_experiment(void)
{
   const uint64_t x = 0xfff60000ull;
   const uint64_t r = VK_VA_END - VK_VA_START;

   vidmm_reset(&V0);

   /* sub  */
   CHECK(raw_reserve(VK_VA_START, r) == 0);
   CHECK(raw_map(x, 16, false) == 0);
   CHECK(raw_free(x, 0x10000) == NT_INVALID_PARAMETER);
   CHECK(raw_free(x, PAGE) == NT_INVALID_PARAMETER);
   CHECK(raw_reserve(x, 0x10000) == NT_UNSUCCESSFUL);
   CHECK(raw_map(x, 16, true) == 0);
   CHECK(raw_reserve(x, 0x10000) == NT_UNSUCCESSFUL);
   CHECK(vidmm_owner_at(&V0, x) == -OWNER_VK);
   CHECK(raw_free(x, 0x10000) == NT_INVALID_PARAMETER);
   CHECK(raw_map(x, 16, false) == 0);
   CHECK(raw_map(x, 16, true) == 0);
   CHECK(raw_map(x, 16, false) == 0);
   CHECK(raw_map(x, 16, false) == 0);   /* 盖在映射上再映射 */
   CHECK(raw_free(VK_VA_START, r) == 0);
   CHECK(vidmm_owner_at(&V0, x) == 0 && vidmm_owner_at(&V0, VK_VA_START) == 0);

   /* headfree：按预留起点、64 KiB 的 Size Free，整段连同映射放掉
 */
   CHECK(raw_reserve(VK_VA_START, r) == 0);
   CHECK(raw_map(x, 16, false) == 0);
   CHECK(raw_map(x, 16, true) == 0);
   CHECK(raw_map(x, 16, false) == 0);
   CHECK(raw_free(VK_VA_START, 0x10000) == 0);
   CHECK(vidmm_owner_at(&V0, x) == 0 && vidmm_owner_at(&V0, 0x80000000ull) == 0);
   CHECK(raw_free(VK_VA_START, r) == NT_INVALID_PARAMETER);

   /* bigfree：Size 比预留大也整块放掉 */
   CHECK(raw_reserve(VK_VA_START, r) == 0);
   CHECK(raw_free(VK_VA_START, r + 0x10000) == 0);
   CHECK(vidmm_owner_at(&V0, 0x80000000ull) == 0);
   CHECK(raw_free(VK_VA_START, r) == NT_INVALID_PARAMETER);

   /* partial：只有预留时，中间一段也不能 Free  */
   CHECK(raw_reserve(VK_VA_START, r) == 0);
   CHECK(raw_free(0x80000000ull, 0x10000) == NT_INVALID_PARAMETER);
   CHECK(raw_free(VK_VA_START, 0x10000) == 0);
   CHECK(vidmm_owner_at(&V0, 0x80000000ull) == 0);

   /* plainpart：不在预留里的 16 页映射，中间一页不能 Free，按起点 1 页 Free
    * 整块放掉 */
   CHECK(raw_map(x, 16, false) == 0);
   CHECK(raw_free(x + PAGE, PAGE) == NT_INVALID_PARAMETER);
   CHECK(raw_free(x, PAGE) == 0);
   CHECK(vidmm_owner_at(&V0, x + 15 * PAGE) == 0);
   CHECK(raw_free(x + PAGE, 15 * PAGE) == NT_INVALID_PARAMETER);

   /* align：预留起点要 64 KiB 对齐 */
   CHECK(raw_reserve(0xfffff000ull, PAGE) == NT_INVALID_PARAMETER);
   CHECK(raw_reserve(x, PAGE) == 0);
   CHECK(raw_free(x, PAGE) == 0);
   CHECK(raw_reserve(0xffff0000ull, 0x10000) == 0);
   CHECK(raw_free(0xffff0000ull, 0x10000) == 0);
   CHECK(raw_reserve(0xffff1000ull, 0x10000) == NT_INVALID_PARAMETER);
}

static void
counters_reset(struct fake_vidmm *v)
{
   v->reserve_calls = v->free_calls = v->map_calls = 0;
   v->noaccess_calls = v->free_rejects = 0;
}

/* 开发板一致性测试的 9 个逻辑设备，再开到上限。
 * 开发板 dEQP-VK.api.object_management.multithreaded_per_thread_device.* 在一个
 * 进程里同时有 9 个逻辑设备：用例框架的缺省设备加 8 个线程各一个
 * （numThreads = 8）。上限为 8 时前 8 个取到 [0x100000000, 0x200000000) …
 * [0x800000000, 0x900000000)，第 9 个的 vkCreateDevice 回
 * VK_ERROR_OUT_OF_HOST_MEMORY。每个逻辑设备是一个自己的 kmod 设备加一个 VM，同一个 LUID。
 * 有设备无法创建时记失败并跳到收尾，不拿空的 VM 往下做 */
static void
test_board_nine_then_full(void)
{
   static struct fake_ctx ctxs[WIN_MAX + 2];
   static struct vkdev devs[WIN_MAX];
   const unsigned board_devices = 9;   /* 缺省设备 + 8 个线程 */
   const unsigned victim = 37;         /* 中途销毁再复用的那一窗 */
   struct proc bp = { .next_handle = 0x1000 };
   struct pan_kmod_dev *extra = NULL;
   struct vkdev again = { 0 }, first = { 0 };
   unsigned reason_lines;
   bool full = false;

   vidmm_reset(&V0);
   xp_fill(true);
   memset(devs, 0, sizeof(devs));
   for (unsigned i = 0; i < ARRAY_SIZE(ctxs); i++)
      ctxs[i] = (struct fake_ctx){ &V0, OWNER_VK, 0 };

   /* 开发板的 9 个：全部建出，窗口按次序各取一个，堆互不重叠 */
   for (unsigned i = 0; i < board_devices; i++) {
      if (!vkdev_open_ctx(&devs[i], &ctxs[i], LUID_A)) {
         fprintf(stderr, "FAIL: logical device %u of the 9 on the board was "
                 "not created\n", i + 1);
         goto out;
      }
      CHECK(devs[i].heap_start == WIN_HEAP(i) && devs[i].heap_end == WIN_END(i));
   }
   CHECK(devs[0].heap_end == 0x200000000ull);          /* 开发板第 1 行 */
   CHECK(devs[7].heap_end == 0x900000000ull);          /* 开发板第 8 行 */
   CHECK(devs[8].heap_start == 0x902000000ull &&       /* 开发板无法创建的第 9 个 */
         devs[8].heap_end == 0xA00000000ull);
   CHECK(V0.reserve_calls == board_devices);
   CHECK(V0.last_reserve_base == WIN(8) && V0.last_reserve_size == WIN_SIZE);
   /* 9 个设备各在自己的堆顶映射同一个开发板偏移：都成功，互不重叠 */
   for (unsigned i = 0; i < board_devices; i++) {
      CHECK(vk_map(&bp, &devs[i], 0xfffff000, 1, NULL) == 0);
      CHECK(vidmm_owner_at(&V0, WIN_END(i) - PAGE) == OWNER_VK);
   }
   CHECK(vidmm_maps_disjoint(&V0));

   /* 接着开到上限：每个各取下一窗，最高一窗不出前 512 GiB */
   for (unsigned i = board_devices; i < WIN_MAX; i++) {
      if (!vkdev_open_ctx(&devs[i], &ctxs[i], LUID_A)) {
         fprintf(stderr, "FAIL: logical device %u of %u was not created\n",
                 i + 1, WIN_MAX);
         goto out;
      }
      CHECK(devs[i].heap_start == WIN_HEAP(i) && devs[i].heap_end == WIN_END(i));
   }
   CHECK(V0.reserve_calls == WIN_MAX);
   CHECK(V0.last_reserve_base == WIN(WIN_MAX - 1));
   CHECK(WIN_END(WIN_MAX - 1) == (260ull << 30));
   CHECK(WIN_END(WIN_MAX - 1) <= WIN_LIMIT);
   /* 最高一窗里照样能映射、能解除 */
   CHECK(vk_map(&bp, &devs[WIN_MAX - 1], 0xfffff000, 1, NULL) == 0);
   CHECK(vidmm_owner_at(&V0, WIN_END(WIN_MAX - 1) - PAGE) == OWNER_VK);
   CHECK(vk_unmap(&bp, &devs[WIN_MAX - 1], 0xfffff000, 1) == 0);
   CHECK(vidmm_owner_at(&V0, WIN_END(WIN_MAX - 1) - PAGE) == -OWNER_VK);

   /* 第 65、66 个：建 VM 失败，不向 VidMm 预留，原因只写一次 */
   extra = pan_wddm_kmod_dev_create_with_xport(&xp, &ctxs[WIN_MAX], 0, 0,
                                               LUID_A, 0, &test_allocator);
   CHECK(extra != NULL);
   if (!extra)
      goto out;
   counters_reset(&V0);
   CHECK(stderr_capture_begin());
   CHECK(pan_kmod_vm_create(extra, 0, WIN_HEAP(0), WIN_SIZE - WIN_BOTTOM) == NULL);
   CHECK(pan_kmod_vm_create(extra, 0, WIN_HEAP(0), WIN_SIZE - WIN_BOTTOM) == NULL);
   reason_lines = stderr_capture_end("all 64 GPU VA windows of this process "
                                     "are in use");
   CHECK(reason_lines == 1);
   CHECK(V0.reserve_calls == 0 && V0.free_calls == 0);

   /* 放回一个：新设备复用同一窗，不再预留；之后又是用尽 */
   vkdev_close(&devs[victim]);
   CHECK(V0.free_calls == 0);            /* 不是最后一个，窗口只放回池里 */
   CHECK(vidmm_owner_at(&V0, WIN(victim)) == -OWNER_VK);
   if (!vkdev_open_ctx(&again, &ctxs[WIN_MAX + 1], LUID_A)) {
      fprintf(stderr, "FAIL: no logical device after one window was returned\n");
      goto out;
   }
   CHECK(again.heap_start == WIN_HEAP(victim) && again.heap_end == WIN_END(victim));
   CHECK(V0.reserve_calls == 0);
   CHECK(vk_map(&bp, &again, 0xfffff000, 1, NULL) == 0);
   CHECK(vidmm_owner_at(&V0, WIN_END(victim) - PAGE) == OWNER_VK);
   CHECK(vidmm_maps_disjoint(&V0));
   CHECK(pan_kmod_vm_create(extra, 0, WIN_HEAP(0), WIN_SIZE - WIN_BOTTOM) == NULL);
   CHECK(V0.reserve_calls == 0);
   full = true;

out:
   /* 全部销毁：最后一个销毁时预留过的窗都放掉（走完全程时是 64 个），之后
    * 又从第一窗分起 */
   {
      unsigned windows = 0;

      for (unsigned i = 0; i < WIN_MAX; i++) {
         if (vidmm_owner_at(&V0, WIN(i)) != 0)
            windows++;
      }
      CHECK(!full || windows == WIN_MAX);
      if (extra)
         pan_kmod_dev_destroy(extra);
      counters_reset(&V0);
      vkdev_close(&again);
      for (unsigned i = 0; i < WIN_MAX; i++)
         vkdev_close(&devs[i]);
      CHECK(V0.free_calls == windows && V0.free_rejects == 0);
      for (unsigned i = 0; i < WIN_MAX; i++)
         CHECK(vidmm_owner_at(&V0, WIN(i)) == 0);
   }
   if (vkdev_open(&first, &V0, OWNER_VK2, LUID_A)) {
      CHECK(V0.reserve_calls == 1 && V0.last_reserve_base == WIN(0));
      CHECK(first.heap_start == WIN_HEAP(0) && first.heap_end == WIN_END(0));
   }
   vkdev_close(&first);
}

/* 最后一个逻辑设备销毁的同时，另一个线程建逻辑设备。
 * 销毁的线程在放整窗时停住（fake_free 的停顿点，这时它拿着地址池的锁），建设备
 * 的线程在这段时间里走到等锁的位置；销毁做完后它才往下走。这时进程里这个适配器
 * 上只有它一个逻辑设备：它拿到的应当是一份还在链表里的地址池、第一窗。
 * 引用归零与摘链之间放开过锁时，它加入的是销毁线程随后释放的那份池（拿到的是
 * 第二窗），之后它的映射与销毁读写已释放的内存。 */
struct race_create {
   HANDLE start;
   struct fake_ctx ctx;
   struct vkdev k;
   bool ok;
};

static unsigned __stdcall
race_create_thread(void *arg)
{
   struct race_create *rc = arg;

   WaitForSingleObject(rc->start, INFINITE);
   rc->ok = vkdev_open_ctx(&rc->k, &rc->ctx, LUID_J);
   return 0;
}

static void
test_last_destroy_races_create(void)
{
   struct race_create rc = { .ctx = { &V0, OWNER_VK2, 0 } };
   struct vkdev k1 = { 0 }, k3 = { 0 };
   HANDLE thread;

   vidmm_reset(&V0);
   xp_fill(true);

   rc.start = CreateEventA(NULL, TRUE, FALSE, NULL);
   CHECK(rc.start != NULL);
   if (!rc.start)
      return;
   thread = (HANDLE)_beginthreadex(NULL, 0, race_create_thread, &rc, 0, NULL);
   CHECK(thread != NULL);
   if (!thread) {
      CloseHandle(rc.start);
      return;
   }

   CHECK(vkdev_open(&k1, &V0, OWNER_VK, LUID_J));
   CHECK(k1.heap_start == WIN_HEAP(0) && k1.heap_end == WIN_END(0));

   /* 销毁最后一个：放第一窗的 Free 里通知另一个线程并停住 */
   counters_reset(&V0);
   free_pause_event = rc.start;
   vkdev_close(&k1);
   CHECK(V0.free_calls == 1 && V0.last_free_base == WIN(0));
   /* 销毁没有走到 Free 时也放行另一个线程，避免等不到 */
   free_pause_event = NULL;
   SetEvent(rc.start);

   WaitForSingleObject(thread, INFINITE);
   CloseHandle(thread);
   CloseHandle(rc.start);

   CHECK(rc.ok);
   if (!rc.ok)
      return;

   if (rc.k.heap_start != WIN_HEAP(0) || rc.k.heap_end != WIN_END(0)) {
      fprintf(stderr, "FAIL: the logical device created while the last one was "
              "being destroyed got the VA heap [0x%llx, 0x%llx), want "
              "[0x%llx, 0x%llx): it joined the VA pool that the destroying "
              "thread then freed\n",
              (unsigned long long)rc.k.heap_start,
              (unsigned long long)rc.k.heap_end,
              (unsigned long long)WIN_HEAP(0), (unsigned long long)WIN_END(0));
      fails++;
      /* 不销毁这个设备：它引用的地址池已经被释放，销毁会读写已释放的内存 */
      return;
   }

   /* 它的地址池在链表里：下一个逻辑设备并进同一份，取第二窗 */
   CHECK(vkdev_open(&k3, &V0, OWNER_VK, LUID_J));
   CHECK(k3.heap_start == WIN_HEAP(1) && k3.heap_end == WIN_END(1));
   vkdev_close(&k3);
   vkdev_close(&rc.k);
   CHECK(vidmm_owner_at(&V0, WIN(0)) == 0 && vidmm_owner_at(&V0, WIN(1)) == 0);
   CHECK(V0.free_rejects == 0);
}


/* ---- 19. 设备移除之后的收尾 ------------------------------------------------
 *
 * 开发板上整卡复位之后，仍在运行的一致性测试进程释放显存：先是 Unlock2 回
 * 0xC00002B6（设备由此被标成移除），随后解除预留区 [0x102000000, 0x200000000)
 * 里的 GPU 地址 [0x1FFF0D000, +0x10000)，NoAccess 映射同样回 0xC00002B6
 * [开发板实测]。PanVK 对 UNMAP 的返回值断言，所以设备移除后的 UNMAP 必须
 * 返回 0。第一个逻辑设备的堆正好是开发板上的那一窗，地址按原样输入。 */
#define BOARD_REMOVED_UNMAP_VA     0x1FFF0D000ull
#define BOARD_REMOVED_UNMAP_PAGES  16

#define REMOVED_UNMAP_LINE  "device removed, unmap treated as done"

static int
vk_unmap_va(const struct vkdev *k, uint64_t va, uint64_t pages)
{
   struct pan_kmod_vm_op op = {
      .type = PAN_KMOD_VM_OP_TYPE_UNMAP,
      .va = { .start = va, .size = pages * PAGE },
   };

   return pan_kmod_vm_bind(k->vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1);
}

static void
test_device_removed_release(void)
{
   struct proc p;
   struct vkdev k;
   struct pan_kmod_bo *bo = NULL;
   struct pan_kmod_dev *dev;
   struct pan_kmod_vm *vm;
   unsigned lines;

   memset(&p, 0, sizeof(p));
   p.next_handle = 0x7000;

   /* ---- 19a. 预留区里的 UNMAP（开发板上断言退出的那一条路） ---- */
   vidmm_reset(&V0);
   xp_fill(true);
   if (!vkdev_open(&k, &V0, OWNER_VK, LUID_K))
      return;
   CHECK(k.heap_start == 0x102000000ull && k.heap_end == 0x200000000ull);
   CHECK(vk_map_va(&p, &k, BOARD_REMOVED_UNMAP_VA, BOARD_REMOVED_UNMAP_PAGES,
                   &bo) == 0);
   CHECK(vk_map_va(&p, &k, 0x1FFF00000ull, 4, NULL) == 0);
   CHECK(vk_map_va(&p, &k, 0x1FFE00000ull, 1, NULL) == 0);
   CHECK(vk_map_va(&p, &k, 0x1FFD00000ull, 1, NULL) == 0);
   CHECK(bo != NULL);
   if (bo)
      CHECK(pan_kmod_bo_mmap(bo, 0, BOARD_REMOVED_UNMAP_PAGES * PAGE,
                             PROT_READ | PROT_WRITE, MAP_SHARED, NULL) ==
            fake_cpu_map);

   /* 设备没有移除：NoAccess 映射回 0xC000000D 时 UNMAP 仍是失败，不写移除行 */
   V0.noaccess_nt = NT_INVALID_PARAMETER;
   CHECK(stderr_capture_begin());
   CHECK(vk_unmap_va(&k, 0x1FFD00000ull, 1) == -1);
   lines = stderr_capture_end(REMOVED_UNMAP_LINE);
   CHECK(lines == 0);
   CHECK(!pan_wddm_kmod_dev_is_removed(k.dev));
   V0.noaccess_nt = 0;

   /* 设备移除。与开发板同一个次序：先放 BO（Unlock2 回 0xC00002B6，设备由此
    * 被标成移除），再解除它的 GPU 地址 */
   V0.removed = true;
   fake_unlock_removed = 0;
   counters_reset(&V0);
   if (bo)
      pan_kmod_bo_put(bo);
   CHECK(fake_unlock_removed == 1);
   CHECK(pan_wddm_kmod_dev_is_removed(k.dev));

   CHECK(stderr_capture_begin());
   CHECK(vk_unmap_va(&k, BOARD_REMOVED_UNMAP_VA, BOARD_REMOVED_UNMAP_PAGES) == 0);
   lines = stderr_capture_end(REMOVED_UNMAP_LINE);
   CHECK(lines == 1);                       /* 第一次写一行 */
   CHECK(V0.noaccess_calls == 1 && V0.free_calls == 0);
   CHECK(V0.last_noaccess_base == BOARD_REMOVED_UNMAP_VA &&
         V0.last_noaccess_pages == BOARD_REMOVED_UNMAP_PAGES);

   CHECK(stderr_capture_begin());
   CHECK(vk_unmap_va(&k, 0x1FFF00000ull, 4) == 0);
   lines = stderr_capture_end(REMOVED_UNMAP_LINE);
   CHECK(lines == 0);                       /* 之后只计数 */

   /* 设备已标成移除之后，系统回别的失败码也按已解除处理：地址空间已随设备
    * 作废，回码是什么都没有可做的事 */
   V0.removed = false;
   V0.noaccess_nt = NT_INVALID_PARAMETER;
   CHECK(vk_unmap_va(&k, 0x1FFE00000ull, 1) == 0);
   V0.noaccess_nt = 0;

   /* 移除后的映射仍然失败（没有地址可用），销毁 VM 与设备不失败 */
   V0.removed = true;
   counters_reset(&V0);
   CHECK(vk_map_va(&p, &k, 0x1FFC00000ull, 1, NULL) == -1);
   CHECK(stderr_capture_begin());
   vkdev_close(&k);
   lines = stderr_capture_end("releases treated as done: unmap=3 ");
   CHECK(lines == 1);                       /* 拆设备时写总数 */
   CHECK(V0.free_calls == 1);               /* 最后一个 VM：照样试着放整窗 */

   /* 整卡复位之后同一进程再建逻辑设备：仍然取 4 GiB 以上的第一窗，没有退回
    * [1 GiB, 4 GiB) */
   vidmm_reset(&V0);
   if (vkdev_open(&k, &V0, OWNER_VK, LUID_K)) {
      CHECK(k.heap_start == WIN_HEAP(0) && k.heap_end == WIN_END(0));
      vkdev_close(&k);
   }

   /* ---- 19b. 第一次映射撞上设备移除：不放窗口，不记退路 ---- */
   vidmm_reset(&V0);
   if (!vkdev_open(&k, &V0, OWNER_VK, LUID_L))
      return;
   V0.removed = true;
   counters_reset(&V0);
   CHECK(vk_map_va(&p, &k, k.heap_end - 16 * PAGE, 16, NULL) == -1);
   CHECK(V0.map_calls == 1);                /* 没有按"放掉预留"重试 */
   CHECK(V0.free_calls == 0);               /* 没有放窗口 */
   vkdev_close(&k);
   vidmm_reset(&V0);
   if (vkdev_open(&k, &V0, OWNER_VK, LUID_L)) {
      CHECK(k.heap_start == WIN_HEAP(0) && k.heap_end == WIN_END(0));
      vkdev_close(&k);
   }

   /* ---- 19c. 建 VM 时预留撞上设备移除：建 VM 失败，不记退路 ---- */
   vidmm_reset(&V0);
   V0.reserve_nt = NT_DEVICE_REMOVED;
   dev = pan_wddm_kmod_dev_create_with_xport(&xp, ctx_take(&V0, OWNER_VK), 0, 0,
                                             LUID_M, 0, &test_allocator);
   CHECK(dev != NULL);
   if (dev) {
      const struct pan_kmod_va_range r = pan_kmod_dev_query_user_va_range(dev);

      vm = pan_kmod_vm_create(dev, 0, MAX2(r.start, PANVK_BOTTOM),
                              r.start + r.size - MAX2(r.start, PANVK_BOTTOM));
      CHECK(vm == NULL);
      CHECK(V0.reserve_calls == 1);         /* 没有再试 [1 GiB, 4 GiB) */
      CHECK(pan_wddm_kmod_dev_is_removed(dev));
      if (vm)
         pan_kmod_vm_destroy(vm);
      pan_kmod_dev_destroy(dev);
   }
   vidmm_reset(&V0);
   if (vkdev_open(&k, &V0, OWNER_VK, LUID_M)) {
      CHECK(k.heap_start == WIN_HEAP(0) && k.heap_end == WIN_END(0));
      vkdev_close(&k);
   }

   /* ---- 19d. 不在预留区里的 UNMAP（按起点 Free 的那一条路） ---- */
   vidmm_reset(&V0);
   xp_fill(false);
   if (!vkdev_open(&k, &V0, OWNER_VK, LUID_N))
      return;
   CHECK(vk_map_va(&p, &k, k.heap_end - 16 * PAGE, 16, NULL) == 0);
   CHECK(vk_map_va(&p, &k, k.heap_end - 32 * PAGE, 16, NULL) == 0);
   /* 设备没有移除：Free 回 0xC000000D（地址不是块的起点）时仍是失败 */
   counters_reset(&V0);
   CHECK(vk_unmap_va(&k, k.heap_end - 8 * PAGE, 8) == -1);
   CHECK(V0.free_calls == 1 && V0.free_rejects == 1);
   CHECK(!pan_wddm_kmod_dev_is_removed(k.dev));

   V0.removed = true;
   counters_reset(&V0);
   CHECK(stderr_capture_begin());
   CHECK(vk_unmap_va(&k, k.heap_end - 16 * PAGE, 16) == 0);
   CHECK(vk_unmap_va(&k, k.heap_end - 32 * PAGE, 16) == 0);
   lines = stderr_capture_end(REMOVED_UNMAP_LINE);
   CHECK(lines == 1);                       /* 这个设备的第一次写一行 */
   CHECK(V0.free_calls == 2 && V0.noaccess_calls == 0);
   CHECK(pan_wddm_kmod_dev_is_removed(k.dev));
   vkdev_close(&k);

   /* ---- 19e. 通用层的查询入口（上层在一次失败之后用它分辨设备移除） ---- */
   CHECK(!pan_kmod_dev_query_removed(NULL));
   vidmm_reset(&V0);
   xp_fill(true);
   if (!vkdev_open(&k, &V0, OWNER_VK, LUID_K))
      return;
   /* 设备没有移除：查询回假；映射因别的原因失败（NoAccess 回 0xC000000D）之后
    * 仍回假，上层按原错误码上报 */
   CHECK(!pan_kmod_dev_query_removed(k.dev));
   CHECK(vk_map_va(&p, &k, 0x1FFD00000ull, 1, NULL) == 0);
   V0.noaccess_nt = NT_INVALID_PARAMETER;
   CHECK(vk_unmap_va(&k, 0x1FFD00000ull, 1) == -1);
   V0.noaccess_nt = 0;
   CHECK(!pan_kmod_dev_query_removed(k.dev));
   /* 设备移除，此前没有任何调用回过 0xC00002B6（标志还没有置位）：查询主动问
    * 一次内核并回真，此后只读标志也是真 */
   V0.removed = true;
   CHECK(!pan_wddm_kmod_dev_is_removed(k.dev));
   CHECK(pan_kmod_dev_query_removed(k.dev));
   CHECK(pan_wddm_kmod_dev_is_removed(k.dev));
   /* 一旦回真就不再变回假，即使系统此后不再回 0xC00002B6 */
   V0.removed = false;
   CHECK(pan_kmod_dev_query_removed(k.dev));
   V0.removed = true;
   vkdev_close(&k);

   vidmm_reset(&V0);
   xp_fill(true);
}

/* ---- 14b. 退路的整段 [1 GiB, 4 GiB) 分完之后，再建逻辑设备每次都失败 ----
 *
 * 4 GiB 以上的整窗预留回 0xC0000001（与开发板上 [1 GiB, 4 GiB) 预留失败时的
 * 回码相同，见文件头），本进程走退路。退路按 2.5 GiB、余量的一半……切分，
 * 3 GiB 正好分给 6 个逻辑设备（2560、256、128、64、32、32 MiB）。第 7 个起
 * 没有区间可分：每一次建 VM 都必须失败，不能照建一个堆为整段
 * [1 GiB, 4 GiB) 的 VM（那会与前 6 个设备的子区间重叠）；原因行只写一次。
 * 销毁一个设备后，下一个设备复用它放回的子区间 */
#define FALLBACK_DEVICES       6
#define FALLBACK_EXTRA_TRIES   3
#define FALLBACK_EXHAUSTED_LINE "has no free range left for another logical device"

/* 建一个逻辑设备（kmod 设备 + 不带 AUTO_VA 的 VM），VM 无法创建时不记失败，
 * 由调用方判断。VM 建出来时 heap_* 是取回的堆区间 */
static bool
vkdev_try_open(struct vkdev *k, struct fake_ctx *ctx, uint64_t luid)
{
   struct pan_kmod_va_range r;
   uint64_t start, size;

   memset(k, 0, sizeof(*k));
   k->dev = pan_wddm_kmod_dev_create_with_xport(&xp, ctx, 0, 0, luid, 0,
                                                &test_allocator);
   CHECK(k->dev != NULL);
   if (!k->dev)
      return false;
   r = pan_kmod_dev_query_user_va_range(k->dev);
   start = MAX2(r.start, PANVK_BOTTOM);
   size = r.start + r.size - start;
   k->vm = pan_kmod_vm_create(k->dev, 0, start, size);
   if (!k->vm)
      return false;
   pan_wddm_kmod_vm_explicit_va_range(k->vm, &start, &size);
   k->heap_start = start;
   k->heap_end = start + size;
   return true;
}

static void
test_fallback_exhausted(void)
{
   static const uint64_t grant_mib[FALLBACK_DEVICES] = { 2560, 256, 128, 64,
                                                         32, 32 };
   struct fake_ctx ctx[FALLBACK_DEVICES + FALLBACK_EXTRA_TRIES + 1];
   struct vkdev k[FALLBACK_DEVICES];
   struct vkdev extra;
   uint64_t at = VK_VA_START;
   unsigned lines;

   vidmm_reset(&V0);
   V0.reserve_high_fails = true;
   xp_fill(true);
   for (unsigned i = 0; i < ARRAY_SIZE(ctx); i++)
      ctx[i] = (struct fake_ctx){ &V0, OWNER_VK, 0 };

   for (unsigned i = 0; i < FALLBACK_DEVICES; i++) {
      CHECK(vkdev_try_open(&k[i], &ctx[i], LUID_O));
      /* 子区间从 1 GiB 起首尾相接，正好铺满 [1 GiB, 4 GiB) */
      CHECK(k[i].heap_start == MAX2(at, PANVK_BOTTOM));
      CHECK(k[i].heap_end == at + (grant_mib[i] << 20));
      at += grant_mib[i] << 20;
   }
   CHECK(at == VK_VA_END);

   /* 分完之后连试三次：每次都失败，原因行只写一次，不写"不预留照建"的行 */
   if (!stderr_capture_begin()) {
      CHECK(!"cannot capture stderr");
   } else {
      for (unsigned t = 0; t < FALLBACK_EXTRA_TRIES; t++) {
         const bool vm_ok =
            vkdev_try_open(&extra, &ctx[FALLBACK_DEVICES + t], LUID_O);

         if (vm_ok)
            fprintf(stderr, "try %u after exhaustion: VM created, heap "
                    "[0x%llx, 0x%llx)\n", t + 1,
                    (unsigned long long)extra.heap_start,
                    (unsigned long long)extra.heap_end);
         CHECK(!vm_ok);
         /* 建出来的 VM 不能与已分出的子区间重叠 */
         for (unsigned i = 0; vm_ok && i < FALLBACK_DEVICES; i++)
            CHECK(extra.heap_end <= k[i].heap_start ||
                  k[i].heap_end <= extra.heap_start);
         vkdev_close(&extra);
      }
      lines = stderr_capture_end(FALLBACK_EXHAUSTED_LINE);
      CHECK(lines == 1);
      if (!stderr_capture_begin()) {
         CHECK(!"cannot capture stderr");
      } else {
         /* 再试一次，只为数"不预留照建"一行：分完之后不应走到重新预留 */
         const unsigned reserve_before = V0.reserve_calls;

         if (vkdev_try_open(&extra, &ctx[FALLBACK_DEVICES +
                                         FALLBACK_EXTRA_TRIES], LUID_O))
            CHECK(!"VM created after exhaustion");
         vkdev_close(&extra);
         CHECK(stderr_capture_end("go on without a reservation") == 0);
         CHECK(V0.reserve_calls == reserve_before);
      }
   }

   /* 销毁第 3 个设备（128 MiB）：下一个设备复用它放回的子区间 */
   {
      const uint64_t s = k[2].heap_start, e = k[2].heap_end;

      vkdev_close(&k[2]);
      CHECK(vkdev_try_open(&k[2], &ctx[2], LUID_O));
      CHECK(k[2].heap_start == s && k[2].heap_end == e);
   }

   for (unsigned i = 0; i < FALLBACK_DEVICES; i++)
      vkdev_close(&k[i]);
   CHECK(!vidmm_overlaps(&V0, VK_VA_START, VK_VA_END, KIND_RESV));
   vidmm_reset(&V0);
   xp_fill(true);
}

/* 同一进程的地址空间里，低处的整窗已被本池看不见的一方预留。
 * 开发板实测（vkinterop -ext d3d12，同一进程先开 D3D12 设备再开 Vulkan）：
 * D3D12 用户态驱动第一个 D3D12 设备的内部逻辑设备预留了
 * [0x100000000, 0x200000000)；同一驱动的第二个 D3D12 设备（记账键是另一个运行时
 * 适配器句柄，另一份池）与 Vulkan 驱动（另一个 DLL，另一张池表）再从
 * 0x100000000 预留，都回 0xC0000001（回调传输上是 E_FAIL），整进程退回
 * [1 GiB, 4 GiB)。改后试下一窗 */
#define LUID_P   0x0000000100000011ull
#define LUID_Q   0x0000000100000012ull
#define LUID_R   0x0000000100000013ull

static void
test_window_busy_elsewhere(void)
{
   struct proc p;
   struct vkdev k2;
   unsigned lines;

   memset(&p, 0, sizeof(p));
   p.next_handle = 0x1000;

   /* 1. 另一个驱动占了第一窗：第一窗回 0xC0000001，第二窗成功；窗口表记
    *    0x200000000，不进退路，日志一行写出两段区间与状态码 */
   vidmm_reset(&V0);
   xp_fill(true);
   vidmm_add(&V0, WIN(0), WIN_END(0), KIND_RESV, OWNER_OTHER);
   CHECK(stderr_capture_begin());
   CHECK(vkdev_open(&p.k1, &V0, OWNER_VK, LUID_P));
   lines = stderr_capture_end(
      "GPU VA window [0x100000000, 0x200000000) is not free in this process "
      "(nt=0xC0000001), another driver or VA pool holds it; reserved "
      "[0x200000000, 0x300000000) instead after 1 busy window(s)");
   CHECK(lines == 1);
   CHECK(V0.reserve_calls == 2 && V0.last_reserve_base == WIN(1));
   CHECK(p.k1.heap_start == WIN_HEAP(1) && p.k1.heap_end == WIN_END(1));
   {
      const struct pan_kmod_va_range r =
         pan_kmod_dev_query_user_va_range(p.k1.dev);

      CHECK(r.start == WIN_BASE && r.size == WIN_SIZE);   /* 没有退回 */
   }
   CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == 0);
   CHECK(vidmm_mapped_in(&V0, OWNER_VK, WIN(1), WIN_END(1)));

   /* 同一池的第二个设备：第一窗仍被占（再试一次），本池持有的第二窗不试，
    * 取第三窗 */
   counters_reset(&V0);
   CHECK(vkdev_open(&k2, &V0, OWNER_VK2, LUID_P));
   CHECK(V0.reserve_calls == 2 && V0.last_reserve_base == WIN(2));
   CHECK(k2.heap_start == WIN_HEAP(2) && k2.heap_end == WIN_END(2));
   CHECK(vk_map(&p, &k2, 0xfffff000, 1, NULL) == 0);
   CHECK(vidmm_maps_disjoint(&V0));

   /* 释放按窗口表里的实际起点：后建的销毁不放窗；最后一个销毁时放第二、三窗，
    * 另一方的第一窗原样留着 */
   counters_reset(&V0);
   vkdev_close(&k2);
   CHECK(V0.free_calls == 0);
   vkdev_close(&p.k1);
   CHECK(V0.free_calls == 2);
   CHECK(!vidmm_overlaps(&V0, WIN(1), WIN_END(2), KIND_RESV | KIND_MAP | KIND_SUB));
   CHECK(vidmm_owner_at(&V0, WIN(0)) == -OWNER_OTHER);

   /* 没有记成退回：同一适配器再建设备仍取 4 GiB 以上的窗 */
   counters_reset(&V0);
   CHECK(vkdev_open(&p.k1, &V0, OWNER_VK, LUID_P));
   CHECK(V0.reserve_calls == 2 && p.k1.heap_start == WIN_HEAP(1));
   vkdev_close(&p.k1);

   /* 2. 开发板上第 38 行的形状：同一驱动里两份池（回调传输，LUID 0，记账键是
    *    两个运行时适配器句柄），同一张地址空间。第二份池的第一窗回 0xC0000001，
    *    改取第二窗；两个设备的堆不重叠，各自释放自己的窗 */
   vidmm_reset(&V0);
   xp_fill(true);
   xp.va_share_key = fake_va_share_key;
   CHECK(vkdev_open_key(&p.k1, &V0, OWNER_VK, 0, 0x0000000b00000001ull));
   CHECK(V0.reserve_calls == 1 && V0.last_reserve_base == WIN(0));
   CHECK(vkdev_open_key(&k2, &V0, OWNER_VK2, 0, 0x0000000b00000002ull));
   CHECK(V0.reserve_calls == 3 && V0.last_reserve_base == WIN(1));
   CHECK(k2.heap_start >= p.k1.heap_end);
   CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == 0);
   CHECK(vk_map(&p, &k2, 0xfffff000, 1, NULL) == 0);
   CHECK(vidmm_maps_disjoint(&V0));
   counters_reset(&V0);
   vkdev_close(&k2);
   CHECK(V0.free_calls == 1 && V0.last_free_base == WIN(1));
   vkdev_close(&p.k1);
   CHECK(V0.free_calls == 2 && V0.last_free_base == WIN(0));
   xp.va_share_key = NULL;

   /* 3. 4 GiB 以上全被占：127 窗逐个回 0xC0000001 后退回 [1 GiB, 4 GiB)，与改前
    *    的退路相同；原因行写一次，带试过的个数与第一窗的状态码 */
   vidmm_reset(&V0);
   xp_fill(true);
   vidmm_add(&V0, WIN(0), WIN_LIMIT, KIND_RESV, OWNER_OTHER);
   CHECK(stderr_capture_begin());
   CHECK(vkdev_open(&p.k1, &V0, OWNER_VK, LUID_Q));
   lines = stderr_capture_end(
      "above 4 GiB failed: 127 of 127 window(s) tried were not free (first "
      "[0x100000000, 0x200000000) nt=0xC0000001)");
   CHECK(lines == 1);
   CHECK(V0.reserve_calls == WIN_SLOTS + 1);
   CHECK(V0.last_reserve_base == VK_VA_START);
   CHECK(p.k1.heap_start == VK_VA_START && p.k1.heap_end == 0xE0000000ull);
   {
      const struct pan_kmod_va_range r =
         pan_kmod_dev_query_user_va_range(p.k1.dev);

      CHECK(r.start == VK_VA_START && r.size == VK_VA_END - VK_VA_START);
   }
   vkdev_close(&p.k1);

   /* 4. 第一窗被占、试第二窗时设备已移除：建 VM 失败，不再试下一窗，也不进
    *    退路；同一适配器之后仍取 4 GiB 以上的窗 */
   vidmm_reset(&V0);
   xp_fill(true);
   vidmm_add(&V0, WIN(0), WIN_END(0), KIND_RESV, OWNER_OTHER);
   V0.removed_after = 1;
   {
      struct pan_kmod_dev *dev =
         pan_wddm_kmod_dev_create_with_xport(&xp, ctx_take(&V0, OWNER_VK), 0, 0,
                                             LUID_R, 0, &test_allocator);

      CHECK(dev != NULL);
      if (dev) {
         const struct pan_kmod_va_range r = pan_kmod_dev_query_user_va_range(dev);
         struct pan_kmod_vm *vm =
            pan_kmod_vm_create(dev, 0, MAX2(r.start, PANVK_BOTTOM),
                               r.start + r.size - MAX2(r.start, PANVK_BOTTOM));

         CHECK(vm == NULL);
         CHECK(V0.reserve_calls == 2 && V0.last_reserve_base == WIN(1));
         CHECK(pan_wddm_kmod_dev_is_removed(dev));
         if (vm)
            pan_kmod_vm_destroy(vm);
         pan_kmod_dev_destroy(dev);
      }
   }
   vidmm_reset(&V0);
   vidmm_add(&V0, WIN(0), WIN_END(0), KIND_RESV, OWNER_OTHER);
   CHECK(vkdev_open(&p.k1, &V0, OWNER_VK, LUID_R));
   CHECK(p.k1.heap_start == WIN_HEAP(1) && p.k1.heap_end == WIN_END(1));
   vkdev_close(&p.k1);

   vidmm_reset(&V0);
   xp_fill(true);
}

#define LUID_S   0x0000000100000014ull
#define LUID_T   0x0000000100000015ull

/* 内存不足的两个码 [SDK: shared/ntstatus.h STATUS_NO_MEMORY、
 * STATUS_GRAPHICS_NO_VIDEO_MEMORY] */
#define NT_NO_MEMORY        ((NTSTATUS)0xC0000017L)
#define NT_NO_VIDEO_MEMORY  ((NTSTATUS)0xC01E0100L)
#define OOM_FIRST_MAP_LINE  "the reservation is kept and the next explicit map checks it again"

/* 整窗里第一次显式映射因内存不足失败（唯一的 VM）：不放整窗、不记退路，失败正常
 * 上报，预留仍待验证；内存不足消失之后下一次映射落在整窗里，同进程之后建的逻辑
 * 设备仍取 4 GiB 以上的第一窗。主机内存不足与显存不足各试一次；原因行每个进程只
 * 写第一次，第二个码不再写 */
static void
test_first_map_no_memory(void)
{
   static const NTSTATUS codes[2] = { NT_NO_MEMORY, NT_NO_VIDEO_MEMORY };
   static const uint64_t luids[2] = { LUID_S, LUID_T };
   struct proc p;
   struct vkdev k;
   int lines;

   for (unsigned i = 0; i < 2; i++) {
      vidmm_reset(&V0);
      xp_fill(true);
      proc_open_luid(&p, luids[i]);
      CHECK(V0.reserve_calls == 1 && V0.last_reserve_base == WIN(0));
      counters_reset(&V0);
      V0.map_nt = codes[i];
      CHECK(stderr_capture_begin());
      CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == -1);   /* 失败正常上报 */
      CHECK(vk_map(&p, &p.k1, 0xffffe000, 1, NULL) == -1);
      lines = stderr_capture_end(OOM_FIRST_MAP_LINE);
      CHECK(lines == (i == 0 ? 1 : 0));
      CHECK(V0.map_calls == 2);             /* 没有按"放掉预留"重试 */
      CHECK(V0.free_calls == 0);            /* 没有放整窗 */
      CHECK(vidmm_owner_at(&V0, WIN(0)) == -OWNER_VK);
      CHECK(vidmm_owner_at(&V0, WIN_HEAP(0)) == -OWNER_VK);

      V0.map_nt = 0;
      CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == 0);
      CHECK(V0.free_calls == 0);
      CHECK(vidmm_owner_at(&V0, heap_va(&p.k1, 0xfffff000)) == OWNER_VK);
      proc_close(&p);

      vidmm_reset(&V0);
      if (vkdev_open(&k, &V0, OWNER_VK, luids[i])) {
         CHECK(k.heap_start == WIN_HEAP(0) && k.heap_end == WIN_END(0));
         vkdev_close(&k);
      }
   }
   vidmm_reset(&V0);
   xp_fill(true);
}

/* 与 pan_wddm_kmod_priv.h 的 PAN_WDDM_VA_DATA_WINDOW_MAX 一致（单 VM 数据窗
 * 数组上限）。本测试只引公开头，不用私有的结构布局 */
#define DATA_WIN_MAX 16u

/* ---- 21. 独立数据窗（pan_kmod_vm_add_va_window）：同一 VM 按需再预留 4 GiB
 * 窗、与首窗和其它 VM 不重叠、映射/解除覆盖新窗、销毁全部归还、不泄漏槽位、
 * 窗用尽/退路/无预留入口时安全失败且不破坏已有首窗 ---- */
static void
test_data_windows(void)
{
   struct proc p;
   struct vkdev k2, k3;
   uint64_t ws1 = 0, ws2 = 0, sz = 0, hs = 0, hsz = 0;

   /* 21a. 第 2、第 3 个窗 + 另一 VM 首窗不重叠 + 映射/解除覆盖新窗 + 销毁归还 */
   vidmm_reset(&V0);
   xp_fill(true);
   memset(&p, 0, sizeof(p));
   p.next_handle = 0x1000;
   CHECK(vkdev_open(&p.k1, &V0, OWNER_VK, LUID_DA));
   CHECK(p.k1.heap_start == WIN_HEAP(0) && p.k1.heap_end == WIN_END(0));
   CHECK(V0.reserve_calls == 1);

   CHECK(pan_kmod_vm_add_va_window(p.k1.vm, &ws1, &sz) == 0);
   CHECK(ws1 == WIN(1) && sz == WIN_SIZE);
   CHECK(V0.reserve_calls == 2 && V0.last_reserve_base == WIN(1) &&
         V0.last_reserve_size == WIN_SIZE);
   CHECK(pan_kmod_vm_add_va_window(p.k1.vm, &ws2, &sz) == 0);
   CHECK(ws2 == WIN(2) && sz == WIN_SIZE);
   CHECK(V0.reserve_calls == 3 && V0.last_reserve_base == WIN(2));
   CHECK(ws1 >= p.k1.heap_end && ws2 >= ws1 + WIN_SIZE);

   /* 首窗的显式 VA 堆区间不变 */
   hs = WIN_HEAP(0);
   hsz = WIN_SIZE - WIN_BOTTOM;
   pan_wddm_kmod_vm_explicit_va_range(p.k1.vm, &hs, &hsz);
   CHECK(hs == WIN_HEAP(0) && hsz == WIN_SIZE - WIN_BOTTOM);

   /* 另一 VM 的首窗取下一窗，不与本 VM 的 3 个窗重叠 */
   CHECK(vkdev_open(&k2, &V0, OWNER_VK2, LUID_DA));
   CHECK(k2.heap_start == WIN_HEAP(3) && k2.heap_end == WIN_END(3));
   CHECK(V0.reserve_calls == 4 && V0.last_reserve_base == WIN(3));

   /* 映射落在数据窗里被接受；解除走预留区 NoAccess（resv_covers 覆盖数据窗） */
   CHECK(vk_map_va(&p, &p.k1, ws1 + 0x100000, 16, NULL) == 0);
   CHECK(vidmm_owner_at(&V0, ws1 + 0x100000) == OWNER_VK);
   counters_reset(&V0);
   CHECK(vm_unmap_va(p.k1.vm, ws1 + 0x100000, 16) == 0);
   CHECK(V0.noaccess_calls == 1 && V0.free_calls == 0 && V0.free_rejects == 0);
   CHECK(V0.last_noaccess_base == ws1 + 0x100000);
   CHECK(vidmm_owner_at(&V0, ws1 + 0x100000) == -OWNER_VK);
   /* 第 3 个窗也同样可用 */
   CHECK(vk_map_va(&p, &p.k1, ws2 + 0x200000, 8, NULL) == 0);
   CHECK(vidmm_owner_at(&V0, ws2 + 0x200000) == OWNER_VK);
   counters_reset(&V0);
   CHECK(vm_unmap_va(p.k1.vm, ws2 + 0x200000, 8) == 0);
   CHECK(V0.noaccess_calls == 1 && V0.free_calls == 0);

   /* 销毁第一个 VM：两个数据窗整窗 Free 归还、槽位释放；首窗留在池里给后面的
    * 设备用（k2 还在），不泄漏 */
   CHECK(vk_map_va(&p, &p.k1, ws2 + 0x500000, 8, NULL) == 0);
   counters_reset(&V0);
   vkdev_close(&p.k1);
   p.k1.vm = NULL;
   p.k1.dev = NULL;
   CHECK(V0.free_calls == 2 && V0.free_rejects == 0);
   CHECK(V0.last_free_base == ws2 && V0.last_free_size == WIN_SIZE);
   CHECK(vidmm_owner_at(&V0, ws1) == 0 && vidmm_owner_at(&V0, ws2) == 0);
   CHECK(vidmm_owner_at(&V0, WIN(0)) == -OWNER_VK);
   CHECK(vidmm_map_count(&V0, OWNER_VK) == 0);

   /* 反复申请/销毁 40 轮：每轮 1 首窗 + 2 数据窗共 3 个窗，若数据窗归还泄漏
    * 表项，64 个槽位撑不到 40 轮（40×3=120）就会失败；复用空槽应全程成功。
    * 用固定的假上下文，避免 ctx_take 的环形池绕回把还在用的 k2/p 的上下文改掉 */
   struct fake_ctx loop_ctx = { .v = &V0, .owner = OWNER_VK, .adapter = 0 };

   for (unsigned i = 0; i < 40; i++) {
      uint64_t a = 0, b = 0, z = 0;

      CHECK(vkdev_open_ctx(&k3, &loop_ctx, LUID_DA));
      CHECK(k3.heap_start != 0 && k3.heap_end == k3.heap_start + WIN_SIZE - WIN_BOTTOM);
      CHECK(pan_kmod_vm_add_va_window(k3.vm, &a, &z) == 0 && z == WIN_SIZE);
      CHECK(pan_kmod_vm_add_va_window(k3.vm, &b, &z) == 0 && z == WIN_SIZE);
      CHECK(a != b && a >= k3.heap_end && b >= a + (WIN_SIZE - WIN_BOTTOM));
      CHECK(a != WIN(3) && b != WIN(3) && a != WIN(0) && b != WIN(0));
      counters_reset(&V0);
      vkdev_close(&k3);
      CHECK(V0.free_calls == 2 && V0.free_rejects == 0);
      CHECK(vidmm_owner_at(&V0, a) == 0 && vidmm_owner_at(&V0, b) == 0);
   }

   /* 最后一个 VM 销毁：池里所有窗（含首窗）完整释放 */
   counters_reset(&V0);
   vkdev_close(&k2);
   CHECK(V0.free_calls == 2 && V0.free_rejects == 0);
   for (unsigned i = 0; i < 4; i++)
      CHECK(vidmm_owner_at(&V0, WIN(i)) == 0);
   proc_close(&p);

   /* 21b. 单 VM 数据窗数组上限：16 个都成功且互不重叠、4 GiB 对齐；第 17 个
    * 安全失败且不改动已有首窗/数据窗 */
   vidmm_reset(&V0);
   xp_fill(true);
   proc_open_luid(&p, LUID_DB);
   CHECK(p.k1.heap_start == WIN_HEAP(0) && p.k1.heap_end == WIN_END(0));
   {
      uint64_t wins[DATA_WIN_MAX];

      for (unsigned i = 0; i < DATA_WIN_MAX; i++) {
         CHECK(pan_kmod_vm_add_va_window(p.k1.vm, &wins[i], &sz) == 0);
         CHECK(wins[i] == WIN(i + 1) && sz == WIN_SIZE);
         for (unsigned j = 0; j < i; j++)
            CHECK(wins[j] + WIN_SIZE <= wins[i] || wins[i] + WIN_SIZE <= wins[j]);
      }
      CHECK(V0.reserve_calls == 1 + DATA_WIN_MAX);
      ws1 = 0x1234;
      sz = 0x5678;
      CHECK(pan_kmod_vm_add_va_window(p.k1.vm, &ws1, &sz) ==
            PAN_KMOD_VM_ADD_WINDOW_EXHAUSTED);
      CHECK(ws1 == 0 && sz == 0);
      CHECK(V0.reserve_calls == 1 + DATA_WIN_MAX);
      /* 首窗仍在、映射照旧成功 */
      pan_wddm_kmod_vm_explicit_va_range(p.k1.vm, &hs, &hsz);
      CHECK(hs == WIN_HEAP(0) && hsz == WIN_SIZE - WIN_BOTTOM);
      CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == 0);
      CHECK(vk_unmap(&p, &p.k1, 0xfffff000, 1) == 0);
      counters_reset(&V0);
      /* 销毁释放 17 个窗（首窗 + 16 个数据窗） */
      vkdev_close(&p.k1);
      p.k1.vm = NULL;
      p.k1.dev = NULL;
      CHECK(V0.free_calls == 1 + DATA_WIN_MAX && V0.free_rejects == 0);
      for (unsigned i = 0; i <= DATA_WIN_MAX; i++)
         CHECK(vidmm_owner_at(&V0, WIN(i)) == 0);
      proc_close(&p);
   }

   /* 21c. 窗口表用尽（64 窗）：再申请数据窗回 EXHAUSTED、不向 VidMm 发起预留、
    * 不破坏已有首窗 */
   vidmm_reset(&V0);
   xp_fill(true);
   memset(&p, 0, sizeof(p));
   p.next_handle = 0x1000;
   CHECK(vkdev_open(&p.k1, &V0, OWNER_VK, LUID_DC));
   {
      struct pan_kmod_vm *vms[WIN_MAX - 1];

      for (unsigned i = 0; i < ARRAY_SIZE(vms); i++)
         vms[i] = pan_kmod_vm_create(p.k1.dev, 0, WIN(0), WIN_SIZE);
      CHECK(V0.reserve_calls == WIN_MAX);
      counters_reset(&V0);
      ws1 = 0x1234;
      sz = 0x5678;
      CHECK(pan_kmod_vm_add_va_window(p.k1.vm, &ws1, &sz) ==
            PAN_KMOD_VM_ADD_WINDOW_EXHAUSTED);
      CHECK(V0.reserve_calls == 0 && V0.free_calls == 0);
      CHECK(ws1 == 0 && sz == 0);
      CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == 0);
      counters_reset(&V0);
      CHECK(vk_unmap(&p, &p.k1, 0xfffff000, 1) == 0);
      CHECK(V0.noaccess_calls == 1 && V0.free_calls == 0);
      CHECK(vidmm_owner_at(&V0, WIN(0)) == -OWNER_VK);
      for (unsigned i = 0; i < ARRAY_SIZE(vms); i++) {
         if (vms[i])
            pan_kmod_vm_destroy(vms[i]);
      }
      proc_close(&p);
      CHECK(vidmm_owner_at(&V0, WIN(0)) == 0);
   }

   /* 21d. 退路区间 [1 GiB, 4 GiB) 单窗：申请数据窗回 UNSUPPORTED、不预留、
    * 不破坏已有子区间；映射/解除照旧 */
   vidmm_reset(&V0);
   V0.reserve_high_fails = true;
   xp_fill(true);
   proc_open_luid(&p, LUID_DD);
   CHECK(p.k1.heap_start == VK_VA_START && p.k1.heap_end == 0xE0000000ull);
   counters_reset(&V0);
   ws1 = 0x1234;
   sz = 0x5678;
   CHECK(pan_kmod_vm_add_va_window(p.k1.vm, &ws1, &sz) ==
         PAN_KMOD_VM_ADD_WINDOW_UNSUPPORTED);
   CHECK(V0.reserve_calls == 0 && ws1 == 0 && sz == 0);
   pan_wddm_kmod_vm_explicit_va_range(p.k1.vm, &hs, &hsz);
   CHECK(hs == VK_VA_START && hsz == 0xE0000000ull - VK_VA_START);
   CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == 0);
   CHECK(vk_unmap(&p, &p.k1, 0xfffff000, 1) == 0);
   proc_close(&p);

   /* 21e. 没有预留入口（xp_fill(false)）或运行时回调为空（reserve_absent）：
    * 申请数据窗回 UNSUPPORTED、不预留，映射照常 */
   vidmm_reset(&V0);
   xp_fill(false);
   proc_open_luid(&p, LUID_DE);
   CHECK(V0.reserve_calls == 0);
   CHECK(pan_kmod_vm_add_va_window(p.k1.vm, &ws1, &sz) ==
         PAN_KMOD_VM_ADD_WINDOW_UNSUPPORTED);
   CHECK(V0.reserve_calls == 0 && ws1 == 0 && sz == 0);
   CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == 0);
   proc_close(&p);

   vidmm_reset(&V0);
   V0.reserve_absent = true;
   xp_fill(true);
   proc_open_luid(&p, LUID_DF);
   CHECK(V0.reserve_calls == 0);
   CHECK(pan_kmod_vm_add_va_window(p.k1.vm, &ws1, &sz) ==
         PAN_KMOD_VM_ADD_WINDOW_UNSUPPORTED);
   CHECK(V0.reserve_calls == 0);
   CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == 0);
   proc_close(&p);
   V0.reserve_absent = false;
   xp_fill(true);

   /* 21f. 扩窗能力判断 pan_kmod_dev_can_add_va_windows：
    *   - 有预留入口且能预留：true（探测预留一个 4 GiB 窗后立即放掉，结果缓存，
    *     第二次问不再调 reserve）；
    *   - 无预留入口（xp_fill(false)）：false、零预留调用；
    *   - 运行时的回调为 NULL（reserve_absent）：探测回 ENTRY_ABSENT → false，并
    *     缓存住不再探测；
    *   - 退路 [1 GiB, 4 GiB) 单窗：false、不发起探测预留。 */
   {
      struct pan_kmod_dev *cdev;

      vidmm_reset(&V0);
      xp_fill(true);
      cdev = pan_wddm_kmod_dev_create_with_xport(&xp,
                                                 ctx_take(&V0, OWNER_D3D),
                                                 0, 0, 0x0000000100000201ull,
                                                 0, &test_allocator);
      CHECK(cdev != NULL);
      if (cdev) {
         counters_reset(&V0);
         CHECK(pan_kmod_dev_can_add_va_windows(cdev));
         /* 探测：对 WIN0 预留一次成功并立即放掉 */
         CHECK(V0.reserve_calls == 1 && V0.last_reserve_base == WIN(0) &&
               V0.last_reserve_size == WIN_SIZE);
         CHECK(V0.free_calls == 1 && V0.last_free_base == WIN(0) &&
               V0.last_free_size == WIN_SIZE);
         CHECK(vidmm_owner_at(&V0, WIN(0)) == 0);
         /* 缓存命中：不再调 reserve */
         counters_reset(&V0);
         CHECK(pan_kmod_dev_can_add_va_windows(cdev));
         CHECK(V0.reserve_calls == 0 && V0.free_calls == 0);
         pan_kmod_dev_destroy(cdev);
      }

      /* 无预留入口：false，零内核调用 */
      vidmm_reset(&V0);
      xp_fill(false);
      cdev = pan_wddm_kmod_dev_create_with_xport(&xp,
                                                 ctx_take(&V0, OWNER_D3D),
                                                 0, 0, 0x0000000100000202ull,
                                                 0, &test_allocator);
      CHECK(cdev != NULL);
      if (cdev) {
         counters_reset(&V0);
         CHECK(!pan_kmod_dev_can_add_va_windows(cdev));
         CHECK(V0.reserve_calls == 0 && V0.free_calls == 0);
         pan_kmod_dev_destroy(cdev);
      }

      /* 运行时回调为 NULL（reserve_absent）：回调传输返回 ENTRY_ABSENT →
       * false，且记下结论，再问不再探测 */
      vidmm_reset(&V0);
      V0.reserve_absent = true;
      xp_fill(true);
      cdev = pan_wddm_kmod_dev_create_with_xport(&xp,
                                                 ctx_take(&V0, OWNER_D3D),
                                                 0, 0, 0x0000000100000203ull,
                                                 0, &test_allocator);
      CHECK(cdev != NULL);
      if (cdev) {
         counters_reset(&V0);
         CHECK(!pan_kmod_dev_can_add_va_windows(cdev));
         CHECK(V0.reserve_calls == 0 && V0.free_calls == 0);
         CHECK(!pan_kmod_dev_can_add_va_windows(cdev));
         CHECK(V0.reserve_calls == 0 && V0.free_calls == 0);
         pan_kmod_dev_destroy(cdev);
      }
      V0.reserve_absent = false;

      /* 退路 [1 GiB, 4 GiB) 单窗：false、不探测预留 */
      vidmm_reset(&V0);
      V0.reserve_high_fails = true;
      xp_fill(true);
      proc_open_luid(&p, 0x0000000100000204ull);
      CHECK(p.k1.heap_start == VK_VA_START && p.k1.heap_end == 0xE0000000ull);
      counters_reset(&V0);
      CHECK(!pan_kmod_dev_can_add_va_windows(p.k1.dev));
      CHECK(V0.reserve_calls == 0 && V0.free_calls == 0);
      proc_close(&p);
      xp_fill(true);
   }
}

#define LUID_DG  0x0000000100000107ull
#define LUID_DH  0x0000000100000108ull
#define LUID_DI  0x0000000100000109ull

/* ---- 21g. 按给定起点开数据窗（pan_kmod_vm_add_va_window_at，D3D12 按 GPU 地址
 * 回放）：空窗按地址开出、起点等于请求值；本池别的 VM 持有的窗（首窗或数据窗）
 * 回 BUSY 且不向 VidMm 发起预留；池外占着的回 BUSY；不对齐、低于 4 GiB、超过
 * 512 GiB 回 FAILED；单 VM 数据窗数组满与窗口表满回 EXHAUSTED 且不预留；VM 销毁
 * 后这个窗可以再开。
 * 21h. 多 VM 争窗：A 的数据窗与填充 VM 把表占满时 B 扩窗回 EXHAUSTED、B 的首窗
 * 映射照旧；A 销毁后 B 再扩窗成功并复用空槽 ---- */
static void
test_data_window_at(void)
{
   struct proc p;
   struct vkdev k2;
   uint64_t sz = 0, ws = 0;

   /* 21g */
   vidmm_reset(&V0);
   xp_fill(true);
   memset(&p, 0, sizeof(p));
   p.next_handle = 0x1000;
   CHECK(vkdev_open(&p.k1, &V0, OWNER_VK, LUID_DG));
   CHECK(p.k1.heap_start == WIN_HEAP(0) && p.k1.heap_end == WIN_END(0));
   CHECK(vkdev_open(&k2, &V0, OWNER_VK2, LUID_DG));
   CHECK(k2.heap_start == WIN_HEAP(1) && k2.heap_end == WIN_END(1));

   /* 空窗：按地址开出，起点等于请求值；映射落在里面被接受 */
   counters_reset(&V0);
   sz = 0x5678;
   CHECK(pan_kmod_vm_add_va_window_at(p.k1.vm, WIN(5), &sz) == 0);
   CHECK(sz == WIN_SIZE);
   CHECK(V0.reserve_calls == 1 && V0.last_reserve_base == WIN(5) &&
         V0.last_reserve_size == WIN_SIZE);
   CHECK(vidmm_owner_at(&V0, WIN(5)) == -OWNER_VK);
   CHECK(vk_map_va(&p, &p.k1, WIN(5) + 0x100000, 16, NULL) == 0);
   CHECK(vidmm_owner_at(&V0, WIN(5) + 0x100000) == OWNER_VK);
   /* 首窗的显式 VA 堆区间不变 */
   {
      uint64_t hs = WIN_HEAP(0), hsz = WIN_SIZE - WIN_BOTTOM;

      pan_wddm_kmod_vm_explicit_va_range(p.k1.vm, &hs, &hsz);
      CHECK(hs == WIN_HEAP(0) && hsz == WIN_SIZE - WIN_BOTTOM);
   }

   /* 本池别的 VM 持有的窗：B 的首窗、A 的数据窗、A 自己已开的窗都回 BUSY，
    * 不向 VidMm 发起预留 */
   counters_reset(&V0);
   sz = 0x5678;
   CHECK(pan_kmod_vm_add_va_window_at(p.k1.vm, WIN(1), &sz) ==
         PAN_KMOD_VM_ADD_WINDOW_BUSY);
   CHECK(sz == 0);
   CHECK(pan_kmod_vm_add_va_window_at(k2.vm, WIN(5), &sz) ==
         PAN_KMOD_VM_ADD_WINDOW_BUSY);
   CHECK(pan_kmod_vm_add_va_window_at(k2.vm, WIN(0), &sz) ==
         PAN_KMOD_VM_ADD_WINDOW_BUSY);
   CHECK(pan_kmod_vm_add_va_window_at(p.k1.vm, WIN(5), &sz) ==
         PAN_KMOD_VM_ADD_WINDOW_BUSY);
   CHECK(V0.reserve_calls == 0);

   /* 池外（别的驱动或别的进程）占着：VidMm 回 0xC0000001，按 BUSY */
   vidmm_add(&V0, WIN(7), WIN_END(7), KIND_RESV, OWNER_OTHER);
   counters_reset(&V0);
   CHECK(pan_kmod_vm_add_va_window_at(p.k1.vm, WIN(7), &sz) ==
         PAN_KMOD_VM_ADD_WINDOW_BUSY);
   CHECK(sz == 0 && V0.reserve_calls == 1 && V0.last_reserve_base == WIN(7));
   CHECK(vidmm_owner_at(&V0, WIN(7)) == -OWNER_OTHER);

   /* VidMm 回别的失败码：FAILED */
   counters_reset(&V0);
   V0.reserve_nt = NT_INVALID_PARAMETER;
   CHECK(pan_kmod_vm_add_va_window_at(p.k1.vm, WIN(8), &sz) ==
         PAN_KMOD_VM_ADD_WINDOW_FAILED);
   CHECK(sz == 0 && V0.reserve_calls == 1);
   V0.reserve_nt = 0;

   /* 不对齐、低于 4 GiB、整窗越过 512 GiB：FAILED，不预留 */
   counters_reset(&V0);
   CHECK(pan_kmod_vm_add_va_window_at(p.k1.vm, WIN(9) + 0x10000, &sz) ==
         PAN_KMOD_VM_ADD_WINDOW_FAILED);
   CHECK(pan_kmod_vm_add_va_window_at(p.k1.vm, 0, &sz) ==
         PAN_KMOD_VM_ADD_WINDOW_FAILED);
   CHECK(pan_kmod_vm_add_va_window_at(p.k1.vm, 0x80000000ull, &sz) ==
         PAN_KMOD_VM_ADD_WINDOW_FAILED);
   CHECK(pan_kmod_vm_add_va_window_at(p.k1.vm, WIN_LIMIT, &sz) ==
         PAN_KMOD_VM_ADD_WINDOW_FAILED);
   CHECK(pan_kmod_vm_add_va_window_at(p.k1.vm, ~0ull - WIN_SIZE + 1, &sz) ==
         PAN_KMOD_VM_ADD_WINDOW_FAILED);
   CHECK(V0.reserve_calls == 0 && sz == 0);
   /* 最后一个整窗 [508 GiB, 512 GiB) 可以开 */
   CHECK(pan_kmod_vm_add_va_window_at(p.k1.vm, WIN_LIMIT - WIN_SIZE, &sz) ==
         0);
   CHECK(sz == WIN_SIZE && V0.last_reserve_base == WIN_LIMIT - WIN_SIZE);
   /* 空参数：UNSUPPORTED */
   CHECK(pan_kmod_vm_add_va_window_at(NULL, WIN(10), &sz) ==
         PAN_KMOD_VM_ADD_WINDOW_UNSUPPORTED);
   CHECK(pan_kmod_vm_add_va_window_at(p.k1.vm, WIN(10), NULL) ==
         PAN_KMOD_VM_ADD_WINDOW_UNSUPPORTED);

   /* 单 VM 数据窗数组满（A 已有 2 个，再自动扩 14 个）：按地址再开回 EXHAUSTED，
    * 不预留 */
   for (unsigned i = 0; i < DATA_WIN_MAX - 2; i++)
      CHECK(pan_kmod_vm_add_va_window(p.k1.vm, &ws, &sz) == 0);
   counters_reset(&V0);
   CHECK(pan_kmod_vm_add_va_window_at(p.k1.vm, WIN(100), &sz) ==
         PAN_KMOD_VM_ADD_WINDOW_EXHAUSTED);
   CHECK(sz == 0 && V0.reserve_calls == 0);
   CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == 0);

   /* A 销毁：它的数据窗全部归还，B 可以按地址开 A 的那个窗 */
   counters_reset(&V0);
   vkdev_close(&p.k1);
   p.k1.vm = NULL;
   p.k1.dev = NULL;
   CHECK(V0.free_calls == DATA_WIN_MAX && V0.free_rejects == 0);
   CHECK(vidmm_owner_at(&V0, WIN(5)) == 0);
   counters_reset(&V0);
   CHECK(pan_kmod_vm_add_va_window_at(k2.vm, WIN(5), &sz) == 0);
   CHECK(sz == WIN_SIZE && V0.reserve_calls == 1 &&
         vidmm_owner_at(&V0, WIN(5)) == -OWNER_VK2);
   /* A 的首窗留在池里给下一台设备复用：B 不能按地址拿走 */
   counters_reset(&V0);
   CHECK(pan_kmod_vm_add_va_window_at(k2.vm, WIN(0), &sz) ==
         PAN_KMOD_VM_ADD_WINDOW_BUSY);
   CHECK(V0.reserve_calls == 0);
   counters_reset(&V0);
   vkdev_close(&k2);
   CHECK(V0.free_calls == 3 && V0.free_rejects == 0);   /* 两个首窗 + WIN(5) */
   CHECK(vidmm_owner_at(&V0, WIN(0)) == 0 && vidmm_owner_at(&V0, WIN(1)) == 0 &&
         vidmm_owner_at(&V0, WIN(5)) == 0);
   proc_close(&p);

   /* 窗口表满（照 21c 建满 64 窗）：按地址开回 EXHAUSTED，不预留 */
   vidmm_reset(&V0);
   xp_fill(true);
   memset(&p, 0, sizeof(p));
   p.next_handle = 0x1000;
   CHECK(vkdev_open(&p.k1, &V0, OWNER_VK, LUID_DH));
   {
      struct pan_kmod_vm *vms[WIN_MAX - 1];

      for (unsigned i = 0; i < ARRAY_SIZE(vms); i++)
         vms[i] = pan_kmod_vm_create(p.k1.dev, 0, WIN(0), WIN_SIZE);
      CHECK(V0.reserve_calls == WIN_MAX);
      counters_reset(&V0);
      sz = 0x5678;
      CHECK(pan_kmod_vm_add_va_window_at(p.k1.vm, WIN(100), &sz) ==
            PAN_KMOD_VM_ADD_WINDOW_EXHAUSTED);
      CHECK(sz == 0 && V0.reserve_calls == 0 && V0.free_calls == 0);
      CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == 0);
      for (unsigned i = 0; i < ARRAY_SIZE(vms); i++) {
         if (vms[i])
            pan_kmod_vm_destroy(vms[i]);
      }
      proc_close(&p);
      CHECK(vidmm_owner_at(&V0, WIN(0)) == 0);
   }

   /* 21h. 多 VM 争窗：A 的首窗 + B 的首窗 + A 的 16 个数据窗 + 46 个填充 VM 的首窗
    * = 64 窗 */
   vidmm_reset(&V0);
   xp_fill(true);
   memset(&p, 0, sizeof(p));
   p.next_handle = 0x1000;
   CHECK(vkdev_open(&p.k1, &V0, OWNER_VK, LUID_DI));
   CHECK(vkdev_open(&k2, &V0, OWNER_VK2, LUID_DI));
   {
      struct pan_kmod_vm *fill[WIN_MAX - 2 - DATA_WIN_MAX];

      for (unsigned i = 0; i < DATA_WIN_MAX; i++)
         CHECK(pan_kmod_vm_add_va_window(p.k1.vm, &ws, &sz) == 0);
      for (unsigned i = 0; i < ARRAY_SIZE(fill); i++) {
         fill[i] = pan_kmod_vm_create(k2.dev, 0, WIN(0), WIN_SIZE);
         CHECK(fill[i] != NULL);
      }
      /* B 扩窗：表满，回 EXHAUSTED，不向 VidMm 发起预留；B 的首窗映射照旧 */
      counters_reset(&V0);
      ws = 0x1234;
      sz = 0x5678;
      CHECK(pan_kmod_vm_add_va_window(k2.vm, &ws, &sz) ==
            PAN_KMOD_VM_ADD_WINDOW_EXHAUSTED);
      CHECK(ws == 0 && sz == 0 && V0.reserve_calls == 0);
      CHECK(vk_map(&p, &k2, 0xfffff000, 1, NULL) == 0);
      CHECK(vidmm_owner_at(&V0, heap_va(&k2, 0xfffff000)) == OWNER_VK2);

      /* A 销毁：16 个数据窗归还、槽位空出；B 再扩窗成功（复用空槽，表没有
       * 变长：满表时不能追加） */
      counters_reset(&V0);
      vkdev_close(&p.k1);
      p.k1.vm = NULL;
      p.k1.dev = NULL;
      CHECK(V0.free_calls == DATA_WIN_MAX);
      counters_reset(&V0);
      CHECK(pan_kmod_vm_add_va_window(k2.vm, &ws, &sz) == 0);
      CHECK(sz == WIN_SIZE && ws >= WIN_BASE && V0.reserve_calls >= 1 &&
            vidmm_owner_at(&V0, ws) == -OWNER_VK2);
      /* 按地址开也复用空槽 */
      counters_reset(&V0);
      CHECK(pan_kmod_vm_add_va_window_at(k2.vm, WIN(120), &sz) == 0);
      CHECK(sz == WIN_SIZE && V0.reserve_calls == 1);

      for (unsigned i = 0; i < ARRAY_SIZE(fill); i++) {
         if (fill[i])
            pan_kmod_vm_destroy(fill[i]);
      }
   }
   vkdev_close(&k2);
   proc_close(&p);
   for (unsigned i = 0; i < 20; i++)
      CHECK(vidmm_owner_at(&V0, WIN(i)) == 0);
   CHECK(vidmm_owner_at(&V0, WIN(120)) == 0);
   vidmm_reset(&V0);
   xp_fill(true);
}

int
main(void)
{
   struct proc p;
   struct vkdev k2, k3, kb;
   struct pan_kmod_bo *bo;
   uint64_t va;

   /* ---- 0. 假 VidMm 与开发板实验逐条相同 ---- */
   ctx_n = 0;
   replay_board_experiment();

   /* ---- 1. 不预留：开发板的失败按原样重现 ----
    *（没有预留时堆区间原样返回，即 PanVK 报的那一窗 [4 GiB, 8 GiB)；开发板地址
    * 按"距堆顶的偏移"折算进这一窗，序列的相对布局不变） */
   vidmm_reset(&V0);
   xp_fill(false);
   proc_open(&p);
   CHECK(V0.reserve_calls == 0);
   CHECK(p.k1.heap_start == WIN(0) && p.k1.heap_end == WIN_END(0));
   replay_until_fallback(&p, false);
   for (unsigned i = 0; i < ARRAY_SIZE(board_vk_after); i++)
      CHECK(vk_map(&p, &p.k1, board_vk_after[i].va, board_vk_after[i].pages,
                   NULL) == 0);
   CHECK(vk_map(&p, &p.k1, BOARD_FAIL_VA, 16, NULL) == -1);
   CHECK(vidmm_owner_at(&V0, heap_va(&p.k1, BOARD_FAIL_VA)) == OWNER_D3D);   /* 那一页是 D3D 的 #874 */
   CHECK(vidmm_mapped_in(&V0, OWNER_D3D, p.k1.heap_start, p.k1.heap_end));
   /* 没有预留时映射是独立的块，UNMAP 按起点 Free */
   counters_reset(&V0);
   CHECK(vk_unmap(&p, &p.k1, BOARD_VKSWAP_FREE_VA, 16) == 0);
   CHECK(V0.free_calls == 1 && V0.free_rejects == 0 && V0.noaccess_calls == 0);
   CHECK(V0.last_free_base == heap_va(&p.k1, BOARD_VKSWAP_FREE_VA));
   CHECK(vidmm_owner_at(&V0, heap_va(&p.k1, BOARD_VKSWAP_FREE_VA)) == 0);
   proc_close(&p);

   /* ---- 2. 整窗预留：同一序列全部成功，D3D 落在 1 GiB 以下 ---- */
   vidmm_reset(&V0);
   xp_fill(true);
   proc_open(&p);
   CHECK(V0.reserve_calls == 1);
   CHECK(V0.last_reserve_base == WIN(0));        /* 第一窗从 4 GiB 起 */
   CHECK(V0.last_reserve_size == WIN_SIZE);
   CHECK(p.k1.heap_start == WIN_HEAP(0));        /* 4 GiB + 32 MiB */
   CHECK(p.k1.heap_end == WIN_END(0));           /* 8 GiB */
   va = replay_until_fallback(&p, false);
   CHECK(va == LOW_START);                  /* 第一块小分配回到 0x10000 */
   CHECK(!vidmm_mapped_in(&V0, OWNER_D3D, p.k1.heap_start, p.k1.heap_end));
   for (unsigned i = 0; i < ARRAY_SIZE(board_vk_after); i++)
      CHECK(vk_map(&p, &p.k1, board_vk_after[i].va, board_vk_after[i].pages,
                   NULL) == 0);
   CHECK(vk_map(&p, &p.k1, BOARD_FAIL_VA, 16, NULL) == 0);
   CHECK(vidmm_owner_at(&V0, heap_va(&p.k1, BOARD_FAIL_VA)) == OWNER_VK);
   CHECK(vidmm_maps_disjoint(&V0));
   /* 堆用不到的窗下界 32 MiB 仍是预留，不是空闲 */
   CHECK(vidmm_owner_at(&V0, WIN(0)) == -OWNER_VK);

   /* ---- 3. 整窗里的 UNMAP：开发板 vkswap 退出时释放失败的那一块 ---- */
   counters_reset(&V0);
   CHECK(vk_unmap(&p, &p.k1, BOARD_VKSWAP_FREE_VA, 16) == 0);
   CHECK(V0.free_rejects == 0);          /* 改动之前在这里 Free，回 0xC000000D */
   CHECK(V0.free_calls == 0 && V0.reserve_calls == 0);
   CHECK(V0.noaccess_calls == 1);
   CHECK(V0.last_noaccess_base == heap_va(&p.k1, BOARD_VKSWAP_FREE_VA) &&
         V0.last_noaccess_pages == 16);
   /* 这一段仍是预留：VidMm 的自动选址看不到它 */
   CHECK(vidmm_owner_at(&V0, heap_va(&p.k1, BOARD_VKSWAP_FREE_VA)) == -OWNER_VK);
   va = d3d_map(&p, 16);
   CHECK(va != 0 && (va < WIN(0) || va >= WIN_END(0)));
   CHECK(vk_map(&p, &p.k1, BOARD_VKSWAP_FREE_VA, 16, NULL) == 0);
   CHECK(vidmm_maps_disjoint(&V0));

   /* ---- 7a. 同进程第二个逻辑设备：取下一个整窗，两个设备的堆不重叠 ---- */
   CHECK(vkdev_open(&k2, &V0, OWNER_VK2, LUID_A));
   CHECK(V0.reserve_calls == 1);         /* 第二窗的一次预留 */
   CHECK(V0.last_reserve_base == WIN(1));
   CHECK(k2.heap_start == WIN_HEAP(1) && k2.heap_end == WIN_END(1));
   /* 同一个开发板偏移两个设备各映射一次，落在各自的窗口里 */
   CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == 0);
   CHECK(vk_map(&p, &k2, 0xfffff000, 1, NULL) == 0);
   CHECK(vidmm_maps_disjoint(&V0));
   /* 交错解除：设备 1 解除自己的，设备 2 的映射原样 */
   counters_reset(&V0);
   CHECK(vk_unmap(&p, &p.k1, 0xfffff000, 1) == 0);
   CHECK(V0.noaccess_calls == 1 && V0.free_calls == 0);
   CHECK(vidmm_owner_at(&V0, heap_va(&k2, 0xfffff000)) == OWNER_VK2);
   CHECK(vk_map(&p, &p.k1, 0xffffb000, 4, NULL) == 0);
   CHECK(vk_map(&p, &k2, 0xffffb000, 4, NULL) == 0);
   CHECK(vk_unmap(&p, &k2, 0xfffff000, 1) == 0);
   CHECK(vidmm_maps_disjoint(&V0));
   /* 后建的先销毁：窗口放回池里，预留不放，设备 1 正常映射与解除 */
   counters_reset(&V0);
   vkdev_close(&k2);
   CHECK(V0.free_calls == 0);
   CHECK(vidmm_owner_at(&V0, WIN(0)) == -OWNER_VK);
   CHECK(vidmm_owner_at(&V0, WIN(1)) == -OWNER_VK2);  /* 放回的窗仍属预留 */
   CHECK(vk_map(&p, &p.k1, 0xffff7000, 4, NULL) == 0);
   CHECK(vk_unmap(&p, &p.k1, 0xffff7000, 4) == 0);
   CHECK(V0.noaccess_calls == 1 && V0.free_calls == 0);

   /* ---- 7b. 销毁后放回的窗被下一个设备复用：不再向 VidMm 预留 ---- */
   counters_reset(&V0);
   CHECK(vkdev_open(&k3, &V0, OWNER_VK2, LUID_A));
   CHECK(V0.reserve_calls == 0);                 /* 复用放回的第二窗 */
   CHECK(k3.heap_start == WIN_HEAP(1) && k3.heap_end == WIN_END(1));
   CHECK(k3.heap_start >= WIN_END(0));           /* 与设备 1 的堆不重叠 */
   vkdev_close(&k3);
   CHECK(V0.free_calls == 0);                    /* 设备 1 还在用，预留不放 */
   CHECK(vidmm_owner_at(&V0, WIN(1)) == -OWNER_VK2);

   /* ---- 8. 最后一个设备销毁：两个窗都按起点 Free，里面的映射一起放掉 ---- */
   counters_reset(&V0);
   CHECK(vidmm_map_count(&V0, OWNER_VK) > 0);
   vkdev_close(&p.k1);
   p.k1.vm = NULL;
   p.k1.dev = NULL;
   CHECK(V0.free_calls == 2 && V0.free_rejects == 0);
   CHECK(V0.last_free_base == WIN(1) && V0.last_free_size == WIN_SIZE);
   CHECK(vidmm_map_count(&V0, OWNER_VK) == 0);
   CHECK(vidmm_owner_at(&V0, WIN(0)) == 0 && vidmm_owner_at(&V0, WIN(1)) == 0);
   /* 同进程下一个逻辑设备能再预留第一窗 */
   CHECK(vkdev_open(&p.k1, &V0, OWNER_VK, LUID_A));
   CHECK(V0.reserve_calls == 1 && V0.last_reserve_base == WIN(0));
   CHECK(p.k1.heap_start == WIN_HEAP(0) && p.k1.heap_end == WIN_END(0));
   CHECK(vidmm_owner_at(&V0, WIN_HEAP(0)) == -OWNER_VK);
   proc_close(&p);

   /* ---- 4. 开发板 vkinterop 的映射序列与两次释放 ---- */
   vidmm_reset(&V0);
   xp_fill(true);
   proc_open(&p);
   CHECK(p.k1.heap_start == WIN_HEAP(0) && p.k1.heap_end == WIN_END(0));
   for (unsigned i = 0; i < ARRAY_SIZE(board_vkinterop); i++)
      CHECK(vk_map(&p, &p.k1, board_vkinterop[i].va, board_vkinterop[i].pages,
                   NULL) == 0);
   counters_reset(&V0);
   CHECK(vk_unmap(&p, &p.k1, BOARD_VKINTEROP_FREE_VA, 64) == 0);
   CHECK(vk_unmap(&p, &p.k1, BOARD_VKINTEROP_IMPORT_VA, 64) == 0);
   CHECK(V0.free_calls == 0 && V0.free_rejects == 0);
   CHECK(V0.noaccess_calls == 2);
   CHECK(vidmm_owner_at(&V0, heap_va(&p.k1, BOARD_VKINTEROP_FREE_VA)) == -OWNER_VK);
   CHECK(vidmm_owner_at(&V0, heap_va(&p.k1, BOARD_VKINTEROP_IMPORT_VA)) == -OWNER_VK);
   CHECK(vidmm_owner_at(&V0, heap_va(&p.k1, 0xfff50000ull)) == OWNER_VK);   /* 相邻的映射还在 */
   /* 其余映射不逐个解除，VM 销毁时随整窗放掉 */
   CHECK(vidmm_map_count(&V0, OWNER_VK) == ARRAY_SIZE(board_vkinterop) - 2);
   vkdev_close(&p.k1);
   p.k1.vm = NULL;
   p.k1.dev = NULL;
   CHECK(V0.free_calls == 1 && V0.free_rejects == 0);
   CHECK(V0.last_free_base == WIN(0) && V0.last_free_size == WIN_SIZE);
   CHECK(vidmm_map_count(&V0, OWNER_VK) == 0);
   proc_close(&p);

   /* ---- 5. UNMAP 的地址正好是堆起点：预留与别的映射都还在 ---- */
   vidmm_reset(&V0);
   xp_fill(true);
   proc_open(&p);
   CHECK(p.k1.heap_start == WIN_HEAP(0));
   CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == 0);
   CHECK(vk_map_va(&p, &p.k1, p.k1.heap_start, 16, NULL) == 0);
   counters_reset(&V0);
   {
      struct pan_kmod_vm_op op = {
         .type = PAN_KMOD_VM_OP_TYPE_UNMAP,
         .va = { .start = WIN_HEAP(0), .size = 16 * PAGE },
      };

      CHECK(pan_kmod_vm_bind(p.k1.vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1) == 0);
   }
   CHECK(V0.free_calls == 0 && V0.noaccess_calls == 1);
   CHECK(vidmm_owner_at(&V0, WIN_HEAP(0)) == -OWNER_VK);   /* 仍属预留 */
   CHECK(vidmm_owner_at(&V0, WIN(0)) == -OWNER_VK);        /* 窗下界仍属预留 */
   CHECK(vidmm_owner_at(&V0, heap_va(&p.k1, 0xfffff000)) == OWNER_VK);
   proc_close(&p);

   /* ---- 6. 往整窗里映射一段不被接受：放掉整窗、重试成功，本进程此后退回
    *     的 [1 GiB, 4 GiB) ---- */
   vidmm_reset(&V0);
   V0.map_into_resv = false;
   xp_fill(true);
   proc_open_luid(&p, LUID_C);
   CHECK(V0.reserve_calls == 1 && V0.last_reserve_base == WIN(0));
   V0.free_calls = 0;
   CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, &bo) == 0);
   CHECK(V0.free_calls == 1);            /* 放掉整窗 */
   CHECK(V0.last_free_base == WIN(0) && V0.last_free_size == WIN_SIZE);
   CHECK(vidmm_owner_at(&V0, heap_va(&p.k1, 0xfffff000)) == OWNER_VK);
   CHECK(vidmm_owner_at(&V0, WIN(0)) == 0);
   /* 之后照第一次修复前的做法：映射成功，UNMAP 走 Free，销毁时不再放 */
   CHECK(vk_map(&p, &p.k1, 0xffffb000, 4, NULL) == 0);
   counters_reset(&V0);
   CHECK(vk_unmap(&p, &p.k1, 0xffffb000, 4) == 0);
   CHECK(V0.free_calls == 1 && V0.free_rejects == 0);
   CHECK(V0.reserve_calls == 0 && V0.noaccess_calls == 0);
   pan_kmod_bo_put(bo);
   V0.free_calls = 0;
   vkdev_close(&p.k1);
   p.k1.vm = NULL;
   p.k1.dev = NULL;
   CHECK(V0.free_calls == 0);
   /* 退路已生效：本进程之后建的逻辑设备走整段预留与切分，
    * 用户 VA 区间两边都回到 [1 GiB, 4 GiB) */
   CHECK(vkdev_open(&p.k1, &V0, OWNER_VK, LUID_C));
   CHECK(V0.reserve_calls == 1);
   CHECK(V0.last_reserve_base == VK_VA_START &&
         V0.last_reserve_size == VK_VA_END - VK_VA_START);
   CHECK(p.k1.heap_start == VK_VA_START && p.k1.heap_end == 0xE0000000ull);
   {
      const struct pan_kmod_va_range r = pan_kmod_dev_query_user_va_range(p.k1.dev);

      CHECK(r.start == VK_VA_START && r.size == VK_VA_END - VK_VA_START);
   }
   proc_close(&p);

   /* ---- 6b. 整窗里第一次显式映射因内存不足失败：不放整窗、不记退路 ---- */
   test_first_map_no_memory();

   /* ---- 10. 第一次映射失败时还有别的 VM 在用：不放预留 ---- */
   vidmm_reset(&V0);
   V0.map_into_resv = false;
   xp_fill(true);
   proc_open_luid(&p, LUID_D);
   CHECK(vkdev_open(&k2, &V0, OWNER_VK2, LUID_D));
   CHECK(k2.heap_start == WIN_HEAP(1));
   V0.free_calls = 0;
   CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == -1);   /* 失败正常上报 */
   CHECK(vk_map(&p, &k2, 0xfffff000, 1, NULL) == -1);
   CHECK(V0.free_calls == 0);            /* 别的 VM 在用，退路不放 */
   CHECK(vidmm_owner_at(&V0, WIN(0)) == -OWNER_VK);
   CHECK(vidmm_owner_at(&V0, WIN(1)) == -OWNER_VK2);
   /* 后建的销毁后剩一个 VM，再失败才轮到退路：放掉两个窗、重试成功 */
   vkdev_close(&k2);
   CHECK(V0.free_calls == 0);
   CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == 0);
   CHECK(V0.free_calls == 2);
   CHECK(V0.last_free_base == WIN(1));
   CHECK(vidmm_owner_at(&V0, WIN(0)) == 0 && vidmm_owner_at(&V0, WIN(1)) == 0);
   CHECK(vidmm_owner_at(&V0, heap_va(&p.k1, 0xfffff000)) == OWNER_VK);
   counters_reset(&V0);
   CHECK(vk_unmap(&p, &p.k1, 0xfffff000, 1) == 0);
   CHECK(V0.free_calls == 1 && V0.noaccess_calls == 0);
   V0.free_calls = 0;
   vkdev_close(&p.k1);
   p.k1.vm = NULL;
   p.k1.dev = NULL;
   CHECK(V0.free_calls == 0);            /* 预留已经放过，销毁不再放 */
   proc_close(&p);

   /* ---- 7b. 先建的先销毁：不放预留，后建的正常，最后一个销毁时放 ---- */
   vidmm_reset(&V0);
   xp_fill(true);
   proc_open(&p);
   CHECK(vkdev_open(&k2, &V0, OWNER_VK2, LUID_A));
   CHECK(k2.heap_start == WIN_HEAP(1));
   CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == 0);
   CHECK(vk_map(&p, &k2, 0xfffff000, 1, NULL) == 0);
   counters_reset(&V0);
   vkdev_close(&p.k1);
   p.k1.vm = NULL;
   p.k1.dev = NULL;
   CHECK(V0.free_calls == 0);            /* 不是最后一个，不放；窗口放回池里 */
   CHECK(vidmm_owner_at(&V0, heap_va(&k2, 0xfffff000)) == OWNER_VK2);
   CHECK(vk_unmap(&p, &k2, 0xfffff000, 1) == 0);   /* 后建的正常解除 */
   CHECK(V0.noaccess_calls == 1 && V0.free_calls == 0);
   CHECK(vk_map(&p, &k2, 0xffffb000, 4, NULL) == 0);
   counters_reset(&V0);
   vkdev_close(&k2);
   CHECK(V0.free_calls == 2 && V0.free_rejects == 0);   /* 最后一个销毁放两个窗 */
   CHECK(V0.last_free_base == WIN(1) && V0.last_free_size == WIN_SIZE);
   CHECK(vidmm_owner_at(&V0, WIN(0)) == 0 && vidmm_owner_at(&V0, WIN(1)) == 0);
   proc_close(&p);

   /* ---- 窗口分尽：第 65 个建 VM 失败，全销毁后窗口都能再分 ---- */
   vidmm_reset(&V0);
   xp_fill(true);
   memset(&p, 0, sizeof(p));
   p.next_handle = 0x1000;
   CHECK(vkdev_open(&p.k1, &V0, OWNER_VK, LUID_A));
   CHECK(p.k1.heap_start == WIN_HEAP(0) && p.k1.heap_end == WIN_END(0));
   {
      /* 同一设备上再连开 63 个 VM：每个各取下一窗，64 窗用满 */
      struct pan_kmod_vm *vms[WIN_MAX - 1];

      for (unsigned i = 0; i < ARRAY_SIZE(vms); i++) {
         uint64_t hs = WIN(0), sz = WIN_SIZE;

         vms[i] = pan_kmod_vm_create(p.k1.dev, 0, WIN(0), WIN_SIZE);
         CHECK(vms[i] != NULL);
         if (!vms[i])
            continue;
         pan_wddm_kmod_vm_explicit_va_range(vms[i], &hs, &sz);
         CHECK(hs == WIN_HEAP(i + 1) && sz == WIN_SIZE - WIN_BOTTOM);
      }
      CHECK(V0.reserve_calls == WIN_MAX);   /* 每窗各预留一次 */
      CHECK(V0.last_reserve_base == WIN(WIN_MAX - 1));
      CHECK(pan_kmod_vm_create(p.k1.dev, 0, WIN(0), WIN_SIZE) == NULL);  /* 第 65 个失败 */
      counters_reset(&V0);
      for (unsigned i = 0; i < ARRAY_SIZE(vms); i++) {
         if (vms[i])
            pan_kmod_vm_destroy(vms[i]);
      }
      CHECK(V0.free_calls == 0);         /* k1 还在，窗口只放回池里 */
      CHECK(vidmm_owner_at(&V0, WIN(WIN_MAX - 1)) == -OWNER_VK);
      vkdev_close(&p.k1);
      p.k1.vm = NULL;
      p.k1.dev = NULL;
      CHECK(V0.free_calls == WIN_MAX && V0.free_rejects == 0);
      CHECK(V0.last_free_base == WIN(WIN_MAX - 1));
      CHECK(vkdev_open(&k3, &V0, OWNER_VK2, LUID_A));   /* 回收后再分又得第一窗 */
      CHECK(V0.reserve_calls == 1 && V0.last_reserve_base == WIN(0));
      CHECK(k3.heap_start == WIN_HEAP(0) && k3.heap_end == WIN_END(0));
      vkdev_close(&k3);
      proc_close(&p);
   }

   /* ---- 8b. 开发板一致性测试的 9 个逻辑设备，再开到 64 个 ---- */
   test_board_nine_then_full();

   /* ---- 13. 开发板 llama.cpp 的用量在一个整窗里都不失败（本次的由头） ----
    * 开发板 2.5 GiB 的堆（0xA0000000）上 llama-completion（上下文 1024）在开始
    * 生成时退出：已用 0x9AD570C0，线程栈池还要 0x980000（2 MiB 对齐），而堆里
    * 最大空洞只剩 0x400000——总量其实够（0x9B6D70C0 < 0xA0000000），碎在空洞上
。 的两组用量同理：llama-bench
    * 已用 0x579F1AC0、还要 0x9800000 的共用 TLS（旧的 1.5 GiB 装不下总量）；
    * Ollama 已用 0x5B378EC0、还要 0x4C0000，剩余总量够但最大空洞只有 0x1A0000
。
    * 这里把同样的用量映射进一个整窗：已用量按 2 MiB 取整从堆顶往下（PanVK 的堆
    * 从顶部分配），请求块紧贴其下。4288 MiB 的堆给三组用量都留出整段空间 */
   {
      const uint64_t comp_used = 0x9ad570c0ull, comp_tls = 0x980000ull;
      const uint64_t bench_used = 0x579f1ac0ull, bench_tls = 0x9800000ull;
      const uint64_t ol_used = 0x5b378ec0ull, ol_tls = 0x4c0000ull;
      const uint64_t old_grant = 0xa0000000ull; /*  给第一个设备的 2.5 GiB */
      const uint64_t old_hole = 0x400000ull;     /* 开发板 llama-completion 的最大空洞 */
      const uint64_t ol_hole = 0x1a0000ull;     /* 开发板 Ollama 的最大空洞 */
      const uint64_t heap2m = 0x200000ull;      /* 2 MiB：开发板 TLS 的对齐 */
      const uint64_t old_small = 0x60000000ull; /* "取一半"给第一个设备的 1.5 GiB */

      /* 开发板三次失败的原因（本次与 ） */
      CHECK(bench_used + bench_tls > old_small);
      CHECK(old_grant - ol_used >= ol_tls && ol_tls > ol_hole);
      CHECK(comp_used + comp_tls <= old_grant && comp_tls > old_hole);

      /* 三个进程各一组用量，都映射进第一窗 */
      for (unsigned g = 0; g < 3; g++) {
         const uint64_t used_board = g == 0 ? comp_used
                                     : g == 1 ? bench_used
                                              : ol_used;
         const uint64_t need = g == 0 ? comp_tls
                              : g == 1 ? bench_tls
                                       : ol_tls;

         vidmm_reset(&V0);
         xp_fill(true);
         proc_open(&p);
         CHECK(p.k1.heap_start == WIN_HEAP(0) && p.k1.heap_end == WIN_END(0));
         {
            const uint64_t used = (used_board + heap2m - 1) & ~(heap2m - 1);
            const uint64_t used_va = p.k1.heap_end - used;
            const uint64_t need_va = used_va - need;

            CHECK(used + need <= p.k1.heap_end - p.k1.heap_start);
            CHECK(vk_map_va(&p, &p.k1, used_va, used / PAGE, NULL) == 0);
            CHECK(vk_map_va(&p, &p.k1, need_va, need / PAGE, NULL) == 0);
            CHECK(need_va >= p.k1.heap_start);      /* 整个用量都在窗口里 */
            CHECK(vidmm_owner_at(&V0, need_va) == OWNER_VK);
            CHECK(vidmm_owner_at(&V0, p.k1.heap_end - PAGE) == OWNER_VK);
            CHECK(vidmm_owner_at(&V0, WIN(0)) == -OWNER_VK);  /* 窗下界仍预留 */
         }
         proc_close(&p);
      }
   }

   /* ---- 9. 两个适配器：各预留各放 ---- */
   vidmm_reset(&V0);
   vidmm_reset(&V1);
   xp_fill(true);
   proc_open(&p);
   CHECK(vkdev_open(&kb, &V1, OWNER_VK2, LUID_B));
   CHECK(V0.reserve_calls == 1 && V1.reserve_calls == 1);
   CHECK(V1.last_reserve_base == WIN(0));      /* 每个适配器各从第一窗起 */
   CHECK(kb.heap_start == WIN_HEAP(0) && kb.heap_end == WIN_END(0));
   CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == 0);
   CHECK(vk_map_va(&p, &kb, kb.heap_end - 0x1000, 1, NULL) == 0);
   /* 适配器 0 全销毁不影响适配器 1 的预留 */
   counters_reset(&V0);
   counters_reset(&V1);
   proc_close(&p);
   CHECK(V0.free_calls == 1 && V1.free_calls == 0);
   CHECK(vidmm_owner_at(&V1, kb.heap_end - 0x1000) == OWNER_VK2);
   vkdev_close(&kb);
   CHECK(V1.free_calls == 1 && V1.last_free_base == WIN(0));
   CHECK(V1.last_free_size == WIN_SIZE);
   CHECK(vidmm_owner_at(&V1, WIN(0)) == 0);

   /* ---- 11. 请求区间不再作池的键：同一适配器上带不同请求
    *    区间建的 VM 仍用同一个池的下一窗。PanVK 在退路前后请求的区间不同，
    *    池若按区间分就会建出两份互相重叠的世界 ---- */
   vidmm_reset(&V0);
   xp_fill(true);
   memset(&p, 0, sizeof(p));
   p.next_handle = 0x1000;
   CHECK(vkdev_open(&p.k1, &V0, OWNER_VK, LUID_A));
   CHECK(V0.reserve_calls == 1);
   {
      uint64_t hs = VK_VA_START, sz = VK_VA_END - VK_VA_START;
      struct pan_kmod_vm *vm2 = pan_kmod_vm_create(p.k1.dev, 0, hs, sz);

      CHECK(vm2 != NULL);
      CHECK(V0.reserve_calls == 2 && V0.last_reserve_base == WIN(1));
      pan_wddm_kmod_vm_explicit_va_range(vm2, &hs, &sz);
      CHECK(hs == WIN_HEAP(1) && sz == WIN_SIZE - WIN_BOTTOM);
      pan_kmod_vm_destroy(vm2);
      CHECK(V0.free_calls == 0);            /* 不是最后一个，窗口放回池里 */
      CHECK(vidmm_owner_at(&V0, WIN(1)) == -OWNER_VK);
   }
   proc_close(&p);

   /* ---- 14. 4 GiB 以上的整窗预留失败：退回 的
    *      [1 GiB, 4 GiB)，用户 VA 区间两边都回到那一段 ---- */
   vidmm_reset(&V0);
   V0.reserve_high_fails = true;
   xp_fill(true);
   proc_open_luid(&p, LUID_F);
   /* 每一窗都回 0xC0000001（区间不空闲），4 GiB 起的 127 窗逐个试过，再试退路
    * 整段 */
   CHECK(V0.reserve_calls == WIN_SLOTS + 1);
   CHECK(V0.last_reserve_base == VK_VA_START &&
         V0.last_reserve_size == VK_VA_END - VK_VA_START);
   CHECK(p.k1.heap_start == VK_VA_START && p.k1.heap_end == 0xE0000000ull);
   {
      const struct pan_kmod_va_range r = pan_kmod_dev_query_user_va_range(p.k1.dev);

      CHECK(r.start == VK_VA_START && r.size == VK_VA_END - VK_VA_START);
   }
   CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == 0);
   /* 退路里第二个设备仍按整段预留的切法从余量里取一半，不再预留 */
   counters_reset(&V0);
   CHECK(vkdev_open(&k2, &V0, OWNER_VK2, LUID_F));
   CHECK(V0.reserve_calls == 0);
   CHECK(k2.heap_start == 0xE0000000ull && k2.heap_end == 0xF0000000ull);
   vkdev_close(&k2);
   proc_close(&p);

   test_fallback_exhausted();

   /* ---- 12. VidMm 拒绝预留：两种预留都失败时照旧不预留，映射正常，
    *     UNMAP 走 Free ---- */
   vidmm_reset(&V0);
   V0.reserve_nt = NT_INVALID_PARAMETER;
   xp_fill(true);
   proc_open_luid(&p, LUID_E);
   CHECK(V0.reserve_calls == 2);
   CHECK(p.k1.heap_start == WIN(0) && p.k1.heap_end == WIN_END(0));
   CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == 0);
   counters_reset(&V0);
   CHECK(vk_unmap(&p, &p.k1, 0xfffff000, 1) == 0);
   CHECK(V0.free_calls == 1 && V0.free_rejects == 0);
   CHECK(V0.reserve_calls == 0 && V0.noaccess_calls == 0);
   proc_close(&p);

   /* ---- 9b. 回调传输的运行时设备没有 LUID（0）：地址池与退路记录改用运行时
    *    适配器句柄作键。同一个句柄上的两个设备共用一份池；换了句柄各取第一窗
    *    （若仍按 LUID 0 分池，第二个设备会取到 WIN(1)） ---- */
   vidmm_reset(&V0);
   vidmm_reset(&V1);
   xp_fill(true);
   xp.va_share_key = fake_va_share_key;
   memset(&p, 0, sizeof(p));
   p.next_handle = 0x1000;
   CHECK(vkdev_open_key(&p.k1, &V0, OWNER_VK, 0, 0x0000000a00000001ull));
   CHECK(V0.reserve_calls == 1 && V0.last_reserve_base == WIN(0));
   CHECK(vkdev_open_key(&k2, &V0, OWNER_VK2, 0, 0x0000000a00000001ull));
   CHECK(V0.reserve_calls == 2 && V0.last_reserve_base == WIN(1));
   CHECK(vkdev_open_key(&kb, &V1, OWNER_VK2, 0, 0x0000000a00000002ull));
   CHECK(V1.reserve_calls == 1 && V1.last_reserve_base == WIN(0));
   vkdev_close(&kb);
   CHECK(V1.free_calls == 1 && V1.last_free_base == WIN(0));
   vkdev_close(&k2);
   vkdev_close(&p.k1);
   CHECK(V0.free_calls == 2 && V0.last_free_base == WIN(1));

   /* LUID 非 0 时仍以 LUID 为键，运行时适配器句柄不参与（KMT 传输的形状）：
    * 两个不同 LUID 配同一个句柄值，仍是两份池、各取第一窗 ---- */
   vidmm_reset(&V0);
   vidmm_reset(&V1);
   xp_fill(true);
   xp.va_share_key = fake_va_share_key;
   CHECK(vkdev_open_key(&p.k1, &V0, OWNER_VK, LUID_G, 0x0000000a00000003ull));
   CHECK(vkdev_open_key(&kb, &V1, OWNER_VK2, LUID_H, 0x0000000a00000003ull));
   CHECK(V0.reserve_calls == 1 && V0.last_reserve_base == WIN(0));
   CHECK(V1.reserve_calls == 1 && V1.last_reserve_base == WIN(0));
   vkdev_close(&kb);
   vkdev_close(&p.k1);
   xp.va_share_key = NULL;
   CHECK(V0.free_calls == 1 && V1.free_calls == 1);

   /* ---- 9c. 运行时没有给预留回调（PAN_WDDM_NT_ENTRY_ABSENT）：不预留、不进退路、
    *    建 VM 照样成功。映射与解除按没有预留的那条路走；同一个键在回调恢复后
    *    再建设备，仍从第一窗起预留（池没有留下，退路也没被记） ---- */
   vidmm_reset(&V0);
   V0.reserve_absent = true;
   xp_fill(true);
   proc_open_luid(&p, LUID_G);
   CHECK(V0.reserve_calls == 0);
   CHECK(p.k1.heap_start == WIN(0) && p.k1.heap_end == WIN_END(0));
   {
      const struct pan_kmod_va_range r =
         pan_kmod_dev_query_user_va_range(p.k1.dev);

      /* 没进退路：报的仍是整窗，不是 [1 GiB, 4 GiB) */
      CHECK(r.start == WIN_BASE && r.size == WIN_SIZE);
   }
   CHECK(vk_map(&p, &p.k1, 0xfffff000, 1, NULL) == 0);
   counters_reset(&V0);
   CHECK(vk_unmap(&p, &p.k1, 0xfffff000, 1) == 0);
   CHECK(V0.free_calls == 1 && V0.free_rejects == 0 && V0.noaccess_calls == 0);
   proc_close(&p);
   CHECK(V0.free_calls == 1);

   V0.reserve_absent = false;
   proc_open_luid(&p, LUID_G);
   CHECK(V0.reserve_calls == 1 && V0.last_reserve_base == WIN(0));
   proc_close(&p);

   /* ---- 18. 只有 GPU 地址的分配（平铺资源的身份分配） ----
    *
    * 真实输入：开发板实测 GPU 号 0xa8670005、纹理特性寄存器 0xc1ffff9e
    * （rk3588gpu-win/docs/d3d11/feature-level/formats/README.md）。512×512 的 R8G8B8A8 是
    * 32 位每像素，TileLayout.h 的块形状表给 128×128 一块（该头是 C++，本测试
    * 是 C，按表抄录），4×4 = 16 块，每块 64 KiB，共 1 MiB。这一段只核预留、
    * 分配与释放；块的映射由页表更新那一单核。 */
   {
      const uint64_t board_tile_bytes = 64u * 1024u;
      const uint64_t board_tiles = 4u * 4u;
      const uint64_t board_size = board_tiles * board_tile_bytes;
      struct pan_kmod_dev *dev;
      struct pan_kmod_bo *bo1, *bo2;
      uint64_t va1 = 0, va2 = 0;

      CHECK(board_tiles == 16 && board_size == 0x100000);
      CHECK((0xa8670005u & 0xffffffffu) == 0xa8670005u);
      CHECK((0xc1ffff9eu & (1u << 16)) != 0);   /* BC7 位在场 */

      /* 成功：段由 VidMm 选址，分配建立一次，映射失败（不建 CPU 映射） */
      vidmm_reset(&V0);
      xp_fill(true);
      fake_alloc_creates = fake_alloc_destroys = 0;
      dev = pan_wddm_kmod_dev_create_with_xport(&xp, ctx_take(&V0, OWNER_D3D),
                                                0, 0, LUID_G, 0,
                                                &test_allocator);
      CHECK(dev != NULL);
      if (dev) {
         counters_reset(&V0);
         bo1 = pan_wddm_kmod_bo_alloc_gpu_va(dev, board_size, &va1);
         CHECK(bo1 != NULL);
         CHECK(va1 != 0 && (va1 & (RESV_ALIGN - 1)) == 0);
         CHECK(V0.reserve_calls == 1 && V0.last_reserve_base == 0 &&
               V0.last_reserve_size == board_size);
         CHECK(fake_alloc_creates == 1);
         CHECK(bo1 && (bo1->flags & PAN_KMOD_BO_FLAG_GPU_VA_ONLY));
         CHECK(pan_kmod_bo_mmap(bo1, 0, board_size, PROT_READ | PROT_WRITE,
                                MAP_SHARED, NULL) == MAP_FAILED);

         /* 第二块拿到另一段，两段不重叠（预留的段不跨资源） */
         bo2 = pan_wddm_kmod_bo_alloc_gpu_va(dev, board_size * 2, &va2);
         CHECK(bo2 != NULL);
         CHECK(va2 != 0 && va2 != va1);
         CHECK(va2 >= va1 + board_size || va1 >= va2 + board_size * 2);
         CHECK(vidmm_owner_at(&V0, va1) == -OWNER_D3D);
         CHECK(vidmm_owner_at(&V0, va2) == -OWNER_D3D);

         /* 销毁第一块：先销毁分配（Deallocate2 等排队命令），再按预留起点
          * 整段 Free；第二块的段不受影响 */
         counters_reset(&V0);
         pan_kmod_bo_put(bo1);
         CHECK(fake_alloc_destroys == 1);
         CHECK(V0.free_calls == 1);
         CHECK(V0.last_free_base == va1 && V0.last_free_size == board_size);
         CHECK(vidmm_owner_at(&V0, va1) == 0);
         CHECK(vidmm_owner_at(&V0, va2) == -OWNER_D3D);

         counters_reset(&V0);
         pan_kmod_bo_put(bo2);
         CHECK(fake_alloc_destroys == 2);
         CHECK(V0.free_calls == 1);
         CHECK(V0.last_free_base == va2 && V0.last_free_size == board_size * 2);
         CHECK(vidmm_owner_at(&V0, va2) == 0);

         pan_kmod_dev_destroy(dev);
      }

      /* 预留失败：不建分配，段的起点不返回 */
      vidmm_reset(&V0);
      V0.reserve_nt = NT_UNSUCCESSFUL;
      xp_fill(true);
      fake_alloc_creates = fake_alloc_destroys = 0;
      dev = pan_wddm_kmod_dev_create_with_xport(&xp, ctx_take(&V0, OWNER_D3D),
                                                0, 0, LUID_H, 0,
                                                &test_allocator);
      CHECK(dev != NULL);
      if (dev) {
         bo1 = pan_wddm_kmod_bo_alloc_gpu_va(dev, board_size, &va1);
         CHECK(bo1 == NULL);
         CHECK(va1 == 0);
         CHECK(V0.reserve_calls == 1);
         CHECK(fake_alloc_creates == 0 && fake_alloc_destroys == 0);
         CHECK(V0.free_calls == 0);
         pan_kmod_dev_destroy(dev);
      }

      /* 回调为空：不调预留、不建分配 */
      vidmm_reset(&V0);
      xp_fill(false);
      fake_alloc_creates = fake_alloc_destroys = 0;
      dev = pan_wddm_kmod_dev_create_with_xport(&xp, ctx_take(&V0, OWNER_D3D),
                                                0, 0, LUID_I, 0,
                                                &test_allocator);
      CHECK(dev != NULL);
      if (dev) {
         bo1 = pan_wddm_kmod_bo_alloc_gpu_va(dev, board_size, &va1);
         CHECK(bo1 == NULL);
         CHECK(va1 == 0);
         CHECK(V0.reserve_calls == 0 && V0.free_calls == 0);
         CHECK(fake_alloc_creates == 0);
         pan_kmod_dev_destroy(dev);
      }

      /* 传输有预留入口、运行时的回调为 NULL（回调传输回
       * PAN_WDDM_NT_ENTRY_ABSENT）：建 VM 时这个码表示不预留，身份分配则拿不到
       * 段，按失败拒绝，不建分配 */
      vidmm_reset(&V0);
      V0.reserve_absent = true;
      xp_fill(true);
      fake_alloc_creates = fake_alloc_destroys = 0;
      dev = pan_wddm_kmod_dev_create_with_xport(&xp, ctx_take(&V0, OWNER_D3D),
                                                0, 0, LUID_I, 0,
                                                &test_allocator);
      CHECK(dev != NULL);
      if (dev) {
         bo1 = pan_wddm_kmod_bo_alloc_gpu_va(dev, board_size, &va1);
         CHECK(bo1 == NULL);
         CHECK(va1 == 0);
         CHECK(V0.reserve_calls == 0 && V0.free_calls == 0);
         CHECK(fake_alloc_creates == 0);
         pan_kmod_dev_destroy(dev);
      }
      V0.reserve_absent = false;
   }

   /* ---- 最后一个逻辑设备销毁与另一个线程建逻辑设备并发 ---- */
   test_last_destroy_races_create();

   /* ---- 19. 设备移除之后的收尾 ---- */
   test_device_removed_release();

   /* ---- 20. 同进程里别的驱动或别的池已占了低处的窗 ---- */
   test_window_busy_elsewhere();

   /* ---- 21. 同一 VM 按需增配独立数据窗 ---- */
   test_data_windows();
   test_data_window_at();

   printf("pan_wddm_kmod_va_resv_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
