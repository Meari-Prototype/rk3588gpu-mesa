/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-DRAW-BNDL
 */

/*
 * Bundle 命令列表的命令包（模块文档 rk3588gpu-win/docs/d3d12/draw/bundles/）。
 *
 * 命令包存在 Bundle 列表自己的 CPU 内存里，不从 PanVK 命令池取：Bundle 不建命
 * 令缓冲，关闭之后按次序重放。追加按块增长，块 256 KiB、包按 8 字节对齐，照
 * vkd3d-proton [参考: ext-src/vkd3d-proton/libs/vkd3d/vkd3d_private.h:3620-3621]
 * 与它的 d3d12_bundle_allocator_alloc_chunk_data
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/bundle.c:29-57]。理由：一次 Bundle 录制
 * 常有上千个包，每包 8～数百字节；块让追加的代价与包数无关，块的内存跨复位复
 * 用，销毁时一次释放。包不跨块，放不下的包单独占一块（比一块大的包按它的大小
 * 建块），遍历因此只看块内的 used。
 *
 * 块是一节头加紧随其后的数据，一次分配：块数就是分配数，销毁行里的"建与释放
 * 的块数"据此核对。每块的头是 16 字节，8 字节对齐成立，包头的指针按
 * D3D12_CMD_BUNDLE_ALIGNMENT 对齐。
 *
 * 状态由命令列表一方驱动：复位进入录制中、关闭进入已关闭、录制中出错进入出错。
 * 追加只在录制中接受，其余状态写一行原因（同一状态只在第一次写出）并回假；
 * 内存不足与长度溢出同样写原因、回假，Bundle 保持原样，由调用方按后端失败处
 * 理。
 *
 * 文件后半是各录制入口的落点（d3d12_cmd_bundle.h）：不是 Bundle 时回假、调用
 * 方继续走直接列表；是 Bundle 时把参数的一份副本追加成一个命令包。参数在这里
 * 复制（数组按个数复制），录制之后调用方的数组可以改。参数不合法（个数超出本
 * 驱动的上限、数组为空）写原因、不录；追加失败按后端失败处理。
 *
 * 末尾是重放入口（pfnExecuteBundle，命令列表表下标 15）：直接列表按命令包的
 * 次序调与直接列表相同的内部函数，Bundle 自己不改。Bundle 不继承调用方的管线
 * 状态、图元拓扑与视图实例掩码。管线状态由运行时落实：运行时把建列表时给的管线
 * 状态（没有给时是缺省初始状态）录成 Bundle 里的包，重放照办就落到调用方。拓扑
 * 与掩码在重放开始时由这里把调用方的值置为未定义与 0。深度范围与混合系数一样：
 * Bundle 继承调用方的起始值，Bundle 里设过的值在重放后留在调用方。重放之后的其
 * 余状态也留在调用方（编程指南的"Graphics pipeline state inheritance"）。
 *
 * 光线追踪的两项（pfnSetPipelineState1 与 pfnDispatchRays）同样录成命令包：前者存
 * 状态对象句柄，后者存运行时的整份 D3D12DDIARG_DISPATCH_RAYS_0054。对象建没建成、
 * 描述合不合规范都由重放一侧核对：两个入口与直接列表共用（d3d12_cmd_rays.h），
 * Bundle 里的调用与直接列表上的同一个调用因此得到相同的结果与相同的原因行。
 */

#include "d3d12_cmd_bundle.h"

#include <stdlib.h>
#include <string.h>

#include "d3d12_cmd_copy.h"
#include "d3d12_cmd_dispatch.h"
#include "d3d12_cmd_draw.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_rays.h"
#include "d3d12_cmd_root.h"
#include "d3d12_cmd_signature.h"
#include "d3d12_log.h"
#include "d3d12_root_signature.h"

/* 块大小与包对齐。取值与理由见文件开头的注释。 */
#define D3D12_CMD_BUNDLE_BLOCK_SIZE (256u * 1024u)
#define D3D12_CMD_BUNDLE_ALIGNMENT 8u

/* 块链的一节：cap 是这一节能放的总字节数，used 是本次录制已经放进去的字节数，
 * 数据紧跟在头之后。32 位下指针占 4 字节，补一段保留字段，使 cap 与 used 仍在
 * 64 位下的偏移（8、12），块头在两种架构上同为 16 字节。 */
struct d3d12_cmd_bundle_block {
   struct d3d12_cmd_bundle_block *next;
#if defined(_M_IX86)
   uint32_t reserved;
#endif
   uint32_t cap;
   uint32_t used;
};

/* 包头之后的数据按 8 字节对齐：malloc 交回的地址按 16 字节对齐，块头的大小是
 * 8 的倍数。 */
_Static_assert(sizeof(struct d3d12_cmd_bundle_block) % D3D12_CMD_BUNDLE_ALIGNMENT ==
                  0,
               "the bundle block header keeps the packet data 8-byte aligned");
_Static_assert(sizeof(struct d3d12_cmd_bundle_packet) == 8,
               "the bundle packet header is a 32-bit type and a 32-bit size");

/* 变长参数的上限与直接列表一侧核对：顶点缓冲的槽位数与一组根常量的最大双字
 * 数见 d3d12_cmd_bundle.h。两处改了一边而没改另一边时这里编译不过。 */
_Static_assert(D3D12_CMD_BUNDLE_MAX_VERTEX_BUFFERS ==
                  D3D12_CMD_DRAW_MAX_VERTEX_BUFFERS,
               "the bundle vertex buffer slots match the command list limit");
_Static_assert(D3D12_CMD_BUNDLE_MAX_ROOT_CONSTANTS == D3D12_RSIG_MAX_DWORDS,
               "the bundle root constants match the root signature limit");

/* 光追派发的命令包整份存下运行时的描述：包里的字节数就是 DDI 结构的大小，参数
 * 的布局与运行时交来的相同（不另立一份字段表，避免两处对不上）。 */
_Static_assert(sizeof(struct d3d12_cmd_bundle_dispatch_rays) ==
                  sizeof(D3D12DDIARG_DISPATCH_RAYS_0054),
               "the bundle ray dispatch packet stores the DDI description whole");

static const char *
bundle_state_name(enum d3d12_cmd_bundle_state state)
{
   switch (state) {
   case D3D12_CMD_BUNDLE_STATE_RECORDING:
      return "recording";
   case D3D12_CMD_BUNDLE_STATE_CLOSED:
      return "closed";
   case D3D12_CMD_BUNDLE_STATE_ERROR:
      return "error";
   }
   return "unknown";
}

/* 块的数据起点。 */
static unsigned char *
bundle_block_data(struct d3d12_cmd_bundle_block *block)
{
   return (unsigned char *)(block + 1);
}

