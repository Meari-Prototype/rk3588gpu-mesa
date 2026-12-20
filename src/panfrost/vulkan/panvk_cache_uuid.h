/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-CC-DISK

/*
 * driver_build_sha 的输入：种子与着色器序列化布局的快照。
 *
 * driverUUID、pipelineCacheUUID 与 shaderBinaryUUID 都由 driver_build_sha 派生
 * （panvk_instance.c 的 panvk_CreateInstance）。它的输入是一段种子，再加各架构的
 * 布局快照：
 *   - Windows 的种子是 PANVK_WIN_BUILD_ID_SEED（mesa 版本号与格式版本号），
 *     其他平台的种子是驱动文件的 ELF build-id。
 *   - 布局快照逐项记下 panvk_vX_shader.c 序列化着色器时按原始字节复制的每个结构：
 *     结构的尺寸；每个成员（含嵌套结构、联合体的各成员）的偏移与尺寸；数组成员的
 *     元素尺寸与个数。嵌套结构与数组元素的结构另列一组，一直展开到标量。
 * 当快照的任何一项改变时，UUID 随之改变，应用保存的管线缓存与着色器二进制被
 * 运行时拒绝，不会按新布局读错。
 *
 * 快照仅反映布局。以下改动不改变快照，必须手工递增
 * PANVK_SHADER_BINARY_FORMAT_VERSION：
 *   - 序列化的次序或格式改变：panvk_vX_shader.c 的序列化与反序列化函数、
 *     panvk_tess.h 的 panvk_tess_serialize 增删字段、调换次序或改变字段宽度。
 *   - 成员的含义或取值的编码改变，而类型与位置不变（例如位掩码重新分配各位）。
 *     改的是 pan_shader_info 的含义时，还要重新生成预编译内核产物
 *     （-Dpan-precomp-dir 指向的目录）：产物里整块存放了 pan_shader_info。
 *   - 改变生成代码或 fau 位含义的驱动侧改动：
 *       - 系统值结构的成员次序或偏移：panvk_shader.h 的 panvk_graphics_sysvals
 *         与 panvk_compute_sysvals。这两个结构不在快照里，但 fau.used_sysvals
 *         按 FAU 字号记位并按原始字节序列化，生成的二进制按成员在结构里的偏移
 *         读取系统值；偏移改变后，旧二进制会读到别的系统值。
 *       - PanVK 的 NIR 降低：panvk_vX_shader.c、
 *         panvk_vX_nir_lower_descriptors.c 等处改变生成代码的改动。
 *   - 编译器（src/panfrost/compiler/、src/compiler/）改变生成代码的改动。
 *     Windows 的种子不含驱动文件的内容，快照也不变，不递增时三个 UUID 不变，
 *     应用保存的旧二进制会被新驱动接受。
 * 序列化新增一处按原始字节复制的结构时，同时把它加进 panvk_shader_layout_compiled
 * 的快照，并更新单测 panvk_cache_uuid 里手写的当前布局。
 */

#ifndef PANVK_CACHE_UUID_H
#define PANVK_CACHE_UUID_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "util/macros.h"
#include "util/mesa-sha1.h"

