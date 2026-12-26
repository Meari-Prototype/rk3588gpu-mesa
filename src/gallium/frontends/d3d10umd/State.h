/**************************************************************************
 *
 * Copyright 2012-2021 VMware, Inc.
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sub license, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
 * THE COPYRIGHT HOLDERS, AUTHORS AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 **************************************************************************/

/*
 * State.h --
 *    State declarations.
 */


#include "DriverIncludes.h"
#include "DeviceLock.h"       /* 设备锁、加锁的转发与原表副本（Device 的成员） */
#include "UmdPolicy.h"        /* 运行时着色器缓存会话的状态与切换（纯逻辑） */
#include "FlLimitCheck.h"     /* 适配器的功能等级结论（LevelDecision） */
#include "ShaderTGSI_uav.h"   /* 计数器映射表的项数与未用标记 */
#include "SharedSync.h"       /* 每设备的 DONOTWAIT 排包状态与屏障累计（Device 的成员） */
#include "util/u_hash_table.h"
#include "cso_cache/cso_context.h"

/* D3D10.1 DDI 编译进来（上报与否在运行时由回退开关决定，见
 * Adapter::fl101）；MSAA 只对 10.1 接口建的设备上报（Device::fl101），10.0 设备
 * 不报。
 * 11.x 的 DDI 也编译进来（CreateDevice 收 D3D11.0/11.1 接口并填
 * 11.1 函数表，见 Device.cpp），收不收在运行时由 RK_UMD_D3D11 开关定
 * （Adapter::d3d11），编译期宏不管 11.x。SUPPORT_D3D11 保持 0：它只管
 * OpenAdapter10（legacy 入口）的编译期收不收——现代运行时都走 OpenAdapter10_2
 * （Interface 按 MSDN 忽略），legacy 入口不收 11.x。 */
#define SUPPORT_D3D10_1 1
#define SUPPORT_D3D11 0


struct Adapter
{
   /* 适配器只记运行时身份：hRTAdapter = OPENADAPTER.hRTAdapter.handle
    * （panfrost 建 dev 的 pfnEscapeCb 首参）+ 回调表副本。各设备的 xctx
    * 指向这份副本：CloseAdapter 之前该适配器上的设备都已 DestroyDevice
    * （learn CloseAdapter(D3D10) Remarks）。 */
   void *hRTAdapter;
   D3DDDI_ADAPTERCALLBACKS AdapterCallbacks;
   /* 本次 OpenAdapter 时回退开关的答案（true = 报 10.0 + 10.1 DDI）。
    * GetSupportedVersions / GetCaps / CreateDevice 都看它，一个适配器内口径一致。 */
   bool fl101;
   /* 功能等级与屏种类的结论，Adapter.cpp 的 AdapterDecideLevels 在打开适配器时与
    * GetSupportedVersions 重读注册表之后各算一次；GetSupportedVersions、GetCaps 与
    * CreateDevice 只读这里，一个适配器内口径一致。进程内改环境变量或建删开关文件
    * 后，重开适配器才生效。
    *   d3d11        D3D11.1 接口开关 RK_UMD_D3D11 开着（报并收 11.1 起的接口）；
    *   fl11_test    功能等级测试开关 RK_UMD_FL11；
    *   ddi_limit    接口档上限 RK_UMD_DDI（d3d10umd_policy::DdiLimit）；
    *   level_cap / level_source  两个关闭开关给的上限与起作用的那一处；
    *   level        预核、模式、最终最高档与报告的档（FlLimitCheck.h 的
    *                DecideLevels）；
    *   screen_kind  屏种类（UmdPolicy.h 的 ScreenKind）；
    *   rk_gs        几何着色器模拟开着（RK_GS 不为 "0"）。 */
   bool d3d11;
   bool fl11_test;
   unsigned ddi_limit;
   unsigned level_cap;
   unsigned level_source;
   d3d10umd_flcheck::LevelDecision level;
   unsigned screen_kind;
   bool rk_gs;
   /* 回退开关的第四处来源：适配器键的 REG_DWORD RK_UMD_FL100。打开适配器时读一次
    * （OpenAdapter10 / OpenAdapter10_2），GetSupportedVersions 在打开时收到
    * D3DDDIERR_INVALIDHANDLE 的情况下再读一次（每个适配器一次）。开关链
    *（X3Smoke.h）的读取函数收 fl100_registry 作参数，不读进程级的值。
    *   fl100_registry      d3d10umd_policy::RegSwitchState；
    *   fl100_registry_why  d3d10umd_policy::RegSwitchWhy（判要不要再读一次）；
    *   fl100_reread_done   已经再读过一次。 */
   unsigned fl100_registry;
   unsigned fl100_registry_why;
   bool fl100_reread_done;
   /* 视频节点映射：打开适配器时在认出本 GPU 的那一次枚举里查节点元数据得到
    * （Adapter.cpp 的半虚拟化识别一节）。内核的节点表在启动 GPU 设备时定下，重启
    * GPU 设备时运行时会重新打开适配器。判定与汇总行的拼法在 VideoCaps.h（本头不
    * 包含它，按原值存）：
    *   video_nodes_read     发过查询（认出了本 GPU）；为假时其余项为 0，原因在
    *                        video_nodes_why；
    *   video_node_ordinal   下标 = 单元号 - 1（VideoCaps.h 的 VideoUnit，八个单元；
    *                        单元 6 是编码单元、用户态不用，单元 7 是 RGA3、单元 8
    *                        是 IEP2），0 = 没有该单元的节点；
    *   video_nodes_queried  答复了的视频节点个数；
    *   video_nodes_stop_nt  停下的那一次查询的返回值。 */
   bool video_nodes_read;
   unsigned video_node_ordinal[8];
   unsigned video_nodes_queried;
   unsigned video_nodes_stop_nt;
   char video_nodes_why[128];
};


static inline Adapter *
CastAdapter(D3D10DDI_HADAPTER hAdapter)
{
   return static_cast<Adapter *>(hAdapter.pDrvPrivate);
}

