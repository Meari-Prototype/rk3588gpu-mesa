/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 光追管线按驱动次序编探针 vkray 光追管线组真实 SPIR-V 的主机单测。
 *
 * 输入：tests/rt_spv/ 下的十份着色器，与 rk3588gpu-win 仓库的 mesa/tests/vkray/ 里探针用的
 * *_spv.h 逐字节相同（光线生成、两个未命中、HG0 的两种最近命中、HG1 的任意命中与
 * 最近命中、HG2 的相交与最近命中、可调用）。另有 -ser 组的 ser.rgen 与 -omm 组的五份：
 * omm 的四份光追阶段用于本测的 omm 管线，光线查询的一份 omm_rq.comp 与 vkray 的同一份
 * 码流，本测不执行它（光线查询与光追管线共用遍历的同一份代码）。另有 cts_call 的两份
 * rt_cts_call.*：开发板 CTS 的 dEQP-VK.ray_query.builtin.*.call.* 照原样（光线生成只用
 * executeCallableEXT 调可调用阶段，可调用阶段里做一条光线查询）。调度变量
 * rt.dispatch 的类型不对时，这一例在预处理里报 nir_opt_dead_cf 读常量布尔值的断言。
 * 另有一份 rec_tail_chit.rchit：rec_chit 的同一条递归光线，只把 traceRayEXT 放到
 * main() 的最后一条语句，用来在解释器上跑"尾调用点"（调用之后没有代码，恢复段只剩弹
 * 帧，由调度循环的抽干相在被调者返回的同一趟里接上）那一族。再有一份
 * rec_ho_chit.rchit：同一条递归光线改用命中对象的两条调用（同一载荷、紧邻），驱动把
 * 它们融合成一条普通 trace_ray，用来在解释器上把融合那一路跑满深度 15。
 * 手写的 NIR 单测
 * （panvk_nir_rt_pipeline_test、panvk_nir_rt_calls_test）不经过 SPIR-V 转换与驱动的
 * 预处理，阶段里没有 phi；真实着色器经预处理后是带 phi 的 SSA，切分在调用点插入
 * halt 之后，合并块里会留下只剩一个来源的 phi。本测按驱动的次序把真实着色器走一遍，
 * 内联前降返回的前提（不留单来源的 phi）不满足时，nir_lower_returns.c 的断言在这里
 * 复现。
 *
 * 步骤，每一步都调驱动或运行时自己的函数：
 *   1. 离线设备（panvk_offline.h）上调驱动的 vkCreateRayTracingPipelinesKHR 入口，
 *      带 VK_PIPELINE_CREATE_LIBRARY_BIT_KHR：驱动只做到各阶段的 NIR（SPIR-V 转
 *      NIR、预处理、显式布局、载荷与命中属性换成基址加偏移、系统值移到入口）与组表，
 *      不编译。离线设备不能上传着色器，非库管线的创建在上传那一步走不通；
 *   2. 按驱动建非库管线的次序（panvk_vX_rt_pipeline.c 的 panvk_rt_pipeline_create）
 *      用库管线的阶段表与组表生成整条管线的计算着色器：遍历阶段里不能有 trace_ray、
 *      选路径，单体路径 panvk_nir_rt_build_monolithic，循环调度路径
 *      panvk_nir_rt_calls_split 加 panvk_nir_rt_calls_build_loop；
 *   3. 驱动的预处理（preprocess_nir）；
 *   4. 用主机上的 NIR 解释器（panvk_nir_exec.h）执行预处理之后的着色器：场景按本驱动
 *      的 BVH 格式搭出 vkray 光追管线组的同一场景，着色器表、派发表与记录缓冲照 vkray
 *      填，逐遍运行 vkray 的光线遍（full 与 library 运行 A～J 九遍，flat 运行 flat_A），
 *      核对整数校验和、各遍没有保持预填值的记录、A 遍几条代表记录，以及暂存区访问
 *      都落在着色器声明的大小之内（预处理把暂存区按编译器的布局重排，声明之外的
 *      访问在硬件上没有存储）。循环调度路径另打印各组的栈大小、缺省栈大小与编进
 *      着色器的栈容量，即开发板上 rtp_stack 读回的值；
 *   5. 经 compile_shader_variants 编出 v10 二进制（与 compile_generated_compute 编计算
 *      着色器的参数相同，只差上传）。描述符集布局照 vkray：0 号加速结构，1 号存储
 *      缓冲。
 *
 * 三份管线与 vkray 的三种建法一一对应：
 *   - full：九个阶段、七个组、递归深度 2（rtp_A～rtp_J、rtp_partial、rtp_stride、
 *     两种间接派发与 rtp_stack 用的管线）；有可调用阶段，走循环调度路径；
 *   - flat：八个阶段、六个组、递归深度 1（rtp_flat_A）；走单体路径；
 *   - library：库 1（光线生成与两个未命中）与库 2（三个命中组与可调用）按驱动链接
 *     的次序接成一条管线（rtp_library）：阶段接在后面，组的下标按库的阶段起点换算
 *     （panvk_rt_group_rebase），句柄沿用；走循环调度路径。
 *
 * 判：每份 SPIR-V 都转成通过校验的阶段 NIR；三份管线的路径与 vkray 的期望一致；
 * 生成、预处理之后都通过 nir_validate_shader，没有残留的光追指令；解释执行的每一遍
 * 校验和与 vkray 的期望相同、没有越界的暂存区访问；编出非空的二进制。
 *
 * 用法：panvk_rt_spv_test [full|flat|library|unnamed|cts_call|…]。不给参数时全部运行；
 * 给一个
 * 名字时只运行那一份，复现断言时据此认出是哪一份管线。每步之前打一行 "step ..." 并
 * 刷新输出，进程在断言里中止时，最后一行就是出事的那一步。
 *
 * 只编 PAN_ARCH=10 一份，只在 x64 host 运行。
 */
// 文档：D12-ADV-RT

#include "genxml/gen_macros.h"

#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
/* mesa 的 nir_builder.h 有一处缩进告警，与本测无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop

#include "util/macros.h"

#include "bvh/pan_bvh.h"
#include "bvh/pan_omm.h"
#include "panvk_entrypoints.h"
#include "panvk_nir_exec.h"
#include "panvk_nir_rt.h"
#include "panvk_nir_rt_calls.h"
#include "panvk_nir_rt_pipeline.h"
#include "panvk_offline.h"
#include "panvk_rt_groups.h"
#include "panvk_rt_launch.h"
#include "panvk_rt_pipeline.h"
#include "panvk_rt_stack.h"
#include "panvk_rt_tuning.h"
#include "panvk_shader.h"
#include "panvk_tls_layout.h"

#include "vk_common_entrypoints.h"
#include "vk_descriptor_set_layout.h"
#include "vk_util.h"

#include "rt_spv/rt_cts_call_rcall_spv.h"
#include "rt_spv/rt_cts_call_rgen_spv.h"
#include "rt_spv/rt_large_array_rgen_spv.h"
#include "rt_spv/rt_rqt_call_spv.h"
#include "rt_spv/rt_unnamed_payload_chit_spv.h"
#include "rt_spv/rt_unnamed_rq_call_spv.h"
#include "rt_spv/omm_rahit_spv.h"
#include "rt_spv/omm_rchit_spv.h"
#include "rt_spv/omm_rgen_spv.h"
#include "rt_spv/omm_rmiss_spv.h"
#include "rt_spv/rtp_call_rcall_spv.h"
#include "rt_spv/rtp_hg0_flat_rchit_spv.h"
#include "rt_spv/rtp_hg0_rchit_spv.h"
#include "rt_spv/rtp_hg1_rahit_spv.h"
#include "rt_spv/rtp_hg1_rchit_spv.h"
#include "rt_spv/rtp_hg2_rchit_spv.h"
#include "rt_spv/rtp_hg2_rint_spv.h"
#include "rt_spv/rtp_miss0_rmiss_spv.h"
#include "rt_spv/rtp_miss1_rmiss_spv.h"
#include "rt_spv/rtp_rgen_spv.h"
#include "rt_spv/rec_chit_rchit_spv.h"
#include "rt_spv/rec_tail_chit_rchit_spv.h"
#include "rt_spv/rec_ho_chit_rchit_spv.h"
#include "rt_spv/ser_chit_rchit_spv.h"
#include "rt_spv/ser_rgen_spv.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 每步打一行再运行：断言复现时最后一行就是出事的一步 */
#define STEP(...)                                                              \
   do {                                                                        \
      printf("step ");                                                         \
      printf(__VA_ARGS__);                                                     \
      printf("\n");                                                            \
      fflush(stdout);                                                          \
   } while (0)

static struct panvk_offline *offline;

/* ===== 输入 ===== */

struct test_spv {
   const char *name;
   const uint32_t *words;
   uint32_t word_count;
   VkShaderStageFlagBits stage;
};

static const struct test_spv spv_rgen = {
   "rtp.rgen", rtp_rgen_spv, RTP_RGEN_SPV_WORDS, VK_SHADER_STAGE_RAYGEN_BIT_KHR};
static const struct test_spv spv_miss0 = {"rtp_miss0.rmiss", rtp_miss0_rmiss_spv,
                                          RTP_MISS0_RMISS_SPV_WORDS,
                                          VK_SHADER_STAGE_MISS_BIT_KHR};
static const struct test_spv spv_miss1 = {"rtp_miss1.rmiss", rtp_miss1_rmiss_spv,
                                          RTP_MISS1_RMISS_SPV_WORDS,
                                          VK_SHADER_STAGE_MISS_BIT_KHR};
static const struct test_spv spv_hg0 = {"rtp_hg0.rchit", rtp_hg0_rchit_spv,
                                        RTP_HG0_RCHIT_SPV_WORDS,
                                        VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR};
static const struct test_spv spv_hg0_flat = {
   "rtp_hg0_flat.rchit", rtp_hg0_flat_rchit_spv, RTP_HG0_FLAT_RCHIT_SPV_WORDS,
   VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR};
static const struct test_spv spv_hg1_ahit = {"rtp_hg1.rahit", rtp_hg1_rahit_spv,
                                             RTP_HG1_RAHIT_SPV_WORDS,
                                             VK_SHADER_STAGE_ANY_HIT_BIT_KHR};
static const struct test_spv spv_hg1_chit = {"rtp_hg1.rchit", rtp_hg1_rchit_spv,
                                             RTP_HG1_RCHIT_SPV_WORDS,
                                             VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR};
static const struct test_spv spv_hg2_isec = {"rtp_hg2.rint", rtp_hg2_rint_spv,
                                             RTP_HG2_RINT_SPV_WORDS,
                                             VK_SHADER_STAGE_INTERSECTION_BIT_KHR};
static const struct test_spv spv_hg2_chit = {"rtp_hg2.rchit", rtp_hg2_rchit_spv,
                                             RTP_HG2_RCHIT_SPV_WORDS,
                                             VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR};
static const struct test_spv spv_call = {"rtp_call.rcall", rtp_call_rcall_spv,
                                         RTP_CALL_RCALL_SPV_WORDS,
                                         VK_SHADER_STAGE_CALLABLE_BIT_KHR};
static const struct test_spv spv_unnamed_rq_call = {
   "rt_unnamed_rq_call.rcall", rt_unnamed_rq_call_spv,
   RT_UNNAMED_RQ_CALL_SPV_WORDS, VK_SHADER_STAGE_CALLABLE_BIT_KHR};
static const struct test_spv spv_unnamed_payload_chit = {
   "rt_unnamed_payload_chit.rchit", rt_unnamed_payload_chit_spv,
   RT_UNNAMED_PAYLOAD_CHIT_SPV_WORDS, VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR};
static const struct test_spv spv_large_array_rgen = {
   "rt_large_array_rgen.rgen", rt_large_array_rgen_spv,
   RT_LARGE_ARRAY_RGEN_SPV_WORDS, VK_SHADER_STAGE_RAYGEN_BIT_KHR};
static const struct test_spv spv_rqt_call = {
   "rt_rqt_call.rcall", rt_rqt_call_spv, RT_RQT_CALL_SPV_WORDS,
   VK_SHADER_STAGE_CALLABLE_BIT_KHR};
static const struct test_spv spv_cts_call_rgen = {
   "rt_cts_call.rgen", rt_cts_call_rgen_spv, RT_CTS_CALL_RGEN_SPV_WORDS,
   VK_SHADER_STAGE_RAYGEN_BIT_KHR};
static const struct test_spv spv_cts_call = {
   "rt_cts_call.rcall", rt_cts_call_rcall_spv, RT_CTS_CALL_RCALL_SPV_WORDS,
   VK_SHADER_STAGE_CALLABLE_BIT_KHR};
static const struct test_spv spv_ser_rgen = {
   "ser.rgen", ser_rgen_spv, SER_RGEN_SPV_WORDS, VK_SHADER_STAGE_RAYGEN_BIT_KHR};
static const struct test_spv spv_ser_chit = {
   "ser_chit.rchit", ser_chit_rchit_spv, SER_CHIT_RCHIT_SPV_WORDS,
   VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR};
/* rec_chit：CTS recursiveTraces_* 的 chitN 真形状。ser_chit 的再发光线只在载荷深度
 * 为 0 时发一次（整条管线最深两层），量不出深度 15 的栈；这一份每层都再发一条与
 * 进来的那一条相同的光线（同起点、同方向），载荷里的层号到 15 停，于是同一份代码
 * 真的被调用 15 层，深度 15 的栈容量在解释器里跑到过。层号同时写在载荷第 8 个记录字
 * 里，解释器据此核对最深一层确实跑过。
 *
 * 源码是 GLSL 460（GL_EXT_ray_tracing），用 glslangValidator -V --target-env
 * vulkan1.3 -S rchit 汇编；.spvasm 与 .spv 见 rt_spv/rec_chit_rchit.spvasm，
 * 头文件由 spv2h.py 生成（记下的 sha256 是 .spv 的）。 */
static const struct test_spv spv_rec_chit = {
   "rec_chit.rchit", rec_chit_rchit_spv, REC_CHIT_RCHIT_SPV_WORDS,
   VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR};
/* rec_tail_chit：尾调用点用的最近命中。与 rec_chit 相同的一条递归光线，区别只在
 * traceRayEXT 之后到 main() 结束没有任何语句，切分给出的恢复段因此只剩弹帧——调度
 * 循环抽干相（在被调者返回的同一趟里接上调用方的恢复段）的输入形状。源码是 GLSL
 * 460，用 glslangValidator -V --target-env vulkan1.3 -S rchit 汇编；.spvasm 与 .spv
 * 见 rt_spv/rec_tail_chit_rchit.spvasm，头文件由 spv2h.py 生成。 */
static const struct test_spv spv_rec_tail_chit = {
   "rec_tail_chit.rchit", rec_tail_chit_rchit_spv,
   REC_TAIL_CHIT_RCHIT_SPV_WORDS, VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR};
/* rec_ho_chit：与 rec_chit 同一条递归光线，只把 traceRayEXT 换成命中对象的两条
 * （hitObjectTraceRayEXT + hitObjectExecuteShaderEXT，交同一个载荷、中间没有别的
 * 读）。驱动把这两条紧邻、对象别处不用的调用融合成一条普通 trace_ray（见
 * panvk_nir_rt_calls.c 的 panvk_rt_calls_fuse_hit_object_calls），这一族因此是融合
 * 那一路在主机解释器上跑满深度 15 的输入形状：若融合不等价（分层、载荷、命中属性
 * 任一处错位），栈高水位、趟数或记录都会在 exec_run_rec_deep 里报红。
 *
 * .spvasm 由 rec_chit_rchit.spvasm 逐条改写而来（加 ShaderInvocationReorderEXT 的
 * 能力与扩展、Private 的 HitObjectEXT 变量，替换那一条 traceRayEXT），用 spirv-as
 * --target-env spv1.6 汇编、spirv-val 校验，头文件由 spv2h.py 生成。 */
static const struct test_spv spv_rec_ho_chit = {
   "rec_ho_chit.rchit", rec_ho_chit_rchit_spv, REC_HO_CHIT_RCHIT_SPV_WORDS,
   VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR};

/* bin_tree：满二叉树递归续跑夹具（深度 8，每个节点发 2 条光线）。由下面两份 GLSL
 * 经 glslc --target-env=vulkan1.3 -O 编译、spirv-val --target-env vulkan1.3 校验：
 *
 * bin_tree_rgen.rgen：
 *   #version 460
 *   #extension GL_EXT_ray_tracing : require
 *   struct Payload { uint rec[8]; uint depth; };
 *   layout(location = 0) rayPayloadEXT Payload payload;
 *   layout(set = 0, binding = 0) uniform accelerationStructureEXT g_tlas;
 *   layout(set = 0, binding = 1, std430) buffer Records { uint rec[]; } g_record;
 *   layout(push_constant) uniform Params { float tmax; uint mask; uint flags; } pc;
 *   void main() { ... origin ...; payload.depth = 0; traceRayEXT(...);
 *      payload.depth = 0; traceRayEXT(...); ... write payload.rec to g_record ... }
 *
 * bin_tree_chit.rchit：
 *   #version 460
 *   #extension GL_EXT_ray_tracing : require
 *   struct Payload { uint rec[8]; uint depth; };
 *   layout(location = 0) rayPayloadInEXT Payload payload;
 *   layout(set = 0, binding = 0) uniform accelerationStructureEXT g_tlas;
 *   void main() { incoming = payload.depth; level = incoming + 1;
 *      payload.rec[0] = 1; payload.rec[1] += 1; ... payload.rec[7] = max(..., level);
 *      if (incoming < 7) { payload.depth = level; traceRayEXT(...);
 *         payload.depth = level; traceRayEXT(...); } }
 *
 * 与 rec_chit 同一份场景/记录协议；这里把完整码流内嵌在测试本文件里，避免为白名单
 * 之外新增 rt_spv 目录下的头文件。 */
#define BIN_TREE_RGEN_SPV_WORDS 501u
static const uint32_t bin_tree_rgen_spv[BIN_TREE_RGEN_SPV_WORDS] = {
   0x07230203u, 0x00010600u, 0x000d000bu, 0x00000079u, 0x00000000u, 0x00020011u, 0x0000117fu, 0x0006000au,
   0x5f565053u, 0x5f52484bu, 0x5f796172u, 0x63617274u, 0x00676e69u, 0x0006000bu, 0x00000001u, 0x4c534c47u,
   0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x000a000fu, 0x000014c1u,
   0x00000004u, 0x6e69616du, 0x00000000u, 0x0000000bu, 0x00000031u, 0x0000003fu, 0x00000043u, 0x0000006cu,
   0x00040047u, 0x0000000bu, 0x0000000bu, 0x000014c7u, 0x00040047u, 0x0000003fu, 0x00000021u, 0x00000000u,
   0x00040047u, 0x0000003fu, 0x00000022u, 0x00000000u, 0x00030047u, 0x00000041u, 0x00000002u, 0x00050048u,
   0x00000041u, 0x00000000u, 0x00000023u, 0x00000000u, 0x00050048u, 0x00000041u, 0x00000001u, 0x00000023u,
   0x00000004u, 0x00050048u, 0x00000041u, 0x00000002u, 0x00000023u, 0x00000008u, 0x00040047u, 0x00000069u,
   0x00000006u, 0x00000004u, 0x00030047u, 0x0000006au, 0x00000002u, 0x00050048u, 0x0000006au, 0x00000000u,
   0x00000023u, 0x00000000u, 0x00040047u, 0x0000006cu, 0x00000021u, 0x00000001u, 0x00040047u, 0x0000006cu,
   0x00000022u, 0x00000000u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00040015u,
   0x00000006u, 0x00000020u, 0x00000000u, 0x00040017u, 0x00000009u, 0x00000006u, 0x00000003u, 0x00040020u,
   0x0000000au, 0x00000001u, 0x00000009u, 0x0004003bu, 0x0000000au, 0x0000000bu, 0x00000001u, 0x0004002bu,
   0x00000006u, 0x0000000cu, 0x00000000u, 0x00040020u, 0x0000000du, 0x00000001u, 0x00000006u, 0x0004002bu,
   0x00000006u, 0x00000011u, 0x00000001u, 0x00030016u, 0x00000014u, 0x00000020u, 0x00040017u, 0x00000015u,
   0x00000014u, 0x00000003u, 0x0004002bu, 0x00000014u, 0x0000001au, 0x3e99999au, 0x0004002bu, 0x00000014u,
   0x0000001cu, 0x3e800000u, 0x0004002bu, 0x00000014u, 0x00000022u, 0x00000000u, 0x0004002bu, 0x00000006u,
   0x0000002bu, 0x00000008u, 0x00020014u, 0x0000002cu, 0x0004001cu, 0x0000002eu, 0x00000006u, 0x0000002bu,
   0x0004001eu, 0x0000002fu, 0x0000002eu, 0x00000006u, 0x00040020u, 0x00000030u, 0x000014dau, 0x0000002fu,
   0x0004003bu, 0x00000030u, 0x00000031u, 0x000014dau, 0x00040015u, 0x00000032u, 0x00000020u, 0x00000001u,
   0x0004002bu, 0x00000032u, 0x00000033u, 0x00000000u, 0x00040020u, 0x00000035u, 0x000014dau, 0x00000006u,
   0x0004002bu, 0x00000032u, 0x00000038u, 0x00000001u, 0x0004002bu, 0x00000006u, 0x0000003au, 0xffffffffu,
   0x000214ddu, 0x0000003du, 0x00040020u, 0x0000003eu, 0x00000000u, 0x0000003du, 0x0004003bu, 0x0000003eu,
   0x0000003fu, 0x00000000u, 0x0005001eu, 0x00000041u, 0x00000014u, 0x00000006u, 0x00000006u, 0x00040020u,
   0x00000042u, 0x00000009u, 0x00000041u, 0x0004003bu, 0x00000042u, 0x00000043u, 0x00000009u, 0x0004002bu,
   0x00000032u, 0x00000044u, 0x00000002u, 0x00040020u, 0x00000045u, 0x00000009u, 0x00000006u, 0x0004002bu,
   0x00000014u, 0x0000004bu, 0x3a83126fu, 0x0004002bu, 0x00000014u, 0x0000004cu, 0x3f800000u, 0x0006002cu,
   0x00000015u, 0x0000004du, 0x00000022u, 0x00000022u, 0x0000004cu, 0x00040020u, 0x0000004eu, 0x00000009u,
   0x00000014u, 0x0004002bu, 0x00000006u, 0x0000005cu, 0x00000010u, 0x0003001du, 0x00000069u, 0x00000006u,
   0x0003001eu, 0x0000006au, 0x00000069u, 0x00040020u, 0x0000006bu, 0x0000000cu, 0x0000006au, 0x0004003bu,
   0x0000006bu, 0x0000006cu, 0x0000000cu, 0x00040020u, 0x00000073u, 0x0000000cu, 0x00000006u, 0x00050036u,
   0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x00050041u, 0x0000000du,
   0x0000000eu, 0x0000000bu, 0x0000000cu, 0x0004003du, 0x00000006u, 0x0000000fu, 0x0000000eu, 0x00050041u,
   0x0000000du, 0x00000012u, 0x0000000bu, 0x00000011u, 0x0004003du, 0x00000006u, 0x00000013u, 0x00000012u,
   0x00040070u, 0x00000014u, 0x00000019u, 0x0000000fu, 0x00050081u, 0x00000014u, 0x0000001bu, 0x00000019u,
   0x0000001au, 0x00050085u, 0x00000014u, 0x0000001du, 0x0000001bu, 0x0000001cu, 0x00040070u, 0x00000014u,
   0x0000001fu, 0x00000013u, 0x00050081u, 0x00000014u, 0x00000020u, 0x0000001fu, 0x0000001au, 0x00050085u,
   0x00000014u, 0x00000021u, 0x00000020u, 0x0000001cu, 0x00060050u, 0x00000015u, 0x00000023u, 0x0000001du,
   0x00000021u, 0x00000022u, 0x000200f9u, 0x00000025u, 0x000200f8u, 0x00000025u, 0x000700f5u, 0x00000006u,
   0x00000077u, 0x0000000cu, 0x00000005u, 0x00000039u, 0x00000026u, 0x000500b0u, 0x0000002cu, 0x0000002du,
   0x00000077u, 0x0000002bu, 0x000400f6u, 0x00000027u, 0x00000026u, 0x00000000u, 0x000400fau, 0x0000002du,
   0x00000026u, 0x00000027u, 0x000200f8u, 0x00000026u, 0x00060041u, 0x00000035u, 0x00000036u, 0x00000031u,
   0x00000033u, 0x00000077u, 0x0003003eu, 0x00000036u, 0x0000000cu, 0x00050080u, 0x00000006u, 0x00000039u,
   0x00000077u, 0x00000038u, 0x000200f9u, 0x00000025u, 0x000200f8u, 0x00000027u, 0x00060041u, 0x00000035u,
   0x0000003bu, 0x00000031u, 0x00000033u, 0x00000033u, 0x0003003eu, 0x0000003bu, 0x0000003au, 0x00050041u,
   0x00000035u, 0x0000003cu, 0x00000031u, 0x00000038u, 0x0003003eu, 0x0000003cu, 0x0000000cu, 0x0004003du,
   0x0000003du, 0x00000040u, 0x0000003fu, 0x00050041u, 0x00000045u, 0x00000046u, 0x00000043u, 0x00000044u,
   0x0004003du, 0x00000006u, 0x00000047u, 0x00000046u, 0x00050041u, 0x00000045u, 0x00000048u, 0x00000043u,
   0x00000038u, 0x0004003du, 0x00000006u, 0x00000049u, 0x00000048u, 0x00050041u, 0x0000004eu, 0x0000004fu,
   0x00000043u, 0x00000033u, 0x0004003du, 0x00000014u, 0x00000050u, 0x0000004fu, 0x000c115du, 0x00000040u,
   0x00000047u, 0x00000049u, 0x0000000cu, 0x00000011u, 0x0000000cu, 0x00000023u, 0x0000004bu, 0x0000004du,
   0x00000050u, 0x00000031u, 0x0003003eu, 0x0000003cu, 0x0000000cu, 0x000c115du, 0x00000040u, 0x00000047u,
   0x00000049u, 0x0000000cu, 0x00000011u, 0x0000000cu, 0x00000023u, 0x0000004bu, 0x0000004du, 0x00000050u,
   0x00000031u, 0x00050084u, 0x00000006u, 0x0000005du, 0x00000013u, 0x0000005cu, 0x00050080u, 0x00000006u,
   0x0000005fu, 0x0000005du, 0x0000000fu, 0x00050084u, 0x00000006u, 0x00000060u, 0x0000005fu, 0x0000002bu,
   0x000200f9u, 0x00000062u, 0x000200f8u, 0x00000062u, 0x000700f5u, 0x00000006u, 0x00000078u, 0x0000000cu,
   0x00000027u, 0x00000076u, 0x00000063u, 0x000500b0u, 0x0000002cu, 0x00000068u, 0x00000078u, 0x0000002bu,
   0x000400f6u, 0x00000064u, 0x00000063u, 0x00000000u, 0x000400fau, 0x00000068u, 0x00000063u, 0x00000064u,
   0x000200f8u, 0x00000063u, 0x00050080u, 0x00000006u, 0x0000006fu, 0x00000060u, 0x00000078u, 0x00060041u,
   0x00000035u, 0x00000071u, 0x00000031u, 0x00000033u, 0x00000078u, 0x0004003du, 0x00000006u, 0x00000072u,
   0x00000071u, 0x00060041u, 0x00000073u, 0x00000074u, 0x0000006cu, 0x00000033u, 0x0000006fu, 0x0003003eu,
   0x00000074u, 0x00000072u, 0x00050080u, 0x00000006u, 0x00000076u, 0x00000078u, 0x00000038u, 0x000200f9u,
   0x00000062u, 0x000200f8u, 0x00000064u, 0x000100fdu, 0x00010038u,
};

#define BIN_TREE_CHIT_SPV_WORDS 439u
static const uint32_t bin_tree_chit_spv[BIN_TREE_CHIT_SPV_WORDS] = {
   0x07230203u, 0x00010600u, 0x000d000bu, 0x00000055u, 0x00000000u, 0x00020011u, 0x0000117fu, 0x0006000au,
   0x5f565053u, 0x5f52484bu, 0x5f796172u, 0x63617274u, 0x00676e69u, 0x0006000bu, 0x00000001u, 0x4c534c47u,
   0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x000e000fu, 0x000014c4u,
   0x00000004u, 0x6e69616du, 0x00000000u, 0x0000000du, 0x0000001fu, 0x00000024u, 0x00000029u, 0x0000002eu,
   0x00000035u, 0x00000049u, 0x0000004fu, 0x00000052u, 0x00040047u, 0x0000001fu, 0x0000000bu, 0x000014cfu,
   0x00040047u, 0x00000024u, 0x0000000bu, 0x00000006u, 0x00040047u, 0x00000029u, 0x0000000bu, 0x00000007u,
   0x00040047u, 0x0000002eu, 0x0000000bu, 0x000014e8u, 0x00040047u, 0x00000035u, 0x0000000bu, 0x000014ceu,
   0x00040047u, 0x00000049u, 0x00000021u, 0x00000000u, 0x00040047u, 0x00000049u, 0x00000022u, 0x00000000u,
   0x00040047u, 0x0000004fu, 0x0000000bu, 0x000014c9u, 0x00040047u, 0x00000052u, 0x0000000bu, 0x000014cau,
   0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00040015u, 0x00000006u, 0x00000020u,
   0x00000000u, 0x0004002bu, 0x00000006u, 0x00000009u, 0x00000008u, 0x0004001cu, 0x0000000au, 0x00000006u,
   0x00000009u, 0x0004001eu, 0x0000000bu, 0x0000000au, 0x00000006u, 0x00040020u, 0x0000000cu, 0x000014deu,
   0x0000000bu, 0x0004003bu, 0x0000000cu, 0x0000000du, 0x000014deu, 0x00040015u, 0x0000000eu, 0x00000020u,
   0x00000001u, 0x0004002bu, 0x0000000eu, 0x0000000fu, 0x00000001u, 0x00040020u, 0x00000010u, 0x000014deu,
   0x00000006u, 0x0004002bu, 0x00000006u, 0x00000015u, 0x00000001u, 0x0004002bu, 0x0000000eu, 0x00000017u,
   0x00000000u, 0x0004002bu, 0x0000000eu, 0x0000001du, 0x00000002u, 0x00040020u, 0x0000001eu, 0x00000001u,
   0x0000000eu, 0x0004003bu, 0x0000001eu, 0x0000001fu, 0x00000001u, 0x0004002bu, 0x0000000eu, 0x00000023u,
   0x00000003u, 0x0004003bu, 0x0000001eu, 0x00000024u, 0x00000001u, 0x0004002bu, 0x0000000eu, 0x00000028u,
   0x00000004u, 0x0004003bu, 0x0000001eu, 0x00000029u, 0x00000001u, 0x0004002bu, 0x0000000eu, 0x0000002du,
   0x00000005u, 0x0004003bu, 0x0000001eu, 0x0000002eu, 0x00000001u, 0x0004002bu, 0x0000000eu, 0x00000032u,
   0x00000006u, 0x00030016u, 0x00000033u, 0x00000020u, 0x00040020u, 0x00000034u, 0x00000001u, 0x00000033u,
   0x0004003bu, 0x00000034u, 0x00000035u, 0x00000001u, 0x0004002bu, 0x0000000eu, 0x00000039u, 0x00000007u,
   0x0004002bu, 0x00000006u, 0x00000040u, 0x00000007u, 0x00020014u, 0x00000041u, 0x000214ddu, 0x00000047u,
   0x00040020u, 0x00000048u, 0x00000000u, 0x00000047u, 0x0004003bu, 0x00000048u, 0x00000049u, 0x00000000u,
   0x0004002bu, 0x00000006u, 0x0000004bu, 0x00000000u, 0x0004002bu, 0x00000006u, 0x0000004cu, 0x000000ffu,
   0x00040017u, 0x0000004du, 0x00000033u, 0x00000003u, 0x00040020u, 0x0000004eu, 0x00000001u, 0x0000004du,
   0x0004003bu, 0x0000004eu, 0x0000004fu, 0x00000001u, 0x0004002bu, 0x00000033u, 0x00000051u, 0x3a83126fu,
   0x0004003bu, 0x0000004eu, 0x00000052u, 0x00000001u, 0x0004002bu, 0x00000033u, 0x00000054u, 0x42c80000u,
   0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x00050041u,
   0x00000010u, 0x00000011u, 0x0000000du, 0x0000000fu, 0x0004003du, 0x00000006u, 0x00000012u, 0x00000011u,
   0x00050080u, 0x00000006u, 0x00000016u, 0x00000012u, 0x00000015u, 0x00060041u, 0x00000010u, 0x00000018u,
   0x0000000du, 0x00000017u, 0x00000017u, 0x0003003eu, 0x00000018u, 0x00000015u, 0x00060041u, 0x00000010u,
   0x00000019u, 0x0000000du, 0x00000017u, 0x0000000fu, 0x0004003du, 0x00000006u, 0x0000001au, 0x00000019u,
   0x00050080u, 0x00000006u, 0x0000001bu, 0x0000001au, 0x00000015u, 0x0003003eu, 0x00000019u, 0x0000001bu,
   0x0004003du, 0x0000000eu, 0x00000020u, 0x0000001fu, 0x0004007cu, 0x00000006u, 0x00000021u, 0x00000020u,
   0x00060041u, 0x00000010u, 0x00000022u, 0x0000000du, 0x00000017u, 0x0000001du, 0x0003003eu, 0x00000022u,
   0x00000021u, 0x0004003du, 0x0000000eu, 0x00000025u, 0x00000024u, 0x0004007cu, 0x00000006u, 0x00000026u,
   0x00000025u, 0x00060041u, 0x00000010u, 0x00000027u, 0x0000000du, 0x00000017u, 0x00000023u, 0x0003003eu,
   0x00000027u, 0x00000026u, 0x0004003du, 0x0000000eu, 0x0000002au, 0x00000029u, 0x0004007cu, 0x00000006u,
   0x0000002bu, 0x0000002au, 0x00060041u, 0x00000010u, 0x0000002cu, 0x0000000du, 0x00000017u, 0x00000028u,
   0x0003003eu, 0x0000002cu, 0x0000002bu, 0x0004003du, 0x0000000eu, 0x0000002fu, 0x0000002eu, 0x0004007cu,
   0x00000006u, 0x00000030u, 0x0000002fu, 0x00060041u, 0x00000010u, 0x00000031u, 0x0000000du, 0x00000017u,
   0x0000002du, 0x0003003eu, 0x00000031u, 0x00000030u, 0x0004003du, 0x00000033u, 0x00000036u, 0x00000035u,
   0x0004007cu, 0x00000006u, 0x00000037u, 0x00000036u, 0x00060041u, 0x00000010u, 0x00000038u, 0x0000000du,
   0x00000017u, 0x00000032u, 0x0003003eu, 0x00000038u, 0x00000037u, 0x00060041u, 0x00000010u, 0x0000003au,
   0x0000000du, 0x00000017u, 0x00000039u, 0x0004003du, 0x00000006u, 0x0000003bu, 0x0000003au, 0x0007000cu,
   0x00000006u, 0x0000003du, 0x00000001u, 0x00000029u, 0x0000003bu, 0x00000016u, 0x0003003eu, 0x0000003au,
   0x0000003du, 0x000500b0u, 0x00000041u, 0x00000042u, 0x00000012u, 0x00000040u, 0x000300f7u, 0x00000044u,
   0x00000000u, 0x000400fau, 0x00000042u, 0x00000043u, 0x00000044u, 0x000200f8u, 0x00000043u, 0x0003003eu,
   0x00000011u, 0x00000016u, 0x0004003du, 0x00000047u, 0x0000004au, 0x00000049u, 0x0004003du, 0x0000004du,
   0x00000050u, 0x0000004fu, 0x0004003du, 0x0000004du, 0x00000053u, 0x00000052u, 0x000c115du, 0x0000004au,
   0x0000004bu, 0x0000004cu, 0x0000004bu, 0x00000015u, 0x0000004bu, 0x00000050u, 0x00000051u, 0x00000053u,
   0x00000054u, 0x0000000du, 0x0003003eu, 0x00000011u, 0x00000016u, 0x000c115du, 0x0000004au, 0x0000004bu,
   0x0000004cu, 0x0000004bu, 0x00000015u, 0x0000004bu, 0x00000050u, 0x00000051u, 0x00000053u, 0x00000054u,
   0x0000000du, 0x000200f9u, 0x00000044u, 0x000200f8u, 0x00000044u, 0x000100fdu, 0x00010038u,
};
static const struct test_spv spv_bin_tree_rgen = {
   "bin_tree_rgen.rgen", bin_tree_rgen_spv, BIN_TREE_RGEN_SPV_WORDS,
   VK_SHADER_STAGE_RAYGEN_BIT_KHR};
