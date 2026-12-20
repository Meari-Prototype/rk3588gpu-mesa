/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026 Ake Rehnman
 */
/*
 * 源自 ref/virtio-win-mesa（mesa 26.1.0 分叉）同名文件；中文注释是本项目的。
 * 文档：D9-DEV-STATE
 */
#include "D3D9Private.h"
#include "D3D9DdiResult.h"
#include "D3D9HeapCheck.h"
#include "D3D9ShaderTranslate.h"
#include "D3D9StateConvert.h"
/* 视频入口的声明（D3D9VideoDecode.cpp 的解码 7 项与 D3D9VideoProcess.cpp 的
 * 视频处理 6 项）：处置表的 REAL 项在这里展开。 */
#include "D3D9Video.h"
/* SetMarkerMode 的受理与能力 51 的回答同一来源。 */
#include "ArchCaps.h"

#include "D3D9Platform.h"

/* 内容保护入口的实现（D3D9Crypto.cpp）：处置表的 REAL 项在这里展开。声明
 * 与 D3D9Private.h 里 D3D9GetPitch 等 REAL 项同一形式；纯判定头
 * （D3D9Crypto.h）不引 WDK 头，因此这 13 个声明放在使用处。 */
HRESULT APIENTRY D3D9CreateAuthenticatedChannel(
   HANDLE hDevice, D3DDDIARG_CREATEAUTHENTICATEDCHANNEL *data);
HRESULT APIENTRY D3D9AuthenticatedChannelKeyExchange(
   HANDLE hDevice, D3DDDIARG_AUTHENTICATEDCHANNELKEYEXCHANGE *data);
HRESULT APIENTRY D3D9QueryAuthenticatedChannel(
   HANDLE hDevice, const D3DDDIARG_QUERYAUTHENTICATEDCHANNEL *data);
HRESULT APIENTRY D3D9ConfigureAuthenticatedChannel(
   HANDLE hDevice, const D3DDDIARG_CONFIGUREAUTHENTICATEDCHANNEL *data);
HRESULT APIENTRY D3D9DestroyAuthenticatedChannel(
   HANDLE hDevice, const D3DDDIARG_DESTROYAUTHENTICATEDCHANNEL *data);
HRESULT APIENTRY D3D9CreateCryptoSession(
   HANDLE hDevice, D3DDDIARG_CREATECRYPTOSESSION *data);
HRESULT APIENTRY D3D9CryptoSessionKeyExchange(
   HANDLE hDevice, D3DDDIARG_CRYPTOSESSIONKEYEXCHANGE *data);
HRESULT APIENTRY D3D9DestroyCryptoSession(
   HANDLE hDevice, const D3DDDIARG_DESTROYCRYPTOSESSION *data);
HRESULT APIENTRY D3D9EncryptionBlt(
   HANDLE hDevice, const D3DDDIARG_ENCRYPTIONBLT *data);
HRESULT APIENTRY D3D9StartSessionKeyRefresh(
   HANDLE hDevice, const D3DDDIARG_STARTSESSIONKEYREFRESH *data);
HRESULT APIENTRY D3D9FinishSessionKeyRefresh(
   HANDLE hDevice, const D3DDDIARG_FINISHSESSIONKEYREFRESH *data);
HRESULT APIENTRY D3D9GetEncryptionBltKey(
   HANDLE hDevice, const D3DDDIARG_GETENCRYPTIONBLTKEY *data);
HRESULT APIENTRY D3D9DecryptionBlt(
   HANDLE hDevice, const D3DDDIARG_DECRYPTIONBLT *data);

#include "util/u_gen_mipmap.h"
#include "util/u_upload_mgr.h"

/* 新档入参矩阵与 SDK 头对齐（纯判定头的写死值见
 * D3D9FuncTable.h 第 4 块；未在开发板验证，单测逐值输入）。RESOURCEFLAGS2
 * 是位段联合，没有枚举名可断，位值由单测矩阵锁。旧档（0x2003）编译时
 * WIN8 / WDDM1_3 块的枚举不在，断言随档收起。 */
#if D3D9_UMD_COMPILED_VERSION >= 0x4002
static_assert(D3DDDI_TRIM_MEMORY ==
                 (D3DDDI_FLUSH_FLAGS)d3d10umd_d9funcs::FLUSH_FLAG_TRIM_MEMORY,
              "flush flag drift");
static_assert(D3DDDI_COPY_NO_OVERWRITE ==
                 (D3DDDI_COPY_FLAGS)d3d10umd_d9funcs::COPY_FLAG_NO_OVERWRITE,
              "copy flag drift");
static_assert(D3DDDI_COPY_DISCARD ==
                 (D3DDDI_COPY_FLAGS)d3d10umd_d9funcs::COPY_FLAG_DISCARD,
              "copy flag drift");
static_assert(D3DDDI_OFFER_PRIORITY_NONE ==
                 (D3DDDI_OFFER_PRIORITY)d3d10umd_d9funcs::OFFER_PRIORITY_NONE,
              "offer priority drift");
static_assert(D3DDDI_OFFER_PRIORITY_AUTO ==
                 (D3DDDI_OFFER_PRIORITY)d3d10umd_d9funcs::OFFER_PRIORITY_AUTO,
              "offer priority drift");
#endif

/* D3D9Lost.h 的写死码与 SDK / gallium 对齐。设备移除的
 * DDI 码与内核码、以及 pipe_reset_status 的"没复位"取值；其余 D3DDDIERR_*
 * 与来自内核图形错误码的两个也逐个断言，避免常数表与 WDK 头漂移。 */
static_assert((unsigned long)D3DDDIERR_DEVICEREMOVED ==
                 d3d10umd_d9lost::D3DDDIERR_DEVICEREMOVED_VALUE,
              "D3DDDIERR_DEVICEREMOVED drift");
static_assert((unsigned long)D3DDDIERR_OUTOFVIDEOMEMORY ==
                 d3d10umd_d9lost::D3DDDIERR_OUTOFVIDEOMEMORY_VALUE,
              "D3DDDIERR_OUTOFVIDEOMEMORY drift");
static_assert((unsigned long)D3DDDIERR_WASSTILLDRAWING ==
                 d3d10umd_d9lost::D3DDDIERR_WASSTILLDRAWING_VALUE,
              "D3DDDIERR_WASSTILLDRAWING drift");
static_assert((unsigned long)D3DDDIERR_NOTAVAILABLE ==
                 d3d10umd_d9lost::D3DDDIERR_NOTAVAILABLE_VALUE,
              "D3DDDIERR_NOTAVAILABLE drift");
static_assert((unsigned long)D3DDDIERR_INVALIDCALL ==
                 d3d10umd_d9lost::D3DDDIERR_INVALIDCALL_VALUE,
              "D3DDDIERR_INVALIDCALL drift");
static_assert((unsigned long)D3DDDIERR_PRIVILEGEDINSTRUCTION ==
                 d3d10umd_d9lost::D3DDDIERR_PRIVILEGEDINSTRUCTION_VALUE,
              "D3DDDIERR_PRIVILEGEDINSTRUCTION drift");
static_assert((unsigned long)D3DDDIERR_INVALIDINSTRUCTION ==
                 d3d10umd_d9lost::D3DDDIERR_INVALIDINSTRUCTION_VALUE,
              "D3DDDIERR_INVALIDINSTRUCTION drift");
static_assert((unsigned long)D3DDDIERR_INVALIDHANDLE ==
                 d3d10umd_d9lost::D3DDDIERR_INVALIDHANDLE_VALUE,
              "D3DDDIERR_INVALIDHANDLE drift");
static_assert((unsigned long)D3DDDIERR_CANTEVICTPINNEDALLOCATION ==
                 d3d10umd_d9lost::D3DDDIERR_CANTEVICTPINNEDALLOCATION_VALUE,
              "D3DDDIERR_CANTEVICTPINNEDALLOCATION drift");
static_assert((unsigned long)D3DDDIERR_CANTRENDERLOCKEDALLOCATION ==
                 d3d10umd_d9lost::D3DDDIERR_CANTRENDERLOCKEDALLOCATION_VALUE,
              "D3DDDIERR_CANTRENDERLOCKEDALLOCATION drift");
static_assert((unsigned long)D3DDDIERR_INVALIDUSERBUFFER ==
                 d3d10umd_d9lost::D3DDDIERR_INVALIDUSERBUFFER_VALUE,
              "D3DDDIERR_INVALIDUSERBUFFER drift");
static_assert((unsigned long)D3DDDIERR_INCOMPATIBLEPRIVATEFORMAT ==
                 d3d10umd_d9lost::D3DDDIERR_INCOMPATIBLEPRIVATEFORMAT_VALUE,
              "D3DDDIERR_INCOMPATIBLEPRIVATEFORMAT drift");
static_assert((unsigned long)D3DDDIERR_UNSUPPORTEDOVERLAY ==
                 d3d10umd_d9lost::D3DDDIERR_UNSUPPORTEDOVERLAY_VALUE,
              "D3DDDIERR_UNSUPPORTEDOVERLAY drift");
static_assert((unsigned long)D3DDDIERR_UNSUPPORTEDOVERLAYFORMAT ==
                 d3d10umd_d9lost::D3DDDIERR_UNSUPPORTEDOVERLAYFORMAT_VALUE,
              "D3DDDIERR_UNSUPPORTEDOVERLAYFORMAT drift");
static_assert((unsigned long)D3DDDIERR_UNSUPPORTEDCRYPTO ==
                 d3d10umd_d9lost::D3DDDIERR_UNSUPPORTEDCRYPTO_VALUE,
              "D3DDDIERR_UNSUPPORTEDCRYPTO drift");
static_assert((unsigned long)D3DDDIERR_APPLICATIONERROR ==
                 d3d10umd_d9lost::D3DDDIERR_APPLICATIONERROR_VALUE,
              "D3DDDIERR_APPLICATIONERROR drift");
static_assert((unsigned long)D3DDDIERR_OUTOFHWPROTECTEDMEMORY ==
                 d3d10umd_d9lost::D3DDDIERR_OUTOFHWPROTECTEDMEMORY_VALUE,
              "D3DDDIERR_OUTOFHWPROTECTEDMEMORY drift");
static_assert((unsigned long)STATUS_DEVICE_REMOVED ==
                 d3d10umd_d9lost::STATUS_DEVICE_REMOVED_VALUE,
              "STATUS_DEVICE_REMOVED drift");
static_assert((unsigned)PIPE_NO_RESET == d3d10umd_d9lost::RESET_STATUS_NONE,
              "PIPE_NO_RESET drift");
/* D3D9Lost.h 的 ResetStatusName 按这三个值取名 */
static_assert((unsigned)PIPE_GUILTY_CONTEXT_RESET == 1u &&
                 (unsigned)PIPE_INNOCENT_CONTEXT_RESET == 2u &&
                 (unsigned)PIPE_UNKNOWN_CONTEXT_RESET == 3u,
              "pipe_reset_status drift");

/* 复位状态的来源：panfrost 的入口（pan_context.c）。纯软件构建（panfrost 没编入，
 * 本前端静态库照样链进 DLL）靠 /alternatename 落到下面的空实现，写法同
 * DxgiFns.cpp 的 panfrost_wddm_context_runtime_hcontext。只对 panfrost 屏调
 * （screen_cookie 非空），软件屏的 pipe 不是 panfrost 上下文。 */
extern "C" const char *
panfrost_wddm_context_reset_source(struct pipe_context *pctx,
                                   const char **last_submit_failure);
extern "C" const char *
d3d10umd_no_reset_source(struct pipe_context *pctx,
                         const char **last_submit_failure)
{
   (void)pctx;
   if (last_submit_failure)
      *last_submit_failure = NULL;
   return NULL;
}
#pragma comment(linker, "/alternatename:panfrost_wddm_context_reset_source=d3d10umd_no_reset_source")

/* 设备状态推进。REMOVED 优先、LOST 次之（D3D9Lost.h 的
 * NextState），只有状态真的变化才写一行：对象是设备，原因是来源与返回码，
 * 之后同一状态的入口拒绝只计数。detail 放下
 * reset_status（复位状态）或 fullscreen 标志（全屏交帧失败），其它来源传 0。
 * cause 是写在行尾的来源细节（复位状态的真实来源与提交失败的原因），没有时
 * 传 NULL。 */
