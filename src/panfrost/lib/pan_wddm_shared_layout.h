/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D12-SHR-RES

/*
 * WDDM 共享分配的布局：D3D12 前端（PanVK 一侧）与 D3D 用户态驱动两个前端共用
 * 一份。
 *
 * 一份 WDDM 共享分配在一侧建出、另一侧打开。两侧必须对同一组属性算出逐字节相同
 * 布局，否则打开方按自己算出的行距、层距与总大小去读写，落到块的别处。这个函
 * 数就是那一份算布局的实现：建方把实际用的属性记进描述块，打开方按描述块里的属
 * 性再算一次，两侧比较的就是同一个结构。
 *
 * 属性的取值照 gallium 导入 WDDM 分配的既有做法（pan_resource_wddm.c 的
 * panfrost_wddm_shared_linear_layout、panfrost_afbc_primary_layout 与 pan_resource.c
 * 的 panfrost_resource_from_handle 的模板路线），与 PanVK 建图像时的缺省取值不同的
 * 几项：
 *   - nr_samples 恒 1。WDDM 共享的提交纹理不带多重采样，PanVK 取图像自己的采样
 *     数。
 *   - crc 恒不开。这一项 PanVK 同样不开，列在这里是为了写全五项属性。
 *   - 稀疏驻留用的 array_align_B 与 u_tiled.row_align_B 恒 0。PanVK 只在图像带
 *     VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT 时才设。
 *   - strict：给了显式行距时为真，让 AFBC 按这个行距落位、不满足时拒绝；PanVK 对
 *     AFBC 的非 YUV 格式一律取假（按宽度重算行距）。线性布局不看这一项。
 *   - offset_B 从 0，算出的偏移相对平面起点。PanVK 对非 disjoint 的多平面图像
 *     逐平面累加上一个平面的 data_size_B，求各平面的绝对偏移。
 *   - extent_px.depth：三维纹理取 depth_or_layers，其余恒 1。PanVK 取图像的 extent
 *     深度。
 *   - dim 由调用方给。PanVK 由图像类型换算（二维与二维数组都是
 *     MALI_TEXTURE_DIMENSION_2D，层数由 array_size 区分）。
 *
 * 本函数只算第一个平面。多平面格式（NV12、P010 一类）的其余平面按调用方给的平面
 * 格式与平面宽高再调用一次，平面偏移由调用方按上一个平面的 data_size_B 累加，与
 * PanVK 的逐平面走法相同。
 *
 * 纯逻辑：只看架构、格式、修饰符与尺寸，不查设备状态、不碰缓冲。同一份驱动在两个
 * 进程对同一组属性算出的结果逐字节相同。
 */

#ifndef PAN_WDDM_SHARED_LAYOUT_H
#define PAN_WDDM_SHARED_LAYOUT_H

#include <stdbool.h>
#include <stdint.h>

#include "pan_layout.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 描述块的结构在 kmod/pan_wddm_shared_desc.h；这里只用指针。 */
struct pan_wddm_shared_desc;

/*
 * 算一份 WDDM 共享分配的第一个平面的布局。
 *
 * arch：后端架构号（4、5、6、7、9、10、12、13）。
 * format：pipe 格式。
 * dim：纹理维度，取值同 struct pan_image_props.dim。
 * width、height：第 0 级的像素宽高。
 * depth_or_layers：二维纹理的层数，三维纹理的深度。
 * mip_levels：级数，1 至 MAX_MIP_LEVELS。
 * modifier：DRM 修饰符。只收可共享布局表里的三种（线性、16x16 交错、AFBC 0x51，
 *   见 kmod/pan_wddm_shared_desc.h 的 pan_wddm_shared_mod_table）AFBC 的其它
 *   变体、AFRC 与 MTK 平铺按失败处理。
 * explicit_row_pitch：调用方定的第 0 级行距（字节）。非 0 且是单级、单层、二维时
 *   按显式布局落位（线性与 AFBC 都支持）其余情况忽略这个值，走隐式布局。
 * out：算出的布局。成功时写入整个结构（含各级偏移与字节数、行距、层距与总大小）。
 *
 * 成功返回真。失败返回假，*out 不写，并写一行带对象、字段与取值的日志：架构不
 * 支持、格式号越界、宽高深或级数为 0、级数超过 MAX_MIP_LEVELS、修饰符与格式不配、
 * 显式行距不够宽或没对齐、修饰符不在可共享布局表内。不做断言。
 */
