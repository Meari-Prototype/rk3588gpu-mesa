/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 保留（平铺）资源的对外接口（模块文档 rk3588gpu-win/docs/d3d12/tiled/reserved/）。
 *
 * 保留资源只占地址，块由应用经 UpdateTileMappings 映到普通堆的 64 KiB 偏移上。
 * 运行时在建资源时把三种入参都留空（堆描述、hHeap 与基资源，开发板实测），
 * pfnCreateHeapAndResource 因此把它与放置资源分开判；判定与建立、销毁在本模块，
 * 分发在 d3d12_resource.c 的两个入口。
 *
 * 一个保留资源的全部状态由 d3d12_reserved_create 另行分配（运行时给的资源私有
 * 内存只有 d3d12_resource_private_size() 字节，装不下块号空间与每块的绑定目标）：
 *
 *   - 稀疏对象：PanVK 的稀疏缓冲或稀疏驻留二维图像（后端表的 sparse_* 一项）；
 *   - 块号空间：标准级按标准块形状算、打包级按 PanVK 的 mip 尾建
 *     （d3d12_tile_rules.h 的 d3d12_tile_space）；
 *   - 每块的绑定目标（struct d3d12_reserved_target）：缓冲区间、mip 尾区间或
 *     图像区域，做法同 vkd3d-proton 的 d3d12_resource_init_sparse_info；
 *   - 零页：一块 64 KiB、建立时清成 0 的驱动内嵌堆，整份资源绑到它的偏移 0。
 *     建立入口不带队列，而页表更新必须带某条 D3D12 队列的同步点，所以整份绑定
 *     记在设备的待做链表上，由下一个进入队列入口的那条队列执行
 *     （d3d12_reserved_run_pending）。同一张链表也收"拆堆时借不到队列"的资源，
 *     执行时按映射表整份重绑。
 *   - 驻留表：每块一个字节的 GPU 可读缓冲（格式见 d3d12_tile_residency.h），随
 *     映射变化由改页表的那条队列在页表更新之后写入；层级 2 时零页在每次
 *     pfnExecuteCommandLists 之后按需清返回 0。
 *
 * 资源对象里的 reserved 指针指向这份状态，状态为空表示不是保留资源。销毁时：
 * 摘下待做链表；等销毁前要等的全部点（页表更新、写驻留表与零页清零交出的点，
 * 每条后端队列记一项、逐项都等；从没绑过时没有）；再在 reserved_lock 内拆稀疏
 * 对象（Windows 上整段释放预留，段里的映射随之放掉）、按映射表给各堆减计数；最后
 * 放驻留表、零页。
 *
 * 文档：D12-TILE-RSVD
 */

#ifndef D3D12_RESERVED_H
#define D3D12_RESERVED_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_device;
struct d3d12_queue;
struct d3d12_resource;
struct d3d12_tile_space;

/* 一块的绑定目标。is_image 为真时是图像区域（mip 级、切片、像素起点与裁到 mip
 * 尺寸的宽高）；为假时是不透明区间（资源内的字节偏移与长度），缓冲的块、mip 尾
 * 内的块都是这一种。两种都按 D3D12 的块号给出，块号与运行时的口径相同。 */
struct d3d12_reserved_target {
   bool is_image;
   uint32_t mip_level;
   uint32_t array_layer;
   uint32_t offset_x;
   uint32_t offset_y;
   uint32_t width;
   uint32_t height;
   uint64_t resource_offset;
   uint64_t size;
};

struct d3d12_heap;

/* 映射表的一项：资源的一块映到哪个堆的第几块。heap 为空表示 NULL 映射，页表把
 * 这一块指向本资源的零页（heap_tile 此时为 0）。表由 d3d12_reserved_create 按
 * 块数分配、全为 NULL 映射，随资源一起放。内容都在设备的 reserved_lock 内改写：
 * 块映射的两个队列入口（d3d12_tile_map.c）在页表更新成功之后改；拆堆时把指向它
 * 的块改成 NULL（d3d12_tile_map_heap_destroy）；销毁资源时整表改成 NULL。每次
 * 改写都同步加减堆的反向计数（d3d12_heap_tiles_add / _remove）。 */
struct d3d12_reserved_mapping {
   struct d3d12_heap *heap;
   uint32_t heap_tile;
};

/* 这个资源是不是保留资源（d3d12_resource 的 reserved 指针非空）。 */
bool
d3d12_reserved_is(const struct d3d12_resource *resource);