static void
D3D9DeviceStateAdvance(D3D9Device *device, unsigned incoming,
                       unsigned long hr, const char *source, unsigned detail,
                       const char *cause)
{
   if (!device)
      return;

   const unsigned before = device->device_state;
   const unsigned after = d3d10umd_d9lost::NextState(before, incoming);
   if (after == before)
      return;

   device->device_state = after;
   device->device_state_hr = hr;
   if (after == d3d10umd_d9lost::DEVICE_REMOVED) {
      D3D9Warnf("device removed owner=d3d9-lost source=%s device=%p "
                "previous=%s hr=0x%08lx detail=%u%s%s -> every later entry "
                "returns D3DDDIERR_DEVICEREMOVED (0x%08lx)\n",
                source, (void *)device,
                d3d10umd_d9lost::DeviceStateName(before),
                (unsigned long)hr, detail, cause ? " " : "",
                cause ? cause : "",
                d3d10umd_d9lost::D3DDDIERR_DEVICEREMOVED_VALUE);
   } else if (after == d3d10umd_d9lost::DEVICE_LOST) {
      D3D9Warnf("device lost owner=d3d9-lost source=%s device=%p "
                "previous=%s hr=0x%08lx detail=%u%s%s -> submit entries return "
                "D3DDDIERR_DEVICEREMOVED until the runtime Reset rebuilds "
                "the primary surface\n",
                source, (void *)device,
                d3d10umd_d9lost::DeviceStateName(before),
                (unsigned long)hr, detail, cause ? " " : "",
                cause ? cause : "");
   }
}

/* 所有入口共用的设备状态门。检查完 hDevice 非空之后调。
 * 先轮询 pipe 的复位状态（读一次即清，pan_csf.c 的 get_device_reset_status），
 * 再按 D3D9Lost.h 的 EntryResultHr 决定放行还是返回 D3DDDIERR_DEVICEREMOVED。
 * 复位状态非零不一定是内核复位：panfrost 在提交失败之后读回被拒、等待报设备
 * 丢失时也置它。移除行写 pipe 的复位状态值与 panfrost 记下的来源（含最近一次
 * 提交失败的原因），kernel=yes 才是内核报的复位或设备移除。allow_lost 只给
 * 运行时 Reset 重建会走的入口：CreateResource / OpenResource /
 * CreateResource2 / SetDisplayMode。被挡的入口第一次写一行原因，之后只
 * 计数（device_state_hits）。 */
HRESULT
D3D9DeviceStateGate(D3D9Device *device, bool allow_lost, const char *entry)
{
   if (!device)
      return E_INVALIDARG;

   if (device->device_state != d3d10umd_d9lost::DEVICE_REMOVED &&
       device->pipe && device->pipe->get_device_reset_status) {
      const unsigned reset_status =
         (unsigned)device->pipe->get_device_reset_status(device->pipe);
      if (d3d10umd_d9lost::PipeResetIsRemoval(reset_status)) {
         const char *reset_source = NULL;
         const char *submit_failure = NULL;
         char cause[192];

         if (device->screen_cookie)
            reset_source = panfrost_wddm_context_reset_source(device->pipe,
                                                              &submit_failure);
         d3d10umd_d9lost::FormatResetCause(cause, sizeof(cause), reset_status,
                                           reset_source, submit_failure);
         D3D9DeviceStateAdvance(
            device, d3d10umd_d9lost::DEVICE_REMOVED,
            d3d10umd_d9lost::D3DDDIERR_DEVICEREMOVED_VALUE,
            "pipe-reset-status", reset_status, cause);
      }
   }

   const unsigned long result = d3d10umd_d9lost::EntryResultHr(
      device->device_state, allow_lost);
   if (!result)
      return S_OK;

   device->device_state_hits++;
   if (device->device_state_hits == 1) {
      D3D9Warnf("entry refused owner=d3d9-lost state=%s entry=%s device=%p "
                "allow_lost=%u state_hr=0x%08lx -> "
                "D3DDDIERR_DEVICEREMOVED (0x%08lx); later refusals only "
                "counted (miss #1)\n",
                d3d10umd_d9lost::DeviceStateName(device->device_state), entry,
                (void *)device, allow_lost ? 1u : 0u,
                (unsigned long)device->device_state_hr,
                d3d10umd_d9lost::D3DDDIERR_DEVICEREMOVED_VALUE);
   }
   return (HRESULT)result;
}

/* 运行时回调返回失败后记状态。fullscreen_flip = 这帧是全屏
 * 翻页（只带 Flip 一类标志）：它的失败按可恢复的丢失处理，因为全屏独占的
 * Present 失败就是失去焦点/独占模式那一类，运行时随后用 Reset 重建资源。
 * 窗口帧的普通失败不改设备状态；回设备移除/丢失码时照判，窗口路径与加本
 * 判定之前相同。 */
void
D3D9DeviceRecordCallback(D3D9Device *device, HRESULT hr, bool fullscreen_flip,
                         const char *source)
{
   if (!device || SUCCEEDED(hr))
      return;

   const unsigned state = d3d10umd_d9lost::StateForCallback(
      device->device_state, (unsigned long)hr, fullscreen_flip);
   D3D9DeviceStateAdvance(device, state, (unsigned long)hr, source,
                          fullscreen_flip ? 1u : 0u, NULL);
}

/* 运行时 Reset 的资源重建观察点。Reset 在 DDI 层没有专门
 * 入口：运行时销毁旧资源、按新交换链参数重建，驱动看到的是 CreateResource
 * 带 Flags.Primary 的新主表面。这里清可恢复的丢失（REMOVED 是终态，不清），
 * 作废主表面扫描记录（旧主表面的分配即将随旧资源销毁），下一次
 * SetDisplayMode 会按新模式记一次换模式。 */
void
D3D9DeviceObserveResetRebuild(D3D9Device *device, HANDLE resource,
                              UINT format, UINT width, UINT height)
{
   if (!device)
      return;

   const unsigned before = device->device_state;
   device->device_reset_rebuilds++;
   device->scanout_valid = false;
   device->scanout_allocation = 0;
   device->scanout_resource = NULL;
   device->device_state = d3d10umd_d9lost::StateAfterResetRebuild(before);
   if (before == d3d10umd_d9lost::DEVICE_LOST &&
       device->device_state == d3d10umd_d9lost::DEVICE_OK) {
      device->device_state_hits = 0;
      D3D9Warnf("device lost cleared owner=d3d9-lost source=reset-rebuild "
                "resource=%p format=%u size=%ux%u device=%p rebuilds=%u -> "
                "state=ok\n",
                (void *)resource, format, width, height, (void *)device,
                device->device_reset_rebuilds);
   } else {
      D3D9Tracef("primary rebuilt owner=d3d9-lost resource=%p format=%u "
                 "size=%ux%u device=%p state=%s rebuilds=%u\n",
                 (void *)resource, format, width, height, (void *)device,
                 d3d10umd_d9lost::DeviceStateName(device->device_state),
                 device->device_reset_rebuilds);
   }
}

/* 提交失败后再查一次设备状态。整卡复位往往在失败的这一条
 * 入口上才被 panfrost 记为 reset_status（D3D9DeviceStateGate 调用的
 * get_device_reset_status 读一次即清）；查到就把返回码换成
 * D3DDDIERR_DEVICEREMOVED，应用看到的第一次失败就是设备已走，不用等下一次
 * 入口。 */
HRESULT
D3D9DeviceFailureResult(D3D9Device *device, HRESULT failure, const char *entry)
{
   if (SUCCEEDED(failure))
      return failure;

   const HRESULT gate = D3D9DeviceStateGate(device, false, entry);
   return FAILED(gate) ? gate : failure;
}

/* 入口门的两个短宏在 D3D9Private.h（D3D9_STATE_GATE /
 * D3D9_STATE_GATE_ALLOW_LOST），资源与绘制文件共用。 */

/* 采样器槽号 0..15 是像素采样器、256..260 是位移图与顶点
 * 纹理采样器（换算在 D3D9StateConvert.h），16..255 是 SDK 未定义的空档：
 * 运行时不该发，收下按元数据保留，按"拒绝要写原因"记一次（之后只计数，
 * 同 D3D9WarnOncef 的一次口径）。 */
static void
D3D9WarnInactiveTextureStage(UINT stage)
{
   if (!d3d10umd_d9state::TextureStageValid(stage)) {
      static volatile LONG logged;
      D3D9WarnOncef(
         &logged,
         "inactive D3D9 texture stage owner=d3d9-state "
         "reason=stage-slot-out-of-defined-ranges "
         "compatibility=retain-metadata stage=%u\n",
         stage);
   }
}

static HRESULT APIENTRY
D3D9SetTexture(HANDLE hDevice, UINT stage, HANDLE hTexture)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || stage >= ARRAYSIZE(device->textures))
      return E_INVALIDARG;
   D3D9Tracef("SetTexture stage=%u texture=%p\n", stage, hTexture);
   device->bind_calls.set_texture++;
   D3D9_STATE_GATE(device, "SetTexture");
   D3D9WarnInactiveTextureStage(stage);
   device->textures[stage] = hTexture;
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetPixelShader(HANDLE hDevice, HANDLE shader)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("SetPixelShader shader=%p\n", shader);
   if (!device)
      return E_INVALIDARG;
   device->bind_calls.set_ps++;
   D3D9_STATE_GATE(device, "SetPixelShader");
   device->pixel_shader = shader;
   return S_OK;
}

static void
D3D9TraceVertexElements(UINT count, const D3DDDIVERTEXELEMENT *elements)
{
   if (!elements)
      return;

   for (UINT i = 0; i < count; ++i) {
      D3D9Tracef("  elem[%u] stream=%u offset=%u type=%u method=%u "
                 "usage=%u usage_index=%u\n",
                 i, elements[i].Stream, elements[i].Offset,
                 elements[i].Type, elements[i].Method, elements[i].Usage,
                 elements[i].UsageIndex);
   }
}

static HRESULT APIENTRY
D3D9SetVertexShaderFunc(HANDLE hDevice, HANDLE shader)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("SetVertexShaderFunc shader=%p\n", shader);
   if (!device)
      return E_INVALIDARG;
   device->bind_calls.set_vs++;
   D3D9_STATE_GATE(device, "SetVertexShaderFunc");
   device->vertex_shader_func = shader;
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetVertexShaderDecl(HANDLE hDevice, HANDLE decl)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("SetVertexShaderDecl decl=%p\n", decl);
   if (!device)
      return E_INVALIDARG;
   device->bind_calls.set_decl++;
   D3D9_STATE_GATE(device, "SetVertexShaderDecl");
   device->vertex_shader_decl = decl;
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetIndicesUm(HANDLE hDevice, UINT stride, const void *indices)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device)
      return E_INVALIDARG;
   D3D9_STATE_GATE(device, "SetIndicesUm");
   D3D9Tracef("SetIndicesUm stride=%u ptr=%p\n", stride, indices);
   device->index_buffer = NULL;
   device->index_sysmem = indices;
   device->index_stride = stride;
   return S_OK;
}

static HRESULT APIENTRY
D3D9ValidateDevice(HANDLE hDevice, D3DDDIARG_VALIDATETEXTURESTAGESTATE *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device)
      return E_INVALIDARG;
   D3D9Tracef("ValidateDevice data=%p\n", (void *)data);
   D3D9_STATE_GATE(device, "ValidateDevice");
   if (data) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged,
                    "WARNING: D3D9 ValidateDevice is approximated; "
                    "reporting one pass without full state validation\n");
      data->NumPasses = 1;
   }
   return S_OK;
}

