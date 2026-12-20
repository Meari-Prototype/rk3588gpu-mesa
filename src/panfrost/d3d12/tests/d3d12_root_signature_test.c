/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 根签名的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定见模块
 * 文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测函数在 d3d12_root_signature.c。用例与模块文档
 * docs/d3d12/binding/root-signature/ 的"布局""静态采样器集合""校验""私有内存
 * 的大小"与 reference.md 的日志行逐条对应：
 *   1. 开发板调用的次序（先 pfnCalcPrivateRootSignatureSize，再
 *      pfnCreateRootSignature）：一份典型签名（描述符表、根常量、CBV 根描述符、
 *      UAV 根描述符与一个静态采样器）建出后，版本、参数数、推常量双字数与三段
 *      里每个参数的位置逐个核对，并核对两个序号查询；静态采样器集合经假后端建
 *      出，集合的套号、GPU 地址、映射与个数记进绑定调用，集合内存的字节与编码
 *      函数的输出逐字节相同。
 *   2. 三个版本（1.0、1.1、1.2）各建一次，空签名（参数与静态采样器都是 0）也
 *      建得出，日志写出版本号与参数数。
 *   3. 推常量刚好 64 双字时建成，65 双字时拒绝，原因写明越界的参数与累计双字数。
 *   4. 私有内存的大小足够容纳建好的对象：按 calc 的返回值分配，创建后校验尾部
 *      的哨兵字节未被写到，且各查询函数给出的位置都落在分配范围内。
 *   5. 静态采样器集合：0、1、2032 个静态采样器各建一次；0 个（开发板实测的内部
 *      空根签名）不建集合也不分配 GPU 内存，私有内存只有对象头；1 与 2032 个的
 *      私有内存按"头加数组加内嵌堆存储"核对；集合内存的第 i × 32 字节与第 i 个
 *      静态采样器的编码逐字节相同。
 *   6. 建立中途失败各一次：内存分配失败回 E_OUTOFMEMORY、映射失败回
 *      E_OUTOFMEMORY、设备没有按架构函数表回 E_FAIL、集合建立失败回 E_FAIL；每次
 *      都按相反次序收尾（集合没有建出、内嵌堆已交回、存活数不变），原因写出对象
 *      与取值。静态采样器的表外取值（边框色 5、比较过滤带比较函数 9）与 17 的
 *      各向异性不使根签名建不成：换成缺省值，每个字段写一行原因；开发板实测的
 *      静态点采样器（MaxAnisotropy=0）与各向异性的静态采样器（ComparisonFunc=0）
 *      建成且不写原因。
 *   7. 每一处校验失败各一次：参数结构、版本、根签名指针、参数个数、参数数组、
 *      静态采样器个数与数组、参数类型、可见性、范围类型、范围数组、根常量个数、
 *      静态采样器可见性；每次失败都不改变存活根签名数。
 *   8. 销毁：空句柄写一行错误行；带集合的签名销毁时先拆集合再解除映射并销毁内
 *      嵌堆（假后端的调用记录按次序核对）；正常销毁后存活数回到 0。
 *   9. 按区填表把三个设备核心表项换成实现，只有设备核心表时其它表为空不崩溃。
 *
 * 输入说明：开发板实测的空签名是 1.2 版、0 个参数、0 个静态采样器、Flags=0、
 * NodeMask=1，这五项放在同一次创建里（不建集合）。三个版本按
 * D3D12DDI_ROOT_SIGNATURE_VERSION 的全部取值输入（1.1、1.2），另加头文件枚举里
 * 没有的 1.0（取值 0x1）；每个枚举的其余取值与头文件之外的值作为拒绝用例输入。
 * 设备与后端用假运行时与假后端建出（PC 上没有本驱动的适配器），编码需要按架构
 * 函数表，集合经假后端记录。映射用可写模式：集合内存要由用例读回比对。日志走
 * 输出钩子（d3d12_log_set_sink），不写日志文件。
 * 文档：D12-BIND-RSIG
 */

#include "d3d12_root_signature.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_bind_layout.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_sampler.h"

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 收集器：每行原样存进线性缓冲，含前缀与行尾换行（写法同 d3d12_log_test.c）。 */
static char sink_buf[64 * 1024];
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
   d3d12_log_reset_for_test();
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int n = 0;
   size_t len = strlen(sub);

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += len;
   }
   return n;
}

/* ---- 自备的私有内存与句柄 -------------------------------------------------- */

/* 运行时按 pfnCalcPrivateRootSignatureSize 的返回值分配私有内存。用例自己给出
 * 一块，尾部留哨兵区，用来发现写到分配范围之外的写操作。对齐取 8 字节：对象
 * 里最大的对齐要求来自 SIZE_T。2032 个静态采样器的副本表加内嵌堆存储约
 * 106 KB，取 256 KB 覆盖。 */
#define PRIV_BYTES (256 * 1024)
#define GUARD_BYTES 64

static union {
   unsigned char bytes[PRIV_BYTES + GUARD_BYTES];
   void *p;
   long long ll;
   double d;
} priv;

/* 哨兵字节。创建前填满，创建后核对首尾是否被改写。 */
#define GUARD_BYTE 0xA5

static void
priv_reset(void)
{
   memset(priv.bytes, GUARD_BYTE, sizeof(priv.bytes));
}

static D3D12DDI_HROOTSIGNATURE
make_root_signature(void)
{
   D3D12DDI_HROOTSIGNATURE hRootSignature;

   memset(&hRootSignature, 0, sizeof(hRootSignature));
   hRootSignature.pDrvPrivate = priv.bytes;
   return hRootSignature;
}

/* ---- 设备与假后端 ---------------------------------------------------------- */

/* 静态采样器集合需要真设备：编码走设备的按架构函数表（pack_sampler），集合经
 * 后端表的 heap_set_create，内嵌 GPU 内存走核心层分配回调。设备由假运行时的
 * d3d12_fake_rt_test_device 建出（假运行时与设备对象在 fake_rt 里）；映射开可
 * 写模式，集合内存要由用例读回比对。 */
static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = d3d12_fake_rt_test_device();
   return hDevice;
}

/* 假后端的记录与失败注入清零之后，可写映射回到缺省的关。每次都要写集合内
 * 存，清零之后重新打开。 */
static void
backend_reset(void)
{
   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_writable_mapping(1);
}

static void
create_device(void)
{
   d3d12_fake_backend_install();
   d3d12_fake_backend_set_writable_mapping(1);
   if (d3d12_fake_rt_test_device() == NULL)
      fails++;
}

static void
destroy_device(void)
{
   d3d12_fake_rt_test_device_release();
}

/* 私有内存里的根签名对象：查询函数只接受这个指针。 */
static const struct d3d12_root_signature *
priv_rs(void)
{
   return (const struct d3d12_root_signature *)priv.bytes;
}

static void
destroy_root_signature(void)
{
   D3D12DDI_HROOTSIGNATURE hRootSignature = make_root_signature();

   d3d12_root_signature_destroy(make_device(), hRootSignature);
}

/* ---- 一份典型签名：四类根参数各一与一个静态采样器 -------------------------- */

/* 声明次序与三段里的位置（模块文档 design.md 的"布局"）：
 *   根描述符段从 0 起：[2] CBV 偏移 0（第 0 个），[3] UAV 偏移 2（第 1 个）
 *   根常量段从 4 起：[1] 根常量 8 个，偏移 4，字序号 0
 *   描述符表段从 12 起：[0] 描述符表，2 个范围（SRV 8 个、SAMPLER 2 个），
 *   偏移 12，字序号 8
 * 合计 13 双字。 */
#define TYPICAL_PARAMS 4

static D3D12DDI_DESCRIPTOR_RANGE_0013 typical_ranges[2];
static D3D12DDI_ROOT_PARAMETER_0013 typical_params[TYPICAL_PARAMS];
static D3D12DDI_STATIC_SAMPLER_0100 typical_samplers[1];
static D3D12DDI_ROOT_SIGNATURE_0100 typical_rs;
static D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 typical_args;

