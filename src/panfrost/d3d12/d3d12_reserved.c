/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 保留（平铺）资源的建立、销毁与每块的绑定目标（模块文档
 * rk3588gpu-win/docs/d3d12/tiled/reserved/）。
 *
 * 保留资源只占地址：运行时交下三种入参都留空的资源描述（堆描述、hHeap 与基资源
 * 都为空，开发板实测），资源本身没有分配，64 KiB 的块由应用经块映射映到普通堆
 * 的偏移上。本模块做四件事：
 *
 * 1. 判定与校验：层级为 0 时拒绝（运行时在层级 0 时本不交下，这是防御）；描述
 *    按 d3d12_tile_rules.h 的块形状与 d3d12_tile_space_init 的块号空间规则校验，
 *    格式与采样数按后端的稀疏格式查询校验；有打包级（按报出的层级的打包规则）
 *    的纹理数组大小不能大于 1。每个拒绝写出对象、字段、取值与原因。
 * 2. 稀疏对象：缓冲是 PanVK 的稀疏缓冲，二维纹理是稀疏驻留图像；经后端表的
 *    sparse_buffer_create / sparse_image_create 两项。
 * 3. 块号空间与绑定目标：标准级按标准块形状算，打包级来自 PanVK 的 mip 尾
 *    （NumPackedMips = MipLevels − 打包起点，每切片打包块数 = ceil(尾大小/64 KiB)）。
 *    PanVK 的稀疏驻留图像用 64 KiB 交错布局，mip 尾起点 P 是第一个宽或高不是块
 *    形状整数倍的级：层级 1 下 P 恒等于本层级规则的打包起点 R；层级 2 下 P ≤ R，
 *    可以早不止一级（例：640×640 R8G8B8A8_UNORM、块 128×128，层级 2 下 P = 1、
 *    R = 3）。P < R 时尾的起点、块形状与大小与规则算出的块对得上，就仍按 D3D12
 *    规则的块号空间建表，把尾内那些块按 64 KiB
 *    偏移逐块绑成不透明区间（否则会打包规则禁止打包的整数倍级）；对不上时按原因
 *    拒绝。每块的目标照 vkd3d-proton 的 d3d12_resource_init_sparse_info 记成缓冲
 *    区间、mip 尾区间或图像区域三类。
 * 4. 零页：每份资源一块 64 KiB、建立时清成 0 的驱动内嵌堆；整份资源绑到零页的
 *    偏移 0，之后映为 NULL 的块也绑回这里。
 * 5. 驻留表与零页清零（层级 2 的 NULL 块读 0 与 CheckAccessFullyMapped）：每份
 *    资源一张驻留表（d3d12_tile_residency.h）。映射表每次改写时在锁内记"表待写"
 *    （d3d12_reserved_residency_mark_locked），由改页表的那条队列在页表更新之后、
 *    提交锁内录一次小拷贝写进表（d3d12_reserved_residency_flush）；层级 2 时每次
 *    pfnExecuteCommandLists 交出之后，对本批可能写到（带可写标志，或被本批的命令
 *    列表记成拷贝、解析等入口的写目的）且有 NULL 块的资源在同一队列上把零页填回 0
 *    （d3d12_reserved_zero_pages_clear）。两者都是驱动自录的一段命令，经
 *    队列一侧的 d3d12_queue_internal_* 取命令缓冲、走与应用批同一个 queue_submit，
 *    完成点写回队列，并按队列记成资源销毁前要等的点。驻留表只由改页表的那条队列
 *    写：资源记下该由哪条队列写，别的队列的入口不代写。
 *
 * 零页的整份绑定不在建立入口里做。本驱动的 kmod 设备建在 D3D12 传输上，页表更新
 * 必须带某条 D3D12 队列的同步点（PanVK 一侧没有设备稀疏上下文，不带同步点的更新
 * 被拒绝），而 pfnCreateHeapAndResource 不带队列，应用可以在建任何队列之前建保留
 * 资源。做法照 vkd3d-proton 的"建立后在内部队列上初始化、此后所有队列的提交等它"
 * （libs/vkd3d/resource.c 的 d3d12_resource_create_reserved 一路）；本驱动没有内部
 * 队列，改为借下一个进入队列入口的那条 D3D12 队列：
 *
 * - 建立入口建好稀疏对象、块表与零页之后，把资源挂到设备上的"待做的零页绑定"
 *   链表，仍然返回 S_OK。段在绑定之前保持预留状态，GPU 不能访问它；应用要先经某条
 *   队列提交才能让 GPU 访问资源，那次提交的入口先执行绑定。
 * - 队列入口在提交锁内调 d3d12_reserved_run_pending：以这条队列当前的提交点为
 *   同步点，逐个资源先绑图像区域、再绑不透明区间，完成点写回这条队列，下一个
 *   信号点从完成点加一起。绑定失败而已排出一部分时，已排出部分的完成点同样写回。
 * - 绑定只排队：后端表的绑定项带 PANVK_SPARSE_BIND_QUEUED，页表更新排在同步点
 *   之后由系统在 GPU 上执行，PanVK 在本队列的上下文上 GPU 等完成点，CPU 不等。
 *   入口因此不会因本队列上排着的应用等待而阻塞。
 * - 别的队列：执行绑定期间一直持有设备上的链表锁，别的队列在锁上等到绑定排出。
 *   排出之后设备为执行绑定的队列记一条初始化点的记录（每条队列一条），按 0 超时
 *   查一次，已完成时摘掉。别的队列提交或改页表之前，对每条未完成的记录经后端表
 *   queue_gpu_wait_queue 在自己的上下文上 GPU 等那条队列的完成时间线到达记录的
 *   点，再把自己的时间线信号到下一个点：此后的提交排在等待之后，此后的页表更新
 *   以信号之后的点为同步点，也排在等待之后。每条队列对每一版记录只等一次
 *   （按记录的序号判）。应用自己改的映射跨队列由应用用栅栏同步（D3D12 的规则），
 *   驱动不加等待。视频上下文组的队列不执行绑定：解码与编码队列的最后一个点是
 *   段号，不是后端队列时间线上的点；带硬件单元的视频处理队列的最后一个点只来自
 *   伴随队列上的主线片段，组里 RGA3、IEP2 上下文的硬件段不在这条时间线上，这类
 *   队列也没有驱动自录命令的通道（写驻留表要用）。它们提交前在组的上下文上 GPU
 *   等这些点（解码与编码由视频执行器发，带硬件单元的视频处理队列由提交入口在
 *   伴随队列上发；d3d12_reserved_take_init_points 在锁内交出每条未完成的记录，
 *   视频后端表的 group_gpu_wait_queue 排出等待），每个上下文对每一版记录只等一次。
 * - 拆队列：每份资源记下的（队列，完成点）与设备上的初始化点记录都存着后端
 *   队列的指针。拆队列之前 d3d12_reserved_forget_queue 等到这些点完成，再在设备锁
 *   内清掉指向该队列的记录；读记录的路径在同一把锁内取记录并查点，所以"先拆
 *   队列、再销毁资源"不会访问已释放的队列。全部已建成的保留资源登记在设备的
 *   一张链表上，拆队列靠它找到每份资源的记录。
 *
 * 拆堆而借不到队列时（d3d12_tile_map_heap_destroy），映射到那个堆的资源也挂回这张
 * 链表：待做项因此是"按当前映射表整份绑定"，NULL 块绑零页、其余绑堆块；新建资源
 * 的表全为 NULL，结果与整份绑零页相同。那个堆的内存已在拆堆入口放掉（理由见
 * d3d12_tile_map_heap_destroy），本模块不记它。
 *
 * 销毁的次序：资源仍在链表上 → 摘下，不绑定；等销毁前要等的全部点（每条后端队列
 * 记一项，从没绑过时没有）→ 缓冲从设备的地址查找表注销 → 锁内拆稀疏对象、给各堆
 * 减计数 → 放零页 → 放块表与状态。
 * Windows 上 PanVK 销毁稀疏缓冲与稀疏图像时按预留起点整段释放，段里的映射随之放掉，页表不再指向零页，
 * 所以不再先解除绑定（不带队列的解绑在这类设备上不存在，带队列又没有队列可借）。
 * 这与"先解绑、再放零页"的一般次序不同，前提是拆稀疏对象在放零页之前。建立失败
 * 按同一次序收尾（此时没有绑过），运行时给的资源私有内存保持零值。
 *
 * 日志：拒绝与建成各写一行，行里是资源、描述字段、块数、打包级数与地址。绑定
 * 失败的原因由 PanVK 一侧写出（对象、操作下标、字段与取值），本模块补一行这批
 * 绑定的来历（入口名）与返回码。
 *
 * 文档：D12-TILE-RSVD
 */

#include "d3d12_reserved.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_device.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_sparse_backend.h"
#include "d3d12_format.h"
#include "d3d12_heap.h"
#include "d3d12_layout_rules.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"
#include "d3d12_texture_rules.h"
#include "d3d12_queue.h"
#include "d3d12_tile_residency.h"
#include "d3d12_tile_rules.h"
#include "d3d12_va_map.h"

/* 稀疏页表更新的段按 4 KiB 对齐（PanVK 一侧的 panvk_sparse_ops_check）。尾内
 * 最后一块按对齐后的有效长度绑，避免越过图像的预留段。 */
#define D3D12_RESERVED_PAGE_BYTES 4096ull

/* CPU 等完成点的上限：销毁资源与拆队列时的等待共用 10 s。这些等待只在销毁与
 * 拆除路径（应用须先让 GPU 用完资源与队列，合规的应用里总会完成）。超时写出资源、
 * 队列与点之后仍然继续，避免设备已移除时无限等待。 */
#define D3D12_RESERVED_WAIT_MS 10000u

/* 保留缓冲的 vk buffer 用途位：两个传输方向与存储缓冲。前端不引 Vulkan 头，
 * 取值与 VK_BUFFER_USAGE_TRANSFER_SRC/DST/STORAGE_BUFFER 相同；块映射与拷贝只需
 * 这几项，视图能作什么由 D3D12 的视图规则另行核对。 */
#define D3D12_RESERVED_BUFFER_USAGE 0x00000023u

/* 整份零页绑定的状态。建立过程中与建立失败时是 NONE（不在链表上）；建成后挂上
 * 设备的链表为 PENDING；某条队列执行过绑定后为 BOUND。 */
enum d3d12_reserved_init {
   D3D12_RESERVED_INIT_NONE = 0,
   D3D12_RESERVED_INIT_PENDING,
   D3D12_RESERVED_INIT_BOUND,
};

/* 一条后端队列上销毁前要等的点（d3d12_reserved 的 points）。 */
struct reserved_point {
   void *queue;
   uint64_t point;
};

/* 一份保留资源的全部状态。块表、零页的堆对象存储从运行时给的私有内存之外分配：
 * 私有内存只有 d3d12_resource_private_size() 字节。 */
struct d3d12_reserved {
   struct d3d12_device *dev;
   void *resource; /* 资源对象（运行时给的私有内存），日志用 */
   /* 零页绑定的状态与设备链表的前后项；三项都在设备的 reserved_lock 内读写。 */
   enum d3d12_reserved_init init_state;
   struct d3d12_reserved *init_next;
   struct d3d12_reserved *init_prev;
   /* 设备上"全部已建成的保留资源"链表的前后项（dev->reserved_all_head）；建立
    * 成功时挂上、销毁时摘下，在设备的 reserved_lock 内读写。 */
   struct d3d12_reserved *all_next;
   struct d3d12_reserved *all_prev;
   bool is_buffer;
   void *object; /* PanVK 的稀疏缓冲或稀疏驻留图像 */
   D3D12DDI_GPU_VIRTUAL_ADDRESS address;
   /* 缓冲在设备地址查找表里的条目（d3d12_va_map.h）：建成时登记、销毁稀疏缓冲之前
    * 注销；纹理与登记没有成功时为空。 */
   struct d3d12_va_map_entry *va_entry;
   struct d3d12_tile_space space;
   /* 图像：稀疏布局（块形状、mip 尾四项与每切片打包块数）与两段级数。 */
   struct d3d12_sparse_image_layout layout;
   unsigned image_levels;        /* 绑成图像区域的级数（这些级 < image_levels） */
   unsigned pack_start;          /* 打包级起点（D3D12 块号空间口径） */
   uint64_t tail_bytes;          /* 每切片 mip 尾的字节数（PanVK 回答） */
   uint64_t tail_standard_bytes; /* 尾内属于标准级的字节数（尾比规则早时非 0） */
   struct d3d12_reserved_target *targets;
   /* 映射表：每块一项，按块号记（堆，堆内块号），堆为空表示 NULL 映射（页表指向
    * 零页）。由块映射的两个队列入口在设备的 reserved_lock 内读写
    * （d3d12_tile_map.c），本模块只分配与放。 */
   struct d3d12_reserved_mapping *map;
   void *zero_storage; /* 零页内嵌堆的对象存储（16 字节对齐） */
   struct d3d12_heap *zero_heap;
   /* 销毁前要等的完成点：每条后端队列一项（队列，该队列上最后交出的页表更新、写
    * 驻留表或零页清零的点），按队列分别记、销毁时逐项都等。一条队列的点不覆盖另一
    * 条队列的点：写驻留表与清零页是驱动自己交的命令，应用不知道要同步它们，两条
    * 队列上都可能有在途的一份（reserved_note_point_locked）。points 为空、
    * point_count 为 0 表示没有要等的点。几项在设备的 reserved_lock 内读写：拆队列时
    * d3d12_reserved_forget_queue 在锁内摘掉指向该队列的项，读的一方在同一把锁内
    * 取项、查完成点，因此不会访问已拆的队列。 */
   struct reserved_point *points;
   unsigned point_count;
   unsigned point_capacity;
   /* 是因拆堆重新挂上待做链表的（已绑过一次）；在 reserved_lock 内读写。 */
   bool rebind;
   /* 驻留表（d3d12_tile_residency.h）：建立时建、拆稀疏对象之后放零页之前放。
    * residency_dirty 表示映射表改过、表里的字节还没有经队列写进去；
    * residency_queue 是该由哪条后端队列写：改页表的那条队列（写表要与它的页表更新
    * 同在一条时间线上，排在其后、排在它此后的提交之前），为空表示由执行整份重绑的
    * 那条队列写（拆堆借不到队列或绑回失败、资源挂回待做链表时）。writable 表示
    * 资源带渲染目标、深度模板或无序访问标志（零页可能被写）。几项与
    * pass_selected（一次队列内的驱动命令选中了本资源）都在 reserved_lock 内读写。 */
   struct d3d12_tile_residency *residency;
   void *residency_queue;
   bool residency_dirty;
   bool writable;
   bool pass_selected;
};

/* ---- 小工具 ---------------------------------------------------------------- */

static uint64_t
reserved_align_up(uint64_t value, uint64_t alignment)
{
   return (value + alignment - 1u) / alignment * alignment;
}

static D3D12DDI_HDEVICE
reserved_hdevice(struct d3d12_device *dev)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = dev;
   return hDevice;
}

/* 适配器一侧的开关快照与最终等级：OpenAdapter12 的同一次序（读开关、填硬件事实、
 * 两遍判定最终等级，判定取 d3d12_caps.c 的同一个函数，这里不写逐档判定的行）。
 * 设备对象不存适配器的快照，这里再算一次；读开关时 RK_D3D12_LEVEL 设了会再写一行上限说明，每台设备只在
 * 第一次取层级时算一次。 */