#define D3D9_OK_STUB_1(name, type) \
static HRESULT APIENTRY \
name(HANDLE hDevice, type *arg) \
{ \
   (void)hDevice; \
   (void)arg; \
   D3D9Warnf("emulation no-op " #name "\n"); \
   return S_OK; \
}

/* 记一次名字后只计数、返回 E_NOTIMPL 的桩（判定在
 * D3D9FuncTable.h，单测核对"第一次记、之后只计数"），生成与填表都按处置表
 * D3D9_DEVICE_FUNCS 走，见文件底部的 D3D9FillDeviceFuncs。 */

static HRESULT APIENTRY
D3D9SetRenderState(HANDLE hDevice, const D3DDDIARG_RENDERSTATE *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || data->State >= ARRAYSIZE(device->render_states))
      return E_INVALIDARG;
   D3D9Tracef("SetRenderState state=%u value=0x%08x\n",
              data->State, data->Value);
   device->bind_calls.set_render_state++;
   D3D9_STATE_GATE(device, "SetRenderState");

   /* 旧式点画行在 D3D9 DDI 里没有使能状态。运行时仍可能把它们当作
    * 无效的状态块数据恢复。 */
   if (data->State >= D3DDDIRS_STIPPLEPATTERN00 &&
       data->State <= D3DDDIRS_STIPPLEPATTERN31) {
      device->render_states[data->State] = data->Value;
      return S_OK;
   }

   /* Windows D3D9 运行时在建设备初始状态块时会恢复 DEPTHBIAS（195）与
    * WRAP8（198）之间未分配的 DDI 槽。这些槽没有记载的光栅化含义，但拒绝
    * 它们会让建设备失败。它们在枚举 switch 之外处理，因为它们有意没有
    * D3DDDIRENDERSTATETYPE 枚举名。 */
   if ((UINT)data->State == 196u || (UINT)data->State == 197u) {
      static volatile LONG logged;
      D3D9WarnOncef(
         &logged,
         "D3D9 runtime reserved render state owner=d3d9-state "
         "reason=unassigned-ddi-slot fallback=ignore-runtime-metadata "
         "state=%u value=0x%08x\n",
         data->State, data->Value);
      device->render_states[data->State] = data->Value;
      return S_OK;
   }

   switch (data->State) {
   /* 取值的处置在 D3D9StateConvert.h 的 RenderStateValueCheck。USEW 收下并存
    * 原值：设备不报 D3DPRASTERCAPS_WBUFFER，深度缓冲按 Z 工作（深度状态的键
    * 只看取值是否为 D3DZB_FALSE）。 */
   case D3DDDIRS_ZENABLE:
      switch (d3d10umd_d9state::RenderStateValueCheck(data->State,
                                                      data->Value)) {
      case d3d10umd_d9state::RS_INVALID:
         {
            static volatile LONG logged;
            D3D9WarnOncef(
               &logged,
               "invalid D3D9 render state value owner=d3d9-state "
               "reason=zenable-value-not-in-d3dzbuffertype "
               "action=reject-invalid-arg device=%p state=%u value=0x%08x\n",
               (void *)device, data->State, data->Value);
            return E_INVALIDARG;
         }
      case d3d10umd_d9state::RS_ACCEPT_FALLBACK:
         {
            static volatile LONG logged;
            D3D9WarnOncef(
               &logged,
               "unsupported D3D9 W-buffer owner=d3d9-state "
               "reason=wbuffer-cap-not-advertised fallback=z-buffer "
               "state=%u value=%u\n",
               data->State, data->Value);
         }
         break;
      default:
         break;
      }
      break;
   case D3DDDIRS_SHADEMODE:
      if (data->Value != D3DSHADE_FLAT &&
          data->Value != D3DSHADE_GOURAUD &&
          data->Value != D3DSHADE_PHONG)
         return E_INVALIDARG;
      /* 未报 PHONG 时 D3D9 把它定义为 GOURAUD 的回退；光栅化器已经实现
       * 这一映射。 */
      break;
   case D3DDDIRS_DITHERENABLE:
      if (data->Value > TRUE)
         return E_INVALIDARG;
      if (data->Value) {
         static volatile LONG logged;
         D3D9WarnOncef(
            &logged,
            "unsupported D3D9 dithering owner=d3d9-state "
            "reason=dithering-not-advertised-or-implemented "
            "fallback=draw-without-dithering\n");
      }
      break;
   case D3DDDIRS_LASTPIXEL:
      if (data->Value > TRUE)
         return E_INVALIDARG;
      break;
   /* 填充模式收下三个 SDK 取值转 fill_front/fill_back。
    * 绘制路径把三角形转成点或边，panfrost 不消费多边形填充字段
    * 也不再意味着只能画实心；个别无法转换的组合在绘制处记具体退路。 */
   case D3DDDIRS_FILLMODE:
      if (!d3d10umd_d9state::FillModeValid(data->Value))
         return E_INVALIDARG;
      break;
   /* 深度偏移不再忽略，DEPTHBIAS 与 SLOPESCALEDEPTHBIAS 按
    * DWORD 位型重解释成 float 进光栅化状态的 offset_units/offset_scale
    * （D3D9CreateRasterizerState），换算与单位口径在 D3D9StateConvert.h。 */
   case D3DDDIRS_DEPTHBIAS:
   case D3DDDIRS_SLOPESCALEDEPTHBIAS:
      break;
   case D3DDDIRS_MULTISAMPLEANTIALIAS:
      if (data->Value > TRUE)
         return E_INVALIDARG;
      if (!data->Value) {
         static volatile LONG logged;
         D3D9WarnOncef(
            &logged,
            "unsupported D3D9 multisample toggle owner=d3d9-state "
            "reason=per-draw-msaa-disable-not-implemented "
            "fallback=keep-msaa-enabled\n");
      }
      break;
   case D3DDDIRS_ANTIALIASEDLINEENABLE:
      if (data->Value > TRUE)
         return E_INVALIDARG;
      if (data->Value) {
         static volatile LONG logged;
         D3D9WarnOncef(
            &logged,
            "unsupported D3D9 antialiased lines owner=d3d9-state "
            "reason=line-antialiasing-not-implemented "
            "fallback=draw-unantialiased\n");
      }
      break;
   /* 双源混合的 SRCCOLOR2 族四个状态都收（换算在 BlendFactorToPipe）。
    * BOTHSRCALPHA 族只在 SRCBLEND 上有意义，用在其余三个状态上是参数无效。 */
   case D3DDDIRS_SRCBLEND:
   case D3DDDIRS_DESTBLEND:
   case D3DDDIRS_SRCBLENDALPHA:
   case D3DDDIRS_DESTBLENDALPHA:
      if (d3d10umd_d9state::RenderStateValueCheck(data->State, data->Value) ==
          d3d10umd_d9state::RS_INVALID) {
         static volatile LONG logged;
         D3D9WarnOncef(
            &logged,
            "invalid D3D9 blend factor owner=d3d9-state "
            "reason=both-src-alpha-factor-only-valid-for-srcblend "
            "action=reject-invalid-arg device=%p state=%u factor=%u\n",
            (void *)device, data->State, data->Value);
         return E_INVALIDARG;
      }
      break;
   case D3DDDIRS_WRAP0:
   case D3DDDIRS_WRAP1:
   case D3DDDIRS_WRAP2:
   case D3DDDIRS_WRAP3:
   case D3DDDIRS_WRAP4:
   case D3DDDIRS_WRAP5:
   case D3DDDIRS_WRAP6:
   case D3DDDIRS_WRAP7:
   case D3DDDIRS_WRAP8:
   case D3DDDIRS_WRAP9:
   case D3DDDIRS_WRAP10:
   case D3DDDIRS_WRAP11:
   case D3DDDIRS_WRAP12:
   case D3DDDIRS_WRAP13:
   case D3DDDIRS_WRAP14:
   case D3DDDIRS_WRAP15:
      /* 坐标环绕：收下存原值，绘制时由几何着色器换算（D3D9Draw.cpp 的
       * D3D9GetWrapGs）。低 4 位以外的位 SDK 没有定义，掩码只取低 4 位。 */
      {
         if (d3d10umd_d9wrap::WrapValueHasUndefinedBits(data->Value)) {
            static volatile LONG logged;
            D3D9WarnOncef(
               &logged,
               "D3D9 coordinate wrapping owner=d3d9-state "
               "reason=wrap-value-has-bits-outside-d3dwrapcoord-0-3 "
               "fallback=use-low-4-bits device=%p state=%u value=0x%08x\n",
               (void *)device, data->State, data->Value);
         }
         device->render_states[data->State] = data->Value;

         unsigned wrap_values[d3d10umd_d9wrap::WRAP_STATE_COUNT];
         for (unsigned i = 0; i < d3d10umd_d9wrap::WRAP_STATE_COUNT; ++i)
            wrap_values[i] = device->render_states[
               d3d10umd_d9wrap::WrapStateForIndex(i)];
         device->wrap_states_set =
            d3d10umd_d9wrap::WrapAnyStateSet(wrap_values);
         return S_OK;
      }
   case D3DDDIRS_PATCHEDGESTYLE:
      if (data->Value == D3DPATCHEDGE_DISCRETE)
         break;
      goto unsupported_tessellation_state;
   case D3DDDIRS_POSITIONDEGREE:
      if (data->Value == D3DDEGREE_CUBIC)
         break;
      goto unsupported_tessellation_state;
   case D3DDDIRS_NORMALDEGREE:
      if (data->Value == D3DDEGREE_LINEAR)
         break;
      goto unsupported_tessellation_state;
   case D3DDDIRS_MINTESSELLATIONLEVEL:
   case D3DDDIRS_MAXTESSELLATIONLEVEL:
   case D3DDDIRS_ADAPTIVETESS_Z:
   case D3DDDIRS_PATCHSEGMENTS:
      if (data->Value == 0x3f800000u)
         break;
      goto unsupported_tessellation_state;
   case D3DDDIRS_ADAPTIVETESS_X:
   case D3DDDIRS_ADAPTIVETESS_Y:
   case D3DDDIRS_ADAPTIVETESS_W:
   case D3DDDIRS_ENABLEADAPTIVETESSELLATION:
   case D3DDDIRS_DELETERTPATCH:
      if (!data->Value)
         break;
unsupported_tessellation_state:
      {
         static volatile LONG logged;
         D3D9WarnOncef(
            &logged,
            "unsupported D3D9 tessellation state owner=d3d9-state "
            "reason=patch-tessellation-not-implemented "
            "fallback=ignore-unadvertised-state state=%u value=0x%08x\n",
            data->State, data->Value);
         break;
      }
   case D3DDDIRS_COLORWRITEENABLE:
   case D3DDDIRS_COLORWRITEENABLE1:
   case D3DDDIRS_COLORWRITEENABLE2:
   case D3DDDIRS_COLORWRITEENABLE3:
      if (data->Value & ~(D3DCOLORWRITEENABLE_RED |
                          D3DCOLORWRITEENABLE_GREEN |
                          D3DCOLORWRITEENABLE_BLUE |
                          D3DCOLORWRITEENABLE_ALPHA))
         return E_INVALIDARG;
      break;
   /* 由 D3D9 的绘制、着色器或帧缓冲路径直接使用。 */
   case D3DDDIRS_ZWRITEENABLE:
   case D3DDDIRS_ALPHATESTENABLE:
   case D3DDDIRS_CULLMODE:
   case D3DDDIRS_ZFUNC:
   case D3DDDIRS_ALPHAREF:
   case D3DDDIRS_ALPHAFUNC:
   case D3DDDIRS_ALPHABLENDENABLE:
   case D3DDDIRS_FOGENABLE:
   case D3DDDIRS_FOGCOLOR:
   case D3DDDIRS_FOGTABLEMODE:
   case D3DDDIRS_FOGSTART:
   case D3DDDIRS_FOGEND:
   case D3DDDIRS_FOGDENSITY:
   case D3DDDIRS_STENCILENABLE:
   case D3DDDIRS_STENCILFAIL:
   case D3DDDIRS_STENCILZFAIL:
   case D3DDDIRS_STENCILPASS:
   case D3DDDIRS_STENCILFUNC:
   case D3DDDIRS_STENCILREF:
   case D3DDDIRS_STENCILMASK:
   case D3DDDIRS_STENCILWRITEMASK:
   case D3DDDIRS_CLIPPLANEENABLE:
   case D3DDDIRS_POINTSIZE:
   case D3DDDIRS_POINTSIZE_MIN:
   case D3DDDIRS_POINTSPRITEENABLE:
   case D3DDDIRS_POINTSIZE_MAX:
   case D3DDDIRS_MULTISAMPLEMASK:
   case D3DDDIRS_BLENDOP:
   case D3DDDIRS_SCISSORTESTENABLE:
   case D3DDDIRS_TWOSIDEDSTENCILMODE:
   case D3DDDIRS_CCW_STENCILFAIL:
   case D3DDDIRS_CCW_STENCILZFAIL:
   case D3DDDIRS_CCW_STENCILPASS:
   case D3DDDIRS_CCW_STENCILFUNC:
   case D3DDDIRS_BLENDFACTOR:
   case D3DDDIRS_SRGBWRITEENABLE:
   case D3DDDIRS_SEPARATEALPHABLENDENABLE:
   case D3DDDIRS_BLENDOPALPHA:
      break;
   /* Windows 运行时生成的固定功能着色器负责这些状态。 */
   case D3DDDIRS_SPECULARENABLE:
   case D3DDDIRS_TEXTUREFACTOR:
   case D3DDDIRS_CLIPPING:
   case D3DDDIRS_LIGHTING:
   case D3DDDIRS_AMBIENT:
   case D3DDDIRS_FOGVERTEXMODE:
   case D3DDDIRS_RANGEFOGENABLE:
   case D3DDDIRS_COLORVERTEX:
   case D3DDDIRS_LOCALVIEWER:
   case D3DDDIRS_NORMALIZENORMALS:
   case D3DDDIRS_DIFFUSEMATERIALSOURCE:
   case D3DDDIRS_SPECULARMATERIALSOURCE:
   case D3DDDIRS_AMBIENTMATERIALSOURCE:
   case D3DDDIRS_EMISSIVEMATERIALSOURCE:
   case D3DDDIRS_VERTEXBLEND:
   case D3DDDIRS_INDEXEDVERTEXBLENDENABLE:
   case D3DDDIRS_TWEENFACTOR:
   case D3DDDIRS_POINTSCALEENABLE:
   case D3DDDIRS_POINTSCALE_A:
   case D3DDDIRS_POINTSCALE_B:
   case D3DDDIRS_POINTSCALE_C:
      break;
   /* 不支持的旧式光栅效果保持不生效。 */
   case D3DDDIRS_LINEPATTERN:
   case D3DDDIRS_ZVISIBLE:
   case D3DDDIRS_EDGEANTIALIAS:
   case D3DDDIRS_COLORKEYENABLE:
   case D3DDDIRS_OLDALPHABLENDENABLE:
   case D3DDDIRS_ZBIAS:
   case D3DDDIRS_TRANSLUCENTSORTINDEPENDENT:
   case D3DDDIRS_COLORKEYBLENDENABLE:
      if (data->Value) {
         static volatile LONG logged;
         D3D9WarnOncef(
            &logged,
            "unsupported D3D9 legacy raster state owner=d3d9-state "
            "reason=legacy-effect-not-implemented "
            "fallback=ignore-unadvertised-state state=%u value=0x%08x\n",
            data->State, data->Value);
      }
      break;
   /* 运行时与调试用的元数据，这里不直接影响光栅化。 */
   case D3DDDIRS_SCENECAPTURE:
   case D3DDDIRS_SOFTWAREVERTEXPROCESSING:
   case D3DDDIRS_DEBUGMONITORTOKEN:
      break;
   default:
      {
         static volatile LONG logged[256];
         D3D9WarnOncef(
            &logged[data->State],
            "unsupported D3D9 render state owner=d3d9-state "
            "reason=state-not-classified-or-implemented "
            "action=reject state=%u value=0x%08x\n",
            data->State, data->Value);
         return E_NOTIMPL;
      }
   }

   device->render_states[data->State] = data->Value;
   return S_OK;
}

