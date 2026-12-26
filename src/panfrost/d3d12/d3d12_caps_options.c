/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 能力回答的选项段（模块文档 rk3588gpu-win/docs/d3d12/loading/caps/）：
 * 架构信息、1006 选项（含平铺资源与采样器反馈层级）、GPUVA 与 1013/1059/
 * 1062/1067/1069 等共 8 类回答，以及对应的结构大小数组与回答表。
 *
 * 从 d3d12_caps.c 按原次序搬出；对外接口见 d3d12_caps.h，与 d3d12_caps.c、
 * d3d12_caps_switches.c 共用的内部声明见 d3d12_caps_priv.h。
 *
 * 文档：D12-LOAD-CAPS
 */

#include "d3d12_caps.h"
#include "d3d12_caps_priv.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "d3d12_arch.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_dxil_bindings.h"
#include "d3d12_log.h"
#include "d3d12_tile_rules.h"
#include "d3d12_video_caps.h"

/* 单测用：1006 的平铺资源判定层级。负数表示按 d3d12_tile_tier_verdict 的判定；
 * 0～3 替换判定的层级（开关的截断与"不报层级 3"仍仍然生效）。驱动代码不改这一项。 */
static int caps_test_tiled_judged = -1;

void
d3d12_caps_set_test_tiled_judged(int tier)
{
   caps_test_tiled_judged = tier;
}

/* Mali 是分块延迟渲染。 */
static HRESULT
caps_architecture_info(const struct d3d12_caps_switch_state *sw,
                       const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                       size_t summary_size)
{
   D3D12DDI_ARCHITECTURE_INFO_DATA *data;

   (void)sw;
   memset(pCaps->pData, 0, pCaps->DataSize);
   data = (D3D12DDI_ARCHITECTURE_INFO_DATA *)pCaps->pData;
   data->TileBasedDeferredRenderer = TRUE;
   snprintf(summary, summary_size, "TileBasedDeferredRenderer=TRUE");
   return S_OK;
}

/* 1006 的 WriteBufferImmediateQueueFlags：哪些队列类型的命令列表可以录立即写入。
 * 3D、COMPUTE、COPY 三类恒报（commands/buffer-copy/）。三类视频列表的
 * pfnWriteBufferImmediate 在视频表里恒装（d3d12_video_area.c），某一类视频报不报
 * 这一位取该类的"已实现"生效值（d3d12_video_caps_implemented，即
 * d3d12_video_rules.h 的 D3D12_VIDEO_IMPLEMENTED_* 常量）。位的取值见
 * [SDK: um/d3d12umddi.h]。运行时把这组 DDI 队列位换成
 * D3D12_COMMAND_LIST_SUPPORT_FLAGS，经 D3D12_FEATURE_D3D12_OPTIONS3 的
 * WriteBufferImmediateSupportFlags 交给应用：两边视频三位同值（0x10、0x20、0x40），
 * 3D、COMPUTE、COPY 三位换成 DIRECT 加 BUNDLE、COMPUTE、COPY（DDI 0x7 在应用一侧
 * 读作 0xf，开发板实测）。只按常量、不按适配器的视频事实：能力回答发生在适配器
 * 上，视频事实与三类判定按设备取。解码与编码两类没有能力时该类队列建不成
 * （d3d12_queue.c 的 pfnCreateCommandQueue 按视频事实与三类判定拒绝），多报这一位
 * 不改变任何调用的结果；处理队列的创建不经这项核对，处理一类按常量报出时，处理
 * 列表的立即写入由视频表的 pfnWriteBufferImmediate 执行。不报某一类时写一行原因
 * （每类只写第一次）。 */
static D3D12DDI_COMMAND_QUEUE_FLAGS
caps_wbi_queue_flags(void)
{
   static const struct {
      enum d3d12_video_class which;
      D3D12DDI_COMMAND_QUEUE_FLAGS flag;
      const char *key;
      const char *name;
      const char *constant;
   } video[] = {
      { D3D12_VIDEO_CLASS_DECODE, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
        "1006 wbi video decode", "VIDEO_DECODE (0x10)",
        "D3D12_VIDEO_IMPLEMENTED_DECODE" },
      { D3D12_VIDEO_CLASS_PROCESS,
        D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS,
        "1006 wbi video process", "VIDEO_PROCESS (0x20)",
        "D3D12_VIDEO_IMPLEMENTED_PROCESS" },
      { D3D12_VIDEO_CLASS_ENCODE, D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
        "1006 wbi video encode", "VIDEO_ENCODE (0x40)",
        "D3D12_VIDEO_IMPLEMENTED_ENCODE" },
   };
   unsigned flags = D3D12DDI_COMMAND_QUEUE_FLAG_3D |
                    D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE |
                    D3D12DDI_COMMAND_QUEUE_FLAG_COPY;
   unsigned i;

   for (i = 0; i < sizeof(video) / sizeof(video[0]); i++) {
      if (d3d12_video_caps_implemented(video[i].which)) {
         flags |= (unsigned)video[i].flag;
      } else {
         D3D12_LOG_ONCE(video[i].key,
                        "pfnGetCaps: Type=1006 WriteBufferImmediateQueueFlags "
                        "lacks %s: %s=0, this video class is not "
                        "implemented",
                        video[i].name, video[i].constant);
      }
   }
   return (D3D12DDI_COMMAND_QUEUE_FLAGS)flags;
}