/* pfnCreateHeapAndResource 的保留资源分支：判定由调用方完成（堆描述、hHeap 与基
 * 资源都为空）。校验描述、经后端建稀疏对象、按 mip 尾建块号空间与绑定目标、
 * 建零页，并把"整份资源绑到零页"挂上设备的待做链表（本入口不调绑定）。成功时
 * resource 的 type、desc、size、address 与 reserved 已填好；失败时 resource 保持
 * 零值并写出对象、字段、取值与原因。返回 E_INVALIDARG（参数或描述不合格）、
 * E_OUTOFMEMORY（块表或零页）、后端交回的 HRESULT。 */
HRESULT
d3d12_reserved_create(struct d3d12_device *dev,
                      const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                      struct d3d12_resource *resource);

/* pfnDestroyHeapAndResource 的保留资源分支：仍在待做链表上时摘下、不绑定；等最后
 * 一个绑定完成点（从没绑过时没有记录，不等）。随后在 reserved_lock 内拆稀疏对象、
 * 按映射表给各堆减计数并摘反向记录，再放零页，最后放状态并把 resource 清零。
 * 不调绑定：Windows 上拆稀疏对象时整段释放预留，段里的映射随之放掉。resource
 * 的 reserved 为空时不动作。 */
void
d3d12_reserved_destroy(struct d3d12_device *dev,
                       struct d3d12_resource *resource);

/* 执行设备上待做的整份绑定：按资源当前的映射表，NULL 块绑零页、其余绑堆块（新建
 * 的资源表全为 NULL，即整份绑零页；因拆堆重挂上链表的资源按已改成 NULL 的表
 * 重绑，那些块从此指回零页）。由会提交 GPU 工作或改页表的队列入口调用
 * （pfnExecuteCommandLists，以及块映射的两个队列入口），在该入口提交或改页表
 * 之前：
 *
 * - 调用方持有这条队列的提交锁，*inout_point 是这条队列最后一个信号点（还没有
 *   提交过时为 0），*inout_seen 是这条队列已处理到的初始化点记录序号（队列建成
 *   时为 0，由本函数更新），backend_queue 是这条队列的后端队列
 *   （d3d12_queue_backend_queue），entry 是入口名（写进原因行与后端的绑定批）。
 *   视频上下文组的队列不调：解码与编码队列的最后一个点是段号，不是后端队列时间线
 *   上的点；带硬件单元的视频处理队列的最后一个点只来自伴随队列上的主线片段，组里
 *   RGA3、IEP2 上下文的硬件段不在这条时间线上，这类队列也没有驱动自录命令的通道
 *   （d3d12_queue_internal_begin_locked 拒绝视频上下文组的队列，绑定之后写驻留表
 *   要用）。
 * - 先处理初始化点的记录：别的队列的记录未完成、且这条队列还没等过这一版时，经
 *   后端表 queue_gpu_wait_queue 在这条队列的上下文上 GPU 等那个点，后端随后把这条
 *   队列的时间线信号到下一个点，*inout_point 加一。再把链表上的资源逐个按映射表
 *   整份绑定（先图像区域、再不透明区间），同步点是 *inout_point，完成点写回
 *   *inout_point（PanVK 一侧已把这条队列的下一个信号点推进到它，调用方把它写回
 *   自己的最后一个点），并记进资源，销毁时等它。绑定失败而已排出一部分时，已排出
 *   部分的完成点同样写回 *inout_point、记进资源。最后为这条队列写一条记录。
 * - 不在 CPU 上等任何点：绑定只排队，跨队列的次序由 GPU 等待接住。
 * - 没有待做的绑定、也没有记录时不取锁、立即返回 S_OK。
 *
 * 返回 S_OK；绑定、查询或 GPU 等待失败时回后端的返回码，记录写不出时回
 * E_OUTOFMEMORY（这一次不绑定）；失败的资源与之后的资源留在链表上，原因行已写出
 * （资源、个数、队列、点与返回码）。调用方在提交锁外按设备移除的现行口径报告
 * （d3d12_removed_submit_report：内存不足报 E_OUTOFMEMORY，其余置移除并报
 * D3DDDIERR_DEVICEREMOVED），并且不再提交这一批。 */
HRESULT
d3d12_reserved_run_pending(struct d3d12_device *dev, void *backend_queue,
                           uint64_t *inout_point, uint64_t *inout_seen,
                           const char *entry);

