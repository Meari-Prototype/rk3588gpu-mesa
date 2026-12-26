/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DXIL 位码译成 SPIR-V（模块文档 rk3588gpu-win/docs/d3d12/shaders/dxil-to-nir/）。
 *
 * 步骤、选项、四个重映射回调与落盘开关见该目录的 design.md，日志行的字段见
 * reference.md。回调按根签名把资源落到翻译库的绑定，映射规则在
 * d3d12_dxil_bindings.h（模块文档 rk3588gpu-win/docs/d3d12/shaders/resource-lowering/）。
 *
 * 每段程序只解析一次：资源的根参数覆盖由四个回调在转换时按映射函数核对，按
 * 类别的个数也由这四个回调在映射成功时累计进结果（建成行用它们），不另起一次
 * 解析做反射。
 *
 * 图形入口 d3d12_shader_dxil_translate_gfx 与计算入口共用内部的 translate_impl：
 * 同一套通用选项、根签名设置与四个资源回调，照 vkd3d-proton 的
 * vkd3d_shader_compile_dxil（libs/vkd3d-shader/dxil.c）另装只回起始行的顶点输入
 * 回调，不装阶段输入输出回调：翻译库按 DXIL 元数据的起始行与起始列定位置号与
 * 分量号，与 D3D 的寄存器直连规则一致。图形阶段按根签名映射资源，与计算阶段
 * 相同。按"本驱动未报的能力"拒绝的系统值由 d3d12_shader_dxil_check_gfx_sysvals
 * 按 DDI 签名条目与内部设备的图形能力（struct d3d12_gfx_caps）判定，图形管线状态
 * 在翻译之前调用；视口号与层号按翻译库要声明的 SPIR-V 能力逐方向要求。像素阶段另
 * 设三个输出的翻译选项：降为辅助线程恒开（discard 译成 OpDemoteToHelperInvocation），
 * 双源混合与光栅器采样数由调用方按混合状态与采样描述经参数传入。
 *
 * translate_impl 分两步：先取解析结果，再走之后完全共用的部分。解析结果按
 * 字节码种类取：DXIL 在这里直接解析，DXBC 的令牌流交 d3d12_shader_dxbc.c 合成
 * 临时容器后解析。落盘开关对 DXBC 写出合成出来的容器（.dxbc），对 DXIL 写出
 * 整段程序（.dxil），都在交翻译库之前写；失败行对 DXBC 另写 bytecode=DXBC 与
 * SM 版本。
 *
 * 翻译库的解析、建转换器与转换三步经 d3d12_abort_guard_run 调用：库内断言失败
 * （C 运行库调用 abort()）时控制回到 translate_impl，这次翻译按失败返回并写
 * 原因行，建管线状态返回 E_INVALIDARG，进程不结束。
 *
 * 光线追踪状态对象里的 DXIL 库走 d3d12_shader_dxil_translate_export：一次译出库里
 * 的一段着色器。次序照参考实现的 vkd3d_shader_compile_dxil_export
 * （libs/vkd3d-shader/dxil.c）：解析库、建转换器、按局部根签名逐项
 * 交局部根参数、设通用选项与着色器索引大小的对数、设入口点、装四个资源回调、转换、
 * 取码流。局部根参数的调用序列由 d3d12_dxil_bindings.h 的计划给出；资源的覆盖先用
 * 全局根签名，未覆盖时再按局部根签名映射一次（局部描述符表的资源落在同一套堆）。
 * 与参考实现不同之处：不按全局根签名做堆降级，也不为空的描述符表补占位范围（计划
 * 在 d3d12_dxil_bindings.h 里就把空表写原因拒绝），阶段按导出名从翻译库查而不是由
 * 调用方传入。
 *
 * 文档：D12-DXIL-NIR
 */

/* 视图实例化的选项结构（dxil_spv_option_view_instancing）超出翻译库里那个宏的
 * 条件编译；库本身按同一个宏编译（dxil_spirv_c.cpp定义它），所以必须
 * 在含翻译库的头之前定义。dxil_spirv_c.h 由 d3d12_dxil_bindings.h 间接引入，
 * 定义因此放在本文件的第一条 include 之前（宏只影响本编译单元）。 */
#define DXIL_SPV_ENABLE_EXPERIMENTAL_MULTIVIEW

#include "d3d12_shader_dxil.h"

#include "d3d12_abort_guard.h"
#include "d3d12_device.h"
#include "d3d12_dxil_bindings.h"
#include "d3d12_log.h"
#include "d3d12_shader.h"
#include "d3d12_shader_dxbc.h"

#include "dxil_spirv_c.h"

/* 缓存键的编译器标识取生成头的三个版本号（d3d12_cache_rules.h）：构建时由
 * d3d12/meson.build 从上面这份翻译库头取出。本文件在前端库里，每个 d3d12 构建都编，
 * 而且本来就包含完整的翻译库头，因此在这里核对两者一致；升级翻译库而构建目录没有
 * 重新配置时在这里编译失败，不让缓存键带着旧版本号。 */
#include "d3d12_dxil_spirv_version.h"

_Static_assert(D3D12_DXIL_SPV_API_VERSION_MAJOR == DXIL_SPV_API_VERSION_MAJOR &&
                  D3D12_DXIL_SPV_API_VERSION_MINOR == DXIL_SPV_API_VERSION_MINOR &&
                  D3D12_DXIL_SPV_API_VERSION_PATCH == DXIL_SPV_API_VERSION_PATCH,
               "d3d12_dxil_spirv_version.h does not match dxil_spirv_c.h; reconfigure the build directory");

/* 补丁输入的几何段（InputPatch<T, N>）要用打过本项目补丁的翻译库：补丁在
 * dxil_spirv_c.h 里定义下面的宏。源码树 subprojects 里的拷贝没打补丁时在编译期
 * 报错，不编出一个运行时拒绝补丁输入的驱动。 */
#ifndef DXIL_SPV_GPU_WIN_GS_INPUT_PATCH
#error "dxil-spirv lacks packagefiles patch; run mesa/tools/d3d12-subprojects.ps1"
#endif
/* SM 5 DXBC 经运行时转出的 DXIL 带 UDiv 运算（dx.op.binaryWithTwoOuts，操作码
 * 43）；原库对它按结构体类型生成除法辅助函数，断言中止。同一补丁目录的第二个
 * 补丁改正它并定义下面的宏。 */
#ifndef DXIL_SPV_GPU_WIN_DXIL_UDIV
#error "dxil-spirv lacks packagefiles patch; run mesa/tools/d3d12-subprojects.ps1"
#endif

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct dxil_log_ctx {
   char text[D3D12_SHADER_DXIL_REASON_MAX];
   int have;
};

/* 已计入个数的一项资源：类别（0 SRV、1 UAV、2 CBV、3 采样器）与 DXIL 的资源
 * 序号。同一类别里资源序号唯一。 */
struct remap_counted {
   unsigned class_id;
   unsigned index;
};

/* 四个重映射回调共用的上下文：这次的根签名、阶段、第一条错误与按类别计数的
 * 结果（为空时不计数，单测的直接调用传空）。根签名只在翻译期间读取，回调不
 * 保留它。
 *
 * rs 是这次的全局根签名；local_rs 是光线追踪库的导出关联的局部根签名，别的
 * 入口为空（传空时映射）。
 *
 * counted 记已计入个数的资源。翻译库对同一项资源会不止一次调回调：根签名带
 * 根常量或根描述符时，翻译库先为每个 CBV 调一次回调，探查根常量是否要排成
 * 数组（dxil-spirv dxil_converter.cpp 的 require_arrayed_root_constants），
 * 声明资源时再调一次。个数按类别与资源序号去重，每项资源只计一次。 */
struct dxil_remap {
   const struct d3d12_root_signature *rs;
   const struct d3d12_root_signature *local_rs;
   /* 局部根签名的静态采样器在状态对象的第 3 套里的块起点：局部那一趟映射把它
    * 加在采样器序号上（全局那一趟不用它）。 */
   unsigned local_sampler_base;
   dxil_spv_shader_stage stage;
   struct dxil_log_ctx *log;
   struct d3d12_shader_dxil_output *out;
   struct remap_counted *counted;
   unsigned counted_n;
   unsigned counted_cap;
};

/* 映射一项资源，先全局根签名、再局部根签名。
 *
 * 光线追踪库的导出可以带局部根签名：它的描述符表参数由应用写进着色器记录，
 * 表里的资源不在全局根签名里。这种资源按局部根签名再映射一次，落点与全局表
 * 相同（第 0、1、2 套的堆、use_heap 为真）：翻译库对局部表只读 set、binding 与
 * use_heap，句柄与表内偏移自己从着色器记录取（dxil-spirv 的
 * dxil_converter.cpp 对 local_root_signature 里 Table 项的处理）。局部根签名的
 * 静态采样器同样在这一步落到第 3 套，它的绑定号是局部根签名里的序号，合并进
 * 状态对象自己那一套的工作由状态对象做。局部根签名的根描述符由翻译库从记录里
 * 直接取（那时它不调这个回调），因此这一步只接描述符表与静态采样器。
 *
 * 两次都没有覆盖时写全局那一次的原因（按全局根签名的参数找覆盖是常用的那一条），
 * 并附上局部那一次的原因，避免只看到一条与局部根签名无关的说明。 */
static const char *
map_resource(struct dxil_remap *remap,
             const struct d3d12_dxil_binding_input *in,
             struct d3d12_dxil_binding_output *out)
{
   char global_reason[D3D12_DXIL_BINDING_REASON_MAX];
   char local_reason[D3D12_DXIL_BINDING_REASON_MAX];
   const char *reason;

   reason = d3d12_dxil_bindings_map(remap->rs, in, out);
   if (reason == NULL || remap->local_rs == NULL)
      return reason;
   snprintf(global_reason, sizeof(global_reason), "%s", out->reason_text);
   if (d3d12_dxil_bindings_map_base(remap->local_rs, remap->local_sampler_base,
                                    in, out) == NULL)
      return NULL;
   snprintf(local_reason, sizeof(local_reason), "%s", out->reason_text);
   snprintf(out->reason_text, sizeof(out->reason_text),
            "%s; the local root signature does not cover it either: %s",
            global_reason, local_reason);
   out->reason = out->reason_text;
   return out->reason;
}

/* 返回 1 表示这项资源第一次映射成功，调用方把它计入个数。记录表扩不开时也
 * 返回 1：个数只用于建成行，多计不影响翻译结果。 */
static int
remap_count_first(struct dxil_remap *remap, unsigned class_id,
                  const dxil_spv_d3d_binding *binding)
{
   unsigned index = binding != NULL ? binding->resource_index : 0;
   unsigned i;

   for (i = 0; i < remap->counted_n; i++) {
      if (remap->counted[i].class_id == class_id &&
          remap->counted[i].index == index)
         return 0;
   }
   if (remap->counted_n == remap->counted_cap) {
      unsigned cap = remap->counted_cap != 0 ? remap->counted_cap * 2 : 16;
      struct remap_counted *grown =
         realloc(remap->counted, cap * sizeof(*grown));

      if (grown == NULL)
         return 1;
      remap->counted = grown;
      remap->counted_cap = cap;
   }
   remap->counted[remap->counted_n].class_id = class_id;
   remap->counted[remap->counted_n].index = index;
   remap->counted_n++;
   return 1;
}

static void
hash_hex(const unsigned char hash[D3D12_DXIL_SHADER_HASH_BYTES], char out[33])
{
   static const char hex[] = "0123456789abcdef";
   unsigned i;

   for (i = 0; i < D3D12_DXIL_SHADER_HASH_BYTES; i++) {
      out[i * 2] = hex[hash[i] >> 4];
      out[i * 2 + 1] = hex[hash[i] & 0xfu];
   }
   out[32] = '\0';
}

/* 同一种资源（类别、种类、空间、寄存器）的映射失败只写第一行，其后只计数。
 * 计数记在日志模块的登记表里，键是这四项拼成的串（日志模块登记时复制键的内容）。
 * 返回 1 表示第一次，调用方写行；登记失败时日志模块返回 0，这里同样写行：丢弃
 * 原因会让失败日志里看不到种类与寄存器。 */
static int
remap_first(unsigned class_id, unsigned kind, unsigned space, unsigned reg)
{
   char key[96];

   snprintf(key, sizeof(key),
            "remap failed: class %u kind %u space %u register %u", class_id,
            kind, space, reg);
   return d3d12_log_count("d3d12_shader_dxil_translate", key) <= 1;
}

/* 把翻译库交来的一条绑定转成映射函数的输入。binding 为空时只填阶段、类别与
 * 有无计数器：映射函数把空绑定写进原因。阶段取翻译库在绑定里给出的着色器阶段
 * （dxil_spv_d3d_binding.stage，按入口的执行模型填）；binding 为空时没有阶段
 * 可取，退回这次的阶段（计算路径恒为 COMPUTE，图形路径取程序头的种类），映射
 * 函数把空绑定写进原因。 */
static void
binding_input(struct d3d12_dxil_binding_input *in,
              dxil_spv_shader_stage stage,
              dxil_spv_resource_class resource_class,
              const dxil_spv_d3d_binding *binding, int has_counter)
{
   memset(in, 0, sizeof(*in));
   in->stage = binding != NULL ? binding->stage : stage;
   in->resource_class = resource_class;
   if (binding != NULL) {
      in->kind = binding->kind;
      in->register_space = binding->register_space;
      in->register_index = binding->register_index;
      in->range_size = binding->range_size;
      in->alignment = binding->alignment;
   }
   in->has_counter = has_counter;
}

/* 程序头的种类换成翻译库的阶段。0 像素、1 顶点、2 几何、3 外壳、4 域、
 * 5 计算、13 网格、14 放大；其余返回 UNKNOWN。网格与放大两段的编号在两套定义
 * 里方向相反：DXIL 程序头里网格是 13、放大是 14（d3d12_dxil_program.h），
 * 翻译库的枚举里放大是 13、网格是 14（dxil_spirv_c.h 的
 * DXIL_SPV_STAGE_AMPLIFICATION 与 DXIL_SPV_STAGE_MESH）。两套编号只在这里交叉
 * 映射，其余处一律用名字。 */
static dxil_spv_shader_stage
kind_to_stage(unsigned kind)
{
   switch (kind) {
   case D3D12_DXIL_SHADER_PIXEL:
      return DXIL_SPV_STAGE_PIXEL;
   case D3D12_DXIL_SHADER_VERTEX:
      return DXIL_SPV_STAGE_VERTEX;
   case D3D12_DXIL_SHADER_GEOMETRY:
      return DXIL_SPV_STAGE_GEOMETRY;
   case D3D12_DXIL_SHADER_HULL:
      return DXIL_SPV_STAGE_HULL;
   case D3D12_DXIL_SHADER_DOMAIN:
      return DXIL_SPV_STAGE_DOMAIN;
   case D3D12_DXIL_SHADER_COMPUTE:
      return DXIL_SPV_STAGE_COMPUTE;
   case D3D12_DXIL_SHADER_MESH:
      return DXIL_SPV_STAGE_MESH;
   case D3D12_DXIL_SHADER_AMPLIFICATION:
      return DXIL_SPV_STAGE_AMPLIFICATION;
   default:
      return DXIL_SPV_STAGE_UNKNOWN;
   }
}

/* 一条资源被映射函数拒绝：把原因留作这次翻译的第一条错误，写一行拒绝日志。
 * 同一类别、种类、空间与寄存器只写第一次，之后只计数。返回假，四个回调把它
 * 原样交回翻译库。 */
static dxil_spv_bool
remap_failed(struct dxil_remap *remap, unsigned class_id,
             const dxil_spv_d3d_binding *binding,
             struct d3d12_dxil_binding_output *out)
{
   if (!remap->log->have) {
      snprintf(remap->log->text, sizeof(remap->log->text), "%s", out->reason);
      remap->log->have = 1;
   }
   if (remap_first(class_id,
                   binding != NULL ? (unsigned)binding->kind : 0,
                   binding != NULL ? binding->register_space : 0,
                   binding != NULL ? binding->register_index : 0)) {
      d3d12_log_error("d3d12_shader_dxil_translate: remap failed: %s",
                      out->reason);
   }
   return DXIL_SPV_FALSE;
}

/* 翻译库交来的输出指针为空：写原因并拒绝。正常路径上不会出现，四个回调各判
 * 一次，避免空指针写坏翻译库的栈。 */