static const struct test_spv spv_bin_tree_chit = {
   "bin_tree_chit.rchit", bin_tree_chit_spv, BIN_TREE_CHIT_SPV_WORDS,
   VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR};
static const struct test_spv spv_omm_rgen = {
   "omm.rgen", omm_rgen_spv, OMM_RGEN_SPV_WORDS, VK_SHADER_STAGE_RAYGEN_BIT_KHR};
static const struct test_spv spv_omm_rmiss = {
   "omm.rmiss", omm_rmiss_spv, OMM_RMISS_SPV_WORDS, VK_SHADER_STAGE_MISS_BIT_KHR};
static const struct test_spv spv_omm_rchit = {
   "omm.rchit", omm_rchit_spv, OMM_RCHIT_SPV_WORDS,
   VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR};
static const struct test_spv spv_omm_rahit = {
   "omm.rahit", omm_rahit_spv, OMM_RAHIT_SPV_WORDS,
   VK_SHADER_STAGE_ANY_HIT_BIT_KHR};

/* 一个组：类型与四个阶段下标（下标相对本份管线或本个库的阶段表） */
struct test_group {
   VkRayTracingShaderGroupTypeKHR type;
   uint32_t general, closest_hit, any_hit, intersection;
};

#define UNUSED_SHADER VK_SHADER_UNUSED_KHR
#define GENERAL(i)                                                             \
   {VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR, (i), UNUSED_SHADER,          \
    UNUSED_SHADER, UNUSED_SHADER}
#define TRIANGLES(chit, ahit)                                                  \
   {VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR, UNUSED_SHADER,   \
    (chit), (ahit), UNUSED_SHADER}
#define PROCEDURAL(chit, isec)                                                 \
   {VK_RAY_TRACING_SHADER_GROUP_TYPE_PROCEDURAL_HIT_GROUP_KHR, UNUSED_SHADER,  \
    (chit), UNUSED_SHADER, (isec)}

/* 一个库：阶段与组，按 vkray 建管线的写法排 */
struct test_library {
   const char *name;
   uint32_t stage_count;
   const struct test_spv *const *stages;
   uint32_t group_count;
   const struct test_group *groups;
};

/* full：vkray 的 rtp_make_pipeline(0)，组 0 光线生成、1～2 未命中、3～5 命中组、
 * 6 可调用 */
static const struct test_spv *const full_stages[] = {
   &spv_rgen,     &spv_miss0,    &spv_miss1,    &spv_hg0,  &spv_hg1_ahit,
   &spv_hg1_chit, &spv_hg2_isec, &spv_hg2_chit, &spv_call,
};
static const struct test_group full_groups[] = {
   GENERAL(0),       GENERAL(1),       GENERAL(2), TRIANGLES(3, UNUSED_SHADER),
   TRIANGLES(5, 4), PROCEDURAL(7, 6), GENERAL(8),
};

/* flat：vkray 的 rtp_make_pipeline(1)，HG0 换成不发光线的那一份，没有可调用 */
static const struct test_spv *const flat_stages[] = {
   &spv_rgen,     &spv_miss0,    &spv_miss1,    &spv_hg0_flat,
   &spv_hg1_ahit, &spv_hg1_chit, &spv_hg2_isec, &spv_hg2_chit,
};
static const struct test_group flat_groups[] = {
   GENERAL(0),      GENERAL(1),       GENERAL(2), TRIANGLES(3, UNUSED_SHADER),
   TRIANGLES(5, 4), PROCEDURAL(7, 6),
};

/* ser：单体路径的命中对象组。光线生成换成 ser.rgen（推常量选六种模式），其余阶段与组
 * 与 flat 相同：HG0 不发第二条光线、没有可调用阶段，整条管线因此走单体路径。 */
static const struct test_spv *const ser_stages[] = {
   &spv_ser_rgen,  &spv_miss0,    &spv_miss1,    &spv_hg0_flat,
   &spv_hg1_ahit, &spv_hg1_chit, &spv_hg2_isec, &spv_hg2_chit,
};
static const struct test_group ser_groups[] = {
   GENERAL(0),      GENERAL(1),       GENERAL(2), TRIANGLES(3, UNUSED_SHADER),
   TRIANGLES(5, 4), PROCEDURAL(7, 6),
};

/* ser_chit：循环调度路径的命中对象组。最近命中换成 ser_chit.rchit（在最近命中里用
 * 命中对象再发一条光线），其余阶段与组与 flat 相同：最近命中里有命中对象的遍历与
 * 执行，管线因此走循环调度路径。 */
static const struct test_spv *const ser_chit_stages[] = {
   &spv_rgen,     &spv_miss0,    &spv_miss1,    &spv_ser_chit,
   &spv_hg1_ahit, &spv_hg1_chit, &spv_hg2_isec, &spv_hg2_chit,
};
static const struct test_group ser_chit_groups[] = {
   GENERAL(0),      GENERAL(1),       GENERAL(2), TRIANGLES(3, UNUSED_SHADER),
   TRIANGLES(5, 4), PROCEDURAL(7, 6),
};

/* omm：vkray 的 -omm 组，四个阶段、三个组（光线生成、未命中、一个三角形命中组带
 * 最近命中与任意命中）。递归深度 1、没有可调用阶段，因此走单体路径。 */
static const struct test_spv *const omm_stages[] = {
   &spv_omm_rgen,
   &spv_omm_rmiss,
   &spv_omm_rchit,
   &spv_omm_rahit,
};
static const struct test_group omm_groups[] = {
   GENERAL(0),
   GENERAL(1),
   TRIANGLES(2, 3),
};

/* library：vkray 的 rtp_library 的两个库 */
static const struct test_spv *const lib1_stages[] = {
   &spv_rgen,
   &spv_miss0,
   &spv_miss1,
};
static const struct test_group lib1_groups[] = {
   GENERAL(0),
   GENERAL(1),
   GENERAL(2),
};
static const struct test_spv *const lib2_stages[] = {
   &spv_hg0,      &spv_hg1_ahit, &spv_hg1_chit,
   &spv_hg2_isec, &spv_hg2_chit, &spv_call,
};
static const struct test_group lib2_groups[] = {
   TRIANGLES(0, UNUSED_SHADER),
   TRIANGLES(2, 1),
   PROCEDURAL(4, 3),
   GENERAL(5),
};

#define LIB(name, stages, groups)                                              \
   {(name), ARRAY_SIZE(stages), (stages), ARRAY_SIZE(groups), (groups)}

static const struct test_library full_libs[] = {
   LIB("full", full_stages, full_groups),
};
static const struct test_library flat_libs[] = {
   LIB("flat", flat_stages, flat_groups),
};
static const struct test_library ser_libs[] = {
   LIB("ser", ser_stages, ser_groups),
};
static const struct test_library ser_chit_libs[] = {
   LIB("ser_chit", ser_chit_stages, ser_chit_groups),
};
static const struct test_library omm_libs[] = {
   LIB("omm", omm_stages, omm_groups),
};
static const struct test_library linked_libs[] = {
   LIB("library 1", lib1_stages, lib1_groups),
   LIB("library 2", lib2_stages, lib2_groups),
};

/* unnamed：只建管线不执行。两份 -g0（无 OpName）的阶段复现开发板
 * 崩溃 A 的两类无名 nir_var_shader_temp 来源：可调用阶段里做光线查询残留的 Private
 * rayQuery 变量，以及最近命中阶段里未用的 rayPayloadEXT 变量（切分后留在开头与恢复
 * 两段）。走循环调度路径并编译出 v10 二进制。 */
static const struct test_spv *const unnamed_stages[] = {
   &spv_rgen,
   &spv_miss0,
   &spv_unnamed_payload_chit,
   &spv_unnamed_rq_call,
};
static const struct test_group unnamed_groups[] = {
   GENERAL(0),
   GENERAL(1),
   TRIANGLES(2, UNUSED_SHADER),
   GENERAL(3),
};
static const struct test_library unnamed_libs[] = {
   LIB("unnamed", unnamed_stages, unnamed_groups),
};

/* large_array：单体路径，光线生成阶段里跨 traceRayEXT 读写 256 字局部数组
 * （复现 complexcontrolflow.nested_function_call.trace_ray.rgen 一类超过 256 B
 * 的局部数组在阶段预处理被提前降到暂存区、装配覆盖 scratch_size 又被二次 4 倍
 * 膨胀的问题）。在主机 NIR 解释器执行并核对 0 越界与结果，再编 v10 二进制。
 * 暂存区按自然步长降下后 256 字数组占 1024 B，静态变量排在后面，实测 tls_size
 * 1296 B（旧 vec4 口径下同样一份是 4096 B 以上）。 */
static const struct test_spv *const large_array_stages[] = {
   &spv_large_array_rgen,
   &spv_miss1,
};
static const struct test_group large_array_groups[] = {
   GENERAL(0),
   GENERAL(1),
};
static const struct test_library large_array_libs[] = {
   LIB("large_array", large_array_stages, large_array_groups),
};

/* rqt_call：循环调度路径，可调用阶段里声明 8 条 rayQueryEXT 并调
 * rayQueryTerminateEXT（复现 rayqueryterminate.call 阶段栈被算成 0、二次
 * pan_preprocess_nir 导致 TLS 越界并在 bi_repair_ssa 触发断言）。 */
static const struct test_spv *const rqt_call_stages[] = {
   &spv_rgen,
   &spv_miss0,
   &spv_hg0_flat,
   &spv_rqt_call,
};
static const struct test_group rqt_call_groups[] = {
   GENERAL(0),
   GENERAL(1),
   TRIANGLES(2, UNUSED_SHADER),
   GENERAL(3),
};
static const struct test_library rqt_call_libs[] = {
   LIB("rqt_call", rqt_call_stages, rqt_call_groups),
};

/* cts_call：开发板 CTS 的 dEQP-VK.ray_query.builtin.*.call.* 那一组照原样建管线——光线
 * 生成只用 executeCallableEXT 调可调用阶段，可调用阶段里做一条光线查询（先 proceed 取
 * 候选三角形、确认、再 proceed，取值 4 减到 1）。四个阶段、四个组，递归深度 1，有可调用
 * 阶段因此走循环调度路径。只建管线与编译，不执行。 */
static const struct test_spv *const cts_call_stages[] = {
   &spv_cts_call_rgen,
   &spv_miss0,
   &spv_hg0_flat,
   &spv_cts_call,
};
static const struct test_group cts_call_groups[] = {
   GENERAL(0),
   GENERAL(1),
   TRIANGLES(2, UNUSED_SHADER),
   GENERAL(3),
};
static const struct test_library cts_call_libs[] = {
   LIB("cts_call", cts_call_stages, cts_call_groups),
};

/* CTS 的 dEQP-VK.ray_tracing_pipeline.misc.recursiveTraces_* 一类的管线形状：每个递归
 * 层级各有一个命中组，组里的着色器是同一份代码的不同模块（CTS 按层数给出
 * depthToUse 份 "intersection0"、"ahitN"、"chitN" 的实体，模块各不相同、代码相同）。
 * 三角形的形状是每层一个最近命中加一个任意命中，程序化（AABB）的形状是每层一个最近
 * 命中加一个相交着色器。
 *
 * 三角形那一侧的任意命中按 CTS 的原样建：CTS 的 ahitN 是空 main（vktRayTracingMiscTests.cpp
 * 的 RecursiveTracesTest::initPrograms），驱动在建管线时认出空壳、既不生成分派也不
 * 读命中记录（panvk_rt_select_any_hit），生成的代码与组里没有任意命中阶段相同。这里
 * 因此只给最近命中：早先的版本挂 spv_hg1_ahit（走完一条任意命中的真实现），量出的
 * 每层帧、溢出槽与 TLS 都不是 CTS 那一侧的读数。带任意命中的三角形组由 full_libs 与
 * deep12～deep15 覆盖，上限仍在那里核。
 *
 * 两份形状只差相交着色器这一项，用来量把相交着色器内联进遍历回调之后对溢出槽、暂存区
 * 与每线程 TLS 的影响。 */
#define RECURSIVE_LEVELS 15u

static const struct test_spv *const rec_tri_stages[] = {
   &spv_rgen, &spv_miss0,
   &spv_hg0, /* 层级 0 */
   &spv_hg0, /* 层级 1 */
   &spv_hg0, /* 层级 2 */
   &spv_hg0, /* 层级 3 */
   &spv_hg0, /* 层级 4 */
   &spv_hg0, /* 层级 5 */
   &spv_hg0, /* 层级 6 */
   &spv_hg0, /* 层级 7 */
   &spv_hg0, /* 层级 8 */
   &spv_hg0, /* 层级 9 */
   &spv_hg0, /* 层级 10 */
   &spv_hg0, /* 层级 11 */
   &spv_hg0, /* 层级 12 */
   &spv_hg0, /* 层级 13 */
   &spv_hg0, /* 层级 14 */
};
static const struct test_group rec_tri_groups[] = {
   GENERAL(0), GENERAL(1),
   TRIANGLES(2, UNUSED_SHADER),  TRIANGLES(3, UNUSED_SHADER),
   TRIANGLES(4, UNUSED_SHADER),  TRIANGLES(5, UNUSED_SHADER),
   TRIANGLES(6, UNUSED_SHADER),  TRIANGLES(7, UNUSED_SHADER),
   TRIANGLES(8, UNUSED_SHADER),  TRIANGLES(9, UNUSED_SHADER),
   TRIANGLES(10, UNUSED_SHADER), TRIANGLES(11, UNUSED_SHADER),
   TRIANGLES(12, UNUSED_SHADER), TRIANGLES(13, UNUSED_SHADER),
   TRIANGLES(14, UNUSED_SHADER), TRIANGLES(15, UNUSED_SHADER),
   TRIANGLES(16, UNUSED_SHADER),
};
static const struct test_library rec_tri_libs[] = {
   LIB("rec_tri", rec_tri_stages, rec_tri_groups),
};

static const struct test_spv *const rec_aabb_stages[] = {
   &spv_rgen, &spv_miss0,
   &spv_hg0,  &spv_hg2_isec, /* 层级 0 */
   &spv_hg0,  &spv_hg2_isec, /* 层级 1 */
   &spv_hg0,  &spv_hg2_isec, /* 层级 2 */
   &spv_hg0,  &spv_hg2_isec, /* 层级 3 */
   &spv_hg0,  &spv_hg2_isec, /* 层级 4 */
   &spv_hg0,  &spv_hg2_isec, /* 层级 5 */
   &spv_hg0,  &spv_hg2_isec, /* 层级 6 */
   &spv_hg0,  &spv_hg2_isec, /* 层级 7 */
   &spv_hg0,  &spv_hg2_isec, /* 层级 8 */
   &spv_hg0,  &spv_hg2_isec, /* 层级 9 */
   &spv_hg0,  &spv_hg2_isec, /* 层级 10 */
   &spv_hg0,  &spv_hg2_isec, /* 层级 11 */
   &spv_hg0,  &spv_hg2_isec, /* 层级 12 */
   &spv_hg0,  &spv_hg2_isec, /* 层级 13 */
   &spv_hg0,  &spv_hg2_isec, /* 层级 14 */
};
static const struct test_group rec_aabb_groups[] = {
   GENERAL(0),        GENERAL(1),
   PROCEDURAL(2, 3),  PROCEDURAL(4, 5),   PROCEDURAL(6, 7),
   PROCEDURAL(8, 9),  PROCEDURAL(10, 11), PROCEDURAL(12, 13),
   PROCEDURAL(14, 15), PROCEDURAL(16, 17), PROCEDURAL(18, 19),
   PROCEDURAL(20, 21), PROCEDURAL(22, 23), PROCEDURAL(24, 25),
   PROCEDURAL(26, 27), PROCEDURAL(28, 29), PROCEDURAL(30, 31),
};
static const struct test_library rec_aabb_libs[] = {
   LIB("rec_aabb", rec_aabb_stages, rec_aabb_groups),
};

/* rec_tri_trace*／rec_aabb_trace*：CTS 的 recursiveTraces_* 里的最近命中每一层都
 * 发一条光线（RecursiveTracesTest 的 chitN，只有最深一层不发），因此每层的栈既有自己
 * 的局部变量又有一个调用点，比 rec_tri／rec_aabb（用不发光的 spv_hg0 建模）大得多。
 * 这两份换成会发光线的最近命中（spv_ser_chit），量 CTS 真正那一侧的每层帧与 TLS 档。
 *
 * 静态形状之外还有一件要知道的：栈容量够不够只有真跑一遍才知道。`rec_tri_deep*` 一族
 * 因此换成每层都再发光线的 spv_rec_chit（层号到 15 停），在解释器里把深度 15 的递归
 * 真的跑到；`rec_ho15` 再用命中对象版本（spv_rec_ho_chit，两条调用融合成一条普通
 * trace_ray）把融合那一路跑一遍（三份都见 exec_run_rec_deep）。
 *
 * 这一族的每层帧量出来 76 字节：spv_ser_chit 的命中对象 trace 与 execute 紧邻、对象
 * 别处不用，驱动把它们融合成一条普通 trace_ray，帧里因此没有对象那一块。没有融合时
 * 是 208 字节（16 字节栈对齐）或 172 字节（对齐改 4、对象 96 字节）。 */
static const struct test_spv *const rec_tri_trace_stages[] = {
   &spv_rgen, &spv_miss0,
   &spv_ser_chit, &spv_ser_chit, &spv_ser_chit, &spv_ser_chit, &spv_ser_chit,
   &spv_ser_chit, &spv_ser_chit, &spv_ser_chit, &spv_ser_chit, &spv_ser_chit,
   &spv_ser_chit, &spv_ser_chit, &spv_ser_chit, &spv_ser_chit, &spv_ser_chit,
};
static const struct test_library rec_tri_trace_libs[] = {
   LIB("rec_tri_trace", rec_tri_trace_stages, rec_tri_groups),
};
static const struct test_spv *const rec_aabb_trace_stages[] = {
   &spv_rgen, &spv_miss0,
   &spv_ser_chit, &spv_hg2_isec, &spv_ser_chit, &spv_hg2_isec,
   &spv_ser_chit, &spv_hg2_isec, &spv_ser_chit, &spv_hg2_isec,
   &spv_ser_chit, &spv_hg2_isec, &spv_ser_chit, &spv_hg2_isec,
   &spv_ser_chit, &spv_hg2_isec, &spv_ser_chit, &spv_hg2_isec,
   &spv_ser_chit, &spv_hg2_isec, &spv_ser_chit, &spv_hg2_isec,
   &spv_ser_chit, &spv_hg2_isec, &spv_ser_chit, &spv_hg2_isec,
   &spv_ser_chit, &spv_hg2_isec, &spv_ser_chit, &spv_hg2_isec,
   &spv_ser_chit, &spv_hg2_isec,
};
static const struct test_library rec_aabb_trace_libs[] = {
   LIB("rec_aabb_trace", rec_aabb_trace_stages, rec_aabb_groups),
};

/* rec_tri_deep*：CTS recursiveTraces_tri_15 的真形状，换成每层都再发一条光线的最近
 * 命中（spv_rec_chit，层号到 15 停）。与 rec_tri_trace* 的区别只在最近命中那一份模块：
 * 那一族的静态读数（每层帧、容量、TLS 档）保持不变，这一族用来在主机解释器上把深度
 * 15 的递归跑完、核对栈高水位不超容量。组表与 rec_tri_groups 相同（17 组：2 个 general
 * 加 15 个三角形命中组）。 */
static const struct test_spv *const rec_tri_deep_stages[] = {
   &spv_rgen, &spv_miss0,
   &spv_rec_chit, &spv_rec_chit, &spv_rec_chit, &spv_rec_chit, &spv_rec_chit,
   &spv_rec_chit, &spv_rec_chit, &spv_rec_chit, &spv_rec_chit, &spv_rec_chit,
   &spv_rec_chit, &spv_rec_chit, &spv_rec_chit, &spv_rec_chit, &spv_rec_chit,
};
static const struct test_library rec_tri_deep_libs[] = {
   LIB("rec_tri_deep", rec_tri_deep_stages, rec_tri_groups),
};

/* rec_tail*：同一个递归形状，最近命中换成"traceRayEXT 之后没有代码"的 rec_tail_chit
 * （每个阶段都以调用结尾）。用来在主机解释器上核对尾调用点（只弹帧的恢复段由抽干相
 * 在同一趟里接上）在深度 15 上的栈：弹帧照旧发生，暂存区访问不越界。 */
static const struct test_spv *const rec_tail_stages[] = {
   &spv_rgen, &spv_miss0,
   &spv_rec_tail_chit, &spv_rec_tail_chit, &spv_rec_tail_chit, &spv_rec_tail_chit,
   &spv_rec_tail_chit, &spv_rec_tail_chit, &spv_rec_tail_chit, &spv_rec_tail_chit,
   &spv_rec_tail_chit, &spv_rec_tail_chit, &spv_rec_tail_chit, &spv_rec_tail_chit,
   &spv_rec_tail_chit, &spv_rec_tail_chit, &spv_rec_tail_chit,
};
static const struct test_library rec_tail_libs[] = {
   LIB("rec_tail", rec_tail_stages, rec_tri_groups),
};

/* rec_ho*：与 rec_tri_deep 同一个递归形状与组表，最近命中换成用命中对象再发光线的
 * rec_ho_chit（trace 与 execute 交同一个载荷、中间没有别的读，驱动把它们融合成一条
 * 普通 trace_ray）。用来在主机解释器上把融合那一路跑满深度 15：融合对栈、载荷、
 * 命中属性只要有一处不等价，栈高水位、趟数与记录就会在 exec_run_rec_deep 里报红。 */
static const struct test_spv *const rec_ho_stages[] = {
   &spv_rgen, &spv_miss0,
   &spv_rec_ho_chit, &spv_rec_ho_chit, &spv_rec_ho_chit, &spv_rec_ho_chit,
   &spv_rec_ho_chit, &spv_rec_ho_chit, &spv_rec_ho_chit, &spv_rec_ho_chit,
   &spv_rec_ho_chit, &spv_rec_ho_chit, &spv_rec_ho_chit, &spv_rec_ho_chit,
   &spv_rec_ho_chit, &spv_rec_ho_chit, &spv_rec_ho_chit,
};
static const struct test_library rec_ho_libs[] = {
   LIB("rec_ho", rec_ho_stages, rec_tri_groups),
};

/* 一份管线：由几个库按次序接成，期望的路径与递归深度 */
struct test_pipeline {
   const char *name;
   uint32_t library_count;
   const struct test_library *libraries;
   uint32_t depth;
   enum panvk_rt_loop_path_reason expected_reason;
   /* vkray 建这份管线时是否给 pLibraryInterface（只有 rtp_library 的两个库给） */
   bool library_interface;
   /* 是否在主机 NIR 解释器上运行 vkray 场景（只测建管线的用例为假） */
   bool exec_vkray;
   /* 是否在主机 NIR 解释器上运行 large_array 校验 */
   bool exec_large_array;
   /* 非 0 时核对循环调度下最后一个阶段的栈大小下限（字节） */
   uint32_t min_last_stage_stack;
   /* 非 0 时核对编出的 v10 二进制的每线程 TLS 下限（字节） */
   uint32_t min_tls_size;
   /* 是否在主机 NIR 解释器上运行 -ser 组的六种模式 */
   bool exec_ser;
   /* 是否在主机 NIR 解释器上运行 ser_chit（命中对象在循环调度路径上） */
   bool exec_ser_chit;
   /* 是否在主机 NIR 解释器上运行 -omm 组的六种标志组合 */
   bool exec_omm;
};

static const struct test_pipeline pipelines[] = {
   {"full", ARRAY_SIZE(full_libs), full_libs, 2, PANVK_RT_LOOP_PATH_CALLABLE,
    false, true, false, 0, 0, false, false, false},
   {"flat", ARRAY_SIZE(flat_libs), flat_libs, 1, PANVK_RT_LOOP_PATH_NONE, false,
    true, false, 0, 0, false, false, false},
   {"library", ARRAY_SIZE(linked_libs), linked_libs, 2,
    PANVK_RT_LOOP_PATH_CALLABLE, true, true, false, 0, 0, false, false, false},
   {"unnamed", ARRAY_SIZE(unnamed_libs), unnamed_libs, 2,
    PANVK_RT_LOOP_PATH_CALLABLE, false, false, false, 304, 0, false, false,
    false},
   {"large_array", ARRAY_SIZE(large_array_libs), large_array_libs, 1,
    PANVK_RT_LOOP_PATH_NONE, false, false, true, 0, 1296, false, false, false},
   /* rqt_call：数组 rayQueryEXT[8] 改用紧排 uvec4 + 8 项短栈后阶段栈从 2432 B
    * 压到 1216 B，仍远大于 0（未在阶段预处理里提前降成暂存区而算成 0）。 */
   {"rqt_call", ARRAY_SIZE(rqt_call_libs), rqt_call_libs, 1,
    PANVK_RT_LOOP_PATH_CALLABLE, false, false, false, 1216, 0, false, false,
    false},
   /* cts_call：开发板 CTS 那一组的照原样建管线（可调用阶段里一条光线查询，非数组形式
    * 因此用 76 项的私有栈，阶段栈至少 304 字节），只建管线与编译。 */
   {"cts_call", ARRAY_SIZE(cts_call_libs), cts_call_libs, 1,
    PANVK_RT_LOOP_PATH_CALLABLE, false, false, false, 304, 0, false, false,
    false},
   /* deep12～deep15：同一份带递归最近命中的管线（HG0 的最近命中里再发一条光线）在
    * 深度 12～15 上的栈预算。栈容量、暂存区与每线程 TLS 随深度线性增长，深度 15 是
    * 开发板上一个工作组越过 2 秒复位窗口的那一档。只建库管线
    * 与编译，不跑解释器；上限由 report_stack_budget 核对。 */
   {"deep12", ARRAY_SIZE(full_libs), full_libs, 12, PANVK_RT_LOOP_PATH_CALLABLE,
    false, false, false, 0, 0, false, false, false},
   {"deep13", ARRAY_SIZE(full_libs), full_libs, 13, PANVK_RT_LOOP_PATH_CALLABLE,
    false, false, false, 0, 0, false, false, false},
   {"deep14", ARRAY_SIZE(full_libs), full_libs, 14, PANVK_RT_LOOP_PATH_CALLABLE,
    false, false, false, 0, 0, false, false, false},
   {"deep15", ARRAY_SIZE(full_libs), full_libs, 15, PANVK_RT_LOOP_PATH_CALLABLE,
    false, false, false, 0, 0, false, false, false},
   /* rec_tri12/15 与 rec_aabb12/15：CTS recursiveTraces_* 的管线形状（每层一个命中组，
    * 着色器是同一份代码的不同模块）在深度 12 与 15 上的栈预算。两份形状只差相交着色器：
    * 三角形的每层多一个任意命中，程序化的每层多一个相交着色器。两者对照即相交着色器
    * 内联进遍历回调之后多出来的溢出槽与 TLS。 */
   {"rec_tri12", ARRAY_SIZE(rec_tri_libs), rec_tri_libs, 12,
    PANVK_RT_LOOP_PATH_RECURSIVE, false, false, false, 0, 0, false, false, false},
   {"rec_tri15", ARRAY_SIZE(rec_tri_libs), rec_tri_libs, 15,
    PANVK_RT_LOOP_PATH_RECURSIVE, false, false, false, 0, 0, false, false, false},
   {"rec_aabb12", ARRAY_SIZE(rec_aabb_libs), rec_aabb_libs, 12,
    PANVK_RT_LOOP_PATH_RECURSIVE, false, false, false, 0, 0, false, false, false},
   {"rec_aabb15", ARRAY_SIZE(rec_aabb_libs), rec_aabb_libs, 15,
    PANVK_RT_LOOP_PATH_RECURSIVE, false, false, false, 0, 0, false, false, false},
   {"rec_tri_trace12", ARRAY_SIZE(rec_tri_trace_libs), rec_tri_trace_libs, 12,
    PANVK_RT_LOOP_PATH_RECURSIVE, false, false, false, 0, 0, false, false, false},
   {"rec_tri_trace15", ARRAY_SIZE(rec_tri_trace_libs), rec_tri_trace_libs, 15,
    PANVK_RT_LOOP_PATH_RECURSIVE, false, false, false, 0, 0, false, false, false},
   /* rec_tri_deep15：CTS recursiveTraces_tri_15 的真形状（每层都再发光线），在解释器
    * 上跑满深度 15、核对栈高水位不超容量（见 exec_run_rec_deep）。 */
   {"rec_tri_deep15", ARRAY_SIZE(rec_tri_deep_libs), rec_tri_deep_libs, 15,
    PANVK_RT_LOOP_PATH_RECURSIVE, false, false, false, 0, 0, false, false, false},
   /* rec_tail15：同一形状但每个最近命中都以调用结尾（尾调用点），在解释器上跑满
    * 深度 15。抽干相把调用方的恢复段排进被调者返回的同一趟，弹帧与弹返回项一步不少
    * （见 exec_run_rec_deep）。 */
   {"rec_tail15", ARRAY_SIZE(rec_tail_libs), rec_tail_libs, 15,
    PANVK_RT_LOOP_PATH_RECURSIVE, false, false, false, 0, 0, false, false, false},
   /* rec_ho15：与 rec_tail15 同一个递归形状，最近命中换成用命中对象再发光线的
    * rec_ho_chit（trace 与 execute 交同一个载荷、中间无别的读，驱动融合成一条普通
    * trace_ray）。融合那一路在解释器上跑满深度 15，见 exec_run_rec_deep。 */
   {"rec_ho15", ARRAY_SIZE(rec_ho_libs), rec_ho_libs, 15,
    PANVK_RT_LOOP_PATH_RECURSIVE, false, false, false, 0, 0, false, false, false},
   {"rec_aabb_trace12", ARRAY_SIZE(rec_aabb_trace_libs), rec_aabb_trace_libs, 12,
    PANVK_RT_LOOP_PATH_RECURSIVE, false, false, false, 0, 0, false, false, false},
   {"rec_aabb_trace15", ARRAY_SIZE(rec_aabb_trace_libs), rec_aabb_trace_libs, 15,
    PANVK_RT_LOOP_PATH_RECURSIVE, false, false, false, 0, 0, false, false, false},
   /* ser：单体路径，六种模式在解释器上执行，核对命中对象与 trace_ray 等价。 */
   {"ser", ARRAY_SIZE(ser_libs), ser_libs, 1, PANVK_RT_LOOP_PATH_NONE, false,
    false, false, 0, 0, true, false, false},
   /* ser_chit：循环调度路径，最近命中里用命中对象再发一条光线；在解释器上执行，
    * 核对结果与完整管线逐条相同（第 8 个字去掉可调用着色器写下的高 16 位）。 */
   {"ser_chit", ARRAY_SIZE(ser_chit_libs), ser_chit_libs, 1,
    PANVK_RT_LOOP_PATH_RECURSIVE, false, false, false, 0, 0, false, true,
    false},
   /* omm：单体路径，六种光线与实例标志组合在解释器上执行，按分类表的四列逐格
    * 核对命中与任意命中次数。 */
   {"omm", ARRAY_SIZE(omm_libs), omm_libs, 1, PANVK_RT_LOOP_PATH_NONE, false,
    false, false, 0, 0, false, false, true},
};

/* vkray 的库接口：载荷 36 字节（8 个记录字加深度），命中属性 8 字节 */
#define VKRAY_PAYLOAD_SIZE   36u
#define VKRAY_HIT_ATTRIB_SIZE 8u

/* ===== 第 1 步：驱动建库管线 ===== */

/* 统计阶段 NIR 里提前降出的 load_scratch / store_scratch 指令条数：光追阶段在
 * 管线装配前必须保持 nir_var_function_temp，不能提前降成暂存区读写。 */
static uint32_t
count_scratch_io(const nir_shader *nir)
{
   uint32_t count = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            const nir_intrinsic_op op = nir_instr_as_intrinsic(instr)->intrinsic;
            if (op == nir_intrinsic_load_scratch ||
                op == nir_intrinsic_store_scratch)
               count++;
         }
      }
   }

   return count;
}

/* 用驱动的入口把一个库建成库管线，接口结构由调用方给（NULL 表示不给）。只返回
 * VkResult 与句柄；判据留给调用方，拒绝用例才能按期望的 VkResult 断言。 */
static VkResult
create_library_handle(const struct test_library *lib, uint32_t depth,
                      const VkRayTracingPipelineInterfaceCreateInfoKHR *iface,
                      VkPipeline *out_handle)
{
   *out_handle = VK_NULL_HANDLE;

   VkShaderModuleCreateInfo *modules =
      calloc(lib->stage_count, sizeof(*modules));
   VkPipelineShaderStageCreateInfo *stages =
      calloc(lib->stage_count, sizeof(*stages));
   VkRayTracingShaderGroupCreateInfoKHR *groups =
      calloc(lib->group_count, sizeof(*groups));

   assert(modules != NULL && stages != NULL && groups != NULL);

   for (uint32_t i = 0; i < lib->stage_count; i++) {
      const struct test_spv *spv = lib->stages[i];

      modules[i] = (VkShaderModuleCreateInfo){
         .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
         .codeSize = (size_t)spv->word_count * sizeof(uint32_t),
         .pCode = spv->words,
      };
      stages[i] = (VkPipelineShaderStageCreateInfo){
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .pNext = &modules[i],
         .stage = spv->stage,
         .pName = "main",
      };
   }

   for (uint32_t i = 0; i < lib->group_count; i++) {
      const struct test_group *g = &lib->groups[i];

      groups[i] = (VkRayTracingShaderGroupCreateInfoKHR){
         .sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR,
         .type = g->type,
         .generalShader = g->general,
         .closestHitShader = g->closest_hit,
         .anyHitShader = g->any_hit,
         .intersectionShader = g->intersection,
      };
   }

   const VkRayTracingPipelineCreateInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR,
      .flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR,
      .stageCount = lib->stage_count,
      .pStages = stages,
      .groupCount = lib->group_count,
      .pGroups = groups,
      .maxPipelineRayRecursionDepth = depth,
      .pLibraryInterface = iface,
   };

   VkResult result = panvk_per_arch(CreateRayTracingPipelinesKHR)(
      panvk_device_to_handle(&offline->dev), VK_NULL_HANDLE, VK_NULL_HANDLE, 1,
      &info, NULL, out_handle);

   free(modules);
   free(stages);
   free(groups);

   return result;
}

/* 用驱动的入口把一个库建成库管线；失败时返回 NULL。 */
static struct panvk_rt_pipeline *
create_library(const struct test_library *lib, uint32_t depth,
               bool library_interface)
{
   const VkRayTracingPipelineInterfaceCreateInfoKHR iface = {
      .sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_INTERFACE_CREATE_INFO_KHR,
      .maxPipelineRayPayloadSize = VKRAY_PAYLOAD_SIZE,
      .maxPipelineRayHitAttributeSize = VKRAY_HIT_ATTRIB_SIZE,
   };

   VkPipeline handle = VK_NULL_HANDLE;
   VkResult result = create_library_handle(
      lib, depth, library_interface ? &iface : NULL, &handle);

   CHECK(result == VK_SUCCESS && handle != VK_NULL_HANDLE,
         "%s: vkCreateRayTracingPipelinesKHR (library) returned %d", lib->name,
         result);
   if (result != VK_SUCCESS || handle == VK_NULL_HANDLE)
      return NULL;

   struct panvk_rt_pipeline *pipeline = panvk_rt_pipeline_from_handle(handle);

   CHECK(pipeline->stage_count == lib->stage_count &&
            pipeline->group_count == lib->group_count,
         "%s: library has %u stage(s) and %u group(s), want %u and %u",
         lib->name, pipeline->stage_count, pipeline->group_count,
         lib->stage_count, lib->group_count);

   /* 每个阶段都是通过校验的 NIR，种类与 SPIR-V 的执行模型一致 */
   for (uint32_t i = 0; i < pipeline->stage_count; i++) {
      const struct panvk_rt_stage *stage = &pipeline->stages[i];

      CHECK(stage->nir != NULL, "%s: stage %u (%s) has no NIR", lib->name, i,
            lib->stages[i]->name);
      if (stage->nir == NULL)
         continue;

      nir_validate_shader(stage->nir, "stage NIR stored by the driver");
      CHECK(stage->stage == vk_to_mesa_shader_stage(lib->stages[i]->stage),
            "%s: stage %u (%s) is %s", lib->name, i, lib->stages[i]->name,
            mesa_shader_stage_name(stage->stage));
      const uint32_t scratch_io = count_scratch_io(stage->nir);
      CHECK(scratch_io == 0,
            "%s: stage %u (%s) has %u pre-lowered scratch IO intrinsic(s) "
            "before pipeline assembly",
            lib->name, i, lib->stages[i]->name, scratch_io);
   }

   return pipeline;
}