static void
args_typical(void)
{
   memset(typical_ranges, 0, sizeof(typical_ranges));
   typical_ranges[0].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   typical_ranges[0].NumDescriptors = 8;
   typical_ranges[0].BaseShaderRegister = 0;
   typical_ranges[0].RegisterSpace = 0;
   typical_ranges[0].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   typical_ranges[1].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER;
   typical_ranges[1].NumDescriptors = 2;
   typical_ranges[1].BaseShaderRegister = 0;
   typical_ranges[1].RegisterSpace = 0;
   typical_ranges[1].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;

   memset(typical_params, 0, sizeof(typical_params));
   typical_params[0].ParameterType =
      D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   typical_params[0].DescriptorTable.NumDescriptorRanges = 2;
   typical_params[0].DescriptorTable.pDescriptorRanges = typical_ranges;
   typical_params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   typical_params[1].ParameterType =
      D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   typical_params[1].Constants.ShaderRegister = 0;
   typical_params[1].Constants.RegisterSpace = 0;
   typical_params[1].Constants.Num32BitValues = 8;
   typical_params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_PIXEL;

   typical_params[2].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   typical_params[2].Descriptor.ShaderRegister = 0;
   typical_params[2].Descriptor.RegisterSpace = 0;
   typical_params[2].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
   typical_params[2].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_VERTEX;

   typical_params[3].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   typical_params[3].Descriptor.ShaderRegister = 1;
   typical_params[3].Descriptor.RegisterSpace = 0;
   typical_params[3].Descriptor.Flags =
      D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_DATA_VOLATILE;
   typical_params[3].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   memset(typical_samplers, 0, sizeof(typical_samplers));
   typical_samplers[0].Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR;
   typical_samplers[0].AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   typical_samplers[0].AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   typical_samplers[0].AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   typical_samplers[0].MaxAnisotropy = 1;
   typical_samplers[0].ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER;
   typical_samplers[0].BorderColor =
      D3D12DDI_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
   typical_samplers[0].MinLOD = 0.0f;
   typical_samplers[0].MaxLOD = 3.402823466e+38f;
   typical_samplers[0].ShaderRegister = 0;
   typical_samplers[0].RegisterSpace = 0;
   typical_samplers[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   memset(&typical_rs, 0, sizeof(typical_rs));
   typical_rs.NumParameters = TYPICAL_PARAMS;
   typical_rs.pRootParameters = typical_params;
   typical_rs.NumStaticSamplers = 1;
   typical_rs.pStaticSamplers = typical_samplers;
   typical_rs.Flags =
      D3D12DDI_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

   memset(&typical_args, 0, sizeof(typical_args));
   typical_args.Version = D3D12_RSIG_VERSION_1_2;
   typical_args.pRootSignature_1_2 = &typical_rs;
   typical_args.NodeMask = 1;
}

/* ---- 布局与日志：典型签名 ------------------------------------------------- */

static void
case_layout(void)
{
   struct d3d12_root_signature_layout layout;
   const struct d3d12_rsig_parameter *param;
   const struct d3d12_rsig_range *range;
   const D3D12DDI_STATIC_SAMPLER_0100 *sampler;
   D3D12DDI_HROOTSIGNATURE hRootSignature = make_root_signature();
   D3D12DDI_HDEVICE hDevice = make_device();
   SIZE_T size;

   args_typical();
   priv_reset();
   sink_reset();

   /* 开发板实测的调用次序：先问大小，再建。 */
   size = d3d12_root_signature_calc_private_size(hDevice, &typical_args);
   CHECK(size > 0);
   CHECK(size <= PRIV_BYTES);
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         S_OK);
   CHECK(d3d12_root_signature_live_count() == 1);

   d3d12_root_signature_get_layout(priv_rs(), &layout);
   CHECK(layout.version == D3D12_RSIG_VERSION_1_2);
   CHECK(layout.node_mask == 1);
   CHECK(layout.num_parameters == TYPICAL_PARAMS);
   CHECK(layout.num_static_samplers == 1);
   CHECK(layout.push_constant_dwords == 13);
   CHECK(layout.private_size == size);
   CHECK(layout.flags ==
         D3D12DDI_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT);

   param = d3d12_root_signature_parameter(priv_rs(), 0);
   CHECK(param != NULL && param->type ==
                             D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE);
   CHECK(param != NULL && param->push_constant_offset == 12);
   CHECK(param != NULL && param->dwords == 1);
   CHECK(param != NULL && param->u.table.num_ranges == 2);
   CHECK(param != NULL && param->u.table.first_range == 0);
   /* 两个范围都是 APPEND：第二张表从描述符 8 开始，整张表 10 个描述符。 */
   CHECK(param != NULL && param->u.table.num_descriptors == 10);

   range = d3d12_root_signature_parameter_range(priv_rs(), 0, 0);
   CHECK(range != NULL && range->type == D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV);
   CHECK(range != NULL && range->num_descriptors == 8);
   CHECK(range != NULL && range->table_offset == 0);
   range = d3d12_root_signature_parameter_range(priv_rs(), 0, 1);
   CHECK(range != NULL &&
         range->type == D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER);
   CHECK(range != NULL && range->num_descriptors == 2);
   CHECK(range != NULL && range->table_offset == 8);

   param = d3d12_root_signature_parameter(priv_rs(), 1);
   CHECK(param != NULL &&
         param->type == D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS);
   CHECK(param != NULL && param->push_constant_offset == 4);
   CHECK(param != NULL && param->dwords == 8);
   CHECK(param != NULL && param->u.constants.shader_register == 0);
   CHECK(param != NULL && param->u.constants.num_32bit_values == 8);
   CHECK(param != NULL &&
         param->visibility == D3D12DDI_SHADER_VISIBILITY_PIXEL);

   param = d3d12_root_signature_parameter(priv_rs(), 2);
   CHECK(param != NULL && param->type == D3D12DDI_ROOT_PARAMETER_TYPE_CBV);
   CHECK(param != NULL && param->push_constant_offset == 0);
   CHECK(param != NULL && param->dwords == 2);
   CHECK(param != NULL &&
         param->u.descriptor.flags == D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE);

   param = d3d12_root_signature_parameter(priv_rs(), 3);
   CHECK(param != NULL && param->type == D3D12DDI_ROOT_PARAMETER_TYPE_UAV);
   CHECK(param != NULL && param->push_constant_offset == 2);
   CHECK(param != NULL && param->dwords == 2);
   CHECK(param != NULL && param->u.descriptor.shader_register == 1);
   CHECK(param != NULL && param->u.descriptor.flags ==
                             D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_DATA_VOLATILE);

   /* 两个序号：根描述符是第几个；根常量与表的字序号从根描述符之后起算。
    * 失败时不改写出参。 */
   {
      UINT ordinal = 9;
      UINT word = 9;

      CHECK(!d3d12_root_signature_root_descriptor_index(priv_rs(), 0,
                                                        &ordinal));
      CHECK(ordinal == 9);
      CHECK(d3d12_root_signature_root_constant_word(priv_rs(), 0, &word));
      CHECK(word == 8);

      word = 9;
      CHECK(!d3d12_root_signature_root_descriptor_index(priv_rs(), 1,
                                                        &ordinal));
      CHECK(ordinal == 9);
      CHECK(d3d12_root_signature_root_constant_word(priv_rs(), 1, &word));
      CHECK(word == 0);

      word = 9;
      CHECK(d3d12_root_signature_root_descriptor_index(priv_rs(), 2, &ordinal));
      CHECK(ordinal == 0);
      CHECK(!d3d12_root_signature_root_constant_word(priv_rs(), 2, &word));
      CHECK(word == 9);

      ordinal = 9;
      CHECK(d3d12_root_signature_root_descriptor_index(priv_rs(), 3, &ordinal));
      CHECK(ordinal == 1);
      CHECK(!d3d12_root_signature_root_constant_word(priv_rs(), 3, &word));
      CHECK(word == 9);

      CHECK(!d3d12_root_signature_root_descriptor_index(priv_rs(), 2, NULL));
      CHECK(!d3d12_root_signature_root_constant_word(priv_rs(), 1, NULL));
      CHECK(!d3d12_root_signature_root_descriptor_index(NULL, 2, &ordinal));
      CHECK(ordinal == 1);
      CHECK(!d3d12_root_signature_root_constant_word(NULL, 0, &word));
      CHECK(word == 9);
      CHECK(!d3d12_root_signature_root_descriptor_index(priv_rs(),
                                                        TYPICAL_PARAMS,
                                                        &ordinal));
      CHECK(ordinal == 1);
   }

   /* 下标越界与不是描述符表的参数：查询函数返回 NULL。 */
   CHECK(d3d12_root_signature_parameter(priv_rs(), TYPICAL_PARAMS) == NULL);
   CHECK(d3d12_root_signature_parameter_range(priv_rs(), 1, 0) == NULL);
   CHECK(d3d12_root_signature_parameter_range(priv_rs(), 0, 2) == NULL);

   sampler = d3d12_root_signature_static_sampler(priv_rs(), 0);
   CHECK(sampler != NULL &&
         sampler->Filter == D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR);
   CHECK(sampler != NULL &&
         sampler->AddressU == D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP);
   CHECK(sampler != NULL && sampler->ShaderRegister == 0);
   CHECK(sampler != NULL &&
         sampler->ShaderVisibility == D3D12DDI_SHADER_VISIBILITY_ALL);
   CHECK(d3d12_root_signature_static_sampler(priv_rs(), 1) == NULL);

   /* 静态采样器集合：第 3 套，1 个采样器，经假后端建出。记录里的套号、GPU 地
    * 址、映射与个数逐项核对；查询交出的就是后端建出的集合句柄。 */
   {
      const struct d3d12_fake_backend_bind_call *bind;
      uint8_t expected[D3D12_BIND_HW_DESCRIPTOR_BYTES];
      const unsigned char *mapped;
      size_t i;

      CHECK(d3d12_fake_backend_bind_call_count() == 1);
      bind = d3d12_fake_backend_bind_call(0);
      CHECK(bind != NULL);
      CHECK(bind->name != NULL &&
            strcmp(bind->name, "bind:heap_set_create") == 0);
      CHECK(bind->set_index == D3D12_BIND_SET_STATIC_SAMPLERS);
      CHECK(bind->desc_count == 1);
      CHECK(bind->gpu_address != 0);
      CHECK(bind->cpu_address != NULL);
      CHECK(bind->handle != NULL);
      CHECK(d3d12_root_signature_static_sampler_set(priv_rs()) ==
            bind->handle);

      /* 集合内存的第 0 个 32 字节与编码函数的输出逐字节相同；N 之外的绑定是
       * 清零的空描述符。 */
      CHECK(d3d12_static_sampler_encode(d3d12_fake_rt_test_device(),
                                        &typical_samplers[0], expected));
      mapped = (const unsigned char *)bind->cpu_address;
      CHECK(memcmp(mapped, expected, sizeof(expected)) == 0);
      for (i = sizeof(expected); i < 2 * sizeof(expected); i++)
         CHECK(mapped[i] == 0);
   }

   /* 日志写出版本号、参数数与推常量双字数；集合的建成行每次写。 */
   CHECK(sink_contains("pfnCreateRootSignature: root signature "));
   CHECK(sink_contains("Version=1_2 (0x3) NumParameters=4 "
                       "NumStaticSamplers=1"));
   CHECK(sink_contains("Flags=0x00000001 NodeMask=1, push-constant "
                       "dwords=13/64"));
   CHECK(sink_contains("live=1"));
   CHECK(sink_contains("static sampler set created: set 3, 1 samplers, "
                       "32 bytes"));

   /* 私有内存尾部没有被写到：返回值足够容纳建好的对象。 */
   {
      size_t i;
      int touched = 0;

      for (i = (size_t)size; i < (size_t)size + GUARD_BYTES; i++) {
         if (priv.bytes[i] != GUARD_BYTE)
            touched++;
      }
      CHECK(touched == 0);
   }

   sink_reset();
   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);
   CHECK(sink_contains("pfnDestroyRootSignature: root signature "));
   CHECK(sink_contains("Version=1_2 (0x3) NumParameters=4, live=0"));
   /* 销毁先拆集合：拆除行每次写，假后端收到 heap_set_destroy，句柄就是建立交
    * 出的那一个。 */
   CHECK(sink_contains("static sampler set destroyed: set 3, 1 samplers"));
   {
      const struct d3d12_fake_backend_bind_call *bind;

      CHECK(d3d12_fake_backend_bind_call_count() == 2);
      bind = d3d12_fake_backend_bind_call(1);
      CHECK(bind != NULL);
      CHECK(bind->name != NULL &&
            strcmp(bind->name, "bind:heap_set_destroy") == 0);
      CHECK(bind->handle ==
            d3d12_fake_backend_bind_call(0)->handle);
   }
}

