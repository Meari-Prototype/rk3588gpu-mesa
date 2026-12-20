/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 假的后端表：五步各建一个哨兵指针填进设备对象（第五步的布局不在设备对象里）、
 * 各记一条记录，逆操作再各记一条；内存一节（导入、打开、释放、映射、解除映射、
 * 建缓冲、拆缓冲、让出、收回）与着色器四项（建布局、拆布局、编译、销毁着色器）各记一条
 * 调用记录，交回内存对象、缓冲、CPU 地址与着色器对象的哨兵，并写进记录。判据与
 * 用具见 d3d12_fake_backend.h。
 *
 * 与真的后端表同一约定：物理设备那一步成功之后，kmod 设备交给物理设备
 * （dev->kmod_device 置空），因此 kmod:destroy 那一条不再销毁任何东西，只释放
 * 传输上下文的位置留给真的实现。
 *
 * 未释放计数：kmod 设备、内部物理设备与内部逻辑设备三步建出来的对象各按
 * d3d12_device_live_add 记一笔，逆操作按 d3d12_device_live_remove 减一笔（内部实例
 * 与内部绑定布局不记）。逆操作只在对应那一步建成过之后才减，否则失败路径上无条件
 * 调的五条逆操作会把没建过的对象也减掉。三类的分配对应关系：kmod 设备一个上下文，
 * 内部物理设备一个同步对象，内部逻辑设备一个分配。着色器对象由编译入口加一笔、
 * 销毁入口减一笔。
 */
// 文档：D12-TEST-UNIT

#include "d3d12_fake_backend.h"

#include "d3d12_caps_rules.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_rt_rules.h"
#include "d3d12_shader_comment.h"
#include "d3d12_video_backend.h"

#include "d3d12_layout_rules.h"
#include "d3d12_pipeline_gfx.h"

#include "../lib/kmod/pan_wddm_shared_desc.h"
#include "../lib/kmod/pan_wddm_markers.h"

#include "util/format/u_format.h"
#include "util/simple_mtx.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static const char *steps[D3D12_FAKE_BACKEND_STEPS];
static int step_count;

static uint64_t reserve_address[D3D12_FAKE_BACKEND_RESERVES];
static uint64_t reserve_size[D3D12_FAKE_BACKEND_RESERVES];
static int reserve_count;

/* 内存一节的记录。上限之外的调用只把条数加一，不再记录。 */
static struct d3d12_fake_backend_memory_call
   memory_calls[D3D12_FAKE_BACKEND_MEMORY_CALLS];
static int memory_call_count;

/* 分配日志属主一项的记录。与内存调用共用序号，用例据此核对它在放掉内存对象之前
 * 还是之后。这一项不进调用步骤表。 */
static struct d3d12_fake_backend_owner_call
   owner_calls[D3D12_FAKE_BACKEND_OWNER_CALLS];
static int owner_call_count;
static uint32_t call_seq;

/* 着色器四项的记录（编译与销毁着色器各一条）。上限之外的调用只把条数加一。 */
static struct d3d12_fake_backend_shader_call
   shader_calls[D3D12_FAKE_BACKEND_SHADER_CALLS];
static int shader_call_count;

/* 图形着色器两项的记录（两段一起编译与成对销毁各一条）。上限之外的调用只把条数
 * 加一。 */
static struct d3d12_fake_backend_gfx_shader_call
   gfx_shader_calls[D3D12_FAKE_BACKEND_GFX_SHADER_CALLS];
static int gfx_shader_call_count;

/* 队列三项的记录。三项从多个线程调用（同一队列的提交由前端串行化，不同队列
 * 可以并行），因此记录与计数都在 queue_lock 内改。 */
static struct d3d12_fake_backend_queue_call
   queue_calls[D3D12_FAKE_BACKEND_QUEUE_CALLS];
static int queue_call_count;
static simple_mtx_t queue_lock = SIMPLE_MTX_INITIALIZER;

/* 提交交回的信号点：从 1 起每次加 1。假后端不模拟完成时间线，只保证同一队列的
 * 并发提交拿到严格递增的点。 */
static uint64_t next_queue_point;

/* 交回的 GPU 地址取开发板实测的地址堆起点 0x102000000（逻辑设备的地址堆是
 * [0x102000000, 0x200000000)）。假后端不分配地址，只回一个用例可核对的取值。 */
#define D3D12_FAKE_BACKEND_MEMORY_ADDRESS 0x102000000ULL
#define D3D12_FAKE_BACKEND_ADDRESS_HEAP_START 0x102000000ULL
#define D3D12_FAKE_BACKEND_ADDRESS_HEAP_SIZE 0xFE000000ULL

/* 失败注入：非负时那一步返回 fail_hr。 */
static int fail_step = -1;
static HRESULT fail_hr = S_OK;

/* 内存导入的失败注入：非 S_OK 时导入返回它且不交回输出。0 表示成功路径。 */
static HRESULT fail_memory_import_hr = S_OK;

/* 按给定地址导入的失败注入：非 S_OK 时那一次导入返回它且不交回输出，模拟 PanVK
 * 取不到给定地址（地址已被占用、跨预留范围）。0 表示成功路径。 */
static HRESULT fail_memory_import_at_hr = S_OK;

/* 映射的失败注入：非 S_OK 时映射返回它且不交回指针。0 表示成功路径。 */
static HRESULT fail_memory_map_hr = S_OK;

/* 打开的失败注入：非 S_OK 时打开返回它且不交回任何输出。0 表示成功路径。 */
static HRESULT fail_memory_open_hr = S_OK;

/* 成功导入时交回的分配管理权。缺省为真：kmod 持有分配。 */
static bool import_owned = true;

/* 可写映射的格数。关闭时导入与映射仍交回下面的哨兵。解绑失败留下的块不再释放，
 * 各占一格：解码器堆的用例里旧格式的 8 块、H.264 的 9 块与后处理块用例的 2 块（堆内
 * 原生面与后处理块）先后各留一份，合计 19 格；取 32 留出余量。 */
#define D3D12_FAKE_WRITABLE_SLOTS 32

struct d3d12_fake_writable_slot {
   int live;
   uint64_t size;
   uint64_t address;
   void *bytes;
};

static int writable_map_on;
static struct d3d12_fake_writable_slot
   writable_slots[D3D12_FAKE_WRITABLE_SLOTS];
static uint64_t writable_next_address = D3D12_FAKE_BACKEND_MEMORY_ADDRESS;
static simple_mtx_t writable_lock = SIMPLE_MTX_INITIALIZER;

/* 可写映射首次分配的内存里的填充值。缺省 0：与 calloc 的结果逐字节相同。
 * 用例传非 0 值（例如 0xCD）时，调用方必须先清零才能读到 0，据此核对清零确实
 * 执行过。 */
static unsigned char writable_map_fill;

/* 建缓冲的失败注入：非 S_OK 时建缓冲返回它且不交回输出。0 表示成功路径。 */
static HRESULT fail_buffer_create_hr = S_OK;

/* 收回的失败注入：复位之后第 fail_memory_reclaim_at 次（从 0 数）收回回 E_FAIL，
 * 其余仍然成功。-1 表示不注入。 */
static int fail_memory_reclaim_at = -1;
static int memory_reclaim_calls;

/* 编译的失败注入：非 S_OK 时编译返回它且不交回输出。0 表示成功路径。 */
static HRESULT fail_shader_compile_hr = S_OK;
static void (*shader_compile_hook)(void *arg);
static void *shader_compile_hook_arg;

/* 队列的失败注入：非 S_OK 时建队列、拆队列或提交返回它且不交回输出。0 表示成功
 * 路径。最近一次拆队列的 skip_wait 单独记下，用例核对前端传的是哪一个。 */
static HRESULT fail_queue_create_hr = S_OK;
static HRESULT fail_queue_submit_hr = S_OK;
static HRESULT fail_queue_destroy_hr = S_OK;
static bool last_queue_destroy_skip_wait;

/* 时间戳一项：调用次数与失败注入。取值用头文件的常量，用例据此核对建成行。 */
static int timestamp_call_count;
static bool fail_timestamp_info;

/* 设备丢失查询一项：缺省回假，用例可置真。 */
static bool fake_device_lost_state;

/* 绑定一节的记录。建立按第几次调用注入失败。句柄是哨兵，前端不读。 */
static struct d3d12_fake_backend_bind_call
   bind_calls[D3D12_FAKE_BACKEND_BIND_CALLS];
static int bind_call_count;
static int heap_set_create_calls;
static int fail_heap_set_create_nth;
static HRESULT fail_heap_set_create_hr = S_OK;
static uint32_t next_bind_set_id = 1;

/* 命令一节的记录。上限之外的调用只把条数加一，不再记录。同一池的取用、结束
 * 与复位由前端外部同步，用例单线程调，记录不加锁。 */
static struct d3d12_fake_backend_cmd_call cmd_calls[D3D12_FAKE_BACKEND_CMD_CALLS];
static int cmd_call_count;
/* 强制采样数一项最后一次收下的取值：绘制一侧的用例按它核对下发次序，不必逐条
 * 翻记录。还没有调用过时为 0。 */
static uint32_t cmd_last_forced_sample_count;

/* 命令的失败注入：非 S_OK 时建命令池、取用、屏障、建查询池、主机复位查询池、
 * 查询的开始与结束、设谓词、变换反馈三项返回它且不交回输出。0 表示成功路径。 */
static HRESULT fail_cmd_pool_create_hr = S_OK;
static HRESULT fail_cmdbuf_acquire_hr = S_OK;
static HRESULT fail_cmd_barrier_hr = S_OK;
static HRESULT fail_query_pool_create_hr = S_OK;
static HRESULT fail_query_pool_reset_hr = S_OK;
static HRESULT fail_cmd_begin_query_hr = S_OK;
static HRESULT fail_cmd_end_query_hr = S_OK;
static HRESULT fail_cmd_set_predicate_hr = S_OK;
static HRESULT fail_cmd_bind_xfb_buffers_hr = S_OK;
static HRESULT fail_cmd_begin_xfb_hr = S_OK;
static HRESULT fail_cmd_end_xfb_hr = S_OK;

/* 纹理一节的记录与交回的取值。查询的两项可由用例换掉，其余取头文件的常量。 */
static struct d3d12_fake_backend_image_call
   image_calls[D3D12_FAKE_BACKEND_IMAGE_CALLS];
static int image_call_count;
static uint64_t image_query_size = D3D12_FAKE_BACKEND_IMAGE_SIZE;
static uint64_t image_query_alignment = D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT;
static uint32_t image_query_layout = D3D12_FAKE_BACKEND_IMAGE_LAYOUT;
static uint32_t image_query_plane_count = D3D12_FAKE_BACKEND_IMAGE_PLANES;
static uint64_t image_query_modifier = D3D12_FAKE_BACKEND_IMAGE_MODIFIER;
/* 为真时修饰符按格式选（压缩、深度模板与缺省各一档）；显式换上后置假，
 * 交回的原样是用例给的那一个。 */
static bool image_query_modifier_auto = true;
static bool image_query_layout_match = D3D12_FAKE_BACKEND_IMAGE_LAYOUT_MATCH;
static HRESULT fail_image_create_hr = S_OK;
/* 只让布局掩码等于它的那次查询失败；0 表示不注入。 */
static uint32_t fail_image_query_mask;
static HRESULT fail_image_query_hr = S_OK;

/* "能否用显式修饰符"一项的记录与回答。forced 为 -1 时按条件回答，0 或 1 时强制
 * 回答（forced_reason 为不能用时的原因串，只存指针）。 */
static struct d3d12_fake_backend_explicit_call
   explicit_calls[D3D12_FAKE_BACKEND_EXPLICIT_CALLS];
static int explicit_call_count;
static int explicit_usable_forced = -1;
static const char *explicit_usable_forced_reason;

/* 修饰符的三个取值（与 pan_wddm_shared_desc.h 的常量相同）与 AFBC 的 vendor/type
 * 位（与 pan_format.h 的 drm_is_afbc 相同：高 4 位是 ARM 的 0x08，AFBC 的类型位为
 * 0，因此 (modifier >> 52) == 0x08 << 4）。 */
#define D3D12_FAKE_MOD_LINEAR 0ull
#define D3D12_FAKE_MOD_U_INTERLEAVED 0x0810000000000001ull
#define D3D12_FAKE_IS_AFBC(modifier) (((modifier) >> 52) == (0x08ull << 4))

/* 格式能力一项的记录与交回的四组量。四组量可由用例换掉，其余取头文件的常量。 */
static struct d3d12_fake_backend_format_call
   format_calls[D3D12_FAKE_BACKEND_FORMAT_CALLS];
static int format_call_count;
static uint64_t format_optimal = D3D12_FAKE_BACKEND_FORMAT_OPTIMAL;
static uint64_t format_linear = D3D12_FAKE_BACKEND_FORMAT_LINEAR;
static uint64_t format_buffer = D3D12_FAKE_BACKEND_FORMAT_BUFFER;
static uint32_t format_samples = D3D12_FAKE_BACKEND_FORMAT_SAMPLES;
/* 用例给的按 pipe 格式改写特性的函数（为空时不改写），与还要失败的查询次数。 */
static d3d12_fake_backend_format_fn format_fn;
static int format_fail_skip;
static int format_fail_left;

/* 图形能力一项交回的取值，可由用例换掉；缺省见 fake_gfx_caps_default。 */
static struct d3d12_gfx_caps gfx_caps_value;
static bool gfx_caps_value_set;
/* 为真时把几何段与多视口五项换成"不支持"，见
 * d3d12_fake_backend_set_gfx_caps_no_geometry。 */
static bool gfx_caps_no_geometry;

/* 着色器能力一项交回的取值与失败注入，可由用例换掉；缺省见
 * fake_shader_caps_default。 */
static struct d3d12_shader_caps shader_caps_value;
static bool shader_caps_value_set;
static bool fail_shader_caps;

/* 适配器硬件事实一项交回的取值，可由用例换掉；缺省见 fake_adapter_hw_default。 */
static struct d3d12_caps_adapter_hw adapter_hw_value;
static bool adapter_hw_value_set;

/* 视图两项的记录与交回的取值。建视图交回哨兵视图与两份按位置递增的描述。 */
static struct d3d12_fake_backend_view_call
   view_calls[D3D12_FAKE_BACKEND_VIEW_CALLS];
static int view_call_count;
static HRESULT fail_image_view_create_hr = S_OK;

/* 绘制一节与解析一项的记录与开通道、设补丁控制点数、纹理拷贝三项、间接绘制、改写属
 * 性格式的失败注入。 */
static struct d3d12_fake_backend_draw_call
   draw_calls[D3D12_FAKE_BACKEND_DRAW_CALLS];
static int draw_call_count;
static HRESULT fail_cmd_begin_rendering_hr = S_OK;
static HRESULT fail_cmd_set_patch_control_points_hr = S_OK;
static HRESULT fail_cmd_copy_image_to_buffer_hr = S_OK;
static HRESULT fail_cmd_copy_buffer_to_image_hr = S_OK;
static HRESULT fail_cmd_copy_image_hr = S_OK;
static HRESULT fail_cmd_resolve_image_hr = S_OK;
static HRESULT fail_cmd_draw_indirect_hr = S_OK;
static HRESULT fail_cmd_draw_indirect_state_hr = S_OK;
static HRESULT fail_cmd_draw_mesh_indirect_state_hr = S_OK;
/* 绑图形各段的失败注入：前 fail_cmd_bind_gfx_shaders_after 次仍然成功，其后返回
 * fail_cmd_bind_gfx_shaders_hr（S_OK 表示不注入）。 */
static HRESULT fail_cmd_bind_gfx_shaders_hr = S_OK;
static int fail_cmd_bind_gfx_shaders_after;
static HRESULT fail_cmd_dispatch_indirect_state_hr = S_OK;
static HRESULT fail_cmd_trace_rays_indirect_state_hr = S_OK;
static HRESULT fail_cmd_set_vertex_attribute_formats_hr = S_OK;
static HRESULT fail_zero_vertex_buffer_create_hr = S_OK;

/* 全零顶点缓冲那一步取到的 GPU 地址，没建时为 0。候选起点都在假后端的地址堆
 * [0x102000000, 0x200000000) 里；建的时候挑第一个不落在已预留窗口里的，用来核
 * 对零顶点缓冲排在预留之后（预留先占住的窗口它不会再去用）。 */
static uint64_t zero_vb_address;
static const uint64_t zero_vb_candidates[] = {
   0x110000000ull,
   0x118000000ull,
   0x120000000ull,
   0x1f0000000ull,
};

/* 建立交回的哨兵图像与哨兵视图。用例据此判断前端存下、传回的是不是后端交回的
 * 那一个。 */
static char fake_image_object;
static char fake_view_object;

/* 各步是否建成过。逆操作按它决定要不要减未释放计数。 */
static bool step_built[D3D12_FAKE_STEP_COUNT];

/* 填进设备对象的哨兵。前四步各用一个，用例据此判断设备里存的是哪一步的结果；
 * 第五步的布局不进设备对象，没有哨兵。 */
static char fake_kmod_device;
static char fake_instance;
static char fake_physical_device;
static char fake_logical_device;
static char fake_zero_vertex_buffer;

/* 内存一节交回的哨兵：一个内存对象与一个缓冲。用例据此判断前端存下、传回的是不是
 * 后端交回的那一个。 */
static char fake_memory_object;
static char fake_buffer_object;

/* 没开可写映射时映射交回的 CPU 地址：首次映射时用 VirtualAlloc 保留一段 256 MiB
 * 的地址，只把前 1 MiB 提交为 PAGE_READONLY 的全 0 内存，其余只保留、不提交；此后
 * 每次交回同一个地址，进程退出时由系统收回。读不越过 1 MiB 的用例仍然通过；漏开
 * 可写映射而写进映射内存的用例在第一次写入处访问违例；越过 1 MiB 的读写落在只保留
 * 的地址上，同样立刻访问违例，不会落到相邻的分配。调试器栈顶就是访问点。不用静态
 * 变量作哨兵：静态变量之后是测试与 CRT 的静态数据，写进去不会立刻失败，而是写坏
 * 日志收集、计数与退出锁。1 MiB 大于各用例映射的内嵌堆与缓冲。 */
#define D3D12_FAKE_READONLY_MAP_BYTES (1u << 20)
#define D3D12_FAKE_READONLY_RESERVE_BYTES (256u << 20)
static void *readonly_map_bytes;
static simple_mtx_t readonly_map_lock = SIMPLE_MTX_INITIALIZER;

/* 编译交回的着色器对象。用例据此判断销毁时传回的是不是编译交出的那一个。 */
static char fake_shader_object;

/* 图形编译交回的五个哨兵。用例据此判断销毁时成对传回的是不是编译交出的那五个。 */
static char fake_gfx_vertex_object;
static char fake_gfx_task_object;
static char fake_gfx_mesh_object;
static char fake_gfx_hull_object;
static char fake_gfx_domain_object;
static char fake_gfx_geometry_object;
static char fake_gfx_fragment_object;

/* 图形编译成功时交回的顶点与片元两段字节数、共享内存与顶点段是否写点大小。缺省取
 * 上面的常量，用例可换掉。 */
static uint32_t gfx_vertex_binary_size = D3D12_FAKE_BACKEND_GFX_VERTEX_BINARY_SIZE;
static uint32_t gfx_fragment_binary_size =
   D3D12_FAKE_BACKEND_GFX_FRAGMENT_BINARY_SIZE;
static uint32_t gfx_vertex_shared_size = D3D12_FAKE_BACKEND_GFX_VERTEX_SHARED_SIZE;
static uint32_t gfx_fragment_shared_size =
   D3D12_FAKE_BACKEND_GFX_FRAGMENT_SHARED_SIZE;
static bool gfx_vertex_writes_point_size;

/* 片元段五项摘要的缺省值：全假，用例按需换掉。 */
static bool gfx_fragment_writes_depth;
static bool gfx_fragment_writes_stencil;
static bool gfx_fragment_writes_coverage;
static bool gfx_fragment_sample_shading;
static bool gfx_fragment_early_fragment_tests;

/* 写内存三项的缺省值：两个阶段都不写内存、顶点段没有软件变体；设备特性缺省为真
 * （正常设备上 PanVK 报这一项），用例可换成假来验拒绝。 */
static bool gfx_vertex_writes_memory;
static bool gfx_vertex_software_variant;
static bool gfx_vertex_stores_and_atomics = true;
static bool gfx_fragment_writes_memory;

/* 图形编译的失败注入：非 S_OK 时返回它且不交回输出。0 表示成功路径。 */
static HRESULT fail_gfx_shader_compile_hr = S_OK;

/* 编译成功时交回的量：二进制字节数、工作组三维与共享内存字节数。缺省取值由假
 * 后端自己定，用例按同一组数核对；工作组与共享内存可由用例换掉，用于触发上限
 * 判定。 */
#define D3D12_FAKE_BACKEND_BINARY_SIZE 4096u
#define D3D12_FAKE_BACKEND_WORKGROUP_X 8u
#define D3D12_FAKE_BACKEND_WORKGROUP_Y 8u
#define D3D12_FAKE_BACKEND_WORKGROUP_Z 1u
#define D3D12_FAKE_BACKEND_SHARED_SIZE 1024u

/* 编译交回的工作组三维与共享内存：reset 恢复缺省值。 */
static uint32_t shader_workgroup[3] = {D3D12_FAKE_BACKEND_WORKGROUP_X,
                                       D3D12_FAKE_BACKEND_WORKGROUP_Y,
                                       D3D12_FAKE_BACKEND_WORKGROUP_Z};
static uint32_t shader_shared_size = D3D12_FAKE_BACKEND_SHARED_SIZE;

/* 建队列交回的哨兵。用例据此判断前端存下、传回的是不是后端交回的那一个。
 * 缺省每次交回同一个 fake_queue_object；打开"各队列不同"后按建立次序轮流交回
 * fake_queue_objects 的各项，用例据此区分两条队列（保留资源的零页绑定按队列
 * 记完成点）。 */
static char fake_queue_object;
#define D3D12_FAKE_BACKEND_DISTINCT_QUEUES 4
static char fake_queue_objects[D3D12_FAKE_BACKEND_DISTINCT_QUEUES];
static bool distinct_queues;
static unsigned distinct_queue_next;
/* 各队列不同时，每个哨兵是否已拆（建立时清、拆队列时置）；已拆的哨兵再收到
 * queue_point_done 即是前端访问了已释放的队列，计入 gone_point_done_calls 并返回
 * E_FAIL。 */
static bool fake_queue_gone[D3D12_FAKE_BACKEND_DISTINCT_QUEUES];
static int gone_point_done_calls;

/* queue 是 fake_queue_objects 的哪一项；不是时返回 -1。 */
static int
fake_queue_index(const void *queue)
{
   const char *q = queue;

   if (q < &fake_queue_objects[0] ||
       q >= &fake_queue_objects[D3D12_FAKE_BACKEND_DISTINCT_QUEUES])
      return -1;
   return (int)(q - &fake_queue_objects[0]);
}

/* 命令一节交回的哨兵：一个命令池、一张命令缓冲与一个查询池。复用句柄时交回
 * 调进来的那个句柄，与真的实现一致（复用把同一句柄退回初始状态再开始录制）。 */
static char fake_cmd_pool_object;
static char fake_cmd_cmdbuf_object;
static char fake_cmd_query_pool_object;

static void
record(const char *name)
{
   if (step_count < D3D12_FAKE_BACKEND_STEPS)
      steps[step_count] = name;
   step_count++;
}

/* 第 step 步是否要注入失败。 */
static bool
fails_at(int step)
{
   return fail_step == step;
}

static HRESULT
fake_kmod_device_create(struct d3d12_device *dev)
{
   record("kmod:create");
   if (fails_at(D3D12_FAKE_STEP_KMOD_DEVICE))
      return fail_hr;
   dev->kmod_device = (struct pan_kmod_dev *)&fake_kmod_device;
   dev->xport_ctx = NULL;
   d3d12_device_live_add(dev, D3D12_DEVICE_LIVE_CONTEXT, 1);
   step_built[D3D12_FAKE_STEP_KMOD_DEVICE] = true;
   return S_OK;
}

static void
fake_kmod_device_destroy(struct d3d12_device *dev)
{
   record("kmod:destroy");
   if (step_built[D3D12_FAKE_STEP_KMOD_DEVICE]) {
      d3d12_device_live_remove(dev, D3D12_DEVICE_LIVE_CONTEXT, 1);
      step_built[D3D12_FAKE_STEP_KMOD_DEVICE] = false;
   }
   dev->kmod_device = NULL;
   dev->xport_ctx = NULL;
}

static HRESULT
fake_instance_create(struct d3d12_device *dev)
{
   record("instance:create");
   if (fails_at(D3D12_FAKE_STEP_INSTANCE))
      return fail_hr;
   dev->instance = (struct panvk_instance *)&fake_instance;
   step_built[D3D12_FAKE_STEP_INSTANCE] = true;
   return S_OK;
}

static void
fake_instance_destroy(struct d3d12_device *dev)
{
   record("instance:destroy");
   step_built[D3D12_FAKE_STEP_INSTANCE] = false;
   dev->instance = NULL;
}

static HRESULT
fake_physical_device_create(struct d3d12_device *dev)
{
   record("physical:create");
   if (fails_at(D3D12_FAKE_STEP_PHYSICAL_DEVICE))
      return fail_hr;
   dev->physical_device = (struct panvk_physical_device *)&fake_physical_device;
   /* 与真的实现同一约定：kmod 设备交给物理设备之后不再由本设备持有。 */
   dev->kmod_device = NULL;
   d3d12_device_live_add(dev, D3D12_DEVICE_LIVE_SYNC_OBJECT, 1);
   step_built[D3D12_FAKE_STEP_PHYSICAL_DEVICE] = true;
   return S_OK;
}

static void
fake_physical_device_destroy(struct d3d12_device *dev)
{
   record("physical:destroy");
   if (step_built[D3D12_FAKE_STEP_PHYSICAL_DEVICE]) {
      d3d12_device_live_remove(dev, D3D12_DEVICE_LIVE_SYNC_OBJECT, 1);
      step_built[D3D12_FAKE_STEP_PHYSICAL_DEVICE] = false;
   }
   dev->physical_device = NULL;
}

static HRESULT
fake_logical_device_create(struct d3d12_device *dev)
{
   record("logical:create");
   if (fails_at(D3D12_FAKE_STEP_LOGICAL_DEVICE))
      return fail_hr;
   dev->logical_device = (struct panvk_device *)&fake_logical_device;
   /* 零顶点缓冲不在这一步：它是步表里紧跟在预留地址范围之后的另一步，见
    * fake_zero_vertex_buffer_create。 */
   dev->zero_vertex_buffer = NULL;
   d3d12_device_live_add(dev, D3D12_DEVICE_LIVE_ALLOCATION, 1);
   step_built[D3D12_FAKE_STEP_LOGICAL_DEVICE] = true;
   return S_OK;
}

/* 全零顶点缓冲那一步：与真实现同一分工，只交出一块 64 字节的缓冲，不碰逻辑设备。
 * 地址按"候选起点里第一个不落在已预留窗口里的"取（假后端的地址分配器就这一条
 * 规律），因此用例可以看出它排在预留之后。 */
static HRESULT
fake_zero_vertex_buffer_create(struct d3d12_device *dev)
{
   uint64_t address = 0;
   UINT i;
   int r;

   record("zerovb:create");
   if (fails_at(D3D12_FAKE_STEP_ZERO_VERTEX_BUFFER))
      return fail_hr;
   if (FAILED(fail_zero_vertex_buffer_create_hr)) {
      d3d12_log_once("fake_zero_vertex_buffer_create", "zero vertex buffer",
                     "pfnCreateDevice: cannot create the %u-byte zero vertex "
                     "buffer on device %p, return HRESULT 0x%08lx",
                     (unsigned)D3D12_ZERO_VERTEX_BUFFER_SIZE, (void *)dev,
                     (unsigned long)fail_zero_vertex_buffer_create_hr);
      return fail_zero_vertex_buffer_create_hr;
   }

   for (i = 0; i < ARRAY_SIZE(zero_vb_candidates) && address == 0; i++) {
      const uint64_t candidate = zero_vb_candidates[i];
      bool busy = false;

      for (r = 0; r < reserve_count; r++) {
         if (candidate >= reserve_address[r] &&
             candidate < reserve_address[r] + reserve_size[r]) {
            busy = true;
            break;
         }
      }
      if (!busy)
         address = candidate;
   }
   /* 候选起点都用完时仍给一个地址：这一步的失败留给注入，不按地址不足拒绝。 */
   if (address == 0)
      address = zero_vb_candidates[ARRAY_SIZE(zero_vb_candidates) - 1];

   zero_vb_address = address;
   dev->zero_vertex_buffer = &fake_zero_vertex_buffer;
   return S_OK;
}

static void
fake_logical_device_destroy(struct d3d12_device *dev)
{
   record("logical:destroy");
   if (step_built[D3D12_FAKE_STEP_LOGICAL_DEVICE]) {
      d3d12_device_live_remove(dev, D3D12_DEVICE_LIVE_ALLOCATION, 1);
      step_built[D3D12_FAKE_STEP_LOGICAL_DEVICE] = false;
   }
   /* 与真实现同一个次序语义：零顶点缓冲那一步的逆操作在这里一并做（零顶点缓冲 →
    * 逻辑设备），两步拆开之后建立的反序仍然是它。 */
   dev->zero_vertex_buffer = NULL;
   zero_vb_address = 0;
   dev->logical_device = NULL;
}

/* 第六步：内部绑定布局。四套布局不是三类计数里的对象，因此不记未释放计数，只记
 * 建立与拆除各一条。真的实现把四套句柄保存在后端一侧（d3d12_shader_panvk.c），
 * 假后端不需要保存，编译入口也不核对它们。 */
static HRESULT
fake_binding_layouts_create(struct d3d12_device *dev)
{
   (void)dev;
   record("layouts:create");
   if (fails_at(D3D12_FAKE_STEP_BINDING_LAYOUTS))
      return fail_hr;
   step_built[D3D12_FAKE_STEP_BINDING_LAYOUTS] = true;
   return S_OK;
}

static void
fake_binding_layouts_destroy(struct d3d12_device *dev)
{
   (void)dev;
   record("layouts:destroy");
   step_built[D3D12_FAKE_STEP_BINDING_LAYOUTS] = false;
}

/* 记一条着色器四项的调用：先按调用次序记进 steps，再装进着色器调用记录。上限
 * 之外的调用只计数。 */
