/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CACH-SHC
 */

/* 不连适配器的编译设备（模块文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/ 的"编译设备"；
 * 接口与能用、不能用的入口见 d3d12_compile_device.h）。
 *
 * 建设备的六步：
 *   1. 离线传输（pan_wddm_offline.h）：开发板实测的参数、主机内存分配、只计数的
 *      提交。
 *   2. kmod 设备：经 pan_wddm_kmod_dev_create_with_xport 建在离线传输上，参数与
 *      tests/d3d12_fake_kmod.c 的 DEV_QUERY 应答逐字段相同。
 *   3. 内部 PanVK 实例、物理设备与逻辑设备与四套内部绑定布局：经
 *      d3d12_device_panvk.c 的 d3d12_panvk_device_create_with_preset 建，与
 *      pfnCreateDevice 的后四步同一组函数。
 *   4. 按 GPU 号选架构函数表：根签名里的静态采样器要按架构编码。
 *   5. 着色器模型与着色器能力：与 pfnCreateDevice 一样由后端表的 shader_caps 一项
 *      取一次，换成 d3d12_sm_rules.h 的输入判一次。这一份决定 DXIL 翻译的三个选项
 *      （原生 16 位、8 位点积与反规格化保留），缺了它编译出的 SPIR-V 与开发板上
 *      的不同。
 *   6. 能力回答的输入：读一次实验开关（与 OpenAdapter12 同一个入口），适配器的
 *      硬件事实取离线传输的 GPU 号与着色核掩码；之后 d3d12_compile_device_get_caps
 *      用这一份调 d3d12_caps_get。
 *
 * 没有运行时回调：设备对象的 hRTDevice 为空、适配器指针为空、pfnSetErrorCb 与
 * 着色器缓存回调为空；核心层回调表只有前端建内嵌堆要用的两项指向本模块的主机
 * 分配器（见下面的"前端内嵌堆的主机分配器"）。各入口在需要回调时已经按"没有
 * pfnSetErrorCb"写一行原因并交回失败码（d3d12_shader.c、d3d12_state_objects.c），
 * 本文件不改这些入口；缓存的查与存在 shader_cache_enabled 为假时整个跳过，也不调
 * 回调。
 *
 * 拆除：按建立的逆序拆绑定布局、逻辑设备、物理设备、实例与 kmod 设备，再读一次
 * 离线传输的计数并写一行未归还的分配数，最后放掉传输与设备结构。
 */

#include "d3d12_compile_device.h"

#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_arch.h"
#include "d3d12_asd.h"
#include "d3d12_caps.h"
#include "d3d12_dxil_program.h"
#include "d3d12_element_layout.h"
#include "d3d12_log.h"
#include "d3d12_panvk_backend.h"
#include "d3d12_pipeline.h"
#include "d3d12_pipeline_gfx.h"
#include "d3d12_root_signature.h"
#include "d3d12_shader.h"
#include "d3d12_shader_caps.h"
#include "d3d12_state_objects.h"

#include "util/blob.h"

#include "lib/kmod/pan_wddm_kmod.h"
#include "lib/kmod/pan_wddm_xport.h"

#include "rk3588gpu_wddm.h"

/* ---- 前端内嵌堆的主机分配器 ------------------------------------------------
 *
 * 前端建根签名时，静态采样器集合要一块"GPU 内存"：d3d12_root_signature.c 经
 * d3d12_heap_create_embedded 建一个内嵌堆，正常路径要核心层的 pfnAllocateCb 与
 * 后端的 memory_import/map/unmap/free。编译设备没有 VidMm，因此这里给设备一份
 * 自己的分配器：pfnAllocateCb 在主机内存里分配（64 字节对齐、清零），
 * pfnDeallocateCb 释放，后端表的 memory_import/map/unmap/free 四项换成访问同一张
 * 登记表的函数，假 GPU 地址取固定区间里按 64 KiB 递增的一段。
 *
 * 这份分配器不是运行时回调：hRTDevice 仍为空，pfnSetErrorCb、着色器缓存回调与
 * 其余核心层回调仍为空；只有前端内部建内嵌堆的两项指向本文件的函数。编译只读
 * 描述符的编码与布局，不读这些地址指向的内容，也不执行 GPU 工作。假地址取在
 * PanVK 地址堆顶部附近（0x1F0000000 起），离从低处往上的真实分配最远。别的
 * 入口（堆与资源的建立、队列、提交、驻留、呈现）仍按没有回调失败。
 *
 * 只有内嵌堆走这里。前端在编译路径上建的内嵌堆只有根签名静态采样器集合一种；
 * 它的描述符内容由 d3d12_static_sampler_encode 写进这块主机内存，PanVK 的
 * heap_set_create 只记下地址与指针，不在编译期读内容。 */

struct compile_allocation {
   struct compile_allocation *next;
   D3DKMT_HANDLE handle;
   void *memory;
   uint64_t size;
   uint64_t address;
};

/* 假 GPU 地址：PanVK 在开发板参数下给逻辑设备的地址堆是
 * [0x102000000, 0x200000000)，从 0x1F0000000 往上取，离真实分配（从低处往上）最
 * 远。每块 64 KiB，越过 0x1FF000000 之后回到起点。 */
#define COMPILE_FAKE_ADDRESS_BASE 0x1F0000000ull
#define COMPILE_FAKE_ADDRESS_STEP 0x00010000ull
#define COMPILE_FAKE_ADDRESS_LAST 0x1FF000000ull

static SRWLOCK compile_allocation_lock = SRWLOCK_INIT;
static struct compile_allocation *compile_allocations;
static D3DKMT_HANDLE compile_next_handle = 0x4000;
static uint64_t compile_next_address;

static struct compile_allocation *
compile_allocation_find_handle(D3DKMT_HANDLE handle)
{
   struct compile_allocation *a;

   for (a = compile_allocations; a != NULL; a = a->next) {
      if (a->handle == handle)
         return a;
   }
   return NULL;
}

static struct compile_allocation *
compile_allocation_find_memory(const void *memory)
{
   struct compile_allocation *a;

   for (a = compile_allocations; a != NULL; a = a->next) {
      if (a->memory == memory)
         return a;
   }
   return NULL;
}

static void
compile_allocation_unlink(struct compile_allocation *a)
{
   struct compile_allocation **link;

   for (link = &compile_allocations; *link != NULL; link = &(*link)->next) {
      if (*link == a) {
         *link = a->next;
         break;
      }
   }
   _aligned_free(a->memory);
   free(a);
}

/* pfnAllocateCb：只认一条分配、私有数据是 RKG_ALLOC_PRIV2 的调用（前端的内嵌堆
 * 就是这样调用的）。其余调用写一行原因并返回 E_INVALIDARG。 */
static HRESULT APIENTRY
compile_allocate_cb(D3D12DDI_HRTDEVICE hRTDevice, D3D12DDICB_ALLOCATE_0022 *args)
{
   D3D12DDI_ALLOCATION_INFO_0022 *info;
   const RKG_ALLOC_PRIV2 *priv;
   struct compile_allocation *a;
   uint64_t size;

   (void)hRTDevice;
   if (args == NULL || args->NumAllocations != 1 ||
       args->pAllocationInfo == NULL) {
      d3d12_log_error("d3d12_compile_device: pfnAllocateCb: only one "
                      "allocation per call is accepted (NumAllocations=%u), "
                      "return E_INVALIDARG (0x80070057)",
                      args != NULL ? (unsigned)args->NumAllocations : 0u);
      return E_INVALIDARG;
   }
   info = &args->pAllocationInfo[0];
   if (info->pPrivateDriverData == NULL ||
       info->PrivateDriverDataSize < sizeof(*priv)) {
      d3d12_log_error("d3d12_compile_device: pfnAllocateCb: the allocation "
                      "carries no RKG_ALLOC_PRIV2 (pointer %p, size %u), "
                      "return E_INVALIDARG (0x80070057)",
                      info->pPrivateDriverData,
                      (unsigned)info->PrivateDriverDataSize);
      return E_INVALIDARG;
   }
   priv = info->pPrivateDriverData;
   size = (uint64_t)priv->Size;
   if (size == 0 || size > SIZE_MAX) {
      d3d12_log_error("d3d12_compile_device: pfnAllocateCb: the allocation size "
                      "%llu is not usable, return E_INVALIDARG (0x80070057)",
                      (unsigned long long)size);
      return E_INVALIDARG;
   }

   a = calloc(1, sizeof(*a));
   if (a == NULL) {
      d3d12_log_error("d3d12_compile_device: pfnAllocateCb: out of memory for "
                      "%llu bytes, return E_OUTOFMEMORY (0x8007000e)",
                      (unsigned long long)size);
      return E_OUTOFMEMORY;
   }
   a->memory = _aligned_malloc((size_t)size, 64);
   if (a->memory == NULL) {
      free(a);
      d3d12_log_error("d3d12_compile_device: pfnAllocateCb: out of memory for "
                      "%llu bytes, return E_OUTOFMEMORY (0x8007000e)",
                      (unsigned long long)size);
      return E_OUTOFMEMORY;
   }
   memset(a->memory, 0, (size_t)size);
   a->size = size;

   AcquireSRWLockExclusive(&compile_allocation_lock);
   a->handle = ++compile_next_handle;
   if (a->handle == 0) {
      a->handle = ++compile_next_handle;
   }
   if (compile_next_address == 0 ||
       compile_next_address + size > COMPILE_FAKE_ADDRESS_LAST) {
      compile_next_address = COMPILE_FAKE_ADDRESS_BASE;
   }
   a->address = compile_next_address;
   compile_next_address +=
      (size + COMPILE_FAKE_ADDRESS_STEP - 1) & ~(COMPILE_FAKE_ADDRESS_STEP - 1);
   a->next = compile_allocations;
   compile_allocations = a;
   ReleaseSRWLockExclusive(&compile_allocation_lock);

   info->hAllocation = a->handle;
   return S_OK;
}

