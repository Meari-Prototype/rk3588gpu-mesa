/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 适配器入口的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定
 * 见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测函数在 d3d12_adapter.c（静态库 d3d12umd_fe，DLL 与本测试都链接它）。
 * 运行时一侧用模拟的回调表 d3d12_fake_rt（tests/d3d12_fake_rt.c）。用例与模块
 * 文档 rk3588gpu-win/docs/d3d12/loading/adapter/、versions/ 的行为约定逐条对应：
 *   1. OpenAdapter12 参数校验（三处为空 E_INVALIDARG，不访问回调表；在开关判
 *      定之前——回调表为空时也能安全返回）；
 *   2. 私有信息六种情况都能打开：现行内核的应答（payload=168，硬件事实是开发板
 *      实测的 GPU 号 0xa8670005 与核掩码 0x50005，flags 0x3）、开发板实测的旧内核
 *      应答（magic=0x514B4752 version=1 type=1 payload=152，没有硬件事实；载荷按
 *      共享契约头与内核 RkgIo_VERSION 的取值）、payload=168 而 flags 没有有效位、
 *      回调返回失败、魔数不对、载荷长度不是 152 或 168；每种情况日志写出对应原因，
 *      打开行写出硬件事实与 1006 回答的光线追踪层级。另按能力位的 0x20 与 0、
 *      标记开关的未设、"0" 与认不出的取值各打开一次，核对打开行的 markers 一项
 *      与设备一侧的判定（d3d12_adapter_batched_markers）；
 *   3. 适配器函数的移交：pfnGetCaps 由能力回答模块实现，本文件只核对移交后的
 *      返回值——能力回答的 49 类在 DataSize 不是该类型任何一版结构的大小时返返回
 *      E_INVALIDARG（1058、1063～1065 已移到视频能力，返回 E_NOTIMPL），其余类型
 *      仍返回 E_NOTIMPL 且按类型只写一行（取值与回答的逐项核对在
 *      tests/d3d12_caps_test.c）；pfnFillDDITable 已交给函数表模块，四种必需表
 *      按结构大小返回 S_OK，大小不符返回 E_INVALIDARG，未知表类型返回 E_NOTIMPL（表
 *      号、逐项覆盖与日志在 tests/d3d12_ddi_tables_test.c）；
 *      pfnGetOptionalDDITables 返回 S_OK 且 *puEntries 置 0；设备创建与销毁三个
 *      函数已交给设备模块，pfnCalcPrivateDeviceSize 回设备对象的大小，
 *      pfnCreateDevice 在设备私有内存为空时返回 E_INVALIDARG，pfnDestroyDevice
 *      对空句柄写一行错误行（成功路径与逐条校验在
 *      tests/d3d12_device_test.c）；
 *   4. CloseAdapter：句柄为空返回 E_INVALIDARG；汇总行按"调用点 + 原因"计数，
 *      关闭行带进程内存活的设备数；走完整次序后模拟回调的记录与预期一致
 *      （一次私有信息调用，hr 与大小）；
 *   5. 分配日志的 provider（真实的 kmod 实现，经 libpankmod_lib 链接）：打开一个
 *      适配器后注册计数为 1、关闭后回到 0；同一进程两个适配器为 2，第二个不写
 *      关键行；设备持有一个引用，关闭适配器后计数不减、销毁设备后才减到 0；
 *      打开在注册之前失败（参数校验）时计数不变；
 *   6. 装载与建设备的完整次序（模拟运行时走全程，细节见 tests/d3d12_walk_test.c）。
 *
 * 输入说明：D3DDI_ADAPTERCALLBACKS / D3D12DDI_ADAPTERFUNCS 只有指针字段，
 * D3D12DDICAPS_TYPE 与 D3D12DDI_TABLE_TYPE 的全部取值按 SDK 头逐个输入；句柄与结构无"未定"枚举字段。开发板实测值只有私有信息应答头
 * ，已按原样输入。放行门装"只供单测"的输入钩子固定
 * 放行（d3d12_policy_set_test_input），不读这台电脑的真实开关与名单；判定次
 * 序与拒绝路径的全组合在 d3d12_policy_test.c。日志全程走输出钩子
 * （d3d12_log_set_sink），不写真实日志文件。
 */
// 文档：D12-LOAD-ADPT

#include "d3d12_adapter.h"
#include "d3d12_caps.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"

/* 分配日志的注册计数（kmod 库的真实现，经 libpankmod_lib 链接；被驱动用同一份
 * 头与同一份实现）。 */
#include "../../lib/kmod/pan_wddm_umdetw.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 收集器：每行原样存进线性缓冲，含前缀与行尾换行（写法同 d3d12_log_test.c）。 */
static char sink_buf[256 * 1024];
static size_t sink_len;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
}

static void
sink_reset(void)
{
   sink_len = 0;
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

/* 子串出现的次数，断言"同一原因只写第一次"与"每次打开一行"用。 */
static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int n = 0;
   size_t len = strlen(sub);

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += len;
   }
   return n;
}

/* D3D12DDICAPS_TYPE 的全部取值（WDK 10.0.26100.6584 的 d3d12umddi.h 枚举，
 * 43 个，按头文件顺序），另加头文件没有的 0、999、2000。 */
