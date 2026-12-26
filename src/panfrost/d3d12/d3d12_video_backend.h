/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 设备后端表的视频子表（模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/ 与
 * rk3588gpu-win/docs/video/d3d12-video/resources/）。
 *
 * 视频单元（解码、编码与视频处理）只认 4 GiB 以下的地址，经内核把堆的分配映射
 * 到一个 32 位视频地址之后，视频作业才能引用这块内存。子表的前两项把这一步交给
 * 后端：前端不认 kmod，映射要的分页队列与同步对象由后端一侧的命令缓冲提供
 * （pan_wddm_kmod_video_cmdbuf_create），与后端表其余各项同一分层。
 *
 * 映射以堆的分配为单位、按堆缓存（d3d12_heap.c）：一个堆上可以放很多资源，内核
 * 的映射以分配为单位，堆里的资源取"堆的映射加自己在堆里的偏移"
 * （d3d12_video_res_va32）。
 *
 * 后三项是一条视频队列的上下文组：建组、拆组与只读查询。组的内容由纯函数头
 * d3d12_video_queue_rules.h 的计划给出（解码、编码的主上下文、AUX、影子上下
 * 文，或视频处理的 RGA3/IEP2 上下文，以及伴随队列），本子表只按计划建、按相反
 * 次序拆。
 *
 * 再往后五项是执行器用的组操作：在一个角色的上下文上提交一张写表、让一个上下文
 * 等或信号一条组栅栏（或某角色的作业栅栏）、读一条组栅栏的当前值，以及伴随段的
 * 一段（伴随队列等一条组栅栏、交一批命令缓冲、把伴随完成栅栏信号到段号）。
 * 执行器（d3d12_video_exec.c）只经这五项提交，不认 kmod 与 PanVK。
 *
 * 最后四项是延后段用的：工作线程在主上下文之外 CPU 信号与 CPU 等一条栅栏（前两
 * 项），以及一块 CPU 可见的内部暂存块（后两项）。CPU 信号只接受三条组栅栏（组栅栏
 * 才由驱动自己信号）；CPU 等接受三条组栅栏与某个角色的作业栅栏（任务等自己的提交
 * 完成用作业栅栏）。
 *
 * 再往后两项是工作线程 W 专用的节点 0 计算队列：交一批命令缓冲并交出完成时间线上
 * 的点、CPU 等一个点。只由工作线程调用，不加锁，不碰任何组栅栏。
 *
 * 末尾六项是前端库按表调用的视频执行入口：编码一帧与解析编码元数据两行执行器，
 * 以及视频处理器的 IEP2 去隔行会话（拆、取、取资源与开一段硬件段）。它们的实现
 * 在 PanVK 一侧的库里（读 kmod 设备与 PanVK 命令缓冲），前端库的执行器表、拆视频
 * 处理器与录制视频处理只经这六项调用，表项为空时按不带 PanVK 的档处理。
 *
 * 后续的视频后端入口只在结构末尾追加，不改已有项的签名：前端的调用点与单测
 * 的假子表都按成员名取用，中间插入或改名会同时牵连两侧。
 *
 * 各项的调用条件与返回值：
 * - map32：dev 非空、内部物理设备已建好时调用；allocation 是堆的核心层分配句柄
 *   （已由 3D 一侧驻留，本项不再驻留），bytes 是分配大小。成功返回 S_OK 并把映射到
 *   的地址写 *out_va32（0 不是合法地址，交回 0 按失败处理）；参数为空回
 *   E_INVALIDARG，物理设备不在、命令缓冲无法创建或内核映射失败返回 E_FAIL，原因写
 *   一行（对象、分配句柄与字节数）。失败不改变调用方的状态，下一次调用重试。
 * - unmap32：没有返回值。va32 是 map32 交回的地址、bytes 是映射时的字节数；调用
 *   前提是视频单元不再访问这段地址（D3D12 规定应用在 GPU 用完之前不得拆堆），
 *   调用点在释放堆的内存对象之前（d3d12_heap_destroy）。va32 为 0 时什么都不做。
 * - group_create：解码、编码与带硬件单元的视频处理队列在建队列的区段内调用一次。
 *   dev 是设备对象，h_rt_command_queue 是这条队列的运行时命令队列句柄（区段按
 *   它登记上下文），plan 是 d3d12_video_group_plan_build 交回的计划（非空、至少
 *   一项或要伴随队列），priority 是交给 PanVK 的队列优先级。companion_main 为假
 *   时按视频上下文→三条组栅栏→伴随队列→W 专用队列建，companion_main 为真时先建
 *   伴随队列、再按计划建视频上下文、最后建三条组栅栏（不建 W 专用队列）。成功回
 *   S_OK 并经 out_group 交出组，*out_group 只在成功时写入；组归调用方，用
 *   group_destroy 拆。前端一次只建一条队列：区段不可嵌套，本项内部不再调
 *   d3d12_panvk_queue_create。plan 为空或计划为空时返回 E_INVALIDARG，内部逻辑
 *   设备或 kmod 设备不在时返回 E_FAIL；内核建上下文、建栅栏或 PanVK 建伴随队列
 *   失败时按相反次序拆掉已建的部分，返回 E_FAIL 或 PanVK 的 VkResult 折算成的
 *   HRESULT，原因行写出步名、角色、节点序、单元号与返回码。
 * - group_destroy：没有返回值。group 是 group_create 交出的组，可以为空；
 *   skip_wait 为真表示设备已移除或调用方正在收尾，此时不 CPU 等栅栏，直接拆。
 *   次序与建立相反（companion_main 为真时先拆三条栅栏、再逆序拆视频上下文、最后
 *   拆伴随队列），不等待时按 skip_wait 跳过等待。本项不在 D3D12 的队列锁内做 CPU
 *   等待：调用方在拆队列之前不持有队列的提交锁。
 * - group_info：只读查询，不改组。group 非空、info 非空时把每个角色的节点序、
 *   单元号、上下文句柄与建成耗时，以及三条栅栏的当前值写进 info 并回真；否则
 *   回假、info 清零。前端据此写建成行，并取伴随队列作队列的后端队列。
 * - group_submit：在 role 的上下文上提交一张写表（模块文档
 *   rk3588gpu-win/docs/video/d3d12-video/）。table 是填好的 RKG_VID_SUB_PRIV，
 *   table_bytes 是它的字节数（本模块传 sizeof(RKG_VID_SUB_PRIV)），frame 与 tag
 *   只进日志。成功返回 S_OK 并经 out_fence 交出这一次的作业值（该上下文作业栅栏的
 *   信号值，接力时用它等）；设备丢失返回 DXGI_ERROR_DEVICE_REMOVED，其余失败回
 *   E_FAIL。组为空、role 没有上下文或表为空时返回 E_INVALIDARG 并写一行原因。
 * - group_gpu_wait 与 group_gpu_signal：在 role 的上下文上 GPU 等或信号
 *   which_fence 到 value。which_fence 取三条组栅栏或某个角色的作业栅栏；后者与
 *   role 可以不是同一个角色（接力在 MAIN 上等 AUX 的作业栅栏）。成功返回 S_OK；
 *   设备丢失返回 DXGI_ERROR_DEVICE_REMOVED，其余失败返回 E_FAIL。value 为 0 时等是
 *   空操作、信号照发。role 是 COMPANION 时上下文取伴随队列的内核上下文。
 * - group_fence_read：读一条组栅栏的当前值（内核的监视栅栏，CPU 直读）。只接受
 *   三条组栅栏；其余取值与组为空时返回 0。
 * - companion_submit：一段伴随段。先在伴随队列的上下文上 GPU 等
 *   which_wait_fence 到 wait_value（wait_value 为 0 时不等），再经 PanVK 的内部
 *   提交入口把 count 条命令缓冲交出去，最后在伴随队列的上下文上把
 *   companion_done 信号到 signal_value。成功返回 S_OK；等待失败、提交失败与信号失败
 *   按上面两项的规则折算。这一步按调用方的次序执行，本项不重排。
 * - group_cpu_signal：工作线程把一条组栅栏 CPU 信号到 value。只接受三条组栅栏
 *   （作业栅栏由 GPU 信号，从 CPU 信号会与 GPU 自己的信号相撞）；组为空、栅栏
 *   不是组栅栏或组里没有它时返回 E_INVALIDARG 并写一行原因。成功返回 S_OK，设备丢失
 *   返回 DXGI_ERROR_DEVICE_REMOVED，其余返回 E_FAIL。
 * - group_cpu_wait：工作线程 CPU 等一条组栅栏或某个角色的作业栅栏到 value。
 *   timeout_ms 取 D3D12_VIDEO_CPU_WAIT_INFINITE 时不设上限。成功返回 S_OK（value
 *   为 0 或已经到点也算成功），超时返回 DXGI_ERROR_WAIT_TIMEOUT，设备丢失回
 *   DXGI_ERROR_DEVICE_REMOVED，其余返回 E_FAIL。等 0 不进内核。
 * - scratch_create：给一条队列建一块 CPU 可见的内部缓冲，bytes 是字节数。成功回
 *   S_OK 并经 out_cpu、out_gpu_va 与 out_handle 交出 CPU 指针、GPU 地址与句柄；
 *   句柄归调用方，用 scratch_destroy 拆。组为空、参数为空或分配失败返回 E_INVALIDARG
 *   与 E_FAIL/E_OUTOFMEMORY，原因写一行（字节数与返回码）。
 * - scratch_destroy：没有返回值。handle 是 scratch_create 交出的句柄，为空时什么
 *   都不做。调用前提是 GPU 不再访问这块缓冲（拆队列时工作线程已经结束）。
 * - worker_queue_submit：W 专用队列上的一段提交。group 是组，cmdbufs 是 count 条
 *   工作线程录好的命令缓冲（count 至少 1），成功返回 S_OK 并经 out_point 交出这次
 *   提交在队列完成时间线上的点（从 1 起每次加 1）。组为空、组里没有 W 专用队列、
 *   cmdbufs 为空、count 为 0 或 out_point 为空时返回 E_INVALIDARG 并写一行原因；
 *   VkResult 按同一口径折算（设备丢失返回 DXGI_ERROR_DEVICE_REMOVED，内存不足回
 *   E_OUTOFMEMORY，其余返回 E_FAIL）。只在工作线程里调用：同一条队列的提交由调用方
 *   串行化，本项不加锁，也不等任何组栅栏。
 * - worker_queue_wait：CPU 等 W 专用队列的完成时间线到达 point，timeout_ms 取
 *   D3D12_VIDEO_CPU_WAIT_INFINITE 时不设上限；point 为 0 时返回 S_OK、不进内核。
 *   成功返回 S_OK，超时返回 DXGI_ERROR_WAIT_TIMEOUT，设备丢失回
 *   DXGI_ERROR_DEVICE_REMOVED，其余返回 E_FAIL。只由工作线程调用，不加锁。
 * - v121_counts：读 0xE08 的 VDPU121 七项作业计数。旧格式每次提交之前与栅栏到点
 *   之后各调一次，公共层按增量判断提交有没有落在单元复位的窗口内。成功返回 S_OK 并
 *   写七项；设备没有 kmod 设备返回 E_INVALIDARG，读通道失败或版本不到 5 返回 E_FAIL，
 *   两者都把 *out 清零（公共层按计数不可用处理）。
 * - group_gpu_wait_queue：在 role 的上下文上 GPU 等一条 PanVK 队列（3D、计算或复制
 *   队列的后端队列 backend_queue）的完成时间线到达 point。视频执行器在段起点用它等
 *   保留资源的初始化点（d3d12_reserved_take_init_points 交出的记录）。point 为 0、
 *   或按 0 超时查得已到点时不发等待、返回 S_OK。role 是 COMPANION 时上下文取伴随队列
 *   的内核上下文。只发等待、不发信号：视频队列不改页表，不需要把自己的时间线信号到
 *   等待之后的点。成功返回 S_OK；组为空、role 没有上下文或 backend_queue 为空回
 *   E_INVALIDARG，完成时间线取不到返回 E_FAIL，设备丢失返回 DXGI_ERROR_DEVICE_REMOVED，
 *   其余失败返回 E_FAIL；原因行写出角色、上下文、队列、点与返回码。
 * - enc_encode_frame：执行器表 ENCODE_FRAME 一行（d3d12_video_exec_table.c）。ex 是
 *   本批的执行器对象，payload 是编码记录的载荷；把记录交给延后段，由工作线程在
 *   影子上下文上编一帧。成功返回 S_OK；ex 为空、载荷不合或交延后段失败时返回
 *   E_INVALIDARG 或 E_FAIL 并写一行原因（实现是 d3d12_video_enc_exec.c 的
 *   d3d12_video_enc_exec_encode_frame）。表项为空时执行器表按未实现处理
 *   （E_NOTIMPL，写一行种类名）。
 * - enc_resolve_metadata：执行器表 RESOLVE_ENCODER_METADATA 一行。载荷是
 *   struct d3d12_video_enc_resolve_cmd；交一段延后段，工作线程判定谓词后拷元数据。
 *   返回码与表项为空时的处理同上一项（实现是 d3d12_video_enc_exec_resolve_metadata）。
 * - iep2_proc_destroy：没有返回值。拆视频处理器时调用，销毁它下面全部 IEP2 流会话
 *   （等在途作业）并置空槽位；proc 为空时什么都不做（实现是 d3d12_vp_iep2.c 的
 *   d3d12_vp_iep2_proc_destroy）。表项为空时拆视频处理器不调。
 * - iep2_session_get：取 proc 第 stream 路的 IEP2 会话，没有就按 width × height 新建，
 *   尺寸变了先同步拆旧的再建；建不成时写一行原因、回空（实现是
 *   d3d12_vp_iep2_session_get）。
 * - iep2_session_get_resources：没有返回值。取会话持有的五个内部资源（两张 NV12
 *   输出纹理与 MD、MV、ROI 三块缓冲），不要的输出传空（实现是
 *   d3d12_vp_iep2_session_get_resources）。
 * - iep2_seg_begin：录制视频处理时在 hCommandList 上开一段 IEP2 硬件段，经
 *   out_cmdbuf 交出退回路径用的命令缓冲。成功返回 S_OK；处理器、参数或参考帧下标
 *   不合法时返回 E_INVALIDARG；开段失败时返回失败码，已经
 *   d3d12_cmd_list_backend_failed 上报（实现是 d3d12_video_vp.h 声明的
 *   d3d12_video_vp_iep2_seg_begin，在 d3d12_vp_iep2.c）。
 *   录制只在 iep2_session_get、iep2_session_get_resources 与 iep2_seg_begin 三项
 *   都在时才走 IEP2，缺一项按不带 PanVK 的档退回 bob。
 *
 * 文档：D12-PVK-API
 */