static struct d3d12_fake_backend_shader_call *
fake_shader_record(const char *name)
{
   struct d3d12_fake_backend_shader_call *rec = NULL;

   if (shader_call_count < D3D12_FAKE_BACKEND_SHADER_CALLS) {
      rec = &shader_calls[shader_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   shader_call_count++;
   record(name);
   return rec;
}

/* 编译与销毁着色器只记调用与交回的取值，不碰 PanVK。编译成功时按 d3d12_device_live_add
 * 记一笔着色器计数，销毁时减一笔：用例据此核对五类计数在销毁设备之后归零。 */
static HRESULT
fake_shader_compile(struct d3d12_device *dev, const void *spirv,
                    size_t spirv_size, const char *entry_point,
                    uint32_t push_constant_size, void **out_shader,
                    struct d3d12_device_shader_info *out_info)
{
   struct d3d12_fake_backend_shader_call *rec = fake_shader_record(
      "shader:compile");

   /* 一次性的钩子：先清掉再调，钩子里再编译不会再进钩子。 */
   if (shader_compile_hook != NULL) {
      void (*hook)(void *arg) = shader_compile_hook;

      shader_compile_hook = NULL;
      hook(shader_compile_hook_arg);
   }
   if (rec != NULL) {
      rec->spirv = spirv;
      rec->spirv_size = spirv_size;
      rec->entry_point = entry_point;
      rec->push_constant_size = push_constant_size;
   }
   /* 注入的失败按真实编译的做法不写输出。 */
   if (fail_shader_compile_hr != S_OK) {
      if (out_shader != NULL)
         *out_shader = NULL;
      if (out_info != NULL)
         memset(out_info, 0, sizeof(*out_info));
      return fail_shader_compile_hr;
   }
   if (out_shader != NULL) {
      *out_shader = &fake_shader_object;
      if (rec != NULL)
         rec->handle = *out_shader;
   }
   if (out_info != NULL) {
      *out_info = (struct d3d12_device_shader_info){
         .binary_size = D3D12_FAKE_BACKEND_BINARY_SIZE,
         .workgroup_x = shader_workgroup[0],
         .workgroup_y = shader_workgroup[1],
         .workgroup_z = shader_workgroup[2],
         .shared_size = shader_shared_size,
      };
      if (rec != NULL) {
         rec->binary_size = out_info->binary_size;
         rec->workgroup[0] = out_info->workgroup_x;
         rec->workgroup[1] = out_info->workgroup_y;
         rec->workgroup[2] = out_info->workgroup_z;
         rec->shared_size = out_info->shared_size;
      }
   }
   if (out_shader != NULL)
      d3d12_device_live_add(dev, D3D12_DEVICE_LIVE_SHADER, 1);
   return S_OK;
}

static void
fake_shader_destroy(struct d3d12_device *dev, void *shader)
{
   struct d3d12_fake_backend_shader_call *rec = fake_shader_record(
      "shader:destroy");

   if (rec != NULL)
      rec->handle = shader;
   if (shader != NULL)
      d3d12_device_live_remove(dev, D3D12_DEVICE_LIVE_SHADER, 1);
}

/* ---- 图形着色器两项 -------------------------------------------------------- */

/* 记一条图形着色器两项的调用。上限之外的调用只计数。 */
static struct d3d12_fake_backend_gfx_shader_call *
fake_gfx_shader_record(const char *name)
{
   struct d3d12_fake_backend_gfx_shader_call *rec = NULL;

   if (gfx_shader_call_count < D3D12_FAKE_BACKEND_GFX_SHADER_CALLS) {
      rec = &gfx_shader_calls[gfx_shader_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   gfx_shader_call_count++;
   record(name);
   return rec;
}

/* 各段一起编译：记全部入参，成功时交回五个哨兵与摘要。交出对象时按计算路径的
 * 口径记一笔着色器计数（各段合记一笔），销毁时减一笔。 */
static HRESULT
fake_gfx_shader_compile(struct d3d12_device *dev, const void *vertex_spirv,
                        size_t vertex_spirv_size,
                        const char *vertex_entry_point,
                        const void *task_spirv, size_t task_spirv_size,
                        const char *task_entry_point,
                        const void *mesh_spirv, size_t mesh_spirv_size,
                        const char *mesh_entry_point,
                        const void *hull_spirv, size_t hull_spirv_size,
                        const char *hull_entry_point,
                        const void *domain_spirv, size_t domain_spirv_size,
                        const char *domain_entry_point,
                        const void *geometry_spirv,
                        size_t geometry_spirv_size,
                        const char *geometry_entry_point,
                        const void *fragment_spirv,
                        size_t fragment_spirv_size,
                        const char *fragment_entry_point,
                        uint32_t push_constant_size, uint32_t topology_type,
                        uint32_t geometry_patch_vertices,
                        const uint32_t *render_target_formats,
                        uint32_t render_target_count, uint32_t sample_count,
                        uint32_t forced_sample_count,
                        bool alpha_to_coverage_enable, bool wireframe,
                        const struct d3d12_so_plan *so,
                        const struct d3d12_gfx_view_instancing *vi,
                        bool depth_bounds, bool depth_write_enable,
                        uint32_t depth_format,
                        const struct panvk_d3d12_gfx_primitive_input *
                           primitive_inputs,
                        uint32_t primitive_input_count,
                        void **out_vertex_shader, void **out_task_shader,
                        void **out_mesh_shader, void **out_hull_shader,
                        void **out_domain_shader, void **out_geometry_shader,
                        void **out_fragment_shader,
                        struct d3d12_device_gfx_shader_info *out_info)
{
   struct d3d12_fake_backend_gfx_shader_call *rec = fake_gfx_shader_record(
      "gfx_shader:compile");
   uint32_t i;
   /* 深度范围测试而没有像素着色器时，真的实现补一份只有序言的空片元着色器：
    * 这里按同一口径记为有片元段，交回片元对象。 */
   const bool pixel_stage = fragment_entry_point != NULL || depth_bounds;
   const bool early_requested =
      fragment_entry_point != NULL && gfx_fragment_early_fragment_tests;
   const bool early_dropped =
      early_requested && depth_bounds && depth_write_enable;

   if (rec != NULL) {
      rec->vertex_spirv = vertex_spirv;
      rec->vertex_spirv_size = vertex_spirv_size;
      rec->vertex_entry_point = vertex_entry_point;
      rec->task_spirv = task_spirv;
      rec->task_spirv_size = task_spirv_size;
      rec->task_entry_point = task_entry_point;
      rec->mesh_spirv = mesh_spirv;
      rec->mesh_spirv_size = mesh_spirv_size;
      rec->mesh_entry_point = mesh_entry_point;
      rec->hull_spirv = hull_spirv;
      rec->hull_spirv_size = hull_spirv_size;
      rec->hull_entry_point = hull_entry_point;
      rec->domain_spirv = domain_spirv;
      rec->domain_spirv_size = domain_spirv_size;
      rec->domain_entry_point = domain_entry_point;
      rec->geometry_spirv = geometry_spirv;
      rec->geometry_spirv_size = geometry_spirv_size;
      rec->geometry_entry_point = geometry_entry_point;
      rec->fragment_spirv = fragment_spirv;
      rec->fragment_spirv_size = fragment_spirv_size;
      rec->fragment_entry_point = fragment_entry_point;
      rec->push_constant_size = push_constant_size;
      rec->topology_type = topology_type;
      rec->geometry_patch_vertices = geometry_patch_vertices;
      rec->render_target_count = render_target_count;
      for (i = 0; i < render_target_count && i < 8; i++)
         rec->render_target_formats[i] = render_target_formats[i];
      rec->sample_count = sample_count;
      rec->forced_sample_count = forced_sample_count;
      rec->alpha_to_coverage_enable = alpha_to_coverage_enable;
      rec->wireframe = wireframe;
      rec->depth_bounds = depth_bounds;
      rec->depth_write_enable = depth_write_enable;
      rec->depth_format = depth_format;
      /* 流输出表只在调用期间有效，记录里按项复制（项数、各项、四个步长、裁剪与
       * 剔除个数），用例据此核对前端换算出的表。 */
      if (so != NULL && so->count > 0) {
         rec->has_so_plan = true;
         rec->so_item_count = so->count;
         for (i = 0; i < so->count && i < D3D12_SO_MAX_ENTRIES; i++)
            rec->so_items[i] = so->items[i];
         memcpy(rec->so_strides, so->strides, sizeof(rec->so_strides));
         rec->so_clip_count = so->clip_count;
         rec->so_cull_count = so->cull_count;
      }
      /* 每图元像素输入的数组只在调用期间有效，记录里只记项数（各项的内容由
       * 真的后端按位置号与掩码在 NIR 上使用，本假后端不解析它）。 */
      rec->primitive_input_count = primitive_input_count;
      rec->has_primitive_inputs = primitive_inputs != NULL;
      /* 视图实例化参数只在调用期间有效，记录里按五项复制。 */
      if (vi != NULL) {
         rec->has_view_instancing = true;
         rec->vi_view_mask = vi->view_mask;
         rec->vi_view_index_to_view_id = vi->view_index_to_view_id;
         rec->vi_view_id_to_viewport = vi->view_id_to_viewport;
         rec->vi_viewport_output = vi->viewport_output;
         rec->vi_layer = vi->layer;
      }
   }
   if (fail_gfx_shader_compile_hr != S_OK) {
      if (out_vertex_shader != NULL)
         *out_vertex_shader = NULL;
      if (out_task_shader != NULL)
         *out_task_shader = NULL;
      if (out_mesh_shader != NULL)
         *out_mesh_shader = NULL;
      if (out_hull_shader != NULL)
         *out_hull_shader = NULL;
      if (out_domain_shader != NULL)
         *out_domain_shader = NULL;
      if (out_geometry_shader != NULL)
         *out_geometry_shader = NULL;
      if (out_fragment_shader != NULL)
         *out_fragment_shader = NULL;
      if (out_info != NULL)
         memset(out_info, 0, sizeof(*out_info));
      return fail_gfx_shader_compile_hr;
   }

   if (out_vertex_shader != NULL) {
      /* 网格管线没有顶点段：真的实现交回空指针。 */
      *out_vertex_shader =
         vertex_entry_point != NULL ? &fake_gfx_vertex_object : NULL;
      if (rec != NULL)
         rec->vertex_handle = *out_vertex_shader;
   }
   if (out_task_shader != NULL) {
      /* 没有任务段的管线不交任务对象，与真的实现一致。 */
      *out_task_shader =
         task_entry_point != NULL ? &fake_gfx_task_object : NULL;
      if (rec != NULL)
         rec->task_handle = *out_task_shader;
   }
   if (out_mesh_shader != NULL) {
      /* 顶点管线没有网格段：真的实现交回空指针。 */
      *out_mesh_shader =
         mesh_entry_point != NULL ? &fake_gfx_mesh_object : NULL;
      if (rec != NULL)
         rec->mesh_handle = *out_mesh_shader;
   }
   if (out_hull_shader != NULL) {
      /* 没有外壳段的管线不交外壳对象，与真的实现一致。 */
      *out_hull_shader = hull_entry_point != NULL ? &fake_gfx_hull_object : NULL;
      if (rec != NULL)
         rec->hull_handle = *out_hull_shader;
   }
   if (out_domain_shader != NULL) {
      /* 没有域段的管线不交域对象，与真的实现一致。 */
      *out_domain_shader =
         domain_entry_point != NULL ? &fake_gfx_domain_object : NULL;
      if (rec != NULL)
         rec->domain_handle = *out_domain_shader;
   }
   if (out_geometry_shader != NULL) {
      /* 没有几何段的管线不交几何对象，与真的实现一致。 */
      *out_geometry_shader =
         geometry_entry_point != NULL ? &fake_gfx_geometry_object : NULL;
      if (rec != NULL)
         rec->geometry_handle = *out_geometry_shader;
   }
   if (out_fragment_shader != NULL) {
      /* 没有片元段的管线不交片段对象，与真的实现一致；深度范围测试而没有像素
       * 着色器时真的实现补一份空片元着色器，这里同样交回片段对象。 */
      *out_fragment_shader =
         pixel_stage ? &fake_gfx_fragment_object : NULL;
      if (rec != NULL)
         rec->fragment_handle = *out_fragment_shader;
   }
   if (out_info != NULL) {
      *out_info = (struct d3d12_device_gfx_shader_info){
         .vertex_binary_size = gfx_vertex_binary_size,
         .fragment_binary_size =
            pixel_stage ? gfx_fragment_binary_size : 0,
         .vertex_shared_size = gfx_vertex_shared_size,
         .fragment_shared_size =
            pixel_stage ? gfx_fragment_shared_size : 0,
         .stage_mask = mesh_entry_point != NULL
                          ? (0x1fu | 0x40u | 0x80u)
                          : 0x1fu,
         .has_fragment = pixel_stage,
         .vertex_writes_point_size = gfx_vertex_writes_point_size,
         .vertex_writes_memory = gfx_vertex_writes_memory,
         .vertex_software_variant = gfx_vertex_software_variant,
         .vertex_stores_and_atomics = gfx_vertex_stores_and_atomics,
         .fragment_writes_depth =
            fragment_entry_point != NULL && gfx_fragment_writes_depth,
         .fragment_writes_stencil =
            fragment_entry_point != NULL && gfx_fragment_writes_stencil,
         .fragment_writes_coverage =
            fragment_entry_point != NULL && gfx_fragment_writes_coverage,
         .fragment_sample_shading =
            fragment_entry_point != NULL && gfx_fragment_sample_shading,
         .fragment_early_fragment_tests = early_requested && !early_dropped,
         .fragment_early_fragment_tests_dropped = early_dropped,
         .fragment_writes_memory =
            fragment_entry_point != NULL && gfx_fragment_writes_memory,
      };
      if (rec != NULL) {
         rec->vertex_binary_size = out_info->vertex_binary_size;
         rec->fragment_binary_size = out_info->fragment_binary_size;
         rec->vertex_shared_size = out_info->vertex_shared_size;
         rec->fragment_shared_size = out_info->fragment_shared_size;
         rec->has_fragment = out_info->has_fragment;
         rec->stage_mask = out_info->stage_mask;
         rec->vertex_writes_point_size = out_info->vertex_writes_point_size;
      }
   }
   if (vertex_entry_point != NULL || mesh_entry_point != NULL)
      d3d12_device_live_add(dev, D3D12_DEVICE_LIVE_SHADER, 1);
   return S_OK;
}

static void
fake_gfx_shader_destroy(struct d3d12_device *dev, void *vertex_shader,
                        void *task_shader, void *mesh_shader,
                        void *hull_shader, void *domain_shader,
                        void *geometry_shader, void *fragment_shader)
{
   struct d3d12_fake_backend_gfx_shader_call *rec = fake_gfx_shader_record(
      "gfx_shader:destroy");

   if (rec != NULL) {
      rec->vertex_handle = vertex_shader;
      rec->task_handle = task_shader;
      rec->mesh_handle = mesh_shader;
      rec->hull_handle = hull_shader;
      rec->domain_handle = domain_shader;
      rec->geometry_handle = geometry_shader;
      rec->fragment_handle = fragment_shader;
   }
   if (vertex_shader != NULL || mesh_shader != NULL)
      d3d12_device_live_remove(dev, D3D12_DEVICE_LIVE_SHADER, 1);
}

/* ---- 着色器注释的描述一项 -------------------------------------------------- */

static struct d3d12_fake_backend_comment_stage
   comment_stages[D3D12_FAKE_BACKEND_COMMENT_STAGES];
static unsigned comment_stage_config_count;
static struct d3d12_fake_backend_comment_call
   comment_calls[D3D12_FAKE_BACKEND_COMMENT_CALLS];
static int comment_call_count;

/* 按段散列找配置的一段；没有时返回 NULL（这一段只交回段名与散列）。 */
static const struct d3d12_fake_backend_comment_stage *
fake_comment_stage_for(uint64_t hash)
{
   unsigned i;

   for (i = 0; i < comment_stage_config_count; i++) {
      if (comment_stages[i].hash == hash)
         return &comment_stages[i];
   }
   return NULL;
}

/* 后端表的 pipeline_describe 一项：逐段把段名与散列交给 sink，再按配置交回统计
 * 与反汇编。不碰 PanVK，只模拟已编好的着色器对象。 */
static HRESULT
fake_pipeline_describe(struct d3d12_device *dev,
                       void *pipeline,
                       struct d3d12_shader_comment_sink *sink)
{
   const struct d3d12_shader_comment_pipeline *p =
      (const struct d3d12_shader_comment_pipeline *)pipeline;
   struct d3d12_fake_backend_comment_call *rec = NULL;
   unsigned i;

   (void)dev;
   record("pipeline:describe");
   if (comment_call_count < D3D12_FAKE_BACKEND_COMMENT_CALLS) {
      rec = &comment_calls[comment_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = "pipeline:describe";
      rec->pipeline = pipeline;
   }
   comment_call_count++;

   if (p == NULL || sink == NULL || p->stages == NULL || p->stage_count == 0 ||
       sink->stage == NULL || sink->stat == NULL || sink->assembly == NULL)
      return E_INVALIDARG;
   if (rec != NULL)
      rec->stage_count = p->stage_count;

   for (i = 0; i < p->stage_count; i++) {
      const struct d3d12_shader_comment_stage *stage = &p->stages[i];
      const struct d3d12_fake_backend_comment_stage *config;
      unsigned j;

      if (rec != NULL && i < D3D12_FAKE_BACKEND_COMMENT_STAGES) {
         snprintf(rec->stage_names[i], sizeof(rec->stage_names[i]), "%s",
                  stage->name != NULL ? stage->name : "(unnamed)");
         rec->stage_hashes[i] = stage->hash;
      }
      sink->stage(sink->context, stage->name, stage->hash);
      config = fake_comment_stage_for(stage->hash);
      if (config != NULL) {
         for (j = 0; j < config->stat_count; j++) {
            sink->stat(sink->context, config->stats[j].name,
                       config->stats[j].value);
            if (rec != NULL)
               rec->stat_count++;
         }
      }
      sink->assembly(sink->context, config != NULL ? config->assembly : NULL);
      if (rec != NULL)
         rec->assembly_count++;
   }
   return S_OK;
}

static bool
fake_address_reserve(struct d3d12_device *dev, uint64_t address, uint64_t size)
{
   record("reserve");
   /* 已经被内部分配占住的窗口不算空闲：假后端把零顶点缓冲占的地址当成唯一的
    * "已占用"记账。零顶点缓冲排在预留之后时窗口还是空的，预留成功；次序反过来
    * 就会在这里回假，用例据此核对次序。 */
   if (zero_vb_address != 0 &&
       address < zero_vb_address + D3D12_ZERO_VERTEX_BUFFER_SIZE &&
       zero_vb_address < address + size)
      return false;
   if (reserve_count < D3D12_FAKE_BACKEND_RESERVES) {
      reserve_address[reserve_count] = address;
      reserve_size[reserve_count] = size;
   }
   reserve_count++;
   return true;
}

/* 地址堆区间取开发板实测的 [0x102000000, 0x200000000)：建堆的容纳判定按它
 * 拒绝放不下的堆。本项只是读，不记步骤（记了会改变建堆用例核对的调用次序）。 */
static bool
fake_address_range(struct d3d12_device *dev, uint64_t *out_start,
                   uint64_t *out_size)
{
   (void)dev;
   if (out_start == NULL || out_size == NULL)
      return false;
   *out_start = D3D12_FAKE_BACKEND_ADDRESS_HEAP_START;
   *out_size = D3D12_FAKE_BACKEND_ADDRESS_HEAP_SIZE;
   return true;
}

/* GPU 参数取开发板实测值：内核报的 gpu_id 为 0xa8670005、shader_present 为
 * 0x50005（计算核心掩码按它报）、GPU_MEM_FEATURES 为 0x301 即 L2 4 切片、GPU
 * 地址 48 位。本项只是读，不记步骤。 */
static bool
fake_gpu_info(struct d3d12_device *dev, struct d3d12_device_gpu_info *info)
{
   (void)dev;
   if (info == NULL)
      return false;
   *info = (struct d3d12_device_gpu_info){
      .gpu_id = 0xa8670005,
      .variant = 0,
      .core_mask = 0x50005,
      .l2_slices = 4,
      .address_bits = 48,
   };
   return true;
}

/* 记一条内存一节的调用：先按调用次序记进 steps（与各步的建立、拆除共用一条
 * 记录表），再装进内存调用记录。上限之外的调用只计数。 */
static struct d3d12_fake_backend_memory_call *
fake_memory_record(const char *name)
{
   struct d3d12_fake_backend_memory_call *rec = NULL;

   if (memory_call_count < D3D12_FAKE_BACKEND_MEMORY_CALLS) {
      rec = &memory_calls[memory_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
      rec->seq = call_seq;
   }
   call_seq++;
   memory_call_count++;
   record(name);
   return rec;
}

static int
writable_contains(const void *memory)
{
   const char *p = (const char *)memory;
   const char *begin = (const char *)writable_slots;

   return memory != NULL && p >= begin &&
          p < begin + sizeof(writable_slots);
}

static struct d3d12_fake_writable_slot *
writable_alloc(uint64_t size, uint64_t *address)
{
   struct d3d12_fake_writable_slot *slot = NULL;
   int i;

   simple_mtx_lock(&writable_lock);
   for (i = 0; i < D3D12_FAKE_WRITABLE_SLOTS; i++) {
      if (!writable_slots[i].live) {
         slot = &writable_slots[i];
         break;
      }
   }
   if (slot == NULL || size > UINT64_MAX - writable_next_address) {
      simple_mtx_unlock(&writable_lock);
      return NULL;
   }
   slot->live = 1;
   slot->size = size;
   slot->address = writable_next_address;
   slot->bytes = NULL;
   writable_next_address += size;
   *address = slot->address;
   simple_mtx_unlock(&writable_lock);
   return slot;
}

static void *
writable_map_slot(struct d3d12_fake_writable_slot *slot)
{
   void *bytes;

   simple_mtx_lock(&writable_lock);
   if (slot->bytes == NULL && slot->size <= (uint64_t)SIZE_MAX) {
      slot->bytes = calloc(1, (size_t)slot->size);
      /* 按用例设的填充值填满：调用方没有清零时读到的是这个值，而不是全 0。 */
      if (slot->bytes != NULL && writable_map_fill != 0)
         memset(slot->bytes, writable_map_fill, (size_t)slot->size);
   }
   bytes = slot->bytes;
   simple_mtx_unlock(&writable_lock);
   return bytes;
}

static void
writable_release(struct d3d12_fake_writable_slot *slot)
{
   void *bytes;

   simple_mtx_lock(&writable_lock);
   bytes = slot->bytes;
   slot->bytes = NULL;
   slot->live = 0;
   slot->size = 0;
   simple_mtx_unlock(&writable_lock);
   free(bytes);
}

/* 没开可写映射时交回的只读地址，用途见 readonly_map_bytes。提交失败时写原因行、
 * 交回 NULL，映射据此返回 E_OUTOFMEMORY。 */
static void *
readonly_map_pointer(void)
{
   void *bytes;

   simple_mtx_lock(&readonly_map_lock);
   if (readonly_map_bytes == NULL) {
      void *reserved = VirtualAlloc(NULL, D3D12_FAKE_READONLY_RESERVE_BYTES,
                                    MEM_RESERVE, PAGE_NOACCESS);

      if (reserved == NULL) {
         fprintf(stderr,
                 "fake backend: VirtualAlloc reserve of the read-only map "
                 "sentinel failed: bytes=%u error=%lu\n",
                 D3D12_FAKE_READONLY_RESERVE_BYTES, GetLastError());
      } else if (VirtualAlloc(reserved, D3D12_FAKE_READONLY_MAP_BYTES,
                              MEM_COMMIT, PAGE_READONLY) == NULL) {
         fprintf(stderr,
                 "fake backend: VirtualAlloc commit of the read-only map "
                 "sentinel failed: bytes=%u error=%lu\n",
                 D3D12_FAKE_READONLY_MAP_BYTES, GetLastError());
         VirtualFree(reserved, 0, MEM_RELEASE);
      } else {
         readonly_map_bytes = reserved;
      }
   }
   bytes = readonly_map_bytes;
   simple_mtx_unlock(&readonly_map_lock);
   return bytes;
}

/* 内存一节的假实现只记调用与交回哨兵，不访问 PanVK：PC 上没有本驱动的适配器，
 * 真的内存对象与缓冲无法创建。判据是调用次序与参数，交回的取值写进记录。
 * 可写映射打开时，导入交回槽位里的内存对象，映射交回按大小清零的内存。 */
static HRESULT
fake_memory_import(struct d3d12_device *dev, uint32_t h_allocation,
                   void *h_rt_resource, uint64_t size, uint64_t va_alignment,
                   uint32_t vk_memory_properties, bool runtime_residency,
                   void **out_memory, uint64_t *out_address,
                   bool *out_allocation_owned)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "memory:import");

   (void)dev;
   if (rec != NULL) {
      rec->h_allocation = h_allocation;
      rec->h_rt_resource = h_rt_resource;
      rec->size = size;
      rec->alignment = va_alignment;
      rec->vk_memory_properties = vk_memory_properties;
      rec->runtime_residency = runtime_residency;
   }
   /* 注入的失败按真实导入的做法不写输出；分配管理权回假（BO 没有被 kmod
    * 接管），前端据此调核心层 pfnDeallocateCb。 */
   if (fail_memory_import_hr != S_OK) {
      if (out_memory != NULL)
         *out_memory = NULL;
      if (out_address != NULL)
         *out_address = 0;
      if (out_allocation_owned != NULL)
         *out_allocation_owned = false;
      return fail_memory_import_hr;
   }
   if (writable_map_on) {
      uint64_t address = 0;
      struct d3d12_fake_writable_slot *slot = writable_alloc(size, &address);

      if (slot == NULL) {
         if (out_memory != NULL)
            *out_memory = NULL;
         if (out_address != NULL)
            *out_address = 0;
         if (out_allocation_owned != NULL)
            *out_allocation_owned = false;
         return E_OUTOFMEMORY;
      }
      if (out_memory != NULL) {
         *out_memory = slot;
         if (rec != NULL)
            rec->handle = slot;
      }
      if (out_address != NULL) {
         *out_address = address;
         if (rec != NULL)
            rec->address = address;
      }
      if (out_allocation_owned != NULL) {
         *out_allocation_owned = import_owned;
         if (rec != NULL)
            rec->allocation_owned = import_owned;
      }
      return S_OK;
   }
   if (out_memory != NULL) {
      *out_memory = &fake_memory_object;
      if (rec != NULL)
         rec->handle = *out_memory;
   }
   if (out_address != NULL) {
      *out_address = D3D12_FAKE_BACKEND_MEMORY_ADDRESS;
      if (rec != NULL)
         rec->address = *out_address;
   }
   if (out_allocation_owned != NULL) {
      *out_allocation_owned = import_owned;
      if (rec != NULL)
         rec->allocation_owned = import_owned;
   }
   return S_OK;
}

/* 按给定地址导入：与导入相同，只是把交回的 GPU 地址换成调用方给的地址（真的
 * PanVK 按这个地址取址并映射）。记录里 address 是收到的地址。可写映射打开时
 * 照导入分配一个槽位，交回的地址仍是给定的那一个。 */
static HRESULT
fake_memory_import_at(struct d3d12_device *dev, uint32_t h_allocation,
                      void *h_rt_resource, uint64_t size, uint64_t address,
                      uint64_t va_alignment, uint32_t vk_memory_properties,
                      bool runtime_residency, void **out_memory,
                      uint64_t *out_address, bool *out_allocation_owned)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "memory:import_at");

   (void)dev;
   if (rec != NULL) {
      rec->h_allocation = h_allocation;
      rec->h_rt_resource = h_rt_resource;
      rec->size = size;
      rec->alignment = va_alignment;
      rec->vk_memory_properties = vk_memory_properties;
      rec->runtime_residency = runtime_residency;
      rec->address = address;
   }
   /* 注入的失败按真实导入的做法不写输出；分配管理权回假（BO 没有被 kmod
    * 接管），前端据此调核心层 pfnDeallocateCb。 */
   if (fail_memory_import_at_hr != S_OK) {
      if (out_memory != NULL)
         *out_memory = NULL;
      if (out_address != NULL)
         *out_address = 0;
      if (out_allocation_owned != NULL)
         *out_allocation_owned = false;
      return fail_memory_import_at_hr;
   }
   if (writable_map_on) {
      uint64_t slot_address = 0;
      struct d3d12_fake_writable_slot *slot = writable_alloc(size, &slot_address);

      if (slot == NULL) {
         if (out_memory != NULL)
            *out_memory = NULL;
         if (out_address != NULL)
            *out_address = 0;
         if (out_allocation_owned != NULL)
            *out_allocation_owned = false;
         return E_OUTOFMEMORY;
      }
      if (out_memory != NULL) {
         *out_memory = slot;
         if (rec != NULL)
            rec->handle = slot;
      }
   } else if (out_memory != NULL) {
      *out_memory = &fake_memory_object;
      if (rec != NULL)
         rec->handle = *out_memory;
   }
   if (out_address != NULL)
      *out_address = address;
   if (out_allocation_owned != NULL) {
      *out_allocation_owned = import_owned;
      if (rec != NULL)
         rec->allocation_owned = import_owned;
   }
   return S_OK;
}

static void
fake_memory_free(struct d3d12_device *dev, void *memory)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "memory:free");

   (void)dev;
   if (rec != NULL) {
      rec->memory = memory;
      rec->handle = memory;
   }
   if (writable_contains(memory))
      writable_release((struct d3d12_fake_writable_slot *)memory);
}

static HRESULT
fake_memory_map(struct d3d12_device *dev, void *memory, void **out_ptr)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "memory:map");

   (void)dev;
   if (rec != NULL)
      rec->memory = memory;
   if (fail_memory_map_hr != S_OK) {
      if (out_ptr != NULL)
         *out_ptr = NULL;
      return fail_memory_map_hr;
   }
   if (writable_contains(memory)) {
      void *ptr = writable_map_slot((struct d3d12_fake_writable_slot *)memory);

      if (out_ptr != NULL)
         *out_ptr = ptr;
      if (rec != NULL)
         rec->handle = ptr;
      if (ptr == NULL)
         return E_OUTOFMEMORY;
      return S_OK;
   }
   void *ptr = readonly_map_pointer();

   if (out_ptr != NULL)
      *out_ptr = ptr;
   if (rec != NULL)
      rec->handle = ptr;
   if (ptr == NULL)
      return E_OUTOFMEMORY;
   return S_OK;
}

static HRESULT
fake_memory_unmap(struct d3d12_device *dev, void *memory)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "memory:unmap");

   (void)dev;
   if (rec != NULL) {
      rec->memory = memory;
      rec->handle = memory;
   }
   return S_OK;
}

/* 分配日志属主一项：不改内存调用记录与步骤表，单独记进 owner_calls。序号与内存
 * 调用共用，用例按它核对属主在 memory:free 之前。 */
static void
fake_memory_set_log_owner(struct d3d12_device *dev, void *memory, uint64_t owner)
{
   (void)dev;

   if (owner_call_count < D3D12_FAKE_BACKEND_OWNER_CALLS) {
      struct d3d12_fake_backend_owner_call *rec =
         &owner_calls[owner_call_count];

      memset(rec, 0, sizeof(*rec));
      rec->memory = memory;
      rec->owner = owner;
      rec->seq = call_seq;
   }
   call_seq++;
   owner_call_count++;
}

/* 打开：与导入交回同一个内存对象与地址（PC 上没有 PanVK，判据是调用次序与参数）。
 * 不交回分配管理权（这一项没有那个输出）：打开的分配始终不归本进程。 */
static HRESULT
fake_memory_open(struct d3d12_device *dev, uint32_t h_allocation, uint64_t size,
                 uint64_t va_alignment, uint32_t vk_memory_properties,
                 bool no_mmap, void **out_memory, uint64_t *out_address)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "memory:open");

   (void)dev;
   if (rec != NULL) {
      rec->h_allocation = h_allocation;
      rec->size = size;
      rec->alignment = va_alignment;
      rec->vk_memory_properties = vk_memory_properties;
      rec->no_mmap = no_mmap;
   }
   if (fail_memory_open_hr != S_OK) {
      if (out_memory != NULL)
         *out_memory = NULL;
      if (out_address != NULL)
         *out_address = 0;
      return fail_memory_open_hr;
   }
   if (out_memory != NULL) {
      *out_memory = &fake_memory_object;
      if (rec != NULL)
         rec->handle = *out_memory;
   }
   if (out_address != NULL) {
      *out_address = D3D12_FAKE_BACKEND_MEMORY_ADDRESS;
      if (rec != NULL)
         rec->address = *out_address;
   }
   return S_OK;
}

static HRESULT
fake_buffer_create(struct d3d12_device *dev, void *memory, uint64_t offset,
                   uint64_t size, void **out_buffer, uint64_t *out_address)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "buffer:create");

   (void)dev;
   if (rec != NULL) {
      rec->memory = memory;
      rec->offset = offset;
      rec->size = size;
   }
   /* 注入的失败按真实建缓冲的做法不写输出。 */
   if (fail_buffer_create_hr != S_OK) {
      if (out_buffer != NULL)
         *out_buffer = NULL;
      if (out_address != NULL)
         *out_address = 0;
      return fail_buffer_create_hr;
   }
   if (out_buffer != NULL) {
      *out_buffer = &fake_buffer_object;
      if (rec != NULL)
         rec->handle = *out_buffer;
   }
   if (out_address != NULL) {
      *out_address = D3D12_FAKE_BACKEND_MEMORY_ADDRESS + offset;
      if (rec != NULL)
         rec->address = *out_address;
   }
   return S_OK;
}

static void
fake_buffer_destroy(struct d3d12_device *dev, void *buffer)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "buffer:destroy");

   (void)dev;
   if (rec != NULL)
      rec->handle = buffer;
}

/* 让出与收回只记调用。假的 PanVK 一侧只有一个内存对象哨兵，分不清两个堆，因此
 * 让出一律回"这次刚让出"；重复让出的回滚不在单测里模拟（真实现由 kmod 的
 * ALREADY 区分）。 */
static HRESULT
fake_memory_offer(struct d3d12_device *dev, void *memory,
                  bool *out_newly_offered)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "memory:offer");

   (void)dev;
   if (rec != NULL) {
      rec->memory = memory;
      rec->newly_offered = true;
   }
   if (out_newly_offered != NULL)
      *out_newly_offered = true;
   return S_OK;
}

static HRESULT
fake_memory_reclaim(struct d3d12_device *dev, void *memory)
{
   struct d3d12_fake_backend_memory_call *rec = fake_memory_record(
      "memory:reclaim");
   int call = memory_reclaim_calls++;

   (void)dev;
   if (rec != NULL) {
      rec->memory = memory;
      rec->handle = memory;
   }
   return call == fail_memory_reclaim_at ? E_FAIL : S_OK;
}

/* 记一条队列三项的调用：先按调用次序记进 steps（与五步的建立、拆除共用一条
 * 记录表），再装进队列调用记录。上限之外的调用只计数。调用方持 queue_lock。 */