static const unsigned char *
bundle_block_data_const(const struct d3d12_cmd_bundle_block *block)
{
   return (const unsigned char *)(block + 1);
}

/* 新建一块接在块链的尾上，容量由调用方定（不小于一个包的总长度）。失败回空，
 * 块链不变。 */
static struct d3d12_cmd_bundle_block *
bundle_block_alloc(struct d3d12_cmd_bundle *bundle, uint32_t cap)
{
   struct d3d12_cmd_bundle_block *block = malloc(sizeof(*block) + (size_t)cap);

   if (block == NULL)
      return NULL;
   block->next = NULL;
   block->cap = cap;
   block->used = 0;
   if (bundle->last != NULL)
      bundle->last->next = block;
   else
      bundle->first = block;
   bundle->last = block;
   bundle->block_count++;
   bundle->blocks_created++;
   return block;
}

void
d3d12_cmd_bundle_init(struct d3d12_cmd_bundle *bundle)
{
   if (bundle == NULL)
      return;
   memset(bundle, 0, sizeof(*bundle));
   /* 已建之后、第一次复位之前没有命令包：按已关闭对待，不能追加。 */
   bundle->state = D3D12_CMD_BUNDLE_STATE_CLOSED;
}

enum d3d12_cmd_bundle_state
d3d12_cmd_bundle_state(const struct d3d12_cmd_bundle *bundle)
{
   return bundle != NULL ? bundle->state : (enum d3d12_cmd_bundle_state)0;
}

void
d3d12_cmd_bundle_begin_recording(struct d3d12_cmd_bundle *bundle)
{
   struct d3d12_cmd_bundle_block *block;

   if (bundle == NULL)
      return;
   /* 块保留：上一次录制的块全部回到空，下一次录制按块链的次序重新填，块数不
    * 增长到上一次的峰值以上。 */
   for (block = bundle->first; block != NULL; block = block->next)
      block->used = 0;
   bundle->current = bundle->first;
   bundle->packet_count = 0;
   bundle->state = D3D12_CMD_BUNDLE_STATE_RECORDING;
}

void
d3d12_cmd_bundle_fail(struct d3d12_cmd_bundle *bundle)
{
   if (bundle == NULL)
      return;
   bundle->state = D3D12_CMD_BUNDLE_STATE_ERROR;
}

void
d3d12_cmd_bundle_close(struct d3d12_cmd_bundle *bundle)
{
   if (bundle == NULL)
      return;
   bundle->state = D3D12_CMD_BUNDLE_STATE_CLOSED;
}

void
d3d12_cmd_bundle_destroy(struct d3d12_cmd_bundle *bundle)
{
   struct d3d12_cmd_bundle_block *block;
   struct d3d12_cmd_bundle_block *next;

   if (bundle == NULL)
      return;
   for (block = bundle->first; block != NULL; block = next) {
      next = block->next;
      free(block);
      bundle->blocks_released++;
   }
   bundle->first = NULL;
   bundle->last = NULL;
   bundle->current = NULL;
   bundle->block_count = 0;
   bundle->packet_count = 0;
   bundle->state = D3D12_CMD_BUNDLE_STATE_CLOSED;
}

bool
d3d12_cmd_bundle_append(struct d3d12_cmd_bundle *bundle,
                        enum d3d12_cmd_bundle_packet_type type,
                        const void *data, uint32_t length)
{
   struct d3d12_cmd_bundle_packet header;
   struct d3d12_cmd_bundle_block *block;
   unsigned char *where;
   uint64_t unaligned;
   uint32_t total;

   if (bundle == NULL) {
      D3D12_LOG_ONCE("bundle null",
                     "d3d12_cmd_bundle_append: bundle is NULL, the packet of "
                     "type %u is not appended",
                     (unsigned)type);
      return false;
   }
   if (bundle->state != D3D12_CMD_BUNDLE_STATE_RECORDING) {
      d3d12_log_once(__func__, bundle_state_name(bundle->state),
                     "d3d12_cmd_bundle_append: bundle %p: cannot append a "
                     "packet of type %u: the bundle is %s",
                     (void *)bundle, (unsigned)type,
                     bundle_state_name(bundle->state));
      return false;
   }
   if (length != 0 && data == NULL) {
      D3D12_LOG_ONCE("bundle packet data is NULL",
                     "d3d12_cmd_bundle_append: bundle %p: invalid argument: a "
                     "packet of type %u has length %u but no data, the packet "
                     "is not appended",
                     (void *)bundle, (unsigned)type, length);
      return false;
   }

   /* 总长度取到头加参数按 8 字节向上取整。取整溢出说明长度已经接近 4 GiB，
    * 那不是一次调用的参数能有的长度。 */
   unaligned = (uint64_t)sizeof(header) + length;
   if (unaligned > (uint64_t)UINT32_MAX - (D3D12_CMD_BUNDLE_ALIGNMENT - 1)) {
      D3D12_LOG_ONCE("bundle packet too long",
                     "d3d12_cmd_bundle_append: bundle %p: a packet of type %u "
                     "of %u bytes does not fit a 32-bit length, the packet is "
                     "not appended",
                     (void *)bundle, (unsigned)type, length);
      return false;
   }
   total = (uint32_t)((unaligned + D3D12_CMD_BUNDLE_ALIGNMENT - 1) &
                      ~(uint64_t)(D3D12_CMD_BUNDLE_ALIGNMENT - 1));

   /* 从当前块起找放得下的：上一次录制留下的块都还在，放不下就换下一块，块链
    * 都放不下时新建一块。比一块大的包按它的长度单独建一块。 */
   for (block = bundle->current; block != NULL; block = block->next) {
      if ((uint64_t)block->used + total <= block->cap)
         break;
   }
   if (block == NULL) {
      uint32_t cap = total > D3D12_CMD_BUNDLE_BLOCK_SIZE
                        ? total : D3D12_CMD_BUNDLE_BLOCK_SIZE;

      block = bundle_block_alloc(bundle, cap);
      if (block == NULL) {
         D3D12_LOG_ONCE("bundle block allocation failed",
                        "d3d12_cmd_bundle_append: bundle %p: cannot append a "
                        "packet of type %u of %u bytes: no host memory for a "
                        "%u-byte block, the packet is not appended",
                        (void *)bundle, (unsigned)type, length, cap);
         return false;
      }
   }

   bundle->current = block;
   header.type = (uint32_t)type;
   header.size = total;
   where = bundle_block_data(block) + block->used;
   memcpy(where, &header, sizeof(header));
   if (length != 0)
      memcpy(where + sizeof(header), data, length);
   /* 取整多出来的字节清零：遍历按 size 跳过它们，不读内容；清零让同一块被下一
    * 次录制复用时不留上一次的字节。 */
   if (total > sizeof(header) + length)
      memset(where + sizeof(header) + length, 0,
             total - sizeof(header) - length);
   block->used += total;
   bundle->packet_count++;
   return true;
}