static dxil_spv_bool
remap_no_output(struct dxil_remap *remap, unsigned class_id,
                const char *class_name, const dxil_spv_d3d_binding *binding)
{
   struct d3d12_dxil_binding_output out;

   memset(&out, 0, sizeof(out));
   d3d12_dxil_bindings_fail(
      &out,
      "resource: class=%s, kind=%u (%s), space=%u, register=%u; the remapper "
      "output is NULL",
      class_name, binding != NULL ? (unsigned)binding->kind : 0,
      binding != NULL ? d3d12_dxil_bindings_kind_name((unsigned)binding->kind)
                      : "INVALID",
      binding != NULL ? binding->register_space : 0,
      binding != NULL ? binding->register_index : 0);
   return remap_failed(remap, class_id, binding, &out);
}

static dxil_spv_bool
remap_srv(void *userdata, const dxil_spv_d3d_binding *binding,
          dxil_spv_srv_vulkan_binding *vulkan)
{
   struct dxil_remap *remap = userdata;
   struct d3d12_dxil_binding_input in;
   struct d3d12_dxil_binding_output out;

   if (vulkan == NULL)
      return remap_no_output(remap, 0, "SRV", binding);
   binding_input(&in, remap->stage, DXIL_SPV_RESOURCE_CLASS_SRV, binding, 0);
   if (map_resource(remap, binding != NULL ? &in : NULL, &out) != NULL)
      return remap_failed(remap, 0, binding, &out);
   *vulkan = out.srv;
   if (remap->out != NULL && remap_count_first(remap, 0, binding))
      remap->out->srv++;
   return DXIL_SPV_TRUE;
}

static dxil_spv_bool
remap_sampler(void *userdata, const dxil_spv_d3d_binding *binding,
              dxil_spv_vulkan_binding *vulkan)
{
   struct dxil_remap *remap = userdata;
   struct d3d12_dxil_binding_input in;
   struct d3d12_dxil_binding_output out;

   if (vulkan == NULL)
      return remap_no_output(remap, 3, "SAMPLER", binding);
   binding_input(&in, remap->stage, DXIL_SPV_RESOURCE_CLASS_SAMPLER, binding, 0);
   if (map_resource(remap, binding != NULL ? &in : NULL, &out) != NULL)
      return remap_failed(remap, 3, binding, &out);
   /* 命中静态采样器时是第 3 套里它的序号，表内采样器是第 1 套 0 号绑定的堆；
    * 两个落点都由映射函数填好，整份复制进翻译库的输出。 */
   *vulkan = out.sampler;
   if (remap->out != NULL && remap_count_first(remap, 3, binding))
      remap->out->sampler++;
   return DXIL_SPV_TRUE;
}

static dxil_spv_bool
remap_uav(void *userdata, const dxil_spv_uav_d3d_binding *binding,
          dxil_spv_uav_vulkan_binding *vulkan)
{
   struct dxil_remap *remap = userdata;
   const dxil_spv_d3d_binding *d3d =
      binding != NULL ? &binding->d3d_binding : NULL;
   struct d3d12_dxil_binding_input in;
   struct d3d12_dxil_binding_output out;
   int has_counter = binding != NULL && binding->has_counter == DXIL_SPV_TRUE;

   if (vulkan == NULL)
      return remap_no_output(remap, 1, "UAV", d3d);
   binding_input(&in, remap->stage, DXIL_SPV_RESOURCE_CLASS_UAV, d3d, has_counter);
   if (map_resource(remap, d3d != NULL ? &in : NULL, &out) != NULL)
      return remap_failed(remap, 1, d3d, &out);
   *vulkan = out.uav;
   if (remap->out != NULL && remap_count_first(remap, 1, d3d)) {
      remap->out->uav++;
      if (has_counter)
         remap->out->uav_counter++;
   }
   return DXIL_SPV_TRUE;
}

static dxil_spv_bool
remap_cbv(void *userdata, const dxil_spv_d3d_binding *binding,
          dxil_spv_cbv_vulkan_binding *vulkan)
{
   struct dxil_remap *remap = userdata;
   struct d3d12_dxil_binding_input in;
   struct d3d12_dxil_binding_output out;

   if (vulkan == NULL)
      return remap_no_output(remap, 2, "CBV", binding);
   binding_input(&in, remap->stage, DXIL_SPV_RESOURCE_CLASS_CBV, binding, 0);
   if (map_resource(remap, binding != NULL ? &in : NULL, &out) != NULL)
      return remap_failed(remap, 2, binding, &out);
   *vulkan = out.cbv;
   if (remap->out != NULL && remap_count_first(remap, 2, binding))
      remap->out->cbv++;
   return DXIL_SPV_TRUE;
}

static void
on_translator_log(void *userdata, dxil_spv_log_level level, const char *message)
{
   struct dxil_log_ctx *ctx = userdata;
   size_t n;

   if (ctx == NULL || ctx->have || level != DXIL_SPV_LOG_LEVEL_ERROR ||
       message == NULL)
      return;
   n = strlen(message);
   while (n > 0 && (message[n - 1] == '\n' || message[n - 1] == '\r'))
      n--;
   if (n == 0)
      return;
   if (n >= sizeof(ctx->text))
      n = sizeof(ctx->text) - 1;
   memcpy(ctx->text, message, n);
   ctx->text[n] = '\0';
   ctx->have = 1;
}

/* 失败行的去重：同一阶段、同一原因串只写第一行，原因不同的各写一行。计数记在
 * 日志模块的登记表里，键是阶段名加原因串（日志模块登记时复制键的内容）。返回 1
 * 表示这一阶段与原因的第一次，调用方写行；登记失败时同样写行（与 remap_first
 * 相同的理由）。 */
static int
fail_first(const char *stage, const char *reason)
{
   char key[32 + D3D12_SHADER_DXIL_REASON_MAX];

   snprintf(key, sizeof(key), "%s failed: %s", stage, reason);
   return d3d12_log_count("d3d12_shader_dxil_translate", key) <= 1;
}

/* 失败行。同一阶段、同一原因只写第一次（fail_first），其后只计数。
 *
 * DXBC 的行在计算阶段的格式上多写三项：字节码种类、着色器模型（令牌流版本
 * 令牌的高 16 位种类、位 7:4 主版本与位 3:0 次版本）与失败原因所在的日志
 * 缓冲。缓冲里通常是翻译库的第一条 ERROR 级日志；翻译库没有报错而由本文件
 * 补写原因（容器合成失败、SPIR-V 为空、内存不足一类）时是那段原因，两项因此
 * 可能相同，缓冲为空时写 "(none)"。两种入口的失败原因都写在这里，多出这几项
 * 才能从日志分出是哪个入口、翻译库自己报的第一条错误是什么。这三项都取自
 * 程序与日志上下文里已有的字段，翻译入口不新增参数。 */
static const char *
fail_stage(struct d3d12_shader_dxil_output *out,
           const struct d3d12_dxil_program *program, const char *stage,
           dxil_spv_result rc, const char *why,
           const struct dxil_log_ctx *log)
{
   char hash[33];
   unsigned long n;
   int first_reason;

   if (program != NULL)
      hash_hex(program->hash, hash);
   else
      snprintf(hash, sizeof(hash), "(none)");
   snprintf(out->reason, sizeof(out->reason), "%s",
            why != NULL && why[0] != '\0' ? why : "(none)");
   /* 阶段计数仍然累计（汇总行用它）；计数刚清零时（第一次，或单测清过日志
    * 计数）与原因第一次出现时都写行。 */
   n = d3d12_log_count("d3d12_shader_dxil_translate", stage);
   first_reason = fail_first(stage, out->reason);
   if (n == 0 || n == 1 || first_reason) {
      if (program != NULL && program->bytecode == D3D12_DXBC_BYTECODE_DXBC) {
         d3d12_log_error("d3d12_shader_dxil_translate: %s failed: "
                         "dxil_spv_result=%d, hash=%s, bytecode=DXBC, "
                         "sm=%u_%u, reason=%s, translator=%s",
                         stage, (int)rc, hash, program->model_major,
                         program->model_minor, out->reason,
                         log != NULL && log->have ? log->text : "(none)");
      } else {
         d3d12_log_error("d3d12_shader_dxil_translate: %s failed: "
                         "dxil_spv_result=%d, hash=%s, reason=%s",
                         stage, (int)rc, hash, out->reason);
      }
   }
   return out->reason;
}

/* 位码指针指向调用方缓冲内部。程序起点在它之前 8 加 bitcode_offset 字节。
 * 这 8 字节是位码头在程序中的位置。落盘写整段程序，不单写位码。
 * 开发板实测的内部着色器因此是 848 字节。 */
static const unsigned char *
program_bytes(const struct d3d12_dxil_program *program, unsigned *size)
{
   unsigned back;

   if (program->bitcode == NULL || program->bitcode_size == 0)
      return NULL;
   if (program->bitcode_offset > 0xffffffffu - D3D12_DXIL_BITCODE_HEADER_OFFSET)
      return NULL;
   back = D3D12_DXIL_BITCODE_HEADER_OFFSET + program->bitcode_offset;
   if (program->bitcode_size > 0xffffffffu - back)
      return NULL;
   *size = back + program->bitcode_size;
   return program->bitcode - back;
}

static int
dump_enabled(void)
{
   char value[8];
   DWORD n;

   n = GetEnvironmentVariableA("RK_D3D12_DUMP_SHADERS", value, sizeof(value));
   return n == 1 && value[0] == '1';
}

static int
write_all(HANDLE file, const void *data, size_t size, DWORD *err)
{
   const unsigned char *p = data;
   size_t left = size;

   while (left > 0) {
      DWORD chunk = left > (1u << 20) ? (1u << 20) : (DWORD)left;
      DWORD wrote = 0;

      if (!WriteFile(file, p, chunk, &wrote, NULL) || wrote != chunk) {
         *err = GetLastError();
         if (*err == 0)
            *err = ERROR_WRITE_FAULT;
         return 0;
      }
      p += wrote;
      left -= wrote;
   }
   *err = 0;
   return 1;
}

/* 落盘文件的路径。RK_D3D12_DUMP_DIR 非空时文件写进该目录（相对路径按进程的
 * 当前目录解释，探针在自己的工作目录下运行时文件随探针的输出一起取回）；未设
 * 或为空串时写进日志目录（d3d12_log_side_path）。文件名两处相同：
 * d3d12umd-<进程号>-<后缀>。返回 0 表示路径放不下。 */
static size_t
dump_path(char *path, size_t cap, const char *suffix)
{
   char dir[MAX_PATH];
   DWORD n;
   int len;

   n = GetEnvironmentVariableA("RK_D3D12_DUMP_DIR", dir, sizeof(dir));
   if (n == 0)
      return d3d12_log_side_path(path, cap, suffix);
   if (n >= sizeof(dir)) {
      path[0] = '\0';
      return 0;
   }
   len = snprintf(path, cap, "%s\\d3d12umd-%lu-%s", dir,
                  (unsigned long)GetCurrentProcessId(), suffix);
   if (len < 0 || (size_t)len >= cap) {
      path[0] = '\0';
      return 0;
   }
   return (size_t)len;
}

static void
dump_blob(const char *suffix, const void *data, size_t size, const char *what)
{
   char path[MAX_PATH];
   HANDLE file;
   DWORD err = 0;

   if (dump_path(path, sizeof(path), suffix) == 0) {
      d3d12_log_error("d3d12_shader_dxil_translate: %s not written: path for "
                      "suffix %s does not fit in %u bytes",
                      what, suffix, (unsigned)sizeof(path));
      return;
   }
   if (data == NULL || size == 0 || size > 0xffffffffu) {
      d3d12_log_error("d3d12_shader_dxil_translate: %s not written to %s: %s",
                      what, path,
                      (data == NULL || size == 0) ? "no bytes"
                                                 : "size does not fit in 32 bits");
      return;
   }
   file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                      FILE_ATTRIBUTE_NORMAL, NULL);
   if (file == INVALID_HANDLE_VALUE) {
      d3d12_log_error("d3d12_shader_dxil_translate: %s not written: "
                      "CreateFileA %s failed, GetLastError=%lu",
                      what, path, (unsigned long)GetLastError());
      return;
   }
   if (!write_all(file, data, size, &err)) {
      CloseHandle(file);
      d3d12_log_error("d3d12_shader_dxil_translate: %s not written to %s: "
                      "WriteFile failed, GetLastError=%lu",
                      what, path, (unsigned long)err);
      return;
   }
   CloseHandle(file);
   d3d12_log("d3d12_shader_dxil_translate: %s written to %s: %u bytes", what,
             path, (unsigned)size);
}

/* 落盘分两次，输入在交翻译库之前写，SPIR-V 在翻译结束后写：翻译库在翻译中
 * 中止进程时（拦截之外的情形）输入文件与它的"written to"日志行已经在盘上。
 *
 * 输入：DXIL 写整段程序（.dxil），DXBC 写这次翻译合成的容器（.dxbc）。容器
 * 不存进着色器对象，因此它的字节只在这里有；容器合成失败时为 NULL，落盘写出
 * 一行原因。 */
static void
dump_input(const struct d3d12_dxil_program *program, const void *container,
           unsigned container_size)
{
   char hash[33];
   char suffix[40];
   const unsigned char *bytes;
   unsigned nbytes = 0;

   hash_hex(program->hash, hash);
   if (program->bytecode == D3D12_DXBC_BYTECODE_DXBC) {
      snprintf(suffix, sizeof(suffix), "%s.dxbc", hash);
      dump_blob(suffix, container, container_size, "DXBC container");
   } else {
      bytes = program_bytes(program, &nbytes);
      snprintf(suffix, sizeof(suffix), "%s.dxil", hash);
      dump_blob(suffix, bytes, bytes != NULL ? nbytes : 0, "DXIL program");
   }
}

/* SPIR-V 两种字节码都写；翻译失败时没有字节，写一行原因。 */
static void
dump_spirv(const struct d3d12_dxil_program *program,
           const struct d3d12_shader_dxil_output *out)
{
   char hash[33];
   char suffix[40];

   hash_hex(program->hash, hash);
   snprintf(suffix, sizeof(suffix), "%s.spv", hash);
   dump_blob(suffix, out->spirv, out->spirv_size, "SPIR-V");
}

/* 翻译库的入口经 d3d12_abort_guard_run 调用（解析、建转换器与转换三步）：库
 * 内的断言失败时控制回到这里，翻译按失败返回，进程不结束。 */
enum lib_step {
   LIB_PARSE_DXIL,
   LIB_PARSE_DXBC,
   LIB_CREATE,
   LIB_RUN,
};

struct lib_call {
   enum lib_step step;
   const void *data;
   size_t size;
   dxil_spv_parsed_blob *blob;
   dxil_spv_converter *converter;
   dxil_spv_result rc;
};

static void
lib_call_run(void *arg)
{
   struct lib_call *c = arg;

   switch (c->step) {
   case LIB_PARSE_DXIL:
      c->rc = dxil_spv_parse_dxil(c->data, c->size, c->blob);
      break;
   case LIB_PARSE_DXBC:
      c->rc = dxil_spv_parse_dxil_blob(c->data, c->size, c->blob);
      break;
   case LIB_CREATE:
      c->rc = dxil_spv_create_converter(*c->blob, c->converter);
      break;
   case LIB_RUN:
      c->rc = dxil_spv_converter_run(*c->converter);
      break;
   }
}

/* 返回 1 表示翻译库在这一步里调用了 abort()（库内断言失败）。 */
static int
lib_call_guarded(struct lib_call *c)
{
   c->rc = DXIL_SPV_ERROR_GENERIC;
   return d3d12_abort_guard_run(lib_call_run, c);
}

static void *
dup_mem(const void *src, size_t n)
{
   void *p;

   p = malloc(n);
   if (p == NULL)
      return NULL;
   memcpy(p, src, n);
   return p;
}

static char *
dup_str(const char *s)
{
   size_t n;
   char *p;

   n = strlen(s);
   if (n > 256)
      return NULL;
   p = malloc(n + 1);
   if (p == NULL)
      return NULL;
   memcpy(p, s, n + 1);
   return p;
}

static int
note_option(struct dxil_log_ctx *ctx, const char *name, unsigned type,
            const char *what)
{
   snprintf(ctx->text, sizeof(ctx->text), "option %s (%u) %s", name, type,
            what);
   ctx->have = 1;
   return 0;
}

