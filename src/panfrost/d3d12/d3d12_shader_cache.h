/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 着色器缓存的查与存（模块文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/）。
 *
 * 运行时的缓存接口在设备对象的末尾：shader_cache_enabled 与
 * shader_cache_callbacks（d3d12_device.h，由扩展特性表的 pfnEnableExtendedFeature
 * 与 pfnSetExtendedFeatureCallbacks 写）。本模块只读这两项、hRTDevice、
 * logical_device 与 backend 五个字段：未启用或没交来取值回调时不调回调、按未命中
 * 处理。
 *
 * 缓存值 = 条目头 + PanVK 着色器的序列化字节。条目头由 d3d12_cache_rules.h 写与
 * 校验（魔数 D2K1、格式版本、键长、键的完整副本与配对记录，1904 字节）；序列化字节
 * 经后端表的 shader_serialize 写出（PanVK 一侧的 panvk_d3d12_shader_serialize，与
 * 应用的 vkGetShaderBinaryDataEXT 同一路径），读回时经 shader_deserialize 建出
 * 着色器对象（d3d12_device.h）。
 *
 * 启用 0118 版（扩展特性 4 的版本 3）时一个键存两份值：目标代码就是序列化字节
 * （不带条目头），编译器元数据是条目头加编译器版本 8 字节（d3d12_cache_rules.h
 * 的 d3d12_cache_metadata_write 与 d3d12_cache_metadata_check）。键仍由本模块拼，
 * 与 0021 版相同。取值回调一次问两个长度、再一次取两份值，未用回调在值取回却
 * 没用上时调用。0021 版（版本 1）的单个值路径与接入 0118 之前逐字节相同。
 *
 * 0118 版的运行时对象句柄（hRTObject）：建管线状态的入口拿到运行时句柄
 * （pfnCreatePipelineState 的第 4 个参数），随查缓存与存缓存的调用交给本模块。
 * 本模块按 DDI 的形状交 {Handle = 该句柄, Type = D3D12DDI_HT_PIPELINE_STATE}，
 * 排队到后台的存入项带着它。0021 版的回调也收一个管线状态句柄，本模块按空值交，
 * 与接入 0118 之前相同。
 *
 * 取值的两步照 D3D11 前端（src/gallium/frontends/d3d10umd/d3d11/ShaderCache.cpp）与 DDI
 * 的 SAL 标注：第一次传空指针只问长度（*pValueLen 是出参），第二次传缓冲（*pValueLen
 * 入参是容量、出参是实际长度）。运行时返回 DXGI_ERROR_NOT_FOUND（没有这个键）是普通
 * 的未命中：计进 misses，不写原因行；其余失败码、两次之间长度变了、头校验不过、
 * 多余长度越界、反序列化失败，都按未命中处理，不向应用报错；每种原因写一行（对
 * 象、字段与取值），此后只计数（d3d12_log_once）。
 *
 * 存入分两段：在建管线的调用线程上完成序列化、写入条目头与计算哈希，生成自包含
 * 的存入项后经 d3d12_bgp_submit 交由运行时后台工作线程调用存值回调。当开关
 * RK_D3D12_BGP=0、后台排队回调为空、当前模式禁用后台工作、内存不足、排队返回
 * 失败或在排队调用内被运行时同步取消时，d3d12_bgp_submit 返回 D3D12_BGP_RUN_INLINE，
 * 存值回调退回当前调用线程立即执行，行为。回调返回
 * DXGI_ERROR_ALREADY_EXISTS 表示同键条目已在缓存中，不视为失败：计入存入次数，
 * 不写原因行。
 *
 * 代价：
 *   1. 同一进程在已排队存入尚未执行完成时再次创建同一管线，查询会未命中并重新
 *      编译（功能结果正确，与普通缓存未命中相同）。
 *   2. 设备在已排队存入执行前销毁时，运行时可能取消该工作项而不执行，导致下次
 *      运行未命中。设置环境变量 RK_D3D12_BGP=0 可退回调用线程同步存入。
 *
 * 计数（命中、未命中、存入、延迟存入、查失败、存失败、未启用跳过与配对不符）
 * 按设备记在模块内由 SRWLOCK 保护的计数表中，各计数字段使用原子原语读写
 * （绝不在持锁期间调用运行时回调或 d3d12_bgp_submit）；设备销毁路径先调用 d3d12_bgp_finish，
 * 随后调用 d3d12_shader_cache_finish 写一行汇总，此后该设备的计数清零。没有
 * 任何缓存活动的设备不写汇总行，因此不污染现有用例的日志。
 *
 * 线程：查缓存由管线创建线程执行；存缓存的序列化保留在调用线程，仅存值回调与
 * 相应计数可由运行时的后台工作线程并发执行。前端不包含 Vulkan 头：着色器对象
 * 按 void * 传递，与 d3d12_pipeline.c 的 pso->panvk_shader 写法相同。
 *
 * 文档：D12-CACH-SHC
 */