static HRESULT APIENTRY
D3D9UpdateWInfo(HANDLE hDevice, const D3DDDIARG_WINFO *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data)
      return E_INVALIDARG;
   D3D9Tracef("UpdateWInfo wnear=%f wfar=%f\n", data->WNear, data->WFar);
   D3D9_STATE_GATE(device, "UpdateWInfo");
   device->winfo = *data;
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetScissorRect(HANDLE hDevice, const RECT *rect)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !rect || rect->right < rect->left ||
       rect->bottom < rect->top)
      return E_INVALIDARG;

   D3D9Tracef("SetScissorRect l=%ld t=%ld r=%ld b=%ld\n",
              (long)rect->left, (long)rect->top, (long)rect->right,
              (long)rect->bottom);
   /* 直接改 pipe 的剪裁状态；u_blitter 的内部绘制会保存并恢复这一项，见
    * D3D9Private.h 的 pipe_lock 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "SetScissorRect");
   D3D9_STATE_GATE(device, "SetScissorRect");
   device->scissor_rect = *rect;

   if (!device->pipe || !device->pipe->set_scissor_states) {
      D3D9Warnf("unsupported D3D9SetScissorRect without pipe scissor hook\n");
      return E_NOTIMPL;
   }

   struct pipe_scissor_state state;
   state.minx = rect->left < 0 ? 0 : rect->left;
   state.miny = rect->top < 0 ? 0 : rect->top;
   state.maxx = rect->right < 0 ? 0 : rect->right;
   state.maxy = rect->bottom < 0 ? 0 : rect->bottom;
   device->pipe->set_scissor_states(device->pipe, 0, 1, &state);
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetTextureStageState(HANDLE hDevice,
                         const D3DDDIARG_TEXTURESTAGESTATE *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || data->Stage >= ARRAYSIZE(device->texture_stage_states) ||
       data->State >= ARRAYSIZE(device->texture_stage_states[0]))
      return E_INVALIDARG;
   D3D9Tracef("SetTextureStageState stage=%u state=%u value=0x%08x\n",
              data->Stage, data->State, data->Value);
   D3D9_STATE_GATE(device, "SetTextureStageState");
   D3D9WarnInactiveTextureStage(data->Stage);
   switch (data->State) {
   /* Windows 运行时负责固定功能纹理合并，这些值随生成的固定功能着色器
    * 一起传下来。 */
   case D3DDDITSS_COLOROP:
   case D3DDDITSS_COLORARG1:
   case D3DDDITSS_COLORARG2:
   case D3DDDITSS_ALPHAOP:
   case D3DDDITSS_ALPHAARG1:
   case D3DDDITSS_ALPHAARG2:
   case D3DDDITSS_TEXCOORDINDEX:
   case D3DDDITSS_COLORARG0:
   case D3DDDITSS_ALPHAARG0:
   case D3DDDITSS_RESULTARG:
   case D3DDDITSS_CONSTANT:
      break;
   case D3DDDITSS_TEXTUREMAP:
      if (data->Value) {
         static volatile LONG logged;
         D3D9WarnOncef(
            &logged,
            "unsupported D3D9 texture-map state owner=d3d9-state "
            "reason=nonzero-texture-map-state-not-implemented "
            "action=reject stage=%u value=0x%08x\n",
            data->Stage, data->Value);
         return E_NOTIMPL;
      }
      break;
   /* 这些值由采样器设置、投影纹理处理或 D3D9CreateNinePsConstants() 直接
    * 使用。 */
   case D3DDDITSS_BUMPENVMAT00:
   case D3DDDITSS_BUMPENVMAT01:
   case D3DDDITSS_BUMPENVMAT10:
   case D3DDDITSS_BUMPENVMAT11:
   case D3DDDITSS_MIPMAPLODBIAS:
   case D3DDDITSS_MAXMIPLEVEL:
   case D3DDDITSS_BUMPENVLSCALE:
   case D3DDDITSS_BUMPENVLOFFSET:
      break;
   /* 边框色不再是"未实现"——D3D9FillSamplerState 把它拆位进
    * pipe_sampler_state 的 border_color，BORDER 寻址（CLAMP_TO_BORDER）生效
    * 时随采样使用，panfrost 把 border_color 写进采样器描述字。 */
   case D3DDDITSS_BORDERCOLOR:
      break;
   case D3DDDITSS_ADDRESSU:
   case D3DDDITSS_ADDRESSV:
   case D3DDDITSS_ADDRESSW:
      if (data->Value < D3DTADDRESS_WRAP ||
          data->Value > D3DTADDRESS_MIRRORONCE)
         return E_INVALIDARG;
      /* 五个取值都按 D3D9 语义换算（BORDER→CLAMP_TO_BORDER
       * 配自定义边框色、MIRRORONCE→MIRROR_CLAMP_TO_EDGE），不走
       * 退化迁就，也没有 approximated 提示行。 */
      break;
   case D3DDDITSS_MINFILTER:
   case D3DDDITSS_MAGFILTER:
      if (data->Value != D3DTEXF_POINT &&
          data->Value != D3DTEXF_LINEAR &&
          data->Value != D3DTEXF_ANISOTROPIC) {
         static volatile LONG logged;
         D3D9WarnOncef(
            &logged,
            "unsupported D3D9 texture filter owner=d3d9-state "
            "reason=filter-not-advertised-or-implemented "
            "action=reject stage=%u state=%u filter=%u\n",
            data->Stage, data->State, data->Value);
         return E_NOTIMPL;
      }
      break;
   case D3DDDITSS_MIPFILTER:
      if (data->Value != D3DTEXF_NONE &&
          data->Value != D3DTEXF_POINT &&
          data->Value != D3DTEXF_LINEAR)
         return E_INVALIDARG;
      break;
   case D3DDDITSS_MAXANISOTROPY:
      if (!data->Value || data->Value > 16)
         return E_INVALIDARG;
      break;
   case D3DDDITSS_SRGBTEXTURE:
      /* BOOL 取值的 D3D9 采样器状态保留调用方给的 DWORD 原值。原生驱动接受
       * 任意非零值，并在建采样器状态时按 TRUE 解释。 */
      break;
   case D3DDDITSS_TEXTURETRANSFORMFLAGS:
      /* 这些标志由运行时固定功能转换器负责，原生驱动连非规范值也保留。
       * 下面低位计数只作为参考前端生成常量布局的提示。 */
      break;
   case D3DDDITSS_ELEMENTINDEX:
      if (data->Value) {
         static volatile LONG logged;
         D3D9WarnOncef(
            &logged,
            "inactive D3D9 texture element state owner=d3d9-state "
            "reason=multi-element-texture-not-advertised-or-implemented "
            "compatibility=retain-metadata stage=%u state=%u value=0x%08x\n",
            data->Stage, data->State, data->Value);
      }
      break;
   case D3DDDITSS_DMAPOFFSET:
      if (data->Value) {
         static volatile LONG logged;
         D3D9WarnOncef(
            &logged,
            "inactive D3D9 displacement-map state owner=d3d9-state "
            "reason=presampled-displacement-map-not-advertised-or-implemented "
            "compatibility=retain-metadata stage=%u state=%u value=0x%08x\n",
            data->Stage, data->State, data->Value);
      }
      break;
   case D3DDDITSS_DISABLETEXTURECOLORKEY:
      if (data->Value > TRUE)
         return E_INVALIDARG;
      if (!data->Value) {
         static volatile LONG logged;
         D3D9WarnOncef(
            &logged,
            "unsupported D3D9 texture color key owner=d3d9-state "
            "reason=texture-color-keying-not-implemented "
            "action=reject-enable stage=%u\n",
            data->Stage);
         return E_NOTIMPL;
      }
      break;
   case D3DDDITSS_TEXTURECOLORKEYVAL:
      /* 只是元数据。DISABLETEXTURECOLORKEY 初始化为 TRUE，尝试启用不支持的
       * 操作已在上面拒绝。 */
      break;
   default:
      return E_INVALIDARG;
   }
   if (data->Stage == 0 && data->State == D3DDDITSS_TEXTURETRANSFORMFLAGS) {
      const UINT count = data->Value & 0xff;
      if (count >= D3DTTFF_COUNT1 && count <= D3DTTFF_COUNT4) {
         device->texture_transform_count = count;
         device->texture_transform_count_pending = TRUE;
         device->texture_transform_count_consumed = FALSE;
      } else if (!data->Value) {
         device->texture_transform_count = 0;
         device->texture_transform_count_pending = FALSE;
         device->texture_transform_count_consumed = FALSE;
      }
   }
   device->texture_stage_states[data->Stage][data->State] = data->Value;
   return S_OK;
}

static HRESULT APIENTRY
D3D9MultiplyTransform(HANDLE hDevice, const D3DDDIARG_MULTIPLYTRANSFORM *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || data->TransformType >= ARRAYSIZE(device->transforms))
      return E_INVALIDARG;
   D3D9Tracef("MultiplyTransform state=%u\n", data->TransformType);
   D3D9_STATE_GATE(device, "MultiplyTransform");
   D3D9MatrixMultiply(&device->transforms[data->TransformType],
                      &device->transforms[data->TransformType],
                      &data->Matrix);
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetTransform(HANDLE hDevice, const D3DDDIARG_SETTRANSFORM *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || data->TransformType >= ARRAYSIZE(device->transforms))
      return E_INVALIDARG;
   D3D9Tracef("SetTransform state=%u\n", data->TransformType);
   D3D9_STATE_GATE(device, "SetTransform");
   device->transforms[data->TransformType] = data->Matrix;
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetViewport(HANDLE hDevice, const D3DDDIARG_VIEWPORTINFO *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("SetViewport x=%u y=%u w=%u h=%u\n",
              data ? data->X : 0, data ? data->Y : 0,
              data ? data->Width : 0, data ? data->Height : 0);
   if (!device || !data)
      return E_INVALIDARG;
   D3D9_STATE_GATE(device, "SetViewport");
   device->viewport = *data;
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetZRange(HANDLE hDevice, const D3DDDIARG_ZRANGE *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("SetZRange min=%f max=%f\n",
              data ? data->MinZ : 0.0f, data ? data->MaxZ : 0.0f);
   if (!device || !data)
      return E_INVALIDARG;
   if (data->MinZ > data->MaxZ)
      return E_INVALIDARG;
   D3D9_STATE_GATE(device, "SetZRange");
   device->zrange = *data;
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetMaterial(HANDLE hDevice, const D3DDDIARG_SETMATERIAL *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data)
      return E_INVALIDARG;
   D3D9Tracef("SetMaterial diffuse=(%g,%g,%g,%g) power=%g\n",
              data->Diffuse.r, data->Diffuse.g, data->Diffuse.b,
              data->Diffuse.a, data->Power);
   D3D9_STATE_GATE(device, "SetMaterial");
   device->material = *data;
   return S_OK;
}

static HRESULT APIENTRY
D3D9CreateLight(HANDLE hDevice, const D3DDDIARG_CREATELIGHT *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || data->Index >= ARRAYSIZE(device->lights))
      return E_INVALIDARG;
   D3D9Tracef("CreateLight index=%u\n", data->Index);
   D3D9_STATE_GATE(device, "CreateLight");
   memset(&device->lights[data->Index], 0, sizeof(device->lights[data->Index]));
   return S_OK;
}