/* 队列一侧的包装（实现在 d3d12_queue.c：队列对象对外不透明）：以 queue 的后端
 * 队列与最后一个信号点调 d3d12_reserved_run_pending，完成点直接写回队列。调用方
 * 持有该队列的提交锁（d3d12_queue_lock_submit），返回值与失败的处理同上。视频
 * 上下文组的队列不执行绑定：这一批直接交在伴随队列上的工作之前，在伴随队列的
 * 上下文上 GPU 等初始化点的记录（d3d12_video_exec_init_wait，经
 * d3d12_reserved_take_init_points），链表留给下一条 3D、计算或复制队列。queue 为空
 * 或没有建出时写原因并返回 E_INVALIDARG。 */
HRESULT
d3d12_queue_run_reserved_pending_locked(struct d3d12_queue *queue,
                                        const char *entry);

/* 块映射入口在提交锁内用的两项（实现在 d3d12_queue.c，理由同上）。调用方持有
 * queue 的提交锁，queue 已建出、不是视频上下文组的队列（那类队列的最后一个点不是
 * 本队列此前全部工作之后的点，原因见 d3d12_reserved_run_pending）。
 *
 * - d3d12_queue_last_point_locked：这条队列最后一个信号点（还没有提交过时为 0），
 *   本队列此前全部提交都排在它之前，页表更新以它为同步点。
 * - d3d12_queue_note_point_locked：页表更新的完成点写回队列。只增不减；PanVK
 *   一侧已把这条队列的下一个信号点推进到 point，下一次提交的信号值从它加一。 */
uint64_t
d3d12_queue_last_point_locked(const struct d3d12_queue *queue);

void
d3d12_queue_note_point_locked(struct d3d12_queue *queue, uint64_t point);

/* d3d12_reserved_take_init_points 对每条取出的记录调用一次的等待：在调用方选定的
 * 上下文上 GPU 等后端队列 backend_queue 的完成时间线到达 point。ctx 是调用方的
 * 上下文。返回 S_OK 或失败的返回码（原因行由回调写出）。 */
typedef HRESULT (*d3d12_reserved_init_wait_fn)(void *ctx, void *backend_queue,
                                               uint64_t point);

/* 视频上下文组的队列提交前用：不执行绑定，只取出这条视频队列（的这一个上下文）
 * 还没等过的、未完成的初始化点记录，每条（后端队列，点）调一次 wait，由调用方在
 * 自己的上下文上 GPU 等。*inout_seen 是调用方已处理到的记录序号（建队列时为 0，
 * 每个要等的上下文各一份），全部记录处理完后取当前序号。记录照旧保留给别的队列；
 * 已完成的记录按 0 超时查一次后摘掉。
 *
 * 取记录、查点与调 wait 都在 dev->reserved_lock 内：记录里存的是后端队列的指针，
 * 拆那条队列时 d3d12_reserved_forget_queue 在同一把锁内清掉记录之后队列才被释放，
 * 锁内用指针才不会碰到已释放的队列。wait 只排一个 GPU 等待（一次内核调用），不在
 * CPU 上等，持锁的时间与 3D 队列在锁内发 queue_gpu_wait_queue 相同。锁次序：调用方
 * 的提交锁 → reserved_lock。
 *
 * 链表上仍有待做的整份绑定时写一行原因（第一次）：视频队列不执行它们，须有一条
 * 3D、计算或复制队列先提交过。没有记录时不取锁、立即返回 S_OK。查询失败或 wait 失败
 * 回其返回码，原因行已写出，*inout_seen 不变（下一次重新等）；调用方不提交这一批，
 * 按 d3d12_removed_submit_report 报告。参数为空返回 E_INVALIDARG。 */
HRESULT
d3d12_reserved_take_init_points(struct d3d12_device *dev, uint64_t *inout_seen,
                                d3d12_reserved_init_wait_fn wait, void *ctx,
                                const char *entry);

/* 视频列表的立即写入命中保留缓冲之后用（d3d12_video_aux.c）：层级为 2 时，在同一张
 * 伴随段命令缓冲里、紧接在写入之后录"全局屏障 → 把 resources 各自的零页填回 0 →
 * 全局屏障"，写进零页的值随即被清掉，这一段里此后的命令与此后排在这一段之后的
 * 工作都读到 0。层级低于 2 时不录、返回 S_OK（NULL 块的读写未定义）；resources 里
 * 不是保留资源的项跳过。count 为 0 时不录。录制失败回后端的返回码，原因行已写出
 * （资源、零页与返回码）。 */
