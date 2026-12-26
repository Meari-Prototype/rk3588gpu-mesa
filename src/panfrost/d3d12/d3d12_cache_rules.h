/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 着色器缓存条目与管线库的键、头（模块文档 rk3588gpu-win/docs/d3d12/cache/）。
 *
 * 键是一段定长的字节串，按固定次序拼七部分：运行时给的 ShaderCodeHash、着色器
 * 码流的字节数、根签名布局的哈希、图形阶段的变体键（d3d12_gfx_shader_key.h）、
 * 管线状态的填充模式（图形两段各一位，见下面的偏移表）、编译器标识的构建串与
 * dxil-spirv 的版本号。缓存值的前面放一段头：魔数、格式版本、键长、键的完整
 * 副本与配对记录；管线库的库头另加设备标识与条目数。校验按固定次序逐项核对，
 * 返回第一处不符的原因码，调用方按原因码写一行日志后按未命中处理。图形的两段
 * 都命中时另按配对记录与两段的接口判相容（d3d12_cache_pair_check），不相容按
 * 未命中处理。
 *
 * 本头文件只有结构、常量与纯函数（header-only，static inline）：不依赖 Vulkan，
 * 不读设备，不做 I/O。每一段按小端逐字节写出、逐字节读回，宽度固定为 32 位或
 * 64 位，不随主机字节序与结构体的对齐变化，因此同一份取值在任何主机上拼出同一
 * 段字节，跨进程与跨构建比对都成立。
 *
 * 取值的来源：
 *   - ShaderCodeHash：建着色器参数的 ShaderCodeHash，16 字节
 *     [SDK: um/d3d12umddi.h]。
 *   - 码流字节数：着色器对象里代码副本的字节数，按 64 位记。
 *   - 根签名布局的哈希：d3d12_cache_rsig_hash()。入参由
 *     d3d12_root_signature_get_layout()、d3d12_root_signature_parameter()、
 *     d3d12_root_signature_parameter_range() 与
 *     d3d12_root_signature_static_sampler() 的结果填（d3d12_root_signature.h）；
 *     本头文件不引 DDI 的根签名结构，因此由调用方换算成下面三组纯数据。凡是
 *     决定翻译结果的字段都进哈希：参数的种类、可见性、推常量起点与双字数、按
 *     种类取用的寄存器与范围表，每个描述符范围的类型、个数、基寄存器、空间、
 *     标志与表内起点，以及每个静态采样器的寄存器、空间与可见性。
 *   - 图形阶段的变体键：d3d12_gfx_shader_key.h 的结构原样展开；计算着色器没有
 *     变体键，阶段记 0xFF。
 *   - 编译器标识：d3d12_cache_compiler_id_init()。构建串取 PACKAGE_VERSION
 *     （mesa 根 meson.build 的全局 -D，内容为 VERSION 文件）；Windows 的 PE 文件
 *     没有 ELF build-id，util/build_id.h 的函数只在 HAVE_BUILD_ID 为 1 时存在
 *     （Windows 档为 0），panvk_cache_uuid.h 的 PANVK_WIN_BUILD_ID_SEED 也按同一
 *     做法取版本串 [参考: mesa 的 src/util/build_id.h、src/panfrost/vulkan/panvk_cache_uuid.h]。dxil-spirv 的版本号取
 *     生成头 d3d12_dxil_spirv_version.h 的三个 D3D12_DXIL_SPV_API_VERSION_* 宏：
 *     d3d12/meson.build 配置时从翻译库头 dxil_spirv_c.h 的三个 DXIL_SPV_API_VERSION_*
 *     宏取出 [SDK: subprojects/dxil-spirv/dxil_spirv_c.h]，本头因此不包含翻译库的头。
 *
 * 键变化的判定按整份字节串比对（d3d12_cache_key_equal），不做部分比对：任何一段
 * 不同都不命中。段的次序与偏移写在下面各常量的注释里，单测再用编译期断言钉住
 * 总长，改动格式时两者一起改。
 *
 * 文档：D12-CACH
 */

#ifndef D3D12_CACHE_RULES_H
#define D3D12_CACHE_RULES_H

#include "d3d12_gfx_shader_key.h"

/* 翻译库的三个版本号（主、次、修订）：构建时由 d3d12/meson.build 从翻译库的 C 头
 * dxil_spirv_c.h 取出生成，只有三个数；与真头一致由 d3d12_shader_dxil.c 的编译期断言
 * 核对。 */
#include "d3d12_dxil_spirv_version.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 常量 ---------------------------------------------------------------- */

/* 缓存条目头的魔数：字节依次为 'D'、'2'、'K'、'1'（D3D12 的键条目第 1 版）。
 * 管线库有另一个魔数 'D'、'2'、'L'、'1'，两者不能互相认作对方的头。 */
#define D3D12_CACHE_HEADER_MAGIC 0x314B3244u

/* 条目与库头的格式版本。键的段、次序、宽度或头的字段改动时加一；版本不同一律
 * 按未命中处理（不尝试读旧格式）。第 1 版把根签名只压成一个摘要哈希，第 2 版
 * 起哈希覆盖根参数的全部绑定字段、每个描述符范围与静态采样器，同一份布局算出的
 * 哈希因此与第 1 版不同，旧条目按版本拒绝。第 3 版起图形的两段键带上管线状态的
 * 填充模式：线框管线为顶点段多编一份软件变体，编出的二进制与实心填充的不同，
 * 旧格式里没有这一位的条目不再认作同一份编译结果。第 4 版起条目头在键的副本
 * 之后带一段配对记录（顶点段编译时固化进程序的 noperspective 掩码），头长随之
 * 变化；旧条目没有这一段，不能判断它能与哪个像素段配对。第 5 版的条目格式与第
 * 4 版相同，改的是谁能写进来：编译器插件此前为带几何段、细分段、流输出或视图
 * 实例化的管线状态仍然存顶点段与像素段的条目，而顶点段的键不记后面接着几何段
 * 或细分段，同一顶点段的"顶点加像素"管线状态会命中这类条目；插件不再存这类
 * 条目（d3d12_cache_pso_stages_cacheable），旧版本号的条目里可能还有，一律按
 * 版本拒绝。第 6 版在图形的两段键的偏移 35 加了深度范围测试与"深度范围测试且
 * 深度写打开"两位：第 5 版的条目是"开着深度范围测试编出、键里没有这一位"的，不加
 * 版本时新驱动的"不开深度范围测试"请求会命中它们，换回带序言的片元段。 */
#define D3D12_CACHE_FORMAT_VERSION 6u

/* ShaderCodeHash 的字节数：DDI 的 D3D12DDI_SHADERCACHE_HASH.Hash 是 16 字节。 */
#define D3D12_CACHE_HASH_BYTES 16u

/* 编译器标识里构建串的定长区。mesa 的版本串远短于 32 字节，留下的尾部写 0，
 * 读回与写入都按整段 32 字节比对，因此不同长度的串不会互相认作相同。 */
#define D3D12_CACHE_BUILD_ID_BYTES 32u

/* dxil-spirv 的版本号个数：主、次、修订各一个 32 位数。 */
#define D3D12_CACHE_DXIL_VERSION_WORDS 3u

/* 一段图形阶段输入输出表的字节数：每项 7 个 32 位数，最多 32 项。 */
#define D3D12_CACHE_IO_ENTRY_BYTES 28u
#define D3D12_CACHE_IO_BYTES                                                      \
   (D3D12_GFX_SHADER_KEY_MAX_IO * D3D12_CACHE_IO_ENTRY_BYTES)

/* 计算着色器没有变体键时阶段字段的取值。图形的两个阶段是 0（像素）与 1
 * （顶点，d3d12_gfx_shader_key.h 的枚举），不会与之重复。 */
#define D3D12_CACHE_STAGE_NONE 0xFFu

/* 键的段与偏移（总长 D3D12_CACHE_KEY_BYTES，当前 1884 字节）：
 *     0   16  ShaderCodeHash
 *    16    8  码流字节数
 *    24    8  根签名布局的哈希
 *    32    1  阶段（enum d3d12_gfx_shader_stage，没有变体键时为 0xFF）
 *    33    1  点拓扑（1/0）
 *    34    1  双源混合（1/0）
 *    35    1  填充模式（线框 1、实心 0；计算着色器写 0）、覆盖掩码加宽位（0x80）、
 *              深度范围测试位（0x40）与深度范围测试且深度写打开位（0x20）
 *    36    4  采样数
 *    40    4  输入项数
 *    44  896  输入表（32 项 × 28 字节）
 *   940    4  输出项数
 *   944  896  输出表（32 项 × 28 字节）
 *  1840   32  编译器标识的构建串
 *  1872   12  dxil-spirv 版本（主、次、修订） */
