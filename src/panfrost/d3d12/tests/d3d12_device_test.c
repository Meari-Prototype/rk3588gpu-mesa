/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 设备创建与销毁的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架
 * 约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测函数在 d3d12_device.c。用例与模块文档 rk3588gpu-win/docs/d3d12/loading/device/ 的
 * "私有内存的大小""校验""保留地址范围""存活设备数"与 reference.md 的日志行逐条
 * 对应：
 *   1. pfnCalcPrivateDeviceSize：pArgs 为空返回 0 并写错误行；正常与未知的
 *      Flags 回设备对象的大小；Interface 与 Version 不是报告的版本时只写一行
 *      取值，不拒绝。
 *   2. pfnCreateDevice：开发板实测入参（Interface=0xC0050、Version=0x6E0000、
 *      Flags=0）建出设备，设备对象、两张回调表副本、运行时句柄与适配器标识
 *      都对；建设备期间自备的回调一次也没有被调用。
 *   3. Flags 取头文件的三个值与 0xFFFFFFFF：全部建出，未知位只写一行。
 *   4. 保留地址范围取 0、1、3 条：复制到堆上，改动原数组不影响副本，每条写
 *      一行起点与大小；3 条而指针为空时返回 E_INVALIDARG。
 *   5. 校验的每个空指针与未报告版本各一次，存活设备数不变。
 *   6. pfnDestroyDevice：空句柄写错误行；正常销毁后存活设备数回到 0，关闭行
 *      带 live=。
 *   7. PanVK 一侧五个对象、紧接着的两条保留地址范围、全零顶点缓冲与第六步内部绑定
 *      布局的建立与拆除次序（假后端记下每一步）、两条范围按 64 KiB 取整后交给地址
 *      分配器、kmod 设备交进物理设备之后不再由设备对象持有，以及 GPU 参数一行与五类
 *      未释放计数在销毁时归零。
 *   7b. 建设备时预留范围先合并再预留：两条重叠的一组合并成
 *      一条、地址分配器收到一次调用（0x110000000、0x30000），建成行写
 *      "2 requested, 1 after merging, 1 reserved"；堆外的一组一条也不交下去，
 *      丢弃条数与第一条的原因各写一行。
 *      数据窗口径（假后端的 address_stats 报 data_window_size 非 0，模块文档
 *      memory/gpu-va/）下首窗外的范围按整个 64 位地址空间合并、原样交给地址分配器，
 *      不在前端丢弃，写数据窗口径那一行；缺省口径照旧裁剪。
 *   7c. 有一条预留占不住时建设备失败：返回 E_INVALIDARG，失败行把预留算作第 5 步
 *      （共 7 步），已建成的四步按相反次序拆掉；范围本身与汇总各写一行，两个数组
 *      已释放，存活设备数不变。
 *   7d. 预留窗口盖住全零顶点缓冲本来会取到的地址时建设备仍然成功：假后端的地址
 *      分配器把已被零顶点缓冲占住的窗口算作不空闲，次序反过来（零缓冲先取地址）
 *      预留就会回假并让建设备失败；记录里预留排在 zerovb:create 之前，零缓冲取到
 *      的地址落在窗口之外。
 *   8. 没有后端表时建设备返回 E_FAIL 并写出一行原因，存活设备数不变。
 *   9. 后端六步各注入一次失败：返回该步的 HRESULT，失败行写出步号、步名、返回码与
 *      已建成的部分，五条逆操作按相反次序执行完毕（零顶点缓冲的逆操作在逻辑设备那
 *      一条里），保留地址范围的副本已释放，五类未释放计数归零，存活设备数不变。
 *  10. 销毁行写出五类未释放计数；有对象没被释放时残留的条数出现在同一行。
 *  11. 架构函数表在六步建成之后按后端交出的 GPU 号选：0xa8670005（开发板实测）、
 *      v12、v13 各选到自己的表；架构 7、5、0 选不到表、后端交不出 GPU 参数时建
 *      设备返回 E_FAIL，失败行写出 GPU 号，六步按相反次序拆掉。
 *  12. 选到架构表之后判一次着色器模型：假后端的缺省能力判到 6.9 正式版、没有不
 *      满足的条件（PanVK 报告长向量），与适配器的回答相同；把 long_vector 置假判到
 *      6.8_RELEASE、条件名 longVector，并写一行“与适配器回答不同”的原因；把
 *      compute_derivative_group_linear 置假判到 6.5_RELEASE、条件名
 *      computeDerivativeGroupLinear，并写一行“与适配器回答不同”的原因；把
 *      shader_int16 置假判到 5.1_RELEASE，同样写一行“与适配器回答不同”的原因；
 *      能力一项回假时设备照建、按 6.0_RELEASE 处理并写一行原因；
 *      适配器没有硬件事实（假后端的 adapter_hw 一项交回 valid 为 0）时适配器按
 *      6.0 回答，设备上仍判到 6.9，写一行“与适配器回答不同”的原因并写出
 *      hw.valid=0。适配器一侧的回答取假后端的 adapter_hw 一项：用例的适配器句柄是
 *      标识值，不能解引用。
 *  13. 视口号与层号的输出能力在建设备之后核对：缺省（适配器架构 10、设备两项
 *      为真、开关打开）不写原因；把设备的 shader_output_layer 置假时写一行
 *      "设备 ……、适配器 =TRUE"的原因；开关关闭时写一行"设备两项为真、适配器
 *      =FALSE、RK_VK_GS=0"；适配器没有硬件事实时写一行 =FALSE 与 hw.valid=0，
 *      着色器模型的"与适配器回答不同"一行照旧出现。四种都仍然建出设备。
 *      视图实例化同样核对：缺省三项为真、适配器回答 1，不写原因；开关关闭或
 *      适配器是架构 12 时适配器回答 0、写一行"设备三项、适配器
 *      ViewInstancingTier=0"的原因；设备的 multiview 置假时适配器回答 1、写一行
 *      三项为 0/1/1 的原因。都仍然建出设备。
 *  13b. 逐项判定用的五项能力（逻辑运算、几何与细分两段、视口数、强制采样数的后端
 *      表入口）在建设备之后各核一次：缺省两侧一致、不写原因；设备的 logic_op 置假
 *      时写一行"字段、adapter=1 device=0、运行时已经采用的等级 11_0"，其余四项不
 *      写；视口数只要求不少于 16，设备报 32 不写、报 8 写一行"adapter=16 device=8"；
 *      同一进程再建一台同样的设备，同一项只写一次。开关与几何着色器开关都走单测
 *      钩子固定，结论不随开发机的环境变量变。都仍然建出设备。
 *  14. 设备的"已移除"状态：新设备为假；置位一次回真并写一行"first seen at"；之后
 *      的置位回假、不写行、记录不变；认领报码三次回真、假、假，没再报出的次数为 2；
 *      拆设备在关闭行之前写汇总行；同一块私有内存上再建一台从 0 开始（它的置位行
 *      是第二行）；后端 device_lost 为真时查询回真并写成 backend device_lost；两个
 *      线程各置位 1000 次只有一次回真、只写一行；E_OUTOFMEMORY 不置位、移除码置位
 *      并记下回调名；没有置位的设备拆时不写汇总行。
 *
 * 输入说明：pfnCalcPrivateDeviceSize 的 Flags=0 与 pfnCreateDevice 的
 * Interface=0xC0050、Version=0x6E0000、Flags=0 是开发板实测值，按原样输入；
 * Flags 另取头文件的每个取值与 0xFFFFFFFF；Interface、Version 各取一个未报告的
 * 版本。日志走输出钩子（d3d12_log_set_sink），不写日志文件。第 14 组的
 * 0x887A0006 是开发板上 D3D10 前端读到的移除原因（模块文档
 * rk3588gpu-win/docs/d3d-umd/gallium/device-lost/platform.md 的"dwm 与程序"表），0x887A0005、
 * 0x88760870 与 E_OUTOFMEMORY 取自 SDK 与 WDK 头（d3d12_removed_rules.h 的说明）。
 *
 * PanVK 一侧的五个对象与第六步的内部绑定布局由 d3d12_fake_backend.c 的假后端建：
 * PC 上没有本驱动的适配器，真的七步无法创建。用例核对建立与拆除的次序、kmod 设备
 * 交进物理设备之后不再由本设备持有、保留地址范围逐条交给地址分配器，以及没有后端
 * 时建设备返回失败。
 */
// 文档：D12-LOAD-DEV

#include "d3d12_device.h"

#include "d3d12_caps.h"
#include "d3d12_caps_rules.h"
#include "d3d12_fake_backend.h"
#include "d3d12_log.h"
#include "d3d12_resource_rules.h"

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
static char sink_buf[128 * 1024];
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
   sink_buf[0] = '\0';
   d3d12_log_reset_for_test();
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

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

/* ---- 自备的私有内存与运行时回调 -------------------------------------------- */

/* 运行时给的私有内存：create 就地构造设备对象，destroy 后由用例重新初始化。
 * 设备的私有内存按最大对齐给出；这里直接用一个设备对象当缓冲。 */
static struct d3d12_device dev_mem;

/* 两张回调表都放一个可分辨的函数；设备只保存副本，不调用它们。调用次数用于
 * 断言建设备期间没有调用运行时回调。 */
static D3DDDI_DEVICECALLBACKS kt_cbs;
static D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 um_cbs;
/* 0112、0116 两版核心层回调（_0062 加尾项）：建设备按选中档的版本取，尾项只
 * 记下、不调用。两版的 19、20 项各放一个可分辨的函数，用例据此分辨代码有没有
 * 读它们。 */
static D3D12DDI_CORELAYER_DEVICECALLBACKS_0112 um_cbs_0112;
static D3D12DDI_CORELAYER_DEVICECALLBACKS_0116 um_cbs_0116;
static int callback_calls;

static HRESULT APIENTRY
test_allocate_cb(HANDLE hDevice, D3DDDICB_ALLOCATE *pAllocate)
{
   (void)hDevice;
   (void)pAllocate;
   callback_calls++;
   return E_FAIL;
}

static VOID APIENTRY CALLBACK
test_set_error_cb(D3D10DDI_HRTDEVICE hRTDevice, HRESULT hr)
{
   (void)hRTDevice;
   (void)hr;
   callback_calls++;
}