#ifndef D3D12_VIDEO_BACKEND_H
#define D3D12_VIDEO_BACKEND_H

#include "d3d12_adapter.h"
#include "d3d12_video_queue_rules.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_device;

/* 末尾六项（编码执行与 IEP2）的形参类型，本头只前置声明，不加包含：执行器对象
 * （d3d12_video_exec.h）、视频处理器（d3d12_video_vp.h）、IEP2 会话
 * （d3d12_vp_iep2.c）与资源对象（d3d12_resource.h）。本头也被 C++ 文件包含，
 * 函数指针只用指针与 WDK 类型，两种语言都能编。 */
struct d3d12_video_exec;
struct d3d12_video_processor;
struct d3d12_vp_iep2_session;
struct d3d12_resource;

/* 组的角色最多几个：六个视频上下文与两条 PanVK 队列（伴随队列与 W 专用队列）。 */
#define D3D12_VIDEO_GROUP_MAX_ROLES 8u

/* 组里一个角色的建成信息。role 是计划里的角色；node 与 unit 是视频上下文的
 * 节点序与单元号，伴随队列与 W 专用队列两项都写 0；context 是视频上下文的句柄，
 * 两条 PanVK 队列写队列的指针；create_ns 是建这一项花的时间（纳秒）。 */
struct d3d12_video_group_role {
   enum d3d12_video_role role;
   uint32_t node;
   uint32_t unit;
   void *context;
   uint64_t create_ns;
};