static HRESULT APIENTRY
D3D9DestroyLight(HANDLE hDevice, const D3DDDIARG_DESTROYLIGHT *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || data->Index >= ARRAYSIZE(device->lights))
      return E_INVALIDARG;
   D3D9Tracef("DestroyLight index=%u\n", data->Index);
   memset(&device->lights[data->Index], 0, sizeof(device->lights[data->Index]));
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetClipPlane(HANDLE hDevice, const D3DDDIARG_SETCLIPPLANE *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || data->Index >= ARRAYSIZE(device->clip_planes))
      return E_INVALIDARG;
   D3D9Tracef("SetClipPlane index=%u\n", data->Index);
   D3D9_STATE_GATE(device, "SetClipPlane");
   memcpy(device->clip_planes[data->Index], data->Plane,
          sizeof(device->clip_planes[data->Index]));
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetPalette(HANDLE hDevice, const D3DDDIARG_SETPALETTE *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || data->PaletteHandle >= ARRAYSIZE(device->palettes))
      return E_INVALIDARG;
   D3D9Tracef("SetPalette handle=%u flags=0x%08x resource=%p\n",
              data->PaletteHandle, data->PaletteFlags, data->hResource);
   D3D9_STATE_GATE(device, "SetPalette");
   device->palettes[data->PaletteHandle].flags = data->PaletteFlags;
   device->palettes[data->PaletteHandle].resource = data->hResource;
   return S_OK;
}

static UINT
D3D9MipLayerCount(const struct pipe_resource *resource)
{
   if (!resource)
      return 0;

   switch (resource->target) {
   case PIPE_TEXTURE_1D_ARRAY:
   case PIPE_TEXTURE_2D_ARRAY:
   case PIPE_TEXTURE_CUBE:
   case PIPE_TEXTURE_CUBE_ARRAY:
      return resource->array_size;
   case PIPE_TEXTURE_3D:
      return resource->depth0;
   default:
      return 1;
   }
}

static unsigned
D3D9GenerateMipFilter(UINT filter)
{
   return filter == D3DDDITEXF_POINT ? PIPE_TEX_FILTER_NEAREST :
      PIPE_TEX_FILTER_LINEAR;
}

static HRESULT APIENTRY
D3D9GenerateMipSubLevels(HANDLE hDevice,
                         const D3DDDIARG_GENERATEMIPSUBLEVELS *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Resource *resource = data ? D3D9CastResource(data->hResource) : NULL;
   if (!device || !device->pipe || !data || !resource ||
       !resource->pipe_resource)
      return E_INVALIDARG;
   D3D9Tracef("GenerateMipSubLevels resource=%p filter=%u\n",
              data->hResource, data->Filter);
   D3D9_STATE_GATE(device, "GenerateMipSubLevels");

   /* util_gen_mipmap 经 u_blitter 绑定并恢复一批状态，与绘制线程共用 pipe，
    * 见 D3D9Private.h 的 pipe_lock 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "GenerateMipSubLevels");
   struct pipe_resource *pipe_resource = resource->pipe_resource;
   if (pipe_resource->target == PIPE_BUFFER || !pipe_resource->last_level)
      return S_OK;
   if (!D3D9UploadSubResource(device, resource, 0))
      return E_FAIL;

   const UINT layer_count = D3D9MipLayerCount(pipe_resource);
   if (!layer_count)
      return E_INVALIDARG;

   if (!util_gen_mipmap(device->pipe, pipe_resource, pipe_resource->format,
                        0, pipe_resource->last_level, 0, layer_count - 1,
                        D3D9GenerateMipFilter(data->Filter))) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "unsupported D3D9GenerateMipSubLevels "
                    "resource=%p target=%u format=%u levels=%u\n",
                    resource, pipe_resource->target, pipe_resource->format,
                    pipe_resource->last_level + 1);
      return E_FAIL;
   }

   resource->autogen_mipmap_dirty = false;
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetDisplayMode(HANDLE hDevice, const D3DDDIARG_SETDISPLAYMODE *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("SetDisplayMode resource=%p sub=%u\n",
              data ? data->hResource : NULL,
              data ? data->SubResourceIndex : 0);

   if (!device || !data || !data->hResource) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "SetDisplayMode rejected owner=d3d9 "
                    "reason=missing-resource hResource=%p sub=%u -> "
                    "E_INVALIDARG\n",
                    data ? data->hResource : NULL,
                    data ? data->SubResourceIndex : 0);
      return E_INVALIDARG;
   }

   if (!device->callbacks.pfnSetDisplayModeCb) {
      D3D9Warnf("unsupported D3D9SetDisplayMode without runtime callback\n");
      return E_NOTIMPL;
   }

   /* SetDisplayMode 是运行时 Reset 重建会走的入口（换模式/还原
    * 桌面模式），LOST 下放行；REMOVED 下挡。 */
   D3D9_STATE_GATE_ALLOW_LOST(device, "SetDisplayMode");

   /* 主表面的分配由建资源路径按新模式建好，这里
    * 只核对。资源与子资源都要看：格式从资源取，宽高从子资源取，Flags.Primary
    * 从资源取（扫描分配才置 D3DDDI_ALLOCATIONINFO2 的 Primary 位）。 */
   D3D9Resource *resource = D3D9CastResource(data->hResource);
   D3D9SubResource *sub =
      D3D9GetSubResource(data->hResource, data->SubResourceIndex);
   if (!resource || !sub) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "SetDisplayMode rejected owner=d3d9 "
                    "reason=invalid-resource hResource=%p sub=%u "
                    "surfaces=%u -> E_INVALIDARG\n",
                    data->hResource, data->SubResourceIndex,
                    resource ? resource->surf_count : 0);
      return E_INVALIDARG;
   }

   d3d10umd_d9present::DisplayModePrimary primary;
   primary.format = resource->format;
   primary.width = sub->width;
   primary.height = sub->height;
   primary.primary_flag = resource->flags.Primary != 0;
   primary.shared = resource->flags.SharedResource != 0;
   primary.allocation = sub->allocation;

   d3d10umd_d9present::DisplayModeState previous;
   memset(&previous, 0, sizeof(previous));
   previous.valid = device->scanout_valid;
   previous.allocation = (unsigned)device->scanout_allocation;
   previous.format = device->scanout_format;
   previous.width = device->scanout_width;
   previous.height = device->scanout_height;

   bool mode_changed = false;
   const d3d10umd_d9present::ModeSwitchDecision decision =
      d3d10umd_d9present::DecideModeSwitch(primary, previous, &mode_changed);

   if (decision == d3d10umd_d9present::MODE_SWITCH_REJECT_NO_ALLOCATION) {
      /* 主表面的子资源没有 KMT 分配句柄。资源可能走了屏建（多面、mip 链、
       * MSAA、格式没有 DXGI 对应值），也可能建分配失败。原因按"拒绝要写
       * 原因"写对象、字段与返回码。 */
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "SetDisplayMode rejected owner=d3d9 "
                    "reason=no-primary-allocation hResource=%p sub=%u "
                    "format=%u size=%ux%u -> E_INVALIDARG\n",
                    data->hResource, data->SubResourceIndex, primary.format,
                    primary.width, primary.height);
      return E_INVALIDARG;
   }

   if (decision == d3d10umd_d9present::MODE_SWITCH_SUBMIT_NOT_PRIMARY) {
      /* 没带 Flags.Primary 的资源，自建分配也没置 Primary 位；照交，由
       * dxgkrnl 裁决，但把原因留下，避免只看到回调的 E_INVALIDARG。 */
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "SetDisplayMode resource=%p sub=%u "
                    "allocation=0x%lx format=%u size=%ux%u "
                    "reason=primary-flag-missing action=submit\n",
                    data->hResource, data->SubResourceIndex,
                    (unsigned long)primary.allocation, primary.format,
                    primary.width, primary.height);
   }

   if (decision == d3d10umd_d9present::MODE_SWITCH_SUBMIT_DEGRADED) {
      /* 建资源时已按原因记过一次不可扫描的格式；这次是换模式时
       * 又遇到了，带上新模式的取值，便于确认是哪一次模式切换。 */
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "SetDisplayMode resource=%p sub=%u "
                    "allocation=0x%lx format=%u size=%ux%u "
                    "reason=format-not-scannable "
                    "action=submit-kernel-downgrades-flip\n",
                    data->hResource, data->SubResourceIndex,
                    (unsigned long)primary.allocation, primary.format,
                    primary.width, primary.height);
   }

   /* 参考实现内核接口层的 setDisplayMode 垫片换运行时回调
    * （垫片同款：主分配句柄进 D3DDDICB_SETDISPLAYMODE，
    * PrivateDriverFormatAttribute 置 0）。失败写对象、字段与取值。 */
   D3DDDICB_SETDISPLAYMODE set_mode;
   memset(&set_mode, 0, sizeof(set_mode));
   set_mode.hPrimaryAllocation = sub->allocation;
   set_mode.PrivateDriverFormatAttribute = 0;
   D3D9Tracef("SetDisplayMode resource=%p sub=%u allocation=0x%lx "
              "format=%u size=%ux%u primary=%u shared=%u scannable=%u "
              "decision=%s mode_changed=%u\n",
              data->hResource, data->SubResourceIndex,
              (unsigned long)primary.allocation, primary.format,
              primary.width, primary.height, primary.primary_flag ? 1u : 0u,
              primary.shared ? 1u : 0u,
              d3d10umd_d9present::PrimaryScanoutFormatOk(primary.format) ?
                 1u : 0u,
              d3d10umd_d9present::ModeSwitchDecisionName(decision),
              mode_changed ? 1u : 0u);
   HRESULT hr = device->callbacks.pfnSetDisplayModeCb(device->hRTDevice,
                                                      &set_mode);
   /* 回调回设备移除码时记进设备状态（换模式不在全屏翻页那条路，
    * 普通失败只按原口径返回，不升级成丢失——私有格式失败码还要
    * 原样交回运行时）。 */
   D3D9DeviceRecordCallback(device, hr, false, "set-display-mode-callback");
   if (FAILED(hr)) {
      if (d3d10umd_d9present::SetDisplayModeHrNeedsPrivateFormat(
             (unsigned long)hr)) {
         /* 内核要私有格式属性。出参由回调写；本前端没有可换的格式，原样
          * 回失败码，不重试（理由见 D3D9Present.h 的常量注释）。 */
         static volatile LONG logged;
         D3D9WarnOncef(&logged, "unsupported D3D9SetDisplayMode resource=%p "
                       "sub=%u allocation=0x%lx format=%u "
                       "requested_private_format_attribute=%u "
                       "reason=private-format-conversion-not-implemented "
                       "action=return-callback-hr\n",
                       data->hResource, data->SubResourceIndex,
                       (unsigned long)primary.allocation, primary.format,
                       set_mode.PrivateDriverFormatAttribute);
      } else {
         D3D9Warnf("SetDisplayMode failed resource=%p sub=%u "
                   "allocation=0x%lx format=%u size=%ux%u hr=0x%08lx\n",
                   data->hResource, data->SubResourceIndex,
                   (unsigned long)primary.allocation, primary.format,
                   primary.width, primary.height, (unsigned long)hr);
      }
   } else {
      /* 成功：记下当前扫描主表面。分配或几何/格式变了就是一次换模式，
       * 详细日志带上一次与这一次，供上板核对。 */
      if (mode_changed) {
         device->scanout_switches++;
         D3D9Tracef("d3d9 display mode switch #%u resource=%p "
                    "allocation=0x%lx format=%u size=%ux%u "
                    "(previous valid=%u allocation=0x%lx format=%u "
                    "size=%ux%u)\n",
                    device->scanout_switches, data->hResource,
                    (unsigned long)primary.allocation, primary.format,
                    primary.width, primary.height, previous.valid ? 1u : 0u,
                    (unsigned long)previous.allocation, previous.format,
                    previous.width, previous.height);
      }
      device->scanout_valid = true;
      device->scanout_resource = data->hResource;
      device->scanout_allocation = sub->allocation;
      device->scanout_format = primary.format;
      device->scanout_width = primary.width;
      device->scanout_height = primary.height;
   }
   D3D9Tracef("SetDisplayMode allocation=0x%lx hr=0x%08lx\n",
              (unsigned long)sub->allocation, (unsigned long)hr);
   return hr;
}

/* 查询四入口拆到 D3D9Query.cpp（真查询：事件挂栅栏、遮挡
 * 用 gallium 计数、三种时间戳）。 */

