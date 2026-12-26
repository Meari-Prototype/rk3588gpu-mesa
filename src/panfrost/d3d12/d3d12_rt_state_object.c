/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT
 */

/*
 * 光线追踪状态对象的九个设备核心表项（模块文档
 * rk3588gpu-win/docs/d3d12/advanced/raytracing/）：三个建与拆的
 * pfnCalcPrivateStateObjectSize、pfnCreateStateObject 与 pfnDestroyStateObject，四个
 * 属性入口 pfnGetShaderIdentifier、pfnGetShaderStackSize、
 * pfnGetPipelineStackSize 与 pfnSetPipelineStackSize，以及追加的两个
 * pfnCalcPrivateAddToStateObjectSize 与 pfnAddToStateObject。收集合（类型 0）与光追
 * 管线（类型 3）；可执行状态对象（类型 4）由规则头按未实现拒绝。对象、导出表、返回码
 * 与建成行见 d3d12_rt_state_object.h。
 *
 * 四个属性入口只读对象里的导出表（标识就是建管线时取的组句柄，栈大小是按组量出来
 * 的那一份），因此它们不碰后端。管线栈大小是对象里的一项可写值：建成时按规范的公式
 * 算成缺省值，pfnSetPipelineStackSize 之后是新设的值，下一次派发用它
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:5207-5250]。集合没有管线栈大小：
 * pfnGetPipelineStackSize 回 0，pfnSetPipelineStackSize 写一行原因后忽略（规范里
 * 运行时已经丢掉这两种调用）。四个入口与参考实现的同名三项逐项对照
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/raytracing_pipeline.c:287-374]，与参考一致：
 * 命中组不带 "::着色器种类" 后缀时回 0xffffffff 而不是组里的值。参考实现把命中组的
 * 四个栈大小先置 UINT32_MAX，命中组的导出又没有通用阶段，通用那一份因此没有量
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/raytracing_pipeline.c:1692-1695、2258]；
 * 规范写明命中组本身没有可问的栈大小 [参考:
 * ext-src/DirectX-Specs/d3d/Raytracing.md:5203]。
 *
 * 建立的次序照参考实现 vkd3d-proton 的建管线一处
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/raytracing_pipeline.c:2691-2810]：先把
 * 子对象整理成中立结构，再按函数摘要求每个导出的关联，然后逐个导出翻译、建组、
 * 建管线、取组句柄与组栈大小。与参考不同之处：关联不自己求解（运行时已把 API
 * 一层的关联拆成每个导出一条结点），管线只建一条（本驱动所有根签名都落到同一套
 * 四集合布局，见 d3d12_device.h 的光追管线一节）。带
 * ALLOW_STATE_OBJECT_ADDITIONS 的光追管线例外：建成"库加自链接"两条，见下面"可追加
 * 的光追管线"一段。
 *
 * 关联与阶段：关联来自运行时的函数摘要，本文件不按子对象到导出的关联规则求解
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:9485-9494]。函数摘要不带导出的
 * 阶段（结点里只有名字、关联子对象与标志），阶段由翻译库按导出的着色器属性给出，
 * 因此阶段在翻译之后才知道，命中组各位置上的阶段核对排在翻译之后。
 *
 * 标识与栈大小：标识就是后端管线的组句柄，一次取全部组（每组 32 字节），按组号
 * 抄进导出表；栈大小同样按组取，一个组量一次，命中组按三个位置各量一次。两者都按
 * 导出所属的组在本对象最终管线里的组号取：自家的组在前，链接进来的集合库的组按链接
 * 次序接在后面（组号 = 本对象的组数 + 排在它前面的各库的组数 + 它在库里的组号）。
 * 缺省管线栈大小按规范的公式由各阶段栈大小的最大值与最大递归深度算出
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:2650-2708]。
 *
 * 可追加的光追管线：带 ALLOW_STATE_OBJECT_ADDITIONS 的光追管线建成两步——先建一条带
 * 全部阶段、组与链接的集合库的管线库 L，再建一条只链接 L、自己没有阶段与组的最终管线
 * F。标识取 L 的组句柄（追加时链接的是 L），F 供派发与取组栈大小，销毁时 F 在前、L
 * 在后。代价是每次追加都整条重新编译一次（Mali 没有着色器之间的调用，最终管线本来就
 * 是整条编译）。
 *
 * 追加（pfnCalcPrivateAddToStateObjectSize 与 pfnAddToStateObject，层级 1.1）：追加
 * 部分当成一份独立的建立描述整理（不引用父对象的内容），它必须自己也带
 * ALLOW_STATE_OBJECT_ADDITIONS。子对象建自己的库 L_C（追加部分自己的阶段与组，链接
 * [父对象的库 L_P, 追加部分引用的已编译集合的库…]）与只链接 L_C 的最终管线 F_C；导出
 * 表是父对象的导出（名字指针、阶段与标识照抄：父对象的 DDI 描述由运行时随子对象保住
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:9659-9671]，组号换成它在 F_C 里的
 * 组号）加追加部分自己那份；两个配置要与父对象一致（追加部分没有时取父对象的），
 * 静态采样器表是父对象那份在前、追加部分的局部块接在后面；当前管线栈大小取父对象
 * 此刻的值 [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:3755-3803]。建成之后子对象
 * 不持有父对象的任何驱动对象，父对象先销毁不影响它。
 *
 * 四套描述符集布局取自设备的内部绑定布局（经后端表的 binding_layouts_get）：第 0～2 套是
 * 三套堆，第 3 套是状态对象的静态采样器集合。前端不引 Vulkan 头，取用方式见下面
 * struct d3d12_rt_set_layouts 的说明。
 *
 * 集合的两个状态对象标志：ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS 允许
 * 集合留下未解析的依赖（延迟编译，见上）；ALLOW_EXTERNAL_DEPENDENCIES_ON_LOCAL_
 * DEFINITIONS 是"允许"容器状态对象的其余部分依赖集合的导出，不是"要求"，依赖在集合
 * 内都解开的集合仍然收下 [参考:
 * ext-src/DirectX-Specs/d3d/Raytracing.md:1673-1694]。它的代价在于跨 DXIL 库的函数
 * 调用：本驱动每个导出从自己那份库单独译，集合里找不到定义的导出只能由容器补上，而
 * 容器补定义要由它自己那份 DXIL 库交出同名导出。带外部依赖标志、而导出表里确实有
 * 没有定义的导出或命中组导入名的集合因此不是自洽的状态对象，按不合格写原因拒绝
 * （状态对象、标志、没定义的导出名或命中组导入名）；追加（AddToStateObject）也补不上
 * 这类定义：追加部分必须自洽，不能引用已有状态对象的内容
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:3786-3787]。
 */

#include "d3d12_rt_state_object.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "d3d12_bind_layout.h"
#include "d3d12_device.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_root_signature.h"
#include "d3d12_rt_backend.h"
#include "d3d12_sampler.h"
#include "d3d12_shader_dxil.h"

/* 建成的对象在头部里的标记；销毁时据此判断对象是否建成过。 */
#define D3D12_RT_STATE_OBJECT_MAGIC 0x4F545352u /* 'RSTO' 按小端读成的 32 位值 */

/* 六个光追阶段的阶段位，取值是 VkShaderStageFlagBits 的对应项（光线生成 0x100、
 * 任意命中 0x200、最近命中 0x400、未命中 0x800、相交 0x1000、可调用 0x2000）。
 * 前端不引 Vulkan 头，按 d3d12_device.h 的光追管线一节写的同一组取值另立名字。 */
#define D3D12_RT_STAGE_BIT_RAY_GENERATION 0x100u
#define D3D12_RT_STAGE_BIT_ANY_HIT 0x200u
#define D3D12_RT_STAGE_BIT_CLOSEST_HIT 0x400u
#define D3D12_RT_STAGE_BIT_MISS 0x800u
#define D3D12_RT_STAGE_BIT_INTERSECTION 0x1000u
#define D3D12_RT_STAGE_BIT_CALLABLE 0x2000u

/* 组的类型，取值是 VkRayTracingShaderGroupTypeKHR 的对应项（通用 0、三角形命中组
 * 1、程序化命中组 2）。DDI 的命中组类型是另一种编号（三角形 0、程序化 1
 * [SDK: um/d3d12umddi.h 的 D3D12DDI_HIT_GROUP_TYPE]），换算在组的一处。 */
#define D3D12_RT_GROUP_TYPE_GENERAL 0u
#define D3D12_RT_GROUP_TYPE_TRIANGLES 1u
#define D3D12_RT_GROUP_TYPE_PROCEDURAL 2u

/* 导出名转成 UTF-8 的缓冲字节数：修饰名最长的几百个字符以内，凑一个整块。截断时
 * 翻译库按截断后的名字查不到导出，写出的原因里有名字，能认出来。 */
#define D3D12_RT_EXPORT_NAME_MAX D3D12_RTSO_REASON_MAX

/* 四套描述符集布局：四个不透明句柄（VkDescriptorSetLayout）。d3d12_device.h 只
 * 前置声明 PanVK 一侧的结构（前端不引 Vulkan 头），因此这里按同一布局立一个
 * 只读的镜像类型：四个句柄连续排列，每个 8 字节。后端表的 binding_layouts_get
 * （d3d12_shader_panvk.c 的 d3d12_panvk_layouts_get）把登记的结构整份复制到调用方
 * 给的结构里，两个结构的字节布局因此必须相同。
 *
 * VkDescriptorSetLayout 是非分派句柄：64 位目标上是指针，32 位目标上
 * VK_USE_64_BIT_PTR_DEFINES 为 0，句柄是 uint64_t（vulkan_core.h 的
 * VK_DEFINE_NON_DISPATCHABLE_HANDLE），两种目标上都是 8 字节。镜像因此按 uint64_t
 * 存，不按 void * 存（32 位目标上 void * 只有 4 字节）；交给后端时逐个经 uintptr_t
 * 换成前端的不透明指针，与 d3d12_panvk_backend.h 的 D3D12_PANVK_FROM_VK 同一换算
 * （PanVK 的句柄由对象指针经 uintptr_t 转成，32 位目标上高 32 位为 0）。PanVK 一侧
 * 结构的大小由 d3d12_device_panvk.c 光追管线一节的静态断言核对。 */
struct d3d12_rt_set_layouts {
   uint64_t set_layouts[D3D12_RT_PIPELINE_SET_COUNT];
};

_Static_assert(sizeof(struct d3d12_rt_set_layouts) ==
                  D3D12_RT_PIPELINE_SET_COUNT * sizeof(uint64_t),
               "the four descriptor set layouts are four 8-byte handles");

/* 光追状态对象。字段只在建成的对象里有意义。 */
/* 引用计数的着色器标识块：承载本状态对象自建各组的 32 字节标识。链接进来的集合或
 * AddToStateObject 的子对象只增引用并复用同一指针，保证 pfnGetShaderIdentifier 返回
 * 指针不变性，且父对象先销毁时子对象持有的指针仍有效 [参考:
 * ext-src/DirectX-Specs/d3d/Raytracing.md:9657-9668]。 */
struct rt_id_block {
   LONG refcount;
   unsigned count;
   unsigned char ids[1][D3D12_RT_IDENTIFIER_BYTES];
};

static struct rt_id_block *
rt_id_block_create(unsigned count)
{
   const SIZE_T bytes =
      sizeof(struct rt_id_block) +
      (SIZE_T)(count > 1 ? count - 1 : 0) * D3D12_RT_IDENTIFIER_BYTES;
   struct rt_id_block *block =
      HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes);

   if (block == NULL)
      return NULL;
   block->refcount = 1;
   block->count = count;
   return block;
}

static void
rt_id_block_ref(struct rt_id_block *block)
{
   if (block != NULL)
      InterlockedIncrement(&block->refcount);
}

static void
rt_id_block_unref(struct rt_id_block *block)
{
   if (block != NULL && InterlockedDecrement(&block->refcount) == 0)
      HeapFree(GetProcessHeap(), 0, block);
}

struct d3d12_rt_state_object {
   unsigned magic;
   D3D12DDI_STATE_OBJECT_TYPE type;
   struct d3d12_device *device; /* 后端管线的归属，销毁时按它交回 */
   void *pipeline; /* 光追管线，或集合的管线库（都是后端交回的句柄） */
   /* 带 ALLOW_STATE_OBJECT_ADDITIONS 的光追管线另有一条库：整条管线先建成管线库
    * （这里的 library），再由一条只链接它、自己没有阶段与组的最终管线（pipeline）
    * 供派发；追加（AddToStateObject）拿 library 当库链接。其他对象为 NULL。 */
   void *library;
   /* 本对象建出的那条库的组数：自己的组在前，链接进来的集合的库按链接次序接在后
    * 面。引用本对象的光追管线按它算集合导出的组号；延迟编译的集合与失败的对象为
    * 0。 */
   unsigned library_group_count;
   struct d3d12_rt_export *exports; /* 堆上，export_count 项 */
   unsigned export_count;
   /* 与导出表同下标的一项一个字节：这个导出的组里实际有哪几个位置的着色器
    * （D3D12_RT_GROUP_SHADER 的位）。pfnGetShaderStackSize 按 "组名::着色器种类"
    * 查栈大小时据此判断组里有没有那个位置的着色器：没有时回 0xffffffff，而组里
    * 有、后端量出 0 字节时回 0 [参考:
    * ext-src/DirectX-Specs/d3d/Raytracing.md:5172-5205]。命中组的导出由 HIT_GROUP
    * 子对象定义，三个位置按子对象里填了的导入名；单独的命中着色器与其他导出没有
    * 组，这一项为 0。堆上，与导出表一起分配、一起释放。 */
   unsigned char *shader_mask;
   /* 当前的管线栈大小：建成时是按规范公式算出的缺省值，pfnSetPipelineStackSize
    * 之后是新设的值（派发读的就是这一项）。集合为 0（集合没有管线栈大小）。追加出来
    * 的对象取父对象此刻的值 [参考:
    * ext-src/DirectX-Specs/d3d/Raytracing.md:3782]。 */
   uint64_t stack_size;
   /* 两个配置与推常量范围的取值：追加（pfnAddToStateObject）要拿它们与追加部分比较，
    * 建成之后因此留在对象里（整理结果只留给集合）。push_constant_size 是全局根签名里
    * 最大的推常量字节数，追加出来的对象的库要同时容纳父对象与追加部分的推常量。 */
   unsigned config_flags; /* 状态对象配置子对象的标志（0x1、0x2、0x4） */
   unsigned max_trace_recursion_depth;
   uint32_t payload_size;
   uint32_t attribute_size;
   /* 管线配置的 Flags（两个跳过图元的位，按 _0054 读时为 0）。 */
   unsigned pipeline_flags;
   unsigned push_constant_size;
   struct d3d12_rtso_desc *desc; /* 集合保留整理结果，供引用它的光追管线并入 */
   bool compiled; /* 集合已建成管线库；延迟编译的集合与光追管线为假 */
   bool partial;  /* 集合只编译了已解析的导出，其余导出仍留待引用方并入 */
   /* 已编译集合各局部根签名在集合建库时的静态采样器块起点（与 desc->local_root_signatures
    * 同下标）：引用方链接本集合时核对移位与否，移位则自动改为并入重新翻译。 */
   unsigned *local_sampler_bases;
   unsigned local_sampler_base_count;
   /* 状态对象自己的第 3 套（静态采样器集合）：全局根签名的采样器在前，各局部根
    * 签名按子对象次序接在后面；派发时用它代替当前计算根签名的那一套。没有局部
    * 静态采样器时这三个句柄都不建（派发时用当前计算根签名的那一套，绑定号与内容
    * 都相同），static_set 为 NULL。static_heap 指向堆上的堆对象存储（按 16 字节
    * 对齐），它与集合一起建立、一起拆掉。 */
   void *static_set;
   struct d3d12_heap *static_heap;
   void *static_heap_storage; /* 堆对象存储的分配起点，拆掉时按它释放 */
   bool static_heap_live; /* 内嵌 GPU 内存已建成并映射 */
   unsigned static_sampler_count; /* 合并表的份数 */
   /* 合并后的静态采样器描述（堆上，static_sampler_count 项）：全局根签名的在前
    * （static_global_count 项），各局部根签名的块按子对象次序接在后面。第 3 套按这张
    * 表编码；追加出来的对象的前半段是父对象的那一份，追加部分的局部块接在后面，因此
    * 父对象销毁之后仍然可用。没有静态采样器时为 NULL。 */
   D3D12DDI_STATIC_SAMPLER_0100 *static_samplers;
   unsigned static_global_count;
   bool static_global_mixed; /* 无局部静态采样器时允许多个全局根签名静态采样器不同 */
   /* 与 exports 同下标的标识指针：自建组指向 own_ids->ids[]，链接集合与追加继承的导出
    * 直接指向来源状态对象的同一地址；retained_ids 持有所依赖标识块的引用。 */
   const void **identifier_ptrs;
   struct rt_id_block *own_ids;
   struct rt_id_block **retained_ids;
   unsigned retained_id_count;
   unsigned retained_id_cap;
};

static bool
rtso_retain_id_block(struct d3d12_rt_state_object *so,
                     struct rt_id_block *block)
{
   unsigned i;

   if (block == NULL)
      return true;
   for (i = 0; i < so->retained_id_count; i++) {
      if (so->retained_ids[i] == block)
         return true;
   }
   if (so->retained_id_count >= so->retained_id_cap) {
      const unsigned next_cap =
         so->retained_id_cap != 0 ? so->retained_id_cap * 2u : 4u;
      struct rt_id_block **grown = HeapAlloc(
         GetProcessHeap(), HEAP_ZERO_MEMORY,
         (SIZE_T)next_cap * sizeof(*grown));

      if (grown == NULL)
         return false;
      if (so->retained_ids != NULL) {
         memcpy(grown, so->retained_ids,
                (SIZE_T)so->retained_id_count * sizeof(*grown));
         HeapFree(GetProcessHeap(), 0, so->retained_ids);
      }
      so->retained_ids = grown;
      so->retained_id_cap = next_cap;
   }
   rt_id_block_ref(block);
   so->retained_ids[so->retained_id_count++] = block;
   return true;
}

static void
rtso_release_id_blocks(struct d3d12_rt_state_object *so)
{
   unsigned i;

   if (so->own_ids != NULL) {
      rt_id_block_unref(so->own_ids);
      so->own_ids = NULL;
   }
   if (so->retained_ids != NULL) {
      for (i = 0; i < so->retained_id_count; i++)
         rt_id_block_unref(so->retained_ids[i]);
      HeapFree(GetProcessHeap(), 0, so->retained_ids);
      so->retained_ids = NULL;
   }
   so->retained_id_count = 0;
   so->retained_id_cap = 0;
   if (so->identifier_ptrs != NULL) {
      HeapFree(GetProcessHeap(), 0, so->identifier_ptrs);
      so->identifier_ptrs = NULL;
   }
}

/* 一个被引用的集合（EXISTING_COLLECTION 子对象）。merged 为真表示它的导出并入本次
 * 翻译（延迟编译的集合，以及管线自身既没有导出也没有命中组时的全部集合）；为假表示
 * 它的管线库链接进来，导出不重新翻译
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/raytracing_pipeline.c:645-895]。 */
struct rt_collection_ref {
   const struct d3d12_rtso_collection *entry;
   const struct d3d12_rt_state_object *object;
   bool merged;
};

/* 一个导出的来源。 */
enum rt_export_source {
   /* 不翻译：命中组的导出，或由链接进来的集合库提供。 */
   RT_EXPORT_SKIP = 0,
   /* 从本状态对象或并入的集合的 DXIL 库翻译。 */
   RT_EXPORT_LIBRARY,
   /* 由链接进来的集合库提供：标识与组栈大小从集合对象抄。 */
   RT_EXPORT_LINKED,
};

struct rt_export_src {
   enum rt_export_source kind;
   const unsigned char *blob;
   unsigned size;
   const wchar_t *mangled;
   const wchar_t *plain; /* 库内查找名：改名导出时是 ExportToRename，否则为导出名 */
   const struct rt_collection_ref *ref; /* LINKED 时提供标识的那一个集合 */
};

/* 一个要建的后端着色器组：组的导出在导出表里的下标、组类型与四个位置上着色器的
 * 导出表下标（D3D12_RTSO_NONE 表示组里没有那个位置）。 */
struct rt_group_src {
   unsigned export_index;
   unsigned type;
   unsigned general;
   unsigned closest_hit;
   unsigned any_hit;
   unsigned intersection;
};

/* 一次判断与建立共用的临时状态：被引用的集合、函数摘要的副本与几张表。 */
struct rt_build {
   struct rt_collection_ref refs[D3D12_RTSO_MAX_COLLECTIONS];
   unsigned ref_count;
   unsigned merged_count;

   /* 函数摘要的副本：关联里指向集合两个配置子对象的指针换成本状态对象自己的那一份。
    * 运行时交来的结点与关联数组只读，不能就地改。副本只在求关联期间用，求完由
    * rtso_check 换回原来的摘要：集合保留的整理结果里的指针因此一直有效。 */
   D3D12DDI_FUNCTION_SUMMARY_0054 summary;
   const D3D12DDI_FUNCTION_SUMMARY_0054 *original_summary;
   D3D12DDI_FUNCTION_SUMMARY_NODE_0054 *nodes;
   const D3D12DDI_STATE_SUBOBJECT_0054 **node_assoc;

   struct rt_export_src *srcs;
   struct d3d12_shader_dxil_output *translated;
   struct d3d12_rt_stage *stages;
   struct d3d12_rt_group *groups;
   struct rt_group_src *group_srcs;
   unsigned *stage_index; /* 导出表下标 → 阶段数组下标 */
   /* 合并的静态采样器表的形状（描述不在这里，编码时按同样的次序逐个取）：
    * 全局根签名的 global_sampler_count 项在前，各局部根签名子对象按次序各占一块，
    * local_sampler_base[j] 是第 j 个局部根签名子对象的块起点。local_sampler_total
    * 为 0 表示没有局部静态采样器，状态对象不建自己那一套。 */
   unsigned global_sampler_count;
   bool global_samplers_mixed;
   unsigned local_sampler_total;
   unsigned local_sampler_base[D3D12_RTSO_MAX_ROOT_SIGNATURES];
   unsigned char *handles;
   const void **libraries;
   /* 与 refs 同下标：链接进来的那个集合的库的组在本对象最终管线里的起点（自己的组
    * 之后、排在它前面的各库之后）。并入本次翻译的集合与没有库的集合为 0
    * （rtso_copy_linked_exports 只用前者）。 */
   unsigned library_group_base[D3D12_RTSO_MAX_COLLECTIONS];
   unsigned stage_count;
   unsigned group_count;
   unsigned group_src_count;
   unsigned library_count;
};

SIZE_T
d3d12_rt_state_object_private_size(void)
{
   return sizeof(struct d3d12_rt_state_object);
}

/* 规则头的结果码折算成 DDI 的返回码：不合格回 E_INVALIDARG，本阶段不收的内容回
 * E_NOTIMPL。 */
static HRESULT
rtso_hr(enum d3d12_rtso_code code)
{
   switch (code) {
   case D3D12_RTSO_OK:
      return S_OK;
   case D3D12_RTSO_NOTIMPL:
      return E_NOTIMPL;
   case D3D12_RTSO_INVALIDARG:
      break;
   }
   return E_INVALIDARG;
}

/* 一个阶段位对应的六个光追阶段。表外取值回 UNKNOWN。 */
static enum d3d12_rtso_stage
rtso_stage_from_export_stage(unsigned export_stage)
{
   switch (export_stage) {
   case D3D12_SHADER_DXIL_RAY_STAGE_RAY_GENERATION:
      return D3D12_RTSO_STAGE_RAYGEN;
   case D3D12_SHADER_DXIL_RAY_STAGE_MISS:
      return D3D12_RTSO_STAGE_MISS;
   case D3D12_SHADER_DXIL_RAY_STAGE_CALLABLE:
      return D3D12_RTSO_STAGE_CALLABLE;
   case D3D12_SHADER_DXIL_RAY_STAGE_ANY_HIT:
      return D3D12_RTSO_STAGE_ANY_HIT;
   case D3D12_SHADER_DXIL_RAY_STAGE_CLOSEST_HIT:
      return D3D12_RTSO_STAGE_CLOSEST_HIT;
   case D3D12_SHADER_DXIL_RAY_STAGE_INTERSECTION:
      return D3D12_RTSO_STAGE_INTERSECTION;
   case D3D12_SHADER_DXIL_RAY_STAGE_NONE:
      break;
   }
   return D3D12_RTSO_STAGE_UNKNOWN;
}

/* 一个阶段对应的阶段位；UNKNOWN 回 0（这个导出不建阶段）。 */
static unsigned
rtso_stage_bit(enum d3d12_rtso_stage stage)
{
   switch (stage) {
   case D3D12_RTSO_STAGE_RAYGEN:
      return D3D12_RT_STAGE_BIT_RAY_GENERATION;
   case D3D12_RTSO_STAGE_MISS:
      return D3D12_RT_STAGE_BIT_MISS;
   case D3D12_RTSO_STAGE_CALLABLE:
      return D3D12_RT_STAGE_BIT_CALLABLE;
   case D3D12_RTSO_STAGE_ANY_HIT:
      return D3D12_RT_STAGE_BIT_ANY_HIT;
   case D3D12_RTSO_STAGE_CLOSEST_HIT:
      return D3D12_RT_STAGE_BIT_CLOSEST_HIT;
   case D3D12_RTSO_STAGE_INTERSECTION:
      return D3D12_RT_STAGE_BIT_INTERSECTION;
   case D3D12_RTSO_STAGE_UNKNOWN:
      break;
   }
   return 0;
}

/* 一般组：光线生成、未命中与可调用各一个通用组。 */
static bool
rtso_stage_is_general(enum d3d12_rtso_stage stage)
{
   return stage == D3D12_RTSO_STAGE_RAYGEN || stage == D3D12_RTSO_STAGE_MISS ||
          stage == D3D12_RTSO_STAGE_CALLABLE;
}