/* 1006：资源绑定层级按纯函数判定（caps_bind_tier，规则在 d3d12_caps_rules.h 的
 * d3d12_caps_bind_tier）、资源堆层级 2。层级 2 的绑定把每阶段的描述符上限从
 * 层级 1 的固定个数（14 个 CBV、128 个 SRV、64 个 UAV、16 个采样器）改为整个
 * 堆（`[网页: https://learn.microsoft.com/en-us/windows/desktop/direct3d12/hardware-support]`），
 * 本驱动的堆下标映射正按整个堆取；层级 2 同时允许 SRV 与采样器堆里由根签名覆盖
 * 的项不被填写（只有 CBV 与 UAV 堆仍要求全部填写），着色器读到这些位置要得 0，
 * 由内部设备的 nullDescriptor 特性打开后的描述符降低保证（PanVK 的
 * `robust_descriptors` 取 `dev->vk.enabled_features.nullDescriptor`）。层级 3
 * 另外要求功能等级 11_1 与描述符索引的一组特性、三项每阶段上限；本驱动缺省等级
 * 上限是 11_0（逐项判定的最高档可到 11_1，RK_D3D12_LEVEL 与两处
 * rk_d3d12_fl11_off.txt 只向下压），11_1 的等级门槛因此不满足、回答 2，并写一行
 * 停在哪一条的原因（`hardware-support.md` 的层级表与 ResourceBinding.md 的层级 3
 * 一行）。
 * 资源堆层级 2：同一个堆可以混放缓冲与两类纹理（放置按资源的类别核对，见
 * rk3588gpu-win/docs/d3d12/textures/placed-aliasing/design.md）。
 * 时间戳查询已实现（commands/timestamp-queries/），含
 * CopyQueueTimestampQueriesSupported 字段的版本（0031 及以后）按驱动等级回答：
 * 11_0 报真；核心级与普通级报假，因为运行时在这两个等级的设备上不让建
 * COPY_QUEUE_TIMESTAMP 堆（d3d12_caps_copy_queue_timestamp_for_level），报假时
 * 写一行原因；
 * 立即写入已实现（commands/buffer-copy/ 与 video/d3d12-video/aux-commands/），
 * 含 WriteBufferImmediateQueueFlags 字段的版本（0032 及以后）按 DataSize 报 3D、
 * COMPUTE、COPY 三位，另按三类视频的"已实现"生效值报 VIDEO_DECODE（0x10）、
 * VIDEO_PROCESS（0x20）、VIDEO_ENCODE（0x40），见 caps_wbi_queue_flags；其余为
 * 不支持、0 或假。各版结构都在开头有前两个字段（上面的断言核对位移），两个
 * 字段的位移见 D3D12_CAPS_ASSERT_CQT_LAYOUT 与 D3D12_CAPS_ASSERT_WBI_FLAGS_LAYOUT
 * 两组断言。
 * 可编程采样位置：含 ProgrammableSamplePositionsTier 字段的版本（0027 及以后，
 * 各版在同一位移，单测逐版核对）显式写层级 0（NOT_SUPPORTED），并写一行原因。
 * Mali 帧缓冲描述符里的采样位置表不决定光栅化的取点（开发板实测：按表改位置后
 * 4、8、16 倍采样的覆盖数都不变），报层级 1 会让应用设的采样位置被忽略。这是
 * Mali 硬件的性质，不随 GPU 架构号变化，所以不按适配器分支。层级 0 时运行时不
 * 调用 SetSamplePositions 与 ResolveSubresourceRegion（规范：层级低于 1 时调用二者
 * 移除设备，[参考: ext-src/DirectX-Specs/d3d/ProgrammableSamplePositions.md:595]）。
 * 层级取自 caps_programmable_sample_positions_tier，采样器反馈层级的判定用同一个
 * 值。
 * 增强屏障已实现（模块文档 cmd-12x/enhanced-barriers/，命令列表表下标 68 的
 * pfnBarrier 已装表）：含 EnhancedBarriersSupported 字段的版本（本表只收到 _0089
 * 这一版，字段在末尾，位移等于前一版的大小）报真；较小的 DataSize 不写这个字段，
 * 结构之后的字节不动。报真之后运行时把应用的全部传统屏障换成增强屏障交给
 * pfnBarrier，传统屏障 DDI 不再被调用
 * （[参考: ext-src/DirectX-Specs/d3d/D3D12EnhancedBarriers.md:547]），第一次回答
 * 时写一行说明。
 * 采样器反馈层级：含 SamplerFeedbackTier 字段的版本（_0073 及以后，字段在 96 字节
 * 处）按 caps_sampler_feedback_from 回答 0.9（90）或 0，与 1070 的同一判定、同一个
 * 值；报 0 时写一行原因。较早的版本（_0025 等）没有这一项，不写。
 * 跨节点共享：本驱动只有一个节点（`NodeCount=1`），CrossNodeSharingTier 显式写
 * NOT_SUPPORTED（0，[SDK: um/d3d12umddi.h]）。清零之后这一项本来就是 0，
 * 显式写并写一行原因，使开发板上的日志能按"驱动答了 0"读，不必对照"驱动没写这
 * 一项"的可能；摘要里也写出这一项。
 * 视口号与层号在任意着色器里输出（
 * VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation）按
 * 适配器的硬件事实回答：架构号 10 且 PanVK 的几何着色器开关打开时报真，与 PanVK
 * 报 shaderOutputViewportIndex 与 shaderOutputLayer 的判据相同（panvk_gs_enabled_init
 * 读 RK_VK_GS，panvk_lvout_caps 按架构号与开关置三项）。报假时按依据写一行原因；
 * 报真时写一行说明，写出 GPU 号、架构号与 PanVK 在同一状态下报出的三项。建设备
 * 之后 d3d12_device.c 按设备上的 gfx_caps 两项核对一次，不同时写一行原因。
 * 逻辑运算（OutputMergerLogicOp）按适配器回答：架构号 10 报真（PanVK 的 v10 物理
 * 设备报 logicOp，内部设备按它启用同名特性），没有硬件事实或其它架构报假，两种
 * 依据各写一行原因，报真时写一行说明。它不受几何着色器开关影响。建设备之后
 * d3d12_device.c 按设备的 gfx_caps.logic_op 核对一次。
 * 两个层级：
 * - RenderPassTier（0053 版起）与扩展特性 10 取同一个判定
 *   （d3d12_caps_render_pass_supported）：RK_D3D12_RPASS 为 "0" 时报 0 并写一行
 *   原因（开关名与取值），否则报 1。运行时核对"填了表类型 20 的驱动至少报层级 1、
 *   没填表的驱动只报层级 0"，两处结论不同时建设备失败。
 * - ViewInstancingTier（0033 版起）按架构号 10、RK_VK_GS 与报出的最高着色器模型
 *   判定（d3d12_caps_rules.h 的 d3d12_caps_view_instancing_for_adapter）：三项都
 *   成立时报 1 并写一行说明，否则报 0 并按不满足的条件写一行原因。建设备之后
 *   d3d12_device.c 按设备的 gfx_caps 三项核对一次。
 * - TiledResourcesTier 按 d3d12_tile_rules.h 的 d3d12_tile_tier_verdict 判定（层级 1
 *   与层级 2 的条件与次序写在那里），输入由 d3d12_caps_tiled_tier_inputs 给出；
 *   开关 RK_D3D12_TILED_TIER 只向下截断（未设与 "3" 不截断，"0"、"1"、"2" 截到
 *   对应一档，其余取值按 0 并写一行原因）。第一次回答写一行：回答的层级、判定
 *   的层级、开关取值、层级 1 与层级 2 各自不满足的那一条，以及层级 2 全部不满足
 *   的条件名；去重键带上这些取值，原因不同时各写一次。回答再与层级 2 取小，不报
 *   层级 3：层级 3 的三维块形状在 Mali 的布局里凑不齐整 4 KiB 页，判定达到 2 时
 *   第一次回答写一行原因。
 *   SRVOnlyTiledResourceTier3 在含该字段的版本（0052 及以后）写假。保留资源一侧
 *   （d3d12_reserved.c 的 d3d12_reserved_tiled_tier）按同一判定取层级。
 * 各版结构按后一版追加字段的方式扩展，只有含该字段的版本才写字段与写进摘要。 */

/* 四个块入口是否都已装表：按各区的装表函数填一份临时表，看这四项与建保留资源的
 * pfnCreateHeapAndResource（装表函数只做赋值，不读状态、不写日志）。结果不随运行
 * 变化，算一次后存下；两个线程同时第一次算时各算一次、写同一个值。 */
static bool
caps_tiled_entries_installed(void)
{
   static volatile LONG cached; /* 0 未算，1 否，2 是 */
   LONG v = InterlockedCompareExchange(&cached, 0, 0);
   D3D12DDI_DEVICE_FUNCS_CORE_0109 core;
   D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 list;
   D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue;
   struct d3d12_ddi_tables tables;
   bool ok;

   if (v != 0)
      return v == 2;
   memset(&core, 0, sizeof(core));
   memset(&list, 0, sizeof(list));
   memset(&queue, 0, sizeof(queue));
   memset(&tables, 0, sizeof(tables));
   tables.device_core = &core;
   tables.command_list = &list;
   tables.command_queue = &queue;
   d3d12_ddi_area_memory(&tables);
   d3d12_ddi_area_textures(&tables);
   d3d12_ddi_area_command_lists(&tables);
   d3d12_ddi_area_queues(&tables);
   ok = core.pfnCreateHeapAndResource != NULL &&
        core.pfnGetMipPacking != NULL &&
        queue.pfnUpdateTileMappings != NULL &&
        queue.pfnCopyTileMappings != NULL && list.pfnCopyTiles != NULL;
   InterlockedExchange(&cached, ok ? 2 : 1);
   return ok;
}

/* 原始与结构化缓冲的带状态读能不能译出。翻译库在两种取址方式上都没有稀疏反馈
 * （dxil-spirv 的 opcodes/dxil/dxil_buffer.cpp："Cannot use SSBOs and sparse
 * feedback"、"Cannot use BDA and sparse feedback"）：
 * - 描述符堆里的原始与结构化缓冲按 d3d12_dxil_bindings_heap_descriptor_type 取
 *   描述符类型，SRV 与 UAV 两类都是 SSBO 时译不出；
 * - 根描述符上的缓冲一律映射成缓冲设备地址（d3d12_dxil_bindings.h 开头的映射
 *   规则），译不出。
 * 两处的映射改了之后只改这里的输入。 */
static bool
caps_tiled_buffer_feedback(void)
{
   static const unsigned classes[] = { DXIL_SPV_RESOURCE_CLASS_SRV,
                                       DXIL_SPV_RESOURCE_CLASS_UAV };
   static const unsigned kinds[] = { DXIL_SPV_RESOURCE_KIND_RAW_BUFFER,
                                     DXIL_SPV_RESOURCE_KIND_STRUCTURED_BUFFER };
   /* 根描述符走缓冲设备地址，没有按类别取的映射函数，取值随映射规则写在这里。 */
   const bool root_descriptor_bda = true;
   bool heap_ssbo = false;
   unsigned c, k;

   for (c = 0; c < D3D12_CAPS_N_ELEMENTS(classes); c++) {
      for (k = 0; k < D3D12_CAPS_N_ELEMENTS(kinds); k++) {
         if (d3d12_dxil_bindings_heap_descriptor_type(classes[c], kinds[k]) ==
             DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO)
            heap_ssbo = true;
      }
   }
   return !heap_ssbo && !root_descriptor_bda;
}