/* 单测的记录（d3d12_shader_dxil_option_added_for_test）：加成功的选项编号，以及
 * （少数几项）这一项拿到的载荷按位记下来。缺省关闭，只有单测在单线程的用例里打开，
 * 翻译线程之间不共享写入。
 *
 * 载荷只在 add_xxx_option 里由实际写进选项结构的字段算出（不是由调用方的入参），
 * 这样"取值写错"与"没有加"两种错都能在单测里看出来；没有载荷的选项记 0，与
 * "记录里有这一项但载荷为 0"用同一个取值，调用方按 d3d12_shader_dxil_option_added_for_test
 * 先确认这一项加过。 */
#define D3D12_SHADER_DXIL_OPTION_RECORD_MAX 24
static bool record_options;
static unsigned recorded_options[D3D12_SHADER_DXIL_OPTION_RECORD_MAX];
static unsigned recorded_option_bits[D3D12_SHADER_DXIL_OPTION_RECORD_MAX];
static unsigned recorded_options_n;

static int
add_option(dxil_spv_converter converter, const dxil_spv_option_base *option,
           const char *name, struct dxil_log_ctx *ctx)
{
   if (dxil_spv_converter_supports_option(option->type) != DXIL_SPV_TRUE)
      return note_option(ctx, name, (unsigned)option->type, "is not supported");
   if (dxil_spv_converter_add_option(converter, option) != DXIL_SPV_SUCCESS) {
      if (!ctx->have)
         note_option(ctx, name, (unsigned)option->type, "was rejected");
      return 0;
   }
   if (record_options && recorded_options_n < D3D12_SHADER_DXIL_OPTION_RECORD_MAX) {
      recorded_option_bits[recorded_options_n] = 0;
      recorded_options[recorded_options_n++] = (unsigned)option->type;
   }
   return 1;
}

/* 给刚刚加成功的编号为 type 的选项配上载荷的按位记录。按编号从后往前找最近的
 * 一条，因此要在 add_option 返回 1 之后立刻调。记录没有打开时什么都不做。 */
static void
record_option_bits(unsigned type, unsigned bits)
{
   unsigned i;

   if (!record_options)
      return;
   for (i = recorded_options_n; i > 0; i--) {
      if (recorded_options[i - 1] == type) {
         recorded_option_bits[i - 1] = bits;
         return;
      }
   }
}

void
d3d12_shader_dxil_record_options_for_test(bool enable)
{
   record_options = enable;
   recorded_options_n = 0;
}

bool
d3d12_shader_dxil_option_added_for_test(unsigned type)
{
   unsigned i;

   for (i = 0; i < recorded_options_n; i++) {
      if (recorded_options[i] == type)
         return true;
   }
   return false;
}

unsigned
d3d12_shader_dxil_option_bits_for_test(unsigned type)
{
   unsigned i;

   for (i = recorded_options_n; i > 0; i--) {
      if (recorded_options[i - 1] == type)
         return recorded_option_bits[i - 1];
   }
   return 0;
}

/* ---------------- 图形阶段：系统值与顶点输入位置号 ---------------- */

/* 视口号与层号另加的一项能力：翻译库只在"输出且执行模型不是几何段"时声明
 * ShaderViewportIndexLayerEXT，几何段的输出不加。 */
enum gfx_sysval_output_cap {
   GFX_SYSVAL_OUTPUT_NONE,     /* 输入，或几何段的输出 */
   GFX_SYSVAL_OUTPUT_VIEWPORT, /* 另加 ShaderViewportIndexLayerEXT，要 shaderOutputViewportIndex */
   GFX_SYSVAL_OUTPUT_LAYER,    /* 另加 ShaderViewportIndexLayerEXT，要 shaderOutputLayer */
};

/* 按翻译库要声明的 SPIR-V 能力判定的系统值，按 DDI 签名条目的 SystemValue
 * （D3D10_SB_NAME，WDK d3d12TokenizedProgramFormat.hpp）判定，两种字节码同一张表。
 * 翻译库（dxil_converter.cpp）对 RenderTargetArrayIndex 与 ViewportArrayIndex 各声明
 * 一项基础能力：4 的输入与输出都加 Geometry，5 的输入与输出都加 MultiViewport；输出
 * 且执行模型不是几何段时再声明 ShaderViewportIndexLayerEXT，输入按平直插值，不加别的
 * 能力。因此 4 的每个方向都要 geometry_shader，5 的每个方向都要 multi_viewport，
 * 非几何段的输出另要 shader_output_layer 或 shader_output_viewport_index。
 * key 是这一类拒绝的日志计数键。 */
struct gfx_sysval_rule {
   unsigned system_value;
   const char *name;
   const char *key;
   bool geometry_shader;
   bool multi_viewport;
   enum gfx_sysval_output_cap output_cap;
};

static const struct gfx_sysval_rule gfx_sysval_rules[] = {
   { 4, "SV_RenderTargetArrayIndex", "sysval render target array index", true,
     false, GFX_SYSVAL_OUTPUT_LAYER },
   { 5, "SV_ViewportArrayIndex", "sysval viewport array index", false, true,
     GFX_SYSVAL_OUTPUT_VIEWPORT },
};

/* 拒绝的系统值：24 与 25 无条件拒绝（本驱动不报对应的能力，与内部设备的图形
 * 能力无关，原因串不随能力取值改变）。23 号重心坐标只在内部设备没启用
 * fragment_shader_barycentric 时拒绝（needs_barycentrics 为真）：启用之后翻译库
 * 译成 BaryCoordKHR、BaryCoordNoPerspKHR 与 PerVertexKHR，原因串同样不随能力
 * 取值改变。图形能力结构为空时按未启用处理。其余取值放行：翻译库不支持的写法由
 * 转换失败报告，不进签名的系统值（SV_ViewID、SV_InnerCoverage 一类）与像素输入的
 * 裁剪、剔除距离由 PanVK 编译入口按 SPIR-V 能力核对（设备不报 shaderClipDistance、
 * shaderCullDistance 时 ClipDistance、CullDistance 两项能力不在设备的能力集里）。 */
struct gfx_sysval_reject {
   unsigned system_value;
   const char *name;
   const char *why;
   const char *key;
   /* 为真时只在图形能力结构的 fragment_shader_barycentric 为假时拒绝。 */
   bool needs_barycentrics;
};

static const struct gfx_sysval_reject gfx_sysval_rejects[] = {
   { 23, "SV_Barycentrics", "barycentrics are not reported by this driver",
     "sysval barycentrics", true },
   { 24, "SV_ShadingRate",
     "variable rate shading is not reported by this driver",
     "sysval shading rate", false },
   { 25, "SV_CullPrimitive", "mesh shaders are not reported by this driver",
     "sysval cull primitive", false },
};

/* 往能力清单里接一项，第一项不加分隔、其后用 " and "。清单满了就舍弃后面的项：
 * 清单只进日志，短一些不影响判定。 */
static void
gfx_cap_list_add(char *list, size_t size, const char *name)
{
   size_t used = strlen(list);

   if (used >= size - 1)
      return;
   snprintf(list + used, size - used, "%s%s", used > 0 ? " and " : "", name);
}

/* 图形阶段的日志名，与 DXIL 的种类编号一致（0 像素、1 顶点、2 几何、
 * 3 外壳、4 域、13 网格、14 放大）。 */
static const char *
gfx_stage_name(unsigned kind)
{
   switch (kind) {
   case D3D12_DXIL_SHADER_PIXEL:
      return "pixel";
   case D3D12_DXIL_SHADER_VERTEX:
      return "vertex";
   case D3D12_DXIL_SHADER_GEOMETRY:
      return "geometry";
   case D3D12_DXIL_SHADER_HULL:
      return "hull";
   case D3D12_DXIL_SHADER_DOMAIN:
      return "domain";
   case D3D12_DXIL_SHADER_MESH:
      return "mesh";
   case D3D12_DXIL_SHADER_AMPLIFICATION:
      return "amplification";
   default:
      return "unknown";
   }
}

const char *
d3d12_shader_dxil_check_gfx_sysvals(const struct d3d12_shader_info *info,
                                    const struct d3d12_gfx_caps *caps,
                                    char *reason, size_t reason_size,
                                    const char **key)
{
   /* 三组签名：输入、输出与补丁常量（外壳与域的第三组）。补丁常量一组的
    * 方向随阶段：外壳（3）是补丁常量的输出，域（4）是补丁常量的输入；
    * 其余阶段没有第三组。方向决定视口号与层号是否另要
    * ShaderViewportIndexLayerEXT（输出且阶段不是几何段）。 */
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *sides[3];
   unsigned counts[3];
   bool output_sides[3];
   unsigned side;
   unsigned i;
   unsigned j;

   *key = NULL;
   sides[0] = info->input_signature;
   counts[0] = info->input_signature != NULL ? info->input_count : 0;
   output_sides[0] = false;
   sides[1] = info->output_signature;
   counts[1] = info->output_signature != NULL ? info->output_count : 0;
   output_sides[1] = true;
   sides[2] = info->patch_signature;
   counts[2] = info->patch_signature != NULL ? info->patch_count : 0;
   output_sides[2] = info->kind == D3D12_DXIL_SHADER_HULL;
   for (side = 0; side < 3; side++) {
      const char *side_name =
         side == 0 ? "input" : (side == 1 ? "output" : "patch constant");

      for (i = 0; i < counts[side]; i++) {
         const D3D12DDIARG_SIGNATURE_ENTRY_0012 *entry = &sides[side][i];
         const bool output = output_sides[side];
         const bool geometry_output =
            output && info->kind == D3D12_DXIL_SHADER_GEOMETRY;
         const unsigned system_value = (unsigned)entry->SystemValue;
         char declared[96] = "";
         char needed[96] = "";
         char falses[96] = "";
         bool ok = true;

         /* 无条件拒绝的三项：与图形能力无关，原因串不变。 */
         for (j = 0; j < sizeof(gfx_sysval_rejects) /
                            sizeof(gfx_sysval_rejects[0]);
              j++) {
            const struct gfx_sysval_reject *r = &gfx_sysval_rejects[j];

            if (system_value != r->system_value)
               continue;
            if (r->needs_barycentrics && caps != NULL &&
                caps->fragment_shader_barycentric)
               continue;
            snprintf(reason, reason_size,
                     "graphics shader: %s shader %s signature entry %u "
                     "(register %u, mask 0x%x) has SystemValue=%u (%s); %s",
                     gfx_stage_name(info->kind), side_name, i,
                     (unsigned)entry->Register, (unsigned)entry->Mask,
                     r->system_value, r->name, r->why);
            *key = r->key;
            return reason;
         }

         /* 视口号与层号：按翻译库要声明的能力判，任一字段为假时拒绝。 */
         for (j = 0; j < sizeof(gfx_sysval_rules) /
                            sizeof(gfx_sysval_rules[0]);
              j++) {
            const struct gfx_sysval_rule *rule = &gfx_sysval_rules[j];

            if (system_value != rule->system_value)
               continue;
            if (caps == NULL) {
               snprintf(reason, reason_size,
                        "graphics shader: %s shader %s signature entry %u "
                        "(register %u, mask 0x%x) has SystemValue=%u (%s); "
                        "graphics capabilities unavailable, the entry is "
                        "rejected",
                        gfx_stage_name(info->kind), side_name, i,
                        (unsigned)entry->Register, (unsigned)entry->Mask,
                        rule->system_value, rule->name);
               *key = rule->key;
               return reason;
            }
            if (rule->geometry_shader) {
               gfx_cap_list_add(declared, sizeof(declared), "Geometry");
               gfx_cap_list_add(needed, sizeof(needed), "geometryShader");
               if (!caps->geometry_shader) {
                  gfx_cap_list_add(falses, sizeof(falses), "geometryShader");
                  ok = false;
               }
            }
            if (rule->multi_viewport) {
               gfx_cap_list_add(declared, sizeof(declared), "MultiViewport");
               gfx_cap_list_add(needed, sizeof(needed), "multiViewport");
               if (!caps->multi_viewport) {
                  gfx_cap_list_add(falses, sizeof(falses), "multiViewport");
                  ok = false;
               }
            }
            if (output && !geometry_output &&
                rule->output_cap != GFX_SYSVAL_OUTPUT_NONE) {
               gfx_cap_list_add(declared, sizeof(declared),
                                "ShaderViewportIndexLayerEXT");
               if (rule->output_cap == GFX_SYSVAL_OUTPUT_VIEWPORT) {
                  gfx_cap_list_add(needed, sizeof(needed),
                                   "shaderOutputViewportIndex");
                  if (!caps->shader_output_viewport_index) {
                     gfx_cap_list_add(falses, sizeof(falses),
                                      "shaderOutputViewportIndex");
                     ok = false;
                  }
               } else {
                  gfx_cap_list_add(needed, sizeof(needed),
                                   "shaderOutputLayer");
                  if (!caps->shader_output_layer) {
                     gfx_cap_list_add(falses, sizeof(falses),
                                      "shaderOutputLayer");
                     ok = false;
                  }
               }
            }
            if (ok)
               break;
            snprintf(reason, reason_size,
                     "graphics shader: %s shader %s signature entry %u "
                     "(register %u, mask 0x%x) has SystemValue=%u (%s); the "
                     "translated SPIR-V declares %s; the fields it needs are %s, "
                     "and these are 0: %s; the internal device has "
                     "geometryShader=%u multiViewport=%u "
                     "shaderOutputViewportIndex=%u shaderOutputLayer=%u",
                     gfx_stage_name(info->kind), side_name,
                     i, (unsigned)entry->Register, (unsigned)entry->Mask,
                     rule->system_value, rule->name, declared, needed, falses,
                     caps->geometry_shader ? 1u : 0u,
                     caps->multi_viewport ? 1u : 0u,
                     caps->shader_output_viewport_index ? 1u : 0u,
                     caps->shader_output_layer ? 1u : 0u);
            *key = rule->key;
            return reason;
         }
      }
   }
   return NULL;
}

/* 顶点输入的位置号：照 vkd3d-proton 的 dxil_input_remap（libs/vkd3d-shader/
 * dxil.c）回起始行，即输入寄存器号。与不装回调时翻译库的缺省相同
 * （dxil_spirv_c.cpp 的 remap_vertex_input）；输入布局一侧按同一寄存器号给
 * Vulkan 顶点属性的位置号。 */
static dxil_spv_bool
remap_vertex_input(void *userdata, const dxil_spv_d3d_vertex_input *d3d,
                   dxil_spv_vulkan_vertex_input *vulkan)
{
   (void)userdata;
   if (d3d == NULL || vulkan == NULL)
      return DXIL_SPV_FALSE;
   vulkan->location = d3d->start_row;
   return DXIL_SPV_TRUE;
}

/* 图形阶段的拒绝（阶段不是像素、顶点与几何）：填 out->reason、把
 * unsupported 置真并
 * 写第一行日志。key 是计数用的固定字符串，同一类拒绝只写第一次，之后只计数。 */
static const char *
gfx_reject(struct d3d12_shader_dxil_output *out,
           const struct d3d12_dxil_program *program, const char *key,
           const char *reason_text)
{
   char hash[33];
   unsigned long n;
   unsigned kind = program != NULL ? program->kind : 0;

   snprintf(out->reason, sizeof(out->reason), "%s", reason_text);
   out->unsupported = true;
   if (program != NULL)
      hash_hex(program->hash, hash);
   else
      snprintf(hash, sizeof(hash), "(none)");
   n = d3d12_log_count("d3d12_shader_dxil_translate", key);
   if (n == 0 || n == 1) {
      d3d12_log_error("d3d12_shader_dxil_translate: graphics shader rejected: "
                      "kind=%u, hash=%s, reason=%s", kind, hash,
                      out->reason);
   }
   return out->reason;
}