/* pfnDeallocateCb：释放同一张登记表里的分配。 */
static HRESULT APIENTRY
compile_deallocate_cb(D3D12DDI_HRTDEVICE hRTDevice,
                      const D3D12DDICB_DEALLOCATE_0022 *args)
{
   UINT i;

   (void)hRTDevice;
   if (args == NULL || args->HandleList == NULL)
      return S_OK;

   AcquireSRWLockExclusive(&compile_allocation_lock);
   for (i = 0; i < args->NumAllocations; i++) {
      struct compile_allocation *a =
         compile_allocation_find_handle(args->HandleList[i]);

      if (a != NULL)
         compile_allocation_unlink(a);
   }
   ReleaseSRWLockExclusive(&compile_allocation_lock);
   return S_OK;
}

/* 后端表的内存四项：找 pfnAllocateCb 建出的那条分配。 */
static HRESULT
compile_memory_import(struct d3d12_device *dev, uint32_t h_allocation,
                      void *h_rt_resource, uint64_t size, uint64_t va_alignment,
                      uint32_t vk_memory_properties, bool runtime_residency,
                      void **out_memory, uint64_t *out_address,
                      bool *out_allocation_owned)
{
   struct compile_allocation *a;
   HRESULT hr = E_FAIL;

   (void)dev;
   (void)h_rt_resource;
   (void)va_alignment;
   (void)vk_memory_properties;
   (void)runtime_residency;

   AcquireSRWLockExclusive(&compile_allocation_lock);
   a = compile_allocation_find_handle((D3DKMT_HANDLE)h_allocation);
   if (a == NULL || a->size < size) {
      d3d12_log_error("d3d12_compile_device: memory import: allocation 0x%08x "
                      "(%llu bytes requested) was not made by the compile "
                      "device, return E_FAIL (0x80004005)",
                      (unsigned)h_allocation, (unsigned long long)size);
   } else {
      if (out_memory != NULL)
         *out_memory = a->memory;
      if (out_address != NULL)
         *out_address = a->address;
      /* 这块分配由本文件的 memory_free 收回，不再经 pfnDeallocateCb。 */
      if (out_allocation_owned != NULL)
         *out_allocation_owned = true;
      hr = S_OK;
   }
   ReleaseSRWLockExclusive(&compile_allocation_lock);
   return hr;
}

static HRESULT
compile_memory_map(struct d3d12_device *dev, void *memory, void **out_ptr)
{
   struct compile_allocation *a;

   (void)dev;
   if (memory == NULL || out_ptr == NULL) {
      d3d12_log_error("d3d12_compile_device: memory map: memory is %p, out_ptr "
                      "is %p, return E_INVALIDARG (0x80070057)",
                      memory, (void *)out_ptr);
      return E_INVALIDARG;
   }
   AcquireSRWLockExclusive(&compile_allocation_lock);
   a = compile_allocation_find_memory(memory);
   if (a != NULL)
      *out_ptr = a->memory;
   ReleaseSRWLockExclusive(&compile_allocation_lock);
   if (a != NULL)
      return S_OK;
   D3D12_LOG_ONCE("memory not in the host allocation table",
                  "d3d12_compile_device: memory map: memory %p is not a host "
                  "allocation of the compile device, return E_FAIL (0x80004005)",
                  memory);
   return E_FAIL;
}

static HRESULT
compile_memory_unmap(struct d3d12_device *dev, void *memory)
{
   (void)dev;
   (void)memory;
   return S_OK;
}

static void
compile_memory_free(struct d3d12_device *dev, void *memory)
{
   struct compile_allocation *a;

   (void)dev;
   if (memory == NULL)
      return;
   AcquireSRWLockExclusive(&compile_allocation_lock);
   a = compile_allocation_find_memory(memory);
   if (a != NULL)
      compile_allocation_unlink(a);
   ReleaseSRWLockExclusive(&compile_allocation_lock);
   if (a == NULL) {
      D3D12_LOG_ONCE("memory free of unknown memory",
                     "d3d12_compile_device: memory free: memory %p is not a "
                     "host allocation of the compile device, nothing is freed",
                     memory);
   }
}

/* 一台编译设备：离线传输、前端设备对象、能力回答的输入与前端内存分配用的后端
 * 表副本。设备对象按值存放，调用方经 d3d12_compile_device_device 取它的地址交给
 * D3D12DDI_HDEVICE。 */
struct d3d12_compile_device {
   struct pan_wddm_xport *xport;
   struct d3d12_device dev;
   struct d3d12_caps_switch_state caps;
   struct d3d12_device_backend backend;
};

/* kmod 设备结构用的分配器：离线传输的分配（BO 的主机内存）由传输自己分配，这里
 * 只建设备与它自有的几张表。与 pan_wddm_kmod.c 的缺省分配器同一写法：清零的
 * calloc 与 free。 */
static void *
compile_kmod_zalloc(const struct pan_kmod_allocator *allocator, size_t size,
                    bool transient)
{
   (void)allocator;
   (void)transient;
   return calloc(1, size);
}

static void
compile_kmod_free(const struct pan_kmod_allocator *allocator, void *data)
{
   (void)allocator;
   free(data);
}

static const struct pan_kmod_allocator compile_kmod_allocator = {
   .zalloc = compile_kmod_zalloc,
   .free = compile_kmod_free,
};

/* 最近一次销毁读到的未归还分配数，只供单测。驱动不使用。 */
static uint32_t compile_last_outstanding;

HRESULT
d3d12_compile_device_create(const struct pan_wddm_offline_props *props,
                            struct d3d12_compile_device **out)
{
   const struct pan_wddm_offline_props *p =
      props != NULL ? props : pan_wddm_offline_props_g610();
   struct d3d12_compile_device *cd;
   struct d3d12_shader_caps caps;
   struct d3d12_sm_inputs in;
   const char *unmet = NULL;
   unsigned arch;
   HRESULT hr;

