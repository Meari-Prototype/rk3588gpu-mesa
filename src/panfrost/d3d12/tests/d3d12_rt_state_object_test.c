/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 光追状态对象三个设备核心表项的单测（meson test，套件 d3d12、d3d12-adv；框架
 * 约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_pipelines 装进设备核心表之后调用，与运行时走的是同一
 * 条路；设备用假后端与假运行时建出（PC 上没有本驱动的适配器）。后端四步记录参数，
 * 并按真实后端的做法交回两两不同的管线句柄与按组号递增的 32 字节组句柄，用例据此
 * 核对前端交下的阶段、组、标识与栈大小。本用例不开窗口、不绘制。
 *
 * 用例：
 *   1. 按区填表：七项非空且就是 d3d12_rt_state_object.h 的七个入口。
 *   2. 光追管线建成（两个 DXR 样例的子对象组合）：一份 DXIL 库、全局与局部根签名、
 *      着色器与管线配置、三个命中组与函数摘要。核对交下的阶段数与阶段位、组数与每
 *      组三个下标（含 DDI 命中组类型到 Vulkan 组类型的换算）、最大递归深度、库接口
 *      的两个上限、推常量字节数、标识抄进导出表、组栈大小与按规范公式算出的缺省
 *      栈大小（768 字节）。
 *   3. 局部根签名换成四个根常量（另一份样例的写法）：阶段数、组数与缺省栈大小
 *      （384 字节）随之变。
 *   4. 拒绝：类型 4、翻译失败（摘要里的导出名不在库里）、后端建管线失败、取组句柄
 *      失败、缺着色器配置、缺管线配置、全局根签名句柄为空；
 *      每条核对返回码与日志里的原因。取组句柄失败时另核对已经建出的管线被拆掉，翻译
 *      失败时核对没有建出任何对象。
 *   5. 销毁：销毁之后后端收到同一个管线；重复销毁写一行原因、不再调后端。
 *   6. 集合建成管线库：类型 0 的组合建成库（后端的 is_library 为真、组数与阶段数、
 *      库接口的两个上限），导出表里的标识来自库内的组句柄，集合没有管线栈大小；销毁
 *      时后端收到同一个库。
 *   7. 光追管线链接已编译的集合：管线自己的两个通用组仍然建，集合按库链接（库句柄、
 *      库个数），集合提供的导出的标识沿用集合里的那一份（与集合的标识逐字节相同），
 *      组号换算到最终管线的位置、组栈大小按它重新量（不抄集合量出的那一份），集合的
 *      命中组并入默认栈大小。
 *   8. 两个集合加一条光追管线（探针 rtp_collection 的组合）：两个集合的导出表都是
 *      "全部"，导出按名分给真正定义它的那个集合，两条库都链接进来，管线自己没有阶段
 *      与组，四个导出都在管线里且标识与各自的集合逐字节相同。
 *   9. 延迟编译的集合：带 ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS 且摘要里
 *      有未解析标志的集合不建库（后端一次也没收到建管线），引用它的管线把它的导出译进
 *      自己；另核对不带这个标志时同样的组合按缺配置拒绝。
 *   10. 集合的标志 ALLOW_EXTERNAL_DEPENDENCIES_ON_LOCAL_DEFINITIONS：依赖在集合内都
 *      解开时仍然建成库（标志只是"允许"容器依赖集合的导出）；集合里找不到定义的导出、
 *      或命中组导入的着色器不在集合里时按未实现拒绝并写原因。
 *   11. 集合的其它拒绝：已有的集合子对象句柄为空、指向的不是集合、集合里命中组引用的
 *      着色器不在摘要里（不带上面那个标志时按不合格拒绝）。
 *   12. 第 3 套（静态采样器）：没有局部静态采样器时不建这一套（派发时用当前计算根
 *      签名的那一套）；带两个局部根签名时建自己的一套，次序是全局的采样器在前、两个
 *      局部根签名的块按子对象次序接在后面，后端收到的集合与编码逐项核对。
 *   13. 第 3 套的拒绝：两个局部根签名在同一个空间与寄存器上定义了不同的采样器时回
 *      E_INVALIDARG；合并后的总数超过 2032 时回 E_INVALIDARG。两条都核对原因行的
 *      对象、字段与取值。
 *   14. 四个属性入口：七种有组的导出的标识与导出表逐字节相同；单独的命中着色器、带
 *      "::" 的名字、不存在的名字与空名字回空并写原因；栈大小按通用组与命中组的三个
 *      位置问得到，命中组不带后缀、组里没有那个位置、后缀大小写不符、不存在的名字与
 *      空名字回 0xffffffff；管线栈大小回 768、设定之后回新值（派发读的摘要随之变）；
 *      集合回 0 且设定被忽略；销毁之后与空句柄的三种拒绝。
 *   15. DXIL 库的两种形态：探针 d3d12probe 内嵌的光追库（d3d12_rtp_probe_lib.h）先按
 *      容器全文交，再按驱动自己的容器读法取出其中的 DXIL 部分、以程序形态交（运行时经
 *      DDI 交的就是这一形态，开发板实测首个双字 0x00060063）。两次都建成，交给后端的
 *      阶段、SPIR-V 字节数、组与导出表（名字、阶段、组号、标识、栈大小）逐项相同。另核对
 *      两种头都不是、程序长度小于程序头时的拒绝行写出对象、子对象号、类型、首个双字与
 *      长度。
 *   16. 运行时形态（函数摘要只列着色器导出，不列命中组）与开发板实测：
 *      - 探针 -rtp 的 rtp_so 按运行时形态交（子对象 5 管线配置、7 局部根签名与开发板
 *        实测的序号相同；三个命中组不在摘要里；rtp_hg0_chit 两次关联子对象 7，开发板
 *        实测）。全部用例先按没有硬件事实的应答打开一次适配器，记下层级 0：管线配置
 *        按 _0075 交、按 _0054 交且紧跟 0 或 0x287 时都按 _0054 读、建成，7 个组、
 *        HG0～HG2 的标识按名字取得。再按开发板实测的应答记下层级 1.1：紧跟 0 时建成，
 *        紧跟 0x287 时两个入口都拒绝（E_NOTIMPL），拒绝行与开发板上的那一行相同。
 *        核对建成与拒绝时写出的子对象数组、函数摘要各行与层级。
 *      - 组合 B 的摘要去掉命中组 HG0：建成，HG0 追加在导出表末尾并有组与标识。
 *      - 探针 rtp_collection 的形态：两个集合（命中组不在集合的摘要里）加一条只含两个
 *        EXISTING_COLLECTION 的光追管线，管线没有自己的配置，取集合的那一份；HG0 从
 *        集合补进管线的导出表，标识与集合逐字节相同。集合的着色器配置与另一集合取值
 *        不同时按不一致拒绝并写出两边的取值。
 *  17. 管线配置的两个跳过图元标志：中立描述的 create_flags 在库与最终管线上同值，
 *      层级低于 1.1（层级 0）时按 _0054 读、不读 Flags。
 *  18. 可追加的光追管线（ALLOW_STATE_OBJECT_ADDITIONS，层级 1.1）：后端收到两次建立
 *      （库带全部阶段与组；最终管线 0 个阶段、0 个组、只链接库），标识取库里的组句柄，
 *      组栈大小对最终管线量，销毁时最终管线在前、库在后；第二步失败时库被收回并回
 *      E_FAIL；层级 0 下带 0x4 按未实现拒绝且后端一次也没收到。
 *  19. 组号偏移：管线自己的四个组加一份三组集合的库，集合里的 HG0、HG1 按 5、6 号组
 *      量栈大小（自己的 HG2 是 3 号），缺省栈大小按这些值算出 512。
 *  20. 追加的判定（两个 DDI 入口）：父对象句柄为空、父对象没建成、父对象是集合、父对象
 *      不带 0x4、追加部分类型 0、追加部分不带 0x4、追加部分的两个配置与父对象不同
 *      （递归深度 2 对 3、Flags 0 对 0x100）、追加部分的命中组导入的着色器不在导出表里：
 *      两个入口都拒绝（大小入口回 0、追加入口回码），原因行写出对象、字段与取值，后端
 *      一次也没收到。带标识的导出与父对象重名要在逐导出翻译之后才看得见，只由追加入口
 *      拒绝（大小入口仍然回私有内存的大小，运行时不建对象）；大小入口接受时回固定头部
 *      的大小。
 *  21. 追加建成：父对象是带 0x4 的光追管线。追加部分是 EXISTING_COLLECTION（延迟编译的
 *      集合，导出并入本次翻译）加命中组与状态对象配置——没有自己的两个配置，取父对象的；
 *      后端收到 L_C（追加部分自己的阶段与组，链接 [L_P]）与只链接 [L_C] 的 F_C，父对象的
 *      四个导出组号挪到 L_C 的组之后、标识与栈大小按新组号对 F_C 重新量；父对象设过
 *      4096 后追加，子对象的当前栈大小为 4096；先销毁父对象（F_P、L_P 随即销毁）之后子
 *      对象仍然回标识与栈大小；孙对象经已编译的集合追加（L_D 链接 [L_C, 集合的库]）。
 *  22. 追加的第二步失败：F_C 建不成时已经建成的 L_C 按倒序收回（只有它一条销毁记录）、
 *      Add 回 E_FAIL、拒绝行写明是哪一步与返回码、子对象没有建成，父对象的库与最终管线
 *      一条也没被销毁、属性入口仍然回答。
 *  23. 着色器执行重排（SER）的语料（lib_6_9）：把物理设备的报告清掉、另建一台不带
 *      VK_EXT_ray_tracing_invocation_reorder 的逻辑设备时，码流的能力 5388 在能力核对
 *      一层被拒绝，状态对象建不成，拒绝行写出能力 5388 与要求的扩展；报告补上该扩展与
 *      特性之后另建一台逻辑设备，状态对象建成
 *      （三个导出加一个命中组），交给后端的阶段码流带能力 5388 与 SER 的八条指令。
 *      三个阶段另按 Vulkan 的库管线入口重建一条 PanVK 的库管线、展开成整条管线的计算
 *      着色器，在主机 NIR 解释器上执行一遍，核对记录缓冲的四个双字（着色器表下标、
 *      局部根表常量、载荷与深度）。
 *  24. 链接进来的已编译集合自带局部静态采样器（第 3 套）：集合建库时它那份局部根签名
 *      的块起点是 2。管线自己没有局部根签名时块起点不变，集合按库链接、它的着色器不
 *      重译（后端收到一条库、两段阶段），标识与集合里的那一份逐字节相同；管线自己先带
 *      一份带采样器的局部根签名时块起点挪到 3，集合改为并入本次翻译、按最终管线的那套
 *      第 3 套重译（零条库、三段阶段）。两例都建成，第 3 套的项数与编码次序逐项核对。
 */
// 文档：D12-ADV-RT

#include "d3d12_bind_layout.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_dxil_program.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_pipeline_trace.h"
#include "d3d12_policy.h"
#include "d3d12_root_signature.h"
#include "d3d12_rt_backend.h"
#include "d3d12_rt_state_object.h"
#include "d3d12_rtp_probe_lib.h"
#include "d3d12_sampler.h"

/* 内部逻辑设备的着色器编译入口与层级 1.2 的两项（模块文档
 * rk3588gpu-win/docs/d3d12/shaders/compile-hook/）：本头只引 Vulkan 的句柄与枚举，
 * 不引 PanVK 的内部头，因此不需要 PanVK 的包含路径。 */
#include "../vulkan/panvk_d3d12.h"
/* 物理设备的扩展与特性表：SER 的用例按开关决定的报告造设备（见 case_ser）。 */
#include "vulkan/runtime/vk_physical_device.h"
/* 译出的码流按 SPIR-V 的操作码核对（能力 5388 与 SER 指令）。 */
#include "compiler/spirv/spirv.h"
/* SER 用例的执行段：把状态对象交下的阶段按 Vulkan 的库管线入口重建成一条 PanVK 的
 * 库管线（驱动的阶段准备），再经 panvk_nir_rt_build_monolithic 展开成整条管线的计算
 * 着色器、预处理之后在主机 NIR 解释器上执行。解释器在
 * ../vulkan/tests/panvk_nir_exec.c，整条管线的生成与预处理调的是驱动自己的函数，
 * 本目标因此带 -DPAN_ARCH=10（meson.build 的 D12-ADV-RT (state object)）。 */
#include "../vulkan/panvk_device.h"
#include "../vulkan/panvk_nir_rt_pipeline.h"
#include "../vulkan/panvk_shader.h"
#include "../vulkan/tests/panvk_nir_exec.h"
#include "vk_common_entrypoints.h"
#include "vk_pipeline.h"

#include "util/ralloc.h"

#include <io.h>
#include <stdio.h>
#include <string.h>

/* 不连适配器的编译设备（d3d12_compile_device.h）：那个头带 PanVK 与 kmod 的包含
 * 路径，本目标的包含目录里没有，这里按同一份签名前置声明。 */
struct d3d12_compile_device;
struct pan_wddm_offline_props;
HRESULT
d3d12_compile_device_create(const struct pan_wddm_offline_props *props,
                            struct d3d12_compile_device **out);
struct d3d12_device *
d3d12_compile_device_device(struct d3d12_compile_device *dev);
void
d3d12_compile_device_destroy(struct d3d12_compile_device *dev);

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* ---- 日志收集器 ------------------------------------------------------------ */

static char sink_buf[128 * 1024];
static size_t sink_len;

static void
sink_collect(const char *line, void *user)
{
   const size_t n = strlen(line);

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

/* 从后端的第 base 次光追管线调用起，第 n 次建管线一项的记录（n 从 0 起）；那一项不是
 * 建管线、或记录已被覆盖时回 NULL。 */
static const struct d3d12_fake_backend_rt_pipeline_call *
create_record(unsigned base, unsigned n)
{
   const int count = d3d12_fake_backend_rt_pipeline_call_count();
   unsigned seen = 0;
   int i;

   for (i = (int)base; i < count; i++) {
      const struct d3d12_fake_backend_rt_pipeline_call *rec =
         d3d12_fake_backend_rt_pipeline_call(i);

      if (rec == NULL || rec->name == NULL ||
          strcmp(rec->name, "rt:rt_pipeline_create") != 0)
         continue;
      if (seen == n)
         return rec;
      seen++;
   }
   return NULL;
}

/* 从第 base 次调用起，后端有没有收到过对 pipeline 的 group 号、group_shader 种类取组栈
 * 大小的一次调用。 */
static int
stack_size_query_recorded(unsigned base, const void *pipeline, unsigned group,
                          unsigned group_shader)
{
   const int count = d3d12_fake_backend_rt_pipeline_call_count();
   int i;

   for (i = (int)base; i < count; i++) {
      const struct d3d12_fake_backend_rt_pipeline_call *rec =
         d3d12_fake_backend_rt_pipeline_call(i);

      if (rec == NULL || rec->name == NULL)
         continue;
      if (strcmp(rec->name, "rt:rt_pipeline_group_stack_size") != 0)
         continue;
      if (rec->pipeline == pipeline && rec->group == group &&
          rec->group_shader == group_shader)
         return 1;
   }
   return 0;
}

/* 从第 base 次调用起，后端有没有收到过对 pipeline 的组号范围取组句柄的一次调用。 */
static int
group_handles_query_recorded(unsigned base, const void *pipeline,
                             unsigned group_count)
{
   const int count = d3d12_fake_backend_rt_pipeline_call_count();
   int i;

   for (i = (int)base; i < count; i++) {
      const struct d3d12_fake_backend_rt_pipeline_call *rec =
         d3d12_fake_backend_rt_pipeline_call(i);

      if (rec == NULL || rec->name == NULL)
         continue;
      if (strcmp(rec->name, "rt:rt_pipeline_group_handles") != 0)
         continue;
      if (rec->pipeline == pipeline && rec->first_group == 0 &&
          rec->handle_groups == group_count)
         return 1;
   }
   return 0;
}

/* ---- DXIL 库 --------------------------------------------------------------
 *
 * 字节取自 tests/d3d12_shader_dxil_test.c 的 rtp_library：探针库 rtp_lib 容器
 * （12664 字节）的 DXIL 部分（6796 字节，程序头 0x00060063、DXIL 版本 0x00000103、
 * 位码 6772 字节），dxc 按 lib_6_3 编出。库的原型是
 * mesa/tests/d3d12probe/hlsl/rtp_lib.hlsl，十个导出；资源与两个根签名的形状见那份
 * 文件头的注释：全局 0 号根常量 b0（3 个双字）、2 号根 SRV t2（加速结构）、
 * 0 号描述符表（u0 一项，记录缓冲）；命中组的局部根签名是根常量 b1。
 *
 * D3D12DDI_DXIL_LIBRARY_DESC_0054 指向的码流有两种形态，驱动都收：DXBC 容器（库的
 * 字节数取容器头偏移 24 处的总大小），或容器里 DXIL 部分的数据（以程序头开头，字节数
 * 取程序头里以双字计的长度）；读法见 d3d12_rtso_rules.h 的 d3d12_rtso_add_subobject。
 * 运行时实际交的是后一种（开发板实测首个双字 0x00060063），那一形态的用例用探针库的
 * 真实容器（用例 15）。下面的 build_library_container 按容器布局拼一份只含 DXIL 部分
 * 的容器：容器头、一个段的偏移表与那个段（FourCC 'DXIL' 加长度），其余用例按容器形态
 * 交这一份。
 */

static const unsigned char rtp_library[6796] = {
   0x63, 0x00, 0x06, 0x00, 0xa3, 0x06, 0x00, 0x00, 0x44, 0x58, 0x49, 0x4c, 0x03, 0x01, 0x00, 0x00,
   0x10, 0x00, 0x00, 0x00, 0x74, 0x1a, 0x00, 0x00, 0x42, 0x43, 0xc0, 0xde, 0x21, 0x0c, 0x00, 0x00,
   0x9a, 0x06, 0x00, 0x00, 0x0b, 0x82, 0x20, 0x00, 0x02, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00,
   0x07, 0x81, 0x23, 0x91, 0x41, 0xc8, 0x04, 0x49, 0x06, 0x10, 0x32, 0x39, 0x92, 0x01, 0x84, 0x0c,
   0x25, 0x05, 0x08, 0x19, 0x1e, 0x04, 0x8b, 0x62, 0x80, 0x1c, 0x45, 0x02, 0x42, 0x92, 0x0b, 0x42,
   0xe4, 0x10, 0x32, 0x14, 0x38, 0x08, 0x18, 0x4b, 0x0a, 0x32, 0x72, 0x88, 0x48, 0x90, 0x14, 0x20,
   0x43, 0x46, 0x88, 0xa5, 0x00, 0x19, 0x32, 0x42, 0xe4, 0x48, 0x0e, 0x90, 0x91, 0x23, 0xc4, 0x50,
   0x41, 0x51, 0x81, 0x8c, 0xe1, 0x83, 0xe5, 0x8a, 0x04, 0x39, 0x46, 0x06, 0x51, 0x18, 0x00, 0x00,
   0x14, 0x00, 0x00, 0x00, 0x1b, 0x88, 0xe0, 0xff, 0xff, 0xff, 0xff, 0x07, 0x40, 0xda, 0x60, 0x08,
   0x01, 0x90, 0x00, 0xcb, 0x06, 0x63, 0x10, 0x80, 0x05, 0xa0, 0x36, 0x10, 0x44, 0x00, 0x24, 0x1b,
   0x8c, 0xe2, 0xff, 0xff, 0xff, 0xff, 0x07, 0x40, 0x02, 0xa8, 0x0d, 0x86, 0xf1, 0xff, 0xff, 0xff,
   0xff, 0x03, 0x20, 0x01, 0xd5, 0x06, 0xe3, 0xf8, 0xff, 0xff, 0xff, 0xff, 0x01, 0x88, 0x00, 0x69,
   0x03, 0x81, 0x40, 0xc0, 0x19, 0x6c, 0x20, 0x92, 0x01, 0x38, 0x83, 0x0d, 0x84, 0x42, 0x00, 0x67,
   0x00, 0x00, 0x00, 0x00, 0x49, 0x18, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x13, 0x82, 0x60, 0x82,
   0x20, 0x04, 0x13, 0x06, 0x61, 0x08, 0x26, 0x0c, 0xc4, 0x10, 0x4c, 0x08, 0x8a, 0x09, 0x81, 0x31,
   0x21, 0x38, 0x26, 0x04, 0xc8, 0x84, 0x20, 0x99, 0x10, 0x28, 0x00, 0x00, 0x89, 0x20, 0x00, 0x00,
   0x73, 0x00, 0x00, 0x00, 0x32, 0x22, 0xc8, 0x09, 0x20, 0x64, 0x85, 0x04, 0x93, 0x23, 0xa4, 0x84,
   0x04, 0x93, 0x23, 0xe3, 0x84, 0xa1, 0x90, 0x14, 0x12, 0x4c, 0x8e, 0x8c, 0x0b, 0x84, 0xe4, 0x4c,
   0x10, 0xa4, 0xc2, 0x1c, 0x01, 0x18, 0x9c, 0x19, 0x48, 0x53, 0x44, 0x09, 0x93, 0xbf, 0x02, 0xd8,
   0x14, 0x01, 0x02, 0xd2, 0x18, 0x9a, 0x20, 0x10, 0x0b, 0x11, 0x01, 0x13, 0xe2, 0x34, 0xec, 0x14,
   0x51, 0xc2, 0x44, 0x45, 0x04, 0x0a, 0x00, 0x14, 0x98, 0xc9, 0x0c, 0xc6, 0x81, 0x1d, 0xc2, 0x61,
   0x1e, 0xe6, 0xc1, 0x0d, 0x64, 0xe1, 0x16, 0x66, 0x81, 0x1e, 0xe4, 0xa1, 0x1e, 0xc6, 0x81, 0x1e,
   0xea, 0x41, 0x1e, 0xca, 0x81, 0x1c, 0x44, 0xa1, 0x1e, 0xcc, 0xc1, 0x1c, 0xca, 0x41, 0x1e, 0xf8,
   0xa0, 0x1e, 0xdc, 0x61, 0x1e, 0xd2, 0xe1, 0x1c, 0xdc, 0xa1, 0x1c, 0xc8, 0x01, 0x0c, 0xd2, 0xc1,
   0x1d, 0xe8, 0xc1, 0x0f, 0x50, 0x00, 0xa0, 0xc1, 0x0c, 0xc0, 0x25, 0xeb, 0xf4, 0xa4, 0x40, 0x04,
   0x30, 0x12, 0x1a, 0x0a, 0x00, 0x00, 0x19, 0x0e, 0x59, 0xa7, 0xa7, 0x74, 0x04, 0x60, 0x41, 0x01,
   0x80, 0x10, 0x23, 0x00, 0x25, 0x50, 0xd0, 0x22, 0x11, 0x00, 0x17, 0x49, 0x53, 0x44, 0x09, 0x93,
   0xbf, 0x4e, 0x4f, 0x0a, 0x60, 0x8b, 0x03, 0x0c, 0x48, 0x68, 0x00, 0xc8, 0x51, 0x04, 0xc5, 0x83,
   0x20, 0xc3, 0x08, 0x42, 0x71, 0x6c, 0x20, 0x4d, 0x11, 0x25, 0x4c, 0xfe, 0x46, 0x21, 0xcb, 0x24,
   0x36, 0x6d, 0x84, 0x00, 0x8d, 0xb1, 0x10, 0x62, 0x33, 0x11, 0x91, 0x44, 0x08, 0x13, 0xe2, 0x34,
   0xda, 0x34, 0x45, 0x48, 0x40, 0x4d, 0x84, 0x84, 0x02, 0x09, 0x4d, 0xca, 0xa0, 0x78, 0x50, 0xa8,
   0x72, 0x90, 0x34, 0x45, 0x94, 0x30, 0xf9, 0xeb, 0xf4, 0x68, 0xd3, 0x14, 0x21, 0x01, 0x0a, 0x24,
   0x74, 0x29, 0x83, 0xe2, 0x81, 0xa1, 0xcc, 0x49, 0xd2, 0x14, 0x51, 0xc2, 0xe4, 0xaf, 0xd3, 0xc3,
   0x01, 0xcb, 0xd2, 0x01, 0x13, 0x80, 0x02, 0x00, 0x6d, 0x8a, 0xa0, 0xe0, 0x50, 0x67, 0x8e, 0x00,
   0x29, 0x03, 0x00, 0xf0, 0x21, 0x10, 0x7d, 0xee, 0x19, 0x2e, 0x7f, 0xc2, 0x1e, 0x42, 0xf2, 0x43,
   0xa0, 0x19, 0x16, 0x02, 0x05, 0xa2, 0x12, 0x29, 0x00, 0x23, 0x00, 0x00, 0x00, 0x00, 0x14, 0x0a,
   0x85, 0x42, 0xa1, 0x50, 0x28, 0x3c, 0x88, 0x54, 0x16, 0x05, 0x60, 0x04, 0x00, 0x00, 0x00, 0x00,
   0xc0, 0x07, 0x40, 0xa6, 0x22, 0x00, 0x00, 0x84, 0x2a, 0x42, 0x01, 0x40, 0xaa, 0x32, 0x14, 0x00,
   0x1f, 0x62, 0x15, 0x42, 0x01, 0x00, 0x70, 0xc8, 0x55, 0x04, 0x05, 0x80, 0x60, 0x73, 0x04, 0x41,
   0x29, 0x64, 0x80, 0x02, 0x00, 0x43, 0xb3, 0xa3, 0x86, 0xcb, 0x9f, 0xb0, 0x87, 0x90, 0x7c, 0x6e,
   0xa3, 0x8a, 0x95, 0x98, 0x7c, 0xe4, 0xb6, 0x11, 0x01, 0x00, 0x00, 0x00, 0x85, 0xa8, 0x01, 0x46,
   0x00, 0xb2, 0x1d, 0x35, 0x5c, 0xfe, 0x84, 0x3d, 0x84, 0xe4, 0x73, 0x1b, 0x55, 0xac, 0xc4, 0xe4,
   0x17, 0xb7, 0x8d, 0x88, 0x42, 0xa1, 0x50, 0x28, 0x04, 0x0e, 0x30, 0x02, 0x50, 0xae, 0x0c, 0x23,
   0x80, 0x81, 0x76, 0x65, 0x18, 0x01, 0x10, 0xd4, 0x2b, 0xc3, 0x08, 0x10, 0xa0, 0x5f, 0x19, 0x46,
   0x80, 0x01, 0x05, 0x07, 0x02, 0xe6, 0x08, 0x40, 0x81, 0x00, 0x53, 0x00, 0x54, 0x20, 0x09, 0x00,
   0x13, 0x14, 0x72, 0xc0, 0x87, 0x74, 0x60, 0x87, 0x36, 0x68, 0x87, 0x79, 0x68, 0x03, 0x72, 0xc0,
   0x87, 0x0d, 0xaf, 0x50, 0x0e, 0x6d, 0xd0, 0x0e, 0x7a, 0x50, 0x0e, 0x6d, 0x00, 0x0f, 0x7a, 0x30,
   0x07, 0x72, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x90, 0x0e, 0x71, 0xa0, 0x07, 0x73, 0x20, 0x07,
   0x6d, 0x90, 0x0e, 0x78, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x90, 0x0e, 0x71, 0x60, 0x07, 0x7a,
   0x30, 0x07, 0x72, 0xd0, 0x06, 0xe9, 0x30, 0x07, 0x72, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x90,
   0x0e, 0x76, 0x40, 0x07, 0x7a, 0x60, 0x07, 0x74, 0xd0, 0x06, 0xe6, 0x10, 0x07, 0x76, 0xa0, 0x07,
   0x73, 0x20, 0x07, 0x6d, 0x60, 0x0e, 0x73, 0x20, 0x07, 0x7a, 0x30, 0x07, 0x72, 0xd0, 0x06, 0xe6,
   0x60, 0x07, 0x74, 0xa0, 0x07, 0x76, 0x40, 0x07, 0x6d, 0xe0, 0x0e, 0x78, 0xa0, 0x07, 0x71, 0x60,
   0x07, 0x7a, 0x30, 0x07, 0x72, 0xa0, 0x07, 0x76, 0x40, 0x07, 0x3a, 0x0f, 0x84, 0x90, 0x21, 0x23,
   0x45, 0x44, 0x00, 0xc6, 0x00, 0x80, 0x39, 0x03, 0x00, 0xa6, 0x0d, 0x00, 0x80, 0x38, 0x00, 0x80,
   0x21, 0xcf, 0x02, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x1e, 0x08,
   0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x86, 0x3c, 0x10, 0x00, 0x00, 0x02,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0c, 0x79, 0x2a, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x18, 0xf2, 0x54, 0x00, 0x00, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x30, 0xe4, 0xa9, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x60, 0xc8,
   0x53, 0x01, 0x00, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0, 0x90, 0x67, 0x01, 0x00,
   0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x21, 0x4f, 0x06, 0x00, 0xc0, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x9e, 0x0e, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x86, 0x3c, 0x60, 0x00, 0x04, 0x40, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x43, 0x1e, 0x32, 0x00, 0x02, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x21,
   0x8f, 0x19, 0x00, 0x01, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0, 0x90, 0x07, 0x0d,
   0x80, 0x00, 0x28, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x60, 0xc8, 0x83, 0x06, 0x40, 0x00,
   0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x30, 0xe4, 0x41, 0x03, 0x20, 0x00, 0x0a, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0xf2, 0xa0, 0x01, 0x10, 0x00, 0x05, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x0c, 0x79, 0xd4, 0x00, 0x08, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x86, 0x3c, 0x6c, 0x00, 0x04, 0x40, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x43, 0x1e, 0x36, 0x00, 0x02, 0xa0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x21, 0x0f,
   0x1b, 0x00, 0x01, 0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0, 0x90, 0x87, 0x0d, 0x80,
   0x00, 0x28, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x60, 0xc8, 0xe3, 0x06, 0x40, 0x00, 0x04,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x30, 0xe4, 0x81, 0x03, 0x20, 0x00, 0x0e, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0xf2, 0xcc, 0x01, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x0c, 0x79, 0xec, 0x00, 0x08, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x86, 0x3c, 0x79, 0x00, 0x04, 0x80, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43,
   0x9e, 0x3d, 0x00, 0x02, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x21, 0x4f, 0x1f,
   0x00, 0x01, 0x60, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0, 0x90, 0xe7, 0x0f, 0x80, 0x00,
   0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x60, 0xc8, 0x13, 0x0a, 0x40, 0x00, 0x18, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x90, 0x05, 0x02, 0x00, 0x00, 0x00, 0x0c, 0x00, 0x00, 0x00,
   0x32, 0x1e, 0x98, 0x18, 0x19, 0x11, 0x4c, 0x90, 0x8c, 0x09, 0x26, 0x47, 0xc6, 0x04, 0x43, 0x02,
   0x94, 0x40, 0x19, 0x14, 0x44, 0x31, 0x8c, 0x00, 0x14, 0x41, 0x81, 0x14, 0x42, 0x61, 0x94, 0x42,
   0x51, 0x14, 0x52, 0x39, 0x94, 0x44, 0x59, 0x90, 0x6c, 0x04, 0x80, 0x88, 0x05, 0x32, 0x02, 0x00,
   0x79, 0x18, 0x00, 0x00, 0x27, 0x01, 0x00, 0x00, 0x1a, 0x03, 0x4c, 0x90, 0x46, 0x02, 0x13, 0x44,
   0x8f, 0x0c, 0x6f, 0xec, 0xed, 0x4d, 0x0c, 0x24, 0xc6, 0x05, 0xc7, 0x45, 0xa6, 0x06, 0x46, 0xc6,
   0x25, 0x26, 0x06, 0x04, 0x45, 0x66, 0x26, 0x27, 0x47, 0x26, 0xa6, 0x46, 0x46, 0x26, 0x65, 0x43,
   0x10, 0x4c, 0x10, 0x80, 0x31, 0x98, 0x20, 0x00, 0x64, 0xb0, 0x41, 0x18, 0x88, 0x09, 0x02, 0x50,
   0x06, 0x1b, 0x84, 0xc1, 0xe0, 0xc0, 0x96, 0x26, 0x36, 0x41, 0x00, 0xcc, 0x60, 0xc3, 0x80, 0x24,
   0xc4, 0x04, 0x01, 0x38, 0x83, 0x09, 0x82, 0x00, 0xd0, 0x38, 0xfb, 0xa2, 0x63, 0x0b, 0x9b, 0x9b,
   0x20, 0x00, 0x68, 0x30, 0x41, 0x00, 0xd2, 0x60, 0x82, 0x00, 0xa8, 0xc1, 0x06, 0x61, 0x81, 0x36,
   0x24, 0x0b, 0xd3, 0x2c, 0xce, 0xf0, 0x2c, 0xd1, 0x86, 0x40, 0x9a, 0x20, 0x10, 0x01, 0x91, 0xb3,
   0x2f, 0xb9, 0xb2, 0xb1, 0x37, 0x39, 0xb2, 0x09, 0x02, 0xb0, 0x06, 0x13, 0x04, 0x39, 0x90, 0x83,
   0x0d, 0xc2, 0x00, 0x6d, 0x58, 0x16, 0xaa, 0x5a, 0x96, 0xc1, 0xba, 0xae, 0x0b, 0xdb, 0x10, 0x64,
   0x13, 0x84, 0x43, 0x60, 0x22, 0x45, 0x07, 0x07, 0x15, 0x26, 0x17, 0xd6, 0x36, 0xb7, 0x01, 0x59,
   0x36, 0x6e, 0x59, 0x06, 0x0b, 0x98, 0x20, 0x24, 0x03, 0x11, 0x29, 0x3a, 0x38, 0xa6, 0xb7, 0xb1,
   0x30, 0xb6, 0x0d, 0xc8, 0xe0, 0x7d, 0xcb, 0x30, 0x40, 0xc0, 0x06, 0xa1, 0x03, 0x83, 0x0d, 0xc4,
   0xa4, 0x85, 0x01, 0x30, 0x41, 0x60, 0x88, 0x0d, 0xc0, 0x86, 0x61, 0x20, 0x03, 0x32, 0xd8, 0x10,
   0x94, 0xc1, 0x04, 0x21, 0x2a, 0x36, 0x0c, 0x0e, 0x19, 0x90, 0xc1, 0x06, 0xa1, 0x0c, 0xd0, 0x60,
   0x82, 0x10, 0x19, 0x13, 0x04, 0xeb, 0xd8, 0x30, 0x2c, 0x64, 0x40, 0x06, 0x1b, 0x86, 0x32, 0x40,
   0x03, 0x36, 0x98, 0x20, 0x58, 0xc8, 0x04, 0xc1, 0x4a, 0x26, 0x08, 0x96, 0x32, 0x41, 0x60, 0x96,
   0x09, 0x82, 0xc6, 0x4c, 0x10, 0xbc, 0x66, 0x43, 0x35, 0x8c, 0x81, 0x19, 0x9c, 0x41, 0x1a, 0xa8,
   0x41, 0x1a, 0xac, 0x41, 0x1b, 0xb8, 0x41, 0x1b, 0xbc, 0x41, 0x1b, 0xc0, 0x41, 0x1b, 0xc4, 0x81,
   0x19, 0xc8, 0x41, 0x1b, 0xcc, 0x41, 0x1a, 0x10, 0x98, 0x20, 0x90, 0xc2, 0x1c, 0x6c, 0x10, 0x16,
   0x3b, 0xd8, 0x50, 0x00, 0x75, 0x00, 0x88, 0xc1, 0x1d, 0xf0, 0x0b, 0xf8, 0x91, 0xa3, 0x83, 0xfb,
   0x1a, 0x0b, 0x63, 0x63, 0x03, 0x02, 0xca, 0x0a, 0xc2, 0xaa, 0x92, 0xa2, 0x83, 0x1b, 0x0a, 0x63,
   0x63, 0x23, 0x0a, 0xa3, 0x0b, 0x03, 0x02, 0x02, 0xd2, 0x9a, 0x20, 0x00, 0x6c, 0xb0, 0x21, 0x58,
   0x36, 0x18, 0x86, 0x95, 0x40, 0x7a, 0xb0, 0x07, 0x1b, 0x8a, 0x39, 0xc8, 0x03, 0x00, 0xe0, 0x03,
   0xaa, 0x42, 0xc0, 0x8f, 0x1c, 0x1d, 0xdc, 0x17, 0xda, 0x19, 0xcc, 0xd7, 0x18, 0x5a, 0x1a, 0x1d,
   0x10, 0x50, 0x56, 0x10, 0x56, 0x95, 0x14, 0x1d, 0x1c, 0x54, 0x58, 0x1e, 0xdb, 0x5b, 0x18, 0x19,
   0x10, 0x50, 0x95, 0x50, 0x5d, 0x1a, 0x1b, 0x5d, 0x92, 0x1b, 0x95, 0x5c, 0x5a, 0x98, 0xdb, 0x19,
   0x5b, 0x59, 0x92, 0x1b, 0x5d, 0x99, 0xdc, 0x5c, 0xd9, 0x18, 0x5d, 0xda, 0x9b, 0x5b, 0x10, 0x1d,
   0x9d, 0x5c, 0x9a, 0x58, 0x1d, 0x5d, 0xd9, 0x1c, 0x10, 0x10, 0x90, 0xd6, 0x04, 0x01, 0x68, 0x83,
   0x09, 0x02, 0xe0, 0x06, 0x13, 0x04, 0xe0, 0x0d, 0x36, 0x20, 0xc6, 0x1f, 0x24, 0xa0, 0x10, 0x0a,
   0x86, 0x1e, 0xec, 0xc1, 0x86, 0x62, 0x0d, 0xfc, 0x00, 0x00, 0x44, 0x81, 0xaf, 0x10, 0xf0, 0x23,
   0x47, 0x07, 0xf7, 0x85, 0x76, 0x06, 0xf3, 0x65, 0xc6, 0x16, 0x46, 0xf7, 0x35, 0x86, 0x96, 0x46,
   0x07, 0x04, 0x94, 0x15, 0x84, 0x55, 0x25, 0x45, 0x07, 0x07, 0x15, 0x96, 0xc7, 0xf6, 0x16, 0x46,
   0x06, 0x04, 0x54, 0x25, 0x54, 0x97, 0xc6, 0x46, 0x97, 0xe4, 0x46, 0x25, 0x97, 0x16, 0xe6, 0x76,
   0xc6, 0x56, 0x96, 0xe4, 0x46, 0x57, 0x26, 0x37, 0x57, 0x36, 0x46, 0x97, 0xf6, 0xe6, 0x16, 0x44,
   0x47, 0x27, 0x97, 0x26, 0x56, 0x47, 0x57, 0x36, 0x07, 0x04, 0x04, 0xa4, 0xb5, 0xa1, 0x70, 0x03,
   0x52, 0x00, 0x00, 0x51, 0xa0, 0x2a, 0x04, 0xfc, 0xc8, 0xd1, 0xc1, 0x7d, 0xa1, 0x9d, 0xc5, 0x7c,
   0x85, 0xa1, 0xa5, 0xd1, 0x01, 0x01, 0x65, 0x05, 0x61, 0x55, 0x49, 0xd1, 0xc1, 0x41, 0x85, 0xe5,
   0xb1, 0xbd, 0x85, 0x91, 0x01, 0x01, 0x55, 0x09, 0xd5, 0xa5, 0xb1, 0xd1, 0x25, 0xb9, 0x51, 0xc9,
   0xa5, 0x85, 0xb9, 0x9d, 0xb1, 0x95, 0x25, 0xb9, 0xd1, 0x95, 0xc9, 0xcd, 0x95, 0x8d, 0xd1, 0xa5,
   0xbd, 0xb9, 0x05, 0xd1, 0xd1, 0xc9, 0xa5, 0x89, 0xd5, 0xd1, 0x95, 0xcd, 0x01, 0x01, 0x01, 0x69,
   0x4d, 0x10, 0x00, 0x38, 0xd8, 0x80, 0x18, 0xa7, 0x90, 0x80, 0x42, 0x28, 0x18, 0x7a, 0xb0, 0x07,
   0x1b, 0x8a, 0x37, 0x30, 0x05, 0x00, 0x40, 0x05, 0xaa, 0x42, 0xc0, 0x8f, 0x1c, 0x1d, 0xdc, 0x17,
   0xda, 0x59, 0xcc, 0xd7, 0x18, 0x5a, 0x1a, 0x1d, 0x10, 0x50, 0x56, 0x10, 0x56, 0x95, 0x14, 0x1d,
   0x1c, 0x54, 0x58, 0x1e, 0xdb, 0x5b, 0x18, 0x19, 0x10, 0x50, 0x95, 0x50, 0x5d, 0x1a, 0x1b, 0x5d,
   0x92, 0x1b, 0x95, 0x5c, 0x5a, 0x98, 0xdb, 0x19, 0x5b, 0x59, 0x92, 0x1b, 0x5d, 0x99, 0xdc, 0x5c,
   0xd9, 0x18, 0x5d, 0xda, 0x9b, 0x5b, 0x10, 0x1d, 0x9d, 0x5c, 0x9a, 0x58, 0x1d, 0x5d, 0xd9, 0x1c,
   0x10, 0x10, 0x90, 0xd6, 0x86, 0x02, 0x0e, 0x54, 0x01, 0x00, 0x44, 0x81, 0x6e, 0x10, 0xf0, 0x23,
   0x47, 0x07, 0xf7, 0x85, 0x76, 0x26, 0xf3, 0x35, 0x86, 0x96, 0x46, 0x07, 0x04, 0x94, 0x15, 0x84,
   0x55, 0x25, 0x45, 0x07, 0x07, 0x15, 0x96, 0xc7, 0xf6, 0x16, 0x46, 0x06, 0x04, 0x54, 0x25, 0x45,
   0x07, 0x17, 0x44, 0x47, 0x27, 0x97, 0x26, 0x06, 0x04, 0x04, 0xa4, 0xb5, 0xa1, 0x90, 0x03, 0x56,
   0x00, 0x00, 0x51, 0x60, 0x15, 0xf0, 0x23, 0x47, 0x07, 0xf7, 0x85, 0x76, 0x26, 0xf3, 0x95, 0x36,
   0x57, 0x36, 0x06, 0x04, 0x94, 0x15, 0x84, 0x85, 0xa5, 0xb5, 0x81, 0x30, 0x0c, 0x3d, 0xd8, 0x83,
   0x0d, 0x45, 0x1c, 0xb8, 0x02, 0x00, 0xbc, 0x02, 0xbf, 0x80, 0x1f, 0x39, 0x3a, 0xb8, 0xaf, 0xb6,
   0xb4, 0xb9, 0x39, 0x18, 0x20, 0xa0, 0xac, 0x20, 0xac, 0x2a, 0x29, 0x3a, 0x38, 0xa8, 0xb0, 0x3c,
   0xb6, 0xb7, 0x30, 0x32, 0x20, 0x20, 0x20, 0xad, 0x09, 0x02, 0x10, 0x07, 0x1b, 0x0c, 0x43, 0x16,
   0x12, 0x50, 0xd0, 0x83, 0x3d, 0xd8, 0x50, 0x9c, 0x41, 0x2c, 0x00, 0xc0, 0x2c, 0xf0, 0x0b, 0xf8,
   0x91, 0xa3, 0x83, 0xfb, 0x6a, 0x4b, 0x9b, 0x9b, 0x8b, 0x01, 0x02, 0xca, 0x0a, 0xc2, 0xaa, 0x92,
   0xa2, 0x83, 0x83, 0x0a, 0xcb, 0x63, 0x7b, 0x0b, 0x23, 0x03, 0x02, 0x02, 0xd2, 0xda, 0x50, 0xa8,
   0x41, 0x2d, 0x00, 0xc0, 0x2c, 0x70, 0x0a, 0xf8, 0x91, 0xa3, 0x83, 0xfb, 0x92, 0x0b, 0xcb, 0x3b,
   0x2b, 0x73, 0x03, 0x02, 0xca, 0x0a, 0xc2, 0xc2, 0xd2, 0xda, 0x40, 0x18, 0xa1, 0xa0, 0x07, 0x7b,
   0xb0, 0xa1, 0x18, 0x83, 0x5b, 0x00, 0x00, 0x5c, 0xe0, 0x90, 0xe6, 0x46, 0xc7, 0xe7, 0xad, 0xcd,
   0x2d, 0x0d, 0xee, 0x8d, 0xae, 0xcc, 0x8d, 0x0e, 0x64, 0x0c, 0x2d, 0x4c, 0x8e, 0xd1, 0x54, 0x5a,
   0x1b, 0x1c, 0x5b, 0x19, 0xc8, 0xd0, 0xcb, 0xd0, 0xca, 0x0a, 0x08, 0x95, 0x50, 0x50, 0xd0, 0x86,
   0x80, 0x17, 0x26, 0x08, 0xa4, 0x40, 0x07, 0x1b, 0x86, 0x5d, 0xe8, 0x05, 0x5f, 0xd8, 0x30, 0xe8,
   0xc2, 0x2f, 0xf8, 0xc2, 0x86, 0x01, 0x1c, 0xc0, 0xc1, 0x17, 0x36, 0x0c, 0xbf, 0xf0, 0x0b, 0xbe,
   0x50, 0x85, 0x8d, 0xcd, 0xae, 0xcd, 0x25, 0x8d, 0xac, 0xcc, 0x8d, 0x6e, 0x4a, 0x10, 0x54, 0x21,
   0xc3, 0x73, 0xb1, 0x2b, 0x93, 0x9b, 0x4b, 0x7b, 0x73, 0x9b, 0x12, 0x10, 0x4d, 0xc8, 0xf0, 0x5c,
   0xec, 0xc2, 0xd8, 0xec, 0xca, 0xe4, 0xa6, 0x04, 0x46, 0x1d, 0x32, 0x3c, 0x97, 0x39, 0xb4, 0x30,
   0xb2, 0x32, 0xb9, 0xa6, 0x37, 0xb2, 0x32, 0xb6, 0x29, 0x41, 0x52, 0x86, 0x0c, 0xcf, 0x45, 0xae,
   0x6c, 0xee, 0xad, 0x4e, 0x6e, 0xac, 0x6c, 0x6e, 0x4a, 0x10, 0x06, 0x95, 0xc8, 0xf0, 0x5c, 0xe8,
   0xf2, 0xe0, 0xca, 0x82, 0xdc, 0xdc, 0xde, 0xe8, 0xc2, 0xe8, 0xd2, 0xde, 0xdc, 0xe6, 0xa6, 0x04,
   0x73, 0x50, 0x87, 0x0c, 0xcf, 0xa5, 0xcc, 0x8d, 0x4e, 0x2e, 0x0f, 0xea, 0x2d, 0xcd, 0x8d, 0x6e,
   0x6e, 0xca, 0x72, 0x07, 0x7c, 0x20, 0x0a, 0xa4, 0x80, 0x0a, 0xaa, 0xc0, 0x0a, 0xaf, 0x30, 0x0b,
   0xb5, 0x80, 0x0b, 0x00, 0x79, 0x18, 0x00, 0x00, 0x51, 0x00, 0x00, 0x00, 0x33, 0x08, 0x80, 0x1c,
   0xc4, 0xe1, 0x1c, 0x66, 0x14, 0x01, 0x3d, 0x88, 0x43, 0x38, 0x84, 0xc3, 0x8c, 0x42, 0x80, 0x07,
   0x79, 0x78, 0x07, 0x73, 0x98, 0x71, 0x0c, 0xe6, 0x00, 0x0f, 0xed, 0x10, 0x0e, 0xf4, 0x80, 0x0e,
   0x33, 0x0c, 0x42, 0x1e, 0xc2, 0xc1, 0x1d, 0xce, 0xa1, 0x1c, 0x66, 0x30, 0x05, 0x3d, 0x88, 0x43,
   0x38, 0x84, 0x83, 0x1b, 0xcc, 0x03, 0x3d, 0xc8, 0x43, 0x3d, 0x8c, 0x03, 0x3d, 0xcc, 0x78, 0x8c,
   0x74, 0x70, 0x07, 0x7b, 0x08, 0x07, 0x79, 0x48, 0x87, 0x70, 0x70, 0x07, 0x7a, 0x70, 0x03, 0x76,
   0x78, 0x87, 0x70, 0x20, 0x87, 0x19, 0xcc, 0x11, 0x0e, 0xec, 0x90, 0x0e, 0xe1, 0x30, 0x0f, 0x6e,
   0x30, 0x0f, 0xe3, 0xf0, 0x0e, 0xf0, 0x50, 0x0e, 0x33, 0x10, 0xc4, 0x1d, 0xde, 0x21, 0x1c, 0xd8,
   0x21, 0x1d, 0xc2, 0x61, 0x1e, 0x66, 0x30, 0x89, 0x3b, 0xbc, 0x83, 0x3b, 0xd0, 0x43, 0x39, 0xb4,
   0x03, 0x3c, 0xbc, 0x83, 0x3c, 0x84, 0x03, 0x3b, 0xcc, 0xf0, 0x14, 0x76, 0x60, 0x07, 0x7b, 0x68,
   0x07, 0x37, 0x68, 0x87, 0x72, 0x68, 0x07, 0x37, 0x80, 0x87, 0x70, 0x90, 0x87, 0x70, 0x60, 0x07,
   0x76, 0x28, 0x07, 0x76, 0xf8, 0x05, 0x76, 0x78, 0x87, 0x77, 0x80, 0x87, 0x5f, 0x08, 0x87, 0x71,
   0x18, 0x87, 0x72, 0x98, 0x87, 0x79, 0x98, 0x81, 0x2c, 0xee, 0xf0, 0x0e, 0xee, 0xe0, 0x0e, 0xf5,
   0xc0, 0x0e, 0xec, 0x30, 0x03, 0x62, 0xc8, 0xa1, 0x1c, 0xe4, 0xa1, 0x1c, 0xcc, 0xa1, 0x1c, 0xe4,
   0xa1, 0x1c, 0xdc, 0x61, 0x1c, 0xca, 0x21, 0x1c, 0xc4, 0x81, 0x1d, 0xca, 0x61, 0x06, 0xd6, 0x90,
   0x43, 0x39, 0xc8, 0x43, 0x39, 0x98, 0x43, 0x39, 0xc8, 0x43, 0x39, 0xb8, 0xc3, 0x38, 0x94, 0x43,
   0x38, 0x88, 0x03, 0x3b, 0x94, 0xc3, 0x2f, 0xbc, 0x83, 0x3c, 0xfc, 0x82, 0x3b, 0xd4, 0x03, 0x3b,
   0xb0, 0xc3, 0x8c, 0xc8, 0x21, 0x07, 0x7c, 0x70, 0x03, 0x72, 0x10, 0x87, 0x73, 0x70, 0x03, 0x7b,
   0x08, 0x07, 0x79, 0x60, 0x87, 0x70, 0xc8, 0x87, 0x77, 0xa8, 0x07, 0x7a, 0x98, 0x81, 0x3c, 0xe4,
   0x80, 0x0f, 0x6e, 0x40, 0x0f, 0xe5, 0xd0, 0x0e, 0xf0, 0x30, 0x83, 0x81, 0xc8, 0x01, 0x1f, 0xdc,
   0x40, 0x1c, 0xe4, 0xa1, 0x1c, 0xc2, 0x61, 0x1d, 0xdc, 0x40, 0x1c, 0xe4, 0x01, 0x00, 0x00, 0x00,
   0x71, 0x20, 0x00, 0x00, 0x0c, 0x01, 0x00, 0x00, 0x15, 0x70, 0x06, 0x81, 0xdf, 0xf9, 0x2b, 0x2f,
   0x8f, 0xdf, 0x72, 0x32, 0x10, 0x38, 0xb3, 0xfe, 0x48, 0xd2, 0xeb, 0x94, 0x2e, 0xaf, 0x8f, 0xe9,
   0x75, 0x79, 0x99, 0x2c, 0xac, 0x9b, 0xcd, 0x65, 0x39, 0x30, 0x09, 0x04, 0x06, 0x0b, 0xc0, 0x0d,
   0x02, 0xbf, 0xf3, 0x97, 0xce, 0x0e, 0xcf, 0x81, 0xc0, 0x59, 0x55, 0x1a, 0xce, 0xd3, 0xe5, 0xe1,
   0x71, 0xda, 0x7d, 0x0e, 0x8e, 0xc7, 0x65, 0x76, 0x59, 0x1e, 0xa6, 0xa7, 0xdf, 0xee, 0x29, 0x5d,
   0x5e, 0x1f, 0xd3, 0xeb, 0xf2, 0x32, 0x10, 0x18, 0xac, 0x86, 0x2f, 0xf0, 0x93, 0xd3, 0xe1, 0xdf,
   0x71, 0x98, 0xcd, 0x06, 0x02, 0xb3, 0x41, 0x6c, 0x55, 0x4a, 0x87, 0x0f, 0xc3, 0x6c, 0x36, 0x31,
   0x4c, 0x0f, 0x03, 0x81, 0x40, 0x6d, 0x1d, 0xa8, 0x42, 0xe0, 0x27, 0xa7, 0xc3, 0xbf, 0xe8, 0x33,
   0xec, 0x3b, 0x46, 0xa7, 0xe9, 0x40, 0x60, 0x36, 0x88, 0xad, 0x4a, 0xe9, 0x70, 0x68, 0x38, 0xcf,
   0x7e, 0x87, 0xc9, 0x40, 0x60, 0x55, 0x58, 0x4f, 0xb3, 0xe9, 0x49, 0x37, 0x55, 0x9e, 0x0e, 0xbb,
   0xcf, 0xec, 0x72, 0xd2, 0x4d, 0x2f, 0xcb, 0xe7, 0xe5, 0x31, 0x3d, 0xfd, 0x76, 0x07, 0xe9, 0x74,
   0x79, 0x5a, 0x5c, 0xa7, 0x97, 0xe7, 0x40, 0x20, 0x50, 0x5b, 0x08, 0xaf, 0x10, 0xf8, 0xc9, 0xe9,
   0xf0, 0x2f, 0xfa, 0x0c, 0xfb, 0x9a, 0xd9, 0x61, 0xfa, 0x77, 0x8c, 0x4e, 0xd3, 0x81, 0xc0, 0x6c,
   0x10, 0x5b, 0x95, 0xd2, 0xe1, 0xd0, 0x70, 0x9e, 0xfd, 0x0e, 0x93, 0x81, 0xc0, 0xaa, 0xb0, 0x9e,
   0x66, 0xd3, 0x93, 0x6e, 0xaa, 0x3c, 0x1d, 0x76, 0x9f, 0xd9, 0xe5, 0xa4, 0x9b, 0x5e, 0x96, 0xcf,
   0xcb, 0x63, 0x7a, 0xfa, 0xed, 0x0e, 0xd2, 0xe9, 0xf2, 0xb4, 0xb8, 0x4e, 0x2f, 0xcf, 0x81, 0x40,
   0xa0, 0xb6, 0x12, 0x54, 0x21, 0xf0, 0x93, 0xd3, 0xe1, 0x5f, 0xf4, 0x39, 0xf6, 0x0d, 0xa3, 0xd3,
   0x74, 0x20, 0x30, 0x1b, 0xc4, 0x56, 0xa5, 0x74, 0x38, 0x34, 0x9c, 0x67, 0xbf, 0xc3, 0x64, 0x20,
   0xb0, 0x2a, 0xac, 0xa7, 0xd9, 0xf4, 0xa4, 0x9b, 0x2a, 0x4f, 0x87, 0xdd, 0x67, 0x76, 0x39, 0xe9,
   0xa6, 0x97, 0xe5, 0xf3, 0xf2, 0x98, 0x9e, 0x7e, 0xbb, 0x83, 0x74, 0xba, 0x3c, 0x2d, 0xae, 0xd3,
   0xcb, 0x73, 0x20, 0x10, 0xa8, 0x2d, 0x05, 0x55, 0x08, 0xfc, 0xe4, 0x74, 0xf8, 0x17, 0x7d, 0x8e,
   0x7d, 0xc7, 0xe8, 0x34, 0x1d, 0x08, 0xcc, 0x06, 0xb1, 0x55, 0x29, 0x1d, 0x0e, 0x0d, 0xe7, 0xd9,
   0xef, 0x30, 0x19, 0x08, 0xac, 0x0a, 0xeb, 0x69, 0x36, 0x3d, 0xe9, 0xa6, 0xca, 0xd3, 0x61, 0xf7,
   0x99, 0x5d, 0x4e, 0xba, 0xe9, 0x65, 0xf9, 0xbc, 0x3c, 0xa6, 0xa7, 0xdf, 0xee, 0x20, 0x9d, 0x2e,
   0x4f, 0x8b, 0xeb, 0xf4, 0xf2, 0x1c, 0x08, 0x04, 0x6a, 0x8b, 0xc1, 0x0d, 0x02, 0x3f, 0x39, 0x1d,
   0xfe, 0x45, 0x9f, 0x65, 0xdf, 0x31, 0x3a, 0x4d, 0x07, 0x02, 0xb3, 0x41, 0x6c, 0x55, 0x4a, 0x87,
   0x43, 0xc3, 0x79, 0xf6, 0x3b, 0x4c, 0x06, 0x02, 0xab, 0x52, 0x3a, 0x3c, 0x48, 0xa7, 0xcb, 0xd3,
   0x62, 0x20, 0x10, 0xa8, 0xad, 0x85, 0x2a, 0xf0, 0x93, 0xd3, 0xe1, 0x5f, 0xf4, 0x59, 0xf6, 0x4d,
   0xcf, 0xcb, 0x63, 0x20, 0x30, 0x1b, 0xc4, 0x62, 0xb5, 0x55, 0xf0, 0x05, 0x7e, 0x72, 0x3a, 0xfc,
   0xdb, 0x4e, 0xcf, 0xe7, 0x30, 0x20, 0x30, 0x1b, 0xc4, 0x56, 0xa5, 0x74, 0x38, 0x34, 0x9c, 0x67,
   0xbf, 0xc3, 0x64, 0x20, 0x10, 0xa8, 0x2d, 0x83, 0x2f, 0xf0, 0x93, 0xd3, 0xe1, 0xdf, 0x76, 0x7a,
   0x3e, 0x8f, 0x01, 0x81, 0xd9, 0x20, 0xb6, 0x2a, 0xa5, 0xc3, 0xa1, 0xe1, 0x3c, 0xfb, 0x1d, 0x26,
   0x03, 0x81, 0x40, 0x6d, 0x11, 0x4c, 0x81, 0x9f, 0x9c, 0x0e, 0xff, 0xca, 0xc3, 0xf9, 0x73, 0xd9,
   0x0d, 0x04, 0x66, 0x83, 0x58, 0xac, 0xd6, 0x06, 0x90, 0x75, 0x7a, 0x4a, 0x47, 0x00, 0x16, 0x13,
   0x48, 0xd6, 0xe9, 0x49, 0x81, 0x08, 0x60, 0x24, 0xd3, 0x18, 0x83, 0xe1, 0xf2, 0x9d, 0xc7, 0x17,
   0x80, 0x65, 0x61, 0x0f, 0x60, 0x20, 0x22, 0x5f, 0x9a, 0x22, 0x4a, 0x98, 0xfc, 0x75, 0x7a, 0x38,
   0x60, 0x59, 0x3a, 0x60, 0x02, 0xcc, 0x63, 0x1b, 0x2e, 0xdf, 0x79, 0x7c, 0x21, 0xa0, 0x8a, 0x82,
   0x88, 0x4a, 0x07, 0x18, 0x4a, 0xc2, 0x00, 0x04, 0xcc, 0x2f, 0x6e, 0xdb, 0x3a, 0xb6, 0xe1, 0xf2,
   0x9d, 0xc7, 0x17, 0x02, 0xaa, 0x28, 0x88, 0xa8, 0x74, 0x80, 0xa1, 0x24, 0x0c, 0x40, 0xc0, 0x7c,
   0xe4, 0xb6, 0x0d, 0x24, 0x0c, 0x86, 0xcb, 0x77, 0x1e, 0x5f, 0x88, 0x08, 0x60, 0x22, 0x42, 0xa0,
   0x19, 0x16, 0xe2, 0x73, 0xa2, 0x12, 0x09, 0xfc, 0x75, 0x7a, 0x4a, 0x47, 0x00, 0x16, 0xfb, 0x10,
   0x83, 0xe1, 0xf2, 0x9d, 0xc7, 0x17, 0x22, 0x02, 0x98, 0x88, 0x10, 0x68, 0x86, 0x85, 0xf8, 0x9c,
   0xa8, 0x44, 0x02, 0x7f, 0x9d, 0x9e, 0x14, 0x88, 0x00, 0x46, 0x2a, 0x91, 0x3f, 0x20, 0xe3, 0x5d,
   0x6f, 0xb8, 0x6b, 0x2c, 0x2f, 0x87, 0xe9, 0x65, 0x64, 0xd8, 0x4d, 0x66, 0x97, 0x8d, 0x6f, 0x39,
   0x33, 0x2d, 0x76, 0x8d, 0xd9, 0xe1, 0xf9, 0xdc, 0x25, 0xbd, 0x4e, 0xe9, 0xf2, 0xfa, 0x98, 0x5e,
   0x97, 0x97, 0xc9, 0xc2, 0xba, 0xd9, 0x5c, 0x96, 0xf3, 0xea, 0xee, 0x79, 0xfa, 0xec, 0x2e, 0x93,
   0x41, 0x69, 0x37, 0xdd, 0x67, 0x21, 0x7f, 0x30, 0x5c, 0xbe, 0xf3, 0xf8, 0x42, 0x44, 0x00, 0x13,
   0x11, 0x02, 0xcd, 0xb0, 0x10, 0x9f, 0x13, 0x95, 0x48, 0xe0, 0x4b, 0x53, 0x44, 0x09, 0x93, 0xbf,
   0x02, 0xd8, 0x14, 0x01, 0x02, 0xd2, 0x18, 0x9a, 0x20, 0x10, 0x0b, 0x11, 0x01, 0x13, 0xe2, 0x34,
   0xec, 0x14, 0x51, 0xc2, 0x44, 0x45, 0x84, 0x39, 0x6c, 0xc3, 0xe5, 0x3b, 0x8f, 0x3f, 0x20, 0xd2,
   0x03, 0x4c, 0xc2, 0xb1, 0x02, 0x98, 0x24, 0x36, 0x03, 0x71, 0xf9, 0xc8, 0x6d, 0x5b, 0x44, 0x34,
   0x5c, 0xbe, 0xf3, 0xf8, 0x07, 0x32, 0x91, 0x48, 0x33, 0xf8, 0xc8, 0x6d, 0xdb, 0xc6, 0x33, 0x5c,
   0xbe, 0xf3, 0xf8, 0x88, 0xd1, 0x38, 0x11, 0x11, 0x22, 0x93, 0x51, 0x50, 0xc3, 0xe5, 0x3b, 0x8f,
   0x8f, 0x34, 0xd2, 0x04, 0x34, 0x02, 0x21, 0x76, 0x3e, 0x72, 0xdb, 0x36, 0x71, 0x0d, 0x97, 0xef,
   0x3c, 0x3e, 0xd2, 0x48, 0x13, 0xd0, 0x08, 0x84, 0xd8, 0x0c, 0xc4, 0xe5, 0x23, 0xb7, 0x6d, 0x16,
   0xdc, 0x70, 0xf9, 0xce, 0xe3, 0x3b, 0x41, 0x42, 0x08, 0xd3, 0x0a, 0x60, 0x1d, 0x12, 0x11, 0xc2,
   0x84, 0x38, 0x8d, 0x5f, 0xdc, 0xb6, 0x5d, 0x64, 0xc3, 0xe5, 0x3b, 0x8f, 0xef, 0x04, 0x09, 0x21,
   0x4c, 0x2b, 0x80, 0xa1, 0x11, 0x62, 0x20, 0x8d, 0x5f, 0xdc, 0xb6, 0x49, 0x60, 0xc3, 0xe5, 0x3b,
   0x8f, 0xff, 0x44, 0x08, 0x83, 0x4c, 0x48, 0x45, 0x88, 0xcd, 0x40, 0x5c, 0x3e, 0x72, 0xdb, 0x06,
   0x81, 0x0d, 0x97, 0xef, 0x3c, 0x7e, 0x04, 0x58, 0x1b, 0x55, 0x14, 0x44, 0xc4, 0x4e, 0x4e, 0x44,
   0xf8, 0xc8, 0x6d, 0x5b, 0x45, 0x35, 0x5c, 0xbe, 0xf3, 0xf8, 0x11, 0x80, 0xb5, 0x1c, 0x15, 0x45,
   0x44, 0x33, 0xf9, 0xc5, 0x6d, 0x1b, 0x07, 0x18, 0x0c, 0x97, 0xef, 0x3c, 0x7e, 0x44, 0x3c, 0x4e,
   0x34, 0x85, 0xc8, 0xe4, 0x4b, 0x53, 0x44, 0x09, 0x93, 0xbf, 0x4e, 0x8f, 0x36, 0x4d, 0x11, 0x12,
   0xd8, 0x03, 0x18, 0x0c, 0x97, 0xef, 0x3c, 0xfe, 0x14, 0x01, 0x02, 0xb1, 0x02, 0x98, 0x2f, 0x4d,
   0x11, 0x25, 0x4c, 0xfe, 0x3a, 0x3d, 0x29, 0x80, 0x2d, 0x0e, 0x30, 0x18, 0xc6, 0x36, 0x5c, 0xbe,
   0xf3, 0xf8, 0x96, 0x13, 0x2d, 0xc3, 0x0a, 0x60, 0x1d, 0x12, 0x11, 0xc2, 0x84, 0x38, 0x8d, 0x5f,
   0xdc, 0xb6, 0x65, 0x60, 0xc3, 0xe5, 0x3b, 0x8f, 0x6f, 0x39, 0xd1, 0x32, 0xac, 0x00, 0x86, 0x46,
   0x88, 0x81, 0x34, 0x7e, 0x71, 0xdb, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00, 0x77, 0x00, 0x00, 0x00,
   0x13, 0x04, 0x43, 0x2c, 0x10, 0x00, 0x00, 0x00, 0x0d, 0x00, 0x00, 0x00, 0x04, 0x28, 0x60, 0x81,
   0x19, 0x80, 0x12, 0x15, 0x28, 0xbb, 0x1a, 0x28, 0x5d, 0x81, 0xc2, 0x14, 0xa0, 0xcf, 0x08, 0x40,
   0x09, 0x50, 0x61, 0x8c, 0x00, 0x04, 0x41, 0x10, 0xfd, 0xc6, 0x08, 0xde, 0x99, 0x34, 0xd1, 0x6e,
   0x8c, 0x00, 0x04, 0x41, 0x10, 0xff, 0xc6, 0x08, 0x74, 0xd6, 0x9c, 0xd3, 0x6f, 0x04, 0x00, 0x00,
   0x34, 0x0a, 0x81, 0x41, 0xa3, 0x30, 0x18, 0x34, 0x0a, 0x86, 0x31, 0x13, 0xe1, 0x00, 0x63, 0x30,
   0x0a, 0x23, 0x06, 0x06, 0x00, 0x82, 0x60, 0xb0, 0x07, 0x68, 0x20, 0x09, 0x23, 0x06, 0x06, 0x00,
   0x82, 0x60, 0x00, 0x06, 0x7a, 0x10, 0x31, 0x23, 0x06, 0x06, 0x00, 0x82, 0x60, 0x00, 0x06, 0x7b,
   0x20, 0x31, 0x27, 0x14, 0xca, 0x02, 0x05, 0x3e, 0x16, 0x38, 0xf2, 0x39, 0xa2, 0x50, 0x16, 0x34,
   0xf0, 0xb1, 0x20, 0x92, 0xcf, 0x76, 0x10, 0x4a, 0x1a, 0xa4, 0x41, 0x1a, 0x6c, 0x07, 0xb1, 0xa8,
   0x81, 0x1a, 0xb8, 0xc1, 0xb0, 0x01, 0x11, 0xac, 0xc1, 0x00, 0x6c, 0x07, 0xc1, 0xac, 0xc1, 0x1a,
   0xa8, 0xc1, 0xb0, 0x01, 0x11, 0xb0, 0xc1, 0x00, 0x6c, 0x07, 0xd1, 0xb0, 0x01, 0x1b, 0xbc, 0xc1,
   0xb0, 0x01, 0x11, 0xb4, 0xc1, 0x00, 0x6c, 0x07, 0xe1, 0xb4, 0x41, 0x1b, 0xa8, 0xc1, 0xb0, 0x01,
   0x11, 0xb8, 0xc1, 0x00, 0x6c, 0x07, 0xf1, 0xb8, 0x81, 0x1b, 0xa4, 0xc1, 0xb0, 0x01, 0x11, 0xbc,
   0xc1, 0x00, 0x6c, 0x07, 0x01, 0xbd, 0xc1, 0x1b, 0xc0, 0xc1, 0xb0, 0x01, 0x11, 0xc0, 0xc1, 0x00,
   0x6c, 0x07, 0x11, 0xc1, 0x01, 0x1c, 0xa0, 0xc1, 0xb0, 0x01, 0x11, 0xc4, 0xc1, 0x00, 0x0c, 0x1b,
   0x10, 0xc8, 0x37, 0x00, 0xdb, 0x31, 0x48, 0x71, 0x50, 0x07, 0xc3, 0x06, 0x44, 0x20, 0x07, 0x03,
   0x30, 0x62, 0x70, 0x00, 0x20, 0x08, 0x06, 0x79, 0xb0, 0x07, 0x61, 0x20, 0xc9, 0xc1, 0x68, 0x42,
   0x00, 0x8c, 0x18, 0x1c, 0x00, 0x08, 0x82, 0x81, 0x1d, 0xf8, 0xc1, 0x18, 0x50, 0x74, 0x30, 0x9a,
   0x10, 0x04, 0xa3, 0x09, 0x82, 0x30, 0x62, 0x60, 0x00, 0x20, 0x08, 0x06, 0x7f, 0xd0, 0x07, 0x69,
   0xb0, 0x8d, 0x18, 0x50, 0x08, 0x08, 0x82, 0x01, 0x19, 0xc0, 0x42, 0x19, 0x04, 0xc2, 0x80, 0x07,
   0x7c, 0x80, 0x07, 0x13, 0xd4, 0x81, 0x41, 0xd7, 0x7d, 0x45, 0x56, 0x56, 0x1d, 0x5c, 0x05, 0x18,
   0x54, 0xd0, 0x07, 0x37, 0x4b, 0x10, 0x0c, 0x54, 0x00, 0xf6, 0x00, 0x2c, 0xc1, 0x76, 0x10, 0x1d,
   0x1f, 0xf0, 0x41, 0x40, 0x01, 0x60, 0xd4, 0x40, 0xc0, 0x88, 0x81, 0x01, 0x80, 0x20, 0x18, 0x84,
   0x02, 0x29, 0xc4, 0x81, 0x18, 0x8c, 0x18, 0x38, 0x00, 0x08, 0x82, 0x81, 0x19, 0xdc, 0x02, 0x1b,
   0x04, 0x02, 0x28, 0x0c, 0x71, 0x10, 0x07, 0x71, 0xa0, 0x06, 0x7d, 0x60, 0x05, 0x29, 0xc0, 0x60,
   0xb8, 0x21, 0x18, 0x05, 0x30, 0x98, 0x65, 0x10, 0x82, 0x00, 0x03, 0x62, 0x00, 0x00, 0x00, 0x00,
   0x0d, 0x00, 0x00, 0x00, 0x5b, 0x86, 0x27, 0x00, 0x87, 0x2d, 0x43, 0x14, 0x80, 0xc3, 0x96, 0x61,
   0x0a, 0xc0, 0x61, 0xcb, 0x50, 0x05, 0xe0, 0xb0, 0x65, 0xb8, 0x02, 0x70, 0xd8, 0x32, 0x64, 0x01,
   0x38, 0x6c, 0x19, 0xb6, 0x00, 0x1c, 0xb6, 0x0c, 0x5c, 0x00, 0x0e, 0x5b, 0x06, 0x2f, 0x00, 0x87,
   0x2d, 0x03, 0x1b, 0x04, 0xe0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00,
   0x1c, 0x00, 0x00, 0x00, 0x13, 0x04, 0xc1, 0x76, 0x10, 0xc1, 0xf3, 0x3c, 0xc3, 0x06, 0x44, 0x00,
   0x0d, 0xc0, 0x76, 0x10, 0x02, 0x04, 0x51, 0xc3, 0x06, 0x44, 0x10, 0x0d, 0xc0, 0x76, 0x10, 0x43,
   0x14, 0x41, 0xc3, 0x06, 0x44, 0x20, 0x0d, 0xc0, 0x76, 0x10, 0x84, 0x24, 0x55, 0xc3, 0x06, 0x44,
   0x30, 0x0d, 0xc0, 0x76, 0x10, 0xc5, 0x34, 0x41, 0xc3, 0x06, 0x44, 0x40, 0x0d, 0xc0, 0x76, 0x10,
   0x06, 0x45, 0x3d, 0xc3, 0x06, 0x44, 0x50, 0x0d, 0xc0, 0x76, 0x10, 0x47, 0x55, 0x59, 0xc3, 0x06,
   0x44, 0x60, 0x0d, 0xc0, 0x76, 0x10, 0x88, 0x65, 0x39, 0xc3, 0x06, 0x44, 0x70, 0x0d, 0x00, 0x86,
   0x03, 0x01, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x56, 0x73, 0x3c, 0x00, 0xb6, 0x38, 0xc0, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x13, 0x04, 0x41, 0x2c,
   0x10, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x04, 0x28, 0xff, 0x01, 0x00, 0x00, 0x00, 0x00,
   0xdb, 0x41, 0x08, 0x10, 0x04, 0x0d, 0x1b, 0x10, 0x41, 0x34, 0x00, 0xdb, 0x41, 0x0c, 0x51, 0x54,
   0x0d, 0x1b, 0x10, 0xc1, 0x30, 0x00, 0xdb, 0x41, 0x10, 0x92, 0x14, 0x0d, 0x1b, 0x10, 0xc1, 0x34,
   0x00, 0xdb, 0x41, 0x14, 0xd3, 0x64, 0x0d, 0x1b, 0x10, 0x01, 0x35, 0x00, 0xdb, 0x41, 0x18, 0x14,
   0x15, 0x0d, 0x1b, 0x10, 0x41, 0x35, 0x00, 0xdb, 0x41, 0x1c, 0x55, 0x05, 0x0d, 0x1b, 0x10, 0x81,
   0x35, 0x00, 0xdb, 0x41, 0x20, 0x96, 0x75, 0x0d, 0x1b, 0x10, 0xc1, 0x35, 0x00, 0xdb, 0x41, 0x24,
   0xd7, 0xf5, 0x0c, 0x1b, 0x10, 0x01, 0x36, 0x00, 0x18, 0x0e, 0x04, 0x00, 0x02, 0x00, 0x00, 0x00,
   0x56, 0x73, 0x3c, 0x00, 0xb6, 0x38, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00,
   0xca, 0x00, 0x00, 0x00, 0x13, 0x04, 0x43, 0x2c, 0x10, 0x00, 0x00, 0x00, 0x11, 0x00, 0x00, 0x00,
   0x04, 0x28, 0x53, 0x81, 0x42, 0x15, 0x28, 0x60, 0x81, 0xa2, 0x15, 0x28, 0x4d, 0x81, 0xe2, 0x14,
   0x28, 0x61, 0x81, 0xb2, 0x2b, 0xa2, 0xf2, 0x14, 0xa8, 0x81, 0xd2, 0x15, 0x28, 0xff, 0x81, 0xf2,
   0x15, 0x28, 0xff, 0xff, 0x03, 0xfa, 0x14, 0x41, 0x09, 0x8c, 0x00, 0x50, 0x61, 0x8c, 0x00, 0x04,
   0x41, 0x98, 0x0d, 0x83, 0x31, 0x02, 0x10, 0x04, 0x41, 0xfc, 0x1b, 0x23, 0x78, 0x67, 0xd2, 0x44,
   0xbb, 0x11, 0x00, 0x00, 0xa4, 0x0a, 0x88, 0x31, 0x13, 0xe1, 0x00, 0x63, 0x30, 0x0a, 0x33, 0x11,
   0x1b, 0x30, 0x06, 0xa3, 0x30, 0x62, 0x60, 0x00, 0x20, 0x08, 0x06, 0x7d, 0x00, 0x07, 0xd7, 0x30,
   0x62, 0x50, 0x00, 0x20, 0x08, 0x06, 0x68, 0xd0, 0x07, 0xd6, 0x88, 0x41, 0x01, 0x80, 0x20, 0x18,
   0xa0, 0xc1, 0x1f, 0x58, 0x23, 0x06, 0x05, 0x00, 0x82, 0x60, 0x80, 0x06, 0xa1, 0x60, 0x8d, 0x18,
   0x1c, 0x00, 0x08, 0x82, 0x81, 0x1d, 0xdc, 0x81, 0x45, 0xb4, 0xc1, 0x68, 0x42, 0x00, 0x0c, 0x37,
   0x04, 0x17, 0x18, 0x5c, 0x00, 0x88, 0x11, 0x83, 0x02, 0x00, 0x41, 0x30, 0x50, 0x83, 0x51, 0xf0,
   0x46, 0x0c, 0x0a, 0x00, 0x04, 0xc1, 0x00, 0x0d, 0x50, 0x21, 0xab, 0xa2, 0x0e, 0xae, 0x02, 0x61,
   0xb7, 0x63, 0x38, 0x83, 0x3a, 0xc8, 0x03, 0x0a, 0x00, 0x63, 0xb8, 0x21, 0xb8, 0x03, 0x30, 0x98,
   0x65, 0x08, 0x84, 0x80, 0x7e, 0x21, 0x30, 0xb6, 0x83, 0x90, 0xf2, 0x20, 0x0f, 0xf2, 0x60, 0x3b,
   0x88, 0x49, 0x0f, 0xf4, 0xc0, 0x0f, 0x86, 0x0d, 0x88, 0x60, 0x0f, 0x06, 0x60, 0x3b, 0x08, 0x6a,
   0x0f, 0xf6, 0x40, 0x0f, 0x86, 0x0d, 0x88, 0x80, 0x0f, 0x06, 0x60, 0x3b, 0x88, 0x8a, 0x0f, 0xf8,
   0xe0, 0x0f, 0x86, 0x0d, 0x88, 0xa0, 0x0f, 0x06, 0x60, 0x3b, 0x08, 0xab, 0x0f, 0xfa, 0x40, 0x0f,
   0x86, 0x0d, 0x88, 0xc0, 0x0f, 0x06, 0x60, 0x3b, 0x88, 0xcb, 0x0f, 0xfc, 0x20, 0x0f, 0x86, 0x0d,
   0x88, 0xe0, 0x0f, 0x06, 0x60, 0x3b, 0x08, 0xec, 0x0f, 0xfe, 0x00, 0x14, 0x86, 0x0d, 0x88, 0x00,
   0x14, 0x06, 0x60, 0x3b, 0x88, 0x0c, 0x14, 0x40, 0x01, 0x0f, 0x86, 0x0d, 0x88, 0x20, 0x14, 0x06,
   0x60, 0xd8, 0x80, 0x40, 0xce, 0x60, 0x00, 0xb6, 0x63, 0xd0, 0x42, 0xa1, 0x14, 0x86, 0x0d, 0x88,
   0xc0, 0x14, 0x06, 0x60, 0xc4, 0xc0, 0x00, 0x40, 0x10, 0x0c, 0xd8, 0x00, 0x16, 0xe4, 0x20, 0x0c,
   0x46, 0x0c, 0x0c, 0x00, 0x04, 0xc1, 0x80, 0x0d, 0x62, 0x61, 0x0e, 0xc6, 0x60, 0xc4, 0xc0, 0x00,
   0x40, 0x10, 0x0c, 0xd8, 0x40, 0x16, 0xe8, 0xa0, 0x0c, 0x46, 0x0c, 0x0c, 0x00, 0x04, 0xc1, 0x80,
   0x0d, 0x68, 0x81, 0x0e, 0xc8, 0x60, 0xc4, 0xc0, 0x00, 0x40, 0x10, 0x0c, 0xd8, 0xa0, 0x16, 0xea,
   0xc0, 0x0c, 0x46, 0x0c, 0x0c, 0x00, 0x04, 0xc1, 0x80, 0x0d, 0x6c, 0xc1, 0x0e, 0xd0, 0x60, 0xc4,
   0xa0, 0x00, 0x40, 0x10, 0x0c, 0xd4, 0x40, 0x17, 0xea, 0xc0, 0x02, 0x42, 0x3e, 0x26, 0x10, 0xf2,
   0xb1, 0x81, 0x90, 0x8f, 0x0d, 0x0a, 0x7c, 0x6c, 0x50, 0xe0, 0x63, 0x83, 0x02, 0x9f, 0x11, 0x03,
   0x03, 0x00, 0x41, 0x30, 0xf8, 0x83, 0x5a, 0xe8, 0x83, 0x6b, 0xc4, 0x80, 0x42, 0x40, 0x10, 0x0c,
   0xc8, 0x00, 0x1d, 0xea, 0x20, 0x80, 0x05, 0x3a, 0x80, 0x05, 0x5a, 0xa0, 0x05, 0x62, 0x10, 0xd8,
   0x60, 0x0d, 0xd6, 0xa0, 0x0d, 0xdc, 0x20, 0x0d, 0xf6, 0x66, 0x40, 0x03, 0x58, 0x80, 0x85, 0x61,
   0x03, 0x22, 0x38, 0x83, 0x01, 0x18, 0x31, 0x38, 0x12, 0x10, 0x04, 0x03, 0x37, 0xf0, 0x05, 0x3a,
   0x88, 0x85, 0x34, 0xa0, 0x00, 0x30, 0x2a, 0x80, 0x85, 0xa3, 0x0c, 0x30, 0x2a, 0xb0, 0x03, 0xad,
   0x60, 0xd8, 0x59, 0x02, 0x61, 0xa0, 0x02, 0x10, 0x02, 0xb6, 0x00, 0xb6, 0x83, 0x48, 0x85, 0x5b,
   0xb8, 0x85, 0x5b, 0x18, 0x36, 0x20, 0x02, 0x5e, 0x18, 0x80, 0xed, 0x20, 0x54, 0x01, 0x17, 0x70,
   0x81, 0x17, 0x86, 0x0d, 0x88, 0xe0, 0x0d, 0x06, 0x60, 0x3b, 0x88, 0x55, 0xc8, 0x85, 0x5c, 0xc0,
   0x85, 0x61, 0x03, 0x22, 0x78, 0x83, 0x01, 0xd8, 0x0e, 0x82, 0x15, 0x74, 0x41, 0x17, 0x7a, 0x61,
   0xd8, 0x80, 0x08, 0xde, 0x60, 0x00, 0xb6, 0x83, 0x68, 0x85, 0x5d, 0xd8, 0x05, 0x5c, 0x18, 0x36,
   0x20, 0x02, 0x36, 0x18, 0x80, 0xed, 0x20, 0x5c, 0x81, 0x17, 0x78, 0xe1, 0x16, 0x2e, 0x38, 0xee,
   0xb0, 0x01, 0x11, 0xb4, 0xc1, 0x00, 0x6c, 0x07, 0x01, 0x0b, 0xbe, 0xe0, 0x0b, 0xbf, 0x30, 0x6c,
   0x40, 0x04, 0x6b, 0x30, 0x00, 0xdb, 0x41, 0xc4, 0xc2, 0x2f, 0xfc, 0xc2, 0x2d, 0x0c, 0x1b, 0x10,
   0x81, 0x32, 0x00, 0x18, 0x0e, 0x04, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x66, 0x63, 0x00, 0xd3,
   0x14, 0x21, 0x81, 0xd5, 0x1c, 0x0f, 0x80, 0x2d, 0x0e, 0x30, 0x00, 0x00, 0x01, 0x31, 0x00, 0x00,
   0x1d, 0x00, 0x00, 0x00, 0x5b, 0x06, 0x28, 0x00, 0x87, 0x2d, 0x83, 0x15, 0x80, 0xc3, 0x96, 0x01,
   0x0b, 0xc0, 0x61, 0xcb, 0xa0, 0x05, 0xe0, 0xb0, 0x65, 0xe0, 0x02, 0x70, 0xd8, 0x32, 0x78, 0x01,
   0x38, 0x6c, 0x19, 0xc0, 0x20, 0x00, 0x87, 0x2d, 0x83, 0x18, 0x04, 0xe0, 0xb0, 0x65, 0x18, 0x83,
   0x00, 0x1c, 0xb6, 0x0c, 0x65, 0x10, 0x80, 0xc3, 0x96, 0xc1, 0x0e, 0x02, 0x70, 0xd8, 0x32, 0xe0,
   0x41, 0x00, 0x0e, 0x5b, 0x06, 0x3d, 0x08, 0xc0, 0x61, 0xcb, 0x00, 0x0a, 0x01, 0x38, 0x6c, 0x19,
   0x44, 0x21, 0x00, 0x87, 0x2d, 0x03, 0x29, 0x04, 0xe0, 0xb0, 0x65, 0x30, 0x85, 0x00, 0x1c, 0xb6,
   0x0c, 0xa8, 0x10, 0x80, 0xc3, 0x96, 0x61, 0x15, 0x02, 0x70, 0xd8, 0x32, 0xb4, 0x42, 0x00, 0x0e,
   0x5b, 0x86, 0x57, 0x08, 0xc0, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00,
   0x42, 0x00, 0x00, 0x00, 0x13, 0x04, 0x41, 0x2c, 0x10, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00,
   0x04, 0x28, 0x60, 0x81, 0xd2, 0x14, 0x28, 0x4e, 0x81, 0x12, 0x16, 0x28, 0xbb, 0x22, 0x2a, 0x5a,
   0x81, 0xf2, 0x14, 0x00, 0xc4, 0x07, 0x88, 0x31, 0x62, 0x60, 0x00, 0x20, 0x08, 0x06, 0x7d, 0x00,
   0x06, 0x49, 0x30, 0x62, 0x50, 0x00, 0x20, 0x08, 0x06, 0x68, 0xd0, 0x06, 0xc9, 0x88, 0x41, 0x01,
   0x80, 0x20, 0x18, 0xa0, 0xc1, 0x1b, 0x24, 0x23, 0x06, 0x05, 0x00, 0x82, 0x60, 0x80, 0x06, 0x71,
   0x90, 0x8c, 0x18, 0x1c, 0x00, 0x08, 0x82, 0x81, 0x1d, 0x9c, 0x41, 0x42, 0x74, 0xa3, 0x09, 0x01,
   0x30, 0xdc, 0x10, 0x28, 0x60, 0x70, 0x01, 0x20, 0x46, 0x0c, 0x0a, 0x00, 0x04, 0xc1, 0x40, 0x0d,
   0xe6, 0x60, 0x19, 0x31, 0x28, 0x00, 0x10, 0x04, 0x03, 0x34, 0xc0, 0x83, 0xa5, 0x8a, 0x32, 0xb8,
   0x0a, 0x84, 0xdd, 0x0e, 0xe2, 0x2a, 0x83, 0x32, 0x28, 0x83, 0x61, 0x03, 0x22, 0x50, 0x83, 0x01,
   0xd8, 0x0e, 0x02, 0x33, 0x03, 0x33, 0x50, 0x83, 0x61, 0x03, 0x22, 0x68, 0x06, 0x60, 0x3b, 0x88,
   0xec, 0x0c, 0xce, 0xc0, 0x0c, 0x86, 0x0d, 0x88, 0xa0, 0x19, 0x80, 0xed, 0x20, 0x34, 0x34, 0x40,
   0x83, 0x35, 0x18, 0x36, 0x20, 0x82, 0x66, 0x00, 0xb6, 0x83, 0xd8, 0xd2, 0x20, 0x0d, 0xcc, 0x60,
   0xd8, 0x80, 0x08, 0x94, 0x01, 0xd8, 0x0e, 0x82, 0x53, 0x03, 0x35, 0x28, 0x83, 0x0b, 0x8e, 0x3b,
   0x6c, 0x40, 0x04, 0xcb, 0x00, 0x6c, 0x07, 0xe1, 0xb1, 0x01, 0x1b, 0xb4, 0xc1, 0xb0, 0x01, 0x11,
   0x24, 0x03, 0xb0, 0x1d, 0xc4, 0xd7, 0x06, 0x6d, 0x50, 0x06, 0xc3, 0x06, 0x44, 0xe0, 0x06, 0x03,
   0x80, 0xe1, 0x40, 0x00, 0x04, 0x00, 0x00, 0x00, 0x66, 0x63, 0x00, 0xd3, 0x14, 0x21, 0x81, 0xd5,
   0x1c, 0x0f, 0x80, 0x2d, 0x0e, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00,
   0x40, 0x00, 0x00, 0x00, 0x13, 0x04, 0x43, 0x2c, 0x10, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
   0x04, 0x28, 0x4d, 0x81, 0xb2, 0x15, 0x00, 0x00, 0xdb, 0x41, 0x10, 0x92, 0x24, 0x51, 0x00, 0x18,
   0xdb, 0x41, 0x18, 0x14, 0x85, 0x51, 0x00, 0x18, 0xdb, 0x41, 0x20, 0x96, 0x55, 0x51, 0x00, 0x18,
   0xdb, 0x41, 0x28, 0x18, 0xb6, 0x51, 0x00, 0x18, 0xdb, 0x41, 0x30, 0x9a, 0x76, 0x51, 0x00, 0x18,
   0xdb, 0x41, 0x38, 0x1c, 0x77, 0x51, 0x00, 0x18, 0xdb, 0x41, 0x40, 0x9e, 0xf7, 0x51, 0x00, 0x18,
   0xdb, 0x41, 0x48, 0x60, 0x00, 0x06, 0x18, 0x05, 0x80, 0xb1, 0x1d, 0x03, 0x25, 0x06, 0x66, 0x40,
   0x01, 0x60, 0x8c, 0x18, 0x14, 0x00, 0x08, 0x82, 0x01, 0x1a, 0xdc, 0x01, 0x35, 0xdc, 0x10, 0x6c,
   0x60, 0x30, 0xcb, 0x10, 0x08, 0xc1, 0xb0, 0x01, 0x41, 0x4d, 0x03, 0x30, 0x6c, 0x40, 0x48, 0xd1,
   0x00, 0x0c, 0x1b, 0x10, 0xd0, 0x33, 0x00, 0xc3, 0x06, 0x84, 0xd3, 0x0c, 0xc0, 0xb0, 0x01, 0xc1,
   0x2c, 0x03, 0x30, 0x6c, 0x40, 0x28, 0xc9, 0x00, 0x0c, 0x1b, 0x10, 0xc8, 0x31, 0x00, 0xc3, 0x06,
   0x84, 0x51, 0x0c, 0xc0, 0xb0, 0x01, 0x41, 0x0c, 0x03, 0x30, 0x62, 0x50, 0x00, 0x20, 0x08, 0x06,
   0x70, 0x20, 0x07, 0x95, 0x0e, 0x1b, 0x10, 0xd4, 0x34, 0x00, 0xc3, 0x06, 0x84, 0x14, 0x0d, 0xc0,
   0xb0, 0x01, 0x01, 0x3d, 0x03, 0x30, 0x6c, 0x40, 0x38, 0xcd, 0x00, 0x0c, 0x1b, 0x10, 0xcc, 0x32,
   0x00, 0xc3, 0x06, 0x84, 0x92, 0x0c, 0xc0, 0xb0, 0x01, 0x81, 0x1c, 0x03, 0x30, 0x6c, 0x40, 0x18,
   0xc5, 0x00, 0x0c, 0x1b, 0x10, 0xc4, 0x30, 0x00, 0x18, 0x0e, 0x04, 0x00, 0x04, 0x00, 0x00, 0x00,
   0x66, 0x63, 0x00, 0xd3, 0x14, 0x21, 0x81, 0xd5, 0x1c, 0x0f, 0x80, 0x2d, 0x0e, 0x30, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00, 0x42, 0x00, 0x00, 0x00, 0x13, 0x04, 0x41, 0x2c,
   0x10, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x04, 0x28, 0x60, 0x81, 0xd2, 0x14, 0x28, 0x4e,
   0x81, 0x12, 0x16, 0x28, 0xbb, 0x22, 0x2a, 0x5a, 0x81, 0xf2, 0x14, 0x00, 0xc4, 0x07, 0x88, 0x31,
   0x62, 0x60, 0x00, 0x20, 0x08, 0x06, 0x7d, 0x00, 0x06, 0x49, 0x30, 0x62, 0x50, 0x00, 0x20, 0x08,
   0x06, 0x68, 0xd0, 0x06, 0xc9, 0x88, 0x41, 0x01, 0x80, 0x20, 0x18, 0xa0, 0xc1, 0x1b, 0x24, 0x23,
   0x06, 0x05, 0x00, 0x82, 0x60, 0x80, 0x06, 0x71, 0x90, 0x8c, 0x18, 0x1c, 0x00, 0x08, 0x82, 0x81,
   0x1d, 0x9c, 0x41, 0x42, 0x74, 0xa3, 0x09, 0x01, 0x30, 0xdc, 0x10, 0x28, 0x60, 0x70, 0x01, 0x20,
   0x46, 0x0c, 0x0a, 0x00, 0x04, 0xc1, 0x40, 0x0d, 0xe6, 0x60, 0x19, 0x31, 0x28, 0x00, 0x10, 0x04,
   0x03, 0x34, 0xc0, 0x83, 0xa5, 0x8a, 0x32, 0xb8, 0x0a, 0x84, 0xdd, 0x0e, 0xe2, 0x2a, 0x83, 0x32,
   0x28, 0x83, 0x61, 0x03, 0x22, 0x50, 0x83, 0x01, 0xd8, 0x0e, 0x02, 0x33, 0x03, 0x33, 0x50, 0x83,
   0x61, 0x03, 0x22, 0x68, 0x06, 0x60, 0x3b, 0x88, 0xec, 0x0c, 0xce, 0xc0, 0x0c, 0x86, 0x0d, 0x88,
   0xa0, 0x19, 0x80, 0xed, 0x20, 0x34, 0x34, 0x40, 0x83, 0x35, 0x18, 0x36, 0x20, 0x82, 0x66, 0x00,
   0xb6, 0x83, 0xd8, 0xd2, 0x20, 0x0d, 0xcc, 0x60, 0xd8, 0x80, 0x08, 0x94, 0x01, 0xd8, 0x0e, 0x82,
   0x53, 0x03, 0x35, 0x28, 0x83, 0x0b, 0x8e, 0x3b, 0x6c, 0x40, 0x04, 0xcb, 0x00, 0x6c, 0x07, 0xe1,
   0xb1, 0x01, 0x1b, 0xb4, 0xc1, 0xb0, 0x01, 0x11, 0x24, 0x03, 0xb0, 0x1d, 0xc4, 0xd7, 0x06, 0x6d,
   0x50, 0x06, 0xc3, 0x06, 0x44, 0xe0, 0x06, 0x03, 0x80, 0xe1, 0x40, 0x00, 0x04, 0x00, 0x00, 0x00,
   0x66, 0x63, 0x00, 0xd3, 0x14, 0x21, 0x81, 0xd5, 0x1c, 0x0f, 0x80, 0x2d, 0x0e, 0x30, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x13, 0x04, 0x41, 0x2c,
   0x10, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x04, 0x28, 0x55, 0x81, 0x62, 0x15, 0x28, 0x5e,
   0x01, 0xfa, 0x14, 0x01, 0x49, 0x46, 0x00, 0xa8, 0x30, 0x46, 0x00, 0x82, 0x20, 0x88, 0xfe, 0x02,
   0x00, 0x00, 0x00, 0x00, 0x33, 0x11, 0x17, 0x30, 0x06, 0xa3, 0x30, 0x62, 0x60, 0x00, 0x20, 0x08,
   0x06, 0x6c, 0x50, 0x06, 0x07, 0x61, 0x43, 0x10, 0x9f, 0x11, 0x03, 0x03, 0x00, 0x41, 0x30, 0x60,
   0x03, 0x34, 0x40, 0x0c, 0x13, 0x02, 0xfa, 0xec, 0xcb, 0x50, 0x64, 0xd9, 0xb0, 0x01, 0x11, 0x20,
   0x03, 0x30, 0x62, 0x80, 0x28, 0x20, 0x08, 0x06, 0x73, 0x50, 0x06, 0x8a, 0x50, 0x19, 0x18, 0x10,
   0x03, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x5b, 0x06, 0x23, 0x08, 0x07, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00, 0x42, 0x00, 0x00, 0x00, 0x13, 0x04, 0x41, 0x2c,
   0x10, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x04, 0x28, 0x60, 0x81, 0xd2, 0x14, 0x28, 0x4e,
   0x81, 0x12, 0x16, 0x28, 0xbb, 0x22, 0x2a, 0x5a, 0x81, 0xf2, 0x14, 0x00, 0xc4, 0x07, 0x88, 0x31,
   0x62, 0x60, 0x00, 0x20, 0x08, 0x06, 0x7d, 0x00, 0x06, 0x49, 0x30, 0x62, 0x50, 0x00, 0x20, 0x08,
   0x06, 0x68, 0xd0, 0x06, 0xc9, 0x88, 0x41, 0x01, 0x80, 0x20, 0x18, 0xa0, 0xc1, 0x1b, 0x24, 0x23,
   0x06, 0x05, 0x00, 0x82, 0x60, 0x80, 0x06, 0x71, 0x90, 0x8c, 0x18, 0x1c, 0x00, 0x08, 0x82, 0x81,
   0x1d, 0x9c, 0x41, 0x42, 0x74, 0xa3, 0x09, 0x01, 0x30, 0xdc, 0x10, 0x28, 0x60, 0x70, 0x01, 0x20,
   0x46, 0x0c, 0x0a, 0x00, 0x04, 0xc1, 0x40, 0x0d, 0xe6, 0x60, 0x19, 0x31, 0x28, 0x00, 0x10, 0x04,
   0x03, 0x34, 0xc0, 0x83, 0xa5, 0x8a, 0x32, 0xb8, 0x0a, 0x84, 0xdd, 0x0e, 0xe2, 0x2a, 0x83, 0x32,
   0x28, 0x83, 0x61, 0x03, 0x22, 0x28, 0x83, 0x01, 0xd8, 0x0e, 0x02, 0x33, 0x03, 0x33, 0x50, 0x83,
   0x61, 0x03, 0x22, 0x68, 0x06, 0x60, 0x3b, 0x88, 0xec, 0x0c, 0xce, 0xc0, 0x0c, 0x86, 0x0d, 0x88,
   0xa0, 0x19, 0x80, 0xed, 0x20, 0x34, 0x34, 0x40, 0x83, 0x35, 0x18, 0x36, 0x20, 0x82, 0x66, 0x00,
   0xb6, 0x83, 0xd8, 0xd2, 0x20, 0x0d, 0xcc, 0x60, 0xd8, 0x80, 0x08, 0x94, 0x01, 0xd8, 0x0e, 0x82,
   0x53, 0x03, 0x35, 0x28, 0x83, 0x0b, 0x8e, 0x3b, 0x6c, 0x40, 0x04, 0xcb, 0x00, 0x6c, 0x07, 0xe1,
   0xb1, 0x01, 0x1b, 0xb4, 0xc1, 0xb0, 0x01, 0x11, 0x24, 0x03, 0xb0, 0x1d, 0xc4, 0xd7, 0x06, 0x6d,
   0x50, 0x06, 0xc3, 0x06, 0x44, 0xe0, 0x06, 0x03, 0x80, 0xe1, 0x40, 0x00, 0x04, 0x00, 0x00, 0x00,
   0x66, 0x63, 0x00, 0xd3, 0x14, 0x21, 0x81, 0xd5, 0x1c, 0x0f, 0x80, 0x2d, 0x0e, 0x30, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00, 0x13, 0x04, 0xc1, 0xde,
   0x0c, 0xc1, 0xf3, 0x50, 0x00, 0x18, 0x15, 0x54, 0x57, 0x81, 0xb5, 0xc3, 0x06, 0x04, 0x11, 0x0c,
   0x00, 0x86, 0x03, 0x01, 0x02, 0x00, 0x00, 0x00, 0x56, 0x43, 0x0c, 0xc0, 0x04, 0x00, 0x00, 0x00,
   0x01, 0x31, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x5b, 0x86, 0x20, 0x00, 0x87, 0x2d, 0x03, 0x11,
   0x80, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

/* 容器形态：D3D12DDI_DXIL_LIBRARY_DESC_0054 的 pDXILLibrary 指向容器开头，驱动从
 * 部分表里取 `DXIL` 部分（d3d12_dxil_program.h 的 d3d12_dxil_program_read）。本节按
 * 同一布局拼一个只含 `DXIL` 部分的容器：32 字节头（FourCC、16 字节摘要、主次版本、
 * 总大小、部分数）、4 字节的部分偏移表、8 字节的部分头（FourCC 与数据大小），其后是
 * DXIL 部分的数据。容器头的布局见 d3d12_pipeline_trace.h 的
 * d3d12_shader_code_read_info。 */
#define RTP_DXBC_HEADER_BYTES 32u
#define RTP_DXBC_PART_OFFSET_TABLE_BYTES 4u
#define RTP_DXBC_PART_HEADER_BYTES 8u
#define RTP_CONTAINER_BYTES                                                       (RTP_DXBC_HEADER_BYTES + RTP_DXBC_PART_OFFSET_TABLE_BYTES +                     RTP_DXBC_PART_HEADER_BYTES + sizeof(rtp_library))

static unsigned char rtp_container[RTP_CONTAINER_BYTES];

static void
put_u16(unsigned char *dst, unsigned value)
{
   const unsigned short v = (unsigned short)value;

   memcpy(dst, &v, sizeof(v));
}

static void
put_u32(unsigned char *dst, unsigned value)
{
   memcpy(dst, &value, sizeof(value));
}

static void
build_library_container(void)
{
   const unsigned part_offset = RTP_DXBC_HEADER_BYTES + 4u;
   const unsigned payload_size = (unsigned)sizeof(rtp_library);

   memset(rtp_container, 0, sizeof(rtp_container));
   put_u32(rtp_container, D3D12_DXBC_FOURCC);
   put_u16(rtp_container + 20, 1);
   put_u16(rtp_container + 22, 0);
   put_u32(rtp_container + 24, (unsigned)sizeof(rtp_container));
   put_u32(rtp_container + 28, 1);
   put_u32(rtp_container + 32, part_offset);
   put_u32(rtp_container + part_offset, D3D12_DXIL_FOURCC);
   put_u32(rtp_container + part_offset + 4, payload_size);
   memcpy(rtp_container + part_offset + 8, rtp_library, payload_size);
}

/* ---- 导出表的期望值 --------------------------------------------------------
 *
 * 未修饰名、修饰名与阶段（enum d3d12_rtso_stage）。阶段由翻译库按导出的着色器属性
 * 给出，本表的取值与翻译库对这份库的结果相同（tests/d3d12_shader_dxil_test.c 的
 * 同名表逐项核对过）。
 */
struct rtp_export_expected {
   const wchar_t *name;
   const wchar_t *mangled;
   enum d3d12_rtso_stage stage;
};

#define RTP_EXPORTS 9

static const struct rtp_export_expected rtp_exports[RTP_EXPORTS] = {
   { L"rtp_raygen", L"?rtp_raygen@@YAXXZ", D3D12_RTSO_STAGE_RAYGEN },
   { L"rtp_miss0", L"?rtp_miss0@@YAXURtpPayload@@@Z", D3D12_RTSO_STAGE_MISS },
   { L"rtp_miss1", L"?rtp_miss1@@YAXURtpPayload@@@Z", D3D12_RTSO_STAGE_MISS },
   { L"rtp_hg0_chit",
     L"?rtp_hg0_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
     D3D12_RTSO_STAGE_CLOSEST_HIT },
   { L"rtp_hg1_ahit",
     L"?rtp_hg1_ahit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
     D3D12_RTSO_STAGE_ANY_HIT },
   { L"rtp_hg1_chit",
     L"?rtp_hg1_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
     D3D12_RTSO_STAGE_CLOSEST_HIT },
   { L"rtp_hg2_isec", L"?rtp_hg2_isec@@YAXXZ", D3D12_RTSO_STAGE_INTERSECTION },
   { L"rtp_hg2_chit", L"?rtp_hg2_chit@@YAXURtpPayload@@URtpAttrib@@@Z",
     D3D12_RTSO_STAGE_CLOSEST_HIT },
   { L"rtp_call", L"?rtp_call@@YAXURtpCallData@@@Z", D3D12_RTSO_STAGE_CALLABLE },
};

/* 六个光追阶段的阶段位（VkShaderStageFlagBits 的取值），核对交下的阶段时用。 */
#define RTP_STAGE_BIT_RAY_GENERATION 0x100u
#define RTP_STAGE_BIT_ANY_HIT 0x200u
#define RTP_STAGE_BIT_CLOSEST_HIT 0x400u
#define RTP_STAGE_BIT_MISS 0x800u
#define RTP_STAGE_BIT_INTERSECTION 0x1000u
#define RTP_STAGE_BIT_CALLABLE 0x2000u

/* ---- 设备、表与根签名 ------------------------------------------------------ */

static struct d3d12_device *dev;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;

static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = dev;
   return h;
}

/* 运行时给的状态对象私有内存。对象只有固定头部，这里给足以外的余量，用例另核对
 * 私有内存的大小确实装得下。 */
static uint64_t state_object_mem[32];

/* 两个根签名的私有内存：全局与局部各一块，互不覆盖（翻译时要同时持有）。 */
#define RTP_RS_BYTES 8192

static union {
   unsigned char bytes[RTP_RS_BYTES];
   void *p;
   long long ll;
   double d;
} rs_global_mem;

static union {
   unsigned char bytes[RTP_RS_BYTES];
   void *p;
   long long ll;
   double d;
} rs_local_mem;

static D3D12DDI_HROOTSIGNATURE
make_global_rs_handle(void)
{
   D3D12DDI_HROOTSIGNATURE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = rs_global_mem.bytes;
   return h;
}

static D3D12DDI_HROOTSIGNATURE
make_local_rs_handle(void)
{
   D3D12DDI_HROOTSIGNATURE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = rs_local_mem.bytes;
   return h;
}

/* 第二个局部根签名的私有内存：一个状态对象里带两个局部根签名的用例要同时持有。 */
static union {
   unsigned char bytes[RTP_RS_BYTES];
   void *p;
   long long ll;
   double d;
} rs_local2_mem;

static D3D12DDI_HROOTSIGNATURE
make_local2_rs_handle(void)
{
   D3D12DDI_HROOTSIGNATURE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = rs_local2_mem.bytes;
   return h;
}

/* 大容量私有内存：静态采样器上限那一例要一个带 2032 个采样器的局部根签名
 * （2032 × 56 字节的描述表加内嵌堆的存储）。 */
#define RTP_RS_BIG_BYTES (192u * 1024u)

static union {
   unsigned char bytes[RTP_RS_BIG_BYTES];
   void *p;
   long long ll;
   double d;
} rs_big_mem;

static D3D12DDI_HROOTSIGNATURE
make_big_rs_handle(void)
{
   D3D12DDI_HROOTSIGNATURE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = rs_big_mem.bytes;
   return h;
}

/* 一个根常量参数，占 dwords 个 32 位值。 */
static void
root_constants_param(D3D12DDI_ROOT_PARAMETER_0013 *param, UINT reg, UINT space,
                     UINT dwords)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->Constants.ShaderRegister = reg;
   param->Constants.RegisterSpace = space;
   param->Constants.Num32BitValues = dwords;
}

/* 一个根描述符参数（SRV）。 */
static void
root_srv_param(D3D12DDI_ROOT_PARAMETER_0013 *param, UINT reg, UINT space)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_SRV;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->Descriptor.ShaderRegister = reg;
   param->Descriptor.RegisterSpace = space;
   param->Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
}

/* 一张描述符表参数，表内一项 UAV 范围。 */
static void
root_uav_table_param(D3D12DDI_ROOT_PARAMETER_0013 *param,
                     D3D12DDI_DESCRIPTOR_RANGE_0013 *range, UINT reg)
{
   memset(range, 0, sizeof(*range));
   range->RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV;
   range->NumDescriptors = 1;
   range->BaseShaderRegister = reg;
   range->RegisterSpace = 0;
   range->Flags = D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_NONE;
   range->OffsetInDescriptorsFromTableStart = 0;

   memset(param, 0, sizeof(*param));
   param->ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->DescriptorTable.NumDescriptorRanges = 1;
   param->DescriptorTable.pDescriptorRanges = range;
}

/* 一个静态采样器的描述：空间与寄存器由调用方给，过滤取线性或点采样，其余字段取头
 * 文件枚举的固定取值。 */
static void
sampler_desc(D3D12DDI_STATIC_SAMPLER_0100 *desc, UINT space, UINT reg,
             int linear)
{
   memset(desc, 0, sizeof(*desc));
   desc->Filter = linear ? D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR
                         : D3D12DDI_FILTER_MIN_MAG_MIP_POINT;
   desc->AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   desc->AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   desc->AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   desc->MipLODBias = 0.0f;
   desc->MaxAnisotropy = 1;
   desc->ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER;
   desc->BorderColor = D3D12DDI_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
   desc->MinLOD = 0.0f;
   desc->MaxLOD = 3.402823466e+38f;
   desc->ShaderRegister = reg;
   desc->RegisterSpace = space;
   desc->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   desc->Flags = D3D12DDI_SAMPLER_FLAG_NONE;
}

/* 建一个根签名。params 由调用方填好，建立之后参数与采样器描述复制进私有内存，栈上
 * 的数组即可释放。samplers 可以为空（num_samplers 为 0）。capacity 是调用方私有内存
 * 的字节数，静态采样器多的用例用大块。 */
static int
create_root_signature_with_samplers(D3D12DDI_ROOT_PARAMETER_0013 *params,
                                    UINT count,
                                    D3D12DDI_STATIC_SAMPLER_0100 *samplers,
                                    UINT num_samplers,
                                    D3D12DDI_ROOT_SIGNATURE_FLAGS flags,
                                    D3D12DDI_HROOTSIGNATURE handle,
                                    SIZE_T capacity,
                                    const struct d3d12_root_signature **out)
{
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   SIZE_T size;

   memset(&rs, 0, sizeof(rs));
   rs.NumParameters = count;
   rs.pRootParameters = params;
   rs.NumStaticSamplers = num_samplers;
   rs.pStaticSamplers = samplers;
   rs.Flags = flags;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &rs;
   args.NodeMask = 1;

   size = d3d12_root_signature_calc_private_size(make_device(), &args);
   if (size == 0 || size > capacity)
      return 0;
   if (d3d12_root_signature_create(make_device(), &args, handle) != S_OK)
      return 0;
   *out = (const struct d3d12_root_signature *)handle.pDrvPrivate;
   return 1;
}

/* 建一个根签名，不带静态采样器。 */
static int
create_root_signature(D3D12DDI_ROOT_PARAMETER_0013 *params, UINT count,
                      D3D12DDI_ROOT_SIGNATURE_FLAGS flags,
                      D3D12DDI_HROOTSIGNATURE handle,
                      const struct d3d12_root_signature **out)
{
   return create_root_signature_with_samplers(params, count, NULL, 0, flags,
                                              handle, RTP_RS_BYTES, out);
}

/* 全局根签名：三个根参数（根常量 b0 三个双字、根 SRV t2 加速结构、一项 UAV 的
 * 描述符表 u0），与探针库的资源形状相同。 */
static D3D12DDI_ROOT_PARAMETER_0013 global_params[3];
static D3D12DDI_DESCRIPTOR_RANGE_0013 global_range;

/* 局部根签名：根常量 b1。dwords 是它的双字数。 */
static D3D12DDI_ROOT_PARAMETER_0013 local_params[1];

static void
create_root_signatures(void)
{
   const struct d3d12_root_signature *rs = NULL;

   root_constants_param(&global_params[0], 0, 0, 3);
   root_srv_param(&global_params[1], 2, 0);
   root_uav_table_param(&global_params[2], &global_range, 0);
   memset(rs_global_mem.bytes, 0, sizeof(rs_global_mem.bytes));
   CHECK(create_root_signature(global_params, 3, D3D12DDI_ROOT_SIGNATURE_FLAG_NONE,
                               make_global_rs_handle(), &rs));
   CHECK(rs == (const struct d3d12_root_signature *)rs_global_mem.bytes);
}

/* 局部根签名按 dwords 建一次：一组的参数个数不变，只换根常量的双字数。 */
static void
create_local_root_signature(UINT dwords)
{
   const struct d3d12_root_signature *rs = NULL;
   D3D12DDI_HROOTSIGNATURE handle = make_local_rs_handle();

   root_constants_param(&local_params[0], 1, 0, dwords);
   memset(rs_local_mem.bytes, 0, sizeof(rs_local_mem.bytes));
   CHECK(create_root_signature(local_params, 1,
                               D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE,
                               handle, &rs));
   CHECK(rs == (const struct d3d12_root_signature *)rs_local_mem.bytes);
}

/* 全局根签名带上两个静态采样器：三个根参数照 create_root_signatures，另加 s0（空间
 * 0，线性）与 s5（空间 0，点采样），与第一个样例的全局根签名同类。 */
static D3D12DDI_STATIC_SAMPLER_0100 global_samplers[2];

static void
create_global_root_signature_with_samplers(void)
{
   const struct d3d12_root_signature *rs = NULL;

   /* 带静态采样器的根签名要建内嵌 GPU 内存并清零：假后端的可写映射由
    * d3d12_fake_backend_reset 关掉，这里按需打开。 */
   d3d12_fake_backend_set_writable_mapping(1);
   root_constants_param(&global_params[0], 0, 0, 3);
   root_srv_param(&global_params[1], 2, 0);
   root_uav_table_param(&global_params[2], &global_range, 0);
   sampler_desc(&global_samplers[0], 0, 0, 1);
   sampler_desc(&global_samplers[1], 0, 5, 0);
   memset(rs_global_mem.bytes, 0, sizeof(rs_global_mem.bytes));
   CHECK(create_root_signature_with_samplers(
      global_params, 3, global_samplers, 2, D3D12DDI_ROOT_SIGNATURE_FLAG_NONE,
      make_global_rs_handle(), RTP_RS_BYTES, &rs));
   CHECK(rs == (const struct d3d12_root_signature *)rs_global_mem.bytes);
}

/* 一个局部根签名：根常量 b1 一个双字，另加一个静态采样器（空间 space、寄存器 reg，
 * 过滤取线性或点采样）。mem 与 capacity 是这块私有内存。 */
static void
create_local_root_signature_sampler(D3D12DDI_HROOTSIGNATURE handle, UINT space,
                                    UINT reg, int linear, void *mem,
                                    SIZE_T capacity)
{
   D3D12DDI_STATIC_SAMPLER_0100 sampler;
   const struct d3d12_root_signature *rs = NULL;

   d3d12_fake_backend_set_writable_mapping(1);
   root_constants_param(&local_params[0], 1, 0, 1);
   sampler_desc(&sampler, space, reg, linear);
   memset(mem, 0, capacity);
   CHECK(create_root_signature_with_samplers(
      local_params, 1, &sampler, 1,
      D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE, handle, capacity, &rs));
   CHECK(rs == (const struct d3d12_root_signature *)mem);
}

/* ---- 建立参数的组合 --------------------------------------------------------
 *
 * 一份子对象数组、它指向的描述与函数摘要。关联子对象按指针列出，指针指向子对象
 * 数组里的元素（运行时的做法相同）。结点个数与关联个数由组合给出。
 */
#define RTP_SUBOBJECTS 12
#define RTP_NODES 12

struct rtp_build {
   D3D12DDI_STATE_SUBOBJECT_0054 subobjects[RTP_SUBOBJECTS];
   D3D12DDI_DXIL_LIBRARY_DESC_0054 library;
   D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 global_rs;
   D3D12DDI_LOCAL_ROOT_SIGNATURE_0054 local_rs;
   D3D12DDI_LOCAL_ROOT_SIGNATURE_0054 local_rs2;
   D3D12DDI_RAYTRACING_SHADER_CONFIG_0054 shader_config;
   D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075 pipeline_config;
   D3D12DDI_HIT_GROUP_DESC_0054 hit_groups[3];
   D3D12DDI_FUNCTION_SUMMARY_NODE_0054 nodes[RTP_NODES];
   const D3D12DDI_STATE_SUBOBJECT_0054 *node_assoc[RTP_NODES][2];
   D3D12DDI_FUNCTION_SUMMARY_0054 summary;
   D3D12DDIARG_CREATE_STATE_OBJECT_0054 args;
   unsigned node_count;
};

/* 收一个子对象，回它的下标。 */
static unsigned
add_subobject(struct rtp_build *b, unsigned index,
              D3D12DDI_STATE_SUBOBJECT_TYPE type, const void *desc)
{
   b->subobjects[index].Type = type;
   b->subobjects[index].pDesc = desc;
   return index;
}

/* 组合 A：一份 DXIL 库（NumExports 0，库里的全部函数都被交出）、全局与局部根签名、
 * 着色器配置（载荷 36 字节、属性 8 字节）、管线配置（深度 2）、三个命中组
 * （HG0 三角形只带最近命中，HG1 三角形带任意命中与最近命中，HG2 程序化带相交与
 * 最近命中）与函数摘要（九个 DXIL 导出加三个命中组的导出）。
 *
 * 关联照两份样例的建法：全局根签名关联全部导出；局部根签名关联三个命中组与命中组
 * 里的五个着色器，光线生成、两个未命中与可调用只关联全局根签名。 */
static void
build_hello_world(struct rtp_build *b, D3D12DDI_HROOTSIGNATURE global,
                  D3D12DDI_HROOTSIGNATURE local)
{
   static const struct {
      const wchar_t *name;
      const wchar_t *mangled;
      int has_local;
   } nodes[RTP_NODES] = {
      { L"rtp_raygen", L"?rtp_raygen@@YAXXZ", 0 },
      { L"rtp_miss0", L"?rtp_miss0@@YAXURtpPayload@@@Z", 0 },
      { L"rtp_miss1", L"?rtp_miss1@@YAXURtpPayload@@@Z", 0 },
      { L"rtp_hg0_chit",
        L"?rtp_hg0_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
        1 },
      { L"rtp_hg1_ahit",
        L"?rtp_hg1_ahit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
        1 },
      { L"rtp_hg1_chit",
        L"?rtp_hg1_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
        1 },
      { L"rtp_hg2_isec", L"?rtp_hg2_isec@@YAXXZ", 1 },
      { L"rtp_hg2_chit", L"?rtp_hg2_chit@@YAXURtpPayload@@URtpAttrib@@@Z", 1 },
      { L"rtp_call", L"?rtp_call@@YAXURtpCallData@@@Z", 0 },
      { L"HG0", NULL, 1 },
      { L"HG1", NULL, 1 },
      { L"HG2", NULL, 1 },
   };
   const unsigned library_index = 0;
   const unsigned global_index = 1;
   const unsigned local_index = 2;
   const unsigned shader_config_index = 3;
   const unsigned pipeline_config_index = 4;
   const unsigned hit_group_index = 5;
   const unsigned summary_index = 8;
   unsigned i;

   memset(b, 0, sizeof(*b));

   b->library.pDXILLibrary = (const UINT *)rtp_container;
   b->library.NumExports = 0;
   b->library.pExports = NULL;
   add_subobject(b, library_index, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY,
                 &b->library);

   b->global_rs.hGlobalRootSignature = global;
   add_subobject(b, global_index,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE,
                 &b->global_rs);

   b->local_rs.hLocalRootSignature = local;
   add_subobject(b, local_index,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE,
                 &b->local_rs);

   b->shader_config.MaxPayloadSizeInBytes = 36;
   b->shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(b, shader_config_index,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b->shader_config);

   b->pipeline_config.MaxTraceRecursionDepth = 2;
   b->pipeline_config.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE;
   add_subobject(b, pipeline_config_index,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b->pipeline_config);

   memset(b->hit_groups, 0, sizeof(b->hit_groups));
   b->hit_groups[0].HitGroupExport = L"HG0";
   b->hit_groups[0].Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   b->hit_groups[0].ClosestHitShaderImport = L"rtp_hg0_chit";
   b->hit_groups[1].HitGroupExport = L"HG1";
   b->hit_groups[1].Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   b->hit_groups[1].AnyHitShaderImport = L"rtp_hg1_ahit";
   b->hit_groups[1].ClosestHitShaderImport = L"rtp_hg1_chit";
   b->hit_groups[2].HitGroupExport = L"HG2";
   b->hit_groups[2].Type = D3D12DDI_HIT_GROUP_TYPE_PROCEDURAL_PRIMITIVE;
   b->hit_groups[2].IntersectionShaderImport = L"rtp_hg2_isec";
   b->hit_groups[2].ClosestHitShaderImport = L"rtp_hg2_chit";
   for (i = 0; i < 3; i++)
      add_subobject(b, hit_group_index + i,
                    D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP, &b->hit_groups[i]);

   for (i = 0; i < RTP_NODES; i++) {
      b->nodes[i].ExportNameUnmangled = nodes[i].name;
      b->nodes[i].ExportNameMangled = nodes[i].mangled;
      b->nodes[i].NumAssociatedSubobjects = nodes[i].has_local ? 2u : 1u;
      b->node_assoc[i][0] = &b->subobjects[global_index];
      b->node_assoc[i][1] = &b->subobjects[local_index];
      b->nodes[i].ppAssociatedSubobjects = b->node_assoc[i];
      b->nodes[i].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   }
   b->summary.NumExportedFunctions = RTP_NODES;
   b->summary.pSummaries = b->nodes;
   b->summary.OverallFlags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   add_subobject(b, summary_index,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b->summary);

   b->args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   b->args.NumSubobjects = 9;
   b->args.pSubobjects = b->subobjects;
   b->node_count = RTP_NODES;
}

/* 组合 B：同一份库，只含光线生成、一个未命中与一个三角形命中组（HG0 带最近命中）。
 * 关联与 A 相同：局部根签名关联命中组与它的着色器。这份组合用于拒绝的用例与
 * "局部根签名换成别的根常量"的一例，翻译的导出少、运行得快。 */
static void
build_simple(struct rtp_build *b, D3D12DDI_HROOTSIGNATURE global,
             D3D12DDI_HROOTSIGNATURE local)
{
   static const struct {
      const wchar_t *name;
      const wchar_t *mangled;
      int has_local;
   } nodes[4] = {
      { L"rtp_raygen", L"?rtp_raygen@@YAXXZ", 0 },
      { L"rtp_miss0", L"?rtp_miss0@@YAXURtpPayload@@@Z", 0 },
      { L"rtp_hg0_chit",
        L"?rtp_hg0_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
        1 },
      { L"HG0", NULL, 1 },
   };
   unsigned i;

   memset(b, 0, sizeof(*b));

   b->library.pDXILLibrary = (const UINT *)rtp_container;
   b->library.NumExports = 0;
   b->library.pExports = NULL;
   add_subobject(b, 0, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &b->library);

   b->global_rs.hGlobalRootSignature = global;
   add_subobject(b, 1, D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE,
                 &b->global_rs);

   b->local_rs.hLocalRootSignature = local;
   add_subobject(b, 2, D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE,
                 &b->local_rs);

   b->shader_config.MaxPayloadSizeInBytes = 36;
   b->shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(b, 3, D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b->shader_config);

   b->pipeline_config.MaxTraceRecursionDepth = 2;
   b->pipeline_config.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE;
   add_subobject(b, 4, D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b->pipeline_config);

   memset(b->hit_groups, 0, sizeof(b->hit_groups));
   b->hit_groups[0].HitGroupExport = L"HG0";
   b->hit_groups[0].Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   b->hit_groups[0].ClosestHitShaderImport = L"rtp_hg0_chit";
   add_subobject(b, 5, D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP,
                 &b->hit_groups[0]);

   for (i = 0; i < 4; i++) {
      b->nodes[i].ExportNameUnmangled = nodes[i].name;
      b->nodes[i].ExportNameMangled = nodes[i].mangled;
      b->nodes[i].NumAssociatedSubobjects = nodes[i].has_local ? 2u : 1u;
      b->node_assoc[i][0] = &b->subobjects[1];
      b->node_assoc[i][1] = &b->subobjects[2];
      b->nodes[i].ppAssociatedSubobjects = b->node_assoc[i];
      b->nodes[i].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   }
   b->summary.NumExportedFunctions = 4;
   b->summary.pSummaries = b->nodes;
   b->summary.OverallFlags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   add_subobject(b, 6, D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b->summary);

   b->args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   b->args.NumSubobjects = 7;
   b->args.pSubobjects = b->subobjects;
   b->node_count = 4;
}

/* 组合 C：一份库、全局根签名与两个局部根签名。HG0 与它的最近命中着色器关联局部根
 * 签名 1，单独的任意命中着色器 rtp_hg1_ahit 关联局部根签名 2；光线生成与未命中只关
 * 联全局根签名。两个局部根签名各带自己的静态采样器，用于第 3 套的合并。 */
static void
build_two_locals(struct rtp_build *b, D3D12DDI_HROOTSIGNATURE global,
                 D3D12DDI_HROOTSIGNATURE local1, D3D12DDI_HROOTSIGNATURE local2)
{
   static const struct {
      const wchar_t *name;
      const wchar_t *mangled;
      unsigned assoc; /* 0：只有全局；1：全局 + 局部 1；2：全局 + 局部 2 */
   } nodes[5] = {
      { L"rtp_raygen", L"?rtp_raygen@@YAXXZ", 0 },
      { L"rtp_miss0", L"?rtp_miss0@@YAXURtpPayload@@@Z", 0 },
      { L"rtp_hg0_chit",
        L"?rtp_hg0_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
        1 },
      { L"HG0", NULL, 1 },
      { L"rtp_hg1_ahit",
        L"?rtp_hg1_ahit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
        2 },
   };
   unsigned i;

   memset(b, 0, sizeof(*b));

   b->library.pDXILLibrary = (const UINT *)rtp_container;
   b->library.NumExports = 0;
   b->library.pExports = NULL;
   add_subobject(b, 0, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &b->library);

   b->global_rs.hGlobalRootSignature = global;
   add_subobject(b, 1, D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE,
                 &b->global_rs);

   b->local_rs.hLocalRootSignature = local1;
   add_subobject(b, 2, D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE,
                 &b->local_rs);

   b->local_rs2.hLocalRootSignature = local2;
   add_subobject(b, 3, D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE,
                 &b->local_rs2);

   b->shader_config.MaxPayloadSizeInBytes = 36;
   b->shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(b, 4, D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b->shader_config);

   b->pipeline_config.MaxTraceRecursionDepth = 2;
   b->pipeline_config.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE;
   add_subobject(b, 5, D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b->pipeline_config);

   memset(b->hit_groups, 0, sizeof(b->hit_groups));
   b->hit_groups[0].HitGroupExport = L"HG0";
   b->hit_groups[0].Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   b->hit_groups[0].ClosestHitShaderImport = L"rtp_hg0_chit";
   add_subobject(b, 6, D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP,
                 &b->hit_groups[0]);

   for (i = 0; i < 5; i++) {
      b->nodes[i].ExportNameUnmangled = nodes[i].name;
      b->nodes[i].ExportNameMangled = nodes[i].mangled;
      b->node_assoc[i][0] = &b->subobjects[1];
      if (nodes[i].assoc == 0) {
         b->nodes[i].NumAssociatedSubobjects = 1;
      } else {
         b->nodes[i].NumAssociatedSubobjects = 2;
         b->node_assoc[i][1] =
            nodes[i].assoc == 1 ? &b->subobjects[2] : &b->subobjects[3];
      }
      b->nodes[i].ppAssociatedSubobjects = b->node_assoc[i];
      b->nodes[i].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   }
   b->summary.NumExportedFunctions = 5;
   b->summary.pSummaries = b->nodes;
   b->summary.OverallFlags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   add_subobject(b, 7, D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b->summary);

   b->args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   b->args.NumSubobjects = 8;
   b->args.pSubobjects = b->subobjects;
   b->node_count = 5;
}

/* ---- 集合的组合 ------------------------------------------------------------
 *
 * 集合用组合 B 的子对象再加一个状态对象配置，类型换成 0；引用集合的光追管线没有自己
 * 的 DXIL 库，四个导出全部来自集合。命中组与它的着色器关联集合的局部根签名子对象
 * （指针指向集合的建立参数，集合同寿期间有效），其余导出关联管线自己的全局根签名。
 */

/* 一份集合的状态对象配置：Flags 决定能不能延迟编译。 */
static D3D12DDI_STATE_OBJECT_CONFIG_0054 collection_config;

/* 已有的集合子对象（逐例重置）。 */
static D3D12DDI_EXISTING_COLLECTION_DESC_0054 existing_collection;

/* 组合 B 换成集合：加一个状态对象配置子对象，类型换成 0，函数摘要的每个结点都带
 * node_flags（未解析标志只在集合里合法）。 */
static void
build_collection(struct rtp_build *b, D3D12DDI_HROOTSIGNATURE global,
                 D3D12DDI_HROOTSIGNATURE local, unsigned flags,
                 D3D12DDI_EXPORT_SUMMARY_FLAGS node_flags)
{
   unsigned i;

   build_simple(b, global, local);
   collection_config.Flags = (D3D12DDI_STATE_OBJECT_FLAGS)flags;
   add_subobject(b, 7, D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG,
                 &collection_config);
   b->args.Type = D3D12DDI_STATE_OBJECT_TYPE_COLLECTION;
   b->args.NumSubobjects = 8;
   for (i = 0; i < b->node_count; i++)
      b->nodes[i].Flags = node_flags;
}

/* 缺着色器配置的集合：不带延迟标志时不能立刻编译，建立要拒绝。 */
static void
build_collection_without_shader_config(struct rtp_build *b,
                                       D3D12DDI_HROOTSIGNATURE global,
                                       D3D12DDI_HROOTSIGNATURE local)
{
   static D3D12DDI_NODE_MASK_0054 node_mask = {1};

   build_collection(b, global, local, 0, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE);
   b->subobjects[3].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_NODE_MASK;
   b->subobjects[3].pDesc = &node_mask;
}

/* 管线自己那份 DXIL 库与已有集合各交出的导出：库交出光线生成与未命中，集合交出命中组
 * 与它的着色器。导出逐个列出（NumExports 为 0 表示全部）时，规则头才按名字把每个导出
 * 分给它来自的库或集合。 */
static D3D12DDI_EXPORT_DESC_0054 own_exports[2];
static D3D12DDI_EXPORT_DESC_0054 collection_exports[2];

/* 一份引用一个已有集合的光追管线。own_library 为真时另带那份 DXIL 库（光线生成与
 * 未命中由管线自己编译，两边的导出表各列两项）；为假时四个导出全部来自集合。
 * collection_local_rs 是集合那份局部根签名子对象的地址。 */
static void
build_collection_pipeline(struct rtp_build *b, int own_library,
                          D3D12DDI_HROOTSIGNATURE global,
                          D3D12DDI_HSTATEOBJECT_0054 collection,
                          const D3D12DDI_STATE_SUBOBJECT_0054 *collection_local_rs)
{
   static const struct {
      const wchar_t *name;
      const wchar_t *mangled;
      int has_local;
   } nodes[4] = {
      { L"rtp_raygen", L"?rtp_raygen@@YAXXZ", 0 },
      { L"rtp_miss0", L"?rtp_miss0@@YAXURtpPayload@@@Z", 0 },
      { L"rtp_hg0_chit",
        L"?rtp_hg0_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
        1 },
      { L"HG0", NULL, 1 },
   };
   const unsigned global_index = own_library ? 1u : 0u;
   unsigned next = 0;
   unsigned i;

   memset(b, 0, sizeof(*b));
   memset(own_exports, 0, sizeof(own_exports));
   memset(collection_exports, 0, sizeof(collection_exports));
   if (own_library) {
      own_exports[0].Name = L"rtp_raygen";
      own_exports[1].Name = L"rtp_miss0";
      collection_exports[0].Name = L"rtp_hg0_chit";
      collection_exports[1].Name = L"HG0";
      b->library.pDXILLibrary = (const UINT *)rtp_container;
      b->library.NumExports = 2;
      b->library.pExports = own_exports;
      add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY,
                    &b->library);
   }

   b->global_rs.hGlobalRootSignature = global;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE,
                 &b->global_rs);

   b->shader_config.MaxPayloadSizeInBytes = 36;
   b->shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b->shader_config);

   b->pipeline_config.MaxTraceRecursionDepth = 2;
   b->pipeline_config.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE;
   add_subobject(b, next++,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b->pipeline_config);

   existing_collection.hExistingCollection = collection;
   existing_collection.NumExports = own_library ? 2u : 0u;
   existing_collection.pExports = own_library ? collection_exports : NULL;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION,
                 &existing_collection);

   b->args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   b->args.pSubobjects = b->subobjects;

   for (i = 0; i < 4; i++) {
      b->nodes[i].ExportNameUnmangled = nodes[i].name;
      b->nodes[i].ExportNameMangled = nodes[i].mangled;
      b->nodes[i].NumAssociatedSubobjects = nodes[i].has_local ? 2u : 1u;
      b->node_assoc[i][0] = &b->subobjects[global_index];
      b->node_assoc[i][1] = collection_local_rs;
      b->nodes[i].ppAssociatedSubobjects = b->node_assoc[i];
      b->nodes[i].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   }
   b->summary.NumExportedFunctions = 4;
   b->summary.pSummaries = b->nodes;
   b->summary.OverallFlags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b->summary);

   b->args.NumSubobjects = next;
   b->node_count = 4;
}

/* ---- 用例 1：按区填表 ------------------------------------------------------ */

static void
case_area(void)
{
   struct d3d12_ddi_tables tables;
   D3D12DDI_DEVICE_FUNCS_CORE_0109 core;

   memset(&core, 0, sizeof(core));
   memset(&tables, 0, sizeof(tables));
   tables.device_core = &core;
   d3d12_ddi_area_pipelines(&tables);
   CHECK(core.pfnCalcPrivateStateObjectSize ==
         d3d12_rt_state_object_calc_private_size);
   CHECK(core.pfnCreateStateObject == d3d12_rt_state_object_create);
   CHECK(core.pfnDestroyStateObject == d3d12_rt_state_object_destroy);
   /* 四个属性入口同样在本区装表，指向光追状态对象一侧的实现。 */
   CHECK(core.pfnGetShaderIdentifier ==
         d3d12_rt_state_object_get_shader_identifier);
   CHECK(core.pfnGetShaderStackSize ==
         d3d12_rt_state_object_get_shader_stack_size);
   CHECK(core.pfnGetPipelineStackSize ==
         d3d12_rt_state_object_get_pipeline_stack_size);
   CHECK(core.pfnSetPipelineStackSize ==
         d3d12_rt_state_object_set_pipeline_stack_size);
   /* 追加的两个入口（表内下标 115、116）同样在本区装表。 */
   CHECK(core.pfnCalcPrivateAddToStateObjectSize ==
         d3d12_rt_state_object_calc_private_add_size);
   CHECK(core.pfnAddToStateObject == d3d12_rt_state_object_add);
   /* 三次调用的入口都在同一处槽位：管线状态的三项由同一区装，仍然非空。 */
   CHECK(core.pfnCreatePipelineState != NULL);
   printf("area: nine state object entries installed\n");
}

/* 建一份表供其余用例调用，与运行时同一条路。 */
static void
setup_table(void)
{
   struct d3d12_ddi_tables tables;

   memset(&core_table, 0, sizeof(core_table));
   memset(&tables, 0, sizeof(tables));
   tables.device_core = &core_table;
   d3d12_ddi_area_pipelines(&tables);
}

/* ---- 用例 2、3：建成 ------------------------------------------------------- */

static D3D12DDI_HSTATEOBJECT_0054
make_state_object(void)
{
   D3D12DDI_HSTATEOBJECT_0054 h;

   memset(state_object_mem, 0, sizeof(state_object_mem));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = state_object_mem;
   return h;
}

/* 第二、第三个状态对象的私有内存：引用集合的用例要同时持有两个集合与一条管线。 */
static uint64_t second_state_object_mem[32];
static uint64_t third_state_object_mem[32];

static D3D12DDI_HSTATEOBJECT_0054
make_second_state_object(void)
{
   D3D12DDI_HSTATEOBJECT_0054 h;

   memset(second_state_object_mem, 0, sizeof(second_state_object_mem));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = second_state_object_mem;
   return h;
}

static D3D12DDI_HSTATEOBJECT_0054
make_third_state_object(void)
{
   D3D12DDI_HSTATEOBJECT_0054 h;

   memset(third_state_object_mem, 0, sizeof(third_state_object_mem));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = third_state_object_mem;
   return h;
}

/* 一次建成的公共部分：私有内存大小、建成的对象摘要与日志行。 */
static void
check_created(D3D12DDI_HSTATEOBJECT_0054 hStateObject, unsigned export_count,
              uint64_t default_stack_size)
{
   const struct d3d12_rt_state_object *so =
      (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate;
   struct d3d12_rt_state_object_info info;

   CHECK(d3d12_rt_state_object_get_info(so, &info));
   CHECK(info.type == D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE);
   CHECK(info.export_count == export_count);
   CHECK(info.default_stack_size == default_stack_size);
   CHECK(d3d12_rt_state_object_pipeline(so) != NULL);
   CHECK(sink_contains("created: raytracing pipeline"));
}

static void
case_hello_world(void)
{
   static struct rtp_build b;
   D3D12DDI_HSTATEOBJECT_0054 hStateObject = make_state_object();
   const struct d3d12_rt_state_object *so;
   const struct d3d12_rt_export *entry;
   const struct d3d12_fake_backend_rt_pipeline_call *rec;
   void *pipeline;
   unsigned i;

   create_root_signatures();
   /* 局部根签名：最常用的一个根常量（HelloWorld 的光线生成读 8 个根常量，这里按
    * 探针库的形状取一个双字，布局不影响本用例的断言）。 */
   create_local_root_signature(1);
   d3d12_fake_backend_reset();
   sink_reset();
   build_hello_world(&b, make_global_rs_handle(), make_local_rs_handle());

   CHECK(sizeof(state_object_mem) >= d3d12_rt_state_object_private_size());
   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &b.args) ==
         d3d12_rt_state_object_private_size());
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   /* 假后端不登记四套描述符集布局（登记在后端表的 binding_layouts_create 里，
    * 假后端替换了那一步），前端因此按空指针交下并写一行原因；真设备上四个句柄都
    * 在。 */
   CHECK(sink_contains("no internal binding layouts registered"));

   /* 建管线一项：阶段、组、库接口与推常量。 */
   rec = d3d12_fake_backend_rt_pipeline_call(0);
   CHECK(rec != NULL && strcmp(rec->name, "rt:rt_pipeline_create") == 0);
   if (rec == NULL || rec->name == NULL ||
       strcmp(rec->name, "rt:rt_pipeline_create") != 0) {
      fprintf(stderr, "FAIL: the first backend call is not the pipeline create: %s",
              sink_buf);
      fails++;
      return;
   }
   CHECK(rec->stage_count == RTP_EXPORTS);
   CHECK(rec->group_count == 7);
   CHECK(!rec->is_library);
   CHECK(rec->library_count == 0);
   CHECK(rec->max_recursion_depth == 2);
   CHECK(rec->max_payload_size == 36);
   CHECK(rec->max_hit_attribute_size == 8);
   /* 推常量范围按全局根签名的根参数累加：3 个根常量双字、根描述符 2 个双字、
    * 描述符表 1 个双字，共 6 个双字。 */
   CHECK(rec->push_constant_size == 24);
   for (i = 0; i < D3D12_RT_PIPELINE_SET_COUNT; i++)
      CHECK(rec->set_layouts[i] == NULL);
   /* 记录只留前八个阶段（上限），第九个是可调用。阶段位按导出表次序：光线生成、
    * 两个未命中、最近命中、任意命中、最近命中、相交、最近命中。 */
   {
      static const unsigned stage_bits[8] = {
         RTP_STAGE_BIT_RAY_GENERATION, RTP_STAGE_BIT_MISS,
         RTP_STAGE_BIT_MISS,           RTP_STAGE_BIT_CLOSEST_HIT,
         RTP_STAGE_BIT_ANY_HIT,        RTP_STAGE_BIT_CLOSEST_HIT,
         RTP_STAGE_BIT_INTERSECTION,   RTP_STAGE_BIT_CLOSEST_HIT,
      };

      for (i = 0; i < 8; i++) {
         CHECK(rec->stages[i].stage == stage_bits[i]);
         CHECK(rec->stages[i].spirv != NULL);
         CHECK(rec->stages[i].spirv_size >= 20);
         CHECK(rec->stages[i].entry_point != NULL &&
               strcmp(rec->stages[i].entry_point, "main") == 0);
      }
   }
   /* 组按函数摘要里导出的次序建：四个通用组（光线生成、两个未命中、可调用）与
    * 三个命中组交错在各导出的位置上，可调用排在第 9 个导出，因此它的组在三个
    * 命中组之前。组里三个下标指向阶段数组，没有那个着色器时是 0xffffffff。 */
   CHECK(rec->groups[0].type == 0 && rec->groups[0].general == 0);
   CHECK(rec->groups[0].closest_hit == D3D12_RT_SHADER_UNUSED);
   CHECK(rec->groups[1].type == 0 && rec->groups[1].general == 1);
   CHECK(rec->groups[2].type == 0 && rec->groups[2].general == 2);
   CHECK(rec->groups[3].type == 0 && rec->groups[3].general == 8);
   CHECK(rec->groups[3].closest_hit == D3D12_RT_SHADER_UNUSED);
   CHECK(rec->groups[4].type == 1 && rec->groups[4].closest_hit == 3);
   CHECK(rec->groups[4].any_hit == D3D12_RT_SHADER_UNUSED);
   CHECK(rec->groups[4].intersection == D3D12_RT_SHADER_UNUSED);
   CHECK(rec->groups[5].type == 1 && rec->groups[5].closest_hit == 5);
   CHECK(rec->groups[5].any_hit == 4);
   CHECK(rec->groups[6].type == 2 && rec->groups[6].closest_hit == 7);
   CHECK(rec->groups[6].intersection == 6);

   /* 取组句柄一项：一次取全部组，每组 32 字节。 */
   rec = d3d12_fake_backend_rt_pipeline_call(1);
   CHECK(rec != NULL && strcmp(rec->name, "rt:rt_pipeline_group_handles") == 0);
   CHECK(rec->first_group == 0);
   CHECK(rec->handle_groups == 7);
   CHECK(rec->data_size == 7 * D3D12_RT_IDENTIFIER_BYTES);

   so = (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate;
   pipeline = d3d12_rt_state_object_pipeline(so);
   check_created(hStateObject, RTP_NODES, 768);

   /* 导出表：名字、阶段、组号与标识（假后端给第 g 组的第 i 字节写 0x20+g+i，
    * 因此第 0 组的标识是 0x20…0x3f、第 4 组是 0x24…0x43）。 */
   for (i = 0; i < RTP_EXPORTS; i++) {
      CHECK(d3d12_rt_state_object_find_export(so, rtp_exports[i].name) == i);
      entry = d3d12_rt_state_object_export(so, i);
      CHECK(entry != NULL);
      if (entry == NULL)
         continue;
      CHECK(entry->name != NULL &&
            wcscmp(entry->name, rtp_exports[i].name) == 0);
      CHECK(entry->stage == rtp_exports[i].stage);
   }
   /* 光线生成、可调用与两个未命中各一个通用组。 */
   entry = d3d12_rt_state_object_export(so, 0);
   CHECK(entry != NULL && entry->has_group && entry->group == 0);
   if (entry != NULL) {
      CHECK(entry->stack_size[D3D12_RT_GROUP_SHADER_GENERAL] ==
            D3D12_FAKE_BACKEND_RT_PIPELINE_STACK_SIZE);
      CHECK(entry->identifier[0] == 0x20 && entry->identifier[31] == 0x3f);
   }
   entry = d3d12_rt_state_object_export(so, 8);
   CHECK(entry != NULL && entry->has_group && entry->group == 3);
   if (entry != NULL)
      CHECK(entry->identifier[0] == 0x23);
   /* 单独的命中着色器没有组、没有标识：D3D12 的标识只给光线生成、命中组、未命中
    * 与可调用。 */
   entry = d3d12_rt_state_object_export(so, 4);
   CHECK(entry != NULL && !entry->has_group);
   if (entry != NULL)
      CHECK(entry->identifier[0] == 0);
   /* 命中组的导出：组号、标识与三个位置的栈大小（组里没有的位置保持 0）。 */
   entry = d3d12_rt_state_object_export(so, 9);
   CHECK(entry != NULL && entry->stage == D3D12_RTSO_STAGE_UNKNOWN);
   CHECK(entry != NULL && entry->has_group && entry->group == 4);
   if (entry != NULL) {
      CHECK(entry->identifier[0] == 0x24 && entry->identifier[31] == 0x43);
      CHECK(entry->stack_size[D3D12_RT_GROUP_SHADER_CLOSEST_HIT] ==
            D3D12_FAKE_BACKEND_RT_PIPELINE_STACK_SIZE);
      CHECK(entry->stack_size[D3D12_RT_GROUP_SHADER_ANY_HIT] == 0);
      CHECK(entry->stack_size[D3D12_RT_GROUP_SHADER_INTERSECTION] == 0);
   }
   entry = d3d12_rt_state_object_export(so, 10);
   CHECK(entry != NULL && entry->has_group && entry->group == 5);
   if (entry != NULL) {
      CHECK(entry->identifier[0] == 0x25);
      CHECK(entry->stack_size[D3D12_RT_GROUP_SHADER_CLOSEST_HIT] ==
            D3D12_FAKE_BACKEND_RT_PIPELINE_STACK_SIZE);
      CHECK(entry->stack_size[D3D12_RT_GROUP_SHADER_ANY_HIT] ==
            D3D12_FAKE_BACKEND_RT_PIPELINE_STACK_SIZE);
   }
   entry = d3d12_rt_state_object_export(so, 11);
   CHECK(entry != NULL && entry->has_group && entry->group == 6);
   if (entry != NULL)
      CHECK(entry->stack_size[D3D12_RT_GROUP_SHADER_INTERSECTION] ==
            D3D12_FAKE_BACKEND_RT_PIPELINE_STACK_SIZE);
   /* 越界的下标与空名字。 */
   CHECK(d3d12_rt_state_object_export(so, RTP_NODES) == NULL);
   CHECK(d3d12_rt_state_object_find_export(so, L"rtp_none") == RTP_NODES);

   /* 销毁：后端收到同一个管线；再销毁一次只写原因、不再调后端。 */
   {
      const unsigned before =
         (unsigned)d3d12_fake_backend_rt_pipeline_call_count();

      sink_reset();
      core_table.pfnDestroyStateObject(make_device(), hStateObject);
      CHECK((unsigned)d3d12_fake_backend_rt_pipeline_call_count() ==
            before + 1);
      rec = d3d12_fake_backend_rt_pipeline_call((int)before);
      CHECK(rec != NULL && strcmp(rec->name, "rt:rt_pipeline_destroy") == 0);
      CHECK(rec->pipeline == pipeline);
      CHECK(!d3d12_rt_state_object_get_info(so, NULL));
      CHECK(d3d12_rt_state_object_pipeline(so) == NULL);
      core_table.pfnDestroyStateObject(make_device(), hStateObject);
      CHECK((unsigned)d3d12_fake_backend_rt_pipeline_call_count() ==
            before + 1);
      CHECK(sink_contains("has no created marker"));
   }

   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("hello world: created, 9 stages, 7 groups, default stack 768 bytes\n");
}

/* 组合 B 建成一例：局部根签名换成四个根常量，阶段数、组数与缺省栈大小随之变。 */
static void
case_local_constants(void)
{
   static struct rtp_build b;
   D3D12DDI_HSTATEOBJECT_0054 hStateObject = make_state_object();
   const struct d3d12_fake_backend_rt_pipeline_call *rec;

   create_root_signatures();
   create_local_root_signature(4);
   d3d12_fake_backend_reset();
   sink_reset();
   build_simple(&b, make_global_rs_handle(), make_local_rs_handle());

   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   rec = d3d12_fake_backend_rt_pipeline_call(0);
   CHECK(rec != NULL && rec->name != NULL &&
         strcmp(rec->name, "rt:rt_pipeline_create") == 0);
   if (rec == NULL || rec->name == NULL ||
       strcmp(rec->name, "rt:rt_pipeline_create") != 0) {
      fprintf(stderr, "FAIL: the first backend call is not the pipeline create: %s",
              sink_buf);
      fails++;
      return;
   }
   CHECK(rec->stage_count == 3);
   CHECK(rec->group_count == 3);
   CHECK(rec->push_constant_size == 24);
   CHECK(rec->groups[0].type == 0 && rec->groups[0].general == 0);
   CHECK(rec->groups[1].type == 0 && rec->groups[1].general == 1);
   CHECK(rec->groups[2].type == 1 && rec->groups[2].closest_hit == 2);
   CHECK(rec->groups[2].any_hit == D3D12_RT_SHADER_UNUSED);
   /* 缺省栈大小：光线生成 128 + max(最近命中, 未命中, 相交 + 任意命中) 128 × 1 +
    * max(最近命中, 未命中) 128 × (2 - 1) + 2 × 可调用 0 = 384。 */
   check_created(hStateObject, 4, 384);

   core_table.pfnDestroyStateObject(make_device(), hStateObject);
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("local constants: created, 3 stages, 3 groups, default stack 384 "
          "bytes\n");
}

/* ---- 用例 12、13：第 3 套（静态采样器） ------------------------------------ */

/* 用例 12：三例。根签名里没有静态采样器、只有全局静态采样器时都不建这一套（派发用
 * 当前计算根签名的那一套）；带两个局部根签名时建自己的一套，全局的采样器在前、两个
 * 局部根签名的块按子对象次序接在后面。 */
static void
case_static_samplers_merged(void)
{
   static struct rtp_build b;
   D3D12DDI_HSTATEOBJECT_0054 hStateObject = make_state_object();
   const struct d3d12_rt_state_object *so;
   const struct d3d12_fake_backend_bind_call *bind;
   D3D12DDI_STATIC_SAMPLER_0100 expected_desc[4];
   uint8_t encoded[D3D12_BIND_HW_DESCRIPTOR_BYTES];
   const unsigned char *mapped;
   unsigned i;

   /* 先来一遍不带局部静态采样器的：状态对象不建自己那一套（派发时用当前计算根签名
    * 的静态采样器集合）。 */
   create_root_signatures();
   create_local_root_signature(1);
   d3d12_fake_backend_reset();
   sink_reset();
   build_simple(&b, make_global_rs_handle(), make_local_rs_handle());
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   so = (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate;
   CHECK(d3d12_rt_state_object_static_sampler_set(so) == NULL);
   CHECK(d3d12_fake_backend_bind_call_count() == 0);
   CHECK(!sink_contains("static sampler set created"));
   core_table.pfnDestroyStateObject(make_device(), hStateObject);
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());

   /* 只有全局静态采样器（局部根签名不含采样器）：同样不建这一套。派发用当前计算
    * 根签名的那一套——只有全局时两处的绑定号与内容相同，建第二份只多一次 GPU 内存
    * 分配与一个集合。 */
   create_global_root_signature_with_samplers();
   create_local_root_signature(1);
   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_writable_mapping(1);
   sink_reset();
   build_simple(&b, make_global_rs_handle(), make_local_rs_handle());
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   so = (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate;
   CHECK(d3d12_rt_state_object_static_sampler_set(so) == NULL);
   CHECK(d3d12_fake_backend_bind_call_count() == 0);
   CHECK(!sink_contains("static sampler set created"));
   core_table.pfnDestroyStateObject(make_device(), hStateObject);
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());

   /* 再建一套带静态采样器的：全局两个（s0 空间 0 线性、s5 空间 0 点采样），局部根
    * 签名 1 一个（s0 空间 1）、局部根签名 2 一个（s3 空间 0）。 */
   create_global_root_signature_with_samplers();
   create_local_root_signature_sampler(make_local_rs_handle(), 1, 0, 0,
                                       rs_local_mem.bytes,
                                       sizeof(rs_local_mem.bytes));
   create_local_root_signature_sampler(make_local2_rs_handle(), 0, 3, 0,
                                       rs_local2_mem.bytes,
                                       sizeof(rs_local2_mem.bytes));
   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_writable_mapping(1);
   sink_reset();
   build_two_locals(&b, make_global_rs_handle(), make_local_rs_handle(),
                    make_local2_rs_handle());
   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &b.args) ==
         d3d12_rt_state_object_private_size());
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   so = (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate;
   CHECK(d3d12_rt_state_object_static_sampler_set(so) != NULL);
   CHECK(sink_contains("static sampler set created: set 3, 4 samplers "
                       "(2 global + 2 local)"));
   CHECK(sink_contains("static samplers 4"));

   /* 后端收到的那一次集合：套号、个数、GPU 与 CPU 地址，句柄就是查询交出的那一个。 */
   CHECK(d3d12_fake_backend_bind_call_count() == 1);
   bind = d3d12_fake_backend_bind_call(0);
   CHECK(bind != NULL && bind->name != NULL &&
         strcmp(bind->name, "bind:heap_set_create") == 0);
   if (bind == NULL || bind->name == NULL || bind->cpu_address == NULL) {
      fprintf(stderr, "FAIL: the static sampler set is not recorded: %s",
              sink_buf);
      fails++;
   } else {
      CHECK(bind->set_index == D3D12_BIND_SET_STATIC_SAMPLERS);
      CHECK(bind->desc_count == 4);
      CHECK(bind->gpu_address != 0);
      CHECK(d3d12_rt_state_object_static_sampler_set(so) == bind->handle);

      /* 编码的次序：全局 s0、全局 s5、局部 1 的 s0（空间 1）、局部 2 的 s3。 */
      sampler_desc(&expected_desc[0], 0, 0, 1);
      sampler_desc(&expected_desc[1], 0, 5, 0);
      sampler_desc(&expected_desc[2], 1, 0, 0);
      sampler_desc(&expected_desc[3], 0, 3, 0);
      mapped = (const unsigned char *)bind->cpu_address;
      for (i = 0; i < 4; i++) {
         CHECK(d3d12_static_sampler_encode(d3d12_fake_rt_test_device(),
                                           &expected_desc[i], encoded));
         CHECK(memcmp(mapped + (size_t)i * D3D12_BIND_HW_DESCRIPTOR_BYTES,
                      encoded, sizeof(encoded)) == 0);
      }
      /* 合并表之后的绑定是清零的空描述符。 */
      for (i = 4u * D3D12_BIND_HW_DESCRIPTOR_BYTES;
           i < 5u * D3D12_BIND_HW_DESCRIPTOR_BYTES; i++)
         CHECK(mapped[i] == 0);
   }

   /* 销毁：先交回集合，再拆内嵌内存。 */
   d3d12_fake_backend_reset();
   core_table.pfnDestroyStateObject(make_device(), hStateObject);
   CHECK(d3d12_fake_backend_bind_call_count() == 1);
   bind = d3d12_fake_backend_bind_call(0);
   CHECK(bind != NULL && bind->name != NULL &&
         strcmp(bind->name, "bind:heap_set_destroy") == 0);

   d3d12_root_signature_destroy(make_device(), make_local2_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("static samplers: merged set of 4 (2 global + 2 local), encodings "
          "match\n");
}

/* 用例 13：第 3 套的两条拒绝。 */
static void
case_static_samplers_rejects(void)
{
   static struct rtp_build b;
   static D3D12DDI_STATIC_SAMPLER_0100 big_samplers[D3D12_RSIG_MAX_STATIC_SAMPLERS];
   D3D12DDI_HSTATEOBJECT_0054 hStateObject = make_state_object();
   const struct d3d12_root_signature *rs = NULL;
   UINT i;

   /* 两个局部根签名在同一个空间与寄存器上定义了不同的采样器（s0 空间 0，一个线性
    * 一个点采样）：规范要求定义相同，建立回 E_INVALIDARG 并写出两个子对象。 */
   create_global_root_signature_with_samplers();
   create_local_root_signature_sampler(make_local_rs_handle(), 0, 0, 1,
                                       rs_local_mem.bytes,
                                       sizeof(rs_local_mem.bytes));
   create_local_root_signature_sampler(make_local2_rs_handle(), 0, 0, 0,
                                       rs_local2_mem.bytes,
                                       sizeof(rs_local2_mem.bytes));
   d3d12_fake_backend_reset();
   sink_reset();
   build_two_locals(&b, make_global_rs_handle(), make_local_rs_handle(),
                    make_local2_rs_handle());
   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &b.args) == 0);
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         E_INVALIDARG);
   CHECK(sink_contains("local root signature subobject 3 defines static sampler "
                       "(space 0, register 0) differently from subobject 2"));
   CHECK(sink_contains("return 0x80070057"));

   /* 两个局部根签名定义的同一个采样器完全相同时仍然建立（各占一块，共 2 + 2 个）。 */
   hStateObject = make_state_object();
   d3d12_root_signature_destroy(make_device(), make_local2_rs_handle());
   create_local_root_signature_sampler(make_local2_rs_handle(), 0, 0, 1,
                                       rs_local2_mem.bytes,
                                       sizeof(rs_local2_mem.bytes));
   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_writable_mapping(1);
   sink_reset();
   build_two_locals(&b, make_global_rs_handle(), make_local_rs_handle(),
                    make_local2_rs_handle());
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   CHECK(sink_contains("static sampler set created: set 3, 4 samplers "
                       "(2 global + 2 local)"));
   core_table.pfnDestroyStateObject(make_device(), hStateObject);

   /* 合起来超过静态采样器上限：局部根签名 1 带 2032 个（上限），全局 2 个，共 2034
    * 个，建立回 E_INVALIDARG 并写出总数与来源。 */
   for (i = 0; i < D3D12_RSIG_MAX_STATIC_SAMPLERS; i++)
      sampler_desc(&big_samplers[i], 0, i, (i & 1) != 0);
   d3d12_fake_backend_set_writable_mapping(1);
   root_constants_param(&local_params[0], 1, 0, 1);
   memset(rs_big_mem.bytes, 0, sizeof(rs_big_mem.bytes));
   CHECK(create_root_signature_with_samplers(
      local_params, 1, big_samplers, D3D12_RSIG_MAX_STATIC_SAMPLERS,
      D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE, make_big_rs_handle(),
      RTP_RS_BIG_BYTES, &rs));
   CHECK(rs == (const struct d3d12_root_signature *)rs_big_mem.bytes);

   /* 局部根签名 2 换成不带采样器的一个：合并后是全局的 2 个加局部的 2032 个。 */
   d3d12_root_signature_destroy(make_device(), make_local2_rs_handle());
   root_constants_param(&local_params[0], 1, 0, 1);
   memset(rs_local2_mem.bytes, 0, sizeof(rs_local2_mem.bytes));
   rs = NULL;
   CHECK(create_root_signature(local_params, 1,
                               D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE,
                               make_local2_rs_handle(), &rs));
   hStateObject = make_state_object();
   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_writable_mapping(1);
   sink_reset();
   build_two_locals(&b, make_global_rs_handle(), make_big_rs_handle(),
                    make_local2_rs_handle());
   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &b.args) == 0);
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         E_INVALIDARG);
   CHECK(sink_contains("needs 2034 static sampler(s), 2 from the global root "
                       "signature plus 2032 from 2 local root signature(s), "
                       "which exceeds the 2032 static samplers"));

   d3d12_root_signature_destroy(make_device(), make_local2_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_big_rs_handle());
   printf("static samplers: conflicting and over-limit sets rejected\n");
}

/* ---- 用例 6、7、8、9：集合 ------------------------------------------------- */

/* 建一份集合。flags 是状态对象配置的标志，node_flags 是函数摘要每个结点的标志；
 * stack_size 是假后端交回的组栈大小。 */
static D3D12DDI_HSTATEOBJECT_0054
create_collection(struct rtp_build *b, unsigned flags,
                  D3D12DDI_EXPORT_SUMMARY_FLAGS node_flags, uint64_t stack_size)
{
   D3D12DDI_HSTATEOBJECT_0054 hCollection = make_second_state_object();

   d3d12_fake_backend_set_rt_pipeline_stack_size(stack_size);
   build_collection(b, make_global_rs_handle(), make_local_rs_handle(), flags,
                    node_flags);
   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &b->args) ==
         d3d12_rt_state_object_private_size());
   CHECK(core_table.pfnCreateStateObject(make_device(), &b->args, hCollection,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   return hCollection;
}

/* 用例 6：集合建成一条管线库。 */
static void
case_collection_library(void)
{
   static struct rtp_build b_collection;
   D3D12DDI_HSTATEOBJECT_0054 hCollection;
   const struct d3d12_rt_state_object *so;
   const struct d3d12_rt_export *entry;
   const struct d3d12_fake_backend_rt_pipeline_call *rec;
   struct d3d12_rt_state_object_info info;
   void *library;
   unsigned i;

   create_root_signatures();
   create_local_root_signature(1);
   d3d12_fake_backend_reset();
   sink_reset();
   hCollection = create_collection(&b_collection, 0,
                                   D3D12DDI_EXPORT_SUMMARY_FLAG_NONE, 128);
   so = (const struct d3d12_rt_state_object *)hCollection.pDrvPrivate;

   rec = d3d12_fake_backend_rt_pipeline_call(0);
   CHECK(rec != NULL && rec->name != NULL &&
         strcmp(rec->name, "rt:rt_pipeline_create") == 0);
   if (rec == NULL || rec->name == NULL ||
       strcmp(rec->name, "rt:rt_pipeline_create") != 0) {
      fprintf(stderr, "FAIL: the first backend call is not the library create: %s",
              sink_buf);
      fails++;
      return;
   }
   /* 库：阶段三、组三（光线生成、未命中、HG0），库接口的两个上限与推常量取自集合
    * 自己的两个配置与全局根签名。 */
   CHECK(rec->is_library);
   CHECK(rec->library_count == 0);
   CHECK(rec->stage_count == 3);
   CHECK(rec->group_count == 3);
   CHECK(rec->max_recursion_depth == 2);
   CHECK(rec->max_payload_size == 36);
   CHECK(rec->max_hit_attribute_size == 8);
   CHECK(rec->push_constant_size == 24);
   CHECK(rec->groups[0].type == 0 && rec->groups[0].general == 0);
   CHECK(rec->groups[1].type == 0 && rec->groups[1].general == 1);
   CHECK(rec->groups[2].type == 1 && rec->groups[2].closest_hit == 2);
   CHECK(rec->groups[2].any_hit == D3D12_RT_SHADER_UNUSED);

   CHECK(d3d12_rt_state_object_is_compiled(so));
   CHECK(d3d12_rt_state_object_get_info(so, &info));
   CHECK(info.type == D3D12DDI_STATE_OBJECT_TYPE_COLLECTION);
   CHECK(info.export_count == 4);
   CHECK(info.default_stack_size == 0);
   library = d3d12_rt_state_object_pipeline(so);
   CHECK(library != NULL);
   CHECK(sink_contains("created: collection library"));

   /* 标识来自库内的组句柄：光线生成与未命中是第 0、1 组；单独的命中着色器没有组。 */
   for (i = 0; i < 2; i++) {
      entry = d3d12_rt_state_object_export(so, i);
      CHECK(entry != NULL && entry->has_group && entry->group == i);
      if (entry != NULL)
         CHECK(entry->identifier[0] == 0x20 + i);
   }
   entry = d3d12_rt_state_object_export(so, 2);
   CHECK(entry != NULL && !entry->has_group && entry->identifier[0] == 0);
   entry = d3d12_rt_state_object_export(so, 3);
   CHECK(entry != NULL && entry->has_group && entry->group == 2);
   if (entry != NULL) {
      CHECK(entry->identifier[0] == 0x22);
      CHECK(entry->stack_size[D3D12_RT_GROUP_SHADER_CLOSEST_HIT] == 128);
      CHECK(entry->stack_size[D3D12_RT_GROUP_SHADER_ANY_HIT] == 0);
   }

   /* 销毁：后端收到同一个库。 */
   {
      const unsigned before =
         (unsigned)d3d12_fake_backend_rt_pipeline_call_count();

      sink_reset();
      core_table.pfnDestroyStateObject(make_device(), hCollection);
      CHECK((unsigned)d3d12_fake_backend_rt_pipeline_call_count() == before + 1);
      rec = d3d12_fake_backend_rt_pipeline_call((int)before);
      CHECK(rec != NULL && strcmp(rec->name, "rt:rt_pipeline_destroy") == 0);
      CHECK(rec->pipeline == library);
      CHECK(!d3d12_rt_state_object_is_compiled(so));
      CHECK(d3d12_rt_state_object_pipeline(so) == NULL);
   }

   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("collection library: 3 stages, 3 groups, identifiers from the "
          "library\n");
}

/* 用例 7：光追管线链接已编译的集合。管线自己的光线生成与未命中仍然建组，集合按库
 * 链接，集合的导出沿用集合里的标识与组栈大小（集合量的是 200，管线自己的是 128）。 */
static void
case_collection_linked(void)
{
   static struct rtp_build b_collection;
   static struct rtp_build b;
   D3D12DDI_HSTATEOBJECT_0054 hCollection;
   D3D12DDI_HSTATEOBJECT_0054 hStateObject;
   const struct d3d12_rt_state_object *collection;
   const struct d3d12_rt_state_object *so;
   const struct d3d12_rt_export *collection_entry;
   const struct d3d12_rt_export *entry;
   const struct d3d12_fake_backend_rt_pipeline_call *rec;
   struct d3d12_rt_state_object_info info;
   void *collection_library;
   unsigned base;

   create_root_signatures();
   create_local_root_signature(1);
   d3d12_fake_backend_reset();
   sink_reset();
   hCollection = create_collection(&b_collection, 0,
                                   D3D12DDI_EXPORT_SUMMARY_FLAG_NONE, 200);
   collection = (const struct d3d12_rt_state_object *)hCollection.pDrvPrivate;
   collection_library = d3d12_rt_state_object_pipeline(collection);
   collection_entry = d3d12_rt_state_object_export(collection, 3);
   CHECK(collection_library != NULL && collection_entry != NULL);

   base = (unsigned)d3d12_fake_backend_rt_pipeline_call_count();
   sink_reset();
   d3d12_fake_backend_set_rt_pipeline_stack_size(128);
   hStateObject = make_state_object();
   build_collection_pipeline(&b, 1, make_global_rs_handle(), hCollection,
                             &b_collection.subobjects[2]);
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   so = (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate;

   rec = d3d12_fake_backend_rt_pipeline_call((int)base);
   CHECK(rec != NULL && rec->name != NULL &&
         strcmp(rec->name, "rt:rt_pipeline_create") == 0);
   if (rec == NULL || rec->name == NULL ||
       strcmp(rec->name, "rt:rt_pipeline_create") != 0) {
      fprintf(stderr, "FAIL: the pipeline create is not recorded: %s", sink_buf);
      fails++;
      return;
   }
   /* 管线自己的两个通用组；集合按库链接，个数一。 */
   CHECK(!rec->is_library);
   CHECK(rec->library_count == 1);
   if (rec->library_count == 1)
      CHECK(rec->libraries[0] == collection_library);
   CHECK(rec->stage_count == 2);
   CHECK(rec->group_count == 2);
   CHECK(rec->groups[0].type == 0 && rec->groups[0].general == 0);
   CHECK(rec->groups[1].type == 0 && rec->groups[1].general == 1);
   CHECK(sink_contains("linked libraries 1, merged collections 0"));

   /* 集合提供的导出：标识沿用集合里的那一份，组号换算成它在最终管线里的位置（管线
    * 自己的 2 组在前，集合库里的第 2 组因此是 4），组栈大小按这个组号对最终管线量
    * （不抄集合里量出的 200）。 */
   entry = d3d12_rt_state_object_export(so, 3);
   CHECK(entry != NULL && entry->has_group);
   if (entry != NULL) {
      CHECK(memcmp(entry->identifier, collection_entry->identifier,
                   D3D12_RT_IDENTIFIER_BYTES) == 0);
      CHECK(entry->identifier[0] == 0x22);
      CHECK(entry->group == 4);
      CHECK(entry->stack_size[D3D12_RT_GROUP_SHADER_CLOSEST_HIT] ==
            D3D12_FAKE_BACKEND_RT_PIPELINE_STACK_SIZE);
   }
   CHECK(stack_size_query_recorded(base,
                                   d3d12_rt_state_object_pipeline(so), 4,
                                   D3D12_RT_GROUP_SHADER_CLOSEST_HIT));
   entry = d3d12_rt_state_object_export(so, 2);
   CHECK(entry != NULL && !entry->has_group && entry->identifier[0] == 0);
   /* 缺省栈大小：光线生成 128 + max(最近命中 128, 未命中 128) × 1 + 同一个值 × 1
    * + 2 × 可调用 0 = 384。 */
   CHECK(d3d12_rt_state_object_get_info(so, &info));
   CHECK(info.type == D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE);
   CHECK(info.export_count == 4);
   CHECK(info.default_stack_size == 384);

   /* 先销毁管线再销毁集合：运行时保证引用期间集合不被销毁，这里照同一次序。 */
   base = (unsigned)d3d12_fake_backend_rt_pipeline_call_count();
   core_table.pfnDestroyStateObject(make_device(), hStateObject);
   core_table.pfnDestroyStateObject(make_device(), hCollection);
   CHECK((unsigned)d3d12_fake_backend_rt_pipeline_call_count() == base + 2);

   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("collection linked: pipeline with 2 own groups, library linked, "
          "default stack %u bytes\n", (unsigned)info.default_stack_size);
}

/* ---- 用例 8 的两个集合的组合 ------------------------------------------------ */

/* 一份集合里的一个导出。has_local 为真时关联集合的局部根签名。 */
struct rtp_node_spec {
   const wchar_t *name;
   const wchar_t *mangled;
   int has_local;
};

/* 一份集合：DXIL 库（整份交出）、全局与局部根签名、两个配置、状态对象配置、可选的
 * 一个命中组，摘要只列 nodes 里的导出。config 由调用方提供（每个集合一份，互不覆盖）。 */
static void
build_collection_of(struct rtp_build *b, D3D12DDI_HROOTSIGNATURE global,
                    D3D12DDI_HROOTSIGNATURE local,
                    D3D12DDI_STATE_OBJECT_CONFIG_0054 *config,
                    const struct rtp_node_spec *nodes, unsigned node_count,
                    D3D12DDI_HIT_GROUP_DESC_0054 *hit_group)
{
   unsigned next = 0;
   unsigned i;

   memset(b, 0, sizeof(*b));
   b->library.pDXILLibrary = (const UINT *)rtp_container;
   b->library.NumExports = 0;
   b->library.pExports = NULL;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY,
                 &b->library);

   b->global_rs.hGlobalRootSignature = global;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE,
                 &b->global_rs);

   b->local_rs.hLocalRootSignature = local;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE,
                 &b->local_rs);

   b->shader_config.MaxPayloadSizeInBytes = 36;
   b->shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b->shader_config);

   b->pipeline_config.MaxTraceRecursionDepth = 2;
   b->pipeline_config.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE;
   add_subobject(b, next++,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b->pipeline_config);

   config->Flags = (D3D12DDI_STATE_OBJECT_FLAGS)0;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG,
                 config);

   if (hit_group != NULL)
      add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP,
                    hit_group);

   b->args.Type = D3D12DDI_STATE_OBJECT_TYPE_COLLECTION;
   b->args.pSubobjects = b->subobjects;

   for (i = 0; i < node_count; i++) {
      b->nodes[i].ExportNameUnmangled = nodes[i].name;
      b->nodes[i].ExportNameMangled = nodes[i].mangled;
      b->nodes[i].NumAssociatedSubobjects = nodes[i].has_local ? 2u : 1u;
      b->node_assoc[i][0] = &b->subobjects[1];
      b->node_assoc[i][1] = &b->subobjects[2];
      b->nodes[i].ppAssociatedSubobjects = b->node_assoc[i];
      b->nodes[i].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   }
   b->summary.NumExportedFunctions = node_count;
   b->summary.pSummaries = b->nodes;
   b->summary.OverallFlags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b->summary);

   b->args.NumSubobjects = next;
   b->node_count = node_count;
}

/* 两条引用两个已有集合的光追管线用的集合子对象（逐例重置）。 */
static D3D12DDI_EXISTING_COLLECTION_DESC_0054 two_collections[2];

/* 一条引用两个已有集合的光追管线：自己没有 DXIL 库，四个导出来自两个集合（两边的
 * 导出表都是"全部"）。命中组与它的着色器关联命中那个集合的局部根签名子对象。 */
static void
build_two_collection_pipeline(struct rtp_build *b, D3D12DDI_HROOTSIGNATURE global,
                              D3D12DDI_HSTATEOBJECT_0054 first,
                              D3D12DDI_HSTATEOBJECT_0054 second,
                              const D3D12DDI_STATE_SUBOBJECT_0054 *hit_local_rs)
{
   static const struct rtp_node_spec nodes[4] = {
      { L"rtp_raygen", L"?rtp_raygen@@YAXXZ", 0 },
      { L"rtp_miss0", L"?rtp_miss0@@YAXURtpPayload@@@Z", 0 },
      { L"rtp_hg0_chit",
        L"?rtp_hg0_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
        1 },
      { L"HG0", NULL, 1 },
   };
   unsigned next = 0;
   unsigned i;

   memset(b, 0, sizeof(*b));
   b->global_rs.hGlobalRootSignature = global;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE,
                 &b->global_rs);

   b->shader_config.MaxPayloadSizeInBytes = 36;
   b->shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b->shader_config);

   b->pipeline_config.MaxTraceRecursionDepth = 2;
   b->pipeline_config.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE;
   add_subobject(b, next++,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b->pipeline_config);

   memset(two_collections, 0, sizeof(two_collections));
   two_collections[0].hExistingCollection = first;
   two_collections[1].hExistingCollection = second;
   for (i = 0; i < 2; i++)
      add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION,
                    &two_collections[i]);

   b->args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   b->args.pSubobjects = b->subobjects;

   for (i = 0; i < 4; i++) {
      b->nodes[i].ExportNameUnmangled = nodes[i].name;
      b->nodes[i].ExportNameMangled = nodes[i].mangled;
      b->nodes[i].NumAssociatedSubobjects = nodes[i].has_local ? 2u : 1u;
      b->node_assoc[i][0] = &b->subobjects[0];
      b->node_assoc[i][1] = hit_local_rs;
      b->nodes[i].ppAssociatedSubobjects = b->node_assoc[i];
      b->nodes[i].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   }
   b->summary.NumExportedFunctions = 4;
   b->summary.pSummaries = b->nodes;
   b->summary.OverallFlags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b->summary);

   b->args.NumSubobjects = next;
   b->node_count = 4;
}

/* 用例 8：两个集合加一条光追管线（探针 rtp_collection 的组合）。两个集合的导出表都是
 * "全部"（NumExports 为 0），导出按名字找到真正定义它的那个集合；管线自己没有阶段与组，
 * 按库链接两条，集合与管线对同名导出回同一个标识。 */
static void
case_collection_two_linked(void)
{
   static struct rtp_build b_raygen;
   static struct rtp_build b_hit;
   static struct rtp_build b;
   static D3D12DDI_STATE_OBJECT_CONFIG_0054 configs[2];
   static D3D12DDI_HIT_GROUP_DESC_0054 hit_group;
   static const struct rtp_node_spec raygen_nodes[2] = {
      { L"rtp_raygen", L"?rtp_raygen@@YAXXZ", 0 },
      { L"rtp_miss0", L"?rtp_miss0@@YAXURtpPayload@@@Z", 0 },
   };
   static const struct rtp_node_spec hit_nodes[2] = {
      { L"rtp_hg0_chit",
        L"?rtp_hg0_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
        1 },
      { L"HG0", NULL, 1 },
   };
   D3D12DDI_HSTATEOBJECT_0054 hRaygen = make_second_state_object();
   D3D12DDI_HSTATEOBJECT_0054 hHit = make_third_state_object();
   D3D12DDI_HSTATEOBJECT_0054 hStateObject = make_state_object();
   const struct d3d12_rt_state_object *raygen;
   const struct d3d12_rt_state_object *hit;
   const struct d3d12_rt_state_object *so;
   const struct d3d12_rt_export *entry;
   const struct d3d12_rt_export *source;
   const struct d3d12_fake_backend_rt_pipeline_call *rec;
   struct d3d12_rt_state_object_info info;
   void *libraries[2];
   unsigned base;
   unsigned i;

   create_root_signatures();
   create_local_root_signature(1);
   d3d12_fake_backend_reset();
   sink_reset();

   /* 集合 1：光线生成与一个未命中。 */
   d3d12_fake_backend_set_rt_pipeline_stack_size(128);
   build_collection_of(&b_raygen, make_global_rs_handle(), make_local_rs_handle(),
                       &configs[0], raygen_nodes, 2, NULL);
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_raygen.args, hRaygen,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   raygen = (const struct d3d12_rt_state_object *)hRaygen.pDrvPrivate;
   CHECK(d3d12_rt_state_object_is_compiled(raygen));
   CHECK(d3d12_rt_state_object_get_info(raygen, &info) && info.export_count == 2);

   /* 集合 2：一个命中组与它的最近命中着色器。 */
   memset(&hit_group, 0, sizeof(hit_group));
   hit_group.HitGroupExport = L"HG0";
   hit_group.Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   hit_group.ClosestHitShaderImport = L"rtp_hg0_chit";
   build_collection_of(&b_hit, make_global_rs_handle(), make_local_rs_handle(),
                       &configs[1], hit_nodes, 2, &hit_group);
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_hit.args, hHit,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   hit = (const struct d3d12_rt_state_object *)hHit.pDrvPrivate;
   CHECK(d3d12_rt_state_object_is_compiled(hit));
   CHECK(d3d12_rt_state_object_get_info(hit, &info) && info.export_count == 2);

   libraries[0] = d3d12_rt_state_object_pipeline(raygen);
   libraries[1] = d3d12_rt_state_object_pipeline(hit);
   CHECK(libraries[0] != NULL && libraries[1] != NULL &&
         libraries[0] != libraries[1]);

   /* 管线：两条集合按库链接，自己没有阶段与组。 */
   base = (unsigned)d3d12_fake_backend_rt_pipeline_call_count();
   sink_reset();
   build_two_collection_pipeline(&b, make_global_rs_handle(), hRaygen, hHit,
                                 &b_hit.subobjects[2]);
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   so = (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate;

   rec = d3d12_fake_backend_rt_pipeline_call((int)base);
   CHECK(rec != NULL && rec->name != NULL &&
         strcmp(rec->name, "rt:rt_pipeline_create") == 0);
   if (rec == NULL || rec->name == NULL ||
       strcmp(rec->name, "rt:rt_pipeline_create") != 0) {
      fprintf(stderr, "FAIL: the pipeline create is not recorded: %s", sink_buf);
      fails++;
      return;
   }
   CHECK(!rec->is_library);
   CHECK(rec->library_count == 2);
   CHECK(rec->stage_count == 0);
   CHECK(rec->group_count == 0);
   if (rec->library_count == 2) {
      CHECK(rec->libraries[0] == libraries[0]);
      CHECK(rec->libraries[1] == libraries[1]);
   }
   CHECK(sink_contains("linked libraries 2, merged collections 0"));

   /* 四个导出都在管线里，标识与提供它的那个集合逐字节相同（同一个标识）。 */
   CHECK(d3d12_rt_state_object_get_info(so, &info));
   CHECK(info.export_count == 4);
   for (i = 0; i < 4; i++) {
      entry = d3d12_rt_state_object_export(so, i);
      CHECK(entry != NULL && entry->name != NULL);
      if (entry == NULL || entry->name == NULL)
         continue;
      source = d3d12_rt_state_object_export(
         raygen, d3d12_rt_state_object_find_export(raygen, entry->name));
      if (source == NULL)
         source = d3d12_rt_state_object_export(
            hit, d3d12_rt_state_object_find_export(hit, entry->name));
      CHECK(source != NULL);
      if (source == NULL)
         continue;
      CHECK(entry->has_group == source->has_group);
      CHECK(memcmp(entry->identifier, source->identifier,
                   D3D12_RT_IDENTIFIER_BYTES) == 0);
      CHECK(memcmp(entry->stack_size, source->stack_size,
                   sizeof(entry->stack_size)) == 0);
   }
   /* 两个集合各两个导出：光线生成、未命中来自集合 1，命中组与它的着色器来自集合 2。 */
   CHECK(d3d12_rt_state_object_find_export(so, L"rtp_raygen") == 0);
   CHECK(d3d12_rt_state_object_find_export(so, L"rtp_miss0") == 1);
   CHECK(d3d12_rt_state_object_find_export(so, L"rtp_hg0_chit") == 2);
   CHECK(d3d12_rt_state_object_find_export(so, L"HG0") == 3);
   entry = d3d12_rt_state_object_export(so, 3);
   CHECK(entry != NULL && entry->has_group);
   /* 标识来自集合 2 的库内第 0 组，与集合里的那一份逐字节相同。 */
   if (entry != NULL)
      CHECK(entry->identifier[0] == 0x20);
   /* 缺省栈大小按两个集合量出来的 128：光线生成 128 + max(最近命中 128, 未命中 128) ×
    * 1 + 同一个值 × (2 - 1) + 0 = 384。 */
   CHECK(info.default_stack_size == 384);

   base = (unsigned)d3d12_fake_backend_rt_pipeline_call_count();
   core_table.pfnDestroyStateObject(make_device(), hStateObject);
   core_table.pfnDestroyStateObject(make_device(), hHit);
   core_table.pfnDestroyStateObject(make_device(), hRaygen);
   CHECK((unsigned)d3d12_fake_backend_rt_pipeline_call_count() == base + 3);

   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("two collections linked: 4 exports, 0 own stages, identifiers match\n");
}

/* 用例 10：集合带 ALLOW_EXTERNAL_DEPENDENCIES_ON_LOCAL_DEFINITIONS 而依赖都在集合内
 * 解开：标志是"允许"，仍然建成库。 */
static void
case_collection_external_flag(void)
{
   static struct rtp_build b_collection;
   D3D12DDI_HSTATEOBJECT_0054 hCollection;
   const struct d3d12_rt_state_object *so;
   const struct d3d12_fake_backend_rt_pipeline_call *rec;
   struct d3d12_rt_state_object_info info;

   create_root_signatures();
   create_local_root_signature(1);
   d3d12_fake_backend_reset();
   sink_reset();
   hCollection = create_collection(
      &b_collection,
      (unsigned)
         D3D12DDI_STATE_OBJECT_FLAG_ALLOW_EXTERNAL_DEPENDENCIES_ON_LOCAL_DEFINITIONS,
      D3D12DDI_EXPORT_SUMMARY_FLAG_NONE, 128);
   so = (const struct d3d12_rt_state_object *)hCollection.pDrvPrivate;

   rec = d3d12_fake_backend_rt_pipeline_call(0);
   CHECK(rec != NULL && rec->name != NULL &&
         strcmp(rec->name, "rt:rt_pipeline_create") == 0);
   CHECK(rec != NULL && rec->is_library);
   CHECK(rec != NULL && rec->stage_count == 3);
   CHECK(rec != NULL && rec->group_count == 3);
   CHECK(d3d12_rt_state_object_is_compiled(so));
   CHECK(d3d12_rt_state_object_get_info(so, &info));
   CHECK(info.type == D3D12DDI_STATE_OBJECT_TYPE_COLLECTION);
   CHECK(info.export_count == 4);
   CHECK(sink_contains("created: collection library"));
   CHECK(!sink_contains("depends on definitions outside it"));

   core_table.pfnDestroyStateObject(make_device(), hCollection);
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("collection external flag: 3 stages, 3 groups, built as a library\n");
}

/* 用例 9：延迟编译的集合。带 ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS 且
 * 摘要里有未解析标志时集合不建库，引用它的管线把它的导出译进自己。 */
static void
case_collection_deferred(void)
{
   static struct rtp_build b_collection;
   static struct rtp_build b;
   D3D12DDI_HSTATEOBJECT_0054 hCollection;
   D3D12DDI_HSTATEOBJECT_0054 hStateObject;
   const struct d3d12_rt_state_object *collection;
   const struct d3d12_rt_state_object *so;
   const struct d3d12_rt_export *entry;
   const struct d3d12_fake_backend_rt_pipeline_call *rec;
   struct d3d12_rt_state_object_info info;
   unsigned base;

   create_root_signatures();
   create_local_root_signature(1);
   d3d12_fake_backend_reset();
   sink_reset();
   hCollection = create_collection(
      &b_collection,
      (unsigned)
         D3D12DDI_STATE_OBJECT_FLAG_ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS,
      D3D12DDI_EXPORT_SUMMARY_FLAG_UNRESOLVED_FUNCTIONS, 128);
   collection = (const struct d3d12_rt_state_object *)hCollection.pDrvPrivate;

   /* 集合一次也没有到后端；导出表有名无标识。 */
   CHECK((unsigned)d3d12_fake_backend_rt_pipeline_call_count() == 0);
   CHECK(!d3d12_rt_state_object_is_compiled(collection));
   CHECK(d3d12_rt_state_object_pipeline(collection) == NULL);
   CHECK(d3d12_rt_state_object_get_info(collection, &info));
   CHECK(info.type == D3D12DDI_STATE_OBJECT_TYPE_COLLECTION);
   CHECK(info.export_count == 4);
   CHECK(info.default_stack_size == 0);
   CHECK(!d3d12_rt_state_object_export(collection, 0)->has_group);
   CHECK(sink_contains("created: collection deferred"));

   /* 引用它的管线把它的导出并入本次翻译。 */
   hStateObject = make_state_object();
   build_collection_pipeline(&b, 0, make_global_rs_handle(), hCollection,
                             &b_collection.subobjects[2]);
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   so = (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate;
   rec = d3d12_fake_backend_rt_pipeline_call(0);
   CHECK(rec != NULL && rec->name != NULL &&
         strcmp(rec->name, "rt:rt_pipeline_create") == 0);
   if (rec == NULL || rec->name == NULL ||
       strcmp(rec->name, "rt:rt_pipeline_create") != 0) {
      fprintf(stderr, "FAIL: the pipeline create is not recorded: %s", sink_buf);
      fails++;
      return;
   }
   CHECK(!rec->is_library);
   CHECK(rec->library_count == 0);
   CHECK(rec->stage_count == 3);
   CHECK(rec->group_count == 3);
   CHECK(rec->groups[2].type == 1 && rec->groups[2].closest_hit == 2);
   CHECK(sink_contains("linked libraries 0, merged collections 1"));

   entry = d3d12_rt_state_object_export(so, 3);
   CHECK(entry != NULL && entry->has_group && entry->group == 2);
   if (entry != NULL)
      CHECK(entry->identifier[0] == 0x22);
   CHECK(d3d12_rt_state_object_get_info(so, &info));
   CHECK(info.default_stack_size == 384);

   base = (unsigned)d3d12_fake_backend_rt_pipeline_call_count();
   core_table.pfnDestroyStateObject(make_device(), hStateObject);
   core_table.pfnDestroyStateObject(make_device(), hCollection);
   /* 延迟的集合没有库，销毁只交回管线一条。 */
   CHECK((unsigned)d3d12_fake_backend_rt_pipeline_call_count() == base + 1);

   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("collection deferred: no library built, merged into the pipeline\n");
}

/* ---- 用例 14：四个属性入口 -------------------------------------------------
 *
 * 名字的几种形式与栈大小：光线生成、未命中、可调用按导出名问；命中组按
 * "组名::closesthit"、"::anyhit"、"::intersection" 三种后缀问组里那个位置；命中组不带
 * 后缀、组里没有那个位置、后缀大小写不符、单独的命中着色器名、不存在的名字都回
 * 0xffffffff，标识回空。管线栈大小回建成时算出的 768（组合 A），设定之后回新值，
 * 派发读的摘要（d3d12_rt_state_object_info 的 default_stack_size）随之变；集合回 0，
 * 设定被忽略并写一行原因。
 */
static void
case_properties(void)
{
   static const wchar_t *const identifier_names[] = {
      L"rtp_raygen", L"rtp_miss0", L"rtp_miss1",
      L"rtp_call",   L"HG0",       L"HG1",
      L"HG2",
   };
   static struct rtp_build b;
   static struct rtp_build b_collection;
   D3D12DDI_HSTATEOBJECT_0054 hStateObject = make_state_object();
   D3D12DDI_HSTATEOBJECT_0054 hCollection;
   struct d3d12_rt_state_object_info info;
   const struct d3d12_rt_export *entry;
   const D3D12DDI_HSTATEOBJECT_0054 null_object = {0};
   void *identifier;
   unsigned i;

   create_root_signatures();
   create_local_root_signature(1);
   d3d12_fake_backend_reset();
   sink_reset();
   build_hello_world(&b, make_global_rs_handle(), make_local_rs_handle());
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);

   /* 标识：七种有后端组的导出回的就是导出表里的那 32 字节（与对象里逐字节相同）。 */
   for (i = 0; i < sizeof(identifier_names) / sizeof(identifier_names[0]); i++) {
      const unsigned index =
         d3d12_rt_state_object_find_export((const struct d3d12_rt_state_object *)
                                              hStateObject.pDrvPrivate,
                                           identifier_names[i]);

      identifier = core_table.pfnGetShaderIdentifier(hStateObject,
                                                     identifier_names[i]);
      CHECK(identifier != NULL);
      entry = d3d12_rt_state_object_export(
         (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate, index);
      CHECK(entry != NULL && entry->has_group);
      if (identifier != NULL && entry != NULL)
         CHECK(memcmp(identifier, entry->identifier,
                      D3D12_RT_IDENTIFIER_BYTES) == 0);
   }

   /* 标识回空的四种形式：单个命中着色器、带 "::" 的名字、不在导出表里的名字、空
    * 名字。每种写一行原因。 */
   CHECK(core_table.pfnGetShaderIdentifier(hStateObject, L"rtp_hg1_ahit") == NULL);
   CHECK(sink_contains("has no shader group in this state object"));
   CHECK(core_table.pfnGetShaderIdentifier(hStateObject, L"HG0::closesthit") ==
         NULL);
   CHECK(sink_contains("names a single shader of a hit group"));
   CHECK(core_table.pfnGetShaderIdentifier(hStateObject, L"rtp_none") == NULL);
   CHECK(sink_contains("is not in the export table, no identifier is returned"));
   CHECK(core_table.pfnGetShaderIdentifier(hStateObject, NULL) == NULL);
   CHECK(sink_contains("pExportName is NULL, no identifier is returned"));

   /* 栈大小：通用组三例、命中组的三个位置各一例，都是假后端交回的 128。 */
   CHECK(core_table.pfnGetShaderStackSize(hStateObject, L"rtp_raygen") ==
         D3D12_FAKE_BACKEND_RT_PIPELINE_STACK_SIZE);
   CHECK(core_table.pfnGetShaderStackSize(hStateObject, L"rtp_miss1") ==
         D3D12_FAKE_BACKEND_RT_PIPELINE_STACK_SIZE);
   CHECK(core_table.pfnGetShaderStackSize(hStateObject, L"rtp_call") ==
         D3D12_FAKE_BACKEND_RT_PIPELINE_STACK_SIZE);
   CHECK(core_table.pfnGetShaderStackSize(hStateObject, L"HG0::closesthit") ==
         D3D12_FAKE_BACKEND_RT_PIPELINE_STACK_SIZE);
   CHECK(core_table.pfnGetShaderStackSize(hStateObject, L"HG1::anyhit") ==
         D3D12_FAKE_BACKEND_RT_PIPELINE_STACK_SIZE);
   CHECK(core_table.pfnGetShaderStackSize(hStateObject, L"HG2::intersection") ==
         D3D12_FAKE_BACKEND_RT_PIPELINE_STACK_SIZE);
   /* 修饰名也认。 */
   CHECK(core_table.pfnGetShaderStackSize(hStateObject, L"?rtp_raygen@@YAXXZ") ==
         D3D12_FAKE_BACKEND_RT_PIPELINE_STACK_SIZE);

   /* 0xffffffff 的几种形式：命中组不带后缀、组里没有那个位置、后缀大小写不符（按
    * 未知处理）、单个命中着色器名、不存在的名字、没有组名的 "::" 形式、空名字。 */
   CHECK(core_table.pfnGetShaderStackSize(hStateObject, L"HG0") == 0xffffffffu);
   CHECK(sink_contains("is a hit group; its stack size is queried per shader"));
   CHECK(core_table.pfnGetShaderStackSize(hStateObject, L"HG0::anyhit") ==
         0xffffffffu);
   CHECK(sink_contains("has no anyhit shader"));
   CHECK(core_table.pfnGetShaderStackSize(hStateObject, L"HG0::AnyHit") ==
         0xffffffffu);
   CHECK(core_table.pfnGetShaderStackSize(hStateObject, L"rtp_hg1_ahit") ==
         0xffffffffu);
   CHECK(core_table.pfnGetShaderStackSize(hStateObject, L"rtp_none") ==
         0xffffffffu);
   CHECK(sink_contains("is not in the export table, return 0xffffffff"));
   CHECK(core_table.pfnGetShaderStackSize(hStateObject, L"::closesthit") ==
         0xffffffffu);
   CHECK(sink_contains("has no hit group name in front of the"));
   CHECK(core_table.pfnGetShaderStackSize(hStateObject, NULL) == 0xffffffffu);
   CHECK(sink_contains("pExportName is NULL, return 0xffffffff"));

   /* 管线栈大小：建成时是按规范公式算出的 768；设定之后回新值，派发读的摘要随之变；
    * 0 是合法取值（应用自己保证够用）。 */
   CHECK(core_table.pfnGetPipelineStackSize(hStateObject) == 768);
   core_table.pfnSetPipelineStackSize(hStateObject, 4096);
   CHECK(core_table.pfnGetPipelineStackSize(hStateObject) == 4096);
   memset(&info, 0, sizeof(info));
   CHECK(d3d12_rt_state_object_get_info(
            (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate,
            &info));
   CHECK(info.default_stack_size == 4096);
   core_table.pfnSetPipelineStackSize(hStateObject, 0);
   CHECK(core_table.pfnGetPipelineStackSize(hStateObject) == 0);
   core_table.pfnSetPipelineStackSize(hStateObject, 768);
   CHECK(core_table.pfnGetPipelineStackSize(hStateObject) == 768);

   /* 销毁之后三个查询与设定都写一行原因、不再碰对象。 */
   core_table.pfnDestroyStateObject(make_device(), hStateObject);
   CHECK(core_table.pfnGetPipelineStackSize(hStateObject) == 0);
   CHECK(core_table.pfnGetShaderIdentifier(hStateObject, L"rtp_raygen") == NULL);
   CHECK(core_table.pfnGetShaderStackSize(hStateObject, L"rtp_raygen") ==
         0xffffffffu);
   core_table.pfnSetPipelineStackSize(hStateObject, 4096);
   CHECK(sink_contains("has no created marker"));
   /* 空句柄。 */
   CHECK(core_table.pfnGetShaderIdentifier(null_object, L"rtp_raygen") == NULL);
   CHECK(core_table.pfnGetShaderStackSize(null_object, L"rtp_raygen") ==
         0xffffffffu);
   CHECK(core_table.pfnGetPipelineStackSize(null_object) == 0);
   core_table.pfnSetPipelineStackSize(null_object, 4096);

   /* 集合：标识保持原值（库内的组句柄），管线栈大小回 0，设定被忽略、当前值不变。 */
   sink_reset();
   hCollection = create_collection(&b_collection, 0,
                                   D3D12DDI_EXPORT_SUMMARY_FLAG_NONE, 128);
   CHECK(core_table.pfnGetShaderIdentifier(hCollection, L"rtp_raygen") != NULL);
   CHECK(core_table.pfnGetPipelineStackSize(hCollection) == 0);
   core_table.pfnSetPipelineStackSize(hCollection, 4096);
   CHECK(core_table.pfnGetPipelineStackSize(hCollection) == 0);
   CHECK(sink_contains("not a ray tracing pipeline"));
   CHECK(sink_contains("is ignored, the current value stays 0 byte(s)"));
   core_table.pfnDestroyStateObject(make_device(), hCollection);

   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("properties: four entries, identifiers, stack sizes, pipeline stack "
          "768 -> 4096 bytes\n");
}

/* ---- 用例 4：拒绝 ---------------------------------------------------------- */

/* 一次拒绝：大小入口回 0、建立回 expected、日志含 part、对象没有建成、销毁不调
 * 后端。create_hr 与 handles_hr 是假后端要注入的失败码（S_OK 表示不注入）。 */
static void
expect_reject(const char *title, struct rtp_build *b, HRESULT expected,
              const char *part, long create_hr, long handles_hr,
              int size_rejected)
{
   D3D12DDI_HSTATEOBJECT_0054 hStateObject = make_state_object();
   const struct d3d12_rt_state_object *so =
      (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate;
   unsigned before;

   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_rt_pipeline_create_hr(create_hr);
   d3d12_fake_backend_set_rt_pipeline_handles_hr(handles_hr);
   sink_reset();
   /* 建立前的检查就拒绝时大小入口回 0；翻译与后端失败发生在检查之后，大小入口
    * 仍然回私有内存的字节数。 */
   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &b->args) ==
         (size_rejected ? 0 : d3d12_rt_state_object_private_size()));
   CHECK(core_table.pfnCreateStateObject(make_device(), &b->args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         expected);
   if (!sink_contains(part)) {
      fprintf(stderr, "FAIL %s: the log has no '%s'\n%s", title, part, sink_buf);
      fails++;
   }
   CHECK(!d3d12_rt_state_object_get_info(so, NULL));
   CHECK(d3d12_rt_state_object_pipeline(so) == NULL);

   /* 没有建成的对象：销毁只写一行原因，不调后端。 */
   before = (unsigned)d3d12_fake_backend_rt_pipeline_call_count();
   sink_reset();
   core_table.pfnDestroyStateObject(make_device(), hStateObject);
   CHECK((unsigned)d3d12_fake_backend_rt_pipeline_call_count() == before);

   d3d12_fake_backend_set_rt_pipeline_create_hr(S_OK);
   d3d12_fake_backend_set_rt_pipeline_handles_hr(S_OK);
   printf("%s: rejected, %s\n", title, part);
}

/* 取组句柄失败：管线已经建出，失败处按倒序拆掉它。 */
static void
case_group_handle_failure(void)
{
   static struct rtp_build b;
   D3D12DDI_HSTATEOBJECT_0054 hStateObject = make_state_object();
   const struct d3d12_fake_backend_rt_pipeline_call *create_rec;
   const struct d3d12_fake_backend_rt_pipeline_call *rec;
   unsigned count;
   void *pipeline;

   create_root_signatures();
   create_local_root_signature(1);
   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_rt_pipeline_handles_hr(E_FAIL);
   sink_reset();
   build_simple(&b, make_global_rs_handle(), make_local_rs_handle());

   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         E_FAIL);
   CHECK(sink_contains("could not read the handles"));
   create_rec = d3d12_fake_backend_rt_pipeline_call(0);
   CHECK(create_rec != NULL && create_rec->pipeline != NULL);
   pipeline = create_rec != NULL ? create_rec->pipeline : NULL;
   /* 建出的管线按倒序交回销毁：记录里最后一个光追管线调用是销毁，句柄相同。 */
   count = (unsigned)d3d12_fake_backend_rt_pipeline_call_count();
   CHECK(count >= 3);
   rec = d3d12_fake_backend_rt_pipeline_call((int)count - 1);
   CHECK(rec != NULL && strcmp(rec->name, "rt:rt_pipeline_destroy") == 0);
   CHECK(rec->pipeline == pipeline);
   CHECK(d3d12_rt_state_object_pipeline(
            (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate) ==
         NULL);

   d3d12_fake_backend_set_rt_pipeline_handles_hr(S_OK);
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("group handles: rejected, the built pipeline is released\n");
}

static void
case_rejects(void)
{
   static struct rtp_build b;
   D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 null_global;

   create_root_signatures();
   create_local_root_signature(1);

   /* 类型 4（可执行状态对象）。 */
   build_simple(&b, make_global_rs_handle(), make_local_rs_handle());
   b.args.Type = D3D12DDI_STATE_OBJECT_TYPE_EXECUTABLE;
   expect_reject("type 4", &b, E_NOTIMPL, "executable state object", S_OK,
                 S_OK, 1);

   /* 集合带 ALLOW_EXTERNAL_DEPENDENCIES_ON_LOCAL_DEFINITIONS，而命中组导入的着色器
    * 在集合里没有定义：集合要自洽，追加也补不上这类定义，按不合格拒绝并写原因。 */
   build_collection(&b, make_global_rs_handle(), make_local_rs_handle(), 0x2,
                    D3D12DDI_EXPORT_SUMMARY_FLAG_NONE);
   b.hit_groups[0].ClosestHitShaderImport = L"rtp_ghost";
   expect_reject("collection external definition missing", &b, E_INVALIDARG,
                 "depends on definitions outside it", S_OK, S_OK, 1);

   /* 同一个标志，而库里没有定义摘要列出的导出（库只交出光线生成）：同样按不合格
    * 拒绝，原因里写出那个导出名。 */
   build_collection(&b, make_global_rs_handle(), make_local_rs_handle(), 0x2,
                    D3D12DDI_EXPORT_SUMMARY_FLAG_NONE);
   {
      static D3D12DDI_EXPORT_DESC_0054 raygen_only[1];

      memset(raygen_only, 0, sizeof(raygen_only));
      raygen_only[0].Name = L"rtp_raygen";
      b.library.NumExports = 1;
      b.library.pExports = raygen_only;
   }
   expect_reject("collection export missing", &b, E_INVALIDARG,
                 "is not defined by any DXIL library", S_OK, S_OK, 1);

   /* 不能立刻编译的集合：缺着色器配置，又没有带延迟标志。 */
   build_collection_without_shader_config(&b, make_global_rs_handle(),
                                          make_local_rs_handle());
   expect_reject("collection without shader config", &b, E_INVALIDARG,
                 "no raytracing shader config", S_OK, S_OK, 1);

   /* 集合里命中组引用的着色器不在摘要里：组无法创建。 */
   build_collection(&b, make_global_rs_handle(), make_local_rs_handle(), 0,
                    D3D12DDI_EXPORT_SUMMARY_FLAG_NONE);
   b.hit_groups[0].ClosestHitShaderImport = L"rtp_ghost";
   expect_reject("hit group import missing", &b, E_INVALIDARG,
                 "which the function summary does not list", S_OK, S_OK, 1);

   /* 已有的集合子对象：句柄为空，或指向的不是集合。 */
   build_collection_pipeline(&b, 0, make_global_rs_handle(),
                             (D3D12DDI_HSTATEOBJECT_0054){0}, NULL);
   expect_reject("null existing collection", &b, E_INVALIDARG,
                 "NULL hExistingCollection", S_OK, S_OK, 1);

   {
      /* 一个已经建成的光追管线当集合交进来：类型不是 0。 */
      static struct rtp_build other;
      D3D12DDI_HSTATEOBJECT_0054 hPipeline = make_second_state_object();

      build_simple(&other, make_global_rs_handle(), make_local_rs_handle());
      d3d12_fake_backend_reset();
      CHECK(core_table.pfnCreateStateObject(make_device(), &other.args, hPipeline,
                                           (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
            S_OK);
      build_collection_pipeline(&b, 0, make_global_rs_handle(), hPipeline, NULL);
      expect_reject("existing collection of another type", &b, E_INVALIDARG,
                    "can only link a collection", S_OK, S_OK, 1);
      core_table.pfnDestroyStateObject(make_device(), hPipeline);
   }

   /* 翻译失败：摘要里的导出名不在库里（库里没有 rtp_ghost）。放在第一个结点，
    * 翻译在它上面就失败。 */
   build_simple(&b, make_global_rs_handle(), make_local_rs_handle());
   b.nodes[0].ExportNameUnmangled = L"rtp_ghost";
   b.nodes[0].ExportNameMangled = L"?rtp_ghost@@YAXXZ";
   expect_reject("translation", &b, E_FAIL, "no export named", S_OK, S_OK,
                 0);

   /* 缺着色器配置与缺管线配置。 */
   build_simple(&b, make_global_rs_handle(), make_local_rs_handle());
   b.subobjects[3].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_NODE_MASK;
   {
      static D3D12DDI_NODE_MASK_0054 node_mask = {1};

      b.subobjects[3].pDesc = &node_mask;
      expect_reject("no shader config", &b, E_INVALIDARG,
                    "no raytracing shader config", S_OK, S_OK, 1);
   }

   build_simple(&b, make_global_rs_handle(), make_local_rs_handle());
   b.subobjects[4].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_NODE_MASK;
   {
      static D3D12DDI_NODE_MASK_0054 node_mask = {1};

      b.subobjects[4].pDesc = &node_mask;
      expect_reject("no pipeline config", &b, E_INVALIDARG,
                    "no raytracing pipeline config", S_OK, S_OK, 1);
   }

   /* 全局根签名句柄为空。 */
   build_simple(&b, make_global_rs_handle(), make_local_rs_handle());
   memset(&null_global, 0, sizeof(null_global));
   b.global_rs = null_global;
   expect_reject("null global root signature", &b, E_INVALIDARG,
                 "hGlobalRootSignature", S_OK, S_OK, 1);

   /* 后端建管线失败。 */
   build_simple(&b, make_global_rs_handle(), make_local_rs_handle());
   expect_reject("backend create", &b, E_FAIL,
                 "could not create the ray tracing pipeline", E_FAIL, S_OK, 0);

   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
}

/* ---- 用例 15：DXIL 库的两种形态 --------------------------------------------- */

/* 一次建立留下的结果：私有内存大小的回答、建立的返回码、建成行，后端建管线一项的阶段
 * 与组（SPIR-V 只比字节数：缓冲在建立返回后已释放），对象摘要与导出表的副本。导出名
 * 指向函数摘要里的串（build_hello_world 的静态表），销毁之后仍可比较。 */
struct rtp_form_result {
   SIZE_T private_size;
   HRESULT hr;
   int created_line;
   uint32_t stage_count;
   struct d3d12_fake_backend_rt_pipeline_stage
      stages[D3D12_FAKE_BACKEND_RT_PIPELINE_STAGES];
   uint32_t group_count;
   struct d3d12_fake_backend_rt_pipeline_group
      groups[D3D12_FAKE_BACKEND_RT_PIPELINE_GROUPS];
   struct d3d12_rt_state_object_info info;
   struct d3d12_rt_export exports[RTP_NODES];
};

/* 程序形态的输入：从探针库容器里取出的 DXIL 部分复制到单独的缓冲，按 4 字节对齐，
 * 前后没有容器的其余部分（运行时交来的码流同样只有这一段）。 */
static uint32_t rtp_probe_program[RTP_PROBE_DXIL_BYTES / 4u];

/* 用组合 A 建一次，DXIL 库子对象指向 library；建成时取结果后销毁。日志留在收集器里，
 * 拒绝的用例接着查。 */
static void
create_with_library(const void *library, struct rtp_form_result *out)
{
   static struct rtp_build b;
   D3D12DDI_HSTATEOBJECT_0054 hStateObject = make_state_object();
   const struct d3d12_rt_state_object *so;
   const struct d3d12_fake_backend_rt_pipeline_call *rec;
   unsigned i;

   memset(out, 0, sizeof(*out));
   d3d12_fake_backend_reset();
   sink_reset();
   build_hello_world(&b, make_global_rs_handle(), make_local_rs_handle());
   b.library.pDXILLibrary = (const UINT *)library;

   out->private_size =
      core_table.pfnCalcPrivateStateObjectSize(make_device(), &b.args);
   out->hr = core_table.pfnCreateStateObject(make_device(), &b.args,
                                             hStateObject,
                                             (D3D12DDI_HRTSTATEOBJECT_0054){0});
   if (out->hr != S_OK)
      return;
   out->created_line = sink_contains("created: raytracing pipeline");
   rec = d3d12_fake_backend_rt_pipeline_call(0);
   if (rec != NULL && rec->name != NULL &&
       strcmp(rec->name, "rt:rt_pipeline_create") == 0) {
      out->stage_count = rec->stage_count;
      memcpy(out->stages, rec->stages, sizeof(out->stages));
      out->group_count = rec->group_count;
      memcpy(out->groups, rec->groups, sizeof(out->groups));
   }
   so = (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate;
   CHECK(d3d12_rt_state_object_get_info(so, &out->info));
   for (i = 0; i < RTP_NODES; i++) {
      const struct d3d12_rt_export *entry = d3d12_rt_state_object_export(so, i);

      CHECK(entry != NULL);
      if (entry != NULL)
         out->exports[i] = *entry;
   }
   core_table.pfnDestroyStateObject(make_device(), hStateObject);
}

static void
case_program_form(void)
{
   static struct rtp_form_result container;
   static struct rtp_form_result program;
   static struct rtp_form_result rejected;
   static uint32_t bad[8];
   struct d3d12_shader_code_info info;
   const unsigned char *payload = NULL;
   unsigned payload_size = 0;
   unsigned first = 0;
   unsigned i;

   /* 用驱动自己的容器读法取出 DXIL 部分：容器头被接受，DXIL 部分在生成头文件时记下
    * 的位置与长度上。 */
   d3d12_shader_code_read_info(rtp_probe_container, sizeof(rtp_probe_container),
                               &info);
   CHECK(info.kind == D3D12_SHADER_CODE_DXBC && info.problem == NULL);
   CHECK(info.size == RTP_PROBE_CONTAINER_BYTES);
   CHECK(d3d12_dxil_find_part(rtp_probe_container, &info, &payload,
                              &payload_size));
   CHECK(payload == rtp_probe_container + RTP_PROBE_DXIL_OFFSET);
   CHECK(payload_size == RTP_PROBE_DXIL_BYTES);
   if (payload == NULL || payload_size != sizeof(rtp_probe_program)) {
      fprintf(stderr, "FAIL: the probe library has no %u-byte DXIL part\n",
              RTP_PROBE_DXIL_BYTES);
      fails++;
      return;
   }
   memcpy(rtp_probe_program, payload, payload_size);

   /* 开发板实测：运行时交给 DXIL_LIBRARY 子对象的码流首个双字是 0x00060063（种类 6
    * 的库、着色器模型 6.3）。程序头的长度（以双字计）正好覆盖整个 DXIL 部分，第 8
    * 字节起是 'DXIL'。 */
   memcpy(&first, rtp_probe_program, sizeof(first));
   CHECK(first == 0x00060063u);
   CHECK(rtp_probe_program[1] * 4u == RTP_PROBE_DXIL_BYTES);
   CHECK(rtp_probe_program[2] == D3D12_DXIL_FOURCC);

   create_root_signatures();
   create_local_root_signature(1);
   create_with_library(rtp_probe_container, &container);
   create_with_library(rtp_probe_program, &program);

   /* 两种形态都建成，私有内存大小的回答相同。 */
   CHECK(container.hr == S_OK && program.hr == S_OK);
   CHECK(container.private_size == d3d12_rt_state_object_private_size());
   CHECK(program.private_size == container.private_size);
   CHECK(container.created_line && program.created_line);

   /* 交给后端的阶段与组逐项相同：九个阶段（记录留前八个）、七个组。 */
   CHECK(container.stage_count == RTP_EXPORTS);
   CHECK(program.stage_count == container.stage_count);
   CHECK(container.group_count == 7);
   CHECK(program.group_count == container.group_count);
   for (i = 0; i < D3D12_FAKE_BACKEND_RT_PIPELINE_STAGES; i++) {
      CHECK(program.stages[i].stage == container.stages[i].stage);
      CHECK(container.stages[i].spirv_size >= 20);
      CHECK(program.stages[i].spirv_size == container.stages[i].spirv_size);
   }
   for (i = 0; i < 7; i++) {
      CHECK(program.groups[i].type == container.groups[i].type);
      CHECK(program.groups[i].general == container.groups[i].general);
      CHECK(program.groups[i].closest_hit == container.groups[i].closest_hit);
      CHECK(program.groups[i].any_hit == container.groups[i].any_hit);
      CHECK(program.groups[i].intersection == container.groups[i].intersection);
   }

   /* 导出表逐项相同：名字、阶段、组号、标识与三个位置的栈大小；阶段与期望表相同。 */
   CHECK(container.info.export_count == RTP_NODES);
   CHECK(program.info.export_count == RTP_NODES);
   CHECK(container.info.default_stack_size == 768);
   CHECK(program.info.default_stack_size == 768);
   for (i = 0; i < RTP_NODES; i++) {
      const struct d3d12_rt_export *c = &container.exports[i];
      const struct d3d12_rt_export *p = &program.exports[i];

      CHECK(c->name != NULL && p->name != NULL && wcscmp(c->name, p->name) == 0);
      CHECK(p->stage == c->stage);
      CHECK(p->has_group == c->has_group && p->group == c->group);
      CHECK(memcmp(p->identifier, c->identifier, sizeof(c->identifier)) == 0);
      CHECK(memcmp(p->stack_size, c->stack_size, sizeof(c->stack_size)) == 0);
   }
   for (i = 0; i < RTP_EXPORTS; i++)
      CHECK(program.exports[i].stage == rtp_exports[i].stage);

   /* 拒绝：首个双字是程序版本、第 8 字节起却不是 'DXIL'。两种头都不是，长度无从
    * 读起；行里写出对象、子对象号、类型与首个双字。 */
   memcpy(bad, rtp_probe_program, sizeof(bad));
   bad[2] = 0;
   create_with_library(bad, &rejected);
   CHECK(rejected.hr == E_INVALIDARG && rejected.private_size == 0);
   CHECK(sink_contains("pfnCalcPrivateStateObjectSize: state object"));
   CHECK(sink_contains("DXIL library subobject 0 is neither a DXBC container "
                       "nor a DXIL program (first dword 0x00060063, dword at "
                       "byte 8 0x00000000), length unknown"));
   CHECK(sink_contains("subobject 0 (type 0x5)"));
   CHECK(sink_contains("return 0x80070057"));

   /* 拒绝：程序头的长度 5 个双字（20 字节），小于 24 字节的程序头。 */
   memcpy(bad, rtp_probe_program, sizeof(bad));
   bad[1] = 5;
   create_with_library(bad, &rejected);
   CHECK(rejected.hr == E_INVALIDARG && rejected.private_size == 0);
   CHECK(sink_contains("DXIL library subobject 0 is a DXIL program (first dword "
                       "0x00060063) of 20 bytes, smaller than its 24-byte "
                       "header"));
   CHECK(sink_contains("subobject 0 (type 0x5)"));

   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("program form: probe library DXIL part (first dword 0x%08x, %u bytes) "
          "builds the same pipeline as its %u-byte container\n",
          first, RTP_PROBE_DXIL_BYTES, RTP_PROBE_CONTAINER_BYTES);
}

/* ---- 用例 16：运行时形态 ----------------------------------------------------
 *
 * 运行时交来的形态与组合 A 有两处不同：函数摘要只列着色器导出，不列命中组（规范
 * Raytracing.md 9605-9607 行；开发板实测：HelloWorld 的 MyHitGroup 不在摘要里）；
 * 命中组上的关联折到组内着色器的结点上，着色器自己另有同一份关联时结点里有两次
 * （开发板实测：探针的 rtp_hg0_chit 两次都是子对象 7）。子对象次序照探针 -rtp 的
 * rtp_so：0 库、1～3 三个命中组、4 着色器配置、5 管线配置、6 全局根签名、7 局部
 * 根签名（序号 5 与 7 与开发板实测相同），8 函数摘要。
 */
#define RTP_RUNTIME_SUBOBJECTS 9
#define RTP_RUNTIME_ASSOC 5

struct rtp_runtime_build {
   D3D12DDI_STATE_SUBOBJECT_0054 subobjects[RTP_RUNTIME_SUBOBJECTS];
   D3D12DDI_DXIL_LIBRARY_DESC_0054 library;
   D3D12DDI_HIT_GROUP_DESC_0054 hit_groups[3];
   D3D12DDI_RAYTRACING_SHADER_CONFIG_0054 shader_config;
   /* 管线配置的两版：_0075 是整个 8 字节；_0054 只有前 4 字节，next 是紧跟在它后面
    * 的 4 字节（运行时交 _0054 而驱动按 _0075 读时，Flags 读到的就是 next）。 */
   D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075 pipeline_config_0075;
   struct {
      D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0054 config;
      UINT next;
   } pipeline_config_0054;
   D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 global_rs;
   D3D12DDI_LOCAL_ROOT_SIGNATURE_0054 local_rs;
   D3D12DDI_FUNCTION_SUMMARY_NODE_0054 nodes[RTP_EXPORTS];
   const D3D12DDI_STATE_SUBOBJECT_0054 *node_assoc[RTP_EXPORTS][RTP_RUNTIME_ASSOC];
   D3D12DDI_FUNCTION_SUMMARY_0054 summary;
   D3D12DDIARG_CREATE_STATE_OBJECT_0054 args;
};

/* 探针 -rtp 的运行时形态。摘要是库里的九个着色器导出（rtp_exports 的次序），每个
 * 关联着色器配置、管线配置与全局根签名；命中组里的五个着色器另关联局部根签名 7，
 * rtp_hg0_chit 两次。use_0054 为真时管线配置交 _0054，紧跟的 4 字节是 next。 */
static void
build_runtime_probe(struct rtp_runtime_build *b, D3D12DDI_HROOTSIGNATURE global,
                    D3D12DDI_HROOTSIGNATURE local, int use_0054, UINT next)
{
   static const unsigned local_count[RTP_EXPORTS] = { 0, 0, 0, 2, 1, 1, 1, 1, 0 };
   unsigned i, k;

   memset(b, 0, sizeof(*b));
   b->library.pDXILLibrary = (const UINT *)rtp_container;
   b->library.NumExports = 0;
   b->library.pExports = NULL;
   b->subobjects[0].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY;
   b->subobjects[0].pDesc = &b->library;

   b->hit_groups[0].HitGroupExport = L"HG0";
   b->hit_groups[0].Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   b->hit_groups[0].ClosestHitShaderImport = L"rtp_hg0_chit";
   b->hit_groups[1].HitGroupExport = L"HG1";
   b->hit_groups[1].Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   b->hit_groups[1].AnyHitShaderImport = L"rtp_hg1_ahit";
   b->hit_groups[1].ClosestHitShaderImport = L"rtp_hg1_chit";
   b->hit_groups[2].HitGroupExport = L"HG2";
   b->hit_groups[2].Type = D3D12DDI_HIT_GROUP_TYPE_PROCEDURAL_PRIMITIVE;
   b->hit_groups[2].IntersectionShaderImport = L"rtp_hg2_isec";
   b->hit_groups[2].ClosestHitShaderImport = L"rtp_hg2_chit";
   for (i = 0; i < 3; i++) {
      b->subobjects[1 + i].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP;
      b->subobjects[1 + i].pDesc = &b->hit_groups[i];
   }

   b->shader_config.MaxPayloadSizeInBytes = 36;
   b->shader_config.MaxAttributeSizeInBytes = 8;
   b->subobjects[4].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG;
   b->subobjects[4].pDesc = &b->shader_config;

   b->pipeline_config_0075.MaxTraceRecursionDepth = 2;
   b->pipeline_config_0075.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE;
   b->pipeline_config_0054.config.MaxTraceRecursionDepth = 2;
   b->pipeline_config_0054.next = next;
   b->subobjects[5].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG;
   b->subobjects[5].pDesc = use_0054 ? (const void *)&b->pipeline_config_0054
                                     : (const void *)&b->pipeline_config_0075;

   b->global_rs.hGlobalRootSignature = global;
   b->subobjects[6].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE;
   b->subobjects[6].pDesc = &b->global_rs;
   b->local_rs.hLocalRootSignature = local;
   b->subobjects[7].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE;
   b->subobjects[7].pDesc = &b->local_rs;

   for (i = 0; i < RTP_EXPORTS; i++) {
      unsigned n = 0;

      b->node_assoc[i][n++] = &b->subobjects[4];
      b->node_assoc[i][n++] = &b->subobjects[5];
      b->node_assoc[i][n++] = &b->subobjects[6];
      for (k = 0; k < local_count[i]; k++)
         b->node_assoc[i][n++] = &b->subobjects[7];
      b->nodes[i].ExportNameUnmangled = rtp_exports[i].name;
      b->nodes[i].ExportNameMangled = rtp_exports[i].mangled;
      b->nodes[i].NumAssociatedSubobjects = n;
      b->nodes[i].ppAssociatedSubobjects = b->node_assoc[i];
      b->nodes[i].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   }
   b->summary.NumExportedFunctions = RTP_EXPORTS;
   b->summary.pSummaries = b->nodes;
   b->summary.OverallFlags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   b->subobjects[8].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY;
   b->subobjects[8].pDesc = &b->summary;

   b->args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   b->args.NumSubobjects = RTP_RUNTIME_SUBOBJECTS;
   b->args.pSubobjects = b->subobjects;
}

/* 光追层级的来源：d3d12_adapter_rt_tier 按进程记最近一次 OpenAdapter12 回答的层级。
 * 这里打开一次真适配器，核对记下的层级后关闭；层级留在进程内，此后的建立按它取
 * 管线配置的结构。board 非 0 时私有信息取开发板实测的应答（架构 10，后端报告光追
 * 管线，回答 11），为 0 时取只带版本头的旧应答（没有硬件事实，回答 0，管线配置
 * 因此按 _0054 读）。放行门用单测输入放行。 */
static const struct d3d12_policy_input rtso_policy_input = {
   "d3d12rtstateobjecttest.exe", "1", D3D12_POLICY_FILEATTR_INVALID,
   0,                            NULL, NULL,
   NULL,                         NULL, NULL,
};

static void
record_rt_tier(int board, unsigned expect_tier)
{
   static struct d3d12_fake_rt rt;
   D3D12DDIARG_OPENADAPTER args;

   d3d12_policy_set_test_input(&rtso_policy_input);
   /* PanVK 的光追开关不设：层级只由硬件事实与架构号决定。 */
   SetEnvironmentVariableA("RK_VK_RT", NULL);
   d3d12_fake_rt_init(&rt);
   if (board) {
      d3d12_fake_rt_set_qai_board(&rt);
   } else {
      unsigned char qai[256];
      const unsigned int n = d3d12_fake_rt_build_qai_v1(qai);

      d3d12_fake_rt_set_qai(&rt, S_OK, qai, n);
   }
   CHECK(d3d12_fake_rt_open(&rt, &args) == S_OK);
   CHECK(d3d12_adapter_rt_tier() == expect_tier);
   if (args.hAdapter.pDrvPrivate != NULL)
      CHECK(rt.funcs.pfnCloseAdapter(args.hAdapter) == S_OK);
   d3d12_fake_rt_cleanup(&rt);
   d3d12_policy_set_test_input(NULL);
}

/* 探针 -rtp 的运行时形态建成一次：与组合 A 同样的 9 个阶段、7 个组与 768 字节的缺省
 * 栈大小，三个命中组追加在九个导出之后（下标 9～11），标识按名字取得。 */
static void
check_runtime_probe_created(D3D12DDI_HSTATEOBJECT_0054 hStateObject)
{
   static const wchar_t *const groups[3] = { L"HG0", L"HG1", L"HG2" };
   const struct d3d12_rt_state_object *so =
      (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate;
   const struct d3d12_fake_backend_rt_pipeline_call *rec =
      d3d12_fake_backend_rt_pipeline_call(0);
   unsigned i;

   CHECK(rec != NULL && rec->name != NULL &&
         strcmp(rec->name, "rt:rt_pipeline_create") == 0);
   if (rec != NULL && rec->name != NULL &&
       strcmp(rec->name, "rt:rt_pipeline_create") == 0) {
      CHECK(rec->stage_count == RTP_EXPORTS);
      CHECK(rec->group_count == 7);
      CHECK(rec->max_recursion_depth == 2);
      CHECK(rec->max_payload_size == 36 && rec->max_hit_attribute_size == 8);
      CHECK(rec->groups[4].type == 1 && rec->groups[4].closest_hit == 3);
      CHECK(rec->groups[5].type == 1 && rec->groups[5].any_hit == 4 &&
            rec->groups[5].closest_hit == 5);
      CHECK(rec->groups[6].type == 2 && rec->groups[6].intersection == 6 &&
            rec->groups[6].closest_hit == 7);
   }
   check_created(hStateObject, RTP_EXPORTS + 3, 768);
   for (i = 0; i < 3; i++) {
      const struct d3d12_rt_export *entry;
      void *identifier;

      CHECK(d3d12_rt_state_object_find_export(so, groups[i]) == RTP_EXPORTS + i);
      entry = d3d12_rt_state_object_export(so, RTP_EXPORTS + i);
      CHECK(entry != NULL && entry->has_group && entry->group == 4 + i);
      CHECK(entry != NULL && entry->mangled == NULL);
      identifier = core_table.pfnGetShaderIdentifier(hStateObject, groups[i]);
      CHECK(identifier != NULL);
      if (identifier != NULL && entry != NULL) {
         CHECK(memcmp(identifier, entry->identifier, D3D12_RT_IDENTIFIER_BYTES) ==
               0);
         CHECK(entry->identifier[0] == 0x24 + i);
      }
   }
}

static void
case_runtime_form(void)
{
   static struct rtp_runtime_build rb;
   static struct rtp_build b;
   D3D12DDI_HSTATEOBJECT_0054 hStateObject;
   unsigned i;

   create_root_signatures();
   create_local_root_signature(1);

   /* 层级 0（适配器没有硬件事实时的回答），管线配置按 _0075 交：按 _0054 读，建成，
    * 并写出建立输入（命中组子对象、管线配置一行注明按 _0054 读、rtp_hg0_chit 的五项
    * 关联）。 */
   build_runtime_probe(&rb, make_global_rs_handle(), make_local_rs_handle(), 0, 0);
   d3d12_fake_backend_reset();
   sink_reset();
   hStateObject = make_state_object();
   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &rb.args) ==
         d3d12_rt_state_object_private_size());
   CHECK(core_table.pfnCreateStateObject(make_device(), &rb.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   check_runtime_probe_created(hStateObject);
   CHECK(sink_contains("created input: type 3, 9 subobject(s), DDI build 110, "
                       "raytracing tier 0"));
   CHECK(sink_contains("created input subobject 1: type 0xb (HIT_GROUP), "
                       "HitGroupExport \"HG0\", Type 0, anyhit (none), closesthit "
                       "\"rtp_hg0_chit\", intersection (none), SummaryFlags 0x0"));
   CHECK(sink_contains("created input subobject 5: type 0xa "
                       "(RAYTRACING_PIPELINE_CONFIG), MaxTraceRecursionDepth 2 "
                       "(read as _0054)"));
   CHECK(!sink_contains("dword at byte 4"));
   CHECK(sink_contains("created input subobject 0: type 0x5 (DXIL_LIBRARY), first "
                       "dword 0x43425844, NumExports 0"));
   CHECK(sink_contains("created input summary export 3 \"rtp_hg0_chit\" (mangled "
                       "\"?rtp_hg0_chit@@YAXURtpPayload@@"
                       "UBuiltInTriangleIntersectionAttributes@@@Z\"): Flags 0x0, 5 "
                       "association(s): 4 (0x9) 5 (0xa) 6 (0x1) 7 (0x2) 7 (0x2)"));
   CHECK(sink_contains("created input subobject 8: type 0x100000 "
                       "(SHADER_EXPORT_SUMMARY), NumExportedFunctions 9, "
                       "OverallFlags 0x0"));
   core_table.pfnDestroyStateObject(make_device(), hStateObject);

   /* 层级 0，管线配置按 _0054 交，紧跟的 4 字节为 0（开发板实测：层级 1.0 的探针
    * 进程在第一块适配器上读出 0）与 0x287（开发板实测：第二块适配器上读出 0x287）：
    * 都按 _0054 读，不读那 4 字节，两个入口都收下，建成的对象与上面相同。 */
   for (i = 0; i < 2; i++) {
      build_runtime_probe(&rb, make_global_rs_handle(), make_local_rs_handle(), 1,
                          i == 0 ? 0u : 0x287u);
      d3d12_fake_backend_reset();
      sink_reset();
      hStateObject = make_state_object();
      CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &rb.args) ==
            d3d12_rt_state_object_private_size());
      CHECK(core_table.pfnCreateStateObject(make_device(), &rb.args, hStateObject,
                                           (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
            S_OK);
      check_runtime_probe_created(hStateObject);
      CHECK(!sink_contains("rejected"));
      CHECK(sink_contains("created input subobject 5: type 0xa "
                          "(RAYTRACING_PIPELINE_CONFIG), MaxTraceRecursionDepth 2 "
                          "(read as _0054)"));
      core_table.pfnDestroyStateObject(make_device(), hStateObject);
   }

   /* 层级 1.2（后端报告光追管线时适配器缺省回答的层级）：0110 档维持按 _0075 读。
    * 紧跟的 4 字节为 0 时建成（开发板实测：层级 1.1 下两个架构 24 行子对象的这个双字
    * 都是 0，1.2 的读法与判定相同），转储带出
    * 那个双字；为 0x287 时两个入口都按不合格拒绝（含 DDI 定义之外的位），拒绝行与
    * 建立输入的行都写出取值。 */
   record_rt_tier(1, (unsigned)D3D12DDI_RAYTRACING_TIER_1_2);
   build_runtime_probe(&rb, make_global_rs_handle(), make_local_rs_handle(), 1, 0);
   d3d12_fake_backend_reset();
   sink_reset();
   hStateObject = make_state_object();
   CHECK(core_table.pfnCreateStateObject(make_device(), &rb.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   check_runtime_probe_created(hStateObject);
   CHECK(sink_contains("created input: type 3, 9 subobject(s), DDI build 110, "
                       "raytracing tier 12"));
   CHECK(sink_contains("created input subobject 5: type 0xa "
                       "(RAYTRACING_PIPELINE_CONFIG), MaxTraceRecursionDepth 2, "
                       "dword at byte 4 (0075 Flags) 0x00000000"));
   core_table.pfnDestroyStateObject(make_device(), hStateObject);

   build_runtime_probe(&rb, make_global_rs_handle(), make_local_rs_handle(), 1,
                       0x287u);
   d3d12_fake_backend_reset();
   sink_reset();
   hStateObject = make_state_object();
   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &rb.args) == 0);
   CHECK(core_table.pfnCreateStateObject(make_device(), &rb.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         E_INVALIDARG);
   CHECK(sink_contains("pfnCalcPrivateStateObjectSize: state object "));
   CHECK(sink_contains("rejected: pipeline config subobject 5 has Flags 0x287, "
                       "which are not raytracing pipeline flags; the DDI "
                       "flags are SKIP_TRIANGLES 0x100, "
                       "SKIP_PROCEDURAL_PRIMITIVES 0x200 and "
                       "ALLOW_OPACITY_MICROMAPS_0110 0x400, type 3, subobject "
                       "5 (type 0xa), return 0x80070057"));
   CHECK(sink_contains("pfnCreateStateObject: state object "));
   CHECK(sink_contains("rejected input: type 3, 9 subobject(s), DDI build 110, "
                       "raytracing tier 12"));
   CHECK(sink_contains("rejected input subobject 5: type 0xa "
                       "(RAYTRACING_PIPELINE_CONFIG), MaxTraceRecursionDepth 2, "
                       "dword at byte 4 (0075 Flags) 0x00000287"));
   CHECK(sink_contains("rejected input summary export 0 \"rtp_raygen\""));
   CHECK(d3d12_fake_backend_rt_pipeline_call_count() == 0);
   CHECK(!d3d12_rt_state_object_get_info(
      (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate, NULL));
   record_rt_tier(0, (unsigned)D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED);

   /* 组合 B 的摘要去掉命中组 HG0（运行时形态）：建成，HG0 追加在导出表末尾。 */
   build_simple(&b, make_global_rs_handle(), make_local_rs_handle());
   b.summary.NumExportedFunctions = 3;
   d3d12_fake_backend_reset();
   sink_reset();
   hStateObject = make_state_object();
   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &b.args) ==
         d3d12_rt_state_object_private_size());
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   {
      const struct d3d12_rt_state_object *so =
         (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate;
      const struct d3d12_rt_export *entry = d3d12_rt_state_object_export(so, 3);
      const struct d3d12_fake_backend_rt_pipeline_call *rec =
         d3d12_fake_backend_rt_pipeline_call(0);

      CHECK(rec != NULL && rec->group_count == 3);
      CHECK(d3d12_rt_state_object_find_export(so, L"HG0") == 3);
      CHECK(entry != NULL && entry->has_group && entry->group == 2);
      CHECK(core_table.pfnGetShaderIdentifier(hStateObject, L"HG0") != NULL);
   }
   core_table.pfnDestroyStateObject(make_device(), hStateObject);

   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("runtime form: probe rtp_so built at tier 1.0 with the measured dwords 0 "
          "and 0x287 after a _0054 pipeline config, rejected with Flags 0x287 at "
          "tier 1.1; hit groups appended\n");
}

/* 探针 rtp_collection 的运行时形态：两个集合（命中组 HG0 不在集合 2 的摘要里）加一条
 * 只含两个 EXISTING_COLLECTION 的光追管线。管线的摘要列三个着色器导出，关联指向集合
 * 自己的子对象 [推断: 运行时对只由集合组成的管线的摘要]；管线没有自己的两个配置。 */
static void
case_runtime_collections(void)
{
   static struct rtp_build b_raygen;
   static struct rtp_build b_hit;
   static D3D12DDI_STATE_OBJECT_CONFIG_0054 configs[2];
   static D3D12DDI_HIT_GROUP_DESC_0054 hit_group;
   static D3D12DDI_EXISTING_COLLECTION_DESC_0054 existing[2];
   static D3D12DDI_STATE_SUBOBJECT_0054 subobjects[3];
   static D3D12DDI_FUNCTION_SUMMARY_NODE_0054 nodes[3];
   static const D3D12DDI_STATE_SUBOBJECT_0054 *assoc[3][4];
   static D3D12DDI_FUNCTION_SUMMARY_0054 summary;
   static const struct rtp_node_spec raygen_nodes[2] = {
      { L"rtp_raygen", L"?rtp_raygen@@YAXXZ", 0 },
      { L"rtp_miss0", L"?rtp_miss0@@YAXURtpPayload@@@Z", 0 },
   };
   static const struct rtp_node_spec hit_nodes[1] = {
      { L"rtp_hg0_chit",
        L"?rtp_hg0_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
        1 },
   };
   D3D12DDIARG_CREATE_STATE_OBJECT_0054 args;
   D3D12DDI_HSTATEOBJECT_0054 hRaygen = make_second_state_object();
   D3D12DDI_HSTATEOBJECT_0054 hHit = make_third_state_object();
   D3D12DDI_HSTATEOBJECT_0054 hStateObject = make_state_object();
   const struct d3d12_rt_state_object *hit;
   const struct d3d12_rt_state_object *so;
   const struct d3d12_rt_export *entry;
   const struct d3d12_rt_export *source;
   const struct d3d12_fake_backend_rt_pipeline_call *rec;
   struct d3d12_rt_state_object_info info;
   unsigned base;
   unsigned i;

   create_root_signatures();
   create_local_root_signature(1);
   d3d12_fake_backend_reset();
   sink_reset();

   build_collection_of(&b_raygen, make_global_rs_handle(), make_local_rs_handle(),
                       &configs[0], raygen_nodes, 2, NULL);
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_raygen.args, hRaygen,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   memset(&hit_group, 0, sizeof(hit_group));
   hit_group.HitGroupExport = L"HG0";
   hit_group.Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   hit_group.ClosestHitShaderImport = L"rtp_hg0_chit";
   build_collection_of(&b_hit, make_global_rs_handle(), make_local_rs_handle(),
                       &configs[1], hit_nodes, 1, &hit_group);
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_hit.args, hHit,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   hit = (const struct d3d12_rt_state_object *)hHit.pDrvPrivate;
   /* 集合 2 的导出表：摘要里的 rtp_hg0_chit，加上追加的 HG0（有组、有标识）。 */
   CHECK(d3d12_rt_state_object_is_compiled(hit));
   CHECK(d3d12_rt_state_object_get_info(hit, &info) && info.export_count == 2);
   CHECK(d3d12_rt_state_object_find_export(hit, L"HG0") == 1);
   source = d3d12_rt_state_object_export(hit, 1);
   CHECK(source != NULL && source->has_group);

   /* 管线：0、1 两个已有集合，2 函数摘要。光线生成与未命中关联集合 1 的全局根签名与
    * 两个配置，最近命中关联集合 2 的全局、局部根签名与两个配置。 */
   memset(existing, 0, sizeof(existing));
   existing[0].hExistingCollection = hRaygen;
   existing[1].hExistingCollection = hHit;
   memset(subobjects, 0, sizeof(subobjects));
   for (i = 0; i < 2; i++) {
      subobjects[i].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION;
      subobjects[i].pDesc = &existing[i];
   }
   memset(nodes, 0, sizeof(nodes));
   for (i = 0; i < 3; i++) {
      const struct rtp_build *owner = i < 2 ? &b_raygen : &b_hit;

      nodes[i].ExportNameUnmangled = i < 2 ? raygen_nodes[i].name : hit_nodes[0].name;
      nodes[i].ExportNameMangled =
         i < 2 ? raygen_nodes[i].mangled : hit_nodes[0].mangled;
      assoc[i][0] = &owner->subobjects[1];
      assoc[i][1] = &owner->subobjects[3];
      assoc[i][2] = &owner->subobjects[4];
      assoc[i][3] = &owner->subobjects[2];
      nodes[i].NumAssociatedSubobjects = i < 2 ? 3u : 4u;
      nodes[i].ppAssociatedSubobjects = assoc[i];
      nodes[i].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   }
   summary.NumExportedFunctions = 3;
   summary.pSummaries = nodes;
   summary.OverallFlags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   subobjects[2].Type = D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY;
   subobjects[2].pDesc = &summary;
   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   args.NumSubobjects = 3;
   args.pSubobjects = subobjects;

   base = (unsigned)d3d12_fake_backend_rt_pipeline_call_count();
   sink_reset();
   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &args) ==
         d3d12_rt_state_object_private_size());
   CHECK(core_table.pfnCreateStateObject(make_device(), &args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   so = (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate;
   rec = d3d12_fake_backend_rt_pipeline_call((int)base);
   CHECK(rec != NULL && rec->name != NULL &&
         strcmp(rec->name, "rt:rt_pipeline_create") == 0);
   if (rec != NULL && rec->name != NULL &&
       strcmp(rec->name, "rt:rt_pipeline_create") == 0) {
      CHECK(rec->library_count == 2);
      CHECK(rec->stage_count == 0 && rec->group_count == 0);
      CHECK(rec->max_recursion_depth == 2);
      CHECK(rec->max_payload_size == 36 && rec->max_hit_attribute_size == 8);
   }
   CHECK(sink_contains("max recursion depth 2, pipeline flags 0x0, payload 36 "
                       "bytes, attribute 8 bytes"));
   CHECK(sink_contains("created input summary export 2 \"rtp_hg0_chit\""));
   CHECK(sink_contains("4 association(s): outside "));
   CHECK(d3d12_rt_state_object_get_info(so, &info) && info.export_count == 4);
   CHECK(d3d12_rt_state_object_find_export(so, L"HG0") == 3);
   entry = d3d12_rt_state_object_export(so, 3);
   CHECK(entry != NULL && entry->has_group);
   if (entry != NULL && source != NULL)
      CHECK(memcmp(entry->identifier, source->identifier,
                   D3D12_RT_IDENTIFIER_BYTES) == 0);
   CHECK(core_table.pfnGetShaderIdentifier(hStateObject, L"HG0") != NULL);
   core_table.pfnDestroyStateObject(make_device(), hStateObject);

   /* 集合 2 的着色器配置与集合 1 取值不同（载荷 40）：管线按不一致拒绝，写出两边的
    * 取值。 */
   core_table.pfnDestroyStateObject(make_device(), hHit);
   hHit = make_third_state_object();
   build_collection_of(&b_hit, make_global_rs_handle(), make_local_rs_handle(),
                       &configs[1], hit_nodes, 1, &hit_group);
   b_hit.shader_config.MaxPayloadSizeInBytes = 40;
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_hit.args, hHit,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   sink_reset();
   hStateObject = make_state_object();
   CHECK(core_table.pfnCreateStateObject(make_device(), &args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         E_INVALIDARG);
   CHECK(sink_contains("existing collection subobject 1 has a shader config (max "
                       "payload 40, max attribute 8) that differs from the state "
                       "object's (max payload 36, max attribute 8)"));
   CHECK(sink_contains("rejected input: type 3, 3 subobject(s)"));

   core_table.pfnDestroyStateObject(make_device(), hHit);
   core_table.pfnDestroyStateObject(make_device(), hRaygen);
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("runtime collections: pipeline of two collections adopts their configs, "
          "HG0 added from the collection\n");
}

/* 管线配置的两个跳过图元标志：DDI 的 0x100、0x200 换成中立描述的 create_flags
 * 0x1000、0x2000，状态对象建的每一条后端管线与管线库都带同样的位（集合的库与链接它
 * 的最终管线同值），建成行写出 pipeline flags 0x<值>；管线的 Flags 与集合的不同时
 * 按配置不一致拒绝。层级 0 下不读 Flags（沿用其它用例）。 */
static void
case_pipeline_flags(void)
{
   static struct rtp_build b_collection;
   static struct rtp_build b;
   D3D12DDI_HSTATEOBJECT_0054 hCollection;
   D3D12DDI_HSTATEOBJECT_0054 hStateObject;
   const struct d3d12_fake_backend_rt_pipeline_call *rec;
   unsigned base;

   create_root_signatures();
   create_local_root_signature(1);
   record_rt_tier(1, (unsigned)D3D12DDI_RAYTRACING_TIER_1_2);

   /* 集合带 SKIP_TRIANGLES：它的管线库带 0x1000。 */
   d3d12_fake_backend_reset();
   sink_reset();
   d3d12_fake_backend_set_rt_pipeline_stack_size(128);
   build_collection(&b_collection, make_global_rs_handle(),
                    make_local_rs_handle(), 0,
                    D3D12DDI_EXPORT_SUMMARY_FLAG_NONE);
   b_collection.pipeline_config.Flags =
      D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_TRIANGLES;
   hCollection = make_second_state_object();
   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(),
                                                  &b_collection.args) ==
         d3d12_rt_state_object_private_size());
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_collection.args,
                                        hCollection,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   rec = d3d12_fake_backend_rt_pipeline_call(0);
   CHECK(rec != NULL && rec->name != NULL &&
         strcmp(rec->name, "rt:rt_pipeline_create") == 0);
   if (rec != NULL) {
      CHECK(rec->is_library);
      CHECK(rec->create_flags == D3D12_RT_CREATE_SKIP_TRIANGLES);
      CHECK(rec->create_flags == 0x1000u);
   }
   CHECK(sink_contains("pipeline flags 0x1000"));

   /* 链接它的最终管线带同样的位：管线自己的管线配置与集合的一致。 */
   base = (unsigned)d3d12_fake_backend_rt_pipeline_call_count();
   sink_reset();
   build_collection_pipeline(&b, 1, make_global_rs_handle(), hCollection,
                             &b_collection.subobjects[2]);
   b.pipeline_config.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_TRIANGLES;
   hStateObject = make_state_object();
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   rec = d3d12_fake_backend_rt_pipeline_call((int)base);
   CHECK(rec != NULL && rec->name != NULL &&
         strcmp(rec->name, "rt:rt_pipeline_create") == 0);
   if (rec != NULL) {
      CHECK(!rec->is_library);
      CHECK(rec->create_flags == D3D12_RT_CREATE_SKIP_TRIANGLES);
   }
   CHECK(sink_contains("pipeline flags 0x1000"));
   core_table.pfnDestroyStateObject(make_device(), hStateObject);

   /* 管线自己的配置是 SKIP_PROCEDURAL_PRIMITIVES：0x2000。 */
   d3d12_fake_backend_reset();
   sink_reset();
   build_simple(&b, make_global_rs_handle(), make_local_rs_handle());
   b.pipeline_config.Flags =
      D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
   hStateObject = make_state_object();
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   rec = d3d12_fake_backend_rt_pipeline_call(0);
   CHECK(rec != NULL);
   if (rec != NULL) {
      CHECK(!rec->is_library);
      CHECK(rec->create_flags == D3D12_RT_CREATE_SKIP_AABBS);
      CHECK(rec->create_flags == 0x2000u);
   }
   CHECK(sink_contains("pipeline flags 0x2000"));
   core_table.pfnDestroyStateObject(make_device(), hStateObject);

   /* 管线的 Flags（0x200）与集合的（0x100）不同：按配置不一致拒绝，写出两边的
    * 取值。 */
   sink_reset();
   hStateObject = make_state_object();
   build_collection_pipeline(&b, 1, make_global_rs_handle(), hCollection,
                             &b_collection.subobjects[2]);
   b.pipeline_config.Flags =
      D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &b.args) == 0);
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         E_INVALIDARG);
   CHECK(sink_contains("existing collection subobject 4 has a pipeline config "
                       "with Flags 0x100 that differs from the state object's "
                       "(Flags 0x200)"));

   core_table.pfnDestroyStateObject(make_device(), hCollection);

   /* 不透明度微图 0x400（ALLOW_OPACITY_MICROMAPS_0110）换成 Vulkan 的 bit 24：集合
    * 的管线库带 D3D12_RT_CREATE_OPACITY_MICROMAP，链接它的最终管线也带（两侧的管线
    * 配置都是 0x400），建成行写换算之后的 flags 0x1000000。 */
   d3d12_fake_backend_reset();
   sink_reset();
   d3d12_fake_backend_set_rt_pipeline_stack_size(128);
   build_collection(&b_collection, make_global_rs_handle(),
                    make_local_rs_handle(), 0,
                    D3D12DDI_EXPORT_SUMMARY_FLAG_NONE);
   b_collection.pipeline_config.Flags =
      D3D12DDI_RAYTRACING_PIPELINE_FLAG_ALLOW_OPACITY_MICROMAPS_0110;
   hCollection = make_second_state_object();
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_collection.args,
                                        hCollection,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   rec = d3d12_fake_backend_rt_pipeline_call(0);
   CHECK(rec != NULL && rec->name != NULL &&
         strcmp(rec->name, "rt:rt_pipeline_create") == 0);
   if (rec != NULL) {
      CHECK(rec->is_library);
      CHECK(rec->create_flags == D3D12_RT_CREATE_OPACITY_MICROMAP);
      CHECK(rec->create_flags == 0x1000000u);
   }
   CHECK(sink_contains("pipeline flags 0x1000000"));

   base = (unsigned)d3d12_fake_backend_rt_pipeline_call_count();
   sink_reset();
   build_collection_pipeline(&b, 1, make_global_rs_handle(), hCollection,
                             &b_collection.subobjects[2]);
   b.pipeline_config.Flags =
      D3D12DDI_RAYTRACING_PIPELINE_FLAG_ALLOW_OPACITY_MICROMAPS_0110;
   hStateObject = make_state_object();
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   rec = d3d12_fake_backend_rt_pipeline_call((int)base);
   CHECK(rec != NULL && rec->name != NULL &&
         strcmp(rec->name, "rt:rt_pipeline_create") == 0);
   if (rec != NULL) {
      CHECK(!rec->is_library);
      CHECK(rec->create_flags == D3D12_RT_CREATE_OPACITY_MICROMAP);
      CHECK(rec->create_flags == 0x1000000u);
   }
   CHECK(sink_contains("pipeline flags 0x1000000"));
   core_table.pfnDestroyStateObject(make_device(), hStateObject);

   /* 不带 0x400 的管线：换算后的 flags 里没有这一位。另两位照旧各管各的。 */
   d3d12_fake_backend_reset();
   sink_reset();
   build_simple(&b, make_global_rs_handle(), make_local_rs_handle());
   hStateObject = make_state_object();
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   rec = d3d12_fake_backend_rt_pipeline_call(0);
   CHECK(rec != NULL);
   if (rec != NULL) {
      CHECK(rec->create_flags == 0u);
      CHECK((rec->create_flags & D3D12_RT_CREATE_OPACITY_MICROMAP) == 0);
   }
   CHECK(sink_contains("pipeline flags 0x0"));
   core_table.pfnDestroyStateObject(make_device(), hStateObject);

   sink_reset();
   d3d12_fake_backend_reset();
   build_simple(&b, make_global_rs_handle(), make_local_rs_handle());
   b.pipeline_config.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_TRIANGLES;
   hStateObject = make_state_object();
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   rec = d3d12_fake_backend_rt_pipeline_call(0);
   CHECK(rec != NULL);
   if (rec != NULL) {
      CHECK(rec->create_flags == D3D12_RT_CREATE_SKIP_TRIANGLES);
      CHECK((rec->create_flags & D3D12_RT_CREATE_OPACITY_MICROMAP) == 0);
   }
   CHECK(sink_contains("pipeline flags 0x1000"));
   core_table.pfnDestroyStateObject(make_device(), hStateObject);

   core_table.pfnDestroyStateObject(make_device(), hCollection);
   record_rt_tier(0, (unsigned)D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED);
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("pipeline flags: 0x1000 on the library and the final pipeline, 0x2000 "
          "on a pipeline of its own, 0x1000000 for the opacity micromap flag on "
          "both the library and the final pipeline, a differing collection "
          "config rejected\n");
}

/* ---- 用例 18、19：可追加的光追管线与组号偏移 ------------------------------
 *
 * 带 ALLOW_STATE_OBJECT_ADDITIONS（0x4，层级 1.1）的光追管线建成两条后端管线：先
 * 一条带全部阶段、组与链接的集合库的管线库 L，再一条只链接 L、自己没有阶段与组的
 * 最终管线 F。标识取 L 的组句柄（追加时链接的是 L），组栈大小按组号对 F 量，销毁时
 * F 在前、L 在后。
 */

/* 组合 B（三个组）之后追加一个状态对象配置子对象：带 0x4 时是一条可追加的光追管线。 */
static D3D12DDI_STATE_OBJECT_CONFIG_0054 additions_config;

static void
build_addable_pipeline(struct rtp_build *b, D3D12DDI_HROOTSIGNATURE global,
                       D3D12DDI_HROOTSIGNATURE local)
{
   build_simple(b, global, local);
   additions_config.Flags =
      D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS;
   add_subobject(b, 7, D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG,
                 &additions_config);
   b->args.NumSubobjects = 8;
}

/* 只在指定的那一次 rt_pipeline_create 上回失败码的后端表：两段式建立的第二步失败要
 * 靠它（假后端注入的失败对两次建立都生效，那样第一步就失败了）。表本身是假后端表
 * 的副本，其余入口不变。 */
static struct d3d12_device_backend additions_backend;
static struct d3d12_rt_backend additions_rt;
static HRESULT (*additions_create_orig)(
   struct d3d12_device *dev, const struct d3d12_rt_pipeline_desc *desc,
   void **out_pipeline);
static unsigned additions_create_calls;
static unsigned additions_fail_call;
static long additions_fail_hr;

static HRESULT
additions_rt_pipeline_create(struct d3d12_device *dev,
                             const struct d3d12_rt_pipeline_desc *desc,
                             void **out_pipeline)
{
   additions_create_calls++;
   if (additions_fail_call != 0 && additions_create_calls == additions_fail_call)
      return (HRESULT)additions_fail_hr;
   return additions_create_orig(dev, desc, out_pipeline);
}

/* 用例 18：可追加的光追管线建成两步：库带全部阶段与组，最终管线 0 个阶段、0 个组、
 * 只链接库；标识取库里的组句柄，栈大小对最终管线量；销毁次序 F 先、L 后。第二步失败
 * 时库被收回并回 E_FAIL；层级 0 下带 0x4 仍按未实现拒绝、后端一次也没收到。 */
static void
case_additions_library(void)
{
   static struct rtp_build b;
   static struct rtp_build b_collection;
   D3D12DDI_HSTATEOBJECT_0054 hCollection;
   D3D12DDI_HSTATEOBJECT_0054 hStateObject;
   const struct d3d12_rt_state_object *so;
   const struct d3d12_fake_backend_rt_pipeline_call *lib_rec;
   const struct d3d12_fake_backend_rt_pipeline_call *final_rec;
   const struct d3d12_rt_export *entry;
   struct d3d12_rt_state_object_info info;
   void *library;
   void *final_pipeline;
   unsigned base;

   create_root_signatures();
   create_local_root_signature(1);
   record_rt_tier(1, (unsigned)D3D12DDI_RAYTRACING_TIER_1_2);

   d3d12_fake_backend_reset();
   sink_reset();
   d3d12_fake_backend_set_rt_pipeline_stack_size(128);
   build_addable_pipeline(&b, make_global_rs_handle(), make_local_rs_handle());
   hStateObject = make_state_object();
   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &b.args) ==
         d3d12_rt_state_object_private_size());
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   so = (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate;
   library = d3d12_rt_state_object_library(so);
   final_pipeline = d3d12_rt_state_object_pipeline(so);
   CHECK(library != NULL && final_pipeline != NULL && library != final_pipeline);
   CHECK(sink_contains("state object flags 0x4, additions accepted"));

   lib_rec = create_record(0, 0);
   final_rec = create_record(0, 1);
   CHECK(lib_rec != NULL && final_rec != NULL);
   CHECK(create_record(0, 2) == NULL);
   if (lib_rec == NULL || final_rec == NULL) {
      fprintf(stderr, "FAIL: the two pipeline creates are not recorded: %s",
              sink_buf);
      fails++;
      return;
   }
   /* 第一步：库，带全部三个阶段与三个组，没有链接的库。 */
   CHECK(lib_rec->is_library);
   CHECK(lib_rec->stage_count == 3);
   CHECK(lib_rec->group_count == 3);
   CHECK(lib_rec->library_count == 0);
   CHECK(lib_rec->pipeline == library);
   /* 第二步：非库，0 个阶段、0 个组，只链接第一步交回的句柄；其余描述相同。 */
   CHECK(!final_rec->is_library);
   CHECK(final_rec->stage_count == 0 && final_rec->group_count == 0);
   CHECK(final_rec->library_count == 1);
   if (final_rec->library_count == 1)
      CHECK(final_rec->libraries[0] == library);
   CHECK(final_rec->pipeline == final_pipeline);
   CHECK(final_rec->max_recursion_depth == lib_rec->max_recursion_depth);
   CHECK(final_rec->max_payload_size == lib_rec->max_payload_size);
   CHECK(final_rec->max_hit_attribute_size == lib_rec->max_hit_attribute_size);
   CHECK(final_rec->create_flags == lib_rec->create_flags);

   /* 标识取库的组句柄（HG0 是组 2），组栈大小对最终管线的同一个组号量。 */
   entry = d3d12_rt_state_object_export(
      so, d3d12_rt_state_object_find_export(so, L"HG0"));
   CHECK(entry != NULL && entry->has_group);
   if (entry != NULL) {
      CHECK(entry->group == 2);
      CHECK(entry->identifier[0] == 0x22);
      CHECK(memcmp(core_table.pfnGetShaderIdentifier(hStateObject, L"HG0"),
                   entry->identifier, D3D12_RT_IDENTIFIER_BYTES) == 0);
      CHECK(entry->stack_size[D3D12_RT_GROUP_SHADER_CLOSEST_HIT] == 128);
   }
   CHECK(group_handles_query_recorded(0, library, 3));
   CHECK(stack_size_query_recorded(0, final_pipeline, 2,
                                   D3D12_RT_GROUP_SHADER_CLOSEST_HIT));
   CHECK(!stack_size_query_recorded(0, library, 2,
                                    D3D12_RT_GROUP_SHADER_CLOSEST_HIT));
   CHECK(d3d12_rt_state_object_get_info(so, &info));
   CHECK(info.type == D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE);
   CHECK(info.export_count == 4);
   /* 缺省栈大小：光线生成 128 + max(最近命中 128, 未命中 128) × 1 + 同一个值 × 1
    * + 2 × 可调用 0 = 384。 */
   CHECK(info.default_stack_size == 384);

   /* 销毁：最终管线先交回，库后交回。 */
   base = (unsigned)d3d12_fake_backend_rt_pipeline_call_count();
   core_table.pfnDestroyStateObject(make_device(), hStateObject);
   CHECK((unsigned)d3d12_fake_backend_rt_pipeline_call_count() == base + 2);
   if ((unsigned)d3d12_fake_backend_rt_pipeline_call_count() == base + 2) {
      const struct d3d12_fake_backend_rt_pipeline_call *first =
         d3d12_fake_backend_rt_pipeline_call((int)base);
      const struct d3d12_fake_backend_rt_pipeline_call *second =
         d3d12_fake_backend_rt_pipeline_call((int)base + 1);

      CHECK(first != NULL && first->name != NULL &&
            strcmp(first->name, "rt:rt_pipeline_destroy") == 0 &&
            first->pipeline == final_pipeline);
      CHECK(second != NULL && second->name != NULL &&
            strcmp(second->name, "rt:rt_pipeline_destroy") == 0 &&
            second->pipeline == library);
   }

   /* 第二步（最终管线）失败：已经建出的库被收回，回 E_FAIL，对象没有建成。 */
   d3d12_fake_backend_reset();
   sink_reset();
   additions_backend = *d3d12_fake_backend_table();
   additions_create_orig = additions_backend.rt->rt_pipeline_create;
   additions_rt = *additions_backend.rt;
   additions_rt.rt_pipeline_create = additions_rt_pipeline_create;
   additions_backend.rt = &additions_rt;
   additions_create_calls = 0;
   additions_fail_call = 2;
   additions_fail_hr = (long)E_FAIL;
   dev->backend = &additions_backend;
   hStateObject = make_state_object();
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         E_FAIL);
   CHECK(additions_create_calls == 2);
   CHECK(!d3d12_rt_state_object_is_compiled(
      (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate));
   CHECK(d3d12_rt_state_object_pipeline(
            (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate) ==
         NULL);
   CHECK(d3d12_rt_state_object_library(
            (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate) ==
         NULL);
   CHECK(sink_contains("could not create the ray tracing pipeline that links its "
                       "own addable library"));
   CHECK(sink_contains("rejected input: type 3"));
   /* 建出来的那条库确实交回了后端：第一步的记录给出它的句柄，销毁一项按这个句柄找
    * 得到（第二步的失败没有到后端，因此这里只有一条建库与一条销毁）。 */
   {
      const struct d3d12_fake_backend_rt_pipeline_call *lib_record =
         create_record(0, 0);
      const int count = d3d12_fake_backend_rt_pipeline_call_count();
      int destroyed = 0;
      int k;

      CHECK(lib_record != NULL && lib_record->is_library);
      CHECK(create_record(0, 1) == NULL);
      for (k = 0; k < count; k++) {
         const struct d3d12_fake_backend_rt_pipeline_call *rec =
            d3d12_fake_backend_rt_pipeline_call(k);

         if (rec == NULL || rec->name == NULL)
            continue;
         if (strcmp(rec->name, "rt:rt_pipeline_destroy") == 0 &&
             lib_record != NULL && rec->pipeline == lib_record->pipeline)
            destroyed = 1;
      }
      CHECK(destroyed);
   }
   dev->backend = d3d12_fake_backend_table();
   additions_fail_call = 0;

   /* 层级 0 下带 0x4：规则头按未实现拒绝，后端一次也没收到。 */
   record_rt_tier(0, (unsigned)D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED);
   d3d12_fake_backend_reset();
   sink_reset();
   hStateObject = make_state_object();
   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &b.args) == 0);
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         E_NOTIMPL);
   CHECK(sink_contains("ALLOW_STATE_OBJECT_ADDITIONS"));
   CHECK((unsigned)d3d12_fake_backend_rt_pipeline_call_count() == 0);

   /* 集合带 0x4：规则头收下这一位，建成行写出该位的取值与"收下"，不写成没给；
    * 集合照第三阶段建成一条库，不走两步。 */
   record_rt_tier(1, (unsigned)D3D12DDI_RAYTRACING_TIER_1_2);
   d3d12_fake_backend_reset();
   sink_reset();
   build_collection(&b_collection, make_global_rs_handle(), make_local_rs_handle(),
                    (unsigned)
                       D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS,
                    D3D12DDI_EXPORT_SUMMARY_FLAG_NONE);
   hCollection = make_second_state_object();
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_collection.args,
                                        hCollection,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   CHECK(sink_contains("created: collection library"));
   CHECK(sink_contains("state object flags 0x4, additions accepted"));
   CHECK(sink_contains("two step pipeline built as one"));
   CHECK(!sink_contains("additions not given"));
   CHECK(create_record(0, 1) == NULL);
   core_table.pfnDestroyStateObject(make_device(), hCollection);
   record_rt_tier(0, (unsigned)D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED);

   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("additions: library then self-linked pipeline, identifiers from the "
          "library, destroy order pipeline then library\n");
}

/* 用例 19：链接一份集合库的组号偏移。管线自己的四个组在前（光线生成 0、未命中 1、
 * 可调用 2、程序化命中组 HG2 3），集合的库有三组接在后面（未命中 4、HG0 5、HG1 6）：
 * 集合里的导出按它在最终管线里的组号量栈大小，HG0 是 5、HG1 是 6。
 *
 * 这一次的取栈大小调用超过假后端的记录条数上限（16 条），因此这一项换成下面的捕获
 * 包装：记下管线、组号与着色器种类，再交给假后端。 */
#define CAPTURE_STACK_QUERIES 24

struct capture_stack_query {
   const void *pipeline;
   unsigned group;
   unsigned group_shader;
};

static struct d3d12_device_backend capture_backend;
static struct d3d12_rt_backend capture_rt;
static uint64_t (*capture_stack_orig)(struct d3d12_device *dev, void *pipeline,
                                      uint32_t group, unsigned group_shader);
static struct capture_stack_query capture_stack_queries[CAPTURE_STACK_QUERIES];
static unsigned capture_stack_query_count;

static uint64_t
capture_rt_pipeline_group_stack_size(struct d3d12_device *dev, void *pipeline,
                                     uint32_t group, unsigned group_shader)
{
   if (capture_stack_query_count < CAPTURE_STACK_QUERIES) {
      struct capture_stack_query *query =
         &capture_stack_queries[capture_stack_query_count];

      query->pipeline = pipeline;
      query->group = group;
      query->group_shader = group_shader;
      capture_stack_query_count++;
   }
   return capture_stack_orig(dev, pipeline, group, group_shader);
}

/* 捕获里有没有对 pipeline 的 group 号、group_shader 种类取栈大小的一次调用。 */
static int
capture_stack_query_seen(const void *pipeline, unsigned group,
                         unsigned group_shader)
{
   unsigned i;

   for (i = 0; i < capture_stack_query_count; i++) {
      if (capture_stack_queries[i].pipeline == pipeline &&
          capture_stack_queries[i].group == group &&
          capture_stack_queries[i].group_shader == group_shader)
         return 1;
   }
   return 0;
}

/* 三组的集合（组号：未命中 0、HG0 1、HG1 2）：摘要列四个着色器，两个命中组按子对象
 * 次序接在导出表末尾。 */
static D3D12DDI_STATE_OBJECT_CONFIG_0054 offset_config;
static D3D12DDI_HIT_GROUP_DESC_0054 offset_hit_groups[2];

static void
build_offset_collection(struct rtp_build *b)
{
   static const struct rtp_node_spec nodes[4] = {
      { L"rtp_miss1", L"?rtp_miss1@@YAXURtpPayload@@@Z", 0 },
      { L"rtp_hg0_chit",
        L"?rtp_hg0_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
        1 },
      { L"rtp_hg1_ahit",
        L"?rtp_hg1_ahit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
        1 },
      { L"rtp_hg1_chit",
        L"?rtp_hg1_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
        1 },
   };

   memset(offset_hit_groups, 0, sizeof(offset_hit_groups));
   offset_hit_groups[0].HitGroupExport = L"HG0";
   offset_hit_groups[0].Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   offset_hit_groups[0].ClosestHitShaderImport = L"rtp_hg0_chit";
   offset_hit_groups[1].HitGroupExport = L"HG1";
   offset_hit_groups[1].Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   offset_hit_groups[1].AnyHitShaderImport = L"rtp_hg1_ahit";
   offset_hit_groups[1].ClosestHitShaderImport = L"rtp_hg1_chit";

   build_collection_of(b, make_global_rs_handle(), make_local_rs_handle(),
                       &offset_config, nodes, 4, &offset_hit_groups[0]);
   /* 第二个命中组接在摘要之后：命中组的次序按子对象次序，导出表里两个命中组因此是
    * 第 5、第 6 项，组号 1 与 2。 */
   add_subobject(b, b->args.NumSubobjects,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP,
                 &offset_hit_groups[1]);
   b->args.NumSubobjects++;
}

/* 四个组的光追管线：自己的库交出六项（光线生成、未命中、可调用、程序化命中组的两个
 * 着色器与 HG2），另链接一份三组的集合，且带 0x4（建成"库加自链接"两步）。 */
static D3D12DDI_EXPORT_DESC_0054 offset_own_exports[6];

static void
build_offset_pipeline(struct rtp_build *b, D3D12DDI_HSTATEOBJECT_0054 collection)
{
   static const struct {
      const wchar_t *name;
      const wchar_t *mangled;
      int has_local;
   } nodes[6] = {
      { L"rtp_raygen", L"?rtp_raygen@@YAXXZ", 0 },
      { L"rtp_miss0", L"?rtp_miss0@@YAXURtpPayload@@@Z", 0 },
      { L"rtp_call", L"?rtp_call@@YAXURtpCallData@@@Z", 0 },
      { L"rtp_hg2_isec", L"?rtp_hg2_isec@@YAXXZ", 1 },
      { L"rtp_hg2_chit", L"?rtp_hg2_chit@@YAXURtpPayload@@URtpAttrib@@@Z", 1 },
      { L"HG2", NULL, 1 },
   };
   unsigned next = 0;
   unsigned i;

   memset(b, 0, sizeof(*b));
   memset(offset_own_exports, 0, sizeof(offset_own_exports));
   for (i = 0; i < 6; i++)
      offset_own_exports[i].Name = nodes[i].name;

   b->library.pDXILLibrary = (const UINT *)rtp_container;
   b->library.NumExports = 6;
   b->library.pExports = offset_own_exports;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY,
                 &b->library);

   b->global_rs.hGlobalRootSignature = make_global_rs_handle();
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE,
                 &b->global_rs);

   b->local_rs.hLocalRootSignature = make_local_rs_handle();
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE,
                 &b->local_rs);

   b->shader_config.MaxPayloadSizeInBytes = 36;
   b->shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b->shader_config);

   b->pipeline_config.MaxTraceRecursionDepth = 2;
   b->pipeline_config.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE;
   add_subobject(b, next++,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b->pipeline_config);

   memset(&existing_collection, 0, sizeof(existing_collection));
   existing_collection.hExistingCollection = collection;
   existing_collection.NumExports = 0;
   existing_collection.pExports = NULL;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION,
                 &existing_collection);

   memset(b->hit_groups, 0, sizeof(b->hit_groups));
   b->hit_groups[0].HitGroupExport = L"HG2";
   b->hit_groups[0].Type = D3D12DDI_HIT_GROUP_TYPE_PROCEDURAL_PRIMITIVE;
   b->hit_groups[0].IntersectionShaderImport = L"rtp_hg2_isec";
   b->hit_groups[0].ClosestHitShaderImport = L"rtp_hg2_chit";
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP,
                 &b->hit_groups[0]);

   additions_config.Flags =
      D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG,
                 &additions_config);

   for (i = 0; i < 6; i++) {
      b->nodes[i].ExportNameUnmangled = nodes[i].name;
      b->nodes[i].ExportNameMangled = nodes[i].mangled;
      b->nodes[i].NumAssociatedSubobjects = nodes[i].has_local ? 2u : 1u;
      b->node_assoc[i][0] = &b->subobjects[1];
      b->node_assoc[i][1] = &b->subobjects[2];
      b->nodes[i].ppAssociatedSubobjects = b->node_assoc[i];
      b->nodes[i].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   }
   b->summary.NumExportedFunctions = 6;
   b->summary.pSummaries = b->nodes;
   b->summary.OverallFlags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b->summary);

   b->args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   b->args.NumSubobjects = next;
   b->args.pSubobjects = b->subobjects;
   b->node_count = 6;
}

static void
case_additions_group_index(void)
{
   static struct rtp_build b_collection;
   static struct rtp_build b;
   D3D12DDI_HSTATEOBJECT_0054 hCollection;
   D3D12DDI_HSTATEOBJECT_0054 hStateObject;
   const struct d3d12_rt_state_object *so;
   const struct d3d12_fake_backend_rt_pipeline_call *lib_rec;
   const struct d3d12_fake_backend_rt_pipeline_call *final_rec;
   const struct d3d12_rt_export *entry;
   struct d3d12_rt_state_object_info info;
   void *collection_library;
   void *final_pipeline;

   create_root_signatures();
   create_local_root_signature(1);
   record_rt_tier(1, (unsigned)D3D12DDI_RAYTRACING_TIER_1_2);
   d3d12_fake_backend_reset();
   sink_reset();
   d3d12_fake_backend_set_rt_pipeline_stack_size(128);

   /* 三组的集合：组号 0 未命中、1 HG0、2 HG1。 */
   build_offset_collection(&b_collection);
   hCollection = make_second_state_object();
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_collection.args,
                                        hCollection,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   collection_library = d3d12_rt_state_object_pipeline(
      (const struct d3d12_rt_state_object *)hCollection.pDrvPrivate);
   CHECK(collection_library != NULL);

   /* 管线：自己的四组，另链接那份集合。第一条后端管线是库，带管线自己的阶段与组，
    * 并链接集合的库；第二条只链接第一条。取栈大小一项换成捕获包装（见上）。 */
   sink_reset();
   capture_backend = *d3d12_fake_backend_table();
   capture_stack_orig = capture_backend.rt->rt_pipeline_group_stack_size;
   capture_rt = *capture_backend.rt;
   capture_rt.rt_pipeline_group_stack_size =
      capture_rt_pipeline_group_stack_size;
   capture_backend.rt = &capture_rt;
   capture_stack_query_count = 0;
   dev->backend = &capture_backend;
   build_offset_pipeline(&b, hCollection);
   hStateObject = make_state_object();
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hStateObject,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   so = (const struct d3d12_rt_state_object *)hStateObject.pDrvPrivate;
   lib_rec = create_record(1, 0);
   final_rec = create_record(1, 1);
   CHECK(lib_rec != NULL && final_rec != NULL);
   if (lib_rec == NULL || final_rec == NULL) {
      fprintf(stderr, "FAIL: the two pipeline creates are not recorded: %s",
              sink_buf);
      fails++;
      return;
   }
   CHECK(lib_rec->is_library);
   CHECK(lib_rec->stage_count == 5);
   CHECK(lib_rec->group_count == 4);
   CHECK(lib_rec->library_count == 1);
   if (lib_rec->library_count == 1)
      CHECK(lib_rec->libraries[0] == collection_library);
   CHECK(!final_rec->is_library);
   CHECK(final_rec->stage_count == 0 && final_rec->group_count == 0);
   CHECK(final_rec->library_count == 1);
   if (final_rec->library_count == 1)
      CHECK(final_rec->libraries[0] == lib_rec->pipeline);
   final_pipeline = d3d12_rt_state_object_pipeline(so);

   /* 组号：HG2 是管线自己的第 4 组（号 3）；集合的库接在后面，集合里的未命中、HG0、
    * HG1 依次是 4、5、6。 */
   entry = d3d12_rt_state_object_export(
      so, d3d12_rt_state_object_find_export(so, L"HG2"));
   CHECK(entry != NULL && entry->has_group && entry->group == 3);
   CHECK(capture_stack_query_seen(final_pipeline, 3,
                                  D3D12_RT_GROUP_SHADER_CLOSEST_HIT));
   CHECK(capture_stack_query_seen(final_pipeline, 3,
                                  D3D12_RT_GROUP_SHADER_INTERSECTION));

   entry = d3d12_rt_state_object_export(
      so, d3d12_rt_state_object_find_export(so, L"HG0"));
   CHECK(entry != NULL && entry->has_group);
   if (entry != NULL) {
      CHECK(entry->group == 5);
      /* 标识来自集合的库内第 1 组（0x20 + 1）。 */
      CHECK(entry->identifier[0] == 0x21);
      CHECK(entry->stack_size[D3D12_RT_GROUP_SHADER_CLOSEST_HIT] == 128);
   }
   CHECK(capture_stack_query_seen(final_pipeline, 5,
                                  D3D12_RT_GROUP_SHADER_CLOSEST_HIT));
   entry = d3d12_rt_state_object_export(
      so, d3d12_rt_state_object_find_export(so, L"HG1"));
   CHECK(entry != NULL && entry->has_group && entry->group == 6);
   CHECK(capture_stack_query_seen(final_pipeline, 6,
                                  D3D12_RT_GROUP_SHADER_CLOSEST_HIT));
   CHECK(capture_stack_query_seen(final_pipeline, 6,
                                  D3D12_RT_GROUP_SHADER_ANY_HIT));
   CHECK(d3d12_rt_state_object_get_info(so, &info));
   CHECK(info.export_count == 12);
   /* 缺省栈大小：光线生成 128 + max(最近命中 128, 未命中 128, 相交 + 任意命中 256)
    * × 1 + max(最近命中 128, 未命中 128) × (2 - 1) + 2 × 可调用 128 = 768。 */
   CHECK(info.default_stack_size == 768);

   dev->backend = d3d12_fake_backend_table();
   core_table.pfnDestroyStateObject(make_device(), hStateObject);
   core_table.pfnDestroyStateObject(make_device(), hCollection);
   record_rt_tier(0, (unsigned)D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED);
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("group index: own 4 groups then the collection's 3, HG0 queried at 5, "
          "HG1 at 6\n");
}

/* ---- 用例 20、21：追加（pfnAddToStateObject） ---------------------------------
 *
 * 追加建的管线条数超出假后端记录的上限（16 条），因此这一段的用例把后端表的建管线与
 * 销毁两项换成自己的包装：记下追加用例要核对的字段，再交给假后端。其余入口不变。
 */

/* 追加用例要同时持有多份状态对象：父对象、被引用的集合、子对象、孙对象与不建成的若干
 * 份（拒绝的用例各用一份）。 */
#define ADD_SLOTS 8
static uint64_t add_slot_mem[ADD_SLOTS][32];

static D3D12DDI_HSTATEOBJECT_0054
make_slot_state_object(unsigned slot)
{
   D3D12DDI_HSTATEOBJECT_0054 h;

   CHECK(slot < ADD_SLOTS);
   memset(add_slot_mem[slot % ADD_SLOTS], 0, sizeof(add_slot_mem[0]));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = add_slot_mem[slot % ADD_SLOTS];
   return h;
}

/* 一次建管线的记录：追加用例要核对的描述字段与交回的管线。 */
struct add_pipeline_record {
   bool is_library;
   uint32_t stage_count;
   uint32_t group_count;
   uint32_t library_count;
   const void *libraries[4];
   uint32_t max_recursion_depth;
   uint32_t create_flags;
   uint32_t push_constant_size;
   uint32_t max_payload_size;
   uint32_t max_hit_attribute_size;
   void *pipeline;
};

#define ADD_CREATE_RECORDS 24
#define ADD_DESTROY_RECORDS 24

static struct d3d12_device_backend add_backend;
static struct d3d12_rt_backend add_rt;
static HRESULT (*add_create_orig)(
   struct d3d12_device *dev, const struct d3d12_rt_pipeline_desc *desc,
   void **out_pipeline);
static void (*add_destroy_orig)(struct d3d12_device *dev, void *pipeline);
static struct add_pipeline_record add_creates[ADD_CREATE_RECORDS];
static unsigned add_create_count;
static void *add_destroys[ADD_DESTROY_RECORDS];
static unsigned add_destroy_count;
/* 让第 n 次建管线失败（0 起的计数，-1 表示不注入）：追加的第二步（F_C）失败要靠它。
 * 假后端注入的失败对两次建立都生效，那样第一步（L_C）就失败了。 */
static int add_fail_create_at = -1;

static HRESULT
add_rt_pipeline_create(struct d3d12_device *dev,
                       const struct d3d12_rt_pipeline_desc *desc,
                       void **out_pipeline)
{
   HRESULT hr;

   if (add_fail_create_at >= 0 &&
       add_create_count == (unsigned)add_fail_create_at) {
      /* 与真实后端失败的做法相同：回失败码，不交管线。 */
      if (out_pipeline != NULL)
         *out_pipeline = NULL;
      hr = E_FAIL;
   } else {
      hr = add_create_orig(dev, desc, out_pipeline);
   }

   if (desc != NULL && add_create_count < ADD_CREATE_RECORDS) {
      struct add_pipeline_record *rec = &add_creates[add_create_count];
      uint32_t i;

      memset(rec, 0, sizeof(*rec));
      rec->is_library = desc->is_library;
      rec->stage_count = desc->stage_count;
      rec->group_count = desc->group_count;
      rec->library_count = desc->library_count;
      for (i = 0; i < desc->library_count && i < 4; i++)
         rec->libraries[i] = desc->libraries[i];
      rec->max_recursion_depth = desc->max_recursion_depth;
      rec->create_flags = desc->create_flags;
      rec->push_constant_size = desc->push_constant_size;
      rec->max_payload_size = desc->max_payload_size;
      rec->max_hit_attribute_size = desc->max_hit_attribute_size;
      rec->pipeline = out_pipeline != NULL ? *out_pipeline : NULL;
   }
   add_create_count++;
   return hr;
}

static void
add_rt_pipeline_destroy(struct d3d12_device *dev, void *pipeline)
{
   if (add_destroy_count < ADD_DESTROY_RECORDS)
      add_destroys[add_destroy_count] = pipeline;
   add_destroy_count++;
   add_destroy_orig(dev, pipeline);
}

/* 取组栈大小的一次提问：管线、组号与着色器种类。这一项也要包一层：假后端的调用记录只
 * 留 16 条（追加用例建的管线条数就超了），而"父对象的导出按 F_C 的组号量"要靠它钉住。 */
struct add_stack_query {
   const void *pipeline;
   unsigned group;
   unsigned group_shader;
};

#define ADD_STACK_QUERIES 128

static uint64_t (*add_stack_orig)(struct d3d12_device *dev, void *pipeline,
                                  uint32_t group, unsigned group_shader);
static struct add_stack_query add_stack_queries[ADD_STACK_QUERIES];
static unsigned add_stack_query_count;

static uint64_t
add_rt_pipeline_group_stack_size(struct d3d12_device *dev, void *pipeline,
                                 uint32_t group, unsigned group_shader)
{
   const uint64_t size = add_stack_orig(dev, pipeline, group, group_shader);

   if (add_stack_query_count < ADD_STACK_QUERIES) {
      struct add_stack_query *q = &add_stack_queries[add_stack_query_count];

      q->pipeline = pipeline;
      q->group = group;
      q->group_shader = group_shader;
   }
   add_stack_query_count++;
   return size;
}

/* 从第 from 次提问起：有没有对 pipeline 的第 group 组、group_shader 种类取过；有没有对
 * pipeline 取过（不看组号）；有没有拿第 group 组、group_shader 种类取过（不看管线）。 */
static int
add_stack_query_seen(unsigned from, const void *pipeline, unsigned group,
                     unsigned group_shader)
{
   unsigned i;

   for (i = from; i < add_stack_query_count && i < ADD_STACK_QUERIES; i++) {
      const struct add_stack_query *q = &add_stack_queries[i];

      if (q->pipeline == pipeline && q->group == group &&
          q->group_shader == group_shader)
         return 1;
   }
   return 0;
}

static int
add_stack_query_on(unsigned from, const void *pipeline)
{
   unsigned i;

   for (i = from; i < add_stack_query_count && i < ADD_STACK_QUERIES; i++) {
      if (add_stack_queries[i].pipeline == pipeline)
         return 1;
   }
   return 0;
}

static int
add_stack_query_kind(unsigned from, unsigned group, unsigned group_shader)
{
   unsigned i;

   for (i = from; i < add_stack_query_count && i < ADD_STACK_QUERIES; i++) {
      if (add_stack_queries[i].group == group &&
          add_stack_queries[i].group_shader == group_shader)
         return 1;
   }
   return 0;
}

/* 换成捕获表，清空记录。 */
static void
add_capture_begin(void)
{
   add_backend = *d3d12_fake_backend_table();
   add_create_orig = add_backend.rt->rt_pipeline_create;
   add_destroy_orig = add_backend.rt->rt_pipeline_destroy;
   add_stack_orig = add_backend.rt->rt_pipeline_group_stack_size;
   add_rt = *add_backend.rt;
   add_rt.rt_pipeline_create = add_rt_pipeline_create;
   add_rt.rt_pipeline_destroy = add_rt_pipeline_destroy;
   add_rt.rt_pipeline_group_stack_size =
      add_rt_pipeline_group_stack_size;
   add_backend.rt = &add_rt;
   add_create_count = 0;
   add_destroy_count = 0;
   add_stack_query_count = 0;
   add_fail_create_at = -1;
   memset(add_creates, 0, sizeof(add_creates));
   memset(add_destroys, 0, sizeof(add_destroys));
   memset(add_stack_queries, 0, sizeof(add_stack_queries));
   dev->backend = &add_backend;
}

static void
add_capture_end(void)
{
   dev->backend = d3d12_fake_backend_table();
}

/* 捕获里有没有交回这个管线的一次销毁。 */
static int
add_destroy_seen(const void *pipeline)
{
   unsigned i;

   for (i = 0; i < add_destroy_count && i < ADD_DESTROY_RECORDS; i++) {
      if (add_destroys[i] == pipeline)
         return 1;
   }
   return 0;
}

/* 一次追加的建立参数：子对象取自 rtp_build 的组合，父对象由调用方给。 */
static D3D12DDIARG_ADD_TO_STATE_OBJECT_0072
make_add_args(const struct rtp_build *b, D3D12DDI_HSTATEOBJECT_0054 parent)
{
   D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 args;

   memset(&args, 0, sizeof(args));
   args.Type = b->args.Type;
   args.NumSubobjects = b->args.NumSubobjects;
   args.pSubobjects = b->args.pSubobjects;
   args.StateObjectToGrowFrom = parent;
   return args;
}

/* 一处拒绝：大小入口回 0、追加入口回要的码，原因行写出要核对的那一段，后端一次也没
 * 收到建管线。 */
/* 两份以上的追加判断共用的身体：交给两个入口一份不合规的追加，两者都拒绝同一个错误
 * 码、原因行写出对象与取值、后端一次也没收到。calc_accepts 为真时只要求建立入口拒绝：
 * 大小入口只量大小，需要翻译之后才知道的原因（例如与父对象重名）它那一步还看不到。 */
static void
expect_add_reject_impl(const char *what, struct rtp_build *b,
                       D3D12DDI_HSTATEOBJECT_0054 parent, HRESULT want,
                       const char *reason, int calc_accepts)
{
   D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 args = make_add_args(b, parent);
   D3D12DDI_HSTATEOBJECT_0054 hChild = make_slot_state_object(7);
   const unsigned base = add_create_count;
   SIZE_T size;

   sink_reset();
   size = core_table.pfnCalcPrivateAddToStateObjectSize(make_device(), &args);
   CHECK(size == (calc_accepts ? d3d12_rt_state_object_private_size() : 0));
   CHECK(core_table.pfnAddToStateObject(make_device(), &args, hChild,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         want);
   if (!sink_contains(reason)) {
      fprintf(stderr, "FAIL: the rejection \"%s\" does not name \"%s\": %s\n",
              what, reason, sink_buf);
      fails++;
   }
   CHECK(add_create_count == base);
}

/* 两个入口都拒绝的那一类。 */
static void
expect_add_reject(const char *what, struct rtp_build *b,
                  D3D12DDI_HSTATEOBJECT_0054 parent, HRESULT want,
                  const char *reason)
{
   expect_add_reject_impl(what, b, parent, want, reason, 0);
}

/* 大小入口接受、建立入口拒绝的那一类（原因要翻译之后才知道）。 */
static void
expect_add_late_reject(const char *what, struct rtp_build *b,
                       D3D12DDI_HSTATEOBJECT_0054 parent, HRESULT want,
                       const char *reason)
{
   expect_add_reject_impl(what, b, parent, want, reason, 1);
}

/* 组合 B 加一个状态对象配置子对象：带 0x4 时是可以被追加的光追管线（父对象），不带时
 * 是不能被追加的那一种。 */
static D3D12DDI_STATE_OBJECT_CONFIG_0054 add_parent_config;

static void
build_add_parent(struct rtp_build *b, unsigned config_flags)
{
   build_simple(b, make_global_rs_handle(), make_local_rs_handle());
   add_parent_config.Flags = (D3D12DDI_STATE_OBJECT_FLAGS)config_flags;
   add_subobject(b, b->args.NumSubobjects,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG,
                 &add_parent_config);
   b->args.NumSubobjects++;
}

/* 建一份带 0x4 的光追管线当父对象（建成的库与最终管线两条）。 */
static void
create_add_parent(D3D12DDI_HSTATEOBJECT_0054 hParent)
{
   static struct rtp_build b;

   build_add_parent(&b, (unsigned)
                          D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS);
   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &b.args) ==
         d3d12_rt_state_object_private_size());
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hParent,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
}

/* 用例 20：追加的判定。父对象先建成一份带 0x4 的光追管线，再逐条把不合格的追加交给
 * 两个入口：每条都拒绝、原因行写出对象与取值、后端一次也没收到。 */
static void
case_add_refusals(void)
{
   static struct rtp_build b;
   static struct rtp_build b_parent;
   D3D12DDI_HSTATEOBJECT_0054 hParent = make_slot_state_object(0);
   D3D12DDI_HSTATEOBJECT_0054 hCollection = make_slot_state_object(1);
   D3D12DDI_HSTATEOBJECT_0054 hPlain = make_slot_state_object(2);
   D3D12DDI_HSTATEOBJECT_0054 hNotCreated = make_slot_state_object(3);
   D3D12DDI_HSTATEOBJECT_0054 hScratch = make_slot_state_object(4);
   D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 args;
   unsigned base;

   create_root_signatures();
   create_local_root_signature(1);
   record_rt_tier(1, (unsigned)D3D12DDI_RAYTRACING_TIER_1_2);
   d3d12_fake_backend_reset();
   sink_reset();
   add_capture_begin();

   create_add_parent(hParent);
   base = add_create_count;

   /* 参数为空。 */
   CHECK(core_table.pfnCalcPrivateAddToStateObjectSize(make_device(), NULL) == 0);
   CHECK(core_table.pfnAddToStateObject(make_device(), NULL, hScratch,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         E_INVALIDARG);
   CHECK(sink_contains("pArgs is NULL"));

   /* 父对象句柄为空。 */
   build_add_parent(&b, (unsigned)
                          D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS);
   expect_add_reject("null parent", &b, (D3D12DDI_HSTATEOBJECT_0054){0},
                     E_INVALIDARG, "StateObjectToGrowFrom is NULL");

   /* 父对象没有建成（私有内存是零）。 */
   expect_add_reject("parent not created", &b, hNotCreated, E_INVALIDARG,
                     "has no created marker");

   /* 父对象是集合。 */
   build_collection(&b_parent, make_global_rs_handle(), make_local_rs_handle(),
                    (unsigned)
                       D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS,
                    D3D12DDI_EXPORT_SUMMARY_FLAG_NONE);
   sink_reset();
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_parent.args,
                                        hCollection,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   expect_add_reject("collection parent", &b, hCollection, E_INVALIDARG,
                     "only a raytracing pipeline can be grown");

   /* 父对象不带 0x4。 */
   build_add_parent(&b_parent, 0);
   sink_reset();
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_parent.args, hPlain,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   /* 至此父对象（库与最终管线两条）、集合与不带 0x4 的那条都已经建过一遍，往后重取
    * 基准：其后的拒绝一次也不该让后端建管线。 */
   base = add_create_count;
   expect_add_reject("parent without 0x4", &b, hPlain, E_INVALIDARG,
                     "do not set ALLOW_STATE_OBJECT_ADDITIONS");

   /* 追加部分的类型不是光追管线。 */
   b.args.Type = D3D12DDI_STATE_OBJECT_TYPE_COLLECTION;
   expect_add_reject("addition type 0", &b, hParent, E_INVALIDARG,
                     "only a raytracing pipeline");
   b.args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;

   /* 追加部分不带 0x4。 */
   build_simple(&b, make_global_rs_handle(), make_local_rs_handle());
   expect_add_reject("addition without 0x4", &b, hParent, E_INVALIDARG,
                     "does not set ALLOW_STATE_OBJECT_ADDITIONS");

   /* 着色器配置与父对象不同（载荷 40 对 36）。 */
   build_add_parent(&b, (unsigned)
                          D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS);
   b.shader_config.MaxPayloadSizeInBytes = 40;
   expect_add_reject("shader config", &b, hParent, E_INVALIDARG,
                     "has a shader config (max payload 40");

   /* 递归深度 2 对 3。 */
   build_add_parent(&b, (unsigned)
                          D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS);
   b.pipeline_config.MaxTraceRecursionDepth = 3;
   expect_add_reject("recursion depth", &b, hParent, E_INVALIDARG,
                     "MaxTraceRecursionDepth 3");

   /* Flags 0 对 0x100。 */
   build_add_parent(&b, (unsigned)
                          D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS);
   b.pipeline_config.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_TRIANGLES;
   expect_add_reject("pipeline flags", &b, hParent, E_INVALIDARG,
                     "pipeline config with Flags 0x100");

   /* 带标识的导出与父对象重名：组合 B 的光线生成、未命中与 HG0 父对象都有。 */
   build_add_parent(&b, (unsigned)
                          D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS);
   /* 重名要看翻译之后的标识，大小入口那一步还看不到：只有建立入口拒绝。 */
   expect_add_late_reject("export name conflict", &b, hParent, E_INVALIDARG,
                          "needs a name of its own");

   /* 追加部分的命中组导入的着色器不在导出表里。 */
   build_add_parent(&b, (unsigned)
                          D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS);
   b.hit_groups[0].ClosestHitShaderImport = L"rtp_ghost";
   expect_add_reject("hit group import", &b, hParent, E_INVALIDARG,
                     "which is not in the function summary");

   /* 前两次建成的记录没被拒绝的用例动过：大小入口接受时回固定头部的大小。 */
   CHECK(add_create_count == base);
   build_add_parent(&b, (unsigned)
                          D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS);
   args = make_add_args(&b, hParent);
   sink_reset();
   CHECK(core_table.pfnCalcPrivateAddToStateObjectSize(make_device(), &args) ==
         d3d12_rt_state_object_private_size());

   add_capture_end();
   core_table.pfnDestroyStateObject(make_device(), hParent);
   core_table.pfnDestroyStateObject(make_device(), hCollection);
   core_table.pfnDestroyStateObject(make_device(), hPlain);
   record_rt_tier(0, (unsigned)D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED);
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("addition refusals: parent, type, opt-in, two configs, name conflict and "
          "hit group import rejected, nothing built\n");
}

/* 一份延迟编译的集合：导出与父对象不重名（未命中 rtp_miss1、命中组 HG1 与它的两个着色
 * 器）。带 ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS 与未解析标志时不编译，导出
 * 并入引用它的状态对象本次翻译。 */
static D3D12DDI_STATE_OBJECT_CONFIG_0054 add_collection_config;
static D3D12DDI_HIT_GROUP_DESC_0054 add_collection_hit_group;

static void
build_add_collection(struct rtp_build *b)
{
   static const struct rtp_node_spec nodes[3] = {
      { L"rtp_miss1", L"?rtp_miss1@@YAXURtpPayload@@@Z", 0 },
      { L"rtp_hg1_ahit",
        L"?rtp_hg1_ahit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
        1 },
      { L"rtp_hg1_chit",
        L"?rtp_hg1_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
        1 },
   };
   unsigned i;

   memset(&add_collection_hit_group, 0, sizeof(add_collection_hit_group));
   add_collection_hit_group.HitGroupExport = L"HG1";
   add_collection_hit_group.Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   add_collection_hit_group.ClosestHitShaderImport = L"rtp_hg1_chit";
   build_collection_of(b, make_global_rs_handle(), make_local_rs_handle(),
                       &add_collection_config, nodes, 3,
                       &add_collection_hit_group);
   /* 延迟编译：带允许外部定义的标志，摘要里的导出都标未解析。 */
   add_collection_config.Flags =
      D3D12DDI_STATE_OBJECT_FLAG_ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS;
   for (i = 0; i < b->node_count; i++)
      b->nodes[i].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_UNRESOLVED_FUNCTIONS;
}

/* 一份已编译的集合：最近命中着色器与用它建的命中组 HG4（导出与父对象不重名）。 */
static D3D12DDI_STATE_OBJECT_CONFIG_0054 add_compiled_config;
static D3D12DDI_HIT_GROUP_DESC_0054 add_compiled_hit_group;

static void
build_add_compiled_collection(struct rtp_build *b)
{
   static const struct rtp_node_spec nodes[1] = {
      { L"rtp_hg0_chit",
        L"?rtp_hg0_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
        1 },
   };

   memset(&add_compiled_hit_group, 0, sizeof(add_compiled_hit_group));
   add_compiled_hit_group.HitGroupExport = L"HG4";
   add_compiled_hit_group.Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   add_compiled_hit_group.ClosestHitShaderImport = L"rtp_hg0_chit";
   build_collection_of(b, make_global_rs_handle(), make_local_rs_handle(),
                       &add_compiled_config, nodes, 1,
                       &add_compiled_hit_group);
}

/* 追加部分一（组合：EXISTING_COLLECTION + LOCAL_ROOT_SIGNATURE + HIT_GROUP +
 * STATE_OBJECT_CONFIG）：引用那份延迟编译的集合，自己的命中组 HG3 导入集合里的最近命中
 * 着色器；没有自己的两个配置，取父对象的。摘要列出被导入的那个导出并关联本状态对象的
 * 局部根签名子对象（运行时的摘要同样列出集合交出的导出）。 */
static D3D12DDI_EXISTING_COLLECTION_DESC_0054 add_existing;
static D3D12DDI_STATE_OBJECT_CONFIG_0054 add_child_config;
static D3D12DDI_HIT_GROUP_DESC_0054 add_child_hit_group;

static void
build_add_from_collection(struct rtp_build *b,
                          D3D12DDI_HSTATEOBJECT_0054 collection)
{
   unsigned next = 0;

   memset(b, 0, sizeof(*b));
   memset(&add_child_hit_group, 0, sizeof(add_child_hit_group));
   add_child_hit_group.HitGroupExport = L"HG3";
   add_child_hit_group.Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   add_child_hit_group.ClosestHitShaderImport = L"rtp_hg1_chit";

   memset(&add_existing, 0, sizeof(add_existing));
   add_existing.hExistingCollection = collection;
   add_existing.NumExports = 0;
   add_existing.pExports = NULL;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION,
                 &add_existing);

   b->local_rs.hLocalRootSignature = make_local_rs_handle();
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE,
                 &b->local_rs);

   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP,
                 &add_child_hit_group);

   add_child_config.Flags =
      D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG,
                 &add_child_config);

   /* 摘要只列被命中组导入的那个导出（集合的其余导出由 EXISTING_COLLECTION 补进导出
    * 表）。 */
   b->nodes[0].ExportNameUnmangled = L"rtp_hg1_chit";
   b->nodes[0].ExportNameMangled =
      L"?rtp_hg1_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z";
   b->nodes[0].NumAssociatedSubobjects = 1;
   b->node_assoc[0][0] = &b->subobjects[1];
   b->nodes[0].ppAssociatedSubobjects = b->node_assoc[0];
   b->nodes[0].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   b->summary.NumExportedFunctions = 1;
   b->summary.pSummaries = b->nodes;
   b->summary.OverallFlags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b->summary);

   b->args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   b->args.NumSubobjects = next;
   b->args.pSubobjects = b->subobjects;
   b->node_count = 1;
}

/* 追加部分二（组合：DXIL_LIBRARY + HIT_GROUP + 两个配置 + 两个根签名 +
 * STATE_OBJECT_CONFIG）：自己的库译出可调用、相交与最近命中三个导出，命中组 HG2 用后两
 * 个；两个配置与父对象同值。 */
static void
build_add_with_library(struct rtp_build *b)
{
   static const struct {
      const wchar_t *name;
      const wchar_t *mangled;
      int has_local;
   } nodes[3] = {
      { L"rtp_call", L"?rtp_call@@YAXURtpCallData@@@Z", 0 },
      { L"rtp_hg2_isec", L"?rtp_hg2_isec@@YAXXZ", 1 },
      { L"rtp_hg2_chit", L"?rtp_hg2_chit@@YAXURtpPayload@@URtpAttrib@@@Z", 1 },
   };
   unsigned next = 0;
   unsigned i;

   memset(b, 0, sizeof(*b));
   b->library.pDXILLibrary = (const UINT *)rtp_container;
   b->library.NumExports = 0;
   b->library.pExports = NULL;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY,
                 &b->library);

   b->global_rs.hGlobalRootSignature = make_global_rs_handle();
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE,
                 &b->global_rs);

   b->local_rs.hLocalRootSignature = make_local_rs_handle();
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE,
                 &b->local_rs);

   b->shader_config.MaxPayloadSizeInBytes = 36;
   b->shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b->shader_config);

   b->pipeline_config.MaxTraceRecursionDepth = 2;
   b->pipeline_config.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE;
   add_subobject(b, next++,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b->pipeline_config);

   memset(b->hit_groups, 0, sizeof(b->hit_groups));
   b->hit_groups[0].HitGroupExport = L"HG2";
   b->hit_groups[0].Type = D3D12DDI_HIT_GROUP_TYPE_PROCEDURAL_PRIMITIVE;
   b->hit_groups[0].IntersectionShaderImport = L"rtp_hg2_isec";
   b->hit_groups[0].ClosestHitShaderImport = L"rtp_hg2_chit";
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP,
                 &b->hit_groups[0]);

   add_child_config.Flags =
      D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG,
                 &add_child_config);

   for (i = 0; i < 3; i++) {
      b->nodes[i].ExportNameUnmangled = nodes[i].name;
      b->nodes[i].ExportNameMangled = nodes[i].mangled;
      b->nodes[i].NumAssociatedSubobjects = nodes[i].has_local ? 2u : 1u;
      b->node_assoc[i][0] = &b->subobjects[1];
      b->node_assoc[i][1] = &b->subobjects[2];
      b->nodes[i].ppAssociatedSubobjects = b->node_assoc[i];
      b->nodes[i].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   }
   b->summary.NumExportedFunctions = 3;
   b->summary.pSummaries = b->nodes;
   b->summary.OverallFlags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b->summary);

   b->args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   b->args.NumSubobjects = next;
   b->args.pSubobjects = b->subobjects;
   b->node_count = 3;
}

/* 追加部分三：只引用一份已编译的集合（导出按库链接进来，不重新翻译），没有自己的配置
 * 与摘要。 */
static D3D12DDI_STATE_OBJECT_CONFIG_0054 add_grand_config;

static void
build_add_from_compiled(struct rtp_build *b,
                        D3D12DDI_HSTATEOBJECT_0054 collection)
{
   unsigned next = 0;

   memset(b, 0, sizeof(*b));
   memset(&existing_collection, 0, sizeof(existing_collection));
   existing_collection.hExistingCollection = collection;
   existing_collection.NumExports = 0;
   existing_collection.pExports = NULL;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION,
                 &existing_collection);

   add_grand_config.Flags =
      D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS;
   add_subobject(b, next++, D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG,
                 &add_grand_config);

   b->args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   b->args.NumSubobjects = next;
   b->args.pSubobjects = b->subobjects;
   b->node_count = 0;
}

/* 用例 21：追加建成。父对象带 0x4（库 L_P 加最终管线 F_P，四份导出、三组）。追加部分
 * 一引用延迟编译的集合（并入本次翻译），追加部分二带自己的库与两个配置；两者都建成自己
 * 的库 L_C（链接 [L_P]）与只链接 L_C 的最终管线 F_C。核对：两段描述、组号、标识、栈
 * 大小、当前栈大小取父对象的值、父对象先销毁之后子对象仍然回答、孙对象链接
 * [L_C, 集合的库]。 */
static void
case_add_child(void)
{
   static struct rtp_build b_collection;
   static struct rtp_build b_compiled;
   static struct rtp_build b_child;
   static struct rtp_build b_grand;
   D3D12DDI_HSTATEOBJECT_0054 hParent = make_slot_state_object(0);
   D3D12DDI_HSTATEOBJECT_0054 hCollection = make_slot_state_object(1);
   D3D12DDI_HSTATEOBJECT_0054 hCompiled = make_slot_state_object(2);
   D3D12DDI_HSTATEOBJECT_0054 hChild = make_slot_state_object(3);
   D3D12DDI_HSTATEOBJECT_0054 hGrand = make_slot_state_object(4);
   D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 args;
   const struct d3d12_rt_state_object *parent;
   const struct d3d12_rt_state_object *child;
   const struct d3d12_rt_state_object *grand;
   const struct d3d12_rt_export *entry;
   const struct d3d12_rt_export *parent_entry;
   struct d3d12_rt_state_object_info info;
   void *parent_pipeline;
   void *parent_library;
   void *child_pipeline;
   void *child_library;
   void *compiled_library;
   unsigned base;
   unsigned qbase;

   create_root_signatures();
   create_local_root_signature(1);
   record_rt_tier(1, (unsigned)D3D12DDI_RAYTRACING_TIER_1_2);
   d3d12_fake_backend_reset();
   sink_reset();
   d3d12_fake_backend_set_rt_pipeline_stack_size(128);
   add_capture_begin();

   /* 父对象：组合 B 加 0x4，四份导出、三组（光线生成 0、未命中 1、HG0 2）。 */
   create_add_parent(hParent);
   parent = (const struct d3d12_rt_state_object *)hParent.pDrvPrivate;
   parent_pipeline = d3d12_rt_state_object_pipeline(parent);
   parent_library = d3d12_rt_state_object_library(parent);
   CHECK(parent_pipeline != NULL && parent_library != NULL);
   CHECK(add_create_count == 2);
   if (add_create_count == 2) {
      CHECK(add_creates[0].is_library && add_creates[0].group_count == 3);
      CHECK(!add_creates[1].is_library && add_creates[1].group_count == 0);
      CHECK(add_creates[1].library_count == 1);
      if (add_creates[1].library_count == 1)
         CHECK(add_creates[1].libraries[0] == parent_library);
   }
   /* 父对象设过 4096：子对象的当前栈大小取这个值。 */
   core_table.pfnSetPipelineStackSize(hParent, 4096);

   /* 一份延迟编译的集合（四个导出、不建库）。 */
   build_add_collection(&b_collection);
   sink_reset();
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_collection.args,
                                        hCollection,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   CHECK(!d3d12_rt_state_object_is_compiled(
      (const struct d3d12_rt_state_object *)hCollection.pDrvPrivate));

   /* 子对象：追加部分一。L_C 带追加部分自己的三组（HG3、集合里的未命中 rtp_miss1、
    * 集合的命中组 HG1）与集合并入翻译的三个阶段，链接 [L_P]；F_C 只链接 L_C。 */
   build_add_from_collection(&b_child, hCollection);
   args = make_add_args(&b_child, hParent);
   base = add_create_count;
   qbase = add_stack_query_count;
   sink_reset();
   CHECK(core_table.pfnCalcPrivateAddToStateObjectSize(make_device(), &args) ==
         d3d12_rt_state_object_private_size());
   CHECK(core_table.pfnAddToStateObject(make_device(), &args, hChild,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   child = (const struct d3d12_rt_state_object *)hChild.pDrvPrivate;
   CHECK(d3d12_rt_state_object_is_compiled(child));
   CHECK(sink_contains("created: parent "));
   CHECK(sink_contains("inherited exports 4, new exports 5"));
   CHECK(sink_contains("current stack 4096 bytes"));
   child_pipeline = d3d12_rt_state_object_pipeline(child);
   child_library = d3d12_rt_state_object_library(child);
   CHECK(child_pipeline != NULL && child_library != NULL);
   CHECK(add_create_count == base + 2);
   if (add_create_count == base + 2) {
      const struct add_pipeline_record *lib = &add_creates[base];
      const struct add_pipeline_record *fin = &add_creates[base + 1];

      CHECK(lib->is_library);
      CHECK(lib->stage_count == 3);
      CHECK(lib->group_count == 3);
      CHECK(lib->library_count == 1);
      if (lib->library_count == 1)
         CHECK(lib->libraries[0] == parent_library);
      CHECK(lib->max_recursion_depth == 2);
      CHECK(lib->create_flags == 0);
      CHECK(lib->max_payload_size == 36 && lib->max_hit_attribute_size == 8);
      CHECK(lib->pipeline == child_library);
      CHECK(!fin->is_library);
      CHECK(fin->stage_count == 0 && fin->group_count == 0);
      CHECK(fin->library_count == 1);
      if (fin->library_count == 1)
         CHECK(fin->libraries[0] == child_library);
      CHECK(fin->pipeline == child_pipeline);
   }

   /* 导出表：父对象的四份在前（组号挪到 L_C 的三组之后，标识照抄），追加部分的五份在
    * 后。 */
   CHECK(d3d12_rt_state_object_get_info(child, &info));
   CHECK(info.type == D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE);
   CHECK(info.export_count == 9);
   CHECK(info.default_stack_size == 4096); /* 父对象此刻的栈大小 4096 */
   parent_entry = d3d12_rt_state_object_export(parent, 0);
   CHECK(parent_entry != NULL && parent_entry->has_group);
   entry = d3d12_rt_state_object_export(child, 0);
   CHECK(entry != NULL && entry->has_group && entry->group == 3);
   if (entry != NULL) {
      CHECK(wcscmp(entry->name, L"rtp_raygen") == 0);
      /* 标识照抄父对象库里的第 0 组：两份 32 字节逐字节相同。 */
      CHECK(entry->identifier[0] == 0x20);
      if (parent_entry != NULL)
         CHECK(memcmp(entry->identifier, parent_entry->identifier,
                      D3D12_RT_IDENTIFIER_BYTES) == 0);
      CHECK(entry->stack_size[D3D12_RT_GROUP_SHADER_GENERAL] == 128);
   }
   parent_entry = d3d12_rt_state_object_export(parent, 3);
   CHECK(parent_entry != NULL && parent_entry->has_group);
   entry = d3d12_rt_state_object_export(child, 3);
   CHECK(entry != NULL && entry->has_group && entry->group == 5);
   if (entry != NULL && parent_entry != NULL) {
      CHECK(wcscmp(entry->name, L"HG0") == 0);
      CHECK(memcmp(entry->identifier, parent_entry->identifier,
                   D3D12_RT_IDENTIFIER_BYTES) == 0);
   }
   CHECK(d3d12_rt_state_object_find_export(child, L"HG3") == 5);
   entry = d3d12_rt_state_object_export(child, 5);
   CHECK(entry != NULL && entry->has_group && entry->group == 0);
   if (entry != NULL) {
      CHECK(entry->identifier[0] == 0x20);
      CHECK(entry->stack_size[D3D12_RT_GROUP_SHADER_CLOSEST_HIT] == 128);
   }
   /* 栈大小问了哪些组号：父对象那几份导出按 F_C 的组号量（L_C 自己的三组在前，父对象
    * 在 L_P 里的第 0 组光线生成因此按 3 号问、第 2 组 HG0 按 5 号问），追加部分自己的三
    * 组按 0、1、2 号问；一次也没有拿 L_C 问（库管线对组栈大小恒回 0），光线生成也没有按
    * 0 号问 [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:3780-3783]。 */
   CHECK(child_pipeline != NULL && child_library != NULL);
   CHECK(add_stack_query_seen(qbase, child_pipeline, 3,
                              D3D12_RT_GROUP_SHADER_GENERAL));
   CHECK(add_stack_query_seen(qbase, child_pipeline, 5,
                              D3D12_RT_GROUP_SHADER_CLOSEST_HIT));
   CHECK(add_stack_query_seen(qbase, child_pipeline, 1,
                              D3D12_RT_GROUP_SHADER_GENERAL));
   CHECK(add_stack_query_seen(qbase, child_pipeline, 0,
                              D3D12_RT_GROUP_SHADER_CLOSEST_HIT));
   CHECK(add_stack_query_seen(qbase, child_pipeline, 2,
                              D3D12_RT_GROUP_SHADER_CLOSEST_HIT));
   CHECK(!add_stack_query_on(qbase, child_library));
   CHECK(!add_stack_query_kind(qbase, 0, D3D12_RT_GROUP_SHADER_GENERAL));

   /* 按名字取标识与栈大小：父对象的名字在子对象里同样查得到。 */
   CHECK(core_table.pfnGetShaderIdentifier(hChild, L"HG0") != NULL);
   CHECK(core_table.pfnGetPipelineStackSize(hChild) == 4096);
   CHECK(core_table.pfnGetShaderStackSize(hChild, L"HG0::closesthit") == 128);

   /* 孙对象：追加部分二，自己的库与两个配置，从子对象再追加一次。 */
   build_add_with_library(&b_grand);
   args = make_add_args(&b_grand, hChild);
   base = add_create_count;
   sink_reset();
   CHECK(core_table.pfnAddToStateObject(make_device(), &args, hGrand,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   grand = (const struct d3d12_rt_state_object *)hGrand.pDrvPrivate;
   CHECK(add_create_count == base + 2);
   if (add_create_count == base + 2) {
      CHECK(add_creates[base].is_library);
      CHECK(add_creates[base].stage_count == 3);
      CHECK(add_creates[base].group_count == 2);
      CHECK(add_creates[base].library_count == 1);
      if (add_creates[base].library_count == 1)
         CHECK(add_creates[base].libraries[0] == child_library);
      CHECK(!add_creates[base + 1].is_library);
      CHECK(add_creates[base + 1].group_count == 0);
   }
   CHECK(d3d12_rt_state_object_get_info(grand, &info));
   CHECK(info.export_count == 13);
   /* 追加部分自己的两组在前（可调用 0、HG2 1），子对象的九份接在后面。 */
   CHECK(d3d12_rt_state_object_find_export(grand, L"rtp_call") == 9);
   entry = d3d12_rt_state_object_export(grand, 9);
   CHECK(entry != NULL && entry->has_group && entry->group == 0);
   CHECK(d3d12_rt_state_object_find_export(grand, L"HG3") == 5);
   entry = d3d12_rt_state_object_export(grand, 5);
   CHECK(entry != NULL && entry->has_group && entry->group == 2);
   /* 当前栈大小同样取父对象此刻的值。 */
   CHECK(core_table.pfnGetPipelineStackSize(hGrand) == 4096);

   /* 父对象先销毁：F_P 与 L_P 随即交回，子对象与孙对象的句柄不变、仍然回答。 */
   sink_reset();
   core_table.pfnDestroyStateObject(make_device(), hParent);
   CHECK(add_destroy_seen(parent_pipeline));
   CHECK(add_destroy_seen(parent_library));
   CHECK(d3d12_rt_state_object_pipeline(child) == child_pipeline);
   CHECK(d3d12_rt_state_object_library(child) == child_library);
   CHECK(core_table.pfnGetShaderIdentifier(hChild, L"rtp_raygen") != NULL);
   CHECK(core_table.pfnGetShaderStackSize(hChild, L"HG0::closesthit") == 128);
   CHECK(core_table.pfnGetPipelineStackSize(hChild) == 4096);
   CHECK(core_table.pfnGetShaderIdentifier(hGrand, L"HG0") != NULL);

   /* 孙对象的另一种追加：只引用一份已编译的集合，L 链接 [L_C, 集合的库]。 */
   build_add_compiled_collection(&b_compiled);
   sink_reset();
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_compiled.args,
                                        hCompiled,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   compiled_library = d3d12_rt_state_object_pipeline(
      (const struct d3d12_rt_state_object *)hCompiled.pDrvPrivate);
   CHECK(compiled_library != NULL);

   build_add_from_compiled(&b_grand, hCompiled);
   args = make_add_args(&b_grand, hChild);
   base = add_create_count;
   sink_reset();
   CHECK(core_table.pfnAddToStateObject(make_device(), &args, hGrand,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   CHECK(add_create_count == base + 2);
   if (add_create_count == base + 2) {
      const struct add_pipeline_record *lib = &add_creates[base];

      CHECK(lib->is_library);
      CHECK(lib->stage_count == 0 && lib->group_count == 0);
      CHECK(lib->library_count == 2);
      if (lib->library_count == 2) {
         CHECK(lib->libraries[0] == child_library);
         CHECK(lib->libraries[1] == compiled_library);
      }
   }
   /* 集合交出的两份导出接在子对象的九份之后：HG4 的组号是子对象那条库的组数（6）。 */
   CHECK(d3d12_rt_state_object_find_export(grand, L"HG4") == 10);
   entry = d3d12_rt_state_object_export(grand, 10);
   CHECK(entry != NULL && entry->has_group && entry->group == 6);
   if (entry != NULL)
      CHECK(entry->identifier[0] == 0x20);
   CHECK(d3d12_rt_state_object_find_export(grand, L"rtp_hg0_chit") == 2);

   core_table.pfnDestroyStateObject(make_device(), hGrand);
   core_table.pfnDestroyStateObject(make_device(), hChild);
   core_table.pfnDestroyStateObject(make_device(), hCompiled);
   core_table.pfnDestroyStateObject(make_device(), hCollection);
   add_capture_end();
   record_rt_tier(0, (unsigned)D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED);
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("addition: parent library linked into the child's library, identifiers and "
          "group numbers inherited, current stack size taken from the parent\n");
}

/* 用例 22：追加的第二步（F_C）建不成。追加部分的第一步已经建成 L_C：这一条要按倒序
 * 收回（先销毁 L_C，再放对象），Add 回 E_FAIL，子对象没有建成，父对象不受影响（它的库、
 * 最终管线与属性入口仍然回答）。注入点在自己的捕获包装上：假后端注入的失败对两次建立都
 * 生效，那样第一步（L_C）就失败了（第三步的用例 18 用同一手法把失败注入在
 * pfnCreateStateObject 的两步式建立上）。 */
static void
case_add_failure(void)
{
   static struct rtp_build b_child;
   D3D12DDI_HSTATEOBJECT_0054 hParent = make_slot_state_object(5);
   D3D12DDI_HSTATEOBJECT_0054 hChild = make_slot_state_object(6);
   D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 args;
   const struct d3d12_rt_state_object *parent;
   const struct d3d12_rt_state_object *child =
      (const struct d3d12_rt_state_object *)hChild.pDrvPrivate;
   struct d3d12_rt_state_object_info info;
   void *parent_pipeline;
   void *parent_library;
   void *failed_library;
   uint64_t parent_stack;
   unsigned base;

   create_root_signatures();
   create_local_root_signature(1);
   record_rt_tier(1, (unsigned)D3D12DDI_RAYTRACING_TIER_1_2);
   d3d12_fake_backend_reset();
   sink_reset();
   d3d12_fake_backend_set_rt_pipeline_stack_size(128);
   add_capture_begin();

   /* 父对象：组合 B 加 0x4（库 L_P 与最终管线 F_P 两条）。 */
   create_add_parent(hParent);
   parent = (const struct d3d12_rt_state_object *)hParent.pDrvPrivate;
   parent_pipeline = d3d12_rt_state_object_pipeline(parent);
   parent_library = d3d12_rt_state_object_library(parent);
   CHECK(add_create_count == 2);
   CHECK(parent_pipeline != NULL && parent_library != NULL);
   parent_stack = core_table.pfnGetPipelineStackSize(hParent);

   /* 追加部分：组合二（自带两个配置与一组命中，导出与父对象不重名）。 */
   build_add_with_library(&b_child);
   args = make_add_args(&b_child, hParent);
   base = add_create_count;
   /* 本次追加的第二次建立（F_C）失败，第一次（L_C）仍然建成。 */
   add_fail_create_at = (int)base + 1;
   sink_reset();
   CHECK(core_table.pfnCalcPrivateAddToStateObjectSize(make_device(), &args) ==
         d3d12_rt_state_object_private_size());
   CHECK(core_table.pfnAddToStateObject(make_device(), &args, hChild,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         E_FAIL);
   add_fail_create_at = -1;

   /* 两次建立都到了后端：第一次交回 L_C（链接 [L_P]），第二次失败、没交管线。 */
   CHECK(add_create_count == base + 2);
   failed_library =
      add_create_count == base + 2 ? add_creates[base].pipeline : NULL;
   if (add_create_count == base + 2) {
      CHECK(add_creates[base].is_library);
      CHECK(add_creates[base].group_count == 2);
      CHECK(add_creates[base].library_count == 1);
      if (add_creates[base].library_count == 1)
         CHECK(add_creates[base].libraries[0] == parent_library);
      CHECK(add_creates[base + 1].pipeline == NULL);
   }
   /* L_C 按倒序收回：这一份确实交回过后端，销毁一项按它的句柄找得到，且只销毁了它。 */
   CHECK(failed_library != NULL);
   CHECK(add_destroy_seen(failed_library));
   CHECK(add_destroy_count == 1);

   /* 拒绝行写明是哪一步失败与返回码；子对象没有建成。 */
   CHECK(sink_contains("could not create the ray tracing pipeline that links its "
                       "own addable library"));
   CHECK(sink_contains("return 0x80004005"));
   CHECK(sink_contains("rejected input: parent "));
   CHECK(!d3d12_rt_state_object_is_compiled(child));
   CHECK(d3d12_rt_state_object_pipeline(child) == NULL);
   CHECK(d3d12_rt_state_object_library(child) == NULL);
   CHECK(!d3d12_rt_state_object_get_info(child, &info));

   /* 父对象不受影响：两条后端句柄一条也没被销毁，属性入口仍然回答。 */
   CHECK(!add_destroy_seen(parent_pipeline));
   CHECK(!add_destroy_seen(parent_library));
   CHECK(d3d12_rt_state_object_is_compiled(parent));
   CHECK(d3d12_rt_state_object_pipeline(parent) == parent_pipeline);
   CHECK(d3d12_rt_state_object_library(parent) == parent_library);
   CHECK(core_table.pfnGetShaderIdentifier(hParent, L"HG0") != NULL);
   CHECK(core_table.pfnGetPipelineStackSize(hParent) == parent_stack);
   CHECK(core_table.pfnGetShaderStackSize(hParent, L"HG0::closesthit") == 128);

   core_table.pfnDestroyStateObject(make_device(), hParent);
   CHECK(add_destroy_seen(parent_pipeline));
   CHECK(add_destroy_seen(parent_library));
   add_capture_end();
   record_rt_tier(0, (unsigned)D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED);
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("addition failure: the second pipeline fails, the library is released, "
          "E_FAIL with the parent answering as before\n");
}

/* ---- 状态对象改名导出、已编译集合与延迟编译用例 ---------------------------- */

/* 用例：DXIL 库改名导出（ExportToRename）与光追管线命中组引用已编译集合里的
 * 着色器（对应 test_raytracing 与 test_raytracing_embedded_subobjects）。 */
static void
case_export_rename_and_compiled_hit_group(void)
{
   static struct rtp_build b_col;
   static struct rtp_build b_pso;
   static D3D12DDI_EXPORT_DESC_0054 col_exports[2];
   static D3D12DDI_EXPORT_DESC_0054 pso_exports[1];
   static D3D12DDI_STATE_OBJECT_CONFIG_0054 col_cfg;
   static D3D12DDI_EXISTING_COLLECTION_DESC_0054 existing_col;
   D3D12DDI_HSTATEOBJECT_0054 hCol = make_slot_state_object(2);
   D3D12DDI_HSTATEOBJECT_0054 hPso = make_slot_state_object(3);
   const struct d3d12_rt_state_object *col;
   const struct d3d12_rt_state_object *pso;
   void *col_hit;
   void *pso_hit;
   void *pso_hit2;

   create_root_signatures();
   create_local_root_signature(1);
   d3d12_fake_backend_reset();
   sink_reset();
   d3d12_fake_backend_set_rt_pipeline_stack_size(128);

   /* 集合：ALLOW_EXTERNAL_DEPENDENCIES_ON_LOCAL_DEFINITIONS，把 rtp_hg1_chit 与
    * rtp_hg1_ahit 改名导出为 XRayClosest / XRayAny（摘要里只写改名后的名字），建
    * 命中组 XRayHitTri。 */
   memset(&b_col, 0, sizeof(b_col));
   memset(col_exports, 0, sizeof(col_exports));
   col_exports[0].Name = L"XRayClosest";
   col_exports[0].ExportToRename = L"rtp_hg1_chit";
   col_exports[1].Name = L"XRayAny";
   col_exports[1].ExportToRename = L"rtp_hg1_ahit";
   b_col.library.pDXILLibrary = (const UINT *)rtp_container;
   b_col.library.NumExports = 2;
   b_col.library.pExports = col_exports;
   add_subobject(&b_col, 0, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY,
                 &b_col.library);
   b_col.global_rs.hGlobalRootSignature = make_global_rs_handle();
   add_subobject(&b_col, 1, D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE,
                 &b_col.global_rs);
   b_col.local_rs.hLocalRootSignature = make_local_rs_handle();
   add_subobject(&b_col, 2, D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE,
                 &b_col.local_rs);
   b_col.shader_config.MaxPayloadSizeInBytes = 36;
   b_col.shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(&b_col, 3,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b_col.shader_config);
   b_col.pipeline_config.MaxTraceRecursionDepth = 2;
   add_subobject(&b_col, 4,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b_col.pipeline_config);
   col_cfg.Flags =
      D3D12DDI_STATE_OBJECT_FLAG_ALLOW_EXTERNAL_DEPENDENCIES_ON_LOCAL_DEFINITIONS;
   add_subobject(&b_col, 5, D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG,
                 &col_cfg);
   b_col.hit_groups[0].HitGroupExport = L"XRayHitTri";
   b_col.hit_groups[0].Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   b_col.hit_groups[0].ClosestHitShaderImport = L"XRayClosest";
   b_col.hit_groups[0].AnyHitShaderImport = L"XRayAny";
   add_subobject(&b_col, 6, D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP,
                 &b_col.hit_groups[0]);
   b_col.node_assoc[0][0] = &b_col.subobjects[1];
   b_col.node_assoc[0][1] = &b_col.subobjects[2];
   b_col.node_assoc[1][0] = &b_col.subobjects[1];
   b_col.node_assoc[1][1] = &b_col.subobjects[2];
   b_col.nodes[0].ExportNameUnmangled = L"XRayClosest";
   b_col.nodes[0].ExportNameMangled = L"?XRayClosest@@YAXXZ";
   b_col.nodes[0].NumAssociatedSubobjects = 2;
   b_col.nodes[0].ppAssociatedSubobjects = b_col.node_assoc[0];
   b_col.nodes[1].ExportNameUnmangled = L"XRayAny";
   b_col.nodes[1].ExportNameMangled = L"?XRayAny@@YAXXZ";
   b_col.nodes[1].NumAssociatedSubobjects = 2;
   b_col.nodes[1].ppAssociatedSubobjects = b_col.node_assoc[1];
   b_col.summary.NumExportedFunctions = 2;
   b_col.summary.pSummaries = b_col.nodes;
   add_subobject(&b_col, 7,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b_col.summary);
   b_col.args.Type = D3D12DDI_STATE_OBJECT_TYPE_COLLECTION;
   b_col.args.NumSubobjects = 8;
   b_col.args.pSubobjects = b_col.subobjects;

   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &b_col.args) ==
         d3d12_rt_state_object_private_size());
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_col.args, hCol,
                                         (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   col = (const struct d3d12_rt_state_object *)hCol.pDrvPrivate;
   CHECK(d3d12_rt_state_object_is_compiled(col));
   col_hit = core_table.pfnGetShaderIdentifier(hCol, L"XRayHitTri");
   CHECK(col_hit != NULL);

   /* 光追管线：链接已编译集合，自己改名导出 XRayGen <- rtp_raygen，并定义新命中组
    * XRayHit2 引用集合里的 XRayClosest。 */
   memset(&b_pso, 0, sizeof(b_pso));
   memset(pso_exports, 0, sizeof(pso_exports));
   pso_exports[0].Name = L"XRayGen";
   pso_exports[0].ExportToRename = L"rtp_raygen";
   b_pso.library.pDXILLibrary = (const UINT *)rtp_container;
   b_pso.library.NumExports = 1;
   b_pso.library.pExports = pso_exports;
   add_subobject(&b_pso, 0, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY,
                 &b_pso.library);
   b_pso.global_rs.hGlobalRootSignature = make_global_rs_handle();
   add_subobject(&b_pso, 1, D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE,
                 &b_pso.global_rs);
   b_pso.local_rs.hLocalRootSignature = make_local_rs_handle();
   add_subobject(&b_pso, 2, D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE,
                 &b_pso.local_rs);
   b_pso.shader_config.MaxPayloadSizeInBytes = 36;
   b_pso.shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(&b_pso, 3,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b_pso.shader_config);
   b_pso.pipeline_config.MaxTraceRecursionDepth = 2;
   add_subobject(&b_pso, 4,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b_pso.pipeline_config);
   memset(&existing_col, 0, sizeof(existing_col));
   existing_col.hExistingCollection = hCol;
   add_subobject(&b_pso, 5, D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION,
                 &existing_col);
   b_pso.hit_groups[0].HitGroupExport = L"XRayHit2";
   b_pso.hit_groups[0].Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   b_pso.hit_groups[0].ClosestHitShaderImport = L"XRayClosest";
   add_subobject(&b_pso, 6, D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP,
                 &b_pso.hit_groups[0]);
   b_pso.node_assoc[0][0] = &b_pso.subobjects[1];
   b_pso.nodes[0].ExportNameUnmangled = L"XRayGen";
   b_pso.nodes[0].ExportNameMangled = L"?XRayGen@@YAXXZ";
   b_pso.nodes[0].NumAssociatedSubobjects = 1;
   b_pso.nodes[0].ppAssociatedSubobjects = b_pso.node_assoc[0];
   b_pso.node_assoc[1][0] = &b_pso.subobjects[1];
   b_pso.node_assoc[1][1] = &b_pso.subobjects[2];
   b_pso.nodes[1].ExportNameUnmangled = L"XRayClosest";
   b_pso.nodes[1].ExportNameMangled = L"?XRayClosest@@YAXXZ";
   b_pso.nodes[1].NumAssociatedSubobjects = 2;
   b_pso.nodes[1].ppAssociatedSubobjects = b_pso.node_assoc[1];
   b_pso.nodes[2].ExportNameUnmangled = L"XRayAny";
   b_pso.nodes[2].ExportNameMangled = L"?XRayAny@@YAXXZ";
   b_pso.nodes[2].NumAssociatedSubobjects = 2;
   b_pso.nodes[2].ppAssociatedSubobjects = b_pso.node_assoc[1];
   b_pso.summary.NumExportedFunctions = 3;
   b_pso.summary.pSummaries = b_pso.nodes;
   add_subobject(&b_pso, 7,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b_pso.summary);
   b_pso.args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   b_pso.args.NumSubobjects = 8;
   b_pso.args.pSubobjects = b_pso.subobjects;

   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &b_pso.args) ==
         d3d12_rt_state_object_private_size());
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_pso.args, hPso,
                                         (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   pso = (const struct d3d12_rt_state_object *)hPso.pDrvPrivate;
   pso_hit = core_table.pfnGetShaderIdentifier(hPso, L"XRayHitTri");
   pso_hit2 = core_table.pfnGetShaderIdentifier(hPso, L"XRayHit2");
   CHECK(pso_hit != NULL && pso_hit2 != NULL);
   CHECK(core_table.pfnGetShaderIdentifier(hPso, L"XRayGen") != NULL);
   if (col_hit != NULL && pso_hit != NULL) {
      CHECK(pso_hit == col_hit);
      CHECK(memcmp(col_hit, pso_hit, D3D12_RT_IDENTIFIER_BYTES) == 0);
   }

   if (d3d12_rt_state_object_pipeline(pso) != NULL)
      core_table.pfnDestroyStateObject(make_device(), hPso);
   if (d3d12_rt_state_object_is_compiled(col))
      core_table.pfnDestroyStateObject(make_device(), hCol);
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("export rename & compiled collection hit group: ok\n");
}

/* 用例：带局部静态采样器的已编译集合链接进光追管线（双集合移位自动并入）。 */
static void
case_local_rs_static_sampler_collection(void)
{
   static struct rtp_build b_col0, b_col1, b_pso;
   static D3D12DDI_EXPORT_DESC_0054 exp0[1], exp1[1], exp_pso[1];
   static D3D12DDI_EXISTING_COLLECTION_DESC_0054 ex0, ex1;
   D3D12DDI_HSTATEOBJECT_0054 hCol0 = make_slot_state_object(2);
   D3D12DDI_HSTATEOBJECT_0054 hCol1 = make_slot_state_object(3);
   D3D12DDI_HSTATEOBJECT_0054 hPso = make_slot_state_object(4);
   const struct d3d12_rt_state_object *col0;
   const struct d3d12_rt_state_object *col1;
   const struct d3d12_rt_state_object *pso;

   create_root_signatures();
   create_local_root_signature_sampler(make_local_rs_handle(), 0, 0, 1,
                                       rs_local_mem.bytes, RTP_RS_BYTES);
   create_local_root_signature_sampler(make_local2_rs_handle(), 0, 1, 0,
                                       rs_local2_mem.bytes, RTP_RS_BYTES);
   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_writable_mapping(1);
   sink_reset();
   d3d12_fake_backend_set_rt_pipeline_stack_size(128);

   /* 集合 0：local_rs（静态采样器 s0），导出 HG_S0。 */
   memset(&b_col0, 0, sizeof(b_col0));
   memset(exp0, 0, sizeof(exp0));
   exp0[0].Name = L"rtp_hg1_chit";
   b_col0.library.pDXILLibrary = (const UINT *)rtp_container;
   b_col0.library.NumExports = 1;
   b_col0.library.pExports = exp0;
   add_subobject(&b_col0, 0, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY,
                 &b_col0.library);
   b_col0.global_rs.hGlobalRootSignature = make_global_rs_handle();
   add_subobject(&b_col0, 1, D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE,
                 &b_col0.global_rs);
   b_col0.local_rs.hLocalRootSignature = make_local_rs_handle();
   add_subobject(&b_col0, 2, D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE,
                 &b_col0.local_rs);
   b_col0.shader_config.MaxPayloadSizeInBytes = 36;
   b_col0.shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(&b_col0, 3,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b_col0.shader_config);
   b_col0.pipeline_config.MaxTraceRecursionDepth = 2;
   add_subobject(&b_col0, 4,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b_col0.pipeline_config);
   b_col0.hit_groups[0].HitGroupExport = L"HG_S0";
   b_col0.hit_groups[0].Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   b_col0.hit_groups[0].ClosestHitShaderImport = L"rtp_hg1_chit";
   add_subobject(&b_col0, 5, D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP,
                 &b_col0.hit_groups[0]);
   b_col0.node_assoc[0][0] = &b_col0.subobjects[1];
   b_col0.node_assoc[0][1] = &b_col0.subobjects[2];
   b_col0.nodes[0].ExportNameUnmangled = L"rtp_hg1_chit";
   b_col0.nodes[0].ExportNameMangled =
      L"?rtp_hg1_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z";
   b_col0.nodes[0].NumAssociatedSubobjects = 2;
   b_col0.nodes[0].ppAssociatedSubobjects = b_col0.node_assoc[0];
   b_col0.summary.NumExportedFunctions = 1;
   b_col0.summary.pSummaries = b_col0.nodes;
   add_subobject(&b_col0, 6,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b_col0.summary);
   b_col0.args.Type = D3D12DDI_STATE_OBJECT_TYPE_COLLECTION;
   b_col0.args.NumSubobjects = 7;
   b_col0.args.pSubobjects = b_col0.subobjects;
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_col0.args, hCol0,
                                         (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   col0 = (const struct d3d12_rt_state_object *)hCol0.pDrvPrivate;
   CHECK(d3d12_rt_state_object_is_compiled(col0));

   /* 集合 1：local_rs2（静态采样器 s1），改名导出 chit1 与 HG_S1。 */
   memset(&b_col1, 0, sizeof(b_col1));
   memset(exp1, 0, sizeof(exp1));
   exp1[0].Name = L"chit1";
   exp1[0].ExportToRename = L"rtp_hg1_chit";
   b_col1.library.pDXILLibrary = (const UINT *)rtp_container;
   b_col1.library.NumExports = 1;
   b_col1.library.pExports = exp1;
   add_subobject(&b_col1, 0, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY,
                 &b_col1.library);
   b_col1.global_rs.hGlobalRootSignature = make_global_rs_handle();
   add_subobject(&b_col1, 1, D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE,
                 &b_col1.global_rs);
   b_col1.local_rs.hLocalRootSignature = make_local2_rs_handle();
   add_subobject(&b_col1, 2, D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE,
                 &b_col1.local_rs);
   b_col1.shader_config.MaxPayloadSizeInBytes = 36;
   b_col1.shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(&b_col1, 3,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b_col1.shader_config);
   b_col1.pipeline_config.MaxTraceRecursionDepth = 2;
   add_subobject(&b_col1, 4,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b_col1.pipeline_config);
   b_col1.hit_groups[0].HitGroupExport = L"HG_S1";
   b_col1.hit_groups[0].Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   b_col1.hit_groups[0].ClosestHitShaderImport = L"chit1";
   add_subobject(&b_col1, 5, D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP,
                 &b_col1.hit_groups[0]);
   b_col1.node_assoc[0][0] = &b_col1.subobjects[1];
   b_col1.node_assoc[0][1] = &b_col1.subobjects[2];
   b_col1.nodes[0].ExportNameUnmangled = L"chit1";
   b_col1.nodes[0].ExportNameMangled = L"?chit1@@YAXXZ";
   b_col1.nodes[0].NumAssociatedSubobjects = 2;
   b_col1.nodes[0].ppAssociatedSubobjects = b_col1.node_assoc[0];
   b_col1.summary.NumExportedFunctions = 1;
   b_col1.summary.pSummaries = b_col1.nodes;
   add_subobject(&b_col1, 6,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b_col1.summary);
   b_col1.args.Type = D3D12DDI_STATE_OBJECT_TYPE_COLLECTION;
   b_col1.args.NumSubobjects = 7;
   b_col1.args.pSubobjects = b_col1.subobjects;
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_col1.args, hCol1,
                                         (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   col1 = (const struct d3d12_rt_state_object *)hCol1.pDrvPrivate;
   CHECK(d3d12_rt_state_object_is_compiled(col1));

   /* 光追管线：同时引用两个带局部静态采样器的已编译集合。 */
   memset(&b_pso, 0, sizeof(b_pso));
   memset(exp_pso, 0, sizeof(exp_pso));
   exp_pso[0].Name = L"rtp_raygen";
   b_pso.library.pDXILLibrary = (const UINT *)rtp_container;
   b_pso.library.NumExports = 1;
   b_pso.library.pExports = exp_pso;
   add_subobject(&b_pso, 0, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY,
                 &b_pso.library);
   b_pso.global_rs.hGlobalRootSignature = make_global_rs_handle();
   add_subobject(&b_pso, 1, D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE,
                 &b_pso.global_rs);
   b_pso.shader_config.MaxPayloadSizeInBytes = 36;
   b_pso.shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(&b_pso, 2,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b_pso.shader_config);
   b_pso.pipeline_config.MaxTraceRecursionDepth = 2;
   add_subobject(&b_pso, 3,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b_pso.pipeline_config);
   memset(&ex0, 0, sizeof(ex0));
   ex0.hExistingCollection = hCol0;
   add_subobject(&b_pso, 4, D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION,
                 &ex0);
   memset(&ex1, 0, sizeof(ex1));
   ex1.hExistingCollection = hCol1;
   add_subobject(&b_pso, 5, D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION,
                 &ex1);
   b_pso.node_assoc[0][0] = &b_pso.subobjects[1];
   b_pso.nodes[0].ExportNameUnmangled = L"rtp_raygen";
   b_pso.nodes[0].ExportNameMangled = L"?rtp_raygen@@YAXXZ";
   b_pso.nodes[0].NumAssociatedSubobjects = 1;
   b_pso.nodes[0].ppAssociatedSubobjects = b_pso.node_assoc[0];
   b_pso.summary.NumExportedFunctions = 1;
   b_pso.summary.pSummaries = b_pso.nodes;
   add_subobject(&b_pso, 6,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b_pso.summary);
   b_pso.args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   b_pso.args.NumSubobjects = 7;
   b_pso.args.pSubobjects = b_pso.subobjects;

   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &b_pso.args) ==
         d3d12_rt_state_object_private_size());
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_pso.args, hPso,
                                         (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   pso = (const struct d3d12_rt_state_object *)hPso.pDrvPrivate;
   CHECK(d3d12_rt_state_object_static_sampler_set(pso) != NULL);
   CHECK(core_table.pfnGetShaderIdentifier(hPso, L"HG_S0") != NULL);
   CHECK(core_table.pfnGetShaderIdentifier(hPso, L"HG_S1") != NULL);

   if (d3d12_rt_state_object_pipeline(pso) != NULL)
      core_table.pfnDestroyStateObject(make_device(), hPso);
   if (d3d12_rt_state_object_is_compiled(col1))
      core_table.pfnDestroyStateObject(make_device(), hCol1);
   if (d3d12_rt_state_object_is_compiled(col0))
      core_table.pfnDestroyStateObject(make_device(), hCol0);
   d3d12_root_signature_destroy(make_device(), make_local2_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("local rs static sampler collection: ok\n");
}

/* 用例：一份已编译集合自带局部静态采样器，引用它的光追管线按块起点是链接还是并入。
 * 集合建库时它自己那套第 3 套是"全局两项 + 它那份局部根签名一项"，它那份局部根签名
 * 的块起点因此是 2。两例：
 * - 管线自己没有局部根签名：块起点仍是 2，集合按库链接，它的着色器不重译；
 * - 管线自己先带一份带采样器的局部根签名：集合的块起点挪到 3，集合改为并入本次翻译、
 *   按最终管线的那套第 3 套重译（这份集合建库时那一套与最终管线对不上）。
 * 两例都建成，第 3 套的项数与次序逐项核对。 */
static void
case_collection_static_sampler_sets(void)
{
   static struct rtp_build b_col, b_pso;
   D3D12DDI_HSTATEOBJECT_0054 hCol = make_slot_state_object(1);
   D3D12DDI_HSTATEOBJECT_0054 hLinked = make_slot_state_object(2);
   D3D12DDI_HSTATEOBJECT_0054 hShifted = make_slot_state_object(3);
   D3D12DDI_STATIC_SAMPLER_0100 expected[4];
   uint8_t encoded[D3D12_BIND_HW_DESCRIPTOR_BYTES];
   const struct d3d12_rt_state_object *col, *linked, *shifted;
   const struct d3d12_fake_backend_bind_call *bind;
   const struct d3d12_fake_backend_rt_pipeline_call *rec;
   const void *ident_linked, *ident_col;
   const unsigned char *mapped;
   unsigned i;

   create_global_root_signature_with_samplers();
   /* 集合那份局部根签名：空间 1 寄存器 0，点采样。管线自己那份：空间 0 寄存器 3。 */
   create_local_root_signature_sampler(make_local_rs_handle(), 1, 0, 0,
                                       rs_local_mem.bytes,
                                       sizeof(rs_local_mem.bytes));
   create_local_root_signature_sampler(make_local2_rs_handle(), 0, 3, 0,
                                       rs_local2_mem.bytes,
                                       sizeof(rs_local2_mem.bytes));
   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_writable_mapping(1);
   sink_reset();
   d3d12_fake_backend_set_rt_pipeline_stack_size(200);

   /* 集合：全局两个静态采样器（s0 线性、s5 点采样），它那份局部根签名一个。 */
   build_collection(&b_col, make_global_rs_handle(), make_local_rs_handle(), 0,
                    D3D12DDI_EXPORT_SUMMARY_FLAG_NONE);
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_col.args, hCol,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   col = (const struct d3d12_rt_state_object *)hCol.pDrvPrivate;
   CHECK(d3d12_rt_state_object_is_compiled(col));
   CHECK(d3d12_rt_state_object_static_sampler_set(col) != NULL);
   CHECK(d3d12_fake_backend_bind_call_count() == 1);
   bind = d3d12_fake_backend_bind_call(0);
   CHECK(bind != NULL && bind->desc_count == 3);

   /* 第一例：管线没有自己的局部根签名，集合的块起点与它建库时相同，按库链接。 */
   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_writable_mapping(1);
   sink_reset();
   build_collection_pipeline(&b_pso, 1, make_global_rs_handle(), hCol,
                             &b_col.subobjects[2]);
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_pso.args, hLinked,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   linked = (const struct d3d12_rt_state_object *)hLinked.pDrvPrivate;
   CHECK(d3d12_rt_state_object_static_sampler_set(linked) != NULL);
   CHECK(sink_contains("linked libraries 1, merged collections 0"));
   CHECK(!sink_contains("is merged and retranslated"));
   rec = d3d12_fake_backend_rt_pipeline_call(0);
   CHECK(rec != NULL && !rec->is_library);
   if (rec != NULL) {
      /* 管线自己的两个导出各一段阶段；集合按库链接，阶段不再多。 */
      CHECK(rec->library_count == 1);
      CHECK(rec->stage_count == 2);
   }
   /* 第 3 套三项：全局两项在前，集合那份局部根签名的采样器在第 2 号。 */
   CHECK(d3d12_fake_backend_bind_call_count() == 1);
   bind = d3d12_fake_backend_bind_call(0);
   CHECK(bind != NULL && bind->desc_count == 3);
   if (bind != NULL && bind->cpu_address != NULL && bind->desc_count == 3) {
      CHECK(bind->set_index == D3D12_BIND_SET_STATIC_SAMPLERS);
      CHECK(d3d12_rt_state_object_static_sampler_set(linked) == bind->handle);
      sampler_desc(&expected[0], 0, 0, 1);
      sampler_desc(&expected[1], 0, 5, 0);
      sampler_desc(&expected[2], 1, 0, 0);
      mapped = (const unsigned char *)bind->cpu_address;
      for (i = 0; i < 3; i++) {
         CHECK(d3d12_static_sampler_encode(d3d12_fake_rt_test_device(),
                                           &expected[i], encoded));
         CHECK(memcmp(mapped + (size_t)i * D3D12_BIND_HW_DESCRIPTOR_BYTES,
                      encoded, sizeof(encoded)) == 0);
      }
   }
   /* 标识沿用集合里的那一份：它的着色器没有重译。 */
   ident_linked = core_table.pfnGetShaderIdentifier(hLinked, L"HG0");
   ident_col = core_table.pfnGetShaderIdentifier(hCol, L"HG0");
   CHECK(ident_linked != NULL && ident_col != NULL);
   if (ident_linked != NULL && ident_col != NULL)
      CHECK(memcmp(ident_linked, ident_col, D3D12_RT_IDENTIFIER_BYTES) == 0);

   /* 第二例：管线自己带一份带采样器的局部根签名，集合的块起点从 2 挪到 3，并入重译。 */
   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_writable_mapping(1);
   sink_reset();
   build_collection_pipeline(&b_pso, 1, make_global_rs_handle(), hCol,
                             &b_col.subobjects[2]);
   b_pso.local_rs.hLocalRootSignature = make_local2_rs_handle();
   add_subobject(&b_pso, b_pso.args.NumSubobjects,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE,
                 &b_pso.local_rs);
   b_pso.args.NumSubobjects++;
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_pso.args, hShifted,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   shifted = (const struct d3d12_rt_state_object *)hShifted.pDrvPrivate;
   CHECK(d3d12_rt_state_object_static_sampler_set(shifted) != NULL);
   CHECK(sink_contains("linked libraries 0, merged collections 1"));
   /* 并入重译的那一行：集合子对象 4、它的局部根签名子对象 2（空间 1 寄存器 0）、块起点
    * 从建库时的 2 挪到 3。 */
   CHECK(sink_contains("existing collection subobject 4 is merged and retranslated"));
   CHECK(sink_contains("local root signature subobject 2 (space 1, register 0) carries "
                       "static samplers and sits at set 3 index 3 here, not at 2"));
   rec = d3d12_fake_backend_rt_pipeline_call(0);
   CHECK(rec != NULL && !rec->is_library);
   if (rec != NULL) {
      /* 集合整份并入：一条库也不链接，集合那条最近命中重译成一段阶段。 */
      CHECK(rec->library_count == 0);
      CHECK(rec->stage_count == 3);
   }
   /* 第 3 套四项：全局两项、管线自己那份的采样器（空间 0 寄存器 3）、集合那份在第 3 号。 */
   CHECK(d3d12_fake_backend_bind_call_count() == 1);
   bind = d3d12_fake_backend_bind_call(0);
   CHECK(bind != NULL && bind->desc_count == 4);
   if (bind != NULL && bind->cpu_address != NULL && bind->desc_count == 4) {
      CHECK(bind->set_index == D3D12_BIND_SET_STATIC_SAMPLERS);
      CHECK(d3d12_rt_state_object_static_sampler_set(shifted) == bind->handle);
      sampler_desc(&expected[0], 0, 0, 1);
      sampler_desc(&expected[1], 0, 5, 0);
      sampler_desc(&expected[2], 0, 3, 0);
      sampler_desc(&expected[3], 1, 0, 0);
      mapped = (const unsigned char *)bind->cpu_address;
      for (i = 0; i < 4; i++) {
         CHECK(d3d12_static_sampler_encode(d3d12_fake_rt_test_device(),
                                           &expected[i], encoded));
         CHECK(memcmp(mapped + (size_t)i * D3D12_BIND_HW_DESCRIPTOR_BYTES,
                      encoded, sizeof(encoded)) == 0);
      }
   }
   CHECK(core_table.pfnGetShaderIdentifier(hShifted, L"HG0") != NULL);

   core_table.pfnDestroyStateObject(make_device(), hShifted);
   core_table.pfnDestroyStateObject(make_device(), hLinked);
   core_table.pfnDestroyStateObject(make_device(), hCol);
   d3d12_root_signature_destroy(make_device(), make_local2_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("collection static sampler sets: linked at base 2, merged and "
          "retranslated at base 3\n");
}

/* 用例：无全局根签名而仅有局部根签名（光追管线与集合均按空全局根签名建）。 */
static void
case_no_global_rs(void)
{
   static struct rtp_build b;
   static D3D12DDI_EXPORT_DESC_0054 exps[1];
   D3D12DDI_HSTATEOBJECT_0054 hSo = make_slot_state_object(2);
   unsigned type_idx;

   create_local_root_signature(1);
   for (type_idx = 0; type_idx < 2; type_idx++) {
      const D3D12DDI_STATE_OBJECT_TYPE type =
         type_idx == 0 ? D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE
                       : D3D12DDI_STATE_OBJECT_TYPE_COLLECTION;

      d3d12_fake_backend_reset();
      sink_reset();
      d3d12_fake_backend_set_rt_pipeline_stack_size(128);
      memset(&b, 0, sizeof(b));
      memset(exps, 0, sizeof(exps));
      exps[0].Name = L"rtp_hg1_chit";
      b.library.pDXILLibrary = (const UINT *)rtp_container;
      b.library.NumExports = 1;
      b.library.pExports = exps;
      add_subobject(&b, 0, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY,
                    &b.library);
      b.local_rs.hLocalRootSignature = make_local_rs_handle();
      add_subobject(&b, 1, D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE,
                    &b.local_rs);
      b.shader_config.MaxPayloadSizeInBytes = 36;
      b.shader_config.MaxAttributeSizeInBytes = 8;
      add_subobject(&b, 2,
                    D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                    &b.shader_config);
      b.pipeline_config.MaxTraceRecursionDepth = 2;
      add_subobject(&b, 3,
                    D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                    &b.pipeline_config);
      b.hit_groups[0].HitGroupExport = L"HG_NoGlobal";
      b.hit_groups[0].Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
      b.hit_groups[0].ClosestHitShaderImport = L"rtp_hg1_chit";
      add_subobject(&b, 4, D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP,
                    &b.hit_groups[0]);
      b.node_assoc[0][0] = &b.subobjects[1];
      b.nodes[0].ExportNameUnmangled = L"rtp_hg1_chit";
      b.nodes[0].ExportNameMangled =
         L"?rtp_hg1_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z";
      b.nodes[0].NumAssociatedSubobjects = 1;
      b.nodes[0].ppAssociatedSubobjects = b.node_assoc[0];
      b.summary.NumExportedFunctions = 1;
      b.summary.pSummaries = b.nodes;
      add_subobject(&b, 5, D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                    &b.summary);
      b.args.Type = type;
      b.args.NumSubobjects = 6;
      b.args.pSubobjects = b.subobjects;

      CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &b.args) ==
            d3d12_rt_state_object_private_size());
      CHECK(core_table.pfnCreateStateObject(
               make_device(), &b.args, hSo,
               (D3D12DDI_HRTSTATEOBJECT_0054){0}) == S_OK);
      CHECK(core_table.pfnGetShaderIdentifier(hSo, L"HG_NoGlobal") != NULL);
      if (d3d12_rt_state_object_pipeline(
             (const struct d3d12_rt_state_object *)hSo.pDrvPrivate) != NULL)
         core_table.pfnDestroyStateObject(make_device(), hSo);
   }
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   printf("no global root signature: ok\n");
}

/* 用例：部分已解析延迟集合与命中组仅一端挂局部根签名。 */
static void
case_deferred_compilation(void)
{
   static struct rtp_build b_col, b_pso;
   static D3D12DDI_EXPORT_DESC_0054 col_exps[2];
   static D3D12DDI_STATE_OBJECT_CONFIG_0054 col_cfg;
   static D3D12DDI_EXISTING_COLLECTION_DESC_0054 ex_col;
   D3D12DDI_HSTATEOBJECT_0054 hCol = make_slot_state_object(2);
   D3D12DDI_HSTATEOBJECT_0054 hPso = make_slot_state_object(3);
   void *entry3_col;
   void *entry3_pso;

   create_local_root_signature(1);
   d3d12_fake_backend_reset();
   sink_reset();
   d3d12_fake_backend_set_rt_pipeline_stack_size(128);

   /* Block 1：带 ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS 与两份配置，
    * rtp_miss0 未解析、rtp_miss1 已解析（无全局根签名）。集合应编出 rtp_miss1 的标识，
    * rtp_miss0 留空；链接进光追管线后两者都有效。 */
   memset(&b_col, 0, sizeof(b_col));
   memset(col_exps, 0, sizeof(col_exps));
   col_exps[0].Name = L"rtp_miss0";
   col_exps[1].Name = L"rtp_miss1";
   b_col.library.pDXILLibrary = (const UINT *)rtp_container;
   b_col.library.NumExports = 2;
   b_col.library.pExports = col_exps;
   add_subobject(&b_col, 0, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY,
                 &b_col.library);
   b_col.local_rs.hLocalRootSignature = make_local_rs_handle();
   add_subobject(&b_col, 1, D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE,
                 &b_col.local_rs);
   b_col.shader_config.MaxPayloadSizeInBytes = 36;
   b_col.shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(&b_col, 2,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b_col.shader_config);
   b_col.pipeline_config.MaxTraceRecursionDepth = 2;
   add_subobject(&b_col, 3,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b_col.pipeline_config);
   col_cfg.Flags =
      D3D12DDI_STATE_OBJECT_FLAG_ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS;
   add_subobject(&b_col, 4, D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG,
                 &col_cfg);
   b_col.nodes[0].ExportNameUnmangled = L"rtp_miss0";
   b_col.nodes[0].ExportNameMangled = L"?rtp_miss0@@YAXURtpPayload@@@Z";
   b_col.nodes[0].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_UNRESOLVED_RESOURCE_BINDINGS;
   b_col.node_assoc[1][0] = &b_col.subobjects[1];
   b_col.nodes[1].ExportNameUnmangled = L"rtp_miss1";
   b_col.nodes[1].ExportNameMangled = L"?rtp_miss1@@YAXURtpPayload@@@Z";
   b_col.nodes[1].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   b_col.nodes[1].NumAssociatedSubobjects = 1;
   b_col.nodes[1].ppAssociatedSubobjects = b_col.node_assoc[1];
   b_col.summary.NumExportedFunctions = 2;
   b_col.summary.pSummaries = b_col.nodes;
   add_subobject(&b_col, 5, D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b_col.summary);
   b_col.args.Type = D3D12DDI_STATE_OBJECT_TYPE_COLLECTION;
   b_col.args.NumSubobjects = 6;
   b_col.args.pSubobjects = b_col.subobjects;

   CHECK(core_table.pfnCreateStateObject(make_device(), &b_col.args, hCol,
                                         (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   CHECK(core_table.pfnGetShaderIdentifier(hCol, L"rtp_miss0") == NULL);
   entry3_col = core_table.pfnGetShaderIdentifier(hCol, L"rtp_miss1");
   CHECK(entry3_col != NULL);

   memset(&b_pso, 0, sizeof(b_pso));
   b_pso.local_rs.hLocalRootSignature = make_local_rs_handle();
   add_subobject(&b_pso, 0, D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE,
                 &b_pso.local_rs);
   memset(&ex_col, 0, sizeof(ex_col));
   ex_col.hExistingCollection = hCol;
   add_subobject(&b_pso, 1, D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION,
                 &ex_col);
   b_pso.node_assoc[0][0] = &b_pso.subobjects[0];
   b_pso.nodes[0].ExportNameUnmangled = L"rtp_miss0";
   b_pso.nodes[0].ExportNameMangled = L"?rtp_miss0@@YAXURtpPayload@@@Z";
   b_pso.nodes[0].NumAssociatedSubobjects = 1;
   b_pso.nodes[0].ppAssociatedSubobjects = b_pso.node_assoc[0];
   b_pso.nodes[1].ExportNameUnmangled = L"rtp_miss1";
   b_pso.nodes[1].ExportNameMangled = L"?rtp_miss1@@YAXURtpPayload@@@Z";
   b_pso.summary.NumExportedFunctions = 2;
   b_pso.summary.pSummaries = b_pso.nodes;
   add_subobject(&b_pso, 2, D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b_pso.summary);
   b_pso.args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   b_pso.args.NumSubobjects = 3;
   b_pso.args.pSubobjects = b_pso.subobjects;

   CHECK(core_table.pfnCreateStateObject(make_device(), &b_pso.args, hPso,
                                         (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   CHECK(core_table.pfnGetShaderIdentifier(hPso, L"rtp_miss0") != NULL);
   entry3_pso = core_table.pfnGetShaderIdentifier(hPso, L"rtp_miss1");
   CHECK(entry3_pso != NULL);
   if (entry3_col != NULL && entry3_pso != NULL) {
      CHECK(entry3_pso == entry3_col);
      CHECK(memcmp(entry3_col, entry3_pso, D3D12_RT_IDENTIFIER_BYTES) == 0);
   }

   if (d3d12_rt_state_object_pipeline(
          (const struct d3d12_rt_state_object *)hPso.pDrvPrivate) != NULL)
      core_table.pfnDestroyStateObject(make_device(), hPso);
   core_table.pfnDestroyStateObject(make_device(), hCol);

   /* Block 2：延迟集合无配置，命中组 HitGroup 里 Closest 挂局部根签名而 AnyHit 不挂，
    * 且两个导出都改名。 */
   d3d12_fake_backend_reset();
   sink_reset();
   memset(&b_col, 0, sizeof(b_col));
   memset(col_exps, 0, sizeof(col_exps));
   col_exps[0].Name = L"Closest";
   col_exps[0].ExportToRename = L"rtp_hg1_chit";
   col_exps[1].Name = L"AnyHit";
   col_exps[1].ExportToRename = L"rtp_hg1_ahit";
   b_col.library.pDXILLibrary = (const UINT *)rtp_container;
   b_col.library.NumExports = 2;
   b_col.library.pExports = col_exps;
   add_subobject(&b_col, 0, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY,
                 &b_col.library);
   b_col.local_rs.hLocalRootSignature = make_local_rs_handle();
   add_subobject(&b_col, 1, D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE,
                 &b_col.local_rs);
   col_cfg.Flags =
      D3D12DDI_STATE_OBJECT_FLAG_ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS;
   add_subobject(&b_col, 2, D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG,
                 &col_cfg);
   b_col.hit_groups[0].HitGroupExport = L"HitGroup";
   b_col.hit_groups[0].Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   b_col.hit_groups[0].ClosestHitShaderImport = L"Closest";
   b_col.hit_groups[0].AnyHitShaderImport = L"AnyHit";
   add_subobject(&b_col, 3, D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP,
                 &b_col.hit_groups[0]);
   b_col.node_assoc[0][0] = &b_col.subobjects[1];
   b_col.nodes[0].ExportNameUnmangled = L"Closest";
   b_col.nodes[0].ExportNameMangled = L"?Closest@@YAXXZ";
   b_col.nodes[0].NumAssociatedSubobjects = 1;
   b_col.nodes[0].ppAssociatedSubobjects = b_col.node_assoc[0];
   b_col.nodes[1].ExportNameUnmangled = L"AnyHit";
   b_col.nodes[1].ExportNameMangled = L"?AnyHit@@YAXXZ";
   b_col.nodes[1].NumAssociatedSubobjects = 0;
   b_col.summary.NumExportedFunctions = 2;
   b_col.summary.pSummaries = b_col.nodes;
   add_subobject(&b_col, 4, D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b_col.summary);
   b_col.args.Type = D3D12DDI_STATE_OBJECT_TYPE_COLLECTION;
   b_col.args.NumSubobjects = 5;
   b_col.args.pSubobjects = b_col.subobjects;

   CHECK(core_table.pfnCreateStateObject(make_device(), &b_col.args, hCol,
                                         (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);

   memset(&b_pso, 0, sizeof(b_pso));
   b_pso.shader_config.MaxPayloadSizeInBytes = 36;
   b_pso.shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(&b_pso, 0,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b_pso.shader_config);
   b_pso.pipeline_config.MaxTraceRecursionDepth = 2;
   add_subobject(&b_pso, 1,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b_pso.pipeline_config);
   memset(&ex_col, 0, sizeof(ex_col));
   ex_col.hExistingCollection = hCol;
   add_subobject(&b_pso, 2, D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION,
                 &ex_col);
   b_pso.nodes[0].ExportNameUnmangled = L"Closest";
   b_pso.nodes[0].ExportNameMangled = L"?Closest@@YAXXZ";
   b_pso.nodes[1].ExportNameUnmangled = L"AnyHit";
   b_pso.nodes[1].ExportNameMangled = L"?AnyHit@@YAXXZ";
   b_pso.summary.NumExportedFunctions = 2;
   b_pso.summary.pSummaries = b_pso.nodes;
   add_subobject(&b_pso, 3, D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b_pso.summary);
   b_pso.args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   b_pso.args.NumSubobjects = 4;
   b_pso.args.pSubobjects = b_pso.subobjects;

   CHECK(core_table.pfnCreateStateObject(make_device(), &b_pso.args, hPso,
                                         (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   CHECK(core_table.pfnGetShaderIdentifier(hPso, L"HitGroup") != NULL);

   if (d3d12_rt_state_object_pipeline(
          (const struct d3d12_rt_state_object *)hPso.pDrvPrivate) != NULL)
      core_table.pfnDestroyStateObject(make_device(), hPso);
   if (d3d12_rt_state_object_get_info(
          (const struct d3d12_rt_state_object *)hCol.pDrvPrivate,
          &(struct d3d12_rt_state_object_info){0}))
      core_table.pfnDestroyStateObject(make_device(), hCol);
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   printf("deferred compilation: ok\n");
}

/* 用例：多份全局根签名带不同静态采样器、无局部静态采样器，且同一库入口改名导出多次
 * （对应 test_raytracing_multi_global_rs）。 */
static void
case_multi_global_rs(void)
{
   static union {
      unsigned char bytes[RTP_RS_BYTES];
      void *p;
      long long ll;
   } grs0_mem, grs1_mem;
   static struct rtp_build b_col0, b_col1, b_pso;
   static D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 grs1_sub;
   static D3D12DDI_EXPORT_DESC_0054 exp_col0[1], exp_col1[1], exp_pso[2];
   static D3D12DDI_EXISTING_COLLECTION_DESC_0054 ex0, ex1;
   D3D12DDI_STATIC_SAMPLER_0100 s0, s1;
   D3D12DDI_HROOTSIGNATURE hGrs0, hGrs1;
   D3D12DDI_HSTATEOBJECT_0054 hCol0 = make_slot_state_object(2);
   D3D12DDI_HSTATEOBJECT_0054 hCol1 = make_slot_state_object(3);
   D3D12DDI_HSTATEOBJECT_0054 hPso = make_slot_state_object(4);
   const struct d3d12_root_signature *rs_out = NULL;
   void *col0_id, *col1_id, *pso_col0_id, *pso_col1_id;

   memset(&hGrs0, 0, sizeof(hGrs0));
   hGrs0.pDrvPrivate = grs0_mem.bytes;
   memset(&hGrs1, 0, sizeof(hGrs1));
   hGrs1.pDrvPrivate = grs1_mem.bytes;

   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_writable_mapping(1);
   sink_reset();
   d3d12_fake_backend_set_rt_pipeline_stack_size(128);

   root_constants_param(&global_params[0], 0, 0, 3);
   root_srv_param(&global_params[1], 2, 0);
   root_uav_table_param(&global_params[2], &global_range, 0);
   sampler_desc(&s0, 0, 0, 1); /* linear */
   sampler_desc(&s1, 0, 0, 0); /* point，与 s0 不同 */
   CHECK(create_root_signature_with_samplers(
      global_params, 3, &s0, 1, D3D12DDI_ROOT_SIGNATURE_FLAG_NONE, hGrs0,
      RTP_RS_BYTES, &rs_out));
   CHECK(create_root_signature_with_samplers(
      global_params, 3, &s1, 1, D3D12DDI_ROOT_SIGNATURE_FLAG_NONE, hGrs1,
      RTP_RS_BYTES, &rs_out));

   /* 集合 0：grs0，Col0 <- rtp_raygen。 */
   memset(&b_col0, 0, sizeof(b_col0));
   memset(exp_col0, 0, sizeof(exp_col0));
   exp_col0[0].Name = L"Col0";
   exp_col0[0].ExportToRename = L"rtp_raygen";
   b_col0.library.pDXILLibrary = (const UINT *)rtp_container;
   b_col0.library.NumExports = 1;
   b_col0.library.pExports = exp_col0;
   add_subobject(&b_col0, 0, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY,
                 &b_col0.library);
   b_col0.global_rs.hGlobalRootSignature = hGrs0;
   add_subobject(&b_col0, 1, D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE,
                 &b_col0.global_rs);
   b_col0.shader_config.MaxPayloadSizeInBytes = 36;
   b_col0.shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(&b_col0, 2,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b_col0.shader_config);
   b_col0.pipeline_config.MaxTraceRecursionDepth = 2;
   add_subobject(&b_col0, 3,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b_col0.pipeline_config);
   b_col0.node_assoc[0][0] = &b_col0.subobjects[1];
   b_col0.nodes[0].ExportNameUnmangled = L"Col0";
   b_col0.nodes[0].ExportNameMangled = L"?Col0@@YAXXZ";
   b_col0.nodes[0].NumAssociatedSubobjects = 1;
   b_col0.nodes[0].ppAssociatedSubobjects = b_col0.node_assoc[0];
   b_col0.summary.NumExportedFunctions = 1;
   b_col0.summary.pSummaries = b_col0.nodes;
   add_subobject(&b_col0, 4,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b_col0.summary);
   b_col0.args.Type = D3D12DDI_STATE_OBJECT_TYPE_COLLECTION;
   b_col0.args.NumSubobjects = 5;
   b_col0.args.pSubobjects = b_col0.subobjects;
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_col0.args, hCol0,
                                         (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   col0_id = core_table.pfnGetShaderIdentifier(hCol0, L"Col0");
   CHECK(col0_id != NULL);

   /* 集合 1：grs1，Col1 <- rtp_raygen。 */
   memset(&b_col1, 0, sizeof(b_col1));
   memset(exp_col1, 0, sizeof(exp_col1));
   exp_col1[0].Name = L"Col1";
   exp_col1[0].ExportToRename = L"rtp_raygen";
   b_col1.library.pDXILLibrary = (const UINT *)rtp_container;
   b_col1.library.NumExports = 1;
   b_col1.library.pExports = exp_col1;
   add_subobject(&b_col1, 0, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY,
                 &b_col1.library);
   b_col1.global_rs.hGlobalRootSignature = hGrs1;
   add_subobject(&b_col1, 1, D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE,
                 &b_col1.global_rs);
   b_col1.shader_config.MaxPayloadSizeInBytes = 36;
   b_col1.shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(&b_col1, 2,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b_col1.shader_config);
   b_col1.pipeline_config.MaxTraceRecursionDepth = 2;
   add_subobject(&b_col1, 3,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b_col1.pipeline_config);
   b_col1.node_assoc[0][0] = &b_col1.subobjects[1];
   b_col1.nodes[0].ExportNameUnmangled = L"Col1";
   b_col1.nodes[0].ExportNameMangled = L"?Col1@@YAXXZ";
   b_col1.nodes[0].NumAssociatedSubobjects = 1;
   b_col1.nodes[0].ppAssociatedSubobjects = b_col1.node_assoc[0];
   b_col1.summary.NumExportedFunctions = 1;
   b_col1.summary.pSummaries = b_col1.nodes;
   add_subobject(&b_col1, 4,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b_col1.summary);
   b_col1.args.Type = D3D12DDI_STATE_OBJECT_TYPE_COLLECTION;
   b_col1.args.NumSubobjects = 5;
   b_col1.args.pSubobjects = b_col1.subobjects;
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_col1.args, hCol1,
                                         (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   col1_id = core_table.pfnGetShaderIdentifier(hCol1, L"Col1");
   CHECK(col1_id != NULL);

   /* 光追管线：同时挂 grs0 与 grs1（静态采样器不同、无局部静态采样器），把同一入口
    * rtp_raygen 改名为 RG0 / RG1 分别关联 grs0 / grs1，并链接两个集合。 */
   memset(&b_pso, 0, sizeof(b_pso));
   memset(exp_pso, 0, sizeof(exp_pso));
   exp_pso[0].Name = L"RG0";
   exp_pso[0].ExportToRename = L"rtp_raygen";
   exp_pso[1].Name = L"RG1";
   exp_pso[1].ExportToRename = L"rtp_raygen";
   b_pso.library.pDXILLibrary = (const UINT *)rtp_container;
   b_pso.library.NumExports = 2;
   b_pso.library.pExports = exp_pso;
   add_subobject(&b_pso, 0, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY,
                 &b_pso.library);
   b_pso.global_rs.hGlobalRootSignature = hGrs0;
   add_subobject(&b_pso, 1, D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE,
                 &b_pso.global_rs);
   grs1_sub.hGlobalRootSignature = hGrs1;
   add_subobject(&b_pso, 2, D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE,
                 &grs1_sub);
   b_pso.shader_config.MaxPayloadSizeInBytes = 36;
   b_pso.shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(&b_pso, 3,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b_pso.shader_config);
   b_pso.pipeline_config.MaxTraceRecursionDepth = 2;
   add_subobject(&b_pso, 4,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b_pso.pipeline_config);
   memset(&ex0, 0, sizeof(ex0));
   ex0.hExistingCollection = hCol0;
   add_subobject(&b_pso, 5, D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION,
                 &ex0);
   memset(&ex1, 0, sizeof(ex1));
   ex1.hExistingCollection = hCol1;
   add_subobject(&b_pso, 6, D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION,
                 &ex1);
   b_pso.node_assoc[0][0] = &b_pso.subobjects[1];
   b_pso.node_assoc[1][0] = &b_pso.subobjects[2];
   b_pso.nodes[0].ExportNameUnmangled = L"RG0";
   b_pso.nodes[0].ExportNameMangled = L"?RG0@@YAXXZ";
   b_pso.nodes[0].NumAssociatedSubobjects = 1;
   b_pso.nodes[0].ppAssociatedSubobjects = b_pso.node_assoc[0];
   b_pso.nodes[1].ExportNameUnmangled = L"RG1";
   b_pso.nodes[1].ExportNameMangled = L"?RG1@@YAXXZ";
   b_pso.nodes[1].NumAssociatedSubobjects = 1;
   b_pso.nodes[1].ppAssociatedSubobjects = b_pso.node_assoc[1];
   b_pso.summary.NumExportedFunctions = 2;
   b_pso.summary.pSummaries = b_pso.nodes;
   add_subobject(&b_pso, 7,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b_pso.summary);
   b_pso.args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   b_pso.args.NumSubobjects = 8;
   b_pso.args.pSubobjects = b_pso.subobjects;

   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &b_pso.args) ==
         d3d12_rt_state_object_private_size());
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_pso.args, hPso,
                                         (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   CHECK(d3d12_rt_state_object_static_sampler_set(
            (const struct d3d12_rt_state_object *)hPso.pDrvPrivate) == NULL);
   CHECK(core_table.pfnGetShaderIdentifier(hPso, L"RG0") != NULL);
   CHECK(core_table.pfnGetShaderIdentifier(hPso, L"RG1") != NULL);
   pso_col0_id = core_table.pfnGetShaderIdentifier(hPso, L"Col0");
   pso_col1_id = core_table.pfnGetShaderIdentifier(hPso, L"Col1");
   CHECK(pso_col0_id == col0_id && pso_col0_id != NULL);
   CHECK(pso_col1_id == col1_id && pso_col1_id != NULL);

   if (d3d12_rt_state_object_pipeline(
          (const struct d3d12_rt_state_object *)hPso.pDrvPrivate) != NULL)
      core_table.pfnDestroyStateObject(make_device(), hPso);
   core_table.pfnDestroyStateObject(make_device(), hCol1);
   core_table.pfnDestroyStateObject(make_device(), hCol0);
   d3d12_root_signature_destroy(make_device(), hGrs1);
   d3d12_root_signature_destroy(make_device(), hGrs0);
   printf("multi global root signature: ok\n");
}

/* 用例：缺省关联消歧、必选子对象校验与未关联重复配置不误拒（对应
 * default_association_tiebreak、missing_required_objects、
 * reject_duplicate_objects）。 */
static void
case_spec_assoc_and_duplicate_configs(void)
{
   static struct rtp_build b;
   static D3D12DDI_EXPORT_DESC_0054 exps[1];
   static D3D12DDI_RAYTRACING_SHADER_CONFIG_0054 unused_sc;
   static D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075 unused_pc;
   static const D3D12DDI_STATE_SUBOBJECT_0054 *assoc_full[3];
   D3D12DDI_ROOT_PARAMETER_0013 wrong_param;
   const struct d3d12_root_signature *rs_out = NULL;
   D3D12DDI_HSTATEOBJECT_0054 hSo = make_slot_state_object(2);

   create_local_root_signature(1); /* b1 space 0，匹配 rtp_hg1_chit */
   root_constants_param(&wrong_param, 9, 0, 1); /* b9，不匹配 rtp_hg1_chit */
   CHECK(create_root_signature(
      &wrong_param, 1, D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE,
      make_local2_rs_handle(), &rs_out));

   /* 1. 未被任何导出关联的冲突配置排在数组前面、被导出关联的配置排在后面：应接受。 */
   d3d12_fake_backend_reset();
   sink_reset();
   d3d12_fake_backend_set_rt_pipeline_stack_size(128);
   memset(&b, 0, sizeof(b));
   memset(exps, 0, sizeof(exps));
   exps[0].Name = L"rtp_hg1_chit";
   b.library.pDXILLibrary = (const UINT *)rtp_container;
   b.library.NumExports = 1;
   b.library.pExports = exps;
   add_subobject(&b, 0, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &b.library);
   b.local_rs.hLocalRootSignature = make_local_rs_handle();
   add_subobject(&b, 1, D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE,
                 &b.local_rs);
   b.local_rs2.hLocalRootSignature = make_local2_rs_handle();
   add_subobject(&b, 2, D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE,
                 &b.local_rs2);
   unused_sc.MaxPayloadSizeInBytes = 64;
   unused_sc.MaxAttributeSizeInBytes = 16;
   add_subobject(&b, 3, D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &unused_sc);
   b.shader_config.MaxPayloadSizeInBytes = 36;
   b.shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(&b, 4, D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b.shader_config);
   memset(&unused_pc, 0, sizeof(unused_pc));
   unused_pc.MaxTraceRecursionDepth = 4;
   add_subobject(&b, 5, D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &unused_pc);
   b.pipeline_config.MaxTraceRecursionDepth = 2;
   add_subobject(&b, 6, D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b.pipeline_config);
   b.hit_groups[0].HitGroupExport = L"HG_Dup";
   b.hit_groups[0].Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   b.hit_groups[0].ClosestHitShaderImport = L"rtp_hg1_chit";
   add_subobject(&b, 7, D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP,
                 &b.hit_groups[0]);
   assoc_full[0] = &b.subobjects[1]; /* 正确的 local_rs (b1) */
   assoc_full[1] = &b.subobjects[4]; /* 被关联的 shader_config (36, 8) */
   assoc_full[2] = &b.subobjects[6]; /* 被关联的 pipeline_config (depth 2) */
   b.nodes[0].ExportNameUnmangled = L"rtp_hg1_chit";
   b.nodes[0].ExportNameMangled =
      L"?rtp_hg1_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z";
   b.nodes[0].NumAssociatedSubobjects = 3;
   b.nodes[0].ppAssociatedSubobjects = assoc_full;
   b.summary.NumExportedFunctions = 1;
   b.summary.pSummaries = b.nodes;
   add_subobject(&b, 8, D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b.summary);
   b.args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   b.args.NumSubobjects = 9;
   b.args.pSubobjects = b.subobjects;

   CHECK(core_table.pfnCalcPrivateStateObjectSize(make_device(), &b.args) ==
         d3d12_rt_state_object_private_size());
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hSo,
                                         (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   if (d3d12_rt_state_object_pipeline(
          (const struct d3d12_rt_state_object *)hSo.pDrvPrivate) != NULL)
      core_table.pfnDestroyStateObject(make_device(), hSo);

   /* 2. 消歧选中不匹配的局部根签名（b9 而着色器读 b1）：翻译拒绝。 */
   assoc_full[0] = &b.subobjects[2];
   CHECK(core_table.pfnCreateStateObject(make_device(), &b.args, hSo,
                                         (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         E_FAIL);

   d3d12_root_signature_destroy(make_device(), make_local2_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   printf("spec assoc & duplicate configs: ok\n");
}

/* 用例：集合链接与 AddToStateObject 的着色器标识指针不变性（对应
 * collection_handle_invariance、mismatch_global_rs_link 与父先销毁的追加）。 */
static void
case_handle_pointer_invariance(void)
{
   static struct rtp_build b_col1, b_col2, b_pso, b_child;
   static D3D12DDI_EXPORT_DESC_0054 exp1[1], exp2[1], exp_rg[1];
   static D3D12DDI_EXISTING_COLLECTION_DESC_0054 ex1, ex2;
   static D3D12DDI_STATE_OBJECT_CONFIG_0054 col_add_cfg;
   D3D12DDI_HSTATEOBJECT_0054 hCol1 = make_slot_state_object(2);
   D3D12DDI_HSTATEOBJECT_0054 hCol2 = make_slot_state_object(3);
   D3D12DDI_HSTATEOBJECT_0054 hPso = make_slot_state_object(4);
   D3D12DDI_HSTATEOBJECT_0054 hParent = make_slot_state_object(5);
   D3D12DDI_HSTATEOBJECT_0054 hChild = make_slot_state_object(6);
   D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 add_args;
   void *miss1_col, *miss2_col, *miss1_pso, *miss2_pso;
   void *parent_rg, *child_rg;
   unsigned char saved_rg[D3D12_RT_IDENTIFIER_BYTES];

   create_root_signatures();
   create_local_root_signature(1);
   record_rt_tier(1, (unsigned)D3D12DDI_RAYTRACING_TIER_1_2);
   d3d12_fake_backend_reset();
   sink_reset();
   d3d12_fake_backend_set_rt_pipeline_stack_size(128);

   /* 两个已编译集合：col1 导出 rtp_miss0（不挂全局根签名），col2 导出 rtp_miss1（挂
    * 全局根签名 + ALLOW_STATE_OBJECT_ADDITIONS，同时覆盖 mismatch_global_rs_link）。 */
   memset(&b_col1, 0, sizeof(b_col1));
   memset(exp1, 0, sizeof(exp1));
   exp1[0].Name = L"rtp_miss0";
   b_col1.library.pDXILLibrary = (const UINT *)rtp_container;
   b_col1.library.NumExports = 1;
   b_col1.library.pExports = exp1;
   add_subobject(&b_col1, 0, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY,
                 &b_col1.library);
   b_col1.shader_config.MaxPayloadSizeInBytes = 36;
   b_col1.shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(&b_col1, 1,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b_col1.shader_config);
   b_col1.pipeline_config.MaxTraceRecursionDepth = 2;
   add_subobject(&b_col1, 2,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b_col1.pipeline_config);
   col_add_cfg.Flags =
      (D3D12DDI_STATE_OBJECT_FLAGS)
         (D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS |
          D3D12DDI_STATE_OBJECT_FLAG_ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS);
   add_subobject(&b_col1, 3, D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG,
                 &col_add_cfg);
   b_col1.nodes[0].ExportNameUnmangled = L"rtp_miss0";
   b_col1.nodes[0].ExportNameMangled = L"?rtp_miss0@@YAXURtpPayload@@@Z";
   b_col1.summary.NumExportedFunctions = 1;
   b_col1.summary.pSummaries = b_col1.nodes;
   add_subobject(&b_col1, 4,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b_col1.summary);
   b_col1.args.Type = D3D12DDI_STATE_OBJECT_TYPE_COLLECTION;
   b_col1.args.NumSubobjects = 5;
   b_col1.args.pSubobjects = b_col1.subobjects;
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_col1.args, hCol1,
                                         (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   miss1_col = core_table.pfnGetShaderIdentifier(hCol1, L"rtp_miss0");
   CHECK(miss1_col != NULL);

   memset(&b_col2, 0, sizeof(b_col2));
   memset(exp2, 0, sizeof(exp2));
   exp2[0].Name = L"rtp_miss1";
   b_col2.library.pDXILLibrary = (const UINT *)rtp_container;
   b_col2.library.NumExports = 1;
   b_col2.library.pExports = exp2;
   add_subobject(&b_col2, 0, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY,
                 &b_col2.library);
   b_col2.global_rs.hGlobalRootSignature = make_global_rs_handle();
   add_subobject(&b_col2, 1, D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE,
                 &b_col2.global_rs);
   b_col2.shader_config.MaxPayloadSizeInBytes = 36;
   b_col2.shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(&b_col2, 2,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b_col2.shader_config);
   b_col2.pipeline_config.MaxTraceRecursionDepth = 2;
   add_subobject(&b_col2, 3,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b_col2.pipeline_config);
   b_col2.node_assoc[0][0] = &b_col2.subobjects[1];
   b_col2.nodes[0].ExportNameUnmangled = L"rtp_miss1";
   b_col2.nodes[0].ExportNameMangled = L"?rtp_miss1@@YAXURtpPayload@@@Z";
   b_col2.nodes[0].NumAssociatedSubobjects = 1;
   b_col2.nodes[0].ppAssociatedSubobjects = b_col2.node_assoc[0];
   b_col2.summary.NumExportedFunctions = 1;
   b_col2.summary.pSummaries = b_col2.nodes;
   add_subobject(&b_col2, 4,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b_col2.summary);
   b_col2.args.Type = D3D12DDI_STATE_OBJECT_TYPE_COLLECTION;
   b_col2.args.NumSubobjects = 5;
   b_col2.args.pSubobjects = b_col2.subobjects;
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_col2.args, hCol2,
                                         (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   miss2_col = core_table.pfnGetShaderIdentifier(hCol2, L"rtp_miss1");
   CHECK(miss2_col != NULL);

   /* 光追管线链接两份集合：返回指针必须与集合返回的指针逐地址相同。 */
   memset(&b_pso, 0, sizeof(b_pso));
   memset(exp_rg, 0, sizeof(exp_rg));
   exp_rg[0].Name = L"rtp_raygen";
   b_pso.library.pDXILLibrary = (const UINT *)rtp_container;
   b_pso.library.NumExports = 1;
   b_pso.library.pExports = exp_rg;
   add_subobject(&b_pso, 0, D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY,
                 &b_pso.library);
   b_pso.global_rs.hGlobalRootSignature = make_global_rs_handle();
   add_subobject(&b_pso, 1, D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE,
                 &b_pso.global_rs);
   b_pso.shader_config.MaxPayloadSizeInBytes = 36;
   b_pso.shader_config.MaxAttributeSizeInBytes = 8;
   add_subobject(&b_pso, 2,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG,
                 &b_pso.shader_config);
   b_pso.pipeline_config.MaxTraceRecursionDepth = 2;
   add_subobject(&b_pso, 3,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                 &b_pso.pipeline_config);
   memset(&ex1, 0, sizeof(ex1));
   ex1.hExistingCollection = hCol1;
   add_subobject(&b_pso, 4, D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION,
                 &ex1);
   memset(&ex2, 0, sizeof(ex2));
   ex2.hExistingCollection = hCol2;
   add_subobject(&b_pso, 5, D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION,
                 &ex2);
   b_pso.node_assoc[0][0] = &b_pso.subobjects[1];
   b_pso.nodes[0].ExportNameUnmangled = L"rtp_raygen";
   b_pso.nodes[0].ExportNameMangled = L"?rtp_raygen@@YAXXZ";
   b_pso.nodes[0].NumAssociatedSubobjects = 1;
   b_pso.nodes[0].ppAssociatedSubobjects = b_pso.node_assoc[0];
   b_pso.summary.NumExportedFunctions = 1;
   b_pso.summary.pSummaries = b_pso.nodes;
   add_subobject(&b_pso, 6,
                 D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY,
                 &b_pso.summary);
   b_pso.args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   b_pso.args.NumSubobjects = 7;
   b_pso.args.pSubobjects = b_pso.subobjects;
   CHECK(core_table.pfnCreateStateObject(make_device(), &b_pso.args, hPso,
                                         (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   miss1_pso = core_table.pfnGetShaderIdentifier(hPso, L"rtp_miss0");
   miss2_pso = core_table.pfnGetShaderIdentifier(hPso, L"rtp_miss1");
   CHECK(miss1_pso == miss1_col);
   CHECK(miss2_pso == miss2_col);
   core_table.pfnDestroyStateObject(make_device(), hPso);
   core_table.pfnDestroyStateObject(make_device(), hCol2);
   core_table.pfnDestroyStateObject(make_device(), hCol1);

   /* AddToStateObject：子对象继承父对象标识指针，且父对象先销毁后指针仍然可读。 */
   create_add_parent(hParent);
   parent_rg = core_table.pfnGetShaderIdentifier(hParent, L"rtp_raygen");
   CHECK(parent_rg != NULL);
   if (parent_rg != NULL)
      memcpy(saved_rg, parent_rg, sizeof(saved_rg));
   build_add_with_library(&b_child);
   add_args = make_add_args(&b_child, hParent);
   CHECK(core_table.pfnAddToStateObject(make_device(), &add_args, hChild,
                                        (D3D12DDI_HRTSTATEOBJECT_0054){0}) ==
         S_OK);
   child_rg = core_table.pfnGetShaderIdentifier(hChild, L"rtp_raygen");
   CHECK(child_rg == parent_rg);
   /* 先毁父对象，再从子对象读取同一指针并比对 32 字节内容。 */
   core_table.pfnDestroyStateObject(make_device(), hParent);
   CHECK(core_table.pfnGetShaderIdentifier(hChild, L"rtp_raygen") == child_rg);
   if (child_rg != NULL)
      CHECK(memcmp(child_rg, saved_rg, sizeof(saved_rg)) == 0);
   core_table.pfnDestroyStateObject(make_device(), hChild);

   record_rt_tier(0, (unsigned)D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED);
   d3d12_root_signature_destroy(make_device(), make_local_rs_handle());
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("handle pointer invariance: ok\n");
}

/* ---- 用例 23：着色器执行重排（SER） ----------------------------------------
 *
 * 语料 ser_lib（d3d12_dxil_corpus.h，lib_6_9）的 ser_rgen 用命中对象的遍历、重排
 * 提示与执行，另各用一处 MakeMiss、MakeNop、FromRayQuery、GetShaderTableIndex 与
 * LoadLocalRootTableConstant。两遍：
 *   - 不带：把物理设备的报告清掉、另建一台没有启用
 *     VK_EXT_ray_tracing_invocation_reorder 的逻辑设备，码流声明的
 *     ShaderInvocationReorderEXT（5388）在能力核对一层被拒绝，状态对象因此建不成，
 *     拒绝行写出能力 5388 与要求的扩展；
 *   - 带：物理设备的报告补上该扩展与特性之后另建一台逻辑设备，状态对象建成，交给
 *     后端的阶段码流带能力 5388 与 SER 的指令。
 *
 * 层级 1.2 的两项随光追总开关常开，物理设备缺省就报这个扩展，因此两遍各按报告造
 * 一台逻辑设备：这与图形编译单测按 RK_VK_GS 的报告造设备是同一做法。
 *
 * 后端建管线一项换成按真后端的做法逐阶段编译 SPIR-V（d3d12_shader_panvk.c 的
 * rt_pipeline_create 同样把阶段码流交给内部设备）：能力核对与译成 NIR 都在内部逻辑
 * 设备上做，拒绝时状态对象建不成。假后端没有这一项，其余记录照旧。
 *
 * 内部设备取自编译设备（d3d12_compile_device.c）：离线传输上的 kmod 设备加内部
 * PanVK 的三层对象，与用户态驱动走同一组入口。 */

static struct panvk_device *ser_ldev;
static const struct d3d12_device_backend *ser_saved_backend;
static struct d3d12_device_backend ser_backend;
static struct d3d12_rt_backend ser_rt;
/* 上一次建管线时扫过的光线生成码流：能力 5388 在不在、SER 指令的种类数、码流
 * 字节数。译出的码流在状态对象建成之后由前端放掉，因此扫描在包装里做。 */
static int ser_capability;
static unsigned ser_instruction_kinds;
static unsigned ser_spirv_size;

/* 状态对象交下的各阶段码流与执行段的输出（见 ser_exec）。码流由前端在状态对象建成
 * 之后放掉，包装里抄一份；执行段按它另建一条 PanVK 的库管线。 */
#define SER_EXEC_STAGE_MAX 3
#define SER_EXEC_SPIRV_MAX 16384

struct ser_exec_stage {
   VkShaderStageFlagBits stage;
   size_t size;
   uint8_t spirv[SER_EXEC_SPIRV_MAX];
};

static struct ser_exec_stage ser_exec_stages[SER_EXEC_STAGE_MAX];
static unsigned ser_exec_stage_count;

static unsigned
ser_scan_spirv(const void *spirv, size_t size, int *has_capability);

static HRESULT
ser_rt_pipeline_create(struct d3d12_device *d3d_dev,
                       const struct d3d12_rt_pipeline_desc *desc,
                       void **out_pipeline)
{
   uint32_t i;

   ser_capability = 0;
   ser_instruction_kinds = 0;
   ser_spirv_size = 0;
   ser_exec_stage_count = 0;
   for (i = 0; i < desc->stage_count; i++) {
      struct nir_shader *nir = NULL;
      const VkResult result = panvk_d3d12_shader_spirv_to_nir_raw(
         ser_ldev, (VkShaderStageFlagBits)desc->stages[i].stage,
         desc->stages[i].spirv, (size_t)desc->stages[i].spirv_size,
         desc->stages[i].entry_point, NULL, &nir);

      if (result != VK_SUCCESS)
         return E_FAIL;
      if (desc->stages[i].stage == RTP_STAGE_BIT_RAY_GENERATION) {
         ser_instruction_kinds =
            ser_scan_spirv(desc->stages[i].spirv,
                           (size_t)desc->stages[i].spirv_size,
                           &ser_capability);
         ser_spirv_size = (unsigned)desc->stages[i].spirv_size;
      }
      if (ser_exec_stage_count < SER_EXEC_STAGE_MAX &&
          (size_t)desc->stages[i].spirv_size <= SER_EXEC_SPIRV_MAX) {
         struct ser_exec_stage *s = &ser_exec_stages[ser_exec_stage_count++];

         s->stage = (VkShaderStageFlagBits)desc->stages[i].stage;
         s->size = (size_t)desc->stages[i].spirv_size;
         memcpy(s->spirv, desc->stages[i].spirv, s->size);
      }
      ralloc_free(nir);
   }
   return ser_saved_backend->rt->rt_pipeline_create(d3d_dev, desc, out_pipeline);
}

/* SER 语料的状态对象：一份交出 ser_rgen、ser_miss 与 ser_chit 三个导出的库、一个三角形
 * 命中组（最近命中是 ser_chit）、全局根签名（b0 三个双字、根 SRV t2、描述符表的 u0，
 * 与语料的绑定点对位）、着色器配置（载荷 36 字节、属性 8 字节）、管线配置（深度 2）与
 * 三行加一行的函数摘要。
 *
 * 三个导出都交出是执行段的前提：只交出光线生成时，遍历没有可执行的未命中着色器，
 * 载荷一项也看不出变化。语料的 ser_miss 写载荷的第 0 个字，执行段据此认出未命中
 * 着色器真的跑过（见 ser_exec）。 */
#define SER_EXPORT_COUNT 3
#define SER_SUBOBJECT_COUNT 6

struct ser_build {
   D3D12DDI_STATE_SUBOBJECT_0054 subobjects[SER_SUBOBJECT_COUNT];
   D3D12DDI_DXIL_LIBRARY_DESC_0054 library;
   D3D12DDI_EXPORT_DESC_0054 export_desc[SER_EXPORT_COUNT];
   D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 global_rs;
   D3D12DDI_RAYTRACING_SHADER_CONFIG_0054 shader_config;
   D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075 pipeline_config;
   D3D12DDI_HIT_GROUP_DESC_0054 hit_group;
   D3D12DDI_FUNCTION_SUMMARY_NODE_0054 nodes[SER_EXPORT_COUNT + 1];
   const D3D12DDI_STATE_SUBOBJECT_0054 *node_assoc[SER_EXPORT_COUNT + 1][3];
   D3D12DDI_FUNCTION_SUMMARY_0054 summary;
   D3D12DDIARG_CREATE_STATE_OBJECT_0054 args;
};

/* 语料在头文件里是 DXIL 程序（从程序头开始），状态对象收的是容器。按探针库的同一
 * 种容器布局包一层（build_library_container 的写法），每次调用重填，语料只有一份。 */
static unsigned char ser_container[
   RTP_DXBC_HEADER_BYTES + RTP_DXBC_PART_OFFSET_TABLE_BYTES +
   RTP_DXBC_PART_HEADER_BYTES + sizeof(d3d12_dxil_corpus_ser_lib_code)];

static void
build_ser_container(void)
{
   const struct d3d12_dxil_corpus_entry *e =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SER_LIB];
   const unsigned part_offset = RTP_DXBC_HEADER_BYTES + 4u;

   memset(ser_container, 0, sizeof(ser_container));
   put_u32(ser_container, D3D12_DXBC_FOURCC);
   put_u16(ser_container + 20, 1);
   put_u16(ser_container + 22, 0);
   put_u32(ser_container + 24, (unsigned)sizeof(ser_container));
   put_u32(ser_container + 28, 1);
   put_u32(ser_container + 32, part_offset);
   put_u32(ser_container + part_offset, D3D12_DXIL_FOURCC);
   put_u32(ser_container + part_offset + 4, e->size);
   memcpy(ser_container + part_offset + 8, e->code, e->size);
}

static void
build_ser(struct ser_build *b, D3D12DDI_HROOTSIGNATURE global)
{
   static const struct {
      const wchar_t *name;
      const wchar_t *mangled;
   } exports[SER_EXPORT_COUNT] = {
      { L"ser_rgen", L"?ser_rgen@@YAXXZ" },
      { L"ser_miss", L"?ser_miss@@YAXUPayload@@@Z" },
      { L"ser_chit", L"?ser_chit@@YAXUPayload@@UAttr@@@Z" },
   };
   const unsigned library_index = 0;
   const unsigned global_index = 1;
   const unsigned shader_config_index = 2;
   const unsigned pipeline_config_index = 3;
   const unsigned hit_group_index = 4;
   const unsigned summary_index = 5;
   unsigned i;

   memset(b, 0, sizeof(*b));

   b->library.pDXILLibrary = (const UINT *)ser_container;
   b->library.NumExports = SER_EXPORT_COUNT;
   for (i = 0; i < SER_EXPORT_COUNT; i++) {
      b->export_desc[i].Name = exports[i].name;
      b->export_desc[i].ExportToRename = NULL;
      b->export_desc[i].Flags = D3D12DDI_EXPORT_FLAG_NONE;
   }
   b->library.pExports = b->export_desc;
   b->subobjects[library_index].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY;
   b->subobjects[library_index].pDesc = &b->library;

   b->global_rs.hGlobalRootSignature = global;
   b->subobjects[global_index].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE;
   b->subobjects[global_index].pDesc = &b->global_rs;

   b->shader_config.MaxPayloadSizeInBytes = 36;
   b->shader_config.MaxAttributeSizeInBytes = 8;
   b->subobjects[shader_config_index].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG;
   b->subobjects[shader_config_index].pDesc = &b->shader_config;

   b->pipeline_config.MaxTraceRecursionDepth = 2;
   b->pipeline_config.Flags = D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE;
   b->subobjects[pipeline_config_index].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG;
   b->subobjects[pipeline_config_index].pDesc = &b->pipeline_config;

   /* 一个三角形命中组：最近命中是 ser_chit。语料的 ser_chit 写载荷的第 1 个字，执行
    * 段据此认出命中着色器跑过（本用例的场景里没有几何，走不到这里，见 ser_exec）。 */
   b->hit_group.HitGroupExport = L"SER_HG0";
   b->hit_group.Type = D3D12DDI_HIT_GROUP_TYPE_TRIANGLES;
   b->hit_group.AnyHitShaderImport = NULL;
   b->hit_group.ClosestHitShaderImport = L"ser_chit";
   b->hit_group.IntersectionShaderImport = NULL;
   b->subobjects[hit_group_index].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP;
   b->subobjects[hit_group_index].pDesc = &b->hit_group;

   /* 三行着色器导出加一行命中组导出，各关联全局根签名（本状态对象没有局部根签名）。 */
   for (i = 0; i < SER_EXPORT_COUNT; i++) {
      b->nodes[i].ExportNameUnmangled = exports[i].name;
      b->nodes[i].ExportNameMangled = exports[i].mangled;
      b->nodes[i].NumAssociatedSubobjects = 1;
      b->node_assoc[i][0] = &b->subobjects[global_index];
      b->nodes[i].ppAssociatedSubobjects = b->node_assoc[i];
      b->nodes[i].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   }
   b->nodes[SER_EXPORT_COUNT].ExportNameUnmangled = L"SER_HG0";
   b->nodes[SER_EXPORT_COUNT].ExportNameMangled = NULL;
   b->nodes[SER_EXPORT_COUNT].NumAssociatedSubobjects = 1;
   b->node_assoc[SER_EXPORT_COUNT][0] = &b->subobjects[global_index];
   b->nodes[SER_EXPORT_COUNT].ppAssociatedSubobjects =
      b->node_assoc[SER_EXPORT_COUNT];
   b->nodes[SER_EXPORT_COUNT].Flags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   b->summary.NumExportedFunctions = SER_EXPORT_COUNT + 1;
   b->summary.pSummaries = b->nodes;
   b->summary.OverallFlags = D3D12DDI_EXPORT_SUMMARY_FLAG_NONE;
   b->subobjects[summary_index].Type =
      D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY;
   b->subobjects[summary_index].pDesc = &b->summary;

   b->args.Type = D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
   b->args.NumSubobjects = SER_SUBOBJECT_COUNT;
   b->args.pSubobjects = b->subobjects;
}

/* 码流里有没有能力 5388，以及 SER 的八条指令各出现过几次（按 SPIR-V 的操作码扫
 * 一遍；指令字数是第一个双字的高 16 位）。返回出现过的指令种类数。 */
static unsigned
ser_scan_spirv(const void *spirv, size_t size, int *has_capability)
{
   static const struct {
      SpvOp op;
      const char *name;
   } ops[] = {
      { SpvOpHitObjectTraceRayEXT, "OpHitObjectTraceRayEXT" },
      { SpvOpHitObjectExecuteShaderEXT, "OpHitObjectExecuteShaderEXT" },
      { SpvOpReorderThreadWithHitObjectEXT,
        "OpReorderThreadWithHitObjectEXT" },
      { SpvOpHitObjectRecordMissEXT, "OpHitObjectRecordMissEXT" },
      { SpvOpHitObjectRecordEmptyEXT, "OpHitObjectRecordEmptyEXT" },
      { SpvOpHitObjectRecordFromQueryEXT, "OpHitObjectRecordFromQueryEXT" },
      { SpvOpHitObjectGetShaderBindingTableRecordIndexEXT,
        "OpHitObjectGetShaderBindingTableRecordIndexEXT" },
      { SpvOpHitObjectGetShaderRecordBufferHandleEXT,
        "OpHitObjectGetShaderRecordBufferHandleEXT" },
   };
   bool seen[ARRAY_SIZE(ops)];
   const size_t words = size / 4;
   unsigned kinds = 0;
   size_t i;

   memset(seen, 0, sizeof(seen));
   *has_capability = 0;
   for (i = 5; i < words;) {
      uint32_t word, op, count;
      unsigned k;

      memcpy(&word, (const char *)spirv + i * 4, sizeof(word));
      op = word & 0xffffu;
      count = word >> 16;
      if (count == 0 || i + count > words)
         break;
      if (op == (uint32_t)SpvOpCapability && count >= 2) {
         uint32_t capability;

         memcpy(&capability, (const char *)spirv + (i + 1) * 4,
                sizeof(capability));
         if (capability == (uint32_t)SpvCapabilityShaderInvocationReorderEXT)
            *has_capability = 1;
      }
      for (k = 0; k < ARRAY_SIZE(ops); k++) {
         if (op == (uint32_t)ops[k].op)
            seen[k] = true;
      }
      i += count;
   }
   for (i = 0; i < ARRAY_SIZE(ops); i++) {
      if (!seen[i]) {
         fprintf(stderr, "FAIL: the translated SPIR-V has no %s\n",
                 ops[i].name);
         fails++;
      } else {
         kinds++;
      }
   }
   return kinds;
}

/* ---- 用例 23 的执行段：在主机 NIR 解释器上跑一遍 ---------------------------
 *
 * 把状态对象交下的三个阶段重建成一条 PanVK 的库管线，再展开成整条管线的计算着色器，
 * 在主机上执行。两步都调驱动自己的入口：
 *   - 库管线：vkCreateRayTracingPipelinesKHR（panvk_per_arch 的那一份），带
 *     VK_PIPELINE_CREATE_LIBRARY_BIT_KHR。库不编译，各阶段只做到 NIR：转 NIR、命中
 *     对象降低、预处理、显式布局、载荷与命中属性换成基址加偏移。D3D12 前端交下来的
 *     码流因此走的是与 Vulkan 驱动同一份阶段准备。
 *   - 整条管线：panvk_nir_rt_build_monolithic 把三个阶段内联成一个计算着色器（光线
 *     生成内联进入口，最近命中内联进遍历回调），再按设备的 preprocess_nir 预处理。
 *
 * 场景：加速结构的地址给 0（空 SRV，翻译库对根描述符的加速结构就是那个 64 位地址）。
 * 遍历因此不跑，trace_ray 与光线查询都按"没有命中"分派未命中着色器，ser_miss 写载荷
 * 的第 0 个字。着色器表与派发表按驱动的布局搭：一条光线生成记录、两条未命中记录
 * （步长 64 字节：32 字节组句柄加应用数据），记录缓冲是一条 4 个双字的 UAV。
 *
 * 判：
 *   - 预处理之后的 NIR 通过 nir_validate_shader，没有残留的光追指令；
 *   - 16 个调用都执行完、没有错误、暂存区访问都落在声明范围之内；
 *   - 记录缓冲的四个双字：着色器表下标 0（trace_ray 的未命中下标）、局部根表常量取
 *     自未命中表第 0 条记录的应用数据（第 1 条记录给另一个值，据此认出取的是哪一
 *     条）、载荷第 0 个字是 ser_miss 写的 1、载荷的深度没有被写过（0）。
 */
#define SER_EXEC_SBT_BASE   0x10000000ull
#define SER_EXEC_SBT_STRIDE 64u
#define SER_EXEC_SBT_RECORDS 3u
#define SER_EXEC_TABLE_BASE 0x20000000ull
/* 记录缓冲的四个双字：着色器表下标、局部根表常量、载荷第 0 个字、载荷的深度。 */
#define SER_EXEC_OUT_WORDS 4u
#define SER_EXEC_RECORD_TAG 0x5a5a5a5au
#define SER_EXEC_RECORD_TAG_1 0x11112222u

static uint8_t ser_exec_sbt[SER_EXEC_SBT_RECORDS * SER_EXEC_SBT_STRIDE];

static void
ser_exec(void)
{
   VkShaderModuleCreateInfo modules[SER_EXEC_STAGE_MAX];
   VkPipelineShaderStageCreateInfo stages[SER_EXEC_STAGE_MAX];
   VkRayTracingShaderGroupCreateInfoKHR group_infos[3];
   VkRayTracingPipelineInterfaceCreateInfoKHR iface;
   VkRayTracingPipelineCreateInfoKHR info;
   VkPipeline handle = VK_NULL_HANDLE;
   struct panvk_rt_pipeline *pipeline;
   struct vk_pipeline_robustness_state rs;
   struct panvk_rt_compile_options compile_opts;
   const struct nir_shader_compiler_options *nir_options;
   nir_shader *nir = NULL;
   VkTraceRaysIndirectCommand2KHR table;
   uint32_t out[SER_EXEC_OUT_WORDS];
   uint32_t scratch_size = 0;
   uint32_t rgen = UINT32_MAX, miss = UINT32_MAX, chit = UINT32_MAX;
   uint32_t failed = 0;
   unsigned i;

   CHECK(ser_ldev != NULL);
   CHECK(ser_exec_stage_count == SER_EXEC_STAGE_MAX);
   if (ser_ldev == NULL || ser_exec_stage_count != SER_EXEC_STAGE_MAX)
      return;

   for (i = 0; i < ser_exec_stage_count; i++) {
      switch (ser_exec_stages[i].stage) {
      case VK_SHADER_STAGE_RAYGEN_BIT_KHR:
         rgen = i;
         break;
      case VK_SHADER_STAGE_MISS_BIT_KHR:
         miss = i;
         break;
      case VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR:
         chit = i;
         break;
      default:
         break;
      }
   }
   CHECK(rgen != UINT32_MAX && miss != UINT32_MAX && chit != UINT32_MAX);
   if (rgen == UINT32_MAX || miss == UINT32_MAX || chit == UINT32_MAX)
      return;

   memset(modules, 0, sizeof(modules));
   memset(stages, 0, sizeof(stages));
   for (i = 0; i < ser_exec_stage_count; i++) {
      modules[i] = (VkShaderModuleCreateInfo){
         .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
         .codeSize = ser_exec_stages[i].size,
         .pCode = (const uint32_t *)ser_exec_stages[i].spirv,
      };
      stages[i] = (VkPipelineShaderStageCreateInfo){
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .pNext = &modules[i],
         .stage = ser_exec_stages[i].stage,
         .pName = "main",
      };
   }

   memset(group_infos, 0, sizeof(group_infos));
   for (i = 0; i < ARRAY_SIZE(group_infos); i++) {
      group_infos[i].sType =
         VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR;
      group_infos[i].generalShader = VK_SHADER_UNUSED_KHR;
      group_infos[i].closestHitShader = VK_SHADER_UNUSED_KHR;
      group_infos[i].anyHitShader = VK_SHADER_UNUSED_KHR;
      group_infos[i].intersectionShader = VK_SHADER_UNUSED_KHR;
   }
   group_infos[0].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
   group_infos[0].generalShader = rgen;
   group_infos[1].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
   group_infos[1].generalShader = miss;
   group_infos[2].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR;
   group_infos[2].closestHitShader = chit;

   iface = (VkRayTracingPipelineInterfaceCreateInfoKHR){
      .sType =
         VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_INTERFACE_CREATE_INFO_KHR,
      .maxPipelineRayPayloadSize = 36,
      .maxPipelineRayHitAttributeSize = 8,
   };
   info = (VkRayTracingPipelineCreateInfoKHR){
      .sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR,
      .flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR,
      .stageCount = ser_exec_stage_count,
      .pStages = stages,
      .groupCount = ARRAY_SIZE(group_infos),
      .pGroups = group_infos,
      .maxPipelineRayRecursionDepth = 2,
      .pLibraryInterface = &iface,
   };

   {
      const VkResult result =
         ser_ldev->vk.dispatch_table.CreateRayTracingPipelinesKHR(
            panvk_device_to_handle(ser_ldev), VK_NULL_HANDLE, VK_NULL_HANDLE, 1,
            &info, NULL, &handle);

      CHECK(result == VK_SUCCESS && handle != VK_NULL_HANDLE);
      if (result != VK_SUCCESS || handle == VK_NULL_HANDLE)
         return;
   }
   pipeline = panvk_rt_pipeline_from_handle(handle);
   CHECK(pipeline->stage_count == SER_EXEC_STAGE_MAX &&
            pipeline->group_count == ARRAY_SIZE(group_infos));
   if (pipeline->stage_count != SER_EXEC_STAGE_MAX ||
       pipeline->group_count != ARRAY_SIZE(group_infos)) {
      vk_common_DestroyPipeline(panvk_device_to_handle(ser_ldev), handle, NULL);
      return;
   }

   vk_pipeline_robustness_state_fill(&ser_ldev->vk, &rs, NULL, NULL);
   nir_options = ser_ldev->vk.shader_ops->get_nir_options(
      ser_ldev->vk.physical, MESA_SHADER_COMPUTE, &rs);
   compile_opts = (struct panvk_rt_compile_options){
      .sysval_base = SYSVALS_PUSH_CONST_BASE,
      .table_addr_offset =
         (uint32_t)offsetof(struct panvk_compute_sysvals, rt_table_addr),
   };
   nir = panvk_nir_rt_build_monolithic(pipeline, &compile_opts, 0, nir_options,
                                       &scratch_size);
   CHECK(nir != NULL);
   if (nir == NULL) {
      vk_common_DestroyPipeline(panvk_device_to_handle(ser_ldev), handle, NULL);
      return;
   }
   ser_ldev->vk.shader_ops->preprocess_nir(ser_ldev->vk.physical, nir, &rs);
   nir_validate_shader(nir, "SER state object pipeline NIR");

   /* 着色器表：一条光线生成记录、两条未命中记录。两条未命中记录的应用数据不同，
    * 局部根表常量读出哪一个因此能看出取的是第 0 条。 */
   memset(ser_exec_sbt, 0, sizeof(ser_exec_sbt));
   panvk_rt_write_handle(pipeline->groups[0].handle, ser_exec_sbt);
   panvk_rt_write_handle(pipeline->groups[1].handle,
                         ser_exec_sbt + SER_EXEC_SBT_STRIDE);
   panvk_rt_write_handle(pipeline->groups[1].handle,
                         ser_exec_sbt + 2 * SER_EXEC_SBT_STRIDE);
   memcpy(ser_exec_sbt + SER_EXEC_SBT_STRIDE + PANVK_RT_GROUP_HANDLE_SIZE,
          &(const uint32_t){SER_EXEC_RECORD_TAG}, sizeof(uint32_t));
   memcpy(ser_exec_sbt + 2 * SER_EXEC_SBT_STRIDE + PANVK_RT_GROUP_HANDLE_SIZE,
          &(const uint32_t){SER_EXEC_RECORD_TAG_1}, sizeof(uint32_t));

   memset(&table, 0, sizeof(table));
   table.raygenShaderRecordAddress = SER_EXEC_SBT_BASE;
   table.raygenShaderRecordSize = SER_EXEC_SBT_STRIDE;
   table.missShaderBindingTableAddress =
      SER_EXEC_SBT_BASE + SER_EXEC_SBT_STRIDE;
   table.missShaderBindingTableSize = 2 * SER_EXEC_SBT_STRIDE;
   table.missShaderBindingTableStride = SER_EXEC_SBT_STRIDE;
   table.width = PANVK_RT_MONOLITHIC_LOCAL_SIZE;
   table.height = 1;
   table.depth = 1;

   memset(out, 0, sizeof(out));

   {
      struct panvk_nir_exec exec = {
         .shader = nir,
         .regions = {
            {SER_EXEC_SBT_BASE, sizeof(ser_exec_sbt), ser_exec_sbt,
             "shader binding table"},
            {SER_EXEC_TABLE_BASE, sizeof(table), (uint8_t *)&table,
             "trace rays command"},
         },
         .region_count = 2,
         .bindings = {
            {.set = 0, .binding = 0, .data = (uint8_t *)out,
             .size = sizeof(out)},
         },
         .binding_count = 1,
         .scratch_fill = 0xa5,
      };
      const uint64_t table_addr = SER_EXEC_TABLE_BASE;
      uint32_t l;

      memcpy(exec.push + SYSVALS_PUSH_CONST_BASE +
                offsetof(struct panvk_compute_sysvals, rt_table_addr),
             &table_addr, sizeof(table_addr));

      const bool ready = panvk_nir_exec_init(&exec);

      CHECK(ready);
      if (!ready) {
         ralloc_free(nir);
         vk_common_DestroyPipeline(panvk_device_to_handle(ser_ldev), handle,
                                   NULL);
         return;
      }

      exec.num_workgroups[0] = 1;
      exec.num_workgroups[1] = 1;
      exec.num_workgroups[2] = 1;

      for (l = 0; l < PANVK_RT_MONOLITHIC_LOCAL_SIZE; l++) {
         const uint32_t wg_id[3] = {0, 0, 0};
         const uint32_t local[3] = {l, 0, 0};

         if (!panvk_nir_exec_invocation(&exec, wg_id, local))
            failed++;
      }

      printf("  info ser exec: %u-byte scratch, %u of %u invocation(s) failed, "
             "%u error(s), %u scratch access(es) out of bounds; records "
             "0x%08x 0x%08x 0x%08x 0x%08x\n",
             nir->scratch_size, failed,
             (unsigned)PANVK_RT_MONOLITHIC_LOCAL_SIZE, exec.errors,
             exec.scratch_oob, out[0], out[1], out[2], out[3]);

      CHECK(failed == 0 && exec.errors == 0 && exec.scratch_oob == 0);
      if (exec.errors != 0)
         printf("  info ser exec: first error: %s\n", exec.first_error);
      CHECK(out[0] == 0);
      CHECK(out[1] == SER_EXEC_RECORD_TAG);
      CHECK(out[2] == 1);
      CHECK(out[3] == 0);

      panvk_nir_exec_finish(&exec);
   }

   ralloc_free(nir);
   vk_common_DestroyPipeline(panvk_device_to_handle(ser_ldev), handle, NULL);
}

/* stderr 的捕获（mesa 的日志经它写出，d3d12_log 的 sink 收不到）。 */
static int log_cap_saved_fd = -1;
static FILE *log_cap_file;
static char log_cap_buf[256 * 1024];

static int
log_capture_begin(void)
{
   fflush(stderr);
   log_cap_saved_fd = _dup(_fileno(stderr));
   log_cap_file = tmpfile();
   if (log_cap_file == NULL || log_cap_saved_fd < 0) {
      if (log_cap_file != NULL)
         fclose(log_cap_file);
      if (log_cap_saved_fd >= 0)
         _close(log_cap_saved_fd);
      log_cap_file = NULL;
      log_cap_saved_fd = -1;
      return 0;
   }
   _dup2(_fileno(log_cap_file), _fileno(stderr));
   return 1;
}

static const char *
log_capture_end(void)
{
   size_t n;

   fflush(stderr);
   _dup2(log_cap_saved_fd, _fileno(stderr));
   _close(log_cap_saved_fd);
   log_cap_saved_fd = -1;
   fseek(log_cap_file, 0, SEEK_SET);
   n = fread(log_cap_buf, 1, sizeof(log_cap_buf) - 1, log_cap_file);
   log_cap_buf[n] = '\0';
   fclose(log_cap_file);
   log_cap_file = NULL;
   return log_cap_buf;
}

static void
case_ser(void)
{
   static struct ser_build b;
   D3D12DDI_HSTATEOBJECT_0054 hStateObject;
   struct d3d12_compile_device *compile_device = NULL;
   struct d3d12_device *compile_dev;
   struct vk_physical_device *vk_phys;
   struct panvk_device *ldev_off = NULL;
   struct panvk_device *ldev_on = NULL;
   const struct d3d12_fake_backend_rt_pipeline_call *rec;
   const char *log;
   HRESULT hr;

   create_root_signatures();
   build_ser_container();
   d3d12_fake_backend_reset();
   sink_reset();

   hr = d3d12_compile_device_create(NULL, &compile_device);
   CHECK(hr == S_OK && compile_device != NULL);
   if (compile_device == NULL) {
      d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
      return;
   }
   compile_dev = d3d12_compile_device_device(compile_device);
   ser_ldev = compile_dev != NULL ? compile_dev->logical_device : NULL;
   CHECK(ser_ldev != NULL);
   if (ser_ldev == NULL) {
      d3d12_compile_device_destroy(compile_device);
      d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
      return;
   }

   /* 后端建管线一项换成逐阶段编译：其余各项照假后端。 */
   ser_saved_backend = dev->backend;
   ser_backend = *ser_saved_backend;
   ser_rt = *ser_backend.rt;
   ser_rt.rt_pipeline_create = ser_rt_pipeline_create;
   ser_backend.rt = &ser_rt;
   dev->backend = &ser_backend;

   /* 第一遍：扩展没有启用。层级 1.2 的两项随光追总开关常开，物理设备缺省就报这个
    * 扩展与特性；这里先把报告清掉、另建一台不带它的逻辑设备（第二遍再补上），造出
    * 后端不报扩展的进程。建立失败，拒绝行写出能力 5388 与要求的扩展。 */
   vk_phys = (struct vk_physical_device *)compile_dev->physical_device;
   CHECK(vk_phys != NULL);
   if (vk_phys == NULL) {
      dev->backend = ser_saved_backend;
      ser_ldev = NULL;
      d3d12_compile_device_destroy(compile_device);
      d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
      return;
   }
   vk_phys->supported_extensions.EXT_ray_tracing_invocation_reorder = false;
   vk_phys->supported_features.rayTracingInvocationReorder = false;
   hr = panvk_d3d12_internal_logical_device_create(compile_dev->physical_device,
                                                  &ldev_off);
   CHECK(hr == VK_SUCCESS && ldev_off != NULL);
   if (ldev_off != NULL) {
      const int captured = log_capture_begin();

      ser_ldev = ldev_off;
      build_ser(&b, make_global_rs_handle());
      hStateObject = make_state_object();
      hr = core_table.pfnCreateStateObject(make_device(), &b.args,
                                          hStateObject,
                                          (D3D12DDI_HRTSTATEOBJECT_0054){0});
      if (captured)
         log = log_capture_end();
      else
         log = "";
      CHECK(captured != 0);
      CHECK(hr == E_FAIL);
      CHECK(strstr(log, "5388") != NULL);
      CHECK(strstr(log, "VK_EXT_ray_tracing_invocation_reorder") != NULL);
      /* 状态对象的拒绝行走 d3d12_log 的 sink，能力核对的拒绝行走 stderr。 */
      CHECK(sink_contains("could not create the ray tracing pipeline"));
      if (hr == E_FAIL) {
         printf("  info ser off: state object rejected, the capability 5388 "
                "reason line is written\n");
      }
      panvk_d3d12_internal_logical_device_destroy(ldev_off);
   }

   /* 第二遍：物理设备的报告补上扩展与特性之后另建一台逻辑设备。 */
   if (vk_phys != NULL) {
      vk_phys->supported_extensions.EXT_ray_tracing_invocation_reorder = true;
      vk_phys->supported_features.rayTracingInvocationReorder = true;
      hr = panvk_d3d12_internal_logical_device_create(compile_dev->physical_device,
                                                     &ldev_on);
      CHECK(hr == VK_SUCCESS && ldev_on != NULL);
      if (ldev_on != NULL) {
         ser_ldev = ldev_on;

         d3d12_fake_backend_reset();
         sink_reset();
         build_ser(&b, make_global_rs_handle());
         hStateObject = make_state_object();
         hr = core_table.pfnCreateStateObject(make_device(), &b.args,
                                             hStateObject,
                                             (D3D12DDI_HRTSTATEOBJECT_0054){0});
         CHECK(hr == S_OK);
         rec = d3d12_fake_backend_rt_pipeline_call(0);
         CHECK(rec != NULL && rec->name != NULL &&
               strcmp(rec->name, "rt:rt_pipeline_create") == 0);
         CHECK(rec == NULL || rec->stage_count == 3);
         CHECK(rec == NULL || rec->group_count == 3);
         if (hr == S_OK) {
            CHECK(ser_capability);
            CHECK(ser_instruction_kinds == 8);
            printf("  info ser on: state object built, %u-byte SPIR-V, "
                   "capability 5388 %s, %u of 8 SER instructions\n",
                   ser_spirv_size, ser_capability ? "present" : "missing",
                   ser_instruction_kinds);
            /* 三个阶段在主机解释器上真跑一遍，核对载荷与记录缓冲（见 ser_exec）。 */
            ser_exec();
         }
         if (hr == S_OK)
            core_table.pfnDestroyStateObject(make_device(), hStateObject);
         panvk_d3d12_internal_logical_device_destroy(ldev_on);
      }
   }

   dev->backend = ser_saved_backend;
   ser_ldev = NULL;
   d3d12_compile_device_destroy(compile_device);
   d3d12_root_signature_destroy(make_device(), make_global_rs_handle());
   printf("ser: capability 5388 rejected without the extension, accepted "
          "with it\n");
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   SetEnvironmentVariableA("RK_D3D12_DUMP_SHADERS", NULL);
   build_library_container();
   d3d12_fake_backend_install();
   d3d12_fake_backend_set_writable_mapping(1);
   dev = d3d12_fake_rt_test_device();
   if (dev == NULL) {
      fprintf(stderr, "FAIL: cannot create the test device\n");
      fails++;
   } else {
      setup_table();
      /* 先按没有硬件事实的应答记下层级 0，全部用例都在这一层级下建立；要核层级
       * 1.1 的用例临时换成开发板实测的应答，用完换回。 */
      record_rt_tier(0, (unsigned)D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED);
      case_area();
      case_hello_world();
      case_local_constants();
      case_properties();
      case_static_samplers_merged();
      case_static_samplers_rejects();
      case_collection_library();
      case_collection_linked();
      case_collection_two_linked();
      case_collection_deferred();
      case_collection_external_flag();
      case_group_handle_failure();
      case_rejects();
      case_program_form();
      case_runtime_form();
      case_runtime_collections();
      case_pipeline_flags();
      case_additions_library();
      case_additions_group_index();
      case_add_refusals();
      case_add_child();
      case_add_failure();
      case_export_rename_and_compiled_hit_group();
      case_local_rs_static_sampler_collection();
      case_collection_static_sampler_sets();
      case_no_global_rs();
      case_deferred_compilation();
      case_multi_global_rs();
      case_spec_assoc_and_duplicate_configs();
      case_handle_pointer_invariance();
      case_ser();
      CHECK(d3d12_root_signature_live_count() == 0);
   }
   d3d12_log_set_sink(NULL, NULL);
   d3d12_fake_rt_test_device_release();
   printf("d3d12_rt_state_object_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
