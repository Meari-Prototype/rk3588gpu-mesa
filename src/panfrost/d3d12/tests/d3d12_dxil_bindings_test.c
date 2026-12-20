/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 翻译库的资源绑定映射到根签名的单测（meson test，套件 d3d12，名称
 * "D12-DXIL-LOWER (bindings)"）。
 *
 * 被测函数在 d3d12_dxil_bindings.h。用例与模块文档
 * rk3588gpu-win/docs/d3d12/shaders/resource-lowering/design.md 的"映射表"逐条对应：
 *   1. 一张表里七类范围（CBV、原始/结构化/类型化 SRV、原始/结构化/类型化
 *      UAV），另一类范围在空间 1：每种类别与种类的映射、堆内下标、表偏移所在
 *      的根常量字、描述符类型。寄存器取范围的起点、终点与终点之后。
 *   2. 根常量（空间 0 与 1）映射到推常量，offset_in_words 是第一个字；根
 *      CBV、根 SRV、根 UAV（空间 0 与 1）映射成缓冲设备地址，序号是第几个
 *      根描述符。根参数取非 ALL 的 ShaderVisibility，计算阶段仍按 ALL 匹配。
 *   3. 无界范围（NumDescriptors 与 OffsetInDescriptorsFromTableStart 都是
 *      APPEND，第二段的表内起点由第一个范围累加）与有界范围的上界；着色器里
 *      的无界数组（range_size 为 UINT32_MAX）只核对起点。
 *   4. 四类根参数各单独一个时的三段起点；三类交错声明时（表、根常量、CBV、
 *      表、UAV）的三段，与 d3d12_root_signature 的两个序号查询逐个对齐。
 *   5. 拒绝：纹理命中根描述符、可见性不符导致没有根参数覆盖（原因写出阶段与
 *      命中参数的可见性）、没有根参数覆盖、寄存器越过范围终点、着色器里的数组
 *      放不下有界范围、类别与种类不符。每个原因写出对象、字段与取值。
 *   6. 开发板实测的空根签名（1.2 版、0 个参数、0 个静态采样器、Flags=0、
 *      NodeMask=1）：任何资源都没有根参数覆盖。
 *   7. 描述符表里的 SRV 与 UAV 的辅助数组绑定（第 2 套 0 号）：偏移绑定在
 *      每一项上都填、类型是 SSBO、use_heap 为假、堆内偏移与根常量字为 0；UAV
 *      带计数器时计数器绑定也填、类型留 IDENTITY、use_heap 为真，堆内偏移与
 *      表偏移所在的根常量字与 buffer 绑定相同。DirectML 半精度加法的根签名
 *      形状（开发板实测：一张表、1 个范围、3 个描述符，加 b0 的 46 个根常量；
 *      范围类型 UAV、起点 u0 为推断，理由见第 13 项）下步长 2 字节的结构化 UAV
 *      同样核对。
 *      辅助数组每个下标 32 字节、翻译库的两个选项以 8 字节为单位，常数之间的
 *      关系在这里核对。带计数器的根描述符没有计数器槽，写原因拒绝。
 *   8. 阶段与可见性的匹配表：七个图形阶段 × 九种可见性取值（0～8）。可见性
 *      0（ALL）对所有阶段可见，其余可见性只对 DDI 可见性同为该值的阶段可见
 *      （顶点 1、外壳 2、域 3、几何 4、像素 5、放大 6、网格 7）；计算阶段不
 *      看可见性；没有对应可见性的阶段（UNKNOWN、射线追踪）只匹配 ALL。可见
 *      性 8 不是 DDI 的取值，建根签名在可见性核对处拒绝。
 *   9. 顶点可见与像素可见各有一个 b0 的根 CBV：各阶段命中自己的那一个，计算
 *      按声明次序命中第一个，两个都看不见的阶段按没有覆盖拒绝并写参数 0 的
 *      可见性。
 *  10. 纹理九种维度在表里的映射（第 0 套 0 号绑定的堆、IDENTITY、不填辅助
 *      数组）与在根描述符上的命中。反馈纹理的两种（FEEDBACK_TEXTURE_2D 与
 *      _2D_ARRAY）与同一寄存器上的 UAV 纹理得到逐个字段相同的映射，命中根
 *      UAV 时按纹理的原因拒绝。
 *  11. 表内采样器的堆内偏移与静态采样器的绑定号：静态采样器先于描述符表匹
 *      配（静态采样器与表内 SAMPLER 范围覆盖同一空间与寄存器时命中静态采
 *      样器），序号 0、1、2031 与可见性（顶点、像素、ALL），计算阶段不看可
 *      见性。
 *  12. 动态资源的堆项（空间、寄存器与范围大小三项都是 UINT32_MAX）：根签名带
 *      两个直接索引标志时 CBV、SRV 与 UAV 映射到第 0 套 0 号绑定的堆、采样器
 *      到第 1 套 0 号，堆内偏移 0、root_constant_index 为 UINT32_MAX，缓冲带
 *      偏移与计数器两项辅助绑定；缺标志与根签名为空拒绝，反馈纹理与其它纹理
 *      一样取堆里的第 0 套 0 号绑定，普通资源的映射与改动前相同。
 *  13. DirectML 半精度加法的根签名形状与半精度结构化缓冲。
 *  14. 局部根签名到翻译库调用的计划：七种参数组合（两个样例的局部根签名各一
 *      种、探针的三种、一张表首、两个根描述符、没有参数）的调用序列逐项核对，
 *      布局函数给出的每项起点、参数字节数、记录大小与步长与期望值逐个相同；
 *      表内范围的起点按 OffsetInDescriptorsFromTableStart，APPEND 接上一个范围
 *      之后；采样器与视图混表、表内没有范围、与全局根签名寄存器重叠（b、t、u、
 *      s 四类各一次，各写空间与寄存器）、计划数组放不下、局部与全局根签名为空
 *      各写原因拒绝。期望值见期望值文件的"local root arguments"一节。
 *
 * 根签名由用例用 C 结构建出（d3d12_root_signature_create），私有内存与句柄
 * 自备；日志走输出钩子，不写日志文件。
 */
// 文档：D12-DXIL-LOWER

#include "d3d12_dxil_bindings.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_root_signature.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 丢弃日志：根签名创建与销毁各写一行，本用例不核对日志。 */
static void
sink_discard(const char *line, void *user)
{
   (void)line;
   (void)user;
}

/* ---- 自备的私有内存与句柄 -------------------------------------------------- */

/* 静态采样器序号的用例建 2032 个静态采样器的根签名：采样器表一项 60 字节
 * （D3D12DDI_STATIC_SAMPLER_0100），加头部与参数表取 256 KiB。 */
#define PRIV_BYTES 262144

static union {
   unsigned char bytes[PRIV_BYTES + 64];
   void *p;
   long long ll;
   double d;
} priv;

static const struct d3d12_root_signature *
priv_rs(void)
{
   return (const struct d3d12_root_signature *)priv.bytes;
}

static D3D12DDI_HROOTSIGNATURE
make_root_signature(void)
{
   D3D12DDI_HROOTSIGNATURE hRootSignature;

   memset(&hRootSignature, 0, sizeof(hRootSignature));
   hRootSignature.pDrvPrivate = priv.bytes;
   return hRootSignature;
}

/* 根签名带静态采样器时建立要用设备编码并经后端表建集合：用假运行时的设备
 * （d3d12_fake_rt_test_device，装好的假后端表），可写映射在 main 里打开。 */
static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = d3d12_fake_rt_test_device();
   return hDevice;
}

/* 建一个根签名并返回对象指针。失败时记一行并返回 NULL。 */
static const struct d3d12_root_signature *
create_rs(const D3D12DDI_ROOT_SIGNATURE_0100 *desc, UINT version)
{
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;

   memset(&args, 0, sizeof(args));
   args.Version = (D3D12DDI_ROOT_SIGNATURE_VERSION)version;
   args.pRootSignature_1_2 = desc;
   args.NodeMask = 1;
   memset(priv.bytes, 0x5a, sizeof(priv.bytes));
   if (d3d12_root_signature_create(make_device(), &args,
                                   make_root_signature()) != S_OK) {
      fprintf(stderr, "FAIL: root signature create failed\n");
      fails++;
      return NULL;
   }
   return priv_rs();
}

static void
destroy_rs(void)
{
   d3d12_root_signature_destroy(make_device(), make_root_signature());
   CHECK(d3d12_root_signature_live_count() == 0);
}

/* 建一个预期失败的根签名：返回 E_INVALIDARG 时通过，不产出对象。 */
static void
create_rs_expect_fail(const D3D12DDI_ROOT_SIGNATURE_0100 *desc, UINT version)
{
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   HRESULT hr;

   memset(&args, 0, sizeof(args));
   args.Version = (D3D12DDI_ROOT_SIGNATURE_VERSION)version;
   args.pRootSignature_1_2 = desc;
   args.NodeMask = 1;
   memset(priv.bytes, 0x5a, sizeof(priv.bytes));
   hr = d3d12_root_signature_create(make_device(), &args,
                                    make_root_signature());
   if (hr != E_INVALIDARG) {
      fprintf(stderr,
              "FAIL create_rs_expect_fail: hr=0x%08lx, want E_INVALIDARG\n",
              (unsigned long)hr);
      fails++;
   }
}

/* ---- 输入的简写 ------------------------------------------------------------ */

/* 一项资源：阶段为计算，范围大小 1，对齐 16，无计数器。 */
static struct d3d12_dxil_binding_input
res(unsigned resource_class, unsigned kind, unsigned space, unsigned reg)
{
   struct d3d12_dxil_binding_input in;

   memset(&in, 0, sizeof(in));
   in.stage = DXIL_SPV_STAGE_COMPUTE;
   in.resource_class = (dxil_spv_resource_class)resource_class;
   in.kind = (dxil_spv_resource_kind)kind;
   in.register_space = space;
   in.register_index = reg;
   in.range_size = 1;
   in.alignment = 16;
   in.has_counter = 0;
   return in;
}

/* 按类别取输出的 buffer 绑定。 */
static const dxil_spv_vulkan_binding *
buffer_of(unsigned resource_class,
          const struct d3d12_dxil_binding_output *out)
{
   switch ((dxil_spv_resource_class)resource_class) {
   case DXIL_SPV_RESOURCE_CLASS_CBV:
      return &out->cbv.vulkan.uniform_binding;
   case DXIL_SPV_RESOURCE_CLASS_SRV:
      return &out->srv.buffer_binding;
   case DXIL_SPV_RESOURCE_CLASS_UAV:
      return &out->uav.buffer_binding;
   default:
      return NULL;
   }
}

/* 映射成功返回 1；失败写一行与原因，返回 0。 */
static int
map_ok(const char *name, const struct d3d12_root_signature *rs,
       struct d3d12_dxil_binding_input in,
       struct d3d12_dxil_binding_output *out)
{
   const char *reason = d3d12_dxil_bindings_map(rs, &in, out);

   if (reason != NULL) {
      fprintf(stderr, "FAIL %s: %s\n", name, reason);
      fails++;
      return 0;
   }
   CHECK(out->reason == NULL);
   return 1;
}

/* 映射失败、原因含 part 与可选的 part2 时返回 1。 */
static int
reject_ok(const char *name, const struct d3d12_root_signature *rs,
          const struct d3d12_dxil_binding_input *in, const char *part,
          const char *part2)
{
   struct d3d12_dxil_binding_output out;
   const char *reason = d3d12_dxil_bindings_map(rs, in, &out);

   if (reason == NULL) {
      fprintf(stderr, "FAIL %s: accepted, want reject with '%s'\n", name,
              part);
      fails++;
      return 0;
   }
   if (out.reason != reason || reason != out.reason_text) {
      fprintf(stderr, "FAIL %s: reason does not point at reason_text\n", name);
      fails++;
      return 0;
   }
   if (strstr(reason, part) == NULL ||
       (part2 != NULL && strstr(reason, part2) == NULL)) {
      fprintf(stderr, "FAIL %s: reason '%s', want '%s'\n", name, reason, part);
      fails++;
      return 0;
   }
   /* 拒绝时三类绑定都为零。 */
   CHECK(out.place == D3D12_DXIL_BINDING_PLACE_NONE);
   CHECK(out.cbv.push_constant == 0);
   CHECK(buffer_of(DXIL_SPV_RESOURCE_CLASS_SRV, &out)->bindless.use_heap == 0);
   return 1;
}

/* ---- 1. 一张表里的各类范围 ------------------------------------------------ */

/* 表内范围（声明次序，表内起点由 APPEND 累加）：
 *   0 CBV  b0 1 个       起点 0
 *   1 SRV  b0 2 个       起点 1
 *   2 SRV  b4 2 个       起点 3
 *   3 SRV  b8 2 个       起点 5
 *   4 UAV  u0 2 个       起点 7
 *   5 UAV  u4 2 个       起点 9
 *   6 UAV  u8 2 个       起点 11
 *   7 SRV  b12 空间 1    起点 13
 *   8 SAMPLER s0 2 个    起点 15
 * 静态采样器：空间 0 寄存器 5、空间 1 寄存器 0。根参数可见性取 PIXEL，核对
 * 计算阶段不看它。 */