/* ---- 三个版本与空签名 ----------------------------------------------------- */

static void
case_versions(void)
{
   static const UINT versions[] = {
      D3D12_RSIG_VERSION_1_0,
      D3D12_RSIG_VERSION_1_1,
      D3D12_RSIG_VERSION_1_2,
   };
   static const char *const names[] = { "1_0", "1_1", "1_2" };
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   struct d3d12_root_signature_layout layout;
   D3D12DDI_HROOTSIGNATURE hRootSignature = make_root_signature();
   D3D12DDI_HDEVICE hDevice = make_device();
   size_t i;

   for (i = 0; i < sizeof(versions) / sizeof(versions[0]); i++) {
      /* 开发板实测的空签名：1.2 版、0 个参数、0 个静态采样器、Flags=0、
       * NodeMask=1，放在同一次创建里。1.0 与 1.1 的 NodeMask 为 0。 */
      int bind_before;
      int memory_before;

      memset(&rs, 0, sizeof(rs));
      memset(&args, 0, sizeof(args));
      rs.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
      args.Version = versions[i];
      args.pRootSignature_1_2 = &rs;
      if (versions[i] == D3D12_RSIG_VERSION_1_2)
         args.NodeMask = 1;

      backend_reset();
      priv_reset();
      sink_reset();
      bind_before = d3d12_fake_backend_bind_call_count();
      memory_before = d3d12_fake_backend_memory_call_count();
      CHECK(d3d12_root_signature_calc_private_size(hDevice, &args) > 0);
      CHECK(d3d12_root_signature_create(hDevice, &args, hRootSignature) ==
            S_OK);
      CHECK(d3d12_root_signature_live_count() == 1);

      /* 0 个静态采样器：集合、内嵌 GPU 内存与编码三样都不建（开发板实测的内
       * 部空根签名不分配），查询交出空指针。 */
      CHECK(d3d12_fake_backend_bind_call_count() == bind_before);
      CHECK(d3d12_fake_backend_memory_call_count() == memory_before);
      CHECK(d3d12_root_signature_static_sampler_set(priv_rs()) == NULL);

      d3d12_root_signature_get_layout(priv_rs(), &layout);
      CHECK(layout.version == versions[i]);
      CHECK(layout.num_parameters == 0);
      CHECK(layout.num_static_samplers == 0);
      CHECK(layout.push_constant_dwords == 0);
      CHECK(layout.flags == D3D12DDI_ROOT_SIGNATURE_FLAG_NONE);
      CHECK(layout.node_mask ==
            (versions[i] == D3D12_RSIG_VERSION_1_2 ? 1u : 0u));
      {
         UINT ordinal = 5;
         UINT word = 6;

         CHECK(!d3d12_root_signature_root_descriptor_index(priv_rs(), 0,
                                                           &ordinal));
         CHECK(ordinal == 5);
         CHECK(!d3d12_root_signature_root_constant_word(priv_rs(), 0, &word));
         CHECK(word == 6);
      }
      CHECK(sink_contains("NumParameters=0 NumStaticSamplers=0"));
      CHECK(sink_contains(names[i]));

      destroy_root_signature();
      CHECK(d3d12_root_signature_live_count() == 0);
   }
}

/* ---- 两个直接索引标志 ------------------------------------------------------ */

/* 0x400 与 0x800 随根签名记下，查询函数按位交出（1 = 视图、2 = 采样器）；
 * 与 LOCAL_ROOT_SIGNATURE（0x80）同用拒绝。建成行写明 heap_indexing。 */
static void
case_heap_indexing(void)
{
   static const UINT versions[] = {
      D3D12_RSIG_VERSION_1_0,
      D3D12_RSIG_VERSION_1_1,
      D3D12_RSIG_VERSION_1_2,
   };
   D3D12DDI_HROOTSIGNATURE hRootSignature = make_root_signature();
   D3D12DDI_HDEVICE hDevice = make_device();
   UINT i;

   /* 三个版本各建一次：0x400 建出，查询返回 1，建成行写明 views。 */
   for (i = 0; i < sizeof(versions) / sizeof(versions[0]); i++) {
      args_typical();
      typical_args.Version = versions[i];
      typical_rs.Flags = (D3D12DDI_ROOT_SIGNATURE_FLAGS)
         D3D12DDI_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED;
      priv_reset();
      sink_reset();
      CHECK(d3d12_root_signature_create(hDevice, &typical_args,
                                        hRootSignature) == S_OK);
      CHECK(d3d12_root_signature_heap_indexing(priv_rs()) ==
            D3D12_RSIG_HEAP_INDEXED_VIEWS);
      CHECK(sink_contains("heap_indexing=views"));
      destroy_root_signature();
      CHECK(d3d12_root_signature_live_count() == 0);
   }

   /* 0x800：查询返回 2。 */
   args_typical();
   typical_rs.Flags = (D3D12DDI_ROOT_SIGNATURE_FLAGS)
      D3D12DDI_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED;
   priv_reset();
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         S_OK);
   CHECK(d3d12_root_signature_heap_indexing(priv_rs()) ==
         D3D12_RSIG_HEAP_INDEXED_SAMPLERS);
   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);

   /* 0xC00：查询返回 3，建成行写明 views+samplers。 */
   typical_rs.Flags = (D3D12DDI_ROOT_SIGNATURE_FLAGS)0xC00u;
   priv_reset();
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         S_OK);
   CHECK(d3d12_root_signature_heap_indexing(priv_rs()) ==
         (D3D12_RSIG_HEAP_INDEXED_VIEWS | D3D12_RSIG_HEAP_INDEXED_SAMPLERS));
   CHECK(sink_contains("heap_indexing=views+samplers"));
   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);

   /* 与本地根签名同用：三个组合都拒绝，每次只写一行，写明 Flags 与标志名。 */
   {
      static const struct {
         D3D12DDI_ROOT_SIGNATURE_FLAGS flags;
         const char *text;
      } rejected[] = {
         { (D3D12DDI_ROOT_SIGNATURE_FLAGS)0x480u,
           "Flags=0x00000480 combines LOCAL_ROOT_SIGNATURE with "
           "CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED" },
         { (D3D12DDI_ROOT_SIGNATURE_FLAGS)0x880u,
           "Flags=0x00000880 combines LOCAL_ROOT_SIGNATURE with "
           "SAMPLER_HEAP_DIRECTLY_INDEXED" },
         { (D3D12DDI_ROOT_SIGNATURE_FLAGS)0xFFFu,
           "Flags=0x00000fff combines LOCAL_ROOT_SIGNATURE with "
           "CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED and "
           "SAMPLER_HEAP_DIRECTLY_INDEXED" },
      };
      UINT c;

      args_typical();
      for (c = 0; c < sizeof(rejected) / sizeof(rejected[0]); c++) {
         typical_rs.Flags = rejected[c].flags;
         priv_reset();
         sink_reset();
         CHECK(d3d12_root_signature_create(hDevice, &typical_args,
                                           hRootSignature) == E_INVALIDARG);
         CHECK(sink_count(rejected[c].text) == 1);
         CHECK(d3d12_root_signature_live_count() == 0);
      }
   }

   /* 只有本地根签名：保持不变，建出且不带直接索引。 */
   typical_rs.Flags = (D3D12DDI_ROOT_SIGNATURE_FLAGS)
      D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE;
   priv_reset();
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         S_OK);
   CHECK(d3d12_root_signature_heap_indexing(priv_rs()) == 0);
   CHECK(!sink_contains("combines LOCAL_ROOT_SIGNATURE"));
   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);

   /* 不带标志：查询返回 0，建成行写明 none。 */
   typical_rs.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   priv_reset();
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         S_OK);
   CHECK(d3d12_root_signature_heap_indexing(priv_rs()) == 0);
   CHECK(sink_contains("heap_indexing=none"));
   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);

   /* 查询函数传空指针：返回 0。 */
   CHECK(d3d12_root_signature_heap_indexing(NULL) == 0);
}

