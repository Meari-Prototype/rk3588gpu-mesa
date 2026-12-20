/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 共享堆与资源的创建与核对（模块文档
 * rk3588gpu-win/docs/d3d12/sharing/shared-resources/）。
 *
 * 本文件只声明四块内容：
 *   1. 创建方为一次 pfnCreateHeapAndResource 算出的共享计划：资源级私有数据的
 *      208 字节（头部 56 字节 + 描述块 152 字节），以及建纹理要用到的修饰符、
 *      布局与核对用的计划值；
 *   2. 堆对象在建成之后记下的那份共享值（建纹理与建成后核对时从堆取，不再经
 *      一次调用的栈上计划传参）；
 *   3. 打开方为一次 pfnOpenHeapAndResource 做的判定与建堆、建缓冲：按不可信的
 *      两级私有数据还原，借来的分配由后端打开（不调核心层分配回调）；
 *   4. 三个入口：创建方算计划（d3d12_memory_area.c 在建堆之前调一次）、可显示
 *      资源把已算好的计划接到头部之后（d3d12_displayable.c 调）、打开方
 *      （d3d12_memory_area.c 的两个打开表项调一次）。
 *
 * 规则与描述块的格式在 d3d12_shared_rules.h 与两个前端共用的
 * pan_wddm_shared_desc.h（都在 d3d12_shared.c 里使用）。本文件只给字段，不含
 * 判定；调用方读到的字段都由 d3d12_shared.c 填好。
 *
 * 私有数据的两段：
 *   - 头部 56 字节是内核读的 RKG_SURF_PRIV（只有单 mip、单层、线性或 AFBC 0x51
 *     的表面能写进头部，其余全 0）；
 *   - 描述块 152 字节记堆描述、资源描述与布局，供另一个进程的 D3D12 用户态驱动
 *     与 D3D 用户态驱动还原。
 * 分配级的 RKG_ALLOC_PRIV2、私有标志与分配大小不因本计划改变一个字节：计划只
 * 改 pfnAllocateCb 交下的资源级私有数据。
 *
 * 文档：D12-SHR-RES
 */

#ifndef D3D12_SHARED_H
#define D3D12_SHARED_H

#include "d3d12_adapter.h"
#include "d3d12_heap_rules.h"

#include "../lib/kmod/pan_wddm_shared_desc.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_device;
struct d3d12_resource;
struct d3d12_texture_info;

/* 一次建堆要带的共享计划。active 为假时这一份计划什么也不改：调用方不传分配
 * 附加项（内嵌堆、放置资源、驱动自建的堆与 PRIMARY 堆）。 */
struct d3d12_shared_plan {
   /* 本次建堆带不带资源级私有数据。 */
   bool active;
   /* 描述块带不带资源描述（只建堆时为假；纹理的计划算不出时按同一类只写
    * 堆一段，也为假——资源照建，共享记录就是不可按布局打开的）。 */
   bool has_resource;
   /* 头部是不是有效的 RKG_SURF_PRIV（线性或 AFBC 0x51 的二维纹理为真）。 */
   bool head_valid;
   /* 描述块是否置了跨 API 位（形状可共享、布局与共用函数逐项相同、修饰符是
    * 描述块携带的三种之一）。 */
   bool cross_api;

   /* 布局类别（PAN_WDDM_SHARED_LAYOUT_*）与修饰符原值；核对与日志用。 */
   unsigned layout_class;
   /* 查询交回的布局类别（按 PanVK 的回答归类；与修饰符归类在真实后端一致，
    * 单测的假后端可以给出不同的两项以核对字段用处）。建成后核对按它判 AFBC。 */
   unsigned query_layout_class;
   uint64_t modifier;
   /* 修饰符是不是可重建的几种之一（线性、u-interleaved、AFBC 0x51）；
    * 为假时建成后只核 AFBC 类别。 */
   bool representable;
   /* 建纹理时按 modifier 走显式修饰符路线。只在提交纹理的计划里、后端对这一形状
    * 与修饰符回答"能用显式修饰符"且 representable 为真时为真；缓冲、只建堆、视频、
    * 行主序与可显示资源的计划都为假。显式修饰符的查询因此一律先经后端的回答。 */
   bool explicit_route;
   /* 查询交回的图像总字节数（后端按整幅内存要求口径交回的各平面合计，含每平面
    * 4 KiB 的页尾对齐）、平面数、mip 0 平面 0 的行距、层数、级数与真实层数。
    * 建成后核对用。pitch_tile_rows 是后端交回的行距除以它才到描述块口径：
    * u-interleaved 取 16x16 交错块的元素行数，其余布局取 1。layers 对三维纹理
    * 记深度（描述块 DepthOrArraySize 的原值），array_layers 记建图像用的真实
    * 层数（三维为 1，其余为 DepthOrArraySize），两个数在三维上不同。 */
   uint64_t image_size;
   unsigned plane_count;
   uint64_t row_pitch;
   /* mip 0、平面 0 的片距（一个二维子资源的字节跨度，行距 × 块行数），字节。
    * 只对应用显式要的行主序描述（Layout 为 ROW_MAJOR 且带 pRowMajorLayout）填写，
    * 取建成图像所用的同一个值（见 d3d12_shared_row_major_pitch）；其余描述为 0
    * （包括运行时按分配信息回答填回 ROW_MAJOR 的描述，它按普通描述建）。描述块的
    * slice_pitch 另是层距（layers 大于 1 时的 array stride），两个量不同。 */
   uint64_t slice_pitch;
   unsigned pitch_tile_rows;
   unsigned mip_levels;
   unsigned layers;
   unsigned array_layers;
   /* 描述块资源一段记的形状：资源类型、格式、宽高。层数与级数取上面的 layers
    * 与 mip_levels。建成后核对先比这一组与堆上的记录。 */
   unsigned resource_type;
   unsigned format;
   uint64_t width;
   unsigned height;

