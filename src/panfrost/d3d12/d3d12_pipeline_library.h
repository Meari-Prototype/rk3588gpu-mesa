/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 管线库对象（模块文档 rk3588gpu-win/docs/d3d12/cache/pipeline-library/）。
 *
 * 六个设备核心表项：pfnCalcPrivatePipelineLibrarySize、pfnCreatePipelineLibrary、
 * pfnDestroyPipelineLibrary、pfnAddPipelineStateToLibrary、
 * pfnCalcSerializedLibrarySize 与 pfnSerializeLibrary（d3d12_ddi_members.h 的
 * 下标 85～90，由 d3d12_pipeline_area.c 的 pipelines 区装上）。
 *
 * 库对象就地构造在运行时给的私有内存里（hLibrary.pDrvPrivate，大小由
 * pfnCalcPrivatePipelineLibrarySize 回答）；条目表与各阶段的序列化字节在进程堆上，
 * pfnDestroyPipelineLibrary 里全部释放。pfnCreatePipelineLibrary 的
 * pInitialData 只在这一步读，读出的条目逐段复制进本库自己的缓冲，运行时的数据
 * 此后不再被引用（API 允许驱动只存指针，复制更省心，也让"载入的库"与"运行时
 * 缓冲的生存期"脱钩）。
 *
 * 条目按 DDI 的 PipelineIndex 存：一个下标一条。计算管线的一条里只有一个阶段；
 * 图形管线的一条里放该管线状态的全部各段：按阶段表存顶点、[外壳、域]、[几何]、
 * [像素] 各段，网格管线存 [放大]、网格、[像素] 各段，视图实例化存实际编出的全部
 * 变体（最多 15 份），并另存一块链接块（d3d12_cache_link.h）。第 5 版起不再有
 * 0 段条目：三类（视图实例化、深度范围测试补出的空片元段、网格与放大段）与顶点
 * 系一样按段存。
 *
 * 视图实例化的条目存全部变体：键只在第 0 份记录一次，第 1 份起各段只有阶段号、
 * 变体号与序列化字节。深度范围测试补出的空片元段没有应用的码流，用码流字节数为
 * 0 的合成键标出。条目表按 PipelineIndex 升序，读回时按下标重排，不依赖序列化
 * 数据里的次序。
 *
 * 序列化格式 = d3d12_cache_rules.h 的库头（魔数 D2L1、格式版本、编译器标识、
 * 设备标识与条目数，72 字节）+ 各条目（长度前缀）：
 *
 *   条目 = u64 条目长度（下面内容的字节数）+ 内容
 *   内容 = u32 PipelineIndex + u32 阶段数（1～5）+ u32 段组成
 *        + u32 变体数（1～15）+ u64 条目校验和
 *        + [链接块（段组成非 0 时）] + 第 0 份各段 + 第 1 份起各段
 *   段组成 = 下面 D3D12_PIPELINE_LIBRARY_COMPOSITION_* 的位。为 0 或只含几何
 *            （0x1）、细分（0x2）、流输出（0x4）三位时没有视图实例化；非 0 的段
 *            组成另带链接块
 *   第 0 份阶段 = u32 阶段号（像素 0、顶点 1、几何 2、外壳 3、域 4、网格 13、
 *            放大 14、计算 0xFF）+ u32 保留（写 0）+ u64 序列化着色器的字节数
 *            + 键（D3D12_CACHE_KEY_BYTES 字节，即 1884）+ 序列化着色器的字节
 *   第 1 份起阶段 = u32 阶段号（等于第 0 份同一位置的阶段号）+ u32 变体号
 *            + u64 序列化着色器的字节数 + 序列化着色器的字节（不重复键）
 *
 * 阶段次序固定为顶点、[外壳、域]、[几何]、[像素]，网格管线是 [放大 14]、网格 13、
 * [像素 0]，与流水线次序相同。读条目时先读链接块、再读各份各阶段，最后核阶段表与
 * 合成像素键。键取自管线状态创建时存下的副本（d3d12_pipeline_gfx_get_library_key），
 * 不在本模块重算；序列化字节取自 PanVK 一侧的 panvk_d3d12_shader_serialize（与着色器
 * 缓存同一条路径）。长度与偏移一律按 64 位算，先核长度再读写，损坏的长度不会让偏移
 * 回绕。条目校验和取 FNV-1a 64 位，覆盖内容的 [0,16) 与 [24,末尾)；读条目时先核它，
 * 不符只丢这一条。
 *
 * 校验与返回码照 vkd3d-proton 的库数据校验（ext-src/vkd3d-proton/libs/vkd3d/
 * cache.c 的头校验与条目校验）：
 *   - 头放不下、魔数不是本驱动的、格式版本不同：D3D12_ERROR_DRIVER_VERSION_MISMATCH
 *     （0x887E0002；同 cache.c 的长度与版本不符）；
 *   - 编译器标识（构建串与 dxil-spirv 版本）不同：D3D12_ERROR_DRIVER_VERSION_MISMATCH
 *     （同 cache.c 的 build 与 shader-interface key 不符、433-438 的校验和
 *     不符）；
 *   - 设备标识（架构、GPU 号、变体）不同：D3D12_ERROR_ADAPTER_NOT_FOUND
 *     （0x887E0001；同 cache.c 的 vendor/device 不符）；
 *   - 条目数超过上限：E_INVALIDARG（同 cache.c 的条目损坏）。
 * 头不符时建库失败并写一行原因（对象、字段与取值）；条目逐个核长度，截断或损坏的
 * 条目丢弃、写一行原因，建库仍然成功（已读出的条目可用）。这是应用拿到失败的
 * 唯一情形，与 API 的规定一致：头不符时整个库不能用，条目不符时丢那一条。
 *
 * 只读接口（供建管线路径按下标取条目）：条目按 PipelineIndex 取，
 * 交出的键与序列化字节归库所有、在下一次 AddPipelineStateToLibrary 或销毁之前有效；
 * 调用方不释放，也不得改动。库对象只由设备的调用线程使用，不加锁----与 DDI 其他
 * 对象相同。
 *
 * 文档：D12-CACH-PLIB
 */

