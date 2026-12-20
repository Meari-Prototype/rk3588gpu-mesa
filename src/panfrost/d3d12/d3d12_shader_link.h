/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 阶段链接（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/linkage/）。
 *
 * 输入是顶点、外壳、域、几何（可空）与像素（可空）着色器对象里的 DDI 签名副本
 * （d3d12_shader_info 交出），输出是两份到五份变体键（struct
 * d3d12_gfx_shader_key）：顶点键记顶点的输出表，外壳键记控制点输入与控制点输出
 * 两组表加补丁常量输出一张表，域键记控制点输入与输出两组表加补丁常量输入一张
 * 表，几何键记几何的输入与输出两组表，像素键记像素的输入表。表项只取自 DDI
 * 签名条目（系统值、寄存器、掩码、分量类型、最小精度），位置号与分量号按 D3D 的
 * 寄存器直连规则算：用户语义的位置号是寄存器号，分量号是掩码里最低的置位，两侧
 * 同一寄存器与分量因此得到同一位置号。补丁常量表的用户量位置号是寄存器加补丁
 * 位置偏移；细分因子与内因子是系统值，不占位置号。本模块不读着色器代码。
 *
 * 键不交给翻译库：翻译库不装阶段输入输出的回调，按 DXIL 元数据的起始行与起始列
 * 定位置号与分量号，与这里算出的相同（vkd3d-proton 对顶点到像素同样不装这两个
 * 回调）。键的用途是建成行里的摘要与条数，以及"消费者输入在上一段输出里没有"的
 * 统计；顶点键的输入表由输入布局一侧填（d3d12_element_layout_vertex_key_inputs），
 * 供顶点输入的翻译按寄存器取位置号；像素键的输出表留空。两段的字节码种类不同时
 * 仍然链接：两侧都只看 DDI 签名条目。
 *
 * 五段链接的次序是顶点→外壳→域→几何→像素，与翻译次序一致：顶点输出对外壳的
 * 控制点输入，外壳的控制点输出对域的控制点输入，外壳的补丁常量输出对域的补丁
 * 常量输入，域输出对几何输入或像素输入。外壳与域成对（都给或都不给）；没有外壳
 * 与域时链"顶点→（几何）→像素"，结果与只有三段的旧入口完全相同。每对相邻段的
 * 规则相同。各段的统计分开记：linked_inputs 与 unwritten_inputs 是像素输入一侧，
 * linked_geometry_inputs 与 unwritten_geometry_inputs 是几何输入一侧（没有几何
 * 段时两者都是 0），linked_hull_inputs 与 unwritten_hull_inputs 是外壳控制点输入
 * 一侧，linked_domain_inputs 与 unwritten_domain_inputs 是域控制点输入一侧，
 * linked_patch_inputs 与 unwritten_patch_inputs 是域补丁常量输入一侧。补丁位置
 * 偏移按外壳控制点输出签名里"寄存器 + 1"的最大值算（没有控制点输出时为 0），
 * 与翻译库对外壳段自动算出并取出的值是同一个数（dxil-spirv 的 auto patch
 * location：起始行加行数的最大值），记进结果的 patch_location_offset，供调用方
 * 交给域段的翻译。几何键的阶段字段记 2、外壳键记 3、域键记 4，与程序头高 16 位
 * 的种类相同。
 *
 * 拒绝时写一行原因（对象是各段着色器的哈希，字段与取值），reason 返回给调用方，
 * 图形管线状态返回 E_INVALIDARG。拒绝只有参数结构与表项数一类：顶点着色器为空、
 * 外壳与域只给了一段、种类不符、表项超过 32 项。
 *
 * 文档：D12-GSH-LINK
 */

#ifndef D3D12_SHADER_LINK_H
#define D3D12_SHADER_LINK_H

#include "d3d12_gfx_shader_key.h"
#include "d3d12_shader.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 原因串的上限。最长的一项写出各段的哈希与表项数。 */
#define D3D12_SHADER_LINK_REASON_MAX 384

/* 一次阶段链接的结果。reason 为 NULL 表示成功。
 *
 * linked_inputs 是与上一段的输出对上的像素输入条数（按寄存器与掩码判定），
 * unwritten_inputs 是上一段的输出里没有的像素输入条数：D3D 规定这样的输入取值
 * 未定义（D3D11.3 功能规范 4.4.3.2），驱动不补值，只写一行日志。两者只计用户
 * 语义；系统值由光栅器的内建变量提供，不计入。有外壳与域段时上一段是域，没有
 * 外壳与域段而有几何段时上一段是几何，linked_geometry_inputs 与
 * unwritten_geometry_inputs 按同一规则统计几何的输入与上一段（外壳与域段的
 * 管线是域，其余是顶点）的输出；linked_hull_inputs 与 unwritten_hull_inputs
 * 统计外壳的控制点输入与顶点的输出，linked_domain_inputs 与
 * unwritten_domain_inputs 统计域的控制点输入与外壳的控制点输出，
 * linked_patch_inputs 与 unwritten_patch_inputs 统计域的补丁常量输入与外壳的
 * 补丁常量输出。patch_location_offset 是外壳段算出的补丁位置偏移（没有外壳段
 * 时为 0），调用方把同一个值交给域段的翻译。
 * 网格管线的上一段是网格：linked_inputs 与 unwritten_inputs 统计像素输入与网格段
 * 两个输出组（顶点输出与图元输出）的对位，对到图元输出组的项另记进
 * primitive_inputs 的位图（见下）。 */