void
d3d12_caps_tiled_tier_inputs(const struct d3d12_caps_switch_state *sw,
                             struct d3d12_tile_tier_inputs *out)
{
   struct d3d12_tile_sparse_report report;
   char sparse_text[32];
   char tier_text[32];
   bool known;

   memset(out, 0, sizeof(*out));
   out->entries = caps_tiled_entries_installed();
   /* 驻留表（d3d12_tile_residency.c）随保留资源建立，视图的辅助数组写驻留表地址，
    * 每次 pfnExecuteCommandLists 之后按层级清可写资源的零页
    * （d3d12_reserved_zero_pages_clear）：这三项都编进了本驱动。 */
   out->residency_table = true;
   /* 着色器降级：前端的 d3d12_nir_lower_tiled 把带状态返回的读与逐采样钳制改写
    * 成查驻留表与钳制 LOD，建设备时登记到内部逻辑设备
    * （d3d12_shader_panvk.c 的 d3d12_panvk_binding_layouts_create 调
    * panvk_d3d12_shader_nir_lowering_register，登记失败时建设备失败），编译接入
    * 因此放行 SparseResidency 与 MinLod：编进了本驱动。 */
   out->shader_lowering = true;
   out->buffer_feedback = caps_tiled_buffer_feedback();
   out->switch_cap = d3d12_tile_tier_switch_cap(
      d3d12_caps_read_env("RK_D3D12_TILED_TIER", tier_text, sizeof(tier_text)),
      &known);
   if (sw == NULL)
      return;

   out->level_11_1 = (unsigned)sw->level >= (unsigned)D3D12_CAPS_LEVEL_11_1;
   if (sw->hw.valid &&
       d3d12_tile_sparse_report_for_arch(
          d3d12_arch_from_gpu_id(sw->hw.gpu_id),
          d3d12_caps_read_env("RK_VK_SPARSE", sparse_text, sizeof(sparse_text)),
          &report)) {
      out->features_known = true;
      out->sparse_binding = report.sparse_binding;
      out->sparse_residency_buffer = report.sparse_residency_buffer;
      out->sparse_residency_image_2d = report.sparse_residency_image_2d;
      out->residency_standard_2d_block_shape =
         report.residency_standard_2d_block_shape;
      out->filter_minmax = report.filter_minmax_single_component_formats;
      d3d12_tile_tier_mip_tail_bounds(report.residency_aligned_mip_size,
                                      out->mip_tails);
   }
}

/* 1006 的 TiledResourcesTier。write_log 为 0 时（逐项判定在打开适配器时取这个值）
 * 不写日志，原因行留给 1006 的回答路径按最终等级写。 */
D3D12DDI_TILED_RESOURCES_TIER
d3d12_caps_tiled_resources_tier(const struct d3d12_caps_switch_state *sw,
                          int write_log)
{
   struct d3d12_tile_tier_inputs in;
   struct d3d12_tile_tier_result res;
   char text[64];
   char key[96];
   char names[192];
   char mip[160] = "";
   const char *val;
   bool known;
   size_t used = 0;
   unsigned i;

   d3d12_caps_tiled_tier_inputs(sw, &in);
   d3d12_tile_tier_verdict(&in, &res);
   if (caps_test_tiled_judged >= 0) {
      res.judged = (unsigned)caps_test_tiled_judged;
      res.reported =
         res.judged < in.switch_cap ? res.judged : in.switch_cap;
   }
   /* 不报层级 3（三维平铺，原因见下面的三维原因行）：回答取判定与层级 2 的小者。
    * 现行判定最高给出 2，这一步保证判定规则以后加上层级 3 时回答仍不超过 2。 */
   if (res.reported > (unsigned)D3D12DDI_TILED_RESOURCES_TIER_2)
      res.reported = (unsigned)D3D12DDI_TILED_RESOURCES_TIER_2;
   if (!write_log)
      return (D3D12DDI_TILED_RESOURCES_TIER)res.reported;

   val = d3d12_caps_read_env("RK_D3D12_TILED_TIER", text, sizeof(text));
   (void)d3d12_tile_tier_switch_cap(val, &known);
   if (!known) {
      D3D12_LOG_ONCE("tiled tier value",
                     "caps switch: RK_D3D12_TILED_TIER=\"%s\": unknown "
                     "value, use 0 (accepted: 0, 1, 2, 3)",
                     val);
   }

   names[0] = '\0';
   for (i = (unsigned)D3D12_TILE_TIER_NO_TIER1;
        i < (unsigned)D3D12_TILE_TIER_COND_COUNT; i++) {
      int n;

      if ((res.tier2_mask & (1u << i)) == 0u || used >= sizeof(names))
         continue;
      n = snprintf(names + used, sizeof(names) - used, "%s%s",
                   used != 0 ? ", " : "",
                   d3d12_tile_tier_cond_name((enum d3d12_tile_tier_cond)i));
      if (n > 0)
         used += (size_t)n;
   }
   if (res.mip_case >= 0) {
      const struct d3d12_tile_tier_mip_case *c =
         &d3d12_tile_tier_mip_cases()[res.mip_case];

      snprintf(mip, sizeof(mip),
               "; mip tail case %s (%ux%u format %u MipLevels=%u): backend "
               "tail starts at %slevel %u, tier 2 packs from level %u",
               c->name, c->width, c->height, (unsigned)c->format, c->mips,
               res.mip_tail_bound ? "or before " : "", res.mip_tail_lod,
               res.mip_rule_lod);
   }

   snprintf(key, sizeof(key), "1006 tiled tier r%u j%u cap%u t1=%d t2=0x%x m%d",
            res.reported, res.judged, in.switch_cap, (int)res.tier1_unmet,
            (unsigned)res.tier2_mask, res.mip_case);
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps: Type=1006 TiledResourcesTier=%u (judged %u, "
                  "RK_D3D12_TILED_TIER=%s): tier 1: %s; tier 2: %s "
                  "(unmet: %s)%s",
                  res.reported, res.judged, val != NULL ? val : "unset",
                  d3d12_tile_tier_cond_text(res.tier1_unmet),
                  d3d12_tile_tier_cond_text(res.tier2_unmet),
                  names[0] != '\0' ? names : "none", mip);

   /* 判定达到 2 时写一行原因：层级 3 要求三维平铺的标准块形状（32 位格式的块是
    * 32x32x16 纹素、64 KiB），而 Mali 的 u-interleaved 与 interleaved 64k 两种
    * 布局把这样的块拆成 2 KiB 的段，块在资源布局里的每一段不能单独映射到堆里的
    * 一个 64 KiB 块（堆的块按 4 KiB GPU 页对齐）。运行时在层级 2 下不请求三维
    * 平铺，报 2 即可。 */
   if (res.judged >= 2u) {
      D3D12_LOG_ONCE("1006 tiled resources tier 3d",
                     "pfnGetCaps: Type=1006 TiledResourcesTier=%u: volume "
                     "tiled resources need the standard 3D tile shapes; Mali "
                     "v10 layouts split a 32 bpp 32x32x16 tile into 2 KiB "
                     "pieces, below the 4 KiB GPU page (the judged tier is %u)",
                     res.reported, res.judged);
   }

   return (D3D12DDI_TILED_RESOURCES_TIER)res.reported;
}

/* 本适配器报的可编程采样位置层级。1006 的 ProgrammableSamplePositionsTier 与
 * 采样器反馈层级的判定都取这里，两处不另写常量。Mali 光栅化不按采样位置表取点，
 * 层级 1 做不到，因此是 NOT_SUPPORTED（理由见 caps_d3d12_options 之前的说明）。 */
static D3D12DDI_PROGRAMMABLE_SAMPLE_POSITIONS_TIER
caps_programmable_sample_positions_tier(void)
{
   return D3D12DDI_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_NOT_SUPPORTED;
}