/* 测试侧独立算的块大小：模式里所有变量的 driver_location 加自然大小的最大值，
 * 与 panvk_rt_hit_attrib_size / panvk_rt_stage_payload_size 同一公式但独立实现，
 * 用来核对驱动存下/比较的值，而不是复述驱动的算法。 */
static uint32_t
test_declared_block_size(nir_shader *nir, nir_variable_mode mode)
{
   uint32_t size = 0;

   nir_foreach_variable_with_modes(var, nir, mode) {
      unsigned var_size, var_align;

      glsl_get_natural_size_align_bytes(var->type, &var_size, &var_align);
      size = MAX2(size, var->data.driver_location + var_size);
   }

   return size;
}

/* 建管线时移到入口的那一组系统值 */
static bool
is_moved_sysval(nir_intrinsic_op op)
{
   switch (op) {
   case nir_intrinsic_load_shader_record_ptr:
   case nir_intrinsic_load_ray_flags:
   case nir_intrinsic_load_ray_object_origin:
   case nir_intrinsic_load_ray_world_origin:
   case nir_intrinsic_load_ray_t_min:
   case nir_intrinsic_load_ray_object_direction:
   case nir_intrinsic_load_ray_world_direction:
   case nir_intrinsic_load_ray_t_max:
   case nir_intrinsic_load_primitive_id:
   case nir_intrinsic_load_instance_id:
   case nir_intrinsic_load_ray_instance_custom_index:
   case nir_intrinsic_load_ray_geometry_index:
   case nir_intrinsic_load_ray_hit_kind:
   case nir_intrinsic_load_ray_world_to_object:
   case nir_intrinsic_load_ray_object_to_world:
   case nir_intrinsic_load_cull_mask:
      return true;
   default:
      return false;
   }
}

/* 阶段 NIR 里被移动的每条系统值都在入口块。返回总条数（0 表示这个阶段本来就没有
 * 可移的系统值，调用方据此判整条库不是空测）。 */
static unsigned
check_moved_sysvals_at_entry(nir_shader *nir, const char *what)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_block *entry = nir_start_block(impl);
   unsigned total = 0;
   unsigned at_entry = 0;

   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

         if (!is_moved_sysval(intr->intrinsic))
            continue;

         total++;
         if (block == entry)
            at_entry++;
      }
   }

   CHECK(at_entry == total,
         "%s: %u of %u moved ray sysval load(s) are outside the entry block",
         what, total - at_entry, total);

   return total;
}


/* ===== 第 2、3 步：生成整条管线并编译 ===== */

/* 生成后不该留下的光追指令 */
static bool
is_rt_intrinsic(nir_intrinsic_op op)
{
   if (strncmp(nir_intrinsic_infos[op].name, "hit_object_", 11) == 0)
      return true;

   switch (op) {
   case nir_intrinsic_trace_ray:
   case nir_intrinsic_report_ray_intersection:
   case nir_intrinsic_execute_callable:
   case nir_intrinsic_ignore_ray_intersection:
   case nir_intrinsic_terminate_ray:
   case nir_intrinsic_rt_trace_ray:
   case nir_intrinsic_rt_execute_callable:
   case nir_intrinsic_rt_resume:
   case nir_intrinsic_load_shader_record_ptr:
   case nir_intrinsic_load_ray_launch_id:
   case nir_intrinsic_load_ray_launch_size:
   case nir_intrinsic_load_ray_flags:
   case nir_intrinsic_load_ray_world_origin:
   case nir_intrinsic_load_ray_world_direction:
   case nir_intrinsic_load_ray_object_origin:
   case nir_intrinsic_load_ray_object_direction:
   case nir_intrinsic_load_ray_t_min:
   case nir_intrinsic_load_ray_t_max:
   case nir_intrinsic_load_ray_hit_kind:
   case nir_intrinsic_load_ray_instance_custom_index:
   case nir_intrinsic_load_ray_geometry_index:
   case nir_intrinsic_load_ray_world_to_object:
   case nir_intrinsic_load_ray_object_to_world:
      return true;
   default:
      return false;
   }
}

static uint32_t
count_rt_intrinsics(nir_shader *nir)
{
   uint32_t count = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                is_rt_intrinsic(nir_instr_as_intrinsic(instr)->intrinsic))
               count++;
         }
      }
   }

   return count;
}

/* 编出的着色器的静态形状：指令条数、暂存区读写与全局读各自的条数。
 *
 * 递归光追的耗时不在栈帧的字节数上（那是 TLS 的 2 的幂分档，见 report_stack_budget），
 * 而在每个候选、每条光线要走一遍的那段代码：命中状态变量与命中属性区落在暂存区里，
 * 三角形候选的每一次命中都要读写一遍。三份计数给出这段代码的静态规模，同一台主机上
 * 可比三角形形状与程序化形状、以及改动前后的同一份形状。统计在预处理之后做，与送进
 * 编译入口的是同一份 NIR。 */
struct shader_shape {
   uint32_t instrs;
   uint32_t scratch_ld;
   uint32_t scratch_st;
   uint32_t global_ld;
   /* 三角形叶子 reserved 字段的 8 B 读（2x32、64 字节对齐、偏移 reserved%64）：
    * OMM 管线必有这 1 条，跳过 OMM 分类的非 OMM 管线必须为 0。 */
   uint32_t reserved_omm_ld;
};

static struct shader_shape
measure_shader_shape(nir_shader *nir)
{
   struct shader_shape shape = {0};

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            shape.instrs++;

            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            switch (intr->intrinsic) {
            case nir_intrinsic_load_scratch:
               shape.scratch_ld++;
               break;
            case nir_intrinsic_store_scratch:
               shape.scratch_st++;
               break;
            case nir_intrinsic_load_global:
            case nir_intrinsic_load_global_2x32:
            case nir_intrinsic_load_global_constant:
               shape.global_ld++;
               if (intr->intrinsic == nir_intrinsic_load_global &&
                   intr->def.num_components == 2 && intr->def.bit_size == 32 &&
                   nir_intrinsic_align_mul(intr) == 64 &&
                   nir_intrinsic_align_offset(intr) ==
                      offsetof(struct pan_bvh_triangle_node, reserved) % 64)
                  shape.reserved_omm_ld++;
               break;
            default:
               break;
            }
         }
      }
   }

   return shape;
}

/* vkray 的描述符集布局：0 号加速结构，1 号存储缓冲。用驱动的入口建。 */
static struct vk_descriptor_set_layout *
create_vkray_set_layout(bool all_rt_stages)
{
   const VkShaderStageFlags as_stages =
      VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_MISS_BIT_KHR |
      VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR |
      VK_SHADER_STAGE_INTERSECTION_BIT_KHR |
      (all_rt_stages ? VK_SHADER_STAGE_CALLABLE_BIT_KHR : 0);
   const VkShaderStageFlags ssbo_stages =
      VK_SHADER_STAGE_RAYGEN_BIT_KHR |
      (all_rt_stages
          ? (VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR |
             VK_SHADER_STAGE_CALLABLE_BIT_KHR)
          : 0);
   const VkDescriptorSetLayoutBinding bindings[] = {
      {
         .binding = 0,
         .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
         .descriptorCount = 1,
         .stageFlags = as_stages,
      },
      {
         .binding = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
         .descriptorCount = 1,
         .stageFlags = ssbo_stages,
      },
   };
   const VkDescriptorSetLayoutCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = ARRAY_SIZE(bindings),
      .pBindings = bindings,
   };
   VkDescriptorSetLayout handle = VK_NULL_HANDLE;
   VkResult result = panvk_per_arch(CreateDescriptorSetLayout)(
      panvk_device_to_handle(&offline->dev), &info, NULL, &handle);

   CHECK(result == VK_SUCCESS, "vkCreateDescriptorSetLayout returned %d",
         result);
   if (result != VK_SUCCESS)
      return NULL;

   return vk_descriptor_set_layout_from_handle(handle);
}

/* ===== 第 4 步：在主机上执行生成的着色器 ===== */

/* vkray 的光追场景，按本驱动的 BVH 格式（bvh/pan_bvh.h）在一块模拟的 GPU 内存里
 * 手工搭出，内容与 vkray.c 的光追管线组场景逐项相同：
 *   - 底层结构 0：两份几何各一个三角形，几何 0 (0,0,0)、(1,0,0)、(0,1,0) 带
 *     VK_GEOMETRY_OPAQUE_BIT_KHR，几何 1 (1,0,0)、(1,1,0)、(0,1,0) 不带；
 *   - 底层结构 1：一个 AABB (0.25,0.25,-0.25)～(0.75,0.75,0.25)，不带不透明标志；
 *   - 顶层结构：4 个实例 {自定义号, 掩码, 底层结构, 缩放, 平移}：
 *     {10, 0x01, 0, 1, (0,0,5)}、{11, 0x02, 0, 2, (2,0,6)}、{12, 0x01, 1, 1, (0,2,4)}、
 *     {13, 0x04, 0, 0.5, (0,0,3)}；实例 12 的着色器表记录偏移为 2，实例标志全为 0。
 * 结点的写法与编码器相同（bvh/encode.comp）：实例的 sbt_offset_and_flags 在实例标志
 * 为 0 时带 PAN_INSTANCE_NO_FORCE_NOT_OPAQUE，几何号的最高位是几何的不透明标志；
 * 结点号相对各自结构的 bvh 基址，取法与 panvk_rt_dispatch_test 的参照场景相同。 */
#define EXEC_SCENE_BASE  0x100000000ull
#define EXEC_SCENE_SIZE  0x3000u
#define EXEC_TLAS_ADDR   (EXEC_SCENE_BASE + 0x0000u)
#define EXEC_BLAS0_ADDR  (EXEC_SCENE_BASE + 0x1000u)
#define EXEC_BLAS1_ADDR  (EXEC_SCENE_BASE + 0x2000u)
#define EXEC_BVH_OFFSET  128u

#define EXEC_SBT_BASE    0x200000000ull
#define EXEC_SBT_SIZE    0x200u
#define EXEC_TABLE_BASE  0x300000000ull

/* vkray 的着色器表：每条记录 48 字节（32 字节句柄加应用数据，按句柄对齐 16 取整），
 * 四条表的基址按 shaderGroupBaseAlignment 32 对齐，依次放在一块缓冲里；命中记录在
 * 句柄之后写标签 0x11、0x22、0x33（HG0、HG1、HG2）。 */
#define EXEC_SBT_STRIDE   48u
#define EXEC_SBT_RAYGEN   0u
#define EXEC_SBT_MISS     64u
#define EXEC_SBT_HIT      160u
#define EXEC_SBT_CALLABLE 320u

#define EXEC_RAYS    256u
#define EXEC_REC     8u
#define EXEC_PREFILL 0xdeadbeefu

struct exec_instance {
   uint32_t id, mask, blas;
   float scale, tx, ty, tz;
   uint32_t sbt_offset;
};

static const struct exec_instance exec_instances[4] = {
   {10u, 0x01u, 0u, 1.0f, 0.0f, 0.0f, 5.0f, 0u},
   {11u, 0x02u, 0u, 2.0f, 2.0f, 0.0f, 6.0f, 0u},
   {12u, 0x01u, 1u, 1.0f, 0.0f, 2.0f, 4.0f, 2u},
   {13u, 0x04u, 0u, 0.5f, 0.0f, 0.0f, 3.0f, 0u},
};

static uint64_t exec_scene_storage[EXEC_SCENE_SIZE / 8];
static uint64_t exec_sbt_storage[EXEC_SBT_SIZE / 8];
static struct panvk_rt_trace_table exec_table;
static uint32_t exec_records[EXEC_RAYS * EXEC_REC];
/* 完整管线 A 遍的记录，ser_chit 一例的参照（见 exec_run_ser_chit） */
static uint32_t exec_records_ref[EXEC_RAYS * EXEC_REC];

static void *
exec_scene_at(uint64_t addr)
{
   return (uint8_t *)exec_scene_storage + (addr - EXEC_SCENE_BASE);
}

static vk_aabb
exec_aabb(float x0, float y0, float z0, float x1, float y1, float z1)
{
   vk_aabb a = {{x0, y0, z0}, {x1, y1, z1}};
   return a;
}

/* 一个 box32：前 count 个儿子有效，其余写无效结点号与 NaN 包围盒 */
static void
exec_init_box(struct pan_bvh_box32_node *box, unsigned count,
              const uint32_t *children, const vk_aabb *boxes)
{
   memset(box, 0, sizeof(*box));
   for (unsigned i = 0; i < 4; i++) {
      box->children[i] = i < count ? children[i] : PAN_BVH_INVALID_NODE;
      box->coords[i] =
         i < count ? boxes[i] : exec_aabb(NAN, NAN, NAN, NAN, NAN, NAN);
   }
}

static void
exec_build_scene(void)
{
   memset(exec_scene_storage, 0, sizeof(exec_scene_storage));

   /* 底层结构 0：根 box32 两个儿子，两个三角形叶在 bvh 基址后 128、192 字节 */
   {
      struct pan_accel_struct_header *hdr = exec_scene_at(EXEC_BLAS0_ADDR);
      const uint64_t bvh = EXEC_BLAS0_ADDR + EXEC_BVH_OFFSET;
      static const float verts[2][3][3] = {
         {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}},
         {{1, 0, 0}, {1, 1, 0}, {0, 1, 0}},
      };
      const uint32_t children[2] = {
         PAN_BVH_PACK_NODE_ID(128u, pan_bvh_node_triangle),
         PAN_BVH_PACK_NODE_ID(192u, pan_bvh_node_triangle),
      };
      const vk_aabb boxes[2] = {exec_aabb(0, 0, 0, 1, 1, 0),
                                exec_aabb(0, 0, 0, 1, 1, 0)};

      hdr->bvh_offset = EXEC_BVH_OFFSET;
      hdr->geometry_type = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
      exec_init_box(exec_scene_at(bvh), 2, children, boxes);

      for (unsigned g = 0; g < 2; g++) {
         struct pan_bvh_triangle_node *tri =
            exec_scene_at(bvh + PAN_BVH_ID_TO_OFFSET(children[g]));

         memcpy(tri->coords, verts[g], sizeof(verts[g]));
         tri->triangle_id = 0;
         tri->geometry_id_and_flags = g | (g == 0 ? VK_GEOMETRY_OPAQUE : 0);
      }
   }

   /* 底层结构 1：根 box32 一个 AABB 叶 */
   {
      struct pan_accel_struct_header *hdr = exec_scene_at(EXEC_BLAS1_ADDR);
      const uint64_t bvh = EXEC_BLAS1_ADDR + EXEC_BVH_OFFSET;
      const uint32_t child = PAN_BVH_PACK_NODE_ID(128u, pan_bvh_node_aabb);
      const vk_aabb box = exec_aabb(0.25f, 0.25f, -0.25f, 0.75f, 0.75f, 0.25f);

      hdr->bvh_offset = EXEC_BVH_OFFSET;
      hdr->geometry_type = VK_GEOMETRY_TYPE_AABBS_KHR;
      exec_init_box(exec_scene_at(bvh), 1, &child, &box);

      struct pan_bvh_aabb_node *aabb =
         exec_scene_at(bvh + PAN_BVH_ID_TO_OFFSET(child));

      aabb->primitive_id = 0;
      aabb->geometry_id_and_flags = 0;
   }

   /* 顶层结构：根 box32 四个实例叶 */
   {
      struct pan_accel_struct_header *hdr = exec_scene_at(EXEC_TLAS_ADDR);
      const uint64_t bvh = EXEC_TLAS_ADDR + EXEC_BVH_OFFSET;
      uint32_t children[4];
      vk_aabb boxes[4];

      hdr->bvh_offset = EXEC_BVH_OFFSET;
      hdr->geometry_type = VK_GEOMETRY_TYPE_INSTANCES_KHR;

      for (unsigned i = 0; i < 4; i++) {
         const struct exec_instance *in = &exec_instances[i];
         const float s = in->scale;

         children[i] =
            PAN_BVH_PACK_NODE_ID(128u + 128u * i, pan_bvh_node_instance);
         if (in->blas == 0)
            boxes[i] = exec_aabb(in->tx, in->ty, in->tz, in->tx + s,
                                 in->ty + s, in->tz);
         else
            boxes[i] = exec_aabb(in->tx + 0.25f * s, in->ty + 0.25f * s,
                                 in->tz - 0.25f * s, in->tx + 0.75f * s,
                                 in->ty + 0.75f * s, in->tz + 0.25f * s);

         struct pan_bvh_instance_node *node =
            exec_scene_at(bvh + PAN_BVH_ID_TO_OFFSET(children[i]));
         const uint64_t blas = in->blas == 0 ? EXEC_BLAS0_ADDR : EXEC_BLAS1_ADDR;

         memset(node, 0, sizeof(*node));
         node->bvh_ptr = PAN_BVH_ADDR_TO_NODE(blas + EXEC_BVH_OFFSET);
         node->bvh_offset = EXEC_BVH_OFFSET;
         node->custom_instance_and_mask = in->id | (in->mask << 24);
         node->sbt_offset_and_flags =
            in->sbt_offset | PAN_INSTANCE_NO_FORCE_NOT_OPAQUE;
         node->instance_id = i;

         /* 物体到世界：缩放后平移；世界到物体是它的逆 */
         node->otw_matrix.values[0][0] = s;
         node->otw_matrix.values[1][1] = s;
         node->otw_matrix.values[2][2] = s;
         node->otw_matrix.values[0][3] = in->tx;
         node->otw_matrix.values[1][3] = in->ty;
         node->otw_matrix.values[2][3] = in->tz;
         node->wto_matrix.values[0][0] = 1.0f / s;
         node->wto_matrix.values[1][1] = 1.0f / s;
         node->wto_matrix.values[2][2] = 1.0f / s;
         node->wto_matrix.values[0][3] = -in->tx / s;
         node->wto_matrix.values[1][3] = -in->ty / s;
         node->wto_matrix.values[2][3] = -in->tz / s;
      }

      exec_init_box(exec_scene_at(bvh), 4, children, boxes);
   }
}

/* 着色器表与派发表。组号的次序与 vkray 相同：0 光线生成、1～2 未命中、3～5 命中组
 * HG0～HG2、6 可调用（单体管线没有可调用组）。 */
static void
exec_build_tables(const struct panvk_rt_pipeline *pipeline)
{
   uint8_t *sbt = (uint8_t *)exec_sbt_storage;
   const bool has_callable = pipeline->group_count > 6;

   memset(exec_sbt_storage, 0, sizeof(exec_sbt_storage));

   panvk_rt_write_handle(pipeline->groups[0].handle, sbt + EXEC_SBT_RAYGEN);
   for (unsigned k = 0; k < 2; k++)
      panvk_rt_write_handle(pipeline->groups[1 + k].handle,
                            sbt + EXEC_SBT_MISS + k * EXEC_SBT_STRIDE);
   for (unsigned k = 0; k < 3; k++) {
      uint8_t *rec = sbt + EXEC_SBT_HIT + k * EXEC_SBT_STRIDE;
      const uint32_t tag = 0x11u * (k + 1);

      panvk_rt_write_handle(pipeline->groups[3 + k].handle, rec);
      memcpy(rec + PANVK_RT_GROUP_HANDLE_SIZE, &tag, sizeof(tag));
   }
   if (has_callable)
      panvk_rt_write_handle(pipeline->groups[6].handle,
                            sbt + EXEC_SBT_CALLABLE);

   exec_table.cmd = (VkTraceRaysIndirectCommand2KHR){
      .raygenShaderRecordAddress = EXEC_SBT_BASE + EXEC_SBT_RAYGEN,
      .raygenShaderRecordSize = EXEC_SBT_STRIDE,
      .missShaderBindingTableAddress = EXEC_SBT_BASE + EXEC_SBT_MISS,
      .missShaderBindingTableSize = 2 * EXEC_SBT_STRIDE,
      .missShaderBindingTableStride = EXEC_SBT_STRIDE,
      .hitShaderBindingTableAddress = EXEC_SBT_BASE + EXEC_SBT_HIT,
      .hitShaderBindingTableSize = 3 * EXEC_SBT_STRIDE,
      .hitShaderBindingTableStride = EXEC_SBT_STRIDE,
      .callableShaderBindingTableAddress =
         has_callable ? EXEC_SBT_BASE + EXEC_SBT_CALLABLE : 0,
      .callableShaderBindingTableSize = has_callable ? EXEC_SBT_STRIDE : 0,
      .callableShaderBindingTableStride = has_callable ? EXEC_SBT_STRIDE : 0,
      .width = 16,
      .height = 16,
      .depth = 1,
   };
   exec_table.continuation_state = 0;
}

/* 一遍光线：vkray.c 的 vkray_rtp_passes 与 vkray_rtp_pass_flat_A 的同名项（光线标志、
 * 实例掩码、tmax 与期望的整数校验和，16×16 网格）。 */
struct exec_pass {
   const char *name;
   uint32_t flags;
   uint32_t mask;
   float tmax;
   uint32_t checksum;
};

static const struct exec_pass exec_passes_full[] = {
   {"A_none", 0x000u, 0xffu, 100.0f, 544981399u},
   {"B_mask01", 0x000u, 0x01u, 100.0f, 111185850u},
   {"C_cull_back", 0x010u, 0xffu, 100.0f, 365836u},
   {"E_skip_procedural", 0x200u, 0xffu, 100.0f, 544615563u},
   {"F_skip_triangles", 0x100u, 0xffu, 100.0f, 365836u},
   {"G_cull_non_opaque", 0x080u, 0xffu, 100.0f, 555220733u},
   {"H_tmax_4_5", 0x000u, 0xffu, 4.5f, 42993013u},
   {"I_force_opaque_first_hit", 0x005u, 0x01u, 100.0f, 111185850u},
   {"J_skip_closest_hit", 0x008u, 0xffu, 100.0f, 4294967240u},
};

static const struct exec_pass exec_passes_flat[] = {
   {"flat_A", 0x000u, 0xffu, 100.0f, 2257399u},
};

/* A 遍里几条有代表性的记录（vkray 的同一小节）：主光线打中 HG0 后
 * 发第二条光线并调用可调用着色器（光线 2、8、0），打中 HG1（光线 19、17），打中
 * HG2 的 AABB（光线 145），未命中（光线 4）。单体管线的 HG0 不发光线，第 7 个字为 0。
 * 第 5 个字是命中 t 的浮点位模式。 */
struct exec_ray_expect {
   uint32_t ray;
   uint32_t rec[EXEC_REC];
   bool second_ray;
};

static const struct exec_ray_expect exec_rays_a[] = {
   {2, {1, 10, 0, 0, 0, 0x40a00000u, 0x11ff, 0x1500ff}, true},
   {19, {1, 10, 0, 0, 1, 0x40a00000u, 0x22ff, 0}, false},
   {8, {1, 11, 1, 0, 0, 0x40c00000u, 0x11ff, 0x1700ff}, true},
   {0, {1, 13, 3, 0, 0, 0x40400000u, 0x11ff, 0x1b000a}, true},
   {17, {1, 13, 3, 0, 1, 0x40400000u, 0x22ff, 0}, false},
   {145, {2, 12, 2, 0, 0, 0x40700000u, 0x3305, 0}, false},
   {4, {0, 0, 0, 0, 0, 0, 0, 0}, false},
};

/* vkray.c 的 rtp_settle 里的整数校验和：每条记录除第 5 个字（命中 t）外，
 * 第 k 个字乘 k + 1 累加，按 32 位回绕。 */
static uint32_t
exec_checksum_n(const uint32_t *rec, uint32_t rays)
{
   uint32_t sum = 0;

   for (uint32_t r = 0; r < rays; r++) {
      for (uint32_t k = 0; k < EXEC_REC; k++) {
         if (k != 5)
            sum = (uint32_t)(sum + (uint64_t)(k + 1) * rec[r * EXEC_REC + k]);
      }
   }

   return sum;
}

static uint32_t
exec_checksum(const uint32_t *rec)
{
   return exec_checksum_n(rec, EXEC_RAYS);
}

/* 运行一遍光线：每条光线一个调用（工作组 16×1×1，16 个工作组），读回记录缓冲，核对
 * 校验和、预填值是否全部被改写、暂存区访问是否都落在声明范围之内。 */
static void
exec_run_pass(const char *pipeline_name, struct panvk_nir_exec *exec,
              const struct exec_pass *pass, bool flat)
{
   const uint32_t errors = exec->errors;
   const uint32_t oob = exec->scratch_oob;

   for (uint32_t i = 0; i < EXEC_RAYS * EXEC_REC; i++)
      exec_records[i] = EXEC_PREFILL;

   memset(exec->push, 0, sizeof(exec->push));
   memcpy(exec->push + 0, &pass->tmax, 4);
   memcpy(exec->push + 4, &pass->mask, 4);
   memcpy(exec->push + 8, &pass->flags, 4);

   const uint64_t table_addr = EXEC_TABLE_BASE;
   memcpy(exec->push + SYSVALS_PUSH_CONST_BASE +
             offsetof(struct panvk_compute_sysvals, rt_table_addr),
          &table_addr, sizeof(table_addr));

   exec->num_workgroups[0] = EXEC_RAYS / PANVK_RT_MONOLITHIC_LOCAL_SIZE;
   exec->num_workgroups[1] = 1;
   exec->num_workgroups[2] = 1;
   exec->steps = 0;

   uint32_t failed_rays = 0;

   for (uint32_t wg = 0; wg < exec->num_workgroups[0]; wg++) {
      for (uint32_t l = 0; l < PANVK_RT_MONOLITHIC_LOCAL_SIZE; l++) {
         const uint32_t wg_id[3] = {wg, 0, 0};
         const uint32_t local[3] = {l, 0, 0};

         if (!panvk_nir_exec_invocation(exec, wg_id, local))
            failed_rays++;
      }
   }

   uint32_t untouched = 0;

   for (uint32_t r = 0; r < EXEC_RAYS; r++) {
      bool all = true;

      for (uint32_t k = 0; k < EXEC_REC; k++)
         all = all && exec_records[r * EXEC_REC + k] == EXEC_PREFILL;
      untouched += all;
   }

   const uint32_t sum = exec_checksum(exec_records);

   printf("exec %s %s: checksum=%u expect=%u untouched=%u failed_rays=%u "
          "scratch_oob=%u scratch_high=%u steps=%" PRIu64 " scratch_ld=%" PRIu64
          " scratch_st=%" PRIu64 "\n",
          pipeline_name, pass->name, sum, pass->checksum, untouched,
          failed_rays, exec->scratch_oob - oob, exec->scratch_high,
          exec->steps, exec->scratch_loads, exec->scratch_stores);

   CHECK(sum == pass->checksum && untouched == 0 && failed_rays == 0 &&
            exec->errors == errors && exec->scratch_oob == oob,
         "%s %s: checksum %u (expect %u), %u untouched record(s), %u failed "
         "ray(s), %u scratch access(es) out of bounds; first error: %s",
         pipeline_name, pass->name, sum, pass->checksum, untouched,
         failed_rays, exec->scratch_oob - oob,
         exec->errors != errors ? exec->first_error : "none");

   if (strcmp(pass->name, "A_none") != 0 && strcmp(pass->name, "flat_A") != 0)
      return;

   for (unsigned i = 0; i < ARRAY_SIZE(exec_rays_a); i++) {
      const struct exec_ray_expect *e = &exec_rays_a[i];
      const uint32_t *got = &exec_records[e->ray * EXEC_REC];
      uint32_t want[EXEC_REC];

      memcpy(want, e->rec, sizeof(want));
      if (flat && e->second_ray)
         want[7] = 0;

      /* 与 vkray 的 rtp_settle 相同：命中 t（第 5 个字）相差不超过 1e-5，其余逐字相同 */
      float got_t, want_t;
      memcpy(&got_t, &got[5], sizeof(got_t));
      memcpy(&want_t, &want[5], sizeof(want_t));

      bool same = fabsf(got_t - want_t) <= 1e-5f;
      for (uint32_t k = 0; k < EXEC_REC; k++)
         same = same && (k == 5 || got[k] == want[k]);

      CHECK(same,
            "%s %s ray %u: got 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x "
            "0x%08x 0x%08x want 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x "
            "0x%08x 0x%08x",
            pipeline_name, pass->name, e->ray, got[0], got[1], got[2], got[3],
            got[4], got[5], got[6], got[7], want[0], want[1], want[2],
            want[3], want[4], want[5], want[6], want[7]);
   }
}

/* 按拆片派发的方式运行一遍：16×16 网格折成 8×2×1 的二维工作组网格，拆成带非零
 * base_workgroup_id（含 x、y 偏移）的三块长方体再加一块末尾越界长方体，每块硬件组号
 * 都从 (0, 0, 0) 起算。结果与不拆时逐条一致，越界块不写坏任何记录。 */
static void
exec_run_pass_split(const char *pipeline_name, struct panvk_nir_exec *exec,
                    const struct exec_pass *pass, bool flat)
{
   static const struct {
      uint32_t base_x, base_y;
      uint32_t size_x, size_y;
   } boxes[] = {
      {0, 0, 5, 1},
      {5, 0, 3, 1},
      {0, 1, 8, 1},
      {0, 2, 1, 1}, /* 越界尾块：线性下标 256..271，必须被入口越界判定挡掉 */
   };
   const uint32_t errors = exec->errors;
   const uint32_t oob = exec->scratch_oob;

   for (uint32_t i = 0; i < EXEC_RAYS * EXEC_REC; i++)
      exec_records[i] = EXEC_PREFILL;

   memset(exec->push, 0, sizeof(exec->push));
   memcpy(exec->push + 0, &pass->tmax, 4);
   memcpy(exec->push + 4, &pass->mask, 4);
   memcpy(exec->push + 8, &pass->flags, 4);

   const uint64_t table_addr = EXEC_TABLE_BASE;
   memcpy(exec->push + SYSVALS_PUSH_CONST_BASE +
             offsetof(struct panvk_compute_sysvals, rt_table_addr),
          &table_addr, sizeof(table_addr));

   exec->num_workgroups[0] = 8;
   exec->num_workgroups[1] = 2;
   exec->num_workgroups[2] = 1;
   exec->steps = 0;

   uint32_t failed_rays = 0;

   for (unsigned b = 0; b < ARRAY_SIZE(boxes); b++) {
      exec->base_workgroup_id[0] = boxes[b].base_x;
      exec->base_workgroup_id[1] = boxes[b].base_y;
      exec->base_workgroup_id[2] = 0;

      for (uint32_t wy = 0; wy < boxes[b].size_y; wy++) {
         for (uint32_t wx = 0; wx < boxes[b].size_x; wx++) {
            for (uint32_t l = 0; l < PANVK_RT_MONOLITHIC_LOCAL_SIZE; l++) {
               const uint32_t wg_id[3] = {wx, wy, 0};
               const uint32_t local[3] = {l, 0, 0};

               if (!panvk_nir_exec_invocation(exec, wg_id, local))
                  failed_rays++;
            }
         }
      }
   }

   exec->base_workgroup_id[0] = 0;
   exec->base_workgroup_id[1] = 0;
   exec->base_workgroup_id[2] = 0;

   uint32_t untouched = 0;

   for (uint32_t r = 0; r < EXEC_RAYS; r++) {
      bool all = true;

      for (uint32_t k = 0; k < EXEC_REC; k++)
         all = all && exec_records[r * EXEC_REC + k] == EXEC_PREFILL;
      untouched += all;
   }

   const uint32_t sum = exec_checksum(exec_records);

   printf("exec %s %s_split: checksum=%u expect=%u untouched=%u failed_rays=%u "
          "scratch_oob=%u scratch_high=%u steps=%" PRIu64 " scratch_ld=%" PRIu64
          " scratch_st=%" PRIu64 "\n",
          pipeline_name, pass->name, sum, pass->checksum, untouched,
          failed_rays, exec->scratch_oob - oob, exec->scratch_high,
          exec->steps, exec->scratch_loads, exec->scratch_stores);

   CHECK(sum == pass->checksum && untouched == 0 && failed_rays == 0 &&
            exec->errors == errors && exec->scratch_oob == oob,
         "%s %s_split: checksum %u (expect %u), %u untouched record(s), %u "
         "failed ray(s), %u scratch access(es) out of bounds; first error: %s",
         pipeline_name, pass->name, sum, pass->checksum, untouched,
         failed_rays, exec->scratch_oob - oob,
         exec->errors != errors ? exec->first_error : "none");

   for (unsigned i = 0; i < ARRAY_SIZE(exec_rays_a); i++) {
      const struct exec_ray_expect *e = &exec_rays_a[i];
      const uint32_t *got = &exec_records[e->ray * EXEC_REC];
      uint32_t want[EXEC_REC];

      memcpy(want, e->rec, sizeof(want));
      if (flat && e->second_ray)
         want[7] = 0;

      float got_t, want_t;
      memcpy(&got_t, &got[5], sizeof(got_t));
      memcpy(&want_t, &want[5], sizeof(want_t));

      bool same = fabsf(got_t - want_t) <= 1e-5f;
      for (uint32_t k = 0; k < EXEC_REC; k++)
         same = same && (k == 5 || got[k] == want[k]);

      CHECK(same,
            "%s %s_split ray %u: got 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x "
            "0x%08x 0x%08x want 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x "
            "0x%08x 0x%08x",
            pipeline_name, pass->name, e->ray, got[0], got[1], got[2], got[3],
            got[4], got[5], got[6], got[7], want[0], want[1], want[2],
            want[3], want[4], want[5], want[6], want[7]);
   }
}

/* 在主机上执行预处理之后的管线着色器：场景、着色器表、派发表与记录缓冲按 vkray
 * 搭好，逐遍运行光线并核对。暂存区按着色器声明的 scratch_size 分配，每个调用开始时
 * 填 0xa5，没写就读的值因此会改变结果。 */
static void
exec_pipeline(const struct test_pipeline *desc,
              const struct panvk_rt_pipeline *pipeline, nir_shader *nir,
              bool flat)
{
   exec_build_scene();
   exec_build_tables(pipeline);

   struct panvk_nir_exec exec = {
      .shader = nir,
      .regions = {
         {EXEC_SCENE_BASE, sizeof(exec_scene_storage),
          (uint8_t *)exec_scene_storage, "scene"},
         {EXEC_SBT_BASE, sizeof(exec_sbt_storage),
          (uint8_t *)exec_sbt_storage, "shader binding table"},
         {EXEC_TABLE_BASE, sizeof(exec_table), (uint8_t *)&exec_table,
          "trace rays command"},
      },
      .region_count = 3,
      .bindings = {
         {.set = 0, .binding = 0, .address = EXEC_TLAS_ADDR},
         {.set = 0, .binding = 1, .data = (uint8_t *)exec_records,
          .size = sizeof(exec_records)},
      },
      .binding_count = 2,
      .scratch_fill = 0xa5,
   };

   const bool ready = panvk_nir_exec_init(&exec);

   CHECK(ready, "%s: interpreter init failed", desc->name);
   if (!ready)
      return;

   printf("exec %s: %u byte(s) of scratch declared\n", desc->name,
          nir->scratch_size);

   const struct exec_pass *passes = flat ? exec_passes_flat : exec_passes_full;
   const unsigned pass_count =
      flat ? ARRAY_SIZE(exec_passes_flat) : ARRAY_SIZE(exec_passes_full);

   for (unsigned i = 0; i < pass_count; i++) {
      exec_run_pass(desc->name, &exec, &passes[i], flat);

      /* A 遍的记录留给 ser_chit 一例当参照（vkray 的 -ser 组用 rtp_A 的记录） */
      if (i == 0 && !flat)
         memcpy(exec_records_ref, exec_records, sizeof(exec_records_ref));
   }

   exec_run_pass_split(desc->name, &exec, &passes[0], flat);

   panvk_nir_exec_finish(&exec);
}

