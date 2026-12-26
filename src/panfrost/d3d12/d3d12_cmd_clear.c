/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CMD-UCLR、D12-DRAW-TUCLR
 */

/*
 * 缓冲与纹理的 UAV 清除两个命令列表表项的实现（模块文档
 * rk3588gpu-win/docs/d3d12/commands/uav-clear/ 与 rk3588gpu-win/docs/d3d12/draw/texture-uav-clear/）。
 *
 * pfnClearUnorderedAccessViewUint（下标 5）与
 * pfnClearUnorderedAccessViewFloat（下标 6）共用 d3d12_cmd_clear_run：录制态的
 * 核对与设备、命令缓冲的取用经 d3d12_cmd_list_state.c 的派发入口；视图参数由 CPU
 * 句柄经描述符堆查询取回；视图的核对、元素的图案、矩形的换算与"填充还是内部
 * 计算着色器"的判定在 d3d12_uav_clear_rules.h（纯函数）；资源的核对用
 * d3d12_resource.h 的只读查询；录制经设备后端表的 cmd_fill_buffer 或
 * d3d12_internal_shader.c 的派发助手。
 *
 * 视图参数按类别分两支：缓冲视图（UAV_RAW、UAV_STRUCTURED、UAV_TYPED）走缓冲
 * 一支，纹理视图（UAV_TEXTURE）走纹理一支；NONE 是没写过或空视图，写原因跳过。
 *
 * 缓冲一支：视图的元素窗口是
 * [首元素 × 元素字节数, (首元素 + 元素个数) × 元素字节数)，它须放得进资源的
 * Width。描述符建立时已按当时的资源核过同一个窗口，放不进说明交下来的资源
 * 不是视图所属的那一个——视图参数里没有资源指针（16 字节只放六项），按窗口
 * 与 Width 核对是唯一查得出来的不符 [推断]。
 *
 * 计划按"资源里的绝对偏移"算：本文件算出视图起点在资源里的字节偏移（首元素
 * × 元素字节数），交给规则头的 d3d12_uav_clear_view_plan 或
 * d3d12_uav_clear_rect_plan，不另拼区间。视图起点不是 4 的倍数（元素 1 字节
 * 且首元素不是 4 的倍数，或元素 2 字节且首元素为奇数）时区间也不对齐，计划走
 * 内部计算着色器而不是填充。
 *
 * 纹理一支：视图参数的 element_bytes 低 8 位是起始 mip、高 8 位是级数，
 * first_element 与 element_count 是层范围（三维是 z 片范围）。没有矩形时经
 * 后端表的 cmd_clear_color_image 清整张（一个子资源范围）；带矩形时临时开一个
 * 以该视图为唯一颜色附件的小通道，按矩形经 cmd_clear_attachments 清，随即结束。
 * 清除值先由规则头的 d3d12_uav_clear_texture_value 按视图格式截断并解码成四个
 * 32 位字（整数、有符号或浮点）。三维纹理的整张清除只能清整个 mip 的全部 z
 * 片，视图只覆盖一部分时清整张会写到视图之外，写原因跳过。
 *
 * 多重采样纹理两条路线都可用。整张清除经 cmd_clear_color_image，一次清掉子资源
 * 的全部采样。带矩形时同样开小通道：附件的视图建在资源的图像上，Vulkan 的通道
 * 采样数由附件的图像取，因此通道的采样数与资源的 SampleDesc.Count 相同，
 * cmd_clear_attachments 清掉矩形内每个采样。
 *
 * 采样器反馈图另走一支：私有 R32G32_UINT 图像整张清为 (0, 0)，0 级 mip、全部
 * 层；清除值、矩形与描述符里的 mip 与层范围都不参与，第一次这样清时写一行
 * 说明。规范把"已清除"定义成没有为任何 mip 写入反馈，不规定清除值。
 *
 * 参数不合法写一行原因、忽略这一次调用（逐矩形的拒绝只跳过该项），不进入
 * 出错态；后端缺失与后端失败按录制中的失败处理（进入出错态并经
 * pfnSetCommandListErrorCb 报一次），其后不再处理余下的矩形。
 *
 * 谓词区间：UAV 清除在 D3D12 的名单里。纹理一支与缓冲一支的录命令部分各包在
 * 区间里，cover_meta 为真（清除经 meta 时同样跳过）。没有谓词时区间函数不调
 * 后端，录进后端的调用与没有谓词时逐条相同。
 */

#include "d3d12_cmd_clear.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pass.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_cmd_rt.h"
#include "d3d12_descriptor_heap.h"
#include "d3d12_descriptor_heap_rules.h"
#include "d3d12_device.h"
#include "d3d12_draw_rules.h"
#include "d3d12_format.h"
#include "d3d12_internal_shader.h"
#include "d3d12_layout_rules.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"
#include "d3d12_texture.h"
#include "d3d12_texture_rules.h"
#include "d3d12_texture_view.h"
#include "d3d12_texture_view_rules.h"
#include "d3d12_uav_clear_rules.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* 拒绝类别到日志键：一个类别一条键，同一个键只在第一次出现时写全文、之后只
 * 计数（d3d12_log_once）。键是字符串常量，下标是 enum d3d12_uav_clear_reason
 * 的取值；规则头新增类别时这张表要跟着加（编译期断言核对个数）。 */