bool pan_wddm_shared_layout(unsigned arch, enum pipe_format format,
                            enum mali_texture_dimension dim, unsigned width,
                            unsigned height, unsigned depth_or_layers,
                            unsigned mip_levels, uint64_t modifier,
                            uint32_t explicit_row_pitch,
                            struct pan_image_layout *out);

/*
 * 一个可共享布局的 WSI 行距：描述块的 row_pitch、头部的 pitch 与导入方核对的
 * 行距都取这个值，只有这一个函数算它。口径与 pan_image_get_wsi_row_pitch 相同
 * （直接调它）线性为行距；16x16 交错为交错块行字节除以 16；AFBC 为超级块列数 ×
 * 超级块载荷字节 ÷ 超级块高，16x16 超级块即超级块列数 × 16 × 每像素字节数。
 *
 * arch、format、modifier：算出 layout 时用的同一组值（PanVK 的图像取平面 0 的
 *   pan_image_props，D3D12 取交给 pan_wddm_shared_layout 的参数）。
 * layout：平面 0 的布局（pan_wddm_shared_layout 或 pan_image_layout_init 算出）。
 * mip_level：级号，小于 MAX_MIP_LEVELS。
 *
 * 成功返回行距（字节，非 0）。修饰符不在可共享布局表内、架构没有处理表、格式号
 * 越界、layout 为空或级号越界时返回 0，并写一行带对象、字段与取值的日志。
 */
uint32_t pan_wddm_shared_wsi_row_pitch(unsigned arch, enum pipe_format format,
                                       uint64_t modifier,
                                       const struct pan_image_layout *layout,
                                       unsigned mip_level);

/*
 * 两平面深度模板的平面格式：逐平面调用 pan_wddm_shared_layout 时交给它的 pipe
 * 格式。规则与 PanVK 建图像时的 select_plane_pfmt（src/panfrost/vulkan/
 * panvk_image.c）相同：
 *   - Z24_UNORM_S8_UINT 分成两平面时（PanVK 在 v9 及以后这样排），平面 0 是
 *     Z24X8_UNORM，平面 1 是 S8_UINT；
 *   - Z32_FLOAT_S8X24_UINT 总是两平面，平面 0 是 Z32_FLOAT，平面 1 是 S8_UINT。
 * 两平面的偏移由调用方按 PanVK 的走法求：平面 1 的起点是平面 0 的 data_size_B
 * （非显式布局的 data_size_B 已按 4 KiB 取整）。
 *
 * format：资源的合并格式。
 * modifier：建图像用的修饰符。AFBC 下 PanVK 把 Z24 平面换成 Z24_UNORM_PACKED，
 *   可共享的深度模板不用 AFBC，这一组合回 PIPE_FORMAT_NONE。
 * plane_count：后端交回的平面数（1 或 2）。
 * plane：平面号，小于 plane_count。
 *
 * 平面数为 1 时平面 0 回 format 本身。两平面而 format 不是上面两种、平面号越界或
 * 平面数不是 1、2 时回 PIPE_FORMAT_NONE（调用方按"共用布局函数算不出"拒绝）。
 */
enum pipe_format pan_wddm_shared_layout_plane_format(enum pipe_format format,
                                                     uint64_t modifier,
                                                     unsigned plane_count,
                                                     unsigned plane);