/* 通用选项：八个恒设（存储缓冲、标量布局、辅助数组、子组与无格式读）。计算导数
 * 一项同样每次都设（NV 扩展为假，KHR 扩展按能力），其余五项按设备上判定的着色器
 * 能力打开（caps，见 d3d12_shader_caps.h）：
 * - 原生 16 位：shaderFloat16、shaderInt16 与 storageBuffer16BitAccess 都启用时
 *   设。翻译库据此把 min16float/min16int 保持 16 位而不是放宽到 32 位。Vulkan 里
 *   没启用的特性不得按用法使用，三项缺一都只能放宽。
 * - 8 位点积：shaderIntegerDotProduct 启用时设。翻译库据此把 dot4add_* 译成
 *   OpSDot/OpUDot 一族；没有它就把 8 位点积展开成逐字节相乘。
 * - 反规格化保留：shaderDenormPreserveFloat32 为真时设。结构里的两项是 16 位与
 *   64 位的保留能力（翻译库 dxil_converter.cpp 的 emit_execution_modes_*：D3D12
 *   要求 FP16 与 FP64 保留反规格化，FP32 的可控性又要两项都为真才打开），Mali
 *   第 9 代以后两者都能保留，因此两项一起设。
 * - 计算导数：恒设。supports_nv 恒假，supports_khr 取
 *   compute_derivative_group_linear。翻译库的缺省是 NV 扩展为真
 *   [参考: <M>/subprojects/dxil-spirv/opcodes/converter_impl.hpp:780-781]，不覆盖时
 *   求导的计算着色器会声明内部设备没有的 SPV_NV_compute_shader_derivatives；
 *   vkd3d-proton 因此也显式设置这个选项
 *   [参考: ext-src/vkd3d-proton/libs/vkd3d-shader/dxil.c:1423-1429]。
 * - 四元组计算导数：compute_derivative_group_quads 为真时设。x 与 y 都对齐 2 的
 *   工作组随后发出 ComputeDerivativeGroupQuadsKHR 与 DerivativeGroupQuadsKHR；
 *   不设时翻译库把这类工作组改成 x 乘 2、y 除 2 的形状再按线性组发出
 *   [参考: <M>/subprojects/dxil-spirv/dxil_converter.cpp:7423-7456]。
 * - 四元组控制与最大重汇合：shader_quad_control 与 shader_maximal_reconvergence
 *   都为真时设，两项能力位为真、force_maximal_reconvergence 为假，与 vkd3d-proton
 *   相同 [参考: ext-src/vkd3d-proton/libs/vkd3d-shader/dxil.c:1166-1177]。翻译库据此
 *   把 QuadAny/QuadAll 发成 SPV_KHR_quad_control 的原生四元组表决（为假时退回用
 *   四元组广播拼出的辅助函数），并给需要的阶段加上 MaximallyReconvergesKHR
 *   [参考: <M>/subprojects/dxil-spirv/opcodes/dxil/dxil_waveops.cpp:1199-1235]。
 * - 光线遍历的图元剔除：恒设。SPIR-V 的 RayTraversalPrimitiveCullingKHR 能力由
 *   rayQuery 启用 [参考: ext-src\vulkan-docs\xml\vk.xml:35386-35389]，
 *   内部逻辑设备的启用特性表按物理设备的报告取交集，PanVK 在架构 10 及以上缺省
 *   报告 rayQuery（开关 RK_VK_RT=0 整组关闭）。翻译库只在光追管线着色器的执行
 *   模式里按它加能力 [参考: <M>/subprojects/dxil-spirv/dxil_converter.cpp:7340-7341]，
 *   内联光线查询的能力由翻译库在着色器用到时自行声明
 *   [参考: <M>/subprojects/dxil-spirv/dxil_converter.cpp:7295-7303]，因此 rayQuery
 *   关闭或缺失的设备上不会编出带这份能力的可用管线。参考实现按设备报告打开
 *   （vkd3d-proton 的 vkd3d_init_shader_extensions 按
 *   rayTraversalPrimitiveCulling 加目标扩展，dxil.c 见到它就设
 *   [参考: ext-src/vkd3d-proton/libs/vkd3d/device.c:10116-10119]、
 *   [参考: ext-src/vkd3d-proton/libs/vkd3d-shader/dxil.c:1117-1127]；本设备不报告
 *   光追管线特性，取 rayQuery 一支）。后端表提供光追特性查询后，本选项改为按
 *   设备报告设置。
 * 能力不够时不加这个选项，也不写原因：这是正常的路径。不加
 * STRICT_HELPER_LANE_WAVE_OPS：翻译库缺省为真
 * [参考: <M>/subprojects/dxil-spirv/opcodes/converter_impl.hpp:776]，不带
 * [WaveOpsIncludeHelperLanes] 的着色器按 D3D12 的缺省排除辅助线程，vkd3d-proton
 * 同样不设。不设 SUBGROUP_PARTITIONED_NV（PanVK 没有该扩展，WaveMatch 与多前缀由
 * 翻译库用普通子组操作展开）。
 * 图形阶段与计算阶段共用这一份设置。 */
static int
add_common_options(dxil_spv_converter converter,
                   const struct d3d12_shader_caps *caps,
                   struct dxil_log_ctx *ctx)
{
   dxil_spv_option_physical_storage_buffer opt_psb;
   dxil_spv_option_ssbo_alignment opt_align;
   dxil_spv_option_scalar_block_layout opt_scalar;
   dxil_spv_option_bindless_typed_buffer_offsets opt_offsets;
   dxil_spv_option_bindless_offset_buffer_layout opt_layout;
   dxil_spv_option_physical_address_descriptor_indexing opt_physidx;
   dxil_spv_option_subgroup_properties opt_subgroup;
   dxil_spv_option_typed_uav_read_without_format opt_uav_read;
   dxil_spv_option_compute_shader_derivatives opt_deriv;
   dxil_spv_option_compute_shader_derivatives_quad opt_deriv_quad;
   dxil_spv_option_quad_control_reconvergence opt_quad;
   dxil_spv_option_barycentric_khr opt_bary;
   dxil_spv_option_min_precision_native_16bit opt_native16;
   dxil_spv_option_shader_i8_dot opt_i8_dot;
   dxil_spv_option_denorm_preserve_support opt_denorm;
   dxil_spv_option_shader_ray_tracing_primitive_culling opt_culling;
   int ok;

   /* 存储缓冲按 4 字节对齐，与 PanVK 物理设备报告的最小对齐相同。
    * 标量块布局标为支持。逐分量鲁棒性保持关闭：这里只声明块可以按标量排布。 */
   memset(&opt_psb, 0, sizeof(opt_psb));
   opt_psb.base.type = DXIL_SPV_OPTION_PHYSICAL_STORAGE_BUFFER;
   opt_psb.enable = DXIL_SPV_TRUE;
   memset(&opt_align, 0, sizeof(opt_align));
   opt_align.base.type = DXIL_SPV_OPTION_SSBO_ALIGNMENT;
   opt_align.alignment = 4;
   memset(&opt_scalar, 0, sizeof(opt_scalar));
   opt_scalar.base.type = DXIL_SPV_OPTION_SCALAR_BLOCK_LAYOUT;
   opt_scalar.supported = DXIL_SPV_TRUE;
   opt_scalar.supports_per_component_robustness = DXIL_SPV_FALSE;

   /* 辅助数组（第 2 套 0 号绑定）的布局。两个选项的量都以 8 字节为单位，即
    * 辅助数组里一对 32 位字：类型化缓冲的偏移与个数在段首 8 字节之后，UAV
    * 计数器的地址在 16 字节处，一个下标跨 32 字节。字节位置的定义在
    * d3d12_dxil_bindings.h 的 D3D12_DXIL_BINDING_AUX_*，重映射把辅助数组的
    * 绑定填进每一项资源的 offset_binding 与 counter_binding。类型化缓冲在堆里
    * 一律经过偏移数组：类型化缓冲的描述符是 texel 缓冲，元素偏移与个数从这里
    * 读，不能从描述符本身得到。 */
   memset(&opt_offsets, 0, sizeof(opt_offsets));
   opt_offsets.base.type = DXIL_SPV_OPTION_BINDLESS_TYPED_BUFFER_OFFSETS;
   opt_offsets.enable = DXIL_SPV_TRUE;
   memset(&opt_layout, 0, sizeof(opt_layout));
   opt_layout.base.type = DXIL_SPV_OPTION_BINDLESS_OFFSET_BUFFER_LAYOUT;
   opt_layout.untyped_offset = D3D12_DXIL_BINDING_AUX_LAYOUT_UNTYPED;
   opt_layout.typed_offset = D3D12_DXIL_BINDING_AUX_LAYOUT_TYPED;
   opt_layout.stride = D3D12_DXIL_BINDING_AUX_LAYOUT_STRIDE;
   memset(&opt_physidx, 0, sizeof(opt_physidx));
   opt_physidx.base.type = DXIL_SPV_OPTION_PHYSICAL_ADDRESS_DESCRIPTOR_INDEXING;
   opt_physidx.element_stride = D3D12_DXIL_BINDING_AUX_LAYOUT_STRIDE;
   opt_physidx.element_offset = D3D12_DXIL_BINDING_AUX_LAYOUT_COUNTER;
   /* 子组大小固定为 16：PanVK 在 Valhall 上报的子组宽是 16，波操作与四元组
    * 操作都按这个宽度生成，1004 的波宽与总通道数也按它回答。上下限相同，
    * 翻译库据此发出固定子组大小的 SPIR-V 与相关的四元组操作。 */
   memset(&opt_subgroup, 0, sizeof(opt_subgroup));
   opt_subgroup.base.type = DXIL_SPV_OPTION_SUBGROUP_PROPERTIES;
   opt_subgroup.minimum_size = D3D12_SHADER_DXIL_SUBGROUP_SIZE;
   opt_subgroup.maximum_size = D3D12_SHADER_DXIL_SUBGROUP_SIZE;
   /* 无格式读类型化 UAV：恒开。前提：内部设备只在 v10，PanVK 的 v10 恒报告
    * shaderStorageImageReadWithoutFormat 为真，启用特性表按报告取交集后已含
    * （D3D12 的类型化 UAV 读不带格式声明）。翻译库据此发出不带格式的
    * OpImageRead。参考实现按设备报告打开（vkd3d-proton 的 dxil.c 按
    * READ_STORAGE_IMAGE_WITHOUT_FORMAT 目标扩展设置）。 */
   memset(&opt_uav_read, 0, sizeof(opt_uav_read));
   opt_uav_read.base.type = DXIL_SPV_OPTION_TYPED_UAV_READ_WITHOUT_FORMAT;
   opt_uav_read.supported = DXIL_SPV_TRUE;
   memset(&opt_culling, 0, sizeof(opt_culling));
   opt_culling.base.type = DXIL_SPV_OPTION_SHADER_RAY_TRACING_PRIMITIVE_CULLING;
   opt_culling.supported = DXIL_SPV_TRUE;
   ok = add_option(converter, &opt_psb.base, "PHYSICAL_STORAGE_BUFFER", ctx) &&
        add_option(converter, &opt_align.base, "SSBO_ALIGNMENT", ctx) &&
        add_option(converter, &opt_scalar.base, "SCALAR_BLOCK_LAYOUT", ctx) &&
        add_option(converter, &opt_offsets.base,
                   "BINDLESS_TYPED_BUFFER_OFFSETS", ctx) &&
        add_option(converter, &opt_layout.base,
                   "BINDLESS_OFFSET_BUFFER_LAYOUT", ctx) &&
        add_option(converter, &opt_physidx.base,
                   "PHYSICAL_ADDRESS_DESCRIPTOR_INDEXING", ctx) &&
        add_option(converter, &opt_subgroup.base, "SUBGROUP_PROPERTIES", ctx) &&
        add_option(converter, &opt_uav_read.base,
                   "TYPED_UAV_READ_WITHOUT_FORMAT", ctx) &&
        add_option(converter, &opt_culling.base,
                   "SHADER_RAY_TRACING_PRIMITIVE_CULLING", ctx);

   /* 计算导数恒设：NV 扩展为假，KHR 扩展只在设备启用了线性组导数时声明。
    * 没有能力（结构为空）时两项都为假，翻译库按四元组读的回退路径处理。 */
   memset(&opt_deriv, 0, sizeof(opt_deriv));
   opt_deriv.base.type = DXIL_SPV_OPTION_COMPUTE_SHADER_DERIVATIVES;
   opt_deriv.supports_nv = DXIL_SPV_FALSE;
   opt_deriv.supports_khr =
      caps != NULL && caps->compute_derivative_group_linear ? DXIL_SPV_TRUE
                                                            : DXIL_SPV_FALSE;
   ok = add_option(converter, &opt_deriv.base, "COMPUTE_SHADER_DERIVATIVES",
                   ctx) &&
        ok;

   if (caps != NULL && caps->compute_derivative_group_quads) {
      memset(&opt_deriv_quad, 0, sizeof(opt_deriv_quad));
      opt_deriv_quad.base.type =
         DXIL_SPV_OPTION_COMPUTE_SHADER_DERIVATIVES_QUAD;
      opt_deriv_quad.supports_quad = DXIL_SPV_TRUE;
      ok = add_option(converter, &opt_deriv_quad.base,
                      "COMPUTE_SHADER_DERIVATIVES_QUAD", ctx) &&
           ok;
   }
   if (caps != NULL && caps->shader_quad_control &&
       caps->shader_maximal_reconvergence) {
      memset(&opt_quad, 0, sizeof(opt_quad));
      opt_quad.base.type = DXIL_SPV_OPTION_QUAD_CONTROL_RECONVERGENCE;
      opt_quad.supports_quad_control = DXIL_SPV_TRUE;
      opt_quad.supports_maximal_reconvergence = DXIL_SPV_TRUE;
      opt_quad.force_maximal_reconvergence = DXIL_SPV_FALSE;
      ok = add_option(converter, &opt_quad.base, "QUAD_CONTROL_RECONVERGENCE",
                      ctx) &&
           ok;
   }
   /* 重心坐标：设备启用了 fragmentShaderBarycentric 时按 KHR 的写法译
    * （BaryCoordKHR、BaryCoordNoPerspKHR 与 PerVertexKHR 三个内建，
    * SPV_KHR_fragment_shader_barycentric）；不设这一项时翻译库改发 AMD 的显式
    * 顶点参数扩展，内部设备不启用它。系统值检查已在前面按同一项拒绝能力为假时
    * 的 SV_Barycentrics，因此这里不另写原因。 */
   if (caps != NULL && caps->fragment_shader_barycentric) {
      memset(&opt_bary, 0, sizeof(opt_bary));
      opt_bary.base.type = DXIL_SPV_OPTION_BARYCENTRIC_KHR;
      opt_bary.supported = DXIL_SPV_TRUE;
      ok = add_option(converter, &opt_bary.base, "BARYCENTRIC_KHR", ctx) && ok;
   }

   if (caps != NULL && caps->shader_float16 && caps->shader_int16 &&
       caps->storage_buffer_16bit_access) {
      memset(&opt_native16, 0, sizeof(opt_native16));
      opt_native16.base.type = DXIL_SPV_OPTION_MIN_PRECISION_NATIVE_16BIT;
      opt_native16.enabled = DXIL_SPV_TRUE;
      ok = add_option(converter, &opt_native16.base,
                      "MIN_PRECISION_NATIVE_16BIT", ctx) &&
           ok;
   }
   if (caps != NULL && caps->shader_integer_dot_product) {
      memset(&opt_i8_dot, 0, sizeof(opt_i8_dot));
      opt_i8_dot.base.type = DXIL_SPV_OPTION_SHADER_I8_DOT;
      opt_i8_dot.supported = DXIL_SPV_TRUE;
      ok = add_option(converter, &opt_i8_dot.base, "SHADER_I8_DOT", ctx) && ok;
   }
   if (caps != NULL && caps->shader_denorm_preserve_float32) {
      memset(&opt_denorm, 0, sizeof(opt_denorm));
      opt_denorm.base.type = DXIL_SPV_OPTION_DENORM_PRESERVE_SUPPORT;
      opt_denorm.supports_float16_denorm_preserve = DXIL_SPV_TRUE;
      opt_denorm.supports_float64_denorm_preserve = DXIL_SPV_TRUE;
      ok = add_option(converter, &opt_denorm.base, "DENORM_PRESERVE_SUPPORT",
                      ctx) &&
           ok;
   }
   return ok;
}

/* 像素阶段的三个输出选项，只对像素阶段设置（归 D12-GSH-PSSV）：
 * - 降为辅助线程恒设为支持：discard 的 D3D12 语义就是此后按辅助线程继续执行、
 *   丢弃输出，翻译库把 dx.op.discard 译成 OpDemoteToHelperInvocation；Vulkan
 *   1.3 起该特性是核心特性，内部设备所在版本恒有。参考实现同样恒设
 *   （vkd3d-proton 的 vkd3d_init_shader_extensions 无条件加
 *   SPV_EXT_DEMOTE_TO_HELPER_INVOCATION 目标扩展，dxil.c 见到它就设）。
 * - 双源混合：混合状态的目标 0 用了双源因子时设（翻译库把 SV_Target0 与
 *   SV_Target1 发成位置号 0 的 Index 0 与 1，并屏蔽位置号 2 以上的输出）；
 *   不用时与参考实现相同，不设该选项。
 * - 光栅器采样数：非 0 时按立即数交给翻译库（它回答 GetRenderTargetSampleCount
 *   与 GetSamplePosition）；不设时翻译库按特化常量发，着色器用到这两个操作
 *   结果不对，因此管线组装填好后恒非 0。参考实现把采样数按立即数参数传入
 *   （vkd3d-proton 的 state.c 生成 RASTERIZER_SAMPLE_COUNT 参数，dxil.c 设
 *   选项）。
 * 三个选项都不改变未用到相应写法的着色器（含全部计算与顶点语料）的 SPIR-V。 */