/* 一条队列的上下文组的内容：按建立次序的角色（伴随队列与 W 专用队列排在最后），
 * 以及三条栅栏的当前值。三条栅栏同一段只用其中两条，取值按段号推进：
 *   - seg_start：主上下文上的 GPU 信号（P）；
 *   - deferred_done：工作线程的 CPU 信号（X）；
 *   - companion_done：伴随队列上的 GPU 信号（Q）。
 * 当前值取自内核的监视栅栏，供建成行与诊断读出。 */
struct d3d12_video_group_info {
   uint32_t role_count;
   struct d3d12_video_group_role role[D3D12_VIDEO_GROUP_MAX_ROLES];
   uint64_t seg_start;
   uint64_t deferred_done;
   uint64_t companion_done;
};

/* 角色的名字，日志与建成行用：MAIN、AUX、SHADOW_MAIN、SHADOW_AUX、COMPANION、
 * WORKER_QUEUE、SHADOW_LEG、SHADOW_JPG、HW_RGA3、HW_IEP2。不是这十项时回 "unknown"。 */
static inline const char *
d3d12_video_role_name(enum d3d12_video_role role)
{
   switch (role) {
   case D3D12_VIDEO_ROLE_MAIN:
      return "MAIN";
   case D3D12_VIDEO_ROLE_AUX:
      return "AUX";
   case D3D12_VIDEO_ROLE_SHADOW_MAIN:
      return "SHADOW_MAIN";
   case D3D12_VIDEO_ROLE_SHADOW_AUX:
      return "SHADOW_AUX";
   case D3D12_VIDEO_ROLE_COMPANION:
      return "COMPANION";
   case D3D12_VIDEO_ROLE_WORKER_QUEUE:
      return "WORKER_QUEUE";
   case D3D12_VIDEO_ROLE_SHADOW_LEG:
      return "SHADOW_LEG";
   case D3D12_VIDEO_ROLE_SHADOW_JPG:
      return "SHADOW_JPG";
   case D3D12_VIDEO_ROLE_HW_RGA3:
      return "HW_RGA3";
   case D3D12_VIDEO_ROLE_HW_IEP2:
      return "HW_IEP2";
   default:
      return "unknown";
   }
}