/* ---- 推常量的 64 双字上限 ------------------------------------------------ */

static D3D12DDI_DESCRIPTOR_RANGE_0013 limit_ranges[1];
static D3D12DDI_ROOT_PARAMETER_0013 limit_params[3];
static D3D12DDI_ROOT_SIGNATURE_0100 limit_rs;
static D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 limit_args;

/* 三个参数：根常量 62 个与一个 CBV 根描述符合计 64 双字；再加一张描述符表就是
 * 65 双字。 */
static void
args_limit(UINT num_params)
{
   memset(limit_ranges, 0, sizeof(limit_ranges));
   limit_ranges[0].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   limit_ranges[0].NumDescriptors = 4;
   limit_ranges[0].OffsetInDescriptorsFromTableStart = 0;

   memset(limit_params, 0, sizeof(limit_params));
   limit_params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   limit_params[0].Constants.Num32BitValues = 62;
   limit_params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   limit_params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   limit_params[1].Descriptor.ShaderRegister = 0;
   limit_params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   limit_params[2].ParameterType =
      D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   limit_params[2].DescriptorTable.NumDescriptorRanges = 1;
   limit_params[2].DescriptorTable.pDescriptorRanges = limit_ranges;
   limit_params[2].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   memset(&limit_rs, 0, sizeof(limit_rs));
   limit_rs.NumParameters = num_params;
   limit_rs.pRootParameters = limit_params;

   memset(&limit_args, 0, sizeof(limit_args));
   limit_args.Version = D3D12_RSIG_VERSION_1_1;
   limit_args.pRootSignature_1_2 = &limit_rs;
}

static void
case_dword_limit(void)
{
   struct d3d12_root_signature_layout layout;
   D3D12DDI_HROOTSIGNATURE hRootSignature = make_root_signature();
   D3D12DDI_HDEVICE hDevice = make_device();

   /* 刚好 64 双字：建成。 */
   args_limit(2);
   priv_reset();
   sink_reset();
   CHECK(d3d12_root_signature_calc_private_size(hDevice, &limit_args) > 0);
   CHECK(d3d12_root_signature_create(hDevice, &limit_args, hRootSignature) ==
         S_OK);
   d3d12_root_signature_get_layout(priv_rs(), &layout);
   CHECK(layout.push_constant_dwords == 64);
   CHECK(sink_contains("push-constant dwords=64/64"));
   /* 62 个根常量在声明里排在 CBV 前面，推常量里 CBV 仍在块首。 */
   {
      const struct d3d12_rsig_parameter *param;
      UINT ordinal = 3;
      UINT word = 3;

      param = d3d12_root_signature_parameter(priv_rs(), 0);
      CHECK(param != NULL && param->push_constant_offset == 2);
      CHECK(param != NULL && param->dwords == 62);
      CHECK(d3d12_root_signature_root_constant_word(priv_rs(), 0, &word));
      CHECK(word == 0);
      CHECK(!d3d12_root_signature_root_descriptor_index(priv_rs(), 0,
                                                        &ordinal));
      CHECK(ordinal == 3);

      param = d3d12_root_signature_parameter(priv_rs(), 1);
      CHECK(param != NULL && param->push_constant_offset == 0);
      CHECK(param != NULL && param->dwords == 2);
      CHECK(d3d12_root_signature_root_descriptor_index(priv_rs(), 1, &ordinal));
      CHECK(ordinal == 0);
      word = 3;
      CHECK(!d3d12_root_signature_root_constant_word(priv_rs(), 1, &word));
      CHECK(word == 3);
   }
   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);

   /* 65 双字：拒绝，原因写明越界的参数与累计双字数。 */
   args_limit(3);
   priv_reset();
   sink_reset();
   CHECK(d3d12_root_signature_calc_private_size(hDevice, &limit_args) == 0);
   CHECK(sink_contains(
      "parameter[2] type=DESCRIPTOR_TABLE takes 1 dwords, the root signature "
      "reaches 65 dwords and exceeds 64"));
   CHECK(d3d12_root_signature_create(hDevice, &limit_args, hRootSignature) ==
         E_INVALIDARG);
   CHECK(d3d12_root_signature_live_count() == 0);

   /* 单个根常量超过 64 个双字也拒绝。 */
   args_limit(1);
   limit_params[0].Constants.Num32BitValues = 65;
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &limit_args, hRootSignature) ==
         E_INVALIDARG);
   CHECK(sink_contains("parameter[0] Num32BitValues=65 is not in 1..64"));
   CHECK(d3d12_root_signature_live_count() == 0);
}

/* ---- 校验：每一项各一次 --------------------------------------------------- */