HRESULT
d3d12_reserved_record_zero_page_clear(struct d3d12_device *dev, void *cmdbuf,
                                      const struct d3d12_resource *const *resources,
                                      uint32_t count, const char *entry);

/* 拆队列时、把后端队列交给后端拆之前调用：找出指向 backend_queue 的记录（每份
 * 保留资源的最后一个绑定点、设备上这条队列的初始化点记录），在锁外等其中最大的点
 * 完成（skip_wait 为真时不等，设备已移除时用），再在设备锁内清掉这些记录。此后
 * 销毁资源与别的队列提交都不再访问这条队列。等待失败或超时写一行原因，记录照样
 * 清掉（队列随后就要释放）。entry 是写进日志的入口名，为空时按
 * "pfnDestroyCommandQueue" 写。 */
void
d3d12_reserved_forget_queue(struct d3d12_device *dev, void *backend_queue,
                            bool skip_wait, const char *entry);

/* 拆设备时调用：待做链表与全部资源链表上仍有资源（应用先放设备、后放资源，
 * 不合法）时逐个摘下，不绑定，写一行个数。 */
void
d3d12_reserved_device_finish(struct d3d12_device *dev);

/* 块号空间（pfnGetResourceTiling 一类的查询与映射的块级解析用）。不是保留资源时
 * 返回 NULL。 */
const struct d3d12_tile_space *
d3d12_reserved_space(const struct d3d12_resource *resource);

/* pfnGetMipPacking 的回答：每切片的打包级数与每切片打包块数。不是保留资源时回假；
 * 保留缓冲、没有打包级时两个输出都写 0 并回真。 */
bool
d3d12_reserved_mip_packing(const struct d3d12_resource *resource,
                           uint32_t *out_packed_mips,
                           uint32_t *out_tile_count);

/* 零页的 PanVK 内存对象（按不透明指针）与偏移：尚未映射的块绑到它，偏移恒为 0。
 * 不是保留资源或零页不在时返回 NULL，*out_offset 写 0。 */
void *
d3d12_reserved_zero_page(const struct d3d12_resource *resource,
                         uint64_t *out_offset);

/* 保留资源的稀疏对象（PanVK 的稀疏缓冲或稀疏驻留图像，按不透明指针）与它的种类：
 * 缓冲回真、二维纹理回假，*out_is_buffer 写出种类。资源不是保留资源、对象没有建出
 * 或 out_is_buffer 为空时返回 NULL，*out_is_buffer 不写。
 *
 * 资源模块在建成之后经本函数把对象放进资源对象的缓冲或图像字段（偏移 0），之后
 * 视图、拷贝、清除、解析与丢弃都按普通资源读那两个字段，各路径不再各写一份保留
 * 资源的分支；块映射换绑的是稀疏对象自己的页表，资源对象的地址不变。 */
void *
d3d12_reserved_object(const struct d3d12_resource *resource,
                      bool *out_is_buffer);

/* 映射表（每块一项，块数写进 *out_count）。不是保留资源时返回 NULL、*out_count
 * 写 0。读写都要持设备的 reserved_lock：读取用共享锁，改写用独占锁。 */
struct d3d12_reserved_mapping *
d3d12_reserved_mappings(struct d3d12_resource *resource, uint32_t *out_count);

/* 一块的绑定目标；块号越界、不是保留资源或输出指针为空时回假、不写输出。 */
bool
d3d12_reserved_target(const struct d3d12_resource *resource, uint32_t tile,
                      struct d3d12_reserved_target *out);

/* 映射入口在排好一批绑定之后调用：记下这批的完成点与所在的后端队列，之后销毁
 * 资源时先等它。每条后端队列记一项，同一队列只留最大的点，不覆盖别的队列尚未
 * 完成的点。完成点为 0 或队列为空时不记。零页的整份绑定由
 * d3d12_reserved_run_pending 自己记，不经这里。 */
void
d3d12_reserved_note_bind(struct d3d12_resource *resource, void *backend_queue,
                         uint64_t done);

/* 拆堆时借一条队列改页表（实现在 d3d12_queue.c）：取设备队列链表的共享锁，找一条
 * 3D、计算或复制队列并取它的提交锁，两把锁都留到 d3d12_queue_return_borrowed。
 * 没有这类队列时返回 NULL、不持锁。锁次序：队列链表锁 → 提交锁 → reserved_lock。
 * 借到的队列照块映射入口的约定用（d3d12_queue_run_reserved_pending_locked、
 * d3d12_queue_last_point_locked、d3d12_queue_note_point_locked）。 */
