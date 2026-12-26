/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * C++ 调用方与 kmod 的 C 定义（pan_wddm_kmod_video_core.h 与 .c）共用一份声明的单测
 * （meson test，仅 x64 host）。测试名沿用 mirror：以前 D3D11/D3D9 前端按 VideoKmod.h 的
 * 等大小镜像原型调 kmod 的 C 函数，现在前端直接包含 kmod 的头，这条单测守的就是
 * "C++ 一侧与 C 一侧看的是同一份原型，链接按 C 名解析"。
 *
 * 事故读数（留作背景）：C 链接按符号名解析，编译与运行都没有参数类型核对。
 * pan_wddm_kmod_video_core_submit 在 kmod 侧加 table_bytes（写表字节数：解码单元 3088、
 * 编码单元 16408）时，当年的镜像没跟上，kmod 的长度一参取到调用方第 6 参（栅栏指针）的
 * 低 32 位——写表核对按它拒绝，每次提交的值都不同（开发板实测四次 949098176、
 * 3054738768、2895255792、588485328，期望 3088），D3D11/D3D9 解码的每次提交都被拒；
 * 失败路径再把 log_bit 的值当限频表指针解引用，进程 0xC0000005。共用一份声明之后，
 * 参数表不一致是编译错误。
 *
 * 本文件（C++）包含真头 pan_wddm_kmod_video_core.h（经它包含 pan_wddm_kmod_video.h 与
 * pan_wddm_fence.h），按真原型发调用，并定义假的单步入口；pan_wddm_kmod_video_core.c
 * （C）调这些单步入口。假入口不写 extern "C"：链接属性来自头里的守卫，测试就靠这一点
 * 锁住守卫——pan_wddm_kmod_video.h 或 pan_wddm_fence.h 缺守卫时假入口按 C++ 修饰名
 * 定义，pan_wddm_kmod_video_core.c 对它们的引用 LNK2019；pan_wddm_kmod_video_core.h
 * 缺守卫时本文件对 pan_wddm_kmod_video_core_* 的调用按修饰名找不到 C 定义，同样
 * LNK2019。假的单步提交把 kmod 收到的长度记下来，直接调真头里的静态内联写表核对
 * pan_wddm_kmod_video_sub_priv_check：长度是写表的实际长度、核对通过。失败路径的解引用
 * 由调用点的 __except 接住（记异常码再判），断言正常计 FAIL，不杀进程。
 *
 * 真实输入（开发板实测）：表头 magic 0x574B4752、version 1、单元 1（VDPU381，D3D11
 * 解码 H.264/HEVC/VP9 的单元，拒绝行打印的三个值）；长度按契约头 = sizeof(
 * RKG_VID_SUB_PRIV) = 3088；上下文句柄 0x40000300（kmtsmoke 打印的形态）；命令缓冲
 * 64 KiB。栅栏当前值 3，已提交最高值 0（同一上下文下一帧提交之前）。
 *
 * 只输出文本，不建窗口，不访问开发板。末行 RESULT PASS，退出码非 0 表示失败。
 * 文档：VID-D11V-SUB
 */

#include <windows.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* kmod 视频一层的真头：本文件的调用与假的单步入口都按它的原型写（见文件头）。 */
#include "pan_wddm_kmod_video_core.h"

/* ---- 核对的小工具 ---- */

static unsigned fails;

static void
check_int(const char *name, long long got, long long want)
{
   const bool pass = got == want;

   printf("%s  %-52s got=%lld (want %lld)\n", pass ? "PASS" : "FAIL", name, got,
          want);
   if (!pass)
      fails++;
}

static void
check_bool(const char *name, bool got, bool want)
{
   const bool pass = got == want;

   printf("%s  %-52s got=%u (want %u)\n", pass ? "PASS" : "FAIL", name,
          (unsigned)got, (unsigned)want);
   if (!pass)
      fails++;
}

/* ---- 假的单步入口：只回成功；kmod 的提交收到的参数记进记录 ----
 * 签名照 pan_wddm_kmod_video.h 与 pan_wddm_fence.h 的原型（头里的声明在前，这里的定义
 * 跟着它的链接与类型；不写 extern "C"，见文件头）。 */

static struct {
   unsigned ncalls;            /* 提交被调的次数 */
   uint32_t got_table_bytes;   /* kmod 收到的写表字节数（参数表错位时是乱值） */
   int      check_ok;          /* 收到的表与字节数过写表核对 */
   uint64_t got_submit_base;   /* kmod 收到的"已提交最高值" */
} got;

static volatile uint64_t fence_page;   /* 栅栏页：当前值 3（用例给） */

