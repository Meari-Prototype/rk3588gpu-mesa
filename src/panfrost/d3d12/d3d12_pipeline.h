/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 管线状态（模块文档 rk3588gpu-win/docs/d3d12/shaders/compute-pso/ 与
 * rk3588gpu-win/docs/d3d12/gfx-pipelines/graphics-pso/）。
 *
 * 三个设备核心表项：pfnCalcPrivatePipelineStateSize、pfnCreatePipelineState 与
 * pfnDestroyPipelineState，参数结构是 0099 版。三个入口由计算与图形两条路径共用，
 * 按参数结构里的着色器句柄分路：有计算着色器走本头描述的计算路径；有顶点或网格
 * 着色器走图形管线状态（d3d12_pipeline_gfx.h）；计算与顶点都有时写原因回
 * E_INVALIDARG；只有放大着色器而没有网格着色器时返回 E_INVALIDARG；什么都没有时
 * 返回 E_INVALIDARG。计算路径的行为与只有计算管线时相同。
 *
 * 计算路径的一个管线状态的创建按次序做五件事：校验参数结构、从着色器对象取代码
 * 副本、译成 SPIR-V（d3d12_shader_dxil.c；资源的根参数覆盖在翻译时由回调核对，
 * 按类别的个数随结果交回）、在内部逻辑设备上编成 Mali 二进制（设备后端表的
 * shader_compile）、判定编译结果的工作组与共享内存上限。建成之后对象里只有编译
 * 结果与一份摘要：PanVK 着色器对象的不透明指针、工作组三维、二进制与共享内存的
 * 字节数、推常量双字数、程序版本与运行时给的哈希。对象不引用着色器对象的内存，
 * 也不保存运行时的代码指针：着色器对象此后可以立即销毁（开发板实测运行时在管线
 * 状态之后立即销毁它）。
 *
 * PanVK 的着色器对象持有内部逻辑设备上的 GPU 内存，因此销毁次序固定：先建管线
 * 状态、后拆着色器对象；拆管线状态时把 PanVK 着色器对象交回后端表的
 * shader_destroy，再减设备的存活管线状态数。任一步失败按相反次序收尾：编译失败
 * 先放掉 SPIR-V，再返回错误码，设备上不留半个对象。
 *
 * 返回码：翻译失败、着色器与根签名不匹配、超出上限返回 E_INVALIDARG；内存不足回
 * E_OUTOFMEMORY；其余返回 E_FAIL。计算路径上出现图形、网格或放大的着色器句柄时
 * 返回 E_NOTIMPL；译出的 SPIR-V 声明了内部设备不报告的能力时编译入口返回 E_NOTIMPL，
 * 原样交回。
 *
 * 私有的内存：pfnCalcPrivatePipelineStateSize 在计算路径上回 sizeof(struct
 * d3d12_pipeline)，在图形路径上回 d3d12_pipeline_gfx_private_size()。两条路径的
 * 翻译与编译结果都在堆上（PanVK 一侧分配），对象里只放指针与定长摘要，因此私有
 * 内存的大小与参数无关。
 *
 * 建成的行（DXBC 的着色器另写 bytecode=DXBC，SM 版本取版本令牌）：
 * pfnCreatePipelineState: pipeline state <地址> created: CS sm 6.0, hash <32 位
 * 十六进制>, workgroup <x>x<y>x<z>, shared <n> bytes, binary <n> bytes,
 * push <n> dwords, resources srv=<n> uav=<n> cbv=<n> sampler=<n>,
 * translate <n> us, compile <n> us
 * pfnCreatePipelineState: pipeline state <地址> created: CS sm 5.0,
 * bytecode=DXBC, hash <32 位十六进制>, ...
 *
 * resources 四项是翻译时经根签名映射的资源个数，按类别、按（类别，资源序号）
 * 去重：每一项都在翻译的映射回调里经根签名核对覆盖，采样器由表内采样器或静态
 * 采样器覆盖时计入 sampler。图形路径的建成行见
 * d3d12_pipeline_gfx.h。
 *
 * 文档：D12-DXIL-CPSO
 */

