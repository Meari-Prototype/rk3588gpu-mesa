/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 输入布局与顶点输入的单测（meson test，套件 d3d12，名称按被测模块的文档号；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码：d3d12_element_layout.c、d3d12_pipeline_area.c（静态库 d3d12umd_fe）
 * 与 d3d12_vertex_input_vk.c（PanVK 一侧的静态库 d3d12_panvk_dev）。用例：
 *   1. 对照 DDI：元素结构、建立参数结构与两处枚举的字段次序、大小与取值，
 *      三个入口赋给 DDI 的函数指针类型；按区填表换成二十项，几何、外壳、域的
 *      入口不动。
 *   2. 一个元素的布局：私有内存的大小、元素表的副本、建成行、存活计数 0→1→0。
 *   3. 多元素与 D3D12_APPEND_ALIGNED_ELEMENT：偏移按前一元素加格式字节数计算，
 *      按 min(4, 元素字节数) 取整；显式偏移回退之后的追加仍按前一元素的终点算，
 *      步进字节数取槽内范围的最大终点。
 *   4. 两个输入槽：两条绑定描述、两条属性、顺序按槽位号。
 *   5. 按实例步进率 1、3 与 0：divisor 条目（1 不写，0 与 3 各一条）。
 *   6. 不支持的格式（无类型与表外取值）：写原因拒绝（原因键 element format
 *      size，E_INVALIDARG 一类）；签名里没有用户条目与只有系统值条目的元素改为
 *      忽略，不产生属性与绑定，写一行原因。
 *   7. 签名里有而元素表里没有的输入：挂到零绑定上（属性与绑定各加一条）并写
 *      一行；没有输入布局的管线（运行时内部图形管线的 hElementLayout=NULL）
 *      单列一项。
 *   8. 位置号取顶点变体键输入表：表里的位置号与寄存器号不同时以表为准。
 *   8b. 开发板实测的输入与未被读取的元素：draw_tri 与 draw_sysval 一次调用的
 *       布局与签名按原样输入；未被读取的元素算偏移、不产生属性与绑定（独占槽
 *       位没有绑定），B8G8R8X8_UNORM 的取数格式是 B8G8R8_UNORM；vertex_buffer_ok
 *       掩码只对被读取的元素起作用。
 *   9. 没法复制的参数（元素数越上限、元素表为空而元素数非 0、参数为空）：建立
 *      入口经 pfnSetErrorCb 报告 E_INVALIDARG、私有内存一个字节也不写。元素取值
 *      不合法（槽位越界、分类越界、按顶点而步进率非 0、同一槽位分类或步进率不
 *      一致、偏移加格式字节数回绕）时照样建成、不报告错误，合法性规则对同一张
 *      表写出原因。
 *  10. 库引用非空：照样建成，原值随元素表交出。
 *  11. 实现能力的上限：属性数（按被读取元素的个数）、绑定号与 divisor 的上限
 *      各拒绝一次。
 *  12. 计数：建 2 个、拆 1 个再拆 1 个；销毁未建成的对象只写原因。
 *  13. 缺元素的用户输入挂零绑定：零绑定取 [0, min(32, max_bindings)) 里最小
 *      的空槽，每个输入一条属性（格式按签名条目的分量类型取 4 分量的 32 位
 *      格式，偏移 0）与一条步长 0 的绑定，每个属性另记取零格式；元素占槽 0
 *      与 2 时零绑定取槽 1，31 个槽被占时取槽 31；能力只有 16 个绑定且都被占
 *      时不挂，写一次原因。
 *
 * 输入说明：运行时内部图形管线的输入布局句柄都是空（开发板实测：
 * `hElementLayout=NULL`）；draw_tri 与 draw_sysval 一次调用的
 * 元素表与顶点输入签名已在开发板日志里出现（开发板实测，取值见三个用例的
 * 注释），按原样输入。其余元素表按 SDK 头 d3d12.h 与 WDK 头的枚举取值构造，
 * 格式取探针要用的两个（R32G32B32_FLOAT 与 R32G32_FLOAT），属按 SDK 头
 * 设想的值。没有输入布局的用例就是对内部图形管线现状的原样输入。
 */
// 文档：D12-GSH-INPUT

#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_element_layout.h"
#include "d3d12_fake_rt.h"
#include "d3d12_gfx_shader_key.h"
#include "d3d12_log.h"
#include "d3d12_shader.h"
#include "d3d12_state_objects.h"
#include "d3d12_vertex_input_vk.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

static int fails;

/* 顶点输入能力：PanVK 在 v10 上报出的一组（maxVertexInputBindings 与
 * maxVertexInputAttributes 都是 32，maxVertexInputBindingStride 是
 * MESA_VK_MAX_VERTEX_BINDING_STRIDE（65535），maxVertexAttribDivisor 是
 * UINT32_MAX，divisor 0 可用），图形管线状态经后端表的 gfx_caps 一项取得。 */
static struct d3d12_vertex_input_caps
panvk_caps(void)
{
   struct d3d12_vertex_input_caps caps;

   caps.max_bindings = 32u;
   caps.max_attributes = 32u;
   caps.max_binding_stride = 0xffffu;
   caps.max_divisor = 0xffffffffu;
   caps.zero_divisor = true;
   return caps;
}

/* 上限 16 的一组（PanVK 在 v9 以前的取值），用于核对能力上限的拒绝。 */
static struct d3d12_vertex_input_caps
caps_16(void)
{
   struct d3d12_vertex_input_caps caps = panvk_caps();

   caps.max_bindings = 16u;
   caps.max_attributes = 16u;
   return caps;
}

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 日志收集器：每行原样存进线性缓冲，含前缀与行尾换行。 */
static char sink_buf[128 * 1024];
static size_t sink_len;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
}

static void
sink_reset(void)
{
   sink_len = 0;
   sink_buf[0] = '\0';
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

/* 模拟的运行时与就地构造的设备对象：设备只用 hRTDevice 与 um_callbacks，
 * 输入布局模块不碰后端表。 */
static struct d3d12_fake_rt rt;
static struct d3d12_device dev;

/* 对象的私有内存：运行时按大小函数的返回值分配，按 16 字节对齐。两块用于
 * 计数用例；一块 4 KiB 的留给元素数上限以内的任何布局。 */
static _Alignas(16) unsigned char layout_mem[2][4096];

static D3D12DDI_HDEVICE
device_handle(void)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = &dev;
   return h;
}

static D3D12DDI_HELEMENTLAYOUT
layout_handle(unsigned index)
{
   D3D12DDI_HELEMENTLAYOUT h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = layout_mem[index];
   return h;
}

static D3D12DDI_HELEMENTLAYOUT
null_layout_handle(void)
{
   D3D12DDI_HELEMENTLAYOUT h;

   memset(&h, 0, sizeof(h));
   return h;
}

static void
setup(void)
{
   memset(&dev, 0, sizeof(dev));
   d3d12_fake_rt_init(&rt);
   dev.hRTDevice.handle = &rt;
   dev.um_callbacks = rt.um_cbs;
   d3d12_log_reset_for_test();
   d3d12_log_set_sink(sink_collect, NULL);
   sink_reset();
   memset(layout_mem, 0xcd, sizeof(layout_mem));
}

static struct d3d12_device_live_counts
live_counts(void)
{
   struct d3d12_device_live_counts counts;

   d3d12_device_live_objects(&dev, &counts);
   return counts;
}

/* ---- 构造元素与签名条目 ---------------------------------------------------- */

static D3D12DDIARG_INPUT_ELEMENT_DESC
element(unsigned slot, unsigned offset, DXGI_FORMAT format,
        D3D12DDI_INPUT_CLASSIFICATION slot_class, unsigned step_rate,
        unsigned reg)
{
   D3D12DDIARG_INPUT_ELEMENT_DESC e;

   memset(&e, 0, sizeof(e));
   e.InputSlot = slot;
   e.AlignedByteOffset = offset;
   e.Format = format;
   e.InputSlotClass = slot_class;
   e.InstanceDataStepRate = step_rate;
   e.InputRegister = reg;
   return e;
}

static D3D12DDIARG_SIGNATURE_ENTRY_0012
signature_entry(unsigned system_value, unsigned reg, unsigned mask)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 e;

   memset(&e, 0, sizeof(e));
   e.SystemValue = (D3D10_SB_NAME)system_value;
   e.Register = reg;
   e.Mask = (BYTE)mask;
   e.RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   e.MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   return e;
}

/* ---- 1. 对照 DDI ----------------------------------------------------------- */

struct input_element_mirror {
   UINT InputSlot;
   UINT AlignedByteOffset;
   DXGI_FORMAT Format;
   D3D12DDI_INPUT_CLASSIFICATION InputSlotClass;
   UINT InstanceDataStepRate;
   UINT InputRegister;
};

struct create_element_layout_mirror {
   const D3D12DDIARG_INPUT_ELEMENT_DESC *pVertexElements;
   UINT NumElements;
   D3D12DDI_LIBRARY_REFERENCE_0010 LibraryReference;
};

/* 三个入口的类型与 DDI 原型一致，赋值在编译期核对。 */
static PFND3D12DDI_CALCPRIVATEELEMENTLAYOUTSIZE_0010 layout_calc_entry =
   d3d12_element_layout_calc_private_size;
static PFND3D12DDI_CREATEELEMENTLAYOUT_0010 layout_create_entry =
   d3d12_element_layout_create;
static PFND3D12DDI_DESTROYELEMENTLAYOUT layout_destroy_entry =
   d3d12_element_layout_destroy;

