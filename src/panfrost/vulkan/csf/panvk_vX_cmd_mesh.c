/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-MESH

/* rk3588gpu-win：网格绘制的命令录制。
 *
 * 网格着色器编成两段（见 panvk_mesh_layout.h 与 panvk_shader.h 的 panvk_ms_variant）：
 * 主段是把应用的网格着色器降成的计算着色器，按工作组把输出写进本队列 poly heap 上
 * 每个工作组一个的输出槽；光栅段是驱动生成的硬件顶点着色器，按顶点号从同一块内存
 * 取值并经 IDVS 画。有任务段时，应用的任务着色器降成第三个计算变体（panvk_ts_variant）：
 * 每个任务工作组把派生的网格与组数写进任务记录，网格主段按累计值从记录还原组号
 * 并读 payload。
 *
 * 本次绘制与当前批的参数放在 heap 起点的网格控制块（panvk_mesh_plan.h 的
 * struct panvk_mesh_ctrl）。命令流在每次绘制开头写划分字段，在每一批之前写当前批的
 * 字段与两段前缀和的参数，着色器只从控制块读。heap 的起点在执行时才由子队列上下文
 * 补进堆描述符单元的 base 字段，所以命令流先用 cs_load64 装出起点，再按 offsetof
 * 写它；写完 cs_flush_stores，作业才读。
 *
 * 一次 vkCmdDrawMeshTasksEXT 的次序：
 *   - 无任务段：网格的批数在 CPU 上已知，按批展开。每一批依次：等全部 iter 槽 → 写
 *     mesh_first、mesh_groups、rast_vertices 与前缀和参数 → 主段 RUN_COMPUTE → 屏障 →
 *     顶点数数组的前缀和 → 屏障 → 光栅段 IDVS → 留下未同步记号。
 *   - 有任务段：任务批数在 CPU 上已知，按批展开。每一批：等全部 iter 槽 → 写 task_first、
 *     task_groups、mesh_total 与任务记录的前缀和参数 → 任务主段 → 屏障 → 任务记录第 3
 *     字的前缀和 → 屏障 → 准备内核（AFTER_TASK，算网格的批计划）→ 屏障 → GPU 侧的
 *     网格批循环（cs_while，剩余批次数与起始组号放在命令缓冲内存）。循环体与无任务
 *     段的每一批相同，只是组数在 GPU 上按 plan_last 与 B 取舍，派发网格经 grid_addr 取。
 *
 * 两条间接绘制命令照 panvk_cmd_draw_indirect 的外层循环录制：绘制数取 drawCount，
 * 带计数缓冲时取计数缓冲里的 32 位数与 maxDrawCount 的较小值；每轮把间接缓冲里的
 * 三个组数拷进控制块的 grid，写轮号 draw_id，派发 DRAW 模式的准备内核，之后进入
 * GPU 侧的任务批循环或网格批循环。游标、剩余绘制数与轮号放命令缓冲内存（struct
 * panvk_mesh_indirect_state），理由与批循环相同：循环体里的各段会写 0～15 号暂存
 * 寄存器。
 *
 * 间接绘制与有任务段的绘制在进入 GPU 侧的循环之前先发一次顶点数为 0 的光栅段绘制，
 * 把绘制状态建在循环之外（见 mesh_emit_rast_state）。多视图渲染按视图掩码的每一位
 * 重放整次绘制，分块器的视图掩码保持渲染通道的整个掩码（见 mesh_draw_views）。
 *
 * 三条命令录制期间置预编译覆盖：前缀和与准备内核随任务段、主段与光栅段的作业一起
 * 受条件渲染的谓词控制。
 */

#include <inttypes.h>
#include <stdint.h>
#include <string.h>

#include "genxml/gen_macros.h"

#include "panvk_buffer.h"
#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_desc_state.h"
#include "panvk_cmd_draw.h"
#include "panvk_cmd_gs.h"
#include "panvk_cmd_gs_params.h"
/* 这个头带进 libpan_dgc.h，其中的静态函数在本编译单元里没有被用到，会报
 * -Wunused-function。包含期间忽略这一类诊断，不改那两个头。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "panvk_cmd_precomp.h"
#pragma clang diagnostic pop
#include "panvk_cmd_push_constant.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_macros.h"
#include "panvk_mempool.h"
#include "panvk_mesh_layout.h"
#include "panvk_mesh_plan.h"
#include "panvk_shader.h"
#include "panvk_view_index.h"

#include "pan_desc.h"
#include "pan_encoder.h"

#include "util/log.h"
#include "util/os_misc.h"
#include "util/u_atomic.h"
#include "util/u_call_once.h"

/* 这次绘制要用的网格着色器。元操作内部的图形管线没有网格阶段，理由与几何阶段的
 * get_gs 相同：绑定处不动应用的指针，这里遇到 vk_meta 一律当作没有网格着色器。
 */
static const struct panvk_shader *
get_ms(const struct panvk_cmd_buffer *cmdbuf)
{
   return cmdbuf->state.gfx.vk_meta ? NULL : cmdbuf->state.gfx.ms.shader;
}

/* 这次绘制要用的任务着色器，规则同上。 */
static const struct panvk_shader *
get_task(const struct panvk_cmd_buffer *cmdbuf)
{
   return cmdbuf->state.gfx.vk_meta ? NULL : cmdbuf->state.gfx.ms.task_shader;
}

#ifndef NDEBUG
/* PANVK_MESH_TRACE：调试档每批写一行（批号、起始组号、组数），供开发板上与期望值
 * 核对。网格的批在 GPU 上展开时不写：CPU 不知道它的起点与组数。发布档不读这个
 * 变量，也不编译这段。
 */
static bool mesh_trace_flag;

static util_once_flag mesh_trace_once = UTIL_ONCE_FLAG_INIT;

static void
mesh_trace_init(void)
{
   const char *value = os_get_option("PANVK_MESH_TRACE");

   mesh_trace_flag = value != NULL && strcmp(value, "1") == 0;
}

static bool
mesh_trace_enabled(void)
{
   util_call_once(&mesh_trace_once, mesh_trace_init);
   return mesh_trace_flag;
}
#else
static bool
mesh_trace_enabled(void)
{
   return false;
}
#endif

/* 主段的驱动集：0 号是哑采样器，其后的动态缓冲按描述符降低给出的索引排。网格
 * 阶段没有顶点属性，驱动集与几何、细分阶段一样只有这两部分。资源表要读驱动集的
 * 地址，所以要在建表之前填。
 */
static VkResult
mesh_prepare_driver_set(struct panvk_cmd_buffer *cmdbuf,
                        const struct panvk_shader_variant *shader,
                        struct panvk_shader_desc_state *shader_desc)
{
   const struct panvk_descriptor_state *desc_state =
      &cmdbuf->state.gfx.desc_state;
   const uint32_t desc_count = shader->desc_info.dyn_bufs.count + 1;
   struct pan_ptr driver_set = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, desc_count * PANVK_DESCRIPTOR_SIZE, PANVK_DESCRIPTOR_SIZE);
   struct panvk_opaque_desc *descs = driver_set.cpu;

   if (!driver_set.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   pan_cast_and_pack(&descs[0], SAMPLER, cfg) {
      cfg.clamp_integer_array_indices = false;
   }

   panvk_per_arch(cmd_fill_dyn_bufs)(
      desc_state, shader, (struct mali_buffer_packed *)(&descs[1]));

   shader_desc->driver_set.dev_addr = driver_set.gpu;
   shader_desc->driver_set.size = desc_count * PANVK_DESCRIPTOR_SIZE;

   return VK_SUCCESS;
}

/* 一段的驱动集与资源表，结果写进 shader_desc。任务段与网格主段各建一张：描述符降低
 * 对两个着色器对象各做一次，动态缓冲的次序可以不同，一张表不能供两者共用（光栅段
 * 不读描述符，绘制准备取的是网格主段那一张）。
 *
 * 推送描述符集按两段的并集上传：只上传本段用到的集合时，另一段用到的集合还没上传，
 * 建表会取到 0 地址。上传本身跳过已经上传过的集合，两段各调一次不会重复拷贝。
 */
static VkResult
mesh_prepare_stage(struct panvk_cmd_buffer *cmdbuf,
                   const struct panvk_shader_variant *stage,
                   struct panvk_shader_desc_state *shader_desc,
                   uint32_t used_set_mask)
{
   struct panvk_descriptor_state *desc_state = &cmdbuf->state.gfx.desc_state;
   VkResult result;

   result = panvk_per_arch(cmd_prepare_push_descs)(cmdbuf, desc_state,
                                                   used_set_mask);
   if (result != VK_SUCCESS)
      return result;

   result = mesh_prepare_driver_set(cmdbuf, stage, shader_desc);
   if (result != VK_SUCCESS)
      return result;

   return panvk_per_arch(cmd_prepare_shader_res_table)(cmdbuf, desc_state, stage,
                                                       shader_desc, 1);
}

/* 准备内核的推常量。内核是驱动生成的，只读图形 sysval 的 mesh.heap_cell 一项；它的
 * 变体按计算阶段编、不带网格标记，cmd_prepare_push_uniforms 会从计算 sysval 取值，
 * 而内核的 FAU 偏移是按图形 sysval 排的。所以这里按图形 sysval 自己装这一块，装法
 * 与 panvk_vX_cmd_push_constant.c 的 pack_push_uniforms 相同：只装用到的项，公共
 * sysval 取设备那一份。装出来的字数与着色器声明的不同时返回假，调用方写原因并丢弃。
 */
static bool
mesh_setup_push_uniforms(struct panvk_cmd_buffer *cmdbuf,
                         const struct panvk_shader_variant *setup,
                         uint64_t *addr)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const uint32_t count = setup->fau.total_count;

   if (count == 0) {
      *addr = 0;
      return true;
   }

   struct pan_ptr mem = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, count * sizeof(uint64_t), sizeof(uint64_t));

   if (!mem.gpu)
      return false;

   struct panvk_common_sysvals_inner common = {
      .push_uniforms = mem.gpu,
      .printf_buffer_address = dev->printf.bo->addr.dev,
   };
   const uint64_t *gfx = (const uint64_t *)&cmdbuf->state.gfx.sysvals;
   const uint64_t *common_words = (const uint64_t *)&common;
   const uint64_t *push_consts = cmdbuf->state.push_constants.data;
   uint64_t *faus = mem.cpu;
   uint32_t w, fau = 0;

   BITSET_FOREACH_SET(w, setup->fau.used_sysvals, MAX_SYSVAL_FAUS) {
      if (w >= SYSVALS_COMMON_START && w < SYSVALS_COMMON_END)
         faus[fau++] = common_words[w - SYSVALS_COMMON_START];
      else
         faus[fau++] = gfx[w];
   }

   BITSET_FOREACH_SET(w, setup->fau.used_push_consts, MAX_PUSH_CONST_FAUS)
      faus[fau++] = push_consts[w];

   for (uint32_t i = 0; i < setup->info.fau_consts_count; i += 2)
      faus[fau++] = (uint64_t)setup->info.fau_consts[i + 1] << 32 |
                    setup->info.fau_consts[i];

   if (fau != count)
      return false;

   *addr = mem.gpu;
   return true;
}

