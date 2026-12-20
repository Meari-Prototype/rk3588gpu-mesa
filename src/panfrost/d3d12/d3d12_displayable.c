/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 可显示资源的建法（模块文档 rk3588gpu-win/docs/d3d12/present/displayable/）。
 *
 * 本文件把可显示计划接到建堆与建图像两步上：判定与计划是纯函数，在
 * d3d12_present_rules.h；这里读开关档位、经后端查询图像大小、调
 * d3d12_heap_create_displayable 建带资源级私有数据的分配、调
 * d3d12_texture_create_at 按可显示掩码建图像、核对建成后的布局与行距，并写
 * `displayable resource:` 行。这一行末尾写出计划能不能作直接翻转的候选（纯函数
 * d3d12_displayable_direct_flip_class，结论与不合格的第一项）。次序与原因见
 * d3d12_displayable.h 的文件头。资源级私有数据是 56 字节表面描述加共享描述块
 * （d3d12_shared.h）：头部与加入共享之前逐字节相同，描述块接在其后，供另一进程
 * 的 D3D12 用户态驱动与 D3D 用户态驱动打开这块交换链缓冲。
 * 分配信息入口的可显示分支也在这里（d3d12_displayable_check_allocation_info）：
 * 优化标志带 PRIMARY 时按同一份计划与同一次查询回答分配大小与对齐，回答与建成
 * 资源时相同。
 *
 * 三处规则同时成立是这一段的目的：内核的 RkgSurfValidate（计划的表面描述与
 * 分配大小）、dwm 打开时的 D3D 用户态驱动（BindFlags、MiscFlags 与行距）、显示
 * 控制器（AFBC 16×16 或线性布局）。计划的自核用内核核对分配的同一份
 * RkgSurfValidate，建成后的核对用子资源布局查询，两处合起来使"写的"与"PanVK
 * 建的"不会悄悄分叉。
 *
 * 文档：D12-PRES-DISP
 */

#include "d3d12_displayable.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_device.h"
#include "d3d12_heap.h"
#include "d3d12_heap_rules.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"
#include "d3d12_shared.h"
#include "d3d12_texture.h"
#include "d3d12_texture_rules.h"

/* 单测用的档位覆盖：set 为真时按 value 解析（NULL 按未设、空串按不认识的取值），
 * 否则读环境变量。驱动代码不设它。 */
static int test_mode_set;
static const char *test_mode_value;

void
d3d12_displayable_set_test_mode(const char *value)
{
   test_mode_set = 1;
   test_mode_value = value;
}

enum d3d12_displayable_mode
d3d12_displayable_current_mode(void)
{
   char text[32];
   const char *value = NULL;
   struct d3d12_displayable_mode_choice choice;

   if (test_mode_set) {
      value = test_mode_value;
   } else {
      DWORD n = GetEnvironmentVariableA("RK_D3D12_DISPLAYABLE", text,
                                        (DWORD)sizeof(text));

      if (n > 0 && n < sizeof(text))
         value = text;
   }
   choice = d3d12_displayable_mode_for(value);
   if (!choice.known) {
      /* 拼错与缺省在开发板上只看得到结果，分不清是哪一个：写出取值原文。 */
      D3D12_LOG_ONCE("displayable mode value",
                     "displayable switch: RK_D3D12_DISPLAYABLE=\"%s\": unknown "
                     "value, use primary (accepted: primary, seg2, plain, "
                     "linear)",
                     value != NULL ? value : "");
   }
   /* 第一次用到档位时写一行来源：档位只改建法，不改判定与格式表。 */
   D3D12_LOG_ONCE("displayable mode",
                  "displayable switch: RK_D3D12_DISPLAYABLE is %s, the mode "
                  "%s is used for the build of swap chain buffers and changes "
                  "how they are built only",
                  value != NULL ? value : "unset (primary)",
                  d3d12_displayable_mode_name(choice.mode));
   return choice.mode;
}