/* ---- 各录制入口的落点 ------------------------------------------------------ */

/* 追加一个包：list 不是 Bundle 时回假（调用方继续走直接列表）。追加失败由
 * d3d12_cmd_bundle_append 写原因，这里按直接列表的后端失败同一处理，把列表与
 * Bundle 置为出错态：这一次调用没有录进去，后续的调用不能接在缺一条的记录后
 * 面。 */
static bool
bundle_record_packet(struct d3d12_cmd_list *list,
                     enum d3d12_cmd_bundle_packet_type type, const void *data,
                     uint32_t length)
{
   D3D12DDI_HCOMMANDLIST hCommandList;

   if (!d3d12_cmd_list_is_bundle(list))
      return false;
   if (!d3d12_cmd_bundle_append(d3d12_cmd_list_bundle_rw(list), type, data,
                                length)) {
      hCommandList.pDrvPrivate = list;
      d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
   }
   return true;
}

bool
d3d12_cmd_bundle_record_draw(struct d3d12_cmd_list *list, bool indexed,
                             uint32_t count, uint32_t instance_count,
                             uint32_t first, int32_t vertex_offset,
                             uint32_t first_instance)
{
   struct d3d12_cmd_bundle_draw packet;

   packet.count = count;
   packet.instance_count = instance_count;
   packet.first = first;
   packet.vertex_offset = vertex_offset;
   packet.first_instance = first_instance;
   return bundle_record_packet(
      list, indexed ? D3D12_CMD_BUNDLE_PACKET_DRAW_INDEXED_INSTANCED
                    : D3D12_CMD_BUNDLE_PACKET_DRAW_INSTANCED,
      &packet, (uint32_t)sizeof(packet));
}

bool
d3d12_cmd_bundle_record_dispatch(struct d3d12_cmd_list *list, uint32_t x,
                                 uint32_t y, uint32_t z)
{
   struct d3d12_cmd_bundle_dispatch packet;

   packet.x = x;
   packet.y = y;
   packet.z = z;
   return bundle_record_packet(list, D3D12_CMD_BUNDLE_PACKET_DISPATCH, &packet,
                               (uint32_t)sizeof(packet));
}

bool
d3d12_cmd_bundle_record_execute_indirect(
   struct d3d12_cmd_list *list, D3D12DDI_HCOMMANDSIGNATURE hCommandSignature,
   UINT max_command_count, D3D12DDIARG_BUFFER_PLACEMENT argument_buffer,
   D3D12DDIARG_BUFFER_PLACEMENT count_buffer)
{
   struct d3d12_cmd_bundle_execute_indirect packet;

   /* 结构里有对齐留出的填充字节：先清零，命令包的字节才可逐字节核对。 */
   memset(&packet, 0, sizeof(packet));
   packet.command_signature = hCommandSignature;
   packet.max_command_count = max_command_count;
   packet.argument_buffer = argument_buffer;
   packet.count_buffer = count_buffer;
   return bundle_record_packet(list, D3D12_CMD_BUNDLE_PACKET_EXECUTE_INDIRECT,
                               &packet, (uint32_t)sizeof(packet));
}

bool
d3d12_cmd_bundle_record_ia_set_primitive_topology(
   struct d3d12_cmd_list *list, D3D12DDI_PRIMITIVE_TOPOLOGY topology)
{
   struct d3d12_cmd_bundle_ia_set_primitive_topology packet;

   packet.topology = (uint32_t)topology;
   return bundle_record_packet(
      list, D3D12_CMD_BUNDLE_PACKET_IA_SET_PRIMITIVE_TOPOLOGY, &packet,
      (uint32_t)sizeof(packet));
}

bool
d3d12_cmd_bundle_record_ia_set_vertex_buffers(
   struct d3d12_cmd_list *list, const char *entry, UINT start_slot, UINT count,
   const D3D12DDI_VERTEX_BUFFER_VIEW *views)
{
   struct {
      struct d3d12_cmd_bundle_ia_set_vertex_buffers header;
      D3D12DDI_VERTEX_BUFFER_VIEW views[D3D12_CMD_BUNDLE_MAX_VERTEX_BUFFERS];
   } packet;

   if (!d3d12_cmd_list_is_bundle(list))
      return false;
   /* 调用方已按直接列表的上限截过个数；再截一次是为了不按调用方的原值读数组
    * （原值可以接近 4 GiB）。 */
   if (count > D3D12_CMD_BUNDLE_MAX_VERTEX_BUFFERS ||
       (count != 0 && views == NULL)) {
      D3D12_LOG_ONCE("bundle vertex buffers",
                     "%s: bundle command list %p: StartSlot=%u NumViews=%u "
                     "views=%p cannot be packed (the limit is %u slots), the "
                     "call is not recorded",
                     entry, (void *)list, (unsigned)start_slot, (unsigned)count,
                     (const void *)views,
                     (unsigned)D3D12_CMD_BUNDLE_MAX_VERTEX_BUFFERS);
      return true;
   }
   memset(&packet, 0, sizeof(packet));
   packet.header.start_slot = start_slot;
   packet.header.view_count = count;
   if (count != 0)
      memcpy(packet.views, views, (size_t)count * sizeof(packet.views[0]));
   return bundle_record_packet(
      list, D3D12_CMD_BUNDLE_PACKET_IA_SET_VERTEX_BUFFERS, &packet,
      (uint32_t)(sizeof(packet.header) + (size_t)count *
                                           sizeof(packet.views[0])));
}

bool
d3d12_cmd_bundle_record_ia_set_index_buffer(
   struct d3d12_cmd_list *list, const D3D12DDI_INDEX_BUFFER_VIEW *pDesc)
{
   struct d3d12_cmd_bundle_ia_set_index_buffer packet;

   memset(&packet, 0, sizeof(packet));
   packet.is_null = pDesc == NULL ? 1u : 0u;
   if (pDesc != NULL)
      packet.view = *pDesc;
   return bundle_record_packet(list, D3D12_CMD_BUNDLE_PACKET_IA_SET_INDEX_BUFFER,
                               &packet, (uint32_t)sizeof(packet));
}

bool
d3d12_cmd_bundle_record_om_set_blend_factor(struct d3d12_cmd_list *list,
                                            const FLOAT factor[4])
{
   struct d3d12_cmd_bundle_om_set_blend_factor packet;

   memcpy(packet.factor, factor, sizeof(packet.factor));
   return bundle_record_packet(list, D3D12_CMD_BUNDLE_PACKET_OM_SET_BLEND_FACTOR,
                               &packet, (uint32_t)sizeof(packet));
}