/* ---- 布局事实与"能否按布局打开" ------------------------------------------
 *
 * 描述块（kmod/pan_wddm_shared_desc.h 的 struct pan_wddm_shared_desc）记下创建方
 * 布局：修饰符、平面数、平面 0 第 0 级的 WSI 行距、层距、平面 1点与总长。
 * 写描述块的两方（D3D12 建共享资源、PanVK 导出）与读描述块的三方（D3D12 打开、
 * D3D 用户态驱动按描述块打开、PanVK 绑定导入的内存）都按同一个口径从布局取这六
 * 项（pan_wddm_shared_layout_facts_of），打开方再用同一个纯函数
 * （pan_wddm_shared_layout_check）把描述块与本进程的布局逐项比较。各方不另写比较。
 */

/* 一份布局的六项事实，口径与描述块的同名字段相同。 */
struct pan_wddm_shared_layout_facts {
   uint64_t modifier;      /* 布局所用的修饰符 */
   uint32_t plane_count;   /* 平面数（1；两平面深度模板为 2） */
   uint64_t row_pitch;     /* 平面 0 第 0 级的 WSI 行距，修饰符表外时为 0 */
   uint64_t slice_pitch;   /* 层数（三维为深度）大于 1 时平面 0 的层距，否则 0 */
   uint64_t plane1_offset; /* 两平面时平面 1 的起点（平面 0 的 data_size_B），否则 0 */
   uint64_t image_size;    /* 各平面 data_size_B 之和 */
};

/*
 * 从已经算好的平面布局取六项事实。PanVK 取自己图像的平面布局，D3D12 与 gallium
 * 取共用布局函数的结果（经 pan_wddm_shared_layout_recompute）。
 *
 * arch、plane0_format、modifier：算平面 0 布局时用的同一组值。
 * depth_or_layers：二维为层数，三维为深度（大于 1 时才记层距）。
 * plane_count：1 或 2；为 2 时 plane1 必须给出。
 * out：总是写全。修饰符不在可共享布局表内时 row_pitch 记 0、不写日志（打开方的
 *   核对先比修饰符，这种布局在修饰符一项就被拒）。
 *
 * 成功回真。参数为空、平面数不是 1 或 2、表内修饰符算不出行距时回假（行距函数自己
 * 写日志）。
 */
bool pan_wddm_shared_layout_facts_of(unsigned arch, enum pipe_format plane0_format,
                                     uint64_t modifier, unsigned depth_or_layers,
                                     unsigned plane_count,
                                     const struct pan_image_layout *plane0,
                                     const struct pan_image_layout *plane1,
                                     struct pan_wddm_shared_layout_facts *out);

/*
 * 按一组资源属性用共用布局函数逐平面重算布局并取六项事实：平面格式按
 * pan_wddm_shared_layout_plane_format，平面 1 只取隐式布局（与 PanVK 逐平面建图的
 * 走法相同）。参数与 pan_wddm_shared_layout 相同，另加：
 *   format：资源的合并 pipe 格式（深度模板为合并格式）。
 *   plane_count：后端交回或描述块记的平面数。
 *   explicit_row_pitch：交给平面 0 的显式行距，规则同 pan_wddm_shared_layout。
 * 成功回真并写 out。共用布局函数拒绝（它写日志）或平面格式算不出时回假；此时 out
 * 只有 modifier 与 plane_count 两项有效，其余为 0，调用方仍可交给
 * pan_wddm_shared_layout_check 取"修饰符不同"一类原因。
 */
bool pan_wddm_shared_layout_recompute(unsigned arch, enum pipe_format format,
                                      enum mali_texture_dimension dim,
                                      unsigned width, unsigned height,
                                      unsigned depth_or_layers,
                                      unsigned mip_levels, uint64_t modifier,
                                      unsigned plane_count,
                                      uint32_t explicit_row_pitch,
                                      struct pan_wddm_shared_layout_facts *out);