static void
case_invalid(void)
{
   D3D12DDI_HROOTSIGNATURE hRootSignature = make_root_signature();
   D3D12DDI_HROOTSIGNATURE hNull;
   D3D12DDI_HDEVICE hDevice = make_device();
   D3D12DDI_HDEVICE hNullDevice;

   args_typical();
   priv_reset();
   memset(&hNull, 0, sizeof(hNull));
   memset(&hNullDevice, 0, sizeof(hNullDevice));

   /* 参数结构为空：先问大小回 0，再建时拒绝。 */
   sink_reset();
   CHECK(d3d12_root_signature_calc_private_size(hDevice, NULL) == 0);
   CHECK(sink_contains("pfnCalcPrivateRootSignatureSize: invalid argument: "
                       "pArgs is NULL"));
   CHECK(d3d12_root_signature_create(hDevice, NULL, hRootSignature) ==
         E_INVALIDARG);
   CHECK(sink_contains("pfnCreateRootSignature: invalid argument: pArgs is "
                       "NULL"));

   /* 句柄为空。 */
   sink_reset();
   CHECK(d3d12_root_signature_create(hNullDevice, &typical_args,
                                    hRootSignature) == E_INVALIDARG);
   CHECK(sink_contains("hDevice is NULL"));
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hNull) ==
         E_INVALIDARG);
   CHECK(sink_contains("hRootSignature.pDrvPrivate is NULL"));

   /* 版本：头文件之外的取值与 0。 */
   sink_reset();
   typical_args.Version = 0x4;
   CHECK(d3d12_root_signature_calc_private_size(hDevice, &typical_args) == 0);
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         E_INVALIDARG);
   CHECK(sink_contains("pArgs->Version=0x00000004 is not 1_0 (0x1), 1_1 (0x2) "
                       "or 1_2 (0x3)"));
   /* 第二个取值不再写：问大小与创建是两个调用点，各写一行，此后只计数。 */
   typical_args.Version = 0x0;
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         E_INVALIDARG);
   CHECK(sink_count("is not 1_0 (0x1)") == 2);

   /* 根签名指针为空。 */
   args_typical();
   typical_args.pRootSignature_1_2 = NULL;
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         E_INVALIDARG);
   CHECK(sink_contains("pArgs->pRootSignature_1_2 is NULL"));

   /* 参数个数超过 64；参数数组为空。 */
   args_typical();
   typical_rs.NumParameters = D3D12_RSIG_MAX_PARAMETERS + 1;
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         E_INVALIDARG);
   CHECK(sink_contains("NumParameters=65 exceeds 64"));

   args_typical();
   typical_rs.pRootParameters = NULL;
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         E_INVALIDARG);
   CHECK(sink_contains("pRootParameters is NULL but NumParameters=4"));

   /* 静态采样器：个数超过上限；数组为空。 */
   args_typical();
   typical_rs.NumStaticSamplers = D3D12_RSIG_MAX_STATIC_SAMPLERS + 1;
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         E_INVALIDARG);
   CHECK(sink_contains("NumStaticSamplers=2033 exceeds 2032"));

   args_typical();
   typical_rs.pStaticSamplers = NULL;
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         E_INVALIDARG);
   CHECK(sink_contains("pStaticSamplers is NULL but NumStaticSamplers=1"));

   /* 参数类型：头文件之外的值。 */
   args_typical();
   typical_params[3].ParameterType = (D3D12DDI_ROOT_PARAMETER_TYPE)5;
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         E_INVALIDARG);
   CHECK(sink_contains("parameter[3] ParameterType=5 is not one of "
                       "DESCRIPTOR_TABLE (0) .. UAV (4)"));

   /* 可见性：头文件之外的值。 */
   args_typical();
   typical_params[0].ShaderVisibility = (D3D12DDI_SHADER_VISIBILITY)8;
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         E_INVALIDARG);
   CHECK(sink_contains("parameter[0] ShaderVisibility=8 is not one of "
                       "ALL (0) .. MESH (7)"));

   /* 描述符表的范围数组为空；范围类型越界。 */
   args_typical();
   typical_params[0].DescriptorTable.pDescriptorRanges = NULL;
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         E_INVALIDARG);
   CHECK(sink_contains("parameter[0] pDescriptorRanges is NULL but "
                       "NumDescriptorRanges=2"));

   args_typical();
   typical_ranges[1].RangeType = (D3D12DDI_DESCRIPTOR_RANGE_TYPE)4;
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         E_INVALIDARG);
   CHECK(sink_contains("parameter[0] range[1] RangeType=4 is not one of "
                       "SRV (0) .. SAMPLER (3)"));

   /* 根常量个数为 0。 */
   args_typical();
   typical_params[1].Constants.Num32BitValues = 0;
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         E_INVALIDARG);
   CHECK(sink_contains("parameter[1] Num32BitValues=0 is not in 1..64"));

   /* 静态采样器的可见性越界。 */
   args_typical();
   typical_samplers[0].ShaderVisibility = (D3D12DDI_SHADER_VISIBILITY)8;
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         E_INVALIDARG);
   CHECK(sink_contains("static sampler[0] ShaderVisibility=8 is not one of "
                       "ALL (0) .. MESH (7)"));

   /* 每次失败都不改变存活数。 */
   CHECK(d3d12_root_signature_live_count() == 0);
}

/* ---- 头文件之外的值只写一行，不拒绝 -------------------------------------- */

static void
case_tolerated(void)
{
   D3D12DDI_HROOTSIGNATURE hRootSignature = make_root_signature();
   D3D12DDI_HDEVICE hDevice = make_device();
   struct d3d12_root_signature_layout layout;

   /* 根签名的未知标志位：建出，写一行。 */
   args_typical();
   typical_rs.Flags = (D3D12DDI_ROOT_SIGNATURE_FLAGS)0xFFFFF000u;
   priv_reset();
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         S_OK);
   CHECK(sink_contains("unknown Flags 0xfffff000 (known 0x00000fff), "
                       "continuing"));
   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);

   /* 1.0 版不看范围与描述符上的 Flags：填上也不写未知标志位的行。 */
   args_typical();
   typical_args.Version = D3D12_RSIG_VERSION_1_0;
   typical_ranges[0].Flags = (D3D12DDI_DESCRIPTOR_RANGE_FLAGS)0xFFFFFFFFu;
   typical_params[2].Descriptor.Flags =
      (D3D12DDI_ROOT_DESCRIPTOR_FLAGS)0xFFFFFFFFu;
   priv_reset();
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         S_OK);
   CHECK(!sink_contains("unknown Flags"));
   d3d12_root_signature_get_layout(priv_rs(), &layout);
   CHECK(layout.version == D3D12_RSIG_VERSION_1_0);
   CHECK(layout.push_constant_dwords == 13);
   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);

   /* 1.1 版起核对范围与描述符的标志位：未知位只写一行，仍然建出。 */
   args_typical();
   typical_args.Version = D3D12_RSIG_VERSION_1_1;
   typical_ranges[0].Flags = (D3D12DDI_DESCRIPTOR_RANGE_FLAGS)0xFFFFFFFFu;
   typical_params[3].Descriptor.Flags = (D3D12DDI_ROOT_DESCRIPTOR_FLAGS)0x1;
   priv_reset();
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         S_OK);
   CHECK(sink_contains("parameter[0] range[0] has unknown Flags 0xffffffff "
                       "(known 0x0001000f), continuing"));
   CHECK(sink_contains("parameter[3] has unknown Flags 0x00000001 "
                       "(known 0x0000000e), continuing"));
   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);

   /* 无界范围：记下整张表为无界，只写一行，仍然建出。 */
   args_typical();
   typical_ranges[1].NumDescriptors = D3D12_RSIG_APPEND;
   priv_reset();
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args, hRootSignature) ==
         S_OK);
   CHECK(sink_contains("parameter[0] range[1] NumDescriptors=0xffffffff is an "
                       "unbounded range"));
   CHECK(d3d12_root_signature_parameter_range(priv_rs(), 0, 1) != NULL);
   CHECK(d3d12_root_signature_parameter(priv_rs(), 0)->u.table.num_descriptors
         == D3D12_RSIG_APPEND);
   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);
}

/* ---- 单独一类与三段交错 -------------------------------------------------- */

/* 一个根参数单独成段时，起点是 0。descriptor 为真时它是根描述符。可见性取
 * ALL（0），范围与根签名的 Flags 取 NONE。 */
static void
check_single(D3D12DDI_ROOT_PARAMETER_TYPE type, UINT dwords, bool descriptor)
{
   D3D12DDI_DESCRIPTOR_RANGE_0013 range;
   D3D12DDI_ROOT_PARAMETER_0013 param;
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   const struct d3d12_rsig_parameter *got;
   UINT ordinal = 11;
   UINT word = 13;

   memset(&range, 0, sizeof(range));
   range.RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   range.NumDescriptors = 1;
   range.OffsetInDescriptorsFromTableStart = 0;
   range.Flags = D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_NONE;

   memset(&param, 0, sizeof(param));
   param.ParameterType = type;
   param.ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   if (type == D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
      param.DescriptorTable.NumDescriptorRanges = 1;
      param.DescriptorTable.pDescriptorRanges = &range;
   } else if (type == D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
      param.Constants.Num32BitValues = dwords;
      param.Constants.ShaderRegister = 0;
   } else {
      param.Descriptor.ShaderRegister = 0;
      param.Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
   }

   memset(&rs, 0, sizeof(rs));
   rs.NumParameters = 1;
   rs.pRootParameters = &param;
   rs.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &rs;
   args.NodeMask = 1;

   priv_reset();
   sink_reset();
   CHECK(d3d12_root_signature_calc_private_size(make_device(), &args) > 0);
   CHECK(d3d12_root_signature_create(make_device(), &args,
                                    make_root_signature()) == S_OK);
   got = d3d12_root_signature_parameter(priv_rs(), 0);
   CHECK(got != NULL && got->push_constant_offset == 0);
   CHECK(got != NULL && got->dwords == dwords);
   if (descriptor) {
      CHECK(d3d12_root_signature_root_descriptor_index(priv_rs(), 0, &ordinal));
      CHECK(ordinal == 0);
      CHECK(!d3d12_root_signature_root_constant_word(priv_rs(), 0, &word));
      CHECK(word == 13);
   } else {
      CHECK(!d3d12_root_signature_root_descriptor_index(priv_rs(), 0,
                                                        &ordinal));
      CHECK(ordinal == 11);
      CHECK(d3d12_root_signature_root_constant_word(priv_rs(), 0, &word));
      CHECK(word == 0);
   }
   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);
}

/* 声明次序：表、根常量 3 个、CBV、表、UAV。三段起点不按声明次序。
 * 另测两个根常量相接：第二个的字序号等于第一个的双字数。 */