/* 单测用的内核回答覆盖：set 为真时按 packed 算，否则读适配器的进程内状态。驱动
 * 代码不设它。 */
static int test_afbc_set;
static unsigned long long test_afbc_packed;

void
d3d12_displayable_set_test_afbc_qai(bool set, unsigned long long packed)
{
   test_afbc_set = set ? 1 : 0;
   test_afbc_packed = packed;
}

struct d3d12_displayable_afbc_input
d3d12_displayable_current_afbc(void)
{
   /* 上一次写出的答案。几个线程同时建资源时这几个静态量的读写没有锁，最坏多写
    * 或漏写一行，不影响计划本身（计划只用本次算出的答案）。 */
   static int logged;
   static int last_allowed;
   static unsigned last_flags;
   static const char *last_why;
   const unsigned long long packed =
      test_afbc_set ? test_afbc_packed : d3d12_adapter_afbc_qai();
   struct d3d12_displayable_afbc_input in =
      d3d12_displayable_afbc_from_qai(packed);

   if (logged && in.allowed == last_allowed && in.hw_flags == last_flags &&
       in.why == last_why)
      return in;
   logged = 1;
   last_allowed = in.allowed;
   last_flags = in.hw_flags;
   last_why = in.why;
   if (in.allowed) {
      d3d12_log("displayable afbc: allowed (kernel %s, hw flags 0x%x): "
                "eligible swap chain buffers are created as AFBC",
                in.kernel_read ? "answered" : "not read", in.hw_flags);
   } else {
      /* 降级（AFBC 改线性）写出对象、字段与取值：打包值、hw.flags 与原因。 */
      d3d12_log("displayable afbc: not allowed (packed kernel answer "
                "0x%011llx, hw flags 0x%x: %s): swap chain buffers are created "
                "linear, R10G10B10A2_UNORM buffers are not scannable",
                packed, in.hw_flags, in.why != NULL ? in.why : "(unknown)");
   }
   return in;
}

void
d3d12_displayable_image_params(const struct d3d12_displayable_plan *plan,
                               const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                               struct d3d12_image_params *out)
{
   unsigned mask =
      plan->layout == D3D12_DISPLAYABLE_LAYOUT_AFBC
         ? D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC
         : D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR;

   d3d12_layout_rules_image_params(desc, mask, out);
   /* 线性路线按计划的行距建显式修饰符；AFBC 路线的行距由修饰符与格式决定，
    * 这个字段不被读。 */
   if (mask == D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR)
      out->row_pitch = plan->pitch;
}