static struct d3d12_fake_backend_queue_call *
fake_queue_record(const char *name)
{
   struct d3d12_fake_backend_queue_call *rec = NULL;

   if (queue_call_count < D3D12_FAKE_BACKEND_QUEUE_CALLS) {
      rec = &queue_calls[queue_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   queue_call_count++;
   record(name);
   return rec;
}

/* 下面的三个假实现只记调用与交回哨兵，不碰 PanVK：PC 上没有本驱动的适配器，
 * 真的队列无法创建。判据是调用次序、参数与交回的取值。 */
static HRESULT
fake_queue_create(struct d3d12_device *dev, void *h_rt_command_queue,
                  uint32_t priority, void **out_queue)
{
   struct d3d12_fake_backend_queue_call *rec;

   (void)dev;
   simple_mtx_lock(&queue_lock);
   rec = fake_queue_record("queue:create");
   if (rec != NULL) {
      rec->h_rt_command_queue = h_rt_command_queue;
      rec->priority = priority;
   }
   /* 注入的失败按真实建队列的做法不写输出。 */
   if (out_queue != NULL)
      *out_queue = NULL;
   if (fail_queue_create_hr != S_OK) {
      simple_mtx_unlock(&queue_lock);
      return fail_queue_create_hr;
   }
   if (out_queue != NULL) {
      *out_queue = distinct_queues
                      ? &fake_queue_objects[distinct_queue_next++ %
                                            D3D12_FAKE_BACKEND_DISTINCT_QUEUES]
                      : &fake_queue_object;
      if (fake_queue_index(*out_queue) >= 0)
         fake_queue_gone[fake_queue_index(*out_queue)] = false;
      if (rec != NULL)
         rec->queue = *out_queue;
   }
   simple_mtx_unlock(&queue_lock);
   return S_OK;
}

/* 假 kmod 的拆队列：记一条调用记录与本次的 skip_wait，按注入的码返回。 */
static HRESULT
fake_queue_destroy(struct d3d12_device *dev, void *queue, bool skip_wait)
{
   struct d3d12_fake_backend_queue_call *rec;
   HRESULT hr;

   (void)dev;
   simple_mtx_lock(&queue_lock);
   rec = fake_queue_record("queue:destroy");
   if (rec != NULL)
      rec->queue = queue;
   last_queue_destroy_skip_wait = skip_wait;
   if (distinct_queues && fake_queue_index(queue) >= 0)
      fake_queue_gone[fake_queue_index(queue)] = true;
   hr = fail_queue_destroy_hr;
   simple_mtx_unlock(&queue_lock);
   return hr;
}

/* 时间戳一项：只记调用次数与失败注入，交回头文件里的两个固定值。取不到时按真实
 * 后端的做法不交回输出（两项为 0）。 */
static bool
fake_timestamp_info(struct d3d12_device *dev, uint64_t *out_frequency,
                    uint64_t *out_counter)
{
   bool fail;

   (void)dev;
   simple_mtx_lock(&queue_lock);
   timestamp_call_count++;
   fail = fail_timestamp_info;
   simple_mtx_unlock(&queue_lock);

   if (out_frequency != NULL)
      *out_frequency = 0;
   if (out_counter != NULL)
      *out_counter = 0;

   if (fail)
      return false;

   if (out_frequency != NULL)
      *out_frequency = D3D12_FAKE_BACKEND_TIMESTAMP_FREQUENCY;
   if (out_counter != NULL)
      *out_counter = D3D12_FAKE_BACKEND_TIMESTAMP_COUNTER;
   return true;
}

/* 设备丢失查询一项：只回可设的取值，不记调用、不碰 PanVK。 */
static bool
fake_device_lost(struct d3d12_device *dev)
{
   bool lost;

   (void)dev;
   simple_mtx_lock(&queue_lock);
   lost = fake_device_lost_state;
   simple_mtx_unlock(&queue_lock);
   return lost;
}

static HRESULT
fake_queue_submit_impl(struct d3d12_device *dev, void *queue,
                       void *const *init_query_pools,
                       uint32_t init_query_pool_count, void *const *cmdbufs,
                       uint32_t count, const char *name,
                       const struct pan_wddm_submit_markers *markers,
                       uint64_t *out_point)
{
   struct d3d12_fake_backend_queue_call *rec;
   uint32_t i;

   (void)dev;
   simple_mtx_lock(&queue_lock);
   rec = fake_queue_record(name);
   if (rec != NULL) {
      rec->queue = queue;
      rec->cmdbufs = cmdbufs;
      rec->count = count;
      /* 本批要初始化的查询池：前端的数组在提交返回后释放，记前几项的原值。 */
      rec->init_count = init_query_pool_count;
      if (init_query_pools != NULL) {
         rec->init_pool_values_count =
            init_query_pool_count < D3D12_FAKE_BACKEND_QUEUE_CMDBUFS
               ? init_query_pool_count
               : D3D12_FAKE_BACKEND_QUEUE_CMDBUFS;
         for (i = 0; i < rec->init_pool_values_count; i++)
            rec->init_pool_values[i] = init_query_pools[i];
      }
      /* 前端交来的数组在提交返回后释放，记录前几项的原值供用例核对拼接次序。 */
      if (cmdbufs != NULL) {
         rec->cmdbuf_values_count =
            count < D3D12_FAKE_BACKEND_QUEUE_CMDBUFS
               ? count
               : D3D12_FAKE_BACKEND_QUEUE_CMDBUFS;
         for (i = 0; i < rec->cmdbuf_values_count; i++)
            rec->cmdbuf_values[i] = cmdbufs[i];
      }
      /* 标记数据的数组与结构在提交返回后失效，这里深拷贝：项数、低位数组与历史
       * 缓冲句柄都照原值记下（超出记录容量的只记原个数）。 */
      if (markers != NULL) {
         uint32_t b;

         rec->has_markers = true;
         rec->markers.log_type = markers->log_type;
         rec->markers.render_cb_sequence = markers->render_cb_sequence;
         rec->markers.batch_count = markers->batch_count;
         rec->markers.history_buffer_count = markers->history_buffer_count;
         rec->markers.batches_recorded =
            markers->batch_count < D3D12_FAKE_BACKEND_MARKER_BATCHES
               ? markers->batch_count
               : D3D12_FAKE_BACKEND_MARKER_BATCHES;
         for (b = 0; b < rec->markers.batches_recorded; b++) {
            const struct pan_wddm_batched_marker *src = &markers->batches[b];
            struct d3d12_fake_backend_marker_batch *dst =
               &rec->markers.batches[b];
            uint32_t l;

            dst->rt_command_list = src->rt_command_list;
            dst->apiseq_high = src->apiseq_high;
            dst->apiseq_low_count = src->apiseq_low_count;
            if (src->apiseq_low != NULL) {
               const uint32_t n =
                  src->apiseq_low_count < D3D12_FAKE_BACKEND_MARKER_LOWS
                     ? src->apiseq_low_count
                     : D3D12_FAKE_BACKEND_MARKER_LOWS;

               for (l = 0; l < n; l++)
                  dst->apiseq_low[l] = src->apiseq_low[l];
            }
         }
         rec->markers.history_buffers_recorded =
            markers->history_buffer_count < D3D12_FAKE_BACKEND_MARKER_BATCHES
               ? markers->history_buffer_count
               : D3D12_FAKE_BACKEND_MARKER_BATCHES;
         if (markers->history_buffers != NULL) {
            for (i = 0; i < rec->markers.history_buffers_recorded; i++)
               rec->markers.history_buffers[i] = markers->history_buffers[i];
         }
      }
   }
   /* 注入的失败按真实提交的做法不写输出、不推进点。 */
   if (fail_queue_submit_hr != S_OK) {
      simple_mtx_unlock(&queue_lock);
      return fail_queue_submit_hr;
   }
   next_queue_point++;
   if (out_point != NULL)
      *out_point = next_queue_point;
   if (rec != NULL)
      rec->point = next_queue_point;
   /* 命令记录里属于这一次提交的命令缓冲、还没交出的各条记下交出的队列。 */
   if (cmdbufs != NULL) {
      int n = cmd_call_count < D3D12_FAKE_BACKEND_CMD_CALLS
                 ? cmd_call_count
                 : D3D12_FAKE_BACKEND_CMD_CALLS;

      for (int c = 0; c < n; c++) {
         if (cmd_calls[c].submit_queue != NULL || cmd_calls[c].cmdbuf == NULL)
            continue;
         for (i = 0; i < count; i++) {
            if (cmdbufs[i] == cmd_calls[c].cmdbuf) {
               cmd_calls[c].submit_queue = queue;
               break;
            }
         }
      }
   }
   simple_mtx_unlock(&queue_lock);
   return S_OK;
}

/* 队列三项里的提交：不带标记，名字记成 "queue:submit"。 */
static HRESULT
fake_queue_submit(struct d3d12_device *dev, void *queue,
                  void *const *init_query_pools,
                  uint32_t init_query_pool_count, void *const *cmdbufs,
                  uint32_t count, uint64_t *out_point)
{
   return fake_queue_submit_impl(dev, queue, init_query_pools,
                                 init_query_pool_count, cmdbufs, count,
                                 "queue:submit", NULL, out_point);
}

/* 带标记的提交：markers 为空时与前一项相同（记成 "queue:submit"）；非空时记成
 * "queue:submit_markers" 并深拷贝标记数据，供后面的标记单测读。 */
static HRESULT
fake_queue_submit_markers(
   struct d3d12_device *dev, void *queue, void *const *init_query_pools,
   uint32_t init_query_pool_count, void *const *cmdbufs, uint32_t count,
   const struct pan_wddm_submit_markers *markers, uint64_t *out_point)
{
   return fake_queue_submit_impl(dev, queue, init_query_pools,
                                 init_query_pool_count, cmdbufs, count,
                                 markers != NULL ? "queue:submit_markers"
                                                 : "queue:submit",
                                 markers, out_point);
}

static struct d3d12_fake_backend_bind_call *
fake_bind_record(const char *name)
{
   struct d3d12_fake_backend_bind_call *rec = NULL;

   if (bind_call_count < D3D12_FAKE_BACKEND_BIND_CALLS) {
      rec = &bind_calls[bind_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   bind_call_count++;
   record(name);
   return rec;
}

static void *
fake_bind_set_handle(void)
{
   uint32_t id = next_bind_set_id++;

   /* 32 字节对齐的哨兵。前端只保存这个指针，不读它指向的内存。 */
   return (void *)(uintptr_t)(0xD12B0000ull + (uint64_t)id * 32u);
}

static HRESULT
fake_heap_set_create(struct d3d12_device *dev, uint32_t set_index,
                     uint64_t gpu_address, void *cpu_address,
                     uint32_t desc_count, void **out)
{
   struct d3d12_fake_backend_bind_call *rec =
      fake_bind_record("bind:heap_set_create");
   int attempt;

   (void)dev;
   heap_set_create_calls++;
   attempt = heap_set_create_calls;
   if (rec != NULL) {
      rec->set_index = set_index;
      rec->gpu_address = gpu_address;
      rec->cpu_address = cpu_address;
      rec->desc_count = desc_count;
   }
   if (out == NULL)
      return E_FAIL;
   if (fail_heap_set_create_hr != S_OK &&
       (fail_heap_set_create_nth == 0 || fail_heap_set_create_nth == attempt))
      return fail_heap_set_create_hr;
   *out = fake_bind_set_handle();
   if (rec != NULL)
      rec->handle = *out;
   return S_OK;
}

static void
fake_heap_set_destroy(struct d3d12_device *dev, void *set)
{
   struct d3d12_fake_backend_bind_call *rec =
      fake_bind_record("bind:heap_set_destroy");

   (void)dev;
   if (rec != NULL)
      rec->handle = set;
}

static HRESULT
fake_cmd_bind_heap_sets(struct d3d12_device *dev, void *cmdbuf, uint32_t stages,
                        void *const sets[4])
{
   struct d3d12_fake_backend_bind_call *rec =
      fake_bind_record("bind:cmd_bind_heap_sets");
   uint32_t i;

   (void)dev;
   if (rec != NULL) {
      rec->stages = stages;
      if (sets != NULL) {
         for (i = 0; i < 4; i++)
            rec->sets[i] = sets[i];
      }
   }
   if (cmdbuf == NULL || sets == NULL)
      return E_FAIL;
   return S_OK;
}

static HRESULT
fake_cmd_push_root(struct d3d12_device *dev, void *cmdbuf, uint32_t stages,
                   const uint32_t *push, uint32_t dwords)
{
   struct d3d12_fake_backend_bind_call *rec =
      fake_bind_record("bind:cmd_push_root");

   (void)dev;
   (void)push;
   if (rec != NULL) {
      rec->stages = stages;
      rec->dwords = dwords;
   }
   if (cmdbuf == NULL || (dwords != 0 && push == NULL) || dwords > 64u)
      return E_FAIL;
   return S_OK;
}

/* 记一条命令项的调用：先按调用次序记进 steps（与各步的建立、拆除共用一条
 * 记录表），再装进命令调用记录。上限之外的调用只计数。 */
static struct d3d12_fake_backend_cmd_call *
fake_cmd_record(const char *name)
{
   struct d3d12_fake_backend_cmd_call *rec = NULL;

   if (cmd_call_count < D3D12_FAKE_BACKEND_CMD_CALLS) {
      rec = &cmd_calls[cmd_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   cmd_call_count++;
   record(name);
   return rec;
}

/* 下面的二十个假实现只记调用与交回哨兵，不碰 PanVK：PC 上没有本驱动的适配器，
 * 真的命令池与命令缓冲无法创建。判据是调用次序、参数与交回的取值。取用带
 * reuse 时按真的实现交回同一句柄（前端据此核对复用路径），为空时交回哨兵。 */
static HRESULT
fake_cmd_pool_create(struct d3d12_device *dev, void **out_pool)
{
   struct d3d12_fake_backend_cmd_call *rec = fake_cmd_record("cmd:pool_create");

   (void)dev;
   /* 注入的失败按真实现的做法不写输出。 */
   if (out_pool != NULL)
      *out_pool = NULL;
   if (fail_cmd_pool_create_hr != S_OK)
      return fail_cmd_pool_create_hr;
   if (out_pool != NULL) {
      *out_pool = &fake_cmd_pool_object;
      if (rec != NULL)
         rec->pool = *out_pool;
   }
   return S_OK;
}

static HRESULT
fake_cmd_pool_reset(struct d3d12_device *dev, void *pool)
{
   struct d3d12_fake_backend_cmd_call *rec = fake_cmd_record("cmd:pool_reset");

   (void)dev;
   if (rec != NULL)
      rec->pool = pool;
   return S_OK;
}

static void
fake_cmd_pool_destroy(struct d3d12_device *dev, void *pool)
{
   struct d3d12_fake_backend_cmd_call *rec = fake_cmd_record("cmd:pool_destroy");

   (void)dev;
   if (rec != NULL)
      rec->pool = pool;
}

static HRESULT
fake_cmdbuf_acquire(struct d3d12_device *dev, void *pool, void *reuse,
                    void **out_cmdbuf)
{
   struct d3d12_fake_backend_cmd_call *rec;

   (void)dev;
   rec = fake_cmd_record("cmd:cmdbuf_acquire");
   if (rec != NULL) {
      rec->pool = pool;
      rec->reuse = reuse;
   }
   if (out_cmdbuf != NULL)
      *out_cmdbuf = NULL;
   /* 注入的失败按真实现的做法不写输出。 */
   if (fail_cmdbuf_acquire_hr != S_OK)
      return fail_cmdbuf_acquire_hr;
   if (out_cmdbuf != NULL) {
      *out_cmdbuf = reuse != NULL ? reuse : &fake_cmd_cmdbuf_object;
      if (rec != NULL)
         rec->cmdbuf = *out_cmdbuf;
   }
   return S_OK;
}

static HRESULT
fake_cmdbuf_end(struct d3d12_device *dev, void *cmdbuf)
{
   struct d3d12_fake_backend_cmd_call *rec = fake_cmd_record("cmd:cmdbuf_end");

   (void)dev;
   if (rec != NULL)
      rec->cmdbuf = cmdbuf;
   return S_OK;
}

static HRESULT
fake_cmd_barrier(struct d3d12_device *dev, void *cmdbuf, uint64_t src_stages,
                 uint64_t src_access, uint64_t dst_stages, uint64_t dst_access)
{
   struct d3d12_fake_backend_cmd_call *rec = fake_cmd_record("cmd:barrier");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->src_stages = src_stages;
      rec->src_access = src_access;
      rec->dst_stages = dst_stages;
      rec->dst_access = dst_access;
   }
   return fail_cmd_barrier_hr;
}

static HRESULT
fake_cmd_copy_buffer(struct d3d12_device *dev, void *cmdbuf, void *dst_buffer,
                     uint64_t dst_offset, void *src_buffer, uint64_t src_offset,
                     uint64_t size)
{
   struct d3d12_fake_backend_cmd_call *rec = fake_cmd_record("cmd:copy_buffer");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->dst_buffer = dst_buffer;
      rec->src_buffer = src_buffer;
      rec->dst_offset = dst_offset;
      rec->src_offset = src_offset;
      rec->size = size;
   }
   return S_OK;
}

static HRESULT
fake_cmd_update_buffer(struct d3d12_device *dev, void *cmdbuf, void *buffer,
                       uint64_t offset, uint64_t size, const void *data)
{
   struct d3d12_fake_backend_cmd_call *rec = fake_cmd_record("cmd:update_buffer");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->dst_buffer = buffer;
      rec->offset = offset;
      rec->size = size;
      rec->data = data;
      rec->data_copy_bytes =
         size < sizeof(rec->data_copy) ? (uint32_t)size
                                       : (uint32_t)sizeof(rec->data_copy);
      if (data != NULL)
         memcpy(rec->data_copy, data, rec->data_copy_bytes);
      else
         rec->data_copy_bytes = 0u;
   }
   return S_OK;
}

static HRESULT
fake_cmd_fill_buffer(struct d3d12_device *dev, void *cmdbuf, void *buffer,
                     uint64_t offset, uint64_t size, uint32_t value)
{
   struct d3d12_fake_backend_cmd_call *rec = fake_cmd_record("cmd:fill_buffer");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->dst_buffer = buffer;
      rec->offset = offset;
      rec->size = size;
      rec->value = value;
   }
   return S_OK;
}

static HRESULT
fake_query_pool_create(struct d3d12_device *dev, uint32_t kind, uint32_t count,
                       uint32_t statistics, void **out_pool)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:query_pool_create");

   (void)dev;
   if (out_pool != NULL)
      *out_pool = NULL;
   if (fail_query_pool_create_hr != S_OK)
      return fail_query_pool_create_hr;
   if (out_pool != NULL) {
      *out_pool = &fake_cmd_query_pool_object;
      if (rec != NULL) {
         rec->pool = *out_pool;
         rec->size = count;
         rec->query_kind = kind;
         rec->statistics = statistics;
      }
   }
   return S_OK;
}

static void
fake_query_pool_destroy(struct d3d12_device *dev, void *pool)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:query_pool_destroy");

   (void)dev;
   if (rec != NULL)
      rec->pool = pool;
}

static HRESULT
fake_query_pool_reset(struct d3d12_device *dev, void *pool, uint32_t first,
                      uint32_t count)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:query_pool_reset");

   (void)dev;
   if (rec != NULL) {
      rec->query_pool = pool;
      rec->first = first;
      rec->count = count;
   }
   return fail_query_pool_reset_hr;
}

static HRESULT
fake_cmd_write_timestamp(struct d3d12_device *dev, void *cmdbuf, void *pool,
                         uint32_t index)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:write_timestamp");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->query_pool = pool;
      rec->index = index;
   }
   return S_OK;
}

static HRESULT
fake_cmd_begin_query(struct d3d12_device *dev, void *cmdbuf, void *pool,
                     uint32_t index, bool precise, bool reset, uint32_t stream)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:begin_query");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->query_pool = pool;
      rec->index = index;
      rec->precise = precise;
      rec->reset = reset;
      rec->stream = stream;
   }
   return fail_cmd_begin_query_hr;
}

static HRESULT
fake_cmd_end_query(struct d3d12_device *dev, void *cmdbuf, void *pool,
                   uint32_t index, uint32_t stream)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:end_query");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->query_pool = pool;
      rec->index = index;
      rec->stream = stream;
   }
   return fail_cmd_end_query_hr;
}

static HRESULT
fake_cmd_copy_query_results(struct d3d12_device *dev, void *cmdbuf, void *pool,
                            uint32_t first, uint32_t count, void *buffer,
                            uint64_t offset, uint64_t stride)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:copy_query_results");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->query_pool = pool;
      rec->first = first;
      rec->count = count;
      rec->dst_buffer = buffer;
      rec->offset = offset;
      rec->stride = stride;
   }
   return S_OK;
}

static HRESULT
fake_cmd_bind_compute_shader(struct d3d12_device *dev, void *cmdbuf,
                             void *shader)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:bind_compute_shader");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->data = shader;
   }
   return S_OK;
}

static HRESULT
fake_cmd_dispatch(struct d3d12_device *dev, void *cmdbuf, uint32_t x,
                  uint32_t y, uint32_t z)
{
   struct d3d12_fake_backend_cmd_call *rec = fake_cmd_record("cmd:dispatch");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->group[0] = x;
      rec->group[1] = y;
      rec->group[2] = z;
   }
   return S_OK;
}

static HRESULT
fake_cmd_dispatch_indirect(struct d3d12_device *dev, void *cmdbuf,
                           void *buffer, uint64_t offset)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:dispatch_indirect");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->dst_buffer = buffer;
      rec->offset = offset;
   }
   return S_OK;
}

/* 改状态的间接执行两项的补丁表：记录里存前 D3D12_FAKE_BACKEND_ISTAT_OPS 项与
 * 32 个取零格式。两项的上限与后端表（d3d12_device.h）相同，假后端的两份结构
 * （d3d12_fake_backend_istat_op 与 d3d12_istat_op）同布局：这里在编译期钉住，
 * 两边改了一处而没改另一处时本文件编译失败。 */
_Static_assert(D3D12_FAKE_BACKEND_ISTAT_OPS == D3D12_ISTAT_MAX_OPS,
               "the fake istat op limit matches the backend table");
_Static_assert(D3D12_FAKE_BACKEND_ISTAT_ZERO_FORMATS ==
                  D3D12_ISTAT_ZERO_FORMAT_COUNT,
               "the fake istat zero format count matches the backend table");
_Static_assert(sizeof(struct d3d12_fake_backend_istat_op) ==
                  sizeof(struct d3d12_istat_op) &&
                  offsetof(struct d3d12_fake_backend_istat_op, kind) ==
                     offsetof(struct d3d12_istat_op, kind) &&
                  offsetof(struct d3d12_fake_backend_istat_op, src_offset) ==
                     offsetof(struct d3d12_istat_op, src_offset) &&
                  offsetof(struct d3d12_fake_backend_istat_op, dst) ==
                     offsetof(struct d3d12_istat_op, dst) &&
                  offsetof(struct d3d12_fake_backend_istat_op, reserved) ==
                     offsetof(struct d3d12_istat_op, reserved),
               "the fake istat op has the backend table layout");

/* 把补丁表与空视图参数复制进记录：项数照记，项与取零格式各取前几项。desc 为空时
 * 这一段写 0（真后端收到空指针时由 PanVK 一侧写原因拒绝，假后端不判定取值）。 */
static void
fake_istat_record(struct d3d12_fake_backend_istat_record *rec,
                  const struct d3d12_istat_desc *desc)
{
   memset(rec, 0, sizeof(*rec));

   if (desc == NULL)
      return;

   rec->op_count = desc->op_count;
   rec->restart16 = desc->restart16;
   rec->restart32 = desc->restart32;
   rec->zero_vb = desc->zero_vb;
   rec->zero_vb_size = desc->zero_vb_size;

   const uint32_t items = desc->op_count < D3D12_FAKE_BACKEND_ISTAT_OPS
                             ? desc->op_count
                             : D3D12_FAKE_BACKEND_ISTAT_OPS;

   for (uint32_t i = 0; desc->ops != NULL && i < items; i++) {
      rec->ops[i] = (struct d3d12_fake_backend_istat_op){
         .kind = desc->ops[i].kind,
         .src_offset = desc->ops[i].src_offset,
         .dst = desc->ops[i].dst,
         .reserved = desc->ops[i].reserved,
      };
   }

   for (unsigned i = 0; i < D3D12_FAKE_BACKEND_ISTAT_ZERO_FORMATS; i++)
      rec->zero_formats[i] = desc->zero_formats[i];
}

/* 改状态的间接派发：两个缓冲与四个取值、条数与补丁表照记；失败注入照记一条。 */
static HRESULT
fake_cmd_dispatch_indirect_state(
   struct d3d12_device *dev, void *cmdbuf, void *args_buffer,
   uint64_t args_offset, uint32_t args_stride, void *buffer, uint64_t offset,
   uint32_t stride, uint32_t max_count, const struct d3d12_istat_desc *desc)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:dispatch_indirect_state");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->istat_args_buffer = args_buffer;
      rec->istat_args_offset = args_offset;
      rec->istat_args_stride = args_stride;
      rec->istat_buffer = buffer;
      rec->istat_offset = offset;
      rec->istat_stride = stride;
      rec->istat_max_count = max_count;
      fake_istat_record(&rec->istat, desc);
   }
   return fail_cmd_dispatch_indirect_state_hr;
}

/* 改状态的间接光追派发：与上面一项同一套参数与补丁表照记；失败注入照记一条。 */
static HRESULT
fake_cmd_trace_rays_indirect_state(
   struct d3d12_device *dev, void *cmdbuf, void *args_buffer,
   uint64_t args_offset, uint32_t args_stride, void *buffer, uint64_t offset,
   uint32_t stride, uint32_t max_count, const struct d3d12_istat_desc *desc)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:trace_rays_indirect_state");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->istat_args_buffer = args_buffer;
      rec->istat_args_offset = args_offset;
      rec->istat_args_stride = args_stride;
      rec->istat_buffer = buffer;
      rec->istat_offset = offset;
      rec->istat_stride = stride;
      rec->istat_max_count = max_count;
      fake_istat_record(&rec->istat, desc);
   }
   return fail_cmd_trace_rays_indirect_state_hr;
}

/* 设或清谓词：缓冲、偏移与覆盖位照记；失败注入照记一条。 */
static HRESULT
fake_cmd_set_predicate(struct d3d12_device *dev, void *cmdbuf, void *buffer,
                       uint64_t offset, bool cover_meta)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:set_predicate");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->predicate_buffer = buffer;
      rec->predicate_offset = offset;
      rec->predicate_cover_meta = cover_meta;
   }
   return fail_cmd_set_predicate_hr;
}

/* 强制采样数一项：记下命令缓冲与取值，并留一份最后一次的取值供绘制一侧的用例
 * 读（d3d12_fake_backend_last_forced_sample_count）。真实现把取值写进 PanVK 的
 * 命令缓冲，假后端不改命令缓冲。 */
static HRESULT
fake_cmd_set_forced_sample_count(struct d3d12_device *dev, void *cmdbuf,
                                 uint32_t count)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:set_forced_sample_count");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->forced_sample_count = count;
   }
   cmd_last_forced_sample_count = count;
   return S_OK;
}

/* 变换反馈三项：绑缓冲记四个槽的句柄、偏移与窗口大小；开始与结束记四个计数
 * 缓冲的句柄与计数偏移（偏移数组可以为空）。三项各有失败注入。 */
static void
fake_cmd_record_xfb(struct d3d12_fake_backend_cmd_call *rec, void *cmdbuf,
                    void *const slots[4], const uint64_t offsets[4])
{
   uint32_t i;

   if (rec == NULL || slots == NULL)
      return;
   rec->cmdbuf = cmdbuf;
   for (i = 0; i < 4; i++) {
      rec->xfb_slots[i] = slots[i];
      if (offsets != NULL)
         rec->xfb_offsets[i] = offsets[i];
   }
}

static HRESULT
fake_cmd_bind_xfb_buffers(struct d3d12_device *dev, void *cmdbuf,
                          void *const buffers[4], const uint64_t offsets[4],
                          const uint64_t sizes[4])
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:bind_xfb_buffers");
   uint32_t i;

   (void)dev;
   fake_cmd_record_xfb(rec, cmdbuf, buffers, offsets);
   if (rec != NULL) {
      for (i = 0; i < 4; i++)
         rec->xfb_sizes[i] = sizes[i];
   }
   return fail_cmd_bind_xfb_buffers_hr;
}

static HRESULT
fake_cmd_begin_xfb(struct d3d12_device *dev, void *cmdbuf,
                   void *const counters[4], const uint64_t counter_offsets[4])
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:begin_xfb");

   (void)dev;
   fake_cmd_record_xfb(rec, cmdbuf, counters, counter_offsets);
   return fail_cmd_begin_xfb_hr;
}

static HRESULT
fake_cmd_end_xfb(struct d3d12_device *dev, void *cmdbuf,
                 void *const counters[4], const uint64_t counter_offsets[4])
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:end_xfb");

   (void)dev;
   fake_cmd_record_xfb(rec, cmdbuf, counters, counter_offsets);
   return fail_cmd_end_xfb_hr;
}

/* ---- 纹理四项 -------------------------------------------------------------- */

