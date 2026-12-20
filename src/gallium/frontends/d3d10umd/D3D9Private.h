/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026 Ake Rehnman
 */
/*
 * 源自 ref/virtio-win-mesa（mesa 26.1.0 分叉）同名文件；中文注释是本项目的。
 * D3D9 前端的私有定义：设备、资源与管线共享的结构。
 * D3D9Resource 记 own_allocation：自建分配的资源销毁前要 flush。
 * 文档：D9
 */

#pragma once

#include "Debug.h"
#include "util/u_inlines.h"

#include <winddk_compat.h>

/* 编译档为 WDDM1_3（0x4002）。D3D9 DDI 的结构
 * 布局按编译档编：WIN8 块（让出、收回、CreateResource2）与 WDDM1_3 块
 * （Present1、Flush1 等）随本档编进来，运行时对后续 DDI 按 DriverVersion
 * 出参采用同档布局，两边一致。定档理由与关闭开关（RK_UMD_D3D9_WIN7 退回
 * Win7 档行为）见 rk3588gpu-win/docs/d3d9/loading/open-adapter/。档值与处置表缺省对齐：
 * D3D9FuncTable.h 的 D3D9_UMD_COMPILED_VERSION（D3D9Adapter.cpp 用
 * static_assert 核对）。旧档编译时把本宏与那个宏一起退返回 WIN7 / 0x2003。 */
#undef D3D_UMD_INTERFACE_VERSION
#define D3D_UMD_INTERFACE_VERSION D3D_UMD_INTERFACE_VERSION_WDDM1_3

#include <d3d9.h>
#include <d3dumddi.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "frontend/winsys_handle.h"
#include "pipe/p_context.h"
#include "pipe/p_defines.h"
#include "pipe/p_screen.h"
#include "D3D9Platform.h"
/* 函数表处置表与建屏的回调门槛（纯逻辑，单测
 * D3D9FuncTable_test.cpp）。D3D9Device 的回调前缀数组长度取自这里。 */
#include "D3D9FuncTable.h"
/* Lock 标志的映射规则与释放归属（纯逻辑，单测
 * D3D9Lock_test.cpp）。 */
#include "D3D9Lock.h"
/* Present 交运行时回调 pfnPresentCb 的判定（纯逻辑，单测
 * D3D9Present_test.cpp）。 */
#include "D3D9Present.h"
/* 状态对象缓存键（纯逻辑，单测 D3D9StateConvert_test.cpp）。
 * D3D9Device 的三个状态对象缓存字段用这里的键结构。 */
#include "D3D9StateConvert.h"
/* 坐标环绕（D3DRS_WRAP0～15）的判定与几何着色器缓存键（纯逻辑，单测
 * D3D9Wrap_test.cpp）。D3D9Device 的几何着色器缓存字段用这里的键结构。 */
#include "D3D9Wrap.h"
/* 查询类型到 gallium 查询的判定（纯逻辑，单测
 * D3D9Query_test.cpp）。 */
#include "D3D9Query.h"
/* 设备丢失与移除的状态机与返回码判定（纯逻辑，单测
 * D3D9Lost_test.cpp）。D3D9Device 的设备状态字段与入口门用它。 */
#include "D3D9Lost.h"
/* 四个可选资源入口的判定（纯逻辑，单测 D3D9ResOpt_test.cpp）：系统内存
 * 上传的目的框与源字节数、丢弃的子资源范围、单色卷积核的宽高、按位合成的
 * 参数。判定只在那一份头里写。 */
#include "D3D9ResOpt.h"

#ifndef D3DCAPS2_CANRENDERWINDOWED
#define D3DCAPS2_CANRENDERWINDOWED 0x00080000
#endif

#ifndef D3DDEVCAPS_FLOATTLVERTEX
#define D3DDEVCAPS_FLOATTLVERTEX 0x00000001
#endif

#ifndef D3DPRASTERCAPS_SUBPIXEL
#define D3DPRASTERCAPS_SUBPIXEL 0x00000020
#endif

#ifndef D3DPRASTERCAPS_STIPPLE
#define D3DPRASTERCAPS_STIPPLE 0x00000200
#endif

#ifndef D3DPRASTERCAPS_ZBIAS
#define D3DPRASTERCAPS_ZBIAS 0x00004000
#endif

#ifndef D3DPTEXTURECAPS_TRANSPARENCY
#define D3DPTEXTURECAPS_TRANSPARENCY 0x00000008
#endif

#define D3D9_TEXTURE_STAGE_COUNT (D3DVERTEXTEXTURESAMPLER3 + 1)
#define D3D9_TEXTURE_STAGE_STATE_COUNT 35
#define D3D9_MAX_USER_CLIP_PLANES 8

/* 本项目 target 层的每设备建屏/拆屏入口（d3d10_gdi.c 分派，编入 panfrost 时
 * 缺省 panfrost 屏，RK_D3D10_SW=1 切软件屏）。Device.cpp
 * 的 D3D10 CreateDevice / DestroyDevice 走同一对入口；回调传输只在建屏时把
 * p_kt_callbacks 记进 xctx（pan_wddm_xport_d3dddi.c），所以传进去的表要活到
 * 拆屏——本项目的副本收在 D3D9Device::rt_callbacks。open_disk_cache 为
 * true 时，建 panfrost 屏的函数在调试包装之前打开盘上着色器缓存（见 d3d10_gdi.c）。 */
EXTERN_C struct pipe_screen *
d3d10_create_device_screen(void *h_rt_adapter, const void *p_adapter_callbacks,
                           void *h_rt_device, const void *p_kt_callbacks,
                           bool open_disk_cache, void **cookie);
EXTERN_C void
d3d10_destroy_device_screen(struct pipe_screen *screen, void *cookie);

struct D3D9Adapter
{
   HANDLE hRTAdapter;
   D3DDDI_ADAPTERCALLBACKS callbacks;
   /* GetCaps 的格式表（打开适配器时按 panfrost v10 的支持
    * 裁好，D3D9Adapter.cpp 的 D3D9BuildFormatTable）与适配器级的多重采样
    * 位（panfrost v10 屏能力 ∩ WARP 信封）。 */
   FORMATOP *caps_formats;
   UINT caps_format_count;
   UINT ms_types;
   /* 退回开关 RK_UMD_D3D9_CAPS_R1 在本次打开时读到的组（D3D9CapsR1.h 的
    * R1_GROUP_* 位）。列出的组由 GetCaps 按退回表应答；格式表在打开时就
    * 换好，其余组在 GetCaps 里按位选。 */
   UINT caps_r1;
   /* 本次打开报给运行时的 DriverVersion（OpenAdapter 的出参）。建设备时
    * 按它定函数表的形状（D3D9FillDeviceFuncs）。 */
   UINT driver_version;
   /* 运行时打开的这台适配器的 LUID：打开时经 pfnQueryAdapterInfoCb 从内核的
    * UMDRIVERPRIVATE 应答读出（D3D9Adapter.cpp 的 D3D9AdapterReadLuid）。
    * luid_valid 为假表示没读到；视频读数据此在多台本驱动的适配器里取对的
    * 一台，没读到时按枚举次序取第一台渲染侧。 */
   bool luid_valid;
   unsigned luid_high;
   unsigned luid_low;
};