static void
reserved_adapter_state(const struct d3d12_caps_adapter_hw *hw,
                       struct d3d12_caps_switch_state *sw)
{
   d3d12_caps_read_switches(sw);
   sw->hw = *hw;
   d3d12_caps_level_compute(sw);
}

/* 这台设备的层级：与 pfnGetCaps 同一个判定（d3d12_tile_tier_verdict），稀疏特性改
 * 取设备后端的报告。
 * - 有适配器：先按适配器的输入判出 1006 的回答，再把稀疏特性换成后端
 *   sparse_features 的报告重判，取两者较小的一个；两者不同时写一行原因（运行时
 *   已按 1006 的回答使用平铺资源，设备做不到的那部分照样拒绝）。
 * - 没有适配器（编译设备、单测的设备）：没有 1006 的回答，按后端的报告判；功能
 *   等级与 mip 尾按未知，层级 2 不满足。 */
static D3D12DDI_TILED_RESOURCES_TIER
reserved_judge_tier(struct d3d12_device *dev)
{
   struct d3d12_caps_adapter_hw hw;
   struct d3d12_caps_switch_state sw;
   struct d3d12_tile_tier_inputs in;
   struct d3d12_tile_tier_result adapter_res;
   struct d3d12_tile_tier_result device_res;
   struct d3d12_sparse_features features;
   const bool have_adapter = d3d12_adapter_hw(dev->adapter, &hw);
   unsigned tier;

   memset(&adapter_res, 0, sizeof(adapter_res));
   if (have_adapter)
      reserved_adapter_state(&hw, &sw);
   d3d12_caps_tiled_tier_inputs(have_adapter ? &sw : NULL, &in);
   if (have_adapter)
      d3d12_tile_tier_verdict(&in, &adapter_res);

   memset(&features, 0, sizeof(features));
   in.features_known = dev->backend != NULL &&
                       dev->backend->sparse->sparse_features != NULL &&
                       dev->backend->sparse->sparse_features(dev, &features);
   in.sparse_binding = features.sparse_binding;
   in.sparse_residency_buffer = features.sparse_residency_buffer;
   in.sparse_residency_image_2d = features.sparse_residency_image_2d;
   in.residency_standard_2d_block_shape =
      features.residency_standard_2d_block_shape;
   in.filter_minmax = features.filter_minmax_single_component_formats;
   d3d12_tile_tier_verdict(&in, &device_res);

   tier = device_res.reported;
   if (have_adapter && adapter_res.reported != device_res.reported) {
      char key[96];

      if (adapter_res.reported < tier)
         tier = adapter_res.reported;
      snprintf(key, sizeof(key), "tier differs a%u d%u t1=%d t2=0x%x",
               adapter_res.reported, device_res.reported,
               (int)device_res.tier1_unmet, (unsigned)device_res.tier2_mask);
      d3d12_log_once("pfnCreateDevice", key,
                     "pfnCreateDevice: device %p: the tiled resources tier "
                     "from the backend sparse report is %u, the adapter "
                     "answered TiledResourcesTier=%u; tier %u is used for "
                     "reserved resources (backend: tier 1: %s; tier 2: %s)",
                     (void *)dev, device_res.reported, adapter_res.reported,
                     tier, d3d12_tile_tier_cond_text(device_res.tier1_unmet),
                     d3d12_tile_tier_cond_text(device_res.tier2_unmet));
   }
   return (D3D12DDI_TILED_RESOURCES_TIER)tier;
}

D3D12DDI_TILED_RESOURCES_TIER
d3d12_reserved_tiled_tier(struct d3d12_device *dev)
{
   LONG cached;
   D3D12DDI_TILED_RESOURCES_TIER tier;

   if (dev == NULL)
      return D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED;
   /* 每次提交都要看层级（零页清零只在层级 2 做），不每次重判：在这台设备上第一次
    * 读时定下，存进 dev->reserved_tier_cache（层级加 1，0 表示还没读）。两个线程
    * 同时第一次读时各判一次、写同一个值。 */
   cached = InterlockedCompareExchange(&dev->reserved_tier_cache, 0, 0);
   if (cached != 0)
      return (D3D12DDI_TILED_RESOURCES_TIER)(cached - 1);
   tier = reserved_judge_tier(dev);
   InterlockedExchange(&dev->reserved_tier_cache, (LONG)tier + 1);
   return tier;
}

/* ---- 格式查询 -------------------------------------------------------------- */

/* 一个格式与采样数能不能建稀疏驻留二维图像：后端查询接受，并且块形状与 D3D12
 * 规则算出的标准块形状相同。不通过时写 *out_reason，不写日志（调用方按自己的
 * 对象与字段写一行）。 */
static bool
reserved_sparse_format(struct d3d12_device *dev, enum pipe_format format,
                       unsigned sample_count, unsigned usage,
                       const struct d3d12_tile_shape_info *shape,
                       const char **out_reason)
{
   struct d3d12_sparse_format_props props;

   *out_reason = NULL;
   if (dev->backend == NULL || dev->backend->sparse->sparse_format_props == NULL) {
      *out_reason = "the backend has no sparse format query";
      return false;
   }
   if (dev->backend->sparse->sparse_format_props(dev, (uint32_t)format, sample_count,
                                         usage, &props) != S_OK) {
      *out_reason = "the sparse format query failed";
      return false;
   }
   if (!props.supported) {
      *out_reason = "the backend does not accept the format for sparse images";
      return false;
   }
   if (!props.standard) {
      *out_reason = "the sparse block shape is not the standard 2D block shape";
      return false;
   }
   if (props.granularity_width != shape->width ||
       props.granularity_height != shape->height ||
       props.granularity_depth != shape->depth) {
      *out_reason = "the sparse block shape differs from the standard block shape";
      return false;
   }
   return true;
}

/* TILED 位的判法照 vkd3d-proton 的格式支持查询（d3d12_device_get_format_support
 * 末段 [参考: ext-src/vkd3d-proton/libs/vkd3d/device.c:4446-4475]，层级为 0 时
 * 清掉这一位 [参考: ext-src/vkd3d-proton/libs/vkd3d/device.c:4155-4157]）：格式能
 * 作二维纹理、且后端对该格式的稀疏图像查询回答支持时报，否则不报。各类格式：
 * - 无类型母格式：取本驱动映射到的族内代表（R8G8B8A8_TYPELESS 取 R8G8B8A8_UNORM）
 *   去查，与 vkd3d-proton 取格式表里的 Vulkan 格式相同 [参考:
 *   ext-src/vkd3d-proton/libs/vkd3d/utils.c:77]。vkd3d-proton 的这一段不看格式
 *   是不是无类型，无类型格式照样报 TILED。格式能力模块"无类型母格式只报 DISPLAY
 *   与 MULTIPLANE_OVERLAY"一条的出处是 vkd3d-proton 对无类型格式不报渲染、着色器
 *   与缓冲用途 [参考: ext-src/vkd3d-proton/libs/vkd3d/device.c:4345-4353, 4382-4384]，
 *   不涉及 TILED，因此不据此排除。
 * - 颜色格式先按颜色一侧取 pipe 格式，取不到时再按深度一侧取，与 vkd3d-proton
 *   先查颜色格式表、查不到再取深度模板表的次序相同 [参考:
 *   ext-src/vkd3d-proton/libs/vkd3d/device.c:4325-4328]。R32_FLOAT、R16_UNORM 与
 *   R32_TYPELESS、R16_TYPELESS 因此按颜色格式查；D32_FLOAT 与 D16_UNORM 没有颜色
 *   一侧的格式，按深度格式本身（Z32_FLOAT、Z16_UNORM）查。
 * - 带模板的深度格式（R24G8 与 R32G8X24 两族）不报：d3d12_tile_shape 按规范
 *   5.9.2.5.1 拒绝；vkd3d-proton 按 Vulkan 的 aspect 不止一位排除其中两平面的格式。
 * - 压缩格式：块形状按 d3d12_tile_shape（BC1 与 BC4 是 512×256，其余 256×256），
 *   报不报看后端的回答，与 vkd3d-proton 相同。
 * - 视频格式一律不报（d3d12_tile_is_video_format）。vkd3d-proton 排除平面格式，
 *   单平面视频格式不在它的格式表里，查询返回失败，结果同样是不报。
 * 与 vkd3d-proton 不同之处：
 * - vkd3d-proton 只用 vkGetPhysicalDeviceImageFormatProperties2 带稀疏标志查一次；
 *   本驱动另要求后端的稀疏块形状是标准块形状、且与 D3D12 规则算出的块尺寸相同。
 *   原因：D3D12 的平铺资源按 64 KiB 标准块寻址，块尺寸不同时块号空间与绑定都对
 *   不上，这样的格式无法创建保留资源。
 * - vkd3d-proton 对 DXGI_FORMAT_UNKNOWN 与只能作缓冲的格式按 sparseResidencyBuffer
 *   报 TILED；本函数只回答二维纹理（保留缓冲的格式是 UNKNOWN，建保留缓冲时不查
 *   本函数），这两类格式不报。
 * - vkd3d-proton 排除它自己模拟的格式（is_emulated，例如在不支持 D24S8 的设备上
 *   改用 D32S8）；本驱动没有这类替换格式。 */
bool
d3d12_reserved_format_tiled(struct d3d12_device *dev, DXGI_FORMAT format)
{
   struct d3d12_tile_shape_info shape;
   struct d3d12_texture_rules_error err;
   const char *reason;
   enum pipe_format pipe;

   if (dev == NULL || d3d12_reserved_tiled_tier(dev) ==
                         D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED)
      return false;
   if (d3d12_tile_is_video_format(format))
      return false;
   if (!d3d12_tile_shape(format, 1u, D3D12DDI_RT_TEXTURE2D, &shape, &err))
      return false;

   pipe = d3d12_format_resource_pipe(format, false);
   if (pipe == PIPE_FORMAT_NONE)
      pipe = d3d12_format_resource_pipe(format, true);
   if (pipe == PIPE_FORMAT_NONE)
      return false;

   /* 用途取传输与采样两项：可作纹理的格式都支持它们，TILED 位只说明格式能不能
    * 作平铺纹理，与资源的标志无关。 */
   return reserved_sparse_format(
      dev, pipe, 1u,
      D3D12_IMAGE_USAGE_TRANSFER_SRC | D3D12_IMAGE_USAGE_TRANSFER_DST |
         D3D12_IMAGE_USAGE_SAMPLED, &shape, &reason);
}

unsigned
d3d12_reserved_tiled_quality_levels(struct d3d12_device *dev,
                                    DXGI_FORMAT format, unsigned sample_count,
                                    unsigned flags)
{
   struct d3d12_sparse_features features;

   if (sample_count == 1u)
      return 1u;

   if (sample_count != 4u) {
      d3d12_log_once("pfnCheckMultisampleQualityLevels", "tiled samples",
                     "pfnCheckMultisampleQualityLevels: format %u samples %u "
                     "flags 0x%x -> 0: tiled resources have quality levels only "
                     "for 1 and 4 samples",
                     (unsigned)format, sample_count, flags);
      return 0u;
   }

   if (!d3d12_reserved_format_tiled(dev, format)) {
      d3d12_log_once("pfnCheckMultisampleQualityLevels", "tiled format",
                     "pfnCheckMultisampleQualityLevels: format %u samples %u "
                     "flags 0x%x -> 0: the format has no tiled support (tier %u)",
                     (unsigned)format, sample_count, flags,
                     (unsigned)d3d12_reserved_tiled_tier(dev));
      return 0u;
   }

   if (dev->backend == NULL || dev->backend->sparse->sparse_features == NULL ||
       !dev->backend->sparse->sparse_features(dev, &features)) {
      d3d12_log_once("pfnCheckMultisampleQualityLevels", "tiled features",
                     "pfnCheckMultisampleQualityLevels: format %u samples %u "
                     "flags 0x%x -> 0: the sparse feature report is not available",
                     (unsigned)format, sample_count, flags);
      return 0u;
   }

   if (!features.sparse_residency_4_samples) {
      d3d12_log_once("pfnCheckMultisampleQualityLevels", "tiled 4 samples",
                     "pfnCheckMultisampleQualityLevels: format %u samples %u "
                     "flags 0x%x -> 0: PanVK reports sparseResidency4Samples=false, "
                     "a 4x sparse image cannot be created",
                     (unsigned)format, sample_count, flags);
      return 0u;
   }
   return 1u;
}

/* ---- 块号空间与每块的绑定目标 ---------------------------------------------- */

/* 规则算出的、某几级的块字节数（每切片）。level 由细到粗，各级的块数取 ceil。 */
static uint64_t
reserved_rule_bytes(uint64_t width, uint32_t height, unsigned first,
                    unsigned end, const struct d3d12_tile_shape_info *shape)
{
   uint64_t bytes = 0u;
   unsigned level;

   for (level = first; level < end; level++) {
      uint64_t w = d3d12_tile_mip_dim((uint32_t)width, level);
      uint32_t h = d3d12_tile_mip_dim(height, level);
      uint64_t wt = (w + shape->width - 1u) / shape->width;
      uint64_t ht = ((uint64_t)h + shape->height - 1u) / shape->height;

      bytes += wt * ht * D3D12_TILE_SIZE_BYTES;
   }
   return bytes;
}

/* 每切片 mip 尾在某一切片的字节起点。非单份尾按 PanVK 的层距；单份尾（所有
 * 切片共用一段尾）按每切片的尾大小顺排，与 vkd3d-proton 的 tile_index 口径相同。 */
static uint64_t
reserved_tail_slice_offset(const struct d3d12_reserved *r, uint32_t slice)
{
   if (r->layout.single_miptail)
      return (uint64_t)slice * r->tail_bytes;
   return (uint64_t)slice * r->layout.mip_tail_stride;
}

/* 按块号空间与两段级数填每块的绑定目标。image_levels 以下的级是图像区域；
 * [image_levels, pack_start) 的级在标准块号空间里，但数据在 PanVK 的 mip 尾内，
 * 按尾内 64 KiB 偏移绑成不透明区间；pack_start 起的级是打包级，同样在尾内。 */