/* 原因行限次：同一个命令缓冲里每种原因只写第一次。对象（命令缓冲）、命令名与
 * 取值都写出。
 */

static void
mesh_skip_no_shader(struct panvk_cmd_buffer *cmdbuf, const char *command_name,
                    uint32_t gx, uint32_t gy, uint32_t gz)
{
   if (cmdbuf->state.gfx.ms.logged_no_shader)
      return;

   cmdbuf->state.gfx.ms.logged_no_shader = true;
   mesa_logw("panvk: mesh draw on command buffer %p skipped: %s has no mesh "
             "shader bound (groups %u, %u, %u)",
             (void *)cmdbuf, command_name, gx, gy, gz);
}

/* 任务段与网格段对"有没有任务段"的判断不一致。对象是绑定的两个着色器，字段是两个
 * 着色器的 mesh_has_task 与有没有绑任务段，结论是不能按同一份记录格式发。
 */
static void
mesh_skip_shape(struct panvk_cmd_buffer *cmdbuf, const char *command_name,
                const struct panvk_shader *shader,
                const struct panvk_shader *task, uint32_t gx, uint32_t gy,
                uint32_t gz)
{
   if (cmdbuf->state.gfx.ms.logged_shape)
      return;

   cmdbuf->state.gfx.ms.logged_shape = true;
   mesa_logw("panvk: mesh draw on command buffer %p skipped: %s bound task "
             "shader %p (mesh_has_task %u) and mesh shader %p (mesh_has_task "
             "%u); the two disagree on whether the pipeline has a task stage, "
             "so the task records and the mesh stage do not match (groups %u, "
             "%u, %u)",
             (void *)cmdbuf, command_name, (const void *)task,
             (unsigned)(task != NULL ? task->mesh_has_task : 0),
             (const void *)shader, (unsigned)shader->mesh_has_task, gx, gy, gz);
}

static void
mesh_skip_bad_grid(struct panvk_cmd_buffer *cmdbuf, const char *command_name,
                   enum panvk_mesh_grid_check check, uint32_t gx, uint32_t gy,
                   uint32_t gz)
{
   if (cmdbuf->state.gfx.ms.logged_bad_grid)
      return;

   cmdbuf->state.gfx.ms.logged_bad_grid = true;
   mesa_logw("panvk: mesh draw on command buffer %p skipped: %s rejected the "
             "workgroup grid: %s (groups %u, %u, %u, total %" PRIu64 ")",
             (void *)cmdbuf, command_name, panvk_mesh_grid_check_str(check), gx,
             gy, gz, (uint64_t)gx * gy * gz);
}

/* 多视图渲染里的绘制按视图掩码的每一位重放整次绘制（见 mesh_draw_views），每一遍
 * 传这一遍的视图号。视图号不在渲染通道的视图掩码里时说明调用方没有按视图重放，光栅段
 * 不会为这个视图写有效的位置，丢弃这次绘制并写原因。
 */
static void
mesh_skip_multiview(struct panvk_cmd_buffer *cmdbuf, const char *command_name,
                    uint32_t gx, uint32_t gy, uint32_t gz)
{
   if (cmdbuf->state.gfx.ms.logged_multiview)
      return;

   cmdbuf->state.gfx.ms.logged_multiview = true;
   mesa_logw("panvk: mesh draw on command buffer %p skipped: %s was not "
             "replayed per view (render pass view mask 0x%x, groups %u, %u, %u)",
             (void *)cmdbuf, command_name,
             (unsigned)cmdbuf->state.gfx.render.view_mask, gx, gy, gz);
}

static void
mesh_skip_heap(struct panvk_cmd_buffer *cmdbuf, const char *command_name,
               uint32_t gx, uint32_t gy, uint32_t gz, VkResult result)
{
   if (cmdbuf->state.gfx.ms.logged_heap)
      return;

   cmdbuf->state.gfx.ms.logged_heap = true;
   mesa_logw("panvk: mesh draw on command buffer %p skipped: %s could not "
             "prepare the poly heap (poly heap %u bytes, init result %" PRIi32
             "; groups %u, %u, %u)",
             (void *)cmdbuf, command_name, (unsigned)PANVK_POLY_HEAP_SIZE,
             (int32_t)result, gx, gy, gz);
}

/* 主段的二进制或输出槽布局缺一不可：没有二进制就没有输出可读，布局没有槽大小就
 * 分不出一批的组数。两者都是着色器一侧的问题，丢弃这次绘制。
 */
static void
mesh_skip_main(struct panvk_cmd_buffer *cmdbuf, const char *command_name,
               const char *why, uint32_t gx, uint32_t gy, uint32_t gz)
{
   if (cmdbuf->state.gfx.ms.logged_main)
      return;

   cmdbuf->state.gfx.ms.logged_main = true;
   mesa_logw("panvk: mesh draw on command buffer %p skipped: %s has %s "
             "(groups %u, %u, %u)",
             (void *)cmdbuf, command_name, why, gx, gy, gz);
}

/* 任务段本身发不出去：没有二进制、payload 超过规范上限或记录步长分不出组数。
 * value 是出问题的那一项的取值。
 */
static void
mesh_skip_task(struct panvk_cmd_buffer *cmdbuf, const char *command_name,
               const char *why, const struct panvk_shader *task, uint64_t value,
               uint32_t gx, uint32_t gy, uint32_t gz)
{
   if (cmdbuf->state.gfx.ms.logged_task)
      return;

   cmdbuf->state.gfx.ms.logged_task = true;
   mesa_logw("panvk: mesh draw on command buffer %p skipped: %s has %s (task "
             "shader %p, value %" PRIu64 "; groups %u, %u, %u)",
             (void *)cmdbuf, command_name, why, (const void *)task, value, gx, gy,
             gz);
}

/* 准备内核取不到或它的推常量装不出来。 */
static void
mesh_skip_setup(struct panvk_cmd_buffer *cmdbuf, const char *command_name,
                const char *why, uint64_t value, VkResult result, uint32_t gx,
                uint32_t gy, uint32_t gz)
{
   if (cmdbuf->state.gfx.ms.logged_setup)
      return;

   cmdbuf->state.gfx.ms.logged_setup = true;
   mesa_logw("panvk: mesh draw on command buffer %p skipped: %s has %s (value "
             "%" PRIu64 ", result %" PRIi32 "; groups %u, %u, %u)",
             (void *)cmdbuf, command_name, why, value, (int32_t)result, gx, gy,
             gz);
}

/* 命令缓冲内存不够：前缀和参数、派发网格槽、顶点数槽或批状态分不出来。 */
static void
mesh_skip_memory(struct panvk_cmd_buffer *cmdbuf, const char *command_name,
                 uint32_t gx, uint32_t gy, uint32_t gz)
{
   if (cmdbuf->state.gfx.ms.logged_memory)
      return;

   cmdbuf->state.gfx.ms.logged_memory = true;
   mesa_logw("panvk: mesh draw on command buffer %p skipped: %s could not "
             "allocate the command buffer memory for the control parameters "
             "(result %" PRIi32 "; groups %u, %u, %u)",
             (void *)cmdbuf, command_name, (int32_t)VK_ERROR_OUT_OF_DEVICE_MEMORY,
             gx, gy, gz);
}

/* 主段或任务段的描述符与资源表无法创建（命令缓冲内存不足一类）。 */
static void
mesh_skip_prepare(struct panvk_cmd_buffer *cmdbuf, const char *command_name,
                  uint32_t gx, uint32_t gy, uint32_t gz, VkResult result)
{
   if (cmdbuf->state.gfx.ms.logged_prepare)
      return;

   cmdbuf->state.gfx.ms.logged_prepare = true;
   mesa_logw("panvk: mesh draw on command buffer %p skipped: %s could not "
             "prepare the descriptors and the resource table (result %" PRIi32
             "; groups %u, %u, %u)",
             (void *)cmdbuf, command_name, (int32_t)result, gx, gy, gz);
}

static void
mesh_skip_push_uniforms(struct panvk_cmd_buffer *cmdbuf, const char *command_name,
                        uint32_t batch_index, VkResult result)
{
   if (cmdbuf->state.gfx.ms.logged_push)
      return;

   cmdbuf->state.gfx.ms.logged_push = true;
   mesa_logw("panvk: mesh draw on command buffer %p skipped: %s could not pack "
             "the main stage push uniforms for batch %u (result %" PRIi32 ")",
             (void *)cmdbuf, command_name, batch_index, (int32_t)result);
}

/* 间接绘制读不到绘制命令或绘制数：缓冲没有绑到设备地址空间（稀疏缓冲还没有绑定
 * 页这类），设备地址是 0。对象是命令缓冲与那个缓冲，字段是它的设备地址、绘制数与
 * 步长。
 */
static void
mesh_skip_indirect_buffer(struct panvk_cmd_buffer *cmdbuf,
                          const char *command_name, const char *which,
                          uint64_t address, uint32_t draw_count, uint32_t stride)
{
   if (cmdbuf->state.gfx.ms.logged_indirect_buffer)
      return;

   cmdbuf->state.gfx.ms.logged_indirect_buffer = true;
   mesa_logw("panvk: mesh draw on command buffer %p skipped: %s has a %s with "
             "device address %" PRIu64 " (draw count %u, stride %u)",
             (void *)cmdbuf, command_name, which, address, draw_count, stride);
}

/* 一次绘制用到的全部状态。批循环与逐批的录制都从这里取值，避免参数一长串。 */
struct mesh_record {
   struct panvk_cmd_buffer *cmdbuf;
   const char *command_name;
   const struct panvk_shader_variant *main;
   const struct panvk_shader_variant *task_main;

   /* heap 描述符单元的地址、本次绘制的划分与任务记录的步长（无任务段时为 0）。 */
   uint64_t cell;
   struct panvk_mesh_heap_plan plan;
   uint32_t task_stride;

   /* 一个输出槽的字节数，取自绑定的网格着色器的布局。 */
   uint32_t slot_B;

