/*
 * Copyright © 2024 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_CMD_DRAW_H
#define PANVK_CMD_DRAW_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include "panvk_blend.h"
#include "panvk_cmd_desc_state.h"
#include "panvk_cmd_query.h"
#include "panvk_entrypoints.h"
#include "panvk_image.h"
#include "panvk_image_view.h"
#include "panvk_physical_device.h"
#include "panvk_shader.h"

#include "vk_command_buffer.h"
#include "vk_format.h"
#include "util/u_tristate.h"

#include "pan_props.h"
#include "poly/geometry.h"

/* rk3588gpu-win：顶点缓冲槽的上限。v9 起（Valhall）顶点属性与顶点缓冲都按资源表
 * 的描述符索引，D3D12 要求 32 个输入槽（D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT），
 * gallium panfrost 对 arch >= 9 同样报 32 个顶点输入（pan_screen.c 的
 * max_inputs）；v9 以前保持 16。panvk_cmd_draw.h 与 csf/panvk_cmd_buffer.h 各定义
 * 一次，两处必须相同。 */
#if PAN_ARCH >= 9
#define MAX_VBS 32
#else
#define MAX_VBS 16
#endif

/* 流输出查询的报告下标是流号，缓冲上限与流上限必须相等。 */
static_assert(MAX_XFB_BUFFERS == POLY_MAX_VERTEX_STREAMS,
              "the xfb query report index is the stream index");

struct panvk_cmd_buffer;

struct panvk_attrib_buf {
   uint64_t address;
   unsigned size;
};

struct panvk_resolve_attachment {
   VkResolveModeFlagBits mode;
   struct panvk_image_view *dst_iview;
};

/* rk3588gpu-win：一个流输出绑定的设备地址与字节数。地址已加绑定时给的偏移，
 * 大小已按 VkBuffer 的大小截断。地址为 0 表示这个绑定没绑，写丢弃。 */
struct panvk_xfb_binding {
   uint64_t addr;
   uint32_t size;
};

struct panvk_rendering_state {
   VkRenderingFlags flags;
   uint32_t layer_count;
   uint32_t view_mask;

   /* rk3588gpu-win：这条命令缓冲当前在渲染通道里。view_mask 只在 BeginRendering
    * 赋值、EndRendering 不清；判断要用几个视图时看这个标志，不看残留在 view_mask
    * 里的值。 */
   bool in_render_pass;

   enum u_tristate first_provoking_vertex;

   enum vk_rp_attachment_flags bound_attachments;
   struct {
      struct panvk_image_view *iviews[MAX_RTS];
      /* If non-null, preload_iviews[i] overrides iviews[i] for preloads. */
      struct panvk_image_view *preload_iviews[MAX_RTS];
      VkFormat fmts[MAX_RTS];
      uint8_t samples[MAX_RTS];
      struct panvk_resolve_attachment resolve[MAX_RTS];
   } color_attachments;

   struct pan_image_view zs_pview;
   struct pan_image_view s_pview;

   struct {
      struct panvk_image_view *iview;
      /* If non-null, preload_iview overrides iview for preloads. */
      struct panvk_image_view *preload_iview;
      VkFormat fmt;
      struct panvk_resolve_attachment resolve;
   } z_attachment, s_attachment;

   struct {
      struct pan_fb_info info;
      bool crc_valid[MAX_RTS];

      /* nr_samples to be used before framebuffer / tiler descriptor are emitted */
      uint32_t nr_samples;

#if PAN_ARCH < 9
      uint32_t bo_count;
      struct pan_kmod_bo *bos[(MAX_RTS * PANVK_MAX_PLANES) + 2];
#endif
   } fb;

#if PAN_ARCH >= 10
   struct pan_ptr fbds;
   uint64_t tiler;

   /* When a secondary command buffer has to flush draws, it disturbs the
    * inherited context, and the primary command buffer needs to know. */
   bool invalidate_inherited_ctx;

   /* True if the last render pass was suspended. */
   bool suspended;

   /* Blocks that can patch to flip the provoking vertex mode if we need to
    * emit FBDs/TDs before we know which mode the application is using */
   struct cs_maybe *maybe_set_tds_provoking_vertex;
   struct cs_maybe *maybe_set_fbds_provoking_vertex;