struct D3D9Resource;
struct PresentKit;
struct u_upload_mgr;
struct D3D9VideoSurface;

struct D3D9Device
{
   HANDLE hRTDevice;
   /* OpenAdapter 给的运行时适配器句柄，pfnEscapeCb 的首参
    * （登记拷贝程序的 Escape 0xC41 要它）。 */
   HANDLE hRTAdapter;
   /* 建本设备的那台适配器的 LUID，建设备时从 D3D9Adapter 的同名字段拷入。解码与
    * 视频处理设备经 D3D9VideoCapsOfDevice 按它取视频读数：多台本驱动的适配器时
    * 读数与开关取自建设备的那一台，而不是枚举次序的第一台。 */
   bool luid_valid;
   unsigned luid_high;
   unsigned luid_low;
   D3DDDI_DEVICECALLBACKS callbacks;
   struct pipe_screen *screen;
   /* panfrost 屏的拆屏 cookie（d3d10_create_device_screen 的
    * 出参；软件屏恒 NULL），拆屏时交返回 d3d10_destroy_device_screen。 */
   void *screen_cookie;
   struct pipe_context *pipe;
   /* rk3588gpu-win：工作线程上传快照的独立上传管理器与它的锁。
    *
    * 运行时把一批设备入口交给自己的工作线程执行（绘制在这里进来），应用
    * 线程同时可以进 Lock/Unlock。两边的入口这里都用 pipe->stream_uploader：
    * 一个线程重新分配上传缓冲、把旧缓冲交给 releasebuf 释放的同时，另一个
    * 线程的 u_upload_alloc 还会把同一个旧指针当作本次上传结果返回。接着
    * u_upload_data_ref 对它加引用，引用计数已是 0，u_inlines.h 的
    * pipe_reference_described 断言 "src had to be referenced"，进程结束。
    *
    * 快照这条路径只在 Unlock 里用，绘制用 stream_uploader，两边各用各的上传
    * 管理器就不会再相遇。锁只护这一个管理器的调用：Unlock 如果也从运行时的
    * 两个线程进来，两次分配之间也仍然串行。 */
   struct u_upload_mgr *worker_upload;
   CRITICAL_SECTION worker_upload_lock;
   /* 运行时设备回调表的前缀副本（建设备时从 data->pCallbacks
    * 收进设备，建屏传给回调传输）。D3DDDI_DEVICECALLBACKS 按编译档声明
    * （WDDM1_3 档 29 项），而回调传输按前缀读到 WDDM2_1_2 块
    * （RT_CALLBACK_COUNT 项，见 D3D9FuncTable.h）；成员全是函数指针，函数
    * 指针数组与 WDK 结构的前缀布局相同，用数组收副本。运行时给的表按它
    * 自己的编译档分配（开发板实测：DriverVersion=0x2003 时 53 项前缀照样有
    * 值），报的 Version 低于 WDDM2_1_2 时建设备
    * 在收副本前拒绝。容量是传输誊写的整张前缀（RT_CALLBACK_CAP 项），按
    * 版本拷 RtCallbackCopyCount 项，其余为 0。 */
   void *rt_callbacks[d3d10umd_d9funcs::RT_CALLBACK_CAP];
   /* 本设备的 GPU 拷贝程序与它在内核里的登记（判定见
    * D3D9Present.h 的 DecideKitGate）。第一次交 Blt 帧时建并登记给交帧用的
    * 上下文；present_kit_context 记登记时的运行时上下文句柄，交帧时比对，
    * 组重建换了上下文就再登记。拷贝程序在 DestroyDevice 拆完 pipe 之后释放。 */
   struct PresentKit *present_kit;
   void *present_kit_context;
   unsigned present_kit_state;                 /* d3d10umd_d9present::KitState */
   unsigned present_kit_copies;                /* 走 GPU 拷贝交出去的帧数 */
   unsigned present_kit_reregisters;           /* 换上下文后再登记的次数 */
   unsigned present_kit_skips[d3d10umd_d9present::KIT_GATE_SKIP_COUNT];
   /* 单色卷积核的宽高（D3D9Ex 的 SetConvolutionMonoKernel 记下的取值）。
    * 能力位没有报 D3DPTFILTERCAPS_CONVOLUTIONMONO，采样不使用它；记下来有两
    * 个用途：入口在核宽高合规格时返回 S_OK 而不留设备错误（卷积核是像素状态的
    * 一部分，运行时应用状态块时会重送），以及日志能看出应用设过哪一组取值。
    * 建设备整块 calloc，起点是 0（还没设过）。 */
   unsigned conv_kernel_width;
   unsigned conv_kernel_height;
   UINT render_states[256];
   UINT texture_stage_states[D3D9_TEXTURE_STAGE_COUNT][D3D9_TEXTURE_STAGE_STATE_COUNT];
   UINT texture_transform_count;
   BOOL texture_transform_count_pending;
   BOOL texture_transform_count_consumed;
   D3DMATRIX transforms[512];
   D3DDDIARG_VIEWPORTINFO viewport;
   D3DDDIARG_ZRANGE zrange;
   D3DDDIARG_WINFO winfo;
   RECT scissor_rect;
   D3DDDIARG_SETMATERIAL material;
   FLOAT clip_planes[D3D9_MAX_USER_CLIP_PLANES][4];
   HANDLE pixel_shader;
   HANDLE vertex_shader_func;
   HANDLE vertex_shader_decl;
   /* 本设备收到的着色器与状态类 DDI 调用次数（入口处计数，含随后被状态门
    * 拒绝的调用）。只用于诊断：绘制因没有着色器对被跳过时写进原因行，
    * 区分"运行时从未把绑定交给驱动"与"交过、之后被解绑或删除"。
    * 这些入口都在运行时的同一个提交线程上调用，计数不加锁。 */
   struct {
      unsigned create_vs;
      unsigned create_ps;
      unsigned create_decl;
      unsigned set_vs;
      unsigned set_ps;
      unsigned set_decl;
      unsigned set_render_state;
      unsigned set_texture;
      unsigned skipped_draws;
   } bind_calls;
   FLOAT vs_float_constants[256][4];
   INT vs_int_constants[16][4];
   BOOL vs_bool_constants[256];
   FLOAT ps_float_constants[224][4];
   INT ps_int_constants[16][4];
   BOOL ps_bool_constants[256];
   HANDLE textures[D3D9_TEXTURE_STAGE_COUNT];
   struct pipe_resource *null_textures[4];
   D3D9Resource *last_systemmem_texture;
   D3D9Resource *last_systemmem_buffer;
   HANDLE render_targets[4];
   UINT render_target_subresources[4];
   HANDLE depth_stencil;
   HANDLE index_buffer;
   const void *index_sysmem;
   UINT index_stride;
   struct {
      HANDLE vertex_buffer;
      const void *sysmem;
      UINT offset;
      UINT stride;
      UINT divider;
   } streams[16];
   struct {
      UINT flags;
      HANDLE resource;
      PALETTEENTRY entries[256];
   } palettes[256];
   struct {
      BOOL enabled;
      D3DDDI_LIGHT data;
   } lights[16];
   /* 混合、光栅化、深度模板三个 gallium 状态对象的缓存。
    * 绘制时算缓存键（D3D9StateConvert.h），键相等复用、不等重建——状态没
    * 变不再每次绘制重建再删除。对象活到拆设备（D3D9DestroyDrawState 收回），
    * 绘制结束只解绑。建设备整块 calloc，起点是"无对象＋全零键"。 */
   void *blend_state;
   d3d10umd_d9state::BlendKey blend_state_key;
   void *rasterizer_state;
   d3d10umd_d9state::RasterizerKey rasterizer_state_key;
   void *dsa_state;
   d3d10umd_d9state::DepthStencilKey dsa_state_key;
   /* POSITIONT 辅助顶点着色器的缓存。前端为已变换顶点
    *（DrawPrimitive2 一类）按视口、深度范围、像素着色器输入表与雾/COLOR0
    * 标志生成一份顶点着色器；同一组取值复用同一份 CSO，不再每笔绘制新建
    * 再删除。键与槽选择在 D3D9StateConvert.h（PositionTVsKey 一族），对象
    * 活到拆设备（D3D9DestroyDrawState 收回）。建设备整块 calloc，起点是
    * "无对象＋全零键"（num_inputs 为 0 即空槽）。 */
   void *position_t_vs[d3d10umd_d9state::POSITION_T_VS_KEY_SLOTS];
   d3d10umd_d9state::PositionTVsKey
      position_t_vs_keys[d3d10umd_d9state::POSITION_T_VS_KEY_SLOTS];
   unsigned position_t_vs_recycle;
   /* 坐标环绕几何着色器的缓存。WRAP0～15 有非零取值、图元是线段或三角形、
    * 像素着色器读的输入里有被环绕的纹理坐标时，绘制绑一个按键生成的几何
    * 着色器（键与槽选择在 D3D9Wrap.h，生成在 D3D9WrapGs.h）；同一个键复用
    * 同一份 CSO。对象活到拆设备（D3D9DestroyDrawState 收回）。建设备整块
    * calloc，起点是"无对象＋全零键"（prim_vertices 为 0 即空槽）。
    * wrap_states_set 记 16 个 WRAP 状态里有没有非零的分量掩码，
    * SetRenderState 改这些状态时更新；为假时绘制路径不看坐标环绕。 */
   void *wrap_gs[d3d10umd_d9wrap::WRAP_GS_KEY_SLOTS];
   d3d10umd_d9wrap::WrapGsKey
      wrap_gs_keys[d3d10umd_d9wrap::WRAP_GS_KEY_SLOTS];
   unsigned wrap_gs_recycle;
   bool wrap_states_set;
   /* 当前扫描主表面的记录（换模式核对用）。SetDisplayMode
    * 成功后按新主表面的分配、格式与宽高更新；任一变化记一次换模式详细日志。
    * 建设备整块 calloc，起点是 scanout_valid = false。DDI 不带刷新率，只换
    * 刷新率且分配不变时这里看不出变化。 */
   D3DKMT_HANDLE scanout_allocation;
   HANDLE scanout_resource;
   UINT scanout_width;
   UINT scanout_height;
   UINT scanout_format;
   unsigned scanout_switches;
   bool scanout_valid;
   /* 设备丢失与移除的状态（判定在 D3D9Lost.h）。三种进入
    * 方式：运行时回调回设备移除码、全屏翻页交帧失败（可恢复的丢失）、
    * pipe 的复位状态非 0（pipe->get_device_reset_status；来源可能是内核，
    * 也可能是用户态的提交失败，移除行写明）。建设备整块 calloc，
    * 起点是 DEVICE_OK。之后的入口先过 D3D9DeviceStateGate：LOST/REMOVED
    * 返回 D3DDDIERR_DEVICEREMOVED 且不再提交；LOST 在运行时 Reset 重建主表面
    * （CreateResource 带 Flags.Primary）时清除。device_state_hits 是被挡
    * 入口的计数，供"同一原因只写第一次、之后只计数"用。 */
   unsigned device_state;           /* d3d10umd_d9lost::DeviceState */
   unsigned long device_state_hr;   /* 第一次进入 LOST/REMOVED 的返回码 */
   unsigned device_state_hits;      /* 状态挡下的入口次数 */
   unsigned device_reset_rebuilds;  /* 观察到的主表面重建次数（Reset 重建） */
   /* rk3588gpu-win：pipe_context 的访问锁。
    *
    * 运行时把一批设备入口交给自己的工作线程执行（绘制与状态在这里进来），
    * 应用线程同时可以进 Lock/Unlock、释放着色器与呈现。两条线程共用同一个
    * pipe_context，而 panfrost 的绑定状态（ctx->rasterizer / blend /
    * depth_stencil / vertex / prog[]）、ralloc 上下文与描述符池都不做同步：
    * 一条线程重绑或解绑状态、释放着色器 CSO 时，另一条线程正在按这些字段发
    * 描述符。开发板读数的落点全是这些字段的读，其中 panfrost_emit_const_buf 在
    * 同一次调用里先读 ctx->prog[stage] 再在一次调用之后再读一次，后一次读到
    * 无效值（单个线程不可能改变它），据此定为跨线程改写 [推断]。
    *
    * u_blitter 的保存槽同样按上下文只有一份。panfrost 的清除与 blit
    *（clear_render_target、clear_depth_stencil、blit，D3D9 的 Clear、ColorFill、
    * DepthFill、Blt、TexBlt 与生成 mip 都走这几条）在一次 pipe 调用里依次做：
    * 保存当前绑定、入口检查、绑定自己的状态绘制矩形、按保存值恢复并把保存槽
    * 重置为占位值。两条线程的这一过程交叠时，后进来的一方刚保存完，先进来的
    * 一方恢复并重置了保存槽，后者的入口检查就断在 u_blitter.c 的
    * blitter_check_saved_vertex_states（"ctx->base.saved_vs != INVALID_PTR"）；
    * 断言关闭时则把占位值当作着色器绑回去。开发板实测：Unigine Tropics 的 Clear
    * 在运行时工作线程里断在这条检查。
    *
    * 因此凡调用 pipe 的入口都进这把锁（读整卡复位状态的入口门除外：只读一个
    * 标记）。拆设备不进锁：它最后删除这把锁，运行时此时不再调用别的入口。
    * Windows 的 CRITICAL_SECTION 同一线程可重复进入，入口之间的嵌套调用
    *（LockAsync 调 Lock、CreateResource2 调 CreateResource、TexBlt1 调 TexBlt）
    * 不会自锁。 */
   CRITICAL_SECTION pipe_lock;
   bool pipe_lock_ready;
   /* rk3588gpu-win：RK_UMD_THREADLOG=1 时记 pipe 入口换线程的行。pipe_thread_id 是
    * 上一个进锁的入口所在线程，同线程不再写；pipe_thread_switches 是换线程
    * 次数。开发板用它确认哪些入口在应用线程、哪些在运行时工作线程。 */
   DWORD pipe_thread_id;
   unsigned pipe_thread_switches;
   /* 视频格式资源的关键行计数（建方与打开方共用）：前 3 个资源各写一行布局，
    * 之后每 256 个一行。 */
   unsigned video_resource_lines;
   /* 解码设备在本设备上的视频节点上下文表（D3D9VideoDecode.cpp 拥有与解释）：
    * 一台设备每个视频节点一份上下文，第一个用该节点的解码设备建，上下文随设备，
    * 拆解码设备时不拆，DestroyDevice 拆（D3D9VideoDecodeDestroyDevice）。表为空
    * 表示还没建过解码设备。 */
   void *video_decode_nodes;
   /* 视频解码的同步与出错（D3D9VideoDecode.cpp）：设备丢失的上报按发现路径记
    * 第一次（位值见 D3D9VideoState.h 的 VideoLostPath），之后只计数。建设备
    * 整块 calloc，起点全为 0。 */
   unsigned video_lost_mask;
   unsigned video_lost_hits;
   /* 10 位输出（P010）的紧凑区转换状态（D3D9VideoResource.cpp 的
    * D3D9VideoResourceB10Convert 持有，公共层 VideoCore.h 的 VideoCoreB10）：
    * 第一次转换时建，DestroyDevice 拆。 */
   void *video_b10;
   /* 旧格式（VDPU121）原生布局的拷贝状态（D3D9 一侧的 native_copy 回调持有，
    * 公共层 VideoCore.h 的 VideoCoreNative）：第一次拷贝时建，DestroyDevice 拆。 */
   void *video_native;
};