   /* 应用派发的组数（有任务段时是任务网格）与三轴组数。 */
   uint32_t total;
   uint32_t grid[3];
   uint32_t gx, gy, gz;

   /* 两段的集合掩码并集：推送描述符集按它上传，资源表按段各建一张。 */
   uint32_t used_set_mask;

   /* 两段前缀和的参数（命令缓冲内存）、派发网格槽、光栅段顶点数槽与网格批循环的
    * 状态槽。最后一个只在 GPU 侧的批循环里用。 */
   struct pan_ptr vcount_params;
   struct pan_ptr task_params;
   struct pan_ptr grid_slot;
   struct pan_ptr count_slot;
   struct pan_ptr batch_slot;

   /* 间接绘制的参数与循环状态。直接绘制时 indirect 为 NULL；任务批的派发网格槽只在
    * 有任务段时分配。 */
   const struct panvk_draw_info *indirect;
   struct pan_ptr indirect_slot;
   struct pan_ptr task_grid_slot;
   struct pan_ptr task_batch_slot;

   /* 准备内核：录制期取到一次、建一次资源表与推常量，之后按模式派发。 */
   struct {
      const struct panvk_shader_variant *main;
      struct panvk_shader_desc_state desc;
      uint64_t push_uniforms;
   } setup;

   /* 一个输出槽容纳的图元数与每个图元的顶点数，取自绑定的网格着色器的布局。按一批
    * 的组数换算出光栅段的顶点数上界，只给按输入顶点数换算的统计用。 */
   uint32_t max_primitives;
   uint32_t prim_verts;

   /* 这一遍绘制写进控制块的视图号，着色器的 gl_ViewIndex 取它。不拆视图时为 0。 */
   uint32_t view_index;

   /* 三处查询计数器在结果缓冲里的地址，写进控制块，0 表示不计：管线统计的任务与
    * 网格调用数各一个，网格图元生成查询一个（见 mesh_query_addrs）。 */
   uint64_t task_inv_addr;
   uint64_t mesh_inv_addr;
   uint64_t mesh_prims_addr;

   /* 当前录制的批号，只用于原因行。 */
   uint32_t batch_index;
};

/* 把 heap 本体的起点装进 dst（64 位）。堆描述符单元的 base 字段在执行时由子队列
 * 上下文补写，录制期不知道；每次写完控制块之前重新装一遍，不跨作业保存。 */
static void
mesh_load_heap_base(struct panvk_cmd_buffer *cmdbuf, struct cs_index dst,
                    uint64_t cell)
{
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);

   cs_move64_to(b, cs_scratch_reg64(b, 0), cell);
   cs_load64_to(b, dst, cs_scratch_reg64(b, 0),
                offsetof(struct poly_heap, base));
   cs_flush_loads(b);
}

/* 一份前缀和参数：count_buffer 取 heap 起点加 count_off，本批的项数取 count_reg，
 * 步长取 stride。只写 panlib_gs_prefix_sum 读的三项，其余字段在分配时已清零。
 *
 * 三项都写进参数块，地址是 params->gpu：panlib_gs_prefix_sum 读参数块的
 * count_buffer 作数组起点、input_primitives 作项数、count_buffer_stride 作步长。
 * heap 起点加 count_off 只是数组的地址，写进 count_buffer 字段，不是参数块的地址。
 *
 * 项数先存：装参数块地址与 count_buffer 的值都用 0 号、4 号暂存寄存器，而 count_reg
 * 可能是 4、5 号中的一个（GPU 侧的批循环让组数留在 5 号）。先发出的这一笔在装地址
 * 之前已读到项数，之后改写这两个寄存器不影响它。
 */
static void
mesh_store_prefix_params(struct panvk_cmd_buffer *cmdbuf,
                         const struct pan_ptr *params, struct cs_index heap,
                         uint32_t count_off, struct cs_index count_reg,
                         uint32_t stride)
{
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_index addr = cs_scratch_reg64(b, 0);

   /* 参数块地址留在 0 号，直到三项写完。两个调用点的 heap 都在 2 号。 */
   cs_move64_to(b, addr, params->gpu);
   cs_store32(b, count_reg, addr,
              offsetof(struct poly_geometry_params, input_primitives));

   /* 数组的地址先算进 4 号，再写进参数块的 count_buffer 字段。 */
   cs_add64(b, cs_scratch_reg64(b, 4), heap, (int32_t)count_off);
   cs_store64(b, cs_scratch_reg64(b, 4), addr,
              offsetof(struct poly_geometry_params, count_buffer));
   cs_move32_to(b, cs_scratch_reg32(b, 4), stride);
   cs_store32(b, cs_scratch_reg32(b, 4), addr,
              offsetof(struct poly_geometry_params, count_buffer_stride));
}

/* 一批的光栅段顶点数上界：本批组数 × 一个输出槽的图元数 × 每个图元的顶点数。只给
 * 按输入顶点数换算的流水线统计当上界，不进 IDVS。组数为 0 的空批算出 0。 */
static uint32_t
mesh_batch_vertices(const struct mesh_record *r, uint32_t groups)
{
   const uint64_t vertices = (uint64_t)groups * r->max_primitives * r->prim_verts;

   assert(vertices <= UINT32_MAX);
   return (uint32_t)vertices;
}

/* 发一批网格：写当前批的控制块字段与顶点数数组的前缀和参数，再依次发主段、前缀和、
 * 光栅段。mesh_first 与 mesh_groups 由调用方装进给定的寄存器：无任务段时是立即数，
 * GPU 侧的批是循环里算出来的值。grid_addr 不为 0 时主段的派发网格从那里装（GPU 侧
 * 的批），否则用 grid。stats_vertices 是这一批的光栅段顶点数上界，只给统计用。
 */
static bool
mesh_record_batch(struct mesh_record *r, struct cs_index mesh_first,
                  struct cs_index mesh_groups, const unsigned grid[3],
                  uint64_t grid_addr, uint32_t stats_vertices)
{
   struct panvk_cmd_buffer *cmdbuf = r->cmdbuf;

   /* 网格主段、统计内核与栅格段都在这条 VT 流上；首个指令前先冲刷暂存的屏障。 */
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   struct panvk_cs_state *cs_state =
      &cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER];
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   const struct panvk_shader_variant *main = r->main;
   VkResult result;

   /* 上一批的光栅段与同一队列上先前的几何、细分绘制都读完 heap 才写这一批。 */
   cs_state->gs_compute_unsynced = true;
   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   struct cs_index heap = cs_scratch_reg64(b, 2);

   mesh_load_heap_base(cmdbuf, heap, r->cell);

   cs_store32(b, mesh_first, heap, offsetof(struct panvk_mesh_ctrl, mesh_first));
   cs_store32(b, mesh_groups, heap,
              offsetof(struct panvk_mesh_ctrl, mesh_groups));
   cs_move32_to(b, cs_scratch_reg32(b, 0), 0);
   cs_store32(b, cs_scratch_reg32(b, 0), heap,
              offsetof(struct panvk_mesh_ctrl, rast_vertices));

   /* 顶点数数组的前缀和参数：数组从 heap + vcount_off 起，每项 4 字节，本批的项数
    * 就是组数。派发网格的 x 是 1，负责字由 stride 决定。 */
   mesh_store_prefix_params(cmdbuf, &r->vcount_params, heap, r->plan.vcount_off,
                            mesh_groups, sizeof(uint32_t));
   cs_flush_stores(b);

   /* 主段：本批的组数与应用的网格都从控制块读。 */
   cmdbuf->state.gfx.sysvals.mesh.heap_cell = r->cell;

   result = panvk_per_arch(cmd_prepare_push_uniforms)(cmdbuf, main, 1);
   if (result != VK_SUCCESS) {
      mesh_skip_push_uniforms(cmdbuf, r->command_name, r->batch_index, result);
      return false;
   }

   const unsigned wg[3] = {
      main->cs.local_size.x,
      main->cs.local_size.y,
      main->cs.local_size.z,
   };
   const uint64_t push_uniforms =
      cmdbuf->state.gfx.ms.push_uniforms[PANVK_MS_VARIANT_MAIN] |
      ((uint64_t)main->fau.total_count << 56);

   panvk_per_arch(cmd_gs_launch_compute)(
      cmdbuf, main, panvk_priv_mem_dev_addr(main->spd),
      cmdbuf->state.gfx.ms.desc.res_table, push_uniforms, main->fau.total_count,
      false, 0, wg, grid, grid_addr);

   /* 主段写完：前缀和与光栅段都读它的输出。 */
   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   /* 顶点数数组就地变成包含本组的累计值，光栅段按它把顶点号拆成组、图元与角。 */
   struct panvk_precomp_ctx precomp = panvk_per_arch(precomp_vt)(cmdbuf);

   panlib_gs_prefix_sum(&precomp, panlib_1d(1), PANLIB_BARRIER_NONE,
                        r->vcount_params.gpu);

   /* 前缀和是计算作业：光栅段读它的结果之前要等它写完。 */
   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   /* 光栅段的顶点数只有 GPU 知道：命令流把它从控制块抄进命令缓冲内存的一个字，
    * 绘制入口从那里装 IDVS 的顶点数寄存器。 */
   mesh_load_heap_base(cmdbuf, heap, r->cell);
   cs_load32_to(b, cs_scratch_reg32(b, 0), heap,
                offsetof(struct panvk_mesh_ctrl, rast_vertices));
   cs_flush_loads(b);
   cs_move64_to(b, cs_scratch_reg64(b, 4), r->count_slot.gpu);
   cs_store32(b, cs_scratch_reg32(b, 0), cs_scratch_reg64(b, 4), 0);
   cs_flush_stores(b);

   panvk_per_arch(cmd_draw_mesh_rast)(cmdbuf, r->count_slot.gpu,
                                      stats_vertices);

   /* 光栅段的 IDVS 还在读 heap：下一次用到 heap 的计算之前要把这次的读等完。 */
   cs_state->gs_compute_unsynced = true;

   return true;
}

/* 无任务段：批数在 CPU 上已知，按批展开。 */
static void
mesh_record_plain_batches(struct mesh_record *r)
{
   struct panvk_cmd_buffer *cmdbuf = r->cmdbuf;

   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   const uint32_t batch = r->plan.mesh_batch;
   const uint32_t batch_count = panvk_mesh_batch_count(r->total, batch);

   for (uint32_t i = 0; i < batch_count; i++) {
      const struct panvk_mesh_batch range =
         panvk_mesh_batch(r->total, batch, i);
      const unsigned grid[3] = {range.groups, 1, 1};
      const uint32_t stats_vertices = mesh_batch_vertices(r, range.groups);

      if (mesh_trace_enabled()) {
         mesa_logi("panvk: mesh trace: command buffer %p mesh batch %u of %u: "
                   "first group %u, %u groups",
                   (void *)cmdbuf, i, batch_count, range.first, range.groups);
      }

      r->batch_index = i;
      cs_move32_to(b, cs_scratch_reg32(b, 6), range.first);
      cs_move32_to(b, cs_scratch_reg32(b, 7), range.groups);

      if (!mesh_record_batch(r, cs_scratch_reg32(b, 6),
                             cs_scratch_reg32(b, 7), grid, 0, stats_vertices))
         return;
   }
}