static void
case_segments(void)
{
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[2];
   D3D12DDI_ROOT_PARAMETER_0013 params[5];
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   const struct d3d12_rsig_parameter *param;
   struct d3d12_root_signature_layout layout;
   UINT ordinal = 0;
   UINT word = 0;

   check_single(D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, 1, false);
   check_single(D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, 4, false);
   check_single(D3D12DDI_ROOT_PARAMETER_TYPE_CBV, 2, true);
   check_single(D3D12DDI_ROOT_PARAMETER_TYPE_SRV, 2, true);
   check_single(D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 2, true);

   memset(ranges, 0, sizeof(ranges));
   ranges[0].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV;
   ranges[0].NumDescriptors = 1;
   ranges[0].Flags = D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_NONE;
   ranges[1].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV;
   ranges[1].NumDescriptors = 1;
   ranges[1].BaseShaderRegister = 1;
   ranges[1].Flags = D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_NONE;

   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[0].DescriptorTable.NumDescriptorRanges = 1;
   params[0].DescriptorTable.pDescriptorRanges = &ranges[0];
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[1].Constants.Num32BitValues = 3;
   params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[2].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   params[2].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
   params[2].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[3].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[3].DescriptorTable.NumDescriptorRanges = 1;
   params[3].DescriptorTable.pDescriptorRanges = &ranges[1];
   params[3].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[4].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   params[4].Descriptor.ShaderRegister = 2;
   params[4].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
   params[4].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   memset(&rs, 0, sizeof(rs));
   rs.NumParameters = 5;
   rs.pRootParameters = params;
   rs.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_1;
   args.pRootSignature_1_2 = &rs;

   priv_reset();
   sink_reset();
   CHECK(d3d12_root_signature_create(make_device(), &args,
                                    make_root_signature()) == S_OK);
   d3d12_root_signature_get_layout(priv_rs(), &layout);
   CHECK(layout.push_constant_dwords == 9);

   param = d3d12_root_signature_parameter(priv_rs(), 2);
   CHECK(param != NULL && param->push_constant_offset == 0);
   CHECK(d3d12_root_signature_root_descriptor_index(priv_rs(), 2, &ordinal));
   CHECK(ordinal == 0);
   param = d3d12_root_signature_parameter(priv_rs(), 4);
   CHECK(param != NULL && param->push_constant_offset == 2);
   CHECK(d3d12_root_signature_root_descriptor_index(priv_rs(), 4, &ordinal));
   CHECK(ordinal == 1);

   param = d3d12_root_signature_parameter(priv_rs(), 1);
   CHECK(param != NULL && param->push_constant_offset == 4);
   CHECK(param != NULL && param->dwords == 3);
   CHECK(d3d12_root_signature_root_constant_word(priv_rs(), 1, &word));
   CHECK(word == 0);

   param = d3d12_root_signature_parameter(priv_rs(), 0);
   CHECK(param != NULL && param->push_constant_offset == 7);
   CHECK(d3d12_root_signature_root_constant_word(priv_rs(), 0, &word));
   CHECK(word == 3);
   param = d3d12_root_signature_parameter(priv_rs(), 3);
   CHECK(param != NULL && param->push_constant_offset == 8);
   CHECK(d3d12_root_signature_root_constant_word(priv_rs(), 3, &word));
   CHECK(word == 4);
   CHECK(d3d12_root_signature_parameter_range(priv_rs(), 0, 0) != NULL);
   CHECK(d3d12_root_signature_parameter_range(priv_rs(), 3, 0) != NULL);
   CHECK(d3d12_root_signature_parameter(priv_rs(), 0)->u.table.first_range ==
         0);
   CHECK(d3d12_root_signature_parameter(priv_rs(), 3)->u.table.first_range ==
         1);

   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);

   /* 两个根常量相接，中间没有根描述符：字序号就是绝对起点。 */
   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[0].Constants.Num32BitValues = 2;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[1].Constants.Num32BitValues = 5;
   params[1].Constants.ShaderRegister = 1;
   params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   rs.NumParameters = 2;
   priv_reset();
   sink_reset();
   CHECK(d3d12_root_signature_create(make_device(), &args,
                                    make_root_signature()) == S_OK);
   CHECK(d3d12_root_signature_root_constant_word(priv_rs(), 0, &word));
   CHECK(word == 0);
   CHECK(d3d12_root_signature_parameter(priv_rs(), 0)->push_constant_offset ==
         0);
   CHECK(d3d12_root_signature_root_constant_word(priv_rs(), 1, &word));
   CHECK(word == 2);
   CHECK(d3d12_root_signature_parameter(priv_rs(), 1)->push_constant_offset ==
         2);
   CHECK(d3d12_root_signature_parameter(priv_rs(), 1)->dwords == 5);
   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);
}

/* ---- 静态采样器集合：私有内存的大小与集合内存的字节 ----------------------- */

static SIZE_T
align16_size(SIZE_T value)
{
   return (value + 15u) & ~(SIZE_T)15u;
}

/* 第 n 个静态采样器的描述：过滤与边框色按下标变化，编码逐个不同。其余字段取
 * 头文件枚举的固定取值。 */
static void
counted_sampler(D3D12DDI_STATIC_SAMPLER_0100 *desc, UINT n)
{
   memset(desc, 0, sizeof(*desc));
   desc->Filter = (n & 1) != 0 ? D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR
                               : D3D12DDI_FILTER_MIN_MAG_MIP_POINT;
   desc->AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   desc->AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   desc->AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   desc->MaxAnisotropy = 1;
   desc->ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER;
   desc->BorderColor = (D3D12DDI_STATIC_BORDER_COLOR)(n % 3);
   desc->MinLOD = 0.0f;
   desc->MaxLOD = 3.402823466e+38f;
   desc->ShaderRegister = n;
   desc->RegisterSpace = 0;
   desc->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
}

/* 带个数为 num_static_samplers 的签名（0 个根参数）。1.2 版、NodeMask=1。 */
static void
args_counted(D3D12DDI_STATIC_SAMPLER_0100 *samplers, UINT num_static_samplers,
             D3D12DDI_ROOT_SIGNATURE_0100 *rs,
             D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 *args)
{
   UINT i;

   for (i = 0; i < num_static_samplers; i++)
      counted_sampler(&samplers[i], i);

   memset(rs, 0, sizeof(*rs));
   rs->NumStaticSamplers = num_static_samplers;
   rs->pStaticSamplers = samplers;
   rs->Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(args, 0, sizeof(*args));
   args->Version = D3D12_RSIG_VERSION_1_2;
   args->pRootSignature_1_2 = rs;
   args->NodeMask = 1;
}

/* 0 个静态采样器时私有内存只有对象头（全部三段为 0，也没有内嵌堆存储），它
 * 就是带 N 个采样器时各段布局的基准。带 N 个时：基准加静态采样器表，16 字节
 * 对齐之后加内嵌堆的存储。集合内存的第 i × 32 字节与第 i 个采样器的编码逐字
 * 节相同。 */
