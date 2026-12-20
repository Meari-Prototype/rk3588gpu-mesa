/*
 * Copyright © 2025 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_SPARSE_H
#define PANVK_SPARSE_H

#include "kmod/pan_kmod.h"

#include "vk_device.h"

#ifdef PAN_WDDM
#include "lib/kmod/pan_wddm_fence.h"
#endif

/* 段函数按对象取段，这两个类型在这里先声明，避免在函数原型里首次引入。 */
struct panvk_buffer;
struct panvk_image;

VkResult panvk_map_to_blackhole(struct panvk_device *device,
                                uint64_t address, uint64_t size);

struct pan_kmod_bo *panvk_get_blackhole(struct panvk_device *device);

#ifdef PAN_WDDM

/*
 * 页表更新排在哪个渲染上下文、哪块监视栅栏的哪个点之后执行。
 * hcontext 是 kmod 上下文（回调传输是组号，KMT 传输是 D3DKMT 上下文句柄），
 * fence 是该上下文的监视栅栏，value 是本上下文已提交工作在这块栅栏上信号到的点。
 */
struct panvk_sparse_sync_point {
   uint64_t hcontext;
   struct pan_wddm_fence fence;
   uint64_t value;
};

/* 页表更新不排在同步点之后、入口也不等它完成（对应页表更新回调的
 * Flags.DoNotWait = 1：系统在执行之前不等同步对象）。退回立即映射的路径需要
 * GPU 空闲，带这一位时 kmod 直接失败，不会退回。 */
#define PANVK_SPARSE_BIND_DO_NOT_WAIT (1u << 0)

/* 页表更新以调用方的同步点排队（Flags.DoNotWait 为 0，系统在 GPU 上等同步点），
 * 入口不在 CPU 上等完成点；排出之后在同一个渲染上下文上发一次 GPU 等待，等这块
 * 栅栏到达完成点。这条等待让此后进入这个上下文的全部工作——调用方自己的提交与
 * 运行时在该上下文上发的信号与等待——都排在页表更新之后。只对给了同步点的调用
 * 成立：after 为空（建对象用的上下文）时拒绝。与 PANVK_SPARSE_BIND_DO_NOT_WAIT
 * 互斥。退回立即映射的路径需要 GPU 空闲，带这一位时 kmod 直接失败，不会退回。 */
#define PANVK_SPARSE_BIND_QUEUED (1u << 1)

/*
 * 稀疏对象的段：起点是身份分配向 VidMm 预留的起点，长度是整个预留段（按 64 KiB
 * 向上取整）。对象的建立、绑定与销毁都按这段算地址，页表更新也只在这一段里做。
 */
struct pan_kmod_va_range
panvk_sparse_segment_of_buffer(const struct panvk_buffer *buffer);

struct pan_kmod_va_range
panvk_sparse_segment_of_image(const struct panvk_image *image);

/*
 * 为稀疏对象向 VidMm 预留一段 GPU 地址，并建一块只承载身份的分配。
 * 成功时 *out_va 是段起点，*out_bo 是身份 BO，两者都交给对象保存；对象的销毁
 * 用 pan_kmod_bo_put 放掉它（分配先销毁，再按预留起点整段 Free）。
 * what 是对象种类（"buffer"、"image"），写进失败原因。
 */
VkResult panvk_sparse_reserve(struct panvk_device *dev, uint64_t size,
                              const char *what, uint64_t *out_va,
                              struct pan_kmod_bo **out_bo);

/*
 * 把整个段映到黑洞。内存为空且带驻留位的对象建立时用，让还未绑定的部分读到
 * 确定的字节（全零的等价物），与上游 Linux 的实现相同。更新不给同步点，排在建
 * 对象用的上下文上，返回前 CPU 等到完成；不排在绑定队列的 GPU 等待之后，所以
 * 另一线程已提交、正在等未信号信号量的 vkQueueBindSparse 不会让这里阻塞。
 */
VkResult panvk_sparse_map_blackhole_segment(struct panvk_device *dev,
                                            struct pan_kmod_va_range segment);

struct panvk_physical_device;

/*
 * 设备的页表更新是否由调用方排序：物理设备的 kmod 设备由 D3D12 前端交入
 * （kmod.preset），且建在 D3D12 的回调传输上。
 *
 * 这条传输只在 D3D12 命令队列的区段内建得出上下文，建稀疏对象的入口
 * （pfnCreateHeapAndResource）不带队列，设备自己的两个稀疏上下文（绑定队列用的
 * 与建对象用的）在这类设备上都建不成，也都不建；D3D12 前端的绑定都带自己队列的
 * 同步点。编译设备同样由 D3D12 前端交入，但建在离线传输上，那里随时能建上下文，
 * 所以不归入这一类，在第一次用到时建这两个上下文。
 * 判据取自物理设备，逻辑设备建立之前就已确定。
 */
bool panvk_sparse_phys_caller_orders_updates(
   const struct panvk_physical_device *pdev);