static void
case_table_kinds(void)
{
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[9];
   D3D12DDI_ROOT_PARAMETER_0013 params[1];
   D3D12DDI_STATIC_SAMPLER_0100 samplers[2];
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   struct d3d12_dxil_binding_output out;
   struct d3d12_dxil_binding_input in;
   const struct d3d12_root_signature *rs;
   const dxil_spv_vulkan_binding *b;
   unsigned i;

   memset(ranges, 0, sizeof(ranges));
   ranges[0].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV;
   ranges[0].NumDescriptors = 1;
   ranges[0].BaseShaderRegister = 0;
   ranges[0].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   ranges[1].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   ranges[1].NumDescriptors = 2;
   ranges[1].BaseShaderRegister = 0;
   ranges[1].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   ranges[2].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   ranges[2].NumDescriptors = 2;
   ranges[2].BaseShaderRegister = 4;
   ranges[2].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   ranges[3].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   ranges[3].NumDescriptors = 2;
   ranges[3].BaseShaderRegister = 8;
   ranges[3].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   ranges[4].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV;
   ranges[4].NumDescriptors = 2;
   ranges[4].BaseShaderRegister = 0;
   ranges[4].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   ranges[5].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV;
   ranges[5].NumDescriptors = 2;
   ranges[5].BaseShaderRegister = 4;
   ranges[5].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   ranges[6].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV;
   ranges[6].NumDescriptors = 2;
   ranges[6].BaseShaderRegister = 8;
   ranges[6].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   ranges[7].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   ranges[7].NumDescriptors = 2;
   ranges[7].BaseShaderRegister = 12;
   ranges[7].RegisterSpace = 1;
   ranges[7].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   ranges[8].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER;
   ranges[8].NumDescriptors = 2;
   ranges[8].BaseShaderRegister = 0;
   ranges[8].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;

   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[0].DescriptorTable.NumDescriptorRanges = 9;
   params[0].DescriptorTable.pDescriptorRanges = ranges;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_PIXEL;

   /* 采样器参数按 DDI 头给常用的有效取值：建根签名时要经编码核对（MaxAniso-
    * tropy、寻址与比较函数不在头文件取值之内会在编码处拒绝）。 */
   memset(samplers, 0, sizeof(samplers));
   samplers[0].Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR;
   samplers[0].AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   samplers[0].AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   samplers[0].AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   samplers[0].MaxAnisotropy = 1;
   samplers[0].ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER;
   samplers[0].ShaderRegister = 5;
   samplers[0].RegisterSpace = 0;
   samplers[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   samplers[1].Filter = D3D12DDI_FILTER_MIN_MAG_MIP_POINT;
   samplers[1].AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   samplers[1].AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   samplers[1].AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   samplers[1].MaxAnisotropy = 1;
   samplers[1].ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER;
   samplers[1].ShaderRegister = 0;
   samplers[1].RegisterSpace = 1;
   samplers[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 1;
   desc.pRootParameters = params;
   desc.NumStaticSamplers = 2;
   desc.pStaticSamplers = samplers;

   rs = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
   if (rs == NULL)
      return;

   /* CBV：堆里的 UBO，表内起点 0。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_CBV, DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER,
            0, 0);
   if (map_ok("table cbv", rs, in, &out)) {
      b = &out.cbv.vulkan.uniform_binding;

      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_TABLE);
      CHECK(out.root_parameter == 0);
      CHECK(out.range == 0);
      CHECK(b->set == 0 && b->binding == 0);
      CHECK(b->bindless.use_heap == DXIL_SPV_TRUE);
      CHECK(b->root_constant_index == 0);
      CHECK(b->bindless.heap_root_offset == 0);
      CHECK(b->descriptor_type == DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_UBO);
   }

   /* 原始 SRV：范围的起点与终点。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            0);
   if (map_ok("table raw srv start", rs, in, &out)) {
      b = &out.srv.buffer_binding;
      CHECK(out.range == 1);
      CHECK(b->bindless.use_heap == DXIL_SPV_TRUE);
      CHECK(b->bindless.heap_root_offset == 1);
      CHECK(b->descriptor_type == DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO);
      CHECK(out.srv.offset_binding.set == D3D12_DXIL_BINDING_AUX_SET);
      CHECK(out.srv.offset_binding.binding == D3D12_DXIL_BINDING_AUX_BINDING);
      /* 偏移数组是普通 SSBO：不在堆里，堆内偏移与根常量字为 0。 */
      CHECK(out.srv.offset_binding.bindless.use_heap == DXIL_SPV_FALSE);
      CHECK(out.srv.offset_binding.bindless.heap_root_offset == 0);
      CHECK(out.srv.offset_binding.root_constant_index == 0);
      CHECK(out.srv.offset_binding.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO);
   }
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            1);
   if (map_ok("table raw srv end", rs, in, &out)) {
      CHECK(out.range == 1);
      CHECK(out.srv.buffer_binding.bindless.heap_root_offset == 2);
   }

   /* 终点之后：写寄存器、范围的起点与个数。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            2);
   reject_ok("table raw srv past end", rs, &in, "past the end",
             "base=0, count=2");
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV,
            DXIL_SPV_RESOURCE_KIND_STRUCTURED_BUFFER, 0, 3);
   reject_ok("table structured srv past end", rs, &in, "past the end",
             "class=SRV, kind=12 (STRUCTURED_BUFFER)");

   /* 结构化与类型化 SRV。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV,
            DXIL_SPV_RESOURCE_KIND_STRUCTURED_BUFFER, 0, 4);
   if (map_ok("table structured srv", rs, in, &out)) {
      CHECK(out.range == 2);
      CHECK(out.srv.buffer_binding.bindless.heap_root_offset == 3);
      CHECK(out.srv.buffer_binding.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO);
   }
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_TYPED_BUFFER,
            0, 8);
   if (map_ok("table typed srv", rs, in, &out)) {
      CHECK(out.range == 3);
      CHECK(out.srv.buffer_binding.bindless.heap_root_offset == 5);
      CHECK(out.srv.buffer_binding.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_TEXEL_BUFFER);
   }
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_TBUFFER, 0, 9);
   if (map_ok("table tbuffer srv", rs, in, &out)) {
      CHECK(out.srv.buffer_binding.bindless.heap_root_offset == 6);
      CHECK(out.srv.buffer_binding.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_TEXEL_BUFFER);
   }

   /* UAV：三类。带计数器的 UAV 把标志带回，辅助数组的偏移与计数器绑定都
    * 指向第 2 套 0 号，堆内偏移与 buffer 绑定相同。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_UAV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            0);
   if (map_ok("table raw uav", rs, in, &out)) {
      CHECK(out.range == 4);
      CHECK(out.uav.buffer_binding.bindless.heap_root_offset == 7);
      CHECK(out.uav.buffer_binding.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO);
      CHECK(out.uav.offset_binding.set == D3D12_DXIL_BINDING_AUX_SET);
      CHECK(out.uav.offset_binding.binding == D3D12_DXIL_BINDING_AUX_BINDING);
      CHECK(out.uav.offset_binding.bindless.use_heap == DXIL_SPV_FALSE);
      CHECK(out.uav.offset_binding.bindless.heap_root_offset == 0);
      /* 不带计数器：计数器绑定保持清零。 */
      CHECK(out.uav.counter_binding.set == 0);
      CHECK(out.uav.counter_binding.bindless.use_heap == 0);
   }
   in = res(DXIL_SPV_RESOURCE_CLASS_UAV,
            DXIL_SPV_RESOURCE_KIND_STRUCTURED_BUFFER, 0, 5);
   if (map_ok("table structured uav", rs, in, &out)) {
      CHECK(out.range == 5);
      CHECK(out.uav.buffer_binding.bindless.heap_root_offset == 10);
      CHECK(out.uav.buffer_binding.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO);
   }
   in = res(DXIL_SPV_RESOURCE_CLASS_UAV, DXIL_SPV_RESOURCE_KIND_TYPED_BUFFER,
            0, 8);
   in.has_counter = 1;
   if (map_ok("table typed uav with counter", rs, in, &out)) {
      b = &out.uav.buffer_binding;
      CHECK(out.range == 6);
      CHECK(b->bindless.heap_root_offset == 11);
      CHECK(b->descriptor_type == DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_TEXEL_BUFFER);
      CHECK(out.has_counter == 1);
      CHECK(out.uav.counter_binding.set == D3D12_DXIL_BINDING_AUX_SET);
      CHECK(out.uav.counter_binding.binding == D3D12_DXIL_BINDING_AUX_BINDING);
      CHECK(out.uav.counter_binding.bindless.use_heap == DXIL_SPV_TRUE);
      CHECK(out.uav.counter_binding.bindless.heap_root_offset == 11);
      CHECK(out.uav.counter_binding.root_constant_index ==
            out.uav.buffer_binding.root_constant_index);
      /* 计数器那一段存 64 位地址：类型留 IDENTITY，翻译库按物理地址读。 */
      CHECK(out.uav.counter_binding.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY);
      CHECK(out.uav.offset_binding.set == D3D12_DXIL_BINDING_AUX_SET);
      CHECK(out.uav.offset_binding.binding == D3D12_DXIL_BINDING_AUX_BINDING);
      CHECK(out.uav.offset_binding.bindless.use_heap == DXIL_SPV_FALSE);
      CHECK(out.uav.offset_binding.bindless.heap_root_offset == 0);
      CHECK(out.uav.offset_binding.root_constant_index == 0);
      CHECK(out.uav.offset_binding.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO);
   }

   /* 空间 1 的范围：起点与终点。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 1,
            12);
   if (map_ok("table space1 srv", rs, in, &out)) {
      CHECK(out.range == 7);
      CHECK(out.srv.buffer_binding.bindless.heap_root_offset == 13);
      CHECK(out.srv.buffer_binding.root_constant_index == 0);
   }
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 1,
            13);
   if (map_ok("table space1 srv end", rs, in, &out))
      CHECK(out.srv.buffer_binding.bindless.heap_root_offset == 14);

   /* 空间不对、寄存器不在任何范围：没有根参数覆盖。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 2,
            0);
   reject_ok("table no coverage", rs, &in, "no root parameter covers it",
             "class=SRV, kind=11 (RAW_BUFFER), space=2, register=0");
   /* 同一空间里离所有起点都很远的寄存器：按第一个起点不高于它的范围写
    * 越过终点。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            20);
   reject_ok("table far register", rs, &in, "past the end", "register=20");
   in = res(DXIL_SPV_RESOURCE_CLASS_UAV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 1,
            0);
   in.has_counter = 1;
   reject_ok("table no coverage with counter", rs, &in,
             "no root parameter covers it", "has_counter=1");

   /* 纹理的九种维度在表里映射成功：第 0 套 0 号绑定的堆、类型 IDENTITY，不填
    * 辅助数组的绑定。 */
   {
      static const unsigned textures[] = {
         DXIL_SPV_RESOURCE_KIND_TEXTURE_1D,
         DXIL_SPV_RESOURCE_KIND_TEXTURE_2D,
         DXIL_SPV_RESOURCE_KIND_TEXTURE_2DMS,
         DXIL_SPV_RESOURCE_KIND_TEXTURE_3D,
         DXIL_SPV_RESOURCE_KIND_TEXTURE_CUBE,
         DXIL_SPV_RESOURCE_KIND_TEXTURE_1D_ARRAY,
         DXIL_SPV_RESOURCE_KIND_TEXTURE_2D_ARRAY,
         DXIL_SPV_RESOURCE_KIND_TEXTURE_2D_MS_ARRAY,
         DXIL_SPV_RESOURCE_KIND_TEXTURE_CUBE_ARRAY,
      };

      for (i = 0; i < sizeof(textures) / sizeof(textures[0]); i++) {
         char name[48];

         snprintf(name, sizeof(name), "texture kind %u", textures[i]);
         in = res(DXIL_SPV_RESOURCE_CLASS_SRV, textures[i], 0, 0);
         if (map_ok(name, rs, in, &out)) {
            b = &out.srv.buffer_binding;
            CHECK(out.place == D3D12_DXIL_BINDING_PLACE_TABLE);
            CHECK(b->set == D3D12_BIND_SET_CBV_SRV_UAV && b->binding == 0);
            CHECK(b->bindless.use_heap == DXIL_SPV_TRUE);
            CHECK(b->bindless.heap_root_offset == 1);
            CHECK(b->root_constant_index == 0);
            CHECK(b->descriptor_type ==
                  DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY);
            /* 纹理不填辅助数组：偏移绑定保持清零。 */
            CHECK(out.srv.offset_binding.set == 0);
         }
      }
      /* 表内起点之后的寄存器：偏移跟着寄存器走。 */
      in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_TEXTURE_2D,
               0, 1);
      if (map_ok("texture register 1", rs, in, &out))
         CHECK(out.srv.buffer_binding.bindless.heap_root_offset == 2);
      /* 像素阶段同样映射（表参数可见性 ALL）。 */
      in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_TEXTURE_2D,
               0, 0);
      in.stage = DXIL_SPV_STAGE_PIXEL;
      if (map_ok("texture pixel stage", rs, in, &out))
         CHECK(out.srv.buffer_binding.bindless.heap_root_offset == 1);
   }
   /* 反馈纹理的两种与同一寄存器上的 UAV 纹理走同一条路：第 0 套 0 号绑定的
    * 堆、堆内偏移随寄存器走、类型 IDENTITY、不填辅助数组的绑定。两者逐个字段
    * 相同。 */
   {
      static const struct {
         unsigned feedback_kind;
         unsigned texture_kind;
         unsigned reg;
         unsigned heap_offset;
      } pairs[] = {
         { DXIL_SPV_RESOURCE_KIND_FEEDBACK_TEXTURE_2D,
           DXIL_SPV_RESOURCE_KIND_TEXTURE_2D, 1, 8 },
         { DXIL_SPV_RESOURCE_KIND_FEEDBACK_TEXTURE_2D_ARRAY,
           DXIL_SPV_RESOURCE_KIND_TEXTURE_2D_ARRAY, 0, 7 },
      };
      unsigned p;

      for (p = 0; p < sizeof(pairs) / sizeof(pairs[0]); p++) {
         struct d3d12_dxil_binding_output fb_out;
         struct d3d12_dxil_binding_output tex_out;
         const dxil_spv_vulkan_binding *fb;
         const dxil_spv_vulkan_binding *tx;
         char name[64];

         snprintf(name, sizeof(name), "feedback texture kind %u",
                  pairs[p].feedback_kind);
         in = res(DXIL_SPV_RESOURCE_CLASS_UAV, pairs[p].feedback_kind, 0,
                  pairs[p].reg);
         if (!map_ok(name, rs, in, &fb_out))
            continue;
         fb = &fb_out.uav.buffer_binding;
         CHECK(fb_out.place == D3D12_DXIL_BINDING_PLACE_TABLE);
         CHECK(fb_out.root_parameter == 0);
         CHECK(fb_out.range == 4);
         CHECK(fb->set == D3D12_BIND_SET_CBV_SRV_UAV && fb->binding == 0);
         CHECK(fb->bindless.use_heap == DXIL_SPV_TRUE);
         CHECK(fb->bindless.heap_root_offset == pairs[p].heap_offset);
         CHECK(fb->root_constant_index == 0);
         CHECK(fb->descriptor_type ==
               DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY);
         CHECK(fb_out.uav.offset_binding.set == 0);
         CHECK(fb_out.uav.counter_binding.bindless.use_heap == 0);

         snprintf(name, sizeof(name), "UAV texture at feedback register %u",
                  pairs[p].reg);
         in = res(DXIL_SPV_RESOURCE_CLASS_UAV, pairs[p].texture_kind, 0,
                  pairs[p].reg);
         if (!map_ok(name, rs, in, &tex_out))
            continue;
         tx = &tex_out.uav.buffer_binding;
         CHECK(tex_out.place == fb_out.place);
         CHECK(tex_out.root_parameter == fb_out.root_parameter);
         CHECK(tex_out.range == fb_out.range);
         CHECK(tx->set == fb->set && tx->binding == fb->binding);
         CHECK(tx->bindless.use_heap == fb->bindless.use_heap);
         CHECK(tx->bindless.heap_root_offset == fb->bindless.heap_root_offset);
         CHECK(tx->root_constant_index == fb->root_constant_index);
         CHECK(tx->descriptor_type == fb->descriptor_type);
         CHECK(tex_out.uav.offset_binding.set == 0);
         CHECK(tex_out.uav.counter_binding.bindless.use_heap == 0);
      }
   }
   /* UAV 的纹理种类同样映射进堆。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_UAV, DXIL_SPV_RESOURCE_KIND_TEXTURE_2D, 0,
            0);
   if (map_ok("uav texture", rs, in, &out)) {
      CHECK(out.range == 4);
      CHECK(out.uav.buffer_binding.bindless.heap_root_offset == 7);
      CHECK(out.uav.buffer_binding.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY);
      CHECK(out.uav.offset_binding.set == 0);
      CHECK(out.uav.counter_binding.bindless.use_heap == 0);
   }

   /* 表内采样器：第 1 套 0 号绑定的堆，堆内偏移与缓冲同一公式。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            0);
   if (map_ok("dynamic sampler", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_TABLE);
      CHECK(out.sampler.set == D3D12_BIND_SET_SAMPLER);
      CHECK(out.sampler.binding == 0);
      CHECK(out.sampler.bindless.use_heap == DXIL_SPV_TRUE);
      CHECK(out.sampler.root_constant_index == 0);
      CHECK(out.sampler.bindless.heap_root_offset == 15);
      CHECK(out.sampler.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY);
   }
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            1);
   if (map_ok("dynamic sampler register 1", rs, in, &out))
      CHECK(out.sampler.bindless.heap_root_offset == 16);
   /* 表内采样器的终点之后。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            2);
   reject_ok("dynamic sampler past end", rs, &in, "past the end",
             "the SAMPLER range in parameter[0] range[8], base=0, count=2");
   /* 静态采样器：映射到第 3 套，绑定号是根签名里的序号。与表内范围重叠时的
    * 先后次序在用例 10 核对。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            5);
   if (map_ok("static sampler space 0", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_STATIC_SAMPLER);
      CHECK(out.sampler.set == D3D12_BIND_SET_STATIC_SAMPLERS);
      CHECK(out.sampler.binding == 0);
      CHECK(out.sampler.bindless.use_heap == DXIL_SPV_FALSE);
      CHECK(out.sampler.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY);
   }
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 1,
            0);
   if (map_ok("static sampler space 1", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_STATIC_SAMPLER);
      CHECK(out.sampler.binding == 1);
      CHECK(out.sampler.bindless.use_heap == DXIL_SPV_FALSE);
   }

   destroy_rs();
}

/* ---- 2. 根常量与根描述符 --------------------------------------------------- */

/* 根参数：根常量 b0 空间 0（4 个字）、根常量 b0 空间 1（4 个字）、根 CBV b1、
 * 根 SRV t0、根 UAV u0、根 UAV 空间 1 的 u2。可见性取 PIXEL 与 VERTEX，计算
 * 阶段仍按 ALL 匹配。根 UAV u0 分别按带计数器（拒绝）与不带计数器（地址）
 * 各映射一次。 */