/* rk3588gpu-win：pipe 入口换线程的日志（实现在 D3D9Common.cpp）。 */
void D3D9PipeThreadLog(D3D9Device *device, const char *entry);

/* rk3588gpu-win：pipe_lock 的作用域守卫。设备未建好时不动；建好之后同一线程可重入。
 * entry 只用于 RK_UMD_THREADLOG 的日志。 */
struct D3D9PipeLockGuard
{
   D3D9PipeLockGuard(D3D9Device *device_in, const char *entry_in)
      : device(device_in)
   {
      if (device && device->pipe_lock_ready) {
         EnterCriticalSection(&device->pipe_lock);
         D3D9PipeThreadLog(device, entry_in);
      }
   }
   ~D3D9PipeLockGuard()
   {
      if (device && device->pipe_lock_ready)
         LeaveCriticalSection(&device->pipe_lock);
   }
   D3D9PipeLockGuard(const D3D9PipeLockGuard &) = delete;
   D3D9PipeLockGuard &operator=(const D3D9PipeLockGuard &) = delete;

private:
   D3D9Device *device;
};

struct D3D9SubResource
{
   UINT width;
   UINT height;
   UINT depth;
   UINT pitch;
   UINT slice_pitch;
   size_t size;
   uint8_t *data;
   size_t data_capacity;
   bool owns_data;
   D3DKMT_HANDLE allocation;
   bool cpu_dirty;
   struct pipe_transfer *transfer;
   struct pipe_resource *readback_resource;
   bool transfer_on_readback;
   bool transfer_write;
   struct pipe_box transfer_box;
   void *transfer_map;
   struct pipe_resource *worker_upload_buffer;
   unsigned worker_upload_offset;
   unsigned worker_upload_source_offset;
   unsigned worker_upload_size;
   bool cpu_locked;
   bool cpu_lock_write;
   bool cpu_lock_packed_mips;
   /* 该子资源上的 notify-only 层数由 resource->notify_locks 里同值项的个数
    * 回答（D3D9Lock.h 的 NotifyLockQueueDepth），这里不再存"已锁"布尔。 */
   bool notify_only_write;
   bool notify_only_full_mip_chain;
};