/* 在主机解释器上执行 ser_chit 管线（命中对象在循环调度路径上）。
 *
 * 参照是完整管线（rtp_hg0.rchit）的 A 遍记录：ser_chit 只换掉 HG0 的最近命中，其余
 * 阶段与组相同，前 7 个字因此逐条相同，第 8 个字是完整管线那一个去掉可调用着色器
 * 写下的高 16 位（vkray 的 ser_chit 判据）。这条覆盖命中对象与 trace_ray 的等价
 * （期望值第 4 条）：第二条光线经 hit_object_trace_ray 遍历、经
 * hit_object_execute_shader 跑到未命中或 HG2 的最近命中，写出的载荷与 trace_ray
 * 一样。 */
static void
exec_run_ser_chit(const struct test_pipeline *desc,
                  const struct panvk_rt_pipeline *pipeline, nir_shader *nir)
{
   exec_build_scene();
   exec_build_tables(pipeline);

   struct panvk_nir_exec exec = {
      .shader = nir,
      .regions = {
         {EXEC_SCENE_BASE, sizeof(exec_scene_storage),
          (uint8_t *)exec_scene_storage, "scene"},
         {EXEC_SBT_BASE, sizeof(exec_sbt_storage),
          (uint8_t *)exec_sbt_storage, "shader binding table"},
         {EXEC_TABLE_BASE, sizeof(exec_table), (uint8_t *)&exec_table,
          "trace rays command"},
      },
      .region_count = 3,
      .bindings = {
         {.set = 0, .binding = 0, .address = EXEC_TLAS_ADDR},
         {.set = 0, .binding = 1, .data = (uint8_t *)exec_records,
          .size = sizeof(exec_records)},
      },
      .binding_count = 2,
      .scratch_fill = 0xa5,
   };

   const bool ready = panvk_nir_exec_init(&exec);

   CHECK(ready, "%s: interpreter init failed", desc->name);
   if (!ready)
      return;

   printf("exec %s: %u byte(s) of scratch declared\n", desc->name,
          nir->scratch_size);

   /* A 遍（vkray 的 pass A：标志 0、掩码 0xff、tmax 100）。不按完整管线的校验和判：
    * ser_chit 的第 8 个字与完整管线不同，逐条比记录。 */
   const struct exec_pass *pass = &exec_passes_full[0];
   const uint32_t errors = exec.errors;
   const uint32_t oob = exec.scratch_oob;

   for (uint32_t i = 0; i < EXEC_RAYS * EXEC_REC; i++)
      exec_records[i] = EXEC_PREFILL;

   memset(exec.push, 0, sizeof(exec.push));
   memcpy(exec.push + 0, &pass->tmax, 4);
   memcpy(exec.push + 4, &pass->mask, 4);
   memcpy(exec.push + 8, &pass->flags, 4);

   const uint64_t table_addr = EXEC_TABLE_BASE;
   memcpy(exec.push + SYSVALS_PUSH_CONST_BASE +
             offsetof(struct panvk_compute_sysvals, rt_table_addr),
          &table_addr, sizeof(table_addr));

   exec.num_workgroups[0] = EXEC_RAYS / PANVK_RT_MONOLITHIC_LOCAL_SIZE;
   exec.num_workgroups[1] = 1;
   exec.num_workgroups[2] = 1;
   exec.steps = 0;

   uint32_t failed_rays = 0;

   for (uint32_t wg = 0; wg < exec.num_workgroups[0]; wg++) {
      for (uint32_t l = 0; l < PANVK_RT_MONOLITHIC_LOCAL_SIZE; l++) {
         const uint32_t wg_id[3] = {wg, 0, 0};
         const uint32_t local[3] = {l, 0, 0};

         if (!panvk_nir_exec_invocation(&exec, wg_id, local))
            failed_rays++;
      }
   }

   CHECK(failed_rays == 0 && exec.errors == errors && exec.scratch_oob == oob,
         "%s: failed_rays=%u errors=%u scratch_oob=%u first_error=%s",
         desc->name, failed_rays, exec.errors - errors, exec.scratch_oob - oob,
         exec.errors != errors ? exec.first_error : "none");

   uint32_t bad = 0;

   for (uint32_t r = 0; r < EXEC_RAYS; r++) {
      const uint32_t *got = &exec_records[r * EXEC_REC];
      const uint32_t *ref = &exec_records_ref[r * EXEC_REC];
      uint32_t want[EXEC_REC];

      memcpy(want, ref, sizeof(want));
      want[7] &= 0xffffu;

      bool same = true;

      for (uint32_t k = 0; k < EXEC_REC; k++)
         same = same && got[k] == want[k];

      if (!same) {
         bad++;
         if (bad <= 4) {
            printf("exec %s ray %u: got 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x "
                   "0x%08x 0x%08x 0x%08x want 0x%08x 0x%08x 0x%08x 0x%08x "
                   "0x%08x 0x%08x 0x%08x 0x%08x\n",
                   desc->name, r, got[0], got[1], got[2], got[3], got[4],
                   got[5], got[6], got[7], want[0], want[1], want[2], want[3],
                   want[4], want[5], want[6], want[7]);
         }
      }
   }

   printf("exec %s: rays=%u mismatched=%u scratch_high=%u steps=%" PRIu64
          " scratch_ld=%" PRIu64 " scratch_st=%" PRIu64 "\n",
          desc->name, EXEC_RAYS, bad, exec.scratch_high, exec.steps,
          exec.scratch_loads, exec.scratch_stores);
   CHECK(bad == 0, "%s: %u of %u record(s) differ from the full pipeline",
         desc->name, bad, EXEC_RAYS);

   panvk_nir_exec_finish(&exec);
}

/* 深度 15 的递归最近命中在解释器上跑满 15 层。
 *
 * 为什么单开一份：`rec_tri_trace*` 一族的静态形状（每层帧、栈容量、TLS 档）由
 * report_stack_budget 按编译结果核对，但那条路径从来不执行——栈容量够不够只有跑一遍
 * 才知道。开发板上 `recursiveTraces_tri_15` 四次都在同一个时刻丢设备（24.3 s），同深
 * 度的 AABB_15 反而通过。要核的是"深度 15 的三角形真形状在解释器里跑完、栈高水位
 * 不超容量"。
 *
 * 形状：dispatch 16 条光线（一个工作组），每条光线命中之后由最近命中再发一条与进来
 * 的那一条相同的光线（spv_rec_chit），层号到 15 停，于是同一份代码被调用 15 层、每次
 * 调用都压一层帧加一个 16 字节返回项。场景与着色器表沿用 vkray 那一套（命中记录指向
 * 组 2）。
 *
 * 判据三条：
 *   1. 每条命中的光线都记到第 15 层（载荷第 8 个记录字，见 spv_rec_chit）；
 *   2. 暂存区没有一次越界访问 —— 栈写到声明的范围之外时解释器记 scratch_oob 并丢弃；
 *   3. 栈窗口 [0, capacity) 的高水位不超过栈容量。
 *
 * 解释器每个调用有指令上限（max_steps），生成的循环不终止时按错误结束而不是挂住，
 * 因此这一条同时能抓住"调度循环不退出"。 */

/* 这一份的 dispatch 尺寸：一个工作组，16 条光线 */
#define EXEC_REC_RAYS PANVK_RT_MONOLITHIC_LOCAL_SIZE

/* 着色器表与派发表：0 号光线生成、1 号未命中、命中记录 0 号指向组 2（那一份管线的
 * 15 个三角形命中组都是同一份代码的同一个模块，实例的 sbt offset 全为 0，几何号也
 * 只有 0，因此每一层都落在 0 号命中记录上）。 */
static void
exec_build_rec_tables(const struct panvk_rt_pipeline *pipeline)
{
   uint8_t *sbt = (uint8_t *)exec_sbt_storage;
   const uint32_t tag = 0x11u;

   memset(exec_sbt_storage, 0, sizeof(exec_sbt_storage));

   panvk_rt_write_handle(pipeline->groups[0].handle, sbt + EXEC_SBT_RAYGEN);
   panvk_rt_write_handle(pipeline->groups[1].handle, sbt + EXEC_SBT_MISS);

   uint8_t *rec = sbt + EXEC_SBT_HIT;

   panvk_rt_write_handle(pipeline->groups[2].handle, rec);
   memcpy(rec + PANVK_RT_GROUP_HANDLE_SIZE, &tag, sizeof(tag));

   exec_table.cmd = (VkTraceRaysIndirectCommand2KHR){
      .raygenShaderRecordAddress = EXEC_SBT_BASE + EXEC_SBT_RAYGEN,
      .raygenShaderRecordSize = EXEC_SBT_STRIDE,
      .missShaderBindingTableAddress = EXEC_SBT_BASE + EXEC_SBT_MISS,
      .missShaderBindingTableSize = EXEC_SBT_STRIDE,
      .missShaderBindingTableStride = EXEC_SBT_STRIDE,
      .hitShaderBindingTableAddress = EXEC_SBT_BASE + EXEC_SBT_HIT,
      .hitShaderBindingTableSize = EXEC_SBT_STRIDE,
      .hitShaderBindingTableStride = EXEC_SBT_STRIDE,
      .width = EXEC_REC_RAYS,
      .height = 1,
      .depth = 1,
   };
   exec_table.continuation_state = 0;
}

/* 三族可执行深度 15 递归用例（rec_tri_deep15／rec_tail15／rec_ho15，同一 vkray 场景
 * 与 A 遍参数）的固定记录校验和基线（逐条 16 条光线、每条 8 字记录）。直跑与跨包
 * 续跑都断言这个常量，避免两边同时回归时只互相比对仍假通过。
 *
 * rec_tri_trace15 未纳入解释器执行：它的最近命中是 hit object 版 spv_ser_chit，
 * 写记录的协议与 rec_chit 族不同，现有 vkray 场景/记录夹具只对 rec_chit 族定义；
 * 该管线仍做静态形状、容量/TLS 上限与 v10 二进制生成核对，固定校验和基线因此挂在
 * 同一递归形状的三族可执行用例上。 */
#define EXEC_REC_DEEP15_CHECKSUM 388750u

static void
exec_run_rec_deep(const struct test_pipeline *desc,
                  const struct panvk_rt_pipeline *pipeline, nir_shader *nir)
{
   const uint32_t capacity =
      panvk_nir_rt_calls_stack_capacity(pipeline, desc->depth, false);

   exec_build_scene();
   exec_build_rec_tables(pipeline);

   struct panvk_nir_exec exec = {
      .shader = nir,
      .regions = {
         {EXEC_SCENE_BASE, sizeof(exec_scene_storage),
          (uint8_t *)exec_scene_storage, "scene"},
         {EXEC_SBT_BASE, sizeof(exec_sbt_storage),
          (uint8_t *)exec_sbt_storage, "shader binding table"},
         {EXEC_TABLE_BASE, sizeof(exec_table), (uint8_t *)&exec_table,
          "trace rays command"},
      },
      .region_count = 3,
      .bindings = {
         {.set = 0, .binding = 0, .address = EXEC_TLAS_ADDR},
         {.set = 0, .binding = 1, .data = (uint8_t *)exec_records,
          .size = sizeof(exec_records)},
      },
      .binding_count = 2,
      .scratch_fill = 0xa5,
      /* 栈占暂存区开头 capacity 字节，自己的静态变量排在它之后（panvk_rt_stack.h
       * 的文件头）：只统计这一个窗口里的高水位 */
      .stack_hi = capacity,
   };

   const bool ready = panvk_nir_exec_init(&exec);

   CHECK(ready, "%s: interpreter init failed", desc->name);
   if (!ready)
      return;

   for (uint32_t i = 0; i < EXEC_REC_RAYS * EXEC_REC; i++)
      exec_records[i] = EXEC_PREFILL;

   const struct exec_pass *pass = &exec_passes_full[0];

   memset(exec.push, 0, sizeof(exec.push));
   memcpy(exec.push + 0, &pass->tmax, 4);
   memcpy(exec.push + 4, &pass->mask, 4);
   memcpy(exec.push + 8, &pass->flags, 4);

   const uint64_t table_addr = EXEC_TABLE_BASE;
   memcpy(exec.push + SYSVALS_PUSH_CONST_BASE +
             offsetof(struct panvk_compute_sysvals, rt_table_addr),
          &table_addr, sizeof(table_addr));

   exec.num_workgroups[0] = 1;
   exec.num_workgroups[1] = 1;
   exec.num_workgroups[2] = 1;
   exec.steps = 0;

   uint32_t failed_rays = 0;

   for (uint32_t l = 0; l < EXEC_REC_RAYS; l++) {
      const uint32_t wg_id[3] = {0, 0, 0};
      const uint32_t local[3] = {l, 0, 0};

      if (!panvk_nir_exec_invocation(&exec, wg_id, local))
         failed_rays++;
   }

   uint32_t hits = 0;
   uint32_t deepest = 0;
   uint32_t shallow = 0;

   for (uint32_t r = 0; r < EXEC_REC_RAYS; r++) {
      const uint32_t *rec = &exec_records[r * EXEC_REC];

      /* 光线生成在发光线之前把 rec[0] 写成 -1，最近命中写 1（见 rtp_rgen 与
       * spv_rec_chit）：1 表示这一条命中了 */
      if (rec[0] != 1u)
         continue;

      hits++;

      /* rec[7] 是到达的最深层号：到 15 说明最深一层真的跑了 */
      if (rec[7] == desc->depth)
         deepest++;
      else
         shallow++;
   }

   printf("exec %s: rays=%u hits=%u reached_depth=%u shallower=%u scratch=%u "
          "capacity=%u stack_high=%u scratch_oob=%u failed_rays=%u steps=%" PRIu64
          " trips=%" PRIu64 " trips_max=%u\n",
          desc->name, EXEC_REC_RAYS, hits, deepest, shallow, nir->scratch_size,
          capacity, exec.stack_high, exec.scratch_oob, failed_rays,
          exec.steps, exec.loop_trips, exec.max_loop_trips);

   CHECK(failed_rays == 0 && exec.scratch_oob == 0,
         "%s: %u failed ray(s), %u scratch access(es) out of the %u declared "
         "byte(s); first error: %s",
         desc->name, failed_rays, exec.scratch_oob, nir->scratch_size,
         exec.errors != 0 ? exec.first_error : "none");

   CHECK(hits > 0 && shallow == 0,
         "%s: %u of %u hit ray(s) stopped before depth %u (stack capacity %u)",
         desc->name, shallow, hits, desc->depth, capacity);

   CHECK(exec.stack_high <= capacity,
         "%s: stack high water %u byte(s) over the %u byte stack", desc->name,
         exec.stack_high, capacity);

   /* 趟数：一条跑满深度 d 的光线 d+2 趟（光线生成段一趟、每层一趟、最后一次返回一趟）。
    * 同趟续跑相把"下降"（遍历段加它选出的进入段）与"展开"（一层层恢复段）折进同一趟的
    * 一串。实测：深度 15 的一条光线 17 趟（= d+2）、漏失光线 3 趟，rec_tri_deep15、
    * rec_tail15 与 rec_ho15 三族都读到同一个数（rec_ho15 的命中对象两条调用已融合成
    * 一条普通 trace_ray，这条读数就是融合不等价时会先变的那个）。
    *
    * 这是"恢复段不再独占一趟"唯一能一眼判红的读数：解释器里的动态指令数几乎不动（段体
    * 里的工作——遍历、着色、暂存区往返——远多于循环簿记），趟数是能直接读出来的那个数。
    * 判红：只让最近命中与未命中的开头段进同趟续跑相、其余恢复段回第一相时，这里读到 18
    * （漏失光线 4），这一条立刻变红；模型里的 2×d+2 = 32 在同一夹具上没有出现，只有 +1
    * 趟的差。 */
   CHECK(exec.max_loop_trips == desc->depth + 2,
         "%s: %u dispatch loop trip(s) for a full-depth ray, want %u (depth %u + 2: "
         "one trip per trace_ray, plus the raygen segment and the final return)",
         desc->name, exec.max_loop_trips, desc->depth + 2, desc->depth);

   const uint32_t direct_checksum =
      exec_checksum_n(exec_records, EXEC_REC_RAYS);

   printf("baseline %s: checksum=%u expect=%u\n", desc->name,
          direct_checksum, EXEC_REC_DEEP15_CHECKSUM);
   CHECK(direct_checksum == EXEC_REC_DEEP15_CHECKSUM,
         "%s: direct checksum %u differs from the fixed baseline %u",
         desc->name, direct_checksum, EXEC_REC_DEEP15_CHECKSUM);

   /* 深递归跨提交续跑：同一份着色器改成 4 个连续计算包（每包用新的空暂存区，
    * 状态缓冲跨包保留），前 3 包按趟数预算暂停存盘，第 4 包收尾。单链深度 15
    * 共 17 趟，远低于新上限 16384：第 1 包全部跑完并置 DONE，后 3 包入口早退、
    * 不再进调度循环。判据：
    *   - 第 1 包 16 条全部完成、无暂停且 max_loop_trips == depth + 2；
    *   - 后 3 包早退（max_loop_trips == 0）、状态保持 DONE；
    *   - 每包 scratch_oob == 0、无解释器错误；
    *   - 最终记录与直跑逐比特相同、checksum 等于固定基线。 */
   if (pipeline->is_recursive &&
       desc->depth >= PANVK_RT_CONTINUATION_MIN_DEPTH) {
      static uint8_t cont_state[64u * 1024u];
      uint32_t direct_records[EXEC_REC_RAYS * EXEC_REC];

      memcpy(direct_records, exec_records, sizeof(direct_records));

      const uint32_t stride = panvk_rt_continuation_stride(capacity);
      const uint64_t bytes = panvk_rt_continuation_buffer_bytes(
         EXEC_REC_RAYS, capacity);

      CHECK(bytes != 0 && bytes <= sizeof(cont_state),
            "%s: continuation buffer %" PRIu64 " byte(s) does not fit the %zu "
            "byte test buffer",
            desc->name, bytes, sizeof(cont_state));
      if (bytes != 0 && bytes <= sizeof(cont_state)) {
         memset(cont_state, 0, (size_t)bytes);
         for (uint32_t i = 0; i < EXEC_REC_RAYS * EXEC_REC; i++)
            exec_records[i] = EXEC_PREFILL;

         const uint64_t cont_base = 0x500000000ull;
         exec_table.continuation_state = cont_base;

         for (uint32_t pkt = 0;
              pkt < PANVK_RT_CONTINUATION_PACKETS; pkt++) {
            struct panvk_nir_exec pexec = {
               .shader = nir,
               .regions = {
                  {EXEC_SCENE_BASE, sizeof(exec_scene_storage),
                   (uint8_t *)exec_scene_storage, "scene"},
                  {EXEC_SBT_BASE, sizeof(exec_sbt_storage),
                   (uint8_t *)exec_sbt_storage, "shader binding table"},
                  {EXEC_TABLE_BASE, sizeof(exec_table),
                   (uint8_t *)&exec_table, "trace rays command"},
                  {cont_base, sizeof(cont_state), cont_state,
                   "continuation state"},
               },
               .region_count = 4,
               .bindings = {
                  {.set = 0, .binding = 0, .address = EXEC_TLAS_ADDR},
                  {.set = 0, .binding = 1,
                   .data = (uint8_t *)exec_records,
                   .size = sizeof(exec_records)},
               },
               .binding_count = 2,
               .scratch_fill = 0xa5,
               .stack_hi = capacity,
            };

            memcpy(pexec.push, exec.push, sizeof(pexec.push));
            pexec.num_workgroups[0] = 1;
            pexec.num_workgroups[1] = 1;
            pexec.num_workgroups[2] = 1;

            const bool pok = panvk_nir_exec_init(&pexec);
            CHECK(pok, "%s: continuation packet %u init failed", desc->name,
                  pkt);
            if (!pok)
               break;

            uint32_t pkt_failed = 0;

            for (uint32_t l = 0; l < EXEC_REC_RAYS; l++) {
               const uint32_t wg_id[3] = {0, 0, 0};
               const uint32_t local[3] = {l, 0, 0};

               if (!panvk_nir_exec_invocation(&pexec, wg_id, local))
                  pkt_failed++;
            }

            uint32_t paused = 0, done = 0, fresh = 0;

            for (uint32_t r = 0; r < EXEC_REC_RAYS; r++) {
               const uint32_t status =
                  ((const uint32_t *)(cont_state + r * stride))[0];

               paused += status == PANVK_RT_CONTINUATION_STATUS_PAUSED;
               done += status == PANVK_RT_CONTINUATION_STATUS_DONE;
               fresh += status == PANVK_RT_CONTINUATION_STATUS_FRESH;
            }

            printf("cont %s packet=%u paused=%u done=%u fresh=%u "
                   "failed_rays=%u scratch_oob=%u steps=%" PRIu64 "\n",
                   desc->name, pkt, paused, done, fresh, pkt_failed,
                   pexec.scratch_oob, pexec.steps);

            CHECK(pkt_failed == 0 && pexec.errors == 0 &&
                     pexec.scratch_oob == 0,
                  "%s continuation packet %u: failed_rays=%u errors=%u "
                  "scratch_oob=%u first_error=%s",
                  desc->name, pkt, pkt_failed, pexec.errors,
                  pexec.scratch_oob,
                  pexec.errors != 0 ? pexec.first_error : "none");

            if (pkt == 0) {
               CHECK(paused == 0 && done == EXEC_REC_RAYS,
                     "%s: packet 0 has done=%u paused=%u of %u ray(s); depth %u "
                     "single-chain work should finish in one packet under the "
                     "new budget",
                     desc->name, done, paused, EXEC_REC_RAYS, desc->depth);
               CHECK(pexec.max_loop_trips == desc->depth + 2,
                     "%s: packet 0 max_loop_trips=%u, want %u", desc->name,
                     pexec.max_loop_trips, desc->depth + 2);
            } else {
               CHECK(paused == 0 && done == EXEC_REC_RAYS &&
                        pexec.max_loop_trips == 0,
                     "%s: continuation packet %u should early-exit on DONE "
                     "(done=%u paused=%u max_loop_trips=%u)",
                     desc->name, pkt, done, paused, pexec.max_loop_trips);
            }

            panvk_nir_exec_finish(&pexec);
         }

         const uint32_t cont_checksum =
            exec_checksum_n(exec_records, EXEC_REC_RAYS);
         const bool same =
            memcmp(direct_records, exec_records, sizeof(direct_records)) == 0;

         printf("cont %s: checksum=%u direct_checksum=%u expect=%u "
                "bitwise_equal=%s\n",
                desc->name, cont_checksum, direct_checksum,
                EXEC_REC_DEEP15_CHECKSUM, same ? "yes" : "no");
         CHECK(same && cont_checksum == direct_checksum &&
                  cont_checksum == EXEC_REC_DEEP15_CHECKSUM,
               "%s: continued records differ from the single-packet run or "
               "the fixed baseline (checksum %u vs %u, expect %u)",
               desc->name, cont_checksum, direct_checksum,
               EXEC_REC_DEEP15_CHECKSUM);

         exec_table.continuation_state = 0;
      }
   }

   panvk_nir_exec_finish(&exec);
}

/* swizzle=1、5x4x1（宽高都不是 4 的倍数）的深递归跨提交续跑主机单测：
 * 小块排布 tiles=2x1=2 个工作组、实际启动 32 个调用者（活跃 20 个），合法活跃调用者
 * 的 linear_index 超过 width×height×depth=20（最多到 24、26）。判：
 *   - 续跑状态缓冲字节数按实际启动数 32 条记录分配（等于 32×stride），不是 20 条；
 *   - 直跑与 4 包续跑逐比特相同、checksum 相等、scratch_oob == 0；
 *   - 每个合法调用者的记录最终都是 DONE，越界调用者保持 FRESH，覆盖全部 20 个活跃者。 */
static void
run_swizzle_continuation_5x4(void)
{
   const uint32_t sw = 5, sh = 4, sd = 1;
   struct panvk_rt_tuning *tuning =
      (struct panvk_rt_tuning *)(uintptr_t)panvk_rt_tuning_get();
   const uint8_t saved_swizzle = tuning->swizzle;

   tuning->swizzle = 1;

   struct panvk_rt_pipeline *pipeline =
      create_library(&rec_tri_deep_libs[0], 15, false);
   CHECK(pipeline != NULL, "swizzle cont15: create_library failed");
   if (pipeline == NULL) {
      tuning->swizzle = saved_swizzle;
      return;
   }

   pipeline->is_recursive = panvk_rt_pipeline_is_recursive(pipeline);
   pipeline->launch_swizzle = true;
   pipeline->segment_ctx = ralloc_context(NULL);

   struct vk_device *device = &offline->dev.vk;
   struct vk_pipeline_robustness_state rs;
   vk_pipeline_robustness_state_fill(device, &rs, NULL, NULL);
   const struct nir_shader_compiler_options *nir_options =
      device->shader_ops->get_nir_options(device->physical, MESA_SHADER_COMPUTE,
                                          &rs);
   const struct panvk_rt_compile_options opts = {
      .sysval_base = SYSVALS_PUSH_CONST_BASE,
      .table_addr_offset =
         (uint32_t)offsetof(struct panvk_compute_sysvals, rt_table_addr),
   };

   const bool split = panvk_nir_rt_calls_split(
      pipeline, &opts, pipeline->segment_ctx, &pipeline->segments);
   uint32_t capacity = 0;
   uint32_t scratch_size = 0;
   nir_shader *nir = NULL;

   if (split) {
      capacity = panvk_nir_rt_calls_stack_capacity(pipeline, 15, false);
      pipeline->stack_capacity = capacity;
      nir = panvk_nir_rt_calls_build_loop(pipeline, &opts, 0, nir_options,
                                          capacity, &scratch_size);
   }

   CHECK(split && nir != NULL, "swizzle cont15: dispatch loop generation failed");
   if (nir == NULL) {
      tuning->swizzle = saved_swizzle;
      vk_common_DestroyPipeline(panvk_device_to_handle(&offline->dev),
                                panvk_rt_pipeline_to_handle(pipeline), NULL);
      return;
   }

   nir_validate_shader(nir, "swizzle cont15 dispatch loop");
   device->shader_ops->preprocess_nir(device->physical, nir, &rs);
   nir_validate_shader(nir, "swizzle cont15 preprocessed shader");
   nir_shader *exec_nir = nir_shader_clone(NULL, nir);

   /* 后来的用例（含主循环里的其它管线）都在缺省 swizzle=0 下编。 */
   tuning->swizzle = saved_swizzle;

   uint32_t groups_x, groups_y, groups_z;
   CHECK(panvk_rt_launch_groups(sw, sh, sd, true, &groups_x, &groups_y,
                                &groups_z),
         "swizzle cont15: launch groups overflow");
   const uint64_t launched = (uint64_t)groups_x * groups_y * groups_z *
                             PANVK_RT_LAUNCH_WORKGROUP_SIZE;
   const uint32_t stride = panvk_rt_continuation_stride(capacity);
   const uint64_t state_bytes =
      panvk_rt_continuation_state_bytes(sw, sh, sd, true, capacity);

   printf("swizzle cont15: 5x4x1 groups=%ux%ux%u launched=%" PRIu64
          " state_bytes=%" PRIu64 " stride=%u scratch=%u stack=%u\n",
          groups_x, groups_y, groups_z, launched, state_bytes, stride,
          nir->scratch_size, capacity);

   CHECK(state_bytes == launched * stride,
         "swizzle cont15: state buffer has %" PRIu64
         " byte(s), want %" PRIu64 " (%" PRIu64 " launched invocations x %u)",
         state_bytes, launched * stride, launched, stride);

   static uint8_t state_buf[128u * 1024u];
   CHECK(state_bytes != 0 && state_bytes <= sizeof(state_buf),
         "swizzle cont15: state buffer %" PRIu64 " does not fit test buffer",
         state_bytes);

   if (state_bytes != 0 && state_bytes <= sizeof(state_buf) &&
       state_bytes == launched * stride) {
      uint32_t direct_records[EXEC_RAYS * EXEC_REC];
      uint32_t direct_failed = 0;

      exec_build_scene();
      exec_build_rec_tables(pipeline);
      exec_table.cmd.width = sw;
      exec_table.cmd.height = sh;
      exec_table.cmd.depth = sd;
      exec_table.continuation_state = 0;

      struct panvk_nir_exec exec = {
         .shader = exec_nir,
         .regions = {
            {EXEC_SCENE_BASE, sizeof(exec_scene_storage),
             (uint8_t *)exec_scene_storage, "scene"},
            {EXEC_SBT_BASE, sizeof(exec_sbt_storage),
             (uint8_t *)exec_sbt_storage, "shader binding table"},
            {EXEC_TABLE_BASE, sizeof(exec_table), (uint8_t *)&exec_table,
             "trace rays command"},
         },
         .region_count = 3,
         .bindings = {
            {.set = 0, .binding = 0, .address = EXEC_TLAS_ADDR},
            {.set = 0, .binding = 1, .data = (uint8_t *)exec_records,
             .size = sizeof(exec_records)},
         },
         .binding_count = 2,
         .scratch_fill = 0xa5,
         .stack_hi = capacity,
      };

      for (uint32_t i = 0; i < EXEC_RAYS * EXEC_REC; i++)
         exec_records[i] = EXEC_PREFILL;

      const struct exec_pass *pass = &exec_passes_full[0];
      memset(exec.push, 0, sizeof(exec.push));
      memcpy(exec.push + 0, &pass->tmax, 4);
      memcpy(exec.push + 4, &pass->mask, 4);
      memcpy(exec.push + 8, &pass->flags, 4);
      const uint64_t table_addr = EXEC_TABLE_BASE;
      memcpy(exec.push + SYSVALS_PUSH_CONST_BASE +
                offsetof(struct panvk_compute_sysvals, rt_table_addr),
             &table_addr, sizeof(table_addr));

      exec.num_workgroups[0] = groups_x;
      exec.num_workgroups[1] = groups_y;
      exec.num_workgroups[2] = groups_z;

      const bool ready = panvk_nir_exec_init(&exec);
      CHECK(ready, "swizzle cont15: direct interpreter init failed");
      if (ready) {
         for (uint32_t wz = 0; wz < groups_z; wz++) {
            for (uint32_t wy = 0; wy < groups_y; wy++) {
               for (uint32_t wx = 0; wx < groups_x; wx++) {
                  for (uint32_t l = 0;
                       l < PANVK_RT_MONOLITHIC_LOCAL_SIZE; l++) {
                     const uint32_t wg_id[3] = {wx, wy, wz};
                     const uint32_t local[3] = {l, 0, 0};

                     if (!panvk_nir_exec_invocation(&exec, wg_id, local))
                        direct_failed++;
                  }
               }
            }
         }

         CHECK(direct_failed == 0 && exec.errors == 0 &&
                  exec.scratch_oob == 0,
               "swizzle cont15 direct: failed=%u errors=%u scratch_oob=%u "
               "first=%s",
               direct_failed, exec.errors, exec.scratch_oob,
               exec.errors != 0 ? exec.first_error : "none");
         memcpy(direct_records, exec_records, sizeof(direct_records));
         panvk_nir_exec_finish(&exec);
      } else {
         memcpy(direct_records, exec_records, sizeof(direct_records));
      }

      const uint32_t direct_checksum = exec_checksum(direct_records);

      memset(state_buf, 0, (size_t)state_bytes);
      for (uint32_t i = 0; i < EXEC_RAYS * EXEC_REC; i++)
         exec_records[i] = EXEC_PREFILL;
      exec_table.continuation_state = 0x500000000ull;

      uint32_t pkt0_done = 0, pkt0_paused = 0;

      for (uint32_t pkt = 0; pkt < PANVK_RT_CONTINUATION_PACKETS; pkt++) {
         struct panvk_nir_exec pexec = {
            .shader = exec_nir,
            .regions = {
               {EXEC_SCENE_BASE, sizeof(exec_scene_storage),
                (uint8_t *)exec_scene_storage, "scene"},
               {EXEC_SBT_BASE, sizeof(exec_sbt_storage),
                (uint8_t *)exec_sbt_storage, "shader binding table"},
               {EXEC_TABLE_BASE, sizeof(exec_table), (uint8_t *)&exec_table,
                "trace rays command"},
               {0x500000000ull, state_bytes, state_buf, "continuation state"},
            },
            .region_count = 4,
            .bindings = {
               {.set = 0, .binding = 0, .address = EXEC_TLAS_ADDR},
               {.set = 0, .binding = 1, .data = (uint8_t *)exec_records,
                .size = sizeof(exec_records)},
            },
            .binding_count = 2,
            .scratch_fill = 0xa5,
            .stack_hi = capacity,
         };
         memcpy(pexec.push, exec.push, sizeof(pexec.push));
         pexec.num_workgroups[0] = groups_x;
         pexec.num_workgroups[1] = groups_y;
         pexec.num_workgroups[2] = groups_z;

         const bool pok = panvk_nir_exec_init(&pexec);
         CHECK(pok, "swizzle cont15: packet %u init failed", pkt);
         if (!pok)
            break;

         uint32_t pkt_failed = 0;

         for (uint32_t wz = 0; wz < groups_z; wz++) {
            for (uint32_t wy = 0; wy < groups_y; wy++) {
               for (uint32_t wx = 0; wx < groups_x; wx++) {
                  for (uint32_t l = 0;
                       l < PANVK_RT_MONOLITHIC_LOCAL_SIZE; l++) {
                     const uint32_t wg_id[3] = {wx, wy, wz};
                     const uint32_t local[3] = {l, 0, 0};

                     if (!panvk_nir_exec_invocation(&pexec, wg_id, local))
                        pkt_failed++;
                  }
               }
            }
         }

         uint32_t paused = 0, done = 0;
         for (uint64_t idx = 0; idx < launched; idx++) {
            const uint32_t status =
               ((const uint32_t *)(state_buf + idx * stride))[0];

            paused += status == PANVK_RT_CONTINUATION_STATUS_PAUSED;
            done += status == PANVK_RT_CONTINUATION_STATUS_DONE;
         }
         printf("swizzle cont15 packet=%u paused=%u done=%u max_trips=%u "
                "failed=%u scratch_oob=%u\n",
                pkt, paused, done, pexec.max_loop_trips, pkt_failed,
                pexec.scratch_oob);

         CHECK(pkt_failed == 0 && pexec.errors == 0 &&
                  pexec.scratch_oob == 0,
               "swizzle cont15 packet %u: failed=%u errors=%u scratch_oob=%u "
               "first=%s",
               pkt, pkt_failed, pexec.errors, pexec.scratch_oob,
               pexec.errors != 0 ? pexec.first_error : "none");
         if (pkt == 0) {
            pkt0_done = done;
            pkt0_paused = paused;
            CHECK(paused == 0 && pexec.max_loop_trips > 0,
                  "swizzle cont15: packet 0 should finish depth-15 single-chain "
                  "work in one packet (paused=%u max_loop_trips=%u)",
                  paused, pexec.max_loop_trips);
         } else {
            CHECK(paused == 0 && pexec.max_loop_trips == 0,
                  "swizzle cont15: packet %u should early-exit on DONE "
                  "(paused=%u max_loop_trips=%u)",
                  pkt, paused, pexec.max_loop_trips);
         }
         panvk_nir_exec_finish(&pexec);
      }

      uint32_t active = 0, active_done = 0, inactive = 0, inactive_fresh = 0;
      for (uint64_t idx = 0; idx < launched; idx++) {
         const uint32_t status =
            ((const uint32_t *)(state_buf + idx * stride))[0];
         const bool oob = panvk_rt_launch_out_of_bounds(
            (uint32_t)idx, sw, sh, sd, true);

         if (oob) {
            inactive++;
            inactive_fresh += status == PANVK_RT_CONTINUATION_STATUS_FRESH;
         } else {
            active++;
            active_done += status == PANVK_RT_CONTINUATION_STATUS_DONE;
         }
      }
      const uint32_t cont_checksum = exec_checksum(exec_records);
      const bool same =
         memcmp(direct_records, exec_records, sizeof(direct_records)) == 0;

      printf("swizzle cont15 5x4: active=%u active_done=%u inactive=%u "
             "inactive_fresh=%u checksum=%u direct_checksum=%u "
             "bitwise_equal=%s\n",
             active, active_done, inactive, inactive_fresh, cont_checksum,
             direct_checksum, same ? "yes" : "no");

      CHECK(active == sw * sh * sd,
            "swizzle cont15: %u active invocation(s), want %u", active,
            sw * sh * sd);
      CHECK(active_done == active,
            "swizzle cont15: %u of %u active invocation(s) reached DONE",
            active_done, active);
      CHECK(pkt0_done == active && pkt0_paused == 0,
            "swizzle cont15: packet 0 has done=%u paused=%u of %u active "
            "invocation(s), want all DONE and none paused",
            pkt0_done, pkt0_paused, active);
      CHECK(inactive_fresh == inactive,
            "swizzle cont15: %u of %u inactive invocation(s) touched the "
            "continuation state",
            inactive - inactive_fresh, inactive);
      CHECK(same && cont_checksum == direct_checksum,
            "swizzle cont15: continued records differ from direct "
            "(checksum %u vs %u, bitwise_equal=%s)",
            cont_checksum, direct_checksum, same ? "yes" : "no");
   }

   exec_table.continuation_state = 0;
   ralloc_free(exec_nir);
   ralloc_free(nir);
   vk_common_DestroyPipeline(panvk_device_to_handle(&offline->dev),
                             panvk_rt_pipeline_to_handle(pipeline), NULL);
}