/* 同上，取逻辑设备所属的物理设备。 */
bool panvk_sparse_caller_orders_updates(const struct panvk_device *dev);

/*
 * 稀疏缓冲与稀疏图像在预留段之后调用：按 panvk_sparse_ops_create_map 决定建立时
 * 映不映射。带驻留位（或调试开关 FORCE_BLACKHOLE）时，页表更新由调用方排序的
 * 设备不映射，段保持预留时的状态，第一次写一行说明，由调用方在 GPU 首次访问之前
 * 带同步点绑定整段；其余设备把整段映到黑洞。映射失败时返回
 * panvk_sparse_update 交回的错误码，调用方放掉身份 BO。
 */
VkResult panvk_sparse_map_buffer_at_create(struct panvk_device *dev,
                                           const struct panvk_buffer *buffer);

VkResult panvk_sparse_map_image_at_create(struct panvk_device *dev,
                                          const struct panvk_image *image);

/*
 * 执行一批页表更新：一次调用只带一个对象的段（一个预留段，页表更新回调要求
 * 一次调用的目的地址同属一段预留），ops 的目的地址都落在 segment 里。
 *
 * after 为空时用建对象用的稀疏上下文（dev->sparse_mem.create_ctx，第一次用到时
 * 建），函数内部持它的锁，让这批更新排在该上下文当前点之后，CPU 等到完成点，
 * 成功后把当前点推进到完成点。这个上下文与绑定队列的设备稀疏上下文分开：上面
 * 没有等应用信号量的 GPU 等待，CPU 等待只等这批更新本身；持它的锁时不持、也不
 * 等绑定队列的锁。after 非空时原样用调用方给的上下文、栅栏与值，两个设备上下文
 * 都不碰。页表更新由调用方排序的设备（panvk_sparse_caller_orders_updates）没有
 * 这两个上下文：after 为空且有操作时写原因并返回 VK_ERROR_UNKNOWN，不建上下文。
 *
 * 建对象用的上下文建不成时按原因返回：设备已移除为 VK_ERROR_DEVICE_LOST，内存
 * 不足为 VK_ERROR_OUT_OF_DEVICE_MEMORY（不缓存，下一次重建），其余为
 * VK_ERROR_UNKNOWN。除内存不足外，其余结果都缓存，此后直接返回。
 *
 * 成功时 *out_done 是这块栅栏在全部更新完成后到达的点（每 128 项一个点），
 * 没有操作时等于同步点的值（after 为空时是建对象用的上下文的当前点，没建过为 0）。返回时栅栏是否已到 *out_done 按 flags 分三种：
 * - 0：CPU 已看到栅栏到达 *out_done。
 * - PANVK_SPARSE_BIND_QUEUED：CPU 没有等；同步点的上下文里已排了一次 GPU 等待，
 *   此后进入这个上下文的工作在栅栏到达 *out_done 之后才执行。
 * - PANVK_SPARSE_BIND_DO_NOT_WAIT：CPU 没有等，也没有 GPU 等待；更新不排在
 *   同步点之后，次序由调用方另行保证。
 * 调用方此后在这块栅栏上信号的值必须从 *out_done + 1 起，否则等它的一方看不到
 * 这批更新完成。
 *
 * 两位同时给出，或带 PANVK_SPARSE_BIND_QUEUED 而 after 为空时，写原因并返回
 * VK_ERROR_UNKNOWN，不提交。
 *
 * 页表更新本身失败时 kmod 已写原因，这里再写一行对象与同步点；返回
 * VK_ERROR_DEVICE_LOST（设备已移除）或 VK_ERROR_OUT_OF_DEVICE_MEMORY（其余）。
 * 同一次调用里已完成的块不回滚，调用方按失败处理整个对象。
 * after 为空时 kmod 在 CPU 等待的模式下失败不交回完成点，建对象用的上下文的
 * 当前点因此不可信：这个上下文标成不可用，缓存这次的错误码并写一行原因，此后
 * after 为空的调用（含没有操作的）直接返回同一错误码，不再排更新；设备销毁时
 * 它的组与栅栏照拆。
 * 带 PANVK_SPARSE_BIND_QUEUED 时，失败返回的 *out_done 有两种取值：
 * - 0：一块都没有排出（参数拒绝、没有更新入口、第一块回错），栅栏不会因本次
 *   调用前进，调用方的点不动。
 * - 非 0：至少一块已交给系统，分页上下文会把栅栏信号到 *out_done。情形有两种：
 *   全部排出而 GPU 等待发不出去；第 k+1 块回错而前 k 块已排出（这时已对前 k
 *   块的完成点发过 GPU 等待）。调用方按失败处理整个对象，但此后在这块栅栏上
 *   信号的值仍必须从 *out_done + 1 起，否则与已排出的块重复或倒序。
 */
VkResult panvk_sparse_update(struct panvk_device *dev,
                             struct pan_kmod_va_range segment,
                             const struct pan_kmod_va_update_op *ops,
                             uint32_t count,
                             const struct panvk_sparse_sync_point *after,
                             uint32_t flags, uint64_t *out_done);