/* GPU 侧的网格批循环的状态：剩余批次数与本批的起始网格组号。两者都放命令缓冲内存，
 * 因为循环体里的各段会重写 0～15 号暂存寄存器：批体开头的屏障用 0 号存刷新编号，
 * 绘制准备往 6～9 号装 tiler heap 的四个字、把 10、12、14 号起的六对清零（见
 * panvk_vX_cmd_draw.c 的 get_tiler_desc），光栅段的 IDVS 另用 17 号，16 号被条件
 * 渲染用作谓词值。没有一个寄存器能跨一次循环体存活。 */
struct panvk_mesh_batch_state {
   uint32_t batches_left;
   uint32_t mesh_first;
};

/* GPU 侧的任务批循环的状态：剩余批次数与本批的起始任务组号。理由与
 * panvk_mesh_batch_state 相同：批体里的任务主段、两份前缀和、准备内核与网格批循环
 * 会把 0～15 号暂存寄存器写一遍。 */
struct panvk_mesh_task_batch_state {
   uint32_t batches_left;
   uint32_t task_first;
};

/* 间接绘制的外层循环状态：游标、剩余绘制数与轮号。轮号写进控制块的 draw_id，是
 * 着色器读到的 gl_DrawID。三者都放命令缓冲内存，理由同上：循环体里有任务批与网格批
 * 两层循环，每一层都会写遍暂存寄存器。 */
struct panvk_mesh_indirect_state {
   uint64_t cursor;
   uint32_t draws_left;
   uint32_t draw_id;
};

/* GPU 侧的网格批循环：准备内核按 B 写了批数 plan_n 与末批组数 plan_last。
 *
 * 剩余批次数与本批的起始网格组号放命令缓冲内存的 struct panvk_mesh_batch_state：
 * 循环体里的各段会把暂存寄存器写一遍，寄存器里的值活不过一次循环体。计数从控制块的
 * plan_n 装出，每轮先减 1 并写回；减 1 后为 0 的这一批是末批，组数取准备内核写的
 * plan_last，其余批组数取 B。批体之后从内存重装计数，作为下一轮的循环条件。plan_n
 * 为 0（本任务批没有派生网格组）时一次都不进。
 *
 * 本批的起始组号每轮加 B：批体之后从内存重装，加 B 再写回，不依赖批前装在寄存器里
 * 的值。
 */
static void
mesh_record_gpu_batches(struct mesh_record *r)
{
   struct panvk_cmd_buffer *cmdbuf = r->cmdbuf;

   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_index state = cs_scratch_reg64(b, 0);
   struct cs_index count = cs_scratch_reg32(b, 2);
   struct cs_index first = cs_scratch_reg32(b, 4);
   struct cs_index groups = cs_scratch_reg32(b, 5);
   struct cs_index plan_last = cs_scratch_reg32(b, 6);
   const unsigned grid[3] = {r->plan.mesh_batch, 1, 1};

   mesh_load_heap_base(cmdbuf, cs_scratch_reg64(b, 8), r->cell);
   cs_load32_to(b, count, cs_scratch_reg64(b, 8),
                offsetof(struct panvk_mesh_ctrl, plan_n));
   cs_flush_loads(b);

   /* 本任务批的网格组号从 0 起：每个任务批的批内线性号都从头数。 */
   cs_move64_to(b, state, r->batch_slot.gpu);
   cs_store32(b, count, state,
              offsetof(struct panvk_mesh_batch_state, batches_left));
   cs_move32_to(b, first, 0);
   cs_store32(b, first, state,
              offsetof(struct panvk_mesh_batch_state, mesh_first));
   cs_flush_stores(b);

   cs_while(b, MALI_CS_CONDITION_GREATER, count) {
      cs_add32(b, count, count, -1);
      cs_store32(b, count, state,
                 offsetof(struct panvk_mesh_batch_state, batches_left));
      cs_flush_stores(b);

      /* 本批的起始组号从内存装：它要跨批存活，批前的寄存器内容不被信任。 */
      cs_load32_to(b, first, state,
                   offsetof(struct panvk_mesh_batch_state, mesh_first));
      cs_flush_loads(b);

      /* 装 heap 起点、批体里的屏障与 IDVS 都会写 0 号暂存寄存器，状态槽的地址在
       * 批体之后再装。 */
      mesh_load_heap_base(cmdbuf, cs_scratch_reg64(b, 8), r->cell);
      cs_load32_to(b, plan_last, cs_scratch_reg64(b, 8),
                   offsetof(struct panvk_mesh_ctrl, plan_last));
      /* plan_last 要装进寄存器之后才用来算组数：先等这一笔载入完成。 */
      cs_flush_loads(b);
      cs_move32_to(b, groups, r->plan.mesh_batch);
      /* 减 1 之后为 0 的是末批：组数取准备内核写的 plan_last。 */
      cs_if(b, MALI_CS_CONDITION_EQUAL, count) {
         cs_move_reg32(b, groups, plan_last);
      }

      /* 主段的派发网格从内存取：x 是本批的组数，y、z 是 1。这个槽在每次绘制
       * 开头初始化，之后每轮只改 x。 */
      cs_move64_to(b, cs_scratch_reg64(b, 12), r->grid_slot.gpu);
      cs_store32(b, groups, cs_scratch_reg64(b, 12), 0);
      cs_flush_stores(b);

      /* 录制失败（命令缓冲内存不足）时不发这一批的作业，也不推进起始组号：命令缓冲
       * 已置错误，循环仍按计数结束。
       *
       * 统计的顶点数按一批的组数上限 B 换算：本批的组数只有 GPU 知道，末批的组数
       * 可以少于 B，末批的统计值因此是上界而非本批的实际值。 */
      if (mesh_record_batch(r, first, groups, grid, r->grid_slot.gpu,
                            mesh_batch_vertices(r, r->plan.mesh_batch))) {
         /* 下一轮的起始组号：批体重写过 0～15 号，先从内存重装再加 B 写回。 */
         cs_move64_to(b, state, r->batch_slot.gpu);
         cs_load32_to(b, first, state,
                      offsetof(struct panvk_mesh_batch_state, mesh_first));
         cs_flush_loads(b);
         cs_add32(b, first, first, (int32_t)r->plan.mesh_batch);
         cs_store32(b, first, state,
                    offsetof(struct panvk_mesh_batch_state, mesh_first));
         cs_flush_stores(b);
      }

      /* 循环条件的计数也从内存重装：批体写过 0～15 号暂存寄存器。 */
      cs_move64_to(b, state, r->batch_slot.gpu);
      cs_load32_to(b, count, state,
                   offsetof(struct panvk_mesh_batch_state, batches_left));
      cs_flush_loads(b);
   }
}

/* 准备内核的取用：设备第一次用到时编译并缓存（见 panvk_vX_internal_gs.c 的
 * get_mesh_setup_shader），这里取出变体、装它的推常量、建它的资源表，录制期各做
 * 一次。之后每轮或每批只派发。取不到或无法创建时写原因并返回假，调用方丢弃这次
 * 绘制。
 */
static bool
mesh_prepare_setup(struct mesh_record *r)
{
   struct panvk_cmd_buffer *cmdbuf = r->cmdbuf;
   struct panvk_shader *setup = NULL;
   VkResult result;

   result = panvk_per_arch(get_mesh_setup_shader)(
      to_panvk_device(cmdbuf->vk.base.device), &setup);
   if (result != VK_SUCCESS) {
      mesh_skip_setup(cmdbuf, r->command_name,
                      "no usable setup kernel for the mesh batch plan", 0,
                      result, r->gx, r->gy, r->gz);
      return false;
   }

   const struct panvk_shader_variant *main = panvk_shader_only_variant(setup);

   if (!panvk_priv_mem_check_alloc(main->spd)) {
      mesh_skip_setup(cmdbuf, r->command_name,
                      "a setup kernel without a binary", 0, VK_ERROR_UNKNOWN,
                      r->gx, r->gy, r->gz);
      return false;
   }

   /* 内核只读 heap 描述符单元的地址一项；推常量按图形 sysval 自装，装之前把这一项
    * 放进图形 sysval。 */
   cmdbuf->state.gfx.sysvals.mesh.heap_cell = r->cell;

   if (!mesh_setup_push_uniforms(cmdbuf, main, &r->setup.push_uniforms)) {
      mesh_skip_setup(cmdbuf, r->command_name,
                      "a setup kernel whose push uniforms could not be allocated "
                      "or packed",
                      main->fau.total_count, VK_ERROR_UNKNOWN, r->gx, r->gy,
                      r->gz);
      return false;
   }

   result = mesh_prepare_stage(cmdbuf, main, &r->setup.desc, 0);
   if (result != VK_SUCCESS) {
      mesh_skip_prepare(cmdbuf, r->command_name, r->gx, r->gy, r->gz, result);
      return false;
   }

   r->setup.main = main;
   return true;
}

/* 派发一次准备内核：一个工作组、一个调用。模式与一批的组数由调用方先写进控制块。 */
static void
mesh_launch_setup(struct mesh_record *r)
{
   struct panvk_cmd_buffer *cmdbuf = r->cmdbuf;
   const struct panvk_shader_variant *main = r->setup.main;
   const unsigned wg[3] = {
      main->cs.local_size.x,
      main->cs.local_size.y,
      main->cs.local_size.z,
   };
   const unsigned one_grid[3] = {1, 1, 1};

   panvk_per_arch(cmd_gs_launch_compute)(
      cmdbuf, main, panvk_priv_mem_dev_addr(main->spd),
      r->setup.desc.res_table, r->setup.push_uniforms, main->fau.total_count,
      false, 0, wg, one_grid, 0);
}

/* 一个任务批：任务主段、任务记录的前缀和、准备内核，之后是 GPU 侧的网格批。
 * first 与 groups 是命令流寄存器：直接绘制的批在 CPU 上展开时装立即数，GPU 侧的
 * 批循环里是算出来的值。grid 与 grid_addr 是任务主段的派发网格：直接绘制给立即数，
 * GPU 侧的批给派发网格槽的地址（x 是本批的组数，y、z 是 1）。返回假表示这一段建不
 * 出来（描述符或准备内核），调用方停止录制。
 */
