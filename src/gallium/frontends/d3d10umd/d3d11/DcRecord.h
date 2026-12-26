/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DcRecord.h --
 *    延迟上下文的录制引擎：块分配、记录格式、指针参数的深拷贝、句柄换算、
 *    pipe 对象的引用与重放，以及状态设置一类入口的录制。
 *
 *    一、录制流放在哪里
 *    每个延迟上下文一份录制流，紧跟在 DeferredContext 对象之后（同一个运行时给
 *    的私有区）。StreamOffset() 给出流相对上下文对象的偏移，DeferredContextBytes()
 *    给出整块私有区的字节数（DcCalcPrivateDeferredContextSize 报这个值）。流在上下文
 *    建立与回收重建时初始化（DeferredContext.cpp）。运行时不并发调用同一个延迟上下文
 *    的入口，所以录制不加锁。
 *
 *    二、块与记录
 *    录制流按 64 KiB 的块增长。一次录制请求放不进当前块时新开一块，并把当前块视为
 *    用完——此时调一次本上下文的分摊处理回调（pfnPerformAmortizedProcessingCb，
 *    经 pCtx->um_callbacks 与 pCtx->hRTCoreLayer），让运行时处理到期的资源。当前块
 *    还没写过内容时不调。单条记录大于共用块时单独开一块，长度为请求大小向上对齐
 *    16；这条记录写完后该块即视为用完。开不开新块、开多大、要不要调回调的判定在
 *    ThreadPolicy.h 的 PlanArena（该文件第 4 节）。
 *
 *    每条记录以 16 字节对齐开始：
 *      struct RecordHead { unsigned member; unsigned length; };
 *      member 是 DdiTable26.h 成员表的序号，length 是整条记录（头、参数区、数组）
 *      的字节数。参数区紧跟记录头，按入口原型的参数次序逐个存值；句柄参数存的是
 *      换算过的立即上下文句柄，指针参数存成 ArrayRef（{个数, 相对记录起点的偏移}）。
 *      数组区从参数区末尾向上对齐 8 字节开始，数组元素连续存放。各入口的参数都不
 *      超过 8 字节对齐（句柄、UINT、视口、矩形），所以数组区总是对齐的。
 *
 *    三、句柄换算
 *    延迟上下文收的句柄是上下文本地的：句柄的驱动私有区里只有立即上下文对象的指针。录制时把句柄里的 pDrvPrivate 换成那个对象的指针，
 *    重放时直接把存下的句柄交给立即上下文的原实现。因此重放的实参与立即上下文直接
 *    调用时逐字段相同，录制层不必另写一份各命令的实现。句柄区里没有对象的句柄按空
 *    句柄录制，并写一行原因（不拒绝：建本地句柄与用它的次序由运行时保证）。
 *
 *    四、引用
 *    录制到资源与视图时给它们底下的 pipe 对象加一份引用，登记在本录制流的引用表里
 *    （资源与采样器视图用 gallium 的引用计数，渲染目标与深度模板视图用它们内嵌表面
 *    的纹理，可读写视图用图像资源与计数缓冲）。交出命令列表时引用表随块链一起移交，
 *    销毁命令列表时逐项放掉。着色器、输入布局、采样器、状态对象与查询不持 pipe
 *    引用：它们的存活由运行时的 API 引用保证（功能规格 6.4.3 节：销毁的句柄不会仍
 *    绑在任一上下文上）。引用按对象与释放函数去重，同一条命令列表里重复绑定的对象
 *    只加一次（只在第一次登记时加引用）。gallium 的引用计数是原子的，录制线程与
 *    立即上下文线程同时改同一对象的计数也安全。
 *
 *    五、延迟上下文上的 Map
 *    WRITE_DISCARD 在录制流里开一条 MAP_SLICE 记录，载荷就是切片本身，Map 当场把
 *    载荷的地址交给应用；切片按子资源的区域大小向上对齐 16，行距与层距取立即上下文
 *    对该资源 Map 时给出的值（驱动经 pipe_screen 的 resource_get_param 取）。NO_OVERWRITE
 *    复用本命令列表里该子资源最近的一段切片；没有最近的一段、资源不是动态、或映射
 *    类型是 READ、WRITE、READWRITE 时拒绝。Unmap 录一条 MAP_WRITEBACK 记录，载荷是
 *    切片在 Unmap 这一时刻的整段快照（不是切片的地址）：之后同一子资源再映射、再改
 *    同一段切片，也不会改动已经录下的内容，重放的次序与录制一致。重放时对立即上下文
 *    做一次 WRITE_DISCARD 的 Map，把快照逐行逐层拷进映射区，再 Unmap。切片与写回
 *    记录登记的资源都持一份 pipe 引用。
 *
 *    六、接入方式
 *    延迟上下文的表由 DeferredContext.h 的 FillContextTable 先填（录制类先填
 *    "未实现"的占位），随后 FillRecordTable<Access, Funcs> 把本层已实现的成员换成
 *    录制入口。已实现的成员在 D3D10UMD_RECORD_ENTRIES 里逐个列名：状态设置、绘制、
 *    派发、清除、拷贝与更新、查询、危险提示、平铺与标记。资源映射一类
 *    （pfnResourceMap/Unmap 与动态资源的 Map/Unmap）的返回值带映射指针，不能交给
 *    录制入口（Map 要当场给出切片、Unmap 才写回），由本文件后面的 FillMapTable
 *    单独接入。
 *    每个成员按它的声明类型选一份 Shape（记录布局、深拷贝与重放），所以写法只按
 *    签名分，不按成员分；同一个签名下的多个成员共用一份实现。
 *
 *    七、重放
 *    ReplayStream 按块与记录的次序逐条调立即上下文的原实现表（Device::inner_funcs，
 *    不经加锁的转发；执行入口已持锁）。入口按成员号查找，成员在表里的偏移取 2.6
 *    表的结构，同一个成员在较短的表里位置相同（各版接口的表都是 2.6 表的前缀）。
 *    为空的槽位跳过。
 *
 *    八、单测
 *    本头不依赖 gallium、State.h 与 Device：Access 给出从 hDevice 取上下文、写日志、
 *    调分摊回调、持有引用、算用户内存参数跨度、给视频视图的表面资源加引用与取一次
 *    映射的几何，驱动与单测各给一份（DcRecord.cpp、DcMap.cpp 与 DcRecord_test.cpp）。
 *    表与成员类型取 WDK 的 d3d10umddi.h。
 * 文档：D11-OPT-THRD
 */

#ifndef D3D10UMD_DC_RECORD_H
#define D3D10UMD_DC_RECORD_H

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <type_traits>

#include "DeferredContext.h"
#include "ThreadPolicy.h"

