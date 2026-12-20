/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 十张 DDI 表的桩（模块文档 rk3588gpu-win/docs/d3d12/loading/ddi-tables/）。
 *
 * 运行时要求设备核心、命令列表、命令队列、DXGI（DXGI 三版）、扩展特性与视频
 * （设备视频、解码/处理/编码三张命令列表、视频队列）各表的每一项都是可调用的
 * 函数。这里给每一项装一个桩：成员名与序号来自
 * d3d12_ddi_members.h（由 gen_ddi_members.py 从头文件读出，只读成员名），原型
 * 由编译器从表结构的成员类型推出——模板对 R (APIENTRY *)(A...) 做偏特化，不做
 * 函数指针的强制转换。DXGI 的 1.4、1.5、1.6.1 三版各一份名单与一份桩表：三版
 * 的槽位数与大小是前缀关系，但槽 9、16、20 的成员名或原型不同。视频队列表的
 * 解码、处理、编码三种表类型（11、13、22）共用一个结构，一份名单与一个填桩
 * 函数。视频表的 CalcPrivate*Size 一族都是 (D3D12DDI_HDEVICE, const T *)
 * 形状，与设备核心表的三个形状走同一组特化。
 *
 * 返回值（design.md"桩的返回值"表）：
 * - HRESULT 返回 E_NOTIMPL；
 * - void 无返回值，不写输出参数，不调用运行时的错误回调；
 * - SIZE_T 返回 64（CalcPrivate*Size 一族），让运行时能分配私有内存，随后配对
 *   的创建桩返回 E_NOTIMPL；
 * - 其余类型（UINT、BOOL、GPU 地址、按值返回的结构）回值初始化的零。
 * GPU 地址与 SIZE_T 在 Windows 上是同一个底层类型，按函数签名区分：
 * CalcPrivate*Size 一族的三个形状单独特化，GPU 地址（四项里只有
 * pfnCheckResourceVirtualAddress）落到通用分支返回 0。
 *
 * 桩只给真正没有实现的项（创建、销毁、命令一类）。本驱动不支持、但答复确定的
 * 查询不靠桩的通用返回值，写成真函数，在填表时覆盖桩：设备核心表上的写在所属区
 * 的文件里（节点映射、驱动匹配标识、光线追踪与工作图的两个 void 查询在
 * d3d12_query_area.c，元命令三项在 d3d12_indirect_area.c，pfnGetMipPacking 在
 * d3d12_texture_area.c）；扩展特性表没有对应的区，它的四个真函数（两个查询与
 * 按登记表分派的启用、回调表登记）写在 d3d12_ext_features.c：
 * d3d12_ddi_stubs_extended_features_0096 在填桩之后经
 * d3d12_ext_features_install_queries 装上两个查询（按登记表回答，登记表现有
 * VIDEO、着色器缓存与渲染通道三行），填表入口（d3d12_ddi_tables.c）再经
 * d3d12_ext_features_install 把四个函数都装上。着色器缓存的启用与回调表（存进
 * d3d12_device.h 的 shader_cache_enabled 与 shader_cache_callbacks）由登记表的
 * 一行处理，本文件不写。
 *
 * 视频表的永久桩（名单 D3D12_DDI_VIDEO_PERMANENT_STUBS，21 项）：运动估计
 * （设备视频表 6 项，编码列表表 2 项）、视频扩展命令（设备视频表 4 项，三张
 * 列表表各 2 项）与受保护会话（三张列表表各 1 项）的能力一律报"不支持"，video
 * 区与以后的包都不覆盖它们，桩是这些项的最终状态。
 *
 * 日志：每个桩第一次被调用时写一行关键行（表名与成员名），以成员名为原因键，
 * 之后只计数；计数汇总由 CloseAdapter 写出。同名成员出现在多处时共用一条日志
 * 与一个计数：pfnBlt、pfnPresent、pfnReclaimResources 各出现在两张表里；三张
 * 视频命令列表表的 14 个同名项（pfnCloseCommandList、两个扩展命令项一类）共
 * 用一个键；视频队列表的 5 个成员与命令队列表同名，也共用；DXGI 三版的同名项（例如
 * pfnPresent1、pfnPresentMultiplaneOverlay1）共用一个键，槽 9 的
 * pfnOfferResources（1.4）与 pfnOfferResources1（1.5、1.6.1）是两个键。见
 * reference.md"日志行"一节。
 *
 * 命令队列表的 pfnUnused 与 pfnUnused2 是 void* 占位（WDK 头里该表的两个
 * 占位项，不是函数指针）：偏特化把它们置空，不写日志、不计数，与微软示例
 * 驱动 CosUmd12CommandQueueDdi.cpp 的做法一致。视频队列表没有占位项。
 *
 * 文档：D12-LOAD-DDI
 */