static bool
mesh_record_task_batch(struct mesh_record *r, uint32_t index,
                       struct cs_index first, struct cs_index groups,
                       const unsigned grid[3], uint64_t grid_addr)
{
   struct panvk_cmd_buffer *cmdbuf = r->cmdbuf;

   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   struct panvk_cs_state *cs_state =
      &cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER];
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   const struct panvk_shader_variant *task_main = r->task_main;
   VkResult result;

   r->batch_index = index;

   /* 任务段先建它自己那一张表：任务主段与准备内核发起之前用它。 */
   result = mesh_prepare_stage(cmdbuf, task_main, &cmdbuf->state.gfx.ms.desc,
                               r->used_set_mask);
   if (result != VK_SUCCESS) {
      mesh_skip_prepare(cmdbuf, r->command_name, r->gx, r->gy, r->gz, result);
      return false;
   }

   /* 上一批的光栅段读完 heap 才写这一批的任务记录与控制块。 */
   cs_state->gs_compute_unsynced = true;
   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   struct cs_index heap = cs_scratch_reg64(b, 2);

   mesh_load_heap_base(cmdbuf, heap, r->cell);

   cs_store32(b, first, heap, offsetof(struct panvk_mesh_ctrl, task_first));
   cs_store32(b, groups, heap, offsetof(struct panvk_mesh_ctrl, task_groups));
   cs_move32_to(b, cs_scratch_reg32(b, 0), 0);
   cs_store32(b, cs_scratch_reg32(b, 0), heap,
              offsetof(struct panvk_mesh_ctrl, mesh_total));
   cs_store32(b, cs_scratch_reg32(b, 0), heap,
              offsetof(struct panvk_mesh_ctrl, mesh_first));
   cs_move32_to(b, cs_scratch_reg32(b, 0), PANVK_MESH_SETUP_AFTER_TASK);
   cs_store32(b, cs_scratch_reg32(b, 0), heap,
              offsetof(struct panvk_mesh_ctrl, mode));
   /* 准备内核按 plan_B 分批，两种模式各取一批的组数：任务批之后的一批是网格的批，
    * 取网格一批的组数。 */
   cs_move32_to(b, cs_scratch_reg32(b, 0), r->plan.mesh_batch);
   cs_store32(b, cs_scratch_reg32(b, 0), heap,
              offsetof(struct panvk_mesh_ctrl, plan_B));

   /* 任务主段的派发网格：GPU 侧的批从内存取，这一版要在装前缀和参数块的地址之前
    * 写：那里用 4、5 号暂存寄存器装地址，而组数可能就在 5 号。 */
   if (grid_addr != 0) {
      cs_move64_to(b, cs_scratch_reg64(b, 8), grid_addr);
      cs_store32(b, groups, cs_scratch_reg64(b, 8), 0);
   }

   /* 任务记录第 3 字（累计组数）的前缀和参数：记录从 heap + task_off 起，步长是
    * 任务记录的步长，负责字是第 3 个字（PANVK_MESH_TASK_COUNT_OFF）。 */
   mesh_store_prefix_params(cmdbuf, &r->task_params, heap,
                            r->plan.task_off + PANVK_MESH_TASK_COUNT_OFF, groups,
                            r->task_stride);
   cs_flush_stores(b);

   /* 任务主段：每批的起始任务组号与任务网格从控制块读。 */
   cmdbuf->state.gfx.sysvals.mesh.heap_cell = r->cell;

   result = panvk_per_arch(cmd_prepare_push_uniforms)(cmdbuf, task_main, 1);
   if (result != VK_SUCCESS) {
      mesh_skip_push_uniforms(cmdbuf, r->command_name, index, result);
      return false;
   }

   const unsigned task_wg[3] = {
      task_main->cs.local_size.x,
      task_main->cs.local_size.y,
      task_main->cs.local_size.z,
   };
   const uint64_t task_push =
      cmdbuf->state.gfx.ms.push_uniforms[PANVK_MS_VARIANT_MAIN] |
      ((uint64_t)task_main->fau.total_count << 56);

   panvk_per_arch(cmd_gs_launch_compute)(
      cmdbuf, task_main, panvk_priv_mem_dev_addr(task_main->spd),
      cmdbuf->state.gfx.ms.desc.res_table, task_push, task_main->fau.total_count,
      false, 0, task_wg, grid, grid_addr);

   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   /* 任务记录就地变成累计组数：网格主段按它在记录上二分查找。 */
   struct panvk_precomp_ctx precomp = panvk_per_arch(precomp_vt)(cmdbuf);

   panlib_gs_prefix_sum(&precomp, panlib_1d(1), PANLIB_BARRIER_NONE,
                        r->task_params.gpu);

   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   /* 准备内核（AFTER_TASK）：按网格一批的组数把本任务批派生的网格组数写成批计划。 */
   mesh_launch_setup(r);

   /* 批计划写给网格的批循环读：先等内核写完。 */
   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   /* 网格的批用主段那一张表，光栅段的绘制准备也取它：任务段的表到这里不再被读。 */
   result = mesh_prepare_stage(cmdbuf, r->main, &cmdbuf->state.gfx.ms.desc,
                               r->used_set_mask);
   if (result != VK_SUCCESS) {
      mesh_skip_prepare(cmdbuf, r->command_name, r->gx, r->gy, r->gz, result);
      return false;
   }

   mesh_record_gpu_batches(r);
   return true;
}

/* 有任务段：任务批数在 CPU 上已知，按批展开；网格的批由每批末尾的循环发。 */
static void
mesh_record_task_batches(struct mesh_record *r)
{
   struct panvk_cmd_buffer *cmdbuf = r->cmdbuf;

   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   const uint32_t batch = r->plan.task_batch;
   const uint32_t batch_count = panvk_mesh_batch_count(r->total, batch);

   for (uint32_t i = 0; i < batch_count; i++) {
      const struct panvk_mesh_batch range =
         panvk_mesh_batch(r->total, batch, i);

      if (mesh_trace_enabled()) {
         mesa_logi("panvk: mesh trace: command buffer %p task batch %u of %u: "
                   "first task group %u, %u task groups",
                   (void *)cmdbuf, i, batch_count, range.first, range.groups);
      }

      r->batch_index = i;
      cs_move32_to(b, cs_scratch_reg32(b, 6), range.first);
      cs_move32_to(b, cs_scratch_reg32(b, 7), range.groups);

      const unsigned task_grid[3] = {range.groups, 1, 1};

      if (!mesh_record_task_batch(r, i, cs_scratch_reg32(b, 6),
                                  cs_scratch_reg32(b, 7), task_grid, 0))
         return;
   }
}

/* GPU 侧的任务批循环：间接绘制的任务组数只有 GPU 知道，准备内核按 T（任务一批的
 * 组数）把本次绘制的批计划写进控制块的 plan_n 与 plan_last。
 *
 * 剩余批次数与本批的起始任务组号放命令缓冲内存的 struct
 * panvk_mesh_task_batch_state，理由与网格批循环相同。计数从 plan_n 装出，每轮先
 * 减 1 并写回；减 1 后为 0 的这一批是末批，组数取 plan_last，其余批组数取 T。
 * plan_n 为 0（任务网格算出 0 个组）时一次都不进。起始任务组号每轮加 T：末批的组数
 * 可以少于 T，起始号仍按整批推进。
 */
static void
mesh_record_gpu_task_batches(struct mesh_record *r)
{
   struct panvk_cmd_buffer *cmdbuf = r->cmdbuf;

   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_index state = cs_scratch_reg64(b, 0);
   struct cs_index count = cs_scratch_reg32(b, 2);
   struct cs_index first = cs_scratch_reg32(b, 4);
   struct cs_index groups = cs_scratch_reg32(b, 5);
   struct cs_index plan_last = cs_scratch_reg32(b, 6);
   const unsigned task_grid[3] = {r->plan.task_batch, 1, 1};

   mesh_load_heap_base(cmdbuf, cs_scratch_reg64(b, 8), r->cell);
   cs_load32_to(b, count, cs_scratch_reg64(b, 8),
                offsetof(struct panvk_mesh_ctrl, plan_n));
   cs_flush_loads(b);

   /* 本次绘制的任务组号从 0 起。 */
   cs_move64_to(b, state, r->task_batch_slot.gpu);
   cs_store32(b, count, state,
              offsetof(struct panvk_mesh_task_batch_state, batches_left));
   cs_move32_to(b, first, 0);
   cs_store32(b, first, state,
              offsetof(struct panvk_mesh_task_batch_state, task_first));
   cs_flush_stores(b);

   cs_while(b, MALI_CS_CONDITION_GREATER, count) {
      cs_add32(b, count, count, -1);
      cs_store32(b, count, state,
                 offsetof(struct panvk_mesh_task_batch_state, batches_left));
      cs_flush_stores(b);

      /* 本批的起始组号从内存装：它要跨批存活，批前的寄存器内容不被信任。 */
      cs_load32_to(b, first, state,
                   offsetof(struct panvk_mesh_task_batch_state, task_first));
      cs_flush_loads(b);

      /* 装 heap 起点、批体里的屏障与 IDVS 都会写 0 号暂存寄存器，状态槽的地址在
       * 批体之后再装。 */
      mesh_load_heap_base(cmdbuf, cs_scratch_reg64(b, 8), r->cell);
      cs_load32_to(b, plan_last, cs_scratch_reg64(b, 8),
                   offsetof(struct panvk_mesh_ctrl, plan_last));
      cs_flush_loads(b);
      cs_move32_to(b, groups, r->plan.task_batch);
      /* 减 1 之后为 0 的是末批：组数取准备内核写的 plan_last。 */
      cs_if(b, MALI_CS_CONDITION_EQUAL, count) {
         cs_move_reg32(b, groups, plan_last);
      }

      /* 录制失败（命令缓冲内存不足）时不发这一批的作业，也不推进起始组号：命令缓冲
       * 已置错误，循环仍按计数结束。 */
      if (mesh_record_task_batch(r, r->batch_index, first, groups, task_grid,
                                 r->task_grid_slot.gpu)) {
         /* 下一轮的起始组号：批体重写过 0～15 号，先从内存重装再加 T 写回。 */
         cs_move64_to(b, state, r->task_batch_slot.gpu);
         cs_load32_to(b, first, state,
                      offsetof(struct panvk_mesh_task_batch_state, task_first));
         cs_flush_loads(b);
         cs_add32(b, first, first, (int32_t)r->plan.task_batch);
         cs_store32(b, first, state,
                    offsetof(struct panvk_mesh_task_batch_state, task_first));
         cs_flush_stores(b);
      }

      /* 循环条件的计数也从内存重装：批体写过 0～15 号暂存寄存器。 */
      cs_move64_to(b, state, r->task_batch_slot.gpu);
      cs_load32_to(b, count, state,
                   offsetof(struct panvk_mesh_task_batch_state, batches_left));
      cs_flush_loads(b);
   }
}