static struct d3d12_fake_backend_image_call *
fake_image_record(const char *name)
{
   struct d3d12_fake_backend_image_call *rec = NULL;

   if (image_call_count < D3D12_FAKE_BACKEND_IMAGE_CALLS) {
      rec = &image_calls[image_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   image_call_count++;
   record(name);
   return rec;
}

/* 把建图像参数逐项记进记录。参数为空时什么也不记。可转换格式表只存指针：
 * 表由调用方交给入口，记录不解引用它。 */
static void
fake_image_record_params(struct d3d12_fake_backend_image_call *rec,
                         const struct d3d12_image_params *params)
{
   if (rec == NULL || params == NULL)
      return;

   rec->type = (uint32_t)params->type;
   rec->format = (uint32_t)params->format;
   rec->width = params->width;
   rec->height = params->height;
   rec->depth_or_layers = params->depth_or_layers;
   rec->mip_levels = params->mip_levels;
   rec->sample_count = params->sample_count;
   rec->usage = params->usage;
   rec->create_flags = params->create_flags;
   rec->layout_mask = params->layout_mask;
   rec->modifier = params->modifier;
   rec->castable_formats = params->castable_formats;
   rec->castable_format_count = params->castable_format_count;
}

/* 查询交回的修饰符：用例显式换上时原样交回；缺省按格式取 PanVK 实际会选的
 * 那一个——PanVK 在 PAN_SUPPORTED_MODIFIERS 的次序里取第一个
 * panvk_image_can_use_mod 与各布局的 test_props 都接受的修饰符。压缩格式在
 * AFBC 里没有内部格式，落到 16x16 交错；深度模板按多平面 AFBC 建，而深度模
 * 板的绑定要求修饰符不带 split、宽块与 YTR，表中第一个合用的是
 * 16x16 SPARSE；其余格式交缺省的 0x92（AFBC 32x8 YTR CBR）。显式修饰符掩码
 * 按调用方给的修饰符建（PanVK 的 VkImageDrmFormatModifierExplicitCreateInfoEXT
 * 路线），交回的就是它。 */
static uint64_t
fake_image_modifier_for(const struct d3d12_image_params *params)
{
   const enum pipe_format format = params->format;

   if (!image_query_modifier_auto)
      return image_query_modifier;
   if (params->layout_mask == D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER)
      return params->modifier;
   if (util_format_is_compressed(format))
      return D3D12_FAKE_BACKEND_IMAGE_MODIFIER_COMPRESSED;
   /* 深度模板按去 AFBC 掩码（修饰符列表只有 16x16 交错与线性）建时，PanVK 按
    * 修饰符名单的次序先选 16x16 交错（panvk_image_get_mod_from_list）。 */
   if (util_format_is_depth_or_stencil(format))
      return params->layout_mask == D3D12_IMAGE_LAYOUT_MASK_NO_AFBC
                ? D3D12_FAKE_MOD_U_INTERLEAVED
                : D3D12_FAKE_BACKEND_IMAGE_MODIFIER_DS;
   return image_query_modifier;
}

static HRESULT
fake_image_query(struct d3d12_device *dev,
                 const struct d3d12_image_params *params,
                 struct d3d12_texture_info *out_info)
{
   struct d3d12_fake_backend_image_call *rec =
      fake_image_record("image:query");

   (void)dev;
   fake_image_record_params(rec, params);
   if (params == NULL || out_info == NULL)
      return E_FAIL;
   /* 用例注入的失败只落在指定的布局掩码上：显式修饰符掩码一处，计划那一次
    * （普通掩码）仍然交回。 */
   if (fail_image_query_mask != 0 &&
       params->layout_mask == fail_image_query_mask)
      return fail_image_query_hr;
   /* 与 PanVK 一致：线性 tiling 只回答 1 采样（panvk_physical_device.c 的图像
    * 格式能力），仅线性掩码的多重采样图像无法创建，查询返回 E_FAIL。 */
   if (params->layout_mask == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY &&
       params->sample_count > 1)
      return E_FAIL;

   *out_info = (struct d3d12_texture_info){
      .size = image_query_size,
      .alignment = image_query_alignment,
      .layout = image_query_layout,
      .plane_count = image_query_plane_count,
      .modifier = fake_image_modifier_for(params),
      .shared_layout_match = image_query_layout_match,
      .shared_layout_diff = image_query_layout_match ? NULL : "data size",
   };
   if (rec != NULL) {
      rec->out_modifier = out_info->modifier;
      rec->shared_layout_match = out_info->shared_layout_match;
      rec->shared_layout_diff = out_info->shared_layout_diff;
   }
   return S_OK;
}

/* "能否用显式修饰符"一项的条件回答。条件照 PanVK 一侧
 * panvk_d3d12_image.c 的 panvk_d3d12_image_explicit_unusable 与它调用的
 * panvk_d3d12_image_afbc_unusable 里前端看得见的字段（出处：同文件的显式修饰符
 * 形状核对与 AFBC 资格核对）：
 *   - 图像二维、单采样、不是深度模板；
 *   - 修饰符是线性、AFBC 或 16x16 交错；
 *   - AFBC 不能带存储用途；
 *   - 16x16 交错不收多平面格式，也不收带块文本视图兼容位的图像。
 * 假后端不建模的部分：AFBC 的格式集合与架构条件、GPU 是否报告 AFBC 都要读物理
 * 设备的事实，假后端没有物理设备；多层显式布局的层距只在显式线性带行距时适用，
 * 本项按行距 0（只含一项的修饰符列表）调用，与建图像时同一装法。原因串与 PanVK
 * 的相同，调用方只写一次。 */
static const char *
fake_image_explicit_unusable(const struct d3d12_image_params *params)
{
   if (params->type != D3D12DDI_RT_TEXTURE2D)
      return "an explicitly modified image is 2D";
   if (params->sample_count != 1u)
      return "an explicitly modified image is single-sampled";
   if (util_format_is_depth_or_stencil(params->format))
      return "an explicitly modified image has a color format";

   /* 与 PanVK 的同名判定一样查可共享布局表（AFBC 只收 0x51）。 */
   if (pan_wddm_shared_mod_find(params->modifier) == NULL)
      return "the modifier is not in the shareable layout table";

   if (D3D12_FAKE_IS_AFBC(params->modifier) &&
       (params->usage & D3D12_IMAGE_USAGE_STORAGE) != 0)
      return "a storage image cannot use AFBC";

   if (params->modifier == D3D12_FAKE_MOD_U_INTERLEAVED) {
      if (util_format_get_num_planes(params->format) > 1)
         return "a multiplanar format cannot use the 16x16 block u-interleaved "
                "modifier";
      if ((params->create_flags &
           D3D12_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE) != 0)
         return "a block-texel-view-compatible image cannot use the 16x16 "
                "block u-interleaved modifier";
   }

   return NULL;
}

static bool
fake_image_explicit_usable(struct d3d12_device *dev,
                           const struct d3d12_image_params *params,
                           const char **out_reason)
{
   struct d3d12_fake_backend_explicit_call *rec = NULL;
   const char *reason = NULL;

   (void)dev;
   if (explicit_call_count < D3D12_FAKE_BACKEND_EXPLICIT_CALLS)
      rec = &explicit_calls[explicit_call_count];
   explicit_call_count++;
   if (rec != NULL) {
      memset(rec, 0, sizeof(*rec));
      rec->name = "image:explicit";
      if (params != NULL) {
         rec->type = (uint32_t)params->type;
         rec->format = (uint32_t)params->format;
         rec->width = params->width;
         rec->height = params->height;
         rec->depth_or_layers = params->depth_or_layers;
         rec->mip_levels = params->mip_levels;
         rec->sample_count = params->sample_count;
         rec->layout_mask = params->layout_mask;
         rec->modifier = params->modifier;
      }
   }

   if (out_reason != NULL)
      *out_reason = NULL;
   if (params == NULL || out_reason == NULL)
      return false;

   if (explicit_usable_forced >= 0) {
      if (explicit_usable_forced == 0)
         reason = explicit_usable_forced_reason != NULL
                     ? explicit_usable_forced_reason
                     : "the fake backend rejects the explicit modifier";
   } else {
      reason = fake_image_explicit_unusable(params);
   }

   if (rec != NULL) {
      rec->usable = reason == NULL;
      rec->reason = reason;
   }
   if (reason != NULL) {
      *out_reason = reason;
      return false;
   }
   return true;
}

static HRESULT
fake_image_create(struct d3d12_device *dev,
                  const struct d3d12_image_params *params, void *memory,
                  uint64_t offset, void **out_image, uint64_t *out_address)
{
   struct d3d12_fake_backend_image_call *rec =
      fake_image_record("image:create");

   (void)dev;
   fake_image_record_params(rec, params);
   if (rec != NULL) {
      rec->memory = memory;
      rec->offset = offset;
   }
   if (params == NULL || memory == NULL || out_image == NULL ||
       out_address == NULL)
      return E_FAIL;
   if (fail_image_create_hr != S_OK) {
      if (rec != NULL)
         rec->handle = NULL;
      return fail_image_create_hr;
   }

   *out_image = &fake_image_object;
   *out_address = D3D12_FAKE_BACKEND_IMAGE_ADDRESS_BASE + offset;
   if (rec != NULL) {
      rec->handle = *out_image;
      rec->address = *out_address;
   }
   return S_OK;
}

static void
fake_image_destroy(struct d3d12_device *dev, void *image)
{
   struct d3d12_fake_backend_image_call *rec =
      fake_image_record("image:destroy");

   (void)dev;
   if (rec != NULL)
      rec->handle = image;
}

static HRESULT
fake_image_subresource(struct d3d12_device *dev, void *image, unsigned plane,
                       unsigned mip_level, unsigned array_layer,
                       struct d3d12_texture_subresource_info *out_info)
{
   struct d3d12_fake_backend_image_call *rec =
      fake_image_record("image:subresource");

   (void)dev;
   if (rec != NULL) {
      rec->handle = image;
      rec->plane = plane;
      rec->mip_level = mip_level;
      rec->array_layer = array_layer;
   }
   if (image == NULL || out_info == NULL)
      return E_FAIL;

   *out_info = (struct d3d12_texture_subresource_info){
      .offset = D3D12_FAKE_BACKEND_IMAGE_SUB_OFFSET,
      .size = D3D12_FAKE_BACKEND_IMAGE_SUB_SIZE,
      .row_pitch = D3D12_FAKE_BACKEND_IMAGE_SUB_ROW_PITCH,
      .depth_pitch = D3D12_FAKE_BACKEND_IMAGE_SUB_DEPTH_PITCH,
      .array_pitch = D3D12_FAKE_BACKEND_IMAGE_SUB_ARRAY_PITCH,
      .afbc_header_offset = 0,
      .afbc_header_size = 0,
   };
   return S_OK;
}

/* 最近一次按视频路线建立的图像的建图像参数，子资源一项按它回答。 */
static struct d3d12_image_params video_image_params;

/* 一个平面在一层里的字节数：行距 × 平面高度，色度平面是半高。 */
static uint64_t
video_image_plane_bytes(const struct d3d12_image_params *params, unsigned plane)
{
   const uint64_t rows = plane == 0 ? params->height : params->height / 2u;

   return params->row_pitch * rows;
}

static HRESULT
fake_video_image_query(struct d3d12_device *dev,
                       const struct d3d12_image_params *params,
                       struct d3d12_texture_info *out_info)
{
   HRESULT hr = fake_image_query(dev, params, out_info);
   uint64_t size = 0;

   if (FAILED(hr))
      return hr;
   for (unsigned plane = 0; plane < params->plane_count; plane++) {
      const uint64_t end =
         params->plane_offset[plane] +
         (uint64_t)(params->depth_or_layers - 1u) * params->array_pitch +
         video_image_plane_bytes(params, plane);

      if (end > size)
         size = end;
   }
   *out_info = (struct d3d12_texture_info){
      .size = size,
      .alignment = D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
      .layout = D3D12_IMAGE_LAYOUT_LINEAR,
      .plane_count = params->plane_count,
   };
   return S_OK;
}

static HRESULT
fake_video_image_create(struct d3d12_device *dev,
                        const struct d3d12_image_params *params, void *memory,
                        uint64_t offset, void **out_image,
                        uint64_t *out_address)
{
   HRESULT hr = fake_image_create(dev, params, memory, offset, out_image,
                                  out_address);

   if (SUCCEEDED(hr))
      video_image_params = *params;
   return hr;
}

static HRESULT
fake_video_image_subresource(struct d3d12_device *dev, void *image,
                             unsigned plane, unsigned mip_level,
                             unsigned array_layer,
                             struct d3d12_texture_subresource_info *out_info)
{
   const struct d3d12_image_params *params = &video_image_params;
   HRESULT hr = fake_image_subresource(dev, image, plane, mip_level,
                                       array_layer, out_info);

   if (FAILED(hr))
      return hr;
   if (plane >= params->plane_count)
      return E_FAIL;
   *out_info = (struct d3d12_texture_subresource_info){
      .offset = params->plane_offset[plane] +
                (uint64_t)array_layer * params->array_pitch,
      .size = video_image_plane_bytes(params, plane),
      .row_pitch = params->row_pitch,
      .depth_pitch = video_image_plane_bytes(params, plane),
      .array_pitch = params->array_pitch,
   };
   return S_OK;
}

void
d3d12_fake_backend_video_images(struct d3d12_device_backend *table)
{
   memset(&video_image_params, 0, sizeof(video_image_params));
   table->image_query = fake_video_image_query;
   table->image_create = fake_video_image_create;
   table->image_subresource = fake_video_image_subresource;
}

/* 格式能力一项：记下被问的 pipe 格式，交回固定的四组量。 */
static HRESULT
fake_format_features(struct d3d12_device *dev, uint32_t pipe_format,
                     struct d3d12_format_features *out_info)
{
   struct d3d12_fake_backend_format_call *rec = NULL;

   if (format_call_count < D3D12_FAKE_BACKEND_FORMAT_CALLS) {
      rec = &format_calls[format_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = "format:features";
      rec->pipe_format = pipe_format;
   }
   format_call_count++;
   record("format:features");

   (void)dev;
   if (out_info == NULL)
      return E_FAIL;
   if (format_fail_skip > 0) {
      format_fail_skip--;
   } else if (format_fail_left > 0) {
      format_fail_left--;
      return E_FAIL;
   }

   *out_info = (struct d3d12_format_features){
      .optimal_tiling = format_optimal,
      .linear_tiling = format_linear,
      .buffer = format_buffer,
      .sample_counts = format_samples,
   };
   if (format_fn != NULL)
      format_fn(pipe_format, out_info);

   if (rec != NULL) {
      rec->optimal_tiling = out_info->optimal_tiling;
      rec->linear_tiling = out_info->linear_tiling;
      rec->buffer = out_info->buffer;
      rec->sample_counts = out_info->sample_counts;
   }
   return S_OK;
}

/* 图形能力的缺省值：取 PanVK 在 v10、几何着色器开关打开时启用的一组
 * （panvk_vX_physical_device.c 报告、panvk_d3d12_device.c 按名单启用）：线框、
 * 深度钳制与裁剪、逻辑运算、独立混合、双源、矩形与 Bresenham 线、宽线与
 * maintenance8 都有，平滑线没有；几何段与多视口都有，视口个数上限 16
 * （D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE），几何段要的两项
 * 输出能力（ShaderViewportIndex、ShaderLayer）也有；细分启用，每补丁控制点数
 * 上限 32、细分代数上限 64（PanVK 在 v10 报的两个上限）；顶点输入 32 个绑定与 32 个
 * 属性（v10 起），步长上限 65535（MESA_VK_MAX_VERTEX_BINDING_STRIDE），divisor
 * 上限 UINT32_MAX，divisor 0 可用。变换反馈取 PanVK 在 v10 的报告
 * （VK-GTS-XFB 的能力与限制）：两项特性启用、三项能力位为真、四个流与四个缓冲、
 * 缓冲大小上限 UINT32_MAX、每流数据 2048 字节、每缓冲数据 512 字节、步长 2048。 */
static struct d3d12_gfx_caps
fake_gfx_caps_default(void)
{
   return (struct d3d12_gfx_caps){
      .fill_mode_non_solid = true,
      .depth_clamp = true,
      .depth_clip_enable = true,
      .logic_op = true,
      .independent_blend = true,
      .dual_src_blend = true,
      .rectangular_lines = true,
      .bresenham_lines = true,
      .smooth_lines = false,
      .wide_lines = true,
      .maintenance8 = true,
      .fragment_shader_barycentric = true,
      .geometry_shader = true,
      .multi_viewport = true,
      .max_viewports = 16u,
      .shader_output_viewport_index = true,
      .shader_output_layer = true,
      /* 多视图：与内部设备在 v10 上的回答一致（multiview 启用、上限 8、两项带
       * 视图实例化的几何与细分特性不报）。 */
      .multiview = true,
      .max_multiview_view_count = 8u,
      .multiview_geometry_shader = false,
      .multiview_tessellation_shader = false,
      .tessellation_shader = true,
      .max_tess_patch_size = 32u,
      .max_tess_generation_level = 64u,
      .transform_feedback = true,
      .geometry_streams = true,
      .xfb_queries = true,
      .xfb_rasterization_stream_select = true,
      .xfb_streams_lines_triangles = true,
      .max_xfb_streams = 4u,
      .max_xfb_buffers = 4u,
      .max_xfb_buffer_size = 0xffffffffu,
      .max_xfb_stream_data_size = 2048u,
      .max_xfb_buffer_data_size = 512u,
      .max_xfb_buffer_data_stride = 2048u,
      .vertex_input = {
         .max_bindings = 32u,
         .max_attributes = 32u,
         .max_binding_stride = 0xffffu,
         .max_divisor = 0xffffffffu,
         .zero_divisor = true,
      },
   };
}

/* 图形能力一项：交回缺省值或用例换上的取值；要求"没有几何段与多视口"时把六项
 * 换成不支持（重心坐标靠几何链模拟，几何段关掉时一并关掉）。 */
static bool
fake_gfx_caps(struct d3d12_device *dev, struct d3d12_gfx_caps *out)
{
   (void)dev;
   if (out == NULL)
      return false;
   *out = gfx_caps_value_set ? gfx_caps_value : fake_gfx_caps_default();
   if (gfx_caps_no_geometry) {
      out->geometry_shader = false;
      out->multi_viewport = false;
      out->max_viewports = 1u;
      out->shader_output_viewport_index = false;
      out->shader_output_layer = false;
      out->fragment_shader_barycentric = false;
   }
   return true;
}

void
d3d12_fake_backend_set_gfx_caps(const struct d3d12_gfx_caps *caps)
{
   gfx_caps_value_set = caps != NULL;
   if (caps != NULL)
      gfx_caps_value = *caps;
}

void
d3d12_fake_backend_set_gfx_caps_no_geometry(bool no_geometry)
{
   gfx_caps_no_geometry = no_geometry;
}

struct d3d12_gfx_caps
d3d12_fake_backend_default_gfx_caps(void)
{
   return fake_gfx_caps_default();
}

/* 着色器能力的缺省值：判定用到的字段取按架构 10 的表值（d3d12_sm_rules.h 的
 * d3d12_sm_inputs_for_arch，即 PanVK 在 v10 上的报告），判定答到 6.8，第一个不满足
 * 的条件名是 longVector（Vulkan 驱动没有长向量，上限 4 个分量）。
 * 表里为真的两项（maximalReconvergence 与 quadControl）在内部设备上启用，与设备
 * 的实际报告一致。
 *
 * 判定与 1004 不用的几项取启用表的值：shaderInt64、两项 16 位存储（统一与存储
 * 缓冲）、两项 8 位存储、shaderSubgroupExtendedTypes、subgroupSizeControl、
 * computeFullSubgroups 与 shaderDemoteToHelperInvocation 在 v10 上都启用；
 * maintenance8 在 v10 上报告并启用。两项采样数掩码取 panvk_get_sample_counts 的
 * 起点（1 与 4 倍采样，VkSampleCountFlags 的数值原值 5），存储图像与彩色图像
 * 相同。
 * denormBehaviorIndependence 取 2（NONE，Mali 第 9 代以后 PanVK 报的值）。 */
static struct d3d12_shader_caps
fake_shader_caps_default(void)
{
   struct d3d12_sm_inputs arch;

   if (!d3d12_sm_inputs_for_arch(D3D12_ARCH_V10, &arch))
      return (struct d3d12_shader_caps){0};

   return (struct d3d12_shader_caps){
      .shader_int64 = true,
      .shader_int16 = arch.shader_int16,
      .shader_float16 = arch.shader_float16,
      .shader_int8 = arch.shader_int8,
      .storage_buffer_16bit_access = arch.storage_buffer_16bit,
      .uniform_and_storage_buffer_16bit_access = true,
      .storage_buffer_8bit_access = true,
      .uniform_and_storage_buffer_8bit_access = true,
      .shader_buffer_int64_atomics = arch.buffer_int64_atomics,
      .shader_shared_int64_atomics = arch.shared_int64_atomics,
      .scalar_block_layout = arch.scalar_block_layout,
      .uniform_buffer_standard_layout = arch.uniform_buffer_standard_layout,
      .shader_subgroup_extended_types = true,
      .subgroup_size_control = true,
      .compute_full_subgroups = true,
      .shader_integer_dot_product = arch.integer_dot_product,
      .shader_demote_to_helper_invocation = true,
      .compute_derivative_group_linear = arch.compute_derivative_linear,
      .compute_derivative_group_quads = arch.compute_derivative_quads,
      .shader_image_int64_atomics = arch.image_int64_atomics,
      .shader_maximal_reconvergence = arch.maximal_reconvergence,
      .shader_quad_control = arch.quad_control,
      .shader_storage_image_multisample = arch.storage_image_multisample,
      .shader_draw_parameters = arch.shader_draw_parameters,
      .maintenance8 = true,
      .maintenance9 = arch.maintenance9,
      .fragment_shader_barycentric = true,
      .long_vector = arch.long_vector,
      .max_vector_components = arch.max_vector_components,
      .storage_image_sample_counts = 0x5u,
      .sampled_image_color_sample_counts = 0x5u,
      .min_subgroup_size = arch.min_subgroup_size,
      .max_subgroup_size = arch.max_subgroup_size,
      .required_subgroup_size_in_compute = arch.required_subgroup_size_compute,
      .subgroup_supported_stages = arch.subgroup_stages,
      .subgroup_supported_operations = arch.subgroup_ops,
      .denorm_behavior_independence = 2,
      .shader_denorm_preserve_float32 = arch.denorm_preserve_f32,
      .shader_denorm_flush_to_zero_float32 = arch.denorm_ftz_f32,
   };
}

/* 着色器能力一项：交回缺省值或用例换上的取值；注入失败时回假且不写输出，与真的
 * 后端在逻辑设备不在时一样。 */
static bool
fake_shader_caps(struct d3d12_device *dev, struct d3d12_shader_caps *out)
{
   (void)dev;
   if (out == NULL || fail_shader_caps)
      return false;
   *out = shader_caps_value_set ? shader_caps_value : fake_shader_caps_default();
   return true;
}

void
d3d12_fake_backend_set_shader_caps(const struct d3d12_shader_caps *caps)
{
   shader_caps_value_set = caps != NULL;
   if (caps != NULL)
      shader_caps_value = *caps;
}

struct d3d12_shader_caps
d3d12_fake_backend_default_shader_caps(void)
{
   return fake_shader_caps_default();
}

void
d3d12_fake_backend_fail_shader_caps(bool fail)
{
   fail_shader_caps = fail;
}

/* 适配器硬件事实的缺省值取开发板实测：适配器私有信息带硬件事实（valid 为 1），
 * gpu_id 为 0xa8670005（架构 10），shader_present 为 0x50005，与 fake_gpu_info
 * 交回的 GPU 号相同，适配器回答与缺省能力的判定都是 6.8。 */
static struct d3d12_caps_adapter_hw
fake_adapter_hw_default(void)
{
   return (struct d3d12_caps_adapter_hw){
      .valid = 1,
      .gpu_id = 0xa8670005u,
      .shader_present = 0x50005u,
   };
}

/* 适配器硬件事实一项：交回缺省值或用例换上的取值，返回 valid 是否为真。 */
static bool
fake_adapter_hw(struct d3d12_device *dev, struct d3d12_caps_adapter_hw *out)
{
   (void)dev;
   if (out == NULL)
      return false;
   *out = adapter_hw_value_set ? adapter_hw_value : fake_adapter_hw_default();
   return out->valid != 0;
}

void
d3d12_fake_backend_set_adapter_hw(const struct d3d12_caps_adapter_hw *hw)
{
   adapter_hw_value_set = hw != NULL;
   if (hw != NULL)
      adapter_hw_value = *hw;
}

/* ---- 视图两项 -------------------------------------------------------------- */

static struct d3d12_fake_backend_view_call *
fake_view_record(const char *name)
{
   struct d3d12_fake_backend_view_call *rec = NULL;

   if (view_call_count < D3D12_FAKE_BACKEND_VIEW_CALLS) {
      rec = &view_calls[view_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   view_call_count++;
   record(name);
   return rec;
}

/* 视图参数逐项记进记录。参数为空时记录里只留名字。 */
static void
fake_view_record_params(struct d3d12_fake_backend_view_call *rec,
                        const struct d3d12_image_view_params *params)
{
   if (rec == NULL || params == NULL)
      return;

   rec->image = params->image;
   rec->format = params->format;
   rec->type = params->type;
   rec->aspects = params->aspects;
   rec->base_mip_level = params->base_mip_level;
   rec->level_count = params->level_count;
   rec->base_array_layer = params->base_array_layer;
   rec->layer_count = params->layer_count;
   memcpy(rec->components, params->components, sizeof(rec->components));
}

/* 建视图：交回哨兵视图与两份按位置递增的 32 字节描述。失败时两个输出都不写，
 * 记录里 handle 为空。 */
static HRESULT
fake_image_view_create(struct d3d12_device *dev,
                       const struct d3d12_image_view_params *params,
                       void **out_view,
                       struct d3d12_image_view_descs *out_descs)
{
   struct d3d12_fake_backend_view_call *rec =
      fake_view_record("view:create");

   (void)dev;
   fake_view_record_params(rec, params);
   if (params == NULL || params->image == NULL || out_view == NULL ||
       out_descs == NULL)
      return E_FAIL;
   if (fail_image_view_create_hr != S_OK)
      return fail_image_view_create_hr;

   for (unsigned i = 0; i < D3D12_FAKE_BACKEND_VIEW_DESC_BYTES; i++) {
      out_descs->texture[i] = (uint8_t)(D3D12_FAKE_BACKEND_VIEW_TEXTURE_BASE + i);
      out_descs->storage[i] = (uint8_t)(D3D12_FAKE_BACKEND_VIEW_STORAGE_BASE + i);
   }
   *out_view = &fake_view_object;
   if (rec != NULL)
      rec->handle = *out_view;
   return S_OK;
}

static void
fake_image_view_destroy(struct d3d12_device *dev, void *view)
{
   struct d3d12_fake_backend_view_call *rec =
      fake_view_record("view:destroy");

   (void)dev;
   if (rec != NULL)
      rec->handle = view;
}

/* ---- 绘制与解析 -------------------------------------------------------------- */

static struct d3d12_fake_backend_draw_call *
fake_draw_record(const char *name)
{
   struct d3d12_fake_backend_draw_call *rec = NULL;

   if (draw_call_count < D3D12_FAKE_BACKEND_DRAW_CALLS) {
      rec = &draw_calls[draw_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   draw_call_count++;
   record(name);
   return rec;
}

/* 渲染参数逐字段记进记录。参数为空时记录里只留名字；视图句柄按不透明指针
 * 存，颜色附件取前 D3D12_FAKE_BACKEND_DRAW_ITEMS 个槽位。 */
static void
fake_draw_record_render(struct d3d12_fake_backend_draw_call *rec,
                        const struct d3d12_draw_render_params *params)
{
   if (rec == NULL || params == NULL)
      return;

   rec->color_count = params->color_count;
   for (uint32_t i = 0; i < params->color_count &&
        i < D3D12_FAKE_BACKEND_DRAW_ITEMS;
        i++) {
      rec->color_views[i] = params->color[i].view;
      rec->color_load_ops[i] = params->color[i].load_op;
      memcpy(rec->color_clears[i], params->color[i].clear_value,
             sizeof(rec->color_clears[i]));
   }
   rec->depth_stencil_view = params->depth_stencil_view;
   rec->depth_attach = params->depth.attach;
   rec->depth_read_only = params->depth.read_only;
   rec->depth_load_op = params->depth.load_op;
   rec->depth_clear = params->depth.clear_depth;
   rec->stencil_attach = params->stencil.attach;
   rec->stencil_read_only = params->stencil.read_only;
   rec->stencil_load_op = params->stencil.load_op;
   rec->stencil_clear = params->stencil.clear_stencil;
   rec->area_x = params->area_x;
   rec->area_y = params->area_y;
   rec->area_width = params->area_width;
   rec->area_height = params->area_height;
   rec->layers = params->layer_count;
   rec->view_mask = params->view_mask;
}

/* 开通道：记渲染参数。注入失败时回注入的 HRESULT，仍然记一条。 */
static HRESULT
fake_cmd_begin_rendering(struct d3d12_device *dev, void *cmdbuf,
                         const struct d3d12_draw_render_params *params)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:begin_rendering");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      fake_draw_record_render(rec, params);
   }
   if (fail_cmd_begin_rendering_hr != S_OK)
      return fail_cmd_begin_rendering_hr;
   return S_OK;
}

static HRESULT
fake_cmd_end_rendering(struct d3d12_device *dev, void *cmdbuf)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:end_rendering");

   (void)dev;
   if (rec != NULL)
      rec->cmdbuf = cmdbuf;
   return S_OK;
}

/* 清附件：附件与矩形取前几项。 */
static HRESULT
fake_cmd_clear_attachments(
   struct d3d12_device *dev, void *cmdbuf, uint32_t count,
   const struct d3d12_draw_clear_attachment *attachments, uint32_t rect_count,
   const struct d3d12_draw_clear_rect *rects)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:clear_attachments");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->attachment_count = count;
      for (uint32_t i = 0;
           i < count && i < D3D12_FAKE_BACKEND_DRAW_ITEMS; i++) {
         rec->aspects[i] = attachments[i].aspects;
         rec->clear_slots[i] = attachments[i].color_attachment;
         memcpy(rec->clear_colors[i], attachments[i].color,
                sizeof(rec->clear_colors[i]));
         rec->clear_depths[i] = attachments[i].depth;
         rec->clear_stencils[i] = attachments[i].stencil;
      }
      rec->rect_count = rect_count;
      for (uint32_t i = 0;
           i < rect_count && i < D3D12_FAKE_BACKEND_DRAW_ITEMS; i++) {
         rec->rects[i][0] = rects[i].x;
         rec->rects[i][1] = rects[i].y;
         rec->rects[i][2] = rects[i].width;
         rec->rects[i][3] = rects[i].height;
         rec->rects[i][4] = rects[i].base_layer;
         rec->rects[i][5] = rects[i].layer_count;
      }
   }
   return S_OK;
}

/* 整张清颜色图像：图像、布局、四个 32 位清除值与子资源范围逐字段记。后端表
 * 一项只收一个范围，范围数记 1（范围为空时记 0）。 */
static HRESULT
fake_cmd_clear_color_image(struct d3d12_device *dev, void *cmdbuf,
                           void *image, uint32_t layout,
                           const uint32_t clear_value[4],
                           const struct d3d12_draw_image_range *range)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:clear_color_image");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->clear_image = image;
      rec->clear_image_layout = layout;
      if (clear_value != NULL) {
         memcpy(rec->clear_image_value, clear_value,
                sizeof(rec->clear_image_value));
      }
      if (range != NULL) {
         rec->clear_image_range_count = 1;
         rec->clear_image_range[0][0] = range->aspects;
         rec->clear_image_range[0][1] = range->mip_level;
         rec->clear_image_range[0][2] = range->level_count;
         rec->clear_image_range[0][3] = range->base_array_layer;
         rec->clear_image_range[0][4] = range->layer_count;
      }
   }
   return S_OK;
}

/* 纹理拷贝三项：区域个数与前几项的区域字段，缓冲与图像句柄照记。注入失败
 * 时回注入的 HRESULT，仍然记一条。 */
static void
fake_draw_record_copy_regions(struct d3d12_fake_backend_draw_call *rec,
                              uint32_t region_count,
                              const struct d3d12_draw_image_copy_region *regions)
{
   if (rec == NULL)
      return;

   rec->copy_region_count = region_count;
   for (uint32_t i = 0;
        i < region_count && i < D3D12_FAKE_BACKEND_DRAW_ITEMS; i++) {
      rec->copy_regions[i].buffer_offset = regions[i].buffer_offset;
      rec->copy_regions[i].row_length = regions[i].buffer_row_length;
      rec->copy_regions[i].image_height = regions[i].buffer_image_height;
      rec->copy_regions[i].aspects = regions[i].aspects;
      rec->copy_regions[i].mip_level = regions[i].mip_level;
      rec->copy_regions[i].base_layer = regions[i].base_array_layer;
      rec->copy_regions[i].layer_count = regions[i].layer_count;
      memcpy(rec->copy_regions[i].offset, regions[i].image_offset,
             sizeof(rec->copy_regions[i].offset));
      memcpy(rec->copy_regions[i].extent, regions[i].image_extent,
             sizeof(rec->copy_regions[i].extent));
   }
}

static HRESULT
fake_cmd_copy_image_to_buffer(
   struct d3d12_device *dev, void *cmdbuf, void *image, void *buffer,
   uint32_t region_count, const struct d3d12_draw_image_copy_region *regions)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:copy_image_to_buffer");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->copy_src_image = image;
      rec->copy_buffer = buffer;
      fake_draw_record_copy_regions(rec, region_count, regions);
   }
   if (fail_cmd_copy_image_to_buffer_hr != S_OK)
      return fail_cmd_copy_image_to_buffer_hr;
   return S_OK;
}

static HRESULT
fake_cmd_copy_buffer_to_image(
   struct d3d12_device *dev, void *cmdbuf, void *buffer, void *image,
   uint32_t region_count, const struct d3d12_draw_image_copy_region *regions)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:copy_buffer_to_image");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->copy_buffer = buffer;
      rec->copy_dst_image = image;
      fake_draw_record_copy_regions(rec, region_count, regions);
   }
   if (fail_cmd_copy_buffer_to_image_hr != S_OK)
      return fail_cmd_copy_buffer_to_image_hr;
   return S_OK;
}

/* 图像之间：两端的子资源与偏移分开记（dst_* 一组）。 */
static HRESULT
fake_cmd_copy_image(struct d3d12_device *dev, void *cmdbuf, void *src_image,
                    void *dst_image, uint32_t region_count,
                    const struct d3d12_draw_image_copy *regions)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:copy_image");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->copy_src_image = src_image;
      rec->copy_dst_image = dst_image;
      rec->copy_region_count = region_count;
      for (uint32_t i = 0;
           i < region_count && i < D3D12_FAKE_BACKEND_DRAW_ITEMS; i++) {
         rec->copy_regions[i].aspects = regions[i].src_aspects;
         rec->copy_regions[i].mip_level = regions[i].src_mip_level;
         rec->copy_regions[i].base_layer = regions[i].src_base_array_layer;
         rec->copy_regions[i].layer_count = regions[i].src_layer_count;
         memcpy(rec->copy_regions[i].offset, regions[i].src_offset,
                sizeof(rec->copy_regions[i].offset));
         rec->copy_regions[i].dst_aspects = regions[i].dst_aspects;
         rec->copy_regions[i].dst_mip_level = regions[i].dst_mip_level;
         rec->copy_regions[i].dst_base_layer = regions[i].dst_base_array_layer;
         rec->copy_regions[i].dst_layer_count = regions[i].dst_layer_count;
         memcpy(rec->copy_regions[i].dst_offset, regions[i].dst_offset,
                sizeof(rec->copy_regions[i].dst_offset));
         memcpy(rec->copy_regions[i].extent, regions[i].extent,
                sizeof(rec->copy_regions[i].extent));
      }
   }
   if (fail_cmd_copy_image_hr != S_OK)
      return fail_cmd_copy_image_hr;
   return S_OK;
}

/* 解析一项：两个图像与区域的全部字段（源一侧记在 aspects、mip_level、
 * base_layer、layer_count、offset，目的一侧记在 dst_*，尺寸记在 extent）、
 * 两种方式与转换位照记。region 为空时只记名字并返回 E_INVALIDARG；注入失败
 * 时回注入的 HRESULT，仍然记一条。 */
static HRESULT
fake_cmd_resolve_image(struct d3d12_device *dev, void *cmdbuf, void *src_image,
                       void *dst_image,
                       const struct d3d12_draw_image_resolve *region)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:resolve_image");

   (void)dev;
   if (rec != NULL && region != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->resolve_src_image = src_image;
      rec->resolve_dst_image = dst_image;
      rec->resolve_region.aspects = region->src_aspects;
      rec->resolve_region.mip_level = region->src_mip_level;
      rec->resolve_region.base_layer = region->src_base_array_layer;
      rec->resolve_region.layer_count = region->src_layer_count;
      memcpy(rec->resolve_region.offset, region->src_offset,
             sizeof(rec->resolve_region.offset));
      rec->resolve_region.dst_aspects = region->dst_aspects;
      rec->resolve_region.dst_mip_level = region->dst_mip_level;
      rec->resolve_region.dst_base_layer = region->dst_base_array_layer;
      rec->resolve_region.dst_layer_count = region->dst_layer_count;
      memcpy(rec->resolve_region.dst_offset, region->dst_offset,
             sizeof(rec->resolve_region.dst_offset));
      memcpy(rec->resolve_region.extent, region->extent,
             sizeof(rec->resolve_region.extent));
      rec->resolve_mode = region->mode;
      rec->resolve_stencil_mode = region->stencil_mode;
      rec->resolve_flags = region->flags;
   }
   if (region == NULL)
      return E_INVALIDARG;
   if (fail_cmd_resolve_image_hr != S_OK)
      return fail_cmd_resolve_image_hr;
   return S_OK;
}

/* 绑顶点缓冲：起点、个数与前几项的四个数组。 */
static HRESULT
fake_cmd_bind_vertex_buffers(struct d3d12_device *dev, void *cmdbuf,
                             uint32_t first, uint32_t count,
                             void *const *buffers, const uint64_t *offsets,
                             const uint64_t *sizes, const uint64_t *strides)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:bind_vertex_buffers");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->vb_first = first;
      rec->vb_count = count;
      for (uint32_t i = 0;
           i < count && i < D3D12_FAKE_BACKEND_DRAW_ITEMS; i++) {
         rec->buffers[i] = buffers[i];
         rec->vb_offsets[i] = offsets[i];
         rec->vb_sizes[i] = sizes[i];
         rec->vb_strides[i] = strides[i];
      }
   }
   return S_OK;
}

static HRESULT
fake_cmd_bind_index_buffer(struct d3d12_device *dev, void *cmdbuf,
                           void *buffer, uint64_t offset, uint64_t size,
                           uint32_t index_type)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:bind_index_buffer");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->index_buffer = buffer;
      rec->index_offset = offset;
      rec->index_size = size;
      rec->index_type = index_type;
   }
   return S_OK;
}

static HRESULT
fake_cmd_set_topology(struct d3d12_device *dev, void *cmdbuf, uint32_t topology,
                      bool restart_enable)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_topology");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->topology = topology;
      rec->restart_enable = restart_enable;
   }
   return S_OK;
}

/* 设视口：个数与前几项。 */
static HRESULT
fake_cmd_set_viewports(struct d3d12_device *dev, void *cmdbuf, uint32_t count,
                       const struct d3d12_draw_viewport *viewports)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_viewports");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->viewport_count = count;
      for (uint32_t i = 0;
           i < count && i < D3D12_FAKE_BACKEND_DRAW_ITEMS; i++) {
         rec->viewports[i][0] = viewports[i].x;
         rec->viewports[i][1] = viewports[i].y;
         rec->viewports[i][2] = viewports[i].width;
         rec->viewports[i][3] = viewports[i].height;
         rec->viewports[i][4] = viewports[i].min_depth;
         rec->viewports[i][5] = viewports[i].max_depth;
      }
   }
   return S_OK;
}

/* 设裁剪框：个数与前几项。 */
static HRESULT
fake_cmd_set_scissors(struct d3d12_device *dev, void *cmdbuf, uint32_t count,
                      const struct d3d12_draw_scissor *scissors)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_scissors");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->scissor_count = count;
      for (uint32_t i = 0;
           i < count && i < D3D12_FAKE_BACKEND_DRAW_ITEMS; i++) {
         rec->scissors[i][0] = scissors[i].x;
         rec->scissors[i][1] = scissors[i].y;
         rec->scissors[i][2] = scissors[i].width;
         rec->scissors[i][3] = scissors[i].height;
      }
   }
   return S_OK;
}

static HRESULT
fake_cmd_set_blend_constants(struct d3d12_device *dev, void *cmdbuf,
                             const float blend_constants[4])
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_blend_constants");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      memcpy(rec->blend_constants, blend_constants,
             sizeof(rec->blend_constants));
   }
   return S_OK;
}

static HRESULT
fake_cmd_set_depth_bounds(struct d3d12_device *dev, void *cmdbuf,
                          float min_depth_bounds, float max_depth_bounds)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_depth_bounds");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->depth_bounds_min = min_depth_bounds;
      rec->depth_bounds_max = max_depth_bounds;
   }
   return S_OK;
}

static HRESULT
fake_cmd_set_stencil_reference(struct d3d12_device *dev, void *cmdbuf,
                               uint32_t front, uint32_t back)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_stencil_reference");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->stencil_reference_front = front;
      rec->stencil_reference_back = back;
   }
   return S_OK;
}

/* 设深度偏移：开关与三个值照记。 */
static HRESULT
fake_cmd_set_depth_bias(struct d3d12_device *dev, void *cmdbuf,
                        bool depth_bias_enable, float depth_bias_constant,
                        float depth_bias_clamp, float depth_bias_slope)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_depth_bias");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->depth_bias_enable = depth_bias_enable;
      rec->depth_bias_constant = depth_bias_constant;
      rec->depth_bias_clamp = depth_bias_clamp;
      rec->depth_bias_slope = depth_bias_slope;
   }
   return S_OK;
}

static HRESULT
fake_cmd_set_depth_stencil_write(struct d3d12_device *dev, void *cmdbuf,
                                 bool depth_write_enable,
                                 uint32_t stencil_write_mask)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_depth_stencil_write");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->depth_write_enable = depth_write_enable;
      rec->stencil_write_mask = stencil_write_mask;
   }
   return S_OK;
}

/* 非索引绘制：个数、实例数、首顶点与首实例。 */
static HRESULT
fake_cmd_draw(struct d3d12_device *dev, void *cmdbuf, uint32_t vertex_count,
              uint32_t instance_count, uint32_t first_vertex,
              uint32_t first_instance)
{
   struct d3d12_fake_backend_draw_call *rec = fake_draw_record("draw:draw");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->draw_count = vertex_count;
      rec->instance_count = instance_count;
      rec->first = first_vertex;
      rec->first_instance = first_instance;
   }
   return S_OK;
}

/* 带索引绘制：个数、实例数、首索引、顶点偏移与首实例。 */
static HRESULT
fake_cmd_draw_indexed(struct d3d12_device *dev, void *cmdbuf,
                      uint32_t index_count, uint32_t instance_count,
                      uint32_t first_index, int32_t vertex_offset,
                      uint32_t first_instance)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:draw_indexed");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->draw_count = index_count;
      rec->instance_count = instance_count;
      rec->first = first_index;
      rec->vertex_offset = vertex_offset;
      rec->first_instance = first_instance;
   }
   return S_OK;
}

/* 网格绘制：三个方向的组数照记。 */
static HRESULT
fake_cmd_draw_mesh(struct d3d12_device *dev, void *cmdbuf,
                   uint32_t group_count_x, uint32_t group_count_y,
                   uint32_t group_count_z)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:draw_mesh");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->mesh_group_count[0] = group_count_x;
      rec->mesh_group_count[1] = group_count_y;
      rec->mesh_group_count[2] = group_count_z;
   }
   return S_OK;
}

/* 间接网格绘制（不带计数）：参数缓冲与偏移、条数上限与步长照记。 */
static HRESULT
fake_cmd_draw_mesh_indirect(struct d3d12_device *dev, void *cmdbuf,
                            void *buffer, uint64_t offset, uint32_t max_count,
                            uint32_t stride)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:draw_mesh_indirect");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->mesh_indirect_buffer = buffer;
      rec->mesh_indirect_offset = offset;
      rec->mesh_indirect_max_count = max_count;
      rec->mesh_indirect_stride = stride;
   }
   return S_OK;
}

/* 带计数的间接网格绘制：两个缓冲、两个偏移、条数上限与步长照记。 */
static HRESULT
fake_cmd_draw_mesh_indirect_count(struct d3d12_device *dev, void *cmdbuf,
                                  void *buffer, uint64_t offset,
                                  void *count_buffer, uint64_t count_offset,
                                  uint32_t max_count, uint32_t stride)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:draw_mesh_indirect_count");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->mesh_indirect_counted = true;
      rec->mesh_indirect_buffer = buffer;
      rec->mesh_indirect_offset = offset;
      rec->mesh_indirect_count_buffer = count_buffer;
      rec->mesh_indirect_count_offset = count_offset;
      rec->mesh_indirect_max_count = max_count;
      rec->mesh_indirect_stride = stride;
   }
   return S_OK;
}