static void
case_static_counts(void)
{
   D3D12DDI_STATIC_SAMPLER_0100 *samplers;
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   D3D12DDI_HROOTSIGNATURE hRootSignature = make_root_signature();
   D3D12DDI_HDEVICE hDevice = make_device();
   struct d3d12_root_signature_layout layout;
   static const UINT counts[] = { 1, D3D12_RSIG_MAX_STATIC_SAMPLERS };
   SIZE_T base;
   UINT c;

   /* 基准：开发板实测的内部空根签名（0 参数、0 静态采样器）。 */
   args_counted(NULL, 0, &rs, &args);
   priv_reset();
   sink_reset();
   base = d3d12_root_signature_calc_private_size(hDevice, &args);
   CHECK(base > 0);
   CHECK(d3d12_root_signature_create(hDevice, &args, hRootSignature) == S_OK);
   d3d12_root_signature_get_layout(priv_rs(), &layout);
   CHECK(layout.private_size == base);
   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);

   samplers = (D3D12DDI_STATIC_SAMPLER_0100 *)malloc(
      (size_t)D3D12_RSIG_MAX_STATIC_SAMPLERS *
      sizeof(D3D12DDI_STATIC_SAMPLER_0100));
   CHECK(samplers != NULL);
   if (samplers == NULL)
      return;

   for (c = 0; c < sizeof(counts) / sizeof(counts[0]); c++) {
      UINT num = counts[c];
      const struct d3d12_fake_backend_bind_call *bind;
      SIZE_T expected;
      SIZE_T size;
      UINT i;

      args_counted(samplers, num, &rs, &args);
      expected = align16_size(base + num * sizeof(D3D12DDI_STATIC_SAMPLER_0100)) +
                 d3d12_heap_private_size();

      backend_reset();
      priv_reset();
      sink_reset();
      size = d3d12_root_signature_calc_private_size(hDevice, &args);
      CHECK(size == expected);
      CHECK(d3d12_root_signature_create(hDevice, &args, hRootSignature) ==
            S_OK);
      d3d12_root_signature_get_layout(priv_rs(), &layout);
      CHECK(layout.private_size == expected);

      /* 静态采样器的内嵌 GPU 内存是驱动内部的内存（根签名不是可驻留对象，
       * 运行时不驻留它）：导入时不交 runtime_residency，由 kmod 在第一次映射时
       * 驻留。 */
      {
         const struct d3d12_fake_backend_memory_call *import =
            d3d12_fake_backend_memory_call(0);

         CHECK(import != NULL && import->name != NULL &&
               strcmp(import->name, "memory:import") == 0);
         CHECK(import != NULL && !import->runtime_residency);
         CHECK(sink_contains("residency=kmod"));
      }

      /* 集合：第 3 套，N 个采样器，GPU 地址与映射来自内嵌 GPU 内存。 */
      CHECK(d3d12_fake_backend_bind_call_count() == 1);
      bind = d3d12_fake_backend_bind_call(0);
      CHECK(bind != NULL);
      CHECK(bind->name != NULL &&
            strcmp(bind->name, "bind:heap_set_create") == 0);
      CHECK(bind->set_index == D3D12_BIND_SET_STATIC_SAMPLERS);
      CHECK(bind->desc_count == num);
      CHECK(bind->gpu_address != 0);
      CHECK(bind->cpu_address != NULL);
      CHECK(d3d12_root_signature_static_sampler_set(priv_rs()) ==
            bind->handle);

      /* 第 i × 32 字节与第 i 个采样器的编码逐字节相同。 */
      for (i = 0; i < num; i++) {
         uint8_t expected_bytes[D3D12_BIND_HW_DESCRIPTOR_BYTES];
         const unsigned char *slot =
            (const unsigned char *)bind->cpu_address +
            (size_t)i * D3D12_BIND_HW_DESCRIPTOR_BYTES;

         CHECK(d3d12_static_sampler_encode(d3d12_fake_rt_test_device(),
                                           &samplers[i], expected_bytes));
         CHECK(memcmp(slot, expected_bytes, sizeof(expected_bytes)) == 0);
      }
      {
         /* N 之外的第一个 32 字节仍是清零的空描述符。 */
         const unsigned char *slot =
            (const unsigned char *)bind->cpu_address +
            (size_t)num * D3D12_BIND_HW_DESCRIPTOR_BYTES;
         UINT j;

         for (j = 0; j < D3D12_BIND_HW_DESCRIPTOR_BYTES; j++)
            CHECK(slot[j] == 0);
      }

      CHECK(sink_contains("static sampler set created: set 3, "
                          "1 samplers, 32 bytes") == (num == 1));
      if (num == D3D12_RSIG_MAX_STATIC_SAMPLERS)
         CHECK(sink_contains("static sampler set created: set 3, "
                             "2032 samplers, 65024 bytes"));

      sink_reset();
      destroy_root_signature();
      CHECK(d3d12_root_signature_live_count() == 0);
      CHECK(d3d12_fake_backend_bind_call_count() == 2);
      bind = d3d12_fake_backend_bind_call(1);
      CHECK(bind != NULL);
      CHECK(bind->name != NULL &&
            strcmp(bind->name, "bind:heap_set_destroy") == 0);
   }

   free(samplers);
}

/* ---- 建立中途失败的收尾 ---------------------------------------------------- */

/* 失败收尾的公共核对：存活数不变、集合没有建出、私有内存哨兵未被写到。 */
static int
failure_clean(SIZE_T size)
{
   size_t i;

   if (d3d12_root_signature_live_count() != 0)
      return 0;
   if (d3d12_fake_backend_bind_call_count() != 0)
      return 0;
   for (i = (size_t)size; i < (size_t)size + GUARD_BYTES; i++) {
      if (priv.bytes[i] != GUARD_BYTE)
         return 0;
   }
   return 1;
}

/* 四类失败各一次：内存分配失败与映射失败回 E_OUTOFMEMORY（原始 HRESULT 写进
 * 日志），设备没有按架构函数表回 E_FAIL（在建内存之前），集合建立失败回
 * E_FAIL。每次内嵌 GPU 内存都交回：销毁集合（没有建成时不调）、解除映射与销
 * 毁内嵌堆按相反次序发生。 */
static void
case_static_failures(void)
{
   D3D12DDI_HROOTSIGNATURE hRootSignature = make_root_signature();
   D3D12DDI_HDEVICE hDevice = make_device();
   SIZE_T size;

   /* 上一组用例留下的调用记录清零：失败收尾核对集合没有建出。 */
   backend_reset();

   /* 内存分配失败：后端导入交回 E_OUTOFMEMORY。 */
   args_typical();
   size = d3d12_root_signature_calc_private_size(hDevice, &typical_args);
   CHECK(size > 0);
   d3d12_fake_backend_fail_memory_import(E_OUTOFMEMORY);
   priv_reset();
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args,
                                     hRootSignature) == E_OUTOFMEMORY);
   CHECK(failure_clean(size));
   CHECK(sink_contains("pfnCreateRootSignature: root signature"));
   CHECK(sink_contains("embedded heap create failed (HRESULT 0x8007000e)"));
   CHECK(sink_contains("embedded GPU memory for 1 static samplers is not "
                       "created (HRESULT 0x8007000e), return E_OUTOFMEMORY "
                       "(0x8007000e)"));
   backend_reset();

   /* 映射失败：后端映射交回 E_FAIL，内嵌堆解除映射并销毁。 */
   args_typical();
   d3d12_fake_backend_fail_memory_map(E_FAIL);
   priv_reset();
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args,
                                     hRootSignature) == E_OUTOFMEMORY);
   CHECK(failure_clean(size));
   CHECK(sink_contains("map failed (HRESULT 0x80004005), the embedded heap "
                       "is released"));
   CHECK(sink_contains("embedded GPU memory for 1 static samplers is not "
                       "created (HRESULT 0x80004005), return E_OUTOFMEMORY "
                       "(0x8007000e)"));
   backend_reset();

   /* 设备没有按架构函数表：编码要 pack_sampler，在建内存之前回 E_FAIL。 */
   {
      struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
      const struct d3d12_arch_funcs *saved = dev->arch_funcs;

      args_typical();
      dev->arch_funcs = NULL;
      priv_reset();
      sink_reset();
      CHECK(d3d12_root_signature_create(hDevice, &typical_args,
                                        hRootSignature) == E_FAIL);
      dev->arch_funcs = saved;
      CHECK(failure_clean(size));
      CHECK(sink_contains("cannot build the static sampler set: arch table"));
      CHECK(sink_contains("return E_FAIL (0x80004005)"));
      backend_reset();
   }

   /* 集合建立失败：假后端第 1 次 heap_set_create 交回 E_FAIL，编码与映射已经
    * 完成，收尾把内嵌 GPU 内存交回。 */
   args_typical();
   d3d12_fake_backend_fail_heap_set_create(1, E_FAIL);
   priv_reset();
   sink_reset();
   CHECK(d3d12_root_signature_create(hDevice, &typical_args,
                                     hRootSignature) == E_FAIL);
   /* 失败的那一次建立也记进调用记录（句柄为空），所以记录是 1 条。 */
   CHECK(d3d12_fake_backend_bind_call_count() == 1);
   CHECK(d3d12_fake_backend_bind_call(0)->handle == NULL);
   CHECK(d3d12_root_signature_live_count() == 0);
   {
      size_t i;

      for (i = (size_t)size; i < (size_t)size + GUARD_BYTES; i++)
         CHECK(priv.bytes[i] == GUARD_BYTE);
   }
   CHECK(sink_contains("static sampler set create failed (HRESULT "
                       "0x80004005): set 3, 1 samplers"));
   backend_reset();
}

/* ---- 静态采样器的表外取值 -------------------------------------------------- */

/* 建一次 typical 签名，须建成；建成后拆掉，存活数回到 0。 */
static void
create_typical_ok(D3D12DDI_HDEVICE hDevice,
                  D3D12DDI_HROOTSIGNATURE hRootSignature)
{
   HRESULT hr;

   priv_reset();
   hr = d3d12_root_signature_create(hDevice, &typical_args, hRootSignature);
   CHECK(hr == S_OK);
   CHECK(sink_contains("static sampler set created: set 3, 1 samplers"));
   if (hr == S_OK)
      destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);
   backend_reset();
}

/* 静态采样器的表外取值不使根签名建不成（运行时先校验这些字段，驱动拒绝会使
 * 运行时移除设备）：换成缺省值，每个字段写一行原因（寄存器、空间、字段与原
 * 值），同一字段只写第一次。用例在各次之间不清"只写一次"的记录，与开发板上
 * 同一进程先后建 cs_tex_static 与 gsh_res 两个根签名的情形相同。最后按开发板
 * 实测的输入（gsh_res 的形状：点过滤、MaxAnisotropy=0；-tex 的各向异性过滤、
 * ComparisonFunc=0）各建一次，须建成且不写原因。 */