namespace d3d10umd_record {

/* ---- 记录格式与录制流 ------------------------------------------------------- */

/* 记录头。member 是 DdiTable26.h 成员表的序号，length 是整条记录的字节数（含头、
 * 参数区与数组）。 */
struct RecordHead
{
   unsigned member;
   unsigned length;
};

/* 数组参数：个数与相对记录起点的字节偏移。个数为 0 时重放按空指针传。 */
struct ArrayRef
{
   unsigned count;
   unsigned offset;
};

/* 引用表的一项：pipe 对象与其释放函数。释放函数拿对象指针，放掉录制时加的那一份
 * 引用。 */
struct RecordHold
{
   void *object;
   void (*release)(void *object);
};

/* 一次映射的子资源几何。row_pitch 与 depth_pitch 取立即上下文对该资源 Map 时给出的
 * 行距与层距（驱动经 pipe_screen 的 resource_get_param 取，单测给出固定值）；
 * row_bytes 是行内有效字节数（宽按格式的块取整），height 是这个子资源按块折算的
 * 行数（见 BlockRowCount），depth 是层数。dynamic 是资源建设备时的 Usage 是否为
 * 动态。 */
struct MapGeometry
{
   unsigned row_pitch;
   unsigned depth_pitch;
   unsigned row_bytes;
   unsigned height;
   unsigned depth;
   bool dynamic;
};

/* 取一次映射几何的结果。失败时 reason 写出原因（资源没有 pipe 对象、子资源号越界、
 * 屏不支持 resource_get_param 一类），调用点写日志并拒绝这次 Map。 */
struct MapInfoAnswer
{
   bool ok;
   MapGeometry geometry;
   const char *reason;
};

/* 延迟上下文上的一段切片：本命令列表为该子资源分配的写入区。resource 是立即上下文
 * 的资源对象（查找键），data 是切片起点（录制流里一条 MAP_SLICE 记录的载荷），bytes
 * 是切片字节数（向上对齐 16）。每个子资源只记最近的一段：NO_OVERWRITE 复用它。 */
struct MapSlice
{
   void *resource;
   unsigned subresource;
   MapGeometry geometry;
   void *data;
   unsigned long long bytes;
};

/* 像素高按格式的块高折成的行数。压缩格式（BC1～BC7 的块是 4×4）的一行是一行块：
 * 行距（RowPitch）按块行给出，与立即上下文映射时 pipe_transfer 的 stride、系统内存
 * 上传读源数据（util_copy_rect）的口径相同；行数按块高向上取整，mip 边缘不足一块
 * 的几行也占一行块。未压缩格式的块高为 1，行数就是像素高。block_height 为 0 时按 1
 * 算。行数若按像素高算，压缩格式的切片会比映射区多出三倍的行，写回时写出映射区，
 * 上传时读出应用的源缓冲。 */
inline unsigned
BlockRowCount(unsigned height, unsigned block_height)
{
   const unsigned long long bh = block_height != 0 ? block_height : 1u;

   return (unsigned)(((unsigned long long)height + bh - 1u) / bh);
}

/* 一段切片要多少字节：层与层按层距排、行与行按行距排，最后一行只算到行内有效
 * 字节数。与立即上下文一次 Map 覆盖的区域相同（不含尾部的对齐填充）。 */
inline unsigned long long
MapSliceSpan(const MapGeometry &geometry)
{
   return (unsigned long long)(geometry.depth > 0 ? geometry.depth - 1 : 0) *
             (unsigned long long)geometry.depth_pitch +
          (unsigned long long)(geometry.height > 0 ? geometry.height - 1 : 0) *
             (unsigned long long)geometry.row_pitch +
          (geometry.height > 0 ? (unsigned long long)geometry.row_bytes : 0ull);
}

/* 一块录制内存。data 是 16 字节对齐的记录起点；raw 是分配出来的原指针，释放时用
 * 它。 */
struct RecordBlock
{
   RecordBlock *next;
   unsigned long long bytes;
   unsigned long long used;
   unsigned char *raw;
   unsigned char *data;
};

/* 一个延迟上下文的录制流。first 是写入次序上的第一块，last 是当前块；used 是当前
 * 块已用的字节数。failed 为真表示某一条记录因内存不足没写成（命令列表建立时据此
 * 报 E_OUTOFMEMORY）。slices 是本命令列表里各子资源最近一段映射切片的登记表。 */
struct RecordStream
{
   RecordBlock *first;
   RecordBlock *last;
   unsigned long long used;
   unsigned records;
   RecordHold *holds;
   unsigned holds_count;
   unsigned holds_capacity;
   MapSlice *slices;
   unsigned slices_count;
   unsigned slices_capacity;
   bool failed;
};

/* 记录的起点按 16 字节对齐；数组区按 8 字节对齐。 */
static const unsigned RECORD_ALIGN = 16u;
static const unsigned ARRAY_ALIGN = 8u;

inline constexpr unsigned long long
AlignUp(unsigned long long value, unsigned align)
{
   return (value + (unsigned long long)(align - 1)) &
          ~(unsigned long long)(align - 1);
}

inline constexpr unsigned long long
AlignUp16(unsigned long long value)
{
   return AlignUp(value, RECORD_ALIGN);
}

/* 把流清成空：不改动已分配的块与引用（用于移交之后）。 */
inline void
StreamInit(RecordStream *stream)
{
   memset(stream, 0, sizeof *stream);
}

/* 为一条记录开一块内存。bytes 是块的字节数；malloc 只保证 max_align_t 的对齐，
 * 这里再向上对齐出 16 字节的记录起点。 */
inline bool
OpenBlock(RecordStream *stream, unsigned long long bytes)
{
   RecordBlock *block = (RecordBlock *)calloc(1, sizeof *block);

   if (block == NULL)
      return false;

   block->raw = (unsigned char *)malloc((size_t)bytes + RECORD_ALIGN);
   if (block->raw == NULL) {
      free(block);
      return false;
   }
   block->bytes = bytes;
   block->used = 0;
   block->data = (unsigned char *)AlignUp((unsigned long long)(size_t)block->raw,
                                          RECORD_ALIGN);
   block->next = NULL;

   if (stream->last != NULL)
      stream->last->next = block;
   else
      stream->first = block;
   stream->last = block;
   stream->used = 0;
   return true;
}

/* 放掉一块的分配。 */
inline void
CloseBlock(RecordBlock *block)
{
   free(block->raw);
   free(block);
}

/* 登记一个 pipe 对象的引用：同一个对象用同一个释放函数登记过的不再加。新登记与已
 * 登记都算成功；分配不出来时返回 HOLD_FAILED，调用点写一行原因。加引用只在 HOLD_ADDED
 * 时做（见 DcRecord.cpp），已登记的对象不再加。 */
enum HoldState {
   HOLD_ADDED = 0,
   HOLD_PRESENT,
   HOLD_FAILED,
};

inline HoldState
HoldAdd(RecordStream *stream, void *object, void (*release)(void *object))
{
   for (unsigned i = 0; i < stream->holds_count; ++i) {
      if (stream->holds[i].object == object && stream->holds[i].release == release)
         return HOLD_PRESENT;
   }

   if (stream->holds_count == stream->holds_capacity) {
      unsigned capacity = stream->holds_capacity * 2u;
      RecordHold *holds;

      if (capacity == 0)
         capacity = 8u;
      holds = (RecordHold *)realloc(stream->holds,
                                   (size_t)capacity * sizeof(RecordHold));
      if (holds == NULL)
         return HOLD_FAILED;
      stream->holds = holds;
      stream->holds_capacity = capacity;
   }

   stream->holds[stream->holds_count].object = object;
   stream->holds[stream->holds_count].release = release;
   ++stream->holds_count;
   return HOLD_ADDED;
}

/* 放掉全部块与全部引用，把流清成空。放弃命令列表、销毁命令列表与回收重建时调。 */
inline void
StreamClear(RecordStream *stream)
{
   RecordBlock *block = stream->first;

   while (block != NULL) {
      RecordBlock *next = block->next;
      CloseBlock(block);
      block = next;
   }
   for (unsigned i = 0; i < stream->holds_count; ++i)
      stream->holds[i].release(stream->holds[i].object);

   free(stream->holds);
   free(stream->slices);
   StreamInit(stream);
}

/* 把 from 的块链、记录数、引用表与切片登记表交给 to（to 必须为空），from 随即为空
 * 且不再释放那些块（命令列表接过录制流时用）。 */
inline void
StreamMove(RecordStream *to, RecordStream *from)
{
   *to = *from;
   StreamInit(from);
}

/* 查本命令列表里某个子资源最近一段切片；没有返回 NULL。resource 是立即上下文的资源
 * 对象。 */
inline MapSlice *
MapSliceFind(RecordStream *stream, const void *resource, unsigned subresource)
{
   for (unsigned i = 0; i < stream->slices_count; ++i) {
      if (stream->slices[i].resource == resource &&
          stream->slices[i].subresource == subresource)
         return &stream->slices[i];
   }
   return NULL;
}

/* 登记一段切片（同一个子资源已有登记时就地改写最近一段）。分配失败返回 false，调用
 * 点写一行原因后拒绝这次 Map。 */
inline bool
MapSliceRemember(RecordStream *stream, void *resource, unsigned subresource,
                 const MapGeometry &geometry, void *data,
                 unsigned long long bytes)
{
   MapSlice *slice = MapSliceFind(stream, resource, subresource);

   if (slice == NULL) {
      if (stream->slices_count == stream->slices_capacity) {
         unsigned capacity = stream->slices_capacity * 2u;
         MapSlice *slices;

         if (capacity == 0)
            capacity = 4u;
         slices = (MapSlice *)realloc(
            stream->slices, (size_t)capacity * sizeof(MapSlice));
         if (slices == NULL)
            return false;
         stream->slices = slices;
         stream->slices_capacity = capacity;
      }
      slice = &stream->slices[stream->slices_count++];
   }

   slice->resource = resource;
   slice->subresource = subresource;
   slice->geometry = geometry;
   slice->data = data;
   slice->bytes = bytes;
   return true;
}

/* ---- 一条记录的写出 --------------------------------------------------------- */

/* 一条记录在流里的位置。record 是记录起点，args 是参数区，payload 是数组区，
 * bytes 是整条记录的字节数，payload_bytes 是数组区的字节数（由载荷长度的计算处
 * 给出，写数组区的深拷贝按它取长度）。 */
struct RecordFrame
{
   unsigned char *record;
   unsigned char *args;
   unsigned char *payload;
   unsigned bytes;
   unsigned payload_bytes;
   bool ok;
};

/* 在流里开一条记录。payload_bytes 是数组区的字节数。放不进当前块时新开一块（此时
 * 调一次分摊回调），记录从块起点写起。参数区清零，调用点只写有效字段。 */
template <class Access, class Args>
inline RecordFrame
BeginRecord(RecordStream *stream, d3d10umd_dc::DeferredContext *pCtx,
            const char *member, unsigned id, unsigned payload_bytes,
            unsigned *log_count)
{
   RecordFrame frame = { NULL, NULL, NULL, 0, 0, false };
   const unsigned long long args_end =
      (unsigned long long)sizeof(RecordHead) + (unsigned long long)sizeof(Args);
   const unsigned long long payload_offset = AlignUp(args_end, ARRAY_ALIGN);
   const unsigned long long total = payload_offset + payload_bytes;
   unsigned long long used = AlignUp16(stream->used);
   d3d10umd_thread::ArenaPlan plan = d3d10umd_thread::PlanArena(used, total);

   if (stream->last == NULL) {
      /* 还没有块：开第一块，没有"用完一块"可言，不调回调。 */
      plan.open_block = true;
      plan.call_amortized = false;
      plan.block_bytes =
         total > (unsigned long long)d3d10umd_thread::ARENA_BLOCK_BYTES
            ? AlignUp16(total)
            : (unsigned long long)d3d10umd_thread::ARENA_BLOCK_BYTES;
   }

   if (plan.open_block) {
      if (plan.call_amortized)
         Access::Amortized(pCtx);
      if (!OpenBlock(stream, plan.block_bytes)) {
         if (!stream->failed) {
            char why[192];
            snprintf(why, sizeof why,
                     "member=%s: could not allocate a %llu-byte record block "
                     "(out of memory); this command list can not be finished",
                     member, (unsigned long long)plan.block_bytes);
            Access::Log(pCtx, member, why, log_count);
            stream->failed = true;
         }
         return frame;
      }
      used = 0;
   }

   unsigned char *start = stream->last->data + used;
   unsigned char *args = start + sizeof(RecordHead);
   unsigned char *payload = start + payload_offset;
   RecordHead *head = (RecordHead *)start;

   head->member = id;
   head->length = (unsigned)total;
   memset(args, 0, sizeof(Args));

   stream->used = used + total;
   stream->last->used = used + total;
   ++stream->records;

   frame.record = start;
   frame.args = args;
   frame.payload = payload;
   frame.bytes = (unsigned)total;
   frame.payload_bytes = payload_bytes;
   frame.ok = true;
   return frame;
}

/* 在数组区里留 count 个元素，写进 ArrayRef。count 为 0 时不占数组区，偏移也记 0。 */
template <class T>
inline T *
ArrayPayload(RecordFrame &frame, ArrayRef *ref, unsigned count,
             unsigned char **cursor)
{
   T *out = (T *)*cursor;

   ref->count = count;
   ref->offset = count != 0 ? (unsigned)(*cursor - frame.record) : 0u;
   *cursor += (size_t)count * sizeof(T);
   return out;
}

/* 重放时取数组区的指针；个数为 0 时给空指针，与录制时的空指针一致。 */
template <class T>
inline const T *
ArrayAt(const unsigned char *record, const ArrayRef &ref)
{
   return ref.count != 0 ? (const T *)(record + ref.offset) : NULL;
}

/* 按偏移取表里的函数指针。用 memcpy 读，不强依赖函数指针的对齐。 */
template <class Pfn>
inline Pfn
EntryAt(void *inner, unsigned offset)
{
   Pfn entry;

   memcpy(&entry, (const unsigned char *)inner + offset, sizeof entry);
   return entry;
}

/* 默认返回值：void 的入口直接返回，其余给 0 值。 */
template <class R>
inline R
ReturnDefault()
{
   if constexpr (std::is_same<R, void>::value)
      return;
   else
      return R();
}

/* ---- 句柄换算与引用 --------------------------------------------------------- */

/* 句柄结构都有 pDrvPrivate 一项。 */
template <class T, class = void>
struct IsHandle : std::false_type
{
};

template <class T>
struct IsHandle<T, std::void_t<decltype(std::declval<T>().pDrvPrivate)>>
   : std::true_type
{
};

/* 把延迟上下文的本地句柄换成立即上下文的句柄：句柄区里的对象指针直接写进
 * pDrvPrivate。句柄区为空时写一行原因并录成空句柄。 */
template <class Access, class H>
inline H
RecordHandle(d3d10umd_dc::DeferredContext *pCtx, const char *member, H handle,
             unsigned *log_count)
{
   if constexpr (IsHandle<H>::value) {
      if (handle.pDrvPrivate != NULL) {
         void *object = d3d10umd_dc::LocalContents(handle.pDrvPrivate);

         if (object == NULL) {
            char why[160];
            snprintf(why, sizeof why,
                     "handle region=%p has no immediate-context object; "
                     "recorded as a null handle", handle.pDrvPrivate);
            Access::Log(pCtx, member, why, log_count);
         }
         handle.pDrvPrivate = object;
      }
   } else {
      (void)pCtx;
      (void)member;
      (void)log_count;
   }
   return handle;
}

/* 资源与视图的 pipe 对象要加引用；其余对象不加（见文件头第四节）。 */
template <class Access, class H>
struct HandleReference
{
   static bool Add(d3d10umd_dc::DeferredContext *, const char *, void *,
                   unsigned *)
   {
      return true;
   }
};

template <class Access>
struct HandleReference<Access, D3D10DDI_HRESOURCE>
{
   static bool Add(d3d10umd_dc::DeferredContext *pCtx, const char *member,
                   void *object, unsigned *log_count)
   {
      return Access::HoldResource(pCtx, member, object, log_count);
   }
};

template <class Access>
struct HandleReference<Access, D3D10DDI_HSHADERRESOURCEVIEW>
{
   static bool Add(d3d10umd_dc::DeferredContext *pCtx, const char *member,
                   void *object, unsigned *log_count)
   {
      return Access::HoldShaderResourceView(pCtx, member, object, log_count);
   }
};

template <class Access>
struct HandleReference<Access, D3D10DDI_HRENDERTARGETVIEW>
{
   static bool Add(d3d10umd_dc::DeferredContext *pCtx, const char *member,
                   void *object, unsigned *log_count)
   {
      return Access::HoldRenderTargetView(pCtx, member, object, log_count);
   }
};

template <class Access>
struct HandleReference<Access, D3D10DDI_HDEPTHSTENCILVIEW>
{
   static bool Add(d3d10umd_dc::DeferredContext *pCtx, const char *member,
                   void *object, unsigned *log_count)
   {
      return Access::HoldDepthStencilView(pCtx, member, object, log_count);
   }
};

template <class Access>
struct HandleReference<Access, D3D11DDI_HUNORDEREDACCESSVIEW>
{
   static bool Add(d3d10umd_dc::DeferredContext *pCtx, const char *member,
                   void *object, unsigned *log_count)
   {
      return Access::HoldUnorderedAccessView(pCtx, member, object, log_count);
   }
};

/* 换算一个句柄，再按类型决定要不要给 pipe 对象加引用。 */
template <class Access, class H>
inline H
RecordObject(d3d10umd_dc::DeferredContext *pCtx, const char *member, H handle,
             unsigned *log_count)
{
   handle = RecordHandle<Access>(pCtx, member, handle, log_count);
   if constexpr (IsHandle<H>::value) {
      if (handle.pDrvPrivate != NULL &&
          !HandleReference<Access, H>::Add(pCtx, member, handle.pDrvPrivate,
                                           log_count)) {
         char why[176];
         snprintf(why, sizeof why,
                  "member=%s object=%p: could not record a pipe reference "
                  "(out of memory); the object may be freed before replay",
                  member, handle.pDrvPrivate);
         Access::Log(pCtx, member, why, log_count);
      }
   }
   return handle;
}

/* ---- 数组区的字节数与按类型换算的句柄 ------------------------------------- */

/* 一条记录的数组区字节数。默认由签名的 Shape 从参数算（Shape::PayloadBytes）；
 * 系统内存上传（pfnResourceUpdateSubresourceUP 与
 * pfnDefaultConstantBufferUpdateSubresourceUP）的源数据跨度要按资源的格式与子资源
 * 尺寸算，由驱动给出（Access::SourceBytes），这两个成员由下面参数表的定长重载
 * 接管，其余签名走上面的变参版本。 */
template <class Base, class Access, class... A>
inline unsigned
PayloadBytesFor(d3d10umd_dc::DeferredContext *, const char *, unsigned *, A... args)
{
   return Base::PayloadBytes(args...);
}

template <class Base, class Access>
inline unsigned
PayloadBytesFor(d3d10umd_dc::DeferredContext *pCtx, const char *member,
                unsigned *log_count, D3D10DDI_HDEVICE hDevice,
                D3D10DDI_HRESOURCE resource, UINT subresource,
                const D3D10_DDI_BOX *box, const VOID *source, UINT row_pitch,
                UINT depth_pitch, UINT copy_flags)
{
   (void)hDevice;
   (void)source;
   (void)copy_flags;
   /* 实参里给的是延迟上下文的本地句柄，先换算成立即上下文的资源，再由驱动按资源的
    * 格式取源数据跨度。Write 收到的是同一份原始实参（本地句柄），自己再换算一次；
    * 两处都从本地句柄区换算，不能把已换算的对象指针再交给 RecordHandle（那会把对象
    * 指针当成句柄区、读它的首个指针）。 */
   resource = RecordHandle<Access>(pCtx, member, resource, log_count);
   return (unsigned)Access::SourceBytes(pCtx, member, resource, subresource, box,
                                        row_pitch, depth_pitch, log_count);
}

/* 以"句柄类型 + VOID*"给出的句柄参数（ClearView、Discard 与 TiledResourceBarrier）：
 * 按类型换成具体句柄再走 RecordObject，资源与图形视图各按自己的规则加引用。三种
 * 视频视图（解码器输出、视频处理器输入与输出）的句柄结构同样只有一个 pDrvPrivate，
 * 本地句柄区里是立即上下文对象；对象交给驱动取它引用的表面资源并加引用（视频视图
 * 的清除在重放时按它取表面）。类型不是这些时写一行原因，录成空句柄。类型值取
 * D3D11DDI_HANDLETYPE 枚举（D3D10DDI_HT_*、D3D11DDI_HT_UNORDEREDACCESSVIEW 与
 * D3D11_1DDI_HT_VIDEO*VIEW）。 */
template <class Access>
inline void *
RecordTypedHandle(d3d10umd_dc::DeferredContext *pCtx, const char *member,
                  unsigned type, void *region, unsigned *log_count)
{
   if (region == NULL)
      return NULL;

   switch (type) {
   case D3D10DDI_HT_RESOURCE: {
      D3D10DDI_HRESOURCE handle = { region };

      return RecordObject<Access>(pCtx, member, handle, log_count).pDrvPrivate;
   }
   case D3D10DDI_HT_SHADERRESOURCEVIEW: {
      D3D10DDI_HSHADERRESOURCEVIEW handle = { region };

      return RecordObject<Access>(pCtx, member, handle, log_count).pDrvPrivate;
   }
   case D3D10DDI_HT_RENDERTARGETVIEW: {
      D3D10DDI_HRENDERTARGETVIEW handle = { region };

      return RecordObject<Access>(pCtx, member, handle, log_count).pDrvPrivate;
   }
   case D3D10DDI_HT_DEPTHSTENCILVIEW: {
      D3D10DDI_HDEPTHSTENCILVIEW handle = { region };

      return RecordObject<Access>(pCtx, member, handle, log_count).pDrvPrivate;
   }
   case D3D11DDI_HT_UNORDEREDACCESSVIEW: {
      D3D11DDI_HUNORDEREDACCESSVIEW handle = { region };

      return RecordObject<Access>(pCtx, member, handle, log_count).pDrvPrivate;
   }
   case D3D11_1DDI_HT_VIDEODECODEROUTPUTVIEW:
   case D3D11_1DDI_HT_VIDEOPROCESSORINPUTVIEW:
   case D3D11_1DDI_HT_VIDEOPROCESSOROUTPUTVIEW: {
      D3D11_1DDI_HVIDEODECODEROUTPUTVIEW handle = { region };

      handle = RecordHandle<Access>(pCtx, member, handle, log_count);
      if (handle.pDrvPrivate != NULL)
         Access::HoldVideoView(pCtx, member, type, handle.pDrvPrivate, log_count);
      return handle.pDrvPrivate;
   }
   default: {
      char why[192];

      snprintf(why, sizeof why,
               "handle type=%u region=%p: not a resource, a graphics view or one "
               "of the three video views; recorded as a null handle", type,
               region);
      Access::Log(pCtx, member, why, log_count);
      return NULL;
   }
   }
}

/* ---- 成员号、成员名与 2.6 表的类型 ------------------------------------------ */

/* 成员号是 DdiTable26.h 成员表的序号。 */
enum RecordMember : unsigned {
#define D3D10UMD_REC_ENUM(Name, Pfn, Kind) ID_##Name,
   D3D10UMD_DDI_TABLE26(D3D10UMD_REC_ENUM)
#undef D3D10UMD_REC_ENUM
   MEMBER_COUNT_
};

/* 不在设备函数表里的记录号：MAP_SLICE 是 Map 切片的载体（载荷就是切片本身，
 * 重放跳过它；切片的登记表另记），MAP_WRITEBACK 是 Unmap 写回的一条（载荷是切片在
 * Unmap 时的整段快照，重放时对立即上下文 Map(WRITE_DISCARD)、整段拷入、Unmap），
 * EXEC_SUBLIST 是延迟上下文执行子命令列表的一条（载荷是子列表的录制流指针，重放时
 * 递归；子列表的共享体由本录制流的引用表持住）。 */
static const unsigned MAP_SLICE_MEMBER = MEMBER_COUNT_;
static const unsigned MAP_WRITEBACK_MEMBER = MEMBER_COUNT_ + 1u;
static const unsigned EXEC_SUBLIST_MEMBER = MEMBER_COUNT_ + 2u;

/* 执行子列表记录的参数区。stream 指向子列表共享体里的录制流；重放时由调用方给出的
 * 嵌套重放处理者递归，并在子列表前后各清一次状态（功能规格 6.3.7 节：延迟上下文上
 * 执行命令列表与立即上下文上执行一样有隐式清状态的后效）。 */
struct ExecSubListArgs
{
   const RecordStream *stream;
};

/* 成员名（日志用）。序号越界时给 "?"。 */
inline const char *
RecordMemberName(unsigned id)
{
#define D3D10UMD_REC_NAME(Name, Pfn, Kind) #Name,
   static const char *const names[] = {
      D3D10UMD_DDI_TABLE26(D3D10UMD_REC_NAME)
   };
#undef D3D10UMD_REC_NAME

   return id < sizeof names / sizeof names[0] ? names[id] : "?";
}

/* ---- 各类签名的记录布局与重放 ----------------------------------------------- */

/* 一类入口签名一份。主模板只有声明：没有特化的签名表示本层还没有接入，安装与重放
 * 都不碰它。每份给出参数区的结构（Args）、数组区的字节数（PayloadBytes）、深拷贝
 * （Write）与重放（Replay）。 */
template <class Pfn, unsigned Id>
struct Shape;

/* 单个着色器句柄：绑定各阶段的着色器。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HSHADER), Id>
{
   struct Args
   {
      D3D10DDI_HSHADER shader;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HSHADER)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, D3D10DDI_HSHADER shader,
         unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->shader = RecordObject<Access>(pCtx, member, shader, log_count);
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, D3D10DDI_HSHADER);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.shader);
   }
};

/* 带类接口的着色器绑定：着色器、类实例个数与两张等长的数组（接口标识与指针数据）。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HSHADER, UINT,
                               const UINT *, const D3D11DDIARG_POINTERDATA *),
            Id>
{
   struct Args
   {
      D3D10DDI_HSHADER shader;
      UINT count;
      ArrayRef ifaces;
      ArrayRef pointer_data;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HSHADER, UINT count,
                const UINT *ifaces, const D3D11DDIARG_POINTERDATA *pointer_data)
   {
      unsigned bytes = 0u;

      if (ifaces != NULL)
         bytes += count * (unsigned)sizeof(UINT);
      if (pointer_data != NULL)
         bytes += count * (unsigned)sizeof(D3D11DDIARG_POINTERDATA);
      return bytes;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, D3D10DDI_HSHADER shader,
         UINT count, const UINT *ifaces,
         const D3D11DDIARG_POINTERDATA *pointer_data, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;
      unsigned char *cursor = frame.payload;
      unsigned n;

      args->shader = RecordObject<Access>(pCtx, member, shader, log_count);
      args->count = count;

      n = ifaces != NULL ? count : 0u;
      UINT *out_ifaces = ArrayPayload<UINT>(frame, &args->ifaces, n, &cursor);
      for (unsigned i = 0; i < n; ++i)
         out_ifaces[i] = ifaces[i];

      n = pointer_data != NULL ? count : 0u;
      D3D11DDIARG_POINTERDATA *out_data =
         ArrayPayload<D3D11DDIARG_POINTERDATA>(frame, &args->pointer_data, n,
                                               &cursor);
      for (unsigned i = 0; i < n; ++i)
         out_data[i] = pointer_data[i];
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *record, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, D3D10DDI_HSHADER, UINT,
                                  const UINT *,
                                  const D3D11DDIARG_POINTERDATA *);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.shader, args.count,
               ArrayAt<UINT>(record, args.ifaces),
               ArrayAt<D3D11DDIARG_POINTERDATA>(record, args.pointer_data));
   }
};

/* 着色器资源视图的绑定：起始槽、个数与视图数组。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, UINT, UINT,
                               const D3D10DDI_HSHADERRESOURCEVIEW *), Id>
{
   struct Args
   {
      UINT start_slot;
      UINT count;
      ArrayRef views;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, UINT, UINT count,
                const D3D10DDI_HSHADERRESOURCEVIEW *views)
   {
      return views != NULL ? count * (unsigned)sizeof(D3D10DDI_HSHADERRESOURCEVIEW)
                           : 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, UINT start_slot, UINT count,
         const D3D10DDI_HSHADERRESOURCEVIEW *views, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;
      unsigned char *cursor = frame.payload;
      unsigned n = views != NULL ? count : 0u;
      D3D10DDI_HSHADERRESOURCEVIEW *out =
         ArrayPayload<D3D10DDI_HSHADERRESOURCEVIEW>(frame, &args->views, n,
                                                    &cursor);

      args->start_slot = start_slot;
      args->count = count;
      for (unsigned i = 0; i < n; ++i)
         out[i] = RecordObject<Access>(pCtx, member, views[i], log_count);
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *record, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, UINT, UINT,
                                  const D3D10DDI_HSHADERRESOURCEVIEW *);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.start_slot, args.count,
               ArrayAt<D3D10DDI_HSHADERRESOURCEVIEW>(record, args.views));
   }
};

/* 采样器的绑定：起始槽、个数与采样器数组。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, UINT, UINT,
                               const D3D10DDI_HSAMPLER *), Id>
{
   struct Args
   {
      UINT start_slot;
      UINT count;
      ArrayRef samplers;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, UINT, UINT count,
                const D3D10DDI_HSAMPLER *samplers)
   {
      return samplers != NULL ? count * (unsigned)sizeof(D3D10DDI_HSAMPLER) : 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, UINT start_slot, UINT count,
         const D3D10DDI_HSAMPLER *samplers, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;
      unsigned char *cursor = frame.payload;
      unsigned n = samplers != NULL ? count : 0u;
      D3D10DDI_HSAMPLER *out =
         ArrayPayload<D3D10DDI_HSAMPLER>(frame, &args->samplers, n, &cursor);

      args->start_slot = start_slot;
      args->count = count;
      for (unsigned i = 0; i < n; ++i)
         out[i] = RecordObject<Access>(pCtx, member, samplers[i], log_count);
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *record, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, UINT, UINT,
                                  const D3D10DDI_HSAMPLER *);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.start_slot, args.count,
               ArrayAt<D3D10DDI_HSAMPLER>(record, args.samplers));
   }
};

/* 着色器缓冲与顶点缓冲的共同形态：起始槽、个数、资源数组，以及两张可空的
 * 等长 UINT 数组（着色器缓冲是首常量与常量个数，顶点缓冲是步长与偏移）。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, UINT, UINT,
                               const D3D10DDI_HRESOURCE *, const UINT *,
                               const UINT *), Id>
{
   struct Args
   {
      UINT start_slot;
      UINT count;
      ArrayRef resources;
      ArrayRef first;
      ArrayRef second;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, UINT, UINT count,
                const D3D10DDI_HRESOURCE *resources, const UINT *first,
                const UINT *second)
   {
      unsigned bytes = 0u;

      if (resources != NULL)
         bytes += count * (unsigned)sizeof(D3D10DDI_HRESOURCE);
      if (first != NULL)
         bytes += count * (unsigned)sizeof(UINT);
      if (second != NULL)
         bytes += count * (unsigned)sizeof(UINT);
      return bytes;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, UINT start_slot, UINT count,
         const D3D10DDI_HRESOURCE *resources, const UINT *first,
         const UINT *second, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;
      unsigned char *cursor = frame.payload;
      unsigned n;

      args->start_slot = start_slot;
      args->count = count;

      n = resources != NULL ? count : 0u;
      D3D10DDI_HRESOURCE *out_resources =
         ArrayPayload<D3D10DDI_HRESOURCE>(frame, &args->resources, n, &cursor);
      for (unsigned i = 0; i < n; ++i)
         out_resources[i] = RecordObject<Access>(pCtx, member, resources[i],
                                                 log_count);

      n = first != NULL ? count : 0u;
      UINT *out_first = ArrayPayload<UINT>(frame, &args->first, n, &cursor);
      for (unsigned i = 0; i < n; ++i)
         out_first[i] = first[i];

      n = second != NULL ? count : 0u;
      UINT *out_second = ArrayPayload<UINT>(frame, &args->second, n, &cursor);
      for (unsigned i = 0; i < n; ++i)
         out_second[i] = second[i];
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *record, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, UINT, UINT,
                                  const D3D10DDI_HRESOURCE *, const UINT *,
                                  const UINT *);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.start_slot, args.count,
               ArrayAt<D3D10DDI_HRESOURCE>(record, args.resources),
               ArrayAt<UINT>(record, args.first),
               ArrayAt<UINT>(record, args.second));
   }
};

/* 索引缓冲：资源、格式与偏移。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, DXGI_FORMAT,
                               UINT), Id>
{
   struct Args
   {
      D3D10DDI_HRESOURCE buffer;
      DXGI_FORMAT format;
      UINT offset;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, DXGI_FORMAT, UINT)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE buffer,
         DXGI_FORMAT format, UINT offset, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->buffer = RecordObject<Access>(pCtx, member, buffer, log_count);
      args->format = format;
      args->offset = offset;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE,
                                  DXGI_FORMAT, UINT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.buffer, args.format, args.offset);
   }
};

/* 输入布局。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HELEMENTLAYOUT), Id>
{
   struct Args
   {
      D3D10DDI_HELEMENTLAYOUT layout;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HELEMENTLAYOUT)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE,
         D3D10DDI_HELEMENTLAYOUT layout, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->layout = RecordObject<Access>(pCtx, member, layout, log_count);
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, D3D10DDI_HELEMENTLAYOUT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.layout);
   }
};

/* 图元拓扑。枚举按底层整数存，重放时转回枚举。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE,
                               D3D10_DDI_PRIMITIVE_TOPOLOGY), Id>
{
   struct Args
   {
      unsigned topology;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10_DDI_PRIMITIVE_TOPOLOGY)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *, D3D10DDI_HDEVICE, D3D10_DDI_PRIMITIVE_TOPOLOGY topology,
         unsigned *)
   {
      Args *args = (Args *)frame.args;

      args->topology = (unsigned)topology;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE,
                                  D3D10_DDI_PRIMITIVE_TOPOLOGY);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, (D3D10_DDI_PRIMITIVE_TOPOLOGY)args.topology);
   }
};

/* 流输出目标：个数、清除目标数、资源数组与偏移数组。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, UINT, UINT,
                               const D3D10DDI_HRESOURCE *, const UINT *), Id>
{
   struct Args
   {
      UINT count;
      UINT clear_targets;
      ArrayRef resources;
      ArrayRef offsets;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, UINT count,
                UINT, const D3D10DDI_HRESOURCE *resources, const UINT *offsets)
   {
      unsigned bytes = 0u;

      if (resources != NULL)
         bytes += count * (unsigned)sizeof(D3D10DDI_HRESOURCE);
      if (offsets != NULL)
         bytes += count * (unsigned)sizeof(UINT);
      return bytes;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, UINT count, UINT clear_targets,
         const D3D10DDI_HRESOURCE *resources, const UINT *offsets,
         unsigned *log_count)
   {
      Args *args = (Args *)frame.args;
      unsigned char *cursor = frame.payload;
      unsigned n;

      args->count = count;
      args->clear_targets = clear_targets;

      n = resources != NULL ? count : 0u;
      D3D10DDI_HRESOURCE *out_resources =
         ArrayPayload<D3D10DDI_HRESOURCE>(frame, &args->resources, n, &cursor);
      for (unsigned i = 0; i < n; ++i)
         out_resources[i] = RecordObject<Access>(pCtx, member, resources[i],
                                                 log_count);

      n = offsets != NULL ? count : 0u;
      UINT *out_offsets = ArrayPayload<UINT>(frame, &args->offsets, n, &cursor);
      for (unsigned i = 0; i < n; ++i)
         out_offsets[i] = offsets[i];
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *record, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, UINT, UINT,
                                  const D3D10DDI_HRESOURCE *, const UINT *);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.count, args.clear_targets,
               ArrayAt<D3D10DDI_HRESOURCE>(record, args.resources),
               ArrayAt<UINT>(record, args.offsets));
   }
};

/* 渲染目标与可读写视图的绑定，含 UAV 起点、个数与更新范围。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE,
                               const D3D10DDI_HRENDERTARGETVIEW *, UINT, UINT,
                               D3D10DDI_HDEPTHSTENCILVIEW,
                               const D3D11DDI_HUNORDEREDACCESSVIEW *,
                               const UINT *, UINT, UINT, UINT, UINT), Id>
{
   struct Args
   {
      UINT num_rtv;
      UINT clear_slots;
      D3D10DDI_HDEPTHSTENCILVIEW dsv;
      UINT uav_start;
      UINT num_uav;
      UINT uav_range_start;
      UINT uav_range_size;
      ArrayRef rtvs;
      ArrayRef uavs;
      ArrayRef uav_counts;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE,
                const D3D10DDI_HRENDERTARGETVIEW *rtvs, UINT num_rtv,
                UINT, D3D10DDI_HDEPTHSTENCILVIEW,
                const D3D11DDI_HUNORDEREDACCESSVIEW *uavs, const UINT *uav_counts,
                UINT, UINT num_uav, UINT, UINT)
   {
      unsigned bytes = 0u;

      if (rtvs != NULL)
         bytes += num_rtv * (unsigned)sizeof(D3D10DDI_HRENDERTARGETVIEW);
      if (uavs != NULL)
         bytes += num_uav * (unsigned)sizeof(D3D11DDI_HUNORDEREDACCESSVIEW);
      if (uav_counts != NULL)
         bytes += num_uav * (unsigned)sizeof(UINT);
      return bytes;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE,
         const D3D10DDI_HRENDERTARGETVIEW *rtvs, UINT num_rtv, UINT clear_slots,
         D3D10DDI_HDEPTHSTENCILVIEW dsv,
         const D3D11DDI_HUNORDEREDACCESSVIEW *uavs, const UINT *uav_counts,
         UINT uav_start, UINT num_uav, UINT uav_range_start,
         UINT uav_range_size, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;
      unsigned char *cursor = frame.payload;
      unsigned n;

      args->num_rtv = num_rtv;
      args->clear_slots = clear_slots;
      args->dsv = RecordObject<Access>(pCtx, member, dsv, log_count);
      args->uav_start = uav_start;
      args->num_uav = num_uav;
      args->uav_range_start = uav_range_start;
      args->uav_range_size = uav_range_size;

      n = rtvs != NULL ? num_rtv : 0u;
      D3D10DDI_HRENDERTARGETVIEW *out_rtvs =
         ArrayPayload<D3D10DDI_HRENDERTARGETVIEW>(frame, &args->rtvs, n, &cursor);
      for (unsigned i = 0; i < n; ++i)
         out_rtvs[i] = RecordObject<Access>(pCtx, member, rtvs[i], log_count);

      n = uavs != NULL ? num_uav : 0u;
      D3D11DDI_HUNORDEREDACCESSVIEW *out_uavs =
         ArrayPayload<D3D11DDI_HUNORDEREDACCESSVIEW>(frame, &args->uavs, n,
                                                     &cursor);
      for (unsigned i = 0; i < n; ++i)
         out_uavs[i] = RecordObject<Access>(pCtx, member, uavs[i], log_count);

      n = uav_counts != NULL ? num_uav : 0u;
      UINT *out_counts =
         ArrayPayload<UINT>(frame, &args->uav_counts, n, &cursor);
      for (unsigned i = 0; i < n; ++i)
         out_counts[i] = uav_counts[i];
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *record, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE,
                                  const D3D10DDI_HRENDERTARGETVIEW *, UINT,
                                  UINT, D3D10DDI_HDEPTHSTENCILVIEW,
                                  const D3D11DDI_HUNORDEREDACCESSVIEW *,
                                  const UINT *, UINT, UINT, UINT, UINT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, ArrayAt<D3D10DDI_HRENDERTARGETVIEW>(record, args.rtvs),
               args.num_rtv, args.clear_slots, args.dsv,
               ArrayAt<D3D11DDI_HUNORDEREDACCESSVIEW>(record, args.uavs),
               ArrayAt<UINT>(record, args.uav_counts), args.uav_start,
               args.num_uav, args.uav_range_start, args.uav_range_size);
   }
};

/* 混合状态：状态、按值的四个混合因子与采样掩码。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HBLENDSTATE,
                               const FLOAT *, UINT), Id>
{
   struct Args
   {
      D3D10DDI_HBLENDSTATE state;
      FLOAT blend_factor[4];
      UINT sample_mask;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HBLENDSTATE, const FLOAT *, UINT)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, D3D10DDI_HBLENDSTATE state,
         const FLOAT *blend_factor, UINT sample_mask, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->state = RecordObject<Access>(pCtx, member, state, log_count);
      for (unsigned i = 0; i < 4; ++i)
         args->blend_factor[i] = blend_factor != NULL ? blend_factor[i] : 0.0f;
      args->sample_mask = sample_mask;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, D3D10DDI_HBLENDSTATE,
                                  const FLOAT *, UINT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.state, args.blend_factor, args.sample_mask);
   }
};

/* 深度模板状态与模板参考值。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE,
                               D3D10DDI_HDEPTHSTENCILSTATE, UINT), Id>
{
   struct Args
   {
      D3D10DDI_HDEPTHSTENCILSTATE state;
      UINT stencil_ref;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HDEPTHSTENCILSTATE, UINT)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE,
         D3D10DDI_HDEPTHSTENCILSTATE state, UINT stencil_ref,
         unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->state = RecordObject<Access>(pCtx, member, state, log_count);
      args->stencil_ref = stencil_ref;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE,
                                  D3D10DDI_HDEPTHSTENCILSTATE, UINT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.state, args.stencil_ref);
   }
};

/* 光栅状态。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE,
                               D3D10DDI_HRASTERIZERSTATE), Id>
{
   struct Args
   {
      D3D10DDI_HRASTERIZERSTATE state;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HRASTERIZERSTATE)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE,
         D3D10DDI_HRASTERIZERSTATE state, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->state = RecordObject<Access>(pCtx, member, state, log_count);
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE,
                                  D3D10DDI_HRASTERIZERSTATE);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.state);
   }
};

/* 视口：个数、清除个数与视口数组。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, UINT, UINT,
                               const D3D10_DDI_VIEWPORT *), Id>
{
   struct Args
   {
      UINT count;
      UINT clear_count;
      ArrayRef viewports;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, UINT count, UINT,
                const D3D10_DDI_VIEWPORT *viewports)
   {
      return viewports != NULL ? count * (unsigned)sizeof(D3D10_DDI_VIEWPORT) : 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *,
         const char *, D3D10DDI_HDEVICE, UINT count, UINT clear_count,
         const D3D10_DDI_VIEWPORT *viewports, unsigned *)
   {
      Args *args = (Args *)frame.args;
      unsigned char *cursor = frame.payload;
      unsigned n = viewports != NULL ? count : 0u;
      D3D10_DDI_VIEWPORT *out =
         ArrayPayload<D3D10_DDI_VIEWPORT>(frame, &args->viewports, n, &cursor);

      args->count = count;
      args->clear_count = clear_count;
      for (unsigned i = 0; i < n; ++i)
         out[i] = viewports[i];
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *record, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, UINT, UINT,
                                  const D3D10_DDI_VIEWPORT *);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.count, args.clear_count,
               ArrayAt<D3D10_DDI_VIEWPORT>(record, args.viewports));
   }
};

/* 裁剪矩形：个数、清除个数与矩形数组。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, UINT, UINT,
                               const D3D10_DDI_RECT *), Id>
{
   struct Args
   {
      UINT count;
      UINT clear_count;
      ArrayRef rects;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, UINT count, UINT,
                const D3D10_DDI_RECT *rects)
   {
      return rects != NULL ? count * (unsigned)sizeof(D3D10_DDI_RECT) : 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *,
         const char *, D3D10DDI_HDEVICE, UINT count, UINT clear_count,
         const D3D10_DDI_RECT *rects, unsigned *)
   {
      Args *args = (Args *)frame.args;
      unsigned char *cursor = frame.payload;
      unsigned n = rects != NULL ? count : 0u;
      D3D10_DDI_RECT *out =
         ArrayPayload<D3D10_DDI_RECT>(frame, &args->rects, n, &cursor);

      args->count = count;
      args->clear_count = clear_count;
      for (unsigned i = 0; i < n; ++i)
         out[i] = rects[i];
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *record, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, UINT, UINT,
                                  const D3D10_DDI_RECT *);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.count, args.clear_count,
               ArrayAt<D3D10_DDI_RECT>(record, args.rects));
   }
};

/* 谓词：查询句柄与谓词值。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HQUERY, BOOL), Id>
{
   struct Args
   {
      D3D10DDI_HQUERY query;
      BOOL value;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HQUERY, BOOL)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, D3D10DDI_HQUERY query,
         BOOL value, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->query = RecordObject<Access>(pCtx, member, query, log_count);
      args->value = value;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, D3D10DDI_HQUERY, BOOL);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.query, args.value);
   }
};

/* 文本过滤器的宽与高。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, UINT, UINT), Id>
{
   struct Args
   {
      UINT width;
      UINT height;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, UINT, UINT)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *, const char *,
         D3D10DDI_HDEVICE, UINT width, UINT height, unsigned *)
   {
      Args *args = (Args *)frame.args;

      args->width = width;
      args->height = height;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, UINT, UINT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.width, args.height);
   }
};

/* 计算侧的可读写视图绑定：起始槽、个数、视图数组与等长的初始计数数组。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, UINT, UINT,
                               const D3D11DDI_HUNORDEREDACCESSVIEW *,
                               const UINT *), Id>
{
   struct Args
   {
      UINT start_slot;
      UINT count;
      ArrayRef views;
      ArrayRef counts;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, UINT, UINT count,
                const D3D11DDI_HUNORDEREDACCESSVIEW *views, const UINT *counts)
   {
      unsigned bytes = 0u;

      if (views != NULL)
         bytes += count * (unsigned)sizeof(D3D11DDI_HUNORDEREDACCESSVIEW);
      if (counts != NULL)
         bytes += count * (unsigned)sizeof(UINT);
      return bytes;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, UINT start_slot, UINT count,
         const D3D11DDI_HUNORDEREDACCESSVIEW *views, const UINT *counts,
         unsigned *log_count)
   {
      Args *args = (Args *)frame.args;
      unsigned char *cursor = frame.payload;
      unsigned n;

      args->start_slot = start_slot;
      args->count = count;

      n = views != NULL ? count : 0u;
      D3D11DDI_HUNORDEREDACCESSVIEW *out_views =
         ArrayPayload<D3D11DDI_HUNORDEREDACCESSVIEW>(frame, &args->views, n,
                                                     &cursor);
      for (unsigned i = 0; i < n; ++i)
         out_views[i] = RecordObject<Access>(pCtx, member, views[i], log_count);

      n = counts != NULL ? count : 0u;
      UINT *out_counts = ArrayPayload<UINT>(frame, &args->counts, n, &cursor);
      for (unsigned i = 0; i < n; ++i)
         out_counts[i] = counts[i];
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *record, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, UINT, UINT,
                                  const D3D11DDI_HUNORDEREDACCESSVIEW *,
                                  const UINT *);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.start_slot, args.count,
               ArrayAt<D3D11DDI_HUNORDEREDACCESSVIEW>(record, args.views),
               ArrayAt<UINT>(record, args.counts));
   }
};

/* ---- 绘制、派发与清除 ------------------------------------------------------- */

/* 带索引的绘制：索引个数、起始索引与基顶点。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, UINT, UINT, INT), Id>
{
   struct Args
   {
      UINT index_count;
      UINT start_index;
      INT base_vertex;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, UINT, UINT, INT)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *, const char *,
         D3D10DDI_HDEVICE, UINT index_count, UINT start_index, INT base_vertex,
         unsigned *)
   {
      Args *args = (Args *)frame.args;

      args->index_count = index_count;
      args->start_index = start_index;
      args->base_vertex = base_vertex;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, UINT, UINT, INT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.index_count, args.start_index, args.base_vertex);
   }
};

/* 实例化绘制：顶点个数、实例个数与两个起点。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, UINT, UINT, UINT, UINT), Id>
{
   struct Args
   {
      UINT vertex_count;
      UINT instance_count;
      UINT start_vertex;
      UINT start_instance;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, UINT, UINT, UINT, UINT)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *, const char *,
         D3D10DDI_HDEVICE, UINT vertex_count, UINT instance_count,
         UINT start_vertex, UINT start_instance, unsigned *)
   {
      Args *args = (Args *)frame.args;

      args->vertex_count = vertex_count;
      args->instance_count = instance_count;
      args->start_vertex = start_vertex;
      args->start_instance = start_instance;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, UINT, UINT, UINT, UINT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.vertex_count, args.instance_count,
               args.start_vertex, args.start_instance);
   }
};

/* 实例化带索引的绘制：索引个数、实例个数、起始索引、基顶点与起始实例。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, UINT, UINT, UINT, INT, UINT),
             Id>
{
   struct Args
   {
      UINT index_count;
      UINT instance_count;
      UINT start_index;
      INT base_vertex;
      UINT start_instance;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, UINT, UINT, UINT, INT, UINT)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *, const char *,
         D3D10DDI_HDEVICE, UINT index_count, UINT instance_count,
         UINT start_index, INT base_vertex, UINT start_instance, unsigned *)
   {
      Args *args = (Args *)frame.args;

      args->index_count = index_count;
      args->instance_count = instance_count;
      args->start_index = start_index;
      args->base_vertex = base_vertex;
      args->start_instance = start_instance;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, UINT, UINT, UINT, INT,
                                  UINT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.index_count, args.instance_count,
               args.start_index, args.base_vertex, args.start_instance);
   }
};

/* 不带参数的入口（DrawAuto 与 SetMarker）：参数区只有占位，重放不带参数。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE), Id>
{
   struct Args
   {
      unsigned unused;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &, d3d10umd_dc::DeferredContext *, const char *,
         D3D10DDI_HDEVICE, unsigned *)
   {
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice);
   }
};

/* 间接绘制与间接派发：参数缓冲与参数偏移，缓冲持一份引用。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT), Id>
{
   struct Args
   {
      D3D10DDI_HRESOURCE buffer;
      UINT offset;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE buffer,
         UINT offset, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->buffer = RecordObject<Access>(pCtx, member, buffer, log_count);
      args->offset = offset;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.buffer, args.offset);
   }
};

/* 派发：三个方向的线程组数。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, UINT, UINT, UINT), Id>
{
   struct Args
   {
      UINT x;
      UINT y;
      UINT z;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, UINT, UINT, UINT)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *, const char *,
         D3D10DDI_HDEVICE, UINT x, UINT y, UINT z, unsigned *)
   {
      Args *args = (Args *)frame.args;

      args->x = x;
      args->y = y;
      args->z = z;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, UINT, UINT, UINT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.x, args.y, args.z);
   }
};

/* 清除渲染目标的四个通道值。渲染目标视图持一份引用。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HRENDERTARGETVIEW,
                               FLOAT *),
             Id>
{
   struct Args
   {
      D3D10DDI_HRENDERTARGETVIEW rtv;
      FLOAT color[4];
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HRENDERTARGETVIEW, FLOAT *)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE,
         D3D10DDI_HRENDERTARGETVIEW rtv, FLOAT *color, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->rtv = RecordObject<Access>(pCtx, member, rtv, log_count);
      for (unsigned i = 0; i < 4; ++i)
         args->color[i] = color != NULL ? color[i] : 0.0f;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE,
                                  D3D10DDI_HRENDERTARGETVIEW, FLOAT *);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.rtv, (FLOAT *)args.color);
   }
};

/* 清除深度模板视图：清除标志、深度与模板值。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HDEPTHSTENCILVIEW,
                               UINT, FLOAT, UINT8),
             Id>
{
   struct Args
   {
      D3D10DDI_HDEPTHSTENCILVIEW dsv;
      UINT flags;
      FLOAT depth;
      UINT8 stencil;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HDEPTHSTENCILVIEW, UINT, FLOAT,
                UINT8)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE,
         D3D10DDI_HDEPTHSTENCILVIEW dsv, UINT flags, FLOAT depth,
         UINT8 stencil, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->dsv = RecordObject<Access>(pCtx, member, dsv, log_count);
      args->flags = flags;
      args->depth = depth;
      args->stencil = stencil;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE,
                                  D3D10DDI_HDEPTHSTENCILVIEW, UINT, FLOAT,
                                  UINT8);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.dsv, args.flags, args.depth, args.stencil);
   }
};

/* 清除可读写视图的四个整数值。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D11DDI_HUNORDEREDACCESSVIEW,
                               const UINT *),
             Id>
{
   struct Args
   {
      D3D11DDI_HUNORDEREDACCESSVIEW uav;
      UINT values[4];
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D11DDI_HUNORDEREDACCESSVIEW, const UINT *)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE,
         D3D11DDI_HUNORDEREDACCESSVIEW uav, const UINT *values,
         unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->uav = RecordObject<Access>(pCtx, member, uav, log_count);
      for (unsigned i = 0; i < 4; ++i)
         args->values[i] = values != NULL ? values[i] : 0u;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE,
                                  D3D11DDI_HUNORDEREDACCESSVIEW,
                                  const UINT *);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.uav, args.values);
   }
};

/* 清除可读写视图的四个浮点值。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D11DDI_HUNORDEREDACCESSVIEW,
                               const FLOAT *),
             Id>
{
   struct Args
   {
      D3D11DDI_HUNORDEREDACCESSVIEW uav;
      FLOAT values[4];
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D11DDI_HUNORDEREDACCESSVIEW, const FLOAT *)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE,
         D3D11DDI_HUNORDEREDACCESSVIEW uav, const FLOAT *values,
         unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->uav = RecordObject<Access>(pCtx, member, uav, log_count);
      for (unsigned i = 0; i < 4; ++i)
         args->values[i] = values != NULL ? values[i] : 0.0f;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE,
                                  D3D11DDI_HUNORDEREDACCESSVIEW,
                                  const FLOAT *);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.uav, args.values);
   }
};

/* 清除一个视图的若干矩形：视图按句柄类型换算，矩形数组整体拷入。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D11DDI_HANDLETYPE, VOID *,
                               const FLOAT *, const D3D10_DDI_RECT *, UINT),
             Id>
{
   struct Args
   {
      unsigned view_type;
      void *view;
      FLOAT color[4];
      ArrayRef rects;
      UINT num_rects;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D11DDI_HANDLETYPE, VOID *, const FLOAT *,
                const D3D10_DDI_RECT *rects, UINT num_rects)
   {
      return rects != NULL ? num_rects * (unsigned)sizeof(D3D10_DDI_RECT) : 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, D3D11DDI_HANDLETYPE view_type,
         VOID *view, const FLOAT *color, const D3D10_DDI_RECT *rects,
         UINT num_rects, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;
      unsigned char *cursor = frame.payload;
      unsigned n = rects != NULL ? num_rects : 0u;
      D3D10_DDI_RECT *out =
         ArrayPayload<D3D10_DDI_RECT>(frame, &args->rects, n, &cursor);

      args->view_type = (unsigned)view_type;
      args->view = RecordTypedHandle<Access>(pCtx, member, (unsigned)view_type,
                                             view, log_count);
      args->num_rects = num_rects;
      for (unsigned i = 0; i < 4; ++i)
         args->color[i] = color != NULL ? color[i] : 0.0f;
      for (unsigned i = 0; i < n; ++i)
         out[i] = rects[i];
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *record, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, D3D11DDI_HANDLETYPE,
                                  VOID *, const FLOAT *, const D3D10_DDI_RECT *,
                                  UINT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, (D3D11DDI_HANDLETYPE)args.view_type, args.view,
               args.color, ArrayAt<D3D10_DDI_RECT>(record, args.rects),
               args.num_rects);
   }
};



/* ---- 拷贝、更新、查询与平铺 -------------------------------------------------- */

/* 整资源拷贝：目标与源各持一份引用。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE,
                               D3D10DDI_HRESOURCE),
             Id>
{
   struct Args
   {
      D3D10DDI_HRESOURCE dst;
      D3D10DDI_HRESOURCE src;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, D3D10DDI_HRESOURCE)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE dst,
         D3D10DDI_HRESOURCE src, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->dst = RecordObject<Access>(pCtx, member, dst, log_count);
      args->src = RecordObject<Access>(pCtx, member, src, log_count);
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE,
                                  D3D10DDI_HRESOURCE);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.dst, args.src);
   }
};

/* 区域拷贝：目标子资源与起点、源子资源与源框、拷贝标志。源框是可空的单个结构，
 * 录制时整体拷入参数区。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT, UINT,
                               UINT, UINT, D3D10DDI_HRESOURCE, UINT,
                               const D3D10_DDI_BOX *, UINT),
             Id>
{
   struct Args
   {
      D3D10DDI_HRESOURCE dst;
      UINT dst_subresource;
      UINT dst_x;
      UINT dst_y;
      UINT dst_z;
      D3D10DDI_HRESOURCE src;
      UINT src_subresource;
      D3D10_DDI_BOX src_box;
      BOOL has_src_box;
      UINT copy_flags;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT, UINT, UINT, UINT,
                D3D10DDI_HRESOURCE, UINT, const D3D10_DDI_BOX *, UINT)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE dst,
         UINT dst_subresource, UINT dst_x, UINT dst_y, UINT dst_z,
         D3D10DDI_HRESOURCE src, UINT src_subresource,
         const D3D10_DDI_BOX *src_box, UINT copy_flags, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->dst = RecordObject<Access>(pCtx, member, dst, log_count);
      args->dst_subresource = dst_subresource;
      args->dst_x = dst_x;
      args->dst_y = dst_y;
      args->dst_z = dst_z;
      args->src = RecordObject<Access>(pCtx, member, src, log_count);
      args->src_subresource = src_subresource;
      args->copy_flags = copy_flags;
      args->has_src_box = src_box != NULL ? TRUE : FALSE;
      if (src_box != NULL)
         args->src_box = *src_box;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT,
                                  UINT, UINT, UINT, D3D10DDI_HRESOURCE, UINT,
                                  const D3D10_DDI_BOX *, UINT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.dst, args.dst_subresource, args.dst_x, args.dst_y,
               args.dst_z, args.src, args.src_subresource,
               args.has_src_box ? &args.src_box : NULL, args.copy_flags);
   }
};

/* 解析子资源：目标与源、两个子资源号与格式。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT,
                               D3D10DDI_HRESOURCE, UINT, DXGI_FORMAT),
             Id>
{
   struct Args
   {
      D3D10DDI_HRESOURCE dst;
      UINT dst_subresource;
      D3D10DDI_HRESOURCE src;
      UINT src_subresource;
      DXGI_FORMAT format;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT, D3D10DDI_HRESOURCE,
                UINT, DXGI_FORMAT)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE dst,
         UINT dst_subresource, D3D10DDI_HRESOURCE src, UINT src_subresource,
         DXGI_FORMAT format, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->dst = RecordObject<Access>(pCtx, member, dst, log_count);
      args->dst_subresource = dst_subresource;
      args->src = RecordObject<Access>(pCtx, member, src, log_count);
      args->src_subresource = src_subresource;
      args->format = format;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT,
                                  D3D10DDI_HRESOURCE, UINT, DXGI_FORMAT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.dst, args.dst_subresource, args.src,
               args.src_subresource, args.format);
   }
};

/* 把可读写视图的计数拷进缓冲：缓冲持引用，视图按可读写视图的规则持引用。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT,
                               D3D11DDI_HUNORDEREDACCESSVIEW),
             Id>
{
   struct Args
   {
      D3D10DDI_HRESOURCE buffer;
      UINT offset;
      D3D11DDI_HUNORDEREDACCESSVIEW view;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT,
                D3D11DDI_HUNORDEREDACCESSVIEW)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE buffer,
         UINT offset, D3D11DDI_HUNORDEREDACCESSVIEW view, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->buffer = RecordObject<Access>(pCtx, member, buffer, log_count);
      args->offset = offset;
      args->view = RecordObject<Access>(pCtx, member, view, log_count);
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT,
                                  D3D11DDI_HUNORDEREDACCESSVIEW);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.buffer, args.offset, args.view);
   }
};

/* 系统内存上传：目标子资源、目的框与源数据。源数据的跨度要按资源的格式与子资源
 * 尺寸算（Access::SourceBytes，见 PayloadBytesFor 的定长重载），深拷贝的长度取
 * frame.payload_bytes；重放时把这段拷贝交给立即上下文。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT,
                               const D3D10_DDI_BOX *, const VOID *, UINT, UINT,
                               UINT),
             Id>
{
   struct Args
   {
      D3D10DDI_HRESOURCE dst;
      UINT subresource;
      D3D10_DDI_BOX dst_box;
      BOOL has_dst_box;
      ArrayRef source;
      UINT row_pitch;
      UINT depth_pitch;
      UINT copy_flags;
   };

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE dst,
         UINT subresource, const D3D10_DDI_BOX *dst_box, const VOID *source,
         UINT row_pitch, UINT depth_pitch, UINT copy_flags, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;
      unsigned char *cursor = frame.payload;
      unsigned bytes = frame.payload_bytes;
      unsigned char *out =
         ArrayPayload<unsigned char>(frame, &args->source, bytes, &cursor);

      args->dst = RecordObject<Access>(pCtx, member, dst, log_count);
      args->subresource = subresource;
      args->has_dst_box = dst_box != NULL ? TRUE : FALSE;
      if (dst_box != NULL)
         args->dst_box = *dst_box;
      args->row_pitch = row_pitch;
      args->depth_pitch = depth_pitch;
      args->copy_flags = copy_flags;
      if (bytes != 0 && source != NULL)
         memcpy(out, source, bytes);
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *record, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT,
                                  const D3D10_DDI_BOX *, const VOID *, UINT,
                                  UINT, UINT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.dst, args.subresource,
               args.has_dst_box ? &args.dst_box : NULL,
               ArrayAt<unsigned char>(record, args.source), args.row_pitch,
               args.depth_pitch, args.copy_flags);
   }
};

/* 生成 mip：着色器资源视图持一份引用（作为视图）。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE,
                               D3D10DDI_HSHADERRESOURCEVIEW), Id>
{
   struct Args
   {
      D3D10DDI_HSHADERRESOURCEVIEW view;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HSHADERRESOURCEVIEW)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE,
         D3D10DDI_HSHADERRESOURCEVIEW view, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->view = RecordObject<Access>(pCtx, member, view, log_count);
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE,
                                  D3D10DDI_HSHADERRESOURCEVIEW);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.view);
   }
};

/* 丢弃一个资源或视图的若干矩形：句柄按类型换算，矩形数组整体拷入。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D11DDI_HANDLETYPE, VOID *,
                               const D3D10_DDI_RECT *, UINT),
             Id>
{
   struct Args
   {
      unsigned handle_type;
      void *object;
      ArrayRef rects;
      UINT num_rects;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D11DDI_HANDLETYPE, VOID *,
                const D3D10_DDI_RECT *rects, UINT num_rects)
   {
      return rects != NULL ? num_rects * (unsigned)sizeof(D3D10_DDI_RECT) : 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE,
         D3D11DDI_HANDLETYPE handle_type, VOID *object,
         const D3D10_DDI_RECT *rects, UINT num_rects, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;
      unsigned char *cursor = frame.payload;
      unsigned n = rects != NULL ? num_rects : 0u;
      D3D10_DDI_RECT *out =
         ArrayPayload<D3D10_DDI_RECT>(frame, &args->rects, n, &cursor);

      args->handle_type = (unsigned)handle_type;
      args->object = RecordTypedHandle<Access>(pCtx, member,
                                               (unsigned)handle_type, object,
                                               log_count);
      args->num_rects = num_rects;
      for (unsigned i = 0; i < n; ++i)
         out[i] = rects[i];
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *record, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, D3D11DDI_HANDLETYPE,
                                  VOID *, const D3D10_DDI_RECT *, UINT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, (D3D11DDI_HANDLETYPE)args.handle_type, args.object,
               ArrayAt<D3D10_DDI_RECT>(record, args.rects), args.num_rects);
   }
};

/* 查询的开始与结束：查询对象不加引用，存活由运行时的 API 引用保证。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HQUERY), Id>
{
   struct Args
   {
      D3D10DDI_HQUERY query;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HQUERY)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, D3D10DDI_HQUERY query,
         unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->query = RecordObject<Access>(pCtx, member, query, log_count);
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, D3D10DDI_HQUERY);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.query);
   }
};

/* 读写危险提示：着色器资源视图与它的资源，两者都按资源与视图的规则持引用。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE,
                               D3D10DDI_HSHADERRESOURCEVIEW,
                               D3D10DDI_HRESOURCE),
             Id>
{
   struct Args
   {
      D3D10DDI_HSHADERRESOURCEVIEW view;
      D3D10DDI_HRESOURCE resource;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HSHADERRESOURCEVIEW,
                D3D10DDI_HRESOURCE)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE,
         D3D10DDI_HSHADERRESOURCEVIEW view, D3D10DDI_HRESOURCE resource,
         unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->view = RecordObject<Access>(pCtx, member, view, log_count);
      args->resource = RecordObject<Access>(pCtx, member, resource, log_count);
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE,
                                  D3D10DDI_HSHADERRESOURCEVIEW,
                                  D3D10DDI_HRESOURCE);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.view, args.resource);
   }
};

/* 资源的读写危险提示。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE), Id>
{
   struct Args
   {
      D3D10DDI_HRESOURCE resource;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE resource,
         unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->resource = RecordObject<Access>(pCtx, member, resource, log_count);
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.resource);
   }
};

/* ---- 平铺与标记 ------------------------------------------------------------- */

/* 平铺的源数据按 64 KiB 的块紧密排列：一块的字节数取功能规格 5.9.2 的块大小，
 * 与 TileLayout.h 的 TILE_BYTES 同值。UpdateTiles 的源数据长度按块数乘它算。 */
static const unsigned long long TILE_SOURCE_BYTES = 65536ull;

/* 更新平铺映射：区域起始坐标与区域大小两个数组，以及三个按范围数组（范围标志、
 * 平铺池起点与范围块数），外加平铺资源与平铺池两个句柄。数组整体拷入。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT,
                               const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *,
                               const D3DWDDM1_3DDI_TILE_REGION_SIZE *,
                               D3D10DDI_HRESOURCE, UINT, const UINT *,
                               const UINT *, const UINT *, UINT),
             Id>
{
   struct Args
   {
      D3D10DDI_HRESOURCE tiled;
      UINT num_regions;
      ArrayRef coords;
      ArrayRef sizes;
      D3D10DDI_HRESOURCE pool;
      UINT num_ranges;
      ArrayRef range_flags;
      ArrayRef pool_offsets;
      ArrayRef range_tile_counts;
      UINT flags;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT num_regions,
                const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *coords,
                const D3DWDDM1_3DDI_TILE_REGION_SIZE *sizes,
                D3D10DDI_HRESOURCE, UINT num_ranges, const UINT *range_flags,
                const UINT *pool_offsets, const UINT *range_tile_counts, UINT)
   {
      unsigned bytes = 0u;

      if (coords != NULL)
         bytes += num_regions *
                  (unsigned)sizeof(D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE);
      if (sizes != NULL)
         bytes += num_regions *
                  (unsigned)sizeof(D3DWDDM1_3DDI_TILE_REGION_SIZE);
      if (range_flags != NULL)
         bytes += num_ranges * (unsigned)sizeof(UINT);
      if (pool_offsets != NULL)
         bytes += num_ranges * (unsigned)sizeof(UINT);
      if (range_tile_counts != NULL)
         bytes += num_ranges * (unsigned)sizeof(UINT);
      return bytes;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE tiled,
         UINT num_regions,
         const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *coords,
         const D3DWDDM1_3DDI_TILE_REGION_SIZE *sizes, D3D10DDI_HRESOURCE pool,
         UINT num_ranges, const UINT *range_flags, const UINT *pool_offsets,
         const UINT *range_tile_counts, UINT flags, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;
      unsigned char *cursor = frame.payload;
      unsigned n;

      args->tiled = RecordObject<Access>(pCtx, member, tiled, log_count);
      args->num_regions = num_regions;
      args->pool = RecordObject<Access>(pCtx, member, pool, log_count);
      args->num_ranges = num_ranges;
      args->flags = flags;

      n = coords != NULL ? num_regions : 0u;
      D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *out_coords =
         ArrayPayload<D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE>(
            frame, &args->coords, n, &cursor);
      for (unsigned i = 0; i < n; ++i)
         out_coords[i] = coords[i];

      n = sizes != NULL ? num_regions : 0u;
      D3DWDDM1_3DDI_TILE_REGION_SIZE *out_sizes =
         ArrayPayload<D3DWDDM1_3DDI_TILE_REGION_SIZE>(frame, &args->sizes, n,
                                                      &cursor);
      for (unsigned i = 0; i < n; ++i)
         out_sizes[i] = sizes[i];

      n = range_flags != NULL ? num_ranges : 0u;
      UINT *out_flags =
         ArrayPayload<UINT>(frame, &args->range_flags, n, &cursor);
      for (unsigned i = 0; i < n; ++i)
         out_flags[i] = range_flags[i];

      n = pool_offsets != NULL ? num_ranges : 0u;
      UINT *out_offsets =
         ArrayPayload<UINT>(frame, &args->pool_offsets, n, &cursor);
      for (unsigned i = 0; i < n; ++i)
         out_offsets[i] = pool_offsets[i];

      n = range_tile_counts != NULL ? num_ranges : 0u;
      UINT *out_counts =
         ArrayPayload<UINT>(frame, &args->range_tile_counts, n, &cursor);
      for (unsigned i = 0; i < n; ++i)
         out_counts[i] = range_tile_counts[i];
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *record, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT,
                                  const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *,
                                  const D3DWDDM1_3DDI_TILE_REGION_SIZE *,
                                  D3D10DDI_HRESOURCE, UINT, const UINT *,
                                  const UINT *, const UINT *, UINT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.tiled, args.num_regions,
               ArrayAt<D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE>(record,
                                                               args.coords),
               ArrayAt<D3DWDDM1_3DDI_TILE_REGION_SIZE>(record, args.sizes),
               args.pool, args.num_ranges,
               ArrayAt<UINT>(record, args.range_flags),
               ArrayAt<UINT>(record, args.pool_offsets),
               ArrayAt<UINT>(record, args.range_tile_counts), args.flags);
   }
};

/* 拷贝平铺映射：目标与源各带一个起始坐标，加区域大小；三个结构都是可空的单值，
 * 录制时整体拷入参数区。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE,
                               const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *,
                               D3D10DDI_HRESOURCE,
                               const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *,
                               const D3DWDDM1_3DDI_TILE_REGION_SIZE *, UINT),
             Id>
{
   struct Args
   {
      D3D10DDI_HRESOURCE dst;
      D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE dst_coord;
      BOOL has_dst_coord;
      D3D10DDI_HRESOURCE src;
      D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE src_coord;
      BOOL has_src_coord;
      D3DWDDM1_3DDI_TILE_REGION_SIZE size;
      BOOL has_size;
      UINT flags;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE,
                const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *, D3D10DDI_HRESOURCE,
                const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *,
                const D3DWDDM1_3DDI_TILE_REGION_SIZE *, UINT)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE dst,
         const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *dst_coord,
         D3D10DDI_HRESOURCE src,
         const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *src_coord,
         const D3DWDDM1_3DDI_TILE_REGION_SIZE *size, UINT flags,
         unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->dst = RecordObject<Access>(pCtx, member, dst, log_count);
      args->has_dst_coord = dst_coord != NULL ? TRUE : FALSE;
      if (dst_coord != NULL)
         args->dst_coord = *dst_coord;
      args->src = RecordObject<Access>(pCtx, member, src, log_count);
      args->has_src_coord = src_coord != NULL ? TRUE : FALSE;
      if (src_coord != NULL)
         args->src_coord = *src_coord;
      args->has_size = size != NULL ? TRUE : FALSE;
      if (size != NULL)
         args->size = *size;
      args->flags = flags;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(
         D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE,
         const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *, D3D10DDI_HRESOURCE,
         const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *,
         const D3DWDDM1_3DDI_TILE_REGION_SIZE *, UINT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.dst,
               args.has_dst_coord ? &args.dst_coord : NULL, args.src,
               args.has_src_coord ? &args.src_coord : NULL,
               args.has_size ? &args.size : NULL, args.flags);
   }
};

/* 平铺资源与线性缓冲之间的块拷贝：区域起始坐标与大小、缓冲与起始偏移。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE,
                               const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *,
                               const D3DWDDM1_3DDI_TILE_REGION_SIZE *,
                               D3D10DDI_HRESOURCE, UINT64, UINT),
             Id>
{
   struct Args
   {
      D3D10DDI_HRESOURCE tiled;
      D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE coord;
      BOOL has_coord;
      D3DWDDM1_3DDI_TILE_REGION_SIZE size;
      BOOL has_size;
      D3D10DDI_HRESOURCE buffer;
      UINT64 buffer_start_offset;
      UINT flags;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE,
                const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *,
                const D3DWDDM1_3DDI_TILE_REGION_SIZE *, D3D10DDI_HRESOURCE,
                UINT64, UINT)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE tiled,
         const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *coord,
         const D3DWDDM1_3DDI_TILE_REGION_SIZE *size, D3D10DDI_HRESOURCE buffer,
         UINT64 buffer_start_offset, UINT flags, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->tiled = RecordObject<Access>(pCtx, member, tiled, log_count);
      args->has_coord = coord != NULL ? TRUE : FALSE;
      if (coord != NULL)
         args->coord = *coord;
      args->has_size = size != NULL ? TRUE : FALSE;
      if (size != NULL)
         args->size = *size;
      args->buffer = RecordObject<Access>(pCtx, member, buffer, log_count);
      args->buffer_start_offset = buffer_start_offset;
      args->flags = flags;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(
         D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE,
         const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *,
         const D3DWDDM1_3DDI_TILE_REGION_SIZE *, D3D10DDI_HRESOURCE, UINT64,
         UINT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.tiled, args.has_coord ? &args.coord : NULL,
               args.has_size ? &args.size : NULL, args.buffer,
               args.buffer_start_offset, args.flags);
   }
};

/* 应用内存到平铺资源的块拷贝：区域起始坐标与大小，源数据按 NumTiles 个 64 KiB
 * 块紧密排列（NumTiles 为 0 时源指针为空）。整段源数据拷入录制流。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE,
                               const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *,
                               const D3DWDDM1_3DDI_TILE_REGION_SIZE *,
                               const VOID *, UINT),
             Id>
{
   struct Args
   {
      D3D10DDI_HRESOURCE tiled;
      D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE coord;
      BOOL has_coord;
      D3DWDDM1_3DDI_TILE_REGION_SIZE size;
      BOOL has_size;
      ArrayRef source;
      UINT flags;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE,
                const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *,
                const D3DWDDM1_3DDI_TILE_REGION_SIZE *size, const VOID *, UINT)
   {
      unsigned long long bytes;

      if (size == NULL)
         return 0u;
      bytes = (unsigned long long)size->NumTiles * TILE_SOURCE_BYTES;
      /* 记录长度是 unsigned：超过 4 GiB 的源数据这一条录不了（显存装得下的资源
         远小于这个界）。Write 里按 0 录并写一行原因。 */
      return bytes > 0xFFFFFFFFull ? 0u : (unsigned)bytes;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE tiled,
         const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *coord,
         const D3DWDDM1_3DDI_TILE_REGION_SIZE *size, const VOID *source,
         UINT flags, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;
      unsigned char *cursor = frame.payload;
      unsigned bytes = frame.payload_bytes;
      unsigned char *out =
         ArrayPayload<unsigned char>(frame, &args->source, bytes, &cursor);