   if (out == NULL) {
      d3d12_log_error("d3d12_compile_device_create: invalid argument: out is "
                      "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   *out = NULL;

   cd = calloc(1, sizeof(*cd));
   if (cd == NULL) {
      d3d12_log_error("d3d12_compile_device_create: out of memory for the "
                      "%llu-byte device object, return E_OUTOFMEMORY "
                      "(0x8007000e)",
                      (unsigned long long)sizeof(*cd));
      return E_OUTOFMEMORY;
   }

   /* 1. 离线传输。唯一的失败原因是分配传输结构本身。 */
   cd->xport = pan_wddm_offline_xport_create(p);
   if (cd->xport == NULL) {
      d3d12_log_error("d3d12_compile_device_create: step 1 of 6 (offline "
                      "transport) failed: cannot allocate the transport for "
                      "GPU id 0x%08x, return E_OUTOFMEMORY (0x8007000e)",
                      (unsigned)p->gpu_id);
      hr = E_OUTOFMEMORY;
      goto fail;
   }

   /* 2. kmod 设备。传输本身上下两个指针：表是私有结构的第一个成员，xctx 也传它
    * （接口见 pan_wddm_offline.h）。 */
   cd->dev.kmod_device = pan_wddm_kmod_dev_create_with_xport(
      cd->xport, cd->xport, 0, 0, 0, 0, &compile_kmod_allocator);
   if (cd->dev.kmod_device == NULL) {
      /* 失败原因（四次 DEV_QUERY 里哪一次失败、信封状态）由传输写出。 */
      d3d12_log_error("d3d12_compile_device_create: step 2 of 6 (kmod device) "
                      "failed: the offline transport did not answer the four "
                      "device queries for GPU id 0x%08x, return E_FAIL "
                      "(0x80004005)",
                      (unsigned)p->gpu_id);
      hr = E_FAIL;
      goto fail;
   }

   /* 3. 内部实例、物理设备、逻辑设备与绑定布局。kmod 设备交进物理设备之后不再
    * 归本对象；失败时由这一步按相反次序拆掉已建成的部分。 */
   hr = d3d12_panvk_device_create_with_preset(&cd->dev, cd->dev.kmod_device);
   if (FAILED(hr)) {
      d3d12_log_error("d3d12_compile_device_create: step 3 of 6 (internal PanVK "
                      "devices) failed with HRESULT 0x%08x, the built steps "
                      "were torn down, return E_FAIL (0x80004005)",
                      (unsigned)hr);
      hr = E_FAIL;
      goto fail;
   }

   /* 前端建内嵌堆（根签名静态采样器集合）用的分配器与后端表副本：分配在内嵌堆
    * 自己的主机内存里，不碰 VidMm。其余项与用户态驱动相同。
    *
    * 整表复制会把主表后加的项一起带过来，所以 memory_import_ex 与 address_stats
    * 要清空：编译设备的内嵌堆只在主机内存里，不经 PanVK 取址，也没有地址堆水位
    * 可报。memory_import_ex 非空时 d3d12_heap_allocate 会绕过上面的
    * compile_memory_import，把内嵌堆交给真的 PanVK 导入，compile_memory_map 随后
    * 认不出这块内存，带静态采样器的根签名就建不出来。清空之后回到旧的两项导入
    * （memory_import / memory_import_at）与首窗口径。主表再加项时，先想清楚编译
    * 设备要不要继承它（d3d12_compile_device_test 核这两项为空）。 */
   cd->backend = d3d12_device_backend_panvk;
   cd->backend.memory_import = compile_memory_import;
   cd->backend.memory_map = compile_memory_map;
   cd->backend.memory_unmap = compile_memory_unmap;
   cd->backend.memory_free = compile_memory_free;
   cd->backend.memory_import_ex = NULL;
   cd->backend.address_stats = NULL;
   cd->dev.backend = &cd->backend;
   cd->dev.um_callbacks.pfnAllocateCb = compile_allocate_cb;
   cd->dev.um_callbacks.pfnDeallocateCb = compile_deallocate_cb;

   /* 4. 架构函数表：根签名的静态采样器按它编码。GPU 号取离线传输的参数，与
    * 内核报的同一个值。 */
   arch = d3d12_arch_from_gpu_id(p->gpu_id);
   cd->dev.arch_funcs = d3d12_arch_get(arch);
   if (cd->dev.arch_funcs == NULL) {
      d3d12_log_error("d3d12_compile_device_create: step 4 of 6 (arch function "
                      "table) failed: GPU id 0x%08x is arch %u, this driver "
                      "only builds tables for the CSF architectures 10, 12 and "
                      "13, return E_FAIL (0x80004005)",
                      (unsigned)p->gpu_id, arch);
      hr = E_FAIL;
      goto fail;
   }

   /* 5. 着色器模型与着色器能力，与 pfnCreateDevice 的建设备判定同一份代码：由
    * 后端表的 shader_caps 一项取内部逻辑设备启用的能力，换成判定的输入判一次。
    * 取不到时与用户态驱动一样按 6.0 处理、翻译选项保持全假，建设备仍然成功。 */
   memset(&caps, 0, sizeof(caps));
   if (cd->dev.backend->shader_caps == NULL ||
       !cd->dev.backend->shader_caps(&cd->dev, &caps)) {
      cd->dev.shader_model = D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011;
      cd->dev.shader_model_capped_by = NULL;
      d3d12_log_error("d3d12_compile_device_create: the backend did not report "
                      "the shader capabilities of the internal device (logical "
                      "device %p), the compile device answers shader model 6.0 "
                      "and the translation options keep their defaults",
                      (void *)cd->dev.logical_device);
   } else {
      cd->dev.shader_caps = caps;
      d3d12_shader_caps_sm_inputs(&caps, &in);
      cd->dev.shader_model = d3d12_sm_rules_highest(&in, &unmet);
      cd->dev.shader_model_capped_by = unmet;
   }

   /* 6. 能力回答的输入：实验开关与 OpenAdapter12 同一个读法，硬件事实取离线传输
    * 的参数（用户态驱动取适配器私有信息里的同一对值）。 */
   d3d12_caps_read_switches(&cd->caps);
   cd->caps.hw.valid = 1;
   cd->caps.hw.gpu_id = p->gpu_id;
   cd->caps.hw.shader_present = p->shader_present;

   d3d12_log("d3d12_compile_device_create: device %p created on the offline "
             "transport: GPU id 0x%08x, core mask 0x%016llx, kmod device %p, "
             "instance %p, physical device %p, logical device %p, shader model "
             "%s (capped by %s), %u internal binding layout(s)",
             (void *)cd, (unsigned)p->gpu_id,
             (unsigned long long)p->shader_present, (void *)cd->dev.kmod_device,
             (void *)cd->dev.instance, (void *)cd->dev.physical_device,
             (void *)cd->dev.logical_device,
             d3d12_sm_rules_model_name_dotted(cd->dev.shader_model),
             cd->dev.shader_model_capped_by != NULL ? cd->dev.shader_model_capped_by
                                                    : "no condition",
             (unsigned)PANVK_D3D12_BINDING_LAYOUT_COUNT);

   *out = cd;
   return S_OK;

fail:
   /* 逆序拆已建成的部分。各步的逆操作在对应对象不存在时什么也不做，因此第 3 步
    * 自己拆过一次之后这里仍然调一遍（布局的逆操作按设备对象查，已收回时找不到）；
    * kmod 设备没交进物理设备时仍归本对象，单独删除。 */
   if (cd->dev.backend != NULL) {
      cd->dev.backend->binding_layouts_destroy(&cd->dev);
      cd->dev.backend->logical_device_destroy(&cd->dev);
      cd->dev.backend->physical_device_destroy(&cd->dev);
      cd->dev.backend->instance_destroy(&cd->dev);
   }
   if (cd->dev.kmod_device != NULL)
      pan_kmod_dev_destroy(cd->dev.kmod_device);
   if (cd->xport != NULL)
      pan_wddm_offline_xport_destroy(cd->xport);
   free(cd);
   return hr;
}

void
d3d12_compile_device_destroy(struct d3d12_compile_device *cd)
{
   struct pan_wddm_offline_stats stats;
   struct d3d12_device_live_counts live;

   if (cd == NULL)
      return;

   /* 拆除之前读一次对象计数：非 0 表示调用方还有着色器或管线状态没拆。只进日志，
    * 不改变拆除次序（拆逻辑设备会连带收回这些对象建出的显存）。 */
   d3d12_device_live_objects(&cd->dev, &live);
   d3d12_log("d3d12_compile_device_destroy: device %p tearing down: %u "
             "shader(s) and %u pipeline state(s) still live, logical device %p",
             (void *)cd, (unsigned)live.shaders,
             (unsigned)live.pipeline_states, (void *)cd->dev.logical_device);

   if (cd->dev.backend != NULL) {
      cd->dev.backend->binding_layouts_destroy(&cd->dev);
      cd->dev.backend->logical_device_destroy(&cd->dev);
      cd->dev.backend->physical_device_destroy(&cd->dev);
      cd->dev.backend->instance_destroy(&cd->dev);
   }
   /* kmod 设备通常已经交进物理设备、随它删除；没交出去时在这里删。 */
   if (cd->dev.kmod_device != NULL)
      pan_kmod_dev_destroy(cd->dev.kmod_device);

   /* 设备全部拆掉之后读一次传输的计数：未归还的分配数应为 0。读在销毁传输之前，
    * 传输的记账此时仍然有效。 */
   memset(&stats, 0, sizeof(stats));
   pan_wddm_offline_counts(cd->xport, &stats);
   compile_last_outstanding = stats.outstanding_allocations;
   if (stats.outstanding_allocations != 0) {
      d3d12_log_error("d3d12_compile_device_destroy: device %p: %u of %u "
                      "allocation(s) are still outstanding on the offline "
                      "transport after the kmod device was destroyed",
                      (void *)cd, (unsigned)stats.outstanding_allocations,
                      (unsigned)stats.allocations);
   } else {
      d3d12_log("d3d12_compile_device_destroy: device %p: all %u offline "
                "allocation(s) were returned, %u submission(s) counted",
                (void *)cd, (unsigned)stats.allocations,
                (unsigned)stats.submissions);
   }

   pan_wddm_offline_xport_destroy(cd->xport);
   free(cd);
}

HRESULT
d3d12_compile_device_get_caps(struct d3d12_compile_device *cd,
                              const D3D12DDIARG_GETCAPS *pCaps)
{
   if (cd == NULL) {
      d3d12_log_error("d3d12_compile_device_get_caps: invalid argument: device "
                      "is NULL, pCaps is %p, return E_INVALIDARG (0x80070057)",
                      (const void *)pCaps);
      return E_INVALIDARG;
   }
   return d3d12_caps_get(&cd->caps, pCaps);
}

struct d3d12_device *
d3d12_compile_device_device(struct d3d12_compile_device *cd)
{
   return cd != NULL ? &cd->dev : NULL;
}

uint32_t
d3d12_compile_device_last_outstanding_for_test(void)
{
   return compile_last_outstanding;
}

/* 主机分配表的当前登记：仍在表里的表项数与字节数，只供单测。驱动不使用。统计与
 * 分配、释放共用同一把锁。 */
void
d3d12_compile_device_host_allocations_for_test(uint32_t *out_entries,
                                               uint64_t *out_bytes)
{
   struct compile_allocation *a;
   uint32_t entries = 0;
   uint64_t bytes = 0;

   AcquireSRWLockExclusive(&compile_allocation_lock);
   for (a = compile_allocations; a != NULL; a = a->next) {
      entries++;
      bytes += a->size;
   }
   ReleaseSRWLockExclusive(&compile_allocation_lock);

   if (out_entries != NULL)
      *out_entries = entries;
   if (out_bytes != NULL)
      *out_bytes = bytes;
}

/* ---- 由编译器交来的管线状态参数建管线状态并交出每阶段的值 ------------------
 *
 * 编译器插件的 pfnCompilePipelineState 收到的是 D3D12DDIARG_COMPILER_COMPILE_
 * PIPELINE_STATE：每个阶段的着色器描述（DXIL 容器、哈希、IO 签名与 Flags）、根
 * 签名与图形状态各是值结构。本入口把它们翻成前端建管线的参数，在本设备的内部
 * 逻辑设备上建出整条管线状态，再把用户态驱动拼键时用的同一组结果取出来。
 *
 * 前端对象都就地建在调用方给的私有内存里，编译设备没有运行时，这里从进程堆上取
 * 16 字节对齐的缓冲，拆对象之后逐个归还。建状态对象与建着色器的入口没有返回值，
 * 建成与否用各自的查询入口判定（get_desc、get_info），查询不过时写原因并拆掉。
 *
 * 键与值：管线状态对象里存着创建时拼好的键（与用户态驱动同一份代码算出），这里
 * 用 d3d12_pipeline_get_cache_key 与 d3d12_pipeline_gfx_get_cache_key 取回；目标
 * 代码是该阶段 PanVK 着色器的序列化字节，与 0118 版缓存里的目标代码值同一份。 */

/* 目标代码的长度上限：用户态驱动查 0118 版缓存时按 16 MiB 拒绝，超过这个长度的
 * 值插件存进去也取不回来。 */
#define COMPILE_OBJECT_CODE_MAX (16u * 1024u * 1024u)

static D3D12DDI_HDEVICE
compile_hdevice(struct d3d12_device *dev)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = dev;
   return h;
}

static D3D12DDI_HROOTSIGNATURE
compile_rsig_handle(void *mem)
{
   D3D12DDI_HROOTSIGNATURE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   return h;
}

static D3D12DDI_HSHADER
compile_shader_handle(void *mem)
{
   D3D12DDI_HSHADER h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   return h;
}

static D3D12DDI_HBLENDSTATE
compile_blend_handle(void *mem)
{
   D3D12DDI_HBLENDSTATE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   return h;
}

static D3D12DDI_HDEPTHSTENCILSTATE
compile_depth_handle(void *mem)
{
   D3D12DDI_HDEPTHSTENCILSTATE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   return h;
}

static D3D12DDI_HRASTERIZERSTATE
compile_raster_handle(void *mem)
{
   D3D12DDI_HRASTERIZERSTATE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   return h;
}

static D3D12DDI_HELEMENTLAYOUT
compile_elements_handle(void *mem)
{
   D3D12DDI_HELEMENTLAYOUT h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   return h;
}

static D3D12DDI_HPIPELINESTATE
compile_pso_handle(void *mem)
{
   D3D12DDI_HPIPELINESTATE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   return h;
}

/* 一块前端对象的私有内存：按 16 字节对齐、清零。前端各入口要求的内存只按 8 字节
 * 对齐，16 字节也满足；清零让建成标记在入口拒绝时保持 0。 */
static void *
compile_object_mem(SIZE_T size)
{
   void *mem;

   if (size == 0)
      return NULL;
   mem = _aligned_malloc((size_t)size, 16);
   if (mem != NULL)
      memset(mem, 0, (size_t)size);
   return mem;
}

/* 着色器的槽位：图形各段（顶点、网格、放大、像素、几何、外壳、域）与计算一段，
 * 序号只在本文件内使用。网格管线用网格与放大两段，顶点管线用顶点段。 */
enum compile_shader_slot {
   COMPILE_SHADER_VERTEX = 0,
   COMPILE_SHADER_MESH,
   COMPILE_SHADER_TASK,
   COMPILE_SHADER_PIXEL,
   COMPILE_SHADER_GEOMETRY,
   COMPILE_SHADER_HULL,
   COMPILE_SHADER_DOMAIN,
   COMPILE_SHADER_COMPUTE,
   COMPILE_SHADER_SLOT_COUNT
};

static const char *const compile_shader_slot_names[COMPILE_SHADER_SLOT_COUNT] = {
   "vertex", "mesh", "amplification", "pixel", "geometry", "hull", "domain",
   "compute",
};

/* 槽位到前端着色器对象的程序头种类（d3d12_shader.c 按入口核这一项）。 */
static const unsigned compile_shader_slot_kinds[COMPILE_SHADER_SLOT_COUNT] = {
   D3D12_DXIL_SHADER_VERTEX, D3D12_DXIL_SHADER_MESH,
   D3D12_DXIL_SHADER_AMPLIFICATION, D3D12_DXIL_SHADER_PIXEL,
   D3D12_DXIL_SHADER_GEOMETRY, D3D12_DXIL_SHADER_HULL, D3D12_DXIL_SHADER_DOMAIN,
   D3D12_DXIL_SHADER_COMPUTE,
};

/* 一次编译建出的对象：各对象记下自己的私有内存与建成标记，拆除按建立的反序。 */
struct compile_built {
   struct d3d12_device *dev;
   D3D12DDI_HDEVICE hdev;