static HRESULT APIENTRY CALLBACK
test_create_native_fence_cb(D3D12DDI_HRTDEVICE hRTDevice,
                            D3D12DDI_HRTFENCE hRTFence,
                            D3DKMT_CREATENATIVEFENCE *pArgs)
{
   (void)hRTDevice;
   (void)hRTFence;
   (void)pArgs;
   callback_calls++;
   return E_FAIL;
}

static HRESULT APIENTRY CALLBACK
test_open_native_fence_cb(D3D12DDI_HRTDEVICE hRTDevice,
                          D3D12DDI_HRTFENCE hRTFence,
                          D3DKMT_OPENNATIVEFENCEFROMNTHANDLE *pArgs)
{
   (void)hRTDevice;
   (void)hRTFence;
   (void)pArgs;
   callback_calls++;
   return E_FAIL;
}

static void
cbs_init(void)
{
   memset(&kt_cbs, 0, sizeof(kt_cbs));
   memset(&um_cbs, 0, sizeof(um_cbs));
   memset(&um_cbs_0112, 0, sizeof(um_cbs_0112));
   memset(&um_cbs_0116, 0, sizeof(um_cbs_0116));
   kt_cbs.pfnAllocateCb = test_allocate_cb;
   um_cbs.pfnSetErrorCb = test_set_error_cb;
   um_cbs_0112.pfnSetErrorCb = test_set_error_cb;
   um_cbs_0112.pfnCreateNativeFenceCb = test_create_native_fence_cb;
   um_cbs_0116.pfnSetErrorCb = test_set_error_cb;
   um_cbs_0116.pfnCreateNativeFenceCb = test_create_native_fence_cb;
   um_cbs_0116.pfnOpenNativeFenceCb = test_open_native_fence_cb;
   callback_calls = 0;
}

/* 打开设备时的适配器句柄：设备只把 pDrvPrivate 记作标识。 */
static D3D12DDI_HADAPTER
make_adapter(void)
{
   D3D12DDI_HADAPTER hAdapter;

   memset(&hAdapter, 0, sizeof(hAdapter));
   hAdapter.pDrvPrivate = (void *)0x55667788;
   return hAdapter;
}

/* 设备句柄：pDrvPrivate 指向自备的私有内存。 */
static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = &dev_mem;
   return hDevice;
}

/* 开发板实测的入参，按原样填（Interface=0xC0050、Version=0x6E0000、Flags=0）；
 * pReserveRanges 与 NumReserveRanges 由调用方按用例改写。 */
static void
args_board(D3D12DDIARG_CREATEDEVICE_0109 *args)
{
   memset(args, 0, sizeof(*args));
   args->hRTDevice.handle = (void *)0x11223344;
   args->Interface = 0xC0050; /* 开发板实测 */
   args->Version = 0x6E0000;  /* 开发板实测 */
   args->pKTCallbacks = &kt_cbs;
   args->hDrvDevice.pDrvPrivate = &dev_mem;
   args->p12UMCallbacks_0062 = &um_cbs;
   args->Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
}

static void
destroy_device(void)
{
   D3D12DDI_HDEVICE hDevice = make_device();

   d3d12_device_destroy(hDevice);
}

/* ---- 1. pfnCalcPrivateDeviceSize ---- */

static void
case_calc(void)
{
   const SIZE_T size = sizeof(struct d3d12_device);
   D3D12DDIARG_CALCPRIVATEDEVICESIZE args;

   sink_reset();
   CHECK(d3d12_device_calc_private_size(NULL) == 0);
   CHECK(sink_contains("pfnCalcPrivateDeviceSize: invalid argument: pArgs is "
                       "NULL, return 0"));

   /* 开发板实测 Interface=0xC0050、Version=0x6E0000、Flags=0。 */
   memset(&args, 0, sizeof(args));
   args.Interface = 0xC0050;
   args.Version = 0x6E0000;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   CHECK(d3d12_device_calc_private_size(&args) == size);
   CHECK(!sink_contains("is not in the reported version table"));

   /* Flags 按头文件枚举的全部取值另加 0xFFFFFFFF：都回同一个大小。 */
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_DISABLE_IMPLICIT_MGPU;
   CHECK(d3d12_device_calc_private_size(&args) == size);
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_DEBUGGABLE;
   CHECK(d3d12_device_calc_private_size(&args) == size);
   args.Flags = (D3D12DDI_CREATE_DEVICE_FLAGS)0xFFFFFFFFu;
   CHECK(d3d12_device_calc_private_size(&args) == size);

   /* 未报告的 Interface 与 Version：只写一行取值，不拒绝。 */
   sink_reset();
   args.Interface = 0x000C004F;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   CHECK(d3d12_device_calc_private_size(&args) == size);
   CHECK(sink_contains("pfnCalcPrivateDeviceSize: Interface=0x000c004f "
                       "Version=0x006e0000 is not in the reported version "
                       "table"));
   args.Interface = 0xC0050;
   args.Version = 0x006D0000;
   CHECK(d3d12_device_calc_private_size(&args) == size);
   CHECK(sink_count("is not in the reported version table") == 1);
}

/* ---- 2. 开发板实测入参建出设备 ---- */

static void
case_create_board(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter = make_adapter();

   cbs_init();
   args_board(&args);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);

   CHECK(dev_mem.hRTDevice.handle == (void *)0x11223344);
   CHECK(dev_mem.interface == 0xC0050);
   CHECK(dev_mem.version == 0x6E0000);
   CHECK(dev_mem.ddi_build == 110);
   CHECK(dev_mem.flags == D3D12DDI_CREATE_DEVICE_FLAG_NONE);
   CHECK(dev_mem.adapter == hAdapter.pDrvPrivate);
   CHECK(dev_mem.kt_callbacks.pfnAllocateCb == test_allocate_cb);
   CHECK(dev_mem.um_callbacks.pfnSetErrorCb == test_set_error_cb);
   CHECK(dev_mem.reserve_ranges == NULL);
   CHECK(dev_mem.num_reserve_ranges == 0);
   CHECK(d3d12_device_live_count() == 1);
   CHECK(sink_contains("pfnCreateDevice: device "));
   CHECK(sink_contains("Interface=0x000c0050 Version=0x006e0000 "
                       "Flags=0x00000000, reserve=0, kmod device "));
   CHECK(sink_contains("live=1"));
   /* 建设备期间不调用运行时回调。 */
   CHECK(callback_calls == 0);

   sink_reset();
   destroy_device();
   CHECK(d3d12_device_live_count() == 0);
   CHECK(sink_contains("pfnDestroyDevice: device "));
   CHECK(sink_contains("destroyed, live=0"));
   CHECK(callback_calls == 0);
}

/* ---- 2b. 0112 档记下两个新回调，0110 档不读 0062 之后的尾项 ---- */

static void
case_corelayer_callbacks(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter = make_adapter();

   cbs_init();

   /* 0112 档：运行时传 0112 版的回调表（19 项），建设备记下
    * pfnCreateNativeFenceCb；0116 档的 pfnOpenNativeFenceCb 不在这一版里，为
    * NULL。 */
   args_board(&args);
   args.Version = 0x00700000;
   args.p12UMCallbacks_0112 = &um_cbs_0112;
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.ddi_build == 112);
   CHECK(dev_mem.um_callbacks.pfnSetErrorCb == test_set_error_cb);
   CHECK(dev_mem.create_native_fence_cb == test_create_native_fence_cb);
   CHECK(dev_mem.open_native_fence_cb == NULL);
   CHECK(sink_contains("corelayer callbacks 112, create native fence cb "));
   CHECK(sink_contains("open native fence cb "));
   CHECK(callback_calls == 0);
   destroy_device();

   /* 0110 档：把 0116 版的表按 0062 的前缀交进去（同一块内存，尾项里放的是
    * 可分辨的函数）。档是 0110 时两个尾项都不读，记下的值为 NULL。 */
   args_board(&args);
   args.p12UMCallbacks_0062 =
      (const D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 *)&um_cbs_0116;
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.ddi_build == 110);
   CHECK(dev_mem.um_callbacks.pfnSetErrorCb == test_set_error_cb);
   CHECK(dev_mem.create_native_fence_cb == NULL);
   CHECK(dev_mem.open_native_fence_cb == NULL);
   CHECK(sink_contains("corelayer callbacks 62, create native fence cb "));
   CHECK(callback_calls == 0);
   destroy_device();

   /* 0111 档同样不读 0112 的尾项。 */
   args_board(&args);
   args.Version = 0x006F0000;
   args.p12UMCallbacks_0112 = &um_cbs_0112;
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.ddi_build == 111);
   CHECK(dev_mem.create_native_fence_cb == NULL);
   CHECK(dev_mem.open_native_fence_cb == NULL);
   CHECK(sink_contains("corelayer callbacks 62, create native fence cb "));
   destroy_device();
}

/* ---- 3. Flags 的全部取值与未知位 ---- */

static void
case_flags(void)
{
   static const D3D12DDI_CREATE_DEVICE_FLAGS known[] = {
      D3D12DDI_CREATE_DEVICE_FLAG_NONE,
      D3D12DDI_CREATE_DEVICE_FLAG_DISABLE_IMPLICIT_MGPU,
      D3D12DDI_CREATE_DEVICE_FLAG_DEBUGGABLE,
   };
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter = make_adapter();
   size_t i;

   cbs_init();
   for (i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
      args_board(&args);
      args.Flags = known[i];
      sink_reset();
      CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
      CHECK(dev_mem.flags == known[i]);
      CHECK(!sink_contains("unknown flags"));
      CHECK(d3d12_device_live_count() == 1);
      destroy_device();
      CHECK(d3d12_device_live_count() == 0);
   }

   /* 未知位：建出，写一行；同一个原因只写一行。 */
   sink_reset();
   args_board(&args);
   args.Flags = (D3D12DDI_CREATE_DEVICE_FLAGS)0xFFFFFFFFu;
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.flags == (D3D12DDI_CREATE_DEVICE_FLAGS)0xFFFFFFFFu);
   CHECK(sink_contains("unknown flags 0xffffffff (known 0x00000003), "
                       "continuing"));
   CHECK(sink_contains("Flags=0xffffffff"));
   destroy_device();
   args_board(&args);
   args.Flags = (D3D12DDI_CREATE_DEVICE_FLAGS)0xFFFFFFFFu;
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(sink_count("unknown flags") == 1);
   destroy_device();
   CHECK(d3d12_device_live_count() == 0);
}