/* 写一行拒绝的原因：状态对象与它的类型、出错的子对象（序号与类型）、规则头或本
 * 文件写出的原因串（对象、字段与取值都在里面）以及返回码。原因串按内容去重，同一
 * 原因只写第一次。 */
static void
rtso_log_reject(const char *where,
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 *args,
                const void *state_object,
                const struct d3d12_rtso_result *result, HRESULT hr)
{
   const char *reason = result->reason != NULL ? result->reason : "no reason";
   char subobject[64];

   if (result->subobject == NULL)
      snprintf(subobject, sizeof(subobject), "subobject (none)");
   else
      snprintf(subobject, sizeof(subobject), "subobject %u (type 0x%x)",
               result->subobject_index, (unsigned)result->subobject->Type);
   d3d12_log_once(where, reason,
                  "%s: state object %p rejected: %s, type %u, %s, return "
                  "0x%08x",
                  where, state_object, reason,
                  args != NULL ? (unsigned)args->Type : 0u, subobject,
                  (unsigned)hr);
}

/* 写一行本文件自己的拒绝（没有规则头的原因串时用）。 */
static void
rtso_log_reject_text(const char *where, const void *state_object,
                     const char *key, HRESULT hr, const char *fmt, ...)
{
   char reason[D3D12_RTSO_REASON_MAX];
   va_list ap;

   va_start(ap, fmt);
   vsnprintf(reason, sizeof(reason), fmt, ap);
   va_end(ap);
   reason[sizeof(reason) - 1] = '\0';
   d3d12_log_once(where, key,
                  "%s: state object %p rejected: %s, return 0x%08x", where,
                  state_object, reason, (unsigned)hr);
}

/* ---- 建立输入的诊断转储 ----------------------------------------------------
 *
 * 运行时交来的子对象数组与函数摘要的形态由运行时决定（命中组在不在摘要里、关联里
 * 同一子对象出现几次、管线配置交哪一版结构），单测的输入要按开发板上实际收到的写。
 * 因此拒绝与建成时各写一份建立输入：一行总述（类型、子对象个数、DDI 构建号与适配器
 * 回答的光追层级，后两者一起定管线配置读哪一版结构），每个
 * 子对象一行（序号、类型与要点字段），函数摘要的每个导出一行（未修饰名、修饰名、标志、
 * 关联子对象的序号与类型）。同一入口、同一结局（rejected 或 created）、同一状态对象
 * 类型只在进程里第一次写关键行，此后详细开关打开时写详细行、关闭时只计数
 * （d3d12_log_first_wanted）。每份表最多列 RTSO_DUMP_MAX_ITEMS 项，多出的写个数。 */

#define RTSO_DUMP_MAX_ITEMS 64u

/* 一行转储的缓冲：日志一行 1024 字节，留出前缀（时间、线程与级别）。 */
#define RTSO_DUMP_LINE_MAX 960u

/* 往 buf 末尾按格式追加；装不下时截断，buf 总以 '\0' 结尾。 */
static void
rtso_dump_append(char *buf, size_t cap, const char *fmt, ...)
{
   const size_t len = strlen(buf);
   va_list ap;

   if (len + 1 >= cap)
      return;
   va_start(ap, fmt);
   vsnprintf(buf + len, cap - len, fmt, ap);
   va_end(ap);
   buf[cap - 1] = '\0';
}

/* 追加一个带引号的宽字符名，空指针写 (none)。 */
static void
rtso_dump_name(char *buf, size_t cap, const char *label, const wchar_t *name)
{
   char text[96];

   if (name == NULL) {
      rtso_dump_append(buf, cap, "%s(none)", label);
      return;
   }
   d3d12_rtso_utf8_from_wide(name, text, sizeof(text));
   rtso_dump_append(buf, cap, "%s\"%s\"", label, text);
}

static const char *
rtso_subobject_type_text(D3D12DDI_STATE_SUBOBJECT_TYPE type)
{
   switch (type) {
   case D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG:
      return "STATE_OBJECT_CONFIG";
   case D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE:
      return "GLOBAL_ROOT_SIGNATURE";
   case D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE:
      return "LOCAL_ROOT_SIGNATURE";
   case D3D12DDI_STATE_SUBOBJECT_TYPE_NODE_MASK:
      return "NODE_MASK";
   case D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY:
      return "DXIL_LIBRARY";
   case D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION:
      return "EXISTING_COLLECTION";
   case D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG:
      return "RAYTRACING_SHADER_CONFIG";
   case D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG:
      return "RAYTRACING_PIPELINE_CONFIG";
   case D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP:
      return "HIT_GROUP";
   case D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY:
      return "SHADER_EXPORT_SUMMARY";
   default:
      return "other";
   }
}

/* 追加一份导出表（DXIL 库或已有集合的 pExports）：每项的 Name，改名时另写原名。 */
static void
rtso_dump_exports(char *buf, size_t cap, const D3D12DDI_EXPORT_DESC_0054 *exports,
                  unsigned count)
{
   unsigned i;

   if (exports == NULL)
      return;
   rtso_dump_append(buf, cap, ", exports");
   for (i = 0; i < count; i++) {
      rtso_dump_name(buf, cap, " ", exports[i].Name);
      if (exports[i].ExportToRename != NULL)
         rtso_dump_name(buf, cap, " from ", exports[i].ExportToRename);
   }
}

/* 一个子对象的要点字段。管线配置第 4 字节起的那个双字只在解析一侧也按 _0075 读时
 * 写出（读的是同一处内存），它就是拒绝行里的 Flags；按 _0054 读时不碰结构之后的
 * 内存，只注明读的是 _0054（d3d12_rtso_pipeline_config_has_flags）。 */
static void
rtso_dump_subobject_detail(char *buf, size_t cap, unsigned ddi_build,
                           unsigned rt_tier,
                           const D3D12DDI_STATE_SUBOBJECT_0054 *sub)
{
   const void *p = sub->pDesc;

   if (p == NULL) {
      rtso_dump_append(buf, cap, ", pDesc NULL");
      return;
   }
   switch (sub->Type) {
   case D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG:
      rtso_dump_append(buf, cap, ", Flags 0x%x",
                       (unsigned)((const D3D12DDI_STATE_OBJECT_CONFIG_0054 *)p)->Flags);
      break;
   case D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE:
      rtso_dump_append(
         buf, cap, ", root signature %p",
         ((const D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 *)p)->hGlobalRootSignature.pDrvPrivate);
      break;
   case D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE:
      rtso_dump_append(
         buf, cap, ", root signature %p",
         ((const D3D12DDI_LOCAL_ROOT_SIGNATURE_0054 *)p)->hLocalRootSignature.pDrvPrivate);
      break;
   case D3D12DDI_STATE_SUBOBJECT_TYPE_NODE_MASK:
      rtso_dump_append(buf, cap, ", NodeMask 0x%x",
                       ((const D3D12DDI_NODE_MASK_0054 *)p)->NodeMask);
      break;
   case D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY: {
      const D3D12DDI_DXIL_LIBRARY_DESC_0054 *lib = p;
      unsigned first = 0;

      if (lib->pDXILLibrary != NULL)
         memcpy(&first, lib->pDXILLibrary, sizeof(first));
      rtso_dump_append(buf, cap, ", first dword 0x%08x, NumExports %u", first,
                       lib->NumExports);
      rtso_dump_exports(buf, cap, lib->pExports, lib->NumExports);
      break;
   }
   case D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION: {
      const D3D12DDI_EXISTING_COLLECTION_DESC_0054 *col = p;

      rtso_dump_append(buf, cap, ", collection %p, NumExports %u",
                       col->hExistingCollection.pDrvPrivate, col->NumExports);
      rtso_dump_exports(buf, cap, col->pExports, col->NumExports);
      break;
   }
   case D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG: {
      const D3D12DDI_RAYTRACING_SHADER_CONFIG_0054 *config = p;

      rtso_dump_append(buf, cap,
                       ", MaxPayloadSizeInBytes %u, MaxAttributeSizeInBytes %u",
                       config->MaxPayloadSizeInBytes,
                       config->MaxAttributeSizeInBytes);
      break;
   }
   case D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG:
      rtso_dump_append(
         buf, cap, ", MaxTraceRecursionDepth %u",
         ((const D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0054 *)p)->MaxTraceRecursionDepth);
      if (d3d12_rtso_pipeline_config_has_flags(ddi_build, rt_tier))
         rtso_dump_append(
            buf, cap, ", dword at byte 4 (0075 Flags) 0x%08x",
            (unsigned)((const D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075 *)p)->Flags);
      else
         rtso_dump_append(buf, cap, " (read as _0054)");
      break;
   case D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP: {
      const D3D12DDI_HIT_GROUP_DESC_0054 *hit = p;

      rtso_dump_name(buf, cap, ", HitGroupExport ", hit->HitGroupExport);
      rtso_dump_append(buf, cap, ", Type %u", (unsigned)hit->Type);
      rtso_dump_name(buf, cap, ", anyhit ", hit->AnyHitShaderImport);
      rtso_dump_name(buf, cap, ", closesthit ", hit->ClosestHitShaderImport);
      rtso_dump_name(buf, cap, ", intersection ", hit->IntersectionShaderImport);
      rtso_dump_append(buf, cap, ", SummaryFlags 0x%x",
                       (unsigned)hit->SummaryFlags);
      break;
   }
   case D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY: {
      const D3D12DDI_FUNCTION_SUMMARY_0054 *summary = p;

      rtso_dump_append(buf, cap, ", NumExportedFunctions %u, OverallFlags 0x%x",
                       summary->NumExportedFunctions,
                       (unsigned)summary->OverallFlags);
      break;
   }
   default:
      break;
   }
}

/* 追加一个关联子对象：在建立参数的子对象数组里时写序号与类型，指向数组之外（例如
 * 被引用集合的子对象）时写地址与类型。 */
static void
rtso_dump_assoc(char *buf, size_t cap,
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 *args,
                const D3D12DDI_STATE_SUBOBJECT_0054 *sub)
{
   const uintptr_t base = (uintptr_t)args->pSubobjects;
   const uintptr_t at = (uintptr_t)sub;
   const uintptr_t size = sizeof(*args->pSubobjects);

   if (sub == NULL) {
      rtso_dump_append(buf, cap, " NULL");
      return;
   }
   if (base != 0 && at >= base && at < base + (uintptr_t)args->NumSubobjects * size &&
       (at - base) % size == 0) {
      rtso_dump_append(buf, cap, " %u (0x%x)", (unsigned)((at - base) / size),
                       (unsigned)sub->Type);
      return;
   }
   rtso_dump_append(buf, cap, " outside %p (0x%x)", (const void *)sub,
                    (unsigned)sub->Type);
}

static void
rtso_dump_line(int key_line, const char *line)
{
   if (key_line)
      d3d12_log("%s", line);
   else
      d3d12_log_verbose("%s", line);
}

/* 写一份建立输入。outcome 是 "rejected" 或 "created"；parent 是追加时父对象的状态
 * 对象地址（其余入口为空，首行不写父对象）。 */
static void
rtso_log_inputs(const char *where, const struct d3d12_device *dev,
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 *args,
                const void *state_object, const void *parent,
                const char *outcome)
{
   const unsigned ddi_build = dev != NULL ? dev->ddi_build : 0u;
   const unsigned rt_tier = d3d12_adapter_rt_tier();
   char key[64];
   char prefix[64];
   char line[RTSO_DUMP_LINE_MAX];
   int key_line = 0;
   unsigned count, i, j;

   if (args == NULL)
      return;
   snprintf(key, sizeof(key), "inputs %s type %u", outcome, (unsigned)args->Type);
   if (!d3d12_log_first_wanted(where, key, &key_line))
      return;

   /* 追加的首行写父对象；其余入口的 prefix 是空串。父对象先写进单独的缓冲再加进
    * 行里：snprintf 的源与目标不能重叠。 */
   if (parent != NULL)
      snprintf(prefix, sizeof(prefix), "parent %p, ", parent);
   else
      prefix[0] = '\0';
   snprintf(line, sizeof(line),
            "%s: state object %p %s input: %stype %u, %u subobject(s), DDI build "
            "%u, raytracing tier %u",
            where, state_object, outcome, prefix, (unsigned)args->Type,
            args->NumSubobjects, ddi_build, rt_tier);
   rtso_dump_line(key_line, line);
   if (args->pSubobjects == NULL)
      return;

   count = args->NumSubobjects < RTSO_DUMP_MAX_ITEMS ? args->NumSubobjects
                                                     : RTSO_DUMP_MAX_ITEMS;
   for (i = 0; i < count; i++) {
      const D3D12DDI_STATE_SUBOBJECT_0054 *sub = &args->pSubobjects[i];

      snprintf(line, sizeof(line), "%s: state object %p %s input subobject %u: "
               "type 0x%x (%s)", where, state_object, outcome, i,
               (unsigned)sub->Type, rtso_subobject_type_text(sub->Type));
      rtso_dump_subobject_detail(line, sizeof(line), ddi_build, rt_tier, sub);
      rtso_dump_line(key_line, line);
   }
   if (args->NumSubobjects > count) {
      snprintf(line, sizeof(line),
               "%s: state object %p %s input: %u more subobject(s) not written",
               where, state_object, outcome, args->NumSubobjects - count);
      rtso_dump_line(key_line, line);
   }

   for (i = 0; i < args->NumSubobjects; i++) {
      const D3D12DDI_STATE_SUBOBJECT_0054 *sub = &args->pSubobjects[i];
      const D3D12DDI_FUNCTION_SUMMARY_0054 *summary;
      unsigned nodes;

      if (sub->Type != D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY ||
          sub->pDesc == NULL)
         continue;
      summary = sub->pDesc;
      if (summary->pSummaries == NULL)
         continue;
      nodes = summary->NumExportedFunctions < RTSO_DUMP_MAX_ITEMS
                 ? summary->NumExportedFunctions
                 : RTSO_DUMP_MAX_ITEMS;
      for (j = 0; j < nodes; j++) {
         const D3D12DDI_FUNCTION_SUMMARY_NODE_0054 *node = &summary->pSummaries[j];
         unsigned k;

         snprintf(line, sizeof(line), "%s: state object %p %s input summary "
                  "export %u", where, state_object, outcome, j);
         rtso_dump_name(line, sizeof(line), " ", node->ExportNameUnmangled);
         rtso_dump_name(line, sizeof(line), " (mangled ", node->ExportNameMangled);
         rtso_dump_append(line, sizeof(line), "): Flags 0x%x, %u association(s):",
                          (unsigned)node->Flags, node->NumAssociatedSubobjects);
         for (k = 0; node->ppAssociatedSubobjects != NULL &&
                     k < node->NumAssociatedSubobjects;
              k++)
            rtso_dump_assoc(line, sizeof(line), args,
                            node->ppAssociatedSubobjects[k]);
         rtso_dump_line(key_line, line);
      }
      if (summary->NumExportedFunctions > nodes) {
         snprintf(line, sizeof(line),
                  "%s: state object %p %s input: %u more summary export(s) not "
                  "written",
                  where, state_object, outcome,
                  summary->NumExportedFunctions - nodes);
         rtso_dump_line(key_line, line);
      }
   }
}

/* 单个着色器导出是否已解析：函数摘要结点存在且不带未解析标志。 */
static bool
rtso_export_is_resolved(const struct d3d12_rtso_desc *desc, unsigned index)
{
   if (index >= desc->export_count)
      return false;
   if (desc->exports[index].node == NULL)
      return false;
   return desc->exports[index].node->Flags == D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
}

/* 单个命中组是否已解析：自身不带未解析标志，且每个填入的着色器导入都存在且已解析。 */
static bool
rtso_hit_group_is_resolved(const struct d3d12_rtso_desc *desc, unsigned index)
{
   const struct d3d12_rtso_hit_group *group;

   if (index >= desc->hit_group_count)
      return false;
   group = &desc->hit_groups[index];
   if (group->desc->SummaryFlags != D3D12DDI_EXPORT_SUMMARY_FLAG_NONE)
      return false;
   if (group->desc->AnyHitShaderImport != NULL &&
       (group->any_hit == D3D12_RTSO_NONE ||
        !rtso_export_is_resolved(desc, group->any_hit)))
      return false;
   if (group->desc->ClosestHitShaderImport != NULL &&
       (group->closest_hit == D3D12_RTSO_NONE ||
        !rtso_export_is_resolved(desc, group->closest_hit)))
      return false;
   if (group->desc->IntersectionShaderImport != NULL &&
       (group->intersection == D3D12_RTSO_NONE ||
        !rtso_export_is_resolved(desc, group->intersection)))
      return false;
   return true;
}

/* 集合是否含有未解析的内容（带 ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS 时
 * 允许出现：缺两份配置之一、摘要里有未解析的导出、命中组带未解析标志或引用了集合里
 * 没有的着色器）[参考: ext-src/DirectX-Specs/d3d/Raytracing.md:1673-1694]。 */
static bool
rtso_collection_deferred(const struct d3d12_rtso_desc *desc)
{
   const unsigned lazy_flag =
      (unsigned)
         D3D12DDI_STATE_OBJECT_FLAG_ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS;
   unsigned i;

   if (((unsigned)desc->config_flags & lazy_flag) == 0)
      return false;
   if (!desc->has_shader_config || !desc->has_pipeline_config)
      return true;
   for (i = 0; i < desc->export_count; i++) {
      if (desc->exports[i].node != NULL &&
          desc->exports[i].node->Flags != D3D12DDI_EXPORT_SUMMARY_FLAG_NONE)
         return true;
   }
   for (i = 0; i < desc->hit_group_count; i++) {
      const struct d3d12_rtso_hit_group *group = &desc->hit_groups[i];

      if (group->desc->SummaryFlags != D3D12DDI_EXPORT_SUMMARY_FLAG_NONE)
         return true;
      if ((group->desc->AnyHitShaderImport != NULL &&
           group->any_hit == D3D12_RTSO_NONE) ||
          (group->desc->ClosestHitShaderImport != NULL &&
           group->closest_hit == D3D12_RTSO_NONE) ||
          (group->desc->IntersectionShaderImport != NULL &&
           group->intersection == D3D12_RTSO_NONE))
         return true;
   }
   return false;
}

/* 延迟集合是否完全没有可立即编译的导出：缺配置，或没有任何已解析的导出与命中组时
 * 整个集合延后，不调后端建库；否则仅编译已解析的导出（部分编译），使已解析导出在
 * 集合建好后即可查询着色器标识。 */
static bool
rtso_collection_fully_deferred(const struct d3d12_rtso_desc *desc)
{
   unsigned i;

   if (!rtso_collection_deferred(desc))
      return false;
   if (!desc->has_shader_config || !desc->has_pipeline_config)
      return true;
   for (i = 0; i < desc->hit_group_count; i++) {
      if (rtso_hit_group_is_resolved(desc, i))
         return false;
   }
   for (i = 0; i < desc->export_count; i++) {
      if (rtso_export_is_resolved(desc, i))
         return false;
   }
   return true;
}

/* 集合的导出表里与 name、mangled 同名的导出的下标。先按未修饰名、再按修饰名；集合的
 * 导出项改过名时（EXISTING_COLLECTION 的导出表里 Name 是新名、ExportToRename 是库里
 * 的原名）按原名再对一次 [参考:
 * ext-src/DirectX-Specs/d3d/Raytracing.md:3489-3502]。找不到回 D3D12_RTSO_NONE。 */
static unsigned
rtso_collection_export_index(const struct d3d12_rtso_desc *collection,
                             const struct d3d12_rtso_collection *entry,
                             const wchar_t *name, const wchar_t *mangled)
{
   unsigned i;

   for (i = 0; i < collection->export_count; i++) {
      if (d3d12_rtso_wide_equal(collection->exports[i].name, name))
         return i;
   }
   for (i = 0; i < collection->export_count; i++) {
      if (d3d12_rtso_wide_equal(collection->exports[i].mangled, mangled))
         return i;
   }
   if (entry == NULL || entry->exports == NULL)
      return D3D12_RTSO_NONE;
   for (i = 0; i < entry->export_count; i++) {
      const wchar_t *rename = entry->exports[i].ExportToRename;
      unsigned j;

      if (rename == NULL ||
          !d3d12_rtso_wide_equal(entry->exports[i].Name, name))
         continue;
      for (j = 0; j < collection->export_count; j++) {
         if (d3d12_rtso_wide_equal(collection->exports[j].name, rename))
            return j;
      }
   }
   return D3D12_RTSO_NONE;
}

/* 集合自己的命中组里与 name 同名的那个的下标；不是集合的命中组时回
 * D3D12_RTSO_NONE。 */
static unsigned
rtso_collection_hit_group(const struct d3d12_rtso_desc *collection,
                          const wchar_t *name)
{
   unsigned i;

   for (i = 0; i < collection->hit_group_count; i++) {
      if (d3d12_rtso_wide_equal(collection->hit_groups[i].desc->HitGroupExport,
                                name))
         return i;
   }
   return D3D12_RTSO_NONE;
}

/* 集合的导出在集合里有没有定义：函数摘要里的每个结点要么是集合自己的命中组，要么由
 * 集合的某一份 DXIL 库交出（库的导出表列了它，或库整份交出）。找不到时把那个导出名
 * 写进 buf 并回真。这样的导出只能由引用集合的状态对象补上定义。 */
static bool
rtso_collection_missing_export(const struct d3d12_rtso_desc *desc, char *buf,
                               unsigned cap)
{
   const D3D12DDI_FUNCTION_SUMMARY_0054 *summary = desc->summary;
   unsigned i, j, k;

   if (summary == NULL || summary->pSummaries == NULL)
      return false;
   for (i = 0; i < summary->NumExportedFunctions; i++) {
      const D3D12DDI_FUNCTION_SUMMARY_NODE_0054 *node =
         &summary->pSummaries[i];
      bool covered = false;

      if (d3d12_rtso_is_hit_group_export(desc, node->ExportNameUnmangled))
         continue;
      if (node->ExportNameUnmangled == NULL)
         continue;
      for (j = 0; j < desc->library_count && !covered; j++) {
         const struct d3d12_rtso_library *library = &desc->libraries[j];

         if (library->exports == NULL || library->export_count == 0) {
            covered = true;
            break;
         }
         for (k = 0; k < library->export_count; k++) {
            const wchar_t *name = library->exports[k].Name;
            const wchar_t *rename = d3d12_rtso_library_name(&library->exports[k]);

            if (d3d12_rtso_wide_equal(name, node->ExportNameUnmangled) ||
                d3d12_rtso_wide_equal(name, node->ExportNameMangled) ||
                d3d12_rtso_wide_equal(rename, node->ExportNameUnmangled) ||
                d3d12_rtso_wide_equal(rename, node->ExportNameMangled)) {
               covered = true;
               break;
            }
         }
      }
      if (covered)
         continue;
      {
         char name[96];

         d3d12_rtso_utf8_from_wide(node->ExportNameUnmangled, name,
                                   sizeof(name));
         snprintf(buf, cap,
                  "export \"%s\" is not defined by any DXIL library of the "
                  "collection",
                  name);
      }
      return true;
   }
   return false;
}

/* 在本状态对象引用的全部集合里按名找这个导出：未修饰名、修饰名，以及集合导出项的
 * 改名都对一遍。命中两个集合时按同一个导出处理、只取一次；两份码流不同时写原因拒绝。
 * 回 1 表示找到（写出集合在 refs 里的下标与它在集合导出表里的下标），0 表示哪个集合
 * 都没有，-1 表示找到两处但码流不同（原因已写）。 */
static int
rtso_find_collection_export(const char *where, const void *state_object,
                            struct rt_build *build,
                            const struct d3d12_rtso_export *entry,
                            unsigned *out_ref, unsigned *out_index)
{
   unsigned found_ref = D3D12_RTSO_NONE;
   unsigned found_index = D3D12_RTSO_NONE;
   const unsigned char *blob = NULL;
   unsigned size = 0;
   unsigned i;

   for (i = 0; i < build->ref_count; i++) {
      const struct d3d12_rtso_desc *collection = build->refs[i].object->desc;
      const struct d3d12_rtso_library *library;
      const unsigned index = rtso_collection_export_index(
         collection, build->refs[i].entry, entry->name, entry->mangled);

      if (index == D3D12_RTSO_NONE)
         continue;
      if (collection->exports[index].library == D3D12_RTSO_NONE) {
         /* 集合自己的命中组名：没有码流，谁是第一个都算找到了。 */
         if (found_ref == D3D12_RTSO_NONE) {
            found_ref = i;
            found_index = index;
         }
         continue;
      }
      library = &collection->libraries[collection->exports[index].library];
      if (found_ref == D3D12_RTSO_NONE) {
         found_ref = i;
         found_index = index;
         blob = library->blob;
         size = library->size;
         continue;
      }
      if (library->blob == blob && library->size == size)
         continue;
      {
         char name[96];

         d3d12_rtso_utf8_from_wide(entry->name, name, sizeof(name));
         rtso_log_reject_text(
            where, state_object, "same export with two code streams",
            E_INVALIDARG,
            "export \"%s\" is surfaced by existing collection subobject %u and "
            "by existing collection subobject %u with different DXIL code; one "
            "name has to mean the same export",
            name, build->refs[found_ref].entry->subobject_index,
            build->refs[i].entry->subobject_index);
      }
      return -1;
   }
   if (found_ref == D3D12_RTSO_NONE)
      return 0;
   *out_ref = found_ref;
   *out_index = found_index;
   return 1;
}

/* 子对象是不是某个被引用集合自己的配置之一。 */
static bool
rtso_is_collection_config(const struct rt_build *build,
                          const D3D12DDI_STATE_SUBOBJECT_0054 *sub)
{
   unsigned i;

   for (i = 0; i < build->ref_count; i++) {
      const struct d3d12_rtso_desc *collection = build->refs[i].object->desc;

      if (collection == NULL)
         continue;
      if (collection->shader_config.subobject == sub ||
          collection->pipeline_config.subobject == sub)
         return true;
   }
   return false;
}