static void
case_root_parameters(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[6];
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   struct d3d12_dxil_binding_output out;
   struct d3d12_dxil_binding_input in;
   struct d3d12_root_signature_layout layout;
   const struct d3d12_root_signature *rs;
   UINT ordinal = 9;
   UINT word = 9;

   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[0].Constants.ShaderRegister = 0;
   params[0].Constants.RegisterSpace = 0;
   params[0].Constants.Num32BitValues = 4;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_PIXEL;
   params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[1].Constants.ShaderRegister = 0;
   params[1].Constants.RegisterSpace = 1;
   params[1].Constants.Num32BitValues = 4;
   params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_VERTEX;
   params[2].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   params[2].Descriptor.ShaderRegister = 1;
   params[2].Descriptor.RegisterSpace = 0;
   params[2].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_PIXEL;
   params[3].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_SRV;
   params[3].Descriptor.ShaderRegister = 0;
   params[3].Descriptor.RegisterSpace = 0;
   params[3].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[4].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   params[4].Descriptor.ShaderRegister = 0;
   params[4].Descriptor.RegisterSpace = 0;
   params[4].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_PIXEL;
   params[5].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   params[5].Descriptor.ShaderRegister = 2;
   params[5].Descriptor.RegisterSpace = 1;
   params[5].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_PIXEL;

   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 6;
   desc.pRootParameters = params;

   rs = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
   if (rs == NULL)
      return;
   d3d12_root_signature_get_layout(rs, &layout);
   CHECK(layout.push_constant_dwords == 16);

   /* 根常量：offset_in_words 是第一个字，与根签名的查询一致。 */
   CHECK(d3d12_root_signature_root_constant_word(rs, 0, &word));
   CHECK(word == 0);
   in = res(DXIL_SPV_RESOURCE_CLASS_CBV, DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER,
            0, 0);
   if (map_ok("root constants space 0", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_ROOT_CONSTANTS);
      CHECK(out.root_parameter == 0);
      CHECK(out.cbv.push_constant == DXIL_SPV_TRUE);
      CHECK(out.cbv.vulkan.push_constant.offset_in_words == 0);
   }
   CHECK(d3d12_root_signature_root_constant_word(rs, 1, &word));
   CHECK(word == 4);
   in = res(DXIL_SPV_RESOURCE_CLASS_CBV, DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER,
            1, 0);
   if (map_ok("root constants space 1", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_ROOT_CONSTANTS);
      CHECK(out.root_parameter == 1);
      CHECK(out.cbv.push_constant == DXIL_SPV_TRUE);
      CHECK(out.cbv.vulkan.push_constant.offset_in_words == 4);
   }
   /* 根常量只在它的寄存器上：b2 没有覆盖。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_CBV, DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER,
            0, 2);
   reject_ok("root constants register past block", rs, &in,
             "no root parameter covers it", "register=2");

   /* 根描述符：缓冲设备地址，序号是第几个根描述符。 */
   CHECK(d3d12_root_signature_root_descriptor_index(rs, 2, &ordinal));
   CHECK(ordinal == 0);
   in = res(DXIL_SPV_RESOURCE_CLASS_CBV, DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER,
            0, 1);
   if (map_ok("root cbv", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_ROOT_DESCRIPTOR);
      CHECK(out.root_parameter == 2);
      CHECK(out.cbv.push_constant == 0);
      CHECK(out.cbv.vulkan.uniform_binding.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_BUFFER_DEVICE_ADDRESS);
      CHECK(out.cbv.vulkan.uniform_binding.root_constant_index == 0);
      CHECK(out.cbv.vulkan.uniform_binding.bindless.use_heap == 0);
   }
   CHECK(d3d12_root_signature_root_descriptor_index(rs, 3, &ordinal));
   CHECK(ordinal == 1);
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            0);
   if (map_ok("root srv", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_ROOT_DESCRIPTOR);
      CHECK(out.root_parameter == 3);
      CHECK(out.srv.buffer_binding.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_BUFFER_DEVICE_ADDRESS);
      CHECK(out.srv.buffer_binding.root_constant_index == 1);
   }
   CHECK(d3d12_root_signature_root_descriptor_index(rs, 4, &ordinal));
   CHECK(ordinal == 2);
   /* 根描述符只有一份缓冲地址，没有计数器槽：带计数器的根 UAV 写原因拒绝。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_UAV,
            DXIL_SPV_RESOURCE_KIND_STRUCTURED_BUFFER, 0, 0);
   in.has_counter = 1;
   reject_ok("root uav with counter", rs, &in, "has no counter slot",
             "class=UAV, kind=12 (STRUCTURED_BUFFER), space=0, register=0");
   /* 不带计数器的根 UAV：缓冲设备地址。 */
   in.has_counter = 0;
   if (map_ok("root uav", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_ROOT_DESCRIPTOR);
      CHECK(out.root_parameter == 4);
      CHECK(out.uav.buffer_binding.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_BUFFER_DEVICE_ADDRESS);
      CHECK(out.uav.buffer_binding.root_constant_index == 2);
      CHECK(out.has_counter == 0);
      CHECK(out.uav.counter_binding.bindless.use_heap == 0);
   }
   CHECK(d3d12_root_signature_root_descriptor_index(rs, 5, &ordinal));
   CHECK(ordinal == 3);
   in = res(DXIL_SPV_RESOURCE_CLASS_UAV, DXIL_SPV_RESOURCE_KIND_TYPED_BUFFER, 1,
            2);
   if (map_ok("root uav space 1", rs, in, &out)) {
      CHECK(out.root_parameter == 5);
      CHECK(out.uav.buffer_binding.root_constant_index == 3);
   }
   /* 根描述符的寄存器不匹配时没有覆盖。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            1);
   reject_ok("root srv register mismatch", rs, &in,
             "no root parameter covers it", "class=SRV");

   destroy_rs();
}

/* ---- 3. 无界范围与一张表里的两个范围 -------------------------------------- */

/* 范围：SRV b0 4 个（表内起点 0）、UAV u0 无界（起点由 APPEND 累加为 4）。 */
static void
case_unbounded(void)
{
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[2];
   D3D12DDI_ROOT_PARAMETER_0013 params[1];
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   struct d3d12_dxil_binding_output out;
   struct d3d12_dxil_binding_input in;
   const struct d3d12_root_signature *rs;
   const struct d3d12_rsig_range *range;

   memset(ranges, 0, sizeof(ranges));
   ranges[0].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   ranges[0].NumDescriptors = 4;
   ranges[0].BaseShaderRegister = 0;
   ranges[0].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   ranges[1].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV;
   ranges[1].NumDescriptors = D3D12_RSIG_APPEND;
   ranges[1].BaseShaderRegister = 0;
   ranges[1].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;

   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[0].DescriptorTable.NumDescriptorRanges = 2;
   params[0].DescriptorTable.pDescriptorRanges = ranges;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 1;
   desc.pRootParameters = params;

   rs = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
   if (rs == NULL)
      return;

   /* 第二个范围的表内起点是第一个范围的个数（APPEND）。 */
   range = d3d12_root_signature_parameter_range(rs, 0, 1);
   CHECK(range != NULL && range->table_offset == 4);
   CHECK(range != NULL && range->num_descriptors == D3D12_RSIG_APPEND);

   /* 有界范围：起点、终点。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            0);
   if (map_ok("bounded start", rs, in, &out))
      CHECK(out.srv.buffer_binding.bindless.heap_root_offset == 0);
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV,
            DXIL_SPV_RESOURCE_KIND_STRUCTURED_BUFFER, 0, 3);
   if (map_ok("bounded end", rs, in, &out))
      CHECK(out.srv.buffer_binding.bindless.heap_root_offset == 3);

   /* 终点之后。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            4);
   reject_ok("bounded past end", rs, &in, "past the end",
             "base=0, count=4, table offset=0");

   /* 着色器里的数组放不进范围：起点 2 还剩 2 个，数组 3 个。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            2);
   in.range_size = 3;
   reject_ok("bounded array too large", rs, &in, "range_size=3 does not fit",
             "base=0, count=4, 2 descriptors left");
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            2);
   in.range_size = 2;
   if (map_ok("bounded array fits", rs, in, &out))
      CHECK(out.srv.buffer_binding.bindless.heap_root_offset == 2);

   /* 无界数组（range_size 为 UINT32_MAX）只核对起点。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            3);
   in.range_size = D3D12_DXIL_BINDING_RANGE_UNBOUNDED;
   if (map_ok("unbounded array at end", rs, in, &out))
      CHECK(out.srv.buffer_binding.bindless.heap_root_offset == 3);

   /* 无界范围：起点与远离终点的一个寄存器。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_UAV,
            DXIL_SPV_RESOURCE_KIND_STRUCTURED_BUFFER, 0, 0);
   if (map_ok("unbounded uav start", rs, in, &out)) {
      CHECK(out.range == 1);
      CHECK(out.uav.buffer_binding.bindless.heap_root_offset == 4);
   }
   in = res(DXIL_SPV_RESOURCE_CLASS_UAV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            1000);
   if (map_ok("unbounded uav far", rs, in, &out)) {
      CHECK(out.uav.buffer_binding.bindless.heap_root_offset == 1004);
      CHECK(out.uav.buffer_binding.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO);
   }
   in = res(DXIL_SPV_RESOURCE_CLASS_UAV, DXIL_SPV_RESOURCE_KIND_TYPED_BUFFER,
            0, 0);
   in.range_size = 4;
   if (map_ok("unbounded uav typed array", rs, in, &out)) {
      CHECK(out.uav.buffer_binding.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_TEXEL_BUFFER);
   }

   destroy_rs();
}

/* ---- 4. 四类参数各单独一个与三类交错声明 ---------------------------------- */

static void
check_single_table(void)
{
   D3D12DDI_DESCRIPTOR_RANGE_0013 range;
   D3D12DDI_ROOT_PARAMETER_0013 param;
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   struct d3d12_dxil_binding_output out;
   struct d3d12_dxil_binding_input in;
   const struct d3d12_root_signature *rs;

   memset(&range, 0, sizeof(range));
   range.RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   range.NumDescriptors = 2;
   range.BaseShaderRegister = 0;
   range.OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   memset(&param, 0, sizeof(param));
   param.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   param.DescriptorTable.NumDescriptorRanges = 1;
   param.DescriptorTable.pDescriptorRanges = &range;
   param.ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 1;
   desc.pRootParameters = &param;

   rs = create_rs(&desc, D3D12_RSIG_VERSION_1_1);
   if (rs == NULL)
      return;
   /* 只有一张表：表偏移所在的根常量字为 0。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            1);
   if (map_ok("single table", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_TABLE);
      CHECK(out.srv.buffer_binding.root_constant_index == 0);
      CHECK(out.srv.buffer_binding.bindless.heap_root_offset == 1);
   }
   destroy_rs();
}

static void
check_single_constants(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 param;
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   struct d3d12_dxil_binding_output out;
   struct d3d12_dxil_binding_input in;
   const struct d3d12_root_signature *rs;

   memset(&param, 0, sizeof(param));
   param.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   param.Constants.ShaderRegister = 0;
   param.Constants.Num32BitValues = 3;
   param.ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 1;
   desc.pRootParameters = &param;

   rs = create_rs(&desc, D3D12_RSIG_VERSION_1_1);
   if (rs == NULL)
      return;
   in = res(DXIL_SPV_RESOURCE_CLASS_CBV, DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER,
            0, 0);
   if (map_ok("single constants", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_ROOT_CONSTANTS);
      CHECK(out.cbv.push_constant == DXIL_SPV_TRUE);
      CHECK(out.cbv.vulkan.push_constant.offset_in_words == 0);
   }
   destroy_rs();
}

static void
check_single_root(unsigned resource_class, unsigned kind, const char *name)
{
   D3D12DDI_ROOT_PARAMETER_0013 param;
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   struct d3d12_dxil_binding_output out;
   struct d3d12_dxil_binding_input in;
   const struct d3d12_root_signature *rs;
   const dxil_spv_vulkan_binding *b;

   memset(&param, 0, sizeof(param));
   param.ParameterType = (D3D12DDI_ROOT_PARAMETER_TYPE)
      d3d12_dxil_bindings_root_descriptor_type(resource_class);
   param.Descriptor.ShaderRegister = 0;
   param.ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 1;
   desc.pRootParameters = &param;

   rs = create_rs(&desc, D3D12_RSIG_VERSION_1_1);
   if (rs == NULL)
      return;
   in = res(resource_class, kind, 0, 0);
   if (map_ok(name, rs, in, &out)) {
      b = buffer_of(resource_class, &out);
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_ROOT_DESCRIPTOR);
      CHECK(b != NULL &&
            b->descriptor_type ==
               DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_BUFFER_DEVICE_ADDRESS);
      CHECK(b != NULL && b->root_constant_index == 0);
   }
   destroy_rs();
}

static void
case_singles_and_interleaved(void)
{
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[2];
   D3D12DDI_ROOT_PARAMETER_0013 params[5];
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   struct d3d12_root_signature_layout layout;
   struct d3d12_dxil_binding_output out;
   struct d3d12_dxil_binding_input in;
   const struct d3d12_root_signature *rs;
   UINT ordinal = 9;
   UINT word = 9;

   /* 四类参数各单独一个：表、根常量、根 CBV、根 SRV、根 UAV 各建一次。 */
   check_single_table();
   check_single_constants();
   check_single_root(DXIL_SPV_RESOURCE_CLASS_CBV,
                     DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER, "single root cbv");
   check_single_root(DXIL_SPV_RESOURCE_CLASS_SRV,
                     DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, "single root srv");
   check_single_root(DXIL_SPV_RESOURCE_CLASS_UAV,
                     DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, "single root uav");

   /* 三类交错声明（与根签名单测 case_segments 的签名相同）：
    * 表（CBV b5）、根常量 b0 3 个字、根 CBV b6、表（UAV u1）、根 UAV u2。
    * 三段：根描述符 0 与 2（序号 0、1），根常量段从 4 起（字序号 0），
    * 描述符表段从 7 起（两张表的字序号 3 与 4），合计 9 个双字。 */
   memset(ranges, 0, sizeof(ranges));
   ranges[0].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV;
   ranges[0].NumDescriptors = 1;
   ranges[0].BaseShaderRegister = 5;
   ranges[0].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   ranges[1].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV;
   ranges[1].NumDescriptors = 1;
   ranges[1].BaseShaderRegister = 1;
   ranges[1].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;

   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[0].DescriptorTable.NumDescriptorRanges = 1;
   params[0].DescriptorTable.pDescriptorRanges = &ranges[0];
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[1].Constants.Num32BitValues = 3;
   params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[2].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   params[2].Descriptor.ShaderRegister = 6;
   params[2].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[3].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[3].DescriptorTable.NumDescriptorRanges = 1;
   params[3].DescriptorTable.pDescriptorRanges = &ranges[1];
   params[3].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[4].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   params[4].Descriptor.ShaderRegister = 2;
   params[4].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 5;
   desc.pRootParameters = params;

   rs = create_rs(&desc, D3D12_RSIG_VERSION_1_1);
   if (rs == NULL)
      return;
   d3d12_root_signature_get_layout(rs, &layout);
   CHECK(layout.push_constant_dwords == 9);

   /* 三段与根签名的两个序号查询逐个对齐。 */
   CHECK(d3d12_root_signature_root_descriptor_index(rs, 2, &ordinal));
   CHECK(ordinal == 0);
   CHECK(d3d12_root_signature_root_descriptor_index(rs, 4, &ordinal));
   CHECK(ordinal == 1);
   CHECK(d3d12_root_signature_root_constant_word(rs, 1, &word));
   CHECK(word == 0);
   CHECK(d3d12_root_signature_root_constant_word(rs, 0, &word));
   CHECK(word == 3);
   CHECK(d3d12_root_signature_root_constant_word(rs, 3, &word));
   CHECK(word == 4);

   in = res(DXIL_SPV_RESOURCE_CLASS_CBV, DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER,
            0, 6);
   if (map_ok("interleaved root cbv", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_ROOT_DESCRIPTOR);
      CHECK(out.root_parameter == 2);
      CHECK(out.cbv.vulkan.uniform_binding.root_constant_index == 0);
   }
   in = res(DXIL_SPV_RESOURCE_CLASS_CBV, DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER,
            0, 0);
   if (map_ok("interleaved root constants", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_ROOT_CONSTANTS);
      CHECK(out.cbv.vulkan.push_constant.offset_in_words == 0);
   }
   in = res(DXIL_SPV_RESOURCE_CLASS_CBV, DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER,
            0, 5);
   if (map_ok("interleaved table cbv", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_TABLE);
      CHECK(out.root_parameter == 0);
      CHECK(out.cbv.vulkan.uniform_binding.root_constant_index == 3);
      CHECK(out.cbv.vulkan.uniform_binding.bindless.heap_root_offset == 0);
   }
   in = res(DXIL_SPV_RESOURCE_CLASS_UAV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            1);
   if (map_ok("interleaved table uav", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_TABLE);
      CHECK(out.root_parameter == 3);
      CHECK(out.uav.buffer_binding.root_constant_index == 4);
      CHECK(out.uav.buffer_binding.bindless.heap_root_offset == 0);
   }
   in = res(DXIL_SPV_RESOURCE_CLASS_UAV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            2);
   if (map_ok("interleaved root uav", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_ROOT_DESCRIPTOR);
      CHECK(out.root_parameter == 4);
      CHECK(out.uav.buffer_binding.root_constant_index == 1);
   }

   destroy_rs();
}

/* ---- 5. 辅助数组的字节位置与单位 ------------------------------------------ */

/* 辅助数组每个下标 32 字节，四段各一对 32 位字：0～7 是原始缓冲的偏移与大小、
 * 8～15 类型化缓冲的元素偏移与个数、16～23 计数器的 64 位地址、24～31 保留。
 * 翻译库的两个选项以 8 字节为单位，d3d12_shader_dxil.c 把下面的字节位置除以
 * 这个单位得到选项的取值：偏移数组的 stride 4、typed_offset 1，计数器地址的
 * element_stride 4、element_offset 2。这里核对换算出来的五个取值。 */
static void
case_aux_layout(void)
{
   CHECK(D3D12_DXIL_BINDING_AUX_SET == 2);
   CHECK(D3D12_DXIL_BINDING_AUX_BINDING == 0);
   CHECK(D3D12_DXIL_BINDING_AUX_UNIT_BYTES == 8);
   CHECK(D3D12_DXIL_BINDING_AUX_SLOT_BYTES == 32);
   CHECK(D3D12_DXIL_BINDING_AUX_SLOT_BYTES %
            D3D12_DXIL_BINDING_AUX_UNIT_BYTES == 0);
   /* 四段依次相接：0～7、8～15、16～23、24～31。 */
   CHECK(D3D12_DXIL_BINDING_AUX_RAW_OFFSET == 0);
   CHECK(D3D12_DXIL_BINDING_AUX_TYPED_OFFSET ==
         D3D12_DXIL_BINDING_AUX_RAW_OFFSET +
            D3D12_DXIL_BINDING_AUX_UNIT_BYTES);
   CHECK(D3D12_DXIL_BINDING_AUX_COUNTER_ADDRESS ==
         D3D12_DXIL_BINDING_AUX_TYPED_OFFSET +
            D3D12_DXIL_BINDING_AUX_UNIT_BYTES);
   CHECK(D3D12_DXIL_BINDING_AUX_SLOT_BYTES -
            D3D12_DXIL_BINDING_AUX_COUNTER_ADDRESS ==
         2 * D3D12_DXIL_BINDING_AUX_UNIT_BYTES);
   /* 换算出翻译库的五个取值：stride 4，typed_offset 1，element_stride 4，
    * element_offset 2，untyped_offset 0。 */
   CHECK(D3D12_DXIL_BINDING_AUX_LAYOUT_STRIDE == 4);
   CHECK(D3D12_DXIL_BINDING_AUX_LAYOUT_TYPED == 1);
   CHECK(D3D12_DXIL_BINDING_AUX_LAYOUT_COUNTER == 2);
   CHECK(D3D12_DXIL_BINDING_AUX_LAYOUT_UNTYPED == 0);
}

/* ---- 5.1 加速结构（种类 16）------------------------------------------------ */

/* 加速结构只有类别 SRV：表内一项绑定第 2 套 0 号的辅助数组本身（硬件描述符是
 * 空描述符，64 位地址在辅助数组 16～23 字节），根描述符一项是缓冲设备地址；
 * 命中 UAV 与 CBV 范围拒绝；动态资源（着色器模型 6.6）的加速结构不支持，也按
 * 种类拒绝。 */
static void
case_rtas_bindings(void)
{
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[2];
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   struct d3d12_dxil_binding_output out;
   struct d3d12_dxil_binding_input in;
   const struct d3d12_root_signature *rs;

   memset(ranges, 0, sizeof(ranges));
   ranges[0].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   ranges[0].NumDescriptors = 2;
   ranges[0].BaseShaderRegister = 0;
   ranges[0].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   ranges[1].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV;
   ranges[1].NumDescriptors = 2;
   ranges[1].BaseShaderRegister = 2;
   ranges[1].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[0].DescriptorTable.NumDescriptorRanges = 2;
   params[0].DescriptorTable.pDescriptorRanges = ranges;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_SRV;
   params[1].Descriptor.ShaderRegister = 10;
   params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 2;
   desc.pRootParameters = params;

   rs = create_rs(&desc, D3D12_RSIG_VERSION_1_1);
   if (rs == NULL)
      return;

   /* 表内 SRV 种类 16：buffer 绑定指向辅助数组，root_constant_index 与
    * heap_root_offset 照同一表内范围的算法；不填偏移与计数器绑定。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV,
            DXIL_SPV_RESOURCE_KIND_RT_ACCELERATION_STRUCTURE, 0, 0);
   if (map_ok("rtas table srv start", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_TABLE);
      CHECK(out.root_parameter == 0);
      CHECK(out.srv.buffer_binding.set == D3D12_DXIL_BINDING_AUX_SET);
      CHECK(out.srv.buffer_binding.binding == D3D12_DXIL_BINDING_AUX_BINDING);
      CHECK(out.srv.buffer_binding.bindless.use_heap == DXIL_SPV_TRUE);
      CHECK(out.srv.buffer_binding.root_constant_index == 0);
      CHECK(out.srv.buffer_binding.bindless.heap_root_offset == 0);
      CHECK(out.srv.buffer_binding.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO);
      CHECK(out.srv.offset_binding.set == 0);
      CHECK(out.srv.offset_binding.bindless.use_heap == 0);
   }
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV,
            DXIL_SPV_RESOURCE_KIND_RT_ACCELERATION_STRUCTURE, 0, 1);
   if (map_ok("rtas table srv offset", rs, in, &out)) {
      CHECK(out.srv.buffer_binding.root_constant_index == 0);
      CHECK(out.srv.buffer_binding.bindless.heap_root_offset == 1);
   }

   /* 根 SRV 种类 16：缓冲设备地址，root_constant_index 是第几个根描述符。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV,
            DXIL_SPV_RESOURCE_KIND_RT_ACCELERATION_STRUCTURE, 0, 10);
   if (map_ok("rtas root srv", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_ROOT_DESCRIPTOR);
      CHECK(out.root_parameter == 1);
      CHECK(out.srv.buffer_binding.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_BUFFER_DEVICE_ADDRESS);
      CHECK(out.srv.buffer_binding.root_constant_index == 0);
      CHECK(out.srv.buffer_binding.bindless.use_heap == DXIL_SPV_FALSE);
   }

   /* UAV 与 CBV 的种类 16：种类与类别不符，拒绝并写出类别与种类。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_UAV,
            DXIL_SPV_RESOURCE_KIND_RT_ACCELERATION_STRUCTURE, 0, 2);
   reject_ok("rtas uav reject", rs, &in, "the kind is not a buffer",
             "class=UAV, kind=16 (RT_ACCELERATION_STRUCTURE)");
   in = res(DXIL_SPV_RESOURCE_CLASS_CBV,
            DXIL_SPV_RESOURCE_KIND_RT_ACCELERATION_STRUCTURE, 0, 0);
   reject_ok("rtas cbv reject", rs, &in, "a CBV is not a constant buffer",
             "class=CBV, kind=16 (RT_ACCELERATION_STRUCTURE)");

   /* 动态资源（三项 UINT32_MAX）的种类 16：不映射到堆本身，按种类拒绝。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV,
            DXIL_SPV_RESOURCE_KIND_RT_ACCELERATION_STRUCTURE, 0, 0);
   in.register_space = D3D12_DXIL_BINDING_HEAP_INDEX;
   in.register_index = D3D12_DXIL_BINDING_HEAP_INDEX;
   in.range_size = D3D12_DXIL_BINDING_HEAP_INDEX;
   reject_ok("rtas global heap reject", rs, &in, "the kind is not a buffer",
             "kind=16 (RT_ACCELERATION_STRUCTURE)");

   destroy_rs();
}

/* ---- 6. 拒绝与空根签名 ---------------------------------------------------- */

static void
case_rejects(void)
{
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   struct d3d12_dxil_binding_output out;
   struct d3d12_dxil_binding_input in;
   struct d3d12_root_signature_layout layout;
   const struct d3d12_root_signature *rs;

   /* 开发板实测的空根签名：1.2 版、0 个参数、0 个静态采样器、Flags=0、
    * NodeMask=1。 */
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 0;
   desc.NumStaticSamplers = 0;
   desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;

   rs = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
   if (rs == NULL)
      return;
   d3d12_root_signature_get_layout(rs, &layout);
   CHECK(layout.version == D3D12_RSIG_VERSION_1_2);
   CHECK(layout.node_mask == 1);
   CHECK(layout.num_parameters == 0);
   CHECK(layout.num_static_samplers == 0);
   CHECK(layout.push_constant_dwords == 0);

   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            0);
   reject_ok("empty root signature", rs, &in,
             "no root parameter covers it",
             "class=SRV, kind=11 (RAW_BUFFER), space=0, register=0, "
             "range_size=1, alignment=16, has_counter=0");
   in = res(DXIL_SPV_RESOURCE_CLASS_CBV, DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER,
            3, 7);
   reject_ok("empty root signature cbv", rs, &in,
             "no root parameter covers it", "space=3, register=7");
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            0);
   reject_ok("empty root signature sampler", rs, &in,
             "no root parameter covers it",
             "class=SAMPLER, kind=14 (SAMPLER), space=0, register=0");

   /* 根签名为空、资源为空。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            0);
   reject_ok("null root signature", NULL, &in, "root signature=NULL",
             "class=SRV, kind=11 (RAW_BUFFER), space=0, register=0");
   reject_ok("null d3d binding", rs, NULL, "d3d_binding=NULL",
             "d3d_binding=NULL");

   /* 图形阶段不再按阶段拒绝：空根签名上任何阶段都没有根参数覆盖，原因里
    * 没有"可见性不符"的参数可写。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            0);
   in.stage = DXIL_SPV_STAGE_PIXEL;
   reject_ok("pixel stage", rs, &in, "no root parameter covers it",
             "class=SRV, kind=11 (RAW_BUFFER), space=0, register=0");
   in.stage = DXIL_SPV_STAGE_UNKNOWN;
   reject_ok("unknown stage", rs, &in, "no root parameter covers it",
             "range_size=1, alignment=16, has_counter=0");

   /* 类别与种类不符。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_CBV, DXIL_SPV_RESOURCE_KIND_TYPED_BUFFER,
            0, 0);
   reject_ok("cbv typed buffer", rs, &in,
             "a CBV is not a constant buffer", "class=CBV, kind=10");
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV,
            DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER, 0, 0);
   reject_ok("srv constant buffer", rs, &in, "the kind is not a buffer",
             "kind=13 (CONSTANT_BUFFER)");
   /* 种类 16（加速结构）只有类别 SRV 收：空根签名上没有根参数覆盖，按没有
    * 覆盖拒绝；UAV 与 CBV 的种类 16 仍按种类与类别不符拒绝。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV,
            DXIL_SPV_RESOURCE_KIND_RT_ACCELERATION_STRUCTURE, 0, 0);
   reject_ok("srv acceleration structure", rs, &in,
             "no root parameter covers it",
             "class=SRV, kind=16 (RT_ACCELERATION_STRUCTURE)");
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_INVALID, 0, 0);
   reject_ok("srv invalid kind", rs, &in, "the kind is not a buffer",
             "kind=0 (INVALID)");
   in = res(4, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0, 0);
   reject_ok("unknown class", rs, &in, "the class is not SRV, UAV or CBV",
             "class=4");

   /* 拒绝时输出清零：不给调用方留旧的绑定。 */
   {
      const char *reason;

      memset(&out, 0xa5, sizeof(out));
      in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER,
               0, 0);
      reason = d3d12_dxil_bindings_map(rs, &in, &out);
      CHECK(reason != NULL);
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_NONE);
      CHECK(out.srv.buffer_binding.set == 0);
      CHECK(out.srv.buffer_binding.binding == 0);
      CHECK(out.srv.buffer_binding.bindless.heap_root_offset == 0);
   }

   destroy_rs();
}

