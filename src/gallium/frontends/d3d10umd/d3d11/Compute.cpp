/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * Compute.cpp --
 *    计算着色器对象的建与删（小模块 D11-CS-BIND 的一部分）。
 *    计算着色器的绑定 CsSetShader；SRV / 常量缓冲 / 采样器
 *    三个绑定入口在 Shader.cpp（CS 段，与 VS / PS 的同名入口一起）。
 *
 *    建法：DDI 的 CreateComputeShader 收 cs_5_0 字节码 → Shader_tgsi_translate
 *    翻成 TGSI → 交给 pipe->create_compute_state。交哪种 IR 由屏决定：
 *      - panfrost（device->screen_cookie 非空，State.h 的说明）：只收 NIR
 *        （panfrost_create_compute_state 断言 ir_type == PIPE_SHADER_IR_NIR），
 *        所以先用 tgsi_to_nir 转 NIR 再交；
 *      - 软件屏（screen_cookie 为空 = softpipe / llvmpipe）：收 TGSI 自己转，
 *        与图形阶段同一条约定（前端交 TGSI，驱动转）。
 *    软件屏为什么不走 NIR：softpipe 的 create_compute_state 调 nir_to_tgsi 把
 *    NIR 转返回 TGSI，而 nir_to_tgsi 的 ntt_setup_uniforms 对
 *    "有纹理变量、没有采样器变量" 的 NIR 断言（glsl_sampler_type_is_shadow
 *    只收 sampler 类型）。本项目 tgsi_to_nir 的 D3D 式取数给纹理建的是
 *    nir_var_uniform 纹理变量（D3D 的纹理与采样器分开，见
 *    rk3588gpu-win/docs/d3d11/sm5/t2n/），正好落进那条断言。那是 mesa 上游
 *    src/gallium/auxiliary/nir/nir_to_tgsi.c 的假设，不在本文件范围内；
 *    开发板的 panfrost 直接收 NIR，走不到它。NIR 这条路在 PC 上由
 *    d3d10umd_shader_sm5 单测覆盖（同一份 TGSI → tgsi_to_nir → panfrost v10
 *    编译），整链自测走 TGSI 一侧。
 *
 *    私有区：DDI 没有单独的计算着色器私有区入口，运行时对 cs_5_0 也调
 *    pfnCalcPrivateShaderSize [SDK: um/d3d10umddi.h]，那份实现回
 *    sizeof(Shader)（Shader.cpp 的 CalcPrivateShaderSize / 11.1 版），足够。
 *    销毁走 pfnDestroyShader，DestroyShader 按 type 删 compute 状态。
 *
 *    初始化、建后收尾与失败出口与图形阶段共用 Shader.cpp 的三个函数
 *    （ShaderObjectInit、ShaderStoreTranslationInfo、ShaderCreateFailed）。
 *    翻译、转 NIR、建 pipe 状态任一步失败都经 pfnSetErrorCb 返回 E_OUTOFMEMORY
 *    （运行时只把 E_OUTOFMEMORY 与 D3DDDIERR_DEVICEREMOVED 当可恢复错误），
 *    日志一行写对象句柄、阶段、字节码哈希与原因。对象留空：handle 与 tokens
 *    都是 NULL，CsSetShader / Dispatch / DestroyShader 对它都是空操作。
 *    建成的对象保留 TGSI 到 DestroyShader：带类接口的绑定按令牌求类实例数。
 *
 *    派发（Dispatch / DispatchIndirect）与管线统计的 CS 调用数。
 *    派发接 pipe->launch_grid；线程组大小在建着色器时从 TGSI 属性取，存进
 *    Shader::cs_block（Dispatch 填 pipe_grid_info.block）。间接派发把参数缓冲与
 *    偏移交给驱动（pipe_grid_info.indirect / indirect_offset），三组数由驱动从
 *    缓冲读；panfrost v10 的 CSF 直接读，软件屏在 launch_grid 里映射读。
 * 文档：D11-SM5-CS
 */