static const char *const d3d12_cmd_clear_keys[] = {
   [D3D12_UAV_CLEAR_REASON_NONE] = "uav clear unknown",
   [D3D12_UAV_CLEAR_REASON_VIEW_NULL] = "uav clear view null",
   [D3D12_UAV_CLEAR_REASON_NOT_UAV_VIEW] = "uav clear not a uav view",
   [D3D12_UAV_CLEAR_REASON_RAW_ELEMENT_BYTES] = "uav clear raw element bytes",
   [D3D12_UAV_CLEAR_REASON_STRUCTURED_FORMAT] = "uav clear structured format",
   [D3D12_UAV_CLEAR_REASON_STRUCTURED_STRIDE] = "uav clear structured stride",
   [D3D12_UAV_CLEAR_REASON_TYPED_FORMAT] = "uav clear typed format",
   [D3D12_UAV_CLEAR_REASON_TYPED_ELEMENT_BYTES] =
      "uav clear typed element bytes",
   [D3D12_UAV_CLEAR_REASON_ELEMENT_SIZE] = "uav clear element size",
   [D3D12_UAV_CLEAR_REASON_TYPED_LAYOUT] = "uav clear typed layout",
   [D3D12_UAV_CLEAR_REASON_COMPONENT_SIZE] = "uav clear component size",
   [D3D12_UAV_CLEAR_REASON_COMPONENT_SHIFT] = "uav clear component shift",
   [D3D12_UAV_CLEAR_REASON_COMPONENT_CROSS] = "uav clear component cross",
   [D3D12_UAV_CLEAR_REASON_ELEMENT_NULL] = "uav clear element null",
   [D3D12_UAV_CLEAR_REASON_VALUES_NULL] = "uav clear values null",
   [D3D12_UAV_CLEAR_REASON_FLOAT_WITHOUT_FORMAT] =
      "uav clear float without format",
   [D3D12_UAV_CLEAR_REASON_FLOAT_INTEGER_FORMAT] =
      "uav clear float integer format",
   [D3D12_UAV_CLEAR_REASON_FLOAT_PACKING] = "uav clear float packing",
   [D3D12_UAV_CLEAR_REASON_RECT_ARRAY] = "uav clear rect array",
   [D3D12_UAV_CLEAR_REASON_RECT_NULL] = "uav clear rect null",
   [D3D12_UAV_CLEAR_REASON_RECT_NEGATIVE] = "uav clear rect negative",
   [D3D12_UAV_CLEAR_REASON_RANGE_NULL] = "uav clear range null",
   [D3D12_UAV_CLEAR_REASON_PLAN_NULL] = "uav clear plan null",
   [D3D12_UAV_CLEAR_REASON_PLAN_ELEMENT] = "uav clear plan element",
   [D3D12_UAV_CLEAR_REASON_PLAN_OVERFLOW] = "uav clear plan overflow",
   [D3D12_UAV_CLEAR_REASON_PLAN_WORDS] = "uav clear plan words",
};

static_assert(ARRAY_SIZE(d3d12_cmd_clear_keys) == D3D12_UAV_CLEAR_REASON_COUNT,
              "one log key per UAV clear reason");

/* 一条拒绝行的公共写法：入口名、命令列表、描述符下标与规则头写的原因，最后
 * 写清这一次清除被跳过。键按规则头交出的类别查表，同一类别只写第一次。 */
static void
d3d12_cmd_clear_reject(const char *entry, const void *list, uint32_t index,
                       const struct d3d12_uav_clear_rules_error *err)
{
   const unsigned code = (unsigned)err->code;
   const char *key = code < ARRAY_SIZE(d3d12_cmd_clear_keys) &&
                           d3d12_cmd_clear_keys[code] != NULL
                        ? d3d12_cmd_clear_keys[code]
                        : d3d12_cmd_clear_keys[D3D12_UAV_CLEAR_REASON_NONE];

   D3D12_LOG_ONCE(key,
                  "%s: command list %p: descriptor index %u: %s (HRESULT "
                  "0x%08lx), the clear is skipped",
                  entry, list, index, err->reason, (unsigned long)err->hr);
}

/* 由视图参数与资源求视图的字节窗口，核对它放得进资源的 Width。返回视图起点
 * （相对资源）的字节偏移；放不进时写一行原因、返回 0 且 *ok 为假。视图参数里
 * 首元素与元素个数都是 32 位，元素字节数最大 2048，换算按 64 位做，不会溢出。 */
static uint64_t
d3d12_cmd_clear_window(const char *entry, const void *list, uint32_t index,
                       const struct d3d12_descriptor_view *view,
                       const struct d3d12_resource *resource, uint64_t width,
                       int *ok)
{
   uint64_t first = view->first_element;
   uint64_t count = view->element_count;
   uint64_t element_bytes = view->element_bytes;
   uint64_t start = first * element_bytes;
   uint64_t end = (first + count) * element_bytes;

   *ok = 1;
   if (end > width) {
      D3D12_LOG_ONCE("uav clear resource mismatch",
                     "%s: command list %p: descriptor index %u: the view element "
                     "window (first element=%llu, element count=%llu, element "
                     "bytes=%llu) needs %llu bytes but resource %p has Width=%llu, "
                     "the resource is not the one the view was created from, the "
                     "clear is skipped",
                     entry, list, index, (unsigned long long)first,
                     (unsigned long long)count, (unsigned long long)element_bytes,
                     (unsigned long long)end, (const void *)resource,
                     (unsigned long long)width);
      *ok = 0;
      return 0;
   }
   return start;
}