#ifndef D3D12_PIPELINE_H
#define D3D12_PIPELINE_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 管线状态对象。不透明：前端只持有指针，字段经下面的查询函数取用。 */
struct d3d12_pipeline;
struct d3d12_root_signature;
struct d3d12_shader_info;
/* 缓存键与键的入参（d3d12_cache_rules.h）：本头只用它们的指针，不把那个头带进
 * 不含 dxil-spirv 包含路径的库。调用方（管线、管线库）自己包含
 * d3d12_cache_rules.h。 */
struct d3d12_cache_key;
struct d3d12_cache_key_input;

/* 根签名布局的摘要：建成行与查询函数给出，不复制每个根参数的布局。 */
struct d3d12_pipeline_root_signature {
   UINT version;
   UINT num_parameters;
   UINT num_static_samplers;
   UINT push_constant_dwords;
};

/* 管线状态里的内容。建成行里的取值与查询函数给出的相同。 */
struct d3d12_pipeline_info {
   unsigned program_version;       /* 程序头第 1 个双字：(类型 << 16) | 模型 */
   D3D12DDI_SHADERCACHE_HASH hash; /* 运行时给的哈希原样记下，不从代码计算 */
   unsigned workgroup[3];          /* 编译结果里的工作组三维 */
   unsigned shared_size;           /* 编译结果里的共享内存字节数 */
   unsigned binary_size;           /* 编译结果里的二进制字节数，空程序为 0 */
   unsigned push_constant_dwords;  /* 交给编译的推常量双字数 */
   struct d3d12_pipeline_root_signature root_signature;
};

/* 私有内存的字节数：sizeof(struct d3d12_pipeline)，计算路径的对象。对象里只有
 * 指针与定长摘要，翻译与编译的结果在堆上，因此参数不影响大小。图形路径的对象
 * 大小由 d3d12_pipeline_gfx_private_size() 回答。 */
SIZE_T
d3d12_pipeline_private_size(void);

/* pfnCalcPrivatePipelineStateSize 的实现。先按着色器句柄分路，再校验参数结构：
 * 计算路径接受时返回 d3d12_pipeline_private_size()，图形路径返回
 * d3d12_pipeline_gfx_private_size()；拒绝时返回 0 并写一行原因，随后的
 * pfnCreatePipelineState 用同一份判断拒绝并回同一个错误码。 */
SIZE_T APIENTRY
d3d12_pipeline_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *pArgs);

/* pfnCreatePipelineState 的实现。先按着色器句柄分路：只有计算着色器走下面的计算
 * 路径（接受时翻译、编译、就地构造对象、写建成行，并把设备的存活管线状态数加
 * 一）；有顶点或网格着色器走 d3d12_pipeline_gfx_create（图形管线状态，网格管线
 * 在那里按网格段处理）；计算与顶点都有时写一行原因并返回 E_INVALIDARG；只有放大
 * 段而没有网格段时返回 E_INVALIDARG；什么着色器都没有时返回 E_INVALIDARG。
 *
 * 计算路径拒绝的条件与码：
 * - 设备为空、对象句柄为空：E_FAIL 或 E_INVALIDARG，只写日志；
 * - LibraryReference.hLibrary 非空：按库条目（D12-CACH-PLIB）取该阶段着色器；条目
 *   不存在、阶段不符或键不同时写一行原因并仍然编译（不再拒绝）；
 * - 任一图形、网格、放大着色器句柄非空：E_NOTIMPL；
 * - NodeMask 不是 0 或 1：E_INVALIDARG；
 * - Flags 有已知位（0x4、0x8）之外的位：E_INVALIDARG；
 * - 根签名句柄为空，或计算着色器句柄不是建成的着色器对象：E_INVALIDARG；
 * - 工作组任一维或三个维度的乘积超过上限（X、Y 各 1024、Z 64、每组 1024）：
 *   E_INVALIDARG，不调编译；
 * - 翻译失败（程序头不对、推常量超出 64 双字，或某一项资源没有根参数覆盖、
 *   越过范围、类别与根参数种类不符）：E_INVALIDARG；
 * - 编译失败：内存不足返回 E_OUTOFMEMORY；内部设备缺这段着色器要的能力时回
 *   E_NOTIMPL；其余返回 E_FAIL；
 * - 编译结果的工作组或共享内存（32768 字节）超过上限：E_INVALIDARG，编译结果
 *   先交回后端销毁。
 * Flags 的两位图形专用位（动态深度偏移、动态索引缓冲裁剪值）在计算管线上第一次
 * 写一行、忽略；着色器对象的 Flags 两位（着色器跟踪、关优化）同样写一行、忽略。 */