struct D3D9Resource
{
   HANDLE runtime_handle;
   D3DDDIFORMAT format;
   D3DDDI_POOL pool;
   D3DDDI_RESOURCEFLAGS flags;
   UINT priority;
   UINT surf_count;
   UINT mip_levels;
   struct pipe_resource *pipe_resource;
   D3D9SubResource *surfaces;
   UINT notify_lock_mip_cursor;
   /* 待完成的 notify-only 锁子资源，先进先出（D3D9Lock.h 的
    * NotifyLockQueue）。运行时把几级 mip 的锁都报成子资源 0，几次锁可以先
    * 攒起来、解锁在后，只记一个子资源时后一次解锁会找不到活动锁。 */
   d3d10umd_d9lock::NotifyLockQueue notify_locks;
   bool managed_upload_complete;
   bool autogen_mipmap_dirty;
   struct pipe_resource *managed_default_pipe_resource;
   struct pipe_resource *managed_source_pipe_resource;
   D3D9Resource *managed_default_resource;
   D3D9Resource *managed_source_resource;
   UINT managed_source_base_level;
   /* 分配由前端自建并挂运行时资源（两级私有数据）的表面。
    * 销毁前要先 flush：BO 最后一次放会按 hResource 发 Deallocate2，运行时
    * 资源句柄在 DestroyResource 返回后失效。 */
   bool own_allocation;
   /* 分配 CPU 映射不了：自建的主表面（D3D9Alloc.h 的 alloc_cpu_invisible），
    * 或打开的分配（open_cpu_invisible：分配级私有标志表明映射不了，或依据
    * 定不下）。对它的拷贝、读回、Lock 与上传都经 GPU blit 与
    * 线性暂存资源中转，不映射它本身。 */
   bool cpu_invisible;
   /* CreateResource2 带 UserMemory 建的资源：子资源的 data 指向程序的内存
    * （不归驱动释放，行距按程序给的），不建 gallium 资源，所有拷贝与 Lock
    * 都直接读写这块内存（D3D9UserMem.h）。 */
   bool user_memory;
   /* 四种视频格式（NV12、P010、YUY2、AYUV）的布局与平面别名（D3D9VideoState.h
    * 的布局函数、D3D9VideoResource.cpp 建与放）。一资源一份分配、每平面一个
    * 别名；子资源数即层数，子资源号即层号。非视频格式的资源为空。 */
   struct D3D9VideoSurface *video;
   /* 视频格式以外的表面当视频处理的输入（DXVA2 的 RGB 子流、DXVA-HD 的 RGB 输入）
    * 时的分量视图：每个子资源一组（surf_count 项），第一次用到时建
    * （D3D9VideoProcess.cpp），资源释放时放（D3D9VideoRgbChannelsRelease）。
    * vp_rgb_pipe 是建它们的上下文。没有当过输入的资源为空。 */
   struct VideoCoreVpChannels *vp_rgb_channels;
   struct pipe_context *vp_rgb_pipe;
};

/* 某个子资源上还有没有 notify-only 锁，也就是队列里同值项是否非 0。层数由
 * D3D9Lock.h 的 NotifyLockQueueDepth 回答，驱动不另存"已锁"布尔：嵌套、先进
 * 先出与越界多解都只由这一份记录回答。 */
static inline bool
D3D9SubResourceNotifyLocked(const D3D9Resource *resource, UINT subresource_index)
{
   return resource &&
      d3d10umd_d9lock::NotifyLockQueueDepth(&resource->notify_locks,
                                            subresource_index) > 0;
}