      args->tiled = RecordObject<Access>(pCtx, member, tiled, log_count);
      args->has_coord = coord != NULL ? TRUE : FALSE;
      if (coord != NULL)
         args->coord = *coord;
      args->has_size = size != NULL ? TRUE : FALSE;
      if (size != NULL)
         args->size = *size;
      args->flags = flags;
      if (size != NULL && size->NumTiles != 0 &&
          (unsigned long long)size->NumTiles * TILE_SOURCE_BYTES >
             0xFFFFFFFFull) {
         char why[176];
         snprintf(why, sizeof why,
                  "member=%s tiles=%u bytes=%llu: the source tile data does not "
                  "fit a record (limit 4 GiB); the list can not be replayed "
                  "correctly", member, size->NumTiles,
                  (unsigned long long)size->NumTiles * TILE_SOURCE_BYTES);
         Access::Log(pCtx, member, why, log_count);
      } else if (bytes != 0 && source != NULL) {
         memcpy(out, source, bytes);
      }
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *record, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(
         D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE,
         const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *,
         const D3DWDDM1_3DDI_TILE_REGION_SIZE *, const VOID *, UINT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.tiled, args.has_coord ? &args.coord : NULL,
               args.has_size ? &args.size : NULL,
               ArrayAt<unsigned char>(record, args.source), args.flags);
   }
};