/* 采样器反馈的层级。判定次序：
 * 1. 后端不报 shaderInt64：报 0。反馈纹理的写入是一次 64 位图像原子，缺这一项
 *    写不进；原因写成 "64-bit integer shader support is missing"。
 * 2. 报出的最高着色器模型低于 6.5：报 0。D3D12 运行时对 1006 的这一项有这条
 *    核对（d3d12_sm_rules.h 的 d3d12_sm_runtime_reject："Drivers that support
 *    sampler feedback tier 1.0 must expose shader model 6.5."），低于 6.5 时报
 *    非 0 会在建设备时被以 0x887A0020 移除。
 * 3. 可编程采样位置层级低于 1：报 0。运行时建设备时按驱动在 1006 报的这一层级
 *    改写命令列表表：层级为 0 时把 pfnResourceResolveSubresourceRegion（下标 54）
 *    换成运行时自己的桩，应用一调用 ResolveSubresourceRegion，桩就以 E_FAIL 把
 *    命令列表置为出错，不调用驱动；不区分解析方式，方式 4、5 的转码同样被拦下
 *    （开发板上的 D3D12Core.dll 反汇编，NDXGI::CDevice::OverrideDriverDDIs）。
 *    转码是应用读写反馈图的唯一途径
 *    [参考: ext-src/DirectX-Specs/d3d/SamplerFeedback.md:500-503]，转码被拦下时
 *    报 0.9 等于报出应用用不了的能力。层级变为 1 时这一条自动不再成立。
 * 4. 都满足时报 0.9（90）：反馈纹理的写入路径（64 位图像原子按纹素地址加
 *    64 位全局原子）无条件编进本驱动，层级 0.9 的两种寻址模式（WRAP、CLAMP）
 *    与四种写入方法都已实现；层级 1.0 要求的其余寻址模式尚未实现。
 * 两个调用方各按自己的类型号写原因行（caps_sampler_feedback_reason）。 */
static struct d3d12_caps_sfb_result
caps_sampler_feedback_from(const struct d3d12_sm_inputs *in,
                           D3D12DDI_SHADER_MODEL highest,
                           D3D12DDI_PROGRAMMABLE_SAMPLE_POSITIONS_TIER psp_tier)
{
   struct d3d12_caps_sfb_result res;

   res.tier = 0;
   res.shader_model = (unsigned)highest;
   res.psp_tier = (unsigned)psp_tier;
   if (!in->shader_int64)
      res.basis = D3D12_CAPS_SFB_NO_INT64;
   else if (highest < D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071)
      res.basis = D3D12_CAPS_SFB_SM_LOW;
   else if (psp_tier < D3D12DDI_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_1)
      res.basis = D3D12_CAPS_SFB_NO_REGION_RESOLVE;
   else {
      res.basis = D3D12_CAPS_SFB_SUPPORTED;
      res.tier = (unsigned)D3D12DDI_SAMPLER_FEEDBACK_TIER_0_9;
   }
   return res;
}

/* 1070 一侧的判定：先按适配器的表值算报出的最高着色器模型，再走上面的次序。 */
struct d3d12_caps_sfb_result
d3d12_caps_sampler_feedback_tier(const struct d3d12_caps_switch_state *sw)
{
   struct d3d12_sm_inputs in;
   const char *unmet;
   int by_switch;
   int by_ddi;
   const D3D12DDI_SHADER_MODEL highest =
      d3d12_caps_reported_shader_model(sw, &in, &unmet, &by_switch, &by_ddi, 1);

   return caps_sampler_feedback_from(&in, highest,
                                     caps_programmable_sample_positions_tier());
}

/* 采样器反馈报 0 的原因行。type 是本次查询的类型号（1070 或 1006）；两条判定各
 * 写一句，同一类型同一原因只写第一次。 */
void
d3d12_caps_sampler_feedback_reason(unsigned type,
                             const struct d3d12_caps_sfb_result *res)
{
   char key[D3D12_TYPE_KEY_LEN];

   switch (res->basis) {
   case D3D12_CAPS_SFB_NO_INT64:
      d3d12_type_key_format(key, sizeof(key), (unsigned long)type,
                            ":sfb-int64");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps: Type=%u SamplerFeedbackTier=0 "
                     "(NOT_SUPPORTED): 64-bit integer shader support is "
                     "missing (shaderInt64 is not reported: the adapter "
                     "private info carries no GPU id, or the GPU table does "
                     "not report it): the feedback texture write is one "
                     "64-bit image atomic",
                     type);
      break;
   case D3D12_CAPS_SFB_SM_LOW:
      d3d12_type_key_format(key, sizeof(key), (unsigned long)type, ":sfb-sm");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps: Type=%u SamplerFeedbackTier=0 "
                     "(NOT_SUPPORTED): the reported shader model %s is below "
                     "6.5, the D3D12 runtime requires shader model 6.5 for a "
                     "sampler feedback tier above 0",
                     type,
                     d3d12_sm_rules_model_name_dotted(
                        (D3D12DDI_SHADER_MODEL)res->shader_model));
      break;
   case D3D12_CAPS_SFB_NO_REGION_RESOLVE:
      d3d12_type_key_format(key, sizeof(key), (unsigned long)type,
                            ":sfb-psp");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps: Type=%u SamplerFeedbackTier=0 "
                     "(NOT_SUPPORTED): the adapter reports "
                     "ProgrammableSamplePositionsTier=%u, the D3D12 runtime "
                     "removes the command list on ResolveSubresourceRegion "
                     "without calling the driver, and ResolveSubresourceRegion "
                     "is the only way to encode or decode a feedback map",
                     type, res->psp_tier);
      break;
   case D3D12_CAPS_SFB_SUPPORTED:
      break;
   }
}