#include "d3d12_ddi_stubs.h"

#include "d3d12_ddi_members.h"
#include "d3d12_ext_features.h"
#include "d3d12_log.h"

namespace {

/* CalcPrivate*Size 一族的桩返回的私有内存字节数（design.md"桩的返回值"表）。 */
constexpr SIZE_T ddi_stub_private_size = 64;

/* 表在模板参数里的编号，顺序与 struct d3d12_ddi_tables 一致。DXGI 三版各
 * 一份名单，因而各占一个编号；视频队列表三种表类型共用一份名单，一个编号。 */
enum ddi_table_id {
   DDI_TABLE_DEVICE_CORE,
   DDI_TABLE_COMMAND_LIST,
   DDI_TABLE_COMMAND_QUEUE,
   DDI_TABLE_DXGI_1_4,
   DDI_TABLE_DXGI_1_5,
   DDI_TABLE_DXGI_1_6_1,
   DDI_TABLE_EXTENDED_FEATURES_0096,
   DDI_TABLE_VIDEO_DEVICE,
   DDI_TABLE_VIDEO_DECODE_LIST,
   DDI_TABLE_VIDEO_PROCESS_LIST,
   DDI_TABLE_VIDEO_ENCODE_LIST,
   DDI_TABLE_VIDEO_QUEUE,
   DDI_TABLE_COUNT,
};

/* 日志行里的表名。 */
const char *const ddi_table_names[DDI_TABLE_COUNT] = {
   "device core",
   "command list",
   "command queue",
   "DXGI 1.4",
   "DXGI 1.5",
   "DXGI 1.6.1",
   "extended features 0096",
   "video device",
   "video decode list",
   "video process list",
   "video encode list",
   "video queue",
};

/* 成员名，每张表一份；X 宏名单的顺序即下标。 */
const char *const ddi_device_core_names[] = {
#define DDI_NAME(member, index) #member,
   D3D12_DDI_DEVICE_CORE_MEMBERS(DDI_NAME)
#undef DDI_NAME
};

const char *const ddi_command_list_names[] = {
#define DDI_NAME(member, index) #member,
   D3D12_DDI_COMMAND_LIST_MEMBERS(DDI_NAME)
#undef DDI_NAME
};

const char *const ddi_command_queue_names[] = {
#define DDI_NAME(member, index) #member,
   D3D12_DDI_COMMAND_QUEUE_MEMBERS(DDI_NAME)
#undef DDI_NAME
};

const char *const ddi_dxgi_1_4_names[] = {
#define DDI_NAME(member, index) #member,
   D3D12_DDI_DXGI_1_4_MEMBERS(DDI_NAME)
#undef DDI_NAME
};

const char *const ddi_dxgi_1_5_names[] = {
#define DDI_NAME(member, index) #member,
   D3D12_DDI_DXGI_1_5_MEMBERS(DDI_NAME)
#undef DDI_NAME
};

const char *const ddi_dxgi_1_6_1_names[] = {
#define DDI_NAME(member, index) #member,
   D3D12_DDI_DXGI_1_6_1_MEMBERS(DDI_NAME)
#undef DDI_NAME
};

const char *const ddi_extended_features_0096_names[] = {
#define DDI_NAME(member, index) #member,
   D3D12_DDI_EXTENDED_FEATURES_0096_MEMBERS(DDI_NAME)
#undef DDI_NAME
};

const char *const ddi_video_device_names[] = {
#define DDI_NAME(member, index) #member,
   D3D12_DDI_VIDEO_DEVICE_MEMBERS(DDI_NAME)
#undef DDI_NAME
};

const char *const ddi_video_decode_list_names[] = {
#define DDI_NAME(member, index) #member,
   D3D12_DDI_VIDEO_DECODE_LIST_MEMBERS(DDI_NAME)
#undef DDI_NAME
};

const char *const ddi_video_process_list_names[] = {
#define DDI_NAME(member, index) #member,
   D3D12_DDI_VIDEO_PROCESS_LIST_MEMBERS(DDI_NAME)
#undef DDI_NAME
};

const char *const ddi_video_encode_list_names[] = {
#define DDI_NAME(member, index) #member,
   D3D12_DDI_VIDEO_ENCODE_LIST_MEMBERS(DDI_NAME)
#undef DDI_NAME
};

const char *const ddi_video_queue_names[] = {
#define DDI_NAME(member, index) #member,
   D3D12_DDI_VIDEO_QUEUE_MEMBERS(DDI_NAME)
#undef DDI_NAME
};

const char *const *const ddi_name_lists[DDI_TABLE_COUNT] = {
   ddi_device_core_names,
   ddi_command_list_names,
   ddi_command_queue_names,
   ddi_dxgi_1_4_names,
   ddi_dxgi_1_5_names,
   ddi_dxgi_1_6_1_names,
   ddi_extended_features_0096_names,
   ddi_video_device_names,
   ddi_video_decode_list_names,
   ddi_video_process_list_names,
   ddi_video_encode_list_names,
   ddi_video_queue_names,
};

/* 名单、结构与生成的头文件必须一致：写错一项就编译失败。 */
static_assert(sizeof(ddi_device_core_names) / sizeof(ddi_device_core_names[0]) ==
                 D3D12_DDI_DEVICE_CORE_MEMBER_COUNT,
              "device core name list does not match the count");
static_assert(sizeof(ddi_command_list_names) /
                     sizeof(ddi_command_list_names[0]) ==
                 D3D12_DDI_COMMAND_LIST_MEMBER_COUNT,
              "command list name list does not match the count");
static_assert(sizeof(ddi_command_queue_names) /
                     sizeof(ddi_command_queue_names[0]) ==
                 D3D12_DDI_COMMAND_QUEUE_MEMBER_COUNT,
              "command queue name list does not match the count");
static_assert(sizeof(ddi_dxgi_1_4_names) / sizeof(ddi_dxgi_1_4_names[0]) ==
                 D3D12_DDI_DXGI_1_4_MEMBER_COUNT,
              "DXGI 1.4 name list does not match the count");
static_assert(sizeof(ddi_dxgi_1_5_names) / sizeof(ddi_dxgi_1_5_names[0]) ==
                 D3D12_DDI_DXGI_1_5_MEMBER_COUNT,
              "DXGI 1.5 name list does not match the count");
static_assert(sizeof(ddi_dxgi_1_6_1_names) /
                     sizeof(ddi_dxgi_1_6_1_names[0]) ==
                 D3D12_DDI_DXGI_1_6_1_MEMBER_COUNT,
              "DXGI 1.6.1 name list does not match the count");
static_assert(sizeof(ddi_extended_features_0096_names) /
                     sizeof(ddi_extended_features_0096_names[0]) ==
                 D3D12_DDI_EXTENDED_FEATURES_0096_MEMBER_COUNT,
              "extended features 0096 name list does not match the count");
static_assert(sizeof(ddi_video_device_names) / sizeof(ddi_video_device_names[0]) ==
                 D3D12_DDI_VIDEO_DEVICE_MEMBER_COUNT,
              "video device name list does not match the count");
static_assert(sizeof(ddi_video_decode_list_names) /
                     sizeof(ddi_video_decode_list_names[0]) ==
                 D3D12_DDI_VIDEO_DECODE_LIST_MEMBER_COUNT,
              "video decode list name list does not match the count");
static_assert(sizeof(ddi_video_process_list_names) /
                     sizeof(ddi_video_process_list_names[0]) ==
                 D3D12_DDI_VIDEO_PROCESS_LIST_MEMBER_COUNT,
              "video process list name list does not match the count");
static_assert(sizeof(ddi_video_encode_list_names) /
                     sizeof(ddi_video_encode_list_names[0]) ==
                 D3D12_DDI_VIDEO_ENCODE_LIST_MEMBER_COUNT,
              "video encode list name list does not match the count");
static_assert(sizeof(ddi_video_queue_names) / sizeof(ddi_video_queue_names[0]) ==
                 D3D12_DDI_VIDEO_QUEUE_MEMBER_COUNT,
              "video queue name list does not match the count");

static_assert(D3D12_DDI_DEVICE_CORE_MEMBER_COUNT * sizeof(void *) ==
                 sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0109),
              "device core member list does not match the WDK struct");