#include "Shader.h"
#include "ShaderParse.h"
#include "ShaderDump.h"
#include "ShaderTGSI.h"
#include "ComputeState.h"
#include "Query.h"
#include "State.h"

#include "Debug.h"

#include "nir/tgsi_to_nir.h"

#include "tgsi/tgsi_ureg.h"
#include "tgsi/tgsi_parse.h"
#include "util/ralloc.h"


/* 从翻译后的 TGSI 取 dcl_thread_group 的三个维度。
 * ShaderTGSI_cs.c 把它写成 TGSI_PROPERTY_CS_FIXED_BLOCK_WIDTH / HEIGHT /
 * DEPTH 三条属性；tgsi_to_nir 与 softpipe 也从这三条取，前端存一份给
 * Dispatch 填 pipe_grid_info.block。缺属性时留 0，Dispatch 按 1 处理
 * （翻译阶段先读 dcl_thread_group 才算得出 thread id，正常到不了这里）。 */
static void
ComputeScanBlock(const struct tgsi_token *tokens, unsigned block[3])
{
   struct tgsi_parse_context parse;

   block[0] = block[1] = block[2] = 0;
   if (!tokens || tgsi_parse_init(&parse, tokens) != TGSI_PARSE_OK)
      return;

   while (!tgsi_parse_end_of_tokens(&parse)) {
      tgsi_parse_token(&parse);
      if (parse.FullToken.Token.Type != TGSI_TOKEN_TYPE_PROPERTY)
         continue;
      unsigned value = parse.FullToken.FullProperty.u[0].Data;
      switch (parse.FullToken.FullProperty.Property.PropertyName) {
      case TGSI_PROPERTY_CS_FIXED_BLOCK_WIDTH:
         block[0] = value;
         break;
      case TGSI_PROPERTY_CS_FIXED_BLOCK_HEIGHT:
         block[1] = value;
         break;
      case TGSI_PROPERTY_CS_FIXED_BLOCK_DEPTH:
         block[2] = value;
         break;
      default:
         break;
      }
   }

   tgsi_parse_free(&parse);
}


