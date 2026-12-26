/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_SHADER_H
#define PANVK_SHADER_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include "compiler/pan_compiler.h"

#include "pan_desc.h"
#include "pan_earlyzs.h"

#include "panvk_cmd_push_constant.h"
#include "panvk_descriptor_set.h"
#include "panvk_macros.h"
#include "panvk_mempool.h"
/* rk3588gpu-win：网格着色器模拟的输出槽布局。主段、光栅段与命令录制共用着色器上的
 * 那一份（见结构 panvk_shader 的 mesh_layout）。 */
#include "panvk_mesh_layout.h"
#include "panvk_shader_compile_env.h"
#include "panvk_tess.h"

/* rk3588gpu-win：poly 拆段后的信息要跟着着色器走（绘制时按 shape 选 rast 的
 * 索引与实例数）。只在 MESA_SHADER_GEOMETRY 上有效。 */
#include "poly/nir/poly_nir.h"

#include "vk_graphics_state.h"
#include "vk_pipeline_layout.h"

#include "vk_shader.h"

extern const struct vk_device_shader_ops panvk_per_arch(device_shader_ops);

#define MAX_RTS 8
/* rk3588gpu-win：顶点属性的上限，理由同 panvk_cmd_draw.h 的 MAX_VBS：v9 起 32，v9 以前
 * 16。v9 起顶点着色器的驱动描述符表依次放 MAX_VS_ATTRIBS 个属性描述符、一个哑采样器、
 * 动态缓冲与顶点缓冲（csf/panvk_vX_cmd_draw.c 的 prepare_vs_driver_set 与
 * panvk_vX_nir_lower_descriptors.c 的 dummy_sampler_idx 按同一个值排）。 */
#if PAN_ARCH >= 9
#define MAX_VS_ATTRIBS 32
#else
#define MAX_VS_ATTRIBS 16
#endif

/* 顶点着色器输入的 location 换成属性号（驱动描述符表与 vk_vertex_input_state 的
 * 下标）。spirv_to_nir 把 Vulkan 的 Location n 记成 VERT_ATTRIB_GENERIC0 + n
 * （vtn_variables.c）。gl_vert_attrib 只为 OpenGL 列了 16 个通用属性，
 * VERT_ATTRIB_GENERIC15 之后是 VERT_ATTRIB_EDGEFLAG 与 VERT_ATTRIB_MAX；Vulkan 的
 * 位置 16～31 换算后落在这两项及其之后，不是那两项的含义，只按差值取属性号。
 * nir_shader_info 的 inputs_read 是 64 位，位置 31 对应第 46 位，装得下。radv 同样
 * 按 location - VERT_ATTRIB_GENERIC0 取属性号、报 32 个属性（radv_constants.h 的
 * RADV_VERT_ATTRIB_MAX 取 VERT_ATTRIB_GENERIC0 + 32）。 */
static inline unsigned
panvk_vs_input_attrib(unsigned location)
{
   return location - VERT_ATTRIB_GENERIC0;
}

/* 位置 location 是不是本架构能装下的顶点属性：不小于 VERT_ATTRIB_GENERIC0，属性号
 * 小于 MAX_VS_ATTRIBS。 */
static inline bool
panvk_vs_input_location_valid(unsigned location)
{
   return location >= VERT_ATTRIB_GENERIC0 &&
          panvk_vs_input_attrib(location) < MAX_VS_ATTRIBS;
}

/* 着色器读到的顶点属性的掩码，第 i 位是属性号 i。inputs_read 按 location 记位，
 * 先右移 VERT_ATTRIB_GENERIC0 再取低 MAX_VS_ATTRIBS 位；不用 VERT_BIT_GENERIC_ALL，
 * 它只含 OpenGL 的 16 个通用属性。 */
static inline uint32_t
panvk_vs_attribs_mask(uint64_t inputs_read)
{
   return (uint32_t)(inputs_read >> VERT_ATTRIB_GENERIC0) &
          BITFIELD_MASK(MAX_VS_ATTRIBS);
}

#if PAN_ARCH < 9

/* We could theoretically use the MAX_PER_SET values here (except for UBOs
 * where we're really limited to 256 on the shader side), but on Bifrost we
 * have to copy some tables around, which comes at an extra memory/processing
 * cost, so let's pick something smaller. */
#define MAX_PER_STAGE_SAMPLED_IMAGES 256
#define MAX_PER_STAGE_SAMPLERS 128
#define MAX_PER_STAGE_UNIFORM_BUFFERS MAX_PER_SET_UNIFORM_BUFFERS
#define MAX_PER_STAGE_STORAGE_BUFFERS 64
#define MAX_PER_STAGE_STORAGE_IMAGES 32
#define MAX_PER_STAGE_INPUT_ATTACHMENTS MAX_PER_SET_INPUT_ATTACHMENTS

#else

#define MAX_PER_STAGE_SAMPLED_IMAGES MAX_PER_SET_SAMPLED_IMAGES
#define MAX_PER_STAGE_SAMPLERS MAX_PER_SET_SAMPLERS
#define MAX_PER_STAGE_UNIFORM_BUFFERS MAX_PER_SET_UNIFORM_BUFFERS
#define MAX_PER_STAGE_STORAGE_BUFFERS MAX_PER_SET_STORAGE_BUFFERS
#define MAX_PER_STAGE_STORAGE_IMAGES MAX_PER_SET_STORAGE_IMAGES
#define MAX_PER_STAGE_INPUT_ATTACHMENTS MAX_PER_SET_INPUT_ATTACHMENTS

#endif

#define MAX_PER_STAGE_RESOURCES (                                              \
   MAX_PER_STAGE_SAMPLED_IMAGES + MAX_PER_STAGE_SAMPLERS +                     \
   MAX_PER_STAGE_UNIFORM_BUFFERS + MAX_PER_STAGE_STORAGE_BUFFERS +             \
   MAX_PER_STAGE_STORAGE_IMAGES + MAX_PER_STAGE_INPUT_ATTACHMENTS)

struct nir_shader;
struct pan_blend_state;
struct panvk_device;

enum panvk_varying_buf_id {
   PANVK_VARY_BUF_GENERAL,
   PANVK_VARY_BUF_POSITION,
   PANVK_VARY_BUF_PSIZ,

   /* Keep last */
   PANVK_VARY_BUF_MAX,
};

#if PAN_ARCH < 9
enum panvk_desc_table_id {
   PANVK_DESC_TABLE_USER = 0,
   PANVK_DESC_TABLE_CS_DYN_SSBOS = MAX_SETS,
   PANVK_DESC_TABLE_COMPUTE_COUNT = PANVK_DESC_TABLE_CS_DYN_SSBOS + 1,
   PANVK_DESC_TABLE_VS_DYN_SSBOS = MAX_SETS,
   PANVK_DESC_TABLE_FS_DYN_SSBOS = MAX_SETS + 1,
   PANVK_DESC_TABLE_GFX_COUNT = PANVK_DESC_TABLE_FS_DYN_SSBOS + 1,
};
#endif

#define PANVK_COLOR_ATTACHMENT(x) (x)
#define PANVK_ZS_ATTACHMENT       255

struct panvk_input_attachment_info {
   uint32_t target;
   uint32_t conversion;
};