static HRESULT APIENTRY
D3D9SetIndices(HANDLE hDevice, const D3DDDIARG_SETINDICES *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("SetIndices index=%p stride=%u\n",
              data ? data->hIndexBuffer : NULL, data ? data->Stride : 0);
   if (!device || !data)
      return E_INVALIDARG;

   D3D9_STATE_GATE(device, "SetIndices");
   device->index_buffer = data->hIndexBuffer;
   device->index_sysmem = NULL;
   device->index_stride = data->Stride;
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetStreamSource(HANDLE hDevice, const D3DDDIARG_SETSTREAMSOURCE *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("SetStreamSource stream=%u vb=%p offset=%u stride=%u\n",
              data ? data->Stream : 0, data ? data->hVertexBuffer : NULL,
              data ? data->Offset : 0, data ? data->Stride : 0);
   if (!device || !data || data->Stream >= ARRAYSIZE(device->streams))
      return E_INVALIDARG;

   D3D9_STATE_GATE(device, "SetStreamSource");
   device->streams[data->Stream].vertex_buffer = data->hVertexBuffer;
   device->streams[data->Stream].sysmem = NULL;
   device->streams[data->Stream].offset = data->Offset;
   device->streams[data->Stream].stride = data->Stride;
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetStreamSourceFreq(HANDLE hDevice,
                        const D3DDDIARG_SETSTREAMSOURCEFREQ *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || data->Stream >= ARRAYSIZE(device->streams))
      return E_INVALIDARG;

   D3D9Tracef("SetStreamSourceFreq stream=%u divider=%u\n",
              data->Stream, data->Divider);
   D3D9_STATE_GATE(device, "SetStreamSourceFreq");
   device->streams[data->Stream].divider = data->Divider;
   return S_OK;
}

/* 六个常量入口的越界拒绝写原因行（对象是入口名，字段
 * Register/Count，取值与上限都在行里）。取舍：越界是参数无效类，每次
 * 调用的 Register/Count 可能都不同，逐调用写会把同类错误刷成重复行占满日志，
 * 所以用 D3D9WarnOncef 只把第一次的完整原因写下来（含上限），其余调用
 * 返回 E_INVALIDARG 不重复行占满；WarnOncef 无计数是已记档的公共遗留，这里不做
 * 补计数。 */
static HRESULT APIENTRY
D3D9SetVertexShaderConst(HANDLE hDevice,
                         const D3DDDIARG_SETVERTEXSHADERCONST *data,
                         const void *values)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || (data->Count && !values))
      return E_INVALIDARG;
   D3D9Tracef("SetVertexShaderConst start=%u count=%u\n",
              data->Register, data->Count);
   D3D9_STATE_GATE(device, "SetVertexShaderConst");
   const unsigned limit = (unsigned)ARRAYSIZE(device->vs_float_constants);
   if (!D3D9CheckConstantRange(data->Register, data->Count, limit)) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "rejecting D3D9SetVertexShaderConst "
                    "Register=%u Count=%u limit=%u\n",
                    data->Register, data->Count, limit);
      return E_INVALIDARG;
   }
   if (data->Count)
      memcpy(&device->vs_float_constants[data->Register][0], values,
             (size_t)data->Count * sizeof(device->vs_float_constants[0]));
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetStreamSourceUm(HANDLE hDevice,
                      const D3DDDIARG_SETSTREAMSOURCEUM *data,
                      const void *sysmem)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || data->Stream >= ARRAYSIZE(device->streams))
      return E_INVALIDARG;

   D3D9_STATE_GATE(device, "SetStreamSourceUm");
   D3D9Tracef("SetStreamSourceUm stream=%u stride=%u ptr=%p\n",
              data->Stream, data->Stride, sysmem);
   device->streams[data->Stream].vertex_buffer = NULL;
   device->streams[data->Stream].sysmem = sysmem;
   device->streams[data->Stream].offset = 0;
   device->streams[data->Stream].stride = data->Stride;
   return S_OK;
}

static HRESULT APIENTRY
D3D9CreateVertexShaderDecl(HANDLE hDevice,
                           D3DDDIARG_CREATEVERTEXSHADERDECL *data,
                           const D3DDDIVERTEXELEMENT *elements)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("CreateVertexShaderDecl data=%p elements=%p count=%u\n",
              data, elements, data ? data->NumVertexElements : 0);
   if (!device || !data ||
       (data->NumVertexElements && !elements))
      return E_INVALIDARG;
   D3D9_STATE_GATE(device, "CreateVertexShaderDecl");
   D3D9TraceVertexElements(data->NumVertexElements, elements);

   const D3DDDIVERTEXELEMENT decl_end = {
      0xff, 0, D3DDECLTYPE_UNUSED, 0, 0, 0
   };
   const size_t element_count = (size_t)data->NumVertexElements + 1;
   D3DDDIVERTEXELEMENT *terminated_elements = NULL;
   const D3DDDIVERTEXELEMENT *stored_elements = elements;

   terminated_elements =
      (D3DDDIVERTEXELEMENT *)calloc(data->NumVertexElements + 1,
                                    sizeof(*terminated_elements));
   if (!terminated_elements)
      return E_OUTOFMEMORY;
   if (data->NumVertexElements)
      memcpy(terminated_elements, elements,
             (size_t)data->NumVertexElements * sizeof(*elements));
   terminated_elements[data->NumVertexElements] = decl_end;
   stored_elements = terminated_elements;

   D3D9Object *decl =
      D3D9CreateObject(D3D9_OBJECT_VERTEX_DECL,
                       element_count * sizeof(*stored_elements),
                       stored_elements);
   free(terminated_elements);
   if (!decl)
      return E_OUTOFMEMORY;

   data->ShaderHandle = decl;
   device->bind_calls.create_decl++;
   D3D9Tracef("CreateVertexShaderDecl handle=%p\n", decl);
   return S_OK;
}

static HRESULT APIENTRY
D3D9CreateVertexShaderFunc(HANDLE hDevice,
                           D3DDDIARG_CREATEVERTEXSHADERFUNC *data,
                           const UINT *tokens)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("CreateVertexShaderFunc data=%p tokens=%p size=%u\n",
              data, tokens, data ? data->Size : 0);
   if (!device || !data || (data->Size && !tokens))
      return E_INVALIDARG;

   D3D9_STATE_GATE(device, "CreateVertexShaderFunc");
   /* 翻译会建 CSO；对着色器重新翻译时还会解绑并删掉旧的 VS CSO，绘制线程可能
    * 正在按 ctx->prog[] 发描述符，见 D3D9Private.h 的 pipe_lock 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "CreateVertexShaderFunc");
   D3D9Object *shader = D3D9CreateObject(D3D9_OBJECT_SHADER, data->Size,
                                         tokens);
   if (!shader)
      return E_OUTOFMEMORY;

   HRESULT translate_hr = D3D9TranslateVertexShader(device, shader);
   if (FAILED(translate_hr)) {
      D3D9Warnf("failing D3D9 vertex shader creation because Nine "
                "translation failed shader=%p hr=0x%08lx\n",
                shader, translate_hr);
      free(shader);
      return translate_hr;
   }

   data->ShaderHandle = shader;
   device->bind_calls.create_vs++;
   D3D9Tracef("CreateVertexShaderFunc handle=%p\n", shader);
   return S_OK;
}

static HRESULT APIENTRY
D3D9CreatePixelShader(HANDLE hDevice, D3DDDIARG_CREATEPIXELSHADER *data,
                      const UINT *tokens)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("CreatePixelShader data=%p tokens=%p size=%u\n",
              data, tokens, data ? data->CodeSize : 0);
   if (!device || !data || (data->CodeSize && !tokens))
      return E_INVALIDARG;

   D3D9_STATE_GATE(device, "CreatePixelShader");
   /* 同 CreateVertexShaderFunc：翻译与重翻会建、解绑并删 PS CSO。 */
   D3D9PipeLockGuard pipe_lock(device, "CreatePixelShader");
   D3D9Object *shader = D3D9CreateObject(D3D9_OBJECT_SHADER, data->CodeSize,
                                         tokens);
   if (!shader)
      return E_OUTOFMEMORY;

   HRESULT translate_hr = D3D9TranslatePixelShader(device, shader);
   if (FAILED(translate_hr)) {
      D3D9Warnf("failing D3D9 pixel shader creation because Nine "
                "translation failed shader=%p hr=0x%08lx\n",
                shader, translate_hr);
      free(shader);
      return translate_hr;
   }

   data->ShaderHandle = shader;
   device->bind_calls.create_ps++;
   D3D9Tracef("CreatePixelShader handle=%p\n", shader);
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetPixelShaderConst(HANDLE hDevice,
                        const D3DDDIARG_SETPIXELSHADERCONST *data,
                        const FLOAT *values)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || (data->Count && !values))
      return E_INVALIDARG;
   D3D9Tracef("SetPixelShaderConst start=%u count=%u\n",
              data->Register, data->Count);
   D3D9_STATE_GATE(device, "SetPixelShaderConst");
   /* 越界原因行只报第一次（取舍同 D3D9SetVertexShaderConst）。 */
   const unsigned limit = (unsigned)ARRAYSIZE(device->ps_float_constants);
   if (!D3D9CheckConstantRange(data->Register, data->Count, limit)) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "rejecting D3D9SetPixelShaderConst "
                    "Register=%u Count=%u limit=%u\n",
                    data->Register, data->Count, limit);
      return E_INVALIDARG;
   }
   if (data->Count)
      memcpy(&device->ps_float_constants[data->Register][0], values,
             (size_t)data->Count * sizeof(device->ps_float_constants[0]));
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetVertexShaderConstI(HANDLE hDevice,
                          const D3DDDIARG_SETVERTEXSHADERCONSTI *data,
                          const INT *values)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || (data->Count && !values))
      return E_INVALIDARG;
   D3D9Tracef("SetVertexShaderConstI start=%u count=%u\n",
              data->Register, data->Count);
   D3D9_STATE_GATE(device, "SetVertexShaderConstI");
   /* 越界原因行只报第一次（取舍同 D3D9SetVertexShaderConst）。 */
   const unsigned limit = (unsigned)ARRAYSIZE(device->vs_int_constants);
   if (!D3D9CheckConstantRange(data->Register, data->Count, limit)) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "rejecting D3D9SetVertexShaderConstI "
                    "Register=%u Count=%u limit=%u\n",
                    data->Register, data->Count, limit);
      return E_INVALIDARG;
   }
   if (data->Count)
      memcpy(&device->vs_int_constants[data->Register][0], values,
             (size_t)data->Count * sizeof(device->vs_int_constants[0]));
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetVertexShaderConstB(HANDLE hDevice,
                          const D3DDDIARG_SETVERTEXSHADERCONSTB *data,
                          const BOOL *values)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || (data->Count && !values))
      return E_INVALIDARG;
   D3D9Tracef("SetVertexShaderConstB start=%u count=%u\n",
              data->Register, data->Count);
   D3D9_STATE_GATE(device, "SetVertexShaderConstB");
   /* 越界原因行只报第一次（取舍同 D3D9SetVertexShaderConst）。 */
   const unsigned limit = (unsigned)ARRAYSIZE(device->vs_bool_constants);
   if (!D3D9CheckConstantRange(data->Register, data->Count, limit)) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "rejecting D3D9SetVertexShaderConstB "
                    "Register=%u Count=%u limit=%u\n",
                    data->Register, data->Count, limit);
      return E_INVALIDARG;
   }
   if (data->Count)
      memcpy(&device->vs_bool_constants[data->Register], values,
             (size_t)data->Count * sizeof(device->vs_bool_constants[0]));
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetPixelShaderConstI(HANDLE hDevice,
                         const D3DDDIARG_SETPIXELSHADERCONSTI *data,
                         const INT *values)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || (data->Count && !values))
      return E_INVALIDARG;
   D3D9Tracef("SetPixelShaderConstI start=%u count=%u\n",
              data->Register, data->Count);
   D3D9_STATE_GATE(device, "SetPixelShaderConstI");
   /* 越界原因行只报第一次（取舍同 D3D9SetVertexShaderConst）。 */
   const unsigned limit = (unsigned)ARRAYSIZE(device->ps_int_constants);
   if (!D3D9CheckConstantRange(data->Register, data->Count, limit)) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "rejecting D3D9SetPixelShaderConstI "
                    "Register=%u Count=%u limit=%u\n",
                    data->Register, data->Count, limit);
      return E_INVALIDARG;
   }
   if (data->Count)
      memcpy(&device->ps_int_constants[data->Register][0], values,
             (size_t)data->Count * sizeof(device->ps_int_constants[0]));
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetPixelShaderConstB(HANDLE hDevice,
                         const D3DDDIARG_SETPIXELSHADERCONSTB *data,
                         const BOOL *values)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || (data->Count && !values))
      return E_INVALIDARG;
   D3D9Tracef("SetPixelShaderConstB start=%u count=%u\n",
              data->Register, data->Count);
   D3D9_STATE_GATE(device, "SetPixelShaderConstB");
   /* 越界原因行只报第一次（取舍同 D3D9SetVertexShaderConst）。 */
   const unsigned limit = (unsigned)ARRAYSIZE(device->ps_bool_constants);
   if (!D3D9CheckConstantRange(data->Register, data->Count, limit)) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "rejecting D3D9SetPixelShaderConstB "
                    "Register=%u Count=%u limit=%u\n",
                    data->Register, data->Count, limit);
      return E_INVALIDARG;
   }
   if (data->Count)
      memcpy(&device->ps_bool_constants[data->Register], values,
             (size_t)data->Count * sizeof(device->ps_bool_constants[0]));
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetLight(HANDLE hDevice, const D3DDDIARG_SETLIGHT *data,
             const D3DDDI_LIGHT *light)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || data->Index >= ARRAYSIZE(device->lights))
      return E_INVALIDARG;

   D3D9Tracef("SetLight index=%u type=%u\n", data->Index,
              (unsigned)data->DataType);
   D3D9_STATE_GATE(device, "SetLight");
   if (data->DataType == D3DDDI_SETLIGHT_DATA) {
      if (!light)
         return E_INVALIDARG;
      device->lights[data->Index].data = *light;
      device->lights[data->Index].enabled = TRUE;
      memset(&device->vs_float_constants[10][0], 0,
             4 * sizeof(device->vs_float_constants[0]));
   } else if (data->DataType == D3DDDI_SETLIGHT_ENABLE) {
      device->lights[data->Index].enabled = TRUE;
   } else if (data->DataType == D3DDDI_SETLIGHT_DISABLE) {
      device->lights[data->Index].enabled = FALSE;
   } else {
      return E_INVALIDARG;
   }
   return S_OK;
}