void APIENTRY
CreateComputeShader(D3D10DDI_HDEVICE hDevice,                          // IN
                    __in_ecount(pShaderCode[1]) const UINT *pShaderCode, // IN
                    D3D10DDI_HSHADER hShader,                          // IN
                    D3D10DDI_HRTSHADER hRTShader)                      // IN
{
   LOG_ENTRYPOINT();
   Dx10ShaderDumpScope dump_scope(pShaderCode, "compute");

   struct pipe_context *pipe = CastPipeContext(hDevice);
   Device *pDevice = CastDevice(hDevice);
   Shader *pShader = CastShader(hShader);

   /* 公共初始化（Shader.cpp 的 ShaderObjectInit）：运行时给的私有内存不清零，
    * DestroyShader 会读 so_only / so_vs_handle，留着旧值是隐患。 */
   ShaderObjectInit(pShader, MESA_SHADER_COMPUTE);

   struct Shader_tgsi_info info;
   pShader->state.tokens = Shader_tgsi_translate_info(pShaderCode,
                                                      pShader->output_mapping,
                                                      &info);
   if (!pShader->state.tokens) {
      ShaderCreateFailed(hDevice, pShader, "compute", pShaderCode, NULL);
      return;
   }

   /* 建后收尾与图形阶段同一处：计数器映射表等元数据取自这次翻译。 */
   ShaderStoreTranslationInfo(pShader, &info);

   /* 线程组大小取自 TGSI 属性，Dispatch 要用。 */
   ComputeScanBlock(pShader->state.tokens, pShader->cs_block);

   struct pipe_compute_state state;
   memset(&state, 0, sizeof state);
   struct nir_shader *nir = NULL;

   if (pDevice->screen_cookie) {
      /* panfrost：只收 NIR。tgsi_to_nir 用屏幕查它认得的纹理 / 采样器能力；
       * allow_disk_cache 关掉，与 panfrost 图形路径给它的取值相同（前端不参与
       * 磁盘缓存）。 */
      nir = tgsi_to_nir(pShader->state.tokens, pDevice->screen, false);
      if (!nir) {
         ShaderCreateFailed(hDevice, pShader, "compute", pShaderCode,
                            tgsi_to_nir_last_error());
         return;
      }
      /* 组内共享内存按 g# 声明的总长申请：nir->info.shared_size 与
       * static_shared_mem 都取翻译元数据的 tgsm_bytes（原因见
       * ComputeState.h）。 */
      ComputeNirState(nir, info.tgsm_bytes, &state);
   } else {
      /* 软件屏：交 TGSI，由驱动自己转（原因见文件头）。TGSI 的共享内存声明
       * 不带长度，softpipe 按 static_shared_mem 分配，取 g# 声明的总长
       *（与 panfrost 一侧同一个值）。 */
      state.ir_type = PIPE_SHADER_IR_TGSI;
      state.prog = pShader->state.tokens;
      state.static_shared_mem = info.tgsm_bytes;
   }

   pShader->handle = pipe->create_compute_state(pipe, &state);
   if (!pShader->handle) {
      /* 失败时 pipe 驱动没有收下 NIR，由这里释放。 */
      if (nir)
         ralloc_free(nir);
      ShaderCreateFailed(hDevice, pShader, "compute", pShaderCode,
                         "create_compute_state failed");
      return;
   }

   /* 成功时 NIR 归 pipe 驱动（panfrost 在 create_compute_state 里自己
    * ralloc_free）。TGSI 留在对象上到 DestroyShader：带类接口的绑定
    *（Shader.cpp 的 IfaceCbBind）在 CsSetShaderWithIfaces 时从令牌求类实例
    * 个数，与图形阶段同一做法；释放掉就求出 0，槽 14 不写。 */
}


/* 绑计算着色器（pfnCsSetShader，11.0 新增段的槽
 * [SDK: um/d3d10umddi.h]）。SRV / 常量缓冲 / 采样器三个入口在 Shader.cpp
 *（与 VS / PS 的同名入口放在一起，共用那边的整段重绑）。
 *
 * 与 VsSetShader 的差别：VS / PS 有 empty_vs / empty_fs 作为最后的处理，计算没有"空计算
 * 着色器"——D3D11 的 CSSetShader(NULL, NULL, 0) 就是解绑，绑 NULL 即解绑。
 * 三条 pipe 路径都认 NULL：panfrost 清 ctx->uncompiled[MESA_SHADER_COMPUTE]
 * （panfrost/pan_shader.c）、softpipe（softpipe/sp_state_shader.c）、
 * llvmpipe（llvmpipe/lp_state_cs.c）。
 * 建失败的计算着色器 handle 为空，CastPipeShader 返回 NULL，走同一条路。
 *
 * 立即绑给 pipe，不记"待绑"状态：panfrost 在 launch_grid 时才按绑着的状态编译，
 * 与 VsSetShader / PsSetShader 的做法相同。状态刷新回调的结论见 Shader.cpp 的
 * CS 绑定段（计算 5 项回调本驱动不调，与 VS / PS / GS 一致）。 */
void APIENTRY
CsSetShader(D3D10DDI_HDEVICE hDevice,   // IN
            D3D10DDI_HSHADER hShader)   // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;

   /* 记下绑着的计算着色器，Dispatch 从它取 handle 与
    * cs_block。hShader 为空（解绑）时 CastShader 返回 NULL，同 pipe 的 NULL。 */
   pDevice->bound_cs = CastShader(hShader);

   pipe->bind_compute_state(pipe, CastPipeShader(hShader));
   /* 换着色器时按新表的槽号重绑计算阶段的计数缓冲 */
   UavBindCounterSlots(pDevice, MESA_SHADER_COMPUTE, pDevice->bound_cs);
}