/* 一个区间交给内部计算着色器的 clear_buffer。plan 的偏移与大小都已按资源里的
 * 绝对位置算出（d3d12_uav_clear_range_plan）；dst 是首个触碰字的 GPU 地址。
 * 成功返回 S_OK；参数不合法写一行原因、返回 E_INVALIDARG；派发助手失败时它已经报
 * 过列表错误，这里原样把失败交回。 */
static HRESULT
d3d12_cmd_clear_shader(D3D12DDI_HCOMMANDLIST hCommandList,
                       struct d3d12_cmd_list *list, struct d3d12_device *dev,
                       void *cmdbuf, const char *entry, uint32_t index,
                       uint64_t address, const struct d3d12_uav_clear_plan *plan)
{
   struct d3d12_internal_clear_push push;
   uint32_t groups_x = 0;
   uint32_t groups_y = 0;
   uint64_t first_byte;
   uint32_t i;

   if (!d3d12_internal_shader_groups(plan->word_count, &groups_x, &groups_y)) {
      D3D12_LOG_ONCE("uav clear shader thread count",
                     "%s: command list %p: descriptor index %u: %u words cannot "
                     "be covered by one internal shader dispatch, the clear is "
                     "skipped",
                     entry, (void *)list, index, (unsigned)plan->word_count);
      return E_INVALIDARG;
   }

   /* 首字相对资源起点的字节偏移：绝对偏移减去首字开头保留的字节数，按 4 字节
    * 对齐（保留的字节数就是绝对偏移除以 4 的余数）。 */
   first_byte = plan->offset - plan->head_bytes;
   if (first_byte > UINT64_MAX - address) {
      D3D12_LOG_ONCE("uav clear address overflow",
                     "%s: command list %p: descriptor index %u: buffer address "
                     "0x%016llx plus offset %llu overflows, the clear is skipped",
                     entry, (void *)list, index, (unsigned long long)address,
                     (unsigned long long)first_byte);
      return E_INVALIDARG;
   }

   memset(&push, 0, sizeof(push));
   for (i = 0; i < plan->pattern_words; i++)
      push.word_unit[i] = plan->pattern[i];
   push.pattern_words = plan->pattern_words;
   push.phase0 = plan->phase0;
   push.word_count = plan->word_count;
   push.head_bytes = plan->head_bytes;
   push.tail_bytes = plan->tail_bytes;
   push.dst = address + first_byte;

   return d3d12_internal_shader_dispatch_clear(hCommandList, list, dev, cmdbuf,
                                               entry, &push, groups_x,
                                               groups_y);
}

/* 一个 mip 的宽或高：mip 0 的尺寸逐级减半，最少 1（与纹理视图一侧取该 mip 尺寸
 * 的算法相同：移位位数超过位宽或结果为 0 时取 1）。 */
static uint32_t
d3d12_cmd_clear_mip_extent(uint64_t dim, unsigned mip)
{
   uint64_t shrunk = mip < 64 ? dim >> mip : 0;

   return (uint32_t)(shrunk != 0 ? shrunk : 1);
}

/* 视图格式能否当颜色附件：判据与建资源时给带 UAV 标志的纹理加
 * COLOR_ATTACHMENT 用途的那一组条件相同（d3d12_layout_rules.h 的
 * d3d12_layout_rules_image_params），另要求视图格式自己也能作渲染目标——视图
 * 可以是格式族里的另一个成员。用途在建立图像时就定下，视图格式不在这一组里时
 * 图像没有颜色附件用途，带矩形的清除不能开通道。 */
static bool
d3d12_cmd_clear_texture_color_attachment(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc, DXGI_FORMAT view_format)
{
   if (d3d12_layout_rules_depth_stencil_resource(desc))
      return false;
   if (d3d12_layout_rules_format_is_compressed(desc->Format) ||
       d3d12_layout_rules_format_is_compressed(view_format))
      return false;
   if (d3d12_format_rtv_pipe(desc->Format, NULL) == PIPE_FORMAT_NONE)
      return false;
   return d3d12_format_rtv_pipe(view_format, NULL) != PIPE_FORMAT_NONE;
}

/* 采样器反馈图的整张清除：私有 R32G32_UINT 图像按 0 级 mip、全部层清为
 * (0, 0)。规范把"已清除"定义为没有为任何 mip 写入反馈，清除值由实现选
 * [参考: ext-src/DirectX-Specs/d3d/SamplerFeedback.md:279-285]，vkd3d-proton
 * 同样忽略清除值与矩形（command.c 的 d3d12_command_list_clear_uav）。第一次
 * 这样清时写一行说明，之后只计数。后端缺失与后端失败按录制中的失败处理。 */