static inline UINT
D3D9PipeMipLevel(const D3D9Resource *resource, UINT subresource_index)
{
   const UINT mip_levels = resource && resource->mip_levels ?
      resource->mip_levels : 1;
   return subresource_index % mip_levels;
}

static inline UINT
D3D9PipeLayer(const D3D9Resource *resource, UINT subresource_index)
{
   if (!resource)
      return 0;

   if (!resource->flags.CubeMap &&
       (!resource->pipe_resource || resource->pipe_resource->array_size <= 1))
      return 0;

   const UINT mip_levels = resource->mip_levels ? resource->mip_levels : 1;
   return subresource_index / mip_levels;
}

static inline void
D3D9MarkAutogenMipmapsDirty(D3D9Resource *resource, UINT subresource_index)
{
   if (!resource || !resource->flags.AutogenMipmap ||
       D3D9PipeMipLevel(resource, subresource_index) != 0)
      return;

   resource->autogen_mipmap_dirty = true;
}

enum D3D9ObjectKind
{
   D3D9_OBJECT_SHADER,
   D3D9_OBJECT_VERTEX_DECL,
   D3D9_OBJECT_QUERY,
   /* DXVA2 解码设备。私有区是 D3D9VideoDecode.cpp 的 D3D9DecodeDevice
    * （payload 放在 D3D9Object::data）。 */
   D3D9_OBJECT_DECODE_DEVICE,
   /* DXVA2 视频处理设备。私有区是 D3D9VideoProcess.cpp 的
    * D3D9VideoProcessDevice（payload 放在 D3D9Object::data）。 */
   D3D9_OBJECT_VIDEO_PROCESS,
   /* DXVA-HD 处理器。私有区是 D3D9VideoProcess.cpp 的 D3D9VideoHdProcessor
    * （payload 放在 D3D9Object::data）。与 DXVA2 视频处理设备分开两类，入口按
    * 类别认句柄。 */
   D3D9_OBJECT_DXVAHD_PROCESSOR,
};

/* 查询对象的 gallium 私有数据，经 D3D9CreateObject 的
 * payload 存在 D3D9Object::data 里（D3D9Query.cpp 强转访问）。
 * handle：gallium 查询；EVENT 也建（GPU_FINISHED 的 end_query 在 panfrost
 *   是空操作，与 D3D10/11 前端同款，完成判定走下面的 fence）。
 * fence：EVENT 在 IssueQuery(End) 时 flush（PIPE_FLUSH_ASYNC）拿到的栅栏，
 *   GetQueryData 用 0 超时轮询它判完成，不阻塞。 */
struct D3D9QueryData
{
   struct pipe_query *handle;
   struct pipe_fence_handle *fence;
};

struct nine_range;

/* 顶点着色器翻译结果的缓存变体。一个着色器对象同时留几份按
 * 翻译键分开的结果——同一个顶点着色器在 POSITIONT 的全屏后勤绘制与 POSITION
 * 的场景网格之间交替使用，只留一份时每次切换都要删掉再新建 CSO，panfrost 会
 * 连带重编整份顶点着色器与它的软件变体（开发板实测每秒 2～4 帧）。当前在用
 * 的那一份仍放在 D3D9Object 的 translated_vs_* 字段里，本结构只装其余变体。 */
struct D3D9TranslatedVsVariant
{
   UINT key;
   void *cso;
   unsigned const_used_size;
   unsigned *const_ranges;
   struct nine_range *lconstf_ranges;
   float *lconstf_data;
   bool outputs_point_size;
   uint16_t input_map[PIPE_MAX_ATTRIBS];
   uint8_t num_inputs;
   uint16_t sampler_mask;
   uint8_t sampler_targets[4];
   /* 翻译时用的像素着色器换槽表（D3D9Varying.h），与 key 一起定变体 */
   struct d3d9_varying_map varying_map;
};

/* 像素着色器翻译结果的缓存变体。像素着色器此前没有变体槽，
 * 键一变就重翻、删掉旧 CSO 再建新的；开发板实测同一个场景像素着色器按 alpha
 * 测试开关每帧切换一次，每次约 7.7 ms。本结构装其余变体，当前在用的那一份
 * 仍放在 D3D9Object 的 translated_ps_* 字段里。 */
struct D3D9TranslatedPsVariant
{
   d3d10umd_d9state::PixelShaderTranslateKey key;
   void *cso;
   unsigned const_used_size;
   unsigned *const_ranges;
   struct nine_range *lconstf_ranges;
   float *lconstf_data;
   bool uses_face;
   uint16_t input_map[PIPE_MAX_ATTRIBS];
   uint8_t num_inputs;
   uint16_t input_texcoord_mask;
   uint8_t input_color_mask;
   uint16_t sampler_mask;
   uint8_t sampler_targets[16];
   struct d3d9_varying_map varying_map;
};

struct D3D9Object
{
   D3D9ObjectKind kind;
   void *translated_vs_cso;
   UINT translated_vs_key;
   unsigned translated_vs_const_used_size;
   unsigned *translated_vs_const_ranges;
   struct nine_range *translated_vs_lconstf_ranges;
   float *translated_vs_lconstf_data;
   bool translated_vs_outputs_point_size;
   uint16_t translated_vs_input_map[PIPE_MAX_ATTRIBS];
   uint8_t translated_vs_num_inputs;
   uint16_t translated_vs_sampler_mask;
   uint8_t translated_vs_sampler_targets[4];
   /* 当前这份翻译按哪张像素着色器换槽表换的 GENERIC 槽（D3D9Varying.h）。换像素
    * 着色器后表不同时按表重选变体。 */
   struct d3d9_varying_map translated_vs_varying_map;
   /* 其余翻译变体与它们的键（空槽的键是 VS_KEY_EMPTY），槽号由
    * d3d10umd_d9state::VertexShaderVariantSlot 选；命中还要求换槽表相同。 */
   struct D3D9TranslatedVsVariant
      *vs_variants[d3d10umd_d9state::VS_KEY_SLOTS];
   UINT vs_variant_keys[d3d10umd_d9state::VS_KEY_SLOTS];
   unsigned vs_variant_recycle;
   void *translated_ps_cso;
   UINT translated_ps_key;
   /* alpha 测试的翻译键位段（AlphaTestKeyBits）：translated_ps_key
    * 的低位被雾/投影/着色/ps1x 采样类型占满，alpha 位段单独存一份，与
    * translated_ps_key 一同比较，变化触发重翻。 */
   UINT translated_ps_alpha_key;
   uint64_t translated_ps_sampler_type_overrides;
   uint16_t translated_ps_sampler_type_override_mask;
   uint16_t translated_ps_fetch4;
   uint16_t translated_ps_fetch4_ati1;
   uint16_t translated_ps_fetch4_projected_fallback;
   unsigned translated_ps_const_used_size;
   unsigned *translated_ps_const_ranges;
   struct nine_range *translated_ps_lconstf_ranges;
   float *translated_ps_lconstf_data;
   bool translated_ps_uses_face;
   uint16_t translated_ps_input_map[PIPE_MAX_ATTRIBS];
   uint8_t translated_ps_num_inputs;
   uint16_t translated_ps_input_texcoord_mask;
   uint8_t translated_ps_input_color_mask;
   uint16_t translated_ps_sampler_mask;
   uint8_t translated_ps_sampler_targets[16];
   /* 本像素着色器 GENERIC 输入的换槽表（D3D9Varying.h），由翻译填出；顶点着色器与
    * 前端生成的着色器按它换输出的槽 */
   struct d3d9_varying_map translated_ps_varying_map;
   /* 其余像素着色器变体与它们的键（空槽的 occupied 为 0），槽号由
    * d3d10umd_d9state::PixelShaderVariantSlot 选。 */
   struct D3D9TranslatedPsVariant
      *ps_variants[d3d10umd_d9state::PS_KEY_SLOTS];
   d3d10umd_d9state::PixelShaderTranslateKey
      ps_variant_keys[d3d10umd_d9state::PS_KEY_SLOTS];
   unsigned ps_variant_recycle;
   /* 运行时代转（$FF）识别日志每个着色器对象只写一次：重翻译不重写，
    * 日志与单测按这条行对账。 */
   bool logged_runtime_ff;
   D3DDDIQUERYTYPE query_type;
   size_t size;
   uint8_t data[1];
};