/* 着色器二进制的格式版本号。数字仅写在这一处，字符串由下面的宏生成。
 * 版本 7 起网格着色器的二进制进入格式：序列化块带裁剪与剔除距离的个数。
 * 版本 8 起顶点与域着色器在"写内存"一位之后多写一个字节：是否为结果取决于通道
 * 组成的子组运算走计算（panvk_shader 的 uses_lane_ops）。
 * 版本 9 起顶点段与片元段之间 varying 位宽的约定改变：第 10 代起两段在同一批里编时，
 * 两段都声明 mediump 浮点的部分 varying 槽改按 16 位读写（pan_nir.h 的
 * pan_nir_lower_mediump_vary16_vs）。序列化格式不变，但旧二进制的顶点段按 32 位写
 * 这些槽，与新编的片元段配对时会出现 32 位写、16 位读。
 * 版本 10 起片元着色器在各变体之前多写一个字节与两个 64 位数：是否读重心坐标、按顶点
 * 读的输入槽与重心坐标的 varying 槽（panvk_shader 的 reads_barycentric、
 * bary_per_vertex_slots、bary_varying_mask）。版本 9 的片元着色器没有这一段，按版本
 * 10 读会错位。
 * 版本 11 起编译环境在两个调试开关之后多一个字节：物理设备报告的
 * subgroupSupportedStages（panvk_shader_compile_env.h）。阶段位决定顶点与域着色器
 * 是否多编软件变体，阶段位不同的进程之间不再共用二进制。
 * 版本 12 起网格着色器在裁剪与剔除距离个数之后多写一个字节：是否按带任务段的形状
 * 编（panvk_shader 的 mesh_has_task）；任务着色器在编译环境之后写 4 个字节的 payload
 * 字节数（同结构的 task_payload_B）。图形 sysval 的 mesh 一组收窄为只剩 heap 一项，
 * 系统值的 FAU 位图随之变小。
 * 版本 13 起计算 sysval 在 local_group_size 之后多一项 unaligned_invocations_x，
 * 带 VK_SHADER_CREATE_UNALIGNED_DISPATCH_BIT_MESA 的计算着色器在入口处读它并让
 * 多出的调用者返回（panvk_nir_lower_unaligned_dispatch.c）。序列化格式不变，但
 * 旧二进制没有这一条比较，按整个工作组运行。
 * 版本 14 起编译环境在子组阶段位之后多三个字节：光追管线的遍历栈、光线查询的
 * 共享栈项数与光线生成排布/box16 的两位（panvk_shader_compile_env.h 与
 * panvk_rt_tuning.h）。三项都改变编出的着色器代码，编码不同的进程之间读回的
 * 二进制按编译环境比对拒绝。
 * 版本 15 起第三个调优字节的后两位是层级 1.2 的总开关 RK_VK_RT12（位 2 为 omm、
 * 位 3 为 ser，panvk_rt_tuning.h）。字节数不变，但同一进程在开关打开后编出的
 * 着色器与关闭时不再共用缓存与二进制。
 * 版本 16 起顶点与域着色器的流输出步长由 8 位放大成 16 位 dword（panvk_shader
 * 的 xfb_stride，直通与多边形模式几何着色器的键同步）。二进制的这一段从 4 字节
 * 变成 8 字节，旧二进制按新布局读会错位。
 * 版本 17 起第三个调优字节的后两位不再使用：层级 1.2 的两项改为随光追总开关常开，
 * 不再有 RK_VK_RT12 开关（panvk_rt_tuning.h）。字节数不变，但该字节的取值与两位的
 * 含义改变，版本 15、16 编出的二进制不按新含义解释。
 */
#define PANVK_SHADER_BINARY_FORMAT_VERSION 17

/* 两级展开：外层先把宏展开成数字，内层再把数字转成字符串 */
#define PANVK_STRINGIFY_(x) #x
#define PANVK_STRINGIFY(x)  PANVK_STRINGIFY_(x)

#define PANVK_SHADER_BINARY_FORMAT_VERSION_STRING                              \
   PANVK_STRINGIFY(PANVK_SHADER_BINARY_FORMAT_VERSION)

/* Windows 的 PE 文件没有 ELF build-id，driver_build_sha 的种子改用这个字符串
 * （连同结尾的空字符计入）。不含编译时刻与源码提交号：同一版本的源码增量构建或
 * 重新编译后种子不变。 */
#define PANVK_WIN_BUILD_ID_SEED                                                \
   "panvk-win " PACKAGE_VERSION                                                \
   " shader-format-" PANVK_SHADER_BINARY_FORMAT_VERSION_STRING

/* 快照的一项。
 *   - 结构本身：name 是结构名，offset 为 0，size 是结构的尺寸，count 为 1。
 *   - 结构的成员：name 是"结构名.成员路径"，offset 是成员在结构里的偏移。
 *     数组成员的 size 是元素的尺寸，count 是元素个数（变长数组为 0）；其他成员的
 *     size 是成员的尺寸，count 为 1。
 *   - 单独复制的成员（序列化仅复制这个成员，不复制所属的结构）：offset 记 0，
 *     因为它在所属结构里的位置不进入序列化的数据。
 * name 也计入散列：成员改名或换成另一个成员时 UUID 同样改变。 */
struct panvk_layout_field {
   const char *name;
   uint32_t offset;
   uint32_t size;
   uint32_t count;
};

struct panvk_shader_layout_snapshot {
   const struct panvk_layout_field *fields;
   uint32_t field_count;
};