static void
got_reset(void)
{
   memset(&got, 0, sizeof got);
}

int
pan_wddm_kmod_video_create_context_node(struct pan_kmod_dev *dev,
                                        uint32_t node_ordinal, uint32_t unit,
                                        uint64_t *out_hcontext)
{
   (void)dev;
   (void)node_ordinal;
   (void)unit;
   if (out_hcontext)
      *out_hcontext = 0x40000300ull;
   return 0;
}

void
pan_wddm_kmod_video_destroy_context(struct pan_kmod_dev *dev, uint64_t hcontext)
{
   (void)dev;
   (void)hcontext;
}

int
pan_wddm_kmod_video_cmdbuf_create(struct pan_kmod_dev *dev,
                                  struct pan_wddm_kmod_video_cmdbuf *out)
{
   (void)dev;
   memset(out, 0, sizeof *out);
   out->paging_queue = 1;
   out->sync_object = 2;
   out->allocation = 3;
   out->size = 64u * 1024u;
   out->gpu_va = 0x800000000000ull;
   return 0;
}

void
pan_wddm_kmod_video_cmdbuf_destroy(struct pan_kmod_dev *dev,
                                   struct pan_wddm_kmod_video_cmdbuf *cmdbuf)
{
   (void)dev;
   (void)cmdbuf;
}

int
pan_wddm_kmod_video_fence_create(struct pan_kmod_dev *dev, struct pan_wddm_fence *out)
{
   (void)dev;
   memset(out, 0, sizeof *out);
   out->handle = 0x30u;
   out->cpu_va = &fence_page;
   return 0;
}

void
pan_wddm_kmod_video_fence_destroy(struct pan_kmod_dev *dev,
                                  const struct pan_wddm_fence *fence)
{
   (void)dev;
   (void)fence;
}

int
pan_wddm_kmod_video_map(struct pan_kmod_dev *dev, uint32_t allocation_handle,
                        uint64_t size_in_bytes, uint32_t paging_queue,
                        uint32_t sync_object, struct pan_wddm_kmod_video_map_result *out)
{
   (void)dev;
   (void)allocation_handle;
   (void)size_in_bytes;
   (void)paging_queue;
   (void)sync_object;
   out->gpu_va = 0x10200000ull;   /* 开发板实测的首个解码块地址 */
   return 0;
}

int
pan_wddm_kmod_video_submit(struct pan_kmod_dev *dev, uint64_t hcontext,
                           uint64_t cmd_buf_va, uint32_t cmd_buf_len,
                           const void *sub_priv, uint32_t sub_priv_size,
                           const struct pan_wddm_fence *fence,
                           uint64_t current_fence_value,
                           uint64_t *out_fence_value, int32_t *out_nt)
{
   (void)dev;
   (void)hcontext;
   (void)cmd_buf_va;
   (void)cmd_buf_len;
   (void)fence;
   got.ncalls++;
   got.got_table_bytes = sub_priv_size;
   got.got_submit_base = current_fence_value;
   /* 与真的 pan_wddm_kmod_video_submit 同一口径：写表核对不过不进内核，回 -1。 */
   got.check_ok = pan_wddm_kmod_video_sub_priv_check(
      (const RKG_VID_SUB_PRIV *)sub_priv, sub_priv_size, NULL, NULL);
   if (out_nt)
      *out_nt = 0;
   if (!got.check_ok)
      return -1;
   if (out_fence_value)
      *out_fence_value = current_fence_value + 1u;
   return 0;
}

int
pan_wddm_kmod_video_wait_fence(struct pan_kmod_dev *dev,
                               const struct pan_wddm_fence *fence, uint64_t point,
                               uint64_t abs_timeout_ns)
{
   (void)dev;
   (void)fence;
   (void)point;
   (void)abs_timeout_ns;
   return 0;
}

uint64_t
pan_wddm_fence_read(const struct pan_wddm_fence *fence)
{
   if (fence == NULL || fence->cpu_va == NULL)
      return 0;
   return *fence->cpu_va;
}

int
pan_wddm_fence_wait_from_gpu(struct pan_kmod_dev *dev, uint64_t hcontext,
                             uint32_t count, const struct pan_wddm_fence *fences,
                             const uint64_t *values)
{
   (void)dev;
   (void)hcontext;
   (void)count;
   (void)fences;
   (void)values;
   return 0;
}

int
pan_wddm_fence_signal_from_gpu(struct pan_kmod_dev *dev, uint64_t hcontext,
                               const struct pan_wddm_fence *fence, uint64_t value)
{
   (void)dev;
   (void)hcontext;
   if (fence != NULL && fence->cpu_va != NULL)
      *(uint64_t *)fence->cpu_va = value;
   return 0;
}