bool
d3d12_cmd_bundle_record_om_set_depth_bounds(struct d3d12_cmd_list *list,
                                            FLOAT min, FLOAT max)
{
   struct d3d12_cmd_bundle_om_set_depth_bounds packet;

   /* 两个浮点按原值存：倒置界限与 NaN 都不在前端合法化。 */
   packet.min = min;
   packet.max = max;
   return bundle_record_packet(list,
                               D3D12_CMD_BUNDLE_PACKET_OM_SET_DEPTH_BOUNDS,
                               &packet, (uint32_t)sizeof(packet));
}

bool
d3d12_cmd_bundle_record_om_set_stencil_ref(struct d3d12_cmd_list *list,
                                           UINT stencil_ref)
{
   struct d3d12_cmd_bundle_om_set_stencil_ref packet;

   packet.stencil_ref = stencil_ref;
   return bundle_record_packet(list, D3D12_CMD_BUNDLE_PACKET_OM_SET_STENCIL_REF,
                               &packet, (uint32_t)sizeof(packet));
}

bool
d3d12_cmd_bundle_record_om_set_front_and_back_stencil_ref(
   struct d3d12_cmd_list *list, UINT front, UINT back)
{
   struct d3d12_cmd_bundle_om_set_front_and_back_stencil_ref packet;

   packet.front = front;
   packet.back = back;
   return bundle_record_packet(
      list, D3D12_CMD_BUNDLE_PACKET_OM_SET_FRONT_AND_BACK_STENCIL_REF, &packet,
      (uint32_t)sizeof(packet));
}

bool
d3d12_cmd_bundle_record_rs_set_depth_bias(struct d3d12_cmd_list *list,
                                          FLOAT constant_factor, FLOAT clamp,
                                          FLOAT slope_factor)
{
   struct d3d12_cmd_bundle_rs_set_depth_bias packet;

   /* 三个浮点按原值存（不核 NaN，与直接列表的入口相同）。 */
   packet.constant_factor = constant_factor;
   packet.clamp = clamp;
   packet.slope_factor = slope_factor;
   return bundle_record_packet(list, D3D12_CMD_BUNDLE_PACKET_RS_SET_DEPTH_BIAS,
                               &packet, (uint32_t)sizeof(packet));
}

bool
d3d12_cmd_bundle_record_ia_set_index_buffer_strip_cut_value(
   struct d3d12_cmd_list *list,
   D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE strip_cut_value)
{
   struct d3d12_cmd_bundle_ia_set_index_buffer_strip_cut_value packet;

   packet.strip_cut_value = (uint32_t)strip_cut_value;
   return bundle_record_packet(
      list, D3D12_CMD_BUNDLE_PACKET_IA_SET_INDEX_BUFFER_STRIP_CUT_VALUE,
      &packet, (uint32_t)sizeof(packet));
}

bool
d3d12_cmd_bundle_record_set_view_instance_mask(struct d3d12_cmd_list *list,
                                               uint32_t mask)
{
   struct d3d12_cmd_bundle_set_view_instance_mask packet;

   packet.mask = mask;
   return bundle_record_packet(
      list, D3D12_CMD_BUNDLE_PACKET_SET_VIEW_INSTANCE_MASK, &packet,
      (uint32_t)sizeof(packet));
}

bool
d3d12_cmd_bundle_record_set_pipeline_state(
   struct d3d12_cmd_list *list, D3D12DDI_HPIPELINESTATE hPipelineState)
{
   struct d3d12_cmd_bundle_set_pipeline_state packet;

   packet.pipeline_state = hPipelineState;
   return bundle_record_packet(list, D3D12_CMD_BUNDLE_PACKET_SET_PIPELINE_STATE,
                               &packet, (uint32_t)sizeof(packet));
}

bool
d3d12_cmd_bundle_record_set_descriptor_heaps(
   struct d3d12_cmd_list *list, const char *entry, UINT count,
   const D3D12DDI_HDESCRIPTORHEAP *heaps)
{
   struct d3d12_cmd_bundle_set_descriptor_heaps header;
   unsigned char *packet;
   size_t bytes;
   size_t total;
   bool recorded;

   if (!d3d12_cmd_list_is_bundle(list))
      return false;
   /* 个数为 0 是空操作：不录一个没有参数的包。 */
   if (count == 0)
      return true;
   if (heaps == NULL) {
      D3D12_LOG_ONCE("bundle descriptor heaps",
                     "%s: bundle command list %p: NumDescriptorHeaps=%u but "
                     "pDescriptorHeaps is NULL, the call is not recorded",
                     entry, (void *)list, (unsigned)count);
      return true;
   }
   /* 个数由运行时给，本驱动不设上限：照直接列表的做法逐个存，超过两块时后一个
    * 同类型的堆覆盖前一个。数组按个数复制，用一块临时的主机内存。 */
   bytes = (size_t)count * sizeof(heaps[0]);
   if ((uint64_t)bytes > (uint64_t)UINT32_MAX - sizeof(header)) {
      D3D12_LOG_ONCE("bundle descriptor heaps too many",
                     "%s: bundle command list %p: NumDescriptorHeaps=%u does "
                     "not fit a 32-bit packet, the call is not recorded",
                     entry, (void *)list, (unsigned)count);
      return true;
   }
   total = sizeof(header) + bytes;
   packet = malloc(total);
   if (packet == NULL) {
      D3D12_LOG_ONCE("bundle descriptor heaps alloc",
                     "%s: bundle command list %p: no host memory for a "
                     "%llu-byte packet, the call is not recorded",
                     entry, (void *)list, (unsigned long long)total);
      return true;
   }
   memset(&header, 0, sizeof(header));
   header.heap_count = count;
   memcpy(packet, &header, sizeof(header));
   memcpy(packet + sizeof(header), heaps, bytes);
   recorded = bundle_record_packet(
      list, D3D12_CMD_BUNDLE_PACKET_SET_DESCRIPTOR_HEAPS, packet,
      (uint32_t)total);
   free(packet);
   return recorded;
}

bool
d3d12_cmd_bundle_record_root_signature(struct d3d12_cmd_list *list,
                                       bool graphics,
                                       D3D12DDI_HROOTSIGNATURE hRootSignature)
{
   struct d3d12_cmd_bundle_set_root_signature packet;

   packet.root_signature = hRootSignature;
   return bundle_record_packet(
      list, graphics ? D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_SIGNATURE
                     : D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_SIGNATURE,
      &packet, (uint32_t)sizeof(packet));
}