/* 平铺资源屏障：两个句柄各带一个类型，按类型换算（资源或视图），空句柄直接放行。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D11DDI_HANDLETYPE, VOID *,
                               D3D11DDI_HANDLETYPE, VOID *),
             Id>
{
   struct Args
   {
      unsigned before_type;
      void *before;
      unsigned after_type;
      void *after;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D11DDI_HANDLETYPE, VOID *,
                D3D11DDI_HANDLETYPE, VOID *)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE,
         D3D11DDI_HANDLETYPE before_type, VOID *before,
         D3D11DDI_HANDLETYPE after_type, VOID *after, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->before_type = (unsigned)before_type;
      args->before = RecordTypedHandle<Access>(pCtx, member,
                                               (unsigned)before_type, before,
                                               log_count);
      args->after_type = (unsigned)after_type;
      args->after = RecordTypedHandle<Access>(pCtx, member,
                                              (unsigned)after_type, after,
                                              log_count);
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, D3D11DDI_HANDLETYPE,
                                  VOID *, D3D11DDI_HANDLETYPE, VOID *);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, (D3D11DDI_HANDLETYPE)args.before_type, args.before,
               (D3D11DDI_HANDLETYPE)args.after_type, args.after);
   }
};

/* 改变平铺池的大小：池持一份引用。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT64),
             Id>
{
   struct Args
   {
      D3D10DDI_HRESOURCE pool;
      UINT64 new_size;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT64)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *pCtx,
         const char *member, D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE pool,
         UINT64 new_size, unsigned *log_count)
   {
      Args *args = (Args *)frame.args;

      args->pool = RecordObject<Access>(pCtx, member, pool, log_count);
      args->new_size = new_size;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE,
                                  UINT64);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, args.pool, args.new_size);
   }
};

/* 标记模式的切换：标记类型与标志。 */
template <unsigned Id>
struct Shape<void (APIENTRY *)(D3D10DDI_HDEVICE, D3DWDDM1_3DDI_MARKER_TYPE,
                               UINT),
             Id>
{
   struct Args
   {
      unsigned marker_type;
      UINT flags;
   };

   static unsigned
   PayloadBytes(D3D10DDI_HDEVICE, D3DWDDM1_3DDI_MARKER_TYPE, UINT)
   {
      return 0u;
   }

   template <class Access>
   static void
   Write(RecordFrame &frame, d3d10umd_dc::DeferredContext *, const char *,
         D3D10DDI_HDEVICE, D3DWDDM1_3DDI_MARKER_TYPE marker_type, UINT flags,
         unsigned *)
   {
      Args *args = (Args *)frame.args;

      args->marker_type = (unsigned)marker_type;
      args->flags = flags;
   }

   static void
   Replay(void *inner, D3D10DDI_HDEVICE hDevice, unsigned offset,
          const unsigned char *, const Args &args)
   {
      typedef void (APIENTRY *Pfn)(D3D10DDI_HDEVICE,
                                  D3DWDDM1_3DDI_MARKER_TYPE, UINT);
      Pfn entry = EntryAt<Pfn>(inner, offset);

      if (entry != NULL)
         entry(hDevice, (D3DWDDM1_3DDI_MARKER_TYPE)args.marker_type,
               args.flags);
   }
};