static constexpr D3DDDIFORMAT
D3D9FourCC(char a, char b, char c, char d)
{
   return (D3DDDIFORMAT)((uint32_t)(uint8_t)a |
                         ((uint32_t)(uint8_t)b << 8) |
                         ((uint32_t)(uint8_t)c << 16) |
                         ((uint32_t)(uint8_t)d << 24));
}

static constexpr D3DDDIFORMAT D3D9_FMT_X4R4G4B4 = (D3DDDIFORMAT)30;
static constexpr D3DDDIFORMAT D3D9_FMT_A2B10G10R10 = (D3DDDIFORMAT)31;
static constexpr D3DDDIFORMAT D3D9_FMT_G16R16 = (D3DDDIFORMAT)34;
static constexpr D3DDDIFORMAT D3D9_FMT_A16B16G16R16 = (D3DDDIFORMAT)36;
static constexpr D3DDDIFORMAT D3D9_FMT_A8P8 = (D3DDDIFORMAT)40;
static constexpr D3DDDIFORMAT D3D9_FMT_P8 = (D3DDDIFORMAT)41;
static constexpr D3DDDIFORMAT D3D9_FMT_L8 = (D3DDDIFORMAT)50;
static constexpr D3DDDIFORMAT D3D9_FMT_A8L8 = (D3DDDIFORMAT)51;
static constexpr D3DDDIFORMAT D3D9_FMT_G8R8 = (D3DDDIFORMAT)91;
static constexpr D3DDDIFORMAT D3D9_FMT_R8 = (D3DDDIFORMAT)92;
static constexpr D3DDDIFORMAT D3D9_FMT_D16_LOCKABLE = (D3DDDIFORMAT)70;
static constexpr D3DDDIFORMAT D3D9_FMT_L16 = (D3DDDIFORMAT)81;
static constexpr D3DDDIFORMAT D3D9_FMT_D32F_LOCKABLE = (D3DDDIFORMAT)82;
static constexpr D3DDDIFORMAT D3D9_FMT_Q16W16V16U16 = (D3DDDIFORMAT)110;
static constexpr D3DDDIFORMAT D3D9_FMT_R16F = (D3DDDIFORMAT)111;
static constexpr D3DDDIFORMAT D3D9_FMT_G16R16F = (D3DDDIFORMAT)112;
static constexpr D3DDDIFORMAT D3D9_FMT_A16B16G16R16F = (D3DDDIFORMAT)113;
static constexpr D3DDDIFORMAT D3D9_FMT_R32F = (D3DDDIFORMAT)114;
static constexpr D3DDDIFORMAT D3D9_FMT_G32R32F = (D3DDDIFORMAT)115;
static constexpr D3DDDIFORMAT D3D9_FMT_A32B32G32R32F = (D3DDDIFORMAT)116;
static constexpr D3DDDIFORMAT D3D9_FMT_V8U8 = (D3DDDIFORMAT)60;
static constexpr D3DDDIFORMAT D3D9_FMT_Q8W8V8U8 = (D3DDDIFORMAT)63;
static constexpr D3DDDIFORMAT D3D9_FMT_V16U16 = (D3DDDIFORMAT)64;
static constexpr D3DDDIFORMAT D3D9_FMT_DXT1 = D3D9FourCC('D', 'X', 'T', '1');
static constexpr D3DDDIFORMAT D3D9_FMT_DXT2 = D3D9FourCC('D', 'X', 'T', '2');
static constexpr D3DDDIFORMAT D3D9_FMT_DXT3 = D3D9FourCC('D', 'X', 'T', '3');
static constexpr D3DDDIFORMAT D3D9_FMT_DXT4 = D3D9FourCC('D', 'X', 'T', '4');
static constexpr D3DDDIFORMAT D3D9_FMT_DXT5 = D3D9FourCC('D', 'X', 'T', '5');
static constexpr D3DDDIFORMAT D3D9_FMT_ATI1 = D3D9FourCC('A', 'T', 'I', '1');
static constexpr D3DDDIFORMAT D3D9_FMT_DF16 = D3D9FourCC('D', 'F', '1', '6');
static constexpr D3DDDIFORMAT D3D9_FMT_DF24 = D3D9FourCC('D', 'F', '2', '4');
static constexpr D3DDDIFORMAT D3D9_FMT_INTZ = D3D9FourCC('I', 'N', 'T', 'Z');
static constexpr D3DDDIFORMAT D3D9_FMT_AYUV = D3D9FourCC('A', 'Y', 'U', 'V');
static constexpr D3DDDIFORMAT D3D9_FMT_YUY2 = D3D9FourCC('Y', 'U', 'Y', '2');
/* 解码目标与 10 位解码目标的 FOURCC。D3DDDIFORMAT 枚举里没有这两个名字，
 * 值与 D3D9VideoCaps.h 的 FMT_NV12 / FMT_P010 相同（D3D9Adapter.cpp 用
 * static_assert 核对）；写在这里是为了 switch 标签用得上枚举类型的常量。 */
static constexpr D3DDDIFORMAT D3D9_FMT_NV12 = D3D9FourCC('N', 'V', '1', '2');
static constexpr D3DDDIFORMAT D3D9_FMT_P010 = D3D9FourCC('P', '0', '1', '0');
static constexpr D3DDDI_POOL D3D9_POOL_STAGINGMEM = (D3DDDI_POOL)5;

static inline bool
D3D9ResourceUsesCpuBufferStorage(const D3D9Resource *resource)
{
   return resource &&
      (resource->flags.VertexBuffer || resource->flags.IndexBuffer) &&
      (resource->pool == D3DDDIPOOL_SYSTEMMEM ||
       resource->pool == D3D9_POOL_STAGINGMEM ||
       resource->flags.MightDrawFromLocked);
}