#ifndef D3D12_PIPELINE_LIBRARY_H
#define D3D12_PIPELINE_LIBRARY_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 缓存键（定义在 d3d12_cache_rules.h）。本头只在条目信息里交指针，不把那个头带进
 * 不含 dxil-spirv 包含路径的目标（同 d3d12_pipeline.h 的做法）。取用键的调用方
 * 自己包含 d3d12_cache_rules.h。 */
struct d3d12_cache_key;

/* 库对象：定义在 d3d12_pipeline_library.c，就地构造在运行时给的私有内存里。只读
 * 接口只收它的指针。 */
struct d3d12_pipeline_library;

/* 链接块（定义在 d3d12_cache_link.h）。本头只在条目信息里交指针，不把那个头带进
 * 不含 DDI 结构的调用方；取用链接块的调用方（建管线路径、管线库单测）自己包含
 * d3d12_cache_link.h。 */
struct d3d12_cache_link;

/* 一条图形管线最多的阶段数：顶点、外壳、域、几何与像素；网格管线是放大、网格与
 * 像素。计算管线的条目只有一段。 */
#define D3D12_PIPELINE_LIBRARY_MAX_STAGES 5u

/* 视图实例化最多编出的份数（与 d3d12_vinst_rules.h 的上限相同）。 */
#define D3D12_PIPELINE_LIBRARY_MAX_VARIANTS 15u

/* 段组成的六位，与 d3d12_cache_pso_stages_cacheable 的五个入参加网格段一一对应。
 * 第 5 版每条图形条目都存段：几何、细分与流输出三位按顶点系阶段表存段；视图
 * 实例化（0x8）另存全部变体与 44 字节的视图比对段；深度范围测试补出的空片元段
 * （0x10）的像素键是码流字节数为 0 的合成键；网格（0x20）按网格系阶段表存段。 */