   /* 资源级私有数据：头部 56 字节 + 描述块 152 字节，逐字节交给运行时。 */
   unsigned char priv[PAN_WDDM_SHARED_PRIV_BYTES];
   /* 交给 d3d12_heap_create_runtime 的分配附加项：只填资源级私有数据，其余字段
    * 为零值，分配大小与私有标志因此与不带计划的堆逐字节相同。 */
   struct d3d12_heap_alloc_extras extras;
};

/* 堆对象建成之后记下的共享值。建纹理与建成后核对时从堆取，不必把一次调用的
 * 计划指针一路传进纹理模块。字段对模块外不透明，只经 d3d12_heap_shared 读。
 *
 * has_resource 是本驱动能改的那一份"不可按布局打开"标记：描述块在建分配时
 * 已经随资源级私有数据交给运行时，那份不能重写；建成后核对不符或核不了时
 * 把它清 0，d3d12_heap_shared 之后返回空，与"描述块不带资源"同一语义。 */
struct d3d12_heap_shared {
   bool has_resource;
   bool head_valid;
   bool representable;
   /* 同 struct d3d12_shared_plan 的同名字段。建纹理只在它为真、且这份记录描述的
    * 就是要建的资源（d3d12_shared_record_is_resource）时走显式修饰符路线。 */
   bool explicit_route;
   unsigned layout_class;
   uint64_t modifier;
   /* 图像总字节数：后端 image_query 按整幅内存要求口径交回的各平面合计
    * （PanVK 即 panvk_GetImageMemoryRequirements2 的求法：各平面取
    * 平面起点 + 层距 × 层数，再按 4 KiB 页对齐后取最大）。建成后核对对建成
    * 图像按同一求法重算再比（见 d3d12_shared.c），不是 mip 0 的 offset +
    * size。pitch_tile_rows 同计划，用于把后端的内部 tile 行距换回描述块的
    * WSI 行距；两平面分支不读该值。array_layers 是建图像用的真实层数（三维
    * 为 1）。 */
   uint64_t image_size;
   unsigned plane_count;
   uint64_t row_pitch;
   /* 应用显式要的行主序描述 mip 0、平面 0 的片距；其余描述为 0（包括运行时按
    * 分配信息回答填回 ROW_MAJOR 的描述）。见 struct d3d12_shared_plan 的同名字段。 */
   uint64_t slice_pitch;
   unsigned pitch_tile_rows;
   unsigned mip_levels;
   unsigned layers;
   unsigned array_layers;
   /* 描述块资源一段记的形状。建成后核对按它与本次建的资源比对；对不上时这份
    * 记录描述的是另一个资源，不拿它核对。 */
   unsigned resource_type;
   unsigned format;
   uint64_t width;
   unsigned height;
};

/* 创建方算一次共享计划（d3d12_memory_area.c 在建堆之前调一次）。
 *
 * 不算计划的三种调用：堆描述为空（放置资源）、运行时堆资源句柄为空（驱动自建
 * 的堆）、堆带 D3D12DDI_HEAP_FLAG_PRIMARY（交换链缓冲沿用两步建法，描述块由
 * d3d12_shared_plan_displayable 接在头部之后）。这三种情况返回 S_OK 且 active 为
 * 假，调用方照原样传空附加项。
 *
 * 纹理按纹理入口同一套规则挑布局掩码与建图像参数，再经后端查询取修饰符、大小
 * 与"布局与两个前端共用的布局函数逐项相同"；满足 0x51 一条的提交二维纹理另按
 * DISPLAYABLE_AFBC 查询一次，按交回的修饰符建。堆与资源字段、布局字段、头部与
 * 跨 API 位都按 d3d12_shared_rules.h 的纯函数定。
 *
 * 纹理的计划算不出时（没有图像后端、查询失败或回答不合格、布局函数不认这一组
 * 属性、视频重建帧字节数算不出）不挡资源创建：写一次原因行，描述块只写堆一段
 * （不置 HAS_RESOURCE），资源按普通路线仍然建；打开方拿到这样的描述块按现有的
 * "不带资源"原因拒绝。只有设备为空返回 E_INVALIDARG（堆本身也无法创建）。 */