struct Shader
{
   void *handle;
   uint type;
   struct pipe_shader_state state;
   unsigned output_mapping[PIPE_MAX_SHADER_OUTPUTS];
   /* SM 4.1 的 sampleinfo / samplepos 用了 rasterizer（读常量缓冲
    * D3D10UMD_RASTER_CB_SLOT，ShaderParse.h）：绑这个着色器时把该槽接上 */
   bool uses_raster_cb;
   /* 不带几何着色器的流输出（CreateGeometryShaderWithStreamOutput 收到
    * 空字节码或 VS 字节码，ANGLE 的变换反馈；运行时对 ds_5_0 建的这种对象同样传入
    * 空字节码）。so_only 的 GS 不建 pipe 着色器，state.stream_output 的
    * register_index 是 D3D 输出寄存器号；绘制时按当时作为来源的那一级（绑着域着色器时是
    * 域，否则是 VS）换成 TGSI 输出号，另建一份"VS + 流输出"绑在顶点槽或"域 + 流输出"
    * 绑在几何槽（ShaderResolveStreamOutVs）。
    * so_serial：全进程唯一、非 0（对象地址会被复用，VS 的缓存按它认 GS）。 */
   bool so_only;
   unsigned so_serial;
   /* VS 侧单项缓存：给 so_vs_serial 那个 GS 建的"VS + 流输出"（NULL = 没建成或没建） */
   void *so_vs_handle;
   unsigned so_vs_serial;
   /* 域着色器侧单项缓存：绑着域着色器时 so_only 对象以域为来源（TessShaderPolicy.h 的
    * SoPassthroughFeed），为 so_ds_serial 对应的 so_only 对象建的"域 + 流输出"几何状态
    *（NULL = 没建成或没建）。仅在域着色器对象上有值，DestroyShader 随域一起删除。 */
   void *so_ds_handle;
   unsigned so_ds_serial;
   /* so_only 对象的 RasterizedStream（11.x 建入口传入的值，10.x 建入口为 0 即流 0）。
    * 以域或顶点着色器为来源时都交 panfrost 的私有入口
    * panfrost_gs_set_rasterized_stream（Shader.cpp），记到挂了流输出声明的那份
    * CSO 上：D3D11_SO_NO_RASTERIZED_STREAM 与 1～3 都不光栅化。 */
   unsigned so_rasterized_stream;
   /* 计算着色器的线程组大小，取自翻译后的 TGSI 属性
    * TGSI_PROPERTY_CS_FIXED_BLOCK_*（dcl_thread_group）。Dispatch 用它填
    * pipe_grid_info.block；panfrost 与软件屏都按它定每组线程数。非计算
    * 着色器为 0。 */
   unsigned cs_block[3];
   /* 计数器映射表，uav_counter_map[u#] 是追加与消耗计数器
    * 所在的着色器缓冲槽，未用的 u# 为 UAV_COUNTER_SLOT_NONE。表由翻译侧按
    * 程序次序紧排后随翻译元数据给出（Shader_tgsi_info::uav_counter_map），u# 与槽号从此无关：
    * 着色器缓冲槽只有 32 个，而 u# 有 64 个。绑定侧按它把 u# 的隐藏计数缓冲
    * 绑到对应槽（Uav.cpp 的 UavBindCounterSlots），换着色器与换视图都重绑。
    * 非计算着色器同样有表；没有计数器的着色器整张表都是未用。 */
   unsigned char uav_counter_map[UAV_COUNTER_MAP_SIZE];
   /* 外壳与域着色器的三段签名（输入、输出、补丁常量，
    * 各含条目数组与条数，SDK 头 d3d10umddi.h 的
    * D3D11DDIARG_TESSELLATION_IO_SIGNATURES）。条目深拷在运行时
    * 按 CalcPrivateTessellationShaderSize 给的私有区尾部（Shader 结构体之后，
    * 次序输入、输出、补丁常量，TessShaderPolicy.h 的 PrivateSize 同一布局），
    * 指针指向同一块运行时内存，对象生命周期内有效，DestroyShader 不释放。
    * 条目类型是 11.1 表的 D3D11_1DDIARG_SIGNATURE_ENTRY2（含
    * RegisterComponentType / MinPrecision，翻译层按签名配对用）。每段的条数
    * 上限是 32（TessShaderPolicy.h），越界的创建被拒，对象保持全 0。非外壳 /
    * 域着色器全 0。 */
   D3D11_1DDIARG_SIGNATURE_ENTRY2 *tess_input_entries;
   unsigned tess_num_input_entries;
   D3D11_1DDIARG_SIGNATURE_ENTRY2 *tess_output_entries;
   unsigned tess_num_output_entries;
   D3D11_1DDIARG_SIGNATURE_ENTRY2 *tess_patch_entries;
   unsigned tess_num_patch_entries;
   /* 字节码声明 dcl_input_control_point_count 的个数
    *（外壳与域都有这条声明，翻译层同一个处理；0 = 字节码没有这条声明，
    * 创建被拒的空对象也是 0）。建着色器时随翻译一起读出（ShaderTGSI.h 的
    * Shader_tgsi_translate_tess 带出）。绘制前的补丁检查（Draw.cpp）读
    * 绑着的外壳这份，与拓扑的每补丁控制点数比对；域声明的同名字段是
    * 对外壳的复核，检查不读它。 */
   unsigned tess_input_cp_count;
   /* 翻译时另写了一份 GENERIC[r] 的输出寄存器（位 r，ShaderTGSI.h 的
    * Shader_tgsi_info::register_mirrors）。建好 pipe 状态后交给 panfrost，
    * 由它按像素着色器读不读该寄存器决定光栅化变体里留不留这份。 */
   uint32_t register_mirrors;
};

struct Query;
struct ElementLayout;
struct DepthStencilState;
struct UnorderedAccessView;
struct VideoDevice;
struct VideoResource;   /* 视频格式资源的私有区（Video.h） */

struct Device
{
   struct pipe_context *pipe;

   /* 每设备自己的屏（反序拆：pipe → screen → cookie）。
    * screen_cookie 非空 = panfrost 版（xctx + driconf）；NULL = 软件屏；
    * Present 用它区分（panfrost 屏没有 GDI displaytarget）。 */
   struct pipe_screen *screen;
   void *screen_cookie;

