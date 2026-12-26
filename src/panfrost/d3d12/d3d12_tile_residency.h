/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 保留资源的驻留表（模块文档 rk3588gpu-win/docs/d3d12/tiled/tier2/）。
 *
 * 每个保留资源一张驻留表：一块 GPU 可读的缓冲，开头是固定 288 字节的表头，表头
 * 之后每个块一个字节（1 表示已映射到堆，0 表示 NULL）。着色器降级按它回答
 * CheckAccessFullyMapped：辅助数组里写着表的 GPU 地址与视图起点（d3d12_bind_layout.h
 * 的 D3D12_DXIL_BINDING_AUX_*_RESIDENCY，编码见下文"辅助数组里的取值"），地址为 0
 * 表示不是保留资源、恒为全部映射。
 * 编译期不知道视图背后是哪种格式的资源，所以块形状、标准级数与每级的块号都写
 * 在表头里，降级只按下面的偏移常量读。
 *
 * 表头（全部字段 32 位小端，偏移见 D3D12_TILE_RESIDENCY_OFF_*）：
 *
 *   0   version         D3D12_TILE_RESIDENCY_VERSION
 *   4   header_bytes    表头字节数，即第一个块字节的偏移（288）
 *   8   tile_width      块宽：纹理按纹素，缓冲按字节（65536）
 *   12  tile_height     块高：纹理按纹素，缓冲为 1
 *   16  standard_mips   标准级数；缓冲为 1（整段缓冲当作一级、一行块）
 *   20  packed_mips     打包级数；没有打包级时为 0
 *   24  array_size      切片数；缓冲为 1
 *   28  slice_bytes     每切片的块字节数 = 每切片标准块数 +（有打包级时 1）
 *   32  mips[16]        每个标准级 16 字节：起始块号（切片内）、宽方向块数、
 *                       高方向块数、保留 0；标准级之后的项为 0
 *
 * 块字节的位置：标准级 m 上块 (x, y)、切片 s 的字节在
 *   header_bytes + s × slice_bytes + mips[m].start + y × mips[m].width + x；
 * 有打包级时切片 s 的打包段整体一个字节，在
 *   header_bytes + s × slice_bytes + slice_bytes − 1，
 * 本切片的打包块全部映射时为 1，否则为 0（打包段按规范只能整体映射或整体不映射；
 * 拆堆只改掉其中几块时也按"不全"记 0，偏向回答"未映射"）。缓冲的块 i 在
 * header_bytes + i。
 *
 * 写入：表建立时 CPU 写表头、块字节全 0（此时 GPU 还不能访问资源）。此后映射
 * 每次变化都在同一条队列、页表更新的完成点之后，以一次 GPU 小拷贝写进变化的
 * 字节（cmd_update_buffer：录制时把这几个字节拷进命令缓冲，GPU 执行时写进表），
 * 不由 CPU 直接改正在被 GPU 读的表。本文件给出表头与块字节的纯函数、表的建拆
 * 与"把期望的字节录进命令缓冲"三件事；何时、在哪条队列上录与交由
 * d3d12_reserved.c 决定。
 *
 * 每资源的额外内存：表经驱动内嵌堆分配，按 64 KiB 取整（d3d12_heap_create_embedded），
 * 另有两份与块字节同长的 CPU 副本（已交出的与期望的）。
 *
 * 辅助数组里的取值（位置见 d3d12_bind_layout.h 的 D3D12_DXIL_BINDING_AUX_*_RESIDENCY）：
 *
 * - 纹理视图（SRV、UAV）的 8 字节是 表地址 | 视图起始 mip | 视图起始切片 << 4，
 *   掩码与移位见 D3D12_TILE_RESIDENCY_AUX_*。着色器按视图内的坐标访问，要加上视图
 *   的起始 mip 与起始切片才能换成资源的块号，而纹理视图的辅助数组里没有别的地方
 *   放这两个数。表经驱动内嵌堆分配，GPU 地址按 64 KiB 对齐（建表时核对，不对齐时
 *   拒建），低 16 位因此空出：第 0～3 位放起始 mip（D3D12 的 MostDetailedMip 或
 *   MipSlice，二维纹理至多 15 级，取值 0～14），第 4～15 位放起始切片
 *   （FirstArraySlice，数组至多 2048 片，取值 0～2047，需 11 位）。取低 16 位以外的
 *   部分得表地址，为 0 表示不是保留资源（这时 mip 与切片两段也写 0）。
 * - 缓冲视图（原始与结构化写在辅助 8～15 字节，类型化写在 0～7 字节）的 8 字节是
 *   视图起点对 65536 的余数（第 0～15 位）| 视图起点所在的块号 << 16（第 16～39 位）|
 *   表地址 >> 16 << 40（第 40～63 位），掩码与移位见 D3D12_TILE_RESIDENCY_BUFFER_AUX_*。
 *   视图起点必须单独写进来：辅助数组的其它字节里没有它。原始与结构化缓冲的辅助
 *   0～7 字节（翻译库按 untyped_offset 读的 {偏移, 字节数}）的偏移恒为 0，视图起点已
 *   算进硬件描述符的基址（d3d12_buffer_view.c 的 d3d12_bview_write_elements：基址 =
 *   资源地址 + FirstElement × 元素字节数）；类型化缓冲的辅助 8～15 字节（按
 *   typed_offset 读的 {e, 元素数}）里的 e 只是 FirstElement 对 64 字节对齐取余的部分
 *   （d3d12_bview_write_typed），起点的其余部分同样在硬件描述符的基址里。视图起点
 *   （字节）= FirstElement × 元素字节数：原始缓冲的元素是 4 字节，结构化缓冲是
 *   StructureByteStride，类型化缓冲是格式的字节数。
 *   着色器的拆法：访问在视图内的字节偏移为 off 时，
 *     块号   = 第 16～39 位 + (第 0～15 位 + off) / 65536，
 *     表地址 = 第 40～63 位 << 16，
 *   第 40～63 位为 0 表示不是保留资源（这时整 64 位为 0），恒为全部映射。
 *   两个上界：表地址须小于 2^40（建表时核对，不满足时拒建资源），因为 Mali 的 GPU
 *   虚拟地址窗口在 2^40 以内（首窗或数据窗，都在 512 GiB 以内；开发板实测首窗为
 *   [0x100000000, 0x200000000)，应用堆的数据窗从其后的空窗起），64 KiB 对齐的地址
 *   右移 16 位后放得进 24 位；视图起点
 *   所在的块号须小于 2^24（即起点小于 1 TiB，建视图时核对，不满足时写空描述符），
 *   D3D12 的缓冲远小于 1 TiB。
 *
 * 文档：D12-TILE-TIER2
 */