static void
d3d12_cmd_clear_feedback(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                         struct d3d12_cmd_list *list, struct d3d12_device *dev,
                         void *cmdbuf, uint32_t index,
                         const struct d3d12_resource *resource,
                         const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                         const void *values, int is_float, UINT NumRects)
{
   const uint32_t zero[4] = { 0, 0, 0, 0 };
   const uint32_t *bits = values != NULL ? values : zero;
   struct d3d12_draw_image_range range;
   unsigned layers = d3d12_texture_rules_layer_count(desc);
   HRESULT hr;

   D3D12_LOG_ONCE(
      "uav clear sampler feedback",
      "%s: command list %p: descriptor index %u: resource %p is a sampler "
      "feedback map (%u mip(s), %u layer(s)), the clear value (0x%08x 0x%08x "
      "0x%08x 0x%08x, %s) and %u rect(s) are ignored, the whole map is cleared "
      "to zero",
      entry, (void *)list, index, (const void *)resource,
      (unsigned)d3d12_texture_rules_mip_levels(desc), layers, (unsigned)bits[0],
      (unsigned)bits[1], (unsigned)bits[2], (unsigned)bits[3],
      is_float ? "float" : "uint", (unsigned)NumRects);

   /* 私有图像只有 0 级 mip，层数同配对纹理的数组大小。 */
   memset(&range, 0, sizeof(range));
   range.aspects = D3D12_IMAGE_ASPECT_COLOR;
   range.mip_level = 0;
   range.level_count = 1;
   range.base_array_layer = 0;
   range.layer_count = layers;

   if (dev->backend == NULL || dev->backend->cmd->cmd_clear_color_image == NULL) {
      D3D12_LOG_ONCE("uav clear feedback no color image backend",
                     "%s: command list %p: descriptor index %u: this build has "
                     "no clear color image backend, the feedback clear is not "
                     "recorded, report E_FAIL (0x80004005)",
                     entry, (void *)list, index);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }
   hr = dev->backend->cmd->cmd_clear_color_image(
      dev, cmdbuf, resource->texture.image, D3D12_DRAW_IMAGE_LAYOUT_GENERAL,
      zero, &range);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("uav clear feedback color image failed",
                     "%s: command list %p: descriptor index %u: backend "
                     "cmd_clear_color_image returned HRESULT 0x%08lx (feedback "
                     "image %p, mip 0+1, layers 0+%u), the clear is not "
                     "recorded",
                     entry, (void *)list, index, (unsigned long)hr,
                     resource->texture.image, layers);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return;
   }
   d3d12_log_verbose("%s: command list %p: descriptor index %u: feedback map "
                     "%p cleared whole to zero: mip 0+1, layers 0+%u",
                     entry, (void *)list, index, resource->texture.image,
                     layers);
}

/* 纹理视图的清除。视图参数的 mip 与层范围已由本函数按资源核对；没有矩形时清
 * 整张，带矩形时开一个以该视图为唯一颜色附件的小通道。参数不合法写原因跳过，
 * 后端缺失与后端失败按录制中的失败处理（不返回给调用方，列表已进出错态）。 */