   struct {
      /* != 0 if the render pass contains one or more occlusion queries to
       * signal. */
      uint64_t chain;

      /* Point to the syncobj of the last occlusion query that was passed
       * to a draw. */
      uint64_t last;
   } oq;

   /* rk3588gpu-win：这个渲染通道里有含片元调用位的统计查询在渲染通道内结束，
    * 置可用位排在片元作业之后（节点链在子队列上下文的 render.stats_chain）。
    * 渲染通道暂停时不消费这个标志，等恢复后的那一段的 EndRendering 收尾。 */
   bool stats_chain;
#endif
};

enum panvk_cmd_graphics_dirty_state {
   PANVK_CMD_GRAPHICS_DIRTY_VS,
   PANVK_CMD_GRAPHICS_DIRTY_FS,
   PANVK_CMD_GRAPHICS_DIRTY_VB,
   PANVK_CMD_GRAPHICS_DIRTY_IB,
   PANVK_CMD_GRAPHICS_DIRTY_OQ,
   PANVK_CMD_GRAPHICS_DIRTY_DESC_STATE,
   PANVK_CMD_GRAPHICS_DIRTY_RENDER_STATE,
   PANVK_CMD_GRAPHICS_DIRTY_VS_PUSH_UNIFORMS,
   PANVK_CMD_GRAPHICS_DIRTY_FS_PUSH_UNIFORMS,
   /* rk3588gpu-win：绑定的几何着色器变了。资源表、四段推常量与顶点阶段的
    * 寄存器（SPD、SRT、FAU）都要重建。 */
   PANVK_CMD_GRAPHICS_DIRTY_GS,
   /* rk3588gpu-win：绑定的外壳或域着色器变了。各自重建资源表与推常量；域着色器还是
    * 硬件顶点阶段运行的那一段，所以连同 VS 的脏位一起置（见 panvk_cmd_bind_shader）。
    */
   PANVK_CMD_GRAPHICS_DIRTY_TCS,
   PANVK_CMD_GRAPHICS_DIRTY_TES,
   /* rk3588gpu-win：绑定的网格着色器变了。两段共用的资源表与主段的推常量要重建，光栅段
    * 是硬件顶点阶段，顶点侧的脏位一起置（见 panvk_cmd_bind_shader）。 */
   PANVK_CMD_GRAPHICS_DIRTY_MS,
   PANVK_CMD_GRAPHICS_DIRTY_STATE_COUNT,
};

#if PAN_ARCH >= 10
/* 网格图元生成查询（VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT）的报告地址与活动
 * 标志，由 Begin 写入、End 清除（见 csf/panvk_vX_cmd_query.c）。
 *
 * 与图元生成查询的报告槽分开存放：网格管线里两种查询同时活动是合法用法，共用一个
 * 槽时后 Begin 的会覆盖前一条的地址、End 又把槽清 0。分开之后，网格查询活动期间的
 * 其他绘制也只按图元生成查询自己的槽累加，不计进这里。
 *
 * 报告由网格主段的 0 号调用以 64 位原子加写：命令流把地址写进控制块的
 * mesh_prims_addr，着色器按"0 表示不计"判（见 csf/panvk_vX_cmd_mesh.c 的
 * mesh_query_addrs）。active 与 report 同进同出，用于核对 Begin 与 End 配对。
 */
struct panvk_mesh_prims_query_state {
   uint64_t report;
   bool active;
};
#endif

struct panvk_cmd_graphics_state {
   struct panvk_descriptor_state desc_state;

   struct {
      struct vk_vertex_input_state vi;
      struct vk_sample_locations_state sl;
   } dynamic;

   struct panvk_occlusion_query_state occlusion_query;
#if PAN_ARCH >= 10
   struct panvk_prims_generated_query_state prims_generated_query;
   struct panvk_mesh_prims_query_state mesh_prims_query;
#endif
   struct panvk_graphics_sysvals sysvals;

#if PAN_ARCH < 9
   struct panvk_shader_link link;
#endif

   struct {
      const struct panvk_shader *shader;
      struct panvk_shader_desc_state desc;
      uint64_t blend_descs[MAX_RTS];
      uint64_t push_uniforms;
      bool required;
#if PAN_ARCH < 9
      uint64_t rsd;
#endif
   } fs;