   struct cso_context *cso;
   struct pipe_framebuffer_state fb;
   struct pipe_vertex_buffer vertex_buffers[PIPE_MAX_ATTRIBS];
   unsigned vertex_strides[PIPE_MAX_ATTRIBS];
   /* 未绑的 VB 槽改指这块全零 buffer（D3D 读 0），见 CreateDevice */
   struct pipe_resource *null_vb;
   struct pipe_resource *index_buffer;
   unsigned restart_index;
   unsigned index_size;
   unsigned ib_offset;
   /* 绑着的索引缓冲的对 D3D 可见字节数（State.h 的 ResourceD3dBytes），
    * IaSetIndexBuffer 绑定时取一次。索引范围校验与间接绘制的取索引源判断都按它：
    * 索引缓冲同时带 VERTEX_BUFFER 位时分配尾部有 32 KiB 零尾巴
    * （VbRobustPolicy.h），按 `resource->width0` 判会让校验窗口放大一整个尾巴，
    * IA 转头去读那块（可能已被 UpdateSubresource 写脏的）尾巴。 */
   unsigned ib_d3d_bytes;
   void *samplers[MESA_SHADER_STAGES][PIPE_MAX_SAMPLERS];
   struct pipe_sampler_view *sampler_views[MESA_SHADER_STAGES][PIPE_MAX_SHADER_SAMPLER_VIEWS];

   void *empty_fs;
   void *empty_vs;

   enum mesa_prim primitive;
   /* IaSetTopology 收到的 D3D 拓扑值（SDK 头
    * d3d10umddi.h 的 D3D10_DDI_PRIMITIVE_TOPOLOGY；UNDEFINED 记 0）。补丁段
    * 33～64 落 MESA_PRIM_PATCHES（TessShaderPolicy.h 的
    * PatchVerticesFromTopology 算每补丁控制点数）；绘制前的补丁检查
    *（Draw.cpp 的 TessDrawAllowed）读它比对拓扑与外壳的声明，原因行也写
    * 这个值。 */
   unsigned ia_topology;

   struct pipe_stream_output_target *so_targets[PIPE_MAX_SO_BUFFERS];
   struct pipe_stream_output_target *draw_so_target;
   Shader *bound_vs;
   /* 绑着的 so_only GS；pipe 上现在绑的"VS + 流输出"（NULL = 普通 VS） */
   Shader *bound_so_gs;
   void *so_vs_bound;
   /* pipe 几何槽上现在绑的"域 + 流输出"几何状态（NULL = 几何槽上不是它）。
    * GsSetShader 自己改绑几何槽，同时把它清掉。 */
   void *so_gs_bound;
   /* 绑着的带代码 GS（GsSetShader 记，DestroyShader 清）；空 GS 与仅流输出的
    * GS 不记在这里。几何阶段的 UAV 计数器槽按它的映射表重绑（Uav.cpp）。 */
   Shader *bound_gs;

   unsigned max_dual_source_render_targets;

   D3D10DDI_HRTCORELAYER  hRTCoreLayer;

   HANDLE hDevice;
   HANDLE hContext;

   D3DDDI_DEVICECALLBACKS KTCallbacks;
   D3D10DDI_CORELAYER_DEVICECALLBACKS UMCallbacks;
   DXGI_DDI_BASE_CALLBACKS *pDXGIBaseCallbacks;

   /* 设备锁与函数表的原实现副本（DeviceLock.h）。开关开且建设备时没有单线程
    * 标志时，运行时的表逐项换成加锁的转发，原实现整份拷进 inner_funcs；否则
    * inner_funcs 不用、运行时的表里直接是原实现（locks_installed 为 FALSE）。
    * 锁可重入；持有它的入口内可以调运行时回调。 */
   d3d10umd_lock::DeviceLock lock;
   alignas(16) unsigned char inner_funcs[sizeof(D3DWDDM2_6DDI_DEVICEFUNCS)];
   BOOL locks_installed;

   /* D11-OPT-CACHE：运行时着色器缓存会话。当前会话记在这里（运行时句柄，
    * NULL = 没有），切换时按 UmdPolicy.h 的 ShaderCacheSetCurrent 增减引用；
    * 两个回调来自 2.2 的核心层回调结构（2.6 的结构在同一偏移有同名项），
    * 运行时的早期构建号可能给空，为空时只改记录（ShaderCache.cpp）。 */
   d3d10umd_policy::ShaderCacheState shader_cache;
   PFND3DWDDM2_2DDI_SHADERCACHE_ADDREF_RELEASE_CB pfnShaderCacheAddRefCb;
   PFND3DWDDM2_2DDI_SHADERCACHE_ADDREF_RELEASE_CB pfnShaderCacheReleaseCb;
   /* 取值、存值两项：panfrost 的缓存钩子用它们读写运行时缓存。早期构建号可能
    * 给空，为空时不填钩子（不缓存）。 */
   PFND3DWDDM2_2DDI_SHADERCACHE_GET_VALUE_CB pfnShaderCacheGetValueCb;
   PFND3DWDDM2_2DDI_SHADERCACHE_STORE_VALUE_CB pfnShaderCacheStoreValueCb;

   /* VID-D11V：D3D11 视频接口的每设备记录（panfrost 屏且接口 11.1 及以上时
    * CreateDevice 建，软件屏恒为 NULL、行为与现在相同）。生命周期与子对象
    * 入口见 VideoFuncs.cpp，结构在 Video.h；其余视频状态都在本模块自己的
    * 结构里，随这个指针挂卸。 */
   struct VideoDevice *video;



   /* 设备丢失粘滞位。第一次在检查点看到
    * get_device_reset_status() != PIPE_NO_RESET 时置位并上报（见
    * CheckDeviceLost），之后入口走丢失后路径（不再提交、不重复报）。 */
   BOOL DeviceLost;

   INT LastEmittedQuerySeqNo;
   INT LastFinishedQuerySeqNo;

   Query *pPredicate;
   BOOL PredicateValue;

   ElementLayout *element_layout;
   BOOL velems_changed;
   BOOL vbuffers_changed;

   /* 运行时绑的 D3D 深度模板状态对象，与实际交给驱动的 CSO（按当前 DSV 选的
    * 变体，见 OutputMerger.cpp 的 BindDepthStencilState） */
   DepthStencilState *dss;
   void *bound_dsa;
   /* 当前绑的深度模板视图的只读标志（DepthStencilView::read_only；没绑为 0）。
    * SetRenderTargets 记，BindDepthStencilState 按它选关写的变体。 */
   unsigned zs_read_only;