/* ---- 7. 阶段与可见性的匹配表 ---------------------------------------------- */

/* 七个图形阶段与它们对应的 DDI 可见性（顶点 1、外壳 2、域 3、几何 4、像素 5、
 * 放大 6、网格 7）。 */
static const struct {
   dxil_spv_shader_stage stage;
   D3D12DDI_SHADER_VISIBILITY visibility;
} stage_visibility_table[] = {
   { DXIL_SPV_STAGE_VERTEX, D3D12DDI_SHADER_VISIBILITY_VERTEX },
   { DXIL_SPV_STAGE_HULL, D3D12DDI_SHADER_VISIBILITY_HULL },
   { DXIL_SPV_STAGE_DOMAIN, D3D12DDI_SHADER_VISIBILITY_DOMAIN },
   { DXIL_SPV_STAGE_GEOMETRY, D3D12DDI_SHADER_VISIBILITY_GEOMETRY },
   { DXIL_SPV_STAGE_PIXEL, D3D12DDI_SHADER_VISIBILITY_PIXEL },
   { DXIL_SPV_STAGE_AMPLIFICATION, D3D12DDI_SHADER_VISIBILITY_AMPLIFICATION },
   { DXIL_SPV_STAGE_MESH, D3D12DDI_SHADER_VISIBILITY_MESH },
};

/* 七个阶段 × 九种可见性取值（0～8）：每个可见性建一个只有根 CBV b0 的根签名
 * （可见性取该值），对每个阶段映射 CBV b0 一次。可见性 0（ALL）对所有阶段可
 * 见，其余只对 DDI 可见性同为该值的阶段可见；计算阶段不看可见性；没有对应可
 * 见性的阶段（UNKNOWN、射线追踪）只匹配 ALL。可见性 8 不是 DDI 的取值，建根
 * 签名在可见性核对处拒绝。 */
static void
case_stage_visibility(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 param;
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   unsigned v, s;

   /* 可见性 8：不是 DDI 的取值，建根签名拒绝。 */
   memset(&param, 0, sizeof(param));
   param.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   param.Descriptor.ShaderRegister = 0;
   param.ShaderVisibility = (D3D12DDI_SHADER_VISIBILITY)8;
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 1;
   desc.pRootParameters = &param;
   create_rs_expect_fail(&desc, D3D12_RSIG_VERSION_1_2);

   for (v = 0; v <= 7; v++) {
      struct d3d12_dxil_binding_output out;
      struct d3d12_dxil_binding_input in;
      const struct d3d12_root_signature *rs;
      char name[72];

      memset(&param, 0, sizeof(param));
      param.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
      param.Descriptor.ShaderRegister = 0;
      param.ShaderVisibility = (D3D12DDI_SHADER_VISIBILITY)v;
      memset(&desc, 0, sizeof(desc));
      desc.NumParameters = 1;
      desc.pRootParameters = &param;

      rs = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
      if (rs == NULL)
         return;

      for (s = 0; s < sizeof(stage_visibility_table) /
                          sizeof(stage_visibility_table[0]);
           s++) {
         dxil_spv_shader_stage stage = stage_visibility_table[s].stage;

         snprintf(name, sizeof(name), "visibility %u stage %s", v,
                  d3d12_dxil_bindings_stage_name((unsigned)stage));
         in = res(DXIL_SPV_RESOURCE_CLASS_CBV,
                  DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER, 0, 0);
         in.stage = stage;
         if (v == 0 ||
             (unsigned)stage_visibility_table[s].visibility == v) {
            if (map_ok(name, rs, in, &out)) {
               CHECK(out.place == D3D12_DXIL_BINDING_PLACE_ROOT_DESCRIPTOR);
               CHECK(out.root_parameter == 0);
               CHECK(out.cbv.vulkan.uniform_binding.root_constant_index == 0);
            }
         } else {
            char part1[96];
            char part2[96];

            snprintf(part1, sizeof(part1),
                     "no root parameter covers it for stage=%u (%s)",
                     (unsigned)stage,
                     d3d12_dxil_bindings_stage_name((unsigned)stage));
            snprintf(part2, sizeof(part2),
                     "parameter[0] covers the register with visibility=%u "
                     "(%s)",
                     v, d3d12_dxil_bindings_visibility_name(v));
            reject_ok(name, rs, &in, part1, part2);
         }
      }

      /* 计算阶段不看可见性。 */
      in = res(DXIL_SPV_RESOURCE_CLASS_CBV,
               DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER, 0, 0);
      snprintf(name, sizeof(name), "visibility %u stage compute", v);
      if (map_ok(name, rs, in, &out))
         CHECK(out.place == D3D12_DXIL_BINDING_PLACE_ROOT_DESCRIPTOR);

      /* 没有对应可见性的阶段只匹配 ALL。 */
      in = res(DXIL_SPV_RESOURCE_CLASS_CBV,
               DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER, 0, 0);
      in.stage = DXIL_SPV_STAGE_UNKNOWN;
      snprintf(name, sizeof(name), "visibility %u stage unknown", v);
      if (v == 0) {
         if (map_ok(name, rs, in, &out))
            CHECK(out.place == D3D12_DXIL_BINDING_PLACE_ROOT_DESCRIPTOR);
      } else {
         reject_ok(name, rs, &in,
                   "no root parameter covers it for stage=0 (UNKNOWN)",
                   "visibility=");
      }
      in.stage = DXIL_SPV_STAGE_INTERSECTION;
      snprintf(name, sizeof(name), "visibility %u stage ray", v);
      if (v == 0) {
         if (map_ok(name, rs, in, &out))
            CHECK(out.place == D3D12_DXIL_BINDING_PLACE_ROOT_DESCRIPTOR);
      } else {
         reject_ok(name, rs, &in,
                   "no root parameter covers it for stage=7 (INTERSECTION)",
                   "visibility=");
      }

      destroy_rs();
   }
}

/* ---- 8. 两个阶段各有一个同号根参数 ---------------------------------------- */

/* 两个根 CBV 都是 b0 空间 0：参数 0 顶点可见、参数 1 像素可见。顶点命中参数 0
 * （序号 0），像素命中参数 1（序号 1），计算按声明次序命中参数 0，外壳两个都
 * 看不见，按没有覆盖拒绝并写参数 0 的可见性。 */