#ifndef D3D12_TILE_RESIDENCY_H
#define D3D12_TILE_RESIDENCY_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_device;
struct d3d12_reserved_mapping;
struct d3d12_tile_space;

#define D3D12_TILE_RESIDENCY_VERSION 1u
/* 表头里每级一项的个数：二维纹理最多 15 级，取 16 与 d3d12_tile_rules.h 的
 * D3D12_TILE_MAX_MIPS 相同。 */
#define D3D12_TILE_RESIDENCY_MAX_MIPS 16u
#define D3D12_TILE_RESIDENCY_MIP_BYTES 16u

/* 表头各字段的字节偏移（着色器降级按这些常量读）。 */
#define D3D12_TILE_RESIDENCY_OFF_VERSION 0u
#define D3D12_TILE_RESIDENCY_OFF_HEADER_BYTES 4u
#define D3D12_TILE_RESIDENCY_OFF_TILE_WIDTH 8u
#define D3D12_TILE_RESIDENCY_OFF_TILE_HEIGHT 12u
#define D3D12_TILE_RESIDENCY_OFF_STANDARD_MIPS 16u
#define D3D12_TILE_RESIDENCY_OFF_PACKED_MIPS 20u
#define D3D12_TILE_RESIDENCY_OFF_ARRAY_SIZE 24u
#define D3D12_TILE_RESIDENCY_OFF_SLICE_BYTES 28u
#define D3D12_TILE_RESIDENCY_OFF_MIPS 32u
/* 一级之内三个字段的偏移（相对该级那一项的起点）。 */
#define D3D12_TILE_RESIDENCY_MIP_OFF_START 0u
#define D3D12_TILE_RESIDENCY_MIP_OFF_WIDTH 4u
#define D3D12_TILE_RESIDENCY_MIP_OFF_HEIGHT 8u
#define D3D12_TILE_RESIDENCY_HEADER_BYTES                                    \
   (D3D12_TILE_RESIDENCY_OFF_MIPS +                                         \
    D3D12_TILE_RESIDENCY_MAX_MIPS * D3D12_TILE_RESIDENCY_MIP_BYTES)