/* 组的三条栅栏与每个角色的作业栅栏（group_gpu_wait、group_gpu_signal、
 * group_fence_read 与 companion_submit 的 which_fence 参数）。前三条是组栅栏；
 * JOB_* 是某个角色的视频上下文建出来的监视栅栏，信号值就是写表提交交回的作业值。
 * 等待与信号在 `role` 的上下文上发出，等的栅栏可以不是同一个角色：接力在 MAIN 上等
 * AUX 的作业栅栏。伴随队列没有作业栅栏，它的完成点就是 companion_done。 */
enum d3d12_video_fence_select {
   D3D12_VIDEO_FENCE_SEG_START = 0,   /* P：主上下文上的 GPU 信号 */
   D3D12_VIDEO_FENCE_DEFERRED_DONE,   /* X：工作线程的 CPU 信号 */
   D3D12_VIDEO_FENCE_COMPANION_DONE,  /* Q：伴随队列上的 GPU 信号 */
   D3D12_VIDEO_FENCE_JOB_MAIN,        /* MAIN 的作业栅栏 */
   D3D12_VIDEO_FENCE_JOB_AUX,         /* AUX 的作业栅栏 */
   D3D12_VIDEO_FENCE_JOB_SHADOW_MAIN, /* SHADOW_MAIN 的作业栅栏 */
   D3D12_VIDEO_FENCE_JOB_SHADOW_AUX,  /* SHADOW_AUX 的作业栅栏 */
   D3D12_VIDEO_FENCE_JOB_SHADOW_LEG,  /* SHADOW_LEG 的作业栅栏 */
   D3D12_VIDEO_FENCE_JOB_SHADOW_JPG,  /* SHADOW_JPG 的作业栅栏 */
   D3D12_VIDEO_FENCE_JOB_HW_RGA3,     /* HW_RGA3 的作业栅栏 */
   D3D12_VIDEO_FENCE_JOB_HW_IEP2,     /* HW_IEP2 的作业栅栏 */
};