   void *rsig_mem;
   int rsig_built;
   D3D12DDI_HROOTSIGNATURE rsig;

   void *shader_mem[COMPILE_SHADER_SLOT_COUNT];
   int shader_built[COMPILE_SHADER_SLOT_COUNT];
   D3D12DDI_HSHADER shader[COMPILE_SHADER_SLOT_COUNT];

   void *blend_mem;
   int blend_built;
   D3D12DDI_HBLENDSTATE blend;

   void *depth_mem;
   int depth_built;
   D3D12DDI_HDEPTHSTENCILSTATE depth;

   void *raster_mem;
   int raster_built;
   D3D12DDI_HRASTERIZERSTATE raster;

   void *elements_mem;
   int elements_built;
   D3D12DDI_HELEMENTLAYOUT elements;

   void *pso_mem;
   int pso_built;
   D3D12DDI_HPIPELINESTATE pso;
};

/* 按建立的逆序拆掉建成的对象，再归还全部私有内存。各拆入口在对象没有建成标记时
 * 只写一行原因，因此这里只拆标了建成的对象。 */
static void
compile_built_destroy(struct compile_built *b)
{
   unsigned i;

   if (b->pso_built)
      d3d12_pipeline_destroy(b->hdev, b->pso);
   if (b->elements_built)
      d3d12_element_layout_destroy(b->hdev, b->elements);
   if (b->raster_built)
      d3d12_rasterizer_state_destroy(b->hdev, b->raster);
   if (b->depth_built)
      d3d12_depth_stencil_state_destroy(b->hdev, b->depth);
   if (b->blend_built)
      d3d12_blend_state_destroy(b->hdev, b->blend);
   for (i = 0; i < COMPILE_SHADER_SLOT_COUNT; i++) {
      if (b->shader_built[i])
         d3d12_shader_destroy(b->hdev, b->shader[i]);
   }
   if (b->rsig_built)
      d3d12_root_signature_destroy(b->hdev, b->rsig);

   if (b->pso_mem != NULL)
      _aligned_free(b->pso_mem);
   if (b->elements_mem != NULL)
      _aligned_free(b->elements_mem);
   if (b->raster_mem != NULL)
      _aligned_free(b->raster_mem);
   if (b->depth_mem != NULL)
      _aligned_free(b->depth_mem);
   if (b->blend_mem != NULL)
      _aligned_free(b->blend_mem);
   for (i = 0; i < COMPILE_SHADER_SLOT_COUNT; i++) {
      if (b->shader_mem[i] != NULL)
         _aligned_free(b->shader_mem[i]);
   }
   if (b->rsig_mem != NULL)
      _aligned_free(b->rsig_mem);

   memset(b, 0, sizeof(*b));
}

/* 一份阶段的建着色器参数：编译器的描述与前端 0026 版参数的四项相同，根签名取
 * 本设备上建出的那一个。两个 IO 签名的联合体三个成员逐个同型，整份复制。 */
static void
compile_shader_args(D3D12DDIARG_CREATE_SHADER_0026 *args,
                    const D3D12DDI_COMPILER_SHADER_DESC *desc,
                    D3D12DDI_HROOTSIGNATURE rsig)
{
   memset(args, 0, sizeof(*args));
   args->hRootSignature = rsig;
   args->pShaderCode = desc->pShaderCode;
   memcpy(&args->IOSignatures, &desc->IOSignatures, sizeof(args->IOSignatures));
   args->Flags = desc->Flags;
   args->ShaderCodeHash = desc->ShaderCodeHash;
}

/* 建一个阶段的着色器。无法创建来或建出的对象种类不符时返回原因串（前端已写过一行
 * 自己的原因），成功时返回 NULL。外壳与域用细分入口，其余用各自的入口。 */
static const char *
compile_make_shader(struct compile_built *b,
                    const D3D12DDI_COMPILER_SHADER_DESC *desc, unsigned slot)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   struct d3d12_shader_info info;
   unsigned kind = compile_shader_slot_kinds[slot];
   D3D12DDI_HSHADER h;
   SIZE_T size;
   void *mem;