static_assert(D3D12_DDI_COMMAND_LIST_MEMBER_COUNT * sizeof(void *) ==
                 sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108),
              "command list member list does not match the WDK struct");
static_assert(D3D12_DDI_COMMAND_QUEUE_MEMBER_COUNT * sizeof(void *) ==
                 sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001),
              "command queue member list does not match the WDK struct");
static_assert(D3D12_DDI_DXGI_1_4_MEMBER_COUNT * sizeof(void *) ==
                 sizeof(DXGI1_4_DDI_BASE_FUNCTIONS),
              "DXGI 1.4 member list does not match the slot count");
static_assert(D3D12_DDI_DXGI_1_5_MEMBER_COUNT * sizeof(void *) ==
                 sizeof(DXGI1_5_DDI_BASE_FUNCTIONS),
              "DXGI 1.5 member list does not match the slot count");
static_assert(D3D12_DDI_DXGI_1_6_1_MEMBER_COUNT * sizeof(void *) ==
                 sizeof(DXGI1_6_1_DDI_BASE_FUNCTIONS),
              "DXGI 1.6.1 member list does not match the slot count");
static_assert(D3D12_DDI_EXTENDED_FEATURES_0096_MEMBER_COUNT * sizeof(void *) ==
                 sizeof(D3D12DDI_EXTENDED_FEATURES_FUNCS_0096),
              "extended features 0096 member list does not match the WDK struct");