static HRESULT
caps_d3d12_options(const struct d3d12_caps_switch_state *sw,
                   const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                   size_t summary_size)
{
   D3D12DDI_D3D12_OPTIONS_DATA_0003 *data;
   size_t cqt_offset =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0032,
               CopyQueueTimestampQueriesSupported);
   size_t wbi_offset =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0032, WriteBufferImmediateQueueFlags);
   size_t psp_offset =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0027, ProgrammableSamplePositionsTier);
   size_t vi_offset =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0033, ViewInstancingTier);
   size_t rp_offset =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0053, RenderPassTier);
   size_t rt_offset =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0054, RaytracingTier);
   size_t bgp_offset =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0062, BackgroundProcessingSupported);
   size_t sfb_offset =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0073, SamplerFeedbackTier);
   size_t srv_only_offset =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0052, SRVOnlyTiledResourceTier3);
   int has_cqt, has_wbi, has_psp, has_eb, has_vi, has_rp, has_bgp, has_db;
   int has_sfb, has_srv_only, has_rt;
   D3D12DDI_COMMAND_QUEUE_FLAGS wbi_flags = D3D12DDI_COMMAND_QUEUE_FLAG_NONE;
   char wbi_text[48] = "";
   char tier_text[64] = "";
   char tiled_text[32] = "";
   char rt_text[48] = "";
   const int cqt = d3d12_caps_copy_queue_timestamp_for_level(sw->level);
   const unsigned bind_tier = d3d12_caps_adapter_bind_tier(sw, 1);
   const int rp_tier = d3d12_caps_render_pass_supported(sw) ? 1 : 0;
   const D3D12DDI_TILED_RESOURCES_TIER tiled_tier =
      d3d12_caps_tiled_resources_tier(sw, 1);
   struct d3d12_caps_vp_rt_result vp_rt;
   struct d3d12_caps_logic_op_result logic_op;
   struct d3d12_caps_barycentrics_result bary;
   struct d3d12_caps_mesh_result mesh;
   D3D12DDI_SHADER_MODEL mesh_sm = D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011;
   char mesh_text[32] = "";
   int vi_tier = 0;
   int has_bary = 0;

   /* 两项视口与层号输出能力按适配器的硬件事实与 PanVK 的几何着色器开关回答，
    * 判据在 d3d12_caps_rules.h 的 d3d12_caps_vp_rt_index_for_adapter：架构号 10
    * 且 panvk_gs_enabled_init 读到的 RK_VK_GS 不为 "0" 时，PanVK 报
    * shaderOutputViewportIndex 与 shaderOutputLayer 为真（panvk_lvout_caps），
    * 这一位随之报真。能力回答发生在适配器上，回答时不一定建过设备，取不到设备
    * 上的 gfx_caps；建设备之后由 d3d12_device.c 核对设备一侧的实际能力。 */
   d3d12_caps_vp_rt_index_for_adapter(&sw->hw, d3d12_caps_gs_switch_on(),
                                      &vp_rt);
   /* 逻辑运算只看适配器的架构号（判据在 d3d12_caps_rules.h 的
    * d3d12_caps_logic_op_for_adapter）：PanVK 的 v10 物理设备报 logicOp。 */
   d3d12_caps_logic_op_for_adapter(&sw->hw, &logic_op);
   /* 重心坐标按适配器的硬件事实、PanVK 的几何着色器开关与报出的着色器模型回答
    * （判据在 d3d12_caps_rules.h 的 d3d12_caps_barycentrics_for_adapter）：
    * BarycentricsSupported 与 ViewInstancingTier 同一版引入，两者都在下面按
    * 报出的最高模型算。 */

   memset(&mesh, 0, sizeof(mesh));
   memset(pCaps->pData, 0, pCaps->DataSize);
   data = (D3D12DDI_D3D12_OPTIONS_DATA_0003 *)pCaps->pData;
   data->VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation =
      vp_rt.supported ? TRUE : FALSE;
   data->OutputMergerLogicOp = logic_op.supported ? TRUE : FALSE;
   if (!vp_rt.supported) {
      switch (vp_rt.basis) {
      case D3D12_CAPS_VP_RT_NO_HW:
         D3D12_LOG_ONCE(
            "1006 vp rt index no hw",
            "pfnGetCaps: Type=1006 "
            "VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation=FALSE: "
            "the adapter private info carries no GPU id (hw.valid=0), the GPU "
            "architecture is unknown, PanVK reports shaderOutputViewportIndex "
            "and shaderOutputLayer on arch 10 only");
         break;
      case D3D12_CAPS_VP_RT_ARCH:
         D3D12_LOG_ONCE(
            "1006 vp rt index arch",
            "pfnGetCaps: Type=1006 "
            "VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation=FALSE: "
            "GPU id 0x%08x is arch %u, PanVK reports shaderOutputViewportIndex "
            "and shaderOutputLayer on arch 10 only",
            (unsigned)sw->hw.gpu_id, vp_rt.arch);
         break;
      case D3D12_CAPS_VP_RT_GS_OFF:
         D3D12_LOG_ONCE(
            "1006 vp rt index gs off",
            "pfnGetCaps: Type=1006 "
            "VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation=FALSE: "
            "RK_VK_GS=0 turns off geometry shaders and the viewport and layer "
            "outputs in PanVK");
         break;
      case D3D12_CAPS_VP_RT_SUPPORTED:
         break;
      }
   } else {
      D3D12_LOG_ONCE(
         "1006 vp rt index supported",
         "pfnGetCaps: Type=1006 "
         "VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation=TRUE: "
         "GPU id 0x%08x is arch %u and RK_VK_GS is not \"0\", PanVK reports "
         "shaderOutputViewportIndex, shaderOutputLayer and "
         "VK_EXT_shader_viewport_index_layer in this state",
         (unsigned)sw->hw.gpu_id, vp_rt.arch);
   }

   /* 逻辑运算：架构号 10 报真并写一行说明，没有硬件事实与其它架构各写一行原因
    * （对象、字段、取值与原因），同一原因只写第一次。 */
   if (logic_op.supported) {
      D3D12_LOG_ONCE("1006 logic op supported",
                     "pfnGetCaps: Type=1006 OutputMergerLogicOp=TRUE: GPU id "
                     "0x%08x is arch %u, PanVK reports logicOp and the "
                     "internal device enables it; the blend translation maps "
                     "all 16 logic operations",
                     (unsigned)sw->hw.gpu_id, logic_op.arch);
   } else {
      switch (logic_op.basis) {
      case D3D12_CAPS_LOGIC_OP_NO_HW:
         D3D12_LOG_ONCE(
            "1006 logic op no hw",
            "pfnGetCaps: Type=1006 OutputMergerLogicOp=FALSE: the adapter "
            "private info carries no GPU id (hw.valid=0), the GPU architecture "
            "is unknown, PanVK reports logicOp on arch 10 only");
         break;
      case D3D12_CAPS_LOGIC_OP_ARCH:
         D3D12_LOG_ONCE("1006 logic op arch",
                        "pfnGetCaps: Type=1006 OutputMergerLogicOp=FALSE: GPU "
                        "id 0x%08x is arch %u, PanVK reports logicOp on arch "
                        "10 only",
                        (unsigned)sw->hw.gpu_id, logic_op.arch);
         break;
      case D3D12_CAPS_LOGIC_OP_SUPPORTED:
         break;
      }
   }

   /* 重心坐标的写入在下面按报出的最高着色器模型算（BarycentricsSupported 与
    * ViewInstancingTier 同一版引入）。 */
   has_vi = pCaps->DataSize >= vi_offset + sizeof(D3D12DDI_VIEW_INSTANCING_TIER);
   /* 采样器反馈层级由 _0073 版在 96 字节处追加，字段是 4 字节的
    * D3D12DDI_SAMPLER_FEEDBACK_TIER。 */
   has_sfb =
      pCaps->DataSize >= sfb_offset + sizeof(D3D12DDI_SAMPLER_FEEDBACK_TIER);
   if (has_vi || has_sfb) {
      /* 两项都按报出的最高着色器模型判（含 RK_D3D12_SM_MAX 的诊断截断，与 1012
       * 的列表同一档）。caps_reported_shader_model 的截断行按"只写一次"计数，
       * 与 1004、1012 共用；同一回答里只算一次。不含这两项的版本不算这一档。 */
      struct d3d12_sm_inputs sm_in;
      const char *sm_unmet;
      int sm_by_switch;
      int sm_by_ddi;
      const D3D12DDI_SHADER_MODEL shader_model =
         d3d12_caps_reported_shader_model(sw, &sm_in, &sm_unmet, &sm_by_switch,
                                    &sm_by_ddi, 1);

      /* 重心坐标：BarycentricsSupported 与 ViewInstancingTier 同一版（_0033）引入，
       * _0025 版及更早的结构没有这一项，写入按 DataSize 判。为真时写一行说明，
       * 为假时按依据写一行原因（GPU 号、架构号与 RK_VK_GS 的取值），同一原因只写
       * 第一次。判据与视图实例化同一写法，另要报出的最高着色器模型不低于 6.1。 */
      has_bary = pCaps->DataSize >=
                 offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0033,
                          BarycentricsSupported) + sizeof(BOOL);
      if (has_bary) {
         d3d12_caps_barycentrics_for_adapter(&sw->hw,
                                             d3d12_caps_gs_switch_on(),
                                             (unsigned)shader_model, &bary);
         ((D3D12DDI_D3D12_OPTIONS_DATA_0033 *)data)->BarycentricsSupported =
            bary.supported ? TRUE : FALSE;
         if (bary.supported) {
            D3D12_LOG_ONCE(
               "1006 barycentrics supported",
               "pfnGetCaps: Type=1006 BarycentricsSupported=TRUE: GPU id "
               "0x%08x is arch %u, RK_VK_GS is not \"0\" and the reported "
               "shader model is at least 6.1, PanVK reports "
               "VK_KHR_fragment_shader_barycentric and the internal device "
               "enables fragmentShaderBarycentric; barycentrics are computed "
               "through the geometry chain",
               (unsigned)sw->hw.gpu_id, bary.arch);
         } else {
            switch (bary.basis) {
            case D3D12_CAPS_BARYCENTRICS_NO_HW:
               D3D12_LOG_ONCE(
                  "1006 barycentrics no hw",
                  "pfnGetCaps: Type=1006 BarycentricsSupported=FALSE: the "
                  "adapter private info carries no GPU id (hw.valid=0), the GPU "
                  "architecture is unknown, PanVK reports barycentrics on arch "
                  "10, 12 and 13 with geometry shaders on");
               break;
            case D3D12_CAPS_BARYCENTRICS_ARCH:
               D3D12_LOG_ONCE(
                  "1006 barycentrics arch",
                  "pfnGetCaps: Type=1006 BarycentricsSupported=FALSE: GPU id "
                  "0x%08x is arch %u, PanVK reports barycentrics on arch 10, 12 "
                  "and 13 only",
                  (unsigned)sw->hw.gpu_id, bary.arch);
               break;
            case D3D12_CAPS_BARYCENTRICS_GS_OFF:
               D3D12_LOG_ONCE(
                  "1006 barycentrics gs off",
                  "pfnGetCaps: Type=1006 BarycentricsSupported=FALSE: "
                  "RK_VK_GS=0 turns off geometry shaders and with them the "
                  "barycentric emulation in PanVK");
               break;
            case D3D12_CAPS_BARYCENTRICS_SM_LOW:
               D3D12_LOG_ONCE(
                  "1006 barycentrics shader model",
                  "pfnGetCaps: Type=1006 BarycentricsSupported=FALSE: the "
                  "reported shader model %s is below 6.1, barycentrics need "
                  "shader model 6.1",
                  d3d12_sm_rules_model_name_dotted(shader_model));
               break;
            case D3D12_CAPS_BARYCENTRICS_SUPPORTED:
               break;
            }
         }
      }

      if (has_vi) {
         struct d3d12_caps_vi_result vi;

         d3d12_caps_view_instancing_for_adapter(&sw->hw,
                                                d3d12_caps_gs_switch_on(),
                                                (unsigned)shader_model, &vi);
         vi_tier = vi.tier;
         ((D3D12DDI_D3D12_OPTIONS_DATA_0033 *)data)->ViewInstancingTier =
            vi.tier ? D3D12DDI_VIEW_INSTANCING_TIER_1
                    : D3D12DDI_VIEW_INSTANCING_TIER_NOT_SUPPORTED;
         if (vi.tier) {
            D3D12_LOG_ONCE(
               "1006 view instancing tier",
               "pfnGetCaps: Type=1006 ViewInstancingTier=1: GPU id 0x%08x is "
               "arch %u, RK_VK_GS is not \"0\" and the reported shader model "
               "is at least 6.1, the runtime may hand view instancing "
               "pipelines and multi-view render passes to this driver",
               (unsigned)sw->hw.gpu_id, vi.arch);
         } else {
            switch (vi.basis) {
            case D3D12_CAPS_VI_NO_HW:
               D3D12_LOG_ONCE("1006 view instancing no hw",
                              "pfnGetCaps: Type=1006 ViewInstancingTier=0: the "
                              "adapter private info carries no GPU id "
                              "(hw.valid=0), the GPU architecture is unknown "
                              "and the viewport output cannot be checked");
               break;
            case D3D12_CAPS_VI_ARCH:
               D3D12_LOG_ONCE("1006 view instancing arch",
                              "pfnGetCaps: Type=1006 ViewInstancingTier=0: GPU "
                              "id 0x%08x is arch %u, PanVK reports "
                              "shaderOutputViewportIndex on arch 10 only",
                              (unsigned)sw->hw.gpu_id, vi.arch);
               break;
            case D3D12_CAPS_VI_GS_OFF:
               D3D12_LOG_ONCE("1006 view instancing gs off",
                              "pfnGetCaps: Type=1006 ViewInstancingTier=0: "
                              "RK_VK_GS=0 turns off geometry shaders and the "
                              "viewport output in PanVK");
               break;
            case D3D12_CAPS_VI_SM_LOW:
               D3D12_LOG_ONCE("1006 view instancing shader model",
                              "pfnGetCaps: Type=1006 ViewInstancingTier=0: the "
                              "reported shader model %s is below 6.1, the "
                              "viewport output needs shader model 6.1",
                              d3d12_sm_rules_model_name_dotted(
                                 (D3D12DDI_SHADER_MODEL)shader_model));
               break;
            case D3D12_CAPS_VI_SUPPORTED:
               break;
            }
         }
      }
      if (has_sfb) {
         struct d3d12_caps_sfb_result sfb =
            caps_sampler_feedback_from(
               &sm_in, shader_model, caps_programmable_sample_positions_tier());

         ((D3D12DDI_D3D12_OPTIONS_DATA_0073 *)data)->SamplerFeedbackTier =
            (D3D12DDI_SAMPLER_FEEDBACK_TIER)sfb.tier;
         if (sfb.tier == 0)
            d3d12_caps_sampler_feedback_reason((unsigned)pCaps->Type, &sfb);
         /* 网格层级与采样器反馈层级同一版（_0073）引入，按同一档着色器模型判。 */
         mesh_sm = shader_model;
         d3d12_caps_mesh_answer(sw, shader_model, &mesh);
      }
   }
   /* 网格能力位（判定见 d3d12_caps_rules.h 的 d3d12_caps_mesh_for_adapter）：
    * MeshShaderTier 在 _0073 版起的 92 字节处；全范围层号在 _0081 版起；每图元的
    * 着色速率在 _0083 版起，本驱动不报可变速率着色，报假；网格图元统计是否含被
    * 剔除的图元在 _0086 版起。只写结构里有的字段。层级为 0 时按依据写一行原因。
    * 摘要只写层级：其余三项由层级决定（层级 1 时全范围层号与含剔除图元为真，
    * 每图元着色速率恒假），摘要缓冲留给其它字段。 */
   if (has_sfb) {
      ((D3D12DDI_D3D12_OPTIONS_DATA_0073 *)data)->MeshShaderTier =
         (D3D12DDI_MESH_SHADER_TIER)mesh.tier;
      if (mesh.tier == 0) {
         d3d12_caps_mesh_reason((unsigned)pCaps->Type, "MeshShaderTier", sw, &mesh,
                          mesh_sm);
      } else {
         D3D12_LOG_ONCE("1006 mesh shader tier",
                        "pfnGetCaps: Type=1006 MeshShaderTier=10 (TIER_1): GPU "
                        "id 0x%08x is arch %u, RK_VK_GS and RK_VK_MESH are not "
                        "\"0\" and the reported shader model is at least 6.5, "
                        "PanVK reports meshShader and taskShader and the "
                        "internal device enables both",
                        (unsigned)sw->hw.gpu_id, mesh.arch);
      }
      snprintf(mesh_text, sizeof(mesh_text), " MeshShaderTier=%u", mesh.tier);
   }
   if (pCaps->DataSize >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0081)) {
      ((D3D12DDI_D3D12_OPTIONS_DATA_0081 *)data)
         ->MeshShaderSupportsFullRangeRenderTargetArrayIndex =
         mesh.full_range_rtai ? TRUE : FALSE;
   }
   if (pCaps->DataSize >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0083)) {
      ((D3D12DDI_D3D12_OPTIONS_DATA_0083 *)data)
         ->MeshShaderPerPrimitiveShadingRateSupported = FALSE;
   }
   if (pCaps->DataSize >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0086)) {
      ((D3D12DDI_D3D12_OPTIONS_DATA_0086 *)data)
         ->MSPrimitivesPipelineStatisticIncludesCulledPrimitives =
         mesh.culled_primitives ? TRUE : FALSE;
   }
   has_rp = pCaps->DataSize >= rp_offset + sizeof(D3D12DDI_RENDER_PASS_TIER);
   if (has_rp) {
      ((D3D12DDI_D3D12_OPTIONS_DATA_0053 *)data)->RenderPassTier =
         rp_tier ? D3D12DDI_RENDER_PASS_TIER_1
                 : D3D12DDI_RENDER_PASS_TIER_NOT_SUPPORTED;
      if (!rp_tier) {
         D3D12_LOG_ONCE("1006 render pass tier",
                        "pfnGetCaps: Type=1006 RenderPassTier=0: "
                        "RK_D3D12_RPASS=\"0\" turns the render pass DDI off, "
                        "the runtime converts render passes into "
                        "OMSetRenderTargets and ordinary clears");
      }
   }
   snprintf(tier_text, sizeof(tier_text), "%s%s",
            has_rp ? (rp_tier ? " RenderPassTier=1" : " RenderPassTier=0") : "",
            has_vi ? (vi_tier ? " ViewInstancingTier=1"
                              : " ViewInstancingTier=0")
                   : "");
   /* 光线追踪层级：能不能报要看后端是否报告光追管线（PanVK 的光追开关 RK_VK_RT
    * 与架构号，见 d3d12_caps_rt_for_adapter）。后端报告时回答层级 1.2：层级 1.0、
    * 1.1 与 1.2 的内容都已实现，如实报出。后端不报告时一律回答 0，第一次回答写一行
    * 原因，写出是架构、RK_VK_RT 还是缺硬件事实。
    * 0054 版起有这一项（各版都在同一 4 字节位移，上面有编译期断言）。 */
   has_rt = pCaps->DataSize >= rt_offset + sizeof(D3D12DDI_RAYTRACING_TIER);
   if (has_rt) {
      struct d3d12_caps_rt_result rt_res;

      d3d12_caps_rt_for_adapter(&sw->hw, !sw->rt_pipeline_off, &rt_res);
      ((D3D12DDI_D3D12_OPTIONS_DATA_0054 *)data)->RaytracingTier =
         (D3D12DDI_RAYTRACING_TIER)rt_res.tier;
      if (rt_res.tier == D3D12_CAPS_RT_TIER_NOT_SUPPORTED) {
         const char *why;
         char detail[128];

         switch (rt_res.basis) {
         case D3D12_CAPS_RT_NO_HW:
            why = "the adapter private info carries no GPU id (hw.valid=0), the "
                  "GPU architecture is unknown and PanVK reports the "
                  "VK_KHR_ray_tracing_pipeline extension on arch 10 and above "
                  "only";
            break;
         case D3D12_CAPS_RT_ARCH:
            why = "PanVK reports the VK_KHR_ray_tracing_pipeline extension on "
                  "arch 10 and above only";
            break;
         case D3D12_CAPS_RT_PIPELINE_SWITCH_OFF:
            why = "RK_VK_RT=0 turns off VK_KHR_ray_tracing_pipeline in PanVK";
            break;
         case D3D12_CAPS_RT_SUPPORTED:
            /* 后端报告光追管线时层级为 1.2，走不到这里。 */
            why = "";
            break;
         }
         if (rt_res.arch != 0) {
            snprintf(detail, sizeof(detail), " (arch %u, RK_VK_RT=%s)",
                     rt_res.arch, sw->rt_pipeline_off ? "\"0\"" : "not \"0\"");
         } else {
            snprintf(detail, sizeof(detail), " (hw.valid=0)");
         }
         D3D12_LOG_ONCE("1006 raytracing tier",
                        "pfnGetCaps: Type=1006 RaytracingTier=0 "
                        "(NOT_SUPPORTED): %s%s", why, detail);
      }
      snprintf(rt_text, sizeof(rt_text), "%s",
               rt_res.tier == D3D12_CAPS_RT_TIER_1_2
                  ? " RaytracingTier=12 (1_2)"
                  : " RaytracingTier=0 (NOT_SUPPORTED)");
   }

   data->ResourceBindingTier = (D3D12DDI_RESOURCE_BINDING_TIER)bind_tier;
   data->TiledResourcesTier = tiled_tier;
   /* SRVOnlyTiledResourceTier3：本驱动不报层级 3（见上面的三维原因行），"层级 3
    * 只作 SRV"这一种用法也不报，含该字段的版本（0052 及以后，开发板实测的
    * 124 字节 _0089 含这一位）写假。更小的 DataSize 没有这一项，不写出界。 */
   has_srv_only = pCaps->DataSize >= srv_only_offset + sizeof(BOOL);
   if (has_srv_only) {
      ((D3D12DDI_D3D12_OPTIONS_DATA_0052 *)data)->SRVOnlyTiledResourceTier3 =
         FALSE;
   }
   data->ResourceHeapTier = D3D12DDI_RESOURCE_HEAP_TIER_2;
   /* 深度范围测试：各驱动等级都报真。片元段的序言按动态状态给的两个界限丢弃
    * 不通过的样本（见 panvk_d3d12_gfx_shader.c），固定功能的 depthBounds 不开。
    * 28 字节处是 _0025 版引入的 BOOL，此前的最小版本（_0003）没有这一项。 */
   has_db = pCaps->DataSize >=
            offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0025,
                     DepthBoundsTestSupported) + sizeof(BOOL);
   if (has_db) {
      ((D3D12DDI_D3D12_OPTIONS_DATA_0025 *)data)->DepthBoundsTestSupported =
         TRUE;
      D3D12_LOG_ONCE("1006 depth bounds",
                     "pfnGetCaps: Type=1006 DepthBoundsTestSupported=TRUE: "
                     "the pixel shader checks the current depth against the "
                     "two bounds and demotes the failing samples");
   }
   if ((unsigned)tiled_tier != 0) {
      snprintf(tiled_text, sizeof(tiled_text), " TiledResourcesTier=%u",
               (unsigned)tiled_tier);
   }
   /* 只有一个节点：跨节点共享不成立，显式回答 NOT_SUPPORTED。运行时按这一项决定
    * 应用能不能建跨节点共享的对象。 */
   data->CrossNodeSharingTier = D3D12DDI_CROSS_NODE_SHARING_TIER_NOT_SUPPORTED;
   D3D12_LOG_ONCE("1006 cross node sharing",
                  "pfnGetCaps: Type=1006 CrossNodeSharingTier=0 "
                  "(NOT_SUPPORTED): this adapter has one node");

   has_psp = pCaps->DataSize >=
             psp_offset + sizeof(D3D12DDI_PROGRAMMABLE_SAMPLE_POSITIONS_TIER);
   if (has_psp) {
      ((D3D12DDI_D3D12_OPTIONS_DATA_0027 *)data)
         ->ProgrammableSamplePositionsTier =
         caps_programmable_sample_positions_tier();
      D3D12_LOG_ONCE("1006 programmable sample positions",
                     "pfnGetCaps: Type=1006 ProgrammableSamplePositionsTier=0: "
                     "programmable sample positions: tier 0 because hardware "
                     "rasterization does not follow a programmable sample "
                     "location table (the sample position table in the Mali "
                     "framebuffer descriptor does not change coverage; a "
                     "property of the Mali hardware, not of the GPU "
                     "architecture number)");
   }
   has_eb = pCaps->DataSize >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0089);
   if (has_eb) {
      ((D3D12DDI_D3D12_OPTIONS_DATA_0089 *)data)->EnhancedBarriersSupported =
         TRUE;
      D3D12_LOG_ONCE("1006 enhanced barriers",
                     "pfnGetCaps: Type=1006 EnhancedBarriersSupported=TRUE: "
                     "enhanced barriers supported: pfnBarrier handles all "
                     "barriers, the runtime no longer calls "
                     "pfnResourceBarrier");
   }
   has_bgp = pCaps->DataSize >= bgp_offset + sizeof(BOOL);
   if (has_bgp) {
      ((D3D12DDI_D3D12_OPTIONS_DATA_0062 *)data)
         ->BackgroundProcessingSupported = TRUE;
   }
   has_cqt = pCaps->DataSize >= cqt_offset + sizeof(BOOL);
   has_wbi =
      pCaps->DataSize >= wbi_offset + sizeof(D3D12DDI_COMMAND_QUEUE_FLAGS);
   if (has_cqt) {
      ((D3D12DDI_D3D12_OPTIONS_DATA_0032 *)data)
         ->CopyQueueTimestampQueriesSupported = cqt ? TRUE : FALSE;
      if (!cqt) {
         D3D12_LOG_ONCE("1006 copy queue timestamp",
                        "pfnGetCaps: Type=1006 "
                        "CopyQueueTimestampQueriesSupported=FALSE: driver "
                        "level %s: on a 1_0_CORE or 1_0_GENERIC device the "
                        "D3D12 runtime only creates TIMESTAMP and "
                        "VIDEO_DECODE_STATISTICS query heaps and fails a "
                        "COPY_QUEUE_TIMESTAMP heap with E_INVALIDARG before "
                        "calling the driver; answered TRUE at level 11_0",
                        d3d12_caps_level_name((unsigned)sw->level));
      }
   }
   if (has_wbi) {
      wbi_flags = caps_wbi_queue_flags();
      ((D3D12DDI_D3D12_OPTIONS_DATA_0032 *)data)->WriteBufferImmediateQueueFlags =
         wbi_flags;
      snprintf(wbi_text, sizeof(wbi_text),
               " WriteBufferImmediateQueueFlags=0x%x", (unsigned)wbi_flags);
   }
   snprintf(summary, summary_size,
            "ResourceBindingTier=%u ResourceHeapTier=2 CrossNodeSharingTier=0%s%s%s%s"
            " VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation=%s%s%s%s"
            " OutputMergerLogicOp=%s%s%s%s%s",
            bind_tier,
            !has_cqt ? "" :
            cqt ? " CopyQueueTimestampQueriesSupported=TRUE" :
                  " CopyQueueTimestampQueriesSupported=FALSE",
            wbi_text,
            has_psp ? " ProgrammableSamplePositionsTier=0" : "",
            has_eb ? " EnhancedBarriersSupported=1" : "",
            vp_rt.supported ? "TRUE" : "FALSE",
            tier_text,
            has_bgp ? " BackgroundProcessingSupported=TRUE" : "",
            tiled_text,
            logic_op.supported ? "TRUE" : "FALSE",
            has_db ? " DepthBoundsTest=TRUE" : "",
            !has_bary ? ""
                      : (bary.supported ? " BarycentricsSupported=TRUE"
                                        : " BarycentricsSupported=FALSE"),
            rt_text, mesh_text);
   return S_OK;
}