HRESULT
d3d12_displayable_create_committed(
   struct d3d12_device *dev, D3D12DDI_HDEVICE hDevice, struct d3d12_heap *heap,
   const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   struct d3d12_resource *resource)
{
   const D3D12DDIARG_CREATEHEAP_0001 *heap_desc = d3d12_heap_desc(heap);
   enum d3d12_displayable_mode mode;
   struct d3d12_displayable_afbc_input afbc_input;
   struct d3d12_displayable_plan plan;
   struct d3d12_heap_alloc_extras extras;
   struct d3d12_shared_plan shared;
   struct d3d12_image_params params;
   struct d3d12_texture_info info;
   D3D12DDI_HHEAP hHeap;
   unsigned expected_layout;
   HRESULT hr;

   if (dev == NULL || heap == NULL || desc == NULL || resource == NULL) {
      D3D12_LOG_ONCE("null argument",
                     "pfnCreateHeapAndResource: displayable resource invalid "
                     "argument: device=%p, heap=%p, resource desc=%p, "
                     "resource=%p, return E_INVALIDARG (0x80070057)",
                     (void *)dev, (void *)heap, (const void *)desc,
                     (void *)resource);
      return E_INVALIDARG;
   }

   mode = d3d12_displayable_current_mode();
   afbc_input = d3d12_displayable_current_afbc();
   plan = d3d12_displayable_plan_with_afbc(heap_desc, desc, mode, &afbc_input);
   if (!plan.displayable) {
      /* 原因按纯函数的表逐条写出：对象是这一次调用的两份描述，字段与取值是
       * 第一个不合格的那一项。同一原因只写第一次。 */
      D3D12_LOG_ONCE(plan.error.reason,
                     "pfnCreateHeapAndResource: displayable resource rejected: "
                     "%s=%llu (%s); heap=%p, ResourceType=%u, %llux%llu, format "
                     "%u, MipLevels=%u, DepthOrArraySize=%u, "
                     "SampleDesc.Count=%u, Layout=%u, resource flags=0x%08x, "
                     "mode=%s, return 0x%08x",
                     plan.error.field != NULL ? plan.error.field : "resource",
                     plan.error.value,
                     plan.error.reason != NULL ? plan.error.reason
                                               : "not a displayable resource",
                     (void *)heap, (unsigned)desc->ResourceType,
                     (unsigned long long)desc->Width,
                     (unsigned long long)desc->Height, (unsigned)desc->Format,
                     (unsigned)desc->MipLevels, (unsigned)desc->DepthOrArraySize,
                     (unsigned)desc->SampleDesc.Count, (unsigned)desc->Layout,
                     (unsigned)desc->Flags,
                     d3d12_displayable_mode_name(mode),
                     (unsigned)plan.error.hr);
      return plan.error.hr;
   }

   /* 纹理模块的同一组描述校验在建内核分配之前运行：不合格的描述不建分配，原因
    * 由纹理模块写出。d3d12_texture_create_at 之后仍然再核一次，结果相同。 */
   hr = d3d12_texture_desc_check(dev, desc);
   if (FAILED(hr))
      return hr;

   if (dev->backend == NULL || dev->backend->image_query == NULL ||
       dev->backend->image_create == NULL ||
       dev->backend->image_subresource == NULL ||
       dev->backend->image_destroy == NULL) {
      D3D12_LOG_ONCE("no image backend",
                     "pfnCreateHeapAndResource: displayable resource this "
                     "build has no image query, create, subresource or destroy "
                     "backend, heap=%p, format %u, %llux%llu is not created, "
                     "return E_FAIL (0x80004005)",
                     (void *)heap, (unsigned)desc->Format,
                     (unsigned long long)desc->Width,
                     (unsigned long long)desc->Height);
      return E_FAIL;
   }

   /* 分配大小取查询大小与计划最小分配大小的大者：查询说明 PanVK 实际要多少
    * 字节，计划说明内核与显示控制器至少要多少。查询在分配之前，原因因此写得
    * 出"分配还没建"。 */
   d3d12_displayable_image_params(&plan, desc, &params);
   hr = dev->backend->image_query(dev, &params, &info);
   expected_layout = plan.layout == D3D12_DISPLAYABLE_LAYOUT_AFBC
                        ? D3D12_IMAGE_LAYOUT_AFBC
                        : D3D12_IMAGE_LAYOUT_LINEAR;
   if (FAILED(hr)) {
      char key[64];

      /* 按布局与返回码分开登记：PanVK 一侧按原因各写一行，这一行是同一次失败
       * 的后果，不同的返回码与布局各写第一次。 */
      snprintf(key, sizeof(key), "displayable query failed %s 0x%08x",
               d3d12_displayable_layout_name(plan.layout), (unsigned)hr);
      D3D12_LOG_ONCE(key,
                     "pfnCreateHeapAndResource: displayable resource querying "
                     "the backend failed before the allocation was made: heap="
                     "%p, format %u, %llux%llu, layout %s, pitch=%u, HRESULT "
                     "0x%08x, return 0x%08x",
                     (void *)heap, (unsigned)desc->Format,
                     (unsigned long long)desc->Width,
                     (unsigned long long)desc->Height,
                     d3d12_displayable_layout_name(plan.layout), plan.pitch,
                     (unsigned)hr, (unsigned)hr);
      return hr;
   }
   if (info.size == 0 || info.plane_count == 0 ||
       info.layout != expected_layout) {
      D3D12_LOG_ONCE("displayable query result",
                     "pfnCreateHeapAndResource: displayable resource the "
                     "backend returned size=%llu, planes=%u, layout=0x%x for "
                     "format %u, %llux%llu, the plan asks the layout 0x%x and a "
                     "non-zero size, no allocation was made, return E_FAIL "
                     "(0x80004005)",
                     (unsigned long long)info.size, info.plane_count,
                     info.layout, (unsigned)desc->Format,
                     (unsigned long long)desc->Width,
                     (unsigned long long)desc->Height, expected_layout);
      return E_FAIL;
   }

   /* 资源级私有数据：头部 56 字节是可显示计划的表面描述，
    * 之后接 D3D12 共享描述块，另一进程的 D3D12 用户态驱动与 D3D 用户态驱动据此
    * 打开这块交换链缓冲。分配大小、私有标志与分配级私有数据不变。 */
   d3d12_shared_plan_displayable(
      heap_desc, desc, (const struct pan_wddm_shared_head *)&plan.surface,
      plan.layout == D3D12_DISPLAYABLE_LAYOUT_AFBC
         ? PAN_WDDM_SHARED_MOD_AFBC_0X51
         : PAN_WDDM_SHARED_MOD_LINEAR,
      info.size, plan.pitch, info.plane_count, info.shared_layout_match,
      info.shared_layout_diff, heap, &shared);

   extras.resource_private_data = shared.priv;
   extras.resource_private_data_size = PAN_WDDM_SHARED_PRIV_BYTES;
   extras.priv_flags = plan.priv_flags;
   extras.allocation_primary = plan.allocation_primary;
   extras.vidpn_source_id = plan.vidpn_source_id;
   extras.min_size = info.size > plan.size ? info.size : plan.size;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap;
   hr = d3d12_heap_create_displayable(hDevice, hHeap, &extras);
   if (FAILED(hr))
      return hr;

   return d3d12_texture_create_at(dev, heap, desc, true, 0, resource, &plan);
}