/* 第一处差异：哪一项、描述块记的值、本进程的值与英文原因短语。 */
enum pan_wddm_shared_diff_item {
   PAN_WDDM_SHARED_DIFF_NONE = 0,
   PAN_WDDM_SHARED_DIFF_LAYOUT_CLASS,
   PAN_WDDM_SHARED_DIFF_MODIFIER,
   PAN_WDDM_SHARED_DIFF_PLANE_COUNT,
   PAN_WDDM_SHARED_DIFF_ROW_PITCH,
   PAN_WDDM_SHARED_DIFF_SLICE_PITCH,
   PAN_WDDM_SHARED_DIFF_PLANE1_OFFSET,
   PAN_WDDM_SHARED_DIFF_IMAGE_SIZE,
};

struct pan_wddm_shared_diff {
   enum pan_wddm_shared_diff_item item;
   const char *field;   /* 描述块的字段名（静态串），接受时为 NULL */
   uint64_t recorded;   /* 描述块（或头部）记的值 */
   uint64_t local;      /* 本进程布局的值 */
   const char *reason;  /* 英文短语，接受时为 NULL */
};

/*
 * 能否按描述块的布局打开：纯函数，不写日志、不查设备。
 *
 * desc：已过 pan_wddm_shared_desc_check 的描述块，带资源且是纹理。
 * facts：本进程打开时实际用的布局的六项事实。
 * diff：可以为空；给出时总是写（接受时 item 为 NONE）。
 *
 * 判定次序（第一处不同即返回）布局类别不是视频线性（视频的布局由创建方按解码
 * 对齐排出，打开方照记下的值落位，不重算）→ 修饰符在可共享布局表内 → 修饰符相同
 * → 平面数 → 行距 → 层距 → 平面 1点 → 总长（两者按 4 KiB 取整后相同：创建方
 * 走隐式布局时记的是取整后的值，打开方对单级单层按显式行距落位时 data_size_B 不
 * 取整，其余各项两者相同）。
 *
 * 全部相同回真；否则回假并在 diff 写第一处差异。
 */
bool pan_wddm_shared_layout_check(const struct pan_wddm_shared_desc *desc,
                                  const struct pan_wddm_shared_layout_facts *facts,
                                  struct pan_wddm_shared_diff *diff);

/*
 * 只有头部（RKG_SURF_PRIV，D3D 用户态驱动建的共享纹理）的来源：头部只记修饰符与
 * 第 0 级行距，不记层距与总长。判定次序：修饰符相同 → 行距相同 → 本进程布局的
 * 总长不超过分配（RKG_ALLOC_PRIV2.Size）。diff 规则同 pan_wddm_shared_layout_check，
 * 字段名取头部的 "Modifier"、"Pitch" 与分配的 "Size"。
 */
bool pan_wddm_shared_layout_check_head(uint64_t head_modifier,
                                       uint64_t head_pitch, uint64_t alloc_size,
                                       const struct pan_wddm_shared_layout_facts *facts,
                                       struct pan_wddm_shared_diff *diff);

/*
 * 本进程建出的一个平面布局与共用布局函数对同一组属性算出的布局是否逐项相同：
 * 总长、层距、各级相对第 0 级的偏移与级大小、各级行距与面距（AFBC 取 afbc 一支的
 * 头部行距与面距，其余取 tiled_or_linear 一支）。偏移取相对量：PanVK 非 disjoint
 * 多平面图像把前几个平面的大小累加进本平面的偏移。
 *
 * 相同回 NULL。不同回第一处不同项的英文名（静态串："data size"、"layer pitch"、
 * "mip offset"、"mip size"、"row pitch"、"slice stride"），并在给出的 level、
 * built_value、shared_value 里写级号与两侧的值（三者都可以为空）。
 */
const char *pan_wddm_shared_layout_compare(const struct pan_image_layout *built,
                                           const struct pan_image_layout *shared,
                                           unsigned nr_slices, uint64_t modifier,
                                           unsigned *level,
                                           uint64_t *built_value,
                                           uint64_t *shared_value);

#ifdef __cplusplus
} /* extern C */
#endif

#endif /* PAN_WDDM_SHARED_LAYOUT_H */