static bool
reserved_targets_fill(struct d3d12_reserved *r)
{
   const struct d3d12_tile_space *space = &r->space;
   uint64_t packed_bytes;
   uint32_t slice, mip, y, x;

   r->targets = calloc((size_t)space->total_tiles, sizeof(*r->targets));
   if (r->targets == NULL)
      return false;
   /* 映射表与块表同长，建立时全为 NULL 映射（堆为空）；收尾与块表一起放。 */
   r->map = calloc((size_t)space->total_tiles, sizeof(*r->map));
   if (r->map == NULL)
      return false;

   if (r->is_buffer) {
      for (x = 0; x < space->total_tiles; x++) {
         r->targets[x].resource_offset = (uint64_t)x * D3D12_TILE_SIZE_BYTES;
         r->targets[x].size = D3D12_TILE_SIZE_BYTES;
      }
      return true;
   }

   packed_bytes = r->tail_bytes > r->tail_standard_bytes
                     ? r->tail_bytes - r->tail_standard_bytes
                     : 0u;

   for (slice = 0; slice < space->array_size; slice++) {
      for (mip = 0; mip < space->mip_levels; mip++) {
         const struct d3d12_tile_mip_info *m = &space->mips[mip];
         uint64_t tail_start = r->layout.mip_tail_offset +
                               reserved_tail_slice_offset(r, slice);

         if (m->is_packed) {
            uint32_t packed_start = slice * space->tiles_per_slice +
                                    space->standard_tiles_per_slice;
            uint32_t k;

            for (k = 0; k < space->packed_tiles_per_slice; k++) {
               struct d3d12_reserved_target *t = &r->targets[packed_start + k];
               uint64_t remaining = packed_bytes -
                                    (uint64_t)k * D3D12_TILE_SIZE_BYTES;

               t->resource_offset = tail_start + r->tail_standard_bytes +
                                    (uint64_t)k * D3D12_TILE_SIZE_BYTES;
               /* 最后一块按有效长度向上取到 4 KiB；前面的都是整块。 */
               t->size = reserved_align_up(remaining,
                                           D3D12_RESERVED_PAGE_BYTES);
               if (t->size > D3D12_TILE_SIZE_BYTES)
                  t->size = D3D12_TILE_SIZE_BYTES;
            }
            continue;
         }

         for (y = 0; y < m->height_in_tiles; y++) {
            for (x = 0; x < m->width_in_tiles; x++) {
               uint32_t index = y * m->width_in_tiles + x;
               uint32_t tile = slice * space->tiles_per_slice +
                               m->start_tile_in_slice + index;
               struct d3d12_reserved_target *t = &r->targets[tile];

               if (mip < r->image_levels) {
                  uint32_t px = x * r->layout.granularity_width;
                  uint32_t py = y * r->layout.granularity_height;

                  t->is_image = true;
                  t->mip_level = mip;
                  t->array_layer = slice;
                  t->offset_x = px;
                  t->offset_y = py;
                  t->width = m->width_texels - px;
                  t->height = m->height_texels - py;
                  if (t->width > r->layout.granularity_width)
                     t->width = r->layout.granularity_width;
                  if (t->height > r->layout.granularity_height)
                     t->height = r->layout.granularity_height;
               } else {
                  /* 规则的标准级，数据却在 PanVK 的尾里：尾内的块序与块号空间
                   * 的级序相同（x 先 y 后、级由细到粗）。 */
                  uint32_t tail_index =
                     m->start_tile_in_slice -
                     space->mips[r->image_levels].start_tile_in_slice + index;

                  t->resource_offset =
                     tail_start +
                     (uint64_t)tail_index * D3D12_TILE_SIZE_BYTES;
                  t->size = D3D12_TILE_SIZE_BYTES;
               }
            }
         }
      }
   }
   return true;
}

bool
d3d12_reserved_target(const struct d3d12_resource *resource, uint32_t tile,
                      struct d3d12_reserved_target *out)
{
   const struct d3d12_reserved *r = resource != NULL ? resource->reserved : NULL;

   if (r == NULL || out == NULL || tile >= r->space.total_tiles)
      return false;
   *out = r->targets[tile];
   return true;
}

/* ---- 绑定 ------------------------------------------------------------------ */

/* 把块表里选中的一类目标按映射表绑定，排在后端队列 queue 的 after 点之后：映射表
 * 里 NULL 的块绑零页（偏移 0），映到堆的块绑堆的内存对象加 64 KiB × 堆内块号。
 * image_only 为真只绑图像区域，为假只绑不透明区间；这一类没有目标时直接返回 S_OK、
 * *out_done 写 after，不调后端。失败时 *out_done 是后端交回的值：0 表示一块都
 * 没排出，非 0 是已排出部分的完成点（后端表 sparse_bind 的约定）；没调到后端就
 * 失败（内存不足）时为 0。what 是发起绑定的入口名，写进原因行与批的 what
 * 字段。数组在调用期间分配，返回前释放。调用方持设备的 reserved_lock（映射表与
 * 表里的堆在锁内有效：拆堆在同一把锁内把指向它的块改成 NULL）。 */
static HRESULT
reserved_bind(struct d3d12_reserved *r, bool image_only, void *queue,
              uint64_t after, const char *what, bool *out_called,
              uint64_t *out_done)
{
   void *zero_memory = d3d12_heap_memory(r->zero_heap);
   struct d3d12_sparse_opaque_bind *opaque = NULL;
   struct d3d12_sparse_image_bind *images = NULL;
   struct d3d12_sparse_bind batch;
   uint32_t need_opaque = 0u;
   uint32_t need_images = 0u;
   uint32_t opaque_count = 0u;
   uint32_t image_count = 0u;
   uint32_t i;
   HRESULT hr;

   *out_done = 0u;
   *out_called = false;
   for (i = 0; i < r->space.total_tiles; i++) {
      if (r->targets[i].is_image)
         need_images++;
      else
         need_opaque++;
   }
   if (image_only ? need_images == 0u : need_opaque == 0u) {
      *out_done = after;
      return S_OK;
   }

   if (need_images != 0u) {
      images = malloc((size_t)need_images * sizeof(*images));
      if (images == NULL) {
         d3d12_log_error("%s: reserved resource %p: no host memory for %u image "
                         "region binding(s) of %u tiles", what, r->resource,
                         need_images, r->space.total_tiles);
         return E_OUTOFMEMORY;
      }
   }
   if (need_opaque != 0u) {
      opaque = malloc((size_t)need_opaque * sizeof(*opaque));
      if (opaque == NULL) {
         free(images);
         d3d12_log_error("%s: reserved resource %p: no host memory for %u opaque "
                         "binding(s) of %u tiles", what, r->resource, need_opaque,
                         r->space.total_tiles);
         return E_OUTOFMEMORY;
      }
   }

   for (i = 0; i < r->space.total_tiles; i++) {
      const struct d3d12_reserved_target *t = &r->targets[i];
      const struct d3d12_reserved_mapping *m = &r->map[i];
      void *memory = zero_memory;
      uint64_t memory_offset = 0u;

      if (m->heap != NULL) {
         memory = d3d12_heap_memory(m->heap);
         memory_offset = (uint64_t)m->heap_tile * D3D12_TILE_SIZE_BYTES;
      }
      if (t->is_image) {
         if (!image_only)
            continue;
         images[image_count++] = (struct d3d12_sparse_image_bind){
            .memory = memory,
            .memory_offset = memory_offset,
            .mip_level = t->mip_level,
            .array_layer = t->array_layer,
            .offset_x = t->offset_x,
            .offset_y = t->offset_y,
            .offset_z = 0u,
            .width = t->width,
            .height = t->height,
            .depth = 1u,
         };
      } else {
         if (image_only)
            continue;
         opaque[opaque_count++] = (struct d3d12_sparse_opaque_bind){
            .resource_offset = t->resource_offset,
            .size = t->size,
            .memory = memory,
            .memory_offset = memory_offset,
         };
      }
   }

   batch = (struct d3d12_sparse_bind){
      .buffer = r->is_buffer ? r->object : NULL,
      .image = r->is_buffer ? NULL : r->object,
      .opaque = opaque,
      .opaque_count = opaque_count,
      .image_binds = images,
      .image_bind_count = image_count,
      .what = what,
   };

   *out_called = true;
   hr = r->dev->backend->sparse->sparse_bind(r->dev, queue, after, &batch, out_done);
   if (FAILED(hr)) {
      d3d12_log_error("%s: reserved resource %p: binding %u image region(s) and "
                      "%u opaque range(s) to %p (zero page) and the mapped "
                      "heaps on queue %p after point %llu failed (HRESULT "
                      "0x%08lx)", what, r->resource, image_count, opaque_count,
                      zero_memory, queue, (unsigned long long)after,
                      (unsigned long)hr);
   }

   free(opaque);
   free(images);
   return hr;
}

/* 按映射表整份绑定：先图像区域，再不透明区间（缓冲只有后一次），第二批排在
 * 第一批的完成点之后。新建的资源表全为 NULL，结果是整份绑到零页。成功时
 * *out_done 是最后一批的完成点（没有调后端时等于 after）。失败时 *out_done 是
 * 已排出部分的完成点：第二批失败而一块都没排出时取第一批的完成点（第一批调过
 * 后端时），两批都没排出时为 0。已经排出的部分留在页表里：再执行一次整份绑定
 * 时按同一张表重绑，结果相同。调用方持 reserved_lock。 */
static HRESULT
reserved_bind_table(struct d3d12_reserved *r, void *queue, uint64_t after,
                    const char *what, uint64_t *out_done)
{
   bool called;
   uint64_t first = 0u;
   uint64_t done;
   HRESULT hr;

   hr = reserved_bind(r, true, queue, after, what, &called, &done);
   if (FAILED(hr)) {
      *out_done = done;
      return hr;
   }
   if (called)
      first = done;
   hr = reserved_bind(r, false, queue, done, what, &called, &done);
   if (FAILED(hr)) {
      *out_done = done != 0u ? done : first;
      return hr;
   }
   *out_done = done;
   return S_OK;
}

/* ---- 待做的零页绑定（设备链表） ------------------------------------------ */

/* 链表的三项操作都要求调用方持有 dev->reserved_lock。挂上与摘下同时维护
 * reserved_init_busy 里"链表上的个数"那一部分。 */
static void
reserved_init_link(struct d3d12_device *dev, struct d3d12_reserved *r)
{
   r->init_prev = NULL;
   r->init_next = dev->reserved_init_head;
   if (dev->reserved_init_head != NULL)
      dev->reserved_init_head->init_prev = r;
   dev->reserved_init_head = r;
   r->init_state = D3D12_RESERVED_INIT_PENDING;
   InterlockedIncrement(&dev->reserved_init_busy);
}

static void
reserved_init_unlink(struct d3d12_device *dev, struct d3d12_reserved *r)
{
   if (r->init_prev != NULL)
      r->init_prev->init_next = r->init_next;
   else
      dev->reserved_init_head = r->init_next;
   if (r->init_next != NULL)
      r->init_next->init_prev = r->init_prev;
   r->init_next = NULL;
   r->init_prev = NULL;
   InterlockedDecrement(&dev->reserved_init_busy);
}

/* "全部已建成的保留资源"链表的挂上与摘下。调用方持有 dev->reserved_lock。 */
static void
reserved_all_link(struct d3d12_device *dev, struct d3d12_reserved *r)
{
   r->all_prev = NULL;
   r->all_next = dev->reserved_all_head;
   if (dev->reserved_all_head != NULL)
      dev->reserved_all_head->all_prev = r;
   dev->reserved_all_head = r;
}

static void
reserved_all_unlink(struct d3d12_device *dev, struct d3d12_reserved *r)
{
   /* 不在链表上（建立失败，或拆设备时已摘下）时不动作。 */
   if (r->all_prev == NULL && dev->reserved_all_head != r)
      return;
   if (r->all_prev != NULL)
      r->all_prev->all_next = r->all_next;
   else
      dev->reserved_all_head = r->all_next;
   if (r->all_next != NULL)
      r->all_next->all_prev = r->all_prev;
   r->all_next = NULL;
   r->all_prev = NULL;
}

/* ---- 初始化点的记录（dev->reserved_init_records） ------------------------ */

/* 以下各项都要求调用方持有 dev->reserved_lock。每条记录在 reserved_init_busy 里
 * 占 1。 */

/* queue 的记录下标；没有时返回 -1。 */
static int
reserved_init_record_find(const struct d3d12_device *dev, const void *queue)
{
   for (uint32_t i = 0; i < dev->reserved_init_count; i++) {
      if (dev->reserved_init_records[i].queue == queue)
         return (int)i;
   }
   return -1;
}

/* 摘掉第 i 条记录：末条挪进空位。 */
static void
reserved_init_record_remove(struct d3d12_device *dev, uint32_t i)
{
   dev->reserved_init_records[i] =
      dev->reserved_init_records[dev->reserved_init_count - 1u];
   dev->reserved_init_count--;
   InterlockedDecrement(&dev->reserved_init_busy);
}

/* 保证 queue 有一条记录的位置：已有记录或数组有空位时回真；扩一倍扩不出时回假，
 * 调用方在执行绑定之前据此返回 E_OUTOFMEMORY（资源留在链表上，下一次入口重试）。 */
static bool
reserved_init_record_reserve(struct d3d12_device *dev, const void *queue)
{
   struct d3d12_reserved_init_record *grown;
   uint32_t capacity;

   if (reserved_init_record_find(dev, queue) >= 0 ||
       dev->reserved_init_count < dev->reserved_init_capacity)
      return true;
   capacity = dev->reserved_init_capacity != 0u
                 ? dev->reserved_init_capacity * 2u
                 : 4u;
   grown = realloc(dev->reserved_init_records, (size_t)capacity * sizeof(*grown));
   if (grown == NULL)
      return false;
   dev->reserved_init_records = grown;
   dev->reserved_init_capacity = capacity;
   return true;
}

/* 写 queue 的记录：已有时点取两者中较大的一个，没有时新增一条（位置已由
 * reserved_init_record_reserve 保证）。序号每写一次加一，别的队列据此知道要重新
 * 等这条记录。 */
static void
reserved_init_record_set(struct d3d12_device *dev, void *queue, uint64_t point)
{
   int i = reserved_init_record_find(dev, queue);
   struct d3d12_reserved_init_record *rec;

   if (i < 0) {
      if (dev->reserved_init_count >= dev->reserved_init_capacity)
         return;
      i = (int)dev->reserved_init_count++;
      dev->reserved_init_records[i] = (struct d3d12_reserved_init_record){
         .queue = queue,
      };
      InterlockedIncrement(&dev->reserved_init_busy);
   }
   rec = &dev->reserved_init_records[i];
   if (point > rec->point)
      rec->point = point;
   rec->serial = ++dev->reserved_init_serial;
}

/* 摘掉全部记录并释放数组（拆设备时）。 */
static void
reserved_init_record_free_all(struct d3d12_device *dev)
{
   while (dev->reserved_init_count != 0u)
      reserved_init_record_remove(dev, dev->reserved_init_count - 1u);
   free(dev->reserved_init_records);
   dev->reserved_init_records = NULL;
   dev->reserved_init_capacity = 0u;
}

bool
d3d12_reserved_rebind_later_locked(struct d3d12_resource *resource)
{
   struct d3d12_reserved *r = resource != NULL ? resource->reserved : NULL;

   if (r == NULL)
      return false;
   if (r->init_state == D3D12_RESERVED_INIT_PENDING)
      return true;
   /* 正在销毁的资源（状态已是 NONE、稀疏对象还没拆）不挂：它随后拆稀疏对象，
    * 段里的映射随之放掉。 */
   if (r->init_state != D3D12_RESERVED_INIT_BOUND)
      return false;
   reserved_init_link(r->dev, r);
   r->rebind = true;
   return true;
}

/* 记下 queue 上销毁前要等的点 point（调用方持 reserved_lock 独占）。同一条队列上
 * 只留最大的点（一条时间线上后面的点完成时前面的也已完成）；别的队列的项不覆盖，
 * 只有它的点已完成时才让出位置。项不够时扩一倍；扩不出时写原因，改写第一项（那
 * 一项的点在销毁时不再等）。queue 为空或 point 为 0 时不记。 */