static void
case_ddi(void)
{
   setup();
   /* 字段次序与整体大小。 */
   CHECK(sizeof(D3D12DDIARG_INPUT_ELEMENT_DESC) ==
         sizeof(struct input_element_mirror));
   CHECK(offsetof(D3D12DDIARG_INPUT_ELEMENT_DESC, InputSlot) ==
         offsetof(struct input_element_mirror, InputSlot));
   CHECK(offsetof(D3D12DDIARG_INPUT_ELEMENT_DESC, AlignedByteOffset) ==
         offsetof(struct input_element_mirror, AlignedByteOffset));
   CHECK(offsetof(D3D12DDIARG_INPUT_ELEMENT_DESC, Format) ==
         offsetof(struct input_element_mirror, Format));
   CHECK(offsetof(D3D12DDIARG_INPUT_ELEMENT_DESC, InputSlotClass) ==
         offsetof(struct input_element_mirror, InputSlotClass));
   CHECK(offsetof(D3D12DDIARG_INPUT_ELEMENT_DESC, InstanceDataStepRate) ==
         offsetof(struct input_element_mirror, InstanceDataStepRate));
   CHECK(offsetof(D3D12DDIARG_INPUT_ELEMENT_DESC, InputRegister) ==
         offsetof(struct input_element_mirror, InputRegister));

   CHECK(sizeof(D3D12DDIARG_CREATEELEMENTLAYOUT_0010) ==
         sizeof(struct create_element_layout_mirror));
   CHECK(offsetof(D3D12DDIARG_CREATEELEMENTLAYOUT_0010, pVertexElements) ==
         offsetof(struct create_element_layout_mirror, pVertexElements));
   CHECK(offsetof(D3D12DDIARG_CREATEELEMENTLAYOUT_0010, NumElements) ==
         offsetof(struct create_element_layout_mirror, NumElements));
   CHECK(offsetof(D3D12DDIARG_CREATEELEMENTLAYOUT_0010, LibraryReference) ==
         offsetof(struct create_element_layout_mirror, LibraryReference));

   /* 枚举取值：DDI 只有按顶点与按实例两项，按顶点为 0。 */
   CHECK(D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA == 0);
   CHECK(D3D12DDI_INPUT_CLASSIFICIATION_PER_INSTANCE_DATA == 1);
   /* SDK 头的三个常量（本驱动按 DDI 的写法折成常量，SDK 头的那三个是全局量，
    * d3d12_adapter.h 关掉了它们）：0xffffffff、32 与 32。 */
   CHECK(D3D12_ELEMENT_LAYOUT_APPEND == 0xffffffffu);
   CHECK(D3D12_ELEMENT_LAYOUT_MAX_SLOTS == 32u);
   CHECK(D3D12_ELEMENT_LAYOUT_MAX_ELEMENTS == 32u);
   CHECK(D3D12_GFX_SHADER_KEY_MAX_IO == 32u);

   /* 按区填表：二十项换成实现，几何、外壳、域三种入口不动。 */
   {
      D3D12DDI_DEVICE_FUNCS_CORE_0109 core;
      struct d3d12_ddi_tables tables;

      memset(&core, 0, sizeof(core));
      memset(&tables, 0, sizeof(tables));
      tables.device_core = &core;
      d3d12_ddi_area_pipelines(&tables);
      CHECK(core.pfnCalcPrivateElementLayoutSize ==
            d3d12_element_layout_calc_private_size);
      CHECK(core.pfnCreateElementLayout == d3d12_element_layout_create);
      CHECK(core.pfnDestroyElementLayout == d3d12_element_layout_destroy);
      CHECK(core.pfnCalcPrivateShaderSize == d3d12_shader_calc_private_size);
      CHECK(core.pfnCalcPrivateBlendStateSize ==
            d3d12_blend_state_calc_private_size);
      CHECK(core.pfnCalcPrivateDepthStencilStateSize ==
            d3d12_depth_stencil_state_calc_private_size);
      CHECK(core.pfnCalcPrivateRasterizerStateSize ==
            d3d12_rasterizer_state_calc_private_size);
      CHECK(core.pfnCreateGeometryShader == d3d12_shader_create_geometry);
      CHECK(core.pfnCreateHullShader != NULL);
      CHECK(core.pfnCreateDomainShader != NULL);

      tables.device_core = NULL;
      d3d12_ddi_area_pipelines(&tables);
   }

   /* 函数指针的类型核对：赋值给 DDI 的原型。 */
   CHECK(layout_calc_entry != NULL);
   CHECK(layout_create_entry != NULL);
   CHECK(layout_destroy_entry != NULL);
   printf("ddi: element and argument structures, enum values, entries and the "
          "area table\n");
}

/* ---- 2. 一个元素的布局对象 -------------------------------------------------- */

static void
case_object_one_element(void)
{
   D3D12DDIARG_INPUT_ELEMENT_DESC source[1];
   D3D12DDIARG_CREATEELEMENTLAYOUT_0010 args;
   struct d3d12_element_layout_info info;
   struct d3d12_device_live_counts before;
   SIZE_T size;

   setup();
   source[0] = element(0, 0, DXGI_FORMAT_R32G32B32_FLOAT,
                       D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   memset(&args, 0, sizeof(args));
   args.pVertexElements = source;
   args.NumElements = 1;

   size = d3d12_element_layout_private_size(&args);
   CHECK(size >= sizeof(D3D12DDIARG_INPUT_ELEMENT_DESC));
   CHECK(size % 4 == 0);
   CHECK(d3d12_element_layout_calc_private_size(device_handle(), &args) == size);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);

   before = live_counts();
   CHECK(before.element_layouts == 0);
   d3d12_element_layout_create(device_handle(), &args, layout_handle(0));
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_counts().element_layouts == 1);
   CHECK(sink_contains("pfnCreateElementLayout: element layout"));
   CHECK(sink_contains("created: elements=1, slots=0x00000001"));
   CHECK(sink_contains("element[0]: InputSlot=0, AlignedByteOffset=0, "
                       "Format=6, InputSlotClass=0, InstanceDataStepRate=0, "
                       "InputRegister=0"));

   /* 元素表的副本：改写运行时的元素表之后对象不变。 */
   memset(&info, 0, sizeof(info));
   CHECK(d3d12_element_layout_get_info(
      (const struct d3d12_element_layout *)layout_mem[0], &info));
   CHECK(info.count == 1);
   CHECK(info.elements != NULL);
   CHECK(info.elements[0].Format == DXGI_FORMAT_R32G32B32_FLOAT);
   source[0].InputSlot = 7;
   source[0].Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   CHECK(info.elements[0].InputSlot == 0);
   CHECK(info.elements[0].Format == DXGI_FORMAT_R32G32B32_FLOAT);

   d3d12_element_layout_destroy(device_handle(), layout_handle(0));
   CHECK(live_counts().element_layouts == 0);

   /* 空布局（元素数 0、元素表为空）：运行时用空句柄表示没有布局，但对象本身
    * 也允许为空表。 */
   memset(&args, 0, sizeof(args));
   args.pVertexElements = NULL;
   args.NumElements = 0;
   size = d3d12_element_layout_calc_private_size(device_handle(), &args);
   CHECK(size > 0);
   d3d12_element_layout_create(device_handle(), &args, layout_handle(0));
   CHECK(live_counts().element_layouts == 1);
   memset(&info, 0, sizeof(info));
   CHECK(d3d12_element_layout_get_info(
      (const struct d3d12_element_layout *)layout_mem[0], &info));
   CHECK(info.count == 0);
   CHECK(info.elements == NULL);
   d3d12_element_layout_destroy(device_handle(), layout_handle(0));
   CHECK(live_counts().element_layouts == 0);
   printf("object: one element copied, built lines, empty layout, count\n");
}

/* ---- 3. 多元素与追加对齐 ---------------------------------------------------- */