static const D3D12DDICAPS_TYPE caps_types[] = {
   D3D12DDICAPS_TYPE_TEXTURE_LAYOUT,
   D3D12DDICAPS_TYPE_SWIZZLE_PATTERN,
   D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE,
   D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS,
   D3D12DDICAPS_TYPE_SHADER,
   D3D12DDICAPS_TYPE_ARCHITECTURE_INFO,
   D3D12DDICAPS_TYPE_D3D12_OPTIONS,
   D3D12DDICAPS_TYPE_3DPIPELINESUPPORT,
   D3D12DDICAPS_TYPE_GPUVA_CAPS,
   D3D12DDICAPS_TYPE_TEXTURE_LAYOUT1,
   D3D12DDICAPS_TYPE_0011_SHADER_MODELS,
   D3D12DDICAPS_TYPE_OPTIONS1_0103,
   D3D12DDICAPS_TYPE_0030_PROTECTED_RESOURCE_SESSION_SUPPORT,
   D3D12DDICAPS_TYPE_0030_CRYPTO_SESSION_SUPPORT,
   D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES,
   D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT,
   D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN,
   D3D12DDICAPS_TYPE_0023_UMD_BASED_COMMAND_QUEUE_PRIORITY,
   D3D12DDICAPS_TYPE_0030_CONTENT_PROTECTION_SYSTEM_COUNT,
   D3D12DDICAPS_TYPE_0030_CONTENT_PROTECTION_SYSTEM_SUPPORT,
   D3D12DDICAPS_TYPE_0030_CRYPTO_SESSION_TRANSFORM_SUPPORT,
   D3D12DDICAPS_TYPE_0033_ADAPTER_COMPUTE_ONLY,
   D3D12DDICAPS_TYPE_0050_HARDWARE_SCHEDULING_CAPS,
   D3D12DDICAPS_TYPE_QUERY_META_COMMAND_CAPS_0061,
   D3D12DDICAPS_TYPE_EXECUTECOMMANDLISTS_PARALLELISM,
   D3D12DDICAPS_TYPE_SAMPLER_FEEDBACK_0073,
   D3D12DDICAPS_TYPE_0073_SUPPORT_BATCHED_MARKERS,
   D3D12DDICAPS_TYPE_0074_PROTECTED_RESOURCE_SESSION_TYPE_COUNT,
   D3D12DDICAPS_TYPE_0074_PROTECTED_RESOURCE_SESSION_TYPES,
   D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1,
   D3D12DDICAPS_TYPE_0103_WAVE_MMA,
   D3D12DDICAPS_TYPE_OPTIONS_0090,
   D3D12DDICAPS_TYPE_OPTIONS_0091,
   D3D12DDICAPS_TYPE_OPTIONS_0093,
   D3D12DDICAPS_TYPE_OPTIONS_0098,
   D3D12DDICAPS_TYPE_OPTIONS_0101,
   D3D12DDICAPS_TYPE_OPTIONS_0102,
   D3D12DDI_FEATURE_D3D12_PREDICATION_106,
   D3D12DDI_FEATURE_PLACED_RESOURCE_SUPPORT_INFO_106,
   D3D12DDI_FEATURE_HARDWARE_COPY_106,
   D3D12DDICAPS_TYPE_OPTIONS_0109,
   D3D12DDICAPS_TYPE_OPTIONS_0110,
   D3D12DDICAPS_TYPE_SHADER_MODEL_6_8_OPTIONS_0110,
   (D3D12DDICAPS_TYPE)0,
   (D3D12DDICAPS_TYPE)999,
   (D3D12DDICAPS_TYPE)2000,
};

/* 打开一个适配器（放行门固定放行、私有信息应答按用例预设），并核对 8 个函数
 * 表全非空、句柄已回填。返回 OpenAdapter12 的返回值。 */
static HRESULT
open_adapter(struct d3d12_fake_rt *rt, D3D12DDIARG_OPENADAPTER *args)
{
   HRESULT hr = d3d12_fake_rt_open(rt, args);
   const D3D12DDI_ADAPTERFUNCS *f = args->pAdapterFuncs;

   if (hr == S_OK) {
      CHECK(f->pfnCalcPrivateDeviceSize != NULL);
      CHECK(f->pfnCreateDevice != NULL);
      CHECK(f->pfnCloseAdapter != NULL);
      CHECK(f->pfnGetSupportedVersions != NULL);
      CHECK(f->pfnGetCaps != NULL);
      CHECK(f->pfnGetOptionalDDITables != NULL);
      CHECK(f->pfnFillDDITable != NULL);
      CHECK(f->pfnDestroyDevice != NULL);
      CHECK(args->hAdapter.pDrvPrivate != NULL);
   }
   return hr;
}

/* 建一份能力位可设的私有信息应答：按现行内核的硬件事实构造（载荷 168），再把
 * struct rkgpu_version 的 caps 换成给定值。标记开关与内核历史缓冲能力位的合成
 * 判定按这一位算出，单测用它输入开发板实测的 0x20 与 0。 */
static void
set_qai_caps(struct d3d12_fake_rt *rt, uint64_t caps)
{
   unsigned char buf[RKG_QAI_PRIV_PAYLOAD_OFFSET + RKG_QAI_VERSION_BYTES_HW];
   struct rkgpu_version ver;

   (void)d3d12_fake_rt_build_qai_board(buf);
   memcpy(&ver, buf + RKG_QAI_PRIV_PAYLOAD_OFFSET, sizeof(ver));
   ver.caps = caps;
   memcpy(buf + RKG_QAI_PRIV_PAYLOAD_OFFSET, &ver, sizeof(ver));
   d3d12_fake_rt_set_qai(rt, S_OK, buf,
                         RKG_QAI_PRIV_PAYLOAD_OFFSET +
                            RKG_QAI_VERSION_BYTES_HW);
}