static void
reserved_note_point_locked(struct d3d12_reserved *r, void *queue,
                           uint64_t point)
{
   struct d3d12_device *dev = r->dev;
   unsigned i;

   if (queue == NULL || point == 0u)
      return;
   for (i = 0; i < r->point_count; i++) {
      if (r->points[i].queue != queue)
         continue;
      if (point > r->points[i].point)
         r->points[i].point = point;
      return;
   }
   /* 别的队列上已完成的项让出位置：拆队列时会摘掉它，这里先复用。 */
   if (dev->backend != NULL && dev->backend->queue_point_done != NULL) {
      for (i = 0; i < r->point_count; i++) {
         if (dev->backend->queue_point_done(dev, r->points[i].queue,
                                            r->points[i].point) == S_OK) {
            r->points[i].queue = queue;
            r->points[i].point = point;
            return;
         }
      }
   }
   if (r->point_count == r->point_capacity) {
      unsigned capacity = r->point_capacity != 0u ? r->point_capacity * 2u : 2u;
      struct reserved_point *grown =
         realloc(r->points, (size_t)capacity * sizeof(*grown));

      if (grown == NULL && r->point_count == 0u) {
         D3D12_LOG_ONCE("reserved point first record",
                        "reserved resource %p: no host memory for a completion "
                        "point record; point %llu of queue %p is not waited "
                        "before the resource is released", (void *)r->resource,
                        (unsigned long long)point, queue);
         return;
      }
      if (grown == NULL) {
         D3D12_LOG_ONCE("reserved point records",
                        "reserved resource %p: no host memory for %u completion "
                        "point record(s); point %llu of queue %p replaces point "
                        "%llu of queue %p, which is no longer waited before the "
                        "resource is released", (void *)r->resource, capacity,
                        (unsigned long long)point, queue,
                        (unsigned long long)r->points[0].point,
                        r->points[0].queue);
         r->points[0].queue = queue;
         r->points[0].point = point;
         return;
      }
      r->points = grown;
      r->point_capacity = capacity;
   }
   r->points[r->point_count].queue = queue;
   r->points[r->point_count].point = point;
   r->point_count++;
}

void
d3d12_reserved_note_bind_locked(struct d3d12_resource *resource,
                                void *backend_queue, uint64_t done)
{
   struct d3d12_reserved *r = resource != NULL ? resource->reserved : NULL;

   if (r == NULL)
      return;
   reserved_note_point_locked(r, backend_queue, done);
}

/* 进入入口的队列 queue 在执行绑定、提交或改页表之前处理初始化点的记录（调用方
 * 持锁）。逐条按 0 超时查点，已完成的摘掉。别的队列的记录未完成、且序号大于
 * *inout_seen（这条队列还没等过这一版记录）时，经后端表 queue_gpu_wait_queue 在
 * 本队列的上下文上 GPU 等那个点；后端随后把本队列的完成时间线信号到
 * *inout_point + 1，*inout_point 随之加一，本队列此后的提交与页表更新因此都排在
 * 那个点之后。本队列自己的记录不等：此后的工作在同一条时间线上排在完成点之后。
 * 全部处理完后 *inout_seen 取当前序号。入口不在 CPU 上等任何点。
 *
 * 每条队列对每一版记录只等一次：上下文按次序执行，等过之后进入这个上下文的
 * 工作都已排在等待之后；重复发等待只多一次内核调用与一项排队的等待。
 *
 * 查询或等待失败回其返回码，原因行已写出，*inout_seen 不变（下一次入口重新等）。 */
static HRESULT
reserved_init_gpu_wait(struct d3d12_device *dev, void *queue,
                       uint64_t *inout_point, uint64_t *inout_seen,
                       const char *entry)
{
   uint32_t i = 0u;

   while (i < dev->reserved_init_count) {
      const struct d3d12_reserved_init_record rec =
         dev->reserved_init_records[i];
      const uint64_t before = *inout_point;
      HRESULT hr = dev->backend->queue_point_done(dev, rec.queue, rec.point);

      if (hr == S_OK) {
         reserved_init_record_remove(dev, i);
         continue;
      }
      if (hr != S_FALSE) {
         d3d12_log_error("%s: queue %p: reading the zero-page binding point %llu "
                         "of queue %p failed (HRESULT 0x%08lx)", entry, queue,
                         (unsigned long long)rec.point, rec.queue,
                         (unsigned long)hr);
         return hr;
      }
      i++;
      if (rec.queue == queue || rec.serial <= *inout_seen)
         continue;
      hr = dev->backend->queue_gpu_wait_queue(dev, queue, rec.queue, rec.point,
                                              inout_point);
      if (FAILED(hr)) {
         d3d12_log_error("%s: queue %p: the GPU wait for the zero-page binding "
                         "point %llu of queue %p could not be issued (HRESULT "
                         "0x%08lx), this entry does not submit", entry, queue,
                         (unsigned long long)rec.point, rec.queue,
                         (unsigned long)hr);
         return hr;
      }
      d3d12_log_first(entry, "reserved init gpu wait",
                      "%s: queue %p waits on the GPU for the zero-page binding "
                      "point %llu of queue %p, its own point goes from %llu to "
                      "%llu", entry, queue, (unsigned long long)rec.point,
                      rec.queue, (unsigned long long)before,
                      (unsigned long long)*inout_point);
   }
   *inout_seen = dev->reserved_init_serial;
   return S_OK;
}

/* 执行待做绑定的整个过程持有 dev->reserved_lock，绑定不挪到锁外。挪到锁外要先
 * 在锁内摘下资源，而摘下之后、绑定排出之前资源不在任何待做链表上，也还没有
 * （队列，完成点）记录：
 *
 * - 另一个线程此时销毁这份资源（与本队列的提交互不相干，应用这样做合法）时，
 *   既看不到"待做"也看不到要等的点，会在绑定进行中拆掉稀疏对象与零页；
 * - 另一条队列此时提交时，初始化点的记录还没有写出，它不知道要等。
 *
 * 留在锁内时这两类调用方只是在锁上等到绑定排出，次序自然成立。绑定只排队，锁内
 * 不等待：后端表的两个绑定项在有队列时带 PANVK_SPARSE_BIND_QUEUED，页表更新以本
 * 队列的（内核上下文，完成时间线，当前点）为同步点排出，Flags.DoNotWait 为 0，
 * 系统在 GPU 上等同步点；PanVK 排出之后在同一上下文上 GPU 等完成点，CPU 不等。
 * 本队列上排着等"以后由 CPU 信号的栅栏"的 GPU 等待时，入口仍然返回。唯一可能
 * 阻塞的是系统的节流："When the number of queued update operations exceeds 128,
 * the calling thread will be blocked until the previous operations are processed
 * by the video memory manager."
 * [参考: ext-src/ms-ddi-updategpuva/nc-d3dumddi-pfnd3dddi_updategpuvirtualaddresscb.md:82] */
HRESULT
d3d12_reserved_run_pending(struct d3d12_device *dev, void *backend_queue,
                           uint64_t *inout_point, uint64_t *inout_seen,
                           const char *entry)
{
   unsigned bound = 0u;
   unsigned rebound = 0u;
   bool queued = false;
   uint64_t first_after;
   HRESULT hr;

   if (dev == NULL || inout_point == NULL || inout_seen == NULL ||
       entry == NULL) {
      D3D12_LOG_ONCE("run pending args",
                     "d3d12_reserved_run_pending: invalid argument: dev is %s, "
                     "inout_point is %s, inout_seen is %s, entry is %s, return "
                     "E_INVALIDARG (0x80070057)", dev == NULL ? "NULL" : "valid",
                     inout_point == NULL ? "NULL" : "valid",
                     inout_seen == NULL ? "NULL" : "valid",
                     entry == NULL ? "NULL" : "valid");
      return E_INVALIDARG;
   }
   /* 没有待做的绑定、也没有初始化点的记录时不取锁：每次提交都经过这里。 */
   if (InterlockedCompareExchange(&dev->reserved_init_busy, 0, 0) == 0)
      return S_OK;
   if (backend_queue == NULL || dev->backend == NULL ||
       dev->backend->sparse->sparse_bind == NULL ||
       dev->backend->queue_point_done == NULL ||
       dev->backend->queue_gpu_wait_queue == NULL) {
      d3d12_log_once(entry, "reserved run pending backend",
                     "%s: device %p: the pending zero-page bindings of reserved "
                     "resources cannot run: backend queue is %s, sparse bind is "
                     "%s, point query is %s, GPU wait on another queue is %s, "
                     "return E_FAIL (0x80004005)", entry, (void *)dev,
                     backend_queue == NULL ? "NULL" : "valid",
                     dev->backend == NULL || dev->backend->sparse->sparse_bind == NULL
                        ? "NULL"
                        : "valid",
                     dev->backend == NULL ||
                           dev->backend->queue_point_done == NULL
                        ? "NULL"
                        : "valid",
                     dev->backend == NULL ||
                           dev->backend->queue_gpu_wait_queue == NULL
                        ? "NULL"
                        : "valid");
      return E_FAIL;
   }

   AcquireSRWLockExclusive(&dev->reserved_lock);
   hr = reserved_init_gpu_wait(dev, backend_queue, inout_point, inout_seen,
                               entry);
   first_after = *inout_point;
   /* 记录的位置在绑定之前备好：绑定排出之后记录必须写得出，否则别的队列不知道
    * 要等。备不出时这一次不绑定，资源留在链表上，下一次入口重试。 */
   if (SUCCEEDED(hr) && dev->reserved_init_head != NULL &&
       !reserved_init_record_reserve(dev, backend_queue)) {
      d3d12_log_error("%s: queue %p: no host memory for the zero-page binding "
                      "point record (%u record(s) in use), the pending bindings "
                      "of reserved resources wait for the next entry, return "
                      "E_OUTOFMEMORY (0x8007000e)", entry, backend_queue,
                      dev->reserved_init_count);
      hr = E_OUTOFMEMORY;
   }

   while (SUCCEEDED(hr) && dev->reserved_init_head != NULL) {
      struct d3d12_reserved *r = dev->reserved_init_head;
      uint64_t done = 0u;

      hr = reserved_bind_table(r, backend_queue, *inout_point, entry, &done);
      /* 成功与失败同一处：已排出部分的完成点写回本队列。PanVK 一侧已把队列的
       * 下一个信号点推进到它，分页上下文也会把时间线信号到它，本队列下一次的
       * 信号值与同步点都要从它算起，否则信号值会重复或倒序。 */
      if (done > *inout_point)
         *inout_point = done;
      if (FAILED(hr)) {
         /* 失败的资源留在链表上：内存不足时下一次入口重试；其余失败由调用方按
          * 设备移除报告，此后的入口不再提交。已排出的部分记进资源，销毁时等它，
          * 并照样写初始化点的记录。 */
         if (done != 0u) {
            reserved_note_point_locked(r, backend_queue, done);
            queued = true;
         }
         break;
      }
      reserved_init_unlink(dev, r);
      r->init_state = D3D12_RESERVED_INIT_BOUND;
      reserved_note_point_locked(r, backend_queue, done);
      if (r->rebind)
         rebound++;
      r->rebind = false;
      bound++;
      queued = true;
   }

   if (queued) {
      HRESULT done;

      /* 写本队列的记录，再按 0 超时查一次：已完成时随即摘掉；没完成时留给别的
       * 队列在提交或改页表之前 GPU 等。 */
      reserved_init_record_set(dev, backend_queue, *inout_point);
      done = dev->backend->queue_point_done(dev, backend_queue, *inout_point);
      if (done == S_OK) {
         int i = reserved_init_record_find(dev, backend_queue);

         if (i >= 0)
            reserved_init_record_remove(dev, (uint32_t)i);
      }
   }
   ReleaseSRWLockExclusive(&dev->reserved_lock);

   if (bound != 0u)
      d3d12_log_first(entry,
                      rebound != 0u ? "reserved rebound"
                                    : "reserved zero pages bound",
                      "%s: queue %p: %u reserved resource(s) bound to their zero "
                      "pages after point %llu, done at point %llu (%u of them "
                      "rebound by their mapping tables because a heap they "
                      "mapped was destroyed)", entry, backend_queue, bound,
                      (unsigned long long)first_after,
                      (unsigned long long)*inout_point, rebound);

   return hr;
}

void
d3d12_reserved_device_finish(struct d3d12_device *dev)
{
   unsigned detached = 0u;
   unsigned live = 0u;

   if (dev == NULL)
      return;

   AcquireSRWLockExclusive(&dev->reserved_lock);
   while (dev->reserved_init_head != NULL) {
      struct d3d12_reserved *r = dev->reserved_init_head;

      reserved_init_unlink(dev, r);
      r->init_state = D3D12_RESERVED_INIT_NONE;
      detached++;
   }
   reserved_init_record_free_all(dev);
   /* 全部资源链表上的残留同样摘下：设备拆掉之后这些资源的销毁入口不该再来。 */
   while (dev->reserved_all_head != NULL) {
      reserved_all_unlink(dev, dev->reserved_all_head);
      live++;
   }
   ReleaseSRWLockExclusive(&dev->reserved_lock);

   if (detached != 0u || live != 0u)
      d3d12_log("pfnDestroyDevice: device %p: %u reserved resource(s) still "
                "alive, %u of them were still waiting for their zero-page "
                "binding; they are taken off the lists without binding (the "
                "resources must be destroyed before the device)", (void *)dev,
                live, detached);
}

void
d3d12_reserved_note_bind(struct d3d12_resource *resource, void *backend_queue,
                         uint64_t done)
{
   struct d3d12_reserved *r = resource != NULL ? resource->reserved : NULL;

   if (r == NULL)
      return;
   AcquireSRWLockExclusive(&r->dev->reserved_lock);
   reserved_note_point_locked(r, backend_queue, done);
   ReleaseSRWLockExclusive(&r->dev->reserved_lock);
}

/* 等某条队列上的一个点完成：时限内逐毫秒查一次（后端表只提供"点是否已完成"的
 * 查询）。返回 S_OK（已完成）、S_FALSE（超时）或查询失败的返回码。调用方保证
 * queue 在整个等待期间有效，且不持 dev->reserved_lock。只用于拆队列：应用须先
 * 让队列上的工作完成再拆它，合规的应用里这个等待总会完成。 */
static HRESULT
reserved_wait_point(struct d3d12_device *dev, void *queue, uint64_t point)
{
   unsigned long waited = 0u;

   for (;;) {
      HRESULT done = dev->backend->queue_point_done(dev, queue, point);

      if (done != S_FALSE || waited >= D3D12_RESERVED_WAIT_MS)
         return done;
      Sleep(1);
      waited++;
   }
}