/* 1009：每资源 32 位 GPU 虚拟地址。PanVK 单个缓冲的上限是
 * PANVK_MAX_BUFFER_SIZE（UINT32_MAX）；单块堆的上限是一个 4 GiB 窗：应用堆落在数据
 * 窗里（每窗 4 GiB，单设备最多 4 个），驱动自建的堆落在首窗里（开发板实测
 * [0x102000000, 0x200000000)，长 0xFE000000），首窗与数据窗都在 512 GiB 以内。报
 * 40 位会让运行时放行按 40 位规划、本驱动无法创建来的资源。超限的资源返回
 * E_OUTOFMEMORY（模块文档 memory/gpu-va/）。 */
static HRESULT
caps_gpuva(const struct d3d12_caps_switch_state *sw,
           const D3D12DDIARG_GETCAPS *pCaps, char *summary,
           size_t summary_size)
{
   D3D12DDI_GPUVA_CAPS_0004 *data;
   HRESULT hr = d3d12_caps_check_node(pCaps);

   (void)sw;
   if (FAILED(hr))
      return hr;
   memset(pCaps->pData, 0, pCaps->DataSize);
   data = (D3D12DDI_GPUVA_CAPS_0004 *)pCaps->pData;
   data->MaxGPUVirtualAddressBitsPerResource = 32;
   snprintf(summary, summary_size,
            "MaxGPUVirtualAddressBitsPerResource=32");
   return S_OK;
}