HRESULT
d3d12_displayable_verify_image(struct d3d12_device *dev, void *image,
                               const struct d3d12_displayable_plan *plan)
{
   struct d3d12_texture_subresource_info sub;
   int afbc;
   HRESULT hr;

   if (dev == NULL || dev->backend == NULL ||
       dev->backend->image_subresource == NULL) {
      D3D12_LOG_ONCE("no image subresource",
                     "pfnCreateHeapAndResource: displayable resource this "
                     "build has no image subresource backend, the image %p "
                     "cannot be checked against the plan, return E_FAIL "
                     "(0x80004005)",
                     image);
      return E_FAIL;
   }

   hr = dev->backend->image_subresource(dev, image, 0, 0, 0, &sub);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("displayable subresource failed",
                     "pfnCreateHeapAndResource: displayable resource querying "
                     "the layout of image %p failed (HRESULT 0x%08x), the image "
                     "is destroyed and the resource is not created, return "
                     "0x%08x",
                     image, (unsigned)hr, (unsigned)hr);
      return hr;
   }

   /* 修饰符路线：线性路线的子资源不该有 AFBC 头部（有头部说明 PanVK 建出的是
    * AFBC 布局）；AFBC 路线由查询时的布局类别核过，这里只在后端给出头部区间时
    * 核一次它落在子资源之内。 */
   afbc = sub.afbc_header_size != 0;
   if (plan->layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR && afbc) {
      D3D12_LOG_ONCE("displayable linear has afbc",
                     "pfnCreateHeapAndResource: displayable resource the "
                     "image %p of format %u, %ux%u has an AFBC header "
                     "(offset=%llu, size=%llu) but the plan asks the linear "
                     "layout: the image is destroyed and the resource is not "
                     "created, return E_FAIL (0x80004005)",
                     image, plan->format, plan->width, plan->height,
                     (unsigned long long)sub.afbc_header_offset,
                     (unsigned long long)sub.afbc_header_size);
      return E_FAIL;
   }
   if (afbc && sub.afbc_header_size >= sub.size) {
      D3D12_LOG_ONCE("displayable afbc header",
                     "pfnCreateHeapAndResource: displayable resource the "
                     "image %p of format %u, %ux%u has an AFBC header of %llu "
                     "bytes in a subresource of %llu bytes: the image is "
                     "destroyed and the resource is not created, return E_FAIL "
                     "(0x80004005)",
                     image, plan->format, plan->width, plan->height,
                     (unsigned long long)sub.afbc_header_size,
                     (unsigned long long)sub.size);
      return E_FAIL;
   }

   /* 行距：两种布局的子资源行距都与计划的 Pitch 同口径（线性是 256 字节对齐
    * 的每行字节数，AFBC 是 ⌈宽 ÷ 16⌉ × 64）。不同说明 PanVK 的布局与内核按
    * RKG_SURF_PRIV 核的布局不一致，写进私有数据的行距会与图像对不上。 */
   if (sub.row_pitch != plan->pitch) {
      D3D12_LOG_ONCE("displayable pitch",
                     "pfnCreateHeapAndResource: displayable resource the "
                     "image %p of format %u, %ux%u has row pitch %llu, the plan "
                     "asks %u for the %s layout: the image is destroyed and the "
                     "resource is not created, return E_FAIL (0x80004005)",
                     image, plan->format, plan->width, plan->height,
                     (unsigned long long)sub.row_pitch, plan->pitch,
                     d3d12_displayable_layout_name(plan->layout));
      return E_FAIL;
   }

   return S_OK;
}