/* 间接绘制的录制在本文件后面：三条命令共用判定与准备，这里先声明。 */
static void
mesh_record_indirect(struct mesh_record *r);

/* 开头的控制块：划分字段、本次绘制的组数、视图号与三个查询地址。写之前先等上一次
 * 用到 heap 的绘制读完它，写完等写完成，之后的作业才读。
 */
static void
mesh_write_ctrl(struct mesh_record *r)
{
   struct panvk_cmd_buffer *cmdbuf = r->cmdbuf;

   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   struct panvk_cs_state *cs_state =
      &cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER];
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_index heap = cs_scratch_reg64(b, 2);
   struct cs_index val = cs_scratch_reg32(b, 0);

   cs_state->gs_compute_unsynced = true;
   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   mesh_load_heap_base(cmdbuf, heap, r->cell);

#define MESH_CTRL_U32(__field, __value)                                        \
   do {                                                                        \
      cs_move32_to(b, val, (uint32_t)(__value));                               \
      cs_store32(b, val, heap, offsetof(struct panvk_mesh_ctrl, __field));     \
   } while (0)

   MESH_CTRL_U32(grid[0], r->grid[0]);
   MESH_CTRL_U32(grid[1], r->grid[1]);
   MESH_CTRL_U32(grid[2], r->grid[2]);
   MESH_CTRL_U32(total, r->total);
   MESH_CTRL_U32(draw_id, 0);
   MESH_CTRL_U32(view_index, r->view_index);

   MESH_CTRL_U32(task_off, r->plan.task_off);
   MESH_CTRL_U32(task_stride, r->task_stride);
   MESH_CTRL_U32(task_batch, r->plan.task_batch);
   MESH_CTRL_U32(vcount_off, r->plan.vcount_off);
   MESH_CTRL_U32(slots_off, r->plan.slots_off);
   MESH_CTRL_U32(slot_B, r->slot_B);
   MESH_CTRL_U32(mesh_batch, r->plan.mesh_batch);

   MESH_CTRL_U32(task_first, 0);
   MESH_CTRL_U32(task_groups, 0);
   MESH_CTRL_U32(mesh_first, 0);
   MESH_CTRL_U32(mesh_groups, 0);

   MESH_CTRL_U32(mode, PANVK_MESH_SETUP_DRAW);
   MESH_CTRL_U32(plan_B, r->plan.mesh_batch);
   MESH_CTRL_U32(plan_n, 0);
   MESH_CTRL_U32(plan_last, 0);

   MESH_CTRL_U32(mesh_total, 0);
   MESH_CTRL_U32(rast_vertices, 0);

#undef MESH_CTRL_U32

   cs_move64_to(b, cs_scratch_reg64(b, 0), r->task_inv_addr);
   cs_store64(b, cs_scratch_reg64(b, 0), heap,
              offsetof(struct panvk_mesh_ctrl, task_inv_addr));
   cs_move64_to(b, cs_scratch_reg64(b, 0), r->mesh_inv_addr);
   cs_store64(b, cs_scratch_reg64(b, 0), heap,
              offsetof(struct panvk_mesh_ctrl, mesh_inv_addr));
   cs_move64_to(b, cs_scratch_reg64(b, 0), r->mesh_prims_addr);
   cs_store64(b, cs_scratch_reg64(b, 0), heap,
              offsetof(struct panvk_mesh_ctrl, mesh_prims_addr));

   cs_flush_stores(b);
}

/* 三个查询计数器在结果缓冲里的地址。管线统计的结果按启用的位压缩排列，任务与网格
 * 调用数两位的地址由 panvk_pipeline_stat_addr 给出；没启用的位返回 0，着色器把 0 当
 * 不计。任务调用数只在有任务段时写（没有任务段就没有调用，写了也是加 0）。
 *
 * 网格图元生成查询的报告地址由 Begin 记在图形状态的独立槽里（见
 * csf/panvk_vX_cmd_query.c 与 panvk_cmd_draw.h 的 panvk_mesh_prims_query_state），
 * 不与图元生成查询共用：两种查询同时活动是合法用法。没有活动的查询时地址是 0，
 * 着色器按 0 判不计。
 *
 * 多视图渲染里整次绘制逐视图重放，每一遍都写同一组地址：计数的累加次数因此是视图数
 * 倍，规范允许查询的值按视图数累计。
 */
static void
mesh_query_addrs(struct panvk_cmd_buffer *cmdbuf, bool has_task,
                 uint64_t *task_inv_addr, uint64_t *mesh_inv_addr,
                 uint64_t *mesh_prims_addr)
{
   const uint64_t base = cmdbuf->state.pipeline_stats.base;
   const VkQueryPipelineStatisticFlags flags = cmdbuf->state.pipeline_stats.flags;

   *task_inv_addr =
      base && has_task
         ? panvk_pipeline_stat_addr(
              base, flags,
              VK_QUERY_PIPELINE_STATISTIC_TASK_SHADER_INVOCATIONS_BIT_EXT)
         : 0;
   *mesh_inv_addr =
      base ? panvk_pipeline_stat_addr(
                base, flags,
                VK_QUERY_PIPELINE_STATISTIC_MESH_SHADER_INVOCATIONS_BIT_EXT)
           : 0;
   *mesh_prims_addr = cmdbuf->state.gfx.mesh_prims_query.report;
}

/* 在 GPU 侧的批循环之外发一次顶点数为 0 的光栅段绘制，把绘制状态建在循环之外。
 *
 * 间接绘制与有任务段的绘制，光栅段的绘制录在 cs_while 的循环体里（mesh_record_indirect、
 * mesh_record_gpu_batches），而绘制准备（prepare_draw）里有只在录制时发一次的命令：
 * 帧内第一次绘制建分块器上下文的 store（get_tiler_desc）、只在状态置脏时写的 IDVS
 * 寄存器。循环在执行时一轮都不运行（计数缓冲给 0、间接参数算出 0 个组）时这些命令都
 * 不执行，录制一侧却已认为状态建好：分块器上下文没有初始化，片元作业照内存里留下的
 * 上一次渲染的图元表画，后面的绘制也按没写过的寄存器发。上游 panvk 的
 * panvk_cmd_draw_indirect 同样在循环之外调 prepare_draw，循环里只发 RUN_IDVS。
 *
 * 这一次绘制的顶点数从一个写 0 的字装，不画任何图元。不复用 count_slot：那个字由命令流
 * 在每批之前写，同一命令缓冲再次提交时内存里留的是上一次的值。命令缓冲内存不足时丢弃
 * 这次绘制并写原因。 */
static bool
mesh_emit_rast_state(struct mesh_record *r)
{
   struct panvk_cmd_buffer *cmdbuf = r->cmdbuf;

   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, PANVK_SUBQUEUE_FRAGMENT);
   struct pan_ptr empty =
      panvk_cmd_alloc_dev_mem(cmdbuf, desc, sizeof(uint32_t), 4);

   if (!empty.gpu) {
      mesh_skip_memory(cmdbuf, r->command_name, r->gx, r->gy, r->gz);
      return false;
   }

   *(uint32_t *)empty.cpu = 0;

   /* 光栅段的推常量每次绘制重打包，heap 单元取这次绘制的值，与循环里的绘制相同。 */
   cmdbuf->state.gfx.sysvals.mesh.heap_cell = r->cell;
   panvk_per_arch(cmd_draw_mesh_rast)(cmdbuf, empty.gpu, 0);
   return true;
}

/* 三条绘制命令共同的判定与准备：没有网格着色器、任务段与网格段的形状不一致、网格
 * 不合法（只对直接绘制）、多视图、heap、两段的二进制与输出槽布局、划分与批计划、
 * 命令缓冲内存，最后写控制块并按有无任务段与直接/间接进入各自的循环。
 *
 * indirect 为 NULL 表示直接绘制，gx、gy、gz 是应用给的组数；否则是间接绘制的参数，
 * 三个组数在 GPU 上才读到，由准备内核按同一规则算成组数，算成 0 时没有批。
 * view_index 是这一遍画的视图号：多视图渲染里按视图掩码的每一位重放整次绘制，每一遍
 * 传自己的视图号；不拆视图时为 0。
 */