bool
d3d12_cmd_bundle_record_root_descriptor_table(
   struct d3d12_cmd_list *list, bool graphics, UINT root_parameter_index,
   D3D12DDI_GPU_DESCRIPTOR_HANDLE base_descriptor)
{
   struct d3d12_cmd_bundle_set_root_descriptor_table packet;

   memset(&packet, 0, sizeof(packet));
   packet.root_parameter_index = root_parameter_index;
   packet.base_descriptor = base_descriptor;
   return bundle_record_packet(
      list, graphics ? D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_DESCRIPTOR_TABLE
                     : D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_DESCRIPTOR_TABLE,
      &packet, (uint32_t)sizeof(packet));
}

bool
d3d12_cmd_bundle_record_root_32bit_constant(struct d3d12_cmd_list *list,
                                            bool graphics,
                                            UINT root_parameter_index,
                                            UINT src_data, UINT dest_offset)
{
   struct d3d12_cmd_bundle_set_root_32bit_constant packet;

   packet.root_parameter_index = root_parameter_index;
   packet.src_data = src_data;
   packet.dest_offset = dest_offset;
   return bundle_record_packet(
      list, graphics ? D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_32BIT_CONSTANT
                     : D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_32BIT_CONSTANT,
      &packet, (uint32_t)sizeof(packet));
}

bool
d3d12_cmd_bundle_record_root_32bit_constants(
   struct d3d12_cmd_list *list, const char *entry, bool graphics,
   UINT root_parameter_index, UINT value_count, const void *data,
   UINT dest_offset)
{
   struct {
      struct d3d12_cmd_bundle_set_root_32bit_constants header;
      uint32_t values[D3D12_CMD_BUNDLE_MAX_ROOT_CONSTANTS];
   } packet;

   if (!d3d12_cmd_list_is_bundle(list))
      return false;
   /* 个数超过一组根常量的上限、或个数非 0 而没有数据：直接列表一侧会写原因、
    * 忽略这一次调用，这里同样不录。 */
   if (value_count > D3D12_CMD_BUNDLE_MAX_ROOT_CONSTANTS ||
       (value_count != 0 && data == NULL)) {
      D3D12_LOG_ONCE("bundle root constants",
                     "%s: bundle command list %p: RootParameterIndex=%u "
                     "Num32BitValuesToSet=%u pSrcData=%p cannot be packed (the "
                     "limit is %u values), the call is not recorded",
                     entry, (void *)list, (unsigned)root_parameter_index,
                     (unsigned)value_count, data,
                     (unsigned)D3D12_CMD_BUNDLE_MAX_ROOT_CONSTANTS);
      return true;
   }
   memset(&packet, 0, sizeof(packet));
   packet.header.root_parameter_index = root_parameter_index;
   packet.header.value_count = value_count;
   packet.header.dest_offset = dest_offset;
   if (value_count != 0)
      memcpy(packet.values, data, (size_t)value_count * sizeof(packet.values[0]));
   return bundle_record_packet(
      list,
      graphics ? D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_32BIT_CONSTANTS
               : D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_32BIT_CONSTANTS,
      &packet,
      (uint32_t)(sizeof(packet.header) +
                 (size_t)value_count * sizeof(packet.values[0])));
}

bool
d3d12_cmd_bundle_record_root_buffer_view(
   struct d3d12_cmd_list *list, enum d3d12_cmd_bundle_packet_type type,
   UINT root_parameter_index, D3D12DDI_GPU_VIRTUAL_ADDRESS buffer_location)
{
   struct d3d12_cmd_bundle_set_root_buffer_view packet;

   memset(&packet, 0, sizeof(packet));
   packet.root_parameter_index = root_parameter_index;
   packet.buffer_location = buffer_location;
   return bundle_record_packet(list, type, &packet, (uint32_t)sizeof(packet));
}

bool
d3d12_cmd_bundle_record_write_buffer_immediate(
   struct d3d12_cmd_list *list, const char *entry, UINT count,
   const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *pParams,
   const D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 *pModes)
{
   struct d3d12_cmd_bundle_write_buffer_immediate header;
   struct d3d12_cmd_bundle_write *writes;
   unsigned char *packet;
   size_t bytes;
   size_t total;
   bool recorded;
   UINT i;

   if (!d3d12_cmd_list_is_bundle(list))
      return false;
   /* 个数为 0 什么也不录；参数为空而个数非 0 是调用方错误，直接列表一侧写原因
    * 后跳过。 */
   if (count == 0)
      return true;
   if (pParams == NULL) {
      D3D12_LOG_ONCE("bundle write buffer immediate",
                     "%s: bundle command list %p: Count=%u but pParams is "
                     "NULL, the call is not recorded",
                     entry, (void *)list, (unsigned)count);
      return true;
   }
   bytes = (size_t)count * sizeof(writes[0]);
   if ((uint64_t)bytes > (uint64_t)UINT32_MAX - sizeof(header)) {
      D3D12_LOG_ONCE("bundle write buffer immediate too many",
                     "%s: bundle command list %p: Count=%u does not fit a "
                     "32-bit packet, the call is not recorded",
                     entry, (void *)list, (unsigned)count);
      return true;
   }
   total = sizeof(header) + bytes;
   packet = malloc(total);
   if (packet == NULL) {
      D3D12_LOG_ONCE("bundle write buffer immediate alloc",
                     "%s: bundle command list %p: no host memory for a "
                     "%llu-byte packet, the call is not recorded",
                     entry, (void *)list, (unsigned long long)total);
      return true;
   }
   memset(&header, 0, sizeof(header));
   header.write_count = count;
   writes = (struct d3d12_cmd_bundle_write *)(void *)(packet + sizeof(header));
   for (i = 0; i < count; i++) {
      writes[i].dst = pParams[i].Dst;
      writes[i].value = pParams[i].Value;
      writes[i].mode =
         pModes != NULL ? (uint32_t)pModes[i]
                        : (uint32_t)D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT;
   }
   memcpy(packet, &header, sizeof(header));
   recorded = bundle_record_packet(
      list, D3D12_CMD_BUNDLE_PACKET_WRITE_BUFFER_IMMEDIATE, packet,
      (uint32_t)total);
   free(packet);
   return recorded;
}

bool
d3d12_cmd_bundle_record_set_pipeline_state1(
   struct d3d12_cmd_list *list, D3D12DDI_HSTATEOBJECT_0054 hStateObject)
{
   struct d3d12_cmd_bundle_set_pipeline_state1 packet;

   /* 句柄为空也照录：重放时由与直接列表共用的入口写一行原因、不改当前管线状态，
    * 与直接列表上同一个调用得到的结果相同。 */
   packet.state_object = hStateObject;
   return bundle_record_packet(
      list, D3D12_CMD_BUNDLE_PACKET_SET_PIPELINE_STATE1, &packet,
      (uint32_t)sizeof(packet));
}

bool
d3d12_cmd_bundle_record_dispatch_rays(
   struct d3d12_cmd_list *list, const D3D12DDIARG_DISPATCH_RAYS_0054 *pDesc)
{
   struct d3d12_cmd_bundle_dispatch_rays packet;