/* ---- 上下文私有区里的录制流 -------------------------------------------------- */

/* 录制流相对 DeferredContext 对象的偏移（对齐到流的对齐）。 */
constexpr size_t
StreamOffset()
{
   return (size_t)AlignUp((unsigned long long)sizeof(d3d10umd_dc::DeferredContext),
                          (unsigned)alignof(RecordStream));
}

/* 延迟上下文私有区的字节数：对象加录制流。 */
constexpr size_t
DeferredContextBytes()
{
   return StreamOffset() + sizeof(RecordStream);
}

/* 取一个延迟上下文的录制流。 */
inline RecordStream *
StreamOf(d3d10umd_dc::DeferredContext *pCtx)
{
   return (RecordStream *)((unsigned char *)pCtx + StreamOffset());
}

/* ---- 表的接入 --------------------------------------------------------------- */

/* 本层已实现的录制入口（状态设置一类）。改这里同时改单测里核对的项数与清单。 */
#define D3D10UMD_RECORD_ENTRIES(X)                                                 \
   X(pfnVsSetConstantBuffers)                                                  \
   X(pfnPsSetShaderResources)                                                  \
   X(pfnPsSetShader)                                                           \
   X(pfnPsSetSamplers)                                                         \
   X(pfnVsSetShader)                                                           \
   X(pfnPsSetConstantBuffers)                                                  \
   X(pfnIaSetInputLayout)                                                      \
   X(pfnIaSetVertexBuffers)                                                    \
   X(pfnIaSetIndexBuffer)                                                      \
   X(pfnGsSetConstantBuffers)                                                  \
   X(pfnGsSetShader)                                                           \
   X(pfnIaSetTopology)                                                         \
   X(pfnVsSetShaderResources)                                                  \
   X(pfnVsSetSamplers)                                                         \
   X(pfnGsSetShaderResources)                                                  \
   X(pfnGsSetSamplers)                                                         \
   X(pfnSetRenderTargets)                                                      \
   X(pfnSetBlendState)                                                         \
   X(pfnSetDepthStencilState)                                                  \
   X(pfnSetRasterizerState)                                                    \
   X(pfnSoSetTargets)                                                          \
   X(pfnSetViewports)                                                          \
   X(pfnSetScissorRects)                                                       \
   X(pfnSetPredication)                                                        \
   X(pfnSetTextFilterSize)                                                     \
   X(pfnHsSetShaderResources)                                                  \
   X(pfnHsSetShader)                                                           \
   X(pfnHsSetSamplers)                                                         \
   X(pfnHsSetConstantBuffers)                                                  \
   X(pfnDsSetShaderResources)                                                  \
   X(pfnDsSetShader)                                                           \
   X(pfnDsSetSamplers)                                                         \
   X(pfnDsSetConstantBuffers)                                                  \
   X(pfnPsSetShaderWithIfaces)                                                 \
   X(pfnVsSetShaderWithIfaces)                                                 \
   X(pfnGsSetShaderWithIfaces)                                                 \
   X(pfnHsSetShaderWithIfaces)                                                 \
   X(pfnDsSetShaderWithIfaces)                                                 \
   X(pfnCsSetShaderWithIfaces)                                                 \
   X(pfnCsSetShader)                                                           \
   X(pfnCsSetShaderResources)                                                  \
   X(pfnCsSetSamplers)                                                         \
   X(pfnCsSetConstantBuffers)                                                  \
   X(pfnCsSetUnorderedAccessViews) \
   /* 绘制与派发：不带参数、带索引、实例化、间接绘制与派发。 */ \
   X(pfnDraw) \
   X(pfnDrawIndexed) \
   X(pfnDrawInstanced) \
   X(pfnDrawIndexedInstanced) \
   X(pfnDrawAuto) \
   X(pfnDrawInstancedIndirect) \
   X(pfnDrawIndexedInstancedIndirect) \
   X(pfnDispatch) \
   X(pfnDispatchIndirect) \
   /* 清除：渲染目标、深度模板、可读写视图与任意视图的矩形清除。 */ \
   X(pfnClearRenderTargetView) \
   X(pfnClearDepthStencilView) \
   X(pfnClearUnorderedAccessViewUint) \
   X(pfnClearUnorderedAccessViewFloat) \
   X(pfnClearView) \
   /* 拷贝与更新：整资源与区域拷贝、转换、解析、计数拷贝、系统内存上传、
      生成 mip 与丢弃。 */ \
   X(pfnResourceCopy) \
   X(pfnResourceCopyRegion) \
   X(pfnResourceConvert) \
   X(pfnResourceConvertRegion) \
   X(pfnResourceResolveSubresource) \
   X(pfnCopyStructureCount) \
   X(pfnResourceUpdateSubresourceUP) \
   X(pfnDefaultConstantBufferUpdateSubresourceUP) \
   X(pfnGenMips) \
   X(pfnDiscard) \
   /* 查询的开始与结束，以及两类读写危险提示。 */ \
   X(pfnQueryBegin) \
   X(pfnQueryEnd) \
   X(pfnShaderResourceViewReadAfterWriteHazard) \
   X(pfnResourceReadAfterWriteHazard) \
   /* 平铺映射的更新与拷贝、块拷贝、块上传、屏障与池大小，以及标记。 */ \
   X(pfnUpdateTileMappings) \
   X(pfnCopyTileMappings) \
   X(pfnCopyTiles) \
   X(pfnUpdateTiles) \
   X(pfnTiledResourceBarrier) \
   X(pfnResizeTilePool) \
   X(pfnSetMarker) \
   X(pfnSetMarkerMode)