void
d3d12_displayable_log_resource(const struct d3d12_displayable_plan *plan,
                               D3DKMT_HANDLE allocation,
                               unsigned alloc_priv_flags,
                               const void *resource)
{
   enum d3d12_displayable_flip_class flip_class;
   const char *flip_reason = NULL;
   char note[192];
   char afbc_source[256];

   /* 直接翻转的候选与不合格的第一项写进同一行：开发板上按这一行判这份缓冲能不能
    * 作直接翻转的候选，不合格时不必再看别的日志。 */
   flip_class = d3d12_displayable_direct_flip_class(plan, &flip_reason);
   if (flip_reason != NULL)
      snprintf(note, sizeof(note), " (%s)", flip_reason);
   else
      note[0] = '\0';

   /* 布局的来源：档位与内核的 AFBC 回答（hw.flags 与不允许时的原因）。开发板上
    * 按它分清线性是档位、内核还是读不到回答所致。 */
   snprintf(afbc_source, sizeof(afbc_source),
            " (afbc source: mode %s, kernel %s, hw flags 0x%x%s%s)",
            d3d12_displayable_mode_name(plan->mode),
            !plan->afbc_input.kernel_read ? "not read"
            : plan->afbc_input.allowed    ? "allows AFBC"
                                          : "forbids AFBC",
            plan->afbc_input.hw_flags,
            plan->afbc_input.why != NULL ? ": " : "",
            plan->afbc_input.why != NULL ? plan->afbc_input.why : "");

   d3d12_log("displayable resource: %p %ux%u format %u, layout %s%s%s, "
             "pitch=%u, size=%llu, priv flags=0x%08x, allocation PRIMARY=%s "
             "VidPnSourceId=%u, hAllocation=0x%08x, mode=%s, direct flip=%s%s",
             resource, plan->width, plan->height, plan->format,
             d3d12_displayable_layout_name(plan->layout), afbc_source,
             plan->unordered_access
                ? " (UNORDERED_ACCESS: a storage image has no AFBC)"
                : "",
             plan->pitch,
             (unsigned long long)plan->size, alloc_priv_flags,
             plan->allocation_primary ? "yes" : "no", plan->vidpn_source_id,
             (unsigned)allocation, d3d12_displayable_mode_name(plan->mode),
             d3d12_displayable_flip_class_name(flip_class), note);
}