   struct {
      const struct panvk_shader *shader;
      struct panvk_shader_desc_state desc;
      uint64_t push_uniforms;
#if PAN_ARCH < 9
      uint64_t attribs;
      uint64_t attrib_bufs;
      uint64_t indirect_attribs_infos;
      uint64_t indirect_attrib_bufs_infos;
      uint64_t indirect_varying_bufs_infos;
      bool previous_draw_was_indirect;
#endif
#if PAN_ARCH >= 10
      /* rk3588gpu-win：软件顶点着色器（几何着色器路径）用的驱动集，只用 driver_set 一项。
       * 与上面 desc 的驱动集同时生成、内容相同，只有逐实例属性改成按顶点号取（见
       * panvk_cmd_gs_params.h 的 panvk_instance_attrib_get）。没有几何着色器的绘制
       * 不生成，地址为 0。 */
      struct panvk_shader_desc_state sw_desc;
#endif
   } vs;

   /* rk3588gpu-win：绑定的几何着色器与它的描述符状态。四段共用一张资源表
    * （描述符降低在 poly 拆段之前只做一次），推送描述符的集合掩码取四段的并集。
    *
    * 推常量按段各存一个地址：四段的 sysval 与推常量布局可能
    * 不同，不能共用一个槽。四段都是每绘制重打包（sysval 里的缓冲地址每绘制都
    * 变），所以推常量不设脏位。
    */
   struct {
      const struct panvk_shader *shader;
      struct panvk_shader_desc_state desc;
      uint64_t push_uniforms[PANVK_GS_VARIANTS];
   } gs;

   /* rk3588gpu-win：绑定的网格着色器与它的描述符状态、两段的推常量地址。两段共用一张
    * 资源表（描述符降低在拆段之前只做一次，两段收集到的集合掩码相同），推常量按
    * 变体各存一个地址：主段是计算变体，每批派发之前重打包；光栅段是硬件顶点变体，
    * 在绘制准备里重打包。
    *
    * 任务段的推常量与网格主段共用主段那一个槽：两者都是这条管线的主段计算作业，
    * 都在自己的发起之前重打包，槽在两次打包之间不会被读（见
    * panvk_vX_cmd_push_constant.c 的网格与任务一支），因此不为任务段另存一个地址。
    *
    * 资源表按实际发起的段重建：任务段与网格主段的描述符降低各做一次，动态缓冲的
    * 次序可能不同，一张表不能供两者共用（见 csf/panvk_vX_cmd_mesh.c）。
    *
    * 这些 logged_* 标志是"原因行只写第一次"的记号，每个命令缓冲各一份；原因见
    * csf/panvk_vX_cmd_mesh.c。
    */
   struct {
      const struct panvk_shader *shader;
      /* 绑定的任务着色器。任务段只有一个计算变体，与网格段同属一条管线，绑定处
       * 设指针（见 panvk_cmd_bind_shader）；管线没有任务段时为 NULL。 */
      const struct panvk_shader *task_shader;
      struct panvk_shader_desc_state desc;
      uint64_t push_uniforms[PANVK_MS_VARIANTS];

      bool logged_no_shader;
      bool logged_bad_grid;
      bool logged_multiview;
      /* 间接绘制读不到绘制命令或绘制数：缓冲没有绑到设备地址空间，设备地址是 0。 */
      bool logged_indirect_buffer;
      bool logged_heap;
      bool logged_main;
      /* 命令缓冲内存分不出前缀和参数、派发网格槽、顶点数槽或批状态。 */
      bool logged_memory;
      /* 主段、任务段或准备内核的描述符与资源表无法创建。 */
      bool logged_prepare;
      bool logged_push;
      /* 任务段与网格段的形状不一致（绑了任务段而网格段编成"无任务段"，或反过来）。 */
      bool logged_shape;
      /* 任务段本身发不出去：没有二进制，或记录步长分不出组数。 */
      bool logged_task;
      /* 准备内核取不到，或它的推常量装不出来。 */
      bool logged_setup;
   } ms;

   /* rk3588gpu-win：绑定的外壳与域着色器。外壳着色器只有一个变体，编成计算程序；
    * 域着色器的两个变体共用一张资源表（描述符降低只做一次，两个变体的收集结果
    * 相同），推常量按变体各存一个地址。推常量与几何着色器一样每绘制重打包：
    * sysval 里的参数缓冲地址与统计地址每绘制都变，所以不设脏位。
    */
   struct {
      const struct panvk_shader *shader;
      struct panvk_shader_desc_state desc;
      uint64_t push_uniforms;
   } tcs;

