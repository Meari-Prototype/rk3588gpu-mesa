/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * ComputeState.h -- 计算着色器交给 pipe 的状态（纯逻辑）。
 *
 * panfrost 把 cso->static_shared_mem 当 req_local_mem（panfrost/pan_shader.c
 * 的 panfrost_create_compute_state 与 panfrost_shader_compile），NIR 侧的组内
 * 共享字节数在 nir->info.shared_size，两者必须相同。tgsi_to_nir 只知道程序用
 * 了共享内存，不知道长度，按 D3D 的每组上限 32768 字节写 shared_size；前端
 * 知道 g# 声明的总长（翻译元数据 Shader_tgsi_info.tgsm_bytes），这里把两处都
 * 设为声明的总长，按声明申请工作组本地存储。g# 访问的地址在翻译时已夹在
 * 总长之内（ShaderTGSI_uav.c 的 mem_dword_address），申请变小不会越界写到
 * 相邻线程组。抽成纯函数给单测核对这条接线：翻译链的 harness 直调
 * pan_shader_compile，测不到 CreateComputeShader 填进 pipe_compute_state 的字段。
 * 文档：D11-SM5-CS
 */

#ifndef COMPUTE_STATE_H
#define COMPUTE_STATE_H

#include "compiler/nir/nir.h"
#include "pipe/p_state.h"

static inline void
ComputeNirState(struct nir_shader *nir, unsigned tgsm_bytes,
                struct pipe_compute_state *state)
{
   nir->info.shared_size = tgsm_bytes;
   state->ir_type = PIPE_SHADER_IR_NIR;
   state->prog = nir;
   state->static_shared_mem = nir->info.shared_size;
}

#endif