/* 把一个根签名子对象追加进整理结果的两张表之一；表里已有同一个子对象时回它的
 * 下标。追加的项来自被并入的集合，subobject_index 保留集合里的序号（只出现在原因
 * 串里）。表满时写原因并回 D3D12_RTSO_NONE。 */
static unsigned
rtso_merge_root_signature(const char *where, const void *state_object,
                          struct d3d12_rtso_desc *desc, bool global,
                          const struct d3d12_rtso_root_signature *source,
                          unsigned collection_subobject_index)
{
   unsigned *count = global ? &desc->global_root_signature_count
                            : &desc->local_root_signature_count;
   struct d3d12_rtso_root_signature *table =
      global ? desc->global_root_signatures : desc->local_root_signatures;
   const unsigned existing =
      d3d12_rtso_find_root_signature(table, *count, source->subobject);

   if (existing != D3D12_RTSO_NONE)
      return existing;
   if (*count >= D3D12_RTSO_MAX_ROOT_SIGNATURES) {
      rtso_log_reject_text(
         where, state_object, "too many root signatures", E_INVALIDARG,
         "the %s root signatures of the state object plus those of existing "
         "collection subobject %u reach %u, which is the limit",
         global ? "global" : "local", collection_subobject_index, *count + 1);
      return D3D12_RTSO_NONE;
   }
   table[*count] = *source;
   return (*count)++;
}

/* 让关联里指向集合配置子对象的指针指回本状态对象的那一份：两个配置对整个状态对象
 * 一致，值也相同时规则头认它 [参考:
 * ext-src/DirectX-Specs/d3d/Raytracing.md:1925-1927]。值不同时原样留着，由规则头按
 * 不一致拒绝。运行时交来的结点与关联数组只读，这里复制一份再改。 */
static bool
rtso_merge_summary(const char *where, const void *state_object,
                   struct d3d12_rtso_desc *desc, struct rt_build *build)
{
   const D3D12DDI_FUNCTION_SUMMARY_0054 *summary = desc->summary;
   const D3D12DDI_STATE_SUBOBJECT_0054 *shader_config =
      desc->shader_config.subobject;
   const D3D12DDI_STATE_SUBOBJECT_0054 *pipeline_config =
      desc->pipeline_config.subobject;
   unsigned node_count, assoc_total = 0;
   unsigned char *block;
   const D3D12DDI_STATE_SUBOBJECT_0054 **assoc;
   SIZE_T bytes;
   unsigned i;

   if (summary == NULL || summary->NumExportedFunctions == 0 ||
       summary->pSummaries == NULL)
      return true;
   node_count = summary->NumExportedFunctions;
   for (i = 0; i < node_count; i++)
      assoc_total += summary->pSummaries[i].NumAssociatedSubobjects;
   if (assoc_total == 0)
      return true;

   bytes = (SIZE_T)node_count * sizeof(*build->nodes) +
           (SIZE_T)assoc_total * sizeof(*build->node_assoc);
   block = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes);
   if (block == NULL) {
      d3d12_log_once(where, "out of memory",
                     "%s: %llu bytes for the association table of %u export "
                     "node(s) could not be allocated, state object %p, return "
                     "E_OUTOFMEMORY (0x8007000e)",
                     where, (unsigned long long)bytes, node_count,
                     state_object);
      return false;
   }
   build->nodes = (D3D12DDI_FUNCTION_SUMMARY_NODE_0054 *)block;
   build->node_assoc =
      (const D3D12DDI_STATE_SUBOBJECT_0054 **)(block +
                                               (SIZE_T)node_count *
                                                  sizeof(*build->nodes));
   assoc = build->node_assoc;
   for (i = 0; i < node_count; i++) {
      const D3D12DDI_FUNCTION_SUMMARY_NODE_0054 *node =
         &summary->pSummaries[i];
      unsigned j;

      build->nodes[i] = *node;
      build->nodes[i].ppAssociatedSubobjects = assoc;
      for (j = 0; j < node->NumAssociatedSubobjects; j++) {
         const D3D12DDI_STATE_SUBOBJECT_0054 *sub =
            node->ppAssociatedSubobjects[j];

         if (sub != NULL && sub != shader_config && shader_config != NULL &&
             sub->Type ==
                D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG &&
             rtso_is_collection_config(build, sub) &&
             ((const D3D12DDI_RAYTRACING_SHADER_CONFIG_0054 *)sub->pDesc)
                   ->MaxPayloadSizeInBytes == desc->shader_config.payload_size &&
             ((const D3D12DDI_RAYTRACING_SHADER_CONFIG_0054 *)sub->pDesc)
                   ->MaxAttributeSizeInBytes ==
                desc->shader_config.attribute_size) {
            sub = shader_config;
         } else if (sub != NULL && sub != pipeline_config &&
                    pipeline_config != NULL &&
                    sub->Type ==
                       D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG &&
                    rtso_is_collection_config(build, sub) &&
                    ((const D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0054 *)sub->pDesc)
                          ->MaxTraceRecursionDepth ==
                       desc->pipeline_config.max_trace_recursion_depth) {
            sub = pipeline_config;
         }
         assoc[j] = sub;
      }
      assoc += node->NumAssociatedSubobjects;
   }
   build->summary = *summary;
   build->summary.pSummaries = build->nodes;
   build->original_summary = summary;
   desc->summary = &build->summary;
   return true;
}

/* 被引用集合的两个配置并进本状态对象：本状态对象自己没有时取第一个带着它的集合的那
 * 一份（只由集合组成的光追管线没有自己的配置，配置随集合带进来），有时按取值比，
 * 不同时写原因拒绝。规范要求光追管线只有一份着色器配置与一份管线配置；出现多份时
 * （例如每个集合各带一份，以便驱动分别编译），合入管线时取值必须相同
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:3595-3598, 3620-3623]。 */
static HRESULT
rtso_merge_configs(const char *where, const void *state_object,
                   struct d3d12_rtso_desc *desc,
                   const struct d3d12_rtso_desc *collection,
                   unsigned collection_subobject_index)
{
   if (collection->has_shader_config) {
      const struct d3d12_rtso_shader_config *theirs = &collection->shader_config;

      if (!desc->has_shader_config) {
         desc->has_shader_config = true;
         desc->shader_config = *theirs;
      } else if (theirs->payload_size != desc->shader_config.payload_size ||
                 theirs->attribute_size != desc->shader_config.attribute_size) {
         rtso_log_reject_text(
            where, state_object, "collection shader config mismatch",
            E_INVALIDARG,
            "existing collection subobject %u has a shader config (max payload "
            "%u, max attribute %u) that differs from the state object's (max "
            "payload %u, max attribute %u); the shader configs of a raytracing "
            "pipeline have to match",
            collection_subobject_index, theirs->payload_size,
            theirs->attribute_size, desc->shader_config.payload_size,
            desc->shader_config.attribute_size);
         return E_INVALIDARG;
      }
   }
   if (collection->has_pipeline_config) {
      const struct d3d12_rtso_pipeline_config *theirs =
         &collection->pipeline_config;

      if (!desc->has_pipeline_config) {
         desc->has_pipeline_config = true;
         desc->pipeline_config = *theirs;
      } else if (theirs->max_trace_recursion_depth !=
                 desc->pipeline_config.max_trace_recursion_depth) {
         rtso_log_reject_text(
            where, state_object, "collection pipeline config mismatch",
            E_INVALIDARG,
            "existing collection subobject %u has a pipeline config "
            "(MaxTraceRecursionDepth %u) that differs from the state object's "
            "(MaxTraceRecursionDepth %u); the pipeline configs of a raytracing "
            "pipeline have to match",
            collection_subobject_index, theirs->max_trace_recursion_depth,
            desc->pipeline_config.max_trace_recursion_depth);
         return E_INVALIDARG;
      } else if (theirs->has_flags && desc->pipeline_config.has_flags &&
                 theirs->flags != desc->pipeline_config.flags) {
         /* 两个跳过图元的标志同样要一致：集合按自己的标志编译，管线按另一份标志
          * 建会让集合里已编译的遍历与管线的行为不符。按 _0054 读的一方没有
          * Flags（has_flags 为假），不比。 */
         rtso_log_reject_text(
            where, state_object, "collection pipeline flags mismatch",
            E_INVALIDARG,
            "existing collection subobject %u has a pipeline config with "
            "Flags 0x%x that differs from the state object's (Flags 0x%x); the "
            "pipeline configs of a raytracing pipeline have to match",
            collection_subobject_index, theirs->flags,
            desc->pipeline_config.flags);
         return E_INVALIDARG;
      }
   }
   return S_OK;
}

/* 把被引用集合的子对象并入整理结果（延迟编译的集合与链接进来的集合都要，前者的导出
 * 由本状态对象翻译，后者的关联也要能解析）：两张根签名表
 * 追加集合的根签名——集合的导出在函数摘要里关联的是集合自己的子对象，翻译也要按集合
 * 的根签名映射资源与着色器记录的布局；两个配置按 rtso_merge_configs 并入；函数摘要
 * 的关联里指向集合配置子对象的指针换回本状态对象的那一份。 */
static HRESULT
rtso_merge_subobjects(const char *where, const void *state_object,
                      struct d3d12_rtso_desc *desc, struct rt_build *build)
{
   unsigned i;

   for (i = 0; i < build->ref_count; i++) {
      const struct d3d12_rt_state_object *object = build->refs[i].object;
      const struct d3d12_rtso_desc *collection = object->desc;
      const unsigned subobject_index = build->refs[i].entry->subobject_index;
      unsigned j;
      HRESULT hr;

      hr = rtso_merge_configs(where, state_object, desc, collection,
                              subobject_index);
      if (hr != S_OK)
         return hr;

      for (j = 0; j < collection->global_root_signature_count; j++) {
         if (rtso_merge_root_signature(where, state_object, desc, true,
                                       &collection->global_root_signatures[j],
                                       subobject_index) == D3D12_RTSO_NONE)
            return E_INVALIDARG;
      }
      for (j = 0; j < collection->local_root_signature_count; j++) {
         if (rtso_merge_root_signature(where, state_object, desc, false,
                                       &collection->local_root_signatures[j],
                                       subobject_index) == D3D12_RTSO_NONE)
            return E_INVALIDARG;
      }
   }

   if (build->ref_count == 0)
      return S_OK;
   if (!rtso_merge_summary(where, state_object, desc, build))
      return E_OUTOFMEMORY;
   return S_OK;
}

/* 把一个集合导出追加进本状态对象的导出表（collection 记集合下标）；名字已在表里时
 * 不追加。表满时写原因并回 E_INVALIDARG。 */
static HRESULT
rtso_add_collection_export(const char *where,
                           const D3D12DDIARG_CREATE_STATE_OBJECT_0054 *args,
                           const void *state_object, struct d3d12_rtso_desc *desc,
                           unsigned collection_index, const wchar_t *name,
                           const wchar_t *mangled)
{
   const struct d3d12_rtso_collection *entry =
      &desc->collections[collection_index];
   struct d3d12_rtso_result result;
   unsigned index;

   if (d3d12_rtso_find_export(desc, name) != D3D12_RTSO_NONE)
      return S_OK;
   memset(&result, 0, sizeof(result));
   index = d3d12_rtso_append_export(desc, name, mangled, entry->subobject,
                                    entry->subobject_index, &result);
   if (index == D3D12_RTSO_NONE) {
      const HRESULT hr = rtso_hr(result.code);

      rtso_log_reject(where, args, state_object, &result, hr);
      return hr;
   }
   desc->exports[index].collection = collection_index;
   return S_OK;
}

/* 被引用集合交出的导出里，本状态对象的导出表还没有的逐个追加。集合的导出按
 * EXISTING_COLLECTION 的导出表交出，表为空时全部交出（「If 0, all of the
 * collection's exports get exported.」[参考:
 * ext-src/DirectX-Specs/d3d/Raytracing.md:3535]），改名时 Name 是新名、
 * ExportToRename 是集合里的原名 [参考: 同上:3489-3502]。函数摘要只列着色器导出，
 * 不列命中组 [参考: 同上:9605-9607]，集合的命中组因此只能从这里进导出表（集合自己的
 * 导出表在建集合时已经补上了它的命中组）；集合的 DXIL 导出是否逐个出现在本状态对象
 * 的摘要里没有查到参考 [推断: 出现]，没有出现的同样从这里补。导出表里没有的名字按
 * 不合格拒绝，原因写出集合子对象与名字。 */
static HRESULT
rtso_add_collection_exports(const char *where,
                            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 *args,
                            const void *state_object, struct d3d12_rtso_desc *desc,
                            const struct rt_build *build)
{
   unsigned i, k;

   for (i = 0; i < build->ref_count; i++) {
      const struct d3d12_rtso_collection *entry = build->refs[i].entry;
      const struct d3d12_rtso_desc *collection = build->refs[i].object->desc;
      const unsigned collection_index = (unsigned)(entry - desc->collections);

      if (entry->export_count == 0 || entry->exports == NULL) {
         for (k = 0; k < collection->export_count; k++) {
            const HRESULT hr = rtso_add_collection_export(
               where, args, state_object, desc, collection_index,
               collection->exports[k].name, collection->exports[k].mangled);

            if (hr != S_OK)
               return hr;
         }
         continue;
      }
      for (k = 0; k < entry->export_count; k++) {
         const D3D12DDI_EXPORT_DESC_0054 *export = &entry->exports[k];
         const wchar_t *source = d3d12_rtso_library_name(export);
         unsigned found = D3D12_RTSO_NONE;
         unsigned j;
         HRESULT hr;

         if (export->Name == NULL) {
            rtso_log_reject_text(
               where, state_object, "collection export without a name",
               E_INVALIDARG,
               "export %u of existing collection subobject %u has a NULL Name", k,
               entry->subobject_index);
            return E_INVALIDARG;
         }
         for (j = 0; j < collection->export_count; j++) {
            if (d3d12_rtso_wide_equal(collection->exports[j].name, source) ||
                d3d12_rtso_wide_equal(collection->exports[j].mangled, source)) {
               found = j;
               break;
            }
         }
         if (found == D3D12_RTSO_NONE) {
            char name[96];

            d3d12_rtso_utf8_from_wide(source, name, sizeof(name));
            rtso_log_reject_text(
               where, state_object, "collection export not in the collection",
               E_INVALIDARG,
               "existing collection subobject %u exports \"%s\" (export %u of its "
               "export table), which is not an export of that collection",
               entry->subobject_index, name, k);
            return E_INVALIDARG;
         }
         hr = rtso_add_collection_export(where, args, state_object, desc,
                                         collection_index, export->Name,
                                         collection->exports[found].mangled);
         if (hr != S_OK)
            return hr;
      }
   }
   return S_OK;
}

/* 集合导出在本状态对象里没有关联根签名时，从集合自己的那一项继承：集合里的关联对
 * 它的导出同样有效 [参考:
 * ext-src/vkd3d-proton/libs/vkd3d/raytracing_pipeline.c:966-988]。 */
static HRESULT
rtso_inherit_root_signatures(const char *where, const void *state_object,
                             struct d3d12_rtso_desc *desc,
                             struct rt_build *build)
{
   unsigned i;

   for (i = 0; i < desc->export_count; i++) {
      struct d3d12_rtso_export *entry = &desc->exports[i];
      const struct rt_collection_ref *ref;
      const struct d3d12_rtso_desc *collection;
      const struct d3d12_rtso_export *source;
      unsigned ref_index, index;

      if (entry->collection == D3D12_RTSO_NONE)
         continue;
      {
         const int found = rtso_find_collection_export(
            where, state_object, build, entry, &ref_index, &index);

         if (found < 0)
            return E_INVALIDARG;
         if (found == 0)
            continue; /* 分类那一处写原因 */
      }
      ref = &build->refs[ref_index];
      collection = ref->object->desc;
      source = &collection->exports[index];
      if (entry->global_root_signature == D3D12_RTSO_NONE &&
          source->global_root_signature != D3D12_RTSO_NONE) {
         const unsigned merged = rtso_merge_root_signature(
            where, state_object, desc, true,
            &collection->global_root_signatures[source->global_root_signature],
            ref->entry->subobject_index);

         if (merged == D3D12_RTSO_NONE)
            return E_INVALIDARG;
         entry->global_root_signature = merged;
      }
      if (entry->local_root_signature == D3D12_RTSO_NONE &&
          source->local_root_signature != D3D12_RTSO_NONE) {
         const unsigned merged = rtso_merge_root_signature(
            where, state_object, desc, false,
            &collection->local_root_signatures[source->local_root_signature],
            ref->entry->subobject_index);

         if (merged == D3D12_RTSO_NONE)
            return E_INVALIDARG;
         entry->local_root_signature = merged;
      }
   }
   return S_OK;
}

/* 一段 SPIR-V 翻译失败时的原因行：导出名、修饰名、来源（本状态对象的 DXIL 库或并入
 * 的集合）、阶段与翻译库写出的原因。原因串按内容去重。 */
static void
rtso_log_translate_failure(const char *where, const void *state_object,
                           const struct d3d12_rtso_export *entry,
                           const char *reason, const char *mangled,
                           unsigned library_subobject_index,
                           unsigned collection_subobject_index)
{
   char name[96];
   char owner[64];

   d3d12_rtso_utf8_from_wide(entry->name, name, sizeof(name));
   if (collection_subobject_index != D3D12_RTSO_NO_SUBOBJECT) {
      snprintf(owner, sizeof(owner), "existing collection subobject %u",
               collection_subobject_index);
   } else {
      snprintf(owner, sizeof(owner), "DXIL library subobject %u",
               library_subobject_index);
   }
   d3d12_log_once(where, reason != NULL ? reason : "no reason",
                  "%s: state object %p rejected: export \"%s\" (mangled \"%s\", "
                  "stage %s) of %s could not be translated: %s, return E_FAIL "
                  "(0x80004005)",
                  where, state_object, name, mangled != NULL ? mangled : "(null)",
                  d3d12_rtso_stage_text(entry->stage), owner,
                  reason != NULL ? reason : "no reason");
}

/* 取一个导出要用的全局根签名：导出关联的那一个；没有关联时是空根签名（NULL），
 * 翻译库按没有根参数处理。 */
static const struct d3d12_root_signature *
rtso_global_root_signature(const struct d3d12_rtso_desc *desc, unsigned index)
{
   const unsigned rs = desc->exports[index].global_root_signature;

   if (rs == D3D12_RTSO_NONE)
      return NULL;
   return (const struct d3d12_root_signature *)
      desc->global_root_signatures[rs].handle.pDrvPrivate;
}

/* 取一个导出关联的局部根签名；没有关联时为空。 */
static const struct d3d12_root_signature *
rtso_local_root_signature(const struct d3d12_rtso_desc *desc, unsigned index)
{
   const unsigned rs = desc->exports[index].local_root_signature;

   if (rs == D3D12_RTSO_NONE)
      return NULL;
   return (const struct d3d12_root_signature *)
      desc->local_root_signatures[rs].handle.pDrvPrivate;
}

/* 一个导出关联的局部根签名在合并的静态采样器表里的块起点：那个根签名的第 0 个
 * 静态采样器落在第 3 套的这个绑定号上。没有关联局部根签名时回 0（这时局部那一趟
 * 映射不发生）。起点由 rtso_check_static_samplers 按子对象次序算出。 */
static unsigned
rtso_local_sampler_base(const struct d3d12_rtso_desc *desc,
                        const struct rt_build *build, unsigned index)
{
   const unsigned rs = desc->exports[index].local_root_signature;

   if (rs == D3D12_RTSO_NONE || rs >= D3D12_RTSO_MAX_ROOT_SIGNATURES)
      return 0;
   return build->local_sampler_base[rs];
}

/* 一个导出是不是某个命中组的导出（它的名字由 HIT_GROUP 子对象定义，不是 DXIL
 * 函数）：回那个命中组在表里的下标，不是命中组时回 D3D12_RTSO_NONE。 */
static unsigned
rtso_hit_group_of_export(const struct d3d12_rtso_desc *desc, unsigned index)
{
   unsigned i;

   for (i = 0; i < desc->hit_group_count; i++) {
      if (desc->hit_groups[i].export_index == index)
         return i;
   }
   return D3D12_RTSO_NONE;
}

static uint64_t
rtso_max_u64(uint64_t a, uint64_t b)
{
   return a > b ? a : b;
}

/* 缺省管线栈大小：按导出表算出各阶段栈大小的最大值，再按规范的公式合成
 * （公式本身在 d3d12_rtso_rules.h 的 d3d12_rtso_default_stack_size 里，单测按规范的
 * 算例逐个核对）[参考: ext-src/DirectX-Specs/d3d/Raytracing.md:2650-2708]。
 *
 * 命中组的三个位置取自命中组导出的那一份，单独的命中着色器没有组、不参与；由链接进来
 * 的集合库提供的导出同样参与，它们的栈大小同样在本对象最终管线上按组号量出。 */
static uint64_t
rtso_default_stack_size(const struct d3d12_rt_state_object *so,
                        unsigned max_trace_recursion_depth)
{
   uint64_t rgs = 0, miss = 0, callable = 0;
   uint64_t chs = 0, ahs = 0, isec = 0;
   unsigned i;

   for (i = 0; i < so->export_count; i++) {
      const struct d3d12_rt_export *entry = &so->exports[i];

      if (!entry->has_group)
         continue;
      switch (entry->stage) {
      case D3D12_RTSO_STAGE_RAYGEN:
         rgs = rtso_max_u64(rgs, entry->stack_size[D3D12_RT_GROUP_SHADER_GENERAL]);
         break;
      case D3D12_RTSO_STAGE_MISS:
         miss = rtso_max_u64(miss,
                             entry->stack_size[D3D12_RT_GROUP_SHADER_GENERAL]);
         break;
      case D3D12_RTSO_STAGE_CALLABLE:
         callable = rtso_max_u64(
            callable, entry->stack_size[D3D12_RT_GROUP_SHADER_GENERAL]);
         break;
      default:
         /* 命中组的导出：三个位置各一项。 */
         chs = rtso_max_u64(
            chs, entry->stack_size[D3D12_RT_GROUP_SHADER_CLOSEST_HIT]);
         ahs = rtso_max_u64(ahs, entry->stack_size[D3D12_RT_GROUP_SHADER_ANY_HIT]);
         isec = rtso_max_u64(
            isec, entry->stack_size[D3D12_RT_GROUP_SHADER_INTERSECTION]);
         break;
      }
   }

   return d3d12_rtso_default_stack_size(
      rgs, miss, callable, chs, ahs, isec, max_trace_recursion_depth);
}

/* ---- 建立与判断共用的各步 ------------------------------------------------- */

/* 取集合子对象对应的集合对象。缺字段就写原因并回 NULL。 */
static const struct d3d12_rt_state_object *
rtso_collection_object(const char *where, const void *state_object,
                       const struct d3d12_rtso_collection *entry)
{
   const struct d3d12_rt_state_object *object = entry->handle.pDrvPrivate;

   if (object == NULL) {
      rtso_log_reject_text(
         where, state_object, "null existing collection", E_INVALIDARG,
         "existing collection subobject %u has a NULL hExistingCollection",
         entry->subobject_index);
      return NULL;
   }
   if (object->magic != D3D12_RT_STATE_OBJECT_MAGIC) {
      rtso_log_reject_text(
         where, state_object, "existing collection not created", E_INVALIDARG,
         "existing collection subobject %u has hExistingCollection %p, which has "
         "no created marker (magic 0x%08x); the collection has to be created "
         "first",
         entry->subobject_index, (const void *)object, object->magic);
      return NULL;
   }
   if (object->type != D3D12DDI_STATE_OBJECT_TYPE_COLLECTION) {
      rtso_log_reject_text(
         where, state_object, "existing collection of another type",
         E_INVALIDARG,
         "existing collection subobject %u has a state object of type %u; a "
         "raytracing pipeline can only link a collection (type %u)",
         entry->subobject_index, (unsigned)object->type,
         (unsigned)D3D12DDI_STATE_OBJECT_TYPE_COLLECTION);
      return NULL;
   }
   if (object->desc == NULL) {
      rtso_log_reject_text(
         where, state_object, "existing collection without subobjects",
         E_INVALIDARG,
         "existing collection subobject %u has a state object %p whose "
         "subobjects are not kept",
         entry->subobject_index, (const void *)object);
      return NULL;
   }
   return object;
}

/* 收集合子对象、核对它们的状态对象，并定下哪些集合并入本次翻译。 */
static HRESULT
rtso_resolve_collections(const char *where, const void *state_object,
                         struct d3d12_rtso_desc *desc, struct rt_build *build)
{
   unsigned i;

   build->ref_count = 0;
   build->merged_count = 0;
   for (i = 0; i < desc->collection_count; i++) {
      const struct d3d12_rt_state_object *object =
         rtso_collection_object(where, state_object, &desc->collections[i]);

      if (object == NULL)
         return E_INVALIDARG;
      build->refs[i].entry = &desc->collections[i];
      build->refs[i].object = object;
      /* 已编译的集合按库链接；延迟编译的集合并入本次翻译（设计第 6 条）。 */
      build->refs[i].merged = !object->compiled;
      if (build->refs[i].merged)
         build->merged_count++;
      build->ref_count = i + 1;
   }
   return S_OK;
}

/* 一个根签名里静态采样器的份数。 */
static unsigned
rtso_sampler_count(const struct d3d12_root_signature *rs)
{
   struct d3d12_root_signature_layout layout;

   if (rs == NULL)
      return 0;
   d3d12_root_signature_get_layout(rs, &layout);
   return layout.num_static_samplers;
}

/* 第 index 个全局或局部根签名子对象的对象。句柄为空时返回空（句柄非空由建立前的
 * 判断另行核对）。 */