static void
case_two_stage_params(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   struct d3d12_dxil_binding_output out;
   struct d3d12_dxil_binding_input in;
   const struct d3d12_root_signature *rs;

   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   params[0].Descriptor.ShaderRegister = 0;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_VERTEX;
   params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   params[1].Descriptor.ShaderRegister = 0;
   params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_PIXEL;

   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 2;
   desc.pRootParameters = params;

   rs = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
   if (rs == NULL)
      return;

   in = res(DXIL_SPV_RESOURCE_CLASS_CBV,
            DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER, 0, 0);
   in.stage = DXIL_SPV_STAGE_VERTEX;
   if (map_ok("two b0 vertex", rs, in, &out)) {
      CHECK(out.root_parameter == 0);
      CHECK(out.cbv.vulkan.uniform_binding.root_constant_index == 0);
   }
   in.stage = DXIL_SPV_STAGE_PIXEL;
   if (map_ok("two b0 pixel", rs, in, &out)) {
      CHECK(out.root_parameter == 1);
      CHECK(out.cbv.vulkan.uniform_binding.root_constant_index == 1);
   }
   in.stage = DXIL_SPV_STAGE_COMPUTE;
   if (map_ok("two b0 compute", rs, in, &out))
      CHECK(out.root_parameter == 0);
   in.stage = DXIL_SPV_STAGE_HULL;
   reject_ok("two b0 hull", rs, &in,
             "no root parameter covers it for stage=2 (HULL)",
             "parameter[0] covers the register with visibility=1 (VERTEX)");

   destroy_rs();
}

/* ---- 9. 纹理：表内九种维度、根描述符上的命中与反馈纹理 -------------------- */

static void
case_textures(void)
{
   static const unsigned kinds[9] = {
      DXIL_SPV_RESOURCE_KIND_TEXTURE_1D,
      DXIL_SPV_RESOURCE_KIND_TEXTURE_2D,
      DXIL_SPV_RESOURCE_KIND_TEXTURE_2DMS,
      DXIL_SPV_RESOURCE_KIND_TEXTURE_3D,
      DXIL_SPV_RESOURCE_KIND_TEXTURE_CUBE,
      DXIL_SPV_RESOURCE_KIND_TEXTURE_1D_ARRAY,
      DXIL_SPV_RESOURCE_KIND_TEXTURE_2D_ARRAY,
      DXIL_SPV_RESOURCE_KIND_TEXTURE_2D_MS_ARRAY,
      DXIL_SPV_RESOURCE_KIND_TEXTURE_CUBE_ARRAY,
   };
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[2];
   D3D12DDI_ROOT_PARAMETER_0013 params[1];
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   struct d3d12_dxil_binding_output out;
   struct d3d12_dxil_binding_input in;
   const struct d3d12_root_signature *rs;
   unsigned i;

   /* 一张表：SRV t0 共 9 个（表内起点 0）、UAV u0 共 4 个（起点 9）。九种纹理
    * 维度逐一映射到第 0 套 0 号绑定的堆。 */
   memset(ranges, 0, sizeof(ranges));
   ranges[0].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   ranges[0].NumDescriptors = 9;
   ranges[0].BaseShaderRegister = 0;
   ranges[0].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   ranges[1].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV;
   ranges[1].NumDescriptors = 4;
   ranges[1].BaseShaderRegister = 0;
   ranges[1].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[0].DescriptorTable.NumDescriptorRanges = 2;
   params[0].DescriptorTable.pDescriptorRanges = ranges;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 1;
   desc.pRootParameters = params;

   rs = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
   if (rs == NULL)
      return;
   for (i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
      char name[48];

      snprintf(name, sizeof(name), "table texture kind %u", kinds[i]);
      in = res(DXIL_SPV_RESOURCE_CLASS_SRV, kinds[i], 0, i);
      if (map_ok(name, rs, in, &out)) {
         CHECK(out.place == D3D12_DXIL_BINDING_PLACE_TABLE);
         CHECK(out.root_parameter == 0);
         CHECK(out.range == 0);
         CHECK(out.srv.buffer_binding.set == D3D12_BIND_SET_CBV_SRV_UAV);
         CHECK(out.srv.buffer_binding.binding == 0);
         CHECK(out.srv.buffer_binding.bindless.use_heap == DXIL_SPV_TRUE);
         CHECK(out.srv.buffer_binding.root_constant_index == 0);
         CHECK(out.srv.buffer_binding.bindless.heap_root_offset == i);
         CHECK(out.srv.buffer_binding.descriptor_type ==
               DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY);
         CHECK(out.srv.offset_binding.set == 0);
      }
   }
   /* UAV 的纹理维度同样进堆：u2 在 UAV 范围的表内起点 9 之上偏移 2。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_UAV, DXIL_SPV_RESOURCE_KIND_TEXTURE_2D, 0,
            2);
   if (map_ok("table uav texture", rs, in, &out)) {
      CHECK(out.range == 1);
      CHECK(out.uav.buffer_binding.bindless.heap_root_offset == 11);
      CHECK(out.uav.buffer_binding.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY);
      CHECK(out.uav.offset_binding.set == 0);
      CHECK(out.uav.counter_binding.bindless.use_heap == 0);
   }
   /* 纹理的终点之后：SRV 范围 t9 起越过终点。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_TEXTURE_3D, 0,
            9);
   reject_ok("table texture past end", rs, &in, "past the end",
             "the SRV range in parameter[0] range[0], base=0, count=9");
   destroy_rs();

   /* 根描述符上的纹理：根 SRV t0（顶点可见）。顶点阶段的纹理命中拒绝；像素
    * 阶段看不见它，按没有覆盖拒绝并写参数 0 的可见性；缓冲照旧落根描述符。 */
   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_SRV;
   params[0].Descriptor.ShaderRegister = 0;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_VERTEX;
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 1;
   desc.pRootParameters = params;

   rs = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
   if (rs == NULL)
      return;
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_TEXTURE_2D, 0,
            0);
   in.stage = DXIL_SPV_STAGE_VERTEX;
   reject_ok("texture on root srv", rs, &in,
             "texture hits root descriptor parameter[0]",
             "visibility=1 (VERTEX)");
   in.stage = DXIL_SPV_STAGE_PIXEL;
   reject_ok("texture on root srv pixel", rs, &in,
             "no root parameter covers it for stage=5 (PIXEL)",
             "parameter[0] covers the register with visibility=1 (VERTEX)");
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
            0);
   in.stage = DXIL_SPV_STAGE_VERTEX;
   if (map_ok("root srv buffer still maps", rs, in, &out))
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_ROOT_DESCRIPTOR);
   destroy_rs();

   /* 反馈纹理命中根 UAV：与其它纹理一样按纹理的原因拒绝（不能落在根描述符
    * 上），原因写出种类与命中的参数。同一根 UAV 上普通 UAV 纹理的拒绝原因
    * 相同，说明反馈纹理没有单独的一条。 */
   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   params[0].Descriptor.ShaderRegister = 0;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 1;
   desc.pRootParameters = params;
   rs = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
   if (rs == NULL)
      return;
   in = res(DXIL_SPV_RESOURCE_CLASS_UAV,
            DXIL_SPV_RESOURCE_KIND_FEEDBACK_TEXTURE_2D, 0, 0);
   in.stage = DXIL_SPV_STAGE_PIXEL;
   reject_ok("feedback texture on root uav", rs, &in,
             "texture hits root descriptor parameter[0]",
             "kind=17 (FEEDBACK_TEXTURE_2D)");
   in = res(DXIL_SPV_RESOURCE_CLASS_UAV,
            DXIL_SPV_RESOURCE_KIND_FEEDBACK_TEXTURE_2D_ARRAY, 0, 0);
   in.stage = DXIL_SPV_STAGE_PIXEL;
   reject_ok("feedback texture array on root uav", rs, &in,
             "texture hits root descriptor parameter[0]",
             "kind=18 (FEEDBACK_TEXTURE_2D_ARRAY)");
   in = res(DXIL_SPV_RESOURCE_CLASS_UAV, DXIL_SPV_RESOURCE_KIND_TEXTURE_2D, 0,
            0);
   in.stage = DXIL_SPV_STAGE_PIXEL;
   reject_ok("uav texture on root uav", rs, &in,
             "texture hits root descriptor parameter[0]",
             "kind=2 (TEXTURE_2D)");
   destroy_rs();

   /* 没有覆盖：只有根 CBV 的根签名上纹理没有根参数覆盖。 */
   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   params[0].Descriptor.ShaderRegister = 0;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 1;
   desc.pRootParameters = params;
   rs = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
   if (rs == NULL)
      return;
   in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_TEXTURE_2D, 0,
            0);
   reject_ok("texture no coverage", rs, &in, "no root parameter covers it",
             "class=SRV, kind=2 (TEXTURE_2D)");
   destroy_rs();
}

/* ---- 10. 表内采样器与静态采样器的先后与可见性 ------------------------------ */

/* 表内采样器：SAMPLER s0 共 4 个（像素可见的表参数），静态采样器 s2（ALL），
 * 与表内范围重叠。s2 各阶段都命中静态采样器，先于表匹配；s3 只在表里，像素
 * 与计算阶段从表取 s3；顶点阶段看不见表参数，s3 按没有覆盖拒绝并写参数 0 的
 * 可见性。 */