#define D3D12_CACHE_KEY_OFF_HASH 0u
#define D3D12_CACHE_KEY_OFF_CODE_SIZE 16u
#define D3D12_CACHE_KEY_OFF_RSIG_HASH 24u
#define D3D12_CACHE_KEY_OFF_STAGE 32u
#define D3D12_CACHE_KEY_OFF_POINT_TOPOLOGY 33u
#define D3D12_CACHE_KEY_OFF_DUAL_SOURCE 34u
#define D3D12_CACHE_KEY_OFF_WIREFRAME 35u
#define D3D12_CACHE_KEY_OFF_SAMPLE_COUNT 36u
#define D3D12_CACHE_KEY_OFF_INPUT_COUNT 40u
#define D3D12_CACHE_KEY_OFF_INPUT 44u
#define D3D12_CACHE_KEY_OFF_OUTPUT_COUNT                                          \
   (D3D12_CACHE_KEY_OFF_INPUT + D3D12_CACHE_IO_BYTES)
#define D3D12_CACHE_KEY_OFF_OUTPUT                                                \
   (D3D12_CACHE_KEY_OFF_OUTPUT_COUNT + 4u)
#define D3D12_CACHE_KEY_OFF_BUILD_ID                                              \
   (D3D12_CACHE_KEY_OFF_OUTPUT + D3D12_CACHE_IO_BYTES)
#define D3D12_CACHE_KEY_OFF_DXIL_VERSION (D3D12_CACHE_KEY_OFF_BUILD_ID +          \
                                          D3D12_CACHE_BUILD_ID_BYTES)
#define D3D12_CACHE_KEY_BYTES                                                     \
   (D3D12_CACHE_KEY_OFF_DXIL_VERSION +                                            \
    D3D12_CACHE_DXIL_VERSION_WORDS * 4u)

/* 偏移 35 那个字节的高位记片元段的覆盖掩码加宽：强制采样数大于 1 且有颜色渲染
 * 目标时片元段按加宽的覆盖掩码编，编出的二进制与不加宽的不同，缓存条目不能共用。
 * 低位沿用填充模式（0 实心、1 线框），两者同写一个字节而不加新偏移，键长与各段
 * 偏移都不变。加宽位只在取值 1 时出现，此前存下的条目这一位恒为 0，只可能命中
 * 不加宽的请求，因此格式版本不用加一。 */
#define D3D12_CACHE_KEY_FLAG_WIDEN_COVERAGE 0x80u

/* 偏移 35 另记深度范围测试两位（格式版本第 6 版）：
 *   - D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS（0x40）：管线状态打开 DepthBoundsTestEnable、
 *     DSVFormat 不是 UNKNOWN，且光栅化没有被流输出的 RasterizedStream=0 丢弃。后端
 *     给片元段编一份带序言的变体（序言按界限丢弃不通过的样本），编出的二进制与没有
 *     序言的不同。
 *   - D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS_WRITE（0x20）：上一位为真且深度写打开。序言
 *     读的是写之前的已存深度，深度写打开时编出的片元段要去掉提前深度测试，二进制
 *     又不同。没有序言时深度写不改变片元二进制，因此这一位只在 0x40 置位时出现。 */
#define D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS 0x40u
#define D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS_WRITE 0x20u

/* 条目头的段与偏移（总长 D3D12_CACHE_HEADER_BYTES，当前 1904 字节）：
 *     0   4  魔数
 *     4   4  格式版本
 *     8   4  键长（等于 D3D12_CACHE_KEY_BYTES）
 *    12 1884 键的完整副本
 *  1896   4  配对记录的种类（D3D12_CACHE_PAIR_*）
 *  1900   4  配对记录的 noperspective 掩码（种类为 D3D12_CACHE_PAIR_VERTEX_FIXED
 *            时有效，其余种类写 0） */
#define D3D12_CACHE_HEADER_OFF_MAGIC 0u
#define D3D12_CACHE_HEADER_OFF_VERSION 4u
#define D3D12_CACHE_HEADER_OFF_KEY_LENGTH 8u
#define D3D12_CACHE_HEADER_OFF_KEY 12u
#define D3D12_CACHE_HEADER_OFF_PAIR_KIND                                          \
   (D3D12_CACHE_HEADER_OFF_KEY + D3D12_CACHE_KEY_BYTES)
#define D3D12_CACHE_HEADER_OFF_PAIR_NOPERSPECTIVE                                 \
   (D3D12_CACHE_HEADER_OFF_PAIR_KIND + 4u)
#define D3D12_CACHE_HEADER_BYTES                                                  \
   (D3D12_CACHE_HEADER_OFF_PAIR_NOPERSPECTIVE + 4u)

/* 管线库头的魔数与格式版本：魔数字节依次为 'D'、'2'、'L'、'1'。库头与条目的格式
 * 各自独立：条目头用 D3D12_CACHE_HEADER_MAGIC 与 D3D12_CACHE_FORMAT_VERSION。
 * 库的条目里放键的完整副本，不放条目头：键的段或格式改一次，这里也加一，旧库的
 * 条目键按旧格式拼，不能与新库的条目比对；只改条目头（例如加配对记录）时这里
 * 不变。库条目本身的格式改动时这里同样加一：第 3 版的条目内容在阶段数之后加了
 * 一个 32 位的段组成，不能按段存取的图形管线状态只记段组成、不存段；第 2 版的
 * 库里这类管线状态存了与几何段、细分段等一起编出的两段，会被没有这些段的载入
 * 换用，一律按版本拒绝。第 4 版的条目按段存下几何、细分与流输出（及其组合）的
 * 各段并另存一块链接块（各段键里没有的拓扑类型与流输出表，以及只有翻译才得到的
 * 派生状态），段组成新增网格位 0x20，图形的两段键在偏移 35 加了深度范围测试两
 * 位；第 3 版的条目里这些管线状态存了 0 段，键里也没有那两位，不能与新请求比对，
 * 一律按版本拒绝。第 5 版的条目全部按段存：视图实例化存全部变体、补空片元段用
 * 合成像素键、网格与放大段按网格系阶段表存，条目头加变体数与 64 位条目校验和，
 * 链接块扩成 112 字节；第 4 版的条目没有变体数与校验和的位置、链接块只有 68 字节，
 * 一律按版本拒绝。 */
#define D3D12_CACHE_LIBRARY_MAGIC 0x314C3244u
#define D3D12_CACHE_LIBRARY_VERSION 5u

/* 库头的段与偏移（总长 D3D12_CACHE_LIBRARY_HEADER_BYTES，当前 72 字节）：
 *     0   4  魔数
 *     4   4  格式版本
 *     8  32  编译器标识的构建串
 *    40  12  dxil-spirv 版本（主、次、修订）
 *    52   4  架构号（10、12、13）
 *    56   4  GPU 号（内核报的 32 位原值，含 rev 位）
 *    60   4  GPU 变体号
 *    64   4  保留（写 0，校验时按 0 比对）
 *    68   4  条目数 */
#define D3D12_CACHE_LIBRARY_HEADER_OFF_MAGIC 0u
#define D3D12_CACHE_LIBRARY_HEADER_OFF_VERSION 4u
#define D3D12_CACHE_LIBRARY_HEADER_OFF_BUILD_ID 8u
#define D3D12_CACHE_LIBRARY_HEADER_OFF_DXIL_VERSION                                   \
   (D3D12_CACHE_LIBRARY_HEADER_OFF_BUILD_ID + D3D12_CACHE_BUILD_ID_BYTES)
#define D3D12_CACHE_LIBRARY_HEADER_OFF_ARCH                                            \
   (D3D12_CACHE_LIBRARY_HEADER_OFF_DXIL_VERSION +                                      \
    D3D12_CACHE_DXIL_VERSION_WORDS * 4u)
#define D3D12_CACHE_LIBRARY_HEADER_OFF_GPU_ID                                          \
   (D3D12_CACHE_LIBRARY_HEADER_OFF_ARCH + 4u)
#define D3D12_CACHE_LIBRARY_HEADER_OFF_VARIANT                                         \
   (D3D12_CACHE_LIBRARY_HEADER_OFF_GPU_ID + 4u)
#define D3D12_CACHE_LIBRARY_HEADER_OFF_RESERVED                                        \
   (D3D12_CACHE_LIBRARY_HEADER_OFF_VARIANT + 4u)