/* 录制入口的静态函数与其函数指针值。按成员声明类型推导签名；成员类型必须与生成的
 * 2.6 表一致（各版接口的表里同名成员的 PFN 类型相同，不一致时安装处报错）。 */
template <class Access, class Pfn, unsigned Id>
struct RecordSlot;

template <class Access, unsigned Id, class R, class... A>
struct RecordSlot<Access, R (APIENTRY *)(A...), Id> : Shape<R (APIENTRY *)(A...), Id>
{
   typedef Shape<R (APIENTRY *)(A...), Id> Base;

   static R APIENTRY
   Call(A... args)
   {
      static unsigned log_count;
      d3d10umd_dc::DeferredContext *pCtx =
         Access::FromHandle(d3d10umd_dc::FirstArg(args...));
      const char *member = RecordMemberName(Id);

      if (pCtx == NULL) {
         Access::Log(NULL, member, "hDevice has no deferred context", &log_count);
         return ReturnDefault<R>();
      }
      if (pCtx->state != d3d10umd_thread::DC_STATE_RECORDING) {
         char why[176];
         snprintf(why, sizeof why,
                  "member=%s state=%s: only a recording deferred context records",
                  member, d3d10umd_thread::DcStateName(pCtx->state));
         Access::Log(pCtx, member, why, &log_count);
         return ReturnDefault<R>();
      }

      const unsigned payload_bytes =
         PayloadBytesFor<Base, Access>(pCtx, member, &log_count, args...);
      RecordFrame frame = BeginRecord<Access, typename Base::Args>(
         StreamOf(pCtx), pCtx, member, Id, payload_bytes, &log_count);

      if (frame.ok)
         Base::template Write<Access>(frame, pCtx, member, args..., &log_count);
      return ReturnDefault<R>();
   }