static void
case_samplers_table(void)
{
   D3D12DDI_DESCRIPTOR_RANGE_0013 range;
   D3D12DDI_ROOT_PARAMETER_0013 params[1];
   D3D12DDI_STATIC_SAMPLER_0100 sampler;
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   struct d3d12_dxil_binding_output out;
   struct d3d12_dxil_binding_input in;
   const struct d3d12_root_signature *rs;

   memset(&range, 0, sizeof(range));
   range.RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER;
   range.NumDescriptors = 4;
   range.BaseShaderRegister = 0;
   range.OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[0].DescriptorTable.NumDescriptorRanges = 1;
   params[0].DescriptorTable.pDescriptorRanges = &range;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_PIXEL;
   memset(&sampler, 0, sizeof(sampler));
   sampler.Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR;
   sampler.AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   sampler.AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   sampler.AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   sampler.MaxAnisotropy = 1;
   sampler.ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER;
   sampler.ShaderRegister = 2;
   sampler.ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 1;
   desc.pRootParameters = params;
   desc.NumStaticSamplers = 1;
   desc.pStaticSamplers = &sampler;

   rs = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
   if (rs == NULL)
      return;

   /* 静态采样器先于表：s2 在表内范围里，仍命中静态采样器，绑定号是它在根
    * 签名里的序号。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            2);
   in.stage = DXIL_SPV_STAGE_PIXEL;
   if (map_ok("static sampler overlaps table pixel", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_STATIC_SAMPLER);
      CHECK(out.sampler.set == D3D12_BIND_SET_STATIC_SAMPLERS);
      CHECK(out.sampler.binding == 0);
      CHECK(out.sampler.bindless.use_heap == DXIL_SPV_FALSE);
   }
   /* 计算阶段不看可见性：重叠的静态采样器仍然先于表命中。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            2);
   if (map_ok("static sampler overlaps table compute", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_STATIC_SAMPLER);
      CHECK(out.sampler.binding == 0);
      CHECK(out.sampler.bindless.use_heap == DXIL_SPV_FALSE);
   }
   /* 可见性 ALL 的静态采样器对顶点同样先于表命中。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            2);
   in.stage = DXIL_SPV_STAGE_VERTEX;
   if (map_ok("static sampler overlaps table vertex", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_STATIC_SAMPLER);
      CHECK(out.sampler.binding == 0);
      CHECK(out.sampler.bindless.use_heap == DXIL_SPV_FALSE);
   }
   /* 表内采样器：s3 不在静态采样器里，像素阶段从表取。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            3);
   in.stage = DXIL_SPV_STAGE_PIXEL;
   if (map_ok("sampler table pixel", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_TABLE);
      CHECK(out.root_parameter == 0);
      CHECK(out.range == 0);
      CHECK(out.sampler.set == D3D12_BIND_SET_SAMPLER);
      CHECK(out.sampler.binding == 0);
      CHECK(out.sampler.bindless.use_heap == DXIL_SPV_TRUE);
      CHECK(out.sampler.root_constant_index == 0);
      CHECK(out.sampler.bindless.heap_root_offset == 3);
   }
   /* 计算阶段不看可见性：像素可见的表参数仍然命中。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            3);
   if (map_ok("sampler table compute", rs, in, &out))
      CHECK(out.sampler.bindless.heap_root_offset == 3);
   /* 顶点阶段看不见像素可见的表参数。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            3);
   in.stage = DXIL_SPV_STAGE_VERTEX;
   reject_ok("sampler table visibility", rs, &in,
             "no root parameter covers it for stage=1 (VERTEX)",
             "parameter[0] covers the register with visibility=5 (PIXEL)");
   /* 表内采样器的终点之后。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            4);
   in.stage = DXIL_SPV_STAGE_PIXEL;
   reject_ok("sampler table past end", rs, &in, "past the end",
             "the SAMPLER range in parameter[0] range[0], base=0, count=4");

   destroy_rs();
}

/* ---- 11. 静态采样器的序号与可见性 ------------------------------------------ */

/* 2032 个静态采样器（上限个数）：序号 0 顶点可见、序号 1 像素可见、其余（含
 * 2031）ALL。绑定号是根签名里的序号；可见性不符的静态采样器写进没有覆盖的
 * 原因；计算阶段不看可见性。 */
static D3D12DDI_STATIC_SAMPLER_0100 case_static_sampler_pool
   [D3D12_RSIG_MAX_STATIC_SAMPLERS];

static void
case_static_samplers(void)
{
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   struct d3d12_dxil_binding_output out;
   struct d3d12_dxil_binding_input in;
   const struct d3d12_root_signature *rs;
   UINT i;

   memset(case_static_sampler_pool, 0, sizeof(case_static_sampler_pool));
   for (i = 0; i < D3D12_RSIG_MAX_STATIC_SAMPLERS; i++) {
      case_static_sampler_pool[i].Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR;
      case_static_sampler_pool[i].AddressU =
         D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
      case_static_sampler_pool[i].AddressV =
         D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
      case_static_sampler_pool[i].AddressW =
         D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
      case_static_sampler_pool[i].MaxAnisotropy = 1;
      case_static_sampler_pool[i].ComparisonFunc =
         D3D12DDI_COMPARISON_FUNC_NEVER;
      case_static_sampler_pool[i].ShaderRegister = i;
      case_static_sampler_pool[i].ShaderVisibility =
         D3D12DDI_SHADER_VISIBILITY_ALL;
   }
   case_static_sampler_pool[0].ShaderVisibility =
      D3D12DDI_SHADER_VISIBILITY_VERTEX;
   case_static_sampler_pool[1].ShaderVisibility =
      D3D12DDI_SHADER_VISIBILITY_PIXEL;

   memset(&desc, 0, sizeof(desc));
   desc.NumStaticSamplers = D3D12_RSIG_MAX_STATIC_SAMPLERS;
   desc.pStaticSamplers = case_static_sampler_pool;

   rs = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
   if (rs == NULL)
      return;

   /* 顶点：序号 0 与最后一个序号 2031 可见，绑定号是序号。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            0);
   in.stage = DXIL_SPV_STAGE_VERTEX;
   if (map_ok("static sampler 0 vertex", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_STATIC_SAMPLER);
      CHECK(out.sampler.set == D3D12_BIND_SET_STATIC_SAMPLERS);
      CHECK(out.sampler.binding == 0);
      CHECK(out.sampler.bindless.use_heap == DXIL_SPV_FALSE);
   }
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            2031);
   in.stage = DXIL_SPV_STAGE_VERTEX;
   if (map_ok("static sampler 2031 vertex", rs, in, &out))
      CHECK(out.sampler.binding == 2031);
   /* 像素：序号 1 可见；序号 0 可见性不符，写进原因。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            1);
   in.stage = DXIL_SPV_STAGE_PIXEL;
   if (map_ok("static sampler 1 pixel", rs, in, &out))
      CHECK(out.sampler.binding == 1);
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            0);
   in.stage = DXIL_SPV_STAGE_PIXEL;
   reject_ok("static sampler 0 pixel", rs, &in,
             "no root parameter covers it for stage=5 (PIXEL)",
             "static sampler[0] covers the register with visibility=1 "
             "(VERTEX)");
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            1);
   in.stage = DXIL_SPV_STAGE_VERTEX;
   reject_ok("static sampler 1 vertex", rs, &in,
             "no root parameter covers it for stage=1 (VERTEX)",
             "static sampler[1] covers the register with visibility=5 "
             "(PIXEL)");
   /* 计算阶段不看可见性：像素可见的序号 1 仍然映射。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            1);
   if (map_ok("static sampler 1 compute", rs, in, &out))
      CHECK(out.sampler.binding == 1);
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            5);
   if (map_ok("static sampler 5 compute", rs, in, &out))
      CHECK(out.sampler.binding == 5);

   destroy_rs();
}

/* ---- 11b. 静态采样器的块起点 ---------------------------------------------- */

/* 给定块起点的一次映射：成功返回 1；失败写一行与原因，返回 0。 */
static int
map_base_ok(const char *name, const struct d3d12_root_signature *rs,
            unsigned base, struct d3d12_dxil_binding_input in,
            struct d3d12_dxil_binding_output *out)
{
   const char *reason = d3d12_dxil_bindings_map_base(rs, base, &in, out);

   if (reason != NULL) {
      fprintf(stderr, "FAIL %s (base %u): %s\n", name, base, reason);
      fails++;
      return 0;
   }
   CHECK(out->reason == NULL);
   return 1;
}

/* 给定块起点的一次拒绝：原因含 part 时返回 1。 */
static int
map_base_reject(const char *name, const struct d3d12_root_signature *rs,
                unsigned base, const struct d3d12_dxil_binding_input *in,
                const char *part)
{
   struct d3d12_dxil_binding_output out;
   const char *reason = d3d12_dxil_bindings_map_base(rs, base, in, &out);

   if (reason == NULL || strstr(reason, part) == NULL) {
      fprintf(stderr, "FAIL %s (base %u): reason '%s', want '%s'\n", name, base,
              reason != NULL ? reason : "(null)", part);
      fails++;
      return 0;
   }
   return 1;
}

/* 第 3 套的绑定号是块起点加采样器在根签名里的序号：状态对象把各局部根签名的静态
 * 采样器接在全局之后，翻译导出时把那个局部根签名的块起点交给映射函数。根签名带两
 * 个静态采样器（s0 空间 0、s3 空间 1）与一个根 CBV b0：起点 0 时绑定号是序号本身，
 * 起点 2 时是 2 与 3，起点 2030 时 s3 落到上限内的最后一个绑定号 2031。起点不改变
 * 非采样器资源的落点，也不放过根签名里没有的采样器（s5）。 */
static void
case_static_sampler_base(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[1];
   D3D12DDI_STATIC_SAMPLER_0100 samplers[2];
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   struct d3d12_dxil_binding_output out, zero;
   struct d3d12_dxil_binding_input in;
   const struct d3d12_root_signature *rs;
   UINT i;

   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   params[0].Descriptor.ShaderRegister = 0;
   params[0].Descriptor.RegisterSpace = 0;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   memset(samplers, 0, sizeof(samplers));
   for (i = 0; i < 2; i++) {
      samplers[i].Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR;
      samplers[i].AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
      samplers[i].AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
      samplers[i].AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
      samplers[i].MaxAnisotropy = 1;
      samplers[i].ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER;
      samplers[i].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   }
   samplers[0].ShaderRegister = 0;
   samplers[0].RegisterSpace = 0;
   samplers[1].ShaderRegister = 3;
   samplers[1].RegisterSpace = 1;

   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 1;
   desc.pRootParameters = params;
   desc.NumStaticSamplers = 2;
   desc.pStaticSamplers = samplers;

   rs = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
   if (rs == NULL)
      return;

   /* 起点 0：绑定号就是序号。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            0);
   if (map_base_ok("static sampler s0 base 0", rs, 0, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_STATIC_SAMPLER);
      CHECK(out.sampler.set == D3D12_BIND_SET_STATIC_SAMPLERS);
      CHECK(out.sampler.binding == 0);
      CHECK(out.sampler.bindless.use_heap == DXIL_SPV_FALSE);
   }
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 1,
            3);
   if (map_base_ok("static sampler s3 base 0", rs, 0, in, &out))
      CHECK(out.sampler.binding == 1);

   /* 起点 2：绑定号是起点加序号，两个采样器各加同一个起点。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            0);
   if (map_base_ok("static sampler s0 base 2", rs, 2, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_STATIC_SAMPLER);
      CHECK(out.sampler.set == D3D12_BIND_SET_STATIC_SAMPLERS);
      CHECK(out.sampler.binding == 2);
      CHECK(out.sampler.bindless.use_heap == DXIL_SPV_FALSE);
   }
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 1,
            3);
   if (map_base_ok("static sampler s3 base 2", rs, 2, in, &out))
      CHECK(out.sampler.binding == 3);

   /* 起点 2030：s3（序号 1）落到上限内的最后一个绑定号 2031。 */
   if (map_base_ok("static sampler s3 base 2030", rs, 2030, in, &out))
      CHECK(out.sampler.binding == 2031);

   /* 根签名里没有的采样器 s5：起点不为 0 时同样按没有覆盖拒绝。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_SAMPLER, DXIL_SPV_RESOURCE_KIND_SAMPLER, 0,
            5);
   map_base_reject("static sampler s5 base 2", rs, 2, &in,
                   "no root parameter covers it");
   map_base_reject("static sampler s5 base 0", rs, 0, &in,
                   "no root parameter covers it");

   /* 非采样器资源不受起点影响：同一个根 CBV 在起点 0 与起点 2 上落点相同。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_CBV, DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER,
            0, 0);
   if (map_base_ok("root cbv base 0", rs, 0, in, &zero) &&
       map_base_ok("root cbv base 2", rs, 2, in, &out)) {
      CHECK(zero.place == D3D12_DXIL_BINDING_PLACE_ROOT_DESCRIPTOR);
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_ROOT_DESCRIPTOR);
      CHECK(zero.cbv.vulkan.uniform_binding.set ==
            out.cbv.vulkan.uniform_binding.set);
      CHECK(zero.cbv.vulkan.uniform_binding.binding ==
            out.cbv.vulkan.uniform_binding.binding);
      CHECK(zero.cbv.vulkan.uniform_binding.root_constant_index ==
            out.cbv.vulkan.uniform_binding.root_constant_index);
   }

   destroy_rs();
   printf("static sampler base: bindings are the base plus the index\n");
}

/* ---- 12. 动态资源的堆项 ---------------------------------------------------- */

/* 动态资源的堆项：翻译库对 ResourceDescriptorHeap 与 SamplerDescriptorHeap 交来
 * 的资源把空间、寄存器与范围大小三项都填 UINT32_MAX。 */
static struct d3d12_dxil_binding_input
heap_res(unsigned resource_class, unsigned kind, int has_counter)
{
   struct d3d12_dxil_binding_input in = res(resource_class, kind, 0, 0);

   in.register_space = D3D12_DXIL_BINDING_HEAP_INDEX;
   in.register_index = D3D12_DXIL_BINDING_HEAP_INDEX;
   in.range_size = D3D12_DXIL_BINDING_HEAP_INDEX;
   in.has_counter = has_counter;
   return in;
}

/* 检查一项堆里的缓冲绑定：第 0 套 0 号、use_heap、堆内偏移 0、没有推常量偏移
 * （root_constant_index 为 UINT32_MAX）。 */
static void
check_heap_buffer(const char *name, const dxil_spv_vulkan_binding *b,
                  dxil_spv_vulkan_descriptor_type descriptor_type)
{
   if (b->set != D3D12_BIND_SET_CBV_SRV_UAV || b->binding != 0 ||
       b->bindless.use_heap != DXIL_SPV_TRUE || b->bindless.heap_root_offset != 0 ||
       b->root_constant_index != D3D12_DXIL_BINDING_HEAP_INDEX ||
       b->descriptor_type != descriptor_type) {
      fprintf(stderr,
              "FAIL %s: set=%u binding=%u use_heap=%d offset=%u "
              "root_constant_index=%u descriptor_type=%u\n",
              name, b->set, b->binding, (int)b->bindless.use_heap,
              b->bindless.heap_root_offset, b->root_constant_index,
              (unsigned)b->descriptor_type);
      fails++;
   }
}

/* 检查偏移数组的绑定：第 2 套 0 号的普通 SSBO，use_heap 为假，堆内偏移与根常量
 * 字为 0（翻译库按资源自己的堆下标取其中一项）。 */
static void
check_offset_aux(const char *name, const dxil_spv_vulkan_binding *aux)
{
   if (aux->set != D3D12_DXIL_BINDING_AUX_SET ||
       aux->binding != D3D12_DXIL_BINDING_AUX_BINDING ||
       aux->bindless.use_heap != DXIL_SPV_FALSE ||
       aux->bindless.heap_root_offset != 0 || aux->root_constant_index != 0 ||
       aux->descriptor_type != DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO) {
      fprintf(stderr,
              "FAIL %s: set=%u binding=%u use_heap=%d offset=%u "
              "root_constant_index=%u descriptor_type=%u\n",
              name, aux->set, aux->binding, (int)aux->bindless.use_heap,
              aux->bindless.heap_root_offset, aux->root_constant_index,
              (unsigned)aux->descriptor_type);
      fails++;
   }
}

/* 检查计数器的绑定：第 2 套 0 号、use_heap 为真、堆内偏移与根常量字同 buffer
 * 绑定，描述符类型按用途给。 */
static void
check_heap_aux(const char *name, const dxil_spv_vulkan_binding *aux,
               const dxil_spv_vulkan_binding *buffer,
               dxil_spv_vulkan_descriptor_type descriptor_type)
{
   if (aux->set != D3D12_DXIL_BINDING_AUX_SET ||
       aux->binding != D3D12_DXIL_BINDING_AUX_BINDING ||
       aux->bindless.use_heap != DXIL_SPV_TRUE ||
       aux->bindless.heap_root_offset != buffer->bindless.heap_root_offset ||
       aux->root_constant_index != buffer->root_constant_index ||
       aux->descriptor_type != descriptor_type) {
      fprintf(stderr,
              "FAIL %s: set=%u binding=%u use_heap=%d offset=%u "
              "root_constant_index=%u descriptor_type=%u\n",
              name, aux->set, aux->binding, (int)aux->bindless.use_heap,
              aux->bindless.heap_root_offset, aux->root_constant_index,
              (unsigned)aux->descriptor_type);
      fails++;
   }
}

/* 动态资源（着色器模型 6.6）的映射表一份：三类缓冲、两种缓冲种类、纹理、采样
 * 器与带计数器的 UAV 各一次；根签名带两个直接索引标志（0xC00）时映射到堆本身，
 * 缺标志、根签名为空、反馈纹理三种情形拒绝，普通资源（三项不是 UINT32_MAX）
 * 的映射与改动前相同。 */
static void
case_global_heap(void)
{
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDI_DESCRIPTOR_RANGE_0013 range;
   D3D12DDI_ROOT_PARAMETER_0013 param;
   struct d3d12_dxil_binding_output out;
   struct d3d12_dxil_binding_input in;
   const struct d3d12_root_signature *rs;
   const struct d3d12_root_signature *plain_rs;

   /* 不带参数的根签名，只带两个直接索引标志。 */
   memset(&desc, 0, sizeof(desc));
   desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
                D3D12DDI_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED;
   rs = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
   if (rs == NULL)
      return;
   CHECK(d3d12_root_signature_heap_indexing(rs) ==
         (D3D12_RSIG_HEAP_INDEXED_VIEWS | D3D12_RSIG_HEAP_INDEXED_SAMPLERS));

   /* 1. SRV、原始缓冲：第 0 套 0 号绑定的堆，SSBO，偏移绑定同填（第 2 套）。 */
   in = heap_res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER,
                 0);
   if (map_ok("heap srv raw", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_GLOBAL_HEAP);
      check_heap_buffer("heap srv raw", &out.srv.buffer_binding,
                        DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO);
      check_offset_aux("heap srv raw offset", &out.srv.offset_binding);
   }

   /* 2. UAV、结构化缓冲、带计数器：偏移与计数器两项都填，计数器留 IDENTITY。 */
   in = heap_res(DXIL_SPV_RESOURCE_CLASS_UAV,
                 DXIL_SPV_RESOURCE_KIND_STRUCTURED_BUFFER, 1);
   if (map_ok("heap uav structured counter", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_GLOBAL_HEAP);
      check_heap_buffer("heap uav structured counter", &out.uav.buffer_binding,
                        DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO);
      check_offset_aux("heap uav structured counter offset",
                       &out.uav.offset_binding);
      check_heap_aux("heap uav structured counter counter",
                     &out.uav.counter_binding, &out.uav.buffer_binding,
                     DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY);
   }

   /* 3. UAV、类型化缓冲：texel 缓冲。 */
   in = heap_res(DXIL_SPV_RESOURCE_CLASS_UAV,
                 DXIL_SPV_RESOURCE_KIND_TYPED_BUFFER, 0);
   if (map_ok("heap uav typed", rs, in, &out))
      check_heap_buffer("heap uav typed", &out.uav.buffer_binding,
                        DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_TEXEL_BUFFER);

   /* 4. CBV、常量缓冲：UBO，没有偏移绑定。 */
   in = heap_res(DXIL_SPV_RESOURCE_CLASS_CBV,
                 DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER, 0);
   if (map_ok("heap cbv", rs, in, &out)) {
      check_heap_buffer("heap cbv", &out.cbv.vulkan.uniform_binding,
                        DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_UBO);
      CHECK(out.cbv.push_constant == 0);
   }

   /* 5. 采样器：第 1 套 0 号绑定的堆。 */
   in = heap_res(DXIL_SPV_RESOURCE_CLASS_SAMPLER,
                 DXIL_SPV_RESOURCE_KIND_SAMPLER, 0);
   if (map_ok("heap sampler", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_GLOBAL_HEAP);
      CHECK(out.sampler.set == D3D12_BIND_SET_SAMPLER);
      CHECK(out.sampler.binding == 0);
      CHECK(out.sampler.bindless.use_heap == DXIL_SPV_TRUE);
      CHECK(out.sampler.bindless.heap_root_offset == 0);
      CHECK(out.sampler.root_constant_index == D3D12_DXIL_BINDING_HEAP_INDEX);
   }

   /* 6. SRV、纹理：第 0 套 0 号绑定，类型留 IDENTITY，不填偏移绑定。 */
   in = heap_res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_TEXTURE_2D,
                 0);
   if (map_ok("heap srv texture", rs, in, &out)) {
      check_heap_buffer("heap srv texture", &out.srv.buffer_binding,
                        DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY);
      CHECK(out.srv.offset_binding.set == 0);
   }

   /* 7. 不带标志的根签名拒绝：原因写出三项取值、要求的标志名与 Flags。 */
   destroy_rs();
   memset(&desc, 0, sizeof(desc));
   plain_rs = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
   if (plain_rs != NULL) {
      in = heap_res(DXIL_SPV_RESOURCE_CLASS_SRV,
                    DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0);
      reject_ok("heap srv without flag", plain_rs, &in,
                "register_space=0xffffffff register=0xffffffff "
                "range=0xffffffff",
                "Flags=0x00000000 lack CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED");
      destroy_rs();
   }

   /* 8. 采样器要采样器的标志：只有视图标志时写 SAMPLER 那一行。 */
   memset(&desc, 0, sizeof(desc));
   desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED;
   plain_rs = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
   if (plain_rs != NULL) {
      in = heap_res(DXIL_SPV_RESOURCE_CLASS_SAMPLER,
                    DXIL_SPV_RESOURCE_KIND_SAMPLER, 0);
      reject_ok("heap sampler with views flag", plain_rs, &in,
                "comes from SamplerDescriptorHeap",
                "SAMPLER_HEAP_DIRECTLY_INDEXED");
      destroy_rs();
   }

   /* 9. 根签名为空：拒绝。 */
   in = heap_res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER,
                 0);
   reject_ok("heap resource null root signature", NULL, &in,
             "root signature=NULL", "register=4294967295");

   /* 10. 反馈纹理经堆直接索引：与其它纹理一样取第 0 套 0 号绑定的堆、类型
    * IDENTITY，不填辅助数组的绑定。 */
   memset(&desc, 0, sizeof(desc));
   desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
                D3D12DDI_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED;
   plain_rs = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
   if (plain_rs != NULL) {
      in = heap_res(DXIL_SPV_RESOURCE_CLASS_UAV,
                    DXIL_SPV_RESOURCE_KIND_FEEDBACK_TEXTURE_2D, 0);
      if (map_ok("heap feedback texture", plain_rs, in, &out)) {
         check_heap_buffer("heap feedback texture", &out.uav.buffer_binding,
                           DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY);
         CHECK(out.uav.offset_binding.set == 0);
         CHECK(out.uav.counter_binding.bindless.use_heap == 0);
      }
      destroy_rs();
   }

   /* 11. 普通资源（空间 0、寄存器 0）走根参数的匹配，与改动前相同：表内一项
    * 映射到第 0 套 0 号的堆，推常量偏移取自表偏移所在的根常量字，不是
    * UINT32_MAX。 */
   memset(&range, 0, sizeof(range));
   range.RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   range.NumDescriptors = 1;
   range.BaseShaderRegister = 0;
   range.RegisterSpace = 0;
   range.OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   memset(&param, 0, sizeof(param));
   param.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   param.ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param.DescriptorTable.NumDescriptorRanges = 1;
   param.DescriptorTable.pDescriptorRanges = &range;
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 1;
   desc.pRootParameters = &param;
   desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
                D3D12DDI_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED;
   plain_rs = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
   if (plain_rs != NULL) {
      in = res(DXIL_SPV_RESOURCE_CLASS_SRV, DXIL_SPV_RESOURCE_KIND_RAW_BUFFER, 0,
               0);
      if (map_ok("heap flags with table", plain_rs, in, &out)) {
         CHECK(out.place == D3D12_DXIL_BINDING_PLACE_TABLE);
         CHECK(out.srv.buffer_binding.set == D3D12_BIND_SET_CBV_SRV_UAV);
         CHECK(out.srv.buffer_binding.bindless.use_heap == DXIL_SPV_TRUE);
         CHECK(out.srv.buffer_binding.root_constant_index !=
               D3D12_DXIL_BINDING_HEAP_INDEX);
         CHECK(out.srv.buffer_binding.descriptor_type ==
               DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO);
      }
      destroy_rs();
   }
}