/* ---- 4. 保留地址范围 ---- */

static void
case_ranges(void)
{
   D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE ranges[3];
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter = make_adapter();

   cbs_init();
   memset(ranges, 0, sizeof(ranges));
   ranges[0].StartAddress = 0x100000000ull;
   ranges[0].SizeInBytes = 0x2000;
   args_board(&args);
   args.pReserveRanges = ranges;
   args.NumReserveRanges = 1;
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.num_reserve_ranges == 1);
   CHECK(dev_mem.reserve_ranges != NULL);
   CHECK(dev_mem.reserve_ranges[0].StartAddress == 0x100000000ull);
   CHECK(dev_mem.reserve_ranges[0].SizeInBytes == 0x2000);
   CHECK(sink_contains("pfnCreateDevice: reserve range[0] "
                       "StartAddress=0x0000000100000000 "
                       "SizeInBytes=0x0000000000002000"));
   /* 副本与运行时给的数组分开：改动原数组不影响设备。 */
   ranges[0].StartAddress = 0xDEADBEEF;
   ranges[0].SizeInBytes = 0x10;
   CHECK(dev_mem.reserve_ranges[0].StartAddress == 0x100000000ull);
   CHECK(dev_mem.reserve_ranges[0].SizeInBytes == 0x2000);
   destroy_device();
   CHECK(d3d12_device_live_count() == 0);

   memset(ranges, 0, sizeof(ranges));
   ranges[0].StartAddress = 0x110000000ull;
   ranges[0].SizeInBytes = 0x100;
   ranges[1].StartAddress = 0x120000000ull;
   ranges[1].SizeInBytes = 0x200;
   ranges[2].StartAddress = 0x130000000ull;
   ranges[2].SizeInBytes = 0x300;
   args_board(&args);
   args.pReserveRanges = ranges;
   args.NumReserveRanges = 3;
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.num_reserve_ranges == 3);
   CHECK(dev_mem.reserve_ranges[2].StartAddress == 0x130000000ull);
   CHECK(dev_mem.reserve_ranges[2].SizeInBytes == 0x300);
   CHECK(sink_count("pfnCreateDevice: reserve range[") == 3);
   destroy_device();
   CHECK(d3d12_device_live_count() == 0);
}

/* ---- 5. 校验：每个空指针与未报告版本各一次 ---- */

static void
case_invalid(void)
{
   D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE ranges[3];
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter = make_adapter();

   cbs_init();
   memset(ranges, 0, sizeof(ranges));

   sink_reset();
   CHECK(d3d12_device_create(hAdapter, NULL) == E_INVALIDARG);
   CHECK(sink_contains("pfnCreateDevice: invalid argument: pArgs is NULL, "
                       "return E_INVALIDARG (0x80070057)"));

   sink_reset();
   args_board(&args);
   args.hDrvDevice.pDrvPrivate = NULL;
   CHECK(d3d12_device_create(hAdapter, &args) == E_INVALIDARG);
   CHECK(sink_contains("pArgs->hDrvDevice.pDrvPrivate is NULL, return "
                       "E_INVALIDARG"));

   sink_reset();
   args_board(&args);
   args.Interface = 0x000C0040;
   CHECK(d3d12_device_create(hAdapter, &args) == E_INVALIDARG);
   CHECK(sink_contains("Interface=0x000c0040 Version=0x006e0000 is not in the "
                       "reported version table"));

   /* 0111 在版本档表里：建成并记下 111，随后拆掉。0113、0114、0115 也在表里：
    * 回调版本与 0112 档相同（0112 版），建成并各记下 113、114、115。0116、0117
    * 与 0118 在表里，回调版本是 0116 版，建成并记下 116、117、118。0119 及以后
    * 的构建号不在表里，0110 以下的构建号也不在表里：两者都拒绝并写原因。 */
   sink_reset();
   args_board(&args);
   args.Version = 0x006F0000;
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.ddi_build == 111);
   destroy_device();
   CHECK(d3d12_device_live_count() == 0);

   sink_reset();
   args_board(&args);
   args.Version = 0x00710000;
   args.p12UMCallbacks_0112 = &um_cbs_0112;
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.ddi_build == 113);
   CHECK(dev_mem.create_native_fence_cb == test_create_native_fence_cb);
   CHECK(dev_mem.open_native_fence_cb == NULL);
   destroy_device();

   sink_reset();
   args_board(&args);
   args.Version = 0x00720000;
   args.p12UMCallbacks_0112 = &um_cbs_0112;
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.ddi_build == 114);
   CHECK(dev_mem.create_native_fence_cb == test_create_native_fence_cb);
   CHECK(dev_mem.open_native_fence_cb == NULL);
   destroy_device();

   sink_reset();
   args_board(&args);
   args.Version = 0x00730000;
   args.p12UMCallbacks_0112 = &um_cbs_0112;
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.ddi_build == 115);
   CHECK(dev_mem.create_native_fence_cb == test_create_native_fence_cb);
   CHECK(dev_mem.open_native_fence_cb == NULL);
   destroy_device();

   /* 0116、0117 与 0118 档的回调版本是 0116 版：两个原生栅栏回调都记下。 */
   sink_reset();
   args_board(&args);
   args.Version = 0x00740000;
   args.p12UMCallbacks_0116 = &um_cbs_0116;
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.ddi_build == 116);
   CHECK(dev_mem.create_native_fence_cb == test_create_native_fence_cb);
   CHECK(dev_mem.open_native_fence_cb == test_open_native_fence_cb);
   destroy_device();

   sink_reset();
   args_board(&args);
   args.Version = 0x00750000;
   args.p12UMCallbacks_0116 = &um_cbs_0116;
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.ddi_build == 117);
   CHECK(dev_mem.create_native_fence_cb == test_create_native_fence_cb);
   CHECK(dev_mem.open_native_fence_cb == test_open_native_fence_cb);
   destroy_device();

   sink_reset();
   args_board(&args);
   args.Version = 0x00760000;
   args.p12UMCallbacks_0116 = &um_cbs_0116;
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.ddi_build == 118);
   CHECK(dev_mem.create_native_fence_cb == test_create_native_fence_cb);
   CHECK(dev_mem.open_native_fence_cb == test_open_native_fence_cb);
   destroy_device();

   sink_reset();
   args_board(&args);
   args.Version = 0x00770000;
   CHECK(d3d12_device_create(hAdapter, &args) == E_INVALIDARG);
   CHECK(sink_contains("Interface=0x000c0050 Version=0x00770000 is not in the "
                       "reported version table"));

   sink_reset();
   args_board(&args);
   args.Version = 0x006D0000;
   CHECK(d3d12_device_create(hAdapter, &args) == E_INVALIDARG);
   CHECK(sink_contains("Interface=0x000c0050 Version=0x006d0000 is not in the "
                       "reported version table"));

   sink_reset();
   args_board(&args);
   args.pKTCallbacks = NULL;
   CHECK(d3d12_device_create(hAdapter, &args) == E_INVALIDARG);
   CHECK(sink_contains("pArgs->pKTCallbacks is NULL, return E_INVALIDARG"));

   sink_reset();
   args_board(&args);
   args.p12UMCallbacks_0062 = NULL;
   CHECK(d3d12_device_create(hAdapter, &args) == E_INVALIDARG);
   CHECK(sink_contains("pArgs->p12UMCallbacks_0062 is NULL, return "
                       "E_INVALIDARG"));

   sink_reset();
   args_board(&args);
   args.pReserveRanges = NULL;
   args.NumReserveRanges = 3;
   CHECK(d3d12_device_create(hAdapter, &args) == E_INVALIDARG);
   CHECK(sink_contains("pArgs->pReserveRanges is NULL but "
                       "pArgs->NumReserveRanges=3, return E_INVALIDARG"));

   /* 每个失败都不增加存活设备数（上面的用例建拆已配平）。 */
   CHECK(d3d12_device_live_count() == 0);

   /* 0 条保留范围时指针为空是合法的。 */
   sink_reset();
   args_board(&args);
   args.pReserveRanges = NULL;
   args.NumReserveRanges = 0;
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(d3d12_device_live_count() == 1);
   destroy_device();
   CHECK(d3d12_device_live_count() == 0);
}

/* ---- 6. pfnDestroyDevice 的空句柄 ---- */

static void
case_destroy_null(void)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   sink_reset();
   d3d12_device_destroy(hDevice);
   CHECK(sink_contains("pfnDestroyDevice: invalid argument: hDevice is NULL"));
   CHECK(d3d12_device_live_count() == 0);
}

/* ---- 7. PanVK 一侧五个对象、预留与第六步内部绑定布局的建立与拆除次序 ---- */

/* 假后端记下的次序；n 为期望的步数。 */
static void
check_steps(const char *const *names, int n)
{
   int i;

   CHECK(d3d12_fake_backend_step_count() == n);
   for (i = 0; i < n; i++) {
      const char *step = d3d12_fake_backend_step(i);

      if (step == NULL || strcmp(step, names[i]) != 0) {
         fprintf(stderr, "FAIL step %d: got %s, want %s\n", i,
                 step ? step : "(none)", names[i]);
         fails++;
      }
   }
}

/* 第 i 条记录是不是 name。 */
static int
step_is(int i, const char *name)
{
   const char *step = d3d12_fake_backend_step(i);

   return step != NULL && strcmp(step, name) == 0;
}

/* 五类未释放计数都归零。 */
static int
live_objects_zero(void)
{
   struct d3d12_device_live_counts live;

   d3d12_device_live_objects(&dev_mem, &live);
   return live.allocations == 0 && live.contexts == 0 &&
          live.sync_objects == 0 && live.shaders == 0 &&
          live.pipeline_states == 0;
}