static const struct d3d12_root_signature *
rtso_root_signature_at(const struct d3d12_rtso_desc *desc, unsigned index,
                       bool global)
{
   const struct d3d12_rtso_root_signature *entry =
      global ? &desc->global_root_signatures[index]
             : &desc->local_root_signatures[index];

   return (const struct d3d12_root_signature *)entry->handle.pDrvPrivate;
}

/* 合并第 3 套的校验、块起点与总数。合并表以全局根签名的采样器开头、各局部根签名
 * 子对象的块按子对象次序接在后面（块内按声明次序），因为着色器取的绑定号是采样器
 * 在它自己那份根签名里的序号 [参考:
 * ext-src/vkd3d-proton/libs/vkd3d/raytracing_pipeline.c:1747-1793 的追加做法]。
 * 三处拒绝都出自同一件事：第 3 套只有一套采样器，同时服务全局与各局部根签名。
 * - 全局根签名不止一个而它们的静态采样器表按位置对不上：一套表表达不了两种序号，
 *   回 E_NOTIMPL，原因写出两个子对象、第几项、空间与寄存器；
 * - 两个局部根签名在同一个空间与寄存器上定义了不同的采样器：规范要求这类采样器定
 *   义相同 [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:974-983]，回
 *   E_INVALIDARG；
 * - 合并后的总数超过静态采样器上限：规范要求局部与全局的采样器总数落在上限内
 *   [参考: 同上第 981～983 行]，回 E_INVALIDARG。
 *
 * 链接进来的已编译集合带局部静态采样器不算拒绝：它的着色器按集合建库时那一套取绑定，
 * 因此按块起点决定链接还是并入——它的每份带采样器的局部根签名在本次合并表里的起点
 * 与集合建库时相同，就照常按库链接（绑定号已在同一套上）；起点被挪动（本对象自己的
 * 局部根签名排在前面，或另一个集合先占了块），就把这个集合改为并入本次翻译，用新起
 * 点重译它的导出。集合建库时的块起点记在 d3d12_rt_state_object.local_sampler_bases。
 * 这里只数个数与比描述，不分配表；编码按这里算出的同一次序逐个取描述。
 *
 * 追加（parent 不为空）时父对象合并后的表原样在前：追加部分的全局根签名若有静态采样
 * 器，要与父对象表开头的全局那一段按位置逐项相同（一套表表达不了两种全局序号），不同
 * 时按第三阶段全局根签名对不上的规则回 E_NOTIMPL；追加部分的局部块接在父对象表的末尾，
 * 起点从父对象的份数算起。上限按合并后的总数算。 */
static HRESULT
rtso_check_static_samplers(const char *where, const void *state_object,
                           const struct d3d12_rtso_desc *desc,
                           struct rt_build *build,
                           const struct d3d12_rt_state_object *parent)
{
   const struct d3d12_root_signature *first_global = NULL;
   /* 合并表里局部块之前有几项：其它情形是本对象全局根签名的那几项（下面那一趟数完
    * 才知道），追加时是父对象那张整表（它含父对象的全局与局部块）。 */
   unsigned base;
   unsigned own_local_total = 0;
   bool need_merged_set;
   unsigned i, j, p, q;

   build->global_sampler_count = 0;
   build->global_samplers_mixed = false;
   build->local_sampler_total = 0;

   for (i = 0; i < desc->local_root_signature_count; i++)
      own_local_total +=
         rtso_sampler_count(rtso_root_signature_at(desc, i, false));
   need_merged_set =
      own_local_total != 0 ||
      (parent != NULL &&
       parent->static_sampler_count > parent->static_global_count);

   if (need_merged_set && parent != NULL && parent->static_global_mixed) {
      rtso_log_reject_text(
         where, state_object, "added local static samplers on mixed globals",
         E_NOTIMPL,
         "the portion being added defines local static sampler(s), while the "
         "parent state object %p has global root signatures with differing "
         "static samplers; one static sampler set cannot express differing "
         "global sampler tables together with local static samplers",
         (const void *)parent);
      return E_NOTIMPL;
   }

   for (i = 0; i < desc->global_root_signature_count; i++) {
      const struct d3d12_root_signature *rs =
         rtso_root_signature_at(desc, i, true);
      const unsigned count = rtso_sampler_count(rs);

      if (first_global == NULL) {
         first_global = rs;
         build->global_sampler_count = count;
         continue;
      }
      if (count != build->global_sampler_count) {
         if (!need_merged_set) {
            build->global_samplers_mixed = true;
            continue;
         }
         rtso_log_reject_text(
            where, state_object, "global static samplers differ", E_NOTIMPL,
            "global root signature subobject %u defines %u static sampler(s) "
            "while subobject %u defines %u; one sampler set serves every shader "
            "of the state object and a shader's binding is the sampler's index "
            "in its own root signature, so every global root signature must "
            "list the same static samplers",
            desc->global_root_signatures[i].subobject_index, count,
            desc->global_root_signatures[0].subobject_index,
            build->global_sampler_count);
         return E_NOTIMPL;
      }
      for (j = 0; j < count; j++) {
         const D3D12DDI_STATIC_SAMPLER_0100 *a =
            d3d12_root_signature_static_sampler(first_global, j);
         const D3D12DDI_STATIC_SAMPLER_0100 *b =
            d3d12_root_signature_static_sampler(rs, j);

         if (d3d12_root_signature_static_sampler_same(a, b))
            continue;
         if (!need_merged_set) {
            build->global_samplers_mixed = true;
            break;
         }
         rtso_log_reject_text(
            where, state_object, "global static samplers differ", E_NOTIMPL,
            "global root signature subobject %u static sampler[%u] (space %u, "
            "register %u) does not match static sampler[%u] of subobject %u "
            "(space %u, register %u); one sampler set serves every shader of "
            "the state object and a shader's binding is the sampler's index in "
            "its own root signature, so every global root signature must list "
            "the same static samplers in the same order",
            desc->global_root_signatures[i].subobject_index, j,
            b != NULL ? b->RegisterSpace : 0u,
            b != NULL ? b->ShaderRegister : 0u, j,
            desc->global_root_signatures[0].subobject_index,
            a != NULL ? a->RegisterSpace : 0u,
            a != NULL ? a->ShaderRegister : 0u);
         return E_NOTIMPL;
      }
   }

   base = parent != NULL ? parent->static_sampler_count
                         : build->global_sampler_count;

   /* 追加：追加部分的全局那一段要与父对象表开头的全局段按位置相同（只在需要合并建
    * 第 3 套时才要求全局静态采样器一致；无局部静态采样器时派发按当前计算根签名选第
    * 3 套）。 */
   if (parent != NULL && build->global_sampler_count != 0) {
      if (parent->static_global_mixed) {
         build->global_samplers_mixed = true;
      } else if (build->global_sampler_count != parent->static_global_count) {
         if (!need_merged_set) {
            build->global_samplers_mixed = true;
         } else {
            rtso_log_reject_text(
               where, state_object, "added global static samplers differ",
               E_NOTIMPL,
               "the portion being added defines %u static sampler(s) in its global "
               "root signature(s) while the parent state object %p has %u; the "
               "raytracing pipeline binds one static sampler set whose first entries "
               "are the parent's global static samplers, so a shader's binding can "
               "only be the sampler's index in a root signature that lists the same "
               "static samplers",
               build->global_sampler_count, (const void *)parent,
               parent->static_global_count);
            return E_NOTIMPL;
         }
      } else {
         for (j = 0; j < build->global_sampler_count; j++) {
            const D3D12DDI_STATIC_SAMPLER_0100 *a =
               d3d12_root_signature_static_sampler(first_global, j);
            const D3D12DDI_STATIC_SAMPLER_0100 *b = &parent->static_samplers[j];

            if (a != NULL && d3d12_root_signature_static_sampler_same(a, b))
               continue;
            if (!need_merged_set) {
               build->global_samplers_mixed = true;
               break;
            }
            rtso_log_reject_text(
               where, state_object, "added global static samplers differ",
               E_NOTIMPL,
               "static sampler[%u] of the global root signature of the portion "
               "being added (space %u, register %u) does not match static "
               "sampler[%u] of the parent state object %p (space %u, register %u); "
               "the raytracing pipeline binds one static sampler set whose first "
               "entries are the parent's global static samplers",
               j, a != NULL ? a->RegisterSpace : 0u,
               a != NULL ? a->ShaderRegister : 0u, j, (const void *)parent,
               b->RegisterSpace, b->ShaderRegister);
            return E_NOTIMPL;
         }
      }
   }

   /* 追加部分的局部块接在父对象表的末尾：起点从父对象的份数算起。 */
   for (i = 0; i < desc->local_root_signature_count; i++) {
      build->local_sampler_base[i] = base + build->local_sampler_total;
      build->local_sampler_total +=
         rtso_sampler_count(rtso_root_signature_at(desc, i, false));
   }

   if ((uint64_t)base + build->local_sampler_total >
       D3D12_RSIG_MAX_STATIC_SAMPLERS) {
      rtso_log_reject_text(
         where, state_object, "static samplers over the limit", E_INVALIDARG,
         "the state object needs %u static sampler(s), %u from the global root "
         "signature%s plus %u from %u local root signature(s), which exceeds the "
         "%u static samplers of the resource binding model",
         base + build->local_sampler_total, build->global_sampler_count,
         parent != NULL ? " of the parent state object" : "",
         build->local_sampler_total, desc->local_root_signature_count,
         D3D12_RSIG_MAX_STATIC_SAMPLERS);
      return E_INVALIDARG;
   }

   /* 同一空间与寄存器上的采样器在各局部根签名之间必须定义相同。两两比较，总数已
    * 限在上限内，比较次数有界。 */
   for (i = 0; i < desc->local_root_signature_count; i++) {
      const struct d3d12_root_signature *b =
         rtso_root_signature_at(desc, i, false);
      const unsigned count_b = rtso_sampler_count(b);

      for (q = 0; q < count_b; q++) {
         const D3D12DDI_STATIC_SAMPLER_0100 *sb =
            d3d12_root_signature_static_sampler(b, q);

         for (j = 0; j < i; j++) {
            const struct d3d12_root_signature *a =
               rtso_root_signature_at(desc, j, false);
            const unsigned count_a = rtso_sampler_count(a);

            for (p = 0; p < count_a; p++) {
               const D3D12DDI_STATIC_SAMPLER_0100 *sa =
                  d3d12_root_signature_static_sampler(a, p);

               if (sa == NULL || sb == NULL ||
                   sa->RegisterSpace != sb->RegisterSpace ||
                   sa->ShaderRegister != sb->ShaderRegister ||
                   d3d12_root_signature_static_sampler_same(sa, sb))
                  continue;
               rtso_log_reject_text(
                  where, state_object, "local static samplers differ",
                  E_INVALIDARG,
                  "local root signature subobject %u defines static sampler "
                  "(space %u, register %u) differently from subobject %u; a "
                  "local root signature must define every static sampler it "
                  "uses identically to the other local root signatures of the "
                  "state object",
                  desc->local_root_signatures[i].subobject_index,
                  sb->RegisterSpace, sb->ShaderRegister,
                  desc->local_root_signatures[j].subobject_index);
               return E_INVALIDARG;
            }
         }
      }
   }

   /* 链接进来的已编译集合若带局部静态采样器：核对它的每份含静态采样器的局部根签名在
    * 本次合并表里的块起点是否与集合建库时一致；一致时库内着色器的绑定号已对齐，直接按
    * 库链接；移位时把该集合改为并入本次翻译，用新块起点重新译出。 */
   for (i = 0; i < build->ref_count; i++) {
      struct rt_collection_ref *ref = &build->refs[i];
      const struct d3d12_rt_state_object *col_obj = ref->object;
      const struct d3d12_rtso_desc *col_desc =
         col_obj != NULL ? col_obj->desc : NULL;
      bool shifted = false;
      /* 移位那一处的取值，供随后那行日志用：集合的局部根签名子对象序号、它建库时的块
       * 起点与本次合并表里的块起点。 */
      unsigned shift_rs = 0, shift_was = 0, shift_now = 0;
      const D3D12DDI_STATIC_SAMPLER_0100 *shift_sampler = NULL;

      if (ref->merged || col_obj == NULL || col_desc == NULL)
         continue;
      for (j = 0; j < col_desc->local_root_signature_count; j++) {
         const struct d3d12_root_signature *col_lrs =
            rtso_root_signature_at(col_desc, j, false);
         const unsigned col_count = rtso_sampler_count(col_lrs);
         unsigned k;
         unsigned matched = D3D12_RTSO_NONE;

         if (col_count == 0)
            continue;
         shift_rs = j;
         shift_sampler = d3d12_root_signature_static_sampler(col_lrs, 0);
         if (j >= col_obj->local_sampler_base_count ||
             col_obj->local_sampler_bases == NULL) {
            shift_was = 0;
            shift_now = 0;
            shifted = true;
            break;
         }
         shift_was = col_obj->local_sampler_bases[j];
         shift_now = shift_was;
         for (k = 0; k < desc->local_root_signature_count; k++) {
            if (rtso_root_signature_at(desc, k, false) == col_lrs) {
               matched = k;
               break;
            }
         }
         if (matched != D3D12_RTSO_NONE)
            shift_now = build->local_sampler_base[matched];
         if (matched == D3D12_RTSO_NONE || shift_now != shift_was) {
            shifted = true;
            break;
         }
      }
      if (shifted) {
         ref->merged = true;
         build->merged_count++;
         /* 这一行是上板时区分"链接"与"并入重译"的凭据：集合子对象号、是第几份局部根
          * 签名对不上（含它的空间与寄存器），块起点两侧都写。 */
         d3d12_log(
            "%s: state object %p: existing collection subobject %u is merged and "
            "retranslated: its local root signature subobject %u (space %u, "
            "register %u) carries static samplers and sits at set 3 index %u here, "
            "not at %u as it did when the collection was built",
            where, state_object, ref->entry->subobject_index,
            col_desc->local_root_signatures[shift_rs].subobject_index,
            shift_sampler != NULL ? shift_sampler->RegisterSpace : 0u,
            shift_sampler != NULL ? shift_sampler->ShaderRegister : 0u,
            shift_now, shift_was);
      }
   }

   return S_OK;
}

/* 建立前的判断，三个入口共用：整理子对象、并入集合的子对象与两个配置、求关联、补上
 * 被引用集合交出的导出、核对两个配置与根签名句柄、核对每个命中组导入的着色器在导出
 * 表里。成功时 desc 是整理结果，build 里是被引用的集合。拒绝时写一行原因并回对应的
 * 错误码；不分配表的空间、不翻译。
 *
 * parent 是追加（pfnAddToStateObject）的父对象，其余入口为空。追加时另做四处判断：
 * 追加部分必须自己也带 ALLOW_STATE_OBJECT_ADDITIONS；它的两个配置与父对象一致（求不出
 * 时取父对象的那一份，追加部分必须自洽 [参考:
 * ext-src/DirectX-Specs/d3d/Raytracing.md:3786-3790]）；第 3 套接在父对象表之后
 * （见 rtso_check_static_samplers）。导出的重名与第 3 套的位置要靠翻译与建组的结果，
 * 由建立的一侧在建管线之前判断。 */
static HRESULT
rtso_check(const char *where, struct d3d12_device *dev,
           const D3D12DDIARG_CREATE_STATE_OBJECT_0054 *args,
           const void *state_object, struct d3d12_rtso_desc *desc,
           struct rt_build *build, const struct d3d12_rt_state_object *parent)
{
   const unsigned external_flag =
      (unsigned)
         D3D12DDI_STATE_OBJECT_FLAG_ALLOW_EXTERNAL_DEPENDENCIES_ON_LOCAL_DEFINITIONS;
   struct d3d12_rtso_result result;
   unsigned i;

   /* 管线配置读哪一版结构由适配器回答的光追层级与构建号一起定
    * （d3d12_rtso_pipeline_config_has_flags）。 */
   if (!d3d12_rtso_parse(args, dev->ddi_build, d3d12_adapter_rt_tier(), desc,
                         &result)) {
      const HRESULT hr = rtso_hr(result.code);
      rtso_log_reject(where, args, state_object, &result, hr);
      return hr;
   }

   {
      const HRESULT hr =
         rtso_resolve_collections(where, state_object, desc, build);

      if (hr != S_OK)
         return hr;
   }
   {
      const HRESULT hr = rtso_merge_subobjects(where, state_object, desc, build);

      if (hr != S_OK)
         return hr;
   }

   /* 集合里找不到定义的导出只能由容器自己那份 DXIL 库补上，而追加补不上这类定义：
    * 追加部分必须自洽，不能引用已有状态对象的内容 [参考:
    * ext-src/DirectX-Specs/d3d/Raytracing.md:3786-3787]。只在集合确实带着这些依赖时
    * 拒绝：标志本身是"允许"，不是"要求" [参考:
    * ext-src/DirectX-Specs/d3d/Raytracing.md:1673-1694]。 */
   if (desc->type == D3D12DDI_STATE_OBJECT_TYPE_COLLECTION &&
       ((unsigned)desc->config_flags & external_flag) != 0 &&
       ((unsigned)desc->config_flags &
        (unsigned)
           D3D12DDI_STATE_OBJECT_FLAG_ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS) ==
          0) {
      char detail[D3D12_RTSO_REASON_MAX];

      if (rtso_collection_missing_export(desc, detail, sizeof(detail))) {
         rtso_log_reject_text(
            where, state_object, "collection depends on external definitions",
            E_INVALIDARG,
            "type %u collection (Flags 0x%x) depends on definitions outside it: "
            "%s; a collection has to be self-contained, and the containing state "
            "object cannot supply the definition through AddToStateObject either "
            "(the portion being added must be self-contained)",
            (unsigned)desc->type, (unsigned)desc->config_flags, detail);
         return E_INVALIDARG;
      }
   }

   {
      const bool associated = d3d12_rtso_export_assoc(desc, &result) != 0;

      /* 求关联期间用的是函数摘要的副本，此后换回运行时交来的那一份：整理结果可能
       * 留给引用它的状态对象（集合），里面的指针要一直有效。 */
      if (build->original_summary != NULL) {
         desc->summary = build->original_summary;
         build->original_summary = NULL;
      }
      if (!associated) {
         const HRESULT hr = rtso_hr(result.code);
         rtso_log_reject(where, args, state_object, &result, hr);
         return hr;
      }
   }
   {
      const HRESULT hr =
         rtso_add_collection_exports(where, args, state_object, desc, build);

      if (hr != S_OK)
         return hr;
   }
   {
      const HRESULT hr =
         rtso_inherit_root_signatures(where, state_object, desc, build);

      if (hr != S_OK)
         return hr;
   }

   /* 追加部分的 OptIn 与两个配置。追加部分必须自己也带
    * ALLOW_STATE_OBJECT_ADDITIONS（父对象与追加部分都要 opt-in
    * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:3791-3794]）；两个配置与父对象
    * 一致——追加部分自己没有时取父对象的那一份（它只交出集合的导出、或只加命中组），
    * 有而取值不同即拒绝，原因是两侧的取值一起写明 [参考:
    * ext-src/DirectX-Specs/d3d/Raytracing.md:3788-3790]。 */
   if (parent != NULL) {
      const struct d3d12_rt_state_object *grown_from = parent;

      if (!desc->allow_additions) {
         rtso_log_reject_text(
            where, state_object, "addition without the additions flag",
            E_INVALIDARG,
            "the portion being added has state object flags 0x%x and does not "
            "set ALLOW_STATE_OBJECT_ADDITIONS (0x4); the parent state object %p "
            "and the portion being added must both allow additions",
            (unsigned)desc->config_flags, (const void *)grown_from);
         return E_INVALIDARG;
      }
      if (desc->has_shader_config) {
         if (desc->shader_config.payload_size != grown_from->payload_size ||
             desc->shader_config.attribute_size != grown_from->attribute_size) {
            rtso_log_reject_text(
               where, state_object, "addition shader config mismatch",
               E_INVALIDARG,
               "the portion being added has a shader config (max payload %u, max "
               "attribute %u) that differs from the parent state object's (max "
               "payload %u, max attribute %u); the shader configs of a state "
               "object and its additions have to match",
               desc->shader_config.payload_size,
               desc->shader_config.attribute_size, grown_from->payload_size,
               grown_from->attribute_size);
            return E_INVALIDARG;
         }
      } else {
         desc->has_shader_config = true;
         desc->shader_config.payload_size = grown_from->payload_size;
         desc->shader_config.attribute_size = grown_from->attribute_size;
      }
      if (desc->has_pipeline_config) {
         if (desc->pipeline_config.max_trace_recursion_depth !=
             grown_from->max_trace_recursion_depth) {
            rtso_log_reject_text(
               where, state_object, "addition pipeline config mismatch",
               E_INVALIDARG,
               "the portion being added has a pipeline config "
               "(MaxTraceRecursionDepth %u) that differs from the parent state "
               "object's (MaxTraceRecursionDepth %u); the pipeline configs of a "
               "state object and its additions have to match",
               desc->pipeline_config.max_trace_recursion_depth,
               grown_from->max_trace_recursion_depth);
            return E_INVALIDARG;
         }
         /* 两个跳过图元的标志与递归深度同样要一致；按 _0054 读的一方没有 Flags，
          * 不比（两侧由同一个层级与构建号决定读哪一版）。 */
         if (desc->pipeline_config.has_flags &&
             desc->pipeline_config.flags != grown_from->pipeline_flags) {
            rtso_log_reject_text(
               where, state_object, "addition pipeline flags mismatch",
               E_INVALIDARG,
               "the portion being added has a pipeline config with Flags 0x%x "
               "that differs from the parent state object's (Flags 0x%x); the "
               "pipeline configs of a state object and its additions have to "
               "match",
               desc->pipeline_config.flags, grown_from->pipeline_flags);
            return E_INVALIDARG;
         }
      } else {
         desc->has_pipeline_config = true;
         desc->pipeline_config.max_trace_recursion_depth =
            grown_from->max_trace_recursion_depth;
         desc->pipeline_config.flags = grown_from->pipeline_flags;
      }
   }

   /* 两个配置是能立刻编译的状态对象的必有子对象：没有着色器配置就没有库接口的两个
    * 上限，没有管线配置就没有最大递归深度。管线必须两个都有；集合只在能立刻编译时
    * 必须有（延迟编译的集合由引用它的状态对象提供）
    * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:1679-1685, 1918-1928]。 */
   if (desc->type == D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE ||
       !rtso_collection_deferred(desc)) {
      if (!desc->has_shader_config) {
         rtso_log_reject_text(
            where, state_object, "no shader config", E_INVALIDARG,
            "the state object of type %u has no raytracing shader config "
            "subobject; it needs one (payload and attribute limits)",
            (unsigned)desc->type);
         return E_INVALIDARG;
      }
      if (!desc->has_pipeline_config) {
         rtso_log_reject_text(
            where, state_object, "no pipeline config", E_INVALIDARG,
            "the state object of type %u has no raytracing pipeline config "
            "subobject; it needs one (MaxTraceRecursionDepth)",
            (unsigned)desc->type);
         return E_INVALIDARG;
      }
   }

   /* 根签名子对象的句柄非空：句柄是 pfnCreateRootSignature 交出的对象地址，为空
    * 时翻译与后面的命令录制都取不到根参数布局。 */
   for (i = 0; i < desc->global_root_signature_count; i++) {
      if (desc->global_root_signatures[i].handle.pDrvPrivate == NULL) {
         rtso_log_reject_text(
            where, state_object, "null global root signature", E_INVALIDARG,
            "global root signature subobject %u has a NULL "
            "hGlobalRootSignature",
            desc->global_root_signatures[i].subobject_index);
         return E_INVALIDARG;
      }
   }
   for (i = 0; i < desc->local_root_signature_count; i++) {
      if (desc->local_root_signatures[i].handle.pDrvPrivate == NULL) {
         rtso_log_reject_text(
            where, state_object, "null local root signature", E_INVALIDARG,
            "local root signature subobject %u has a NULL "
            "hLocalRootSignature",
            desc->local_root_signatures[i].subobject_index);
         return E_INVALIDARG;
      }
   }

   /* 命中组导入的着色器要在导出表里：组里点名的着色器找不到时这个状态对象不能立刻
    * 编译。延迟编译的集合允许留到引用它的状态对象再解析。命中组自己的导出总在导出表
    * 里（摘要里没有它的结点时由 d3d12_rtso_export_assoc 追加）。 */
   for (i = 0; i < desc->hit_group_count; i++) {
      static const enum d3d12_rtso_name_kind kinds[3] = {
         D3D12_RTSO_NAME_ANY_HIT,
         D3D12_RTSO_NAME_CLOSEST_HIT,
         D3D12_RTSO_NAME_INTERSECTION,
      };
      const struct d3d12_rtso_hit_group *group = &desc->hit_groups[i];
      const wchar_t *imports[3] = { group->desc->AnyHitShaderImport,
                                    group->desc->ClosestHitShaderImport,
                                    group->desc->IntersectionShaderImport };
      const unsigned positions[3] = { group->any_hit, group->closest_hit,
                                      group->intersection };
      const bool lazy = desc->type == D3D12DDI_STATE_OBJECT_TYPE_COLLECTION &&
                        rtso_collection_deferred(desc);
      char name[96];
      unsigned k;

      for (k = 0; !lazy && k < 3; k++) {
         char import_name[96];

         if (imports[k] == NULL || positions[k] != D3D12_RTSO_NONE)
            continue;
         d3d12_rtso_utf8_from_wide(group->desc->HitGroupExport, name,
                                   sizeof(name));
         d3d12_rtso_utf8_from_wide(imports[k], import_name,
                                   sizeof(import_name));
         if (((unsigned)desc->config_flags & external_flag) != 0) {
            rtso_log_reject_text(
               where, state_object,
               "collection depends on external definitions", E_INVALIDARG,
               "type %u collection (Flags 0x%x) depends on definitions "
               "outside it: hit group \"%s\" (subobject %u) imports \"%s\" "
               "as its %s shader, which the collection does not define; a "
               "collection has to be self-contained, and the containing state "
               "object cannot supply the definition through AddToStateObject "
               "either (the portion being added must be self-contained)",
               (unsigned)desc->type, (unsigned)desc->config_flags, name,
               group->subobject_index, import_name,
               d3d12_rtso_name_kind_text(kinds[k]));
            return E_INVALIDARG;
         }
         rtso_log_reject_text(
            where, state_object, "hit group import not in the summary",
            E_INVALIDARG,
            "hit group \"%s\" (subobject %u) imports \"%s\" as its %s "
            "shader, which the function summary does not list",
            name, group->subobject_index, import_name,
            d3d12_rtso_name_kind_text(kinds[k]));
         return E_INVALIDARG;
      }
   }