struct d3d12_queue *
d3d12_queue_borrow_any(struct d3d12_device *dev);

void
d3d12_queue_return_borrowed(struct d3d12_queue *queue);

/* 拆堆时借不到队列、或在借到的队列上绑回失败时调用（调用方持 reserved_lock 独占，
 * 资源的映射表里指向旧堆的块已改成 NULL）：已绑过的资源重新挂上待做链表，由下一个
 * 队列入口按映射表整份重绑，那些块指回零页。已在链表上的不重挂；正在销毁的资源
 * （状态已不是"已绑过"）不挂，它随后拆稀疏对象。回真表示资源在待做链表上。 */
bool
d3d12_reserved_rebind_later_locked(struct d3d12_resource *resource);

/* d3d12_reserved_note_bind 的持锁版本：调用方已持 reserved_lock 独占。 */
void
d3d12_reserved_note_bind_locked(struct d3d12_resource *resource,
                                void *backend_queue, uint64_t done);

/* 驻留表（d3d12_tile_residency.h）的 GPU 地址：着色器可见视图的辅助数组写它
 * （d3d12_buffer_view.c）。不是保留资源时返回 0。 */
uint64_t
d3d12_reserved_residency_address(const struct d3d12_resource *resource);

struct d3d12_tile_residency;

/* 驻留表对象（单测读已交出的块字节用）。不是保留资源时返回 NULL。 */
const struct d3d12_tile_residency *
d3d12_reserved_residency(const struct d3d12_resource *resource);

/* 映射表改写之后调用（调用方持 reserved_lock 独占）：记下这份资源的驻留表待写，
 * 以及该由哪条后端队列写。backend_queue 是改页表的那条队列；为空表示页表要由待做
 * 链表上的整份重绑改，由执行重绑的那条队列写。只有那条队列（或为空时任一队列）的
 * d3d12_reserved_residency_flush 写这张表：写表必须与页表更新同在一条时间线上，
 * 排在这条队列此后的着色器之前。改写映射表的路径：两个块映射入口写表之后
 * （d3d12_tile_map_apply，记本队列）、拆堆时把指向该堆的块改成 NULL 之后
 * （d3d12_tile_map_heap_destroy：在借到的队列上绑回时记那条队列，借不到或绑回
 * 失败时记空）。拆这条队列时（d3d12_reserved_forget_queue）记的队列改为空。 */
void
d3d12_reserved_residency_mark_locked(struct d3d12_resource *resource,
                                     void *backend_queue);

/* 把待写的驻留表写进去：对全部已绑过、驻留表待写、且该由 queue 写（或没有指定
 * 队列）的资源，按映射表算出期望的块字节，与已交出的比较，把不同的一段录进一张
 * 驱动命令缓冲，在 queue 上交出（排在它最后一个信号点之后，完成点写回队列，也记进
 * 资源销毁前要等的点）。该由别的队列写的表留给那条队列。调用方
 * 持 queue 的提交锁、不持 reserved_lock，并且这条队列上改页表的那次绑定已经交出
 * （PanVK 排出页表更新之后在这条队列的上下文上 GPU 等它的完成点，写表的命令在
 * 同一上下文里排在这个等待之后）。待做整份绑定
 * 的资源留到那次绑定之后。没有待写的表时不取锁、返回 S_OK；失败时表保持待写、回
 * 后端的返回码，原因行已写出。 */
HRESULT
d3d12_reserved_residency_flush(struct d3d12_device *dev,
                               struct d3d12_queue *queue, const char *entry);

/* pfnExecuteCommandLists 把应用的批交出之后调用（调用方持 queue 的提交锁）：层级
 * 为 2 时，对"本批可能写到"、已绑过且驻留表里有 NULL 块的资源，在同一张驱动命令
 * 缓冲里把各自的零页填回 0，排在这一批之后交出。"本批可能写到"是两类资源的并集：
 * 带渲染目标、深度模板或无序访问标志的资源（经描述符写，录制时看不出写了谁），与
 * lists 里各张命令列表录制时记下的写目的（可提交对象的 reserved_writes：拷贝、解析、
 * 块拷贝与查询解析，这些入口不要求三种标志）。同一份资源只填一次。lists 是本批的
 * 列表句柄（已校验过的可提交对象），list_count 为 0 时只按标志选。层级 1 不做
 * （NULL 块的读写未定义）。返回值与失败的处理同上。 */