   /* fl101 = 以 D3D10.1 接口建的设备（CheckFormatSupport / CheckMultisample-
    * QualityLevels 才报 MSAA；10.0 设备的行为不变。例外：
    * R32G32B32A32 / R32G32B32 / R32G32 三个 TYPELESS 改映 *_UINT，两档都生效，见 Format.cpp）。
    * 以 D3D11.0/11.1 接口建的设备 fl101 也为 TRUE：MSAA 的格式问答与 10.1 设备
    * 同口径。功能等级不从这里读，按 pipeline_level（缺省最高报到 11_1）；d3d11 另记接口家族（日志与 DestroyDevice 的退路
    * 说明用它）。 */
   BOOL fl101;
   /* 以 D3D11.0 或 D3D11.1 接口建的设备（函数表选 11.1 表，
    * Device.cpp FillDeviceFuncs11_1）。 */
   BOOL d3d11;
   /* D11：CreateDevice 从 Flags 取出的 3D 管线等级（UmdPolicy.h 的纯函数
    * Extract3DPipelineLevel，对齐 WDK 的 D3D11DDI_EXTRACT_3DPIPELINELEVEL_FROM_
    * FLAGS；0 = 10_0、1 = 10_1、2 = 11_0…）。这是运行时选中的档，与接口家族
    * （d3d11/fl101）分开记：功能等级测试开关开着且能力报出 11_0 时，11.1 接口
    * 的设备这里是 2 而功能等级不再是 10_1。按等级分档的能力表（格式能力位等）
    * 从这里读，不从接口推。 */
   unsigned pipeline_level;
   /* CreateDevice 按接口与版本判出的 DXGI 基础函数表版本（UmdPolicy.h 的
    * DxgiTableFor）。呈现入口按它判 pDXGIContext 能不能当 D3DKMT_PRESENT 读
    * （UmdPolicy.h 的 ClassifyPresentContext）。设备结构清零时是 1.0 表。 */
   d3d10umd_policy::DxgiTableVersion dxgi_table;
   /* CreateDevice 收下的 D3D DDI 接口值（D3D10DDIARG_CREATEDEVICE.Interface）。呈现按它
    * 判 DXGI 回调表末尾的硬件队列两项能不能读（PresentHwq.h 的
    * DxgiHwqCallbackReadable）。 */
   uint32_t ddi_interface;
   /* 每条交帧路线第一次写过 "Present path" 行的位图（PresentHwq.h 的 PathLogDue） */
   unsigned present_path_logged;
   /* 多采样、AFBC 或 FP16 后备缓冲呈现用的线性中转分配（UmdPolicy.h 的
    * PRESENT_ROUTE_RESOLVE_CB，建法见 Resource.cpp 的
    * ResourceCreatePresentResolve，使用见 DxgiFns.cpp 的 PresentResolve）。
    * res 为 NULL 表示还没建；宽高或落点格式（present_resolve_format，按
    * PresentStageFormatFor 换算之后的 pipe 格式）变了就先放掉再建一份。
    * allocation 是交给 pfnPresentCb 的分配句柄（人工建的设备分配，
    * 无运行时资源），放掉 res 时随它一起销毁。 */
   struct pipe_resource *present_resolve;
   uint32_t present_resolve_allocation;
   unsigned present_resolve_width;
   unsigned present_resolve_height;
   unsigned present_resolve_format;
   /* 建设备时从适配器记下的屏种类（UmdPolicy.h 的 ScreenKind）与接口档上限
    * （d3d10umd_policy::DdiLimit）。是不是 panfrost 屏看 screen_cookie。 */
   unsigned screen_kind;
   unsigned ddi_limit;
   /* 本设备建过的混合态 + 资源个数（DeviceNoteObjectCreated 加）。运行时
    * 认下设备后总会先建默认混合态（CreateBlendState / CreateBlendState1）；10.1 设备一个
    * 都没建就 DestroyDevice，说明运行时在建设备后的格式核对里判了它失败（开发板
    * 0x887a0020 / dwm 崩溃循环的样子），见 DestroyDevice。 */
   unsigned created_objects;
   /* 运行时绑的 D3D 光栅态与实际交给驱动的 CSO（渲染目标多重采样时选
    * multisample = 1 的变体，见 Rasterizer.cpp BindRasterizerState） */
   struct RasterizerState *rs;
   void *bound_rs;
   /* "rasterizer" 采样数常量缓冲（ShaderParse.h D3D10UMD_RASTER_CB_SLOT）：
    * [0] = 当前帧缓冲的采样数（≥ 1），其余 0；raster_cb_stages = 已接上该槽的阶段位 */
   uint32_t raster_cb_data[4];
   unsigned raster_cb_stages;
   /* 绑着的计算着色器（CsSetShader 记，Dispatch 取 handle 与
    * cs_block；DestroyShader 删到它时清空）。 */
   Shader *bound_cs;
   /* 绑着的像素着色器（PsSetShader 记，DestroyShader 删到
    * 它时清空）。换着色器时按它的计数器映射表重绑像素阶段的计数缓冲。 */
   Shader *bound_ps;
   /* 各阶段当前绑着的可读写资源视图，下标是图像槽号（即
    * u#）。图像槽不随着色器改变，这里存对象指针是为了换着色器时按新的计数器
    * 映射表重绑计数缓冲；DestroyUnorderedAccessView 把它们清掉，不留野指针。 */
   UnorderedAccessView *uav_views[MESA_SHADER_STAGES][UAV_COUNTER_MAP_SIZE];
   /* 各阶段上一次按哪张映射表绑了几号着色器缓冲槽（0 起算的槽数）。换到较短
    * 的表时，多出来的槽要绑空，不能留着上一张表的计数缓冲。 */
   unsigned uav_counter_slots[MESA_SHADER_STAGES];
   /* 绑着的外壳与域着色器（HsSetShader / DsSetShader 记，
    * 含创建被拒的空着色器；DestroyShader 删到它时清空）。绘制前的补丁检查
    * 按"绑着且 handle 非 0"认有外壳 / 有域。 */
   Shader *bound_hs;
   Shader *bound_ds;
   /* 管线统计的 CS 调用数，前端在 CPU 累计。
    * panfrost 的 PIPE_QUERY_PIPELINE_STATISTICS 不填 cs_invocations
    * （pan_context.c 只填 IA/VS/GS/C/PS），只能在前端按派发参数计。
    * 单位是线程调用数 = 线程组数 × 每组线程数；PIPELINESTATS 查询在
    * QueryBegin 记基线、QueryEnd 取差值（Query.cpp）。
    * 间接派发的三组数由驱动从参数缓冲读，前端看不到，不计（详见模块文档）。 */
   UINT64 cs_invocations;
   /* 每设备的 DONOTWAIT 排包状态（SharedSync.h 的 NowaitBarrier）与共享资源屏障的
    * 累计（SyncStats），只由 SharedSync.cpp 读写，归属说明在那里。CreateDevice
    * 整块清零即初值：没有未到点的包、累计全 0。 */
   d3d10umd_sync::NowaitBarrier nowait;
   d3d10umd_sync::SyncStats sync_stats;
};