static void
case_panvk_chain(void)
{
   static const char *const create_steps[] = {
      "kmod:create", "instance:create", "physical:create", "logical:create",
      "reserve",     "reserve",     "zerovb:create", "layouts:create",
   };
   static const char *const destroy_steps[] = {
      "layouts:destroy", "logical:destroy", "physical:destroy",
      "instance:destroy", "kmod:destroy",
   };
   D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE ranges[2];
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter = make_adapter();
   uint64_t address;
   uint64_t size;

   cbs_init();
   memset(ranges, 0, sizeof(ranges));
   /* 两条范围都落在开发板实测的地址堆 [0x102000000, 0x200000000) 里，按 64 KiB
    * 向外取整后原值不变。 */
   ranges[0].StartAddress = 0x110000000ull;
   ranges[0].SizeInBytes = 0x2000;
   ranges[1].StartAddress = 0x120000000ull;
   ranges[1].SizeInBytes = 0x4000;
   args_board(&args);
   args.pReserveRanges = ranges;
   args.NumReserveRanges = 2;

   d3d12_fake_backend_reset();
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   /* 次序：kmod 设备 → 内部实例 → 内部物理设备 → 内部逻辑设备 → 两条地址预留
    * → 全零顶点缓冲 → 四套内部绑定布局。预留排在逻辑设备之后、任何内部分配之前，
    * 零顶点缓冲与绑定布局都排在它之后。 */
   check_steps(create_steps, (int)(sizeof(create_steps) / sizeof(create_steps[0])));
   /* kmod 设备交进物理设备之后不再由设备对象持有。 */
   CHECK(dev_mem.kmod_device == NULL);
   CHECK(dev_mem.instance != NULL);
   CHECK(dev_mem.physical_device != NULL);
   CHECK(dev_mem.logical_device != NULL);
   /* 两条范围按取整后的大小交给地址分配器。 */
   CHECK(d3d12_fake_backend_reserve_count() == 2);
   d3d12_fake_backend_reserve(0, &address, &size);
   CHECK(address == 0x110000000ull && size == 0x10000);
   d3d12_fake_backend_reserve(1, &address, &size);
   CHECK(address == 0x120000000ull && size == 0x10000);
   CHECK(sink_contains("pfnCreateDevice: reserve ranges: 2 requested, 2 after "
                       "merging, 2 reserved"));
   /* GPU 参数一行：GPU 号、变体号、计算核心掩码、L2 切片数与地址位数，取值是
    * 开发板实测值（gpu_id 0xa8670005、shader_present 0x50005、L2 4 切片、48 位）。 */
   CHECK(sink_contains("pfnCreateDevice: GPU id 0xa8670005 variant "
                       "0x00000000, compute core mask 0x0000000000050005, L2 4 "
                       "slice(s), 48-bit GPU addresses"));
   /* 三类的各一个对象随前四步建出；零顶点缓冲与第六步的布局不计入这三类，着色器与
    * 管线状态两类还没有建出对象。 */
   CHECK(!live_objects_zero());
   CHECK(d3d12_device_live_count() == 1);

   d3d12_fake_backend_reset();
   sink_reset();
   destroy_device();
   /* 拆除次序与建立相反：绑定布局最先，逻辑设备次之。 */
   check_steps(destroy_steps,
               (int)(sizeof(destroy_steps) / sizeof(destroy_steps[0])));
   CHECK(sink_contains("pfnDestroyDevice: device "));
   /* 各类对象由各自的逆操作释放，销毁行写出归零的条数。 */
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0, shaders=0, pipeline states=0"));
   CHECK(live_objects_zero());
   CHECK(d3d12_device_live_count() == 0);
}

/* ---- 7b. 建设备时预留范围先取整、裁剪、合并，再交给地址分配器 ---- */

/* 输入取两条重叠的一组与堆外的一组。 */
static void
case_reserve_merge(void)
{
   D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE ranges[2];
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter = make_adapter();
   uint64_t address;
   uint64_t size;

   cbs_init();

   /* A3：两条重叠的范围合并成一条 [0x110000000, 0x110030000)。 */
   memset(ranges, 0, sizeof(ranges));
   ranges[0].StartAddress = 0x110000000ull;
   ranges[0].SizeInBytes = 0x20000;
   ranges[1].StartAddress = 0x110010000ull;
   ranges[1].SizeInBytes = 0x20000;
   args_board(&args);
   args.pReserveRanges = ranges;
   args.NumReserveRanges = 2;

   d3d12_fake_backend_reset();
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.num_reserve_ranges == 2);
   CHECK(dev_mem.num_merged_reserve_ranges == 1);
   CHECK(dev_mem.merged_reserve_ranges != NULL);
   CHECK(dev_mem.merged_reserve_ranges[0].start == 0x110000000ull);
   CHECK(dev_mem.merged_reserve_ranges[0].end == 0x110030000ull);
   CHECK(d3d12_fake_backend_reserve_count() == 1);
   d3d12_fake_backend_reserve(0, &address, &size);
   CHECK(address == 0x110000000ull && size == 0x30000);
   CHECK(sink_contains("pfnCreateDevice: reserve ranges: 2 requested, 1 after "
                       "merging, 1 reserved"));
   CHECK(!sink_contains("reserve range(s) dropped"));
   destroy_device();
   CHECK(d3d12_device_live_count() == 0);

   /* A8：落在地址堆外的范围丢弃，一条也不交下去；丢弃的条数与第一条的原因
    * 各写一行。 */
   memset(ranges, 0, sizeof(ranges));
   ranges[0].StartAddress = 0x300000000ull;
   ranges[0].SizeInBytes = 0x10000;
   args_board(&args);
   args.pReserveRanges = ranges;
   args.NumReserveRanges = 1;

   d3d12_fake_backend_reset();
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.num_reserve_ranges == 1);
   CHECK(dev_mem.num_merged_reserve_ranges == 0);
   CHECK(d3d12_fake_backend_reserve_count() == 0);
   CHECK(sink_contains("pfnCreateDevice: 1 of 1 reserve range(s) dropped after "
                       "rounding and clipping to the GPU address heap "
                       "0x0000000102000000 + 0x00000000fe000000"));
   CHECK(sink_contains("pfnCreateDevice: reserve range[0] "
                       "StartAddress=0x0000000300000000 "
                       "SizeInBytes=0x0000000000010000 dropped: no part inside "
                       "the GPU address heap"));
   CHECK(sink_contains("pfnCreateDevice: reserve ranges: 1 requested, 0 after "
                       "merging, 0 reserved"));
   CHECK(!sink_contains("data-window mode"));
   destroy_device();
   CHECK(d3d12_device_live_count() == 0);

   /* 数据窗口径（后端的 address_stats 报 data_window_size 非 0，模块文档
    * memory/gpu-va/）：首窗外的范围按整个 64 位地址空间合并，原样交给
    * address_reserve，由 PanVK 按 4 GiB 窗切段、按地址开数据窗；前端不丢弃，
    * 写的是数据窗口径那一行。首窗里的一条与首窗外的两条（其中两条相邻合并）。 */
   {
      D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE three[3];

      memset(three, 0, sizeof(three));
      three[0].StartAddress = 0x300000000ull;
      three[0].SizeInBytes = 0x10000;
      three[1].StartAddress = 0x300010000ull;
      three[1].SizeInBytes = 0x20000;
      three[2].StartAddress = 0x110000000ull;
      three[2].SizeInBytes = 0x10000;
      args_board(&args);
      args.pReserveRanges = three;
      args.NumReserveRanges = 3;

      d3d12_fake_backend_reset();
      d3d12_fake_backend_set_data_windows(true);
      sink_reset();
      CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
      CHECK(dev_mem.num_reserve_ranges == 3);
      CHECK(dev_mem.num_merged_reserve_ranges == 2);
      CHECK(d3d12_fake_backend_reserve_count() == 2);
      d3d12_fake_backend_reserve(0, &address, &size);
      CHECK(address == 0x110000000ull && size == 0x10000);
      d3d12_fake_backend_reserve(1, &address, &size);
      CHECK(address == 0x300000000ull && size == 0x30000);
      CHECK(sink_contains("pfnCreateDevice: reserve ranges: 3 range(s) are "
                          "rounded, sorted and merged over the whole GPU "
                          "address space (data-window mode: the backend opens "
                          "data windows of 0x0000000100000000 bytes at given "
                          "addresses); the first-window GPU address heap is "
                          "0x0000000102000000 + 0x00000000fe000000"));
      CHECK(!sink_contains("reserve range(s) dropped"));
      CHECK(!sink_contains("no part inside the GPU address heap"));
      CHECK(sink_contains("pfnCreateDevice: reserve ranges: 3 requested, 2 "
                          "after merging, 2 reserved"));
      destroy_device();
      CHECK(d3d12_device_live_count() == 0);
      d3d12_fake_backend_set_data_windows(false);
   }
}

/* ---- 7c. 有一条预留不成时建设备失败 ---- */

/* 换表的地址预留一项：记下交下来的范围（照假后端的记录），然后回假——模拟这段
 * 地址在主地址堆里已经被分出去。 */
static struct d3d12_device_backend refuse_backend;

static bool
reserve_refused(struct d3d12_device *dev, uint64_t address, uint64_t size)
{
   (void)d3d12_fake_backend_table()->address_reserve(dev, address, size);
   return false;
}

/* 预留占不住时建设备失败并返回 E_INVALIDARG：失败行把预留算作第 5 步（共 7 步），
 * 已建成的四步按相反次序拆掉，零顶点缓冲与布局那两步没有建；范围本身的行写出起点
 * 与大小，汇总行写出失败的条数；保留地址范围的副本与合并后的数组由失败路径释放。 */