static_assert(D3D12_DDI_VIDEO_DEVICE_MEMBER_COUNT * sizeof(void *) ==
                 sizeof(D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0),
              "video device member list does not match the WDK struct");
static_assert(D3D12_DDI_VIDEO_DECODE_LIST_MEMBER_COUNT * sizeof(void *) ==
                 sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094),
              "video decode list member list does not match the WDK struct");
static_assert(D3D12_DDI_VIDEO_PROCESS_LIST_MEMBER_COUNT * sizeof(void *) ==
                 sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094),
              "video process list member list does not match the WDK struct");
static_assert(D3D12_DDI_VIDEO_ENCODE_LIST_MEMBER_COUNT * sizeof(void *) ==
                 sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094),
              "video encode list member list does not match the WDK struct");
static_assert(D3D12_DDI_VIDEO_QUEUE_MEMBER_COUNT * sizeof(void *) ==
                 sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020),
              "video queue member list does not match the WDK struct");
/* 永久桩名单的项数：名单由生成器按成员名规则产出（按表的 10、3、3、5 与名字
 * 逐项由单测核对）。 */
static_assert(D3D12_DDI_VIDEO_PERMANENT_STUB_COUNT == 21,
              "video permanent stub count does not match the design");

/* 通用的返回值：值初始化的零；HRESULT 与 void 单独给出。 */
template <typename R>
struct ddi_zero {
   static R get() { return R(); }
};

template <>
struct ddi_zero<HRESULT> {
   static HRESULT get() { return E_NOTIMPL; }
};

template <>
struct ddi_zero<void> {
   static void get() {}
};

/* 桩的日志：第一次写一行关键行，之后只计数（D3D12_LOG_ONCE 的口径）。调用点
 * 是 ddi_stub_log，原因键是成员名。 */
template <int Table, int Member>
void
ddi_stub_log()
{
   const char *member = ddi_name_lists[Table][Member];

   D3D12_LOG_ONCE(member, "ddi stub: %s %s, not implemented",
                  ddi_table_names[Table], member);
}

/* 桩：对成员类型的函数指针做偏特化。value 是交给填表用的函数指针。 */
template <typename Fn, int Table, int Member>
struct ddi_stub_impl;

/* 通用形状。 */
template <int Table, int Member, typename R, typename... Args>
struct ddi_stub_impl<R (APIENTRY *)(Args...), Table, Member> {
   static R APIENTRY
   ddi_stub(Args...)
   {
      ddi_stub_log<Table, Member>();
      return ddi_zero<R>::get();
   }

   static constexpr R (APIENTRY *value)(Args...) = &ddi_stub;
};

/* SIZE_T 的三个签名形状：CalcPrivate*Size 一族返回 64。偏特化比通用的函数指针
 * 形状更特殊，匹配时优先选中；GPU 地址的形状不在其中，落到通用形状返回 0。 */