/* 角色的作业栅栏对应的 which_fence。伴随队列没有自己的作业栅栏，回
 * D3D12_VIDEO_FENCE_COMPANION_DONE（它的完成点就是组栅栏 Q）。W 专用队列的完成
 * 只经它自己的完成时间线，没有任何组栅栏代表它，因此它不参与接力，调用方不得用
 * 本函数取它。 */
static inline enum d3d12_video_fence_select
d3d12_video_fence_job_of(enum d3d12_video_role role)
{
   switch (role) {
   case D3D12_VIDEO_ROLE_AUX:
      return D3D12_VIDEO_FENCE_JOB_AUX;
   case D3D12_VIDEO_ROLE_SHADOW_MAIN:
      return D3D12_VIDEO_FENCE_JOB_SHADOW_MAIN;
   case D3D12_VIDEO_ROLE_SHADOW_AUX:
      return D3D12_VIDEO_FENCE_JOB_SHADOW_AUX;
   case D3D12_VIDEO_ROLE_SHADOW_LEG:
      return D3D12_VIDEO_FENCE_JOB_SHADOW_LEG;
   case D3D12_VIDEO_ROLE_SHADOW_JPG:
      return D3D12_VIDEO_FENCE_JOB_SHADOW_JPG;
   case D3D12_VIDEO_ROLE_HW_RGA3:
      return D3D12_VIDEO_FENCE_JOB_HW_RGA3;
   case D3D12_VIDEO_ROLE_HW_IEP2:
      return D3D12_VIDEO_FENCE_JOB_HW_IEP2;
   case D3D12_VIDEO_ROLE_COMPANION:
      return D3D12_VIDEO_FENCE_COMPANION_DONE;
   case D3D12_VIDEO_ROLE_MAIN:
   default:
      return D3D12_VIDEO_FENCE_JOB_MAIN;
   }
}