static void
case_static_fixups(void)
{
   D3D12DDI_HROOTSIGNATURE hRootSignature = make_root_signature();
   D3D12DDI_HDEVICE hDevice = make_device();
   int k;

   backend_reset();
   sink_reset();
   /* 边框色 5：两次都建成，原因行只在第一次写。 */
   for (k = 0; k < 2; k++) {
      args_typical();
      typical_samplers[0].BorderColor = (D3D12DDI_STATIC_BORDER_COLOR)5;
      create_typical_ok(hDevice, hRootSignature);
   }
   CHECK(sink_count("static sampler register 0 space 0: BorderColor=5 (0x5) "
                    "is not a static border color, TRANSPARENT_BLACK is "
                    "used") == 1);
   CHECK(!sink_contains("rejected"));

   /* 各向异性过滤带 17：钳到 16，不写原因。寄存器 7、空间 2。 */
   sink_reset();
   args_typical();
   typical_samplers[0].Filter = D3D12DDI_FILTER_ANISOTROPIC;
   typical_samplers[0].MaxAnisotropy = 17;
   typical_samplers[0].ShaderRegister = 7;
   typical_samplers[0].RegisterSpace = 2;
   create_typical_ok(hDevice, hRootSignature);
   CHECK(!sink_contains("MaxAnisotropy=17"));

   /* 比较过滤带 9：按从不，写一行原因。 */
   sink_reset();
   args_typical();
   typical_samplers[0].Filter = D3D12DDI_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR;
   typical_samplers[0].ComparisonFunc = (D3D12DDI_COMPARISON_FUNC)9;
   create_typical_ok(hDevice, hRootSignature);
   CHECK(sink_count("ComparisonFunc=9 (0x9) is not in 1..8 with a comparison "
                    "filter, NEVER is used") == 1);

   /* 开发板实测的输入：点过滤、MaxAnisotropy=0 的静态采样器。 */
   sink_reset();
   args_typical();
   typical_samplers[0].Filter = D3D12DDI_FILTER_MIN_MAG_MIP_POINT;
   typical_samplers[0].MaxAnisotropy = 0;
   create_typical_ok(hDevice, hRootSignature);
   CHECK(!sink_contains("is used"));

   /* 开发板实测的输入：-tex 的采样器子测试里根签名的第一个静态采样器，各向异性
    * 过滤、三种寻址重复、MaxAnisotropy=16、ComparisonFunc=0。过滤不带比较时不读
    * 比较函数。 */
   sink_reset();
   args_typical();
   typical_samplers[0].Filter = D3D12DDI_FILTER_ANISOTROPIC;
   typical_samplers[0].AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   typical_samplers[0].AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   typical_samplers[0].AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   typical_samplers[0].MaxAnisotropy = 16;
   typical_samplers[0].ComparisonFunc = (D3D12DDI_COMPARISON_FUNC)0;
   create_typical_ok(hDevice, hRootSignature);
   CHECK(!sink_contains("ComparisonFunc=0"));
}

/* ---- 描述符表的范围个数 ---------------------------------------------------- */

/* 一张表的范围个数没有上限（d3d12umddi.h 的 D3D12DDI_ROOT_DESCRIPTOR_TABLE_0013
 * 只有个数与指针，vkd3d-proton 也只遍历）：一张表 100 个范围（按寄存器逐个列
 * 的大表，每个范围 1 个 SRV、紧随前一个）建成，私有内存按 64 位分段算出、哨兵
 * 未被写到，第 99 个范围的表内起点是 99。累计的范围个数放不进 UINT 时（第一张
 * 表 2 个、第二张表 0xFFFFFFFE 个）在读第二张表的范围之前回 E_OUTOFMEMORY，
 * 求大小回 0，原因写出参数序号、个数与累计值。 */
static void
case_many_ranges(void)
{
   static D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[100];
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   D3D12DDI_HROOTSIGNATURE hRootSignature = make_root_signature();
   D3D12DDI_HDEVICE hDevice = make_device();
   const struct d3d12_rsig_parameter *param;
   const struct d3d12_rsig_range *range;
   SIZE_T size;
   size_t i;
   HRESULT hr;

   memset(ranges, 0, sizeof(ranges));
   for (i = 0; i < 100; i++) {
      ranges[i].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
      ranges[i].NumDescriptors = 1;
      ranges[i].BaseShaderRegister = (UINT)i;
      ranges[i].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   }
   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[0].DescriptorTable.NumDescriptorRanges = 100;
   params[0].DescriptorTable.pDescriptorRanges = ranges;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   memset(&rs, 0, sizeof(rs));
   rs.NumParameters = 1;
   rs.pRootParameters = params;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_1;
   args.pRootSignature_1_2 = &rs;
   args.NodeMask = 1;

   backend_reset();
   priv_reset();
   sink_reset();
   size = d3d12_root_signature_calc_private_size(hDevice, &args);
   CHECK(size > 100 * sizeof(struct d3d12_rsig_range));
   CHECK(size <= PRIV_BYTES);
   hr = d3d12_root_signature_create(hDevice, &args, hRootSignature);
   CHECK(hr == S_OK);
   if (hr == S_OK) {
      param = d3d12_root_signature_parameter(priv_rs(), 0);
      CHECK(param != NULL && param->u.table.num_ranges == 100);
      CHECK(param != NULL && param->u.table.num_descriptors == 100);
      range = d3d12_root_signature_parameter_range(priv_rs(), 0, 99);
      CHECK(range != NULL && range->table_offset == 99);
      CHECK(range != NULL && range->base_shader_register == 99);
      CHECK(d3d12_root_signature_parameter_range(priv_rs(), 0, 100) == NULL);
      for (i = (size_t)size; i < (size_t)size + GUARD_BYTES; i++)
         CHECK(priv.bytes[i] == GUARD_BYTE);
      destroy_root_signature();
   }
   CHECK(!sink_contains("NumDescriptorRanges=100"));
   CHECK(d3d12_root_signature_live_count() == 0);

   /* 累计个数超出 UINT：第二张表的范围数组只有 1 个元素，按个数读就会越界；
    * 回 E_OUTOFMEMORY 说明在读它之前就停下。 */
   params[0].DescriptorTable.NumDescriptorRanges = 2;
   params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[1].DescriptorTable.NumDescriptorRanges = 0xFFFFFFFEu;
   params[1].DescriptorTable.pDescriptorRanges = &ranges[0];
   params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   rs.NumParameters = 2;
   priv_reset();
   sink_reset();
   CHECK(d3d12_root_signature_calc_private_size(hDevice, &args) == 0);
   CHECK(d3d12_root_signature_create(hDevice, &args, hRootSignature) ==
         E_OUTOFMEMORY);
   CHECK(sink_contains("parameter[1] NumDescriptorRanges=4294967294 brings "
                       "the descriptor ranges to 4294967296, which does not "
                       "fit in UINT, return E_OUTOFMEMORY (0x8007000e)"));
   CHECK(d3d12_root_signature_live_count() == 0);
   backend_reset();
}

/* ---- 销毁的空句柄与按区填表 ---------------------------------------------- */

static void
case_destroy_and_area(void)
{
   D3D12DDI_HROOTSIGNATURE hNull;
   D3D12DDI_DEVICE_FUNCS_CORE_0109 core;
   struct d3d12_ddi_tables tables;

   args_typical();
   memset(&hNull, 0, sizeof(hNull));
   priv_reset();
   sink_reset();
   d3d12_root_signature_destroy(make_device(), hNull);
   CHECK(sink_contains("pfnDestroyRootSignature: invalid argument: "
                       "hRootSignature is NULL"));
   /* 空句柄不减计数：先建一个，再销毁空句柄，存活数仍为 1。 */
   CHECK(d3d12_root_signature_create(make_device(), &typical_args,
                                    make_root_signature()) == S_OK);
   d3d12_root_signature_destroy(make_device(), hNull);
   CHECK(d3d12_root_signature_live_count() == 1);
   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);

   /* 按区填表：三个设备核心表项换成实现。 */
   memset(&core, 0, sizeof(core));
   memset(&tables, 0, sizeof(tables));
   tables.device_core = &core;
   sink_reset();
   d3d12_ddi_area_root_signature(&tables);
   CHECK(core.pfnCalcPrivateRootSignatureSize ==
         d3d12_root_signature_calc_private_size);
   CHECK(core.pfnCreateRootSignature == d3d12_root_signature_create);
   CHECK(core.pfnDestroyRootSignature == d3d12_root_signature_destroy);
   CHECK(sink_len == 0);

   /* 填表时只给了别的表：不动任何项，不崩溃。 */
   memset(&tables, 0, sizeof(tables));
   d3d12_ddi_area_root_signature(&tables);
   CHECK(tables.device_core == NULL);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   create_device();

   case_layout();
   case_versions();
   case_heap_indexing();
   case_dword_limit();
   case_segments();
   case_static_counts();
   case_static_failures();
   case_static_fixups();
   case_many_ranges();
   case_invalid();
   case_tolerated();
   case_destroy_and_area();

   destroy_device();
   /* 建拆配平：集合与内嵌 GPU 内存在销毁里交回，设备拆掉之后没有残留分配。 */
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0, shaders=0, pipeline states=0"));
   CHECK(d3d12_device_live_count() == 0);

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_root_signature_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