/* 深度 8 的真实满二叉树递归续跑夹具：光线生成发 2 条根光线，最近命中每层再发 2 条
 * 光线，层号到 8 停。总趟数 2^9 = 512（每层 2 倍节点），新上限 2^(8-1) = 128 恰好 4 包
 * 均分（每包 128 趟、占 25%）。只跑 1 个活跃调用者（width=1，其余 15 个越界调用者入口
 * 直接返回），判据：
 *   - 直跑：scratch_oob == 0、max_loop_trips == 512、rec[1] == 510、rec[7] == 8；
 *   - 4 包续跑：每包 scratch_oob == 0；前 3 包 PAUSED 且各 128 趟，第 4 包 DONE；
 *   - 最终记录与直跑逐比特相同；
 *   - 最大单包工作量占比 <= 35%（反向变异回线性 limit=3 时 Packet 3 独占约 98%）。 */
#define BIN_TREE_DEPTH       8u
#define BIN_TREE_TOTAL_TRIPS 512u
#define BIN_TREE_HIT_COUNT   510u

static void
exec_build_bin_tree_tables(const struct panvk_rt_pipeline *pipeline)
{
   uint8_t *sbt = (uint8_t *)exec_sbt_storage;

   memset(exec_sbt_storage, 0, sizeof(exec_sbt_storage));
   panvk_rt_write_handle(pipeline->groups[0].handle, sbt + EXEC_SBT_RAYGEN);
   panvk_rt_write_handle(pipeline->groups[1].handle, sbt + EXEC_SBT_MISS);
   panvk_rt_write_handle(pipeline->groups[2].handle, sbt + EXEC_SBT_HIT);

   exec_table.cmd = (VkTraceRaysIndirectCommand2KHR){
      .raygenShaderRecordAddress = EXEC_SBT_BASE + EXEC_SBT_RAYGEN,
      .raygenShaderRecordSize = EXEC_SBT_STRIDE,
      .missShaderBindingTableAddress = EXEC_SBT_BASE + EXEC_SBT_MISS,
      .missShaderBindingTableSize = EXEC_SBT_STRIDE,
      .missShaderBindingTableStride = EXEC_SBT_STRIDE,
      .hitShaderBindingTableAddress = EXEC_SBT_BASE + EXEC_SBT_HIT,
      .hitShaderBindingTableSize = EXEC_SBT_STRIDE,
      .hitShaderBindingTableStride = EXEC_SBT_STRIDE,
      .width = 1,
      .height = 1,
      .depth = 1,
   };
   exec_table.continuation_state = 0;
}

static void
run_bin_tree_continuation(void)
{
   static const struct test_spv *const stages[] = {
      &spv_bin_tree_rgen, &spv_miss0, &spv_bin_tree_chit,
   };
   static const struct test_group groups[] = {
      GENERAL(0), GENERAL(1), TRIANGLES(2, UNUSED_SHADER),
   };
   const struct test_library bin_tree_lib = {
      "bin_tree", ARRAY_SIZE(stages), stages, ARRAY_SIZE(groups), groups,
   };

   STEP("bin_tree cont8: driver creates the binary-tree library");
   struct panvk_rt_pipeline *pipeline =
      create_library(&bin_tree_lib, BIN_TREE_DEPTH, false);
   CHECK(pipeline != NULL, "bin_tree cont8: create_library failed");
   if (pipeline == NULL)
      return;

   pipeline->is_recursive = panvk_rt_pipeline_is_recursive(pipeline);
   pipeline->segment_ctx = ralloc_context(NULL);
   CHECK(pipeline->is_recursive, "bin_tree cont8: pipeline is not recursive");

   struct vk_device *device = &offline->dev.vk;
   struct vk_pipeline_robustness_state rs;
   vk_pipeline_robustness_state_fill(device, &rs, NULL, NULL);
   const struct nir_shader_compiler_options *nir_options =
      device->shader_ops->get_nir_options(device->physical, MESA_SHADER_COMPUTE,
                                          &rs);
   const struct panvk_rt_compile_options opts = {
      .sysval_base = SYSVALS_PUSH_CONST_BASE,
      .table_addr_offset =
         (uint32_t)offsetof(struct panvk_compute_sysvals, rt_table_addr),
   };

   const bool split = panvk_nir_rt_calls_split(
      pipeline, &opts, pipeline->segment_ctx, &pipeline->segments);
   uint32_t capacity = 0;
   uint32_t scratch_size = 0;
   nir_shader *nir = NULL;

   if (split) {
      capacity = panvk_nir_rt_calls_stack_capacity(pipeline, BIN_TREE_DEPTH,
                                                   false);
      pipeline->stack_capacity = capacity;
      nir = panvk_nir_rt_calls_build_loop(pipeline, &opts, 0, nir_options,
                                          capacity, &scratch_size);
   }

   CHECK(split && nir != NULL,
         "bin_tree cont8: dispatch loop generation failed");
   if (nir == NULL) {
      vk_common_DestroyPipeline(panvk_device_to_handle(&offline->dev),
                                panvk_rt_pipeline_to_handle(pipeline), NULL);
      return;
   }

   nir_validate_shader(nir, "bin_tree cont8 dispatch loop");
   STEP("bin_tree cont8: driver preprocesses the dispatch loop (scratch %u)",
        scratch_size);
   device->shader_ops->preprocess_nir(device->physical, nir, &rs);
   nir_validate_shader(nir, "bin_tree cont8 preprocessed shader");
   nir_shader *exec_nir = nir_shader_clone(NULL, nir);

   exec_build_scene();
   exec_build_bin_tree_tables(pipeline);
   STEP("bin_tree cont8: interpreter runs the direct full binary tree");

   for (uint32_t i = 0; i < EXEC_RAYS * EXEC_REC; i++)
      exec_records[i] = EXEC_PREFILL;

   const struct exec_pass *pass = &exec_passes_full[0];
   struct panvk_nir_exec exec = {
      .shader = exec_nir,
      .regions = {
         {EXEC_SCENE_BASE, sizeof(exec_scene_storage),
          (uint8_t *)exec_scene_storage, "scene"},
         {EXEC_SBT_BASE, sizeof(exec_sbt_storage),
          (uint8_t *)exec_sbt_storage, "shader binding table"},
         {EXEC_TABLE_BASE, sizeof(exec_table), (uint8_t *)&exec_table,
          "trace rays command"},
      },
      .region_count = 3,
      .bindings = {
         {.set = 0, .binding = 0, .address = EXEC_TLAS_ADDR},
         {.set = 0, .binding = 1, .data = (uint8_t *)exec_records,
          .size = sizeof(exec_records)},
      },
      .binding_count = 2,
      .scratch_fill = 0xa5,
      .stack_hi = capacity,
   };

   memset(exec.push, 0, sizeof(exec.push));
   memcpy(exec.push + 0, &pass->tmax, 4);
   memcpy(exec.push + 4, &pass->mask, 4);
   memcpy(exec.push + 8, &pass->flags, 4);
   const uint64_t table_addr = EXEC_TABLE_BASE;
   memcpy(exec.push + SYSVALS_PUSH_CONST_BASE +
             offsetof(struct panvk_compute_sysvals, rt_table_addr),
          &table_addr, sizeof(table_addr));

   exec.num_workgroups[0] = 1;
   exec.num_workgroups[1] = 1;
   exec.num_workgroups[2] = 1;

   const bool ready = panvk_nir_exec_init(&exec);
   CHECK(ready, "bin_tree cont8: direct interpreter init failed");
   if (!ready) {
      ralloc_free(exec_nir);
      ralloc_free(nir);
      vk_common_DestroyPipeline(panvk_device_to_handle(&offline->dev),
                                panvk_rt_pipeline_to_handle(pipeline), NULL);
      return;
   }

   uint32_t direct_failed = 0;

   for (uint32_t l = 0; l < PANVK_RT_MONOLITHIC_LOCAL_SIZE; l++) {
      const uint32_t wg_id[3] = {0, 0, 0};
      const uint32_t local[3] = {l, 0, 0};

      if (!panvk_nir_exec_invocation(&exec, wg_id, local))
         direct_failed++;
   }

   printf("bin_tree cont8 direct: launched=%u failed_rays=%u scratch_oob=%u "
          "scratch=%u capacity=%u steps=%" PRIu64 " trips=%" PRIu64
          " trips_max=%u rec0=%u hits=%u deepest=%u\n",
          (uint32_t)PANVK_RT_MONOLITHIC_LOCAL_SIZE, direct_failed,
          exec.scratch_oob, nir->scratch_size, capacity, exec.steps,
          exec.loop_trips, exec.max_loop_trips, exec_records[0],
          exec_records[1], exec_records[7]);

   CHECK(direct_failed == 0 && exec.errors == 0 && exec.scratch_oob == 0,
         "bin_tree cont8 direct: failed_rays=%u errors=%u scratch_oob=%u "
         "first=%s",
         direct_failed, exec.errors, exec.scratch_oob,
         exec.errors != 0 ? exec.first_error : "none");
   CHECK(exec.max_loop_trips == BIN_TREE_TOTAL_TRIPS,
         "bin_tree cont8 direct: max_loop_trips=%u, want %u (depth %u full "
         "binary tree)",
         exec.max_loop_trips, BIN_TREE_TOTAL_TRIPS, BIN_TREE_DEPTH);
   CHECK(exec.loop_trips == BIN_TREE_TOTAL_TRIPS,
         "bin_tree cont8 direct: loop_trips=%" PRIu64 ", want %u", exec.loop_trips,
         BIN_TREE_TOTAL_TRIPS);
   CHECK(exec_records[1] == BIN_TREE_HIT_COUNT && exec_records[7] == BIN_TREE_DEPTH,
         "bin_tree cont8 direct: hits=%u (want %u) deepest=%u (want %u)",
         exec_records[1], BIN_TREE_HIT_COUNT, exec_records[7], BIN_TREE_DEPTH);

   uint32_t direct_records[EXEC_RAYS * EXEC_REC];
   memcpy(direct_records, exec_records, sizeof(direct_records));
   panvk_nir_exec_finish(&exec);

   static uint8_t state_buf[64u * 1024u];
   const uint32_t stride = panvk_rt_continuation_stride(capacity);
   const uint64_t state_bytes =
      panvk_rt_continuation_state_bytes(1, 1, 1, false, capacity);
   const uint64_t launched =
      (uint64_t)PANVK_RT_LAUNCH_WORKGROUP_SIZE;

   CHECK(state_bytes == launched * stride && state_bytes <= sizeof(state_buf),
         "bin_tree cont8: state buffer %" PRIu64 " byte(s), want %" PRIu64
         " (%" PRIu64 " launched x %u)",
         state_bytes, launched * stride, launched, stride);

   if (state_bytes != 0 && state_bytes == launched * stride &&
       state_bytes <= sizeof(state_buf)) {
      memset(state_buf, 0, (size_t)state_bytes);
      for (uint32_t i = 0; i < EXEC_RAYS * EXEC_REC; i++)
         exec_records[i] = EXEC_PREFILL;
      exec_table.continuation_state = 0x500000000ull;

      uint64_t pkt_trips[PANVK_RT_CONTINUATION_PACKETS] = {0};

      for (uint32_t pkt = 0; pkt < PANVK_RT_CONTINUATION_PACKETS; pkt++) {
         /* 续跑入口的活栈恢复循环在调度循环之外，解释器把它也记进最外层循环
          * 趟数；从状态记录头部的 stack_ptr（CONT_OFF_STACK_PTR = 8）扣掉它的
          * 迭代数（含最后判定退出的那一趟），pkt_trips 就只统计调度循环真正跑
          * 的趟数。 */
         uint32_t restore_trips = 0;

         if (pkt > 0) {
            uint32_t stack_ptr = 0;
            memcpy(&stack_ptr, state_buf + 8, sizeof(stack_ptr));
            restore_trips = (stack_ptr + 3u) / 4u + 1u;
         }

         struct panvk_nir_exec pexec = {
            .shader = exec_nir,
            .regions = {
               {EXEC_SCENE_BASE, sizeof(exec_scene_storage),
                (uint8_t *)exec_scene_storage, "scene"},
               {EXEC_SBT_BASE, sizeof(exec_sbt_storage),
                (uint8_t *)exec_sbt_storage, "shader binding table"},
               {EXEC_TABLE_BASE, sizeof(exec_table), (uint8_t *)&exec_table,
                "trace rays command"},
               {0x500000000ull, state_bytes, state_buf, "continuation state"},
            },
            .region_count = 4,
            .bindings = {
               {.set = 0, .binding = 0, .address = EXEC_TLAS_ADDR},
               {.set = 0, .binding = 1, .data = (uint8_t *)exec_records,
                .size = sizeof(exec_records)},
            },
            .binding_count = 2,
            .scratch_fill = 0xa5,
            .stack_hi = capacity,
         };
         memset(pexec.push, 0, sizeof(pexec.push));
         memcpy(pexec.push + 0, &pass->tmax, 4);
         memcpy(pexec.push + 4, &pass->mask, 4);
         memcpy(pexec.push + 8, &pass->flags, 4);
         memcpy(pexec.push + SYSVALS_PUSH_CONST_BASE +
                   offsetof(struct panvk_compute_sysvals, rt_table_addr),
                &table_addr, sizeof(table_addr));
         pexec.num_workgroups[0] = 1;
         pexec.num_workgroups[1] = 1;
         pexec.num_workgroups[2] = 1;

         const bool pok = panvk_nir_exec_init(&pexec);
         CHECK(pok, "bin_tree cont8: packet %u init failed", pkt);
         if (!pok)
            break;

         uint32_t pkt_failed = 0;

         for (uint32_t l = 0; l < PANVK_RT_MONOLITHIC_LOCAL_SIZE; l++) {
            const uint32_t wg_id[3] = {0, 0, 0};
            const uint32_t local[3] = {l, 0, 0};

            if (!panvk_nir_exec_invocation(&pexec, wg_id, local))
               pkt_failed++;
         }

         const uint32_t status =
            ((const uint32_t *)state_buf)[0];
         pkt_trips[pkt] = pexec.loop_trips - restore_trips;

         printf("bin_tree cont8 packet=%u status=%u trips=%" PRIu64
                " restore_trips=%u max_trips=%u failed_rays=%u scratch_oob=%u "
                "steps=%" PRIu64 "\n",
                pkt, status, pkt_trips[pkt], restore_trips,
                pexec.max_loop_trips, pkt_failed, pexec.scratch_oob,
                pexec.steps);

         CHECK(pkt_failed == 0 && pexec.errors == 0 &&
                  pexec.scratch_oob == 0,
               "bin_tree cont8 packet %u: failed_rays=%u errors=%u "
               "scratch_oob=%u first_error=%s",
               pkt, pkt_failed, pexec.errors, pexec.scratch_oob,
               pexec.errors != 0 ? pexec.first_error : "none");
         if (pkt < PANVK_RT_CONTINUATION_LIMITED_ROUNDS)
            CHECK(status == PANVK_RT_CONTINUATION_STATUS_PAUSED,
                  "bin_tree cont8 packet %u: status=%u, want PAUSED", pkt,
                  status);
         else
            CHECK(status == PANVK_RT_CONTINUATION_STATUS_DONE,
                  "bin_tree cont8 packet %u: status=%u, want DONE", pkt,
                  status);

         panvk_nir_exec_finish(&pexec);
      }

      uint64_t total_trips = 0, max_pkt_trips = 0;

      for (uint32_t pkt = 0; pkt < PANVK_RT_CONTINUATION_PACKETS; pkt++) {
         total_trips += pkt_trips[pkt];
         max_pkt_trips = MAX2(max_pkt_trips, pkt_trips[pkt]);
      }

      const uint32_t cont_checksum = exec_checksum_n(exec_records, 1);
      const bool same =
         memcmp(direct_records, exec_records, sizeof(direct_records)) == 0;
      const uint32_t max_share_pct =
         total_trips != 0 ? (uint32_t)(max_pkt_trips * 100u / total_trips) : 0;

      printf("bin_tree cont8: total_trips=%" PRIu64 " max_packet_trips=%"
             PRIu64 " ({0..3} = %" PRIu64 "/%" PRIu64 "/%" PRIu64 "/%" PRIu64
             ") max_share=%u%% bitwise_equal=%s hits=%u deepest=%u\n",
             total_trips, max_pkt_trips, pkt_trips[0], pkt_trips[1],
             pkt_trips[2], pkt_trips[3], max_share_pct,
             same ? "yes" : "no", exec_records[1], exec_records[7]);

      CHECK(total_trips == BIN_TREE_TOTAL_TRIPS,
            "bin_tree cont8: total trips %" PRIu64 ", want %u", total_trips,
            BIN_TREE_TOTAL_TRIPS);
      CHECK(max_pkt_trips * 100u <= total_trips * 35u,
            "bin_tree cont8: max packet trips %" PRIu64 " of %" PRIu64
            " (%u%%) exceeds 35%% (packets %" PRIu64 "/%" PRIu64 "/%" PRIu64
            "/%" PRIu64 ")",
            max_pkt_trips, total_trips, max_share_pct, pkt_trips[0],
            pkt_trips[1], pkt_trips[2], pkt_trips[3]);
      CHECK(same && cont_checksum == exec_checksum_n(direct_records, 1) &&
               exec_records[1] == BIN_TREE_HIT_COUNT &&
               exec_records[7] == BIN_TREE_DEPTH,
            "bin_tree cont8: continued records differ from direct "
            "(checksum %u, bitwise_equal=%s, hits=%u deepest=%u)",
            cont_checksum, same ? "yes" : "no", exec_records[1],
            exec_records[7]);

      exec_table.continuation_state = 0;
   }

   ralloc_free(exec_nir);
   ralloc_free(nir);
   vk_common_DestroyPipeline(panvk_device_to_handle(&offline->dev),
                             panvk_rt_pipeline_to_handle(pipeline), NULL);
}

/* 在主机解释器上执行 large_array 管线（16 条光线，每条写 256 字数组、调一次
 * traceRayEXT 走 miss1、再求和加 payload.rec[1]），核对 0 暂存区越界且结果逐条相等。 */
static void
exec_large_array(const struct test_pipeline *desc,
                 const struct panvk_rt_pipeline *pipeline, nir_shader *nir)
{
   uint32_t out_vals[PANVK_RT_MONOLITHIC_LOCAL_SIZE];
   memset(out_vals, 0xa5, sizeof(out_vals));

   exec_build_scene();
   memset(exec_sbt_storage, 0, sizeof(exec_sbt_storage));
   /* group 0 = raygen, group 1 = miss1 */
   uint8_t *sbt = (uint8_t *)exec_sbt_storage;
   panvk_rt_write_handle(pipeline->groups[0].handle, sbt);
   panvk_rt_write_handle(pipeline->groups[1].handle, sbt + EXEC_SBT_STRIDE);

   exec_table.cmd = (VkTraceRaysIndirectCommand2KHR){
      .raygenShaderRecordAddress = EXEC_SBT_BASE,
      .raygenShaderRecordSize = EXEC_SBT_STRIDE,
      .missShaderBindingTableAddress = EXEC_SBT_BASE + EXEC_SBT_STRIDE,
      .missShaderBindingTableSize = EXEC_SBT_STRIDE,
      .missShaderBindingTableStride = EXEC_SBT_STRIDE,
      .width = PANVK_RT_MONOLITHIC_LOCAL_SIZE,
      .height = 1,
      .depth = 1,
   };
   exec_table.continuation_state = 0;

   struct panvk_nir_exec exec = {
      .shader = nir,
      .regions = {
         {EXEC_SCENE_BASE, sizeof(exec_scene_storage),
          (uint8_t *)exec_scene_storage, "scene"},
         {EXEC_SBT_BASE, sizeof(exec_sbt_storage),
          (uint8_t *)exec_sbt_storage, "shader binding table"},
         {EXEC_TABLE_BASE, sizeof(exec_table), (uint8_t *)&exec_table,
          "trace rays command"},
      },
      .region_count = 3,
      .bindings = {
         {.set = 0, .binding = 0, .address = EXEC_TLAS_ADDR},
         {.set = 0, .binding = 1, .data = (uint8_t *)out_vals,
          .size = sizeof(out_vals)},
      },
      .binding_count = 2,
      .scratch_fill = 0xa5,
   };

   const uint64_t table_addr = EXEC_TABLE_BASE;
   memcpy(exec.push + SYSVALS_PUSH_CONST_BASE +
             offsetof(struct panvk_compute_sysvals, rt_table_addr),
          &table_addr, sizeof(table_addr));

   const bool ready = panvk_nir_exec_init(&exec);
   CHECK(ready, "%s: interpreter init failed", desc->name);
   if (!ready)
      return;

   exec.num_workgroups[0] = 1;
   exec.num_workgroups[1] = 1;
   exec.num_workgroups[2] = 1;

   uint32_t failed_rays = 0;
   for (uint32_t l = 0; l < PANVK_RT_MONOLITHIC_LOCAL_SIZE; l++) {
      const uint32_t wg_id[3] = {0, 0, 0};
      const uint32_t local[3] = {l, 0, 0};

      if (!panvk_nir_exec_invocation(&exec, wg_id, local))
         failed_rays++;
   }

   printf("exec %s: scratch=%u scratch_oob=%u scratch_high=%u failed_rays=%u\n",
          desc->name, nir->scratch_size, exec.scratch_oob, exec.scratch_high,
          failed_rays);
   CHECK(failed_rays == 0 && exec.errors == 0 && exec.scratch_oob == 0,
         "%s: failed_rays=%u errors=%u scratch_oob=%u first_error=%s",
         desc->name, failed_rays, exec.errors, exec.scratch_oob,
         exec.errors != 0 ? exec.first_error : "none");

   for (uint32_t l = 0; l < PANVK_RT_MONOLITHIC_LOCAL_SIZE; l++) {
      const uint32_t expect = 97920u + 256u * l + 0xffu;
      CHECK(out_vals[l] == expect, "%s: ray %u got %u, want %u", desc->name, l,
            out_vals[l], expect);
   }

   panvk_nir_exec_finish(&exec);
}

/* -ser 组的六种模式（vkray 的 run_ser）：推常量的第 4 个字选模式。
 *   0 ser_A：命中对象追踪后执行，记录与 flat_A 逐条相同；
 *   1 ser_get：执行之后用命中对象的读取方法与载荷逐项比较，不一致的位写第 7 个字；
 *   2 ser_miss：记未命中 1 再执行，未命中 1 写第 1 个字 0xff；
 *   3 ser_nop：空对象执行之后不跑任何着色器，记录保持预填值；
 *   4 ser_sbt：追踪之后把着色器表下标改到 1（HG1），命中记录的标签是 0x22；
 *   5 ser_rq：光线查询提交之后记成命中对象再执行，载荷与已提交值逐项比较。 */
#define EXEC_SER_MODE_OFFSET 12u

static void
exec_run_ser(const struct test_pipeline *desc,
             const struct panvk_rt_pipeline *pipeline, nir_shader *nir)
{
   const char *const names[] = {"ser_A",   "ser_get", "ser_miss",
                                "ser_nop", "ser_sbt", "ser_rq"};
   const uint32_t modes[] = {0u, 1u, 2u, 3u, 4u, 5u};

   exec_build_scene();
   exec_build_tables(pipeline);

   struct panvk_nir_exec exec = {
      .shader = nir,
      .regions = {
         {EXEC_SCENE_BASE, sizeof(exec_scene_storage),
          (uint8_t *)exec_scene_storage, "scene"},
         {EXEC_SBT_BASE, sizeof(exec_sbt_storage),
          (uint8_t *)exec_sbt_storage, "shader binding table"},
         {EXEC_TABLE_BASE, sizeof(exec_table), (uint8_t *)&exec_table,
          "trace rays command"},
      },
      .region_count = 3,
      .bindings = {
         {.set = 0, .binding = 0, .address = EXEC_TLAS_ADDR},
         {.set = 0, .binding = 1, .data = (uint8_t *)exec_records,
          .size = sizeof(exec_records)},
      },
      .binding_count = 2,
      .scratch_fill = 0xa5,
   };

   const bool ready = panvk_nir_exec_init(&exec);

   CHECK(ready, "%s: interpreter init failed", desc->name);
   if (!ready)
      return;

   printf("exec %s: %u byte(s) of scratch declared\n", desc->name,
          nir->scratch_size);

   exec.num_workgroups[0] = EXEC_RAYS / PANVK_RT_MONOLITHIC_LOCAL_SIZE;
   exec.num_workgroups[1] = 1;
   exec.num_workgroups[2] = 1;

   for (unsigned c = 0; c < ARRAY_SIZE(names); c++) {
      const uint32_t errors = exec.errors;
      const uint32_t oob = exec.scratch_oob;
      const float tmax = 100.0f;

      for (uint32_t i = 0; i < EXEC_RAYS * EXEC_REC; i++)
         exec_records[i] = EXEC_PREFILL;

      memset(exec.push, 0, sizeof(exec.push));
      memcpy(exec.push + 0, &tmax, 4);
      const uint32_t mask = 0xffu;
      const uint32_t flags = 0u;
      memcpy(exec.push + 4, &mask, 4);
      memcpy(exec.push + 8, &flags, 4);
      memcpy(exec.push + EXEC_SER_MODE_OFFSET, &modes[c], 4);

      const uint64_t table_addr = EXEC_TABLE_BASE;
      memcpy(exec.push + SYSVALS_PUSH_CONST_BASE +
                offsetof(struct panvk_compute_sysvals, rt_table_addr),
             &table_addr, sizeof(table_addr));

      exec.steps = 0;

      uint32_t failed_rays = 0;

      for (uint32_t wg = 0; wg < exec.num_workgroups[0]; wg++) {
         for (uint32_t l = 0; l < PANVK_RT_MONOLITHIC_LOCAL_SIZE; l++) {
            const uint32_t wg_id[3] = {wg, 0, 0};
            const uint32_t local[3] = {l, 0, 0};

            if (!panvk_nir_exec_invocation(&exec, wg_id, local))
               failed_rays++;
         }
      }

      uint32_t bad = 0;

      switch (modes[c]) {
      case 0u: {
         /* 与 trace_ray 等价：整数校验和与 flat_A 相同，代表记录逐条相同。 */
         const uint32_t sum = exec_checksum(exec_records);

         CHECK(sum == exec_passes_flat[0].checksum,
               "%s %s: checksum %u (expect %u)", desc->name, names[c], sum,
               exec_passes_flat[0].checksum);

         for (unsigned i = 0; i < ARRAY_SIZE(exec_rays_a); i++) {
            const struct exec_ray_expect *e = &exec_rays_a[i];
            const uint32_t *got = &exec_records[e->ray * EXEC_REC];
            uint32_t want[EXEC_REC];

            memcpy(want, e->rec, sizeof(want));
            if (e->second_ray)
               want[7] = 0;

            float got_t, want_t;
            memcpy(&got_t, &got[5], sizeof(got_t));
            memcpy(&want_t, &want[5], sizeof(want_t));

            bool same = fabsf(got_t - want_t) <= 1e-5f;
            for (uint32_t k = 0; k < EXEC_REC; k++)
               same = same && (k == 5 || got[k] == want[k]);

            CHECK(same, "%s %s ray %u: record differs from flat_A", desc->name,
                  names[c], e->ray);
            bad += same ? 0u : 1u;
         }
         break;
      }
      case 1u:
      case 5u:
         for (uint32_t r = 0; r < EXEC_RAYS; r++) {
            const uint32_t mask = exec_records[r * EXEC_REC + 7];

            if (mask != 0u) {
               bad++;
               if (bad <= 4u) {
                  const uint32_t *one = &exec_records[r * EXEC_REC];

                  printf("exec %s %s: ray=%u mismatch_mask=0x%x rec=[%u %u %u "
                         "%u %u %u %u]\n",
                         desc->name, names[c], r, mask, one[0], one[1], one[2],
                         one[3], one[4], one[5], one[6]);
               }
            }
         }
         break;
      case 2u:
         for (uint32_t r = 0; r < EXEC_RAYS; r++) {
            const uint32_t *one = &exec_records[r * EXEC_REC];

            bad += (one[0] != 0u || one[1] != 0xffu);
         }
         break;
      case 3u:
         for (uint32_t i = 0; i < EXEC_RAYS * EXEC_REC; i++)
            bad += exec_records[i] != EXEC_PREFILL;
         break;
      case 4u:
         for (uint32_t r = 0; r < EXEC_RAYS; r++) {
            const uint32_t *one = &exec_records[r * EXEC_REC];

            if (one[0] == 1u && (one[6] >> 8) != 0x22u)
               bad++;
            else if (one[0] != 0u && one[0] != 1u)
               bad++;
         }
         break;
      default:
         UNREACHABLE("unknown ser mode");
      }

      printf("exec %s %s: mode=%u mismatched=%u failed_rays=%u scratch_oob=%u "
             "scratch_high=%u steps=%" PRIu64 "\n",
             desc->name, names[c], modes[c], bad, failed_rays,
             exec.scratch_oob - oob, exec.scratch_high, exec.steps);

      CHECK(bad == 0 && failed_rays == 0 && exec.errors == errors &&
               exec.scratch_oob == oob,
            "%s %s: %u mismatched, %u failed ray(s), %u scratch access(es) out "
            "of bounds; first error: %s",
            desc->name, names[c], bad, failed_rays, exec.scratch_oob - oob,
            exec.errors != errors ? exec.first_error : "none");
   }

   panvk_nir_exec_finish(&exec);
}

/* ===== 第 4 步之二：不透明度微图场景（vkray 的 -omm 组） ===== */

/* 十六个微三角形质心的重心坐标（细分级 2，与 omm.rgen 的 OMM_UV 逐项相同）。u 是
 * 顶点 1 的权重、v 是顶点 2 的权重，与遍历查微贴图时用的两个重心坐标同序。 */
static const float omm_uv[16][2] = {
   {1.0f / 12.0f, 1.0f / 12.0f}, {1.0f / 6.0f, 1.0f / 6.0f},
   {1.0f / 3.0f, 1.0f / 12.0f},  {1.0f / 12.0f, 1.0f / 3.0f},
   {1.0f / 6.0f, 5.0f / 12.0f},  {1.0f / 3.0f, 1.0f / 3.0f},
   {5.0f / 12.0f, 5.0f / 12.0f}, {5.0f / 12.0f, 1.0f / 6.0f},
   {7.0f / 12.0f, 1.0f / 12.0f}, {2.0f / 3.0f, 1.0f / 6.0f},
   {5.0f / 6.0f, 1.0f / 12.0f},  {7.0f / 12.0f, 1.0f / 3.0f},
   {1.0f / 3.0f, 7.0f / 12.0f},  {1.0f / 6.0f, 2.0f / 3.0f},
   {1.0f / 12.0f, 7.0f / 12.0f}, {1.0f / 12.0f, 5.0f / 6.0f},
};

/* 十九条光线：0～15 打向带微贴图的三角形 0 的十六个微三角形质心，16～18 打向三个
 * 用特殊下标 -1、-2、-3 的三角形的质心。每条光线 8 个 uint 的记录。 */
#define OMM_GRID 16u
#define OMM_RAYS 19u
#define OMM_REC  8u
/* 单体路径按 16 个调用者一组派发，记录缓冲按整组开 */
#define OMM_RAYS_ROUNDED 32u

/* 场景：一个底层结构（一份几何、五个三角形）与一个顶层结构的三个实例。实例标志
 * 依次为 0、FORCE_OPACITY_MICROMAP_2_STATE、DISABLE_OPACITY_MICROMAPS，掩码
 * 0x01、0x02、0x04，自定义号 10、11、12。 */
#define OMM_SCENE_BASE      0x400000000ull
#define OMM_SCENE_SIZE      0x3000u
#define OMM_TLAS_ADDR       (OMM_SCENE_BASE + 0x0000u)
#define OMM_BLAS_ADDR       (OMM_SCENE_BASE + 0x1000u)
#define OMM_ARRAY_ADDR      (OMM_SCENE_BASE + 0x2000u)
#define OMM_TLAS_BVH_OFFSET 128u
#define OMM_BLAS_BVH_OFFSET 192u
/* 微贴图：头 64 字节、一个 8 字节的项描述、数据区从 80 起，四态细分级 2 的数据是
 * 16 个微三角形 × 2 位 = 4 字节。 */
#define OMM_DATA_OFFSET 80u
#define OMM_DATA_SIZE   4u

static uint64_t omm_scene_storage[OMM_SCENE_SIZE / 8];

static void *
omm_scene_at(uint64_t addr)
{
   return (uint8_t *)omm_scene_storage + (addr - OMM_SCENE_BASE);
}

/* 按本驱动的 BVH 与微贴图格式（bvh/pan_bvh.h、bvh/pan_omm.h）搭出 vkray -omm 组的
 * 场景，内容与 vkray.c 的 omm_setup 逐项相同：
 *   - 底层结构：一份几何、五个三角形，0 号 (0,0,2)、(1,0,2)、(0,1,2) 带微贴图，
 *     1～3 号在 x 方向各平移 10 且用特殊下标 -1、-2、-3，4 号是不透明挡板
 *     (-1,-1,4)～(3,3,4) 用特殊下标 -2；
 *   - 微贴图：四态、细分级 2，一个三角形项，状态按编号循环取透明、不透明、未知
 *     透明、未知不透明（即编号 & 3），数据按编号从 LSB 到 MSB 打包；
 *   - 顶层结构：三个实例都指向这份底层结构，标志与掩码见上。
 * 三角形叶的 reserved[0] 是 OMM 下标、reserved[1] 为 1（编码一遍写下的两个字段），
 * 几何描述表之后是 OMM 链接表，偏移记在头部的 instance_offset。 */