/* VDPU121 的七项作业计数快照（0xE08 VIDEO_STATE 的旧格式段）。字段序与 kmod 的
 * pan_wddm_kmod_video_v121_counts、公共层的 VideoCoreV121Counts 相同；两侧的编译期
 * 断言在 d3d12_video_queue_panvk.c（对 kmod 的结构）与 d3d12_video_dec_core.cpp
 * （对公共层的结构）。旧格式每次提交前后各读一次，公共层按三项的增量判断这次的
 * 提交有没有落在单元复位的窗口内。 */
struct d3d12_video_v121_counts {
   uint32_t ok;      /* LegOk：通过核对并入队执行的提交数 */
   uint32_t start;   /* LegStart：启动写寄存器的作业数 */
   uint32_t fail;    /* LegFail：硬件报错或硬件超时的作业数 */
   uint32_t timeout; /* LegTimeout：软件超时的作业数 */
   uint32_t fault;   /* LegFault：IOMMU 页错误的作业数 */
   uint32_t reject;  /* LegReject：写表核对拒绝的提交数 */
   uint32_t last;    /* LegLast：最近一次判定的 0x4DC 原值 */
};

/* 视频子表。装在 struct d3d12_device_backend 的 video 一项里。 */
struct d3d12_video_backend {
   HRESULT (*map32)(struct d3d12_device *dev, D3DKMT_HANDLE allocation,
                    uint64_t bytes, uint64_t *out_va32);
   void (*unmap32)(struct d3d12_device *dev, uint64_t va32, uint64_t bytes);
   HRESULT (*group_create)(struct d3d12_device *dev,
                           void *h_rt_command_queue,
                           const struct d3d12_video_group_plan *plan,
                           uint32_t priority, void **out_group);
   void (*group_destroy)(struct d3d12_device *dev, void *group,
                         bool skip_wait);
   bool (*group_info)(void *group, struct d3d12_video_group_info *info);
   /* 执行器用的五项：写表提交、GPU 等与信号、读组栅栏、一段伴随段。调用条件与
    * 返回码见本文件开头。 */
   HRESULT (*group_submit)(void *group, enum d3d12_video_role role,
                           const void *table, uint32_t table_bytes,
                           uint32_t frame, const char *tag,
                           uint64_t *out_fence);
   HRESULT (*group_gpu_wait)(void *group, enum d3d12_video_role role,
                             enum d3d12_video_fence_select which_fence,
                             uint64_t value);
   HRESULT (*group_gpu_signal)(void *group, enum d3d12_video_role role,
                               enum d3d12_video_fence_select which_fence,
                               uint64_t value);
   uint64_t (*group_fence_read)(void *group,
                                enum d3d12_video_fence_select which_fence);
   HRESULT (*companion_submit)(void *group, void *const *cmdbufs,
                               uint32_t count,
                               enum d3d12_video_fence_select which_wait_fence,
                               uint64_t wait_value, uint64_t signal_value);
   /* 延后段用的四项：CPU 信号与 CPU 等一条栅栏，以及一块 CPU 可见的暂存块。
    * 调用条件与返回码见本文件开头。 */
   HRESULT (*group_cpu_signal)(void *group,
                               enum d3d12_video_fence_select which_fence,
                               uint64_t value);
   HRESULT (*group_cpu_wait)(void *group,
                             enum d3d12_video_fence_select which_fence,
                             uint64_t value, uint32_t timeout_ms);
   HRESULT (*scratch_create)(void *group, uint64_t bytes, void **out_cpu,
                             uint64_t *out_gpu_va, void **out_handle);
   void (*scratch_destroy)(void *group, void *handle);
   /* W 专用队列的两项：交一批命令缓冲并交出完成时间线上的点；CPU 等一个点。
    * 只由工作线程调用，不加锁；不碰任何组栅栏。 */
   HRESULT (*worker_queue_submit)(void *group, void *const *cmdbufs,
                                  uint32_t count, uint64_t *out_point);
   HRESULT (*worker_queue_wait)(void *group, uint64_t point,
                                uint32_t timeout_ms);
   /* VDPU121 的作业计数快照：旧格式每次提交之前与栅栏到点之后各调一次。成功回
    * S_OK 并写七项；设备没有 kmod 设备、读通道失败或版本不到 5 时返回 E_INVALIDARG
    * 或 E_FAIL（*out 清零），公共层按"计数不可用"处理。没有这一项（为空）时同样
    * 按不可用处理，旧格式仍然解，只是识别不出复位窗口内的延迟完成。 */
   HRESULT (*v121_counts)(struct d3d12_device *dev,
                          struct d3d12_video_v121_counts *out);
   /* 在 role 的上下文上 GPU 等一条 PanVK 队列的完成时间线到达 point（保留资源的
    * 初始化点）。调用条件与返回码见本文件开头。 */
   HRESULT (*group_gpu_wait_queue)(void *group, enum d3d12_video_role role,
                                   void *backend_queue, uint64_t point);
   /* 编码执行两项：执行器表 ENCODE_FRAME 与 RESOLVE_ENCODER_METADATA 两行的入口。
    * 签名与 d3d12_video_enc.h 的 d3d12_video_enc_exec_encode_frame /
    * _resolve_metadata 相同。调用条件与返回码见本文件开头。 */
   HRESULT (*enc_encode_frame)(struct d3d12_video_exec *ex,
                               const void *payload);
   HRESULT (*enc_resolve_metadata)(struct d3d12_video_exec *ex,
                                   const void *payload);
   /* IEP2 四项：视频处理器的去隔行会话。签名与 d3d12_vp_hw.h 的
    * d3d12_vp_iep2_proc_destroy、d3d12_vp_iep2_session_get、
    * d3d12_vp_iep2_session_get_resources 与 d3d12_video_vp.h 的
    * d3d12_video_vp_iep2_seg_begin 相同（proc_destroy 与 get_resources 不带 dev）。
    * 调用条件与返回码见本文件开头。 */
   void (*iep2_proc_destroy)(struct d3d12_video_processor *proc);
   struct d3d12_vp_iep2_session *(*iep2_session_get)(
      struct d3d12_device *dev, struct d3d12_video_processor *proc,
      uint32_t stream, uint32_t width, uint32_t height);
   void (*iep2_session_get_resources)(
      const struct d3d12_vp_iep2_session *session,
      struct d3d12_resource **out_dst0, struct d3d12_resource **out_dst1,
      struct d3d12_resource **out_md, struct d3d12_resource **out_mv,
      struct d3d12_resource **out_roi);
   HRESULT (*iep2_seg_begin)(
      D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_video_processor *proc,
      uint32_t stream, uint32_t width, uint32_t height,
      const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *arg,
      uint32_t field_order, uint32_t past_index, uint32_t future_index,
      void **out_cmdbuf);
};