/* 派发（pfnDispatch，11.0 新增段的槽
 * [SDK: um/d3d10umddi.h]）。
 *
 * D3D11 的规则：任一维线程组数为 0 时不派发（也不产生调用数）。三个值都是
 * UINT，最大值由运行时按每维 65535 校验，前端不再钳。
 *
 * 没有绑计算着色器（或着色器没建成）时不调 launch_grid：panfrost 与软件屏
 * 都会去读绑着的计算状态，空绑定下是无效作业。void 入口回不了错，记一行
 * 日志（带网格与原因，限频）。
 *
 * 管线统计的 CS 调用数在这里累计：panfrost 的
 * PIPE_QUERY_PIPELINE_STATISTICS 不填 cs_invocations，只能由前端按派发参数
 * 计。单位是线程调用数 = 线程组数 × 每组线程数，与 llvmpipe 的口径相同
 * （llvmpipe/lp_state_cs.c 的 cs_invocations 累加）。
 *
 * 连续派发之间的可见性。D3D11 要求前一次派发对可读写资源
 * 的写、以及追加 / 消耗计数器，对后一次派发可见。前端不插屏障：panfrost 的
 * launch_grid 在每次派发前后各 flush 一次全部批（panfrost/pan_cmdstream.c），
 * 每批提交都挂在 VM 时间线的新点上，
 * GPU 等前一个点才开跑（panfrost/pan_csf.c 的 csf_submit_batch）；
 * 因此前一次的写在后者开始前已落地。软件屏按程序顺序执行。判据与证据见
 * rk3588gpu-win/docs/d3d11/uav/binding/README.md 的"连续派发之间的可见性"。 */
void APIENTRY
Dispatch(D3D10DDI_HDEVICE hDevice,   // IN
         UINT ThreadGroupCountX,     // IN
         UINT ThreadGroupCountY,     // IN
         UINT ThreadGroupCountZ)     // IN
{
   LOG_ENTRYPOINT();

   static unsigned no_shader_cnt = 0;

   Device *pDevice = CastDevice(hDevice);
   Shader *cs = pDevice ? pDevice->bound_cs : NULL;
   const unsigned block[3] = {
      cs && cs->cs_block[0] ? cs->cs_block[0] : 1u,
      cs && cs->cs_block[1] ? cs->cs_block[1] : 1u,
      cs && cs->cs_block[2] ? cs->cs_block[2] : 1u,
   };

   /* 任一维为 0：不派发（D3D11 规则），也不计调用数。 */
   if (!ThreadGroupCountX || !ThreadGroupCountY || !ThreadGroupCountZ)
      return;

   if (!cs || !cs->handle) {
      if (d3d10umd_log_slot(&no_shader_cnt)) {
         DebugPrintf("Dispatch #%u: no compute shader bound - grid=%ux%ux%u "
                     "skipped\n", no_shader_cnt, ThreadGroupCountX,
                     ThreadGroupCountY, ThreadGroupCountZ);
      }
      return;
   }

   /* 谓词为假时不派发，CS 调用数也不累计（功能规范 20.2 节把 Dispatch* 列在
    * 遵守谓词的操作里，管线统计一节写明此时 CSInvocations 不增加）。
    * panfrost 的 launch_grid 不查渲染条件，在前端判。 */
   if (!CheckPredicate(pDevice))
      return;

   struct pipe_grid_info info;
   memset(&info, 0, sizeof info);
   info.work_dim = 3;
   info.grid[0] = ThreadGroupCountX;
   info.grid[1] = ThreadGroupCountY;
   info.grid[2] = ThreadGroupCountZ;
   info.block[0] = block[0];
   info.block[1] = block[1];
   info.block[2] = block[2];

   pDevice->pipe->launch_grid(pDevice->pipe, &info);

   pDevice->cs_invocations += (UINT64)ThreadGroupCountX * ThreadGroupCountY *
                              ThreadGroupCountZ * block[0] * block[1] * block[2];
}