void
d3d12_reserved_forget_queue(struct d3d12_device *dev, void *backend_queue,
                            bool skip_wait, const char *entry)
{
   struct d3d12_reserved *r;
   uint64_t last = 0u;
   unsigned cleared = 0u;
   bool referenced = false;
   HRESULT done;

   if (dev == NULL || backend_queue == NULL)
      return;
   if (entry == NULL)
      entry = "pfnDestroyCommandQueue";

   /* 1. 锁内找出指向这条队列的记录与其中最大的点。此后不会再有新记录指向它：
    *    记录只在这条队列自己的入口里写下，而拆队列与这条队列的其它入口不并发。 */
   AcquireSRWLockExclusive(&dev->reserved_lock);
   {
      int i = reserved_init_record_find(dev, backend_queue);

      if (i >= 0) {
         referenced = true;
         last = dev->reserved_init_records[i].point;
      }
   }
   for (r = dev->reserved_all_head; r != NULL; r = r->all_next) {
      unsigned i;

      /* 该由这条队列写的驻留表改为由下一条进入队列入口的队列写：这条队列不再
       * 有入口，表不能一直待写。 */
      if (r->residency_queue == backend_queue)
         r->residency_queue = NULL;
      for (i = 0; i < r->point_count; i++) {
         if (r->points[i].queue != backend_queue)
            continue;
         referenced = true;
         if (r->points[i].point > last)
            last = r->points[i].point;
      }
   }
   ReleaseSRWLockExclusive(&dev->reserved_lock);
   if (!referenced)
      return;

   /* 2. 锁外等最大的点：队列此时还没交给后端拆，查询它是安全的；不持锁是为了
    *    不让别的队列入口与资源销毁在这段等待上排队。设备已移除时不等（后端拆
    *    队列时同样跳过等待）。 */
   if (!skip_wait && last != 0u && dev->backend != NULL &&
       dev->backend->queue_point_done != NULL) {
      done = reserved_wait_point(dev, backend_queue, last);
      if (done != S_OK)
         d3d12_log_once(entry, "reserved forget queue wait",
                        "%s: queue %p: reserved resource completion point %llu "
                        "is %s (HRESULT 0x%08lx); the records that name this "
                        "queue are cleared anyway, because the queue is "
                        "released next", entry, backend_queue,
                        (unsigned long long)last,
                        done == S_FALSE ? "not completed in time"
                                        : "not readable",
                        (unsigned long)done);
   }

   /* 3. 锁内清掉记录。这些点都已完成（或设备已不再完成），记录的作用只是"销毁
    *    资源或别的队列提交前要等它"，清掉之后那些等待按"已完成"处理，次序不丢。
    *    读记录的一方（reserved_wait_bind、reserved_init_gpu_wait 与
    *    d3d12_reserved_take_init_points）在同一把锁内取记录、查点并发等待，所以这里
    *    清掉之后，任何路径都不会再用这条队列的指针。别的队列与视频上下文此前对这条
    *    队列的完成时间线发过的 GPU 等待，等的点都不大于第 2 步等到的点，拆这条队列
    *    之前已满足。 */
   AcquireSRWLockExclusive(&dev->reserved_lock);
   {
      int i = reserved_init_record_find(dev, backend_queue);

      if (i >= 0) {
         reserved_init_record_remove(dev, (uint32_t)i);
         cleared++;
      }
   }
   for (r = dev->reserved_all_head; r != NULL; r = r->all_next) {
      unsigned i = 0;

      /* 摘掉指向这条队列的项：末项挪进空位。 */
      while (i < r->point_count) {
         if (r->points[i].queue != backend_queue) {
            i++;
            continue;
         }
         r->points[i] = r->points[r->point_count - 1u];
         r->point_count--;
         cleared++;
      }
   }
   ReleaseSRWLockExclusive(&dev->reserved_lock);

   /* 每次拆队列至多一行，只在有记录指向它时写。 */
   d3d12_log("%s: queue %p: %u reserved resource completion point record(s) "
             "up to point %llu cleared before the queue is released", entry,
             backend_queue, cleared, (unsigned long long)last);
}

HRESULT
d3d12_reserved_take_init_points(struct d3d12_device *dev, uint64_t *inout_seen,
                                d3d12_reserved_init_wait_fn wait, void *ctx,
                                const char *entry)
{
   uint32_t i = 0u;
   bool pending;

   if (dev == NULL || inout_seen == NULL || wait == NULL || entry == NULL) {
      D3D12_LOG_ONCE("take init points args",
                     "d3d12_reserved_take_init_points: invalid argument: dev is "
                     "%s, inout_seen is %s, wait is %s, entry is %s, return "
                     "E_INVALIDARG (0x80070057)",
                     dev == NULL ? "NULL" : "valid",
                     inout_seen == NULL ? "NULL" : "valid",
                     wait == NULL ? "NULL" : "valid",
                     entry == NULL ? "NULL" : "valid");
      return E_INVALIDARG;
   }
   /* 没有待做的绑定、也没有记录时不取锁：每一批都经过这里。 */
   if (InterlockedCompareExchange(&dev->reserved_init_busy, 0, 0) == 0)
      return S_OK;
   if (dev->backend == NULL || dev->backend->queue_point_done == NULL) {
      d3d12_log_once(entry, "reserved take init points backend",
                     "%s: device %p: the zero-page binding points of reserved "
                     "resources cannot be read: the backend has no point query, "
                     "return E_FAIL (0x80004005)", entry, (void *)dev);
      return E_FAIL;
   }

   /* 视频队列不执行绑定，记录都属于 3D、计算或复制队列：未完成、且这个上下文
    * 还没等过这一版的，交给调用方在自己的上下文上 GPU 等。 */
   AcquireSRWLockExclusive(&dev->reserved_lock);
   while (i < dev->reserved_init_count) {
      const struct d3d12_reserved_init_record rec =
         dev->reserved_init_records[i];
      HRESULT hr = dev->backend->queue_point_done(dev, rec.queue, rec.point);

      if (hr == S_OK) {
         reserved_init_record_remove(dev, i);
         continue;
      }
      if (hr != S_FALSE) {
         ReleaseSRWLockExclusive(&dev->reserved_lock);
         d3d12_log_error("%s: reading the zero-page binding point %llu of queue "
                         "%p failed (HRESULT 0x%08lx), this video batch is not "
                         "submitted", entry, (unsigned long long)rec.point,
                         rec.queue, (unsigned long)hr);
         return hr;
      }
      i++;
      if (rec.serial <= *inout_seen)
         continue;
      hr = wait(ctx, rec.queue, rec.point);
      if (FAILED(hr)) {
         ReleaseSRWLockExclusive(&dev->reserved_lock);
         return hr;
      }
   }
   *inout_seen = dev->reserved_init_serial;
   pending = dev->reserved_init_head != NULL;
   ReleaseSRWLockExclusive(&dev->reserved_lock);

   if (pending)
      d3d12_log_once(entry, "reserved pending video queue",
                     "%s: a video queue does not run the pending zero-page "
                     "bindings of reserved resources (decode and encode queue "
                     "points are segment numbers; a video process queue's "
                     "points cover only its companion queue work, not its "
                     "hardware segments, and it has no driver command "
                     "buffers); they "
                     "wait for a 3D, compute or copy queue, which must submit "
                     "before a video queue accesses a newly created reserved "
                     "resource", entry);
   return S_OK;
}

/* 等销毁前要等的全部点（零页绑定、映射入口、写驻留表与清零页记下的各队列的点）。
 * 没有记录时不等；有记录时时限内逐毫秒查一次（后端表只提供"点是否已完成"的
 * 查询），各队列的点共用一个时限。每一次都在 dev->reserved_lock 内重新取记录
 * 再查：拆队列时 d3d12_reserved_forget_queue 在同一把锁内摘掉指向它的项，之后这里
 * 取不到那一项，不会访问已拆的队列。调用方不持锁，资源仍在"全部资源"链表上（拆
 * 队列据此找到它的记录）。失败与超时都写出资源、队列、点与返回码，销毁仍然继续。
 *
 * 这是销毁路径上保留的 CPU 等待：应用必须先让 GPU 用完资源再释放它，记下的点
 * 在合规的应用里总会完成。不等就拆稀疏对象时，仍在排队的页表更新会在段释放之后
 * 才执行。 */
static void
reserved_wait_bind(struct d3d12_reserved *r)
{
   struct d3d12_device *dev = r->dev;
   unsigned long waited = 0u;
   void *queue;
   uint64_t point;
   HRESULT done;

   for (;;) {
      unsigned i;

      AcquireSRWLockShared(&dev->reserved_lock);
      if (r->point_count == 0u) {
         ReleaseSRWLockShared(&dev->reserved_lock);
         return;
      }
      if (dev->backend == NULL || dev->backend->queue_point_done == NULL) {
         queue = r->points[0].queue;
         point = r->points[0].point;
         ReleaseSRWLockShared(&dev->reserved_lock);
         d3d12_log_once("pfnDestroyHeapAndResource", "no point query",
                        "pfnDestroyHeapAndResource: reserved resource %p: the "
                        "backend has no completion point query, the bind point "
                        "%llu of queue %p is not waited", (void *)r,
                        (unsigned long long)point, queue);
         return;
      }
      /* 取第一个还没完成（或查询失败）的点；全部完成时返回 S_OK。 */
      queue = NULL;
      point = 0u;
      done = S_OK;
      for (i = 0; i < r->point_count && done == S_OK; i++) {
         queue = r->points[i].queue;
         point = r->points[i].point;
         done = dev->backend->queue_point_done(dev, queue, point);
      }
      ReleaseSRWLockShared(&dev->reserved_lock);

      if (done == S_OK)
         return;
      if (done != S_FALSE) {
         d3d12_log_once("pfnDestroyHeapAndResource", "point query",
                        "pfnDestroyHeapAndResource: reserved resource %p: reading "
                        "bind point %llu of queue %p failed (HRESULT 0x%08lx), "
                        "the resource is released anyway", (void *)r,
                        (unsigned long long)point, queue, (unsigned long)done);
         return;
      }
      if (waited >= D3D12_RESERVED_WAIT_MS)
         break;
      Sleep(1);
      waited++;
   }

   d3d12_log_once("pfnDestroyHeapAndResource", "point timeout",
                  "pfnDestroyHeapAndResource: reserved resource %p: bind point "
                  "%llu of queue %p is not completed after %u ms, the resource is "
                  "released anyway", (void *)r, (unsigned long long)point, queue,
                  D3D12_RESERVED_WAIT_MS);
}

/* ---- 收尾 ------------------------------------------------------------------ */

/* 回收一份状态的资源：拆稀疏对象 → 放零页 → 放块表与状态。建立失败与销毁共用
 * 这一份次序；调用方已等过最后一个绑定完成点，资源也不在待做链表上。拆稀疏对象
 * 在放零页之前：Windows 上 PanVK 拆稀疏对象时整段释放预留，段里指向零页的映射
 * 随之放掉，之后零页才没有页表项指向它。调用方随后把资源对象清成零值。 */
/* 拆稀疏对象（Windows 上整段释放预留，段里的映射随之放掉）。已拆过时不动作。 */
static void
reserved_release_object(struct d3d12_reserved *r)
{
   struct d3d12_device *dev = r->dev;

   if (r->object != NULL && dev->backend != NULL) {
      if (r->is_buffer) {
         if (dev->backend->sparse->sparse_buffer_destroy != NULL)
            dev->backend->sparse->sparse_buffer_destroy(dev, r->object);
      } else if (dev->backend->sparse->sparse_image_destroy != NULL) {
         dev->backend->sparse->sparse_image_destroy(dev, r->object);
      }
   }
   r->object = NULL;
}

/* 销毁时按映射表给每个堆减计数：同一个堆的块一次减完（逐堆扫一遍表），映射表
 * 随之全改成 NULL。调用方持 reserved_lock 独占，稀疏对象已拆。 */
static void
reserved_unmap_heaps(struct d3d12_reserved *r, struct d3d12_resource *resource)
{
   uint32_t i, j;

   for (i = 0; r->map != NULL && i < r->space.total_tiles; i++) {
      struct d3d12_heap *heap = r->map[i].heap;
      uint32_t tiles = 0u;

      if (heap == NULL)
         continue;
      for (j = i; j < r->space.total_tiles; j++) {
         if (r->map[j].heap == heap) {
            r->map[j].heap = NULL;
            r->map[j].heap_tile = 0u;
            tiles++;
         }
      }
      d3d12_heap_tiles_remove(heap, resource, tiles);
   }
}

static void
reserved_teardown(struct d3d12_reserved *r)
{
   struct d3d12_device *dev = r->dev;
   D3D12DDI_HDEVICE hDevice = reserved_hdevice(dev);

   reserved_release_object(r);
   /* 驻留表在零页之前放：两者都只在拆稀疏对象之后才没有 GPU 访问（调用方已等
    * 过最后一次写表与清零的完成点）。 */
   d3d12_tile_residency_destroy(r->residency);
   r->residency = NULL;
   if (r->zero_heap != NULL) {
      D3D12DDI_HHEAP hHeap;

      memset(&hHeap, 0, sizeof(hHeap));
      hHeap.pDrvPrivate = r->zero_storage;
      d3d12_heap_destroy_embedded(hDevice, hHeap);
      r->zero_heap = NULL;
   }
   free(r->map);
   free(r->targets);
   free(r->points);
   free(r);
}

/* ---- 建立 ------------------------------------------------------------------ */