static void
case_reserve_failure(void)
{
   static const char *const destroy_steps[] = {
      "layouts:destroy", "logical:destroy", "physical:destroy",
      "instance:destroy", "kmod:destroy",
   };
   D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE ranges[1];
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter = make_adapter();
   uint64_t address;
   uint64_t size;
   int i;

   cbs_init();

   refuse_backend = *d3d12_fake_backend_table();
   refuse_backend.address_reserve = reserve_refused;

   memset(ranges, 0, sizeof(ranges));
   ranges[0].StartAddress = 0x110000000ull;
   ranges[0].SizeInBytes = 0x2000;
   args_board(&args);
   args.pReserveRanges = ranges;
   args.NumReserveRanges = 1;

   d3d12_fake_backend_install();
   d3d12_device_set_backend_for_test(&refuse_backend);
   d3d12_fake_backend_reset();
   sink_reset();

   CHECK(d3d12_device_create(hAdapter, &args) == E_INVALIDARG);
   /* 记录：四步建成、那一条范围交下去，随后五条逆操作按相反次序（零顶点缓冲在
    * 预留之后那一步，没走到；布局也没有建——两条逆操作在对象不存在时什么也不做，
    * 零顶点缓冲的逆操作就在逻辑设备那一条里，记录照记）。 */
   CHECK(d3d12_fake_backend_step_count() == 4 + 1 + 5);
   for (i = 0; i < 5; i++)
      CHECK(step_is(4 + 1 + i, destroy_steps[i]));
   CHECK(d3d12_fake_backend_reserve_count() == 1);
   d3d12_fake_backend_reserve(0, &address, &size);
   CHECK(address == 0x110000000ull && size == 0x10000);
   /* 范围没占住：一行写这一段，汇总行写出失败的条数与返回码。 */
   CHECK(sink_contains("the backend could not reserve "
                       "StartAddress=0x0000000110000000 "
                       "SizeInBytes=0x0000000000010000"));
   CHECK(sink_contains("the runtime asked this range to be kept free for a "
                       "replay tool, return E_INVALIDARG (0x80070057)"));
   CHECK(sink_contains("pfnCreateDevice: reserve ranges: 1 requested, 1 after "
                       "merging, 0 reserved, 1 failed, return E_INVALIDARG "
                       "(0x80070057)"));
   /* 失败行把预留算作第 5 步，已建成的四步列在后面。 */
   CHECK(sink_contains("pfnCreateDevice: step 5 of 7 (reserved GPU address "
                       "ranges) failed (HRESULT 0x80070057)"));
   CHECK(sink_contains("tearing down the 4 built step(s) in reverse order: "
                       "kmod device, internal PanVK instance, internal "
                       "physical device, internal logical device"));
   /* 设备没建成：对象清空，两个数组已释放，存活设备数不变，不写建成行。 */
   CHECK(dev_mem.kmod_device == NULL && dev_mem.instance == NULL &&
         dev_mem.physical_device == NULL && dev_mem.logical_device == NULL);
   CHECK(dev_mem.reserve_ranges == NULL && dev_mem.num_reserve_ranges == 0);
   CHECK(dev_mem.merged_reserve_ranges == NULL &&
         dev_mem.num_merged_reserve_ranges == 0);
   CHECK(!sink_contains("pfnCreateDevice: device "));
   CHECK(d3d12_device_live_count() == 0);

   d3d12_fake_backend_install();
}

/* ---- 7d. 预留窗口盖住全零顶点缓冲本来会取到的地址时建设备仍然成功 ---- */

/* 假后端的地址分配器把已被全零顶点缓冲占住的窗口算作不空闲（见
 * d3d12_fake_backend.c 的 fake_address_reserve）：先把 64 字节的零顶点缓冲分在
 * 0x110000000，再要求预留盖住这一段的窗口就会回假。运行时这次正好要求留空
 * [0x110000000, 0x110010000)，因此只有"预留在前、零顶点缓冲在后"才建得成：
 * 预留先占住窗口，零顶点缓冲另取一块。
 *
 * 反过来的次序（零顶点缓冲在内部逻辑设备那一步就分配）会让预留回假、建设备失败
 * 并返回 E_INVALIDARG——本用例的第一条 CHECK 就会失败。 */
static void
case_zero_vb_after_reserve(void)
{
   static const char *const create_steps[] = {
      "kmod:create", "instance:create", "physical:create", "logical:create",
      "reserve",     "zerovb:create", "layouts:create",
   };
   D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE ranges[1];
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter = make_adapter();
   uint64_t address = 0;
   uint64_t size = 0;
   uint64_t zero_vb;

   cbs_init();
   memset(ranges, 0, sizeof(ranges));
   ranges[0].StartAddress = 0x110000000ull;
   ranges[0].SizeInBytes = 0x2000;
   args_board(&args);
   args.pReserveRanges = ranges;
   args.NumReserveRanges = 1;

   d3d12_fake_backend_install();
   d3d12_fake_backend_reset();
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   /* 次序：预留那一条记录在零顶点缓冲之前。 */
   check_steps(create_steps,
               (int)(sizeof(create_steps) / sizeof(create_steps[0])));
   CHECK(d3d12_fake_backend_reserve_count() == 1);
   d3d12_fake_backend_reserve(0, &address, &size);
   CHECK(address == 0x110000000ull && size == 0x10000);
   CHECK(sink_contains("pfnCreateDevice: reserve ranges: 1 requested, 1 after "
                       "merging, 1 reserved"));
   /* 零顶点缓冲取到的地址不在要求留空的窗口里，缓冲交进了设备对象。 */
   zero_vb = d3d12_fake_backend_zero_vertex_buffer_address();
   CHECK(zero_vb != 0);
   CHECK(zero_vb < address || zero_vb >= address + size);
   CHECK(dev_mem.zero_vertex_buffer == d3d12_fake_backend_zero_vertex_buffer());
   destroy_device();
   CHECK(d3d12_device_live_count() == 0);
}

/* ---- 8. 没有后端表时建设备返回失败 ---- */

static void
case_no_backend(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter = make_adapter();

   cbs_init();
   args_board(&args);
   d3d12_device_set_backend_for_test(NULL);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == E_FAIL);
   CHECK(sink_contains("pfnCreateDevice: this build has no PanVK device "
                       "backend"));
   CHECK(d3d12_device_live_count() == 0);
   /* 失败之后装回假后端，后面的用例仍然建拆。 */
   d3d12_fake_backend_install();
}

/* ---- 9. 后端六步各注入一次失败 ---- */

/* 步表的七项是后端六步加预留地址范围那一步（排在内部逻辑设备与零顶点缓冲之间）：
 * 前四条用例注入的失败都排在预留之前，零顶点缓冲与绑定布局那两条在预留之后。 */

/* 已建成的步名连成的列表，与 pfnCreateDevice 失败行里的那一段一致。 */
static const char *const built_names[] = {
   "none",
   "kmod device",
   "kmod device, internal PanVK instance",
   "kmod device, internal PanVK instance, internal physical device",
   "kmod device, internal PanVK instance, internal physical device, internal "
   "logical device",
   "kmod device, internal PanVK instance, internal physical device, internal "
   "logical device, reserved GPU address ranges",
   "kmod device, internal PanVK instance, internal physical device, internal "
   "logical device, reserved GPU address ranges, internal zero vertex buffer",
};

static void
case_step_failure(void)
{
   static const struct {
      int step;             /* 假后端的步下标，失败注入按它选步 */
      int before;           /* 失败那一步之前已记下的调用条数 */
      int built;            /* 失败之前已建成的步数，built_names 的下标 */
      int reserves;         /* 其中已交给地址分配器的保留范围条数 */
      const char *create;   /* 失败那一步的记录名 */
      HRESULT hr;
      const char *line;     /* 失败行里的步号、步名与返回码 */
   } cases[] = {
      { D3D12_FAKE_STEP_KMOD_DEVICE, 0, 0, 0, "kmod:create", E_OUTOFMEMORY,
        "step 1 of 7 (kmod device) failed (HRESULT 0x8007000e)" },
      { D3D12_FAKE_STEP_INSTANCE, 1, 1, 0, "instance:create", E_FAIL,
        "step 2 of 7 (internal PanVK instance) failed (HRESULT 0x80004005)" },
      { D3D12_FAKE_STEP_PHYSICAL_DEVICE, 2, 2, 0, "physical:create",
        E_INVALIDARG,
        "step 3 of 7 (internal physical device) failed (HRESULT 0x80070057)" },
      { D3D12_FAKE_STEP_LOGICAL_DEVICE, 3, 3, 0, "logical:create",
        DXGI_ERROR_DEVICE_REMOVED,
        "step 4 of 7 (internal logical device) failed (HRESULT 0x887a0005)" },
      { D3D12_FAKE_STEP_ZERO_VERTEX_BUFFER, 6, 5, 2, "zerovb:create",
        E_OUTOFMEMORY,
        "step 6 of 7 (internal zero vertex buffer) failed (HRESULT "
        "0x8007000e)" },
      { D3D12_FAKE_STEP_BINDING_LAYOUTS, 7, 6, 2, "layouts:create", E_FAIL,
        "step 7 of 7 (internal binding layouts) failed (HRESULT 0x80004005)" },
   };
   /* 一条建成的路上记下的调用，顺序与步表一致（预留那一步是两条记录）。 */
   static const char *const chain_records[] = {
      "kmod:create", "instance:create", "physical:create", "logical:create",
      "reserve",     "reserve",        "zerovb:create",
   };
   static const char *const destroy_steps[] = {
      "layouts:destroy", "logical:destroy", "physical:destroy",
      "instance:destroy", "kmod:destroy",
   };
   D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE ranges[2];
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter = make_adapter();
   int c;
   int i;
   int n;
   int reserves;

   cbs_init();
   memset(ranges, 0, sizeof(ranges));
   /* 两条范围都落在假后端的地址堆 [0x102000000, 0x200000000) 里：零顶点缓冲与
    * 绑定布局那一条失败时预留那一步已经走过（两条各交一次），其余各条排在预留
    * 之前。 */
   ranges[0].StartAddress = 0x110000000ull;
   ranges[0].SizeInBytes = 0x2000;
   ranges[1].StartAddress = 0x120000000ull;
   ranges[1].SizeInBytes = 0x4000;

   for (c = 0; c < (int)(sizeof(cases) / sizeof(cases[0])); c++) {
      d3d12_fake_backend_reset();
      d3d12_fake_backend_fail_step(cases[c].step, cases[c].hr);
      args_board(&args);
      args.pReserveRanges = ranges;
      args.NumReserveRanges = 2;
      sink_reset();

      CHECK(d3d12_device_create(hAdapter, &args) == cases[c].hr);

      /* 记录：前面各步建成，失败那一步也记一条，随后五条拆除按相反次序。预留那
       * 一步排在零顶点缓冲与绑定布局之前，因此失败在这两步时两条地址范围已经交了
       * 下去。 */
      n = cases[c].before;
      reserves = cases[c].reserves;
      CHECK(d3d12_fake_backend_step_count() == n + 1 + 5);
      for (i = 0; i < n; i++)
         CHECK(step_is(i, chain_records[i]));
      CHECK(step_is(n, cases[c].create));
      for (i = 0; i < 5; i++)
         CHECK(step_is(n + 1 + i, destroy_steps[i]));

      /* 失败行写出步号、步名、返回码与已建成的部分。 */
      CHECK(sink_contains(cases[c].line));
      CHECK(sink_contains(built_names[cases[c].built]));
      /* 建成的对象全部清空，五类未释放计数归零，存活设备数不变。 */
      CHECK(dev_mem.kmod_device == NULL && dev_mem.instance == NULL &&
            dev_mem.physical_device == NULL && dev_mem.logical_device == NULL);
      CHECK(dev_mem.xport_ctx == NULL);
      CHECK(live_objects_zero());
      CHECK(d3d12_device_live_count() == 0);
      /* 预留那一步要么没走到（一条也没交下去），要么已交给分配器；两种情形下
       * 保留地址范围的副本与合并后的数组都已释放。 */
      CHECK(d3d12_fake_backend_reserve_count() == reserves);
      CHECK(dev_mem.reserve_ranges == NULL && dev_mem.num_reserve_ranges == 0);
      CHECK(dev_mem.merged_reserve_ranges == NULL &&
            dev_mem.num_merged_reserve_ranges == 0);
   }

   d3d12_fake_backend_fail_step(-1, S_OK);
}