static int
add_pixel_options(dxil_spv_converter converter, bool dual_source_blending,
                  unsigned sample_count, struct dxil_log_ctx *ctx)
{
   dxil_spv_option_shader_demote_to_helper opt_demote;
   dxil_spv_option_dual_source_blending opt_dual;
   dxil_spv_option_rasterizer_sample_count opt_samples;
   int ok = 1;

   memset(&opt_demote, 0, sizeof(opt_demote));
   opt_demote.base.type = DXIL_SPV_OPTION_SHADER_DEMOTE_TO_HELPER;
   opt_demote.supported = DXIL_SPV_TRUE;
   ok = add_option(converter, &opt_demote.base, "SHADER_DEMOTE_TO_HELPER", ctx);

   if (dual_source_blending) {
      memset(&opt_dual, 0, sizeof(opt_dual));
      opt_dual.base.type = DXIL_SPV_OPTION_DUAL_SOURCE_BLENDING;
      opt_dual.enabled = DXIL_SPV_TRUE;
      ok = add_option(converter, &opt_dual.base, "DUAL_SOURCE_BLENDING", ctx) &&
           ok;
   }
   if (sample_count != 0) {
      memset(&opt_samples, 0, sizeof(opt_samples));
      opt_samples.base.type = DXIL_SPV_OPTION_RASTERIZER_SAMPLE_COUNT;
      opt_samples.sample_count = sample_count;
      opt_samples.spec_constant = DXIL_SPV_FALSE;
      ok = add_option(converter, &opt_samples.base,
                      "RASTERIZER_SAMPLE_COUNT", ctx) && ok;
   }
   return ok;
}

/* 视图实例化的选项（D12-X12-VINST），各图形阶段在管线状态带视图实例化时设置：
 * - enabled 恒真。翻译库据此把 SV_ViewID 换成用号 1 的特化常量从 Vulkan 的
 *   ViewIndex 反查 D3D12 的视图号，不开时 SV_ViewID 是常量 0
 *   [参考: <M>/subprojects/dxil-spirv/opcodes/dxil/dxil_geometry.cpp:497-507]。
 * - last_pre_rasterization_stage 只在最后一个光栅化前的阶段置真（有几何段时是
 *   几何段，否则有域段时是域段，否则顶点段，与 vkd3d-proton 的
 *   active_pre_raster & ~(stage | (stage - 1)) 同一判定
 *   [参考: ext-src/vkd3d-proton/libs/vkd3d/state.c:3160-3168]）：视口号由这一段
 *   按视口表写进 ViewportIndex 内建输出（几何段在每次发顶点时写），其余阶段只读
 *   视图号。层号（数组层）不由翻译库写：多视图路径里 PanVK 按通道的视图掩码
 *   降低多视图时逐视图给出，逐视图展开时由 PanVK 的编译入口按这一份的层号写
 *   （设了这个选项的翻译库只在动态路径上另写 Layer，见 dxil_geometry.cpp 的
 *   emit_view_instancing_fixed_layer）。
 * - 号 1 的取值是视图号表；视口表非 0 时号 2 的取值是视口表，否则写
 *   UINT32_MAX，翻译库不写 ViewportIndex 输出。
 * - 一个占位的 DYNAMIC_VIEW_INSTANCING_OFFSETS 元描述符：本驱动不绑这个常量缓冲，
 *   但不设时翻译库在动态视图实例化的检查处报错
 *   [参考: ext-src/vkd3d-proton/libs/vkd3d-shader/dxil.c:1417-1419]。占位的描述符
 *   集号取 D3D12_SHADER_DXIL_VINST_OFFSETS_SET（本驱动的绑定布局不用这个号）：译出
 *   的 SPIR-V 里出现这个集号，就表示翻译库改读了这个缓冲，翻译入口据此拒绝
 *   （vinst_offsets_check）。
 * 三项与变体的关系见 d3d12_vinst_rules.h；这个选项只改用到 SV_ViewID 或由
 * 最后一个光栅化前阶段写的层号与视口号，其余着色器的 SPIR-V 不受影响。 */
static int
add_view_instancing_options(dxil_spv_converter converter,
                            const struct d3d12_shader_dxil_view_instancing *vi,
                            unsigned stage_kind, struct dxil_log_ctx *ctx)
{
   dxil_spv_option_view_instancing opt;
   const unsigned last_kind = vi->has_geometry ? D3D12_DXIL_SHADER_GEOMETRY
                              : vi->has_domain ? D3D12_DXIL_SHADER_DOMAIN
                                               : D3D12_DXIL_SHADER_VERTEX;
   const bool last_pre_rasterization = stage_kind == last_kind;

   memset(&opt, 0, sizeof(opt));
   opt.base.type = DXIL_SPV_OPTION_VIEW_INSTANCING;
   opt.enabled = DXIL_SPV_TRUE;
   opt.last_pre_rasterization_stage =
      last_pre_rasterization ? DXIL_SPV_TRUE : DXIL_SPV_FALSE;
   opt.view_index_to_view_instance_spec_id =
      D3D12_VINST_SPEC_ID_VIEW_INDEX_TO_VIEW_ID;
   opt.view_instance_to_viewport_spec_id =
      vi->viewport_output ? D3D12_VINST_SPEC_ID_VIEW_ID_TO_VIEWPORT : UINT32_MAX;
   if (!add_option(converter, &opt.base, "VIEW_INSTANCING", ctx))
      return 0;
   /* 占位的元描述符：本驱动不读它，翻译结果不依赖它，设失败时不拒绝也不写原因
    * （参考实现同样不看返回值）。 */
   (void)dxil_spv_converter_set_meta_descriptor(
      converter, DXIL_SPV_META_DESCRIPTOR_DYNAMIC_VIEW_INSTANCING_OFFSETS,
      DXIL_SPV_META_DESCRIPTOR_KIND_UBO_CONTAINING_CONSTANT,
      D3D12_SHADER_DXIL_VINST_OFFSETS_SET, 0);
   return 1;
}

/* 译出的 SPIR-V 里有没有一条 OpDecorate <id> DescriptorSet <set>。words 是整段
 * 码流（含 5 个字的头），n 是字数。指令长度为 0 或越出码流时停下回假。 */
static bool
spirv_decorates_descriptor_set(const uint32_t *words, size_t n, uint32_t set)
{
   const uint32_t op_decorate = 71u;      /* SPIR-V 的 OpDecorate */
   const uint32_t descriptor_set = 34u;   /* SPIR-V 的 DecorationDescriptorSet */
   size_t i = 5;

   while (i < n) {
      const uint32_t count = words[i] >> 16;
      const uint32_t opcode = words[i] & 0xffffu;

      if (count == 0 || i + count > n)
         return false;
      if (opcode == op_decorate && count >= 4 &&
          words[i + 2] == descriptor_set && words[i + 3] == set)
         return true;
      i += count;
   }
   return false;
}

/* 视图实例化的翻译结果能不能用：翻译库在一段声明了 SV_RenderTargetArrayIndex
 * 输出时（它的 custom_layer_index，此时 dxil_spv_converter_is_multiview_compatible
 * 回假）改走动态路径，这一段读 SV_ViewID 时从 DYNAMIC_VIEW_INSTANCING_OFFSETS
 * 常量缓冲取视图号，作为最后一个光栅化前的阶段写层号时再加这个缓冲里的层号偏移
 * [参考: <M>/subprojects/dxil-spirv/opcodes/dxil/dxil_geometry.cpp:146-160、435-495]
 * [参考: <M>/subprojects/dxil-spirv/opcodes/dxil/dxil_resources.cpp:515-536]。本驱动
 * 不绑这个缓冲（只给了占位的集号），这样译出的程序读到的视图号与层号不对，因此
 * 拒绝：SPIR-V 里出现占位集号时写原因（阶段、语义、是否最后一个光栅化前阶段、
 * 兼容判定与集号）回真，调用方按"本段不做"（E_NOTIMPL）处理。只声明这个输出而不读
 * 视图号、也不是最后一段时译出的程序不碰这个缓冲，仍然收。
 * SV_ViewportArrayIndex 输出（custom_viewport_index）只让翻译库不再另写视口号，
 * 应用自己写的视口号由特化常量的视口表加偏移，不碰这个缓冲，不必拒绝。 */
static bool
vinst_offsets_check(dxil_spv_converter converter, unsigned kind,
                    const struct d3d12_shader_dxil_view_instancing *vi,
                    const void *spirv, size_t size, char *why, size_t why_size)
{
   dxil_spv_bool compatible = DXIL_SPV_TRUE;
   const unsigned last_kind = vi->has_geometry ? D3D12_DXIL_SHADER_GEOMETRY
                              : vi->has_domain ? D3D12_DXIL_SHADER_DOMAIN
                                               : D3D12_DXIL_SHADER_VERTEX;

   if (!spirv_decorates_descriptor_set((const uint32_t *)spirv, size / 4u,
                                       D3D12_SHADER_DXIL_VINST_OFFSETS_SET))
      return false;
   if (dxil_spv_converter_is_multiview_compatible(converter, &compatible) !=
       DXIL_SPV_SUCCESS)
      compatible = DXIL_SPV_TRUE;
   snprintf(why, why_size,
            "%s shader with view instancing (%s): it declares an "
            "SV_RenderTargetArrayIndex output (multiview compatible=%u) and "
            "%s; the translation library then reads %s from the dynamic "
            "view instancing offset buffer (descriptor set %u), which this "
            "driver does not bind",
            gfx_stage_name(kind), vi->per_view ? "drawn per view" : "multiview",
            compatible ? 1u : 0u,
            kind == last_kind ? "reads SV_ViewID or writes that output as the "
                                "last pre-rasterization stage"
                              : "reads SV_ViewID",
            kind == last_kind ? "SV_ViewID or the layer offset" : "SV_ViewID",
            (unsigned)D3D12_SHADER_DXIL_VINST_OFFSETS_SET);
   return true;
}

/* 推常量排成三段（根描述符、根常量、表偏移，见根签名的布局）。翻译库要根
 * 描述符的个数与根常量段的字数（不含根描述符，即根常量加表偏移），两个数都以
 * 双字计；翻译库在回调交来的序号上再加根描述符的 2 个双字。没给根签名时两个
 * 数保持 0，翻译库不声明推常量块。 */
static void
set_root_signature_options(dxil_spv_converter converter,
                           const struct d3d12_root_signature *root_signature,
                           const struct d3d12_root_signature_layout *layout)
{
   UINT root_descriptors = 0;
   UINT i;

   if (root_signature == NULL)
      return;
   for (i = 0; i < layout->num_parameters; i++) {
      const struct d3d12_rsig_parameter *param =
         d3d12_root_signature_parameter(root_signature, i);

      if (param != NULL &&
          (param->type == D3D12DDI_ROOT_PARAMETER_TYPE_CBV ||
           param->type == D3D12DDI_ROOT_PARAMETER_TYPE_SRV ||
           param->type == D3D12DDI_ROOT_PARAMETER_TYPE_UAV))
         root_descriptors++;
   }
   dxil_spv_converter_set_root_descriptor_count(converter, root_descriptors);
   dxil_spv_converter_set_root_constant_word_count(
      converter, layout->push_constant_dwords - root_descriptors * 2u);
}

void
d3d12_shader_dxil_output_free(struct d3d12_shader_dxil_output *out)
{
   if (out == NULL)
      return;
   free(out->spirv);
   free(out->entry_point);
   out->spirv = NULL;
   out->entry_point = NULL;
   out->spirv_size = 0;
}

int
d3d12_shader_dxil_remap_for_test(unsigned class_id, unsigned kind,
                                 unsigned space, unsigned reg,
                                 unsigned range_size, unsigned alignment,
                                 int has_counter,
                                 const struct d3d12_root_signature *rs,
                                 struct d3d12_dxil_binding_output *out_bindings)
{
   struct dxil_log_ctx logctx;
   struct dxil_remap remap;
   dxil_spv_d3d_binding binding;
   dxil_spv_uav_d3d_binding uav;
   dxil_spv_srv_vulkan_binding srv_vk;
   dxil_spv_vulkan_binding sampler_vk;
   dxil_spv_uav_vulkan_binding uav_vk;
   dxil_spv_cbv_vulkan_binding cbv_vk;
   dxil_spv_bool accepted;

   memset(&logctx, 0, sizeof(logctx));
   memset(&srv_vk, 0, sizeof(srv_vk));
   memset(&sampler_vk, 0, sizeof(sampler_vk));
   memset(&uav_vk, 0, sizeof(uav_vk));
   memset(&cbv_vk, 0, sizeof(cbv_vk));
   memset(&binding, 0, sizeof(binding));
   binding.stage = DXIL_SPV_STAGE_COMPUTE;
   binding.kind = (dxil_spv_resource_kind)kind;
   binding.register_space = space;
   binding.register_index = reg;
   binding.range_size = range_size;
   binding.alignment = alignment;
   memset(&remap, 0, sizeof(remap));
   remap.rs = rs;
   remap.stage = DXIL_SPV_STAGE_COMPUTE;
   remap.log = &logctx;
   remap.out = NULL;
   if (out_bindings != NULL)
      memset(out_bindings, 0, sizeof(*out_bindings));
   switch (class_id) {
   case 0:
      accepted = remap_srv(&remap, &binding, &srv_vk);
      if (accepted == DXIL_SPV_TRUE && out_bindings != NULL)
         out_bindings->srv = srv_vk;
      break;
   case 1:
      memset(&uav, 0, sizeof(uav));
      uav.d3d_binding = binding;
      uav.has_counter = has_counter ? DXIL_SPV_TRUE : DXIL_SPV_FALSE;
      accepted = remap_uav(&remap, &uav, &uav_vk);
      if (accepted == DXIL_SPV_TRUE && out_bindings != NULL) {
         out_bindings->uav = uav_vk;
         out_bindings->has_counter = has_counter ? 1 : 0;
      }
      break;
   case 2:
      accepted = remap_cbv(&remap, &binding, &cbv_vk);
      if (accepted == DXIL_SPV_TRUE && out_bindings != NULL)
         out_bindings->cbv = cbv_vk;
      break;
   case 3:
      accepted = remap_sampler(&remap, &binding, &sampler_vk);
      if (accepted == DXIL_SPV_TRUE && out_bindings != NULL)
         out_bindings->sampler = sampler_vk;
      break;
   default:
      d3d12_log_error("d3d12_shader_dxil_translate: remap failed: "
                      "class_id=%u is not SRV, UAV, CBV or sampler",
                      class_id);
      return -1;
   }
   return accepted == DXIL_SPV_FALSE ? 0 : 1;
}

/* 一次翻译。info 是着色器对象的内容，只有 DXBC 入口传（合成容器要用三组 DDI
 * 签名条目），DXIL 的入口传空。graphics 为真时是图形入口。caps 是设备上判定
 * 的着色器能力，决定三项按能力打开的选项；可以为空。patch_location_offset_in
 * 与 patch_location_offset_out 是外壳与域段的补丁位置偏移（见
 * d3d12_shader_dxil_translate_gfx_patch 的注释）：域段（4）用入参，为
 * D3D12_SHADER_DXIL_PATCH_OFFSET_NONE 时拒绝；外壳段（3）翻完经出参取出，
 * 出参为空时不取；其余阶段两者都忽略。 */
static const char *
translate_impl(const struct d3d12_dxil_program *program,
               const struct d3d12_shader_info *info,
               const struct d3d12_root_signature *root_signature, int graphics,
               const struct d3d12_shader_caps *caps, bool dual_source_blending,
               unsigned sample_count, unsigned patch_location_offset_in,
               unsigned *patch_location_offset_out,
               const struct d3d12_shader_dxil_view_instancing *vi,
               struct d3d12_shader_dxil_output *out)
{
   struct dxil_log_ctx logctx;
   struct dxil_remap remap;
   struct d3d12_root_signature_layout layout;
   dxil_spv_parsed_blob blob = NULL;
   dxil_spv_converter converter = NULL;
   dxil_spv_compiled_spirv compiled;
   struct lib_call lib;
   const char *entry = NULL;
   const char *result = NULL;
   const char *gfx_key = NULL;
   dxil_spv_result rc = DXIL_SPV_SUCCESS;
   const char *stage = "parse";
   int started = 0;
   int dump = 0;
   void *dxbc = NULL;
   unsigned dxbc_size = 0;
   char why[D3D12_SHADER_DXIL_REASON_MAX];