/* 1013：工作图（work graphs）不支持，层级为 0。 */
static HRESULT
caps_options1(const struct d3d12_caps_switch_state *sw,
              const D3D12DDIARG_GETCAPS *pCaps, char *summary,
              size_t summary_size)
{
   (void)sw;
   memset(pCaps->pData, 0, pCaps->DataSize);
   snprintf(summary, summary_size, "WorkGraphsTier=0");
   return S_OK;
}

/* 1059：CPU 页表假阳性标志为 0（不按队列类型过滤）。 */
static HRESULT
caps_cpu_page_table_false_positives(const struct d3d12_caps_switch_state *sw,
                                    const D3D12DDIARG_GETCAPS *pCaps,
                                    char *summary, size_t summary_size)
{
   HRESULT hr = d3d12_caps_check_node(pCaps);

   (void)sw;
   if (FAILED(hr))
      return hr;
   memset(pCaps->pData, 0, pCaps->DataSize);
   snprintf(summary, summary_size, "queue_flags=0");
   return S_OK;
}

/* 1062：全局实时优先级的命令队列不支持，队列类型为 0。 */
static HRESULT
caps_command_queue_priority(const struct d3d12_caps_switch_state *sw,
                            const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                            size_t summary_size)
{
   (void)sw;
   memset(pCaps->pData, 0, pCaps->DataSize);
   snprintf(summary, summary_size,
            "SupportedQueueFlagsForGlobalRealtimeQueues=0");
   return S_OK;
}