template <int Table, int Member, typename T>
struct ddi_stub_impl<SIZE_T (APIENTRY *)(D3D12DDI_HDEVICE, const T *), Table,
                     Member> {
   static SIZE_T APIENTRY
   ddi_stub(D3D12DDI_HDEVICE, const T *)
   {
      ddi_stub_log<Table, Member>();
      return ddi_stub_private_size;
   }

   static constexpr SIZE_T (APIENTRY *value)(D3D12DDI_HDEVICE, const T *) =
      &ddi_stub;
};

/* pfnCalcSerializedLibrarySize：第二个参数是管线库句柄，不是指针。 */
template <int Table, int Member>
struct ddi_stub_impl<SIZE_T (APIENTRY *)(D3D12DDI_HDEVICE,
                                         D3D12DDI_HPIPELINELIBRARY),
                     Table, Member> {
   static SIZE_T APIENTRY
   ddi_stub(D3D12DDI_HDEVICE, D3D12DDI_HPIPELINELIBRARY)
   {
      ddi_stub_log<Table, Member>();
      return ddi_stub_private_size;
   }

   static constexpr SIZE_T (APIENTRY *value)(D3D12DDI_HDEVICE,
                                             D3D12DDI_HPIPELINELIBRARY) =
      &ddi_stub;
};

/* pfnCalcPrivateMetaCommandSize：GUID、节点掩码与创建参数的指针加长度。 */
template <int Table, int Member>
struct ddi_stub_impl<SIZE_T (APIENTRY *)(D3D12DDI_HDEVICE, GUID, UINT,
                                         const void *, SIZE_T),
                     Table, Member> {
   static SIZE_T APIENTRY
   ddi_stub(D3D12DDI_HDEVICE, GUID, UINT, const void *, SIZE_T)
   {
      ddi_stub_log<Table, Member>();
      return ddi_stub_private_size;
   }

   static constexpr SIZE_T (APIENTRY *value)(D3D12DDI_HDEVICE, GUID, UINT,
                                            const void *, SIZE_T) = &ddi_stub;
};

/* void* 占位（命令队列表的 pfnUnused 与 pfnUnused2）：置空、不写日志、不计数。 */
template <int Table, int Member>
struct ddi_stub_impl<void *, Table, Member> {
   static constexpr void *value = nullptr;
};

} /* namespace */

/* 扩展特性表（0096 版，表类型 27）的两个查询："报本驱动支持哪些扩展特性"，
 * 按登记表回答（缺省报着色器缓存与渲染通道两个特性，特性号 4 与 10），不回桩的
 * E_NOTIMPL；计数指针为空
 * 时无处写个数，写一行原因并返回 E_INVALIDARG。两个查询的真函数与另外两项（启用、
 * 回调表登记）的按登记表分派的实现都在 d3d12_ext_features.c，这里经
 * d3d12_ext_features_install_queries 装上（填表入口随后再经
 * d3d12_ext_features_install 把四个函数都装上）。 */

extern "C" void
d3d12_ddi_stubs_device_core(D3D12DDI_DEVICE_FUNCS_CORE_0109 *table)
{
   if (table == nullptr)
      return;
#define DDI_FILL(member, index)                                              \
   table->member =                                                           \
      ddi_stub_impl<decltype(table->member), DDI_TABLE_DEVICE_CORE,          \
                    index>::value;
   D3D12_DDI_DEVICE_CORE_MEMBERS(DDI_FILL)
#undef DDI_FILL
}

extern "C" void
d3d12_ddi_stubs_command_list(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 *table)
{
   if (table == nullptr)
      return;
#define DDI_FILL(member, index)                                              \
   table->member =                                                           \
      ddi_stub_impl<decltype(table->member), DDI_TABLE_COMMAND_LIST,         \
                    index>::value;
   D3D12_DDI_COMMAND_LIST_MEMBERS(DDI_FILL)
#undef DDI_FILL
}

extern "C" void
d3d12_ddi_stubs_command_queue(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 *table)
{
   if (table == nullptr)
      return;
#define DDI_FILL(member, index)                                              \
   table->member =                                                           \
      ddi_stub_impl<decltype(table->member), DDI_TABLE_COMMAND_QUEUE,        \
                    index>::value;
   D3D12_DDI_COMMAND_QUEUE_MEMBERS(DDI_FILL)
#undef DDI_FILL
}