   /* 第 3 套（静态采样器）的合并表、块起点与拒绝。 */
   {
      const HRESULT hr =
         rtso_check_static_samplers(where, state_object, desc, build, parent);

      if (hr != S_OK)
         return hr;
   }

   return S_OK;
}

/* ---- 建立 ---------------------------------------------------------------- */

/* 导出表下标 export_index 是否被本状态对象自己的某个命中组（或部分编译集合中尚未编译的
 * 命中组）按导入名引用。这类组件着色器哪怕来自已编译集合，也必须译进本对象的阶段表，
 * 以便本对象新建的命中组指向它的阶段下标；原集合里已编译的组仍保持库链接不变。 */
static bool
rtso_export_needed_by_own_hit_group(const struct d3d12_rtso_desc *desc,
                                    const struct rt_build *build,
                                    unsigned export_index)
{
   const wchar_t *name = desc->exports[export_index].name;
   unsigned i, j;

   for (i = 0; i < desc->hit_group_count; i++) {
      const struct d3d12_rtso_hit_group *group = &desc->hit_groups[i];

      if (group->any_hit == export_index ||
          group->closest_hit == export_index ||
          group->intersection == export_index)
         return true;
   }
   for (i = 0; i < build->ref_count; i++) {
      const struct rt_collection_ref *ref = &build->refs[i];
      const struct d3d12_rtso_desc *col;

      if (ref->merged || !ref->object->partial || ref->object->desc == NULL)
         continue;
      col = ref->object->desc;
      for (j = 0; j < col->hit_group_count; j++) {
         const struct d3d12_rtso_hit_group *hg = &col->hit_groups[j];
         const struct d3d12_rt_export *col_hg =
            d3d12_rt_state_object_export(ref->object, hg->export_index);

         if (col_hg != NULL && col_hg->has_group)
            continue;
         if (d3d12_rtso_wide_equal(hg->desc->AnyHitShaderImport, name) ||
             d3d12_rtso_wide_equal(hg->desc->ClosestHitShaderImport, name) ||
             d3d12_rtso_wide_equal(hg->desc->IntersectionShaderImport, name))
            return true;
      }
   }
   return false;
}

/* 填写一个库导出源在 DXIL 库里的查找名：库导出项带 ExportToRename 时以原名优先查找
 * （dxil-spirv 对同一串同时比修饰与未修饰名），修饰名作回退；未改名时照旧先查修饰名、
 * 再查未修饰名。 */
static void
rtso_set_library_lookup_names(struct rt_export_src *src,
                              const D3D12DDI_EXPORT_DESC_0054 *library_export,
                              const wchar_t *mangled, const wchar_t *plain)
{
   if (library_export != NULL && library_export->ExportToRename != NULL) {
      src->mangled = library_export->ExportToRename;
      src->plain = mangled != NULL ? mangled : plain;
   } else {
      src->mangled = mangled;
      src->plain = plain;
   }
}

/* 逐导出定来源：命中组的导出不翻译；部分延迟编译集合里未解析的导出跳过；来自链接进来
 * 的已编译集合且不需要重新编入本对象命中组的导出不翻译；其余按库翻译。 */
static HRESULT
rtso_classify_exports(const char *where, struct d3d12_rt_state_object *so,
                      struct d3d12_rtso_desc *desc, struct rt_build *build,
                      bool partial_collection)
{
   unsigned i;

   for (i = 0; i < desc->export_count; i++) {
      const struct d3d12_rtso_export *entry = &desc->exports[i];
      struct rt_export_src *src = &build->srcs[i];
      char name[96];

      memset(src, 0, sizeof(*src));
      src->kind = RT_EXPORT_SKIP;
      if (rtso_hit_group_of_export(desc, i) != D3D12_RTSO_NONE)
         continue;
      if (partial_collection && !rtso_export_is_resolved(desc, i))
         continue;
      if (entry->collection != D3D12_RTSO_NONE) {
         const struct rt_collection_ref *ref;
         const struct d3d12_rtso_desc *collection;
         const struct d3d12_rt_export *col_export;
         bool compile_from_collection;
         unsigned ref_index, index;
         const int found = rtso_find_collection_export(
            where, so, build, entry, &ref_index, &index);

         if (found < 0)
            return E_INVALIDARG;
         if (found == 0) {
            /* 规则头把 NumExports 为 0 的集合只记第一个，导出可能属于另一个集合；
             * 全部集合都找不到时才是真没有。 */
            d3d12_rtso_utf8_from_wide(entry->name, name, sizeof(name));
            rtso_log_reject_text(
               where, so, "export not in any collection", E_FAIL,
               "export \"%s\" comes from an existing collection subobject, but no "
               "referenced collection's export table has that name",
               name);
            return E_FAIL;
         }
         ref = &build->refs[ref_index];
         collection = ref->object->desc;
         col_export = d3d12_rt_state_object_export(ref->object, index);
         src->ref = ref;
         compile_from_collection =
            ref->merged ||
            (ref->object->partial &&
             (col_export == NULL || !col_export->has_group)) ||
            rtso_export_needed_by_own_hit_group(desc, build, i);
         if (!compile_from_collection) {
            /* 已编译的集合：标识与栈大小从集合里抄，标识与集合回同一个。 */
            src->kind = RT_EXPORT_LINKED;
            continue;
         }
         if (collection->exports[index].library == D3D12_RTSO_NONE) {
            /* 集合自己的命中组名：组由并进来的 HIT_GROUP 子对象建，不翻译。 */
            if (rtso_collection_hit_group(collection, entry->name) !=
                D3D12_RTSO_NONE)
               continue;
            d3d12_rtso_utf8_from_wide(entry->name, name, sizeof(name));
            rtso_log_reject_text(
               where, so, "export without a library", E_FAIL,
               "export \"%s\" of existing collection subobject %u is neither a "
               "DXIL function nor a hit group of that collection",
               name, ref->entry->subobject_index);
            return E_FAIL;
         }
         src->kind = RT_EXPORT_LIBRARY;
         src->blob =
            collection->libraries[collection->exports[index].library].blob;
         src->size =
            collection->libraries[collection->exports[index].library].size;
         rtso_set_library_lookup_names(
            src, collection->exports[index].library_export,
            entry->mangled != NULL ? entry->mangled
                                   : collection->exports[index].mangled,
            collection->exports[index].name != NULL
               ? collection->exports[index].name
               : entry->name);
         continue;
      }
      if (entry->library != D3D12_RTSO_NONE) {
         const struct d3d12_rtso_library *library =
            &desc->libraries[entry->library];

         src->kind = RT_EXPORT_LIBRARY;
         src->blob = library->blob;
         src->size = library->size;
         rtso_set_library_lookup_names(src, entry->library_export,
                                       entry->mangled, entry->name);
         continue;
      }
      /* 规则头保证导出来自某份库、某个集合或某个命中组，走到这里说明它三者都没有。 */
      d3d12_rtso_utf8_from_wide(entry->name, name, sizeof(name));
      rtso_log_reject_text(
         where, so, "export without a library", E_NOTIMPL,
         "export \"%s\" does not come from a DXIL library of the state object; "
         "only exports of DXIL libraries can be compiled",
         name);
      return E_NOTIMPL;
   }
   return S_OK;
}

/* 建一份临时的空全局根签名（0 参数、0 静态采样器）：状态对象不带全局根签名而只带局部
 * 根签名时按规范合法 [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:1928]，供局部根签名
 * 计划核对寄存器重叠（d3d12_dxil_bindings_local_root_plan 要求全局根签名非空）。 */
static HRESULT
rtso_create_empty_global_rs(struct d3d12_device *dev,
                            void **out_mem,
                            const struct d3d12_root_signature **out_rs)
{
   D3D12DDI_HDEVICE hDevice;
   D3D12DDI_ROOT_SIGNATURE_0100 rs_desc;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 rs_args;
   D3D12DDI_HROOTSIGNATURE hRs;
   SIZE_T rs_size;
   void *mem;
   HRESULT hr;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = dev;
   memset(&rs_desc, 0, sizeof(rs_desc));
   memset(&rs_args, 0, sizeof(rs_args));
   rs_args.Version = D3D12_RSIG_VERSION_1_2;
   rs_args.pRootSignature_1_2 = &rs_desc;
   rs_args.NodeMask = 1;
   rs_size = d3d12_root_signature_calc_private_size(hDevice, &rs_args);
   if (rs_size == 0)
      return E_FAIL;
   mem = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, rs_size);
   if (mem == NULL)
      return E_OUTOFMEMORY;
   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = mem;
   hr = d3d12_root_signature_create(hDevice, &rs_args, hRs);
   if (hr != S_OK) {
      HeapFree(GetProcessHeap(), 0, mem);
      return hr;
   }
   *out_mem = mem;
   *out_rs = (const struct d3d12_root_signature *)mem;
   return S_OK;
}

static void
rtso_destroy_empty_global_rs(struct d3d12_device *dev, void *mem)
{
   D3D12DDI_HDEVICE hDevice;
   D3D12DDI_HROOTSIGNATURE hRs;

   if (mem == NULL)
      return;
   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = dev;
   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = mem;
   d3d12_root_signature_destroy(hDevice, hRs);
   HeapFree(GetProcessHeap(), 0, mem);
}

/* 逐导出翻译，填阶段与阶段表。exports 与 shader_mask 是本状态对象自己那份导出表
 * （追加时它是整张表里追加部分那一段，见 rtso_create_common 的 base）。 */
static HRESULT
rtso_translate_exports(const char *where, struct d3d12_rt_state_object *so,
                       struct d3d12_rt_export *exports,
                       struct d3d12_rtso_desc *desc, struct rt_build *build)
{
   void *empty_global_mem = NULL;
   const struct d3d12_root_signature *empty_global_rs = NULL;
   /* 这条管线的管线配置带不带 ALLOW_OPACITY_MICROMAPS_0110（0x400）：整条状态对象
    * 一份配置，因此逐导出用同一个值。翻译库按它决定 TraceRay 一侧是否声明
    * SPV_KHR_opacity_micromap 与 CapabilityRayTracingOpacityMicromapKHR（见
    * d3d12_shader_dxil_translate_export 的注释）。 */
   const bool allow_opacity_micromaps =
      (desc->pipeline_config.flags &
       (unsigned)D3D12DDI_RAYTRACING_PIPELINE_FLAG_ALLOW_OPACITY_MICROMAPS_0110) !=
      0;
   HRESULT hr = S_OK;
   unsigned i;

   for (i = 0; i < desc->export_count; i++) {
      struct d3d12_rtso_export *entry = &desc->exports[i];
      const struct rt_export_src *src = &build->srcs[i];
      const struct d3d12_root_signature *global_rs;
      const struct d3d12_root_signature *local_rs;
      char mangled[D3D12_RT_EXPORT_NAME_MAX];
      char plain[D3D12_RT_EXPORT_NAME_MAX];
      const char *reason;
      enum d3d12_rtso_stage stage;
      unsigned library_subobject_index = D3D12_RTSO_NO_SUBOBJECT;
      unsigned collection_subobject_index = D3D12_RTSO_NO_SUBOBJECT;

      if (src->kind != RT_EXPORT_LIBRARY)
         continue;
      d3d12_rtso_utf8_from_wide(src->mangled, mangled, sizeof(mangled));
      d3d12_rtso_utf8_from_wide(src->plain != NULL ? src->plain : entry->name,
                                plain, sizeof(plain));
      if (src->ref != NULL)
         collection_subobject_index = src->ref->entry->subobject_index;
      else if (entry->library != D3D12_RTSO_NONE)
         library_subobject_index =
            desc->libraries[entry->library].subobject_index;

      global_rs = rtso_global_root_signature(desc, i);
      local_rs = rtso_local_root_signature(desc, i);
      if (global_rs == NULL && local_rs != NULL) {
         if (empty_global_rs == NULL) {
            hr = rtso_create_empty_global_rs(so->device, &empty_global_mem,
                                             &empty_global_rs);
            if (hr != S_OK)
               goto out;
         }
         global_rs = empty_global_rs;
      }

      reason = d3d12_shader_dxil_translate_export(
         src->blob, src->size, src->mangled != NULL ? mangled : NULL, plain,
         global_rs, local_rs, rtso_local_sampler_base(desc, build, i),
         allow_opacity_micromaps, &build->translated[i]);
      if (reason != NULL) {
         rtso_log_translate_failure(
            where, so, entry, reason, src->mangled != NULL ? mangled : NULL,
            library_subobject_index, collection_subobject_index);
         hr = E_FAIL;
         goto out;
      }
      stage = rtso_stage_from_export_stage(build->translated[i].export_stage);
      if (stage == D3D12_RTSO_STAGE_UNKNOWN) {
         /* 翻译库只译六个光追阶段，走到这里说明它的阶段与枚举对不上。 */
         char name[96];

         d3d12_rtso_utf8_from_wide(entry->name, name, sizeof(name));
         rtso_log_reject_text(
            where, so, "unknown raytracing stage", E_FAIL,
            "export \"%s\" was translated as stage %u, which is not one of the "
            "six raytracing stages",
            name, build->translated[i].export_stage);
         hr = E_FAIL;
         goto out;
      }
      entry->stage = stage;
      exports[i].stage = stage;
      build->stages[build->stage_count].stage = rtso_stage_bit(stage);
      build->stages[build->stage_count].spirv = build->translated[i].spirv;
      build->stages[build->stage_count].spirv_size =
         build->translated[i].spirv_size;
      build->stages[build->stage_count].entry_point =
         D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT;
      build->stage_index[i] = build->stage_count++;
   }

out:
   rtso_destroy_empty_global_rs(so->device, empty_global_mem);
   return hr;
}

/* 收集要建的组：本状态对象自己的导出（通用组与自己的命中组），再加并入本次翻译的集合
 * 的命中组。集合的命中组只有它的导出名在本状态对象的导出表里才建，它的三个导入名
 * 按本状态对象的导出表解析，阶段要与位置相符。 */
static HRESULT
rtso_collect_group_sources(const char *where, struct d3d12_rt_state_object *so,
                           const struct d3d12_rt_export *exports,
                           struct d3d12_rtso_desc *desc, struct rt_build *build,
                           bool partial_collection)
{
   static const enum d3d12_rtso_name_kind kinds[3] = {
      D3D12_RTSO_NAME_ANY_HIT,
      D3D12_RTSO_NAME_CLOSEST_HIT,
      D3D12_RTSO_NAME_INTERSECTION,
   };
   unsigned i, j;

   build->group_src_count = 0;
   for (i = 0; i < desc->export_count; i++) {
      const unsigned hit = rtso_hit_group_of_export(desc, i);
      struct rt_group_src *src = &build->group_srcs[build->group_src_count];

      if (hit != D3D12_RTSO_NONE) {
         const struct d3d12_rtso_hit_group *group = &desc->hit_groups[hit];

         if (partial_collection && !rtso_hit_group_is_resolved(desc, hit))
            continue;
         src->type = group->desc->Type == D3D12DDI_HIT_GROUP_TYPE_TRIANGLES
                        ? D3D12_RT_GROUP_TYPE_TRIANGLES
                        : D3D12_RT_GROUP_TYPE_PROCEDURAL;
         src->general = D3D12_RTSO_NONE;
         src->closest_hit = group->closest_hit;
         src->any_hit = group->any_hit;
         src->intersection = group->intersection;
      } else if (rtso_stage_is_general(exports[i].stage)) {
         src->type = D3D12_RT_GROUP_TYPE_GENERAL;
         src->general = i;
         src->closest_hit = D3D12_RTSO_NONE;
         src->any_hit = D3D12_RTSO_NONE;
         src->intersection = D3D12_RTSO_NONE;
      } else {
         continue; /* 单独的命中着色器没有组 */
      }
      src->export_index = i;
      build->group_src_count++;
   }

   for (i = 0; i < build->ref_count; i++) {
      const struct rt_collection_ref *ref = &build->refs[i];
      const struct d3d12_rtso_desc *collection = ref->object->desc;

      if (!ref->merged && !ref->object->partial)
         continue;
      for (j = 0; j < collection->hit_group_count; j++) {
         const D3D12DDI_HIT_GROUP_DESC_0054 *hit = collection->hit_groups[j].desc;
         struct rt_group_src *src;
         const wchar_t *imports[3];
         unsigned positions[3];
         unsigned index;
         unsigned k;

         if (!ref->merged) {
            const struct d3d12_rt_export *col_hg = d3d12_rt_state_object_export(
               ref->object, collection->hit_groups[j].export_index);

            if (col_hg != NULL && col_hg->has_group)
               continue; /* 部分编译集合里已编好的命中组按库链接 */
         }

         index = d3d12_rtso_find_export(desc, hit->HitGroupExport);
         if (index == D3D12_RTSO_NONE)
            continue; /* 集合里没有被本状态对象导出的命中组 */
         if (rtso_hit_group_of_export(desc, index) != D3D12_RTSO_NONE)
            continue; /* 同一个名字已经是本状态对象自己的命中组 */
         for (k = 0; k < build->group_src_count; k++) {
            if (build->group_srcs[k].export_index == index)
               break;
         }
         if (k < build->group_src_count)
            continue; /* 两个集合交出同一个命中组：只建一次 */
         imports[0] = hit->AnyHitShaderImport;
         imports[1] = hit->ClosestHitShaderImport;
         imports[2] = hit->IntersectionShaderImport;
         for (k = 0; k < 3; k++) {
            char group_name[96];
            char import_name[96];

            positions[k] = D3D12_RTSO_NONE;
            if (imports[k] == NULL)
               continue;
            positions[k] = d3d12_rtso_find_export(desc, imports[k]);
            d3d12_rtso_utf8_from_wide(hit->HitGroupExport, group_name,
                                      sizeof(group_name));
            d3d12_rtso_utf8_from_wide(imports[k], import_name,
                                      sizeof(import_name));
            if (positions[k] == D3D12_RTSO_NONE) {
               rtso_log_reject_text(
                  where, so, "merged hit group import missing", E_INVALIDARG,
                  "hit group \"%s\" of existing collection subobject %u imports "
                  "\"%s\" as its %s shader, which is not an export of the "
                  "raytracing pipeline",
                  group_name, ref->entry->subobject_index, import_name,
                  d3d12_rtso_name_kind_text(kinds[k]));
               return E_INVALIDARG;
            }
            if (exports[positions[k]].stage !=
                d3d12_rtso_stage_of_name_kind(kinds[k])) {
               rtso_log_reject_text(
                  where, so, "merged hit group stage mismatch", E_INVALIDARG,
                  "hit group \"%s\" of existing collection subobject %u imports "
                  "\"%s\" as its %s shader, but that export's stage is %s",
                  group_name, ref->entry->subobject_index, import_name,
                  d3d12_rtso_name_kind_text(kinds[k]),
                  d3d12_rtso_stage_text(exports[positions[k]].stage));
               return E_INVALIDARG;
            }
         }
         src = &build->group_srcs[build->group_src_count];
         src->export_index = index;
         src->type = hit->Type == D3D12DDI_HIT_GROUP_TYPE_TRIANGLES
                        ? D3D12_RT_GROUP_TYPE_TRIANGLES
                        : D3D12_RT_GROUP_TYPE_PROCEDURAL;
         src->general = D3D12_RTSO_NONE;
         src->any_hit = positions[0];
         src->closest_hit = positions[1];
         src->intersection = positions[2];
         build->group_src_count++;
      }
   }
   return S_OK;
}

/* 把组的下标填成阶段数组的下标，并把组号写进导出表。 */
static HRESULT
rtso_fill_groups(const char *where, struct d3d12_rt_state_object *so,
                 struct d3d12_rt_export *exports, unsigned char *shader_mask,
                 struct rt_build *build)
{
   unsigned i;

   for (i = 0; i < build->group_src_count; i++) {
      const struct rt_group_src *src = &build->group_srcs[i];
      struct d3d12_rt_group *group = &build->groups[i];
      const unsigned slots[4] = { src->general, src->closest_hit, src->any_hit,
                                  src->intersection };
      unsigned mask = 0;
      unsigned k;

      group->type = src->type;
      group->general = D3D12_RT_SHADER_UNUSED;
      group->closest_hit = D3D12_RT_SHADER_UNUSED;
      group->any_hit = D3D12_RT_SHADER_UNUSED;
      group->intersection = D3D12_RT_SHADER_UNUSED;
      for (k = 0; k < 4; k++) {
         uint32_t stage_index = D3D12_RT_SHADER_UNUSED;

         if (slots[k] != D3D12_RTSO_NONE) {
            stage_index = build->stage_index[slots[k]];
            if (stage_index == D3D12_RTSO_NONE) {
               char name[96];

               d3d12_rtso_utf8_from_wide(exports[src->export_index].name, name,
                                         sizeof(name));
               rtso_log_reject_text(
                  where, so, "group shader not compiled", E_FAIL,
                  "the group of export \"%s\" names a shader that was not "
                  "compiled into the object",
                  name);
               return E_FAIL;
            }
            mask |= 1u << k;
         }
         switch (k) {
         case 0:
            group->general = stage_index;
            break;
         case 1:
            group->closest_hit = stage_index;
            break;
         case 2:
            group->any_hit = stage_index;
            break;
         default:
            group->intersection = stage_index;
            break;
         }
      }
      exports[src->export_index].has_group = true;
      exports[src->export_index].group = i;
      shader_mask[src->export_index] = (unsigned char)mask;
   }
   build->group_count = build->group_src_count;
   return S_OK;
}

/* 已编译的集合：它的导出不重新翻译，标识沿用集合对象里的那一份，这样集合与引用它的
 * 管线对同名导出回同一个标识（管线库链接后沿用库内句柄）。组号换成它在最终管线里的
 * 位置，组栈大小由调用方按这个组号对最终管线量（不抄集合里的那一份：PanVK 对库管线
 * 回答的组栈大小恒为 0，而追加之后整条管线的编译路径可能变）
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/raytracing_pipeline.c:1611-1730]。 */
static HRESULT
rtso_copy_linked_exports(const char *where, struct d3d12_rt_state_object *so,
                         struct d3d12_rt_export *exports,
                         const void **identifier_ptrs,
                         unsigned char *shader_mask,
                         struct d3d12_rtso_desc *desc, struct rt_build *build)
{
   unsigned i;

   for (i = 0; i < desc->export_count; i++) {
      const struct d3d12_rt_state_object *collection;
      const struct d3d12_rt_export *entry;
      unsigned index;
      unsigned ref_index;
      unsigned k;
      char name[96];

      if (build->srcs[i].kind != RT_EXPORT_LINKED)
         continue;
      {
         const int found = rtso_find_collection_export(
            where, so, build, &desc->exports[i], &ref_index, &index);

         if (found < 0)
            return E_INVALIDARG;
         if (found == 0)
            return E_FAIL; /* 分类那一处已写原因 */
         collection = build->refs[ref_index].object;
      }
      entry = d3d12_rt_state_object_export(collection, index);
      if (entry == NULL) {
         d3d12_rtso_utf8_from_wide(desc->exports[i].name, name, sizeof(name));
         rtso_log_reject_text(
            where, so, "linked export not in the collection", E_FAIL,
            "export \"%s\" has no entry in the export table of the collection it "
            "comes from (index 0x%x)",
            name, index);
         return E_FAIL;
      }
      exports[i].stage = entry->stage;
      exports[i].has_group = entry->has_group;
      /* 组号按它在最终管线里的位置换算：集合的库接在本对象的组与排在它前面的各库
       * 之后，集合里的组号是它在自己那条库里的位置。 */
      exports[i].group =
         entry->has_group ? build->library_group_base[ref_index] + entry->group
                          : 0;
      memcpy(exports[i].identifier, entry->identifier,
             D3D12_RT_IDENTIFIER_BYTES);
      if (entry->has_group) {
         identifier_ptrs[i] =
            collection->identifier_ptrs != NULL &&
                  collection->identifier_ptrs[index] != NULL
               ? collection->identifier_ptrs[index]
               : entry->identifier;
         if (!rtso_retain_id_block(so, collection->own_ids))
            return E_OUTOFMEMORY;
         for (k = 0; k < collection->retained_id_count; k++) {
            if (!rtso_retain_id_block(so, collection->retained_ids[k]))
               return E_OUTOFMEMORY;
         }
      }
      shader_mask[i] = collection->shader_mask != NULL
                          ? collection->shader_mask[index]
                          : 0;
   }
   return S_OK;
}

/* 追加部分带标识的导出（光线生成、未命中、可调用与命中组）不能与父对象的导出重名：
 * 标识按名字在两张表里取，重名时取到哪一份不定。没有标识的导出（单独的命中着色器、
 * 库里的函数与子对象）允许重定义 [参考:
 * ext-src/DirectX-Specs/d3d/Raytracing.md:3795-3798]。已编译集合提供的导出按它在
 * 集合的导出表里有没有组判断。这一步排在翻译与建组之后、建管线之前，拒绝时后端一次
 * 也没收到。 */