/* 管线状态给了输入附件映射（ial）、读的下标是常量时，在编译时定下输入附件读的
 * 目标：PANVK_COLOR_ATTACHMENT(i)、PANVK_ZS_ATTACHMENT，或 ~0（映射里没有这个
 * 下标，读经描述符取图像）。下标 0 是不带 InputAttachmentIndex 的输入附件，下标
 * n + 1 是 InputAttachmentIndex 为 n 的输入附件。
 *
 * 输入附件降低（panvk_vX_nir_lower_input_attachment_loads.c）与 sysval 降低
 * （panvk_vX_shader.c 的 load_input_attachment_target_pan）都按这一个判定：前者
 * 据此只生成会走到的那一支，后者把目标折成常量，两处的结果因此一致。
 *
 * 颜色映射只看 color_map 的容量以内（MESA_VK_MAX_COLOR_ATTACHMENTS，即 8 项）。
 * 附件数未知时 color_attachment_count 是 MESA_VK_COLOR_ATTACHMENT_COUNT_UNKNOWN
 * （0xff），按 vk_graphics_state.h 对这一字段的定义表示恒等映射、每个带下标的
 * 输入附件都是颜色附件；恒等映射只有 8 项，超出的下标不是颜色附件。按 0xff 作
 * 上界会读到 color_map 以外的字节：动态渲染的管线不带
 * VkRenderingInputAttachmentIndexInfo 时附件数就是未知，片元着色器的
 * InputAttachmentIndex 取 8（规范只要求小于 maxPerStageDescriptorInputAttachments，
 * PanVK 报 9）时下标为 9，前 8 项都不命中。上游 mesa 的同一判定以
 * color_attachment_count 作上界；这里与上游不同，按 color_map 的容量限定上界。
 * 附件数已知时不大于 maxColorAttachments（不超过 8），上界即
 * color_attachment_count。 */
static inline uint32_t
panvk_input_attachment_static_target(
   const struct vk_input_attachment_location_state *ial, uint32_t index)
{
   uint32_t depth_idx =
      ial->depth_att == MESA_VK_ATTACHMENT_NO_INDEX ? 0 : ial->depth_att + 1;
   uint32_t stencil_idx =
      ial->stencil_att == MESA_VK_ATTACHMENT_NO_INDEX ? 0
                                                      : ial->stencil_att + 1;
   const unsigned color_count =
      MIN2(ial->color_attachment_count, ARRAY_SIZE(ial->color_map));

   if (depth_idx == index || stencil_idx == index)
      return PANVK_ZS_ATTACHMENT;

   for (unsigned i = 0; i < color_count; i++) {
      if (ial->color_map[i] == MESA_VK_ATTACHMENT_UNUSED)
         continue;

      if (ial->color_map[i] + 1 == index)
         return PANVK_COLOR_ATTACHMENT(i);
   }

   return ~0u;
}

/* One attachment per color, one for depth, one for stencil, and the last one
 * for the attachment without an InputAttachmentIndex attribute. */
#define INPUT_ATTACHMENT_MAP_SIZE 11

#define FAU_WORD_SIZE sizeof(uint64_t)

#define aligned_u64 __attribute__((aligned(sizeof(uint64_t)))) uint64_t

/* System values which are common to both graphics and compute.  These are
 * always at the same offset in both graphics and compute allowing us to
 * compile the shader without knowing which queue it will be dispatched on.
 */
struct panvk_common_sysvals_inner {
   /* Address of sysval/push constant buffer used for indirect loads */
   aligned_u64 push_uniforms;

   /* Address of the printf buffer */
   aligned_u64 printf_buffer_address;
} __attribute__((aligned(FAU_WORD_SIZE)));

struct panvk_common_sysvals {
   uint32_t _pad[4];
   struct panvk_common_sysvals_inner common;
} __attribute__((aligned(FAU_WORD_SIZE)));

static_assert((offsetof(struct panvk_common_sysvals, common) %
               FAU_WORD_SIZE) == 0,
              "struct panvk_graphics_sysvals_inner must be 8-byte aligned");
static_assert((sizeof(struct panvk_common_sysvals_inner) %
               FAU_WORD_SIZE) == 0,
              "struct panvk_graphics_sysvals_inner must be 8-byte aligned");

#define SYSVALS_COMMON_START \
   (offsetof(struct panvk_common_sysvals, common) / FAU_WORD_SIZE)

#define SYSVALS_COMMON_COUNT \
   (sizeof(struct panvk_common_sysvals_inner) / FAU_WORD_SIZE)

#define SYSVALS_COMMON_END (SYSVALS_COMMON_START + SYSVALS_COMMON_COUNT)

struct panvk_graphics_sysvals {
   /* Blend constants MUST come first because their position cannot depend on
    * the FAU packing of the fragment shader.
    */
   struct {
      float constants[4];
   } blend;

   /* This must be at the same offset for both compute and graphics */
   struct panvk_common_sysvals_inner common;

   struct {
      struct {
         float x, y, z;
      } scale, offset;
   } viewport;

   struct {
#if PAN_ARCH < 9
      int32_t raw_vertex_offset;
#endif
      int32_t first_vertex;
      int32_t base_instance;
      uint32_t noperspective_varyings;
#if PAN_ARCH >= 9
      /* rk3588gpu-win：第 i 位为 1 表示第 i 个顶点属性取自按实例前进的绑定
       * （VK_VERTEX_INPUT_RATE_INSTANCE）。只有软件顶点着色器读它：那里的逐实例
       * 属性按顶点号操作数取，操作数换成实例号，见 panvk_cmd_gs_params.h 的
       * panvk_instance_attrib_get。占的是这一组原有的补齐位，后面字段的偏移不变。 */
      uint32_t instance_attribs;
#endif
   } vs;

   struct {
      aligned_u64 blend_descs[MAX_RTS];
   } fs;

   struct panvk_input_attachment_info iam[INPUT_ATTACHMENT_MAP_SIZE];

   /* rk3588gpu-win：poly 各段读的两个参数缓冲地址。绘制准备时填：直接绘制由
    * CPU 填，间接绘制由 libpan 内核在 GPU 上填。0 表示这次绘制还没有参数缓冲。
    *
    * rk3588gpu-win：细分三段共用的参数缓冲 poly_tess_params 也走这里。外壳与域着色器
    * 读补丁控制点数、补丁坐标与外壳输出缓冲都要先取这个地址；补丁控制点数本身
    * 是动态状态，由驱动填进参数缓冲，着色器不单独读 sysval。
    */
   struct {
      aligned_u64 vertex_params;
      aligned_u64 geometry_params;
      aligned_u64 tess_params;
   } poly;

   /* rk3588gpu-win：管线统计的结果基址与启用的计数器位。地址按启用位压缩寻址：
    * 第 i 个计数器的地址 = base + 8 × 比它低的启用位数。计数器下标照 src/poly 的
    * PIPE_STAT_QUERY_*，与 VkQueryPipelineStatisticFlagBits 的位序一致。flags 为 0
    * 时着色器把地址换成只读汇点（写被丢弃）。
    */
   struct {
      aligned_u64 base;
      uint32_t flags;
      /* rk3588gpu-win：绑的是应用自己的几何着色器时取 1。内部直通几何着色器
       * 不算应用 GS，几何调用与几何图元两项要写汇点（照 hk 的 api_gs）。
       */
      uint32_t api_gs;
   } stat_query;

   /* rk3588gpu-win：几何着色器要的两个光栅化动态状态。provoking_last 为
    * VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT 时取 1，否则取 0；
    * rasterization_stream 是送光栅化的几何流号。
    */
   struct {
      uint32_t provoking_last;
      uint32_t rasterization_stream;
   } rast;

   /* rk3588gpu-win：多视口，v9 起才有（v6、v7 只有一个视口，写在下面那一档里
    * 会让 layer_id 与 desc 的偏移跟着变）。写了视口号（VARYING_SLOT_VIEWPORT）的
    * 顶点着色器按这两个值把视口变换的参数换成按号从数组取，格式见
    * panvk_viewport_array.h。数组由绘制准备写进命令缓冲内存，每条记录一个视口。没写
    * 过视口号的程序不读这两个字，按下标掩码后不会因此多写推常量。
    */
#if PAN_ARCH >= 9
   struct {
      aligned_u64 addr;
      uint32_t count;
   } viewport_array;
#endif

   /* rk3588gpu-win：片元着色器按视口号丢弃，只在 v10 报多视口，v9 及以前没有
    * 这两个字。addr 指向命令缓冲里的逐视口裁剪框数组（每个活动视口一条 16 字节的
    * 记录，格式见 panvk_viewport_array.h），count 是活动视口个数。count 为 0 表示
    * 这次绘制不做逐视口的判断，片元着色器整段跳过。没编进这段代码的程序不读这两个
    * 字，按下标掩码后不会因此多写推常量。
    */
#if PAN_ARCH >= 10
   struct {
      aligned_u64 addr;
      uint32_t count;
      /* 补齐到 8 字节，后面的字段（如果有）按 FAU 字对齐 */
      uint32_t _pad;
   } fs_viewport_scissor;