/* CPU 等的 timeout_ms 取值：不设上限。 */
#define D3D12_VIDEO_CPU_WAIT_INFINITE UINT32_MAX

/* PanVK 一侧的子表实例（d3d12_video_res_panvk.c）。d3d12_device_panvk.c 填进
 * 后端表的 video 一项；单测填自己的假子表（tests/d3d12_fake_backend.c）。 */
extern const struct d3d12_video_backend d3d12_panvk_video_backend;

/* 上下文组的三项（d3d12_video_queue_panvk.c）：建组、拆组与只读查询。子表实例
 * 用这三项填后三项；条件与所有权见本文件开头。 */
HRESULT
d3d12_panvk_video_group_create(struct d3d12_device *dev,
                               void *h_rt_command_queue,
                               const struct d3d12_video_group_plan *plan,
                               uint32_t priority, void **out_group);

void
d3d12_panvk_video_group_destroy(struct d3d12_device *dev, void *group,
                                bool skip_wait);

bool
d3d12_panvk_video_group_info(void *group,
                             struct d3d12_video_group_info *info);

/* 执行器用的五项（d3d12_video_queue_panvk.c）：写表提交、GPU 等与信号、读组
 * 栅栏、一段伴随段。条件与返回码见本文件开头。写表提交经 kmod 视频一层的
 * pan_wddm_kmod_video_core_submit，等与信号经 pan_wddm_fence_wait_from_gpu 与
 * _signal_from_gpu，伴随段经 PanVK 的内部提交入口。 */