/* ---- 13. DirectML 半精度加法的根签名形状与半精度结构化缓冲 -------------- */

/* DirectML 半精度加法的根签名。开发板实测：1.2 版，Flags=0x00000000，没有静态
 * 采样器；parameter[0] 是一张描述符表，1 个范围、3 个描述符（push-constant
 * offset=46）；parameter[1] 是 b0 空间 0 的 46 个根常量（push-constant
 * offset=0）；用它翻译的着色器报 SSBO offset buffer must be a bindless buffer.。
 * 日志不记范围类型、起始寄存器与缓冲的种类，以下三项为推断：
 *   - 范围类型 UAV：用同一根签名建的另一条管线用到 3 个 UAV 与 1 个 CBV，CBV
 *     由根常量覆盖，3 个 UAV 只能落在表的 3 个描述符里。
 *   - 起始寄存器 u0：日志未记，这里取 0。
 *   - 缓冲是元素为 half 的结构化 UAV：翻译库只在对齐不是 SSBO_ALIGNMENT（4）的
 *     倍数时报上述错误；原始缓冲的对齐恒为 16，结构化缓冲的对齐取结构步长的
 *     最低位（dxil-spirv 的 dxil_converter.cpp 中 emit_uavs 的 alignment 取法），
 *     报错只能来自步长不是 4 的倍数的结构化缓冲，half 的步长为 2。
 * 按此输入：buffer 绑定在堆里，偏移绑定是第 2 套 0 号的普通 SSBO（use_heap 为
 * 假）。寄存器 u0～u2 依次落在表内起点 0～2，表偏移在第 46 个根常量字。 */
static void
case_board_half_structured(void)
{
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_DESCRIPTOR_RANGE_0013 range;
   struct d3d12_dxil_binding_output out;
   struct d3d12_dxil_binding_input in;
   const struct d3d12_root_signature *rs;
   unsigned reg;

   memset(&range, 0, sizeof(range));
   range.RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV;
   range.NumDescriptors = 3;
   range.BaseShaderRegister = 0;
   range.RegisterSpace = 0;
   range.OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[0].DescriptorTable.NumDescriptorRanges = 1;
   params[0].DescriptorTable.pDescriptorRanges = &range;
   params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[1].Constants.ShaderRegister = 0;
   params[1].Constants.RegisterSpace = 0;
   params[1].Constants.Num32BitValues = 46;
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 2;
   desc.pRootParameters = params;
   desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   rs = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
   if (rs == NULL)
      return;

   for (reg = 0; reg < 3; reg++) {
      in = res(DXIL_SPV_RESOURCE_CLASS_UAV,
               DXIL_SPV_RESOURCE_KIND_STRUCTURED_BUFFER, 0, reg);
      in.alignment = 2;
      if (!map_ok("board half structured uav", rs, in, &out))
         continue;
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_TABLE);
      CHECK(out.root_parameter == 0);
      CHECK(out.uav.buffer_binding.set == D3D12_BIND_SET_CBV_SRV_UAV);
      CHECK(out.uav.buffer_binding.bindless.use_heap == DXIL_SPV_TRUE);
      CHECK(out.uav.buffer_binding.bindless.heap_root_offset == reg);
      CHECK(out.uav.buffer_binding.root_constant_index == 46);
      CHECK(out.uav.buffer_binding.descriptor_type ==
            DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO);
      check_offset_aux("board half structured uav offset",
                       &out.uav.offset_binding);
      CHECK(out.uav.counter_binding.set == 0);
   }

   /* b0 映射到推常量的第 0 个字。 */
   in = res(DXIL_SPV_RESOURCE_CLASS_CBV, DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER,
            0, 0);
   if (map_ok("board root constants", rs, in, &out)) {
      CHECK(out.place == D3D12_DXIL_BINDING_PLACE_ROOT_CONSTANTS);
      CHECK(out.cbv.push_constant == DXIL_SPV_TRUE);
      CHECK(out.cbv.vulkan.push_constant.offset_in_words == 0);
   }
   destroy_rs();
}

/* ---- 14. 局部根签名到翻译库调用的计划 ------------------------------------- */

/* 局部根签名与全局根签名同时存在，各用一块自备的私有内存与句柄：局部一侧用上面
 * 的 priv 与 make_root_signature，全局一侧用这里的 priv_global 与
 * make_global_root_signature。 */
static union {
   unsigned char bytes[PRIV_BYTES + 64];
   void *p;
   long long ll;
   double d;
} priv_global;

static D3D12DDI_HROOTSIGNATURE
make_global_root_signature(void)
{
   D3D12DDI_HROOTSIGNATURE hRootSignature;

   memset(&hRootSignature, 0, sizeof(hRootSignature));
   hRootSignature.pDrvPrivate = priv_global.bytes;
   return hRootSignature;
}

/* 建全局根签名并返回对象指针。失败时记一行并返回 NULL。 */
static const struct d3d12_root_signature *
create_global_rs(const D3D12DDI_ROOT_SIGNATURE_0100 *desc, UINT version)
{
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;

   memset(&args, 0, sizeof(args));
   args.Version = (D3D12DDI_ROOT_SIGNATURE_VERSION)version;
   args.pRootSignature_1_2 = desc;
   args.NodeMask = 1;
   memset(priv_global.bytes, 0x5a, sizeof(priv_global.bytes));
   if (d3d12_root_signature_create(make_device(), &args,
                                   make_global_root_signature()) != S_OK) {
      fprintf(stderr, "FAIL: global root signature create failed\n");
      fails++;
      return NULL;
   }
   return (const struct d3d12_root_signature *)priv_global.bytes;
}

/* 计划的调用项数组：用例最多用到 16 项。 */
#define PLAN_ITEMS 16u

static struct d3d12_dxil_local_root_call_item plan_items[PLAN_ITEMS];

/* 建计划：每次从空的数组开始。返回原因或 NULL。 */
static const char *
plan_local(const struct d3d12_root_signature *local,
           const struct d3d12_root_signature *global,
           struct d3d12_dxil_local_root_plan *plan)
{
   memset(plan, 0, sizeof(*plan));
   memset(plan_items, 0, sizeof(plan_items));
   plan->items = plan_items;
   plan->capacity = PLAN_ITEMS;
   return d3d12_dxil_bindings_local_root_plan(local, global, plan);
}

/* 期望的一项调用：种类、类别、空间、寄存器、个数、表内起点、根参数序号、范围
 * 序号，与 struct d3d12_dxil_local_root_call_item 的前八个字段一一对应。 */
struct want_call {
   unsigned call;
   unsigned resource_class;
   unsigned space;
   unsigned reg;
   unsigned count;
   unsigned table_offset;
   unsigned root_parameter;
   unsigned range;
};

/* 逐个核对的调用序列。 */
static void
check_plan(const char *name, const struct d3d12_dxil_local_root_plan *plan,
           const struct want_call *want, unsigned num_want)
{
   unsigned i;

   if (plan->count != num_want) {
      fprintf(stderr, "FAIL %s: plan has %u call(s), want %u\n", name,
              plan->count, num_want);
      fails++;
      return;
   }
   for (i = 0; i < num_want; i++) {
      const struct d3d12_dxil_local_root_call_item *item = &plan->items[i];

      if (item->call != (enum d3d12_dxil_local_root_call)want[i].call ||
          (unsigned)item->resource_class != want[i].resource_class ||
          item->space != want[i].space ||
          item->register_index != want[i].reg ||
          item->count != want[i].count ||
          item->table_offset != want[i].table_offset ||
          item->root_parameter != want[i].root_parameter ||
          item->range != want[i].range) {
         fprintf(stderr,
                 "FAIL %s: call[%u] type=%u class=%u space=%u reg=%u count=%u "
                 "table_offset=%u parameter=%u range=%u; want type=%u class=%u "
                 "space=%u reg=%u count=%u table_offset=%u parameter=%u "
                 "range=%u\n",
                 name, i, (unsigned)item->call,
                 (unsigned)item->resource_class, item->space,
                 item->register_index, item->count, item->table_offset,
                 item->root_parameter, item->range, want[i].call,
                 want[i].resource_class, want[i].space, want[i].reg,
                 want[i].count, want[i].table_offset, want[i].root_parameter,
                 want[i].range);
         fails++;
      }
   }
}

/* 核对布局：每项起点、参数字节数、记录大小与步长。 */
static void
check_layout(const char *name, const struct d3d12_dxil_local_root_layout *layout,
             const unsigned *want_offsets, unsigned num_offsets,
             unsigned want_args, unsigned want_record, unsigned want_stride)
{
   unsigned i;

   if (layout->count != num_offsets) {
      fprintf(stderr, "FAIL %s: %u argument(s), want %u\n", name, layout->count,
              num_offsets);
      fails++;
   }
   for (i = 0; i < num_offsets && i < layout->count; i++) {
      if (layout->offsets[i] != want_offsets[i]) {
         fprintf(stderr, "FAIL %s: argument %u at offset %u, want %u\n", name, i,
                 layout->offsets[i], want_offsets[i]);
         fails++;
      }
   }
   if (layout->argument_bytes != want_args ||
       layout->record_bytes != want_record ||
       layout->stride_bytes != want_stride) {
      fprintf(stderr,
              "FAIL %s: args=%u record=%u stride=%u, want args=%u record=%u "
              "stride=%u\n",
              name, layout->argument_bytes, layout->record_bytes,
              layout->stride_bytes, want_args, want_record, want_stride);
      fails++;
   }
}

/* 三个建根参数的简写：根常量（空间取 0）、根描述符、描述符表。 */
static void
set_constants_param(D3D12DDI_ROOT_PARAMETER_0013 *param, unsigned reg,
                    unsigned num_values)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->Constants.ShaderRegister = reg;
   param->Constants.RegisterSpace = 0;
   param->Constants.Num32BitValues = num_values;
}

static void
set_descriptor_param(D3D12DDI_ROOT_PARAMETER_0013 *param,
                     D3D12DDI_ROOT_PARAMETER_TYPE type, unsigned space,
                     unsigned reg)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = type;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->Descriptor.ShaderRegister = reg;
   param->Descriptor.RegisterSpace = space;
}

static void
set_table_param(D3D12DDI_ROOT_PARAMETER_0013 *param,
                D3D12DDI_DESCRIPTOR_RANGE_0013 *ranges, unsigned num_ranges)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->DescriptorTable.NumDescriptorRanges = num_ranges;
   param->DescriptorTable.pDescriptorRanges = ranges;
}

static void
set_range(D3D12DDI_DESCRIPTOR_RANGE_0013 *range,
          D3D12DDI_DESCRIPTOR_RANGE_TYPE type, unsigned space, unsigned base,
          unsigned num, unsigned table_offset)
{
   memset(range, 0, sizeof(*range));
   range->RangeType = type;
   range->NumDescriptors = num;
   range->BaseShaderRegister = base;
   range->RegisterSpace = space;
   range->OffsetInDescriptorsFromTableStart = table_offset;
}

/* 建一个局部根签名，核对计划与布局后销毁。局部根签名带 LOCAL_ROOT_SIGNATURE
 * 标志，版本 1.2。 */
static void
check_local_case(const char *name, D3D12DDI_ROOT_PARAMETER_0013 *params,
                 unsigned num_params,
                 const struct d3d12_root_signature *global,
                 const struct want_call *want, unsigned num_want,
                 const unsigned *want_offsets, unsigned num_offsets,
                 unsigned want_args, unsigned want_record, unsigned want_stride)
{
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   struct d3d12_dxil_local_root_layout layout;
   struct d3d12_dxil_local_root_plan plan;
   const struct d3d12_root_signature *local;
   const char *reason;

   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = num_params;
   desc.pRootParameters = params;
   desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE;
   local = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
   if (local == NULL)
      return;
   reason = plan_local(local, global, &plan);
   if (reason != NULL) {
      fprintf(stderr, "FAIL %s: rejected, reason '%s'\n", name, reason);
      fails++;
   } else {
      check_plan(name, &plan, want, num_want);
      d3d12_dxil_bindings_local_root_layout(local, &layout);
      check_layout(name, &layout, want_offsets, num_offsets, want_args,
                   want_record, want_stride);
   }
   d3d12_root_signature_destroy(make_device(), make_root_signature());
}

/* 计划失败、原因含 part 与可选的 part2 时通过。 */
static void
check_plan_reject(const char *name, const struct d3d12_root_signature *local,
                  const struct d3d12_root_signature *global, const char *part,
                  const char *part2)
{
   struct d3d12_dxil_local_root_plan plan;
   const char *reason = plan_local(local, global, &plan);

   if (reason == NULL) {
      fprintf(stderr, "FAIL %s: accepted, want reject with '%s'\n", name, part);
      fails++;
      return;
   }
   if (plan.reason != reason || reason != plan.reason_text) {
      fprintf(stderr, "FAIL %s: reason does not point at reason_text\n", name);
      fails++;
   }
   if (strstr(reason, part) == NULL ||
       (part2 != NULL && strstr(reason, part2) == NULL)) {
      fprintf(stderr, "FAIL %s: reason '%s', want '%s' and '%s'\n", name, reason,
              part, part2 == NULL ? "" : part2);
      fails++;
   }
   /* 拒绝的用例都不含可用的调用项。 */
   CHECK(plan.count == 0);
}

/* 七种参数组合的布局与调用序列。期望值见期望值文件的 "local root arguments"
 * 一节：参数 32/16/4/36/12/32/0 字节，记录 64/48/36/68/44/64/32，步长
 * 64/64/64/96/64/64/32。全局根签名 0 个参数，任何局部参数都不与它重叠。 */
static void
case_local_root_plan_layouts(void)
{
   D3D12DDI_ROOT_SIGNATURE_0100 global_desc;
   D3D12DDI_ROOT_PARAMETER_0013 params[8];
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[8];
   const struct d3d12_root_signature *global;
   static const unsigned offsets_first[] = { 0 };
   static const unsigned offsets_local[] = { 0, 8, 16, 24 };
   static const unsigned offsets_table_first[] = { 0, 8 };
   static const unsigned offsets_two_descriptors[] = { 0, 16, 24 };
   static const struct want_call want_raygen_words8[] = {
      { D3D12_DXIL_LOCAL_ROOT_CALL_CONSTANTS, DXIL_SPV_RESOURCE_CLASS_CBV, 0, 0,
        8, 0, 0, 0 },
   };
   static const struct want_call want_raygen_words4[] = {
      { D3D12_DXIL_LOCAL_ROOT_CALL_CONSTANTS, DXIL_SPV_RESOURCE_CLASS_CBV, 0, 0,
        4, 0, 0, 0 },
   };
   static const struct want_call want_tag[] = {
      { D3D12_DXIL_LOCAL_ROOT_CALL_CONSTANTS, DXIL_SPV_RESOURCE_CLASS_CBV, 0, 0,
        1, 0, 0, 0 },
   };
   /* 根常量 1 个双字、根 SRV t0、一张 1 个范围（SRV t4，4 个，APPEND）、根常量
    * 3 个双字（b1）。 */
   static const struct want_call want_local[] = {
      { D3D12_DXIL_LOCAL_ROOT_CALL_CONSTANTS, DXIL_SPV_RESOURCE_CLASS_CBV, 0, 0,
        1, 0, 0, 0 },
      { D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR, DXIL_SPV_RESOURCE_CLASS_SRV, 0, 0,
        0, 0, 1, 0 },
      { D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_BEGIN, 0, 0, 0, 0, 0, 2, 0 },
      { D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_RANGE,
        DXIL_SPV_RESOURCE_CLASS_SRV, 0, 4, 4, 0, 2, 0 },
      { D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_END, 0, 0, 0, 0, 0, 2, 0 },
      { D3D12_DXIL_LOCAL_ROOT_CALL_CONSTANTS, DXIL_SPV_RESOURCE_CLASS_CBV, 0, 1,
        3, 0, 3, 0 },
   };
   /* 表在前（三个范围：CBV b0 2 个起点 3、SRV t8 5 个 APPEND 起点 5、UAV u0
    * 1 个 APPEND 起点 10），根常量 1 个双字在后。 */
   static const struct want_call want_table_first[] = {
      { D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_BEGIN, 0, 0, 0, 0, 0, 0, 0 },
      { D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_RANGE,
        DXIL_SPV_RESOURCE_CLASS_CBV, 0, 0, 2, 3, 0, 0 },
      { D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_RANGE,
        DXIL_SPV_RESOURCE_CLASS_SRV, 0, 8, 5, 5, 0, 1 },
      { D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_RANGE,
        DXIL_SPV_RESOURCE_CLASS_UAV, 0, 0, 1, 10, 0, 2 },
      { D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_END, 0, 0, 0, 0, 0, 0, 0 },
      { D3D12_DXIL_LOCAL_ROOT_CALL_CONSTANTS, DXIL_SPV_RESOURCE_CLASS_CBV, 0, 0,
        1, 0, 1, 0 },
   };
   /* 根常量 3 个双字、根 CBV b1、根 UAV u0。 */
   static const struct want_call want_two_descriptors[] = {
      { D3D12_DXIL_LOCAL_ROOT_CALL_CONSTANTS, DXIL_SPV_RESOURCE_CLASS_CBV, 0, 0,
        3, 0, 0, 0 },
      { D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR, DXIL_SPV_RESOURCE_CLASS_CBV, 0, 1,
        0, 0, 1, 0 },
      { D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR, DXIL_SPV_RESOURCE_CLASS_UAV, 0, 0,
        0, 0, 2, 0 },
   };

   memset(&global_desc, 0, sizeof(global_desc));
   global = create_global_rs(&global_desc, D3D12_RSIG_VERSION_1_2);
   if (global == NULL)
      return;

   /* 1. HelloWorld 光线生成的局部根签名：RayGenConstantBuffer 8 个根常量。 */
   set_constants_param(&params[0], 0, 8);
   check_local_case("HelloWorld raygen", params, 1, global, want_raygen_words8, 1,
                    offsets_first, 1, 32, 64, 64);

   /* 2. SimpleLighting 命中组的局部根签名：CubeConstantBuffer 4 个根常量。 */
   set_constants_param(&params[0], 0, 4);
   check_local_case("SimpleLighting hit group", params, 1, global,
                    want_raygen_words4, 1, offsets_first, 1, 16, 48, 64);

   /* 3. 探针命中组的标签：1 个双字的根常量。 */
   set_constants_param(&params[0], 0, 1);
   check_local_case("rtp hit group tag", params, 1, global, want_tag, 1,
                    offsets_first, 1, 4, 36, 64);

   /* 4. 探针的 rtp_local 光线生成：根常量、根 SRV、一张表、根常量。 */
   set_constants_param(&params[0], 0, 1);
   set_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_SRV, 0, 0);
   set_range(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 4, 4,
             D3D12_RSIG_APPEND);
   set_table_param(&params[2], &ranges[0], 1);
   set_constants_param(&params[3], 1, 3);
   check_local_case("rtp_local raygen", params, 4, global, want_local, 6,
                    offsets_local, 4, 36, 68, 96);

   /* 5. 表在前：三个范围的表内起点按 OffsetInDescriptorsFromTableStart 与
    * APPEND 累加。 */
   set_range(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV, 0, 0, 2, 3);
   set_range(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 8, 5,
             D3D12_RSIG_APPEND);
   set_range(&ranges[2], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 1,
             D3D12_RSIG_APPEND);
   set_table_param(&params[0], &ranges[0], 3);
   set_constants_param(&params[1], 0, 1);
   check_local_case("table first", params, 2, global, want_table_first, 6,
                    offsets_table_first, 2, 12, 44, 64);

   /* 6. 两个根描述符：根常量 3 个双字、根 CBV、根 UAV。 */
   set_constants_param(&params[0], 0, 3);
   set_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_CBV, 0, 1);
   set_descriptor_param(&params[2], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
   check_local_case("two descriptors", params, 3, global, want_two_descriptors, 3,
                    offsets_two_descriptors, 3, 32, 64, 64);

   /* 7. 没有参数：记录只有 32 字节的标识，步长 32。 */
   check_local_case("no arguments", params, 0, global, NULL, 0, offsets_first, 0,
                    0, 32, 32);

   d3d12_root_signature_destroy(make_device(), make_global_root_signature());
   CHECK(d3d12_root_signature_live_count() == 0);
}