/* ---- 按真原型发调用（__except 接住失败路径的解引用） ---- */

static unsigned guard_av;   /* 调用进行中的异常码；0 表示没有异常 */

/* __try 的函数里不放需要展开的 C++ 对象：参数全按值与指针传。函数的参数表照
 * pan_wddm_kmod_video_core.h 的原型写，与前端 VideoCore.cpp 同一形态。 */
static int
guarded_submit(struct pan_kmod_dev *dev, uint64_t hcontext, uint64_t cmd_buf_va,
               uint32_t cmd_buf_len, const RKG_VID_SUB_PRIV *table,
               uint32_t table_bytes, const struct pan_wddm_fence *fence,
               uint64_t *last_submitted, uint32_t *log_mask, uint32_t log_bit,
               uint32_t frame, uint32_t slot, const char *tag,
               uint64_t *out_fence, const struct pan_wddm_kmod_video_core_log *log)
{
   __try {
      return (int)pan_wddm_kmod_video_core_submit(
         dev, hcontext, cmd_buf_va, cmd_buf_len, table, table_bytes, fence,
         last_submitted, log_mask, log_bit, frame, slot, tag, out_fence, log);
   } __except (guard_av = (unsigned)GetExceptionCode(),
               EXCEPTION_EXECUTE_HANDLER) {
      /* 调用进行中的异常（当年失败路径把 log_bit 的值当指针解引用）：按失败回。 */
      return -3;
   }
}

/* ---- 用例：按 D3D11 解码一帧的形态提交一张 3088 字节的写表 ---- */

static void
case_submit(void)
{
   RKG_VID_SUB_PRIV table;
   struct pan_wddm_fence fence;
   /* last_submitted 的后一个 8 字节当年被 kmod 侧当栅栏读（参数错位把
    * last_submitted 放到栅栏一参上，读栅栏会拿到它偏移 8 的 cpu_va）：放一个可读
    * 的指针，参数表再错位时失败路径也不在这一步出异常，走得到断言。 */
   struct {
      uint64_t           last_submitted;
      volatile uint64_t *page_lookahead;
   } home = { 0, &fence_page };
   uint32_t mask = 0;
   uint64_t out_fence = 0;
   const struct pan_wddm_kmod_video_core_log log = { NULL, NULL, NULL, NULL, NULL };
   int outcome;

   /* 表头按开发板实测的拒绝行原值填：magic 0x574B4752、version 1、单元 1。其余
    * 清 0（写表核对只读前 16 字节的头）。 */
   memset(&table, 0, sizeof table);
   table.Magic = (uint32_t)RKG_VID_SUB_PRIV_MAGIC;
   table.Version = (uint16_t)RKG_VID_SUB_PRIV_VERSION;
   table.Unit = (uint16_t)RKG_VID_SUB_UNIT_VDPU381;
   table.Count = 9u;

   memset(&fence, 0, sizeof fence);
   fence.handle = 0x30u;
   fence.cpu_va = &fence_page;
   fence_page = 3;

   got_reset();
   guard_av = 0;
   outcome = guarded_submit(NULL, 0x40000300ull, 0x800000000000ull,
                            64u * 1024u, &table, (uint32_t)sizeof(table),
                            &fence, &home.last_submitted, &mask, 0x1u, 4u, 1u,
                            "", &out_fence, &log);

   check_int("mirror: outcome OK", outcome, (int)PAN_WDDM_VIDEO_CORE_OK);
   check_bool("mirror: no exception in the call", guard_av == 0, true);
   check_int("mirror: submit called once", (long long)got.ncalls, 1);
   /* 长度断言：kmod 收到的字节数等于写表的私有数据实际长度（3088）。当年这里是
    * 调用帧错位取到的栅栏指针低 32 位。 */
   check_int("mirror: table bytes reach kmod", (long long)got.got_table_bytes,
             (long long)sizeof(RKG_VID_SUB_PRIV));
   check_bool("mirror: write table accepted by the check", got.check_ok != 0,
              true);
   check_int("mirror: kmod gets the highest submitted value",
             (long long)got.got_submit_base, 3);
   check_int("mirror: out fence is this frame's value", (long long)out_fence, 4);
   check_int("mirror: last submitted written back",
             (long long)home.last_submitted, 4);
}

int
main(void)
{
   case_submit();

   printf("pan_wddm_kmod_video_core_mirror_test: %u check(s) failed\n", fails);
   printf("RESULT %s\n", fails ? "FAIL" : "PASS");
   return fails ? 1 : 0;
}