/* 1067：不使用硬件调度组，每个 3D 队列的并发计算队列数
 * 为 0。 */
static HRESULT
caps_hardware_scheduling(const struct d3d12_caps_switch_state *sw,
                         const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                         size_t summary_size)
{
   (void)sw;
   memset(pCaps->pData, 0, pCaps->DataSize);
   snprintf(summary, summary_size, "ComputeQueuesPer3DQueue=0");
   return S_OK;
}

/* 1069：多条命令列表并行执行不支持，按 BOOL 回答假。每张列表关闭时在末尾录
 * 一条全局屏障（模块文档 commands/command-lists/），同一批提交里的列表因此
 * 串行执行，报真会让运行时按并行提交规划。 */
static HRESULT
caps_execute_command_lists_parallelism(
   const struct d3d12_caps_switch_state *sw, const D3D12DDIARG_GETCAPS *pCaps,
   char *summary, size_t summary_size)
{
   (void)sw;
   memset(pCaps->pData, 0, pCaps->DataSize);
   snprintf(summary, summary_size, "parallelism=FALSE");
   return S_OK;
}

/* ---- 回答表（选项段，8 类） --------------------------------------------- */

static const UINT caps_sizes_architecture_info[] = {
   sizeof(D3D12DDI_ARCHITECTURE_INFO_DATA),
};

static const UINT caps_sizes_d3d12_options[] = {
   sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0003),
   sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0025),
   sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0027),
   sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0031),
   sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0032),
   sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0033),
   sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0041),
   sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0052),
   sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0053),
   sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0054),
   sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0062),
   sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0073),
   sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0080),
   sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0081),
   sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0083),
   sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0086),
   sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0089),
};

static const UINT caps_sizes_gpuva[] = {
   sizeof(D3D12DDI_GPUVA_CAPS_0004),
};

static const UINT caps_sizes_options1[] = {
   sizeof(D3D12DDI_OPTIONS_DATA_0103),
};

static const UINT caps_sizes_cpu_page_table_false_positives[] = {
   sizeof(D3D12DDI_COMMAND_QUEUE_FLAGS),
};

static const UINT caps_sizes_command_queue_priority[] = {
   sizeof(D3D12DDICAPS_UMD_BASED_COMMAND_QUEUE_PRIORITY_DATA_0023),
};

static const UINT caps_sizes_hardware_scheduling[] = {
   sizeof(D3D12DDICAPS_HARDWARE_SCHEDULING_CAPS_0050),
};

static const UINT caps_sizes_execute_command_lists_parallelism[] = {
   sizeof(BOOL),
};

const struct d3d12_caps_entry d3d12_caps_options_answers[] = {
   { D3D12DDICAPS_TYPE_ARCHITECTURE_INFO, caps_sizes_architecture_info,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_architecture_info),
     caps_architecture_info },
   { D3D12DDICAPS_TYPE_D3D12_OPTIONS, caps_sizes_d3d12_options,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_d3d12_options), caps_d3d12_options },
   { D3D12DDICAPS_TYPE_GPUVA_CAPS, caps_sizes_gpuva,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_gpuva), caps_gpuva },
   { D3D12DDICAPS_TYPE_OPTIONS1_0103, caps_sizes_options1,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_options1), caps_options1 },
   { D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES,
     caps_sizes_cpu_page_table_false_positives,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_cpu_page_table_false_positives),
     caps_cpu_page_table_false_positives },
   { D3D12DDICAPS_TYPE_0023_UMD_BASED_COMMAND_QUEUE_PRIORITY,
     caps_sizes_command_queue_priority,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_command_queue_priority),
     caps_command_queue_priority },
   { D3D12DDICAPS_TYPE_0050_HARDWARE_SCHEDULING_CAPS,
     caps_sizes_hardware_scheduling,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_hardware_scheduling),
     caps_hardware_scheduling },
   { D3D12DDICAPS_TYPE_EXECUTECOMMANDLISTS_PARALLELISM,
     caps_sizes_execute_command_lists_parallelism,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_execute_command_lists_parallelism),
     caps_execute_command_lists_parallelism },
};

const size_t d3d12_caps_options_answers_count =
   D3D12_CAPS_N_ELEMENTS(d3d12_caps_options_answers);