   compile_shader_args(&args, desc, b->rsig);
   size = kind == D3D12_DXIL_SHADER_HULL || kind == D3D12_DXIL_SHADER_DOMAIN
             ? d3d12_shader_calc_private_tessellation_size(b->hdev, &args)
             : kind == D3D12_DXIL_SHADER_MESH
                  ? d3d12_shader_calc_private_mesh_size(b->hdev, &args)
                  : d3d12_shader_calc_private_size(b->hdev, &args);
   if (size == 0)
      return "the front end rejects the shader code or its signatures";
   mem = compile_object_mem(size);
   if (mem == NULL)
      return "out of memory for the shader private memory";
   b->shader_mem[slot] = mem;
   h = compile_shader_handle(mem);
   b->shader[slot] = h;

   switch (kind) {
   case D3D12_DXIL_SHADER_VERTEX:
      d3d12_shader_create_vertex(b->hdev, &args, h);
      break;
   case D3D12_DXIL_SHADER_MESH:
      d3d12_shader_create_mesh(b->hdev, &args, h);
      break;
   case D3D12_DXIL_SHADER_AMPLIFICATION:
      d3d12_shader_create_amplification(b->hdev, &args, h);
      break;
   case D3D12_DXIL_SHADER_PIXEL:
      d3d12_shader_create_pixel(b->hdev, &args, h);
      break;
   case D3D12_DXIL_SHADER_GEOMETRY:
      d3d12_shader_create_geometry(b->hdev, &args, h);
      break;
   case D3D12_DXIL_SHADER_HULL:
      d3d12_shader_create_hull(b->hdev, &args, h);
      break;
   case D3D12_DXIL_SHADER_DOMAIN:
      d3d12_shader_create_domain(b->hdev, &args, h);
      break;
   case D3D12_DXIL_SHADER_COMPUTE:
      d3d12_shader_create_compute(b->hdev, &args, h);
      break;
   default:
      return "the stage is not one of the eight pipeline stages";
   }

   if (!d3d12_shader_get_info((const struct d3d12_shader *)mem, &info))
      return "the front end did not build the shader object";
   if (info.kind != kind)
      return "the built shader object holds another kind";
   b->shader_built[slot] = 1;
   return NULL;
}

/* 建几何段的着色器。带流输出表或步长时用带流输出的入口（编译器的几何描述带这三
 * 项），否则用普通的几何入口：普通入口建出的对象没有流输出段，与运行时的语义
 * 相同。 */
static const char *
compile_make_geometry_shader(struct compile_built *b,
                             const D3D12DDI_COMPILER_GEOMETRY_SHADER *gs)
{
   struct d3d12_shader_info info;
   D3D12DDI_HSHADER h;
   SIZE_T size;
   void *mem;

   if (gs->pOutputStreamDecl == NULL && gs->NumEntries == 0 &&
       gs->NumStrides == 0)
      return compile_make_shader(b, &gs->Shader, COMPILE_SHADER_GEOMETRY);

   {
      D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 args;

      memset(&args, 0, sizeof(args));
      compile_shader_args(&args.CreateShader, &gs->Shader, b->rsig);
      args.pOutputStreamDecl = gs->pOutputStreamDecl;
      args.NumEntries = gs->NumEntries;
      args.BufferStridesInBytes = gs->BufferStridesInBytes;
      args.NumStrides = gs->NumStrides;
      args.RasterizedStream = gs->RasterizedStream;
      size = d3d12_shader_calc_private_stream_output_size(b->hdev, &args);
      if (size == 0)
         return "the front end rejects the geometry shader with its stream "
                "output declarations";
      mem = compile_object_mem(size);
      if (mem == NULL)
         return "out of memory for the shader private memory";
      b->shader_mem[COMPILE_SHADER_GEOMETRY] = mem;
      h = compile_shader_handle(mem);
      b->shader[COMPILE_SHADER_GEOMETRY] = h;
      d3d12_shader_create_stream_output(b->hdev, &args, h);
   }

   if (!d3d12_shader_get_info((const struct d3d12_shader *)mem, &info))
      return "the front end did not build the geometry shader object";
   if (info.kind != D3D12_DXIL_SHADER_GEOMETRY)
      return "the built geometry shader object holds another kind";
   b->shader_built[COMPILE_SHADER_GEOMETRY] = 1;
   return NULL;
}

/* 三个状态描述与输入布局的换算：编译器的结构没有 LibraryReference，前端的版本是
 * 同名结构加一项库引用，其余字段逐个相同（WDK 的 0010、0095 与 0102 版），逐字段
 * 复制、库引用写 0。 */
static void
compile_blend_desc(D3D12DDI_BLEND_DESC_0010 *out,
                   const D3D12DDI_COMPILER_BLEND_DESC *in)
{
   memset(out, 0, sizeof(*out));
   out->AlphaToCoverageEnable = in->AlphaToCoverageEnable;
   out->IndependentBlendEnable = in->IndependentBlendEnable;
   memcpy(out->RenderTarget, in->RenderTarget, sizeof(out->RenderTarget));
}

static void
compile_depth_desc(D3D12DDI_DEPTH_STENCIL_DESC_0095 *out,
                   const D3D12DDI_COMPILER_DEPTH_STENCIL_DESC *in)
{
   memset(out, 0, sizeof(*out));
   out->DepthEnable = in->DepthEnable;
   out->DepthWriteMask = in->DepthWriteMask;
   out->DepthFunc = in->DepthFunc;
   out->StencilEnable = in->StencilEnable;
   out->FrontEnable = in->FrontEnable;
   out->BackEnable = in->BackEnable;
   out->FrontFaceStencilReadMask = in->FrontFaceStencilReadMask;
   out->FrontFaceStencilWriteMask = in->FrontFaceStencilWriteMask;
   out->FrontFace = in->FrontFace;
   out->BackFace = in->BackFace;
   out->DepthBoundsTestEnable = in->DepthBoundsTestEnable;
   out->BackFaceStencilReadMask = in->BackFaceStencilReadMask;
   out->BackFaceStencilWriteMask = in->BackFaceStencilWriteMask;
}

static void
compile_raster_desc(D3D12DDI_RASTERIZER_DESC_0102 *out,
                    const D3D12DDI_COMPILER_RASTERIZER_DESC *in)
{
   memset(out, 0, sizeof(*out));
   out->FillMode = in->FillMode;
   out->CullMode = in->CullMode;
   out->FrontCounterClockwise = in->FrontCounterClockwise;
   out->DepthBias = in->DepthBias;
   out->DepthBiasClamp = in->DepthBiasClamp;
   out->SlopeScaledDepthBias = in->SlopeScaledDepthBias;
   out->DepthClipEnable = in->DepthClipEnable;
   out->ScissorEnable = in->ScissorEnable;
   out->LineRasterizationMode = in->LineRasterizationMode;
   out->ForcedSampleCount = in->ForcedSampleCount;
   out->ConservativeRasterizationMode = in->ConservativeRasterizationMode;
}

/* 建一个阶段的键、目标代码与配对记录。stage 为 D3D12_CACHE_STAGE_NONE 时取计算
 * 对象，否则取图形对象的顶点或像素段。顶点段的配对记录由
 * d3d12_pipeline_gfx_get_vertex_pair_record 取（与用户态驱动存缓存同一个函数）；
 * 取不到时不交这一段：没有记录的顶点段条目，用户态驱动无从核对它固化的
 * noperspective 掩码。像素段与计算着色器的记录为种类 NONE。失败时返回原因串
 * （调用方写原因并收尾）。 */
static const char *
compile_stage_value(struct d3d12_compile_device *cd,
                    D3D12DDI_HPIPELINESTATE pso, unsigned stage,
                    struct d3d12_compile_device_stage *out)
{
   const void *memory = pso.pDrvPrivate;
   struct d3d12_cache_key key;
   struct d3d12_cache_pair_record pair;
   struct blob blob;
   void *shader;
   size_t size;
   unsigned char *copy;