/* 间接派发（pfnDispatchIndirect
 * [SDK: um/d3d10umddi.h]）。
 *
 * 参数缓冲由  在 CreateResource11 收下（DRAWINDIRECT_ARGS，0x10），运行时不
 * 替驱动读。这里把缓冲与偏移原样交给驱动（pipe_grid_info.indirect /
 * indirect_offset），三组线程组数（x, y, z）由驱动从缓冲取：
 *   - panfrost v10 的 CSF 在 GPU 上读（pan_csf.c 的 csf_launch_grid 按
 *     info->indirect 发 load），不要求前端映射；
 *   - 软件屏（softpipe / llvmpipe）在 launch_grid 里 pipe_buffer_map_range 读。
 * 任一维为 0 时两边都不产生工作组（D3D11 规则）。
 *
 * 偏移按 DDI 要求 4 字节对齐、并留得下 12 字节，否则记原因后不派发。
 * void 入口回不了错。
 *
 * 管线统计的 CS 调用数不计间接派发：三组数由驱动读，前端拿不到（见
 * State.h 的 Device::cs_invocations 与模块文档的"管线统计"一节）。 */
void APIENTRY
DispatchIndirect(D3D10DDI_HDEVICE hDevice,          // IN
                 D3D10DDI_HRESOURCE hResource,      // IN
                 UINT AlignedByteOffsetForArgs)     // IN
{
   LOG_ENTRYPOINT();

   static unsigned bad_args_cnt = 0;
   static unsigned no_shader_cnt = 0;

   Device *pDevice = CastDevice(hDevice);
   Shader *cs = pDevice ? pDevice->bound_cs : NULL;
   Resource *args = CastResource(hResource);

   if (!cs || !cs->handle) {
      if (d3d10umd_log_slot(&no_shader_cnt)) {
         DebugPrintf("DispatchIndirect #%u: no compute shader bound - "
                     "hArgs=%p offset=%u skipped\n", no_shader_cnt,
                     hResource.pDrvPrivate, AlignedByteOffsetForArgs);
      }
      return;
   }

   if (!args || !args->resource || args->resource->target != PIPE_BUFFER) {
      if (d3d10umd_log_slot(&bad_args_cnt)) {
         DebugPrintf("DispatchIndirect #%u: hArgs=%p is not a buffer resource "
                     "- offset=%u skipped\n", bad_args_cnt,
                     hResource.pDrvPrivate, AlignedByteOffsetForArgs);
      }
      return;
   }

   /* 参数缓冲对 D3D 可见的字节数（顶点缓冲的零尾巴不算，见 State.h 的
    * ResourceD3dBytes）：按 width0 判会让 12 B 的校验窗口宽松一整个尾巴。 */
   const unsigned width = ResourceD3dBytes(args);
   if ((AlignedByteOffsetForArgs & 3u) ||
       AlignedByteOffsetForArgs > width ||
       width - AlignedByteOffsetForArgs < 3u * sizeof(UINT)) {
      if (d3d10umd_log_slot(&bad_args_cnt)) {
         DebugPrintf("DispatchIndirect #%u: args offset=%u out of range - "
                     "buffer=%u B, need 12 B aligned 4, hArgs=%p skipped\n",
                     bad_args_cnt, AlignedByteOffsetForArgs, width,
                     hResource.pDrvPrivate);
      }
      return;
   }

   /* 谓词为假时不派发（同 Dispatch）。 */
   if (!CheckPredicate(pDevice))
      return;

   struct pipe_grid_info info;
   memset(&info, 0, sizeof info);
   info.work_dim = 3;
   info.block[0] = cs->cs_block[0] ? cs->cs_block[0] : 1u;
   info.block[1] = cs->cs_block[1] ? cs->cs_block[1] : 1u;
   info.block[2] = cs->cs_block[2] ? cs->cs_block[2] : 1u;
   info.indirect = args->resource;
   info.indirect_offset = AlignedByteOffsetForArgs;

   pDevice->pipe->launch_grid(pDevice->pipe, &info);
}