static void
d3d12_cmd_clear_texture(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                        struct d3d12_cmd_list *list, struct d3d12_device *dev,
                        void *cmdbuf, uint32_t index,
                        const struct d3d12_descriptor_view *view,
                        const struct d3d12_resource *resource,
                        const void *values, int is_float, UINT NumRects,
                        const D3D12DDI_RECT *pRects)
{
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   struct d3d12_uav_clear_rules_error err;
   struct d3d12_uav_clear_value value;
   struct d3d12_draw_image_range range;
   struct d3d12_cmd_rt_targets targets;
   struct d3d12_draw_clear_attachment attachment;
   struct d3d12_draw_clear_rect *rects;
   struct d3d12_texture_view_params key;
   struct d3d12_image_view_params image_params;
   struct d3d12_texture_view texture_view;
   struct d3d12_texture_target_record rec;
   struct d3d12_cmd_pass *pass;
   uint32_t rect_count = 0;
   uint32_t width, height;
   unsigned base_mip, mip_count, base_layer, layer_count, mips;
   uint64_t depth;
   UINT i;
   HRESULT hr;

   desc = d3d12_resource_desc(resource);
   if (desc == NULL || (desc->ResourceType != D3D12DDI_RT_TEXTURE1D &&
                        desc->ResourceType != D3D12DDI_RT_TEXTURE2D &&
                        desc->ResourceType != D3D12DDI_RT_TEXTURE3D)) {
      D3D12_LOG_ONCE("uav clear resource type",
                     "%s: command list %p: descriptor index %u: resource %p "
                     "ResourceType=%u is not a texture, the clear is skipped",
                     entry, (void *)list, index, (const void *)resource,
                     desc == NULL ? 0u : (unsigned)desc->ResourceType);
      return;
   }

   /* 采样器反馈图：整张清零。清除值、矩形与描述符里的 mip 与层范围都不参与，
    * 视图指向哪一层都清同一张私有图像（"本包"把清除定成整张）。 */
   if (d3d12_texture_is_feedback(resource)) {
      d3d12_cmd_clear_feedback(hCommandList, entry, list, dev, cmdbuf, index,
                               resource, desc, values, is_float, NumRects);
      return;
   }

   /* 视图的 mip 与层范围：描述符写入时已按当时的资源核过，这里按交下来的资源
    * 再核一次（视图参数里没有资源指针）。三维的层范围是 z 片，上限是该 mip 的
    * z 片数。 */
   base_mip = view->element_bytes & D3D12_DESCRIPTOR_VIEW_MIP_BASE_MASK;
   mip_count = (unsigned)((view->element_bytes &
                           D3D12_DESCRIPTOR_VIEW_MIP_COUNT_MASK) >>
                          D3D12_DESCRIPTOR_VIEW_MIP_COUNT_SHIFT);
   base_layer = view->first_element;
   layer_count = view->element_count;
   mips = d3d12_texture_rules_mip_levels(desc);
   depth = desc->ResourceType == D3D12DDI_RT_TEXTURE3D
              ? d3d12_texture_view_mip_depth(desc, base_mip)
              : (uint64_t)d3d12_texture_rules_layer_count(desc);
   if (mip_count == 0 || base_mip >= mips ||
       (uint64_t)base_mip + mip_count > mips || layer_count == 0 ||
       (uint64_t)base_layer + layer_count > depth) {
      D3D12_LOG_ONCE("uav clear texture range",
                     "%s: command list %p: descriptor index %u: resource %p "
                     "(mips %u, layers or slices %llu) does not cover the view "
                     "range mip %u+%u layers %u+%u, the resource is not the one "
                     "the view was created from, the clear is skipped",
                     entry, (void *)list, index, (const void *)resource, mips,
                     (unsigned long long)depth, base_mip, mip_count, base_layer,
                     layer_count);
      return;
   }

   /* 清除值：整数清除按视图格式截断并解码，浮点清除收 FLOAT、UNORM、SNORM。 */
   memset(&err, 0, sizeof(err));
   if (!d3d12_uav_clear_texture_value(view, (const uint32_t *)values, is_float,
                                      &value, &err)) {
      d3d12_cmd_clear_reject(entry, list, index, &err);
      return;
   }

   width = d3d12_cmd_clear_mip_extent(desc->Width, base_mip);
   height = d3d12_cmd_clear_mip_extent(desc->Height, base_mip);

   /* 没有矩形：整张清。三维纹理只能清整个 mip 的全部 z 片，视图只覆盖一部分时
    * 清整张会写到视图之外，写原因跳过。多重采样资源也走这一支：一次
    * cmd_clear_color_image 清子资源范围的全部采样（Vulkan 的整张清除覆盖每个
    * 采样），与 D3D12 的 ClearUnorderedAccessView* 对多重采样 UAV 的语义相同。 */
   if (NumRects == 0) {
      memset(&range, 0, sizeof(range));
      range.aspects = D3D12_IMAGE_ASPECT_COLOR;
      range.mip_level = base_mip;
      range.level_count = mip_count;
      if (desc->ResourceType == D3D12DDI_RT_TEXTURE3D) {
         if (base_layer != 0 || (uint64_t)layer_count < depth) {
            D3D12_LOG_ONCE("uav clear 3d slices",
                           "%s: command list %p: descriptor index %u: the view "
                           "covers slices %u+%u of the %llux%llux%llu mip %u "
                           "texture at resource %p, a whole-image clear clears "
                           "every slice of the mip, the clear is skipped",
                           entry, (void *)list, index, base_layer, layer_count,
                           (unsigned long long)width,
                           (unsigned long long)height,
                           (unsigned long long)depth, base_mip,
                           (const void *)resource);
            return;
         }
         range.base_array_layer = 0;
         range.layer_count = 1;
      } else {
         range.base_array_layer = base_layer;
         range.layer_count = layer_count;
      }

      if (dev->backend == NULL ||
          dev->backend->cmd->cmd_clear_color_image == NULL) {
         D3D12_LOG_ONCE("uav clear no color image backend",
                        "%s: command list %p: descriptor index %u: this build "
                        "has no clear color image backend, the clear is not "
                        "recorded, report E_FAIL (0x80004005)",
                        entry, (void *)list, index);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return;
      }
      hr = dev->backend->cmd->cmd_clear_color_image(
         dev, cmdbuf, resource->texture.image, D3D12_DRAW_IMAGE_LAYOUT_GENERAL,
         value.bits, &range);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("uav clear color image failed",
                        "%s: command list %p: descriptor index %u: backend "
                        "cmd_clear_color_image returned HRESULT 0x%08lx (image "
                        "%p, mip %u+%u, layers %u+%u), the clear is not "
                        "recorded",
                        entry, (void *)list, index, (unsigned long)hr,
                        resource->texture.image, base_mip, mip_count,
                        range.base_array_layer, range.layer_count);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }
      d3d12_log_verbose("%s: command list %p: descriptor index %u: texture %p "
                        "mip %u+%u layers %u+%u cleared whole with class %u",
                        entry, (void *)list, index, resource->texture.image,
                        base_mip, mip_count, range.base_array_layer,
                        range.layer_count, (unsigned)value.cls);
      return;
   }

   /* 带矩形：格式须能当颜色附件（建图像时按同一判据加了用途），否则写原因跳过
    * 这一次清除——整张清除走传输方向，不受这一项限制。多重采样资源不分采样数，
    * 与单采样资源同一条路：附件的视图建在它的图像上，通道的采样数随资源的
    * SampleDesc.Count 定。 */
   if (!d3d12_cmd_clear_texture_color_attachment(
          desc, (DXGI_FORMAT)view->format)) {
      D3D12_LOG_ONCE("uav clear texture not a color attachment",
                     "%s: command list %p: descriptor index %u: view format %u "
                     "of resource %p (format %u) has no color attachment "
                     "feature, the rect clear of %u rect(s) is skipped, the "
                     "whole-view clear still works",
                     entry, (void *)list, index, view->format,
                     (const void *)resource, (unsigned)desc->Format,
                     (unsigned)NumRects);
      return;
   }

   /* 矩形按该 mip 尺寸求交（与渲染目标清除同一算法）：右不大于左或下不大于上
    * 的项跳过，越界的截断。 */
   if ((uint64_t)NumRects * (uint64_t)sizeof(*rects) > (uint64_t)SIZE_MAX) {
      D3D12_LOG_ONCE("uav clear texture rect array",
                     "%s: command list %p: descriptor index %u: NumRects=%u is "
                     "too large for a clear rect array, the clear is skipped",
                     entry, (void *)list, index, (unsigned)NumRects);
      return;
   }
   rects = malloc((size_t)NumRects * sizeof(*rects));
   if (rects == NULL) {
      D3D12_LOG_ONCE("uav clear texture rect alloc",
                     "%s: command list %p: descriptor index %u: cannot "
                     "allocate %u clear rect(s), the clear is skipped",
                     entry, (void *)list, index, (unsigned)NumRects);
      return;
   }
   for (i = 0; i < NumRects; i++) {
      if (d3d12_draw_clear_rect_clip(&pRects[i], width, height, layer_count,
                                     &rects[rect_count]))
         rect_count++;
   }
   if (rect_count == 0) {
      d3d12_log_verbose("%s: command list %p: descriptor index %u: all %u "
                        "clear rect(s) are empty after clipping to the %ux%u "
                        "mip, nothing recorded",
                        entry, (void *)list, index, (unsigned)NumRects, width,
                        height);
      free(rects);
      return;
   }

   /* 取视图：键与描述符写入时同一组视图参数，命中纹理的视图缓存时直接交出这
    * 张视图（VkImageView），没有时建出并缓存。视图表是可写缓存（资源对象在
    * 本入口只读），命中时不改它。视图建在资源的图像上，多重采样资源的视图因此
    * 带资源的采样数；通道的采样数由附件视图的图像取，不必另交。 */
   memset(&key, 0, sizeof(key));
   key.resource = resource;
   key.view_class = D3D12_TEXTURE_VIEW_CLASS_UAV;
   key.format = view->format;
   switch ((unsigned)desc->ResourceType) {
   case D3D12DDI_RT_TEXTURE1D:
      key.dimension = D3D12DDI_RD_TEXTURE1D;
      break;
   case D3D12DDI_RT_TEXTURE3D:
      key.dimension = D3D12DDI_RD_TEXTURE3D;
      break;
   default:
      key.dimension = D3D12DDI_RD_TEXTURE2D;
      break;
   }
   key.base_mip = base_mip;
   key.mip_count = mip_count;
   key.base_layer = base_layer;
   key.layer_count = layer_count;
   memset(&texture_view, 0, sizeof(texture_view));
   if (!d3d12_texture_view_image_params(&key, resource, &image_params) ||
       !d3d12_texture_view_get(
          dev, (struct d3d12_texture_view_table *)&resource->texture.views,
          &key, &image_params, &texture_view)) {
      free(rects);
      return;
   }

   memset(&rec, 0, sizeof(rec));
   rec.view = (uint64_t)(uintptr_t)texture_view.view;
   rec.format = view->format;
   rec.mip = base_mip;
   rec.base_layer = base_layer;
   rec.layer_count = layer_count;
   rec.resource = (uint64_t)(uintptr_t)resource;
   rec.width = width;
   rec.height = height;

   memset(&attachment, 0, sizeof(attachment));
   attachment.aspects = D3D12_IMAGE_ASPECT_COLOR;
   attachment.color_attachment = 0;
   memcpy(attachment.color, value.bits, sizeof(attachment.color));

   /* 开一个只含该视图的小通道：公共解析已结束开着的通道并兑现全部待清，这里
    * 直接按这份绑定快照开（加载方式 LOAD，矩形之外的像素保留）。 */
   memset(&targets, 0, sizeof(targets));
   targets.rt_count = 1;
   targets.rt[0] = rec;
   pass = d3d12_cmd_list_pass_rw(list);
   if (!d3d12_cmd_pass_open_for_binding(pass, hCommandList, dev, cmdbuf,
                                        &targets)) {
      free(rects);
      return;
   }

   if (dev->backend == NULL || dev->backend->cmd->cmd_clear_attachments == NULL) {
      D3D12_LOG_ONCE("uav clear no clear attachments backend",
                     "%s: command list %p: descriptor index %u: this build has "
                     "no clear attachments backend, the clear is not recorded, "
                     "report E_FAIL (0x80004005)",
                     entry, (void *)list, index);
      d3d12_cmd_pass_end(pass, hCommandList, dev, cmdbuf);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      free(rects);
      return;
   }
   hr = dev->backend->cmd->cmd_clear_attachments(dev, cmdbuf, 1, &attachment,
                                            rect_count, rects);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("uav clear texture attachments failed",
                     "%s: command list %p: descriptor index %u: backend "
                     "cmd_clear_attachments returned HRESULT 0x%08lx (view %p, "
                     "%u rect(s)), the clear is not recorded",
                     entry, (void *)list, index, (unsigned long)hr,
                     texture_view.view, rect_count);
      d3d12_cmd_pass_end(pass, hCommandList, dev, cmdbuf);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      free(rects);
      return;
   }
   d3d12_cmd_pass_end(pass, hCommandList, dev, cmdbuf);
   d3d12_log_verbose("%s: command list %p: descriptor index %u: texture %p "
                     "mip %u layers %u+%u samples %u cleared in a "
                     "single-attachment pass: %u rect(s), class %u",
                     entry, (void *)list, index, resource->texture.image,
                     base_mip, base_layer, layer_count,
                     (unsigned)desc->SampleDesc.Count, rect_count,
                     (unsigned)value.cls);
   free(rects);
}