static inline Device *
CastDevice(D3D10DDI_HDEVICE hDevice)
{
   return static_cast<Device *>(hDevice.pDrvPrivate);
}


/* DeviceLock.cpp：按 CreateDevice 收到的接口版本给已填好的表装加锁的转发，
 * 返回是否装上（开关关或带单线程标志时不装，表保持原实现）。运行时搬动函数表
 * （pfnRelocateDeviceFuncs，各档签名不同）之后调下一个，按新位置重填原实现与
 * 转发；没装转发的设备无事可做。 */
bool
d3d10umd_device_locks_install(D3D10DDIARG_CREATEDEVICE *pCreateData, Device *pDevice);

void
d3d10umd_device_locks_relocate(Device *pDevice, void *pTable);


/* D11-OPT-CACHE：设备销毁时放掉当前运行时着色器缓存会话的引用。运行时可能不
 * 单独调 SetShaderCacheSession(NULL)，所以 DestroyDevice 要收尾（ShaderCache.cpp）。 */
void
ShaderCacheReleaseForDevice(Device *pDevice);


/* CreateBlendState(1) / CreateResource 开头调。计 created_objects；
 * 10.1 设备建第一个对象时打一次（每进程）"运行时认下了 FL 10_1 设备"（Device.cpp）。 */
void
DeviceNoteObjectCreated(Device *pDevice);


/* 按计数器映射表重绑（Uav.cpp）。表随翻译返回的元数据存进
 * 着色器对象（Shader.cpp 的 ShaderStoreTranslationInfo）；换着色器时按表把该阶段
 * 的计数缓冲绑到紧排的着色器缓冲槽。 */
void
UavBindCounterSlots(Device *pDevice, mesa_shader_stage stage,
                    const Shader *pShader);


static inline struct pipe_context *
CastPipeContext(D3D10DDI_HDEVICE hDevice)
{
   Device *pDevice = CastDevice(hDevice);
   return pDevice ? pDevice->pipe : NULL;
}


static inline Device *
CastDevice(DXGI_DDI_HDEVICE hDevice)
{
   return reinterpret_cast<Device *>(hDevice);
}


static inline struct pipe_context *
CastPipeDevice(DXGI_DDI_HDEVICE hDevice)
{
   Device *pDevice = CastDevice(hDevice);
   return pDevice ? pDevice->pipe : NULL;
}


static inline void
SetError(D3D10DDI_HDEVICE hDevice, HRESULT hr)
{
   if (FAILED(hr)) {
      Device *pDevice = CastDevice(hDevice);
      pDevice->UMCallbacks.pfnSetErrorCb(pDevice->hRTCoreLayer, hr);
   }
}


/* 检查点统一入口。检测手段 = 轮询
 * pipe->get_device_reset_status()（panfrost 只在提交失败查组状态时置位，
 * fence 等 -ENODEV 时也置位，pan_fence.c；softpipe 没实现该
 * 钩子，判空跳过——软版永不丢）。第一次发现：置粘滞位、打一行带检查点
 * 名字的日志、经 pfnSetErrorCb 报 D3DDDIERR_DEVICEREMOVED，只报这一次
 * （learn Flush / QueryGetData / ResourceMap(D3D10) 页都明许该码；上报后
 * 运行时通常只再来解绑与销毁类入口）。
 * poll 为真时先取上下文最后提交点的 fence、timeout 0 查一次（查
 * 不是等）。Map / 非 EVENT 查询 / CPU 拷贝的内部等待走 panfrost_bo_wait，
 * -ENODEV 只放行、不置 reset_status；TDR 后若再无提交失败，单看 reset_status
 * 永远判不到（d3d11probe -hang：CopyResource 的 CPU 拷贝在 bo_wait 里等到
 * TDR，随后 Flush 无批可交）。VM fence 饱和或内核返回 DEVICE_REMOVED 时
 * fence_finish 得 -ENODEV，pan_fence.c 在这种情况下置 reset_status。只在本就
 * 允许提交的检查点传 poll（会 flush）。 */
static inline void
CheckDeviceLost(Device *pDevice, const char *checkpoint, bool poll = false)
{
   struct pipe_context *pipe = pDevice->pipe;

   if (pDevice->DeviceLost || !pipe->get_device_reset_status)
      return;

   if (poll) {
      struct pipe_fence_handle *fence = NULL;

      pipe->flush(pipe, &fence, PIPE_FLUSH_ASYNC);
      if (fence) {
         pipe->screen->fence_finish(pipe->screen, pipe, fence, 0);
         pipe->screen->fence_reference(pipe->screen, &fence, NULL);
      }
   }

   enum pipe_reset_status status = pipe->get_device_reset_status(pipe);
   if (status == PIPE_NO_RESET)
      return;

   pDevice->DeviceLost = TRUE;
   DebugPrintf("d3d10umd: device lost at %s (reset status %u), "
               "设备丢失已上报 D3DDDIERR_DEVICEREMOVED\n",
               checkpoint, (unsigned)status);
   pDevice->UMCallbacks.pfnSetErrorCb(pDevice->hRTCoreLayer,
                                      D3DDDIERR_DEVICEREMOVED);
}


struct Resource;
struct VideoVpHwUse;