struct d3d12_shader_link_result {
   struct d3d12_gfx_shader_key vertex;
   struct d3d12_gfx_shader_key task;
   struct d3d12_gfx_shader_key mesh;
   struct d3d12_gfx_shader_key hull;
   struct d3d12_gfx_shader_key domain;
   struct d3d12_gfx_shader_key geometry;
   struct d3d12_gfx_shader_key pixel;
   bool has_pixel;
   bool has_geometry;
   bool has_tessellation;
   /* 网格管线：有网格段时 has_mesh 为真（顶点段与外壳、域、几何段都为空），
    * 另有可选的任务段。网格键记网格段的顶点输出组（output）与图元输出组
    * （patch），任务键记放大段的输入与输出（payload 两组，运行时一般给 0 项）。 */
   bool has_mesh;
   bool has_task;
   unsigned linked_inputs;
   unsigned unwritten_inputs;
   /* 像素段的输入里按图元取值的那几项（位图的第 i 位对应 pixel.input[i]）：这些
    * 输入在网格段的图元输出组里（D3D 的签名连接按语义名加语义索引对位，
    * MeshShader.md 的"Signature Linkage"）。DDI 签名条目没有语义名字段，本项目
    * 按寄存器号与掩码对位，与五段链接的寄存器直连规则一致；局限是网格段顶点
    * 输出组与图元输出组的寄存器号各自从 0 起编，两组同号不同语义时先查图元组会
    * 误标成每图元，现有语料不触发。对到图元组的这些输入在编译时标成
    * per_primitive。linked_primitive_inputs 是对到图元输出组的像素输入条数，已
    * 计入 linked_inputs。顶点管线的两项都是 0。 */
   unsigned primitive_inputs;
   unsigned linked_primitive_inputs;
   unsigned linked_geometry_inputs;
   unsigned unwritten_geometry_inputs;
   unsigned linked_hull_inputs;
   unsigned unwritten_hull_inputs;
   unsigned linked_domain_inputs;
   unsigned unwritten_domain_inputs;
   unsigned linked_patch_inputs;
   unsigned unwritten_patch_inputs;
   unsigned patch_location_offset;
   char reason_text[D3D12_SHADER_LINK_REASON_MAX];
   const char *reason;
};

/* 五段链接的输入：各段是管线状态里建成的着色器对象内容（d3d12_shader_info）。
 * 顶点管线要求 vertex 非空、task 与 mesh 为空；外壳与域成对，都给或都不给；
 * geometry 与 pixel 可空。网格管线要求 mesh 非空，vertex、外壳、域与几何段都
 * 为空，task 可空。point_topology 写进每份键。 */
struct d3d12_shader_link_gfx_stages_input {
   const struct d3d12_shader_info *vertex;
   const struct d3d12_shader_info *task;
   const struct d3d12_shader_info *mesh;
   const struct d3d12_shader_info *hull;
   const struct d3d12_shader_info *domain;
   const struct d3d12_shader_info *geometry;
   const struct d3d12_shader_info *pixel;
   bool point_topology;
};

/* 由五份着色器的 DDI 签名算出各段的变体键，链接次序顶点→外壳→域→几何→像素。
 * hull 与 domain 为空时链"顶点→（几何）→像素"，结果与
 * d3d12_shader_link_gfx_with_geometry 逐字段相同（外壳与域两份键清空、
 * has_tessellation 为假、补丁一侧的统计为 0）。外壳非空时须是建成的外壳着色器
 * （kind=3），域是 kind=4，几何 kind=2，像素 kind=0。
 * 网格管线（mesh 非空）另链"网格→像素"：网格段的顶点输出组与图元输出组合起来
 * 对像素段的输入，对到图元输出组的输入记进 primitive_inputs 的位图。网格段是
 * kind=13，任务段是 kind=14，任务段只能在网格段给出时给出。
 * out 不可为空；成功时返回 NULL，失败时返回 out->reason。
 * out 为空时返回字面量 "output=NULL"，不写日志；in 为空时返回字面量
 * "input=NULL"，不写日志。 */
const char *
d3d12_shader_link_gfx_stages(const struct d3d12_shader_link_gfx_stages_input *in,
                             struct d3d12_shader_link_result *out);

/* 由两份着色器的 DDI 签名算出顶点与像素两份变体键，没有几何段。等价于以
 * geometry=NULL 调下面的函数。
 * vertex 不可为空，须是建成的顶点着色器（kind=1）；pixel 为空表示管线没有像素
 * 着色器，非空时须是建成的像素着色器（kind=0）。point_topology 写进两份键。
 * out 不可为空；成功时返回 NULL，失败时返回 out->reason。
 * out 为空时返回字面量 "output=NULL"，不写日志。 */
const char *
d3d12_shader_link_gfx(const struct d3d12_shader_info *vertex,
                      const struct d3d12_shader_info *pixel,
                      bool point_topology,
                      struct d3d12_shader_link_result *out);

/* 由三份着色器的 DDI 签名算出各段的变体键，几何段可空。顶点与像素的要求同上；
 * geometry 非空时须是建成的几何着色器（kind=2）。geometry 为空时与上面的函数
 * 完全相同（几何键清空、has_geometry 为假、两段统计为 0）。
 * out 不可为空；成功时返回 NULL，失败时返回 out->reason。
 * out 为空时返回字面量 "output=NULL"，不写日志。 */
const char *
d3d12_shader_link_gfx_with_geometry(const struct d3d12_shader_info *vertex,
                                    const struct d3d12_shader_info *geometry,
                                    const struct d3d12_shader_info *pixel,
                                    bool point_topology,
                                    struct d3d12_shader_link_result *out);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_SHADER_LINK_H */