   memset(&compiled, 0, sizeof(compiled));
   memset(&logctx, 0, sizeof(logctx));
   memset(&remap, 0, sizeof(remap));
   if (record_options)
      recorded_options_n = 0;
   if (out == NULL) {
      d3d12_log_error("d3d12_shader_dxil_translate: parse failed: "
                      "dxil_spv_result=%d, hash=(none), reason=output=NULL",
                      (int)DXIL_SPV_ERROR_INVALID_ARGUMENT);
      return "output=NULL";
   }
   memset(out, 0, sizeof(*out));
   memset(&layout, 0, sizeof(layout));
   if (program == NULL) {
      result = fail_stage(out, NULL, "parse", DXIL_SPV_ERROR_INVALID_ARGUMENT,
                          "program=NULL", NULL);
      return result;
   }
   if (program->reason != NULL) {
      snprintf(why, sizeof(why), "shader code already rejected: %s",
               program->reason);
      result = fail_stage(out, program, "parse",
                          DXIL_SPV_ERROR_INVALID_ARGUMENT, why, NULL);
      return result;
   }
   /* 两种字节码的入口不同：info 非空的是 DXBC 入口（它带签名条目），空的是
    * DXIL 的两条入口。程序与入口对不上时在这里拒绝，不必先合成容器。 */
   if (program->bytecode == D3D12_DXBC_BYTECODE_DXBC) {
      if (info == NULL) {
         result = fail_stage(out, program, "parse",
                             DXIL_SPV_ERROR_INVALID_ARGUMENT,
                             "shader signatures are not available for the DXBC "
                             "token stream", NULL);
         return result;
      }
      if (!graphics && program->kind != D3D12_DXIL_SHADER_COMPUTE) {
         snprintf(why, sizeof(why),
                  "compute shader: stage kind=%u is not compute (5), version "
                  "token 0x%08x", program->kind, program->program_version);
         result = fail_stage(out, program, "parse",
                             DXIL_SPV_ERROR_INVALID_ARGUMENT, why, NULL);
         return result;
      }
   } else {
      if (info != NULL) {
         result = fail_stage(out, program, "parse",
                             DXIL_SPV_ERROR_INVALID_ARGUMENT,
                             "the shader object holds a DXIL program, the DXBC "
                             "entry takes DXBC token streams", NULL);
         return result;
      }
      if (program->bitcode == NULL || program->bitcode_size == 0) {
         result = fail_stage(out, program, "parse",
                             DXIL_SPV_ERROR_INVALID_ARGUMENT,
                             "bitcode=NULL or bitcode_size=0", NULL);
         return result;
      }
   }
   out->stage = program->kind;
   if (root_signature != NULL) {
      d3d12_root_signature_get_layout(root_signature, &layout);
      if (layout.push_constant_dwords > D3D12_RSIG_MAX_DWORDS) {
         snprintf(why, sizeof(why),
                  "root signature push_constant_dwords=%u exceeds %u",
                  layout.push_constant_dwords, D3D12_RSIG_MAX_DWORDS);
         result = fail_stage(out, program, "parse",
                             DXIL_SPV_ERROR_INVALID_ARGUMENT, why, NULL);
         return result;
      }
   }

   /* 图形入口接像素、顶点、几何、外壳、域、网格与放大七种阶段。网格与放大段
    * 只有 DXIL 程序（着色器模型 6.5 起），翻译库按阶段译成 MeshEXT 与 TaskEXT
    * 执行模型。 */
   if (graphics && program->kind != D3D12_DXIL_SHADER_PIXEL &&
       program->kind != D3D12_DXIL_SHADER_VERTEX &&
       program->kind != D3D12_DXIL_SHADER_GEOMETRY &&
       program->kind != D3D12_DXIL_SHADER_HULL &&
       program->kind != D3D12_DXIL_SHADER_DOMAIN &&
       program->kind != D3D12_DXIL_SHADER_MESH &&
       program->kind != D3D12_DXIL_SHADER_AMPLIFICATION) {
      snprintf(why, sizeof(why),
               "graphics shader: stage kind=%u is not built by this segment "
               "(pixel 0, vertex 1, geometry 2, hull 3, domain 4, mesh 13 and "
               "amplification 14)",
               program->kind);
      gfx_key = "gfx stage";
      goto gfx_rejected;
   }
   /* 域段的补丁位置偏移必须交入（外壳段翻完取出的那个值）：没有它，域段的
    * 补丁常量输入会落到别的槽。这是调用方次序的错误，不是"本段不做"。 */
   if (graphics && program->kind == D3D12_DXIL_SHADER_DOMAIN &&
       patch_location_offset_in == D3D12_SHADER_DXIL_PATCH_OFFSET_NONE) {
      snprintf(why, sizeof(why),
               "domain shader: patch_location_offset_in is "
               "D3D12_SHADER_DXIL_PATCH_OFFSET_NONE (none), the hull shader "
               "must be translated first and its patch location offset "
               "passed in");
      result = fail_stage(out, program, "translate",
                          DXIL_SPV_ERROR_INVALID_ARGUMENT, why, NULL);
      goto cleanup;
   }

   dump = dump_enabled();
   dxil_spv_begin_thread_allocator_context();
   started = 1;
   dxil_spv_set_thread_log_callback(on_translator_log, &logctx);
   memset(&lib, 0, sizeof(lib));
   lib.blob = &blob;
   lib.converter = &converter;

   /* 取解析结果：DXIL 的位码直接解析；DXBC 的令牌流先在 d3d12_shader_dxbc.c 里
    * 合成临时容器，再交翻译库的 DXBC 入口（其中的 SM 5 前端把令牌流转成模块）。
    * 两条路都在这一处打开线程分配器上下文与挂日志回调，之后的步骤完全共用。
    * 落盘的输入在交翻译库之前写。 */
   if (program->bytecode == D3D12_DXBC_BYTECODE_DXBC) {
      if (d3d12_shader_dxbc_build(program, info, &dxbc, &dxbc_size, why,
                                  sizeof(why)) != 0) {
         /* 容器没合成出来：翻译库还没有参与，没有它的日志可写。 */
         if (dump)
            dump_input(program, NULL, 0);
         snprintf(logctx.text, sizeof(logctx.text), "%s", why);
         logctx.have = 1;
         stage = "parse";
         rc = DXIL_SPV_ERROR_INVALID_ARGUMENT;
         goto fail;
      }
      lib.step = LIB_PARSE_DXBC;
      lib.data = dxbc;
      lib.size = dxbc_size;
   } else {
      lib.step = LIB_PARSE_DXIL;
      lib.data = program->bitcode;
      lib.size = program->bitcode_size;
   }
   if (dump)
      dump_input(program, dxbc, dxbc_size);
   stage = "parse";
   if (lib_call_guarded(&lib))
      goto lib_aborted;
   rc = lib.rc;
   if (rc != DXIL_SPV_SUCCESS)
      goto fail;

   stage = "convert";
   lib.step = LIB_CREATE;
   if (lib_call_guarded(&lib))
      goto lib_aborted;
   rc = lib.rc;
   if (rc != DXIL_SPV_SUCCESS)
      goto fail;

   set_root_signature_options(converter, root_signature, &layout);
   if (!add_common_options(converter, caps, &logctx)) {
      stage = "convert";
      rc = DXIL_SPV_ERROR_UNSUPPORTED_FEATURE;
      goto fail;
   }
   /* 像素阶段另设三个输出的翻译选项；顶点与计算不设，行为不变。 */
   if (graphics && program->kind == D3D12_DXIL_SHADER_PIXEL) {
      if (!add_pixel_options(converter, dual_source_blending, sample_count,
                             &logctx)) {
         stage = "convert";
         rc = DXIL_SPV_ERROR_UNSUPPORTED_FEATURE;
         goto fail;
      }
   }
   /* 视图实例化：管线状态带视图实例化时各图形阶段都设（读取 SV_ViewID 的段
    * 按号 1 的常量反查视图号）；不带时。 */
   if (graphics && vi != NULL && (vi->view_mask != 0 || vi->per_view)) {
      if (!add_view_instancing_options(converter, vi, program->kind, &logctx)) {
         stage = "convert";
         rc = DXIL_SPV_ERROR_UNSUPPORTED_FEATURE;
         goto fail;
      }
   }

   remap.rs = root_signature;
   remap.stage = kind_to_stage(program->kind);
   remap.log = &logctx;
   remap.out = out;
   /* 域段交入外壳段算出的补丁位置偏移；外壳段不设偏移，翻译库按控制点输出
    * 签名的"起始行 + 行数"最大值自动算（与
    * vkd3d-proton 的接线一致）。 */
   if (graphics && program->kind == D3D12_DXIL_SHADER_DOMAIN &&
       patch_location_offset_in != D3D12_SHADER_DXIL_PATCH_OFFSET_NONE)
      dxil_spv_converter_set_patch_location_offset(converter,
                                                   patch_location_offset_in);
   dxil_spv_converter_set_srv_remapper(converter, remap_srv, &remap);
   dxil_spv_converter_set_sampler_remapper(converter, remap_sampler, &remap);
   dxil_spv_converter_set_uav_remapper(converter, remap_uav, &remap);
   dxil_spv_converter_set_cbv_remapper(converter, remap_cbv, &remap);
   /* 照 vkd3d-proton 装顶点输入回调（只回起始行）；阶段输入输出回调不装，
    * 翻译库按起始行与起始列定位置号与分量号。计算阶段不读这个回调。 */
   dxil_spv_converter_set_vertex_input_remapper(converter, remap_vertex_input,
                                                NULL);

   stage = "convert";
   lib.step = LIB_RUN;
   if (lib_call_guarded(&lib))
      goto lib_aborted;
   rc = lib.rc;
   if (rc != DXIL_SPV_SUCCESS)
      goto fail;
   /* 计算阶段的波大小要求，编译之后取。GPU 的子组宽固定为
    * D3D12_SHADER_DXIL_SUBGROUP_SIZE（子组属性选项的上下限也是它），只收三种：
    * 没有要求（0）、要求恰好是这个数，或要求是一个含这个数的区间。其余拒绝：
    * 程序按别的波宽写，编出的 SPIR-V 在固定波宽的 GPU 上结果不对。区间不固定时
    * 必需值一项返回 DXIL_SPV_ERROR_GENERIC，原因改按区间写。 */
   if (!graphics) {
      unsigned required = 0;
      unsigned wave_min = 0;
      unsigned wave_max = 0;
      unsigned wave_preferred = 0;
      bool accepted;

      rc = dxil_spv_converter_get_compute_wave_size_range(
         converter, &wave_min, &wave_max, &wave_preferred);
      if (rc != DXIL_SPV_SUCCESS) {
         stage = "wave size";
         snprintf(logctx.text, sizeof(logctx.text),
                  "compute shader: the translation library returned no wave "
                  "size range");
         logctx.have = 1;
         goto fail;
      }
      if (dxil_spv_converter_get_compute_required_wave_size(converter,
                                                            &required) !=
          DXIL_SPV_SUCCESS)
         required = 0;
      /* 区间不固定（上下限不同）时上限非 0；固定值只有下限，上限按 0 交回。 */
      if (wave_max == 0)
         wave_max = wave_min;
      accepted = wave_min == 0 ||
                 (wave_min <= D3D12_SHADER_DXIL_SUBGROUP_SIZE &&
                  D3D12_SHADER_DXIL_SUBGROUP_SIZE <= wave_max);
      if (!accepted) {
         if (required != 0) {
            snprintf(why, sizeof(why),
                     "compute shader requires wave size %u, the GPU runs a "
                     "fixed wave size of %u",
                     required, (unsigned)D3D12_SHADER_DXIL_SUBGROUP_SIZE);
         } else {
            snprintf(why, sizeof(why),
                     "compute shader requires wave sizes %u to %u, the GPU "
                     "runs a fixed wave size of %u",
                     wave_min, wave_max,
                     (unsigned)D3D12_SHADER_DXIL_SUBGROUP_SIZE);
         }
         snprintf(logctx.text, sizeof(logctx.text), "%s", why);
         logctx.have = 1;
         stage = "wave size";
         rc = DXIL_SPV_ERROR_INVALID_ARGUMENT;
         goto fail;
      }
   }
   rc = dxil_spv_converter_get_compiled_spirv(converter, &compiled);
   if (rc != DXIL_SPV_SUCCESS || compiled.data == NULL || compiled.size == 0 ||
       (compiled.size % 4) != 0) {
      stage = "get result";
      if (rc == DXIL_SPV_SUCCESS)
         rc = DXIL_SPV_ERROR_NO_DATA;
      if (!logctx.have) {
         snprintf(logctx.text, sizeof(logctx.text),
                  "SPIR-V size=%u is empty or not a multiple of 4",
                  compiled.data == NULL ? 0u : (unsigned)compiled.size);
         logctx.have = 1;
      }
      goto fail;
   }
   /* 视图实例化：翻译库改走动态路径的结果不能用（vinst_offsets_check），按"本段
    * 不做"拒绝，管线状态返回 E_NOTIMPL。 */
   if (graphics && vi != NULL && (vi->view_mask != 0 || vi->per_view) &&
       vinst_offsets_check(converter, program->kind, vi, compiled.data,
                           compiled.size, why, sizeof(why))) {
      gfx_key = "gfx view instancing offsets";
      goto gfx_rejected;
   }
   out->spirv = dup_mem(compiled.data, compiled.size);
   if (out->spirv == NULL) {
      stage = "get result";
      rc = DXIL_SPV_ERROR_OUT_OF_MEMORY;
      if (!logctx.have) {
         snprintf(logctx.text, sizeof(logctx.text),
                  "out of memory copying SPIR-V, %u bytes",
                  (unsigned)compiled.size);
         logctx.have = 1;
      }
      goto fail;
   }
   out->spirv_size = compiled.size;