/* 只有采样器的表（第二类堆）与前三种范围同表都不拒绝；混表拒绝。 */
static void
case_local_root_plan_tables(void)
{
   D3D12DDI_ROOT_SIGNATURE_0100 global_desc;
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[4];
   struct d3d12_dxil_local_root_plan plan;
   const struct d3d12_root_signature *global;
   const struct d3d12_root_signature *local;
   static const unsigned offsets_samplers[] = { 0 };
   static const struct want_call want_samplers[] = {
      { D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_BEGIN, 0, 0, 0, 0, 0, 0, 0 },
      { D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_RANGE,
        DXIL_SPV_RESOURCE_CLASS_SAMPLER, 1, 0, 2, 0, 0, 0 },
      { D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_RANGE,
        DXIL_SPV_RESOURCE_CLASS_SAMPLER, 0, 4, 3, 2, 0, 1 },
      { D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_END, 0, 0, 0, 0, 0, 0, 0 },
   };

   memset(&global_desc, 0, sizeof(global_desc));
   global = create_global_rs(&global_desc, D3D12_RSIG_VERSION_1_2);
   if (global == NULL)
      return;

   /* 1. 两个采样器范围（空间 1 的 s0 2 个、空间 0 的 s4 3 个）在一张表里：接受，
    * 类别都是 SAMPLER，起点按 APPEND 累加。 */
   set_range(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER, 1, 0, 2,
             D3D12_RSIG_APPEND);
   set_range(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER, 0, 4, 3,
             D3D12_RSIG_APPEND);
   set_table_param(&params[0], &ranges[0], 2);
   check_local_case("sampler table", params, 1, global, want_samplers, 4,
                    offsets_samplers, 1, 8, 40, 64);

   /* 2. 采样器与视图混在一张表里：拒绝，原因写出参数序号、两个范围序号与两类
    * 范围类型。 */
   set_range(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 1,
             D3D12_RSIG_APPEND);
   set_range(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER, 0, 0, 2,
             D3D12_RSIG_APPEND);
   set_table_param(&params[0], &ranges[0], 2);
   {
      D3D12DDI_ROOT_SIGNATURE_0100 desc;

      memset(&desc, 0, sizeof(desc));
      desc.NumParameters = 1;
      desc.pRootParameters = params;
      desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE;
      local = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
      if (local != NULL) {
         check_plan_reject("mixed table", local, global, "mixes range[1]",
                           "RangeType=SAMPLER");
         d3d12_root_signature_destroy(make_device(), make_root_signature());
      }
   }

   /* 3. 表里没有范围：拒绝，原因写出参数序号与 NumDescriptorRanges=0。 */
   set_table_param(&params[0], NULL, 0);
   {
      D3D12DDI_ROOT_SIGNATURE_0100 desc;

      memset(&desc, 0, sizeof(desc));
      desc.NumParameters = 1;
      desc.pRootParameters = params;
      desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE;
      local = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
      if (local != NULL) {
         check_plan_reject("empty table", local, global,
                           "parameter[0] NumDescriptorRanges=0",
                           "DXIL_SPV_ERROR_INVALID_ARGUMENT");
         d3d12_root_signature_destroy(make_device(), make_root_signature());
      }
   }

   /* 4. 计划数组放不下：原因写出需要的项数与容量。 */
   set_range(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 4,
             D3D12_RSIG_APPEND);
   set_table_param(&params[0], &ranges[0], 1);
   {
      D3D12DDI_ROOT_SIGNATURE_0100 desc;
      const char *reason;

      memset(&desc, 0, sizeof(desc));
      desc.NumParameters = 1;
      desc.pRootParameters = params;
      desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE;
      local = create_rs(&desc, D3D12_RSIG_VERSION_1_2);
      if (local != NULL) {
         memset(&plan, 0, sizeof(plan));
         plan.items = plan_items;
         plan.capacity = 1;
         reason = d3d12_dxil_bindings_local_root_plan(local, global, &plan);
         if (reason == NULL || strstr(reason, "3 calls needed, capacity=1") == NULL) {
            fprintf(stderr, "FAIL capacity: reason '%s'\n",
                    reason == NULL ? "(none)" : reason);
            fails++;
         }
         CHECK(d3d12_dxil_bindings_local_root_plan_capacity(local) == 3);
         d3d12_root_signature_destroy(make_device(), make_root_signature());
      }
   }

   d3d12_root_signature_destroy(make_device(), make_global_root_signature());
   CHECK(d3d12_root_signature_live_count() == 0);
}

/* 与全局根签名的寄存器重叠：b、t、u、s 四类各一次拒绝，无界范围一次，不重叠的
 * 情形接受。 */
static void
case_local_root_plan_overlap(void)
{
   D3D12DDI_ROOT_SIGNATURE_0100 local_desc;
   D3D12DDI_ROOT_SIGNATURE_0100 global_desc;
   D3D12DDI_ROOT_PARAMETER_0013 local_params[2];
   D3D12DDI_ROOT_PARAMETER_0013 global_params[2];
   D3D12DDI_DESCRIPTOR_RANGE_0013 local_ranges[2];
   D3D12DDI_DESCRIPTOR_RANGE_0013 global_ranges[2];
   struct d3d12_dxil_local_root_plan plan;
   const struct d3d12_root_signature *local;
   const struct d3d12_root_signature *global;
   const char *reason;

   /* 1. 根常量 b0（4 个双字，占 b0～b3）与全局的根常量 b0 重叠。 */
   set_constants_param(&local_params[0], 0, 4);
   set_constants_param(&global_params[0], 0, 4);
   memset(&global_desc, 0, sizeof(global_desc));
   global_desc.NumParameters = 1;
   global_desc.pRootParameters = global_params;
   global = create_global_rs(&global_desc, D3D12_RSIG_VERSION_1_2);
   if (global == NULL)
      return;
   memset(&local_desc, 0, sizeof(local_desc));
   local_desc.NumParameters = 1;
   local_desc.pRootParameters = local_params;
   local_desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE;
   local = create_rs(&local_desc, D3D12_RSIG_VERSION_1_2);
   if (local != NULL) {
      check_plan_reject("overlap b", local, global,
                        "parameter[0] space=0, register=b0",
                        "overlaps global root signature parameter[0]");
      d3d12_root_signature_destroy(make_device(), make_root_signature());
   }
   d3d12_root_signature_destroy(make_device(), make_global_root_signature());

   /* 2. 表内范围的 SRV t0（4 个）与全局的根 SRV t3 重叠：原因写出范围序号与
    * 全局一侧的寄存器。 */
   set_range(&local_ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 4,
             D3D12_RSIG_APPEND);
   set_table_param(&local_params[0], &local_ranges[0], 1);
   set_descriptor_param(&global_params[0], D3D12DDI_ROOT_PARAMETER_TYPE_SRV, 0, 3);
   memset(&global_desc, 0, sizeof(global_desc));
   global_desc.NumParameters = 1;
   global_desc.pRootParameters = global_params;
   global = create_global_rs(&global_desc, D3D12_RSIG_VERSION_1_2);
   if (global == NULL)
      return;
   memset(&local_desc, 0, sizeof(local_desc));
   local_desc.NumParameters = 1;
   local_desc.pRootParameters = local_params;
   local_desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE;
   local = create_rs(&local_desc, D3D12_RSIG_VERSION_1_2);
   if (local != NULL) {
      check_plan_reject("overlap t", local, global, "range[0] space=0, register=t0",
                        "register=t3");
      d3d12_root_signature_destroy(make_device(), make_root_signature());
   }
   d3d12_root_signature_destroy(make_device(), make_global_root_signature());

   /* 3. 根 UAV u2 与全局表里的 UAV 范围 u0（4 个）重叠。 */
   set_descriptor_param(&local_params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 2);
   set_range(&global_ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4,
             D3D12_RSIG_APPEND);
   set_table_param(&global_params[0], &global_ranges[0], 1);
   memset(&global_desc, 0, sizeof(global_desc));
   global_desc.NumParameters = 1;
   global_desc.pRootParameters = global_params;
   global = create_global_rs(&global_desc, D3D12_RSIG_VERSION_1_2);
   if (global == NULL)
      return;
   memset(&local_desc, 0, sizeof(local_desc));
   local_desc.NumParameters = 1;
   local_desc.pRootParameters = local_params;
   local_desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE;
   local = create_rs(&local_desc, D3D12_RSIG_VERSION_1_2);
   if (local != NULL) {
      check_plan_reject("overlap u", local, global, "register=u2", "register=u0");
      d3d12_root_signature_destroy(make_device(), make_root_signature());
   }
   d3d12_root_signature_destroy(make_device(), make_global_root_signature());

   /* 4. 采样器：表内 s1（2 个）与全局表里的 s2（4 个）重叠；局部 s8（1 个）
    * 与全局 s0（4 个）不重叠时接受。 */
   set_range(&local_ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER, 0, 1, 2,
             D3D12_RSIG_APPEND);
   set_table_param(&local_params[0], &local_ranges[0], 1);
   set_range(&global_ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER, 0, 2, 4,
             D3D12_RSIG_APPEND);
   set_table_param(&global_params[0], &global_ranges[0], 1);
   memset(&global_desc, 0, sizeof(global_desc));
   global_desc.NumParameters = 1;
   global_desc.pRootParameters = global_params;
   global = create_global_rs(&global_desc, D3D12_RSIG_VERSION_1_2);
   if (global == NULL)
      return;
   memset(&local_desc, 0, sizeof(local_desc));
   local_desc.NumParameters = 1;
   local_desc.pRootParameters = local_params;
   local_desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE;
   local = create_rs(&local_desc, D3D12_RSIG_VERSION_1_2);
   if (local != NULL) {
      check_plan_reject("overlap s", local, global, "register=s1", "register=s2");
      d3d12_root_signature_destroy(make_device(), make_root_signature());
   }
   d3d12_root_signature_destroy(make_device(), make_global_root_signature());

   /* 5. 不重叠：局部根常量 b4（1 个双字）对全局根常量 b0（16 个双字，占
    * b0～b3），局部根 SRV t8 对全局表里的 SRV t0（8 个）。接受，调用项与布局
    * 与同形的用例相同。 */
   set_constants_param(&local_params[0], 4, 1);
   set_descriptor_param(&local_params[1], D3D12DDI_ROOT_PARAMETER_TYPE_SRV, 0, 8);
   set_constants_param(&global_params[0], 0, 16);
   set_range(&global_ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 8,
             D3D12_RSIG_APPEND);
   set_table_param(&global_params[1], &global_ranges[0], 1);
   memset(&global_desc, 0, sizeof(global_desc));
   global_desc.NumParameters = 2;
   global_desc.pRootParameters = global_params;
   global = create_global_rs(&global_desc, D3D12_RSIG_VERSION_1_2);
   if (global == NULL)
      return;
   memset(&local_desc, 0, sizeof(local_desc));
   local_desc.NumParameters = 2;
   local_desc.pRootParameters = local_params;
   local_desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE;
   local = create_rs(&local_desc, D3D12_RSIG_VERSION_1_2);
   if (local != NULL) {
      reason = plan_local(local, global, &plan);
      if (reason != NULL) {
         fprintf(stderr, "FAIL no overlap: rejected, reason '%s'\n", reason);
         fails++;
      } else {
         CHECK(plan.count == 2);
      }
      d3d12_root_signature_destroy(make_device(), make_root_signature());
   }
   d3d12_root_signature_destroy(make_device(), make_global_root_signature());

   /* 6. 无界范围：局部表里的 SRV t4（APPEND，到 UINT32_MAX）与全局的根 SRV
    * t100 重叠。 */
   set_range(&local_ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 4,
             D3D12_RSIG_APPEND, D3D12_RSIG_APPEND);
   set_table_param(&local_params[0], &local_ranges[0], 1);
   set_descriptor_param(&global_params[0], D3D12DDI_ROOT_PARAMETER_TYPE_SRV, 0,
                        100);
   memset(&global_desc, 0, sizeof(global_desc));
   global_desc.NumParameters = 1;
   global_desc.pRootParameters = global_params;
   global = create_global_rs(&global_desc, D3D12_RSIG_VERSION_1_2);
   if (global == NULL)
      return;
   memset(&local_desc, 0, sizeof(local_desc));
   local_desc.NumParameters = 1;
   local_desc.pRootParameters = local_params;
   local_desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE;
   local = create_rs(&local_desc, D3D12_RSIG_VERSION_1_2);
   if (local != NULL) {
      check_plan_reject("overlap unbounded", local, global, "register=t4",
                        "register=t100");
      d3d12_root_signature_destroy(make_device(), make_root_signature());
   }

   /* 7. 局部与全局根签名为空：各写原因拒绝。 */
   check_plan_reject("local null", NULL, global, "local=NULL", NULL);
   check_plan_reject("global null", global, NULL, "global=NULL", NULL);

   d3d12_root_signature_destroy(make_device(), make_global_root_signature());
   CHECK(d3d12_root_signature_live_count() == 0);
}

int
main(void)
{
   d3d12_log_set_sink(sink_discard, NULL);
   d3d12_fake_backend_install();
   d3d12_fake_backend_set_writable_mapping(1);

   case_table_kinds();
   case_root_parameters();
   case_unbounded();
   case_singles_and_interleaved();
   case_aux_layout();
   case_rtas_bindings();
   case_rejects();
   case_stage_visibility();
   case_two_stage_params();
   case_textures();
   case_samplers_table();
   case_static_samplers();
   case_static_sampler_base();
   case_global_heap();
   case_board_half_structured();
   case_local_root_plan_layouts();
   case_local_root_plan_tables();
   case_local_root_plan_overlap();

   d3d12_log_set_sink(NULL, NULL);

   CHECK(d3d12_root_signature_live_count() == 0);
   printf("d3d12_dxil_bindings_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