   if (!d3d12_cmd_list_is_bundle(list))
      return false;
   /* 没有描述：直接列表一侧写一行原因、不录，这里同样不录，不留一个重放时无事
    * 可做的空包。 */
   if (pDesc == NULL) {
      D3D12_LOG_ONCE("bundle ray dispatch without a description",
                     "pfnDispatchRays: bundle command list %p: pDesc is NULL, "
                     "the ray dispatch is not recorded",
                     (void *)list);
      return true;
   }
   memset(&packet, 0, sizeof(packet));
   packet.desc = *pDesc;
   return bundle_record_packet(list, D3D12_CMD_BUNDLE_PACKET_DISPATCH_RAYS,
                               &packet, (uint32_t)sizeof(packet));
}

void
d3d12_cmd_bundle_iterate_begin(const struct d3d12_cmd_bundle *bundle,
                               struct d3d12_cmd_bundle_iterator *it)
{
   it->bundle = bundle;
   it->block = bundle != NULL ? bundle->first : NULL;
   it->offset = 0;
}

bool
d3d12_cmd_bundle_iterate_next(struct d3d12_cmd_bundle_iterator *it,
                              const struct d3d12_cmd_bundle_packet **out_packet,
                              const void **out_data)
{
   const struct d3d12_cmd_bundle_packet *packet;

   /* 空的块（复位之后还没有填到的）直接跳过。 */
   while (it->block != NULL && it->offset >= it->block->used) {
      it->block = it->block->next;
      it->offset = 0;
   }
   if (it->block == NULL)
      return false;
   packet = (const struct d3d12_cmd_bundle_packet *)
      (bundle_block_data_const(it->block) + it->offset);
   *out_packet = packet;
   *out_data = (const unsigned char *)packet + sizeof(*packet);
   it->offset += packet->size;
   return true;
}

/* ---- 重放：直接列表的 pfnExecuteBundle -------------------------------------- */

/* 设描述符堆的重放核对（d3d12_cmd_bundle.h）：编程指南要求 Bundle 的堆与调用方
 * 的堆相同，Bundle 里设的每个堆都要是调用方当前的两个堆之一，否则写一行原因、
 * 跳过这一条。调用方的堆还没有设过（两个都为空）时任何非空堆都算不同。 */
static bool
bundle_replay_heaps_match(const struct d3d12_cmd_list *caller, const char *entry,
                          uint32_t count,
                          const D3D12DDI_HDESCRIPTORHEAP *heaps)
{
   const struct d3d12_root_heaps *bound = d3d12_cmd_list_root_heaps(caller);
   uint32_t i;

   for (i = 0; i < count; i++) {
      const void *heap = heaps[i].pDrvPrivate;

      if (bound != NULL && (heap == (const void *)bound->cbv_srv_uav ||
                            heap == (const void *)bound->sampler))
         continue;
      d3d12_log_once(entry, "bundle descriptor heaps differ",
                     "%s: command list %p: the bundle sets descriptor heap %p "
                     "at index %u but the command list has %p (CBV_SRV_UAV) "
                     "and %p (sampler), a bundle must use the heaps of its "
                     "parent list, the call is not replayed",
                     entry, (const void *)caller, heap, (unsigned)i,
                     bound != NULL ? (const void *)bound->cbv_srv_uav : NULL,
                     bound != NULL ? (const void *)bound->sampler : NULL);
      return false;
   }
   return true;
}