void D3D9Tracef(const char *format, ...);
void D3D9Warnf(const char *format, ...);
void D3D9WarnOncef(volatile LONG *logged, const char *format, ...);
D3D9Resource *D3D9CastResource(HANDLE resource);
D3D9SubResource *D3D9GetSubResource(HANDLE resource_handle,
                                    UINT subresource_index);
bool D3D9UploadSubResource(D3D9Device *device, D3D9Resource *resource,
                           UINT subresource_index);
D3D9Object *D3D9CreateObject(D3D9ObjectKind kind, size_t payload_size,
                             const void *payload);
bool D3D9CheckConstantRange(UINT reg, UINT count, UINT max_count);
void D3D9SetIdentityMatrix(D3DMATRIX *matrix);
void D3D9MatrixMultiply(D3DMATRIX *dst, const D3DMATRIX *a,
                        const D3DMATRIX *b);
/* 填设备函数表；driver_version 是本适配器报给运行时的 DriverVersion（定
 * 旧入口留不留空）。回运行时整表校验的违规位（0 = 合规，D3D9FuncTable.h）。 */
unsigned D3D9FillDeviceFuncs(D3DDDI_DEVICEFUNCS *funcs, UINT driver_version);
/* 查询四入口在 D3D9Query.cpp。
 * 处置表 D3D9_DEVICE_FUNCS 的 REAL 项在 D3D9State.cpp 填表，名字要在这
 * 可见。 */
HRESULT APIENTRY D3D9CreateQuery(HANDLE hDevice, D3DDDIARG_CREATEQUERY *data);
HRESULT APIENTRY D3D9DestroyQuery(HANDLE hDevice, const HANDLE query);
HRESULT APIENTRY D3D9IssueQuery(HANDLE hDevice,
                                const D3DDDIARG_ISSUEQUERY *data);
HRESULT APIENTRY D3D9GetQueryData(HANDLE hDevice,
                                  const D3DDDIARG_GETQUERYDATA *data);
/* DestroyDevice 拆完 pipe（运行时上下文随之销毁、内核释放登记）
 * 之后调，收回拷贝程序并写本设备的交帧汇总行。D3D9Resource.cpp 定义。 */
void D3D9PresentKitRelease(D3D9Device *device);

/* 呈现计数：D3D9PresentToRuntime 每交一帧到 pfnPresentCb 累加，前 10 次与之后
 * 每 256 次写一行；DestroyDevice 调本函数写最终值，并把销毁时刻的设备状态
 * （D3D9Lost.h 的 DeviceStateName：ok、lost、removed）写在退出追踪行的行首。
 * D3D9Resource.cpp 定义。 */
void D3D9PresentCountFinal(const char *device_state);

/* 设备状态门与状态记录（D3D9State.cpp 定义，判定在
 * D3D9Lost.h）。各入口在检查完 hDevice 非空之后调 D3D9DeviceStateGate：
 * 命中 LOST/REMOVED 时返回 D3DDDIERR_DEVICEREMOVED、不提交；同时在这里轮询
 * pipe->get_device_reset_status，把非 0 的复位状态记成移除（移除行写出
 * panfrost 记下的来源与最近一次提交失败的原因）。allow_lost 只给运行时
 * Reset 重建要用的入口（CreateResource/OpenResource/CreateResource2/
 * SetDisplayMode）。D3D9DeviceRecordCallback 在运行时回调返回失败后调，
 * 按返回码与是否全屏翻页推进状态；D3D9DeviceObserveResetRebuild 在新主表面
 * 建出后调，清可恢复的丢失并作废扫描记录。 */
HRESULT D3D9DeviceStateGate(D3D9Device *device, bool allow_lost,
                            const char *entry);
void D3D9DeviceRecordCallback(D3D9Device *device, HRESULT hr,
                              bool fullscreen_flip, const char *source);
void D3D9DeviceObserveResetRebuild(D3D9Device *device, HANDLE resource,
                                   UINT format, UINT width, UINT height);
/* 提交失败后再查一次设备状态：整卡复位常常在失败的这一条入口上才被
 * panfrost 记为 reset_status；查到就把返回码换成 D3DDDIERR_DEVICEREMOVED。 */
HRESULT D3D9DeviceFailureResult(D3D9Device *device, HRESULT failure,
                                const char *entry);

/* 入口门的两个短宏：普通入口在 LOST/REMOVED 下都挡；Reset 重建会走的入口
 * （资源创建、OpenResource、SetDisplayMode）在 LOST 下放行。检查完 hDevice
 * 非空之后用；命中时直接返回 D3DDDIERR_DEVICEREMOVED。 */
#define D3D9_STATE_GATE(device, entry) \
   do { \
      const HRESULT d3d9_gate_hr = \
         D3D9DeviceStateGate((device), false, (entry)); \
      if (FAILED(d3d9_gate_hr)) \
         return d3d9_gate_hr; \
   } while (0)
#define D3D9_STATE_GATE_ALLOW_LOST(device, entry) \
   do { \
      const HRESULT d3d9_gate_hr = \
         D3D9DeviceStateGate((device), true, (entry)); \
      if (FAILED(d3d9_gate_hr)) \
         return d3d9_gate_hr; \
   } while (0)

HRESULT APIENTRY D3D9SetPriority(HANDLE hDevice,
                                 const D3DDDIARG_SETPRIORITY *data);
HRESULT APIENTRY D3D9VolBlt(HANDLE hDevice,
                            const D3DDDIARG_VOLUMEBLT *data);
HRESULT APIENTRY D3D9BufBlt(HANDLE hDevice,
                            const D3DDDIARG_BUFFERBLT *data);
HRESULT APIENTRY D3D9TexBlt(HANDLE hDevice, const D3DDDIARG_TEXBLT *data);
#if D3D9_UMD_COMPILED_VERSION >= 0x3004
HRESULT APIENTRY D3D9VolBlt1(HANDLE hDevice,
                             const D3DDDIARG_VOLUMEBLT1 *data);
HRESULT APIENTRY D3D9BufBlt1(HANDLE hDevice,
                             const D3DDDIARG_BUFFERBLT1 *data);
HRESULT APIENTRY D3D9TexBlt1(HANDLE hDevice, const D3DDDIARG_TEXBLT1 *data);
#endif
HRESULT APIENTRY D3D9SetRenderTarget(HANDLE hDevice,
                                     const D3DDDIARG_SETRENDERTARGET *data);
HRESULT APIENTRY D3D9SetDepthStencil(HANDLE hDevice,
                                     const D3DDDIARG_SETDEPTHSTENCIL *data);
HRESULT APIENTRY D3D9CreateResource(HANDLE hDevice,
                                    D3DDDIARG_CREATERESOURCE *data);
/* WIN8 块的让出、收回与 CreateResource2（在处置表
 * 里；定义在 D3D9Resource.cpp）。旧档编译时随
 * 高档块一起收起。 */
#if D3D9_UMD_COMPILED_VERSION >= 0x3004
HRESULT APIENTRY D3D9OfferResources(HANDLE hDevice,
                                    const D3DDDIARG_OFFERRESOURCES *data);
HRESULT APIENTRY D3D9ReclaimResources(HANDLE hDevice,
                                      const D3DDDIARG_RECLAIMRESOURCES *data);