#define D3D12_CACHE_LIBRARY_HEADER_OFF_ENTRY_COUNT                                     \
   (D3D12_CACHE_LIBRARY_HEADER_OFF_RESERVED + 4u)
#define D3D12_CACHE_LIBRARY_HEADER_BYTES                                               \
   (D3D12_CACHE_LIBRARY_HEADER_OFF_ENTRY_COUNT + 4u)

/* 库头能记下的条目数上限。库数据来自应用（可能由旧驱动或别的机器生成），损坏的
 * 头里条目数可以任意大；超过上限按数据损坏拒绝，避免后续按条目数算长度时回绕。
 * 条目本身逐个核长度由库对象一方做。 */
#define D3D12_CACHE_LIBRARY_MAX_ENTRIES 65535u

/* 根签名布局能记下的根参数个数上限，与 d3d12_root_signature.h 的
 * D3D12_RSIG_MAX_PARAMETERS 相同（建根签名时超过这个数目已被拒绝）。 */
#define D3D12_CACHE_RSIG_MAX_PARAMETERS 64u

/* 根参数种类：与 D3D12DDI_ROOT_PARAMETER_TYPE 的成员同值，供 d3d12_cache_rsig_hash
 * 分派联合体。三种根描述符共用描述符那一组。 */
#define D3D12_CACHE_RSIG_PARAMETER_TABLE 0u     /* DESCRIPTOR_TABLE */
#define D3D12_CACHE_RSIG_PARAMETER_CONSTANTS 1u /* 32BIT_CONSTANTS */
#define D3D12_CACHE_RSIG_PARAMETER_CBV 2u
#define D3D12_CACHE_RSIG_PARAMETER_SRV 3u
#define D3D12_CACHE_RSIG_PARAMETER_UAV 4u

/* ---- 校验结果的原因码 ---------------------------------------------------- */

/* 校验成功是 0，其余取值分别是第一处不符的原因。原因码的次序与校验的次序无关：
 * 校验次序固定为魔数、格式版本、长度、内容（见各 check 函数的注释）。 */
enum d3d12_cache_check {
   D3D12_CACHE_CHECK_OK = 0,
   D3D12_CACHE_CHECK_NO_DATA = 1,      /* 数据指针为空 */
   D3D12_CACHE_CHECK_NO_KEY = 2,       /* 期望的键为空 */
   D3D12_CACHE_CHECK_NO_IDENTITY = 3,  /* 期望的编译器或设备标识为空 */
   D3D12_CACHE_CHECK_SHORT_HEADER = 4, /* 连头本身都不满 */
   D3D12_CACHE_CHECK_BAD_MAGIC = 5,    /* 魔数不是本驱动的 */
   D3D12_CACHE_CHECK_BAD_VERSION = 6,  /* 格式版本不同 */
   D3D12_CACHE_CHECK_BAD_KEY_LENGTH = 7,   /* 头里记的键长不同 */
   D3D12_CACHE_CHECK_SHORT_KEY = 8,    /* 头满，但键的副本被截断 */
   D3D12_CACHE_CHECK_KEY_MISMATCH = 9, /* 键的副本与期望的键不同 */
   D3D12_CACHE_CHECK_BAD_COMPILER = 10,   /* 编译器标识不同 */
   D3D12_CACHE_CHECK_BAD_DEVICE = 11,     /* 设备标识不同 */
   D3D12_CACHE_CHECK_BAD_ENTRY_COUNT = 12, /* 条目数超过上限 */
};

/* 原因码的英文写法，供日志行使用（程序输出用英文）。 */
static inline const char *
d3d12_cache_check_name(enum d3d12_cache_check result)
{
   switch (result) {
   case D3D12_CACHE_CHECK_OK:
      return "ok";
   case D3D12_CACHE_CHECK_NO_DATA:
      return "data is NULL";
   case D3D12_CACHE_CHECK_NO_KEY:
      return "key is NULL";
   case D3D12_CACHE_CHECK_NO_IDENTITY:
      return "compiler or device identity is NULL";
   case D3D12_CACHE_CHECK_SHORT_HEADER:
      return "header is shorter than the fixed fields";
   case D3D12_CACHE_CHECK_BAD_MAGIC:
      return "magic is not the driver's";
   case D3D12_CACHE_CHECK_BAD_VERSION:
      return "format version differs";
   case D3D12_CACHE_CHECK_BAD_KEY_LENGTH:
      return "key length differs";
   case D3D12_CACHE_CHECK_SHORT_KEY:
      return "key copy is truncated";
   case D3D12_CACHE_CHECK_KEY_MISMATCH:
      return "key differs";
   case D3D12_CACHE_CHECK_BAD_COMPILER:
      return "compiler identity differs";
   case D3D12_CACHE_CHECK_BAD_DEVICE:
      return "device identity differs";
   case D3D12_CACHE_CHECK_BAD_ENTRY_COUNT:
      return "entry count is out of range";
   }
   return "unknown check result";
}

/* ---- 定宽读写 ------------------------------------------------------------ */

/* 小端写出 32 位与 64 位。逐字节写，不依赖主机的字节序与对齐要求。 */
static inline void
d3d12_cache_write_u32(uint8_t *dst, uint32_t value)
{
   dst[0] = (uint8_t)(value & 0xffu);
   dst[1] = (uint8_t)((value >> 8) & 0xffu);
   dst[2] = (uint8_t)((value >> 16) & 0xffu);
   dst[3] = (uint8_t)((value >> 24) & 0xffu);
}

static inline void
d3d12_cache_write_u64(uint8_t *dst, uint64_t value)
{
   d3d12_cache_write_u32(dst, (uint32_t)(value & 0xffffffffull));
   d3d12_cache_write_u32(dst + 4, (uint32_t)(value >> 32));
}