HRESULT
d3d12_shared_plan_create(struct d3d12_device *dev,
                         const D3D12DDIARG_CREATEHEAP_0001 *heap_desc,
                         D3D12DDI_HRTRESOURCE hRTHeap,
                         const D3D12DDIARG_CREATERESOURCE_0109 *res_desc,
                         struct d3d12_shared_plan *out);

/* 可显示资源（交换链缓冲）的描述块：头部由可显示计划给出，
 * 描述块按已算好的布局接在头部之后。modifier 取计划的两个修饰符之一，row_pitch
 * 取计划的行距，image_size 取查询交回的大小；shared_layout_match 与 diff 取查询
 * 交回的两项，决定跨 API 位。
 *
 * heap_key 只用于日志的对象区分（调用方传堆对象地址）。 */
void
d3d12_shared_plan_displayable(
   const D3D12DDIARG_CREATEHEAP_0001 *heap_desc,
   const D3D12DDIARG_CREATERESOURCE_0109 *res_desc,
   const struct pan_wddm_shared_head *head, uint64_t modifier,
   uint64_t image_size, uint64_t row_pitch, unsigned plane_count,
   bool shared_layout_match, const char *diff, const void *heap_key,
   struct d3d12_shared_plan *out);

/* 把计划里纹理核对需要的几项取成堆对象记的值。active 为假时 has_resource 为假。 */
void
d3d12_shared_plan_to_heap_shared(const struct d3d12_shared_plan *plan,
                                 struct d3d12_heap_shared *out);

/* 行主序纹理 mip 0、平面 0 的行距与片距（字节），计划、建图与建成后核对都调用
 * 这一个函数，不另算：
 *   - 运行时交了行主序布局（pRowMajorLayout 非空）时行距取它的 RowPitch；片距是
 *     一个子资源的字节跨度，即行距 × 块行数（建出图像的片距就是它：PanVK 的显式
 *     线性布局按行距与对齐高度排，没有片距填充）；
 *   - 没交行主序布局时行距是一行的字节数按 D3D12_LAYOUT_ROW_MAJOR_PITCH_ALIGNMENT
 *     向上对齐，片距同样是行距 × 块行数（PanVK 的隐式线性布局同一求法）。
 * 格式没有资源格式（两平面视频格式）时回假，两个输出都不写；输出可以为空。 */
bool
d3d12_shared_row_major_pitch(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                             uint64_t *row_pitch, uint64_t *slice_pitch);

/* 堆上的共享记录描述的资源是不是 desc 这一个。记录只在 pfnCreateHeapAndResource
 * 同时给了堆描述与资源描述时、按那一个资源描述算出（d3d12_shared_plan_create），
 * 所以身份的判据是 committed：资源与堆在同一次调用里建（d3d12_texture_create_at
 * 的同名参数）。放置资源（committed 为假）一律不是，即使形状相同：记录只记类型、
 * 格式、宽高、层数、级数与行主序的行距片距，不记 SampleDesc 与 Flags，形状相同而
 * 采样数或 Flags 不同的放置纹理按记录的修饰符建会用错布局。committed 为真时另核
 * 资源类型、格式、宽高、层数与级数逐项相同，行主序描述的行距与片距等于
 * d3d12_shared_row_major_pitch 算出的值，作为记录与描述没有走样的核对；缓冲不是。
 * 同一堆里另放的资源没有自己的资源级私有数据（一份分配只有一份资源级私有
 * 数据），它的建成结果不能按堆上的这份记录核对，也不该把这份记录标成不可打开。 */
bool
d3d12_shared_record_is_resource(const struct d3d12_heap_shared *shared,
                                const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                                bool committed);

/* 把堆对象的共享记录标成"不可按布局打开"：has_resource 清 0 之后
 * d3d12_heap_shared 返回空，与"描述块不带资源"同一语义。描述块在建分配时已随
 * 资源级私有数据交给运行时，那份不能重写，这一份是本驱动建纹理与同设备打开时
 * 读的记录。建成后核对不符或核不了时由 d3d12_shared_verify_image 调用；显式
 * 修饰符路线在查询或建图失败、退回普通布局时由 d3d12_texture.c 调用。
 *
 * shared 指向堆对象自己的字段，对象本身可变；const 只是 d3d12_heap_shared 读
 * 接口的约定。shared 为空时什么也不做。 */