static HRESULT APIENTRY
D3D9GetInfo(HANDLE hDevice, UINT type, void *data, UINT data_size)
{
   if (!hDevice)
      return E_INVALIDARG;
   D3D9Tracef("GetInfo type=%u size=%u\n", type, data_size);
   D3D9_STATE_GATE((D3D9Device *)hDevice, "GetInfo");

   switch (type) {
   case D3DDDIDEVINFOID_VCACHE:
      if (!data || data_size != sizeof(D3DDDIDEVINFO_VCACHE))
         return E_INVALIDARG;
      ((D3DDDIDEVINFO_VCACHE *)data)->Pattern =
         (UINT)D3D9FourCC('C', 'A', 'C', 'H');
      ((D3DDDIDEVINFO_VCACHE *)data)->OptMethod = 0;
      ((D3DDDIDEVINFO_VCACHE *)data)->CacheSize = 0;
      ((D3DDDIDEVINFO_VCACHE *)data)->MagicNumber = 0;
      return S_OK;
   default:
      D3D9Warnf("unsupported D3D9GetInfo type=%u size=%u\n",
                type, data_size);
      return E_NOTIMPL;
   }
}

static HRESULT APIENTRY
D3D9DrawRectPatch(HANDLE hDevice, const D3DDDIARG_DRAWRECTPATCH *data,
                  const D3DDDIRECTPATCH_INFO *info, const FLOAT *segments)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device)
      return E_INVALIDARG;
   (void)data;
   (void)info;
   (void)segments;
   D3D9Tracef("DrawRectPatch handle=%u\n", data ? data->Handle : 0);
   /* 未实现桩也照提交入口过门，LOST/REMOVED 下回设备已走码。 */
   D3D9_STATE_GATE(device, "DrawRectPatch");
   /* 四参入口，两参的桩宏盖不住，与 NOTIMPL 桩同口径——
    * 第一次记函数名，之后只计数，恒返回 E_NOTIMPL。 */
   static d3d10umd_d9funcs::NotImplSlot slot = {0, 0};
   if (d3d10umd_d9funcs::NotImplHit(&slot))
      D3D9Warnf("unsupported DrawRectPatch -> E_NOTIMPL\n");
   return E_NOTIMPL;
}

static HRESULT APIENTRY
D3D9DrawTriPatch(HANDLE hDevice, const D3DDDIARG_DRAWTRIPATCH *data,
                 const D3DDDITRIPATCH_INFO *info, const FLOAT *segments)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device)
      return E_INVALIDARG;
   (void)data;
   (void)info;
   (void)segments;
   D3D9Tracef("DrawTriPatch handle=%u\n", data ? data->Handle : 0);
   D3D9_STATE_GATE(device, "DrawTriPatch");
   /* 同 D3D9DrawRectPatch，第一次记函数名，之后只计数。 */
   static d3d10umd_d9funcs::NotImplSlot slot = {0, 0};
   if (d3d10umd_d9funcs::NotImplHit(&slot))
      D3D9Warnf("unsupported DrawTriPatch -> E_NOTIMPL\n");
   return E_NOTIMPL;
}

/* WDDM1_3 块的四个新入口，签名盖不进两参桩宏（VOID 返回、
 * 10 参、单参、三参），按 DrawRectPatch 先例记 REAL、手写桩——第一次记
 * 函数名，之后只计数，恒返回 E_NOTIMPL。未在开发板验证
 * （接口档升级后运行时才会调）。事件标记与设备相关计数器留桩并记原因。
 * 参数类型是本档
 * （WDDM1_3）才有的，旧档编译时随处置表一起收起。 */
#if D3D9_UMD_COMPILED_VERSION >= 0x4002
static VOID APIENTRY
D3D9CheckCounterInfo(HANDLE hDevice, D3DDDIARG_COUNTER_INFO *info)
{
   (void)hDevice;
   /* VOID 出参没有错误通道：清零应答"没有设备相关计数器"
    * （LastDeviceDependentCounter 取 0 = 无 （D3DDDIQUERYTYPE 从 4 起）[推断]），
    * 同时按"拒绝要写原因"记一次。 */
   if (info) {
      info->LastDeviceDependentCounter = (D3DDDIQUERYTYPE)0;
      info->NumSimultaneousCounters = 0;
   }
   static d3d10umd_d9funcs::NotImplSlot slot = {0, 0};
   if (d3d10umd_d9funcs::NotImplHit(&slot))
      D3D9Warnf("unsupported CheckCounterInfo -> counters zeroed\n");
}

static HRESULT APIENTRY
D3D9CheckCounter(HANDLE hDevice, D3DDDIQUERYTYPE type,
                 D3DDDI_COUNTER_TYPE *counter_type, UINT *polynomial_degree,
                 LPSTR name, UINT *name_length, LPSTR units,
                 UINT *units_length, LPSTR description,
                 UINT *description_length)
{
   (void)hDevice;
   (void)counter_type;
   (void)polynomial_degree;
   (void)name;
   (void)name_length;
   (void)units;
   (void)units_length;
   (void)description;
   (void)description_length;
   static d3d10umd_d9funcs::NotImplSlot slot = {0, 0};
   if (d3d10umd_d9funcs::NotImplHit(&slot))
      D3D9Warnf("unsupported CheckCounter type=%u -> E_NOTIMPL\n", type);
   return E_NOTIMPL;
}

static HRESULT APIENTRY
D3D9SetMarker(HANDLE hDevice)
{
   (void)hDevice;
   static d3d10umd_d9funcs::NotImplSlot slot = {0, 0};
   if (d3d10umd_d9funcs::NotImplHit(&slot))
      D3D9Warnf("unsupported SetMarker -> E_NOTIMPL\n");
   return E_NOTIMPL;
}

static HRESULT APIENTRY
D3D9SetMarkerMode(HANDLE hDevice, D3DDDI_MARKERTYPE type, UINT flags)
{
   (void)hDevice;
   /* 能力 51 报 NONE：不要标记的请求照办；要标记或驱动自定事件的做不到。 */
   const d3d10umd_arch::MarkerModeVerdict verdict =
      d3d10umd_arch::MarkerModeVerdictOf((unsigned)type, flags);
   if (verdict == d3d10umd_arch::MARKER_MODE_OK)
      return S_OK;
   static d3d10umd_d9funcs::NotImplSlot slot = {0, 0};
   if (d3d10umd_d9funcs::NotImplHit(&slot))
      D3D9Warnf("unsupported SetMarkerMode type=%u flags=0x%x reason=%s "
                "(marker caps answer D3DDDIMT_NONE: no timestamp markers and "
                "no custom driver events) -> E_NOTIMPL\n", (unsigned)type,
                flags,
                verdict == d3d10umd_arch::MARKER_MODE_TYPE ? "type" : "flags");
   return E_NOTIMPL;
}
#endif /* D3D9_UMD_COMPILED_VERSION >= 0x4002 */

static HRESULT APIENTRY
D3D9UpdatePalette(HANDLE hDevice, const D3DDDIARG_UPDATEPALETTE *data,
                  const PALETTEENTRY *entries)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || (data->NumEntries && !entries) ||
       data->PaletteHandle >= ARRAYSIZE(device->palettes) ||
       data->StartIndex >= ARRAYSIZE(device->palettes[0].entries) ||
       data->NumEntries > ARRAYSIZE(device->palettes[0].entries) -
          data->StartIndex)
      return E_INVALIDARG;

   D3D9Tracef("UpdatePalette handle=%u start=%u count=%u\n",
              data->PaletteHandle, data->StartIndex, data->NumEntries);
   D3D9_STATE_GATE(device, "UpdatePalette");
   if (data->NumEntries)
      memcpy(&device->palettes[data->PaletteHandle].entries[data->StartIndex],
             entries,
             (size_t)data->NumEntries *
                sizeof(device->palettes[data->PaletteHandle].entries[0]));
   return S_OK;
}


static HRESULT APIENTRY
D3D9DeleteShader(HANDLE hDevice, HANDLE shader)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Object *object = (D3D9Object *)shader;
   D3D9Tracef("DeleteShader shader=%p\n", shader);
   /* 删着色器会解绑并删掉它翻译出的 VS/PS CSO，绘制线程可能正在按
    * ctx->prog[] 发描述符（开发板读数：panfrost_emit_const_buf 同一次调用里
    * 先读到有效值、随后一次调用之后再读为无效）。入口整段进 pipe 访问锁，
    * 见 D3D9Private.h 的 pipe_lock 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "DeleteShader");
   /* 运行时通常先解绑再删，但不保证（效果框架释放着色器、
    * 顶点声明与着色器共用本入口）。删掉还绑着的对象会让设备保留悬空句柄，
    * 下一次绘制从已释放的 D3D9Object 读 translated_*_cso，再把悬空 CSO 交给
    * panfrost，ctx->prog[] 指向已释放的变体。这里按句柄种类清掉设备的当前
    * 记录，并把绑着的 CSO 解绑，删的对象与设备无关时一步不多走。 */
   if (device && object) {
      if (device->vertex_shader_func == shader) {
         device->vertex_shader_func = NULL;
         if (device->pipe)
            device->pipe->bind_vs_state(device->pipe, NULL);
      }
      if (device->pixel_shader == shader) {
         device->pixel_shader = NULL;
         if (device->pipe)
            device->pipe->bind_fs_state(device->pipe, NULL);
      }
      if (device->vertex_shader_decl == shader)
         device->vertex_shader_decl = NULL;
   }
   if (device && device->pipe && object &&
       object->kind == D3D9_OBJECT_SHADER && object->translated_vs_cso)
      device->pipe->delete_vs_state(device->pipe, object->translated_vs_cso);
   /* 缓存的其余顶点着色器变体也归这个对象，一并收回。 */
   if (device && device->pipe && object &&
       object->kind == D3D9_OBJECT_SHADER) {
      for (unsigned i = 0; i < d3d10umd_d9state::VS_KEY_SLOTS; ++i) {
         D3D9TranslatedVsVariant *variant = object->vs_variants[i];
         if (!variant)
            continue;
         if (variant->cso)
            device->pipe->delete_vs_state(device->pipe, variant->cso);
         free(variant->const_ranges);
         free(variant->lconstf_ranges);
         free(variant->lconstf_data);
         free(variant);
         object->vs_variants[i] = NULL;
      }
   }
   if (device && device->pipe && object &&
       object->kind == D3D9_OBJECT_SHADER && object->translated_ps_cso)
      device->pipe->delete_fs_state(device->pipe, object->translated_ps_cso);
   /* 缓存的其余像素着色器变体也归这个对象，一并收回。 */
   if (device && device->pipe && object &&
       object->kind == D3D9_OBJECT_SHADER) {
      for (unsigned i = 0; i < d3d10umd_d9state::PS_KEY_SLOTS; ++i) {
         D3D9TranslatedPsVariant *variant = object->ps_variants[i];
         if (!variant)
            continue;
         if (variant->cso)
            device->pipe->delete_fs_state(device->pipe, variant->cso);
         free(variant->const_ranges);
         free(variant->lconstf_ranges);
         free(variant->lconstf_data);
         free(variant);
         object->ps_variants[i] = NULL;
      }
   }
   if (object && object->kind == D3D9_OBJECT_SHADER) {
      free(object->translated_vs_const_ranges);
      free(object->translated_ps_const_ranges);
      free(object->translated_vs_lconstf_ranges);
      free(object->translated_vs_lconstf_data);
      free(object->translated_ps_lconstf_ranges);
      free(object->translated_ps_lconstf_data);
   }
   free(shader);
   return S_OK;
}