   static constexpr R (APIENTRY *Value)(A...) = &Call;
};

/* 把本层实现的录制入口接进延迟上下文的表（覆盖 FillContextTable 填的占位）。较短
 * 的表里没有的成员跳过；成员声明类型与生成的 2.6 表不一致时编译期报错。 */
template <class Access, class Funcs>
inline void
FillRecordTable(Funcs *pTable)
{
   if (pTable == NULL)
      return;

#define D3D10UMD_REC_FILL(Name)                                                \
   if constexpr (d3d10umd_dc::Has_##Name<Funcs>::value) {                      \
      typedef typename d3d10umd_dc::MemberPfn<                                 \
         decltype(&Funcs::Name)>::type Pfn;                                    \
      static_assert(std::is_same<                                              \
                       Pfn, typename d3d10umd_dc::MemberPfn<                   \
                              decltype(&D3DWDDM2_6DDI_DEVICEFUNCS::Name)>::   \
                              type>::value,                                    \
                    "member type differs from the generated 2.6 table");       \
      pTable->Name = RecordSlot<Access, Pfn, ID_##Name>::Value;                \
   }
   D3D10UMD_RECORD_ENTRIES(D3D10UMD_REC_FILL)
#undef D3D10UMD_REC_FILL
}

/* ---- 延迟上下文上的 Map 与 Unmap --------------------------------------------- */

/* 切片记录的参数区是一个空结构：它的 sizeof 为 1，BeginRecord 算出载荷从记录起点
 * 偏移 16 开始，所以切片起点 16 字节对齐。 */
struct MapSliceArgs
{
};

/* Unmap 的写回记录：立即上下文的资源句柄与子资源号、这次映射的几何，以及切片快照
 * （ArrayRef 的 count 是字节数，offset 相对记录起点）。重放时只按这些字段在立即
 * 上下文上做一次 WRITE_DISCARD 的 Map 与整段拷贝。 */
struct MapWritebackArgs
{
   D3D10DDI_HRESOURCE resource;
   UINT subresource;
   UINT row_pitch;
   UINT depth_pitch;
   UINT row_bytes;
   UINT height;
   UINT depth;
   ArrayRef slice;
};

/* 本层实现的 Map 入口（全部六个映射成员共用）与 Unmap 入口（全部四个解映射成员
 * 共用）。判定调 ThreadPolicy.h 的 DcMapRule：WRITE_DISCARD 在录制流里开一段新
 * 切片，NO_OVERWRITE 复用本命令列表里该子资源最近的一段，其余一律拒绝。拒绝与
 * 分配失败经本上下文自己的 pfnSetErrorCb 报错，并写对象、子资源、映射类型与原因。
 * 每次 Map 都给资源持一份 pipe 引用（与状态设置一类相同，命令列表销毁时放掉）。*/
template <class Access, class NameTag>
struct MapSlot
{
   static void APIENTRY
   Map(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource, UINT SubResource,
       D3D10_DDI_MAP DDIMap, UINT Flags,
       D3D10DDI_MAPPED_SUBRESOURCE *pMappedSubResource)
   {
      static unsigned log_count;
      static unsigned map_log_count;
      const char *member = NameTag::Get();
      d3d10umd_dc::DeferredContext *pCtx = Access::FromHandle(hDevice);
      char why[224];

      (void)Flags;
      if (pCtx == NULL) {
         Access::Log(NULL, member, "hDevice has no deferred context", &log_count);
         return;
      }
      if (pMappedSubResource == NULL) {
         Access::Log(pCtx, member,
                     "pMappedSubResource is NULL; the map is refused", &log_count);
         Access::ReportError(pCtx, E_INVALIDARG);
         return;
      }
      if (pCtx->state != d3d10umd_thread::DC_STATE_RECORDING) {
         snprintf(why, sizeof why,
                  "state=%s: only a recording deferred context maps",
                  d3d10umd_thread::DcStateName(pCtx->state));
         Access::Log(pCtx, member, why, &log_count);
         Access::ReportError(pCtx, E_INVALIDARG);
         return;
      }

      /* 先把本地的资源句柄换成立即上下文的句柄：映射几何要按立即上下文的资源对象
       * 取，写回记录也按它重放。 */
      D3D10DDI_HRESOURCE immediate =
         RecordHandle<Access>(pCtx, member, hResource, &log_count);
      MapInfoAnswer info =
         Access::MapInfo(pCtx, member, immediate, SubResource, &log_count);

      if (!info.ok) {
         snprintf(why, sizeof why,
                  "resource=%p subresource=%u map=%u: %s",
                  hResource.pDrvPrivate, SubResource, (unsigned)DDIMap,
                  info.reason);
         Access::Log(pCtx, member, why, &log_count);
         Access::ReportError(pCtx, E_INVALIDARG);
         return;
      }

      RecordStream *stream = StreamOf(pCtx);
      MapSlice *previous =
         MapSliceFind(stream, immediate.pDrvPrivate, SubResource);
      d3d10umd_thread::DcMapAnswer rule = d3d10umd_thread::DcMapRule(
         (unsigned)DDIMap, info.geometry.dynamic, previous != NULL);

      if (rule.action == d3d10umd_thread::DC_MAP_REJECT) {
         snprintf(why, sizeof why,
                  "resource=%p subresource=%u map=%u dynamic=%d "
                  "has-previous-slice=%d: %s",
                  hResource.pDrvPrivate, SubResource, (unsigned)DDIMap,
                  info.geometry.dynamic ? 1 : 0, previous != NULL ? 1 : 0,
                  rule.reason);
         Access::Log(pCtx, member, why, &log_count);
         Access::ReportError(pCtx, E_INVALIDARG);
         return;
      }

      if (rule.action == d3d10umd_thread::DC_MAP_REUSE_SLICE) {
         /* 同一切片：内容就在上一次的切片里，这次再写同一段。Unmap 时按当时的
          * 内容做一份整段快照。 */
         pMappedSubResource->pData = previous->data;
         pMappedSubResource->RowPitch = previous->geometry.row_pitch;
         pMappedSubResource->DepthPitch = previous->geometry.depth_pitch;
         Access::Log(pCtx, member,
                     "reusing the slice of this resource and subresource",
                     &map_log_count);
         return;
      }

      /* 新切片：字节数按子资源的区域算，向上对齐 16。 */
      unsigned long long bytes = MapSliceSpan(info.geometry);

      bytes = AlignUp(bytes, d3d10umd_thread::ARENA_ALIGN);
      if (bytes > 0xFFFFFFFFull) {
         snprintf(why, sizeof why,
                  "resource=%p subresource=%u slice=%llu bytes: the slice exceeds "
                  "the 4 GiB record limit; the map is refused",
                  hResource.pDrvPrivate, SubResource, bytes);
         Access::Log(pCtx, member, why, &log_count);
         Access::ReportError(pCtx, E_OUTOFMEMORY);
         return;
      }

      RecordFrame frame = BeginRecord<Access, MapSliceArgs>(
         stream, pCtx, member, MAP_SLICE_MEMBER, (unsigned)bytes, &log_count);

      if (!frame.ok) {
         snprintf(why, sizeof why,
                  "resource=%p subresource=%u slice=%llu bytes: could not allocate "
                  "the slice (out of memory); the map is refused",
                  hResource.pDrvPrivate, SubResource, bytes);
         Access::Log(pCtx, member, why, &log_count);
         Access::ReportError(pCtx, E_OUTOFMEMORY);
         return;
      }
      if (!MapSliceRemember(stream, immediate.pDrvPrivate, SubResource,
                            info.geometry, frame.payload, bytes)) {
         snprintf(why, sizeof why,
                  "resource=%p subresource=%u: could not record the slice entry "
                  "(out of memory); the map is refused",
                  hResource.pDrvPrivate, SubResource);
         Access::Log(pCtx, member, why, &log_count);
         Access::ReportError(pCtx, E_OUTOFMEMORY);
         return;
      }
      if (immediate.pDrvPrivate != NULL &&
          !HandleReference<Access, D3D10DDI_HRESOURCE>::Add(
             pCtx, member, immediate.pDrvPrivate, &log_count)) {
         snprintf(why, sizeof why,
                  "resource=%p: could not record a pipe reference (out of memory); "
                  "the resource may be freed before replay",
                  immediate.pDrvPrivate);
         Access::Log(pCtx, member, why, &log_count);
      }

      pMappedSubResource->pData = frame.payload;
      pMappedSubResource->RowPitch = info.geometry.row_pitch;
      pMappedSubResource->DepthPitch = info.geometry.depth_pitch;

      snprintf(why, sizeof why,
               "resource=%p subresource=%u map=%u slice=%p bytes=%llu "
               "row_pitch=%u depth_pitch=%u",
               hResource.pDrvPrivate, SubResource, (unsigned)DDIMap,
               frame.payload, bytes, info.geometry.row_pitch,
               info.geometry.depth_pitch);
      Access::Log(pCtx, member, why, &map_log_count);
   }