static void
case_translate_append(void)
{
   D3D12DDIARG_INPUT_ELEMENT_DESC elements[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[3];
   struct d3d12_gfx_shader_key key;
   struct d3d12_vertex_input_caps caps = panvk_caps();
   struct d3d12_vk_vertex_input out;

   setup();
   /* 12 字节之后追加 1 字节的 R8_UNORM，再追加 4 字节的 R32_FLOAT：第二项按
    * min(4, 1) 取整仍在 12，第三项按 min(4, 4) 取整到 16。 */
   elements[0] = element(0, 0, DXGI_FORMAT_R32G32B32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   elements[1] = element(0, D3D12_ELEMENT_LAYOUT_APPEND, DXGI_FORMAT_R8_UNORM,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 1);
   elements[2] = element(0, D3D12_ELEMENT_LAYOUT_APPEND, DXGI_FORMAT_R32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 2);
   signature[0] = signature_entry(0, 0, 0x7);
   signature[1] = signature_entry(0, 1, 0x1);
   signature[2] = signature_entry(0, 2, 0x1);
   d3d12_gfx_shader_key_init(&key, D3D12_GFX_SHADER_VERTEX, false);
   key.input_count = d3d12_element_layout_vertex_key_inputs(
      signature, 3, key.input, D3D12_GFX_SHADER_KEY_MAX_IO);
   CHECK(key.input_count == 3);
   CHECK(key.input[0].location == 0);
   CHECK(key.input[1].location == 1);
   CHECK(key.input[2].location == 2);
   CHECK(key.input[0].component == 0);
   CHECK(key.input[0].mask == 0x7);

   CHECK(d3d12_vertex_input_translate(elements, 3, signature, 3, &key,
                                      0xffffffffu, &caps, &out) == NULL);
   CHECK(out.unsupported == 0);
   CHECK(out.reason[0] == '\0');
   CHECK(out.binding_count == 1);
   CHECK(out.bindings[0].binding == 0);
   CHECK(out.bindings[0].stride == 20);
   CHECK(out.bindings[0].inputRate == VK_VERTEX_INPUT_RATE_VERTEX);
   CHECK(out.attribute_count == 3);
   CHECK(out.attributes[0].location == 0);
   CHECK(out.attributes[0].format == VK_FORMAT_R32G32B32_SFLOAT);
   CHECK(out.attributes[0].offset == 0);
   CHECK(out.attributes[1].location == 1);
   CHECK(out.attributes[1].format == VK_FORMAT_R8_UNORM);
   CHECK(out.attributes[1].offset == 12);
   CHECK(out.attributes[2].location == 2);
   CHECK(out.attributes[2].format == VK_FORMAT_R32_SFLOAT);
   CHECK(out.attributes[2].offset == 16);
   CHECK(out.divisor_count == 0);
   CHECK(out.zero_filled_inputs == 0);

   /* 显式偏移盖过追加规则。 */
   elements[1].AlignedByteOffset = 4;
   elements[2].AlignedByteOffset = 8;
   CHECK(d3d12_vertex_input_translate(elements, 3, signature, 3, &key,
                                      0xffffffffu, &caps, &out) == NULL);
   CHECK(out.attributes[1].offset == 4);
   CHECK(out.attributes[2].offset == 8);
   CHECK(out.bindings[0].stride == 12);

   /* 显式偏移回退之后的追加：基准是同一槽位前一元素的终点 4，不是槽内范围的
    * 最大终点 12；步进字节数仍取最大终点。 */
   {
      D3D12DDIARG_INPUT_ELEMENT_DESC back[4];
      D3D12DDIARG_SIGNATURE_ENTRY_0012 back_signature[4];
      struct d3d12_gfx_shader_key back_key;
      unsigned i;

      back[0] = element(0, 0, DXGI_FORMAT_R32_FLOAT,
                        D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
      back[1] = element(0, 8, DXGI_FORMAT_R32_FLOAT,
                        D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 1);
      back[2] = element(0, 0, DXGI_FORMAT_R32_FLOAT,
                        D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 2);
      back[3] = element(0, D3D12_ELEMENT_LAYOUT_APPEND,
                        DXGI_FORMAT_R32_FLOAT,
                        D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 3);
      for (i = 0; i < 4; i++)
         back_signature[i] = signature_entry(0, i, 0x1);
      d3d12_gfx_shader_key_init(&back_key, D3D12_GFX_SHADER_VERTEX, false);
      back_key.input_count = d3d12_element_layout_vertex_key_inputs(
         back_signature, 4, back_key.input, D3D12_GFX_SHADER_KEY_MAX_IO);
      CHECK(d3d12_vertex_input_translate(back, 4, back_signature, 4,
                                         &back_key, 0xffffffffu, &caps,
                                         &out) == NULL);
      CHECK(out.attribute_count == 4);
      CHECK(out.attributes[3].offset == 4);
      CHECK(out.bindings[0].stride == 12);
   }
   printf("append: offsets by previous element, alignment to min(4, size), "
          "stride\n");
}

/* ---- 4. 两个输入槽 --------------------------------------------------------- */

static void
case_translate_two_slots(void)
{
   D3D12DDIARG_INPUT_ELEMENT_DESC elements[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[2];
   struct d3d12_gfx_shader_key key;
   struct d3d12_vertex_input_caps caps = panvk_caps();
   struct d3d12_vk_vertex_input out;

   setup();
   elements[0] = element(0, 0, DXGI_FORMAT_R32G32B32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   elements[1] = element(1, 0, DXGI_FORMAT_R32G32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 1);
   signature[0] = signature_entry(0, 0, 0x7);
   signature[1] = signature_entry(0, 1, 0x3);
   d3d12_gfx_shader_key_init(&key, D3D12_GFX_SHADER_VERTEX, false);
   key.input_count = d3d12_element_layout_vertex_key_inputs(
      signature, 2, key.input, D3D12_GFX_SHADER_KEY_MAX_IO);

   CHECK(d3d12_vertex_input_translate(elements, 2, signature, 2, &key,
                                      0xffffffffu, &caps, &out) == NULL);
   CHECK(out.binding_count == 2);
   CHECK(out.bindings[0].binding == 0);
   CHECK(out.bindings[0].stride == 12);
   CHECK(out.bindings[1].binding == 1);
   CHECK(out.bindings[1].stride == 8);
   CHECK(out.attribute_count == 2);
   CHECK(out.attributes[0].binding == 0);
   CHECK(out.attributes[0].format == VK_FORMAT_R32G32B32_SFLOAT);
   CHECK(out.attributes[1].binding == 1);
   CHECK(out.attributes[1].format == VK_FORMAT_R32G32_SFLOAT);
   CHECK(out.attributes[1].offset == 0);
   printf("slots: two bindings and attributes in slot order\n");
}

/* ---- 5. 按实例步进率 ------------------------------------------------------- */

static void
check_instance_rate(unsigned step_rate, bool zero_divisor, bool supported,
                    uint32_t want_divisor_count, uint32_t want_divisor)
{
   D3D12DDIARG_INPUT_ELEMENT_DESC elements[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[2];
   struct d3d12_vertex_input_caps caps = panvk_caps();
   struct d3d12_vk_vertex_input out;
   const char *reason;

   elements[0] = element(0, 0, DXGI_FORMAT_R32G32B32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   elements[1] = element(1, 0, DXGI_FORMAT_R32G32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_INSTANCE_DATA,
                         step_rate, 1);
   signature[0] = signature_entry(0, 0, 0x7);
   signature[1] = signature_entry(0, 1, 0x3);
   caps.zero_divisor = zero_divisor;
   sink_reset();
   reason = d3d12_vertex_input_translate(elements, 2, signature, 2, NULL,
                                         0xffffffffu, &caps, &out);
   if (supported) {
      CHECK(reason == NULL);
      CHECK(out.binding_count == 2);
      CHECK(out.bindings[1].inputRate == VK_VERTEX_INPUT_RATE_INSTANCE);
      CHECK(out.divisor_count == want_divisor_count);
      if (want_divisor_count != 0) {
         CHECK(out.divisors[0].binding == 1);
         CHECK(out.divisors[0].divisor == want_divisor);
      }
   } else {
      CHECK(reason != NULL);
      CHECK(out.unsupported == 1);
      CHECK(out.reason[0] != '\0');
      CHECK(sink_contains("the vertex input is rejected"));
   }
}

static void
case_translate_instance_rates(void)
{
   setup();
   check_instance_rate(1, true, true, 0, 0);
   check_instance_rate(3, true, true, 1, 3);
   check_instance_rate(0, true, true, 1, 0);
   check_instance_rate(0, false, false, 0, 0);
   check_instance_rate(4, true, true, 1, 4);
   /* 实现不报按实例步进率：只有步进率 1 可用。 */
   {
      D3D12DDIARG_INPUT_ELEMENT_DESC elements[2];
      D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[2];
      struct d3d12_vertex_input_caps caps = panvk_caps();
      struct d3d12_vk_vertex_input out;

      elements[0] = element(0, 0, DXGI_FORMAT_R32G32B32_FLOAT,
                            D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0,
                            0);
      elements[1] = element(1, 0, DXGI_FORMAT_R32G32_FLOAT,
                            D3D12DDI_INPUT_CLASSIFICIATION_PER_INSTANCE_DATA,
                            1, 1);
      signature[0] = signature_entry(0, 0, 0x7);
      signature[1] = signature_entry(0, 1, 0x3);
      caps.max_divisor = 0;
      CHECK(d3d12_vertex_input_translate(elements, 2, signature, 2, NULL,
                                         0xffffffffu, &caps, &out) == NULL);
      CHECK(out.divisor_count == 0);
      elements[1].InstanceDataStepRate = 2;
      CHECK(d3d12_vertex_input_translate(elements, 2, signature, 2, NULL,
                                         0xffffffffu, &caps, &out) != NULL);
      CHECK(out.unsupported == 1);
      CHECK(sink_contains("maxVertexAttribDivisor=0"));
   }
   printf("instance: step rate 1, 3 and 0, divisor entries and the capability "
          "rejection\n");
}

/* ---- 6. 格式与未被读取的元素 ------------------------------------------------ */

/* 不支持的格式：被读取元素的格式能力位为真时，格式检查只剩元素字节数一项，
 * 无类型与表外取值都以 E_INVALIDARG 一类拒绝（原因键 element format size）；
 * 签名里没有用户条目与只有系统值条目的元素由拒绝改为忽略（不产生属性，槽位
 * 不产生绑定，写一行原因）。 */
static void
case_translate_format(void)
{
   D3D12DDIARG_INPUT_ELEMENT_DESC elements[1];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[1];
   struct d3d12_vertex_input_caps caps = panvk_caps();
   struct d3d12_vk_vertex_input out;

   setup();
   signature[0] = signature_entry(0, 0, 0xf);
   elements[0] = element(0, 0, DXGI_FORMAT_R32G32B32A32_TYPELESS,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   sink_reset();
   CHECK(d3d12_vertex_input_translate(elements, 1, signature, 1, NULL,
                                      0xffffffffu, &caps, &out) != NULL);
   CHECK(out.unsupported == 0);
   CHECK(sink_contains("elements[0].Format="));
   CHECK(sink_contains("has no element byte count"));

   /* 表外取值：DXGI_FORMAT_UNKNOWN（0）。 */
   elements[0].Format = DXGI_FORMAT_UNKNOWN;
   CHECK(d3d12_vertex_input_translate(elements, 1, signature, 1, NULL,
                                      0xffffffffu, &caps, &out) != NULL);
   CHECK(out.unsupported == 0);

   /* 元素表里的寄存器在签名里没有：元素被忽略，签名里的用户输入（寄存器 0，
    * 没有元素）挂到零绑定上。槽位没有被读取元素占用，零绑定取槽 0。 */
   elements[0] = element(0, 0, DXGI_FORMAT_R32G32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 5);
   d3d12_log_reset_for_test();
   sink_reset();
   CHECK(d3d12_vertex_input_translate(elements, 1, signature, 1, NULL,
                                      0xffffffffu, &caps, &out) == NULL);
   CHECK(out.unsupported == 0);
   CHECK(out.binding_count == 1);
   CHECK(out.bindings[0].binding == 0);
   CHECK(out.bindings[0].stride == 0);
   CHECK(out.bindings[0].inputRate == VK_VERTEX_INPUT_RATE_VERTEX);
   CHECK(out.attribute_count == 1);
   CHECK(out.attributes[0].location == 0);
   CHECK(out.attributes[0].binding == 0);
   CHECK(out.attributes[0].offset == 0);
   CHECK(out.zero_binding == 0);
   CHECK(out.attribute_zero_formats[0] == VK_FORMAT_R32G32B32A32_SFLOAT);
   CHECK(out.zero_filled_inputs == 1);
   CHECK(sink_contains("the element is ignored"));

   /* 元素指向系统值的寄存器：同样忽略，系统值不算读 0 的用户输入。 */
   signature[0] = signature_entry(1, 0, 0xf);
   elements[0] = element(0, 0, DXGI_FORMAT_R32G32B32A32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   d3d12_log_reset_for_test();
   sink_reset();
   CHECK(d3d12_vertex_input_translate(elements, 1, signature, 1, NULL,
                                      0xffffffffu, &caps, &out) == NULL);
   CHECK(out.unsupported == 0);
   CHECK(out.attribute_count == 0);
   CHECK(out.binding_count == 0);
   CHECK(out.zero_filled_inputs == 0);
   CHECK(sink_contains("the element is ignored"));
   printf("format: formats without element bytes rejected, missing signature "
          "entry and system value element ignored\n");
}

/* ---- 7. 签名缺元素与没有输入布局 ------------------------------------------- */

static void
case_translate_zero_filled(void)
{
   D3D12DDIARG_INPUT_ELEMENT_DESC elements[1];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[2];
   struct d3d12_vertex_input_caps caps = panvk_caps();
   struct d3d12_vk_vertex_input out;

   setup();
   elements[0] = element(0, 0, DXGI_FORMAT_R32G32B32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   signature[0] = signature_entry(0, 0, 0x7);
   signature[1] = signature_entry(0, 1, 0x3);
   sink_reset();
   /* 寄存器 1 没有元素：挂到零绑定（槽 0 被元素占用，取最小的空槽 1）。 */
   CHECK(d3d12_vertex_input_translate(elements, 1, signature, 2, NULL,
                                      0xffffffffu, &caps, &out) == NULL);
   CHECK(out.attribute_count == 2);
   CHECK(out.binding_count == 2);
   CHECK(out.bindings[0].binding == 0);
   CHECK(out.bindings[0].stride == 12);
   CHECK(out.bindings[1].binding == 1);
   CHECK(out.bindings[1].stride == 0);
   CHECK(out.bindings[1].inputRate == VK_VERTEX_INPUT_RATE_VERTEX);
   CHECK(out.attributes[1].location == 1);
   CHECK(out.attributes[1].binding == 1);
   CHECK(out.attributes[1].offset == 0);
   CHECK(out.attributes[1].format == VK_FORMAT_R32G32B32A32_SFLOAT);
   CHECK(out.attribute_zero_formats[1] == VK_FORMAT_R32G32B32A32_SFLOAT);
   CHECK(out.zero_binding == 1);
   CHECK(out.zero_filled_inputs == 1);
   CHECK(sink_contains("vertex shader input register 1 (mask 0x3"));
   CHECK(sink_contains("it reads 0 by the D3D rule on the zero binding slot 1"));

   /* 没有输入布局（运行时内部图形管线的 hElementLayout=NULL）：签名里的输入
    * 全部没有元素，挂到零绑定（槽 0，两个属性共用）；没有输入时输出全空。 */
   sink_reset();
   CHECK(d3d12_vertex_input_translate(NULL, 0, signature, 2, NULL,
                                      0xffffffffu, &caps, &out) == NULL);
   CHECK(out.binding_count == 1);
   CHECK(out.bindings[0].binding == 0);
   CHECK(out.bindings[0].stride == 0);
   CHECK(out.attribute_count == 2);
   CHECK(out.attributes[0].location == 0);
   CHECK(out.attributes[0].binding == 0);
   CHECK(out.attributes[1].location == 1);
   CHECK(out.attributes[1].binding == 0);
   CHECK(out.divisor_count == 0);
   CHECK(out.zero_binding == 0);
   CHECK(out.zero_filled_inputs == 2);

   /* 开发板实测的内部图形管线：没有输入布局，输入签名也没有条目。 */
   sink_reset();
   CHECK(d3d12_vertex_input_translate(NULL, 0, NULL, 0, NULL, 0xffffffffu,
                                      &caps, &out) == NULL);
   CHECK(out.binding_count == 0);
   CHECK(out.attribute_count == 0);
   CHECK(out.zero_binding == D3D12_VERTEX_INPUT_NO_ZERO_BINDING);
   CHECK(out.zero_filled_inputs == 0);
   CHECK(sink_len == 0);

   /* 系统值不计入读 0 的输入：没有缺元素的用户输入，零绑定也没有。 */
   signature[1] = signature_entry(1, 1, 0xf);
   CHECK(d3d12_vertex_input_translate(elements, 1, signature, 2, NULL,
                                      0xffffffffu, &caps, &out) == NULL);
   CHECK(out.zero_filled_inputs == 0);
   CHECK(out.zero_binding == D3D12_VERTEX_INPUT_NO_ZERO_BINDING);
   CHECK(out.attribute_count == 1);
   CHECK(out.binding_count == 1);
   printf("zero fill: signature inputs without elements read 0, no layout, no "
          "signature\n");
}

/* ---- 8. 位置号取顶点变体键的输入表 ----------------------------------------- */

static void
case_translate_key_location(void)
{
   D3D12DDIARG_INPUT_ELEMENT_DESC elements[1];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[1];
   struct d3d12_gfx_shader_key key;
   struct d3d12_vertex_input_caps caps = panvk_caps();
   struct d3d12_vk_vertex_input out;

   setup();
   elements[0] = element(0, 0, DXGI_FORMAT_R32G32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 3);
   signature[0] = signature_entry(0, 3, 0x3);
   d3d12_gfx_shader_key_init(&key, D3D12_GFX_SHADER_VERTEX, false);
   key.input_count = d3d12_element_layout_vertex_key_inputs(
      signature, 1, key.input, D3D12_GFX_SHADER_KEY_MAX_IO);
   CHECK(key.input[0].reg == 3);
   CHECK(key.input[0].location == 3);

   CHECK(d3d12_vertex_input_translate(elements, 1, signature, 1, &key,
                                      0xffffffffu, &caps, &out) == NULL);
   CHECK(out.attributes[0].location == 3);

   /* 键里的位置号与寄存器号不同：属性按键里的位置号写，与翻译的位置号一致。 */
   key.input[0].location = 4;
   CHECK(d3d12_vertex_input_translate(elements, 1, signature, 1, &key,
                                      0xffffffffu, &caps, &out) == NULL);
   CHECK(out.attributes[0].location == 4);

   /* 键里没有这一寄存器：取寄存器号，与翻译库的缺省一致。 */
   key.input_count = 0;
   CHECK(d3d12_vertex_input_translate(elements, 1, signature, 1, &key,
                                      0xffffffffu, &caps, &out) == NULL);
   CHECK(out.attributes[0].location == 3);
   printf("key: attribute locations follow the vertex variant key input table\n");
}

/* ---- 8b. 开发板实测的输入与未被读取的元素 ------------------------------------ */

/* 开发板实测：draw_tri 一次
 * 调用的两元素布局与顶点输入签名。元素：InputSlot=0, AlignedByteOffset=0,
 * Format=6(R32G32B32_FLOAT), InputSlotClass=0, InstanceDataStepRate=0,
 * InputRegister=0；InputSlot=0, AlignedByteOffset=12, Format=16(R32G32_FLOAT),
 * InputSlotClass=0, InstanceDataStepRate=0, InputRegister=1。签名：
 * in=2，in[0]=SystemValue=0 Register=0 Mask=0x7、in[1]=SystemValue=0 Register=1
 * Mask=0x3，RegisterComponentType 都是 3（FLOAT32）。顶点键输入表为空，位置号
 * 取寄存器号；掩码全为真（建管线时逐元素算出后传入）。 */
static void
case_translate_board_draw_tri(void)
{
   D3D12DDIARG_INPUT_ELEMENT_DESC elements[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[2];
   struct d3d12_vertex_input_caps caps = panvk_caps();
   struct d3d12_vk_vertex_input out;

   setup();
   elements[0] = element(0, 0, DXGI_FORMAT_R32G32B32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   elements[1] = element(0, 12, DXGI_FORMAT_R32G32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 1);
   signature[0] = signature_entry(0, 0, 0x7);
   signature[1] = signature_entry(0, 1, 0x3);

   CHECK(d3d12_vertex_input_translate(elements, 2, signature, 2, NULL,
                                      0xffffffffu, &caps, &out) == NULL);
   CHECK(out.unsupported == 0);
   CHECK(out.reason[0] == '\0');
   CHECK(out.binding_count == 1);
   CHECK(out.bindings[0].binding == 0);
   CHECK(out.bindings[0].stride == 20);
   CHECK(out.bindings[0].inputRate == VK_VERTEX_INPUT_RATE_VERTEX);
   CHECK(out.attribute_count == 2);
   CHECK(out.attributes[0].location == 0);
   CHECK(out.attributes[0].binding == 0);
   CHECK(out.attributes[0].format == VK_FORMAT_R32G32B32_SFLOAT);
   CHECK(out.attributes[0].offset == 0);
   CHECK(out.attributes[1].location == 1);
   CHECK(out.attributes[1].binding == 0);
   CHECK(out.attributes[1].format == VK_FORMAT_R32G32_SFLOAT);
   CHECK(out.attributes[1].offset == 12);
   CHECK(out.divisor_count == 0);
   CHECK(out.zero_binding == D3D12_VERTEX_INPUT_NO_ZERO_BINDING);
   CHECK(out.attribute_zero_formats[0] == VK_FORMAT_R32G32B32A32_SFLOAT);
   CHECK(out.attribute_zero_formats[1] == VK_FORMAT_R32G32B32A32_SFLOAT);
   CHECK(out.zero_filled_inputs == 0);
   printf("board draw_tri: two elements on one slot, two attributes, binding "
          "stride 20\n");
}

/* 开发板实测：draw_sysval 一次调用的一元素布局与三项输入签名（dxc 把两个系统值
 * 放在各自的寄存器）。签名：in=3，in[0]=SystemValue=0 Register=0 Mask=0x7
 * RegisterComponentType=3、in[1]=SystemValue=6(SV_VertexID) Register=1 Mask=0x1
 * RegisterComponentType=1(UINT32)、in[2]=SystemValue=8(SV_InstanceID) Register=2
 * Mask=0x1 RegisterComponentType=1。系统值条目不是用户条目，寄存器 1 与 2 不产生
 * 属性，也不计入读 0 的输入。 */
static void
case_translate_board_draw_sysval(void)
{
   D3D12DDIARG_INPUT_ELEMENT_DESC elements[1];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[3];
   struct d3d12_vertex_input_caps caps = panvk_caps();
   struct d3d12_vk_vertex_input out;

   setup();
   elements[0] = element(0, 0, DXGI_FORMAT_R32G32B32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   signature[0] = signature_entry(0, 0, 0x7);
   signature[1] = signature_entry(6, 1, 0x1);
   signature[1].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_UINT32;
   signature[2] = signature_entry(8, 2, 0x1);
   signature[2].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_UINT32;

   CHECK(d3d12_vertex_input_translate(elements, 1, signature, 3, NULL,
                                      0xffffffffu, &caps, &out) == NULL);
   CHECK(out.unsupported == 0);
   CHECK(out.binding_count == 1);
   CHECK(out.bindings[0].binding == 0);
   CHECK(out.bindings[0].stride == 12);
   CHECK(out.attribute_count == 1);
   CHECK(out.attributes[0].location == 0);
   CHECK(out.attributes[0].format == VK_FORMAT_R32G32B32_SFLOAT);
   CHECK(out.attributes[0].offset == 0);
   CHECK(out.zero_binding == D3D12_VERTEX_INPUT_NO_ZERO_BINDING);
   CHECK(out.attribute_zero_formats[0] == VK_FORMAT_R32G32B32A32_SFLOAT);
   CHECK(out.zero_filled_inputs == 0);
   printf("board draw_sysval: one element, system values in own registers\n");
}

/* 开发板实测：探针 input_unused 声明三个元素（POS 偏移 0、EXTRA 偏移 8、COLOR
 * 偏移 24），D3D12 运行时在调用 pfnCreateElementLayout 之前按顶点着色器输入签名
 * 剔除了未被读取的 EXTRA，向驱动传入 2 个元素并保留了 COLOR 的非连续显式偏移 24：
 *   - element[0]: InputSlot=0, AlignedByteOffset=0, Format=16(R32G32_FLOAT),
 *     InputSlotClass=0, InstanceDataStepRate=0, InputRegister=0
 *   - element[1]: InputSlot=0, AlignedByteOffset=24, Format=42(R32_UINT),
 *     InputSlotClass=0, InstanceDataStepRate=0, InputRegister=1
 * 顶点着色器签名 in=3：
 *   - in[0]: SystemValue=0, Register=0, Mask=0x3, RegisterComponentType=3, MinPrecision=0
 *   - in[1]: SystemValue=0, Register=1, Mask=0x1, RegisterComponentType=1, MinPrecision=0
 *   - in[2]: SystemValue=6, Register=2, Mask=0x1, RegisterComponentType=1, MinPrecision=0 */
static void
case_translate_board_input_unused(void)
{
   D3D12DDIARG_INPUT_ELEMENT_DESC elements[2];
   D3D12DDIARG_CREATEELEMENTLAYOUT_0010 args;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[3];
   struct d3d12_element_layout_info info;
   struct d3d12_gfx_shader_key key;
   struct d3d12_vertex_input_caps caps = panvk_caps();
   struct d3d12_vk_vertex_input out;

   setup();
   elements[0] = element(0, 0, DXGI_FORMAT_R32G32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   elements[1] = element(0, 24, DXGI_FORMAT_R32_UINT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 1);
   memset(&args, 0, sizeof(args));
   args.pVertexElements = elements;
   args.NumElements = 2;
   d3d12_element_layout_create(device_handle(), &args, layout_handle(0));
   memset(&info, 0, sizeof(info));
   CHECK(d3d12_element_layout_get_info(
      (const struct d3d12_element_layout *)layout_mem[0], &info));
   CHECK(info.count == 2);

   signature[0] = signature_entry(0, 0, 0x3);
   signature[1] = signature_entry(0, 1, 0x1);
   signature[1].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_UINT32;
   signature[2] = signature_entry(6, 2, 0x1);
   signature[2].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_UINT32;

   memset(&key, 0, sizeof(key));
   key.input_count = d3d12_element_layout_vertex_key_inputs(
      signature, 3, key.input, D3D12_GFX_SHADER_KEY_MAX_IO);
   CHECK(key.input_count == 3);

   sink_reset();
   CHECK(d3d12_vertex_input_translate(info.elements, info.count, signature, 3,
                                      &key, 0x3u, &caps, &out) == NULL);
   CHECK(out.unsupported == 0);
   CHECK(out.reason[0] == '\0');
   CHECK(out.binding_count == 1);
   CHECK(out.bindings[0].binding == 0);
   CHECK(out.bindings[0].stride == 28);
   CHECK(out.bindings[0].inputRate == VK_VERTEX_INPUT_RATE_VERTEX);
   CHECK(out.attribute_count == 2);
   CHECK(out.attributes[0].location == 0);
   CHECK(out.attributes[0].binding == 0);
   CHECK(out.attributes[0].format == VK_FORMAT_R32G32_SFLOAT);
   CHECK(out.attributes[0].offset == 0);
   CHECK(out.attribute_zero_formats[0] == VK_FORMAT_R32G32B32A32_SFLOAT);
   CHECK(out.attributes[1].location == 1);
   CHECK(out.attributes[1].binding == 0);
   CHECK(out.attributes[1].format == VK_FORMAT_R32_UINT);
   CHECK(out.attributes[1].offset == 24);
   CHECK(out.attribute_zero_formats[1] == VK_FORMAT_R32G32B32A32_UINT);
   CHECK(out.divisor_count == 0);
   CHECK(out.zero_binding == D3D12_VERTEX_INPUT_NO_ZERO_BINDING);
   CHECK(out.zero_filled_inputs == 0);
   CHECK(!sink_contains("the element is ignored"));

   d3d12_element_layout_destroy(device_handle(), layout_handle(0));
   printf("board input_unused: runtime-stripped 2 elements keep offset 24, "
          "binding stride 28\n");
}

/* 未被读取的元素：偏移与槽内范围照算，属性与绑定不产生。
 *   - 中间元素的寄存器 5 不在签名里，追加偏移仍以它的终点为基准；
 *   - InputRegister 取 32 与 0xffffffff 的元素直接算找不到，独占的槽 3 没有
 *     绑定；
 *   - 同一寄存器先列系统值条目再列用户条目时元素被读取，只有系统值条目的
 *     寄存器上的元素被忽略，它的槽位没有绑定。 */
static void
case_translate_not_consumed(void)
{
   D3D12DDIARG_INPUT_ELEMENT_DESC elements[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[3];
   struct d3d12_vertex_input_caps caps = panvk_caps();
   struct d3d12_vk_vertex_input out;

   /* 中间元素 R8_UNORM 追加到 12 字节之后（终点 13），R32_FLOAT 追加按
    * min(4, 4) 取整到 16。 */
   setup();
   elements[0] = element(0, D3D12_ELEMENT_LAYOUT_APPEND,
                         DXGI_FORMAT_R32G32B32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   elements[1] = element(0, D3D12_ELEMENT_LAYOUT_APPEND, DXGI_FORMAT_R8_UNORM,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 5);
   elements[2] = element(0, D3D12_ELEMENT_LAYOUT_APPEND, DXGI_FORMAT_R32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 1);
   signature[0] = signature_entry(0, 0, 0x7);
   signature[1] = signature_entry(0, 1, 0x1);
   sink_reset();
   CHECK(d3d12_vertex_input_translate(elements, 3, signature, 2, NULL,
                                      0xffffffffu, &caps, &out) == NULL);
   CHECK(out.unsupported == 0);
   CHECK(out.binding_count == 1);
   CHECK(out.bindings[0].binding == 0);
   CHECK(out.bindings[0].stride == 20);
   CHECK(out.attribute_count == 2);
   CHECK(out.attributes[0].location == 0);
   CHECK(out.attributes[0].format == VK_FORMAT_R32G32B32_SFLOAT);
   CHECK(out.attributes[0].offset == 0);
   CHECK(out.attributes[1].location == 1);
   CHECK(out.attributes[1].format == VK_FORMAT_R32_SFLOAT);
   CHECK(out.attributes[1].offset == 16);
   CHECK(out.zero_filled_inputs == 0);
   CHECK(sink_contains("elements[1].InputRegister=5"));
   CHECK(sink_contains("the element is ignored"));

   /* 寄存器号 32 与 0xffffffff；槽 3 只有未被读取的元素。同一原因只写第一次。 */
   setup();
   elements[0] = element(0, 0, DXGI_FORMAT_R32G32B32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   elements[1] = element(3, 0, DXGI_FORMAT_R32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 32);
   elements[2] = element(3, 4, DXGI_FORMAT_R32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0,
                         0xffffffffu);
   signature[0] = signature_entry(0, 0, 0x7);
   sink_reset();
   CHECK(d3d12_vertex_input_translate(elements, 3, signature, 1, NULL,
                                      0xffffffffu, &caps, &out) == NULL);
   CHECK(out.binding_count == 1);
   CHECK(out.bindings[0].binding == 0);
   CHECK(out.bindings[0].stride == 12);
   CHECK(out.attribute_count == 1);
   CHECK(out.attributes[0].location == 0);
   CHECK(out.attributes[0].offset == 0);
   CHECK(out.zero_filled_inputs == 0);
   CHECK(sink_contains("the element is ignored"));

   /* 寄存器 0 先列系统值条目（系统值 6）再列用户条目：元素对上用户条目建出
    * 属性。寄存器 1 只有系统值 8 的条目：元素被忽略，槽 1 没有绑定。 */
   setup();
   elements[0] = element(0, 0, DXGI_FORMAT_R32G32B32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   elements[1] = element(1, 0, DXGI_FORMAT_R32_UINT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 1);
   signature[0] = signature_entry(6, 0, 0x8);
   signature[0].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_UINT32;
   signature[1] = signature_entry(0, 0, 0x7);
   signature[2] = signature_entry(8, 1, 0x1);
   signature[2].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_UINT32;
   sink_reset();
   CHECK(d3d12_vertex_input_translate(elements, 2, signature, 3, NULL,
                                      0xffffffffu, &caps, &out) == NULL);
   CHECK(out.binding_count == 1);
   CHECK(out.bindings[0].binding == 0);
   CHECK(out.bindings[0].stride == 12);
   CHECK(out.attribute_count == 1);
   CHECK(out.attributes[0].location == 0);
   CHECK(out.attributes[0].binding == 0);
   CHECK(out.attributes[0].format == VK_FORMAT_R32G32B32_SFLOAT);
   CHECK(out.attributes[0].offset == 0);
   CHECK(out.zero_filled_inputs == 0);
   CHECK(sink_contains("the element is ignored"));
   printf("not consumed: offsets still count, no attribute, no binding for "
          "the slot\n");
}

/* B8G8R8X8_UNORM 的取数格式是 B8G8R8_UNORM（VkFormat 30），元素字节数仍按 4 字节
 * 算追加偏移；R32_FLOAT（VkFormat 100）追加按 min(4, 4) 取整到 4。 */
static void
case_translate_vertex_pipe(void)
{
   D3D12DDIARG_INPUT_ELEMENT_DESC elements[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[2];
   struct d3d12_vertex_input_caps caps = panvk_caps();
   struct d3d12_vk_vertex_input out;

   setup();
   elements[0] = element(0, D3D12_ELEMENT_LAYOUT_APPEND,
                         DXGI_FORMAT_B8G8R8X8_UNORM,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   elements[1] = element(0, D3D12_ELEMENT_LAYOUT_APPEND, DXGI_FORMAT_R32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 1);
   signature[0] = signature_entry(0, 0, 0xf);
   signature[1] = signature_entry(0, 1, 0x1);
   CHECK(d3d12_vertex_input_translate(elements, 2, signature, 2, NULL,
                                      0xffffffffu, &caps, &out) == NULL);
   CHECK(out.binding_count == 1);
   CHECK(out.bindings[0].binding == 0);
   CHECK(out.bindings[0].stride == 8);
   CHECK(out.attribute_count == 2);
   CHECK(out.attributes[0].location == 0);
   CHECK((int)out.attributes[0].format == 30 /* VK_FORMAT_B8G8R8_UNORM */);
   CHECK(out.attributes[0].offset == 0);
   CHECK(out.attributes[1].location == 1);
   CHECK((int)out.attributes[1].format == 100 /* VK_FORMAT_R32_SFLOAT */);
   CHECK(out.attributes[1].offset == 4);
   printf("vertex pipe: B8G8R8X8_UNORM reads as B8G8R8_UNORM, offsets by 4 "
          "bytes\n");
}

/* 掩码 vertex_buffer_ok 与 d3d12_format_vertex_buffer_supported 的回答一一对应：
 * 被读取元素的位为 0 时按实现不支持拒绝（原因写
 * D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER），未被读取的元素不看掩码，它的格式只
 * 要求有元素字节数。 */
static void
case_translate_buffer_mask(void)
{
   D3D12DDIARG_INPUT_ELEMENT_DESC elements[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[1];
   struct d3d12_vertex_input_caps caps = panvk_caps();
   struct d3d12_vk_vertex_input out;

   setup();
   elements[0] = element(0, 0, DXGI_FORMAT_R32G32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   elements[1] = element(1, 0, DXGI_FORMAT_R32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 5);
   signature[0] = signature_entry(0, 0, 0x3);

   /* 位 0 为真、位 1 为假：被读取的元素建出，未被读取的元素仍然忽略。 */
   CHECK(d3d12_vertex_input_translate(elements, 2, signature, 1, NULL, 0x1u,
                                      &caps, &out) == NULL);
   CHECK(out.attribute_count == 1);
   CHECK(out.binding_count == 1);
   CHECK(out.bindings[0].binding == 0);

   /* 位 0 为假：被读取的元素拒绝，unsupported 为真，原因写能力位的名字。 */
   sink_reset();
   CHECK(d3d12_vertex_input_translate(elements, 2, signature, 1, NULL, 0x0u,
                                      &caps, &out) != NULL);
   CHECK(out.unsupported == 1);
   CHECK(sink_contains("elements[0].Format=16"));
   CHECK(sink_contains("D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER"));

   /* 未被读取的元素格式为 DXGI_FORMAT_UNKNOWN（0）：没有元素字节数，以
    * E_INVALIDARG 一类拒绝，unsupported 为假。 */
   elements[0] = element(0, 0, DXGI_FORMAT_UNKNOWN,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 5);
   sink_reset();
   CHECK(d3d12_vertex_input_translate(elements, 1, signature, 1, NULL,
                                      0xffffffffu, &caps, &out) != NULL);
   CHECK(out.unsupported == 0);
   CHECK(sink_contains("has no element byte count"));
   printf("buffer mask: consumed element rejected without its bit, unconsumed "
          "element ignores the mask\n");
}

/* ---- 8c. 缺元素的用户输入挂零绑定 ------------------------------------------ */

/* 四个用例的期望值按下面的输入与零绑定规则推出：
 *   - 用例 1 三项用户输入缺元素：零绑定取槽 1，三个属性按分量类型 UINT32、
 *     SINT32、FLOAT32 取 R32G32B32A32_UINT、_SINT、_SFLOAT，取零格式是各自的
 *     格式；
 *   - 用例 2 31 个槽被元素占用：零绑定取槽 31，寄存器 31 的属性按 FLOAT32 取
 *     _SFLOAT；
 *   - 用例 3 能力只有 16 个绑定且 16 个槽都被占：没有零绑定，写一次原因（读 0
 *     的原因行保持原句）；
 *   - 用例 4 元素占槽 0 与 2：零绑定取最小的空槽 1，绑定条目跟在被占用槽的后面；
 *     R32_UINT 元素的取零格式取 _UINT，零绑定上的属性取它自己的格式。 */
static void
case_translate_zero_binding(void)
{
   /* 用例 1：一项元素（寄存器 0），签名四项用户输入，寄存器 1～3 没有元素。 */
   {
      D3D12DDIARG_INPUT_ELEMENT_DESC elements[1];
      D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[4];
      struct d3d12_vertex_input_caps caps = panvk_caps();
      struct d3d12_vk_vertex_input out;

      setup();
      elements[0] = element(0, 0, DXGI_FORMAT_R32G32B32_FLOAT,
                            D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0,
                            0);
      signature[0] = signature_entry(0, 0, 0x7);
      signature[1] = signature_entry(0, 1, 0xf);
      signature[1].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_UINT32;
      signature[2] = signature_entry(0, 2, 0xf);
      signature[2].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_SINT32;
      signature[3] = signature_entry(0, 3, 0x3);
      sink_reset();
      CHECK(d3d12_vertex_input_translate(elements, 1, signature, 4, NULL,
                                         0xffffffffu, &caps, &out) == NULL);
      CHECK(out.unsupported == 0);
      CHECK(out.reason[0] == '\0');
      CHECK(out.binding_count == 2);
      CHECK(out.bindings[0].binding == 0);
      CHECK(out.bindings[0].stride == 12);
      CHECK(out.bindings[0].inputRate == VK_VERTEX_INPUT_RATE_VERTEX);
      CHECK(out.bindings[1].binding == 1);
      CHECK(out.bindings[1].stride == 0);
      CHECK(out.bindings[1].inputRate == VK_VERTEX_INPUT_RATE_VERTEX);
      CHECK(out.attribute_count == 4);
      CHECK(out.attributes[0].location == 0);
      CHECK(out.attributes[0].binding == 0);
      CHECK(out.attributes[0].format == VK_FORMAT_R32G32B32_SFLOAT);
      CHECK(out.attributes[0].offset == 0);
      CHECK(out.attribute_zero_formats[0] == VK_FORMAT_R32G32B32A32_SFLOAT);
      CHECK(out.attributes[1].location == 1);
      CHECK(out.attributes[1].binding == 1);
      CHECK(out.attributes[1].format == VK_FORMAT_R32G32B32A32_UINT);
      CHECK(out.attributes[1].offset == 0);
      CHECK(out.attribute_zero_formats[1] == VK_FORMAT_R32G32B32A32_UINT);
      CHECK(out.attributes[2].location == 2);
      CHECK(out.attributes[2].binding == 1);
      CHECK(out.attributes[2].format == VK_FORMAT_R32G32B32A32_SINT);
      CHECK(out.attributes[2].offset == 0);
      CHECK(out.attribute_zero_formats[2] == VK_FORMAT_R32G32B32A32_SINT);
      CHECK(out.attributes[3].location == 3);
      CHECK(out.attributes[3].binding == 1);
      CHECK(out.attributes[3].format == VK_FORMAT_R32G32B32A32_SFLOAT);
      CHECK(out.attributes[3].offset == 0);
      CHECK(out.attribute_zero_formats[3] == VK_FORMAT_R32G32B32A32_SFLOAT);
      CHECK(out.divisor_count == 0);
      CHECK(out.zero_binding == 1);
      CHECK(out.zero_filled_inputs == 3);
      CHECK(sink_contains("it reads 0 by the D3D rule on the zero binding "
                          "slot 1"));
   }

   /* 用例 2：31 个元素各占槽 0～30，签名 32 项用户输入，寄存器 31 没有元素。 */
   {
      D3D12DDIARG_INPUT_ELEMENT_DESC elements[31];
      D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[32];
      struct d3d12_vertex_input_caps caps = panvk_caps();
      struct d3d12_vk_vertex_input out;
      unsigned i;

      setup();
      for (i = 0; i < 31; i++) {
         elements[i] = element(i, 0, DXGI_FORMAT_R32_FLOAT,
                               D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA,
                               0, i);
      }
      for (i = 0; i < 32; i++)
         signature[i] = signature_entry(0, i, 0x1);
      sink_reset();
      CHECK(d3d12_vertex_input_translate(elements, 31, signature, 32, NULL,
                                         0xffffffffu, &caps, &out) == NULL);
      CHECK(out.unsupported == 0);
      CHECK(out.binding_count == 32);
      CHECK(out.bindings[30].binding == 30);
      CHECK(out.bindings[30].stride == 4);
      CHECK(out.bindings[31].binding == 31);
      CHECK(out.bindings[31].stride == 0);
      CHECK(out.bindings[31].inputRate == VK_VERTEX_INPUT_RATE_VERTEX);
      CHECK(out.attribute_count == 32);
      CHECK(out.attributes[30].location == 30);
      CHECK(out.attributes[30].binding == 30);
      CHECK(out.attributes[30].format == VK_FORMAT_R32_SFLOAT);
      CHECK(out.attribute_zero_formats[30] == VK_FORMAT_R32G32B32A32_SFLOAT);
      CHECK(out.attributes[31].location == 31);
      CHECK(out.attributes[31].binding == 31);
      CHECK(out.attributes[31].format == VK_FORMAT_R32G32B32A32_SFLOAT);
      CHECK(out.attributes[31].offset == 0);
      CHECK(out.attribute_zero_formats[31] == VK_FORMAT_R32G32B32A32_SFLOAT);
      CHECK(out.zero_binding == 31);
      CHECK(out.zero_filled_inputs == 1);
   }

   /* 用例 3：16 个元素占满 16 个绑定（槽 0～15），寄存器 16 没有元素；槽位的
    * 上限是 16，没有空槽，不挂零绑定，写一次原因。 */
   {
      D3D12DDIARG_INPUT_ELEMENT_DESC elements[16];
      D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[17];
      struct d3d12_vertex_input_caps caps = panvk_caps();
      struct d3d12_vk_vertex_input out;
      unsigned i;

      setup();
      caps.max_bindings = 16;
      for (i = 0; i < 16; i++) {
         elements[i] = element(i, 0, DXGI_FORMAT_R32_FLOAT,
                               D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA,
                               0, i);
      }
      for (i = 0; i < 17; i++)
         signature[i] = signature_entry(0, i, 0x1);
      sink_reset();
      CHECK(d3d12_vertex_input_translate(elements, 16, signature, 17, NULL,
                                         0xffffffffu, &caps, &out) == NULL);
      CHECK(out.unsupported == 0);
      CHECK(out.reason[0] == '\0');
      CHECK(out.binding_count == 16);
      CHECK(out.bindings[15].binding == 15);
      CHECK(out.bindings[15].stride == 4);
      CHECK(out.attribute_count == 16);
      CHECK(out.attributes[15].location == 15);
      CHECK(out.attributes[15].binding == 15);
      CHECK(out.zero_binding == D3D12_VERTEX_INPUT_NO_ZERO_BINDING);
      CHECK(out.zero_filled_inputs == 1);
      CHECK(sink_contains("no input slot below maxVertexInputBindings=16 is "
                          "free for a zero binding"));
      CHECK(sink_contains("the input reads 0 without an attribute"));
      CHECK(sink_contains("it reads 0 by the D3D rule"));
   }

   /* 用例 4：元素占槽 0 与 2，签名里寄存器 4 没有元素：零绑定取最小的空槽 1，
    * 绑定条目按槽位号 0、2 在前，零绑定 1 追加在后。 */
   {
      D3D12DDIARG_INPUT_ELEMENT_DESC elements[2];
      D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[3];
      struct d3d12_vertex_input_caps caps = panvk_caps();
      struct d3d12_vk_vertex_input out;

      setup();
      elements[0] = element(0, 0, DXGI_FORMAT_R32G32B32_FLOAT,
                            D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0,
                            0);
      elements[1] = element(2, 0, DXGI_FORMAT_R32_UINT,
                            D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0,
                            1);
      signature[0] = signature_entry(0, 0, 0x7);
      signature[1] = signature_entry(0, 1, 0x1);
      signature[1].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_UINT32;
      signature[2] = signature_entry(0, 4, 0xf);
      signature[2].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_UNKNOWN;
      sink_reset();
      CHECK(d3d12_vertex_input_translate(elements, 2, signature, 3, NULL,
                                         0xffffffffu, &caps, &out) == NULL);
      CHECK(out.unsupported == 0);
      CHECK(out.binding_count == 3);
      CHECK(out.bindings[0].binding == 0);
      CHECK(out.bindings[0].stride == 12);
      CHECK(out.bindings[1].binding == 2);
      CHECK(out.bindings[1].stride == 4);
      CHECK(out.bindings[2].binding == 1);
      CHECK(out.bindings[2].stride == 0);
      CHECK(out.bindings[2].inputRate == VK_VERTEX_INPUT_RATE_VERTEX);
      CHECK(out.attribute_count == 3);
      CHECK(out.attributes[0].location == 0);
      CHECK(out.attributes[0].binding == 0);
      CHECK(out.attributes[0].format == VK_FORMAT_R32G32B32_SFLOAT);
      CHECK(out.attribute_zero_formats[0] == VK_FORMAT_R32G32B32A32_SFLOAT);
      CHECK(out.attributes[1].location == 1);
      CHECK(out.attributes[1].binding == 2);
      CHECK(out.attributes[1].format == VK_FORMAT_R32_UINT);
      CHECK(out.attribute_zero_formats[1] == VK_FORMAT_R32G32B32A32_UINT);
      CHECK(out.attributes[2].location == 4);
      CHECK(out.attributes[2].binding == 1);
      CHECK(out.attributes[2].format == VK_FORMAT_R32G32B32A32_SFLOAT);
      CHECK(out.attributes[2].offset == 0);
      CHECK(out.attribute_zero_formats[2] == VK_FORMAT_R32G32B32A32_SFLOAT);
      CHECK(out.zero_binding == 1);
      CHECK(out.zero_filled_inputs == 1);
      CHECK(sink_contains("it reads 0 by the D3D rule on the zero binding "
                          "slot 1"));
   }
   printf("zero binding: missing inputs attach to the lowest free slot, "
          "formats by component type, no free slot logs once\n");
}

/* ---- 9. 没法复制的参数与元素取值 ------------------------------------------ */

/* 没法复制的参数：建立入口经 pfnSetErrorCb 报告 E_INVALIDARG，私有内存一个字节
 * 也不写。size_zero 为真时大小入口返回 0（元素数越过上限）。 */
static void
check_rejected(const D3D12DDIARG_INPUT_ELEMENT_DESC *elements, unsigned count,
               bool size_zero, const char *want, unsigned line)
{
   D3D12DDIARG_CREATEELEMENTLAYOUT_0010 args;
   SIZE_T size;
   int errors_before;
   unsigned i;

   memset(&args, 0, sizeof(args));
   args.pVertexElements = elements;
   args.NumElements = count;
   /* 私有内存先填成非零，拒绝时不能写任何字节。每个用例从新的日志计数开始：
    * 同一类原因在后面的用例里还要写出全文。 */
   memset(layout_mem[0], 0xcd, sizeof(layout_mem[0]));
   d3d12_log_reset_for_test();
   sink_reset();
   size = d3d12_element_layout_calc_private_size(device_handle(), &args);
   if ((size == 0) != size_zero) {
      fprintf(stderr, "FAIL %u: layout answered %llu bytes\n", line,
              (unsigned long long)size);
      fails++;
   }
   errors_before = d3d12_fake_rt_error_count(&rt);
   d3d12_element_layout_create(device_handle(), &args, layout_handle(0));
   CHECK(d3d12_fake_rt_error_count(&rt) == errors_before + 1);
   CHECK(d3d12_fake_rt_error(&rt, errors_before) == E_INVALIDARG);
   CHECK(sink_contains(want));
   for (i = 0; i < sizeof(layout_mem[0]); i++) {
      if (layout_mem[0][i] != 0xcd) {
         fprintf(stderr, "FAIL %u: rejected create wrote byte %u\n", line, i);
         fails++;
         break;
      }
   }
   CHECK(live_counts().element_layouts == 0);
}

/* 元素取值不合法时建立入口照样建成、不报告错误、元素表原样复制；同一张表交给
 * 合法性规则 d3d12_element_layout_validate（顶点输入翻译在建图形管线状态时调用）
 * 得到原因。 */
static void
check_kept(const D3D12DDIARG_INPUT_ELEMENT_DESC *elements, unsigned count,
           const char *want, unsigned line)
{
   D3D12DDIARG_CREATEELEMENTLAYOUT_0010 args;
   struct d3d12_element_layout_info info;
   char reason[D3D12_ELEMENT_LAYOUT_REASON_MAX];
   int errors_before;

   memset(&args, 0, sizeof(args));
   args.pVertexElements = elements;
   args.NumElements = count;
   d3d12_log_reset_for_test();
   sink_reset();
   if (d3d12_element_layout_calc_private_size(device_handle(), &args) !=
       d3d12_element_layout_private_size(&args)) {
      fprintf(stderr, "FAIL %u: size entry differs from the private size\n",
              line);
      fails++;
   }
   errors_before = d3d12_fake_rt_error_count(&rt);
   d3d12_element_layout_create(device_handle(), &args, layout_handle(0));
   CHECK(d3d12_fake_rt_error_count(&rt) == errors_before);
   CHECK(live_counts().element_layouts == 1);
   CHECK(d3d12_element_layout_get_info(
      (const struct d3d12_element_layout *)layout_mem[0], &info));
   CHECK(info.count == count);
   CHECK(info.elements != NULL &&
         memcmp(info.elements, elements, count * sizeof(elements[0])) == 0);
   d3d12_element_layout_destroy(device_handle(), layout_handle(0));
   reason[0] = '\0';
   if (d3d12_element_layout_validate(elements, count, reason, sizeof(reason)) ==
          NULL ||
       strstr(reason, want) == NULL) {
      fprintf(stderr, "FAIL %u: validate reason \"%s\" lacks \"%s\"\n", line,
              reason, want);
      fails++;
   }
}

static void
case_object_invalid(void)
{
   D3D12DDIARG_INPUT_ELEMENT_DESC elements[33];
   D3D12DDIARG_CREATEELEMENTLAYOUT_0010 args;
   struct d3d12_element_layout_info info;
   unsigned i;

   setup();
   for (i = 0; i < 33; i++) {
      elements[i] = element(0, i * 4, DXGI_FORMAT_R32_FLOAT,
                            D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0,
                            i);
   }
   /* 元素数越上限：私有内存按上限给出，装不下，拒绝。 */
   check_rejected(elements, 33, true, "NumElements=33 exceeds 32", __LINE__);
   /* 元素表为空而元素数非 0：没有可复制的表，拒绝。 */
   check_rejected(NULL, 2, false, "NumElements=2 but pVertexElements is NULL",
                  __LINE__);
   /* 参数为空。 */
   d3d12_log_reset_for_test();
   sink_reset();
   CHECK(d3d12_element_layout_calc_private_size(device_handle(), NULL) == 0);
   CHECK(live_counts().element_layouts == 0);

   /* 槽位越界。 */
   elements[0] = element(32, 0, DXGI_FORMAT_R32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   check_kept(elements, 1, "elements[0].InputSlot=32 is not below 32", __LINE__);
   /* 分类越界。 */
   elements[0] = element(0, 0, DXGI_FORMAT_R32_FLOAT,
                         (D3D12DDI_INPUT_CLASSIFICATION)2, 0, 0);
   check_kept(elements, 1, "elements[0].InputSlotClass=2", __LINE__);
   /* 按顶点而步进率非 0。 */
   elements[0] = element(0, 0, DXGI_FORMAT_R32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 1, 0);
   check_kept(elements, 1, "InstanceDataStepRate=1 must be 0 for "
                           "PER_VERTEX_DATA", __LINE__);
   /* 同一槽位的分类与步进率不一致。 */
   elements[0] = element(0, 0, DXGI_FORMAT_R32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   elements[1] = element(0, 4, DXGI_FORMAT_R32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_INSTANCE_DATA, 1, 1);
   check_kept(elements, 2, "has InputSlotClass=1 InstanceDataStepRate=1",
              __LINE__);
   /* 显式偏移加格式字节数回绕。 */
   elements[0] = element(0, 0xfffffff0u, DXGI_FORMAT_R32G32B32A32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   check_kept(elements, 1, "plus 16 bytes of the format wraps the 32-bit offset",
              __LINE__);
   /* 追加偏移回绕：1 字节元素放在最后一字节，再追加 1 字节。 */
   elements[0] = element(0, 0xfffffffeu, DXGI_FORMAT_R8_UNORM,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   elements[1] = element(0, D3D12_ELEMENT_LAYOUT_APPEND, DXGI_FORMAT_R8_UNORM,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 1);
   check_kept(elements, 2, "AlignedByteOffset=APPEND after offset", __LINE__);

   /* 库引用非空：照样建成，原值随元素表交给图形管线状态（返回 E_NOTIMPL 的用例在
    * d3d12_pipeline_gfx_test.c）。 */
   elements[0] = element(0, 0, DXGI_FORMAT_R32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   memset(&args, 0, sizeof(args));
   args.pVertexElements = elements;
   args.NumElements = 1;
   args.LibraryReference.hLibrary.pDrvPrivate = (void *)0x1234;
   args.LibraryReference.PipelineIndex = 7;
   {
      int errors_before = d3d12_fake_rt_error_count(&rt);

      d3d12_log_reset_for_test();
      sink_reset();
      d3d12_element_layout_create(device_handle(), &args, layout_handle(0));
      CHECK(d3d12_fake_rt_error_count(&rt) == errors_before);
   }
   CHECK(live_counts().element_layouts == 1);
   CHECK(d3d12_element_layout_get_info(
      (const struct d3d12_element_layout *)layout_mem[0], &info));
   CHECK(info.library.hLibrary.pDrvPrivate == (void *)0x1234);
   CHECK(info.library.PipelineIndex == 7);
   d3d12_element_layout_destroy(device_handle(), layout_handle(0));
   CHECK(live_counts().element_layouts == 0);
   printf("invalid: element count and null table rejected; slot, class, step "
          "rate, conflict, offset and library kept for the pipeline state\n");
}

/* ---- 11. 实现能力的上限 ---------------------------------------------------- */

static void
case_caps_limits(void)
{
   D3D12DDIARG_INPUT_ELEMENT_DESC elements[17];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[17];
   struct d3d12_vertex_input_caps caps = caps_16();
   struct d3d12_vk_vertex_input out;
   unsigned i;

   setup();
   for (i = 0; i < 17; i++) {
      elements[i] = element(0, i, DXGI_FORMAT_R8_UNORM,
                            D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0,
                            i);
      signature[i] = signature_entry(0, i, 0x1);
   }
   sink_reset();
   CHECK(d3d12_vertex_input_translate(elements, 17, signature, 17, NULL,
                                      0xffffffffu, &caps, &out) != NULL);
   CHECK(out.unsupported == 1);
   CHECK(sink_contains("17 elements, the implementation accepts 16 vertex "
                       "attributes"));

   /* 槽位号越出 maxVertexInputBindings。 */
   elements[0] = element(16, 0, DXGI_FORMAT_R32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   signature[0] = signature_entry(0, 0, 0x1);
   CHECK(d3d12_vertex_input_translate(elements, 1, signature, 1, NULL,
                                      0xffffffffu, &caps, &out) != NULL);
   CHECK(out.unsupported == 1);
   CHECK(sink_contains("maxVertexInputBindings=16"));

   /* 步进字节数越出 maxVertexInputBindingStride。 */
   caps = caps_16();
   caps.max_binding_stride = 8;
   elements[0] = element(0, 0, DXGI_FORMAT_R32G32B32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   CHECK(d3d12_vertex_input_translate(elements, 1, signature, 1, NULL,
                                      0xffffffffu, &caps, &out) != NULL);
   CHECK(out.unsupported == 1);
   CHECK(sink_contains("the implementation accepts strides up to 8"));

   /* 两个元素落在同一位置号。 */
   caps = caps_16();
   elements[0] = element(0, 0, DXGI_FORMAT_R32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   elements[1] = element(0, 4, DXGI_FORMAT_R32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   signature[1] = signature_entry(0, 0, 0x1);
   CHECK(d3d12_vertex_input_translate(elements, 2, signature, 2, NULL,
                                      0xffffffffu, &caps, &out) != NULL);
   CHECK(out.unsupported == 0);
   CHECK(sink_contains("another element already uses"));

   /* 输出指针为空与能力为空。 */
   CHECK(d3d12_vertex_input_translate(elements, 1, signature, 1, NULL,
                                      0xffffffffu, &caps, NULL) != NULL);
   CHECK(d3d12_vertex_input_translate(elements, 1, signature, 1, NULL,
                                      0xffffffffu, NULL, &out) != NULL);
   CHECK(out.unsupported == 0);
   printf("caps: attribute count, binding index, stride, duplicate location, "
          "null arguments\n");
}

/* ---- 12. 计数与销毁 -------------------------------------------------------- */

static void
case_counts(void)
{
   D3D12DDIARG_INPUT_ELEMENT_DESC elements[1];
   D3D12DDIARG_CREATEELEMENTLAYOUT_0010 args;

   setup();
   elements[0] = element(0, 0, DXGI_FORMAT_R32G32B32_FLOAT,
                         D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA, 0, 0);
   memset(&args, 0, sizeof(args));
   args.pVertexElements = elements;
   args.NumElements = 1;

   d3d12_element_layout_create(device_handle(), &args, layout_handle(0));
   d3d12_element_layout_create(device_handle(), &args, layout_handle(1));
   CHECK(live_counts().element_layouts == 2);
   d3d12_element_layout_destroy(device_handle(), layout_handle(0));
   CHECK(live_counts().element_layouts == 1);
   d3d12_element_layout_destroy(device_handle(), layout_handle(1));
   CHECK(live_counts().element_layouts == 0);

   /* 未建成的对象（私有内存保持 0xcd）与空句柄：只写原因，不改计数。 */
   sink_reset();
   memset(layout_mem[0], 0xcd, sizeof(layout_mem[0]));
   d3d12_element_layout_destroy(device_handle(), layout_handle(0));
   CHECK(live_counts().element_layouts == 0);
   CHECK(sink_contains("has no created marker"));
   sink_reset();
   d3d12_element_layout_destroy(device_handle(), null_layout_handle());
   CHECK(sink_contains("the element layout handle is NULL"));
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   printf("counts: create two, destroy both, uncreated object and null handle\n");
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   case_ddi();
   case_object_one_element();
   case_translate_append();
   case_translate_two_slots();
   case_translate_instance_rates();
   case_translate_format();
   case_translate_zero_filled();
   case_translate_key_location();
   case_translate_board_draw_tri();
   case_translate_board_draw_sysval();
   case_translate_board_input_unused();
   case_translate_not_consumed();
   case_translate_vertex_pipe();
   case_translate_buffer_mask();
   case_translate_zero_binding();
   case_object_invalid();
   case_caps_limits();
   case_counts();
   d3d12_log_set_sink(NULL, NULL);
   printf("d3d12_element_layout_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