   struct {
      const struct panvk_shader *shader;
      struct panvk_shader_desc_state desc;
      uint64_t push_uniforms[PANVK_TES_VARIANTS];
   } tes;

   struct {
      struct panvk_attrib_buf bufs[MAX_VBS];
      unsigned count;
   } vb;

#if PAN_ARCH >= 10
   struct {
      uint32_t attribs_changing_on_base_instance;
   } vi;
#endif

   /* Index buffer */
   struct {
      uint64_t dev_addr;
      uint64_t size;
      uint8_t index_size;
   } ib;

   /* rk3588gpu-win：变换反馈的绑定与偏移槽。四个流输出缓冲各记设备地址与
    * 字节数（已加绑定时给的偏移，已按 VkBuffer 的大小截断）；没绑的地址是 0。
    *
    * 偏移槽是四个 u32，在命令缓冲内存里，第一次用到 Begin 或 End 时才分。
    * vkCmdBeginTransformFeedbackEXT 用命令流把应用的计数缓冲拷进槽（没给的槽填
    * 0），vkCmdEndTransformFeedbackEXT 拷回；每次绘制由 pre-GS 截断并推进。放在
    * 命令缓冲内存而不是堆里，是因为它只在录制期知道地址，且与绘制的次序由同一条
    * 命令流保证。
    */
   struct {
      bool active;
      struct panvk_xfb_binding bufs[MAX_XFB_BUFFERS];
      uint64_t offsets;

      /* rk3588gpu-win：流输出查询的报告地址，下标是流号。Begin 填这个流的
       * 报告地址，End 清 0。非 0 时绘制把该流的两个计数器指过去：写入的图元数
       * 指报告 0，需要的图元数指报告 1。没开查询的流保持汇点。
       */
      uint64_t query[MAX_XFB_BUFFERS];
   } xfb;

   struct {
      struct panvk_blend_info info;
   } cb;

   struct panvk_rendering_state render;

   bool vk_meta;

#if PAN_ARCH < 9
   uint64_t vpd;
#endif

#if PAN_ARCH >= 10
   uint64_t tsd;
#endif

   BITSET_DECLARE(dirty, PANVK_CMD_GRAPHICS_DIRTY_STATE_COUNT);
};