#define D3D12_PIPELINE_LIBRARY_COMPOSITION_GEOMETRY 0x1u
#define D3D12_PIPELINE_LIBRARY_COMPOSITION_TESSELLATION 0x2u
#define D3D12_PIPELINE_LIBRARY_COMPOSITION_STREAM_OUTPUT 0x4u
#define D3D12_PIPELINE_LIBRARY_COMPOSITION_VIEW_INSTANCING 0x8u
#define D3D12_PIPELINE_LIBRARY_COMPOSITION_DEPTH_BOUNDS_EMPTY_PIXEL 0x10u
#define D3D12_PIPELINE_LIBRARY_COMPOSITION_MESH 0x20u
#define D3D12_PIPELINE_LIBRARY_COMPOSITION_MASK 0x3Fu

/* 条目里一个阶段的只读视图：阶段号、创建时的键与序列化着色器字节。stage 取
 * enum d3d12_gfx_shader_stage（像素 0、顶点 1、几何 2、外壳 3、域 4），计算阶段是
 * D3D12_CACHE_STAGE_NONE（0xFF，定义在 d3d12_cache_rules.h）。 */
struct d3d12_pipeline_library_stage_info {
   unsigned stage;
   const struct d3d12_cache_key *key;
   const void *data;
   size_t size;
};

/* 一条条目的只读视图：PipelineIndex、阶段数、段组成、变体数、链接块与第 0 份各
 * 阶段。stages 按加入时的次序给：计算条目一段；图形条目按阶段表（顶点、[外壳、
 * 域]、[几何]、[像素]；网格管线是 [放大]、网格、[像素]）。段组成非 0 时 link 指向
 * 这条条目的链接块；第 0 份各阶段的键与字节在 stages 里，第 1 份起的各段用
 * d3d12_pipeline_library_get_variant_stage 取。 */
struct d3d12_pipeline_library_entry_info {
   UINT pipeline_index;
   unsigned stage_count;
   unsigned composition;
   /* 视图实例化实际编出的份数（不带视图实例化时 1）。 */
   unsigned variant_count;
   const struct d3d12_cache_link *link;
   struct d3d12_pipeline_library_stage_info
      stages[D3D12_PIPELINE_LIBRARY_MAX_STAGES];
};

/* 第 variant 份（1～variant_count−1）里阶段表第 index 段的只读视图：阶段号、
 * 序列化字节的指针与长度。键只在第 0 份的 stages 里，这里没有。 */
struct d3d12_pipeline_library_variant_stage {
   unsigned stage;
   const void *data;
   size_t size;
};

/* pfnCalcPrivatePipelineLibrarySize 的实现：返回库对象的大小（与 pInitialData
 * 无关）。pArgs 为空时写一行原因并返回 0。 */
SIZE_T APIENTRY
d3d12_pipeline_library_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_PIPELINE_LIBRARY_0010 *pArgs);

/* pfnCreatePipelineLibrary 的实现：在 hLibrary.pDrvPrivate 就地构造库对象。
 *
 * pInitialData 为空（或 InitialDataSize 为 0）时建成空库。非空时核库头（魔数、
 * 格式版本、编译器标识、设备标识、条目数），不符时写一行原因并返回上一段列出的
 * 错误码，库对象不建成；通过时逐条读条目，截断或损坏的条目丢弃并写一行原因，
 * 建成只含完好条目的库。
 *
 * 其余拒绝：hDevice、hLibrary、pArgs 为空，或设备取不到 GPU 参数（设备标识算不出）
 * ——E_INVALIDARG 或 E_FAIL，写一行原因。 */
HRESULT APIENTRY
d3d12_pipeline_library_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_PIPELINE_LIBRARY_0010 *pArgs,
   D3D12DDI_HPIPELINELIBRARY hLibrary);

/* pfnDestroyPipelineLibrary 的实现：释放全部条目（键与序列化字节），把对象头标记
 * 清掉。对象本身在运行时给的私有内存里，不由本函数释放。句柄为空或对象不是建成
 * 的库时只写一行原因。 */