/* ---- 10. 销毁行写出五类未释放计数 ---- */

static void
case_unreleased_counts(void)
{
   struct d3d12_device_live_counts live;
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter = make_adapter();

   cbs_init();
   d3d12_fake_backend_reset();
   args_board(&args);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   /* 假后端给前四步各记一类对象：上下文、同步对象、分配各一个；第六步的布局不在
    * 这五类里，着色器与管线状态还没有建出对象。 */
   d3d12_device_live_objects(&dev_mem, &live);
   CHECK(live.allocations == 1 && live.contexts == 1 && live.sync_objects == 1);
   CHECK(live.shaders == 0 && live.pipeline_states == 0);

   /* 有对象没被释放：销毁行写出残留的两个分配、一个着色器与三个管线状态。 */
   d3d12_device_live_add(&dev_mem, D3D12_DEVICE_LIVE_ALLOCATION, 2);
   d3d12_device_live_add(&dev_mem, D3D12_DEVICE_LIVE_SHADER, 1);
   d3d12_device_live_add(&dev_mem, D3D12_DEVICE_LIVE_PIPELINE_STATE, 3);
   sink_reset();
   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=2, contexts=0, "
                       "sync objects=0, shaders=1, pipeline states=3"));
   CHECK(d3d12_device_live_count() == 0);

   /* 正常路径：五项归零。 */
   d3d12_fake_backend_reset();
   args_board(&args);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   sink_reset();
   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0, shaders=0, pipeline states=0"));
}

/* ---- 11. 架构函数表按内核报的 GPU 号选 ---- */

/* 后端交出的 GPU 号由用例设定；其余字段取开发板实测值（同假后端）。 */
static uint32_t chosen_gpu_id;
static bool chosen_gpu_info_ok;

static bool
chosen_gpu_info(struct d3d12_device *dev, struct d3d12_device_gpu_info *info)
{
   (void)dev;
   if (!chosen_gpu_info_ok || info == NULL)
      return false;
   memset(info, 0, sizeof(*info));
   info->gpu_id = chosen_gpu_id;
   info->core_mask = 0x50005;
   info->l2_slices = 4;
   info->address_bits = 48;
   return true;
}

/* 选表在六步建成之后：开发板实测的 0xa8670005 选到 v10 的表；v12 的 G720
 * （0xcc800000）与 v13 的 G725（0xdd800000）各选到自己的表；JM 的 G52 r1
 * （0x74020000，架构 7）、Midgard 的 0x07500000（架构 5）与 0 选不到表，建设备
 * 返回 E_FAIL，失败行写出 GPU 号与架构号，六步按相反次序拆掉，存活设备数不变；
 * 后端交不出 GPU 参数时同样返回 E_FAIL。GPU 号取自 panfrost 的型号表（mesa 的
 * src/panfrost/model/pan_model.c）。 */
static void
case_arch_from_kernel_gpu_id(void)
{
   static const struct {
      uint32_t gpu_id;
      unsigned arch;
      const char *line; /* 失败行；NULL 表示选到表 */
   } cases[] = {
      { 0xa8670005u, D3D12_ARCH_V10, NULL },
      { 0xcc800000u, D3D12_ARCH_V12, NULL },
      { 0xdd800000u, D3D12_ARCH_V13, NULL },
      { 0x74020000u, 7,
        "pfnCreateDevice: gpu_id=0x74020000 is arch 7, this driver only "
        "builds function tables for the CSF architectures 10, 12 and 13, "
        "return E_FAIL (0x80004005)" },
      { 0x07500000u, 5, "pfnCreateDevice: gpu_id=0x07500000 is arch 5" },
      { 0x00000000u, 0, "pfnCreateDevice: gpu_id=0x00000000 is arch 0" },
   };
   static const char *const destroy_steps[] = {
      "layouts:destroy", "logical:destroy", "physical:destroy",
      "instance:destroy", "kmod:destroy",
   };
   static struct d3d12_device_backend backend;
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter = make_adapter();
   char line[96];
   size_t c;
   int i;

   backend = *d3d12_fake_backend_table();
   backend.gpu_info = chosen_gpu_info;
   cbs_init();

   for (c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
      d3d12_fake_backend_install();
      d3d12_device_set_backend_for_test(&backend);
      chosen_gpu_id = cases[c].gpu_id;
      chosen_gpu_info_ok = true;
      args_board(&args);
      sink_reset();
      if (cases[c].line == NULL) {
         CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
         CHECK(dev_mem.arch_funcs == d3d12_arch_get(cases[c].arch));
         CHECK(dev_mem.arch_funcs != NULL &&
               dev_mem.arch_funcs->arch == cases[c].arch);
         snprintf(line, sizeof(line), "pfnCreateDevice: gpu_id=0x%08x is "
                  "arch %u (", (unsigned)cases[c].gpu_id, cases[c].arch);
         CHECK(sink_contains(line));
         CHECK(sink_contains("per-arch function table selected"));
         CHECK(d3d12_device_live_count() == 1);
         destroy_device();
      } else {
         CHECK(d3d12_device_create(hAdapter, &args) == E_FAIL);
         CHECK(dev_mem.arch_funcs == NULL);
         CHECK(sink_contains(cases[c].line));
         /* 六步建成后才选表：记录是六条建立加五条拆除。 */
         CHECK(d3d12_fake_backend_step_count() == 11);
         for (i = 0; i < 5; i++)
            CHECK(step_is(6 + i, destroy_steps[i]));
         CHECK(dev_mem.logical_device == NULL &&
               dev_mem.physical_device == NULL && dev_mem.instance == NULL);
         CHECK(!sink_contains("pfnCreateDevice: device "));
      }
      CHECK(d3d12_device_live_count() == 0);
   }

   /* 后端交不出 GPU 参数：选不了表，建设备失败并写出原因。 */
   d3d12_fake_backend_install();
   d3d12_device_set_backend_for_test(&backend);
   chosen_gpu_info_ok = false;
   args_board(&args);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == E_FAIL);
   CHECK(sink_contains("did not report the GPU parameters"));
   CHECK(sink_contains("the per-arch function table cannot be selected"));
   CHECK(d3d12_fake_backend_step_count() == 11);
   CHECK(d3d12_device_live_count() == 0);

   d3d12_fake_backend_install();
}

/* ---- 12. 建设备时判定着色器模型 ---- */

/* 假后端的缺省着色器能力判到 6.9（长向量为真、上限 1024 个分量，没有不满足的
 * 条件）；把 long_vector 置假之后停在 6.8，条件名 longVector，与适配器回答的 6.9
 * 不同、写一行原因；把 compute_derivative_group_linear 置假之后停在 6.5，同样写一行
 * 原因；把 shader_int16 置假之后设备上的判定停在 5.1；能力一项回假时设备照建、按
 * 6.0 处理。能力结构经 d3d12_device_shader_caps 读回。 */