   if (stage == D3D12_CACHE_STAGE_NONE) {
      if (!d3d12_pipeline_get_cache_key((const struct d3d12_pipeline *)memory,
                                        &key))
         return "the pipeline state object holds no cache key";
      shader = d3d12_pipeline_get_shader((const struct d3d12_pipeline *)memory);
   } else if (stage == D3D12_GFX_SHADER_VERTEX) {
      if (!d3d12_pipeline_gfx_get_cache_key(memory, D3D12_GFX_SHADER_VERTEX,
                                            &key))
         return "the graphics pipeline state object holds no vertex key";
      shader = d3d12_pipeline_gfx_get_vertex_shader(memory);
   } else if (stage == D3D12_GFX_SHADER_PIXEL) {
      if (!d3d12_pipeline_gfx_get_cache_key(memory, D3D12_GFX_SHADER_PIXEL, &key))
         return "the graphics pipeline state object holds no pixel key";
      shader = d3d12_pipeline_gfx_get_fragment_shader(memory);
   } else {
      return "the stage is not one this module stores";
   }
   if (shader == NULL)
      return "the pipeline state object holds no compiled shader for the stage";

   pair.kind = D3D12_CACHE_PAIR_NONE;
   pair.noperspective = 0u;
   if (stage == D3D12_GFX_SHADER_VERTEX &&
       !d3d12_pipeline_gfx_get_vertex_pair_record(memory, &pair))
      return "the pairing record of the vertex stage (the noperspective mask "
             "compiled into it) cannot be read from the backend";

   blob_init(&blob);
   if (panvk_d3d12_shader_serialize(cd->dev.logical_device, shader, &blob) != 0) {
      blob_finish(&blob);
      return "the compiled shader did not serialize";
   }
   size = blob.size;
   if (size == 0 || size > COMPILE_OBJECT_CODE_MAX) {
      blob_finish(&blob);
      return "the serialized shader is empty or longer than the cache limit";
   }
   copy = malloc(size);
   if (copy == NULL) {
      blob_finish(&blob);
      return "out of memory for the serialized shader";
   }
   memcpy(copy, blob.data, size);
   blob_finish(&blob);

   memset(out, 0, sizeof(*out));
   out->stage = stage;
   out->key = key;
   out->object_code = copy;
   out->object_code_size = size;
   out->compiler_version = d3d12_asd_compiler_version();
   out->pair = pair;
   return NULL;
}

/* 一个阶段取不出键或值时的原因行。 */
static void
compile_write_stage_reason(const char *why, unsigned stage)
{
   d3d12_log_error("d3d12_compile_device_compile: stage %s: %s",
                   stage == D3D12_CACHE_STAGE_NONE
                      ? "compute"
                      : stage == D3D12_GFX_SHADER_VERTEX ? "vertex" : "pixel",
                   why);
}

void
d3d12_compile_device_stages_finish(struct d3d12_compile_device_stages *stages)
{
   unsigned i;

   if (stages == NULL)
      return;
   for (i = 0; i < stages->count; i++) {
      free(stages->stage[i].object_code);
      stages->stage[i].object_code = NULL;
      stages->stage[i].object_code_size = 0;
   }
   memset(stages, 0, sizeof(*stages));
}

HRESULT
d3d12_compile_device_compile(
   struct d3d12_compile_device *cd,
   const D3D12DDIARG_COMPILER_COMPILE_PIPELINE_STATE *args,
   struct d3d12_compile_device_stages *out)
{
   struct compile_built built;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 pso_args;
   const D3D12DDI_COMPILER_SHADER_DESC *shader_desc[COMPILE_SHADER_SLOT_COUNT];
   const char *why;
   HRESULT hr;
   SIZE_T size;
   unsigned i;
   bool graphics;
   unsigned count;

   if (out == NULL)
      return E_INVALIDARG;
   memset(out, 0, sizeof(*out));
   if (cd == NULL || args == NULL) {
      d3d12_log_error("d3d12_compile_device_compile: invalid argument: device is "
                      "%p, pipeline state arguments are %p, return E_INVALIDARG "
                      "(0x80070057)",
                      (void *)cd, (const void *)args);
      return E_INVALIDARG;
   }

   /* 参数的分路与用户态驱动同一份判断：有顶点或网格段的走图形路径；计算与图形
    * 两类不能同时给也不能都不给；放大段只在网格段给出时接受；网格段不得与顶点、
    * 外壳、域或几何段同用；根签名必须有。 */
   graphics = args->pVertexShader != NULL || args->pMeshShader != NULL;
   if (graphics == (args->pComputeShader != NULL)) {
      d3d12_log_error("d3d12_compile_device_compile: pipeline state arguments %p: "
                      "compute shader %p, vertex shader %p, mesh shader %p: a "
                      "pipeline state takes a compute shader or a graphics set, "
                      "not both and not neither, return E_INVALIDARG "
                      "(0x80070057)",
                      (const void *)args, (const void *)args->pComputeShader,
                      (const void *)args->pVertexShader,
                      (const void *)args->pMeshShader);
      return E_INVALIDARG;
   }
   if (args->pAmplificationShader != NULL && args->pMeshShader == NULL) {
      d3d12_log_error("d3d12_compile_device_compile: pipeline state arguments %p: "
                      "amplification shader %p without a mesh shader, an "
                      "amplification stage is only compiled together with a "
                      "mesh stage, return E_INVALIDARG (0x80070057)",
                      (const void *)args,
                      (const void *)args->pAmplificationShader);
      return E_INVALIDARG;
   }
   if (args->pMeshShader != NULL &&
       (args->pVertexShader != NULL || args->pHullShader != NULL ||
        args->pDomainShader != NULL || args->pGeometryShader != NULL)) {
      d3d12_log_error("d3d12_compile_device_compile: pipeline state arguments %p: "
                      "mesh shader %p with vertex shader %p, hull shader %p, "
                      "domain shader %p or geometry shader %p: a mesh pipeline "
                      "takes a mesh stage, an optional amplification stage and "
                      "an optional pixel stage, return E_INVALIDARG (0x80070057)",
                      (const void *)args, (const void *)args->pMeshShader,
                      (const void *)args->pVertexShader,
                      (const void *)args->pHullShader,
                      (const void *)args->pDomainShader,
                      (const void *)args->pGeometryShader);
      return E_INVALIDARG;
   }
   if (args->pRootSignature == NULL) {
      d3d12_log_error("d3d12_compile_device_compile: pipeline state arguments %p: "
                      "pRootSignature is NULL, every pipeline state needs the "
                      "root signature its shaders were created with, return "
                      "E_INVALIDARG (0x80070057)",
                      (const void *)args);
      return E_INVALIDARG;
   }
   if (graphics && (args->pHullShader != NULL) != (args->pDomainShader != NULL)) {
      d3d12_log_error("d3d12_compile_device_compile: pipeline state arguments %p: "
                      "hull shader %p and domain shader %p are not a pair, return "
                      "E_INVALIDARG (0x80070057)",
                      (const void *)args, (const void *)args->pHullShader,
                      (const void *)args->pDomainShader);
      return E_INVALIDARG;
   }

   memset(&built, 0, sizeof(built));
   built.dev = &cd->dev;
   built.hdev = compile_hdevice(&cd->dev);

   /* 1. 根签名。 */
   size = d3d12_root_signature_calc_private_size(built.hdev, args->pRootSignature);
   if (size == 0) {
      /* 只在这一版是 1_2（本驱动唯一接受的一版）时读那些字段，其余版本的联合体
       * 成员是别的结构。 */
      d3d12_log_error("d3d12_compile_device_compile: the front end rejects the "
                      "root signature (version 0x%x, %u parameters, %u static "
                      "samplers), return E_INVALIDARG (0x80070057)",
                      (unsigned)args->pRootSignature->Version,
                      args->pRootSignature->Version == D3D12_RSIG_VERSION_1_2 &&
                            args->pRootSignature->pRootSignature_1_2 != NULL
                         ? (unsigned)args->pRootSignature->pRootSignature_1_2
                              ->NumParameters
                         : 0u,
                      args->pRootSignature->Version == D3D12_RSIG_VERSION_1_2 &&
                            args->pRootSignature->pRootSignature_1_2 != NULL
                         ? (unsigned)args->pRootSignature->pRootSignature_1_2
                              ->NumStaticSamplers
                         : 0u);
      hr = E_INVALIDARG;
      goto fail;
   }
   built.rsig_mem = compile_object_mem(size);
   if (built.rsig_mem == NULL) {
      d3d12_log_error("d3d12_compile_device_compile: out of memory for the "
                      "%llu-byte root signature, return E_OUTOFMEMORY "
                      "(0x8007000e)",
                      (unsigned long long)size);
      hr = E_OUTOFMEMORY;
      goto fail;
   }
   built.rsig = compile_rsig_handle(built.rsig_mem);
   hr = d3d12_root_signature_create(built.hdev, args->pRootSignature, built.rsig);
   if (hr != S_OK) {
      d3d12_log_error("d3d12_compile_device_compile: the root signature was not "
                      "built, hr 0x%08x, return E_INVALIDARG (0x80070057)",
                      (unsigned)hr);
      hr = E_INVALIDARG;
      goto fail;
   }
   built.rsig_built = 1;