VOID APIENTRY
d3d12_pipeline_library_destroy(D3D12DDI_HDEVICE hDevice,
                               D3D12DDI_HPIPELINELIBRARY hLibrary);

/* pfnAddPipelineStateToLibrary 的实现：取该管线状态已编好的各阶段着色器（计算一段；
 * 图形按阶段表取顶点系或网格系各段、视图实例化按份取全部变体），经 PanVK 一侧
 * 序列化，连同管线状态创建时存下的键与链接块，按 PipelineIndex 存进库。补空片元段
 * 的像素键是码流字节数为 0 的合成键。已有的下标不覆盖：写一行原因并返回
 * E_INVALIDARG。
 *
 * 返回：成功 S_OK；参数为空、管线状态不是建成的对象、下标已有、设备取不到 PanVK
 * 逻辑设备：E_INVALIDARG 或 E_FAIL；序列化失败：E_FAIL（内存不足 E_OUTOFMEMORY）。
 * 失败时库内容不变。 */
HRESULT APIENTRY
d3d12_pipeline_library_add_pipeline_state(
   D3D12DDI_HDEVICE hDevice, D3D12DDI_HPIPELINELIBRARY hLibrary,
   D3D12DDI_HPIPELINESTATE hPipelineState, UINT PipelineIndex);

/* pfnCalcSerializedLibrarySize 的实现：库头 + 各条目（长度前缀）的总字节数。
 * 句柄为空或对象不是建成的库、总长按 64 位算溢出 SIZE_T 时写一行原因并返回 0。 */
SIZE_T APIENTRY
d3d12_pipeline_library_calc_serialized_size(
   D3D12DDI_HDEVICE hDevice, D3D12DDI_HPIPELINELIBRARY hLibrary);

/* pfnSerializeLibrary 的实现：把库写进 pBlob。写出的字节数与上一次
 * pfnCalcSerializedLibrarySize 对同一份库内容给出的相同（DDI 没有长度参数，
 * 调用方按那个大小给缓冲）。pBlob 为空、对象没建成或写头失败时写一行原因并返回
 * E_INVALIDARG / E_FAIL，一个字节也不写。 */
HRESULT APIENTRY
d3d12_pipeline_library_serialize(D3D12DDI_HDEVICE hDevice,
                                 D3D12DDI_HPIPELINELIBRARY hLibrary,
                                 VOID *pBlob);

/* ---- 只读接口 ------------------------------------- */

/* 库里的条目数（按 PipelineIndex 存的条数，不含被丢弃的损坏条目）。library 为空
 * 或不是建成的库时返回 0。 */
unsigned
d3d12_pipeline_library_entry_count(
   const struct d3d12_pipeline_library *library);

/* 按 PipelineIndex 取条目：找到时回真并填 out（键、序列化字节与链接块指向库内的
 * 存储，归库所有、只读、在下一次 AddPipelineStateToLibrary 或销毁之后失效）；没有
 * 这个下标、library 为空、不是建成的库或 out 为空时回假，out 不动。 */
bool
d3d12_pipeline_library_get_entry(
   const struct d3d12_pipeline_library *library, UINT pipeline_index,
   struct d3d12_pipeline_library_entry_info *out);

/* 按 PipelineIndex 取第 variant 份（0～variant_count−1）里阶段表第 index 段的
 * 只读视图。variant 为 0 时与 get_entry 的 stages[index] 相同（阶段号与字节；键
 * 仍只在 get_entry 的 stages 里）。没有这个下标、variant 或 index 越界、library
 * 为空、不是建成的库或 out 为空时回假，out 不动。 */
bool
d3d12_pipeline_library_get_variant_stage(
   const struct d3d12_pipeline_library *library, UINT pipeline_index,
   unsigned variant, unsigned index,
   struct d3d12_pipeline_library_variant_stage *out);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_PIPELINE_LIBRARY_H */