static HRESULT
rtso_check_add_names(const char *where, struct d3d12_rt_state_object *so,
                     const struct d3d12_rt_export *exports,
                     const struct d3d12_rtso_desc *desc,
                     const struct rt_build *build,
                     const struct d3d12_rt_state_object *parent)
{
   unsigned i, j;

   for (i = 0; i < desc->export_count; i++) {
      bool has_identifier = exports[i].has_group;

      if (!has_identifier && build->srcs[i].kind == RT_EXPORT_LINKED) {
         const struct d3d12_rt_export *entry;
         unsigned ref_index = D3D12_RTSO_NONE;
         unsigned index = D3D12_RTSO_NONE;
         const int found = rtso_find_collection_export(
            where, so, (struct rt_build *)build, &desc->exports[i], &ref_index,
            &index);

         if (found < 0)
            return E_INVALIDARG;
         if (found == 0)
            continue; /* 分类那一处已写原因 */
         entry = d3d12_rt_state_object_export(build->refs[ref_index].object,
                                              index);
         has_identifier = entry != NULL && entry->has_group;
      }
      if (!has_identifier)
         continue;
      for (j = 0; j < parent->export_count; j++) {
         char name[96];

         if (parent->exports[j].name == NULL || exports[i].name == NULL ||
             wcscmp(parent->exports[j].name, exports[i].name) != 0)
            continue;
         d3d12_rtso_utf8_from_wide(exports[i].name, name, sizeof(name));
         rtso_log_reject_text(
            where, so, "addition export name conflict", E_INVALIDARG,
            "export \"%s\" of the portion being added has a shader identifier and "
            "the parent state object %p exports that name too (export %u); an "
            "added export that has a shader identifier needs a name of its own",
            name, (const void *)parent, j);
         return E_INVALIDARG;
      }
   }
   return S_OK;
}

SIZE_T APIENTRY
d3d12_rt_state_object_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_STATE_OBJECT_0054 *pArgs)
{
   const char *where = "pfnCalcPrivateStateObjectSize";
   struct d3d12_device *dev = hDevice.pDrvPrivate;
   struct d3d12_rtso_desc *desc;
   struct rt_build *build;
   HRESULT hr;

   if (dev == NULL) {
      d3d12_log_once(where, "null device",
                     "%s: invalid argument: hDevice is NULL, return 0 as the "
                     "private size and no state object can be created",
                     where);
      return 0;
   }

   desc = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*desc));
   if (desc == NULL) {
      d3d12_log_once(where, "out of memory",
                     "%s: %llu bytes for the state object description could "
                     "not be allocated, return 0 as the private size",
                     where, (unsigned long long)sizeof(*desc));
      return 0;
   }
   build = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*build));
   if (build == NULL) {
      d3d12_log_once(where, "out of memory",
                     "%s: %llu bytes for the collection table could not be "
                     "allocated, return 0 as the private size",
                     where, (unsigned long long)sizeof(*build));
      HeapFree(GetProcessHeap(), 0, desc);
      return 0;
   }

   hr = rtso_check(where, dev, pArgs, NULL, desc, build, NULL);
   if (hr != S_OK)
      rtso_log_inputs(where, dev, pArgs, NULL, NULL, "rejected");
   if (build->nodes != NULL)
      HeapFree(GetProcessHeap(), 0, build->nodes);
   HeapFree(GetProcessHeap(), 0, build);
   HeapFree(GetProcessHeap(), 0, desc);
   return hr == S_OK ? d3d12_rt_state_object_private_size() : 0;
}

/* 把合并表的内容按合并的次序编码进第 index × 32 字节。累加器 index 在返回前已经
 * 加一。 */
static void
rtso_encode_sampler(const struct d3d12_device *dev, void *map_ptr,
                    const D3D12DDI_STATIC_SAMPLER_0100 *desc, unsigned *index)
{
   void *dst = (unsigned char *)map_ptr +
               (size_t)*index * D3D12_BIND_HW_DESCRIPTOR_BYTES;

   d3d12_static_sampler_encode(dev, desc, dst);
   *index += 1;
}

/* 把合并后的静态采样器描述复制进对象：全局根签名的在前，各局部根签名子对象的块按
 * 次序接在后面，与 rtso_check_static_samplers 算出的次序相同。追加出来的对象的前半
 * 段直接复制父对象那一张表（父对象与子对象的全局段已由 rtso_check_static_samplers
 * 核对相同，追加部分的全局段因此不再重复放），后半段是追加部分自己的局部块。复制而
 * 不引用：追加之后父对象可以先销毁，这张表仍然可用。表在堆上，随对象一起释放。 */
static HRESULT
rtso_store_static_samplers(const char *where, struct d3d12_rt_state_object *so,
                           const struct d3d12_rtso_desc *desc,
                           const struct rt_build *build,
                           const struct d3d12_rt_state_object *parent)
{
   /* 追加时前面是父对象整张表；其余情形前面是本对象全局根签名的那几项。两种情形后
    * 面都接本对象各局部根签名的块。 */
   const unsigned base = parent != NULL ? parent->static_sampler_count
                                        : build->global_sampler_count;
   const unsigned count = base + build->local_sampler_total;
   const SIZE_T bytes = (SIZE_T)count * sizeof(*so->static_samplers);
   unsigned index = 0;
   unsigned i, j;

   so->static_sampler_count = 0;
   so->static_global_count = 0;
   so->static_global_mixed = build->global_samplers_mixed;
   if (build->global_samplers_mixed || count == 0)
      return S_OK;

   so->static_samplers = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes);
   if (so->static_samplers == NULL) {
      d3d12_log_once(where, "out of memory",
                     "%s: state object %p: %llu bytes for %u static sampler "
                     "description(s) could not be allocated, return E_OUTOFMEMORY "
                     "(0x8007000e)",
                     where, (void *)so, (unsigned long long)bytes, count);
      return E_OUTOFMEMORY;
   }

   if (parent != NULL) {
      if (base != 0) {
         memcpy(so->static_samplers, parent->static_samplers,
                (SIZE_T)base * sizeof(*so->static_samplers));
      }
      index = base;
      so->static_global_count = parent->static_global_count;
   } else {
      for (j = 0; j < build->global_sampler_count; j++) {
         const D3D12DDI_STATIC_SAMPLER_0100 *sampler =
            d3d12_root_signature_static_sampler(
               rtso_root_signature_at(desc, 0, true), j);

         if (sampler != NULL)
            so->static_samplers[index] = *sampler;
         index++;
      }
      so->static_global_count = build->global_sampler_count;
   }
   for (i = 0; i < desc->local_root_signature_count; i++) {
      const struct d3d12_root_signature *local =
         rtso_root_signature_at(desc, i, false);
      const unsigned local_count = rtso_sampler_count(local);

      for (j = 0; j < local_count; j++) {
         const D3D12DDI_STATIC_SAMPLER_0100 *sampler =
            d3d12_root_signature_static_sampler(local, j);

         if (sampler != NULL)
            so->static_samplers[index] = *sampler;
         index++;
      }
   }
   so->static_sampler_count = count;
   return S_OK;
}

/* 建状态对象自己的第 3 套（静态采样器集合）：一块 N × 32 字节的内嵌 GPU 内存并映
 * 射、清零，rtso_store_static_samplers 存下的那张表按次序编码写入，再经后端
 * heap_set_create 建集合。三样与根签名的静态采样器集合同一套写法
 * （d3d12_root_signature.c）。堆对象的存储与集合都在堆上分配（对象的私有内存只有
 * 固定头部），分配起点留在 static_heap_storage 供拆掉时释放。
 *
 * 没有局部静态采样器时三样都不建（只有全局静态采样器时也一样：派发用当前计算根签名
 * 的那一套，绑定号与内容都相同），回 S_OK，static_set 保持空。失败按相反次序收尾并
 * 回码：内存建立或映射失败回 E_OUTOFMEMORY，设备没有按架构函数表、后端没有建集合的
 * 入口或集合建立失败回 E_FAIL。 */
static HRESULT
rtso_create_static_samplers(const char *where, D3D12DDI_HDEVICE hDevice,
                            struct d3d12_rt_state_object *so)
{
   struct d3d12_device *dev = so->device;
   const struct d3d12_device_backend *backend = dev != NULL ? dev->backend : NULL;
   const unsigned count = so->static_sampler_count;
   const SIZE_T storage_bytes = d3d12_heap_private_size();
   D3D12DDI_HHEAP h_embedded;
   struct d3d12_heap *embedded;
   void *storage_raw;
   void *map_ptr = NULL;
   UINT64 gpu_address;
   void *set = NULL;
   unsigned index = 0;
   unsigned j;
   HRESULT hr;

   /* 没有局部静态采样器时不建这一套：派发时用当前计算根签名的那一套，它的绑定号
    * 与内容同这里要建的完全一样（全局根签名的采样器在两处都从 0 号起；派发按规范
    * 要求应用设的计算根签名与导出关联的全局根签名一致
    * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:955-963]），建第二份只多一次
    * GPU 内存分配与一个集合。 */
   if (count == so->static_global_count)
      return S_OK;

   if (dev == NULL || dev->arch_funcs == NULL ||
       dev->arch_funcs->pack_sampler == NULL || backend == NULL ||
       backend->heap_set_create == NULL) {
      d3d12_log_once(where, "static samplers unusable",
                     "%s: state object %p cannot build the static sampler set: "
                     "device %p, arch table %p, backend %p, heap_set_create %p, "
                     "return E_FAIL (0x80004005)",
                     where, (void *)so, (void *)dev,
                     dev != NULL ? (const void *)dev->arch_funcs : NULL,
                     (const void *)backend,
                     backend != NULL ? (const void *)backend->heap_set_create
                                     : NULL);
      return E_FAIL;
   }

   /* 堆对象存储按 16 字节对齐：多分配 16 字节再手工对齐。 */
   storage_raw = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                           storage_bytes + 16u);
   if (storage_raw == NULL) {
      d3d12_log_once(where, "no memory for the sampler heap",
                     "%s: state object %p: %llu bytes for the storage of the "
                     "static sampler set's heap object could not be allocated, "
                     "return E_OUTOFMEMORY (0x8007000e)",
                     where, (void *)so, (unsigned long long)storage_bytes);
      return E_OUTOFMEMORY;
   }
   embedded = (struct d3d12_heap *)
      (((uintptr_t)storage_raw + 15u) & ~(uintptr_t)15u);

   memset(&h_embedded, 0, sizeof(h_embedded));
   h_embedded.pDrvPrivate = embedded;
   hr = d3d12_heap_create_embedded(
      hDevice, h_embedded, (UINT64)count * D3D12_BIND_HW_DESCRIPTOR_BYTES,
      where, "ray tracing state object", so, false, &map_ptr);
   if (FAILED(hr)) {
      d3d12_log_once(where, "static samplers memory",
                     "%s: state object %p embedded GPU memory for %u static "
                     "sampler(s) is not created (HRESULT 0x%08x), return "
                     "E_OUTOFMEMORY (0x8007000e)",
                     where, (void *)so, count, (unsigned)hr);
      HeapFree(GetProcessHeap(), 0, storage_raw);
      return E_OUTOFMEMORY;
   }

   /* 映射到的内存已全部清零：集合里编号在 N 之外的绑定读到的都是空描述符。 */
   for (j = 0; j < count; j++)
      rtso_encode_sampler(dev, map_ptr, &so->static_samplers[j], &index);

   gpu_address = d3d12_heap_address(embedded);
   hr = backend->heap_set_create(dev, D3D12_BIND_SET_STATIC_SAMPLERS,
                                 gpu_address, map_ptr, count, &set);
   if (FAILED(hr) || set == NULL) {
      d3d12_log_once(where, "static samplers set create",
                     "%s: state object %p static sampler set create failed "
                     "(HRESULT 0x%08x): set %u, %u samplers, gpu 0x%llx, cpu "
                     "%p, the embedded GPU memory is released, return E_FAIL "
                     "(0x80004005)",
                     where, (void *)so, (unsigned)hr,
                     (unsigned)D3D12_BIND_SET_STATIC_SAMPLERS, count,
                     (unsigned long long)gpu_address, map_ptr);
      if (set != NULL && backend->heap_set_destroy != NULL)
         backend->heap_set_destroy(dev, set);
      d3d12_heap_destroy_embedded(hDevice, h_embedded);
      HeapFree(GetProcessHeap(), 0, storage_raw);
      return E_FAIL;
   }

   so->static_set = set;
   so->static_heap = embedded;
   so->static_heap_storage = storage_raw;
   so->static_heap_live = true;
   so->static_sampler_count = count;
   d3d12_log("%s: state object %p static sampler set created: set %u, %u "
             "samplers (%u global + %u local), %u bytes, gpu 0x%llx, cpu %p, "
             "set %p",
             where, (void *)so, (unsigned)D3D12_BIND_SET_STATIC_SAMPLERS, count,
             so->static_global_count, count - so->static_global_count,
             (unsigned)(count * D3D12_BIND_HW_DESCRIPTOR_BYTES),
             (unsigned long long)gpu_address, map_ptr, set);
   return S_OK;
}

/* 拆掉状态对象自己的第 3 套：先经后端 heap_set_destroy 交回集合，再解除映射并销毁
 * 内嵌 GPU 内存，最后释放堆对象存储。没有建成过时什么也不做。 */
static void
rtso_destroy_static_samplers(D3D12DDI_HDEVICE hDevice,
                             struct d3d12_rt_state_object *so)
{
   struct d3d12_device *dev = so->device;

   if (so->static_set != NULL) {
      if (dev != NULL && dev->backend != NULL &&
          dev->backend->heap_set_destroy != NULL) {
         dev->backend->heap_set_destroy(dev, so->static_set);
      } else {
         d3d12_log_once("d3d12_rt_state_object_destroy", "no set destroy",
                        "state object %p cannot release the static sampler set "
                        "%p: the backend table of device %p has no heap set "
                        "destroy entry, the set stays allocated",
                        (void *)so, so->static_set, (void *)dev);
      }
      so->static_set = NULL;
   }
   if (so->static_heap_live) {
      D3D12DDI_HHEAP h_embedded;

      memset(&h_embedded, 0, sizeof(h_embedded));
      h_embedded.pDrvPrivate = so->static_heap;
      d3d12_heap_destroy_embedded(hDevice, h_embedded);
      so->static_heap_live = false;
      so->static_heap = NULL;
   }
   if (so->static_heap_storage != NULL) {
      HeapFree(GetProcessHeap(), 0, so->static_heap_storage);
      so->static_heap_storage = NULL;
   }
   if (so->static_samplers != NULL) {
      HeapFree(GetProcessHeap(), 0, so->static_samplers);
      so->static_samplers = NULL;
   }
   so->static_sampler_count = 0;
   so->static_global_count = 0;
}

/* 管线配置的 DDI 标志换成中立描述的 create_flags：两个跳过图元的标志各换成同值的
 * Vulkan 位（d3d12_device.h 的 D3D12_RT_CREATE_*，与 Vulkan 同值由
 * d3d12_device_panvk.c 的编译期断言核对），不透明度微图一项（DDI 的 0x400）换成
 * Vulkan 的 bit 24（两个取值不同，按名字换，不按位掩码下传）。按 _0054 读时 flags
 * 为 0，换出 0。 */
static uint32_t
rtso_create_flags(unsigned flags)
{
   uint32_t out = 0;

   if ((flags & (unsigned)D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_TRIANGLES) != 0)
      out |= D3D12_RT_CREATE_SKIP_TRIANGLES;
   if ((flags &
        (unsigned)D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_PROCEDURAL_PRIMITIVES) !=
       0)
      out |= D3D12_RT_CREATE_SKIP_AABBS;
   if ((flags &
        (unsigned)D3D12DDI_RAYTRACING_PIPELINE_FLAG_ALLOW_OPACITY_MICROMAPS_0110) !=
       0)
      out |= D3D12_RT_CREATE_OPACITY_MICROMAP;
   return out;
}

/* 经后端表建一条管线（集合与追加的管线是库），失败时写一行原因并回码。step 是这一步
 * 的名字（库、最终管线），写进原因并作为同一原因去重的键。 */
static HRESULT
rtso_backend_pipeline_create(const char *where, struct d3d12_rt_state_object *so,
                             const struct d3d12_rt_pipeline_desc *desc,
                             const char *step, void **out_pipeline)
{
   struct d3d12_device *dev = so->device;
   HRESULT hr = dev->backend->rt->rt_pipeline_create(dev, desc, out_pipeline);

   if (hr != S_OK) {
      d3d12_log_once(where, step,
                     "%s: state object %p rejected: the backend could not create "
                     "the %s (%u stage(s), %u group(s), %u linked librar(ies), "
                     "max recursion depth %u), return 0x%08x",
                     where, (void *)so, step, desc->stage_count, desc->group_count,
                     desc->library_count, desc->max_recursion_depth,
                     (unsigned)hr);
   }
   return hr;
}

/* 交回对象的两条后端管线：最终管线（或是集合的库）在前，带追加的管线那条库在后。
 * 建成本对象时已按这个次序建出，拆的时候倒过来，与规范"子对象不引用父对象的驱动
 * 对象"的用法一致（追加时链接的是这里的库，由追加出来的对象自己保住）。没有库时只
 * 交回一条。 */
static void
rtso_destroy_pipelines(const char *where, struct d3d12_rt_state_object *so,
                       struct d3d12_device *dev)
{
   void *pipelines[2];
   unsigned count = 0;
   unsigned i;

   if (so->pipeline != NULL)
      pipelines[count++] = so->pipeline;
   if (so->library != NULL)
      pipelines[count++] = so->library;
   for (i = 0; i < count; i++) {
      if (dev != NULL && dev->backend != NULL &&
          dev->backend->rt->rt_pipeline_destroy != NULL) {
         dev->backend->rt->rt_pipeline_destroy(dev, pipelines[i]);
      } else {
         d3d12_log_once(where, "no ray tracing pipeline destroy",
                        "%s: state object %p cannot release the ray tracing "
                        "%s %p: the backend table of device %p has no destroy "
                        "entry, it stays allocated",
                        where, (void *)so, i == 0 ? "pipeline" : "library",
                        pipelines[i], (void *)dev);
      }
   }
   so->pipeline = NULL;
   so->library = NULL;
}

/* 建立的公共部分：pfnCreateStateObject（parent 为空）与 pfnAddToStateObject（parent
 * 是父对象）共用。
 *
 * 追加时导出表的前面是父对象的导出项（名字与修饰名指针照抄：父对象的 DDI 描述由运行
 * 时随子对象保住 [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:9659-9671]，阶段、
 * 标识与组里着色器的分布同样照抄，组号换成它在子对象最终管线里的组号），后面是追加
 * 部分自己那份（下标从 base 起，见下面 exports 与 shader_mask 的用法）。库 L_C 多链接
 * 一条父对象的库 L_P：组号次序因此是追加部分自己的组在前、L_P 的组接在后面、追加部分
 * 引用的已编译集合的库最后。栈大小一律按导出的组号对最终管线量；当前管线栈大小取父对
 * 象此刻的值，按公式算出的缺省值只写进建成行。 */