#ifndef D3D12_SHADER_CACHE_H
#define D3D12_SHADER_CACHE_H

/* 两个入口的入参有 DDI 的 D3D12DDI_HRTPIPELINESTATE，包含次序与其它 DDI 头相同
 * （d3d12_adapter.h 的 windows.h 与 d3d12umddi.h）。 */
#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stdint.h>

#include "d3d12_cache_rules.h"

struct d3d12_device;

/* 一台设备的缓存计数。查失败与存失败各记一类；未启用缓存时的查询另记一项
 * （这类查询不调用回调，也不计入命中与未命中）。所有字段均按 64 位原子原语维护。 */
struct d3d12_shader_cache_counts {
   uint64_t lookups;         /* 咨询过运行时的查询次数（含命中、未命中与查失败） */
   uint64_t hits;            /* 命中并读出着色器对象的次数 */
   uint64_t misses;          /* 没有读出对象的次数：普通未命中，含运行时返回
                              * DXGI_ERROR_NOT_FOUND 的键；另含图形两段都命中
                              * 却没有换用（配对不符或没能判定）而移来的段 */
   uint64_t stores;          /* 存入成功：回调成功，或返回
                              * DXGI_ERROR_ALREADY_EXISTS（同键条目已存在） */
   uint64_t lookup_failures; /* 取值、校验或反序列化失败的次数（不含
                              * DXGI_ERROR_NOT_FOUND） */
   uint64_t store_failures;  /* 序列化或存值回调失败的次数 */
   uint64_t disabled;        /* 未启用缓存或没有交来回调、按未命中跳过的次数 */
   uint64_t deferred_stores; /* 通过后台工作项成功排队提交给运行时的存入次数 */
   uint64_t pair_mismatches; /* 图形两段都命中、配对判定不相容而重编的管线状态
                              * 个数（这些段的命中已移到 misses）；取不到接口
                              * 或记录损坏等没能判定的不计 */
};

/* 查缓存：启用缓存时先询问长度再取值，校验条目头与键，再把后面的序列化字节
 * 反序列化成着色器对象。
 *
 * 返回：读出着色器对象时返回 true 并经 out_shader 交出（对象归调用方，用着色器
 * 模块的 panvk_d3d12_internal_shader_destroy 销毁）；未启用、没有该键或任一
 * 失败均返回 false 并把 out_shader 置空，调用方正常编译。运行时返回
 * DXGI_ERROR_NOT_FOUND（没有该键）视为普通未命中：计入 misses，不写原因行。
 * 参数：dev、key 与 out_shader 任一为空时写一行原因（对象、字段）并返回 false，
 * 不调用回调。hRTPipelineState 是建管线状态的入口交下来的运行时管线状态句柄：
 * 0118 版按 {Handle = hRTPipelineState.handle, Type =
 * D3D12DDI_HT_PIPELINE_STATE} 交给取值与未用回调；0021 版的回调按空值收。
 * 计数：查失败（DXGI_ERROR_NOT_FOUND 除外）计入 lookup_failures 并写一行原因；
 * 普通未命中计入 misses。 */
bool
d3d12_shader_cache_lookup(struct d3d12_device *dev,
                          D3D12DDI_HRTPIPELINESTATE hRTPipelineState,
                          const struct d3d12_cache_key *key, void **out_shader);

/* 同 d3d12_shader_cache_lookup，另交出条目头里的配对记录（d3d12_cache_rules.h 的
 * struct d3d12_cache_pair_record）。out_record 可为空；返回假时记录为种类
 * D3D12_CACHE_PAIR_NONE、掩码 0。图形的顶点段用它取回"编译时固化的 noperspective
 * 掩码"，交给 d3d12_cache_pair_check。 */
bool
d3d12_shader_cache_lookup_paired(struct d3d12_device *dev,
                                 D3D12DDI_HRTPIPELINESTATE hRTPipelineState,
                                 const struct d3d12_cache_key *key,
                                 void **out_shader,
                                 struct d3d12_cache_pair_record *out_record);