   /* 2. 着色器。计算一段；图形取顶点管线的顶点、像素与可选的几何、外壳与域，或
    * 网格管线的网格、可选的放大与像素。 */
   memset(shader_desc, 0, sizeof(shader_desc));
   if (graphics) {
      shader_desc[COMPILE_SHADER_VERTEX] = args->pVertexShader;
      shader_desc[COMPILE_SHADER_MESH] = args->pMeshShader;
      shader_desc[COMPILE_SHADER_TASK] = args->pAmplificationShader;
      shader_desc[COMPILE_SHADER_PIXEL] = args->pPixelShader;
      shader_desc[COMPILE_SHADER_HULL] = args->pHullShader;
      shader_desc[COMPILE_SHADER_DOMAIN] = args->pDomainShader;
      for (i = 0; i < COMPILE_SHADER_SLOT_COUNT; i++) {
         if (shader_desc[i] == NULL || i == COMPILE_SHADER_GEOMETRY)
            continue;
         why = compile_make_shader(&built, shader_desc[i], i);
         if (why != NULL) {
            d3d12_log_error("d3d12_compile_device_compile: the %s shader was not "
                            "built: %s (pShaderCode %p, hash "
                            "%02x%02x%02x%02x), return E_INVALIDARG "
                            "(0x80070057)",
                            compile_shader_slot_names[i], why,
                            (const void *)shader_desc[i]->pShaderCode,
                            shader_desc[i]->ShaderCodeHash.Hash[0],
                            shader_desc[i]->ShaderCodeHash.Hash[1],
                            shader_desc[i]->ShaderCodeHash.Hash[2],
                            shader_desc[i]->ShaderCodeHash.Hash[3]);
            hr = E_INVALIDARG;
            goto fail;
         }
      }
      if (args->pGeometryShader != NULL) {
         why = compile_make_geometry_shader(&built, args->pGeometryShader);
         if (why != NULL) {
            d3d12_log_error(
               "d3d12_compile_device_compile: the geometry shader was not built: "
               "%s (pShaderCode %p, %u stream output entries, %u strides), "
               "return E_INVALIDARG (0x80070057)",
               why, (const void *)args->pGeometryShader->Shader.pShaderCode,
               (unsigned)args->pGeometryShader->NumEntries,
               (unsigned)args->pGeometryShader->NumStrides);
            hr = E_INVALIDARG;
            goto fail;
         }
      }
   } else {
      why = compile_make_shader(&built, args->pComputeShader,
                                COMPILE_SHADER_COMPUTE);
      if (why != NULL) {
         d3d12_log_error("d3d12_compile_device_compile: the compute shader was "
                         "not built: %s (pShaderCode %p, hash "
                         "%02x%02x%02x%02x), return E_INVALIDARG (0x80070057)",
                         why, (const void *)args->pComputeShader->pShaderCode,
                         args->pComputeShader->ShaderCodeHash.Hash[0],
                         args->pComputeShader->ShaderCodeHash.Hash[1],
                         args->pComputeShader->ShaderCodeHash.Hash[2],
                         args->pComputeShader->ShaderCodeHash.Hash[3]);
         hr = E_INVALIDARG;
         goto fail;
      }
   }

   /* 3. 图形的三类状态对象与输入布局。 */
   if (graphics) {
      D3D12DDI_BLEND_DESC_0010 blend;
      D3D12DDI_DEPTH_STENCIL_DESC_0095 depth;
      D3D12DDI_RASTERIZER_DESC_0102 raster;
      struct d3d12_element_layout_info elements_info;

      if (args->pBlendState == NULL || args->pRasterizerState == NULL ||
          args->pDepthStencilState == NULL) {
         d3d12_log_error(
            "d3d12_compile_device_compile: pipeline state arguments %p: blend "
            "state %p, rasterizer state %p, depth stencil state %p: a graphics "
            "pipeline state needs all three, return E_INVALIDARG (0x80070057)",
            (const void *)args, (const void *)args->pBlendState,
            (const void *)args->pRasterizerState,
            (const void *)args->pDepthStencilState);
         hr = E_INVALIDARG;
         goto fail;
      }

      compile_blend_desc(&blend, args->pBlendState);
      size = d3d12_blend_state_calc_private_size(built.hdev, &blend);
      if (size == 0) {
         d3d12_log_error("d3d12_compile_device_compile: the blend state is "
                         "rejected (alpha to coverage %d, independent blend %d), "
                         "return E_INVALIDARG (0x80070057)",
                         blend.AlphaToCoverageEnable ? 1 : 0,
                         blend.IndependentBlendEnable ? 1 : 0);
         hr = E_INVALIDARG;
         goto fail;
      }
      built.blend_mem = compile_object_mem(size);
      if (built.blend_mem == NULL) {
         d3d12_log_error("d3d12_compile_device_compile: out of memory for the "
                         "blend state, return E_OUTOFMEMORY (0x8007000e)");
         hr = E_OUTOFMEMORY;
         goto fail;
      }
      built.blend = compile_blend_handle(built.blend_mem);
      d3d12_blend_state_create(built.hdev, &blend, built.blend);
      if (!d3d12_blend_state_get_desc(built.blend_mem, &blend)) {
         d3d12_log_error("d3d12_compile_device_compile: the front end did not "
                         "build the blend state object, return E_INVALIDARG "
                         "(0x80070057)");
         hr = E_INVALIDARG;
         goto fail;
      }
      built.blend_built = 1;

      compile_depth_desc(&depth, args->pDepthStencilState);
      size = d3d12_depth_stencil_state_calc_private_size(built.hdev, &depth);
      if (size == 0) {
         d3d12_log_error("d3d12_compile_device_compile: the depth stencil state "
                         "is rejected (depth enable %d, stencil enable %d), "
                         "return E_INVALIDARG (0x80070057)",
                         depth.DepthEnable ? 1 : 0, depth.StencilEnable ? 1 : 0);
         hr = E_INVALIDARG;
         goto fail;
      }
      built.depth_mem = compile_object_mem(size);
      if (built.depth_mem == NULL) {
         d3d12_log_error("d3d12_compile_device_compile: out of memory for the "
                         "depth stencil state, return E_OUTOFMEMORY (0x8007000e)");
         hr = E_OUTOFMEMORY;
         goto fail;
      }
      built.depth = compile_depth_handle(built.depth_mem);
      d3d12_depth_stencil_state_create(built.hdev, &depth, built.depth);
      if (!d3d12_depth_stencil_state_get_desc(built.depth_mem, &depth)) {
         d3d12_log_error("d3d12_compile_device_compile: the front end did not "
                         "build the depth stencil state object, return "
                         "E_INVALIDARG (0x80070057)");
         hr = E_INVALIDARG;
         goto fail;
      }
      built.depth_built = 1;

      compile_raster_desc(&raster, args->pRasterizerState);
      size = d3d12_rasterizer_state_calc_private_size(built.hdev, &raster);
      if (size == 0) {
         d3d12_log_error("d3d12_compile_device_compile: the rasterizer state is "
                         "rejected (fill mode %u, cull mode %u, forced sample "
                         "count %u), return E_INVALIDARG (0x80070057)",
                         (unsigned)raster.FillMode, (unsigned)raster.CullMode,
                         (unsigned)raster.ForcedSampleCount);
         hr = E_INVALIDARG;
         goto fail;
      }
      built.raster_mem = compile_object_mem(size);
      if (built.raster_mem == NULL) {
         d3d12_log_error("d3d12_compile_device_compile: out of memory for the "
                         "rasterizer state, return E_OUTOFMEMORY (0x8007000e)");
         hr = E_OUTOFMEMORY;
         goto fail;
      }
      built.raster = compile_raster_handle(built.raster_mem);
      d3d12_rasterizer_state_create(built.hdev, &raster, built.raster);
      if (!d3d12_rasterizer_state_get_desc(built.raster_mem, &raster)) {
         d3d12_log_error("d3d12_compile_device_compile: the front end did not "
                         "build the rasterizer state object, return "
                         "E_INVALIDARG (0x80070057)");
         hr = E_INVALIDARG;
         goto fail;
      }
      built.raster_built = 1;

      /* 网格管线不读输入布局（MeshShader.md 的管线状态一节），不建元素布局
       * 对象，管线状态参数里那一项保持空。 */
      if (args->pMeshShader == NULL && args->pElementLayout != NULL) {
         D3D12DDIARG_CREATEELEMENTLAYOUT_0010 elements;

         memset(&elements, 0, sizeof(elements));
         elements.pVertexElements = args->pElementLayout->pVertexElements;
         elements.NumElements = args->pElementLayout->NumElements;
         size = d3d12_element_layout_calc_private_size(built.hdev, &elements);
         if (size == 0) {
            d3d12_log_error("d3d12_compile_device_compile: the element layout is "
                            "rejected (%u elements at %p), return E_INVALIDARG "
                            "(0x80070057)",
                            (unsigned)elements.NumElements,
                            (const void *)elements.pVertexElements);
            hr = E_INVALIDARG;
            goto fail;
         }
         built.elements_mem = compile_object_mem(size);
         if (built.elements_mem == NULL) {
            d3d12_log_error("d3d12_compile_device_compile: out of memory for the "
                            "element layout, return E_OUTOFMEMORY (0x8007000e)");
            hr = E_OUTOFMEMORY;
            goto fail;
         }
         built.elements = compile_elements_handle(built.elements_mem);
         d3d12_element_layout_create(built.hdev, &elements, built.elements);
         if (!d3d12_element_layout_get_info(built.elements_mem,
                                            &elements_info)) {
            d3d12_log_error("d3d12_compile_device_compile: the front end did not "
                            "build the element layout object, return E_INVALIDARG "
                            "(0x80070057)");
            hr = E_INVALIDARG;
            goto fail;
         }
         built.elements_built = 1;
      }
   }