static HRESULT
rtso_create_common(const char *where, D3D12DDI_HDEVICE hDevice,
                   const D3D12DDIARG_CREATE_STATE_OBJECT_0054 *pArgs,
                   D3D12DDI_HSTATEOBJECT_0054 hStateObject,
                   const struct d3d12_rt_state_object *parent)
{
   struct d3d12_device *dev = hDevice.pDrvPrivate;
   struct d3d12_rt_state_object *so = hStateObject.pDrvPrivate;
   struct d3d12_rtso_desc *desc = NULL;
   struct rt_build *build = NULL;
   struct d3d12_rt_set_layouts layouts;
   struct d3d12_rt_pipeline_desc pipeline_desc;
   /* 带追加的光追管线第二步（最终管线）链接的那一条库，长度恒为 1。 */
   const void *self_library[1];
   /* 追加时父对象的导出项占导出表的前 base 项；exports 与 shader_mask 指向本对象自己
    * 那一段，逐导出的各步按它们写，下标因此与整理结果的导出表一致。 */
   const unsigned base = parent != NULL ? parent->export_count : 0;
   struct d3d12_rt_export *exports = NULL;
   unsigned char *shader_mask = NULL;
   uint64_t default_stack = 0;
   bool deferred = false;
   bool addable = false;
   unsigned push_constant_size = 0;
   unsigned group_src_slots;
   HRESULT hr;
   unsigned i;

   if (so == NULL) {
      d3d12_log_once(where, "null private memory",
                     "%s: invalid argument: hStateObject.pDrvPrivate is NULL, "
                     "device %p, E_INVALIDARG (0x80070057) returned to the "
                     "runtime", where, (void *)dev);
      return E_INVALIDARG;
   }
   /* 运行时的私有内存里可能是上一轮的内容：先按未建成处理，失败时销毁入口据此
    * 拒绝，不会去拆不存在的管线。 */
   memset(so, 0, sizeof(*so));
   if (dev == NULL) {
      d3d12_log_once(where, "null device",
                     "%s: invalid argument: hDevice is NULL, state object %p, "
                     "return E_FAIL (0x80004005); no object is built", where,
                     (void *)so);
      return E_FAIL;
   }

   desc = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*desc));
   build = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*build));
   if (desc == NULL || build == NULL) {
      d3d12_log_once(where, "out of memory",
                     "%s: %llu bytes for the state object description and %llu "
                     "bytes for its collection table could not be allocated, "
                     "state object %p, return E_OUTOFMEMORY (0x8007000e)",
                     where, (unsigned long long)sizeof(*desc),
                     (unsigned long long)sizeof(*build), (void *)so);
      hr = E_OUTOFMEMORY;
      goto out;
   }

   hr = rtso_check(where, dev, pArgs, so, desc, build, parent);
   if (hr != S_OK)
      goto out;

   /* 导出表与几张临时表。上限由规则头给（每类 256 项），这里按实际个数分配：追加时
    * 多出父对象那 base 项。 */
   {
      const unsigned count = desc->export_count != 0 ? desc->export_count : 1;
      const unsigned total = base + desc->export_count;

      so->type = desc->type;
      so->device = dev;
      so->export_count = total;
      so->exports = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                              (SIZE_T)total * sizeof(*so->exports));
      so->identifier_ptrs = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                      (SIZE_T)(total != 0 ? total : 1) *
                                         sizeof(*so->identifier_ptrs));
      so->shader_mask = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                  (SIZE_T)(base + count) *
                                     sizeof(*so->shader_mask));
      build->srcs = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                              (SIZE_T)count * sizeof(*build->srcs));
      build->translated = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                    (SIZE_T)count * sizeof(*build->translated));
      build->stages = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                (SIZE_T)count * sizeof(*build->stages));
      build->groups = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                (SIZE_T)count * sizeof(*build->groups));
      build->stage_index =
         HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                   (SIZE_T)count * sizeof(*build->stage_index));
      group_src_slots = desc->export_count;
      for (i = 0; i < build->ref_count; i++) {
         if (build->refs[i].merged || build->refs[i].object->partial)
            group_src_slots += build->refs[i].object->desc->hit_group_count;
      }
      build->group_srcs = HeapAlloc(
         GetProcessHeap(), HEAP_ZERO_MEMORY,
         (SIZE_T)(group_src_slots != 0 ? group_src_slots : 1) *
            sizeof(*build->group_srcs));
      build->libraries = HeapAlloc(
         GetProcessHeap(), HEAP_ZERO_MEMORY,
         (SIZE_T)(desc->collection_count + 1) * sizeof(*build->libraries));
      if (so->exports == NULL || so->identifier_ptrs == NULL ||
          so->shader_mask == NULL ||
          build->srcs == NULL || build->translated == NULL ||
          build->stages == NULL || build->groups == NULL ||
          build->stage_index == NULL || build->group_srcs == NULL ||
          build->libraries == NULL) {
         d3d12_log_once(where, "out of memory",
                        "%s: the export table for %u exports could not be "
                        "allocated, state object %p, return E_OUTOFMEMORY "
                        "(0x8007000e)",
                        where, desc->export_count, (void *)so);
         hr = E_OUTOFMEMORY;
         goto out;
      }
   }
   exports = so->exports + base;
   shader_mask = so->shader_mask + base;
   /* 父对象的导出项原样抄进导出表的前面：名字与修饰名指针指向父对象的 DDI 描述（运行
    * 时随子对象保住），阶段、标识与组里着色器的分布照抄，组号在下面按 L_C 的组数挪。 */
   for (i = 0; i < base; i++) {
      so->exports[i] = parent->exports[i];
      so->identifier_ptrs[i] =
         parent->identifier_ptrs != NULL && parent->identifier_ptrs[i] != NULL
            ? parent->identifier_ptrs[i]
            : parent->exports[i].identifier;
      so->shader_mask[i] =
         parent->shader_mask != NULL ? parent->shader_mask[i] : 0;
   }
   if (parent != NULL) {
      if (!rtso_retain_id_block(so, parent->own_ids)) {
         hr = E_OUTOFMEMORY;
         goto out;
      }
      for (i = 0; i < parent->retained_id_count; i++) {
         if (!rtso_retain_id_block(so, parent->retained_ids[i])) {
            hr = E_OUTOFMEMORY;
            goto out;
         }
      }
   }
   for (i = 0; i < desc->export_count; i++) {
      /* 组号与标识在后端交回之后填；名字与修饰名先放好。 */
      exports[i].name = desc->exports[i].name;
      exports[i].mangled = desc->exports[i].mangled;
      build->stage_index[i] = D3D12_RTSO_NONE;
   }

   /* 延迟编译的集合：缺配置或没有任何已解析导出时整份延后、不建库；仍有已解析导出时
    * 仅把已解析的部分编成库（partial），未解析导出留待引用它的状态对象补齐并编译
    * [参考: ext-src/vkd3d-proton/libs/vkd3d/raytracing_pipeline.c:689-884]。 */
   deferred = desc->type == D3D12DDI_STATE_OBJECT_TYPE_COLLECTION &&
              rtso_collection_fully_deferred(desc);
   if (!deferred) {
      const bool partial_collection =
         desc->type == D3D12DDI_STATE_OBJECT_TYPE_COLLECTION &&
         rtso_collection_deferred(desc);
      struct d3d12_rtso_result result;

      hr = rtso_classify_exports(where, so, desc, build, partial_collection);
      if (hr != S_OK)
         goto out;
      hr = rtso_translate_exports(where, so, exports, desc, build);
      if (hr != S_OK)
         goto out;

      /* 命中组各位置上的着色器阶段要与位置相符（任意命中位置是任意命中阶段等）。
       * 部分编译的集合只核对已解析的命中组。 */
      if (desc->hit_group_count != 0) {
         if (!partial_collection) {
            if (!d3d12_rtso_check_export_stages(desc, &result)) {
               hr = rtso_hr(result.code);
               rtso_log_reject(where, pArgs, so, &result, hr);
               goto out;
            }
         } else {
            static const enum d3d12_rtso_name_kind kinds[3] = {
               D3D12_RTSO_NAME_ANY_HIT,
               D3D12_RTSO_NAME_CLOSEST_HIT,
               D3D12_RTSO_NAME_INTERSECTION,
            };

            for (i = 0; i < desc->hit_group_count; i++) {
               const struct d3d12_rtso_hit_group *group = &desc->hit_groups[i];
               const unsigned indices[3] = { group->any_hit, group->closest_hit,
                                             group->intersection };
               unsigned k;

               if (!rtso_hit_group_is_resolved(desc, i))
                  continue;
               for (k = 0; k < 3; k++) {
                  const enum d3d12_rtso_stage want =
                     d3d12_rtso_stage_of_name_kind(kinds[k]);

                  if (indices[k] == D3D12_RTSO_NONE)
                     continue;
                  if (desc->exports[indices[k]].stage != want) {
                     char gname[96];
                     char sname[96];

                     d3d12_rtso_utf8_from_wide(group->desc->HitGroupExport,
                                               gname, sizeof(gname));
                     d3d12_rtso_utf8_from_wide(desc->exports[indices[k]].name,
                                               sname, sizeof(sname));
                     rtso_log_reject_text(
                        where, so, "hit group stage mismatch", E_INVALIDARG,
                        "hit group \"%s\" imports \"%s\" as its %s shader, but "
                        "that export's stage is %s",
                        gname, sname, d3d12_rtso_name_kind_text(kinds[k]),
                        d3d12_rtso_stage_text(desc->exports[indices[k]].stage));
                     hr = E_INVALIDARG;
                     goto out;
                  }
               }
            }
         }
      }

      hr = rtso_collect_group_sources(where, so, exports, desc, build,
                                      partial_collection);
      if (hr != S_OK)
         goto out;
      hr = rtso_fill_groups(where, so, exports, shader_mask, build);
      if (hr != S_OK)
         goto out;
      so->partial = partial_collection;

      /* 追加部分带标识的导出不能与父对象的导出重名（排在翻译之后：标识有没有要按
       * 阶段与命中组定）。 */
      if (parent != NULL) {
         hr = rtso_check_add_names(where, so, exports, desc, build, parent);
         if (hr != S_OK)
            goto out;
      }

      /* 四套描述符集布局与推常量范围的字节数：布局取设备的内部绑定布局，推常量按
       * 全局根签名里最大的推常量双字数（所有导出共用一条管线布局）。 */
      memset(&layouts, 0, sizeof(layouts));
      /* 四套布局由 d3d12_shader_panvk.c 在建设备的第五步登记，随设备存在，经后端
       * 表的 binding_layouts_get 取（d3d12_device.h）。取不到时只有一种情形：这一档
       * 设备不建内部逻辑设备（单测的假后端替换了那一步）；表项为空（不带 PanVK 的
       * 档）与取不到同样处理。此时四个句柄按空指针交下，后端写原因拒绝，建管线
       * 失败。 */
      if (dev->backend == NULL || dev->backend->binding_layouts_get == NULL ||
          !dev->backend->binding_layouts_get(
             dev, (struct panvk_d3d12_binding_layouts *)&layouts)) {
         d3d12_log_once(where, "no binding layouts",
                        "%s: state object %p: the device %p has no internal "
                        "binding layouts registered; the four descriptor set "
                        "layouts are passed as NULL", where, (void *)so,
                        (void *)dev);
      }
      for (i = 0; i < desc->global_root_signature_count; i++) {
         struct d3d12_root_signature_layout layout;
         const struct d3d12_root_signature *rs =
            (const struct d3d12_root_signature *)
               desc->global_root_signatures[i].handle.pDrvPrivate;

         d3d12_root_signature_get_layout(rs, &layout);
         if (layout.push_constant_dwords * 4u > push_constant_size)
            push_constant_size = layout.push_constant_dwords * 4u;
      }

      /* 已编译的集合按库链接：它们不重新翻译，由自己的管线库提供组与标识。组号按
       * 各库在本对象最终管线里的位置累加：自己的组在前，各库的组按链接次序接在后
       * 面（PanVK 把库的组接在自己的组之后，库链接库时逐层接在后面）。
       *
       * 追加时父对象的库 L_P 是第一个链接的库：它的组接在追加部分自己的组之后，父
       * 对象那 base 项导出的组号因此都加本对象的组数；集合的库接在 L_P 之后。 */
      build->library_count = 0;
      if (parent != NULL) {
         if (parent->library == NULL) {
            rtso_log_reject_text(
               where, so, "parent without a library", E_FAIL,
               "the parent state object %p has no library to link (library NULL); "
               "an addable ray tracing pipeline is built as a library plus the "
               "final pipeline that links it",
               (const void *)parent);
            hr = E_FAIL;
            goto out;
         }
         build->libraries[build->library_count++] = parent->library;
         so->library_group_count =
            build->group_count + parent->library_group_count;
         for (i = 0; i < base; i++) {
            if (so->exports[i].has_group)
               so->exports[i].group += build->group_count;
         }
      } else {
         so->library_group_count = build->group_count;
      }
      for (i = 0; i < build->ref_count; i++) {
         bool has_linked = false;
         unsigned j;

         if (build->refs[i].merged)
            continue;
         for (j = 0; j < desc->export_count; j++) {
            if (build->srcs[j].kind == RT_EXPORT_LINKED &&
                build->srcs[j].ref == &build->refs[i]) {
               has_linked = true;
               break;
            }
         }
         if (!has_linked)
            continue;
         build->libraries[build->library_count++] =
            build->refs[i].object->pipeline;
         if (build->libraries[build->library_count - 1] == NULL) {
            rtso_log_reject_text(
               where, so, "linked collection without a library", E_FAIL,
               "existing collection subobject %u is compiled but has no library "
               "(pipeline NULL)",
               build->refs[i].entry->subobject_index);
            hr = E_FAIL;
            goto out;
         }
         build->library_group_base[i] = so->library_group_count;
         so->library_group_count += build->refs[i].object->library_group_count;
      }

      /* 追加出来的库同时容纳父对象与追加部分的推常量范围：取两侧的最大值。 */
      if (parent != NULL && parent->push_constant_size > push_constant_size)
         push_constant_size = parent->push_constant_size;

      memset(&pipeline_desc, 0, sizeof(pipeline_desc));
      pipeline_desc.stage_count = build->stage_count;
      pipeline_desc.stages = build->stages;
      pipeline_desc.group_count = build->group_count;
      pipeline_desc.groups = build->groups;
      pipeline_desc.max_recursion_depth =
         desc->pipeline_config.max_trace_recursion_depth;
      pipeline_desc.is_library =
         desc->type == D3D12DDI_STATE_OBJECT_TYPE_COLLECTION;
      pipeline_desc.library_count = build->library_count;
      pipeline_desc.libraries =
         build->library_count != 0 ? build->libraries : NULL;
      pipeline_desc.push_constant_size = push_constant_size;
      pipeline_desc.max_payload_size = desc->shader_config.payload_size;
      pipeline_desc.max_hit_attribute_size = desc->shader_config.attribute_size;
      pipeline_desc.create_flags =
         rtso_create_flags(desc->pipeline_config.flags);
      /* 带 ALLOW_STATE_OBJECT_ADDITIONS 的光追管线建成"库加自链接"两步（集合上的
       * 这一位是另一种含义，不改变集合的建法）。 */
      addable = desc->type == D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE &&
                desc->allow_additions;
      for (i = 0; i < D3D12_RT_PIPELINE_SET_COUNT; i++)
         pipeline_desc.set_layouts[i] =
            (const void *)(uintptr_t)layouts.set_layouts[i];

      /* 非库管线至少要有一个组：没有组的管线没有标识，也派发不了。走到这里且没有
       * 链接进来的库时，状态对象既没有组也没有库。 */
      if (!pipeline_desc.is_library && build->group_count == 0 &&
          build->library_count == 0) {
         rtso_log_reject_text(
            where, so, "no shader group", E_INVALIDARG,
            "the state object of type %u has no shader group: %u export(s) and "
            "none of them is a raygen, miss, callable or hit group",
            (unsigned)desc->type, desc->export_count);
         hr = E_INVALIDARG;
         goto out;
      }

      if (dev->backend == NULL || dev->backend->rt->rt_pipeline_create == NULL) {
         d3d12_log_once(where, "no ray tracing pipeline entry",
                        "%s: state object %p rejected: the backend table of "
                        "device %p has no ray tracing pipeline create entry, "
                        "return E_FAIL (0x80004005); nothing is built", where,
                        (void *)so, (void *)dev);
         hr = E_FAIL;
         goto out;
      }

      if (addable) {
         /* 第一步：库。描述与第三阶段的光追管线相同（自己的阶段与组，加上已编译的
          * 集合的库），只把 is_library 置真：库不编译，组句柄仍然分配。 */
         pipeline_desc.is_library = true;
         hr = rtso_backend_pipeline_create(where, so, &pipeline_desc,
                                           "ray tracing pipeline library",
                                           &so->library);
         if (hr != S_OK)
            goto out;

         /* 第二步：最终管线。自己没有阶段与组，只链接上一步的库；派发用的就是这一
          * 条，它按整条管线编译一次。 */
         self_library[0] = so->library;
         pipeline_desc.is_library = false;
         pipeline_desc.stage_count = 0;
         pipeline_desc.stages = NULL;
         pipeline_desc.group_count = 0;
         pipeline_desc.groups = NULL;
         pipeline_desc.library_count = 1;
         pipeline_desc.libraries = self_library;
         hr = rtso_backend_pipeline_create(
            where, so, &pipeline_desc,
            "ray tracing pipeline that links its own addable library",
            &so->pipeline);
      } else {
         hr = rtso_backend_pipeline_create(
            where, so, &pipeline_desc,
            pipeline_desc.is_library ? "ray tracing pipeline library"
                                     : "ray tracing pipeline",
            &so->pipeline);
      }
      /* 译出的码流由建管线读走，此后不再需要：先放掉，失败路径同样放掉。 */
      for (i = 0; i < desc->export_count; i++)
         d3d12_shader_dxil_output_free(&build->translated[i]);
      if (hr != S_OK)
         goto out;
      so->compiled = true;

      /* 组句柄就是 D3D12 的着色器标识：一次取全部组，按组号抄进导出表。带追加的
       * 管线取的是库里的那一份（追加时链接的是库，规范要求从库取出的句柄在链接它
       * 的管线里逐位相同，PanVK 链接时沿用库里的句柄）。 */
      if (build->group_count != 0) {
         const unsigned handle_bytes =
            build->group_count * D3D12_RT_IDENTIFIER_BYTES;
         void *handle_source =
            so->library != NULL ? so->library : so->pipeline;

         build->handles =
            HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, handle_bytes);
         if (build->handles == NULL) {
            d3d12_log_once(where, "out of memory",
                           "%s: %u bytes for %u shader group handle(s) could "
                           "not be allocated, state object %p, return "
                           "E_OUTOFMEMORY (0x8007000e)",
                           where, handle_bytes, build->group_count, (void *)so);
            hr = E_OUTOFMEMORY;
            goto out;
         }
         if (dev->backend->rt->rt_pipeline_group_handles == NULL) {
            d3d12_log_once(where, "no group handle entry",
                           "%s: state object %p rejected: the backend table of "
                           "device %p has no shader group handle entry, return "
                           "E_FAIL (0x80004005)", where, (void *)so, (void *)dev);
            hr = E_FAIL;
            goto out;
         }
         hr = dev->backend->rt->rt_pipeline_group_handles(
            dev, handle_source, 0, build->group_count, build->handles,
            handle_bytes);
         if (hr != S_OK) {
            d3d12_log_once(where, "group handles failed",
                           "%s: state object %p rejected: the backend could not "
                           "read the handles of %u shader group(s), return "
                           "0x%08x",
                           where, (void *)so, build->group_count, (unsigned)hr);
            goto out;
         }
         /* 本对象自建的组句柄存进引用计数标识块，并同步抄进导出表：集合被链接或父对象
          * 被 AddToStateObject 追加时沿用同一标识块地址，实现标识指针不变性 [参考:
          * ext-src/DirectX-Specs/d3d/Raytracing.md:3774, 9657-9668]。 */
         so->own_ids = rt_id_block_create(build->group_count);
         if (so->own_ids == NULL) {
            hr = E_OUTOFMEMORY;
            goto out;
         }
         memcpy(so->own_ids->ids, build->handles, handle_bytes);
         for (i = 0; i < desc->export_count; i++) {
            if (!exports[i].has_group)
               continue;
            memcpy(exports[i].identifier,
                   so->own_ids->ids[exports[i].group],
                   D3D12_RT_IDENTIFIER_BYTES);
            so->identifier_ptrs[base + i] = so->own_ids->ids[exports[i].group];
         }
      }

      /* 链接进来的集合库提供的导出：标识指针与组号沿用集合里那一份的换算结果。栈大小
       * 与自己的导出同一条路量（见下一段），不抄集合里的值。 */
      hr = rtso_copy_linked_exports(where, so, exports,
                                    so->identifier_ptrs + base, shader_mask,
                                    desc, build);
      if (hr != S_OK)
         goto out;

      /* 组栈大小：一律按导出的组号对最终管线量。通用组量 general，命中组按它有的
       * 位置各量一次（组里没有那个着色器的位置不问，后端对那种位置回 0）；组里没有
       * 的位置保持 0。取不到时后端回 0，不写原因。追加时父对象那些导出也重新量：它们
       * 在子对象最终管线里的组号变了，而 PanVK 对库管线回答的组栈大小恒为 0。 */
      if (dev->backend->rt->rt_pipeline_group_stack_size != NULL) {
         for (i = 0; i < so->export_count; i++) {
            struct d3d12_rt_export *entry = &so->exports[i];
            unsigned kind;

            if (!entry->has_group)
               continue;
            for (kind = (unsigned)D3D12_RT_GROUP_SHADER_GENERAL;
                 kind <= (unsigned)D3D12_RT_GROUP_SHADER_INTERSECTION; kind++) {
               if ((so->shader_mask[i] & (1u << kind)) == 0)
                  continue;
               entry->stack_size[kind] =
                  dev->backend->rt->rt_pipeline_group_stack_size(
                     dev, so->pipeline, entry->group, kind);
            }
         }
      } else {
         d3d12_log_once(where, "no group stack size entry",
                        "%s: state object %p: the backend table of device %p has "
                        "no shader group stack size entry; the default pipeline "
                        "stack size is computed from zero",
                        where, (void *)so, (void *)dev);
      }

      /* 状态对象自己的第 3 套：有局部静态采样器时建，派发时用它代替当前计算根签
       * 名的那一套（d3d12_cmd_rays.c 的光追派发）。追加时表的开头是父对象那一份。 */
      hr = rtso_store_static_samplers(where, so, desc, build, parent);
      if (hr != S_OK)
         goto out;
      hr = rtso_create_static_samplers(where, hDevice, so);
      if (hr != S_OK)
         goto out;

      /* 已编译集合记下各局部根签名建库时的静态采样器块起点，供引用方判断是否移位。 */
      if (desc->type == D3D12DDI_STATE_OBJECT_TYPE_COLLECTION &&
          desc->local_root_signature_count != 0) {
         const SIZE_T base_bytes =
            (SIZE_T)desc->local_root_signature_count *
            sizeof(*so->local_sampler_bases);

         so->local_sampler_bases =
            HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, base_bytes);
         if (so->local_sampler_bases == NULL) {
            hr = E_OUTOFMEMORY;
            goto out;
         }
         memcpy(so->local_sampler_bases, build->local_sampler_base, base_bytes);
         so->local_sampler_base_count = desc->local_root_signature_count;
      }

      /* 两个配置与推常量范围留在对象里供追加比较（整理结果只留给集合）。 */
      so->config_flags = (unsigned)desc->config_flags;
      so->max_trace_recursion_depth =
         desc->pipeline_config.max_trace_recursion_depth;
      so->payload_size = desc->shader_config.payload_size;
      so->attribute_size = desc->shader_config.attribute_size;
      so->pipeline_flags = desc->pipeline_config.flags;
      so->push_constant_size = push_constant_size;

      /* 光追管线的栈大小建成时按规范公式算成缺省值（pfnSetPipelineStackSize 之后
       * 是新设的值）；集合没有管线栈大小（回 0）。追加出来的对象取父对象此刻的值，
       * 按公式算出的那个数只写进建成行 [参考:
       * ext-src/DirectX-Specs/d3d/Raytracing.md:3782]。 */
      if (desc->type == D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE) {
         default_stack = rtso_default_stack_size(
            so, desc->pipeline_config.max_trace_recursion_depth);
         so->stack_size = parent != NULL ? parent->stack_size : default_stack;
      } else {
         default_stack = 0;
         so->stack_size = 0;
      }

      if (parent != NULL) {
         d3d12_log(
            "%s: state object %p created: parent %p, inherited exports %u, new "
            "exports %u, stages %u, groups %u, linked libraries %u, merged "
            "collections %u, static samplers %u, max recursion depth %u, "
            "pipeline flags 0x%x, payload %u bytes, attribute %u bytes, push %u "
            "bytes, default stack %llu bytes, current stack %llu bytes, library "
            "groups %u, pipeline %p, library %p",
            where, (void *)so, (const void *)parent, base, desc->export_count,
            build->stage_count, build->group_count, build->library_count,
            build->merged_count, so->static_sampler_count,
            desc->pipeline_config.max_trace_recursion_depth,
            pipeline_desc.create_flags, desc->shader_config.payload_size,
            desc->shader_config.attribute_size, push_constant_size,
            (unsigned long long)default_stack,
            (unsigned long long)so->stack_size, so->library_group_count,
            so->pipeline, so->library);
      } else {
         d3d12_log(
            "%s: state object %p created: %s, exports %u, stages %u, groups %u, "
            "linked libraries %u, merged collections %u, static samplers %u, max "
            "recursion depth %u, pipeline flags 0x%x, payload %u bytes, attribute "
            "%u bytes, push %u bytes, default stack %llu bytes, library groups %u, "
            "pipeline %p, library %p, state object flags 0x%x, additions %s, "
            "two step pipeline %s",
            where, (void *)so,
            pipeline_desc.is_library ? "collection library"
                                     : "raytracing pipeline",
            so->export_count, build->stage_count, build->group_count,
            build->library_count, build->merged_count, so->static_sampler_count,
            desc->pipeline_config.max_trace_recursion_depth,
            pipeline_desc.create_flags, desc->shader_config.payload_size,
            desc->shader_config.attribute_size, push_constant_size,
            (unsigned long long)so->stack_size, so->library_group_count,
            so->pipeline, so->library, (unsigned)desc->config_flags,
            desc->allow_additions ? "accepted" : "not given",
            addable ? "built as a library plus a final pipeline" : "built as one");
      }
   } else {
      d3d12_log("%s: state object %p created: collection deferred, exports %u, "
                "kept for the state object that references it",
                where, (void *)so, so->export_count);
   }

   rtso_log_inputs(where, dev, pArgs, so, (const void *)parent, "created");

   /* 集合保留整理结果：引用它的状态对象要按它翻译导出的着色器、并入它的子对象。
    * 子对象本身在集合同寿期间有效，运行时保证引用期间集合不被销毁
    * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:9651-9660]。 */
   if (desc->type == D3D12DDI_STATE_OBJECT_TYPE_COLLECTION) {
      so->desc = desc;
      desc = NULL;
   }
   so->magic = D3D12_RT_STATE_OBJECT_MAGIC;
   hr = S_OK;

out:
   /* 失败时按相反次序收尾：翻译的码流、第 3 套、后端管线、导出表。 */
   if (build != NULL) {
      unsigned j;

      if (build->translated != NULL && desc != NULL) {
         for (j = 0; j < desc->export_count; j++)
            d3d12_shader_dxil_output_free(&build->translated[j]);
      }
      if (build->handles != NULL)
         HeapFree(GetProcessHeap(), 0, build->handles);
      if (build->libraries != NULL)
         HeapFree(GetProcessHeap(), 0, build->libraries);
      if (build->group_srcs != NULL)
         HeapFree(GetProcessHeap(), 0, build->group_srcs);
      if (build->stage_index != NULL)
         HeapFree(GetProcessHeap(), 0, build->stage_index);
      if (build->groups != NULL)
         HeapFree(GetProcessHeap(), 0, build->groups);
      if (build->stages != NULL)
         HeapFree(GetProcessHeap(), 0, build->stages);
      if (build->translated != NULL)
         HeapFree(GetProcessHeap(), 0, build->translated);
      if (build->srcs != NULL)
         HeapFree(GetProcessHeap(), 0, build->srcs);
      if (build->nodes != NULL)
         HeapFree(GetProcessHeap(), 0, build->nodes);
   }
   if (hr != S_OK) {
      rtso_log_inputs(where, dev, pArgs, so, (const void *)parent, "rejected");
      rtso_destroy_static_samplers(hDevice, so);
      rtso_destroy_pipelines(where, so, dev);
      rtso_release_id_blocks(so);
      if (so->exports != NULL) {
         HeapFree(GetProcessHeap(), 0, so->exports);
         so->exports = NULL;
      }
      if (so->shader_mask != NULL) {
         HeapFree(GetProcessHeap(), 0, so->shader_mask);
         so->shader_mask = NULL;
      }
      if (so->local_sampler_bases != NULL) {
         HeapFree(GetProcessHeap(), 0, so->local_sampler_bases);
         so->local_sampler_bases = NULL;
      }
      so->local_sampler_base_count = 0;
      so->export_count = 0;
      so->device = NULL;
      so->type = (D3D12DDI_STATE_OBJECT_TYPE)0;
      so->stack_size = 0;
      so->library_group_count = 0;
      so->config_flags = 0;
      so->max_trace_recursion_depth = 0;
      so->payload_size = 0;
      so->attribute_size = 0;
      so->pipeline_flags = 0;
      so->push_constant_size = 0;
      so->compiled = false;
      so->partial = false;
      so->static_global_mixed = false;
   }
   if (build != NULL)
      HeapFree(GetProcessHeap(), 0, build);
   if (desc != NULL)
      HeapFree(GetProcessHeap(), 0, desc);
   return hr;
}

HRESULT APIENTRY
d3d12_rt_state_object_create(D3D12DDI_HDEVICE hDevice,
                             const D3D12DDIARG_CREATE_STATE_OBJECT_0054 *pArgs,
                             D3D12DDI_HSTATEOBJECT_0054 hStateObject,
                             D3D12DDI_HRTSTATEOBJECT_0054 hRTStateObject)
{
   (void)hRTStateObject;

   return rtso_create_common("pfnCreateStateObject", hDevice, pArgs,
                             hStateObject, NULL);
}

/* 取父对象并核对它能被追加，回它在暂存结构里的指针；不合格时写一行原因并回 NULL
 * （原因已写，调用方直接返回 out_hr）。三条：句柄非空且对象已建成；类型是光追管线
 * （集合不能当父对象 [参考:
 * ext-src/DirectX-Specs/d3d/Raytracing.md:3801]）；带 ALLOW_STATE_OBJECT_ADDITIONS
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:3791-3794]。 */
static const struct d3d12_rt_state_object *
rtso_add_parent(const char *where, D3D12DDI_HSTATEOBJECT_0054 handle,
                HRESULT *out_hr)
{
   const struct d3d12_rt_state_object *parent = handle.pDrvPrivate;

   if (parent == NULL) {
      d3d12_log_once(where, "null parent",
                     "%s: invalid argument: pArgs->StateObjectToGrowFrom is "
                     "NULL, return E_INVALIDARG (0x80070057)",
                     where);
      *out_hr = E_INVALIDARG;
      return NULL;
   }
   if (parent->magic != D3D12_RT_STATE_OBJECT_MAGIC) {
      d3d12_log_once(where, "parent not created",
                     "%s: invalid argument: pArgs->StateObjectToGrowFrom %p has "
                     "no created marker (magic 0x%08x); the state object to grow "
                     "from has to be created first, return E_INVALIDARG "
                     "(0x80070057)",
                     where, (const void *)parent, parent->magic);
      *out_hr = E_INVALIDARG;
      return NULL;
   }
   if (parent->type != D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE) {
      d3d12_log_once(where, "parent of another type",
                     "%s: invalid argument: pArgs->StateObjectToGrowFrom %p is a "
                     "state object of type %u; only a raytracing pipeline can be "
                     "grown (a collection cannot), return E_INVALIDARG "
                     "(0x80070057)",
                     where, (const void *)parent, (unsigned)parent->type);
      *out_hr = E_INVALIDARG;
      return NULL;
   }
   if ((unsigned)parent->config_flags &
          (unsigned)D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS) {
      *out_hr = S_OK;
      return parent;
   }
   d3d12_log_once(where, "parent without the additions flag",
                  "%s: invalid argument: pArgs->StateObjectToGrowFrom %p is a "
                  "raytracing pipeline whose state object flags are 0x%x and do "
                  "not set ALLOW_STATE_OBJECT_ADDITIONS (0x4), return "
                  "E_INVALIDARG (0x80070057)",
                  where, (const void *)parent, (unsigned)parent->config_flags);
   *out_hr = E_INVALIDARG;
   return NULL;
}