   /* rk3588gpu-win：片元着色器按视口号判深度，只在 v10 报多视口。硬件只有一组
    * LOW_DEPTH_CLAMP/HIGH_DEPTH_CLAMP，写所有活动视口深度范围的并集；各视口范围不同
    * 时片元着色器按视口号取所属视口的范围，开深度夹取时把深度值夹进去，开深度裁剪时
    * 把范围外的片元丢弃。addr 指向命令缓冲里的逐视口深度范围数组（每个活动视口一条
    * 8 字节的记录，格式见 panvk_viewport_array.h），count 是活动视口个数，clip_mode
    * 是模式字（0 夹、非 0 丢弃）。count 为 0 表示这次绘制不按视口号判（只有一个视口、
    * 各视口范围相同，或是两边都不管深度的绘制），片元着色器整段跳过。没编进这段代码的
    * 程序不读这几个字，按下标掩码后不会因此多写推常量。
    */
   struct {
      aligned_u64 addr;
      uint32_t count;
      /* 模式字补在原有的补齐位上（count 的偏移不变）：0 按视口号夹深度，非 0 按视口号
       * 丢弃深度落在本视口范围之外的片元 */
      uint32_t clip_mode;
   } fs_viewport_depth_clamp;

   /* rk3588gpu-win：裁剪距离的个数，只在 v10 报这一档。片元着色器按这个个数
    * 逐个判插值后的裁剪距离，小于 0 就丢弃（规则见 panvk_clip_cull.h）。个数由绘制
    * 准备按硬件顶点阶段实际运行的那一段（有几何着色器时是 rast 段，否则是顶点着色器）
    * 的 clip_distance_array_size 填。0 表示这次绘制没有裁剪距离要判，片元着色器整段
    * 跳过。没编进这段代码的程序不读这个字，按下标掩码后不会因此多写推常量。
    */
   struct {
      uint32_t clip_count;
      /* rk3588gpu-win：剔除距离的个数补在原有的补齐位上（clip_count 的偏移
       * 不变）。顶点端写"在内侧"插值量，片元端插值量为 0 且屏幕空间导数也为 0 时
       * 丢弃，见 panvk_clip_cull.h。 */
      uint32_t cull_count;
   } fs_clip_cull;

   /* rk3588gpu-win：多边形模式几何着色器读的两个光栅化动态状态（键与朝向的
    * 算法见 panvk_polygon_mode_gs.h）。cull_mode 是 VkCullModeFlags；front_ccw 在
    * 正面方向取 VK_FRONT_FACE_COUNTER_CLOCKWISE 时为 1、VK_FRONT_FACE_CLOCKWISE
    * 时为 0。绘制准备在绑了多边形模式几何着色器的绘制上填；其它绘制不写，生成的
    * 内部几何着色器只有被绑定才会读这两个字，按下标掩码不会因此多写推常量。 */
   struct {
      uint32_t cull_mode;
      uint32_t front_ccw;
   } polygon_mode;

   /* rk3588gpu-win：片元着色器的朝向开关。1 = gl_FrontFacing 取朝向槽
    * （VARYING_SLOT_FACE，槽号 24）里的值——这是绑了多边形模式几何着色器的绘制，
    * 硬件对线与点算出的朝向没有意义；0 = 仍取硬件值。应用打开 fillModeNonSolid
    * 时片元着色器才编进这段判断，其余程序不读这个字，按下标掩码不会因此多写
    * 推常量。绘制准备每次绘制都算一遍：绑了取 1、没绑取 0，值没变时 set_gfx_sysval
    * 不置脏位。 */
   struct {
      uint32_t facing;
   } fs_polygon_mode;

   /* 多视图渲染里顶点（或域）着色器软件变体的 gl_ViewIndex。绑了几何着色器的多
    * 视图绘制拆成每个视图一遍，绘制准备把这一遍的视图号填在这里（见
    * panvk_view_index.h）；其它绘制填 0。只有多视图管线的软件变体读这个字，按下标
    * 掩码不会因此多写推常量。占的是 fs_polygon_mode 后面原有的补齐位。 */
   struct {
      uint32_t view_index;

      /* 顶点着色器软件变体这一次派发的实例基数：实例号 = 派发网格里的 y + 基数。
       * 派发网格每维最多 65535 个工作组，实例数超过时软件变体按实例分成几次派发
       * （见 panvk_cmd_gs_params.h 的 panvk_sw_vs_chunk），每次派发各打包一份推
       * 常量、基数各不相同；实例数不超过 65535 的绘制与间接绘制只派发一次，基数
       * 是 0。只有顶点着色器的软件变体读这个字。 */
      uint32_t instance_base;
   } vs_sw;

   /* 多边形模式几何着色器读的深度偏移参数。硬件只对三角形图元加深度偏移，线框
    * 与点填充送去光栅化的是线与点，偏移由这个几何着色器按原三角形算好加在输出
    * 顶点的深度上。前四个字的含义与次序见 panvk_polygon_mode_gs.h 的
    * struct panvk_polygon_mode_depth_bias（没开深度偏移或没有深度附件时全 0）；
    * ndc_min 是裁剪空间深度的下界，depthClipNegativeOneToOne 时 -1.0，否则 0.0。
    * 与 polygon_mode 一样只在绑了多边形模式几何着色器的绘制上填，只有它读，按
    * 下标掩码不会因此多写推常量。 */
   struct {
      float constant;
      float slope;
      float clamp;
      uint32_t float_r;
      float ndc_min;
   } polygon_mode_depth_bias;

   /* 多边形模式几何着色器读的展开标志开关：图元重启的展开内核为这次绘制另存了
    * 对调标志时为 1，否则为 0（取值与含义见 panvk_polygon_mode_gs.h 的
    * panvk_polygon_mode_swapped_flags）。线模式的生成器为 1 时才去读标志区。与
    * polygon_mode 一样只在绑了多边形模式几何着色器的绘制上填，只有它读，按下标
    * 掩码不会因此多写推常量。这个字把上一组补齐到 8 字节，后面的字段（如果有）
    * 按 FAU 字对齐。 */
   struct {
      uint32_t swapped_flags;
   } polygon_mode_restart;
#endif

#if PAN_ARCH < 9
   /* gl_Layer on Bifrost is a bit of hack. We have to issue one draw per
    * layer, and filter primitives at the VS level.
    */
   int32_t layer_id;

   struct {
      aligned_u64 sets[PANVK_DESC_TABLE_GFX_COUNT];
   } desc;
#endif

   /* rk3588gpu-win：网格与任务阶段读的一项。任务段与网格主段都是计算变体，光栅段是顶点
    * 变体，推常量都按图形 sysval 打包（见变体的 is_task 与 is_mesh），不按
    * info.stage 选状态。本次绘制与当前批的其余参数由命令流写进 heap 起点的网格
    * 控制块（panvk_mesh_plan.h 的 struct panvk_mesh_ctrl），不从 sysval 取。
    */
   struct {
      /* 本队列 poly heap 描述符单元的 GPU 地址，即 struct poly_heap 的起点；各段
       * 再按描述单元的 base 字段读 heap 本体起点。 */
      aligned_u64 heap_cell;
   } mesh;

   /* rk3588gpu-win：深度范围测试的两个界限，片元着色器序言读它们判当前深度。
    * 取值来路是 Vulkan 动态状态 ds.depth.bounds_test.min/max，绘制准备在
    * MESA_VK_DYNAMIC_DS_DEPTH_BOUNDS_TEST_BOUNDS 变脏时重填（见
    * panvk_vX_cmd_draw.c 的 cmd_prepare_draw_sysvals）。
    *
    * 放在结构的末尾，不改动前面任何字段的偏移：偏移改变会让序列化的旧着色器
    * 二进制按旧偏移读系统值，必须同时递增着色器二进制格式版本；本项由 D3D12
    * 前端单独填，Vulkan 驱动那一档没有着色器读这个偏移，导出与行为不变。
    */
   struct {
      float min, max;
   } depth_bounds;
} __attribute__((aligned(FAU_WORD_SIZE)));