   /* 这是 DXIL 一侧的入口名，只进日志；码流里的入口名恒为
    * D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT。名字可以是空串：fxc 编的外壳省掉只
    * 原样传递控制点的控制点阶段，运行时经 dxilconv 转出的入口元数据是
    * !{null, !"", ...}，翻译库按签名生成直通的控制点阶段
    * （subprojects/dxil-spirv 的 dxil_converter.cpp，
    * build_hull_passthrough_function）。空串也放行，与 vkd3d-proton 的用法相同
    * （它只把这个名字写进调试信息）。 */
   rc = dxil_spv_converter_get_compiled_entry_point(converter, &entry);
   if (rc != DXIL_SPV_SUCCESS || entry == NULL) {
      stage = "get result";
      if (rc == DXIL_SPV_SUCCESS)
         rc = DXIL_SPV_ERROR_NO_DATA;
      if (!logctx.have) {
         snprintf(logctx.text, sizeof(logctx.text),
                  "the translation library returned no entry point name");
         logctx.have = 1;
      }
      goto fail;
   }
   out->entry_point = dup_str(entry);
   if (out->entry_point == NULL) {
      stage = "get result";
      rc = DXIL_SPV_ERROR_OUT_OF_MEMORY;
      if (!logctx.have) {
         snprintf(logctx.text, sizeof(logctx.text),
                  "out of memory copying entry point");
         logctx.have = 1;
      }
      goto fail;
   }
   /* 外壳段：取出翻译库按控制点输出签名算出的补丁位置偏移，调用方交给域段
    * 的翻译。 */
   if (graphics && program->kind == D3D12_DXIL_SHADER_HULL &&
       patch_location_offset_out != NULL) {
      unsigned offset = 0;

      rc = dxil_spv_converter_get_patch_location_offset(converter, &offset);
      if (rc != DXIL_SPV_SUCCESS) {
         stage = "patch offset";
         if (!logctx.have) {
            snprintf(logctx.text, sizeof(logctx.text),
                     "the translation library returned no patch location "
                     "offset");
            logctx.have = 1;
         }
         goto fail;
      }
      *patch_location_offset_out = offset;
   }
   /* 外壳与域段：细分信息从译出的 SPIR-V 执行模式读，输入
    * 控制点数取翻译库的 dxil_spv_converter_get_patch_vertex_count（外壳是
    * 声明的输入控制点数，域是外壳段的输出控制点数）。读取失败写原因拒绝，
    * 原因码写进原因串。 */
   if (graphics && (program->kind == D3D12_DXIL_SHADER_HULL ||
                    program->kind == D3D12_DXIL_SHADER_DOMAIN)) {
      enum d3d12_tess_info_result tess_rc;
      unsigned patch_vertices = 0;

      tess_rc = d3d12_tess_info_from_spirv(out->spirv, out->spirv_size,
                                           &out->tess);
      if (tess_rc != D3D12_TESS_INFO_OK) {
         stage = "tess info";
         rc = DXIL_SPV_ERROR_INVALID_ARGUMENT;
         snprintf(logctx.text, sizeof(logctx.text),
                  "the translated SPIR-V does not carry the tessellation "
                  "execution modes, d3d12_tess_info_result=%d", (int)tess_rc);
         logctx.have = 1;
         goto fail;
      }
      rc = dxil_spv_converter_get_patch_vertex_count(converter,
                                                     &patch_vertices);
      if (rc != DXIL_SPV_SUCCESS) {
         stage = "tess info";
         if (!logctx.have) {
            snprintf(logctx.text, sizeof(logctx.text),
                     "the translation library returned no patch vertex "
                     "count");
            logctx.have = 1;
         }
         goto fail;
      }
      out->tess.input_control_points = patch_vertices;
   }
   /* 几何段：以未细分的补丁为输入（InputPatch，D3D11.3 功能规范 11.8.1.1）时，
    * 翻译库（本项目对它的补丁，subprojects/packagefiles/dxil-spirv）不写输入图元
    * 的执行模式，控制点数由 dxil_spv_converter_get_patch_vertex_count 交出。按
    * "码流没有输入图元"认出补丁输入，记下控制点数；其余输入记 0。 */
   if (graphics && program->kind == D3D12_DXIL_SHADER_GEOMETRY) {
      enum d3d12_tess_geometry_input geometry_input =
         D3D12_TESS_GEO_INPUT_UNKNOWN;
      unsigned patch_vertices = 0;
      enum d3d12_tess_info_result geo_rc = d3d12_tess_geometry_input_from_spirv(
         out->spirv, out->spirv_size, &geometry_input);

      if (geo_rc == D3D12_TESS_INFO_OK &&
          geometry_input == D3D12_TESS_GEO_INPUT_UNKNOWN) {
         rc = dxil_spv_converter_get_patch_vertex_count(converter,
                                                        &patch_vertices);
         if (rc != DXIL_SPV_SUCCESS || patch_vertices < 1 ||
             patch_vertices > 32) {
            stage = "geometry input";
            rc = DXIL_SPV_ERROR_INVALID_ARGUMENT;
            snprintf(logctx.text, sizeof(logctx.text),
                     "the translated geometry SPIR-V has no input primitive "
                     "and the translation library reports %u patch control "
                     "points (1 to 32 expected for a patch input)",
                     patch_vertices);
            logctx.have = 1;
            goto fail;
         }
         out->geometry_patch_vertices = patch_vertices;
      }
   }
   /* 工作组只有计算阶段有。图形阶段的三个维度保持 0。 */
   if (!graphics) {
      rc = dxil_spv_converter_get_compute_workgroup_dimensions(
         converter, &out->workgroup_x, &out->workgroup_y, &out->workgroup_z);
      if (rc != DXIL_SPV_SUCCESS) {
         stage = "get result";
         if (!logctx.have) {
            snprintf(logctx.text, sizeof(logctx.text),
                     "workgroup dimensions were not returned");
            logctx.have = 1;
         }
         goto fail;
      }
   }

   goto cleanup;

fail:
   d3d12_shader_dxil_output_free(out);
   out->workgroup_x = 0;
   out->workgroup_y = 0;
   out->workgroup_z = 0;
   memset(&out->tess, 0, sizeof(out->tess));
   out->geometry_patch_vertices = 0;
   out->srv = out->uav = out->cbv = out->sampler = out->uav_counter = 0;
   result = fail_stage(out, program, stage, rc,
                       logctx.have ? logctx.text : NULL, &logctx);
   goto cleanup;

lib_aborted:
   /* 翻译库在这一步里调用了 abort()（库内断言失败，断言文本已由 C 运行库写到
    * 标准错误）。库对象停在中途，不再释放（d3d12_abort_guard.h 的约束），
    * 线程分配器上下文仍然在 cleanup 结束。原因里带上库在中止之前报的第一条
    * 错误（有时）。原因串不含哈希：fail_stage 按阶段加原因串去重，同一阶段的
    * 同一原因全进程只写第一行，其后只计数。 */
   converter = NULL;
   blob = NULL;
   rc = DXIL_SPV_ERROR_GENERIC;
   snprintf(why, sizeof(why),
            "the translation library aborted in %s (an assertion inside the "
            "library failed; its text is on standard error), the shader is "
            "rejected, the parsed blob and converter objects are leaked and "
            "the process continues%s%s",
            stage, logctx.have ? "; first library error: " : "",
            logctx.have ? logctx.text : "");
   snprintf(logctx.text, sizeof(logctx.text), "%s", why);
   logctx.have = 1;
   goto fail;

gfx_rejected:
   d3d12_shader_dxil_output_free(out);
   out->workgroup_x = 0;
   out->workgroup_y = 0;
   out->workgroup_z = 0;
   memset(&out->tess, 0, sizeof(out->tess));
   out->geometry_patch_vertices = 0;
   out->srv = out->uav = out->cbv = out->sampler = out->uav_counter = 0;
   result = gfx_reject(out, program, gfx_key,
                       why[0] != '\0' ? why : "(none)");

cleanup:
   if (converter != NULL)
      dxil_spv_converter_free(converter);
   if (blob != NULL)
      dxil_spv_parsed_blob_free(blob);
   if (started) {
      dxil_spv_set_thread_log_callback(NULL, NULL);
      dxil_spv_end_thread_allocator_context();
   }
   if (dump)
      dump_spirv(program, out);
   if (dxbc != NULL)
      d3d12_shader_dxbc_free(dxbc);
   free(remap.counted);
   return result;
}

/* ---------------- 光线追踪库的按导出翻译 ---------------- */

/* 着色器索引（SBT）里一项描述符的大小以 2 为底的对数：视图与采样器两项都取 6，
 * 即一项 64 字节。翻译库按它把着色器记录里的堆句柄右移 6 位换成堆内下标，因此
 * 这个数必须与着色器可见堆的 GPU 句柄编码里下标乘的那个数相同（(堆序号 << 32) |
 * (下标 × 64)，d3d12_descriptor_heap.h）。参考实现按设备的描述符大小交给翻译库
 * [参考: ext-src/vkd3d-proton/libs/vkd3d-shader/dxil.c:949-958]。 */
#define D3D12_SHADER_DXIL_SBT_DESCRIPTOR_LOG2 6u

/* 把局部根签名的调用序列交给翻译库。次序与每项的字段来自
 * d3d12_dxil_bindings.h 的计划，与参考实现的局部根参数循环相同
 * [参考: ext-src/vkd3d-proton/libs/vkd3d-shader/dxil.c:1859-1997]。
 * 两个 begin/end 入口返回结果，其余两个不返回：失败时把返回码与根参数序号
 * 写进 why，返回假。 */
static int
apply_local_root_plan(dxil_spv_converter converter,
                      const struct d3d12_dxil_local_root_plan *plan, char *why,
                      size_t why_size)
{
   unsigned i;

   for (i = 0; i < plan->count; i++) {
      const struct d3d12_dxil_local_root_call_item *item = &plan->items[i];
      dxil_spv_result rc = DXIL_SPV_SUCCESS;

      switch (item->call) {
      case D3D12_DXIL_LOCAL_ROOT_CALL_CONSTANTS:
         dxil_spv_converter_add_local_root_constants(
            converter, item->space, item->register_index, item->count);
         break;
      case D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_BEGIN:
         rc = dxil_spv_converter_begin_local_root_descriptor_table(converter);
         break;
      case D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_RANGE:
         dxil_spv_converter_add_local_root_descriptor_table(
            converter, item->resource_class, item->space, item->register_index,
            item->count, item->table_offset);
         break;
      case D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_END:
         rc = dxil_spv_converter_end_local_root_descriptor_table(converter);
         break;
      case D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR:
         dxil_spv_converter_add_local_root_descriptor(
            converter, item->resource_class, item->space, item->register_index);
         break;
      }
      if (rc != DXIL_SPV_SUCCESS) {
         snprintf(why, why_size,
                  "local root signature: parameter[%u] %s returned "
                  "dxil_spv_result=%d",
                  item->root_parameter,
                  item->call == D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_BEGIN
                     ? "begin_local_root_descriptor_table"
                     : "end_local_root_descriptor_table",
                  (int)rc);
         return 0;
      }
   }
   return 1;
}

/* 着色器索引里一项描述符的大小，只有光追管线读到着色器记录里的堆句柄时有用；
 * 计算与图形阶段不读，因此只在导出的翻译里设。 */
static int
add_sbt_options(dxil_spv_converter converter, struct dxil_log_ctx *ctx)
{
   dxil_spv_option_sbt_descriptor_size_log2 opt;

   memset(&opt, 0, sizeof(opt));
   opt.base.type = DXIL_SPV_OPTION_SBT_DESCRIPTOR_SIZE_LOG2;
   opt.size_log2_srv_uav_cbv = D3D12_SHADER_DXIL_SBT_DESCRIPTOR_LOG2;
   opt.size_log2_sampler = D3D12_SHADER_DXIL_SBT_DESCRIPTOR_LOG2;
   return add_option(converter, &opt.base, "SBT_DESCRIPTOR_SIZE_LOG2", ctx);
}

/* 不透明度微图（OMM）的翻译选项，只在导出的翻译里设（光线追踪状态对象的管线配置
 * 才带这个标志）。两项：
 * - trace_ray_enabled 取这条管线的管线配置是否带 ALLOW_OPACITY_MICROMAPS_0110
 *   （0x400）。翻译库按它决定 TraceRay 一侧是否允许声明
 *   SPV_KHR_opacity_micromap 与 CapabilityRayTracingOpacityMicromapKHR（5381）：
 *   置位时着色器可能用到 ForceOpacityMicromap2StateKHR 光线标志才发这两项
 *   （dxil-spirv 的 dm::Converter::Impl::emit_execution_modes_ray_tracing 与
 *   opcodes_dxil_builtins.cpp 里 TraceRay 的光线标志分析），且只对 TraceRay 起作
 *   用，对光线查询无影响（dxil_converter.hpp 的 opacity_micromap_enabled 一项的注
 *   释）。清位时与不设这一项相同。
 * - ray_query_force_omm_execution_mode_in_legacy_sm 恒为假。这一项只给着色器模型
 *   6.9 以前的光线查询用：那时没有 `RayQueryFlagAllowOpacityMicromaps` 模板标志，
 *   翻译库只能按 force 打开，代价是给入口加执行模式 OpacityMicromapIdKHR（KHR 版
 *   扩展才有的写法）。本工作流用 EXT 版的 VK_EXT_opacity_micromap：启用它之后
 *   OpRayQueryProceedKHR 总用微贴图数据，光线查询侧不需要这个执行模式，PanVK 的
 *   遍历也常开微贴图分类 [参考: ext-src/vulkan-docs/chapters/raytraversal.adoc:530-551]、
 *   [参考: <M>/subprojects/dxil-spirv/dxil_converter.cpp（emit_execution_modes_ray_query 一
 *   段）]。 */
static int
add_opacity_micromap_option(dxil_spv_converter converter,
                            bool trace_ray_enabled, struct dxil_log_ctx *ctx)
{
   dxil_spv_option_opacity_micromap opt;
   unsigned bits = 0;

   memset(&opt, 0, sizeof(opt));
   opt.base.type = DXIL_SPV_OPTION_OPACITY_MICROMAP;
   opt.trace_ray_enabled = trace_ray_enabled ? DXIL_SPV_TRUE : DXIL_SPV_FALSE;
   opt.ray_query_force_omm_execution_mode_in_legacy_sm = DXIL_SPV_FALSE;
   /* 载荷按写进结构的字段记（不是按入参），单测据此核对两项的取值。 */
   if (opt.trace_ray_enabled == DXIL_SPV_TRUE)
      bits |= D3D12_SHADER_DXIL_OPTION_BITS_OPACITY_MICROMAP_TRACE_RAY;
   if (opt.ray_query_force_omm_execution_mode_in_legacy_sm == DXIL_SPV_TRUE)
      bits |= D3D12_SHADER_DXIL_OPTION_BITS_OPACITY_MICROMAP_LEGACY_SM;
   if (!add_option(converter, &opt.base, "OPACITY_MICROMAP", ctx))
      return 0;
   record_option_bits(DXIL_SPV_OPTION_OPACITY_MICROMAP, bits);
   return 1;
}

/* 一个导出的阶段是不是光追状态对象收的六种之一。 */
static int
is_ray_stage(dxil_spv_shader_stage stage)
{
   switch (stage) {
   case DXIL_SPV_STAGE_RAY_GENERATION:
   case DXIL_SPV_STAGE_MISS:
   case DXIL_SPV_STAGE_ANY_HIT:
   case DXIL_SPV_STAGE_CLOSEST_HIT:
   case DXIL_SPV_STAGE_INTERSECTION:
   case DXIL_SPV_STAGE_CALLABLE:
      return 1;
   default:
      return 0;
   }
}

/* 光线追踪库的一个导出。次序照参考实现的 vkd3d_shader_compile_dxil_export：
 * 解析库、建转换器、逐项交局部根参数、设选项与入口点、装四个资源回调、转换、
 * 取码流 [参考: ext-src/vkd3d-proton/libs/vkd3d-shader/dxil.c:1763-2030]。
 * 与参考实现不同之处：不按全局根签名做堆降级（本驱动的描述符表一律映射到着色器
 * 可见堆，表内范围与根描述符都按真实的类别、空间与寄存器交给翻译库），也不为
 * 空表补一个占位范围（计划在 d3d12_dxil_bindings.h 里就把空表写原因拒绝）；阶段
 * 从库里按名字查（参考实现按 API 一侧的导出类型传入）。 */