static void
case_shader_model(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter = make_adapter();
   struct d3d12_shader_caps caps;
   const struct d3d12_shader_caps *stored;

   cbs_init();

   /* 缺省值：判到 6.9、没有条件名（PanVK 报告长向量）；与适配器的回答相同，不写
    * "与适配器回答不同"的原因行。 */
   d3d12_fake_backend_reset();
   args_board(&args);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.shader_model ==
         (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118);
   CHECK(dev_mem.shader_model_capped_by == NULL);
   CHECK(sink_contains("shader model 6.9 (no condition unmet)"));
   CHECK(!sink_contains("the adapter answered"));
   /* 能力结构存下来，供翻译选项取。 */
   stored = d3d12_device_shader_caps(&dev_mem);
   CHECK(stored != NULL && stored->shader_int16 && stored->shader_float16 &&
         stored->storage_buffer_16bit_access &&
         stored->shader_integer_dot_product &&
         stored->compute_derivative_group_linear &&
         stored->compute_derivative_group_quads && stored->shader_quad_control &&
         stored->shader_maximal_reconvergence &&
         stored->shader_storage_image_multisample &&
         stored->shader_draw_parameters && stored->maintenance8 &&
         stored->storage_image_sample_counts ==
            stored->sampled_image_color_sample_counts &&
         stored->min_subgroup_size == 16 && stored->max_subgroup_size == 16);
   CHECK(stored != NULL && stored->long_vector &&
         stored->max_vector_components == 1024);
   CHECK(d3d12_device_shader_caps(NULL) == NULL);
   destroy_device();
   CHECK(d3d12_device_live_count() == 0);

   /* long_vector 置假、分量上限 4（物理设备不报告 VK_EXT_shader_long_vector 时内部
    * 设备的取值）：设备上的判定停在 6.8，条件名 longVector；与适配器回答的 6.9
    * 不同，写一行原因，设备照建。 */
   caps = d3d12_fake_backend_default_shader_caps();
   caps.long_vector = false;
   caps.max_vector_components = 4;
   d3d12_fake_backend_set_shader_caps(&caps);
   args_board(&args);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.shader_model == D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108);
   CHECK(dev_mem.shader_model_capped_by != NULL &&
         strcmp(dev_mem.shader_model_capped_by, "longVector") == 0);
   CHECK(sink_contains("shader model 6.8 (capped by longVector)"));
   CHECK(sink_contains("the shader model on the device is 6.8, the adapter "
                       "answered 6.9"));
   destroy_device();
   d3d12_fake_backend_set_shader_caps(NULL);
   CHECK(d3d12_device_live_count() == 0);

   /* compute_derivative_group_linear 置假：设备上的判定停在 6.5，条件名
    * computeDerivativeGroupLinear；与适配器回答的 6.9 不同，写一行原因，设备照建。 */
   caps = d3d12_fake_backend_default_shader_caps();
   caps.compute_derivative_group_linear = false;
   d3d12_fake_backend_set_shader_caps(&caps);
   args_board(&args);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.shader_model == D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071);
   CHECK(dev_mem.shader_model_capped_by != NULL &&
         strcmp(dev_mem.shader_model_capped_by,
                "computeDerivativeGroupLinear") == 0);
   CHECK(sink_contains("shader model 6.5 (capped by "
                       "computeDerivativeGroupLinear)"));
   CHECK(sink_contains("the shader model on the device is 6.5, the adapter "
                       "answered 6.9"));
   destroy_device();
   d3d12_fake_backend_set_shader_caps(NULL);
   CHECK(d3d12_device_live_count() == 0);

   /* shader_int16 置假：设备上的判定停在 5.1，条件名 shaderInt16；与适配器回答的
    * 6.9 不同，写一行原因，设备照建。 */
   caps = d3d12_fake_backend_default_shader_caps();
   caps.shader_int16 = false;
   d3d12_fake_backend_set_shader_caps(&caps);
   args_board(&args);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.shader_model == D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011);
   CHECK(dev_mem.shader_model_capped_by != NULL &&
         strcmp(dev_mem.shader_model_capped_by, "shaderInt16") == 0);
   CHECK(sink_contains("shader model 5.1 (capped by shaderInt16)"));
   CHECK(sink_contains("the shader model on the device is 5.1, the adapter "
                       "answered 6.9"));
   destroy_device();
   d3d12_fake_backend_set_shader_caps(NULL);

   /* 能力一项回假：设备照建，按 6.0 处理并写一行原因，能力结构全为假。 */
   d3d12_fake_backend_fail_shader_caps(true);
   args_board(&args);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(dev_mem.shader_model == D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011);
   CHECK(dev_mem.shader_model_capped_by == NULL);
   CHECK(sink_contains("did not report the shader capabilities"));
   stored = d3d12_device_shader_caps(&dev_mem);
   CHECK(stored != NULL && !stored->shader_int16 &&
         stored->min_subgroup_size == 0);
   destroy_device();
   d3d12_fake_backend_fail_shader_caps(false);
   CHECK(d3d12_device_live_count() == 0);

   /* 适配器没有硬件事实（hw.valid 为 0，旧内核驱动或设备尚未启动时的取值，其余
    * 两项为 0）：适配器按 6.0 回答，设备上的判定仍是 6.9，写一行"与适配器回答
    * 不同"的原因，写出 hw.valid=0；设备照建，保留自己的判定。 */
   {
      struct d3d12_caps_adapter_hw no_hw;

      memset(&no_hw, 0, sizeof(no_hw));
      d3d12_fake_backend_set_adapter_hw(&no_hw);
      args_board(&args);
      sink_reset();
      CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
      CHECK(dev_mem.shader_model ==
            (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118);
      CHECK(sink_count("the shader model on the device is 6.9, the adapter "
                       "answered 6.0") == 1);
      CHECK(sink_contains("hw.valid=0"));
      destroy_device();
      d3d12_fake_backend_set_adapter_hw(NULL);
      CHECK(d3d12_device_live_count() == 0);
   }
}

/* ---- 13. 视口号与层号输出能力的核对 ---- */

static void
case_vp_rt_index(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter = make_adapter();
   struct d3d12_gfx_caps caps;
   struct d3d12_caps_adapter_hw no_hw;
   struct d3d12_caps_adapter_hw hw12;

   cbs_init();
   d3d12_caps_set_test_gs_switch(1);

   /* 缺省：适配器的硬件事实是架构 10，设备的 shader_output_viewport_index 与
    * shader_output_layer 都为真，开关打开；两侧相同，不写这一位的原因行。 */
   d3d12_fake_backend_reset();
   args_board(&args);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(!sink_contains("the device reports shaderOutputViewportIndex"));
   /* 视图实例化：设备的多视图三项都为真、适配器回答 1，不写原因行。 */
   CHECK(!sink_contains("the device reports multiview="));
   destroy_device();
   CHECK(d3d12_device_live_count() == 0);

   /* 设备的 shader_output_layer 置假：设备一侧为假、适配器回答 TRUE，写一行；
    * 设备照建。 */
   caps = d3d12_fake_backend_default_gfx_caps();
   caps.shader_output_layer = false;
   d3d12_fake_backend_set_gfx_caps(&caps);
   args_board(&args);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(sink_contains("pfnCreateDevice: the device reports "
                       "shaderOutputViewportIndex=1 shaderOutputLayer=0"));
   CHECK(sink_contains("SupportedWithoutGSEmulation=TRUE"));
   destroy_device();
   d3d12_fake_backend_set_gfx_caps(NULL);
   CHECK(d3d12_device_live_count() == 0);

   /* 开关关闭：设备两项为真、适配器回答 FALSE，原因行写出 RK_VK_GS=0；设备
    * 照建。视图实例化也按开关回答 0，与设备三项为真不符，写一行。 */
   d3d12_caps_set_test_gs_switch(0);
   args_board(&args);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(sink_contains("shaderOutputLayer=1"));
   CHECK(sink_contains("SupportedWithoutGSEmulation=FALSE"));
   CHECK(sink_contains("RK_VK_GS=0"));
   CHECK(sink_contains("the device reports multiview=1 "
                       "shaderOutputViewportIndex=1 multiViewport=1"));
   CHECK(sink_contains("the adapter answered ViewInstancingTier=0"));
   destroy_device();
   d3d12_caps_set_test_gs_switch(1);
   CHECK(d3d12_device_live_count() == 0);

   /* 设备的 multiview 置假：适配器回答 1，写一行原因，写出三项与适配器的
    * 回答；设备照建。 */
   caps = d3d12_fake_backend_default_gfx_caps();
   caps.multiview = false;
   d3d12_fake_backend_set_gfx_caps(&caps);
   args_board(&args);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(sink_contains("the device reports multiview=0 "
                       "shaderOutputViewportIndex=1 multiViewport=1"));
   CHECK(sink_contains("the adapter answered ViewInstancingTier=1"));
   destroy_device();
   d3d12_fake_backend_set_gfx_caps(NULL);
   CHECK(d3d12_device_live_count() == 0);

   /* 适配器是架构 12：视图实例化回答 0，与设备三项为真不符，原因行写出
    * arch 12。 */
   memset(&hw12, 0, sizeof(hw12));
   hw12.valid = 1;
   hw12.gpu_id = 0xcc800000u;
   d3d12_fake_backend_set_adapter_hw(&hw12);
   args_board(&args);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(sink_contains("the adapter answered ViewInstancingTier=0"));
   CHECK(sink_contains("arch 12"));
   destroy_device();
   d3d12_fake_backend_set_adapter_hw(NULL);
   CHECK(d3d12_device_live_count() == 0);

   /* 适配器没有硬件事实：适配器回答 FALSE，设备两项为真，写一行 =FALSE 与
    * hw.valid=0；着色器模型的"与适配器回答不同"一行照旧出现。 */
   memset(&no_hw, 0, sizeof(no_hw));
   d3d12_fake_backend_set_adapter_hw(&no_hw);
   args_board(&args);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(sink_contains("SupportedWithoutGSEmulation=FALSE"));
   CHECK(sink_contains("hw.valid=0"));
   CHECK(sink_count("the shader model on the device is 6.9, the adapter "
                    "answered 6.0") == 1);
   destroy_device();
   d3d12_fake_backend_set_adapter_hw(NULL);
   d3d12_caps_set_test_gs_switch(-1);
   CHECK(d3d12_device_live_count() == 0);
}

/* ---- 13b. 建设备后核对逐项判定的几项能力 ---- */

/* 适配器一侧按架构号回答（逻辑运算与两段为真、16 个视口、强制采样数路径可用），
 * 设备一侧取后端表的 gfx_caps 与强制采样数入口。开关与几何着色器开关都走单测
 * 钩子固定（未设等级与只计算开关、几何着色器打开；main 也为整个文件固定这两项，
 * 结束时恢复），否则建设备后的核对会读开发机上的 RK_D3D12_LEVEL、
 * RK_D3D12_COMPUTE_ONLY 与 RK_VK_GS：
 * - 缺省的一组两侧一致，不写原因行。
 * - 设备的 logic_op 置假：写一行，字段、两侧取值与运行时已经采用的等级按原文核对；
 *   设备照建。
 * - 视口数只要求不少于 16：设备报 32 不写行，报 8 写一行。
 * - 同一进程再建一台同样的设备：同一项只写一次。 */