static void
exec_build_omm_scene(void)
{
   static const float verts[5][3][3] = {
      {{0.0f, 0.0f, 2.0f}, {1.0f, 0.0f, 2.0f}, {0.0f, 1.0f, 2.0f}},
      {{10.0f, 0.0f, 2.0f}, {11.0f, 0.0f, 2.0f}, {10.0f, 1.0f, 2.0f}},
      {{20.0f, 0.0f, 2.0f}, {21.0f, 0.0f, 2.0f}, {20.0f, 1.0f, 2.0f}},
      {{30.0f, 0.0f, 2.0f}, {31.0f, 0.0f, 2.0f}, {30.0f, 1.0f, 2.0f}},
      {{-1.0f, -1.0f, 4.0f}, {3.0f, -1.0f, 4.0f}, {-1.0f, 3.0f, 4.0f}},
   };
   /* 下标缓冲的内容：0 号是普通下标 0，1～4 号是特殊下标 -1、-2、-3、-2 */
   static const uint32_t omm_index[5] = {
      0u, 0xffffffffu, 0xfffffffeu, 0xfffffffdu, 0xfffffffeu,
   };

   memset(omm_scene_storage, 0, sizeof(omm_scene_storage));

   /* 微贴图：头 + 一项描述 + 数据区 */
   {
      struct pan_omm_header *hdr = omm_scene_at(OMM_ARRAY_ADDR);
      struct pan_omm_triangle *desc =
         (struct pan_omm_triangle *)((uint8_t *)hdr + PAN_OMM_HEADER_SIZE);
      uint8_t *data = (uint8_t *)hdr + OMM_DATA_OFFSET;

      hdr->magic = PAN_OMM_MAGIC;
      hdr->triangle_count = 1u;
      hdr->desc_offset = PAN_OMM_HEADER_SIZE;
      hdr->desc_size = PAN_OMM_DESC_SIZE;
      hdr->data_offset = OMM_DATA_OFFSET;
      hdr->data_size = OMM_DATA_SIZE;
      hdr->compacted_size = OMM_DATA_OFFSET + OMM_DATA_SIZE;
      hdr->serialization_size =
         PAN_OMM_SERIALIZATION_HEADER_SIZE + hdr->compacted_size;

      desc->data_offset = 0u;
      desc->subdivision_level = 2u;
      desc->format = PAN_OMM_FORMAT_4_STATE;

      for (uint32_t i = 0; i < OMM_GRID; i++) {
         const uint32_t bit = 2u * i;

         data[bit >> 3] |= (uint8_t)((i & 3u) << (bit & 7u));
      }
   }

   /* 底层结构：根 box32 的前三个儿子是三角形 0～2，第四个是装三角形 3、4 的内部
    * 结点（box32 只有四个儿子） */
   {
      struct pan_accel_struct_header *hdr = omm_scene_at(OMM_BLAS_ADDR);
      struct pan_accel_struct_geometry_info *geom =
         omm_scene_at(OMM_BLAS_ADDR + sizeof(*hdr));
      struct pan_accel_struct_omm_link *link =
         omm_scene_at(OMM_BLAS_ADDR + sizeof(*hdr) + sizeof(*geom));
      const uint64_t bvh = OMM_BLAS_ADDR + OMM_BLAS_BVH_OFFSET;
      const uint32_t tri[5] = {
         PAN_BVH_PACK_NODE_ID(256u, pan_bvh_node_triangle),
         PAN_BVH_PACK_NODE_ID(320u, pan_bvh_node_triangle),
         PAN_BVH_PACK_NODE_ID(384u, pan_bvh_node_triangle),
         PAN_BVH_PACK_NODE_ID(448u, pan_bvh_node_triangle),
         PAN_BVH_PACK_NODE_ID(512u, pan_bvh_node_triangle),
      };
      const uint32_t root_children[4] = {
         tri[0], tri[1], tri[2], PAN_BVH_PACK_NODE_ID(128u, pan_bvh_node_box32),
      };
      const vk_aabb root_boxes[4] = {
         exec_aabb(0.0f, 0.0f, 2.0f, 1.0f, 1.0f, 2.0f),
         exec_aabb(10.0f, 0.0f, 2.0f, 11.0f, 1.0f, 2.0f),
         exec_aabb(20.0f, 0.0f, 2.0f, 21.0f, 1.0f, 2.0f),
         exec_aabb(-1.0f, -1.0f, 2.0f, 31.0f, 3.0f, 4.0f),
      };
      const uint32_t inner_children[2] = {tri[3], tri[4]};
      const vk_aabb inner_boxes[2] = {
         exec_aabb(30.0f, 0.0f, 2.0f, 31.0f, 1.0f, 2.0f),
         exec_aabb(-1.0f, -1.0f, 4.0f, 3.0f, 3.0f, 4.0f),
      };

      hdr->bvh_offset = OMM_BLAS_BVH_OFFSET;
      hdr->geometry_type = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
      hdr->geometry_count = 1u;
      hdr->instance_offset = sizeof(*hdr) + sizeof(*geom);

      geom->primitive_count = 5u;
      geom->type = VK_GEOMETRY_TYPE_TRIANGLES_KHR;

      link->omm_addr = OMM_ARRAY_ADDR;
      link->flags =
         PAN_OMM_LINK_LINKED | (PAN_OMM_INDEX_U32 << PAN_OMM_LINK_INDEX_FORMAT_SHIFT);

      exec_init_box(omm_scene_at(bvh), 4, root_children, root_boxes);
      exec_init_box(omm_scene_at(bvh + 128u), 2, inner_children, inner_boxes);

      for (unsigned i = 0; i < 5; i++) {
         struct pan_bvh_triangle_node *tri_node =
            omm_scene_at(bvh + PAN_BVH_ID_TO_OFFSET(tri[i]));

         memcpy(tri_node->coords, verts[i], sizeof(verts[i]));
         tri_node->triangle_id = i;
         tri_node->geometry_id_and_flags = 0u;
         tri_node->reserved[0] = omm_index[i];
         tri_node->reserved[1] = 1u;
      }
   }

   /* 顶层结构：三个实例，标志与掩码按 vkray 的 omm_tlas_create */
   {
      struct pan_accel_struct_header *hdr = omm_scene_at(OMM_TLAS_ADDR);
      const uint64_t bvh = OMM_TLAS_ADDR + OMM_TLAS_BVH_OFFSET;
      static const uint32_t ids[3] = {10u, 11u, 12u};
      static const uint32_t masks[3] = {0x01u, 0x02u, 0x04u};
      static const uint32_t inst_flags[3] = {
         0u,
         PANVK_RT_INSTANCE_FORCE_OMM_2_STATE,
         PANVK_RT_INSTANCE_DISABLE_OMMS,
      };
      uint32_t children[3];
      vk_aabb boxes[3];

      hdr->bvh_offset = OMM_TLAS_BVH_OFFSET;
      hdr->geometry_type = VK_GEOMETRY_TYPE_INSTANCES_KHR;
      hdr->instance_count = 3u;

      for (unsigned i = 0; i < 3; i++) {
         children[i] =
            PAN_BVH_PACK_NODE_ID(128u + 128u * i, pan_bvh_node_instance);
         boxes[i] = exec_aabb(-1.0f, -1.0f, 2.0f, 31.0f, 3.0f, 4.0f);
      }

      exec_init_box(omm_scene_at(bvh), 3, children, boxes);

      for (unsigned i = 0; i < 3; i++) {
         struct pan_bvh_instance_node *node =
            omm_scene_at(bvh + PAN_BVH_ID_TO_OFFSET(children[i]));

         node->bvh_ptr =
            PAN_BVH_ADDR_TO_NODE(OMM_BLAS_ADDR + OMM_BLAS_BVH_OFFSET);
         node->bvh_offset = OMM_BLAS_BVH_OFFSET;
         node->custom_instance_and_mask = ids[i] | (masks[i] << 24);
         node->sbt_offset_and_flags =
            PAN_INSTANCE_NO_FORCE_NOT_OPAQUE | inst_flags[i];
         node->instance_id = i;

         node->otw_matrix.values[0][0] = 1.0f;
         node->otw_matrix.values[1][1] = 1.0f;
         node->otw_matrix.values[2][2] = 1.0f;
         node->wto_matrix.values[0][0] = 1.0f;
         node->wto_matrix.values[1][1] = 1.0f;
         node->wto_matrix.values[2][2] = 1.0f;
      }
   }
}

/* 着色器表：一个光线生成记录、一个未命中记录、一个命中组记录（组 2）。派发表按
 * 十九条光线派发，单体路径的入口按宽 × 高 × 深挡掉多出来的调用者。 */
static void
exec_build_omm_tables(const struct panvk_rt_pipeline *pipeline)
{
   uint8_t *sbt = (uint8_t *)exec_sbt_storage;

   memset(exec_sbt_storage, 0, sizeof(exec_sbt_storage));

   panvk_rt_write_handle(pipeline->groups[0].handle, sbt + EXEC_SBT_RAYGEN);
   panvk_rt_write_handle(pipeline->groups[1].handle, sbt + EXEC_SBT_MISS);
   panvk_rt_write_handle(pipeline->groups[2].handle, sbt + EXEC_SBT_HIT);

   exec_table.cmd = (VkTraceRaysIndirectCommand2KHR){
      .raygenShaderRecordAddress = EXEC_SBT_BASE + EXEC_SBT_RAYGEN,
      .raygenShaderRecordSize = EXEC_SBT_STRIDE,
      .missShaderBindingTableAddress = EXEC_SBT_BASE + EXEC_SBT_MISS,
      .missShaderBindingTableSize = EXEC_SBT_STRIDE,
      .missShaderBindingTableStride = EXEC_SBT_STRIDE,
      .hitShaderBindingTableAddress = EXEC_SBT_BASE + EXEC_SBT_HIT,
      .hitShaderBindingTableSize = EXEC_SBT_STRIDE,
      .hitShaderBindingTableStride = EXEC_SBT_STRIDE,
      .width = OMM_RAYS,
      .height = 1,
      .depth = 1,
   };
   exec_table.continuation_state = 0;
}

/* 微贴图状态值 × 两态折算 × 光线强制位的合成结果：0 忽略、1 不透明、2 非不透明
 * （分类表的四列）。 */
static uint32_t
omm_result(uint32_t value, uint32_t flags, bool force_two_state)
{
   if (value == 0u)
      return 0u;

   if (force_two_state) {
      if (value == 2u)
         value = 0u;
      else if (value == 3u)
         value = 1u;
   }

   if (value == 0u)
      return 0u;

   bool opaque = value == 1u;

   if ((flags & 0x1u) != 0u) /* gl_RayFlagsOpaqueEXT */
      opaque = true;
   else if ((flags & 0x2u) != 0u) /* gl_RayFlagsNoOpaqueEXT */
      opaque = false;

   return opaque ? 1u : 2u;
}

/* 一个三角形候选的分类：0 忽略（继续遍历）、1 不透明（提交、不调任意命中）、2 非
 * 不透明（调任意命中）。variant：0 实例标志 0、1 FORCE_OPACITY_MICROMAP_2_STATE、
 * 2 DISABLE_OPACITY_MICROMAPS。prim 0 是带微贴图的三角形，1～3 用特殊下标 -1、-2、
 * -3，4 是不透明挡板（特殊下标 -2）。 */
static uint32_t
omm_classify(uint32_t flags, uint32_t variant, uint32_t ray, uint32_t prim)
{
   if (variant == 2u) {
      /* 实例带 DISABLE_OPACITY_MICROMAPS：不看微贴图，按几何的不透明位（本几何
       * 为 0）判，与不带微贴图的场景相同。 */
      bool opaque = false;

      if ((flags & 0x1u) != 0u)
         opaque = true;
      else if ((flags & 0x2u) != 0u)
         opaque = false;

      return opaque ? 1u : 2u;
   }

   uint32_t value;

   if (prim == 0u && ray < OMM_GRID) {
      /* 编号即光线序号，状态是编号 & 3 */
      value = panvk_rt_omm_micro_index(omm_uv[ray][0], omm_uv[ray][1], 2u) & 3u;
   } else if (prim == 1u) {
      value = 0u; /* -1：整体透明 */
   } else if (prim == 3u) {
      value = 2u; /* -3：整体未知透明 */
   } else {
      value = 1u; /* -2：整体不透明（2 号与挡板 4 号） */
   }

   return omm_result(value, flags, (flags & 0x400u) != 0u || variant == 1u);
}

struct omm_expect {
   uint32_t hit, geom, prim, ah;
   float t;
};

/* CPU 参照：先三角形 0～3（t=2），再挡板 4（t=4，只在光线 0～15 的路上）。非不透明
 * 候选调任意命中，光线序号为奇数时接受、偶数时忽略；忽略之后继续枚举下一个候选。 */
static void
omm_expect(uint32_t flags, uint32_t variant, uint32_t ray, struct omm_expect *e)
{
   const uint32_t prim = ray < OMM_GRID ? 0u : (ray - OMM_GRID + 1u);
   uint32_t ah = 0u;
   uint32_t state = omm_classify(flags, variant, ray, prim);

   memset(e, 0, sizeof(*e));

   if (state == 1u) {
      e->hit = 1u;
      e->prim = prim;
      e->t = 2.0f;
   } else if (state == 2u) {
      ah++;
      if ((ray & 1u) != 0u) {
         e->hit = 1u;
         e->prim = prim;
         e->t = 2.0f;
      }
   }

   if (e->hit == 0u && ray < OMM_GRID) {
      state = omm_classify(flags, variant, ray, 4u);

      if (state == 1u) {
         e->hit = 1u;
         e->prim = 4u;
         e->t = 4.0f;
      } else if (state == 2u) {
         ah++;
         if ((ray & 1u) != 0u) {
            e->hit = 1u;
            e->prim = 4u;
            e->t = 4.0f;
         }
      }
   }

   e->ah = ah;
}

/* 一遍光线：推常量的第 0 个字是 tmax、第 1 个是实例掩码、第 2 个是光线标志
 * （vkray 的 VKRAY_RTP_PARAMS 前三个字段）。 */
struct omm_pass {
   const char *name;
   uint32_t flags;
   uint32_t variant;
};

/* 分类表的四列（四态、两态由光线标志、两态由实例标志、再加光线强制不透明与强制
 * 非不透明两列），以及实例带 DISABLE_OPACITY_MICROMAPS 的一列。 */
static const struct omm_pass omm_passes[] = {
   {"4state", 0x000u, 0u},
   {"2state_ray", 0x400u, 0u},
   {"2state_instance", 0x000u, 1u},
   {"force_opaque", 0x001u, 0u},
   {"force_no_opaque", 0x002u, 0u},
   {"disable_omms", 0x000u, 2u},
};

static void
exec_run_omm(const struct test_pipeline *desc,
             const struct panvk_rt_pipeline *pipeline, nir_shader *nir)
{
   static uint32_t records[OMM_RAYS_ROUNDED * OMM_REC];

   exec_build_omm_scene();
   exec_build_omm_tables(pipeline);

   struct panvk_nir_exec exec = {
      .shader = nir,
      .regions = {
         {OMM_SCENE_BASE, sizeof(omm_scene_storage),
          (uint8_t *)omm_scene_storage, "omm scene"},
         {EXEC_SBT_BASE, sizeof(exec_sbt_storage),
          (uint8_t *)exec_sbt_storage, "shader binding table"},
         {EXEC_TABLE_BASE, sizeof(exec_table), (uint8_t *)&exec_table,
          "trace rays command"},
      },
      .region_count = 3,
      .bindings = {
         {.set = 0, .binding = 0, .address = OMM_TLAS_ADDR},
         {.set = 0, .binding = 1, .data = (uint8_t *)records,
          .size = sizeof(records)},
      },
      .binding_count = 2,
      .scratch_fill = 0xa5,
   };

   const bool ready = panvk_nir_exec_init(&exec);

   CHECK(ready, "%s: interpreter init failed", desc->name);
   if (!ready)
      return;

   printf("exec %s: %u byte(s) of scratch declared\n", desc->name,
          nir->scratch_size);

   exec.num_workgroups[0] = DIV_ROUND_UP(OMM_RAYS, PANVK_RT_MONOLITHIC_LOCAL_SIZE);
   exec.num_workgroups[1] = 1;
   exec.num_workgroups[2] = 1;

   for (unsigned p = 0; p < ARRAY_SIZE(omm_passes); p++) {
      const struct omm_pass *pass = &omm_passes[p];
      const uint32_t errors = exec.errors;
      const uint32_t oob = exec.scratch_oob;
      const float tmax = 100.0f;
      const uint32_t mask = 1u << pass->variant;

      for (uint32_t i = 0; i < ARRAY_SIZE(records); i++)
         records[i] = EXEC_PREFILL;

      memset(exec.push, 0, sizeof(exec.push));
      memcpy(exec.push + 0, &tmax, 4);
      memcpy(exec.push + 4, &mask, 4);
      memcpy(exec.push + 8, &pass->flags, 4);

      const uint64_t table_addr = EXEC_TABLE_BASE;
      memcpy(exec.push + SYSVALS_PUSH_CONST_BASE +
                offsetof(struct panvk_compute_sysvals, rt_table_addr),
             &table_addr, sizeof(table_addr));

      exec.steps = 0;

      uint32_t failed_rays = 0;

      for (uint32_t wg = 0; wg < exec.num_workgroups[0]; wg++) {
         for (uint32_t l = 0; l < PANVK_RT_MONOLITHIC_LOCAL_SIZE; l++) {
            const uint32_t wg_id[3] = {wg, 0, 0};
            const uint32_t local[3] = {l, 0, 0};

            if (!panvk_nir_exec_invocation(&exec, wg_id, local))
               failed_rays++;
         }
      }

      uint32_t bad = 0;

      for (uint32_t r = 0; r < OMM_RAYS; r++) {
         const uint32_t *rec = &records[r * OMM_REC];
         struct omm_expect e;
         float t;

         omm_expect(pass->flags, pass->variant, r, &e);
         memcpy(&t, &rec[5], sizeof(t));

         const bool same = rec[0] == e.hit && rec[1] == e.geom &&
                           rec[2] == e.prim && rec[3] == r &&
                           rec[4] == e.ah && rec[7] == 0u &&
                           fabsf(t - e.t) <= 1e-5f;

         if (!same) {
            bad++;
            if (bad <= 4u) {
               printf("exec %s %s: ray=%u got=[%u %u %u %u %u %.6f %u %u] "
                      "want=[%u %u %u %u %u %.6f]\n",
                      desc->name, pass->name, r, rec[0], rec[1], rec[2], rec[3],
                      rec[4], (double)t, rec[6], rec[7], e.hit, e.geom, e.prim,
                      r, e.ah, (double)e.t);
            }
         }
      }

      printf("exec %s %s: rays=%u mismatched=%u failed_rays=%u scratch_oob=%u "
             "scratch_high=%u steps=%" PRIu64 "\n",
             desc->name, pass->name, OMM_RAYS, bad, failed_rays,
             exec.scratch_oob - oob, exec.scratch_high, exec.steps);

      CHECK(bad == 0 && failed_rays == 0 && exec.errors == errors &&
               exec.scratch_oob == oob,
            "%s %s: %u mismatched, %u failed ray(s), %u scratch access(es) out "
            "of bounds; first error: %s",
            desc->name, pass->name, bad, failed_rays, exec.scratch_oob - oob,
            exec.errors != errors ? exec.first_error : "none");
   }

   panvk_nir_exec_finish(&exec);
}

/* 把 (u, v) 空间里的三角形按三个中点四分成四个，递归 depth 次；对每个微三角形的
 * 质心取编号，核对 0～4^depth-1 各出现一次。 */
static void
omm_walk_micro(const float tri[3][2], uint32_t level, uint32_t depth,
               bool *seen, uint32_t *bad)
{
   if (depth == 0u) {
      const float u = (tri[0][0] + tri[1][0] + tri[2][0]) / 3.0f;
      const float v = (tri[0][1] + tri[1][1] + tri[2][1]) / 3.0f;
      const uint32_t idx = panvk_rt_omm_micro_index(u, v, level);

      if (idx >= (1u << (2u * level)) || seen[idx])
         (*bad)++;
      else
         seen[idx] = true;

      return;
   }

   const float m01[2] = {(tri[0][0] + tri[1][0]) * 0.5f,
                         (tri[0][1] + tri[1][1]) * 0.5f};
   const float m12[2] = {(tri[1][0] + tri[2][0]) * 0.5f,
                         (tri[1][1] + tri[2][1]) * 0.5f};
   const float m20[2] = {(tri[2][0] + tri[0][0]) * 0.5f,
                         (tri[2][1] + tri[0][1]) * 0.5f};
   const float sub[4][3][2] = {
      {{tri[0][0], tri[0][1]}, {m01[0], m01[1]}, {m20[0], m20[1]}},
      {{tri[1][0], tri[1][1]}, {m12[0], m12[1]}, {m01[0], m01[1]}},
      {{tri[2][0], tri[2][1]}, {m20[0], m20[1]}, {m12[0], m12[1]}},
      {{m01[0], m01[1]}, {m12[0], m12[1]}, {m20[0], m20[1]}},
   };

   for (unsigned i = 0; i < 4; i++)
      omm_walk_micro(sub[i], level, depth - 1u, seen, bad);
}

/* 编号函数逐例核对：细分级 1 的四个与细分级 2 的十六个质心各得一个编号，细分级 3
 * 的全部质心恰好是 0～63 的一个排列。 */
static void
check_omm_micro_index(void)
{
   static const float uv1[4][2] = {
      {1.0f / 6.0f, 1.0f / 6.0f},
      {1.0f / 3.0f, 1.0f / 3.0f},
      {2.0f / 3.0f, 1.0f / 6.0f},
      {1.0f / 6.0f, 2.0f / 3.0f},
   };
   const float tri[3][2] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}};
   uint32_t bad = 0;
   uint32_t bad_perm = 0;

   for (uint32_t i = 0; i < 4u; i++) {
      const uint32_t idx = panvk_rt_omm_micro_index(uv1[i][0], uv1[i][1], 1u);

      if (idx != i) {
         bad++;
         printf("omm micro index level 1 (%.6f, %.6f): got %u, want %u\n",
                (double)uv1[i][0], (double)uv1[i][1], idx, i);
      }
   }

   for (uint32_t i = 0; i < OMM_GRID; i++) {
      const uint32_t idx = panvk_rt_omm_micro_index(omm_uv[i][0], omm_uv[i][1], 2u);

      if (idx != i) {
         bad++;
         printf("omm micro index level 2 (%.6f, %.6f): got %u, want %u\n",
                (double)omm_uv[i][0], (double)omm_uv[i][1], idx, i);
      }
   }

   for (uint32_t level = 1; level <= 3u; level++) {
      bool seen[64] = {false};
      uint32_t before = bad_perm;

      omm_walk_micro(tri, level, level, seen, &bad_perm);
      for (uint32_t i = 0; i < (1u << (2u * level)); i++)
         bad_perm += seen[i] ? 0u : 1u;

      if (bad_perm != before)
         printf("omm micro index level %u: the centroids are not a permutation "
                "of 0..%u\n",
                level, (1u << (2u * level)) - 1u);
   }

   printf("omm micro index: cases=%u bad=%u permutations=%u bad=%u\n",
          4u + OMM_GRID, bad, 3u, bad_perm);
   CHECK(bad == 0 && bad_perm == 0,
         "omm micro index: %u wrong index(es), %u permutation error(s)", bad,
         bad_perm);
}

/* vkray 的 rtp_stack 打印的那几行：组里存在的着色器角色的组栈大小，以及缺省栈大小
 * 与编进着色器的两种栈容量（不带与带动态栈大小）。 */
static void
print_stack_sizes(const struct test_pipeline *desc,
                  const struct panvk_rt_pipeline *pipeline)
{
   static const char *const role_names[4] = {"general", "closest_hit",
                                             "any_hit", "intersection"};

   for (uint32_t g = 0; g < pipeline->group_count; g++) {
      const struct panvk_rt_group *group = &pipeline->groups[g];
      const uint32_t index[4] = {group->general, group->closest_hit,
                                 group->any_hit, group->intersection};
      const struct panvk_rt_group_stack_sizes sizes = {
         .general =
            panvk_nir_rt_calls_stage_stack_size(pipeline, group->general),
         .closest_hit =
            panvk_nir_rt_calls_stage_stack_size(pipeline, group->closest_hit),
         .any_hit =
            panvk_nir_rt_calls_stage_stack_size(pipeline, group->any_hit),
         .intersection =
            panvk_nir_rt_calls_stage_stack_size(pipeline, group->intersection),
         .has_intersection = group->intersection != VK_SHADER_UNUSED_KHR,
      };

      for (uint32_t role = 0; role < 4; role++) {
         if (index[role] == VK_SHADER_UNUSED_KHR)
            continue;

         printf("stack %s group=%u shader=%s bytes=%u\n", desc->name, g,
                role_names[role],
                panvk_rt_group_stack_size((VkShaderGroupShaderKHR)role,
                                          &sizes));
      }
   }

   const struct panvk_rt_kind_stack_sizes kinds =
      panvk_nir_rt_calls_kind_stack_sizes(pipeline);

   printf("stack %s default=%u capacity=%u dynamic_capacity=%u\n", desc->name,
          panvk_rt_default_stack_size(kinds.raygen, kinds.closest_hit,
                                      kinds.miss, kinds.intersection,
                                      kinds.any_hit, kinds.callable,
                                      desc->depth),
          panvk_nir_rt_calls_stack_capacity(pipeline, desc->depth, false),
          panvk_nir_rt_calls_stack_capacity(pipeline, desc->depth, true));
}

/* 深递归管线的栈预算（deep12～deep15）：每层最近命中的帧、栈容量、编出的每线程
 * 栈（TLS）与整块 TLS。
 *
 * 栈容量随递归深度线性增长，暂存区按 4 字节字自然降到每线程 TLS（bifrost_compile.c
 * 的 Valhall 暂存区布局、packed TLS 行不得跨 16 字节）；每线程栈再按 2 的幂取档
 * （panvk_tls_layout.h 的 panvk_tls_stack_bytes），整块 TLS 因此按档翻倍，档内是
 * 每线程栈 × 每核实例数 × 核号范围。
 *
 * 上限按深度 15 定：最近命中的帧不超过 112 字节、栈容量不超过 1744 字节、tls_size
 * 不超过 2 KiB、每线程栈不超过 8 KiB；rec_tri_deep15 / rec_tail15 / rec_ho15 与
 * 会发光线的 rec_*_trace* 一族都在 report_stack_budget 里受 tls_size 上限约束。 */
#define DEEP_MAX_CLOSEST_HIT_STACK 112u
#define DEEP_MAX_CAPACITY          1744u
#define DEEP_MAX_TLS_SIZE          2048u
#define DEEP_MAX_PER_THREAD_TLS    8192u
/* 会发光线的最近命中那一族（rec_tri_trace*／rec_aabb_trace*，即 CTS recursiveTraces_*
 * 的真形状）的上限：原先每层帧 208 字节、深度 15 的容量 3184 字节、每线程 TLS
 * 13808 字节 → 16 KiB 一档、整块 608 MiB。上一轮把帧压到 76 字节、容量 1180 字节，
 * 但光追暂存区仍按 vec4 口径重排（每 4 字节字占 16 字节线程栈），每线程 TLS 是
 * 5808/5872 字节 → 8 KiB 一档、整块 304 MiB。
 *
 * 本轮去掉 vec4 特判：nir_lower_scratch_to_var 把整段暂存区换成 uint[words]，自然
 * 布局下每个字 4 字节，原字节偏移不变（TLS 4× 压缩），每线程 TLS <= 2 KiB 一档。
 * 实测改前 rec_tri_trace15 tls=5808、rec_aabb_trace15 tls=5872（每线程均 8 KiB、
 * 整块 304 MiB）；改后分别 1584 与 1632（每线程 2048 B、整块 79,691,776 B ≈ 76 MiB）。
 * 上限同时钉住 tls_size 与每线程 TLS，防止再退回 4× 膨胀。 */
#define TRACE_MAX_CLOSEST_HIT_STACK 112u
#define TRACE_MAX_CAPACITY          1756u
#define TRACE_MAX_TLS_SIZE          2048u
#define TRACE_MAX_PER_THREAD_TLS    2048u
/* panvk_tls_layout.h 的取法：每核 TLS 实例数是 THREAD_MAX_THREADS，本板 4 个核、
 * 最高核号 18（shader_present 0、2、16、18） */
#define DEEP_TLS_INSTANCES_PER_CORE 2048u
#define DEEP_TLS_CORE_ID_RANGE      19u

static void
report_stack_budget(const struct test_pipeline *desc,
                    const struct panvk_rt_pipeline *pipeline, uint32_t tls_size,
                    struct shader_shape shape)
{
   const struct panvk_rt_kind_stack_sizes kinds =
      panvk_nir_rt_calls_kind_stack_sizes(pipeline);
   const uint32_t capacity =
      panvk_nir_rt_calls_stack_capacity(pipeline, desc->depth, false);
   const uint32_t per_thread = panvk_tls_stack_bytes(tls_size);
   const uint64_t block = panvk_tls_total_size(per_thread,
                                              DEEP_TLS_INSTANCES_PER_CORE,
                                              DEEP_TLS_CORE_ID_RANGE);
   const bool tracing = strstr(desc->name, "_trace") != NULL;
   const uint32_t max_frame =
      tracing ? TRACE_MAX_CLOSEST_HIT_STACK : DEEP_MAX_CLOSEST_HIT_STACK;
   const uint32_t max_capacity =
      tracing ? TRACE_MAX_CAPACITY : DEEP_MAX_CAPACITY;
   const uint32_t max_tls = tracing ? TRACE_MAX_TLS_SIZE : DEEP_MAX_TLS_SIZE;
   const uint32_t max_per_thread =
      tracing ? TRACE_MAX_PER_THREAD_TLS : DEEP_MAX_PER_THREAD_TLS;

   printf("deep %s: depth=%u closest_hit stack=%u capacity=%u tls=%u "
          "per_thread=%u block=%" PRIu64 " code=%u scratch_ld=%u "
          "scratch_st=%u global_ld=%u\n",
          desc->name, desc->depth, kinds.closest_hit, capacity, tls_size,
          per_thread, block, shape.instrs, shape.scratch_ld, shape.scratch_st,
          shape.global_ld);

   CHECK(kinds.closest_hit <= max_frame,
         "%s: closest-hit stack %u byte(s), want <= %u", desc->name,
         kinds.closest_hit, max_frame);
   CHECK(capacity <= max_capacity,
         "%s: stack capacity %u byte(s), want <= %u", desc->name, capacity,
         max_capacity);
   CHECK(tls_size <= max_tls,
         "%s: tls_size %u byte(s), want <= %u", desc->name, tls_size,
         max_tls);
   CHECK(per_thread <= max_per_thread,
         "%s: %u byte(s) of per-thread TLS, want <= %u", desc->name,
         per_thread, max_per_thread);
}

/* 编译一份已接好阶段表与组表的非库管线：选路径、生成、预处理、编出二进制。阶段的
 * NIR 借自库管线，这里不释放。 */
static void
build_and_compile(const struct test_pipeline *desc,
                  struct panvk_rt_pipeline *pipeline,
                  struct vk_descriptor_set_layout *set_layout)
{
   const uint32_t stage_count = pipeline->stage_count;
   const uint32_t group_count = pipeline->group_count;
   uint32_t trace_ray_count = 0;

   CHECK(panvk_rt_pipeline_traversal_trace_ray_stage(
            pipeline->stages, stage_count, &trace_ray_count) == stage_count,
         "%s: an any-hit or intersection stage has %u trace_ray", desc->name,
         trace_ray_count);

   const enum panvk_rt_loop_path_reason reason =
      panvk_rt_pipeline_loop_path_reason(pipeline, 0);
   CHECK(reason == desc->expected_reason, "%s: path reason %d, want %d",
         desc->name, (int)reason, (int)desc->expected_reason);

   struct vk_device *device = &offline->dev.vk;
   struct vk_pipeline_robustness_state rs;

   vk_pipeline_robustness_state_fill(device, &rs, NULL, NULL);

   const struct nir_shader_compiler_options *nir_options =
      device->shader_ops->get_nir_options(device->physical, MESA_SHADER_COMPUTE,
                                          &rs);
   const struct panvk_rt_compile_options opts = {
      .sysval_base = SYSVALS_PUSH_CONST_BASE,
      .table_addr_offset =
         (uint32_t)offsetof(struct panvk_compute_sysvals, rt_table_addr),
   };
   uint32_t scratch_size = 0;
   nir_shader *nir = NULL;
   const VkPipelineCreateFlags2KHR create_flags =
      desc->exec_omm ? VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT :
                       0;

   if (reason == PANVK_RT_LOOP_PATH_NONE) {
      STEP("%s: monolithic path builds the pipeline shader (%u stage(s), %u "
           "group(s))",
           desc->name, stage_count, group_count);
      nir = panvk_nir_rt_build_monolithic(pipeline, &opts, create_flags,
                                          nir_options, &scratch_size);
   } else {
      STEP("%s: dispatch loop path splits the stages (%u stage(s), %u "
           "group(s))",
           desc->name, stage_count, group_count);
      const bool split = panvk_nir_rt_calls_split(
         pipeline, &opts, pipeline->segment_ctx, &pipeline->segments);
      CHECK(split, "%s: no stage was split", desc->name);

      if (split) {
         if (desc->min_last_stage_stack != 0 && stage_count > 0) {
            const uint32_t last_stack = panvk_nir_rt_calls_stage_stack_size(
               pipeline, stage_count - 1);
            CHECK(last_stack >= desc->min_last_stage_stack,
                  "%s: stage %u split stack_size %u, want >= %u", desc->name,
                  stage_count - 1, last_stack, desc->min_last_stage_stack);
         }

         /* 恢复段（调用点之后的那一段）：改动之后**所有**恢复段都在同趟续跑相里被调者
          * 返回的同一趟里接着跑，因此只要有调用点，这一相就被跑到——rec_tail* 与
          * rec_tri_deep* 两族都有。段数只用来打印，判据在解释器的趟数读数上
          * （exec_run_rec_deep 的 trips）。 */
         unsigned resume_segments = 0;

         for (uint32_t i = 0; i < pipeline->segments.stage_count; i++) {
            const struct panvk_rt_stage_segments *stage =
               &pipeline->segments.stages[i];

            for (uint32_t j = 1; j < stage->segment_count; j++)
               resume_segments++;
         }

         if (resume_segments != 0)
            printf("%s: %u resume segment(s)\n", desc->name, resume_segments);

         if (strcmp(desc->name, "rec_tail15") == 0 ||
             strcmp(desc->name, "rec_ho15") == 0)
            CHECK(resume_segments > 0,
                  "%s: no resume segment, the same-trip phase is not exercised",
                  desc->name);

         const uint32_t capacity =
            panvk_nir_rt_calls_stack_capacity(pipeline, desc->depth, false);

         pipeline->stack_capacity = capacity;

         STEP("%s: dispatch loop path inlines the segments (stack capacity %u "
              "byte(s))",
              desc->name, capacity);
         nir = panvk_nir_rt_calls_build_loop(pipeline, &opts, create_flags,
                                             nir_options, capacity,
                                             &scratch_size);
      }
   }

   CHECK(nir != NULL, "%s: the pipeline shader was not generated", desc->name);
   if (nir == NULL)
      return;

   nir_validate_shader(nir, "pipeline shader after generation");
   CHECK(count_rt_intrinsics(nir) == 0,
         "%s: %u ray tracing intrinsic(s) left after generation", desc->name,
         count_rt_intrinsics(nir));

   if (getenv("E759_DUMP") != NULL) {
      nir_print_shader(nir, stdout);
   }

   STEP("%s: driver preprocesses the pipeline shader (scratch %u byte(s))",
        desc->name, scratch_size);
   device->shader_ops->preprocess_nir(device->physical, nir, &rs);
   nir_validate_shader(nir, "pipeline shader after preprocessing");

   /* 送进编译入口的就是预处理之后的这一份：静态形状在这里量 */
   const struct shader_shape shape = measure_shader_shape(nir);

   /* 非 OMM 管线（不带 OPACITY_MICROMAP 管线创建位）不得生成 OMM 分类 IR：同一份
    * omm 管线按 flags=0 再生成一份单体 NIR，核对两点：
    *   - 三角形叶子 reserved 的 8 B（2x32、对齐 64、偏移 reserved%64）全局读精确为 0，
    *     OMM 版本为 1；
    *   - 全局读总数严格少于 OMM 版本（少掉 reserved 读与 panvk_rt_omm_state 里的
    *     若干读）。注意指令总数不一定更少（实测非 OMM 1917 条 vs OMM 1344 条），
    *     不作指令数判据。OMM 管线本身已在下面的解释器里按六种标志组合逐格验过。 */
   if (desc->exec_omm) {
      uint32_t no_omm_scratch = 0;
      nir_shader *no_omm = panvk_nir_rt_build_monolithic(
         pipeline, &opts, 0, nir_options, &no_omm_scratch);

      CHECK(no_omm != NULL, "%s: non-OMM variant was not generated",
            desc->name);
      if (no_omm != NULL) {
         nir_validate_shader(no_omm, "non-OMM pipeline shader");
         const struct shader_shape no_omm_shape = measure_shader_shape(no_omm);
         printf("omm flags: omm global_ld=%u reserved_omm_ld=%u instrs=%u; "
                "non-OMM global_ld=%u reserved_omm_ld=%u instrs=%u\n",
                shape.global_ld, shape.reserved_omm_ld, shape.instrs,
                no_omm_shape.global_ld, no_omm_shape.reserved_omm_ld,
                no_omm_shape.instrs);
         CHECK(shape.reserved_omm_ld == 1,
               "%s: OMM pipeline has %u triangle reserved load(s), want 1",
               desc->name, shape.reserved_omm_ld);
         CHECK(no_omm_shape.reserved_omm_ld == 0,
               "%s: non-OMM pipeline still performs the 8 B triangle reserved "
               "global load (%u load(s), want 0)",
               desc->name, no_omm_shape.reserved_omm_ld);
         CHECK(shape.global_ld > no_omm_shape.global_ld,
               "%s: non-OMM pipeline still performs %u global load(s) (OMM "
               "pipeline %u): the triangle reserved read or OMM classification "
               "IR was not skipped",
               desc->name, no_omm_shape.global_ld, shape.global_ld);
         ralloc_free(no_omm);
      }
   }