HRESULT
d3d12_panvk_video_group_submit(void *group, enum d3d12_video_role role,
                               const void *table, uint32_t table_bytes,
                               uint32_t frame, const char *tag,
                               uint64_t *out_fence);

HRESULT
d3d12_panvk_video_group_gpu_wait(void *group, enum d3d12_video_role role,
                                 enum d3d12_video_fence_select which_fence,
                                 uint64_t value);

HRESULT
d3d12_panvk_video_group_gpu_signal(void *group, enum d3d12_video_role role,
                                   enum d3d12_video_fence_select which_fence,
                                   uint64_t value);

uint64_t
d3d12_panvk_video_group_fence_read(void *group,
                                   enum d3d12_video_fence_select which_fence);

HRESULT
d3d12_panvk_video_companion_submit(void *group, void *const *cmdbufs,
                                   uint32_t count,
                                   enum d3d12_video_fence_select which_wait_fence,
                                   uint64_t wait_value, uint64_t signal_value);

/* 延后段用的四项（d3d12_video_queue_panvk.c）：CPU 信号与 CPU 等一条栅栏，以及一块
 * CPU 可见的内部暂存块。CPU 信号与等待经 pan_wddm_fence_signal_from_cpu 与
 * _wait_from_cpu，暂存块是 PanVK 的内部主机可见缓冲（panvk_priv_bo 的分配，与内部
 * 着色器、查询池的内部分配同一做法）。条件与返回码见本文件开头。 */
HRESULT
d3d12_panvk_video_group_cpu_signal(void *group,
                                   enum d3d12_video_fence_select which_fence,
                                   uint64_t value);

HRESULT
d3d12_panvk_video_group_cpu_wait(void *group,
                                 enum d3d12_video_fence_select which_fence,
                                 uint64_t value, uint32_t timeout_ms);

HRESULT
d3d12_panvk_video_scratch_create(void *group, uint64_t bytes, void **out_cpu,
                                 uint64_t *out_gpu_va, void **out_handle);

void
d3d12_panvk_video_scratch_destroy(void *group, void *handle);

/* W 专用队列的两项（d3d12_video_queue_panvk.c）：在伴随队列之后建出的 W 专用
 * 节点 0 PanVK 队列上提交与等待。条件与返回码见本文件开头。 */
HRESULT
d3d12_panvk_video_worker_queue_submit(void *group, void *const *cmdbufs,
                                      uint32_t count, uint64_t *out_point);

HRESULT
d3d12_panvk_video_worker_queue_wait(void *group, uint64_t point,
                                    uint32_t timeout_ms);

/* VDPU121 的作业计数快照（d3d12_video_queue_panvk.c）：经 kmod 视频一层的
 * pan_wddm_kmod_video_v121_counts_read 读 0xE08 的旧格式段。设备为空、没有 kmod
 * 设备或读失败时回非 0，*out 清零。 */
HRESULT
d3d12_panvk_video_v121_counts(struct d3d12_device *dev,
                              struct d3d12_video_v121_counts *out);

/* 在 role 的上下文上 GPU 等一条 PanVK 队列的完成时间线（d3d12_video_queue_panvk.c）。
 * 条件与返回码见本文件开头。 */
HRESULT
d3d12_panvk_video_group_gpu_wait_queue(void *group, enum d3d12_video_role role,
                                       void *backend_queue, uint64_t point);

/* 一条 PanVK 队列（struct panvk_d3d12_queue，按不透明指针）的完成时间线在 point
 * 处的 WDDM 监视栅栏与值（d3d12_device_panvk.c）：页表更新等的、提交信号的都是这
 * 块栅栏。视频一侧要 GPU 等 3D 队列的点时用它取栅栏，与后端表队列一节的
 * queue_gpu_wait_queue 同一取法。参数为空或取不到时回假，此时输出不可用。 */
struct pan_wddm_fence;

bool
d3d12_panvk_queue_completion_fence(void *backend_queue, uint64_t point,
                                   struct pan_wddm_fence *out_fence,
                                   uint64_t *out_value);

/* 释放一台设备的 32 位视频映射用的命令缓冲（d3d12_video_res_panvk.c）。后端建、
 * 后端拆：在拆物理设备（连同它持有的 kmod 设备）之前调用，其余时刻不调。命令
 * 缓冲没有建过或设备为空时什么都不做。 */
void
d3d12_panvk_video_cmdbuf_destroy(struct d3d12_device *dev);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_VIDEO_BACKEND_H */