#define PANVK_LAYOUT_SIZEOF(type, member) sizeof(((type *)0)->member)

#define PANVK_LAYOUT_ELEMS(type, member)                                       \
   (PANVK_LAYOUT_SIZEOF(type, member) / PANVK_LAYOUT_SIZEOF(type, member[0]))

/* 结构本身 */
#define PANVK_LAYOUT_STRUCT(type)                                              \
   {#type, 0, (uint32_t)sizeof(type), 1}

/* 标量、嵌套结构或联合体成员 */
#define PANVK_LAYOUT_MEMBER(type, member)                                      \
   {#type "." #member, (uint32_t)offsetof(type, member),                       \
    (uint32_t)PANVK_LAYOUT_SIZEOF(type, member), 1}

/* 数组成员 */
#define PANVK_LAYOUT_ARRAY(type, member)                                       \
   {#type "." #member, (uint32_t)offsetof(type, member),                       \
    (uint32_t)PANVK_LAYOUT_SIZEOF(type, member[0]),                            \
    (uint32_t)PANVK_LAYOUT_ELEMS(type, member)}

/* 单独复制的成员；单独复制的数组成员 */
#define PANVK_LAYOUT_COPY(type, member)                                        \
   {#type "." #member, 0, (uint32_t)PANVK_LAYOUT_SIZEOF(type, member), 1}

#define PANVK_LAYOUT_COPY_ARRAY(type, member)                                  \
   {#type "." #member, 0, (uint32_t)PANVK_LAYOUT_SIZEOF(type, member[0]),      \
    (uint32_t)PANVK_LAYOUT_ELEMS(type, member)}

/* 把一份快照计入散列：项数，再逐项计入名字（含结尾的空字符）、偏移、尺寸与
 * 个数。 */
static inline void
panvk_shader_binary_uuid_update_layout(
   struct mesa_sha1 *sha_ctx,
   const struct panvk_shader_layout_snapshot *layout)
{
   _mesa_sha1_update(sha_ctx, &layout->field_count,
                     sizeof(layout->field_count));

   for (uint32_t i = 0; i < layout->field_count; i++) {
      const struct panvk_layout_field *field = &layout->fields[i];
      const uint32_t values[3] = {field->offset, field->size, field->count};

      _mesa_sha1_update(sha_ctx, field->name, strlen(field->name) + 1);
      _mesa_sha1_update(sha_ctx, values, sizeof(values));
   }
}

/* 计算 driver_build_sha：先计入种子，再依次计入各份快照。散列用 mesa 的
 * _mesa_sha1_* 接口，本版本 mesa 在其内部用 BLAKE3，摘要长 SHA1_DIGEST_LENGTH
 * （32）字节。panvk_CreateInstance 与单测都调用这个函数；Windows 的种子是
 * PANVK_WIN_BUILD_ID_SEED。 */
static inline void
panvk_driver_build_sha(const void *seed, size_t seed_size,
                       const struct panvk_shader_layout_snapshot *const *layouts,
                       unsigned layout_count,
                       unsigned char sha[SHA1_DIGEST_LENGTH])
{
   struct mesa_sha1 sha_ctx;

   _mesa_sha1_init(&sha_ctx);
   _mesa_sha1_update(&sha_ctx, seed, seed_size);

   for (unsigned i = 0; i < layout_count; i++)
      panvk_shader_binary_uuid_update_layout(&sha_ctx, layouts[i]);

   _mesa_sha1_final(&sha_ctx, sha);
}

/* 把模块标识计入 pipelineCacheUUID 与 shaderBinaryUUID 的摘要。Windows 的 PE 文件
 * 没有 ELF build-id，模块标识取 init_shader_caches 所在模块文件的最后写入时间
 * （disk_cache_get_function_identifier 的摘要，换驱动包即变）。driverUUID 的来源
 * driver_build_sha 不经过这里，不随模块标识变化。 */
static inline void
panvk_cache_uuid_hash_module(struct mesa_sha1 *ctx,
                             const uint8_t module_id[SHA1_DIGEST_LENGTH])
{
   _mesa_sha1_update(ctx, module_id, SHA1_DIGEST_LENGTH);
}

/* 盘上缓存的驱动标识串（disk_cache_create 的第 2 个参数）：driver_build_sha 与
 * 模块标识的摘要，写成十六进制（SHA1_DIGEST_STRING_LENGTH - 1 个字符）。 */
static inline void
panvk_disk_cache_driver_key(
   const uint8_t driver_build_sha[SHA1_DIGEST_LENGTH],
   const uint8_t module_id[SHA1_DIGEST_LENGTH],
   char out[SHA1_DIGEST_STRING_LENGTH])
{
   struct mesa_sha1 ctx;
   uint8_t sha[SHA1_DIGEST_LENGTH];

   _mesa_sha1_init(&ctx);
   _mesa_sha1_update(&ctx, driver_build_sha, SHA1_DIGEST_LENGTH);
   _mesa_sha1_update(&ctx, module_id, SHA1_DIGEST_LENGTH);
   _mesa_sha1_final(&ctx, sha);
   _mesa_sha1_format(out, sha);
}

/* 各架构的快照，定义在 panvk_vX_cache_uuid.c。驱动链接全部五个架构（meson.build
 * 的 panvk_per_arch_libs），panvk_CreateInstance 把五份都计入 driver_build_sha。 */
#define PANVK_SHADER_LAYOUT_SNAPSHOT_DECL(_ver)                                \
   const struct panvk_shader_layout_snapshot                                   \
      *panvk_v##_ver##_shader_layout_snapshot(void)

PANVK_SHADER_LAYOUT_SNAPSHOT_DECL(6);
PANVK_SHADER_LAYOUT_SNAPSHOT_DECL(7);
PANVK_SHADER_LAYOUT_SNAPSHOT_DECL(10);
PANVK_SHADER_LAYOUT_SNAPSHOT_DECL(12);
PANVK_SHADER_LAYOUT_SNAPSHOT_DECL(13);

#ifdef PAN_ARCH

/* panvk_shader.h 包含的 panvk_cmd_push_constant.h 用到 VkResult 与
 * panvk_per_arch，自身不包含定义它们的头，因此先包含 panvk_macros.h */
#include "panvk_macros.h"

#include "panvk_shader.h"

#include "nir_xfb_info.h"

/*
 * 按本编译单元的 PAN_ARCH 编出的快照。panvk_vX_shader.c 的序列化按原始字节复制
 * 以下数据：
 *   - 每个变体：info（pan_shader_info）、fau（panvk_shader_fau_info）；计算阶段
 *     另有 cs.local_size（pan_compute_dim），片元阶段另有
 *     fs.input_attachment_read 与 fs.flat_inputs；描述符信息里的动态缓冲映射表按条数复制元素。
 *   - 几何着色器：gs_info（poly_gs_info）。
 *   - 顶点与域着色器：xfb_stride，以及按输出个数变长的 xfb_info（nir_xfb_info，
 *     后接 nir_xfb_output_info 数组）。
 * 前两段列出单独复制的成员，之后每个结构一组，组内一个成员一项，嵌套结构与
 * 数组元素的结构另列一组。panvk_tess_serialize 与描述符信息里的条数逐字段写入，
 * 不在快照里；PAN_ARCH 小于 9 时描述符信息的 others.map 按 uint32_t 写入，同样
 * 不在快照里。改动它们要递增格式版本号。
 */
static inline const struct panvk_shader_layout_snapshot *
panvk_shader_layout_compiled(void)
{
   static const struct panvk_layout_field fields[] = {
      /* 变体与着色器里单独复制的成员 */
      PANVK_LAYOUT_COPY(struct panvk_shader_variant, info),
      PANVK_LAYOUT_COPY(struct panvk_shader_variant, fau),
      PANVK_LAYOUT_COPY(struct panvk_shader_variant, cs.local_size),
      PANVK_LAYOUT_COPY(struct panvk_shader_variant, fs.input_attachment_read),
      PANVK_LAYOUT_COPY(struct panvk_shader_variant, fs.flat_inputs),
      PANVK_LAYOUT_COPY(struct panvk_shader, gs_info),
      PANVK_LAYOUT_COPY_ARRAY(struct panvk_shader, xfb_stride),

      /* 动态缓冲映射表：先写条数，再按条数复制元素。容量也计入快照：当容量
       * 变小而旧数据的条数超过新容量时，读回会写到数组之外。 */
#if PAN_ARCH < 9
      PANVK_LAYOUT_COPY_ARRAY(struct panvk_shader_desc_info, dyn_ubos.map),
      PANVK_LAYOUT_COPY_ARRAY(struct panvk_shader_desc_info, dyn_ssbos.map),
#else
      PANVK_LAYOUT_COPY_ARRAY(struct panvk_shader_desc_info, dyn_bufs.map),
#endif

      PANVK_LAYOUT_STRUCT(struct pan_shader_info),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, stage),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, work_reg_count),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, tls_size),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, wls_size),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, stats),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, stats_idvs_varying),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, preload),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, fau_consts_count),
      PANVK_LAYOUT_ARRAY(struct pan_shader_info, fau_consts),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, fs),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, fs.reads_frag_coord),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, fs.reads_point_coord),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, fs.reads_primitive_id),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, fs.reads_face),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, fs.can_discard),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, fs.writes_depth),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, fs.writes_stencil),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, fs.writes_coverage),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, fs.sidefx),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, fs.sample_shading),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, fs.early_fragment_tests),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, fs.can_early_z),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, fs.can_fpk),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, fs.untyped_color_outputs),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, fs.outputs_read),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, vs),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, vs.writes_point_size),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, vs.needs_extended_fifo),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, vs.no_psiz_offset),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, vs.idvs),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, vs.secondary_enable),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, vs.secondary_offset),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, vs.secondary_work_reg_count),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, vs.secondary_preload),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, cs),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, cs.allow_merging_workgroups),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, contains_barrier),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, separable),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, writes_global),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, outputs_written),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, ftz_fp16),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, ftz_fp32),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, has_shader_clk_instr),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, sampler_count),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, texture_count),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, ubo_count),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, attributes_read_count),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, attribute_count),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, attributes_read),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, images_used),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, varyings),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, varyings.input_count),
      PANVK_LAYOUT_ARRAY(struct pan_shader_info, varyings.input),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, varyings.output_count),
      PANVK_LAYOUT_ARRAY(struct pan_shader_info, varyings.output),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, varyings.noperspective),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, varyings.fixed_varyings),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, push),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, ubo_mask),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, quirk_no_auto32),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, bifrost),
      PANVK_LAYOUT_MEMBER(struct pan_shader_info, midgard),

      PANVK_LAYOUT_STRUCT(struct pan_stats),
      PANVK_LAYOUT_MEMBER(struct pan_stats, isa),
      PANVK_LAYOUT_MEMBER(struct pan_stats, midgard),
      PANVK_LAYOUT_MEMBER(struct pan_stats, bifrost),
      PANVK_LAYOUT_MEMBER(struct pan_stats, valhall),

      PANVK_LAYOUT_STRUCT(struct midgard_stats),
      PANVK_LAYOUT_MEMBER(struct midgard_stats, inst),
      PANVK_LAYOUT_MEMBER(struct midgard_stats, bundles),
      PANVK_LAYOUT_MEMBER(struct midgard_stats, registers),
      PANVK_LAYOUT_MEMBER(struct midgard_stats, threads),
      PANVK_LAYOUT_MEMBER(struct midgard_stats, quadwords),
      PANVK_LAYOUT_MEMBER(struct midgard_stats, loops),
      PANVK_LAYOUT_MEMBER(struct midgard_stats, spills),
      PANVK_LAYOUT_MEMBER(struct midgard_stats, fills),

      PANVK_LAYOUT_STRUCT(struct bifrost_stats),
      PANVK_LAYOUT_MEMBER(struct bifrost_stats, instrs),
      PANVK_LAYOUT_MEMBER(struct bifrost_stats, tuples),
      PANVK_LAYOUT_MEMBER(struct bifrost_stats, clauses),
      PANVK_LAYOUT_MEMBER(struct bifrost_stats, cycles),
      PANVK_LAYOUT_MEMBER(struct bifrost_stats, arith),
      PANVK_LAYOUT_MEMBER(struct bifrost_stats, t),
      PANVK_LAYOUT_MEMBER(struct bifrost_stats, ldst),
      PANVK_LAYOUT_MEMBER(struct bifrost_stats, v),
      PANVK_LAYOUT_MEMBER(struct bifrost_stats, preloads),
      PANVK_LAYOUT_MEMBER(struct bifrost_stats, threads),
      PANVK_LAYOUT_MEMBER(struct bifrost_stats, code_size),
      PANVK_LAYOUT_MEMBER(struct bifrost_stats, loops),
      PANVK_LAYOUT_MEMBER(struct bifrost_stats, spills),
      PANVK_LAYOUT_MEMBER(struct bifrost_stats, fills),
      PANVK_LAYOUT_MEMBER(struct bifrost_stats, spill_cost),
      PANVK_LAYOUT_MEMBER(struct bifrost_stats, registers_used),
      PANVK_LAYOUT_MEMBER(struct bifrost_stats, uniforms_used),

      PANVK_LAYOUT_STRUCT(struct valhall_stats),
      PANVK_LAYOUT_MEMBER(struct valhall_stats, instrs),
      PANVK_LAYOUT_MEMBER(struct valhall_stats, cycles),
      PANVK_LAYOUT_MEMBER(struct valhall_stats, fma),
      PANVK_LAYOUT_MEMBER(struct valhall_stats, cvt),
      PANVK_LAYOUT_MEMBER(struct valhall_stats, sfu),
      PANVK_LAYOUT_MEMBER(struct valhall_stats, v),
      PANVK_LAYOUT_MEMBER(struct valhall_stats, t),
      PANVK_LAYOUT_MEMBER(struct valhall_stats, ls),
      PANVK_LAYOUT_MEMBER(struct valhall_stats, code_size),
      PANVK_LAYOUT_MEMBER(struct valhall_stats, threads),
      PANVK_LAYOUT_MEMBER(struct valhall_stats, loops),
      PANVK_LAYOUT_MEMBER(struct valhall_stats, spills),
      PANVK_LAYOUT_MEMBER(struct valhall_stats, fills),
      PANVK_LAYOUT_MEMBER(struct valhall_stats, spill_cost),
      PANVK_LAYOUT_MEMBER(struct valhall_stats, registers_used),
      PANVK_LAYOUT_MEMBER(struct valhall_stats, uniforms_used),

      PANVK_LAYOUT_STRUCT(struct pan_shader_varying),
      PANVK_LAYOUT_MEMBER(struct pan_shader_varying, location),
      PANVK_LAYOUT_MEMBER(struct pan_shader_varying, format),

      PANVK_LAYOUT_STRUCT(struct pan_ubo_push),
      PANVK_LAYOUT_MEMBER(struct pan_ubo_push, count),
      PANVK_LAYOUT_ARRAY(struct pan_ubo_push, words),

      PANVK_LAYOUT_STRUCT(struct pan_ubo_word),
      PANVK_LAYOUT_MEMBER(struct pan_ubo_word, ubo),
      PANVK_LAYOUT_MEMBER(struct pan_ubo_word, offset),

      PANVK_LAYOUT_STRUCT(struct bifrost_shader_info),
      PANVK_LAYOUT_ARRAY(struct bifrost_shader_info, blend),
      PANVK_LAYOUT_MEMBER(struct bifrost_shader_info, blend_src1_type),
      PANVK_LAYOUT_MEMBER(struct bifrost_shader_info, wait_6),
      PANVK_LAYOUT_MEMBER(struct bifrost_shader_info, wait_7),
      PANVK_LAYOUT_ARRAY(struct bifrost_shader_info, messages),
      PANVK_LAYOUT_MEMBER(struct bifrost_shader_info, uses_flat_shading),

      PANVK_LAYOUT_STRUCT(struct bifrost_shader_blend_info),
      PANVK_LAYOUT_MEMBER(struct bifrost_shader_blend_info, type),
      PANVK_LAYOUT_MEMBER(struct bifrost_shader_blend_info, return_offset),

      PANVK_LAYOUT_STRUCT(struct bifrost_message_preload),
      PANVK_LAYOUT_MEMBER(struct bifrost_message_preload, enabled),
      PANVK_LAYOUT_MEMBER(struct bifrost_message_preload, varying_index),
      PANVK_LAYOUT_MEMBER(struct bifrost_message_preload, fp16),
      PANVK_LAYOUT_MEMBER(struct bifrost_message_preload, num_components),
      PANVK_LAYOUT_MEMBER(struct bifrost_message_preload, texture),
      PANVK_LAYOUT_MEMBER(struct bifrost_message_preload, skip),
      PANVK_LAYOUT_MEMBER(struct bifrost_message_preload, zero_lod),
      PANVK_LAYOUT_MEMBER(struct bifrost_message_preload, texture_index),

      PANVK_LAYOUT_STRUCT(struct midgard_shader_info),
      PANVK_LAYOUT_MEMBER(struct midgard_shader_info, first_tag),
      PANVK_LAYOUT_MEMBER(struct midgard_shader_info, vs),
      PANVK_LAYOUT_MEMBER(struct midgard_shader_info, vs.reads_raw_vertex_id),

      PANVK_LAYOUT_STRUCT(struct panvk_shader_fau_info),
      PANVK_LAYOUT_ARRAY(struct panvk_shader_fau_info, used_sysvals),
      PANVK_LAYOUT_ARRAY(struct panvk_shader_fau_info, used_push_consts),
      PANVK_LAYOUT_MEMBER(struct panvk_shader_fau_info, sysval_count),
      PANVK_LAYOUT_MEMBER(struct panvk_shader_fau_info, total_count),

      PANVK_LAYOUT_STRUCT(struct pan_compute_dim),
      PANVK_LAYOUT_MEMBER(struct pan_compute_dim, x),
      PANVK_LAYOUT_MEMBER(struct pan_compute_dim, y),
      PANVK_LAYOUT_MEMBER(struct pan_compute_dim, z),

      PANVK_LAYOUT_STRUCT(struct poly_gs_info),
      PANVK_LAYOUT_MEMBER(struct poly_gs_info, mode),
      PANVK_LAYOUT_MEMBER(struct poly_gs_info, count_words),
      PANVK_LAYOUT_MEMBER(struct poly_gs_info, max_indices),
      PANVK_LAYOUT_MEMBER(struct poly_gs_info, xfb),
      PANVK_LAYOUT_MEMBER(struct poly_gs_info, prefix_sum),
      PANVK_LAYOUT_MEMBER(struct poly_gs_info, multistream),
      PANVK_LAYOUT_MEMBER(struct poly_gs_info, shape),
      PANVK_LAYOUT_ARRAY(struct poly_gs_info, topology),
      PANVK_LAYOUT_MEMBER(struct poly_gs_info, atomic_result_words),
      PANVK_LAYOUT_MEMBER(struct poly_gs_info, index_value_stride),
      PANVK_LAYOUT_MEMBER(struct poly_gs_info, patch_vertices),
      PANVK_LAYOUT_MEMBER(struct poly_gs_info, rast_expand_vertices),
      PANVK_LAYOUT_MEMBER(struct poly_gs_info, rast_expand_prims),

      PANVK_LAYOUT_STRUCT(nir_xfb_info),
      PANVK_LAYOUT_MEMBER(nir_xfb_info, buffers_written),
      PANVK_LAYOUT_MEMBER(nir_xfb_info, streams_written),
      PANVK_LAYOUT_ARRAY(nir_xfb_info, buffers),
      PANVK_LAYOUT_ARRAY(nir_xfb_info, buffer_to_stream),
      PANVK_LAYOUT_MEMBER(nir_xfb_info, output_count),
      PANVK_LAYOUT_ARRAY(nir_xfb_info, outputs),

      PANVK_LAYOUT_STRUCT(nir_xfb_buffer_info),
      PANVK_LAYOUT_MEMBER(nir_xfb_buffer_info, stride),
      PANVK_LAYOUT_MEMBER(nir_xfb_buffer_info, varying_count),

      PANVK_LAYOUT_STRUCT(nir_xfb_output_info),
      PANVK_LAYOUT_MEMBER(nir_xfb_output_info, buffer),
      PANVK_LAYOUT_MEMBER(nir_xfb_output_info, offset),
      PANVK_LAYOUT_MEMBER(nir_xfb_output_info, location),
      PANVK_LAYOUT_MEMBER(nir_xfb_output_info, data_is_16bit),
      PANVK_LAYOUT_MEMBER(nir_xfb_output_info, high_16bits),
      PANVK_LAYOUT_MEMBER(nir_xfb_output_info, mediump),
      PANVK_LAYOUT_MEMBER(nir_xfb_output_info, mediump_upconvert_type),
      PANVK_LAYOUT_MEMBER(nir_xfb_output_info, component_mask),
      PANVK_LAYOUT_MEMBER(nir_xfb_output_info, component_offset),
   };
   static const struct panvk_shader_layout_snapshot snapshot = {
      .fields = fields,
      .field_count = ARRAY_SIZE(fields),
   };

   return &snapshot;
}

#endif /* PAN_ARCH */

#endif /* PANVK_CACHE_UUID_H */