/* 两个入口的公共实现。values 指向调用方的四个值（整数或浮点），is_float 选
 * 元素图案的算法。 */
static void
d3d12_cmd_clear_run(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                    D3D12DDI_CPU_DESCRIPTOR_HANDLE ViewCPUHandle,
                    D3D12DDI_HRESOURCE hDrvResource, const void *values,
                    int is_float, UINT NumRects,
                    const D3D12DDI_RECT *pRects)
{
   struct d3d12_cmd_list *list;
   struct d3d12_device *dev;
   void *cmdbuf;
   struct d3d12_descriptor_view view;
   struct d3d12_uav_clear_rules_error err;
   struct d3d12_uav_clear_element element;
   const struct d3d12_resource *resource;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   void *buffer;
   uint64_t buffer_base = 0;
   uint64_t width;
   uint64_t address;
   uint64_t view_bytes;
   uint32_t index = 0;
   UINT count;
   UINT i;
   bool begun;
   HRESULT hr;

   list = d3d12_cmd_list_dispatch_target(hCommandList, entry, &dev, &cmdbuf);
   if (list == NULL)
      return;

   /* 视图参数：CPU 句柄须落在 CBV_SRV_UAV 堆里，且能读出 16 字节。两者任一
    * 不成立时交出空，下标与视图参数都不写，因此这里合成一行原因。 */
   memset(&view, 0, sizeof(view));
   if (ViewCPUHandle.ptr == 0 ||
       d3d12_descriptor_view_from_cpu_handle(
          ViewCPUHandle, D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, &index,
          &view) == NULL) {
      D3D12_LOG_ONCE("uav clear cpu handle",
                     "%s: command list %p: ViewCPUHandle.ptr=%p is not a "
                     "descriptor in a CBV_SRV_UAV heap, the clear is skipped",
                     entry, (void *)list, (void *)ViewCPUHandle.ptr);
      return;
   }

   /* 视图参数全零：描述符没有写过（写成空描述符），没有可清的目标。纹理的
    * UAV 视图有自己的类别（UAV_TEXTURE），不落在这里。 */
   if (view.kind == D3D12_DESCRIPTOR_VIEW_NONE) {
      D3D12_LOG_ONCE("uav clear empty view",
                     "%s: command list %p: descriptor index %u: the view "
                     "parameters are empty (an unwritten or empty descriptor), "
                     "the clear is skipped",
                     entry, (void *)list, index);
      return;
   }

   memset(&err, 0, sizeof(err));
   if (!d3d12_uav_clear_rects_check(NumRects, pRects, &err)) {
      d3d12_cmd_clear_reject(entry, list, index, &err);
      return;
   }

   /* 资源句柄与建出与否对两支共通。 */
   resource = (const struct d3d12_resource *)hDrvResource.pDrvPrivate;
   if (resource == NULL) {
      D3D12_LOG_ONCE("uav clear resource handle",
                     "%s: command list %p: descriptor index %u: the resource "
                     "handle is NULL, the clear is skipped",
                     entry, (void *)list, index);
      return;
   }
   if (!d3d12_resource_is_created(resource)) {
      D3D12_LOG_ONCE("uav clear resource not created",
                     "%s: command list %p: descriptor index %u: resource %p is "
                     "not a created resource, the clear is skipped",
                     entry, (void *)list, index, (const void *)resource);
      return;
   }

   /* 纹理视图走纹理一支：整张清经 cmd_clear_color_image，带矩形时开小通道。谓词
    * 区间：UAV 清除在 D3D12 的名单里，cover_meta 真（清除经 meta 的图形路径时同样
    * 跳过）。 */
   if (view.kind == D3D12_DESCRIPTOR_VIEW_UAV_TEXTURE) {
      begun = d3d12_cmd_predicate_begin(list, hCommandList, dev, cmdbuf, true);
      d3d12_cmd_clear_texture(entry, hCommandList, list, dev, cmdbuf, index,
                              &view, resource, values, is_float, NumRects,
                              pRects);
      d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
      return;
   }

   if (is_float) {
      if (!d3d12_uav_clear_element_float(&view, (const float *)values, &element,
                                         &err)) {
         d3d12_cmd_clear_reject(entry, list, index, &err);
         return;
      }
   } else {
      if (!d3d12_uav_clear_element_uint(&view, (const uint32_t *)values,
                                        &element, &err)) {
         d3d12_cmd_clear_reject(entry, list, index, &err);
         return;
      }
   }

   /* 缓冲：须是建出的缓冲，后端缓冲非空。 */
   desc = d3d12_resource_desc(resource);
   if (desc == NULL || desc->ResourceType != D3D12DDI_RT_BUFFER) {
      D3D12_LOG_ONCE("uav clear resource type",
                     "%s: command list %p: descriptor index %u: resource %p "
                     "ResourceType=%u is not BUFFER, the clear is skipped",
                     entry, (void *)list, index, (const void *)resource,
                     desc == NULL ? 0u : (unsigned)desc->ResourceType);
      return;
   }
   buffer = d3d12_resource_backend_buffer(resource, &buffer_base);
   if (buffer == NULL) {
      D3D12_LOG_ONCE("uav clear no backend buffer",
                     "%s: command list %p: descriptor index %u: resource %p has "
                     "no backend buffer, the clear is skipped",
                     entry, (void *)list, index, (const void *)resource);
      return;
   }
   width = desc->Width;
   address = d3d12_resource_address(resource);

   /* 视图的元素窗口须放得进资源；视图起点是矩形的换算原点。 */
   {
      int fits = 0;

      view_bytes = d3d12_cmd_clear_window(entry, list, index, &view, resource,
                                          width, &fits);
      if (!fits)
         return;
   }

   /* 矩形个数为 0 时清整个视图；否则逐项录，负的 Left 或 Right 只跳过该项。谓词
    * 区间包住缓冲一支的录命令部分（规划与拒绝不录命令）。 */
   count = NumRects == 0 ? 1 : NumRects;
   begun = d3d12_cmd_predicate_begin(list, hCommandList, dev, cmdbuf, true);
   for (i = 0; i < count; i++) {
      struct d3d12_uav_clear_plan plan;
      int planned;

      if (NumRects == 0)
         planned = d3d12_uav_clear_view_plan(&view, &element, view_bytes, &plan,
                                             &err);
      else
         planned = d3d12_uav_clear_rect_plan(&view, &element, &pRects[i],
                                             view_bytes, &plan, &err);
      if (!planned) {
         d3d12_cmd_clear_reject(entry, list, index, &err);
         continue;
      }
      if (plan.path == D3D12_UAV_CLEAR_PATH_EMPTY)
         continue;

      if (plan.path == D3D12_UAV_CLEAR_PATH_FILL) {
         if (dev->backend == NULL || dev->backend->cmd->cmd_fill_buffer == NULL) {
            D3D12_LOG_ONCE("uav clear no fill backend",
                           "%s: command list %p: descriptor index %u: this build "
                           "has no fill backend, the clear is not recorded",
                           entry, (void *)list, index);
            d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
            d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
            return;
         }
         /* 计划里的偏移相对资源；交给后端的是堆的 VkBuffer 里的偏移。 */
         hr = dev->backend->cmd->cmd_fill_buffer(dev, cmdbuf, buffer,
                                            buffer_base + plan.offset,
                                            plan.size, plan.pattern[0]);
         if (FAILED(hr)) {
            D3D12_LOG_ONCE("uav clear fill failed",
                           "%s: command list %p: descriptor index %u: backend "
                           "cmd_fill_buffer returned HRESULT 0x%08lx (buffer %p, "
                           "offset=%llu, size=%llu, value=0x%08x), the clear is "
                           "not recorded",
                           entry, (void *)list, index, (unsigned long)hr, buffer,
                           (unsigned long long)plan.offset,
                           (unsigned long long)plan.size,
                           (unsigned)plan.pattern[0]);
            d3d12_cmd_list_backend_failed(hCommandList, hr);
            d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
            return;
         }
         d3d12_log_verbose("%s: command list %p: descriptor index %u: buffer %p "
                           "filled from offset=%llu size=%llu value=0x%08x",
                           entry, (void *)list, index, buffer,
                           (unsigned long long)plan.offset,
                           (unsigned long long)plan.size,
                           (unsigned)plan.pattern[0]);
      } else {
         hr = d3d12_cmd_clear_shader(hCommandList, list, dev, cmdbuf, entry,
                                     index, address, &plan);
         if (FAILED(hr)) {
            /* 派发助手已经报过列表错误（进入出错态），这里不再报。 */
            d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
            return;
         }
         d3d12_log_verbose("%s: command list %p: descriptor index %u: buffer %p "
                           "internal shader clear from offset=%llu size=%llu "
                           "words=%u",
                           entry, (void *)list, index, buffer,
                           (unsigned long long)plan.offset,
                           (unsigned long long)plan.size,
                           (unsigned)plan.word_count);
      }
   }
   d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
}

void APIENTRY
d3d12_cmd_list_clear_unordered_access_view_uint(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_GPU_DESCRIPTOR_HANDLE ViewGPUHandleInCurrentHeap,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE ViewCPUHandle,
   D3D12DDI_HRESOURCE hDrvResource, const UINT Values[4], UINT NumRects,
   const D3D12DDI_RECT *pRects)
{
   (void)ViewGPUHandleInCurrentHeap;
   d3d12_cmd_clear_run(hCommandList, "pfnClearUnorderedAccessViewUint",
                       ViewCPUHandle, hDrvResource, Values, 0, NumRects,
                       pRects);
}

void APIENTRY
d3d12_cmd_list_clear_unordered_access_view_float(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_GPU_DESCRIPTOR_HANDLE ViewGPUHandleInCurrentHeap,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE ViewCPUHandle,
   D3D12DDI_HRESOURCE hDrvResource, const FLOAT Values[4], UINT NumRects,
   const D3D12DDI_RECT *pRects)
{
   (void)ViewGPUHandleInCurrentHeap;
   d3d12_cmd_clear_run(hCommandList, "pfnClearUnorderedAccessViewFloat",
                       ViewCPUHandle, hDrvResource, Values, 1, NumRects,
                       pRects);
}