HRESULT APIENTRY D3D9CreateResource2(HANDLE hDevice,
                                     D3DDDIARG_CREATERESOURCE2 *data);
/* 丢弃（系统在 LockAsync 给出改名分配之前或之后发来的提示；定义在
 * D3D9Resource.cpp）。判定在 D3D9ResOpt.h 的 DiscardRangeOk，收下不做、
 * 返回 S_OK。 */
HRESULT APIENTRY D3D9Discard(HANDLE hDevice,
                             const D3DDDIARG_DISCARD *data);
#endif
HRESULT APIENTRY D3D9OpenResource(HANDLE hDevice,
                                  D3DDDIARG_OPENRESOURCE *data);
HRESULT APIENTRY D3D9Lock(HANDLE hDevice, D3DDDIARG_LOCK *data);
HRESULT APIENTRY D3D9Unlock(HANDLE hDevice, const D3DDDIARG_UNLOCK *data);
HRESULT APIENTRY D3D9LockAsync(HANDLE hDevice, D3DDDIARG_LOCKASYNC *data);
HRESULT APIENTRY D3D9UnlockAsync(HANDLE hDevice,
                                 const D3DDDIARG_UNLOCKASYNC *data);
/* Rename（LockAsync 返回 cookie 后运行时的通知；定义在
 * D3D9Resource.cpp，判定在 D3D9Lock.h 的 PlanRename）。 */
HRESULT APIENTRY D3D9Rename(HANDLE hDevice, const D3DDDIARG_RENAME *data);
HRESULT APIENTRY D3D9GetPitch(HANDLE hDevice, D3DDDIARG_GETPITCH *data);
HRESULT APIENTRY D3D9ResolveSharedResource(
   HANDLE hDevice, const D3DDDIARG_RESOLVESHAREDRESOURCE *data);
HRESULT APIENTRY D3D9QueryResourceResidency(
   HANDLE hDevice, const D3DDDIARG_QUERYRESOURCERESIDENCY *data);
HRESULT APIENTRY D3D9GetCaptureAllocationHandle(
   HANDLE hDevice, D3DDDIARG_GETCAPTUREALLOCATIONHANDLE *data);
HRESULT APIENTRY D3D9CaptureToSysMem(HANDLE hDevice,
                                     const D3DDDIARG_CAPTURETOSYSMEM *data);
HRESULT APIENTRY D3D9Blt(HANDLE hDevice, const D3DDDIARG_BLT *data);
HRESULT APIENTRY D3D9ColorFill(HANDLE hDevice,
                               const D3DDDIARG_COLORFILL *data);
HRESULT APIENTRY D3D9DepthFill(HANDLE hDevice,
                               const D3DDDIARG_DEPTHFILL *data);
HRESULT APIENTRY D3D9Present(HANDLE hDevice, const D3DDDIARG_PRESENT *data);
/* WDDM1_3 块的 Present1 与 Flush1（定义在 D3D9Resource.cpp）。
 * 旧档编译时随高档块一起收起。 */
#if D3D9_UMD_COMPILED_VERSION >= 0x4002
HRESULT APIENTRY D3D9Present1(HANDLE hDevice,
                              const D3DDDIARG_PRESENT1 *data);
HRESULT APIENTRY D3D9Flush1(HANDLE hDevice, UINT flush_flags);
/* 系统内存上传（WDDM1_3 块；定义在 D3D9Resource.cpp）。判定在 D3D9ResOpt.h
 * 的 UpdateUpPlan，写入走 texture_subdata / buffer_subdata 或纯 CPU 资源的
 * 系统内存。 */
HRESULT APIENTRY D3D9UpdateSubresourceUP(
   HANDLE hDevice, const D3DDDIARG_UPDATESUBRESOURCEUP *data);
#endif

/* 多平面叠加与直接翻转的入口（定义在 D3D9Mpo.cpp）：处置表里
 * CheckDirectFlipSupport、CheckMultiPlaneOverlaySupport 与
 * PresentMultiPlaneOverlay 在 WIN8 块、CheckPresentDurationSupport 在 WDDM1_3
 * 块。GetCaps 的类型 47、49 的回答也在同一文件，D3D9Adapter.cpp 的 switch 调
 * 这两个函数。 */
#if D3D9_UMD_COMPILED_VERSION >= 0x3004
HRESULT APIENTRY D3D9CheckDirectFlipSupport(
   HANDLE hDevice, D3DDDIARG_CHECKDIRECTFLIPSUPPORT *data);
HRESULT APIENTRY D3D9CheckMultiPlaneOverlaySupport(
   HANDLE hDevice, D3DDDIARG_CHECKMULTIPLANEOVERLAYSUPPORT *data);
HRESULT APIENTRY D3D9PresentMultiPlaneOverlay(
   HANDLE hDevice, const D3DDDIARG_PRESENTMULTIPLANEOVERLAY *data);
HRESULT D3D9MpoCapsQuery(const D3DDDIARG_GETCAPS *data);
#endif
#if D3D9_UMD_COMPILED_VERSION >= 0x4002
HRESULT APIENTRY D3D9CheckPresentDurationSupport(
   HANDLE hDevice, D3DDDIARG_CHECKPRESENTDURATIONSUPPORT *data);
HRESULT D3D9MpoGroupCapsQuery(const D3DDDIARG_GETCAPS *data);
#endif

HRESULT APIENTRY D3D9Clear(HANDLE hDevice, const D3DDDIARG_CLEAR *data,
                           UINT rect_count, const RECT *rects);
/* 单色卷积核与按位合成（D3D9Ex 的两个可选入口；定义在 D3D9Resource.cpp）。
 * 判定在 D3D9ResOpt.h。卷积核收下记录、返回 S_OK；按位合成核对后写原因回
 * E_NOTIMPL（本驱动不报 D3DFMT_A1）。 */
HRESULT APIENTRY D3D9SetConvolutionKernelMono(
   HANDLE hDevice, const D3DDDIARG_SETCONVOLUTIONKERNELMONO *data);
HRESULT APIENTRY D3D9ComposeRects(HANDLE hDevice,
                                  const D3DDDIARG_COMPOSERECTS *data);
HRESULT APIENTRY D3D9DestroyResource(HANDLE hDevice, HANDLE resource);
HRESULT APIENTRY D3D9DrawPrimitive(HANDLE hDevice,
                                   const D3DDDIARG_DRAWPRIMITIVE *data,
                                   const UINT *indices);
HRESULT APIENTRY D3D9DrawIndexedPrimitive(
   HANDLE hDevice, const D3DDDIARG_DRAWINDEXEDPRIMITIVE *data);
HRESULT APIENTRY D3D9DrawPrimitive2(HANDLE hDevice,
                                    const D3DDDIARG_DRAWPRIMITIVE2 *data);
HRESULT APIENTRY D3D9DrawIndexedPrimitive2(
   HANDLE hDevice, const D3DDDIARG_DRAWINDEXEDPRIMITIVE2 *data,
   UINT index_size, const void *indices, const UINT *index_remap);
void D3D9DestroyDrawState(D3D9Device *device);