const char *
d3d12_shader_dxil_translate_export(
   const void *library, size_t size, const char *mangled_name,
   const char *plain_name, const struct d3d12_root_signature *global,
   const struct d3d12_root_signature *local, unsigned local_sampler_base,
   bool allow_opacity_micromaps, struct d3d12_shader_dxil_output *out)
{
   static const unsigned char no_hash[D3D12_DXIL_SHADER_HASH_BYTES] = {0};
   struct dxil_log_ctx logctx;
   struct dxil_remap remap;
   struct d3d12_dxil_local_root_plan plan;
   struct d3d12_root_signature_layout layout;
   struct d3d12_dxil_program program;
   dxil_spv_parsed_blob blob = NULL;
   dxil_spv_converter converter = NULL;
   dxil_spv_compiled_spirv compiled;
   struct lib_call lib;
   dxil_spv_shader_stage ray_stage;
   unsigned entry_index = 0;
   const char *export = mangled_name != NULL ? mangled_name : plain_name;
   const char *entry = NULL;
   const char *compiled_entry = NULL;
   const char *result = NULL;
   const char *reason;
   dxil_spv_result rc = DXIL_SPV_SUCCESS;
   const char *stage = "parse";
   int started = 0;
   char why[D3D12_SHADER_DXIL_REASON_MAX];

   memset(&compiled, 0, sizeof(compiled));
   memset(&logctx, 0, sizeof(logctx));
   memset(&remap, 0, sizeof(remap));
   memset(&plan, 0, sizeof(plan));
   memset(&layout, 0, sizeof(layout));
   memset(&program, 0, sizeof(program));
   if (record_options)
      recorded_options_n = 0;
   if (out == NULL) {
      d3d12_log_error("d3d12_shader_dxil_translate_export: parse failed: "
                      "dxil_spv_result=%d, hash=(none), reason=output=NULL",
                      (int)DXIL_SPV_ERROR_INVALID_ARGUMENT);
      return "output=NULL";
   }
   memset(out, 0, sizeof(*out));
   if (mangled_name == NULL && plain_name == NULL) {
      return fail_stage(out, NULL, "parse", DXIL_SPV_ERROR_INVALID_ARGUMENT,
                        "DXIL library: ExportNameMangled=NULL and "
                        "ExportNameUnmangled=NULL; a library export is "
                        "translated by its name",
                        NULL);
   }
   /* 库码流读法与另外几个入口相同，入口种类是库：计算与图形的码流在这里拒绝，
    * 不必先进翻译库。库码流没有运行时的 ShaderCodeHash（DXIL_LIBRARY 子对象
    * 只有码流指针），失败行的哈希写 16 个 0。 */
   if (library == NULL || size == 0) {
      snprintf(why, sizeof(why),
               "DXIL library: pDXILLibrary=%s, readable=%llu, export \"%s\"; "
               "the library stream starts at the DXIL program header",
               library == NULL ? "NULL" : "(not NULL)",
               (unsigned long long)size, export);
      return fail_stage(out, NULL, "parse", DXIL_SPV_ERROR_INVALID_ARGUMENT,
                        why, NULL);
   }
   reason = d3d12_dxil_program_read(library, size,
                                    D3D12_SHADER_DXIL_LIBRARY_KIND, no_hash,
                                    &program);
   if (reason != NULL) {
      snprintf(why, sizeof(why), "DXIL library: export \"%s\": %s", export,
               reason);
      return fail_stage(out, &program, "parse", DXIL_SPV_ERROR_INVALID_ARGUMENT,
                        why, NULL);
   }
   out->stage = program.kind;
   if (global != NULL) {
      d3d12_root_signature_get_layout(global, &layout);
      if (layout.push_constant_dwords > D3D12_RSIG_MAX_DWORDS) {
         snprintf(why, sizeof(why),
                  "DXIL library: export \"%s\": root signature "
                  "push_constant_dwords=%u exceeds %u", export,
                  layout.push_constant_dwords, D3D12_RSIG_MAX_DWORDS);
         return fail_stage(out, &program, "parse",
                           DXIL_SPV_ERROR_INVALID_ARGUMENT, why, NULL);
      }
   }
   /* 局部根参数的调用序列：计划要全局根签名核对寄存器重叠，没有全局根签名时
    * 由计划把原因写出来（生产路径上全局根签名缺省是空根签名，不为空）。 */
   if (local != NULL) {
      plan.capacity = d3d12_dxil_bindings_local_root_plan_capacity(local);
      if (plan.capacity > 0) {
         plan.items = calloc(plan.capacity, sizeof(*plan.items));
         if (plan.items == NULL) {
            snprintf(why, sizeof(why),
                     "DXIL library: export \"%s\": out of memory for %u local "
                     "root signature calls", export, plan.capacity);
            return fail_stage(out, &program, "local root signature",
                              DXIL_SPV_ERROR_OUT_OF_MEMORY, why, NULL);
         }
      }
      reason = d3d12_dxil_bindings_local_root_plan(local, global, &plan);
      if (reason != NULL) {
         snprintf(why, sizeof(why), "DXIL library: export \"%s\": %s", export,
                  reason);
         free(plan.items);
         return fail_stage(out, &program, "local root signature",
                           DXIL_SPV_ERROR_INVALID_ARGUMENT, why, NULL);
      }
   }

   dxil_spv_begin_thread_allocator_context();
   started = 1;
   dxil_spv_set_thread_log_callback(on_translator_log, &logctx);
   memset(&lib, 0, sizeof(lib));
   lib.blob = &blob;
   lib.converter = &converter;

   stage = "parse";
   lib.step = LIB_PARSE_DXIL;
   lib.data = program.bitcode;
   lib.size = program.bitcode_size;
   if (lib_call_guarded(&lib))
      goto lib_aborted;
   rc = lib.rc;
   if (rc != DXIL_SPV_SUCCESS)
      goto fail;

   /* 导出的名字：先按修饰名查、再按未修饰名查（翻译库的入口表对非重载的导出记
    * 函数名本身，对重载的记修饰名），查到的那一个名字用于后面设入口点。名字不在
    * 库里与阶段不是光追六种之一分开写原因：摘要里没有阶段（DDI 的
    * D3D12DDI_FUNCTION_SUMMARY_NODE_0054 只有名字、关联子对象与标志），阶段由
    * 翻译库按导出的着色器属性给出。 */
   stage = "stage";
   if (mangled_name != NULL &&
       dxil_spv_parsed_blob_get_entry_index_by_name(blob, mangled_name,
                                                    &entry_index) ==
          DXIL_SPV_SUCCESS)
      entry = mangled_name;
   else if (plain_name != NULL &&
            dxil_spv_parsed_blob_get_entry_index_by_name(blob, plain_name,
                                                         &entry_index) ==
               DXIL_SPV_SUCCESS)
      entry = plain_name;
   if (entry == NULL) {
      snprintf(logctx.text, sizeof(logctx.text),
               "DXIL library: no export named \"%s\" or \"%s\" in the library; "
               "an export is looked up by the mangled name first and by the "
               "plain name second, both as the function summary gives them",
               mangled_name != NULL ? mangled_name : "(null)",
               plain_name != NULL ? plain_name : "(null)");
      logctx.have = 1;
      rc = DXIL_SPV_ERROR_INVALID_ARGUMENT;
      goto fail;
   }
   ray_stage = dxil_spv_parsed_blob_get_shader_stage_for_entry(blob, entry);
   if (!is_ray_stage(ray_stage)) {
      snprintf(logctx.text, sizeof(logctx.text),
               "DXIL library: export \"%s\" is stage=%u (%s); a ray tracing "
               "state object holds ray generation, miss, any hit, closest hit, "
               "intersection and callable shaders only",
               entry, (unsigned)ray_stage,
               d3d12_dxil_bindings_stage_name((unsigned)ray_stage));
      logctx.have = 1;
      rc = DXIL_SPV_ERROR_INVALID_ARGUMENT;
      goto fail;
   }
   out->export_stage = (unsigned)ray_stage;

   stage = "convert";
   lib.step = LIB_CREATE;
   if (lib_call_guarded(&lib))
      goto lib_aborted;
   rc = lib.rc;
   if (rc != DXIL_SPV_SUCCESS)
      goto fail;

   /* 局部根参数先于选项与入口点交给翻译库：翻译库按它们把导出里的资源认成
    * 着色器记录里的项（局部描述符表与局部根描述符），次序错了会被当成全局资源。 */
   if (plan.count > 0) {
      if (!apply_local_root_plan(converter, &plan, why, sizeof(why))) {
         snprintf(logctx.text, sizeof(logctx.text),
                  "DXIL library: export \"%s\": %s", entry, why);
         logctx.have = 1;
         rc = DXIL_SPV_ERROR_INVALID_ARGUMENT;
         stage = "local root signature";
         goto fail;
      }
   }
   set_root_signature_options(converter, global, &layout);
   if (!add_common_options(converter, NULL, &logctx)) {
      stage = "convert";
      rc = DXIL_SPV_ERROR_UNSUPPORTED_FEATURE;
      goto fail;
   }
   if (!add_sbt_options(converter, &logctx)) {
      stage = "convert";
      rc = DXIL_SPV_ERROR_UNSUPPORTED_FEATURE;
      goto fail;
   }
   /* 不透明度微图一项按这条管线的管线配置设（清位时与不设相同，仍显式设置一项：
    * 翻译库缺省就是关，写出来让两处的取值在一处可见）。 */
   if (!add_opacity_micromap_option(converter, allow_opacity_micromaps, &logctx)) {
      stage = "convert";
      rc = DXIL_SPV_ERROR_UNSUPPORTED_FEATURE;
      goto fail;
   }
   dxil_spv_converter_set_entry_point(converter, entry);

   remap.rs = global;
   remap.local_rs = local;
   remap.local_sampler_base = local != NULL ? local_sampler_base : 0u;
   remap.stage = ray_stage;
   remap.log = &logctx;
   remap.out = out;
   dxil_spv_converter_set_srv_remapper(converter, remap_srv, &remap);
   dxil_spv_converter_set_sampler_remapper(converter, remap_sampler, &remap);
   dxil_spv_converter_set_uav_remapper(converter, remap_uav, &remap);
   dxil_spv_converter_set_cbv_remapper(converter, remap_cbv, &remap);
   /* 顶点输入回调与图形入口逐条相同（只回起始行）；光追阶段没有阶段输入，
    * 翻译库不读它。 */
   dxil_spv_converter_set_vertex_input_remapper(converter, remap_vertex_input,
                                                NULL);

   stage = "convert";
   lib.step = LIB_RUN;
   if (lib_call_guarded(&lib))
      goto lib_aborted;
   rc = lib.rc;
   if (rc != DXIL_SPV_SUCCESS)
      goto fail;

   rc = dxil_spv_converter_get_compiled_spirv(converter, &compiled);
   if (rc != DXIL_SPV_SUCCESS || compiled.data == NULL || compiled.size == 0 ||
       (compiled.size % 4) != 0) {
      stage = "get result";
      if (rc == DXIL_SPV_SUCCESS)
         rc = DXIL_SPV_ERROR_NO_DATA;
      if (!logctx.have) {
         snprintf(logctx.text, sizeof(logctx.text),
                  "DXIL library: export \"%s\": SPIR-V size=%u is empty or not a "
                  "multiple of 4", entry,
                  compiled.data == NULL ? 0u : (unsigned)compiled.size);
         logctx.have = 1;
      }
      goto fail;
   }
   out->spirv = dup_mem(compiled.data, compiled.size);
   if (out->spirv == NULL) {
      stage = "get result";
      rc = DXIL_SPV_ERROR_OUT_OF_MEMORY;
      if (!logctx.have) {
         snprintf(logctx.text, sizeof(logctx.text),
                  "DXIL library: export \"%s\": out of memory copying SPIR-V, "
                  "%u bytes", entry, (unsigned)compiled.size);
         logctx.have = 1;
      }
      goto fail;
   }
   out->spirv_size = compiled.size;
   rc = dxil_spv_converter_get_compiled_entry_point(converter, &compiled_entry);
   if (rc != DXIL_SPV_SUCCESS || compiled_entry == NULL) {
      stage = "get result";
      if (rc == DXIL_SPV_SUCCESS)
         rc = DXIL_SPV_ERROR_NO_DATA;
      if (!logctx.have) {
         snprintf(logctx.text, sizeof(logctx.text),
                  "DXIL library: export \"%s\": the translation library returned "
                  "no entry point name", entry);
         logctx.have = 1;
      }
      goto fail;
   }
   out->entry_point = dup_str(compiled_entry);
   if (out->entry_point == NULL) {
      stage = "get result";
      rc = DXIL_SPV_ERROR_OUT_OF_MEMORY;
      if (!logctx.have) {
         snprintf(logctx.text, sizeof(logctx.text),
                  "DXIL library: export \"%s\": out of memory copying the entry "
                  "point name", entry);
         logctx.have = 1;
      }
      goto fail;
   }
   goto cleanup;

fail:
   d3d12_shader_dxil_output_free(out);
   out->export_stage = 0;
   out->srv = out->uav = out->cbv = out->sampler = out->uav_counter = 0;
   result = fail_stage(out, &program, stage, rc,
                       logctx.have ? logctx.text : NULL, &logctx);
   goto cleanup;

lib_aborted:
   /* 与另外几个入口相同：库内断言失败时库对象停在中途，不再释放，进程继续。 */
   converter = NULL;
   blob = NULL;
   rc = DXIL_SPV_ERROR_GENERIC;
   snprintf(why, sizeof(why),
            "DXIL library: export \"%s\": the translation library aborted in %s "
            "(an assertion inside the library failed; its text is on standard "
            "error), the shader is rejected, the parsed blob and converter "
            "objects are leaked and the process continues%s%s",
            entry != NULL ? entry : export, stage,
            logctx.have ? "; first library error: " : "",
            logctx.have ? logctx.text : "");
   snprintf(logctx.text, sizeof(logctx.text), "%s", why);
   logctx.have = 1;
   goto fail;

cleanup:
   free(plan.items);
   if (converter != NULL)
      dxil_spv_converter_free(converter);
   if (blob != NULL)
      dxil_spv_parsed_blob_free(blob);
   if (started) {
      dxil_spv_set_thread_log_callback(NULL, NULL);
      dxil_spv_end_thread_allocator_context();
   }
   free(remap.counted);
   return result;
}

const char *
d3d12_shader_dxil_translate(const struct d3d12_dxil_program *program,
                            const struct d3d12_root_signature *root_signature,
                            struct d3d12_shader_dxil_output *out)
{
   return translate_impl(program, NULL, root_signature, 0, NULL, false, 0,
                         D3D12_SHADER_DXIL_PATCH_OFFSET_NONE, NULL, NULL, out);
}

const char *
d3d12_shader_dxil_translate_caps(const struct d3d12_dxil_program *program,
                                 const struct d3d12_root_signature *root_signature,
                                 const struct d3d12_shader_caps *caps,
                                 struct d3d12_shader_dxil_output *out)
{
   return translate_impl(program, NULL, root_signature, 0, caps, false, 0,
                         D3D12_SHADER_DXIL_PATCH_OFFSET_NONE, NULL, NULL, out);
}

const char *
d3d12_shader_dxil_translate_dxbc(const struct d3d12_dxil_program *program,
                                 const struct d3d12_shader_info *info,
                                 const struct d3d12_root_signature *root_signature,
                                 struct d3d12_shader_dxil_output *out)
{
   return translate_impl(program, info, root_signature, 0, NULL, false, 0,
                         D3D12_SHADER_DXIL_PATCH_OFFSET_NONE, NULL, NULL, out);
}

const char *
d3d12_shader_dxil_translate_gfx(const struct d3d12_dxil_program *program,
                                const struct d3d12_root_signature *root_signature,
                                bool dual_source_blending,
                                unsigned sample_count,
                                struct d3d12_shader_dxil_output *out)
{
   return translate_impl(program, NULL, root_signature, 1, NULL,
                         dual_source_blending, sample_count,
                         D3D12_SHADER_DXIL_PATCH_OFFSET_NONE, NULL, NULL, out);
}

const char *
d3d12_shader_dxil_translate_gfx_caps(
   const struct d3d12_dxil_program *program,
   const struct d3d12_root_signature *root_signature,
   const struct d3d12_shader_caps *caps, bool dual_source_blending,
   unsigned sample_count, const struct d3d12_shader_dxil_view_instancing *vi,
   struct d3d12_shader_dxil_output *out)
{
   return translate_impl(program, NULL, root_signature, 1, caps,
                         dual_source_blending, sample_count,
                         D3D12_SHADER_DXIL_PATCH_OFFSET_NONE, NULL, vi, out);
}

const char *
d3d12_shader_dxil_translate_gfx_patch(
   const struct d3d12_dxil_program *program,
   const struct d3d12_root_signature *root_signature,
   bool dual_source_blending, unsigned sample_count,
   unsigned patch_location_offset_in,
   unsigned *patch_location_offset_out,
   struct d3d12_shader_dxil_output *out)
{
   return translate_impl(program, NULL, root_signature, 1, NULL,
                         dual_source_blending, sample_count,
                         patch_location_offset_in, patch_location_offset_out,
                         NULL, out);
}

const char *
d3d12_shader_dxil_translate_gfx_caps_patch(
   const struct d3d12_dxil_program *program,
   const struct d3d12_root_signature *root_signature,
   const struct d3d12_shader_caps *caps,
   bool dual_source_blending, unsigned sample_count,
   unsigned patch_location_offset_in,
   unsigned *patch_location_offset_out,
   const struct d3d12_shader_dxil_view_instancing *vi,
   struct d3d12_shader_dxil_output *out)
{
   return translate_impl(program, NULL, root_signature, 1, caps,
                         dual_source_blending, sample_count,
                         patch_location_offset_in, patch_location_offset_out,
                         vi, out);
}

const char *
d3d12_shader_dxil_translate_dxbc_gfx(
   const struct d3d12_dxil_program *program,
   const struct d3d12_shader_info *info,
   const struct d3d12_root_signature *root_signature,
   bool dual_source_blending, unsigned sample_count,
   struct d3d12_shader_dxil_output *out)
{
   return translate_impl(program, info, root_signature, 1, NULL,
                         dual_source_blending, sample_count,
                         D3D12_SHADER_DXIL_PATCH_OFFSET_NONE, NULL, NULL, out);
}

const char *
d3d12_shader_dxil_translate_dxbc_gfx_patch(
   const struct d3d12_dxil_program *program,
   const struct d3d12_shader_info *info,
   const struct d3d12_root_signature *root_signature,
   bool dual_source_blending, unsigned sample_count,
   unsigned patch_location_offset_in,
   unsigned *patch_location_offset_out,
   struct d3d12_shader_dxil_output *out)
{
   /* DXBC 的带补丁位置偏移入口（D12-GTS-TESS）：与 DXIL 的带 patch 入口共用
    * translate_impl，info 是合成容器要的三组签名条目；DXBC 一路不带着色器
    * 能力，与不带 caps 的 DXIL 入口相同。 */
   return translate_impl(program, info, root_signature, 1, NULL,
                         dual_source_blending, sample_count,
                         patch_location_offset_in, patch_location_offset_out,
                         NULL, out);
}