void APIENTRY
d3d12_cmd_bundle_execute(D3D12DDI_HCOMMANDLIST hCommandList,
                         D3D12DDI_HCOMMANDLIST hBundle)
{
   static const char entry[] = "pfnExecuteBundle";
   struct d3d12_cmd_list *caller;
   struct d3d12_cmd_bundle *bundle;
   struct d3d12_cmd_draw_state *draw_state;
   struct d3d12_cmd_bundle_iterator it;
   const struct d3d12_cmd_bundle_packet *packet;
   const void *data;
   uint32_t replayed = 0;

   /* 调用方不能是 Bundle：Bundle 里不能再执行 Bundle（编程指南的调用表把
    * ExecuteBundle 列为 Bundle 上无效）。 */
   if (d3d12_cmd_list_is_bundle(
          (const struct d3d12_cmd_list *)hCommandList.pDrvPrivate)) {
      d3d12_log_once(entry, "execute bundle on a bundle",
                     "%s: bundle command list %p: cannot execute bundle %p: a "
                     "bundle cannot execute another bundle, nothing is "
                     "replayed",
                     entry, hCommandList.pDrvPrivate, hBundle.pDrvPrivate);
      return;
   }

   /* 被执行的对象必须是建出的、已关闭的 Bundle：录制中的命令包还会追加，重放
    * 一半的录制没有意义。 */
   bundle =
      d3d12_cmd_list_bundle_rw((struct d3d12_cmd_list *)hBundle.pDrvPrivate);
   if (bundle == NULL) {
      d3d12_log_once(entry, "execute a list that is not a bundle",
                     "%s: command list %p: %p is not a created bundle command "
                     "list, nothing is replayed",
                     entry, hCommandList.pDrvPrivate, hBundle.pDrvPrivate);
      return;
   }
   if (d3d12_cmd_bundle_state(bundle) != D3D12_CMD_BUNDLE_STATE_CLOSED) {
      d3d12_log_once(entry, "execute a bundle that is not closed",
                     "%s: command list %p: bundle %p is %s, only a closed "
                     "bundle can be executed, nothing is replayed",
                     entry, hCommandList.pDrvPrivate, (void *)bundle,
                     bundle_state_name(d3d12_cmd_bundle_state(bundle)));
      return;
   }

   /* 调用方的状态：与只存状态的录制入口同一份解析（句柄为空、没有建出、已建
    * 与已关闭都写一行原因后回空；出错态静默回空）。 */
   caller = d3d12_cmd_list_bind_target(hCommandList, entry);
   if (caller == NULL)
      return;

   /* Bundle 不继承调用方的管线状态、图元拓扑与视图实例掩码（编程指南的
    * "Graphics pipeline state inheritance" 与视图实例化规范的 SetViewInstanceMask
    * 一节）。管线状态这一项由运行时落实：运行时把建列表时给的管线状态（没有给时
    * 是运行时自己建的缺省初始状态）录成 Bundle 里的包，重放到调用方即生效，这里
    * 不另做。拓扑在这里置为未定义并置脏位，Bundle 里设了拓扑时按它重刷，没有设时
    * 其中的绘制按未设拒绝；状态还没有分配（从未存过输入装配参数）时无事可做，重
    * 放里存拓扑的那一条会分配它。 */
   draw_state = d3d12_cmd_list_draw_state_rw(caller);
   if (draw_state != NULL) {
      draw_state->topology_set = false;
      draw_state->topology = (uint32_t)D3D12DDI_PRIMITIVE_TOPOLOGY_UNDEFINED;
      draw_state->dirty |= D3D12_CMD_DRAW_DIRTY_TOPOLOGY;
   }

   /* 视图实例掩码同样不继承：重放开始前把调用方的掩码置 0（掩码 0 时带掩码标志
    * 的管线一次绘制也选不出视图，与"缺省 0"一致）。运行时不为掩码录包，这一项只
    * 能在这里做。执行之后不恢复执行之前的值：Bundle 里设过掩码时调用方是 Bundle
    * 设的值，没有设过时调用方留在 0。视图实例化规范写明这一条的继承语义与管线状
    * 态相同，而 Bundle 开始执行时的管线状态与拓扑就是执行之后调用方的值。状态还
    * 没有分配时调用方的掩码本来就是 0，无事可做。 */
   if (draw_state != NULL)
      draw_state->view_instance_mask = 0;

   d3d12_cmd_bundle_iterate_begin(bundle, &it);
   while (d3d12_cmd_bundle_iterate_next(&it, &packet, &data)) {
      replayed++;
      switch ((enum d3d12_cmd_bundle_packet_type)packet->type) {
      case D3D12_CMD_BUNDLE_PACKET_DRAW_INSTANCED: {
         const struct d3d12_cmd_bundle_draw *p = data;

         d3d12_cmd_list_draw_instanced(hCommandList, p->count,
                                       p->instance_count, p->first,
                                       p->first_instance);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_DRAW_INDEXED_INSTANCED: {
         const struct d3d12_cmd_bundle_draw *p = data;

         d3d12_cmd_list_draw_indexed_instanced(
            hCommandList, p->count, p->instance_count, p->first,
            p->vertex_offset, p->first_instance);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_DISPATCH: {
         const struct d3d12_cmd_bundle_dispatch *p = data;

         d3d12_cmd_list_dispatch(hCommandList, p->x, p->y, p->z);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_EXECUTE_INDIRECT: {
         const struct d3d12_cmd_bundle_execute_indirect *p = data;

         d3d12_cmd_list_execute_indirect(hCommandList, p->command_signature,
                                         p->max_command_count,
                                         p->argument_buffer, p->count_buffer);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_IA_SET_PRIMITIVE_TOPOLOGY: {
         const struct d3d12_cmd_bundle_ia_set_primitive_topology *p = data;

         d3d12_cmd_list_ia_set_topology(hCommandList,
                                       (D3D12DDI_PRIMITIVE_TOPOLOGY)p->topology);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_IA_SET_VERTEX_BUFFERS: {
         const struct d3d12_cmd_bundle_ia_set_vertex_buffers *p = data;
         const D3D12DDI_VERTEX_BUFFER_VIEW *views =
            (const D3D12DDI_VERTEX_BUFFER_VIEW *)(const void *)(p + 1);

         d3d12_cmd_list_ia_set_vertex_buffers(hCommandList, p->start_slot,
                                             p->view_count, views);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_IA_SET_INDEX_BUFFER: {
         const struct d3d12_cmd_bundle_ia_set_index_buffer *p = data;

         d3d12_cmd_list_ia_set_index_buffer(hCommandList,
                                           p->is_null != 0 ? NULL : &p->view);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_OM_SET_BLEND_FACTOR: {
         const struct d3d12_cmd_bundle_om_set_blend_factor *p = data;

         d3d12_cmd_list_om_set_blend_factor(hCommandList, p->factor);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_OM_SET_DEPTH_BOUNDS: {
         const struct d3d12_cmd_bundle_om_set_depth_bounds *p = data;

         d3d12_cmd_list_om_set_depth_bounds(hCommandList, p->min, p->max);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_OM_SET_STENCIL_REF: {
         const struct d3d12_cmd_bundle_om_set_stencil_ref *p = data;

         d3d12_cmd_list_om_set_stencil_ref(hCommandList, p->stencil_ref);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_OM_SET_FRONT_AND_BACK_STENCIL_REF: {
         const struct d3d12_cmd_bundle_om_set_front_and_back_stencil_ref *p =
            data;

         d3d12_cmd_list_om_set_front_and_back_stencil_ref(hCommandList, p->front,
                                                          p->back);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_RS_SET_DEPTH_BIAS: {
         const struct d3d12_cmd_bundle_rs_set_depth_bias *p = data;

         d3d12_cmd_list_rs_set_depth_bias(hCommandList, p->constant_factor,
                                          p->clamp, p->slope_factor);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_IA_SET_INDEX_BUFFER_STRIP_CUT_VALUE: {
         const struct d3d12_cmd_bundle_ia_set_index_buffer_strip_cut_value *p =
            data;

         d3d12_cmd_list_ia_set_index_buffer_strip_cut_value(
            hCommandList,
            (D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE)p->strip_cut_value);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_VIEW_INSTANCE_MASK: {
         const struct d3d12_cmd_bundle_set_view_instance_mask *p = data;

         d3d12_cmd_list_set_view_instance_mask(hCommandList, p->mask);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_PIPELINE_STATE: {
         const struct d3d12_cmd_bundle_set_pipeline_state *p = data;

         d3d12_cmd_list_set_pipeline_state(hCommandList, p->pipeline_state);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_DESCRIPTOR_HEAPS: {
         const struct d3d12_cmd_bundle_set_descriptor_heaps *p = data;
         const D3D12DDI_HDESCRIPTORHEAP *heaps =
            (const D3D12DDI_HDESCRIPTORHEAP *)(const void *)(p + 1);

         if (bundle_replay_heaps_match(caller, entry, p->heap_count, heaps))
            d3d12_cmd_list_set_descriptor_heaps(
               hCommandList, p->heap_count,
               (D3D12DDI_HDESCRIPTORHEAP *)(void *)heaps);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_SIGNATURE: {
         const struct d3d12_cmd_bundle_set_root_signature *p = data;

         d3d12_cmd_list_set_graphics_root_signature(hCommandList,
                                                   p->root_signature);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_SIGNATURE: {
         const struct d3d12_cmd_bundle_set_root_signature *p = data;

         d3d12_cmd_list_set_compute_root_signature(hCommandList,
                                                  p->root_signature);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_DESCRIPTOR_TABLE: {
         const struct d3d12_cmd_bundle_set_root_descriptor_table *p = data;

         d3d12_cmd_list_set_graphics_root_descriptor_table(
            hCommandList, p->root_parameter_index, p->base_descriptor);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_DESCRIPTOR_TABLE: {
         const struct d3d12_cmd_bundle_set_root_descriptor_table *p = data;

         d3d12_cmd_list_set_compute_root_descriptor_table(
            hCommandList, p->root_parameter_index, p->base_descriptor);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_32BIT_CONSTANT: {
         const struct d3d12_cmd_bundle_set_root_32bit_constant *p = data;

         d3d12_cmd_list_set_graphics_root_32bit_constant(
            hCommandList, p->root_parameter_index, p->src_data,
            p->dest_offset);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_32BIT_CONSTANT: {
         const struct d3d12_cmd_bundle_set_root_32bit_constant *p = data;

         d3d12_cmd_list_set_compute_root_32bit_constant(
            hCommandList, p->root_parameter_index, p->src_data,
            p->dest_offset);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_32BIT_CONSTANTS: {
         const struct d3d12_cmd_bundle_set_root_32bit_constants *p = data;

         d3d12_cmd_list_set_graphics_root_32bit_constants(
            hCommandList, p->root_parameter_index, p->value_count,
            (const void *)(p + 1), p->dest_offset);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_32BIT_CONSTANTS: {
         const struct d3d12_cmd_bundle_set_root_32bit_constants *p = data;

         d3d12_cmd_list_set_compute_root_32bit_constants(
            hCommandList, p->root_parameter_index, p->value_count,
            (const void *)(p + 1), p->dest_offset);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_CONSTANT_BUFFER_VIEW: {
         const struct d3d12_cmd_bundle_set_root_buffer_view *p = data;

         d3d12_cmd_list_set_graphics_root_constant_buffer_view(
            hCommandList, p->root_parameter_index, p->buffer_location);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_SHADER_RESOURCE_VIEW: {
         const struct d3d12_cmd_bundle_set_root_buffer_view *p = data;

         d3d12_cmd_list_set_graphics_root_shader_resource_view(
            hCommandList, p->root_parameter_index, p->buffer_location);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_UNORDERED_ACCESS_VIEW: {
         const struct d3d12_cmd_bundle_set_root_buffer_view *p = data;

         d3d12_cmd_list_set_graphics_root_unordered_access_view(
            hCommandList, p->root_parameter_index, p->buffer_location);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_CONSTANT_BUFFER_VIEW: {
         const struct d3d12_cmd_bundle_set_root_buffer_view *p = data;

         d3d12_cmd_list_set_compute_root_constant_buffer_view(
            hCommandList, p->root_parameter_index, p->buffer_location);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_SHADER_RESOURCE_VIEW: {
         const struct d3d12_cmd_bundle_set_root_buffer_view *p = data;

         d3d12_cmd_list_set_compute_root_shader_resource_view(
            hCommandList, p->root_parameter_index, p->buffer_location);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_UNORDERED_ACCESS_VIEW: {
         const struct d3d12_cmd_bundle_set_root_buffer_view *p = data;

         d3d12_cmd_list_set_compute_root_unordered_access_view(
            hCommandList, p->root_parameter_index, p->buffer_location);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_WRITE_BUFFER_IMMEDIATE: {
         const struct d3d12_cmd_bundle_write_buffer_immediate *p = data;
         const struct d3d12_cmd_bundle_write *writes =
            (const struct d3d12_cmd_bundle_write *)(const void *)(p + 1);
         uint32_t i;

         /* 逐条调立即写入入口（每次一条）：入口按条处理，分次调与一次调多
          * 条的次序与效果相同，也不必为主机内存不足另开失败路径。模式与参数
          * 的核对在那一侧。 */
         for (i = 0; i < p->write_count; i++) {
            D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 param;
            D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 mode;

            param.Dst = writes[i].dst;
            param.Value = writes[i].value;
            mode = (D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032)writes[i].mode;
            d3d12_cmd_list_write_buffer_immediate(hCommandList, 1, &param,
                                                  &mode);
         }
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_PIPELINE_STATE1: {
         const struct d3d12_cmd_bundle_set_pipeline_state1 *p = data;

         /* 与直接列表同一个入口：句柄为空、或对象不是建成的光追管线状态时由那一
          * 侧写一行原因、不改当前管线状态。 */
         d3d12_cmd_list_set_pipeline_state1(hCommandList, p->state_object);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_DISPATCH_RAYS: {
         const struct d3d12_cmd_bundle_dispatch_rays *p = data;

         /* 同样经直接列表的入口：结束开着的渲染通道、核对描述、上传计算根参数、
          * 按需绑管线与设栈大小之后录一次 TraceRays；拒绝的原因与直接列表相同。 */
         d3d12_cmd_list_dispatch_rays(hCommandList, &p->desc);
         break;
      }
      default:
         /* 本版本没有的类型：重放停了之后的状态与录制时不再一致，不能跳过
          * 这一条当作无害继续。 */
         d3d12_log_once(entry, "bundle packet of an unknown type",
                        "%s: command list %p: bundle %p: packet type %u (%u "
                        "bytes) is not known to this build, the rest of the "
                        "bundle is not replayed",
                        entry, (const void *)caller, (void *)bundle,
                        (unsigned)packet->type, (unsigned)packet->size);
         return;
      }
   }

   /* 只在详细档写：命令包每帧可以执行成千上万次，缺省档每次执行写一行会把日志
    * 刷满。这一行写重放之后调用方的状态（图元拓扑与视图实例掩码）与重放的包数；
    * 重放的各条入口自己另有详细行。状态没有分配时按缺省值写（拓扑未定义、掩码 0，
    * 与没有存过参数的列表在同一口径）。 */
   draw_state = d3d12_cmd_list_draw_state_rw(caller);
   d3d12_log_verbose("pfnExecuteBundle: command list %p: bundle %p: %u packets "
                     "replayed; the primitive topology is %s and the view "
                     "instance mask is 0x%08x",
                     hCommandList.pDrvPrivate, hBundle.pDrvPrivate,
                     (unsigned)replayed,
                     draw_state != NULL && draw_state->topology_set
                        ? "set" : "undefined",
                     (unsigned)(draw_state != NULL
                                   ? draw_state->view_instance_mask : 0u));
}

uint32_t
d3d12_cmd_bundle_block_count(const struct d3d12_cmd_bundle *bundle)
{
   return bundle != NULL ? bundle->block_count : 0;
}

uint32_t
d3d12_cmd_bundle_packet_count(const struct d3d12_cmd_bundle *bundle)
{
   return bundle != NULL ? bundle->packet_count : 0;
}

uint32_t
d3d12_cmd_bundle_blocks_created(const struct d3d12_cmd_bundle *bundle)
{
   return bundle != NULL ? bundle->blocks_created : 0;
}

uint32_t
d3d12_cmd_bundle_blocks_released(const struct d3d12_cmd_bundle *bundle)
{
   return bundle != NULL ? bundle->blocks_released : 0;
}