HRESULT
d3d12_reserved_create(struct d3d12_device *dev,
                      const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                      struct d3d12_resource *resource)
{
   struct d3d12_reserved *r;
   struct d3d12_tile_shape_info shape;
   struct d3d12_sparse_buffer_info buffer_info;
   struct d3d12_sparse_image_layout layout;
   struct d3d12_image_params params;
   struct d3d12_texture_rules_error err;
   D3D12DDI_TILED_RESOURCES_TIER tier;
   const char *why = NULL;
   unsigned flags = (unsigned)desc->Flags;
   unsigned mips, rule_packed, pack_start, packed_mips;
   uint32_t packed_tiles = 0u;
   SIZE_T heap_bytes = d3d12_heap_private_size();
   HRESULT hr;

   /* 1. 层级。运行时在层级 0 时不交下保留资源，这里只作防御。 */
   tier = d3d12_reserved_tiled_tier(dev);
   if (tier == D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED) {
      D3D12_LOG_ONCE("reserved tier",
                     "pfnCreateHeapAndResource: reserved resource %p rejected: "
                     "ResourceType=%u Width=%llu Format=%u Layout=%u Flags=0x%x: "
                     "the tiled resources tier is 0 on this device (the tier "
                     "verdict, see the TiledResourcesTier line of pfnGetCaps, "
                     "or RK_D3D12_TILED_TIER=0), return E_INVALIDARG "
                     "(0x80070057)",
                     (void *)resource, (unsigned)desc->ResourceType,
                     (unsigned long long)desc->Width, (unsigned)desc->Format,
                     (unsigned)desc->Layout, flags);
      return E_INVALIDARG;
   }
   if (dev->backend == NULL || dev->backend->sparse->sparse_buffer_create == NULL ||
       dev->backend->sparse->sparse_buffer_destroy == NULL ||
       dev->backend->sparse->sparse_image_create == NULL ||
       dev->backend->sparse->sparse_image_destroy == NULL ||
       dev->backend->sparse->sparse_image_layout == NULL ||
       dev->backend->sparse->sparse_bind == NULL ||
       dev->backend->sparse->sparse_format_props == NULL ||
       dev->backend->sparse->sparse_features == NULL) {
      D3D12_LOG_ONCE("reserved backend",
                     "pfnCreateHeapAndResource: reserved resource %p rejected: "
                     "ResourceType=%u Layout=%u: the backend table has no sparse "
                     "section", (void *)resource,
                     (unsigned)desc->ResourceType, (unsigned)desc->Layout);
      return E_FAIL;
   }

   /* 2. 布局。缓冲用行主序；二维纹理收"64 KB 平铺、未定交错"与"未指定"两种：
    * 开发板实测运行时在建资源入口给保留纹理交 Layout=0（UNDEFINED），而同一张
    * 纹理在分配信息入口上是 Layout=2（64KB_TILE_UNDEFINED_SWIZZLE），运行时在
    * 建资源这一步把平铺布局改写成了未指定。行主序与标准交错两种都拒绝。 */
   if (desc->ResourceType == D3D12DDI_RT_BUFFER) {
      if (desc->Layout != D3D12DDI_TL_ROW_MAJOR) {
         D3D12_LOG_ONCE("reserved buffer layout",
                        "pfnCreateHeapAndResource: reserved buffer %p rejected: "
                        "Layout=%u Width=%llu Flags=0x%x: a reserved buffer must "
                        "use D3D12DDI_TL_ROW_MAJOR, return E_INVALIDARG "
                        "(0x80070057)",
                        (void *)resource, (unsigned)desc->Layout,
                        (unsigned long long)desc->Width, flags);
         return E_INVALIDARG;
      }
   } else if (desc->ResourceType == D3D12DDI_RT_TEXTURE2D) {
      if (desc->Layout != D3D12DDI_TL_UNDEFINED &&
          desc->Layout != D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE) {
         D3D12_LOG_ONCE("reserved texture layout",
                        "pfnCreateHeapAndResource: reserved texture %p rejected: "
                        "Layout=%u Width=%llu Height=%u: a reserved 2D texture must "
                        "use D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE (the runtime "
                        "sends D3D12DDI_TL_UNDEFINED at this entry on the board), "
                        "return E_INVALIDARG (0x80070057)", (void *)resource,
                        (unsigned)desc->Layout,
                        (unsigned long long)desc->Width, desc->Height);
         return E_INVALIDARG;
      }
   } else {
      D3D12_LOG_ONCE("reserved dimension",
                     "pfnCreateHeapAndResource: reserved resource %p rejected: "
                     "ResourceType=%u Width=%llu Layout=%u: only buffers and 2D "
                     "textures can be reserved resources, and volume tiled "
                     "resources need the standard 3D tile shapes; the 64 KiB "
                     "interleaved layout of sparse resident images has WxHx1 "
                     "3D tiles, which differ from the D3D12 standard 3D tile "
                     "shapes, return E_INVALIDARG (0x80070057)",
                     (void *)resource, (unsigned)desc->ResourceType,
                     (unsigned long long)desc->Width, (unsigned)desc->Layout);
      return E_INVALIDARG;
   }

   /* 3. 标志：视频、受保护内容与加速结构位不收，同采访问与其余位照收。 */
   if ((flags & (unsigned)(D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY |
                           D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY |
                           D3D12DDI_RESOURCE_FLAG_0020_CONTENT_PROTECTION |
                           D3D12DDI_RESOURCE_FLAG_0088_RAYTRACING_ACCELERATION_STRUCTURE)) !=
       0u) {
      D3D12_LOG_ONCE("reserved flags",
                     "pfnCreateHeapAndResource: reserved resource %p rejected: "
                     "Flags=0x%x ResourceType=%u: video, protected content and "
                     "acceleration structure flags are not allowed on reserved "
                     "resources, return E_INVALIDARG (0x80070057)",
                     (void *)resource, flags, (unsigned)desc->ResourceType);
      return E_INVALIDARG;
   }

   /* 4. 块形状与空间规则。 */
   if (!d3d12_tile_shape(desc->Format, desc->SampleDesc.Count,
                         desc->ResourceType, &shape, &err)) {
      d3d12_log_once(__func__, err.reason,
                     "pfnCreateHeapAndResource: reserved resource %p rejected: "
                     "%s=%llu (%s); ResourceType=%u Format=%u SampleDesc.Count=%u "
                     "Width=%llu Height=%u, return E_INVALIDARG (0x80070057)",
                     (void *)resource, err.field, err.value, err.reason,
                     (unsigned)desc->ResourceType, (unsigned)desc->Format,
                     desc->SampleDesc.Count, (unsigned long long)desc->Width,
                     desc->Height);
      return E_INVALIDARG;
   }

   r = calloc(1, sizeof(*r) + 15u + heap_bytes);
   if (r == NULL) {
      d3d12_log_error("pfnCreateHeapAndResource: reserved resource %p: no host "
                      "memory for the state and the zero page (%llu bytes)",
                      (void *)resource,
                      (unsigned long long)(sizeof(*r) + heap_bytes));
      return E_OUTOFMEMORY;
   }
   r->dev = dev;
   r->resource = resource;
   r->is_buffer = desc->ResourceType == D3D12DDI_RT_BUFFER;
   r->zero_storage = (void *)(((uintptr_t)(r + 1) + 15u) & ~(uintptr_t)15u);

   if (r->is_buffer) {
      /* 缓冲的块是 64 KiB 字节区间，任何视图都从块里切；用途取传输与存储三项。 */
      hr = dev->backend->sparse->sparse_buffer_create(dev, D3D12_RESERVED_BUFFER_USAGE,
                                              desc->Width, &r->object,
                                              &buffer_info);
      if (FAILED(hr)) {
         d3d12_log_error("pfnCreateHeapAndResource: reserved buffer %p rejected: "
                         "Width=%llu Flags=0x%x: sparse buffer create failed "
                         "(HRESULT 0x%08lx)", (void *)resource,
                         (unsigned long long)desc->Width, flags,
                         (unsigned long)hr);
         goto fail;
      }
      r->address = buffer_info.address;

      if (!d3d12_tile_space_init(desc, &shape, 0u, 0u, &r->space, &err)) {
         /* 块号空间拒绝时返回 E_INVALIDARG：成功建出的稀疏缓冲由收尾拆掉，
          * 不能把稀疏缓冲建立留下的 S_OK 带回去。 */
         hr = E_INVALIDARG;
         D3D12_LOG_ONCE(err.reason,
                        "pfnCreateHeapAndResource: reserved buffer %p rejected: "
                        "%s=%llu (%s); Width=%llu, return E_INVALIDARG "
                        "(0x80070057)", (void *)resource, err.field, err.value,
                        err.reason, (unsigned long long)desc->Width);
         goto fail;
      }
   } else {
      /* 图像：建图像参数按描述的标志与视图格式换算。掩码这一项在稀疏图像的
       * 建立里不被读（PanVK 固定最优 tiling、不挂修饰符）。下面的拒绝都要先
       * 拆掉已建的稀疏对象，收尾的返回码统一取 E_INVALIDARG。 */
      hr = E_INVALIDARG;
      d3d12_layout_rules_image_params(desc, D3D12_IMAGE_LAYOUT_MASK_NO_AFBC,
                                      &params);
      /* 采样数：本驱动只收单采样。规范按后端格式属性读采样数的支持
       * （sparse_format_props 带 sample_count），但 PanVK 现在报
       * sparseResidency4Samples=false（稀疏多采样的 CTS 用例失败），4 倍采样的
       * 稀疏图像无法创建来，因此这一条无条件拒绝，与质量档入口对 4 倍采样回答 0
       * 的口径一致。PanVK 报告为真之后，放开点是这一条判断与下面
       * reserved_sparse_format 传入的 params.sample_count。 */
      if (params.sample_count != 1u) {
         D3D12_LOG_ONCE("reserved texture samples",
                        "pfnCreateHeapAndResource: reserved texture %p rejected: "
                        "Format=%u SampleDesc.Count=%u Width=%llu Height=%u: "
                        "sparse 2D images are single-sampled", (void *)resource,
                        (unsigned)desc->Format, desc->SampleDesc.Count,
                        (unsigned long long)desc->Width, desc->Height);
         goto fail;
      }
      if (!reserved_sparse_format(dev, params.format, params.sample_count,
                                  params.usage, &shape, &why)) {
         D3D12_LOG_ONCE("reserved sparse format",
                        "pfnCreateHeapAndResource: reserved texture %p rejected: "
                        "Format=%u SampleDesc.Count=%u Width=%llu Height=%u "
                        "MipLevels=%u: %s, return E_INVALIDARG (0x80070057)",
                        (void *)resource, (unsigned)desc->Format,
                        desc->SampleDesc.Count, (unsigned long long)desc->Width,
                        desc->Height, desc->MipLevels, why);
         goto fail;
      }
      /* 有打包级的平铺纹理，数组大小不能大于 1；"有打包级"按报出的层级各取一条：
       * - 层级 1："Tiled Resources with any mipmaps not a multiple of standard
       *   tile size in all dimensions are not allowed to have an array size
       *   larger than 1" [参考: ext-src/ms-win32-d3d11-tiled/tier-1.md；
       *   ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm 第 5.9.7.1.1 节]。
       * - 层级 2："Tiled resources with any mipmaps less than standard tile size
       *   in any dimension are not allowed to have an array size larger than 1"
       *   [参考: ext-src/ms-win32-d3d11-tiled/tier-2.md；
       *   D3D11_3_FunctionalSpec.htm 第 5.9.7.2 节]。
       * 两条与各层级的打包起点同一口径（d3d12_tile_first_packed：层级 1 从第一个
       * 不是块尺寸整数倍的级起，层级 2 从第一个有一维小于块尺寸的级起），在建稀疏
       * 对象之前判，不必再拆对象。 */
      if (desc->DepthOrArraySize > 1u) {
         const bool t2 = tier >= D3D12DDI_TILED_RESOURCES_TIER_2;
         unsigned arr_mips = d3d12_texture_rules_mip_levels(desc);
         unsigned arr_packed = d3d12_tile_first_packed(
            desc->Width, desc->Height, arr_mips, &shape,
            t2 ? D3D12DDI_TILED_RESOURCES_TIER_2
               : D3D12DDI_TILED_RESOURCES_TIER_1);

         if (arr_packed < arr_mips) {
            d3d12_log_once("pfnCreateHeapAndResource",
                           t2 ? "reserved tier 2 array" : "reserved tier 1 array",
                           "pfnCreateHeapAndResource: reserved texture %p "
                           "rejected: DepthOrArraySize=%u with %u packed mip "
                           "level(s) (MipLevels=%u, first packed level %u, "
                           "Width=%llu Height=%u, tile %ux%u) at tiled resources "
                           "tier %u: %s, return E_INVALIDARG (0x80070057)",
                           (void *)resource, desc->DepthOrArraySize,
                           arr_mips - arr_packed, arr_mips, arr_packed,
                           (unsigned long long)desc->Width, desc->Height,
                           shape.width, shape.height, (unsigned)tier,
                           t2 ? "tier 2 does not allow an array size larger "
                                "than 1 when any mip level is less than the "
                                "standard tile size in any dimension"
                              : "tier 1 does not allow an array size larger "
                                "than 1 when any mip level is not a multiple "
                                "of the standard tile size");
            goto fail;
         }
      }
      hr = dev->backend->sparse->sparse_image_create(dev, &params, &r->object,
                                             &r->address);
      if (FAILED(hr)) {
         d3d12_log_error("pfnCreateHeapAndResource: reserved texture %p rejected: "
                         "Width=%llu Height=%u MipLevels=%u Format=%u Flags=0x%x: "
                         "sparse image create failed (HRESULT 0x%08lx)",
                         (void *)resource, (unsigned long long)desc->Width,
                         desc->Height, desc->MipLevels, (unsigned)desc->Format,
                         flags, (unsigned long)hr);
         goto fail;
      }
      hr = dev->backend->sparse->sparse_image_layout(dev, r->object, &layout);
      if (FAILED(hr)) {
         d3d12_log_error("pfnCreateHeapAndResource: reserved texture %p rejected: "
                         "Width=%llu Height=%u MipLevels=%u: sparse image layout "
                         "query failed (HRESULT 0x%08lx)", (void *)resource,
                         (unsigned long long)desc->Width, desc->Height,
                         desc->MipLevels, (unsigned long)hr);
         goto fail;
      }
      /* 下面几条校验不通过时按 E_INVALIDARG 拒绝，对象已建，收尾要拆掉。 */
      hr = E_INVALIDARG;

      /* 5. mip 尾与规则的打包起点。规则的打包起点 R 按本层级算。PanVK 的 64 KiB
       * 交错布局下，尾起点 P 在层级 1 下恒等于 R；层级 2 下 P ≤ R，可以早不止
       * 一级（尾里还装着规则算作标准的 [P, R) 那几级；例：640×640
       * R8G8B8A8_UNORM、块 128×128，层级 2 下 P = 1、R = 3）。P > R（把规则
       * 允许打包的级留成标准）在这一布局下不出现，下面仍按 P 处理，留给尾起点
       * 更晚的后端。 */
      mips = d3d12_texture_rules_mip_levels(desc);
      rule_packed = d3d12_tile_first_packed(
         desc->Width, desc->Height, mips, &shape,
         tier >= D3D12DDI_TILED_RESOURCES_TIER_2
            ? D3D12DDI_TILED_RESOURCES_TIER_2
            : D3D12DDI_TILED_RESOURCES_TIER_1);

      if (layout.mip_tail_first_lod > mips) {
         D3D12_LOG_ONCE("reserved mip tail lod",
                        "pfnCreateHeapAndResource: reserved texture %p rejected: "
                        "MipLevels=%u Width=%llu Height=%u: the backend mip tail "
                        "starts at level %u, beyond the mip chain (tail offset "
                        "0x%llx size 0x%llx)", (void *)resource, mips,
                        (unsigned long long)desc->Width, desc->Height,
                        layout.mip_tail_first_lod,
                        (unsigned long long)layout.mip_tail_offset,
                        (unsigned long long)layout.mip_tail_size);
         goto fail;
      }
      if (layout.mip_tail_first_lod == mips && layout.mip_tail_size != 0u) {
         D3D12_LOG_ONCE("reserved mip tail size",
                        "pfnCreateHeapAndResource: reserved texture %p rejected: "
                        "MipLevels=%u Width=%llu Height=%u: the backend reports no "
                        "mip tail level (first lod %u = MipLevels) but a tail size "
                        "of 0x%llx", (void *)resource, mips,
                        (unsigned long long)desc->Width, desc->Height,
                        layout.mip_tail_first_lod,
                        (unsigned long long)layout.mip_tail_size);
         goto fail;
      }
      if (layout.mip_tail_first_lod < mips && layout.mip_tail_size == 0u) {
         D3D12_LOG_ONCE("reserved mip tail empty",
                        "pfnCreateHeapAndResource: reserved texture %p rejected: "
                        "MipLevels=%u Width=%llu Height=%u: the backend mip tail "
                        "starts at level %u but has size 0", (void *)resource,
                        mips, (unsigned long long)desc->Width, desc->Height,
                        layout.mip_tail_first_lod);
         goto fail;
      }
      if (layout.single_miptail && desc->DepthOrArraySize > 1u) {
         D3D12_LOG_ONCE("reserved single miptail",
                        "pfnCreateHeapAndResource: reserved texture %p rejected: "
                        "DepthOrArraySize=%u MipLevels=%u Width=%llu Height=%u: the "
                        "backend shares one mip tail across the array layers and "
                        "this driver does not map that layout",
                        (void *)resource, desc->DepthOrArraySize, mips,
                        (unsigned long long)desc->Width, desc->Height);
         goto fail;
      }

      r->layout = layout;
      r->tail_bytes = layout.mip_tail_size;
      r->image_levels = layout.mip_tail_first_lod;

      if (layout.mip_tail_first_lod < rule_packed) {
         /* 尾比规则早：尾里先是规则算作标准的那几级。核三条——块形状相等（上面
          * 的格式查询已核）、尾起点等于规则算出的该级起始块偏移、尾大小至少
          * 覆盖这些级的块。三条都成立时，那些级仍留在标准块号空间里，逐块按
          * 尾内的 64 KiB 偏移绑；不成立时按原因拒绝。 */
         unsigned p = layout.mip_tail_first_lod;
         uint64_t rule_offset = reserved_rule_bytes(desc->Width, desc->Height,
                                                    0u, p, &shape);
         uint64_t rule_bytes = reserved_rule_bytes(desc->Width, desc->Height,
                                                   p, rule_packed, &shape);

         r->tail_standard_bytes = rule_bytes;
         pack_start = rule_packed;
         if (layout.mip_tail_offset != rule_offset ||
             layout.mip_tail_size < rule_bytes ||
             (layout.mip_tail_size == rule_bytes && rule_packed < mips)) {
            D3D12_LOG_ONCE(
               "reserved mip tail mismatch",
               "pfnCreateHeapAndResource: reserved texture %p rejected: the "
               "backend mip tail does not match the rule: Width=%llu Height=%u "
               "MipLevels=%u Format=%u; tail first lod=%u, tail offset=0x%llx, "
               "tail size=0x%llx, rule first packed lod=%u, rule offset=0x%llx, "
               "rule size=0x%llx, return E_INVALIDARG (0x80070057)",
               (void *)resource, (unsigned long long)desc->Width, desc->Height,
               mips, (unsigned)desc->Format, layout.mip_tail_first_lod,
               (unsigned long long)layout.mip_tail_offset,
               (unsigned long long)layout.mip_tail_size, rule_packed,
               (unsigned long long)rule_offset, (unsigned long long)rule_bytes);
            goto fail;
         }
      } else {
         r->tail_standard_bytes = 0u;
         pack_start = layout.mip_tail_first_lod;
      }

      packed_mips = mips - pack_start;
      if (packed_mips > 0u) {
         uint64_t packed_bytes = r->tail_bytes - r->tail_standard_bytes;

         if (packed_bytes == 0u) {
            D3D12_LOG_ONCE("reserved packed tiles",
                           "pfnCreateHeapAndResource: reserved texture %p "
                           "rejected: MipLevels=%u pack start %u: the mip tail "
                           "(0x%llx bytes, 0x%llx standard) has no packed bytes",
                           (void *)resource, mips, pack_start,
                           (unsigned long long)r->tail_bytes,
                           (unsigned long long)r->tail_standard_bytes);
            goto fail;
         }
         packed_tiles = (uint32_t)((packed_bytes + D3D12_TILE_SIZE_BYTES - 1u) /
                                   D3D12_TILE_SIZE_BYTES);
      }
      r->pack_start = pack_start;
      if (!d3d12_tile_space_init(desc, &shape, packed_mips, packed_tiles,
                                 &r->space, &err)) {
         D3D12_LOG_ONCE(err.reason,
                        "pfnCreateHeapAndResource: reserved texture %p rejected: "
                        "%s=%llu (%s); Width=%llu Height=%u MipLevels=%u "
                        "NumPackedMips=%u NumTilesForPackedMips=%u, return "
                        "E_INVALIDARG (0x80070057)", (void *)resource, err.field,
                        err.value, err.reason, (unsigned long long)desc->Width,
                        desc->Height, mips, packed_mips, packed_tiles);
         goto fail;
      }
   }

   /* 6. 每块的绑定目标。 */
   if (!reserved_targets_fill(r)) {
      d3d12_log_error("pfnCreateHeapAndResource: reserved resource %p: no host "
                      "memory for %u tile target(s)", (void *)resource,
                      r->space.total_tiles);
      hr = E_OUTOFMEMORY;
      goto fail;
   }

   /* 7. 零页：64 KiB 驱动内嵌堆，建立时映射一次并清成 0。 */
   {
      D3D12DDI_HHEAP hHeap;
      void *zero_map = NULL;

      memset(&hHeap, 0, sizeof(hHeap));
      hHeap.pDrvPrivate = r->zero_storage;
      hr = d3d12_heap_create_embedded(
         reserved_hdevice(dev), hHeap, D3D12_TILE_SIZE_BYTES,
         "pfnCreateHeapAndResource", "reserved resource", resource, false,
         &zero_map);
      if (FAILED(hr)) {
         d3d12_log_error("pfnCreateHeapAndResource: reserved resource %p rejected: "
                         "the 64 KiB zero page was not created (HRESULT 0x%08lx)",
                         (void *)resource, (unsigned long)hr);
         goto fail;
      }
      r->zero_heap = (struct d3d12_heap *)r->zero_storage;
   }

   /* 7b. 驻留表：表头按块号空间写好，块字节全 0（与全 NULL 的映射表一致）。层级 1
    * 也建：着色器降级按辅助数组里的地址是否为 0 判断要不要查表。 */
   hr = d3d12_tile_residency_create(dev, &r->space, "pfnCreateHeapAndResource",
                                    resource, &r->residency);
   if (FAILED(hr))
      goto fail;
   r->writable =
      (flags & (unsigned)(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                          D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL |
                          D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS)) != 0u;

   /* 8. 填资源对象。保留资源没有分配、不在堆的资源链上。 */
   resource->type = desc->ResourceType;
   resource->desc = *desc;
   resource->size = (UINT64)r->space.total_tiles * D3D12_TILE_SIZE_BYTES;
   resource->offset = 0u;
   resource->address = r->address;
   resource->heap = NULL;
   resource->reserved = r;

   /* 8b. 缓冲登记进设备的地址查找表：立即写入、流输出与输入装配视图只给 GPU 地址，
    * 经这张表找到稀疏缓冲与偏移，写入口另取资源本身记写记录。区间长度取资源大小
    * （块数乘 64 KiB，稀疏缓冲按整块建、拷贝的越界判定用同一个界）。与堆的登记同一规则
    * （d3d12_va_map.h 文件头）：建成时登记、销毁稀疏缓冲之前注销；登记失败（条目
    * 内存不足）只写一行原因，资源仍然可用，只是按地址查不到。放在会失败的各步
    * 之后，收尾路径因此不必注销。纹理没有 GPU 地址，不登记。 */
   if (r->is_buffer) {
      r->va_entry = d3d12_va_map_register_reserved(
         &dev->va_map, r->address, resource->size, r->object, resource);
   }

   /* 9. 整份资源到零页的绑定记为待做：本入口没有队列，由下一个进入队列入口的
    * 那条队列执行（d3d12_reserved_run_pending）。同时登记进设备上的全部资源
    * 链表。挂上两张链表是最后一步，此后不再失败，收尾路径因此不必摘链。 */
   AcquireSRWLockExclusive(&dev->reserved_lock);
   reserved_all_link(dev, r);
   reserved_init_link(dev, r);
   if (r->writable)
      InterlockedIncrement(&dev->reserved_writable);
   ReleaseSRWLockExclusive(&dev->reserved_lock);

   d3d12_log("pfnCreateHeapAndResource: reserved %s %p created: Width=%llu "
             "Height=%u MipLevels=%u Format=%u Flags=0x%x, %u tile(s), "
             "%u packed mip(s) with %u tile(s) per slice, GPU address=0x%016llx, "
             "zero page %p (bound at the next queue entry), residency table "
             "at 0x%016llx",
             r->is_buffer ? "buffer" : "texture", (void *)resource,
             (unsigned long long)desc->Width, desc->Height,
             d3d12_texture_rules_mip_levels(desc), (unsigned)desc->Format, flags,
             r->space.total_tiles, r->space.num_packed_mips,
             r->space.packed_tiles_per_slice, (unsigned long long)r->address,
             (void *)r->zero_heap,
             (unsigned long long)d3d12_tile_residency_address(r->residency));
   return S_OK;

fail:
   reserved_teardown(r);
   memset(resource, 0, sizeof(*resource));
   return hr;
}