/* 视图 → 资源槽的反向登记。Rotate 要找到"引用某个
 * 槽的全部视图"，把它们重指到槽的新身份上（learn DXGI_DDI_BASE_FUNCTIONS 的
 * pfnRotateResourceIdentities 段：视图里可能嵌着资源地址，驱动要重建这样的视图，
 * 并重新应用已绑定的视图）。每个 RTV / DSV / SRV / UAV 内嵌一个 ViewRef，
 * 建好时挂到 owner->views 链上，销毁时摘下；资源先于视图销毁的违约情形由
 * ResourceDetachViews 摘空 owner，不留野指针。视频视图也用这条链记 owner，
 * 但由使用时点的刷新读取当前身份，Rotate 遇到 VIEW_VIDEO 时不做任何类型转换。 */
enum ViewKind { VIEW_RTV, VIEW_DSV, VIEW_SRV, VIEW_UAV, VIEW_VIDEO };

struct ViewRef
{
   struct ViewRef *next;
   struct ViewRef **pprev;
   struct Resource *owner;   /* NULL = 未登记（从没挂过，或资源先销毁了） */
   enum ViewKind kind;
   void *view;               /* 图形视图或视频视图私有区 */
};

void ViewRefLink(struct ViewRef *ref, struct Resource *owner,
                 enum ViewKind kind, void *view);
void ViewRefUnlink(struct ViewRef *ref);

struct Resource
{
   DXGI_FORMAT Format;
   UINT MipLevels;
   UINT NumSubResources;
   bool buffer;
   struct pipe_resource *resource;
   struct pipe_transfer **transfers;
   struct pipe_stream_output_target *so_target;
   /* 共享资源（创建方 pfnAllocateCb 自建分配经
    * resource_from_handle 导入，或打开方 OpenResource 借来导入）的标记与运行时
    * 资源句柄。shared = true 时 DestroyResource 必须先 flush 引用它的批次，
    * 让 BO 的最后一次 pan_kmod_bo_put 落在返回之前（自有：kmod 拿 hRTResource
    * 发 Deallocate2；借来：Unlock2——运行时在 DestroyResource 返回后回收
    * hRTResource / 关闭打开侧句柄，晚了就打在失效句柄上）。
    * hRTResource 只在创建方（自有导入）非空，借来为 NULL。
    * 视频格式资源一律经 pfnAllocateCb 建分配，shared 恒为真，所以 shared 不表示
    * 跨进程共享；CPU 访问前的屏障按 SharedSync.h 的 SharedSyncCrossProcess 判。 */
   void *hRTResource;
   bool shared;
   /* KMT 分配句柄（D3DKMT_HANDLE）。自有导入 = pfnAllocateCb 回的
    * ai.hAllocation；借来 = OpenResource 的 pOpenAllocationInfo2[0].hAllocation；
    * 非共享路径 / 软件档 = 0。_Present(Flip) 把它填进 DXGIDDICB_PRESENT.
    * hSrcAllocation；0 = 没有可交的分配，走旧路。 */
   UINT hAllocation;
   /* 建资源时带立体主表面描述、或打开的资源级私有数据带合格立体位时为真。
    * 这是槽的属性：同一交换链的槽建法相同，Rotate 不换它；普通两层数组与
    * 非立体单层都恒假。 */
   bool stereo_primary;
   /* 身份 = {resource, hAllocation, video}，随
    * RotateResourceIdentities 在槽（Resource）之间移动；hRTResource / shared /
    * Format / transfers 等是槽的属性，不动（learn：只换 kernel 句柄、不换 RT
    * 句柄）。共享 BO 的最后一次放按 BO 里记的运行时资源句柄发 Deallocate2；
    * 轮换之后这个句柄改成身份所在槽的 hRTResource，DestroyResource 放掉槽当前
    * 持有的身份（RotateIdentity.h 的"销毁句柄跟着槽走"）。 */
   /* 引用本槽的视图（ViewRef 链），Rotate 重指用 */
   struct ViewRef *views;
   /* 建资源时的 DDI MiscFlags / BindFlags（打开方取 RKG_SURF_PRIV 里创建方记的
    * 值）。槽的属性，Rotate 不动（同一交换链的缓冲同值）。_Present 据此认 flip 模型 / 合成
    * 交换链的后备缓冲（UmdPolicy.h IsFlipModelBuffer）。 */
   UINT MiscFlags;
   UINT BindFlags;
   /* 建资源时的结构步长（D3D11DDIARG_CREATERESOURCE.
    * ByteStride [SDK: um/d3d10umddi.h]）。0 = 普通缓冲；非 0 = 结构化
    * 缓冲，SRV 的结构化视图按它把元素数折算成 32 位字。槽的属性，Rotate 不动
    * （同一交换链的缓冲建法相同）。 */
   UINT ByteStride;
   /* D11-OPT-TILE：平铺池与平铺资源（Tiled.cpp 与 Resource.cpp 填）。
    * `tiled` 为真时资源没有普通 BO：`resource` 是 panfrost 的显示资源对象，
    * 只有 GPU 地址（`tiled_gpu_va` 是预留段起点），块的映射由 UpdateTileMappings
    * 的路径写页表。`tiled_buffer` 记平铺缓冲（本段不建立，见
    * rk3588gpu-win/docs/d3d11/optional/tiled-objects/reference.md）。`tile_pool` 为真时
    * `resource` 是池的缓冲资源，`tile_pool_bytes` 是池的可用字节数（64 KiB 的
    * 整数倍，0 表示还没有分配）。 */
   bool tiled;
   bool tile_pool;
   bool tiled_buffer;
   uint64_t tiled_gpu_va;
   uint64_t tiled_total_tiles;
   UINT tiled_packed_mips;
   UINT tiled_packed_tiles;
   UINT tile_pool_bytes;
   /* 平铺资源的映射表（Tiled.cpp 的 TiledResourceState），资源建立后第一次
    * UpdateTileMappings 时建，销毁时放。0 = 还没有表。 */
   void *tiled_state;

   /* 视频格式资源（NV12、P010、YUY2、AYUV）与解码缓冲的
    * 私有区（Video.h 的 VideoResource：格式、布局、平面别名 pipe_resource、
    * 一次 pfnAllocateCb 的分配句柄、解码缓冲类型）。非视频资源恒 NULL。
    * 按视频格式处理的路径一律先判这个指针（"做法"第 6 条）：resource 指亮度
    * 别名供通用路径取有效对象，色度别名与布局在这个结构里。销毁见
    * VideoResource.cpp 的收尾。 */
   struct VideoResource *video;