static void
mesh_draw_common(struct panvk_cmd_buffer *cmdbuf, const char *command_name,
                 const struct panvk_draw_info *indirect, uint32_t gx,
                 uint32_t gy, uint32_t gz, uint32_t view_index)
{
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, PANVK_SUBQUEUE_FRAGMENT);
   const struct panvk_shader *shader = get_ms(cmdbuf);
   const struct panvk_shader *task = get_task(cmdbuf);

   if (shader == NULL) {
      mesh_skip_no_shader(cmdbuf, command_name, gx, gy, gz);
      return;
   }

   /* 有任务段的一版网格着色器从任务记录还原组号并读 payload，没有的一版按控制块的
    * grid 还原；绑定的任务段与网格段的形状必须一致，否则这一份记录格式对不上。 */
   if (shader->mesh_has_task != (task != NULL)) {
      mesh_skip_shape(cmdbuf, command_name, shader, task, gx, gy, gz);
      return;
   }

   if (indirect == NULL) {
      const enum panvk_mesh_grid_check check =
         panvk_mesh_check_grid(gx, gy, gz);

      switch (check) {
      case PANVK_MESH_GRID_OK:
         break;
      case PANVK_MESH_GRID_NOOP:
         /* 任一维为 0：没有工作组，什么都不发。 */
         return;
      case PANVK_MESH_GRID_BAD_DIM:
      case PANVK_MESH_GRID_BAD_TOTAL:
         mesh_skip_bad_grid(cmdbuf, command_name, check, gx, gy, gz);
         return;
      }
   }

   if (cmdbuf->state.gfx.render.view_mask != 0 &&
       !(cmdbuf->state.gfx.render.view_mask & BITFIELD_BIT(view_index))) {
      /* 逐视图重放只按渲染通道视图掩码里的位调用（见 mesh_draw_views）；走到这里
       * 说明视图号不在掩码里，是重放循环之外的调用。 */
      mesh_skip_multiview(cmdbuf, command_name, gx, gy, gz);
      return;
   }

   /* heap 第一次用到时初始化：主命令缓冲把描述符单元的 bottom 清零、base 在执行
    * 时由命令流从子队列上下文补写；次级命令缓冲由主命令缓冲在执行时补。 */
   VkResult result = panvk_per_arch(cmd_init_poly_heap)(cmdbuf, false);
   if (result != VK_SUCCESS) {
      mesh_skip_heap(cmdbuf, command_name, gx, gy, gz, result);
      return;
   }

   const uint64_t cell = panvk_per_arch(cmd_poly_heap_cell)(cmdbuf);
   if (cell == 0) {
      mesh_skip_heap(cmdbuf, command_name, gx, gy, gz,
                     VK_ERROR_OUT_OF_DEVICE_MEMORY);
      return;
   }

   const struct panvk_shader_variant *main =
      panvk_shader_ms_variant(shader, PANVK_MS_VARIANT_MAIN);

   if (!panvk_priv_mem_check_alloc(main->spd)) {
      mesh_skip_main(cmdbuf, command_name, "no main stage binary", gx, gy, gz);
      return;
   }

   if (shader->mesh_layout.slot_B == 0) {
      mesh_skip_main(cmdbuf, command_name, "no usable output slot layout", gx,
                     gy, gz);
      return;
   }

   /* 任务段的记录步长。payload 的上限在编译时已拒绝；步长分不出组数时（任务区放
    * 不下一条记录）下面的 task_batch 检查会丢弃这次绘制。 */
   uint32_t task_stride = 0;

   if (task != NULL) {
      const struct panvk_shader_variant *task_main =
         &task->variants[PANVK_TS_VARIANT_MAIN];

      if (!panvk_priv_mem_check_alloc(task_main->spd)) {
         mesh_skip_task(cmdbuf, command_name, "no task stage binary", task,
                        task_main->bin_size, gx, gy, gz);
         return;
      }

      task_stride = panvk_mesh_task_stride(task->task_payload_B);
   }

   struct mesh_record r = {
      .cmdbuf = cmdbuf,
      .command_name = command_name,
      .main = main,
      .task_main = task ? &task->variants[PANVK_TS_VARIANT_MAIN] : NULL,
      .cell = cell,
      .plan = panvk_mesh_heap_plan(shader->mesh_layout.slot_B, task_stride),
      .task_stride = task_stride,
      .indirect = indirect,
      .view_index = view_index,
   };

   mesh_query_addrs(cmdbuf, task != NULL, &r.task_inv_addr, &r.mesh_inv_addr,
                    &r.mesh_prims_addr);

   /* 间接绘制的组数在 GPU 上才读到，三个字先留 0：控制块的 grid 每轮由命令流从
    * 间接缓冲拷进，total 与批计划由准备内核写。 */
   r.total = (uint32_t)((uint64_t)gx * gy * gz);
   r.grid[0] = gx;
   r.grid[1] = gy;
   r.grid[2] = gz;
   r.gx = gx;
   r.gy = gy;
   r.gz = gz;
   r.used_set_mask =
      main->desc_info.used_set_mask |
      (r.task_main ? r.task_main->desc_info.used_set_mask : 0);

   if (r.plan.mesh_batch == 0) {
      mesh_skip_main(cmdbuf, command_name, "no usable output slot layout", gx,
                     gy, gz);
      return;
   }

   if (task != NULL && r.plan.task_batch == 0) {
      mesh_skip_task(cmdbuf, command_name, "no usable task record stride", task,
                     task_stride, gx, gy, gz);
      return;
   }

   /* 一个输出槽的图元数与顶点数，按一批的组数换算统计用的顶点数上界。 */
   r.max_primitives = shader->mesh_layout.max_primitives;
   r.prim_verts = shader->mesh_layout.prim_verts;
   r.slot_B = shader->mesh_layout.slot_B;

   r.vcount_params = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, sizeof(struct poly_geometry_params), 256);

   if (task != NULL)
      r.task_params = panvk_cmd_alloc_dev_mem(
         cmdbuf, desc, sizeof(struct poly_geometry_params), 256);

   r.grid_slot = panvk_cmd_alloc_dev_mem(cmdbuf, desc, 3 * sizeof(uint32_t), 4);
   r.count_slot = panvk_cmd_alloc_dev_mem(cmdbuf, desc, sizeof(uint32_t), 4);
   r.batch_slot = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, sizeof(struct panvk_mesh_batch_state), 4);

   if (indirect != NULL) {
      r.indirect_slot = panvk_cmd_alloc_dev_mem(
         cmdbuf, desc, sizeof(struct panvk_mesh_indirect_state), 8);

      if (task != NULL) {
         r.task_grid_slot =
            panvk_cmd_alloc_dev_mem(cmdbuf, desc, 3 * sizeof(uint32_t), 4);
         r.task_batch_slot = panvk_cmd_alloc_dev_mem(
            cmdbuf, desc, sizeof(struct panvk_mesh_task_batch_state), 4);
      }
   }

   if (!r.vcount_params.gpu || (task != NULL && !r.task_params.gpu) ||
       !r.grid_slot.gpu || !r.count_slot.gpu || !r.batch_slot.gpu ||
       (indirect != NULL &&
        (!r.indirect_slot.gpu ||
         (task != NULL && (!r.task_grid_slot.gpu || !r.task_batch_slot.gpu))))) {
      mesh_skip_memory(cmdbuf, command_name, gx, gy, gz);
      return;
   }

   /* 前缀和参数只填三项，其余留 0；派发网格槽的 y、z 固定是 1，x 每轮改。批状态槽
    * 的两个字由 GPU 侧的批循环在每批开头重写，这里只清零。 */
   memset(r.vcount_params.cpu, 0, sizeof(struct poly_geometry_params));

   if (task != NULL)
      memset(r.task_params.cpu, 0, sizeof(struct poly_geometry_params));

   uint32_t *grid_words = r.grid_slot.cpu;

   grid_words[0] = 0;
   grid_words[1] = 1;
   grid_words[2] = 1;
   *(uint32_t *)r.count_slot.cpu = 0;
   *(struct panvk_mesh_batch_state *)r.batch_slot.cpu =
      (struct panvk_mesh_batch_state){0};

   if (indirect != NULL) {
      /* 外层循环的状态槽清零。游标、剩余绘制数与轮号都在执行期由命令流写：同一
       * 命令缓冲可以提交多次，内存里留的是上一次提交推进后的值，不能沿用。 */
      *(struct panvk_mesh_indirect_state *)r.indirect_slot.cpu =
         (struct panvk_mesh_indirect_state){0};

      if (task != NULL) {
         uint32_t *task_grid_words = r.task_grid_slot.cpu;

         task_grid_words[0] = 0;
         task_grid_words[1] = 1;
         task_grid_words[2] = 1;
         *(struct panvk_mesh_task_batch_state *)r.task_batch_slot.cpu =
            (struct panvk_mesh_task_batch_state){0};
      }
   }

   /* 批数只有 GPU 知道的绘制（间接绘制、有任务段的绘制），光栅段的绘制录在 GPU 侧
    * 的循环里，先在循环之外发一次光栅段的状态。 */
   if (indirect != NULL || task != NULL) {
      if (!mesh_emit_rast_state(&r))
         return;
   }

   /* 无任务段：网格的批全部用主段那一张表。有任务段的表在各任务批里按段重建。 */
   if (task == NULL) {
      result = mesh_prepare_stage(cmdbuf, r.main, &cmdbuf->state.gfx.ms.desc,
                                  r.used_set_mask);
      if (result != VK_SUCCESS) {
         mesh_skip_prepare(cmdbuf, command_name, gx, gy, gz, result);
         return;
      }
   }

   /* 准备内核：间接绘制每轮按 DRAW 模式派发，有任务段的直接绘制在任务批之后按
    * AFTER_TASK 派发。其余情况用不到。 */
   if (indirect != NULL || task != NULL) {
      if (!mesh_prepare_setup(&r))
         return;
   }

   mesh_write_ctrl(&r);

   if (indirect != NULL)
      mesh_record_indirect(&r);
   else if (task != NULL)
      mesh_record_task_batches(&r);
   else
      mesh_record_plain_batches(&r);
}

/* 一次网格绘制的全部录制：视图掩码为 0 时照原样发一次；不为 0 时按掩码的每一位重放
 * 整次绘制（任务批、主段、前缀和、光栅段与间接绘制的循环），每一遍在控制块的
 * view_index 写这一遍的视图号。理由：网格段可以读视图号并按视图输出不同的图元，同一
 * 次执行只能给出一个视图的图元。
 *
 * 分块器的视图掩码每一遍都是渲染通道的整个掩码，与普通多视图绘制相同（上游 panvk
 * 的做法）：光栅段为掩码的每一位各写一份位置（store_per_view_output），只有视图号等于
 * 这一遍的那一份是槽里的值，其余写到裁剪体之外（见 panvk_nir_mesh_rast.c）。掩码不
 * 收窄成一位：后端按绝对视图号决定每一份在位置 FIFO 里的位置，光栅段与分块器按同一个
 * 掩码配对；只写一份位置、把掩码收窄成视图号不为 0 的一位时，开发板上这一视图的图元
 * 缺失并出现杂散像素。
 */
static void
mesh_draw_views(struct panvk_cmd_buffer *cmdbuf, const char *command_name,
                const struct panvk_draw_info *indirect, uint32_t gx, uint32_t gy,
                uint32_t gz)
{
   const uint32_t render_view_mask = cmdbuf->state.gfx.render.view_mask;

   if (render_view_mask == 0) {
      mesh_draw_common(cmdbuf, command_name, indirect, gx, gy, gz, 0);
      return;
   }

   u_foreach_bit(view, render_view_mask)
      mesh_draw_common(cmdbuf, command_name, indirect, gx, gy, gz, view);
}

/* 直接绘制：录制期间置预编译覆盖，前缀和随之受条件渲染的谓词控制；主段与光栅段的
 * 作业各自在发出处套谓词包装（见 cmd_gs_launch_compute 与 emit_idvs）。 */
static void
mesh_draw(struct panvk_cmd_buffer *cmdbuf, const char *command_name,
          uint32_t gx, uint32_t gy, uint32_t gz)
{
   const bool cover_precomp_prev =
      panvk_cond_render_cover_precomp_begin(cmdbuf);

   mesh_draw_views(cmdbuf, command_name, NULL, gx, gy, gz);
   panvk_cond_render_cover_precomp_end(cmdbuf, cover_precomp_prev);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDrawMeshTasksEXT)(VkCommandBuffer commandBuffer,
                                    uint32_t groupCountX, uint32_t groupCountY,
                                    uint32_t groupCountZ)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   mesh_draw(cmdbuf, "vkCmdDrawMeshTasksEXT", groupCountX, groupCountY,
             groupCountZ);
}