/* ---- 销毁 ------------------------------------------------------------------ */

void
d3d12_reserved_destroy(struct d3d12_device *dev,
                       struct d3d12_resource *resource)
{
   struct d3d12_reserved *r = resource != NULL ? resource->reserved : NULL;
   bool pending;
   bool never_bound;

   if (r == NULL)
      return;

   /* 状态里已记着设备，dev 只为与资源模块的接口一致。 */
   (void)dev;

   /* 先看零页绑定的状态：链表锁内摘下或确认已绑。某条队列正在执行绑定时，锁让
    * 本入口等到那一批完成，资源随后是 BOUND。 */
   AcquireSRWLockExclusive(&r->dev->reserved_lock);
   pending = r->init_state == D3D12_RESERVED_INIT_PENDING;
   if (pending)
      reserved_init_unlink(r->dev, r);
   never_bound = pending && !r->rebind;
   r->init_state = D3D12_RESERVED_INIT_NONE;
   ReleaseSRWLockExclusive(&r->dev->reserved_lock);

   /* 等销毁前要等的全部点（各队列各一项）。从没绑过的资源没有记录，立即返回；因
    * 拆堆重挂上链表的资源（pending 为真）绑过，仍要等。等待期间资源留在全部资源
    * 链表上，拆队列时能找到并清掉它的记录；等完再摘下。 */
   reserved_wait_bind(r);

   /* 先从地址查找表注销，再拆稀疏缓冲：注销之后别的线程的查找不再交出它与本资源
    * （堆的拆除同一次序）。在设备锁之外做，查找表的锁不与设备锁嵌套。 */
   d3d12_va_map_unregister(&r->dev->va_map, r->va_entry);
   r->va_entry = NULL;

   /* 锁内依次：摘下全部资源链表 → 拆稀疏对象（整段释放预留，页表不再指向任何堆
    * 与零页）→ 按映射表给每个堆减计数、摘反向记录。拆稀疏对象放在锁内、减计数
    * 之前：拆堆在同一把锁内按反向记录找资源，这样它看到的资源都还有稀疏对象可绑。
    * 拆稀疏对象只进 PanVK，不回到前端，不取别的前端锁。 */
   AcquireSRWLockExclusive(&r->dev->reserved_lock);
   reserved_all_unlink(r->dev, r);
   if (r->residency_dirty)
      InterlockedDecrement(&r->dev->reserved_residency_dirty);
   r->residency_dirty = false;
   if (r->writable)
      InterlockedDecrement(&r->dev->reserved_writable);
   r->writable = false;
   reserved_release_object(r);
   reserved_unmap_heaps(r, resource);
   ReleaseSRWLockExclusive(&r->dev->reserved_lock);
   reserved_teardown(r);
   resource->reserved = NULL;
   memset(resource, 0, sizeof(*resource));
   d3d12_log_first("pfnDestroyHeapAndResource", "reserved destroyed",
                   "pfnDestroyHeapAndResource: reserved resource %p destroyed "
                   "(%s; the sparse object was released before the zero page)",
                   (void *)resource,
                   never_bound ? "its zero-page binding was still pending"
                               : "after its last binding point");
}

/* ---- 驻留表的写入与零页清零 ---------------------------------------------- */

void
d3d12_reserved_residency_mark_locked(struct d3d12_resource *resource,
                                     void *backend_queue)
{
   struct d3d12_reserved *r = resource != NULL ? resource->reserved : NULL;

   if (r == NULL || r->residency == NULL)
      return;
   /* 已经待写、而记的是另一条队列时改记本次的队列：本次调用随即在这条队列上写表，
    * 写的是整份映射表（含前一次的改动）。两条队列不经同步地改同一资源的映射是
    * 应用的竞争，规范不定义其结果。 */
   r->residency_queue = backend_queue;
   if (r->residency_dirty)
      return;
   r->residency_dirty = true;
   InterlockedIncrement(&r->dev->reserved_residency_dirty);
}

enum reserved_pass {
   RESERVED_PASS_RESIDENCY,
   RESERVED_PASS_ZERO_PAGES,
};

/* 一次驱动自录的命令：全局屏障（之前的命令全部完成、写入可见）→ 各资源的写表
 * 或零页填充 → 全局屏障（之后的命令看到这些写入）。前一个屏障同时挡住"之前提交
 * 的着色器还在读表或写零页"与这次写入的先后；后一个让下一批的着色器读到新表与
 * 清零后的零页。 */
static HRESULT
reserved_pass_barrier(struct d3d12_device *dev, void *cmdbuf)
{
   return dev->backend->cmd->cmd_barrier(
      dev, cmdbuf, D3D12_CMD_STAGE_ALL_COMMANDS,
      D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE,
      D3D12_CMD_STAGE_ALL_COMMANDS,
      D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE);
}

/* 选中一份资源并把它的命令录进 cmdbuf（第一次选中时取命令缓冲、录前一个屏障）。
 * 返回 S_OK 或失败的返回码；失败时原因行已写出。调用方持 reserved_lock 与队列的
 * 提交锁。 */
static HRESULT
reserved_pass_record(struct d3d12_reserved *r, enum reserved_pass pass,
                     struct d3d12_queue *queue, const char *entry,
                     void **inout_cmdbuf)
{
   struct d3d12_device *dev = r->dev;
   HRESULT hr;

   if (*inout_cmdbuf == NULL) {
      hr = d3d12_queue_internal_begin_locked(queue, entry, inout_cmdbuf);
      if (FAILED(hr))
         return hr;
      hr = reserved_pass_barrier(dev, *inout_cmdbuf);
      if (FAILED(hr)) {
         d3d12_log_once(entry, "reserved pass barrier",
                        "%s: queue %p: recording the barrier before the driver "
                        "commands for reserved resources failed (HRESULT "
                        "0x%08lx)", entry, (void *)queue, (unsigned long)hr);
         return hr;
      }
   }
   if (pass == RESERVED_PASS_RESIDENCY)
      return d3d12_tile_residency_record(r->residency, *inout_cmdbuf, entry);

   {
      void *buffer = d3d12_heap_whole_buffer(dev, r->zero_heap);

      if (buffer == NULL || dev->backend->cmd->cmd_fill_buffer == NULL) {
         const bool no_entry = dev->backend->cmd->cmd_fill_buffer == NULL;
         /* 缓冲为空、后端缺入口与两者都有各用一个去重键。 */
         const char *key =
            buffer == NULL && no_entry
               ? "zero page fill backend: no zero page buffer and no "
                 "cmd_fill_buffer"
            : buffer == NULL ? "zero page fill backend: no zero page buffer"
                             : "zero page fill backend: no cmd_fill_buffer";

         d3d12_log_once(entry, key,
                        "%s: reserved resource %p: the zero page is not cleared: "
                        "zero page buffer is %s, cmd_fill_buffer is %s, return "
                        "E_FAIL (0x80004005)", entry, r->resource,
                        buffer == NULL ? "NULL" : "valid",
                        no_entry ? "NULL" : "valid");
         return E_FAIL;
      }
      hr = dev->backend->cmd->cmd_fill_buffer(dev, *inout_cmdbuf, buffer, 0u,
                                         D3D12_TILE_SIZE_BYTES, 0u);
      if (FAILED(hr))
         d3d12_log_once(entry, "zero page fill failed",
                        "%s: reserved resource %p: recording the 64 KiB fill of "
                        "zero page %p failed (HRESULT 0x%08lx)", entry,
                        r->resource, (void *)r->zero_heap, (unsigned long)hr);
      return hr;
   }
}