HRESULT
d3d12_reserved_zero_pages_clear(struct d3d12_device *dev,
                                struct d3d12_queue *queue,
                                const D3D12DDI_HCOMMANDLIST *lists,
                                UINT list_count, const char *entry);

/* 队列一侧的驱动命令缓冲（实现在 d3d12_queue.c：队列对象对外不透明）。调用方持
 * queue 的提交锁，queue 是 3D、计算或复制队列（不是视频上下文组的队列）。
 *
 * - d3d12_queue_internal_begin_locked：从这条队列自己的命令池取一张命令缓冲并开始
 *   录制（池在第一次用时建；复用 GPU 已执行完的那张，没有时新取一张）。
 * - d3d12_queue_internal_submit_locked：结束录制，经后端表的 queue_submit 交出（与
 *   pfnExecuteCommandLists 同一条提交路径，排在本队列最后一个信号点之后），完成点
 *   写回本队列的最后一个信号点并写 *out_point。
 * - d3d12_queue_internal_cancel_locked：录制中途失败时结束录制、不交出，命令缓冲
 *   留给下一次复用。
 *
 * 同一时间每条队列至多一张在录制中。失败时写原因（队列、哪一步、返回码）并回
 * 后端的返回码；后端缺入口或队列不合格返回 E_FAIL 或 E_INVALIDARG。 */
HRESULT
d3d12_queue_internal_begin_locked(struct d3d12_queue *queue, const char *entry,
                                  void **out_cmdbuf);

HRESULT
d3d12_queue_internal_submit_locked(struct d3d12_queue *queue, const char *entry,
                                   uint64_t *out_point);

void
d3d12_queue_internal_cancel_locked(struct d3d12_queue *queue);

struct d3d12_caps_switch_state;

/* 适配器的最终功能等级（定义在 d3d12_caps.c）：与 OpenAdapter12 调用的
 * d3d12_caps_level_decide 同一个两遍判定，写回 sw->level，不写日志。sw 是已读好
 * 开关、填好硬件事实的快照。建设备时判平铺资源层级要用适配器的最终等级，又不应
 * 再写一遍逐档判定的四行，因此单列这一个函数。 */
void
d3d12_caps_level_compute(struct d3d12_caps_switch_state *sw);

/* 这台设备的平铺资源层级：与 pfnGetCaps 的 TiledResourcesTier 同一个判定
 * （d3d12_tile_rules.h 的 d3d12_tile_tier_verdict，输入取
 * d3d12_caps_tiled_tier_inputs），稀疏特性改取后端 sparse_features 的报告；有
 * 适配器时取它与 1006 的回答中较小的一个，两者不同时写一行原因。开关
 * RK_D3D12_TILED_TIER 只向下截断。在这台设备上第一次调用时定下，存进
 * dev->reserved_tier_cache，此后不再重判。dev 为空时返回 0。建保留资源、TILED
 * 格式位、平铺多重采样质量档与零页清零都取这一个值。 */
D3D12DDI_TILED_RESOURCES_TIER
d3d12_reserved_tiled_tier(struct d3d12_device *dev);

/* 一个格式在当前层级下能不能报 D3D12DDI_FORMAT_SUPPORT_TILED：层级不为 0、
 * 不是视频格式、不是带模板的深度格式、二维块形状与标准块形状相同、后端对该
 * 格式的稀疏格式查询接受单采样。查询的 pipe 格式先取颜色一侧（无类型母格式取
 * 族内代表），没有时取深度一侧（D32_FLOAT、D16_UNORM）。判法与 vkd3d-proton 的
 * 对照写在实现处。 */
bool
d3d12_reserved_format_tiled(struct d3d12_device *dev, DXGI_FORMAT format);

/* pfnCheckMultisampleQualityLevels 在 D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_TILED_RESOURCE
 * 下的回答：1 采样恒 1 档；4 采样按格式的平铺支持与 PanVK 的 sparseResidency4Samples
 * （为假时返回 0 并写一次原因，写出格式、采样数与 Flags）；其余采样数返回 0 并写原因。 */
unsigned
d3d12_reserved_tiled_quality_levels(struct d3d12_device *dev,
                                    DXGI_FORMAT format, unsigned sample_count,
                                    unsigned flags);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_RESERVED_H */