#define dyn_gfx_state_dirty(__cmdbuf, __name)                                  \
   BITSET_TEST((__cmdbuf)->vk.dynamic_graphics_state.dirty,                    \
               MESA_VK_DYNAMIC_##__name)

/* 活动视口、各视口的裁剪框变了没有。判定在 panvk_viewport_array.h：视口个数与视口
 * 数组是两个脏位，按视口个数循环的代码两个都要看。 */
#define gfx_viewports_dirty(__cmdbuf)                                          \
   panvk_viewports_dirty((__cmdbuf)->vk.dynamic_graphics_state.dirty)

#define gfx_viewport_scissors_dirty(__cmdbuf)                                  \
   panvk_viewport_scissors_dirty((__cmdbuf)->vk.dynamic_graphics_state.dirty)

#define gfx_state_dirty(__cmdbuf, __name)                                      \
   BITSET_TEST((__cmdbuf)->state.gfx.dirty, PANVK_CMD_GRAPHICS_DIRTY_##__name)

#define gfx_state_set_dirty(__cmdbuf, __name)                                  \
   BITSET_SET((__cmdbuf)->state.gfx.dirty, PANVK_CMD_GRAPHICS_DIRTY_##__name)

#define gfx_state_clear_all_dirty(__cmdbuf)                                    \
   BITSET_ZERO((__cmdbuf)->state.gfx.dirty)

#define gfx_state_set_all_dirty(__cmdbuf)                                      \
   BITSET_ONES((__cmdbuf)->state.gfx.dirty)

#define set_gfx_sysval(__cmdbuf, __dirty, __name, __val)                       \
   do {                                                                        \
      struct panvk_graphics_sysvals __new_sysval;                              \
      __new_sysval.__name = __val;                                             \
      if (memcmp(&(__cmdbuf)->state.gfx.sysvals.__name, &__new_sysval.__name,  \
                 sizeof(__new_sysval.__name))) {                               \
         (__cmdbuf)->state.gfx.sysvals.__name = __new_sysval.__name;           \
         BITSET_SET_RANGE(__dirty, sysval_fau_start(graphics, __name),         \
                          sysval_fau_end(graphics, __name));                   \
      }                                                                        \
   } while (0)

#if PAN_ARCH >= 10
struct panvk_device_draw_context {
   struct panvk_priv_bo *fns_bo;
   uint64_t fn_set_fbds_provoking_vertex_stride;
};
#endif

static inline void
panvk_depth_range(const struct panvk_cmd_graphics_state *state,
                  const struct vk_viewport_state *vp,
                  float *z_min, float *z_max)
{
   float a = vp->depth_clip_negative_one_to_one ?
      state->sysvals.viewport.offset.z - state->sysvals.viewport.scale.z :
      state->sysvals.viewport.offset.z;
   float b = state->sysvals.viewport.offset.z + state->sysvals.viewport.scale.z;
   *z_min = MIN2(a, b);
   *z_max = MAX2(a, b);
}

static inline uint32_t
panvk_select_tiler_hierarchy_mask(const struct panvk_physical_device *phys_dev,
                                  const struct panvk_cmd_graphics_state *state,
                                  unsigned bin_ptr_mem_budget)
{
   struct pan_tiler_features tiler_features =
      pan_query_tiler_features(&phys_dev->kmod.dev->props);

   uint32_t hierarchy_mask = GENX(pan_select_tiler_hierarchy_mask)(
      state->render.fb.info.width, state->render.fb.info.height,
      tiler_features.max_levels, state->render.fb.info.tile_size,
      bin_ptr_mem_budget);

   return hierarchy_mask;
}

static inline bool
fs_required(const struct panvk_cmd_graphics_state *state,
            const struct vk_dynamic_graphics_state *dyn_state)
{
   const struct panvk_shader_variant *fs =
      panvk_shader_only_variant(state->fs.shader);
   const struct pan_shader_info *fs_info = fs ? &fs->info : NULL;
   const struct vk_color_blend_state *cb = &dyn_state->cb;
   const struct vk_rasterization_state *rs = &dyn_state->rs;

   if (rs->rasterizer_discard_enable || !fs_info)
      return false;

   /* If we generally have side effects */
   if (fs_info->fs.sidefx)
      return true;

   /* If colour is written we need to execute */
   for (unsigned i = 0; i < cb->attachment_count; ++i) {
      if ((cb->color_write_enables & BITFIELD_BIT(i)) &&
          cb->attachments[i].write_mask)
         return true;
   }

   /* If alpha-to-coverage is enabled, we need to run the fragment shader even
    * if we don't have a color attachment, so depth/stencil updates can be
    * discarded if alpha, and thus coverage, is 0. */
   if (dyn_state->ms.alpha_to_coverage_enable)
      return true;

   /* If the sample mask is updated, we need to run the fragment shader,
    * otherwise the fixed-function depth/stencil results will apply to all
    * samples. */
   if (fs_info->outputs_written & BITFIELD64_BIT(FRAG_RESULT_SAMPLE_MASK))
      return true;

   /* If depth is written and not implied we need to execute.
    * TODO: Predicate on Z/S writes being enabled */
   return (fs_info->fs.writes_depth || fs_info->fs.writes_stencil);
}

static inline bool
cached_fs_required(ASSERTED const struct panvk_cmd_graphics_state *state,
                   ASSERTED const struct vk_dynamic_graphics_state *dyn_state,
                   bool cached_value)
{
   /* Make sure the cached value was properly initialized. */
   assert(fs_required(state, dyn_state) == cached_value);
   return cached_value;
}

#define get_fs(__cmdbuf)                                                       \
   (cached_fs_required(&(__cmdbuf)->state.gfx,                                 \
                       &(__cmdbuf)->vk.dynamic_graphics_state,                 \
                       (__cmdbuf)->state.gfx.fs.required)                      \
       ? (__cmdbuf)->state.gfx.fs.shader                                       \
       : NULL)

/* rk3588gpu-win：这次绘制的片元着色器声明为平直插值的输入槽（panvk_shader_variant 的
 * fs.flat_inputs），交给几何链的 poly_geometry_params::flat_outputs；没有片元
 * 着色器时为 0。要在 fs.required 定好之后调用（同 get_fs）。 */
#define panvk_cmd_fs_flat_inputs(__cmdbuf)                                     \
   (get_fs(__cmdbuf) != NULL                                                   \
       ? panvk_shader_only_variant(get_fs(__cmdbuf))->fs.flat_inputs           \
       : 0)

/* Anything that might change the value returned by get_fs() makes users of the
 * fragment shader dirty, because not using the fragment shader (when
 * fs_required() returns false) impacts various other things, like VS -> FS
 * linking in the JM backend, or the update of the fragment shader pointer in
 * the CSF backend. Call gfx_state_dirty(cmdbuf, FS) if you only care about
 * fragment shader updates. */

#define fs_user_dirty(__cmdbuf)                                                \
   (gfx_state_dirty(cmdbuf, FS) ||                                             \
    dyn_gfx_state_dirty(cmdbuf, RS_RASTERIZER_DISCARD_ENABLE) ||               \
    dyn_gfx_state_dirty(cmdbuf, CB_ATTACHMENT_COUNT) ||                        \
    dyn_gfx_state_dirty(cmdbuf, CB_COLOR_WRITE_ENABLES) ||                     \
    dyn_gfx_state_dirty(cmdbuf, CB_WRITE_MASKS) ||                             \
    dyn_gfx_state_dirty(cmdbuf, MS_ALPHA_TO_COVERAGE_ENABLE))

/* After a draw, all dirty flags are cleared except the FS dirty flag which
 * needs to be set again if the draw didn't use the fragment shader. */

#define clear_dirty_after_draw(__cmdbuf)                                       \
   do {                                                                        \
      bool __set_fs_dirty =                                                    \
         (__cmdbuf)->state.gfx.fs.shader != get_fs(__cmdbuf);                  \
      bool __set_fs_push_dirty =                                               \
         __set_fs_dirty && gfx_state_dirty(__cmdbuf, FS_PUSH_UNIFORMS);        \
      vk_dynamic_graphics_state_clear_dirty(                                   \
         &(__cmdbuf)->vk.dynamic_graphics_state);                              \
      gfx_state_clear_all_dirty(__cmdbuf);                                     \
      if (__set_fs_dirty)                                                      \
         gfx_state_set_dirty(__cmdbuf, FS);                                    \
      if (__set_fs_push_dirty)                                                 \
         gfx_state_set_dirty(__cmdbuf, FS_PUSH_UNIFORMS);                      \
   } while (0)


#if PAN_ARCH >= 10
VkResult
panvk_per_arch(device_draw_context_init)(struct panvk_device *dev);

void
panvk_per_arch(device_draw_context_cleanup)(struct panvk_device *dev);
#endif

void
panvk_per_arch(cmd_init_render_state)(struct panvk_cmd_buffer *cmdbuf,
                                      const VkRenderingInfo *pRenderingInfo);

void
panvk_per_arch(cmd_force_fb_preload)(struct panvk_cmd_buffer *cmdbuf,
                                     const VkRenderingInfo *render_info);

void
panvk_per_arch(cmd_preload_render_area_border)(struct panvk_cmd_buffer *cmdbuf,
                                               const VkRenderingInfo *render_info);

void panvk_per_arch(cmd_select_tile_size)(struct panvk_cmd_buffer *cmdbuf);

struct panvk_draw_info {
   struct {
      uint32_t size;
      uint32_t offset;
   } index;

   struct {
#if PAN_ARCH < 9
      int32_t raw_offset;
#endif
      int32_t base;
      uint32_t count;
   } vertex;

   struct {
      int32_t base;
      uint32_t count;
   } instance;

   struct {
      uint64_t buffer_dev_addr;
      uint64_t count_buffer_dev_addr;
      uint32_t draw_count;
      uint32_t stride;
   } indirect;

#if PAN_ARCH < 9
   uint32_t layer_id;
#endif

#if PAN_ARCH >= 10
   /* 网格光栅段的绘制：顶点号按 panvk_mesh_layout.h 的算式拆成组、图元与角，
    * 没有顶点缓冲与索引。 */
   bool mesh_rast;

   /* 多视图渲染里绑了几何着色器的绘制拆成每个视图一遍（见 panvk_view_index.h）。
    * 调用方不填，由绘制的入口在发每一遍之前填。 */
   struct {
      /* 这一遍画的视图，只有一位；0 表示这次绘制没有拆。 */
      uint32_t mask;
      /* 不是第一遍。按输入算的查询计数只在第一遍记，与不拆的多视图绘制相同。 */
      bool repeat;
   } view;
#endif
};

void
panvk_per_arch(cmd_prepare_draw_sysvals)(struct panvk_cmd_buffer *cmdbuf,
                                         const struct panvk_draw_info *info);

/* rk3588gpu-win：发一次网格光栅段的绘制（csf/panvk_vX_cmd_draw.c 里构造一份
 * panvk_draw_info 并经绘制准备发）。顶点数取自 vertex_count_addr 指向的 32 位字：
 * 压缩后的光栅段顶点数在 GPU 上才知道，命令流在每批之前把它从控制块抄进命令缓冲
 * 内存的那一个字。stats_vertex_count 是同一批按最大输出换算的顶点数上界，只给按输入
 * 顶点数计数的统计用，不用来发 IDVS。不带索引、实例数 1、首个顶点 0。 */
void panvk_per_arch(cmd_draw_mesh_rast)(struct panvk_cmd_buffer *cmdbuf,
                                        uint64_t vertex_count_addr,
                                        uint32_t stats_vertex_count);

static inline uint32_t
color_attachment_written_mask(
   const struct panvk_shader_variant *fs,
   const struct vk_color_attachment_location_state *cal)
{
   uint32_t written_by_shader =
      (fs->info.outputs_written >> FRAG_RESULT_DATA0) & BITFIELD_MASK(8);
   uint32_t catt_written_mask = 0;

   for (uint32_t i = 0; i < MAX_RTS; i++) {
      if (cal->color_map[i] == MESA_VK_ATTACHMENT_UNUSED)
         continue;

      uint32_t shader_rt = cal->color_map[i];

      if (written_by_shader & BITFIELD_BIT(shader_rt))
         catt_written_mask |= BITFIELD_BIT(i);
   }

   return catt_written_mask;
}

static inline uint32_t
color_attachment_read_mask(const struct panvk_shader_variant *fs,
                           const struct vk_input_attachment_location_state *ial,
                           uint8_t color_attachment_mask)
{
   uint32_t color_attachment_count =
      ial->color_attachment_count == MESA_VK_COLOR_ATTACHMENT_COUNT_UNKNOWN
         ? util_last_bit(color_attachment_mask)
         : ial->color_attachment_count;
   uint32_t catt_read_mask = 0;

   for (uint32_t i = 0; i < color_attachment_count; i++) {
      if (ial->color_map[i] == MESA_VK_ATTACHMENT_UNUSED)
         continue;

      uint32_t catt_idx = ial->color_map[i] + 1;
      if (fs->fs.input_attachment_read & BITFIELD_BIT(catt_idx)) {
         assert(color_attachment_mask & BITFIELD_BIT(i));
         catt_read_mask |= BITFIELD_BIT(i);
      }
   }

   return catt_read_mask;
}

static inline bool
z_attachment_read(const struct panvk_shader_variant *fs,
                  const struct vk_input_attachment_location_state *ial)
{
   uint32_t depth_mask = ial->depth_att == MESA_VK_ATTACHMENT_NO_INDEX
                            ? BITFIELD_BIT(0)
                         : ial->depth_att != MESA_VK_ATTACHMENT_UNUSED
                            ? BITFIELD_BIT(ial->depth_att + 1)
                            : 0;
   return depth_mask & fs->fs.input_attachment_read;
}

static inline bool
s_attachment_read(const struct panvk_shader_variant *fs,
                  const struct vk_input_attachment_location_state *ial)
{
   uint32_t stencil_mask = ial->stencil_att == MESA_VK_ATTACHMENT_NO_INDEX
                              ? BITFIELD_BIT(0)
                           : ial->stencil_att != MESA_VK_ATTACHMENT_UNUSED
                              ? BITFIELD_BIT(ial->stencil_att + 1)
                              : 0;

   return stencil_mask & fs->fs.input_attachment_read;
}

#endif