/* 本批的命令列表录制时是否把 r 记成了写目的（可提交对象的 reserved_writes）。按
 * 指针比较，不解引用记下的资源：每张列表的记录不多，逐项比较即可。 */
static bool
reserved_batch_wrote(const struct d3d12_reserved *r,
                     const D3D12DDI_HCOMMANDLIST *lists, UINT list_count)
{
   UINT i;
   uint32_t j;

   for (i = 0; i < list_count; i++) {
      const struct d3d12_queue_submittable *sub =
         (const struct d3d12_queue_submittable *)lists[i].pDrvPrivate;

      for (j = 0; j < sub->reserved_write_count; j++) {
         if (sub->reserved_writes[j] == r->resource)
            return true;
      }
   }
   return false;
}

/* 两种驱动命令共用的过程：在 reserved_lock 内逐份看全部已建成的资源，选中的录进
 * 同一张命令缓冲，一次交在 queue 上（排在它最后一个信号点之后，完成点写回队列）。
 * 写表只选该由本队列写或没有指定队列的资源；清零页选带可写标志或被本批
 * （lists）记成写目的的资源，逐份资源看一次，因此同一份只填一次。交出成功后：写表
 * 的资源把期望字节记为已交出、清掉"待写"；两种资源都把（本队列，完成点）记进销毁
 * 前要等的点（按队列分别记，不覆盖别的队列尚未完成的点）。失败时选中的资源保持
 * 原状（待写的留到下一次），回失败的返回码。 */
static HRESULT
reserved_pass_run(struct d3d12_device *dev, struct d3d12_queue *queue,
                  enum reserved_pass pass, const D3D12DDI_HCOMMANDLIST *lists,
                  UINT list_count, const char *entry)
{
   void *backend_queue = d3d12_queue_backend_queue(queue);
   struct d3d12_reserved *r;
   void *cmdbuf = NULL;
   unsigned selected = 0u;
   uint64_t point = 0u;
   HRESULT hr = S_OK;

   AcquireSRWLockExclusive(&dev->reserved_lock);
   for (r = dev->reserved_all_head; r != NULL; r = r->all_next) {
      r->pass_selected = false;
      /* 待做整份绑定的资源跳过：它的页表还没按映射表绑好，表要排在那次绑定之后
       * 写；零页也还没有页表项指向它。 */
      if (r->init_state != D3D12_RESERVED_INIT_BOUND || r->residency == NULL)
         continue;
      if (pass == RESERVED_PASS_RESIDENCY) {
         if (!r->residency_dirty)
            continue;
         /* 只写该由本队列写的表（或没有指定队列的）：表要与改它的页表更新在同一
          * 条时间线上。由别的队列代写时，那条队列可能还在等 GPU 栅栏，写表被拖到
          * 改页表的队列此后的着色器之后，着色器读到旧表（已映射改成 NULL 时把访问
          * 判为全部映射）。 */
         if (r->residency_queue != NULL && r->residency_queue != backend_queue)
            continue;
         if (!d3d12_tile_residency_prepare(r->residency, &r->space, r->map)) {
            /* 改过又改回：表里的字节已经是期望值。 */
            r->residency_dirty = false;
            r->residency_queue = NULL;
            InterlockedDecrement(&dev->reserved_residency_dirty);
            continue;
         }
      } else if ((!r->writable &&
                  !reserved_batch_wrote(r, lists, list_count)) ||
                 !d3d12_tile_residency_has_null(r->residency)) {
         continue;
      }
      hr = reserved_pass_record(r, pass, queue, entry, &cmdbuf);
      if (FAILED(hr))
         break;
      r->pass_selected = true;
      selected++;
   }

   if (SUCCEEDED(hr) && cmdbuf != NULL) {
      hr = reserved_pass_barrier(dev, cmdbuf);
      if (FAILED(hr))
         d3d12_log_once(entry, "reserved pass closing barrier",
                        "%s: queue %p: recording the barrier after the driver "
                        "commands for reserved resources failed (HRESULT "
                        "0x%08lx)", entry, (void *)queue, (unsigned long)hr);
   }
   if (cmdbuf != NULL) {
      if (SUCCEEDED(hr))
         hr = d3d12_queue_internal_submit_locked(queue, entry, &point);
      else
         d3d12_queue_internal_cancel_locked(queue);
   }

   for (r = dev->reserved_all_head; r != NULL; r = r->all_next) {
      if (!r->pass_selected)
         continue;
      r->pass_selected = false;
      if (FAILED(hr))
         continue;
      if (pass == RESERVED_PASS_RESIDENCY) {
         d3d12_tile_residency_commit(r->residency);
         r->residency_dirty = false;
         r->residency_queue = NULL;
         InterlockedDecrement(&dev->reserved_residency_dirty);
      }
      /* 按队列分别记：别的队列上尚未完成的点保留，销毁时都等。 */
      reserved_note_point_locked(r, backend_queue, point);
   }
   ReleaseSRWLockExclusive(&dev->reserved_lock);

   if (FAILED(hr)) {
      char key[64];

      snprintf(key, sizeof(key), "reserved pass %s failed 0x%08lx",
               pass == RESERVED_PASS_RESIDENCY ? "residency" : "zero pages",
               (unsigned long)hr);
      d3d12_log_once(entry, key,
                     "%s: queue %p: the driver commands that %s failed (HRESULT "
                     "0x%08lx)%s", entry, (void *)queue,
                     pass == RESERVED_PASS_RESIDENCY
                        ? "write the residency tables of reserved resources"
                        : "clear the zero pages of writable reserved resources",
                     (unsigned long)hr,
                     pass == RESERVED_PASS_RESIDENCY
                        ? ", the tables stay pending and are written at the "
                          "next queue entry"
                        : "");
   } else if (selected != 0u) {
      d3d12_log_first(entry,
                      pass == RESERVED_PASS_RESIDENCY ? "residency written"
                                                      : "zero pages cleared",
                      "%s: queue %p: %u reserved resource(s): %s, submitted at "
                      "point %llu", entry, (void *)queue, selected,
                      pass == RESERVED_PASS_RESIDENCY
                         ? "residency table bytes written after the page table "
                           "update"
                         : "64 KiB zero page filled with 0 after the batch",
                      (unsigned long long)point);
   }
   return hr;
}

HRESULT
d3d12_reserved_residency_flush(struct d3d12_device *dev,
                               struct d3d12_queue *queue, const char *entry)
{
   if (dev == NULL || queue == NULL)
      return E_INVALIDARG;
   if (entry == NULL)
      entry = "queue entry";
   /* 没有待写的表时不取锁：每次提交都经过这里。 */
   if (InterlockedCompareExchange(&dev->reserved_residency_dirty, 0, 0) == 0)
      return S_OK;
   return reserved_pass_run(dev, queue, RESERVED_PASS_RESIDENCY, NULL, 0u,
                            entry);
}

HRESULT
d3d12_reserved_zero_pages_clear(struct d3d12_device *dev,
                                struct d3d12_queue *queue,
                                const D3D12DDI_HCOMMANDLIST *lists,
                                UINT list_count, const char *entry)
{
   uint64_t recorded = 0u;
   UINT i;

   if (dev == NULL || queue == NULL || (lists == NULL && list_count != 0u))
      return E_INVALIDARG;
   if (entry == NULL)
      entry = "queue entry";
   /* 设备上没有带可写标志的保留资源、本批也没有记下写目的时不取锁：每次提交都经
    * 过这里。 */
   for (i = 0; i < list_count; i++)
      recorded += ((const struct d3d12_queue_submittable *)lists[i].pDrvPrivate)
                     ->reserved_write_count;
   if (recorded == 0u &&
       InterlockedCompareExchange(&dev->reserved_writable, 0, 0) == 0)
      return S_OK;
   /* 层级 1 的 NULL 块读写未定义，零页不必保持为 0。层级取本设备的判定
    * （d3d12_reserved_tiled_tier，与 pfnGetCaps 同一判定，在本设备上第一次读时
    * 定下）。层级低于 2 时命令列表也不记写目的。 */
   if (d3d12_reserved_tiled_tier(dev) < D3D12DDI_TILED_RESOURCES_TIER_2)
      return S_OK;
   return reserved_pass_run(dev, queue, RESERVED_PASS_ZERO_PAGES, lists,
                            list_count, entry);
}

/* 视频列表的立即写入录在伴随段里，伴随段由视频执行器交在伴随队列上；视频队列没有
 * 驱动自录命令的通道（d3d12_queue_internal_begin_locked 拒绝视频上下文组的队列），
 * 交出之后再清不能排在此后各上下文的工作之前。因此清零录在写入的同一张命令缓冲
 * 里：屏障让写入先完成，填充之后的屏障让这一段此后的命令读到 0；此后开的段都排在
 * 这一段完成（Q）之后。零页是驱动的内存，块已映射到堆时填它也不影响应用的数据，
 * 所以不按录制时的映射表判断有没有 NULL 块。零页在资源建立时建好、销毁时才放，
 * 读它不取锁。 */
HRESULT
d3d12_reserved_record_zero_page_clear(struct d3d12_device *dev, void *cmdbuf,
                                      const struct d3d12_resource *const *resources,
                                      uint32_t count, const char *entry)
{
   uint32_t i;
   HRESULT hr;

   if (entry == NULL)
      entry = "pfnWriteBufferImmediate";
   if (count == 0u)
      return S_OK;
   if (dev == NULL || cmdbuf == NULL || resources == NULL) {
      D3D12_LOG_ONCE("record zero page clear args",
                     "%s: the zero pages are not cleared: dev is %s, cmdbuf is "
                     "%s, resources is %s (%u resource(s)), return E_INVALIDARG "
                     "(0x80070057)", entry, dev == NULL ? "NULL" : "valid",
                     cmdbuf == NULL ? "NULL" : "valid",
                     resources == NULL ? "NULL" : "valid", (unsigned)count);
      return E_INVALIDARG;
   }
   if (d3d12_reserved_tiled_tier(dev) < D3D12DDI_TILED_RESOURCES_TIER_2)
      return S_OK;
   if (dev->backend == NULL || dev->backend->cmd->cmd_barrier == NULL ||
       dev->backend->cmd->cmd_fill_buffer == NULL) {
      d3d12_log_once(entry, "record zero page clear backend",
                     "%s: the zero pages are not cleared: cmd_barrier is %s, "
                     "cmd_fill_buffer is %s, return E_FAIL (0x80004005)", entry,
                     dev->backend == NULL || dev->backend->cmd->cmd_barrier == NULL
                        ? "NULL"
                        : "valid",
                     dev->backend == NULL || dev->backend->cmd->cmd_fill_buffer == NULL
                        ? "NULL"
                        : "valid");
      return E_FAIL;
   }

   hr = reserved_pass_barrier(dev, cmdbuf);
   for (i = 0; SUCCEEDED(hr) && i < count; i++) {
      const struct d3d12_reserved *r =
         resources[i] != NULL ? resources[i]->reserved : NULL;
      void *buffer;

      if (r == NULL)
         continue;
      buffer = d3d12_heap_whole_buffer(dev, r->zero_heap);
      if (buffer == NULL) {
         d3d12_log_once(entry, "record zero page clear buffer",
                        "%s: reserved resource %p: the zero page is not "
                        "cleared: zero page %p has no buffer, return E_FAIL "
                        "(0x80004005)", entry, (const void *)resources[i],
                        (void *)r->zero_heap);
         return E_FAIL;
      }
      hr = dev->backend->cmd->cmd_fill_buffer(dev, cmdbuf, buffer, 0u,
                                         D3D12_TILE_SIZE_BYTES, 0u);
      if (FAILED(hr))
         d3d12_log_once(entry, "record zero page clear fill",
                        "%s: reserved resource %p: recording the 64 KiB fill of "
                        "zero page %p after the write failed (HRESULT 0x%08lx)",
                        entry, (const void *)resources[i], (void *)r->zero_heap,
                        (unsigned long)hr);
   }
   if (SUCCEEDED(hr))
      hr = reserved_pass_barrier(dev, cmdbuf);
   if (FAILED(hr))
      d3d12_log_once(entry, "record zero page clear barrier",
                     "%s: recording the zero-page clear of %u reserved "
                     "resource(s) after the write failed (HRESULT 0x%08lx)",
                     entry, (unsigned)count, (unsigned long)hr);
   return hr;
}

uint64_t
d3d12_reserved_residency_address(const struct d3d12_resource *resource)
{
   const struct d3d12_reserved *r = resource != NULL ? resource->reserved : NULL;

   return r != NULL ? d3d12_tile_residency_address(r->residency) : 0u;
}

const struct d3d12_tile_residency *
d3d12_reserved_residency(const struct d3d12_resource *resource)
{
   const struct d3d12_reserved *r = resource != NULL ? resource->reserved : NULL;

   return r != NULL ? r->residency : NULL;
}

/* ---- 查询 ------------------------------------------------------------------ */

bool
d3d12_reserved_is(const struct d3d12_resource *resource)
{
   return resource != NULL && resource->reserved != NULL;
}

const struct d3d12_tile_space *
d3d12_reserved_space(const struct d3d12_resource *resource)
{
   return d3d12_reserved_is(resource) ? &resource->reserved->space : NULL;
}

bool
d3d12_reserved_mip_packing(const struct d3d12_resource *resource,
                           uint32_t *out_packed_mips, uint32_t *out_tile_count)
{
   const struct d3d12_reserved *r = resource != NULL ? resource->reserved : NULL;

   if (r == NULL || out_packed_mips == NULL || out_tile_count == NULL)
      return false;
   *out_packed_mips = r->space.num_packed_mips;
   *out_tile_count = r->space.packed_tiles_per_slice;
   return true;
}

void *
d3d12_reserved_zero_page(const struct d3d12_resource *resource,
                         uint64_t *out_offset)
{
   const struct d3d12_reserved *r = resource != NULL ? resource->reserved : NULL;

   if (out_offset != NULL)
      *out_offset = 0u;
   if (r == NULL || r->zero_heap == NULL)
      return NULL;
   return d3d12_heap_memory(r->zero_heap);
}

struct d3d12_reserved_mapping *
d3d12_reserved_mappings(struct d3d12_resource *resource, uint32_t *out_count)
{
   struct d3d12_reserved *r = resource != NULL ? resource->reserved : NULL;

   if (out_count != NULL)
      *out_count = 0u;
   if (r == NULL || r->map == NULL)
      return NULL;
   if (out_count != NULL)
      *out_count = r->space.total_tiles;
   return r->map;
}

void *
d3d12_reserved_object(const struct d3d12_resource *resource,
                      bool *out_is_buffer)
{
   const struct d3d12_reserved *r = resource != NULL ? resource->reserved : NULL;

   if (r == NULL || r->object == NULL || out_is_buffer == NULL)
      return NULL;
   *out_is_buffer = r->is_buffer;
   return r->object;
}