/*
 * 一个稀疏对象的一批绑定。buffer 与 image 恰好一个非空；缓冲只用 opaque，
 * 图像的不透明区间（含 mip 尾）用 opaque，图像区域用 image_binds。
 * opaque、image_binds 里的字段含义与 Vulkan 相同，memory 为 VK_NULL_HANDLE
 * 时映到黑洞。image_binds 只对带 VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT 的
 * 图像成立。
 */
struct panvk_sparse_bind_batch {
   struct panvk_buffer *buffer;
   struct panvk_image *image;
   const VkSparseMemoryBind *opaque;
   uint32_t opaque_count;
   const VkSparseImageMemoryBind *image_binds;
   uint32_t image_bind_count;
};

/*
 * 把一个稀疏对象的一批绑定排到页表更新上：after 非空时排在该上下文与监视栅栏
 * 到达 after->value 之后，after 为空时用建对象用的上下文。一次调用只带一个对象
 * 的段。成功时 *out_done 是完成点；返回时 CPU 是否已看到栅栏到达完成点、完成点
 * 由谁接住，按 flags 分三种，见 panvk_sparse_update。
 *
 * 参数不合（两个对象都给或都不给、对象不带稀疏位、图像区域不是驻留图像、
 * 绑定带元数据位）与换算核对不通过时写原因并返回 VK_ERROR_UNKNOWN；页表更新
 * 失败时按 panvk_sparse_update 返回。同一次调用里已完成的块不回滚。
 *
 * 同一个对象的绑定由调用方串行化；不同对象可以在不同线程上调用。调用方在对象
 * 销毁之前必须已经等到最后一次绑定的完成点（带 PANVK_SPARSE_BIND_QUEUED 时
 * 入口没有等，由调用方在销毁路径上等）。
 */
VkResult panvk_sparse_bind_after(struct panvk_device *dev,
                                 const struct panvk_sparse_bind_batch *batch,
                                 const struct panvk_sparse_sync_point *after,
                                 uint32_t flags, uint64_t *out_done);

/*
 * 把整个对象的段重复映射到 memory 的 [memory_offset, memory_offset + range)：
 * range 是 64 KiB 的整数倍且整除段长，memory_offset + range 不越过内存大小。
 * 一项页表更新覆盖整段，分配范围长度取 range。参数不合时写原因并返回
 * VK_ERROR_UNKNOWN；其余同 panvk_sparse_bind_after。
 */
VkResult panvk_sparse_bind_repeat_after(
   struct panvk_device *dev, struct panvk_buffer *buffer,
   struct panvk_image *image, VkDeviceMemory memory, uint64_t memory_offset,
   uint64_t range, const struct panvk_sparse_sync_point *after, uint32_t flags,
   uint64_t *out_done);

/*
 * 绑定队列取设备稀疏上下文（dev->sparse_mem.ctx，只给绑定队列用）：持它的锁，
 * 成功时 *out 是上下文、栅栏与当前点，调用方在同一线程上排完一次提交的工作后调
 * panvk_sparse_ctx_release 交回新的当前点并放锁。持锁期间只有别的绑定队列提交
 * 等这把锁；建对象与其他不带同步点的页表更新用另一个上下文与另一把锁，不等它。
 * 持锁期间不在 CPU 上等 GPU，也不取建对象上下文的锁。
 *
 * create 为真时没建过就建，建立失败按 panvk_sparse_update 的同一组返回码返回；
 * 为假时没建过返回 VK_NOT_READY（这时设备稀疏上下文上没有任何工作）。两种情况下
 * 已缓存的建立错误都原样返回。页表更新由调用方排序的设备没有设备稀疏上下文，写
 * 原因并返回 VK_ERROR_UNKNOWN。返回 VK_SUCCESS 以外的值时不持锁。
 */
VkResult panvk_sparse_ctx_acquire(struct panvk_device *dev, bool create,
                                  struct panvk_sparse_sync_point *out);

/*
 * 放掉 panvk_sparse_ctx_acquire 取得的锁。point 是这次排出的工作让栅栏到达的
 * 最高值（失败时是已排出部分的值），不小于取得时的当前点。
 */
void panvk_sparse_ctx_release(struct panvk_device *dev, uint64_t point);

/*
 * 逻辑设备销毁时拆两个稀疏上下文：先绑定队列的设备稀疏上下文，再建对象用的。
 * 各自建过时先 CPU 等它的当前点（上限 10 秒），再拆栅栏、拆上下文；两个各持各的
 * 锁，不同时持有。调用在放黑洞与拆 VM 之前，此后设备上不再有页表更新。绑定队列
 * 上下文的当前点之前可能还排着等应用信号量的 GPU 等待：Vulkan 要求销毁设备前
 * 队列上的工作都已完成，应用没有做到时等满上限后照样拆。
 */
void panvk_sparse_device_cleanup(struct panvk_device *dev);

#endif /* PAN_WDDM */

#endif