/* 辅助数组取值的位段：纹理视图与缓冲视图两种编码（见文件头"辅助数组里的取值"）。
 * 表地址的对齐取 64 KiB：驱动内嵌堆的 GPU 地址按 64 KiB 对齐。
 *
 * 纹理视图：表地址 | 起始 mip << 0 | 起始切片 << 4。 */
#define D3D12_TILE_RESIDENCY_TABLE_ALIGN 65536u
#define D3D12_TILE_RESIDENCY_AUX_ADDRESS_MASK                                \
   (~(uint64_t)(D3D12_TILE_RESIDENCY_TABLE_ALIGN - 1u))
#define D3D12_TILE_RESIDENCY_AUX_MIP_SHIFT 0u
#define D3D12_TILE_RESIDENCY_AUX_MIP_MASK 0xfu
#define D3D12_TILE_RESIDENCY_AUX_SLICE_SHIFT 4u
#define D3D12_TILE_RESIDENCY_AUX_SLICE_MASK 0xfffu

_Static_assert((D3D12_TILE_RESIDENCY_TABLE_ALIGN &
                (D3D12_TILE_RESIDENCY_TABLE_ALIGN - 1u)) == 0u,
               "the table alignment is a power of two");
_Static_assert(((uint64_t)D3D12_TILE_RESIDENCY_AUX_SLICE_MASK
                << D3D12_TILE_RESIDENCY_AUX_SLICE_SHIFT) <
                  D3D12_TILE_RESIDENCY_TABLE_ALIGN,
               "the mip and slice fields fit below the table alignment");
_Static_assert(D3D12_TILE_RESIDENCY_AUX_MIP_MASK <
                  (1u << D3D12_TILE_RESIDENCY_AUX_SLICE_SHIFT),
               "the mip field ends below the slice field");
_Static_assert(D3D12_TILE_RESIDENCY_AUX_SLICE_MASK >= 2047u,
               "the slice field holds FirstArraySlice up to 2047");

/* 组纹理视图辅助数组的 8 字节：address 为 0（不是保留资源）时写 0、回真。address
 * 低 16 位不为 0、base_mip 大于 15 或 base_layer 大于 4095 时回假、不写 *out（调用方
 * 写原因并拒建视图）。 */
static inline bool
d3d12_tile_residency_texture_aux(uint64_t address, uint32_t base_mip,
                                 uint32_t base_layer, uint64_t *out)
{
   if (address == 0u) {
      *out = 0u;
      return true;
   }
   if ((address & ~D3D12_TILE_RESIDENCY_AUX_ADDRESS_MASK) != 0u ||
       base_mip > D3D12_TILE_RESIDENCY_AUX_MIP_MASK ||
       base_layer > D3D12_TILE_RESIDENCY_AUX_SLICE_MASK)
      return false;
   *out = address |
          ((uint64_t)base_mip << D3D12_TILE_RESIDENCY_AUX_MIP_SHIFT) |
          ((uint64_t)base_layer << D3D12_TILE_RESIDENCY_AUX_SLICE_SHIFT);
   return true;
}

/* 缓冲视图：起点余数（第 0～15 位）| 起点块号 << 16（第 16～39 位）| 表地址 >> 16 << 40
 * （第 40～63 位）。块的字节数与表地址的对齐同为 65536，余数与表地址的移位都取 16。
 * 表地址的上界 2^40：Mali 的 GPU 虚拟地址窗口在 2^40 以内（首窗或数据窗，都在 512 GiB
 * 以内；开发板实测首窗为 [0x100000000, 0x200000000)）。块号的上界 2^24 块即 1 TiB，
 * D3D12 的缓冲远小于此。 */
#define D3D12_TILE_RESIDENCY_BUFFER_TILE_BYTES 65536u
#define D3D12_TILE_RESIDENCY_BUFFER_AUX_REMAINDER_SHIFT 0u
#define D3D12_TILE_RESIDENCY_BUFFER_AUX_REMAINDER_MASK 0xffffu
#define D3D12_TILE_RESIDENCY_BUFFER_AUX_TILE_SHIFT 16u
#define D3D12_TILE_RESIDENCY_BUFFER_AUX_TILE_MASK 0xffffffu
#define D3D12_TILE_RESIDENCY_BUFFER_AUX_ADDRESS_SHIFT 40u
#define D3D12_TILE_RESIDENCY_BUFFER_AUX_ADDRESS_MASK 0xffffffu
/* 表地址在辅助取值里右移的位数（64 KiB 对齐的低 16 位恒为 0，不存）。 */
#define D3D12_TILE_RESIDENCY_BUFFER_AUX_ADDRESS_DROP 16u
/* 表地址的上界（不含）：2^40。 */
#define D3D12_TILE_RESIDENCY_ADDRESS_LIMIT ((uint64_t)1u << 40)