static_assert(offsetof(struct panvk_graphics_sysvals, blend) == 0,
              "panvk_graphics_sysvals::blend must be at the start");
static_assert(offsetof(struct panvk_graphics_sysvals, common) ==
                 offsetof(struct panvk_common_sysvals, common),
              "Common sysvals must be at the same offset everywhere");
static_assert((sizeof(struct panvk_graphics_sysvals) % FAU_WORD_SIZE) == 0,
              "struct panvk_graphics_sysvals must be 8-byte aligned");
#if PAN_ARCH < 9
static_assert((offsetof(struct panvk_graphics_sysvals, desc) % FAU_WORD_SIZE) ==
                 0,
              "panvk_graphics_sysvals::desc must be 8-byte aligned");
#endif

struct panvk_compute_sysvals {
   struct {
      uint32_t x, y, z;
   } base;

   uint32_t _pad;

   /* This must be at the same offset for both compute and graphics */
   struct panvk_common_sysvals_inner common;

   struct {
      uint32_t x, y, z;
   } num_work_groups;
   struct {
      uint32_t x, y, z;
   } local_group_size;

   /* rk3588gpu-win：非对齐派发在 x 方向的调用者个数。带
    * VK_SHADER_CREATE_UNALIGNED_DISPATCH_BIT_MESA 编译的计算着色器在入口处读它：
    * gl_GlobalInvocationID.x 不小于它的调用者直接返回（见
    * panvk_nir_lower_unaligned_dispatch.c）。其余派发写 UINT32_MAX。 */
   uint32_t unaligned_invocations_x;

#if PAN_ARCH < 9
   uint32_t _pad1;

   struct {
      aligned_u64 sets[PANVK_DESC_TABLE_COMPUTE_COUNT];
   } desc;
#endif

   /* rk3588gpu-win：光追管线计算着色器读的命令结构的 64 位地址
    * （VkTraceRaysIndirectCommand2KHR：四份着色器表的地址、大小、步长与三个维度）。
    * 由 vkCmdTraceRays* 的准备写入，着色器经推常量区按本字段的偏移读取
    * （panvk_nir_rt_load.c 的 panvk_nir_rt_load_table）。本字段的偏移由调用方
    * 经 panvk_rt_compile_options::table_addr_offset 交入，不受 PAN_ARCH 影响。
    *
    * 放在结构的末尾，不改动前面任何字段的偏移：已有的计算着色器按旧偏移读系统值，
    * 不受本项影响。 */
   uint64_t rt_table_addr;
} __attribute__((aligned(FAU_WORD_SIZE)));

static_assert(offsetof(struct panvk_compute_sysvals, common) ==
                 offsetof(struct panvk_common_sysvals, common),
              "Common sysvals must be at the same offset everywhere");
static_assert((sizeof(struct panvk_compute_sysvals) % FAU_WORD_SIZE) == 0,
              "struct panvk_compute_sysvals must be 8-byte aligned");
#if PAN_ARCH < 9
static_assert((offsetof(struct panvk_compute_sysvals, desc) % FAU_WORD_SIZE) ==
                 0,
              "panvk_compute_sysvals::desc must be 8-byte aligned");
#endif

/* This is not the final offset in the push constant buffer (AKA FAU), but
 * just a magic offset we use before packing push constants so we can easily
 * identify the type of push constant (driver sysvals vs user push constants).
 */
#define SYSVALS_PUSH_CONST_BASE MAX_PUSH_CONSTANTS_SIZE

#define common_sysval_size(__name)                                             \
   sizeof(((struct panvk_common_sysvals *)NULL)->common.__name)

#define graphics_sysval_size(__name)                                           \
   sizeof(((struct panvk_graphics_sysvals *)NULL)->__name)

#define compute_sysval_size(__name)                                            \
   sizeof(((struct panvk_compute_sysvals *)NULL)->__name)

#define sysval_size(__ptype, __name) __ptype##_sysval_size(__name)

#define common_sysval_offset(__name)                                           \
   offsetof(struct panvk_common_sysvals, common.__name)

#define graphics_sysval_offset(__name)                                         \
   offsetof(struct panvk_graphics_sysvals, __name)

#define compute_sysval_offset(__name)                                          \
   offsetof(struct panvk_compute_sysvals, __name)

#define sysval_offset(__ptype, __name) __ptype##_sysval_offset(__name)