void
d3d12_shared_mark_not_openable(const struct d3d12_heap_shared *shared);

/* 建成之后的核对：用后端交回的子资源布局核修饰符类别（AFBC 头部在不在）、行距
 * （按布局类别换到描述块口径：u-interleaved 的内部 tile 行距除以一块的元素行数，
 * 线性与 AFBC 直接比）与图像大小是否与计划相同。行主序描述另比 mip 0 的片距，
 * 与行距同取 d3d12_shared_row_major_pitch 算出的值。图像大小两边用同一个口径——
 * 后端交回的整幅大小：计划取 image_query 的整幅合计（含每平面 4 KiB 页尾对齐）；
 * 核对把各平面子资源查询交回的平面起点与层距按同一求法重算（平面起点 +
 * 层距 × 层数，4 KiB 对齐，取各平面最大；视频显式布局没有页尾对齐，取末级末层
 * 子资源的自然末尾），所以 mip 与层不缺项、页尾对齐不计两遍。带资源的两平面
 * 记录只有视频与类别 4 的深度模板（后者按上一段的三项比较后就返回）：行距与平面
 * 偏移由视频布局定，只核平面 0 的起点与大小和整幅大小。
 *
 * 核对不符或核不了（后端没有子资源项、查询失败）时不挡资源创建：写一次原因行
 * （计划值与实际值），把堆对象的共享记录标成不可按布局打开（has_resource 清 0，
 * 已交出的描述块不能重写，这一份是本驱动建纹理与同设备打开用的记录），返回
 * S_OK；图像与资源仍然建好。描述块带不了的修饰符（representable 为假）只核
 * AFBC 类别：那份描述块打开方本来就按原因拒绝。
 *
 * shared 为空、has_resource 为假或这份记录描述的不是 desc 这一个资源时什么也不核
 * （内嵌堆、放置纹理、驱动自建的堆、计划算不出的堆与可显示资源都走这条：可显示
 * 资源由 d3d12_displayable_verify_image 核）。desc 是与堆一起建或另放的那个纹理
 * 的资源描述，committed 为真表示它与堆同一次调用建；record 与它不符时见
 * d3d12_shared_record_is_resource 的说明。
 *
 * built 是建这张图像所用那一次 image_query 的回答（d3d12_texture_create_at 的
 * info；显式修饰符路线退回普通布局重查之后，它是最后建图那一次）。布局类别 4
 * （深度模板按同一组建图参数重建）的记录只比它与记录的三项：修饰符、平面数与整幅
 * 大小，与打开方按同一组参数重建之后的比较同组。其余布局类别不读它。 */
HRESULT
d3d12_shared_verify_image(struct d3d12_device *dev, void *image,
                          const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                          bool committed,
                          const struct d3d12_heap_shared *shared,
                          const struct d3d12_texture_info *built);

/* 打开方：pfnOpenHeapAndResource 的判定与建堆、建缓冲。args 是运行时交下的打开
 * 参数（两级私有数据都按不可信输入核），hHeap 与 hResource 是本次打开的两个对象
 * （hResource.pDrvPrivate 可以为空，这时只建堆）。
 *
 * 判定次序照"私有数据按不可信输入核"，交给 d3d12_shared_open_plan。纹理按计划里的
 * 布局路线建图像（d3d12_texture_open），建成后要求图像布局与两个前端共用的布局函数
 * 逐项相同（shared_layout_match），再用三个打开方共用的
 * pan_wddm_shared_layout_check（头部来源 pan_wddm_shared_layout_check_head）把记下的
 * 布局与重算的布局逐项核对；视频线性路线照记下的值落位，不重算。
 *
 * 建堆经 d3d12_heap_open（借来的分配，后端 opened 导入，不拆分配；运行时堆资源
 * 句柄由调用方在成功之后经 d3d12_heap_adopt_open 交给堆对象）；Flags 含 BUFFERS
 * 时由建堆入口在整块内存上建 VkBuffer 并登记地址；hResource 非空时在偏移 0 上建
 * 缓冲（宽度取描述块）。
 *
 * 一切拒绝返回 E_OUTOFMEMORY（微软样例与本项目 D3D 用户态驱动的打开路径同一
 * 口径），并写对象（hAllocation、hKMResource）、字段与取值；同一原因只写第一次。
 * 失败按相反次序收尾：缓冲失败拆掉刚开的堆，堆失败只放已打开的内存对象，运行时的
 * 堆私有内存清成零值，之后的拆除调用不动作。 */
HRESULT
d3d12_shared_open(struct d3d12_device *dev,
                  const D3D12DDIARG_OPENHEAP_0003 *args,
                  D3D12DDI_HHEAP hHeap,
                  D3D12DDI_HRESOURCE hResource);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* D3D12_SHARED_H */