   if (desc->exec_vkray || desc->exec_large_array || desc->exec_ser ||
       desc->exec_ser_chit || desc->exec_omm) {
      /* 编译入口会改动 NIR，执行用预处理之后的一份副本 */
      nir_shader *exec_nir = nir_shader_clone(NULL, nir);

      if (desc->exec_vkray) {
         if (reason != PANVK_RT_LOOP_PATH_NONE)
            print_stack_sizes(desc, pipeline);

         STEP("%s: interpreter runs the preprocessed pipeline shader on the "
              "vkray scene",
              desc->name);
         exec_pipeline(desc, pipeline, exec_nir,
                       reason == PANVK_RT_LOOP_PATH_NONE);
      } else if (desc->exec_ser) {
         STEP("%s: interpreter runs the six invocation reorder modes on the "
              "vkray scene",
              desc->name);
         exec_run_ser(desc, pipeline, exec_nir);
      } else if (desc->exec_ser_chit) {
         if (reason != PANVK_RT_LOOP_PATH_NONE)
            print_stack_sizes(desc, pipeline);

         STEP("%s: interpreter runs the closest-hit hit object on the vkray "
              "scene",
              desc->name);
         exec_run_ser_chit(desc, pipeline, exec_nir);
      } else if (desc->exec_omm) {
         STEP("%s: interpreter runs the six opacity micromap flag "
              "combinations on the omm scene",
              desc->name);
         exec_run_omm(desc, pipeline, exec_nir);
      } else {
         STEP("%s: interpreter runs the preprocessed large_array shader",
              desc->name);
         exec_large_array(desc, pipeline, exec_nir);
      }
      ralloc_free(exec_nir);
   }

   /* CTS recursiveTraces_tri_15 的真形状跑满深度 15：静态形状（report_stack_budget）
    * 只说容量是多少，栈够不够、调度循环退不退只有执行一遍才知道。只在深度 15 上跑——
    * 着色器里的层号上限写死 15，深度 12 的那一份装配同样的着色器会按更小的容量越界，
    * 那不是缺陷。 */
   if (strcmp(desc->name, "rec_tri_deep15") == 0 ||
       strcmp(desc->name, "rec_tail15") == 0 ||
       strcmp(desc->name, "rec_ho15") == 0) {
      nir_shader *exec_nir = nir_shader_clone(NULL, nir);

      if (reason != PANVK_RT_LOOP_PATH_NONE)
         print_stack_sizes(desc, pipeline);

      STEP("%s: interpreter runs the depth-%u recursive closest hit to the "
           "deepest level",
           desc->name, desc->depth);
      exec_run_rec_deep(desc, pipeline, exec_nir);
      ralloc_free(exec_nir);
   }

   STEP("%s: driver compiles the pipeline shader to a v10 binary", desc->name);
   struct vk_descriptor_set_layout *set_layouts[] = {set_layout};
   struct vk_shader_compile_info info = {
      .stage = MESA_SHADER_COMPUTE,
      .nir = nir,
      .robustness = &rs,
      .set_layout_count = set_layout != NULL ? 1 : 0,
      .set_layouts = set_layouts,
   };
   struct panvk_shader *shader = NULL;
   VkResult result = panvk_per_arch(compile_shader_variants)(
      &offline->dev, &info, NULL, NULL, NULL, &device->enabled_features, true,
      &device->alloc, &shader);

   CHECK(result == VK_SUCCESS && shader != NULL,
         "%s: compile_shader_variants returned %d", desc->name, result);
   if (result == VK_SUCCESS && shader != NULL) {
      const struct panvk_shader_variant *variant =
         panvk_shader_only_variant(shader);

      CHECK(variant->bin_size > 0, "%s: empty binary", desc->name);
      if (desc->min_tls_size != 0)
         CHECK(variant->info.tls_size >= desc->min_tls_size,
               "%s: tls_size %u, want >= %u", desc->name,
               variant->info.tls_size, desc->min_tls_size);
      printf("%s: %u stage(s), %u group(s), %s path, binary %u byte(s), tls "
             "%u byte(s)\n",
             desc->name, stage_count, group_count,
             reason == PANVK_RT_LOOP_PATH_NONE ? "monolithic" : "dispatch loop",
             variant->bin_size, variant->info.tls_size);

      if (reason != PANVK_RT_LOOP_PATH_NONE && desc->depth >= 12)
         report_stack_budget(desc, pipeline, variant->info.tls_size, shape);
   }

   /* 编译入口不释放 NIR（compile_shaders 那一层才释放）；着色器对象只占主机内存，
    * 进程结束时一并归还（与 panvk_spv_to_pnir 相同） */
   ralloc_free(nir);
}

/* 库的阶段大小与库接口上限：用驱动入口建库，测试侧独立按同一公式算出每个阶段的
 * 载荷/命中属性块大小，再核对存进阶段的 hit_attrib_size；接口上限取"实际大小"与
 * "实际大小减一"两个值，前者成功、后者以 VK_ERROR_INITIALIZATION_FAILED 拒绝。
 * 顺带核对移进入口的系统值都在入口块（panvk_rt_move_sysval_to_entry）。 */
static void
run_library_sizes_and_interface(void)
{
   uint32_t any_payload = 0;
   uint32_t any_hit_attrib = 0;
   unsigned moved_total = 0;

   for (unsigned l = 0; l < ARRAY_SIZE(linked_libs); l++) {
      const struct test_library *lib = &linked_libs[l];
      VkPipeline handle = VK_NULL_HANDLE;
      VkResult result = create_library_handle(lib, 2, NULL, &handle);

      CHECK(result == VK_SUCCESS && handle != VK_NULL_HANDLE,
            "%s: vkCreateRayTracingPipelinesKHR returned %d", lib->name, result);
      if (result != VK_SUCCESS || handle == VK_NULL_HANDLE)
         continue;

      struct panvk_rt_pipeline *pipeline = panvk_rt_pipeline_from_handle(handle);
      uint32_t payload_size = 0;
      uint32_t hit_attrib_size = 0;

      for (uint32_t i = 0; i < pipeline->stage_count; i++) {
         const struct panvk_rt_stage *stage = &pipeline->stages[i];
         const char *name = lib->stages[i]->name;

         CHECK(stage->nir != NULL, "%s: stage %u has no NIR", name, i);
         if (stage->nir == NULL)
            continue;

         const uint32_t payload = test_declared_block_size(
            stage->nir, nir_var_shader_call_data);
         const uint32_t hit_attrib = test_declared_block_size(
            stage->nir, nir_var_ray_hit_attrib);

         payload_size = MAX2(payload_size, payload);
         hit_attrib_size = MAX2(hit_attrib_size, hit_attrib);

         /* 驱动存下的命中属性块大小必须等于测试侧独立算出的值 */
         CHECK(stage->hit_attrib_size == hit_attrib,
               "%s: stage %u declares %u byte(s) of hit attributes, the driver "
               "stored %u",
               name, i, hit_attrib, stage->hit_attrib_size);

         moved_total += check_moved_sysvals_at_entry(stage->nir, name);
      }

      any_payload = MAX2(any_payload, payload_size);
      any_hit_attrib = MAX2(any_hit_attrib, hit_attrib_size);

      const VkRayTracingPipelineInterfaceCreateInfoKHR exact = {
         .sType =
            VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_INTERFACE_CREATE_INFO_KHR,
         .maxPipelineRayPayloadSize = payload_size,
         .maxPipelineRayHitAttributeSize = hit_attrib_size,
      };

      VkPipeline accepted = VK_NULL_HANDLE;
      result = create_library_handle(lib, 2, &exact, &accepted);

      CHECK(result == VK_SUCCESS && accepted != VK_NULL_HANDLE,
            "%s: exact interface limits (%u payload, %u hit attribute) were "
            "rejected with %d",
            lib->name, payload_size, hit_attrib_size, result);
      if (result == VK_SUCCESS && accepted != VK_NULL_HANDLE)
         vk_common_DestroyPipeline(panvk_device_to_handle(&offline->dev),
                                   accepted, NULL);

      if (payload_size > 0) {
         VkRayTracingPipelineInterfaceCreateInfoKHR too_small = exact;

         too_small.maxPipelineRayPayloadSize = payload_size - 1;
         VkPipeline rejected = VK_NULL_HANDLE;

         result = create_library_handle(lib, 2, &too_small, &rejected);
         CHECK(result == VK_ERROR_INITIALIZATION_FAILED &&
                  rejected == VK_NULL_HANDLE,
               "%s: maxPipelineRayPayloadSize %u < the declared %u returned %d, "
               "want VK_ERROR_INITIALIZATION_FAILED",
               lib->name, too_small.maxPipelineRayPayloadSize, payload_size,
               result);
      }

      if (hit_attrib_size > 0) {
         VkRayTracingPipelineInterfaceCreateInfoKHR too_small = exact;

         too_small.maxPipelineRayHitAttributeSize = hit_attrib_size - 1;
         VkPipeline rejected = VK_NULL_HANDLE;

         result = create_library_handle(lib, 2, &too_small, &rejected);
         CHECK(result == VK_ERROR_INITIALIZATION_FAILED &&
                  rejected == VK_NULL_HANDLE,
               "%s: maxPipelineRayHitAttributeSize %u < the declared %u "
               "returned %d, want VK_ERROR_INITIALIZATION_FAILED",
               lib->name, too_small.maxPipelineRayHitAttributeSize,
               hit_attrib_size, result);
      }

      vk_common_DestroyPipeline(panvk_device_to_handle(&offline->dev), handle,
                                NULL);
   }

   CHECK(any_payload > 0,
         "library interface: no library stage declares a payload block");
   CHECK(any_hit_attrib > 0,
         "library interface: no library stage declares a hit attribute block");
   CHECK(moved_total > 0,
         "sysval move: no library stage had a movable ray system value");
}

/* 最终管线按库链接：阶段共用库的 NIR、组按库的阶段起点换算、句柄沿用；深度不等时
 * 在链接处拒绝。动态栈大小与 VkPipelineDynamicStateCreateInfo 的两处（直接给与挂在
 * VkPipelineCreateInfoKHR::pNext 上）要在链接成功之后才可观察，而离线设备没有可
 * 上传的显存池（非库管线的创建在编译后的上传处访问空池崩溃），本档不可达；函数
 * 因此不保留 dynamic / nested_dynamic 两个参数与它们恒为假的分支，pNext 与
 * pDynamicState 都留空。 */
static VkResult
create_final_pipeline(VkPipelineLayout layout, const VkPipeline *libraries,
                      uint32_t library_count, uint32_t depth,
                      VkPipeline *out_pipeline)
{
   *out_pipeline = VK_NULL_HANDLE;

   const VkPipelineLibraryCreateInfoKHR library_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR,
      .libraryCount = library_count,
      .pLibraries = libraries,
   };

   const VkRayTracingPipelineCreateInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR,
      .pNext = NULL,
      .flags = 0,
      .stageCount = 0,
      .pStages = NULL,
      .groupCount = 0,
      .pGroups = NULL,
      .maxPipelineRayRecursionDepth = depth,
      .layout = layout,
      .pLibraryInfo = &library_info,
      .pLibraryInterface = NULL,
      .pDynamicState = NULL,
   };

   return panvk_per_arch(CreateRayTracingPipelinesKHR)(
      panvk_device_to_handle(&offline->dev), VK_NULL_HANDLE, VK_NULL_HANDLE, 1,
      &info, NULL, out_pipeline);
}

static void
run_pipeline_create_semantics(struct vk_descriptor_set_layout *set_layout)
{
   const VkDescriptorSetLayout set_handle =
      vk_descriptor_set_layout_to_handle(set_layout);
   const VkPushConstantRange push_range = {
      .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
      .offset = 0,
      .size = 256,
   };
   const VkPipelineLayoutCreateInfo layout_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &set_handle,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &push_range,
   };
   VkPipelineLayout layout = VK_NULL_HANDLE;
   STEP("final pipeline: creating the pipeline layout");
   VkResult result = vk_common_CreatePipelineLayout(
      panvk_device_to_handle(&offline->dev), &layout_info, NULL, &layout);

   CHECK(result == VK_SUCCESS && layout != VK_NULL_HANDLE,
         "final pipeline: vkCreatePipelineLayout returned %d", result);
   if (result != VK_SUCCESS || layout == VK_NULL_HANDLE)
      return;

   const uint32_t depth = 2;
   VkPipeline libraries[ARRAY_SIZE(linked_libs)] = {VK_NULL_HANDLE};
   bool created = true;

   for (unsigned i = 0; i < ARRAY_SIZE(linked_libs) && created; i++) {
      STEP("final pipeline: creating library %u", i);
      result = create_library_handle(&linked_libs[i], depth, NULL,
                                     &libraries[i]);
      CHECK(result == VK_SUCCESS && libraries[i] != VK_NULL_HANDLE,
            "%s: library creation returned %d", linked_libs[i].name, result);
      created = result == VK_SUCCESS && libraries[i] != VK_NULL_HANDLE;
   }

   /* 离线设备没有可上传的显存池，非库管线的创建在编译后的上传处访问空池崩溃
    * （panvk_shader_upload → panvk_pool_alloc_backing）。因此这里只走到编译之前的
    * 链接检查：深度不等的最终管线必须在 panvk_rt_pipeline_link_libraries 处被拒绝，
    * 不能落到编译。缺省栈大小、动态栈标志与链接成功后的阶段/组表在
    * offline_compile_raytracing 那一档才可达。 */
   if (created) {
      VkPipeline mismatched = VK_NULL_HANDLE;

      result = create_final_pipeline(layout, libraries,
                                     ARRAY_SIZE(linked_libs), depth - 1,
                                     &mismatched);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED && mismatched == NULL,
            "final pipeline: a %u-depth final pipeline over %u-depth libraries "
            "returned %d, want VK_ERROR_INITIALIZATION_FAILED "
            "(panvk_rt_pipeline_link_libraries must reject the depth mismatch "
            "before compiling)",
            depth - 1, depth, result);
   }

   for (unsigned i = 0; i < ARRAY_SIZE(linked_libs); i++) {
      if (libraries[i] != VK_NULL_HANDLE)
         vk_common_DestroyPipeline(panvk_device_to_handle(&offline->dev),
                                   libraries[i], NULL);
   }

   vk_common_DestroyPipelineLayout(panvk_device_to_handle(&offline->dev),
                                   layout, NULL);
}

/* 一份管线从建库到编出二进制。 */
static void
run_pipeline(const struct test_pipeline *desc,
             struct vk_descriptor_set_layout *set_layout)
{
   struct panvk_rt_pipeline *libs[2] = {NULL, NULL};
   uint32_t stage_count = 0;
   uint32_t group_count = 0;
   bool created = true;

   assert(desc->library_count <= ARRAY_SIZE(libs));

   for (uint32_t i = 0; i < desc->library_count && created; i++) {
      STEP("%s: driver creates %s (SPIR-V to stage NIR)", desc->name,
           desc->libraries[i].name);
      libs[i] = create_library(&desc->libraries[i], desc->depth,
                               desc->library_interface);
      created = libs[i] != NULL;

      if (created) {
         stage_count += libs[i]->stage_count;
         group_count += libs[i]->group_count;
      }
   }

   if (created) {
      /* 按驱动链接库的次序接成一条非库管线（panvk_rt_pipeline_link_libraries）：
       * 阶段接在后面、共用库的 NIR，组的下标按该库的阶段起点换算，句柄沿用。只有
       * 一个库时就是那个库自己的表。 */
      struct panvk_rt_pipeline pipeline = {
         .max_ray_recursion_depth = desc->depth,
         .stage_count = stage_count,
         .stages = calloc(stage_count, sizeof(struct panvk_rt_stage)),
         .group_count = group_count,
         .groups = calloc(group_count, sizeof(struct panvk_rt_group)),
         .segment_ctx = ralloc_context(NULL),
      };
      uint32_t stage_base = 0;
      uint32_t group_base = 0;

      assert(pipeline.stages != NULL && pipeline.groups != NULL);

      for (uint32_t i = 0; i < desc->library_count; i++) {
         for (uint32_t j = 0; j < libs[i]->stage_count; j++)
            pipeline.stages[stage_base + j] = libs[i]->stages[j];
         for (uint32_t j = 0; j < libs[i]->group_count; j++)
            panvk_rt_group_rebase(&libs[i]->groups[j], stage_base,
                                  &pipeline.groups[group_base + j]);

         stage_base += libs[i]->stage_count;
         group_base += libs[i]->group_count;
      }

      /* 与 panvk_vX_rt_pipeline.c 建管线时同一步：递归管线（最近命中/未命中里发光线）
       * 由它决定深递归是否编进跨提交续跑。 */
      pipeline.is_recursive = panvk_rt_pipeline_is_recursive(&pipeline);

      build_and_compile(desc, &pipeline, set_layout);

      ralloc_free(pipeline.segment_ctx);
      free(pipeline.stages);
      free(pipeline.groups);
   }

   for (uint32_t i = 0; i < ARRAY_SIZE(libs); i++) {
      if (libs[i] != NULL)
         vk_common_DestroyPipeline(panvk_device_to_handle(&offline->dev),
                                   panvk_rt_pipeline_to_handle(libs[i]), NULL);
   }
}

/* 紧排数组 rayQueryEXT[48] 的端到端主机解释执行与 v10 编译核对：
 * 在 vkray 场景上动态索引 48 条查询，逐一验证不透明三角形命中、非不透明三角形
 * 确认提交、程序化 AABB 生成命中与未命中四种路径的 committed type、t、geometry_id
 * 与 instance_custom_index，并确认 0 越界暂存区访问与暂存区 <= 16 KiB。 */
static void
run_rq_array_exec(void)
{
   struct vk_device *device = &offline->dev.vk;
   struct vk_pipeline_robustness_state rs;

   vk_pipeline_robustness_state_fill(device, &rs, NULL, NULL);
   const struct nir_shader_compiler_options *nir_options =
      device->shader_ops->get_nir_options(device->physical, MESA_SHADER_COMPUTE,
                                          &rs);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, nir_options, "rq_array_exec");
   b.shader->info.workgroup_size[0] = 48;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;
   b.shader->info.ray_queries = 1;

   nir_variable *rqs = nir_variable_create(
      b.shader, nir_var_shader_temp,
      glsl_array_type(glsl_uint64_t_type(), 48, 0), "rayQueries");
   rqs->data.ray_query = true;

   /* 输入表在 EXEC_SBT_BASE：每 lane 4 uint = (good_idx, proc_idx, ox_bits, oy_bits)
    * 输出表在 EXEC_TABLE_BASE：每 lane 4 uint = (committed_type, t_bits, custom_idx, geom_idx) */
   nir_def *lane = nir_channel(&b, nir_load_local_invocation_id(&b), 0);
   nir_def *in_off = nir_u2u64(&b, nir_imul_imm(&b, lane, 16));
   nir_def *in_base = nir_iadd(&b, nir_imm_int64(&b, EXEC_SBT_BASE), in_off);
   nir_def *in_vec = nir_load_global(&b, 4, 32, in_base);
   nir_def *good_idx = nir_channel(&b, in_vec, 0);
   nir_def *proc_idx = nir_channel(&b, in_vec, 1);
   nir_def *good_ox = nir_channel(&b, in_vec, 2);
   nir_def *good_oy = nir_channel(&b, in_vec, 3);
   nir_def *tlas = nir_imm_int64(&b, EXEC_TLAS_ADDR);

   nir_variable *i_var = nir_local_variable_create(b.impl, glsl_uint_type(), "i");
   nir_store_var(&b, i_var, nir_imm_int(&b, 0), 0x1);
   nir_push_loop(&b);
   {
      nir_def *iv = nir_load_var(&b, i_var);
      nir_push_if(&b, nir_uge_imm(&b, iv, 48));
      nir_jump(&b, nir_jump_break);
      nir_pop_if(&b, NULL);

      nir_def *is_good = nir_ieq(&b, iv, good_idx);
      nir_def *origin = nir_bcsel(
         &b, is_good, nir_vec3(&b, good_ox, good_oy, nir_imm_float(&b, 0.0f)),
         nir_imm_vec3(&b, 10.0f, 10.0f, 0.0f));
      nir_deref_instr *rq_i =
         nir_build_deref_array(&b, nir_build_deref_var(&b, rqs), iv);
      nir_rq_initialize(&b, &rq_i->def, tlas, nir_imm_int(&b, 0),
                        nir_imm_int(&b, 0xff), origin, nir_imm_float(&b, 0.01f),
                        nir_imm_vec3(&b, 0.0f, 0.0f, 1.0f),
                        nir_imm_float(&b, 100.0f));
      nir_store_var(&b, i_var, nir_iadd_imm(&b, iv, 1), 0x1);
   }
   nir_pop_loop(&b, NULL);

   nir_deref_instr *rq_p =
      nir_build_deref_array(&b, nir_build_deref_var(&b, rqs), proc_idx);
   nir_push_loop(&b);
   {
      nir_def *inc = nir_rq_proceed(&b, 1, &rq_p->def);
      nir_push_if(&b, nir_inot(&b, inc));
      nir_jump(&b, nir_jump_break);
      nir_pop_if(&b, NULL);

      nir_def *cand_type = nir_rq_load(
         &b, 1, 32, &rq_p->def, .committed = false,
         .ray_query_value = nir_ray_query_value_intersection_type);
      nir_push_if(&b, nir_ieq_imm(&b, cand_type, 0));
      {
         nir_rq_confirm_intersection(&b, &rq_p->def);
      }
      nir_push_else(&b, NULL);
      {
         nir_rq_generate_intersection(&b, &rq_p->def, nir_imm_float(&b, 4.0f));
      }
      nir_pop_if(&b, NULL);
   }
   nir_pop_loop(&b, NULL);

   nir_def *ctype = nir_rq_load(
      &b, 1, 32, &rq_p->def, .committed = true,
      .ray_query_value = nir_ray_query_value_intersection_type);
   nir_def *ct = nir_rq_load(
      &b, 1, 32, &rq_p->def, .committed = true,
      .ray_query_value = nir_ray_query_value_intersection_t);
   nir_def *zero = nir_imm_int(&b, 0);
   nir_def *ccustom = zero;
   nir_def *cgeom = zero;
   nir_push_if(&b, nir_ine_imm(&b, ctype, 0));
   {
      ccustom = nir_rq_load(
         &b, 1, 32, &rq_p->def, .committed = true,
         .ray_query_value =
            nir_ray_query_value_intersection_instance_custom_index);
      cgeom = nir_rq_load(
         &b, 1, 32, &rq_p->def, .committed = true,
         .ray_query_value = nir_ray_query_value_intersection_geometry_index);
   }
   nir_pop_if(&b, NULL);
   nir_def *out_custom = nir_if_phi(&b, ccustom, zero);
   nir_def *out_geom = nir_if_phi(&b, cgeom, zero);

   /* 仅当未命中时不依赖 phi 里插 load_const：先清常量再建 phi */
   nir_def *out_base = nir_iadd(&b, nir_imm_int64(&b, EXEC_TABLE_BASE), in_off);
   nir_store_global(&b, nir_vec4(&b, ctype, ct, out_custom, out_geom), out_base);

   STEP("rq_array_exec: preprocess_nir on rayQueryEXT[48] shader");
   device->shader_ops->preprocess_nir(device->physical, b.shader, &rs);
   nir_validate_shader(b.shader, "rq_array_exec after preprocess_nir");

   CHECK(b.shader->scratch_size <= 16384u,
         "rq_array_exec: scratch_size %u B > 16384 B", b.shader->scratch_size);

   /* 在主机 NIR 解释器上运行 4 条典型光线 */
   exec_build_scene();
   uint32_t in_buf[4 * 4] = {0};
   uint32_t out_buf[4 * 4] = {0};
   const struct {
      uint32_t good_idx, proc_idx;
      float ox, oy;
      uint32_t want_type;
      float want_t;
      uint32_t want_custom, want_geom;
   } rays[4] = {
      /* 0: 命中实例 13 不透明三角形 (z=3, scale=0.5) */
      {17u, 17u, 0.1f, 0.1f, 1u, 3.0f, 13u, 0u},
      /* 1: 命中实例 10 非不透明三角形 (z=5, geom 1) 并 confirm */
      {41u, 41u, 0.75f, 0.75f, 1u, 5.0f, 10u, 1u},
      /* 2: 命中实例 12 程序化 AABB (y in [2.25,2.75]) 并 generate t=4.0 */
      {5u, 5u, 0.5f, 2.5f, 2u, 4.0f, 12u, 0u},
      /* 3: 动态索引指向未命中的槽 (good=9, proc=23) */
      {9u, 23u, 0.1f, 0.1f, 0u, 100.0f, 0u, 0u},
   };

   for (unsigned r = 0; r < 4; r++) {
      in_buf[r * 4 + 0] = rays[r].good_idx;
      in_buf[r * 4 + 1] = rays[r].proc_idx;
      memcpy(&in_buf[r * 4 + 2], &rays[r].ox, sizeof(float));
      memcpy(&in_buf[r * 4 + 3], &rays[r].oy, sizeof(float));
   }

   struct panvk_nir_exec exec = {
      .shader = b.shader,
      .regions = {
         {EXEC_SCENE_BASE, EXEC_SCENE_SIZE, (uint8_t *)exec_scene_storage,
          "scene"},
         {EXEC_SBT_BASE, sizeof(in_buf), (uint8_t *)in_buf, "in"},
         {EXEC_TABLE_BASE, sizeof(out_buf), (uint8_t *)out_buf, "out"},
      },
      .region_count = 3,
      .num_workgroups = {1, 1, 1},
      .max_steps = 200000,
      .scratch_fill = 0xa5,
   };

   STEP("rq_array_exec: interpreter runs 4 dynamic-indexed rays");
   CHECK(panvk_nir_exec_init(&exec), "rq_array_exec: exec_init failed");
   for (unsigned r = 0; r < 4; r++) {
      const uint32_t wg[3] = {0, 0, 0};
      const uint32_t lid[3] = {r, 0, 0};
      CHECK(panvk_nir_exec_invocation(&exec, wg, lid),
            "rq_array_exec: ray %u failed: %s", r, exec.first_error);

      const uint32_t got_type = out_buf[r * 4 + 0];
      float got_t = 0.0f;
      memcpy(&got_t, &out_buf[r * 4 + 1], sizeof(float));
      const uint32_t got_custom = out_buf[r * 4 + 2];
      const uint32_t got_geom = out_buf[r * 4 + 3];

      CHECK(got_type == rays[r].want_type &&
               fabsf(got_t - rays[r].want_t) < 1e-4f &&
               got_custom == rays[r].want_custom &&
               got_geom == rays[r].want_geom,
            "rq_array_exec ray %u: got (type=%u t=%.3f custom=%u geom=%u), "
            "want (type=%u t=%.3f custom=%u geom=%u)",
            r, got_type, got_t, got_custom, got_geom, rays[r].want_type,
            rays[r].want_t, rays[r].want_custom, rays[r].want_geom);
   }
   CHECK(exec.scratch_oob == 0 && exec.errors == 0,
         "rq_array_exec: scratch_oob=%u errors=%u (%s)", exec.scratch_oob,
         exec.errors, exec.first_error);
   printf("rq_array_exec: scratch=%u B, scratch_high=%u B, oob=%u, errors=%u\n",
          b.shader->scratch_size, exec.scratch_high, exec.scratch_oob,
          exec.errors);
   panvk_nir_exec_finish(&exec);

   STEP("rq_array_exec: compile to v10 binary");
   struct vk_shader_compile_info cinfo = {
      .stage = MESA_SHADER_COMPUTE,
      .nir = b.shader,
      .robustness = &rs,
   };
   struct panvk_shader *shader = NULL;
   VkResult res = panvk_per_arch(compile_shader_variants)(
      &offline->dev, &cinfo, NULL, NULL, NULL, &device->enabled_features, true,
      &device->alloc, &shader);
   CHECK(res == VK_SUCCESS && shader != NULL,
         "rq_array_exec: compile_shader_variants returned %d", res);
   if (res == VK_SUCCESS && shader != NULL) {
      const struct panvk_shader_variant *v = panvk_shader_only_variant(shader);
      CHECK(v->bin_size > 0 && v->info.tls_size <= 16384u,
            "rq_array_exec: bin=%u B, tls=%u B", v->bin_size, v->info.tls_size);
      printf("rq_array_exec: binary %u byte(s), tls %u byte(s)\n", v->bin_size,
             v->info.tls_size);
   }

   ralloc_free(b.shader);
}

/* ===== focused lowering tests: confirm/terminate and hit-object clear ===== */

/* One instance (custom id 20, translated +6 along z) whose BLAS has two
 * non-opaque triangles: child 0 at local z=0 (world t=6, primitive 7) and
 * child 1 at local z=-2 (world t=4, primitive 8), both geometry 5.  The
 * traversal visits child 0 first, so a non-opaque candidate at t=6 is offered
 * before the closer t=4 hit. */
static void
exec_build_two_triangle_scene(void)
{
   memset(exec_scene_storage, 0, sizeof(exec_scene_storage));

   {
      struct pan_accel_struct_header *hdr = exec_scene_at(EXEC_BLAS1_ADDR);
      const uint64_t bvh = EXEC_BLAS1_ADDR + EXEC_BVH_OFFSET;
      const uint32_t children[2] = {
         PAN_BVH_PACK_NODE_ID(128u, pan_bvh_node_triangle),
         PAN_BVH_PACK_NODE_ID(192u, pan_bvh_node_triangle),
      };
      /* Child 0 encloses the far triangle with a loose front face so its
       * slab entry distance (local z=-3) sorts before child 1 (local z=-2),
       * even though its triangle is farther (local z=0): traversal offers
       * t=6 first, then has a closer t=4 hit left if it is not terminated. */
      const vk_aabb boxes[2] = {
         exec_aabb(0.0f, 0.0f, -3.0f, 1.0f, 1.0f, 0.0f),
         exec_aabb(0.0f, 0.0f, -2.0f, 1.0f, 1.0f, -2.0f),
      };
      static const float verts[3][3] = {
         {0.0f, 0.0f, 0.0f},
         {1.0f, 0.0f, 0.0f},
         {0.0f, 1.0f, 0.0f},
      };

      hdr->bvh_offset = EXEC_BVH_OFFSET;
      hdr->geometry_type = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
      exec_init_box(exec_scene_at(bvh), 2, children, boxes);

      for (unsigned g = 0; g < 2; g++) {
         struct pan_bvh_triangle_node *tri =
            exec_scene_at(bvh + PAN_BVH_ID_TO_OFFSET(children[g]));

         memcpy(tri->coords, verts, sizeof(verts));
         for (unsigned v = 0; v < 3; v++)
            tri->coords[v][2] = g == 0 ? 0.0f : -2.0f;
         tri->triangle_id = 7u + g;
         tri->geometry_id_and_flags = 5u; /* non-opaque */
      }
   }

   {
      struct pan_accel_struct_header *hdr = exec_scene_at(EXEC_TLAS_ADDR);
      const uint64_t bvh = EXEC_TLAS_ADDR + EXEC_BVH_OFFSET;
      const uint32_t child =
         PAN_BVH_PACK_NODE_ID(128u, pan_bvh_node_instance);
      const vk_aabb box = exec_aabb(0.0f, 0.0f, 3.0f, 1.0f, 1.0f, 6.0f);

      hdr->bvh_offset = EXEC_BVH_OFFSET;
      hdr->geometry_type = VK_GEOMETRY_TYPE_INSTANCES_KHR;
      exec_init_box(exec_scene_at(bvh), 1, &child, &box);

      struct pan_bvh_instance_node *node =
         exec_scene_at(bvh + PAN_BVH_ID_TO_OFFSET(child));

      memset(node, 0, sizeof(*node));
      node->bvh_ptr =
         PAN_BVH_ADDR_TO_NODE(EXEC_BLAS1_ADDR + EXEC_BVH_OFFSET);
      node->bvh_offset = EXEC_BVH_OFFSET;
      node->custom_instance_and_mask = 20u | (0xffu << 24);
      node->sbt_offset_and_flags = PAN_INSTANCE_NO_FORCE_NOT_OPAQUE;
      node->instance_id = 0u;
      node->otw_matrix.values[0][0] = 1.0f;
      node->otw_matrix.values[1][1] = 1.0f;
      node->otw_matrix.values[2][2] = 1.0f;
      node->otw_matrix.values[2][3] = 6.0f;
      node->wto_matrix.values[0][0] = 1.0f;
      node->wto_matrix.values[1][1] = 1.0f;
      node->wto_matrix.values[2][2] = 1.0f;
      node->wto_matrix.values[2][3] = -6.0f;
   }
}

/* A single (non-array) ray query exercises the unpacked lowering:
 *   - ConfirmIntersection must copy candidate -> closest (type/t/custom/geom/
 *     primitive);
 *   - with TerminateOnFirstHit the confirmation clears incomplete, so a second
 *     Proceed returns false and the loop stops after one hit. */
static void
run_rq_confirm_terminate_exec(void)
{
   struct vk_device *device = &offline->dev.vk;
   struct vk_pipeline_robustness_state rs;

   vk_pipeline_robustness_state_fill(device, &rs, NULL, NULL);
   const struct nir_shader_compiler_options *nir_options =
      device->shader_ops->get_nir_options(device->physical, MESA_SHADER_COMPUTE,
                                          &rs);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, nir_options, "rq_confirm_terminate");
   b.shader->info.workgroup_size[0] = 1;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;
   b.shader->info.ray_queries = 1;

   nir_variable *rq = nir_variable_create(b.shader, nir_var_shader_temp,
                                          glsl_uint64_t_type(), "rayQuery");
   rq->data.ray_query = true;
   nir_deref_instr *rq_d = nir_build_deref_var(&b, rq);

   nir_rq_initialize(&b, &rq_d->def, nir_imm_int64(&b, EXEC_TLAS_ADDR),
                     nir_imm_int(&b, SpvRayFlagsTerminateOnFirstHitKHRMask),
                     nir_imm_int(&b, 0xff),
                     nir_imm_vec3(&b, 0.5f, 0.5f, 0.0f),
                     nir_imm_float(&b, 0.01f),
                     nir_imm_vec3(&b, 0.0f, 0.0f, 1.0f),
                     nir_imm_float(&b, 100.0f));

   nir_variable *hits =
      nir_local_variable_create(b.impl, glsl_uint_type(), "hits");
   nir_store_var(&b, hits, nir_imm_int(&b, 0), 0x1);
   nir_push_loop(&b);
   {
      nir_def *more = nir_rq_proceed(&b, 1, &rq_d->def);
      nir_push_if(&b, nir_inot(&b, more));
      nir_jump(&b, nir_jump_break);
      nir_pop_if(&b, NULL);

      nir_def *count = nir_load_var(&b, hits);
      nir_store_var(&b, hits, nir_iadd_imm(&b, count, 1), 0x1);
      nir_rq_confirm_intersection(&b, &rq_d->def);
   }
   nir_pop_loop(&b, NULL);

   nir_def *c_type = nir_rq_load(
      &b, 1, 32, &rq_d->def, .committed = true,
      .ray_query_value = nir_ray_query_value_intersection_type);
   nir_def *c_t = nir_rq_load(
      &b, 1, 32, &rq_d->def, .committed = true,
      .ray_query_value = nir_ray_query_value_intersection_t);
   nir_def *c_custom = nir_rq_load(
      &b, 1, 32, &rq_d->def, .committed = true,
      .ray_query_value = nir_ray_query_value_intersection_instance_custom_index);
   nir_def *c_geom = nir_rq_load(
      &b, 1, 32, &rq_d->def, .committed = true,
      .ray_query_value = nir_ray_query_value_intersection_geometry_index);
   nir_def *c_prim = nir_rq_load(
      &b, 1, 32, &rq_d->def, .committed = true,
      .ray_query_value = nir_ray_query_value_intersection_primitive_index);
   nir_def *iter = nir_load_var(&b, hits);
   nir_def *zero = nir_imm_int(&b, 0);
   nir_def *out_base = nir_imm_int64(&b, EXEC_TABLE_BASE);

   nir_store_global(&b, nir_vec4(&b, iter, c_type, c_t, c_custom), out_base);
   nir_store_global(&b,
                    nir_vec4(&b, c_geom, c_prim, zero, zero),
                    nir_iadd_imm(&b, out_base, 16));

   STEP("rq_confirm_terminate: preprocess_nir on single ray query shader");
   device->shader_ops->preprocess_nir(device->physical, b.shader, &rs);
   nir_validate_shader(b.shader, "rq_confirm_terminate after preprocess_nir");

   exec_build_two_triangle_scene();
   uint32_t out_buf[8] = {0};
   struct panvk_nir_exec exec = {
      .shader = b.shader,
      .regions = {
         {EXEC_SCENE_BASE, EXEC_SCENE_SIZE, (uint8_t *)exec_scene_storage,
          "scene"},
         {EXEC_TABLE_BASE, sizeof(out_buf), (uint8_t *)out_buf, "out"},
      },
      .region_count = 2,
      .num_workgroups = {1, 1, 1},
      .max_steps = 200000,
      .scratch_fill = 0xa5,
   };

   STEP("rq_confirm_terminate: interpreter runs the single ray query");
   CHECK(panvk_nir_exec_init(&exec),
         "rq_confirm_terminate: exec_init failed");
   const uint32_t wg[3] = {0, 0, 0};
   const uint32_t lid[3] = {0, 0, 0};
   CHECK(panvk_nir_exec_invocation(&exec, wg, lid),
         "rq_confirm_terminate: invocation failed: %s", exec.first_error);

   float got_t = 0.0f;
   memcpy(&got_t, &out_buf[2], sizeof(got_t));
   CHECK(out_buf[0] == 1u,
         "rq_confirm_terminate: loop ran %u time(s), want 1 (TerminateOnFirstHit "
         "must stop after the confirmed hit)", out_buf[0]);
   CHECK(out_buf[1] == 1u,
         "rq_confirm_terminate: committed type is %u, want triangle (1)",
         out_buf[1]);
   CHECK(got_t > 5.5f && got_t < 6.5f,
         "rq_confirm_terminate: committed t is %.3f, want the first candidate "
         "(t=6), not t=4 or the initial tmax 100", got_t);
   CHECK(out_buf[3] == 20u,
         "rq_confirm_terminate: committed custom index is %u, want 20",
         out_buf[3]);
   CHECK(out_buf[4] == 5u,
         "rq_confirm_terminate: committed geometry index is %u, want 5",
         out_buf[4]);
   CHECK(out_buf[5] == 7u,
         "rq_confirm_terminate: committed primitive index is %u, want 7",
         out_buf[5]);
   CHECK(exec.scratch_oob == 0 && exec.errors == 0,
         "rq_confirm_terminate: scratch_oob=%u errors=%u (%s)", exec.scratch_oob,
         exec.errors, exec.first_error);
   printf("rq_confirm_terminate: iterations=%u type=%u t=%.3f custom=%u geom=%u "
          "prim=%u\n",
          out_buf[0], out_buf[1], got_t, out_buf[3], out_buf[4], out_buf[5]);
   panvk_nir_exec_finish(&exec);

   ralloc_free(b.shader);
}