_Static_assert(D3D12_TILE_RESIDENCY_BUFFER_TILE_BYTES ==
                  D3D12_TILE_RESIDENCY_BUFFER_AUX_REMAINDER_MASK + 1u,
               "the remainder field holds one buffer tile");
_Static_assert(D3D12_TILE_RESIDENCY_TABLE_ALIGN ==
                  (1u << D3D12_TILE_RESIDENCY_BUFFER_AUX_ADDRESS_DROP),
               "the dropped address bits are the table alignment");
_Static_assert(D3D12_TILE_RESIDENCY_BUFFER_AUX_TILE_SHIFT + 24u ==
                  D3D12_TILE_RESIDENCY_BUFFER_AUX_ADDRESS_SHIFT,
               "the tile field ends where the address field starts");
_Static_assert(D3D12_TILE_RESIDENCY_BUFFER_AUX_ADDRESS_SHIFT + 24u == 64u,
               "the address field ends at bit 63");
_Static_assert(((uint64_t)D3D12_TILE_RESIDENCY_BUFFER_AUX_ADDRESS_MASK + 1u)
                     << D3D12_TILE_RESIDENCY_BUFFER_AUX_ADDRESS_DROP ==
                  D3D12_TILE_RESIDENCY_ADDRESS_LIMIT,
               "the address field holds every address below the limit");

/* 组缓冲视图辅助数组的 8 字节。address 是驻留表地址，为 0（不是保留资源）时写 0、
 * 回真；view_start 是视图在资源内的起点（字节）。address 低 16 位不为 0、不小于
 * D3D12_TILE_RESIDENCY_ADDRESS_LIMIT，或 view_start / 65536 不小于 2^24 时回假、
 * 不写 *out（调用方写原因并拒建视图）。 */
static inline bool
d3d12_tile_residency_buffer_aux(uint64_t address, uint64_t view_start,
                                uint64_t *out)
{
   const uint64_t tile = view_start / D3D12_TILE_RESIDENCY_BUFFER_TILE_BYTES;

   if (address == 0u) {
      *out = 0u;
      return true;
   }
   if ((address & ~D3D12_TILE_RESIDENCY_AUX_ADDRESS_MASK) != 0u ||
       address >= D3D12_TILE_RESIDENCY_ADDRESS_LIMIT ||
       tile > D3D12_TILE_RESIDENCY_BUFFER_AUX_TILE_MASK)
      return false;
   *out = ((view_start % D3D12_TILE_RESIDENCY_BUFFER_TILE_BYTES)
           << D3D12_TILE_RESIDENCY_BUFFER_AUX_REMAINDER_SHIFT) |
          (tile << D3D12_TILE_RESIDENCY_BUFFER_AUX_TILE_SHIFT) |
          ((address >> D3D12_TILE_RESIDENCY_BUFFER_AUX_ADDRESS_DROP)
           << D3D12_TILE_RESIDENCY_BUFFER_AUX_ADDRESS_SHIFT);
   return true;
}

/* 拆缓冲视图的辅助取值：表地址（为 0 表示不是保留资源）。 */
static inline uint64_t
d3d12_tile_residency_buffer_aux_address(uint64_t aux)
{
   return ((aux >> D3D12_TILE_RESIDENCY_BUFFER_AUX_ADDRESS_SHIFT) &
           D3D12_TILE_RESIDENCY_BUFFER_AUX_ADDRESS_MASK)
          << D3D12_TILE_RESIDENCY_BUFFER_AUX_ADDRESS_DROP;
}

/* 拆缓冲视图的辅助取值：视图起点所在的块号。 */
static inline uint32_t
d3d12_tile_residency_buffer_aux_tile(uint64_t aux)
{
   return (uint32_t)((aux >> D3D12_TILE_RESIDENCY_BUFFER_AUX_TILE_SHIFT) &
                     D3D12_TILE_RESIDENCY_BUFFER_AUX_TILE_MASK);
}