HRESULT APIENTRY
d3d12_pipeline_create(D3D12DDI_HDEVICE hDevice,
                      const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *pArgs,
                      D3D12DDI_HPIPELINESTATE hPipelineState,
                      D3D12DDI_HRTPIPELINESTATE hRTPipelineState);

/* pfnDestroyPipelineState 的实现。对象头里的标记是建成时的取值时按标记选路径：
 * 计算对象把 PanVK 的着色器对象交回后端表的 shader_destroy，图形对象把两段成对
 * 交回后端表的 gfx_shader_destroy；随后把存活管线状态数减一。标记不是建成时的
 * 取值（运行时在失败的创建路径上调了销毁，或句柄不对）时只写一行原因，不改
 * 计数。 */
VOID APIENTRY
d3d12_pipeline_destroy(D3D12DDI_HDEVICE hDevice,
                       D3D12DDI_HPIPELINESTATE hPipelineState);

/* 取对象里的内容（计算路径的对象）；pipeline 为空或不是建成的计算对象时返回假，
 * out 不动。图形对象的摘要由 d3d12_pipeline_gfx_get_info 交出。 */
bool
d3d12_pipeline_get_info(const struct d3d12_pipeline *pipeline,
                        struct d3d12_pipeline_info *out);

/* 取编译结果（PanVK 着色器对象的不透明指针）：派发（D12-CMD-DISP）经后端表的
 * cmd_bind_compute_shader 绑定时用。pipeline 为空或不是建成的对象时返回空。 */
void *
d3d12_pipeline_get_shader(const struct d3d12_pipeline *pipeline);

/* ---- 计算与图形两条路径共用的检查与辅助函数 ---------------------------------
 *
 * 两条路径的建立入口都用下面几个函数，各自只写自己特有的检查。 */

/* 两条路径共同的两项检查：NodeMask 不是 0 或 1、Flags 有已知位（0x4 动态深度偏移、
 * 0x8 动态索引缓冲裁剪值）之外的位返回 E_INVALIDARG。库引用（LibraryReference）不
 * 在这里拒绝，由各路径按库条目取着色器，取不到时写原因并仍然编译。接受时返回
 * S_OK、key 置空；拒绝时把原因（字段与原值）写进 reason，key 置为这一类拒绝的
 * 原因键（字符串常量）。args 不得为空。 */
HRESULT
d3d12_pipeline_check_common(const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                            char *reason, size_t reason_size, const char **key);

/* 参数结构里非空的着色器句柄写进 out（名字与取值，以空格分隔），返回非空的个数；
 * 一个都没有时 out 写 "(none)"。with_vertex_pixel 为真时列顶点、像素、域、外壳、
 * 几何、网格与放大七个（计算路径用：这些都不该有），为假时只列后五个（图形路径
 * 用：本驱动只做顶点与像素两段）。计算着色器句柄不列。 */
unsigned
d3d12_pipeline_shader_handles(const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                              bool with_vertex_pixel, char *out,
                              size_t out_size);

/* 16 字节哈希的 32 位十六进制文本，out 至少 33 字节。 */
void
d3d12_pipeline_hash_text(const D3D12DDI_SHADERCACHE_HASH *hash, char *out,
                         size_t out_size);

/* 性能计数器的当前值，与两个计数值之间的微秒数：频率由系统给出，除不尽时按整除
 * 与余数分开换算，32 位与 64 位都不会溢出。计数器或频率取不到、或 end 不大于
 * start 时返回 0。只进日志。 */