/* 紧排数组路径的 terminate_on_first_hit 与 terminate 语义。这一份着色器只有
 * confirm/generate 一支，lowered NIR 里因此只出现 1 处清 incomplete：w2 的位 8 按
 * ~0x100 清零，由 insert_terminate_on_first_hit_packed 经 prq_clear_incomplete 发出。
 * 函数体被删时这一处消失，计数为 0。单独的 rq_terminate 那条清法在下一个用例里按
 * 语义核对（terminate 之后第二次 proceed 必须报 0），不计入这里的数。 */
static unsigned
count_clear_incomplete(nir_shader *shader)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *alu = nir_instr_as_alu(instr);

            if (alu->op != nir_op_iand)
               continue;

            for (unsigned s = 0; s < 2; s++) {
               if (nir_src_is_const(alu->src[s].src) &&
                   nir_src_as_uint(alu->src[s].src) == 0xfffffeffu) {
                  count++;
                  break;
               }
            }
         }
      }
   }

   return count;
}

static void
run_rq_packed_terminate_clear(void)
{
   struct vk_device *device = &offline->dev.vk;
   struct vk_pipeline_robustness_state rs;

   vk_pipeline_robustness_state_fill(device, &rs, NULL, NULL);
   const struct nir_shader_compiler_options *nir_options =
      device->shader_ops->get_nir_options(device->physical, MESA_SHADER_COMPUTE,
                                          &rs);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, nir_options, "rq_packed_terminate");
   b.shader->info.workgroup_size[0] = 1;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;
   b.shader->info.ray_queries = 1;

   nir_variable *rqs = nir_variable_create(
      b.shader, nir_var_shader_temp,
      glsl_array_type(glsl_uint64_t_type(), 2, 0), "rayQueries");
   rqs->data.ray_query = true;

   nir_deref_instr *rq = nir_build_deref_array(
      &b, nir_build_deref_var(&b, rqs), nir_imm_int(&b, 0));

   nir_rq_initialize(&b, &rq->def, nir_imm_int64(&b, EXEC_TLAS_ADDR),
                     nir_imm_int(&b, SpvRayFlagsTerminateOnFirstHitKHRMask),
                     nir_imm_int(&b, 0xff),
                     nir_imm_vec3(&b, 0.5f, 2.5f, 0.0f),
                     nir_imm_float(&b, 0.01f),
                     nir_imm_vec3(&b, 0.0f, 0.0f, 1.0f),
                     nir_imm_float(&b, 100.0f));

   nir_variable *hits =
      nir_local_variable_create(b.impl, glsl_uint_type(), "hits");
   nir_store_var(&b, hits, nir_imm_int(&b, 0), 0x1);
   nir_push_loop(&b);
   {
      nir_def *more = nir_rq_proceed(&b, 1, &rq->def);
      nir_push_if(&b, nir_inot(&b, more));
      nir_jump(&b, nir_jump_break);
      nir_pop_if(&b, NULL);

      nir_store_var(&b, hits, nir_iadd_imm(&b, nir_load_var(&b, hits), 1), 0x1);

      nir_def *cand_type = nir_rq_load(
         &b, 1, 32, &rq->def, .committed = false,
         .ray_query_value = nir_ray_query_value_intersection_type);
      nir_push_if(&b, nir_ieq_imm(&b, cand_type, 0));
      {
         nir_rq_confirm_intersection(&b, &rq->def);
      }
      nir_push_else(&b, NULL);
      {
         nir_rq_generate_intersection(&b, &rq->def, nir_imm_float(&b, 4.0f));
      }
      nir_pop_if(&b, NULL);
   }
   nir_pop_loop(&b, NULL);

   nir_def *c_type = nir_rq_load(
      &b, 1, 32, &rq->def, .committed = true,
      .ray_query_value = nir_ray_query_value_intersection_type);
   nir_def *c_t = nir_rq_load(
      &b, 1, 32, &rq->def, .committed = true,
      .ray_query_value = nir_ray_query_value_intersection_t);
   nir_store_global(&b,
                    nir_vec4(&b, nir_load_var(&b, hits), c_type, c_t,
                             nir_imm_int(&b, 0)),
                    nir_imm_int64(&b, EXEC_TABLE_BASE));

   STEP("rq_packed_terminate: preprocess_nir on packed rayQueryEXT[2]");
   device->shader_ops->preprocess_nir(device->physical, b.shader, &rs);
   nir_validate_shader(b.shader, "rq_packed_terminate after preprocess_nir");

   const unsigned clears = count_clear_incomplete(b.shader);

   CHECK(clears == 1,
         "rq_packed_terminate: %u incomplete-clearing mask(s), want 1 "
         "(the terminate-on-first-hit clear on the confirm/generate branch; "
         "insert_terminate_on_first_hit_packed must emit it through "
         "prq_clear_incomplete)",
         clears);

   /* 语义核对：AABB 候选先于三角形、终止标志让第二次 proceed 立刻结束 */
   exec_build_scene();
   uint32_t out_buf[16] = {0};
   struct panvk_nir_exec exec = {
      .shader = b.shader,
      .regions = {
         {EXEC_SCENE_BASE, EXEC_SCENE_SIZE, (uint8_t *)exec_scene_storage,
          "scene"},
         {EXEC_TABLE_BASE, sizeof(out_buf), (uint8_t *)out_buf, "out"},
      },
      .region_count = 2,
      .num_workgroups = {1, 1, 1},
      .max_steps = 200000,
      .scratch_fill = 0xa5,
   };

   STEP("rq_packed_terminate: interpreter runs the terminated array query");
   CHECK(panvk_nir_exec_init(&exec), "rq_packed_terminate: exec_init failed");
   const uint32_t wg[3] = {0, 0, 0};
   const uint32_t lid[3] = {0, 0, 0};
   CHECK(panvk_nir_exec_invocation(&exec, wg, lid),
         "rq_packed_terminate: invocation failed: %s", exec.first_error);

   float got_t = 0.0f;
   memcpy(&got_t, &out_buf[2], sizeof(got_t));
   CHECK(out_buf[0] == 1u,
         "rq_packed_terminate: loop ran %u time(s), want 1 (terminate clears "
         "incomplete)", out_buf[0]);
   CHECK(out_buf[1] == 2u,
         "rq_packed_terminate: committed type is %u, want AABB (2)", out_buf[1]);
   CHECK(got_t > 3.5f && got_t < 4.5f,
         "rq_packed_terminate: committed t is %.3f, want the AABB entry "
         "distance 4.0", got_t);
   CHECK(exec.scratch_oob == 0 && exec.errors == 0,
         "rq_packed_terminate: scratch_oob=%u errors=%u (%s)", exec.scratch_oob,
         exec.errors, exec.first_error);
   printf("rq_packed_terminate: clears=%u iterations=%u type=%u t=%.3f\n",
          clears, out_buf[0], out_buf[1], got_t);
   panvk_nir_exec_finish(&exec);

   /* 第三处：单独的 rq_terminate（lower_rq_terminate_packed）。查询先做一次
    * proceed 并把结果写出去（查询因此被算作读过），再 terminate；清 incomplete
    * 一次。函数体被删时这一次清零消失。 */
   {
      nir_builder t = nir_builder_init_simple_shader(
         MESA_SHADER_COMPUTE, nir_options, "rq_terminate_packed");
      t.shader->info.workgroup_size[0] = 1;
      t.shader->info.workgroup_size[1] = 1;
      t.shader->info.workgroup_size[2] = 1;
      t.shader->info.ray_queries = 1;

      nir_variable *trqs = nir_variable_create(
         t.shader, nir_var_shader_temp,
         glsl_array_type(glsl_uint64_t_type(), 2, 0), "rayQueries");
      trqs->data.ray_query = true;

      nir_deref_instr *trq = nir_build_deref_array(
         &t, nir_build_deref_var(&t, trqs), nir_imm_int(&t, 0));

      nir_rq_initialize(&t, &trq->def, nir_imm_int64(&t, EXEC_TLAS_ADDR),
                        nir_imm_int(&t, 0), nir_imm_int(&t, 0xff),
                        nir_imm_vec3(&t, 0.5f, 0.5f, 0.0f),
                        nir_imm_float(&t, 0.01f),
                        nir_imm_vec3(&t, 0.0f, 0.0f, 1.0f),
                        nir_imm_float(&t, 100.0f));

      nir_def *tmore = nir_rq_proceed(&t, 1, &trq->def);
      nir_store_global(&t, nir_vec4(&t, nir_b2iN(&t, tmore, 32),
                                    nir_imm_int(&t, 0), nir_imm_int(&t, 0),
                                    nir_imm_int(&t, 0)),
                       nir_imm_int64(&t, EXEC_TABLE_BASE + 64));
      nir_rq_terminate(&t, &trq->def);

      /* terminate 清掉 incomplete 之后，第二次 proceed 必须报 0：这一次读让清
       * 零的存储活着，也直接核对清理后的状态。 */
      nir_def *tmore2 = nir_rq_proceed(&t, 1, &trq->def);
      nir_store_global(&t, nir_vec4(&t, nir_b2iN(&t, tmore2, 32),
                                    nir_imm_int(&t, 0), nir_imm_int(&t, 0),
                                    nir_imm_int(&t, 0)),
                       nir_imm_int64(&t, EXEC_TABLE_BASE + 80));

      device->shader_ops->preprocess_nir(device->physical, t.shader, &rs);
      nir_validate_shader(t.shader, "rq_terminate_packed after preprocess_nir");

      /* 语义：两条候选的三角形场景里，terminate 之后第二次 proceed 必须报 0；
       * 没有清 incomplete 时第二次 proceed 会跑掉更近的那一条并报 1。
       * lower_rq_terminate_packed 被删时第二个值变成 1。 */
      exec_build_two_triangle_scene();
      uint32_t tb[24] = {0};
      struct panvk_nir_exec texec = {
         .shader = t.shader,
         .regions = {
            {EXEC_SCENE_BASE, EXEC_SCENE_SIZE, (uint8_t *)exec_scene_storage,
             "scene"},
            {EXEC_TABLE_BASE, sizeof(tb), (uint8_t *)tb, "out"},
         },
         .region_count = 2,
         .num_workgroups = {1, 1, 1},
         .max_steps = 200000,
         .scratch_fill = 0xa5,
      };

      STEP("rq_terminate_packed: interpreter runs proceed / terminate / proceed");
      CHECK(panvk_nir_exec_init(&texec),
            "rq_terminate_packed: exec_init failed");
      CHECK(panvk_nir_exec_invocation(&texec, wg, lid),
            "rq_terminate_packed: invocation failed: %s", texec.first_error);

      CHECK(tb[16] == 1u,
            "rq_terminate_packed: the first proceed reported %u, want 1 "
            "(a candidate is offered)", tb[16]);
      CHECK(tb[20] == 0u,
            "rq_terminate_packed: the second proceed after terminate reported "
            "%u, want 0 (rq_terminate must clear incomplete through "
            "prq_clear_incomplete; without it the traversal offers the closer "
            "candidate and reports 1)",
            tb[20]);
      CHECK(texec.scratch_oob == 0 && texec.errors == 0,
            "rq_terminate_packed: scratch_oob=%u errors=%u (%s)",
            texec.scratch_oob, texec.errors, texec.first_error);
      printf("rq_terminate_packed: proceed=%u after-terminate=%u\n", tb[16],
             tb[20]);
      panvk_nir_exec_finish(&texec);

      ralloc_free(t.shader);
   }

   ralloc_free(b.shader);
}

/* 单个（非数组）光线查询的 AABB 候选：handle_candidate_aabb 把候选交回并立即
 * 暂停遍历，确认之后提交的 type 是 AABB。提交后读出的 t 只打印、不断言：AABB 候选
 * 的 t 没有规范意义（生产路径本就不存它，这里读出 0），判据是循环次数、提交类型与
 * 实例自定义号。函数体被删时遍历找不到候选，循环 0 次、提交类型 0。 */
static void
run_rq_unpacked_aabb_exec(void)
{
   struct vk_device *device = &offline->dev.vk;
   struct vk_pipeline_robustness_state rs;

   vk_pipeline_robustness_state_fill(device, &rs, NULL, NULL);
   const struct nir_shader_compiler_options *nir_options =
      device->shader_ops->get_nir_options(device->physical, MESA_SHADER_COMPUTE,
                                          &rs);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, nir_options, "rq_unpacked_aabb");
   b.shader->info.workgroup_size[0] = 1;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;
   b.shader->info.ray_queries = 1;

   nir_variable *rq = nir_variable_create(b.shader, nir_var_shader_temp,
                                          glsl_uint64_t_type(), "rayQuery");
   rq->data.ray_query = true;
   nir_deref_instr *rq_d = nir_build_deref_var(&b, rq);

   nir_rq_initialize(&b, &rq_d->def, nir_imm_int64(&b, EXEC_TLAS_ADDR),
                     nir_imm_int(&b, 0), nir_imm_int(&b, 0xff),
                     nir_imm_vec3(&b, 0.5f, 2.5f, 0.0f),
                     nir_imm_float(&b, 0.01f),
                     nir_imm_vec3(&b, 0.0f, 0.0f, 1.0f),
                     nir_imm_float(&b, 100.0f));

   nir_variable *hits =
      nir_local_variable_create(b.impl, glsl_uint_type(), "hits");
   nir_variable *cand_type_var =
      nir_local_variable_create(b.impl, glsl_uint_type(), "cand_type");
   nir_store_var(&b, hits, nir_imm_int(&b, 0), 0x1);
   nir_store_var(&b, cand_type_var, nir_imm_int(&b, 0xff), 0x1);
   nir_push_loop(&b);
   {
      nir_def *more = nir_rq_proceed(&b, 1, &rq_d->def);
      nir_push_if(&b, nir_inot(&b, more));
      nir_jump(&b, nir_jump_break);
      nir_pop_if(&b, NULL);

      nir_store_var(&b, hits, nir_iadd_imm(&b, nir_load_var(&b, hits), 1), 0x1);
      nir_def *cand_type = nir_rq_load(
         &b, 1, 32, &rq_d->def, .committed = false,
         .ray_query_value = nir_ray_query_value_intersection_type);
      nir_store_var(&b, cand_type_var, cand_type, 0x1);
      nir_rq_confirm_intersection(&b, &rq_d->def);
   }
   nir_pop_loop(&b, NULL);

   nir_def *c_type = nir_rq_load(
      &b, 1, 32, &rq_d->def, .committed = true,
      .ray_query_value = nir_ray_query_value_intersection_type);
   nir_def *c_t = nir_rq_load(
      &b, 1, 32, &rq_d->def, .committed = true,
      .ray_query_value = nir_ray_query_value_intersection_t);
   nir_def *c_custom = nir_rq_load(
      &b, 1, 32, &rq_d->def, .committed = true,
      .ray_query_value = nir_ray_query_value_intersection_instance_custom_index);
   nir_store_global(&b,
                    nir_vec4(&b, nir_load_var(&b, hits),
                             nir_load_var(&b, cand_type_var), c_type, c_t),
                    nir_imm_int64(&b, EXEC_TABLE_BASE));
   nir_store_global(&b, nir_vec4(&b, c_custom, nir_imm_int(&b, 0),
                                 nir_imm_int(&b, 0), nir_imm_int(&b, 0)),
                    nir_imm_int64(&b, EXEC_TABLE_BASE + 16));

   STEP("rq_unpacked_aabb: preprocess_nir on a single ray query");
   device->shader_ops->preprocess_nir(device->physical, b.shader, &rs);
   nir_validate_shader(b.shader, "rq_unpacked_aabb after preprocess_nir");

   exec_build_scene();
   uint32_t out_buf[8] = {0};
   struct panvk_nir_exec exec = {
      .shader = b.shader,
      .regions = {
         {EXEC_SCENE_BASE, EXEC_SCENE_SIZE, (uint8_t *)exec_scene_storage,
          "scene"},
         {EXEC_TABLE_BASE, sizeof(out_buf), (uint8_t *)out_buf, "out"},
      },
      .region_count = 2,
      .num_workgroups = {1, 1, 1},
      .max_steps = 200000,
      .scratch_fill = 0xa5,
   };

   STEP("rq_unpacked_aabb: interpreter runs the AABB candidate");
   CHECK(panvk_nir_exec_init(&exec), "rq_unpacked_aabb: exec_init failed");
   const uint32_t wg[3] = {0, 0, 0};
   const uint32_t lid[3] = {0, 0, 0};
   CHECK(panvk_nir_exec_invocation(&exec, wg, lid),
         "rq_unpacked_aabb: invocation failed: %s", exec.first_error);

   float got_t = 0.0f;
   memcpy(&got_t, &out_buf[3], sizeof(got_t));
   CHECK(out_buf[0] == 1u,
         "rq_unpacked_aabb: loop ran %u time(s), want 1", out_buf[0]);
   CHECK(out_buf[2] == 2u,
         "rq_unpacked_aabb: committed type is %u, want AABB (2) "
         "(handle_candidate_aabb must offer the AABB candidate and pause the "
         "traversal)",
         out_buf[2]);
   CHECK(out_buf[4] == 12u,
         "rq_unpacked_aabb: instance custom index is %u, want 12", out_buf[4]);
   CHECK(exec.scratch_oob == 0 && exec.errors == 0,
         "rq_unpacked_aabb: scratch_oob=%u errors=%u (%s)", exec.scratch_oob,
         exec.errors, exec.first_error);
   printf("rq_unpacked_aabb: iterations=%u cand=%u type=%u t=%.3f custom=%u\n",
          out_buf[0], out_buf[1], out_buf[2], got_t, out_buf[4]);
   panvk_nir_exec_finish(&exec);

   ralloc_free(b.shader);
}

static nir_intrinsic_instr *
test_hit_object_instr_create(nir_shader *shader, nir_intrinsic_op op)
{
   const nir_intrinsic_info *info = &nir_intrinsic_infos[op];
   nir_intrinsic_instr *intr = nir_intrinsic_instr_create(shader, op);

   if (info->dest_components != 0)
      nir_def_init(&intr->instr, &intr->def, info->dest_components, 32);
   return intr;
}

static void
emit_store_hit_attr_words(nir_builder *b, nir_variable *attr, uint64_t addr)
{
   nir_deref_instr *var = nir_build_deref_var(b, attr);

   for (unsigned chunk = 0; chunk < 2; chunk++) {
      nir_def *w[4];

      for (unsigned k = 0; k < 4; k++) {
         nir_deref_instr *elem = nir_build_deref_array_imm(
            b, var, chunk * 4u + k);
         w[k] = nir_load_deref(b, elem);
      }
      nir_store_global(b, nir_vec4(b, w[0], w[1], w[2], w[3]),
                       nir_imm_int64(b, addr + chunk * 16u));
   }
}

static void
emit_record_from_query(nir_builder *b, nir_deref_instr *ho,
                       nir_deref_instr *rq)
{
   nir_intrinsic_instr *intr = test_hit_object_instr_create(
      b->shader, nir_intrinsic_hit_object_record_from_query);

   intr->src[0] = nir_src_for_ssa(&ho->def);
   intr->src[1] = nir_src_for_ssa(&rq->def);
   intr->src[2] = nir_src_for_ssa(nir_imm_int(b, 3));
   intr->src[3] = nir_src_for_ssa(nir_imm_int(b, 0));
   intr->src[4] = nir_src_for_ssa(nir_undef(b, 1, 32));
   nir_builder_instr_insert(b, &intr->instr);
}

static void
emit_record_miss(nir_builder *b, nir_deref_instr *ho)
{
   nir_intrinsic_instr *intr = test_hit_object_instr_create(
      b->shader, nir_intrinsic_hit_object_record_miss);

   intr->src[0] = nir_src_for_ssa(&ho->def);
   intr->src[1] = nir_src_for_ssa(nir_imm_int(b, 0));
   intr->src[2] = nir_src_for_ssa(nir_imm_int(b, 1));
   intr->src[3] = nir_src_for_ssa(nir_imm_vec3(b, 0.0f, 0.0f, 0.0f));
   intr->src[4] = nir_src_for_ssa(nir_imm_float(b, 0.0f));
   intr->src[5] = nir_src_for_ssa(nir_imm_vec3(b, 0.0f, 0.0f, 1.0f));
   intr->src[6] = nir_src_for_ssa(nir_imm_float(b, 1.0f));
   nir_builder_instr_insert(b, &intr->instr);
}

static void
emit_record_empty(nir_builder *b, nir_deref_instr *ho)
{
   nir_intrinsic_instr *intr = test_hit_object_instr_create(
      b->shader, nir_intrinsic_hit_object_record_empty);

   intr->src[0] = nir_src_for_ssa(&ho->def);
   nir_builder_instr_insert(b, &intr->instr);
}

static void
emit_get_attributes(nir_builder *b, nir_deref_instr *ho,
                    nir_variable *attr)
{
   nir_intrinsic_instr *intr = test_hit_object_instr_create(
      b->shader, nir_intrinsic_hit_object_get_attributes);
   nir_deref_instr *attr_d = nir_build_deref_var(b, attr);

   intr->src[0] = nir_src_for_ssa(&ho->def);
   intr->src[1] = nir_src_for_ssa(&attr_d->def);
   nir_builder_instr_insert(b, &intr->instr);
}

/* Record a real triangle hit into the hit object, then MakeMiss / MakeEmpty
 * and verify the hit attributes are cleared to zero by
 * panvk_hit_object_attributes_clear. */
static void
run_hit_object_clear_exec(void)
{
   struct vk_device *device = &offline->dev.vk;
   struct vk_pipeline_robustness_state rs;

   vk_pipeline_robustness_state_fill(device, &rs, NULL, NULL);
   const struct nir_shader_compiler_options *nir_options =
      device->shader_ops->get_nir_options(device->physical, MESA_SHADER_COMPUTE,
                                          &rs);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, nir_options, "hit_object_clear");
   b.shader->info.workgroup_size[0] = 1;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;
   b.shader->info.ray_queries = 1;

   nir_variable *rq = nir_variable_create(b.shader, nir_var_shader_temp,
                                          glsl_uint64_t_type(), "rayQuery");
   rq->data.ray_query = true;
   nir_deref_instr *rq_d = nir_build_deref_var(&b, rq);

   nir_rq_initialize(&b, &rq_d->def, nir_imm_int64(&b, EXEC_TLAS_ADDR),
                     nir_imm_int(&b, 0), nir_imm_int(&b, 0xff),
                     nir_imm_vec3(&b, 0.75f, 0.75f, 0.0f),
                     nir_imm_float(&b, 0.01f),
                     nir_imm_vec3(&b, 0.0f, 0.0f, 1.0f),
                     nir_imm_float(&b, 100.0f));
   /* One Proceed reaches the non-opaque triangle of instance 10; confirm it
    * so the query carries a committed triangle intersection with non-zero
    * barycentric attributes. */
   (void)nir_rq_proceed(&b, 1, &rq_d->def);
   nir_rq_confirm_intersection(&b, &rq_d->def);

   nir_variable *ho = nir_variable_create(b.shader, nir_var_shader_temp,
                                          glsl_uint64_t_type(), "ho");
   nir_deref_instr *ho_d = nir_build_deref_var(&b, ho);
   nir_variable *ho_attr = nir_variable_create(
      b.shader, nir_var_shader_temp,
      glsl_array_type(glsl_uint_type(), 8, 0), "ho_attr");

   /* Populate attributes from the triangle hit. */
   emit_record_from_query(&b, ho_d, rq_d);
   emit_get_attributes(&b, ho_d, ho_attr);
   emit_store_hit_attr_words(&b, ho_attr, EXEC_TABLE_BASE + 0u);

   /* MakeMiss must clear every attribute word. */
   emit_record_miss(&b, ho_d);
   emit_get_attributes(&b, ho_d, ho_attr);
   emit_store_hit_attr_words(&b, ho_attr, EXEC_TABLE_BASE + 32u);

   /* Populate again, then MakeEmpty must clear every attribute word. */
   emit_record_from_query(&b, ho_d, rq_d);
   emit_record_empty(&b, ho_d);
   emit_get_attributes(&b, ho_d, ho_attr);
   emit_store_hit_attr_words(&b, ho_attr, EXEC_TABLE_BASE + 64u);

   const struct panvk_rt_compile_options opts = {
      .sysval_base = SYSVALS_PUSH_CONST_BASE,
      .table_addr_offset =
         (uint32_t)offsetof(struct panvk_compute_sysvals, rt_table_addr),
   };

   STEP("hit_object_clear: lower hit object intrinsics");
   CHECK(panvk_nir_lower_hit_objects(b.shader, &opts),
         "hit_object_clear: hit object lowering made no progress");
   nir_validate_shader(b.shader, "hit_object_clear after lower_hit_objects");

   STEP("hit_object_clear: preprocess_nir on the lowered shader");
   device->shader_ops->preprocess_nir(device->physical, b.shader, &rs);
   nir_validate_shader(b.shader, "hit_object_clear after preprocess_nir");

   exec_build_scene();
   uint32_t out_buf[24] = {0};
   struct panvk_nir_exec exec = {
      .shader = b.shader,
      .regions = {
         {EXEC_SCENE_BASE, EXEC_SCENE_SIZE, (uint8_t *)exec_scene_storage,
          "scene"},
         {EXEC_TABLE_BASE, sizeof(out_buf), (uint8_t *)out_buf, "out"},
      },
      .region_count = 2,
      .num_workgroups = {1, 1, 1},
      .max_steps = 200000,
      .scratch_fill = 0xa5,
   };

   STEP("hit_object_clear: interpreter runs record/clear/get_attributes");
   CHECK(panvk_nir_exec_init(&exec),
         "hit_object_clear: exec_init failed");
   const uint32_t wg[3] = {0, 0, 0};
   const uint32_t lid[3] = {0, 0, 0};
   CHECK(panvk_nir_exec_invocation(&exec, wg, lid),
         "hit_object_clear: invocation failed: %s", exec.first_error);

   uint32_t hit_nonzero = 0, miss_nonzero = 0, empty_nonzero = 0;
   for (unsigned i = 0; i < 8; i++) {
      hit_nonzero |= out_buf[i];
      miss_nonzero |= out_buf[8 + i];
      empty_nonzero |= out_buf[16 + i];
   }
   CHECK(hit_nonzero != 0,
         "hit_object_clear: record_from_query left all attributes zero");
   CHECK(miss_nonzero == 0,
         "hit_object_clear: MakeMiss left non-zero attributes (0x%x)",
         miss_nonzero);
   CHECK(empty_nonzero == 0,
         "hit_object_clear: MakeEmpty left non-zero attributes (0x%x)",
         empty_nonzero);
   CHECK(exec.scratch_oob == 0 && exec.errors == 0,
         "hit_object_clear: scratch_oob=%u errors=%u (%s)", exec.scratch_oob,
         exec.errors, exec.first_error);
   printf("hit_object_clear: hit=0x%x miss=0x%x empty=0x%x\n", hit_nonzero,
          miss_nonzero, empty_nonzero);
   panvk_nir_exec_finish(&exec);

   ralloc_free(b.shader);
}

int
main(int argc, char **argv)
{
   const char *only = argc > 1 ? argv[1] : NULL;

   glsl_type_singleton_init_or_ref();

   offline = calloc(1, sizeof(*offline));
   assert(offline != NULL);

   char err[256];
   if (!panvk_per_arch(offline_init)(offline, PANVK_OFFLINE_BOARD_GPU_ID,
                                     PANVK_OFFLINE_BOARD_GPU_VARIANT,
                                     PANVK_OFFLINE_BOARD_SHADER_PRESENT, err,
                                     sizeof(err))) {
      printf("panvk_rt_spv_test: offline device: %s\n", err);
      return 1;
   }

   /* vkray 打开的三项光追特性 */
   offline->dev.vk.enabled_features.accelerationStructure = true;
   offline->dev.vk.enabled_features.rayQuery = true;
   offline->dev.vk.enabled_features.rayTracingPipeline = true;
   offline->dev.vk.enabled_features.rayTracingInvocationReorder = true;

   /* 编号函数逐例核对（微贴图的编号与场景无关，先跑） */
   STEP("omm micro index: the reference numbering against the expected table");
   check_omm_micro_index();

   struct vk_descriptor_set_layout *set_layout = create_vkray_set_layout(false);
   struct vk_descriptor_set_layout *unnamed_layout =
      create_vkray_set_layout(true);
   bool matched = only == NULL;

   for (uint32_t i = 0; i < ARRAY_SIZE(pipelines); i++) {
      /* ser_chit 一例拿完整管线 A 遍的记录当参照：只跑这一例时先把完整管线跑一遍 */
      const bool ser_chit_needs_full =
         only != NULL && strcmp(only, "ser_chit") == 0 && i == 0;

      if (only != NULL && strcmp(only, pipelines[i].name) != 0 &&
          !ser_chit_needs_full)
         continue;

      matched = true;
      run_pipeline(&pipelines[i],
                   (pipelines[i].exec_vkray || pipelines[i].exec_large_array ||
                    pipelines[i].exec_ser || pipelines[i].exec_ser_chit ||
                    pipelines[i].exec_omm)
                      ? set_layout
                      : unnamed_layout);
   }

   /* swizzle=1、5x4x1 的非 4 倍数宽高深递归续跑覆盖与逐比特等价（含分配条数断言）。 */
   if (only == NULL || strcmp(only, "swizzle_cont15") == 0) {
      matched = true;
      run_swizzle_continuation_5x4();
   }

   if (only == NULL || strcmp(only, "bin_tree_cont8") == 0) {
      matched = true;
      run_bin_tree_continuation();
   }

   /* closedFan2.1024 形态：同一份任意命中 SPIR-V 传入 1024 次、1024 个命中组。
    * 核对驱动建库时对相同阶段去重（stages[2].nir == stages[1025].nir），去重后再
    * 走完整的循环调度编译与 v10 二进制生成，确保编译体积小且不超时。 */
   if (only == NULL || strcmp(only, "closedfan_dup") == 0) {
      matched = true;
      const uint32_t dup_hits = 1024u;
      const uint32_t nstages = 2u + dup_hits;
      const uint32_t ngroups = 2u + dup_hits;
      const struct test_spv **dup_stages = calloc(nstages, sizeof(*dup_stages));
      struct test_group *dup_groups = calloc(ngroups, sizeof(*dup_groups));
      assert(dup_stages != NULL && dup_groups != NULL);

      dup_stages[0] = &spv_rgen;
      dup_stages[1] = &spv_miss0;
      dup_groups[0] = (struct test_group)GENERAL(0);
      dup_groups[1] = (struct test_group)GENERAL(1);
      for (uint32_t i = 0; i < dup_hits; i++) {
         dup_stages[2 + i] = &spv_hg1_ahit;
         dup_groups[2 + i] =
            (struct test_group)TRIANGLES(UNUSED_SHADER, 2 + i);
      }

      const struct test_library dup_lib = {
         "closedfan_dup", nstages, dup_stages, ngroups, dup_groups,
      };
      STEP("closedfan_dup: driver creates 1026-stage library (1024 identical "
           "ahit stages)");
      struct panvk_rt_pipeline *lib = create_library(&dup_lib, 1, false);
      if (lib != NULL) {
         const bool deduped = lib->stages[2].nir != NULL &&
                              lib->stages[2].nir == lib->stages[nstages - 1].nir;
         CHECK(deduped,
               "closedfan_dup: identical ahit stages were not deduplicated "
               "(stages[2].nir=%p != stages[%u].nir=%p)",
               (void *)lib->stages[2].nir, nstages - 1,
               (void *)lib->stages[nstages - 1].nir);

         /* 未去重时跳过全量编译，避免主机单测本身耗时数分钟 */
         if (deduped) {
            const struct test_pipeline dup_desc = {
               .name = "closedfan_dup",
               .library_count = 1,
               .libraries = &dup_lib,
               .depth = 1,
               .expected_reason = PANVK_RT_LOOP_PATH_STAGE_COUNT,
            };
            struct panvk_rt_pipeline pipeline = {
               .max_ray_recursion_depth = 1,
               .stage_count = lib->stage_count,
               .stages = lib->stages,
               .group_count = lib->group_count,
               .groups = lib->groups,
               .segment_ctx = ralloc_context(NULL),
            };
            build_and_compile(&dup_desc, &pipeline, set_layout);
            ralloc_free(pipeline.segment_ctx);
         }

         vk_common_DestroyPipeline(panvk_device_to_handle(&offline->dev),
                                   panvk_rt_pipeline_to_handle(lib), NULL);
      }

      free(dup_stages);
      free(dup_groups);
   }

   if (only == NULL || strcmp(only, "library_sizes") == 0) {
      matched = true;
      run_library_sizes_and_interface();
   }

   if (only == NULL || strcmp(only, "pipeline_create") == 0) {
      matched = true;
      run_pipeline_create_semantics(set_layout);
   }

   if (only == NULL || strcmp(only, "rq_array_exec") == 0) {
      matched = true;
      run_rq_array_exec();
   }

   if (only == NULL || strcmp(only, "rq_confirm_terminate") == 0) {
      matched = true;
      run_rq_confirm_terminate_exec();
   }

   if (only == NULL || strcmp(only, "rq_packed_terminate") == 0) {
      matched = true;
      run_rq_packed_terminate_clear();
   }

   if (only == NULL || strcmp(only, "rq_unpacked_aabb") == 0) {
      matched = true;
      run_rq_unpacked_aabb_exec();
   }

   if (only == NULL || strcmp(only, "hit_object_clear") == 0) {
      matched = true;
      run_hit_object_clear_exec();
   }

   CHECK(matched,
         "unknown pipeline name '%s' (full, flat, library, unnamed, "
         "large_array, rqt_call, ser, ser_chit, omm, swizzle_cont15, "
         "bin_tree_cont8, closedfan_dup, rq_array_exec, rq_confirm_terminate "
         "or hit_object_clear)",
         only);

   if (unnamed_layout != NULL)
      vk_descriptor_set_layout_unref(&offline->dev.vk, unnamed_layout);
   if (set_layout != NULL)
      vk_descriptor_set_layout_unref(&offline->dev.vk, set_layout);

   free(offline);
   glsl_type_singleton_decref();

   if (failures != 0) {
      printf("panvk_rt_spv_test: %d checks failed\n", failures);
      return 1;
   }

   printf("panvk_rt_spv_test: PASS (0 checks failed)\n");
   return 0;
}