/* 存缓存：在调用线程完成序列化、加条目头与算哈希后，经 d3d12_bgp_submit 交由
 * 运行时后台线程调用存值回调；未能排队时退回调用线程立即执行存值回调。
 *
 * 返回：成功排队到后台处理时返回 true（后续存值结果由后台线程计入 stores 或
 * store_failures）；退回即时执行时按回调结果返回（成功或 DXGI_ERROR_ALREADY_EXISTS
 * 返回 true）。未启用缓存、没有存值回调、序列化失败、长度越界、分配失败或即时
 * 回调失败返回 false。失败仅写一行原因，不影响调用方使用已编译的着色器。
 * 参数：dev 与 key 非空；shader 是被缓存的着色器对象（void *，同查缓存）。
 * hRTPipelineState 与查缓存相同：0118 版的存值回调按 {Handle =
 * hRTPipelineState.handle, Type = D3D12DDI_HT_PIPELINE_STATE} 收到它，排队到
 * 后台时随存入项一起复制；0021 版的回调按空值收。
 * 计数：成功排队计入 deferred_stores；存值回调成功（含同键条目已存在）计入
 * stores；其余失败计入 store_failures。 */
bool
d3d12_shader_cache_store(struct d3d12_device *dev,
                         D3D12DDI_HRTPIPELINESTATE hRTPipelineState,
                         const struct d3d12_cache_key *key, void *shader);

/* 同 d3d12_shader_cache_store，另把配对记录写进条目头（0021 版的值与 0118 版的
 * 元数据各一份）。record 为空时写种类 D3D12_CACHE_PAIR_NONE：像素段与计算着色器
 * 用不带记录的 d3d12_shader_cache_store，顶点段用本函数。 */
bool
d3d12_shader_cache_store_paired(struct d3d12_device *dev,
                                D3D12DDI_HRTPIPELINESTATE hRTPipelineState,
                                const struct d3d12_cache_key *key, void *shader,
                                const struct d3d12_cache_pair_record *record);

/* 图形两段都命中、却没有换用而按未命中重编时调用（配对判定不相容，或没能
 * 判定）：把已计的 stage_hits 次命中移到 misses；pair_mismatch 为真（判定为
 * 不相容）时再给 pair_mismatches 加一（汇总行写出）。这台设备还没有计数表项时
 * 什么也不做。 */
void
d3d12_shader_cache_note_hits_discarded(struct d3d12_device *dev,
                                       unsigned stage_hits, bool pair_mismatch);

/* 查询命中、调用方却没有换用这份值时调用（图形两段配对不过或没能判定、取不到
 * 摘要、只命中一段，计算管线取不到摘要），每份被放弃的值调一次，key 是这份值的
 * 键。启用 0118 版（3）且三项回调齐全时调一次未用回调 pfnShaderCacheUnusedValueCb：
 * hRTObject 与查缓存相同，{Handle = hRTPipelineState.handle, Type =
 * D3D12DDI_HT_PIPELINE_STATE}，Flags 为 D3D12DDI_SHADER_CACHE_UNUSED_VALUE_FLAG_NONE。
 * 查缓存时已经查验失败的值不经这里（d3d12_shader_cache_lookup 内部已调过）。
 * 0021 版没有这项回调，未启用缓存、dev 或 key 为空时同样什么也不做。返回值只进
 * 日志：失败时写一行原因（hr、设备与键长，同一原因只写第一次），不计数。 */
void
d3d12_shader_cache_note_value_unused(struct d3d12_device *dev,
                                     D3D12DDI_HRTPIPELINESTATE hRTPipelineState,
                                     const struct d3d12_cache_key *key);

/* 取一台设备的计数快照；dev 为空或没有这台设备时清零。供汇总行、单测与探针
 * 核对。 */
void
d3d12_shader_cache_counts(struct d3d12_device *dev,
                          struct d3d12_shader_cache_counts *out);

/* 设备销毁路径调用：这台设备有过缓存活动时写一行汇总（命中、未命中、存入、
 * 延迟存入与两类失败），随后把它的计数清零。没有缓存活动时不写。设备对象释放
 * 之后不得再调用。 */
void
d3d12_shader_cache_finish(struct d3d12_device *dev);

/* 单测辅助：返回当前尚未释放的存入项与值缓冲堆分配块总数，用于核对零泄漏。 */
int32_t
d3d12_shader_cache_live_items_for_test(void);

#endif /* D3D12_SHADER_CACHE_H */