uint64_t
d3d12_pipeline_now(void);

uint64_t
d3d12_pipeline_us(uint64_t start, uint64_t end);

/* 后端编译失败时交给运行时的返回码与它的名字（日志用）：E_OUTOFMEMORY 与
 * E_NOTIMPL（码流声明了内部设备不报告的 SPIR-V 能力）原样交回，其余一律
 * E_FAIL。hr 是后端表 shader_compile 或 gfx_shader_compile 的非 S_OK 返回值。 */
HRESULT
d3d12_pipeline_compile_hr(HRESULT hr);

const char *
d3d12_pipeline_compile_hr_name(HRESULT hr);

/* 取根签名摘要（四项）：派发核对列表当前的根签名与管线状态的根签名是不是同一
 * 布局用。核对摘要而不是根签名对象的指针：同一序列化内容可以建出两个根签名
 * 对象。pipeline 为空、不是建成的对象或 out 为空时返回假，out 不动。 */
bool
d3d12_pipeline_get_root_signature(const struct d3d12_pipeline *pipeline,
                                  struct d3d12_pipeline_root_signature *out);

/* ---- 着色器缓存的接入 --------------------------------------
 *
 * 建管线状态时按 d3d12_cache_rules.h 的键先查运行时的缓存：命中时用反序列化
 * 交回的着色器、跳过翻译与编译（缓存模块见 d3d12_shader_cache.h）；未命中仍然
 * 编译，全部校验通过之后经存值回调存入。命中与未命中各写一行
 * "shader cache hit|miss: stage <阶段> key <键的前 8 字节>"。缓存的任何失败都按
 * 未命中处理，不影响建成；可用条目不含应用信息时（例如缓存未启用）只多一次
 * 查表，编译路径与接入之前逐条相同。
 *
 * 键的每阶段副本在创建时存进管线状态对象（堆上，销毁时释放），供管线库
 * 按下标取用；计算对象一份，图形对象两段各一份。 */

/* 把着色器对象摘要里的 ShaderCodeHash 与字节码长度填进键的入参（实现见
 * d3d12_shader.c）：键的这两项只取自着色器对象里的副本。其余四项（根签名布局
 * 的哈希、图形阶段的变体键与编译器标识）由调用方填。shader 或 in 为空时什么
 * 也不做。 */
void
d3d12_shader_cache_key_input(const struct d3d12_shader_info *shader,
                             struct d3d12_cache_key_input *in);

/* 键的前 8 字节写成 16 位十六进制（命中与未命中行用），out 至少
 * D3D12_PIPELINE_CACHE_KEY_TEXT_MAX 字节。key 为空或 out 为空时写空串。 */
#define D3D12_PIPELINE_CACHE_KEY_TEXT_MAX 17u

void
d3d12_pipeline_cache_key_text(const struct d3d12_cache_key *key, char *out,
                              size_t out_size);

/* 根签名布局的哈希：按 d3d12_cache_rules.h 的三组纯数据（参数、描述符范围与
 * 静态采样器）压缩成 d3d12_cache_rsig_hash 的结果。三张表按布局的个数从进程堆上
 * 取，用完释放。root_signature 为空、某张表的分配失败或个数超出纯数据头的上限
 * 时返回假且不写 out_hash：调用方按"这一份布局算不出键"处理，跳过缓存、仍然
 * 编译（键仍按哈希 0 拼出并存进对象，只供同一进程内的比对）。 */
bool
d3d12_pipeline_cache_root_signature_hash(
   const struct d3d12_root_signature *root_signature, uint64_t *out_hash);

/* 取创建时存下的缓存键（管线库存条与按库建管线用）。pipeline 为空、不是建成的
 * 计算对象或 out 为空时返回假，out 不动。 */
bool
d3d12_pipeline_get_cache_key(const struct d3d12_pipeline *pipeline,
                             struct d3d12_cache_key *out);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_PIPELINE_H */