int
d3d12_displayable_check_allocation_info(
   struct d3d12_device *dev, const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS flags, UINT32 alignment_restriction,
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   struct d3d12_displayable_afbc_input afbc_input;
   struct d3d12_displayable_plan plan;
   struct d3d12_texture_rules_error err;
   struct d3d12_image_params params;
   struct d3d12_texture_info query;
   enum d3d12_displayable_mode mode;
   unsigned expected_layout;
   unsigned alignment;
   uint64_t mip0_bytes;
   uint64_t size;
   HRESULT hr;

   /* 没有 PRIMARY 优化标志的分配信息一条也不改：非可显示资源的回答与加入可显示
    * 资源之前逐字节相同。 */
   if (((unsigned)flags &
        (unsigned)D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_PRIMARY) == 0)
      return 0;
   /* 描述为空由调用方先写原因并回答"答不出来"，这里不重复。 */
   if (desc == NULL)
      return 0;

   /* 本入口的入参没有堆描述。PRIMARY 优化标志说明这条分配为交换链缓冲而建，与
    * 建堆时的 D3D12DDI_HEAP_FLAG_PRIMARY 是同一件事，判定因此按带这一位的堆描述
    * 做，与 pfnCreateHeapAndResource 的判定逐条相同。 */
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.Flags = (D3D12DDI_HEAP_FLAGS)D3D12DDI_HEAP_FLAG_PRIMARY;
   mode = d3d12_displayable_current_mode();
   /* 与建立入口同一个内核回答：两处的布局类别因此相同。 */
   afbc_input = d3d12_displayable_current_afbc();
   plan = d3d12_displayable_plan_with_afbc(&heap_desc, desc, mode, &afbc_input);
   if (!plan.displayable) {
      /* 同一份描述在建立入口按同一条原因被拒绝；这里说明回答走的是原有的布局
       * 规则，运行时按它建的分配在建立时也无法创建。 */
      D3D12_LOG_ONCE(plan.error.reason,
                     "pfnCheckResourceAllocationInfo: displayable resource "
                     "rejected: %s=%llu (%s); ResourceType=%u, %llux%llu, format "
                     "%u, MipLevels=%u, DepthOrArraySize=%u, "
                     "SampleDesc.Count=%u, Layout=%u, resource flags=0x%08x, "
                     "optimization flags=0x%x, mode=%s: the allocation info is "
                     "answered by the placement rules, the resource is not "
                     "created (return 0x%08x)",
                     plan.error.field != NULL ? plan.error.field : "resource",
                     plan.error.value,
                     plan.error.reason != NULL ? plan.error.reason
                                               : "not a displayable resource",
                     (unsigned)desc->ResourceType,
                     (unsigned long long)desc->Width,
                     (unsigned long long)desc->Height, (unsigned)desc->Format,
                     (unsigned)desc->MipLevels, (unsigned)desc->DepthOrArraySize,
                     (unsigned)desc->SampleDesc.Count, (unsigned)desc->Layout,
                     (unsigned)desc->Flags, (unsigned)flags,
                     d3d12_displayable_mode_name(mode),
                     (unsigned)plan.error.hr);
      return 0;
   }

   if (dev == NULL || dev->backend == NULL ||
       dev->backend->image_query == NULL) {
      D3D12_LOG_ONCE("no image query backend for allocation info",
                     "pfnCheckResourceAllocationInfo: displayable resource this "
                     "build has no image query backend: format %u, %llux%llu, "
                     "optimization flags=0x%x, the allocation info is answered "
                     "by the placement rules",
                     (unsigned)desc->Format,
                     (unsigned long long)desc->Width,
                     (unsigned long long)desc->Height, (unsigned)flags);
      return 0;
   }

   /* 与建立入口同一次查询：同一个可显示掩码、同一个行距。 */
   d3d12_displayable_image_params(&plan, desc, &params);
   hr = dev->backend->image_query(dev, &params, &query);
   expected_layout = plan.layout == D3D12_DISPLAYABLE_LAYOUT_AFBC
                        ? D3D12_IMAGE_LAYOUT_AFBC
                        : D3D12_IMAGE_LAYOUT_LINEAR;
   if (FAILED(hr) || query.size == 0 || query.plane_count == 0 ||
       query.layout != expected_layout) {
      D3D12_LOG_ONCE("displayable allocation info query",
                     "pfnCheckResourceAllocationInfo: displayable resource the "
                     "backend answered HRESULT 0x%08x, size=%llu, planes=%u, "
                     "layout=0x%x for format %u, %llux%llu, the plan asks the "
                     "layout 0x%x and a non-zero size: the allocation info is "
                     "answered by the placement rules",
                     (unsigned)(FAILED(hr) ? hr : S_OK),
                     (unsigned long long)query.size, query.plane_count,
                     query.layout, (unsigned)desc->Format,
                     (unsigned long long)desc->Width,
                     (unsigned long long)desc->Height, expected_layout);
      return 0;
   }

   /* 对齐与建立入口同一套规则（d3d12_layout_rules_alignment）；后端交回的对齐
    * 更大时按建立入口的做法不建，这里同样不按计划回答。 */
   mip0_bytes = d3d12_texture_rules_mip0_bytes(
      desc->Format,
      ((unsigned)desc->Flags &
       (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0,
      desc->Width, desc->Height);
   alignment =
      d3d12_layout_rules_alignment(desc, mip0_bytes, alignment_restriction);
   if (query.alignment > alignment) {
      D3D12_LOG_ONCE("displayable allocation info alignment",
                     "pfnCheckResourceAllocationInfo: displayable resource "
                     "format %u, %llux%llu: image alignment=%llu is larger than "
                     "the placement alignment=%u, the allocation info is "
                     "answered by the placement rules",
                     (unsigned)desc->Format,
                     (unsigned long long)desc->Width,
                     (unsigned long long)desc->Height,
                     (unsigned long long)query.alignment, alignment);
      return 0;
   }

   /* 分配大小取查询大小与计划最小分配大小的大者（建立入口按同一口径定分配），
    * 再按对齐向上取整。Layout 按建立入口的布局类别回答：线性写 ROW_MAJOR，
    * AFBC 写描述的布局，与 pfnCheckExistingResourceAllocationInfo 对建成的资源
    * 的回答同一口径。 */
   size = query.size > plan.size ? query.size : plan.size;
   d3d12_layout_rules_alloc_info(
      desc, size, alignment,
      plan.layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR, info);
   if (!d3d12_texture_rules_size_in_bounds(info->ResourceDataSize, &err)) {
      D3D12_LOG_ONCE(err.field,
                     "pfnCheckResourceAllocationInfo: displayable resource %s="
                     "%llu (%s), format %u, %llux%llu, alignment=%u: the "
                     "allocation info is answered by the placement rules",
                     err.field, err.value, err.reason, (unsigned)desc->Format,
                     (unsigned long long)desc->Width,
                     (unsigned long long)desc->Height, alignment);
      return 0;
   }

   d3d12_log_verbose("pfnCheckResourceAllocationInfo: displayable texture "
                     "format %u, %llux%llu, layout %s, pitch=%u, optimization "
                     "flags=0x%x, AlignmentRestriction=%u -> size=%llu, "
                     "alignment=%u, layout=%u, mode=%s",
                     (unsigned)desc->Format,
                     (unsigned long long)desc->Width,
                     (unsigned long long)desc->Height,
                     d3d12_displayable_layout_name(plan.layout), plan.pitch,
                     (unsigned)flags, (unsigned)alignment_restriction,
                     (unsigned long long)info->ResourceDataSize, alignment,
                     (unsigned)info->Layout,
                     d3d12_displayable_mode_name(mode));
   return 1;
}