/* 拆缓冲视图的辅助取值：视图起点对 65536 的余数。 */
static inline uint32_t
d3d12_tile_residency_buffer_aux_remainder(uint64_t aux)
{
   return (uint32_t)((aux >> D3D12_TILE_RESIDENCY_BUFFER_AUX_REMAINDER_SHIFT) &
                     D3D12_TILE_RESIDENCY_BUFFER_AUX_REMAINDER_MASK);
}

/* 视图内字节偏移 offset 处的访问落在资源的哪一块（着色器降级按同一算式拆）。 */
static inline uint64_t
d3d12_tile_residency_buffer_aux_tile_at(uint64_t aux, uint64_t offset)
{
   return (uint64_t)d3d12_tile_residency_buffer_aux_tile(aux) +
          ((uint64_t)d3d12_tile_residency_buffer_aux_remainder(aux) + offset) /
             D3D12_TILE_RESIDENCY_BUFFER_TILE_BYTES;
}

struct d3d12_tile_residency_mip {
   uint32_t start_tile_in_slice;
   uint32_t width_in_tiles;
   uint32_t height_in_tiles;
   uint32_t reserved;
};

struct d3d12_tile_residency_header {
   uint32_t version;
   uint32_t header_bytes;
   uint32_t tile_width;
   uint32_t tile_height;
   uint32_t standard_mips;
   uint32_t packed_mips;
   uint32_t array_size;
   uint32_t slice_bytes;
   struct d3d12_tile_residency_mip mips[D3D12_TILE_RESIDENCY_MAX_MIPS];
};

_Static_assert(sizeof(struct d3d12_tile_residency_header) ==
                  D3D12_TILE_RESIDENCY_HEADER_BYTES,
               "the residency header is 288 bytes");
_Static_assert(D3D12_TILE_RESIDENCY_HEADER_BYTES == 288u,
               "the residency header is 288 bytes");
_Static_assert(offsetof(struct d3d12_tile_residency_header, version) ==
                  D3D12_TILE_RESIDENCY_OFF_VERSION,
               "version at 0");
_Static_assert(offsetof(struct d3d12_tile_residency_header, header_bytes) ==
                  D3D12_TILE_RESIDENCY_OFF_HEADER_BYTES,
               "header_bytes at 4");
_Static_assert(offsetof(struct d3d12_tile_residency_header, tile_width) ==
                  D3D12_TILE_RESIDENCY_OFF_TILE_WIDTH,
               "tile_width at 8");
_Static_assert(offsetof(struct d3d12_tile_residency_header, tile_height) ==
                  D3D12_TILE_RESIDENCY_OFF_TILE_HEIGHT,
               "tile_height at 12");
_Static_assert(offsetof(struct d3d12_tile_residency_header, standard_mips) ==
                  D3D12_TILE_RESIDENCY_OFF_STANDARD_MIPS,
               "standard_mips at 16");
_Static_assert(offsetof(struct d3d12_tile_residency_header, packed_mips) ==
                  D3D12_TILE_RESIDENCY_OFF_PACKED_MIPS,
               "packed_mips at 20");
_Static_assert(offsetof(struct d3d12_tile_residency_header, array_size) ==
                  D3D12_TILE_RESIDENCY_OFF_ARRAY_SIZE,
               "array_size at 24");
_Static_assert(offsetof(struct d3d12_tile_residency_header, slice_bytes) ==
                  D3D12_TILE_RESIDENCY_OFF_SLICE_BYTES,
               "slice_bytes at 28");
_Static_assert(offsetof(struct d3d12_tile_residency_header, mips) ==
                  D3D12_TILE_RESIDENCY_OFF_MIPS,
               "mips at 32");
_Static_assert(sizeof(struct d3d12_tile_residency_mip) ==
                  D3D12_TILE_RESIDENCY_MIP_BYTES,
               "one mip entry is 16 bytes");
_Static_assert(offsetof(struct d3d12_tile_residency_mip, start_tile_in_slice) ==
                  D3D12_TILE_RESIDENCY_MIP_OFF_START,
               "start at 0");
_Static_assert(offsetof(struct d3d12_tile_residency_mip, width_in_tiles) ==
                  D3D12_TILE_RESIDENCY_MIP_OFF_WIDTH,
               "width at 4");