extern "C" void
d3d12_ddi_stubs_dxgi_1_4(DXGI1_4_DDI_BASE_FUNCTIONS *table)
{
   if (table == nullptr)
      return;
#define DDI_FILL(member, index)                                              \
   table->member =                                                           \
      ddi_stub_impl<decltype(table->member), DDI_TABLE_DXGI_1_4,             \
                    index>::value;
   D3D12_DDI_DXGI_1_4_MEMBERS(DDI_FILL)
#undef DDI_FILL
}

extern "C" void
d3d12_ddi_stubs_dxgi_1_5(DXGI1_5_DDI_BASE_FUNCTIONS *table)
{
   if (table == nullptr)
      return;
#define DDI_FILL(member, index)                                              \
   table->member =                                                           \
      ddi_stub_impl<decltype(table->member), DDI_TABLE_DXGI_1_5,             \
                    index>::value;
   D3D12_DDI_DXGI_1_5_MEMBERS(DDI_FILL)
#undef DDI_FILL
}

extern "C" void
d3d12_ddi_stubs_dxgi_1_6_1(DXGI1_6_1_DDI_BASE_FUNCTIONS *table)
{
   if (table == nullptr)
      return;
#define DDI_FILL(member, index)                                              \
   table->member =                                                           \
      ddi_stub_impl<decltype(table->member), DDI_TABLE_DXGI_1_6_1,           \
                    index>::value;
   D3D12_DDI_DXGI_1_6_1_MEMBERS(DDI_FILL)
#undef DDI_FILL
}

extern "C" void
d3d12_ddi_stubs_extended_features_0096(
   D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 *table)
{
   if (table == nullptr)
      return;
#define DDI_FILL(member, index)                                              \
   table->member =                                                           \
      ddi_stub_impl<decltype(table->member),                                 \
                    DDI_TABLE_EXTENDED_FEATURES_0096, index>::value;
   D3D12_DDI_EXTENDED_FEATURES_0096_MEMBERS(DDI_FILL)
#undef DDI_FILL
   /* 两个查询有确定答复，覆盖桩（真函数在 d3d12_ext_features.c）；开关与回调
    * 两项保留桩，填表入口再经 d3d12_ext_features_install 把四个函数都装上。 */
   d3d12_ext_features_install_queries(table);
}

extern "C" void
d3d12_ddi_stubs_video_device(D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 *table)
{
   if (table == nullptr)
      return;
#define DDI_FILL(member, index)                                              \
   table->member =                                                           \
      ddi_stub_impl<decltype(table->member), DDI_TABLE_VIDEO_DEVICE,         \
                    index>::value;
   D3D12_DDI_VIDEO_DEVICE_MEMBERS(DDI_FILL)
#undef DDI_FILL
}

extern "C" void
d3d12_ddi_stubs_video_decode_list(
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094 *table)
{
   if (table == nullptr)
      return;
#define DDI_FILL(member, index)                                              \
   table->member =                                                           \
      ddi_stub_impl<decltype(table->member), DDI_TABLE_VIDEO_DECODE_LIST,    \
                    index>::value;
   D3D12_DDI_VIDEO_DECODE_LIST_MEMBERS(DDI_FILL)
#undef DDI_FILL
}

extern "C" void
d3d12_ddi_stubs_video_process_list(
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 *table)
{
   if (table == nullptr)
      return;
#define DDI_FILL(member, index)                                              \
   table->member =                                                           \
      ddi_stub_impl<decltype(table->member), DDI_TABLE_VIDEO_PROCESS_LIST,   \
                    index>::value;
   D3D12_DDI_VIDEO_PROCESS_LIST_MEMBERS(DDI_FILL)
#undef DDI_FILL
}

extern "C" void
d3d12_ddi_stubs_video_encode_list(
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 *table)
{
   if (table == nullptr)
      return;
#define DDI_FILL(member, index)                                              \
   table->member =                                                           \
      ddi_stub_impl<decltype(table->member), DDI_TABLE_VIDEO_ENCODE_LIST,    \
                    index>::value;
   D3D12_DDI_VIDEO_ENCODE_LIST_MEMBERS(DDI_FILL)
#undef DDI_FILL
}

extern "C" void
d3d12_ddi_stubs_video_queue(D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 *table)
{
   if (table == nullptr)
      return;
#define DDI_FILL(member, index)                                              \
   table->member =                                                           \
      ddi_stub_impl<decltype(table->member), DDI_TABLE_VIDEO_QUEUE,          \
                    index>::value;
   D3D12_DDI_VIDEO_QUEUE_MEMBERS(DDI_FILL)
#undef DDI_FILL
}