#define sysval_entry_size(__ptype, __name)                                     \
   sizeof(((struct panvk_##__ptype##_sysvals *)NULL)->__name[0])

#define sysval_entry_offset(__ptype, __name, __idx)                            \
   (sysval_offset(__ptype, __name) +                                           \
    (sysval_entry_size(__ptype, __name) * __idx))

#define sysval_fau_start(__ptype, __name)                                      \
   (sysval_offset(__ptype, __name) / FAU_WORD_SIZE)

#define sysval_fau_end(__ptype, __name)                                        \
   ((sysval_offset(__ptype, __name) + sysval_size(__ptype, __name) - 1) /      \
    FAU_WORD_SIZE)

#define sysval_fau_entry_start(__ptype, __name, __idx)                         \
   (sysval_entry_offset(__ptype, __name, __idx) / FAU_WORD_SIZE)

#define sysval_fau_entry_end(__ptype, __name, __idx)                           \
   ((sysval_entry_offset(__ptype, __name, __idx + 1) - 1) / FAU_WORD_SIZE)

#define shader_remapped_fau_offset(__shader, __kind, __offset)                 \
   ((FAU_WORD_SIZE * BITSET_PREFIX_SUM((__shader)->fau.used_##__kind,          \
                                       (__offset) / FAU_WORD_SIZE)) +          \
    ((__offset) % FAU_WORD_SIZE))

#define shader_remapped_sysval_offset(__shader, __offset)                      \
   shader_remapped_fau_offset(__shader, sysvals, __offset)

#define shader_remapped_push_const_offset(__shader, __offset)                  \
   (((__shader)->fau.sysval_count * FAU_WORD_SIZE) +                     \
    shader_remapped_fau_offset(__shader, push_consts, __offset))

#define shader_use_sysval(__shader, __ptype, __name)                           \
   BITSET_SET_RANGE((__shader)->fau.used_sysvals,                              \
                    sysval_fau_start(__ptype, __name),                         \
                    sysval_fau_end(__ptype, __name))

#define shader_uses_sysval(__shader, __ptype, __name)                          \
   BITSET_TEST_RANGE((__shader)->fau.used_sysvals,                             \
                     sysval_fau_start(__ptype, __name),                        \
                     sysval_fau_end(__ptype, __name))

#define shader_uses_sysval_entry(__shader, __ptype, __name, __idx)             \
   BITSET_TEST_RANGE((__shader)->fau.used_sysvals,                             \
                     sysval_fau_entry_start(__ptype, __name, __idx),           \
                     sysval_fau_entry_end(__ptype, __name, __idx))

#define shader_use_sysval_range(__shader, __base, __range)                     \
   BITSET_SET_RANGE((__shader)->fau.used_sysvals, (__base) / FAU_WORD_SIZE,    \
                    ((__base) + (__range) - 1) / FAU_WORD_SIZE)

#define shader_use_push_const_range(__shader, __base, __range)                 \
   BITSET_SET_RANGE((__shader)->fau.used_push_consts,                          \
                    (__base) / FAU_WORD_SIZE,                                  \
                    ((__base) + (__range) - 1) / FAU_WORD_SIZE)

#define load_sysval(__b, __ptype, __bitsz, __name)                             \
   nir_load_push_constant(                                                     \
      __b, sysval_size(__ptype, __name) / ((__bitsz) / 8), __bitsz,            \
      nir_imm_int(__b, sysval_offset(__ptype, __name)),                        \
      .base = SYSVALS_PUSH_CONST_BASE)

#define load_sysval_entry(__b, __ptype, __bitsz, __name, __dyn_idx)            \
   nir_load_push_constant(                                                     \
      __b, sysval_entry_size(__ptype, __name) / ((__bitsz) / 8), __bitsz,      \
      nir_imul_imm(__b, __dyn_idx, sysval_entry_size(__ptype, __name)),        \
      .base = SYSVALS_PUSH_CONST_BASE + sysval_offset(__ptype, __name),        \
      .range = sysval_size(__ptype, __name))

#if PAN_ARCH < 9
enum panvk_bifrost_desc_table_type {
   PANVK_BIFROST_DESC_TABLE_INVALID = -1,

   /* UBO is encoded on 8 bytes */
   PANVK_BIFROST_DESC_TABLE_UBO = 0,

   /* Images are using a <3DAttributeBuffer,Attribute> pair, each
    * of them being stored in a separate table. */
   PANVK_BIFROST_DESC_TABLE_IMG,

   /* Texture and sampler are encoded on 32 bytes */
   PANVK_BIFROST_DESC_TABLE_TEXTURE,
   PANVK_BIFROST_DESC_TABLE_SAMPLER,

   PANVK_BIFROST_DESC_TABLE_COUNT,
};
#endif

#define COPY_DESC_HANDLE(table, idx)           ((table << 28) | (idx))
#define COPY_DESC_HANDLE_EXTRACT_INDEX(handle) ((handle) & BITFIELD_MASK(28))
#define COPY_DESC_HANDLE_EXTRACT_TABLE(handle) ((handle) >> 28)

#define MAX_COMPUTE_SYSVAL_FAUS                                                \
   (sizeof(struct panvk_compute_sysvals) / FAU_WORD_SIZE)
#define MAX_GFX_SYSVAL_FAUS                                                    \
   (sizeof(struct panvk_graphics_sysvals) / FAU_WORD_SIZE)
#define MAX_SYSVAL_FAUS     MAX2(MAX_COMPUTE_SYSVAL_FAUS, MAX_GFX_SYSVAL_FAUS)
#define MAX_PUSH_CONST_FAUS (MAX_PUSH_CONSTANTS_SIZE / FAU_WORD_SIZE)

struct panvk_shader_fau_info {
   BITSET_DECLARE(used_sysvals, MAX_SYSVAL_FAUS);
   BITSET_DECLARE(used_push_consts, MAX_PUSH_CONST_FAUS);
   uint32_t sysval_count;
   uint32_t total_count;
};

struct panvk_shader_desc_info {
   uint32_t used_set_mask;

#if PAN_ARCH < 9
   struct {
      uint32_t map[MAX_DYNAMIC_UNIFORM_BUFFERS];
      uint32_t count;
   } dyn_ubos;
   struct {
      uint32_t map[MAX_DYNAMIC_STORAGE_BUFFERS];
      uint32_t count;
   } dyn_ssbos;
   struct {
      struct panvk_priv_mem map;
      uint32_t count[PANVK_BIFROST_DESC_TABLE_COUNT];
   } others;
#else
   struct {
      uint32_t map[MAX_DYNAMIC_BUFFERS];
      uint32_t count;
   } dyn_bufs;
   uint32_t fs_varying_attr_desc_count;
#endif
};

struct panvk_shader_variant {
   struct pan_shader_info info;

   union {
      struct {
         struct pan_compute_dim local_size;
      } cs;

      struct {
         struct pan_earlyzs_lut earlyzs_lut;
         uint32_t input_attachment_read;

         /* rk3588gpu-win：声明为平直插值的输入槽（VARYING_SLOT 编号的位掩码，
          * panvk_fs_flat_input_slots）。绘制时交给几何链的
          * poly_geometry_params::flat_outputs，多边形模式的换法按它让平直输出取
          * 原三角形 provoking 顶点的值。随着色器序列化。 */
         uint64_t flat_inputs;
      } fs;
   };

   struct panvk_shader_desc_info desc_info;

   struct panvk_shader_fau_info fau;

   const void *bin_ptr;
   uint32_t bin_size;
   bool own_bin;

   /* rk3588gpu-win：二进制的 64 位散列（XXH64），速率表的键的一部分。每次给 bin_ptr
    * 赋值的地方同时算它，编译与反序列化（管线缓存命中）两条路都算，同一个二进制
    * 在两条路上得到同一个散列。拆分不生效时（设备上的开关为 false）不算，恒为 0。 */
   uint64_t bin_hash;

   struct panvk_priv_mem code_mem;

#if PAN_ARCH < 9
   struct panvk_priv_mem rsd;
#else
   union {
      struct panvk_priv_mem spd;
      struct {
#if PAN_ARCH < 12
         struct panvk_priv_mem pos_points;
         struct panvk_priv_mem pos_triangles;
         struct panvk_priv_mem var;
#else
         struct panvk_priv_mem all_points;
         struct panvk_priv_mem all_triangles;
#endif
      } spds;
   };
#endif

   const char *nir_str;
   const char *asm_str;

   /* rk3588gpu-win：这一变体来自几何着色器。四段的 info.stage 是计算（主 GS、
    * count、pre-GS）或顶点（rast），推常量打包不能按 info.stage 选状态，要看这个
    * 标志。poly_gs_variant 是它在四段里的序号。新建与反序列化之后都由
    * panvk_shader_set_gs_variant_flags 置上。
    */
   bool is_poly_gs;
   uint32_t poly_gs_variant;

   /* rk3588gpu-win：这一变体来自细分阶段。外壳着色器只有一个变体，编成计算程序；域
    * 着色器的两个变体里，硬件变体作 IDVS 的顶点着色器，软件变体按软件顶点着色器
    * 的编法走计算路径。两者的 info.stage 分别是计算与顶点，推常量打包不能按
    * info.stage 选状态，要看这两个标志。poly_tess_variant 是变体序号，域着色器的
    * 硬件变体是 0、软件变体是 1，推常量按它取槽。新建与反序列化之后都由
    * panvk_shader_set_tess_variant_flags 置上。
    */
   bool is_poly_tcs;
   bool is_poly_tes;
   uint32_t poly_tess_variant;

   /* rk3588gpu-win：这一变体来自网格着色器模拟的两段之一（枚举 panvk_ms_variant）。主段
    * 的 info.stage 是计算、光栅段是顶点，推常量打包不能按 info.stage 选状态，要看这个
    * 标志：两段都读图形 sysval。新建与反序列化之后都由
    * panvk_shader_set_ms_variant_flags 置上。
    */
   bool is_mesh;

   /* rk3588gpu-win：这一变体来自任务着色器（枚举 panvk_ts_variant）。任务段降成一个
    * 计算变体，info.stage 是计算，推常量打包不能按 info.stage 选状态，要看这个
    * 标志：任务段读图形 sysval。新建与反序列化之后都由
    * panvk_shader_set_task_variant_flags 置上。
    */
   bool is_task;
};

enum panvk_vs_variant {
   /* Hardware vertex shader, when next stage is fragment */
   PANVK_VS_VARIANT_HW,

   /* rk3588gpu-win：软件顶点着色器，下一阶段是几何或带流输出时编。按 VERTEX
    * 阶段、no_idvs 编，由 RUN_COMPUTE 派发，输出写进顶点输出缓冲。 */
   PANVK_VS_VARIANT_SW,

   PANVK_VS_VARIANTS,
};

/* rk3588gpu-win：域着色器也用这两个变体（照 hk 的 HK_VS_VARIANTS）。硬件
 * 变体是 IDVS 的顶点着色器；软件变体按软件顶点着色器的编法走计算路径，下一阶段
 * 有几何着色器、或域着色器自己带流输出时才编。
 */
#define PANVK_TES_VARIANT_HW PANVK_VS_VARIANT_HW
#define PANVK_TES_VARIANT_SW PANVK_VS_VARIANT_SW
#define PANVK_TES_VARIANTS   PANVK_VS_VARIANTS

/* rk3588gpu-win：几何着色器四段，次序照 hk 的 hk_gs_variant。 */
enum panvk_gs_variant {
   /* 光栅化用的硬件顶点着色器 */
   PANVK_GS_VARIANT_RAST,

   /* 主 GS（计算） */
   PANVK_GS_VARIANT_MAIN,

   /* count（计算），静态数量时为空 */
   PANVK_GS_VARIANT_COUNT,

   /* pre-GS（计算） */
   PANVK_GS_VARIANT_PRE,

   PANVK_GS_VARIANTS,
};

/* rk3588gpu-win：网格着色器模拟的两段。次序照几何着色器的 PANVK_GS_VARIANT_RAST 排在 0
 * 号：绘制准备按"最后一个光栅化前的变体"取 0 号那一段，光栅段就是它。
 */
enum panvk_ms_variant {
   /* 光栅化用的硬件顶点着色器，驱动按输出槽生成 */
   PANVK_MS_VARIANT_RAST,

   /* 主段：应用的网格着色器降成的计算着色器 */
   PANVK_MS_VARIANT_MAIN,

   PANVK_MS_VARIANTS,
};

/* rk3588gpu-win：任务着色器的变体。payload 放在 heap 上的任务记录里、派生的组数写在
 * 记录头，整段就是一个计算程序，没有光栅段。
 */
enum panvk_ts_variant {
   /* 主段：应用的任务着色器降成的计算着色器 */
   PANVK_TS_VARIANT_MAIN,

   PANVK_TS_VARIANTS,
};

struct panvk_shader {
   struct vk_shader vk;

   /* rk3588gpu-win：poly 拆段的结果。四段的 poly_gs_info 相同，所以放在着色器上
    * 一份，不按变体重复。非几何着色器为全 0。 */
   struct poly_gs_info gs_info;

   /* rk3588gpu-win：这个几何着色器是设备级缓存里的内部直通着色器，不是应用
    * 绑的。绑它时按"没有应用的几何着色器"处理：几何统计不累加（照 hk 的
    * api_gs），绘制路径仍然走派发链。 */
   bool is_passthrough;

   /* rk3588gpu-win：这个几何着色器是多边形模式几何着色器（设备级缓存里的
    * 内部着色器，is_passthrough 也为真）。绑定与解绑由 cmd_gs_bind_polygon_mode
    * 一手管理，cmd_gs_bind_passthrough 见到它就不动；片元着色器的朝向开关
    * （fs_polygon_mode.facing）按它置 1。 */
   bool is_polygon_mode;

   /* 应用几何着色器的多边形模式变体（panvk_polygon_mode_gs.h 的
    * enum panvk_polygon_mode_app_gs_variant 为下标）：输出三角形带的应用几何着色器
    * 在打开 fillModeNonSolid 时一起编出 LINE 与 POINT 两份，归这个着色器所有，
    * 随它销毁、随它序列化。编不出来或不需要时为 NULL。
    *
    * 变体是一个几何着色器对象：is_polygon_mode 为真、is_passthrough 为假（它就是
    * 应用的几何着色器，资源表、推常量与几何统计都照应用的算），
    * polygon_mode_parent 指回这个着色器。变体只有自己的 rast 与主 GS 两段；count
    * 与 pre-GS 两段不编也不序列化，panvk_shader_gs_variant 取这个着色器的那两段
    * （几何统计与图元生成查询数的是换法之前的三角形）。变体的 variants[] 里这两段
    * 是空的，按段取几何着色器的变体一律经 panvk_shader_gs_variant。 */
   struct panvk_shader *polygon_mode_variants[2];
   const struct panvk_shader *polygon_mode_parent;

   /* rk3588gpu-win：顶点着色器上直通几何着色器的键要的几项。编译时从 NIR 取
    * 一份，因为 NIR 随后由编译框架释放。xfb_info 按 output_count 变长，单独分配；
    * 没有流输出时为 NULL。 */
   uint8_t clip_distance_array_size;
   uint8_t cull_distance_array_size;
   /* 各缓冲的 dword 步长，16 位：D3D12 的合法步长到 2048 字节（512 个 dword），
    * 8 位只能表示到 1020 字节，1024 起的步长会被截成 0（见 panvk_vX_shader_variants.c 的
    * panvk_shader_save_xfb_info）。 */
   uint16_t xfb_stride[MAX_XFB_BUFFERS];
   nir_xfb_info *xfb_info;

   /* rk3588gpu-win：这个顶点阶段（顶点着色器或域着色器）写内存（存储缓冲、
    * 原子、图像写）。取自 NIR 的 nir_shader_info::writes_memory，同样要在编译框架
    * 释放 NIR 之前存一份。绘制时按它选路：应用打开 vertexPipelineStoresAndAtomics
    * 时，写内存的顶点阶段绑直通几何着色器走计算路径（见 panvk_vs_sidefx.h）。
    * 跟着着色器序列化，管道缓存命中后读回的着色器也要能选路。 */
   bool writes_memory;

   /* 这个顶点阶段（顶点着色器或域着色器）用了结果取决于通道组成的子组运算
    * （panvk_nir_uses_lane_dependent_subgroup_ops），并且编译时物理设备报告的
    * subgroupSupportedStages 含这个阶段。只在阶段位含该阶段时置位，与 writes_memory
    * 只在能力打开时收集同理：置位的着色器一定编了软件变体，绘制时按它选路
    * （panvk_vs_compute_route_needed）。阶段位不含该阶段时保持假，着色器按硬件
    * 顶点着色编，读回到阶段位含该阶段的进程里也不会去找没编的软件变体。跟着
    * 着色器序列化。 */
   bool uses_lane_ops;
   /* rk3588gpu-win：片元段读重心坐标与按顶点读的输入，编制时算出（见
    * panvk_nir_lower_fs_bary.h 的两个查询）。绘制时按它们选路
    * （panvk_bary_route.h），同批编译里按 struct panvk_bary_fs_info 传给后面的
    * 阶段。跟着着色器序列化：管线缓存命中后读回的片元着色器也要能选路。 */
   bool reads_barycentric;
   uint64_t bary_per_vertex_slots;
   uint64_t bary_varying_mask;

   /* rk3588gpu-win：细分的静态信息（域、间隔、绕向、点模式）与外壳着色器的
    * 输出布局。外壳与域着色器各存一份信息，合并见 panvk_tess_info_merge；非细分
    * 阶段为全 0。跟着着色器序列化：管道缓存命中后读回的着色器也要能填
    * poly_tess_params。定义见 panvk_tess.h。 */
   struct panvk_tess_info tess_info;
   struct panvk_tess_layout tess_layout;

   /* 编译这个着色器时的编译环境（已启用特性、最大着色核号、两个调试开关与子组
    * 阶段位（subgroupSupportedStages），见 panvk_shader_compile_env.h）。序列化时写在阶段号之后；读回时与当前设备的
    * 编译环境比对，不同即拒绝。驱动内部按二进制建的着色器为全 0，不序列化。 */
   struct panvk_shader_compile_env compile_env;

   /* rk3588gpu-win：网格着色器的输出槽布局（panvk_mesh_layout.h）。主段降低时算出并记下
    * 各槽的分量类型与 16 位位，光栅段与命令录制读同一份。两段共用，所以放在着色器
    * 上，不按变体重复。随着色器序列化：管线缓存命中后读回的光栅段与命令录制也要按
    * 同一份布局取值。非网格着色器为全 0。 */
   struct panvk_mesh_layout mesh_layout;

   /* rk3588gpu-win：网格着色器按有无任务段编两种（编译时由
    * VK_SHADER_CREATE_NO_TASK_SHADER_BIT_EXT 决定）。有任务段的一版从任务记录还原
    * 组号并读 payload，另一版按控制块的 grid 还原、payload 读成 0，两版的二进制
    * 不同。绑定的任务段与网格段必须一致（绘制时核对），所以随二进制序列化。非网格
    * 着色器为假。
    */
   bool mesh_has_task;

   /* rk3588gpu-win：应用的任务着色器的 payload 字节数（没有 payload 时是 0）。命令录制
    * 按它算任务记录的步长（panvk_mesh_plan.h 的 panvk_mesh_task_stride）。随二进制
    * 序列化：管线缓存命中后读回的任务着色器也要能算步长。非任务着色器为 0。
    */
   uint32_t task_payload_B;

   struct panvk_shader_variant variants[];
};

static inline unsigned
panvk_shader_num_variants(mesa_shader_stage stage)
{
   /* rk3588gpu-win：域着色器与顶点着色器一样编两个变体（硬件、软件） */
   if (stage == MESA_SHADER_VERTEX || stage == MESA_SHADER_TESS_EVAL)
      return PANVK_VS_VARIANTS;

   if (stage == MESA_SHADER_GEOMETRY)
      return PANVK_GS_VARIANTS;

   /* rk3588gpu-win：网格着色器编光栅段与主段两份 */
   if (stage == MESA_SHADER_MESH)
      return PANVK_MS_VARIANTS;

   /* rk3588gpu-win：任务阶段只有主段一份，编成计算程序 */
   if (stage == MESA_SHADER_TASK)
      return PANVK_TS_VARIANTS;

   return 1;
}

/* clang-format off */
static const char *panvk_vs_shader_variant_name[] = {
   [PANVK_VS_VARIANT_HW] = NULL,
   [PANVK_VS_VARIANT_SW] = "Software",
};

static const char *panvk_gs_shader_variant_name[] = {
   [PANVK_GS_VARIANT_RAST] = "Rasterization",
   [PANVK_GS_VARIANT_MAIN] = "Main",
   [PANVK_GS_VARIANT_COUNT] = "Count",
   [PANVK_GS_VARIANT_PRE] = "Pre-GS",
};

static const char *panvk_ms_shader_variant_name[] = {
   [PANVK_MS_VARIANT_RAST] = "Rasterization",
   [PANVK_MS_VARIANT_MAIN] = "Main",
};

static const char *panvk_ts_shader_variant_name[] = {
   [PANVK_TS_VARIANT_MAIN] = "Main",
};
/* clang-format on */

static inline const char *
panvk_shader_variant_name(const struct panvk_shader *shader,
                          struct panvk_shader_variant *variant)
{
   unsigned i = variant - shader->variants;
   assert(i < panvk_shader_num_variants(shader->vk.stage));

   if (shader->vk.stage == MESA_SHADER_VERTEX ||
       shader->vk.stage == MESA_SHADER_TESS_EVAL) {
      assert(i < ARRAY_SIZE(panvk_vs_shader_variant_name));
      return panvk_vs_shader_variant_name[i];
   }

   if (shader->vk.stage == MESA_SHADER_GEOMETRY) {
      assert(i < ARRAY_SIZE(panvk_gs_shader_variant_name));
      return panvk_gs_shader_variant_name[i];
   }

   if (shader->vk.stage == MESA_SHADER_MESH) {
      assert(i < ARRAY_SIZE(panvk_ms_shader_variant_name));
      return panvk_ms_shader_variant_name[i];
   }

   if (shader->vk.stage == MESA_SHADER_TASK) {
      assert(i < ARRAY_SIZE(panvk_ts_shader_variant_name));
      return panvk_ts_shader_variant_name[i];
   }

   assert(panvk_shader_num_variants(shader->vk.stage) == 1);

   return NULL;
}

static inline const struct panvk_shader_variant *
panvk_shader_only_variant(const struct panvk_shader *shader)
{
   if (!shader)
      return NULL;

   assert(panvk_shader_num_variants(shader->vk.stage) == 1);
   return &shader->variants[0];
}

static inline const struct panvk_shader_variant *
panvk_shader_hw_variant(const struct panvk_shader *shader)
{
   if (!shader)
      return NULL;

   return &shader->variants[0];
}

/* rk3588gpu-win：按变体取几何着色器的一段。没有的段（静态数量的 count）返回的
 * 变体 bin_size 为 0。应用几何着色器的多边形模式变体的 count 与 pre-GS 两段取它
 * 所属的应用几何着色器的（见 panvk_shader 的 polygon_mode_variants）。 */
static inline const struct panvk_shader_variant *
panvk_shader_gs_variant(const struct panvk_shader *shader,
                        enum panvk_gs_variant variant)
{
   assert(shader != NULL &&
          shader->vk.stage == MESA_SHADER_GEOMETRY &&
          variant < PANVK_GS_VARIANTS);

   if (shader->polygon_mode_parent != NULL &&
       (variant == PANVK_GS_VARIANT_COUNT || variant == PANVK_GS_VARIANT_PRE))
      return &shader->polygon_mode_parent->variants[variant];

   return &shader->variants[variant];
}

/* rk3588gpu-win：按变体取网格着色器的一段。 */
static inline const struct panvk_shader_variant *
panvk_shader_ms_variant(const struct panvk_shader *shader,
                        enum panvk_ms_variant variant)
{
   assert(shader != NULL && shader->vk.stage == MESA_SHADER_MESH &&
          variant < PANVK_MS_VARIANTS);

   return &shader->variants[variant];
}

/* rk3588gpu-win：几何着色器四段共用的集合掩码。描述符降低在 poly 拆段之前只做
 * 一次，四段的收集结果相同；取并集是防止某一段将来单独多用一个集合时漏掉推送
 * 描述符或资源表项。
 */
static inline uint32_t
panvk_shader_gs_used_set_mask(const struct panvk_shader *shader)
{
   assert(shader != NULL && shader->vk.stage == MESA_SHADER_GEOMETRY);

   uint32_t mask = 0;

   for (unsigned i = 0; i < PANVK_GS_VARIANTS; i++)
      mask |= panvk_shader_gs_variant(shader, i)->desc_info.used_set_mask;

   return mask;
}

/* rk3588gpu-win：按变体取顶点着色器的变体。 */
static inline const struct panvk_shader_variant *
panvk_shader_vs_variant(const struct panvk_shader *shader,
                        enum panvk_vs_variant variant)
{
   assert(shader != NULL &&
          shader->vk.stage == MESA_SHADER_VERTEX &&
          variant < PANVK_VS_VARIANTS);

   return &shader->variants[variant];
}

/* rk3588gpu-win：按变体取域着色器的变体。两个变体与顶点着色器同名、同序。 */
static inline const struct panvk_shader_variant *
panvk_shader_tes_variant(const struct panvk_shader *shader,
                         enum panvk_vs_variant variant)
{
   assert(shader != NULL &&
          shader->vk.stage == MESA_SHADER_TESS_EVAL &&
          variant < PANVK_TES_VARIANTS);

   return &shader->variants[variant];
}

/* rk3588gpu-win：这一变体的推常量按图形 sysval 打包，读它的作业在顶点分块子队列上。
 * 几何、细分的软件变体与网格、任务的主段都是软件变体或计算作业，info.stage 是
 * 计算，不能按它选状态与子队列，要看这一判定；顶点与片段阶段按 info.stage 就能
 * 分辨，不在其中。这几个标记来自着色器阶段，序列化读回之后同样置上，所以缓存
 * 命中时判定不变。
 */
static inline bool
panvk_shader_variant_uses_gfx_sysvals(const struct panvk_shader_variant *v)
{
   return v->is_poly_gs || v->is_poly_tcs || v->is_poly_tes || v->is_mesh ||
          v->is_task;
}

/* rk3588gpu-win：细分的静态信息、输出布局、两个软件变体的判据在
 * panvk_tess.h；那里不碰设备，离线单测直接调。
 */

/* rk3588gpu-win：给几何着色器的四个变体打上"来自 GS"的标记。新建与反序列化
 * 之后各调一次。标记从着色器阶段与变体序号推出，不进序列化。
 */
static inline void
panvk_shader_set_gs_variant_flags(struct panvk_shader *shader)
{
   if (shader->vk.stage != MESA_SHADER_GEOMETRY)
      return;

   for (unsigned i = 0; i < PANVK_GS_VARIANTS; i++) {
      shader->variants[i].is_poly_gs = true;
      shader->variants[i].poly_gs_variant = i;
   }
}

/* rk3588gpu-win：给网格着色器的两个变体打上"来自网格"的标记。新建与反序列化之后各调
 * 一次。标记从着色器阶段推出，不进序列化。
 */
static inline void
panvk_shader_set_ms_variant_flags(struct panvk_shader *shader)
{
   if (shader->vk.stage != MESA_SHADER_MESH)
      return;

   for (unsigned i = 0; i < PANVK_MS_VARIANTS; i++)
      shader->variants[i].is_mesh = true;
}

/* rk3588gpu-win：给任务着色器的变体打上"来自任务段"的标记。新建与反序列化之后各调一次。
 * 标记从着色器阶段推出，不进序列化。
 */
static inline void
panvk_shader_set_task_variant_flags(struct panvk_shader *shader)
{
   if (shader->vk.stage != MESA_SHADER_TASK)
      return;

   for (unsigned i = 0; i < PANVK_TS_VARIANTS; i++)
      shader->variants[i].is_task = true;
}

/* rk3588gpu-win：给细分两个阶段的变体打上"来自细分"的标记与变体序号。新建与反序列化
 * 之后各调一次。标记从着色器阶段与变体序号推出，不进序列化。
 */
static inline void
panvk_shader_set_tess_variant_flags(struct panvk_shader *shader)
{
   if (shader->vk.stage == MESA_SHADER_TESS_CTRL) {
      assert(panvk_shader_num_variants(MESA_SHADER_TESS_CTRL) == 1);
      shader->variants[0].is_poly_tcs = true;
      shader->variants[0].poly_tess_variant = 0;
   } else if (shader->vk.stage == MESA_SHADER_TESS_EVAL) {
      for (unsigned i = 0; i < PANVK_TES_VARIANTS; i++) {
         shader->variants[i].is_poly_tes = true;
         shader->variants[i].poly_tess_variant = i;
      }
   }
}

static inline uint64_t
panvk_shader_variant_get_dev_addr(const struct panvk_shader_variant *shader)
{
   return shader != NULL ? panvk_priv_mem_dev_addr(shader->code_mem) : 0;
}

#define panvk_shader_foreach_variant(__shader, __var)                          \
   for (struct panvk_shader_variant *__var = (__shader)->variants;             \
        __var < (__shader)->variants +                                         \
                   panvk_shader_num_variants((__shader)->vk.stage);            \
        ++__var)

#if PAN_ARCH < 9
struct panvk_shader_link {
   struct {
      struct panvk_priv_mem attribs;
   } vs, fs;
   unsigned buf_strides[PANVK_VARY_BUF_MAX];
};

VkResult panvk_per_arch(link_shaders)(struct panvk_pool *desc_pool,
                                      const struct panvk_shader_variant *vs,
                                      const struct panvk_shader_variant *fs,
                                      struct panvk_shader_link *link);

static inline void
panvk_shader_link_cleanup(struct panvk_shader_link *link)
{
   panvk_pool_free_mem(&link->vs.attribs);
   panvk_pool_free_mem(&link->fs.attribs);
}
#endif

bool panvk_per_arch(nir_lower_input_attachment_loads)(
   nir_shader *nir,
   const struct vk_graphics_pipeline_state *state,
   uint32_t *input_attachment_read_out);

void panvk_per_arch(nir_lower_descriptors)(
   nir_shader *nir, struct panvk_device *dev,
   const struct vk_pipeline_robustness_state *rs, uint32_t set_layout_count,
   struct vk_descriptor_set_layout *const *set_layouts,
   const struct vk_graphics_pipeline_state *state,
   struct panvk_shader_desc_info *desc_info);

/* This a stripped-down version of panvk_shader for internal shaders that
 * are managed by vk_meta (blend and preload shaders). Those don't need the
 * complexity inherent to user provided shaders as they're not exposed. */
struct panvk_internal_shader {
   struct vk_shader vk;
   struct pan_shader_info info;
   struct panvk_priv_mem code_mem;

#if PAN_ARCH < 9
   struct panvk_priv_mem rsd;
#else
   struct panvk_priv_mem spd;
#endif
};

VK_DEFINE_NONDISP_HANDLE_CASTS(panvk_internal_shader, vk.base, VkShaderEXT,
                               VK_OBJECT_TYPE_SHADER_EXT)

void panvk_per_arch(compiler_lock)(void);
void panvk_per_arch(compiler_unlock)(void);

VkResult panvk_per_arch(create_internal_shader)(
   struct panvk_device *dev, nir_shader *nir,
   struct pan_compile_inputs *compiler_inputs,
   struct panvk_internal_shader **shader_out);

/* 降低并编译一个阶段的各变体，不上传；说明见 panvk_vX_shader_variants.c */
VkResult panvk_per_arch(compile_shader_variants)(
   struct panvk_device *dev, struct vk_shader_compile_info *info,
   const struct vk_graphics_pipeline_state *state,
   const uint32_t *noperspective_varyings, const bool *fs_reads_primitive_id,
   const struct vk_features *enabled_features,
   bool polygon_mode_may_be_non_fill,
   const VkAllocationCallbacks *pAllocator, struct panvk_shader **shader_out);

/* 光追管线用的两个编译入口，由 panvk_vX_rt_pipeline.c 调用；说明见
 * panvk_vX_shader.c。前者把一个光追阶段从 SPIR-V 转成 NIR 并做本驱动的预处理，
 * 后者编译驱动生成的、已经预处理过的计算着色器 NIR。 */
VkResult panvk_per_arch(rt_stage_to_nir)(
   struct panvk_device *dev, const VkPipelineShaderStageCreateInfo *stage_info,
   const void *pipeline_pNext, nir_shader **nir_out);

VkResult panvk_per_arch(compile_generated_compute)(
   struct panvk_device *dev, struct vk_shader_compile_info *info,
   const VkAllocationCallbacks *pAllocator, struct vk_shader **shader_out);

/* rk3588gpu-win：片元段编出的重心坐标信息，同一批编译里（图形管线）传给它的后一个阶段
 * （几何、域、顶点着色器）：这些阶段要按同一份走几何链，rast 段与片元段拿到的
 * 槽分配入参逐项相同。片元段不读这两类输入时三个字段都为缺省。 */
struct panvk_bary_fs_info {
   bool reads_barycentric;
   uint64_t per_vertex_slots;
   uint64_t varying_mask;
};

/* 驱动内部生成的几何着色器的种类，由生成它的调用方经编译入参传入
 * （panvk_per_arch(compile_internal_gs)）。应用的着色器一律是 NONE。 */
enum panvk_internal_gs {
   PANVK_INTERNAL_GS_NONE,
   /* 直通几何着色器（panvk_nir_passthrough_gs）。 */
   PANVK_INTERNAL_GS_PASSTHROUGH,
   /* 多边形模式几何着色器（panvk_nir_polygon_mode_gs）。 */
   PANVK_INTERNAL_GS_POLYGON_MODE,
};

/* 编译并上传一个驱动内部生成的几何着色器（kind 不为 NONE）。与 compile 回调的差别
 * 只在 kind：编译入口按它决定拆段选项，不给它编应用几何着色器的多边形模式变体。
 * key 是生成它的设备级缓存的键（panvk_passthrough_gs.h 的
 * struct panvk_passthrough_gs_key；多边形模式几何着色器传 NULL）：直通几何着色器
 * 按键里的重心坐标两项与片元段的输入掩码编出写重心坐标与副本的 rast 段。
 * 说明见 panvk_vX_shader.c */
VkResult panvk_per_arch(compile_internal_gs)(
   struct panvk_device *dev, struct vk_shader_compile_info *info,
   const struct vk_graphics_pipeline_state *state, enum panvk_internal_gs kind,
   const void *key, struct vk_shader **shader_out);

/* 编译并上传一组着色器，与 compile 回调相同，另收调用方确知的多边形模式；说明见
 * panvk_vX_shader.c */
VkResult panvk_per_arch(compile_shaders_polygon_mode)(
   struct vk_device *vk_dev, uint32_t shader_count,
   struct vk_shader_compile_info *infos,
   const struct vk_graphics_pipeline_state *state,
   const struct vk_features *enabled_features,
   bool polygon_mode_may_be_non_fill, const VkAllocationCallbacks *pAllocator,
   struct vk_shader **shaders_out);

VkResult panvk_per_arch(create_shader_from_binary)(
   struct panvk_device *dev, const struct pan_shader_info *info,
   struct pan_compute_dim local_size, const void *bin_ptr, size_t bin_size,
   struct panvk_shader **shader_out);

#endif