static HRESULT APIENTRY
D3D9Flush(HANDLE hDevice)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("Flush hDevice=%p pipe=%p\n", hDevice,
              device ? device->pipe : NULL);
   if (!device)
      return E_INVALIDARG;

   /* flush 进 pipe，见 D3D9Private.h 的 pipe_lock 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "Flush");
   D3D9_STATE_GATE(device, "Flush");
   if (device->pipe) {
      /* 带标签的 flush：标签只在详细日志留痕，调用点直接用 pipe->flush。 */
      DebugPrintfV("d3d9 flush label=%s flags=0x%x\n", "D3D9 DDI Flush",
                   (unsigned)PIPE_FLUSH_ASYNC);
      device->pipe->flush(device->pipe, NULL, PIPE_FLUSH_ASYNC);
   }
   return S_OK;
}

static HRESULT APIENTRY
D3D9DestroyDevice(HANDLE hDevice)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device)
      return S_OK;

   D3D9Tracef("DestroyDevice device=%p\n", device);
   /* 前 3 次销毁写一行：建设备的 ok 行之后紧跟这一行、中间没有别的入口时，
    * 是运行时建完设备又拒收（例如函数表不合规），不是程序正常退出。 */
   static volatile LONG destroy_count;
   const LONG destroy_n = InterlockedIncrement(&destroy_count);
   if (destroy_n <= 3)
      DebugPrintf("DestroyDevice #%ld: device=%p\n", destroy_n, device);
   /* 呈现计数的最终值：until-kill 程序靠它判有没有画面（判据 3a），进程被结束时
    * 没有这一行，只有每 256 次一行的下界。设备状态一起写进退出追踪行：state=ok
    * 说明运行时没有把设备置成丢失或移除，应用退出的原因不在入口的返回码上。 */
   D3D9PresentCountFinal(
      d3d10umd_d9lost::DeviceStateName(device->device_state));

   /* 设备相关的分配归运行时所有（D3D9DestroyDevice 开始后不再发
    * pfnDeallocateCb；资源侧的销毁在 DestroyResource 里做，这里只拆
    * 屏与上下文）。 */
   D3D9DestroyDrawState(device);
   /* IEP2 去隔行的设备级执行状态：写本设备的合计行（video: deint totals），再释放
    * 条目。放在拆视频节点上下文之前：它只用计数、不碰上下文；而绘制入口在设备的
    * pipe 锁内取这一份，同一个锁保证正在画的那一次走完。 */
   D3D9VideoDeintDeviceDestroy(device);
   /* 视频解码的节点上下文随设备，在这里拆，且在拆 pipe 之前：它们只用 kmod
    * 传输表与栅栏，不经 pipe。运行时先拆完解码设备，节点上的解码设备数此时
    * 应为 0。 */
   D3D9VideoDecodeDestroyDevice(device);
   for (UINT i = 0; i < ARRAYSIZE(device->null_textures); ++i)
      pipe_resource_reference(&device->null_textures[i], NULL);
   /* rk3588gpu-win：快照上传管理器在拆 pipe 之前收回：它持有上传缓冲的映射
    * 与 transfer，拆上下文后这些就没有释放的去处。锁在收回之后、设备内存释放
    * 之前删除。 */
   if (device->worker_upload) {
      u_upload_destroy(device->worker_upload);
      device->worker_upload = NULL;
   }
   DeleteCriticalSection(&device->worker_upload_lock);
   /* 参考实现的 destroy（驻留队列收尾，本项目没有驻留）对应
    * 本项目的拆屏入口。反序拆：pipe → screen → cookie（Device.cpp 的
    * DestroyDevice 同序）。 */
   if (device->pipe)
      device->pipe->destroy(device->pipe);
   /* 拷贝程序在 pipe 之后、屏之前收回。拆 pipe 时上下文先等完自
    * 己的作业再销毁，内核随上下文释放登记，此后不会再有呈现去 CALL 拷贝程序
    * 里的模板流；收回只用运行时回调（rt_callbacks 副本），不碰屏。那段分配不
    * 属于任何运行时资源，是前端自己申请的，按 D3D10/11 前端拆设备的做法用
    * pfnDeallocate2Cb 退回，与上面"不再发 pfnDeallocateCb"说的资源分配无关。 */
   D3D9PresentKitRelease(device);
   if (device->screen)
      d3d10_destroy_device_screen(device->screen, device->screen_cookie);
   /* pipe 访问锁在所有 pipe 调用之后删除：DestroyDevice 进来后不再有别的入口，
    * 拆管道的过程不需要也不该再进锁。 */
   device->pipe_lock_ready = false;
   DeleteCriticalSection(&device->pipe_lock);
   free(device);
   return S_OK;
}

/* 未实现项的桩，按处置表 D3D9_DEVICE_FUNCS（D3D9FuncTable.h）
 * 生成：REAL 项没有桩（CheckCounter 一族是手写桩，见上）；NOTIMPL 项的第三
 * 列是 SDK 头里该成员的参数类型，编译器按成员类型逐项核（同 Device.cpp 11.1
 * 入口的口径）；RESERVED 项不是函数，没有桩。桩第一次被调记一行函数名，之后
 * 只计数（NotImplSlot），恒返回 E_NOTIMPL。 */
#define D3D9_STUB_ITEM_REAL(name, argtype)
#define D3D9_STUB_ITEM_NOTIMPL(name, argtype) \
static HRESULT APIENTRY \
D3D9NotImpl_##name(HANDLE hDevice, argtype arg) \
{ \
   (void)hDevice; \
   (void)arg; \
   static d3d10umd_d9funcs::NotImplSlot slot = {0, 0}; \
   if (d3d10umd_d9funcs::NotImplHit(&slot)) \
      D3D9Warnf("unsupported " #name " -> E_NOTIMPL\n"); \
   return E_NOTIMPL; \
}
#define D3D9_STUB_ITEM_RESERVED(name, argtype)
#define D3D9_STUB_DISPATCH(name, kind, argtype) D3D9_STUB_ITEM_##kind(name, argtype)

D3D9_DEVICE_FUNCS(D3D9_STUB_DISPATCH)

/* rk3588gpu-win：堆校验包装用的 DDI 名。按处置表生成静态数组（有静态存储期，可作
 * D3D9HeapCheck.h 模板的非类型参数），只给非保留成员生成，全部在下面的填表
 * 处用到。开关 RK_UMD_HEAPCHECK=1 的机制见 D3D9HeapCheck.h。 */
#define D3D9_HEAP_DDI_NAME_REAL(name, impl) \
   static const char D3D9HeapDdiName_##name[] = #name;
#define D3D9_HEAP_DDI_NAME_NOTIMPL(name, argtype) \
   static const char D3D9HeapDdiName_##name[] = #name;
#define D3D9_HEAP_DDI_NAME_RESERVED(name, argtype)
#define D3D9_HEAP_DDI_NAME_ITEM(name, kind, third) \
   D3D9_HEAP_DDI_NAME_##kind(name, third)

D3D9_DEVICE_FUNCS(D3D9_HEAP_DDI_NAME_ITEM)

/* 设备入口返回失败码时的报告去处（D3D9DdiResult.h 的包装调它）：写一行关键
 * 日志，带入口名、返回码与本入口的失败序号。运行时会把这个失败码从之后的
 * 另一个入口交回应用，这一行是驱动侧唯一能看到的记录。 */
static void
D3D9ReportDdiFailure(const char *ddi, HRESULT hr, unsigned count)
{
   D3D9Warnf("DDI %s returned hr=0x%08lx owner=d3d9-ddi reason=entry-failed "
             "(failure #%u of this entry; lines at failure 1, 2, 4, 8, ...; "
             "the runtime hands this code to the application at a later call)\n",
             ddi, (unsigned long)hr, count);
}

unsigned
D3D9FillDeviceFuncs(D3DDDI_DEVICEFUNCS *funcs, UINT driver_version)
{
   /* 整表按处置表填——REAL 填实现，NOTIMPL 填上面的桩，
    * RESERVED 填 NULL（运行时的 void* 保留槽 pfnReserved1，不是函数入口，
    * 运行时不调它），没有空函数项。表覆盖 SDK 头本编译档
    * （WDDM1_3，140 项）布局的全部成员（static_assert 对齐成员数：结构体全是
    * 函数指针，成员数 = 大小 / 指针宽；表里少了哪个成员，这里就编不过）。
    * 单测 D3D9FuncTable_test.cpp 核对表本身（成员名、处置、记一次后计数
    * 的判定）。
    * rk3588gpu-win：RK_UMD_HEAPCHECK=1 时每个非保留成员填 D3D9HeapCheck.h 的包装
    * （入口与出口各校验一次进程堆）；关着时填原函数，不产生额外调用。
    * 有实现的成员外面再套一层 D3D9DdiResult.h 的失败码包装（恒装，开着堆
    * 校验时套在堆校验包装外面）：返回失败码时写一行入口名与返回码。 */
   static_assert(sizeof(D3DDDI_DEVICEFUNCS) / sizeof(void *) ==
                    d3d10umd_d9funcs::FUNC_COUNT,
                 "D3D9 device funcs table drift");
   memset(funcs, 0, sizeof(*funcs));
   d3d10umd_d9heap::ResetThunkInstalled();
   /* 单测先装了自己的钩子时不覆盖。 */
   if (!d3d10umd_d9result::Reporter())
      d3d10umd_d9result::Reporter() = D3D9ReportDdiFailure;
#define D3D9_FILL_ITEM_REAL(name, impl) \
   funcs->pfn##name = d3d10umd_d9heap::Enabled() \
      ? (d3d10umd_d9heap::RecordThunkInstalled(), \
         d3d10umd_d9result::Wrapped< \
            D3D9HeapDdiName_##name, decltype(&impl), \
            &d3d10umd_d9heap::Thunk<decltype(&impl)>::template Call< \
               D3D9HeapDdiName_##name, &impl>>()) \
      : d3d10umd_d9result::Wrapped<D3D9HeapDdiName_##name, \
                                   decltype(&impl), &impl>();
#define D3D9_FILL_ITEM_NOTIMPL(name, impl) \
   funcs->pfn##name = d3d10umd_d9heap::Enabled() \
      ? (d3d10umd_d9heap::RecordThunkInstalled(), \
         d3d10umd_d9heap::Wrapped<D3D9HeapDdiName_##name, \
                                  decltype(&D3D9NotImpl_##name), \
                                  &D3D9NotImpl_##name>()) \
      : D3D9NotImpl_##name;
#define D3D9_FILL_ITEM_RESERVED(name, impl) funcs->pfn##name = NULL;
#define D3D9_FILL_DISPATCH(name, kind, impl) D3D9_FILL_ITEM_##kind(name, impl)

   D3D9_DEVICE_FUNCS(D3D9_FILL_DISPATCH)

   /* 报 WDDM1_3 档时运行时要求旧的拷贝、建资源、Flush、Present 入口为空，
    * 否则建完设备又销毁、返回 D3DERR_NOTAVAILABLE（规则见 D3D9FuncTable.h 的
    * "运行时对函数表的整表校验"）。这几个入口的实现留着：1/2 号入口转调
    * 它们，退返回 Win7 档时运行时直接调它们。 */
   if (d3d10umd_d9funcs::LegacyEntriesNullFor(driver_version)) {
      funcs->pfnVolBlt = NULL;
      funcs->pfnBufBlt = NULL;
      funcs->pfnTexBlt = NULL;
      funcs->pfnCreateResource = NULL;
      funcs->pfnFlush = NULL;
      funcs->pfnPresent = NULL;
   }

   /* 按运行时的规则自查一遍，回违规位（调用方写日志）。 */
   d3d10umd_d9funcs::FuncsShape shape = {};
   shape.vol_blt = funcs->pfnVolBlt != NULL;
   shape.buf_blt = funcs->pfnBufBlt != NULL;
   shape.tex_blt = funcs->pfnTexBlt != NULL;
   shape.create_resource = funcs->pfnCreateResource != NULL;
   shape.flush = funcs->pfnFlush != NULL;
   shape.present = funcs->pfnPresent != NULL;
#if D3D9_UMD_COMPILED_VERSION >= 0x3004
   shape.vol_blt1 = funcs->pfnVolBlt1 != NULL;
   shape.buf_blt1 = funcs->pfnBufBlt1 != NULL;
   shape.tex_blt1 = funcs->pfnTexBlt1 != NULL;
   shape.create_resource2 = funcs->pfnCreateResource2 != NULL;
#endif
#if D3D9_UMD_COMPILED_VERSION >= 0x4002
   shape.flush1 = funcs->pfnFlush1 != NULL;
   shape.check_counter_info = funcs->pfnCheckCounterInfo != NULL;
   shape.check_counter = funcs->pfnCheckCounter != NULL;
   shape.update_subresource_up = funcs->pfnUpdateSubresourceUP != NULL;
   shape.present1 = funcs->pfnPresent1 != NULL;
   shape.set_marker = funcs->pfnSetMarker != NULL;
   shape.set_marker_mode = funcs->pfnSetMarkerMode != NULL;
#endif
   return d3d10umd_d9funcs::RuntimeFuncsViolations(driver_version, shape);
}