   /* 视频处理硬件（RGA3）用过这份普通纹理时第一次分配的跟踪槽（VideoCoreVp.h
    * 的 VideoVpHwUse：上下文、栅栏值，以及这块纹理为它建的 32 位映射）。视频
    * 格式资源的跟踪记在 VideoResource 的同名字段里，这里是 NULL。销毁时先等
    * 跟踪的作业、再解映射、最后释放（VideoResource.cpp 的入口）。映射的是 resource
    * 这块分配，随 RotateResourceIdentities 与 resource 一起前移（RotateIdentity.h
    * 的 ShiftIdentities）。 */
   struct VideoVpHwUse *vp_hw;

   /* 对 D3D 可见的字节数：顶点缓冲 `resource->width0` 里那 32 KiB 零尾巴不算。
    * 越界取数的兜底（VertexRobust.h）把尾巴挂在分配尾部，让着色器读到 0；
    * 那条尾巴不能进 D3D 的字节账：UpdateSubresource 无 box 时若按 width0 取整
    * 资源，就会从应用的源指针多读 32 KiB（踩未映射页即崩，踩到别的东西就把
    * 垃圾写进尾巴，越界读到的就不再是 0）；Map、ResourceCopyRegion 无源 box 那
    * 支、索引范围校验也有同样问题。四处一律走这个数。
    * 0 = 未设（纹理与不走缓冲建法的路径），调用方退回 width0。 */
   unsigned d3d_bytes;
};


/* 对 D3D 可见的字节数：缓冲走 `d3d_bytes`（见该字段的注释），纹理退回
 * `width0`（纹理没有零尾巴，两者相等）。所有拿"应用看得见多少字节"的调用点
 * 一律走它，别再直接读 `resource->width0`。 */
static inline unsigned
ResourceD3dBytes(const struct Resource *res)
{
   if (!res || !res->resource)
      return 0;
   return res->d3d_bytes ? res->d3d_bytes : res->resource->width0;
}


static inline Resource *
CastResource(D3D10DDI_HRESOURCE hResource)
{
   return static_cast<Resource *>(hResource.pDrvPrivate);
}


static inline Resource *
CastResource(DXGI_DDI_HRESOURCE hResource)
{
   return reinterpret_cast<Resource *>(hResource);
}


static inline struct pipe_resource *
CastPipeResource(D3D10DDI_HRESOURCE hResource)
{
   Resource *pResource = CastResource(hResource);
   return pResource ? pResource->resource : NULL;
}


static inline struct pipe_resource *
CastPipeResource(DXGI_DDI_HRESOURCE hResource)
{
   Resource *pResource = CastResource(hResource);
   return pResource ? pResource->resource : NULL;
}


static inline struct pipe_resource *
CastPipeBuffer(D3D10DDI_HRESOURCE hResource)
{
   Resource *pResource = CastResource(hResource);
   if (!pResource) {
      return NULL;
   }
   return static_cast<struct pipe_resource *>(pResource->resource);
}


struct RenderTargetView
{
   struct pipe_surface surface;
   D3D10DDI_HRTRENDERTARGETVIEW hRTRenderTargetView;
   struct ViewRef ref;
};


static inline RenderTargetView *
CastRenderTargetView(D3D10DDI_HRENDERTARGETVIEW hRenderTargetView)
{
   return static_cast<RenderTargetView *>(hRenderTargetView.pDrvPrivate);
}


static inline struct pipe_surface *
CastPipeRenderTargetView(D3D10DDI_HRENDERTARGETVIEW hRenderTargetView)
{
   RenderTargetView *pRenderTargetView = CastRenderTargetView(hRenderTargetView);
   return pRenderTargetView ? &pRenderTargetView->surface : NULL;
}


struct DepthStencilView
{
   struct pipe_surface surface;
   D3D10DDI_HRTDEPTHSTENCILVIEW hRTDepthStencilView;
   struct ViewRef ref;
   /* 只读标志：D3D11_DDI_CREATE_DSV_READ_ONLY_DEPTH / _STENCIL 的按位或
    *（UmdPolicy.h 的 DSV_READ_ONLY_DEPTH / DSV_READ_ONLY_STENCIL），10.x 的建视图
    * 入口记 0。绑定时只读的面不写。 */
   unsigned read_only;
};


static inline DepthStencilView *
CastDepthStencilView(D3D10DDI_HDEPTHSTENCILVIEW hDepthStencilView)
{
   return static_cast<DepthStencilView *>(hDepthStencilView.pDrvPrivate);
}


static inline struct pipe_surface *
CastPipeDepthStencilView(D3D10DDI_HDEPTHSTENCILVIEW hDepthStencilView)
{
   DepthStencilView *pDepthStencilView = CastDepthStencilView(hDepthStencilView);
   return pDepthStencilView ? &pDepthStencilView->surface : NULL;
}


struct BlendState
{
   void *handle;
};


static inline BlendState *
CastBlendState(D3D10DDI_HBLENDSTATE hBlendState)
{
   return static_cast<BlendState *>(hBlendState.pDrvPrivate);
}


static inline void *
CastPipeBlendState(D3D10DDI_HBLENDSTATE hBlendState)
{
   BlendState *pBlendState = CastBlendState(hBlendState);
   return pBlendState ? pBlendState->handle : NULL;
}


struct DepthStencilState
{
   /* 按 D3D 状态原样建的 CSO（变体 0） */
   void *handle;
   /* 建 CSO 用的 gallium 描述；变体在它上面按位改（OutputMerger.cpp 的
    * DsaVariantDesc） */
   struct pipe_depth_stencil_alpha_state desc;
   /* 按 UmdPolicy.h 的 DsaVariantFor 编号的变体：没绑 DSV 时关深度与模板、DSV
    * 格式没有模板分量时关模板、只读 DSV 时关对应面的写。第一次用到时才建，NULL
    * = 还没建；改出来与 desc 相同的变体就是 handle，不另建。variant[0] 恒为
    * handle。 */
   void *variant[d3d10umd_policy::DSA_VARIANT_COUNT];
   /* 状态开了深度测试或模板测试（强制采样数的未定义组合按它判） */
   bool test_enabled;
};


static inline DepthStencilState *
CastDepthStencilState(D3D10DDI_HDEPTHSTENCILSTATE hDepthStencilState)
{
   return static_cast<DepthStencilState *>(hDepthStencilState.pDrvPrivate);
}