/* 间接绘制：带索引、两个缓冲与四个取值照记；失败注入照记一条。 */
static HRESULT
fake_cmd_draw_indirect(struct d3d12_device *dev, void *cmdbuf, bool indexed,
                       void *buffer, uint64_t offset, void *count_buffer,
                       uint64_t count_offset, uint32_t max_count, uint32_t stride)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:draw_indirect");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->indirect_indexed = indexed;
      rec->indirect_buffer = buffer;
      rec->indirect_offset = offset;
      rec->indirect_count_buffer = count_buffer;
      rec->indirect_count_offset = count_offset;
      rec->indirect_max_count = max_count;
      rec->indirect_stride = stride;
   }
   return fail_cmd_draw_indirect_hr;
}

/* 改状态的间接绘制：全部入参、条数与补丁表照记；失败注入照记一条。 */
static HRESULT
fake_cmd_draw_indirect_state(
   struct d3d12_device *dev, void *cmdbuf, bool indexed, void *buffer,
   uint64_t offset, uint32_t stride, uint32_t action_offset, uint32_t max_count,
   void *count_buffer, uint64_t count_offset,
   const struct d3d12_istat_desc *desc)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:draw_indirect_state");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->istat_indexed = indexed;
      rec->istat_buffer = buffer;
      rec->istat_offset = offset;
      rec->istat_stride = stride;
      rec->istat_action_offset = action_offset;
      rec->istat_max_count = max_count;
      rec->istat_count_buffer = count_buffer;
      rec->istat_count_offset = count_offset;
      fake_istat_record(&rec->istat, desc);
   }
   return fail_cmd_draw_indirect_state_hr;
}

/* 改状态的间接网格绘制：参数缓冲与偏移、步长、动作偏移、条数上限、计数缓冲与偏移，
 * 以及补丁表照记。网格签名不带顶点与索引缓冲项，istat_indexed 照调用交来的假
 * （前端从不传）。 */
static HRESULT
fake_cmd_draw_mesh_indirect_state(
   struct d3d12_device *dev, void *cmdbuf, void *buffer, uint64_t offset,
   uint32_t stride, uint32_t action_offset, uint32_t max_count,
   void *count_buffer, uint64_t count_offset,
   const struct d3d12_istat_desc *desc)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:draw_mesh_indirect_state");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->istat_buffer = buffer;
      rec->istat_offset = offset;
      rec->istat_stride = stride;
      rec->istat_action_offset = action_offset;
      rec->istat_max_count = max_count;
      rec->istat_count_buffer = count_buffer;
      rec->istat_count_offset = count_offset;
      fake_istat_record(&rec->istat, desc);
   }
   return fail_cmd_draw_mesh_indirect_state_hr;
}

/* 改写属性格式与字节偏移：位置号掩码与按位置号下标的 32 个格式、32 个偏移照记；
 * 失败注入照记一条。 */
static HRESULT
fake_cmd_set_vertex_attribute_formats(struct d3d12_device *dev, void *cmdbuf,
                                      uint32_t location_mask,
                                      const uint32_t *formats,
                                      const uint32_t *offsets)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_vertex_attribute_formats");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->vaf_location_mask = location_mask;
      if (formats != NULL)
         memcpy(rec->vaf_formats, formats, sizeof(rec->vaf_formats));
      if (offsets != NULL)
         memcpy(rec->vaf_offsets, offsets, sizeof(rec->vaf_offsets));
   }
   return fail_cmd_set_vertex_attribute_formats_hr;
}

/* 绑图形各段：五段（顶点管线）或七段（网格管线）的参数照记，着色器指针不解
 * 引用（空外壳、域、几何与片元段是合法的，假后端不模拟着色器对象，传进的指针
 * 由用例自取哨兵值核对）；失败注入照记一条。 */
static HRESULT
fake_cmd_bind_gfx_shaders(struct d3d12_device *dev, void *cmdbuf,
                          void *vertex_shader, void *task_shader,
                          void *mesh_shader, void *hull_shader,
                          void *domain_shader, void *geometry_shader,
                          void *fragment_shader)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:bind_gfx_shaders");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->vertex_shader = vertex_shader;
      rec->task_shader = task_shader;
      rec->mesh_shader = mesh_shader;
      rec->hull_shader = hull_shader;
      rec->domain_shader = domain_shader;
      rec->geometry_shader = geometry_shader;
      rec->fragment_shader = fragment_shader;
   }
   if (fail_cmd_bind_gfx_shaders_hr != S_OK) {
      if (fail_cmd_bind_gfx_shaders_after > 0)
         fail_cmd_bind_gfx_shaders_after--;
      else
         return fail_cmd_bind_gfx_shaders_hr;
   }
   return S_OK;
}

/* 设补丁控制点数：个数照记；失败注入时返回注入的返回码，记录照记。 */
static HRESULT
fake_cmd_set_patch_control_points(struct d3d12_device *dev, void *cmdbuf,
                                  uint32_t count)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_patch_control_points");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->patch_control_points = count;
   }
   return fail_cmd_set_patch_control_points_hr;
}

/* 设图形状态：摘要按指针记（换算处不改它），另记几个标量字段供核对到达的
 * 摘要是用例交下的那一份。整份不解引用，标量按定义读（本文件带
 * d3d12_pipeline_gfx.h 的定义）。视图掩码照记。 */
static HRESULT
fake_cmd_set_gfx_state(struct d3d12_device *dev, void *cmdbuf,
                       const struct d3d12_pipeline_gfx_info *info,
                       uint32_t view_mask)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_gfx_state");

   (void)dev;
   if (rec != NULL && info != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->gfx_info = info;
      rec->gfx_render_target_count = info->render_target_count;
      rec->gfx_sample_count = info->sample_count;
      rec->gfx_topology_type = info->topology_type;
      rec->gfx_has_pixel = info->has_pixel;
      rec->gfx_view_mask = view_mask;
   } else if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->gfx_view_mask = view_mask;
   }
   return S_OK;
}

/* ---- 呈现一项 ---- */

/* 交回的两项句柄与失败注入；缺省取头文件的常量与真。记录同一队列的调用可以并行，
 * 因此在 queue_lock 内改。 */
static void *present_rt_context = D3D12_FAKE_BACKEND_PRESENT_RT_CONTEXT;
static uint64_t present_hw_queue = D3D12_FAKE_BACKEND_PRESENT_HW_QUEUE;
static bool present_has_hw_queue = true;
static bool fail_present_handles;
/* Blt 呈现两项（拷贝模板登记、提交点是否完成）的计数与注入。 */
static int present_blt_register_calls;
static HRESULT fail_present_blt_register_hr;
static uint32_t fail_present_blt_register_nt;
static uint64_t completed_queue_point = UINT64_MAX;
static HRESULT queue_point_done_hr = S_OK;
static int queue_point_done_calls;
/* 接下来这么多次 queue_point_done 不论点是多少都返回 S_FALSE（之后正常），以及
 * 最后一次调用收到的队列与点。 */
static int queue_point_pending_queries;
static void *queue_point_last_queue;
static uint64_t queue_point_last_point;

static struct d3d12_fake_backend_present_call
   present_calls[D3D12_FAKE_BACKEND_PRESENT_CALLS];
static int present_call_count;

/* blit 一项的失败注入与记录。录制由调用方串行化，不加锁。 */
static HRESULT fail_blit_image_hr = S_OK;
static struct d3d12_fake_backend_blit_call
   blit_calls[D3D12_FAKE_BACKEND_BLIT_CALLS];
static int blit_call_count;

/* 记一条呈现句柄的调用：先按调用次序记进 steps（与五步的建立、拆除共用一条记录
 * 表），再装进调用记录。上限之外的调用只计数。调用方持 queue_lock。 */