   static void APIENTRY
   Unmap(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource,
         UINT SubResource)
   {
      static unsigned log_count;
      const char *member = NameTag::Get();
      d3d10umd_dc::DeferredContext *pCtx = Access::FromHandle(hDevice);
      char why[224];

      if (pCtx == NULL) {
         Access::Log(NULL, member, "hDevice has no deferred context", &log_count);
         return;
      }
      if (pCtx->state != d3d10umd_thread::DC_STATE_RECORDING) {
         snprintf(why, sizeof why,
                  "state=%s: only a recording deferred context unmaps",
                  d3d10umd_thread::DcStateName(pCtx->state));
         Access::Log(pCtx, member, why, &log_count);
         return;
      }

      D3D10DDI_HRESOURCE immediate =
         RecordHandle<Access>(pCtx, member, hResource, &log_count);
      RecordStream *stream = StreamOf(pCtx);
      MapSlice *slice = MapSliceFind(stream, immediate.pDrvPrivate, SubResource);

      if (slice == NULL) {
         snprintf(why, sizeof why,
                  "resource=%p subresource=%u: no map slice is open; nothing is "
                  "written back",
                  hResource.pDrvPrivate, SubResource);
         Access::Log(pCtx, member, why, &log_count);
         return;
      }

      /* 写回一条：载荷是切片在 Unmap 这一时刻的整段快照。之后同一子资源再映射、
       * 再改同一段切片，也不会改动这条记录里的内容，重放次序与录制次序一致。 */
      RecordFrame frame = BeginRecord<Access, MapWritebackArgs>(
         stream, pCtx, member, MAP_WRITEBACK_MEMBER, (unsigned)slice->bytes,
         &log_count);

      if (!frame.ok) {
         snprintf(why, sizeof why,
                  "resource=%p subresource=%u slice=%llu bytes: could not record "
                  "the write-back (out of memory); this command list can not be "
                  "finished",
                  hResource.pDrvPrivate, SubResource, slice->bytes);
         Access::Log(pCtx, member, why, &log_count);
         Access::ReportError(pCtx, E_OUTOFMEMORY);
         return;
      }

      MapWritebackArgs *args = (MapWritebackArgs *)frame.args;

      args->resource = immediate;
      args->subresource = SubResource;
      args->row_pitch = slice->geometry.row_pitch;
      args->depth_pitch = slice->geometry.depth_pitch;
      args->row_bytes = slice->geometry.row_bytes;
      args->height = slice->geometry.height;
      args->depth = slice->geometry.depth;
      args->slice.count = (unsigned)slice->bytes;
      args->slice.offset =
         (unsigned)((unsigned char *)frame.payload - frame.record);
      memcpy(frame.payload, slice->data, (size_t)slice->bytes);
   }
};

/* 延迟上下文上可映射的成员：六个映射入口与四个解映射入口。其他映射入口
 * （pfnStagingResourceMap/Unmap）在延迟上下文的表里是空槽，不在此列。 */
#define D3D10UMD_MAP_ENTRIES(X)                                                 \
   X(pfnDynamicIABufferMapNoOverwrite)                                          \
   X(pfnDynamicConstantBufferMapNoOverwrite)                                    \
   X(pfnDynamicConstantBufferMapDiscard)                                        \
   X(pfnDynamicIABufferMapDiscard)                                              \
   X(pfnDynamicResourceMapDiscard)                                              \
   X(pfnResourceMap)

#define D3D10UMD_UNMAP_ENTRIES(X)                                               \
   X(pfnDynamicIABufferUnmap)                                                   \
   X(pfnDynamicConstantBufferUnmap)                                             \
   X(pfnDynamicResourceUnmap)                                                   \
   X(pfnResourceUnmap)

/* 把 Map 与 Unmap 接进延迟上下文的表（覆盖 FillContextTable 填的占位）。较短的表
 * 里没有的成员跳过；成员声明类型与这两个 WDK 原型不一致时编译期报错。 */
template <class Access, class Funcs>
inline void
FillMapTable(Funcs *pTable)
{
   if (pTable == NULL)
      return;

#define D3D10UMD_DC_MAP_FILL(Name)                                             \
   if constexpr (d3d10umd_dc::Has_##Name<Funcs>::value) {                      \
      static_assert(std::is_same<                                              \
                       typename d3d10umd_dc::MemberPfn<                        \
                          decltype(&Funcs::Name)>::type,                       \
                       PFND3D10DDI_RESOURCEMAP>::value,                        \
                    "deferred-context map member type drift");                 \
      pTable->Name = &MapSlot<Access, d3d10umd_dc::NameTag_##Name>::Map;       \
   }
   D3D10UMD_MAP_ENTRIES(D3D10UMD_DC_MAP_FILL)
#undef D3D10UMD_DC_MAP_FILL

#define D3D10UMD_DC_UNMAP_FILL(Name)                                           \
   if constexpr (d3d10umd_dc::Has_##Name<Funcs>::value) {                      \
      static_assert(std::is_same<                                              \
                       typename d3d10umd_dc::MemberPfn<                        \
                          decltype(&Funcs::Name)>::type,                       \
                       PFND3D10DDI_RESOURCEUNMAP>::value,                      \
                    "deferred-context unmap member type drift");               \
      pTable->Name = &MapSlot<Access, d3d10umd_dc::NameTag_##Name>::Unmap;     \
   }
   D3D10UMD_UNMAP_ENTRIES(D3D10UMD_DC_UNMAP_FILL)
#undef D3D10UMD_DC_UNMAP_FILL
}

/* ---- 重放 ------------------------------------------------------------------- */

/* 重放一条 Map 写回记录：在立即上下文上按 WRITE_DISCARD 映射，把切片快照逐行、逐层
 * 拷进映射区，再解映射。两边的行距或层距不同时只拷两边行内较小的字节数，不会写出
 * 映射区。返回 false 表示立即上下文的表里没有这两个入口。 */
template <class Table>
inline bool
ReplayMapWriteback(Table *inner, D3D10DDI_HDEVICE hDevice,
                   const unsigned char *record, const MapWritebackArgs &args)
{
   const unsigned char *slice = ArrayAt<unsigned char>(record, args.slice);

   if constexpr (!d3d10umd_dc::Has_pfnResourceMap<Table>::value ||
                 !d3d10umd_dc::Has_pfnResourceUnmap<Table>::value) {
      (void)inner;
      (void)hDevice;
      (void)slice;
      (void)args;
      return false;
   } else {
      D3D10DDI_MAPPED_SUBRESOURCE mapped;
      PFND3D10DDI_RESOURCEMAP map_entry = EntryAt<PFND3D10DDI_RESOURCEMAP>(
         inner, (unsigned)offsetof(Table, pfnResourceMap));
      PFND3D10DDI_RESOURCEUNMAP unmap_entry =
         EntryAt<PFND3D10DDI_RESOURCEUNMAP>(
            inner, (unsigned)offsetof(Table, pfnResourceUnmap));

      if (map_entry == NULL || unmap_entry == NULL)
         return false;

      memset(&mapped, 0, sizeof mapped);
      map_entry(hDevice, args.resource, args.subresource,
                D3D10_DDI_MAP_WRITE_DISCARD, 0u, &mapped);

      if (mapped.pData != NULL && slice != NULL && args.height > 0 &&
          args.depth > 0) {
         const unsigned dst_row_pitch =
            mapped.RowPitch != 0 ? mapped.RowPitch : args.row_pitch;
         const unsigned dst_depth_pitch =
            mapped.DepthPitch != 0 ? mapped.DepthPitch : args.depth_pitch;
         const unsigned row_bytes = args.row_bytes < dst_row_pitch
                                       ? args.row_bytes : dst_row_pitch;

         for (unsigned z = 0; z < args.depth; ++z) {
            for (unsigned y = 0; y < args.height; ++y) {
               memcpy((unsigned char *)mapped.pData +
                         (size_t)z * dst_depth_pitch +
                         (size_t)y * dst_row_pitch,
                      slice + (size_t)z * args.depth_pitch +
                         (size_t)y * args.row_pitch,
                      row_bytes);
            }
         }
      }
      unmap_entry(hDevice, args.resource, args.subresource);
      return true;
   }
}

/* 嵌套重放的处理者。记录里遇到"执行子列表"时调它；没有给处理者时这类记录算作
 * 不认识（ReplayRecord 返回 false）。EmptyNested 用于没有嵌套命令列表的流。 */
struct EmptyNested
{
   template <class Table>
   bool
   ReplaySubList(Table *inner, D3D10DDI_HDEVICE hDevice, const RecordStream *child)
   {
      (void)inner;
      (void)hDevice;
      (void)child;
      return false;
   }
};

/* 按成员号重放一条记录。返回 false 表示记录的长度或成员号不认识。nested 是嵌套
 * 重放的处理者（为空时遇到执行子列表的记录算失败）。 */
template <class Table, class Nested = EmptyNested>
inline bool
ReplayRecord(Table *inner, D3D10DDI_HDEVICE hDevice, const unsigned char *record,
             Nested *nested = NULL)
{
   const RecordHead *head = (const RecordHead *)record;

   /* 切片载体只占内存，重放跳过；写回记录按自己的布局重放。 */
   if (head->member == MAP_SLICE_MEMBER)
      return true;
   if (head->member == MAP_WRITEBACK_MEMBER) {
      if (head->length < sizeof(RecordHead) + sizeof(MapWritebackArgs))
         return false;
      return ReplayMapWriteback(
         inner, hDevice, record,
         *(const MapWritebackArgs *)(record + sizeof(RecordHead)));
   }
   if (head->member == EXEC_SUBLIST_MEMBER) {
      if (head->length < sizeof(RecordHead) + sizeof(ExecSubListArgs))
         return false;
      if (nested == NULL)
         return false;
      return nested->ReplaySubList(
         inner, hDevice,
         ((const ExecSubListArgs *)(record + sizeof(RecordHead)))->stream);
   }

#define D3D10UMD_REC_REPLAY(Name)                                              \
   if constexpr (d3d10umd_dc::Has_##Name<Table>::value) {                      \
      if (head->member == ID_##Name) {                                         \
         typedef typename d3d10umd_dc::MemberPfn<                              \
            decltype(&Table::Name)>::type Pfn;                                 \
         typedef Shape<Pfn, ID_##Name> ShapeOf;                                \
         if (head->length <                                                     \
                sizeof(RecordHead) + sizeof(typename ShapeOf::Args))            \
            return false;                                                      \
         ShapeOf::Replay(inner, hDevice, (unsigned)offsetof(Table, Name),       \
                         record,                                               \
                         *(const typename ShapeOf::Args *)(record +            \
                                                           sizeof(RecordHead)));\
         return true;                                                          \
      }                                                                        \
   }
   D3D10UMD_RECORD_ENTRIES(D3D10UMD_REC_REPLAY)
#undef D3D10UMD_REC_REPLAY
   return false;
}

/* 按块与记录的次序重放整条录制流。inner 是立即上下文的原实现表（设备接口那一版的
 * 类型），nested 是嵌套重放的处理者，ok 回传是否全部重放成功。返回重放的记录数。 */
template <class Table, class Nested = EmptyNested>
inline unsigned
ReplayStream(const RecordStream &stream, Table *inner,
             D3D10DDI_HDEVICE hDevice, bool *ok = NULL, Nested *nested = NULL)
{
   unsigned replayed = 0;
   bool good = true;

   for (RecordBlock *block = stream.first; block != NULL; block = block->next) {
      unsigned long long offset = 0;

      while (offset + sizeof(RecordHead) <= block->used) {
         const unsigned char *record = block->data + offset;
         const RecordHead *head = (const RecordHead *)record;

         if (head->length < sizeof(RecordHead) ||
             offset + head->length > block->used) {
            good = false;
            break;
         }
         if (!ReplayRecord<Table, Nested>(inner, hDevice, record, nested))
            good = false;
         ++replayed;
         offset = AlignUp16(offset + head->length);
      }
   }

   if (ok != NULL)
      *ok = good;
   return replayed;
}

/* ---- 驱动一侧的策略（实现见 DcRecord.cpp） ---------------------------------- */

/* Access 的六组入口：从 hDevice 取上下文、写一行日志、调一次分摊处理回调、给 pipe
 * 对象加一份引用（返回 false 表示引用表分配不出来，调用点已写原因）、按资源的格式
 * 与子资源尺寸给出用户内存参数的跨度（返回 0 表示算不出来，调用点已写原因）、给视频
 * 视图引用的表面资源加一份引用（返回 false 表示视图没建好或引用加不上，已写原因）。
 * 另加一次映射的几何（延迟上下文上的 Map，见下面的 MapInfoAnswer）。 */
struct DriverAccess
{
   static d3d10umd_dc::DeferredContext *FromHandle(D3D10DDI_HDEVICE hDevice);
   static void Log(d3d10umd_dc::DeferredContext *pCtx, const char *member,
                   const char *reason, unsigned *log_count);
   static void Amortized(d3d10umd_dc::DeferredContext *pCtx);
   static bool HoldResource(d3d10umd_dc::DeferredContext *pCtx,
                            const char *member, void *object,
                            unsigned *log_count);
   static bool HoldShaderResourceView(d3d10umd_dc::DeferredContext *pCtx,
                                      const char *member, void *object,
                                      unsigned *log_count);
   static bool HoldRenderTargetView(d3d10umd_dc::DeferredContext *pCtx,
                                    const char *member, void *object,
                                    unsigned *log_count);
   static bool HoldDepthStencilView(d3d10umd_dc::DeferredContext *pCtx,
                                    const char *member, void *object,
                                    unsigned *log_count);
   static bool HoldUnorderedAccessView(d3d10umd_dc::DeferredContext *pCtx,
                                       const char *member, void *object,
                                       unsigned *log_count);
   static unsigned long long SourceBytes(d3d10umd_dc::DeferredContext *pCtx,
                                         const char *member,
                                         D3D10DDI_HRESOURCE resource,
                                         UINT subresource,
                                         const D3D10_DDI_BOX *box,
                                         UINT row_pitch, UINT depth_pitch,
                                         unsigned *log_count);
   static bool HoldVideoView(d3d10umd_dc::DeferredContext *pCtx,
                             const char *member, unsigned view_type,
                             void *object, unsigned *log_count);
   static MapInfoAnswer MapInfo(d3d10umd_dc::DeferredContext *pCtx,
                                const char *member,
                                D3D10DDI_HRESOURCE resource, UINT subresource,
                                unsigned *log_count);
   static void ReportError(d3d10umd_dc::DeferredContext *pCtx, HRESULT hr);
};

} /* namespace d3d10umd_record */

#endif /* D3D10UMD_DC_RECORD_H */