   /* 4. 管线状态。NodeMask 取根签名交来的值（前端只收 0 与 1）；管线状态的 Flags
    * 在编译器交来的参数里没有，按运行时的惯例写 NONE。 */
   memset(&pso_args, 0, sizeof(pso_args));
   pso_args.hRootSignature = built.rsig;
   pso_args.SampleMask = args->SampleMask;
   pso_args.IBStripCutValue = args->IBStripCutValue;
   pso_args.PrimitiveTopologyType = args->PrimitiveTopologyType;
   pso_args.NumRenderTargets = args->NumRenderTargets;
   for (i = 0; i < 8; i++)
      pso_args.RTVFormats[i] = args->RTVFormats[i];
   pso_args.DSVFormat = args->DSVFormat;
   pso_args.SampleDesc = args->SampleDesc;
   pso_args.NodeMask = args->pRootSignature->NodeMask;
   pso_args.ViewInstancingDesc = args->ViewInstancingDesc;
   pso_args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   if (graphics) {
      pso_args.hVertexShader = built.shader[COMPILE_SHADER_VERTEX];
      pso_args.hMeshShader = built.shader[COMPILE_SHADER_MESH];
      pso_args.hAmplificationShader = built.shader[COMPILE_SHADER_TASK];
      pso_args.hPixelShader = built.shader[COMPILE_SHADER_PIXEL];
      pso_args.hGeometryShader = built.shader[COMPILE_SHADER_GEOMETRY];
      pso_args.hHullShader = built.shader[COMPILE_SHADER_HULL];
      pso_args.hDomainShader = built.shader[COMPILE_SHADER_DOMAIN];
      pso_args.hBlendState = built.blend;
      pso_args.hRasterizerState = built.raster;
      pso_args.hDepthStencilState = built.depth;
      pso_args.hElementLayout = built.elements;
   } else {
      pso_args.hComputeShader = built.shader[COMPILE_SHADER_COMPUTE];
   }

   size = d3d12_pipeline_calc_private_size(built.hdev, &pso_args);
   if (size == 0) {
      d3d12_log_error("d3d12_compile_device_compile: the front end rejects the "
                      "pipeline state arguments (%s, topology %u, %u render "
                      "targets, sample count %u), return E_INVALIDARG "
                      "(0x80070057)",
                      graphics ? "graphics" : "compute",
                      (unsigned)pso_args.PrimitiveTopologyType,
                      (unsigned)pso_args.NumRenderTargets,
                      (unsigned)pso_args.SampleDesc.Count);
      hr = E_INVALIDARG;
      goto fail;
   }
   built.pso_mem = compile_object_mem(size);
   if (built.pso_mem == NULL) {
      d3d12_log_error("d3d12_compile_device_compile: out of memory for the "
                      "%llu-byte pipeline state object, return E_OUTOFMEMORY "
                      "(0x8007000e)",
                      (unsigned long long)size);
      hr = E_OUTOFMEMORY;
      goto fail;
   }
   built.pso = compile_pso_handle(built.pso_mem);
   {
      D3D12DDI_HRTPIPELINESTATE rt;

      memset(&rt, 0, sizeof(rt));
      hr = d3d12_pipeline_create(built.hdev, &pso_args, built.pso, rt);
   }
   if (hr != S_OK) {
      d3d12_log_error("d3d12_compile_device_compile: the pipeline state was not "
                      "built, hr 0x%08x, return the same code",
                      (unsigned)hr);
      goto fail;
   }
   built.pso_built = 1;

   /* 5. 每阶段的键与目标代码。图形先像素后顶点（阶段号 0 在前），与插件交回
    * SetObjectValueKeys 的次序一致。 */
   count = 0;
   if (graphics) {
      struct d3d12_pipeline_gfx_info info;

      /* 能否按段存取的五项取自建成的这条管线状态，与用户态驱动建同一条管线状态
       * 时的判定同源。补空片元段的判法：应用没有给像素着色器，建成的管线状态却
       * 有像素段——只有深度范围测试补的那份只有序言的片元段会这样（见
       * d3d12_pipeline_gfx_info 的 has_pixel）。这份片元段没有应用的着色器可作键，
       * 不取像素段，只交顶点段。 */
      if (!d3d12_pipeline_gfx_get_info(built.pso_mem, &info)) {
         d3d12_log_error("d3d12_compile_device_compile: graphics pipeline state "
                         "%p: the summary of the built pipeline state cannot be "
                         "read, return E_FAIL (0x80004005)",
                         built.pso.pDrvPrivate);
         hr = E_FAIL;
         goto fail;
      }
      out->has_geometry = info.has_geometry;
      out->has_tessellation = info.has_tessellation;
      out->has_stream_output = info.stream_output_items != 0;
      out->view_instancing = info.view_instancing.view_count != 0;
      out->depth_bounds_empty_pixel =
         args->pPixelShader == NULL && info.has_pixel;
      out->stages_cacheable = d3d12_cache_pso_stages_cacheable(
         out->has_geometry, out->has_tessellation, out->has_stream_output,
         out->view_instancing, out->depth_bounds_empty_pixel);

      if (info.has_mesh) {
         /* 网格管线不进运行时缓存与管线库：不取任何阶段的键
          * 与值，阶段数为 0、stages_cacheable 为假，插件不为它存段条目。 */
         out->stages_cacheable = false;
      } else {
         if (info.has_pixel && !out->depth_bounds_empty_pixel) {
            why = compile_stage_value(cd, built.pso, D3D12_GFX_SHADER_PIXEL,
                                      &out->stage[count]);
            if (why != NULL) {
               compile_write_stage_reason(why, D3D12_GFX_SHADER_PIXEL);
               out->count = count;
               hr = E_FAIL;
               goto fail_out;
            }
            count++;
         }
         why = compile_stage_value(cd, built.pso, D3D12_GFX_SHADER_VERTEX,
                                   &out->stage[count]);
         if (why != NULL) {
            compile_write_stage_reason(why, D3D12_GFX_SHADER_VERTEX);
            out->count = count;
            hr = E_FAIL;
            goto fail_out;
         }
         count++;
      }
   } else {
      why = compile_stage_value(cd, built.pso, D3D12_CACHE_STAGE_NONE,
                                &out->stage[0]);
      if (why != NULL) {
         compile_write_stage_reason(why, D3D12_CACHE_STAGE_NONE);
         out->count = 0;
         hr = E_FAIL;
         goto fail_out;
      }
      count = 1;
      out->stages_cacheable = true;
   }
   out->count = count;

   d3d12_log("d3d12_compile_device_compile: %s pipeline state %p built on the "
             "offline transport: %u stage(s) with keys and object code for the "
             "cache session",
             graphics ? "graphics" : "compute", built.pso.pDrvPrivate, count);
   for (i = 0; i < count; i++) {
      d3d12_log_verbose("d3d12_compile_device_compile: stage 0x%02x (%s): key "
                        "%02x%02x%02x%02x..., object code %llu bytes, compiler "
                        "version 0x%016llx",
                        out->stage[i].stage,
                        out->stage[i].stage == D3D12_CACHE_STAGE_NONE
                           ? "compute"
                           : out->stage[i].stage == D3D12_GFX_SHADER_VERTEX
                                ? "vertex"
                                : "pixel",
                        out->stage[i].key.bytes[0], out->stage[i].key.bytes[1],
                        out->stage[i].key.bytes[2], out->stage[i].key.bytes[3],
                        (unsigned long long)out->stage[i].object_code_size,
                        (unsigned long long)out->stage[i].compiler_version);
   }

   compile_built_destroy(&built);
   return S_OK;

fail_out:
   d3d12_compile_device_stages_finish(out);
fail:
   compile_built_destroy(&built);
   return hr;
}