static struct d3d12_fake_backend_present_call *
fake_present_record(const char *name)
{
   struct d3d12_fake_backend_present_call *rec = NULL;

   if (present_call_count < D3D12_FAKE_BACKEND_PRESENT_CALLS) {
      rec = &present_calls[present_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   present_call_count++;
   record(name);
   return rec;
}

/* Blt 呈现的拷贝模板登记：计次；注入失败时回注入的码与 NTSTATUS。 */
static HRESULT
fake_present_blt_register(struct d3d12_device *dev, void *queue,
                          uint32_t *out_nt)
{
   HRESULT hr;

   (void)dev;
   (void)queue;
   simple_mtx_lock(&queue_lock);
   present_blt_register_calls++;
   hr = fail_present_blt_register_hr;
   if (out_nt != NULL)
      *out_nt = FAILED(hr) ? fail_present_blt_register_nt : 0;
   simple_mtx_unlock(&queue_lock);
   return hr;
}

/* 提交点是否完成：注入了回答码时回它；否则不大于用例给的已完成点即完成。记进
 * 步骤表，用例可据它与内存、稀疏两项的次序核对"等完成点在解绑定之前"。 */
static HRESULT
fake_queue_point_done(struct d3d12_device *dev, void *queue, uint64_t point)
{
   HRESULT hr;

   (void)dev;
   record("queue:point_done");
   simple_mtx_lock(&queue_lock);
   queue_point_done_calls++;
   queue_point_last_queue = queue;
   queue_point_last_point = point;
   if (distinct_queues && fake_queue_index(queue) >= 0 &&
       fake_queue_gone[fake_queue_index(queue)]) {
      gone_point_done_calls++;
      hr = E_FAIL;
   } else if (queue_point_done_hr != S_OK) {
      hr = queue_point_done_hr;
   } else if (queue_point_pending_queries > 0) {
      queue_point_pending_queries--;
      hr = S_FALSE;
   } else {
      hr = point <= completed_queue_point ? S_OK : S_FALSE;
   }
   simple_mtx_unlock(&queue_lock);
   return hr;
}

/* 跨队列 GPU 等待（后端表的 queue_gpu_wait_queue）的记录与注入。 */
static struct d3d12_fake_backend_gpu_wait_call
   gpu_wait_calls[D3D12_FAKE_BACKEND_GPU_WAIT_CALLS];
static int gpu_wait_call_count;
static HRESULT fail_gpu_wait_hr = S_OK;

/* 跨队列 GPU 等待：记进步骤表（"queue:gpu_wait_queue"）与调用记录。参数为空或两条
 * 队列相同时返回 E_INVALIDARG；point 为 0 时不记、返回 S_OK；注入了失败码时回它、
 * *inout_point 不变；否则与真实后端相同，*inout_point 加一（等待之后的信号），并把
 * 各队列共用的下一个提交点推进到它。不查点是否已完成：前端在调用之前已查过。 */
static HRESULT
fake_queue_gpu_wait_queue(struct d3d12_device *dev, void *queue, void *other,
                          uint64_t point, uint64_t *inout_point)
{
   struct d3d12_fake_backend_gpu_wait_call *rec = NULL;
   HRESULT hr;

   (void)dev;
   if (queue == NULL || other == NULL || inout_point == NULL || queue == other)
      return E_INVALIDARG;
   if (point == 0)
      return S_OK;
   record("queue:gpu_wait_queue");
   simple_mtx_lock(&queue_lock);
   if (gpu_wait_call_count < D3D12_FAKE_BACKEND_GPU_WAIT_CALLS) {
      rec = &gpu_wait_calls[gpu_wait_call_count];
      *rec = (struct d3d12_fake_backend_gpu_wait_call){
         .queue = queue,
         .other = other,
         .point = point,
         .point_before = *inout_point,
      };
   }
   gpu_wait_call_count++;
   hr = fail_gpu_wait_hr;
   if (hr == S_OK) {
      *inout_point += 1;
      if (*inout_point > next_queue_point)
         next_queue_point = *inout_point;
   }
   if (rec != NULL) {
      rec->point_after = *inout_point;
      rec->hr = hr;
   }
   simple_mtx_unlock(&queue_lock);
   return hr;
}

/* 取队列的呈现句柄：记下交下来的队列，交回头文件的两项或注入的失败。三项输出按
 * 真实后端的做法先清零，失败时不写。 */
static HRESULT
fake_queue_present_handles(struct d3d12_device *dev, void *queue,
                           void **out_rt_context, uint64_t *out_hw_queue,
                           bool *out_has_hw_queue)
{
   struct d3d12_fake_backend_present_call *rec;
   bool fail;

   (void)dev;
   simple_mtx_lock(&queue_lock);
   rec = fake_present_record("present:queue_handles");
   if (rec != NULL)
      rec->queue = queue;
   fail = fail_present_handles;
   simple_mtx_unlock(&queue_lock);

   if (out_rt_context != NULL)
      *out_rt_context = NULL;
   if (out_hw_queue != NULL)
      *out_hw_queue = 0;
   if (out_has_hw_queue != NULL)
      *out_has_hw_queue = false;

   if (fail)
      return E_FAIL;

   simple_mtx_lock(&queue_lock);
   if (rec != NULL) {
      rec->rt_context = present_rt_context;
      rec->hw_queue = present_has_hw_queue ? present_hw_queue : 0;
      rec->has_hw_queue = present_has_hw_queue;
      rec->returned = true;
   }
   if (out_rt_context != NULL)
      *out_rt_context = present_rt_context;
   if (out_has_hw_queue != NULL)
      *out_has_hw_queue = present_has_hw_queue;
   if (out_hw_queue != NULL)
      *out_hw_queue = present_has_hw_queue ? present_hw_queue : 0;
   simple_mtx_unlock(&queue_lock);
   return S_OK;
}

/* 记一条 blit 的调用：按调用次序记进 steps，再装进调用记录。上限之外的调用只
 * 计数。 */
static struct d3d12_fake_backend_blit_call *
fake_blit_record(const char *name)
{
   struct d3d12_fake_backend_blit_call *rec = NULL;

   if (blit_call_count < D3D12_FAKE_BACKEND_BLIT_CALLS) {
      rec = &blit_calls[blit_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   blit_call_count++;
   record(name);
   return rec;
}

/* 图像的 blit：记下两个图像、区域个数、过滤方式与前几项区域字段，注入失败时返回
 * 注入的 HRESULT。字段逐个按前端结构的取值存，不解引用图像。 */
static HRESULT
fake_cmd_blit_image(struct d3d12_device *dev, void *cmdbuf, void *src_image,
                    void *dst_image, uint32_t region_count,
                    const struct d3d12_present_image_blit *regions,
                    uint32_t filter)
{
   struct d3d12_fake_backend_blit_call *rec =
      fake_blit_record("present:blit_image");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->src_image = src_image;
      rec->dst_image = dst_image;
      rec->region_count = region_count;
      rec->filter = filter;
      for (uint32_t i = 0;
           i < region_count && i < D3D12_FAKE_BACKEND_BLIT_REGIONS; i++) {
         rec->regions[i].src_aspects = regions[i].src_aspects;
         rec->regions[i].src_mip_level = regions[i].src_mip_level;
         rec->regions[i].src_base_layer = regions[i].src_base_array_layer;
         rec->regions[i].src_layer_count = regions[i].src_layer_count;
         memcpy(rec->regions[i].src_rect, regions[i].src_rect,
                sizeof(rec->regions[i].src_rect));
         rec->regions[i].dst_aspects = regions[i].dst_aspects;
         rec->regions[i].dst_mip_level = regions[i].dst_mip_level;
         rec->regions[i].dst_base_layer = regions[i].dst_base_array_layer;
         rec->regions[i].dst_layer_count = regions[i].dst_layer_count;
         memcpy(rec->regions[i].dst_rect, regions[i].dst_rect,
                sizeof(rec->regions[i].dst_rect));
      }
   }
   if (fail_blit_image_hr != S_OK)
      return fail_blit_image_hr;
   return S_OK;
}

/* ---- 视频子表两项 ----------------------------------------------------------- */

/* 视频子表的记录与失败注入。map32 交回的地址按成功映射的次序递增，可换成固定值。 */
static struct d3d12_fake_backend_video_call
   video_calls[D3D12_FAKE_BACKEND_VIDEO_CALLS];
static int video_call_count;
static int fail_video_map32_nth; /* 从 1 起按调用次序计；负数表示每次都失败 */
static HRESULT fail_video_map32_hr = S_OK;
static int video_map32_calls; /* 含失败的调用次序 */
static int video_map32_successes;
static uint64_t video_map32_va; /* 0 表示缺省按次序递增 */

/* 记一条视频子表的调用：先按调用次序记进 steps（与内存一节共用一条记录表，用例
 * 按它核对解映射发生在释放内存对象之前），再装进视频调用记录。上限之外的调用只
 * 计数。 */
static struct d3d12_fake_backend_video_call *
fake_video_record(const char *name)
{
   struct d3d12_fake_backend_video_call *rec = NULL;

   if (video_call_count < D3D12_FAKE_BACKEND_VIDEO_CALLS) {
      rec = &video_calls[video_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   video_call_count++;
   record(name);
   return rec;
}

static HRESULT
fake_video_map32(struct d3d12_device *dev, D3DKMT_HANDLE allocation,
                 uint64_t bytes, uint64_t *out_va32)
{
   struct d3d12_fake_backend_video_call *rec =
      fake_video_record("video:map32");
   uint64_t va = video_map32_va != 0
                   ? video_map32_va
                   : D3D12_FAKE_BACKEND_VIDEO_VA32_BASE +
                        D3D12_FAKE_BACKEND_VIDEO_VA32_STEP *
                           (uint64_t)video_map32_successes;
   bool fail;

   (void)dev;
   if (rec != NULL) {
      rec->h_allocation = allocation;
      rec->bytes = bytes;
   }
   video_map32_calls++;
   fail = fail_video_map32_nth < 0 ||
          (fail_video_map32_nth > 0 &&
           fail_video_map32_nth == video_map32_calls);
   if (fail) {
      if (out_va32 != NULL)
         *out_va32 = 0;
      return fail_video_map32_hr;
   }
   if (out_va32 != NULL)
      *out_va32 = va;
   if (rec != NULL) {
      rec->va32 = va;
      rec->returned = true;
   }
   video_map32_successes++;
   return S_OK;
}

static void
fake_video_unmap32(struct d3d12_device *dev, uint64_t va32, uint64_t bytes)
{
   struct d3d12_fake_backend_video_call *rec =
      fake_video_record("video:unmap32");

   (void)dev;
   if (rec != NULL) {
      rec->va32 = va32;
      rec->bytes = bytes;
   }
}

/* ---- 视频子表的上下文组三项 ------------------------------------------------ */

/* 建组与拆组的记录、按步骤的建拆次数与失败注入。三项单线程调用（同一队列的建拆
 * 由前端串行化），不加锁。 */
static struct d3d12_fake_backend_group_call
   group_calls[D3D12_FAKE_BACKEND_GROUP_CALLS];
static int group_call_count;
static struct d3d12_fake_backend_group_stats group_stats;
static int fail_group_step;
static HRESULT fail_group_hr = S_OK;
/* 延后段 CPU 等的失败注入：非 S_OK 时 group_cpu_wait 直接回它。 */
static HRESULT fail_group_cpu_wait_hr = S_OK;

/* 假组的槽：建成的组按指针找回计划与伴随队列，group_info 与 group_destroy 用它。
 * 组指针与伴随队列指针取槽号加固定的基址。 */
#define D3D12_FAKE_BACKEND_GROUPS 8
#define D3D12_FAKE_BACKEND_GROUP_BASE 0x8000u
#define D3D12_FAKE_BACKEND_GROUP_CONTEXT_BASE 0x7000u
#define D3D12_FAKE_BACKEND_GROUP_COMPANION_BASE 0x9000u
#define D3D12_FAKE_BACKEND_GROUP_WORKER_QUEUE_BASE 0xA000u

struct fake_group_object {
   bool used;
   uint32_t slot;
   struct d3d12_video_group_plan plan;
   void *companion;
   void *worker_queue;
};

static struct fake_group_object fake_groups[D3D12_FAKE_BACKEND_GROUPS];

/* 记一条组调用：先按调用次序记进 steps，再装进组调用记录。上限之外的调用只计数。 */
static struct d3d12_fake_backend_group_call *
fake_group_record(const char *name)
{
   struct d3d12_fake_backend_group_call *rec = NULL;

   if (group_call_count < D3D12_FAKE_BACKEND_GROUP_CALLS) {
      rec = &group_calls[group_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   group_call_count++;
   record(name);
   return rec;
}

/* 按相反次序记拆除：W 专用队列 → 伴随队列 → 栅栏 → 上下文。建组失败回退与拆组
 * 共用这一处，用例按建拆次数配对。 */
static void
fake_group_teardown(uint32_t contexts, uint32_t fences, bool companion,
                    bool worker_queue)
{
   uint32_t i;

   if (worker_queue) {
      group_stats.worker_queue_destroys++;
      record("video:group:worker_queue_destroy");
   }
   if (companion) {
      group_stats.companion_destroys++;
      record("video:group:companion_destroy");
   }
   for (i = fences; i > 0; i--) {
      group_stats.fence_destroys++;
      record("video:group:fence_destroy");
   }
   for (i = contexts; i > 0; i--) {
      group_stats.context_destroys++;
      record("video:group:context_destroy");
   }
}

static struct fake_group_object *
fake_group_find(void *group)
{
   uint32_t slot;

   if ((uintptr_t)group < D3D12_FAKE_BACKEND_GROUP_BASE)
      return NULL;
   slot = (uint32_t)((uintptr_t)group - D3D12_FAKE_BACKEND_GROUP_BASE);
   if (slot >= D3D12_FAKE_BACKEND_GROUPS ||
       (void *)(uintptr_t)(D3D12_FAKE_BACKEND_GROUP_BASE + slot) != group ||
       !fake_groups[slot].used)
      return NULL;
   return &fake_groups[slot];
}

/* 一次建成：按计划依次记每个上下文、三条栅栏、伴随队列与 W 专用队列；第 nth 步
 * 失败时把已建的步骤按相反次序拆掉，交回注入的码。上下文、栅栏与两条队列都不建
 * 真对象，只记步骤与句柄。 */
static HRESULT
fake_video_group_create(struct d3d12_device *dev, void *h_rt_command_queue,
                        const struct d3d12_video_group_plan *plan,
                        uint32_t priority, void **out_group)
{
   struct d3d12_fake_backend_group_call *rec;
   struct fake_group_object *obj;
   uint32_t step = 0, contexts = 0, fences = 0, slot, i;
   bool companion = false, worker_queue = false;
   HRESULT hr = S_OK;

   (void)dev;
   (void)h_rt_command_queue;
   if (out_group != NULL)
      *out_group = NULL;

   rec = fake_group_record("video:group_create");
   if (rec != NULL) {
      rec->priority = priority;
      if (plan != NULL)
         rec->plan = *plan;
   }

   if (plan == NULL || (plan->count == 0 && !plan->companion) ||
       plan->count > D3D12_VIDEO_GROUP_PLAN_MAX) {
      if (rec != NULL)
         rec->returned = false;
      return E_INVALIDARG;
   }

   for (i = 0; i < plan->count; i++) {
      step++;
      record("video:group:context");
      if (fail_group_step > 0 && step == (uint32_t)fail_group_step) {
         hr = fail_group_hr == S_OK ? E_FAIL : fail_group_hr;
         break;
      }
      group_stats.context_creates++;
      contexts++;
   }
   if (SUCCEEDED(hr)) {
      for (i = 0; i < 3; i++) {
         step++;
         record("video:group:fence");
         if (fail_group_step > 0 && step == (uint32_t)fail_group_step) {
            hr = fail_group_hr == S_OK ? E_FAIL : fail_group_hr;
            break;
         }
         group_stats.fence_creates++;
         fences++;
      }
   }
   if (SUCCEEDED(hr) && plan->companion) {
      step++;
      record("video:group:companion");
      if (fail_group_step > 0 && step == (uint32_t)fail_group_step) {
         hr = fail_group_hr == S_OK ? E_FAIL : fail_group_hr;
      } else {
         group_stats.companion_creates++;
         companion = true;
      }
   }

   /* W 专用队列在建组时与伴随队列一起建（计划带 companion 即建）：失败注入的
    * 步号排在伴随队列之后。 */
   if (SUCCEEDED(hr) && plan->companion) {
      step++;
      record("video:group:worker_queue");
      if (fail_group_step > 0 && step == (uint32_t)fail_group_step) {
         hr = fail_group_hr == S_OK ? E_FAIL : fail_group_hr;
      } else {
         group_stats.worker_queue_creates++;
         worker_queue = true;
      }
   }

   if (FAILED(hr)) {
      fake_group_teardown(contexts, fences, companion, worker_queue);
      if (rec != NULL)
         rec->returned = false;
      return hr;
   }

   for (slot = 0; slot < D3D12_FAKE_BACKEND_GROUPS; slot++) {
      if (!fake_groups[slot].used)
         break;
   }
   if (slot == D3D12_FAKE_BACKEND_GROUPS) {
      fake_group_teardown(contexts, fences, companion, worker_queue);
      if (rec != NULL)
         rec->returned = false;
      return E_FAIL;
   }

   obj = &fake_groups[slot];
   obj->used = true;
   obj->slot = slot;
   obj->plan = *plan;
   obj->companion = companion
                       ? (void *)(uintptr_t)(D3D12_FAKE_BACKEND_GROUP_COMPANION_BASE +
                                             slot)
                       : NULL;
   obj->worker_queue =
      worker_queue
         ? (void *)(uintptr_t)(D3D12_FAKE_BACKEND_GROUP_WORKER_QUEUE_BASE + slot)
         : NULL;
   if (rec != NULL) {
      rec->returned = true;
      rec->group = (void *)(uintptr_t)(D3D12_FAKE_BACKEND_GROUP_BASE + slot);
   }
   if (out_group != NULL)
      *out_group = (void *)(uintptr_t)(D3D12_FAKE_BACKEND_GROUP_BASE + slot);
   return S_OK;
}

/* 拆组：记调用与 skip_wait，再按相反次序记拆除、放掉槽。 */
static void
fake_video_group_destroy(struct d3d12_device *dev, void *group, bool skip_wait)
{
   struct d3d12_fake_backend_group_call *rec;
   struct fake_group_object *obj;

   (void)dev;
   rec = fake_group_record("video:group_destroy");
   obj = fake_group_find(group);
   if (rec != NULL) {
      rec->group = group;
      rec->skip_wait = skip_wait;
      if (obj != NULL)
         rec->plan = obj->plan;
   }
   if (obj == NULL)
      return;

   fake_group_teardown(obj->plan.count, 3, obj->companion != NULL,
                       obj->worker_queue != NULL);
   obj->used = false;
   obj->companion = NULL;
   obj->worker_queue = NULL;
}

/* 只读查询：按记录的计划交回每个角色的节点序、单元号与假句柄；伴随队列与 W 专用
 * 队列是建组时记下的哨兵指针。三条栅栏的值恒 0（假后端不模拟交付）。 */
static bool
fake_video_group_info(void *group, struct d3d12_video_group_info *info)
{
   struct fake_group_object *obj = fake_group_find(group);
   uint32_t i;

   if (info != NULL)
      memset(info, 0, sizeof(*info));
   if (obj == NULL || info == NULL)
      return false;

   for (i = 0; i < obj->plan.count && i < D3D12_VIDEO_GROUP_MAX_ROLES; i++) {
      info->role[i].role = obj->plan.entry[i].role;
      info->role[i].node = obj->plan.entry[i].node;
      info->role[i].unit = obj->plan.entry[i].unit;
      info->role[i].context =
         (void *)(uintptr_t)(D3D12_FAKE_BACKEND_GROUP_CONTEXT_BASE +
                             obj->slot * 16u + i);
      info->role[i].create_ns = 100ull * (i + 1u);
   }
   info->role_count = i;
   if (obj->companion != NULL &&
       info->role_count < D3D12_VIDEO_GROUP_MAX_ROLES) {
      struct d3d12_video_group_role *role = &info->role[info->role_count++];

      role->role = D3D12_VIDEO_ROLE_COMPANION;
      role->node = 0;
      role->unit = 0;
      role->context = obj->companion;
      role->create_ns = 1000u;
   }
   if (obj->worker_queue != NULL &&
       info->role_count < D3D12_VIDEO_GROUP_MAX_ROLES) {
      struct d3d12_video_group_role *role = &info->role[info->role_count++];

      role->role = D3D12_VIDEO_ROLE_WORKER_QUEUE;
      role->node = 0;
      role->unit = 0;
      role->context = obj->worker_queue;
      role->create_ns = 1100u;
   }
   return true;
}

void
d3d12_fake_backend_fail_group_create(int nth_step, long hr)
{
   fail_group_step = nth_step;
   fail_group_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_group_cpu_wait(long hr)
{
   fail_group_cpu_wait_hr = (HRESULT)hr;
}

int
d3d12_fake_backend_group_call_count(void)
{
   return group_call_count;
}

const struct d3d12_fake_backend_group_call *
d3d12_fake_backend_group_call(int i)
{
   return i >= 0 && i < group_call_count && i < D3D12_FAKE_BACKEND_GROUP_CALLS
             ? &group_calls[i]
             : NULL;
}

const struct d3d12_fake_backend_group_stats *
d3d12_fake_backend_group_stats(void)
{
   return &group_stats;
}

void *
d3d12_fake_backend_group_companion(void *group)
{
   struct fake_group_object *obj = fake_group_find(group);

   return obj != NULL ? obj->companion : NULL;
}

/* ---- 视频子表执行器用的五项与延后段的四项 -------------------------------- */

/* 各调用按次序记一条操作串（例如 `MAIN signal P=1`、`COMPANION wait P>=1`、
 * `COMPANION submit 1`、`MAIN wait AUX>=100`、`cpu signal X=1`），用例逐条比对。
 * 上限之外的调用只计数。三条组栅栏与四个作业栅栏的值也记下来：group_fence_read
 * 与 CPU 等按这些值回答。记录与值都由同一把锁保护：延后段的工作线程与提交它的
 * 主线程会同时调到这里。 */
static SRWLOCK video_op_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE video_op_cv = CONDITION_VARIABLE_INIT;
static char video_ops[D3D12_FAKE_BACKEND_VIDEO_OPS]
                     [D3D12_FAKE_BACKEND_VIDEO_OP_CHARS];
static int video_op_count;
static uint64_t video_job_fence = D3D12_FAKE_BACKEND_VIDEO_JOB_FENCE;
static uint64_t video_group_fence_value[3];
/* 六个视频角色的作业栅栏：MAIN、AUX、SHADOW_MAIN、SHADOW_AUX、SHADOW_LEG、
 * SHADOW_JPG，下标见 fake_video_job_fence_index。 */
static uint64_t video_job_fence_value[6];
/* 最近一次 group_submit 交进来的私有数据字节数与表头的 Format：用例据此核对
 * 编码表是 16408 字节、H.264 是 0x100、HEVC 是 0x101。 */
static uint32_t video_submit_table_bytes;
static uint32_t video_submit_format;
/* 编码提交私有数据：写表 16400 字节加 8 字节用户序号。这里只按契约头的偏移读
 * 头（Format 在 8、Count 在 10）与条目值（每条 8 字节、值在 +4）；本假件因此不
 * 依赖契约头，所有单测目标都能编。 */
#define FAKE_VIDEO_ENC_PRIV_BYTES 16408u
static uint8_t video_submit_table[FAKE_VIDEO_ENC_PRIV_BYTES];
/* 操作串或栅栏值每变一次加 1（持 video_op_lock）。用例等工作线程时先取这个数、
 * 再查条件，条件不满足就等它变化（d3d12_fake_backend_video_wait_change），不按
 * 1 ms 轮询，也不会漏掉查条件之后才发生的变化。 */
static unsigned video_change_count;

/* 记一次变化并唤醒等在 video_op_cv 上的线程。调用方持 video_op_lock。 */
static void
fake_video_changed_locked(void)
{
   video_change_count++;
   WakeAllConditionVariable(&video_op_cv);
}

static void
fake_video_op(const char *fmt, ...)
{
   va_list args;

   AcquireSRWLockExclusive(&video_op_lock);
   if (video_op_count < D3D12_FAKE_BACKEND_VIDEO_OPS) {
      va_start(args, fmt);
      vsnprintf(video_ops[video_op_count], D3D12_FAKE_BACKEND_VIDEO_OP_CHARS,
                fmt, args);
      va_end(args);
   }
   video_op_count++;
   fake_video_changed_locked();
   ReleaseSRWLockExclusive(&video_op_lock);
}

/* 栅栏在操作串里的名字：三条组栅栏是 P、X、Q，角色的作业栅栏是角色名。 */
static const char *
fake_video_fence_name(enum d3d12_video_fence_select which)
{
   switch (which) {
   case D3D12_VIDEO_FENCE_SEG_START:
      return "P";
   case D3D12_VIDEO_FENCE_DEFERRED_DONE:
      return "X";
   case D3D12_VIDEO_FENCE_COMPANION_DONE:
      return "Q";
   case D3D12_VIDEO_FENCE_JOB_SHADOW_MAIN:
      return "SHADOW_MAIN";
   case D3D12_VIDEO_FENCE_JOB_SHADOW_AUX:
      return "SHADOW_AUX";
   case D3D12_VIDEO_FENCE_JOB_SHADOW_LEG:
      return "SHADOW_LEG";
   case D3D12_VIDEO_FENCE_JOB_SHADOW_JPG:
      return "SHADOW_JPG";
   case D3D12_VIDEO_FENCE_JOB_AUX:
      return "AUX";
   case D3D12_VIDEO_FENCE_JOB_MAIN:
   default:
      return "MAIN";
   }
}

/* 组栅栏在 video_group_fence_value 里的下标；不是组栅栏时返回 -1。 */
static int
fake_video_group_fence_index(enum d3d12_video_fence_select which)
{
   switch (which) {
   case D3D12_VIDEO_FENCE_SEG_START:
      return 0;
   case D3D12_VIDEO_FENCE_DEFERRED_DONE:
      return 1;
   case D3D12_VIDEO_FENCE_COMPANION_DONE:
      return 2;
   default:
      return -1;
   }
}

/* 作业栅栏在 video_job_fence_value 里的下标；不是作业栅栏时返回 -1。 */
static int
fake_video_job_fence_index(enum d3d12_video_fence_select which)
{
   switch (which) {
   case D3D12_VIDEO_FENCE_JOB_MAIN:
      return 0;
   case D3D12_VIDEO_FENCE_JOB_AUX:
      return 1;
   case D3D12_VIDEO_FENCE_JOB_SHADOW_MAIN:
      return 2;
   case D3D12_VIDEO_FENCE_JOB_SHADOW_AUX:
      return 3;
   case D3D12_VIDEO_FENCE_JOB_SHADOW_LEG:
      return 4;
   case D3D12_VIDEO_FENCE_JOB_SHADOW_JPG:
      return 5;
   default:
      return -1;
   }
}

/* 一条栅栏的当前值（组栅栏或作业栅栏）；不是这两类时返回 0。调用方持锁。 */
static uint64_t
fake_video_fence_value_locked(enum d3d12_video_fence_select which)
{
   int index = fake_video_group_fence_index(which);

   if (index >= 0)
      return video_group_fence_value[index];
   index = fake_video_job_fence_index(which);
   return index >= 0 ? video_job_fence_value[index] : 0;
}

/* 角色的作业栅栏在 video_job_fence_value 里的下标。 */
static int
fake_video_job_fence_of_role(enum d3d12_video_role role)
{
   return fake_video_job_fence_index(d3d12_video_fence_job_of(role));
}

static HRESULT
fake_video_group_submit(void *group, enum d3d12_video_role role,
                        const void *table, uint32_t table_bytes,
                        uint32_t frame, const char *tag, uint64_t *out_fence)
{
   int index;

   (void)frame;
   (void)tag;

   if (fake_group_find(group) == NULL)
      return E_FAIL;
   video_submit_table_bytes = table_bytes;
   video_submit_format = 0;
   if (table != NULL) {
      const uint8_t *bytes = table;

      video_submit_format =
         (uint32_t)bytes[8] | ((uint32_t)bytes[9] << 8);
   }
   if (table != NULL && table_bytes <= sizeof(video_submit_table))
      memcpy(video_submit_table, table, table_bytes);
   fake_video_op("%s submit", d3d12_video_role_name(role));
   AcquireSRWLockExclusive(&video_op_lock);
   index = fake_video_job_fence_of_role(role);
   if (index >= 0)
      video_job_fence_value[index] = video_job_fence;
   fake_video_changed_locked();
   ReleaseSRWLockExclusive(&video_op_lock);
   if (out_fence != NULL)
      *out_fence = video_job_fence;
   return S_OK;
}

static HRESULT
fake_video_group_gpu_wait(void *group, enum d3d12_video_role role,
                          enum d3d12_video_fence_select which_fence,
                          uint64_t value)
{
   if (fake_group_find(group) == NULL)
      return E_FAIL;
   fake_video_op("%s wait %s>=%llu", d3d12_video_role_name(role),
                 fake_video_fence_name(which_fence),
                 (unsigned long long)value);
   return S_OK;
}

/* 在角色的上下文上 GPU 等一条 PanVK 队列的完成时间线（保留资源的初始化点）：记一条
 * 操作串 `MAIN wait queue 0xa0>=7`（队列按指针的十六进制写）。point 为 0 时与真实
 * 后端相同、不记；注入了失败码时照记一条，再回它。 */
static HRESULT fail_video_gpu_wait_queue_hr = S_OK;

static HRESULT
fake_video_group_gpu_wait_queue(void *group, enum d3d12_video_role role,
                                void *backend_queue, uint64_t point)
{
   if (fake_group_find(group) == NULL || backend_queue == NULL)
      return E_INVALIDARG;
   if (point == 0)
      return S_OK;
   fake_video_op("%s wait queue 0x%llx>=%llu", d3d12_video_role_name(role),
                 (unsigned long long)(uintptr_t)backend_queue,
                 (unsigned long long)point);
   return fail_video_gpu_wait_queue_hr;
}

void
d3d12_fake_backend_fail_video_gpu_wait_queue(long hr)
{
   fail_video_gpu_wait_queue_hr = (HRESULT)hr;
}

static HRESULT
fake_video_group_gpu_signal(void *group, enum d3d12_video_role role,
                            enum d3d12_video_fence_select which_fence,
                            uint64_t value)
{
   int index;

   if (fake_group_find(group) == NULL)
      return E_FAIL;
   fake_video_op("%s signal %s=%llu", d3d12_video_role_name(role),
                 fake_video_fence_name(which_fence),
                 (unsigned long long)value);
   index = fake_video_group_fence_index(which_fence);
   if (index >= 0) {
      AcquireSRWLockExclusive(&video_op_lock);
      video_group_fence_value[index] = value;
      fake_video_changed_locked();
      ReleaseSRWLockExclusive(&video_op_lock);
   }
   return S_OK;
}

static uint64_t
fake_video_group_fence_read(void *group,
                            enum d3d12_video_fence_select which_fence)
{
   int index;
   uint64_t value;

   if (fake_group_find(group) == NULL)
      return 0;
   index = fake_video_group_fence_index(which_fence);
   if (index < 0)
      return 0;
   AcquireSRWLockExclusive(&video_op_lock);
   value = video_group_fence_value[index];
   ReleaseSRWLockExclusive(&video_op_lock);
   return value;
}

static HRESULT
fake_video_companion_submit(void *group, void *const *cmdbufs, uint32_t count,
                            enum d3d12_video_fence_select which_wait_fence,
                            uint64_t wait_value, uint64_t signal_value)
{
   int index;

   (void)cmdbufs;
   if (fake_group_find(group) == NULL)
      return E_FAIL;
   fake_video_op("COMPANION wait %s>=%llu",
                 fake_video_fence_name(which_wait_fence),
                 (unsigned long long)wait_value);
   fake_video_op("COMPANION submit %u", (unsigned)count);
   fake_video_op("COMPANION signal Q=%llu", (unsigned long long)signal_value);
   index = fake_video_group_fence_index(D3D12_VIDEO_FENCE_COMPANION_DONE);
   if (index >= 0) {
      AcquireSRWLockExclusive(&video_op_lock);
      video_group_fence_value[index] = signal_value;
      fake_video_changed_locked();
      ReleaseSRWLockExclusive(&video_op_lock);
   }
   return S_OK;
}

/* 延后段的 CPU 信号：只接受三条组栅栏，与真后端同一口径。 */
static HRESULT
fake_video_group_cpu_signal(void *group,
                            enum d3d12_video_fence_select which_fence,
                            uint64_t value)
{
   int index;

   if (fake_group_find(group) == NULL)
      return E_FAIL;
   index = fake_video_group_fence_index(which_fence);
   if (index < 0)
      return E_INVALIDARG;
   fake_video_op("cpu signal %s=%llu", fake_video_fence_name(which_fence),
                 (unsigned long long)value);
   AcquireSRWLockExclusive(&video_op_lock);
   video_group_fence_value[index] = value;
   fake_video_changed_locked();
   ReleaseSRWLockExclusive(&video_op_lock);
   return S_OK;
}

/* 延后段的 CPU 等：等到值或超时。真的等，多线程用例靠它同步（拆队列时先由排空
 * 信号 X，任务里的等才返回）。timeout_ms 为 D3D12_VIDEO_CPU_WAIT_INFINITE 时
 * 不设上限。 */
static HRESULT
fake_video_group_cpu_wait(void *group,
                          enum d3d12_video_fence_select which_fence,
                          uint64_t value, uint32_t timeout_ms)
{
   uint64_t deadline = timeout_ms == D3D12_VIDEO_CPU_WAIT_INFINITE
                          ? UINT64_MAX
                          : (uint64_t)GetTickCount64() + timeout_ms;

   if (fake_group_find(group) == NULL)
      return E_FAIL;
   fake_video_op("cpu wait %s>=%llu", fake_video_fence_name(which_fence),
                 (unsigned long long)value);
   if (fail_group_cpu_wait_hr != S_OK)
      return fail_group_cpu_wait_hr;

   AcquireSRWLockExclusive(&video_op_lock);
   while (fake_video_fence_value_locked(which_fence) < value) {
      if (timeout_ms == D3D12_VIDEO_CPU_WAIT_INFINITE) {
         SleepConditionVariableSRW(&video_op_cv, &video_op_lock, INFINITE, 0);
      } else {
         uint64_t now = (uint64_t)GetTickCount64();
         DWORD left;

         if (now >= deadline) {
            ReleaseSRWLockExclusive(&video_op_lock);
            return DXGI_ERROR_WAIT_TIMEOUT;
         }
         left = (DWORD)(deadline - now);
         if (!SleepConditionVariableSRW(&video_op_cv, &video_op_lock, left, 0) &&
             GetLastError() == ERROR_TIMEOUT &&
             fake_video_fence_value_locked(which_fence) < value) {
            ReleaseSRWLockExclusive(&video_op_lock);
            return DXGI_ERROR_WAIT_TIMEOUT;
         }
      }
   }
   ReleaseSRWLockExclusive(&video_op_lock);
   return S_OK;
}

/* 延后段的暂存块：一块静态缓冲，交回的 GPU 地址按固定基址。暂存块不记操作串。 */
static _Alignas(16) unsigned char fake_scratch[D3D12_FAKE_BACKEND_VIDEO_SCRATCH];

static HRESULT
fake_video_scratch_create(void *group, uint64_t bytes, void **out_cpu,
                          uint64_t *out_gpu_va, void **out_handle)
{
   if (fake_group_find(group) == NULL || bytes == 0 ||
       bytes > sizeof(fake_scratch) || out_cpu == NULL || out_gpu_va == NULL ||
       out_handle == NULL)
      return E_INVALIDARG;
   *out_cpu = fake_scratch;
   *out_gpu_va = D3D12_FAKE_BACKEND_VIDEO_SCRATCH_VA;
   *out_handle = fake_scratch;
   return S_OK;
}

static void
fake_video_scratch_destroy(void *group, void *handle)
{
   (void)group;
   (void)handle;
}

/* W 专用队列的两项：提交记一条操作串 `WORKER submit <count>` 并按次序交出从 1 起
 * 每次加 1 的点；CPU 等一个点记一条 `WORKER wait point>=<n>` 并立即回成功（假后端
 * 不模拟执行）。两处都可注入失败：第 nth 次调用（从 1 起，nth 为 0 或负数时每一次）
 * 回注入的码。提交失败时点不前进（与 PanVK 的提交同一口径）。 */
static unsigned worker_submit_calls;
static unsigned worker_wait_calls;
static uint64_t worker_queue_point;
static HRESULT fail_worker_submit_hr = S_OK;
static int fail_worker_submit_nth;
static HRESULT fail_worker_wait_hr = S_OK;
static int fail_worker_wait_nth;

static HRESULT
fake_video_worker_queue_submit(void *group, void *const *cmdbufs, uint32_t count,
                               uint64_t *out_point)
{
   if (out_point != NULL)
      *out_point = 0;
   if (fake_group_find(group) == NULL || cmdbufs == NULL || count == 0 ||
       out_point == NULL)
      return E_INVALIDARG;
   fake_video_op("WORKER submit %u", (unsigned)count);
   worker_submit_calls++;
   if (fail_worker_submit_hr != S_OK &&
       (fail_worker_submit_nth <= 0 ||
        (unsigned)fail_worker_submit_nth == worker_submit_calls))
      return fail_worker_submit_hr;
   worker_queue_point++;
   *out_point = worker_queue_point;
   return S_OK;
}

static HRESULT
fake_video_worker_queue_wait(void *group, uint64_t point, uint32_t timeout_ms)
{
   (void)timeout_ms;
   if (fake_group_find(group) == NULL)
      return E_INVALIDARG;
   /* 点 0 是空操作：与真后端同一口径，不进等待、不记操作串。 */
   if (point == 0)
      return S_OK;
   fake_video_op("WORKER wait point>=%llu", (unsigned long long)point);
   worker_wait_calls++;
   if (fail_worker_wait_hr != S_OK &&
       (fail_worker_wait_nth <= 0 ||
        (unsigned)fail_worker_wait_nth == worker_wait_calls))
      return fail_worker_wait_hr;
   return S_OK;
}

void
d3d12_fake_backend_set_video_job_fence(uint64_t value)
{
   video_job_fence = value;
}

/* VDPU121 的七项作业计数：按调用次序取注入的快照，取完之后一直用最后一项；没有
 * 注入时按调用次数递增（ok 与 start 每次加 1，模拟每一次提交都正常执行），公共层
 * 因此判出"没有落在复位窗口内"。调用次数照记，用例按它核对旧格式每帧读两次（提交
 * 前与栅栏到点后）。失败注入回注入的码（旧格式按计数不可用处理）。这一项可整体
 * 摘掉（v121_counts 置空），用例据此核对"后端没有这一项"的一支。 */
static struct d3d12_video_v121_counts fake_v121_counts_list[8];
static unsigned fake_v121_counts_entries;
static unsigned fake_v121_counts_calls;
static HRESULT fail_v121_counts_hr = S_OK;

static HRESULT
fake_video_v121_counts(struct d3d12_device *dev,
                       struct d3d12_video_v121_counts *out)
{
   unsigned index;

   (void)dev;
   if (out == NULL)
      return E_INVALIDARG;
   memset(out, 0, sizeof *out);
   fake_v121_counts_calls++;
   if (fail_v121_counts_hr != S_OK)
      return fail_v121_counts_hr;
   if (fake_v121_counts_entries == 0) {
      out->ok = fake_v121_counts_calls;
      out->start = fake_v121_counts_calls;
      return S_OK;
   }
   index = fake_v121_counts_calls - 1u;
   if (index >= fake_v121_counts_entries)
      index = fake_v121_counts_entries - 1u;
   *out = fake_v121_counts_list[index];
   return S_OK;
}

void
d3d12_fake_backend_set_video_group_fence(
   enum d3d12_video_fence_select which_fence, uint64_t value)
{
   int index = fake_video_group_fence_index(which_fence);

   if (index < 0)
      return;
   AcquireSRWLockExclusive(&video_op_lock);
   video_group_fence_value[index] = value;
   fake_video_changed_locked();
   ReleaseSRWLockExclusive(&video_op_lock);
}

uint64_t
d3d12_fake_backend_video_group_fence(
   enum d3d12_video_fence_select which_fence)
{
   int index = fake_video_group_fence_index(which_fence);
   uint64_t value = 0;

   if (index < 0)
      return 0;
   AcquireSRWLockExclusive(&video_op_lock);
   value = video_group_fence_value[index];
   ReleaseSRWLockExclusive(&video_op_lock);
   return value;
}

unsigned
d3d12_fake_backend_video_changes(void)
{
   unsigned count;

   AcquireSRWLockExclusive(&video_op_lock);
   count = video_change_count;
   ReleaseSRWLockExclusive(&video_op_lock);
   return count;
}

int
d3d12_fake_backend_video_wait_change(unsigned seen, unsigned timeout_ms)
{
   ULONGLONG deadline = GetTickCount64() + timeout_ms;
   int changed;

   AcquireSRWLockExclusive(&video_op_lock);
   while (video_change_count == seen) {
      ULONGLONG now = GetTickCount64();

      if (now >= deadline)
         break;
      SleepConditionVariableSRW(&video_op_cv, &video_op_lock,
                                (DWORD)(deadline - now), 0);
   }
   changed = video_change_count != seen;
   ReleaseSRWLockExclusive(&video_op_lock);
   return changed;
}

int
d3d12_fake_backend_video_op_count(void)
{
   int count;

   AcquireSRWLockExclusive(&video_op_lock);
   count = video_op_count;
   ReleaseSRWLockExclusive(&video_op_lock);
   return count;
}

const char *
d3d12_fake_backend_video_op(int i)
{
   /* 记录在写入之后不再改动：不持锁返回串的指针（调用方在 count 之内读）。 */
   return i >= 0 && i < video_op_count && i < D3D12_FAKE_BACKEND_VIDEO_OPS
             ? video_ops[i]
             : NULL;
}

uint32_t
d3d12_fake_backend_video_submit_bytes(void)
{
   return video_submit_table_bytes;
}

uint32_t
d3d12_fake_backend_video_submit_format(void)
{
   return video_submit_format;
}

uint32_t
d3d12_fake_backend_video_submit_reg(uint32_t reg)
{
   const uint8_t *table = video_submit_table;
   uint32_t count, i;

   if (video_submit_table_bytes < 16u ||
       video_submit_table_bytes > (uint32_t)sizeof video_submit_table)
      return 0;
   /* 头 16 字节的最后两项是格式与条目数（条目在偏移 16，每项 8 字节，寄存器在
    * 项首的 16 位、值是低 32 位）。 */
   count = (uint32_t)table[10] | ((uint32_t)table[11] << 8);
   if (count > 2048u)
      count = 2048u;
   for (i = 0; i < count; ++i) {
      const uint8_t *entry = table + 16u + (size_t)i * 8u;

      if (((uint32_t)entry[0] | ((uint32_t)entry[1] << 8)) == reg * 4u)
         return (uint32_t)entry[4] | ((uint32_t)entry[5] << 8) |
                ((uint32_t)entry[6] << 16) | ((uint32_t)entry[7] << 24);
   }
   return 0;
}

uint32_t
d3d12_fake_backend_video_table_value_count(uint32_t value)
{   uint32_t i, count, values = 0;

   if (video_submit_table_bytes != FAKE_VIDEO_ENC_PRIV_BYTES)
      return 0;
   count = (uint32_t)video_submit_table[10] |
           ((uint32_t)video_submit_table[11] << 8);
   for (i = 0; i < count && i < 2048u; ++i) {
      const uint8_t *entry = video_submit_table + 16u + (size_t)i * 8u;

      if (((uint32_t)entry[4] | ((uint32_t)entry[5] << 8) |
           ((uint32_t)entry[6] << 16) | ((uint32_t)entry[7] << 24)) == value)
         values++;
   }
   return values;
}

static struct d3d12_video_backend fake_video_backend = {
   .map32 = fake_video_map32,
   .unmap32 = fake_video_unmap32,
   .group_create = fake_video_group_create,
   .group_destroy = fake_video_group_destroy,
   .group_info = fake_video_group_info,
   .group_submit = fake_video_group_submit,
   .group_gpu_wait = fake_video_group_gpu_wait,
   .group_gpu_signal = fake_video_group_gpu_signal,
   .group_fence_read = fake_video_group_fence_read,
   .companion_submit = fake_video_companion_submit,
   .group_cpu_signal = fake_video_group_cpu_signal,
   .group_cpu_wait = fake_video_group_cpu_wait,
   .scratch_create = fake_video_scratch_create,
   .scratch_destroy = fake_video_scratch_destroy,
   .worker_queue_submit = fake_video_worker_queue_submit,
   .worker_queue_wait = fake_video_worker_queue_wait,
   .v121_counts = fake_video_v121_counts,
   .group_gpu_wait_queue = fake_video_group_gpu_wait_queue,
};

/* VDPU121 计数的注入：list 里的快照按调用次序交回（至多 8 项，取完一直用最后
 * 一项），count 为 0 时恢复全 0 的快照。present 为假时把这一项从子表里摘掉，
 * 模拟早期或裁剪过的后端。 */
void
d3d12_fake_backend_set_video_v121_counts(
   const struct d3d12_video_v121_counts *list, unsigned count)
{
   if (count > 8u)
      count = 8u;
   if (count != 0u && list != NULL)
      memcpy(fake_v121_counts_list, list,
             count * sizeof fake_v121_counts_list[0]);
   fake_v121_counts_entries = list != NULL ? count : 0u;
}

void
d3d12_fake_backend_fail_video_v121_counts(long hr)
{
   fail_v121_counts_hr = (HRESULT)hr;
}

unsigned
d3d12_fake_backend_video_v121_count_calls(void)
{
   return fake_v121_counts_calls;
}

void
d3d12_fake_backend_set_video_v121_counts_present(bool present)
{
   fake_video_backend.v121_counts = present ? fake_video_v121_counts : NULL;
}


void
d3d12_fake_backend_fail_video_worker_submit(int nth, long hr)
{
   fail_worker_submit_nth = nth;
   fail_worker_submit_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_video_worker_wait(int nth, long hr)
{
   fail_worker_wait_nth = nth;
   fail_worker_wait_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_video_map32(int nth, long hr)
{
   fail_video_map32_nth = nth;
   fail_video_map32_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_set_video_map32_va(uint64_t va)
{
   video_map32_va = va;
}

int
d3d12_fake_backend_video_call_count(void)
{
   return video_call_count;
}

const struct d3d12_fake_backend_video_call *
d3d12_fake_backend_video_call(int i)
{
   return i >= 0 && i < video_call_count && i < D3D12_FAKE_BACKEND_VIDEO_CALLS
             ? &video_calls[i]
             : NULL;
}

/* 多平面叠加要问的显示适配器：回固定的一台。LUID 0x2222 是用例取的值；显示源
 * 2 个，按开发板实测的两个输出（\\.\DISPLAY1 与 \\.\DISPLAY2）。 */
static HRESULT
fake_display_adapter(struct d3d12_device *dev, LUID *out_luid,
                     unsigned *out_num_sources)
{
   (void)dev;
   record("present:display_adapter");
   out_luid->LowPart = 0x2222;
   out_luid->HighPart = 0;
   *out_num_sources = 2;
   return S_OK;
}

/* ---- 稀疏一节 -------------------------------------------------------------- */

/* 一个由假后端交出的稀疏对象。句柄是静态对象里一个字符的地址（只当标识，不解
 * 引用）；块表只按整块（64 KiB）记不透明区间，图像区域表记区域起点那一块。 */
struct fake_sparse_object {
   bool used;
   bool image;
   char handle;
   uint32_t tile_count;
   uint64_t base;
   struct d3d12_fake_backend_sparse_tile tiles[D3D12_FAKE_BACKEND_SPARSE_TILES];
   struct d3d12_fake_backend_sparse_region
      regions[D3D12_FAKE_BACKEND_SPARSE_REGIONS];
   uint32_t region_count;
};

static struct fake_sparse_object
   sparse_objects[D3D12_FAKE_BACKEND_SPARSE_OBJECTS];
static struct d3d12_fake_backend_sparse_call
   sparse_calls[D3D12_FAKE_BACKEND_SPARSE_CALLS];
static uint32_t sparse_call_count;
static uint32_t sparse_base = 0x50000000u;

/* 缺省回答：512×512 R8G8B8A8 3 级的稀疏查询（块 128×128、标准、mip 尾从第 3
 * 级起 64 KiB、层距 64 KiB、单份 mip 尾、每切片 1 块）与 v10、RK_VK_SPARSE 不设
 * 时的特性报告。 */
static struct d3d12_sparse_image_layout sparse_layout = {
   .granularity_width = 128,
   .granularity_height = 128,
   .granularity_depth = 1,
   .standard = true,
   .single_miptail = false,
   .mip_tail_first_lod = 3,
   .mip_tail_size = 65536,
   .mip_tail_offset = 0,
   .mip_tail_stride = 65536,
   .packed_tiles_per_slice = 1,
};
static struct d3d12_sparse_format_props sparse_format = {
   .supported = true,
   .standard = true,
   .granularity_width = 128,
   .granularity_height = 128,
   .granularity_depth = 1,
};
static struct d3d12_sparse_features sparse_features = {
   .sparse_binding = true,
   .sparse_residency_buffer = true,
   .sparse_residency_image_2d = true,
   .residency_standard_2d_block_shape = true,
   .sparse_residency_4_samples = false,
   .filter_minmax_single_component_formats = true,
};
static int fail_sparse_bind_nth;
static long fail_sparse_bind_hr;
/* 注入的失败那一次已排出的操作数（d3d12_fake_backend_fail_sparse_bind_queued）。 */
static uint32_t fail_sparse_bind_queued;

/* 注入的失败而已排出 fail_sparse_bind_queued 项时，照 PanVK 一侧的约定交回已排出
 * 部分的完成点 after_value + 已排出项数，并把下一个提交点推进到它。 */
static void
fake_sparse_bind_fail_done(void *queue, uint64_t after_value,
                           uint64_t *out_done)
{
   if (fail_sparse_bind_queued == 0 || queue == NULL || out_done == NULL)
      return;
   *out_done = after_value + fail_sparse_bind_queued;
   simple_mtx_lock(&queue_lock);
   if (*out_done > next_queue_point)
      next_queue_point = *out_done;
   simple_mtx_unlock(&queue_lock);
}
static int sparse_bind_calls;

static struct d3d12_fake_backend_sparse_call *
fake_sparse_record(const char *name, bool image, void *object)
{
   struct d3d12_fake_backend_sparse_call *rec = NULL;

   if (sparse_call_count < D3D12_FAKE_BACKEND_SPARSE_CALLS) {
      rec = &sparse_calls[sparse_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
      rec->image = image;
      rec->object = object;
   }
   sparse_call_count++;
   record(name);
   return rec;
}

static struct fake_sparse_object *
fake_sparse_object_find(void *object)
{
   if (object == NULL)
      return NULL;

   for (uint32_t i = 0; i < D3D12_FAKE_BACKEND_SPARSE_OBJECTS; i++) {
      if (sparse_objects[i].used && &sparse_objects[i].handle == object)
         return &sparse_objects[i];
   }
   return NULL;
}

static void *
fake_sparse_object_alloc(bool image)
{
   for (uint32_t i = 0; i < D3D12_FAKE_BACKEND_SPARSE_OBJECTS; i++) {
      struct fake_sparse_object *obj = &sparse_objects[i];

      if (obj->used)
         continue;
      *obj = (struct fake_sparse_object){};
      obj->used = true;
      obj->image = image;
      obj->base = sparse_base;
      sparse_base += 0x100000;
      return &obj->handle;
   }
   return NULL;
}

static HRESULT
fake_sparse_buffer_create(struct d3d12_device *dev, uint32_t usage,
                          uint64_t size, void **out_buffer,
                          struct d3d12_sparse_buffer_info *out_info)
{
   struct d3d12_fake_backend_sparse_call *rec =
      fake_sparse_record("sparse:buffer_create", false, NULL);
   struct fake_sparse_object *obj;
   void *handle;

   (void)dev;

   if (out_buffer != NULL)
      *out_buffer = NULL;
   if (out_info != NULL)
      *out_info = (struct d3d12_sparse_buffer_info){};
   if (out_buffer == NULL || out_info == NULL || size == 0)
      return E_FAIL;

   handle = fake_sparse_object_alloc(false);
   if (handle == NULL) {
      if (rec != NULL)
         rec->hr = E_FAIL;
      return E_FAIL;
   }

   obj = fake_sparse_object_find(handle);
   obj->tile_count =
      (uint32_t)((size + D3D12_SPARSE_TILE_BYTES - 1) / D3D12_SPARSE_TILE_BYTES);

   if (rec != NULL) {
      rec->object = handle;
      rec->usage = usage;
      rec->size = size;
      rec->hr = S_OK;
   }
   *out_buffer = handle;
   *out_info = (struct d3d12_sparse_buffer_info){
      .address = obj->base,
      .tile_count = obj->tile_count,
   };
   return S_OK;
}

static void
fake_sparse_buffer_destroy(struct d3d12_device *dev, void *buffer)
{
   struct d3d12_fake_backend_sparse_call *rec =
      fake_sparse_record("sparse:buffer_destroy", false, buffer);
   struct fake_sparse_object *obj = fake_sparse_object_find(buffer);

   (void)dev;

   if (obj != NULL)
      *obj = (struct fake_sparse_object){};
   if (rec != NULL)
      rec->hr = S_OK;
}

static HRESULT
fake_sparse_image_create(struct d3d12_device *dev,
                         const struct d3d12_image_params *params,
                         void **out_image, uint64_t *out_address)
{
   struct d3d12_fake_backend_sparse_call *rec =
      fake_sparse_record("sparse:image_create", true, NULL);
   struct fake_sparse_object *obj;
   void *handle;

   (void)dev;

   if (out_image != NULL)
      *out_image = NULL;
   if (out_address != NULL)
      *out_address = 0;
   if (params == NULL || out_image == NULL || out_address == NULL)
      return E_FAIL;

   handle = fake_sparse_object_alloc(true);
   if (handle == NULL) {
      if (rec != NULL)
         rec->hr = E_FAIL;
      return E_FAIL;
   }

   obj = fake_sparse_object_find(handle);
   /* 图像的标准块数由前端的规则头按块形状算，假后端不知道；绑定按区域记录，
    * 块数按 mip 尾之前的级数与 1 层估一个上限，留 0 表示"按区域记录"。 */
   obj->tile_count = 0;

   if (rec != NULL) {
      rec->object = handle;
      rec->width = params->width;
      rec->height = params->height;
      rec->mip_levels = params->mip_levels;
      rec->sample_count = params->sample_count;
      rec->format = (uint32_t)params->format;
      rec->hr = S_OK;
   }
   *out_image = handle;
   *out_address = obj->base;
   return S_OK;
}

static void
fake_sparse_image_destroy(struct d3d12_device *dev, void *image)
{
   struct d3d12_fake_backend_sparse_call *rec =
      fake_sparse_record("sparse:image_destroy", true, image);
   struct fake_sparse_object *obj = fake_sparse_object_find(image);

   (void)dev;

   if (obj != NULL)
      *obj = (struct fake_sparse_object){};
   if (rec != NULL)
      rec->hr = S_OK;
}

static HRESULT
fake_sparse_image_layout(struct d3d12_device *dev, void *image,
                         struct d3d12_sparse_image_layout *out)
{
   struct d3d12_fake_backend_sparse_call *rec =
      fake_sparse_record("sparse:image_layout", true, image);

   (void)dev;

   if (out != NULL)
      *out = (struct d3d12_sparse_image_layout){};
   if (image == NULL || out == NULL || fake_sparse_object_find(image) == NULL)
      return E_FAIL;

   *out = sparse_layout;
   if (rec != NULL)
      rec->hr = S_OK;
   return S_OK;
}

static HRESULT
fake_sparse_format_props(struct d3d12_device *dev, uint32_t pipe_format,
                         uint32_t sample_count, uint32_t usage,
                         struct d3d12_sparse_format_props *out)
{
   struct d3d12_fake_backend_sparse_call *rec =
      fake_sparse_record("sparse:format_props", false, NULL);

   (void)dev;

   if (rec != NULL) {
      rec->format = pipe_format;
      rec->sample_count = sample_count;
      rec->usage = usage;
   }
   if (out == NULL)
      return E_FAIL;

   *out = (struct d3d12_sparse_format_props){};
   if (pipe_format != 0u && sparse_format.supported) {
      *out = sparse_format;
      /* 采样数不为 1 时与 PanVK 一致：不出答案。 */
      if (sample_count != 1u)
         *out = (struct d3d12_sparse_format_props){};
   }
   if (rec != NULL)
      rec->hr = S_OK;
   return S_OK;
}

static bool
fake_sparse_features(struct d3d12_device *dev,
                     struct d3d12_sparse_features *out)
{
   struct d3d12_fake_backend_sparse_call *rec =
      fake_sparse_record("sparse:features", false, NULL);

   (void)dev;

   if (out == NULL)
      return false;
   *out = sparse_features;
   if (rec != NULL)
      rec->hr = S_OK;
   return true;
}

/* 把一批绑定记进块表与区域表。失败时（返回 E_FAIL）两块表都不改：两个循环先写
 * 到临时表，整批核对通过后再提交，这样失败注入那一次的记录与真实后端"整批不
 * 提交"一致。 */
static HRESULT
fake_sparse_apply_binds(struct fake_sparse_object *obj,
                        const struct d3d12_sparse_bind *batch)
{
   struct d3d12_fake_backend_sparse_tile
      tiles[D3D12_FAKE_BACKEND_SPARSE_TILES];
   struct d3d12_fake_backend_sparse_region
      regions[D3D12_FAKE_BACKEND_SPARSE_REGIONS];
   uint32_t tile_count;
   uint32_t region_count;

   if (obj == NULL || batch == NULL)
      return E_FAIL;

   memcpy(tiles, obj->tiles, sizeof(tiles));
   memcpy(regions, obj->regions, sizeof(regions));
   tile_count = obj->tile_count;
   region_count = obj->region_count;

   for (uint32_t i = 0; i < batch->opaque_count; i++) {
      const struct d3d12_sparse_opaque_bind *in = &batch->opaque[i];
      const uint32_t first = (uint32_t)(in->resource_offset /
                                        D3D12_SPARSE_TILE_BYTES);
      const uint32_t count =
         (uint32_t)((in->size + D3D12_SPARSE_TILE_BYTES - 1) /
                    D3D12_SPARSE_TILE_BYTES);

      for (uint32_t k = 0; k < count; k++) {
         const uint32_t tile = first + k;

         if (tile >= D3D12_FAKE_BACKEND_SPARSE_TILES)
            return E_FAIL;
         tiles[tile] = (struct d3d12_fake_backend_sparse_tile){
            .used = true,
            .memory = (uint64_t)(uintptr_t)in->memory,
            .memory_offset = in->memory_offset + (uint64_t)k *
                               D3D12_SPARSE_TILE_BYTES,
         };
         if (tile + 1 > tile_count)
            tile_count = tile + 1;
      }
   }

   for (uint32_t i = 0; i < batch->image_bind_count; i++) {
      const struct d3d12_sparse_image_bind *in = &batch->image_binds[i];
      const uint32_t tile_x =
         sparse_layout.granularity_width != 0
            ? in->offset_x / sparse_layout.granularity_width
            : 0;
      const uint32_t tile_y =
         sparse_layout.granularity_height != 0
            ? in->offset_y / sparse_layout.granularity_height
            : 0;
      /* 同一块以后一次为准：先找已记的项，没有时占一项（region_count 之后）。 */
      uint32_t slot = region_count;

      for (uint32_t s = 0; s < region_count; s++) {
         const struct d3d12_fake_backend_sparse_region *r = &regions[s];

         if (r->used && r->mip_level == in->mip_level &&
             r->array_layer == in->array_layer && r->tile_x == tile_x &&
             r->tile_y == tile_y) {
            slot = s;
            break;
         }
      }
      if (slot >= D3D12_FAKE_BACKEND_SPARSE_REGIONS)
         return E_FAIL;

      regions[slot] = (struct d3d12_fake_backend_sparse_region){
         .used = true,
         .mip_level = in->mip_level,
         .array_layer = in->array_layer,
         .tile_x = tile_x,
         .tile_y = tile_y,
         .memory = (uint64_t)(uintptr_t)in->memory,
         .memory_offset = in->memory_offset,
      };
      if (slot == region_count)
         region_count++;
   }

   memcpy(obj->tiles, tiles, sizeof(tiles));
   memcpy(obj->regions, regions, sizeof(regions));
   obj->tile_count = tile_count;
   obj->region_count = region_count;
   return S_OK;
}

static HRESULT
fake_sparse_bind(struct d3d12_device *dev, void *queue, uint64_t after_value,
                 const struct d3d12_sparse_bind *batch, uint64_t *out_done)
{
   const char *name;
   struct d3d12_fake_backend_sparse_call *rec;
   struct fake_sparse_object *obj;
   HRESULT hr = S_OK;

   (void)dev;

   if (out_done != NULL)
      *out_done = 0;

   if (queue == NULL && after_value != 0) {
      d3d12_log_once(__func__, "queue",
                     "fake sparse bind rejected: queue is NULL, after value "
                     "%llu: a nonzero completion point needs the queue that "
                     "owns it, return E_INVALIDARG (0x80070057)",
                     (unsigned long long)after_value);
      return E_INVALIDARG;
   }

   name = batch != NULL && batch->image != NULL ? "sparse:image_bind"
                                                : "sparse:buffer_bind";
   rec = fake_sparse_record(name, batch != NULL && batch->image != NULL,
                            batch != NULL ? (batch->image != NULL ? batch->image
                                                                   : batch->buffer)
                                          : NULL);

   sparse_bind_calls++;
   if (fail_sparse_bind_hr != S_OK &&
       (fail_sparse_bind_nth <= 0 || fail_sparse_bind_nth == sparse_bind_calls)) {
      hr = (HRESULT)fail_sparse_bind_hr;
      fake_sparse_bind_fail_done(queue, after_value, out_done);
   }

   if (batch == NULL || out_done == NULL ||
       ((batch->buffer == NULL) == (batch->image == NULL)))
      hr = E_FAIL;

   obj = batch != NULL
            ? fake_sparse_object_find(batch->image != NULL ? batch->image
                                                           : batch->buffer)
            : NULL;
   if (hr == S_OK)
      hr = fake_sparse_apply_binds(obj, batch);

   if (hr == S_OK && out_done != NULL)
      *out_done = after_value + batch->opaque_count + batch->image_bind_count;

   /* 与 PanVK 一侧相同：绑定完成之后把这条队列的下一个信号点推进到完成点，下一次
    * 提交的点从完成点加一起。假后端的提交点各队列共用一个计数。 */
   if (hr == S_OK && queue != NULL && out_done != NULL) {
      simple_mtx_lock(&queue_lock);
      if (*out_done > next_queue_point)
         next_queue_point = *out_done;
      simple_mtx_unlock(&queue_lock);
   }

   if (rec != NULL) {
      rec->queue = queue;
      rec->after_value = after_value;
      rec->done = out_done != NULL ? *out_done : 0;
      rec->hr = hr;
      if (batch != NULL) {
         rec->opaque_count = batch->opaque_count;
         rec->image_bind_count = batch->image_bind_count;
      }
   }
   return hr;
}

static HRESULT
fake_sparse_bind_repeat(struct d3d12_device *dev, void *queue,
                        uint64_t after_value, void *buffer, void *image,
                        void *memory, uint64_t memory_offset, uint64_t range,
                        uint64_t *out_done)
{
   struct d3d12_fake_backend_sparse_call *rec;
   struct fake_sparse_object *obj;
   HRESULT hr = S_OK;

   (void)dev;

   if (out_done != NULL)
      *out_done = 0;

   if (queue == NULL && after_value != 0) {
      d3d12_log_once(__func__, "queue",
                     "fake sparse repeat bind rejected: queue is NULL, after "
                     "value %llu: a nonzero completion point needs the queue "
                     "that owns it, return E_INVALIDARG (0x80070057)",
                     (unsigned long long)after_value);
      return E_INVALIDARG;
   }

   rec = fake_sparse_record("sparse:repeat_bind", image != NULL,
                            image != NULL ? image : buffer);
   obj = fake_sparse_object_find(image != NULL ? image : buffer);

   sparse_bind_calls++;
   if (fail_sparse_bind_hr != S_OK &&
       (fail_sparse_bind_nth <= 0 || fail_sparse_bind_nth == sparse_bind_calls)) {
      hr = (HRESULT)fail_sparse_bind_hr;
      fake_sparse_bind_fail_done(queue, after_value, out_done);
   }

   if (obj == NULL || memory == NULL || out_done == NULL ||
       ((buffer == NULL) == (image == NULL)) ||
       range == 0 || range % D3D12_SPARSE_TILE_BYTES != 0)
      hr = E_FAIL;

   if (hr == S_OK) {
      /* 整段重复映射：把已知的块全部记成同一个内存与偏移。图对象的块表按区域
       * 记录，这里也把已记的区域指向同一块内存。 */
      for (uint32_t i = 0; i < D3D12_FAKE_BACKEND_SPARSE_TILES; i++) {
         if (obj->tiles[i].used)
            obj->tiles[i] = (struct d3d12_fake_backend_sparse_tile){
               .used = true,
               .memory = (uint64_t)(uintptr_t)memory,
               .memory_offset = memory_offset,
            };
      }
      for (uint32_t i = 0; i < obj->region_count; i++) {
         obj->regions[i].memory = (uint64_t)(uintptr_t)memory;
         obj->regions[i].memory_offset = memory_offset;
      }
      *out_done = after_value + 1;
   }

   if (rec != NULL) {
      rec->memory = (uint64_t)(uintptr_t)memory;
      rec->memory_offset = memory_offset;
      rec->range = range;
      rec->after_value = after_value;
      rec->done = out_done != NULL ? *out_done : 0;
      rec->hr = hr;
   }
   return hr;
}

void
d3d12_fake_backend_set_sparse_layout(
   const struct d3d12_sparse_image_layout *layout)
{
   if (layout != NULL)
      sparse_layout = *layout;
   else
      sparse_layout = (struct d3d12_sparse_image_layout){
         .granularity_width = 128,
         .granularity_height = 128,
         .granularity_depth = 1,
         .standard = true,
         .mip_tail_first_lod = 3,
         .mip_tail_size = 65536,
         .mip_tail_stride = 65536,
         .packed_tiles_per_slice = 1,
      };
}

void
d3d12_fake_backend_set_sparse_format_props(bool supported,
                                           uint32_t granularity_width,
                                           uint32_t granularity_height)
{
   sparse_format = (struct d3d12_sparse_format_props){
      .supported = supported,
      .standard = true,
      .granularity_width = granularity_width,
      .granularity_height = granularity_height,
      .granularity_depth = 1,
   };
}

void
d3d12_fake_backend_set_sparse_features(
   const struct d3d12_sparse_features *features)
{
   if (features != NULL)
      sparse_features = *features;
   else
      sparse_features = (struct d3d12_sparse_features){
         .sparse_binding = true,
         .sparse_residency_buffer = true,
         .sparse_residency_image_2d = true,
         .residency_standard_2d_block_shape = true,
         .sparse_residency_4_samples = false,
         .filter_minmax_single_component_formats = true,
      };
}

void
d3d12_fake_backend_fail_sparse_bind(int nth, long hr)
{
   fail_sparse_bind_nth = nth;
   fail_sparse_bind_hr = (long)hr;
}

void
d3d12_fake_backend_fail_sparse_bind_queued(uint32_t queued)
{
   fail_sparse_bind_queued = queued;
}

int
d3d12_fake_backend_sparse_call_count(void)
{
   return sparse_call_count;
}

const struct d3d12_fake_backend_sparse_call *
d3d12_fake_backend_sparse_call(int i)
{
   return i >= 0 && i < sparse_call_count && i < D3D12_FAKE_BACKEND_SPARSE_CALLS
             ? &sparse_calls[i]
             : NULL;
}

int
d3d12_fake_backend_sparse_object_count(void)
{
   int count = 0;

   for (uint32_t i = 0; i < D3D12_FAKE_BACKEND_SPARSE_OBJECTS; i++) {
      if (sparse_objects[i].used)
         count++;
   }
   return count;
}

void *
d3d12_fake_backend_sparse_object(int i, bool *is_image, uint32_t *tile_count)
{
   int seen = 0;

   for (uint32_t k = 0; k < D3D12_FAKE_BACKEND_SPARSE_OBJECTS; k++) {
      if (!sparse_objects[k].used)
         continue;
      if (seen++ != i)
         continue;
      if (is_image != NULL)
         *is_image = sparse_objects[k].image;
      if (tile_count != NULL)
         *tile_count = sparse_objects[k].tile_count;
      return &sparse_objects[k].handle;
   }
   return NULL;
}

uint32_t
d3d12_fake_backend_sparse_object_tile_count(void *object)
{
   struct fake_sparse_object *obj = fake_sparse_object_find(object);

   return obj != NULL ? obj->tile_count : 0;
}

bool
d3d12_fake_backend_sparse_tile(void *object, uint32_t tile,
                               uint64_t *memory, uint64_t *memory_offset)
{
   struct fake_sparse_object *obj = fake_sparse_object_find(object);

   if (obj == NULL || tile >= D3D12_FAKE_BACKEND_SPARSE_TILES ||
       !obj->tiles[tile].used)
      return false;
   if (memory != NULL)
      *memory = obj->tiles[tile].memory;
   if (memory_offset != NULL)
      *memory_offset = obj->tiles[tile].memory_offset;
   return true;
}

bool
d3d12_fake_backend_sparse_region(void *object, uint32_t mip_level,
                                 uint32_t array_layer, uint32_t tile_x,
                                 uint32_t tile_y, uint64_t *memory,
                                 uint64_t *memory_offset)
{
   struct fake_sparse_object *obj = fake_sparse_object_find(object);

   if (obj == NULL)
      return false;
   for (uint32_t i = 0; i < obj->region_count; i++) {
      const struct d3d12_fake_backend_sparse_region *r = &obj->regions[i];

      if (!r->used || r->mip_level != mip_level ||
          r->array_layer != array_layer || r->tile_x != tile_x ||
          r->tile_y != tile_y)
         continue;
      if (memory != NULL)
         *memory = r->memory;
      if (memory_offset != NULL)
         *memory_offset = r->memory_offset;
      return true;
   }
   return false;
}

/* ---- 光线追踪一节（D12-ADV-RT） -------------------------------------------- */

/* 五项只记调用与参数：中立描述的几何数组不复制（记录描述的要点），驱动匹配
 * 标识交回逐字节递增的固定模式，取构建大小交回三项固定的非 0 取值。真实现把
 * 构建与拷贝录进 PanVK 的命令缓冲，假后端不改命令缓冲。 */
static struct d3d12_fake_backend_rt_call rt_calls[D3D12_FAKE_BACKEND_RT_CALLS];
static uint32_t rt_call_count;

static struct d3d12_fake_backend_rt_call *
fake_rt_record(const char *name)
{
   struct d3d12_fake_backend_rt_call *rec = NULL;

   if (rt_call_count < D3D12_FAKE_BACKEND_RT_CALLS) {
      rec = &rt_calls[rt_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   rt_call_count++;
   record(name);
   return rec;
}

/* 中立描述的要点记进一条记录（构建大小与构建两项共用）：描述的几个字段，加前
 * D3D12_FAKE_BACKEND_RT_GEOMETRIES 份几何的逐字段内容（有几何数组时）。 */
static void
fake_rt_record_desc(struct d3d12_fake_backend_rt_call *rec,
                    const struct d3d12_rt_build_desc *desc)
{
   rec->type = desc->type;
   rec->flags = desc->flags;
   rec->update = desc->update;
   rec->geometry_count = desc->geometry_count;
   rec->instance_count = desc->instance_count;
   rec->instance_address = desc->instance_address;
   rec->instance_array_of_pointers = desc->instance_array_of_pointers;
   rec->geometry_recorded = 0;
   if (desc->geometry_count == 0 || desc->geometries == NULL)
      return;
   for (uint32_t i = 0; i < desc->geometry_count; i++) {
      const struct d3d12_rt_geometry *g = &desc->geometries[i];
      struct d3d12_fake_backend_rt_geometry *out;

      if (i >= D3D12_FAKE_BACKEND_RT_GEOMETRIES)
         break;
      out = &rec->geometries[i];
      out->type = (unsigned)g->type;
      out->flags = g->flags;
      out->vertex_format = (unsigned)g->vertex_format;
      out->vertex_stride = g->vertex_stride;
      out->vertex_count = g->vertex_count;
      out->vertex_address = g->vertex_address;
      out->index_type = (unsigned)g->index_type;
      out->index_address = g->index_address;
      out->transform_address = g->transform_address;
      out->aabb_stride = g->aabb_stride;
      out->aabb_address = g->aabb_address;
      out->primitive_count = g->primitive_count;
      out->max_vertex = g->max_vertex;
      out->omm_linked = g->omm_linked;
      out->omm_array_address = g->omm_array_address;
      out->omm_index_address = g->omm_index_address;
      out->omm_index_stride = g->omm_index_stride;
      out->omm_index_type = (unsigned)g->omm_index_type;
      out->omm_base_location = g->omm_base_location;
      rec->geometry_recorded++;
   }
}

/* 一份位置按字段复制进镜像结构（记录用）。 */
static struct d3d12_fake_backend_rt_loc
fake_rt_record_loc(const struct d3d12_rt_build_loc *loc)
{
   return (struct d3d12_fake_backend_rt_loc){
      .buffer = loc->buffer,
      .offset = loc->offset,
      .size = loc->size,
   };
}

/* 一项构建后信息按字段复制进镜像结构（记录用）。 */
static struct d3d12_fake_backend_rt_postbuild
fake_rt_record_postbuild(const struct d3d12_rt_postbuild_info *pb)
{
   return (struct d3d12_fake_backend_rt_postbuild){
      .info_type = pb->info_type,
      .dest_buffer = pb->dest_buffer,
      .dest_offset = pb->dest_offset,
   };
}

/* 内联构建后信息按上限复制（构建与 OMM 数组构建两项）。 */
static void
fake_rt_record_postbuilds(struct d3d12_fake_backend_rt_call *rec,
                          uint32_t postbuild_count,
                          const struct d3d12_rt_postbuild_info *postbuilds)
{
   rec->postbuild_count = postbuild_count;
   for (uint32_t i = 0; i < postbuild_count; i++) {
      if (i >= D3D12_FAKE_BACKEND_RT_POSTBUILDS)
         break;
      rec->postbuilds[i] = fake_rt_record_postbuild(&postbuilds[i]);
   }
}

static HRESULT
fake_rt_build_sizes(struct d3d12_device *dev,
                    const struct d3d12_rt_build_desc *desc,
                    struct d3d12_rt_build_sizes *out_sizes)
{
   struct d3d12_fake_backend_rt_call *rec = fake_rt_record("rt:build_sizes");

   (void)dev;
   if (rec != NULL && desc != NULL)
      fake_rt_record_desc(rec, desc);
   if (out_sizes != NULL) {
      out_sizes->result_size = D3D12_FAKE_BACKEND_RT_RESULT_SIZE;
      out_sizes->build_scratch_size = D3D12_FAKE_BACKEND_RT_BUILD_SCRATCH_SIZE;
      out_sizes->update_scratch_size =
         D3D12_FAKE_BACKEND_RT_UPDATE_SCRATCH_SIZE;
   }
   if (rec != NULL) {
      rec->result_size = D3D12_FAKE_BACKEND_RT_RESULT_SIZE;
      rec->build_scratch_size = D3D12_FAKE_BACKEND_RT_BUILD_SCRATCH_SIZE;
      rec->update_scratch_size = D3D12_FAKE_BACKEND_RT_UPDATE_SCRATCH_SIZE;
      rec->hr = S_OK;
   }
   return S_OK;
}

static HRESULT
fake_cmd_rt_build(struct d3d12_device *dev, void *cmdbuf, uint32_t info_count,
                  const struct d3d12_rt_build_args *infos)
{
   (void)dev;

   /* 一次构建一批一至多项；项数与各项都记（上限之外的项只计数）。 */
   for (uint32_t i = 0; i < info_count; i++) {
      struct d3d12_fake_backend_rt_call *rec = fake_rt_record("cmd:rt_build");

      if (rec == NULL || infos == NULL || infos[i].desc == NULL)
         continue;
      rec->cmdbuf = cmdbuf;
      rec->info_count = info_count;
      rec->info_index = i;
      fake_rt_record_desc(rec, infos[i].desc);
      rec->dest = fake_rt_record_loc(&infos[i].dest);
      rec->scratch = fake_rt_record_loc(&infos[i].scratch);
      rec->src = fake_rt_record_loc(&infos[i].src);
      fake_rt_record_postbuilds(rec, infos[i].postbuild_count,
                                infos[i].postbuilds);
      rec->hr = S_OK;
   }
   return S_OK;
}

static HRESULT
fake_cmd_rt_copy(struct d3d12_device *dev, void *cmdbuf,
                 const struct d3d12_rt_copy_args *info)
{
   struct d3d12_fake_backend_rt_call *rec = fake_rt_record("cmd:rt_copy");

   (void)dev;
   if (rec != NULL && info != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->mode = info->mode;
      rec->src_as = fake_rt_record_loc(&info->src_as);
      rec->dst_as = fake_rt_record_loc(&info->dst_as);
      rec->src_address = info->src_address;
      rec->dst_address = info->dst_address;
      rec->hr = S_OK;
   }
   return S_OK;
}

static HRESULT
fake_cmd_rt_postbuild_info(struct d3d12_device *dev, void *cmdbuf,
                           const struct d3d12_rt_postbuild_args *info)
{
   struct d3d12_fake_backend_rt_call *rec =
      fake_rt_record("cmd:rt_postbuild_info");

   (void)dev;
   if (rec != NULL && info != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->info_type = info->info_type;
      rec->dest_buffer = info->dest_buffer;
      rec->dest_offset = info->dest_offset;
      rec->source_count = info->source_count;
      for (uint32_t i = 0; i < info->source_count; i++) {
         if (i >= D3D12_FAKE_BACKEND_RT_SOURCES)
            break;
         rec->sources[i] = fake_rt_record_loc(&info->sources[i]);
      }
      rec->hr = S_OK;
   }
   return S_OK;
}

static bool
fake_rt_driver_identifier(struct d3d12_device *dev,
                          unsigned char out[D3D12_RT_IDENTIFIER_BYTES])
{
   struct d3d12_fake_backend_rt_call *rec =
      fake_rt_record("rt:driver_identifier");

   (void)dev;
   if (out != NULL) {
      for (unsigned i = 0; i < D3D12_FAKE_BACKEND_RT_IDENTIFIER_BYTES; i++)
         out[i] = (unsigned char)(0x40u + i);
   }
   if (rec != NULL) {
      rec->identifier_ok = out != NULL;
      if (out != NULL) {
         for (unsigned i = 0; i < D3D12_FAKE_BACKEND_RT_IDENTIFIER_BYTES; i++)
            rec->identifier[i] = out[i];
      }
   }
   return out != NULL;
}

/* OMM 数组的两项：取大小交回一组与加速结构不同的固定值，构建记下描述要点与
 * 目标、草稿与内联构建后信息。 */
static HRESULT
fake_rt_omm_build_sizes(struct d3d12_device *dev,
                        const struct d3d12_rt_omm_build_desc *desc,
                        struct d3d12_rt_build_sizes *out_sizes)
{
   struct d3d12_fake_backend_rt_call *rec = fake_rt_record("rt:omm_build_sizes");

   (void)dev;
   if (rec != NULL && desc != NULL) {
      rec->type = (unsigned)D3D12_RT_STRUCTURE_OPACITY_MICROMAP_ARRAY;
      rec->omm_triangle_count = desc->triangle_count;
      rec->omm_input_buffer = desc->input_buffer;
      rec->omm_desc_address = desc->desc_address;
      rec->omm_desc_stride = desc->desc_stride;
   }
   if (out_sizes != NULL) {
      out_sizes->result_size = D3D12_FAKE_BACKEND_RT_OMM_RESULT_SIZE;
      out_sizes->build_scratch_size =
         D3D12_FAKE_BACKEND_RT_OMM_BUILD_SCRATCH_SIZE;
      out_sizes->update_scratch_size = 0;
   }
   if (rec != NULL) {
      rec->result_size = D3D12_FAKE_BACKEND_RT_OMM_RESULT_SIZE;
      rec->build_scratch_size = D3D12_FAKE_BACKEND_RT_OMM_BUILD_SCRATCH_SIZE;
      rec->update_scratch_size = 0;
      rec->hr = S_OK;
   }
   return S_OK;
}

static HRESULT
fake_cmd_rt_omm_build(struct d3d12_device *dev, void *cmdbuf,
                      const struct d3d12_rt_omm_build_args *info)
{
   struct d3d12_fake_backend_rt_call *rec = fake_rt_record("cmd:rt_omm_build");

   (void)dev;
   if (rec != NULL && info != NULL && info->desc != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->type = (unsigned)D3D12_RT_STRUCTURE_OPACITY_MICROMAP_ARRAY;
      rec->omm_triangle_count = info->desc->triangle_count;
      rec->omm_input_buffer = info->desc->input_buffer;
      rec->omm_desc_address = info->desc->desc_address;
      rec->omm_desc_stride = info->desc->desc_stride;
      rec->dest = fake_rt_record_loc(&info->dest);
      rec->scratch = fake_rt_record_loc(&info->scratch);
      fake_rt_record_postbuilds(rec, info->postbuild_count,
                                info->postbuilds);
      rec->hr = S_OK;
   }
   return S_OK;
}

static bool
fake_rt_omm_driver_identifier(struct d3d12_device *dev,
                              unsigned char out[D3D12_RT_IDENTIFIER_BYTES])
{
   struct d3d12_fake_backend_rt_call *rec =
      fake_rt_record("rt:omm_driver_identifier");

   (void)dev;
   if (out != NULL) {
      /* 前 16 字节与加速结构的标识相同（同一个 driverUUID），后 16 字节换成另一组
       * 固定模式（OMM 格式的兼容 UUID）。 */
      for (unsigned i = 0; i < D3D12_FAKE_BACKEND_RT_OMM_IDENTIFIER_BYTES; i++)
         out[i] = (unsigned char)(i < 16 ? 0x40u + i : 0x80u + i);
   }
   if (rec != NULL) {
      rec->identifier_ok = out != NULL;
      if (out != NULL) {
         for (unsigned i = 0; i < D3D12_FAKE_BACKEND_RT_OMM_IDENTIFIER_BYTES; i++)
            rec->identifier[i] = out[i];
      }
   }
   return out != NULL;
}

int
d3d12_fake_backend_rt_call_count(void)
{
   return (int)rt_call_count;
}

const struct d3d12_fake_backend_rt_call *
d3d12_fake_backend_rt_call(int i)
{
   if (i < 0 || (uint32_t)i >= rt_call_count)
      return NULL;
   return &rt_calls[i];
}

/* ---- 光追管线一节 ---------------------------------------------------------- */

/* 四次调用的记录。与光线追踪一节一样，记录之外只做一件真实的后端会做的事：建一项交
 * 出一个两两不同的管线句柄、取组句柄一项按 32 字节一组写进 data、取栈大小一项交回
 * 配置的字节数。 */
static struct d3d12_fake_backend_rt_pipeline_call
   rt_pipeline_calls[D3D12_FAKE_BACKEND_RT_PIPELINE_CALLS];
static uint32_t rt_pipeline_call_count;
static long rt_pipeline_create_hr = S_OK;
static long rt_pipeline_handles_hr = S_OK;
static uint64_t rt_pipeline_stack_size =
   D3D12_FAKE_BACKEND_RT_PIPELINE_STACK_SIZE;

/* 交回的管线句柄：一批哑对象，按建立的次序各给一个。句柄两两不同、都不为空，用例据
 * 此核对标识与管线一一对应；超过一批时从头再给（用例重置后再建）。 */
static struct {
   unsigned char padding;
} rt_pipeline_objects[D3D12_FAKE_BACKEND_RT_PIPELINE_LIBRARIES * 2];
static uint32_t rt_pipeline_next_object;

static struct d3d12_fake_backend_rt_pipeline_call *
fake_rt_pipeline_record(const char *name)
{
   struct d3d12_fake_backend_rt_pipeline_call *rec = NULL;

   if (rt_pipeline_call_count < D3D12_FAKE_BACKEND_RT_PIPELINE_CALLS) {
      rec = &rt_pipeline_calls[rt_pipeline_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   rt_pipeline_call_count++;
   record(name);
   return rec;
}

static HRESULT
fake_rt_pipeline_create(struct d3d12_device *dev,
                        const struct d3d12_rt_pipeline_desc *desc,
                        void **out_pipeline)
{
   struct d3d12_fake_backend_rt_pipeline_call *rec =
      fake_rt_pipeline_record("rt:rt_pipeline_create");

   (void)dev;
   if (rec != NULL && desc != NULL) {
      rec->stage_count = desc->stage_count;
      for (uint32_t i = 0; i < desc->stage_count; i++) {
         if (i >= D3D12_FAKE_BACKEND_RT_PIPELINE_STAGES)
            break;
         rec->stages[i] = (struct d3d12_fake_backend_rt_pipeline_stage){
            .stage = desc->stages[i].stage,
            .spirv = desc->stages[i].spirv,
            .spirv_size = desc->stages[i].spirv_size,
            .entry_point = desc->stages[i].entry_point,
         };
      }

      rec->group_count = desc->group_count;
      for (uint32_t i = 0; i < desc->group_count; i++) {
         if (i >= D3D12_FAKE_BACKEND_RT_PIPELINE_GROUPS)
            break;
         rec->groups[i] = (struct d3d12_fake_backend_rt_pipeline_group){
            .type = desc->groups[i].type,
            .general = desc->groups[i].general,
            .closest_hit = desc->groups[i].closest_hit,
            .any_hit = desc->groups[i].any_hit,
            .intersection = desc->groups[i].intersection,
         };
      }

      rec->max_recursion_depth = desc->max_recursion_depth;
      rec->is_library = desc->is_library;
      rec->library_count = desc->library_count;
      for (uint32_t i = 0; i < desc->library_count; i++) {
         if (i >= D3D12_FAKE_BACKEND_RT_PIPELINE_LIBRARIES)
            break;
         rec->libraries[i] = desc->libraries[i];
      }

      for (unsigned i = 0; i < D3D12_FAKE_BACKEND_RT_PIPELINE_SETS; i++)
         rec->set_layouts[i] = desc->set_layouts[i];

      rec->push_constant_size = desc->push_constant_size;
      rec->max_payload_size = desc->max_payload_size;
      rec->max_hit_attribute_size = desc->max_hit_attribute_size;
      rec->create_flags = desc->create_flags;
   }

   /* 注入的失败按真实后端的做法不交管线。 */
   if (rt_pipeline_create_hr != S_OK) {
      if (out_pipeline != NULL)
         *out_pipeline = NULL;
      if (rec != NULL)
         rec->hr = rt_pipeline_create_hr;
      return rt_pipeline_create_hr;
   }

   if (out_pipeline != NULL) {
      *out_pipeline = (void *)&rt_pipeline_objects[rt_pipeline_next_object++ %
                                                   ARRAY_SIZE(rt_pipeline_objects)];
      if (rec != NULL)
         rec->pipeline = *out_pipeline;
   }

   if (rec != NULL)
      rec->hr = S_OK;

   return S_OK;
}

static HRESULT
fake_rt_pipeline_group_handles(struct d3d12_device *dev, void *pipeline,
                               uint32_t first_group, uint32_t group_count,
                               void *data, uint32_t data_size)
{
   struct d3d12_fake_backend_rt_pipeline_call *rec =
      fake_rt_pipeline_record("rt:rt_pipeline_group_handles");

   (void)dev;
   if (rec != NULL) {
      rec->pipeline = pipeline;
      rec->first_group = first_group;
      rec->handle_groups = group_count;
      rec->data_size = data_size;
   }

   /* 注入的失败按真实后端的做法不写 data。 */
   if (rt_pipeline_handles_hr != S_OK) {
      if (rec != NULL)
         rec->hr = rt_pipeline_handles_hr;
      return rt_pipeline_handles_hr;
   }

   if (data != NULL) {
      unsigned char *bytes = data;
      const uint32_t groups =
         MIN2(group_count, data_size / D3D12_FAKE_BACKEND_RT_IDENTIFIER_BYTES);

      for (uint32_t g = 0; g < groups; g++) {
         for (unsigned i = 0; i < D3D12_FAKE_BACKEND_RT_IDENTIFIER_BYTES; i++)
            bytes[g * D3D12_FAKE_BACKEND_RT_IDENTIFIER_BYTES + i] =
               (unsigned char)(0x20u + first_group + g + i);

         if (rec != NULL && g < D3D12_FAKE_BACKEND_RT_PIPELINE_HANDLE_GROUPS) {
            for (unsigned i = 0;
                 i < D3D12_FAKE_BACKEND_RT_IDENTIFIER_BYTES; i++)
               rec->handles[g][i] = bytes[g * D3D12_FAKE_BACKEND_RT_IDENTIFIER_BYTES +
                                          i];
         }
      }
   }

   if (rec != NULL)
      rec->hr = S_OK;

   return S_OK;
}

static uint64_t
fake_rt_pipeline_group_stack_size(struct d3d12_device *dev, void *pipeline,
                                  uint32_t group, unsigned group_shader)
{
   struct d3d12_fake_backend_rt_pipeline_call *rec =
      fake_rt_pipeline_record("rt:rt_pipeline_group_stack_size");

   (void)dev;
   if (rec != NULL) {
      rec->pipeline = pipeline;
      rec->group = group;
      rec->group_shader = group_shader;
      rec->stack_size = rt_pipeline_stack_size;
      rec->hr = S_OK;
   }

   return rt_pipeline_stack_size;
}

static void
fake_rt_pipeline_destroy(struct d3d12_device *dev, void *pipeline)
{
   struct d3d12_fake_backend_rt_pipeline_call *rec =
      fake_rt_pipeline_record("rt:rt_pipeline_destroy");

   (void)dev;
   if (rec != NULL) {
      rec->pipeline = pipeline;
      rec->hr = S_OK;
   }
}

/* 命令三项：只记参数并核对非空。真的后端在录制时把管线、栈大小与四块表交给 PanVK
 * 的命令缓冲，PC 上无法创建命令缓冲，判据是记录下来的参数。 */
static HRESULT
fake_cmd_bind_rt_pipeline(struct d3d12_device *dev, void *cmdbuf,
                          void *pipeline)
{
   struct d3d12_fake_backend_rt_pipeline_call *rec =
      fake_rt_pipeline_record("rt:cmd_bind_rt_pipeline");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->pipeline = pipeline;
      rec->hr = S_OK;
   }
   if (cmdbuf == NULL || pipeline == NULL)
      return E_FAIL;
   return S_OK;
}

static HRESULT
fake_cmd_set_rt_stack_size(struct d3d12_device *dev, void *cmdbuf,
                           uint32_t stack_size)
{
   struct d3d12_fake_backend_rt_pipeline_call *rec =
      fake_rt_pipeline_record("rt:cmd_set_rt_stack_size");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->stack_size_bytes = stack_size;
      rec->hr = S_OK;
   }
   if (cmdbuf == NULL)
      return E_FAIL;
   return S_OK;
}

static HRESULT
fake_cmd_trace_rays(struct d3d12_device *dev, void *cmdbuf,
                    const struct d3d12_rt_trace_rays *desc)
{
   struct d3d12_fake_backend_rt_pipeline_call *rec =
      fake_rt_pipeline_record("rt:cmd_trace_rays");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      if (desc != NULL) {
         const struct d3d12_rt_region *const in[D3D12_FAKE_BACKEND_RT_PIPELINE_REGIONS] = {
            &desc->raygen, &desc->miss, &desc->hit, &desc->callable,
         };

         for (unsigned i = 0; i < D3D12_FAKE_BACKEND_RT_PIPELINE_REGIONS; i++) {
            rec->regions[i] = (struct d3d12_fake_backend_rt_region){
               .address = in[i]->address,
               .size = in[i]->size,
               .stride = in[i]->stride,
            };
         }

         rec->width = desc->width;
         rec->height = desc->height;
         rec->depth = desc->depth;
      }
      rec->hr = S_OK;
   }
   if (cmdbuf == NULL || desc == NULL)
      return E_FAIL;
   return S_OK;
}

static HRESULT
fake_cmd_trace_rays_indirect2(struct d3d12_device *dev, void *cmdbuf,
                             void *buffer, uint64_t offset)
{
   struct d3d12_fake_backend_rt_pipeline_call *rec =
      fake_rt_pipeline_record("rt:cmd_trace_rays_indirect2");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->indirect_buffer = buffer;
      rec->indirect_offset = offset;
      rec->hr = S_OK;
   }
   if (cmdbuf == NULL || buffer == NULL)
      return E_FAIL;
   return S_OK;
}

int
d3d12_fake_backend_rt_pipeline_call_count(void)
{
   return (int)rt_pipeline_call_count;
}

const struct d3d12_fake_backend_rt_pipeline_call *
d3d12_fake_backend_rt_pipeline_call(int i)
{
   if (i < 0 || (uint32_t)i >= rt_pipeline_call_count)
      return NULL;
   return &rt_pipeline_calls[i];
}

void
d3d12_fake_backend_set_rt_pipeline_create_hr(long hr)
{
   rt_pipeline_create_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_set_rt_pipeline_handles_hr(long hr)
{
   rt_pipeline_handles_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_set_rt_pipeline_stack_size(uint64_t bytes)
{
   rt_pipeline_stack_size = bytes;
}

static const struct d3d12_device_backend fake_backend = {
   .kmod_device_create = fake_kmod_device_create,
   .kmod_device_destroy = fake_kmod_device_destroy,
   .instance_create = fake_instance_create,
   .instance_destroy = fake_instance_destroy,
   .physical_device_create = fake_physical_device_create,
   .physical_device_destroy = fake_physical_device_destroy,
   .logical_device_create = fake_logical_device_create,
   .logical_device_destroy = fake_logical_device_destroy,
   .zero_vertex_buffer_create = fake_zero_vertex_buffer_create,
   .address_reserve = fake_address_reserve,
   .address_range = fake_address_range,
   .gpu_info = fake_gpu_info,
   .memory_import = fake_memory_import,
   .memory_import_at = fake_memory_import_at,
   .memory_free = fake_memory_free,
   .memory_map = fake_memory_map,
   .memory_unmap = fake_memory_unmap,
   .buffer_create = fake_buffer_create,
   .buffer_destroy = fake_buffer_destroy,
   .memory_offer = fake_memory_offer,
   .memory_reclaim = fake_memory_reclaim,
   .memory_open = fake_memory_open,
   .memory_set_log_owner = fake_memory_set_log_owner,
   .binding_layouts_create = fake_binding_layouts_create,
   .binding_layouts_destroy = fake_binding_layouts_destroy,
   .shader_compile = fake_shader_compile,
   .shader_destroy = fake_shader_destroy,
   .gfx_shader_compile = fake_gfx_shader_compile,
   .gfx_shader_destroy = fake_gfx_shader_destroy,
   .pipeline_describe = fake_pipeline_describe,
   .queue_create = fake_queue_create,
   .queue_destroy = fake_queue_destroy,
   .queue_submit = fake_queue_submit,
   .queue_submit_markers = fake_queue_submit_markers,
   .timestamp_info = fake_timestamp_info,
   .device_lost = fake_device_lost,
   .heap_set_create = fake_heap_set_create,
   .heap_set_destroy = fake_heap_set_destroy,
   .cmd_bind_heap_sets = fake_cmd_bind_heap_sets,
   .cmd_push_root = fake_cmd_push_root,
   .cmd_pool_create = fake_cmd_pool_create,
   .cmd_pool_reset = fake_cmd_pool_reset,
   .cmd_pool_destroy = fake_cmd_pool_destroy,
   .cmdbuf_acquire = fake_cmdbuf_acquire,
   .cmdbuf_end = fake_cmdbuf_end,
   .cmd_barrier = fake_cmd_barrier,
   .cmd_copy_buffer = fake_cmd_copy_buffer,
   .cmd_update_buffer = fake_cmd_update_buffer,
   .cmd_fill_buffer = fake_cmd_fill_buffer,
   .query_pool_create = fake_query_pool_create,
   .query_pool_destroy = fake_query_pool_destroy,
   .query_pool_reset = fake_query_pool_reset,
   .cmd_write_timestamp = fake_cmd_write_timestamp,
   .cmd_begin_query = fake_cmd_begin_query,
   .cmd_end_query = fake_cmd_end_query,
   .cmd_copy_query_results = fake_cmd_copy_query_results,
   .cmd_bind_compute_shader = fake_cmd_bind_compute_shader,
   .cmd_dispatch = fake_cmd_dispatch,
   .cmd_dispatch_indirect = fake_cmd_dispatch_indirect,
   .cmd_dispatch_indirect_state = fake_cmd_dispatch_indirect_state,
   .cmd_set_predicate = fake_cmd_set_predicate,
   .cmd_set_forced_sample_count = fake_cmd_set_forced_sample_count,
   .cmd_bind_xfb_buffers = fake_cmd_bind_xfb_buffers,
   .cmd_begin_xfb = fake_cmd_begin_xfb,
   .cmd_end_xfb = fake_cmd_end_xfb,
   .image_query = fake_image_query,
   .image_explicit_usable = fake_image_explicit_usable,
   .image_create = fake_image_create,
   .image_destroy = fake_image_destroy,
   .image_subresource = fake_image_subresource,
   .format_features = fake_format_features,
   .gfx_caps = fake_gfx_caps,
   .shader_caps = fake_shader_caps,
   .adapter_hw = fake_adapter_hw,
   .image_view_create = fake_image_view_create,
   .image_view_destroy = fake_image_view_destroy,
   .cmd_begin_rendering = fake_cmd_begin_rendering,
   .cmd_end_rendering = fake_cmd_end_rendering,
   .cmd_clear_attachments = fake_cmd_clear_attachments,
   .cmd_clear_color_image = fake_cmd_clear_color_image,
   .cmd_copy_image_to_buffer = fake_cmd_copy_image_to_buffer,
   .cmd_copy_buffer_to_image = fake_cmd_copy_buffer_to_image,
   .cmd_copy_image = fake_cmd_copy_image,
   .cmd_bind_vertex_buffers = fake_cmd_bind_vertex_buffers,
   .cmd_bind_index_buffer = fake_cmd_bind_index_buffer,
   .cmd_set_topology = fake_cmd_set_topology,
   .cmd_set_patch_control_points = fake_cmd_set_patch_control_points,
   .cmd_set_viewports = fake_cmd_set_viewports,
   .cmd_set_scissors = fake_cmd_set_scissors,
   .cmd_set_blend_constants = fake_cmd_set_blend_constants,
   .cmd_set_depth_bounds = fake_cmd_set_depth_bounds,
   .cmd_set_stencil_reference = fake_cmd_set_stencil_reference,
   .cmd_set_depth_bias = fake_cmd_set_depth_bias,
   .cmd_set_depth_stencil_write = fake_cmd_set_depth_stencil_write,
   .cmd_draw = fake_cmd_draw,
   .cmd_draw_indexed = fake_cmd_draw_indexed,
   .cmd_draw_mesh = fake_cmd_draw_mesh,
   .cmd_draw_mesh_indirect = fake_cmd_draw_mesh_indirect,
   .cmd_draw_mesh_indirect_count = fake_cmd_draw_mesh_indirect_count,
   .cmd_bind_gfx_shaders = fake_cmd_bind_gfx_shaders,
   .cmd_set_gfx_state = fake_cmd_set_gfx_state,
   .cmd_resolve_image = fake_cmd_resolve_image,
   .cmd_draw_indirect = fake_cmd_draw_indirect,
   .cmd_draw_indirect_state = fake_cmd_draw_indirect_state,
   .cmd_draw_mesh_indirect_state = fake_cmd_draw_mesh_indirect_state,
   .cmd_set_vertex_attribute_formats = fake_cmd_set_vertex_attribute_formats,
   .queue_present_handles = fake_queue_present_handles,
   .present_blt_register = fake_present_blt_register,
   .queue_point_done = fake_queue_point_done,
   .queue_gpu_wait_queue = fake_queue_gpu_wait_queue,
   .cmd_blit_image = fake_cmd_blit_image,
   .display_adapter = fake_display_adapter,
   .video = &fake_video_backend,
   .sparse_buffer_create = fake_sparse_buffer_create,
   .sparse_buffer_destroy = fake_sparse_buffer_destroy,
   .sparse_image_create = fake_sparse_image_create,
   .sparse_image_destroy = fake_sparse_image_destroy,
   .sparse_image_layout = fake_sparse_image_layout,
   .sparse_format_props = fake_sparse_format_props,
   .sparse_features = fake_sparse_features,
   .sparse_bind = fake_sparse_bind,
   .sparse_bind_repeat = fake_sparse_bind_repeat,
   .rt_build_sizes = fake_rt_build_sizes,
   .cmd_rt_build = fake_cmd_rt_build,
   .cmd_rt_copy = fake_cmd_rt_copy,
   .cmd_rt_postbuild_info = fake_cmd_rt_postbuild_info,
   .rt_driver_identifier = fake_rt_driver_identifier,
   .rt_omm_build_sizes = fake_rt_omm_build_sizes,
   .cmd_rt_omm_build = fake_cmd_rt_omm_build,
   .rt_omm_driver_identifier = fake_rt_omm_driver_identifier,
   .rt_pipeline_create = fake_rt_pipeline_create,
   .rt_pipeline_group_handles = fake_rt_pipeline_group_handles,
   .rt_pipeline_group_stack_size = fake_rt_pipeline_group_stack_size,
   .rt_pipeline_destroy = fake_rt_pipeline_destroy,
   .cmd_bind_rt_pipeline = fake_cmd_bind_rt_pipeline,
   .cmd_set_rt_stack_size = fake_cmd_set_rt_stack_size,
   .cmd_trace_rays = fake_cmd_trace_rays,
   .cmd_trace_rays_indirect2 = fake_cmd_trace_rays_indirect2,
   .cmd_trace_rays_indirect_state = fake_cmd_trace_rays_indirect_state,
};

void
d3d12_fake_backend_clear_steps(void)
{
   step_count = 0;
   cmd_call_count = 0;
   cmd_last_forced_sample_count = 0;
   draw_call_count = 0;
}

void
d3d12_fake_backend_reset(void)
{
   step_count = 0;
   reserve_count = 0;
   memory_call_count = 0;
   owner_call_count = 0;
   call_seq = 0;
   shader_call_count = 0;
   gfx_shader_call_count = 0;
   comment_call_count = 0;
   comment_stage_config_count = 0;
   queue_call_count = 0;
   next_queue_point = 0;
   fail_step = -1;
   fail_hr = S_OK;
   zero_vb_address = 0;
   fail_memory_import_hr = S_OK;
   fail_memory_import_at_hr = S_OK;
   fail_memory_map_hr = S_OK;
   fail_memory_open_hr = S_OK;
   import_owned = true;
   writable_map_on = 0;
   writable_map_fill = 0;
   fail_buffer_create_hr = S_OK;
   fail_memory_reclaim_at = -1;
   memory_reclaim_calls = 0;
   fail_shader_compile_hr = S_OK;
   shader_compile_hook = NULL;
   shader_compile_hook_arg = NULL;
   shader_workgroup[0] = D3D12_FAKE_BACKEND_WORKGROUP_X;
   shader_workgroup[1] = D3D12_FAKE_BACKEND_WORKGROUP_Y;
   shader_workgroup[2] = D3D12_FAKE_BACKEND_WORKGROUP_Z;
   shader_shared_size = D3D12_FAKE_BACKEND_SHARED_SIZE;
   fail_gfx_shader_compile_hr = S_OK;
   gfx_vertex_binary_size = D3D12_FAKE_BACKEND_GFX_VERTEX_BINARY_SIZE;
   gfx_fragment_binary_size = D3D12_FAKE_BACKEND_GFX_FRAGMENT_BINARY_SIZE;
   gfx_vertex_shared_size = D3D12_FAKE_BACKEND_GFX_VERTEX_SHARED_SIZE;
   gfx_fragment_shared_size = D3D12_FAKE_BACKEND_GFX_FRAGMENT_SHARED_SIZE;
   gfx_vertex_writes_point_size = false;
   gfx_fragment_writes_depth = false;
   gfx_fragment_writes_stencil = false;
   gfx_fragment_writes_coverage = false;
   gfx_fragment_sample_shading = false;
   gfx_fragment_early_fragment_tests = false;
   gfx_vertex_writes_memory = false;
   gfx_vertex_software_variant = false;
   gfx_vertex_stores_and_atomics = true;
   gfx_fragment_writes_memory = false;
   fail_queue_create_hr = S_OK;
   fail_queue_submit_hr = S_OK;
   fail_queue_destroy_hr = S_OK;
   last_queue_destroy_skip_wait = false;
   timestamp_call_count = 0;
   fail_timestamp_info = false;
   fake_device_lost_state = false;
   bind_call_count = 0;
   heap_set_create_calls = 0;
   fail_heap_set_create_nth = 0;
   fail_heap_set_create_hr = S_OK;
   cmd_call_count = 0;
   cmd_last_forced_sample_count = 0;
   fail_cmd_pool_create_hr = S_OK;
   fail_cmdbuf_acquire_hr = S_OK;
   fail_cmd_barrier_hr = S_OK;
   fail_query_pool_create_hr = S_OK;
   fail_query_pool_reset_hr = S_OK;
   fail_cmd_begin_query_hr = S_OK;
   fail_cmd_end_query_hr = S_OK;
   fail_cmd_set_predicate_hr = S_OK;
   fail_cmd_bind_xfb_buffers_hr = S_OK;
   fail_cmd_begin_xfb_hr = S_OK;
   fail_cmd_end_xfb_hr = S_OK;
   worker_queue_point = 0;
   worker_submit_calls = 0;
   worker_wait_calls = 0;
   fail_worker_submit_nth = 0;
   fail_worker_submit_hr = S_OK;
   fail_worker_wait_nth = 0;
   fail_worker_wait_hr = S_OK;
   fake_v121_counts_entries = 0;
   fake_v121_counts_calls = 0;
   fail_v121_counts_hr = S_OK;
   fake_video_backend.v121_counts = fake_video_v121_counts;
   fail_video_gpu_wait_queue_hr = S_OK;
   image_call_count = 0;
   image_query_size = D3D12_FAKE_BACKEND_IMAGE_SIZE;
   image_query_alignment = D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT;
   image_query_layout = D3D12_FAKE_BACKEND_IMAGE_LAYOUT;
   image_query_plane_count = D3D12_FAKE_BACKEND_IMAGE_PLANES;
   image_query_modifier = D3D12_FAKE_BACKEND_IMAGE_MODIFIER;
   image_query_modifier_auto = true;
   image_query_layout_match = D3D12_FAKE_BACKEND_IMAGE_LAYOUT_MATCH;
   fail_image_create_hr = S_OK;
   fail_image_query_mask = 0;
   fail_image_query_hr = S_OK;
   explicit_call_count = 0;
   explicit_usable_forced = -1;
   explicit_usable_forced_reason = NULL;
   format_call_count = 0;
   format_optimal = D3D12_FAKE_BACKEND_FORMAT_OPTIMAL;
   format_linear = D3D12_FAKE_BACKEND_FORMAT_LINEAR;
   format_buffer = D3D12_FAKE_BACKEND_FORMAT_BUFFER;
   format_samples = D3D12_FAKE_BACKEND_FORMAT_SAMPLES;
   format_fn = NULL;
   format_fail_skip = 0;
   format_fail_left = 0;
   gfx_caps_value_set = false;
   gfx_caps_no_geometry = false;
   shader_caps_value_set = false;
   fail_shader_caps = false;
   adapter_hw_value_set = false;
   view_call_count = 0;
   fail_image_view_create_hr = S_OK;
   draw_call_count = 0;
   fail_cmd_begin_rendering_hr = S_OK;
   fail_cmd_set_patch_control_points_hr = S_OK;
   fail_cmd_copy_image_to_buffer_hr = S_OK;
   fail_cmd_copy_buffer_to_image_hr = S_OK;
   fail_cmd_copy_image_hr = S_OK;
   fail_cmd_resolve_image_hr = S_OK;
   fail_cmd_draw_indirect_state_hr = S_OK;
   fail_cmd_draw_mesh_indirect_state_hr = S_OK;
   fail_cmd_bind_gfx_shaders_hr = S_OK;
   fail_cmd_bind_gfx_shaders_after = 0;
   fail_cmd_dispatch_indirect_state_hr = S_OK;
   fail_cmd_trace_rays_indirect_state_hr = S_OK;
   fail_cmd_set_vertex_attribute_formats_hr = S_OK;
   fail_zero_vertex_buffer_create_hr = S_OK;
   present_call_count = 0;
   present_rt_context = D3D12_FAKE_BACKEND_PRESENT_RT_CONTEXT;
   present_hw_queue = D3D12_FAKE_BACKEND_PRESENT_HW_QUEUE;
   present_has_hw_queue = true;
   fail_present_handles = false;
   present_blt_register_calls = 0;
   fail_present_blt_register_hr = S_OK;
   fail_present_blt_register_nt = 0;
   completed_queue_point = UINT64_MAX;
   queue_point_done_hr = S_OK;
   queue_point_done_calls = 0;
   queue_point_pending_queries = 0;
   queue_point_last_queue = NULL;
   queue_point_last_point = 0;
   gpu_wait_call_count = 0;
   memset(gpu_wait_calls, 0, sizeof(gpu_wait_calls));
   fail_gpu_wait_hr = S_OK;
   distinct_queues = false;
   distinct_queue_next = 0;
   memset(fake_queue_gone, 0, sizeof(fake_queue_gone));
   gone_point_done_calls = 0;
   blit_call_count = 0;
   fail_blit_image_hr = S_OK;
   video_call_count = 0;
   fail_video_map32_nth = 0;
   fail_video_map32_hr = S_OK;
   video_map32_calls = 0;
   video_map32_successes = 0;
   video_map32_va = 0;
   group_call_count = 0;
   memset(&group_stats, 0, sizeof(group_stats));
   memset(fake_groups, 0, sizeof(fake_groups));
   fail_group_step = 0;
   fail_group_hr = S_OK;
   fail_group_cpu_wait_hr = S_OK;
   AcquireSRWLockExclusive(&video_op_lock);
   video_op_count = 0;
   memset(video_ops, 0, sizeof(video_ops));
   video_job_fence = D3D12_FAKE_BACKEND_VIDEO_JOB_FENCE;
   video_submit_table_bytes = 0;
   video_submit_format = 0;
   memset(video_group_fence_value, 0, sizeof(video_group_fence_value));
   memset(video_job_fence_value, 0, sizeof(video_job_fence_value));
   fake_video_changed_locked();
   ReleaseSRWLockExclusive(&video_op_lock);
   /* step_built 不清：用例常在建立与销毁之间调本函数清记录，清掉它会让销毁那五条
    * 逆操作不再减未释放计数。五步运行完之后标志自然回到假。 */

    sparse_call_count = 0;
    memset(sparse_objects, 0, sizeof(sparse_objects));
    memset(sparse_calls, 0, sizeof(sparse_calls));
    sparse_base = 0x50000000u;
    sparse_bind_calls = 0;
    fail_sparse_bind_nth = 0;
    fail_sparse_bind_hr = 0;
    fail_sparse_bind_queued = 0;
    d3d12_fake_backend_set_sparse_layout(NULL);
    d3d12_fake_backend_set_sparse_format_props(true, 128, 128);
    d3d12_fake_backend_set_sparse_features(NULL);
   rt_call_count = 0;
   memset(rt_calls, 0, sizeof(rt_calls));
   rt_pipeline_call_count = 0;
   memset(rt_pipeline_calls, 0, sizeof(rt_pipeline_calls));
   rt_pipeline_next_object = 0;
   d3d12_fake_backend_set_rt_pipeline_create_hr(S_OK);
   d3d12_fake_backend_set_rt_pipeline_handles_hr(S_OK);
   d3d12_fake_backend_set_rt_pipeline_stack_size(
      D3D12_FAKE_BACKEND_RT_PIPELINE_STACK_SIZE);
}

void
d3d12_fake_backend_install(void)
{
   d3d12_fake_backend_reset();
   d3d12_device_set_backend_for_test(&fake_backend);
}

void
d3d12_fake_backend_fail_step(int step, long hr)
{
   fail_step = step >= 0 && step < D3D12_FAKE_STEP_COUNT ? step : -1;
   fail_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_memory_import(long hr)
{
   fail_memory_import_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_memory_import_at(long hr)
{
   fail_memory_import_at_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_memory_map(long hr)
{
   fail_memory_map_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_memory_open(long hr)
{
   fail_memory_open_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_set_import_owned(bool owned)
{
   import_owned = owned;
}

void
d3d12_fake_backend_set_writable_mapping(int on)
{
   writable_map_on = on ? 1 : 0;
}

void
d3d12_fake_backend_set_map_fill(unsigned char byte)
{
   writable_map_fill = byte;
}

void
d3d12_fake_backend_fail_memory_reclaim_at(int call_index)
{
   fail_memory_reclaim_at = call_index;
   memory_reclaim_calls = 0;
}

void
d3d12_fake_backend_fail_buffer_create(long hr)
{
   fail_buffer_create_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_shader_compile(long hr)
{
   fail_shader_compile_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_set_shader_compile_hook(void (*hook)(void *arg), void *arg)
{
   shader_compile_hook = hook;
   shader_compile_hook_arg = arg;
}

void
d3d12_fake_backend_set_shader_compile_result(uint32_t workgroup_x,
                                             uint32_t workgroup_y,
                                             uint32_t workgroup_z,
                                             uint32_t shared_size)
{
   shader_workgroup[0] = workgroup_x;
   shader_workgroup[1] = workgroup_y;
   shader_workgroup[2] = workgroup_z;
   shader_shared_size = shared_size;
}

void
d3d12_fake_backend_fail_queue_create(long hr)
{
   fail_queue_create_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_gfx_shader_compile(long hr)
{
   fail_gfx_shader_compile_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_set_gfx_shader_compile_result(uint32_t vertex_binary_size,
                                                 uint32_t fragment_binary_size,
                                                 uint32_t vertex_shared_size,
                                                 uint32_t fragment_shared_size,
                                                 bool vertex_writes_point_size)
{
   gfx_vertex_binary_size = vertex_binary_size;
   gfx_fragment_binary_size = fragment_binary_size;
   gfx_vertex_shared_size = vertex_shared_size;
   gfx_fragment_shared_size = fragment_shared_size;
   gfx_vertex_writes_point_size = vertex_writes_point_size;
}

void
d3d12_fake_backend_set_gfx_fragment_summary(bool writes_depth,
                                           bool writes_stencil,
                                           bool writes_coverage,
                                           bool sample_shading,
                                           bool early_fragment_tests)
{
   gfx_fragment_writes_depth = writes_depth;
   gfx_fragment_writes_stencil = writes_stencil;
   gfx_fragment_writes_coverage = writes_coverage;
   gfx_fragment_sample_shading = sample_shading;
   gfx_fragment_early_fragment_tests = early_fragment_tests;
}

void
d3d12_fake_backend_set_gfx_vertex_summary(bool writes_memory,
                                          bool software_variant,
                                          bool stores_and_atomics,
                                          bool fragment_writes_memory)
{
   gfx_vertex_writes_memory = writes_memory;
   gfx_vertex_software_variant = software_variant;
   gfx_vertex_stores_and_atomics = stores_and_atomics;
   gfx_fragment_writes_memory = fragment_writes_memory;
}

void
d3d12_fake_backend_fail_queue_submit(long hr)
{
   fail_queue_submit_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_set_queue_destroy_hr(long hr)
{
   simple_mtx_lock(&queue_lock);
   fail_queue_destroy_hr = (HRESULT)hr;
   simple_mtx_unlock(&queue_lock);
}

bool
d3d12_fake_backend_last_queue_destroy_skip_wait(void)
{
   bool skip_wait;

   simple_mtx_lock(&queue_lock);
   skip_wait = last_queue_destroy_skip_wait;
   simple_mtx_unlock(&queue_lock);
   return skip_wait;
}

void
d3d12_fake_backend_set_device_lost(bool lost)
{
   simple_mtx_lock(&queue_lock);
   fake_device_lost_state = lost;
   simple_mtx_unlock(&queue_lock);
}

void
d3d12_fake_backend_fail_timestamp_info(bool fail)
{
   fail_timestamp_info = fail;
}

void
d3d12_fake_backend_fail_heap_set_create(int nth, long hr)
{
   fail_heap_set_create_nth = nth;
   fail_heap_set_create_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_pool_create(long hr)
{
   fail_cmd_pool_create_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmdbuf_acquire(long hr)
{
   fail_cmdbuf_acquire_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_barrier(long hr)
{
   fail_cmd_barrier_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_query_pool_create(long hr)
{
   fail_query_pool_create_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_query_pool_reset(long hr)
{
   fail_query_pool_reset_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_begin_query(long hr)
{
   fail_cmd_begin_query_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_end_query(long hr)
{
   fail_cmd_end_query_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_set_predicate(long hr)
{
   fail_cmd_set_predicate_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_bind_xfb_buffers(long hr)
{
   fail_cmd_bind_xfb_buffers_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_begin_xfb(long hr)
{
   fail_cmd_begin_xfb_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_end_xfb(long hr)
{
   fail_cmd_end_xfb_hr = (HRESULT)hr;
}

int
d3d12_fake_backend_step_count(void)
{
   return step_count;
}

const char *
d3d12_fake_backend_step(int i)
{
   if (i < 0 || i >= step_count || i >= D3D12_FAKE_BACKEND_STEPS)
      return NULL;
   return steps[i];
}

int
d3d12_fake_backend_reserve_count(void)
{
   return reserve_count;
}

void
d3d12_fake_backend_reserve(int i, uint64_t *address, uint64_t *size)
{
   if (i < 0 || i >= reserve_count || i >= D3D12_FAKE_BACKEND_RESERVES)
      return;
   if (address)
      *address = reserve_address[i];
   if (size)
      *size = reserve_size[i];
}

int
d3d12_fake_backend_memory_call_count(void)
{
   return memory_call_count;
}

const struct d3d12_fake_backend_memory_call *
d3d12_fake_backend_memory_call(int i)
{
   if (i < 0 || i >= memory_call_count ||
       i >= D3D12_FAKE_BACKEND_MEMORY_CALLS)
      return NULL;
   return &memory_calls[i];
}

int
d3d12_fake_backend_owner_call_count(void)
{
   return owner_call_count;
}

const struct d3d12_fake_backend_owner_call *
d3d12_fake_backend_owner_call(int i)
{
   if (i < 0 || i >= owner_call_count || i >= D3D12_FAKE_BACKEND_OWNER_CALLS)
      return NULL;
   return &owner_calls[i];
}

int
d3d12_fake_backend_shader_call_count(void)
{
   return shader_call_count;
}

const struct d3d12_fake_backend_shader_call *
d3d12_fake_backend_shader_call(int i)
{
   if (i < 0 || i >= shader_call_count || i >= D3D12_FAKE_BACKEND_SHADER_CALLS)
      return NULL;
   return &shader_calls[i];
}

int
d3d12_fake_backend_gfx_shader_call_count(void)
{
   return gfx_shader_call_count;
}

const struct d3d12_fake_backend_gfx_shader_call *
d3d12_fake_backend_gfx_shader_call(int i)
{
   if (i < 0 || i >= gfx_shader_call_count ||
       i >= D3D12_FAKE_BACKEND_GFX_SHADER_CALLS)
      return NULL;
   return &gfx_shader_calls[i];
}

void
d3d12_fake_backend_set_shader_comment(
   const struct d3d12_fake_backend_comment_stage *stages, unsigned count)
{
   unsigned i;

   comment_stage_config_count = 0;
   if (stages == NULL || count == 0)
      return;
   if (count > D3D12_FAKE_BACKEND_COMMENT_STAGES)
      count = D3D12_FAKE_BACKEND_COMMENT_STAGES;
   for (i = 0; i < count; i++)
      comment_stages[i] = stages[i];
   comment_stage_config_count = count;
}

int
d3d12_fake_backend_comment_call_count(void)
{
   return comment_call_count;
}

const struct d3d12_fake_backend_comment_call *
d3d12_fake_backend_comment_call(int i)
{
   if (i < 0 || i >= comment_call_count ||
       i >= D3D12_FAKE_BACKEND_COMMENT_CALLS)
      return NULL;
   return &comment_calls[i];
}

int
d3d12_fake_backend_queue_call_count(void)
{
   return queue_call_count;
}

const struct d3d12_fake_backend_queue_call *
d3d12_fake_backend_queue_call(int i)
{
   if (i < 0 || i >= queue_call_count ||
       i >= D3D12_FAKE_BACKEND_QUEUE_CALLS)
      return NULL;
   return &queue_calls[i];
}

int
d3d12_fake_backend_timestamp_call_count(void)
{
   return timestamp_call_count;
}

int
d3d12_fake_backend_bind_call_count(void)
{
   return bind_call_count;
}

const struct d3d12_fake_backend_bind_call *
d3d12_fake_backend_bind_call(int i)
{
   if (i < 0 || i >= bind_call_count || i >= D3D12_FAKE_BACKEND_BIND_CALLS)
      return NULL;
   return &bind_calls[i];
}

int
d3d12_fake_backend_cmd_call_count(void)
{
   return cmd_call_count;
}

const struct d3d12_fake_backend_cmd_call *
d3d12_fake_backend_cmd_call(int i)
{
   if (i < 0 || i >= cmd_call_count || i >= D3D12_FAKE_BACKEND_CMD_CALLS)
      return NULL;
   return &cmd_calls[i];
}

uint32_t
d3d12_fake_backend_last_forced_sample_count(void)
{
   return cmd_last_forced_sample_count;
}

const struct d3d12_device_backend *
d3d12_fake_backend_table(void)
{
   return &fake_backend;
}

void
d3d12_fake_backend_set_image_query_result(uint64_t size, uint64_t alignment,
                                          uint32_t layout, uint32_t plane_count)
{
   image_query_size = size;
   image_query_alignment = alignment;
   image_query_layout = layout;
   image_query_plane_count = plane_count;
}

void
d3d12_fake_backend_set_image_query_layout(uint64_t modifier,
                                          bool shared_layout_match)
{
   image_query_modifier = modifier;
   image_query_modifier_auto = false;
   image_query_layout_match = shared_layout_match;
}

void
d3d12_fake_backend_fail_image_create(long hr)
{
   fail_image_create_hr = (HRESULT)hr;
}

int
d3d12_fake_backend_image_call_count(void)
{
   return image_call_count;
}

const struct d3d12_fake_backend_image_call *
d3d12_fake_backend_image_call(int i)
{
   if (i < 0 || i >= image_call_count || i >= D3D12_FAKE_BACKEND_IMAGE_CALLS)
      return NULL;
   return &image_calls[i];
}

void
d3d12_fake_backend_fail_image_query_mask(uint32_t mask, long hr)
{
   fail_image_query_mask = mask;
   fail_image_query_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_set_image_explicit_usable(int usable, const char *reason)
{
   explicit_usable_forced = usable < 0 ? -1 : (usable != 0 ? 1 : 0);
   explicit_usable_forced_reason = reason;
}

int
d3d12_fake_backend_explicit_call_count(void)
{
   return explicit_call_count;
}

const struct d3d12_fake_backend_explicit_call *
d3d12_fake_backend_explicit_call(int i)
{
   if (i < 0 || i >= explicit_call_count ||
       i >= D3D12_FAKE_BACKEND_EXPLICIT_CALLS)
      return NULL;
   return &explicit_calls[i];
}

void
d3d12_fake_backend_set_format_features(uint64_t optimal_tiling,
                                       uint64_t linear_tiling, uint64_t buffer,
                                       uint32_t sample_counts)
{
   format_optimal = optimal_tiling;
   format_linear = linear_tiling;
   format_buffer = buffer;
   format_samples = sample_counts;
}

void
d3d12_fake_backend_set_format_fn(d3d12_fake_backend_format_fn fn)
{
   format_fn = fn;
}

void
d3d12_fake_backend_fail_format_features(int after, int count)
{
   format_fail_skip = after;
   format_fail_left = count;
}

int
d3d12_fake_backend_format_call_count(void)
{
   return format_call_count;
}

const struct d3d12_fake_backend_format_call *
d3d12_fake_backend_format_call(int i)
{
   if (i < 0 || i >= format_call_count ||
       i >= D3D12_FAKE_BACKEND_FORMAT_CALLS)
      return NULL;
   return &format_calls[i];
}

void
d3d12_fake_backend_fail_image_view_create(long hr)
{
   fail_image_view_create_hr = (HRESULT)hr;
}

int
d3d12_fake_backend_view_call_count(void)
{
   return view_call_count;
}

const struct d3d12_fake_backend_view_call *
d3d12_fake_backend_view_call(int i)
{
   if (i < 0 || i >= view_call_count || i >= D3D12_FAKE_BACKEND_VIEW_CALLS)
      return NULL;
   return &view_calls[i];
}

void
d3d12_fake_backend_fail_cmd_begin_rendering(long hr)
{
   fail_cmd_begin_rendering_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_copy_image_to_buffer(long hr)
{
   fail_cmd_copy_image_to_buffer_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_copy_buffer_to_image(long hr)
{
   fail_cmd_copy_buffer_to_image_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_copy_image(long hr)
{
   fail_cmd_copy_image_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_set_patch_control_points(long hr)
{
   fail_cmd_set_patch_control_points_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_resolve_image(long hr)
{
   fail_cmd_resolve_image_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_draw_indirect(long hr)
{
   fail_cmd_draw_indirect_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_draw_indirect_state(long hr)
{
   fail_cmd_draw_indirect_state_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_draw_mesh_indirect_state(long hr)
{
   fail_cmd_draw_mesh_indirect_state_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_bind_gfx_shaders(int ok_calls, long hr)
{
   fail_cmd_bind_gfx_shaders_after = ok_calls;
   fail_cmd_bind_gfx_shaders_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_dispatch_indirect_state(long hr)
{
   fail_cmd_dispatch_indirect_state_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_trace_rays_indirect_state(long hr)
{
   fail_cmd_trace_rays_indirect_state_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_set_vertex_attribute_formats(long hr)
{
   fail_cmd_set_vertex_attribute_formats_hr = (HRESULT)hr;
}

void *
d3d12_fake_backend_zero_vertex_buffer(void)
{
   return &fake_zero_vertex_buffer;
}

uint64_t
d3d12_fake_backend_zero_vertex_buffer_address(void)
{
   return zero_vb_address;
}

void
d3d12_fake_backend_fail_zero_vertex_buffer_create(long hr)
{
   fail_zero_vertex_buffer_create_hr = (HRESULT)hr;
}

int
d3d12_fake_backend_draw_call_count(void)
{
   return draw_call_count;
}

const struct d3d12_fake_backend_draw_call *
d3d12_fake_backend_draw_call(int i)
{
   if (i < 0 || i >= draw_call_count || i >= D3D12_FAKE_BACKEND_DRAW_CALLS)
      return NULL;
   return &draw_calls[i];
}

void
d3d12_fake_backend_set_present_handles(void *rt_context, uint64_t hw_queue,
                                       bool has_hw_queue)
{
   simple_mtx_lock(&queue_lock);
   present_rt_context = rt_context;
   present_hw_queue = hw_queue;
   present_has_hw_queue = has_hw_queue;
   simple_mtx_unlock(&queue_lock);
}

void
d3d12_fake_backend_fail_present_blt_register(long hr, uint32_t nt)
{
   simple_mtx_lock(&queue_lock);
   fail_present_blt_register_hr = (HRESULT)hr;
   fail_present_blt_register_nt = nt;
   simple_mtx_unlock(&queue_lock);
}

int
d3d12_fake_backend_present_blt_register_calls(void)
{
   return present_blt_register_calls;
}

void
d3d12_fake_backend_set_completed_point(uint64_t point)
{
   simple_mtx_lock(&queue_lock);
   completed_queue_point = point;
   simple_mtx_unlock(&queue_lock);
}

void
d3d12_fake_backend_set_queue_point_done_hr(long hr)
{
   simple_mtx_lock(&queue_lock);
   queue_point_done_hr = (HRESULT)hr;
   simple_mtx_unlock(&queue_lock);
}

int
d3d12_fake_backend_queue_point_done_calls(void)
{
   return queue_point_done_calls;
}

void
d3d12_fake_backend_set_point_pending_queries(int count)
{
   simple_mtx_lock(&queue_lock);
   queue_point_pending_queries = count;
   simple_mtx_unlock(&queue_lock);
}

void
d3d12_fake_backend_last_point_done(void **out_queue, uint64_t *out_point)
{
   simple_mtx_lock(&queue_lock);
   if (out_queue != NULL)
      *out_queue = queue_point_last_queue;
   if (out_point != NULL)
      *out_point = queue_point_last_point;
   simple_mtx_unlock(&queue_lock);
}

void
d3d12_fake_backend_set_distinct_queues(bool distinct)
{
   simple_mtx_lock(&queue_lock);
   distinct_queues = distinct;
   distinct_queue_next = 0;
   memset(fake_queue_gone, 0, sizeof(fake_queue_gone));
   gone_point_done_calls = 0;
   simple_mtx_unlock(&queue_lock);
}

int
d3d12_fake_backend_gpu_wait_call_count(void)
{
   return gpu_wait_call_count;
}

const struct d3d12_fake_backend_gpu_wait_call *
d3d12_fake_backend_gpu_wait_call(int i)
{
   if (i < 0 || i >= gpu_wait_call_count ||
       i >= D3D12_FAKE_BACKEND_GPU_WAIT_CALLS)
      return NULL;
   return &gpu_wait_calls[i];
}

void
d3d12_fake_backend_fail_gpu_wait_queue(long hr)
{
   simple_mtx_lock(&queue_lock);
   fail_gpu_wait_hr = (HRESULT)hr;
   simple_mtx_unlock(&queue_lock);
}

int
d3d12_fake_backend_gone_queue_point_done_calls(void)
{
   int calls;

   simple_mtx_lock(&queue_lock);
   calls = gone_point_done_calls;
   simple_mtx_unlock(&queue_lock);
   return calls;
}

void
d3d12_fake_backend_fail_present_handles(long hr)
{
   simple_mtx_lock(&queue_lock);
   fail_present_handles = FAILED((HRESULT)hr);
   simple_mtx_unlock(&queue_lock);
}

int
d3d12_fake_backend_present_call_count(void)
{
   return present_call_count;
}

const struct d3d12_fake_backend_present_call *
d3d12_fake_backend_present_call(int i)
{
   if (i < 0 || i >= present_call_count || i >= D3D12_FAKE_BACKEND_PRESENT_CALLS)
      return NULL;
   return &present_calls[i];
}

void
d3d12_fake_backend_fail_blit_image(long hr)
{
   fail_blit_image_hr = FAILED((HRESULT)hr) ? (HRESULT)hr : S_OK;
}

int
d3d12_fake_backend_blit_call_count(void)
{
   return blit_call_count;
}

const struct d3d12_fake_backend_blit_call *
d3d12_fake_backend_blit_call(int i)
{
   if (i < 0 || i >= blit_call_count || i >= D3D12_FAKE_BACKEND_BLIT_CALLS)
      return NULL;
   return &blit_calls[i];
}