_Static_assert(offsetof(struct d3d12_tile_residency_mip, height_in_tiles) ==
                  D3D12_TILE_RESIDENCY_MIP_OFF_HEIGHT,
               "height at 8");

/* ---- 纯函数（不分配、不写日志，单测在 CPU 上直接调用） ------------------- */

/* 按块号空间填表头。space 为空或标准级数超过表头容量时回假、不写输出。 */
bool
d3d12_tile_residency_header_fill(const struct d3d12_tile_space *space,
                                 struct d3d12_tile_residency_header *out);

/* 块字节的总数（不含表头）= 切片数 × 每切片字节数。space 为空时返回 0。 */
uint32_t
d3d12_tile_residency_data_bytes(const struct d3d12_tile_space *space);

/* 块号 tile 的字节在块字节里的下标（不含表头）；打包块回本切片打包字节的下标。
 * 块号越界时返回 UINT32_MAX。 */
uint32_t
d3d12_tile_residency_byte_of_tile(const struct d3d12_tile_space *space,
                                  uint32_t tile);

/* 按映射表算期望的块字节：标准块映到堆为 1、NULL 为 0；打包段本切片全部映射为
 * 1。out 有 d3d12_tile_residency_data_bytes(space) 字节。 */
void
d3d12_tile_residency_compute(const struct d3d12_tile_space *space,
                             const struct d3d12_reserved_mapping *map,
                             uint8_t *out);

/* ---- 表对象 --------------------------------------------------------------- */

struct d3d12_tile_residency;

/* 建一张表：驱动内嵌堆（L0、写合并、只放缓冲，按 64 KiB 取整），CPU 写表头、
 * 块字节全 0；两份 CPU 副本同为全 0。entry 与 owner 写进失败的原因行。成功回
 * S_OK；块号空间不合表头容量返回 E_INVALIDARG，内存不足返回 E_OUTOFMEMORY，建堆失败
 * 返回它的 HRESULT，表的 GPU 地址不按 D3D12_TILE_RESIDENCY_TABLE_ALIGN 对齐（纹理
 * 视图的辅助取值放不下起始 mip 与切片）或不小于 D3D12_TILE_RESIDENCY_ADDRESS_LIMIT
 * （缓冲视图的辅助取值放不下表地址）返回 E_FAIL；失败时 *out 为空、原因已写出。 */
HRESULT
d3d12_tile_residency_create(struct d3d12_device *dev,
                            const struct d3d12_tile_space *space,
                            const char *entry, const void *owner,
                            struct d3d12_tile_residency **out);

/* 拆表。调用方已等过最后一次写表的拷贝的完成点。res 为空时不动作。 */
void
d3d12_tile_residency_destroy(struct d3d12_tile_residency *res);

/* 表的 GPU 地址（写进辅助数组）。res 为空时返回 0。 */
uint64_t
d3d12_tile_residency_address(const struct d3d12_tile_residency *res);

/* 按映射表算期望的块字节，与已交出的副本比较：有不同回真（随后由
 * d3d12_tile_residency_record 录进命令缓冲），相同回假。调用方持设备的
 * reserved_lock（映射表在锁内有效）。 */
bool
d3d12_tile_residency_prepare(struct d3d12_tile_residency *res,
                             const struct d3d12_tile_space *space,
                             const struct d3d12_reserved_mapping *map);

/* 把期望与已交出不同的那一段（向 4 字节对齐扩展，每次至多 65536 字节）以
 * cmd_update_buffer 录进 cmdbuf。成功返回 S_OK；后端缺入口或表没有缓冲对象回
 * E_FAIL，录制失败回后端的返回码，原因行已写出（资源、偏移、长度、返回码）。 */
HRESULT
d3d12_tile_residency_record(struct d3d12_tile_residency *res, void *cmdbuf,
                            const char *entry);

/* 录进的拷贝已交出：期望的字节成为已交出的副本。 */
void
d3d12_tile_residency_commit(struct d3d12_tile_residency *res);

/* 已交出的副本里有没有 0 字节（有 NULL 块，页表里有块指向零页）。 */
bool
d3d12_tile_residency_has_null(const struct d3d12_tile_residency *res);

/* 已交出的块字节（单测核对用）。*out_bytes 写字节数。 */
const uint8_t *
d3d12_tile_residency_bytes(const struct d3d12_tile_residency *res,
                           uint32_t *out_bytes);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_TILE_RESIDENCY_H */