int
main(void)
{
   D3D12DDIARG_OPENADAPTER args;
   D3D12DDIARG_GETCAPS caps;
   unsigned char qai_buf[RKG_QAI_PRIV_PAYLOAD_OFFSET + RKG_QAI_VERSION_BYTES];
   /* 四张必需表共用一个缓冲；填表只写本次那张表，联合体保证按结构对齐。 */
   union {
      D3D12DDI_DEVICE_FUNCS_CORE_0109 device_core;
      D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 command_list;
      D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 command_queue;
      DXGI1_4_DDI_BASE_FUNCTIONS dxgi_1_4;
      DXGI1_6_1_DDI_BASE_FUNCTIONS dxgi_1_6_1;
   } table;
   unsigned char caps_buf[96];
   D3D12DDI_TABLE_REQUEST req;
   D3D12DDI_HADAPTER hadapter;
   D3D12DDI_HRTTABLE hrttable;
   UINT32 entries;
   struct d3d12_fake_rt rt;
   struct d3d12_fake_rt_walk walk;
   size_t i;
   HRESULT hr;

   static const struct d3d12_policy_input accept_input = {
      "d3d12adaptertest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
      NULL, NULL, NULL, NULL,
   };
   /* 能力回答的开关取缺省：打开行的等级上限取缺省的 11_0（来源 default），
    * 不读这台电脑的环境变量与关闭文件。 */
   static const struct d3d12_caps_switches caps_defaults = { NULL, NULL };

   d3d12_log_set_sink(sink_collect, NULL);
   /* 全局次序那一组要建设备：PC 上没有本驱动的适配器，换成假后端，走完
    * d3d12_device_create 与 d3d12_device_destroy 的次序。 */
   d3d12_fake_backend_install();
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);

   /* ---- 1. 参数校验：三处为空返回 E_INVALIDARG，在开关判定之前 ---- */

   d3d12_log_reset_for_test();
   sink_reset();
   CHECK(OpenAdapter12(NULL) == E_INVALIDARG);
   CHECK(sink_contains("open adapter: pOpenData is NULL"));

   memset(&args, 0, sizeof(args));
   args.pAdapterFuncs = &rt.funcs;
   CHECK(OpenAdapter12(&args) == E_INVALIDARG);
   CHECK(sink_contains("pAdapterCallbacks is NULL"));

   memset(&args, 0, sizeof(args));
   args.pAdapterCallbacks = &rt.cbs;
   CHECK(OpenAdapter12(&args) == E_INVALIDARG);
   CHECK(sink_contains("pAdapterFuncs is NULL"));

   /* ---- 2. 私有信息六种情况都能打开，日志写出对应原因 ---- */

   /* 情况 0：现行内核的应答——打开，关键行带 kmd 的名称、版本串与硬件事实。 */
   d3d12_log_reset_for_test();
   sink_reset();
   d3d12_fake_rt_init(&rt);
   CHECK(open_adapter(&rt, &args) == S_OK);
   CHECK(sink_count("OpenAdapter12: adapter ") == 1);
   CHECK(sink_contains("kmd qai hr=0x00000000 magic=0x514b4752 payload=168"));
   CHECK(sink_contains("gpu_id=0xa8670005 cores=0x50005 valid=1"));
   CHECK(!sink_contains("has no hardware facts"));
   CHECK(sink_contains("kmd \"panthor\" \"0.0.1102.1229\""));
   /* 关键行的光线追踪一项写适配器回答的层级（1006 的 RaytracingTier）：硬件事实有效、
    * 架构 10、PanVK 的光追开关未设，回答 12。 */
   CHECK(sink_contains(" rt=12"));
   CHECK(!sink_contains("kmd private info unusable"));
   CHECK(rt.funcs.pfnCloseAdapter(args.hAdapter) == S_OK);
   CHECK(sink_contains("CloseAdapter: adapter "));

   /* 情况 0b：开发板实测的旧内核应答（payload=152）——打开，没有硬件事实，写一行
    * 原因。 */
   d3d12_log_reset_for_test();
   sink_reset();
   d3d12_fake_rt_init(&rt);
   d3d12_fake_rt_set_qai(&rt, S_OK, qai_buf, d3d12_fake_rt_build_qai_v1(qai_buf));
   CHECK(open_adapter(&rt, &args) == S_OK);
   CHECK(sink_contains("kmd qai hr=0x00000000 magic=0x514b4752 payload=152"));
   CHECK(sink_contains("kmd \"panthor\" \"0.0.1102.1229\""));
   CHECK(sink_contains("has no hardware facts: payload=152"));
   CHECK(sink_contains("gpu_id=0x00000000 cores=0x0 valid=0"));
   /* 没有硬件事实时后端不报告光追管线，关键行的这一项写 0。 */
   CHECK(sink_contains(" rt=0"));
   CHECK(!sink_contains("kmd private info unusable"));
   CHECK(rt.funcs.pfnCloseAdapter(args.hAdapter) == S_OK);

   /* 情况 0c：payload=168 而 flags 为 0（设备尚未启动）——打开，没有硬件事实。 */
   d3d12_log_reset_for_test();
   sink_reset();
   d3d12_fake_rt_init(&rt);
   (void)d3d12_fake_rt_build_qai_board(qai_buf);
   memset(qai_buf + RKG_QAI_PRIV_PAYLOAD_OFFSET + RKG_QAI_VERSION_HW_OFFSET, 0,
          sizeof(struct rkgpu_adapter_hw));
   d3d12_fake_rt_set_qai(&rt, S_OK, qai_buf,
                         RKG_QAI_PRIV_PAYLOAD_OFFSET + RKG_QAI_VERSION_BYTES_HW);
   CHECK(open_adapter(&rt, &args) == S_OK);
   CHECK(sink_contains("has no hardware facts: payload=168 flags=0x00000000"));
   CHECK(sink_contains("valid=0"));
   CHECK(rt.funcs.pfnCloseAdapter(args.hAdapter) == S_OK);

   /* 情况 1：回调返回失败（E_FAIL）——仍打开，日志说明原因。 */
   d3d12_log_reset_for_test();
   sink_reset();
   d3d12_fake_rt_init(&rt);
   d3d12_fake_rt_set_qai(&rt, E_FAIL, qai_buf, (unsigned)sizeof(qai_buf));
   CHECK(open_adapter(&rt, &args) == S_OK);
   CHECK(sink_contains("kmd private info unusable: hr=0x80004005 "
                       "magic=0x00000000 payload=0"));
   /* VERSION 查询失败时内核能力位按 0：标记的合成判定因此为假。 */
   CHECK(sink_contains("markers=0 (kernel caps 0x0 without history buffer)"));
   CHECK(rt.funcs.pfnCloseAdapter(args.hAdapter) == S_OK);

   /* 情况 2：魔数不对——仍打开，日志说明原因。 */
   d3d12_log_reset_for_test();
   sink_reset();
   d3d12_fake_rt_init(&rt);
   (void)d3d12_fake_rt_build_qai_board(qai_buf);
   memcpy(qai_buf, "\x78\x56\x34\x12", 4); /* 魔数错成 0x12345678 */
   d3d12_fake_rt_set_qai(&rt, S_OK, qai_buf, (unsigned)sizeof(qai_buf));
   CHECK(open_adapter(&rt, &args) == S_OK);
   CHECK(sink_contains("kmd private info unusable: hr=0x00000000 "
                       "magic=0x12345678 payload=168"));
   CHECK(rt.funcs.pfnCloseAdapter(args.hAdapter) == S_OK);

   /* 情况 3：载荷长度不是 152 或 168——仍打开，日志说明原因。 */
   d3d12_log_reset_for_test();
   sink_reset();
   d3d12_fake_rt_init(&rt);
   (void)d3d12_fake_rt_build_qai_board(qai_buf);
   memcpy(qai_buf + 12, "\xb0\x00\x00\x00", 4); /* payload 错成 176 */
   d3d12_fake_rt_set_qai(&rt, S_OK, qai_buf, (unsigned)sizeof(qai_buf));
   CHECK(open_adapter(&rt, &args) == S_OK);
   CHECK(sink_contains("kmd private info unusable: hr=0x00000000 "
                       "magic=0x514b4752 payload=176"));
   CHECK(rt.funcs.pfnCloseAdapter(args.hAdapter) == S_OK);

   /* 情况 4～7：标记开关与内核历史缓冲能力位。打开行按三种写法写出 markers
    * 一项（开、开关关闭、内核没有历史缓冲位）；设备一侧的判定与打开行同一结果。
    * 能力位 0x20 是开发板实测的历史缓冲位；0 是 VERSION 查询失败或旧内核。 */
   {
      static const struct d3d12_caps_switches markers_on = {
         NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
      };
      static const struct d3d12_caps_switches markers_off = {
         NULL, NULL, NULL, NULL, NULL, NULL, NULL, "0"
      };
      static const struct d3d12_caps_switches markers_bad = {
         NULL, NULL, NULL, NULL, NULL, NULL, NULL, "yes"
      };

      /* 情况 4：能力位 0x20、开关不设——标记打开。 */
      d3d12_log_reset_for_test();
      sink_reset();
      d3d12_fake_rt_init(&rt);
      set_qai_caps(&rt, 0x20ull);
      d3d12_caps_set_test_switches(&markers_on);
      CHECK(open_adapter(&rt, &args) == S_OK);
      CHECK(sink_contains(" markers=1"));
      CHECK(d3d12_adapter_batched_markers(args.hAdapter.pDrvPrivate));
      CHECK(rt.funcs.pfnCloseAdapter(args.hAdapter) == S_OK);

      /* 情况 5：开关为 "0"——关闭，打开行写环境变量的那次取值。 */
      d3d12_log_reset_for_test();
      sink_reset();
      d3d12_fake_rt_init(&rt);
      set_qai_caps(&rt, 0x20ull);
      d3d12_caps_set_test_switches(&markers_off);
      CHECK(open_adapter(&rt, &args) == S_OK);
      CHECK(sink_contains("markers=0 (env RK_D3D12_MARKERS=0)"));
      CHECK(!d3d12_adapter_batched_markers(args.hAdapter.pDrvPrivate));
      CHECK(rt.funcs.pfnCloseAdapter(args.hAdapter) == S_OK);

      /* 情况 6：能力位为 0、开关不设——关闭，打开行写能力位。 */
      d3d12_log_reset_for_test();
      sink_reset();
      d3d12_fake_rt_init(&rt);
      set_qai_caps(&rt, 0ull);
      d3d12_caps_set_test_switches(&markers_on);
      CHECK(open_adapter(&rt, &args) == S_OK);
      CHECK(sink_contains("markers=0 (kernel caps 0x0 without history buffer)"));
      CHECK(!d3d12_adapter_batched_markers(args.hAdapter.pDrvPrivate));
      CHECK(rt.funcs.pfnCloseAdapter(args.hAdapter) == S_OK);

      /* 情况 7：开关取值不是 0 或 1——按打开处理，写一行原因；打开行写 1。 */
      d3d12_log_reset_for_test();
      sink_reset();
      d3d12_fake_rt_init(&rt);
      set_qai_caps(&rt, 0x20ull);
      d3d12_caps_set_test_switches(&markers_bad);
      CHECK(open_adapter(&rt, &args) == S_OK);
      CHECK(sink_contains("caps switch: RK_D3D12_MARKERS=\"yes\": unknown "
                          "value, use 1 (accepted: 0, 1)"));
      CHECK(sink_contains(" markers=1"));
      CHECK(d3d12_adapter_batched_markers(args.hAdapter.pDrvPrivate));
      CHECK(rt.funcs.pfnCloseAdapter(args.hAdapter) == S_OK);

      /* 打开为空：设备一侧的判定按"没有适配器"回假。 */
      CHECK(!d3d12_adapter_batched_markers(NULL));
   }
   d3d12_caps_set_test_switches(&caps_defaults);

   /* ---- 3. 适配器函数：能力回答移交后的返回值与未实现项 ---- */

   d3d12_log_reset_for_test();
   sink_reset();
   d3d12_fake_rt_init(&rt);
   CHECK(open_adapter(&rt, &args) == S_OK);
   hadapter = args.hAdapter;
   /* 等级上限取缺省的 11_0（逐项判定的最高档 11_1 被它压住），来源串写 default：
    * 模拟运行时缺省交回开发板实测的私有信息。 */
   CHECK(sink_contains("caps level=11_0 source=default compute_only=0"));

   /* pfnGetCaps：适配器能力的 49 类都已进回答表，67 不是其中任何一类的大小，
    * pData 非空，所以 E_INVALIDARG 来自大小检查；头文件注明已移到视频能力的
    * 1058、1063～1065 返回 E_NOTIMPL；表外取值（0、999、2000）也返回 E_NOTIMPL。
    * 逐项回答的核对在 tests/d3d12_caps_test.c。 */
   {
      int invalid = 0;
      int moved = 0;
      int unsupported = 0;

      for (i = 0; i < sizeof(caps_types) / sizeof(caps_types[0]); i++) {
         HRESULT hr;

         memset(&caps, 0, sizeof(caps));
         caps.Type = caps_types[i];
         caps.DataSize = 67;
         caps.pData = caps_buf;
         hr = rt.funcs.pfnGetCaps(hadapter, &caps);
         if (caps_types[i] == D3D12DDICAPS_TYPE_0030_CRYPTO_SESSION_SUPPORT ||
             caps_types[i] == D3D12DDICAPS_TYPE_0030_CONTENT_PROTECTION_SYSTEM_COUNT ||
             caps_types[i] == D3D12DDICAPS_TYPE_0030_CONTENT_PROTECTION_SYSTEM_SUPPORT ||
             caps_types[i] == D3D12DDICAPS_TYPE_0030_CRYPTO_SESSION_TRANSFORM_SUPPORT) {
            CHECK(hr == E_NOTIMPL);
            moved++;
         } else if ((int)caps_types[i] == 0 || (int)caps_types[i] == 999 ||
                    (int)caps_types[i] == 2000) {
            CHECK(hr == E_NOTIMPL);
            unsupported++;
         } else {
            CHECK(hr == E_INVALIDARG);
            invalid++;
         }
      }
      CHECK(invalid == 39);
      CHECK(moved == 4);
      CHECK(unsupported == 3);
      CHECK(sink_count("pfnGetCaps: invalid argument: Type=") == invalid);
      CHECK(sink_count("moved to the video caps") == moved);
      CHECK(sink_count("pfnGetCaps: unsupported Type=") == unsupported);
   }
   /* 同一表外 Type（999）只写一行：再调两次，行数不变。 */
   memset(&caps, 0, sizeof(caps));
   caps.Type = (D3D12DDICAPS_TYPE)999;
   CHECK(rt.funcs.pfnGetCaps(hadapter, &caps) == E_NOTIMPL);
   CHECK(rt.funcs.pfnGetCaps(hadapter, &caps) == E_NOTIMPL);
   CHECK(sink_count("pfnGetCaps: unsupported Type=999 ") == 1);
   CHECK(sink_count("pfnGetCaps: unsupported Type=") == 3);

   /* pfnFillDDITable：已交给函数表模块（d3d12_ddi_tables.c）实现。这里只核对
    * 移交后的结果：四种必需表按结构大小返回 S_OK，未知表类型返回 E_NOTIMPL，大小
    * 不符返回 E_INVALIDARG。表号、逐项覆盖与日志的细节在
    * tests/d3d12_ddi_tables_test.c。 */
   memset(&hrttable, 0, sizeof(hrttable));
   CHECK(rt.funcs.pfnFillDDITable(hadapter,
                                  D3D12DDI_TABLE_TYPE_DEVICE_CORE,
                                  &table.device_core,
                                  sizeof(table.device_core), 0,
                                  hrttable) == S_OK);
   CHECK(table.device_core.pfnCheckFormatSupport != NULL);
   CHECK(rt.funcs.pfnFillDDITable(hadapter,
                                  D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D,
                                  &table.command_list,
                                  sizeof(table.command_list), 0,
                                  hrttable) == S_OK);
   CHECK(table.command_list.pfnDrawInstanced != NULL);
   CHECK(rt.funcs.pfnFillDDITable(hadapter,
                                  D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D,
                                  &table.command_queue,
                                  sizeof(table.command_queue), 0,
                                  hrttable) == S_OK);
   CHECK(table.command_queue.pfnExecuteCommandLists != NULL);
   CHECK(rt.funcs.pfnFillDDITable(hadapter, D3D12DDI_TABLE_TYPE_DXGI,
                                  &table.dxgi_1_4,
                                  sizeof(DXGI1_4_DDI_BASE_FUNCTIONS), 0,
                                  hrttable) == S_OK);
   CHECK(table.dxgi_1_4.pfnPresent != NULL);
   CHECK(rt.funcs.pfnFillDDITable(hadapter, D3D12DDI_TABLE_TYPE_DXGI,
                                  &table.dxgi_1_6_1,
                                  sizeof(DXGI1_6_1_DDI_BASE_FUNCTIONS), 0,
                                  hrttable) == S_OK);
   CHECK(table.dxgi_1_6_1.pfnPresent != NULL);
   /* 表大小不符与未知表类型；同一未知类型只写一行。 */
   CHECK(rt.funcs.pfnFillDDITable(hadapter,
                                  D3D12DDI_TABLE_TYPE_DEVICE_CORE,
                                  &table.device_core,
                                  sizeof(table.device_core) - 8, 0,
                                  hrttable) == E_INVALIDARG);
   CHECK(rt.funcs.pfnFillDDITable(hadapter, (D3D12DDI_TABLE_TYPE)100,
                                  &table.device_core,
                                  sizeof(table.device_core), 0,
                                  hrttable) == E_NOTIMPL);
   CHECK(rt.funcs.pfnFillDDITable(hadapter, (D3D12DDI_TABLE_TYPE)100,
                                  &table.device_core,
                                  sizeof(table.device_core), 0,
                                  hrttable) == E_NOTIMPL);
   CHECK(sink_count("pfnFillDDITable: unknown table type") == 1);

   /* pfnGetOptionalDDITables：S_OK 且 *puEntries 置 0；入值写进行里。 */
   entries = 5;
   CHECK(rt.funcs.pfnGetOptionalDDITables(hadapter, &entries, &req) == S_OK);
   CHECK(entries == 0);
   CHECK(sink_contains("pfnGetOptionalDDITables: return 0 tables, "
                       "*puEntries in=5"));
   entries = 7;
   CHECK(rt.funcs.pfnGetOptionalDDITables(hadapter, &entries, &req) == S_OK);
   CHECK(entries == 0);
   CHECK(sink_count("pfnGetOptionalDDITables: return 0 tables") == 1);

   /* 设备创建与销毁已交给设备模块（d3d12_device.c）：pfnCalcPrivateDeviceSize
    * 回设备对象的大小（版本不符只写一行取值，不拒绝）；pfnCreateDevice 在
    * hDrvDevice 为空时返回 E_INVALIDARG；pfnDestroyDevice 对空句柄写一行错误行。
    * 完整校验、成功路径与保留地址范围在 tests/d3d12_device_test.c。 */
   {
      D3D12DDIARG_CALCPRIVATEDEVICESIZE calc_args;
      D3D12DDIARG_CREATEDEVICE_0003 create_args;
      D3D12DDI_HDEVICE hdevice;

      CHECK(rt.funcs.pfnCalcPrivateDeviceSize(hadapter, NULL) == 0);

      memset(&calc_args, 0, sizeof(calc_args));
      calc_args.Interface = D3D12DDI_INTERFACE_VERSION_R8;
      calc_args.Version = D3D12DDI_BUILD_VERSION_0110;
      CHECK(rt.funcs.pfnCalcPrivateDeviceSize(hadapter, &calc_args) ==
            sizeof(struct d3d12_device));
      CHECK(sink_contains("pfnCalcPrivateDeviceSize: Interface=0x000c0050 "
                          "Version=0x0000006e is not in the reported version "
                          "table"));

      memset(&create_args, 0, sizeof(create_args));
      create_args.Interface = D3D12DDI_INTERFACE_VERSION_R8;
      create_args.Version = D3D12DDI_BUILD_VERSION_0110;
      CHECK(rt.funcs.pfnCreateDevice(hadapter, &create_args) == E_INVALIDARG);
      CHECK(sink_contains("pArgs->hDrvDevice.pDrvPrivate is NULL, return "
                          "E_INVALIDARG"));

      memset(&hdevice, 0, sizeof(hdevice));
      rt.funcs.pfnDestroyDevice(hdevice);
      CHECK(sink_contains("pfnDestroyDevice: invalid argument: hDevice is "
                          "NULL"));
   }

   /* 关闭前再调两次同一 Type（1057）：循环里已调过一次，共 3 次，汇总行按
    * "调用点 + 原因"计数；移到视频的 1058 只调过一次，不进汇总。 */
   memset(&caps, 0, sizeof(caps));
   caps.Type = D3D12DDICAPS_TYPE_0030_PROTECTED_RESOURCE_SESSION_SUPPORT;
   caps.DataSize = 67;
   caps.pData = caps_buf;
   CHECK(rt.funcs.pfnGetCaps(hadapter, &caps) == E_INVALIDARG);
   CHECK(rt.funcs.pfnGetCaps(hadapter, &caps) == E_INVALIDARG);

   /* ---- 4. CloseAdapter：句柄为空、汇总行、释放 ---- */

   memset(&hadapter, 0, sizeof(hadapter));
   CHECK(rt.funcs.pfnCloseAdapter(hadapter) == E_INVALIDARG);
   CHECK(sink_contains("CloseAdapter: invalid argument: hAdapter is NULL"));

   hadapter = args.hAdapter;
   CHECK(rt.funcs.pfnCloseAdapter(hadapter) == S_OK);
   /* 没有建成的设备，运行时的引用是最后一个：关闭行之后紧跟一行释放行，两行
    * 都以 "CloseAdapter: adapter " 开头 */
   CHECK(sink_count("CloseAdapter: adapter ") == 2);
   CHECK(sink_count(" closed, live=") == 1);
   CHECK(sink_contains("closed, live=0, device references=0"));
   CHECK(sink_count("released (last reference)") == 1);
   CHECK(sink_contains("summary CloseAdapter:"));
   CHECK(sink_contains("d3d12_caps_get:1057:invalid x3"));
   CHECK(sink_contains("d3d12_caps_get:999:unsupported x3"));
   CHECK(sink_contains("d3d12_ddi_tables_fill:100 x2"));
   CHECK(sink_count("d3d12_caps_get:1058:video x1") == 0); /* 计数 1 不进 */

   /* ---- 5. 装载与建设备的完整次序（模拟运行时走全程，细节见
    * tests/d3d12_walk_test.c） ---- */

   d3d12_log_reset_for_test();
   sink_reset();
   d3d12_fake_rt_init(&rt);
   /* walk 自己调用 OpenAdapter12 与 CloseAdapter，不再单独打开适配器。 */
   d3d12_fake_rt_walk(&rt, 1, 0, &walk);
   CHECK(walk.open_adapter == S_OK);
   CHECK(walk.get_versions_count == S_OK);
   CHECK(walk.get_versions_fetch == S_OK);
   CHECK(walk.version_fetched == 0x000C0050006E0000ull);
   CHECK(walk.get_caps_pipeline == S_OK);
   CHECK(walk.create_device == S_OK);
   CHECK(walk.fill_device_core == S_OK);
   CHECK(walk.fill_command_list == S_OK);
   CHECK(walk.fill_command_queue == S_OK);
   CHECK(walk.fill_extended_features == S_OK);
   CHECK(walk.calc_device_size == sizeof(struct d3d12_device));
   /* 取表之后的次序走到 1082，节点映射写出节点 0。 */
   CHECK(walk.query_node_map == S_OK);
   CHECK(walk.node_map_value == 0);
   /* 模拟的 walk 按开发板实测的入参给私有内存，建设备与销毁都成功；建拆与
    * 次序的用例在 tests/d3d12_walk_test.c。 */
   CHECK(walk.create_ok == 1);
   CHECK(walk.create_first_fail == S_OK);
   CHECK(walk.live_after == 0);
   CHECK(walk.close_adapter == S_OK);
   /* 模拟回调的记录：整个次序里只有打开适配器时的一次私有信息调用。 */
   CHECK(d3d12_fake_rt_record_count(&rt) == 1);
   hr = d3d12_fake_rt_record(&rt, 0) ? d3d12_fake_rt_record(&rt, 0)->hr
                                     : E_FAIL;
   CHECK(hr == S_OK);
   CHECK(d3d12_fake_rt_record(&rt, 0)->size ==
         (unsigned)(RKG_QAI_PRIV_PAYLOAD_OFFSET + RKG_QAI_VERSION_BYTES_HW));
   CHECK(strcmp(d3d12_fake_rt_record(&rt, 0)->name,
                "pfnQueryAdapterInfoCb") == 0);
   /* 版本协商的关键行在完整次序里恰好一行（第一次成功调用）。 */
   CHECK(sink_count("pfnGetSupportedVersions: supported 9 DDI versions") == 1);

   /* ---- 6. 分配日志的 provider：打开时注册、对象释放时注销 ---- */

   /* 6a：打开一个适配器后计数为 1（进程内第一次注册写一行关键行），关闭适配器
    * （运行时的引用是最后一个）后回到 0。前面各组打开的适配器都已释放。 */
   d3d12_log_reset_for_test();
   sink_reset();
   d3d12_fake_rt_init(&rt);
   CHECK(pan_wddm_umdetw_register_count() == 0);
   CHECK(open_adapter(&rt, &args) == S_OK);
   hadapter = args.hAdapter;
   CHECK(pan_wddm_umdetw_register_count() == 1);
   CHECK(sink_contains("OpenAdapter12: allocation logging provider "
                       "Microsoft-Windows-D3DUmdLogging registered "
                       "(register count 1)"));
   CHECK(rt.funcs.pfnCloseAdapter(hadapter) == S_OK);
   CHECK(pan_wddm_umdetw_register_count() == 0);

   /* 6b：同一进程打开两个适配器，计数为 2；第二个只计数，不写关键行；关掉一个
    * 减到 1，再关一个回到 0。 */
   d3d12_log_reset_for_test();
   sink_reset();
   {
      D3D12DDIARG_OPENADAPTER args_a;
      D3D12DDIARG_OPENADAPTER args_b;
      D3D12DDI_HADAPTER ha;
      D3D12DDI_HADAPTER hb;

      d3d12_fake_rt_init(&rt);
      CHECK(open_adapter(&rt, &args_a) == S_OK);
      ha = args_a.hAdapter;
      CHECK(pan_wddm_umdetw_register_count() == 1);
      d3d12_fake_rt_init(&rt);
      CHECK(open_adapter(&rt, &args_b) == S_OK);
      hb = args_b.hAdapter;
      CHECK(pan_wddm_umdetw_register_count() == 2);
      CHECK(sink_count("Microsoft-Windows-D3DUmdLogging registered") == 1);
      CHECK(rt.funcs.pfnCloseAdapter(ha) == S_OK);
      CHECK(pan_wddm_umdetw_register_count() == 1);
      CHECK(rt.funcs.pfnCloseAdapter(hb) == S_OK);
      CHECK(pan_wddm_umdetw_register_count() == 0);
   }

   /* 6c：设备持有一个引用。关闭适配器后对象仍在（计数仍为 1），销毁设备时放掉
    * 设备的引用、计数才回到 0，注销也在这一方做。设备的入参取开发板实测的
    * Interface、Version 与 Flags。
    * 计数汇总按"适配器放掉最后一个引用、且进程里没有存活设备"写：关闭适配器时
    * 设备还活着，不写；销毁这台（最后一台）设备、设备一侧放掉最后一个引用时
    * 写，行首仍是 summary CloseAdapter:，排在 pfnDestroyDevice 的释放行之前。
    * 汇总只列计数大于 1 的条目，关闭之前先对同一个不支持的 Type 调两次
    * pfnGetCaps 造一个。 */
   d3d12_log_reset_for_test();
   sink_reset();
   d3d12_fake_rt_init(&rt);
   CHECK(open_adapter(&rt, &args) == S_OK);
   hadapter = args.hAdapter;
   CHECK(pan_wddm_umdetw_register_count() == 1);
   {
      D3D12DDIARG_CREATEDEVICE_0109 create_args;
      D3D12DDI_HDEVICE hdevice;
      static struct d3d12_device dev_mem;
      const char *summary;
      const char *released;

      memset(&dev_mem, 0, sizeof(dev_mem));
      memset(&create_args, 0, sizeof(create_args));
      create_args.hRTDevice.handle = (void *)0x11223344; /* 开发板实测 */
      create_args.Interface = 0x000C0050;                /* 开发板实测 */
      create_args.Version = 0x006E0000;                  /* 开发板实测 */
      create_args.pKTCallbacks = &rt.kt_cbs;
      create_args.hDrvDevice.pDrvPrivate = &dev_mem;
      create_args.p12UMCallbacks_0062 = &rt.um_cbs;
      create_args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
      CHECK(rt.funcs.pfnCreateDevice(
               hadapter,
               (const D3D12DDIARG_CREATEDEVICE_0003 *)&create_args) == S_OK);
      memset(&caps, 0, sizeof(caps));
      caps.Type = D3D12DDICAPS_TYPE_0030_PROTECTED_RESOURCE_SESSION_SUPPORT;
      caps.DataSize = 67;
      caps.pData = caps_buf;
      CHECK(rt.funcs.pfnGetCaps(hadapter, &caps) == E_INVALIDARG);
      CHECK(rt.funcs.pfnGetCaps(hadapter, &caps) == E_INVALIDARG);
      CHECK(rt.funcs.pfnCloseAdapter(hadapter) == S_OK);
      CHECK(pan_wddm_umdetw_register_count() == 1);
      CHECK(sink_contains("closed, live=1, device references=1"));
      CHECK(sink_count("summary CloseAdapter:") == 0); /* 设备还活着 */
      CHECK(sink_count("released (last reference)") == 0);
      memset(&hdevice, 0, sizeof(hdevice));
      hdevice.pDrvPrivate = &dev_mem;
      rt.funcs.pfnDestroyDevice(hdevice);
      CHECK(pan_wddm_umdetw_register_count() == 0);
      CHECK(sink_count("summary CloseAdapter:") == 1);
      CHECK(sink_contains("d3d12_caps_get:1057:invalid x2"));
      summary = strstr(sink_buf, "summary CloseAdapter:");
      released = strstr(sink_buf, "pfnDestroyDevice: adapter ");
      CHECK(released != NULL &&
            strstr(released, "released (last reference)") != NULL);
      CHECK(summary != NULL && released != NULL && summary < released);
   }

   /* 6e：汇总的条件是"进程里没有存活设备"，按存活设备数判，不只看本适配器的
    * 引用。照文明 6 一局的次序（ISS-D12-LOAD-LOG-T557 的 d3d12umd-8280.log）：
    * 适配器 A 上的主设备一直活着；运行时另开适配器 B，建设备、拆设备、关闭 B，
    * B 的最后一个引用放掉时 live=1，不写汇总（以前每次 CloseAdapter 都写，一局
    * 写了 20 份）。之后关闭 A（设备还持有引用）也不写；拆掉主设备、A 放掉最后
    * 一个引用时 live=0，写一份，排在 pfnDestroyDevice 的释放行之前。 */
   d3d12_log_reset_for_test();
   sink_reset();
   {
      static struct d3d12_fake_rt rt_b;
      static struct d3d12_device dev_a;
      static struct d3d12_device dev_b;
      D3D12DDIARG_OPENADAPTER args_a;
      D3D12DDIARG_OPENADAPTER args_b;
      D3D12DDIARG_CREATEDEVICE_0109 create_args;
      D3D12DDI_HADAPTER ha;
      D3D12DDI_HADAPTER hb;
      D3D12DDI_HDEVICE hdevice;
      const char *summary;
      const char *released;

      d3d12_fake_rt_init(&rt);
      CHECK(open_adapter(&rt, &args_a) == S_OK);
      ha = args_a.hAdapter;
      memset(&dev_a, 0, sizeof(dev_a));
      memset(&create_args, 0, sizeof(create_args));
      create_args.hRTDevice.handle = (void *)0x11223344; /* 开发板实测 */
      create_args.Interface = 0x000C0050;                /* 开发板实测 */
      create_args.Version = 0x006E0000;                  /* 开发板实测 */
      create_args.pKTCallbacks = &rt.kt_cbs;
      create_args.hDrvDevice.pDrvPrivate = &dev_a;
      create_args.p12UMCallbacks_0062 = &rt.um_cbs;
      create_args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
      CHECK(rt.funcs.pfnCreateDevice(
               ha, (const D3D12DDIARG_CREATEDEVICE_0003 *)&create_args) == S_OK);
      memset(&caps, 0, sizeof(caps));
      caps.Type = D3D12DDICAPS_TYPE_0030_PROTECTED_RESOURCE_SESSION_SUPPORT;
      caps.DataSize = 67;
      caps.pData = caps_buf;
      CHECK(rt.funcs.pfnGetCaps(ha, &caps) == E_INVALIDARG);
      CHECK(rt.funcs.pfnGetCaps(ha, &caps) == E_INVALIDARG);

      d3d12_fake_rt_init(&rt_b);
      CHECK(open_adapter(&rt_b, &args_b) == S_OK);
      hb = args_b.hAdapter;
      memset(&dev_b, 0, sizeof(dev_b));
      create_args.pKTCallbacks = &rt_b.kt_cbs;
      create_args.hDrvDevice.pDrvPrivate = &dev_b;
      create_args.p12UMCallbacks_0062 = &rt_b.um_cbs;
      CHECK(rt_b.funcs.pfnCreateDevice(
               hb, (const D3D12DDIARG_CREATEDEVICE_0003 *)&create_args) == S_OK);
      memset(&hdevice, 0, sizeof(hdevice));
      hdevice.pDrvPrivate = &dev_b;
      rt_b.funcs.pfnDestroyDevice(hdevice);
      CHECK(rt_b.funcs.pfnCloseAdapter(hb) == S_OK);
      CHECK(sink_contains("closed, live=1, device references=0"));
      CHECK(sink_count("CloseAdapter: adapter ") == 2); /* 关闭行与释放行 */
      CHECK(sink_count("released (last reference)") == 1);
      CHECK(sink_count("summary CloseAdapter:") == 0); /* 主设备还活着 */

      CHECK(rt.funcs.pfnCloseAdapter(ha) == S_OK);
      CHECK(sink_count("summary CloseAdapter:") == 0);
      memset(&hdevice, 0, sizeof(hdevice));
      hdevice.pDrvPrivate = &dev_a;
      rt.funcs.pfnDestroyDevice(hdevice);
      CHECK(sink_count("released (last reference)") == 2);
      CHECK(sink_count("summary CloseAdapter:") == 1);
      CHECK(sink_contains("d3d12_caps_get:1057:invalid x2"));
      summary = strstr(sink_buf, "summary CloseAdapter:");
      released = strstr(sink_buf, "pfnDestroyDevice: adapter ");
      CHECK(summary != NULL && released != NULL && summary < released);
      CHECK(pan_wddm_umdetw_register_count() == 0);
   }

   /* 6d：注册是打开的最后一步，打开在注册之前失败（参数校验的三处）时计数
    * 不变。 */
   d3d12_log_reset_for_test();
   sink_reset();
   CHECK(pan_wddm_umdetw_register_count() == 0);
   CHECK(OpenAdapter12(NULL) == E_INVALIDARG);
   CHECK(pan_wddm_umdetw_register_count() == 0);
   memset(&args, 0, sizeof(args));
   args.pAdapterFuncs = &rt.funcs;
   CHECK(OpenAdapter12(&args) == E_INVALIDARG);
   CHECK(pan_wddm_umdetw_register_count() == 0);
   memset(&args, 0, sizeof(args));
   args.pAdapterCallbacks = &rt.cbs;
   CHECK(OpenAdapter12(&args) == E_INVALIDARG);
   CHECK(pan_wddm_umdetw_register_count() == 0);

   d3d12_log_set_sink(NULL, NULL);
   d3d12_policy_set_test_input(NULL);
   d3d12_caps_set_test_switches(NULL);

   printf("d3d12_adapter_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