static inline void *
CastPipeDepthStencilState(D3D10DDI_HDEPTHSTENCILSTATE hDepthStencilState)
{
   DepthStencilState *pDepthStencilState = CastDepthStencilState(hDepthStencilState);
   return pDepthStencilState ? pDepthStencilState->handle : NULL;
}


struct RasterizerState
{
   void *handle;
   /* 同一 D3D 光栅态 multisample = 1 的变体（FL 10_1 设备、渲染目标
    * 多重采样时用；10.0 设备不另建，等于 handle） */
   void *handle_ms;
   /* D3D11_1_DDI_RASTERIZER_DESC.ForcedSampleCount 的原值（0、1、4、8、16）。
    * 11.x 接口的建状态入口记下应用要的取值，10.x 的建状态入口记 0。绑哪一份变体
    * 由 UmdPolicy.h 的 RasterizerUsesMultisampleVariant 按它与帧缓冲采样数算；
    * 无附件帧缓冲的采样数按它取（NoAttachmentSamplesFor）。 */
   unsigned forced_sample_count;
};


static inline RasterizerState *
CastRasterizerState(D3D10DDI_HRASTERIZERSTATE hRasterizerState)
{
   return static_cast<RasterizerState *>(hRasterizerState.pDrvPrivate);
}


static inline void *
CastPipeRasterizerState(D3D10DDI_HRASTERIZERSTATE hRasterizerState)
{
   RasterizerState *pRasterizerState = CastRasterizerState(hRasterizerState);
   return pRasterizerState ? pRasterizerState->handle : NULL;
}


static inline Shader *
CastShader(D3D10DDI_HSHADER hShader)
{
   return static_cast<Shader *>(hShader.pDrvPrivate);
}


static inline void *
CastPipeShader(D3D10DDI_HSHADER hShader)
{
   Shader *pShader = static_cast<Shader *>(hShader.pDrvPrivate);
   return pShader ? pShader->handle : NULL;
}


struct ElementLayout
{
   struct cso_velems_state state;
};


static inline ElementLayout *
CastElementLayout(D3D10DDI_HELEMENTLAYOUT hElementLayout)
{
   return static_cast<ElementLayout *>(hElementLayout.pDrvPrivate);
}

struct SamplerState
{
   void *handle;
};


static inline SamplerState *
CastSamplerState(D3D10DDI_HSAMPLER hSampler)
{
   return static_cast<SamplerState *>(hSampler.pDrvPrivate);
}


static inline void *
CastPipeSamplerState(D3D10DDI_HSAMPLER hSampler)
{
   SamplerState *pSamplerState = CastSamplerState(hSampler);
   return pSamplerState ? pSamplerState->handle : NULL;
}


struct ShaderResourceView
{
   struct pipe_sampler_view *handle;
   struct ViewRef ref;
};


static inline ShaderResourceView *
CastShaderResourceView(D3D10DDI_HSHADERRESOURCEVIEW hShaderResourceView)
{
   return static_cast<ShaderResourceView *>(hShaderResourceView.pDrvPrivate);
}


static inline struct pipe_sampler_view *
CastPipeShaderResourceView(D3D10DDI_HSHADERRESOURCEVIEW hShaderResourceView)
{
   ShaderResourceView *pSRView = CastShaderResourceView(hShaderResourceView);
   return pSRView ? pSRView->handle : NULL;
}


/* rk3588gpu-win D11-UAV-VIEW：可读写资源视图。图像模板直接存在这里（gallium 没有
 * create_image_view 入口，pipe_image_view 是值）， 绑定时原样交给
 * pipe->set_shader_images。追加与计数标志配一块 4 字节的隐藏计数缓冲
 * （counter，PIPE_BUFFER，一个 32 位计数；布局见
 * rk3588gpu-win/docs/d3d11/uav/views/README.md）。image.resource 持一份引用，资源先于视图
 * 销毁的违约情形也不会留野指针。纹理视图建成时登记到资源的 ViewRef 链，身份
 * 轮换时 image.resource 跟着槽的新身份走（Rotate.cpp 的 ApplyShift）。 */
struct UnorderedAccessView
{
   struct pipe_image_view image;
   struct ViewRef ref;
   struct pipe_resource *counter;   /* NULL = 没有追加 / 计数标志 */
   enum pipe_format clear_format;   /*  清除用；原始与结构化视图为 NONE */
   unsigned buffer_first_element;
   unsigned buffer_num_elements;
   unsigned buffer_stride;
   bool buffer_raw;
   bool buffer_structured;
   bool buffer_append;
   bool buffer_counter;
};


static inline UnorderedAccessView *
CastUnorderedAccessView(D3D11DDI_HUNORDEREDACCESSVIEW hUnorderedAccessView)
{
   return static_cast<UnorderedAccessView *>
             (hUnorderedAccessView.pDrvPrivate);
}


static inline struct pipe_image_view *
CastPipeUnorderedAccessView(D3D11DDI_HUNORDEREDACCESSVIEW hUnorderedAccessView)
{
   UnorderedAccessView *pUav =
      CastUnorderedAccessView(hUnorderedAccessView);
   return pUav ? &pUav->image : NULL;
}


struct Query
{
   D3D10DDI_QUERY Type;
   UINT Flags;

   unsigned pipe_type;
   struct pipe_query *handle;
   /* EVENT 判完成靠它——QueryEnd flush 存，GetData 轮询
    *（panfrost 对 PIPE_QUERY_GPU_FINISHED 是空操作，只看 fence 才真） */
   struct pipe_fence_handle *fence;
   INT SeqNo;
   UINT GetDataCount;

   D3D10_DDI_QUERY_DATA_PIPELINE_STATISTICS Statistics;
   /* PIPELINESTATS 的 CS 调用数。Begin 时记设备累计值的
    * 基线，End 时存差值；QueryGetData 在 11_0 的查询类型下写进
    * CSInvocations。其他查询类型保持 0。 */
   UINT64 cs_invocations_base;
   UINT64 cs_invocations;
};


static inline Query *
CastQuery(D3D10DDI_HQUERY hQuery)
{
   return static_cast<Query *>(hQuery.pDrvPrivate);
}


static inline struct pipe_query *
CastPipeQuery(D3D10DDI_HQUERY hQuery)
{
   Query *pQuery = CastQuery(hQuery);
   return pQuery ? pQuery->handle : NULL;
}