static inline uint32_t
d3d12_cache_read_u32(const uint8_t *src)
{
   return (uint32_t)src[0] | ((uint32_t)src[1] << 8) |
          ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

static inline uint64_t
d3d12_cache_read_u64(const uint8_t *src)
{
   return (uint64_t)d3d12_cache_read_u32(src) |
          ((uint64_t)d3d12_cache_read_u32(src + 4) << 32);
}

/* ---- 编译器标识与设备标识 ------------------------------------------------ */

/* 编译器标识：本驱动这一份二进制的编译期身份。两项任何一项变化都不命中：
 *   - build_id 是构建串，取 mesa 的版本串（PACKAGE_VERSION），理由见文件开头的
 *     说明；
 *   - dxil_spirv_version 是翻译库的 API 版本（主、次、修订）。
 * PanVK 着色器二进制自己的格式版本不在这一项：序列化的着色器前面有
 * vk_shader_serialize 写的头（uuid 由 PANVK_WIN_BUILD_ID_SEED 派生），读回时
 * 反序列化另核一遍。 */
struct d3d12_cache_compiler_id {
   uint8_t build_id[D3D12_CACHE_BUILD_ID_BYTES];
   uint32_t dxil_spirv_version[D3D12_CACHE_DXIL_VERSION_WORDS];
};

/* 设备标识：编译出来的着色器二进制只对同一架构、同一型号与同一变体的设备有效。
 * 三项取自建设备时读下的 GPU 参数（d3d12_device.h 的
 * struct d3d12_device_gpu_info）；架构号是 d3d12_arch_from_gpu_id(gpu_id) 的
 * 结果。 */
struct d3d12_cache_device_id {
   uint32_t arch;
   uint32_t gpu_id;
   uint32_t variant;
   uint32_t reserved; /* 写 0 */
};

/* 填一份默认的编译器标识：构建串取 PACKAGE_VERSION，版本号取翻译库的宏。没有
 * 定义 PACKAGE_VERSION 的档（非 mesa 构建）构建串为全 0，仍是一项确定的取值。 */
static inline void
d3d12_cache_compiler_id_init(struct d3d12_cache_compiler_id *id)
{
   if (id == NULL)
      return;
   memset(id, 0, sizeof(*id));
#if defined(PACKAGE_VERSION)
   {
      size_t n = strlen(PACKAGE_VERSION);

      /* 记不下时截到定长区之内，仍是一项确定的标识。 */
      if (n > sizeof(id->build_id))
         n = sizeof(id->build_id);
      memcpy(id->build_id, PACKAGE_VERSION, n);
   }
#endif
   id->dxil_spirv_version[0] = D3D12_DXIL_SPV_API_VERSION_MAJOR;
   id->dxil_spirv_version[1] = D3D12_DXIL_SPV_API_VERSION_MINOR;
   id->dxil_spirv_version[2] = D3D12_DXIL_SPV_API_VERSION_PATCH;
}

/* ---- 根签名布局的哈希 ---------------------------------------------------- */

/* 一个描述符范围，与 d3d12_root_signature.h 的 struct d3d12_rsig_range
 * （同头 :70-77）逐字段对应：
 *   - type 是 D3D12DDI_DESCRIPTOR_RANGE_TYPE 的原值（SRV、UAV、CBV、SAMPLER）；
 *   - num_descriptors 取 D3D12_RSIG_APPEND（0xFFFFFFFF）表示无界范围；
 *   - table_offset 是范围在描述符表里的起点，创建时已把 APPEND 换算成实际的
 *     描述符序号。
 * 这些字段决定着色器里的数组落在堆内的哪个位置（d3d12_dxil_bindings.h），
 * 一律进哈希。 */
struct d3d12_cache_rsig_range {
   uint32_t type;
   uint32_t num_descriptors;
   uint32_t base_shader_register;
   uint32_t register_space;
   uint32_t flags;
   uint32_t table_offset;
};

/* 一个根参数，与 d3d12_root_signature.h 的 struct d3d12_rsig_parameter
 * （同头 :85-107）逐字段对应：
 *   - type 是 D3D12DDI_ROOT_PARAMETER_TYPE 的原值（描述符表 0、根常量 1、CBV 2、
 *     SRV 3、UAV 4）；
 *   - visibility 是 D3D12DDI_SHADER_VISIBILITY 的原值：可见性决定这个参数是否覆盖
 *     某个阶段的绑定（d3d12_dxil_bindings.h）；
 *   - push_constant_offset 与 dwords 是参数在三段推常量里的绝对起点与占用字数
 *     （d3d12_root_signature.c 按下发规则算出）；
 *   - 联合体按 type 取用：描述符表记范围个数、首范围下标与描述符总个数；根常量
 *     记寄存器、空间与 32 位个数；根描述符（CBV、SRV、UAV）记寄存器、空间与标志。
 * 联合体不用的一项由调用方写 0；d3d12_cache_rsig_hash 只按 type 取用对应的一组，
 * 因此未用的一组不参与哈希。 */
struct d3d12_cache_rsig_parameter {
   uint32_t type;
   uint32_t visibility;
   uint32_t push_constant_offset;
   uint32_t dwords;
   union {
      struct {
         uint32_t num_ranges;
         uint32_t first_range;
         uint32_t num_descriptors;
      } table;
      struct {
         uint32_t shader_register;
         uint32_t register_space;
         uint32_t num_32bit_values;
      } constants;
      struct {
         uint32_t shader_register;
         uint32_t register_space;
         uint32_t flags;
      } descriptor;
   } u;
};

/* 一个静态采样器：只记决定绑定位置的三项（D3D12DDI_STATIC_SAMPLER_0100 的
 * ShaderRegister、RegisterSpace、ShaderVisibility）。滤镜、寻址、LOD 与比较函数
 * 等状态不参与哈希：翻译库对采样器只读描述符集合与绑定号
 * （d3d12_dxil_bindings.h），采样器状态写在根签名内嵌的第 3 套描述符
 * 集合里（建立根签名时按 32 字节硬件描述逐项写入），不进 SPIR-V，也不进编译
 * 出来的 Mali 二进制。绑定号是它在根签名里的序号，由数组次序给出，不另记。 */
struct d3d12_cache_rsig_sampler {
   uint32_t shader_register;
   uint32_t register_space;
   uint32_t visibility;
};

/* 一份根签名布局的纯数据。六项摘要与 d3d12_root_signature_layout 的同名字段
 * 相同（private_size 不参与：它是驱动对象的大小，不影响翻译结果），参数表、
 * 范围表与静态采样器表各按声明次序给：
 *   - parameters 有 num_parameters 项（不超过 D3D12_CACHE_RSIG_MAX_PARAMETERS）；
 *   - ranges 是全部描述符范围的扁平表，个数为 num_ranges，次序与
 *     d3d12_root_signature_parameter_range() 的展开次序相同（驱动建立根签名时
 *     按参数的声明次序连续排）；
 *   - samplers 有 num_static_samplers 项，次序就是静态采样器的绑定号。
 * 个数为 0 时对应的指针可以为空。 */
struct d3d12_cache_rsig_layout {
   uint32_t version;
   uint32_t node_mask;
   uint32_t flags;
   uint32_t num_static_samplers;
   uint32_t push_constant_dwords;
   uint32_t num_parameters;
   const struct d3d12_cache_rsig_parameter *parameters;
   uint32_t num_ranges;
   const struct d3d12_cache_rsig_range *ranges;
   const struct d3d12_cache_rsig_sampler *samplers;
};

/* 64 位散列的字混淆：逐字异或后乘 FNV-1a 的 64 位素数。散列只用于把布局压成
 * 一个键，不做安全用途。 */
static inline uint64_t
d3d12_cache_hash_word(uint64_t hash, uint32_t word)
{
   return (hash ^ (uint64_t)word) * 0x00000100000001B3ull;
}

/* 根签名布局的哈希：按固定次序把下面全部字混成一个 64 位数——
 *   1. 摘要六项与范围总数（版本、节点掩码、标志、静态采样器个数、推常量双字数、
 *      参数个数、范围个数）；
 *   2. 每个参数按声明次序四项（种类、可见性、推常量起点、双字数），再按种类取用
 *      联合体的一组三项；
 *   3. 范围表按扁平次序每项六字（类型、个数、基寄存器、空间、标志、表内起点）；
 *   4. 静态采样器按声明次序每项三字（寄存器、空间、可见性）。
 * 只改其中任何一项（例如只把某个范围从 SRV 换成 CBV、只改范围的基寄存器或个数、
 * 只改某个参数的可见性、只改静态采样器的寄存器或空间），哈希都不同。
 *
 * NULL 记 0（调用方保证建着色器时根签名非空；0 不对应任何布局，因为空布局的结果
 * 也经过摘要七次混合）。参数个数超过上限时只取前 D3D12_CACHE_RSIG_MAX_PARAMETERS
 * 项（建根签名时已按上限拒绝过超出的签名）。 */
static inline uint64_t
d3d12_cache_rsig_hash(const struct d3d12_cache_rsig_layout *layout)
{
   uint64_t hash = 0xcbf29ce484222325ull;
   unsigned i, n;

   if (layout == NULL)
      return 0;

   hash = d3d12_cache_hash_word(hash, layout->version);
   hash = d3d12_cache_hash_word(hash, layout->node_mask);
   hash = d3d12_cache_hash_word(hash, layout->flags);
   hash = d3d12_cache_hash_word(hash, layout->num_static_samplers);
   hash = d3d12_cache_hash_word(hash, layout->push_constant_dwords);
   hash = d3d12_cache_hash_word(hash, layout->num_parameters);
   hash = d3d12_cache_hash_word(hash, layout->num_ranges);

   n = layout->num_parameters < D3D12_CACHE_RSIG_MAX_PARAMETERS ?
          layout->num_parameters : D3D12_CACHE_RSIG_MAX_PARAMETERS;
   for (i = 0; i < n && layout->parameters != NULL; i++) {
      const struct d3d12_cache_rsig_parameter *p = &layout->parameters[i];

      hash = d3d12_cache_hash_word(hash, p->type);
      hash = d3d12_cache_hash_word(hash, p->visibility);
      hash = d3d12_cache_hash_word(hash, p->push_constant_offset);
      hash = d3d12_cache_hash_word(hash, p->dwords);

      /* 联合体只取 type 对应的那一组：未用的一组由调用方写 0，不参与哈希。 */
      switch (p->type) {
      case D3D12_CACHE_RSIG_PARAMETER_TABLE:
         hash = d3d12_cache_hash_word(hash, p->u.table.num_ranges);
         hash = d3d12_cache_hash_word(hash, p->u.table.first_range);
         hash = d3d12_cache_hash_word(hash, p->u.table.num_descriptors);
         break;
      case D3D12_CACHE_RSIG_PARAMETER_CONSTANTS:
         hash = d3d12_cache_hash_word(hash, p->u.constants.shader_register);
         hash = d3d12_cache_hash_word(hash, p->u.constants.register_space);
         hash = d3d12_cache_hash_word(hash, p->u.constants.num_32bit_values);
         break;
      case D3D12_CACHE_RSIG_PARAMETER_CBV:
      case D3D12_CACHE_RSIG_PARAMETER_SRV:
      case D3D12_CACHE_RSIG_PARAMETER_UAV:
         hash = d3d12_cache_hash_word(hash, p->u.descriptor.shader_register);
         hash = d3d12_cache_hash_word(hash, p->u.descriptor.register_space);
         hash = d3d12_cache_hash_word(hash, p->u.descriptor.flags);
         break;
      default:
         break;
      }
   }

   /* 范围表是扁平的，按参数声明次序连续排，因此按下标逐项混入即按声明次序。 */
   for (i = 0; i < layout->num_ranges && layout->ranges != NULL; i++) {
      const struct d3d12_cache_rsig_range *r = &layout->ranges[i];

      hash = d3d12_cache_hash_word(hash, r->type);
      hash = d3d12_cache_hash_word(hash, r->num_descriptors);
      hash = d3d12_cache_hash_word(hash, r->base_shader_register);
      hash = d3d12_cache_hash_word(hash, r->register_space);
      hash = d3d12_cache_hash_word(hash, r->flags);
      hash = d3d12_cache_hash_word(hash, r->table_offset);
   }

   for (i = 0; i < layout->num_static_samplers && layout->samplers != NULL; i++) {
      const struct d3d12_cache_rsig_sampler *s = &layout->samplers[i];

      hash = d3d12_cache_hash_word(hash, s->shader_register);
      hash = d3d12_cache_hash_word(hash, s->register_space);
      hash = d3d12_cache_hash_word(hash, s->visibility);
   }

   return hash;
}

/* ---- 键 ------------------------------------------------------------------ */

/* 键的定长字节串。内容只能由 d3d12_cache_key_make 产生，比对只能用
 * d3d12_cache_key_equal。 */
struct d3d12_cache_key {
   uint8_t bytes[D3D12_CACHE_KEY_BYTES];
};

/* 拼键的入参。gfx_key 为空表示计算着色器（没有变体键），wireframe 也只在图形
 * 两段里有意义。widen_coverage 是片元段的覆盖掩码加宽（d3d12_fsc_rules.h 的计划）：
 * 只由图形的两条键写，加宽只改片元段的二进制。 */
struct d3d12_cache_key_input {
   uint8_t shader_code_hash[D3D12_CACHE_HASH_BYTES];
   uint64_t bytecode_size;
   uint64_t root_signature_hash;
   bool wireframe; /* 图形管线状态的填充模式是线框（计算与实心为假） */
   /* 图形管线状态的片元段按加宽的覆盖掩码编（强制采样数大于 1 且有颜色渲染目标；
    * 计算与不加宽为假）。写进偏移 35 的高位，见 D3D12_CACHE_KEY_FLAG_WIDEN_COVERAGE。 */
   bool widen_coverage;
   /* 图形管线状态打开深度范围测试（DepthBoundsTestEnable 且 DSVFormat 不是 UNKNOWN、
    * 光栅化没有被流输出丢弃；计算恒为假）。后端据此给片元段编一份带序言的变体，
    * 写进偏移 35 的 0x40，见 D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS。 */
   bool depth_bounds;
   /* 上面一位为真且深度写打开：序言读的是写之前的深度，片元段去掉提前深度测试，
    * 写进偏移 35 的 0x20，见 D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS_WRITE。 */
   bool depth_bounds_depth_write;
   const struct d3d12_gfx_shader_key *gfx_key;
   struct d3d12_cache_compiler_id compiler;
};

/* 按上面写明的偏移拼一份键。参数为空时写出全 0 的键；变体键的项数超过上限时
 * 只写前 32 项，项数本身按原值写（调用方已经按上限拒绝过超出的键，这里的截断
 * 只是防御）。 */
static inline void
d3d12_cache_key_make(struct d3d12_cache_key *key,
                     const struct d3d12_cache_key_input *in)
{
   uint8_t *p;
   unsigned i, n;

   if (key == NULL)
      return;
   memset(key->bytes, 0, sizeof(key->bytes));
   if (in == NULL)
      return;

   p = key->bytes;
   memcpy(p + D3D12_CACHE_KEY_OFF_HASH, in->shader_code_hash,
          D3D12_CACHE_HASH_BYTES);
   d3d12_cache_write_u64(p + D3D12_CACHE_KEY_OFF_CODE_SIZE, in->bytecode_size);
   d3d12_cache_write_u64(p + D3D12_CACHE_KEY_OFF_RSIG_HASH,
                         in->root_signature_hash);

   if (in->gfx_key != NULL) {
      const struct d3d12_gfx_shader_key *g = in->gfx_key;

      p[D3D12_CACHE_KEY_OFF_STAGE] = (uint8_t)g->stage;
      p[D3D12_CACHE_KEY_OFF_POINT_TOPOLOGY] = g->point_topology ? 1u : 0u;
      p[D3D12_CACHE_KEY_OFF_DUAL_SOURCE] =
         g->dual_source_blending ? 1u : 0u;
      p[D3D12_CACHE_KEY_OFF_WIREFRAME] = in->wireframe ? 1u : 0u;
      /* 加宽位与填充模式同写偏移 35：低两位的取值不变（0 实心、1 线框），加宽时
       * 置高位，不加宽时这一字节与没有这一位时逐字节相同。 */
      if (in->widen_coverage)
         p[D3D12_CACHE_KEY_OFF_WIREFRAME] |=
            (uint8_t)D3D12_CACHE_KEY_FLAG_WIDEN_COVERAGE;
      /* 深度范围测试两位同写偏移 35。没有序言时深度写不改变片元二进制，因此第二位
       * 只在第一位为真时写：调用方按"深度范围测试打开且深度写打开"给出，这里再核
       * 一次，两位不会出现 0x20 单独置位的样子。 */
      if (in->depth_bounds) {
         p[D3D12_CACHE_KEY_OFF_WIREFRAME] |=
            (uint8_t)D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS;
         if (in->depth_bounds_depth_write)
            p[D3D12_CACHE_KEY_OFF_WIREFRAME] |=
               (uint8_t)D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS_WRITE;
      }
      d3d12_cache_write_u32(p + D3D12_CACHE_KEY_OFF_SAMPLE_COUNT,
                            g->sample_count);
      d3d12_cache_write_u32(p + D3D12_CACHE_KEY_OFF_INPUT_COUNT,
                            g->input_count);
      n = g->input_count < D3D12_GFX_SHADER_KEY_MAX_IO ?
             g->input_count : D3D12_GFX_SHADER_KEY_MAX_IO;
      for (i = 0; i < n; i++) {
         uint8_t *q = p + D3D12_CACHE_KEY_OFF_INPUT +
                      i * D3D12_CACHE_IO_ENTRY_BYTES;
         const struct d3d12_gfx_shader_io *io = &g->input[i];

         d3d12_cache_write_u32(q + 0, io->system_value);
         d3d12_cache_write_u32(q + 4, io->reg);
         d3d12_cache_write_u32(q + 8, io->mask);
         d3d12_cache_write_u32(q + 12, io->register_component_type);
         d3d12_cache_write_u32(q + 16, io->min_precision);
         d3d12_cache_write_u32(q + 20, io->location);
         d3d12_cache_write_u32(q + 24, io->component);
      }
      d3d12_cache_write_u32(p + D3D12_CACHE_KEY_OFF_OUTPUT_COUNT,
                            g->output_count);
      n = g->output_count < D3D12_GFX_SHADER_KEY_MAX_IO ?
             g->output_count : D3D12_GFX_SHADER_KEY_MAX_IO;
      for (i = 0; i < n; i++) {
         uint8_t *q = p + D3D12_CACHE_KEY_OFF_OUTPUT +
                      i * D3D12_CACHE_IO_ENTRY_BYTES;
         const struct d3d12_gfx_shader_io *io = &g->output[i];

         d3d12_cache_write_u32(q + 0, io->system_value);
         d3d12_cache_write_u32(q + 4, io->reg);
         d3d12_cache_write_u32(q + 8, io->mask);
         d3d12_cache_write_u32(q + 12, io->register_component_type);
         d3d12_cache_write_u32(q + 16, io->min_precision);
         d3d12_cache_write_u32(q + 20, io->location);
         d3d12_cache_write_u32(q + 24, io->component);
      }
   } else {
      p[D3D12_CACHE_KEY_OFF_STAGE] = D3D12_CACHE_STAGE_NONE;
      /* 计算着色器没有填充模式一项，恒为实心的 0。 */
      p[D3D12_CACHE_KEY_OFF_WIREFRAME] = 0u;
   }

   memcpy(p + D3D12_CACHE_KEY_OFF_BUILD_ID, in->compiler.build_id,
          D3D12_CACHE_BUILD_ID_BYTES);
   for (i = 0; i < D3D12_CACHE_DXIL_VERSION_WORDS; i++)
      d3d12_cache_write_u32(p + D3D12_CACHE_KEY_OFF_DXIL_VERSION + i * 4u,
                            in->compiler.dxil_spirv_version[i]);
}

/* 两份键是否相同：整份字节串比对。任一方为空时只在两者都为空时返回真。 */
static inline bool
d3d12_cache_key_equal(const struct d3d12_cache_key *a,
                      const struct d3d12_cache_key *b)
{
   if (a == NULL || b == NULL)
      return a == b;
   return memcmp(a->bytes, b->bytes, D3D12_CACHE_KEY_BYTES) == 0;
}

/* ---- 哪些图形管线状态按段存取 -------------------------------------------- */

/* 一条图形管线状态的顶点段与像素段能否按段的键查、存缓存。下列五种任一为真时
 * 回假，用户态驱动对这几类管线状态不查不存缓存（也不从管线库换用），编译器插件
 * 也不存：
 *   - 有几何段、有外壳与域段：两段的二进制与键都在带这些段的链接上定出，而顶点
 *     段的键不记后面接着哪些段，同一顶点段的"顶点加像素"管线状态会拿到与几何段
 *     或细分段一起编出的顶点段；
 *   - 有流输出：键不含流输出声明与流输出表，带与不带流输出编出的二进制不同；
 *   - 有视图实例化：键不含层掩码与两张表，不同视图掩码下编出的二进制不同；
 *   - 深度范围测试而应用没有像素着色器、后端补了一份只有序言的片元段：这份片元
 *     段没有应用的着色器可作键，条目成对换回时只剩顶点段，深度范围测试会失效。
 * 用户态驱动按建管线时的判定交这五项（d3d12_pipeline_gfx.c），插件按编译设备
 * 建出的同一条管线状态交这五项（d3d12_compile_device.h 的 stages_cacheable）。 */
static inline bool
d3d12_cache_pso_stages_cacheable(bool has_geometry, bool has_tessellation,
                                 bool has_stream_output, bool view_instancing,
                                 bool depth_bounds_empty_pixel)
{
   return !has_geometry && !has_tessellation && !has_stream_output &&
          !view_instancing && !depth_bounds_empty_pixel;
}

/* ---- 两段的配对记录与相容判定 -------------------------------------------- */

/* 配对记录的种类。顶点段与像素段各按自己的键存取，键里只有本段自己的签名表；
 * 运行时可能把"与像素段 A 一起编出的顶点段"与"像素段 B"同时交回。顶点段编译时
 * 若有片元段，片元段的 noperspective 掩码被固化进顶点段的程序（PanVK 的
 * compile_shaders 把它交给 panvk_lower_nir，nir_inline_sysval 换掉
 * load_noperspective_varyings_pan）；没有片元段时顶点段在绘制时按系统值读掩码。
 * 固化的掩码不在 PanVK 的着色器对象里，因此记进条目头：
 *   - D3D12_CACHE_PAIR_NONE：像素段与计算着色器的条目；也是不写记录的写入方
 *     （d3d12_cache_header_write 与 d3d12_cache_metadata_write）
 *     写出的取值，顶点段的条目取这个种类时判定一步无从核对掩码；
 *   - D3D12_CACHE_PAIR_VERTEX_DYNAMIC：顶点段，编译时没有片元段，掩码未固化；
 *   - D3D12_CACHE_PAIR_VERTEX_FIXED：顶点段，掩码按一起编的片元段固化，取值在
 *     noperspective 一项。 */
#define D3D12_CACHE_PAIR_NONE 0u
#define D3D12_CACHE_PAIR_VERTEX_DYNAMIC 1u
#define D3D12_CACHE_PAIR_VERTEX_FIXED 2u

/* 一份条目的配对记录（条目头偏移 1896 起的 8 字节）。 */
struct d3d12_cache_pair_record {
   uint32_t kind;
   uint32_t noperspective; /* 第 i 位是 VARYING_SLOT_VAR0 + i */
};

/* 判定看的一般 varying 槽数：VARYING_SLOT_VAR0 起 32 个，与 noperspective 掩码
 * 的位数相同（pan_shader_info::varyings.noperspective 是 32 位，第 0 位是
 * VAR0）。D3D12 的阶段间寄存器也是 32 个。 */
#define D3D12_CACHE_PAIR_SLOTS 32u

/* 一对着色器对象的接口，由后端表的 gfx_shader_pair_interface 从 PanVK 的着色器
 * 对象取出（d3d12_shader_panvk.c），本头文件只比较。
 *   - vertex_written、pixel_read：第 i 位表示顶点段（硬件变体）写、像素段读
 *     VARYING_SLOT_VAR0 + i；
 *   - vertex_bits[i]、pixel_bits[i]：该槽每个分量的位宽（16 或 32），对应位为 0
 *     时这一项写 0；
 *   - pixel_noperspective：像素段的 noperspective 掩码；
 *   - has_pixel：管线状态有片元段。为假时没有段读 varying，判定直接相容。 */
struct d3d12_cache_stage_interface {
   uint32_t vertex_written;
   uint32_t pixel_read;
   uint8_t vertex_bits[D3D12_CACHE_PAIR_SLOTS];
   uint8_t pixel_bits[D3D12_CACHE_PAIR_SLOTS];
   uint32_t pixel_noperspective;
   bool has_pixel;
};

/* 相容判定的结果码。0 是相容；其余是第一处不符。 */
enum d3d12_cache_pair_check {
   D3D12_CACHE_PAIR_OK = 0,
   D3D12_CACHE_PAIR_NO_INPUT = 1,      /* 记录或接口为空 */
   D3D12_CACHE_PAIR_NOPERSPECTIVE = 2, /* 固化的掩码与像素段的掩码不同 */
   D3D12_CACHE_PAIR_SLOT_WIDTH = 3,    /* 两段都用到的槽，分量位宽不同 */
   D3D12_CACHE_PAIR_BAD_RECORD = 4,    /* 顶点段记录的种类不在定义之内 */
};

/* 判定结果：原因码、槽号（SLOT_WIDTH 时是 VAR 的序号，其余为 0）与两边的取值
 * （NOPERSPECTIVE 时是顶点段固化的掩码与像素段的掩码，SLOT_WIDTH 时是两边的
 * 分量位宽，BAD_RECORD 时顶点一项是记录的种类）。 */
struct d3d12_cache_pair_result {
   enum d3d12_cache_pair_check check;
   unsigned slot;
   uint32_t vertex_value;
   uint32_t pixel_value;
};

/* 原因码的英文写法，供日志行使用。 */
static inline const char *
d3d12_cache_pair_check_name(enum d3d12_cache_pair_check check)
{
   switch (check) {
   case D3D12_CACHE_PAIR_OK:
      return "ok";
   case D3D12_CACHE_PAIR_NO_INPUT:
      return "no record or interface";
   case D3D12_CACHE_PAIR_NOPERSPECTIVE:
      return "NOPERSPECTIVE";
   case D3D12_CACHE_PAIR_SLOT_WIDTH:
      return "SLOT_WIDTH";
   case D3D12_CACHE_PAIR_BAD_RECORD:
      return "BAD_RECORD";
   }
   return "unknown pair check result";
}

/* 判定从缓存取回的顶点段（记录 vertex_record）与像素段能否配成一对，次序固定：
 *   0. 记录的种类不在 D3D12_CACHE_PAIR_* 之内：BAD_RECORD（数据来自进程外，可能
 *      损坏或出自别的格式）。
 *   1. 没有片元段：相容（没有段读 varying，固化的掩码不起作用）。
 *   2. 记录为 D3D12_CACHE_PAIR_VERTEX_FIXED 且掩码不等于像素段的掩码：
 *      NOPERSPECTIVE。顶点段按固化的掩码给那些槽预乘 w，像素段按自己的掩码除
 *      w，两者不同时插值结果错误。D3D12_CACHE_PAIR_VERTEX_DYNAMIC 在绘制时读
 *      像素段的掩码，这一步相容；D3D12_CACHE_PAIR_NONE 没有记录，这一步无从
 *      核对，按相容继续（调用方另写一行原因）。
 *   3. 槽号从小到大，两段都用到的槽分量位宽不同：SLOT_WIDTH。Valhall 上顶点段
 *      按寄存器原样把每个分量的位宽写进 varying 缓冲（bifrost_compile.c 的
 *      bi_emit_store_vary：STORE 的位数是分量数乘源的位宽，不经属性描述符换
 *      算），像素段按自己的输入格式读（LD_VAR_BUF 的源格式或属性描述符的格式都
 *      取像素段的 pan_shader_varying::format），两边位宽不同时读出的字节错位。
 *      分量个数不比：像素段少读的分量不影响已读的分量。
 * 软件变体不另判：它写进几何链的顶点输出缓冲，再由内部几何着色器的 rast 段按
 * 硬件变体的输出格式写 varying（panvk_vX_cmd_gs.c 取 hw->info.varyings.output），
 * 所以像素段看到的位宽就是硬件变体的。 */
static inline struct d3d12_cache_pair_result
d3d12_cache_pair_check(const struct d3d12_cache_pair_record *vertex_record,
                       const struct d3d12_cache_stage_interface *iface)
{
   struct d3d12_cache_pair_result r;
   uint32_t both;
   unsigned i;

   memset(&r, 0, sizeof(r));
   if (vertex_record == NULL || iface == NULL) {
      r.check = D3D12_CACHE_PAIR_NO_INPUT;
      return r;
   }
   if (vertex_record->kind > D3D12_CACHE_PAIR_VERTEX_FIXED) {
      r.check = D3D12_CACHE_PAIR_BAD_RECORD;
      r.vertex_value = vertex_record->kind;
      return r;
   }
   if (!iface->has_pixel)
      return r;

   if (vertex_record->kind == D3D12_CACHE_PAIR_VERTEX_FIXED &&
       vertex_record->noperspective != iface->pixel_noperspective) {
      r.check = D3D12_CACHE_PAIR_NOPERSPECTIVE;
      r.vertex_value = vertex_record->noperspective;
      r.pixel_value = iface->pixel_noperspective;
      return r;
   }

   both = iface->vertex_written & iface->pixel_read;
   for (i = 0; i < D3D12_CACHE_PAIR_SLOTS; i++) {
      if ((both & (1u << i)) == 0)
         continue;
      if (iface->vertex_bits[i] != iface->pixel_bits[i]) {
         r.check = D3D12_CACHE_PAIR_SLOT_WIDTH;
         r.slot = i;
         r.vertex_value = iface->vertex_bits[i];
         r.pixel_value = iface->pixel_bits[i];
         return r;
      }
   }
   return r;
}

/* ---- 缓存条目的头 -------------------------------------------------------- */

/* 写条目头：魔数、格式版本、键长、键的完整副本与配对记录。record 为空时写
 * D3D12_CACHE_PAIR_NONE 与掩码 0。dst_size 不足或 key 为空时返回 0 且不写；成功
 * 时返回写出的字节数（总是 D3D12_CACHE_HEADER_BYTES）。调用方按返回值判定，不要
 * 按"写了一半"处理。 */
static inline size_t
d3d12_cache_header_write_pair(void *dst, size_t dst_size,
                              const struct d3d12_cache_key *key,
                              const struct d3d12_cache_pair_record *record)
{
   uint8_t *p = dst;

   if (p == NULL || key == NULL || dst_size < D3D12_CACHE_HEADER_BYTES)
      return 0;

   d3d12_cache_write_u32(p + D3D12_CACHE_HEADER_OFF_MAGIC,
                         D3D12_CACHE_HEADER_MAGIC);
   d3d12_cache_write_u32(p + D3D12_CACHE_HEADER_OFF_VERSION,
                         D3D12_CACHE_FORMAT_VERSION);
   d3d12_cache_write_u32(p + D3D12_CACHE_HEADER_OFF_KEY_LENGTH,
                         D3D12_CACHE_KEY_BYTES);
   memcpy(p + D3D12_CACHE_HEADER_OFF_KEY, key->bytes, D3D12_CACHE_KEY_BYTES);
   d3d12_cache_write_u32(p + D3D12_CACHE_HEADER_OFF_PAIR_KIND,
                         record != NULL ? record->kind : D3D12_CACHE_PAIR_NONE);
   d3d12_cache_write_u32(p + D3D12_CACHE_HEADER_OFF_PAIR_NOPERSPECTIVE,
                         record != NULL ? record->noperspective : 0u);
   return D3D12_CACHE_HEADER_BYTES;
}

/* 不带配对记录的写法：种类 D3D12_CACHE_PAIR_NONE。像素段、计算着色器与不知道
 * 配对的写入方用它。 */
static inline size_t
d3d12_cache_header_write(void *dst, size_t dst_size,
                         const struct d3d12_cache_key *key)
{
   return d3d12_cache_header_write_pair(dst, dst_size, key, NULL);
}

/* 从已校验通过的条目头读回配对记录。data 与 size 的含义同
 * d3d12_cache_header_check；头放不下或参数为空时写出种类 NONE、掩码 0 并返回
 * 假。 */
static inline bool
d3d12_cache_header_read_pair(const void *data, size_t size,
                             struct d3d12_cache_pair_record *out)
{
   const uint8_t *p = data;

   if (out == NULL)
      return false;
   out->kind = D3D12_CACHE_PAIR_NONE;
   out->noperspective = 0u;
   if (p == NULL || size < D3D12_CACHE_HEADER_BYTES)
      return false;
   out->kind = d3d12_cache_read_u32(p + D3D12_CACHE_HEADER_OFF_PAIR_KIND);
   out->noperspective =
      d3d12_cache_read_u32(p + D3D12_CACHE_HEADER_OFF_PAIR_NOPERSPECTIVE);
   return true;
}

/* 校验条目头，返回第一处不符的原因码。次序固定：魔数、格式版本、键长、键的完整
 * 副本（先查头连同配对记录是否被截断，再逐字节比对）。配对记录的内容不在这里
 * 核：它只对图形的两段有意义，由 d3d12_cache_pair_check 判（种类不在定义之内时
 * 报 BAD_RECORD）。data 指向整个缓存的值的开头，size 是值的总长（可以大于头，
 * 后面是序列化的着色器，本函数不看）。 */
static inline enum d3d12_cache_check
d3d12_cache_header_check(const void *data, size_t size,
                         const struct d3d12_cache_key *key)
{
   const uint8_t *p = data;

   if (p == NULL)
      return D3D12_CACHE_CHECK_NO_DATA;
   if (key == NULL)
      return D3D12_CACHE_CHECK_NO_KEY;

   /* 逐段读之前先核这一段放得下：数据可能来自旧驱动或别的机器。 */
   if (size < D3D12_CACHE_HEADER_OFF_VERSION)
      return D3D12_CACHE_CHECK_SHORT_HEADER;
   if (d3d12_cache_read_u32(p + D3D12_CACHE_HEADER_OFF_MAGIC) !=
       D3D12_CACHE_HEADER_MAGIC)
      return D3D12_CACHE_CHECK_BAD_MAGIC;

   if (size < D3D12_CACHE_HEADER_OFF_KEY_LENGTH)
      return D3D12_CACHE_CHECK_SHORT_HEADER;
   if (d3d12_cache_read_u32(p + D3D12_CACHE_HEADER_OFF_VERSION) !=
       D3D12_CACHE_FORMAT_VERSION)
      return D3D12_CACHE_CHECK_BAD_VERSION;

   if (size < D3D12_CACHE_HEADER_OFF_KEY)
      return D3D12_CACHE_CHECK_SHORT_HEADER;
   if (d3d12_cache_read_u32(p + D3D12_CACHE_HEADER_OFF_KEY_LENGTH) !=
       D3D12_CACHE_KEY_BYTES)
      return D3D12_CACHE_CHECK_BAD_KEY_LENGTH;

   if (size < D3D12_CACHE_HEADER_BYTES)
      return D3D12_CACHE_CHECK_SHORT_KEY;
   if (memcmp(p + D3D12_CACHE_HEADER_OFF_KEY, key->bytes,
              D3D12_CACHE_KEY_BYTES) != 0)
      return D3D12_CACHE_CHECK_KEY_MISMATCH;

   return D3D12_CACHE_CHECK_OK;
}

/* ---- 0118 版的编译器元数据 ---------------------------------------------- */

/* 0118 版的元数据值 = 上面的条目头 + 编译器版本 8 字节（小端）。目标代码另存
 * 一份值，只有 PanVK 的序列化字节，不带条目头：ABI 版本一类的信息放元数据，
 * 不放目标代码。 */
#define D3D12_CACHE_METADATA_OFF_COMPILER D3D12_CACHE_HEADER_BYTES
#define D3D12_CACHE_METADATA_BYTES (D3D12_CACHE_HEADER_BYTES + 8u)

/* 写元数据值：条目头（含配对记录，record 为空时种类 NONE）加编译器版本。
 * dst_size 不足、dst 或 key 为空时返回 0 且不写；成功返回写出的字节数（总是
 * D3D12_CACHE_METADATA_BYTES）。 */
static inline size_t
d3d12_cache_metadata_write_pair(void *dst, size_t dst_size,
                                const struct d3d12_cache_key *key,
                                const struct d3d12_cache_pair_record *record,
                                uint64_t compiler_version)
{
   uint8_t *p = dst;

   if (p == NULL || key == NULL || dst_size < D3D12_CACHE_METADATA_BYTES)
      return 0;
   if (d3d12_cache_header_write_pair(dst, dst_size, key, record) !=
       D3D12_CACHE_HEADER_BYTES)
      return 0;
   d3d12_cache_write_u64(p + D3D12_CACHE_METADATA_OFF_COMPILER, compiler_version);
   return D3D12_CACHE_METADATA_BYTES;
}

/* 不带配对记录的写法（种类 D3D12_CACHE_PAIR_NONE）。编译器插件与用户态驱动都用
 * 带记录的 d3d12_cache_metadata_write_pair：像素段与计算着色器交种类 NONE 的
 * 记录，顶点段交 DYNAMIC 或 FIXED。 */
static inline size_t
d3d12_cache_metadata_write(void *dst, size_t dst_size,
                           const struct d3d12_cache_key *key,
                           uint64_t compiler_version)
{
   return d3d12_cache_metadata_write_pair(dst, dst_size, key, NULL,
                                          compiler_version);
}

/* 校验元数据值：先按 d3d12_cache_header_check 核条目头与键的副本，再比编译器
 * 版本。版本不同返回 D3D12_CACHE_CHECK_BAD_COMPILER；连版本 8 字节都放不下回
 * D3D12_CACHE_CHECK_SHORT_HEADER。size 可以大于元数据本身。 */
static inline enum d3d12_cache_check
d3d12_cache_metadata_check(const void *data, size_t size,
                           const struct d3d12_cache_key *key,
                           uint64_t compiler_version)
{
   enum d3d12_cache_check check = d3d12_cache_header_check(data, size, key);

   if (check != D3D12_CACHE_CHECK_OK)
      return check;
   if (size < D3D12_CACHE_METADATA_BYTES)
      return D3D12_CACHE_CHECK_SHORT_HEADER;
   if (d3d12_cache_read_u64((const uint8_t *)data +
                            D3D12_CACHE_METADATA_OFF_COMPILER) !=
       compiler_version)
      return D3D12_CACHE_CHECK_BAD_COMPILER;
   return D3D12_CACHE_CHECK_OK;
}

/* ---- 管线库的头 ---------------------------------------------------------- */

/* 库头里由本驱动算出的两项之外的字段：条目数。魔数、版本、编译器标识与设备标识
 * 由写头与校验的入参给出，不从读回的数据取值。 */
struct d3d12_cache_library_header {
   uint32_t entry_count;
};

/* 写库头。dst_size 不足或任一标识为空时返回 0 且不写；成功时返回写出的字节数
 * （总是 D3D12_CACHE_LIBRARY_HEADER_BYTES）。条目数超过上限时不写（调用方一侧
 * 已经按上限拒绝）。 */
static inline size_t
d3d12_cache_library_header_write(
   void *dst, size_t dst_size, const struct d3d12_cache_compiler_id *compiler,
   const struct d3d12_cache_device_id *device, uint32_t entry_count)
{
   uint8_t *p = dst;
   unsigned i;

   if (p == NULL || compiler == NULL || device == NULL ||
       dst_size < D3D12_CACHE_LIBRARY_HEADER_BYTES ||
       entry_count > D3D12_CACHE_LIBRARY_MAX_ENTRIES)
      return 0;

   d3d12_cache_write_u32(p + D3D12_CACHE_LIBRARY_HEADER_OFF_MAGIC,
                         D3D12_CACHE_LIBRARY_MAGIC);
   d3d12_cache_write_u32(p + D3D12_CACHE_LIBRARY_HEADER_OFF_VERSION,
                         D3D12_CACHE_LIBRARY_VERSION);
   memcpy(p + D3D12_CACHE_LIBRARY_HEADER_OFF_BUILD_ID, compiler->build_id,
          D3D12_CACHE_BUILD_ID_BYTES);
   for (i = 0; i < D3D12_CACHE_DXIL_VERSION_WORDS; i++)
      d3d12_cache_write_u32(
         p + D3D12_CACHE_LIBRARY_HEADER_OFF_DXIL_VERSION + i * 4u,
         compiler->dxil_spirv_version[i]);
   d3d12_cache_write_u32(p + D3D12_CACHE_LIBRARY_HEADER_OFF_ARCH, device->arch);
   d3d12_cache_write_u32(p + D3D12_CACHE_LIBRARY_HEADER_OFF_GPU_ID,
                         device->gpu_id);
   d3d12_cache_write_u32(p + D3D12_CACHE_LIBRARY_HEADER_OFF_VARIANT,
                         device->variant);
   d3d12_cache_write_u32(p + D3D12_CACHE_LIBRARY_HEADER_OFF_RESERVED, 0u);
   d3d12_cache_write_u32(p + D3D12_CACHE_LIBRARY_HEADER_OFF_ENTRY_COUNT,
                         entry_count);
   return D3D12_CACHE_LIBRARY_HEADER_BYTES;
}

/* 校验库头，返回第一处不符的原因码。次序固定：长度（头本身是否满）、魔数、格式
 * 版本、编译器标识的构建串与版本号、设备标识的三项与保留位、条目数。out 非空时
 * 写出条目数（校验通过时才有意义）。头不符是应用拿到失败的唯一情形：库数据来自
 * 应用，头不符时不建库，条目不符时丢弃该条目。 */
static inline enum d3d12_cache_check
d3d12_cache_library_header_check(
   const void *data, size_t size, const struct d3d12_cache_compiler_id *compiler,
   const struct d3d12_cache_device_id *device,
   struct d3d12_cache_library_header *out)
{
   const uint8_t *p = data;
   uint32_t count;
   unsigned i;

   if (p == NULL)
      return D3D12_CACHE_CHECK_NO_DATA;
   if (compiler == NULL || device == NULL)
      return D3D12_CACHE_CHECK_NO_IDENTITY;
   if (size < D3D12_CACHE_LIBRARY_HEADER_BYTES)
      return D3D12_CACHE_CHECK_SHORT_HEADER;

   if (d3d12_cache_read_u32(p + D3D12_CACHE_LIBRARY_HEADER_OFF_MAGIC) !=
       D3D12_CACHE_LIBRARY_MAGIC)
      return D3D12_CACHE_CHECK_BAD_MAGIC;
   if (d3d12_cache_read_u32(p + D3D12_CACHE_LIBRARY_HEADER_OFF_VERSION) !=
       D3D12_CACHE_LIBRARY_VERSION)
      return D3D12_CACHE_CHECK_BAD_VERSION;

   if (memcmp(p + D3D12_CACHE_LIBRARY_HEADER_OFF_BUILD_ID, compiler->build_id,
              D3D12_CACHE_BUILD_ID_BYTES) != 0)
      return D3D12_CACHE_CHECK_BAD_COMPILER;
   for (i = 0; i < D3D12_CACHE_DXIL_VERSION_WORDS; i++) {
      if (d3d12_cache_read_u32(p + D3D12_CACHE_LIBRARY_HEADER_OFF_DXIL_VERSION +
                               i * 4u) != compiler->dxil_spirv_version[i])
         return D3D12_CACHE_CHECK_BAD_COMPILER;
   }

   if (d3d12_cache_read_u32(p + D3D12_CACHE_LIBRARY_HEADER_OFF_ARCH) !=
          device->arch ||
       d3d12_cache_read_u32(p + D3D12_CACHE_LIBRARY_HEADER_OFF_GPU_ID) !=
          device->gpu_id ||
       d3d12_cache_read_u32(p + D3D12_CACHE_LIBRARY_HEADER_OFF_VARIANT) !=
          device->variant ||
       d3d12_cache_read_u32(p + D3D12_CACHE_LIBRARY_HEADER_OFF_RESERVED) != 0u)
      return D3D12_CACHE_CHECK_BAD_DEVICE;

   count = d3d12_cache_read_u32(
      p + D3D12_CACHE_LIBRARY_HEADER_OFF_ENTRY_COUNT);
   if (count > D3D12_CACHE_LIBRARY_MAX_ENTRIES)
      return D3D12_CACHE_CHECK_BAD_ENTRY_COUNT;

   if (out != NULL)
      out->entry_count = count;
   return D3D12_CACHE_CHECK_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CACHE_RULES_H */