static void
case_fl_caps_check(void)
{
   static const struct d3d12_caps_switches unset = {
      NULL, NULL, NULL, NULL, NULL, NULL
   };
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter = make_adapter();
   struct d3d12_gfx_caps caps;

   cbs_init();
   d3d12_caps_set_test_switches(&unset);
   d3d12_caps_set_test_gs_switch(1);

   d3d12_fake_backend_reset();
   args_board(&args);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(!sink_contains("device caps differ from the adapter verdict"));
   destroy_device();
   CHECK(d3d12_device_live_count() == 0);

   caps = d3d12_fake_backend_default_gfx_caps();
   caps.logic_op = false;
   d3d12_fake_backend_set_gfx_caps(&caps);
   args_board(&args);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(sink_count("fl check: device caps differ from the adapter verdict: "
                    "logic_op adapter=1 device=0; the runtime already uses "
                    "level 11_0") == 1);
   /* 其余四项两侧一致，不写行。 */
   CHECK(!sink_contains("geometry_shader adapter="));
   CHECK(!sink_contains("tessellation_shader adapter="));
   CHECK(!sink_contains("max_viewports adapter="));
   CHECK(!sink_contains("cmd_set_forced_sample_count adapter="));
   destroy_device();

   /* 同一进程再建一台：同一项的原因行只有第一次写。 */
   args_board(&args);
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(sink_count("device caps differ from the adapter verdict") == 1);
   destroy_device();

   /* 视口数报 32：不少于要求的 16，不写行。 */
   caps = d3d12_fake_backend_default_gfx_caps();
   caps.max_viewports = 32u;
   d3d12_fake_backend_set_gfx_caps(&caps);
   args_board(&args);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(!sink_contains("max_viewports adapter="));
   destroy_device();

   /* 视口数报 8：少于要求的 16，写一行，两侧取值按原文核对。 */
   caps = d3d12_fake_backend_default_gfx_caps();
   caps.max_viewports = 8u;
   d3d12_fake_backend_set_gfx_caps(&caps);
   args_board(&args);
   sink_reset();
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
   CHECK(sink_count("fl check: device caps differ from the adapter verdict: "
                    "max_viewports adapter=16 device=8; the runtime already "
                    "uses level 11_0") == 1);
   destroy_device();

   d3d12_fake_backend_set_gfx_caps(NULL);
   CHECK(d3d12_device_live_count() == 0);
}

/* ---- 14. 设备的"已移除"状态 ---- */

/* 在这块私有内存上建一台设备（假后端）。无法创建时记一次失败。 */
static void
removed_create_device(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter = make_adapter();

   args_board(&args);
   if (d3d12_device_create(hAdapter, &args) != S_OK) {
      fprintf(stderr, "FAIL: cannot create the test device\n");
      fails++;
   }
}

/* 一个线程置位 1000 次，记下回真的次数。 */
struct removed_thread_arg {
   struct d3d12_device *dev;
   const char *where;
   HRESULT hr;
   int marked;
};

static DWORD WINAPI
removed_thread(void *param)
{
   struct removed_thread_arg *arg = param;
   uint32_t i;

   for (i = 0; i < 1000; i++) {
      if (d3d12_device_mark_removed(arg->dev, arg->where, arg->hr))
         arg->marked++;
   }
   return 0;
}

static void
case_removed_state(void)
{
   struct removed_thread_arg a1 = { NULL, NULL, S_OK, 0 };
   struct removed_thread_arg a2 = { NULL, NULL, S_OK, 0 };
   const char *summary;
   const char *closing;
   HANDLE t1;
   HANDLE t2;

   cbs_init();
   d3d12_fake_backend_reset();
   sink_reset();

   /* 1、2：新设备没有移除；置位回真，写一行第一次置位的地方与返回码。 */
   removed_create_device();
   CHECK(!d3d12_device_is_removed(&dev_mem));
   CHECK(d3d12_device_mark_removed(&dev_mem, "test-a",
                                   DXGI_ERROR_DEVICE_REMOVED));
   CHECK(d3d12_device_is_removed(&dev_mem));
   CHECK(dev_mem.removed_where != NULL &&
         strcmp(dev_mem.removed_where, "test-a") == 0);
   CHECK(dev_mem.removed_hr == DXGI_ERROR_DEVICE_REMOVED);
   CHECK(sink_contains("removed: first seen at test-a, HRESULT 0x887a0005 "
                       "(DXGI_ERROR_DEVICE_REMOVED); later submissions are "
                       "dropped and reported at most once"));

   /* 3：第二次置位回假、不写行，记录仍是第一次的。 */
   CHECK(!d3d12_device_mark_removed(&dev_mem, "test-b",
                                    D3DDDIERR_DEVICEREMOVED));
   CHECK(dev_mem.removed_where != NULL &&
         strcmp(dev_mem.removed_where, "test-a") == 0);
   CHECK(sink_count("removed: first seen at") == 1);

   /* 4：认领报码三次回真、假、假；没再报出的次数为 2。 */
   CHECK(d3d12_device_claim_removed_report(&dev_mem));
   CHECK(!d3d12_device_claim_removed_report(&dev_mem));
   CHECK(!d3d12_device_claim_removed_report(&dev_mem));
   CHECK(dev_mem.removed_suppressed == 2);

   /* 5：拆已移除的设备写汇总行，位置在关闭行之前。 */
   destroy_device();
   CHECK(sink_contains("pfnDestroyDevice: device "));
   CHECK(sink_contains("was removed (first at test-a, HRESULT 0x887a0005): "
                       "0 batch(es) dropped, 2 error report(s) suppressed"));
   summary = strstr(sink_buf, "was removed (first at test-a");
   closing = strstr(sink_buf, "destroyed, live=");
   CHECK(summary != NULL && closing != NULL && summary < closing);

   /* 6：同一块私有内存上再建一台：标志从 0 开始，它自己的置位行是第二行。 */
   removed_create_device();
   CHECK(!d3d12_device_is_removed(&dev_mem));
   CHECK(d3d12_device_mark_removed(&dev_mem, "test-c",
                                   DXGI_ERROR_DEVICE_HUNG));
   CHECK(sink_count("removed: first seen at") == 2);
   CHECK(sink_contains("first seen at test-c, HRESULT 0x887a0006 "
                       "(DXGI_ERROR_DEVICE_HUNG)"));
   destroy_device();

   /* 7：后端的设备丢失查询为真：查询回真，置位行写 backend device_lost。 */
   d3d12_fake_backend_reset();
   removed_create_device();
   d3d12_fake_backend_set_device_lost(true);
   CHECK(d3d12_device_is_removed(&dev_mem));
   CHECK(dev_mem.removed_where != NULL &&
         strcmp(dev_mem.removed_where, "backend device_lost") == 0);
   CHECK(sink_contains("first seen at backend device_lost, HRESULT 0x887a0005 "
                       "(DXGI_ERROR_DEVICE_REMOVED)"));
   destroy_device();
   d3d12_fake_backend_set_device_lost(false);

   /* 8：两个线程各置位 1000 次：只有一次回真，只写一行。 */
   d3d12_fake_backend_reset();
   removed_create_device();
   sink_reset();
   a1.dev = &dev_mem;
   a1.where = "thread-a";
   a1.hr = DXGI_ERROR_DEVICE_REMOVED;
   a2.dev = &dev_mem;
   a2.where = "thread-b";
   a2.hr = DXGI_ERROR_DEVICE_RESET;
   t1 = CreateThread(NULL, 0, removed_thread, &a1, 0, NULL);
   t2 = CreateThread(NULL, 0, removed_thread, &a2, 0, NULL);
   CHECK(t1 != NULL && t2 != NULL);
   if (t1 != NULL && t2 != NULL) {
      WaitForSingleObject(t1, INFINITE);
      WaitForSingleObject(t2, INFINITE);
   }
   if (t1 != NULL)
      CloseHandle(t1);
   if (t2 != NULL)
      CloseHandle(t2);
   CHECK(a1.marked + a2.marked == 1);
   CHECK(sink_count("removed: first seen at") == 1);
   destroy_device();

   /* 9：E_OUTOFMEMORY 不置位；移除码置位并记下回调名。 */
   d3d12_fake_backend_reset();
   removed_create_device();
   sink_reset();
   CHECK(!d3d12_device_is_removed(&dev_mem));
   d3d12_device_note_callback_hr(&dev_mem, "pfnMakeResidentCb",
                                 E_OUTOFMEMORY);
   CHECK(!d3d12_device_is_removed(&dev_mem));
   d3d12_device_note_callback_hr(&dev_mem, "pfnMakeResidentCb",
                                 D3DDDIERR_DEVICEREMOVED);
   CHECK(d3d12_device_is_removed(&dev_mem));
   CHECK(dev_mem.removed_where != NULL &&
         strcmp(dev_mem.removed_where, "pfnMakeResidentCb") == 0);
   CHECK(sink_contains("first seen at pfnMakeResidentCb, HRESULT 0x88760870 "
                       "(D3DDDIERR_DEVICEREMOVED)"));
   destroy_device();

   /* 10：没有置位的设备拆时不写汇总行。 */
   d3d12_fake_backend_reset();
   removed_create_device();
   sink_reset();
   destroy_device();
   CHECK(!sink_contains("was removed"));
   CHECK(d3d12_device_live_count() == 0);
}

int
main(void)
{
   /* 整个文件都按固定的开关快照与几何着色器开关运行：建设备后的核对经
    * d3d12_caps_read_switches 读等级与只计算开关，视口号与视图实例化两处核对读
    * 几何着色器开关，未固定时开发机上的 RK_D3D12_LEVEL、RK_D3D12_COMPUTE_ONLY 与
    * RK_VK_GS 会改变日志与结论。运行完恢复读真实环境变量。 */
   static const struct d3d12_caps_switches unset = {
      NULL, NULL, NULL, NULL, NULL, NULL
   };

   d3d12_caps_set_test_switches(&unset);
   d3d12_caps_set_test_gs_switch(1);

   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_fake_backend_install();

   case_calc();
   case_create_board();
   case_corelayer_callbacks();
   case_flags();
   case_ranges();
   case_invalid();
   case_destroy_null();
   case_panvk_chain();
   case_reserve_merge();
   case_reserve_failure();
   case_zero_vb_after_reserve();
   case_no_backend();
   case_step_failure();
   case_unreleased_counts();
   case_arch_from_kernel_gpu_id();
   case_shader_model();
   case_vp_rt_index();
   case_fl_caps_check();
   case_removed_state();

   d3d12_log_set_sink(NULL, NULL);
   d3d12_caps_set_test_gs_switch(-1);
   d3d12_caps_set_test_switches(NULL);

   printf("d3d12_device_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