/* 一轮间接绘制：把三个组数从游标拷进控制块的 grid，写轮号，派发 DRAW 模式的准备
 * 内核，之后进入该绘制的任务批循环或网格批循环。游标与轮号从命令缓冲内存装：
 * 它们跨轮存活，循环体写过 0～15 号暂存寄存器。
 */
static void
mesh_record_indirect_round(struct mesh_record *r)
{
   struct panvk_cmd_buffer *cmdbuf = r->cmdbuf;

   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   struct panvk_cs_state *cs_state =
      &cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER];
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_index state = cs_scratch_reg64(b, 0);
   struct cs_index cursor = cs_scratch_reg64(b, 2);
   struct cs_index grid = cs_scratch_reg_tuple(b, 4, 3);
   struct cs_index draw_id = cs_scratch_reg32(b, 7);
   struct cs_index heap = cs_scratch_reg64(b, 8);

   /* 上一轮的光栅段可能还在读 heap：等它读完再写这一轮的 grid 与 draw_id。 */
   cs_state->gs_compute_unsynced = true;
   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   cs_move64_to(b, state, r->indirect_slot.gpu);
   cs_load64_to(b, cursor, state,
                offsetof(struct panvk_mesh_indirect_state, cursor));
   cs_load32_to(b, draw_id, state,
                offsetof(struct panvk_mesh_indirect_state, draw_id));
   cs_flush_loads(b);

   /* 三个组数整笔拷进控制块：字段在控制块开头连续排列。 */
   cs_load_to(b, grid, cursor, BITFIELD_MASK(3), 0);
   cs_flush_loads(b);

   mesh_load_heap_base(cmdbuf, heap, r->cell);
   cs_store(b, grid, heap, BITFIELD_MASK(3),
            offsetof(struct panvk_mesh_ctrl, grid));
   cs_store32(b, draw_id, heap, offsetof(struct panvk_mesh_ctrl, draw_id));

   /* 本轮按网格取组数与批计划。有任务段时一批的组数取任务批的组数，网格的批由任务
    * 批之后的 AFTER_TASK 另算（那时 plan_B 取网格一批的组数）。 */
   cs_move32_to(b, cs_scratch_reg32(b, 0), PANVK_MESH_SETUP_DRAW);
   cs_store32(b, cs_scratch_reg32(b, 0), heap,
              offsetof(struct panvk_mesh_ctrl, mode));
   cs_move32_to(b, cs_scratch_reg32(b, 0),
                r->task_main != NULL ? r->plan.task_batch : r->plan.mesh_batch);
   cs_store32(b, cs_scratch_reg32(b, 0), heap,
              offsetof(struct panvk_mesh_ctrl, plan_B));
   cs_flush_stores(b);

   /* 准备内核写 total 与批计划，屏障之后的循环才读。 */
   mesh_launch_setup(r);
   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   if (r->task_main != NULL)
      mesh_record_gpu_task_batches(r);
   else
      mesh_record_gpu_batches(r);
}

/* 两条间接绘制命令的外层循环：绘制数取 drawCount，带计数缓冲时从计数缓冲读一个
 * 32 位数与 maxDrawCount 取较小值；drawCount 为 0 时入口已经返回。游标、剩余绘制数
 * 与轮号放命令缓冲内存的 struct panvk_mesh_indirect_state，循环之前按本次绘制写一遍，
 * 每轮从内存重装。录制期不写这三项：同一命令缓冲的每一次提交都要从间接缓冲的起点
 * 与轮号 0 重新开始。
 *
 * 步长只在可能多于一次绘制时推进：只有一次绘制时用不到步长（与
 * panvk_cmd_draw_indirect 相同）。
 */
static void
mesh_record_indirect(struct mesh_record *r)
{
   struct panvk_cmd_buffer *cmdbuf = r->cmdbuf;

   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   const struct panvk_draw_info *draw = r->indirect;
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_index state = cs_scratch_reg64(b, 0);
   struct cs_index cursor = cs_scratch_reg64(b, 2);
   struct cs_index max_draws = cs_scratch_reg32(b, 10);
   struct cs_index left = cs_scratch_reg32(b, 6);
   struct cs_index draw_id = cs_scratch_reg32(b, 7);

   /* 绘制数写进循环状态。计数缓冲里的数量最多算到 maxDrawCount。 */
   if (draw->indirect.count_buffer_dev_addr != 0) {
      cs_move32_to(b, max_draws, draw->indirect.draw_count);
      cs_move64_to(b, cs_scratch_reg64(b, 8),
                   draw->indirect.count_buffer_dev_addr);
      cs_load32_to(b, left, cs_scratch_reg64(b, 8), 0);
      cs_umin32(b, left, left, max_draws);
   } else {
      cs_move32_to(b, left, draw->indirect.draw_count);
   }

   /* 游标与轮号也在执行期写：同一命令缓冲第二次提交时，内存里留的是上一次提交
    * 推进到的位置与轮号，不能沿用。游标取间接缓冲的起点，轮号从 0 起。 */
   cs_move64_to(b, state, r->indirect_slot.gpu);
   cs_move64_to(b, cursor, draw->indirect.buffer_dev_addr);
   cs_store64(b, cursor, state,
              offsetof(struct panvk_mesh_indirect_state, cursor));
   cs_move32_to(b, draw_id, 0);
   cs_store32(b, draw_id, state,
              offsetof(struct panvk_mesh_indirect_state, draw_id));
   cs_store32(b, left, state,
              offsetof(struct panvk_mesh_indirect_state, draws_left));
   cs_flush_stores(b);

   /* 上一次绘制读完 heap 才写这一次的：循环体开头第一段计算前的屏障靠这个记号发出
    * 来（见 cmd_gs_compute_barrier）。 */
   cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].gs_compute_unsynced = true;

   cs_while(b, MALI_CS_CONDITION_GREATER, left) {
      mesh_record_indirect_round(r);

      /* 推进游标、轮号与剩余绘制数：循环体写过 0～15 号暂存寄存器，三个值都从内存
       * 重装再改。 */
      cs_move64_to(b, state, r->indirect_slot.gpu);

      if (draw->indirect.draw_count > 1) {
         cs_load64_to(b, cursor, state,
                      offsetof(struct panvk_mesh_indirect_state, cursor));
         cs_flush_loads(b);
         cs_add64(b, cursor, cursor, draw->indirect.stride);
         cs_store64(b, cursor, state,
                    offsetof(struct panvk_mesh_indirect_state, cursor));
      }

      cs_load32_to(b, draw_id, state,
                   offsetof(struct panvk_mesh_indirect_state, draw_id));
      cs_add32(b, draw_id, draw_id, 1);
      cs_store32(b, draw_id, state,
                 offsetof(struct panvk_mesh_indirect_state, draw_id));
      cs_load32_to(b, left, state,
                   offsetof(struct panvk_mesh_indirect_state, draws_left));
      cs_add32(b, left, left, -1);
      cs_store32(b, left, state,
                 offsetof(struct panvk_mesh_indirect_state, draws_left));
      cs_flush_stores(b);

      /* 循环条件的计数也从内存重装。 */
      cs_move64_to(b, state, r->indirect_slot.gpu);
      cs_load32_to(b, left, state,
                   offsetof(struct panvk_mesh_indirect_state, draws_left));
      cs_flush_loads(b);
   }
}

/* 间接绘制：判定与准备同直接绘制，组数在 GPU 上取；录制期间置预编译覆盖。多视图
 * 渲染里同样逐视图重放：每一遍都从头执行外层循环，游标与轮号由命令流在执行期按本次
 * 绘制重写（见 mesh_record_indirect）。 */
static void
mesh_draw_indirect(struct panvk_cmd_buffer *cmdbuf, const char *command_name,
                   const struct panvk_draw_info *draw)
{
   const bool cover_precomp_prev =
      panvk_cond_render_cover_precomp_begin(cmdbuf);

   mesh_draw_views(cmdbuf, command_name, draw, 0, 0, 0);
   panvk_cond_render_cover_precomp_end(cmdbuf, cover_precomp_prev);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDrawMeshTasksIndirectEXT)(VkCommandBuffer commandBuffer,
                                            VkBuffer _buffer,
                                            VkDeviceSize offset,
                                            uint32_t drawCount, uint32_t stride)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(panvk_buffer, buffer, _buffer);

   if (drawCount == 0)
      return;

   struct panvk_draw_info draw = {
      .indirect.buffer_dev_addr = panvk_buffer_gpu_ptr(buffer, offset),
      .indirect.draw_count = drawCount,
      .indirect.stride = stride,
   };

   if (draw.indirect.buffer_dev_addr == 0) {
      mesh_skip_indirect_buffer(cmdbuf, "vkCmdDrawMeshTasksIndirectEXT",
                                "draw command buffer", 0, drawCount, stride);
      return;
   }

   mesh_draw_indirect(cmdbuf, "vkCmdDrawMeshTasksIndirectEXT", &draw);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDrawMeshTasksIndirectCountEXT)(
   VkCommandBuffer commandBuffer, VkBuffer _buffer, VkDeviceSize offset,
   VkBuffer _count_buffer, VkDeviceSize countBufferOffset, uint32_t maxDrawCount,
   uint32_t stride)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(panvk_buffer, buffer, _buffer);
   VK_FROM_HANDLE(panvk_buffer, count_buffer, _count_buffer);

   if (maxDrawCount == 0)
      return;

   struct panvk_draw_info draw = {
      .indirect.buffer_dev_addr = panvk_buffer_gpu_ptr(buffer, offset),
      .indirect.count_buffer_dev_addr =
         panvk_buffer_gpu_ptr(count_buffer, countBufferOffset),
      .indirect.draw_count = maxDrawCount,
      .indirect.stride = stride,
   };

   if (draw.indirect.buffer_dev_addr == 0) {
      mesh_skip_indirect_buffer(cmdbuf, "vkCmdDrawMeshTasksIndirectCountEXT",
                                "draw command buffer", 0, maxDrawCount, stride);
      return;
   }

   if (draw.indirect.count_buffer_dev_addr == 0) {
      mesh_skip_indirect_buffer(cmdbuf, "vkCmdDrawMeshTasksIndirectCountEXT",
                                "count buffer", 0, maxDrawCount, stride);
      return;
   }

   mesh_draw_indirect(cmdbuf, "vkCmdDrawMeshTasksIndirectCountEXT", &draw);
}