/* pfnCalcPrivateAddToStateObjectSize 的判断：参数与父对象（rtso_add_parent）、追加
 * 部分的类型、把它整理成一份建立描述并走建立前的判断（rtso_check，parent 非空时另比
 * 两个配置与第 3 套的位置）。接受时回固定的私有内存字节数；拒绝时写一行原因并回 0，
 * 随后的 pfnAddToStateObject 用同一份判断拒绝并回同一个错误码（那里的前两步先跑，
 * 整理子对象的部分只跑一次）。 */
static HRESULT
rtso_add_check(const char *where, struct d3d12_device *dev,
               const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 *args,
               const void *state_object, struct d3d12_rtso_desc *desc,
               struct rt_build *build,
               const struct d3d12_rt_state_object **out_parent)
{
   D3D12DDIARG_CREATE_STATE_OBJECT_0054 create_args;
   const struct d3d12_rt_state_object *parent;
   HRESULT hr;

   *out_parent = NULL;
   if (args == NULL) {
      d3d12_log_once(where, "null arguments",
                     "%s: invalid argument: pArgs is NULL, return E_INVALIDARG "
                     "(0x80070057)",
                     where);
      return E_INVALIDARG;
   }

   hr = S_OK;
   parent = rtso_add_parent(where, args->StateObjectToGrowFrom, &hr);
   if (parent == NULL)
      return hr;

   /* 追加的部分只能是一条光追管线：集合与可执行状态对象都不能追加
    * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:3793-3798]。 */
   if (args->Type != D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE) {
      d3d12_log_once(where, "addition of another type",
                     "%s: invalid argument: the portion being added has type %u; "
                     "only a raytracing pipeline (type %u) can be added to a "
                     "state object, return E_INVALIDARG (0x80070057)",
                     where, (unsigned)args->Type,
                     (unsigned)D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE);
      return E_INVALIDARG;
   }

   create_args.Type = args->Type;
   create_args.NumSubobjects = args->NumSubobjects;
   create_args.pSubobjects = args->pSubobjects;
   hr = rtso_check(where, dev, &create_args, state_object, desc, build, parent);
   if (hr != S_OK)
      return hr;

   *out_parent = parent;
   return S_OK;
}

SIZE_T APIENTRY
d3d12_rt_state_object_calc_private_add_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 *pArgs)
{
   /* 与 pfnAddToStateObject 是同一份判断（rtso_add_check），只有"带标识的导出与父对象
    * 重名"那一类例外：它要等逐导出翻译之后才看得见，而运行时的次序是先要大小、再调建
    * 立，在 CalcPrivate 阶段为这一类回 0 不现实，因此只由建立入口拒绝、本入口仍然回
    * 私有内存的字节数。 */
   const char *where = "pfnCalcPrivateAddToStateObjectSize";
   struct d3d12_device *dev = hDevice.pDrvPrivate;
   struct d3d12_rtso_desc *desc;
   struct rt_build *build;
   const struct d3d12_rt_state_object *parent;
   HRESULT hr;

   if (dev == NULL) {
      d3d12_log_once(where, "null device",
                     "%s: invalid argument: hDevice is NULL, return 0 as the "
                     "private size and no state object can be added",
                     where);
      return 0;
   }

   desc = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*desc));
   if (desc == NULL) {
      d3d12_log_once(where, "out of memory",
                     "%s: %llu bytes for the state object description could not "
                     "be allocated, return 0 as the private size",
                     where, (unsigned long long)sizeof(*desc));
      return 0;
   }
   build = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*build));
   if (build == NULL) {
      d3d12_log_once(where, "out of memory",
                     "%s: %llu bytes for the collection table could not be "
                     "allocated, return 0 as the private size",
                     where, (unsigned long long)sizeof(*build));
      HeapFree(GetProcessHeap(), 0, desc);
      return 0;
   }

   hr = rtso_add_check(where, dev, pArgs, NULL, desc, build, &parent);
   if (hr != S_OK) {
      D3D12DDIARG_CREATE_STATE_OBJECT_0054 create_args;

      if (pArgs != NULL) {
         create_args.Type = pArgs->Type;
         create_args.NumSubobjects = pArgs->NumSubobjects;
         create_args.pSubobjects = pArgs->pSubobjects;
         rtso_log_inputs(where, dev, &create_args, NULL,
                         pArgs->StateObjectToGrowFrom.pDrvPrivate, "rejected");
      }
   }
   if (build->nodes != NULL)
      HeapFree(GetProcessHeap(), 0, build->nodes);
   HeapFree(GetProcessHeap(), 0, build);
   HeapFree(GetProcessHeap(), 0, desc);
   return hr == S_OK ? d3d12_rt_state_object_private_size() : 0;
}

HRESULT APIENTRY
d3d12_rt_state_object_add(D3D12DDI_HDEVICE hDevice,
                          const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 *pArgs,
                          D3D12DDI_HSTATEOBJECT_0054 hStateObject,
                          D3D12DDI_HRTSTATEOBJECT_0054 hRTStateObject)
{
   const char *where = "pfnAddToStateObject";
   struct d3d12_device *dev = hDevice.pDrvPrivate;
   struct d3d12_rt_state_object *so = hStateObject.pDrvPrivate;
   const struct d3d12_rt_state_object *parent = NULL;
   D3D12DDIARG_CREATE_STATE_OBJECT_0054 create_args;
   HRESULT hr;

   (void)hRTStateObject;

   if (so == NULL) {
      d3d12_log_once(where, "null private memory",
                     "%s: invalid argument: hStateObject.pDrvPrivate is NULL, "
                     "device %p, E_INVALIDARG (0x80070057) returned to the "
                     "runtime",
                     where, (void *)dev);
      return E_INVALIDARG;
   }
   /* 运行时的私有内存里可能是上一轮的内容：先按未建成处理，失败时销毁入口据此
    * 拒绝，不会去拆不存在的管线。 */
   memset(so, 0, sizeof(*so));
   if (dev == NULL) {
      d3d12_log_once(where, "null device",
                     "%s: invalid argument: hDevice is NULL, state object %p, "
                     "return E_FAIL (0x80004005); no object is built", where,
                     (void *)so);
      return E_FAIL;
   }

   /* 前两步（父对象与追加部分的类型）在整理子对象之前判断；其余判断与两份配置的
    * 合并放在建立的公共部分，与 pfnCalcPrivateAddToStateObjectSize 的那一趟分开跑，
    * 避免同一次调用把子对象整理两遍。 */
   hr = S_OK;
   if (pArgs == NULL) {
      d3d12_log_once(where, "null arguments",
                     "%s: invalid argument: pArgs is NULL, return E_INVALIDARG "
                     "(0x80070057)",
                     where);
      return E_INVALIDARG;
   }
   parent = rtso_add_parent(where, pArgs->StateObjectToGrowFrom, &hr);
   if (parent == NULL)
      goto out;
   if (pArgs->Type != D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE) {
      d3d12_log_once(where, "addition of another type",
                     "%s: invalid argument: the portion being added has type %u; "
                     "only a raytracing pipeline (type %u) can be added to a "
                     "state object, return E_INVALIDARG (0x80070057)",
                     where, (unsigned)pArgs->Type,
                     (unsigned)D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE);
      hr = E_INVALIDARG;
      goto out;
   }

   create_args.Type = pArgs->Type;
   create_args.NumSubobjects = pArgs->NumSubobjects;
   create_args.pSubobjects = pArgs->pSubobjects;
   return rtso_create_common(where, hDevice, &create_args, hStateObject, parent);

out:
   create_args.Type = pArgs->Type;
   create_args.NumSubobjects = pArgs->NumSubobjects;
   create_args.pSubobjects = pArgs->pSubobjects;
   rtso_log_inputs(where, dev, &create_args, so,
                   pArgs->StateObjectToGrowFrom.pDrvPrivate, "rejected");
   return hr;
}

void APIENTRY
d3d12_rt_state_object_destroy(D3D12DDI_HDEVICE hDevice,
                              D3D12DDI_HSTATEOBJECT_0054 hStateObject)
{
   const char *where = "pfnDestroyStateObject";
   struct d3d12_rt_state_object *so = hStateObject.pDrvPrivate;
   struct d3d12_device *dev;

   if (so == NULL) {
      d3d12_log_once(where, "null handle",
                     "%s: invalid argument: hStateObject is NULL, nothing is "
                     "released",
                     where);
      return;
   }
   if (so->magic != D3D12_RT_STATE_OBJECT_MAGIC) {
      d3d12_log_once(where, "not created",
                     "%s: state object %p has no created marker (magic=0x%08x), "
                     "the creation did not succeed and nothing is released",
                     where, (void *)so, so->magic);
      return;
   }

   dev = so->device != NULL ? so->device : hDevice.pDrvPrivate;
   /* 后端管线是不可逆的那一步：先交回 PanVK（最终管线在前、带追加的库在后），再释放
    * 本对象自己的导出表与集合的子对象表。 */
   rtso_destroy_pipelines(where, so, dev);
   rtso_destroy_static_samplers(hDevice, so);
   rtso_release_id_blocks(so);
   if (so->desc != NULL) {
      HeapFree(GetProcessHeap(), 0, so->desc);
      so->desc = NULL;
   }
   if (so->shader_mask != NULL) {
      HeapFree(GetProcessHeap(), 0, so->shader_mask);
      so->shader_mask = NULL;
   }
   if (so->local_sampler_bases != NULL) {
      HeapFree(GetProcessHeap(), 0, so->local_sampler_bases);
      so->local_sampler_bases = NULL;
   }
   so->local_sampler_base_count = 0;
   if (so->exports != NULL) {
      HeapFree(GetProcessHeap(), 0, so->exports);
      so->exports = NULL;
   }
   so->export_count = 0;
   so->device = NULL;
   so->stack_size = 0;
   so->compiled = false;
   so->partial = false;
   so->static_global_mixed = false;
   so->magic = 0;
}

bool
d3d12_rt_state_object_get_info(const struct d3d12_rt_state_object *so,
                               struct d3d12_rt_state_object_info *out)
{
   if (so == NULL || out == NULL || so->magic != D3D12_RT_STATE_OBJECT_MAGIC)
      return false;
   out->type = so->type;
   out->export_count = so->export_count;
   out->default_stack_size = so->stack_size;
   return true;
}

void *
d3d12_rt_state_object_pipeline(const struct d3d12_rt_state_object *so)
{
   if (so == NULL || so->magic != D3D12_RT_STATE_OBJECT_MAGIC)
      return NULL;
   return so->pipeline;
}

void *
d3d12_rt_state_object_library(const struct d3d12_rt_state_object *so)
{
   if (so == NULL || so->magic != D3D12_RT_STATE_OBJECT_MAGIC)
      return NULL;
   return so->library;
}

void *
d3d12_rt_state_object_static_sampler_set(const struct d3d12_rt_state_object *so)
{
   if (so == NULL || so->magic != D3D12_RT_STATE_OBJECT_MAGIC)
      return NULL;
   return so->static_set;
}

bool
d3d12_rt_state_object_is_compiled(const struct d3d12_rt_state_object *so)
{
   if (so == NULL || so->magic != D3D12_RT_STATE_OBJECT_MAGIC)
      return false;
   return so->compiled;
}

const struct d3d12_rt_export *
d3d12_rt_state_object_export(const struct d3d12_rt_state_object *so,
                             unsigned index)
{
   if (so == NULL || so->magic != D3D12_RT_STATE_OBJECT_MAGIC ||
       index >= so->export_count)
      return NULL;
   return &so->exports[index];
}

unsigned
d3d12_rt_state_object_find_export(const struct d3d12_rt_state_object *so,
                                  const wchar_t *name)
{
   unsigned i;

   if (so == NULL || so->magic != D3D12_RT_STATE_OBJECT_MAGIC || name == NULL)
      return 0;
   for (i = 0; i < so->export_count; i++) {
      if (d3d12_rtso_wide_equal(so->exports[i].name, name))
         return i;
   }
   return so->export_count;
}

/* ---- 四个属性入口 ----------------------------------------------------------
 *
 * 三个查询与一个设定，都只碰对象里的导出表与当前的管线栈大小，不调后端
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/raytracing_pipeline.c:287-374]。名字的两种
 * 形式：标识与栈大小按未修饰名查（导出改过名时就是改名后的名字），修饰名也对一遍。
 *
 * 拒绝都写一行原因：对象没建成、名字为空、名字不在导出表里、名字指的是没有组的导出
 * （单独的命中着色器，或还没编译的集合）、命中组不带"::着色器种类"、带的后缀不是组里
 * 有的那个位置；后缀大小写不符按未知处理。这些回答都是规范写明的"没有标识"与
 * "0xffffffff"，原因行按内容去重，同一个名字只写第一次 [参考:
 * ext-src/DirectX-Specs/d3d/Raytracing.md:5151-5205]。
 */

/* name 的前 group_length 个宽字符是否与 group 整串相同（group 到那里结束）。 */
static bool
rtso_name_prefix_equal(const wchar_t *name, const wchar_t *group,
                       unsigned group_length)
{
   unsigned i;

   if (name == NULL || group == NULL)
      return false;
   for (i = 0; i < group_length; i++) {
      if (name[i] != group[i])
         return false;
   }
   return name[group_length] == L'\0';
}

/* 按名字的前 length 个宽字符在导出表里找，回下标；找不到回 export_count。 */
static unsigned
rtso_lookup_export(const struct d3d12_rt_state_object *so, const wchar_t *name,
                   unsigned length)
{
   unsigned i;

   for (i = 0; i < so->export_count; i++) {
      if (rtso_name_prefix_equal(so->exports[i].name, name, length))
         return i;
   }
   for (i = 0; i < so->export_count; i++) {
      if (rtso_name_prefix_equal(so->exports[i].mangled, name, length))
         return i;
   }
   return so->export_count;
}

/* 一个导出的组里有哪几个位置的着色器，写进原因行。 */
static const char *
rtso_shader_mask_text(unsigned mask)
{
   const char *text = "no shader";

   switch (mask & 0xfu) {
   case 0x1:
      text = "a general shader";
      break;
   case 0x2:
      text = "a closest hit shader";
      break;
   case 0x4:
      text = "an any hit shader";
      break;
   case 0x8:
      text = "an intersection shader";
      break;
   case 0x6:
      text = "a closest hit and an any hit shader";
      break;
   case 0xa:
      text = "a closest hit and an intersection shader";
      break;
   case 0xc:
      text = "an any hit and an intersection shader";
      break;
   case 0xe:
      text = "a closest hit, an any hit and an intersection shader";
      break;
   default:
      break;
   }
   return text;
}

/* 后端量出的字节数折成 DDI 的 32 位返回值：超过 32 位按 0xffffffff 截断（规范写明
 * 驱动不回超大的值）[参考: ext-src/DirectX-Specs/d3d/Raytracing.md:5200-5205]。 */
static UINT
rtso_stack_size_to_uint(uint64_t bytes)
{
   return bytes > 0xffffffffu ? 0xffffffffu : (UINT)bytes;
}

/* 名字拆出的着色器种类对应的组内位置；未知时回 0（调用方只在种类已知时用）。 */
static unsigned
rtso_group_shader_of_name_kind(enum d3d12_rtso_name_kind kind)
{
   switch (kind) {
   case D3D12_RTSO_NAME_INTERSECTION:
      return D3D12_RT_GROUP_SHADER_INTERSECTION;
   case D3D12_RTSO_NAME_CLOSEST_HIT:
      return D3D12_RT_GROUP_SHADER_CLOSEST_HIT;
   case D3D12_RTSO_NAME_ANY_HIT:
      return D3D12_RT_GROUP_SHADER_ANY_HIT;
   case D3D12_RTSO_NAME_UNKNOWN:
      break;
   }
   return D3D12_RT_GROUP_SHADER_GENERAL;
}

/* pfnGetShaderIdentifier 的实现：标识是状态对象私有内存里的 32 字节，寿命同对象
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:5160-5168]。标识只给光线生成、
 * 命中组、未命中与可调用四种导出：这四种都有后端组，其余导出（单独的命中着色器）
 * 没有组，回空。集合能编译时同样回库内的组句柄（设计见 d3d12_rt_state_object.h）。 */
void * APIENTRY
d3d12_rt_state_object_get_shader_identifier(
   D3D12DDI_HSTATEOBJECT_0054 hStateObject, LPCWSTR pExportName)
{
   static const char where[] = "pfnGetShaderIdentifier";
   struct d3d12_rt_state_object *so = hStateObject.pDrvPrivate;
   struct d3d12_rtso_split split;
   char name[96];
   unsigned index;

   if (so == NULL || so->magic != D3D12_RT_STATE_OBJECT_MAGIC) {
      d3d12_log_once(where, "not created",
                     "%s: invalid argument: hStateObject is NULL or has no "
                     "created marker (state object %p, magic 0x%08x), no "
                     "identifier is returned",
                     where, (const void *)so, so != NULL ? so->magic : 0u);
      return NULL;
   }
   if (pExportName == NULL) {
      d3d12_log_once(where, "null export name",
                     "%s: state object %p (type %u, %u export(s)): "
                     "pExportName is NULL, no identifier is returned",
                     where, (void *)so, (unsigned)so->type, so->export_count);
      return NULL;
   }

   d3d12_rtso_split_name(pExportName, &split);
   d3d12_rtso_utf8_from_wide(pExportName, name, sizeof(name));
   if (split.kind != D3D12_RTSO_NAME_UNKNOWN) {
      /* "组名::着色器种类" 只用于查栈大小：D3D12 的标识给的是整个组，组里的单个
       * 着色器没有自己的标识。 */
      d3d12_log_once(where, name,
                     "%s: state object %p (type %u): export name \"%s\" names a "
                     "single shader of a hit group; an identifier is only "
                     "defined for ray generation, miss, callable shaders and hit "
                     "groups, no identifier is returned",
                     where, (void *)so, (unsigned)so->type, name);
      return NULL;
   }

   index = rtso_lookup_export(so, pExportName, (unsigned)wcslen(pExportName));
   if (index == so->export_count) {
      d3d12_log_once(where, name,
                     "%s: state object %p (type %u, %u export(s)): export "
                     "\"%s\" is not in the export table, no identifier is "
                     "returned",
                     where, (void *)so, (unsigned)so->type, so->export_count,
                     name);
      return NULL;
   }
   if (!so->exports[index].has_group) {
      d3d12_log_once(where, name,
                     "%s: state object %p (type %u): export \"%s\" (stage %s) "
                     "has no shader group in this state object (a single hit "
                     "shader, or a collection that is not compiled), no "
                     "identifier is returned",
                     where, (void *)so, (unsigned)so->type, name,
                     d3d12_rtso_stage_text(so->exports[index].stage));
      return NULL;
   }
   if (so->identifier_ptrs != NULL && so->identifier_ptrs[index] != NULL)
      return (void *)(uintptr_t)so->identifier_ptrs[index];
   return so->exports[index].identifier;
}

/* pfnGetShaderStackSize 的实现。名字的形式（设计见 d3d12_rtso_rules.h 的
 * d3d12_rtso_split_name）：通用组（光线生成、未命中、可调用）用导出名；命中组要写成
 * "组名::closesthit"、"::anyhit" 或 "::intersection"（大小写敏感）[参考:
 * ext-src/DirectX-Specs/d3d/Raytracing.md:5172-5205]。拿不到时回 0xffffffff，
 * 取到 0 字节是合法回答（组里有那个着色器，后端量出 0）。 */
UINT APIENTRY
d3d12_rt_state_object_get_shader_stack_size(
   D3D12DDI_HSTATEOBJECT_0054 hStateObject, LPCWSTR pExportName)
{
   static const char where[] = "pfnGetShaderStackSize";
   const struct d3d12_rt_state_object *so = hStateObject.pDrvPrivate;
   struct d3d12_rtso_split split;
   char name[96];
   unsigned index;
   unsigned kind;

   if (so == NULL || so->magic != D3D12_RT_STATE_OBJECT_MAGIC) {
      d3d12_log_once(where, "not created",
                     "%s: invalid argument: hStateObject is NULL or has no "
                     "created marker (state object %p, magic 0x%08x), return "
                     "0xffffffff",
                     where, (const void *)so, so != NULL ? so->magic : 0u);
      return 0xffffffffu;
   }
   if (pExportName == NULL) {
      d3d12_log_once(where, "null export name",
                     "%s: state object %p (type %u, %u export(s)): "
                     "pExportName is NULL, return 0xffffffff",
                     where, (const void *)so, (unsigned)so->type,
                     so->export_count);
      return 0xffffffffu;
   }

   d3d12_rtso_split_name(pExportName, &split);
   d3d12_rtso_utf8_from_wide(pExportName, name, sizeof(name));
   if (split.group_length == 0) {
      d3d12_log_once(where, name,
                     "%s: state object %p (type %u): export name \"%s\" has no "
                     "hit group name in front of the \"::\", return "
                     "0xffffffff",
                     where, (const void *)so, (unsigned)so->type, name);
      return 0xffffffffu;
   }

   index = rtso_lookup_export(so, pExportName, split.group_length);
   if (index == so->export_count) {
      d3d12_log_once(where, name,
                     "%s: state object %p (type %u, %u export(s)): export "
                     "\"%.*s\" is not in the export table, return 0xffffffff",
                     where, (const void *)so, (unsigned)so->type,
                     so->export_count, (int)split.group_length, name);
      return 0xffffffffu;
   }
   if (!so->exports[index].has_group) {
      d3d12_log_once(where, name,
                     "%s: state object %p (type %u): export \"%.*s\" (stage "
                     "%s) has no shader group in this state object (a single "
                     "hit shader, or a collection that is not compiled), "
                     "return 0xffffffff",
                     where, (const void *)so, (unsigned)so->type,
                     (int)split.group_length, name,
                     d3d12_rtso_stage_text(so->exports[index].stage));
      return 0xffffffffu;
   }

   if (split.kind == D3D12_RTSO_NAME_UNKNOWN) {
      /* 不带"::着色器种类"：通用组问得到它自己的栈大小，命中组问不到——命中组的栈
       * 大小要按组内的三个位置分别问。 */
      if (!rtso_stage_is_general(so->exports[index].stage)) {
         d3d12_log_once(where, name,
                        "%s: state object %p (type %u): export \"%.*s\" is a "
                        "hit group; its stack size is queried per shader with "
                        "\"<name>::closesthit\", \"::anyhit\" or "
                        "\"::intersection\", return 0xffffffff",
                        where, (const void *)so, (unsigned)so->type,
                        (int)split.group_length, name);
         return 0xffffffffu;
      }
      kind = D3D12_RT_GROUP_SHADER_GENERAL;
   } else {
      kind = rtso_group_shader_of_name_kind(split.kind);
      if (so->shader_mask != NULL &&
          (so->shader_mask[index] & (1u << kind)) == 0) {
         d3d12_log_once(where, name,
                        "%s: state object %p (type %u): hit group \"%.*s\" has "
                        "no %s shader (its group has %s), return 0xffffffff",
                        where, (const void *)so, (unsigned)so->type,
                        (int)split.group_length, name,
                        d3d12_rtso_name_kind_text(split.kind),
                        rtso_shader_mask_text(so->shader_mask[index]));
         return 0xffffffffu;
      }
   }

   return rtso_stack_size_to_uint(so->exports[index].stack_size[kind]);
}

/* pfnGetPipelineStackSize 的实现：回当前的管线栈大小。集合这类非可执行状态对象没有
 * 管线栈大小，回 0 [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:5207-5224]。 */
UINT APIENTRY
d3d12_rt_state_object_get_pipeline_stack_size(
   D3D12DDI_HSTATEOBJECT_0054 hStateObject)
{
   static const char where[] = "pfnGetPipelineStackSize";
   const struct d3d12_rt_state_object *so = hStateObject.pDrvPrivate;

   if (so == NULL || so->magic != D3D12_RT_STATE_OBJECT_MAGIC) {
      d3d12_log_once(where, "not created",
                     "%s: invalid argument: hStateObject is NULL or has no "
                     "created marker (state object %p, magic 0x%08x), return 0",
                     where, (const void *)so, so != NULL ? so->magic : 0u);
      return 0;
   }
   if (so->type != D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE)
      return 0;
   return rtso_stack_size_to_uint(so->stack_size);
}

/* pfnSetPipelineStackSize 的实现：改对象里的当前值，下一次派发用它。设定只对光追管线
 * 生效：集合与其他非可执行状态对象没有管线栈大小，写一行原因后忽略这一次调用
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:5244-5245]。取值原样收下、不做判断：
 * 规范规定运行时丢弃大于等于 0xffffffff 的设定值，驱动收不到那样的值。 */
void APIENTRY
d3d12_rt_state_object_set_pipeline_stack_size(
   D3D12DDI_HSTATEOBJECT_0054 hStateObject, UINT stack_size_in_bytes)
{
   static const char where[] = "pfnSetPipelineStackSize";
   struct d3d12_rt_state_object *so = hStateObject.pDrvPrivate;

   if (so == NULL || so->magic != D3D12_RT_STATE_OBJECT_MAGIC) {
      d3d12_log_once(where, "not created",
                     "%s: invalid argument: hStateObject is NULL or has no "
                     "created marker (state object %p, magic 0x%08x), the "
                     "pipeline stack size %u byte(s) is not set",
                     where, (const void *)so, so != NULL ? so->magic : 0u,
                     stack_size_in_bytes);
      return;
   }
   if (so->type != D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE) {
      d3d12_log_once(where, "not a ray tracing pipeline",
                     "%s: state object %p of type %u (not a ray tracing "
                     "pipeline): the pipeline stack size %u byte(s) is ignored, "
                     "the current value stays %llu byte(s)",
                     where, (void *)so, (unsigned)so->type, stack_size_in_bytes,
                     (unsigned long long)so->stack_size);
      return;
   }

   d3d12_log_verbose("%s: state object %p: pipeline stack size %u byte(s) set "
                     "(previous %llu byte(s))",
                     where, (void *)so, stack_size_in_bytes,
                     (unsigned long long)so->stack_size);
   so->stack_size = stack_size_in_bytes;
}
